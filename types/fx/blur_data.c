/*
 * Parameters of the dual-Kawase blur.
 *
 * Ported from scenefx (https://github.com/wlrfx/scenefx), MIT licensed.
 */

#include <math.h>
#include <stddef.h>
#include <wlr/types/fx/blur_data.h>

struct blur_data blur_data_get_default(void) {
	return (struct blur_data) {
		.radius = 5,
		.num_passes = 3,
		.noise = 0.02,
		.brightness = 0.9,
		.contrast = 0.9,
		.saturation = 1.1,
		.adaptive_min = 1.0f,
		.adaptive_max = 0.72f,
	};
}

bool is_scene_blur_enabled(struct blur_data *blur_data) {
	return blur_data->radius > 0 && blur_data->num_passes > 0;
}

bool blur_data_should_parameters_blur_effects(struct blur_data *blur_data) {
	return blur_data->brightness != 1.0f
		|| blur_data->saturation != 1.0f
		|| blur_data->contrast != 1.0f
		|| blur_data->noise > 0.0f
		|| blur_data->tint_amount > 0.0f
		|| blur_data->adaptive > 0.0f;
}

void blur_data_clamp(struct blur_data *blur_data) {
	if (blur_data->num_passes < 0) {
		blur_data->num_passes = 0;
	} else if (blur_data->num_passes > BLUR_MAX_NUM_PASSES) {
		blur_data->num_passes = BLUR_MAX_NUM_PASSES;
	}

	/* Written as a positive test so a NaN radius lands on 0 too */
	if (!(blur_data->radius > 0.0f)) {
		blur_data->radius = 0.0f;
	} else if (blur_data->radius > BLUR_MAX_RADIUS) {
		blur_data->radius = BLUR_MAX_RADIUS;
	}

	if (blur_data->kind != BLUR_KIND_BOX) {
		blur_data->kind = BLUR_KIND_KAWASE;
	}

	/* The tint is a colour in display values and an amount, both 0..1 */
	for (int i = 0; i < 3; i++) {
		if (!(blur_data->tint[i] > 0.0f)) {
			blur_data->tint[i] = 0.0f;
		} else if (blur_data->tint[i] > 1.0f) {
			blur_data->tint[i] = 1.0f;
		}
	}
	if (!(blur_data->tint_amount > 0.0f)) {
		blur_data->tint_amount = 0.0f;
	} else if (blur_data->tint_amount > 1.0f) {
		blur_data->tint_amount = 1.0f;
	}

	/* Adaptive shading: the amount is 0..1, the two factors are 0..2; a
	 * NaN lands on off for the amount and on 1 (no change) for a factor */
	if (!(blur_data->adaptive > 0.0f)) {
		blur_data->adaptive = 0.0f;
	} else if (blur_data->adaptive > 1.0f) {
		blur_data->adaptive = 1.0f;
	}
	float *factors[] = { &blur_data->adaptive_min,
		&blur_data->adaptive_max };
	for (size_t i = 0; i < sizeof(factors) / sizeof(factors[0]); i++) {
		float *factor = factors[i];
		if (!(*factor == *factor)) {
			*factor = 1.0f;
		} else if (*factor < 0.0f) {
			*factor = 0.0f;
		} else if (*factor > 2.0f) {
			*factor = 2.0f;
		}
	}
}

int blur_data_box_radius(const struct blur_data *blur_data) {
	int r = (int)lrintf(2.0f * blur_data->radius / 3.0f);
	if (r < 1) {
		r = 1;
	} else if (r > BLUR_BOX_MAX_RADIUS) {
		r = BLUR_BOX_MAX_RADIUS;
	}
	return r;
}

int blur_data_calc_size(struct blur_data *blur_data) {
	struct blur_data data = *blur_data;
	blur_data_clamp(&data);

	/* A chain with no passes samples nothing: the blur is off, and so is the
	 * region it would have extended the damage by */
	if (data.num_passes == 0 || data.radius <= 0.0f) {
		return 0;
	}

	if (data.kind == BLUR_KIND_BOX) {
		/* Three box passes each way at the deepest level: the half-extent the
		 * chain reads is 3 * box radius level pixels, each 2^passes wide in
		 * full-resolution pixels */
		return 3 * blur_data_box_radius(&data) * (1 << data.num_passes);
	}

	/* The clamp above keeps this inside what a box can hold */
	return (int)(pow(2, data.num_passes + 1) * data.radius);
}

static float lerp(float a, float b, float f) {
	return (a * (1.0 - f)) + (b * f);
}

static void adjust_post_effects(struct blur_data *blur_data, float strength) {
	blur_data->brightness = lerp(1.0, blur_data->brightness, strength);
	blur_data->contrast = lerp(1.0, blur_data->contrast, strength);
	blur_data->noise = lerp(0.0, blur_data->noise, strength);
	blur_data->saturation = lerp(1.0, blur_data->saturation, strength);
	blur_data->tint_amount = lerp(0.0, blur_data->tint_amount, strength);
	blur_data->adaptive = lerp(0.0, blur_data->adaptive, strength);
	blur_data->adaptive_min = lerp(1.0, blur_data->adaptive_min, strength);
	blur_data->adaptive_max = lerp(1.0, blur_data->adaptive_max, strength);
}

struct blur_data blur_data_apply_strength(struct blur_data *ref_blur_data, float strength) {
	struct blur_data blur_data = *ref_blur_data;
	blur_data_clamp(&blur_data);

	if (strength >= 1.0f) {
		adjust_post_effects(&blur_data, 1.0f);
		return blur_data;
	} else if (strength <= 0.0f || !is_scene_blur_enabled(&blur_data)) {
		/* Nothing to scale towards, and no radius to divide by below */
		adjust_post_effects(&blur_data, 0.0f);
		blur_data.num_passes = 0;
		blur_data.radius = 0.0f;
		return blur_data;
	}

	// Calculate the new blur strength from the new alpha multiplied blur size
	// Also make sure that the values are never larger than the initial values
	int new_size = blur_data_calc_size(&blur_data) * strength;
	blur_data.num_passes = fmax(0, fmin(blur_data.num_passes,
		ceilf(log2(new_size / blur_data.radius))));
	blur_data.radius = fmax(0, fmin(blur_data.radius,
		new_size / pow(2, blur_data.num_passes + 1)));

	adjust_post_effects(&blur_data, strength);

	return blur_data;
}
