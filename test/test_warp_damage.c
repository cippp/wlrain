/*
 * The damage a warped rect asks for is the whole of what it draws.
 *
 * A compositor draws only the damage the scene reported, so a node whose paint
 * reaches past that damage leaves pixels of an older frame on the screen — the
 * deformed edge of a window that has moved, standing in the backdrop after the
 * drag is over. This is the test for that: one frame rendered from the scene's
 * own damage, then the same state rendered whole, and the two have to be the
 * same picture.
 *
 * The scene is the frame of a window (a rounded rect with the window's box cut
 * out of it) and the window itself, both drawn through one model, which is what
 * a wobbling window does.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pixman.h>
#include <wlr/render/pass.h>
#include <wlr/types/fx/warp.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>

#include "render_fixture.h"

#define SIZE 256
#define WINDOW 160
#define BORDER 3
#define RADIUS 12

#define WX 40
#define WY 60
#define FX (WX - BORDER)
#define FY (WY - BORDER)
// The bar above the window, the one decoration that sits outside the model's box
#define TITLE 24
#define BAR_Y (FY - TITLE)

static bool checks_ok = true;

static void expect(const char *what, bool ok) {
	if (!ok) {
		fprintf(stderr, "warp damage: %s\n", what);
		checks_ok = false;
	}
}

/* How many pixels the two frames differ in, and where the worst one is */
static int difference(const uint32_t *a, const uint32_t *b, int *x, int *y) {
	int count = 0;
	*x = -1;
	*y = -1;
	for (int j = 0; j < SIZE; j++) {
		for (int i = 0; i < SIZE; i++) {
			uint32_t pa = render_frame_pixel(a, SIZE, i, j);
			uint32_t pb = render_frame_pixel(b, SIZE, i, j);
			if (pa == pb) {
				continue;
			}
			if (*x < 0) {
				*x = i;
				*y = j;
			}
			count++;
		}
	}
	return count;
}

int main(void) {
	struct render_fixture fx;
	if (!render_fixture_init(&fx, SIZE, SIZE)) {
		fprintf(stderr, "warp damage: no fixture\n");
		return 1;
	}

	struct wlr_scene_rect *backdrop = wlr_scene_rect_create(&fx.scene->tree, SIZE,
		SIZE, (float[4]){0.0f, 0.145f, 0.313f, 1.0f});
	wlr_scene_node_set_position(&backdrop->node, 0, 0);

	struct wlr_scene_rect *frame = wlr_scene_rect_create(&fx.scene->tree,
		WINDOW + 2 * BORDER, WINDOW + 2 * BORDER,
		(float[4]){0.867f, 0.867f, 0.867f, 1.0f});
	wlr_scene_node_set_position(&frame->node, FX, FY);
	wlr_scene_rect_set_corner_radii(frame, (struct fx_corner_radii){
		.top_left = RADIUS, .top_right = RADIUS,
		.bottom_right = RADIUS, .bottom_left = RADIUS});
	wlr_scene_rect_set_clipped_region(frame, (struct clipped_region){
		.area = {BORDER, BORDER, WINDOW, WINDOW},
		.corners = {.top_left = RADIUS - BORDER, .top_right = RADIUS - BORDER,
			.bottom_right = RADIUS - BORDER, .bottom_left = RADIUS - BORDER},
	});

	// The bar is drawn last, as a compositor draws the bar over its window
	struct wlr_scene_rect *bar = NULL;

	struct wlr_scene_rect *window = wlr_scene_rect_create(&fx.scene->tree,
		WINDOW, WINDOW, (float[4]){0.133f, 0.733f, 0.267f, 1.0f});
	wlr_scene_node_set_position(&window->node, WX, WY);
	wlr_scene_rect_set_corner_radii(window, (struct fx_corner_radii){
		.top_left = RADIUS - BORDER, .top_right = RADIUS - BORDER,
		.bottom_right = RADIUS - BORDER, .bottom_left = RADIUS - BORDER});

	bar = wlr_scene_rect_create(&fx.scene->tree, WINDOW + 2 * BORDER, TITLE,
		(float[4]){0.067f, 0.4f, 0.6f, 1.0f});
	wlr_scene_node_set_position(&bar->node, FX, BAR_Y);
	wlr_scene_rect_set_corner_radii(bar, (struct fx_corner_radii){
		.top_left = RADIUS - BORDER, .top_right = RADIUS - BORDER});

	// The model is the window's box, and the frame sits around it
	struct wlr_fx_warp *model = wlr_fx_warp_create(0, 0, WINDOW, WINDOW);
	if (model == NULL) {
		fprintf(stderr, "warp damage: no model\n");
		return 1;
	}
	wlr_fx_warp_grab(model, WINDOW / 2.0, WINDOW / 2.0);
	wlr_scene_rect_set_warp(frame, model, FX - WX, FY - WY);
	wlr_scene_rect_set_warp(window, model, 0, 0);
	wlr_scene_rect_set_warp(bar, model, FX - WX, BAR_Y - WY);

	// The first frame is the whole output: the damage ring is emptied by it, so
	// what follows is only what the change asked for
	wlr_damage_ring_add_whole(&fx.scene_output->damage_ring);
	pixman_region32_t damage;
	pixman_region32_init(&damage);
	if (!render_fixture_frame_damage(&fx, &damage)) {
		fprintf(stderr, "warp damage: no first frame\n");
		return 1;
	}
	pixman_region32_fini(&damage);

	// A throw, in the steps a compositor takes: the model moves, the nodes are
	// refreshed (which is the damage they ask for), the frame is drawn
	wlr_fx_warp_move(model, WINDOW / 2.0 - 40, WINDOW / 2.0 - 30);
	for (int i = 0; i < 6; i++) {
		wlr_fx_warp_step(model, 16);
		wlr_scene_rect_warp_refresh(frame);
		wlr_scene_rect_warp_refresh(window);
		wlr_scene_rect_warp_refresh(bar);
		wlr_damage_ring_add_whole(&fx.scene_output->damage_ring);
		pixman_region32_t step;
		pixman_region32_init(&step);
		if (!render_fixture_frame_damage(&fx, &step)) {
			fprintf(stderr, "warp damage: no step frame\n");
			return 1;
		}
		pixman_region32_fini(&step);
	}

	// Mid-throw: the deformed window has to be all there, and the only way to
	// know what "all there" is, is to draw it whole
	wlr_fx_warp_step(model, 16);
	wlr_scene_rect_warp_refresh(frame);
	wlr_scene_rect_warp_refresh(window);
	wlr_scene_rect_warp_refresh(bar);
	pixman_region32_t partial_damage;
	pixman_region32_init(&partial_damage);
	if (!render_fixture_frame_damage(&fx, &partial_damage)) {
		fprintf(stderr, "warp damage: no partial frame\n");
		return 1;
	}
	uint32_t *partial = render_fixture_read(&fx);
	if (partial == NULL) {
		fprintf(stderr, "warp damage: no partial readback\n");
		return 1;
	}

	wlr_damage_ring_add_whole(&fx.scene_output->damage_ring);
	if (!render_fixture_frame_damage(&fx, &partial_damage)) {
		fprintf(stderr, "warp damage: no whole frame\n");
		return 1;
	}
	uint32_t *whole = render_fixture_read(&fx);
	if (whole == NULL) {
		fprintf(stderr, "warp damage: no whole readback\n");
		return 1;
	}
	pixman_region32_fini(&partial_damage);

	int x = -1, y = -1;
	int diff = difference(partial, whole, &x, &y);
	printf("warp damage: mid-throw, %d pixels drawn by the frame the damage "
		"did not ask for", diff);
	if (diff > 0) {
		printf(" (first at %d,%d)", x, y);
	}
	printf("\n");
	expect("the frame the damage asked for is not the whole picture", diff == 0);

	free(partial);
	free(whole);
	wlr_scene_rect_set_warp(frame, NULL, 0, 0);
	wlr_scene_rect_set_warp(window, NULL, 0, 0);
	wlr_scene_rect_set_warp(bar, NULL, 0, 0);
	wlr_damage_ring_add_whole(&fx.scene_output->damage_ring);
	pixman_region32_t settle;
	pixman_region32_init(&settle);
	if (!render_fixture_frame_damage(&fx, &settle)) {
		fprintf(stderr, "warp damage: no settle frame\n");
		return 1;
	}
	uint32_t *settled_partial = render_fixture_read(&fx);
	wlr_damage_ring_add_whole(&fx.scene_output->damage_ring);
	render_fixture_frame_damage(&fx, &settle);
	uint32_t *settled_whole = render_fixture_read(&fx);
	pixman_region32_fini(&settle);
	if (settled_partial == NULL || settled_whole == NULL) {
		fprintf(stderr, "warp damage: no settle readback\n");
		return 1;
	}
	diff = difference(settled_partial, settled_whole, &x, &y);
	printf("warp damage: after the model is dropped, %d pixels left over\n", diff);
	expect("dropping the model left the deformation on the screen", diff == 0);
	free(settled_partial);
	free(settled_whole);

	wlr_fx_warp_destroy(model);
	render_fixture_fini(&fx);
	return checks_ok ? 0 : 1;
}
