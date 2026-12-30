#include <stdbool.h>

#include <wlr/render/interface.h>
#include <wlr/render/pass.h>
#include <wlr/types/fx/blur_data.h>
#include <wlr/util/box.h>
#include <wlr/util/region.h>

#include "render/fx_blur.h"

bool fx_blur_plan_init(struct fx_blur_plan *plan,
		const struct wlr_blur_options *options, int width, int height) {
	plan->want_cache = options->use_optimized_blur;
	plan->blur_strength = options->blur_strength;
	plan->use_cache = false;
	plan->sample_cache = false;
	plan->blur_data = blur_data_apply_strength(
		(struct blur_data *)options->blur_data, options->blur_strength);
	if (options->blur_strength <= 0.0f ||
			!is_scene_blur_enabled(&plan->blur_data)) {
		return false;
	}

	/* The blur reads pixels from further out than the node it is drawn for, so
	 * the region the chain has to cover is the node expanded by the blur size,
	 * kept inside the buffer. It is the node's own box and not the clip it is
	 * drawn with: the clip is the damage in a partial frame, and a chain run
	 * over a smaller region did not reproduce a run over the whole node — the
	 * same scene state came out up to 4 LSB apart depending on how the frame
	 * had been damaged (dwl's `damage_blur`: the band next to a window that
	 * leaves from a position that straddles the node's edge). With the box, the
	 * chain sees the same input for the same state whatever the damage was.
	 * What the difference is caused by is not established yet (TODO.md keeps
	 * the measurements); the pixels outside the clip are drawn over by the
	 * nodes above the blur, and the drawing itself stays inside the clip. */
	pixman_region32_init(&plan->damage);
	struct wlr_box box;
	wlr_render_texture_options_get_dst_box(&options->base, &box);
	if (!wlr_box_empty(&box)) {
		pixman_region32_init_rect(&plan->damage, box.x, box.y,
			box.width, box.height);
	} else if (options->base.clip != NULL) {
		pixman_region32_copy(&plan->damage, options->base.clip);
	} else {
		pixman_region32_init_rect(&plan->damage, 0, 0, width, height);
	}
	wlr_region_expand(&plan->damage, &plan->damage,
		blur_data_calc_size(&plan->blur_data));
	pixman_region32_intersect_rect(&plan->damage, &plan->damage, 0, 0,
		width, height);

	return true;
}

void fx_blur_plan_set_cache(struct fx_blur_plan *plan, bool cache_valid) {
	plan->use_cache = plan->want_cache && cache_valid;
	plan->sample_cache = plan->use_cache && plan->blur_strength >= 1.0f;
}

void fx_blur_plan_finish(struct fx_blur_plan *plan) {
	pixman_region32_fini(&plan->damage);
}

bool fx_blur_cache_plan_init(struct fx_blur_cache_plan *plan,
		const struct wlr_blur_cache_options *options) {
	/* The cache is always the full-strength backdrop; a node that wants less
	 * re-blurs the clean source with its own strength. */
	plan->blur_data = blur_data_apply_strength(
		(struct blur_data *)options->blur_data, 1.0f);
	if (!is_scene_blur_enabled(&plan->blur_data)) {
		return false;
	}

	struct wlr_box box;
	wlr_render_texture_options_get_dst_box(&options->base, &box);
	if (wlr_box_empty(&box)) {
		return false;
	}

	pixman_region32_init_rect(&plan->clip, box.x, box.y, box.width,
		box.height);
	return true;
}

void fx_blur_cache_plan_finish(struct fx_blur_cache_plan *plan) {
	pixman_region32_fini(&plan->clip);
}

const char *fx_blur_step_zone_name(enum fx_blur_step_kind kind, int level) {
	static const char *const downscale_names[] = {
		"blur_downscale_0", "blur_downscale_1", "blur_downscale_2",
		"blur_downscale_3", "blur_downscale_4", "blur_downscale_5",
	};
	static const char *const upscale_names[] = {
		"blur_upscale_0", "blur_upscale_1", "blur_upscale_2",
		"blur_upscale_3", "blur_upscale_4", "blur_upscale_5",
	};
	static const char *const box_names[] = {
		"blur_box_0", "blur_box_1", "blur_box_2",
		"blur_box_3", "blur_box_4", "blur_box_5",
	};
	const char *const *names = kind == FX_BLUR_STEP_DOWN ? downscale_names :
		(kind == FX_BLUR_STEP_BOX ? box_names : upscale_names);
	const char *fallback = kind == FX_BLUR_STEP_DOWN ? "blur_downscale" :
		(kind == FX_BLUR_STEP_BOX ? "blur_box" : "blur_upscale");

	if (level < 0 || level >= (int)(sizeof(downscale_names) /
			sizeof(downscale_names[0]))) {
		return fallback;
	}
	return names[level];
}
