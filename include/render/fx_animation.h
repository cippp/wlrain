#ifndef WLR_RENDER_FX_ANIMATION_H
#define WLR_RENDER_FX_ANIMATION_H

#include <stdbool.h>

#include <pixman.h>
#include <wlr/render/fx_effect.h>

struct fx_slot;
struct wlr_box;
struct wlr_scene_node;

/* Draws one animation slot over @box, in framebuffer coordinates. @clip is the
 * region where the node itself is visible in the frame (the union of its leaves'
 * visible regions, in the same coordinates): the slot may only rework those
 * pixels, not the ones a node above it drew there. */
typedef void (*fx_animation_draw_fn)(void *ctx, const struct fx_slot *slot,
	const struct wlr_box *box, const pixman_region32_t *clip);

/* Calls @draw for every animation slot of @node and its children, with the box
 * the slot covers and the visible region of the node. The two renderers draw a
 * slot differently, but they have to agree on where it lands: a node's box is
 * its buffer for a buffer node and its bounding box for a tree, in the scene
 * output's coordinates. A node with no visible pixels (one that is disabled or
 * entirely covered by a node above it) has no slots drawn. */
void fx_animation_walk(struct wlr_scene_node *node, fx_animation_draw_fn draw,
	void *ctx);

/* What a built-in animation does to the node's box at @progress, clamped to
 * [0, 1]: the factor the box's colors are multiplied by (@factor, 1 = unchanged)
 * and the scale the box is sampled with around its middle (@scale_x, @scale_y,
 * 1 = unchanged). The two are separate because a fade is the first and the
 * squash is the second; both are 1 where the animation changes nothing.
 * `squash` and `edge_fade` are the squash's own knobs (see
 * fx_animation_parameters): `edge_fade` comes back in @edge_fade, 0 for every
 * other built-in.
 *
 * Returns false for a built-in that is not one of those, i.e. one this API
 * cannot express: the Vulkan pass, which draws from these numbers instead of a
 * program, skips it. */
bool fx_animation_builtin_at(enum fx_animation_builtin builtin, float progress,
	float squash, float edge_fade, float *factor, float *scale_x,
	float *scale_y, float *out_edge_fade);

#endif
