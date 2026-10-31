/*
 * Reference values for the color primaries math, ported from umbrielfx
 * (tests/color.c, MIT) and adapted to our wlr_color_* API.
 *
 * The blur of this tree averages in the space of the display, so the numbers
 * here are the reference the encoders have to agree with: the H.273 primaries,
 * the sRGB to BT.2020 matrix, and Bradford adaptation. They need no renderer,
 * which is the point: a wrong constant breaks the parity between GLES2 and
 * Vulkan long before a pixel test could say which side moved.
 *
 * The GPU cases of the imported file (SDR white level, PQ output, fp16 buffers)
 * are not here: they test APIs that do not exist in this tree.
 */
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#include <wlr/render/color.h>
#include "render/color.h"

#define TOLERANCE 0.0003f

static int failures;

static bool check(bool ok, const char *message) {
	if (!ok) {
		fprintf(stderr, "color: FAIL: %s\n", message);
		failures++;
	}
	return ok;
}

static bool check_near(double actual, double expected, double tolerance,
		const char *message) {
	if (!isfinite(actual) || fabs(actual - expected) > tolerance) {
		fprintf(stderr, "color: FAIL: %s: expected %.6f, got %.6f\n",
			message, expected, actual);
		failures++;
		return false;
	}
	return true;
}

static bool check_matrix_near(const float actual[static 9],
		const float expected[static 9], const char *message) {
	bool ok = true;
	for (size_t i = 0; i < 9; i++) {
		if (!isfinite(actual[i]) ||
				fabsf(actual[i] - expected[i]) > TOLERANCE) {
			fprintf(stderr,
				"color: FAIL: %s: coefficient %zu expected %.6f, got %.6f\n",
				message, i, expected[i], actual[i]);
			ok = false;
		}
	}
	if (!ok) {
		failures++;
	}
	return ok;
}

static void apply_matrix(float out[static 3], const float matrix[static 9],
		const float in[static 3]) {
	for (size_t row = 0; row < 3; row++) {
		out[row] = matrix[row * 3] * in[0] + matrix[row * 3 + 1] * in[1] +
			matrix[row * 3 + 2] * in[2];
	}
}

/* The values of H.273, which everything else is derived from. */
static void test_named_primaries(void) {
	struct wlr_color_primaries srgb;
	wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
	check_near(srgb.red.x, 0.640, 1e-6, "sRGB red x");
	check_near(srgb.red.y, 0.330, 1e-6, "sRGB red y");
	check_near(srgb.green.x, 0.300, 1e-6, "sRGB green x");
	check_near(srgb.green.y, 0.600, 1e-6, "sRGB green y");
	check_near(srgb.blue.x, 0.150, 1e-6, "sRGB blue x");
	check_near(srgb.blue.y, 0.060, 1e-6, "sRGB blue y");
	check_near(srgb.white.x, 0.3127, 1e-6, "sRGB white x");
	check_near(srgb.white.y, 0.3290, 1e-6, "sRGB white y");

	struct wlr_color_primaries bt2020;
	wlr_color_primaries_from_named(&bt2020, WLR_COLOR_NAMED_PRIMARIES_BT2020);
	check_near(bt2020.red.x, 0.708, 1e-6, "BT.2020 red x");
	check_near(bt2020.red.y, 0.292, 1e-6, "BT.2020 red y");
	check_near(bt2020.green.x, 0.170, 1e-6, "BT.2020 green x");
	check_near(bt2020.green.y, 0.797, 1e-6, "BT.2020 green y");
	check_near(bt2020.blue.x, 0.131, 1e-6, "BT.2020 blue x");
	check_near(bt2020.blue.y, 0.046, 1e-6, "BT.2020 blue y");
	/* BT.2020 and sRGB share the D65 white point. */
	check_near(bt2020.white.x, srgb.white.x, 1e-6, "shared white x");
	check_near(bt2020.white.y, srgb.white.y, 1e-6, "shared white y");
}

/* The published sRGB to BT.2020 matrix, as an independent reference: it is the
 * matrix a compositor that ignores color management also produces, so a shift
 * here is a shift in every conversion. */
static void test_absolute_colorimetric(void) {
	struct wlr_color_primaries srgb, bt2020;
	wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
	wlr_color_primaries_from_named(&bt2020, WLR_COLOR_NAMED_PRIMARIES_BT2020);

	float matrix[9];
	wlr_color_primaries_transform_absolute_colorimetric(&srgb, &bt2020,
		matrix);
	const float expected[9] = {
		0.627404f, 0.329283f, 0.043313f,
		0.069097f, 0.919540f, 0.011362f,
		0.016392f, 0.088013f, 0.895595f,
	};
	check_matrix_near(matrix, expected, "sRGB to BT.2020");

	/* A conversion to the same space is the identity. */
	const float identity[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f,
		0.0f, 0.0f, 1.0f };
	float same[9];
	wlr_color_primaries_transform_absolute_colorimetric(&srgb, &srgb, same);
	check_matrix_near(same, identity, "sRGB to sRGB");

	/* And the conversion back undoes it, so the pair is usable as a round
	 * trip on the way to the display. */
	float back[9];
	wlr_color_primaries_transform_absolute_colorimetric(&bt2020, &srgb, back);
	float round_trip[9];
	for (size_t row = 0; row < 3; row++) {
		for (size_t col = 0; col < 3; col++) {
			float sum = 0.0f;
			for (size_t k = 0; k < 3; k++) {
				sum += back[row * 3 + k] * matrix[k * 3 + col];
			}
			round_trip[row * 3 + col] = sum;
		}
	}
	check_matrix_near(round_trip, identity, "BT.2020 round trip");
}

/* Equal white points need no adaptation, and the relative transform delegates
 * to the absolute one instead of dividing by a ratio that is 1. */
static void test_relative_keeps_equal_whites(void) {
	struct wlr_color_primaries srgb, bt2020;
	wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
	wlr_color_primaries_from_named(&bt2020, WLR_COLOR_NAMED_PRIMARIES_BT2020);

	float absolute[9], relative[9];
	wlr_color_primaries_transform_absolute_colorimetric(&srgb, &bt2020,
		absolute);
	wlr_color_primaries_transform_relative_colorimetric(&srgb, &bt2020,
		relative);
	check_matrix_near(relative, absolute, "equal whites fall back to absolute");
}

/* With different white points, Bradford adaptation moves the source white to
 * the destination's white at unit luminance, and does it with a full matrix:
 * per-channel gains would leave the off-diagonals at zero and shift saturated
 * colors. */
static void test_relative_adapts_white(void) {
	struct wlr_color_primaries srgb;
	wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);

	/* sRGB primaries under a colder white than D65. */
	struct wlr_color_primaries cold = srgb;
	cold.white.x = 0.2800;
	cold.white.y = 0.2900;

	float matrix[9];
	wlr_color_primaries_transform_relative_colorimetric(&srgb, &cold, matrix);

	const float white[3] = { 1.0f, 1.0f, 1.0f };
	float adapted[3];
	apply_matrix(adapted, matrix, white);
	for (size_t channel = 0; channel < 3; channel++) {
		char message[64];
		snprintf(message, sizeof(message),
			"adapted white channel %zu is at unit luminance", channel);
		check_near(adapted[channel], 1.0, TOLERANCE, message);
	}

	bool off_diagonal = fabsf(matrix[1]) > 0.01f || fabsf(matrix[2]) > 0.01f ||
		fabsf(matrix[3]) > 0.01f || fabsf(matrix[5]) > 0.01f ||
		fabsf(matrix[6]) > 0.01f || fabsf(matrix[7]) > 0.01f;
	check(off_diagonal, "adaptation is a matrix, not per-channel gains");

	/* The luminance of a neutral stays 1 under the relative transform, which
	 * is what makes it usable before an encode that assumes a white point. */
	float luminance = 0.2126f * adapted[0] + 0.7152f * adapted[1] +
		0.0722f * adapted[2];
	check_near(luminance, 1.0, TOLERANCE, "neutral keeps its luminance");
}

static void test_default_luminances(void) {
	struct wlr_color_luminances lum;

	wlr_color_transfer_function_get_default_luminance(
		WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ, &lum);
	check_near(lum.min, 0.005, 1e-6, "PQ minimum luminance");
	check_near(lum.max, 10000, 1e-6, "PQ maximum luminance");
	check_near(lum.reference, 203, 1e-6, "PQ reference luminance");

	wlr_color_transfer_function_get_default_luminance(
		WLR_COLOR_TRANSFER_FUNCTION_BT1886, &lum);
	check_near(lum.min, 0.01, 1e-6, "BT.1886 minimum luminance");
	check_near(lum.max, 100, 1e-6, "BT.1886 maximum luminance");
	check_near(lum.reference, 100, 1e-6, "BT.1886 reference luminance");

	/* sRGB and gamma 2.2 share the SDR default. */
	struct wlr_color_luminances srgb, gamma22;
	wlr_color_transfer_function_get_default_luminance(
		WLR_COLOR_TRANSFER_FUNCTION_SRGB, &srgb);
	wlr_color_transfer_function_get_default_luminance(
		WLR_COLOR_TRANSFER_FUNCTION_GAMMA22, &gamma22);
	check_near(srgb.min, 0.2, 1e-6, "SDR minimum luminance");
	check_near(srgb.max, 80, 1e-6, "SDR maximum luminance");
	check_near(srgb.reference, 80, 1e-6, "SDR reference luminance");
	check(srgb.min == gamma22.min && srgb.max == gamma22.max &&
		srgb.reference == gamma22.reference,
		"sRGB and gamma 2.2 share the SDR luminances");
}

int main(void) {
	test_named_primaries();
	test_absolute_colorimetric();
	test_relative_keeps_equal_whites();
	test_relative_adapts_white();
	test_default_luminances();

	if (failures > 0) {
		fprintf(stderr, "color: %d failure(s)\n", failures);
		return 1;
	}
	return 0;
}
