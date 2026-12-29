/*
 * The corner's shape: a circle (the default) or a squircle.
 *
 * A window's rounded corner is a quarter of a circle today. A display's is not:
 * it is a superellipse, |x|^n + |y|^n <= 1, whose diagonal reaches further than
 * the circle's while the shape still fits the corner's radius box. The scene
 * takes one exponent for every corner it draws, and 2.0 — a circle — is what
 * everything got before the setting existed, so nothing changes for a
 * compositor that does not ask.
 *
 * The case that reads it: a 64x64 box with a radius of half its side, so that
 * the shape is all corner. At (5,5) the point is 27 px out from the corner's
 * centre on both axes: outside a radius of 32 with the circle's distance
 * (27^2 + 27^2 > 32^2), inside the sixth power (2 * (27/32)^6 < 1).
 *
 * Both renderers draw it, and the rounded *gradient* draws it too: a window's
 * frame is a ring of gradient rects, and a ring that ends on a circle while the
 * window's mask ends on a squircle comes away from the edge at the corner. The
 * check is the cheapest one there is — the same two stops, so the same colour,
 * and the two frames have to be the same picture.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_scene.h>

#include "render_fixture.h"

#define SIZE 64
#define RADIUS 32
#define INSIDE_X 5
#define INSIDE_Y 5

static bool checks_ok = true;

static uint32_t *render_with(struct render_fixture *fx, float squircle) {
	wlr_scene_rect_create(&fx->scene->tree, SIZE, SIZE,
		(float[4]) { 0x10 / 255.0f, 0x20 / 255.0f, 0x30 / 255.0f, 1.0f });

	struct wlr_scene_rect *rect = wlr_scene_rect_create(&fx->scene->tree, SIZE,
		SIZE, (float[4]) { 1.0f, 0.0f, 1.0f, 1.0f });
	wlr_scene_rect_set_corner_radius(rect, RADIUS);
	wlr_scene_set_corner_squircle(fx->scene, squircle);
	return render_fixture_frame(fx);
}

/* The same box and radius as render_with(), filled with a gradient that has the
 * solid's colour at both ends: a gradient rect is drawn by another program (and
 * another pipeline), and it has to round its corners the same way */
static uint32_t *render_gradient_with(struct render_fixture *fx, float squircle) {
	wlr_scene_rect_create(&fx->scene->tree, SIZE, SIZE,
		(float[4]) { 0x10 / 255.0f, 0x20 / 255.0f, 0x30 / 255.0f, 1.0f });

	const float colors[] = {
		1.0f, 0.0f, 1.0f, 1.0f,
		1.0f, 0.0f, 1.0f, 1.0f,
	};
	struct fx_gradient gradient = {
		.kind = FX_GRADIENT_LINEAR,
		.angle = 0.0f,
		.range = { .x = 0, .y = 0, .width = SIZE, .height = SIZE },
		.origin = { 0.5f, 0.5f },
		.blend = true,
		.colors_size = 2,
		.colors = colors,
	};
	struct wlr_scene_rect *rect = wlr_scene_rect_create(&fx->scene->tree, SIZE,
		SIZE, (float[4]) { 1.0f, 0.0f, 1.0f, 1.0f });
	wlr_scene_rect_set_corner_radius(rect, RADIUS);
	wlr_scene_rect_set_gradient(rect, &gradient);
	wlr_scene_set_corner_squircle(fx->scene, squircle);
	return render_fixture_frame(fx);
}

static bool is_fill(uint32_t px) {
	// Magenta against the dark blue wallpaper, which is also dark in two of its
	// channels: the red one is what tells them apart
	return render_frame_red(px) > 128;
}

/* Each node type has its own exponent: 0 follows the scene's, other values are
 * clamped to 2..12, and the value lives on the node. */
static bool test_per_node_setters(void) {
	struct wlr_scene *scene = wlr_scene_create();
	if (scene == NULL) {
		return false;
	}
	struct wlr_scene_rect *rect = wlr_scene_rect_create(&scene->tree, 64, 64,
		(float[4]) { 1.0f, 1.0f, 1.0f, 1.0f });
	struct wlr_scene_buffer *buffer =
		wlr_scene_buffer_create(&scene->tree, NULL);
	struct wlr_scene_shadow *shadow = wlr_scene_shadow_create(&scene->tree,
		64, 64, RADIUS, 0.0f, (float[4]) { 0.0f, 0.0f, 0.0f, 1.0f });
	struct wlr_scene_blur *blur = wlr_scene_blur_create(&scene->tree, 64, 64);
	bool ok = rect != NULL && buffer != NULL && shadow != NULL && blur != NULL;

	if (ok) {
		wlr_scene_rect_set_squircle(rect, 6.0f);
		wlr_scene_buffer_set_squircle(buffer, 5.0f);
		wlr_scene_shadow_set_squircle(shadow, 7.0f);
		wlr_scene_blur_set_squircle(blur, 8.0f);
		ok = rect->squircle == 6.0f && buffer->squircle == 5.0f &&
			shadow->squircle == 7.0f && blur->squircle == 8.0f;
	}
	if (ok) {
		wlr_scene_rect_set_squircle(rect, 1.0f);
		wlr_scene_buffer_set_squircle(buffer, 100.0f);
		wlr_scene_shadow_set_squircle(shadow, 0.0f);
		wlr_scene_blur_set_squircle(blur, -1.0f);
		ok = rect->squircle == 2.0f && buffer->squircle == 12.0f &&
			shadow->squircle == 0.0f && blur->squircle == 2.0f;
	}
	if (!ok) {
		fprintf(stderr, "squircle: per-node setters did not store or clamp "
			"their values\n");
	}
	wlr_scene_node_destroy(&scene->tree.node);
	return ok;
}

/* Two nodes with different exponents in the same frame: the scene's exponent
 * is 6, the left node overrides it to a circle and the right node follows the
 * scene. The left is empty at the corner point, the right is filled. */
static bool test_two_nodes(void) {
	struct render_fixture fx;
	if (!render_fixture_init(&fx, SIZE * 2, SIZE)) {
		return false;
	}
	wlr_scene_rect_create(&fx.scene->tree, SIZE * 2, SIZE,
		(float[4]) { 0x10 / 255.0f, 0x20 / 255.0f, 0x30 / 255.0f, 1.0f });
	wlr_scene_set_corner_squircle(fx.scene, 6.0f);

	struct wlr_scene_rect *left = wlr_scene_rect_create(&fx.scene->tree,
		SIZE, SIZE, (float[4]) { 1.0f, 0.0f, 1.0f, 1.0f });
	struct wlr_scene_rect *right = wlr_scene_rect_create(&fx.scene->tree,
		SIZE, SIZE, (float[4]) { 1.0f, 0.0f, 1.0f, 1.0f });
	if (left == NULL || right == NULL) {
		render_fixture_fini(&fx);
		return false;
	}
	wlr_scene_node_set_position(&right->node, SIZE, 0);
	wlr_scene_rect_set_corner_radius(left, RADIUS);
	wlr_scene_rect_set_corner_radius(right, RADIUS);
	wlr_scene_rect_set_squircle(left, 2.0f);

	uint32_t *frame = render_fixture_frame(&fx);
	if (frame == NULL) {
		render_fixture_fini(&fx);
		return false;
	}

	bool ok = true;
	if (is_fill(render_frame_pixel(frame, SIZE * 2, INSIDE_X, INSIDE_Y))) {
		fprintf(stderr, "squircle: the left node's circle override at (%d,%d) "
			"is filled\n", INSIDE_X, INSIDE_Y);
		ok = false;
	}
	if (!is_fill(render_frame_pixel(frame, SIZE * 2,
			SIZE + INSIDE_X, INSIDE_Y))) {
		fprintf(stderr, "squircle: the right node did not inherit the scene's "
			"sixth power at (%d,%d)\n", SIZE + INSIDE_X, INSIDE_Y);
		ok = false;
	}
	if (is_fill(render_frame_pixel(frame, SIZE * 2, SIZE, 0))) {
		fprintf(stderr, "squircle: the right node's own corner (0,0) is filled\n");
		ok = false;
	}

	free(frame);
	render_fixture_fini(&fx);
	return ok;
}

int main(int argc, char **argv) {
	(void) argc;
	(void) argv;

	if (!test_per_node_setters()) {
		checks_ok = false;
	}
	if (!test_two_nodes()) {
		checks_ok = false;
	}

	struct render_fixture circle;
	if (!render_fixture_init(&circle, SIZE, SIZE)) {
		return 77;
	}

	uint32_t *round_frame = render_with(&circle, 2.0f);
	if (round_frame == NULL) {
		fprintf(stderr, "squircle: cannot render the circle\n");
		return 1;
	}
	uint32_t round_px = render_frame_pixel(round_frame, SIZE, INSIDE_X, INSIDE_Y);
	if (is_fill(round_px)) {
		fprintf(stderr, "squircle: (%d,%d) is filled with a circle at the "
			"corner: the mask is not round\n", INSIDE_X, INSIDE_Y);
		checks_ok = false;
	}
	// The box's own corner is outside both shapes: the exponent must not turn
	// the radius into a square
	if (is_fill(render_frame_pixel(round_frame, SIZE, 0, 0))) {
		fprintf(stderr, "squircle: (0,0) is filled, the corner has no radius\n");
		checks_ok = false;
	}
	free(round_frame);
	render_fixture_fini(&circle);

	struct render_fixture squircled;
	if (!render_fixture_init(&squircled, SIZE, SIZE)) {
		return 77;
	}
	uint32_t *sq_frame = render_with(&squircled, 6.0f);
	if (sq_frame == NULL) {
		fprintf(stderr, "squircle: cannot render the squircle\n");
		return 1;
	}
	if (!is_fill(render_frame_pixel(sq_frame, SIZE, INSIDE_X, INSIDE_Y))) {
		fprintf(stderr, "squircle: (%d,%d) is empty with the sixth power: "
			"the exponent did not reach the mask\n", INSIDE_X, INSIDE_Y);
		checks_ok = false;
	}
	// The same point the circle leaves out has to be inside the box, and the
	// box's own corner still outside it
	if (is_fill(render_frame_pixel(sq_frame, SIZE, 0, 0))) {
		fprintf(stderr, "squircle: (0,0) is filled at the sixth power too\n");
		checks_ok = false;
	}
	// The gradient, at the same exponent and with the same colour at both
	// stops: every pixel has to be the solid's, corner included
	struct render_fixture gradient;
	if (!render_fixture_init(&gradient, SIZE, SIZE)) {
		return 77;
	}
	uint32_t *grad_frame = render_gradient_with(&gradient, 6.0f);
	if (grad_frame == NULL) {
		fprintf(stderr, "squircle: cannot render the gradient\n");
		return 1;
	}
	int worst = 0, worst_x = 0, worst_y = 0;
	for (int y = 0; y < SIZE; y++) {
		for (int x = 0; x < SIZE; x++) {
			uint32_t a = render_frame_pixel(sq_frame, SIZE, x, y);
			uint32_t b = render_frame_pixel(grad_frame, SIZE, x, y);
			int diff = abs((int)render_frame_red(a) - (int)render_frame_red(b));
			diff = diff > abs((int)render_frame_green(a) - (int)render_frame_green(b))
				? diff : abs((int)render_frame_green(a) - (int)render_frame_green(b));
			diff = diff > abs((int)render_frame_blue(a) - (int)render_frame_blue(b))
				? diff : abs((int)render_frame_blue(a) - (int)render_frame_blue(b));
			if (diff > worst) {
				worst = diff;
				worst_x = x;
				worst_y = y;
			}
		}
	}
	if (worst > 2) {
		fprintf(stderr, "squircle: the gradient's corner is not the solid's:"
			" %d at (%d,%d) (a gradient that stays circular disagrees at"
			" the corner)\n", worst, worst_x, worst_y);
		checks_ok = false;
	}
	free(grad_frame);
	render_fixture_fini(&gradient);

	free(sq_frame);
	render_fixture_fini(&squircled);

	if (!checks_ok) {
		return 1;
	}
	printf("squircle: the corner follows the exponent, the box keeps its radius,"
		" and a gradient rounds it the same way\n");
	return 0;
}
