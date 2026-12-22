/*
 * A colour filter: the texture's colour bent before it is blended.
 *
 * The three knobs are the ones a window wants, and each one's neutral value is
 * 1, so the identity is a filter that changes nothing and a compositor that
 * does not ask for one draws the texture the way it always did.
 *
 * The order is fixed — contrast, brightness, saturation — and it is the one
 * that reads as "make it darker without making it flatter": a saturation has to
 * see the colours the brightness produced, and a contrast around 0.5 has to see
 * the colours the texture has.
 *
 * The alpha is not touched: a filter changes what a window looks like, not what
 * is visible through it. The result is clamped to the cube before it is
 * premultiplied, because a contrast above 1 pushes colours past white.
 *
 * A negative contrast reflects the colours around the middle grey, so -1 is
 * the inverse (1 - colour) and composes with the other two knobs.
 */

#ifndef WLR_TYPES_FX_COLOR_FILTER_H
#define WLR_TYPES_FX_COLOR_FILTER_H

#include <stdbool.h>

struct fx_color_filter {
	/* 0 is grey, 1 (the default) is untouched, above 1 is more colourful. */
	float saturation;
	/* A multiplier on the colour, 1 (the default) is untouched, 0 is black. */
	float brightness;
	/* Around the middle grey: 1 (the default) is untouched, 0 is a flat 0.5,
	 * above 1 spreads the colours apart and -1 is the inverse (1 - colour). */
	float contrast;
};

#define FX_COLOR_FILTER_NONE ((struct fx_color_filter){ 1.0f, 1.0f, 1.0f })

static inline bool fx_color_filter_is_identity(const struct fx_color_filter *filter) {
	if (filter == NULL) {
		return true;
	}
	return filter->saturation == 1.0f && filter->brightness == 1.0f &&
		filter->contrast == 1.0f;
}

#endif
