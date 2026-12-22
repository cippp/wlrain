/*
 * The damped spring behind a box animation. See spring.h for the model; the
 * integrator is the part that has to be right: a fixed substep keeps the
 * same animation the same on every frame rate, and the clamp keeps a stalled
 * clock from throwing the window across the screen.
 */

#include <math.h>
#include <stdlib.h>

#include <wlr/types/fx/spring.h>

void wlr_fx_spring_init(struct wlr_fx_spring *spring, double value) {
	*spring = (struct wlr_fx_spring){
		.value = value,
		.velocity = 0.0,
		.target = value,
		.stiffness = WLR_FX_SPRING_STIFFNESS_DEFAULT,
		.damping = WLR_FX_SPRING_DAMPING_DEFAULT,
		.remainder = 0.0,
		.settled = true,
	};
}

void wlr_fx_spring_set_target(struct wlr_fx_spring *spring, double target) {
	if (spring->target == target) {
		return;
	}
	spring->target = target;
	if (fabs(spring->target - spring->value) < WLR_FX_SPRING_SETTLE_DISTANCE) {
		// Already there for the eye: the snap the step would do, done now
		wlr_fx_spring_finish(spring);
		return;
	}
	spring->settled = false;
}

void wlr_fx_spring_set_constants(struct wlr_fx_spring *spring,
		double stiffness, double damping) {
	// Nonsense in, the model's feel out: a spring that does not pull or one
	// that gains energy never settles, and an animation that never settles
	// is a window stuck mid-air. A damping of 0 is undamped: it rings forever
	// and never passes the settle check
	if (!(stiffness >= 1.0) || !(damping > 0.0)) {
		stiffness = WLR_FX_SPRING_STIFFNESS_DEFAULT;
		damping = WLR_FX_SPRING_DAMPING_DEFAULT;
	}
	spring->stiffness = stiffness;
	spring->damping = damping;
}

double wlr_fx_spring_value(const struct wlr_fx_spring *spring) {
	return spring->value;
}

double wlr_fx_spring_velocity(const struct wlr_fx_spring *spring) {
	return spring->velocity;
}

double wlr_fx_spring_target(const struct wlr_fx_spring *spring) {
	return spring->target;
}

bool wlr_fx_spring_active(const struct wlr_fx_spring *spring) {
	return !spring->settled;
}

/* One substep of semi-implicit Euler: the velocity is integrated first,
 * which is what keeps the scheme stable at the step the model runs at */
static void spring_substep(struct wlr_fx_spring *spring, double h) {
	double a = spring->stiffness * (spring->target - spring->value)
		- spring->damping * spring->velocity;
	spring->velocity += a * h;
	spring->value += spring->velocity * h;
}

bool wlr_fx_spring_step(struct wlr_fx_spring *spring, double dt_ms) {
	if (spring->settled) {
		return false;
	}
	// No time has passed: no motion, and the spring is what it was — a frame
	// drawn twice at the same clock must not end the animation
	if (dt_ms <= 0.0) {
		return true;
	}

	// A stalled clock does not wind the spring up to explode: whatever came
	// in over the cap is one interval too long to animate through, and the
	// spring is put where it is going — the state an eased animation is in
	// when its duration has passed, and the one a pinned test clock asks for
	// when the scenario jumps it to the end
	if (dt_ms > WLR_FX_SPRING_MAX_STEP) {
		wlr_fx_spring_finish(spring);
		return false;
	}

	double h = WLR_FX_SPRING_SUBSTEP / 1000.0;
	double remaining = spring->remainder + dt_ms;
	while (remaining >= WLR_FX_SPRING_SUBSTEP) {
		spring_substep(spring, h);
		remaining -= WLR_FX_SPRING_SUBSTEP;
	}
	spring->remainder = remaining;

	// The velocity is in pixels per second (the integrator's step is in
	// seconds), so the settle speed is compared as it is: 25 px/s is the
	// pixel a 16 ms frame moves at that speed
	if (fabs(spring->target - spring->value) < WLR_FX_SPRING_SETTLE_DISTANCE
			&& fabs(spring->velocity) < WLR_FX_SPRING_SETTLE_SPEED) {
		wlr_fx_spring_finish(spring);
		return false;
	}
	return true;
}

void wlr_fx_spring_finish(struct wlr_fx_spring *spring) {
	spring->value = spring->target;
	spring->velocity = 0.0;
	spring->remainder = 0.0;
	spring->settled = true;
}
