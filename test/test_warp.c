/*
 * The warp model without a renderer: the patch at rest is the window's box, a
 * grab deforms it, and letting go settles it back. No clock: the test passes the
 * interval, which is the whole reason the step takes one.
 *
 * The patch is allowed to leave the box while it is deformed, and it has to be:
 * that overhang is the trail the window is seen wobbling with (`wet-wm/test/
 * warp.py` fails without it). Clamping the positions into the box — the "keep the
 * contour put" answer to the stretched edge cells — was tried and rejected for
 * exactly this reason: it turns the wobble into a squash.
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

/* The window is dragged by the pointer: the box goes with the pointer from the
 * first pixel, and the grid is what trails. The point the pointer holds is not
 * one of the trailing ones — before `wlr_fx_warp_shift()`, `wet` left the
 * anchor on the screen point of the press, and the window did not move at all
 * until the drag had gone its amplitude (`resist.mkv`, 64 px at warp = 64) */
static void test_shift_follow(void) {
	struct wlr_fx_warp *warp = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	CHECK(warp != NULL, "the model is NULL");
	if (warp == NULL) {
		return;
	}

	// A grab on the top-left corner (the point at 0,0 is a control point, so
	// the patch is read there exactly); the pointer stays on that pixel of
	// the window while the box moves 12 px to the right
	wlr_fx_warp_grab(warp, 0, 0);
	wlr_fx_warp_shift(warp, 12, 0);
	wlr_fx_warp_move(warp, 0, 0);

	// The grabbed point is under the pointer; the far side trails by the whole
	// distance on the frame of the motion
	check_point(warp, 0, 0, 0, 0);
	check_point(warp, 1, 0, WIDTH - 12, 0);
	CHECK(wlr_fx_warp_is_active(warp), "a shifted model says it is at rest");

	// 2 s of frames: the springs have pulled the grid after the box, and the
	// grabbed point has not left the pointer while they did
	for (int i = 0; i < 125; i++) {
		wlr_fx_warp_step(warp, 16);
	}
	check_point(warp, 1, 0, WIDTH, 0);
	check_point(warp, 1, 1, WIDTH, HEIGHT);
	check_point(warp, 0, 0, 0, 0);

	// Letting go: the pointer's point is already where it belongs, so the
	// release has nothing to travel and the model stops
	wlr_fx_warp_release(warp);
	for (int i = 0; i < 5; i++) {
		wlr_fx_warp_step(warp, 16);
	}
	CHECK(!wlr_fx_warp_is_active(warp),
		"a released model at its box still says moving");
	check_point(warp, 1, 1, WIDTH, HEIGHT);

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
	wlr_fx_warp_set_move(warp, -1);
	wlr_fx_warp_disturb(warp);
	int frames = 0;
	while (wlr_fx_warp_step(warp, 16) && frames < 600) {
		frames++;
	}
	CHECK(frames < 600, "the default springs never settle");
	check_point(warp, 0.5, 0.5, WIDTH / 2.0, HEIGHT / 2.0);
	wlr_fx_warp_destroy(warp);
}

/* The movement factor scales how far the grid travels for its velocity on a
 * tick: twice the factor moves the packed grid twice as far in one tick, and
 * out of range keeps the value it had */
static void test_move_factor(void) {
	struct wlr_fx_warp *slow = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	struct wlr_fx_warp *fast = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	CHECK(slow != NULL && fast != NULL, "a model is NULL");
	if (slow == NULL || fast == NULL) {
		wlr_fx_warp_destroy(slow);
		wlr_fx_warp_destroy(fast);
		return;
	}
	wlr_fx_warp_set_move(slow, 0.5);
	wlr_fx_warp_set_move(fast, 2.0);
	wlr_fx_warp_set_move(fast, -1);
	wlr_fx_warp_disturb(slow);
	wlr_fx_warp_disturb(fast);
	wlr_fx_warp_step(slow, 16);
	wlr_fx_warp_step(fast, 16);
	double sx, sy, fx, fy;
	wlr_fx_warp_evaluate(slow, 0.5, 0.5, &sx, &sy);
	wlr_fx_warp_evaluate(fast, 0.5, 0.5, &fx, &fy);
	double slow_move = fabs(sx - WIDTH / 2.0) + fabs(sy - HEIGHT / 2.0);
	double fast_move = fabs(fx - WIDTH / 2.0) + fabs(fy - HEIGHT / 2.0);
	CHECK(fast_move > slow_move * 1.5,
		"move 2.0 travelled %.2f, move 0.5 travelled %.2f", fast_move,
		slow_move);
	wlr_fx_warp_destroy(slow);
	wlr_fx_warp_destroy(fast);
}

/* The spatial smoothing is the caller's: off by default (the grid the springs
 * alone make), and when on it averages the forces and the velocities with the
 * 3x3 neighbours before each step, like KWin's `heightRingLinearMean`. Measured
 * on the patch's own cells: dragging a corner 120 px in ten frames, the average
 * difference between the deviations of two neighbouring cells is ~8.2 px with
 * smoothing against ~9.5 px without. Both settle, though smoothing takes a
 * little longer (59 ticks against 49); it is not asserted to be faster */
static double patch_roughness(struct wlr_fx_warp *warp, int width, int height) {
	double sum = 0;
	int count = 0;
	for (int j = 0; j < WLR_FX_WARP_GRID; j++) {
		for (int i = 0; i < WLR_FX_WARP_GRID; i++) {
			double u = (double)i / (WLR_FX_WARP_GRID - 1);
			double v = (double)j / (WLR_FX_WARP_GRID - 1);
			double x, y;
			wlr_fx_warp_evaluate(warp, u, v, &x, &y);
			double dev_x = x - width * u, dev_y = y - height * v;
			for (int dir = 0; dir < 2; dir++) {
				double nu = dir ? u : u + 1.0 / (WLR_FX_WARP_GRID - 1);
				double nv = dir ? v + 1.0 / (WLR_FX_WARP_GRID - 1) : v;
				if (nu > 1.0 || nv > 1.0) {
					continue;
				}
				double nx, ny;
				wlr_fx_warp_evaluate(warp, nu, nv, &nx, &ny);
				sum += hypot((nx - width * nu) - dev_x,
					(ny - height * nv) - dev_y);
				count++;
			}
		}
	}
	return count > 0 ? sum / count : 0;
}

static double smoothing_drag(bool smooth, int *settle) {
	struct wlr_fx_warp *warp = wlr_fx_warp_create(0, 0, 300, 200);
	if (warp == NULL) {
		return 0;
	}
	wlr_fx_warp_set_smoothing(warp, smooth);
	wlr_fx_warp_grab(warp, 20, 20);
	double sum = 0;
	for (int frame = 0; frame < 10; frame++) {
		wlr_fx_warp_shift(warp, 12, 0);
		wlr_fx_warp_move(warp, 20, 20);
		wlr_fx_warp_step(warp, 15);
		sum += patch_roughness(warp, 300, 200);
	}
	wlr_fx_warp_release(warp);
	int ticks = 0;
	while (wlr_fx_warp_step(warp, 15) && ticks < 1000) {
		ticks++;
	}
	if (settle != NULL) {
		*settle = ticks;
	}
	// Both settle on the box, within the sub-pixel residual the velocity
	// threshold leaves (a smoothed corner stops at 0.59 px, not 0.13)
	double x, y;
	wlr_fx_warp_evaluate(warp, 0, 0, &x, &y);
	CHECK(fabs(x) < 1 && fabs(y) < 1, "the settled corner is at %.2f,%.2f",
		x, y);
	wlr_fx_warp_evaluate(warp, 1, 1, &x, &y);
	CHECK(fabs(x - 300) < 1 && fabs(y - 200) < 1,
		"the settled far corner is at %.2f,%.2f", x, y);
	wlr_fx_warp_destroy(warp);
	return sum / 10;
}

static void test_smoothing(void) {
	// Default off: a fresh model is the same as one told `false`
	struct wlr_fx_warp *plain = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	struct wlr_fx_warp *explicit_off = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	CHECK(plain != NULL && explicit_off != NULL, "a model is NULL");
	if (plain == NULL || explicit_off == NULL) {
		wlr_fx_warp_destroy(plain);
		wlr_fx_warp_destroy(explicit_off);
		return;
	}
	wlr_fx_warp_set_smoothing(explicit_off, false);
	wlr_fx_warp_grab(plain, 0, 0);
	wlr_fx_warp_grab(explicit_off, 0, 0);
	wlr_fx_warp_shift(plain, 12, 0);
	wlr_fx_warp_shift(explicit_off, 12, 0);
	wlr_fx_warp_move(plain, 0, 0);
	wlr_fx_warp_move(explicit_off, 0, 0);
	wlr_fx_warp_step(plain, 15);
	wlr_fx_warp_step(explicit_off, 15);
	double px, py, ox, oy;
	wlr_fx_warp_evaluate(plain, 0.5, 0.5, &px, &py);
	wlr_fx_warp_evaluate(explicit_off, 0.5, 0.5, &ox, &oy);
	CHECK(fabs(px - ox) < 0.001 && fabs(py - oy) < 0.001,
		"smoothing is not off by default: %.2f,%.2f vs %.2f,%.2f",
		px, py, ox, oy);
	wlr_fx_warp_destroy(plain);
	wlr_fx_warp_destroy(explicit_off);

	int settle_off = 0, settle_on = 0;
	double off = smoothing_drag(false, &settle_off);
	double on = smoothing_drag(true, &settle_on);
	CHECK(off > 0 && on > 0, "the drag gave no roughness");
	CHECK(on < off * 0.9,
		"smoothing did not smooth the cells: %.2f on, %.2f off", on, off);
	CHECK(settle_on > 0 && settle_on < 1000, "smoothing never settled");
	printf("warp: smoothing changed the drag roughness %.2f -> %.2f "
		"(settle %d -> %d ticks)\n", off, on, settle_off, settle_on);
}

/* Letting go is a movement and not a jump: the point the pointer had is the
 * model's ground, and it goes back to the box on a spring of its own. A drag of
 * `warp = 24` px used to be put back in one step — the whole patch jumping by
 * 24 px on the frame the button came up, which is what the eye reads as the
 * animation stopping dead. This holds three things about the way it goes now:
 *
 * - the frame after the release is one frame of the drag's movement, not a jump
 *   (the middle of the patch moves a few pixels, not the whole drag);
 * - the springs overshoot: the patch crosses the box and comes back, which is
 *   the difference between a spring and an exponential decay; and
 * - it is over in a fifth of a second or so, not a second of sloshing. */
static void test_release_spring(void) {
	struct wlr_fx_warp *warp = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	CHECK(warp != NULL, "the model is NULL");
	if (warp == NULL) {
		return;
	}

	// The middle of the window, dragged 24 px the way `wet` drags it and then
	// held still for a moment: that is the frame the button comes up on
	wlr_fx_warp_grab(warp, WIDTH / 2.0, HEIGHT / 2.0);
	wlr_fx_warp_move(warp, WIDTH / 2.0 + 24, HEIGHT / 2.0);
	for (int i = 0; i < 8; i++) {
		wlr_fx_warp_step(warp, 16);
	}

	double before, before_y;
	wlr_fx_warp_evaluate(warp, 0.5, 0.5, &before, &before_y);
	wlr_fx_warp_release(warp);

	double after, after_y;
	wlr_fx_warp_evaluate(warp, 0.5, 0.5, &after, &after_y);
	CHECK(fabs(after - before) < 0.01,
		"the release itself moved the patch by %.2f px", after - before);

	CHECK(wlr_fx_warp_step(warp, 16),
		"the model says it has stopped on the frame after the release");
	wlr_fx_warp_evaluate(warp, 0.5, 0.5, &after, &after_y);
	CHECK(fabs(after - before) < 6,
		"the frame after the release jumped %.2f px", after - before);

	// The way back, frame by frame: the offset of the middle from the box's
	// middle, which is positive while the patch is still out to the right
	double centre = WIDTH / 2.0;
	int within = -1;
	double worst = 0, overshoot = 0;
	int frames = 1;
	double last = after;
	while (wlr_fx_warp_step(warp, 16) && frames < 600) {
		wlr_fx_warp_evaluate(warp, 0.5, 0.5, &after, &after_y);
		double offset = after - centre;
		if (offset < overshoot) {
			overshoot = offset;
		}
		if (fabs(after - last) > worst) {
			worst = fabs(after - last);
		}
		if (within < 0 && fabs(offset) < 1.0 && fabs(after - last) < 1.0) {
			within = frames;
		}
		last = after;
		frames++;
	}

	CHECK(frames < 600, "the release never settled (600 frames at 16 ms)");
	// The visible part is over sooner than the last half-pixel of sway: what the
	// eye reads as "settled" is the patch within a pixel of its box, and the
	// tail after that is under a pixel of movement
	CHECK(frames < 60, "the release took %d frames at 16 ms", frames);
	// A spring crosses its rest position; a decay does not. Half a pixel of it
	// is enough to see, and the number is small enough to be a wobble
	CHECK(overshoot < -0.5, "the patch never went past the box: %.2f px",
		overshoot);
	CHECK(worst < 6, "a frame of the way back moved %.2f px", worst);
	CHECK(within >= 0 && within < 30,
		"the patch was still more than a pixel off its box after %d frames",
		within);
	check_point(warp, 0.5, 0.5, centre, HEIGHT / 2.0);
	check_point(warp, 0, 0, 0, 0);
	check_point(warp, 1, 1, WIDTH, HEIGHT);

	wlr_fx_warp_destroy(warp);
}

/* How far the mesh's cells are from the patch they approximate: a cubic patch is
 * sampled at the corners of a cell and drawn as two flat triangles, and the
 * question WARP_MESH_CELLS answers is how many cells that takes before the
 * straight line between them is indistinguishable from the curve. The deviation
 * is the patch's own, measured in pixels, at the rest position of the cell's
 * centre — the worst place in a cell */
static double mesh_deviation(struct wlr_fx_warp *warp, int cells) {
	double worst = 0;
	for (int j = 0; j < cells; j++) {
		for (int i = 0; i < cells; i++) {
			double u0 = (double)i / cells, u1 = (double)(i + 1) / cells;
			double v0 = (double)j / cells, v1 = (double)(j + 1) / cells;
			double x00, y00, x10, y10, x01, y01, x11, y11, x, y;
			wlr_fx_warp_evaluate(warp, u0, v0, &x00, &y00);
			wlr_fx_warp_evaluate(warp, u1, v0, &x10, &y10);
			wlr_fx_warp_evaluate(warp, u0, v1, &x01, &y01);
			wlr_fx_warp_evaluate(warp, u1, v1, &x11, &y11);
			// The two triangles meet on the diagonal from (u0,v1) to (u1,v0)
			for (int s = 1; s < 4; s++) {
				for (int t = 1; t < 4; t++) {
					double su = (double)s / 4, sv = (double)t / 4;
					wlr_fx_warp_evaluate(warp, u0 + su * (u1 - u0),
						v0 + sv * (v1 - v0), &x, &y);
					// Barycentric on the triangle that holds (su, sv): the
					// one with su + sv <= 1 has (u0,v0), (u1,v0), (u0,v1)
					double px, py;
					if (su + sv <= 1) {
						px = x00 + su * (x10 - x00) + sv * (x01 - x00);
						py = y00 + su * (y10 - y00) + sv * (y01 - y00);
					} else {
						px = x11 + (1 - su) * (x01 - x11)
							+ (1 - sv) * (x10 - x11);
						py = y11 + (1 - su) * (y01 - y11)
							+ (1 - sv) * (y10 - y11);
					}
					double d = hypot(x - px, y - py);
					if (d > worst) {
						worst = d;
					}
				}
			}
		}
	}
	return worst;
}

/* Sixteen cells per side are what the scene draws (`WARP_MESH_CELLS`). Measured,
 * on a window the size a window is and at the amplitude `wet` drags with
 * (`warp = 24`), as the worst distance between the patch and the flat triangles
 * between its samples:
 *
 *   drag 8:   0.31 px    drag 24:  0.92 px    drag 36:  1.38 px
 *   at 16:    0.09 px              0.26 px              0.39 px
 *   at 24:    0.04 px              0.12 px              0.18 px
 *
 * Eight cells leave about a pixel of error at `warp = 24`, and `tools/perf_warp.py`
 * measured sixteen at 0.1-0.2 ms a frame over eight on a held decorated drag
 * (Vulkan ~2%, GLES2 within noise): the finer grid is the default now */
#define MESH_W 600
#define MESH_H 400
#define MESH_DRAG 24.0
static void test_mesh_resolution(void) {
	struct wlr_fx_warp *warp = wlr_fx_warp_create(0, 0, MESH_W, MESH_H);
	CHECK(warp != NULL, "the model is NULL");
	if (warp == NULL) {
		return;
	}

	wlr_fx_warp_grab(warp, MESH_W / 2.0, MESH_H / 2.0);
	wlr_fx_warp_move(warp, MESH_W / 2.0 + MESH_DRAG, MESH_H / 2.0 + MESH_DRAG);

	double eight = mesh_deviation(warp, 8);
	double twelve = mesh_deviation(warp, 12);
	double sixteen = mesh_deviation(warp, 16);
	CHECK(eight < 1.0, "8 cells are %.2f px off the patch", eight);
	CHECK(twelve < eight, "12 cells are not closer than 8: %.2f vs %.2f",
		twelve, eight);
	CHECK(sixteen < 0.5, "16 cells are %.2f px off the patch", sixteen);
	CHECK(sixteen < twelve, "16 cells are not closer than 12: %.2f vs %.2f",
		sixteen, twelve);

	wlr_fx_warp_destroy(warp);
}

/* A resize wobbles only the edge that moved: the other edges stay on the box's
 * grid, and the new box is the rest the moved edge's points are pulled to.
 * Without a pin every edge would swing, and with the old resize (the model laid
 * out again at the new box) the moved edge would snap there in one frame. */
static void test_resize_pins(void) {
	// The right edge grows by 40 px, the pointer holding it at row 2
	struct wlr_fx_warp *warp = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	CHECK(warp != NULL, "the model is NULL");
	if (warp == NULL) {
		return;
	}
	wlr_fx_warp_grab(warp, WIDTH, 40);
	wlr_fx_warp_set_pinned_edges(warp,
		WLR_FX_WARP_EDGE_LEFT | WLR_FX_WARP_EDGE_TOP | WLR_FX_WARP_EDGE_BOTTOM);
	wlr_fx_warp_resize(warp, WIDTH + 40, HEIGHT);
	wlr_fx_warp_move(warp, WIDTH + 40, 40);
	wlr_fx_warp_step(warp, 16);

	double x, y;
	wlr_fx_warp_evaluate(warp, 0, 0.5, &x, &y);
	CHECK(near(x, 0) && near(y, HEIGHT / 2.0),
		"the pinned left edge moved to %.2f,%.2f", x, y);
	wlr_fx_warp_evaluate(warp, 0.5, 0, &x, &y);
	CHECK(near(y, 0), "the pinned top edge moved to %.2f", y);
	wlr_fx_warp_evaluate(warp, 0.5, 1, &x, &y);
	CHECK(near(y, HEIGHT), "the pinned bottom edge moved to %.2f", y);
	// The grabbed point is on the new edge, the rest of the edge trails
	wlr_fx_warp_evaluate(warp, 1, 0, &x, &y);
	CHECK(x > WIDTH + 0.5 && x < WIDTH + 40,
		"the right edge snapped to the new box: corner at %.2f", x);

	for (int i = 0; i < 120; i++) {
		wlr_fx_warp_step(warp, 16);
	}
	check_point(warp, 0, 0.5, 0, HEIGHT / 2.0);
	check_point(warp, 1, 0, WIDTH + 40, 0);
	check_point(warp, 1, 1, WIDTH + 40, HEIGHT);

	// Every edge pinned: the box is the box even while a point is dragged
	wlr_fx_warp_set_pinned_edges(warp, WLR_FX_WARP_EDGE_ALL);
	wlr_fx_warp_resize(warp, WIDTH, HEIGHT);
	wlr_fx_warp_move(warp, 0, 0);
	for (int i = 0; i < 4; i++) {
		wlr_fx_warp_step(warp, 16);
	}
	check_point(warp, 0, 0, 0, 0);
	check_point(warp, 1, 0, WIDTH, 0);
	check_point(warp, 0, 1, 0, HEIGHT);
	check_point(warp, 1, 1, WIDTH, HEIGHT);
	wlr_fx_warp_destroy(warp);

	// The left edge shrinks by 20 px: the box moved right, so the points are
	// held on the screen first (shift) and the right edge is the fixed one
	warp = wlr_fx_warp_create(0, 0, WIDTH, HEIGHT);
	CHECK(warp != NULL, "the model is NULL");
	if (warp == NULL) {
		return;
	}
	wlr_fx_warp_grab(warp, 0, 40);
	wlr_fx_warp_set_pinned_edges(warp,
		WLR_FX_WARP_EDGE_TOP | WLR_FX_WARP_EDGE_RIGHT | WLR_FX_WARP_EDGE_BOTTOM);
	wlr_fx_warp_shift(warp, 20, 0);
	wlr_fx_warp_resize(warp, WIDTH - 20, HEIGHT);
	wlr_fx_warp_move(warp, 0, 40);
	wlr_fx_warp_step(warp, 16);
	wlr_fx_warp_evaluate(warp, 1, 0.5, &x, &y);
	CHECK(near(x, WIDTH - 20) && near(y, HEIGHT / 2.0),
		"the pinned right edge moved to %.2f,%.2f", x, y);
	wlr_fx_warp_evaluate(warp, 0, 0.25, &x, &y);
	CHECK(x < -0.5, "the moving left edge did not trail: %.2f", x);
	for (int i = 0; i < 120; i++) {
		wlr_fx_warp_step(warp, 16);
	}
	check_point(warp, 0, 0, 0, 0);
	check_point(warp, 1, 1, WIDTH - 20, HEIGHT);
	wlr_fx_warp_destroy(warp);
}

int main(void) {
	test_at_rest();
	test_set_geometry();
	test_grab_and_drag();
	test_shift_follow();
	test_disturb();
	test_clock();
	test_springs();
	test_move_factor();
	test_smoothing();
	test_release_spring();
	test_mesh_resolution();
	test_resize_pins();

	if (failures > 0) {
		fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}
	printf("warp: the patch is the box, a grab deforms it, the springs settle "
		"it\n");
	return 0;
}
