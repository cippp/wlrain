/*
 * The spring behind the box animation: pure arithmetic, no scene and no
 * renderer, stepped with the intervals the test passes it.
 *
 * What has to hold: the spring moves, overshoots a bounded few pixels and
 * comes back; it settles exactly on its target and then says it is done; the
 * states do not depend on how the caller chopped the time (a 64 ms step is
 * the four 16 ms steps, and sixty 16.67 ms steps are the one 1002 ms step,
 * to the bit); a stalled clock does not throw it across the screen; a
 * retarget keeps the motion instead of jumping.
 *
 * The mutations that keep the test honest: the substep loop replaced by one
 * integration with the whole interval (the stall case diverges), and the
 * settle snap removed (the exact target is never reached).
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include <wlr/types/fx/spring.h>

static bool checks_ok = true;

static void expect(const char *what, bool ok) {
	if (!ok) {
		fprintf(stderr, "spring: %s\n", what);
		checks_ok = false;
	}
}

int main(int argc, char *argv[]) {
	(void)argc;
	(void)argv;

	/* The move: out, over by a bounded few pixels, back, settled exactly. */
	struct wlr_fx_spring s;
	wlr_fx_spring_init(&s, 0.0);
	wlr_fx_spring_set_target(&s, 500.0);
	expect("a woken spring is active", wlr_fx_spring_active(&s));

	double max_overshoot = 0.0;
	int steps = 0;
	while (wlr_fx_spring_active(&s) && steps < 1000) {
		wlr_fx_spring_step(&s, 16.0);
		double d = wlr_fx_spring_value(&s) - 500.0;
		if (d > max_overshoot) {
			max_overshoot = d;
		}
		steps++;
	}
	expect("the spring reaches its target",
		wlr_fx_spring_value(&s) == 500.0);
	expect("the spring settles and says so", !wlr_fx_spring_active(&s));
	expect("the spring overshoots at all", max_overshoot > 1.0);
	expect("the overshoot is a few pixels, not a bounce",
		max_overshoot < 60.0);
	fprintf(stderr, "spring: settled in %d steps of 16 ms\n", steps);
	expect("the move settles in under two seconds",
		steps > 5 && steps < 120);

	/* The states do not depend on how the time was chopped: one 64 ms step
	 * is the four 16 ms steps, to the bit. */
	struct wlr_fx_spring a, b;
	wlr_fx_spring_init(&a, 0.0);
	wlr_fx_spring_init(&b, 0.0);
	wlr_fx_spring_set_target(&a, 300.0);
	wlr_fx_spring_set_target(&b, 300.0);
	for (int i = 0; i < 4; i++) {
		wlr_fx_spring_step(&a, 16.0);
	}
	wlr_fx_spring_step(&b, 64.0);
	expect("one 64 ms step is the four 16 ms steps",
		wlr_fx_spring_value(&a) == wlr_fx_spring_value(&b) &&
		wlr_fx_spring_velocity(&a) == wlr_fx_spring_velocity(&b));

	/* ...and a second of 60 Hz frames is a second of 12 Hz frames: the same
	 * total time, chopped differently, is the same state (the remainder the
	 * substeps carry is the clock's own phase, and the one-second chunks
	 * stay under the stall cap). */
	struct wlr_fx_spring c, d;
	wlr_fx_spring_init(&c, 0.0);
	wlr_fx_spring_init(&d, 0.0);
	wlr_fx_spring_set_target(&c, 300.0);
	wlr_fx_spring_set_target(&d, 300.0);
	for (int i = 0; i < 60; i++) {
		wlr_fx_spring_step(&c, 16.7);
	}
	for (int i = 0; i < 12; i++) {
		wlr_fx_spring_step(&d, 83.5);
	}
	expect("a second of 60 Hz frames is a second of 12 Hz frames",
		fabs(wlr_fx_spring_value(&c) - wlr_fx_spring_value(&d)) < 1e-6 &&
		fabs(wlr_fx_spring_velocity(&c) - wlr_fx_spring_velocity(&d)) < 1e-6);

	/* A stalled clock: half a second in one call. The spring does not
	 * explode and does not hang around: it is where it is going. */
	struct wlr_fx_spring e;
	wlr_fx_spring_init(&e, 0.0);
	wlr_fx_spring_set_target(&e, 500.0);
	wlr_fx_spring_step(&e, 16.0);
	wlr_fx_spring_step(&e, 500.0);
	expect("a 500 ms stall lands on the target and settles",
		wlr_fx_spring_value(&e) == 500.0 && !wlr_fx_spring_active(&e));

	/* A retarget keeps the motion: the value moves from where it is, it
	 * does not jump. */
	struct wlr_fx_spring f;
	wlr_fx_spring_init(&f, 0.0);
	wlr_fx_spring_set_target(&f, 500.0);
	for (int i = 0; i < 20; i++) {
		wlr_fx_spring_step(&f, 16.0);
	}
	double before = wlr_fx_spring_value(&f);
	wlr_fx_spring_set_target(&f, 300.0);
	wlr_fx_spring_step(&f, 16.0);
	double delta = fabs(wlr_fx_spring_value(&f) - before);
	expect("a retarget moves the value, it does not jump",
		delta > 0.0 && delta < 40.0);

	/* A target the spring is already at settles at once. */
	struct wlr_fx_spring g;
	wlr_fx_spring_init(&g, 120.0);
	wlr_fx_spring_set_target(&g, 120.4);
	expect("under half a pixel from the target is the target",
		wlr_fx_spring_value(&g) == 120.4 && !wlr_fx_spring_active(&g));

	/* The constants are clamped: a spring that does not pull and one that
	 * gains energy are not springs the caller can ask for. */
	struct wlr_fx_spring h;
	wlr_fx_spring_init(&h, 0.0);
	wlr_fx_spring_set_constants(&h, 0.0, -5.0);
	wlr_fx_spring_set_target(&h, 100.0);
	for (int i = 0; i < 500; i++) {
		wlr_fx_spring_step(&h, 16.0);
	}
	double v = wlr_fx_spring_value(&h);
	expect("the clamped spring stays finite and arrives",
		isfinite(v) && fabs(v - 100.0) < 1.0 && !wlr_fx_spring_active(&h));

	/* Damping 0 is undamped: it rings forever, so it is not a spring the
	 * caller can ask for either; the defaults settle it. */
	struct wlr_fx_spring i;
	wlr_fx_spring_init(&i, 0.0);
	wlr_fx_spring_set_constants(&i, 170.0, 0.0);
	expect("a damping of 0 falls back to the default",
		i.damping == WLR_FX_SPRING_DAMPING_DEFAULT);
	wlr_fx_spring_set_target(&i, 100.0);
	for (int steps = 0; steps < 500; steps++) {
		wlr_fx_spring_step(&i, 16.0);
	}
	expect("the undamped spring settles on its target",
		wlr_fx_spring_value(&i) == 100.0 && !wlr_fx_spring_active(&i));

	if (!checks_ok) {
		return 1;
	}
	printf("spring: ok\n");
	return 0;
}
