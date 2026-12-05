/*
 * The vignette: a rect darkened towards the edges of its box.
 *
 * The effect is the "over the whole screen" one that needs nothing else: a
 * fullscreen rect above everything in the pass darkens what is already drawn,
 * so a compositor gets a vignette without a pass of its own. The node's colour
 * is the darkening and the vignette turns its alpha into a falloff, measured in
 * fractions of the box's half-size from its centre (see fx_vignette):
 *
 *   - the centre is untouched;
 *   - the middle of an edge is at 1, so it gets `strength` of the colour;
 *   - the corner is at the square root of 2, past any falloff, so it gets the
 *     full `strength` — the darkest point the setting asks for.
 *
 * With the strength at 0 the frame has to be the one without the draw, byte for
 * byte: a compositor that turns the effect off draws nothing extra.
 *
 * The draw goes straight into a pass, not through the scene: this is the
 * renderer's half of the feature, and the two renderers draw it through two
 * different programs. Both run it (the Vulkan entry skips itself, 77, where that
 * renderer is not there).
 */
#include <assert.h>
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
#define CENTER (SIZE / 2)
// The middle of the right edge, i.e. 1.0 of the half-size out, and the quarter
// of the way out, i.e. 0.5
#define EDGE (SIZE - 1)
#define MID_X (CENTER + SIZE / 4)

// The backdrop, an opaque dark blue, and the vignette drawn over it: black, so
// what is left of the backdrop is (1 - alpha) of it
#define BASE_R 51
#define BASE_G 102
#define BASE_B 204
#define STRENGTH 0.8f
#define INNER 0.25f
#define OUTER 1.0f

// A pixel may be a level or two off: smoothstep and the blend are both in
// floating point
#define TOLERANCE 3

static bool checks_ok = true;

/* One pass: the backdrop, then the vignette over it. `strength` 0 draws the
 * node the way a compositor does when the effect is off — with no alpha — and
 * the frame has to be the backdrop's own. */
static uint32_t *render(struct render_fixture *fx, bool vignette,
		float strength) {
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
		.color = {BASE_R / 255.0f, BASE_G / 255.0f, BASE_B / 255.0f, 1.0f},
	});
	if (vignette) {
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
			.box = {0, 0, SIZE, SIZE},
			.color = {0.0f, 0.0f, 0.0f,
				strength > 0.0f ? 1.0f : 0.0f},
			.vignette = {
				.strength = strength,
				.inner = INNER,
				.outer = OUTER,
			},
		});
	}
	assert(wlr_render_pass_submit(pass));

	uint32_t *frame = render_fixture_read_buffer(fx, buffer, SIZE, SIZE);
	assert(frame != NULL);
	wlr_buffer_drop(buffer);
	return frame;
}

static void expect_level(const char *what, const uint32_t *frame, int x, int y,
		int expected) {
	int got = render_frame_red(render_frame_pixel(frame, SIZE, x, y));
	if (got < expected - TOLERANCE || got > expected + TOLERANCE) {
		fprintf(stderr, "vignette: %s at (%d,%d) is red %d, expected %d\n",
			what, x, y, got, expected);
		checks_ok = false;
	}
}

int main(int argc, char **argv) {
	(void) argc;
	(void) argv;

	struct render_fixture fixture;
	if (!render_fixture_init(&fixture, SIZE, SIZE)) {
		return 77;
	}

	// The backdrop alone, for the "off is off" check
	uint32_t *plain = render(&fixture, false, 0.0f);
	// The node with the effect off: no alpha, so the draw cannot be seen
	uint32_t *off = render(&fixture, true, 0.0f);
	if (memcmp(plain, off, sizeof(uint32_t) * SIZE * SIZE) != 0) {
		fprintf(stderr, "vignette: strength 0 changed the frame\n");
		checks_ok = false;
	}
	free(plain);
	free(off);

	uint32_t *frame = render(&fixture, true, STRENGTH);

	// Inside `inner` nothing is touched: not even by a level
	int center = render_frame_red(render_frame_pixel(frame, SIZE, CENTER, CENTER));
	if (center != BASE_R) {
		fprintf(stderr, "vignette: the centre is red %d, expected %d: the "
			"falloff starts too early\n", center, BASE_R);
		checks_ok = false;
	}

	// The quarter of the way out is 0.5 of the half-size, i.e. a third of the
	// way through the falloff, and smoothstep is 0.259 there
	float u = (0.5f - INNER) / (OUTER - INNER);
	float falloff = u * u * (3.0f - 2.0f * u);
	expect_level("the quarter of the way out", frame, MID_X, CENTER,
		(int) (BASE_R * (1.0f - STRENGTH * falloff) + 0.5f));
	// Past `outer` the vignette is at full strength, and the corner is past it
	// while the middle of the edge is not
	int edge = render_frame_red(render_frame_pixel(frame, SIZE, EDGE, CENTER));
	int corner = render_frame_red(render_frame_pixel(frame, SIZE, EDGE, EDGE));
	int expected_full = (int) (BASE_R * (1.0f - STRENGTH) + 0.5f);
	if (edge < expected_full - TOLERANCE || edge > expected_full + TOLERANCE) {
		fprintf(stderr, "vignette: the right edge is red %d, expected %d: "
			"the falloff did not reach full strength\n", edge, expected_full);
		checks_ok = false;
	}
	if (corner < expected_full - TOLERANCE ||
			corner > expected_full + TOLERANCE) {
		fprintf(stderr, "vignette: the corner is red %d, expected %d\n",
			corner, expected_full);
		checks_ok = false;
	}
	if (corner > center) {
		fprintf(stderr, "vignette: the corner (%d) is brighter than the "
			"centre (%d)\n", corner, center);
		checks_ok = false;
	}

	free(frame);
	render_fixture_fini(&fixture);

	if (!checks_ok) {
		return 1;
	}
	printf("vignette: darkens towards the edges, off is byte for byte\n");
	return 0;
}
