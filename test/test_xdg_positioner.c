/*
 * Unit tests for the xdg-positioner unconstraining.
 *
 * dwl calls wlr_xdg_positioner_rules_unconstrain_box() on every commit of an
 * open popup, so a menu that no longer fits the output is flushed back inside
 * by these rules. They are pure arithmetic (no surfaces, no client), but every
 * case is a real menu placement:
 *
 *  - a menu opened at the bottom edge flips above its anchor,
 *  - a menu opened past the right edge slides back,
 *  - a menu that is clipped by the output is resized,
 *  - flipping is only applied when it actually helps.
 */

#include <assert.h>
#include <stdio.h>
#include <wlr/types/wlr_xdg_shell.h>

static struct wlr_xdg_positioner_rules anchor_rules(struct wlr_box anchor_rect,
		enum xdg_positioner_anchor anchor,
		enum xdg_positioner_gravity gravity,
		int width, int height) {
	return (struct wlr_xdg_positioner_rules) {
		.anchor_rect = anchor_rect,
		.anchor = anchor,
		.gravity = gravity,
		.size = { .width = width, .height = height },
	};
}

static void assert_box_eq(struct wlr_box got, struct wlr_box expected) {
	if (got.x != expected.x || got.y != expected.y ||
			got.width != expected.width || got.height != expected.height) {
		fprintf(stderr, "expected (%d, %d) %dx%d, got (%d, %d) %dx%d\n",
			expected.x, expected.y, expected.width, expected.height,
			got.x, got.y, got.width, got.height);
		assert(false);
	}
}

static struct wlr_box unconstrained(const struct wlr_xdg_positioner_rules *rules,
		struct wlr_box constraint) {
	struct wlr_box box;
	wlr_xdg_positioner_rules_get_geometry(rules, &box);
	wlr_xdg_positioner_rules_unconstrain_box(rules, &constraint, &box);
	return box;
}

static void test_positioner_geometry(void) {
	struct wlr_xdg_positioner_rules rules = anchor_rules(
		(struct wlr_box){ .x = 10, .y = 20, .width = 100, .height = 40 },
		XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT,
		XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT, 50, 60);

	// The box starts at the anchor rect's bottom-right corner and grows away
	// from it, the offset being added on top
	struct wlr_box box;
	wlr_xdg_positioner_rules_get_geometry(&rules, &box);
	assert_box_eq(box, (struct wlr_box){ .x = 110, .y = 60, .width = 50, .height = 60 });
}

static void test_unconstrain_fits(void) {
	struct wlr_xdg_positioner_rules rules = anchor_rules(
		(struct wlr_box){ .x = 10, .y = 20, .width = 100, .height = 40 },
		XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT,
		XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT, 50, 60);

	// A menu that already fits must not move, whatever the adjustment flags
	// are: the client's own placement wins
	rules.constraint_adjustment = XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X |
		XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y |
		XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X |
		XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y |
		XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_X |
		XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_Y;

	assert_box_eq(unconstrained(&rules,
		(struct wlr_box){ .x = 0, .y = 0, .width = 1280, .height = 720 }),
		(struct wlr_box){ .x = 110, .y = 60, .width = 50, .height = 60 });
}

static void test_unconstrain_flip(void) {
	// Anchor near the bottom edge, box growing below it: it overflows the
	// output, so it flips above the anchor (the same height, on the other side)
	struct wlr_xdg_positioner_rules rules = anchor_rules(
		(struct wlr_box){ .x = 10, .y = 90, .width = 100, .height = 20 },
		XDG_POSITIONER_ANCHOR_TOP_LEFT,
		XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT, 50, 60);
	rules.constraint_adjustment = XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y;

	assert_box_eq(unconstrained(&rules,
		(struct wlr_box){ .x = 0, .y = 0, .width = 1280, .height = 120 }),
		(struct wlr_box){ .x = 10, .y = 50, .width = 50, .height = 60 });
}

static void test_unconstrain_flip_only_when_it_helps(void) {
	// On the right edge the mirrored position would stick out on the left,
	// so the flip is rejected and the box stays where the client put it
	struct wlr_xdg_positioner_rules rules = anchor_rules(
		(struct wlr_box){ .x = 10, .y = 20, .width = 100, .height = 40 },
		XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT,
		XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT, 50, 60);
	rules.constraint_adjustment = XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X |
		XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y;

	assert_box_eq(unconstrained(&rules,
		(struct wlr_box){ .x = 0, .y = 0, .width = 130, .height = 100 }),
		(struct wlr_box){ .x = 110, .y = 60, .width = 50, .height = 60 });
}

static void test_unconstrain_slide(void) {
	// A wide menu anchored at the right edge: sliding it back by the overflow
	// is cheaper than flipping it to the other side
	struct wlr_xdg_positioner_rules rules = anchor_rules(
		(struct wlr_box){ .x = 700, .y = 10, .width = 100, .height = 20 },
		XDG_POSITIONER_ANCHOR_TOP_RIGHT,
		XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT, 300, 60);
	rules.constraint_adjustment = XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X;

	assert_box_eq(unconstrained(&rules,
		(struct wlr_box){ .x = 0, .y = 0, .width = 1000, .height = 720 }),
		(struct wlr_box){ .x = 700, .y = 10, .width = 300, .height = 60 });
}

static void test_unconstrain_resize(void) {
	// The box would start outside the output; without slide or flip the only
	// way to satisfy the constraint is to clip it to the output
	struct wlr_xdg_positioner_rules rules = anchor_rules(
		(struct wlr_box){ .x = 10, .y = 20, .width = 100, .height = 40 },
		XDG_POSITIONER_ANCHOR_TOP_LEFT,
		XDG_POSITIONER_GRAVITY_TOP_LEFT, 50, 60);
	rules.constraint_adjustment = XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_X |
		XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_Y;

	assert_box_eq(unconstrained(&rules,
		(struct wlr_box){ .x = 0, .y = 0, .width = 1000, .height = 720 }),
		(struct wlr_box){ .x = 0, .y = 0, .width = 10, .height = 20 });
}

static void test_unconstrain_without_adjustment(void) {
	// Nothing allowed: the box is left exactly as the positioner placed it,
	// even though it overflows (the client asked for that)
	struct wlr_xdg_positioner_rules rules = anchor_rules(
		(struct wlr_box){ .x = 10, .y = 90, .width = 100, .height = 20 },
		XDG_POSITIONER_ANCHOR_TOP_LEFT,
		XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT, 50, 60);

	assert_box_eq(unconstrained(&rules,
		(struct wlr_box){ .x = 0, .y = 0, .width = 1280, .height = 120 }),
		(struct wlr_box){ .x = 10, .y = 90, .width = 50, .height = 60 });
}

int main(void) {
	test_positioner_geometry();
	test_unconstrain_fits();
	test_unconstrain_flip();
	test_unconstrain_flip_only_when_it_helps();
	test_unconstrain_slide();
	test_unconstrain_resize();
	test_unconstrain_without_adjustment();
	return 0;
}
