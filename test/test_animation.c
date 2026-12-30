/*
 * A built-in animation, measured on the frame.
 *
 * A scene node can carry a fade (`wlr_scene_node_set_animation_fade()`), and the
 * scene draws it at the end of the render: GLES2 runs a program the renderer
 * compiles for the built-in, Vulkan does the same arithmetic with no program at
 * all — a sampled copy of the node's box multiplied by the factor. Two paths,
 * one picture, so the assertions are about pixels.
 *
 * The three frames are the whole test, and each one can fail on its own:
 *
 * - at progress 0 the node's pixels are black and the box beside it is
 *   untouched: the fade covers the node and nothing else;
 * - at half they are strictly between black and the node, so a factor that is
 *   ignored (0 or 1) or applied twice fails here;
 * - at the end the frame is the one without any animation, byte for byte.
 *
 * Without the slot that last frame would pass by accident, so the node is left
 * animating at the end and the pixels are compared again with the slot still
 * set: a renderer that keeps multiplying by 1 would still pass, which is why the
 * animation is also asked for at a third of the way (a value no other frame of
 * the test has).
 *
 * The squash is not a factor but a resample: the box is drawn back over itself
 * sampled 2% wider and 4.5% taller, so it grows instead of changing color. The
 * frame that catches it is the middle one, and it is caught by *where* the
 * content is: a one pixel red line near the right edge of a 400 pixel box moves
 * three pixels left, one near the bottom edge moves seven up. A scale with the
 * wrong sign, or a resample about the wrong middle, moves them the other way and
 * leaves the old position green.
 *
 * Runs where the fixture runs: GLES2 by default, Vulkan with
 * WLR_TEST_RENDERER=vulkan. No renderer means skip (77), not pass.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wlr/render/fx_effect.h>
#include <wlr/types/wlr_scene.h>

#include "render_fixture.h"

#define SIZE 512
#define RECT 40
#define RECT_XY 24
// A couple of pixels inside the rect, and one outside it
#define INSIDE_X (RECT_XY + RECT / 2)
#define INSIDE_Y (RECT_XY + RECT / 2)
#define OUTSIDE_X 4
#define OUTSIDE_Y 4

// The squash is measured on a box big enough that a 2% resample moves a line by
// a few pixels: 400 px, centred on the output, from (56, 56) to (456, 456)
#define BOX 400
#define BOX_XY 56
#define BOX_MID (BOX_XY + BOX / 2)
// The red lines are 1 px, and they are at 90% of the box: 363 px in, 419 global
#define LINE_AT (BOX_XY + 363)
#define LINE_LEN 100
#define LINE_START (BOX_XY + 150)

static const float GREEN[4] = {0.0f, 1.0f, 0.0f, 1.0f};
static const float RED[4] = {1.0f, 0.0f, 0.0f, 1.0f};

static bool checks_ok = true;

static uint32_t render_pixel(struct render_fixture *fx, int x, int y) {
	uint32_t *frame = render_fixture_frame(fx);
	if (frame == NULL) {
		fprintf(stderr, "animation: the frame did not render\n");
		exit(1);
	}
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	free(frame);
	return px;
}

/* The rect is green on a black scene: a fade is a smaller green and nothing
 * else, so the assertions are on the green channel. */
static void expect_between(uint32_t px, uint32_t from, uint32_t to,
		const char *label) {
	int from_green = render_frame_green(from);
	int to_green = render_frame_green(to);
	int low = from_green < to_green ? from_green : to_green;
	int high = from_green < to_green ? to_green : from_green;

	if (px == from || px == to) {
		fprintf(stderr, "animation: %s is #%06x, which is one of the two "
			"ends\n", label, px);
		checks_ok = false;
		return;
	}

	int green = render_frame_green(px);
	if (green < low || green > high || render_frame_red(px) != 0 ||
			render_frame_blue(px) != 0) {
		fprintf(stderr, "animation: %s is #%06x, not between #%06x and "
			"#%06x\n", label, px, from, to);
		checks_ok = false;
	}
}

/* The squash's edge fade and its own amount: a 10% squash at the pulse's
 * middle stretches the box's left edge out by a band of (1 - scale) * BOX / 2
 * = 20 px. With a 1 px red column at the box's left edge, the band repeats the
 * red edge texel when edge_fade is 0 and blends it toward the pixel already
 * there (green at 10 px in) when it is 1; the un-shrunk right side stays green.
 * Both knobs at their defaults are the frame of set_animation_move(), byte for
 * byte, and progress 1 takes the slot off. */
static bool check_squash_fade(struct render_fixture *fx) {
	struct wlr_scene_tree *tree = wlr_scene_tree_create(&fx->scene->tree);
	assert(tree != NULL);
	struct wlr_scene_rect *box = wlr_scene_rect_create(tree, BOX, BOX, GREEN);
	assert(box != NULL);
	struct wlr_scene_rect *column = wlr_scene_rect_create(tree, 1, BOX, RED);
	assert(column != NULL);
	wlr_scene_node_set_position(&column->node, 0, 0);
	wlr_scene_node_set_position(&tree->node, BOX_XY, BOX_XY);

	// The default squash and the same with the knobs at their defaults
	wlr_scene_node_set_animation_move(&tree->node, 0.5f);
	uint32_t *plain = render_fixture_frame(fx);
	assert(plain);
	wlr_scene_node_set_animation_squash(&tree->node, 0.5f, 0.02f, 0.0f);
	uint32_t *same = render_fixture_frame(fx);
	assert(same);
	if (memcmp(plain, same, SIZE * SIZE * sizeof(uint32_t)) != 0) {
		fprintf(stderr, "animation: squash 0.02 with fade 0 is not the "
			"default squash\n");
		checks_ok = false;
	}
	free(plain);
	free(same);

	// A 10% squash: at the middle the left band is 20 px wide; fade 0 repeats
	// the red edge column across it
	wlr_scene_node_set_animation_squash(&tree->node, 0.5f, 0.1f, 0.0f);
	uint32_t band = render_pixel(fx, BOX_XY + 10, BOX_MID);
	if (render_frame_red(band) < 150 || render_frame_green(band) > 80) {
		fprintf(stderr, "animation: the squash band at fade 0 is #%06x, "
			"expected the red edge column\n", band);
		checks_ok = false;
	}
	uint32_t outside = render_pixel(fx, BOX_XY + 25, BOX_MID);
	if (render_frame_red(outside) > 60 || render_frame_green(outside) < 150) {
		fprintf(stderr, "animation: the squeezed box at 25 px is #%06x, "
			"expected green\n", outside);
		checks_ok = false;
	}

	// fade 1: the band blends the edge toward the pixel already there, so 10 px
	// into the box is neither red nor green, and the right side stays green
	wlr_scene_node_set_animation_squash(&tree->node, 0.5f, 0.1f, 1.0f);
	uint32_t faded = render_pixel(fx, BOX_XY + 10, BOX_MID);
	int fr = render_frame_red(faded);
	int fg = render_frame_green(faded);
	if (fr < 60 || fr > 210 || fg < 60 || fg > 210 ||
			render_frame_blue(faded) > 40) {
		fprintf(stderr, "animation: the squash band at fade 1 is #%06x, "
			"expected a red/green blend\n", faded);
		checks_ok = false;
	}
	uint32_t edge = render_pixel(fx, BOX_XY + 1, BOX_MID);
	if (render_frame_green(edge) < 150 || render_frame_red(edge) > 60) {
		fprintf(stderr, "animation: the squash at fade 1 near the box edge "
			"is #%06x, expected the pixel already there (green)\n", edge);
		checks_ok = false;
	}
	uint32_t right = render_pixel(fx, BOX_XY + BOX - 10, BOX_MID);
	if (render_frame_red(right) > 60 || render_frame_green(right) < 150) {
		fprintf(stderr, "animation: the right band at fade 1 is #%06x, "
			"expected green\n", right);
		checks_ok = false;
	}

	// Progress 1 takes the slot off: the frame is the one without animation
	wlr_scene_node_clear_animations(&tree->node);
	uint32_t *idle = render_fixture_frame(fx);
	assert(idle);
	wlr_scene_node_set_animation_squash(&tree->node, 1.0f, 0.1f, 1.0f);
	uint32_t *done = render_fixture_frame(fx);
	assert(done);
	if (memcmp(idle, done, SIZE * SIZE * sizeof(uint32_t)) != 0) {
		fprintf(stderr, "animation: the squash at progress 1 is not the "
			"frame without one\n");
		checks_ok = false;
	}
	free(idle);
	free(done);

	wlr_scene_node_destroy(&tree->node);
	return checks_ok;
}

/* Where the two red lines sit after the squash at its middle: the 2% across and
 * 4.5% down of the box's middle, in pixels of a 400 px box. */
#define LINE_DUE_X (LINE_AT - 3)
#define LINE_DUE_Y (LINE_AT - 7)

static void expect_line(struct render_fixture *fx, int x, int y, bool red,
		const char *label) {
	uint32_t px = render_pixel(fx, x, y);
	int red_channel = render_frame_red(px);

	if (red && red_channel < 100) {
		fprintf(stderr, "animation: %s at (%d, %d) is #%06x, expected the red "
			"line\n", label, x, y, px);
		checks_ok = false;
	} else if (!red && red_channel > 60) {
		fprintf(stderr, "animation: %s at (%d, %d) is #%06x, expected green\n",
			label, x, y, px);
		checks_ok = false;
	}
}

/* A green box with a one pixel red line at 90% across and another at 90% down.
 * The squash draws the box back over itself and samples it larger, so both lines
 * move towards the middle and the pixels they came from become green; the scale
 * is small, so they only move by 3 and 7 pixels and nothing else may change. */
static bool check_squash(struct render_fixture *fx) {
	struct wlr_scene_tree *tree = wlr_scene_tree_create(&fx->scene->tree);
	assert(tree != NULL);
	struct wlr_scene_rect *box = wlr_scene_rect_create(tree, BOX, BOX, GREEN);
	assert(box != NULL);
	struct wlr_scene_rect *column = wlr_scene_rect_create(tree, 1, LINE_LEN,
		RED);
	assert(column != NULL);
	wlr_scene_node_set_position(&column->node, 363, 150);
	struct wlr_scene_rect *row = wlr_scene_rect_create(tree, LINE_LEN, 1, RED);
	assert(row != NULL);
	wlr_scene_node_set_position(&row->node, 150, 363);
	wlr_scene_node_set_position(&tree->node, BOX_XY, BOX_XY);

	// No slot: the lines are where they are, and the pixels beside them are not
	expect_line(fx, LINE_AT, BOX_MID, true, "the box without a squash");
	expect_line(fx, BOX_MID, LINE_AT, true, "the box without a squash");
	expect_line(fx, LINE_DUE_X, BOX_MID, false, "the box without a squash");
	expect_line(fx, BOX_MID, LINE_DUE_Y, false, "the box without a squash");

	// The pulse is 0 at both ends, so both frames are the box as it is
	wlr_scene_node_set_animation_move(&tree->node, 0.0f);
	expect_line(fx, LINE_AT, BOX_MID, true, "the squash at 0");
	expect_line(fx, BOX_MID, LINE_AT, true, "the squash at 0");

	// Halfway is the widest the pulse gets: the lines have moved inwards
	wlr_scene_node_set_animation_move(&tree->node, 0.5f);
	expect_line(fx, LINE_AT, BOX_MID, false, "the squash at 0.5");
	expect_line(fx, BOX_MID, LINE_AT, false, "the squash at 0.5");
	expect_line(fx, LINE_DUE_X, BOX_MID, true, "the squash at 0.5");
	expect_line(fx, BOX_MID, LINE_DUE_Y, true, "the squash at 0.5");
	// The resample must not touch the middle of the box or what is around it
	const uint32_t middle = render_pixel(fx, BOX_MID, BOX_MID);
	if (render_frame_green(middle) < 200 || render_frame_red(middle) > 60) {
		fprintf(stderr, "animation: the squash at 0.5 drew #%06x in the middle "
			"of the box\n", middle);
		checks_ok = false;
	}
	if (render_pixel(fx, OUTSIDE_X, OUTSIDE_Y) != 0) {
		fprintf(stderr, "animation: the squash drew outside its box\n");
		checks_ok = false;
	}

	wlr_scene_node_set_animation_move(&tree->node, 1.0f);
	expect_line(fx, LINE_AT, BOX_MID, true, "the squash at 1");
	expect_line(fx, BOX_MID, LINE_AT, true, "the squash at 1");
	expect_line(fx, LINE_DUE_X, BOX_MID, false, "the squash at 1");
	expect_line(fx, BOX_MID, LINE_DUE_Y, false, "the squash at 1");

	wlr_scene_node_destroy(&tree->node);
	return checks_ok;
}

/* The zoom of a window appearing or leaving: the box's own frame magnified 12%
 * about its middle (`ZOOM_IN` from there to the frame, `ZOOM_OUT` the other way
 * round). It is measured where the squash is: a 10 px red stripe at 90% of a
 * 400 px box moves outwards as the frame is magnified, and a point inside the
 * stripe's new place must be red while one at its old place is green. The
 * width of the stripe is what makes the check stable on both renderers: the
 * GLES2 copy is sampled nearest and Vulkan bilinear, and both agree about a
 * stripe ten pixels wide that moved by three pixels or more. Both ends are the
 * frame the node has without a slot, byte for byte: `ZOOM_IN` at 1 takes the
 * slot off, `ZOOM_OUT` at 0 draws the frame as it is. */
#define ZOOM_STRIPE_W 10

static bool frame_equals(const uint32_t *a, const uint32_t *b) {
	return a != NULL && b != NULL &&
		memcmp(a, b, SIZE * SIZE * sizeof(uint32_t)) == 0;
}

static bool check_zoom(struct render_fixture *fx) {
	struct wlr_scene_tree *tree = wlr_scene_tree_create(&fx->scene->tree);
	assert(tree != NULL);
	struct wlr_scene_rect *box = wlr_scene_rect_create(tree, BOX, BOX, GREEN);
	assert(box != NULL);
	struct wlr_scene_rect *column = wlr_scene_rect_create(tree, ZOOM_STRIPE_W,
		LINE_LEN, RED);
	assert(column != NULL);
	wlr_scene_node_set_position(&column->node, 363, 150);
	struct wlr_scene_rect *row = wlr_scene_rect_create(tree, LINE_LEN,
		ZOOM_STRIPE_W, RED);
	assert(row != NULL);
	wlr_scene_node_set_position(&row->node, 150, 363);
	wlr_scene_node_set_position(&tree->node, BOX_XY, BOX_XY);

	// The frame without a slot: the stripe is at 419..428, and 423 is in it
	uint32_t *plain = render_fixture_frame(fx);
	if (plain == NULL) {
		fprintf(stderr, "animation: the zoom's plain frame did not "
			"render\n");
		checks_ok = false;
		return false;
	}
	expect_line(fx, 423, BOX_MID, true, "the box without a zoom");
	expect_line(fx, 433, BOX_MID, false, "the box without a zoom");
	expect_line(fx, BOX_MID, 423, true, "the box without a zoom");
	expect_line(fx, BOX_MID, 433, false, "the box without a zoom");

	// ZOOM_IN at 0: magnified 12%, stripe at 439..449
	wlr_scene_node_set_animation_zoom(&tree->node,
		WLR_SCENE_ANIMATION_ZOOM_IN, 0.0f);
	expect_line(fx, 443, BOX_MID, true, "the zoom in at 0");
	expect_line(fx, 433, BOX_MID, false, "the zoom in at 0");
	expect_line(fx, BOX_MID, 443, true, "the zoom in at 0");
	expect_line(fx, BOX_MID, 433, false, "the zoom in at 0");
	expect_line(fx, OUTSIDE_X, OUTSIDE_Y, false, "the zoom in at 0");

	// ZOOM_IN at 0.25: magnified 9%, stripe at 434..444
	wlr_scene_node_set_animation_zoom(&tree->node,
		WLR_SCENE_ANIMATION_ZOOM_IN, 0.25f);
	expect_line(fx, 439, BOX_MID, true, "the zoom in at 0.25");
	expect_line(fx, 428, BOX_MID, false, "the zoom in at 0.25");
	expect_line(fx, 446, BOX_MID, false, "the zoom in at 0.25");

	// ZOOM_IN at 0.5: magnified 6%, stripe at 429..438
	wlr_scene_node_set_animation_zoom(&tree->node,
		WLR_SCENE_ANIMATION_ZOOM_IN, 0.5f);
	expect_line(fx, 433, BOX_MID, true, "the zoom in at 0.5");
	expect_line(fx, 423, BOX_MID, false, "the zoom in at 0.5");
	expect_line(fx, 442, BOX_MID, false, "the zoom in at 0.5");
	expect_line(fx, BOX_MID, 433, true, "the zoom in at 0.5");
	expect_line(fx, BOX_MID, 423, false, "the zoom in at 0.5");
	expect_line(fx, BOX_MID, 442, false, "the zoom in at 0.5");

	// ZOOM_OUT: the frame at 0, magnified as progress runs; at 0.25 it is
	// 3%, stripe at 424..433, not the 9% the zoom in drew there. The slot
	// of the zoom in is cleared first: the two slots it uses are different
	// ones (a window appearing and one leaving), so they would compose.
	wlr_scene_node_clear_animations(&tree->node);
	wlr_scene_node_set_animation_zoom(&tree->node,
		WLR_SCENE_ANIMATION_ZOOM_OUT, 0.25f);
	expect_line(fx, 428, BOX_MID, true, "the zoom out at 0.25");
	expect_line(fx, 421, BOX_MID, false, "the zoom out at 0.25");
	expect_line(fx, 438, BOX_MID, false, "the zoom out at 0.25");

	wlr_scene_node_set_animation_zoom(&tree->node,
		WLR_SCENE_ANIMATION_ZOOM_OUT, 0.5f);
	expect_line(fx, 433, BOX_MID, true, "the zoom out at 0.5");
	expect_line(fx, 423, BOX_MID, false, "the zoom out at 0.5");
	expect_line(fx, 442, BOX_MID, false, "the zoom out at 0.5");

	// The ends: ZOOM_IN at 1 takes the slot off, ZOOM_OUT at 0 draws the
	// frame unchanged
	wlr_scene_node_clear_animations(&tree->node);
	wlr_scene_node_set_animation_zoom(&tree->node,
		WLR_SCENE_ANIMATION_ZOOM_IN, 1.0f);
	uint32_t *end = render_fixture_frame(fx);
	if (!frame_equals(end, plain)) {
		fprintf(stderr, "animation: the zoom in at 1 is not the node's "
			"frame\n");
		checks_ok = false;
	}
	free(end);

	wlr_scene_node_set_animation_zoom(&tree->node,
		WLR_SCENE_ANIMATION_ZOOM_OUT, 0.0f);
	end = render_fixture_frame(fx);
	if (!frame_equals(end, plain)) {
		fprintf(stderr, "animation: the zoom out at 0 is not the node's "
			"frame\n");
		checks_ok = false;
	}
	free(end);

	free(plain);
	wlr_scene_node_clear_animations(&tree->node);
	wlr_scene_node_destroy(&tree->node);
	return checks_ok;
}

/* A slot on a node that another node covers: the slot may only rework the
 * pixels of its own node. The node below is green; a blue rect covers its right
 * half and sits above it. At half a fade-out the exposed half is half green,
 * and the covered half must stay the blue the rect drew. Without the visible
 * clip the pass multiplies the whole box, and the blue is halved too — and a
 * node with nothing visible left (covered whole) would still darken the node
 * above it even when its own content is gone. */
static bool check_clip(struct render_fixture *fx) {
	static const float BLUE[4] = {0.0f, 0.0f, 1.0f, 1.0f};
	struct wlr_scene_tree *tree = wlr_scene_tree_create(&fx->scene->tree);
	assert(tree != NULL);
	struct wlr_scene_rect *rect = wlr_scene_rect_create(tree, RECT, RECT,
		GREEN);
	assert(rect != NULL);
	wlr_scene_node_set_position(&tree->node, RECT_XY, RECT_XY);
	struct wlr_scene_rect *cover = wlr_scene_rect_create(&fx->scene->tree,
		RECT / 2, RECT, BLUE);
	assert(cover != NULL);
	wlr_scene_node_set_position(&cover->node, RECT_XY + RECT / 2, RECT_XY);

	const int exposed_x = RECT_XY + 4;
	const int covered_x = RECT_XY + RECT / 2 + 4;
	const uint32_t blue = render_pixel(fx, covered_x, INSIDE_Y);
	if (render_frame_blue(blue) < 200 || render_frame_red(blue) != 0 ||
			render_frame_green(blue) != 0) {
		fprintf(stderr, "animation: the covering rect did not render "
			"(#%06x)\n", blue);
		checks_ok = false;
	}

	wlr_scene_node_set_animation_fade(&tree->node,
		WLR_SCENE_ANIMATION_FADE_OUT, 0.5f);
	const uint32_t faded = render_pixel(fx, exposed_x, INSIDE_Y);
	if (render_frame_green(faded) < 80 || render_frame_green(faded) > 180 ||
			render_frame_red(faded) != 0) {
		fprintf(stderr, "animation: the exposed half at 0.5 is #%06x\n",
			faded);
		checks_ok = false;
	}
	const uint32_t under = render_pixel(fx, covered_x, INSIDE_Y);
	if (under != blue) {
		fprintf(stderr, "animation: the slot changed the covering node's "
			"pixel from #%06x to #%06x\n", blue, under);
		checks_ok = false;
	}

	// A node covered whole draws nothing at all, even with a slot on it
	wlr_scene_rect_set_size(cover, RECT, RECT);
	wlr_scene_node_set_position(&cover->node, RECT_XY, RECT_XY);
	const uint32_t hidden = render_pixel(fx, exposed_x, INSIDE_Y);
	if (render_frame_blue(hidden) < 200 || render_frame_red(hidden) != 0 ||
			render_frame_green(hidden) != 0) {
		fprintf(stderr, "animation: a hidden node's slot changed the node "
			"above it (#%06x)\n", hidden);
		checks_ok = false;
	}

	wlr_scene_node_set_animation_fade(&tree->node,
		WLR_SCENE_ANIMATION_FADE_OUT, 1.0f);
	wlr_scene_node_destroy(&cover->node);
	wlr_scene_node_destroy(&tree->node);
	return checks_ok;
}

int main(void) {
	struct render_fixture fx;
	if (!render_fixture_init(&fx, SIZE, SIZE)) {
		fprintf(stderr, "animation: no renderer available\n");
		return 77;
	}

	// The slot goes on a tree, not on the rect: a slot's box is the node's, and
	// a rect node has no box of its own (a tree's is its bounding box). This is
	// also how a compositor animates a window: the slot is on the window's tree.
	struct wlr_scene_tree *tree = wlr_scene_tree_create(&fx.scene->tree);
	assert(tree != NULL);
	struct wlr_scene_rect *rect = wlr_scene_rect_create(tree, RECT, RECT,
		GREEN);
	assert(rect != NULL);
	wlr_scene_node_set_position(&tree->node, RECT_XY, RECT_XY);

	const uint32_t plain = render_pixel(&fx, INSIDE_X, INSIDE_Y);
	const uint32_t plain_outside = render_pixel(&fx, OUTSIDE_X, OUTSIDE_Y);
	// Without this the rest of the test would pass on an empty scene
	if (render_frame_green(plain) < 200 || render_frame_red(plain) != 0 ||
			render_frame_blue(plain) != 0) {
		fprintf(stderr, "animation: the node itself did not render (#%06x)\n",
			plain);
		return 1;
	}
	if (plain_outside != 0) {
		fprintf(stderr, "animation: the scene is not black around the node "
			"(#%06x)\n", plain_outside);
		return 1;
	}

	// A frame the rest of the test never asks for: with the slot set, the frame
	// is this one and only this one.
	wlr_scene_node_set_animation_fade(&tree->node,
		WLR_SCENE_ANIMATION_FADE_IN, 0.25f);
	const uint32_t quarter = render_pixel(&fx, INSIDE_X, INSIDE_Y);
	expect_between(quarter, plain_outside, plain, "the fade at 0.25");

	wlr_scene_node_set_animation_fade(&tree->node,
		WLR_SCENE_ANIMATION_FADE_IN, 0.0f);
	const uint32_t start = render_pixel(&fx, INSIDE_X, INSIDE_Y);
	if (start != plain_outside) {
		fprintf(stderr, "animation: the fade at 0 is #%06x, expected black "
			"(#%06x)\n", start, plain_outside);
		checks_ok = false;
	}
	if (render_pixel(&fx, OUTSIDE_X, OUTSIDE_Y) != plain_outside) {
		fprintf(stderr, "animation: the fade drew outside its box\n");
		checks_ok = false;
	}

	wlr_scene_node_set_animation_fade(&tree->node,
		WLR_SCENE_ANIMATION_FADE_IN, 0.5f);
	const uint32_t half = render_pixel(&fx, INSIDE_X, INSIDE_Y);
	expect_between(half, plain_outside, plain, "the fade at 0.5");

	// Progress 1 takes the slot off, so this is the frame the node renders
	// without an animation at all.
	wlr_scene_node_set_animation_fade(&tree->node,
		WLR_SCENE_ANIMATION_FADE_IN, 1.0f);
	const uint32_t end = render_pixel(&fx, INSIDE_X, INSIDE_Y);
	if (end != plain) {
		fprintf(stderr, "animation: the frame at 1 is #%06x, expected the "
			"node as it is (#%06x)\n", end, plain);
		checks_ok = false;
	}

	wlr_scene_node_destroy(&tree->node);

	if (!check_squash(&fx)) {
		checks_ok = false;
	}

	if (!check_squash_fade(&fx)) {
		checks_ok = false;
	}

	if (!check_zoom(&fx)) {
		checks_ok = false;
	}

	if (!check_clip(&fx)) {
		checks_ok = false;
	}

	render_fixture_fini(&fx);

	if (!checks_ok) {
		fprintf(stderr, "animation: FAILED\n");
		return 1;
	}

	printf("animation: a fade darkens the node's box, a squash resamples it, "
		"a zoom magnifies it\n");
	return 0;
}
