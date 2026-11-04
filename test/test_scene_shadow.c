/*
 * The box shadow's corner radii, measured on the frame.
 *
 * A window can have a single rounded corner, and its shadow has to round the
 * same one. The node took a single radius for all four, so an asymmetric window
 * got a shadow rounded on every corner or on none, depending on which one the
 * caller passed. The assertions are per corner: with one radius only that
 * corner loses its shadow, and the other three keep it. That also pins the
 * mapping, which the shader had mirrored in x within the box (the pass'
 * projection flips each box for the texture shaders); before that fix the
 * radius landed on the mirror-image corner.
 *
 * Runs wherever the fixture runs (llvmpipe by default).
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
#define BOX_X 32
#define BOX_Y 32
#define BOX_SIZE 64
#define SIGMA 8.0f
// The shader blurs the box inset by sigma, so the shadow's own corners — the
// ones the radii round — are sigma inside the node
#define INSET 10
#define RADIUS 16

// The shadow is black over a green frame: a corner with shadow is darker than
// the ones next to it. Measured with llvmpipe: 114..147 with shadow, 212..232
// without.
#define SHADOW_MAX 200
#define WALLPAPER_MIN 205

static bool checks_ok = true;

static void check_corner(uint32_t *frame, int x, int y, const char *label,
		bool has_shadow) {
	int green = render_frame_green(render_frame_pixel(frame, SIZE, x, y));
	if (has_shadow && green > SHADOW_MAX) {
		fprintf(stderr, "scene_shadow: %s has no shadow, green %d\n", label,
			green);
		checks_ok = false;
	} else if (!has_shadow && green < WALLPAPER_MIN) {
		fprintf(stderr, "scene_shadow: %s kept its shadow, green %d\n", label,
			green);
		checks_ok = false;
	}
}

static void check_square_corners(uint32_t *frame) {
	check_corner(frame, BOX_X + INSET, BOX_Y + INSET, "top left", true);
	check_corner(frame, BOX_X + BOX_SIZE - INSET, BOX_Y + INSET, "top right",
		true);
	check_corner(frame, BOX_X + INSET, BOX_Y + BOX_SIZE - INSET,
		"bottom left", true);
	check_corner(frame, BOX_X + BOX_SIZE - INSET, BOX_Y + BOX_SIZE - INSET,
		"bottom right", true);
}

/* Rounds @rounded only: the corner named by the label must lose its shadow and
 * the other three must keep theirs. */
static void check_one_rounded(struct wlr_scene_shadow *shadow,
		struct render_fixture *fx, struct fx_corner_radii corners,
		const char *rounded) {
	wlr_scene_shadow_set_corner_radii(shadow, corners);
	uint32_t *frame = render_fixture_frame(fx);
	assert(frame != NULL);

	check_corner(frame, BOX_X + INSET, BOX_Y + INSET, "top left",
		strcmp(rounded, "top left") != 0);
	check_corner(frame, BOX_X + BOX_SIZE - INSET, BOX_Y + INSET, "top right",
		strcmp(rounded, "top right") != 0);
	check_corner(frame, BOX_X + INSET, BOX_Y + BOX_SIZE - INSET,
		"bottom left", strcmp(rounded, "bottom left") != 0);
	check_corner(frame, BOX_X + BOX_SIZE - INSET, BOX_Y + BOX_SIZE - INSET,
		"bottom right", strcmp(rounded, "bottom right") != 0);

	free(frame);
}

int main(void) {
	struct render_fixture fx;
	if (!render_fixture_init(&fx, SIZE, SIZE)) {
		fprintf(stderr, "scene_shadow: no renderer available\n");
		return 77;
	}

	wlr_scene_rect_create(&fx.scene->tree, SIZE, SIZE,
		(const float[4]){0.0f, 1.0f, 0.0f, 1.0f});
	struct wlr_scene_shadow *shadow = wlr_scene_shadow_create(&fx.scene->tree,
		BOX_SIZE, BOX_SIZE, 0, SIGMA, (const float[4]){0.0f, 0.0f, 0.0f, 1.0f});
	assert(shadow != NULL);
	wlr_scene_node_set_position(&shadow->node, BOX_X, BOX_Y);

	uint32_t *frame = render_fixture_frame(&fx);
	assert(frame != NULL);
	check_square_corners(frame);
	free(frame);

	check_one_rounded(shadow, &fx, corner_radii_new(RADIUS, 0, 0, 0), "top left");
	check_one_rounded(shadow, &fx, corner_radii_new(0, RADIUS, 0, 0), "top right");
	check_one_rounded(shadow, &fx, corner_radii_new(0, 0, RADIUS, 0), "bottom right");
	check_one_rounded(shadow, &fx, corner_radii_new(0, 0, 0, RADIUS), "bottom left");

	render_fixture_fini(&fx);

	if (!checks_ok) {
		fprintf(stderr, "scene_shadow: FAILED\n");
		return 1;
	}

	printf("scene_shadow: a corner radius moves the shadow to that corner only\n");
	return 0;
}
