/*
 * Unit tests for the pure helpers the effects are built on: the corner radii
 * and the blur parameters. No renderer, output or compositor is involved.
 *
 * The radii transform is the one that matters most. A compositor sets the
 * radii in the coordinates it knows (output space), while the renderer needs
 * them in the buffer's own space; fx_corner_radii_transform() is that mapping.
 * On an upright output it is the identity, so a wrong mapping for a rotated or
 * flipped output is invisible in every test that only uses the normal
 * orientation. Here it is checked as a rotation/flip of the corners, against
 * wlr_output_transform_compose(), so the check does not depend on the
 * convention (clockwise vs counter-clockwise) of the enum.
 */

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <wlr/types/fx/blur_data.h>
#include <wlr/types/fx/clipped_region.h>
#include <wlr/util/transform.h>
#include <types/fx.h>	// struct fx_corner_fradii, fx_corner_radii_scale()

static const enum wl_output_transform transforms[] = {
	WL_OUTPUT_TRANSFORM_NORMAL,
	WL_OUTPUT_TRANSFORM_90,
	WL_OUTPUT_TRANSFORM_180,
	WL_OUTPUT_TRANSFORM_270,
	WL_OUTPUT_TRANSFORM_FLIPPED,
	WL_OUTPUT_TRANSFORM_FLIPPED_90,
	WL_OUTPUT_TRANSFORM_FLIPPED_180,
	WL_OUTPUT_TRANSFORM_FLIPPED_270,
};

#define TRANSFORM_COUNT (sizeof(transforms) / sizeof(transforms[0]))

static void assert_radii_eq(struct fx_corner_radii got,
		struct fx_corner_radii expected) {
	assert(got.top_left == expected.top_left);
	assert(got.top_right == expected.top_right);
	assert(got.bottom_right == expected.bottom_right);
	assert(got.bottom_left == expected.bottom_left);
}

// The four radii are distinct so that a wrong permutation cannot go unnoticed
static struct fx_corner_radii sample_radii(void) {
	return corner_radii_new(1, 2, 4, 8);
}

static void test_corner_radius_clamp(void) {
	assert(corner_radius_clamp(-1) == 0);
	assert(corner_radius_clamp(0) == 0);
	assert(corner_radius_clamp(12) == 12);
	assert(corner_radius_clamp(CORNER_RADIUS_MAX) == CORNER_RADIUS_MAX);
	assert(corner_radius_clamp(CORNER_RADIUS_MAX + 1) == CORNER_RADIUS_MAX);
}

static void test_corner_radii_presets(void) {
	struct fx_corner_radii all = corner_radii_all(12);
	assert_radii_eq(all, corner_radii_new(12, 12, 12, 12));
	assert(fx_corner_radii_eq(all, corner_radii_all(12)));

	// Rounding only the corners of one side is what a client that does not
	// reach a screen edge gets
	assert_radii_eq(corner_radii_top(12), corner_radii_new(12, 12, 0, 0));
	assert_radii_eq(corner_radii_bottom(12), corner_radii_new(0, 0, 12, 12));
	assert_radii_eq(corner_radii_left(12), corner_radii_new(12, 0, 0, 12));
	assert_radii_eq(corner_radii_right(12), corner_radii_new(0, 12, 12, 0));

	struct fx_corner_radii none = corner_radii_none();
	assert(fx_corner_radii_is_empty(&none));
	assert(!fx_corner_radii_is_empty(&all));

	// A zero radius is not "drawn as a zero-size corner": it is no radii at all
	struct fx_corner_radii zero = corner_radii_all(0);
	assert(fx_corner_radii_is_empty(&zero));
}

static void test_corner_radii_extend(void) {
	struct fx_corner_radii corners = corner_radii_new(1, 0, 4, 8);
	struct fx_corner_radii grown = fx_corner_radii_extend(corners, 5);
	assert_radii_eq(grown, corner_radii_new(6, 0, 9, 13));

	// A square corner stays square when the frame around it grows.
	struct fx_corner_radii none = fx_corner_radii_extend(corner_radii_none(), 4);
	assert_radii_eq(none, corner_radii_none());
	assert(fx_corner_radii_is_empty(&none));
}

static void test_layer_corner_radii(void) {
	struct wlr_box output = { .x = 0, .y = 0, .width = 1920, .height = 1080 };
	struct fx_corner_radii radii = corner_radii_all(12);

	// Inside the output: every corner is rounded
	struct fx_corner_radii inside = fx_layer_corner_radii(
		(struct wlr_box){ .x = 100, .y = 100, .width = 200, .height = 100 },
		output, radii);
	assert_radii_eq(inside, radii);

	// Stuck to the top and left edges: those corners stay square
	struct fx_corner_radii edge = fx_layer_corner_radii(
		(struct wlr_box){ .x = 0, .y = 0, .width = 200, .height = 40 },
		output, radii);
	assert_radii_eq(edge, corner_radii_new(0, 0, 12, 0));

	// Covering the whole output (the wallpaper): no rounding at all
	struct fx_corner_radii full = fx_layer_corner_radii(output, output, radii);
	assert(fx_corner_radii_is_empty(&full));

	// Overhanging the top and left edges counts as touching them too
	struct fx_corner_radii over = fx_layer_corner_radii(
		(struct wlr_box){ .x = -10, .y = -10, .width = 200, .height = 100 },
		output, radii);
	assert_radii_eq(over, corner_radii_new(0, 0, 12, 0));

	// A second output starts at x = 1920: its edge is the one that counts
	struct wlr_box output2 = { .x = 1920, .y = 0, .width = 1920, .height = 1080 };
	struct fx_corner_radii on_second = fx_layer_corner_radii(
		(struct wlr_box){ .x = 1920, .y = 0, .width = 1920, .height = 40 },
		output2, radii);
	assert(fx_corner_radii_is_empty(&on_second));
	struct fx_corner_radii lower = fx_layer_corner_radii(
		(struct wlr_box){ .x = 2000, .y = 100, .width = 200, .height = 100 },
		output2, radii);
	assert_radii_eq(lower, radii);

	// An empty box or output is no radii; so are zero radii
	struct fx_corner_radii empty = fx_layer_corner_radii(
		(struct wlr_box){ .x = 100, .y = 100, .width = 0, .height = 100 },
		output, radii);
	assert(fx_corner_radii_is_empty(&empty));
	empty = fx_layer_corner_radii(
		(struct wlr_box){ .x = 100, .y = 100, .width = 100, .height = 100 },
		(struct wlr_box){0}, radii);
	assert(fx_corner_radii_is_empty(&empty));
	struct fx_corner_radii none = fx_layer_corner_radii(
		(struct wlr_box){ .x = 100, .y = 100, .width = 100, .height = 100 },
		output, corner_radii_none());
	assert(fx_corner_radii_is_empty(&none));
}

static void test_corner_radii_scale(void) {
	struct fx_corner_fradii scaled = fx_corner_radii_scale(sample_radii(), 2.0f);
	assert(scaled.top_left == 2.0f);
	assert(scaled.top_right == 4.0f);
	assert(scaled.bottom_right == 8.0f);
	assert(scaled.bottom_left == 16.0f);
	assert(!fx_corner_fradii_is_empty(&scaled));

	struct fx_corner_fradii zero = fx_corner_radii_scale(sample_radii(), 0.0f);
	assert(fx_corner_fradii_is_empty(&zero));
}

static void test_corner_radii_transform_upright(void) {
	struct fx_corner_radii corners = sample_radii();
	fx_corner_radii_transform(WL_OUTPUT_TRANSFORM_NORMAL, &corners);
	assert_radii_eq(corners, sample_radii());
}

static void test_corner_radii_transform_flip_and_180(void) {
	// The buffer is displayed mirrored horizontally: its left edge is what
	// the user sees on the right, so the radii swap side
	struct fx_corner_radii corners = sample_radii();
	fx_corner_radii_transform(WL_OUTPUT_TRANSFORM_FLIPPED, &corners);
	assert_radii_eq(corners, corner_radii_new(2, 1, 8, 4));

	// Upside down: every radius goes to the opposite corner
	corners = sample_radii();
	fx_corner_radii_transform(WL_OUTPUT_TRANSFORM_180, &corners);
	assert_radii_eq(corners, corner_radii_new(4, 8, 1, 2));
}

// Applying a and then b has to be the same as applying their composition, for
// every pair of transforms. This pins the mapping down without assuming which
// way the rotation goes.
static void test_corner_radii_transform_composes(void) {
	for (size_t a = 0; a < TRANSFORM_COUNT; a++) {
		for (size_t b = 0; b < TRANSFORM_COUNT; b++) {
			struct fx_corner_radii expected = sample_radii();
			fx_corner_radii_transform(transforms[a], &expected);
			fx_corner_radii_transform(transforms[b], &expected);

			struct fx_corner_radii got = sample_radii();
			enum wl_output_transform composed =
				wlr_output_transform_compose(transforms[a], transforms[b]);
			fx_corner_radii_transform(composed, &got);

			if (!fx_corner_radii_eq(got, expected)) {
				fprintf(stderr, "radii transform: %d then %d != %d\n",
					transforms[a], transforms[b], composed);
				assert(false);
			}
		}
	}
}

// Rotating keeps the four radii, it only moves them to other corners
static void test_corner_radii_transform_permutes(void) {
	struct fx_corner_radii reference = sample_radii();
	uint16_t values[4] = {reference.top_left, reference.top_right,
		reference.bottom_right, reference.bottom_left};

	for (size_t i = 0; i < TRANSFORM_COUNT; i++) {
		struct fx_corner_radii corners = reference;
		fx_corner_radii_transform(transforms[i], &corners);

		uint16_t got[4] = {corners.top_left, corners.top_right,
			corners.bottom_right, corners.bottom_left};
		for (int v = 0; v < 4; v++) {
			bool found = false;
			for (int w = 0; w < 4; w++) {
				if (values[v] == got[w]) {
					found = true;
				}
			}
			assert(found);
		}
	}
}

static void test_blur_data_default(void) {
	struct blur_data data = blur_data_get_default();
	assert(is_scene_blur_enabled(&data));
	// Dual Kawase: 2^(passes + 1) samples the two directions, times the radius
	assert(blur_data_calc_size(&data) == 80);
	// The default look is not the identity: the post effects are applied
	assert(blur_data_should_parameters_blur_effects(&data));
}

static void test_blur_data_disabled(void) {
	struct blur_data data = blur_data_get_default();
	data.num_passes = 0;
	assert(!is_scene_blur_enabled(&data));

	data = blur_data_get_default();
	data.radius = 0;
	assert(!is_scene_blur_enabled(&data));
	// No radius also means no pixels sampled around the node, so the blur
	// damage extension is empty
	assert(blur_data_calc_size(&data) == 0);
}

static void test_blur_data_strength(void) {
	struct blur_data reference = blur_data_get_default();
	int reference_size = blur_data_calc_size(&reference);

	struct blur_data full = blur_data_apply_strength(&reference, 1.0f);
	assert(full.num_passes == reference.num_passes);
	assert(full.radius == reference.radius);
	assert(blur_data_calc_size(&full) == reference_size);

	struct blur_data none = blur_data_apply_strength(&reference, 0.0f);
	assert(!is_scene_blur_enabled(&none));
	assert(none.brightness == 1.0f && none.contrast == 1.0f);
	assert(none.saturation == 1.0f && none.noise == 0.0f);

	struct blur_data half = blur_data_apply_strength(&reference, 0.5f);
	assert(is_scene_blur_enabled(&half));
	assert(half.num_passes <= reference.num_passes);
	assert(half.radius <= reference.radius);
	assert(blur_data_calc_size(&half) <= reference_size);
	assert(blur_data_calc_size(&half) >= 1);

	// Half strength is halfway between the neutral look and the reference one
	assert(half.brightness > reference.brightness && half.brightness < 1.0f);
	assert(half.noise > 0.0f && half.noise < reference.noise);

	// The reference is taken by pointer but must not be modified
	struct blur_data original = blur_data_get_default();
	assert(reference.radius == original.radius);
	assert(reference.num_passes == original.num_passes);
}

static void test_blur_data_clamps_the_chain(void) {
	/* The size is 2^(passes + 1) * radius: unbounded, both terms overflow the
	 * int the damage extension is measured in, and the passes are draws. Past
	 * the maximum a config is reduced to it instead of computed. */
	struct blur_data data = blur_data_get_default();
	data.num_passes = 100;
	data.radius = 1e9f;
	assert(blur_data_calc_size(&data) ==
		(int)(pow(2, BLUR_MAX_NUM_PASSES + 1) * BLUR_MAX_RADIUS));

	struct blur_data full = blur_data_apply_strength(&data, 1.0f);
	assert(full.num_passes == BLUR_MAX_NUM_PASSES);
	assert(full.radius == BLUR_MAX_RADIUS);

	/* A negative pass count is not a chain at all */
	data = blur_data_get_default();
	data.num_passes = -3;
	assert(blur_data_calc_size(&data) == 0);
	assert(!is_scene_blur_enabled(&data));
}

static void test_blur_data_strength_without_radius(void) {
	/* radius = 0 disables the blur, but the strength scaling in between would
	 * divide by it: 0/0 is a NaN, and the cast of a NaN to int is undefined */
	struct blur_data data = blur_data_get_default();
	data.radius = 0.0f;

	struct blur_data half = blur_data_apply_strength(&data, 0.5f);
	assert(half.radius == 0.0f);
	assert(half.num_passes == 0);
	assert(!is_scene_blur_enabled(&half));

	/* The same when the zero is in the other term */
	data = blur_data_get_default();
	data.num_passes = 0;
	half = blur_data_apply_strength(&data, 0.5f);
	assert(half.num_passes == 0);
	assert(half.radius == 0.0f);
}

static void test_blur_data_neutral_parameters(void) {
	struct blur_data data = blur_data_get_default();
	data.brightness = 1.0f;
	data.contrast = 1.0f;
	data.saturation = 1.0f;
	data.noise = 0.0f;
	// Nothing to apply after the blur passes: the extra shader work is skipped
	assert(!blur_data_should_parameters_blur_effects(&data));

	// A tint is a parameter the tail applies, even when the rest is neutral
	data.tint_amount = 0.3f;
	assert(blur_data_should_parameters_blur_effects(&data));
}

static void test_blur_data_tint(void) {
	struct blur_data data = blur_data_get_default();
	data.tint[0] = 0.25f;
	data.tint[1] = 0.5f;
	data.tint[2] = 0.75f;
	data.tint_amount = 0.8f;

	// Home in on the reference look: the tint fades to nothing like the rest
	struct blur_data half = blur_data_apply_strength(&data, 0.5f);
	assert(half.tint[0] == 0.25f && half.tint[1] == 0.5f &&
		half.tint[2] == 0.75f);
	assert(half.tint_amount > 0.0f && half.tint_amount < 0.8f);

	struct blur_data none = blur_data_apply_strength(&data, 0.0f);
	assert(none.tint_amount == 0.0f);

	// A config is not trusted: both the colour and the amount are 0..1, and
	// a NaN lands on off
	struct blur_data out = { .tint = { -1.0f, 5.0f, NAN }, .tint_amount = 9.0f };
	blur_data_clamp(&out);
	assert(out.tint[0] == 0.0f && out.tint[1] == 1.0f && out.tint[2] == 0.0f);
	assert(out.tint_amount == 1.0f);
	struct blur_data nan = { .tint_amount = NAN };
	blur_data_clamp(&nan);
	assert(nan.tint_amount == 0.0f);
}

int main(void) {
	test_corner_radius_clamp();
	test_corner_radii_presets();
	test_corner_radii_extend();
	test_layer_corner_radii();
	test_corner_radii_scale();
	test_corner_radii_transform_upright();
	test_corner_radii_transform_flip_and_180();
	test_corner_radii_transform_composes();
	test_corner_radii_transform_permutes();
	test_blur_data_default();
	test_blur_data_disabled();
	test_blur_data_strength();
	test_blur_data_clamps_the_chain();
	test_blur_data_strength_without_radius();
	test_blur_data_neutral_parameters();
	test_blur_data_tint();
	return 0;
}
