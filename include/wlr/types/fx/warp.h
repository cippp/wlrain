/*
 * A warp: the spring model behind a wobbly window.
 *
 * A window is a 4x4 grid of points held together by springs, and what is drawn
 * is the cubic Bezier patch those sixteen points describe, sampled at whatever
 * resolution the caller asks for. Moving the grabbed point (or pulling one
 * corner) deforms the patch; the springs pull it back to rest, and the model
 * says when it has stopped.
 *
 * The model is the one Compiz and Wayfire share (Novell / David Reveman's
 * spring model, written down by Kristian Høgsberg, ported to Wayfire by Scott
 * Moreau — see `types/fx/warp.c` for the notice). This file is only the model:
 * no scene, no renderer, no notion of a buffer. A scene node draws with it, and
 * dwl decides when to grab, move and release it.
 *
 * Times are milliseconds and the step is fixed: `wlr_fx_warp_step()` takes the
 * frame's interval and runs the springs at the model's own 15 ms tick, so the
 * same animation is the same on a 60 Hz and a 144 Hz screen (the caller passes
 * the clock it keeps; a test passes a fixed one).
 */

#ifndef WLR_TYPES_FX_WARP_H
#define WLR_TYPES_FX_WARP_H

#include <stdbool.h>
#include <wayland-server-core.h>
#include <wlr/util/box.h>

#define WLR_FX_WARP_GRID 4
/* The springs Wayfire starts with, and the range its config allows: they are
 * the numbers that make a window wobble like a window and not like jelly */
#define WLR_FX_WARP_FRICTION_DEFAULT 3.0f
#define WLR_FX_WARP_SPRING_DEFAULT 8.0f
#define WLR_FX_WARP_FRICTION_MIN 0.1f
#define WLR_FX_WARP_FRICTION_MAX 10.0f
#define WLR_FX_WARP_SPRING_MIN 0.1f
#define WLR_FX_WARP_SPRING_MAX 10.0f
/* How far the points move for their velocity each tick: 1 is the model's
 * original step, larger is a quicker, bigger follow, smaller is a lazier one */
#define WLR_FX_WARP_MOVE_DEFAULT 1.0f
#define WLR_FX_WARP_MOVE_MIN 0.1f
#define WLR_FX_WARP_MOVE_MAX 4.0f

struct wlr_fx_warp;

/* The edges of the grid that can be held at rest while the box changes size:
 * the points on a pinned edge are put back on the box's own grid every step,
 * which is how a resize wobbles only the edge that is being dragged. `0`, the
 * default, pins nothing and lets the whole grid swing. */
enum wlr_fx_warp_edge {
	WLR_FX_WARP_EDGE_LEFT = 1 << 0,
	WLR_FX_WARP_EDGE_TOP = 1 << 1,
	WLR_FX_WARP_EDGE_RIGHT = 1 << 2,
	WLR_FX_WARP_EDGE_BOTTOM = 1 << 3,
	WLR_FX_WARP_EDGE_ALL = WLR_FX_WARP_EDGE_LEFT | WLR_FX_WARP_EDGE_TOP
		| WLR_FX_WARP_EDGE_RIGHT | WLR_FX_WARP_EDGE_BOTTOM,
};

/* A warp at rest over the box (x, y, width, height). NULL on out of memory. */
struct wlr_fx_warp *wlr_fx_warp_create(int x, int y, int width, int height);
void wlr_fx_warp_destroy(struct wlr_fx_warp *warp);

/* The box the window has when it is not deformed: the corners and the anchor
 * go there and the springs are told the new rest lengths. */
void wlr_fx_warp_set_geometry(struct wlr_fx_warp *warp, int x, int y,
		int width, int height);

/* The window was resized while the model is on it: the field is laid out over
 * the new box and the grabbed point stays under the pointer. A model left at the
 * old size describes a box the window no longer has, and the mesh of a node drawn
 * through it is stretched over the part of that box the node covers.
 *
 * While a point is grabbed the points keep their places on the screen: the new
 * box is the rest the springs pull them to, so the edge that moved trails and
 * settles like a moved window. Edges in `wlr_fx_warp_set_pinned_edges()` are put
 * on the new rest at once. Without a grab the grid is simply laid out again. */
void wlr_fx_warp_resize(struct wlr_fx_warp *warp, int width, int height);

/* Pin the edges that must not bend, as a mask of `enum wlr_fx_warp_edge`. A
 * resize starts with every edge pinned and unpins one once its side of the box
 * has moved; a move has none pinned. */
void wlr_fx_warp_set_pinned_edges(struct wlr_fx_warp *warp, uint32_t edges);

/* The mouse is down on the window at (x, y), in the same coordinates as the
 * geometry: the nearest point becomes the one the pointer drags. */
void wlr_fx_warp_grab(struct wlr_fx_warp *warp, double x, double y);
/* The point grabbed is now here. The rest of the grid follows through the
 * springs, which is where the wobble comes from. */
void wlr_fx_warp_move(struct wlr_fx_warp *warp, double x, double y);
/* The window's box moved by (dx, dy) on the screen while the pointer holds it:
 * the grid keeps its place on the screen for a moment — every point is moved
 * back by the same amount in the model's space — and the springs then pull it
 * after the box. The point the pointer holds is not one of the trailing ones:
 * the caller puts it back where it is in the box with wlr_fx_warp_move(), so
 * the window goes with the pointer from the first pixel and what trails is the
 * rest of the grid. */
void wlr_fx_warp_shift(struct wlr_fx_warp *warp, double dx, double dy);
/* Let go: the point the pointer had stays the model's ground, and it travels back
 * to its own place in the box on a spring of its own — the grid hangs from it
 * while it goes, so the frame the window is dropped on is the next frame of the
 * same movement. Putting it back in one go is a jump by however far the drag had
 * taken it (up to the caller's amplitude), and the end of a drag is where a
 * wobble is looked at. The springs are the caller's, so the feel is
 * `wlr_fx_warp_set_springs()` plus the fixed gain in `types/fx/warp.c`. */
void wlr_fx_warp_release(struct wlr_fx_warp *warp);

/* A kick without a drag: the window was given a new place by the layout, or it
 * arrived. The whole grid is nudged by a fraction of a pixel per point, which
 * is enough to start the springs and small enough not to look like a shake. */
void wlr_fx_warp_disturb(struct wlr_fx_warp *warp);

/* One step of `dt_ms` of the caller's clock. Returns true while the model is
 * still moving, which is also the time to ask for another frame. */
bool wlr_fx_warp_step(struct wlr_fx_warp *warp, int dt_ms);

/* Whether the last step left the model moving (or a grab is open). */
bool wlr_fx_warp_is_active(const struct wlr_fx_warp *warp);

/* The box the deformed patch covers: the geometry grown by however far the
 * springs have carried the points. What a renderer has to damage. */
struct wlr_box wlr_fx_warp_bounds(const struct wlr_fx_warp *warp);

/* The deformed position of the patch at (u, v) in 0..1, in the geometry's
 * coordinates. A renderer samples this per mesh vertex; u is x and v is y,
 * both with 0 at the top left. */
void wlr_fx_warp_evaluate(const struct wlr_fx_warp *warp, float u, float v,
		double *x, double *y);

/* The deformed position of the point at (x, y) of the geometry's space, which
 * may be outside the geometry: a window's frame and its bar sit around the box
 * the model was laid over, and they have to bend with the window they belong to.
 * The patch extends past its own box smoothly, which is what lets one model draw
 * a frame a pixel outside the window and a bar above it. */
void wlr_fx_warp_evaluate_at(const struct wlr_fx_warp *warp, double x, double y,
		double *out_x, double *out_y);

/* The friction and the spring constant, in the range the constants above
 * describe. Both are the caller's: they are config, not the model's. */
void wlr_fx_warp_set_springs(struct wlr_fx_warp *warp, float friction,
		float spring_k);
/* The movement factor, in the range the constants above describe. It scales
 * how far the points travel for their velocity on each tick; 1 is the
 * model's default, and the home spring is not scaled. */
void wlr_fx_warp_set_move(struct wlr_fx_warp *warp, float move);
/* KWin's spatial smoothing: before each integration step the forces and the
 * velocities are averaged with the 3x3 neighbours, each point keeping its own
 * value as heavy as its neighbours together. It is off by default — the
 * springs alone are the original Compiz/Wayfire model. */
void wlr_fx_warp_set_smoothing(struct wlr_fx_warp *warp, bool smoothing);

#endif
