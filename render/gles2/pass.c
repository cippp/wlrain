#include <stdlib.h>
#include <assert.h>
#include <math.h>
#include <pixman.h>
#include <time.h>
#include <unistd.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/region.h>
#include <wlr/util/transform.h>

#ifdef TRACY_ENABLE
#include <wlr/render/tracy.h>
#endif

#define CHECK_GL_UNIFORM(loc, name) do { \
\tGLenum _err = glGetError(); \
\tif (_err != GL_NO_ERROR) { \
\t\twlr_log(WLR_ERROR, "GL ERROR before glUniform %s (loc=%d): %x", name, (int)loc, _err); \
\t} \
\tglGetError(); \
} while (0)
#include "render/egl.h"
#include "render/fx_blur.h"
#include "render/fx_shadow.h"
#include "render/gles2.h"
#include "util/matrix.h"

#define MAX_QUADS 86 // 4kb

static const struct wlr_render_pass_impl render_pass_impl;

bool is_gles2_render_pass(const struct wlr_render_pass *render_pass) {
	return render_pass != NULL && render_pass->impl == &render_pass_impl;
}

static struct wlr_gles2_render_pass *get_render_pass(struct wlr_render_pass *wlr_pass) {
	assert(is_gles2_render_pass(wlr_pass));
	struct wlr_gles2_render_pass *pass = wl_container_of(wlr_pass, pass, base);
	return pass;
}

static bool render_pass_submit(struct wlr_render_pass *wlr_pass) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;
	struct wlr_gles2_render_timer *timer = pass->timer;
	bool ok = false;

#ifdef TRACY_ENABLE
	TRACY_FRAME_MARK;
	TRACY_ZONE_BEGIN(submit_ctx, "render_pass_submit");
	TRACY_ZONE_COLOR(submit_ctx, 0x00ff00);
	wlr_gles2_tracy_gpu_context_collect(renderer->tracy);
#endif

	push_gles2_debug(renderer);

	if (timer) {
		// clear disjoint flag
		GLint64 disjoint;
		renderer->procs.glGetInteger64vEXT(GL_GPU_DISJOINT_EXT, &disjoint);
		// set up the query
		renderer->procs.glQueryCounterEXT(timer->id, GL_TIMESTAMP_EXT);
		// get end-of-CPU-work time in GL time domain
		renderer->procs.glGetInteger64vEXT(GL_TIMESTAMP_EXT, &timer->gl_cpu_end);
		// get end-of-CPU-work time in CPU time domain
		clock_gettime(CLOCK_MONOTONIC, &timer->cpu_end);
	}

	if (pass->signal_timeline != NULL) {
		EGLSyncKHR sync = wlr_egl_create_sync(renderer->egl, -1);
		if (sync == EGL_NO_SYNC_KHR) {
			goto out;
		}

		int sync_file_fd = wlr_egl_dup_fence_fd(renderer->egl, sync);
		wlr_egl_destroy_sync(renderer->egl, sync);
		if (sync_file_fd < 0) {
			goto out;
		}

		ok = wlr_drm_syncobj_timeline_import_sync_file(pass->signal_timeline, pass->signal_point, sync_file_fd);
		close(sync_file_fd);
		if (!ok) {
			goto out;
		}
	} else {
		glFlush();
	}

	ok = true;

out:
	glBindFramebuffer(GL_FRAMEBUFFER, 0);

	pop_gles2_debug(renderer);
	wlr_egl_restore_context(&pass->prev_ctx);

	wlr_drm_syncobj_timeline_unref(pass->signal_timeline);
	wlr_buffer_unlock(pass->buffer->buffer);
	free(pass);

#ifdef TRACY_ENABLE
	TRACY_ZONE_END(submit_ctx);
#endif

	return ok;
}

static void render(const struct wlr_box *box, const pixman_region32_t *clip, GLint attrib) {
	pixman_region32_t region;
	pixman_region32_init_rect(&region, box->x, box->y, box->width, box->height);

	if (clip) {
		pixman_region32_intersect(&region, &region, clip);
	}

	int rects_len;
	const pixman_box32_t *rects = pixman_region32_rectangles(&region, &rects_len);
	if (rects_len == 0) {
		pixman_region32_fini(&region);
		return;
	}

	glEnableVertexAttribArray(attrib);

	for (int i = 0; i < rects_len;) {
		int batch = rects_len - i < MAX_QUADS ? rects_len - i : MAX_QUADS;
		int batch_end = batch + i;

		size_t vert_index = 0;
		GLfloat verts[MAX_QUADS * 6 * 2];
		for (; i < batch_end; i++) {
			const pixman_box32_t *rect = &rects[i];

			verts[vert_index++] = (GLfloat)(rect->x1 - box->x) / box->width;
			verts[vert_index++] = (GLfloat)(rect->y1 - box->y) / box->height;
			verts[vert_index++] = (GLfloat)(rect->x2 - box->x) / box->width;
			verts[vert_index++] = (GLfloat)(rect->y1 - box->y) / box->height;
			verts[vert_index++] = (GLfloat)(rect->x1 - box->x) / box->width;
			verts[vert_index++] = (GLfloat)(rect->y2 - box->y) / box->height;
			verts[vert_index++] = (GLfloat)(rect->x2 - box->x) / box->width;
			verts[vert_index++] = (GLfloat)(rect->y1 - box->y) / box->height;
			verts[vert_index++] = (GLfloat)(rect->x2 - box->x) / box->width;
			verts[vert_index++] = (GLfloat)(rect->y2 - box->y) / box->height;
			verts[vert_index++] = (GLfloat)(rect->x1 - box->x) / box->width;
			verts[vert_index++] = (GLfloat)(rect->y2 - box->y) / box->height;
		}

		glVertexAttribPointer(attrib, 2, GL_FLOAT, GL_FALSE, 0, verts);
		glDrawArrays(GL_TRIANGLES, 0, batch * 6);
	}

	glDisableVertexAttribArray(attrib);

	pixman_region32_fini(&region);
}

static void set_proj_matrix(GLint loc, float proj[9], const struct wlr_box *box) {
	float gl_matrix[9];
	wlr_matrix_identity(gl_matrix);
	wlr_matrix_translate(gl_matrix, box->x, box->y);
	wlr_matrix_scale(gl_matrix, box->width, box->height);
	wlr_matrix_multiply(gl_matrix, proj, gl_matrix);
	glUniformMatrix3fv(loc, 1, GL_FALSE, gl_matrix);
}

static void set_tex_matrix(GLint loc, enum wl_output_transform trans,
		const struct wlr_fbox *box) {
	float tex_matrix[9];
	wlr_matrix_identity(tex_matrix);
	wlr_matrix_translate(tex_matrix, box->x, box->y);
	wlr_matrix_scale(tex_matrix, box->width, box->height);
	wlr_matrix_translate(tex_matrix, .5, .5);

	// since textures have a different origin point we have to transform
	// differently if we are rotating
	if (trans & WL_OUTPUT_TRANSFORM_90) {
		wlr_matrix_transform(tex_matrix, wlr_output_transform_invert(trans));
	} else {
		wlr_matrix_transform(tex_matrix, trans);
	}
	wlr_matrix_translate(tex_matrix, -.5, -.5);

	glUniformMatrix3fv(loc, 1, GL_FALSE, tex_matrix);
}

static void setup_blending(enum wlr_render_blend_mode mode) {
	switch (mode) {
	case WLR_RENDER_BLEND_MODE_PREMULTIPLIED:
		glEnable(GL_BLEND);
		break;
	case WLR_RENDER_BLEND_MODE_NONE:
		glDisable(GL_BLEND);
		break;
	}
}

static bool wlr_gles2_fx_active(const struct wlr_gles2_fx_options *fx) {
	return fx != NULL && (!fx_corner_fradii_is_empty(&fx->corners) ||
		clipped_fregion_is_valid(&fx->clipped_region) ||
		!fx_vignette_is_empty(fx->vignette) || fx->grain > 0.0f ||
		!fx_color_filter_is_identity(&fx->color_filter));
}

// Sets the fx shader uniforms. size/position are in framebuffer coordinates,
// the clipped region too (a zero/empty region disables the cutout).
static void set_fx_corners_uniforms(const struct wlr_gles2_fx_corners_locations *locs,
		const struct wlr_box *dst_box, const struct wlr_gles2_fx_options *fx) {
	const struct fx_corner_fradii *radii = &fx->corners;
	const struct clipped_fregion *clip = &fx->clipped_region;
	// The radii belong to the effect's area, which is not always the box that
	// is drawn (a blur draws the whole buffer but rounds like its node)
	const struct wlr_box *box = !wlr_box_empty(&fx->clip_box) ? &fx->clip_box : dst_box;

	glUniform2f(locs->size, box->width, box->height);
	glUniform2f(locs->position, box->x, box->y);
	glUniform1f(locs->radius_top_left, radii->top_left);
	glUniform1f(locs->radius_top_right, radii->top_right);
	glUniform1f(locs->radius_bottom_left, radii->bottom_left);
	glUniform1f(locs->radius_bottom_right, radii->bottom_right);

	glUniform2f(locs->clip_size, clip->area.width, clip->area.height);
	glUniform2f(locs->clip_position, clip->area.x, clip->area.y);
	glUniform1f(locs->clip_radius_top_left, clip->corners.top_left);
	glUniform1f(locs->clip_radius_top_right, clip->corners.top_right);
	glUniform1f(locs->clip_radius_bottom_left, clip->corners.bottom_left);
	glUniform1f(locs->clip_radius_bottom_right, clip->corners.bottom_right);
	// Below 2 the mask is a circle anyway: the shader takes 2 as its floor
	glUniform1f(locs->squircle, fx->squircle > 2.0f ? fx->squircle : 2.0f);
	glUniform3f(locs->vignette, fx->vignette.strength, fx->vignette.inner,
		fx->vignette.outer);
	glUniform1f(locs->grain, fx->grain);
	// A rect has no colour to filter: its programs have no such uniform, and
	// their location is -1, which this call ignores
	glUniform3f(locs->color_filter, fx->color_filter.saturation,
		fx->color_filter.brightness, fx->color_filter.contrast);
}

#define MESH_MAX_VERTICES 1024

/* The triangles of a mesh, drawn as they are: interlaced x, y, u, v, one
 * attribute pair each. The array holds one draw's worth, so a mesh bigger than
 * it is drawn in pieces — a drag's grid is as fine as the mesh says, and a mesh
 * past the array used to be dropped whole (the window vanished mid-drag
 * instead of being drawn in pieces). Stepping by the whole array would skip the
 * vertices the modulo took off, and the triangles between two pieces would not
 * be drawn; a piece therefore ends on a triangle. */
static void draw_mesh(GLint pos_attrib, GLint uv_attrib,
		const struct wlr_fx_mesh *mesh) {
	GLfloat verts[MESH_MAX_VERTICES * 4];
	glEnableVertexAttribArray(pos_attrib);
	if (uv_attrib >= 0) {
		glEnableVertexAttribArray(uv_attrib);
	}
	for (size_t first = 0; first < mesh->len;) {
		size_t count = mesh->len - first;
		if (count > MESH_MAX_VERTICES) {
			count = MESH_MAX_VERTICES;
		}
		count -= count % 3;
		if (count == 0) {
			break;
		}
		for (size_t i = 0; i < count; i++) {
			const struct wlr_fx_mesh_vertex *v = &mesh->vertices[first + i];
			verts[i * 4 + 0] = v->x;
			verts[i * 4 + 1] = v->y;
			verts[i * 4 + 2] = v->u;
			verts[i * 4 + 3] = v->v;
		}
		glVertexAttribPointer(pos_attrib, 2, GL_FLOAT, GL_FALSE,
			4 * sizeof(GLfloat), verts);
		if (uv_attrib >= 0) {
			glVertexAttribPointer(uv_attrib, 2, GL_FLOAT, GL_FALSE,
				4 * sizeof(GLfloat), verts + 2);
		}
		glDrawArrays(GL_TRIANGLES, 0, (GLsizei)count);
		first += count;
	}
	if (uv_attrib >= 0) {
		glDisableVertexAttribArray(uv_attrib);
	}
	glDisableVertexAttribArray(pos_attrib);
}

/* The mesh's triangles are the whole of what the node draws, so unlike a quad
 * they cannot be split into the clip's rectangles: the scissor does the cutting
 * and the triangles are drawn once per rectangle. That is what keeps the paint
 * inside the damage, which matters for more than tidiness — a frame is drawn into
 * one of the output's buffers, and a buffer that was written where nobody said it
 * would be is a buffer with an old frame's pixels left in it when it is shown. */
static void draw_mesh_clipped(GLint pos_attrib, GLint uv_attrib,
		const struct wlr_fx_mesh *mesh, const pixman_region32_t *clip) {
	if (clip == NULL) {
		draw_mesh(pos_attrib, uv_attrib, mesh);
		return;
	}
	int rects_len;
	const pixman_box32_t *rects = pixman_region32_rectangles(clip, &rects_len);
	if (rects_len == 0) {
		return;
	}
	glEnable(GL_SCISSOR_TEST);
	for (int i = 0; i < rects_len; i++) {
		if (rects[i].x1 == rects[i].x2 || rects[i].y1 == rects[i].y2) {
			continue;
		}
		glScissor(rects[i].x1, rects[i].y1, rects[i].x2 - rects[i].x1,
			rects[i].y2 - rects[i].y1);
		draw_mesh(pos_attrib, uv_attrib, mesh);
	}
	glDisable(GL_SCISSOR_TEST);
}

/* A texture drawn as the triangles of `options->mesh` instead of its box's quad.
 * The projection is the one the quad path sets up for the box, so the mesh's
 * positions (0..1 of the box) land where the buffer is; the texture coordinates
 * come from the mesh and are already 0..1 of the texture, so there is no
 * tex_proj. The clip region is not applied: the scene only builds a mesh for a
 * buffer whose damage it has just enough of */
static void render_pass_add_mesh_(struct wlr_render_pass *wlr_pass,
		const struct wlr_render_texture_options *options,
		struct wlr_gles2_texture *texture, float alpha,
		struct wlr_gles2_mesh_shader *shader) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;
	const struct wlr_fx_mesh *mesh = options->mesh;

	if (mesh->len == 0) {
		return;
	}

	struct wlr_box dst_box;
	wlr_render_texture_options_get_dst_box(options, &dst_box);
	struct wlr_fbox src_fbox;
	wlr_render_texture_options_get_src_box(options, &src_fbox);
	// The mesh keeps its uv in 0..1 of the box, in the output buffer's
	// orientation; the texture's own coordinates come from the same source box
	// and transform the quad path uses. Half a texel in on both sides puts the
	// grid on the centres of the texels, as the mesh builder used to do, so a
	// cell stretched at an edge cannot smear a whole texel.
	const float tex_width = options->texture->width;
	const float tex_height = options->texture->height;
	src_fbox.x = (src_fbox.x + 0.5) / tex_width;
	src_fbox.y = (src_fbox.y + 0.5) / tex_height;
	src_fbox.width = src_fbox.width > 1.0 ? (src_fbox.width - 1.0) / tex_width :
		src_fbox.width / tex_width;
	src_fbox.height = src_fbox.height > 1.0 ? (src_fbox.height - 1.0) / tex_height :
		src_fbox.height / tex_height;

	push_gles2_debug(renderer);

	setup_blending(!texture->has_alpha && alpha == 1.0 ?
		WLR_RENDER_BLEND_MODE_NONE : options->blend_mode);

	glUseProgram(shader->program);

	glActiveTexture(GL_TEXTURE0);
	// The target is the texture's own: a dma-buf is an external image and
	// only its own target samples it (see the caller, which picks the shader
	// that declares the sampler for it)
	glBindTexture(texture->target, texture->tex);

	switch (options->filter_mode) {
	case WLR_SCALE_FILTER_BILINEAR:
		glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		break;
	case WLR_SCALE_FILTER_NEAREST:
		glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		break;
	}

	glUniform1i(shader->tex, 0);
	glUniform1f(shader->alpha, alpha);
	if (shader->force_opaque >= 0) {
		glUniform1f(shader->force_opaque, options->force_opaque != NULL
			? *options->force_opaque : 0.0f);
	}
	set_proj_matrix(shader->proj, pass->projection_matrix, &dst_box);
	set_tex_matrix(shader->tex_proj, options->transform, &src_fbox);

	draw_mesh_clipped(shader->pos_attrib, shader->uv_attrib, mesh,
		options->clip);

	glBindTexture(texture->target, 0);
	pop_gles2_debug(renderer);
}

/* A texture drawn through a mesh with its effects on: the rounded corners, the
 * cutout and the colour filter are measured on the box point each vertex came
 * from (see tex_round_*.frag), so a deformed window keeps its rounded corner
 * wherever its body goes. Without this a warped buffer went through tex_mesh,
 * which has no corners at all: the window squared off for as long as the drag
 * lasted, and came back round at the settle. */
static void render_pass_add_texture_mesh_(struct wlr_render_pass *wlr_pass,
		const struct wlr_render_texture_options *options,
		struct wlr_gles2_texture *texture, float alpha,
		struct wlr_gles2_tex_shader *shader,
		const struct wlr_gles2_fx_corners_locations *corners,
		const struct wlr_gles2_fx_options *fx) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;

	struct wlr_box dst_box;
	struct wlr_fbox src_fbox;
	wlr_render_texture_options_get_dst_box(options, &dst_box);
	wlr_render_texture_options_get_src_box(options, &src_fbox);
	// The same half-texel inset the plain mesh uses (see render_pass_add_mesh_)
	const float tex_width = options->texture->width;
	const float tex_height = options->texture->height;
	src_fbox.x = (src_fbox.x + 0.5) / tex_width;
	src_fbox.y = (src_fbox.y + 0.5) / tex_height;
	src_fbox.width = src_fbox.width > 1.0 ? (src_fbox.width - 1.0) / tex_width :
		src_fbox.width / tex_width;
	src_fbox.height = src_fbox.height > 1.0 ? (src_fbox.height - 1.0) / tex_height :
		src_fbox.height / tex_height;

	push_gles2_debug(renderer);

	// A corner is a hole in the destination, so it needs blending
	setup_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);
	glUseProgram(shader->program);

	glActiveTexture(GL_TEXTURE0);
	glBindTexture(texture->target, texture->tex);
	switch (options->filter_mode) {
	case WLR_SCALE_FILTER_BILINEAR:
		glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		break;
	case WLR_SCALE_FILTER_NEAREST:
		glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		break;
	}

	glUniform1i(shader->tex, 0);
	glUniform1f(shader->alpha, alpha);
	if (shader->force_opaque >= 0) {
		glUniform1f(shader->force_opaque, options->force_opaque != NULL
			? *options->force_opaque : 0.0f);
	}
	set_proj_matrix(shader->proj, pass->projection_matrix, &dst_box);
	set_tex_matrix(shader->tex_proj, options->transform, &src_fbox);
	set_fx_corners_uniforms(corners, &dst_box, fx);
	// The shapes are measured on the undeformed box point the triangle came
	// from, which the vertex attribute already carries in buffer orientation
	glUniform1i(shader->mesh_space, 1);

	draw_mesh_clipped(shader->pos_attrib, shader->uv_attrib, options->mesh,
		options->clip);

	glBindTexture(texture->target, 0);
	pop_gles2_debug(renderer);
}

static void render_pass_add_texture_(struct wlr_render_pass *wlr_pass,
		const struct wlr_render_texture_options *options,
		const struct wlr_gles2_fx_options *fx) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;
	struct wlr_gles2_texture *texture = gles2_get_texture(options->texture);

	struct wlr_gles2_tex_shader *shader = NULL;
	const struct wlr_gles2_fx_corners_locations *corners = NULL;

	switch (texture->target) {
	case GL_TEXTURE_2D:
		if (texture->has_alpha) {
			if (wlr_gles2_fx_active(fx)) {
				shader = &renderer->shaders.tex_round_rgba.base;
				corners = &renderer->shaders.tex_round_rgba.corners;
			} else {
				shader = &renderer->shaders.tex_rgba;
			}
		} else {
			if (wlr_gles2_fx_active(fx)) {
				shader = &renderer->shaders.tex_round_rgbx.base;
				corners = &renderer->shaders.tex_round_rgbx.corners;
			} else {
				shader = &renderer->shaders.tex_rgbx;
			}
		}
		break;
	case GL_TEXTURE_EXTERNAL_OES:
		// EGL_EXT_image_dma_buf_import_modifiers requires
		// GL_OES_EGL_image_external
		assert(renderer->exts.OES_egl_image_external);
		shader = &renderer->shaders.tex_ext;
		break;
	default:
		abort();
	}

	struct wlr_box dst_box;
	struct wlr_fbox src_fbox;
	wlr_render_texture_options_get_src_box(options, &src_fbox);
	wlr_render_texture_options_get_dst_box(options, &dst_box);
	float alpha = wlr_render_texture_options_get_alpha(options);

	src_fbox.x /= options->texture->width;
	src_fbox.y /= options->texture->height;
	src_fbox.width /= options->texture->width;
	src_fbox.height /= options->texture->height;

	if (options->wait_timeline != NULL) {
		int sync_file_fd =
			wlr_drm_syncobj_timeline_export_sync_file(options->wait_timeline, options->wait_point);
		if (sync_file_fd < 0) {
			return;
		}

		EGLSyncKHR sync = wlr_egl_create_sync(renderer->egl, sync_file_fd);
		close(sync_file_fd);
		if (sync == EGL_NO_SYNC_KHR) {
			return;
		}

		bool ok = wlr_egl_wait_sync(renderer->egl, sync);
		wlr_egl_destroy_sync(renderer->egl, sync);
		if (!ok) {
			return;
		}
	}

	if (!wlr_fx_mesh_is_empty(options->mesh)) {
		// The plain mesh program has no corners: with effects on, the rounded
		// one draws the triangles and keeps them
		if (texture->target == GL_TEXTURE_EXTERNAL_OES) {
			// A dma-buf is read through its own sampler, so the triangles
			// need a program that declares it: without this the window's
			// content was the one part of a dragged window that did not bend,
			// and it slid out of its own frame for the length of the drag
			render_pass_add_mesh_(wlr_pass, options, texture, alpha,
				&renderer->shaders.tex_mesh_ext);
		} else if (corners != NULL) {
			render_pass_add_texture_mesh_(wlr_pass, options, texture, alpha,
				shader, corners, fx);
		} else {
			render_pass_add_mesh_(wlr_pass, options, texture, alpha,
				&renderer->shaders.tex_mesh);
		}
		return;
	}

	push_gles2_debug(renderer);

	// Rounded corners need blending to punch holes in the destination
	setup_blending(corners != NULL ? WLR_RENDER_BLEND_MODE_PREMULTIPLIED :
		(!texture->has_alpha && alpha == 1.0 ?
		WLR_RENDER_BLEND_MODE_NONE : options->blend_mode));

	glUseProgram(shader->program);

	GLenum err_before = glGetError();
	if (err_before != GL_NO_ERROR) {
		wlr_log(WLR_ERROR, "GL ERROR before uniforms in render_pass_add_texture_ (program=%u): %x",
			shader->program, err_before);
	}

	glActiveTexture(GL_TEXTURE0);
	glBindTexture(texture->target, texture->tex);

	switch (options->filter_mode) {
	case WLR_SCALE_FILTER_BILINEAR:
		glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		break;
	case WLR_SCALE_FILTER_NEAREST:
		glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		break;
	}

	glUniform1i(shader->tex, 0);
	if ((err_before = glGetError()) != GL_NO_ERROR)
		wlr_log(WLR_ERROR, "GL ERROR after glUniform1i(tex=%d): %x", (int)shader->tex, err_before);
	glUniform1f(shader->alpha, alpha);
	if ((err_before = glGetError()) != GL_NO_ERROR)
		wlr_log(WLR_ERROR, "GL ERROR after glUniform1f(alpha=%d): %x", (int)shader->alpha, err_before);
	if (shader->force_opaque >= 0) {
		glUniform1f(shader->force_opaque, options->force_opaque != NULL
			? *options->force_opaque : 0.0f);
		if ((err_before = glGetError()) != GL_NO_ERROR)
			wlr_log(WLR_ERROR, "GL ERROR after glUniform1f(force_opaque=%d): %x",
				(int)shader->force_opaque, err_before);
	}
	set_proj_matrix(shader->proj, pass->projection_matrix, &dst_box);
	if ((err_before = glGetError()) != GL_NO_ERROR)
		wlr_log(WLR_ERROR, "GL ERROR after set_proj_matrix(proj=%d): %x", (int)shader->proj, err_before);
	set_tex_matrix(shader->tex_proj, options->transform, &src_fbox);
	if ((err_before = glGetError()) != GL_NO_ERROR)
		wlr_log(WLR_ERROR, "GL ERROR after set_tex_matrix(tex_proj=%d): %x", (int)shader->tex_proj, err_before);
	if (corners != NULL) {
		set_fx_corners_uniforms(corners, &dst_box, fx);
		if ((err_before = glGetError()) != GL_NO_ERROR)
			wlr_log(WLR_ERROR, "GL ERROR after set_fx_corners_uniforms: %x", err_before);
		// A quad takes the shapes on gl_FragCoord, whatever the last draw with
		// this program was. The mesh path leaves `mesh_space` at 1 to read the
		// corner off the triangle's own texture coordinate, and a uniform
		// outlives the draw: a window drawn through a mesh once (a drag) was, as
		// a quad afterwards, read on a texture coordinate it does not have —
		// (0, 0), so every fragment measured a corner far outside the box and
		// the whole window was discarded
		glUniform1i(shader->mesh_space, 0);
	}

	render(&dst_box, options->clip, shader->pos_attrib);

	glBindTexture(texture->target, 0);
	pop_gles2_debug(renderer);
}

/* The gradient's uv frame. The range is relative to the box the rect fills and
 * the shader works in framebuffer coordinates. No y flip is needed: the quad
 * projection maps the box so that gl_FragCoord matches it (that is what the
 * corner uniforms already rely on), which is the same top-left origin Vulkan's
 * gl_FragCoord has, so both renderers produce the same uv. */
static void set_gradient_uniforms(struct wlr_gles2_gradient_locations *locs,
		const struct fx_gradient *gradient, const struct wlr_box *box) {
	int colors_size = gradient->colors_size;
	if (colors_size > FX_GRADIENT_MAX_COLORS) {
		colors_size = FX_GRADIENT_MAX_COLORS;
	}

	glUniform1i(locs->kind, gradient->kind);
	glUniform1i(locs->colors_size, colors_size);
	glUniform4fv(locs->colors, colors_size, gradient->colors);
	glUniform2f(locs->uv_offset,
		(float)(box->x + gradient->range.x),
		(float)(box->y + gradient->range.y));
	glUniform2f(locs->uv_scale,
		gradient->range.width > 0 ? 1.0f / (float)gradient->range.width : 0.0f,
		gradient->range.height > 0 ? 1.0f / (float)gradient->range.height : 0.0f);
	glUniform1f(locs->angle, gradient->angle);
	glUniform2f(locs->origin, gradient->origin[0], gradient->origin[1]);
	glUniform1i(locs->blend, gradient->blend ? 1 : 0);
}

/* A rect drawn as the triangles of `options->mesh` instead of its box's quad:
 * a warp. The mesh's uv is the box-space point each vertex came from, which is
 * what quad_round.frag measures the corners, the cutout, the vignette and the
 * gradient on — a deformed ring keeps its hole where the window is, not where
 * the box used to be. The clip region is the scissor here, once per rectangle
 * of it: a mesh is not a quad and cannot be cut into the region's rectangles. */
static void render_pass_add_rect_mesh_(struct wlr_render_pass *wlr_pass,
		const struct wlr_render_rect_options *options,
		const struct wlr_gles2_fx_options *fx) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;
	struct wlr_buffer *wlr_buffer = pass->buffer->buffer;
	const struct wlr_fx_mesh *mesh = options->mesh;
	struct wlr_box box;
	wlr_render_rect_options_get_box(options, wlr_buffer, &box);

	bool gradient = options->gradient != NULL &&
		options->gradient->colors != NULL && options->gradient->colors_size > 0;
	bool fx_active = wlr_gles2_fx_active(fx);

	// A gradient reads its ramp on the box-space point the triangle came from,
	// and only the rounded programs carry that point: the plain gradient
	// program has no uv, so a mesh drawn through it would take its ramp from
	// the framebuffer and slide over the shape. Without fx the rounded
	// uniforms are all inert (no radius, no cutout, no vignette).
	static const struct wlr_gles2_fx_options no_fx = {0};
	GLint pos_attrib, uv_attrib;
	push_gles2_debug(renderer);
	if (fx_active || gradient) {
		struct wlr_gles2_quad_round_shader *shader = gradient
			? &renderer->shaders.quad_round_gradient
			: &renderer->shaders.quad_round;
		glUseProgram(shader->program);
		setup_blending(fx_active ? WLR_RENDER_BLEND_MODE_PREMULTIPLIED :
			options->blend_mode);
		set_proj_matrix(shader->proj, pass->projection_matrix, &box);
		if (gradient) {
			set_gradient_uniforms(&shader->gradient, options->gradient, &box);
		} else {
			glUniform4f(shader->color, options->color.r, options->color.g,
				options->color.b, options->color.a);
		}
		set_fx_corners_uniforms(&shader->corners, &box,
			fx_active ? fx : &no_fx);
		glUniform1i(shader->mesh_space, 1);
		pos_attrib = shader->pos_attrib;
		uv_attrib = shader->uv_attrib;
	} else {
		// Nothing to round or cut out: the plain program draws the triangles,
		// and its uv is unused
		struct wlr_gles2_quad_shader *shader = &renderer->shaders.quad;
		glUseProgram(shader->program);
		setup_blending(options->color.a == 1.0
			? WLR_RENDER_BLEND_MODE_NONE : options->blend_mode);
		set_proj_matrix(shader->proj, pass->projection_matrix, &box);
		glUniform4f(shader->color, options->color.r, options->color.g,
			options->color.b, options->color.a);
		pos_attrib = shader->pos_attrib;
		uv_attrib = -1;
	}

	// Cut by the scissor, rectangle by rectangle: the scene grows the node's
	// visible region to the hull of the deformed rect, so the clip has the bulge
	// in it and the paint stays inside the damage (see draw_mesh_clipped())
	draw_mesh_clipped(pos_attrib, uv_attrib, mesh, options->clip);

	pop_gles2_debug(renderer);
}

static void render_pass_add_rect_(struct wlr_render_pass *wlr_pass,
		const struct wlr_render_rect_options *options,
		const struct wlr_gles2_fx_options *fx) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;

	const struct wlr_render_color *color = &options->color;
	struct wlr_box box;
	struct wlr_buffer *wlr_buffer = pass->buffer->buffer;
	wlr_render_rect_options_get_box(options, wlr_buffer, &box);

	// A gradient without stops draws nothing at all: the shader has no color to
	// interpolate, so the rect is skipped rather than asking it to clamp over an
	// empty array.
	bool gradient = options->gradient != NULL && options->gradient->colors != NULL &&
		options->gradient->colors_size > 0;

	if (!wlr_fx_mesh_is_empty(options->mesh)) {
		render_pass_add_rect_mesh_(wlr_pass, options, fx);
		return;
	}

	// A rounded rect with a clipped region (the border ring) is drawn as its
	// box and the fragment shader throws the hole away: skip it instead, the
	// same way the box shadow does (see render/fx_shadow.h). The mesh path
	// above is not cut that way: its hole is measured in the box the triangles
	// came from. The clip is built as the box less the inset hole, which gives
	// the four bands the renderer already knows how to draw.
	pixman_region32_t ring_clip;
	const pixman_region32_t *clip = options->clip;
	bool has_ring = false;
	if (fx != NULL) {
		struct wlr_box skip;
		if (fx_shadow_cutout_rect(&fx->clipped_region, &skip)) {
			pixman_region32_init_rect(&ring_clip, box.x, box.y,
				box.width, box.height);
			if (options->clip != NULL) {
				pixman_region32_intersect(&ring_clip, &ring_clip,
					options->clip);
			}
			pixman_region32_t hole;
			pixman_region32_init_rect(&hole, skip.x, skip.y,
				skip.width, skip.height);
			pixman_region32_subtract(&ring_clip, &ring_clip, &hole);
			pixman_region32_fini(&hole);
			clip = &ring_clip;
			has_ring = true;
		}
	}

	push_gles2_debug(renderer);
	if (gradient) {
		// Same rounding and cutout as a solid rect, in the gradient programs.
		bool fx_active = wlr_gles2_fx_active(fx);
		setup_blending(fx_active ? WLR_RENDER_BLEND_MODE_PREMULTIPLIED :
			options->blend_mode);
		if (fx_active) {
			struct wlr_gles2_quad_round_shader *shader =
				&renderer->shaders.quad_round_gradient;
			glUseProgram(shader->program);
			set_proj_matrix(shader->proj, pass->projection_matrix, &box);
			set_fx_corners_uniforms(&shader->corners, &box, fx);
			/* Same exponent as the solid rounded rect: a gradient border is
			 * the window's frame, and it has to end where the window's mask
			 * ends (the Vulkan gradient pipeline carries it in the free half of
			 * its origin vec4, see gradient.frag) */
			glUniform1f(shader->corners.squircle,
				fx->squircle > 2.0f ? fx->squircle : 2.0f);
			// This program is the mesh path's too, and the quad measures on
			// the framebuffer
			glUniform1i(shader->mesh_space, 0);
			set_gradient_uniforms(&shader->gradient, options->gradient, &box);
			render(&box, clip, shader->pos_attrib);
		} else {
			struct wlr_gles2_quad_shader *shader =
				&renderer->shaders.quad_gradient;
			glUseProgram(shader->program);
			set_proj_matrix(shader->proj, pass->projection_matrix, &box);
			set_gradient_uniforms(&shader->gradient, options->gradient, &box);
			render(&box, clip, shader->pos_attrib);
		}
		if (has_ring) {
			pixman_region32_fini(&ring_clip);
		}
		pop_gles2_debug(renderer);
		return;
	}

	if (wlr_gles2_fx_active(fx)) {
		// Premultiplied blending keeps the content under the rounded corners
		setup_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);
		glUseProgram(renderer->shaders.quad_round.program);
		set_proj_matrix(renderer->shaders.quad_round.proj,
			pass->projection_matrix, &box);
		glUniform4f(renderer->shaders.quad_round.color,
			color->r, color->g, color->b, color->a);
		set_fx_corners_uniforms(&renderer->shaders.quad_round.corners, &box, fx);
		// The quad path measures its shapes on the framebuffer (see
		// quad_round.frag); the program is the same one the mesh path uses
		glUniform1i(renderer->shaders.quad_round.mesh_space, 0);
		render(&box, clip, renderer->shaders.quad_round.pos_attrib);
	} else {
		enum wlr_render_blend_mode blend_mode =
			color->a == 1.0 ? WLR_RENDER_BLEND_MODE_NONE : options->blend_mode;
		if (blend_mode == WLR_RENDER_BLEND_MODE_NONE &&
				options->clip == NULL &&
				box.x == 0 && box.y == 0 &&
				box.width == wlr_buffer->width &&
				box.height == wlr_buffer->height) {
			glClearColor(color->r, color->g, color->b, color->a);
			glClear(GL_COLOR_BUFFER_BIT);
		} else {
			setup_blending(blend_mode);
			glUseProgram(renderer->shaders.quad.program);
			set_proj_matrix(renderer->shaders.quad.proj,
				pass->projection_matrix, &box);
			glUniform4f(renderer->shaders.quad.color,
				color->r, color->g, color->b, color->a);
			render(&box, clip, renderer->shaders.quad.pos_attrib);
		}
	}

	if (has_ring) {
		pixman_region32_fini(&ring_clip);
	}
	pop_gles2_debug(renderer);
}

/* The fx data of the generic options, as the fx functions want it. The blur and
 * the shadow do not come through here: they build their own, because they need
 * the extra clip_box (the drawn box is bigger than the effect's area). */
static bool fx_from_options(const struct fx_corner_fradii *corners,
		const struct clipped_fregion *clipped_region, float squircle,
		struct fx_vignette vignette, float grain,
		const struct fx_color_filter *color_filter,
		struct wlr_gles2_fx_options *fx) {
	if (fx_corner_fradii_is_empty(corners) &&
			!clipped_fregion_is_valid(clipped_region) &&
			fx_vignette_is_empty(vignette) && grain <= 0.0f &&
			fx_color_filter_is_identity(color_filter)) {
		return false;
	}

	*fx = (struct wlr_gles2_fx_options) {
		.corners = *corners,
		.clipped_region = *clipped_region,
		.squircle = squircle,
		.vignette = vignette,
		.grain = grain,
		.color_filter = color_filter != NULL ? *color_filter : FX_COLOR_FILTER_NONE,
	};
	return true;
}

static void render_pass_add_texture(struct wlr_render_pass *wlr_pass,
		const struct wlr_render_texture_options *options) {
	struct wlr_gles2_fx_options fx;

	render_pass_add_texture_(wlr_pass, options,
		fx_from_options(&options->corners, &options->clipped_region,
			options->squircle, FX_VIGNETTE_NONE, 0.0f, options->color_filter,
			&fx) ? &fx : NULL);
}

static void render_pass_add_rect(struct wlr_render_pass *wlr_pass,
		const struct wlr_render_rect_options *options) {
	struct wlr_gles2_fx_options fx;

	render_pass_add_rect_(wlr_pass, options,
		fx_from_options(&options->corners, &options->clipped_region,
			options->squircle, options->vignette, options->grain, NULL,
			&fx) ? &fx : NULL);
}

static void render_pass_add_box_shadow(struct wlr_render_pass *wlr_pass,
		const struct wlr_box_shadow_options *options);
static void render_pass_add_blur(struct wlr_render_pass *wlr_pass,
		const struct wlr_blur_options *options, struct wlr_output *output);
static bool render_pass_add_optimized_blur(struct wlr_render_pass *wlr_pass,
		const struct wlr_blur_cache_options *options, struct wlr_output *output);
static void render_pass_save_region(struct wlr_render_pass *wlr_pass,
		const pixman_region32_t *region, struct wlr_output *output);
static void render_pass_restore_region(struct wlr_render_pass *wlr_pass,
		const pixman_region32_t *region, struct wlr_output *output);

static const struct wlr_render_pass_impl render_pass_impl = {
	.submit = render_pass_submit,
	.add_texture = render_pass_add_texture,
	.add_rect = render_pass_add_rect,
	.add_box_shadow = render_pass_add_box_shadow,
	.add_blur = render_pass_add_blur,
	.add_optimized_blur = render_pass_add_optimized_blur,
	.save_region = render_pass_save_region,
	.restore_region = render_pass_restore_region,
};

void wlr_gles2_render_pass_add_fx_rect(struct wlr_render_pass *wlr_pass,
		const struct wlr_render_rect_options *options,
		const struct wlr_gles2_fx_options *fx) {
	render_pass_add_rect_(wlr_pass, options, fx);
}

void wlr_gles2_render_pass_add_fx_texture(struct wlr_render_pass *wlr_pass,
		const struct wlr_render_texture_options *options,
		const struct wlr_gles2_fx_options *fx) {
	render_pass_add_texture_(wlr_pass, options, fx);
}

// Copies `region` (framebuffer coordinates) of `src` into `dst`, both of them
// output-sized buffers, and leaves the pass rendering into its own target. The
// copy is 1:1 and unblended: the destination pixels are replaced, not mixed.
// Returns false when nothing was copied: what `dst` holds then is not defined,
// so a caller that keeps the result (the optimized blur's cache) must drop it.
#ifdef WLR_HAS_FX

static bool render_pass_copy_region(struct wlr_render_pass *wlr_pass,
		const pixman_region32_t *region, struct wlr_buffer *dst, struct wlr_buffer *src) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;

	if (pixman_region32_empty(region)) {
		return false;
	}

	// Test-only: the failures below need allocation trouble, which no test can
	// arrange (render/fx_failures.h)
	if (renderer->fx_fail_target_copies) {
		return false;
	}

	struct wlr_gles2_buffer *dst_buffer = gles2_buffer_get_or_create(renderer, dst);
	if (dst_buffer == NULL) {
		return false;
	}

	struct wlr_texture *texture = wlr_texture_from_buffer(&renderer->wlr_renderer, src);
	if (texture == NULL) {
		return false;
	}

	pixman_region32_t clipped;
	pixman_region32_init(&clipped);
	pixman_region32_intersect_rect(&clipped, region, 0, 0, dst->width, dst->height);

	if (pixman_region32_not_empty(&clipped)) {
		glBindFramebuffer(GL_FRAMEBUFFER, gles2_buffer_get_fbo(dst_buffer));
		glViewport(0, 0, dst->width, dst->height);

		render_pass_add_texture_(wlr_pass, &(struct wlr_render_texture_options) {
			.texture = texture,
			.src_box = (struct wlr_fbox) {
				.x = 0, .y = 0,
				.width = texture->width, .height = texture->height,
			},
			.dst_box = (struct wlr_box) {
				.x = 0, .y = 0,
				.width = dst->width, .height = dst->height,
			},
			.clip = &clipped,
			.transform = WL_OUTPUT_TRANSFORM_NORMAL,
			.blend_mode = WLR_RENDER_BLEND_MODE_NONE,
		}, NULL);

		struct wlr_buffer *pass_buffer = pass->buffer->buffer;
		glBindFramebuffer(GL_FRAMEBUFFER, gles2_buffer_get_fbo(pass->buffer));
		glViewport(0, 0, pass_buffer->width, pass_buffer->height);
	}

	bool copied = pixman_region32_not_empty(&clipped);

	pixman_region32_fini(&clipped);
	wlr_texture_destroy(texture);
	return copied;
}

static void render_pass_save_region(struct wlr_render_pass *wlr_pass,
		const pixman_region32_t *region, struct wlr_output *output) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_buffer *pass_buffer = pass->buffer->buffer;

	struct wlr_gles2_fx_buffers *fx_buffers = wlr_gles2_fx_buffers_try_get(output,
		pass_buffer->width, pass_buffer->height);
	if (fx_buffers == NULL || fx_buffers->saved_pixels_buffer == NULL) {
		return;
	}

	// Best effort: if the copy fails there is nothing to restore later, and
	// the frame is drawn as if the region had not been saved
	fx_buffers->used_this_frame = true;
	(void)render_pass_copy_region(wlr_pass, region,
		fx_buffers->saved_pixels_buffer, pass_buffer);
}

static void render_pass_restore_region(struct wlr_render_pass *wlr_pass,
		const pixman_region32_t *region, struct wlr_output *output) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_buffer *pass_buffer = pass->buffer->buffer;

	struct wlr_gles2_fx_buffers *fx_buffers = wlr_gles2_fx_buffers_try_get(output,
		pass_buffer->width, pass_buffer->height);
	if (fx_buffers == NULL || fx_buffers->saved_pixels_buffer == NULL) {
		return;
	}

	// Best effort, like the save: a failed restore leaves the frame as it is
	fx_buffers->used_this_frame = true;
	(void)render_pass_copy_region(wlr_pass, region, pass_buffer,
		fx_buffers->saved_pixels_buffer);
}

// One step of the dual-Kawase filter: renders `current` into the other of the
// two ping-pong buffers and updates it. Every buffer is the size of the pass'
// target, so the pass projection matrix applies to them unchanged - the
// scaling comes from the shader (which reads two texels per written texel for
// blur1, half a texel for blur2) and from `clip`, which only covers the part
// of the buffer that holds valid data for this level.
/* One step of the chain: its shader, the level it reads, and the spread it
 * uses in that shader's `radius` uniform (the scene's radius for blur1/blur2,
 * 0 for the box kind's resamples and blur_data_box_radius() for its box
 * passes). A box step reads and writes the same level and runs along one axis,
 * so `halfpixel` is one texel of the level in that direction. */
struct blur_step {
	const struct wlr_gles2_blur_shader *shader;
	int src_level;
	float radius;
	bool box;
	bool vertical;
};

/* `effects` is NULL for a plain step; for the last upsample it carries the
 * parameters of the brightness/contrast/saturation/noise pass, folded into the
 * same fragment shader (and `shader` is then that shader's base). */
static bool blur_step(struct wlr_gles2_render_pass *pass,
		struct wlr_gles2_fx_buffers *fx_buffers, struct wlr_buffer **current,
		const struct blur_step *step, const struct blur_data *blur_data,
		const pixman_region32_t *clip,
		const struct wlr_gles2_blur_effects_tail_shader *effects) {
	const struct wlr_gles2_blur_shader *shader = step->shader;
	int src_level = step->src_level;
	bool downscale = shader == &pass->buffer->renderer->shaders.blur1;
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;
	struct wlr_buffer *source = *current;
	struct wlr_buffer *target = source == fx_buffers->effects_buffer
		? fx_buffers->effects_buffer_swapped : fx_buffers->effects_buffer;

	struct wlr_texture *texture = wlr_texture_from_buffer(&renderer->wlr_renderer, source);
	if (texture == NULL) {
		return false;
	}
	struct wlr_gles2_texture *gles2_texture = gles2_get_texture(texture);

	struct wlr_gles2_buffer *target_buffer = gles2_buffer_get_or_create(renderer, target);
	if (target_buffer == NULL) {
		wlr_texture_destroy(texture);
		return false;
	}

#ifdef TRACY_ENABLE
	// The level goes into the zone name: `src_level` is what this step reads,
	// and a downscale writes the level after it (see fx_blur_step_zone_name())
	enum fx_blur_step_kind kind = downscale ? FX_BLUR_STEP_DOWN :
		(step->box ? FX_BLUR_STEP_BOX : FX_BLUR_STEP_UP);
	int zone_level = downscale ? src_level :
		(step->box ? src_level : src_level - 1);
	struct tracy_gpu_zone_context step_zone;
	wlr_gles2_tracy_gpu_zone_begin(&step_zone, renderer,
		fx_blur_step_zone_name(kind, zone_level));
#endif

	struct wlr_box buffer_box = {
		.x = 0, .y = 0,
		.width = target->width, .height = target->height,
	};

	push_gles2_debug(renderer);

	glBindFramebuffer(GL_FRAMEBUFFER, gles2_buffer_get_fbo(target_buffer));
	glViewport(0, 0, target->width, target->height);

	// Every step replaces its target instead of blending into it
	glDisable(GL_BLEND);

	glUseProgram(shader->program);

	glActiveTexture(GL_TEXTURE0);
	glBindTexture(gles2_texture->target, gles2_texture->tex);
	glTexParameteri(gles2_texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(gles2_texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glUniform1i(shader->tex, 0);

	glUniform1f(shader->radius, step->radius);
	if (effects != NULL) {
		glUniform1f(effects->brightness, blur_data->brightness);
		glUniform1f(effects->contrast, blur_data->contrast);
		glUniform1f(effects->saturation, blur_data->saturation);
		glUniform1f(effects->noise, blur_data->noise);
		glUniform3f(effects->tint, blur_data->tint[0], blur_data->tint[1],
			blur_data->tint[2]);
		glUniform1f(effects->tint_amount, blur_data->tint_amount);
		glUniform1f(effects->adaptive, blur_data->adaptive);
		glUniform1f(effects->adaptive_min, blur_data->adaptive_min);
		glUniform1f(effects->adaptive_max, blur_data->adaptive_max);
	}
	if (step->box) {
		// One texel of the level along the axis the box runs on
		glUniform2f(shader->halfpixel,
			step->vertical ? 0.0f : 1.0f / texture->width,
			step->vertical ? 1.0f / texture->height : 0.0f);
	} else if (downscale) {
		glUniform2f(shader->halfpixel,
			0.5f / (texture->width / 2.0f), 0.5f / (texture->height / 2.0f));
	} else {
		glUniform2f(shader->halfpixel,
			0.5f / (texture->width * 2.0f), 0.5f / (texture->height * 2.0f));
	}

	// Clamp the samples to the level that has been rendered so far, so the
	// edges of the buffer are extended instead of sampling stale contents
	float level_width = ceilf(texture->width / (float)(1 << src_level));
	float level_height = ceilf(texture->height / (float)(1 << src_level));
	glUniform2f(shader->uv_min, 0.5f / texture->width, 0.5f / texture->height);
	glUniform2f(shader->uv_max,
		(level_width - 0.5f) / texture->width,
		(level_height - 0.5f) / texture->height);

	set_proj_matrix(shader->proj, pass->projection_matrix, &buffer_box);
	struct wlr_fbox src_fbox = { .x = 0, .y = 0, .width = 1, .height = 1 };
	set_tex_matrix(shader->tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &src_fbox);

	render(&buffer_box, clip, shader->pos_attrib);

	glBindTexture(gles2_texture->target, 0);
	pop_gles2_debug(renderer);

	wlr_texture_destroy(texture);
	*current = target;

#ifdef TRACY_ENABLE
	wlr_gles2_tracy_gpu_zone_end(&step_zone);
#endif

	return true;
}

// Runs the dual-Kawase chain starting from `current` (a buffer the pass can
// read) and returns the buffer holding the blurred result, or NULL if a step
// failed. `clip` is in framebuffer coordinates. The FBO is left bound to the
// last target; the caller has to restore the pass' own target.
static struct wlr_buffer *run_blur_chain(struct wlr_gles2_render_pass *pass,
		struct wlr_gles2_fx_buffers *fx_buffers, struct wlr_buffer *current,
		const struct blur_data *blur_data, const pixman_region32_t *clip) {
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;
	pixman_region32_t scaled_damage;
	pixman_region32_init(&scaled_damage);

#ifdef TRACY_ENABLE
	TRACY_ZONE_BEGIN(blur_ctx, "run_blur_chain");
	TRACY_ZONE_COLOR(blur_ctx, 0xff00ff);
	struct tracy_gpu_zone_context chain_zone;
	wlr_gles2_tracy_gpu_zone_begin(&chain_zone, renderer, "blur_chain");
#endif

	/* The box kind spends the radius on the box passes below: its down and up
	 * resamples run at radius 0, which is a plain bilinear 2x2 average (blur1) and
	 * a bilinear upsample (blur2) */
	bool box = blur_data->kind == BLUR_KIND_BOX;
	float resample_radius = box ? 0.0f : blur_data->radius;

	// Downscale, then upscale again: the classic dual-Kawase ping-pong
	for (int i = 0; i < blur_data->num_passes; i++) {
		wlr_region_scale(&scaled_damage, clip, 1.0f / (1 << (i + 1)));
		const struct blur_step step = {
			.shader = &renderer->shaders.blur1,
			.src_level = i,
			.radius = resample_radius,
		};
		if (!blur_step(pass, fx_buffers, &current, &step, blur_data,
				&scaled_damage, NULL)) {
#ifdef TRACY_ENABLE
			wlr_gles2_tracy_gpu_zone_end(&chain_zone);
			TRACY_ZONE_END(blur_ctx);
#endif
			pixman_region32_fini(&scaled_damage);
			return NULL;
		}
	}

	if (box) {
		// Three boxes each way at the deepest level, in place: H, V, H, V, H, V
		wlr_region_scale(&scaled_damage, clip,
			1.0f / (1 << blur_data->num_passes));
		float box_radius = (float)blur_data_box_radius(blur_data);
		for (int i = 0; i < 6; i++) {
			const struct blur_step step = {
				.shader = &renderer->shaders.blur_box,
				.src_level = blur_data->num_passes,
				.radius = box_radius,
				.box = true,
				.vertical = (i % 2) == 1,
			};
			if (!blur_step(pass, fx_buffers, &current, &step, blur_data,
					&scaled_damage, NULL)) {
#ifdef TRACY_ENABLE
				wlr_gles2_tracy_gpu_zone_end(&chain_zone);
				TRACY_ZONE_END(blur_ctx);
#endif
				pixman_region32_fini(&scaled_damage);
				return NULL;
			}
		}
	}
	/* The effects are per-pixel, so the last upsample applies them itself
	 * instead of a pass of its own (blur2_effects.frag) */
	bool effects = blur_data_should_parameters_blur_effects(
		(struct blur_data *)blur_data);

	for (int i = blur_data->num_passes - 1; i >= 0; i--) {
		wlr_region_scale(&scaled_damage, clip, 1.0f / (1 << i));
		const struct wlr_gles2_blur_effects_tail_shader *tail =
			(effects && i == 0) ? &renderer->shaders.blur2_effects : NULL;
		const struct blur_step step = {
			.shader = tail != NULL ? &tail->base : &renderer->shaders.blur2,
			.src_level = i + 1,
			.radius = resample_radius,
		};
		if (!blur_step(pass, fx_buffers, &current, &step, blur_data,
				&scaled_damage, tail)) {
#ifdef TRACY_ENABLE
			wlr_gles2_tracy_gpu_zone_end(&chain_zone);
			TRACY_ZONE_END(blur_ctx);
#endif
			pixman_region32_fini(&scaled_damage);
			return NULL;
		}
	}

	pixman_region32_fini(&scaled_damage);

#ifdef TRACY_ENABLE
	wlr_gles2_tracy_gpu_zone_end(&chain_zone);
	TRACY_ZONE_END(blur_ctx);
#endif

	return current;
}

static void render_pass_add_blur(struct wlr_render_pass *wlr_pass,
		const struct wlr_blur_options *options, struct wlr_output *output) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;
	struct wlr_buffer *pass_buffer = pass->buffer->buffer;

	// A blur with 0 passes or radius is disabled entirely: no offscreen buffer
	// is touched and the pass keeps going exactly as without the effect. The
	// decision itself is shared with the Vulkan path (render/fx_blur.h).
	struct fx_blur_plan plan;
	if (!fx_blur_plan_init(&plan, options, pass_buffer->width,
			pass_buffer->height)) {
		struct wlr_frame_stats *stats = wlr_output_frame_stats(output);
		if (stats != NULL) {
			stats->blur_zero_radius++;
		}
		return;
	}

	struct wlr_gles2_fx_buffers *fx_buffers = wlr_gles2_fx_buffers_try_get(output,
		pass_buffer->width, pass_buffer->height);
	if (fx_buffers == NULL) {
		fx_blur_plan_finish(&plan);
		return;
	}
	fx_buffers->used_this_frame = true;
	fx_blur_plan_set_cache(&plan,
		wlr_gles2_fx_buffers_has_optimized_blur(output));

	if (pixman_region32_not_empty(&plan.damage)) {
		struct wlr_buffer *current = NULL;

		// The optimized blur is a cached blurred backdrop: at full strength
		// just sample it; at a partial strength re-blur its clean source. The
		// cache is only used once the optimized blur node has filled it for this
		// output size: before that it holds garbage (the buffers are created
		// lazily, and an output resize empties them).
		if (plan.sample_cache) {
			current = fx_buffers->optimized_blur_buffer;
		} else {
			current = run_blur_chain(pass, fx_buffers,
				plan.use_cache ? fx_buffers->optimized_no_blur_buffer : pass_buffer,
				&plan.blur_data, &plan.damage);
		}

		// Render back into the pass' own target
		glBindFramebuffer(GL_FRAMEBUFFER, gles2_buffer_get_fbo(pass->buffer));
		glViewport(0, 0, pass_buffer->width, pass_buffer->height);

		if (current != NULL) {
			// Draw the blurred copy of the buffer over the node, rounded like a
			// rounded texture. The blur was read from the framebuffer, so it is
			// never transformed and its texture is mapped 1:1: only the node's
			// region (the clip) is affected, and the corners are relative to the
			// node's box, not to the buffer that is drawn (see clip_box)
			struct wlr_texture *blur_texture =
				wlr_texture_from_buffer(&renderer->wlr_renderer, current);
			if (blur_texture != NULL) {
				struct wlr_render_texture_options tex_options = options->base;
				tex_options.texture = blur_texture;
				if (!wlr_fx_mesh_is_empty(options->base.mesh)) {
					// Through the warp's triangles, the node's box is the
					// destination and the same region of the blurred frame
					// is the source: its uv is 0..1 of that box, which
					// the texture matrix maps to the box's pixels
					struct wlr_box dst = options->base.dst_box;
					tex_options.dst_box = dst;
					tex_options.src_box = (struct wlr_fbox) {
						.x = dst.x, .y = dst.y,
						.width = dst.width, .height = dst.height,
					};
				} else {
					tex_options.dst_box = (struct wlr_box) {
						.x = 0, .y = 0,
						.width = current->width, .height = current->height,
					};
					tex_options.src_box = (struct wlr_fbox) {
						.x = 0, .y = 0,
						.width = current->width, .height = current->height,
					};
				}
				tex_options.transform = WL_OUTPUT_TRANSFORM_NORMAL;
				tex_options.blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED;

				struct wlr_gles2_fx_options fx = {
					.corners = options->base.corners,
					.clipped_region = options->base.clipped_region,
					// The exponent comes with the corners: a blurred sheet
					// with round corners and a squircle window leaves a
					// crescent of sharp backdrop at each corner
					.squircle = options->base.squircle,
					.color_filter = FX_COLOR_FILTER_NONE,
					.clip_box = options->base.dst_box,
				};
#ifdef TRACY_ENABLE
				// The GPU side of the draw back, the same zone the Vulkan
				// path records around its blur_draw
				struct tracy_gpu_zone_context draw_zone;
				wlr_gles2_tracy_gpu_zone_begin(&draw_zone, renderer,
					"blur_draw");
#endif
				wlr_gles2_render_pass_add_fx_texture(wlr_pass, &tex_options, &fx);
#ifdef TRACY_ENABLE
				wlr_gles2_tracy_gpu_zone_end(&draw_zone);
#endif
				wlr_texture_destroy(blur_texture);
			}
		}
	}

	fx_blur_plan_finish(&plan);
}

static bool render_pass_add_optimized_blur(struct wlr_render_pass *wlr_pass,
		const struct wlr_blur_cache_options *options, struct wlr_output *output) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_buffer *pass_buffer = pass->buffer->buffer;

	struct wlr_gles2_fx_buffers *fx_buffers = wlr_gles2_fx_buffers_try_get(output,
		pass_buffer->width, pass_buffer->height);
	if (fx_buffers == NULL || fx_buffers->optimized_blur_buffer == NULL ||
			fx_buffers->optimized_no_blur_buffer == NULL) {
		return false;
	}
	fx_buffers->used_this_frame = true;

	struct fx_blur_cache_plan plan;
	if (!fx_blur_cache_plan_init(&plan, options)) {
		return false;
	}

	struct wlr_buffer *blurred = run_blur_chain(pass, fx_buffers, pass_buffer,
		&plan.blur_data, &plan.clip);
	if (blurred == NULL) {
		// The blur chain failed, so the cache holds no backdrop the blur
		// nodes could sample
		fx_buffers->optimized_blur_valid = false;
		fx_blur_cache_plan_finish(&plan);
		return false;
	}

	// The blurred backdrop, and the clean source for partial re-blurs. If
	// either copy fails the cache holds the previous backdrop (or, before the
	// first one, whatever the buffer was allocated with), so it must not be
	// sampled: the blur nodes go back to blurring the pass' own buffer.
	bool backdrop = render_pass_copy_region(wlr_pass, &plan.clip,
		fx_buffers->optimized_blur_buffer, blurred);
	bool source = render_pass_copy_region(wlr_pass, &plan.clip,
		fx_buffers->optimized_no_blur_buffer, pass_buffer);
	fx_buffers->optimized_blur_valid = backdrop && source;

	fx_blur_cache_plan_finish(&plan);
	return fx_buffers->optimized_blur_valid;
}

#else

/* Effects built out (-Dfx=disabled): the entry points still exist, so the pass
 * interface is identical, and drawing one does nothing. A scene tree with no
 * effect node never asks for them anyway. */

static void render_pass_add_box_shadow(struct wlr_render_pass *wlr_pass,
		const struct wlr_box_shadow_options *options) {
}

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

static const char *reset_status_str(GLenum status) {
	switch (status) {
	case GL_GUILTY_CONTEXT_RESET_KHR:
		return "guilty";
	case GL_INNOCENT_CONTEXT_RESET_KHR:
		return "innocent";
	case GL_UNKNOWN_CONTEXT_RESET_KHR:
		return "unknown";
	default:
		return "<invalid>";
	}
}

struct wlr_gles2_render_pass *begin_gles2_buffer_pass(struct wlr_gles2_buffer *buffer,
		struct wlr_egl_context *prev_ctx, struct wlr_gles2_render_timer *timer,
		struct wlr_drm_syncobj_timeline *signal_timeline, uint64_t signal_point) {
	struct wlr_gles2_renderer *renderer = buffer->renderer;
	struct wlr_buffer *wlr_buffer = buffer->buffer;

	if (renderer->procs.glGetGraphicsResetStatusKHR) {
		GLenum status = renderer->procs.glGetGraphicsResetStatusKHR();
		if (status != GL_NO_ERROR) {
			wlr_log(WLR_ERROR, "GPU reset (%s)", reset_status_str(status));
			wl_signal_emit_mutable(&renderer->wlr_renderer.events.lost, NULL);
			return NULL;
		}
	}

	GLint fbo = gles2_buffer_get_fbo(buffer);
	if (!fbo) {
		return NULL;
	}

	struct wlr_gles2_render_pass *pass = calloc(1, sizeof(*pass));
	if (pass == NULL) {
		return NULL;
	}

	wlr_render_pass_init(&pass->base, &render_pass_impl);
	wlr_buffer_lock(wlr_buffer);
	pass->buffer = buffer;
	pass->timer = timer;
	pass->prev_ctx = *prev_ctx;
	if (signal_timeline != NULL) {
		pass->signal_timeline = wlr_drm_syncobj_timeline_ref(signal_timeline);
		pass->signal_point = signal_point;
	}

	matrix_projection(pass->projection_matrix, wlr_buffer->width, wlr_buffer->height);

	push_gles2_debug(renderer);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);

	glViewport(0, 0, wlr_buffer->width, wlr_buffer->height);
	glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	glDisable(GL_SCISSOR_TEST);
	pop_gles2_debug(renderer);

	return pass;
}

#ifdef WLR_HAS_FX

static void render_pass_add_box_shadow(struct wlr_render_pass *wlr_pass,
		const struct wlr_box_shadow_options *options) {
	struct wlr_gles2_render_pass *pass = get_render_pass(wlr_pass);
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;

	const struct wlr_render_color *color = &options->base.color;
	struct wlr_box box;
	struct wlr_buffer *wlr_buffer = pass->buffer->buffer;
	wlr_render_rect_options_get_box(&options->base, wlr_buffer, &box);

	push_gles2_debug(renderer);

	// The box shadow needs premultiplied blending to punch holes
	setup_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);

	glUseProgram(renderer->shaders.box_shadow.program);
	set_proj_matrix(renderer->shaders.box_shadow.proj,
		pass->projection_matrix, &box);
	glUniform4f(renderer->shaders.box_shadow.color,
		color->r, color->g, color->b, color->a);

	glUniform1f(renderer->shaders.box_shadow.blur_sigma, options->blur_sigma);
	glUniform1f(renderer->shaders.box_shadow.glow_range, options->glow_range);
	glUniform1f(renderer->shaders.box_shadow.glow_power, options->glow_power);

	// The shadow rounds with the radii of the window it belongs to, per
	// corner, and cuts the window out with the same clipped region every
	// other fx draw takes
	struct wlr_gles2_fx_options fx = {
		.corners = options->base.corners,
		.clipped_region = options->base.clipped_region,
		.squircle = options->base.squircle,
		.color_filter = FX_COLOR_FILTER_NONE,
	};
	set_fx_corners_uniforms(&renderer->shaders.box_shadow.corners, &box, &fx);

	/* A shadow drawn through a mesh is the triangles the window is drawn as:
	 * the silhouette and the cutout are measured at the box-space point each
	 * triangle came from, so the shadow bends with the window instead of
	 * staying under where the window used to be. The interior is still drawn
	 * and thrown away - the ring below is in the framebuffer's coordinates and
	 * the deformed shape does not follow them. */
	if (!wlr_fx_mesh_is_empty(options->base.mesh)) {
		glUniform1i(renderer->shaders.box_shadow.mesh_space, 1);
		draw_mesh_clipped(renderer->shaders.box_shadow.pos_attrib,
			renderer->shaders.box_shadow.uv_attrib, options->base.mesh,
			options->base.clip);
		pop_gles2_debug(renderer);
		return;
	}
	glUniform1i(renderer->shaders.box_shadow.mesh_space, 0);

	/* The interior of the client's rounded rect is cut out by the shader, so
	 * it is drawn and thrown away; skip it instead (see render/fx_shadow.h) */
	pixman_region32_t ring;
	struct wlr_box skip;
	const pixman_region32_t *clip_region = options->base.clip;
	bool has_ring = fx_shadow_cutout_rect(&options->base.clipped_region, &skip);
	if (has_ring) {
		pixman_region32_init_rect(&ring, box.x, box.y, box.width, box.height);
		if (clip_region != NULL) {
			pixman_region32_intersect(&ring, &ring, clip_region);
		}
		pixman_region32_t hole;
		pixman_region32_init_rect(&hole, skip.x, skip.y, skip.width, skip.height);
		pixman_region32_subtract(&ring, &ring, &hole);
		pixman_region32_fini(&hole);
		clip_region = &ring;
	}

	render(&box, clip_region, renderer->shaders.box_shadow.pos_attrib);

	if (has_ring) {
		pixman_region32_fini(&ring);
	}

	pop_gles2_debug(renderer);
}

#endif
