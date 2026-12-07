#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <drm_fourcc.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>

#include "render_fixture.h"

bool render_fixture_init(struct render_fixture *fx, int width, int height) {
	return render_fixture_init_scaled(fx, width, height, 1.0f);
}

bool render_fixture_init_scaled(struct render_fixture *fx, int width, int height,
		float scale) {
	memset(fx, 0, sizeof(*fx));
	fx->width = width;
	fx->height = height;
	fx->scale = scale;

	// The renderer is chosen here, not inherited: a WLR_RENDERER left in the
	// developer's shell would otherwise decide what `meson test` checks, without
	// saying so. WLR_TEST_RENDERER picks the other one (vulkan), and the default
	// is the renderer the effects were written for.
	const char *test_renderer = getenv("WLR_TEST_RENDERER");
	if (test_renderer == NULL) {
		test_renderer = "gles2";
	}
	setenv("WLR_RENDERER", test_renderer, 1);

	// Quiet by default, so that `meson test` only shows what failed; WLR_LOG
	// turns the compositor's own log on while debugging a case.
	if (getenv("WLR_LOG") != NULL) {
		wlr_log_init(wlr_log_get_verbosity(), NULL);
	} else {
		wlr_log_init(WLR_ERROR, NULL);
	}

	fx->event_loop = wl_event_loop_create();
	if (fx->event_loop == NULL) {
		return false;
	}

	fx->backend = wlr_headless_backend_create(fx->event_loop);
	if (fx->backend == NULL) {
		return false;
	}

	fx->renderer = wlr_renderer_autocreate(fx->backend);
	if (fx->renderer == NULL) {
		return false;
	}

	fx->allocator = wlr_allocator_autocreate(fx->backend, fx->renderer);
	if (fx->allocator == NULL) {
		return false;
	}

	fx->output = wlr_headless_add_output(fx->backend, width, height);
	if (fx->output == NULL) {
		return false;
	}
	if (!wlr_output_init_render(fx->output, fx->allocator, fx->renderer)) {
		return false;
	}

	fx->scene = wlr_scene_create();
	if (fx->scene == NULL) {
		return false;
	}

	fx->scene_output = wlr_scene_output_create(fx->scene, fx->output);
	// The first frame is the whole output: the nodes a test adds after this are
	// damaged as they arrive, but what is already there (and the part of the
	// output nothing covers) has to be drawn once
	wlr_damage_ring_add_whole(&fx->scene_output->damage_ring);
	if (fx->scene_output == NULL) {
		return false;
	}
	wlr_scene_output_set_position(fx->scene_output, 0, 0);

	if (!wlr_backend_start(fx->backend)) {
		return false;
	}

	// A disabled output has nothing to render into: enable it with the mode the
	// fixture was asked for, which is also what creates its swapchain.
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	wlr_output_state_set_custom_mode(&state, width, height, 0);
	if (scale != 1.0f) {
		wlr_output_state_set_scale(&state, scale);
	}
	bool ok = wlr_output_commit_state(fx->output, &state);
	wlr_output_state_finish(&state);
	return ok;
}

void render_fixture_fini(struct render_fixture *fx) {
	wlr_scene_output_destroy(fx->scene_output);
	wlr_scene_node_destroy(&fx->scene->tree.node);
	wlr_output_destroy(fx->output);
	wlr_allocator_destroy(fx->allocator);
	wlr_renderer_destroy(fx->renderer);
	wlr_backend_destroy(fx->backend);
	wl_event_loop_destroy(fx->event_loop);
	memset(fx, 0, sizeof(*fx));
}

bool render_fixture_frame_damage(struct render_fixture *fx,
		pixman_region32_t *damage) {
	struct wlr_output_state state;
	wlr_output_state_init(&state);

	bool ok = wlr_scene_output_build_state(fx->scene_output, &state, NULL);
	if (!ok) {
		wlr_output_state_finish(&state);
		return false;
	}

	pixman_region32_clear(damage);
	if (state.committed & WLR_OUTPUT_STATE_DAMAGE) {
		pixman_region32_copy(damage, &state.damage);
	}

	// The commit is what tells the scene the damage was seen; without it the
	// next frame would report the same region again. The headless output takes
	// WLR_OUTPUT_STATE_DAMAGE as a backend-optional field: it does not need it
	// to render, and the scene still records that it was acknowledged.
	ok = wlr_output_commit_state(fx->output, &state);
	wlr_output_state_finish(&state);
	return ok;
}

uint32_t *render_fixture_frame(struct render_fixture *fx) {
	if (!wlr_scene_output_commit(fx->scene_output, NULL)) {
		return NULL;
	}
	return render_fixture_read(fx);
}

uint32_t *render_fixture_read_sized(struct render_fixture *fx, int *width,
		int *height) {
	// What the output committed last, not what the swapchain will show next: the
	// headless output hands the buffer back synchronously.
	struct wlr_buffer *buffer = wlr_output_get_current_buffer(fx->output);
	if (buffer == NULL) {
		return NULL;
	}
	// The buffer's own size, not the fixture's: at a fractional scale the
	// output renders larger than the logical box it was asked for.
	*width = buffer->width;
	*height = buffer->height;
	return render_fixture_read_buffer(fx, buffer, *width, *height);
}

uint32_t *render_fixture_read(struct render_fixture *fx) {
	int width, height;
	return render_fixture_read_sized(fx, &width, &height);
}

uint32_t *render_fixture_read_buffer(struct render_fixture *fx,
		struct wlr_buffer *buffer, int width, int height) {
	// The buffer is a dmabuf, not a mapping: it is read back through a texture,
	// which is the same path the compositor's capture uses.
	struct wlr_texture *texture = wlr_texture_from_buffer(fx->renderer, buffer);
	if (texture == NULL) {
		wlr_log(WLR_ERROR, "cannot create a texture from the output buffer");
		return NULL;
	}

	uint32_t format = wlr_texture_preferred_read_format(texture);
	size_t bpp = (format == DRM_FORMAT_BGR888 || format == DRM_FORMAT_RGB888)
		? 3 : 4;
	size_t stride = (size_t)width * bpp;
	unsigned char *data = calloc(1, stride * height);
	if (data == NULL) {
		wlr_texture_destroy(texture);
		return NULL;
	}

	struct wlr_box box = {0, 0, width, height};
	bool ok = wlr_texture_read_pixels(texture,
		&(struct wlr_texture_read_pixels_options) {
			.data = data,
			.format = format,
			.stride = stride,
			.src_box = box,
		});
	wlr_texture_destroy(texture);
	if (!ok) {
		free(data);
		wlr_log(WLR_ERROR, "cannot read the output buffer back");
		return NULL;
	}

	// One representation for the caller, whatever the read format was: the words
	// are 0x00RRGGBB.
	uint32_t *frame = malloc((size_t)width * height * sizeof(uint32_t));
	if (frame == NULL) {
		free(data);
		return NULL;
	}
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			const unsigned char *px = data + y * stride + (size_t)x * bpp;
			uint32_t r, g, b;
			uint32_t word = 0;
			if (bpp == 4) {
				memcpy(&word, px, sizeof(word));
			}
			switch (format) {
			case DRM_FORMAT_ARGB8888:
			case DRM_FORMAT_XRGB8888:
				r = (word >> 16) & 0xFF;
				g = (word >> 8) & 0xFF;
				b = word & 0xFF;
				break;
			case DRM_FORMAT_ABGR8888:
			case DRM_FORMAT_XBGR8888:
				r = word & 0xFF;
				g = (word >> 8) & 0xFF;
				b = (word >> 16) & 0xFF;
				break;
			case DRM_FORMAT_BGR888:
				r = px[2];
				g = px[1];
				b = px[0];
				break;
			case DRM_FORMAT_RGB888:
				r = px[0];
				g = px[1];
				b = px[2];
				break;
			default:
				free(data);
				free(frame);
				wlr_log(WLR_ERROR, "unexpected read format 0x%"PRIx32, format);
				return NULL;
			}
			frame[y * width + x] = (r << 16) | (g << 8) | b;
		}
	}

	free(data);
	return frame;
}
