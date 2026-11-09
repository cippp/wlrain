#ifndef WLR_RENDER_FX_ANIMATION_H
#define WLR_RENDER_FX_ANIMATION_H

#include <stdbool.h>

#include <wlr/render/fx_effect.h>

struct fx_slot;
struct wlr_box;
struct wlr_scene_node;

/* Draws one animation slot over @box, in framebuffer coordinates */
typedef void (*fx_animation_draw_fn)(void *ctx, const struct fx_slot *slot,
	const struct wlr_box *box);

/* Calls @draw for every animation slot of @node and its children, with the box
 * the slot covers. The two renderers draw a slot differently, but they have to
 * agree on where it lands: a node's box is its buffer for a buffer node and its
 * bounding box for a tree, in the scene output's coordinates. */
void fx_animation_walk(struct wlr_scene_node *node, fx_animation_draw_fn draw,
	void *ctx);

/* The factor a built-in fade multiplies the frame by at @progress, clamped to
 * [0, 1]. Returns false for the built-ins that are not a fade: the Vulkan pass
 * draws the fades from this, and has no equivalent for the rest. */
bool fx_animation_fade_factor(enum fx_animation_builtin builtin,
	float progress, float *factor);

#endif
