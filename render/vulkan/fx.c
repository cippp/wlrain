/*
 * Effects that read back what the render pass has drawn so far: the blur, the
 * cached (optimized) blur and the save/restore of a region around a redraw.
 *
 * GLES2 reads the framebuffer it is drawing into, which Vulkan does not allow:
 * an attachment cannot be sampled while it is bound for rendering. The two-pass
 * render pass already keeps the composition in a 16F blend image (see
 * vulkan_setup_two_pass_framebuffer), so a blur suspends the render pass, reads
 * the blend image as a texture, runs the chain in offscreen images and then
 * draws the result back into the blend image. The command buffer keeps
 * recording: the pass is ended and begun again on the same buffer, with LOAD,
 * so nothing that was already drawn is lost.
 *
 * The chain itself is the dual-Kawase filter of render/gles2/shaders/blur*.frag
 * ported one to one (see shaders/blur*.frag): every image is the size of the
 * target, the downsampling comes from sampling at twice the written position,
 * and the clip is scaled per level.
 *
 * The renderer only takes this path for the two-pass render pass, whose blend
 * image is created with VK_IMAGE_USAGE_SAMPLED_BIT. The one-pass paths render
 * straight onto the output image, which the compositor allocates without a
 * sampled usage, so a blur there is skipped instead of failing the frame.
 */

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <pixman.h>
#include <wlr/render/pass.h>
#include <wlr/render/tracy.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/addon.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>

#include "render/fx_animation.h"
#include "render/fx_blur.h"
#include "render/fx_failures.h"
#include "render/vulkan.h"
#include "util/matrix.h"

#define FX_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT
/* The chain of a display-space pass stays 8-bit, like the GLES2 targets: what
 * it holds are display values, with no color transform to keep. The pass with
 * a color transform keeps FX_FORMAT. */
#define FX_FORMAT_DISPLAY VK_FORMAT_R8G8B8A8_UNORM

static const struct wlr_addon_interface fx_addon_impl;

/* An offscreen image the effects render into, with everything needed to draw
 * into it and to sample it. The images stay in VK_IMAGE_LAYOUT_GENERAL (the
 * layout wlroots keeps imported buffers in), so a chain step only needs a
 * barrier, never a transition. */
struct wlr_vk_fx_target {
	VkImage image;
	VkImageView view;
	VkDeviceMemory memory;
	VkFramebuffer framebuffer;
	VkDescriptorSet ds;
	struct wlr_vk_descriptor_pool *ds_pool;
	bool transitioned;
};

/* Everything the effects need for one output, attached to it with a wlr_addon
 * so it is destroyed with the output the way the GLES2 buffers are. */
struct wlr_vk_fx {
	struct wlr_vk_renderer *renderer;
	struct wlr_addon addon;
	/* The output the images belong to, for the release counter below */
	struct wlr_output *output;
	struct wl_listener output_frame;

	int width, height;

	/* The chain ping-pongs between these two */
	struct wlr_vk_fx_target chain[2];
	/* Copy of a region around a redraw (wlr_render_pass_save_region) */
	struct wlr_vk_fx_target saved;
	/* The box of an animating node, for the animation pass: it has to be a
	 * copy, because the box is drawn back over itself */
	struct wlr_vk_fx_target anim;
	/* The cached blurred backdrop and the clean source for a partial re-blur */
	struct wlr_vk_fx_target optimized_blur;
	struct wlr_vk_fx_target optimized_no_blur;
	bool optimized_valid;
	/* Whether an effect drew into the images since the last output frame. A
	 * compositor that stops drawing its blur nodes calls nothing in the
	 * renderer, so the only place that can notice the effects are gone is the
	 * frame itself */
	bool used_this_frame;
	/* Frames in a row that used none of them. The images are released once
	 * this stays that way, not on the first frame: a blur that is toggled on
	 * and off would otherwise free and allocate the whole set every frame */
	unsigned int disabled_frames;
	/* What the images above actually take, summed from what the driver reports
	 * for each one: the number the memory item in TODO.md asks to be measured
	 * instead of guessed */
	size_t allocated_bytes;

	/* The format the offscreen images, render pass and pipelines were made
	 * for: true is the 8-bit display-space chain, false is the 16F chain */
	bool display_space;
	bool resources_created;

	VkRenderPass render_pass;
	struct wlr_vk_pipeline_layout *layout;
	VkPipeline pipe_down;
	VkPipeline pipe_up;
	/* The same steps on a level that already holds display values, and the
	 * last upsample decoding back to linear (see the shaders) */
	VkPipeline pipe_down_encoded;
	VkPipeline pipe_up_decode;
	VkPipeline pipe_up_decode_effects;
	/* The effects without the decode, for a pass that composites in the display
	 * space (see shaders/blur2_decode.frag's KEEP_DISPLAY) */
	VkPipeline pipe_up_effects_display;
	/* The box kind's in-place passes, at the deepest level (see shaders/blur_box.frag) */
	VkPipeline pipe_box;
	/* The same state with the plain texture shader: copies a region */
	VkPipeline pipe_copy;
};
static struct wlr_vk_fx *fx_try_get(struct wlr_vk_renderer *renderer,
		struct wlr_output *output, int width, int height);
static bool fx_ensure_format(struct wlr_vk_fx *fx, bool display_space);

/* struct wlr_vk_frag_blur_pcr_data: the parameters of a chain step, in the
 * texture pipeline's fragment push constant range (48 bytes into it, where the
 * color matrix of a texture draw would be). See shaders/blur1.frag. */
struct wlr_vk_frag_blur_pcr_data {
	float radius;
	float _padding;
	float halfpixel[2];
	float uv_min[2];
	float uv_max[2];
};

/* struct wlr_vk_frag_blur_up_effects_pcr_data: the last upsample, with the
 * optional brightness/contrast/saturation/noise/tint folded in. The four blur
 * parameters keep their offsets and the effects follow them; the shader reads
 * both from one push constant block (shaders/blur2_decode.frag, -DBLUR_EFFECTS).
 * The effects are per-pixel, so the separate pass was the same arithmetic on
 * the same value with an encode/decode round trip around it. The block ends at
 * 124 bytes, the whole 76-byte fragment range the texture pipeline layout
 * declares after the 48-byte vertex block (renderer.c). */
struct wlr_vk_frag_blur_up_effects_pcr_data {
	float radius;
	float _padding;
	float halfpixel[2];
	float uv_min[2];
	float uv_max[2];
	float brightness;
	float contrast;
	float saturation;
	float noise;
	float tint[3];
	float tint_amount;
	float adaptive;
	float adaptive_min;
	float adaptive_max;
};

static struct wlr_vk_fx *get_fx(struct wlr_addon *addon) {
	struct wlr_vk_fx *fx;
	return wl_container_of(addon, fx, addon);
}

/* ---- images ---- */

/* The blend image of the render buffer, as a texture the effects can sample. The
 * set lives with the buffer: freeing it while a recorded draw still binds it
 * would let the pool hand it out again before the GPU is done with it. */
static VkDescriptorSet blend_sampled_set(struct wlr_vk_fx *fx,
		struct wlr_vk_render_buffer *buffer) {
	// Test-only: there is no composition to read back (render/fx_failures.h)
	if (fx->renderer->fx_fail_effect_capture) {
		return VK_NULL_HANDLE;
	}

	if (buffer->two_pass.blend_sampled_set != VK_NULL_HANDLE) {
		return buffer->two_pass.blend_sampled_set;
	}

	VkDescriptorSet ds;
	struct wlr_vk_descriptor_pool *pool = vulkan_alloc_texture_ds(fx->renderer,
		fx->layout->ds, &ds);
	if (pool == NULL) {
		wlr_log(WLR_ERROR, "Failed to allocate the blur's source descriptor");
		return VK_NULL_HANDLE;
	}

	VkDescriptorImageInfo image_info = {
		.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		.imageView = buffer->two_pass.blend_image_view,
		.sampler = VK_NULL_HANDLE,
	};
	VkWriteDescriptorSet write = {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.descriptorCount = 1,
		.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		.dstSet = ds,
		.dstBinding = 0,
		.pImageInfo = &image_info,
	};
	vkUpdateDescriptorSets(fx->renderer->dev->dev, 1, &write, 0, NULL);

	buffer->two_pass.blend_sampled_set = ds;
	buffer->two_pass.blend_sampled_pool = pool;
	return ds;
}

static void destroy_target(struct wlr_vk_fx *fx, struct wlr_vk_fx_target *target) {
	VkDevice dev = fx->renderer->dev->dev;

	if (target->framebuffer != VK_NULL_HANDLE) {
		vkDestroyFramebuffer(dev, target->framebuffer, NULL);
	}
	if (target->ds != VK_NULL_HANDLE) {
		vulkan_free_ds(fx->renderer, target->ds_pool, target->ds);
	}
	if (target->view != VK_NULL_HANDLE) {
		vkDestroyImageView(dev, target->view, NULL);
	}
	if (target->image != VK_NULL_HANDLE) {
		vkDestroyImage(dev, target->image, NULL);
	}
	if (target->memory != VK_NULL_HANDLE) {
		vkFreeMemory(dev, target->memory, NULL);
	}

	*target = (struct wlr_vk_fx_target){0};
}

static VkFormat fx_format(const struct wlr_vk_fx *fx) {
	return fx->display_space ? FX_FORMAT_DISPLAY : FX_FORMAT;
}

static bool create_target(struct wlr_vk_fx *fx, struct wlr_vk_fx_target *target) {
	struct wlr_vk_renderer *renderer = fx->renderer;
	VkDevice dev = renderer->dev->dev;
	VkResult res;

	*target = (struct wlr_vk_fx_target){0};

	VkImageCreateInfo image_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType = VK_IMAGE_TYPE_2D,
		.format = fx_format(fx),
		.mipLevels = 1,
		.arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
		.tiling = VK_IMAGE_TILING_OPTIMAL,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
		.extent = (VkExtent3D) { .width = fx->width, .height = fx->height, .depth = 1 },
		.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
	};

	res = vkCreateImage(dev, &image_info, NULL, &target->image);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkCreateImage (effect target)", res);
		return false;
	}

	VkMemoryRequirements mem_reqs;
	vkGetImageMemoryRequirements(dev, target->image, &mem_reqs);

	int mem_type = vulkan_find_mem_type(renderer->dev,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, mem_reqs.memoryTypeBits);
	if (mem_type < 0) {
		wlr_log(WLR_ERROR, "Failed to find a memory type for an effect target");
		destroy_target(fx, target);
		return false;
	}

	VkMemoryAllocateInfo mem_info = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = mem_reqs.size,
		.memoryTypeIndex = mem_type,
	};

	res = vkAllocateMemory(dev, &mem_info, NULL, &target->memory);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkAllocateMemory (effect target)", res);
		destroy_target(fx, target);
		return false;
	}

	res = vkBindImageMemory(dev, target->image, target->memory, 0);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkBindImageMemory (effect target)", res);
		destroy_target(fx, target);
		return false;
	}

	VkImageViewCreateInfo view_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.image = target->image,
		.viewType = VK_IMAGE_VIEW_TYPE_2D,
		.format = fx_format(fx),
		.subresourceRange = (VkImageSubresourceRange) {
			.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.levelCount = 1,
			.layerCount = 1,
		},
	};

	res = vkCreateImageView(dev, &view_info, NULL, &target->view);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkCreateImageView (effect target)", res);
		destroy_target(fx, target);
		return false;
	}

	VkFramebufferCreateInfo fb_info = {
		.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
		.renderPass = fx->render_pass,
		.attachmentCount = 1,
		.pAttachments = &target->view,
		.width = fx->width,
		.height = fx->height,
		.layers = 1,
	};

	res = vkCreateFramebuffer(dev, &fb_info, NULL, &target->framebuffer);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkCreateFramebuffer (effect target)", res);
		destroy_target(fx, target);
		return false;
	}

	target->ds_pool = vulkan_alloc_texture_ds(renderer, fx->layout->ds, &target->ds);
	if (target->ds_pool == NULL) {
		wlr_log(WLR_ERROR, "Failed to allocate an effect target descriptor");
		destroy_target(fx, target);
		return false;
	}

	VkDescriptorImageInfo image_info_ds = {
		.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
		.imageView = target->view,
		.sampler = VK_NULL_HANDLE,
	};
	VkWriteDescriptorSet ds_write = {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.descriptorCount = 1,
		.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		.dstSet = target->ds,
		.dstBinding = 0,
		.pImageInfo = &image_info_ds,
	};
	vkUpdateDescriptorSets(dev, 1, &ds_write, 0, NULL);

	fx->allocated_bytes += mem_reqs.size;

	return true;
}

/* Publish what the images take, for the test harness (frame_stats) */
static void fx_update_stats(struct wlr_vk_fx *fx) {
	struct wlr_frame_stats *stats = wlr_output_frame_stats(fx->output);
	if (stats != NULL) {
		stats->fx_bytes = fx->allocated_bytes;
	}
}

/* The images are not allocated when the effects are set up, only when one of
 * them is drawn into: an output that never asks for a blur, a shadow or a
 * corner keeps none of this memory. `fx_release_targets()` gives it back when
 * the effects stop being asked for. */
static bool ensure_target(struct wlr_vk_fx *fx, struct wlr_vk_fx_target *target) {
	if (target->image != VK_NULL_HANDLE) {
		return true;
	}
	if (!create_target(fx, target)) {
		return false;
	}
	wlr_log(WLR_DEBUG, "fx: %dx%d effect images, %.1f MiB total",
		fx->width, fx->height, (double)fx->allocated_bytes / (1024.0 * 1024.0));
	fx_update_stats(fx);
	return true;
}

/* How many frames in a row without an effect before the images go back,
 * roughly a second at 60 Hz */
#define FX_RELEASE_AFTER_DISABLED_FRAMES 60

/* Gives the effect images back when nothing asks for them any more. The commands
 * of the last frames may still refer to them, so the device is waited for first,
 * the same rule fx_destroy() follows. */
static void fx_release_targets(struct wlr_vk_fx *fx) {
	if (fx->allocated_bytes == 0) {
		return;
	}

	struct wlr_vk_renderer *renderer = fx->renderer;
	VkResult res = vkDeviceWaitIdle(renderer->dev->dev);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkDeviceWaitIdle", res);
	}

	for (size_t i = 0; i < sizeof(fx->chain) / sizeof(fx->chain[0]); i++) {
		destroy_target(fx, &fx->chain[i]);
	}
	destroy_target(fx, &fx->saved);
	destroy_target(fx, &fx->anim);
	destroy_target(fx, &fx->optimized_blur);
	destroy_target(fx, &fx->optimized_no_blur);
	// Whatever the cache held is gone with the images
	fx->optimized_valid = false;

	wlr_log(WLR_DEBUG, "fx: released %.1f MiB of effect images (output %dx%d)",
		(double)fx->allocated_bytes / (1024.0 * 1024.0), fx->width, fx->height);
	fx->allocated_bytes = 0;
	fx_update_stats(fx);
}

/* Runs once per output frame, after the frame that used the effects was
 * rendered. An effect that draws sets `used_this_frame`; a frame in which none
 * did is a frame in which the scene had no effects to draw, and a run of them
 * releases the images. */
static void fx_handle_output_frame(struct wl_listener *listener, void *data) {
	struct wlr_vk_fx *fx = wl_container_of(listener, fx, output_frame);

	if (fx->used_this_frame) {
		fx->used_this_frame = false;
		fx->disabled_frames = 0;
		return;
	}

	if (++fx->disabled_frames >= FX_RELEASE_AFTER_DISABLED_FRAMES) {
		fx->disabled_frames = 0;
		fx_release_targets(fx);
	}
}

/* The image is created with an undefined layout; the first time it is used it
 * is moved to the layout the effect render pass expects. */
static void target_ensure_ready(struct wlr_vk_fx *fx,
		struct wlr_vk_fx_target *target, VkCommandBuffer cb) {
	if (target->transitioned) {
		return;
	}
	target->transitioned = true;

	vulkan_change_layout(cb, target->image,
		VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
		VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
}

/* Makes what a step drew available to the next step, which samples it */
static void target_publish(VkCommandBuffer cb, struct wlr_vk_fx_target *target) {
	vulkan_change_layout(cb, target->image,
		VK_IMAGE_LAYOUT_GENERAL,
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
		VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		VK_ACCESS_SHADER_READ_BIT);
}

/* ---- render pass and pipelines ---- */

static bool create_render_pass(struct wlr_vk_fx *fx) {
	VkDevice dev = fx->renderer->dev->dev;

	VkAttachmentDescription attachment = {
		.format = fx_format(fx),
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
		.storeOp = VK_ATTACHMENT_STORE_OP_STORE,
		.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
		.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
		.initialLayout = VK_IMAGE_LAYOUT_GENERAL,
		.finalLayout = VK_IMAGE_LAYOUT_GENERAL,
	};

	VkAttachmentReference color_ref = {
		.attachment = 0,
		.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
	};

	VkSubpassDescription subpass = {
		.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
		.colorAttachmentCount = 1,
		.pColorAttachments = &color_ref,
	};

	VkSubpassDependency deps[] = {
		{
			.srcSubpass = VK_SUBPASS_EXTERNAL,
			.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
				VK_ACCESS_SHADER_READ_BIT,
			.dstSubpass = 0,
			// COLOR_ATTACHMENT_READ is the LOAD of a step that samples what the
			// previous step wrote; COLOR_ATTACHMENT_WRITE the store and the
			// layout transitions of the images, which all stay in GENERAL
			.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
				VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
				VK_ACCESS_SHADER_READ_BIT,
		},
		{
			.srcSubpass = 0,
			.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
			.dstSubpass = VK_SUBPASS_EXTERNAL,
			// The store leaves the image in GENERAL for the next step to sample
			// (fragment shader) and for the barrier that publishes it, which
			// transitions the layout: that is a color attachment write again
			.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
				VK_PIPELINE_STAGE_TRANSFER_BIT |
				VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
				VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
				VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		},
	};

	VkRenderPassCreateInfo info = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
		.attachmentCount = 1,
		.pAttachments = &attachment,
		.subpassCount = 1,
		.pSubpasses = &subpass,
		.dependencyCount = sizeof(deps) / sizeof(deps[0]),
		.pDependencies = deps,
	};

	VkResult res = vkCreateRenderPass(dev, &info, NULL, &fx->render_pass);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkCreateRenderPass (effects)", res);
		return false;
	}

	return true;
}

/* The chain steps share everything but the fragment shader: a single quad per
 * instance, no blending (each step replaces its target). */
static VkPipeline create_fx_pipeline(struct wlr_vk_fx *fx,
		VkShaderModule frag_module, const VkSpecializationInfo *spec) {
	struct wlr_vk_renderer *renderer = fx->renderer;
	VkDevice dev = renderer->dev->dev;

	static const VkVertexInputBindingDescription binding = {
		.binding = 0,
		.stride = sizeof(float) * 4,
		.inputRate = VK_VERTEX_INPUT_RATE_INSTANCE,
	};
	static const VkVertexInputAttributeDescription attribute = {
		.location = 0,
		.binding = 0,
		.format = VK_FORMAT_R32G32B32A32_SFLOAT,
		.offset = 0,
	};
	VkPipelineVertexInputStateCreateInfo vertex_input = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
		.vertexBindingDescriptionCount = 1,
		.pVertexBindingDescriptions = &binding,
		.vertexAttributeDescriptionCount = 1,
		.pVertexAttributeDescriptions = &attribute,
	};

	VkPipelineShaderStageCreateInfo stages[] = {
		{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			.stage = VK_SHADER_STAGE_VERTEX_BIT,
			.module = renderer->vert_module,
			.pName = "main",
		},
		{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			.stage = VK_SHADER_STAGE_FRAGMENT_BIT,
			.module = frag_module,
			.pName = "main",
			.pSpecializationInfo = spec,
		},
	};

	VkPipelineInputAssemblyStateCreateInfo assembly = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
		.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN,
	};

	VkPipelineRasterizationStateCreateInfo rasterization = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
		.polygonMode = VK_POLYGON_MODE_FILL,
		.cullMode = VK_CULL_MODE_NONE,
		.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
		.lineWidth = 1.f,
	};

	VkPipelineColorBlendAttachmentState blend_attachment = {
		.blendEnable = VK_FALSE,
		.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
			VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
	};

	VkPipelineColorBlendStateCreateInfo blend = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
		.attachmentCount = 1,
		.pAttachments = &blend_attachment,
	};

	VkPipelineMultisampleStateCreateInfo multisample = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
		.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
	};

	VkPipelineViewportStateCreateInfo viewport = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
		.viewportCount = 1,
		.scissorCount = 1,
	};

	VkDynamicState dyn_states[] = {
		VK_DYNAMIC_STATE_VIEWPORT,
		VK_DYNAMIC_STATE_SCISSOR,
	};
	VkPipelineDynamicStateCreateInfo dynamic = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
		.dynamicStateCount = sizeof(dyn_states) / sizeof(dyn_states[0]),
		.pDynamicStates = dyn_states,
	};

	VkGraphicsPipelineCreateInfo info = {
		.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
		.layout = fx->layout->vk,
		.renderPass = fx->render_pass,
		.subpass = 0,
		.stageCount = sizeof(stages) / sizeof(stages[0]),
		.pStages = stages,
		.pVertexInputState = &vertex_input,
		.pInputAssemblyState = &assembly,
		.pRasterizationState = &rasterization,
		.pColorBlendState = &blend,
		.pMultisampleState = &multisample,
		.pViewportState = &viewport,
		.pDynamicState = &dynamic,
	};

	VkPipeline pipeline = VK_NULL_HANDLE;
	VkResult res = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &info, NULL,
		&pipeline);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkCreateGraphicsPipelines (effects)", res);
		return VK_NULL_HANDLE;
	}

	return pipeline;
}

/* ---- the pass-facing suspend/resume ---- */

/* Ends the pass' render pass so that its target can be read. Only the two-pass
 * render pass is handled: its target is the blend image, which the pass owns
 * and which the effects can sample. */
static bool pass_suspend(struct wlr_vk_render_pass *pass) {
	if (!pass->two_pass) {
		return false;
	}

	VkCommandBuffer cb = pass->command_buffer->vk;

	// The two-pass render pass has two subpasses: the scene is drawn into
	// the blend image in subpass 0 and subpass 1 blends it to the output.
	// vkCmdEndRenderPass() is only legal from the final subpass, so advance
	// to subpass 1 first. This also leaves the blend image in
	// SHADER_READ_ONLY_OPTIMAL (its layout as an input attachment in
	// subpass 1), which is exactly what the effects need to sample it.
	vkCmdNextSubpass(cb, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdEndRenderPass(cb);

	return true;
}

/* Re-opens the render pass the pass was drawing with, with LOAD: what was drawn
 * before the suspension is still there. The blend image comes back as the color
 * attachment it was, so the two-pass render pass finds the layout it expects. */
static void pass_resume(struct wlr_vk_render_pass *pass) {
	VkCommandBuffer cb = pass->command_buffer->vk;
	struct wlr_vk_render_buffer *buffer = pass->render_buffer;

	// Both of the accesses the image had in the meantime: the scene was drawn
	// into it as a color attachment (before the pass was ended for the effects)
	// and the effects sampled it. The barrier has to wait for both, or the
	// resumed pass reads / redisplays a half-written image.
	vulkan_change_layout(cb, buffer->two_pass.blend_image,
		VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
			VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
		VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);

	VkRenderPassBeginInfo begin_info = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass = pass->render_setup->render_pass,
		.framebuffer = pass->render_buffer_out->framebuffer,
		.renderArea = {
			.extent = { .width = buffer->wlr_buffer->width,
				.height = buffer->wlr_buffer->height },
		},
	};
	vkCmdBeginRenderPass(cb, &begin_info, VK_SUBPASS_CONTENTS_INLINE);

	// The render pass invalidated the pipeline and the viewport
	pass->bound_pipeline = VK_NULL_HANDLE;
	vkCmdSetViewport(cb, 0, 1, &(VkViewport){
		.width = buffer->wlr_buffer->width,
		.height = buffer->wlr_buffer->height,
		.maxDepth = 1,
	});
	VkRect2D rect = { .extent = { .width = buffer->wlr_buffer->width,
		.height = buffer->wlr_buffer->height } };
	vkCmdSetScissor(cb, 0, 1, &rect);
}

/* The matrix of the whole buffer, in the same space the pass uses for its own
 * draws (see pack_proj_matrix) */
static void full_buffer_matrix(struct wlr_vk_render_pass *pass,
		float packed[6]) {
	struct wlr_box box = {
		.width = pass->render_buffer->wlr_buffer->width,
		.height = pass->render_buffer->wlr_buffer->height,
	};

	float proj[9], matrix[9];
	wlr_matrix_identity(proj);
	wlr_matrix_project_box(matrix, &box, WL_OUTPUT_TRANSFORM_NORMAL, proj);
	wlr_matrix_multiply(matrix, pass->projection, matrix);

	for (int i = 0; i < 6; i++) {
		packed[i] = matrix[i];
	}
}

/* Writes one instance per clip rectangle and draws them. The effect shaders
 * cover the part of the buffer that holds valid data; the instance rectangle is
 * in the normalized space common.vert expects, so uv ends up being that same
 * position in the buffer. */
static bool draw_instances(VkCommandBuffer cb, struct wlr_vk_renderer *renderer,
		VkPipelineLayout layout, VkPipeline pipeline, VkDescriptorSet ds,
		int width, int height, const float packed_proj[6],
		const void *frag_data, size_t frag_size,
		const pixman_region32_t *clip) {
	int rects_len;
	const pixman_box32_t *rects = pixman_region32_rectangles(
		(pixman_region32_t *)clip, &rects_len);
	if (rects_len == 0) {
		return true;
	}

	struct wlr_vk_buffer_span span = vulkan_get_stage_span(renderer,
		rects_len * 4 * sizeof(float), 16);
	if (span.buffer == NULL) {
		return false;
	}

	float *data = (float *)((char *)span.buffer->cpu_mapping + span.offset);
	for (int i = 0; i < rects_len; i++) {
		const pixman_box32_t *rect = &rects[i];
		float *inst = data + i * 4;
		inst[0] = (float)rect->x1 / width;
		inst[1] = (float)rect->y1 / height;
		inst[2] = (float)(rect->x2 - rect->x1) / width;
		inst[3] = (float)(rect->y2 - rect->y1) / height;
	}

	struct wlr_vk_vert_pcr_data vert = {
		.uv_off = { 0, 0 },
		.uv_size = { 1, 1 },
	};
	memcpy(vert.proj_packed, packed_proj, sizeof(vert.proj_packed));

	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1,
		&ds, 0, NULL);
	vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_VERTEX_BIT, 0,
		sizeof(vert), &vert);
	vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(vert),
		frag_size, frag_data);

	VkDeviceSize offset = span.offset;
	vkCmdBindVertexBuffers(cb, 0, 1, &span.buffer->buffer, &offset);
	vkCmdDraw(cb, 4, rects_len, 0, 0);
	return true;
}

/* One draw into one of the offscreen images, replacing its content */
static bool fx_draw(struct wlr_vk_fx *fx, struct wlr_vk_render_pass *pass,
		struct wlr_vk_fx_target *target, VkPipeline pipeline,
		VkDescriptorSet source_ds, const float packed_proj[6],
		const void *frag_data, size_t frag_size,
		const pixman_region32_t *clip) {
	VkCommandBuffer cb = pass->command_buffer->vk;

	if (!ensure_target(fx, target)) {
		return false;
	}
	target_ensure_ready(fx, target, cb);

	VkRenderPassBeginInfo begin_info = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass = fx->render_pass,
		.framebuffer = target->framebuffer,
		.renderArea = { .extent = { .width = fx->width, .height = fx->height } },
	};
	vkCmdBeginRenderPass(cb, &begin_info, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdSetViewport(cb, 0, 1, &(VkViewport){
		.width = fx->width,
		.height = fx->height,
		.maxDepth = 1,
	});
	VkRect2D scissor = { .extent = { .width = fx->width, .height = fx->height } };
	vkCmdSetScissor(cb, 0, 1, &scissor);

	bool ok = draw_instances(cb, fx->renderer, fx->layout->vk, pipeline,
		source_ds, fx->width, fx->height, packed_proj, frag_data, frag_size, clip);

	vkCmdEndRenderPass(cb);
	target_publish(cb, target);
	return ok;
}

/* The parameters of a chain step at the source level `src_level` (see
 * blur_step() in render/gles2/pass.c, which passes the same values). */
static struct wlr_vk_frag_blur_pcr_data blur_step_params(struct wlr_vk_fx *fx,
		const struct blur_data *blur_data, int src_level, bool downsample) {
	float width = fx->width, height = fx->height;
	// The same values render/gles2/pass.c passes: blur1 reads two texels per
	// written texel, `0.5 / (width / 2)`; blur2 half a texel, `0.5 / (width *
	// 2)`. Written as a divisor here, the upsample one is 0.5, not -2: dividing
	// by -2 gave `-1 / width`, four times the reference offset, which spread the
	// last pass over four times the area and clamped it into the valid part of
	// the level (see test/test_blur_properties.c).
	float divisor = downsample ? 2.0f : 0.5f;
	float level = (float)(1 << src_level);

	return (struct wlr_vk_frag_blur_pcr_data){
		.radius = blur_data->radius,
		.halfpixel = {
			0.5f / (width / divisor),
			0.5f / (height / divisor),
		},
		// Clamp the samples to the level that has been rendered so far, so the
		// edges of the buffer are extended instead of sampling stale contents
		.uv_min = { 0.5f / width, 0.5f / height },
		.uv_max = {
			(ceilf(width / level) - 0.5f) / width,
			(ceilf(height / level) - 0.5f) / height,
		},
	};
}

/* Runs the dual-Kawase chain starting from an image that is already readable
 * and returns the image holding the blurred result, or NULL. */
static struct wlr_vk_fx_target *run_chain(struct wlr_vk_fx *fx,
		struct wlr_vk_render_pass *pass, VkDescriptorSet source_ds,
		const struct blur_data *blur_data, const pixman_region32_t *clip) {
	float proj[6];
	full_buffer_matrix(pass, proj);

	pixman_region32_t scaled;
	pixman_region32_init(&scaled);

	// Every step writes into the buffer the previous one did not read, the way
	// the GLES2 chain ping-pongs between its two effect buffers
	struct wlr_vk_fx_target *current = NULL;
	VkDescriptorSet current_ds = source_ds;
	bool effects = blur_data_should_parameters_blur_effects(
		(struct blur_data *)blur_data);
	/* The box kind spends the radius on the box passes: its down and up
	 * resamples run at radius 0 (see render/gles2/pass.c) */
	bool box = blur_data->kind == BLUR_KIND_BOX;
	float resample_radius = box ? 0.0f : blur_data->radius;

#ifdef TRACY_ENABLE
	TRACY_ZONE_BEGIN(blur_ctx, "run_blur_chain");
	TRACY_ZONE_COLOR(blur_ctx, 0xff00ff);
	// GPU side of the chain, the Vulkan equivalent of the zones
	// render/gles2/pass.c records: the timestamps go into this pass' command
	// buffer and Tracy gets them once the submit has finished
	struct tracy_gpu_zone_context chain_zone;
	wlr_vk_tracy_gpu_zone_begin(&chain_zone, pass->renderer, pass, "blur_chain");
#endif

	for (int i = 0; i < blur_data->num_passes; i++) {
		struct wlr_vk_fx_target *target = current == &fx->chain[0]
			? &fx->chain[1] : &fx->chain[0];
		struct wlr_vk_frag_blur_pcr_data params =
			blur_step_params(fx, blur_data, i, true);
		params.radius = resample_radius;

		wlr_region_scale(&scaled, clip, 1.0f / (1 << (i + 1)));
		// The first step reads the blend image and encodes by hand — unless the
		// pass composites in the display space, where the image already holds
		// what the display gets and the chain stays there; the ones after it read
		// a level the chain already wrote encoded, so the sampler filters in the
		// space of the display
		VkPipeline down = i == 0 && !pass->display_space ?
			fx->pipe_down : fx->pipe_down_encoded;
#ifdef TRACY_ENABLE
		// The level is in the zone name (see fx_blur_step_zone_name()); this
		// step reads level `i` and writes the one after it
		struct tracy_gpu_zone_context step_zone;
		wlr_vk_tracy_gpu_zone_begin(&step_zone, pass->renderer, pass,
			fx_blur_step_zone_name(FX_BLUR_STEP_DOWN, i));
#endif
		if (!fx_draw(fx, pass, target, down, current_ds, proj,
				&params, sizeof(params), &scaled)) {
#ifdef TRACY_ENABLE
			wlr_vk_tracy_gpu_zone_end(&step_zone, pass);
			wlr_vk_tracy_gpu_zone_end(&chain_zone, pass);
			TRACY_ZONE_END(blur_ctx);
#endif
			pixman_region32_fini(&scaled);
			return NULL;
		}
#ifdef TRACY_ENABLE
		wlr_vk_tracy_gpu_zone_end(&step_zone, pass);
#endif
		current = target;
		current_ds = target->ds;
	}

	if (box) {
		// Three boxes each way at the deepest level, in place: H, V, H, V, H, V
		wlr_region_scale(&scaled, clip,
			1.0f / (1 << blur_data->num_passes));
		float box_radius = (float)blur_data_box_radius(blur_data);
		for (int i = 0; i < 6; i++) {
			struct wlr_vk_fx_target *target = current == &fx->chain[0]
				? &fx->chain[1] : &fx->chain[0];
			struct wlr_vk_frag_blur_pcr_data params =
				blur_step_params(fx, blur_data, blur_data->num_passes, false);
			params.radius = box_radius;
			// One texel of the level along the axis the box runs on
			bool vertical = (i % 2) == 1;
			params.halfpixel[0] = vertical ? 0.0f : 1.0f / fx->width;
			params.halfpixel[1] = vertical ? 1.0f / fx->height : 0.0f;
#ifdef TRACY_ENABLE
			struct tracy_gpu_zone_context step_zone;
			wlr_vk_tracy_gpu_zone_begin(&step_zone, pass->renderer, pass,
				fx_blur_step_zone_name(FX_BLUR_STEP_BOX,
					blur_data->num_passes));
#endif
			if (!fx_draw(fx, pass, target, fx->pipe_box, current_ds, proj,
					&params, sizeof(params), &scaled)) {
#ifdef TRACY_ENABLE
				wlr_vk_tracy_gpu_zone_end(&step_zone, pass);
				wlr_vk_tracy_gpu_zone_end(&chain_zone, pass);
				TRACY_ZONE_END(blur_ctx);
#endif
				pixman_region32_fini(&scaled);
				return NULL;
			}
#ifdef TRACY_ENABLE
			wlr_vk_tracy_gpu_zone_end(&step_zone, pass);
#endif
			current = target;
			current_ds = target->ds;
		}
	}

	for (int i = blur_data->num_passes - 1; i >= 0; i--) {
		struct wlr_vk_fx_target *target = current == &fx->chain[0]
			? &fx->chain[1] : &fx->chain[0];
		struct wlr_vk_frag_blur_pcr_data params =
			blur_step_params(fx, blur_data, i + 1, false);
		params.radius = resample_radius;

		wlr_region_scale(&scaled, clip, 1.0f / (1 << i));
		// The last step decodes: everything that consumes the chain on the linear
		// pathway is linear. A display-space pass consumes display values, so the
		// chain ends where it is and nothing is decoded. When the post-processing
		// parameters are not neutral the step does that and the effects in one
		// pass, instead of one pass more
		bool folded = effects && i == 0;
		VkPipeline up;
		if (i != 0) {
			up = fx->pipe_up;
		} else if (folded) {
			up = pass->display_space ? fx->pipe_up_effects_display :
				fx->pipe_up_decode_effects;
		} else {
			up = pass->display_space ? fx->pipe_up : fx->pipe_up_decode;
		}

		struct wlr_vk_frag_blur_up_effects_pcr_data folded_params;
		const void *up_params = &params;
		size_t up_params_size = sizeof(params);
		if (folded) {
			folded_params = (struct wlr_vk_frag_blur_up_effects_pcr_data) {
				.radius = params.radius,
				.halfpixel = { params.halfpixel[0], params.halfpixel[1] },
				.uv_min = { params.uv_min[0], params.uv_min[1] },
				.uv_max = { params.uv_max[0], params.uv_max[1] },
				.brightness = blur_data->brightness,
				.contrast = blur_data->contrast,
				.saturation = blur_data->saturation,
				.noise = blur_data->noise,
				.tint = { blur_data->tint[0], blur_data->tint[1],
					blur_data->tint[2] },
				.tint_amount = blur_data->tint_amount,
				.adaptive = blur_data->adaptive,
				.adaptive_min = blur_data->adaptive_min,
				.adaptive_max = blur_data->adaptive_max,
			};
			up_params = &folded_params;
			up_params_size = sizeof(folded_params);
		}
#ifdef TRACY_ENABLE
		struct tracy_gpu_zone_context step_zone;
		wlr_vk_tracy_gpu_zone_begin(&step_zone, pass->renderer, pass,
			fx_blur_step_zone_name(FX_BLUR_STEP_UP, i));
#endif
		if (!fx_draw(fx, pass, target, up, current_ds, proj,
				up_params, up_params_size, &scaled)) {
#ifdef TRACY_ENABLE
			wlr_vk_tracy_gpu_zone_end(&step_zone, pass);
			wlr_vk_tracy_gpu_zone_end(&chain_zone, pass);
			TRACY_ZONE_END(blur_ctx);
#endif
			pixman_region32_fini(&scaled);
			return NULL;
		}
#ifdef TRACY_ENABLE
		wlr_vk_tracy_gpu_zone_end(&step_zone, pass);
#endif
		current = target;
		current_ds = target->ds;
	}

	pixman_region32_fini(&scaled);

#ifdef TRACY_ENABLE
	wlr_vk_tracy_gpu_zone_end(&chain_zone, pass);
	TRACY_ZONE_END(blur_ctx);
#endif

	return current;
}

/* ---- drawing back into the pass ---- */

/* The texture coordinates a drawn image is sampled with, in the pass' normalized
 * coordinates: uv = @offset + position * @size. NULL means the identity, which
 * is what every draw that copies a region one to one wants. */
struct image_uv {
	float offset_x, offset_y;
	float size_x, size_y;
};

/* Draws an image over the whole of the pass' target, one to one. The record of
 * what was written goes to the pass' updated region, so the blend-to-output
 * subpass redraws it. @alpha multiplies the drawn color, which is what the
 * built-in animation fades use: a fade is the node's box copied and drawn back
 * over itself with a smaller alpha, and with the blend mode NONE that is the
 * frame multiplied by the factor. @uv is how the built-in squash samples the box
 * larger than it is. */
// The uv matrix of a mesh drawn from the full target: the mesh's uv is 0..1 of
// the destination box, and the target holds the box at `box` in its pixels.
// Encoded the way mesh_texture_matrix() in pass.c encodes the texture's matrix
// (see shaders/mesh.vert).
static void image_mesh_uv_matrix(float out[6], int width, int height,
		const struct wlr_box *box) {
	float m[9];
	wlr_matrix_identity(m);
	wlr_matrix_translate(m, (float)box->x / width, (float)box->y / height);
	wlr_matrix_scale(m, (float)box->width / width,
		(float)box->height / height);
	out[0] = m[0];
	out[1] = m[1];
	out[2] = m[3];
	out[3] = m[4];
	out[4] = m[2];
	out[5] = m[5];
}

static void draw_image_in_pass(struct wlr_vk_render_pass *pass,
		VkDescriptorSet source_ds, const pixman_region32_t *clip,
		enum wlr_render_blend_mode blend_mode,
		const struct fx_corner_fradii *corners,
		const struct clipped_fregion *clipped_region, float squircle,
		const struct wlr_box *fx_box, float alpha,
		const struct image_uv *uv,
		const struct wlr_fx_mesh *mesh, const struct wlr_box *mesh_box) {
	struct wlr_vk_renderer *renderer = pass->renderer;
	VkCommandBuffer cb = pass->command_buffer->vk;
	struct wlr_vk_render_buffer *buffer = pass->render_buffer;
	int width = buffer->wlr_buffer->width;
	int height = buffer->wlr_buffer->height;

	bool use_fx = corners != NULL &&
		(!fx_corner_fradii_is_empty(corners) ||
			clipped_fregion_is_valid(clipped_region));
	bool use_mesh = !wlr_fx_mesh_is_empty(mesh);

	struct wlr_vk_pipeline *pipe = setup_get_or_create_pipeline(pass->render_setup,
		&(struct wlr_vk_pipeline_key) {
			.source = WLR_VK_SHADER_SOURCE_TEXTURE,
			.layout = { .filter_mode = WLR_SCALE_FILTER_BILINEAR },
			// Rounded corners need blending to punch holes in the
			// destination, exactly like a rounded texture
			.blend_mode = use_fx ? WLR_RENDER_BLEND_MODE_PREMULTIPLIED : blend_mode,
			.texture_transform = WLR_VK_TEXTURE_TRANSFORM_IDENTITY,
			.fx = use_fx,
			.mesh = use_mesh,
		});
	if (pipe == NULL) {
		pass->failed = true;
		return;
	}

	VkDescriptorSet ds = source_ds;

	int rects_len;
	const pixman_box32_t *rects = pixman_region32_rectangles(
		(pixman_region32_t *)clip, &rects_len);
	if (rects_len == 0) {
		return;
	}
	for (int i = 0; i < rects_len; i++) {
		if (pass->two_pass) {
			rect_union_add(&pass->updated_region, &rects[i]);
		}
	}

	struct wlr_vk_buffer_span span;
	if (use_mesh) {
		VkDeviceSize stage_size = mesh->len * 4 * sizeof(float) +
			(use_fx ? (VkDeviceSize)WLR_VK_FX_INSTANCE_FLOATS * sizeof(float) : 0);
		span = vulkan_get_stage_span(renderer, stage_size, 16);
	} else {
		const size_t instance_floats = use_fx ? WLR_VK_FX_INSTANCE_FLOATS : 4;
		span = vulkan_get_stage_span(renderer,
			rects_len * instance_floats * sizeof(float), 16);
	}
	if (span.buffer == NULL) {
		pass->failed = true;
		return;
	}

	float *data = (float *)((char *)span.buffer->cpu_mapping + span.offset);
	if (use_mesh) {
		for (size_t i = 0; i < mesh->len; i++) {
			const struct wlr_fx_mesh_vertex *v = &mesh->vertices[i];
			data[i * 4 + 0] = v->x;
			data[i * 4 + 1] = v->y;
			data[i * 4 + 2] = v->u;
			data[i * 4 + 3] = v->v;
		}
		if (use_fx) {
			float *inst = data + mesh->len * 4;
			vulkan_fill_fx_instance(inst, fx_box, corners, clipped_region);
			vulkan_fill_fx_squircle(inst + 16, squircle);
			vulkan_fill_fx_color_filter(inst + 16, NULL);
		}
	} else for (int i = 0; i < rects_len; i++) {
		const pixman_box32_t *rect = &rects[i];
		float *inst = data + i * (use_fx ? WLR_VK_FX_INSTANCE_FLOATS : 4);
		inst[0] = (float)rect->x1 / width;
		inst[1] = (float)rect->y1 / height;
		inst[2] = (float)(rect->x2 - rect->x1) / width;
		inst[3] = (float)(rect->y2 - rect->y1) / height;
		if (use_fx) {
			vulkan_fill_fx_instance(inst + 4, fx_box, corners, clipped_region);
			vulkan_fill_fx_squircle(inst + 20, squircle);
			// The image is drawn with the texture shader, which reads
			// these three floats as the colour filter and not as a
			// rect's vignette: a filter of zero multiplies the colour
			// to black, which is what a rounded blur drew here before
			vulkan_fill_fx_color_filter(inst + 20, NULL);
		}
	}

	struct wlr_vk_vert_pcr_data vert = {
		.uv_off = { 0, 0 },
		.uv_size = { 1, 1 },
	};
	if (use_mesh) {
		float proj[9], matrix[9];
		wlr_matrix_identity(proj);
		wlr_matrix_project_box(matrix, mesh_box,
			WL_OUTPUT_TRANSFORM_NORMAL, proj);
		wlr_matrix_multiply(matrix, pass->projection, matrix);
		for (int i = 0; i < 6; i++) {
			vert.proj_packed[i] = matrix[i];
		}
		float uv_matrix[6];
		image_mesh_uv_matrix(uv_matrix, width, height, mesh_box);
		vert.uv_off[0] = uv_matrix[0];
		vert.uv_off[1] = uv_matrix[1];
		vert.uv_size[0] = uv_matrix[2];
		vert.uv_size[1] = uv_matrix[3];
		vert.padding[0] = uv_matrix[4];
		vert.padding[1] = uv_matrix[5];
	} else {
		float proj[6];
		full_buffer_matrix(pass, proj);
		if (uv != NULL) {
			vert.uv_off[0] = uv->offset_x;
			vert.uv_off[1] = uv->offset_y;
			vert.uv_size[0] = uv->size_x;
			vert.uv_size[1] = uv->size_y;
		}
		memcpy(vert.proj_packed, proj, sizeof(vert.proj_packed));
	}

	// The image is drawn one to one and is already in the pass' color space
	struct wlr_vk_frag_texture_pcr_data frag = {
		.alpha = alpha,
		.luminance_multiplier = 1.0f,
	};
	frag.matrix[0][0] = frag.matrix[1][1] = frag.matrix[2][2] = 1.0f;

	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe->vk);
	pass->bound_pipeline = pipe->vk;
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe->layout->vk,
		0, 1, &ds, 0, NULL);
	vkCmdPushConstants(cb, pipe->layout->vk, VK_SHADER_STAGE_VERTEX_BIT, 0,
		sizeof(vert), &vert);
	vkCmdPushConstants(cb, pipe->layout->vk, VK_SHADER_STAGE_FRAGMENT_BIT,
		sizeof(vert), sizeof(frag), &frag);

	if (use_mesh) {
		if (use_fx) {
			VkDeviceSize offsets[2] = {
				span.offset,
				span.offset + mesh->len * 4 * sizeof(float),
			};
			vkCmdBindVertexBuffers(cb, 0, 1, &span.buffer->buffer, &offsets[0]);
			vkCmdBindVertexBuffers(cb, 1, 1, &span.buffer->buffer, &offsets[1]);
		} else {
			VkDeviceSize offset = span.offset;
			vkCmdBindVertexBuffers(cb, 0, 1, &span.buffer->buffer, &offset);
		}
		vkCmdDraw(cb, (uint32_t)mesh->len, 1, 0, 0);
	} else {
		VkDeviceSize offset = span.offset;
		vkCmdBindVertexBuffers(cb, 0, 1, &span.buffer->buffer, &offset);
		vkCmdDraw(cb, 4, rects_len, 0, 0);
	}
}

/* Copies a region of the pass' target into one of the offscreen images */
static bool copy_region_to_target(struct wlr_vk_fx *fx,
		struct wlr_vk_render_pass *pass, struct wlr_vk_fx_target *target,
		VkDescriptorSet source_ds, const pixman_region32_t *region) {
	// Test-only: the copy fails, and the cache must not be claimed
	// (render/fx_failures.h)
	if (fx->renderer->fx_fail_target_copies) {
		return false;
	}

	float proj[6];
	full_buffer_matrix(pass, proj);

	struct wlr_vk_frag_texture_pcr_data frag = {
		.alpha = 1.0f,
		.luminance_multiplier = 1.0f,
	};
	frag.matrix[0][0] = frag.matrix[1][1] = frag.matrix[2][2] = 1.0f;

	return fx_draw(fx, pass, target, fx->pipe_copy, source_ds, proj,
		&frag, sizeof(frag), region);
}

/* ---- the effects the pass asks for ---- */

void vulkan_fx_add_blur(struct wlr_vk_render_pass *pass,
		const struct wlr_blur_options *options, struct wlr_output *output) {
	struct wlr_vk_renderer *renderer = pass->renderer;
	struct wlr_vk_render_buffer *buffer = pass->render_buffer;
	int width = buffer->wlr_buffer->width;
	int height = buffer->wlr_buffer->height;

	// A blur with 0 passes or radius is disabled entirely: no offscreen image
	// is touched and the pass keeps going exactly as without the effect. The
	// decision itself is shared with GLES2 (render/fx_blur.h).
	struct fx_blur_plan plan;
	if (!fx_blur_plan_init(&plan, options, width, height)) {
		struct wlr_frame_stats *stats = wlr_output_frame_stats(output);
		if (stats != NULL) {
			stats->blur_zero_radius++;
		}

		// Nothing is drawn, so `used_this_frame` stays false and the frame
		// counter releases the images if this keeps up (see
		// fx_handle_output_frame)
		return;
	}

	// The effects read the composition back from the blend image, which only
	// the two-pass render pass has. The one-pass paths render straight onto the
	// output image, allocated by the compositor without a sampled usage: there
	// is no blur there, and the pass keeps drawing as if it was disabled.
	if (!pass->two_pass) {
		struct wlr_frame_stats *stats = wlr_output_frame_stats(output);
		if (stats != NULL) {
			stats->blur_no_blend++;
		}
		fx_blur_plan_finish(&plan);
		return;
	}

	struct wlr_vk_fx *fx = fx_try_get(renderer, output, width, height);
	if (fx == NULL) {
		fx_blur_plan_finish(&plan);
		return;
	}
	if (!fx_ensure_format(fx, pass->display_space)) {
		fx_blur_plan_finish(&plan);
		return;
	}
	fx->used_this_frame = true;
	fx_blur_plan_set_cache(&plan, fx->optimized_valid);

	if (pixman_region32_not_empty(&plan.damage)) {
		struct wlr_vk_fx_target *result = NULL;
		bool suspended = false;
#ifdef TRACY_ENABLE
		bool draw_zone_reserved = false;
		struct tracy_gpu_zone_context draw_zone;
#endif

		// The optimized blur is a cached blurred backdrop: at full strength
		// just sample it; at a partial strength re-blur its clean source, so
		// the result stays what the cached backdrop was made of.
		//
		// The sampled path used to be **not reproducible between processes**
		// when the node's surface was translucent. Same scene, same path
		// (`sample_cache = 1` in every run, the cache filled once in the first
		// frame over the whole output, one blur node at (200,200) 880x320), six
		// runs: five gave a different picture, up to 17 LSB, differing pixels
		// strictly inside the node's rectangle, and two captures in one process
		// were identical. It went away with the window opaque (the backdrop is
		// hidden) and with the cache off (the chain re-blurs the blend image),
		// so it was the translucent node over the cached image and not the
		// fill: `blur_rect` over the wallpaper, no surface above it, was byte
		// for byte identical over eight runs. GLES2 did not have it (eight runs
		// identical).
		//
		// Narrowed since: what differs is the cache's *content*, not the way
		// the cache is drawn. A `blur_rect` reading the same cache in the same
		// processes differs by the same kind of amount (up to 4 LSB, in the part
		// of the cache that lies where the surface had been drawn), and the
		// pictures are not shifted: the best match over the node's rectangle is
		// at dx,dy = 0,0, mean 1.6 LSB. The fill's own inputs are identical in
		// every run (same frame, same clip over the whole output as a single
		// rectangle, same blur parameters, same target, filled once), and a
		// vkDeviceWaitIdle right after the fill changes nothing, so it is not
		// the write being read too early across frames.
		//
		// What correlates is the frame the fill lands in. The difference is
		// there when the cache is created before the surface maps, and gone when
		// it is created after a frame has drawn the scene (six runs identical);
		// within a run, the pictures that differ are the ones where the blur
		// draws happened in the fill's frame (two draws in frame 0) instead of
		// one there and one after.
		//
		// A readback of the fill's source (a probe, since removed) said what the
		// difference is. Between two runs the blend image was byte for byte the
		// same everywhere except in a 4 px ring around the window: 9664 pixels,
		// exactly the two 888x4 and the two 4x320 strips of the border. There it
		// held the wallpaper in one run and (0,0,0,1) in the other, because the
		// frame drew the root background rect there and the wallpaper had been
		// culled from that ring: the window's border rects sit above it, are
		// opaque, and paint the ring later in the same frame, after the cache.
		// Blurred, that ring is what moved the whole cached backdrop by ~1 LSB.
		// The fill was faithful: it read a frame which had not painted the ring
		// yet.
		//
		// Repaired in the scene, not here: scene_update_region() collects the box
		// of every dirty cache and subtracts it (expanded by
		// blur_data_calc_size()) from the opaque regions, so on the frames a
		// cache is filled the backdrop is composed under the nodes above it. The
		// ring is no longer baked into the cache: with the repair a 16 px border
		// leaves a cached backdrop that is the blur chain's picture of the same
		// window without any border, max_delta 1 (the 1:1 sampling's rounding),
		// where without it the two differed by 8.16 LSB mean, 65 max on Vulkan
		// (5.54, 44 on GLES2), exactly the ring's pixels
		// (umbrella/test/blur_cache_backdrop.py, which fails without it).
		// Cross-process runs of the scene above are now identical as well,
		// though they had already stopped differing before the repair, so the
		// flake itself was not reproduced again to confirm it.
		//
		// What remains, and is not this: the chain path blurs the frame buffer,
		// and the border is painted into it after the blur node, so the chain
		// reads the previous frame's ring where the border is. That is a legible
		// border ghost in the chain, not in the cache (a test that compares a
		// cached backdrop against the chain under a border has to account for
		// it: umbrella/test/blur_cache_ab.py runs without a border, and
		// blur_cache_backdrop.py takes the chain's picture from a window with
		// none).
		if (plan.sample_cache) {
			// The cached backdrop is drawn straight into the pass' own target:
			// no chain runs, so there is nothing to put offscreen and no reason
			// to end and reopen the render pass. Suspending here used to cost a
			// blend-image layout change and a LOAD of the whole blend image per
			// blur node, every frame, for no offscreen work at all.
			result = &fx->optimized_blur;
		} else if (pass_suspend(pass)) {
			suspended = true;
			VkDescriptorSet blend_ds = blend_sampled_set(fx, buffer);
			if (plan.use_cache) {
				result = run_chain(fx, pass, fx->optimized_no_blur.ds,
					&plan.blur_data, &plan.damage);
			} else if (blend_ds != VK_NULL_HANDLE) {
				result = run_chain(fx, pass, blend_ds, &plan.blur_data,
					&plan.damage);
			}
		}

#ifdef TRACY_ENABLE
		if (suspended && result != NULL) {
			// The draw back happens inside the resumed render pass, whose queries
			// can only be reset here, while the pass is still suspended
			wlr_vk_tracy_gpu_zone_reserve(&draw_zone, pass->renderer, pass,
				"blur_draw");
			draw_zone_reserved = true;
		}
#endif

		if (suspended) {
			pass_resume(pass);
		}

		if (result != NULL) {
			// The blurred copy of the buffer, rounded and cut like the node it
			// is drawn for: the corners are relative to the node's box, not to
			// the buffer that is drawn, exactly like the GLES2 path
			pixman_region32_t full;
			const pixman_region32_t *clip = options->base.clip;
			if (clip == NULL) {
				pixman_region32_init_rect(&full, 0, 0, width, height);
				clip = &full;
			}

			float alpha = options->base.alpha != NULL ? *options->base.alpha
				: 1.0f;
#ifdef TRACY_ENABLE
			TRACY_ZONE_BEGIN(draw_ctx, "blur_draw");
			if (draw_zone_reserved) {
				wlr_vk_tracy_gpu_zone_start(&draw_zone, pass);
			}
#endif
			draw_image_in_pass(pass, result->ds, clip,
				WLR_RENDER_BLEND_MODE_PREMULTIPLIED, &options->base.corners,
				&options->base.clipped_region, options->base.squircle,
				&options->base.dst_box, alpha, NULL,
				options->base.mesh, &options->base.dst_box);
#ifdef TRACY_ENABLE
			if (draw_zone_reserved) {
				wlr_vk_tracy_gpu_zone_end_reserved(&draw_zone, pass);
			}
			TRACY_ZONE_END(draw_ctx);
#endif

			if (options->base.clip == NULL) {
				pixman_region32_fini(&full);
			}
		}
	}

	fx_blur_plan_finish(&plan);
}

bool vulkan_fx_add_optimized_blur(struct wlr_vk_render_pass *pass,
		const struct wlr_blur_cache_options *options, struct wlr_output *output) {
	struct wlr_vk_render_buffer *buffer = pass->render_buffer;
	int width = buffer->wlr_buffer->width;
	int height = buffer->wlr_buffer->height;

	struct wlr_vk_fx *fx = fx_try_get(pass->renderer, output, width, height);
	if (fx == NULL) {
		return false;
	}
	if (!fx_ensure_format(fx, pass->display_space)) {
		return false;
	}
	fx->used_this_frame = true;

	struct fx_blur_cache_plan plan;
	if (!fx_blur_cache_plan_init(&plan, options)) {
		return false;
	}

	/* The cache this fills is not reproducible between processes when a
	 * translucent node samples it (see vulkan_fx_add_blur): the pixels the fill
	 * takes for the backdrop come from the blend image, which is a composite */
	bool ok = false;
	if (pass_suspend(pass)) {
		VkDescriptorSet blend_ds = blend_sampled_set(fx, buffer);

		struct wlr_vk_fx_target *blurred =
			blend_ds == VK_NULL_HANDLE ? NULL :
			run_chain(fx, pass, blend_ds, &plan.blur_data, &plan.clip);

		// The blurred backdrop, and the clean source for a partial re-blur
		ok = blurred != NULL &&
			copy_region_to_target(fx, pass, &fx->optimized_blur,
				blurred->ds, &plan.clip) &&
			copy_region_to_target(fx, pass, &fx->optimized_no_blur,
				blend_ds, &plan.clip);
		if (ok) {
			// The source is copied before the cached backdrop is sampled, so
			// both are in the chain's images by now
			fx->optimized_valid = true;
		}

		pass_resume(pass);
	}

	if (!ok) {
		// The cache holds no backdrop the blur nodes could sample
		fx->optimized_valid = false;
	}

	fx_blur_cache_plan_finish(&plan);
	return ok;
}

void vulkan_fx_save_region(struct wlr_vk_render_pass *pass,
		const pixman_region32_t *region, struct wlr_output *output) {
	if (!pass->two_pass) {
		return;
	}

	struct wlr_vk_render_buffer *buffer = pass->render_buffer;

	struct wlr_vk_fx *fx = fx_try_get(pass->renderer, output,
		buffer->wlr_buffer->width, buffer->wlr_buffer->height);
	if (fx == NULL) {
		return;
	}
	if (!fx_ensure_format(fx, pass->display_space)) {
		return;
	}

	if (pass_suspend(pass)) {
		fx->used_this_frame = true;
		VkDescriptorSet blend_ds = blend_sampled_set(fx, buffer);
		if (blend_ds != VK_NULL_HANDLE) {
			copy_region_to_target(fx, pass, &fx->saved, blend_ds, region);
		}
		pass_resume(pass);
	}
}

void vulkan_fx_restore_region(struct wlr_vk_render_pass *pass,
		const pixman_region32_t *region, struct wlr_output *output) {
	if (!pass->two_pass) {
		return;
	}

	struct wlr_vk_render_buffer *buffer = pass->render_buffer;

	struct wlr_vk_fx *fx = fx_try_get(pass->renderer, output,
		buffer->wlr_buffer->width, buffer->wlr_buffer->height);
	if (fx == NULL) {
		return;
	}
	if (!fx_ensure_format(fx, pass->display_space)) {
		return;
	}

	// Nothing was saved, so there is nothing to put back
	if (fx->saved.image == VK_NULL_HANDLE) {
		return;
	}

	// Replacing what is there, not blending into it: the copy is the content
	// the region had before the redraw
	fx->used_this_frame = true;
	draw_image_in_pass(pass, fx->saved.ds, region, WLR_RENDER_BLEND_MODE_NONE,
		NULL, NULL, 2.0f, NULL, 1.0f, NULL, NULL, NULL);
}

/* ---- per-output state ---- */

/* The render pass and every pipeline built against it: they carry the format,
 * so they are made again when the pass' display_space changes. */
static void destroy_fx_resources(struct wlr_vk_fx *fx) {
	VkDevice dev = fx->renderer->dev->dev;

	if (fx->render_pass != VK_NULL_HANDLE) {
		vkDestroyRenderPass(dev, fx->render_pass, NULL);
		fx->render_pass = VK_NULL_HANDLE;
	}
	VkPipeline *pipelines[] = {
		&fx->pipe_down, &fx->pipe_up, &fx->pipe_down_encoded,
		&fx->pipe_up_decode, &fx->pipe_up_decode_effects,
		&fx->pipe_up_effects_display, &fx->pipe_box, &fx->pipe_copy,
	};
	for (size_t i = 0; i < sizeof(pipelines) / sizeof(pipelines[0]); i++) {
		if (*pipelines[i] != VK_NULL_HANDLE) {
			vkDestroyPipeline(dev, *pipelines[i], NULL);
			*pipelines[i] = VK_NULL_HANDLE;
		}
	}
}

static bool create_fx_resources(struct wlr_vk_fx *fx) {
	if (!create_render_pass(fx)) {
		return false;
	}

	fx->pipe_down = create_fx_pipeline(fx, fx->renderer->blur_down_module, NULL);
	fx->pipe_down_encoded = create_fx_pipeline(fx,
		fx->renderer->blur_down_encoded_module, NULL);
	fx->pipe_up = create_fx_pipeline(fx, fx->renderer->blur_up_module, NULL);
	fx->pipe_up_decode = create_fx_pipeline(fx,
		fx->renderer->blur_up_decode_module, NULL);
	fx->pipe_up_decode_effects = create_fx_pipeline(fx,
		fx->renderer->blur_up_decode_effects_module, NULL);
	fx->pipe_up_effects_display = create_fx_pipeline(fx,
		fx->renderer->blur_up_effects_display_module, NULL);
	fx->pipe_box = create_fx_pipeline(fx, fx->renderer->blur_box_module, NULL);

	// The same pipelines' state, with the plain texture shader: it copies a
	// region from one image to another (save/restore and the blur cache)
	VkSpecializationMapEntry spec_entry = {
		.constantID = 0,
		.offset = 0,
		.size = sizeof(uint32_t),
	};
	uint32_t transform = WLR_VK_TEXTURE_TRANSFORM_IDENTITY;
	VkSpecializationInfo specialization = {
		.mapEntryCount = 1,
		.pMapEntries = &spec_entry,
		.dataSize = sizeof(uint32_t),
		.pData = &transform,
	};

	fx->pipe_copy = create_fx_pipeline(fx, fx->renderer->tex_frag_module,
		&specialization);

	if (fx->pipe_down == VK_NULL_HANDLE || fx->pipe_up == VK_NULL_HANDLE ||
			fx->pipe_down_encoded == VK_NULL_HANDLE ||
			fx->pipe_up_decode == VK_NULL_HANDLE ||
			fx->pipe_up_decode_effects == VK_NULL_HANDLE ||
			fx->pipe_up_effects_display == VK_NULL_HANDLE ||
			fx->pipe_box == VK_NULL_HANDLE ||
			fx->pipe_copy == VK_NULL_HANDLE) {
		destroy_fx_resources(fx);
		return false;
	}

	return true;
}

/* The offscreen images carry the pass' format, so a change of display_space
 * rebuilds the images, the render pass and the pipelines. The wait is the rule
 * fx_release_targets() and fx_destroy() follow: the previous frames may still
 * refer to what is destroyed. */
static bool fx_ensure_format(struct wlr_vk_fx *fx, bool display_space) {
	if (fx->resources_created && fx->display_space == display_space) {
		return true;
	}

	if (fx->resources_created) {
		VkResult res = vkDeviceWaitIdle(fx->renderer->dev->dev);
		if (res != VK_SUCCESS) {
			wlr_vk_error("vkDeviceWaitIdle", res);
		}

		for (size_t i = 0; i < sizeof(fx->chain) / sizeof(fx->chain[0]); i++) {
			destroy_target(fx, &fx->chain[i]);
		}
		destroy_target(fx, &fx->saved);
		destroy_target(fx, &fx->anim);
		destroy_target(fx, &fx->optimized_blur);
		destroy_target(fx, &fx->optimized_no_blur);
		fx->optimized_valid = false;
		fx->allocated_bytes = 0;
		fx_update_stats(fx);

		destroy_fx_resources(fx);
		fx->resources_created = false;
	}

	fx->display_space = display_space;
	if (!create_fx_resources(fx)) {
		return false;
	}
	fx->resources_created = true;
	return true;
}

static bool fx_setup(struct wlr_vk_fx *fx) {
	fx->layout = get_or_create_pipeline_layout(fx->renderer,
		&(struct wlr_vk_pipeline_layout_key) {
			.filter_mode = WLR_SCALE_FILTER_BILINEAR,
		});
	if (fx->layout == NULL) {
		return false;
	}

	// The format-dependent resources and the images are made on first use,
	// see fx_ensure_format() and ensure_target()
	return true;
}

static void fx_destroy(struct wlr_vk_fx *fx) {
	struct wlr_vk_renderer *renderer = fx->renderer;
	VkDevice dev = renderer->dev->dev;

	// The effects of an output are per size and live in an addon on it:
	// `fx_try_get()` destroys them when the output changes size, in the middle
	// of a session, and the teardown of the output destroys them too. The
	// commands of the last frames may still refer to the images, framebuffers,
	// render passes, pipelines and descriptor sets destroyed below, so wait for
	// them first - without this the validation layer reports each of them as
	// destroyed while in use.
	VkResult res = vkDeviceWaitIdle(dev);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkDeviceWaitIdle", res);
	}

	for (size_t i = 0; i < sizeof(fx->chain) / sizeof(fx->chain[0]); i++) {
		destroy_target(fx, &fx->chain[i]);
	}
	destroy_target(fx, &fx->saved);
	destroy_target(fx, &fx->anim);
	destroy_target(fx, &fx->optimized_blur);
	destroy_target(fx, &fx->optimized_no_blur);

	destroy_fx_resources(fx);

	wl_list_remove(&fx->output_frame.link);
	wlr_addon_finish(&fx->addon);
	free(fx);
}

static void fx_handle_output_destroy(struct wlr_addon *addon) {
	fx_destroy(get_fx(addon));
}

static const struct wlr_addon_interface fx_addon_impl = {
	.name = "wlr_vk_fx",
	.destroy = fx_handle_output_destroy,
};

/* The state of the effects for an output of this size, created on first use
 * and recreated when the output is resized. */
void wlr_vk_fx_set_failures_for_test(struct wlr_renderer *wlr_renderer,
		const struct wlr_fx_failures *failures) {
	// wlr_renderer is the first member of wlr_vk_renderer
	struct wlr_vk_renderer *renderer = (struct wlr_vk_renderer *)wlr_renderer;
	renderer->fx_fail_effect_buffers = failures->effect_buffers;
	renderer->fx_fail_effect_capture = failures->effect_capture;
	renderer->fx_fail_target_copies = failures->target_copies;
}

static struct wlr_vk_fx *fx_try_get(struct wlr_vk_renderer *renderer,
		struct wlr_output *output, int width, int height) {
	if (output == NULL || width <= 0 || height <= 0) {
		return NULL;
	}

	// Test-only: the effect targets cannot be allocated (render/fx_failures.h)
	if (renderer->fx_fail_effect_buffers) {
		return NULL;
	}

	struct wlr_addon *addon = wlr_addon_find(&output->addons, output,
		&fx_addon_impl);
	if (addon != NULL) {
		struct wlr_vk_fx *fx = get_fx(addon);
		if (fx->renderer == renderer &&
				fx->width == width && fx->height == height) {
			return fx;
		}
		// The output was resized (or another renderer took it over): the images
		// and their framebuffers are the wrong size. The cached backdrop goes
		// with them, so the optimized blur has to be rendered again.
		fx_destroy(fx);
	}

	struct wlr_vk_fx *fx = calloc(1, sizeof(*fx));
	if (fx == NULL) {
		wlr_log_errno(WLR_ERROR, "Allocation failed");
		return NULL;
	}
	fx->renderer = renderer;
	fx->output = output;
	fx->width = width;
	fx->height = height;
	// Initialized before anything can fail, so that fx_destroy() always has
	// an addon and a listener to remove
	wlr_addon_init(&fx->addon, &output->addons, output, &fx_addon_impl);
	fx->output_frame.notify = fx_handle_output_frame;
	wl_signal_add(&output->events.frame, &fx->output_frame);

	if (!fx_setup(fx)) {
		wlr_log(WLR_ERROR, "Failed to set up the effects of output '%s'",
			output->name);
		fx_destroy(fx);
		return NULL;
	}

	return fx;
}

/* ---- the animation pass ---- */

/* What a built-in animation is: the node's box copied and drawn back over
 * itself, with the colors multiplied by @factor and the texture sampled with
 * @scale_x/@scale_y around the box's middle, drawn with the blend mode NONE —
 * the frame multiplied, and the squash sampled larger, exactly what the GLES2
 * programs return (render/gles2/fx_effect.c). A program of the caller's own
 * cannot run here: those are GLSL compiled at runtime and Vulkan has no
 * compiler, so only the built-ins have a path. */
/* The push constants of shaders/anim_fade.frag, in the texture layout's
 * fragment range (48 bytes in). */
struct wlr_vk_frag_anim_fade_pcr_data {
	float clamp_min[2];
	float clamp_max[2];
	float box_size[2];
	float middle[2];
	float scale[2];
	float fade;
};

/* Draws the squash's edge fade: the copied box from fx->anim over `region`,
 * the squeeze's scale around the box's middle, and the outer band mixed
 * toward the pixel already there by `fade` (see shaders/anim_fade.frag). */
static void draw_anim_fade_in_pass(struct wlr_vk_render_pass *pass,
		struct wlr_vk_fx *fx, const pixman_region32_t *region,
		const struct wlr_box *box, const struct wlr_box *copied,
		float scale_x, float scale_y, float fade) {
	struct wlr_vk_renderer *renderer = pass->renderer;
	VkCommandBuffer cb = pass->command_buffer->vk;
	struct wlr_vk_render_buffer *buffer = pass->render_buffer;
	int width = buffer->wlr_buffer->width;
	int height = buffer->wlr_buffer->height;

	struct wlr_vk_pipeline *pipe = setup_get_or_create_pipeline(pass->render_setup,
		&(struct wlr_vk_pipeline_key) {
			.source = WLR_VK_SHADER_SOURCE_TEXTURE,
			.layout = { .filter_mode = WLR_SCALE_FILTER_BILINEAR },
			.blend_mode = WLR_RENDER_BLEND_MODE_NONE,
			.texture_transform = WLR_VK_TEXTURE_TRANSFORM_IDENTITY,
			.anim_fade = true,
		});
	if (pipe == NULL) {
		pass->failed = true;
		return;
	}

	int rects_len;
	const pixman_box32_t *rects = pixman_region32_rectangles(
		(pixman_region32_t *)region, &rects_len);
	if (rects_len == 0) {
		return;
	}
	for (int i = 0; i < rects_len; i++) {
		if (pass->two_pass) {
			rect_union_add(&pass->updated_region, &rects[i]);
		}
	}

	struct wlr_vk_buffer_span span = vulkan_get_stage_span(renderer,
		rects_len * 4 * sizeof(float), 16);
	if (span.buffer == NULL) {
		pass->failed = true;
		return;
	}
	float *data = (float *)((char *)span.buffer->cpu_mapping + span.offset);
	for (int i = 0; i < rects_len; i++) {
		const pixman_box32_t *rect = &rects[i];
		float *inst = data + i * 4;
		inst[0] = (float)rect->x1 / width;
		inst[1] = (float)rect->y1 / height;
		inst[2] = (float)(rect->x2 - rect->x1) / width;
		inst[3] = (float)(rect->y2 - rect->y1) / height;
	}

	struct wlr_vk_vert_pcr_data vert = {
		.uv_off = { 0, 0 },
		.uv_size = { 1, 1 },
	};
	float proj[6];
	full_buffer_matrix(pass, proj);
	memcpy(vert.proj_packed, proj, sizeof(vert.proj_packed));

	// The clamp bounds are the copied box's texel centres (GLES2's
	// clamp-to-edge); the band's width is the full box's
	struct wlr_vk_frag_anim_fade_pcr_data frag = {
		.clamp_min = {
			((float)copied->x + 0.5f) / width,
			((float)copied->y + 0.5f) / height,
		},
		.clamp_max = {
			((float)(copied->x + copied->width) - 0.5f) / width,
			((float)(copied->y + copied->height) - 0.5f) / height,
		},
		.box_size = {
			(float)box->width / width, (float)box->height / height,
		},
		.middle = {
			((float)box->x + box->width * 0.5f) / width,
			((float)box->y + box->height * 0.5f) / height,
		},
		.scale = { scale_x, scale_y },
		.fade = fade,
	};
	_Static_assert(sizeof(frag) <= sizeof(struct wlr_vk_frag_texture_pcr_data),
		"the edge fade's push constants must fit the fragment range");

	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe->vk);
	pass->bound_pipeline = pipe->vk;
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe->layout->vk,
		0, 1, &fx->anim.ds, 0, NULL);
	vkCmdPushConstants(cb, pipe->layout->vk, VK_SHADER_STAGE_VERTEX_BIT, 0,
		sizeof(vert), &vert);
	vkCmdPushConstants(cb, pipe->layout->vk, VK_SHADER_STAGE_FRAGMENT_BIT,
		sizeof(vert), sizeof(frag), &frag);
	VkDeviceSize offset = span.offset;
	vkCmdBindVertexBuffers(cb, 0, 1, &span.buffer->buffer, &offset);
	vkCmdDraw(cb, 4, rects_len, 0, 0);
}

static void apply_animation_draw(struct wlr_vk_render_pass *pass,
		struct wlr_output *output, const struct wlr_box *box,
		const pixman_region32_t *clip, float factor,
		float scale_x, float scale_y, float fade) {
	// Where the animation changes nothing the frame is the one it started from:
	// no copy and no draw, which is also what makes the last frame of an
	// animation byte-identical to the frame without one. A scale above 1 is
	// not the same as no scale: the squash only shrinks, and the zoom
	// magnifies the box's innermost part onto the whole of it.
	const bool scaled = fabsf(scale_x - 1.0f) >= 1e-6f ||
		fabsf(scale_y - 1.0f) >= 1e-6f;
	if (factor >= 1.0f && !scaled) {
		return;
	}

	// The copy comes from the blend image, which only the two-pass render
	// pass has: the one-pass paths render onto the output image, which is not
	// allocated for sampling.
	if (!pass->two_pass) {
		static bool warned_two_pass = false;
		if (!warned_two_pass) {
			wlr_log(WLR_INFO, "Animations need the two-pass render pass; "
				"the slot is skipped");
			warned_two_pass = true;
		}
		return;
	}

	struct wlr_vk_render_buffer *buffer = pass->render_buffer;
	int width = buffer->wlr_buffer->width;
	int height = buffer->wlr_buffer->height;

	int x1 = box->x < 0 ? 0 : box->x;
	int y1 = box->y < 0 ? 0 : box->y;
	int x2 = box->x + box->width > width ? width : box->x + box->width;
	int y2 = box->y + box->height > height ? height : box->y + box->height;
	if (x2 <= x1 || y2 <= y1) {
		return;
	}

	// The pixels the slot may rework: the box on the buffer, and where the
	// node itself is visible when the walk passes a clip (see fx_animation.h)
	pixman_region32_t region;
	pixman_region32_init_rect(&region, x1, y1, x2 - x1, y2 - y1);
	if (clip != NULL) {
		pixman_region32_intersect(&region, &region, clip);
	}
	if (pixman_region32_empty(&region)) {
		pixman_region32_fini(&region);
		return;
	}

	struct wlr_vk_fx *fx = fx_try_get(pass->renderer, output, width, height);
	if (fx == NULL || !fx_ensure_format(fx, pass->display_space)) {
		pixman_region32_fini(&region);
		return;
	}
	fx->used_this_frame = true;

	bool copied = false;
	if (pass_suspend(pass)) {
		VkDescriptorSet blend_ds = blend_sampled_set(fx, buffer);
		if (blend_ds != VK_NULL_HANDLE) {
			copied = copy_region_to_target(fx, pass, &fx->anim, blend_ds,
				&region);
		}
		pass_resume(pass);
	}

	if (copied && scaled) {
		// The squash shrinks the copy (scale below 1), so the outer band
		// samples outside the box; anim_fade.frag clamps those samples to the
		// copied box (the edge texels GLES2 repeats) and, when `fade` is set,
		// mixes the band toward the pixel already there. A zoom magnifies its
		// middle (samples inside the box), so its band is empty and its fade
		// 0 takes the same path unchanged.
		struct wlr_box box_on_buffer = { .x = x1, .y = y1,
			.width = x2 - x1, .height = y2 - y1 };
		draw_anim_fade_in_pass(pass, fx, &region, box, &box_on_buffer,
			scale_x, scale_y, fade);
	} else if (copied) {
		// The squash magnifies about the box's middle, in the pass'
		// normalized coordinates: uv' = middle + (uv - middle) / scale, i.e.
		// the offset and size the vertex shader puts on top of the position.
		// The middle is the box's and not the drawn region's, so that a box
		// hanging off the output is shrunk like the whole of it would be.
		// The squash shrinks the copy (scale below 1, uv larger than the
		// region) and the zoom magnifies its middle (scale above 1, uv
		// inside the region); both are about the box's middle, the same
		// `middle + (uv - middle) / scale` the GLES2 programs compute.
		struct image_uv uv = {
			.size_x = 1.0f / scale_x,
			.size_y = 1.0f / scale_y,
		};
		if (scaled) {
			float middle_x = ((float)box->x + box->width * 0.5f) / width;
			float middle_y = ((float)box->y + box->height * 0.5f) / height;
			uv.offset_x = middle_x * (1.0f - uv.size_x);
			uv.offset_y = middle_y * (1.0f - uv.size_y);
		}

		draw_image_in_pass(pass, fx->anim.ds, &region,
			WLR_RENDER_BLEND_MODE_NONE, NULL, NULL, 2.0f, NULL, factor,
			scaled ? &uv : NULL, NULL, NULL);
	}

	pixman_region32_fini(&region);
}

struct vulkan_animation_ctx {
	struct wlr_vk_render_pass *pass;
	struct wlr_output *output;
};

static void draw_animation_slot(void *data, const struct fx_slot *slot,
		const struct wlr_box *box, const pixman_region32_t *clip) {
	struct vulkan_animation_ctx *ctx = data;

	if (slot->shader != NULL) {
		static bool warned_program = false;
		if (!warned_program) {
			wlr_log(WLR_INFO, "An animated effect program is GLES2-only; "
				"the slot is skipped on Vulkan (see "
				"design-decisions/renderer-divergences.md)");
			warned_program = true;
		}
		return;
	}

	float factor, scale_x, scale_y, fade;
	if (!fx_animation_builtin_at(slot->builtin,
			slot->parameters.linear_progress, slot->parameters.squash,
			slot->parameters.edge_fade, &factor, &scale_x, &scale_y,
			&fade)) {
		static bool warned_builtin = false;
		if (!warned_builtin) {
			wlr_log(WLR_INFO, "Built-in animation %d has no Vulkan path; "
				"the slot is skipped", (int)slot->builtin);
			warned_builtin = true;
		}
		return;
	}

	apply_animation_draw(ctx->pass, ctx->output, box, clip, factor, scale_x,
		scale_y, fade);
}

void vulkan_fx_end_animation(struct wlr_vk_render_pass *pass,
		struct wlr_scene_output *scene_output) {
	struct vulkan_animation_ctx ctx = {
		.pass = pass,
		.output = scene_output->output,
	};
	fx_animation_walk(&scene_output->scene->tree.node, draw_animation_slot,
		&ctx);
}
