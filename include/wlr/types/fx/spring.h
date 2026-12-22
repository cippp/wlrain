/*
 * A damped spring behind a box animation.
 *
 * One spring is one number: the caller keeps four of them for a window's x,
 * y, width and height and steps them with the frame's interval, the way
 * wlr_fx_warp is stepped. The physics is a damped harmonic oscillator with
 * unit mass — acceleration = stiffness × (target − value) − damping ×
 * velocity — integrated with a fixed substep, so the same animation is the
 * same picture whatever the frame rate: a 60 Hz screen and a 144 Hz one take
 * the same states, and a test can step a whole second in one call and read
 * the same end state four shorter calls would reach.
 *
 * The constants decide the feel. Stiffness is how hard the spring pulls
 * (per second squared), damping how much it bleeds velocity (per second);
 * the ratio damping / (2 × √stiffness) is the damping ratio ζ, and the
 * defaults (170, 20) put ζ at 0.77 — a small, well-settled overshoot of a
 * few pixels, which is what a tile change wants. The amplitude is the
 * spring's own business: the animation's duration does not enter it, and a
 * caller that wants a lazier or a snappier arc sets the constants, not the
 * clock.
 *
 * The spring settles: within the settle thresholds of its target it snaps
 * onto the target exactly and reports itself inactive, so the caller's box
 * is the box it was asked for to the pixel, with no residue. A pause longer
 * than the cap (a stalled compositor, a laptop asleep mid-slide) is not
 * integrated frame by frame into infinity: the time is clamped, and what a
 * clamp that long would have reached is where the spring is put.
 */

#ifndef WLR_TYPES_FX_SPRING_H
#define WLR_TYPES_FX_SPRING_H

#include <stdbool.h>

/* The feel of the defaults: ζ = 0.77, a few pixels of overshoot on a move
 * of hundreds of pixels, settled in about a third of a second */
#define WLR_FX_SPRING_STIFFNESS_DEFAULT 170.0
#define WLR_FX_SPRING_DAMPING_DEFAULT 20.0
/* The fixed physics step, in milliseconds: whatever interval the caller
 * passes is integrated in whole substeps of this size, with the remainder
 * carried to the next call */
#define WLR_FX_SPRING_SUBSTEP 4.0
/* The longest interval one call integrates: past this the spring is put
 * where it is going, the way an eased animation is over when its duration
 * has passed */
#define WLR_FX_SPRING_MAX_STEP 200.0
/* Settled: within half a pixel of the target and slower than the pixel a
 * 16 ms frame would move at this speed */
#define WLR_FX_SPRING_SETTLE_DISTANCE 0.5
#define WLR_FX_SPRING_SETTLE_SPEED 25.0

struct wlr_fx_spring {
	double value;
	double velocity;
	double target;
	double stiffness;
	double damping;
	double remainder;
	bool settled;
};

/* A spring at rest at `value`, with the default constants. */
void wlr_fx_spring_init(struct wlr_fx_spring *spring, double value);

/* Where the spring is going. A spring that was settled and is given a new
 * target wakes up with its velocity — what it had, which is none. */
void wlr_fx_spring_set_target(struct wlr_fx_spring *spring, double target);

/* The feel. A stiffness below 1, a negative damping or none at all fall back
 * to the defaults: the first is a spring that does not pull, the second gains
 * energy, and an undamped one rings forever. */
void wlr_fx_spring_set_constants(struct wlr_fx_spring *spring,
	double stiffness, double damping);

double wlr_fx_spring_value(const struct wlr_fx_spring *spring);
double wlr_fx_spring_velocity(const struct wlr_fx_spring *spring);
double wlr_fx_spring_target(const struct wlr_fx_spring *spring);

/* Whether the spring is still away from its target: false when it has
 * settled on it (and its value is the target, exactly). */
bool wlr_fx_spring_active(const struct wlr_fx_spring *spring);

/* Advances the spring by dt_ms, in whole substeps of WLR_FX_SPRING_SUBSTEP
 * with the remainder carried, and returns whether it is still active. A
 * settled spring does nothing and returns false. */
bool wlr_fx_spring_step(struct wlr_fx_spring *spring, double dt_ms);

/* Puts the spring on its target and lets it rest: the state an animation
 * that is being stopped leaves behind. */
void wlr_fx_spring_finish(struct wlr_fx_spring *spring);

#endif
