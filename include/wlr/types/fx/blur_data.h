/*
 * Parameters of the dual-Kawase blur.
 *
 * Ported from scenefx (https://github.com/wlrfx/scenefx), MIT licensed.
 */

#ifndef WLR_TYPES_FX_BLUR_DATA_H
#define WLR_TYPES_FX_BLUR_DATA_H

#include <stdbool.h>

struct blur_data {
	int num_passes;
	float radius;
	float noise;
	float brightness;
	float contrast;
	float saturation;
	/* A colour laid over the blurred backdrop, in the same display values the
	 * chain works in, 0..1, and how much of it: 0 (the default) is off and
	 * changes nothing. The tint goes after the matrices above and before the
	 * noise, so the grain stays on top of the tint. */
	float tint[3];
	float tint_amount;
	/* Adaptive shading after the post effects: the blurred backdrop's luma
	 * picks a factor between adaptive_min (dark backdrop) and adaptive_max
	 * (bright backdrop) with smoothstep(0.35, 0.75, luma), and rgb is
	 * multiplied by mix(1, factor, adaptive). adaptive 0 (the default) is off
	 * and leaves the frame alone; the values are 0..1 and 0..2. */
	float adaptive;
	float adaptive_min;
	float adaptive_max;
};

/* The chain doubles its footprint on every pass: its size is
 * 2^(num_passes + 1) * radius, and every pass is a full draw. Past this many
 * passes the size no longer fits what a region can hold and the chain costs
 * more than a frame can pay, so a larger value is reduced to it. */
#define BLUR_MAX_NUM_PASSES 10

/* The widest radius the chain is allowed to reach, in pixels: beyond it the
 * blur samples past the buffer it is drawn into, so it is reduced to it. */
#define BLUR_MAX_RADIUS 4096.0f

struct blur_data blur_data_get_default(void);

/* Clamp the parameters to what the chain can draw: num_passes into
 * [0, BLUR_MAX_NUM_PASSES] and radius into [0, BLUR_MAX_RADIUS]. A negative or
 * NaN value becomes 0, which disables the blur like any other 0. */
void blur_data_clamp(struct blur_data *blur_data);

bool is_scene_blur_enabled(struct blur_data *blur_data);

bool blur_data_should_parameters_blur_effects(struct blur_data *blur_data);

int blur_data_calc_size(struct blur_data *blur_data);

struct blur_data blur_data_apply_strength(struct blur_data *blur_data, float strength);

#endif // WLR_TYPES_FX_BLUR_DATA_H
