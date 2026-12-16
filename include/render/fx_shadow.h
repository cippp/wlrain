#ifndef WLR_RENDER_FX_SHADOW_H
#define WLR_RENDER_FX_SHADOW_H

#include <math.h>
#include <stdbool.h>

#include <wlr/types/fx/clipped_region.h>
#include <wlr/util/box.h>

/*
 * The part of a rounded rect cut out by its clipped region that does not have
 * to be rasterised at all. Used by the box shadow and by a rounded border ring
 * (a solid or gradient rect clipped to a hole).
 *
 * The shader cuts the clipped region out of the draw, so a fragment inside it
 * is paid for and then thrown away — for a 900x600 box shadow that is over 90%
 * of its fragments, each one an erf-based Gaussian integral. The cutout is
 * zero from one pixel inside its edge (smoothstep(-1, 0, dist)), so the
 * rectangle that can be skipped is the clipped region inset by the largest
 * corner radius plus two pixels: the corners of that rectangle lie inside the
 * arcs (an inset of r*(1 - 1/sqrt2) would already do), and the edges are well
 * past the anti-aliasing band.
 *
 * Returns false when there is no cutout — then the whole box is drawn — or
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
