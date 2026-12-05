/*
 * A vignette: a draw darkened towards the edges of its box.
 *
 * The one effect of the "over the whole screen" family that needs no
 * composition of its own: drawn as a fullscreen rect it darkens the corners of
 * whatever is already in the pass, and with the falloff disabled or the
 * strength at 0 it is the plain rect it is drawn with.
 *
 * The distances are fractions of the box's half-size, measured from its
 * centre: 0 is the centre, 1 is the middle of an edge, and the corners of the
 * box are at the square root of 2 (a circle of radius 1 is inscribed in the
 * box, which is what a vignette usually follows).
 */

#ifndef WLR_TYPES_FX_VIGNETTE_H
#define WLR_TYPES_FX_VIGNETTE_H

#include <stdbool.h>

struct fx_vignette {
	/* How much of the draw's alpha is taken away at `outer`: 0 (the default)
	 * is off, 1 is nothing left at all. */
	float strength;
	/* Where the darkening starts: inside this the draw is untouched. */
	float inner;
	/* Where it is at full `strength`. Not above `inner` is a hard edge at
	 * `inner`: strength 1 with both at 0 is a uniform dim of the whole box. */
	float outer;
};

#define FX_VIGNETTE_NONE ((struct fx_vignette){ 0 })

static inline bool fx_vignette_is_empty(struct fx_vignette vignette) {
	return !(vignette.strength > 0.0f);
}

#endif
