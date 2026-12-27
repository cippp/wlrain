#include <assert.h>
#include <drm_fourcc.h>
#include <stdlib.h>
#include <unistd.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>
#include <wlr/util/transform.h>
#include <wlr/render/color.h>
#include <wlr/render/drm_syncobj.h>
#ifdef TRACY_ENABLE
#include <wlr/render/tracy.h>
#endif

#include "render/color.h"
#include "render/fx_shadow.h"
#include "render/vulkan.h"
#include "util/matrix.h"

static const struct wlr_render_pass_impl render_pass_impl;
static const struct wlr_addon_interface vk_color_transform_impl;

bool is_vulkan_render_pass(const struct wlr_render_pass *render_pass) {
	return render_pass != NULL && render_pass->impl == &render_pass_impl;
}

static struct wlr_vk_render_pass *get_render_pass(struct wlr_render_pass *wlr_pass) {
	assert(wlr_pass->impl == &render_pass_impl);
	struct wlr_vk_render_pass *pass = wl_container_of(wlr_pass, pass, base);
	return pass;
}

static struct wlr_vk_color_transform *get_color_transform(
		struct wlr_color_transform *c, struct wlr_vk_renderer *renderer) {
	struct wlr_addon *a = wlr_addon_find(&c->addons, renderer, &vk_color_transform_impl);
	if (!a) {
		return NULL;
	}
	struct wlr_vk_color_transform *transform = wl_container_of(a, transform, addon);
	return transform;
}

static void bind_pipeline(struct wlr_vk_render_pass *pass, VkPipeline pipeline) {
	if (pipeline == pass->bound_pipeline) {
		return;
	}

	vkCmdBindPipeline(pass->command_buffer->vk, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	pass->bound_pipeline = pipeline;
}

static void convert_pixman_box_to_vk_rect(const pixman_box32_t *box, VkRect2D *rect) {
	*rect = (VkRect2D){
		.offset = { .x = box->x1, .y = box->y1 },
		.extent = { .width = box->x2 - box->x1, .height = box->y2 - box->y1 },
	};
}

/* The draws are given sRGB-encoded values. Whether they have to be linearised
 * depends on where the pass composites: see wlr_vk_render_pass->display_space. */
static float color_to_linear(float non_linear) {
	return pow(non_linear, 2.2);
}

static float color_to_linear_premult(float non_linear, float alpha) {
	return (alpha == 0) ? 0 : color_to_linear(non_linear / alpha) * alpha;
}

static void pack_proj_matrix(const float mat3[9], float mat_packed[6]) {
	float result[6] = {
		mat3[0], mat3[1], mat3[2], mat3[3],
		mat3[4], mat3[5],
	};

	memcpy(mat_packed, result, sizeof(result));
}

static void encode_color_matrix(const float mat3[9], float mat4[4][4]) {
	float result[4][4] = {
		{ mat3[0], mat3[1], mat3[2], 0 },
		{ mat3[3], mat3[4], mat3[5], 0 },
		{ mat3[6], mat3[7], mat3[8], 0 },
		{ 0, 0, 0, 0 },
	};

	memcpy(mat4, result, sizeof(result));
}

static void render_pass_destroy(struct wlr_vk_render_pass *pass) {
	struct wlr_vk_render_pass_texture *pass_texture;
	wl_array_for_each(pass_texture, &pass->textures) {
		wlr_drm_syncobj_timeline_unref(pass_texture->wait_timeline);
	}

	wlr_color_transform_unref(pass->color_transform);
	wlr_drm_syncobj_timeline_unref(pass->signal_timeline);
	rect_union_finish(&pass->updated_region);
	wl_array_release(&pass->textures);
	free(pass);
}

static bool render_pass_wait_render_buffer(struct wlr_vk_render_pass *pass,
		VkSemaphoreSubmitInfoKHR *render_wait, uint32_t *render_wait_len_ptr) {
	int sync_file_fds[WLR_DMABUF_MAX_PLANES];
	for (size_t i = 0; i < WLR_DMABUF_MAX_PLANES; i++) {
		sync_file_fds[i] = -1;
	}

	if (!vulkan_sync_render_buffer_acquire(pass->render_buffer, sync_file_fds)) {
		return false;
	}

	for (size_t i = 0; i < WLR_DMABUF_MAX_PLANES; i++) {
		if (sync_file_fds[i] < 0) {
			continue;
		}

		VkSemaphore sem = vulkan_command_buffer_wait_sync_file(pass->renderer,
			pass->command_buffer, *render_wait_len_ptr, sync_file_fds[i]);
		if (sem == VK_NULL_HANDLE) {
			close(sync_file_fds[i]);
			continue;
		}

		render_wait[*render_wait_len_ptr] = (VkSemaphoreSubmitInfoKHR){
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO_KHR,
			.semaphore = sem,
			.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT_KHR,
		};

		(*render_wait_len_ptr)++;
	}

	return true;
}

static bool unwrap_color_transform(struct wlr_color_transform *transform,
		float matrix[static 9], enum wlr_color_transfer_function *tf) {
	if (transform == NULL) {
		wlr_matrix_identity(matrix);
		*tf = WLR_COLOR_TRANSFER_FUNCTION_GAMMA22;
		return true;
	}
	struct wlr_color_transform_inverse_eotf *eotf;
	struct wlr_color_transform_matrix *as_matrix;
	struct wlr_color_transform_pipeline *pipeline;
	switch (transform->type) {
	case WLR_COLOR_TRANSFORM_INVERSE_EOTF:
		eotf = wlr_color_transform_inverse_eotf_from_base(transform);
		wlr_matrix_identity(matrix);
		*tf = eotf->tf;
		return true;
	case WLR_COLOR_TRANSFORM_MATRIX:
		as_matrix = wlr_color_transform_matrix_from_base(transform);
		memcpy(matrix, as_matrix->matrix, sizeof(float[9]));
		*tf = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
		return true;
	case WLR_COLOR_TRANSFORM_PIPELINE:
		pipeline = wlr_color_transform_pipeline_from_base(transform);
		if (pipeline->len != 2
				|| pipeline->transforms[0]->type != WLR_COLOR_TRANSFORM_MATRIX
				|| pipeline->transforms[1]->type != WLR_COLOR_TRANSFORM_INVERSE_EOTF) {
			return false;
		}
		as_matrix = wlr_color_transform_matrix_from_base(pipeline->transforms[0]);
		eotf = wlr_color_transform_inverse_eotf_from_base(pipeline->transforms[1]);
		memcpy(matrix, as_matrix->matrix, sizeof(float[9]));
		*tf = eotf->tf;
		return true;
	case WLR_COLOR_TRANSFORM_LCMS2:
	case WLR_COLOR_TRANSFORM_LUT_3X1D:
		return false;
	}
	return false;
}

static bool render_pass_submit_impl(struct wlr_render_pass *wlr_pass) {
	struct wlr_vk_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_vk_renderer *renderer = pass->renderer;
	struct wlr_vk_command_buffer *render_cb = pass->command_buffer;
	struct wlr_vk_render_buffer *render_buffer = pass->render_buffer;
	struct wlr_vk_command_buffer *stage_cb = NULL;
	VkSemaphoreSubmitInfoKHR *render_wait = NULL;
	bool device_lost = false;

	if (pass->failed) {
		goto error;
	}

	if (vulkan_record_stage_cb(renderer) == VK_NULL_HANDLE) {
		goto error;
	}

	stage_cb = renderer->stage.cb;
	assert(stage_cb != NULL);
	renderer->stage.cb = NULL;

	if (pass->two_pass) {
		// Apply output shader to map blend image to actual output image
		vkCmdNextSubpass(render_cb->vk, VK_SUBPASS_CONTENTS_INLINE);

		int width = pass->render_buffer->wlr_buffer->width;
		int height = pass->render_buffer->wlr_buffer->height;

		struct wlr_box output_box = { 0, 0, width, height };
		float proj[9], final_matrix[9];
		wlr_matrix_identity(proj);
		wlr_matrix_project_box(final_matrix, &output_box,
			WL_OUTPUT_TRANSFORM_NORMAL, proj);
		wlr_matrix_multiply(final_matrix, pass->projection, final_matrix);

		struct wlr_vk_vert_pcr_data vert_pcr_data = {
			.uv_off = { 0, 0 },
			.uv_size = { 1, 1 },
		};
		pack_proj_matrix(final_matrix, vert_pcr_data.proj_packed);

		float matrix[9];
		// The blend image holds what the draws wrote: sRGB-encoded values in a
		// display-space pass, linear light in a colour-managed one. The copy to the
		// target undoes the second, and leaves the first alone.
		enum wlr_color_transfer_function tf = pass->display_space ?
			WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR :
			WLR_COLOR_TRANSFER_FUNCTION_GAMMA22;
		bool need_lut = false;
		size_t dim = 1;
		struct wlr_vk_color_transform *transform = NULL;
		if (pass->color_transform != NULL) {
			transform = get_color_transform(pass->color_transform, renderer);
			assert(transform);
			need_lut = transform->lut_3d.dim > 0;
			dim = need_lut ? transform->lut_3d.dim : 1;
			memcpy(matrix, transform->color_matrix, sizeof(matrix));
			tf = transform->inverse_eotf;
		}
		if (pass->color_transform == NULL || need_lut) {
			wlr_matrix_identity(matrix);
		}

		struct wlr_vk_frag_output_pcr_data frag_pcr_data = {
			.lut_3d_offset = 0.5f / dim,
			.lut_3d_scale = (float)(dim - 1) / dim,
		};

		encode_color_matrix(matrix, frag_pcr_data.matrix);

		VkPipeline pipeline = VK_NULL_HANDLE;
		if (need_lut) {
			pipeline = render_buffer->two_pass.render_setup->output_pipe_lut3d;
		} else {
			switch (tf) {
			case WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR:
				pipeline = render_buffer->two_pass.render_setup->output_pipe_identity;
				break;
			case WLR_COLOR_TRANSFER_FUNCTION_SRGB:
				pipeline = render_buffer->two_pass.render_setup->output_pipe_srgb;
				break;
			case WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ:
				pipeline = render_buffer->two_pass.render_setup->output_pipe_pq;
				break;
			case WLR_COLOR_TRANSFER_FUNCTION_GAMMA22:
				pipeline = render_buffer->two_pass.render_setup->output_pipe_gamma22;
				break;
			case WLR_COLOR_TRANSFER_FUNCTION_BT1886:
				pipeline = render_buffer->two_pass.render_setup->output_pipe_bt1886;
				break;
			}
		}
		bind_pipeline(pass, pipeline);
		vkCmdPushConstants(render_cb->vk, renderer->output_pipe_layout,
			VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(vert_pcr_data), &vert_pcr_data);
		vkCmdPushConstants(render_cb->vk, renderer->output_pipe_layout,
			VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(vert_pcr_data),
			sizeof(frag_pcr_data), &frag_pcr_data);

		VkDescriptorSet lut_ds;
		if (need_lut) {
			lut_ds = transform->lut_3d.ds;
		} else {
			lut_ds = renderer->output_ds_lut3d_dummy;
		}
		VkDescriptorSet ds[] = {
			render_buffer->two_pass.blend_descriptor_set, // set 0
			lut_ds, // set 1
		};
		size_t ds_len = sizeof(ds) / sizeof(ds[0]);
		vkCmdBindDescriptorSets(render_cb->vk,
			VK_PIPELINE_BIND_POINT_GRAPHICS, renderer->output_pipe_layout,
			0, ds_len, ds, 0, NULL);

		const pixman_region32_t *clip = rect_union_evaluate(&pass->updated_region);
		int clip_rects_len;
		const pixman_box32_t *clip_rects = pixman_region32_rectangles(
			clip, &clip_rects_len);

		if (clip_rects_len > 0) {
			const VkDeviceSize instance_size = 4 * sizeof(float);
			struct wlr_vk_buffer_span span = vulkan_get_stage_span(renderer,
				clip_rects_len * instance_size, 16);
			if (!span.buffer) {
				pass->failed = true;
				goto error;
			}

			float *instance_data = (float *)((char *)span.buffer->cpu_mapping + span.offset);
			for (int i = 0; i < clip_rects_len; i++) {
				const pixman_box32_t *b = &clip_rects[i];
				instance_data[i * 4 + 0] = (float)b->x1 / width;
				instance_data[i * 4 + 1] = (float)b->y1 / height;
				instance_data[i * 4 + 2] = (float)(b->x2 - b->x1) / width;
				instance_data[i * 4 + 3] = (float)(b->y2 - b->y1) / height;
			}

			VkDeviceSize vb_offset = span.offset;
			vkCmdBindVertexBuffers(render_cb->vk, 0, 1, &span.buffer->buffer, &vb_offset);
			vkCmdDraw(render_cb->vk, 4, clip_rects_len, 0, 0);
		}
	}

	vkCmdEndRenderPass(render_cb->vk);

	if (pass->timer != NULL) {
		vkCmdWriteTimestamp(render_cb->vk, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
			pass->timer->query_pool, 1);
	}

	size_t pass_textures_len = pass->textures.size / sizeof(struct wlr_vk_render_pass_texture);
	size_t render_wait_cap = (1 + pass_textures_len) * WLR_DMABUF_MAX_PLANES;
	render_wait = calloc(render_wait_cap, sizeof(*render_wait));
	if (render_wait == NULL) {
		wlr_log_errno(WLR_ERROR, "Allocation failed");
		goto error;
	}

	uint32_t barrier_count = wl_list_length(&renderer->foreign_textures) + 1;
	VkImageMemoryBarrier *acquire_barriers = calloc(barrier_count, sizeof(*acquire_barriers));
	VkImageMemoryBarrier *release_barriers = calloc(barrier_count, sizeof(*release_barriers));
	if (acquire_barriers == NULL || release_barriers == NULL) {
		wlr_log_errno(WLR_ERROR, "Allocation failed");
		free(acquire_barriers);
		free(release_barriers);
		goto error;
	}

	struct wlr_vk_texture *texture, *tmp_tex;
	size_t idx = 0;
	wl_list_for_each_safe(texture, tmp_tex, &renderer->foreign_textures, foreign_link) {
		if (!texture->transitioned) {
			texture->transitioned = true;
		}

		// acquire
		acquire_barriers[idx] = (VkImageMemoryBarrier){
			.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
			.srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT,
			.dstQueueFamilyIndex = renderer->dev->queue_family,
			.image = texture->image,
			.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
			.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
			.srcAccessMask = 0, // ignored anyways
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.subresourceRange.layerCount = 1,
			.subresourceRange.levelCount = 1,
		};

		// release
		release_barriers[idx] = (VkImageMemoryBarrier){
			.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
			.srcQueueFamilyIndex = renderer->dev->queue_family,
			.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT,
			.image = texture->image,
			.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			.srcAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.dstAccessMask = 0, // ignored anyways
			.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.subresourceRange.layerCount = 1,
			.subresourceRange.levelCount = 1,
		};

		++idx;

		wl_list_remove(&texture->foreign_link);
		texture->owned = false;
	}

	uint32_t render_wait_len = 0;
	struct wlr_vk_render_pass_texture *pass_texture;
	wl_array_for_each(pass_texture, &pass->textures) {
		int sync_file_fds[WLR_DMABUF_MAX_PLANES];
		for (size_t i = 0; i < WLR_DMABUF_MAX_PLANES; i++) {
			sync_file_fds[i] = -1;
		}

		if (pass_texture->wait_timeline) {
			int sync_file_fd = wlr_drm_syncobj_timeline_export_sync_file(pass_texture->wait_timeline, pass_texture->wait_point);
			if (sync_file_fd < 0) {
				wlr_log(WLR_ERROR, "Failed to export wait timeline point as sync_file");
				continue;
			}

			sync_file_fds[0] = sync_file_fd;
		} else {
			struct wlr_vk_texture *texture = pass_texture->texture;
			if (!vulkan_sync_foreign_texture_acquire(texture, sync_file_fds)) {
				wlr_log(WLR_ERROR, "Failed to wait for foreign texture DMA-BUF fence");
				continue;
			}
		}

		for (size_t i = 0; i < WLR_DMABUF_MAX_PLANES; i++) {
			if (sync_file_fds[i] < 0) {
				continue;
			}

			VkSemaphore sem = vulkan_command_buffer_wait_sync_file(renderer, render_cb,
				render_wait_len, sync_file_fds[i]);
			if (sem == VK_NULL_HANDLE) {
				close(sync_file_fds[i]);
				continue;
			}

			render_wait[render_wait_len] = (VkSemaphoreSubmitInfoKHR){
				.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO_KHR,
				.semaphore = sem,
				.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT_KHR,
			};

			render_wait_len++;
		}
	}

	if (!render_pass_wait_render_buffer(pass, render_wait, &render_wait_len)) {
		wlr_log(WLR_ERROR, "Failed to wait for render buffer DMA-BUF fence");
	}

	// also add acquire/release barriers for the current render buffer
	VkImageLayout src_layout = VK_IMAGE_LAYOUT_GENERAL;
	if (!pass->render_buffer_out->transitioned) {
		src_layout = VK_IMAGE_LAYOUT_PREINITIALIZED;
		pass->render_buffer_out->transitioned = true;
	}

	// acquire render buffer before rendering
	acquire_barriers[idx] = (VkImageMemoryBarrier){
		.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		.srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT,
		.dstQueueFamilyIndex = renderer->dev->queue_family,
		.image = render_buffer->image,
		.oldLayout = src_layout,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL,
		.srcAccessMask = 0, // ignored anyways
		.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
			VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.subresourceRange.layerCount = 1,
		.subresourceRange.levelCount = 1,
	};

	// release render buffer after rendering
	release_barriers[idx] = (VkImageMemoryBarrier){
		.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		.srcQueueFamilyIndex = renderer->dev->queue_family,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT,
		.image = render_buffer->image,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL,
		.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
			VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		.dstAccessMask = 0, // ignored anyways
		.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.subresourceRange.layerCount = 1,
		.subresourceRange.levelCount = 1,
	};

	++idx;

	vkCmdPipelineBarrier(stage_cb->vk, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
		0, 0, NULL, 0, NULL, barrier_count, acquire_barriers);

	vkCmdPipelineBarrier(render_cb->vk, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
		VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL,
		barrier_count, release_barriers);

	free(acquire_barriers);
	free(release_barriers);

	// No semaphores needed here.
	// We don't need a semaphore from the stage/transfer submission
	// to the render submissions since they are on the same queue
	// and we have a renderpass dependency for that.
	uint64_t stage_timeline_point = vulkan_end_command_buffer(stage_cb, renderer);
	if (stage_timeline_point == 0) {
		goto error;
	}

	VkCommandBufferSubmitInfoKHR stage_cb_info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO_KHR,
		.commandBuffer = stage_cb->vk,
	};
	VkSemaphoreSubmitInfoKHR stage_signal = {
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO_KHR,
		.semaphore = renderer->timeline_semaphore,
		.value = stage_timeline_point,
		.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT_KHR,
	};
	VkSubmitInfo2KHR stage_submit = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2_KHR,
		.commandBufferInfoCount = 1,
		.pCommandBufferInfos = &stage_cb_info,
		.signalSemaphoreInfoCount = 1,
		.pSignalSemaphoreInfos = &stage_signal,
	};

	VkSemaphoreSubmitInfoKHR stage_wait;
	if (renderer->stage.last_timeline_point > 0) {
		stage_wait = (VkSemaphoreSubmitInfoKHR){
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO_KHR,
			.semaphore = renderer->timeline_semaphore,
			.value = renderer->stage.last_timeline_point,
			.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT_KHR,
		};

		stage_submit.waitSemaphoreInfoCount = 1;
		stage_submit.pWaitSemaphoreInfos = &stage_wait;
	}

	renderer->stage.last_timeline_point = stage_timeline_point;

	uint64_t render_timeline_point = vulkan_end_command_buffer(render_cb, renderer);
	if (render_timeline_point == 0) {
		goto error;
	}

	uint32_t render_signal_len = 1;
	VkSemaphoreSubmitInfoKHR render_signal[2] = {0};
	render_signal[0] = (VkSemaphoreSubmitInfoKHR){
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO_KHR,
		.semaphore = renderer->timeline_semaphore,
		.value = render_timeline_point,
		.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT_KHR,
	};
	if (renderer->dev->implicit_sync_interop || pass->signal_timeline != NULL) {
		if (render_cb->binary_semaphore == VK_NULL_HANDLE) {
			VkExportSemaphoreCreateInfo export_info = {
				.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
				.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
			};
			VkSemaphoreCreateInfo semaphore_info = {
				.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
				.pNext = &export_info,
			};
			VkResult res = vkCreateSemaphore(renderer->dev->dev, &semaphore_info,
				NULL, &render_cb->binary_semaphore);
			if (res != VK_SUCCESS) {
				wlr_vk_error("vkCreateSemaphore", res);
				goto error;
			}
		}

		render_signal[render_signal_len++] = (VkSemaphoreSubmitInfoKHR){
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO_KHR,
			.semaphore = render_cb->binary_semaphore,
			.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT_KHR,
		};
	}

	VkCommandBufferSubmitInfoKHR render_cb_info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO_KHR,
		.commandBuffer = render_cb->vk,
	};
	VkSubmitInfo2KHR render_submit = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2_KHR,
		.waitSemaphoreInfoCount = render_wait_len,
		.pWaitSemaphoreInfos = render_wait,
		.commandBufferInfoCount = 1,
		.pCommandBufferInfos = &render_cb_info,
		.signalSemaphoreInfoCount = render_signal_len,
		.pSignalSemaphoreInfos = render_signal,
	};

	VkSubmitInfo2KHR submit_info[] = { stage_submit, render_submit };
	VkResult res = renderer->dev->api.vkQueueSubmit2KHR(renderer->dev->queue, 2, submit_info, VK_NULL_HANDLE);

	if (res != VK_SUCCESS) {
		device_lost = res == VK_ERROR_DEVICE_LOST;
		wlr_vk_error("vkQueueSubmit", res);
		goto error;
	}

	if (pass->two_pass) {
		render_buffer->two_pass.blend_transitioned = true;
	}

	free(render_wait);

	vulkan_stage_mark_submit(renderer, render_timeline_point);

	if (!vulkan_sync_render_pass_release(renderer, pass)) {
		wlr_log(WLR_ERROR, "Failed to sync render buffer");
	}

	render_pass_destroy(pass);
	wlr_buffer_unlock(render_buffer->wlr_buffer);
	return true;

error:
	free(render_wait);
	vulkan_reset_command_buffer(stage_cb);
	vulkan_reset_command_buffer(render_cb);
	wlr_buffer_unlock(render_buffer->wlr_buffer);
	render_pass_destroy(pass);

	if (device_lost) {
		wl_signal_emit_mutable(&renderer->wlr_renderer.events.lost, NULL);
	}

	return false;
}

static void render_pass_mark_box_updated(struct wlr_vk_render_pass *pass,
		const pixman_box32_t *box) {
	if (!pass->two_pass) {
		return;
	}
	rect_union_add(&pass->updated_region, box);
}

/* Whether the draw has to round its corners or cut the clipped region out */
static bool fx_is_active(const struct fx_corner_fradii *corners,
		const struct clipped_fregion *clipped_region) {
	return !fx_corner_fradii_is_empty(corners) ||
		clipped_fregion_is_valid(clipped_region);
}

/* A rect's fx pipeline also carries the vignette, which no corner needs. */
static bool rect_fx_is_active(const struct wlr_render_rect_options *options) {
	return fx_is_active(&options->corners, &options->clipped_region) ||
		!fx_vignette_is_empty(options->vignette) || options->grain > 0.0f;
}

/* The fx parameters that follow the instance rectangle (see common.vert): the
 * box whose corners are rounded, its radii, the clipped-region box and its
 * radii. All in output pixels, which is the space gl_FragCoord is in. */
void vulkan_fill_fx_instance(float *inst, const struct wlr_box *box,
		const struct fx_corner_fradii *corners,
		const struct clipped_fregion *clipped_region) {
	inst[0] = box->x;
	inst[1] = box->y;
	inst[2] = box->width;
	inst[3] = box->height;
	inst[4] = corners->top_left;
	inst[5] = corners->top_right;
	inst[6] = corners->bottom_left;
	inst[7] = corners->bottom_right;
	inst[8] = clipped_region->area.x;
	inst[9] = clipped_region->area.y;
	inst[10] = clipped_region->area.width;
	inst[11] = clipped_region->area.height;
	inst[12] = clipped_region->corners.top_left;
	inst[13] = clipped_region->corners.top_right;
	inst[14] = clipped_region->corners.bottom_left;
	inst[15] = clipped_region->corners.bottom_right;
}

/* The corner's shape, in .x of the vec4 that follows the fx block. The
 * gradient pipeline has no room for it (sixteen attributes is the spec's
 * ceiling), so its callers do not call this and round gradients stay circles. */
void vulkan_fill_fx_squircle(float *inst, float squircle) {
	inst[0] = squircle > 2.0f ? squircle : 2.0f;
	inst[1] = inst[2] = inst[3] = 0.0f;
}

/* The vignette rides in the rest of the same vec4 (see shaders/quad.frag). */
void vulkan_fill_fx_vignette(float *inst, struct fx_vignette vignette) {
	inst[1] = vignette.strength;
	inst[2] = vignette.inner;
	inst[3] = vignette.outer;
}

/* A texture's colour filter takes the vignette's three floats: a texture is not
 * a rect, so the two never want the same vec4 (see shaders/texture.frag). */
void vulkan_fill_fx_color_filter(float *inst, const struct fx_color_filter *filter) {
	struct fx_color_filter value = filter != NULL ? *filter : FX_COLOR_FILTER_NONE;
	inst[1] = value.saturation;
	inst[2] = value.brightness;
	inst[3] = value.contrast;
}

/* The gradient parameters that follow the instance rectangle (see
 * shaders/gradient.vert). The range is given relative to the box, as the API
 * says, and turned into output pixels here: gl_FragCoord is in them. */
void vulkan_fill_gradient_instance(float *inst, const struct fx_gradient *gradient,
		const struct wlr_box *box, bool display_space, float squircle) {
	int colors_size = gradient->colors_size;
	if (colors_size > FX_GRADIENT_MAX_COLORS) {
		colors_size = FX_GRADIENT_MAX_COLORS;
	}
	if (colors_size < 0) {
		colors_size = 0;
	}

	inst[0] = (float)gradient->kind;
	inst[1] = gradient->angle;
	inst[2] = (float)colors_size;
	inst[3] = gradient->blend ? 1.0f : 0.0f;
	inst[4] = (float)(box->x + gradient->range.x);
	inst[5] = (float)(box->y + gradient->range.y);
	inst[6] = (float)gradient->range.width;
	inst[7] = (float)gradient->range.height;
	inst[8] = gradient->origin[0];
	inst[9] = gradient->origin[1];
	// The pass's space, and not a number of its own: the stops are sRGB like
	// every colour the API takes, and only a colour-managed pass wants them
	// linearized (the same rule the solid rect path follows above)
	inst[10] = display_space ? 1.0f : 0.0f;
	// The corner's shape rides in the free half of the origin vec4: the
	// pipeline is at the sixteen vertex attributes the spec guarantees, so
	// there is no new attribute to give it (see gradient.frag)
	inst[11] = squircle > 2.0f ? squircle : 2.0f;
	for (int i = 0; i < FX_GRADIENT_MAX_COLORS; i++) {
		for (int c = 0; c < 4; c++) {
			inst[12 + 4 * i + c] = i < colors_size ?
				gradient->colors[4 * i + c] : 0.0f;
		}
	}
}

/* The rect path, and the shadow as a variant of it: a box shadow is the same
 * draw (the box, its rounded corners, the cutout) plus the analytic Gaussian
 * its fragment shader integrates. `blur_sigma` 0 draws a rectangle; the glow
 * is the same pipeline with the falloff distance instead of the Gaussian. */
static void render_pass_add_rect_blurred(struct wlr_vk_render_pass *pass,
		const struct wlr_render_rect_options *options, float blur_sigma,
		float glow_range, float glow_power) {
	VkCommandBuffer cb = pass->command_buffer->vk;
	bool shadow = blur_sigma > 0.0f;
	bool glow = glow_range > 0.0f && glow_power > 0.0f;
	bool shadow_pass = shadow || glow;
	// A gradient without stops draws nothing: the shader would clamp over an
	// empty array, so the draw is skipped instead (the GLES2 renderer does the
	// same).
	bool gradient = options->gradient != NULL &&
		options->gradient->colors != NULL && options->gradient->colors_size > 0;
	bool fx = shadow_pass || rect_fx_is_active(options);
	// A mesh (a warp) draws the rect as the caller's own triangles: the shapes
	// the fx block carries are then measured on the box the triangles came
	// from, so the mesh pipeline is the fx one with a vertex stream and the
	// fragment shader's MESH variant. A gradient has a pipeline of its own (its
	// stops do not fit in the push constants) and a MESH variant of that too:
	// the mesh's four floats take the place of the quad's rectangle, which is
	// what keeps both at the sixteen vertex attributes the spec guarantees.
	bool rect_mesh = !wlr_fx_mesh_is_empty(options->mesh);
	if (rect_mesh && !gradient) {
		fx = true;
	}
	// Rounded corners need blending to punch holes in the destination (the
	// same rule the GLES2 renderer follows), and the clear path cannot round
	// anything, so an fx rectangle always goes through the pipeline
	// A gradient always goes through the pipeline as well: the stops are
	// premultiplied, so premultiplied blending is the right one (and there is no
	// clear path for a gradient anyway).
	enum wlr_render_blend_mode blend_mode = fx ? WLR_RENDER_BLEND_MODE_PREMULTIPLIED :
		gradient ? WLR_RENDER_BLEND_MODE_PREMULTIPLIED : options->blend_mode;

	// Input color values are given in sRGB space. The shader expects them in the
	// space the pass composites in: linearised in a colour-managed pass (the
	// shader computes in linear and the output copy encodes), untouched in a
	// display-space one, which is what GLES2 is given as well.
	/* The shadow is the one draw whose alpha is not the color's: its coverage
	 * is the Gaussian mask, and the color only gives the tint (the GLES2
	 * shadow writes `color.rgb * mask` with `mask` as the alpha). The channels
	 * are therefore linearized as they are, without the premultiply split the
	 * rect path does, so that the same config color casts the same shadow on
	 * both renderers. */
	float draw_color[] = {
		options->color.r,
		options->color.g,
		options->color.b,
		options->color.a, // no conversion for alpha
	};
	if (!pass->display_space) {
		for (int i = 0; i < 3; i++) {
			draw_color[i] = shadow_pass ?
				color_to_linear(draw_color[i]) :
				color_to_linear_premult(draw_color[i], options->color.a);
		}
	}

	struct wlr_box box;
	wlr_render_rect_options_get_box(options, pass->render_buffer->wlr_buffer, &box);

	/* The hull of the deformed rect, in output pixels: the triangles of a mesh
	 * land outside the box, so the box is neither the clip nor what the pass
	 * says it drew. Kept for the quad path too, harmlessly (a quad's hull is
	 * its box). */
	struct wlr_box hull = box;
	if (rect_mesh && options->mesh->len > 0) {
		float min_x = 1.0f, min_y = 1.0f, max_x = 0.0f, max_y = 0.0f;
		for (size_t i = 0; i < options->mesh->len; i++) {
			const struct wlr_fx_mesh_vertex *v = &options->mesh->vertices[i];
			min_x = v->x < min_x ? v->x : min_x;
			min_y = v->y < min_y ? v->y : min_y;
			max_x = v->x > max_x ? v->x : max_x;
			max_y = v->y > max_y ? v->y : max_y;
		}
		hull.x = box.x + (int)(min_x * box.width);
		hull.y = box.y + (int)(min_y * box.height);
		hull.width = (int)((max_x - min_x) * box.width) + 1;
		hull.height = (int)((max_y - min_y) * box.height) + 1;
	}

	pixman_region32_t clip;
	if (rect_mesh) {
		/* The scene grows a warped node's visible region to the hull, and the
		 * triangles are the node's own shape: what comes in is already the
		 * region they can touch, so it is not cut back to the box */
		if (options->clip) {
			pixman_region32_init(&clip);
			pixman_region32_copy(&clip, options->clip);
		} else {
			pixman_region32_init_rect(&clip, hull.x, hull.y,
				(unsigned)hull.width, (unsigned)hull.height);
		}
		/* A scissor has to be inside the framebuffer */
		pixman_region32_intersect_rect(&clip, &clip, 0, 0,
			pass->render_buffer->wlr_buffer->width,
			pass->render_buffer->wlr_buffer->height);
	} else if (options->clip) {
		pixman_region32_init(&clip);
		pixman_region32_intersect_rect(&clip, options->clip,
			box.x, box.y, box.width, box.height);
	} else {
		pixman_region32_init_rect(&clip,
			box.x, box.y, box.width, box.height);
	}

	if (fx && !rect_mesh) {
		/* The interior of the client's rounded rect (or of the border ring
		 * clipped by its region) is cut out by the shader, so it is drawn
		 * and thrown away; skip it instead, which leaves one instance per
		 * remaining rectangle (see render/fx_shadow.h). A mesh is not cut
		 * that way: the hole is a box in the framebuffer's coordinates and
		 * the triangles do not follow it */
		struct wlr_box skip;
		if (fx_shadow_cutout_rect(&options->clipped_region, &skip)) {
			pixman_region32_t hole;
			pixman_region32_init_rect(&hole, skip.x, skip.y, skip.width, skip.height);
			pixman_region32_subtract(&clip, &clip, &hole);
			pixman_region32_fini(&hole);
		}
	}

	int clip_rects_len;
	const pixman_box32_t *clip_rects = pixman_region32_rectangles(&clip, &clip_rects_len);
	if (clip_rects_len == 0) {
		pixman_region32_fini(&clip);
		return;
	}

	switch (blend_mode) {
	case WLR_RENDER_BLEND_MODE_PREMULTIPLIED:;
		float proj[9], matrix[9];
		wlr_matrix_identity(proj);
		wlr_matrix_project_box(matrix, &box, WL_OUTPUT_TRANSFORM_NORMAL, proj);
		wlr_matrix_multiply(matrix, pass->projection, matrix);

		struct wlr_vk_pipeline *pipe = setup_get_or_create_pipeline(
			pass->render_setup,
			&(struct wlr_vk_pipeline_key) {
				.source = WLR_VK_SHADER_SOURCE_SINGLE_COLOR,
				.layout = {0},
				.blend_mode = blend_mode,
				.fx = fx,
				.box_shadow = shadow_pass,
				.gradient = gradient,
				.rect_mesh = rect_mesh,
			});
		if (!pipe) {
			pass->failed = true;
			break;
		}

		if (rect_mesh) {
			/* The vertices, and one instance of the per-instance record: a warp
			 * is one draw of one node, so its radii, its cutout and its stops are
			 * the same for every triangle of the mesh. */
			struct wlr_vk_buffer_span mesh_span = vulkan_get_stage_span(
				pass->renderer, options->mesh->len * 4 * sizeof(float), 16);
			const size_t mesh_instance_floats = gradient ?
				WLR_VK_GRADIENT_INSTANCE_FLOATS :
				shadow_pass ? WLR_VK_SHADOW_INSTANCE_FLOATS :
				WLR_VK_FX_INSTANCE_FLOATS;
			struct wlr_vk_buffer_span inst_span = mesh_span.buffer == NULL ?
				mesh_span : vulkan_get_stage_span(pass->renderer,
					mesh_instance_floats * sizeof(float), 16);
			if (mesh_span.buffer == NULL || inst_span.buffer == NULL) {
				pass->failed = true;
				break;
			}

			float *vertices = (float *)((char *)mesh_span.buffer->cpu_mapping +
				mesh_span.offset);
			for (size_t i = 0; i < options->mesh->len; i++) {
				const struct wlr_fx_mesh_vertex *v = &options->mesh->vertices[i];
				vertices[i * 4 + 0] = v->x;
				vertices[i * 4 + 1] = v->y;
				vertices[i * 4 + 2] = v->u;
				vertices[i * 4 + 3] = v->v;
			}
			float *inst = (float *)((char *)inst_span.buffer->cpu_mapping +
				inst_span.offset);
			if (gradient) {
				/* The record's first four floats are the quad's rectangle, and
				 * a mesh has none: they are filled all the same — the instance
				 * binding starts past them — and the rest is the gradient's own
				 * record, laid out as vulkan_fill_gradient_instance() says */
				inst[0] = 0.0f;
				inst[1] = 0.0f;
				inst[2] = 1.0f;
				inst[3] = 1.0f;
				vulkan_fill_gradient_instance(inst + 4, options->gradient, &box,
					pass->display_space, options->squircle);
				vulkan_fill_fx_instance(inst + 4 + 12 + 32, &box,
					&options->corners, &options->clipped_region);
			} else {
				vulkan_fill_fx_instance(inst, &box, &options->corners,
					&options->clipped_region);
				/* The mesh pipeline's instance binding starts at the box,
				 * not at the quad's rectangle (see rect_mesh_vert_attrs):
				 * the corner's shape and the vignette go one vec4 earlier
				 * than they do in a quad's record, where the rectangle is
				 * in front of them */
				vulkan_fill_fx_squircle(inst + 16, options->squircle);
				vulkan_fill_fx_vignette(inst + 16, options->vignette);
				if (shadow_pass) {
					/* .x is the sigma, .y/.z the glow range and power (the
					 * same record the quad path writes) */
					inst[24] = blur_sigma;
					inst[25] = glow_range;
					inst[26] = glow_power;
					inst[27] = 0.0f;
				}
			}
			render_pass_mark_box_updated(pass, &(pixman_box32_t){
				.x1 = hull.x, .y1 = hull.y,
				.x2 = hull.x + hull.width, .y2 = hull.y + hull.height,
			});

			struct wlr_vk_vert_pcr_data vert_pcr_data = {
				.uv_off = { 0, 0 },
				.uv_size = { 1, 1 },
			};
			pack_proj_matrix(matrix, vert_pcr_data.proj_packed);

			bind_pipeline(pass, pipe->vk);
			vkCmdPushConstants(cb, pipe->layout->vk,
				VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(vert_pcr_data),
				&vert_pcr_data);
			vkCmdPushConstants(cb, pipe->layout->vk,
				VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(vert_pcr_data),
				sizeof(float) * 4, draw_color);
			// Film grain, after the colour in the fragment range (shaders/quad.frag,
			// shaders/gradient.frag); 0 leaves the draw as it was
			vkCmdPushConstants(cb, pipe->layout->vk,
				VK_SHADER_STAGE_FRAGMENT_BIT, 64, sizeof(float),
				&options->grain);

			VkBuffer buffers[2] = {
				mesh_span.buffer->buffer, inst_span.buffer->buffer,
			};
			/* A gradient's record starts with the quad's rectangle, which its
			 * mesh pipeline does not declare: the instance binding starts right
			 * after it, so the attributes line up with the ones the quad reads */
			VkDeviceSize offsets[2] = { mesh_span.offset,
				inst_span.offset + (gradient ? sizeof(float) * 4 : 0) };
			vkCmdBindVertexBuffers(cb, 0, 2, buffers, offsets);

			/* The clip is the scissor here: triangles cannot be cut into
			 * the region's rectangles the way a quad can, so the mesh is
			 * drawn once per rectangle (the GLES2 mesh path does the same) */
			for (int i = 0; i < clip_rects_len; i++) {
				VkRect2D scissor;
				convert_pixman_box_to_vk_rect(&clip_rects[i], &scissor);
				vkCmdSetScissor(cb, 0, 1, &scissor);
				vkCmdDraw(cb, (uint32_t)options->mesh->len, 1, 0, 0);
			}
			/* ...and the whole buffer back, or the next draw of the pass is
			 * cut to the last rectangle of this one */
			vkCmdSetScissor(cb, 0, 1, &(VkRect2D){ .extent = {
				.width = (uint32_t)pass->render_buffer->wlr_buffer->width,
				.height = (uint32_t)pass->render_buffer->wlr_buffer->height,
			} });
			break;
		}

		const size_t instance_floats = gradient ? WLR_VK_GRADIENT_INSTANCE_FLOATS :
			shadow_pass ? WLR_VK_SHADOW_INSTANCE_FLOATS :
			fx ? WLR_VK_FX_INSTANCE_FLOATS : 4;
		const VkDeviceSize instance_size = instance_floats * sizeof(float);
		struct wlr_vk_buffer_span span = vulkan_get_stage_span(pass->renderer,
			clip_rects_len * instance_size, 16);
		if (!span.buffer) {
			pass->failed = true;
			break;
		}
		float *instance_data = (float *)((char *)span.buffer->cpu_mapping + span.offset);
		for (int i = 0; i < clip_rects_len; i++) {
			const pixman_box32_t *rect = &clip_rects[i];
			float *inst = instance_data + i * instance_floats;
			render_pass_mark_box_updated(pass, rect);
			inst[0] = (float)(rect->x1 - box.x) / box.width;
			inst[1] = (float)(rect->y1 - box.y) / box.height;
			inst[2] = (float)(rect->x2 - rect->x1) / box.width;
			inst[3] = (float)(rect->y2 - rect->y1) / box.height;
			if (gradient) {
				vulkan_fill_gradient_instance(inst + 4, options->gradient, &box,
					pass->display_space, options->squircle);
				vulkan_fill_fx_instance(inst + 4 + 12 + 32, &box,
					&options->corners, &options->clipped_region);
			} else if (fx) {
				vulkan_fill_fx_instance(inst + 4, &box, &options->corners,
					&options->clipped_region);
				vulkan_fill_fx_squircle(inst + 20, options->squircle);
				vulkan_fill_fx_vignette(inst + 20, options->vignette);
			}
			if (shadow_pass) {
				/* .x is the sigma, .y/.z the glow range and power: the shader
				 * reads the box, the radii and the cutout from the fx
				 * attributes, exactly like the rect path. */
				inst[24] = blur_sigma;
				inst[25] = glow_range;
				inst[26] = glow_power;
				inst[27] = 0.0f;
			}
		}

		struct wlr_vk_vert_pcr_data vert_pcr_data = {
			.uv_off = { 0, 0 },
			.uv_size = { 1, 1 },
		};
		pack_proj_matrix(matrix, vert_pcr_data.proj_packed);

		bind_pipeline(pass, pipe->vk);
		vkCmdPushConstants(cb, pipe->layout->vk,
			VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(vert_pcr_data), &vert_pcr_data);
		vkCmdPushConstants(cb, pipe->layout->vk,
			VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(vert_pcr_data), sizeof(float) * 4,
			draw_color);
		vkCmdPushConstants(cb, pipe->layout->vk,
			VK_SHADER_STAGE_FRAGMENT_BIT, 64, sizeof(float),
			&options->grain);

		VkDeviceSize vb_offset = span.offset;
		vkCmdBindVertexBuffers(cb, 0, 1, &span.buffer->buffer, &vb_offset);
		vkCmdDraw(cb, 4, clip_rects_len, 0, 0);
		break;
	case WLR_RENDER_BLEND_MODE_NONE:;
		VkClearAttachment clear_att = {
			.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.colorAttachment = 0,
			.clearValue.color.float32 = {
				draw_color[0],
				draw_color[1],
				draw_color[2],
				draw_color[3],
			},
		};
		VkClearRect clear_rect = {
			.layerCount = 1,
		};
		for (int i = 0; i < clip_rects_len; i++) {
			const pixman_box32_t *rect = &clip_rects[i];
			render_pass_mark_box_updated(pass, rect);
			convert_pixman_box_to_vk_rect(rect, &clear_rect.rect);
			vkCmdClearAttachments(cb, 1, &clear_att, 1, &clear_rect);
		}
		break;
	}

	pixman_region32_fini(&clip);
}

static void render_pass_add_rect(struct wlr_render_pass *wlr_pass,
		const struct wlr_render_rect_options *options) {
	render_pass_add_rect_blurred(get_render_pass(wlr_pass), options, 0.0f,
		0.0f, 0.0f);
}

static void render_pass_add_box_shadow(struct wlr_render_pass *wlr_pass,
		const struct wlr_box_shadow_options *options) {
	render_pass_add_rect_blurred(get_render_pass(wlr_pass), &options->base,
		options->blur_sigma, options->glow_range, options->glow_power);
}

// A 2x3 matrix from the undeformed point of a mesh's destination box (0..1, in
// the output buffer's orientation) to the texture's coordinates, with the
// source box and texture transform the quad path applies. Encoded in the six
// floats the vertex push constants reserve after the projection: uv_off holds
// row 0, uv_size row 1 and padding the translation.
static void mesh_texture_matrix(float out[6],
		enum wl_output_transform transform, const struct wlr_fbox *src) {
	float m[9];
	wlr_matrix_identity(m);
	wlr_matrix_translate(m, src->x, src->y);
	wlr_matrix_scale(m, src->width, src->height);
	wlr_matrix_translate(m, 0.5f, 0.5f);
	if (transform & WL_OUTPUT_TRANSFORM_90) {
		wlr_matrix_transform(m, wlr_output_transform_invert(transform));
	} else {
		wlr_matrix_transform(m, transform);
	}
	wlr_matrix_translate(m, -0.5f, -0.5f);
	out[0] = m[0];
	out[1] = m[1];
	out[2] = m[3];
	out[3] = m[4];
	out[4] = m[2];
	out[5] = m[5];
}

static void render_pass_add_texture(struct wlr_render_pass *wlr_pass,
		const struct wlr_render_texture_options *options) {
	struct wlr_vk_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_vk_renderer *renderer = pass->renderer;
	VkCommandBuffer cb = pass->command_buffer->vk;
	bool fx = fx_is_active(&options->corners, &options->clipped_region) ||
		!fx_color_filter_is_identity(options->color_filter);

	// A mesh draws the quad's triangles: the rounded corners, the cutout and
	// the colour filter still describe the box the triangles came from, and the
	// mesh pipeline measures them on the point each vertex carried (see
	// texture.frag's MESH). Dropping them here squared a window off for as long
	// as its drag lasted
	bool mesh = !wlr_fx_mesh_is_empty(options->mesh);

	struct wlr_vk_texture *texture = vulkan_get_texture(options->texture);
	assert(texture->renderer == renderer);

	if (texture->dmabuf_imported && !texture->owned) {
		// Store this texture in the list of textures that need to be
		// acquired before rendering and released after rendering.
		// We don't do it here immediately since barriers inside
		// a renderpass are suboptimal (would require additional renderpass
		// dependency and potentially multiple barriers) and it's
		// better to issue one barrier for all used textures anyways.
		texture->owned = true;
		assert(texture->foreign_link.prev == NULL);
		assert(texture->foreign_link.next == NULL);
		wl_list_insert(&renderer->foreign_textures, &texture->foreign_link);
	}

	struct wlr_fbox src_box;
	wlr_render_texture_options_get_src_box(options, &src_box);
	struct wlr_box dst_box;
	wlr_render_texture_options_get_dst_box(options, &dst_box);
	float alpha = wlr_render_texture_options_get_alpha(options);

	float proj[9], matrix[9];
	wlr_matrix_identity(proj);
	wlr_matrix_project_box(matrix, &dst_box,
		mesh ? WL_OUTPUT_TRANSFORM_NORMAL : options->transform, proj);
	wlr_matrix_multiply(matrix, pass->projection, matrix);

	pixman_region32_t clip;
	if (options->clip) {
		pixman_region32_init(&clip);
		pixman_region32_intersect_rect(&clip, options->clip,
			dst_box.x, dst_box.y, dst_box.width, dst_box.height);
	} else {
		pixman_region32_init_rect(&clip,
			dst_box.x, dst_box.y, dst_box.width, dst_box.height);
	}
	int clip_rects_len;
	const pixman_box32_t *clip_rects = pixman_region32_rectangles(&clip, &clip_rects_len);
	if (clip_rects_len == 0) {
		pixman_region32_fini(&clip);
		return;
	}

	const size_t instance_floats = fx ? WLR_VK_FX_INSTANCE_FLOATS : 4;
	const VkDeviceSize instance_size = instance_floats * sizeof(float);
	// A mesh is a vertex stream (x, y, u, v per vertex) instead of one instance
	// per clipped rectangle. With effects on, one instance record follows the
	// triangles: a warp is one draw of one node, so its radii, its cutout and
	// its corner shape are the same for every triangle of the mesh
	VkDeviceSize stage_size = mesh ?
		options->mesh->len * 4 * sizeof(float) +
			(fx ? instance_size : 0) :
		clip_rects_len * instance_size;
	struct wlr_vk_buffer_span span = vulkan_get_stage_span(renderer,
		stage_size, 16);
	if (!span.buffer) {
		pixman_region32_fini(&clip);
		pass->failed = true;
		return;
	}

	struct wlr_vk_vert_pcr_data vert_pcr_data = {
		.uv_off = {
			src_box.x / options->texture->width,
			src_box.y / options->texture->height,
		},
		.uv_size = {
			src_box.width / options->texture->width,
			src_box.height / options->texture->height,
		},
	};
	if (mesh) {
		// The mesh's uv is the undeformed box point (already rotated into the
		// buffer); the texture's coordinates come from the source box inset by
		// half a texel (the old mesh builder's inset, kept so a stretched cell
		// at an edge cannot smear a whole texel) and the same transform the
		// quad path uses.
		const float tex_width = options->texture->width;
		const float tex_height = options->texture->height;
		struct wlr_fbox mesh_src = {
			.x = (src_box.x + 0.5) / tex_width,
			.y = (src_box.y + 0.5) / tex_height,
			.width = src_box.width > 1.0 ?
				(src_box.width - 1.0) / tex_width : src_box.width / tex_width,
			.height = src_box.height > 1.0 ?
				(src_box.height - 1.0) / tex_height :
				src_box.height / tex_height,
		};
		float tex_matrix[6];
		mesh_texture_matrix(tex_matrix, options->transform, &mesh_src);
		vert_pcr_data.uv_off[0] = tex_matrix[0];
		vert_pcr_data.uv_off[1] = tex_matrix[1];
		vert_pcr_data.uv_size[0] = tex_matrix[2];
		vert_pcr_data.uv_size[1] = tex_matrix[3];
		vert_pcr_data.padding[0] = tex_matrix[4];
		vert_pcr_data.padding[1] = tex_matrix[5];
	}
	pack_proj_matrix(matrix, vert_pcr_data.proj_packed);

	enum wlr_color_transfer_function tf = options->transfer_function;
	if (pass->display_space) {
		// The target is encoded in the space of the values themselves, so the
		// encoding the caller declares is not undone: this is the texture GLES2
		// samples, and GLES2 has no transfer function at all. Undoing it and not
		// re-applying it is what made a client's window come out darker here.
		tf = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
	} else if (tf == 0) {
		tf = WLR_COLOR_TRANSFER_FUNCTION_GAMMA22;
	}

	bool srgb_image_view = false;
	enum wlr_vk_texture_transform tex_transform = 0;
	switch (tf) {
	case WLR_COLOR_TRANSFER_FUNCTION_SRGB:
		if (texture->using_mutable_srgb) {
			tex_transform = WLR_VK_TEXTURE_TRANSFORM_IDENTITY;
			srgb_image_view = true;
		} else {
			tex_transform = WLR_VK_TEXTURE_TRANSFORM_SRGB;
		}
		break;
	case WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR:
		tex_transform = WLR_VK_TEXTURE_TRANSFORM_IDENTITY;
		break;
	case WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ:
		tex_transform = WLR_VK_TEXTURE_TRANSFORM_ST2084_PQ;
		break;
	case WLR_COLOR_TRANSFER_FUNCTION_GAMMA22:
		tex_transform = WLR_VK_TEXTURE_TRANSFORM_GAMMA22;
		break;
	case WLR_COLOR_TRANSFER_FUNCTION_BT1886:
		tex_transform = WLR_VK_TEXTURE_TRANSFORM_BT1886;
		break;
	}

	enum wlr_color_encoding color_encoding = options->color_encoding;
	bool is_ycbcr = vulkan_format_is_ycbcr(texture->format);
	if (is_ycbcr && color_encoding == WLR_COLOR_ENCODING_NONE) {
		color_encoding = WLR_COLOR_ENCODING_BT601;
	}

	enum wlr_color_range color_range = options->color_range;
	if (is_ycbcr && color_range == WLR_COLOR_RANGE_NONE) {
		color_range = WLR_COLOR_RANGE_LIMITED;
	}

	struct wlr_vk_pipeline *pipe = setup_get_or_create_pipeline(
		pass->render_setup,
		&(struct wlr_vk_pipeline_key) {
			.source = WLR_VK_SHADER_SOURCE_TEXTURE,
			.layout = {
				.ycbcr = {
					.format = is_ycbcr ? texture->format : NULL,
					.encoding = color_encoding,
					.range = color_range,
				},
				.filter_mode = options->filter_mode,
			},
			.texture_transform = tex_transform,
			.mesh = mesh,
			// Rounded corners need blending to punch holes in the
			// destination, exactly like the GLES2 renderer
			.blend_mode = fx ? WLR_RENDER_BLEND_MODE_PREMULTIPLIED :
				(!texture->has_alpha && alpha == 1.0 ?
				WLR_RENDER_BLEND_MODE_NONE : options->blend_mode),
			.fx = fx,
		});
	if (!pipe) {
		pixman_region32_fini(&clip);
		pass->failed = true;
		return;
	}

	struct wlr_vk_texture_view *view =
		vulkan_texture_get_or_create_view(texture, pipe->layout, srgb_image_view);
	if (!view) {
		pixman_region32_fini(&clip);
		pass->failed = true;
		return;
	}

	float color_matrix[9];
	if (options->primaries != NULL) {
		struct wlr_color_primaries srgb;
		wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);

		wlr_color_primaries_transform_absolute_colorimetric(options->primaries,
			&srgb, color_matrix);
	} else {
		wlr_matrix_identity(color_matrix);
	}

	float luminance_multiplier = 1;
	if (options->luminance_multiplier != NULL) {
		luminance_multiplier = *options->luminance_multiplier;
	}

	struct wlr_vk_frag_texture_pcr_data frag_pcr_data = {
		.alpha = alpha,
		.luminance_multiplier = luminance_multiplier,
		.force_opaque = options->force_opaque != NULL
			? *options->force_opaque : 0.0f,
	};
	encode_color_matrix(color_matrix, frag_pcr_data.matrix);

	bind_pipeline(pass, pipe->vk);

	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
		pipe->layout->vk, 0, 1, &view->ds, 0, NULL);

	vkCmdPushConstants(cb, pipe->layout->vk,
		VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(vert_pcr_data), &vert_pcr_data);
	vkCmdPushConstants(cb, pipe->layout->vk,
		VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(vert_pcr_data),
		sizeof(frag_pcr_data), &frag_pcr_data);

	float *instance_data = (float *)((char *)span.buffer->cpu_mapping + span.offset);
	if (mesh) {
		struct wlr_box box = dst_box;
		render_pass_mark_box_updated(pass, &(pixman_box32_t){
			.x1 = box.x, .y1 = box.y,
			.x2 = box.x + box.width, .y2 = box.y + box.height,
		});
		for (size_t i = 0; i < options->mesh->len; i++) {
			const struct wlr_fx_mesh_vertex *v = &options->mesh->vertices[i];
			instance_data[i * 4 + 0] = v->x;
			instance_data[i * 4 + 1] = v->y;
			instance_data[i * 4 + 2] = v->u;
			instance_data[i * 4 + 3] = v->v;
		}
		if (fx) {
			float *inst = instance_data + options->mesh->len * 4;
			vulkan_fill_fx_instance(inst, &dst_box, &options->corners,
				&options->clipped_region);
			// The mesh binding starts at the box, so the corner's shape is one
			// vec4 earlier than in a quad's record (see the rect mesh above)
			vulkan_fill_fx_squircle(inst + 16, options->squircle);
			// A texture is not a rect: a vignette is the rect's option, and
			// the three floats it would use are the colour filter's
			vulkan_fill_fx_color_filter(inst + 16, options->color_filter);
		}
	} else for (int i = 0; i < clip_rects_len; i++) {
		const pixman_box32_t *rect = &clip_rects[i];
		render_pass_mark_box_updated(pass, rect);

		struct wlr_fbox norm = {
			.x = (double)(rect->x1 - dst_box.x) / dst_box.width,
			.y = (double)(rect->y1 - dst_box.y) / dst_box.height,
			.width = (double)(rect->x2 - rect->x1) / dst_box.width,
			.height = (double)(rect->y2 - rect->y1) / dst_box.height,
		};

		if (options->transform != WL_OUTPUT_TRANSFORM_NORMAL) {
			wlr_fbox_transform(&norm, &norm, options->transform, 1.0, 1.0);
		}

		float *inst = instance_data + i * instance_floats;
		inst[0] = (float)norm.x;
		inst[1] = (float)norm.y;
		inst[2] = (float)norm.width;
		inst[3] = (float)norm.height;
		if (fx) {
			vulkan_fill_fx_instance(inst + 4, &dst_box, &options->corners,
				&options->clipped_region);
			vulkan_fill_fx_squircle(inst + 20, options->squircle);
			// A texture is not a rect: a vignette is the rect's option, and
			// the three floats it would use are the colour filter's
			vulkan_fill_fx_color_filter(inst + 20, options->color_filter);
		}
	}
	pixman_region32_fini(&clip);

	if (mesh && fx) {
		// The triangles and the fx record are one span, bound as two streams:
		// one per vertex, one for the whole draw
		VkDeviceSize offsets[2] = {
			span.offset,
			span.offset + options->mesh->len * 4 * sizeof(float),
		};
		vkCmdBindVertexBuffers(cb, 0, 1, &span.buffer->buffer, &offsets[0]);
		vkCmdBindVertexBuffers(cb, 1, 1, &span.buffer->buffer, &offsets[1]);
	} else {
		VkDeviceSize vb_offset = span.offset;
		vkCmdBindVertexBuffers(cb, 0, 1, &span.buffer->buffer, &vb_offset);
	}
	if (mesh) {
		// One draw of the triangles, under the scissor the pass already has:
		// the clip region is gone by now (pixman_region32_fini above), and a
		// mesh cannot be cut into its rectangles anyway (the rect mesh path
		// scissor per rectangle; a texture's mesh is one node's own shape)
		vkCmdDraw(cb, (uint32_t)options->mesh->len, 1, 0, 0);
	} else {
		vkCmdDraw(cb, 4, clip_rects_len, 0, 0);
	}

	texture->last_used_cb = pass->command_buffer;

	if (texture->dmabuf_imported || (options != NULL && options->wait_timeline != NULL)) {
		struct wlr_vk_render_pass_texture *pass_texture =
			wl_array_add(&pass->textures, sizeof(*pass_texture));
		if (pass_texture == NULL) {
			pass->failed = true;
			return;
		}

		struct wlr_drm_syncobj_timeline *wait_timeline = NULL;
		uint64_t wait_point = 0;
		if (options != NULL && options->wait_timeline != NULL) {
			wait_timeline = wlr_drm_syncobj_timeline_ref(options->wait_timeline);
			wait_point = options->wait_point;
		}

		*pass_texture = (struct wlr_vk_render_pass_texture){
			.texture = texture,
			.wait_timeline = wait_timeline,
			.wait_point = wait_point,
		};
	}
}

#ifdef WLR_HAS_FX

static void render_pass_add_blur(struct wlr_render_pass *wlr_pass,
		const struct wlr_blur_options *options, struct wlr_output *output) {
	vulkan_fx_add_blur(get_render_pass(wlr_pass), options, output);
}

static bool render_pass_add_optimized_blur(struct wlr_render_pass *wlr_pass,
		const struct wlr_blur_cache_options *options, struct wlr_output *output) {
	return vulkan_fx_add_optimized_blur(get_render_pass(wlr_pass), options,
		output);
}

static void render_pass_save_region(struct wlr_render_pass *wlr_pass,
		const pixman_region32_t *region, struct wlr_output *output) {
	vulkan_fx_save_region(get_render_pass(wlr_pass), region, output);
}

static void render_pass_restore_region(struct wlr_render_pass *wlr_pass,
		const pixman_region32_t *region, struct wlr_output *output) {
	vulkan_fx_restore_region(get_render_pass(wlr_pass), region, output);
}

#else

/* Effects built out (-Dfx=disabled): the entry points still exist, so the pass
 * interface is identical, and drawing one does nothing. */

static void render_pass_add_blur(struct wlr_render_pass *wlr_pass,
		const struct wlr_blur_options *options, struct wlr_output *output) {
}

static bool render_pass_add_optimized_blur(struct wlr_render_pass *wlr_pass,
		const struct wlr_blur_cache_options *options, struct wlr_output *output) {
	return false;
}

static void render_pass_save_region(struct wlr_render_pass *wlr_pass,
		const pixman_region32_t *region, struct wlr_output *output) {
}

static void render_pass_restore_region(struct wlr_render_pass *wlr_pass,
		const pixman_region32_t *region, struct wlr_output *output) {
}

#endif

static bool render_pass_submit(struct wlr_render_pass *wlr_pass) {
#ifdef TRACY_ENABLE
	TRACY_ZONE_BEGIN(submit_ctx, "render_pass_submit");
	TRACY_ZONE_COLOR(submit_ctx, 0x00ff00);
	// Hand Tracy the timestamps of the submissions the GPU has finished; the
	// ones of this frame are still in flight and stay queued
	struct wlr_vk_render_pass *pass = wl_container_of(wlr_pass, pass, base);
	struct tracy_gpu_context *tracy = pass->renderer->tracy;
	wlr_vk_tracy_gpu_context_collect(tracy);
#endif

	// Frees the pass on success
	bool ok = render_pass_submit_impl(wlr_pass);

#ifdef TRACY_ENABLE
	if (ok) {
		// The zones of this pass are in the queue now; the next collect may poll
		// them
		wlr_vk_tracy_gpu_context_submitted(tracy);
	}
	TRACY_ZONE_END(submit_ctx);
#endif

	return ok;
}

static const struct wlr_render_pass_impl render_pass_impl = {
	.submit = render_pass_submit,
	.add_rect = render_pass_add_rect,
	.add_texture = render_pass_add_texture,
	.add_box_shadow = render_pass_add_box_shadow,
	.add_blur = render_pass_add_blur,
	.add_optimized_blur = render_pass_add_optimized_blur,
	.save_region = render_pass_save_region,
	.restore_region = render_pass_restore_region,
};


void vk_color_transform_destroy(struct wlr_addon *addon) {
	struct wlr_vk_renderer *renderer = (struct wlr_vk_renderer *)addon->owner;
	struct wlr_vk_color_transform *transform = wl_container_of(addon, transform, addon);

	VkDevice dev = renderer->dev->dev;
	if (transform->lut_3d.image) {
		vkDestroyImage(dev, transform->lut_3d.image, NULL);
		vkDestroyImageView(dev, transform->lut_3d.image_view, NULL);
		vkFreeMemory(dev, transform->lut_3d.memory, NULL);
		vulkan_free_ds(renderer, transform->lut_3d.ds_pool, transform->lut_3d.ds);
	}

	wl_list_remove(&transform->link);
	wlr_addon_finish(&transform->addon);
	free(transform);
}

static bool create_3d_lut_image(struct wlr_vk_renderer *renderer,
		struct wlr_color_transform *tr, size_t dim_len,
		VkImage *image, VkImageView *image_view,
		VkDeviceMemory *memory, VkDescriptorSet *ds,
		struct wlr_vk_descriptor_pool **ds_pool) {
	VkDevice dev = renderer->dev->dev;
	VkResult res;

	*image = VK_NULL_HANDLE;
	*memory = VK_NULL_HANDLE;
	*image_view = VK_NULL_HANDLE;
	*ds = VK_NULL_HANDLE;
	*ds_pool = NULL;

	// R32G32B32 is not a required Vulkan format
	// TODO: use it when available
	VkFormat format = VK_FORMAT_R32G32B32A32_SFLOAT;

	VkImageCreateInfo img_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType = VK_IMAGE_TYPE_3D,
		.format = format,
		.mipLevels = 1,
		.arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
		.extent = (VkExtent3D) { dim_len, dim_len, dim_len },
		.tiling = VK_IMAGE_TILING_OPTIMAL,
		.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
	};
	res = vkCreateImage(dev, &img_info, NULL, image);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkCreateImage failed", res);
		return false;
	}

	VkMemoryRequirements mem_reqs = {0};
	vkGetImageMemoryRequirements(dev, *image, &mem_reqs);

	int mem_type_index = vulkan_find_mem_type(renderer->dev,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, mem_reqs.memoryTypeBits);
	if (mem_type_index == -1) {
		wlr_log(WLR_ERROR, "Failed to find suitable memory type");
		goto fail_image;
	}

	VkMemoryAllocateInfo mem_info = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = mem_reqs.size,
		.memoryTypeIndex = mem_type_index,
	};
	res = vkAllocateMemory(dev, &mem_info, NULL, memory);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkAllocateMemory failed", res);
		goto fail_image;
	}

	res = vkBindImageMemory(dev, *image, *memory, 0);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkBindMemory failed", res);
		goto fail_memory;
	}

	VkImageViewCreateInfo view_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.viewType = VK_IMAGE_VIEW_TYPE_3D,
		.format = format,
		.components.r = VK_COMPONENT_SWIZZLE_IDENTITY,
		.components.g = VK_COMPONENT_SWIZZLE_IDENTITY,
		.components.b = VK_COMPONENT_SWIZZLE_IDENTITY,
		.components.a = VK_COMPONENT_SWIZZLE_IDENTITY,
		.subresourceRange = (VkImageSubresourceRange) {
			.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.baseMipLevel = 0,
			.levelCount = 1,
			.baseArrayLayer = 0,
			.layerCount = 1,
		},
		.image = *image,
	};
	res = vkCreateImageView(dev, &view_info, NULL, image_view);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkCreateImageView failed", res);
		goto fail_image;
	}

	size_t bytes_per_block = 4 * sizeof(float);
	size_t size = dim_len * dim_len * dim_len * bytes_per_block;
	struct wlr_vk_buffer_span span = vulkan_get_stage_span(renderer,
		size, bytes_per_block);
	if (!span.buffer || span.size != size) {
		wlr_log(WLR_ERROR, "Failed to retrieve staging buffer");
		goto fail_imageview;
	}

	float sample_range = 1.0f / (dim_len - 1);
	char *map = (char *)span.buffer->cpu_mapping + span.offset;
	float *dst = (float *)map;
	for (size_t b_index = 0; b_index < dim_len; b_index++) {
		for (size_t g_index = 0; g_index < dim_len; g_index++) {
			for (size_t r_index = 0; r_index < dim_len; r_index++) {
				size_t sample_index = r_index + dim_len * g_index + dim_len * dim_len * b_index;
				size_t dst_offset = 4 * sample_index;

				float rgb_in[3] = {
					r_index * sample_range,
					g_index * sample_range,
					b_index * sample_range,
				};
				float rgb_out[3];
				wlr_color_transform_eval(tr, rgb_out, rgb_in);

				dst[dst_offset] = rgb_out[0];
				dst[dst_offset + 1] = rgb_out[1];
				dst[dst_offset + 2] = rgb_out[2];
				dst[dst_offset + 3] = 1.0;
			}
		}
	}

	VkCommandBuffer cb = vulkan_record_stage_cb(renderer);
	vulkan_change_layout(cb, *image,
		VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_TRANSFER_WRITE_BIT);
	VkBufferImageCopy copy = {
		.bufferOffset = span.offset,
		.imageExtent.width = dim_len,
		.imageExtent.height = dim_len,
		.imageExtent.depth = dim_len,
		.imageSubresource.layerCount = 1,
		.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
	};
	vkCmdCopyBufferToImage(cb, span.buffer->buffer, *image,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
	vulkan_change_layout(cb, *image,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, VK_ACCESS_SHADER_READ_BIT);

	*ds_pool = vulkan_alloc_texture_ds(renderer,
		renderer->output_ds_lut3d_layout, ds);
	if (!*ds_pool) {
		wlr_log(WLR_ERROR, "Failed to allocate descriptor");
		goto fail_imageview;
	}

	VkDescriptorImageInfo ds_img_info = {
		.imageView = *image_view,
		.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
	};
	VkWriteDescriptorSet ds_write = {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.descriptorCount = 1,
		.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		.dstSet = *ds,
		.pImageInfo = &ds_img_info,
	};
	vkUpdateDescriptorSets(dev, 1, &ds_write, 0, NULL);

	return true;

fail_imageview:
	vkDestroyImageView(dev, *image_view, NULL);
fail_memory:
	vkFreeMemory(dev, *memory, NULL);
fail_image:
	vkDestroyImage(dev, *image, NULL);
	return false;
}

static struct wlr_vk_color_transform *vk_color_transform_create(
		struct wlr_vk_renderer *renderer, struct wlr_color_transform *transform) {
	struct wlr_vk_color_transform *vk_transform =
		calloc(1, sizeof(*vk_transform));
	if (!vk_transform) {
		return NULL;
	}

	bool need_lut = !unwrap_color_transform(transform, vk_transform->color_matrix,
		&vk_transform->inverse_eotf);

	if (need_lut) {
		vk_transform->lut_3d.dim = 33;
		if (!create_3d_lut_image(renderer, transform,
				vk_transform->lut_3d.dim,
				&vk_transform->lut_3d.image,
				&vk_transform->lut_3d.image_view,
				&vk_transform->lut_3d.memory,
				&vk_transform->lut_3d.ds,
				&vk_transform->lut_3d.ds_pool)) {
			free(vk_transform);
			return NULL;
		}
	}

	wlr_addon_init(&vk_transform->addon, &transform->addons,
		renderer, &vk_color_transform_impl);
	wl_list_insert(&renderer->color_transforms, &vk_transform->link);

	return vk_transform;
}


static const struct wlr_addon_interface vk_color_transform_impl = {
	"vk_color_transform",
	.destroy = vk_color_transform_destroy,
};

struct wlr_vk_render_pass *vulkan_begin_render_pass(struct wlr_vk_renderer *renderer,
		struct wlr_vk_render_buffer *buffer, const struct wlr_buffer_pass_options *options) {
	uint32_t inv_eotf;
	// A pass composites either in the space its target is encoded in (display
	// space) or, when the compositor asks for one, through a colour transform.
	bool display_space = options == NULL || options->color_transform == NULL;
	if (options != NULL && options->color_transform != NULL) {
		if (options->color_transform->type == WLR_COLOR_TRANSFORM_INVERSE_EOTF) {
			struct wlr_color_transform_inverse_eotf *tr =
				wlr_color_transform_inverse_eotf_from_base(options->color_transform);
			inv_eotf = tr->tf;
		} else {
			// Color transform is not an inverse EOTF
			inv_eotf = 0;
		}
	} else {
		// Upstream's default is an inverse gamma 2.2: the draws linearise their
		// inputs, the blend image holds linear light and the copy to the target
		// encodes. This fork composites in the display space instead, like GLES2 and
		// the effect programs do, so that a translucent pixel lands on the same value
		// on both renderers (docs/design-decisions/renderer-divergences.md). The
		// blend image is kept: the effects that read it (the blur chain, the
		// animation fade) work in the display space here as well.
		inv_eotf = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
	}

	// A linear target is one the transform above *asked* for; without a transform
	// the pass goes through the blend image, copy it out unchanged.
	bool using_linear_pathway = !display_space &&
		inv_eotf == WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
	bool using_srgb_pathway = inv_eotf == WLR_COLOR_TRANSFER_FUNCTION_SRGB &&
		buffer->srgb.out.framebuffer != VK_NULL_HANDLE;
	bool using_two_pass_pathway = !using_linear_pathway && !using_srgb_pathway;

	if (using_linear_pathway && !buffer->linear.out.image_view) {
		struct wlr_dmabuf_attributes attribs;
		wlr_buffer_get_dmabuf(buffer->wlr_buffer, &attribs);
		if (!vulkan_setup_one_pass_framebuffer(buffer, &attribs, false)) {
			wlr_log(WLR_ERROR, "Failed to set up blend image");
			return NULL;
		}
	}

	if (using_two_pass_pathway) {
		if (options != NULL && options->color_transform != NULL &&
				!get_color_transform(options->color_transform, renderer)) {
			/* Try to create a new color transform */
			if (!vk_color_transform_create(renderer, options->color_transform)) {
				wlr_log(WLR_ERROR, "Failed to create color transform");
				return NULL;
			}
		}

		if (!buffer->two_pass.out.image_view) {
			struct wlr_dmabuf_attributes attribs;
			wlr_buffer_get_dmabuf(buffer->wlr_buffer, &attribs);
			if (!vulkan_setup_two_pass_framebuffer(buffer, &attribs)) {
				wlr_log(WLR_ERROR, "Failed to set up blend image");
				return NULL;
			}
		}
	}

	struct wlr_vk_render_format_setup *render_setup;
	struct wlr_vk_render_buffer_out *buffer_out;
	if (using_two_pass_pathway) {
		render_setup = buffer->two_pass.render_setup;
		buffer_out = &buffer->two_pass.out;
	} else if (using_srgb_pathway) {
		render_setup = buffer->srgb.render_setup;
		buffer_out = &buffer->srgb.out;
	} else if (using_linear_pathway) {
		render_setup = buffer->linear.render_setup;
		buffer_out = &buffer->linear.out;
	} else {
		abort(); // unreachable
	}

	struct wlr_vk_render_pass *pass = calloc(1, sizeof(*pass));
	if (pass == NULL) {
		return NULL;
	}

	wlr_render_pass_init(&pass->base, &render_pass_impl);
	pass->renderer = renderer;
	pass->two_pass = using_two_pass_pathway;
	pass->display_space = display_space;
	if (options != NULL && options->color_transform != NULL) {
		pass->color_transform = wlr_color_transform_ref(options->color_transform);
	}
	if (options != NULL && options->signal_timeline != NULL) {
		pass->signal_timeline = wlr_drm_syncobj_timeline_ref(options->signal_timeline);
		pass->signal_point = options->signal_point;
	}

	rect_union_init(&pass->updated_region);

	struct wlr_vk_command_buffer *cb = vulkan_acquire_command_buffer(renderer);
	if (cb == NULL) {
		render_pass_destroy(pass);
		return NULL;
	}

	VkCommandBufferBeginInfo begin_info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
	};
	VkResult res = vkBeginCommandBuffer(cb->vk, &begin_info);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkBeginCommandBuffer", res);
		vulkan_reset_command_buffer(cb);
		render_pass_destroy(pass);
		return NULL;
	}

	if (!renderer->dummy3d_image_transitioned) {
		renderer->dummy3d_image_transitioned = true;
		vulkan_change_layout(cb->vk, renderer->dummy3d_image,
			VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
			0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
			VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, VK_ACCESS_SHADER_READ_BIT);
	}

	struct wlr_vk_render_timer *timer = NULL;
	if (options != NULL && options->timer != NULL) {
		timer = wl_container_of(options->timer, timer, base);
		vkCmdResetQueryPool(cb->vk, timer->query_pool, 0, 2);
		vkCmdWriteTimestamp(cb->vk, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
			timer->query_pool, 0);
	}

	int width = buffer->wlr_buffer->width;
	int height = buffer->wlr_buffer->height;
	VkRect2D rect = { .extent = { width, height } };

	bool blend_first_use = pass->two_pass && !buffer->two_pass.blend_transitioned;
	VkClearValue clear_value = {0};
	VkRenderPassBeginInfo rp_info = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderArea = rect,
		.clearValueCount = blend_first_use ? 1 : 0,
		.pClearValues = blend_first_use ? &clear_value : NULL,
		.renderPass = blend_first_use ?
			render_setup->render_pass_clear : render_setup->render_pass,
		.framebuffer = buffer_out->framebuffer,
	};
	vkCmdBeginRenderPass(cb->vk, &rp_info, VK_SUBPASS_CONTENTS_INLINE);

	vkCmdSetViewport(cb->vk, 0, 1, &(VkViewport){
		.width = width,
		.height = height,
		.maxDepth = 1,
	});
	vkCmdSetScissor(cb->vk, 0, 1, &rect);

	matrix_projection(pass->projection, width, height);

	wlr_buffer_lock(buffer->wlr_buffer);
	pass->render_buffer = buffer;
	pass->render_buffer_out = buffer_out;
	pass->render_setup = render_setup;
	pass->command_buffer = cb;
	pass->timer = timer;
	return pass;
}
