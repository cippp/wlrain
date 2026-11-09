/*
 * Color gradients for rect fills: the type scenefx hands to
 * wlr_scene_rect_set_gradient().
 *
 * Ported from scenefx (https://github.com/wlrfx/scenefx), MIT licensed.
 *
 * One deliberate difference: scenefx recompiles its quad program when a
 * gradient has more stops than the shader was built for, so its limit is only
 * "as many as the driver's uniform array allows". Here the limit is fixed
 * (FX_GRADIENT_MAX_COLORS) and a rect that is given more keeps the first ones,
 * because the shader is compiled once: a recompilation would be a stall per new
 * stop count, and no compositor switches gradients that often. The first time
 * that happens the scene logs it at WLR_ERROR, once, because the rect is then
 * not the picture the compositor asked for.
 */

#ifndef WLR_TYPES_FX_GRADIENT_H
#define WLR_TYPES_FX_GRADIENT_H

#include <stdbool.h>
#include <stdint.h>
#include <wlr/util/box.h>

/* The fixed number of stops a gradient can carry (see above). */
#define FX_GRADIENT_MAX_COLORS 8

enum fx_gradient_kind {
	FX_GRADIENT_LINEAR = 0,
	FX_GRADIENT_RADIAL = 1,
	FX_GRADIENT_CONIC = 2,
};

/* A color gradient, with the CSS conventions. */
struct fx_gradient {
	enum fx_gradient_kind kind;
	/* The angle of clockwise rotation, in degrees. Unused by
	 * FX_GRADIENT_RADIAL. */
	float angle;
	/* The box the gradient is drawn in, in the same coordinates as the node
	 * it fills (a rect's node-relative box, so { 0, 0, width, height } for a
	 * whole rect). For borders, the size of the window. */
	struct wlr_box range;
	/* The center of the gradient in [0.0, 1.0]^2: { 0.5, 0.5 } for centered.
	 * Only FX_GRADIENT_RADIAL and FX_GRADIENT_CONIC use it. */
	float origin[2];
	/* Whether the stops blend smoothly; false gives hard steps. */
	bool blend;
	int32_t colors_size;
	/* colors_size premultiplied RGBA stops, 4 components each. Not owned:
	 * wlr_scene_rect_set_gradient() copies them (up to the fixed limit), so a
	 * caller may free its array after the call. */
	const float *colors;
};

/* Whether two gradients draw the same thing. Used to skip the damage when a
 * setter is called with the values the node already has. */
bool fx_gradient_compare_equal(const struct fx_gradient *lhs,
	const struct fx_gradient *rhs);

#endif // WLR_TYPES_FX_GRADIENT_H
