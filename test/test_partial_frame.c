/*
 * A frame drawn with the damage the compositor asked for, compared with a full
 * render of the same state.
 *
 * The other tests in here render complete frames: `render_fixture_frame` commits
 * without looking at the damage, so a change that was not damaged is invisible
 * to them, and so is a pixel a partial render leaves behind. This one commits
 * the way a compositor does — the scene's own damage — so the swapchain buffers
 * keep what earlier frames left in them and the frame that is read back is a
 * *partial* render. A frame that only re-drew what changed has to end up equal
 * to the frame a full render would produce; where it does not, the difference is
 * the artifact, and its box says which node left it.
 *
 * The workload is the one a pointer makes on a real session: a small node moves
 * in steps over a blurred backdrop. Both blurs are here, because they read a
 * different source: the optimized blur cache (a picture of the backdrop the
 * compositor keeps per output) and a blur node (the window's blur, which re-runs
 * the chain from the pass' buffer).
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include <drm_fourcc.h>
#include <wlr/render/allocator.h>
#include <wlr/render/fx_effect.h>
#include <wlr/render/pass.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_scene.h>

#include "render_fixture.h"

#define W 640
#define H 480
#define CELL 16
#define CURSOR_W 12
#define CURSOR_H 20

struct diff {
	int count, worst;
	int min_x, max_x, min_y, max_y;
};

static struct diff compare(const uint32_t *a, const uint32_t *b) {
	struct diff d = { .count = 0, .worst = 0,
		.min_x = 1 << 30, .min_y = 1 << 30, .max_x = -1, .max_y = -1 };
	for (int y = 0; y < H; y++) {
		for (int x = 0; x < W; x++) {
			uint32_t pa = a[y * W + x], pb = b[y * W + x];
			int delta = 0;
			for (int shift = 0; shift < 24; shift += 8) {
				int da = abs((int)((pa >> shift) & 0xff) -
					(int)((pb >> shift) & 0xff));
				if (da > delta) {
					delta = da;
				}
			}
			if (delta != 0) {
				d.count++;
				if (delta > d.worst) {
					d.worst = delta;
				}
				if (x < d.min_x) d.min_x = x;
				if (x > d.max_x) d.max_x = x;
				if (y < d.min_y) d.min_y = y;
				if (y > d.max_y) d.max_y = y;
			}
		}
	}
	return d;
}

static void report(const char *name, struct diff d) {
	printf("%s: %d pixels differ, worst %d", name, d.count, d.worst);
	if (d.count > 0) {
		printf(", x %d..%d, y %d..%d", d.min_x, d.max_x, d.min_y, d.max_y);
	}
	printf("\n");
}

/* A backdrop with detail at the pixel scale, so a blur of a blur does not look
 * like a blur: fine cells of unrelated colours */
static struct wlr_buffer *create_pattern(struct render_fixture *fx) {
	const struct wlr_drm_format_set *formats =
		wlr_renderer_get_texture_formats(fx->renderer,
			fx->renderer->render_buffer_caps);
	assert(formats != NULL);
	const struct wlr_drm_format *format =
		wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
	assert(format != NULL);

	struct wlr_buffer *buffer =
		wlr_allocator_create_buffer(fx->allocator, W, H, format);
	assert(buffer != NULL);

	struct wlr_render_pass *pass =
		wlr_renderer_begin_buffer_pass(fx->renderer, buffer, NULL);
	assert(pass != NULL);
	for (int y = 0; y < H; y += CELL) {
		for (int x = 0; x < W; x += CELL) {
			float r = (float)((x * 37 + y * 11) % 255) / 255.0f;
			float g = (float)((x * 13 + y * 67) % 255) / 255.0f;
			float b = (float)((x * 91 + y * 5) % 255) / 255.0f;
			wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
				.box = {x, y, CELL, CELL},
				.color = {r, g, b, 1.0f},
			});
		}
	}
	assert(wlr_render_pass_submit(pass));
	return buffer;
}

/* The moves a pointer makes over the backdrop, in output coordinates: a few
 * steps each, small enough that each frame's damage is a cursor-sized rectangle
 * and not the whole output */
static const struct wlr_box MOVES[] = {
	{300, 300, CURSOR_W, CURSOR_H},
	{320, 300, CURSOR_W, CURSOR_H},
	{340, 304, CURSOR_W, CURSOR_H},
	{360, 310, CURSOR_W, CURSOR_H},
	{380, 318, CURSOR_W, CURSOR_H},
	{400, 326, CURSOR_W, CURSOR_H},
	{420, 336, CURSOR_W, CURSOR_H},
	{440, 346, CURSOR_W, CURSOR_H},
};

static struct diff walk(struct render_fixture *fx, struct wlr_scene_rect *cursor) {
	uint32_t *last = NULL;
	for (size_t i = 0; i < sizeof(MOVES) / sizeof(MOVES[0]); i++) {
		wlr_scene_node_set_position(&cursor->node, MOVES[i].x, MOVES[i].y);
		free(last);
		last = render_fixture_frame(fx);
		assert(last != NULL);
	}

	// The same state, drawn in full: what the screen should hold after the walk
	wlr_scene_output_damage_whole_for_test(fx->scene_output);
	uint32_t *full = render_fixture_frame(fx);
	assert(full != NULL);

	struct diff d = compare(last, full);
	free(last);
	free(full);
	return d;
}

static bool test_blur_cache(void) {
	struct render_fixture fx;
	if (!render_fixture_init(&fx, W, H)) {
		fprintf(stderr, "partial_frame: no renderer available\n");
		return false;
	}
	fx.scene->direct_scanout = false;
	wlr_scene_set_blur_data(fx.scene, 2, 4, 0.0f, 1.0f, 1.0f, 1.0f);

	struct wlr_buffer *pattern = create_pattern(&fx);
	struct wlr_scene_buffer *wallpaper =
		wlr_scene_buffer_create(&fx.scene->tree, pattern);
	assert(wallpaper != NULL);
	// The scene buffer holds its own reference
	wlr_buffer_drop(pattern);

	struct wlr_scene_optimized_blur *cache =
		wlr_scene_optimized_blur_create(&fx.scene->tree, W, H);
	assert(cache != NULL);
	wlr_scene_optimized_blur_mark_dirty(cache);

	struct wlr_scene_rect *cursor = wlr_scene_rect_create(&fx.scene->tree,
		CURSOR_W, CURSOR_H, (float[4]){1.0f, 1.0f, 1.0f, 1.0f});
	assert(cursor != NULL);

	// Warm-up: the cache is filled in the first frame that draws it, and every
	// buffer of the swapchain has to hold this state before the walk says
	// anything about what a partial frame leaves
	for (int i = 0; i < 4; i++) {
		uint32_t *frame = render_fixture_frame(&fx);
		assert(frame != NULL);
		free(frame);
	}

	struct diff d = walk(&fx, cursor);
	report("the blur cache, after a walk of small damages", d);

	render_fixture_fini(&fx);
	return d.count == 0;
}

static bool test_blur_node(void) {
	struct render_fixture fx;
	if (!render_fixture_init(&fx, W, H)) {
		fprintf(stderr, "partial_frame: no renderer available\n");
		return false;
	}
	fx.scene->direct_scanout = false;
	wlr_scene_set_blur_data(fx.scene, 2, 4, 0.0f, 1.0f, 1.0f, 1.0f);

	struct wlr_buffer *pattern = create_pattern(&fx);
	struct wlr_scene_buffer *wallpaper =
		wlr_scene_buffer_create(&fx.scene->tree, pattern);
	assert(wallpaper != NULL);
	wlr_buffer_drop(pattern);

	// A window's blur, over the middle of the backdrop
	struct wlr_scene_blur *blur =
		wlr_scene_blur_create(&fx.scene->tree, 240, 200);
	assert(blur != NULL);
	wlr_scene_node_set_position(&blur->node, 200, 220);

	struct wlr_scene_rect *cursor = wlr_scene_rect_create(&fx.scene->tree,
		CURSOR_W, CURSOR_H, (float[4]){1.0f, 1.0f, 1.0f, 1.0f});
	assert(cursor != NULL);

	for (int i = 0; i < 4; i++) {
		uint32_t *frame = render_fixture_frame(&fx);
		assert(frame != NULL);
		free(frame);
	}

	struct diff d = walk(&fx, cursor);
	report("the window's blur, after a walk of small damages", d);

	render_fixture_fini(&fx);
	return d.count == 0;
}

int main(void) {
	bool ok = true;
	if (!test_blur_cache()) {
		ok = false;
	}
	if (!test_blur_node()) {
		ok = false;
	}
	return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
