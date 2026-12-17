#ifndef TYPES_WLR_SCENE_H
#define TYPES_WLR_SCENE_H

#include <wlr/types/wlr_scene.h>

struct wlr_scene *scene_node_get_root(struct wlr_scene_node *node);

bool scene_node_get_extents(struct wlr_scene_node *node, struct wlr_box *box);

/* Re-damage a node whose extents changed while its geometry did not: a slot
 * with an `expand` was added, changed or removed (see
 * wlr_scene_node_animation_expand()). */
void scene_node_damage_extents(struct wlr_scene_node *node);

void scene_node_get_size(struct wlr_scene_node *node, int *width, int *height);

/* The region where a node itself is visible in the frame: the union over its
 * enabled leaves of their visible regions (the part of the node the render
 * list actually draws, after the nodes above it took their opaque areas). A
 * slot applied after the frame must clip to this, or it reworks pixels that
 * belong to another node. */
void scene_node_get_visible_region(struct wlr_scene_node *node,
	pixman_region32_t *region);

/* Whether the node draws nothing and is therefore left out of the render list:
 * a transparent rect, an empty buffer, a blur with no alpha, a shadow with no
 * alpha (turned off by colour rather than destroyed). Direct scanout requires a
 * frame with a single entry, so an invisible node must not count as one. */
bool scene_node_is_invisible(struct wlr_scene_node *node);

typedef bool (*scene_node_box_iterator_func_t)(struct wlr_scene_node *node,
	int sx, int sy, void *data);

bool scene_nodes_in_box(struct wlr_scene_node *node, struct wlr_box *box,
	scene_node_box_iterator_func_t iterator, void *user_data);

void scene_surface_set_clip(struct wlr_scene_surface *surface, struct wlr_box *clip);

/* ---- Direct scanout ---- */

/* Everything the frame's drawing needs. Built once per frame; the scanout
 * decision reads the transform and the scene output (and, through the render
 * list entry, the node). Here rather than in wlr_scene.c because the test builds
 * one by hand (test/test_scanout.c). */
struct render_data {
	enum wl_output_transform transform;
	float scale;
	struct wlr_box logical;
	int trans_width, trans_height;

	struct wlr_scene_output *output;

	struct wlr_render_pass *render_pass;
	pixman_region32_t damage;

	// Set when the frame has an active blur node (or a dirty optimized blur
	// node), so the optimized blur node knows it may refresh its cache
	bool has_blur;
};

struct render_list_entry {
	struct wlr_scene_node *node;
	bool highlight_transparent_region;
	int x, y;
};

enum scene_direct_scanout_result {
	// This scene node is not a candidate for scanout
	SCANOUT_INELIGIBLE,

	// This scene node is a candidate for scanout, but is currently
	// incompatible due to e.g. buffer mismatch, and if possible we'd like to
	// resolve this incompatibility.
	SCANOUT_CANDIDATE,

	// Scanout is successful.
	SCANOUT_SUCCESS,
};

/* Whether one entry of the render list can be handed to the backend as it is.
 * The caller only tries this when the list holds a single entry; the function
 * refuses everything that would look different on screen than it does in the
 * frame, e.g. a buffer node with corner radii, which are attributes of the node
 * and that single-entry check cannot see. */
enum scene_direct_scanout_result scene_entry_try_direct_scanout(
	struct render_list_entry *entry, struct wlr_output_state *state,
	const struct render_data *data);

#endif
