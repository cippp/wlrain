/*
 * Copyright (c) 2005 Novell, Inc.
 * Copyright (c) 2014 Scott Moreau
 *
 * Permission to use, copy, modify, distribute, and sell this software
 * and its documentation for any purpose is hereby granted without
 * fee, provided that the above copyright notice appear in all copies
 * and that both that copyright notice and this permission notice
 * appear in supporting documentation, and that the name of
 * Novell, Inc. not be used in advertising or publicity pertaining to
 * distribution of the software without specific, written prior permission.
 * Novell, Inc. makes no representations about the suitability of this
 * software for any purpose. It is provided "as is" without express or
 * implied warranty.
 *
 * NOVELL, INC. DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE,
 * INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS, IN
 * NO EVENT SHALL NOVELL, INC. BE LIABLE FOR ANY SPECIAL, INDIRECT OR
 * CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS
 * OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT,
 * NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION
 * WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 * Author: David Reveman <davidr@novell.com>
 *         Scott Moreau <oreaus@gmail.com>
 */

/*
 * The spring model implemented by Kristian Høgsberg, as it lives in
 * `wayfire/plugins/wobbly/wobbly.c` (MIT, the notice above is theirs). What is
 * kept is the physics and the Bezier patch; what is not is the window plumbing
 * (Wayfire's transformer, grab states and GL calls) — here it is a model with no
 * idea of what it is deforming, and the caller says when a point is grabbed, when
 * the box changed and when to step.
 *
 * Changes from the original, all of them to make it a library model:
 *
 * - doubles instead of GLfloat: 16 points, and a test that reads them wants the
 *   arithmetic to be the same on every machine.
 * - `wlr_fx_warp_set_geometry()` lays the whole grid back on the box and starts
 *   from rest: a window that the layout moved is not a grabbed window, and the
 *   only wobble it should get is the one `wlr_fx_warp_disturb()` asks for.
 * - the clock is the caller's and the tick is fixed (`WARP_TICK_MS`), so an
 *   animation is the same at 60 and at 144 Hz.
 * - the bounding box is computed from the points every time it is asked for;
 *   the original kept it in the model and updated it in the step.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "wlr/types/fx/warp.h"

#define WARP_GRID WLR_FX_WARP_GRID
#define WARP_POINTS (WARP_GRID * WARP_GRID)
#define WARP_MASS 15.0
/* The spring that takes the anchor home after a release, on its own and not a
 * multiple of the grid's. It is not stepped by the forces like the grid: the
 * explicit integration would put its own ceiling on this (measured on the grid's
 * constants: 32 settles, 48 explodes, and the damping is capped even lower),
 * which is a feel chosen by arithmetic. It is solved in closed form instead
 * (`home_step()`), so these two numbers are free to be what a window looks like:
 * a quarter of a second of travel with an overshoot of a few pixels and a stop,
 * the same at 60 and at 144 Hz because the tick is fixed */
#define WARP_HOME_K 12.0
#define WARP_HOME_C 10.7
/* The model's own tick: the springs run at 66 Hz whatever the screen does */
#define WARP_TICK_MS 15.0

struct warp_point {
	double force_x, force_y;
	double x, y;
	double velocity_x, velocity_y;
	bool immobile;
};

struct warp_spring {
	int a, b;
	double offset_x, offset_y;
};

struct wlr_fx_warp {
	struct warp_point points[WARP_POINTS];
	struct warp_spring springs[WARP_POINTS * 2];
	int springs_len;
	/* The point the pointer has, and how far it was from the pointer when the
	 * grab started: a click in the middle of a window drags it from there */
	int anchor;
	double grab_dx, grab_dy;
	/* Where the pointer was, in the model's coordinates: the anchor follows it,
	 * and a model laid out again over a resized box has to put it back there */
	double pointer_x, pointer_y;
	bool grabbed;
	bool active;
	/* On release the anchor is not put back on the box at once: it travels
	 * there on a spring of its own, and the grid hangs from it while it goes
	 * (see wlr_fx_warp_release()). `home_x`/`home_y` is where it is going */
	bool anchor_home;
	double home_x, home_y;
	/* The fraction of a tick that is waiting to be run (the clock's interval
	 * is not the model's) */
	double pending;
	double friction, spring_k, move;
	/* KWin's spatial smoothing of the forces and the velocities (see
	 * ring_smooth()); off until the caller asks for it */
	bool smoothing;
	int x, y, width, height;
	/* Edges whose points are held on the box's grid (see set_pinned_edges) */
	uint32_t pinned_edges;
};

static void point_init(struct warp_point *point, double x, double y) {
	point->force_x = point->force_y = 0;
	point->x = x;
	point->y = y;
	point->velocity_x = point->velocity_y = 0;
	point->immobile = false;
}

static void springs_init(struct wlr_fx_warp *warp, int width, int height) {
	double hpad = (double)width / (WARP_GRID - 1);
	double vpad = (double)height / (WARP_GRID - 1);

	warp->springs_len = 0;
	for (int y = 0; y < WARP_GRID; y++) {
		for (int x = 0; x < WARP_GRID; x++) {
			int i = y * WARP_GRID + x;
			if (x > 0) {
				warp->springs[warp->springs_len++] = (struct warp_spring){
					.a = i - 1, .b = i, .offset_x = hpad, .offset_y = 0,
				};
			}
			if (y > 0) {
				warp->springs[warp->springs_len++] = (struct warp_spring){
					.a = i - WARP_GRID, .b = i, .offset_x = 0,
					.offset_y = vpad,
				};
			}
		}
	}
}

/* The grid as the box says it is: every point back where it started, nothing
 * moving. What a window looks like when nothing is happening to it */
static void points_layout(struct wlr_fx_warp *warp) {
	double hpad = (double)warp->width / (WARP_GRID - 1);
	double vpad = (double)warp->height / (WARP_GRID - 1);
	for (int y = 0; y < WARP_GRID; y++) {
		for (int x = 0; x < WARP_GRID; x++) {
			struct warp_point *point = &warp->points[y * WARP_GRID + x];
			point_init(point, warp->x + x * hpad, warp->y + y * vpad);
		}
	}
}

/* Where a point sits when the grid is the box, which is where the anchor goes
 * back to when the pointer lets go */
static void point_rest(const struct wlr_fx_warp *warp, int index, double *x,
		double *y) {
	double hpad = (double)warp->width / (WARP_GRID - 1);
	double vpad = (double)warp->height / (WARP_GRID - 1);
	*x = warp->x + (index % WARP_GRID) * hpad;
	*y = warp->y + (index / WARP_GRID) * vpad;
}

/* Put the points on a pinned edge back on the rest grid: the box changed size
 * or the edge was pinned since the last step, and a pinned edge is the side that
 * does not move while the other one wobbles */
static void clamp_pinned(struct wlr_fx_warp *warp) {
	if (warp->pinned_edges == 0) {
		return;
	}
	for (int i = 0; i < WARP_POINTS; i++) {
		int col = i % WARP_GRID, row = i / WARP_GRID;
		double rest_x, rest_y;
		point_rest(warp, i, &rest_x, &rest_y);
		struct warp_point *point = &warp->points[i];
		if ((col == 0 && (warp->pinned_edges & WLR_FX_WARP_EDGE_LEFT))
				|| (col == WARP_GRID - 1
					&& (warp->pinned_edges & WLR_FX_WARP_EDGE_RIGHT))) {
			point->x = rest_x;
			point->velocity_x = 0;
			point->force_x = 0;
		}
		if ((row == 0 && (warp->pinned_edges & WLR_FX_WARP_EDGE_TOP))
				|| (row == WARP_GRID - 1
					&& (warp->pinned_edges & WLR_FX_WARP_EDGE_BOTTOM))) {
			point->y = rest_y;
			point->velocity_y = 0;
			point->force_y = 0;
		}
	}
}

static void spring_forces(struct wlr_fx_warp *warp,
		const struct warp_spring *spring, double k) {
	struct warp_point *a = &warp->points[spring->a];
	struct warp_point *b = &warp->points[spring->b];
	double da_x = 0.5 * (b->x - a->x - spring->offset_x);
	double da_y = 0.5 * (b->y - a->y - spring->offset_y);
	double db_x = 0.5 * (a->x - b->x + spring->offset_x);
	double db_y = 0.5 * (a->y - b->y + spring->offset_y);

	a->force_x += k * da_x;
	a->force_y += k * da_y;
	b->force_x += k * db_x;
	b->force_y += k * db_y;
}

/* The anchor's way home, in closed form: the damped spring the grid above would
 * integrate, solved exactly one model tick at a time. It is not integrated with
 * the rest because the explicit scheme is stable only up to a stiffness well
 * below the one a window looks right with (measured on the grid's constants: a
 * spring of 32 settles, 48 explodes, and the damping is capped even lower), and
 * a feel chosen by the arithmetic of the integrator is not a feel. With
 * WARP_HOME_K and WARP_HOME_C it is underdamped — one overshoot before the stop
 * — which is the whole point of the trip: the window is let go, not put back */
static void home_step(struct wlr_fx_warp *warp) {
	struct warp_point *anchor = &warp->points[warp->anchor];
	double omega2 = WARP_HOME_K / WARP_MASS;
	double gamma = WARP_HOME_C / WARP_MASS;
	// Underdamped by construction: WARP_HOME_C * WARP_HOME_C / 4 is well under
	// WARP_HOME_K * WARP_MASS, and both are constants here
	double wd = sqrt(omega2 - gamma * gamma / 4.0);
	double decay = exp(-gamma / 2.0);
	double cosw = cos(wd), sinw = sin(wd);

	double x = anchor->x - warp->home_x;
	double y = anchor->y - warp->home_y;
	double vx = anchor->velocity_x;
	double vy = anchor->velocity_y;
	anchor->x = warp->home_x + decay * (x * cosw
		+ (vx + gamma / 2.0 * x) / wd * sinw);
	anchor->y = warp->home_y + decay * (y * cosw
		+ (vy + gamma / 2.0 * y) / wd * sinw);
	anchor->velocity_x = decay * (vx * cosw
		- (gamma / 2.0 * vx + omega2 * x) / wd * sinw);
	anchor->velocity_y = decay * (vy * cosw
		- (gamma / 2.0 * vy + omega2 * y) / wd * sinw);
}

/* KWin's ring mean, applied twice per step to the forces and the velocities:
 * each point is averaged with its 3x3 neighbours and keeps its own value as
 * heavy as all of them together (weight 8 inside, 5 on an edge, 3 in a
 * corner). Neighbouring cells then move together instead of against each
 * other. The model does not do it unless `wlr_fx_warp_set_smoothing()` asks:
 * the springs alone are the original Compiz/Wayfire feel. Measured on a
 * 300x200 model (a corner dragged 120 px in ten 15 ms frames): the average
 * difference between the deviations of neighbouring cells is 9.50 px off and
 * 8.16 px on, and the release settles in 59 ticks instead of 49 (79 instead
 * of 41 from the centre); it costs a little settling time for the smoother
 * bend. */
static void ring_smooth(double xs[WARP_POINTS], double ys[WARP_POINTS]) {
	double tx[WARP_POINTS], ty[WARP_POINTS];
	memcpy(tx, xs, sizeof(tx));
	memcpy(ty, ys, sizeof(ty));
	for (int y = 0; y < WARP_GRID; y++) {
		for (int x = 0; x < WARP_GRID; x++) {
			int i = y * WARP_GRID + x;
			double sum_x = 0, sum_y = 0;
			int neighbours = 0;
			for (int dy = -1; dy <= 1; dy++) {
				int ny = y + dy;
				if (ny < 0 || ny >= WARP_GRID) {
					continue;
				}
				for (int dx = -1; dx <= 1; dx++) {
					int nx = x + dx;
					if ((dx == 0 && dy == 0) || nx < 0
							|| nx >= WARP_GRID) {
						continue;
					}
					int j = ny * WARP_GRID + nx;
					sum_x += tx[j];
					sum_y += ty[j];
					neighbours++;
				}
			}
			xs[i] = (sum_x + neighbours * tx[i]) / (2.0 * neighbours);
			ys[i] = (sum_y + neighbours * ty[i]) / (2.0 * neighbours);
		}
	}
}

/* One integration step of the whole grid: the springs push, the friction pulls
 * back against the velocity, and the point moves. */
static void step_points(struct wlr_fx_warp *warp) {
	for (int i = 0; i < warp->springs_len; i++) {
		spring_forces(warp, &warp->springs[i], warp->spring_k);
	}
	if (warp->smoothing) {
		double fx[WARP_POINTS], fy[WARP_POINTS];
		for (int i = 0; i < WARP_POINTS; i++) {
			fx[i] = warp->points[i].force_x;
			fy[i] = warp->points[i].force_y;
		}
		ring_smooth(fx, fy);
		for (int i = 0; i < WARP_POINTS; i++) {
			warp->points[i].force_x = fx[i];
			warp->points[i].force_y = fy[i];
		}
	}
	for (int i = 0; i < WARP_POINTS; i++) {
		struct warp_point *point = &warp->points[i];
		if (point->immobile) {
			// The anchor is the grid's ground, not one of its points: a grab
			// holds it still, and after a release it travels on its own spring
			// (see home_step() for why that one is not integrated here)
			point->force_x = point->force_y = 0;
			if (!warp->anchor_home) {
				point->velocity_x = point->velocity_y = 0;
			}
			continue;
		}
		point->force_x -= warp->friction * point->velocity_x;
		point->force_y -= warp->friction * point->velocity_y;
		point->velocity_x += point->force_x / WARP_MASS;
		point->velocity_y += point->force_y / WARP_MASS;
		point->force_x = point->force_y = 0;
	}
	if (warp->smoothing) {
		double vx[WARP_POINTS], vy[WARP_POINTS];
		for (int i = 0; i < WARP_POINTS; i++) {
			vx[i] = warp->points[i].velocity_x;
			vy[i] = warp->points[i].velocity_y;
		}
		ring_smooth(vx, vy);
		for (int i = 0; i < WARP_POINTS; i++) {
			if (!warp->points[i].immobile) {
				warp->points[i].velocity_x = vx[i];
				warp->points[i].velocity_y = vy[i];
			}
		}
	}
	for (int i = 0; i < WARP_POINTS; i++) {
		struct warp_point *point = &warp->points[i];
		if (point->immobile) {
			continue;
		}
		point->x += point->velocity_x * warp->move;
		point->y += point->velocity_y * warp->move;
	}
	clamp_pinned(warp);

	// The end of the way home is the exact place, not "wherever the spring
	// stopped": half a pixel of an immobile point is half a pixel the whole
	// window is off its box for
	if (warp->anchor_home && warp->anchor >= 0) {
		struct warp_point *anchor = &warp->points[warp->anchor];
		double dx = warp->home_x - anchor->x;
		double dy = warp->home_y - anchor->y;
		if (fabs(dx) < 0.05 && fabs(dy) < 0.05
				&& fabs(anchor->velocity_x) < 0.05
				&& fabs(anchor->velocity_y) < 0.05) {
			anchor->x = warp->home_x;
			anchor->y = warp->home_y;
			anchor->velocity_x = anchor->velocity_y = 0;
			warp->anchor_home = false;
		}
	}
}

/* How much is still moving. The threshold is the original's velocity one: below
 * it the window is a window with a box, not a window that is settling, and the
 * caller can stop asking for frames. (The original also watched the sum of the
 * forces, but it read them inside the step, before they were spent; a model that
 * looks at them afterwards sees zeros, so the velocity is the signal.) */
static bool points_moving(const struct wlr_fx_warp *warp) {
	double velocity = 0;
	for (int i = 0; i < WARP_POINTS; i++) {
		const struct warp_point *point = &warp->points[i];
		velocity += fabs(point->velocity_x) + fabs(point->velocity_y);
	}
	return velocity > 0.5;
}

/* The model has one point that does not move, and which point it is decides
 * what the springs are pulling against. At rest it is the top-left corner: with
 * no fixed point the whole grid could slide (a translation costs no spring any
 * energy), and a window would settle a couple of pixels away from its box. On a
 * grab it becomes the point under the pointer, so dragging pulls the rest of the
 * grid towards the anchor. */
static void reanchor(struct wlr_fx_warp *warp, int index) {
	for (int i = 0; i < WARP_POINTS; i++) {
		warp->points[i].immobile = false;
	}
	// A new anchor is a new ground: whatever the last one was doing, its trip
	// home is over (a grab takes it, or the layout put the box elsewhere)
	warp->anchor_home = false;
	warp->points[index].immobile = true;
	warp->points[index].velocity_x = 0;
	warp->points[index].velocity_y = 0;
	warp->points[index].force_x = 0;
	warp->points[index].force_y = 0;
}

static struct warp_point *nearest_point(struct wlr_fx_warp *warp, double x,
		double y) {
	struct warp_point *best = &warp->points[0];
	double best_distance = 0;
	for (int i = 0; i < WARP_POINTS; i++) {
		struct warp_point *point = &warp->points[i];
		double dx = point->x - x, dy = point->y - y;
		double distance = dx * dx + dy * dy;
		if (i == 0 || distance < best_distance) {
			best_distance = distance;
			best = point;
		}
	}
	return best;
}

struct wlr_fx_warp *wlr_fx_warp_create(int x, int y, int width, int height) {
	struct wlr_fx_warp *warp = calloc(1, sizeof(*warp));
	if (warp == NULL) {
		return NULL;
	}
	warp->anchor = -1;
	warp->friction = WLR_FX_WARP_FRICTION_DEFAULT;
	warp->spring_k = WLR_FX_WARP_SPRING_DEFAULT;
	warp->move = WLR_FX_WARP_MOVE_DEFAULT;
	warp->width = width > 0 ? width : 1;
	warp->height = height > 0 ? height : 1;
	warp->x = x;
	warp->y = y;
	springs_init(warp, warp->width, warp->height);
	points_layout(warp);
	reanchor(warp, 0);
	return warp;
}

void wlr_fx_warp_destroy(struct wlr_fx_warp *warp) {
	free(warp);
}

void wlr_fx_warp_set_springs(struct wlr_fx_warp *warp, float friction,
		float spring_k) {
	if (friction >= WLR_FX_WARP_FRICTION_MIN) {
		warp->friction = friction < WLR_FX_WARP_FRICTION_MAX
			? friction : WLR_FX_WARP_FRICTION_MAX;
	}
	if (spring_k >= WLR_FX_WARP_SPRING_MIN) {
		warp->spring_k = spring_k < WLR_FX_WARP_SPRING_MAX
			? spring_k : WLR_FX_WARP_SPRING_MAX;
	}
}

void wlr_fx_warp_set_move(struct wlr_fx_warp *warp, float move) {
	if (move >= WLR_FX_WARP_MOVE_MIN) {
		warp->move = move < WLR_FX_WARP_MOVE_MAX ? move : WLR_FX_WARP_MOVE_MAX;
	}
}

void wlr_fx_warp_set_smoothing(struct wlr_fx_warp *warp, bool smoothing) {
	warp->smoothing = smoothing;
}

void wlr_fx_warp_set_geometry(struct wlr_fx_warp *warp, int x, int y,
		int width, int height) {
	width = width > 0 ? width : 1;
	height = height > 0 ? height : 1;
	if (warp->grabbed || (warp->x == x && warp->y == y
			&& warp->width == width && warp->height == height)) {
		return;
	}
	warp->x = x;
	warp->y = y;
	warp->width = width;
	warp->height = height;
	warp->pinned_edges = 0;
	springs_init(warp, width, height);
	points_layout(warp);
	reanchor(warp, 0);
	warp->active = false;
}

void wlr_fx_warp_grab(struct wlr_fx_warp *warp, double x, double y) {
	struct warp_point *point = nearest_point(warp, x, y);
	warp->anchor = (int)(point - warp->points);
	reanchor(warp, warp->anchor);
	warp->grab_dx = point->x - x;
	warp->grab_dy = point->y - y;
	warp->pointer_x = x;
	warp->pointer_y = y;
	warp->grabbed = true;

	// A grab is a kick too: the points around the one the pointer took are
	// given a velocity away from their rest length, which is what makes a
	// window pulled by one corner swing
	for (int i = 0; i < warp->springs_len; i++) {
		const struct warp_spring *spring = &warp->springs[i];
		if (spring->a == warp->anchor) {
			struct warp_point *other = &warp->points[spring->b];
			other->velocity_x -= spring->offset_x * 0.05;
			other->velocity_y -= spring->offset_y * 0.05;
		} else if (spring->b == warp->anchor) {
			struct warp_point *other = &warp->points[spring->a];
			other->velocity_x += spring->offset_x * 0.05;
			other->velocity_y += spring->offset_y * 0.05;
		}
	}
	warp->active = true;
}

void wlr_fx_warp_set_pinned_edges(struct wlr_fx_warp *warp, uint32_t edges) {
	warp->pinned_edges = edges & WLR_FX_WARP_EDGE_ALL;
	clamp_pinned(warp);
}

void wlr_fx_warp_resize(struct wlr_fx_warp *warp, int width, int height) {
	if (width <= 0 || height <= 0) {
		return;
	}
	if (!warp->grabbed) {
		wlr_fx_warp_set_geometry(warp, warp->x, warp->y, width, height);
		return;
	}
	if (warp->width == width && warp->height == height) {
		return;
	}

	// The field is the window's own pixels, so a window that is resized while it
	// is being dragged leaves the model describing a box it no longer has — and
	// a mesh that is 0..1 of the buffer is then stretched over the part of the
	// old one it covers. The points themselves are left where the caller put
	// them: the caller shifted the model for a box that moved, and the new rest
	// grid is what the springs pull the points after, so the edge being dragged
	// trails instead of the model starting again at its box
	warp->width = width;
	warp->height = height;
	springs_init(warp, width, height);
	warp->active = true;
}

void wlr_fx_warp_move(struct wlr_fx_warp *warp, double x, double y) {
	if (!warp->grabbed) {
		return;
	}
	struct warp_point *point = &warp->points[warp->anchor];
	point->x = x + warp->grab_dx;
	point->y = y + warp->grab_dy;
	warp->pointer_x = x;
	warp->pointer_y = y;
	warp->active = true;
}

void wlr_fx_warp_shift(struct wlr_fx_warp *warp, double dx, double dy) {
	if (dx == 0.0 && dy == 0.0) {
		return;
	}
	// The box moved and the points did not: in the model's space, which is the
	// box's own, that is the points moving the other way. No velocity is
	// touched — the points have not moved, the frame under them has
	for (int i = 0; i < WARP_POINTS; i++) {
		struct warp_point *point = &warp->points[i];
		point->x -= dx;
		point->y -= dy;
	}
	warp->active = true;
}

void wlr_fx_warp_release(struct wlr_fx_warp *warp) {
	if (!warp->grabbed) {
		return;
	}
	warp->grabbed = false;
	// Letting go does not put the ground back under the grid in one frame: the
	// anchor travels to its own place on a spring, and the grid hangs from it
	// while it goes. Putting it back at once — which is what this did — is a
	// window that jumps by however far the drag had taken it, and the drag's
	// end is exactly where a wobble is most visible
	if (warp->anchor < 0) {
		reanchor(warp, 0);
	} else {
		point_rest(warp, warp->anchor, &warp->home_x, &warp->home_y);
		warp->anchor_home = true;
	}
	warp->active = true;
}

void wlr_fx_warp_disturb(struct wlr_fx_warp *warp) {
	struct warp_point *centre = nearest_point(warp,
		warp->x + warp->width / 2.0, warp->y + warp->height / 2.0);
	int index = (int)(centre - warp->points);

	for (int i = 0; i < warp->springs_len; i++) {
		const struct warp_spring *spring = &warp->springs[i];
		if (spring->a == index) {
			struct warp_point *other = &warp->points[spring->b];
			other->velocity_x -= spring->offset_x * 0.05;
			other->velocity_y -= spring->offset_y * 0.05;
		} else if (spring->b == index) {
			struct warp_point *other = &warp->points[spring->a];
			other->velocity_x += spring->offset_x * 0.05;
			other->velocity_y += spring->offset_y * 0.05;
		}
	}
	warp->active = true;
}

bool wlr_fx_warp_step(struct wlr_fx_warp *warp, int dt_ms) {
	if (!warp->active) {
		warp->pending = 0;
		return false;
	}
	if (dt_ms < 0) {
		dt_ms = 0;
	}
	warp->pending += dt_ms / WARP_TICK_MS;
	int steps = (int)floor(warp->pending);
	warp->pending -= steps;
	if (steps <= 0) {
		// Still moving, but this frame is too short for a tick: the caller asks
		// again and the tick happens then
		return warp->active;
	}
	// A frame that took very long (a stall, a suspend) is caught up on, but not
	// without a ceiling: the spring is not stable at an unbounded number of
	// steps, and a window is not worth a freeze
	if (steps > 8) {
		steps = 8;
	}
	for (int i = 0; i < steps; i++) {
		if (warp->anchor_home && warp->anchor >= 0) {
			home_step(warp);
		}
		step_points(warp);
	}
	warp->active = warp->grabbed || warp->anchor_home || points_moving(warp);
	return warp->active;
}

bool wlr_fx_warp_is_active(const struct wlr_fx_warp *warp) {
	return warp->active || warp->grabbed;
}

struct wlr_box wlr_fx_warp_bounds(const struct wlr_fx_warp *warp) {
	double left = warp->points[0].x, top = warp->points[0].y;
	double right = left, bottom = top;
	for (int i = 1; i < WARP_POINTS; i++) {
		const struct warp_point *point = &warp->points[i];
		if (point->x < left) {
			left = point->x;
		}
		if (point->y < top) {
			top = point->y;
		}
		if (point->x > right) {
			right = point->x;
		}
		if (point->y > bottom) {
			bottom = point->y;
		}
	}
	// A Bezier patch stays inside its control points' hull, so the hull is the
	// box the frame has to be redrawn in
	return (struct wlr_box){
		.x = (int)floor(left),
		.y = (int)floor(top),
		.width = (int)ceil(right - left) + 1,
		.height = (int)ceil(bottom - top) + 1,
	};
}

void wlr_fx_warp_evaluate_at(const struct wlr_fx_warp *warp, double x, double y,
		double *out_x, double *out_y) {
	double u = (x - warp->x) / (double)warp->width;
	double v = (y - warp->y) / (double)warp->height;
	wlr_fx_warp_evaluate(warp, (float)u, (float)v, out_x, out_y);
}

void wlr_fx_warp_evaluate(const struct wlr_fx_warp *warp, float u, float v,
		double *x, double *y) {
	double cu[WARP_GRID], cv[WARP_GRID];
	double one_u = 1.0 - u, one_v = 1.0 - v;

	// The cubic Bernstein basis, which is the 4x4 grid's patch
	cu[0] = one_u * one_u * one_u;
	cu[1] = 3 * u * one_u * one_u;
	cu[2] = 3 * u * u * one_u;
	cu[3] = u * u * u;
	cv[0] = one_v * one_v * one_v;
	cv[1] = 3 * v * one_v * one_v;
	cv[2] = 3 * v * v * one_v;
	cv[3] = v * v * v;

	double px = 0, py = 0;
	for (int j = 0; j < WARP_GRID; j++) {
		for (int i = 0; i < WARP_GRID; i++) {
			const struct warp_point *point =
				&warp->points[j * WARP_GRID + i];
			px += cu[i] * cv[j] * point->x;
			py += cu[i] * cv[j] * point->y;
		}
	}
	if (x != NULL) {
		*x = px;
	}
	if (y != NULL) {
		*y = py;
	}
}
