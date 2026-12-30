/*
 * The part of a blur an effect pass decides before it draws anything.
 *
 * Both renderers have to answer the same three questions — is the effect on at
 * all, which pixels does it read, and does it sample the cached backdrop or run
 * the chain — and answering them differently is how the two drift apart. This
 * is the one copy of that policy; the renderers keep only what is theirs: the
 * buffers, the shaders and the draws.
 *
 * Internal, like render/fx_failures.h: not installed, not part of the public
 * API.
 */

#ifndef RENDER_FX_BLUR_H
#define RENDER_FX_BLUR_H

#include <pixman.h>
#include <stdbool.h>

#include <wlr/render/pass.h>
#include <wlr/types/fx/blur_data.h>

struct fx_blur_plan {
	/* The parameters after the strength has been applied. */
	struct blur_data blur_data;
	/* What the chain has to read: the node's clip expanded by the blur's
	 * reach, in buffer coordinates. Empty when the node is off the buffer. */
	pixman_region32_t damage;
	/* The node asked for the cache and the strength the parameters were tuned
	 * for; carried here so fx_blur_plan_set_cache() can finish the decision. */
	bool want_cache;
	float blur_strength;
	/* The optimized blur node has filled its cache for this output size. */
	bool use_cache;
	/* ...and at full strength that cache *is* the result, so the chain can be
	 * skipped; below it, the clean source saved with the cache is re-blurred. */
	bool sample_cache;
};

/*
 * Returns false when the effect is disabled (no passes, no radius, or no
 * strength), in which case the caller counts a skipped effect and draws
 * nothing. On true the caller must call fx_blur_plan_finish().
 */
bool fx_blur_plan_init(struct fx_blur_plan *plan,
	const struct wlr_blur_options *options, int width, int height);

/*
 * cache_valid is the renderer's answer to "does the cache hold a backdrop for
 * this output size", which is the only part it knows better. It is a separate
 * call because a renderer only knows that after it has looked at the output,
 * which it must not do before the effect is known to be on.
 */
void fx_blur_plan_set_cache(struct fx_blur_plan *plan, bool cache_valid);

void fx_blur_plan_finish(struct fx_blur_plan *plan);

/* The same decision for wlr_render_pass_add_optimized_blur(): the parameters,
 * and the region to blur (the node's destination box). */
struct fx_blur_cache_plan {
	struct blur_data blur_data;
	pixman_region32_t clip;
};

bool fx_blur_cache_plan_init(struct fx_blur_cache_plan *plan,
	const struct wlr_blur_cache_options *options);

void fx_blur_cache_plan_finish(struct fx_blur_cache_plan *plan);

enum fx_blur_step_kind {
	FX_BLUR_STEP_DOWN,
	FX_BLUR_STEP_UP,
	/* One of the box kind's in-place passes, at the deepest level */
	FX_BLUR_STEP_BOX,
};

/*
 * The name of the Tracy zone for one step of the chain, with the level in it:
 * `blur_downscale_0` reads the source and writes level 1, `blur_downscale_k`
 * reads level k, `blur_upscale_k` writes level k, `blur_box_k` is a box pass
 * at level k. Without the level every downscale of a chain is the same zone,
 * and the first one (which reads the full-size source) hides the small ones
 * behind it. The level is clamped: a chain longer than the table gets the
 * plain name.
 */
const char *fx_blur_step_zone_name(enum fx_blur_step_kind kind, int level);

#endif // RENDER_FX_BLUR_H
