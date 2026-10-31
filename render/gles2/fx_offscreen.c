/*
 * Offscreen buffers the dual-Kawase blur renders into.
 *
 * Ported from scenefx (https://github.com/wlrfx/scenefx), MIT licensed
 * (fx_offscreen_buffers.c / fx_framebuffer.c).
 *
 * One set of buffers lives per output, attached with a wlr_addon so it is
 * destroyed together with the output (the wlr_buffers come from the output's
 * own allocator, which goes away with it). wlroots already turns any
 * wlr_buffer into a GLES2 FBO (see gles2_buffer_get_fbo), so unlike scenefx
 * there is no framebuffer bookkeeping to do here: the blur just needs
 * output-sized buffers to ping-pong between.
 */

#include <stdlib.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/addon.h>
#include <wlr/util/log.h>

#include "render/fx_failures.h"
#include "render/gles2.h"

static void drop_fx_buffers(struct wlr_gles2_fx_buffers *buffers) {
	if (buffers->effects_buffer != NULL) {
		wlr_buffer_drop(buffers->effects_buffer);
		buffers->effects_buffer = NULL;
	}
	if (buffers->effects_buffer_swapped != NULL) {
		wlr_buffer_drop(buffers->effects_buffer_swapped);
		buffers->effects_buffer_swapped = NULL;
	}
	if (buffers->saved_pixels_buffer != NULL) {
		wlr_buffer_drop(buffers->saved_pixels_buffer);
		buffers->saved_pixels_buffer = NULL;
	}
	if (buffers->optimized_blur_buffer != NULL) {
		wlr_buffer_drop(buffers->optimized_blur_buffer);
		buffers->optimized_blur_buffer = NULL;
	}
	if (buffers->optimized_no_blur_buffer != NULL) {
		wlr_buffer_drop(buffers->optimized_no_blur_buffer);
		buffers->optimized_no_blur_buffer = NULL;
	}
}

void wlr_gles2_fx_buffers_destroy(struct wlr_gles2_fx_buffers *buffers) {
	drop_fx_buffers(buffers);
	wl_list_remove(&buffers->link);
	wlr_addon_finish(&buffers->addon);
	free(buffers);
}

static void fx_buffers_handle_destroy(struct wlr_addon *addon) {
	struct wlr_gles2_fx_buffers *buffers =
		wl_container_of(addon, buffers, addon);
	wlr_gles2_fx_buffers_destroy(buffers);
}

static const struct wlr_addon_interface fx_buffers_addon_impl = {
	.name = "wlr_gles2_fx_buffers",
	.destroy = fx_buffers_handle_destroy,
};

// An output-sized buffer the blur can be rendered into
static struct wlr_buffer *allocate_fx_buffer(struct wlr_gles2_renderer *renderer,
		struct wlr_allocator *allocator, int width, int height, bool has_alpha) {
	const struct wlr_gles2_pixel_format *pix_format =
		get_gles2_format_from_gl(GL_RGBA, GL_UNSIGNED_BYTE, has_alpha);
	if (pix_format == NULL) {
		return NULL;
	}

	const struct wlr_drm_format_set *texture_formats = wlr_renderer_get_texture_formats(
		&renderer->wlr_renderer, renderer->wlr_renderer.render_buffer_caps);
	const struct wlr_drm_format *format = texture_formats != NULL
		? wlr_drm_format_set_get(texture_formats, pix_format->drm_format) : NULL;
	if (format == NULL) {
		wlr_log(WLR_ERROR, "Failed to get a supported texture format while allocating an effect buffer");
		return NULL;
	}

	return wlr_allocator_create_buffer(allocator, width, height, format);
}

struct wlr_gles2_fx_buffers *wlr_gles2_fx_buffers_try_get(struct wlr_output *output,
		int width, int height) {
	struct wlr_gles2_fx_buffers *buffers = NULL;

	if (output == NULL || output->allocator == NULL || output->renderer == NULL ||
			!wlr_renderer_is_gles2(output->renderer)) {
		return NULL;
	}

	// Test-only: the buffers cannot be allocated (render/fx_failures.h)
	if (gles2_get_renderer(output->renderer)->fx_fail_effect_buffers) {
		return NULL;
	}

	struct wlr_addon *addon = wlr_addon_find(&output->addons, output,
		&fx_buffers_addon_impl);
	if (addon != NULL) {
		buffers = wl_container_of(addon, buffers, addon);
		if (buffers->width == width && buffers->height == height) {
			return buffers;
		}
		// The output was resized: allocate the buffers again. The cached
		// backdrop (and the copy of its clean source) is gone with them, so the
		// optimized blur has to be rendered again before it is sampled.
		buffers->optimized_blur_valid = false;
		wlr_gles2_fx_buffers_destroy(buffers);
	}

	struct wlr_gles2_renderer *renderer = gles2_get_renderer(output->renderer);

	buffers = calloc(1, sizeof(*buffers));
	if (buffers == NULL) {
		wlr_log_errno(WLR_ERROR, "Allocation failed");
		return NULL;
	}
	buffers->width = width;
	buffers->height = height;

	// The effect buffers are sampled and blended, so they need alpha; the copy
	// of the untouched pixels is opaque and is only ever overwritten wholesale
	buffers->effects_buffer = allocate_fx_buffer(renderer, output->allocator,
		width, height, true);
	buffers->effects_buffer_swapped = allocate_fx_buffer(renderer, output->allocator,
		width, height, true);
	buffers->saved_pixels_buffer = allocate_fx_buffer(renderer, output->allocator,
		width, height, false);
	// The optimized blur is a cached blurred backdrop (alpha) plus the clean
	// unblurred source, so a partial-strength re-blur can start from it
	buffers->optimized_blur_buffer = allocate_fx_buffer(renderer, output->allocator,
		width, height, true);
	buffers->optimized_no_blur_buffer = allocate_fx_buffer(renderer, output->allocator,
		width, height, false);
	if (buffers->effects_buffer == NULL || buffers->effects_buffer_swapped == NULL ||
			buffers->saved_pixels_buffer == NULL || buffers->optimized_blur_buffer == NULL ||
			buffers->optimized_no_blur_buffer == NULL) {
		wlr_log(WLR_ERROR, "Failed to allocate the effect buffers of output '%s'",
			output->name);
		drop_fx_buffers(buffers);
		free(buffers);
		return NULL;
	}

	wlr_addon_init(&buffers->addon, &output->addons, output, &fx_buffers_addon_impl);
	wl_list_insert(&renderer->fx_buffers, &buffers->link);
	return buffers;
}

bool wlr_gles2_fx_buffers_has_optimized_blur(struct wlr_output *output) {
	if (output == NULL) {
		return false;
	}

	struct wlr_addon *addon = wlr_addon_find(&output->addons, output,
		&fx_buffers_addon_impl);
	if (addon == NULL) {
		return false;
	}

	struct wlr_gles2_fx_buffers *buffers = wl_container_of(addon, buffers, addon);
	return buffers->optimized_blur_valid;
}

void wlr_gles2_fx_set_failures_for_test(struct wlr_renderer *renderer,
		const struct wlr_fx_failures *failures) {
	struct wlr_gles2_renderer *gles2_renderer = gles2_get_renderer(renderer);
	gles2_renderer->fx_fail_effect_buffers = failures->effect_buffers;
	gles2_renderer->fx_fail_target_copies = failures->target_copies;
	// GLES2 reads the composition from the framebuffer it draws into, so there
	// is no capture that could fail: failures->effect_capture is ignored
}
