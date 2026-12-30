/*
 * Parameters of the dual-Kawase blur.
 *
 * Ported from scenefx (https://github.com/wlrfx/scenefx), MIT licensed.
 */

#ifndef WLR_TYPES_FX_BLUR_DATA_H
#define WLR_TYPES_FX_BLUR_DATA_H

#include <stdbool.h>

/* Which kernel the chain runs with. KAWASE (0, the default) is the dual-Kawase
 * chain: a 5-tap cross on the way down and an 8-tap tent on the way up, at the
 * radius the caller gave. BOX resamples down and up without a spread of their
 * own (the same shaders at radius 0) and spends the radius on three 1-D box
 * passes each way (six steps, H/V/H/V/H/V) at the deepest level, each with
 * half-width blur_data_box_radius() level pixels. The chain's reach,
 * 2^(num_passes + 1) * radius, is kept, so the damage expansion and the cache
 * stay as they are; the picture is a mean over the box instead of a
 * tent-weighted one. */
enum blur_kind {
	BLUR_KIND_KAWASE = 0,
	BLUR_KIND_BOX,
};

struct blur_data {
	int num_passes;
	float radius;
	enum blur_kind kind;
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

/* The widest half-width, in pixels of the deepest level, one box pass of the
 * box kind runs (the shader loops up to it). A larger radius is reduced to it
 * for that kind, and blur_data_calc_size() follows the reduced box. */
#define BLUR_BOX_MAX_RADIUS 63

struct blur_data blur_data_get_default(void);

/* Clamp the parameters to what the chain can draw: num_passes into
 * [0, BLUR_MAX_NUM_PASSES] and radius into [0, BLUR_MAX_RADIUS]. A negative or
 * NaN value becomes 0, which disables the blur like any other 0. */
void blur_data_clamp(struct blur_data *blur_data);

bool is_scene_blur_enabled(struct blur_data *blur_data);

bool blur_data_should_parameters_blur_effects(struct blur_data *blur_data);

/* The half-width, in pixels of the deepest level, of one box pass of the box
 * kind: round(2 * radius / 3), at least 1 and at most BLUR_BOX_MAX_RADIUS. */
int blur_data_box_radius(const struct blur_data *blur_data);

int blur_data_calc_size(struct blur_data *blur_data);

struct blur_data blur_data_apply_strength(struct blur_data *blur_data, float strength);

#endif // WLR_TYPES_FX_BLUR_DATA_H
