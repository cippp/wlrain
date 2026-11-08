/*
 * Ported from scenefx (https://github.com/wlrfx/scenefx), MIT licensed.
 */

#include <string.h>
#include <wlr/types/fx/gradient.h>

bool fx_gradient_compare_equal(const struct fx_gradient *lhs,
		const struct fx_gradient *rhs) {
	if (lhs->kind != rhs->kind || lhs->blend != rhs->blend ||
			lhs->colors_size != rhs->colors_size) {
		return false;
	}

	if (lhs->range.x != rhs->range.x || lhs->range.y != rhs->range.y ||
			lhs->range.width != rhs->range.width ||
			lhs->range.height != rhs->range.height) {
		return false;
	}

	switch (lhs->kind) {
	case FX_GRADIENT_LINEAR:
		if (lhs->angle != rhs->angle) {
			return false;
		}
		break;
	case FX_GRADIENT_RADIAL:
		if (lhs->origin[0] != rhs->origin[0] ||
				lhs->origin[1] != rhs->origin[1]) {
			return false;
		}
		break;
	case FX_GRADIENT_CONIC:
		if (lhs->angle != rhs->angle ||
				lhs->origin[0] != rhs->origin[0] ||
				lhs->origin[1] != rhs->origin[1]) {
			return false;
		}
		break;
	}

	int32_t colors_size = lhs->colors_size;
	if (colors_size > FX_GRADIENT_MAX_COLORS) {
		colors_size = FX_GRADIENT_MAX_COLORS;
	}
	if (colors_size < 0) {
		colors_size = 0;
	}

	if (colors_size > 0 && (lhs->colors == NULL || rhs->colors == NULL)) {
		return lhs->colors == rhs->colors;
	}

	return memcmp(lhs->colors, rhs->colors,
		sizeof(float) * 4 * (size_t)colors_size) == 0;
}
