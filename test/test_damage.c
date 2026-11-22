/*
 * The damage a frame asks for — the one thing the pixel tests cannot see:
 * `dump`-style captures damage the whole output first, so they always show a
 * complete frame and say nothing about what a change invalidated.
 *
 * Here the fixture drives the frame itself (build the output state from the
 * scene, then commit it) and the scene's answer is the region it wants
 * re-rendered. Three properties, each with the mutation that breaks it:
 *
 * - a change is confined to the boxes it touched. Damaging everything would
 *   still look correct, which is why only an assertion on the region catches it,
 *   and it is what would cost a full redraw on every keystroke;
 * - a node hanging over the edge of the output invalidates the visible part of
 *   its box, clipped — never coordinates outside the output, which a backend
 *   would reject or draw into someone else's memory;
 * - a frame with nothing changed asks for nothing, which is also what makes the
 *   other two measurable.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include <pixman.h>
#include <wlr/types/wlr_scene.h>

#include "render_fixture.h"

#define SIZE 64

static const float BLUE[4] = {0.0f, 0.0f, 1.0f, 1.0f};
static const float WHITE[4] = {1.0f, 1.0f, 1.0f, 1.0f};

static bool damage_has(const pixman_region32_t *damage, int x, int y) {
	return pixman_region32_contains_point(damage, x, y, NULL);
}

static bool damage_is(const pixman_region32_t *damage, int x, int y,
		int width, int height) {
	pixman_region32_t want;
	pixman_region32_init_rect(&want, x, y, width, height);
	bool equal = pixman_region32_equal(damage, &want);
	pixman_region32_fini(&want);
	return equal;
}

static void damage_print(const char *name, const char *what,
		const pixman_region32_t *damage) {
	pixman_box32_t box = *pixman_region32_extents(
		(pixman_region32_t *)damage);
	fprintf(stderr, "damage: %s: %s (damage is %dx%d+%d+%d)\n", name, what,
		box.x2 - box.x1, box.y2 - box.y1, box.x1, box.y1);
}

/* A frame with the whole output painted, so a region that is not redrawn still
 * has content in it. */
static bool init_fixture(struct render_fixture *fx) {
	if (!render_fixture_init(fx, SIZE, SIZE)) {
		fprintf(stderr, "damage: no renderer available\n");
		return false;
	}
	wlr_scene_rect_create(&fx->scene->tree, SIZE, SIZE, BLUE);
	return true;
}

/* A change is confined to the old and the new box of what changed. */
static bool test_damage_confinement(void) {
	struct render_fixture fx;
	if (!init_fixture(&fx)) {
		return false;
	}

	struct wlr_scene_rect *node = wlr_scene_rect_create(&fx.scene->tree, 8, 8,
		WHITE);
	assert(node != NULL);
	wlr_scene_node_set_position(&node->node, 4, 4);

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	// The first frame paints everything: it consumes the damage of the setup
	assert(render_fixture_frame_damage(&fx, &damage));

	bool ok = true;

	// One small node moves: its old box and its new one, nothing else
	wlr_scene_node_set_position(&node->node, 44, 44);
	if (!render_fixture_frame_damage(&fx, &damage)) {
		fprintf(stderr, "damage_confinement: the frame did not commit\n");
		ok = false;
	} else {
		if (!damage_has(&damage, 5, 5)) {
			damage_print("damage_confinement", "the old position was not "
				"damaged", &damage);
			ok = false;
		}
		if (!damage_has(&damage, 45, 45)) {
			damage_print("damage_confinement", "the new position was not "
				"damaged", &damage);
			ok = false;
		}
		if (damage_has(&damage, 30, 30)) {
			damage_print("damage_confinement", "a point the node never "
				"touched was damaged anyway", &damage);
			ok = false;
		}
		if (damage_has(&damage, 60, 60)) {
			damage_print("damage_confinement", "the far corner was damaged",
				&damage);
			ok = false;
		}
	}

	pixman_region32_fini(&damage);
	render_fixture_fini(&fx);
	return ok;
}

/* A node that hangs over the edge of the output invalidates the visible part of
 * its box, and nothing outside the output. */
static bool test_whole_box_invalidation(void) {
	struct render_fixture fx;
	if (!init_fixture(&fx)) {
		return false;
	}

	// 32x32 with its top-left corner 16 px outside: the visible part is the
	// 16x16 square in the corner
	struct wlr_scene_rect *node = wlr_scene_rect_create(&fx.scene->tree, 32, 32,
		WHITE);
	assert(node != NULL);
	wlr_scene_node_set_position(&node->node, -16, -16);

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	assert(render_fixture_frame_damage(&fx, &damage));

	bool ok = true;

	// It grows to a 64x64 box at the same place: the whole visible part of it,
	// clipped by the output, is the damage — no negative coordinates
	wlr_scene_rect_set_size(node, 64, 64);
	if (!render_fixture_frame_damage(&fx, &damage)) {
		fprintf(stderr, "whole_box_invalidation: the frame did not commit\n");
		ok = false;
	} else if (!damage_is(&damage, 0, 0, 48, 48)) {
		damage_print("whole_box_invalidation", "the damage is not the "
			"visible box (-16,-16 to 48,48 clipped to the output)",
			&damage);
		ok = false;
	}

	pixman_region32_fini(&damage);
	render_fixture_fini(&fx);
	return ok;
}

/* A frame with nothing changed asks for nothing — and a later change is still
 * reported, so the answer is not "always empty". */
static bool test_no_damage_without_change(void) {
	struct render_fixture fx;
	if (!init_fixture(&fx)) {
		return false;
	}

	struct wlr_scene_rect *node = wlr_scene_rect_create(&fx.scene->tree, 8, 8,
		WHITE);
	assert(node != NULL);
	wlr_scene_node_set_position(&node->node, 4, 4);

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	assert(render_fixture_frame_damage(&fx, &damage));

	bool ok = true;

	if (!render_fixture_frame_damage(&fx, &damage)) {
		fprintf(stderr, "no_damage_without_change: the frame did not "
			"commit\n");
		ok = false;
	} else if (!pixman_region32_empty(&damage)) {
		damage_print("no_damage_without_change", "the second frame of an "
			"unchanged scene asked for damage", &damage);
		ok = false;
	}

	wlr_scene_node_set_position(&node->node, 40, 40);
	if (!render_fixture_frame_damage(&fx, &damage)) {
		fprintf(stderr, "no_damage_without_change: the frame did not "
			"commit\n");
		ok = false;
	} else if (pixman_region32_empty(&damage)) {
		fprintf(stderr, "no_damage_without_change: a change after a frame "
			"with no damage was not reported\n");
		ok = false;
	}

	pixman_region32_fini(&damage);
	render_fixture_fini(&fx);
	return ok;
}

/* Damage that touches something opaque above the cached backdrop is not a change
 * to the backdrop. The holes of the cache's visible region are the nodes drawn
 * over it, and taking the sampling ring around that region made every redraw
 * next to a window border look like a change around the whole cache: the frame
 * then re-blurred the cache's entire area instead of the part that moved. */
static bool test_cached_backdrop_damage(void) {
	struct render_fixture fx;
	if (!init_fixture(&fx)) {
		return false;
	}
	wlr_scene_set_blur_data(fx.scene, 3, 5, 0.0f, 1.0f, 1.0f, 1.0f);

	// A cached backdrop over the whole output, with a solid node above it: a
	// window border, i.e. a hole in the cache's visible region
	struct wlr_scene_optimized_blur *cache =
		wlr_scene_optimized_blur_create(&fx.scene->tree, SIZE, SIZE);
	assert(cache != NULL);
	struct wlr_scene_rect *border = wlr_scene_rect_create(&fx.scene->tree,
		8, 8, WHITE);
	assert(border != NULL);
	wlr_scene_node_set_position(&border->node, 32, 32);

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	// The first frame fills the cache, and the setup damage has to drain from
	// every buffer of the swapchain before a frame says anything about what it
	// changed: frames of an unchanged scene ask for nothing
	for (int i = 0; i < 4; i++) {
		assert(render_fixture_frame_damage(&fx, &damage));
	}

	bool ok = true;

	// A redraw that overlaps the border but also covers pixels the cache does
	// show: the border is opaque, so the cache's visible region has a hole
	// exactly there, and only the pixels of the cache that are in this damage
	// are re-rendered
	pixman_region32_t redraw;
	pixman_region32_init_rect(&redraw, 16, 16, 32, 32);
	wlr_scene_output_damage(fx.scene_output, &redraw);
	pixman_region32_fini(&redraw);

	if (!render_fixture_frame_damage(&fx, &damage)) {
		fprintf(stderr, "cached_backdrop_damage: the frame did not commit\n");
		ok = false;
	} else {
		if (!damage_has(&damage, 33, 33)) {
			damage_print("cached_backdrop_damage", "the redraw was not "
				"reported", &damage);
			ok = false;
		}
		if (damage_has(&damage, 8, 8) || damage_has(&damage, 60, 60)) {
			damage_print("cached_backdrop_damage", "the whole cached "
				"backdrop was re-drawn for a change next to a hole in "
				"it", &damage);
			ok = false;
		}
	}

	pixman_region32_fini(&damage);
	render_fixture_fini(&fx);
	return ok;
}

/* A gradient that changes only its colours is a change. The rect keeps the
 * stops in a buffer of its own, and a call that writes the new ones into it
 * before asking whether anything moved compares the new colours with
 * themselves: no damage is asked for, and the screen keeps the gradient it was
 * painted with while a full frame would show the new one. */
static bool test_gradient_damage(void) {
	struct render_fixture fx;
	if (!init_fixture(&fx)) {
		return false;
	}

	struct wlr_scene_rect *node = wlr_scene_rect_create(&fx.scene->tree, 16, 16,
		WHITE);
	assert(node != NULL);
	wlr_scene_node_set_position(&node->node, 24, 24);

	float colors[8] = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f};
	struct fx_gradient gradient = {
		.kind = FX_GRADIENT_LINEAR,
		.angle = 90,
		.range = { .x = 0, .y = 0, .width = 16, .height = 16 },
		.origin = { 0.5f, 0.5f },
		.blend = true,
		.colors_size = 2,
		.colors = colors,
	};
	wlr_scene_rect_set_gradient(node, &gradient);

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	assert(render_fixture_frame_damage(&fx, &damage));

	bool ok = true;

	// The same gradient, other colours: the angle, the range and the kind stay
	colors[0] = 0.0f;
	colors[1] = 1.0f;
	colors[2] = 0.0f;
	wlr_scene_rect_set_gradient(node, &gradient);
	if (!render_fixture_frame_damage(&fx, &damage)) {
		fprintf(stderr, "gradient_damage: the frame did not commit\n");
		ok = false;
	} else if (!damage_has(&damage, 30, 30)) {
		damage_print("gradient_damage", "a gradient that changed its "
			"colours was not damaged", &damage);
		ok = false;
	}

	pixman_region32_fini(&damage);
	render_fixture_fini(&fx);
	return ok;
}

int main(void) {
	bool ok = true;
	ok = test_damage_confinement() && ok;
	ok = test_whole_box_invalidation() && ok;
	ok = test_no_damage_without_change() && ok;
	ok = test_cached_backdrop_damage() && ok;
	ok = test_gradient_damage() && ok;

	if (!ok) {
		fprintf(stderr, "damage: FAILED\n");
		return 1;
	}

	printf("damage: a frame asks for the boxes that changed, clipped\n");
	return 0;
}
