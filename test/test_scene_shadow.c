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

/* Where the shadow's own corner ends, measured on the 45 degrees ray out of that
 * corner's centre. The silhouette is the window's mask, a superellipse of the
 * scene's exponent, so along that ray it reaches `radius * 2^(1/2 - 1/n)`: 16 for
 * the circle, 19.7 for n = 5. The blurred shadow crosses half of its own density
 * there — half the samples are inside the mask, half outside — which is what the
 * scan looks for. A circle silhouette, what both shaders drew until the exponent
 * reached them, puts the n = 5 crossing at 16 instead: that is the corner cut
 * along a straight line at 45 degrees seen on screen. */
static double diagonal_crossing(struct render_fixture *fx,
		struct wlr_scene_shadow *shadow, float squircle) {
	wlr_scene_set_corner_squircle(fx->scene, squircle);
	wlr_scene_shadow_set_corner_radii(shadow,
		corner_radii_new(RADIUS, RADIUS, RADIUS, RADIUS));
	uint32_t *frame = render_fixture_frame(fx);
	assert(frame != NULL);

	// The shadow is the node's box inset by sigma, and its corners are the
	// node's radii: that box's top-right corner centre is the ray's origin
	double cx = BOX_X + BOX_SIZE - SIGMA - RADIUS, cy = BOX_Y + SIGMA + RADIUS;
	const double k = 0.70710678;
	#define AT(d) (int)(cx + (d) * k + 0.5), (int)(cy - (d) * k + 0.5)
	double inside = render_frame_green(
		render_frame_pixel(frame, SIZE, AT(8)));
	double outside = render_frame_green(
		render_frame_pixel(frame, SIZE, AT(30)));
	double half = (inside + outside) / 2.0;

	double crossing = -1.0;
	for (double d = 9.0; d <= 28.0; d += 0.25) {
		if (render_frame_green(render_frame_pixel(frame, SIZE, AT(d))) >=
				half) {
			crossing = d;
			break;
		}
	}
	#undef AT
	free(frame);
	return crossing;
}

static void check_squircle(void) {
	struct render_fixture fx;
	if (!render_fixture_init(&fx, SIZE, SIZE)) {
		return;
	}
	wlr_scene_rect_create(&fx.scene->tree, SIZE, SIZE,
		(const float[4]){0.0f, 1.0f, 0.0f, 1.0f});
	struct wlr_scene_shadow *shadow = wlr_scene_shadow_create(&fx.scene->tree,
		BOX_SIZE, BOX_SIZE, 0, SIGMA, (const float[4]){0.0f, 0.0f, 0.0f, 1.0f});
	assert(shadow != NULL);
	wlr_scene_node_set_position(&shadow->node, BOX_X, BOX_Y);

	// The circle first: it is what `n = 2` has to stay, to the pixel
	double circle = diagonal_crossing(&fx, shadow, 2.0f);
	if (circle < 14.0 || circle > 18.0) {
		fprintf(stderr, "scene_shadow: the circle's corner ends at %.2f, not 16"
			"\n", circle);
		checks_ok = false;
	}

	// Then the superellipse: 16 * 2^(1/2 - 1/5) is 19.7
	double squircle = diagonal_crossing(&fx, shadow, 5.0f);
	if (squircle < 18.0 || squircle > 21.5) {
		fprintf(stderr, "scene_shadow: the squircle's corner ends at %.2f,"
			" not 19.7 (a circle silhouette answers %.2f)\n", squircle,
			circle);
		checks_ok = false;
	}

	wlr_scene_set_corner_squircle(fx.scene, 2.0f);
	render_fixture_fini(&fx);
}

/* A shadow offset moves the silhouette and the box, keeps the cutout at the
 * window, and damages both the old and the new position. */
static void check_offset(void) {
	struct render_fixture fx;
	if (!render_fixture_init(&fx, 160, 160)) {
		return;
	}
	wlr_scene_rect_create(&fx.scene->tree, 160, 160,
		(const float[4]){0.0f, 1.0f, 0.0f, 1.0f});
	struct wlr_scene_shadow *shadow = wlr_scene_shadow_create(&fx.scene->tree,
		48, 48, 0, 8.0f, (const float[4]){0.0f, 0.0f, 0.0f, 1.0f});
	assert(shadow != NULL);
	wlr_scene_node_set_position(&shadow->node, 40, 40);
	/* The 32x32 window is the node inset by sigma: the shadow is cut out there */
	wlr_scene_shadow_set_clipped_region(shadow, (struct clipped_region){
		.area = { .x = 8, .y = 8, .width = 32, .height = 32 },
	});

	uint32_t *before = render_fixture_frame(&fx);
	assert(before != NULL);
	if (render_frame_green(render_frame_pixel(before, 160, 46, 64)) >
			SHADOW_MAX) {
		fprintf(stderr, "scene_shadow: offset: no shadow before the move\n");
		checks_ok = false;
	}
	if (render_frame_green(render_frame_pixel(before, 160, 96, 88)) <
			WALLPAPER_MIN) {
		fprintf(stderr, "scene_shadow: offset: shadow already at the new "
			"position before the move\n");
		checks_ok = false;
	}

	/* 0, 0 is the default and must draw the same frame */
	wlr_scene_shadow_set_offset(shadow, 0, 0);
	uint32_t *zero = render_fixture_frame(&fx);
	assert(zero != NULL);
	if (memcmp(before, zero, 160 * 160 * sizeof(uint32_t)) != 0) {
		fprintf(stderr, "scene_shadow: offset 0, 0 changed the frame\n");
		checks_ok = false;
	}
	free(zero);
	free(before);

	wlr_scene_shadow_set_offset(shadow, 24, 24);
	pixman_region32_t damage;
	pixman_region32_init(&damage);
	if (!render_fixture_frame_damage(&fx, &damage)) {
		fprintf(stderr, "scene_shadow: offset: frame did not commit\n");
		checks_ok = false;
	} else {
		if (!pixman_region32_contains_point(&damage, 46, 64, NULL)) {
			fprintf(stderr, "scene_shadow: offset: the old position was "
				"not damaged\n");
			checks_ok = false;
		}
		if (!pixman_region32_contains_point(&damage, 96, 88, NULL)) {
			fprintf(stderr, "scene_shadow: offset: the new position was "
				"not damaged\n");
			checks_ok = false;
		}
	}
	pixman_region32_fini(&damage);

	uint32_t *after = render_fixture_frame(&fx);
	assert(after != NULL);
	if (render_frame_green(render_frame_pixel(after, 160, 46, 64)) <
			WALLPAPER_MIN) {
		fprintf(stderr, "scene_shadow: offset: the shadow stayed at the "
			"old position\n");
		checks_ok = false;
	}
	if (render_frame_green(render_frame_pixel(after, 160, 96, 88)) >
			SHADOW_MAX) {
		fprintf(stderr, "scene_shadow: offset: the shadow did not move to "
			"the new position\n");
		checks_ok = false;
	}
	/* Inside the window cutout, under the moved silhouette: still cut out */
	if (render_frame_green(render_frame_pixel(after, 160, 76, 76)) <
			WALLPAPER_MIN) {
		fprintf(stderr, "scene_shadow: offset: the cutout moved with the "
			"shadow\n");
		checks_ok = false;
	}
	free(after);
	render_fixture_fini(&fx);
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

	check_squircle();
	check_offset();

	if (!checks_ok) {
		fprintf(stderr, "scene_shadow: FAILED\n");
		return 1;
	}

	printf("scene_shadow: a corner radius moves the shadow to that corner only,"
		" the corner follows the squircle exponent, and offsets move the shadow"
		" but not the cutout\n");
	return 0;
}
