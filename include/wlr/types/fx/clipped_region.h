/*
 * Corner radii and clipped region helper types.
 *
 * Portions of this code are ported from scenefx
 * (https://github.com/wlrfx/scenefx), MIT licensed:
 * Copyright (c) 2017, 2018 Drew DeVault
 * Copyright (c) 2014 Jari Vetoniemi
 */

#ifndef WLR_TYPES_FX_CLIPPED_REGION_H
#define WLR_TYPES_FX_CLIPPED_REGION_H

#include <stdbool.h>
#include <stdint.h>
#include <wlr/util/box.h>

// uint16_t is a reasonable enough range for corner radius
// and makes it 8 bytes wide, making it cheap with optimisations
// Note: layout is on purpose to be clockwise
struct fx_corner_radii {
	uint16_t top_left;
	uint16_t top_right;
	uint16_t bottom_right;
	uint16_t bottom_left;
};

#define CORNER_RADIUS_MAX (UINT16_MAX)

static inline uint16_t corner_radius_clamp(int radius) {
	if (radius <= 0) {
		return 0;
	}

	if (radius > CORNER_RADIUS_MAX) {
		return CORNER_RADIUS_MAX;
	}

	return radius;
}

static inline struct fx_corner_radii corner_radii_new(int top_left, int top_right, int bottom_right, int bottom_left) {
	return (struct fx_corner_radii) {
		corner_radius_clamp(top_left),
		corner_radius_clamp(top_right),
		corner_radius_clamp(bottom_right),
		corner_radius_clamp(bottom_left),
	};
}

static inline struct fx_corner_radii corner_radii_all(int radius) {
	return corner_radii_new(radius, radius, radius, radius);
}

static inline struct fx_corner_radii corner_radii_none(void) {
	return corner_radii_all(0);
}

/*
 * Float precision, used when rendering: the radii are scaled and mapped for
 * the output transform, which the integer type cannot carry.
 */
struct fx_corner_fradii {
	float top_left;
	float top_right;
	float bottom_right;
	float bottom_left;
};

bool fx_corner_fradii_is_empty(const struct fx_corner_fradii *corners);

struct fx_corner_fradii fx_corner_radii_scale(struct fx_corner_radii, float scale);

/* An area cut out of a box, e.g. the hole of a rounded border */
struct clipped_fregion {
	struct wlr_box area;
	struct fx_corner_fradii corners;
};

static inline bool clipped_fregion_is_valid(const struct clipped_fregion *fregion) {
	return !fx_corner_fradii_is_empty(&fregion->corners) && !wlr_box_empty(&fregion->area);
}

#define corner_radii_func(name, tl, tr, br, bl) \
	static inline struct fx_corner_radii corner_radii_##name(int radius) { \
		return corner_radii_new(tl, tr, br, bl); \
	}

corner_radii_func(top, radius, radius, 0, 0)
corner_radii_func(bottom, 0, 0, radius, radius)
corner_radii_func(left, radius, 0, 0, radius)
corner_radii_func(right, 0, radius, radius, 0)

/**
 * Corner radii of a box that sits on an output, e.g. a layer surface: the
 * corners that do not touch the output's edge keep their radius, the ones
 * that do get none. Rounding a corner at the edge of the screen cuts a notch
 * of the backdrop into it, and a box covering the whole output (the
 * wallpaper) would then keep no rounding at all. A corner that reaches or
 * overhangs the edge counts as touching it. An empty box or output returns no
 * radii.
 */
struct fx_corner_radii fx_layer_corner_radii(struct wlr_box box,
	struct wlr_box output_box, struct fx_corner_radii radii);

struct fx_corner_radii fx_corner_radii_extend(struct fx_corner_radii corners, int extend);

void fx_corner_radii_transform(enum wl_output_transform transform,
	struct fx_corner_radii *corners);

bool fx_corner_radii_eq(struct fx_corner_radii lhs, struct fx_corner_radii rhs);

/**
 * Retains the corner values from `input` based on if the corresponding corner value in `filter` is non-zero
 *
 * This can be compared to an `AND` operation
 */
static inline struct fx_corner_radii fx_corner_radii_filter(struct fx_corner_radii input, struct fx_corner_radii filter) {
	return corner_radii_new(
		input.top_left && filter.top_left ? input.top_left : 0,
		input.top_right && filter.top_right ? input.top_right : 0,
		input.bottom_right && filter.bottom_right ? input.bottom_right : 0,
		input.bottom_left && filter.bottom_left ? input.bottom_left : 0
	);
}

/**
 * Picks the value of the corner from `lhs` if non-zero, otherwise picks the corner value from `rhs`
 *
 * This can be compared to an `OR` operation
 */
static inline struct fx_corner_radii fx_corner_radii_pick(struct fx_corner_radii lhs, struct fx_corner_radii rhs) {
	return corner_radii_new(
		lhs.top_left ? lhs.top_left : rhs.top_left,
		lhs.top_right ? lhs.top_right : rhs.top_right,
		lhs.bottom_right ? lhs.bottom_right : rhs.bottom_right,
		lhs.bottom_left ? lhs.bottom_left : rhs.bottom_left
	);
}

bool fx_corner_radii_is_empty(const struct fx_corner_radii* corners);

// A node-relative "hole": the area (with its own corner radii) is cut out
// of the node when rendering, e.g. to draw only the ring of a rounded border.
struct clipped_region {
	struct wlr_box area;
	struct fx_corner_radii corners;
};

struct clipped_region clipped_region_get_default(void);

#endif // !WLR_TYPES_FX_CLIPPED_REGION_H
