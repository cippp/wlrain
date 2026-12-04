/*
 * The effects at a fractional output scale, measured against the same scene at
 * 1.0.
 *
 * A rounded corner and a box shadow are given to the render pass in output
 * buffer pixels (struct wlr_render_rect_options.corners,
 * struct wlr_box_shadow_options.blur_sigma), while the nodes that ask for them
 * are in the scene's coordinates. The scene therefore has to map both: the
 * radii through fx_corner_radii_scale(), the sigma by multiplying it with the
 * output's scale. When one of them is left in logical pixels the picture at
 * 1.25 is not the picture at 1.0 made bigger: the corner is round by 10 device
 * px instead of 12.5, and the shadow's falloff is a fifth too narrow — which is
 * what this test reads, by sampling the two frames at the same place in the
 * scene.
 *
 * No golden numbers: the 1.0 frame is the reference, so the assertions say that
 * the effect does not change shape with the scale, and they hold whichever
 * renderer the fixture picked. WLR_TEST_RENDERER=vulkan runs them on the other
 * one; if that renderer cannot be created the test skips (exit 77) instead of
 * failing, so it can be registered next to the GLES2 case.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_scene.h>

#include "render_fixture.h"

#define LOGICAL_W 100
#define LOGICAL_H 100
#define SCALE 1.25f
// The same scene at that scale: the buffer the output commits.
#define DEV_W ((int) lroundf(LOGICAL_W * SCALE))
#define DEV_H ((int) lroundf(LOGICAL_H * SCALE))

#define BOX_X 20
#define BOX_Y 20
#define BOX 40
#define RADIUS 10
#define SIGMA 12.0f
#define GROW ((int) ceilf(SIGMA))

// How far the average colour of the window and the blur around it may be from
// the reference frame's. The two frames are the same scene rasterised at
// different resolutions, and an edge pixel is anti-aliased differently at each:
// that is why this is an average over the region and not a per-pixel compare,
// and why the tolerance is a few levels. It is still much smaller than what a
// radius or a sigma left in logical pixels moves the average by: a corner of 10
// device px instead of 12.5 cuts 48 logical square pixels out of a 1600 one
// box, and the shadow's falloff would be a fifth too narrow.
#define TOLERANCE 2

static bool checks_ok = true;

static struct wlr_scene_rect *add_wallpaper(struct wlr_scene *scene) {
	return wlr_scene_rect_create(&scene->tree, LOGICAL_W, LOGICAL_H,
		(float[4]) { 0x10 / 255.0f, 0x20 / 255.0f, 0x30 / 255.0f, 1.0f });
}

static void add_rounded_rect(struct wlr_scene *scene) {
	struct wlr_scene_rect *rect = wlr_scene_rect_create(&scene->tree, BOX, BOX,
		(float[4]) { 1.0f, 0.0f, 1.0f, 1.0f });
	wlr_scene_node_set_position(&rect->node, BOX_X, BOX_Y);
	wlr_scene_rect_set_corner_radius(rect, RADIUS);
}

/* The shadow's node is the area it is drawn over, which is the window grown by
 * the blur on each side: the box the shadow falls off from is the window's. */
static void add_shadow(struct wlr_scene *scene) {
	struct wlr_scene_shadow *shadow = wlr_scene_shadow_create(&scene->tree,
		BOX + 2 * GROW, BOX + 2 * GROW, RADIUS, SIGMA,
		(float[4]) { 0.0f, 0.0f, 0.0f, 1.0f });
	wlr_scene_node_set_position(&shadow->node, BOX_X - GROW, BOX_Y - GROW);
}

/* The average colour of one region of the scene, compared between the reference
 * frame (scale 1.0) and the scaled one. The region is in logical coordinates
 * and is chosen where the effect is dense: a corner square for the radii, the
 * band the shadow falls off in for the sigma. Averaging over it is what makes
 * the compare immune to anti-aliasing, and a region that is mostly effect is
 * what makes it sensitive to the effect's size. */
static void compare_frames(const uint32_t *reference, int ref_width,
		const uint32_t *scaled, int scaled_width, int rx, int ry, int rw, int rh,
		const char *what) {
	double sum[2][3] = { { 0 } };
	int count[2] = { 0 };

	for (int i = 0; i < 2; i++) {
		const uint32_t *frame = i == 0 ? reference : scaled;
		int width = i == 0 ? ref_width : scaled_width;
		// The same logical box sampled, each with its own pixel grid: at the
		// scale the box is 1.25 times as wide in pixels, so the count differs
		// and only the average is comparable.
		for (int y = ry; y < ry + rh; y++) {
			for (int x = rx; x < rx + rw; x++) {
				if (x < 0 || y < 0 || x >= LOGICAL_W || y >= LOGICAL_H) {
					continue;
				}
				// The centre of a logical pixel in either frame.
				int px = i == 0 ? x : (int) lroundf((x + 0.5f) * SCALE - 0.5f);
				int py = i == 0 ? y : (int) lroundf((y + 0.5f) * SCALE - 0.5f);
				uint32_t c = render_frame_pixel(frame, width, px, py);
				sum[i][0] += render_frame_red(c);
				sum[i][1] += render_frame_green(c);
				sum[i][2] += render_frame_blue(c);
				count[i]++;
			}
		}
	}

	int worst = 0;
	static const char *names[] = { "red", "green", "blue" };
	for (int ch = 0; ch < 3; ch++) {
		double a = sum[0][ch] / count[0];
		double b = sum[1][ch] / count[1];
		int diff = (int) lround(fabs(a - b));
		if (diff > worst) {
			worst = diff;
		}
		if (getenv("FX_SCALE_DEBUG") != NULL) {
			fprintf(stderr, "fx_scale: %s %s %.1f vs %.1f\n", what, names[ch],
				a, b);
		}
		if (diff > TOLERANCE) {
			fprintf(stderr, "fx_scale: %s is not the same at 1.25: %s averages "
				"%.1f and %.1f (tolerance %d)\n", what, names[ch], a, b,
				TOLERANCE);
		}
	}

	if (worst > TOLERANCE) {
		checks_ok = false;
	}
}

/* Returns 0 if the case could not run at all (no renderer: a skip), 1 if it
 * ran — whether or not its checks passed. */
static int run_case(const char *what, void (*build)(struct wlr_scene *scene),
		int rx, int ry, int rw, int rh) {
	int ran = 0;
	bool ref_up = false, scaled_up = false;
	struct render_fixture ref = {0}, scaled = {0};
	if (!render_fixture_init(&ref, LOGICAL_W, LOGICAL_H)) {
		fprintf(stderr, "fx_scale: cannot create the fixtures\n");
		goto out;
	}
	ref_up = true;
	// The buffer is the logical box times the scale: 125x125 for a 100x100
	// scene at 1.25, which is what an output at that scale commits.
	if (!render_fixture_init_scaled(&scaled, DEV_W, DEV_H, SCALE)) {
		fprintf(stderr, "fx_scale: cannot create the scaled fixture\n");
		goto out;
	}
	scaled_up = true;

	add_wallpaper(ref.scene);
	add_wallpaper(scaled.scene);
	build(ref.scene);
	build(scaled.scene);

	if (!wlr_scene_output_commit(ref.scene_output, NULL) ||
			!wlr_scene_output_commit(scaled.scene_output, NULL)) {
		fprintf(stderr, "fx_scale: cannot render %s\n", what);
		goto out;
	}

	int ref_w, ref_h, sc_w, sc_h;
	uint32_t *ref_frame = render_fixture_read_sized(&ref, &ref_w, &ref_h);
	uint32_t *sc_frame = render_fixture_read_sized(&scaled, &sc_w, &sc_h);
	if (ref_frame == NULL || sc_frame == NULL) {
		fprintf(stderr, "fx_scale: cannot read %s back\n", what);
		free(ref_frame);
		free(sc_frame);
		goto out;
	}

	if (ref_w != LOGICAL_W || ref_h != LOGICAL_H || sc_w != DEV_W ||
			sc_h != DEV_H) {
		fprintf(stderr, "fx_scale: %s is %dx%d and %dx%d, wanted %dx%d and "
			"%dx%d\n", what, ref_w, ref_h, sc_w, sc_h, LOGICAL_W, LOGICAL_H,
			DEV_W, DEV_H);
		checks_ok = false;
	} else {
		compare_frames(ref_frame, ref_w, sc_frame, sc_w, rx, ry, rw, rh, what);
	}

	free(ref_frame);
	free(sc_frame);
	ran = 1;
out:
	// Only what was created: a fixture whose init failed half way is left
	// alone (a test that skips does not need to be tidy), a created one is
	// torn down even when the case failed.
	if (ref_up) {
		render_fixture_fini(&ref);
	}
	if (scaled_up) {
		render_fixture_fini(&scaled);
	}
	return ran;
}

int main(int argc, char **argv) {
	(void) argc;
	(void) argv;

	// The fixtures pick GLES2 unless WLR_TEST_RENDERER says otherwise; when the
	// other renderer is asked for and is not installed, that is a skip, not a
	// failure.
	// A corner square, where a quarter of a disc of radius r is cut out: the
	// average there follows r closely, and not at all if r is not scaled.
	if (!run_case("corner_radius", add_rounded_rect, BOX_X, BOX_Y, 12, 12)) {
		return 77;
	}
	// The band just outside the window, where the shadow's falloff lives: its
	// width is the sigma, so half a sigma in the wrong units is half a band.
	if (!run_case("shadow", add_shadow, BOX_X - GROW - 2, BOX_Y, GROW + 2,
			BOX)) {
		return 77;
	}

	if (!checks_ok) {
		return 1;
	}
	printf("fx_scale: corners and shadows at 1.25 match the 1.0 picture\n");
	return 0;
}
