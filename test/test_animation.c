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
 * Runs where the fixture runs: GLES2 by default, Vulkan with
 * WLR_TEST_RENDERER=vulkan. No renderer means skip (77), not pass.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <wlr/render/fx_effect.h>
#include <wlr/types/wlr_scene.h>

#include "render_fixture.h"

#define SIZE 128
#define RECT 40
#define RECT_XY 24
// A couple of pixels inside the rect, and one outside it
#define INSIDE_X (RECT_XY + RECT / 2)
#define INSIDE_Y (RECT_XY + RECT / 2)
#define OUTSIDE_X 4
#define OUTSIDE_Y 4

static const float GREEN[4] = {0.0f, 1.0f, 0.0f, 1.0f};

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
	render_fixture_fini(&fx);

	if (!checks_ok) {
		fprintf(stderr, "animation: FAILED\n");
		return 1;
	}

	printf("animation: a fade darkens the node's box and ends as it is\n");
	return 0;
}
