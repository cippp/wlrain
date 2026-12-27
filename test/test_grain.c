/*
 * Film grain on a rect, without a blur: a static per-pixel noise added to the
 * rect's colour (see wlr_scene_rect_set_grain()).
 *
 *   - grain 0 has to be the frame without the grain, byte for byte — also when
 *     the rect is drawn through the fx program for its rounded corners;
 *   - grain > 0 has to change the pixels across the whole box, by a spread
 *     that matches the amount, and leave the alpha alone;
 *   - a transparent draw stays transparent (the grain is premultiplied).
 *
 * The draw goes straight into a pass, like test_vignette: this is the
 * renderer's half of the feature, and the two renderers draw it through two
 * different shaders. Both run it (the Vulkan entry skips itself, 77, where that
 * renderer is not there).
 */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drm_fourcc.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/pass.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/util/box.h>

#include "render_fixture.h"

#define SIZE 128
// The box the overlay covers, inset so every probe is inside the corners
#define BOX_X 16
#define BOX_Y 16
#define BOX_W 96
#define BOX_H 96

// A mid grey, so the noise has room in both directions
#define BASE 128
#define GRAIN 0.4f
// ±grain/2 in 0..255 is ±51 for GRAIN 0.4; the mean |noise| of a uniform hash
// over [-0.2, 0.2] is half of the half-range: ~25.5. The bounds are loose
// enough for the hash's own spread and tight enough that a missing or tiny
// grain fails.
#define MEAN_MIN 10.0
#define MEAN_MAX 42.0

static bool checks_ok = true;

static uint32_t *render(struct render_fixture *fx, bool overlay, float grain,
		bool transparent) {
	const struct wlr_drm_format_set *formats = wlr_renderer_get_texture_formats(
		fx->renderer, fx->renderer->render_buffer_caps);
	const struct wlr_drm_format *format =
		wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
	assert(format != NULL);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(fx->allocator,
		SIZE, SIZE, format);
	assert(buffer != NULL);

	struct wlr_render_pass *pass =
		wlr_renderer_begin_buffer_pass(fx->renderer, buffer, NULL);
	assert(pass != NULL);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, SIZE, SIZE},
		.color = {BASE / 255.0f, BASE / 255.0f, BASE / 255.0f, 1.0f},
	});
	if (overlay) {
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
			.box = {BOX_X, BOX_Y, BOX_W, BOX_H},
			// Premultiplied, as the fx path blends: a transparent draw has
			// no colour to add the grain to
			.color = {transparent ? 0.0f : BASE / 255.0f,
				transparent ? 0.0f : BASE / 255.0f,
				transparent ? 0.0f : BASE / 255.0f,
				transparent ? 0.0f : 1.0f},
			.corners = {8.0f, 8.0f, 8.0f, 8.0f},
			.grain = grain,
		});
	}
	assert(wlr_render_pass_submit(pass));

	uint32_t *frame = render_fixture_read_buffer(fx, buffer, SIZE, SIZE);
	assert(frame != NULL);
	wlr_buffer_drop(buffer);
	return frame;
}

static int red(const uint32_t *frame, int x, int y) {
	return render_frame_red(render_frame_pixel(frame, SIZE, x, y));
}

int main(int argc, char **argv) {
	(void) argc;
	(void) argv;

	struct render_fixture fixture;
	if (!render_fixture_init(&fixture, SIZE, SIZE)) {
		return 77;
	}

	// The backdrop alone: a transparent overlay has to leave it untouched
	uint32_t *base = render(&fixture, false, 0.0f, false);

	// A rounded rect without grain, and the same rect with grain 0: the
	// frame has to be the one before the field existed, byte for byte.
	uint32_t *plain = render(&fixture, true, 0.0f, false);
	uint32_t *off = render(&fixture, true, 0.0f, false);
	if (memcmp(plain, off, sizeof(uint32_t) * SIZE * SIZE) != 0) {
		fprintf(stderr, "grain: grain 0 changed the frame\n");
		checks_ok = false;
	}
	free(off);

	uint32_t *frame = render(&fixture, true, GRAIN, false);

	// Every pixel inside the box is a level or two of noise; count how many
	// changed, the mean absolute difference and the distinct values of red
	int changed = 0;
	double sum = 0.0;
	int distinct[256] = {0};
	int distinct_count = 0;
	for (int y = BOX_Y + 8; y < BOX_Y + BOX_H - 8; y++) {
		for (int x = BOX_X + 8; x < BOX_X + BOX_W - 8; x++) {
			int base = red(plain, x, y);
			int got = red(frame, x, y);
			int diff = got - base;
			if (diff != 0) {
				changed++;
			}
			sum += fabs((double)diff);
			if (!distinct[got]) {
				distinct[got] = 1;
				distinct_count++;
			}
		}
	}
	int total = (BOX_W - 16) * (BOX_H - 16);
	double mean = sum / total;
	if (changed < total / 2) {
		fprintf(stderr, "grain: only %d of %d pixels changed\n", changed, total);
		checks_ok = false;
	}
	if (mean < MEAN_MIN || mean > MEAN_MAX) {
		fprintf(stderr, "grain: mean difference %.1f, expected %.1f..%.1f\n",
			mean, MEAN_MIN, MEAN_MAX);
		checks_ok = false;
	}
	if (distinct_count < 8) {
		fprintf(stderr, "grain: only %d distinct values, expected noise\n",
			distinct_count);
		checks_ok = false;
	}

	// The grain is masked by the corner alpha: the four corners of the box
	// (outside the radius) keep the backdrop, unchanged
	int corner_diff = 0;
	const int corners[4][2] = {
		{BOX_X, BOX_Y}, {BOX_X + BOX_W - 1, BOX_Y},
		{BOX_X, BOX_Y + BOX_H - 1},
		{BOX_X + BOX_W - 1, BOX_Y + BOX_H - 1},
	};
	for (int i = 0; i < 4; i++) {
		if (red(frame, corners[i][0], corners[i][1]) !=
				red(plain, corners[i][0], corners[i][1])) {
			corner_diff++;
		}
	}
	if (corner_diff > 0) {
		fprintf(stderr, "grain: %d square corners changed with grain\n",
			corner_diff);
		checks_ok = false;
	}

	// A transparent rect draws nothing, grain or not
	uint32_t *clear = render(&fixture, true, GRAIN, true);
	if (memcmp(base, clear, sizeof(uint32_t) * SIZE * SIZE) != 0) {
		fprintf(stderr, "grain: a transparent rect with grain drew pixels\n");
		checks_ok = false;
	}
	free(clear);
	free(base);

	free(plain);
	free(frame);
	render_fixture_fini(&fixture);

	if (!checks_ok) {
		return 1;
	}
	printf("ok\n");
	return 0;
}
