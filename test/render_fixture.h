/*
 * A headless output, a renderer and a scene, for tests that assert on pixels.
 *
 * The point is to be able to test what a pass draws without a compositor and
 * without a golden image: the scene is the smallest one that exercises the path
 * under test, the output is headless, and the frame comes back as plain 32-bit
 * words. Deterministic by construction: the renderer is whatever WLR_RENDERER
 * says (gles2 by default, i.e. llvmpipe in CI), the size is the caller's, and
 * nothing is captured from a screen.
 *
 * The pixels are the buffer's own words, DRM_FORMAT_XRGB8888 unless the renderer
 * picked another packed 32-bit format: use render_frame_red()/green()/blue().
 */
#ifndef WLR_TEST_RENDER_FIXTURE_H
#define WLR_TEST_RENDER_FIXTURE_H

#include <stdbool.h>
#include <stdint.h>
#include <pixman.h>

struct wl_event_loop;
struct wlr_backend;
struct wlr_renderer;
struct wlr_allocator;
struct wlr_output;
struct wlr_scene;
struct wlr_scene_output;
struct wlr_buffer;

struct render_fixture {
	struct wl_event_loop *event_loop;
	struct wlr_backend *backend;
	struct wlr_renderer *renderer;
	struct wlr_allocator *allocator;
	struct wlr_output *output;
	struct wlr_scene *scene;
	struct wlr_scene_output *scene_output;
	int width, height;
};

/* Creates a headless output of width x height with an empty scene. */
bool render_fixture_init(struct render_fixture *fx, int width, int height);

void render_fixture_fini(struct render_fixture *fx);

/* Renders the scene once and returns a copy of the frame, row by row, or NULL if
 * the commit or the readback failed. The caller frees the result. */
uint32_t *render_fixture_frame(struct render_fixture *fx);

/* The frame the output committed last, in the same words as
 * render_fixture_frame(), without committing anything: for a caller that drives
 * the commit itself (render_fixture_frame_damage()) and reads the result after.
 * The caller frees the result. */
uint32_t *render_fixture_read(struct render_fixture *fx);

/* Any buffer, not just the output's, in the same words: it is read back through
 * a texture of the renderer's, which is the path a compositor's capture takes,
 * and `width` x `height` say how much of it to read. The caller owns `buffer`
 * and frees the result. */
uint32_t *render_fixture_read_buffer(struct render_fixture *fx,
	struct wlr_buffer *buffer, int width, int height);

/* Renders one frame the way a compositor does — build the output state from the
 * scene, then commit it — and reports the damage the scene asked for, in output
 * coordinates. The commit consumes that damage, so the region is exactly what
 * the change since the previous call invalidated: this is what the damage cases
 * assert on, and it is why they cannot be written on top of
 * render_fixture_frame() (which commits without looking at the damage).
 * Returns false if the build or the commit failed. */
bool render_fixture_frame_damage(struct render_fixture *fx, pixman_region32_t *damage);

static inline uint32_t render_frame_pixel(const uint32_t *frame, int width,
		int x, int y) {
	return frame[y * width + x];
}

static inline uint8_t render_frame_red(uint32_t px) {
	return (px >> 16) & 0xFF;
}

static inline uint8_t render_frame_green(uint32_t px) {
	return (px >> 8) & 0xFF;
}

static inline uint8_t render_frame_blue(uint32_t px) {
	return px & 0xFF;
}

#endif
