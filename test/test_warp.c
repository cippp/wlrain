/*
 * The warp model without a renderer: the patch at rest is the window's box, a
 * grab deforms it, and letting go settles it back. No clock: the test passes the
 * interval, which is the whole reason the step takes one.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "wlr/types/fx/warp.h"

#define WIDTH 100
#define HEIGHT 60

static int failures;

#define CHECK(condition, ...) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
			fprintf(stderr, __VA_ARGS__); \
			fprintf(stderr, "\n"); \
			failures++; \
		} \
	} while (0)

static bool near(double got, double want) {
	return fabs(got - want) <= 0.5;
}

static void check_point(struct wlr_fx_warp *warp, float u, float v, double want_x,
		double want_y) {
	double x, y;
	wlr_fx_warp_evaluate(warp, u, v, &x, &y);
	CHECK(near(x, want_x) && near(y, want_y),
		"patch at %.1f,%.1f is %.2f,%.2f, expected %.2f,%.2f", u, v, x, y,
		want_x, want_y);
}

/* The patch is the box: the four corners and the middle, on a window that is
 * not being touched */
static void test_at_rest(void) {
	struct wlr_fx_warp *warp = wlr_fx_warp_create(10, 20, WIDTH, HEIGHT);
	CHECK(warp != NULL, "the model is NULL");
	if (warp == NULL) {
		return;
	}

	check_point(warp, 0, 0, 10, 20);
	check_point(warp, 1, 0, 10 + WIDTH, 20);
	check_point(warp, 0, 1, 10, 20 + HEIGHT);
	check_point(warp, 1, 1, 10 + WIDTH, 20 + HEIGHT);
	check_point(warp, 0.5, 0.5, 10 + WIDTH / 2.0, 20 + HEIGHT / 2.0);

	struct wlr_box bounds = wlr_fx_warp_bounds(warp);
	CHECK(bounds.x == 10 && bounds.y == 20, "bounds start at %d,%d",
		bounds.x, bounds.y);
	CHECK(bounds.width == WIDTH + 1 && bounds.height == HEIGHT + 1,
		"bounds are %dx%d, the box is %dx%d", bounds.width, bounds.height,
		WIDTH, HEIGHT);

	CHECK(!wlr_fx_warp_is_active(warp), "a model at rest says it is moving");
	CHECK(!wlr_fx_warp_step(warp, 16), "a model at rest steps");

	wlr_fx_warp_destroy(warp);
}

/* The layout moved the window: the patch is the new box at once, and nothing
 * wobbles because nothing was grabbed */
static void test_set_geometry(void) {
	struct wlr_fx_warp *warp = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	CHECK(warp != NULL, "the model is NULL");
	if (warp == NULL) {
		return;
	}
	wlr_fx_warp_set_geometry(warp, 200, 100, 50, 40);

	check_point(warp, 0, 0, 200, 100);
	check_point(warp, 1, 1, 250, 140);
	CHECK(!wlr_fx_warp_is_active(warp),
		"a window that was moved by the layout is wobbling");
	wlr_fx_warp_destroy(warp);
}

/* A grab in the middle, dragged 40 px to the right: the patch follows, and it
 * is wider than the box while it is being dragged */
static void test_grab_and_drag(void) {
	struct wlr_fx_warp *warp = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	CHECK(warp != NULL, "the model is NULL");
	if (warp == NULL) {
		return;
	}

	wlr_fx_warp_grab(warp, WIDTH / 2.0, HEIGHT / 2.0);
	CHECK(wlr_fx_warp_is_active(warp), "a grabbed model is not active");
	wlr_fx_warp_move(warp, WIDTH / 2.0 + 40, HEIGHT / 2.0);

	double x, y;
	wlr_fx_warp_evaluate(warp, 0.5, 0.5, &x, &y);
	// The patch follows the point the pointer has, and the point is one of the
	// sixteen control points: the middle of the patch moves by a fraction of the
	// drag, which is the smoothing the Bezier is for
	CHECK(x > WIDTH / 2.0 + 4, "the middle followed the pointer to %.1f", x);

	struct wlr_box bounds = wlr_fx_warp_bounds(warp);
	CHECK(bounds.x <= 0 && bounds.y <= 0 && bounds.x + bounds.width >= WIDTH
		&& bounds.y + bounds.height >= HEIGHT,
		"bounds %d,%d %dx%d do not hold the window's box", bounds.x,
		bounds.y, bounds.width, bounds.height);

	// Letting go and running the clock: the springs pull the patch back to the
	// box, and the model says when it has stopped
	wlr_fx_warp_release(warp);
	int frames = 0;
	while (wlr_fx_warp_step(warp, 16) && frames < 600) {
		frames++;
	}
	CHECK(frames < 600, "the model never settled (600 frames at 16 ms)");
	CHECK(!wlr_fx_warp_is_active(warp), "the settled model still says moving");

	check_point(warp, 0, 0, 0, 0);
	check_point(warp, 1, 1, WIDTH, HEIGHT);
	check_point(warp, 0.5, 0.5, WIDTH / 2.0, HEIGHT / 2.0);

	wlr_fx_warp_destroy(warp);
}

/* A kick with no drag: the window was given another place, or it arrived */
static void test_disturb(void) {
	struct wlr_fx_warp *warp = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	CHECK(warp != NULL, "the model is NULL");
	if (warp == NULL) {
		return;
	}
	wlr_fx_warp_disturb(warp);
	CHECK(wlr_fx_warp_is_active(warp), "a kick did not start the springs");

	// The next frames bring it back; the kick is small enough that the box does
	// not have to grow for it (a few tenths of a pixel per point)
	wlr_fx_warp_step(warp, 16);
	CHECK(wlr_fx_warp_is_active(warp), "the kick was over in one tick");

	int frames = 0;
	while (wlr_fx_warp_step(warp, 16) && frames < 600) {
		frames++;
	}
	CHECK(frames < 600, "the kick never settled");
	check_point(warp, 0.5, 0.5, WIDTH / 2.0, HEIGHT / 2.0);
	wlr_fx_warp_destroy(warp);
}

/* The clock is the caller's: two 8 ms frames are not one 16 ms frame's worth of
 * springs per frame, but the same animation over the same wall time */
static void test_clock(void) {
	struct wlr_fx_warp *short_frames = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	struct wlr_fx_warp *long_frames = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	CHECK(short_frames != NULL && long_frames != NULL, "a model is NULL");
	if (short_frames == NULL || long_frames == NULL) {
		wlr_fx_warp_destroy(short_frames);
		wlr_fx_warp_destroy(long_frames);
		return;
	}

	wlr_fx_warp_disturb(short_frames);
	wlr_fx_warp_disturb(long_frames);
	for (int i = 0; i < 30; i++) {
		wlr_fx_warp_step(short_frames, 8);
	}
	for (int i = 0; i < 15; i++) {
		wlr_fx_warp_step(long_frames, 16);
	}

	double sx, sy, lx, ly;
	wlr_fx_warp_evaluate(short_frames, 0.5, 0.5, &sx, &sy);
	wlr_fx_warp_evaluate(long_frames, 0.5, 0.5, &lx, &ly);
	CHECK(fabs(sx - lx) < 1.0 && fabs(sy - ly) < 1.0,
		"240 ms of 8 ms frames is not 240 ms of 16 ms frames: %.2f,%.2f vs "
		"%.2f,%.2f", sx, sy, lx, ly);

	wlr_fx_warp_destroy(short_frames);
	wlr_fx_warp_destroy(long_frames);
}

/* The springs are config: out of range is the nearest end, not a division by
 * something that stops the model */
static void test_springs(void) {
	struct wlr_fx_warp *warp = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	CHECK(warp != NULL, "the model is NULL");
	if (warp == NULL) {
		return;
	}
	wlr_fx_warp_set_springs(warp, -1, -1);
	wlr_fx_warp_disturb(warp);
	int frames = 0;
	while (wlr_fx_warp_step(warp, 16) && frames < 600) {
		frames++;
	}
	CHECK(frames < 600, "the default springs never settle");
	check_point(warp, 0.5, 0.5, WIDTH / 2.0, HEIGHT / 2.0);
	wlr_fx_warp_destroy(warp);
}

int main(void) {
	test_at_rest();
	test_set_geometry();
	test_grab_and_drag();
	test_disturb();
	test_clock();
	test_springs();

	if (failures > 0) {
		fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}
	printf("warp: the patch is the box, a grab deforms it, the springs settle "
		"it\n");
	return 0;
}
