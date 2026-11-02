#ifndef WLR_RENDER_FX_SHADOW_H
#define WLR_RENDER_FX_SHADOW_H

#include <math.h>
#include <stdbool.h>

#include <wlr/types/fx/clipped_region.h>
#include <wlr/util/box.h>

/*
 * The part of a box shadow that does not have to be rasterised at all.
 *
 * The box_shadow shader cuts the client's own rounded rect out of the shadow,
 * so a fragment inside it is paid for and then thrown away — on a 900x600
 * window that is over 90% of the shadow's fragments, each one an erf-based
 * Gaussian integral. The cutout is zero from one pixel inside its edge
 * (smoothstep(-1, 0, dist)), so the rectangle that can be skipped is the
 * clipped region inset by the largest corner radius plus two pixels: the
 * corners of that rectangle lie inside the arcs (an inset of r*(1 - 1/sqrt2)
 * would already do), and the edges are well past the anti-aliasing band.
 *
 * Returns false when there is no cutout — then the whole box is shadow — or
 * when the inset leaves nothing, so the caller draws the box as before.
 */
static inline bool fx_shadow_cutout_rect(const struct clipped_fregion *cutout,
		struct wlr_box *out) {
	if (wlr_box_empty(&cutout->area)) {
		return false;
	}

	float radius = fmaxf(fmaxf(cutout->corners.top_left, cutout->corners.top_right),
		fmaxf(cutout->corners.bottom_left, cutout->corners.bottom_right));
	int inset = (int)ceilf(radius) + 2;
	if (cutout->area.width - 2 * inset <= 0 ||
			cutout->area.height - 2 * inset <= 0) {
		return false;
	}

	*out = (struct wlr_box) {
		.x = cutout->area.x + inset,
		.y = cutout->area.y + inset,
		.width = cutout->area.width - 2 * inset,
		.height = cutout->area.height - 2 * inset,
	};
	return true;
}

#endif // WLR_RENDER_FX_SHADOW_H
