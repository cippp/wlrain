/*
 * Gradient fills, measured on the frame.
 *
 * The scene rect takes a gradient instead of a color, and both renderers draw it
 * through their own path: GLES2 in the quad/quad_round program, Vulkan in a
 * pipeline of its own (the stops do not fit in its push constants). So the
 * assertions here are about the pixels, not about the API: the two ends of a
 * linear gradient, the middle (which nothing but an interpolation produces), a
 * hard step with `blend = false`, the radial center, and a gradient that is
 * rounded by the corner path.
 *
 * The gradient's coordinate space is the one thing a renderer can get wrong on
 * its own: the two count gl_FragCoord.y in opposite directions, and a gradient
 * drawn upside down still looks like a gradient. The ends are therefore asserted
 * per position in *scene* coordinates.
 *
 * Every case destroys its rect: a rect left in the scene would show through the
 * rounded corner of the next one, and the corner case would pass by accident.
 *
 * Runs wherever the fixture runs (llvmpipe by default); no renderer means skip
 * (77), not pass.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_scene.h>

#include "render_fixture.h"

#define SIZE 128
#define RECT 64
#define RECT_XY 32

// One pixel inside the range is 1/64 of the way in, so the far stop's channel is
// already a few LSB off, and the near one is the sRGB round trip of a near-zero
// value: on Vulkan that round trip goes through the pass' intermediate buffer,
// where a value below 1/255 linear is quantized coarsely (measured: red 6 on
// GLES2, 14 on Vulkan at the same pixel). 24 still tells a gradient from its
// mirror image - that fails by 249 - and from a flat fill.
#define EDGE_TOLERANCE 24
// The middle of a ramp is nowhere near a quantization boundary
#define TOLERANCE 8

static const float RED[4] = {1.0f, 0.0f, 0.0f, 1.0f};
static const float BLUE[4] = {0.0f, 0.0f, 1.0f, 1.0f};
static const float GREEN[4] = {0.0f, 1.0f, 0.0f, 1.0f};

static bool checks_ok = true;

static bool pixel_is(const uint32_t *frame, int x, int y, int r, int g, int b,
		int tolerance) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return abs(render_frame_red(px) - r) <= tolerance &&
		abs(render_frame_green(px) - g) <= tolerance &&
		abs(render_frame_blue(px) - b) <= tolerance;
}

static void expect_pixel(const uint32_t *frame, int x, int y, int r, int g,
		int b, int tolerance, const char *label) {
	if (pixel_is(frame, x, y, r, g, b, tolerance)) {
		return;
	}
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	fprintf(stderr, "gradient: %s at (%d, %d) is (%d, %d, %d), "
		"expected (%d, %d, %d)\n", label, x, y,
		render_frame_red(px), render_frame_green(px), render_frame_blue(px),
		r, g, b);
	checks_ok = false;
}

static struct wlr_scene_rect *add_rect(struct render_fixture *fx) {
	struct wlr_scene_rect *rect = wlr_scene_rect_create(&fx->scene->tree,
		RECT, RECT, GREEN);
	assert(rect != NULL);
	wlr_scene_node_set_position(&rect->node, RECT_XY, RECT_XY);
	return rect;
}

/* Two stops, red then blue, over the whole rect: CSS puts the first at the
 * bottom and the last at the top, so the top of the rect is blue, its bottom red,
 * and the middle the average of the two. */
static struct fx_gradient two_stops(const float colors[8], bool blend) {
	return (struct fx_gradient) {
		.kind = FX_GRADIENT_LINEAR,
		.angle = 0.0f,
		.range = { .x = 0, .y = 0, .width = RECT, .height = RECT },
		.origin = { 0.5f, 0.5f },
		.blend = blend,
		.colors_size = 2,
		.colors = colors,
	};
}

static void test_linear(struct render_fixture *fx) {
	const float colors[] = {
		RED[0], RED[1], RED[2], RED[3],
		BLUE[0], BLUE[1], BLUE[2], BLUE[3],
	};
	struct fx_gradient gradient = two_stops(colors, true);
	struct wlr_scene_rect *rect = add_rect(fx);
	wlr_scene_rect_set_gradient(rect, &gradient);

	uint32_t *frame = render_fixture_frame(fx);
	assert(frame != NULL);

	expect_pixel(frame, RECT_XY + RECT / 2, RECT_XY + 1, 0, 0, 255,
		EDGE_TOLERANCE, "linear top");
	expect_pixel(frame, RECT_XY + RECT / 2, RECT_XY + RECT / 2, 128, 0, 128,
		TOLERANCE, "linear middle");
	expect_pixel(frame, RECT_XY + RECT / 2, RECT_XY + RECT - 2, 255, 0, 0,
		EDGE_TOLERANCE, "linear bottom");
	// Outside the rect the scene is untouched
	expect_pixel(frame, RECT_XY - 2, RECT_XY + RECT / 2, 0, 0, 0, TOLERANCE,
		"linear outside");

	wlr_scene_node_destroy(&rect->node);
	free(frame);
}

/* blend = false is a hard step: each stop covers half the range and there is no
 * color in between. The row on the boundary belongs to one stop or the other
 * (a pixel center falls on one side), which is why it is allowed to be either -
 * what must not appear is a mix. */
static void test_step(struct render_fixture *fx) {
	const float colors[] = {
		RED[0], RED[1], RED[2], RED[3],
		BLUE[0], BLUE[1], BLUE[2], BLUE[3],
	};
	struct fx_gradient gradient = two_stops(colors, false);
	struct wlr_scene_rect *rect = add_rect(fx);
	wlr_scene_rect_set_gradient(rect, &gradient);

	uint32_t *frame = render_fixture_frame(fx);
	assert(frame != NULL);

	expect_pixel(frame, RECT_XY + RECT / 2, RECT_XY + 4, 0, 0, 255,
		EDGE_TOLERANCE, "step top half");
	expect_pixel(frame, RECT_XY + RECT / 2, RECT_XY + RECT - 4, 255, 0, 0,
		EDGE_TOLERANCE, "step bottom half");

	int x = RECT_XY + RECT / 2, y = RECT_XY + RECT / 2;
	if (!pixel_is(frame, x, y, 0, 0, 255, EDGE_TOLERANCE) &&
			!pixel_is(frame, x, y, 255, 0, 0, EDGE_TOLERANCE)) {
		uint32_t px = render_frame_pixel(frame, SIZE, x, y);
		fprintf(stderr, "gradient: the step boundary at (%d, %d) is "
			"(%d, %d, %d), not either stop\n", x, y,
			render_frame_red(px), render_frame_green(px),
			render_frame_blue(px));
		checks_ok = false;
	}

	wlr_scene_node_destroy(&rect->node);
	free(frame);
}

/* Radial: the first stop is the center, the last the farthest corner. */
static void test_radial(struct render_fixture *fx) {
	const float colors[] = {
		RED[0], RED[1], RED[2], RED[3],
		BLUE[0], BLUE[1], BLUE[2], BLUE[3],
	};
	struct wlr_scene_rect *rect = add_rect(fx);
	struct fx_gradient gradient = two_stops(colors, true);
	gradient.kind = FX_GRADIENT_RADIAL;
	wlr_scene_rect_set_gradient(rect, &gradient);

	uint32_t *frame = render_fixture_frame(fx);
	assert(frame != NULL);

	expect_pixel(frame, RECT_XY + RECT / 2, RECT_XY + RECT / 2, 255, 0, 0,
		EDGE_TOLERANCE, "radial center");
	// The corner of the box is the farthest point from the center: the last stop
	expect_pixel(frame, RECT_XY, RECT_XY, 0, 0, 255, EDGE_TOLERANCE,
		"radial corner");

	wlr_scene_node_destroy(&rect->node);
	free(frame);
}

/* A rounded rect: the gradient goes through the quad_round path (GLES2) and the
 * fx attributes of the gradient pipeline (Vulkan), and the corner outside the
 * radius is not drawn at all. A radius of half the rect makes the four arcs meet
 * in the middle of the edges, so a wrong corner is visible. */
static void test_rounded(struct render_fixture *fx) {
	const float colors[] = {
		RED[0], RED[1], RED[2], RED[3],
		BLUE[0], BLUE[1], BLUE[2], BLUE[3],
	};
	struct fx_gradient gradient = two_stops(colors, true);
	struct wlr_scene_rect *rect = add_rect(fx);
	wlr_scene_rect_set_corner_radius(rect, RECT / 2);
	wlr_scene_rect_set_gradient(rect, &gradient);

	uint32_t *frame = render_fixture_frame(fx);
	assert(frame != NULL);

	// On the vertical middle line the gradient still holds
	expect_pixel(frame, RECT_XY + RECT / 2, RECT_XY + 1, 0, 0, 255,
		EDGE_TOLERANCE, "rounded top");
	// The corner of the box is outside the radius: nothing is drawn there
	expect_pixel(frame, RECT_XY + 1, RECT_XY + 1, 0, 0, 0, TOLERANCE,
		"rounded corner");

	wlr_scene_node_destroy(&rect->node);
	free(frame);
}

/* The same rounded rect with a plain color: a corner that did not round would
 * otherwise look like a gradient bug. */
static void test_rounded_solid(struct render_fixture *fx) {
	struct wlr_scene_rect *rect = add_rect(fx);
	wlr_scene_rect_set_corner_radius(rect, RECT / 2);
	wlr_scene_rect_set_color(rect, RED);

	uint32_t *frame = render_fixture_frame(fx);
	assert(frame != NULL);

	expect_pixel(frame, RECT_XY + RECT / 2, RECT_XY + 1, 255, 0, 0,
		TOLERANCE, "solid rounded top");
	expect_pixel(frame, RECT_XY + 1, RECT_XY + 1, 0, 0, 0, TOLERANCE,
		"solid rounded corner");

	wlr_scene_node_destroy(&rect->node);
	free(frame);
}

/* The solid path is untouched by any of this: set_color() takes a rect back from
 * a gradient, and the frame shows the color. */
static void test_back_to_solid(struct render_fixture *fx) {
	const float colors[] = {
		RED[0], RED[1], RED[2], RED[3],
		BLUE[0], BLUE[1], BLUE[2], BLUE[3],
	};
	struct fx_gradient gradient = two_stops(colors, true);
	struct wlr_scene_rect *rect = add_rect(fx);
	wlr_scene_rect_set_gradient(rect, &gradient);
	wlr_scene_rect_set_color(rect, GREEN);

	uint32_t *frame = render_fixture_frame(fx);
	assert(frame != NULL);

	expect_pixel(frame, RECT_XY + RECT / 2, RECT_XY + 1, 0, 255, 0,
		TOLERANCE, "solid top");
	expect_pixel(frame, RECT_XY + RECT / 2, RECT_XY + RECT - 2, 0, 255, 0,
		TOLERANCE, "solid bottom");

	wlr_scene_node_destroy(&rect->node);
	free(frame);
}

/* The shader keeps a fixed number of stops, so a gradient with more carries the
 * first ones and says so once. That is a deliberate difference from scenefx,
 * which recompiles its program to allow any count, so it is asserted where it
 * happens: the stored count and the stored colors. */
static void test_too_many_stops(struct render_fixture *fx) {
	enum { COUNT = FX_GRADIENT_MAX_COLORS + 2 };
	float colors[4 * COUNT];
	for (int i = 0; i < COUNT; i++) {
		colors[4 * i + 0] = (float)i / (float)(COUNT - 1);
		colors[4 * i + 1] = 0.0f;
		colors[4 * i + 2] = 0.0f;
		colors[4 * i + 3] = 1.0f;
	}
	struct fx_gradient gradient = {
		.kind = FX_GRADIENT_LINEAR,
		.range = { .x = 0, .y = 0, .width = RECT, .height = RECT },
		.origin = { 0.5f, 0.5f },
		.blend = true,
		.colors_size = COUNT,
		.colors = colors,
	};
	struct wlr_scene_rect *rect = add_rect(fx);
	wlr_scene_rect_set_gradient(rect, &gradient);

	assert(rect->gradient.colors_size == FX_GRADIENT_MAX_COLORS);
	for (int i = 0; i < FX_GRADIENT_MAX_COLORS; i++) {
		assert(rect->gradient.colors[4 * i] == colors[4 * i]);
	}

	wlr_scene_node_destroy(&rect->node);
}

int main(void) {
	struct render_fixture fx;
	if (!render_fixture_init(&fx, SIZE, SIZE)) {
		fprintf(stderr, "gradient: no renderer available\n");
		return 77;
	}

	test_linear(&fx);
	test_step(&fx);
	test_radial(&fx);
	test_rounded(&fx);
	test_rounded_solid(&fx);
	test_back_to_solid(&fx);
	test_too_many_stops(&fx);

	render_fixture_fini(&fx);

	if (!checks_ok) {
		fprintf(stderr, "gradient: FAILED\n");
		return 1;
	}

	printf("gradient: a rect is filled with the gradient it is given\n");
	return 0;
}
