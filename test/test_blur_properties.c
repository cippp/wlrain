/*
 * Properties of the blur, instead of a golden image.
 *
 * Two statements that hold for any correct dual-Kawase chain and do not depend on
 * a Mesa version, on `blur_passes`/`radius`, or on the WM's config:
 *
 * - a uniform field is invariant: averaging equal values is a no-op, so blurring
 *   one colour has to give that colour back. Only 8-bit rounding and the
 *   encode/decode of the chain may move a channel by a unit;
 * - a detailed field keeps its mean and loses its high-frequency energy: the
 *   average of the backdrop is what a translucent window over it shows, so a
 *   chain that shifts the mean washes the desktop out, and one that keeps the
 *   energy has not blurred anything at all.
 *
 * The measured numbers are printed, so a failure says how far off it is rather
 * than "the golden image changed". The second case also guards the first: a blur
 * that silently draws nothing leaves a uniform field unchanged.
 */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wlr/types/wlr_scene.h>

#include "render_fixture.h"

#define SIZE 128
/* The extent of the chain is 2^(passes + 1) * radius, i.e. 24 pixels here. The
 * interior stays one extent away from every edge, where the samples come from
 * the field itself and not from the clamp at the output border. */
#define MARGIN 24
#define PASSES 2
#define RADIUS 3

static const float GRAY[4] = {0.5f, 0.5f, 0.5f, 1.0f};
static const float BLACK[4] = {0.0f, 0.0f, 0.0f, 1.0f};
static const float WHITE[4] = {1.0f, 1.0f, 1.0f, 1.0f};

static int luma(uint32_t px) {
	return (render_frame_red(px) * 77 + render_frame_green(px) * 150 +
		render_frame_blue(px) * 29) >> 8;
}

struct field_stats {
	double mean;
	double high_frequency;
	int min, max;
};

/* Mean luma, and the energy of the differences between neighbours (the part of
 * the image a blur is supposed to remove), over the interior. */
static struct field_stats measure(const uint32_t *frame) {
	long sum = 0, energy = 0;
	int count = 0, min = 255, max = 0;
	for (int y = MARGIN; y < SIZE - MARGIN; y++) {
		for (int x = MARGIN; x < SIZE - MARGIN; x++) {
			int here = luma(render_frame_pixel(frame, SIZE, x, y));
			int right = luma(render_frame_pixel(frame, SIZE, x + 1, y));
			int down = luma(render_frame_pixel(frame, SIZE, x, y + 1));
			sum += here;
			energy += (here - right) * (here - right) +
				(here - down) * (here - down);
			if (here < min) {
				min = here;
			}
			if (here > max) {
				max = here;
			}
			count++;
		}
	}
	return (struct field_stats){
		.mean = (double)sum / count,
		.high_frequency = (double)energy / count,
		.min = min,
		.max = max,
	};
}

static void neutral_blur_data(struct wlr_scene *scene) {
	// The defaults adjust brightness, contrast and saturation and add noise,
	// which are separate decisions from the averaging this test is about.
	wlr_scene_set_blur_data(scene, PASSES, RADIUS, 0.0f, 1.0f, 1.0f, 1.0f);
}

/* A uniform backdrop must come back unchanged: there is nothing to average. */
static bool test_uniform_field_is_invariant(void) {
	struct render_fixture fx;
	assert(render_fixture_init(&fx, SIZE, SIZE));
	neutral_blur_data(fx.scene);

	wlr_scene_rect_create(&fx.scene->tree, SIZE, SIZE, GRAY);
	struct wlr_scene_blur *blur = wlr_scene_blur_create(&fx.scene->tree, SIZE, SIZE);
	assert(blur != NULL);

	// The field without the blur is the reference, not a constant: what the rect
	// path writes is a property of the renderer, the blur must only preserve it.
	wlr_scene_node_set_enabled(&blur->node, false);
	uint32_t *reference = render_fixture_frame(&fx);
	assert(reference);

	wlr_scene_node_set_enabled(&blur->node, true);
	uint32_t *blurred = render_fixture_frame(&fx);
	assert(blurred);

	int worst = 0;
	for (int y = MARGIN; y < SIZE - MARGIN; y++) {
		for (int x = MARGIN; x < SIZE - MARGIN; x++) {
			uint32_t want = render_frame_pixel(reference, SIZE, x, y);
			uint32_t got = render_frame_pixel(blurred, SIZE, x, y);
			int dr = (int)render_frame_red(want) - (int)render_frame_red(got);
			int dg = (int)render_frame_green(want) - (int)render_frame_green(got);
			int db = (int)render_frame_blue(want) - (int)render_frame_blue(got);
			int d = abs(dr) > abs(dg) ? abs(dr) : abs(dg);
			if (abs(db) > d) {
				d = abs(db);
			}
			if (d > worst) {
				worst = d;
			}
		}
	}

	printf("blur: uniform field drifts by %d\n", worst);
	free(reference);
	free(blurred);
	render_fixture_fini(&fx);

	// One unit is the chain's own encode/decode and 8-bit rounding.
	return worst <= 1;
}

/* A checkerboard keeps its average and loses its detail. */
static bool test_detailed_field_keeps_its_mean(void) {
	struct render_fixture fx;
	assert(render_fixture_init(&fx, SIZE, SIZE));
	neutral_blur_data(fx.scene);

	const int CELL = 16;
	for (int cy = 0; cy < SIZE; cy += CELL) {
		for (int cx = 0; cx < SIZE; cx += CELL) {
			bool white = ((cx / CELL) + (cy / CELL)) % 2 == 0;
			struct wlr_scene_rect *cell = wlr_scene_rect_create(&fx.scene->tree,
				CELL, CELL, white ? WHITE : BLACK);
			wlr_scene_node_set_position(&cell->node, cx, cy);
		}
	}

	struct wlr_scene_blur *blur = wlr_scene_blur_create(&fx.scene->tree, SIZE, SIZE);
	assert(blur != NULL);

	wlr_scene_node_set_enabled(&blur->node, false);
	uint32_t *sharp_frame = render_fixture_frame(&fx);
	assert(sharp_frame);
	struct field_stats sharp = measure(sharp_frame);
	free(sharp_frame);

	wlr_scene_node_set_enabled(&blur->node, true);
	uint32_t *blurred_frame = render_fixture_frame(&fx);
	assert(blurred_frame);
	struct field_stats blurred = measure(blurred_frame);
	free(blurred_frame);

	render_fixture_fini(&fx);

	printf("blur: checkerboard mean %.1f -> %.1f, high frequency %.1f -> %.1f, "
		"interior luma %d..%d -> %d..%d\n", sharp.mean, blurred.mean,
		sharp.high_frequency, blurred.high_frequency,
		sharp.min, sharp.max, blurred.min, blurred.max);

	// A checkerboard that did not render would make both assertions vacuous.
	if (sharp.high_frequency < 100.0 || sharp.mean < 100.0 || sharp.mean > 160.0) {
		fprintf(stderr, "blur: the checkerboard did not render (mean %.1f, "
			"high frequency %.1f)\n", sharp.mean, sharp.high_frequency);
		return false;
	}

	double mean_drift = fabs(blurred.mean - sharp.mean) / sharp.mean;
	if (mean_drift > 0.02) {
		fprintf(stderr, "blur: the mean moved by %.1f%%, the backdrop's average "
			"is what a translucent window shows\n", mean_drift * 100.0);
		return false;
	}
	if (blurred.high_frequency > sharp.high_frequency * 0.25) {
		fprintf(stderr, "blur: only %.0f%% of the high-frequency energy is gone, "
			"the detail is still there\n",
			(1.0 - blurred.high_frequency / sharp.high_frequency) * 100.0);
		return false;
	}
	return true;
}

/* The tint lays a colour over the blurred backdrop: amount 0 is the frame
 * without it, byte for byte; amount 0.5 pulls a white field halfway to the
 * tint and leaves a black field the same mix, so the two backdrops stay
 * different under the same tint. */
static bool test_tint(void) {
	static const float WHITE[4] = {1.0f, 1.0f, 1.0f, 1.0f};
	static const float BLACK[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	struct render_fixture fx;
	assert(render_fixture_init(&fx, SIZE, SIZE));
	neutral_blur_data(fx.scene);

	struct wlr_scene_rect *rect = wlr_scene_rect_create(&fx.scene->tree,
		SIZE, SIZE, WHITE);
	struct wlr_scene_blur *blur = wlr_scene_blur_create(&fx.scene->tree,
		SIZE, SIZE);
	assert(rect != NULL && blur != NULL);

	uint32_t *plain = render_fixture_frame(&fx);
	assert(plain);

	// A colour with amount 0 is off: the frame is the untinted one
	wlr_scene_set_blur_tint(fx.scene, 1.0f, 0.0f, 0.0f, 0.0f);
	uint32_t *zero = render_fixture_frame(&fx);
	assert(zero);
	bool ok = memcmp(plain, zero, SIZE * SIZE * sizeof(uint32_t)) == 0;
	if (!ok) {
		fprintf(stderr, "a tint of amount 0 changed the frame\n");
	}

	// Halfway to red over white: (255, 128, 128); over black: (128, 0, 0)
	wlr_scene_set_blur_tint(fx.scene, 1.0f, 0.0f, 0.0f, 0.5f);
	uint32_t *white_tinted = render_fixture_frame(&fx);
	assert(white_tinted);
	uint32_t wp = render_frame_pixel(white_tinted, SIZE, SIZE / 2, SIZE / 2);

	wlr_scene_rect_set_color(rect, BLACK);
	uint32_t *black_tinted = render_fixture_frame(&fx);
	assert(black_tinted);
	uint32_t bp = render_frame_pixel(black_tinted, SIZE, SIZE / 2, SIZE / 2);

	int wr = render_frame_red(wp), wg = render_frame_green(wp),
		wb = render_frame_blue(wp);
	int br = render_frame_red(bp), bg = render_frame_green(bp),
		bb = render_frame_blue(bp);
	printf("blur: tint red 0.5 gives (%d,%d,%d) over white and (%d,%d,%d) "
		"over black\n", wr, wg, wb, br, bg, bb);

	if (abs(wr - 255) > 3 || abs(wg - 128) > 3 || abs(wb - 128) > 3) {
		fprintf(stderr, "the tint over white is not halfway to red\n");
		ok = false;
	}
	if (abs(br - 128) > 3 || bg > 3 || bb > 3) {
		fprintf(stderr, "the tint over black is not halfway to red\n");
		ok = false;
	}
	if (wr - br < 20) {
		fprintf(stderr, "the two backdrops ended up the same colour\n");
		ok = false;
	}

	free(plain);
	free(zero);
	free(white_tinted);
	free(black_tinted);
	render_fixture_fini(&fx);
	return ok;
}

/* A config is not trusted: the passes are draws and the chain's size is
 * 2^(passes + 1) * radius, so a value past the maximum is reduced to it
 * instead of being looped over or multiplied past what a box holds. */
static bool test_config_is_clamped(void) {
	struct render_fixture fx;
	assert(render_fixture_init(&fx, SIZE, SIZE));

	wlr_scene_set_blur_data(fx.scene, 1000, 1000000, 0.0f, 1.0f, 1.0f, 1.0f);
	bool ok = fx.scene->blur_data.num_passes == BLUR_MAX_NUM_PASSES &&
		fx.scene->blur_data.radius == BLUR_MAX_RADIUS;
	if (!ok) {
		fprintf(stderr, "config not clamped: %d passes, radius %f\n",
			fx.scene->blur_data.num_passes, fx.scene->blur_data.radius);
	}

	// A negative one disables the blur, like any other 0
	wlr_scene_set_blur_num_passes(fx.scene, -1);
	wlr_scene_set_blur_radius(fx.scene, -5);
	ok = ok && fx.scene->blur_data.num_passes == 0 &&
		fx.scene->blur_data.radius == 0.0f;
	if (!ok) {
		fprintf(stderr, "negative config is not 0: %d passes, radius %f\n",
			fx.scene->blur_data.num_passes, fx.scene->blur_data.radius);
	}

	render_fixture_fini(&fx);
	return ok;
}

/* The scene keeps its blur caches in a list, so a parameter change reaches
 * every one of them without a walk over the tree. A render is what clears a
 * cache; nothing here renders, so the flag is set by hand. */
static bool test_cache_invalidation(void) {
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene != NULL);

	struct wlr_scene_optimized_blur *a =
		wlr_scene_optimized_blur_create(&scene->tree, 64, 64);
	struct wlr_scene_optimized_blur *b =
		wlr_scene_optimized_blur_create(&scene->tree, 64, 64);
	assert(a != NULL && b != NULL);

	a->dirty = false;
	b->dirty = false;
	wlr_scene_set_blur_data(scene, PASSES, RADIUS + 1, 0.0f, 1.0f, 1.0f, 1.0f);
	bool ok = a->dirty && b->dirty;
	if (!ok) {
		fprintf(stderr, "the new parameters did not reach every cache: %d %d\n",
			a->dirty, b->dirty);
	}

	// A cache that is gone is not reached again
	a->dirty = false;
	b->dirty = false;
	wlr_scene_node_destroy(&a->node);
	wlr_scene_set_blur_data(scene, PASSES, RADIUS, 0.0f, 1.0f, 1.0f, 1.0f);
	ok = ok && b->dirty;

	// ...and it left the scene's list, so the next change does not walk into it
	int caches = 0;
	struct wlr_scene_optimized_blur *cache;
	wl_list_for_each(cache, &scene->optimized_blur_nodes, link) {
		caches++;
	}
	if (caches != 1) {
		fprintf(stderr, "the scene keeps %d caches, not 1: the destroyed one "
			"is still in the list\n", caches);
		ok = false;
	}
	if (!ok) {
		fprintf(stderr, "the remaining cache was not invalidated after a "
			"destroy: %d\n", b->dirty);
	}

	wlr_scene_node_destroy(&scene->tree.node);
	return ok;
}

/* The pixels a blur node draws change with the scene's parameters, so a change
 * has to damage that node's box - and only the blur nodes, not the tree they
 * are in, which did not move. `visible` is what a node is damaged over, so it
 * is cleared by hand here and an empty one afterwards means "not damaged". */
static bool test_blur_nodes_are_invalidated(void) {
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene != NULL);

	struct wlr_scene_blur *blur =
		wlr_scene_blur_create(&scene->tree, 64, 64);
	struct wlr_scene_rect *rect =
		wlr_scene_rect_create(&scene->tree, 64, 64, GRAY);
	assert(blur != NULL && rect != NULL);
	wlr_scene_node_set_position(&rect->node, 4096, 4096);

	pixman_region32_clear(&blur->node.visible);
	pixman_region32_clear(&rect->node.visible);
	wlr_scene_set_blur_data(scene, PASSES, RADIUS + 1, 0.0f, 1.0f, 1.0f, 1.0f);

	bool ok = !pixman_region32_empty(&blur->node.visible);
	if (!ok) {
		fprintf(stderr, "a parameter change did not damage the blur node\n");
	}

	// A node outside the blur's box is not walked over, let alone damaged
	ok = ok && pixman_region32_empty(&rect->node.visible);
	if (!ok) {
		fprintf(stderr, "the parameter change damaged the whole tree, "
			"not just the blur nodes\n");
	}

	wlr_scene_node_destroy(&scene->tree.node);
	return ok;
}

/* The blur node's alpha fades the blurred backdrop back toward the sharp one:
 * at 0.5 every pixel is the midpoint of the two pictures. Vulkan drew the
 * blurred copy at full alpha whatever the node asked for, so a fading blur
 * stayed fully blurred (wet-wm's drag_fade on Vulkan). */
static bool test_alpha_mixes_with_the_backdrop(void) {
	struct render_fixture fx;
	assert(render_fixture_init(&fx, SIZE, SIZE));
	neutral_blur_data(fx.scene);

	const int CELL = 16;
	for (int cy = 0; cy < SIZE; cy += CELL) {
		for (int cx = 0; cx < SIZE; cx += CELL) {
			bool white = ((cx / CELL) + (cy / CELL)) % 2 == 0;
			struct wlr_scene_rect *cell = wlr_scene_rect_create(&fx.scene->tree,
				CELL, CELL, white ? WHITE : BLACK);
			wlr_scene_node_set_position(&cell->node, cx, cy);
		}
	}

	struct wlr_scene_blur *blur = wlr_scene_blur_create(&fx.scene->tree, SIZE, SIZE);
	assert(blur != NULL);

	wlr_scene_node_set_enabled(&blur->node, false);
	uint32_t *sharp = render_fixture_frame(&fx);
	assert(sharp);
	wlr_scene_node_set_enabled(&blur->node, true);
	uint32_t *full = render_fixture_frame(&fx);
	assert(full);

	wlr_scene_blur_set_alpha(blur, 0.5f);
	uint32_t *half = render_fixture_frame(&fx);
	assert(half);

	int worst = 0;
	for (int y = MARGIN; y < SIZE - MARGIN; y++) {
		for (int x = MARGIN; x < SIZE - MARGIN; x++) {
			uint32_t a = render_frame_pixel(sharp, SIZE, x, y);
			uint32_t b = render_frame_pixel(full, SIZE, x, y);
			uint32_t c = render_frame_pixel(half, SIZE, x, y);
			int mid_r = ((int)render_frame_red(a) + (int)render_frame_red(b)) / 2;
			int mid_g = ((int)render_frame_green(a) + (int)render_frame_green(b)) / 2;
			int mid_b = ((int)render_frame_blue(a) + (int)render_frame_blue(b)) / 2;
			int d = abs((int)render_frame_red(c) - mid_r);
			int dg = abs((int)render_frame_green(c) - mid_g);
			int db = abs((int)render_frame_blue(c) - mid_b);
			if (dg > d) {
				d = dg;
			}
			if (db > d) {
				d = db;
			}
			if (d > worst) {
				worst = d;
			}
		}
	}

	printf("blur: at half alpha the pixels drift from the midpoint by %d\n", worst);
	free(sharp);
	free(full);
	free(half);
	render_fixture_fini(&fx);

	// Rounding differs by a unit between the renderers; a full-alpha draw or
	// no blend is off by tens.
	return worst <= 3;
}

/* A node can carry its own blur parameters: two nodes in one frame with
 * different radii give different pictures, and a node whose values are the
 * scene's own is byte for byte the frame without the override. */
static bool test_per_node_parameters(void) {
	struct render_fixture fx;
	assert(render_fixture_init(&fx, SIZE, SIZE));
	neutral_blur_data(fx.scene);

	const int CELL = 16;
	for (int cy = 0; cy < SIZE; cy += CELL) {
		for (int cx = 0; cx < SIZE; cx += CELL) {
			bool white = ((cx / CELL) + (cy / CELL)) % 2 == 0;
			struct wlr_scene_rect *cell = wlr_scene_rect_create(&fx.scene->tree,
				CELL, CELL, white ? WHITE : BLACK);
			wlr_scene_node_set_position(&cell->node, cx, cy);
		}
	}

	bool ok = true;
	struct wlr_scene_blur *blur = wlr_scene_blur_create(&fx.scene->tree,
		SIZE, SIZE);
	assert(blur != NULL);
	uint32_t *scene_frame = render_fixture_frame(&fx);
	assert(scene_frame);

	// The same values as the scene: the frame does not change at all
	wlr_scene_blur_set_blur_data(blur, PASSES, RADIUS, 0.0f, 1.0f, 1.0f, 1.0f);
	uint32_t *same_frame = render_fixture_frame(&fx);
	assert(same_frame);
	if (memcmp(scene_frame, same_frame, SIZE * SIZE * sizeof(uint32_t)) != 0) {
		fprintf(stderr, "a node with the scene's blur values changed the frame\n");
		ok = false;
	}

	// A different radius on the node alone: the picture changes
	wlr_scene_blur_set_blur_data(blur, PASSES, 1, 0.0f, 1.0f, 1.0f, 1.0f);
	uint32_t *different_frame = render_fixture_frame(&fx);
	assert(different_frame);
	int changed = 0;
	for (int y = MARGIN; y < SIZE - MARGIN; y++) {
		for (int x = MARGIN; x < SIZE - MARGIN; x++) {
			if (render_frame_pixel(scene_frame, SIZE, x, y) !=
					render_frame_pixel(different_frame, SIZE, x, y)) {
				changed++;
			}
		}
	}
	printf("blur: a per-node radius changed %d interior pixels\n", changed);
	if (changed < 100) {
		fprintf(stderr, "the per-node radius did not change the picture\n");
		ok = false;
	}

	// Two nodes in the same frame, side by side, with different radii
	wlr_scene_node_destroy(&blur->node);
	struct wlr_scene_blur *left = wlr_scene_blur_create(&fx.scene->tree,
		SIZE / 2, SIZE);
	struct wlr_scene_blur *right = wlr_scene_blur_create(&fx.scene->tree,
		SIZE / 2, SIZE);
	assert(left != NULL && right != NULL);
	wlr_scene_node_set_position(&right->node, SIZE / 2, 0);
	wlr_scene_blur_set_blur_data(right, PASSES, 1, 0.0f, 1.0f, 1.0f, 1.0f);

	uint32_t *both = render_fixture_frame(&fx);
	assert(both);
	// Compare matching checkerboard positions away from both boxes' edges
	long diff = 0;
	int count = 0;
	for (int y = 32; y < SIZE - 32; y++) {
		for (int x = 28; x < 36; x++) {
			int l = luma(render_frame_pixel(both, SIZE, x, y));
			int r = luma(render_frame_pixel(both, SIZE, x + SIZE / 2, y));
			diff += abs(l - r);
			count++;
		}
	}
	double mean_diff = (double)diff / count;
	printf("blur: side-by-side nodes with radius %d and 1 differ by %.1f luma\n",
		RADIUS, mean_diff);
	if (mean_diff < 5.0) {
		fprintf(stderr, "two blur nodes with different radii drew the same "
			"picture (%.2f luma)\n", mean_diff);
		ok = false;
	}

	// Per-node values are clamped like the scene's, and reset inherits again
	wlr_scene_blur_set_blur_data(right, 1000, 1000000, 0.0f, 1.0f, 1.0f, 1.0f);
	if (right->blur_data.num_passes != BLUR_MAX_NUM_PASSES ||
			right->blur_data.radius != BLUR_MAX_RADIUS) {
		fprintf(stderr, "per-node values not clamped: %d passes, radius %f\n",
			right->blur_data.num_passes, right->blur_data.radius);
		ok = false;
	}
	wlr_scene_blur_reset_blur_data(right);
	if (right->has_blur_data) {
		fprintf(stderr, "reset did not drop the per-node parameters\n");
		ok = false;
	}

	free(scene_frame);
	free(same_frame);
	free(different_frame);
	free(both);
	render_fixture_fini(&fx);
	return ok;
}

/* Adaptive shading: the blurred backdrop's luma chooses a brightness factor
 * in the shader (no GPU-to-CPU readback). A bright backdrop is darkened, a
 * dark one is left alone, and adaptive 0 is byte for byte the old frame. */
static bool test_adaptive_shading(void) {
	struct render_fixture fx;
	assert(render_fixture_init(&fx, SIZE, SIZE));
	neutral_blur_data(fx.scene);

	struct wlr_scene_rect *backdrop = wlr_scene_rect_create(&fx.scene->tree,
		SIZE, SIZE, WHITE);
	struct wlr_scene_blur *blur = wlr_scene_blur_create(&fx.scene->tree,
		SIZE, SIZE);
	assert(backdrop != NULL && blur != NULL);

	uint32_t *white_plain = render_fixture_frame(&fx);
	assert(white_plain);
	int plain_luma = luma(render_frame_pixel(white_plain, SIZE,
		SIZE / 2, SIZE / 2));

	wlr_scene_blur_set_adaptive(blur, 1.0f);
	uint32_t *white_adaptive = render_fixture_frame(&fx);
	assert(white_adaptive);
	int adaptive_luma = luma(render_frame_pixel(white_adaptive, SIZE,
		SIZE / 2, SIZE / 2));
	printf("blur: adaptive shading white %d -> %d luma\n",
		plain_luma, adaptive_luma);
	bool ok = adaptive_luma < plain_luma * 0.85 &&
		adaptive_luma > plain_luma * 0.55;
	if (!ok) {
		fprintf(stderr, "the adaptive shading did not darken a bright "
			"backdrop (white luma %d -> %d)\n", plain_luma, adaptive_luma);
	}

	// A stronger range darkens more than the default (0.72 below 1.0)
	wlr_scene_blur_set_adaptive_range(blur, 1.0f, 0.4f);
	uint32_t *white_darker = render_fixture_frame(&fx);
	assert(white_darker);
	int darker_luma = luma(render_frame_pixel(white_darker, SIZE,
		SIZE / 2, SIZE / 2));
	printf("blur: adaptive range max 0.4 gives %d luma\n", darker_luma);
	if (darker_luma >= adaptive_luma - 5) {
		fprintf(stderr, "the adaptive max factor did not change the result\n");
		ok = false;
	}
	wlr_scene_blur_set_adaptive_range(blur, 1.0f, 0.72f);

	// At adaptive 0 the frame is the one without the option, byte for byte
	wlr_scene_blur_set_adaptive(blur, 0.0f);
	uint32_t *white_reset = render_fixture_frame(&fx);
	assert(white_reset);
	if (memcmp(white_plain, white_reset, SIZE * SIZE * sizeof(uint32_t)) != 0) {
		fprintf(stderr, "adaptive 0 changed the frame\n");
		ok = false;
	}

	// Black backdrop: same output at adaptive 0 and 1 (factor 1.0 for dark)
	wlr_scene_rect_set_color(backdrop, BLACK);
	uint32_t *black_plain = render_fixture_frame(&fx);
	assert(black_plain);
	wlr_scene_blur_set_adaptive(blur, 1.0f);
	uint32_t *black_adaptive = render_fixture_frame(&fx);
	assert(black_adaptive);
	if (memcmp(black_plain, black_adaptive, SIZE * SIZE * sizeof(uint32_t)) != 0) {
		fprintf(stderr, "adaptive shading changed a black backdrop\n");
		ok = false;
	}
	int black_adaptive_luma = luma(render_frame_pixel(black_adaptive, SIZE,
		SIZE / 2, SIZE / 2));
	if (abs(adaptive_luma - black_adaptive_luma) < 50) {
		fprintf(stderr, "white and black backdrops got the same adaptive "
			"light (%d vs %d)\n", adaptive_luma, black_adaptive_luma);
		ok = false;
	}

	free(white_plain);
	free(white_adaptive);
	free(white_darker);
	free(white_reset);
	free(black_plain);
	free(black_adaptive);
	render_fixture_fini(&fx);
	return ok;
}

int main(void) {
	bool ok = test_uniform_field_is_invariant();
	ok = test_detailed_field_keeps_its_mean() && ok;
	ok = test_alpha_mixes_with_the_backdrop() && ok;
	ok = test_config_is_clamped() && ok;
	ok = test_cache_invalidation() && ok;
	ok = test_blur_nodes_are_invalidated() && ok;
	ok = test_tint() && ok;
	ok = test_per_node_parameters() && ok;
	ok = test_adaptive_shading() && ok;

	if (!ok) {
		fprintf(stderr, "the blur is not a blur\n");
		return 1;
	}
	printf("ok\n");
	return 0;
}
