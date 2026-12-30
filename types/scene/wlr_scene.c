#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/backend.h>
#include <wlr/render/swapchain.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/render/fx_effect.h>
#include <wlr/render/tracy.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_color_management_v1.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/fx/warp.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>
#include <wlr/util/transform.h>
#include "render/color.h"
#include "render/gles2.h"
#include "types/wlr_output.h"
#include "types/wlr_scene.h"
#include "util/array.h"
#include "util/env.h"
#include "util/time.h"

#include <wlr/config.h>

#if WLR_HAS_XWAYLAND
#include <wlr/xwayland/xwayland.h>
#endif

#define DMABUF_FEEDBACK_DEBOUNCE_FRAMES  30
#define HIGHLIGHT_DAMAGE_FADEOUT_TIME   250

static void invalidate_blur_nodes(struct wlr_scene *scene);

static bool rect_fill_is_opaque(const struct wlr_scene_rect *rect);

// Defined below, with the warp's mesh: the node's bounding box needs it before
static struct wlr_box scene_rect_warp_bounds(struct wlr_scene_rect *scene_rect);
static struct wlr_box scene_blur_warp_bounds(struct wlr_scene_blur *scene_blur);
static struct wlr_box scene_shadow_warp_bounds(struct wlr_scene_shadow *shadow);
static struct wlr_box scene_shadow_bounds(const struct wlr_scene_shadow *shadow);
static struct wlr_box scene_buffer_warp_bounds(
	struct wlr_scene_buffer *scene_buffer);
static struct wlr_box scene_warp_box_bounds(struct wlr_fx_warp *warp,
	int warp_x, int warp_y, int width, int height,
	const struct wlr_box *clip);
static bool scene_warp_box_mesh(struct wlr_fx_warp *warp, int warp_x,
	int warp_y, int width, int height, const struct wlr_box *clip,
	enum wl_output_transform transform,
	struct wlr_fx_mesh_vertex *verts, struct wlr_fx_mesh *mesh);
static bool rect_fill_is_invisible(const struct wlr_scene_rect *rect);
static bool rect_fill_is_black(const struct wlr_scene_rect *rect);

struct wlr_scene_tree *wlr_scene_tree_from_node(struct wlr_scene_node *node) {
	assert(node->type == WLR_SCENE_NODE_TREE);
	struct wlr_scene_tree *tree = wl_container_of(node, tree, node);
	return tree;
}

struct wlr_scene_rect *wlr_scene_rect_from_node(struct wlr_scene_node *node) {
	assert(node->type == WLR_SCENE_NODE_RECT);
	struct wlr_scene_rect *rect = wl_container_of(node, rect, node);
	return rect;
}

struct wlr_scene_buffer *wlr_scene_buffer_from_node(
		struct wlr_scene_node *node) {
	assert(node->type == WLR_SCENE_NODE_BUFFER);
	struct wlr_scene_buffer *buffer = wl_container_of(node, buffer, node);
	return buffer;
}

struct wlr_scene *scene_node_get_root(struct wlr_scene_node *node) {
	struct wlr_scene_tree *tree;
	if (node->type == WLR_SCENE_NODE_TREE) {
		tree = wlr_scene_tree_from_node(node);
	} else {
		tree = node->parent;
	}

	while (tree->node.parent != NULL) {
		tree = tree->node.parent;
	}
	struct wlr_scene *scene = wl_container_of(tree, scene, tree);
	return scene;
}

static void scene_node_invalidate_bounding_box(struct wlr_scene_node *node) {
	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *tree = wlr_scene_tree_from_node(node);
		tree->bounding_box_valid = false;
		tree->bounding_box = (struct wlr_box){0};
	}

	if (node->parent && node->parent->bounding_box_valid) {
		scene_node_invalidate_bounding_box(&node->parent->node);
	}
}

// A line for every entry the renderer drops, and every buffer whose visible
// region an update emptied: the pixels cannot say why a window is not there,
// and this says whether the node was visible at all. Off unless the compositor
// turns it on at run time, or the test environment asks for it
static bool render_log;
// A count, not a switch: a run of frames logged whole says what a frame was
// made of, and an idle compositor logs nothing at all
static int render_log_frames;

void wlr_scene_set_render_log(int frames) {
	render_log = frames != 0;
	render_log_frames = frames > 1 ? frames : 0;
}

static bool scene_debug_on(void) {
	return render_log || getenv("WET_DEBUG_RENDER") != NULL;
}

// What the node's effect programs draw outside its own box, on all four sides:
// a slot can grow over the edges (see wlr_scene_node_animation_expand()). The
// damage, the visibility and the hit testing use the grown box; drawing keeps
// the node's own, or the texture would be stretched.
static void scene_node_grow_box_by_animation(struct wlr_scene_node *node,
		struct wlr_box *box) {
	int expand = wlr_scene_node_animation_expand(node);
	if (expand <= 0) {
		return;
	}
	box->x -= expand;
	box->y -= expand;
	box->width += 2 * expand;
	box->height += 2 * expand;
}

static bool scene_node_get_bounding_box(struct wlr_scene_node *node,
		struct wlr_box *box);

// The node's own box: its size in its own pixels, at its own origin, before
// anything an effect draws outside it. The damage, the visibility and the hit
// testing want the grown box (see scene_node_get_bounding_box()); drawing keeps
// this one, or the shape a warp made would be stretched into the bulge
static bool scene_node_get_own_box(struct wlr_scene_node *node,
		struct wlr_box *box) {
	*box = (struct wlr_box){0};
	if (!node->enabled) {
		return false;
	}

	switch (node->type) {
	case WLR_SCENE_NODE_TREE:;
		struct wlr_scene_tree *scene_tree = wlr_scene_tree_from_node(node);
		if (!scene_tree->bounding_box_valid) {
			struct wlr_scene_node *child;
			scene_tree->bounding_box = (struct wlr_box){0};

			wl_list_for_each(child, &scene_tree->children, link) {
				struct wlr_box child_box;
				scene_node_get_bounding_box(child, &child_box);
				child_box.x += child->x;
				child_box.y += child->y;
				wlr_box_bounds(&scene_tree->bounding_box,
						&scene_tree->bounding_box, &child_box);
			}

			scene_tree->bounding_box_valid = true;
		}
		wlr_box_bounds(box, box, &scene_tree->bounding_box);
		break;
	case WLR_SCENE_NODE_BUFFER:;
		struct wlr_scene_buffer *scene_buffer = wlr_scene_buffer_from_node(node);
		struct wlr_box buffer_box = {0};
		if (scene_buffer->dst_width > 0 && scene_buffer->dst_height > 0) {
			// TODO: If dst size is set without a buffer, does that mean that
			// the buffer should have extents?
			buffer_box.width = scene_buffer->dst_width;
			buffer_box.height = scene_buffer->dst_height;
		} else {
			buffer_box.width = scene_buffer->buffer_width;
			buffer_box.height = scene_buffer->buffer_height;
			wlr_output_transform_coords(scene_buffer->transform,
					&buffer_box.width, &buffer_box.height);
		}
		wlr_box_bounds(box, box, &buffer_box);
		break;
	case WLR_SCENE_NODE_RECT:;
		struct wlr_scene_rect *scene_rect = wlr_scene_rect_from_node(node);
		struct wlr_box rect_box = {
			.width = scene_rect->width,
			.height = scene_rect->height,
		};
		wlr_box_bounds(box, box, &rect_box);
		break;
	case WLR_SCENE_NODE_BLUR:;
		struct wlr_scene_blur *scene_blur = wlr_scene_blur_from_node(node);
		struct wlr_box blur_box = {
			.width = scene_blur->width,
			.height = scene_blur->height,
		};
		wlr_box_bounds(box, box, &blur_box);
		break;
	case WLR_SCENE_NODE_OPTIMIZED_BLUR:;
		struct wlr_scene_optimized_blur *scene_oblur = wlr_scene_optimized_blur_from_node(node);
		struct wlr_box oblur_box = {
			.width = scene_oblur->width,
			.height = scene_oblur->height,
		};
		wlr_box_bounds(box, box, &oblur_box);
		break;
	case WLR_SCENE_NODE_SHADOW:;
		struct wlr_scene_shadow *scene_shadow = wlr_scene_shadow_from_node(node);
		struct wlr_box shadow_box = {
			.width = scene_shadow->width,
			.height = scene_shadow->height,
		};
		wlr_box_bounds(box, box, &shadow_box);
		break;
	}

	return !wlr_box_empty(box);
}

// What the node covers, which is more than its own box when a warp draws it
// outside: the springs pull the shape past the box it came from, and the bulge
// is drawn, so it has to be damaged and hit-tested. The bounds are in the
// node's own pixels, like the model
static bool scene_node_get_bounding_box(struct wlr_scene_node *node,
		struct wlr_box *box) {
	if (!scene_node_get_own_box(node, box)) {
		return false;
	}

	switch (node->type) {
	case WLR_SCENE_NODE_BUFFER:;
		struct wlr_scene_buffer *scene_buffer = wlr_scene_buffer_from_node(node);
		if (scene_buffer->warp != NULL && wlr_fx_warp_is_active(scene_buffer->warp)) {
			struct wlr_box warp_box = scene_buffer_warp_bounds(scene_buffer);
			wlr_box_bounds(box, box, &warp_box);
		}
		break;
	case WLR_SCENE_NODE_RECT:;
		struct wlr_scene_rect *scene_rect = wlr_scene_rect_from_node(node);
		if (scene_rect->warp != NULL && wlr_fx_warp_is_active(scene_rect->warp)) {
			struct wlr_box warp_box = scene_rect_warp_bounds(scene_rect);
			wlr_box_bounds(box, box, &warp_box);
		}
		break;
	case WLR_SCENE_NODE_BLUR:;
		struct wlr_scene_blur *scene_blur = wlr_scene_blur_from_node(node);
		if (scene_blur->warp != NULL && wlr_fx_warp_is_active(scene_blur->warp)) {
			struct wlr_box warp_box = scene_blur_warp_bounds(scene_blur);
			wlr_box_bounds(box, box, &warp_box);
		}
		break;
	case WLR_SCENE_NODE_SHADOW:;
		struct wlr_scene_shadow *scene_shadow = wlr_scene_shadow_from_node(node);
		*box = scene_shadow_bounds(scene_shadow);
		break;
	default:
		break;
	}

	return !wlr_box_empty(box);
}

bool scene_node_get_extents(struct wlr_scene_node *node, struct wlr_box *box) {
	*box = (struct wlr_box){0};
	int lx, ly;
	if (!wlr_scene_node_coords(node, &lx, &ly)) {
		return false;
	}
	if (!scene_node_get_bounding_box(node, box)) {
		return false;
	}
	scene_node_grow_box_by_animation(node, box);
	box->x += lx;
	box->y += ly;
	return true;
}

bool wlr_scene_node_get_extents(struct wlr_scene_node *node, struct wlr_box *box) {
	return scene_node_get_extents(node, box);
}

static void scene_node_init(struct wlr_scene_node *node,
		enum wlr_scene_node_type type, struct wlr_scene_tree *parent) {
	*node = (struct wlr_scene_node){
		.type = type,
		.parent = parent,
		.enabled = true,
		.accepts_input = true,
	};

	scene_node_invalidate_bounding_box(node);

	wl_list_init(&node->link);

	wl_signal_init(&node->events.destroy);
	pixman_region32_init(&node->visible);

	if (parent != NULL) {
		wl_list_insert(parent->children.prev, &node->link);
	}

	wlr_addon_set_init(&node->addons);
}

struct highlight_region {
	pixman_region32_t region;
	struct timespec when;
	struct wl_list link;
};

static void scene_buffer_set_buffer(struct wlr_scene_buffer *scene_buffer,
	struct wlr_buffer *buffer);
static void scene_buffer_set_texture(struct wlr_scene_buffer *scene_buffer,
	struct wlr_texture *texture);

void wlr_scene_node_destroy(struct wlr_scene_node *node) {
	if (node == NULL) {
		return;
	}

	// We want to call the destroy listeners before we do anything else
	// in case the destroy signal would like to remove children before they
	// are recursively destroyed.
	wl_signal_emit_mutable(&node->events.destroy, NULL);
	wlr_addon_set_finish(&node->addons);

	wlr_scene_node_set_enabled(node, false);

	struct wlr_scene *scene = scene_node_get_root(node);
	if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_buffer *scene_buffer = wlr_scene_buffer_from_node(node);

		scene_buffer_set_buffer(scene_buffer, NULL);
		scene_buffer_set_texture(scene_buffer, NULL);
		pixman_region32_fini(&scene_buffer->opaque_region);
		wlr_drm_syncobj_timeline_unref(scene_buffer->wait_timeline);

		assert(wl_list_empty(&scene_buffer->events.outputs_update.listener_list));
		assert(wl_list_empty(&scene_buffer->events.output_sample.listener_list));
		assert(wl_list_empty(&scene_buffer->events.frame_done.listener_list));
	} else if (node->type == WLR_SCENE_NODE_BLUR) {
		struct wlr_scene_blur *scene_blur = wlr_scene_blur_from_node(node);
		wl_list_remove(&scene_blur->link);
	} else if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
		struct wlr_scene_optimized_blur *scene_blur =
			wlr_scene_optimized_blur_from_node(node);
		wl_list_remove(&scene_blur->link);
	} else if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *scene_tree = wlr_scene_tree_from_node(node);

		if (scene_tree == &scene->tree) {
			assert(!node->parent);
			struct wlr_scene_output *scene_output, *scene_output_tmp;
			wl_list_for_each_safe(scene_output, scene_output_tmp, &scene->outputs, link) {
				wlr_scene_output_destroy(scene_output);
			}

			wl_list_remove(&scene->linux_dmabuf_v1_destroy.link);
			wl_list_remove(&scene->gamma_control_manager_v1_destroy.link);
			wl_list_remove(&scene->gamma_control_manager_v1_set_gamma.link);
			wl_list_remove(&scene->color_manager_v1_destroy.link);
		} else {
			assert(node->parent);
		}

		struct wlr_scene_node *child, *child_tmp;
		wl_list_for_each_safe(child, child_tmp,
				&scene_tree->children, link) {
			wlr_scene_node_destroy(child);
		}
	}

	assert(wl_list_empty(&node->events.destroy.listener_list));

	wl_list_remove(&node->link);
	pixman_region32_fini(&node->visible);
	free(node);
}

static void scene_tree_init(struct wlr_scene_tree *tree,
		struct wlr_scene_tree *parent) {
	*tree = (struct wlr_scene_tree){0};
	scene_node_init(&tree->node, WLR_SCENE_NODE_TREE, parent);
	wl_list_init(&tree->children);
}

struct wlr_scene *wlr_scene_create(void) {
	struct wlr_scene *scene = calloc(1, sizeof(*scene));
	if (scene == NULL) {
		return NULL;
	}

	scene_tree_init(&scene->tree, NULL);

	wl_list_init(&scene->outputs);
	wl_list_init(&scene->optimized_blur_nodes);
	wl_list_init(&scene->blur_nodes);
	wl_list_init(&scene->popup_xdg_surfaces);
	wl_list_init(&scene->linux_dmabuf_v1_destroy.link);
	wl_list_init(&scene->gamma_control_manager_v1_destroy.link);
	wl_list_init(&scene->gamma_control_manager_v1_set_gamma.link);
	wl_list_init(&scene->color_manager_v1_destroy.link);

	scene->restack_xwayland_surfaces = true;

	const char *debug_damage_options[] = {
		"none",
		"rerender",
		"highlight",
		NULL
	};

	scene->debug_damage_option = env_parse_switch("WLR_SCENE_DEBUG_DAMAGE", debug_damage_options);
	scene->direct_scanout = !env_parse_bool("WLR_SCENE_DISABLE_DIRECT_SCANOUT");
	scene->calculate_visibility = !env_parse_bool("WLR_SCENE_DISABLE_VISIBILITY");
	scene->highlight_transparent_region = env_parse_bool("WLR_SCENE_HIGHLIGHT_TRANSPARENT_REGION");

	return scene;
}

struct wlr_scene_node *wlr_scene_node_snapshot(struct wlr_scene_node *node,
		struct wlr_scene_tree *parent, void *data) {
	if (node == NULL || !node->enabled) {
		return NULL;
	}

	struct wlr_scene_node *copy = NULL;
	switch (node->type) {
	case WLR_SCENE_NODE_TREE: {
		struct wlr_scene_tree *tree = wlr_scene_tree_create(parent);
		if (tree == NULL) {
			return NULL;
		}
		struct wlr_scene_node *child;
		wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children,
				link) {
			wlr_scene_node_snapshot(child, tree, data);
		}
		copy = &tree->node;
		break;
	}
	case WLR_SCENE_NODE_RECT: {
		struct wlr_scene_rect *source = wlr_scene_rect_from_node(node);
		struct wlr_scene_rect *rect = wlr_scene_rect_create(parent,
			source->width, source->height, source->color);
		if (rect == NULL) {
			return NULL;
		}
		wlr_scene_rect_set_corner_radii(rect, source->corners);
		wlr_scene_rect_set_clipped_region(rect, source->clipped_region);
		wlr_scene_rect_set_vignette(rect, source->vignette);
		wlr_scene_rect_set_grain(rect, source->grain);
		if (source->has_gradient) {
			wlr_scene_rect_set_gradient(rect, &source->gradient);
		}
		if (source->warp != NULL) {
			wlr_scene_rect_set_warp(rect, source->warp,
				source->warp_x, source->warp_y);
		}
		copy = &rect->node;
		break;
	}
	case WLR_SCENE_NODE_BUFFER: {
		struct wlr_scene_buffer *source = wlr_scene_buffer_from_node(node);
		struct wlr_scene_buffer *buffer =
			wlr_scene_buffer_create(parent, NULL);
		if (buffer == NULL) {
			return NULL;
		}
		wlr_scene_buffer_set_dest_size(buffer,
			source->dst_width, source->dst_height);
		wlr_scene_buffer_set_opaque_region(buffer, &source->opaque_region);
		wlr_scene_buffer_set_opacity(buffer, source->opacity);
		wlr_scene_buffer_set_force_opaque(buffer, source->force_opaque);
		wlr_scene_buffer_set_filter_mode(buffer, source->filter_mode);
		wlr_scene_buffer_set_transfer_function(buffer,
			source->transfer_function);
		wlr_scene_buffer_set_primaries(buffer, source->primaries);
		wlr_scene_buffer_set_color_encoding(buffer, source->color_encoding);
		wlr_scene_buffer_set_color_range(buffer, source->color_range);
		wlr_scene_buffer_set_source_box(buffer, &source->src_box);
		wlr_scene_buffer_set_transform(buffer, source->transform);
		wlr_scene_buffer_set_corner_radii(buffer, source->corners);
		wlr_scene_buffer_set_color_filter(buffer, &source->color_filter);
		wlr_scene_buffer_set_buffer(buffer, source->buffer);
		if (source->warp != NULL) {
			wlr_scene_buffer_set_warp_at(buffer, source->warp,
				source->warp_x, source->warp_y);
		}
		copy = &buffer->node;
		break;
	}
	default:
		return NULL;
	}

	copy->data = data;
	wlr_scene_node_set_position(copy, node->x, node->y);
	if (node->parent == parent) {
		wlr_scene_node_place_above(copy, node);
	}
	return copy;
}

struct wlr_scene_tree *wlr_scene_tree_create(struct wlr_scene_tree *parent) {
	assert(parent);

	struct wlr_scene_tree *tree = calloc(1, sizeof(*tree));
	if (tree == NULL) {
		return NULL;
	}

	scene_tree_init(tree, parent);
	return tree;
}

static bool _scene_nodes_in_box(struct wlr_scene_node *node, struct wlr_box *box,
		scene_node_box_iterator_func_t iterator, void *user_data, int lx, int ly) {
	if (!node->enabled) {
		return false;
	}

	struct wlr_box bounding_box;
	scene_node_get_bounding_box(node, &bounding_box);
	scene_node_grow_box_by_animation(node, &bounding_box);
	bounding_box.x += lx;
	bounding_box.y += ly;

	if (!wlr_box_intersects(&bounding_box, box)) {
		return false;
	}

	switch (node->type) {
	case WLR_SCENE_NODE_TREE:;
		struct wlr_scene_tree *scene_tree = wlr_scene_tree_from_node(node);
		struct wlr_scene_node *child;
		wl_list_for_each_reverse(child, &scene_tree->children, link) {
			if (_scene_nodes_in_box(child, box, iterator, user_data, lx + child->x, ly + child->y)) {
				return true;
			}
		}
		break;
	case WLR_SCENE_NODE_RECT:
	case WLR_SCENE_NODE_BUFFER:
	case WLR_SCENE_NODE_BLUR:
	case WLR_SCENE_NODE_OPTIMIZED_BLUR:
	case WLR_SCENE_NODE_SHADOW:;
		return iterator(node, lx, ly, user_data);
	}

	return false;
}

bool scene_nodes_in_box(struct wlr_scene_node *node, struct wlr_box *box,
		scene_node_box_iterator_func_t iterator, void *user_data) {
	int x, y;
	wlr_scene_node_coords(node, &x, &y);

	return _scene_nodes_in_box(node, box, iterator, user_data, x, y);
}

static void scene_corner_region_subtract(pixman_region32_t *region, int x, int y,
		int width, int height, const struct fx_corner_radii *radii) {
	if (fx_corner_radii_is_empty(radii)) {
		return;
	}

	int max_radius = width < height ? width : height;
	int tl = radii->top_left < max_radius ? radii->top_left : max_radius;
	int tr = radii->top_right < max_radius ? radii->top_right : max_radius;
	int bl = radii->bottom_left < max_radius ? radii->bottom_left : max_radius;
	int br = radii->bottom_right < max_radius ? radii->bottom_right : max_radius;

	pixman_region32_t corners;
	pixman_region32_init(&corners);
	if (tl > 0) {
		pixman_region32_union_rect(&corners, &corners, x, y, tl, tl);
	}
	if (tr > 0) {
		pixman_region32_union_rect(&corners, &corners, x + width - tr, y, tr, tr);
	}
	if (bl > 0) {
		pixman_region32_union_rect(&corners, &corners, x, y + height - bl, bl, bl);
	}
	if (br > 0) {
		pixman_region32_union_rect(&corners, &corners,
			x + width - br, y + height - br, br, br);
	}
	pixman_region32_subtract(region, region, &corners);
	pixman_region32_fini(&corners);
}

/* The clip of a node, in the node's own coordinates, kept in an addon instead
 * of a scene node field: a field added to wlr_scene_node would push every field
 * of wlr_scene_tree and of the nodes below it out of their upstream offsets
 * (test/abi.c), and a clip only exists on the nodes that ask for one. */
struct scene_node_clip {
	struct wlr_addon addon;
	pixman_region32_t region;
};

static void scene_node_clip_destroy(struct wlr_addon *addon) {
	struct scene_node_clip *clip = wl_container_of(addon, clip, addon);
	pixman_region32_fini(&clip->region);
	free(clip);
}

static const struct wlr_addon_interface scene_node_clip_impl = {
	.name = "wlr_scene_node_clip",
	.destroy = scene_node_clip_destroy,
};

// NULL when the node is not clipped
static struct scene_node_clip *scene_node_get_clip(struct wlr_scene_node *node) {
	struct wlr_addon *addon =
		wlr_addon_find(&node->addons, node, &scene_node_clip_impl);
	if (addon == NULL) {
		return NULL;
	}
	struct scene_node_clip *clip = NULL;
	return wl_container_of(addon, clip, addon);
}

// Cuts `region`, which is in scene coordinates, by the clip of the node and of
// every ancestor of it.
// Whether the node is drawn as a mesh, past its own box (see the warp setters)
static bool scene_node_has_warp(struct wlr_scene_node *node) {
	switch (node->type) {
	case WLR_SCENE_NODE_RECT:;
		struct wlr_scene_rect *scene_rect = wlr_scene_rect_from_node(node);
		return scene_rect->warp != NULL && wlr_fx_warp_is_active(scene_rect->warp);
	case WLR_SCENE_NODE_BUFFER:;
		struct wlr_scene_buffer *scene_buffer = wlr_scene_buffer_from_node(node);
		return scene_buffer->warp != NULL &&
			wlr_fx_warp_is_active(scene_buffer->warp);
	default:
		return false;
	}
}

static void scene_node_apply_clip(struct wlr_scene_node *node,
		pixman_region32_t *region) {
	pixman_region32_t clip;

	// A warped node is drawn as the shape its model makes, outside its own box:
	// its own clip is a mask in the box's space, which the shader still applies,
	// so intersecting what it covers with it would cut the deformation away — a
	// ring mid-drag came out as a sliver of its box. The clips above it are what
	// still bound it
	if (node != NULL && scene_node_has_warp(node)) {
		node = node->parent != NULL ? &node->parent->node : NULL;
	}

	for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
		struct scene_node_clip *node_clip = scene_node_get_clip(node);
		if (node_clip == NULL) {
			continue;
		}

		int x, y;
		if (!wlr_scene_node_coords(node, &x, &y)) {
			return;
		}

		pixman_region32_init(&clip);
		pixman_region32_copy(&clip, &node_clip->region);
		pixman_region32_translate(&clip, x, y);
		pixman_region32_intersect(region, region, &clip);
		pixman_region32_fini(&clip);
	}
}

// Whether the scene coordinate (`x`, `y`) is inside the clip of the node and of
// every ancestor: a clipped-away part does not receive input.
static bool scene_node_contains_clip(struct wlr_scene_node *node, int x, int y) {
	pixman_region32_t clip;

	for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
		struct scene_node_clip *node_clip = scene_node_get_clip(node);
		if (node_clip == NULL) {
			continue;
		}

		int nx, ny;
		if (!wlr_scene_node_coords(node, &nx, &ny)) {
			return false;
		}

		pixman_region32_init(&clip);
		pixman_region32_copy(&clip, &node_clip->region);
		pixman_region32_translate(&clip, nx, ny);
		bool inside = pixman_region32_contains_point(&clip, x, y, NULL);
		pixman_region32_fini(&clip);

		if (!inside) {
			return false;
		}
	}

	return true;
}

static void scene_node_opaque_region_unclipped(struct wlr_scene_node *node,
		int x, int y, pixman_region32_t *opaque) {
	int width, height;
	scene_node_get_size(node, &width, &height);

	const struct fx_corner_radii *corners = NULL;

	// Blur/optimized_blur/shadow nodes show whatever is below them, they never
	// make the output opaque
	if (node->type == WLR_SCENE_NODE_BLUR ||
			node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR ||
			node->type == WLR_SCENE_NODE_SHADOW) {
		return;
	}

	if (node->type == WLR_SCENE_NODE_RECT) {
		struct wlr_scene_rect *scene_rect = wlr_scene_rect_from_node(node);
		if (!rect_fill_is_opaque(scene_rect)) {
			return;
		}
		// A vignette's alpha is the falloff, not the colour's: the centre is
		// transparent even when the colour is opaque, so the rect occludes
		// nothing and the nodes under it have to be drawn
		if (!fx_vignette_is_empty(scene_rect->vignette)) {
			return;
		}
		// A deformed rect does not cover its box: the patch pulls it inside
		// itself and lets its edges out, so the box as a whole occludes nothing
		// (it used to, and the backdrop under a wobbling window was skipped
		// while the window was drawn somewhere else — a black band where the
		// node used to be)
		if (scene_rect->warp != NULL) {
			return;
		}

		pixman_region32_fini(opaque);
		pixman_region32_init_rect(opaque, x, y, width, height);
		scene_corner_region_subtract(opaque, x, y, width, height, &scene_rect->corners);

		// The clipped region is cut out of the rect, so it does not occlude
		// what is drawn below it (a blur node blurs the backdrop of a window
		// even when the rect only paints that window's border ring)
		if (!wlr_box_empty(&scene_rect->clipped_region.area)) {
			const struct wlr_box *clipped = &scene_rect->clipped_region.area;
			pixman_region32_t cutout;
			pixman_region32_init_rect(&cutout, clipped->x + x, clipped->y + y,
				clipped->width, clipped->height);
			pixman_region32_subtract(opaque, opaque, &cutout);
			pixman_region32_fini(&cutout);
		}
		return;
	} else if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_buffer *scene_buffer = wlr_scene_buffer_from_node(node);

		if (!scene_buffer->buffer) {
			return;
		}

		if (scene_buffer->opacity != 1) {
			return;
		}

		// A deformed buffer is not its box either (see the rect's warp above)
		if (scene_buffer->warp != NULL) {
			return;
		}

		if (!scene_buffer->buffer_is_opaque) {
			pixman_region32_copy(opaque, &scene_buffer->opaque_region);
			pixman_region32_intersect_rect(opaque, opaque, 0, 0, width, height);
			// The client's own opaque region is square and covers the corners
			// the shader punches out: without this, nothing is drawn below
			// them and the stale framebuffer content shows through (a client
			// with an opaque region would keep its square corner, unlike one
			// with an opaque buffer)
			scene_corner_region_subtract(opaque, 0, 0, width, height,
				&scene_buffer->corners);
			pixman_region32_translate(opaque, x, y);
			return;
		}

		corners = &scene_buffer->corners;
	}

	pixman_region32_fini(opaque);
	pixman_region32_init_rect(opaque, x, y, width, height);
	scene_corner_region_subtract(opaque, x, y, width, height, corners);
}

static void scene_node_opaque_region(struct wlr_scene_node *node, int x, int y,
		pixman_region32_t *opaque) {
	scene_node_opaque_region_unclipped(node, x, y, opaque);
	// What a clip cuts away draws nothing, so it does not occlude what is below
	scene_node_apply_clip(node, opaque);
}

struct scene_update_data {
	pixman_region32_t *visible;
	const pixman_region32_t *update_region;
	struct wlr_box update_box;
	struct wl_list *outputs;
	// The cells a blur cache is about to read its backdrop out of, in scene
	// coordinates: an opaque node above such a cache must not cull them, or the
	// fill reads what the buffer held before (see
	// scene_node_collect_dirty_caches())
	pixman_region32_t must_compose;
	bool calculate_visibility;
	bool restack_xwayland_surfaces;

#if WLR_HAS_XWAYLAND
	struct wlr_xwayland_surface *restack_above;
#endif
};

static uint32_t region_area(const pixman_region32_t *region) {
	uint32_t area = 0;

	int nrects;
	pixman_box32_t *rects = pixman_region32_rectangles(region, &nrects);
	for (int i = 0; i < nrects; ++i) {
		area += (rects[i].x2 - rects[i].x1) * (rects[i].y2 - rects[i].y1);
	}

	return area;
}

static void scale_region(pixman_region32_t *region, float scale, bool round_up) {
	wlr_region_scale(region, region, scale);

	if (round_up && floor(scale) != scale) {
		wlr_region_expand(region, region, 1);
	}
}

// The frame's render data and the entries of the render list are in
// types/wlr_scene.h: the scanout decision takes them, and the test builds them
// by hand.

static void logical_to_buffer_coords(pixman_region32_t *region, const struct render_data *data,
		bool round_up) {
	enum wl_output_transform transform = wlr_output_transform_invert(data->transform);
	scale_region(region, data->scale, round_up);
	wlr_region_transform(region, region, transform, data->trans_width, data->trans_height);
}

static void output_to_buffer_coords(pixman_region32_t *damage, struct wlr_output *output) {
	int width, height;
	wlr_output_transformed_resolution(output, &width, &height);

	wlr_region_transform(damage, damage,
		wlr_output_transform_invert(output->transform), width, height);
}

static int scale_length(int length, int offset, float scale) {
	return round((offset + length) * scale) - round(offset * scale);
}

static void scale_box(struct wlr_box *box, float scale) {
	box->width = scale_length(box->width, box->x, scale);
	box->height = scale_length(box->height, box->y, scale);
	box->x = round(box->x * scale);
	box->y = round(box->y * scale);
}

static void transform_output_box(struct wlr_box *box, const struct render_data *data) {
	enum wl_output_transform transform = wlr_output_transform_invert(data->transform);
	scale_box(box, data->scale);
	wlr_box_transform(box, box, transform, data->trans_width, data->trans_height);
}

static void scene_output_damage(struct wlr_scene_output *scene_output,
		const pixman_region32_t *damage) {
	struct wlr_output *output = scene_output->output;

	pixman_region32_t clipped;
	pixman_region32_init(&clipped);
	pixman_region32_intersect_rect(&clipped, damage, 0, 0, output->width, output->height);

	if (!pixman_region32_empty(&clipped)) {
		wlr_output_schedule_frame(scene_output->output);
		wlr_damage_ring_add(&scene_output->damage_ring, &clipped);

		pixman_region32_union(&scene_output->pending_commit_damage,
			&scene_output->pending_commit_damage, &clipped);
	}

	pixman_region32_fini(&clipped);
}

static void scene_output_damage_whole(struct wlr_scene_output *scene_output) {
	struct wlr_output *output = scene_output->output;

	pixman_region32_t damage;
	pixman_region32_init_rect(&damage, 0, 0, output->width, output->height);
	scene_output_damage(scene_output, &damage);
	pixman_region32_fini(&damage);
}

void wlr_scene_output_damage(struct wlr_scene_output *scene_output,
		const pixman_region32_t *damage) {
	if (!scene_output) {
		return;
	}
	scene_output_damage(scene_output, damage);
}

static void scene_damage_outputs(struct wlr_scene *scene, const pixman_region32_t *damage) {
	if (pixman_region32_empty(damage)) {
		return;
	}

	struct wlr_scene_output *scene_output;
	wl_list_for_each(scene_output, &scene->outputs, link) {
		pixman_region32_t output_damage;
		pixman_region32_init(&output_damage);
		pixman_region32_copy(&output_damage, damage);
		pixman_region32_translate(&output_damage,
			-scene_output->x, -scene_output->y);
		scale_region(&output_damage, scene_output->output->scale, true);
		output_to_buffer_coords(&output_damage, scene_output->output);
		scene_output_damage(scene_output, &output_damage);
		pixman_region32_fini(&output_damage);
	}
}

static void update_node_update_outputs(struct wlr_scene_node *node,
		struct wl_list *outputs, struct wlr_scene_output *ignore,
		struct wlr_scene_output *force) {
	if (node->type != WLR_SCENE_NODE_BUFFER) {
		return;
	}

	struct wlr_scene_buffer *scene_buffer = wlr_scene_buffer_from_node(node);

	uint32_t largest_overlap = 0;
	struct wlr_scene_output *old_primary_output = scene_buffer->primary_output;
	scene_buffer->primary_output = NULL;

	size_t count = 0;
	uint64_t active_outputs = 0;

	if (!pixman_region32_empty(&node->visible)) {
		struct wlr_scene_output *scene_output;

		// Compute the region covered by all outputs, then intersect with the
		// node's visible region
		pixman_region32_t visible;
		pixman_region32_init(&visible);
		wl_list_for_each(scene_output, outputs, link) {
			int width, height;
			wlr_output_effective_resolution(scene_output->output, &width, &height);
			pixman_region32_union_rect(&visible, &visible,
				scene_output->x, scene_output->y, width, height);
		}
		pixman_region32_intersect(&visible, &visible, &node->visible);
		uint32_t visible_area = region_area(&visible);
		pixman_region32_fini(&visible);

		// let's update the outputs in two steps:
		//  - the primary outputs
		//  - the enter/leave signals
		// This ensures that the enter/leave signals can rely on the primary output
		// to have a reasonable value. Otherwise, they may get a value that's in
		// the middle of a calculation.
		wl_list_for_each(scene_output, outputs, link) {
			if (scene_output == ignore) {
				continue;
			}

			if (!scene_output->output->enabled) {
				continue;
			}

			struct wlr_box output_box = {
				.x = scene_output->x,
				.y = scene_output->y,
			};
			wlr_output_effective_resolution(scene_output->output,
				&output_box.width, &output_box.height);

			pixman_region32_t intersection;
			pixman_region32_init(&intersection);
			pixman_region32_intersect_rect(&intersection, &node->visible,
				output_box.x, output_box.y, output_box.width, output_box.height);
			uint32_t overlap = region_area(&intersection);
			pixman_region32_fini(&intersection);

			// If the overlap accounts for 10% of the visible node area or less,
			// ignore this output
			if (overlap > 0.1 * visible_area) {
				if (overlap >= largest_overlap) {
					largest_overlap = overlap;
					scene_buffer->primary_output = scene_output;
				}

				active_outputs |= 1ull << scene_output->index;
				count++;
			}
		}
	}

	// if there are active outputs on this node, we should always have a primary
	// output
	assert(!active_outputs || scene_buffer->primary_output);

	// Skip output update event if nothing was updated
	if (scene_buffer->active_outputs == active_outputs &&
			(!force || ((1ull << force->index) & ~active_outputs)) &&
			old_primary_output == scene_buffer->primary_output) {
		return;
	}

	struct wlr_scene_output *outputs_array[64];
	struct wlr_scene_outputs_update_event event = {
		.active = outputs_array,
		.size = count,
	};

	size_t i = 0;
	struct wlr_scene_output *scene_output;
	wl_list_for_each(scene_output, outputs, link) {
		if (~active_outputs & (1ull << scene_output->index)) {
			continue;
		}

		assert(i < count);
		outputs_array[i++] = scene_output;
	}

	scene_buffer->active_outputs = active_outputs;
	wl_signal_emit_mutable(&scene_buffer->events.outputs_update, &event);
}

#if WLR_HAS_XWAYLAND
static struct wlr_xwayland_surface *scene_node_try_get_managed_xwayland_surface(
		struct wlr_scene_node *node) {
	if (node->type != WLR_SCENE_NODE_BUFFER) {
		return NULL;
	}

	struct wlr_scene_buffer *buffer_node = wlr_scene_buffer_from_node(node);
	struct wlr_scene_surface *surface_node = wlr_scene_surface_try_from_buffer(buffer_node);
	if (!surface_node) {
		return NULL;
	}

	struct wlr_xwayland_surface *xwayland_surface =
		wlr_xwayland_surface_try_from_wlr_surface(surface_node->surface);
	if (!xwayland_surface || xwayland_surface->override_redirect) {
		return NULL;
	}

	return xwayland_surface;
}

static void restack_xwayland_surface(struct wlr_scene_node *node,
		struct wlr_box *box, struct scene_update_data *data) {
	struct wlr_xwayland_surface *xwayland_surface =
		scene_node_try_get_managed_xwayland_surface(node);
	if (!xwayland_surface) {
		return;
	}

	// ensure this node is entirely inside the update region. If not, we can't
	// restack this node since we're not considering the whole thing.
	if (wlr_box_contains_box(&data->update_box, box)) {
		if (data->restack_above) {
			wlr_xwayland_surface_restack(xwayland_surface, data->restack_above, XCB_STACK_MODE_BELOW);
		} else {
			wlr_xwayland_surface_restack(xwayland_surface, NULL, XCB_STACK_MODE_ABOVE);
		}
	}

	data->restack_above = xwayland_surface;
}
#endif

static bool scene_node_update_iterator(struct wlr_scene_node *node,
		int lx, int ly, void *_data) {
	struct scene_update_data *data = _data;

	struct wlr_box box = { .x = lx, .y = ly };
	scene_node_get_size(node, &box.width, &box.height);

	pixman_region32_subtract(&node->visible, &node->visible, data->update_region);
	pixman_region32_union(&node->visible, &node->visible, data->visible);

	// A node an effect grows past — an animation's blur, a warp's bulge — is
	// visible, and so damaged, over the grown box as well. The warp is in the
	// node's own pixels, hence the offset: everything downstream measures the
	// node over its box, and the render clips to what it is visible over
	struct wlr_box visible_box = box;
	scene_node_get_bounding_box(node, &visible_box);
	scene_node_grow_box_by_animation(node, &visible_box);
	visible_box.x += lx;
	visible_box.y += ly;
	pixman_region32_intersect_rect(&node->visible, &node->visible,
		visible_box.x, visible_box.y, visible_box.width, visible_box.height);

	// A node only shows inside its clip and the clips above it, so that is the
	// region it is damaged over and the clip the render list hands down
	pixman_box32_t before = *pixman_region32_extents(&node->visible);
	scene_node_apply_clip(node, &node->visible);
	if (scene_debug_on() && node->type == WLR_SCENE_NODE_BUFFER) {
		pixman_box32_t after = *pixman_region32_extents(&node->visible);
		bool was = before.x2 > before.x1 && before.y2 > before.y1;
		bool is = after.x2 > after.x1 && after.y2 > after.y1;
		if (was && !is) {
			fprintf(stderr, "render emptied a buffer at %d,%d %dx%d: was"
				" %dx%d+%d+%d, clip %s\n", box.x, box.y, box.width,
				box.height, before.x2 - before.x1, before.y2 - before.y1,
				before.x1, before.y1,
				scene_node_get_clip(node) != NULL ? "own" : "above");
		}
	}

	if (data->calculate_visibility) {
		pixman_region32_t opaque;
		pixman_region32_init(&opaque);
		scene_node_opaque_region(node, lx, ly, &opaque);
		// ...except where a cache below this node is being filled: the backdrop
		// has to be drawn there even though this node covers it
		pixman_region32_subtract(&opaque, &opaque, &data->must_compose);
		pixman_region32_subtract(data->visible, data->visible, &opaque);
		pixman_region32_fini(&opaque);
	}

	update_node_update_outputs(node, data->outputs, NULL, NULL);
#if WLR_HAS_XWAYLAND
	if (data->restack_xwayland_surfaces) {
		restack_xwayland_surface(node, &box, data);
	}
#endif

	return false;
}

static void scene_node_visibility(struct wlr_scene_node *node,
		pixman_region32_t *visible) {
	if (!node->enabled) {
		return;
	}

	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *scene_tree = wlr_scene_tree_from_node(node);
		struct wlr_scene_node *child;
		wl_list_for_each(child, &scene_tree->children, link) {
			scene_node_visibility(child, visible);
		}
		return;
	}

	pixman_region32_union(visible, visible, &node->visible);
}

void scene_node_get_visible_region(struct wlr_scene_node *node,
		pixman_region32_t *region) {
	scene_node_visibility(node, region);
}

static void scene_node_boundary_region(struct wlr_scene_node *node,
		int x, int y, pixman_region32_t *visible) {
	if (!node->enabled) {
		return;
	}

	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *scene_tree = wlr_scene_tree_from_node(node);
		struct wlr_scene_node *child;
		wl_list_for_each(child, &scene_tree->children, link) {
			scene_node_boundary_region(child, x + child->x, y + child->y, visible);
		}
		return;
	}

	int width, height;
	scene_node_get_size(node, &width, &height);

	struct wlr_box box = { .x = x, .y = y, .width = width, .height = height };
	scene_node_grow_box_by_animation(node, &box);
	pixman_region32_union_rect(visible, visible, box.x, box.y,
		box.width, box.height);
}

// Collects the box of every enabled blur cache that is dirty and about to be
// filled, in scene coordinates.
//
// A cache holds the backdrop below it, and it is filled by reading the pixels
// below it out of the frame. The scene culls the background from under an
// opaque node, and a node above the cache can occlude exactly the cells the
// fill is going to read: a window's border is a ring of opaque rects above the
// cache, and the frame paints them after the cache. The fill then reads the
// black background rect there, and the cache holds a backdrop with a dark frame
// baked into it - the window's blur is then 6 LSB off the picture the chain
// draws under it, and the ring is exactly the size of what the border covers
// (measured in umbrella/test/blur_cache_backdrop.py).
//
// So the cells a dirty cache reads are composed as if nothing above it occluded
// them. Only on the frames a cache is filled: once it is clean, the culling is
// back to what upstream does.
static void scene_node_collect_dirty_caches(struct wlr_scene_node *node,
		int x, int y, pixman_region32_t *region) {
	if (!node->enabled) {
		return;
	}

	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *scene_tree = wlr_scene_tree_from_node(node);
		struct wlr_scene_node *child;
		wl_list_for_each(child, &scene_tree->children, link) {
			scene_node_collect_dirty_caches(child, x + child->x, y + child->y,
				region);
		}
		return;
	}

	if (node->type != WLR_SCENE_NODE_OPTIMIZED_BLUR) {
		return;
	}

	struct wlr_scene_optimized_blur *scene_oblur =
		wlr_scene_optimized_blur_from_node(node);
	if (!scene_oblur->dirty) {
		return;
	}

	int width, height;
	scene_node_get_size(node, &width, &height);
	pixman_region32_union_rect(region, region, x, y, width, height);
}

static void scene_update_region(struct wlr_scene *scene,
		const pixman_region32_t *update_region) {
	pixman_region32_t visible;
	pixman_region32_init(&visible);
	pixman_region32_copy(&visible, update_region);

	struct pixman_box32 *region_box = pixman_region32_extents(update_region);
	struct scene_update_data data = {
		.visible = &visible,
		.update_region = update_region,
		.update_box = {
			.x = region_box->x1,
			.y = region_box->y1,
			.width = region_box->x2 - region_box->x1,
			.height = region_box->y2 - region_box->y1,
		},
		.outputs = &scene->outputs,
		.calculate_visibility = scene->calculate_visibility,
		.restack_xwayland_surfaces = scene->restack_xwayland_surfaces,
	};
	pixman_region32_init(&data.must_compose);

	if (data.calculate_visibility &&
			is_scene_blur_enabled(&scene->blur_data)) {
		int x, y;
		wlr_scene_node_coords(&scene->tree.node, &x, &y);
		scene_node_collect_dirty_caches(&scene->tree.node, x, y,
			&data.must_compose);
		// The fill reads the blur's sampling size past the node it draws, like
		// every other blur read
		wlr_region_expand(&data.must_compose, &data.must_compose,
			blur_data_calc_size(&scene->blur_data));
	}

	// update node visibility and output enter/leave events
	scene_nodes_in_box(&scene->tree.node, &data.update_box, scene_node_update_iterator, &data);

	pixman_region32_fini(&data.must_compose);
	pixman_region32_fini(&visible);
}

static void scene_node_cleanup_when_disabled(struct wlr_scene_node *node,
		bool xwayland_restack, struct wl_list *outputs) {
	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *scene_tree = wlr_scene_tree_from_node(node);
		struct wlr_scene_node *child;
		wl_list_for_each(child, &scene_tree->children, link) {
			if (!child->enabled) {
				continue;
			}

			scene_node_cleanup_when_disabled(child, xwayland_restack, outputs);
		}
		return;
	}

	pixman_region32_clear(&node->visible);
	update_node_update_outputs(node, outputs, NULL, NULL);

#if WLR_HAS_XWAYLAND
	if (xwayland_restack) {
		struct wlr_xwayland_surface *xwayland_surface =
			scene_node_try_get_managed_xwayland_surface(node);
		if (!xwayland_surface) {
			return;
		}

		wlr_xwayland_surface_restack(xwayland_surface, NULL, XCB_STACK_MODE_BELOW);
	}
#endif
}

/**
 * Updates the nodes visibility, xwayland restacking, send leave/enter events
 * and damages the screen. The damage region is used to not only damage the
 * screen, but to direct the update logic to only update certain parts of the
 * screen and not the whole thing. If a NULL damage is given, the damage is
 * assumed to be the previous nodes visibility.
 *
 * Currently, the only usage for an explicit damage is for update scenarios where
 * the scene node might be enabled/disabled. If the scene node is disabled, the
 * update logic will ignore the node. This is normally desirable as most update
 * scenarios like updating the color or whatever. However, it's not what we want
 * when disabling the node. Note that reparenting the node could lead to the node
 * being reparented to a disabled super tree.
 */
static void scene_node_update(struct wlr_scene_node *node,
		pixman_region32_t *damage) {
	struct wlr_scene *scene = scene_node_get_root(node);

	int x, y;
	if (!wlr_scene_node_coords(node, &x, &y)) {
		// We assume explicit damage on a disabled tree means the node was just
		// disabled.
		if (damage) {
			scene_node_cleanup_when_disabled(node, scene->restack_xwayland_surfaces, &scene->outputs);

			scene_update_region(scene, damage);
			scene_damage_outputs(scene, damage);
			pixman_region32_fini(damage);
		}

		return;
	}

	pixman_region32_t visible;
	if (!damage) {
		pixman_region32_init(&visible);
		scene_node_visibility(node, &visible);
		damage = &visible;
	}

	pixman_region32_t update_region;
	pixman_region32_init(&update_region);
	pixman_region32_copy(&update_region, damage);
	scene_node_boundary_region(node, x, y, &update_region);

	scene_update_region(scene, &update_region);
	pixman_region32_fini(&update_region);

	scene_node_visibility(node, damage);
	scene_damage_outputs(scene, damage);
	pixman_region32_fini(damage);
}

void scene_node_damage_extents(struct wlr_scene_node *node) {
	// The node itself did not move or change size, so nothing is known to have
	// changed: the old region comes from node->visible and the new one from the
	// boundary of where the node now reaches.
	scene_node_update(node, NULL);
}

void wlr_scene_node_set_clip_region(struct wlr_scene_node *node,
		const pixman_region32_t *region) {
	struct scene_node_clip *clip = scene_node_get_clip(node);

	if (region == NULL || pixman_region32_empty(region)) {
		if (clip == NULL) {
			return;
		}
		wlr_addon_finish(&clip->addon);
		scene_node_update(node, NULL);
		return;
	}

	if (clip != NULL && pixman_region32_equal(&clip->region, region)) {
		return;
	}

	if (clip == NULL) {
		clip = calloc(1, sizeof(*clip));
		if (clip == NULL) {
			return;
		}
		pixman_region32_init(&clip->region);
		wlr_addon_init(&clip->addon, &node->addons, node,
			&scene_node_clip_impl);
	}
	pixman_region32_copy(&clip->region, region);

	// The old shape is the node's visible region, the new one is the boundary
	// of the subtree: the update damages both and recomputes the visibility of
	// every node under it with the new clip in place
	scene_node_update(node, NULL);
}

/* The three questions the damage and the opaque region ask about a rect, asked
 * the same way for a color and a gradient. A gradient is opaque only if every
 * stop is, invisible only if every stop is, and black only if every stop is
 * opaque black - a gradient that mixes is none of the three. */
static bool rect_fill_is_opaque(const struct wlr_scene_rect *rect) {
	if (!rect->has_gradient) {
		return rect->color[3] == 1.0;
	}
	if (rect->gradient.colors_size <= 0) {
		return false;
	}
	for (int32_t i = 0; i < rect->gradient.colors_size; i++) {
		if (rect->gradient.colors[4 * i + 3] != 1.0) {
			return false;
		}
	}
	return true;
}

static bool rect_fill_is_invisible(const struct wlr_scene_rect *rect) {
	if (!rect->has_gradient) {
		return rect->color[3] == 0.0;
	}
	if (rect->gradient.colors_size <= 0) {
		return true;
	}
	for (int32_t i = 0; i < rect->gradient.colors_size; i++) {
		if (rect->gradient.colors[4 * i + 3] != 0.0) {
			return false;
		}
	}
	return true;
}

static bool rect_fill_is_black(const struct wlr_scene_rect *rect) {
	if (!rect->has_gradient) {
		return rect->color[0] == 0 && rect->color[1] == 0 &&
			rect->color[2] == 0 && rect->color[3] == 1.0;
	}
	if (rect->gradient.colors_size <= 0) {
		return false;
	}
	for (int32_t i = 0; i < rect->gradient.colors_size; i++) {
		const float *color = rect->gradient.colors + 4 * i;
		if (color[0] != 0 || color[1] != 0 || color[2] != 0 || color[3] != 1.0) {
			return false;
		}
	}
	return true;
}

struct wlr_scene_rect *wlr_scene_rect_create(struct wlr_scene_tree *parent,
		int width, int height, const float color[static 4]) {
	assert(parent);
	assert(width >= 0 && height >= 0);

	struct wlr_scene_rect *scene_rect = calloc(1, sizeof(*scene_rect));
	if (scene_rect == NULL) {
		return NULL;
	}
	scene_node_init(&scene_rect->node, WLR_SCENE_NODE_RECT, parent);

	scene_rect->width = width;
	scene_rect->height = height;
	memcpy(scene_rect->color, color, sizeof(scene_rect->color));
	scene_rect->corners = corner_radii_none();
	scene_rect->clipped_region = clipped_region_get_default();

	scene_node_update(&scene_rect->node, NULL);

	return scene_rect;
}

void wlr_scene_rect_set_size(struct wlr_scene_rect *rect, int width, int height) {
	if (rect->width == width && rect->height == height) {
		return;
	}

	assert(width >= 0 && height >= 0);

	rect->width = width;
	rect->height = height;

	scene_node_invalidate_bounding_box(&rect->node);
	scene_node_update(&rect->node, NULL);
}

void wlr_scene_rect_set_color(struct wlr_scene_rect *rect, const float color[static 4]) {
	if (!rect->has_gradient &&
			memcmp(rect->color, color, sizeof(rect->color)) == 0) {
		return;
	}

	rect->has_gradient = false;
	memcpy(rect->color, color, sizeof(rect->color));
	scene_node_update(&rect->node, NULL);
}

void wlr_scene_rect_set_gradient(struct wlr_scene_rect *rect,
		const struct fx_gradient *gradient) {
	struct fx_gradient stored = *gradient;

	int32_t colors_size = stored.colors_size;
	if (colors_size > FX_GRADIENT_MAX_COLORS) {
		// Say it once, at the level a compositor shows by default: the
		// gradient it asked for is not the one it gets, and the only other
		// sign would be a picture that differs from scenefx's. Once,
		// because an animated gradient would repeat it on every frame.
		static bool warned = false;
		if (!warned) {
			wlr_log(WLR_ERROR, "A gradient has %d stops, but the shader keeps "
				"%d: the extra stops are ignored (see fx_gradient)", colors_size,
				FX_GRADIENT_MAX_COLORS);
			warned = true;
		}
		colors_size = FX_GRADIENT_MAX_COLORS;
	}
	if (colors_size < 0) {
		colors_size = 0;
	}
	stored.colors_size = colors_size;

	// The comparison comes before the copy, and against the caller's colours:
	// `rect->gradient.colors` points into `rect->gradient_colors`, so copying
	// first would compare the new colours with themselves, and a gradient that
	// only changed them would look like a call that changed nothing — drawn by
	// the next full frame, but never asked for by the damage, which is a screen
	// that keeps the colour of the gradient before it
	if (rect->has_gradient &&
			fx_gradient_compare_equal(&rect->gradient, &stored)) {
		return;
	}
	if (colors_size > 0) {
		memcpy(rect->gradient_colors, stored.colors,
			sizeof(float) * 4 * (size_t)colors_size);
	}
	stored.colors = rect->gradient_colors;

	rect->has_gradient = true;
	rect->gradient = stored;
	scene_node_update(&rect->node, NULL);
}

// Below 2 is a circle; above ~12 the shape is a square with the corners cut,
// which is what a radius already looks like.
static float squircle_clamp(float squircle) {
	if (!(squircle >= 2.0f)) {
		return 2.0f;
	}
	return squircle > 12.0f ? 12.0f : squircle;
}

// A node's exponent, or the scene's when the node has none (0).
static float scene_squircle_for(const struct wlr_scene *scene,
		float node_squircle) {
	return node_squircle > 0.0f ? node_squircle : scene->corner_squircle;
}

static void scene_node_set_squircle(struct wlr_scene_node *node,
		float *field, float squircle) {
	// 0 follows the scene's exponent again; everything else is clamped like
	// the scene's (negative and NaN become 2, a circle)
	squircle = squircle == 0.0f ? 0.0f : squircle_clamp(squircle);
	if (*field == squircle) {
		return;
	}

	*field = squircle;
	scene_node_update(node, NULL);
}

void wlr_scene_rect_set_squircle(struct wlr_scene_rect *rect, float squircle) {
	scene_node_set_squircle(&rect->node, &rect->squircle, squircle);
}

void wlr_scene_rect_set_corner_radius(struct wlr_scene_rect *rect, int corner_radius) {
	wlr_scene_rect_set_corner_radii(rect, corner_radii_all(corner_radius));
}

void wlr_scene_rect_set_corner_radii(struct wlr_scene_rect *rect, struct fx_corner_radii corners) {
	if (fx_corner_radii_eq(rect->corners, corners)) {
		return;
	}

	rect->corners = corners;
	scene_node_update(&rect->node, NULL);
}

void wlr_scene_rect_set_vignette(struct wlr_scene_rect *rect,
		struct fx_vignette vignette) {
	if (memcmp(&rect->vignette, &vignette, sizeof(vignette)) == 0) {
		return;
	}

	rect->vignette = vignette;
	scene_node_update(&rect->node, NULL);
}

void wlr_scene_rect_set_grain(struct wlr_scene_rect *rect, float grain) {
	if (isnan(grain)) {
		grain = 0.0f;
	}
	if (grain < 0.0f) {
		grain = 0.0f;
	}
	if (grain > 1.0f) {
		grain = 1.0f;
	}
	if (rect->grain == grain) {
		return;
	}

	rect->grain = grain;
	scene_node_update(&rect->node, NULL);
}

void wlr_scene_rect_set_clipped_region(struct wlr_scene_rect *rect,
		struct clipped_region clipped_region) {
	if (memcmp(&rect->clipped_region, &clipped_region, sizeof(clipped_region)) == 0) {
		return;
	}

	rect->clipped_region = clipped_region;
	scene_node_update(&rect->node, NULL);
}

struct wlr_scene_blur *wlr_scene_blur_from_node(struct wlr_scene_node *node) {
	assert(node->type == WLR_SCENE_NODE_BLUR);
	struct wlr_scene_blur *scene_blur = wl_container_of(node, scene_blur, node);
	return scene_blur;
}

struct wlr_scene_blur *wlr_scene_blur_create(struct wlr_scene_tree *parent,
		int width, int height) {
	struct wlr_scene_blur *scene_blur = calloc(1, sizeof(*scene_blur));
	if (scene_blur == NULL) {
		return NULL;
	}

	scene_node_init(&scene_blur->node, WLR_SCENE_NODE_BLUR, parent);
	scene_blur->width = width;
	scene_blur->height = height;
	scene_blur->alpha = 1.0f;
	scene_blur->strength = 1.0f;
	scene_blur->adaptive_min = 1.0f;
	scene_blur->adaptive_max = 0.72f;
	scene_blur->corners = corner_radii_none();
	scene_blur->clipped_region = clipped_region_get_default();

	struct wlr_scene *scene = scene_node_get_root(&scene_blur->node);
	wl_list_insert(&scene->blur_nodes, &scene_blur->link);

	scene_node_update(&scene_blur->node, NULL);

	return scene_blur;
}

void wlr_scene_blur_set_size(struct wlr_scene_blur *blur, int width, int height) {
	if (blur->width == width && blur->height == height) {
		return;
	}

	blur->width = width;
	blur->height = height;
	// The node size is part of the cached bounding box of every parent tree
	scene_node_invalidate_bounding_box(&blur->node);
	scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_corner_radius(struct wlr_scene_blur *blur, int corner_radius) {
	wlr_scene_blur_set_corner_radii(blur, corner_radii_all(corner_radius));
}

void wlr_scene_blur_set_corner_radii(struct wlr_scene_blur *blur,
		struct fx_corner_radii corners) {
	if (fx_corner_radii_eq(blur->corners, corners)) {
		return;
	}

	blur->corners = corners;
	scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_squircle(struct wlr_scene_blur *blur, float squircle) {
	scene_node_set_squircle(&blur->node, &blur->squircle, squircle);
}

void wlr_scene_blur_set_clipped_region(struct wlr_scene_blur *blur,
		struct clipped_region clipped_region) {
	if (memcmp(&blur->clipped_region, &clipped_region, sizeof(clipped_region)) == 0) {
		return;
	}

	blur->clipped_region = clipped_region;
	scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_alpha(struct wlr_scene_blur *blur, float alpha) {
	if (blur->alpha == alpha) {
		return;
	}

	blur->alpha = alpha;
	scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_strength(struct wlr_scene_blur *blur, float strength) {
	if (blur->strength == strength) {
		return;
	}

	blur->strength = strength;
	scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_blur_data(struct wlr_scene_blur *blur, int num_passes,
		int radius, float noise, float brightness, float contrast,
		float saturation) {
	struct blur_data requested = {
		.num_passes = num_passes,
		.radius = radius,
	};
	blur_data_clamp(&requested);

	struct blur_data data = {
		.num_passes = requested.num_passes,
		.radius = (int)requested.radius,
		.noise = noise,
		.brightness = brightness,
		.contrast = contrast,
		.saturation = saturation,
	};
	if (blur->has_blur_data &&
			memcmp(&blur->blur_data, &data, sizeof(data)) == 0) {
		return;
	}

	blur->blur_data = data;
	blur->has_blur_data = true;
	scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_reset_blur_data(struct wlr_scene_blur *blur) {
	if (!blur->has_blur_data) {
		return;
	}

	blur->has_blur_data = false;
	blur->blur_data = (struct blur_data){0};
	scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_adaptive(struct wlr_scene_blur *blur, float amount) {
	if (!(amount > 0.0f)) {
		amount = 0.0f;
	} else if (amount > 1.0f) {
		amount = 1.0f;
	}
	if (blur->adaptive == amount) {
		return;
	}

	blur->adaptive = amount;
	scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_adaptive_range(struct wlr_scene_blur *blur,
		float min, float max) {
	if (!(min == min)) {
		min = 1.0f;
	}
	if (!(max == max)) {
		max = 1.0f;
	}
	if (min < 0.0f) {
		min = 0.0f;
	} else if (min > 2.0f) {
		min = 2.0f;
	}
	if (max < 0.0f) {
		max = 0.0f;
	} else if (max > 2.0f) {
		max = 2.0f;
	}
	if (blur->adaptive_min == min && blur->adaptive_max == max) {
		return;
	}

	blur->adaptive_min = min;
	blur->adaptive_max = max;
	scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_should_only_blur_bottom_layer(struct wlr_scene_blur *blur,
		bool should_only_blur_bottom_layer) {
	if (blur->should_only_blur_bottom_layer == should_only_blur_bottom_layer) {
		return;
	}

	blur->should_only_blur_bottom_layer = should_only_blur_bottom_layer;
	scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_transparency_mask_source(struct wlr_scene_blur *blur,
		struct wlr_scene_buffer *source) {
	if (blur->transparency_mask_source == source) {
		return;
	}

	blur->transparency_mask_source = source;
	scene_node_update(&blur->node, NULL);
}

struct wlr_scene_buffer *wlr_scene_blur_get_transparency_mask_source(
		struct wlr_scene_blur *blur) {
	return blur->transparency_mask_source;
}

void wlr_scene_set_blur_num_passes(struct wlr_scene *scene, int num_passes) {
	struct blur_data *blur_data = &scene->blur_data;
	struct blur_data requested = { .num_passes = num_passes };
	blur_data_clamp(&requested);
	num_passes = requested.num_passes;

	if (blur_data->num_passes != num_passes) {
		blur_data->num_passes = num_passes;
		invalidate_blur_nodes(scene);
	}
}

void wlr_scene_set_blur_radius(struct wlr_scene *scene, int radius) {
	struct blur_data *blur_data = &scene->blur_data;
	struct blur_data requested = { .radius = radius };
	blur_data_clamp(&requested);
	radius = (int)requested.radius;

	if (blur_data->radius != radius) {
		blur_data->radius = radius;
		invalidate_blur_nodes(scene);
	}
}

void wlr_scene_set_blur_noise(struct wlr_scene *scene, float noise) {
	struct blur_data *blur_data = &scene->blur_data;
	if (blur_data->noise != noise) {
		blur_data->noise = noise;
		invalidate_blur_nodes(scene);
	}
}

void wlr_scene_set_blur_brightness(struct wlr_scene *scene, float brightness) {
	struct blur_data *blur_data = &scene->blur_data;
	if (blur_data->brightness != brightness) {
		blur_data->brightness = brightness;
		invalidate_blur_nodes(scene);
	}
}

void wlr_scene_set_blur_contrast(struct wlr_scene *scene, float contrast) {
	struct blur_data *blur_data = &scene->blur_data;
	if (blur_data->contrast != contrast) {
		blur_data->contrast = contrast;
		invalidate_blur_nodes(scene);
	}
}

void wlr_scene_set_blur_kind(struct wlr_scene *scene, enum blur_kind kind) {
	struct blur_data *blur_data = &scene->blur_data;
	if (kind != BLUR_KIND_BOX) {
		kind = BLUR_KIND_KAWASE;
	}
	if (blur_data->kind != kind) {
		blur_data->kind = kind;
		invalidate_blur_nodes(scene);
	}
}

void wlr_scene_set_blur_saturation(struct wlr_scene *scene, float saturation) {
	struct blur_data *blur_data = &scene->blur_data;
	if (blur_data->saturation != saturation) {
		blur_data->saturation = saturation;
		invalidate_blur_nodes(scene);
	}
}

void wlr_scene_set_blur_tint(struct wlr_scene *scene, float r, float g, float b,
		float amount) {
	struct blur_data *blur_data = &scene->blur_data;
	struct blur_data requested = {
		.tint = { r, g, b },
		.tint_amount = amount,
	};
	blur_data_clamp(&requested);

	if (blur_data->tint[0] == requested.tint[0] &&
			blur_data->tint[1] == requested.tint[1] &&
			blur_data->tint[2] == requested.tint[2] &&
			blur_data->tint_amount == requested.tint_amount) {
		return;
	}

	blur_data->tint[0] = requested.tint[0];
	blur_data->tint[1] = requested.tint[1];
	blur_data->tint[2] = requested.tint[2];
	blur_data->tint_amount = requested.tint_amount;
	invalidate_blur_nodes(scene);
}

struct wlr_scene_optimized_blur *wlr_scene_optimized_blur_from_node(
		struct wlr_scene_node *node) {
	assert(node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR);
	struct wlr_scene_optimized_blur *scene_blur;
	scene_blur = wl_container_of(node, scene_blur, node);
	return scene_blur;
}

struct wlr_scene_optimized_blur *wlr_scene_optimized_blur_create(
		struct wlr_scene_tree *parent, int width, int height) {
	struct wlr_scene_optimized_blur *scene_blur = calloc(1, sizeof(*scene_blur));
	if (scene_blur == NULL) {
		return NULL;
	}

	scene_node_init(&scene_blur->node, WLR_SCENE_NODE_OPTIMIZED_BLUR, parent);
	scene_blur->width = width;
	scene_blur->height = height;
	scene_blur->dirty = true;

	struct wlr_scene *scene = scene_node_get_root(&scene_blur->node);
	wl_list_insert(&scene->optimized_blur_nodes, &scene_blur->link);

	scene_node_update(&scene_blur->node, NULL);

	return scene_blur;
}

void wlr_scene_optimized_blur_set_size(struct wlr_scene_optimized_blur *blur_node,
		int width, int height) {
	if (blur_node->width == width && blur_node->height == height) {
		return;
	}

	blur_node->width = width;
	blur_node->height = height;
	// The node size is part of the cached bounding box of every parent tree
	scene_node_invalidate_bounding_box(&blur_node->node);
	// A new size means a new cached backdrop (the old one covers another area)
	wlr_scene_optimized_blur_mark_dirty(blur_node);
	scene_node_update(&blur_node->node, NULL);
}

void wlr_scene_optimized_blur_mark_dirty(struct wlr_scene_optimized_blur *blur_node) {
	// A disabled node is not rendered, so its cache cannot be refreshed. Leave
	// it dirty: the damage of the frame it is enabled in triggers the refresh.
	if (!blur_node->node.enabled) {
		if (blur_node->dirty) {
			return;
		}
		// Nothing was cached yet, the first render has to fill it in
		blur_node->dirty = true;
		return;
	}

	blur_node->dirty = true;
	scene_node_update(&blur_node->node, NULL);
}

// The blur parameters changed, so every pixel a blur node draws is stale: the
// nodes that blur the framebuffer directly have to be drawn again, and the
// caches have to be filled again. Both are one per window and one per output,
// so the scene keeps them in lists: the damage is their own boxes, not the
// tree they are in, which is every node the compositor made.
static void invalidate_blur_nodes(struct wlr_scene *scene) {
	struct wlr_scene_optimized_blur *scene_oblur;
	wl_list_for_each(scene_oblur, &scene->optimized_blur_nodes, link) {
		scene_oblur->dirty = true;
		scene_node_update(&scene_oblur->node, NULL);
	}

	struct wlr_scene_blur *scene_blur;
	wl_list_for_each(scene_blur, &scene->blur_nodes, link) {
		scene_node_update(&scene_blur->node, NULL);
	}
}

// The parameters a blur node draws with: its own when it has them, the scene's
// otherwise, with the node's adaptive shading folded in.
static struct blur_data scene_blur_data_for(const struct wlr_scene *scene,
		const struct wlr_scene_blur *blur) {
	struct blur_data base = blur->has_blur_data ? blur->blur_data :
		scene->blur_data;
	if (blur->adaptive > 0.0f) {
		base.adaptive = blur->adaptive;
		base.adaptive_min = blur->adaptive_min;
		base.adaptive_max = blur->adaptive_max;
	} else {
		base.adaptive = 0.0f;
	}
	return base;
}

// The same, after the node's strength has been applied.
static struct blur_data scene_blur_data_effective(const struct wlr_scene *scene,
		const struct wlr_scene_blur *blur) {
	struct blur_data base = scene_blur_data_for(scene, blur);
	return blur_data_apply_strength(&base, blur->strength);
}

struct wlr_scene_shadow *wlr_scene_shadow_from_node(struct wlr_scene_node *node) {
	assert(node->type == WLR_SCENE_NODE_SHADOW);
	struct wlr_scene_shadow *scene_shadow;
	scene_shadow = wl_container_of(node, scene_shadow, node);
	return scene_shadow;
}

struct wlr_scene_shadow *wlr_scene_shadow_create(struct wlr_scene_tree *parent,
		int width, int height, int corner_radius, float blur_sigma,
		const float color[static 4]) {
	struct wlr_scene_shadow *scene_shadow = calloc(1, sizeof(*scene_shadow));
	if (scene_shadow == NULL) {
		return NULL;
	}

	scene_node_init(&scene_shadow->node, WLR_SCENE_NODE_SHADOW, parent);
	scene_shadow->width = width;
	scene_shadow->height = height;
	scene_shadow->corners = corner_radii_all(corner_radius);
	scene_shadow->blur_sigma = blur_sigma;
	memcpy(scene_shadow->color, color, sizeof(scene_shadow->color));
	scene_shadow->clipped_region = clipped_region_get_default();

	scene_node_update(&scene_shadow->node, NULL);

	return scene_shadow;
}

void wlr_scene_shadow_set_size(struct wlr_scene_shadow *shadow, int width, int height) {
	if (shadow->width == width && shadow->height == height) {
		return;
	}

	shadow->width = width;
	shadow->height = height;
	// The node size is part of the cached bounding box of every parent tree
	scene_node_invalidate_bounding_box(&shadow->node);
	scene_node_update(&shadow->node, NULL);
}

void wlr_scene_shadow_set_offset(struct wlr_scene_shadow *shadow, int dx, int dy) {
	if (shadow->offset_x == dx && shadow->offset_y == dy) {
		return;
	}

	struct wlr_box old = scene_shadow_bounds(shadow);
	shadow->offset_x = dx;
	shadow->offset_y = dy;
	struct wlr_box now = scene_shadow_bounds(shadow);

	int lx = 0, ly = 0;
	if (wlr_scene_node_coords(&shadow->node, &lx, &ly)) {
		pixman_region32_t damage;
		pixman_region32_init(&damage);
		pixman_region32_union_rect(&damage, &damage, old.x + lx, old.y + ly,
			old.width, old.height);
		pixman_region32_union_rect(&damage, &damage, now.x + lx, now.y + ly,
			now.width, now.height);
		scene_node_invalidate_bounding_box(&shadow->node);
		// scene_node_update() takes ownership of the region and finishes it
		scene_node_update(&shadow->node, &damage);
	} else {
		scene_node_invalidate_bounding_box(&shadow->node);
		scene_node_update(&shadow->node, NULL);
	}
}

void wlr_scene_shadow_set_corner_radius(struct wlr_scene_shadow *shadow, int corner_radius) {
	wlr_scene_shadow_set_corner_radii(shadow, corner_radii_all(corner_radius));
}

void wlr_scene_shadow_set_corner_radii(struct wlr_scene_shadow *shadow,
		struct fx_corner_radii corners) {
	if (fx_corner_radii_eq(shadow->corners, corners)) {
		return;
	}

	shadow->corners = corners;
	scene_node_update(&shadow->node, NULL);
}

void wlr_scene_shadow_set_squircle(struct wlr_scene_shadow *shadow, float squircle) {
	scene_node_set_squircle(&shadow->node, &shadow->squircle, squircle);
}

void wlr_scene_shadow_set_blur_sigma(struct wlr_scene_shadow *shadow, float blur_sigma) {
	if (shadow->blur_sigma == blur_sigma) {
		return;
	}

	shadow->blur_sigma = blur_sigma;
	scene_node_update(&shadow->node, NULL);
}

void wlr_scene_shadow_set_glow(struct wlr_scene_shadow *shadow,
		float range, float power) {
	if (shadow->glow_range == range && shadow->glow_power == power) {
		return;
	}

	shadow->glow_range = range;
	shadow->glow_power = power;
	scene_node_update(&shadow->node, NULL);
}

void wlr_scene_shadow_set_color(struct wlr_scene_shadow *shadow, const float color[static 4]) {
	if (memcmp(shadow->color, color, sizeof(shadow->color)) == 0) {
		return;
	}

	memcpy(shadow->color, color, sizeof(shadow->color));
	scene_node_update(&shadow->node, NULL);
}

void wlr_scene_shadow_set_clipped_region(struct wlr_scene_shadow *shadow,
		struct clipped_region clipped_region) {
	if (memcmp(&shadow->clipped_region, &clipped_region, sizeof(clipped_region)) == 0) {
		return;
	}

	shadow->clipped_region = clipped_region;
	scene_node_update(&shadow->node, NULL);
}

void wlr_scene_set_corner_squircle(struct wlr_scene *scene, float squircle) {
	squircle = squircle_clamp(squircle);
	if (scene->corner_squircle == squircle) {
		return;
	}
	scene->corner_squircle = squircle;

	// The shape of every corner changed: every output has to draw its whole
	// box again, and the nodes know nothing about this setting to invalidate
	struct wlr_scene_output *scene_output;
	wl_list_for_each(scene_output, &scene->outputs, link) {
		scene_output_damage_whole(scene_output);
	}
}

void wlr_scene_set_blur_data(struct wlr_scene *scene, int num_passes, int radius,
		float noise, float brightness, float contrast, float saturation) {
	struct blur_data *blur_data = &scene->blur_data;
	/* What comes from a config is not trusted: the chain's size and its number
	 * of draws both grow with these two, see blur_data.h */
	struct blur_data requested = {
		.num_passes = num_passes,
		.radius = radius,
	};
	blur_data_clamp(&requested);
	num_passes = requested.num_passes;
	radius = (int)requested.radius;

	if (blur_data->num_passes == num_passes && blur_data->radius == radius &&
			blur_data->noise == noise && blur_data->brightness == brightness &&
			blur_data->contrast == contrast &&
			blur_data->saturation == saturation &&
			blur_data->tint_amount == 0.0f) {
		return;
	}

	// The pixels a blur node samples change with the parameters, so everything
	// that is drawn by one has to be drawn again. The tint is not one of these
	// parameters and is reset to off, like the standalone setter can turn it on
	// again; the kind is not a parameter either and stays as it is
	enum blur_kind kind = blur_data->kind;
	*blur_data = (struct blur_data) {
		.num_passes = num_passes,
		.radius = radius,
		.kind = kind,
		.noise = noise,
		.brightness = brightness,
		.contrast = contrast,
		.saturation = saturation,
		.adaptive_min = 1.0f,
		.adaptive_max = 0.72f,
	};

	invalidate_blur_nodes(scene);
}

static void scene_buffer_handle_buffer_release(struct wl_listener *listener,
		void *data) {
	struct wlr_scene_buffer *scene_buffer =
		wl_container_of(listener, scene_buffer, buffer_release);

	scene_buffer->buffer = NULL;
	wl_list_remove(&scene_buffer->buffer_release.link);
	wl_list_init(&scene_buffer->buffer_release.link);
}

static void scene_buffer_set_buffer(struct wlr_scene_buffer *scene_buffer,
		struct wlr_buffer *buffer) {
	scene_node_invalidate_bounding_box(&scene_buffer->node);

	wl_list_remove(&scene_buffer->buffer_release.link);
	wl_list_init(&scene_buffer->buffer_release.link);
	if (scene_buffer->own_buffer) {
		wlr_buffer_unlock(scene_buffer->buffer);
	}
	scene_buffer->buffer = NULL;
	scene_buffer->own_buffer = false;
	scene_buffer->buffer_width = scene_buffer->buffer_height = 0;
	scene_buffer->buffer_is_opaque = false;

	if (!buffer) {
		return;
	}

	scene_buffer->own_buffer = true;
	scene_buffer->buffer = wlr_buffer_lock(buffer);
	scene_buffer->buffer_width = buffer->width;
	scene_buffer->buffer_height = buffer->height;
	scene_buffer->buffer_is_opaque = wlr_buffer_is_opaque(buffer);

	scene_buffer->buffer_release.notify = scene_buffer_handle_buffer_release;
	wl_signal_add(&buffer->events.release, &scene_buffer->buffer_release);
}

static void scene_buffer_handle_renderer_destroy(struct wl_listener *listener,
		void *data) {
	struct wlr_scene_buffer *scene_buffer = wl_container_of(listener, scene_buffer, renderer_destroy);
	scene_buffer_set_texture(scene_buffer, NULL);
}

static void scene_buffer_set_texture(struct wlr_scene_buffer *scene_buffer,
		struct wlr_texture *texture) {
	wl_list_remove(&scene_buffer->renderer_destroy.link);
	wlr_texture_destroy(scene_buffer->texture);
	scene_buffer->texture = texture;

	if (texture != NULL) {
		scene_buffer->renderer_destroy.notify = scene_buffer_handle_renderer_destroy;
		wl_signal_add(&texture->renderer->events.destroy, &scene_buffer->renderer_destroy);
	} else {
		wl_list_init(&scene_buffer->renderer_destroy.link);
	}
}

static void scene_buffer_set_wait_timeline(struct wlr_scene_buffer *scene_buffer,
		struct wlr_drm_syncobj_timeline *timeline, uint64_t point) {
	wlr_drm_syncobj_timeline_unref(scene_buffer->wait_timeline);
	if (timeline != NULL) {
		scene_buffer->wait_timeline = wlr_drm_syncobj_timeline_ref(timeline);
		scene_buffer->wait_point = point;
	} else {
		scene_buffer->wait_timeline = NULL;
		scene_buffer->wait_point = 0;
	}
}

struct wlr_scene_buffer *wlr_scene_buffer_create(struct wlr_scene_tree *parent,
		struct wlr_buffer *buffer) {
	struct wlr_scene_buffer *scene_buffer = calloc(1, sizeof(*scene_buffer));
	if (scene_buffer == NULL) {
		return NULL;
	}
	assert(parent);
	scene_node_init(&scene_buffer->node, WLR_SCENE_NODE_BUFFER, parent);

	wl_signal_init(&scene_buffer->events.outputs_update);
	wl_signal_init(&scene_buffer->events.output_sample);
	wl_signal_init(&scene_buffer->events.frame_done);

	pixman_region32_init(&scene_buffer->opaque_region);
	wl_list_init(&scene_buffer->buffer_release.link);
	wl_list_init(&scene_buffer->renderer_destroy.link);
	scene_buffer->opacity = 1;
	scene_buffer->force_opaque = 0;
	scene_buffer->color_filter = FX_COLOR_FILTER_NONE;

	scene_buffer_set_buffer(scene_buffer, buffer);
	scene_node_update(&scene_buffer->node, NULL);

	return scene_buffer;
}

void wlr_scene_buffer_set_buffer_with_options(struct wlr_scene_buffer *scene_buffer,
		struct wlr_buffer *buffer, const struct wlr_scene_buffer_set_buffer_options *options) {
	const struct wlr_scene_buffer_set_buffer_options default_options = {0};
	if (options == NULL) {
		options = &default_options;
	}

	// specifying a region for a NULL buffer doesn't make sense. We need to know
	// about the buffer to scale the buffer local coordinates down to scene
	// coordinates.
	assert(buffer || !options->damage);

	bool mapped = buffer != NULL;
	bool prev_mapped = scene_buffer->buffer != NULL || scene_buffer->texture != NULL;

	if (!mapped && !prev_mapped) {
		// unmapping already unmapped buffer - noop
		return;
	}

	// if this node used to not be mapped or its previous displayed
	// buffer region will be different from what the new buffer would
	// produce we need to update the node.
	bool update = mapped != prev_mapped;
	if (buffer != NULL && scene_buffer->dst_width == 0 && scene_buffer->dst_height == 0) {
		update = update || scene_buffer->buffer_width != buffer->width ||
			scene_buffer->buffer_height != buffer->height;
	}

	// If this is a buffer change, check if it's a single pixel buffer.
	// Cache that so we can still apply rendering optimisations even when
	// the original buffer has been freed after texture upload.
	if (buffer != scene_buffer->buffer) {
		scene_buffer->is_single_pixel_buffer = false;
		struct wlr_client_buffer *client_buffer = NULL;
		if (buffer != NULL) {
			client_buffer = wlr_client_buffer_get(buffer);
		}
		if (client_buffer != NULL && client_buffer->source != NULL) {
			struct wlr_single_pixel_buffer_v1 *single_pixel_buffer =
				wlr_single_pixel_buffer_v1_try_from_buffer(client_buffer->source);
			if (single_pixel_buffer != NULL) {
				scene_buffer->is_single_pixel_buffer = true;
				scene_buffer->single_pixel_buffer_color[0] = single_pixel_buffer->r;
				scene_buffer->single_pixel_buffer_color[1] = single_pixel_buffer->g;
				scene_buffer->single_pixel_buffer_color[2] = single_pixel_buffer->b;
				scene_buffer->single_pixel_buffer_color[3] = single_pixel_buffer->a;
			}
		}
	}

	scene_buffer_set_buffer(scene_buffer, buffer);
	scene_buffer_set_texture(scene_buffer, NULL);
	scene_buffer_set_wait_timeline(scene_buffer,
		options->wait_timeline, options->wait_point);

	if (update) {
		scene_node_update(&scene_buffer->node, NULL);
		// updating the node will already damage the whole node for us. Return
		// early to not damage again
		return;
	}

	int lx, ly;
	if (!wlr_scene_node_coords(&scene_buffer->node, &lx, &ly)) {
		return;
	}

	pixman_region32_t fallback_damage;
	pixman_region32_init_rect(&fallback_damage, 0, 0, buffer->width, buffer->height);
	const pixman_region32_t *damage = options->damage;
	if (!damage) {
		damage = &fallback_damage;
	}

	struct wlr_fbox box = scene_buffer->src_box;
	if (wlr_fbox_empty(&box)) {
		box.x = 0;
		box.y = 0;
		box.width = buffer->width;
		box.height = buffer->height;
	}

	wlr_fbox_transform(&box, &box, scene_buffer->transform,
		buffer->width, buffer->height);

	float scale_x, scale_y;
	if (scene_buffer->dst_width || scene_buffer->dst_height) {
		scale_x = scene_buffer->dst_width / box.width;
		scale_y = scene_buffer->dst_height / box.height;
	} else {
		scale_x = buffer->width / box.width;
		scale_y = buffer->height / box.height;
	}

	pixman_region32_t trans_damage;
	pixman_region32_init(&trans_damage);
	wlr_region_transform(&trans_damage, damage,
		scene_buffer->transform, buffer->width, buffer->height);
	pixman_region32_intersect_rect(&trans_damage, &trans_damage,
		box.x, box.y, box.width, box.height);
	pixman_region32_translate(&trans_damage, -box.x, -box.y);

	struct wlr_scene *scene = scene_node_get_root(&scene_buffer->node);
	struct wlr_scene_output *scene_output;
	wl_list_for_each(scene_output, &scene->outputs, link) {
		float output_scale = scene_output->output->scale;
		float output_scale_x = output_scale * scale_x;
		float output_scale_y = output_scale * scale_y;
		pixman_region32_t output_damage;
		pixman_region32_init(&output_damage);
		wlr_region_scale_xy(&output_damage, &trans_damage,
			output_scale_x, output_scale_y);

		// One output pixel will match (buffer_scale_x)x(buffer_scale_y) buffer pixels.
		// If the buffer is upscaled on the given axis (output_scale_* > 1.0,
		// buffer_scale_* < 1.0), its contents will bleed into adjacent
		// (ceil(output_scale_* / 2)) output pixels because of linear filtering.
		// Additionally, if the buffer is downscaled (output_scale_* < 1.0,
		// buffer_scale_* > 1.0), and one output pixel matches a non-integer number of
		// buffer pixels, its contents will bleed into neighboring output pixels.
		// Handle both cases by computing buffer_scale_{x,y} and checking if they are
		// integer numbers; ceilf() is used to ensure that the distance is at least 1.
		float buffer_scale_x = 1.0f / output_scale_x;
		float buffer_scale_y = 1.0f / output_scale_y;
		int dist_x = floor(buffer_scale_x) != buffer_scale_x ?
			(int)ceilf(output_scale_x / 2.0f) : 0;
		int dist_y = floor(buffer_scale_y) != buffer_scale_y ?
			(int)ceilf(output_scale_y / 2.0f) : 0;
		// TODO: expand with per-axis distances
		wlr_region_expand(&output_damage, &output_damage,
			dist_x >= dist_y ? dist_x : dist_y);

		pixman_region32_t cull_region;
		pixman_region32_init(&cull_region);
		pixman_region32_copy(&cull_region, &scene_buffer->node.visible);
		scale_region(&cull_region, output_scale, true);
		pixman_region32_translate(&cull_region, -lx * output_scale, -ly * output_scale);
		pixman_region32_intersect(&output_damage, &output_damage, &cull_region);
		pixman_region32_fini(&cull_region);

		pixman_region32_translate(&output_damage,
			(int)round((lx - scene_output->x) * output_scale),
			(int)round((ly - scene_output->y) * output_scale));
		output_to_buffer_coords(&output_damage, scene_output->output);
		scene_output_damage(scene_output, &output_damage);
		pixman_region32_fini(&output_damage);
	}

	pixman_region32_fini(&trans_damage);
	pixman_region32_fini(&fallback_damage);
}

void wlr_scene_buffer_set_buffer_with_damage(struct wlr_scene_buffer *scene_buffer,
		struct wlr_buffer *buffer, const pixman_region32_t *damage) {
	const struct wlr_scene_buffer_set_buffer_options options = {
		.damage = damage,
	};
	wlr_scene_buffer_set_buffer_with_options(scene_buffer, buffer, &options);
}

void wlr_scene_buffer_set_buffer(struct wlr_scene_buffer *scene_buffer,
		struct wlr_buffer *buffer)  {
	wlr_scene_buffer_set_buffer_with_options(scene_buffer, buffer, NULL);
}

void wlr_scene_buffer_set_opaque_region(struct wlr_scene_buffer *scene_buffer,
		const pixman_region32_t *region) {
	if (pixman_region32_equal(&scene_buffer->opaque_region, region)) {
		return;
	}

	pixman_region32_copy(&scene_buffer->opaque_region, region);

	int x, y;
	if (!wlr_scene_node_coords(&scene_buffer->node, &x, &y)) {
		return;
	}

	pixman_region32_t update_region;
	pixman_region32_init(&update_region);
	scene_node_boundary_region(&scene_buffer->node, x, y, &update_region);
	scene_update_region(scene_node_get_root(&scene_buffer->node), &update_region);
	pixman_region32_fini(&update_region);
}

void wlr_scene_buffer_set_source_box(struct wlr_scene_buffer *scene_buffer,
		const struct wlr_fbox *box) {
	if (wlr_fbox_equal(&scene_buffer->src_box, box)) {
		return;
	}

	if (box != NULL) {
		assert(box->x >= 0 && box->y >= 0 && box->width >= 0 && box->height >= 0);
		scene_buffer->src_box = *box;
	} else {
		scene_buffer->src_box = (struct wlr_fbox){0};
	}

	scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_dest_size(struct wlr_scene_buffer *scene_buffer,
		int width, int height) {
	if (scene_buffer->dst_width == width && scene_buffer->dst_height == height) {
		return;
	}

	assert(width >= 0 && height >= 0);
	scene_buffer->dst_width = width;
	scene_buffer->dst_height = height;

	scene_node_invalidate_bounding_box(&scene_buffer->node);
	scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_transform(struct wlr_scene_buffer *scene_buffer,
		enum wl_output_transform transform) {
	if (scene_buffer->transform == transform) {
		return;
	}

	scene_buffer->transform = transform;

	scene_node_invalidate_bounding_box(&scene_buffer->node);
	scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_send_frame_done(struct wlr_scene_buffer *scene_buffer,
		struct wlr_scene_frame_done_event *event) {
	if (!pixman_region32_empty(&scene_buffer->node.visible)) {
		wl_signal_emit_mutable(&scene_buffer->events.frame_done, event);
	}
}

void wlr_scene_buffer_set_opacity(struct wlr_scene_buffer *scene_buffer,
		float opacity) {
	if (scene_buffer->opacity == opacity) {
		return;
	}

	assert(opacity >= 0 && opacity <= 1);
	scene_buffer->opacity = opacity;
	scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_force_opaque(struct wlr_scene_buffer *scene_buffer,
		float force_opaque) {
	if (scene_buffer->force_opaque == force_opaque) {
		return;
	}

	assert(force_opaque >= 0 && force_opaque <= 1);
	scene_buffer->force_opaque = force_opaque;
	scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_filter_mode(struct wlr_scene_buffer *scene_buffer,
		enum wlr_scale_filter_mode filter_mode) {
	if (scene_buffer->filter_mode == filter_mode) {
		return;
	}

	scene_buffer->filter_mode = filter_mode;
	scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_transfer_function(struct wlr_scene_buffer *scene_buffer,
		enum wlr_color_transfer_function transfer_function) {
	if (scene_buffer->transfer_function == transfer_function) {
		return;
	}

	scene_buffer->transfer_function = transfer_function;
	scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_primaries(struct wlr_scene_buffer *scene_buffer,
		enum wlr_color_named_primaries primaries) {
	if (scene_buffer->primaries == primaries) {
		return;
	}

	scene_buffer->primaries = primaries;
	scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_color_encoding(struct wlr_scene_buffer *scene_buffer,
		enum wlr_color_encoding color_encoding) {
	if (scene_buffer->color_encoding == color_encoding) {
		return;
	}

	scene_buffer->color_encoding = color_encoding;
	scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_color_range(struct wlr_scene_buffer *scene_buffer,
		enum wlr_color_range color_range) {
	if (scene_buffer->color_range == color_range) {
		return;
	}

	scene_buffer->color_range = color_range;
	scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_corner_radius(struct wlr_scene_buffer *scene_buffer,
		int radii) {
	wlr_scene_buffer_set_corner_radii(scene_buffer, corner_radii_all(radii));
}

void wlr_scene_buffer_set_corner_radii(struct wlr_scene_buffer *scene_buffer,
		struct fx_corner_radii corner_radii) {
	if (fx_corner_radii_eq(scene_buffer->corners, corner_radii)) {
		return;
	}

	scene_buffer->corners = corner_radii;
	scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_squircle(struct wlr_scene_buffer *scene_buffer,
		float squircle) {
	scene_node_set_squircle(&scene_buffer->node, &scene_buffer->squircle,
		squircle);
}

void wlr_scene_buffer_set_warp(struct wlr_scene_buffer *scene_buffer,
		struct wlr_fx_warp *warp) {
	wlr_scene_buffer_set_warp_at(scene_buffer, warp, 0, 0);
}

void wlr_scene_buffer_set_warp_at(struct wlr_scene_buffer *scene_buffer,
		struct wlr_fx_warp *warp, int x, int y) {
	if (scene_buffer->warp == warp && (warp == NULL ||
			(scene_buffer->warp_x == x && scene_buffer->warp_y == y))) {
		return;
	}

	// The shape a deformed buffer was drawn as is past its box: the pixels it left
	// there have to be damaged too, or they stay on the screen (see
	// wlr_scene_rect_set_warp())
	pixman_region32_t damage;
	pixman_region32_init(&damage);
	int dx = 0, dy = 0;
	if (scene_buffer->warp != NULL && wlr_scene_node_coords(&scene_buffer->node, &dx, &dy)) {
		struct wlr_box old = scene_buffer_warp_bounds(scene_buffer);
		pixman_region32_union_rect(&damage, &damage, old.x + dx, old.y + dy,
			old.width, old.height);
	}

	scene_buffer->warp = warp;
	scene_buffer->warp_x = warp != NULL ? x : 0;
	scene_buffer->warp_y = warp != NULL ? y : 0;
	scene_buffer->warp_damage = warp != NULL ? scene_buffer_warp_bounds(scene_buffer) :
		(struct wlr_box){0};
	if (warp != NULL) {
		struct wlr_box now = scene_buffer->warp_damage;
		pixman_region32_union_rect(&damage, &damage, now.x + dx, now.y + dy,
			now.width, now.height);
	}
	scene_node_invalidate_bounding_box(&scene_buffer->node);
	scene_node_update(&scene_buffer->node, &damage);
}

void wlr_scene_buffer_warp_refresh(struct wlr_scene_buffer *scene_buffer) {
	if (scene_buffer->warp == NULL) {
		return;
	}

	// The model has moved since the last frame: the pixels that were under the
	// patch and are not any more have to be redrawn, so the damage is both the
	// old and the new bounds, measured on the buffer's own grid — a buffer is a
	// part of the model, so the model's own hull says nothing about where it went
	struct wlr_box box = scene_buffer_warp_bounds(scene_buffer);
	int x, y;
	if (!wlr_scene_node_coords(&scene_buffer->node, &x, &y)) {
		scene_buffer->warp_damage = box;
		return;
	}

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	struct wlr_box old = scene_buffer->warp_damage;
	old.x += x;
	old.y += y;
	pixman_region32_union_rect(&damage, &damage, old.x, old.y, old.width, old.height);
	pixman_region32_union_rect(&damage, &damage, box.x + x, box.y + y,
		box.width, box.height);

	// The node's box can shrink as well as grow: the old and new bounds are not
	// always both inside the current one
	scene_node_invalidate_bounding_box(&scene_buffer->node);
	scene_node_update(&scene_buffer->node, &damage);

	scene_buffer->warp_damage = box;
}

void wlr_scene_rect_set_warp(struct wlr_scene_rect *scene_rect,
		struct wlr_fx_warp *warp, int x, int y) {
	if (scene_rect->warp == warp && (warp == NULL ||
			(scene_rect->warp_x == x && scene_rect->warp_y == y))) {
		return;
	}

	// The last frame drew the rect out where the model put it, which is past the
	// rect's own box when the model bends it: the pixels of that shape are the
	// ones left on the screen if only the box is damaged — the smear of a frame
	// that was bent is what a window keeps after the drag
	pixman_region32_t damage;
	pixman_region32_init(&damage);
	int dx = 0, dy = 0;
	if (scene_rect->warp != NULL && wlr_scene_node_coords(&scene_rect->node, &dx, &dy)) {
		struct wlr_box old = scene_rect_warp_bounds(scene_rect);
		pixman_region32_union_rect(&damage, &damage, old.x + dx, old.y + dy,
			old.width, old.height);
	}

	scene_rect->warp = warp;
	scene_rect->warp_x = warp != NULL ? x : 0;
	scene_rect->warp_y = warp != NULL ? y : 0;
	scene_rect->warp_damage = warp != NULL ? scene_rect_warp_bounds(scene_rect) :
		(struct wlr_box){0};
	if (warp != NULL) {
		struct wlr_box now = scene_rect->warp_damage;
		pixman_region32_union_rect(&damage, &damage, now.x + dx, now.y + dy,
			now.width, now.height);
	}
	scene_node_invalidate_bounding_box(&scene_rect->node);
	scene_node_update(&scene_rect->node, &damage);
}

void wlr_scene_rect_warp_refresh(struct wlr_scene_rect *scene_rect) {
	if (scene_rect->warp == NULL) {
		return;
	}

	// The model has moved since the last frame: the pixels that were under the
	// patch and are not any more have to be redrawn, so the damage is both the
	// old and the new bounds
	struct wlr_box box = scene_rect_warp_bounds(scene_rect);
	int x, y;
	if (!wlr_scene_node_coords(&scene_rect->node, &x, &y)) {
		scene_rect->warp_damage = box;
		return;
	}

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	struct wlr_box old = scene_rect->warp_damage;
	old.x += x;
	old.y += y;
	pixman_region32_union_rect(&damage, &damage, old.x, old.y, old.width, old.height);
	pixman_region32_union_rect(&damage, &damage, box.x + x, box.y + y,
		box.width, box.height);

	scene_node_invalidate_bounding_box(&scene_rect->node);
	scene_node_update(&scene_rect->node, &damage);

	scene_rect->warp_damage = box;
}

void wlr_scene_blur_set_warp(struct wlr_scene_blur *blur,
		struct wlr_fx_warp *warp, int x, int y) {
	if (blur->warp == warp && (warp == NULL ||
			(blur->warp_x == x && blur->warp_y == y))) {
		return;
	}

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	int dx = 0, dy = 0;
	if (blur->warp != NULL && wlr_scene_node_coords(&blur->node, &dx, &dy)) {
		struct wlr_box old = scene_blur_warp_bounds(blur);
		pixman_region32_union_rect(&damage, &damage, old.x + dx, old.y + dy,
			old.width, old.height);
	}

	blur->warp = warp;
	blur->warp_x = warp != NULL ? x : 0;
	blur->warp_y = warp != NULL ? y : 0;
	blur->warp_damage = warp != NULL ? scene_blur_warp_bounds(blur) :
		(struct wlr_box){0};
	if (warp != NULL) {
		struct wlr_box now = blur->warp_damage;
		pixman_region32_union_rect(&damage, &damage, now.x + dx, now.y + dy,
			now.width, now.height);
	}
	scene_node_invalidate_bounding_box(&blur->node);
	scene_node_update(&blur->node, &damage);
}

void wlr_scene_blur_warp_refresh(struct wlr_scene_blur *blur) {
	if (blur->warp == NULL) {
		return;
	}

	struct wlr_box box = scene_blur_warp_bounds(blur);
	int x, y;
	if (!wlr_scene_node_coords(&blur->node, &x, &y)) {
		blur->warp_damage = box;
		return;
	}

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	struct wlr_box old = blur->warp_damage;
	old.x += x;
	old.y += y;
	pixman_region32_union_rect(&damage, &damage, old.x, old.y, old.width, old.height);
	pixman_region32_union_rect(&damage, &damage, box.x + x, box.y + y,
		box.width, box.height);

	scene_node_invalidate_bounding_box(&blur->node);
	scene_node_update(&blur->node, &damage);

	blur->warp_damage = box;
}

void wlr_scene_buffer_set_color_filter(struct wlr_scene_buffer *scene_buffer,
		const struct fx_color_filter *filter) {
	struct fx_color_filter value = filter != NULL ? *filter : FX_COLOR_FILTER_NONE;
	struct fx_color_filter *current = &scene_buffer->color_filter;
	if (current->saturation == value.saturation &&
			current->brightness == value.brightness &&
			current->contrast == value.contrast) {
		return;
	}

	*current = value;
	scene_node_update(&scene_buffer->node, NULL);
}

static struct wlr_texture *scene_buffer_get_texture(
		struct wlr_scene_buffer *scene_buffer, struct wlr_renderer *renderer) {
	if (scene_buffer->buffer == NULL || scene_buffer->texture != NULL) {
		return scene_buffer->texture;
	}

	struct wlr_client_buffer *client_buffer =
		wlr_client_buffer_get(scene_buffer->buffer);
	if (client_buffer != NULL) {
		return client_buffer->texture;
	}

	struct wlr_texture *texture =
		wlr_texture_from_buffer(renderer, scene_buffer->buffer);
	if (texture != NULL && scene_buffer->own_buffer) {
		scene_buffer->own_buffer = false;
		wlr_buffer_unlock(scene_buffer->buffer);
	}
	scene_buffer_set_texture(scene_buffer, texture);
	return texture;
}

void scene_node_get_size(struct wlr_scene_node *node, int *width, int *height) {
	struct wlr_box box;
	scene_node_get_bounding_box(node, &box);
	*width = box.width;
	*height = box.height;
}

void wlr_scene_node_set_accepts_input(struct wlr_scene_node *node,
		bool accepts_input) {
	// Not a drawing change: the node's frame, its damage and its place in the
	// stack are the same, and the only thing that reads this is a hit-test
	node->accepts_input = accepts_input;
}

void wlr_scene_node_set_enabled(struct wlr_scene_node *node, bool enabled) {
	if (node->enabled == enabled) {
		return;
	}

	int x, y;
	pixman_region32_t visible;
	pixman_region32_init(&visible);
	if (wlr_scene_node_coords(node, &x, &y)) {
		scene_node_visibility(node, &visible);
	}

	node->enabled = enabled;

	scene_node_invalidate_bounding_box(node);
	scene_node_update(node, &visible);
}

void wlr_scene_node_set_position(struct wlr_scene_node *node, int x, int y) {
	if (node->x == x && node->y == y) {
		return;
	}

	node->x = x;
	node->y = y;

	scene_node_invalidate_bounding_box(node);
	scene_node_update(node, NULL);
}

void wlr_scene_node_place_above(struct wlr_scene_node *node,
		struct wlr_scene_node *sibling) {
	assert(node != sibling);
	assert(node->parent == sibling->parent);

	if (node->link.prev == &sibling->link) {
		return;
	}

	wl_list_remove(&node->link);
	wl_list_insert(&sibling->link, &node->link);
	scene_node_update(node, NULL);
}

void wlr_scene_node_place_below(struct wlr_scene_node *node,
		struct wlr_scene_node *sibling) {
	assert(node != sibling);
	assert(node->parent == sibling->parent);

	if (node->link.next == &sibling->link) {
		return;
	}

	wl_list_remove(&node->link);
	wl_list_insert(sibling->link.prev, &node->link);
	scene_node_update(node, NULL);
}

void wlr_scene_node_raise_to_top(struct wlr_scene_node *node) {
	struct wlr_scene_node *current_top = wl_container_of(
		node->parent->children.prev, current_top, link);
	if (node == current_top) {
		return;
	}
	wlr_scene_node_place_above(node, current_top);
}

void wlr_scene_node_lower_to_bottom(struct wlr_scene_node *node) {
	struct wlr_scene_node *current_bottom = wl_container_of(
		node->parent->children.next, current_bottom, link);
	if (node == current_bottom) {
		return;
	}
	wlr_scene_node_place_below(node, current_bottom);
}

void wlr_scene_node_reparent(struct wlr_scene_node *node,
		struct wlr_scene_tree *new_parent) {
	assert(new_parent != NULL);

	if (node->parent == new_parent) {
		return;
	}

	/* Ensure that a node cannot become its own ancestor */
	for (struct wlr_scene_tree *ancestor = new_parent; ancestor != NULL;
			ancestor = ancestor->node.parent) {
		assert(&ancestor->node != node);
	}

	int x, y;
	pixman_region32_t visible;
	pixman_region32_init(&visible);
	if (wlr_scene_node_coords(node, &x, &y)) {
		scene_node_visibility(node, &visible);
	}

	scene_node_invalidate_bounding_box(node);

	wl_list_remove(&node->link);
	node->parent = new_parent;
	wl_list_insert(new_parent->children.prev, &node->link);

	scene_node_invalidate_bounding_box(node);
	scene_node_update(node, &visible);
}

bool wlr_scene_node_coords(struct wlr_scene_node *node,
		int *lx_ptr, int *ly_ptr) {
	assert(node);

	int lx = 0, ly = 0;
	bool enabled = true;
	while (true) {
		lx += node->x;
		ly += node->y;
		enabled = enabled && node->enabled;
		if (node->parent == NULL) {
			break;
		}

		node = &node->parent->node;
	}

	*lx_ptr = lx;
	*ly_ptr = ly;
	return enabled;
}

static void scene_node_for_each_scene_buffer(struct wlr_scene_node *node,
		int lx, int ly, wlr_scene_buffer_iterator_func_t user_iterator,
		void *user_data) {
	if (!node->enabled) {
		return;
	}

	lx += node->x;
	ly += node->y;

	if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_buffer *scene_buffer = wlr_scene_buffer_from_node(node);
		user_iterator(scene_buffer, lx, ly, user_data);
	} else if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *scene_tree = wlr_scene_tree_from_node(node);
		struct wlr_scene_node *child;
		wl_list_for_each(child, &scene_tree->children, link) {
			scene_node_for_each_scene_buffer(child, lx, ly, user_iterator, user_data);
		}
	}
}

void wlr_scene_node_for_each_buffer(struct wlr_scene_node *node,
		wlr_scene_buffer_iterator_func_t user_iterator, void *user_data) {
	scene_node_for_each_scene_buffer(node, 0, 0, user_iterator, user_data);
}

struct scene_corner_source {
	struct fx_corner_radii radii;
	struct wlr_box box;
};

static void set_scene_buffer_corner_radii(struct wlr_scene_buffer *buffer,
		int sx, int sy, void *data) {
	const struct scene_corner_source *source = data;
	int width = buffer->dst_width > 0 ? buffer->dst_width
		: buffer->buffer != NULL ? buffer->buffer->width : 0;
	int height = buffer->dst_height > 0 ? buffer->dst_height
		: buffer->buffer != NULL ? buffer->buffer->height : 0;
	if (width <= 0 || height <= 0) {
		wlr_scene_buffer_set_corner_radii(buffer, source->radii);
		return;
	}
	const struct wlr_box *box = &source->box;
	bool left = sx <= box->x;
	bool right = sx + width >= box->x + box->width;
	bool top = sy <= box->y;
	bool bottom = sy + height >= box->y + box->height;
	wlr_scene_buffer_set_corner_radii(buffer, corner_radii_new(
		top && left ? source->radii.top_left : 0,
		top && right ? source->radii.top_right : 0,
		bottom && right ? source->radii.bottom_right : 0,
		bottom && left ? source->radii.bottom_left : 0));
}

void wlr_scene_tree_set_corner_radii(struct wlr_scene_tree *tree,
		struct wlr_box box, struct fx_corner_radii radii) {
	struct scene_corner_source source = { .radii = radii, .box = box };
	// The walk starts at the tree's parent; cancel the tree's own offset so
	// `box` is in the tree's coordinates.
	scene_node_for_each_scene_buffer(&tree->node,
		-tree->node.x, -tree->node.y, set_scene_buffer_corner_radii,
		&source);
}

/* The warp of a whole tree, kept as an addon on the tree's node. The nodes one
 * call bound are the ones the next call has to hand back when they left the
 * subtree — a walk only reaches what is in it now — and a node that kept the
 * model across calls is one the refresh damages without the walk. Per-node
 * state goes in node->addons; this one belongs to the tree the walk starts
 * from, so it is an addon of its own on that node. */
struct scene_tree_warp_binding {
	struct wlr_scene_node *node;
	struct wl_listener destroy;
	bool seen;
	struct wl_list link;
};

struct scene_tree_warp {
	struct wlr_addon addon;
	struct wl_list bindings;
};

static void scene_tree_warp_binding_drop(struct scene_tree_warp_binding *binding) {
	wl_list_remove(&binding->destroy.link);
	wl_list_remove(&binding->link);
	free(binding);
}

static void scene_tree_warp_handle_node_destroy(struct wl_listener *listener,
		void *data) {
	struct scene_tree_warp_binding *binding =
		wl_container_of(listener, binding, destroy);
	// The node is going away with its warp, so there is nothing to unbind;
	// only the record goes, or the refresh would read a freed node
	wl_list_remove(&binding->destroy.link);
	wl_list_init(&binding->destroy.link);
	wl_list_remove(&binding->link);
	free(binding);
}

static void scene_tree_warp_destroy(struct wlr_addon *addon) {
	struct scene_tree_warp *state = wl_container_of(addon, state, addon);
	struct scene_tree_warp_binding *binding, *tmp;
	wl_list_for_each_safe(binding, tmp, &state->bindings, link) {
		// The tree is being destroyed and its nodes with it; only records go
		wl_list_remove(&binding->destroy.link);
		wl_list_remove(&binding->link);
		free(binding);
	}
	free(state);
}

static const struct wlr_addon_interface scene_tree_warp_impl = {
	.name = "wlr_scene_tree_warp",
	.destroy = scene_tree_warp_destroy,
};

static struct scene_tree_warp *scene_tree_warp_state(
		struct wlr_scene_tree *tree) {
	struct wlr_addon *addon =
		wlr_addon_find(&tree->node.addons, tree, &scene_tree_warp_impl);
	if (addon != NULL) {
		struct scene_tree_warp *existing =
			wl_container_of(addon, existing, addon);
		return existing;
	}
	struct scene_tree_warp *state = calloc(1, sizeof(*state));
	if (state == NULL) {
		return NULL;
	}
	wl_list_init(&state->bindings);
	wlr_addon_init(&state->addon, &tree->node.addons, tree,
		&scene_tree_warp_impl);
	return state;
}

static void scene_tree_warp_bind(struct wlr_scene_node *node,
		struct scene_tree_warp *state, struct wlr_fx_warp *warp,
		int rel_x, int rel_y) {
	struct scene_tree_warp_binding *binding = NULL;
	struct scene_tree_warp_binding *b;
	wl_list_for_each(b, &state->bindings, link) {
		if (b->node == node) {
			binding = b;
			break;
		}
	}
	if (binding == NULL) {
		binding = calloc(1, sizeof(*binding));
		if (binding == NULL) {
			return;
		}
		binding->node = node;
		binding->destroy.notify = scene_tree_warp_handle_node_destroy;
		wl_signal_add(&node->events.destroy, &binding->destroy);
		wl_list_insert(state->bindings.prev, &binding->link);
	}
	binding->seen = true;

	// The setters damage the old and the new shape themselves, so the walk
	// owes no damage of its own
	switch (node->type) {
	case WLR_SCENE_NODE_BUFFER:
		wlr_scene_buffer_set_warp_at(wlr_scene_buffer_from_node(node),
			warp, rel_x, rel_y);
		break;
	case WLR_SCENE_NODE_RECT:
		wlr_scene_rect_set_warp(wlr_scene_rect_from_node(node),
			warp, rel_x, rel_y);
		break;
	case WLR_SCENE_NODE_BLUR:
		wlr_scene_blur_set_warp(wlr_scene_blur_from_node(node),
			warp, rel_x, rel_y);
		break;
	case WLR_SCENE_NODE_SHADOW:
		wlr_scene_shadow_set_warp(wlr_scene_shadow_from_node(node),
			warp, rel_x, rel_y);
		break;
	default:
		break;
	}
}

static void scene_tree_warp_unbind(struct scene_tree_warp_binding *binding) {
	struct wlr_scene_node *node = binding->node;
	// A NULL model draws the node as its box again, and damages the shape the
	// patch covered on the way out; a node that was destroyed never gets here
	switch (node->type) {
	case WLR_SCENE_NODE_BUFFER:
		wlr_scene_buffer_set_warp(wlr_scene_buffer_from_node(node), NULL);
		break;
	case WLR_SCENE_NODE_RECT:
		wlr_scene_rect_set_warp(wlr_scene_rect_from_node(node), NULL, 0, 0);
		break;
	case WLR_SCENE_NODE_BLUR:
		wlr_scene_blur_set_warp(wlr_scene_blur_from_node(node), NULL, 0, 0);
		break;
	case WLR_SCENE_NODE_SHADOW:
		wlr_scene_shadow_set_warp(wlr_scene_shadow_from_node(node), NULL, 0, 0);
		break;
	default:
		break;
	}
}

static void scene_tree_warp_walk(struct wlr_scene_node *node, int lx, int ly,
		struct scene_tree_warp *state, struct wlr_fx_warp *warp,
		int x, int y) {
	// A disabled node is not drawn and not bound: the model on it would be
	// one nobody sees, and the next call hands it back (a node that comes
	// back is bound again by that call)
	if (!node->enabled) {
		return;
	}
	lx += node->x;
	ly += node->y;

	switch (node->type) {
	case WLR_SCENE_NODE_TREE:;
		struct wlr_scene_tree *tree = wlr_scene_tree_from_node(node);
		struct wlr_scene_node *child;
		wl_list_for_each(child, &tree->children, link) {
			scene_tree_warp_walk(child, lx, ly, state, warp, x, y);
		}
		return;
	case WLR_SCENE_NODE_BUFFER:
	case WLR_SCENE_NODE_RECT:
	case WLR_SCENE_NODE_BLUR:
	case WLR_SCENE_NODE_SHADOW:
		scene_tree_warp_bind(node, state, warp, lx - x, ly - y);
		return;
	default:
		return;
	}
}

void wlr_scene_tree_set_warp(struct wlr_scene_tree *tree,
		struct wlr_fx_warp *warp, int x, int y) {
	if (warp == NULL) {
		// Every node the tree ever bound goes back to its box, including the
		// ones that left the subtree since: the walk cannot reach those,
		// which is what the state is for. A destroyed node never gets here
		struct scene_tree_warp *old = scene_tree_warp_state(tree);
		if (old == NULL) {
			return;
		}
		struct scene_tree_warp_binding *binding, *tmp;
		wl_list_for_each_safe(binding, tmp, &old->bindings, link) {
			scene_tree_warp_unbind(binding);
			scene_tree_warp_binding_drop(binding);
		}
		wlr_addon_finish(&old->addon);
		free(old);
		return;
	}

	struct scene_tree_warp *state = scene_tree_warp_state(tree);
	if (state == NULL) {
		wlr_log(WLR_ERROR, "wlr_scene_tree_set_warp: no state for the tree");
		return;
	}

	struct scene_tree_warp_binding *binding;
	wl_list_for_each(binding, &state->bindings, link) {
		binding->seen = false;
	}
	// The walk's coordinates are the tree's own: a node at the tree's origin
	// sits at (0,0), and `x` and `y` are the model's origin in that space
	scene_tree_warp_walk(&tree->node, -tree->node.x, -tree->node.y,
		state, warp, x, y);

	// A node the walk did not reach has left the subtree since the last call
	// (hidden, rebuilt, taken out): it goes back to its box now, while the
	// model is still alive to damage the shape it was drawn as
	struct scene_tree_warp_binding *tmp;
	wl_list_for_each_safe(binding, tmp, &state->bindings, link) {
		if (binding->seen) {
			continue;
		}
		scene_tree_warp_unbind(binding);
		scene_tree_warp_binding_drop(binding);
	}
}

void wlr_scene_tree_warp_refresh(struct wlr_scene_tree *tree) {
	// The model has been stepped in place: every node on it damages the shape
	// the last frame drew and the shape the field draws now. This is the walk
	// the compositor owed per frame; the refreshes damage the hull themselves
	struct wlr_addon *addon =
		wlr_addon_find(&tree->node.addons, tree, &scene_tree_warp_impl);
	if (addon == NULL) {
		return;
	}
	struct scene_tree_warp *state = wl_container_of(addon, state, addon);
	struct scene_tree_warp_binding *binding;
	wl_list_for_each(binding, &state->bindings, link) {
		switch (binding->node->type) {
		case WLR_SCENE_NODE_BUFFER:
			wlr_scene_buffer_warp_refresh(
				wlr_scene_buffer_from_node(binding->node));
			break;
		case WLR_SCENE_NODE_RECT:
			wlr_scene_rect_warp_refresh(
				wlr_scene_rect_from_node(binding->node));
			break;
		case WLR_SCENE_NODE_SHADOW:
			wlr_scene_shadow_warp_refresh(
				wlr_scene_shadow_from_node(binding->node));
			break;
		default:
			break;
		}
	}
}


struct node_at_data {
	double lx, ly;
	double rx, ry;
	struct wlr_scene_node *node;
};

static bool scene_node_at_iterator(struct wlr_scene_node *node,
		int lx, int ly, void *data) {
	struct node_at_data *at_data = data;

	// Drawn, but not under the pointer: the walk goes on to what is below it
	if (!node->accepts_input) {
		return false;
	}

	if (!scene_node_contains_clip(node, (int)floor(at_data->lx),
			(int)floor(at_data->ly))) {
		return false;
	}

	double rx = at_data->lx - lx;
	double ry = at_data->ly - ly;

	if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_buffer *scene_buffer = wlr_scene_buffer_from_node(node);

		if (scene_buffer->point_accepts_input &&
				!scene_buffer->point_accepts_input(scene_buffer, &rx, &ry)) {
			return false;
		}
	}

	at_data->rx = rx;
	at_data->ry = ry;
	at_data->node = node;
	return true;
}

struct wlr_scene_node *wlr_scene_node_at(struct wlr_scene_node *node,
		double lx, double ly, double *nx, double *ny) {
	struct wlr_box box = {
		.x = floor(lx),
		.y = floor(ly),
		.width = 1,
		.height = 1
	};

	struct node_at_data data = {
		.lx = lx,
		.ly = ly
	};

	if (scene_nodes_in_box(node, &box, scene_node_at_iterator, &data)) {
		if (nx) {
			*nx = data.rx;
		}
		if (ny) {
			*ny = data.ry;
		}
		return data.node;
	}

	return NULL;
}

static float get_luminance_multiplier(const struct wlr_color_luminances *src_lum,
		const struct wlr_color_luminances *dst_lum) {
	return (dst_lum->reference / src_lum->reference) * (src_lum->max / dst_lum->max);
}

// Computes the GLES fx options for a rect/buffer node: corner radii and the
// clipped region, both converted from logical to framebuffer coordinates.
// node_x/node_y are the node position in scene coordinates.
static struct wlr_gles2_fx_options scene_fx_options(struct fx_corner_radii radii,
		struct clipped_region clipped_region, const struct render_data *data,
		int node_x, int node_y, float squircle) {
	// The radii are named in scene coordinates, the shader needs them on the box
	// in buffer coordinates. fx_corner_radii_transform() rotates the corners in
	// the opposite direction to wlr_box_transform() (which is why scenefx passes
	// it data->transform as it is, while the box mapping uses the inverse as it
	// goes scene -> buffer). Feeding it the inverse here made 90 and 270 put the
	// rounding on the opposite corner - one that sits on the screen edge, so a
	// notch of rootcolor was cut into it. 180 and the mirrored transforms are
	// self-inverse, which is why they looked right.
	enum wl_output_transform transform = data->transform;

	struct fx_corner_radii corners = radii;
	fx_corner_radii_transform(transform, &corners);

	struct wlr_gles2_fx_options fx = {
		.corners = fx_corner_radii_scale(corners, data->scale),
		.clipped_region = {
			.corners = {0},
			.area = {0},
		},
		/* The node's own exponent when it has one, the scene's otherwise;
		 * 2 (the default) is a circle, which is what the mask was before
		 * the exponent existed. */
		.squircle = scene_squircle_for(data->output->scene, squircle),
		/* A colour filter is the texture's own option, not the path's */
		.color_filter = FX_COLOR_FILTER_NONE,
	};

	if (!wlr_box_empty(&clipped_region.area)) {
		struct wlr_box area = clipped_region.area;
		area.x += node_x - data->logical.x;
		area.y += node_y - data->logical.y;
		transform_output_box(&area, data);
		fx.clipped_region.area = area;

		struct fx_corner_radii clip_corners = clipped_region.corners;
		fx_corner_radii_transform(transform, &clip_corners);
		fx.clipped_region.corners = fx_corner_radii_scale(clip_corners, data->scale);
	}

	return fx;
}

// The warp's patch as a triangle list, for a buffer drawn through a warp model:
// a grid of cells, each two triangles, with the patch's own positions and the
// source rect's texture coordinates. Positions are 0..1 of the destination box,
// which is the space the pass's quad uses, so the node's scale and position are
// already in the projection.
// Sixteen cells a side, measured against eight on a held 1000x700 decorated drag
// (`tools/perf_warp.py`, GLES2 and Vulkan, still window and a --video one): the
// finer grid costs 0.1-0.2 ms a frame (~2% of a 6.5 ms drag frame, Vulkan; GLES2
// within noise) and the worst distance between the patch and the flat triangles
// at `warp = 24` drops from 0.92 px to 0.26 px (`test_warp.c`).
#define WARP_MESH_CELLS 16
// The grid a node is drawn through is the cells above plus, for a node that
// stops painting at a cut of its own (a ring's hole), the two lines the cut
// starts and ends on. Without them the cut is a line the shader measures from
// an interpolated uv, and a cell straddling it puts that line where the field
// does not: the sliver between it and the node next to it is a crack of backdrop
// along the seam, which is the light line under the bar of a dragged window.
// A pixel fraction the mesh reaches past its box, to overlap the node it meets
// at an edge (see scene_warp_box_mesh())
#define WARP_MESH_OVERLAP (1.0 / 1024.0)
#define WARP_MESH_MAX_LINES (WARP_MESH_CELLS + 3)
#define WARP_MESH_MAX_VERTICES \
	((WARP_MESH_MAX_LINES - 1) * (WARP_MESH_MAX_LINES - 1) * 6)

// The warp's patch as a triangle list: a grid of cells, each two triangles, with
// the patch's own positions and the point of the undeformed box each vertex came
// from as its uv. Positions are 0..1 of the box, which is the space the pass's
// quad uses, so the node's scale and position are already in the projection; the
// uv is 0..1 of the box as well, and what draws the mesh maps it: a buffer to its
// texture coordinates, a rect to the shapes it measures (see quad_round.frag).
// Returns the vertex count, up to WARP_MESH_MAX_VERTICES, or 0 for a box with no
// area.
// The box a deformed buffer covers, measured on the grid the mesh is built from
// rather than on the model's control points: the field is a cubic read past its
// own box for a node on the edge of it, and what it does there is not inside the
// control points' hull. The damage has to be what is drawn, or a frame of the
// stretch is left on the screen where nothing will repaint it.
static struct wlr_box scene_buffer_warp_bounds(
		struct wlr_scene_buffer *scene_buffer) {
	int width = scene_buffer->dst_width, height = scene_buffer->dst_height;
	if (width <= 0 || height <= 0) {
		width = scene_buffer->buffer_width;
		height = scene_buffer->buffer_height;
		wlr_output_transform_coords(scene_buffer->transform, &width, &height);
	}
	if (scene_buffer->warp == NULL || width <= 0 || height <= 0) {
		return (struct wlr_box){.width = width, .height = height};
	}

	// The buffer's own grid, read at the place it has in the model: a bar's
	// title is a buffer over part of the window's box, and the model's field at
	// that part is what bends it
	return scene_warp_box_bounds(scene_buffer->warp, scene_buffer->warp_x,
		scene_buffer->warp_y, width, height, NULL);
}

static bool scene_buffer_warp_mesh(struct wlr_scene_buffer *scene_buffer,
		enum wl_output_transform transform, struct wlr_fx_mesh_vertex *verts,
		struct wlr_fx_mesh *mesh) {
	int width = scene_buffer->dst_width, height = scene_buffer->dst_height;
	if (width <= 0 || height <= 0) {
		// No explicit destination size: the buffer's own is the box, as in
		// the node's bounding box
		width = scene_buffer->buffer_width;
		height = scene_buffer->buffer_height;
		wlr_output_transform_coords(scene_buffer->transform, &width, &height);
	}
	if (!scene_warp_box_mesh(scene_buffer->warp, scene_buffer->warp_x,
			scene_buffer->warp_y, width, height, NULL, transform, verts,
			mesh)) {
		return false;
	}
	return true;
}

// A node's own grid pushed through the model, in the node's pixels: the nodes
// the mesh is made of, and what the bounds are measured on. The node covers its
// grid's hull, which is what the damage has to include — the model's own hull is
// in the model's space and says nothing about where this node ended up. A rect
// and a shadow share the whole of it: both carry pixels, a place in the model
// and a box of their own.
struct warp_grid {
	double xs[WARP_MESH_MAX_LINES], ys[WARP_MESH_MAX_LINES];
	int nx, ny;
};

// One axis of the grid, in 0..1 of the node's box: the even cells, and the
// node's own cut if it has one. A cut is a line the node stops painting at, and
// the node next to it starts — the top of a ring's hole is the bar's bottom
// edge. Left to be read across a whole cell, that line lands where the field
// does not, and the sliver between it and the node next to it is a crack of
// backdrop along the seam (the light line under the bar, TODO.md).
static int warp_lines(double *lines, int length, int cut_start, int cut_end) {
	int n = 0;
	for (int i = 0; i <= WARP_MESH_CELLS; i++) {
		lines[n++] = (double)i / WARP_MESH_CELLS;
	}
	int cuts[2] = {cut_start, cut_end};
	for (int c = 0; c < 2; c++) {
		if (cuts[c] <= 0 || cuts[c] >= length) {
			continue;
		}
		double u = (double)cuts[c] / length;
		bool known = false;
		for (int i = 0; i < n; i++) {
			if (fabs(lines[i] - u) < 1e-6) {
				known = true;
				break;
			}
		}
		if (known || n >= WARP_MESH_MAX_LINES) {
			continue;
		}
		lines[n++] = u;
	}
	for (int i = 1; i < n; i++) {
		double line = lines[i];
		int j = i - 1;
		while (j >= 0 && lines[j] > line) {
			lines[j + 1] = lines[j];
			j--;
		}
		lines[j + 1] = line;
	}
	return n;
}

// The grid a node of `width`x`height` pixels is drawn through, in 0..1 of its
// box. `clip` is the node's own clip in its pixels, or NULL.
static void warp_box_grid(struct warp_grid *grid, int width, int height,
		const struct wlr_box *clip) {
	bool cut = clip != NULL && !wlr_box_empty(clip);
	int x0 = cut ? clip->x : 0, x1 = cut ? clip->x + clip->width : 0;
	int y0 = cut ? clip->y : 0, y1 = cut ? clip->y + clip->height : 0;
	grid->nx = warp_lines(grid->xs, width, x0, x1);
	grid->ny = warp_lines(grid->ys, height, y0, y1);
}

static void scene_warp_box_nodes(struct wlr_fx_warp *warp, int warp_x, int warp_y,
		int width, int height, const struct warp_grid *grid,
		double nodes[WARP_MESH_MAX_LINES * WARP_MESH_MAX_LINES][2]) {
	for (int j = 0; j < grid->ny; j++) {
		for (int i = 0; i < grid->nx; i++) {
			double px = warp_x + grid->xs[i] * width;
			double py = warp_y + grid->ys[j] * height;
			double x = 0.0, y = 0.0;
			wlr_fx_warp_evaluate_at(warp, px, py, &x, &y);
			nodes[j * grid->nx + i][0] = x - warp_x;
			nodes[j * grid->nx + i][1] = y - warp_y;
		}
	}
}

// The box a warped node covers: the hull of its deformed corner grid
static struct wlr_box scene_warp_box_bounds(struct wlr_fx_warp *warp, int warp_x,
		int warp_y, int width, int height, const struct wlr_box *clip) {
	if (warp == NULL) {
		return (struct wlr_box){0, 0, width, height};
	}

	struct warp_grid grid;
	warp_box_grid(&grid, width, height, clip);
	double nodes[WARP_MESH_MAX_LINES * WARP_MESH_MAX_LINES][2];
	scene_warp_box_nodes(warp, warp_x, warp_y, width, height, &grid, nodes);

	int count = grid.nx * grid.ny;
	double left = nodes[0][0], top = nodes[0][1];
	double right = left, bottom = top;
	for (int i = 1; i < count; i++) {
		left = fmin(left, nodes[i][0]);
		top = fmin(top, nodes[i][1]);
		right = fmax(right, nodes[i][0]);
		bottom = fmax(bottom, nodes[i][1]);
	}

	// A Whole pixel more, for the antialiased edge of the deformation
	int x0 = (int)floor(left) - 1, y0 = (int)floor(top) - 1;
	int x1 = (int)ceil(right) + 1, y1 = (int)ceil(bottom) + 1;
	return (struct wlr_box){.x = x0, .y = y0, .width = x1 - x0, .height = y1 - y0};
}

static struct wlr_box scene_rect_warp_bounds(struct wlr_scene_rect *scene_rect) {
	return scene_warp_box_bounds(scene_rect->warp, scene_rect->warp_x,
		scene_rect->warp_y, scene_rect->width, scene_rect->height,
		&scene_rect->clipped_region.area);
}

static struct wlr_box scene_blur_warp_bounds(struct wlr_scene_blur *scene_blur) {
	return scene_warp_box_bounds(scene_blur->warp, scene_blur->warp_x,
		scene_blur->warp_y, scene_blur->width, scene_blur->height,
		&scene_blur->clipped_region.area);
}

/* A normalized point of the node's own box, mapped into the box the output
 * transform puts it at on the buffer: the same mapping `wlr_box_transform()`
 * gives the node's box, applied to a point. The mesh is built in scene
 * coordinates and the renderer draws it in the buffer's, so on a rotated
 * output both the deformed positions and the box-space uv turn with the node
 * instead of bending in the untransformed screen. */
static void scene_warp_transform_point(float *x, float *y,
		enum wl_output_transform transform) {
	const float u = *x, v = *y;
	switch (transform) {
	case WL_OUTPUT_TRANSFORM_NORMAL:
		break;
	case WL_OUTPUT_TRANSFORM_90:
		*x = v;
		*y = 1.0f - u;
		break;
	case WL_OUTPUT_TRANSFORM_180:
		*x = 1.0f - u;
		*y = 1.0f - v;
		break;
	case WL_OUTPUT_TRANSFORM_270:
		*x = 1.0f - v;
		*y = u;
		break;
	case WL_OUTPUT_TRANSFORM_FLIPPED:
		*x = 1.0f - u;
		*y = v;
		break;
	case WL_OUTPUT_TRANSFORM_FLIPPED_90:
		*x = v;
		*y = u;
		break;
	case WL_OUTPUT_TRANSFORM_FLIPPED_180:
		*x = u;
		*y = 1.0f - v;
		break;
	case WL_OUTPUT_TRANSFORM_FLIPPED_270:
		*x = 1.0f - v;
		*y = 1.0f - u;
		break;
	}
}

static bool scene_warp_box_mesh(struct wlr_fx_warp *warp, int warp_x, int warp_y,
		int width, int height, const struct wlr_box *clip,
		enum wl_output_transform transform,
		struct wlr_fx_mesh_vertex *verts, struct wlr_fx_mesh *mesh) {
	if (warp == NULL || width <= 0 || height <= 0) {
		return false;
	}

	struct warp_grid grid;
	warp_box_grid(&grid, width, height, clip);
	double nodes[WARP_MESH_MAX_LINES * WARP_MESH_MAX_LINES][2];
	scene_warp_box_nodes(warp, warp_x, warp_y, width, height, &grid, nodes);

	// Two nodes meeting along an edge (a bar and the body under it) are
	// tessellated on their own, and the 0..1 division and the pass's
	// multiply put their shared edge a float rounding apart. When the edge
	// passes through a pixel centre, that rounding is a pixel of backdrop
	// between them: the mesh reaches WARP_MESH_OVERLAP past its own box, so
	// the two edges overlap instead of meeting
	for (int j = 0; j < grid.ny; j++) {
		for (int i = 0; i < grid.nx; i++) {
			double *node = nodes[j * grid.nx + i];
			if (i == 0) {
				node[0] -= WARP_MESH_OVERLAP;
			} else if (i == grid.nx - 1) {
				node[0] += WARP_MESH_OVERLAP;
			}
			if (j == 0) {
				node[1] -= WARP_MESH_OVERLAP;
			} else if (j == grid.ny - 1) {
				node[1] += WARP_MESH_OVERLAP;
			}
		}
	}

	size_t n = 0;
	for (int j = 0; j + 1 < grid.ny; j++) {
		for (int i = 0; i + 1 < grid.nx; i++) {
			int idx[4] = {
				j * grid.nx + i,
				j * grid.nx + i + 1,
				(j + 1) * grid.nx + i,
				(j + 1) * grid.nx + i + 1,
			};
			// The uv is the rect's own box, 0..1 of it: that is the space its
			// corners, its cutout, its vignette and its gradient are measured in
			double cell_u[2] = {grid.xs[i], grid.xs[i + 1]};
			double cell_v[2] = {grid.ys[j], grid.ys[j + 1]};
			int tris[2][3] = {{0, 1, 2}, {1, 3, 2}};
			for (int t = 0; t < 2; t++) {
				for (int k = 0; k < 3; k++) {
					int v = idx[tris[t][k]];
					int ci = (tris[t][k] == 0 || tris[t][k] == 2) ? 0 : 1;
					int cj = (tris[t][k] < 2) ? 0 : 1;
					float x = (float)(nodes[v][0] / width);
					float y = (float)(nodes[v][1] / height);
					float u = (float)cell_u[ci];
					float vcoord = (float)cell_v[cj];
					scene_warp_transform_point(&x, &y, transform);
					scene_warp_transform_point(&u, &vcoord, transform);
					verts[n++] = (struct wlr_fx_mesh_vertex){
						.x = x,
						.y = y,
						.u = u,
						.v = vcoord,
					};
				}
			}
		}
	}

	*mesh = (struct wlr_fx_mesh){.vertices = verts, .len = n};
	return true;
}

static bool scene_rect_warp_mesh(struct wlr_scene_rect *scene_rect,
		enum wl_output_transform transform,
		struct wlr_fx_mesh_vertex *verts, struct wlr_fx_mesh *mesh) {
	return scene_warp_box_mesh(scene_rect->warp, scene_rect->warp_x,
		scene_rect->warp_y, scene_rect->width, scene_rect->height,
		&scene_rect->clipped_region.area, transform, verts, mesh);
}

static bool scene_blur_warp_mesh(struct wlr_scene_blur *scene_blur,
		enum wl_output_transform transform,
		struct wlr_fx_mesh_vertex *verts, struct wlr_fx_mesh *mesh) {
	return scene_warp_box_mesh(scene_blur->warp, scene_blur->warp_x,
		scene_blur->warp_y, scene_blur->width, scene_blur->height,
		&scene_blur->clipped_region.area, transform, verts, mesh);
}

// A warped shadow is built and damaged exactly like a warped rect: same box,
// same place in the model, same grid. What it draws is the shadow of the shape
// the grid makes (see wlr_render_pass_add_box_shadow()).
static struct wlr_box scene_shadow_warp_bounds(struct wlr_scene_shadow *shadow) {
	struct wlr_box box = scene_warp_box_bounds(shadow->warp, shadow->warp_x,
		shadow->warp_y, shadow->width, shadow->height, NULL);
	box.x += shadow->offset_x;
	box.y += shadow->offset_y;
	return box;
}

static struct wlr_box scene_shadow_bounds(const struct wlr_scene_shadow *shadow) {
	struct wlr_box box = {
		.x = shadow->offset_x,
		.y = shadow->offset_y,
		.width = shadow->width,
		.height = shadow->height,
	};
	if (shadow->warp != NULL && wlr_fx_warp_is_active(shadow->warp)) {
		struct wlr_box warp_box = scene_shadow_warp_bounds(
			(struct wlr_scene_shadow *)shadow);
		wlr_box_bounds(&box, &box, &warp_box);
	}
	return box;
}

static bool scene_shadow_warp_mesh(struct wlr_scene_shadow *shadow,
		enum wl_output_transform transform,
		struct wlr_fx_mesh_vertex *verts, struct wlr_fx_mesh *mesh) {
	return scene_warp_box_mesh(shadow->warp, shadow->warp_x, shadow->warp_y,
		shadow->width, shadow->height, NULL, transform, verts, mesh);
}

void wlr_scene_shadow_set_warp(struct wlr_scene_shadow *shadow,
		struct wlr_fx_warp *warp, int x, int y) {
	if (shadow->warp == warp && (warp == NULL ||
			(shadow->warp_x == x && shadow->warp_y == y))) {
		return;
	}

	// The same damage a warped rect takes: the shape the last frame drew is
	// past the box when the model bends it, and only the box would be repainted
	pixman_region32_t damage;
	pixman_region32_init(&damage);
	int dx = 0, dy = 0;
	if (shadow->warp != NULL && wlr_scene_node_coords(&shadow->node, &dx, &dy)) {
		struct wlr_box old = scene_shadow_warp_bounds(shadow);
		pixman_region32_union_rect(&damage, &damage, old.x + dx, old.y + dy,
			old.width, old.height);
	}

	shadow->warp = warp;
	shadow->warp_x = warp != NULL ? x : 0;
	shadow->warp_y = warp != NULL ? y : 0;
	shadow->warp_damage = warp != NULL ? scene_shadow_warp_bounds(shadow) :
		(struct wlr_box){0};
	if (warp != NULL) {
		struct wlr_box now = shadow->warp_damage;
		pixman_region32_union_rect(&damage, &damage, now.x + dx, now.y + dy,
			now.width, now.height);
	}
	scene_node_invalidate_bounding_box(&shadow->node);
	scene_node_update(&shadow->node, &damage);
}

void wlr_scene_shadow_warp_refresh(struct wlr_scene_shadow *shadow) {
	if (shadow->warp == NULL) {
		return;
	}

	struct wlr_box box = scene_shadow_warp_bounds(shadow);
	int x, y;
	if (!wlr_scene_node_coords(&shadow->node, &x, &y)) {
		shadow->warp_damage = box;
		return;
	}

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	struct wlr_box old = shadow->warp_damage;
	old.x += x;
	old.y += y;
	pixman_region32_union_rect(&damage, &damage, old.x, old.y, old.width, old.height);
	pixman_region32_union_rect(&damage, &damage, box.x + x, box.y + y,
		box.width, box.height);

	scene_node_invalidate_bounding_box(&shadow->node);
	scene_node_update(&shadow->node, &damage);

	shadow->warp_damage = box;
}

static void scene_debug_entry(struct render_list_entry *entry,
		const char *what, int drawn_width, int drawn_height) {
	if (!scene_debug_on()) {
		return;
	}

	// A skip is only worth a line when the node had nowhere to go: a partial
	// frame legitimately drops everything outside the damage, and that would be
	// a line for every node on every frame. The frames of a `render_log n` run
	// print those too, which is how a node left out of the damage is told from
	// a node with nothing visible
	if (render_log_frames == 0 && strcmp(what, "skip") == 0) {
		return;
	}

	struct wlr_scene_node *node = entry->node;
	int width = 0, height = 0;
	scene_node_get_size(node, &width, &height);
	pixman_box32_t *visible = pixman_region32_extents(&node->visible);
	fprintf(stderr, "render %s type %d at %d,%d %dx%d visible %dx%d+%d+%d"
		" drawn %dx%d\n",
		what, (int)node->type, entry->x, entry->y, width, height,
		visible->x2 - visible->x1, visible->y2 - visible->y1,
		visible->x1, visible->y1, drawn_width, drawn_height);
}

static void scene_entry_render(struct render_list_entry *entry, const struct render_data *data) {
	struct wlr_scene_node *node = entry->node;

	pixman_region32_t render_region;
	pixman_region32_init(&render_region);
	pixman_region32_copy(&render_region, &node->visible);
	pixman_region32_translate(&render_region, -data->logical.x, -data->logical.y);
	logical_to_buffer_coords(&render_region, data, true);
	pixman_region32_intersect(&render_region, &render_region, &data->damage);
	if (pixman_region32_empty(&render_region)) {
		scene_debug_entry(entry, "skip", 0, 0);
		pixman_region32_fini(&render_region);
		return;
	}
	pixman_box32_t *drawn = pixman_region32_extents(&render_region);
	scene_debug_entry(entry, "draw", drawn->x2 - drawn->x1,
		drawn->y2 - drawn->y1);

	int x = entry->x - data->logical.x;
	int y = entry->y - data->logical.y;

	struct wlr_box dst_box = {
		.x = x,
		.y = y,
	};
	// The node's own box, not the one it covers: a mesh carries the bulge in its
	// vertex positions, and a box grown to the warp's hull would stretch the
	// shape and shift it by the hull's offset (the springs move the box's
	// top-left too). The clip is `render_region`, which does follow the hull
	struct wlr_box own_box;
	if (scene_node_get_own_box(node, &own_box)) {
		dst_box.width = own_box.width;
		dst_box.height = own_box.height;
	}
	if (node->type == WLR_SCENE_NODE_SHADOW) {
		struct wlr_scene_shadow *scene_shadow = wlr_scene_shadow_from_node(node);
		dst_box.x += scene_shadow->offset_x;
		dst_box.y += scene_shadow->offset_y;
	}
	transform_output_box(&dst_box, data);

	pixman_region32_t opaque;
	pixman_region32_init(&opaque);
	scene_node_opaque_region(node, x, y, &opaque);
	logical_to_buffer_coords(&opaque, data, false);
	pixman_region32_subtract(&opaque, &render_region, &opaque);

	switch (node->type) {
	case WLR_SCENE_NODE_TREE:
		assert(false);
		break;
	case WLR_SCENE_NODE_RECT:;
		struct wlr_scene_rect *scene_rect = wlr_scene_rect_from_node(node);

		struct wlr_render_rect_options rect_options = {
			.box = dst_box,
			.clip = &render_region,
		};
		if (scene_rect->has_gradient) {
			rect_options.gradient = &scene_rect->gradient;
		} else {
			rect_options.color = (struct wlr_render_color) {
				.r = scene_rect->color[0],
				.g = scene_rect->color[1],
				.b = scene_rect->color[2],
				.a = scene_rect->color[3],
			};
		}

		/* Rounded corners and the cutout go through the generic options: every
		 * renderer applies them (they used to be GLES2-only, which left the
		 * other renderers drawing the plain box - a rounded border became a
		 * filled rectangle). */
		if (!fx_corner_radii_is_empty(&scene_rect->corners) ||
				!wlr_box_empty(&scene_rect->clipped_region.area) ||
				!fx_vignette_is_empty(scene_rect->vignette) ||
				scene_rect->grain > 0.0f) {
			struct wlr_gles2_fx_options fx = scene_fx_options(scene_rect->corners,
				scene_rect->clipped_region, data, entry->x, entry->y,
				scene_rect->squircle);
			rect_options.corners = fx.corners;
			rect_options.clipped_region = fx.clipped_region;
			rect_options.squircle = fx.squircle;
			rect_options.vignette = scene_rect->vignette;
			rect_options.grain = scene_rect->grain;
		}

		/* A warped rect is drawn through the patch's triangles: the frame of a
		 * window that wobbles has to move with it, or the content and the frame
		 * come apart in the middle of a drag. */
		struct wlr_fx_mesh_vertex rect_warp_vertices[WARP_MESH_MAX_VERTICES];
		struct wlr_fx_mesh rect_warp_mesh = {0};
		if (scene_rect->warp != NULL &&
				scene_rect_warp_mesh(scene_rect, data->transform,
					rect_warp_vertices, &rect_warp_mesh)) {
			rect_options.mesh = &rect_warp_mesh;
		}
		wlr_render_pass_add_rect(data->render_pass, &rect_options);
		break;
	case WLR_SCENE_NODE_BLUR:;
		struct wlr_scene_blur *scene_blur = wlr_scene_blur_from_node(node);

		/* The renderers without a blur draw nothing for this node, which is
		 * what they did before the entry point existed. */
		struct wlr_gles2_fx_options blur_fx = scene_fx_options(scene_blur->corners,
			scene_blur->clipped_region, data, entry->x, entry->y,
			scene_blur->squircle);

		struct blur_data blur_data = scene_blur_data_for(
			data->output->scene, scene_blur);
		struct wlr_blur_options blur_options = {
			.base = (struct wlr_render_texture_options) {
				.dst_box = dst_box,
				// The blur is read from the framebuffer, never transformed
				.transform = WL_OUTPUT_TRANSFORM_NORMAL,
				.clip = &render_region,
				.alpha = &scene_blur->alpha,
				.filter_mode = WLR_SCALE_FILTER_BILINEAR,
				.blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
				.corners = blur_fx.corners,
				.clipped_region = blur_fx.clipped_region,
				// The corner's shape travels with its radius, or a
				// squircle window gets a circular blur under it
				.squircle = blur_fx.squircle,
			},
			.blur_data = &blur_data,
			.blur_strength = scene_blur->strength,
			// The cache holds the scene's parameters, not the node's own
			.use_optimized_blur = scene_blur->should_only_blur_bottom_layer &&
				!scene_blur->has_blur_data && scene_blur->adaptive <= 0.0f,
		};
		/* A warped blur is drawn through the patch's triangles: its source is
		 * still the box the window has now, but the picture of the blurred
		 * backdrop bends with the window instead of staying a square under a
		 * window that bent out of it. */
		struct wlr_fx_mesh_vertex blur_warp_vertices[WARP_MESH_MAX_VERTICES];
		struct wlr_fx_mesh blur_warp_mesh = {0};
		if (scene_blur->warp != NULL &&
				scene_blur_warp_mesh(scene_blur, data->transform,
					blur_warp_vertices, &blur_warp_mesh)) {
			blur_options.base.mesh = &blur_warp_mesh;
		}
		wlr_render_pass_add_blur(data->render_pass, &blur_options,
			data->output->output);
		break;
	case WLR_SCENE_NODE_OPTIMIZED_BLUR:;
		struct wlr_scene_optimized_blur *scene_oblur =
			wlr_scene_optimized_blur_from_node(node);

		// The optimized blur is a cached blurred backdrop: it is refreshed only
		// when there is an active blur node in the frame and it is dirty
		if (data->has_blur && scene_oblur->dirty
				&& is_scene_blur_enabled(&data->output->scene->blur_data)) {
			struct wlr_blur_cache_options blur_options = {
				.base = (struct wlr_render_texture_options) {
					.dst_box = dst_box,
					// The backdrop is read from the framebuffer, never transformed
					.transform = WL_OUTPUT_TRANSFORM_NORMAL,
				},
				.blur_data = &data->output->scene->blur_data,
			};
			if (wlr_render_pass_add_optimized_blur(data->render_pass,
					&blur_options, data->output->output)) {
				scene_oblur->dirty = false;
			}
		}
		break;
	case WLR_SCENE_NODE_SHADOW:;
		struct wlr_scene_shadow *scene_shadow = wlr_scene_shadow_from_node(node);

		/* The blur is analytic (the box_shadow shader integrates a Gaussian
		 * over the box), so no offscreen pass is needed. The renderers that
		 * have no shadow path simply draw nothing. */
		struct wlr_render_rect_options shadow_rect = {
			.box = dst_box,
			.color = {
				.r = scene_shadow->color[0],
				.g = scene_shadow->color[1],
				.b = scene_shadow->color[2],
				.a = scene_shadow->color[3],
			},
			.clip = &render_region,
			.blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
		};

		struct fx_corner_radii shadow_corners = scene_shadow->corners;

		/* A shadow under a window that wobbles is cast by the shape the
		 * window is drawn as, not by the box it left: the same triangles, so
		 * the silhouette, the falloff and the cutout bend with it. */
		struct wlr_fx_mesh_vertex shadow_warp_vertices[WARP_MESH_MAX_VERTICES];
		struct wlr_fx_mesh shadow_warp_mesh = {0};
		if (scene_shadow_warp_mesh(scene_shadow, data->transform,
				shadow_warp_vertices, &shadow_warp_mesh)) {
			shadow_rect.mesh = &shadow_warp_mesh;
		}

		bool glow = scene_shadow->glow_range > 0.0f &&
			scene_shadow->glow_power > 0.0f;
		if (glow || scene_shadow->blur_sigma > 0.0f) {
			struct wlr_gles2_fx_options shadow_fx = scene_fx_options(
				shadow_corners, scene_shadow->clipped_region, data,
				entry->x, entry->y, scene_shadow->squircle);

			/* The cutout is already in output coordinates, like the box the
			 * shadow is drawn over (scene_fx_options() translated it). */
			shadow_rect.corners = shadow_fx.corners;
			shadow_rect.clipped_region = shadow_fx.clipped_region;
			shadow_rect.squircle = shadow_fx.squircle;
			wlr_render_pass_add_box_shadow(data->render_pass,
				&(struct wlr_box_shadow_options) {
					.base = shadow_rect,
					/* The pass takes the blur in output buffer pixels, like the
					 * box and the radii it is given; the node's sigma is in
					 * the scene's, so at 1.25 it is 1.25 times as wide. */
					.blur_sigma = glow ? 0.0f :
						scene_shadow->blur_sigma * data->scale,
					.glow_range = glow ?
						scene_shadow->glow_range * data->scale : 0.0f,
					.glow_power = glow ? scene_shadow->glow_power : 0.0f,
				});
		} else {
			/* Zero sigma: a shadow without falloff is the box itself, drawn
			 * as a plain rounded rect. */
			shadow_rect.corners = fx_corner_radii_scale(shadow_corners, data->scale);
			wlr_render_pass_add_rect(data->render_pass, &shadow_rect);
		}
		break;
	case WLR_SCENE_NODE_BUFFER:;
		struct wlr_scene_buffer *scene_buffer = wlr_scene_buffer_from_node(node);

		if (scene_buffer->is_single_pixel_buffer) {
			// Render the buffer as a rect, this is likely to be more efficient
			wlr_render_pass_add_rect(data->render_pass, &(struct wlr_render_rect_options){
				.box = dst_box,
				.color = {
					.r = (float)scene_buffer->single_pixel_buffer_color[0] / (float)UINT32_MAX,
					.g = (float)scene_buffer->single_pixel_buffer_color[1] / (float)UINT32_MAX,
					.b = (float)scene_buffer->single_pixel_buffer_color[2] / (float)UINT32_MAX,
					.a = (float)scene_buffer->single_pixel_buffer_color[3] /
						(float)UINT32_MAX * scene_buffer->opacity,
				},
				.clip = &render_region,
			});
			break;
		}

		struct wlr_texture *texture = scene_buffer_get_texture(scene_buffer,
			data->output->output->renderer);
		if (texture == NULL) {
			scene_output_damage(data->output, &render_region);
			break;
		}

		enum wl_output_transform transform =
			wlr_output_transform_invert(scene_buffer->transform);
		transform = wlr_output_transform_compose(transform, data->transform);

		struct wlr_color_primaries primaries = {0};
		if (scene_buffer->primaries != 0) {
			wlr_color_primaries_from_named(&primaries, scene_buffer->primaries);
		}

		struct wlr_color_luminances src_lum, srgb_lum;
		wlr_color_transfer_function_get_default_luminance(
			scene_buffer->transfer_function, &src_lum);
		wlr_color_transfer_function_get_default_luminance(
			WLR_COLOR_TRANSFER_FUNCTION_SRGB, &srgb_lum);
		float luminance_multiplier = get_luminance_multiplier(&src_lum, &srgb_lum);

		struct wlr_render_texture_options tex_options = {
			.texture = texture,
			.src_box = scene_buffer->src_box,
			.dst_box = dst_box,
			.transform = transform,
			.clip = &render_region,
			.alpha = &scene_buffer->opacity,
			.force_opaque = &scene_buffer->force_opaque,
			.filter_mode = scene_buffer->filter_mode,
			.blend_mode = !data->output->scene->calculate_visibility ||
					!pixman_region32_empty(&opaque) ?
				WLR_RENDER_BLEND_MODE_PREMULTIPLIED : WLR_RENDER_BLEND_MODE_NONE,
			.transfer_function = scene_buffer->transfer_function,
			.primaries = scene_buffer->primaries != 0 ? &primaries : NULL,
			.color_encoding = scene_buffer->color_encoding,
			.color_range = scene_buffer->color_range,
			.luminance_multiplier = &luminance_multiplier,
			.wait_timeline = scene_buffer->wait_timeline,
			.wait_point = scene_buffer->wait_point,
		};

		if (!fx_corner_radii_is_empty(&scene_buffer->corners)) {
			struct wlr_gles2_fx_options fx = scene_fx_options(
				scene_buffer->corners, clipped_region_get_default(),
				data, entry->x, entry->y, scene_buffer->squircle);
			tex_options.corners = fx.corners;
			tex_options.squircle = fx.squircle;
		}
		if (!fx_color_filter_is_identity(&scene_buffer->color_filter)) {
			tex_options.color_filter = &scene_buffer->color_filter;
		}
		struct wlr_fx_mesh_vertex warp_vertices[WARP_MESH_MAX_VERTICES];
		struct wlr_fx_mesh warp_mesh = {0};
		if (scene_buffer->warp != NULL &&
				scene_buffer_warp_mesh(scene_buffer, data->transform,
					warp_vertices, &warp_mesh)) {
			// A deformed buffer is not a box: its rounded corners and its
			// cutout describe the box's quad, which the mesh replaces
			tex_options.mesh = &warp_mesh;
		}
		wlr_render_pass_add_texture(data->render_pass, &tex_options);

		struct wlr_scene_output_sample_event sample_event = {
			.output = data->output,
			.direct_scanout = false,
			.release_timeline = data->output->in_timeline,
			.release_point = data->output->in_point,
		};
		wl_signal_emit_mutable(&scene_buffer->events.output_sample, &sample_event);

		if (entry->highlight_transparent_region) {
			wlr_render_pass_add_rect(data->render_pass, &(struct wlr_render_rect_options){
				.box = dst_box,
				.color = { .r = 0, .g = 0.3, .b = 0, .a = 0.3 },
				.clip = &opaque,
			});
		}

		break;
	}

	pixman_region32_fini(&opaque);
	pixman_region32_fini(&render_region);
}

static void scene_handle_linux_dmabuf_v1_destroy(struct wl_listener *listener,
		void *data) {
	struct wlr_scene *scene =
		wl_container_of(listener, scene, linux_dmabuf_v1_destroy);
	wl_list_remove(&scene->linux_dmabuf_v1_destroy.link);
	wl_list_init(&scene->linux_dmabuf_v1_destroy.link);
	scene->linux_dmabuf_v1 = NULL;
}

void wlr_scene_set_linux_dmabuf_v1(struct wlr_scene *scene,
		struct wlr_linux_dmabuf_v1 *linux_dmabuf_v1) {
	assert(scene->linux_dmabuf_v1 == NULL);
	scene->linux_dmabuf_v1 = linux_dmabuf_v1;
	scene->linux_dmabuf_v1_destroy.notify = scene_handle_linux_dmabuf_v1_destroy;
	wl_signal_add(&linux_dmabuf_v1->events.destroy, &scene->linux_dmabuf_v1_destroy);
}

static void scene_handle_gamma_control_manager_v1_set_gamma(struct wl_listener *listener,
		void *data) {
	const struct wlr_gamma_control_manager_v1_set_gamma_event *event = data;
	struct wlr_scene *scene =
		wl_container_of(listener, scene, gamma_control_manager_v1_set_gamma);
	struct wlr_scene_output *output = wlr_scene_get_scene_output(scene, event->output);
	if (!output) {
		// this scene might not own this output.
		return;
	}

	output->gamma_lut_changed = true;
	output->gamma_lut = event->control;
	wlr_color_transform_unref(output->gamma_lut_color_transform);
	output->gamma_lut_color_transform = wlr_gamma_control_v1_get_color_transform(event->control);
	wlr_output_schedule_frame(output->output);
}

static void scene_handle_gamma_control_manager_v1_destroy(struct wl_listener *listener,
		void *data) {
	struct wlr_scene *scene =
		wl_container_of(listener, scene, gamma_control_manager_v1_destroy);
	wl_list_remove(&scene->gamma_control_manager_v1_destroy.link);
	wl_list_init(&scene->gamma_control_manager_v1_destroy.link);
	wl_list_remove(&scene->gamma_control_manager_v1_set_gamma.link);
	wl_list_init(&scene->gamma_control_manager_v1_set_gamma.link);
	scene->gamma_control_manager_v1 = NULL;

	struct wlr_scene_output *output;
	wl_list_for_each(output, &scene->outputs, link) {
		output->gamma_lut_changed = false;
		output->gamma_lut = NULL;
		wlr_color_transform_unref(output->gamma_lut_color_transform);
		output->gamma_lut_color_transform = NULL;
	}
}

void wlr_scene_set_gamma_control_manager_v1(struct wlr_scene *scene,
	    struct wlr_gamma_control_manager_v1 *gamma_control) {
	assert(scene->gamma_control_manager_v1 == NULL);
	scene->gamma_control_manager_v1 = gamma_control;

	scene->gamma_control_manager_v1_destroy.notify =
		scene_handle_gamma_control_manager_v1_destroy;
	wl_signal_add(&gamma_control->events.destroy, &scene->gamma_control_manager_v1_destroy);
	scene->gamma_control_manager_v1_set_gamma.notify =
		scene_handle_gamma_control_manager_v1_set_gamma;
	wl_signal_add(&gamma_control->events.set_gamma, &scene->gamma_control_manager_v1_set_gamma);
}

static void scene_handle_color_manager_v1_destroy(struct wl_listener *listener, void *data) {
	struct wlr_scene *scene = wl_container_of(listener, scene, color_manager_v1_destroy);
	wl_list_remove(&scene->color_manager_v1_destroy.link);
	wl_list_init(&scene->color_manager_v1_destroy.link);
	scene->color_manager_v1 = NULL;
}

void wlr_scene_set_color_manager_v1(struct wlr_scene *scene, struct wlr_color_manager_v1 *manager) {
	assert(scene->color_manager_v1 == NULL);
	scene->color_manager_v1 = manager;

	scene->color_manager_v1_destroy.notify = scene_handle_color_manager_v1_destroy;
	wl_signal_add(&manager->events.destroy, &scene->color_manager_v1_destroy);
}

static void scene_output_handle_destroy(struct wlr_addon *addon) {
	struct wlr_scene_output *scene_output =
		wl_container_of(addon, scene_output, addon);
	wlr_scene_output_destroy(scene_output);
}

static const struct wlr_addon_interface output_addon_impl = {
	.name = "wlr_scene_output",
	.destroy = scene_output_handle_destroy,
};

static void scene_node_output_update(struct wlr_scene_node *node,
		struct wl_list *outputs, struct wlr_scene_output *ignore,
		struct wlr_scene_output *force) {
	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *scene_tree = wlr_scene_tree_from_node(node);
		struct wlr_scene_node *child;
		wl_list_for_each(child, &scene_tree->children, link) {
			scene_node_output_update(child, outputs, ignore, force);
		}
		return;
	}

	update_node_update_outputs(node, outputs, ignore, force);
}

static void scene_output_update_geometry(struct wlr_scene_output *scene_output,
		bool force_update) {
	scene_output_damage_whole(scene_output);

	scene_node_output_update(&scene_output->scene->tree.node,
			&scene_output->scene->outputs, NULL, force_update ? scene_output : NULL);
}

static void scene_output_handle_commit(struct wl_listener *listener, void *data) {
	struct wlr_scene_output *scene_output = wl_container_of(listener,
		scene_output, output_commit);
	struct wlr_output_event_commit *event = data;
	const struct wlr_output_state *state = event->state;

	// if the output has been committed with a certain damage, we know that region
	// will be acknowledged by the backend so we don't need to keep track of it
	// anymore
	if (state->committed & WLR_OUTPUT_STATE_BUFFER) {
		if (state->committed & WLR_OUTPUT_STATE_DAMAGE) {
			pixman_region32_subtract(&scene_output->pending_commit_damage,
				&scene_output->pending_commit_damage, &state->damage);
		} else {
			pixman_region32_fini(&scene_output->pending_commit_damage);
			pixman_region32_init(&scene_output->pending_commit_damage);
		}
	}

	bool force_update = state->committed & (
		WLR_OUTPUT_STATE_TRANSFORM |
		WLR_OUTPUT_STATE_SCALE |
		WLR_OUTPUT_STATE_SUBPIXEL);

	if (force_update || state->committed & (WLR_OUTPUT_STATE_MODE |
			WLR_OUTPUT_STATE_ENABLED)) {
		scene_output_update_geometry(scene_output, force_update);
	}

	if (scene_output->scene->debug_damage_option == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT &&
			!wl_list_empty(&scene_output->damage_highlight_regions)) {
		wlr_output_schedule_frame(scene_output->output);
	}

	// Next time the output is enabled, try to re-apply the gamma LUT
	if (scene_output->scene->gamma_control_manager_v1 &&
			(state->committed & WLR_OUTPUT_STATE_ENABLED) &&
			!scene_output->output->enabled) {
		scene_output->gamma_lut_changed = true;
	}
}

static void scene_output_handle_damage(struct wl_listener *listener, void *data) {
	struct wlr_scene_output *scene_output = wl_container_of(listener,
		scene_output, output_damage);
	struct wlr_output *output = scene_output->output;
	struct wlr_output_event_damage *event = data;

	int width, height;
	wlr_output_transformed_resolution(output, &width, &height);

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	pixman_region32_copy(&damage, event->damage);
	wlr_region_transform(&damage, &damage,
		wlr_output_transform_invert(output->transform), width, height);
	scene_output_damage(scene_output, &damage);
	pixman_region32_fini(&damage);
}

static void scene_output_handle_needs_frame(struct wl_listener *listener, void *data) {
	struct wlr_scene_output *scene_output = wl_container_of(listener,
		scene_output, output_needs_frame);
	wlr_output_schedule_frame(scene_output->output);
}

struct wlr_scene_output *wlr_scene_output_create(struct wlr_scene *scene,
		struct wlr_output *output) {
	struct wlr_scene_output *scene_output = calloc(1, sizeof(*scene_output));
	if (scene_output == NULL) {
		return NULL;
	}

	scene_output->output = output;
	scene_output->scene = scene;
	wlr_addon_init(&scene_output->addon, &output->addons, scene, &output_addon_impl);

	wlr_damage_ring_init(&scene_output->damage_ring);
	pixman_region32_init(&scene_output->pending_commit_damage);
	wl_list_init(&scene_output->damage_highlight_regions);

	int prev_output_index = -1;
	struct wl_list *prev_output_link = &scene->outputs;

	struct wlr_scene_output *current_output;
	wl_list_for_each(current_output, &scene->outputs, link) {
		if (prev_output_index + 1 != current_output->index) {
			break;
		}

		prev_output_index = current_output->index;
		prev_output_link = &current_output->link;
	}

	int drm_fd = wlr_backend_get_drm_fd(output->backend);
	if (drm_fd >= 0 && output->backend->features.timeline &&
			output->renderer != NULL && output->renderer->features.timeline) {
		scene_output->in_timeline = wlr_drm_syncobj_timeline_create(drm_fd);
		scene_output->out_timeline = wlr_drm_syncobj_timeline_create(drm_fd);
		if (scene_output->in_timeline == NULL || scene_output->out_timeline == NULL) {
			wlr_drm_syncobj_timeline_unref(scene_output->in_timeline);
			wlr_drm_syncobj_timeline_unref(scene_output->out_timeline);
			return NULL;
		}
	}

	scene_output->index = prev_output_index + 1;
	assert(scene_output->index < 64);
	wl_list_insert(prev_output_link, &scene_output->link);

	wl_signal_init(&scene_output->events.destroy);

	scene_output->output_commit.notify = scene_output_handle_commit;
	wl_signal_add(&output->events.commit, &scene_output->output_commit);

	scene_output->output_damage.notify = scene_output_handle_damage;
	wl_signal_add(&output->events.damage, &scene_output->output_damage);

	scene_output->output_needs_frame.notify = scene_output_handle_needs_frame;
	wl_signal_add(&output->events.needs_frame, &scene_output->output_needs_frame);

	scene_output_update_geometry(scene_output, false);

	return scene_output;
}

static void highlight_region_destroy(struct highlight_region *damage) {
	wl_list_remove(&damage->link);
	pixman_region32_fini(&damage->region);
	free(damage);
}

void wlr_scene_output_destroy(struct wlr_scene_output *scene_output) {
	if (scene_output == NULL) {
		return;
	}

	wl_signal_emit_mutable(&scene_output->events.destroy, NULL);

	scene_node_output_update(&scene_output->scene->tree.node,
		&scene_output->scene->outputs, scene_output, NULL);

	assert(wl_list_empty(&scene_output->events.destroy.listener_list));

	struct highlight_region *damage, *tmp_damage;
	wl_list_for_each_safe(damage, tmp_damage, &scene_output->damage_highlight_regions, link) {
		highlight_region_destroy(damage);
	}

	wlr_addon_finish(&scene_output->addon);
	wlr_damage_ring_finish(&scene_output->damage_ring);
	pixman_region32_fini(&scene_output->pending_commit_damage);
	wl_list_remove(&scene_output->link);
	wl_list_remove(&scene_output->output_commit.link);
	wl_list_remove(&scene_output->output_damage.link);
	wl_list_remove(&scene_output->output_needs_frame.link);
	if (scene_output->in_timeline != NULL) {
		wlr_drm_syncobj_timeline_signal(scene_output->in_timeline, UINT64_MAX);
		wlr_drm_syncobj_timeline_unref(scene_output->in_timeline);
	}
	if (scene_output->out_timeline != NULL) {
		wlr_drm_syncobj_timeline_signal(scene_output->out_timeline, UINT64_MAX);
		wlr_drm_syncobj_timeline_unref(scene_output->out_timeline);
	}
	wlr_color_transform_unref(scene_output->gamma_lut_color_transform);
	wlr_color_transform_unref(scene_output->prev_gamma_lut_color_transform);
	wlr_color_transform_unref(scene_output->prev_supplied_color_transform);
	wlr_color_transform_unref(scene_output->combined_color_transform);
	wl_array_release(&scene_output->render_list);
	free(scene_output);
}

struct wlr_scene_output *wlr_scene_get_scene_output(struct wlr_scene *scene,
		struct wlr_output *output) {
	struct wlr_addon *addon =
		wlr_addon_find(&output->addons, scene, &output_addon_impl);
	if (addon == NULL) {
		return NULL;
	}
	struct wlr_scene_output *scene_output =
		wl_container_of(addon, scene_output, addon);
	return scene_output;
}

void wlr_scene_output_set_position(struct wlr_scene_output *scene_output,
		int lx, int ly) {
	if (scene_output->x == lx && scene_output->y == ly) {
		return;
	}

	scene_output->x = lx;
	scene_output->y = ly;

	scene_output_update_geometry(scene_output, false);
}

bool scene_node_is_invisible(struct wlr_scene_node *node) {
	if (node->type == WLR_SCENE_NODE_TREE) {
		return true;
	} else if (node->type == WLR_SCENE_NODE_RECT) {
		struct wlr_scene_rect *rect = wlr_scene_rect_from_node(node);

		return rect_fill_is_invisible(rect);
	} else if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(node);

		return buffer->buffer == NULL && buffer->texture == NULL;
	} else if (node->type == WLR_SCENE_NODE_BLUR) {
		struct wlr_scene_blur *blur = wlr_scene_blur_from_node(node);

		return blur->alpha == 0.0f;
	} else if (node->type == WLR_SCENE_NODE_SHADOW) {
		/* A shadow turned off by a transparent colour draws nothing, but it
		 * used to stay in the render list: direct scanout needs a frame with
		 * a single entry, so an invisible shadow refused it — a fullscreen
		 * window, where scanout matters most, kept losing it. The rect and the
		 * blur above are already treated this way. */
		struct wlr_scene_shadow *shadow = wlr_scene_shadow_from_node(node);

		return shadow->color[3] == 0.0f;
	}

	return false;
}

struct render_list_constructor_data {
	struct wlr_box box;
	struct wl_array *render_list;
	bool calculate_visibility;
	bool highlight_transparent_region;
	bool fractional_scale;
};

static bool scene_buffer_is_black_opaque(struct wlr_scene_buffer *scene_buffer) {
	return scene_buffer->is_single_pixel_buffer &&
		scene_buffer->single_pixel_buffer_color[0] == 0 &&
		scene_buffer->single_pixel_buffer_color[1] == 0 &&
		scene_buffer->single_pixel_buffer_color[2] == 0 &&
		scene_buffer->single_pixel_buffer_color[3] == UINT32_MAX &&
		scene_buffer->opacity == 1.0;
}

static bool construct_render_list_iterator(struct wlr_scene_node *node,
		int lx, int ly, void *_data) {
	struct render_list_constructor_data *data = _data;

	if (scene_node_is_invisible(node)) {
		return false;
	}

	// While rendering, the background should always be black. If we see a
	// black rect, we can ignore rendering everything under the rect, and
	// unless fractional scale is used even the rect itself (to avoid running
	// into issues regarding damage region expansion).
	if (node->type == WLR_SCENE_NODE_RECT && data->calculate_visibility &&
			(!data->fractional_scale || data->render_list->size == 0)) {
		struct wlr_scene_rect *rect = wlr_scene_rect_from_node(node);

		// A vignette draws with a falloff instead of the colour's alpha, so
		// the pixels are not black and the nodes under it are not hidden by
		// it: the optimisation would cull the backdrop and drop the rect
		if (rect_fill_is_black(rect) &&
				fx_corner_radii_is_empty(&rect->corners) &&
				fx_vignette_is_empty(rect->vignette)) {
			return false;
		}
	}

	// Apply the same special-case to black opaque single-pixel buffers
	if (node->type == WLR_SCENE_NODE_BUFFER && data->calculate_visibility &&
			(!data->fractional_scale || data->render_list->size == 0)) {
		struct wlr_scene_buffer *scene_buffer = wlr_scene_buffer_from_node(node);

		if (scene_buffer_is_black_opaque(scene_buffer)) {
			return false;
		}
	}

	pixman_region32_t intersection;
	pixman_region32_init(&intersection);
	pixman_region32_intersect_rect(&intersection, &node->visible,
			data->box.x, data->box.y,
			data->box.width, data->box.height);
	if (pixman_region32_empty(&intersection)) {
		pixman_region32_fini(&intersection);
		return false;
	}

	pixman_region32_fini(&intersection);

	struct render_list_entry *entry = wl_array_add(data->render_list, sizeof(*entry));
	if (!entry) {
		return false;
	}

	*entry = (struct render_list_entry){
		.node = node,
		.x = lx,
		.y = ly,
		.highlight_transparent_region = data->highlight_transparent_region,
	};

	return false;
}

static void scene_buffer_send_dmabuf_feedback(const struct wlr_scene *scene,
		struct wlr_scene_buffer *scene_buffer,
		const struct wlr_linux_dmabuf_feedback_v1_init_options *options) {
	if (!scene->linux_dmabuf_v1) {
		return;
	}

	struct wlr_scene_surface *surface = wlr_scene_surface_try_from_buffer(scene_buffer);
	if (!surface) {
		return;
	}

	// compare to the previous options so that we don't send
	// duplicate feedback events.
	if (memcmp(options, &scene_buffer->prev_feedback_options, sizeof(*options)) == 0) {
		return;
	}

	scene_buffer->prev_feedback_options = *options;

	struct wlr_linux_dmabuf_feedback_v1 feedback = {0};
	if (!wlr_linux_dmabuf_feedback_v1_init_with_options(&feedback, options)) {
		return;
	}

	enum wl_output_transform preferred_buffer_transform = WL_OUTPUT_TRANSFORM_NORMAL;
	if (options->scanout_primary_output != NULL) {
		preferred_buffer_transform = options->scanout_primary_output->transform;
	}

	// TODO: also send wl_surface.preferred_buffer_transform when running with
	// pure software rendering
	wlr_surface_set_preferred_buffer_transform(surface->surface, preferred_buffer_transform);
	wlr_linux_dmabuf_v1_set_surface_feedback(scene->linux_dmabuf_v1,
		surface->surface, &feedback);

	wlr_linux_dmabuf_feedback_v1_finish(&feedback);
}

static bool color_management_is_scanout_allowed(const struct wlr_output_image_description *img_desc,
		const struct wlr_scene_buffer *buffer) {
	// Disallow scanout if the output has colorimetry information but buffer
	// doesn't; allow it only if the output also lacks it.
	if (buffer->transfer_function == 0 && buffer->primaries == 0) {
		return img_desc == NULL;
	}

	// If the output has colorimetry information, the buffer must match it for
	// direct scanout to be allowed.
	if (img_desc != NULL) {
		return img_desc->transfer_function == buffer->transfer_function &&
				img_desc->primaries == buffer->primaries;
	}
	// If the output doesn't have colorimetry image description set, we can only
	// scan out buffers with default colorimetry (gamma2.2 transfer and sRGB
	// primaries) used in wlroots.
	return buffer->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_GAMMA22 &&
			buffer->primaries == WLR_COLOR_NAMED_PRIMARIES_SRGB;
}

enum scene_direct_scanout_result scene_entry_try_direct_scanout(
		struct render_list_entry *entry, struct wlr_output_state *state,
		const struct render_data *data) {
	struct wlr_scene_output *scene_output = data->output;
	struct wlr_scene_node *node = entry->node;

	if (!scene_output->scene->direct_scanout) {
		return SCANOUT_INELIGIBLE;
	}

	if (node->type != WLR_SCENE_NODE_BUFFER) {
		return SCANOUT_INELIGIBLE;
	}

	if (state->committed & (WLR_OUTPUT_STATE_MODE |
			WLR_OUTPUT_STATE_ENABLED |
			WLR_OUTPUT_STATE_RENDER_FORMAT)) {
		// Legacy DRM will explode if we try to modeset with a direct scanout buffer
		return SCANOUT_INELIGIBLE;
	}

	if (!wlr_output_is_direct_scanout_allowed(scene_output->output)) {
		return SCANOUT_INELIGIBLE;
	}

	struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(node);
	if (buffer->buffer == NULL) {
		return SCANOUT_INELIGIBLE;
	}

	// The radii are attributes of the buffer node, not separate nodes, so the
	// single-entry check above does not catch them: scanning the buffer out
	// would put its square corners on screen. Empty radii (radius 0) keep the
	// upstream path untouched.
	if (!fx_corner_radii_is_empty(&buffer->corners)) {
		return SCANOUT_INELIGIBLE;
	}

	// The colour filter and the warp are shaders over the buffer, not
	// properties the plane can take: a scanout would put the buffer on screen
	// untinted and undeformed, and nothing would say the effect was skipped.
	// Empty filters and no warp keep the upstream path untouched.
	if (!fx_color_filter_is_identity(&buffer->color_filter) ||
			buffer->warp != NULL) {
		return SCANOUT_INELIGIBLE;
	}

	// The native size of the buffer after any transform is applied
	int default_width = buffer->buffer->width;
	int default_height = buffer->buffer->height;
	wlr_output_transform_coords(buffer->transform, &default_width, &default_height);
	struct wlr_fbox default_box = {
		.width = default_width,
		.height = default_height,
	};

	if (buffer->transform != data->transform) {
		return SCANOUT_INELIGIBLE;
	}

	const struct wlr_output_image_description *img_desc = output_pending_image_description(scene_output->output, state);
	if (!color_management_is_scanout_allowed(img_desc, buffer)) {
		return SCANOUT_INELIGIBLE;
	}

	// We want to ensure optimal buffer selection, but as direct-scanout can be enabled and disabled
	// on a frame-by-frame basis, we wait for a few frames to send the new format recommendations.
	// Maybe we should only send feedback in this case if tests fail.
	if (scene_output->dmabuf_feedback_debounce >= DMABUF_FEEDBACK_DEBOUNCE_FRAMES
			&& buffer->primary_output == scene_output) {
		struct wlr_linux_dmabuf_feedback_v1_init_options options = {
			.main_renderer = scene_output->output->renderer,
			.scanout_primary_output = scene_output->output,
		};

		scene_buffer_send_dmabuf_feedback(scene_output->scene, buffer, &options);
	}

	struct wlr_output_state pending;
	wlr_output_state_init(&pending);
	if (!wlr_output_state_copy(&pending, state)) {
		return SCANOUT_CANDIDATE;
	}

	if (!wlr_fbox_empty(&buffer->src_box) &&
			!wlr_fbox_equal(&buffer->src_box, &default_box)) {
		pending.buffer_src_box = buffer->src_box;
	}

	// Translate the position from scene coordinates to output coordinates
	pending.buffer_dst_box.x = entry->x - scene_output->x;
	pending.buffer_dst_box.y = entry->y - scene_output->y;

	scene_node_get_size(node, &pending.buffer_dst_box.width, &pending.buffer_dst_box.height);
	transform_output_box(&pending.buffer_dst_box, data);

	struct wlr_buffer *wlr_buffer = buffer->buffer;
	struct wlr_client_buffer *client_buffer = wlr_client_buffer_get(wlr_buffer);
	if (client_buffer != NULL && client_buffer->source != NULL && client_buffer->source->n_locks > 0) {
		wlr_buffer = client_buffer->source;
	}

	wlr_output_state_set_buffer(&pending, wlr_buffer);
	if (buffer->wait_timeline != NULL) {
		wlr_output_state_set_wait_timeline(&pending, buffer->wait_timeline, buffer->wait_point);
	}

		if (scene_output->out_timeline) {
		scene_output->out_point++;
		wlr_output_state_set_signal_timeline(&pending, scene_output->out_timeline, scene_output->out_point);
	}

	if (buffer->color_encoding == WLR_COLOR_ENCODING_IDENTITY &&
			buffer->color_range == WLR_COLOR_RANGE_FULL) {
		// IDENTITY+FULL (used for RGB formats) is equivalent to no color
		// representation being set at all.
		wlr_output_state_set_color_encoding_and_range(&pending,
			WLR_COLOR_ENCODING_NONE, WLR_COLOR_RANGE_NONE);
	} else {
		wlr_output_state_set_color_encoding_and_range(&pending,
			buffer->color_encoding, buffer->color_range);
	}

	if (!wlr_output_test_state(scene_output->output, &pending)) {
		wlr_output_state_finish(&pending);
		return SCANOUT_CANDIDATE;
	}

	if (!wlr_output_state_copy(state, &pending)) {
		wlr_output_state_finish(&pending);
		return SCANOUT_CANDIDATE;
	}
	wlr_output_state_finish(&pending);

	struct wlr_scene_output_sample_event sample_event = {
		.output = scene_output,
		.direct_scanout = true,
		.release_timeline = data->output->out_timeline,
		.release_point = data->output->out_point,
	};
	wl_signal_emit_mutable(&buffer->events.output_sample, &sample_event);
	return SCANOUT_SUCCESS;
}

bool wlr_scene_output_needs_frame(struct wlr_scene_output *scene_output) {
	return scene_output->output->needs_frame ||
		!pixman_region32_empty(&scene_output->pending_commit_damage) ||
		scene_output->gamma_lut_changed;
}

bool wlr_scene_output_commit(struct wlr_scene_output *scene_output,
		const struct wlr_scene_output_state_options *options) {
	if (!wlr_scene_output_needs_frame(scene_output)) {
		return true;
	}

	// The frame as a whole, minus the wait for the vblank: what the profiler
	// needs to price the effects against the rest of a frame. What is inside is
	// `render_pass_submit` (the draws) and the traversal, so the difference is
	// the scene walk itself.
	TRACY_ZONE_BEGIN(commit_ctx, "scene_output_commit");
	TRACY_ZONE_COLOR(commit_ctx, 0x00aaff);

	bool ok = false;
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	if (!wlr_scene_output_build_state(scene_output, &state, options)) {
		goto out;
	}

	ok = wlr_output_commit_state(scene_output->output, &state);
	if (!ok) {
		goto out;
	}

out:
	TRACY_ZONE_END(commit_ctx);
	wlr_output_state_finish(&state);
	return ok;
}

static void scene_output_state_attempt_gamma(struct wlr_scene_output *scene_output,
		struct wlr_output_state *state) {
	if (!scene_output->gamma_lut_changed) {
		return;
	}

	struct wlr_output_state gamma_pending = {0};
	if (!wlr_output_state_copy(&gamma_pending, state)) {
		return;
	}

	wlr_output_state_set_color_transform(&gamma_pending, scene_output->gamma_lut_color_transform);
	scene_output->gamma_lut_changed = false;

	if (!wlr_output_test_state(scene_output->output, &gamma_pending)) {
		wlr_gamma_control_v1_send_failed_and_destroy(scene_output->gamma_lut);

		scene_output->gamma_lut = NULL;
		wlr_color_transform_unref(scene_output->gamma_lut_color_transform);
		scene_output->gamma_lut_color_transform = NULL;
		wlr_output_state_finish(&gamma_pending);
		return;
	}

	if (!wlr_output_state_copy(state, &gamma_pending)) {
		scene_output->gamma_lut_changed = true;
	}
	wlr_output_state_finish(&gamma_pending);
}

static bool scene_output_combine_color_transforms(
		struct wlr_scene_output *scene_output, struct wlr_color_transform *supplied,
		const struct wlr_output_image_description *img_desc, bool render_gamma_lut) {
	bool result = false;
	struct wlr_color_transform *color_matrix = NULL;
	struct wlr_color_transform *inv_eotf = NULL;
	struct wlr_color_transform *user_gamma = NULL;

	if (img_desc != NULL) {
		assert(supplied == NULL);
		struct wlr_color_primaries primaries_srgb;
		wlr_color_primaries_from_named(&primaries_srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
		struct wlr_color_primaries primaries;
		wlr_color_primaries_from_named(&primaries, img_desc->primaries);
		float matrix[9];
		wlr_color_primaries_transform_absolute_colorimetric(&primaries_srgb, &primaries, matrix);

		struct wlr_color_luminances srgb_lum, dst_lum;
		wlr_color_transfer_function_get_default_luminance(
			WLR_COLOR_TRANSFER_FUNCTION_SRGB, &srgb_lum);
		wlr_color_transfer_function_get_default_luminance(img_desc->transfer_function, &dst_lum);
		float luminance_multiplier = get_luminance_multiplier(&srgb_lum, &dst_lum);
		for (int i = 0; i < 9; ++i) {
			matrix[i] *= luminance_multiplier;
		}

		color_matrix = wlr_color_transform_init_matrix(matrix);
		inv_eotf = wlr_color_transform_init_linear_to_inverse_eotf(img_desc->transfer_function);
		if (color_matrix == NULL || inv_eotf == NULL) {
			goto cleanup_transforms;
		}
	} else if (supplied != NULL) {
		inv_eotf = wlr_color_transform_ref(supplied);
	} else {
		inv_eotf = wlr_color_transform_init_linear_to_inverse_eotf(
			WLR_COLOR_TRANSFER_FUNCTION_GAMMA22);
		if (inv_eotf == NULL) {
			goto cleanup_transforms;
		}
	}

	struct wlr_color_transform *gamma_lut = scene_output->gamma_lut_color_transform;
	if (gamma_lut != NULL && render_gamma_lut) {
		user_gamma = wlr_color_transform_ref(gamma_lut);
	}

	struct wlr_color_transform *combined;
	struct wlr_color_transform *transforms[] = {
		color_matrix,
		inv_eotf,
		user_gamma,
	};
	const size_t transforms_len = sizeof(transforms) / sizeof(transforms[0]);
	if (!color_transform_compose(&combined, transforms, transforms_len)) {
		goto cleanup_transforms;
	}

	wlr_color_transform_unref(scene_output->prev_gamma_lut_color_transform);
	scene_output->prev_gamma_lut_color_transform = gamma_lut ? wlr_color_transform_ref(gamma_lut) : NULL;
	wlr_color_transform_unref(scene_output->prev_supplied_color_transform);
	scene_output->prev_supplied_color_transform = supplied ? wlr_color_transform_ref(supplied) : NULL;
	wlr_color_transform_unref(scene_output->combined_color_transform);
	scene_output->combined_color_transform = combined;

	result = true;

cleanup_transforms:
	wlr_color_transform_unref(color_matrix);
	wlr_color_transform_unref(inv_eotf);
	wlr_color_transform_unref(user_gamma);
	return result;
}

// A blur node samples the pixels around the box it draws, so content changing
// anywhere near it changes its output as well - even when the damage does not
// reach the node itself. Expand the damage by the blur sampling size so those
// nodes are re-rendered too, and collect in blur_padding_region the pixels the
// re-rendered blur reads but that did not change themselves: they are copied
// aside before the render and put back after it, so only the damage ends up
// looking different (see wlr_render_pass_save_region()).
// Whether this frame has a visible blur node (or an optimized blur node, which
// refreshes its cache by itself when it is dirty). Rendered blur nodes mean the
// optimized blur cache may have to be refreshed before they sample it, and the
// check has to happen before any node is rendered: the cache sits below them.
static bool scene_output_has_blur(struct wlr_scene_output *scene_output,
		struct render_list_entry *render_list, int list_len) {
	struct blur_data *blur_data = &scene_output->scene->blur_data;
	if (!is_scene_blur_enabled(blur_data)) {
		return false;
	}

	for (int i = 0; i < list_len; i++) {
		struct wlr_scene_node *node = render_list[i].node;
		if (!node->enabled) {
			continue;
		}

		switch (node->type) {
		case WLR_SCENE_NODE_BLUR:;
			struct wlr_scene_blur *scene_blur = wlr_scene_blur_from_node(node);
			struct blur_data data = scene_blur_data_effective(scene_output->scene,
				scene_blur);
			if (is_scene_blur_enabled(&data)) {
				return true;
			}
			break;
		case WLR_SCENE_NODE_OPTIMIZED_BLUR:
			return true;
		default:
			break;
		}
	}

	return false;
}

// The pixels a blur node reads out of the pass' buffer, in buffer coordinates:
// its box expanded by the sampling size, which is what the chain samples.
// A blur reads the content below it, and it does not stop at its own edges: an
// opaque node above the blur (the window's border, say) culls the background
// from exactly the area the blur samples, and the buffer then still holds the
// previous frame's content there. That content depends on where the nodes were
// on earlier frames, so the same state reached along two routes blurred 1 LSB
// apart - sometimes, as the stale pixels only sometimes land under the chain.
static void scene_output_blur_read_region(struct wlr_scene_output *scene_output,
		struct render_list_entry *render_list, int list_len,
		struct render_data *render_data, pixman_region32_t *region) {
	struct blur_data *blur_data = &scene_output->scene->blur_data;

	pixman_region32_clear(region);

	for (int i = 0; i < list_len; i++) {
		struct wlr_scene_node *node = render_list[i].node;
		if (!node->enabled) {
			continue;
		}

		struct blur_data data;
		switch (node->type) {
		case WLR_SCENE_NODE_BLUR:
			data = scene_blur_data_effective(scene_output->scene,
				wlr_scene_blur_from_node(node));
			break;
		case WLR_SCENE_NODE_OPTIMIZED_BLUR:
			data = *blur_data;
			break;
		default:
			continue;
		}
		if (!is_scene_blur_enabled(&data)) {
			continue;
		}
		int sample_size = blur_data_calc_size(&data);

		pixman_region32_t read;
		pixman_region32_init(&read);
		pixman_region32_copy(&read, &node->visible);
		pixman_region32_translate(&read, -render_data->logical.x,
			-render_data->logical.y);
		logical_to_buffer_coords(&read, render_data, false);
		wlr_region_expand(&read, &read, sample_size);
		pixman_region32_union(region, region, &read);
		pixman_region32_fini(&read);
	}
}

static bool scene_output_extend_blur_damage(struct wlr_scene_output *scene_output,
		struct render_list_entry *render_list, int list_len,
		struct render_data *render_data, struct wlr_output_state *state,
		int width, int height, pixman_region32_t *blur_padding_region) {
	bool extended = false;

	// The frame damage in its initial state: node expansions from
	// previous iterations must not trigger the following nodes as well
	pixman_region32_t original_damage;
	pixman_region32_init(&original_damage);
	pixman_region32_copy(&original_damage, &render_data->damage);

	for (int i = 0; i < list_len; i++) {
		struct wlr_scene_node *node = render_list[i].node;

		if (node->type == WLR_SCENE_NODE_BLUR) {
			struct wlr_scene_blur *scene_blur = wlr_scene_blur_from_node(node);
			struct blur_data blur_data = scene_blur_data_effective(
				scene_output->scene, scene_blur);
			if (!is_scene_blur_enabled(&blur_data)) {
				continue;
			}
			int sample_size = blur_data_calc_size(&blur_data);

			pixman_region32_t node_region;
			pixman_region32_init(&node_region);
			pixman_region32_copy(&node_region, &node->visible);
			pixman_region32_translate(&node_region, -render_data->logical.x,
				-render_data->logical.y);
			logical_to_buffer_coords(&node_region, render_data, false);

			// The damage that reaches this node, grown by what the blur reads
			// around it. Damage in the INTERIOR of the node is included: the blur
			// runs the chain over the node's whole box, and the source it reads
			// there is the pass' buffer, where the content drawn over the node
			// (the window's own pixels, a plate, a bar) is already composited from
			// a frame before the blur node is drawn again. Saving the padding and
			// re-drawing it is what keeps that out of the backdrop. The condition
			// used to be the sampling ring alone, on the grounds that interior
			// damage comes from content drawn over the node and changes nothing
			// the blur reads; a translucent plate over a blurred bar says
			// otherwise, and the cost of the correction is the price of the
			// backdrop being right (umbriel settles it the same way).
			pixman_region32_t region;
			pixman_region32_init(&region);
			wlr_region_expand(&region, &original_damage, sample_size);
			pixman_region32_intersect(&region, &region, &node_region);
			pixman_region32_intersect_rect(&region, &region, 0, 0, width, height);

			if (pixman_region32_empty(&region)) {
				pixman_region32_fini(&region);
				pixman_region32_fini(&node_region);
				continue;
			}

			// Re-render where the blur output changed...
			pixman_region32_union(&render_data->damage, &render_data->damage, &region);
			// ...the backend has to know about it too...
			state->committed |= WLR_OUTPUT_STATE_DAMAGE;
			pixman_region32_union(&state->damage, &state->damage, &region);

			// ...and the pixels sampled around it are held aside
			wlr_region_expand(&region, &region, sample_size);
			pixman_region32_subtract(&region, &region, blur_padding_region);
			pixman_region32_union(blur_padding_region, blur_padding_region, &region);
			extended = true;

			pixman_region32_fini(&region);
			pixman_region32_fini(&node_region);
		} else if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
			struct wlr_scene_optimized_blur *scene_blur =
				wlr_scene_optimized_blur_from_node(node);
			struct blur_data blur_data = scene_output->scene->blur_data;
			if (!is_scene_blur_enabled(&blur_data)) {
				continue;
			}
			int sample_size = blur_data_calc_size(&blur_data);

			// The cache is not refreshed while the node is disabled (see
			// wlr_scene_optimized_blur_mark_dirty()), so it is stale
			if (scene_blur->dirty && !node->enabled) {
				continue;
			}

			// The area the cache covers, in buffer coordinates. It is the node's
			// own box and not its visible region: the holes of the visible
			// region are the opaque nodes above the cache, and what they draw
			// cannot change what the cache samples. Taking the ring around the
			// visible region made every damage that touched a window border look
			// like a change just outside the cache and re-drew the whole output.
			struct render_list_entry *entry = &render_list[i];
			pixman_region32_t cache_region;
			pixman_region32_init_rect(&cache_region,
				entry->x - render_data->logical.x,
				entry->y - render_data->logical.y,
				scene_blur->width, scene_blur->height);
			logical_to_buffer_coords(&cache_region, render_data, false);

			// Same as a blur node: only damage that changes what the cache
			// samples (the content around the blurred area) forces a refresh. A
			// damage that falls entirely inside the cached area comes from
			// content drawn over it, and the blur nodes that sample the cache do
			// not re-blur for it.
			pixman_region32_t ring;
			pixman_region32_init(&ring);
			wlr_region_expand(&ring, &cache_region, sample_size);
			pixman_region32_subtract(&ring, &ring, &cache_region);

			pixman_region32_t ring_hit;
			pixman_region32_init(&ring_hit);
			pixman_region32_intersect(&ring_hit, &original_damage, &ring);
			if (pixman_region32_empty(&ring_hit)) {
				pixman_region32_fini(&ring_hit);
				pixman_region32_fini(&ring);
				pixman_region32_fini(&cache_region);
				continue;
			}
			pixman_region32_fini(&ring_hit);
			pixman_region32_fini(&ring);

			// Re-render where the cached backdrop changed. The area drawn is the
			// cache's own, not the visible region: wlr_scene_optimized_blur_mark_dirty()
			// expands the damage to the whole cache precisely so the neighbours of
			// the changed content are blurred from fresh pixels
			pixman_region32_t region;
			pixman_region32_init(&region);
			pixman_region32_copy(&region, &cache_region);
			pixman_region32_intersect_rect(&region, &region, 0, 0, width, height);

			if (pixman_region32_not_empty(&region)) {
				pixman_region32_union(&render_data->damage, &render_data->damage, &region);
				state->committed |= WLR_OUTPUT_STATE_DAMAGE;
				pixman_region32_union(&state->damage, &state->damage, &region);
				extended = true;
			}

			pixman_region32_fini(&region);
		}
	}

	pixman_region32_fini(&original_damage);
	return extended;
}

/* Whether the entry is a buffer that covers the whole output opaquely: nothing
 * below it can show through, so the rest of the render list is hidden by it. */
static bool scene_entry_covers_output_opaque(struct render_list_entry *entry,
		const struct render_data *data) {
	if (entry->node->type != WLR_SCENE_NODE_BUFFER) {
		return false;
	}

	pixman_region32_t opaque;
	pixman_region32_init(&opaque);
	scene_node_opaque_region(entry->node, entry->x, entry->y, &opaque);

	const pixman_box32_t output_box = {
		.x1 = data->logical.x,
		.y1 = data->logical.y,
		.x2 = data->logical.x + data->logical.width,
		.y2 = data->logical.y + data->logical.height,
	};
	bool covers = pixman_region32_contains_rectangle(&opaque, &output_box) ==
		PIXMAN_REGION_IN;
	pixman_region32_fini(&opaque);
	return covers;
}

bool wlr_scene_output_build_state(struct wlr_scene_output *scene_output,
		struct wlr_output_state *state, const struct wlr_scene_output_state_options *options) {
	if (render_log_frames > 0) {
		render_log_frames -= 1;
		if (render_log_frames == 0) {
			render_log = false;
		}
	}

	struct wlr_scene_output_state_options default_options = {0};
	if (!options) {
		options = &default_options;
	}
	struct wlr_scene_timer *timer = options->timer;
	struct timespec start_time;
	if (timer) {
		clock_gettime(CLOCK_MONOTONIC, &start_time);
		wlr_scene_timer_finish(timer);
		*timer = (struct wlr_scene_timer){0};
	}

	if ((state->committed & WLR_OUTPUT_STATE_ENABLED) && !state->enabled) {
		// if the state is being disabled, do nothing.
		return true;
	}

	struct wlr_output *output = scene_output->output;
	enum wlr_scene_debug_damage_option debug_damage =
		scene_output->scene->debug_damage_option;

	bool render_gamma_lut = false;
	if (wlr_output_get_gamma_size(output) == 0 && output->renderer->features.output_color_transform) {
		if (scene_output->gamma_lut_color_transform != scene_output->prev_gamma_lut_color_transform) {
			scene_output_damage_whole(scene_output);
		}
		if (scene_output->gamma_lut_color_transform != NULL) {
			render_gamma_lut = true;
		}
	}

	struct render_data render_data = {
		.transform = output->transform,
		.scale = output->scale,
		.logical = { .x = scene_output->x, .y = scene_output->y },
		.output = scene_output,
	};

	int resolution_width, resolution_height;
	output_pending_resolution(output, state,
		&resolution_width, &resolution_height);

	if (state->committed & WLR_OUTPUT_STATE_TRANSFORM) {
		if (render_data.transform != state->transform) {
			scene_output_damage_whole(scene_output);
		}

		render_data.transform = state->transform;
	}

	if (state->committed & WLR_OUTPUT_STATE_SCALE) {
		if (render_data.scale != state->scale) {
			scene_output_damage_whole(scene_output);
		}

		render_data.scale = state->scale;
	}

	render_data.trans_width = resolution_width;
	render_data.trans_height = resolution_height;
	wlr_output_transform_coords(render_data.transform,
		&render_data.trans_width, &render_data.trans_height);

	render_data.logical.width = render_data.trans_width / render_data.scale;
	render_data.logical.height = render_data.trans_height / render_data.scale;

	struct render_list_constructor_data list_con = {
		.box = render_data.logical,
		.render_list = &scene_output->render_list,
		.calculate_visibility = scene_output->scene->calculate_visibility,
		.highlight_transparent_region = scene_output->scene->highlight_transparent_region,
		.fractional_scale = floor(render_data.scale) != render_data.scale,
	};

	list_con.render_list->size = 0;
	scene_nodes_in_box(&scene_output->scene->tree.node, &list_con.box,
		construct_render_list_iterator, &list_con);
	array_realloc(list_con.render_list, list_con.render_list->size);

	struct render_list_entry *list_data = list_con.render_list->data;
	int list_len = list_con.render_list->size / sizeof(*list_data);

	if (debug_damage == WLR_SCENE_DEBUG_DAMAGE_RERENDER) {
		scene_output_damage_whole(scene_output);
	}

	struct timespec now;
	if (debug_damage == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT) {
		struct wl_list *regions = &scene_output->damage_highlight_regions;
		clock_gettime(CLOCK_MONOTONIC, &now);

		// add the current frame's damage if there is damage
		if (!pixman_region32_empty(&scene_output->damage_ring.current)) {
			struct highlight_region *current_damage = calloc(1, sizeof(*current_damage));
			if (current_damage) {
				pixman_region32_init(&current_damage->region);
				pixman_region32_copy(&current_damage->region,
					&scene_output->damage_ring.current);
				current_damage->when = now;
				wl_list_insert(regions, &current_damage->link);
			}
		}

		pixman_region32_t acc_damage;
		pixman_region32_init(&acc_damage);
		struct highlight_region *damage, *tmp_damage;
		wl_list_for_each_safe(damage, tmp_damage, regions, link) {
			// remove overlapping damage regions
			pixman_region32_subtract(&damage->region, &damage->region, &acc_damage);
			pixman_region32_union(&acc_damage, &acc_damage, &damage->region);

			// if this damage is too old or has nothing in it, get rid of it
			struct timespec time_diff;
			timespec_sub(&time_diff, &now, &damage->when);
			if (timespec_to_msec(&time_diff) >= HIGHLIGHT_DAMAGE_FADEOUT_TIME ||
					pixman_region32_empty(&damage->region)) {
				highlight_region_destroy(damage);
			}
		}

		scene_output_damage(scene_output, &acc_damage);
		pixman_region32_fini(&acc_damage);
	}

	wlr_output_state_set_damage(state, &scene_output->pending_commit_damage);

	// We only want to try direct scanout if:
	// - The top entry is an opaque buffer that covers the whole output, so
	//   nothing below it can show. Usually that means the render list holds
	//   just it, but a dirty optimized-blur cache (or a blur below it) keeps
	//   itself and its backdrop in the list to be composed, even when the
	//   opaque buffer hides all of it; the frame is still a single buffer on
	//   screen.
	// - There are no color transforms that need to be applied
	// - Damage highlight debugging is not enabled
	bool single_or_hidden = list_len == 1 || (list_len > 1 &&
		scene_entry_covers_output_opaque(&list_data[0], &render_data));
	enum scene_direct_scanout_result scanout_result = SCANOUT_INELIGIBLE;
	if (options->color_transform == NULL && !render_gamma_lut && single_or_hidden
			&& debug_damage != WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT) {
		scanout_result = scene_entry_try_direct_scanout(&list_data[0], state, &render_data);
	}

	if (scanout_result == SCANOUT_INELIGIBLE) {
		if (scene_output->dmabuf_feedback_debounce > 0) {
			// We cannot scan out, so count down towards sending composition dmabuf feedback
			scene_output->dmabuf_feedback_debounce--;
		}
	} else if (scene_output->dmabuf_feedback_debounce < DMABUF_FEEDBACK_DEBOUNCE_FRAMES) {
		// We either want to scan out or successfully scanned out, so count up towards sending
		// scanout dmabuf feedback
		scene_output->dmabuf_feedback_debounce++;
	}

	bool scanout = scanout_result == SCANOUT_SUCCESS;
	if (scene_output->prev_scanout != scanout) {
		scene_output->prev_scanout = scanout;
		wlr_log(WLR_DEBUG, "Direct scan-out %s",
			scanout ? "enabled" : "disabled");
	}

	if (scanout) {
		scene_output_state_attempt_gamma(scene_output, state);

		if (timer) {
			struct timespec end_time, duration;
			clock_gettime(CLOCK_MONOTONIC, &end_time);
			timespec_sub(&duration, &end_time, &start_time);
			timer->pre_render_duration = timespec_to_nsec(&duration);
		}
		return true;
	}

	struct wlr_swapchain *swapchain = options->swapchain;
	if (!swapchain) {
		if (!wlr_output_configure_primary_swapchain(output, state, &output->swapchain)) {
			return false;
		}

		swapchain = output->swapchain;
	}

	struct wlr_buffer *buffer = wlr_swapchain_acquire(swapchain);
	if (buffer == NULL) {
		return false;
	}

	assert(buffer->width == resolution_width && buffer->height == resolution_height);

	if (timer) {
		timer->render_timer = wlr_render_timer_create(output->renderer);

		struct timespec end_time, duration;
		clock_gettime(CLOCK_MONOTONIC, &end_time);
		timespec_sub(&duration, &end_time, &start_time);
		timer->pre_render_duration = timespec_to_nsec(&duration);
	}

	if ((render_gamma_lut
			&& scene_output->gamma_lut_color_transform != scene_output->prev_gamma_lut_color_transform)
			|| scene_output->prev_supplied_color_transform != options->color_transform
			|| (state->committed & WLR_OUTPUT_STATE_IMAGE_DESCRIPTION)) {
		const struct wlr_output_image_description *output_description =
			output_pending_image_description(output, state);
		if (!scene_output_combine_color_transforms(scene_output, options->color_transform,
				output_description, render_gamma_lut)) {
			wlr_buffer_unlock(buffer);
			return false;
		}
	}

	scene_output->in_point++;
	struct wlr_render_pass *render_pass = wlr_renderer_begin_buffer_pass(output->renderer, buffer,
			&(struct wlr_buffer_pass_options){
		.timer = timer ? timer->render_timer : NULL,
		.color_transform = scene_output->combined_color_transform,
		.signal_timeline = scene_output->in_timeline,
		.signal_point = scene_output->in_point,
	});
	if (render_pass == NULL) {
		wlr_buffer_unlock(buffer);
		return false;
	}

	render_data.render_pass = render_pass;

	pixman_region32_init(&render_data.damage);
	wlr_damage_ring_rotate_buffer(&scene_output->damage_ring, buffer,
		&render_data.damage);

	// What the frame is allowed to touch: a window that is in the tree and not
	// in the damage is a window that stays as the last frame left it
	if (render_log_frames > 0) {
		pixman_box32_t *box = pixman_region32_extents(&render_data.damage);
		int boxes = pixman_region32_n_rects(&render_data.damage);
		fprintf(stderr, "render frame %s damage %dx%d+%d+%d in %d rects\n",
			output->name, box->x2 - box->x1, box->y2 - box->y1,
			box->x1, box->y1, boxes);
	}

	// The blur is a feature of the render pass: the renderers that can read
	// their own composition back implement its hooks (GLES2 and Vulkan do,
	// pixman does not)
	bool renderer_has_blur = render_pass->impl->add_blur != NULL &&
		render_pass->impl->save_region != NULL;

	// Decided from the render list before anything is rendered: the optimized
	// blur cache is drawn below the nodes that sample it
	render_data.has_blur = renderer_has_blur &&
		scene_output_has_blur(scene_output, list_data, list_len);

	// A blur node re-reads the pixels it already drew around it, so damage next
	// to (or behind) it has to re-render those pixels as well. The pixels that
	// are read but did not change are saved here and put back after the render,
	// which keeps the extra re-rendering invisible. Skipped when the damage
	// covers the whole buffer: everything is re-rendered anyway.
	pixman_region32_t blur_padding_region;
	pixman_region32_init(&blur_padding_region);
	bool compensate_blur = false;
	if (renderer_has_blur) {
		const pixman_box32_t buffer_box = {
			.x1 = 0, .y1 = 0, .x2 = buffer->width, .y2 = buffer->height,
		};
		if (pixman_region32_contains_rectangle(&render_data.damage, &buffer_box) !=
				PIXMAN_REGION_IN) {
			compensate_blur = scene_output_extend_blur_damage(scene_output, list_data,
				list_len, &render_data, state, buffer->width, buffer->height,
				&blur_padding_region);
		}
	}

	if (compensate_blur) {
		// The padding is what the blur reads around the damage: re-render it
		// too, but only after saving it
		pixman_region32_subtract(&blur_padding_region, &blur_padding_region,
			&render_data.damage);
		pixman_region32_intersect_rect(&blur_padding_region, &blur_padding_region,
			0, 0, buffer->width, buffer->height);
		pixman_region32_union(&render_data.damage, &render_data.damage,
			&blur_padding_region);
		pixman_region32_intersect_rect(&render_data.damage, &render_data.damage,
			0, 0, buffer->width, buffer->height);

		wlr_render_pass_save_region(render_pass, &blur_padding_region, output);
	}

	pixman_region32_t background;
	pixman_region32_init(&background);
	pixman_region32_copy(&background, &render_data.damage);

	// Cull areas of the background that are occluded by opaque regions of
	// scene nodes above. Those scene nodes will just render atop having us
	// never see the background.
	if (scene_output->scene->calculate_visibility) {
		for (int i = list_len - 1; i >= 0; i--) {
			struct render_list_entry *entry = &list_data[i];

			// We must only cull opaque regions that are visible by the node.
			// The node's visibility will have the knowledge of a black rect
			// that may have been omitted from the render list via the black
			// rect optimization. In order to ensure we don't cull background
			// rendering in that black rect region, consider the node's visibility.
			pixman_region32_t opaque;
			pixman_region32_init(&opaque);
			scene_node_opaque_region(entry->node, entry->x, entry->y, &opaque);
			pixman_region32_intersect(&opaque, &opaque, &entry->node->visible);

			pixman_region32_translate(&opaque, -scene_output->x, -scene_output->y);
			logical_to_buffer_coords(&opaque, &render_data, false);
			pixman_region32_subtract(&background, &background, &opaque);
			pixman_region32_fini(&opaque);
		}

		if (floor(render_data.scale) != render_data.scale) {
			wlr_region_expand(&background, &background, 1);

			// reintersect with the damage because we never want to render
			// outside of the damage region
			pixman_region32_intersect(&background, &background, &render_data.damage);
		}

		// A blur node samples the buffer, so the pixels it reads are visible
		// in the result even when an opaque node covers them: the culled ones
		// have to be composed again, or the blur reads what the buffer held
		// before.
		if (render_data.has_blur) {
			pixman_region32_t read;
			pixman_region32_init(&read);
			scene_output_blur_read_region(scene_output, list_data, list_len,
				&render_data, &read);
			pixman_region32_intersect(&read, &read, &render_data.damage);
			pixman_region32_union(&background, &background, &read);
			pixman_region32_fini(&read);
		}
	}

	wlr_render_pass_add_rect(render_pass, &(struct wlr_render_rect_options){
		.box = { .width = buffer->width, .height = buffer->height },
		.color = { .r = 0, .g = 0, .b = 0, .a = 1 },
		.clip = &background,
	});
	pixman_region32_fini(&background);

	for (int i = list_len - 1; i >= 0; i--) {
		struct render_list_entry *entry = &list_data[i];
		scene_entry_render(entry, &render_data);

		if (entry->node->type == WLR_SCENE_NODE_BUFFER) {
			struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(entry->node);

			// Direct scanout counts up to DMABUF_FEEDBACK_DEBOUNCE_FRAMES before sending new dmabuf
			// feedback, and on composition we wait until it hits zero again. If we knew that an
			// entry could never be a scanout candidate, we could send feedback to it
			// unconditionally without debounce, but for now it is all or nothing
			if (scene_output->dmabuf_feedback_debounce == 0 && buffer->primary_output == scene_output) {
				struct wlr_linux_dmabuf_feedback_v1_init_options options = {
					.main_renderer = output->renderer,
					.scanout_primary_output = NULL,
				};

				scene_buffer_send_dmabuf_feedback(scene_output->scene, buffer, &options);
			}
		}
	}

	if (debug_damage == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT) {
		struct highlight_region *damage;
		wl_list_for_each(damage, &scene_output->damage_highlight_regions, link) {
			struct timespec time_diff;
			timespec_sub(&time_diff, &now, &damage->when);
			int64_t time_diff_ms = timespec_to_msec(&time_diff);
			float alpha = 1.0 - (double)time_diff_ms / HIGHLIGHT_DAMAGE_FADEOUT_TIME;

			wlr_render_pass_add_rect(render_pass, &(struct wlr_render_rect_options){
				.box = { .width = buffer->width, .height = buffer->height },
				.color = { .r = alpha * 0.5, .g = 0, .b = 0, .a = alpha * 0.5 },
				.clip = &damage->region,
			});
		}
	}

	if (compensate_blur) {
		// Put the untouched pixels back over the blurred padding
		wlr_render_pass_restore_region(render_pass, &blur_padding_region, output);
	}
	pixman_region32_fini(&blur_padding_region);

	// Animation slots wrap the composition they are attached to, so they are
	// drawn once the frame is complete. It has to happen here: the pass belongs
	// to the scene, and the compositor has no way to reach it between the last
	// node and the submit. The software cursor goes on top afterwards, so a
	// fading window does not fade the pointer. With no slots anywhere nothing is
	// drawn and the walk only visits the tree.
	wlr_fx_render_pass_end_animation(render_pass, scene_output);

	wlr_output_add_software_cursors_to_render_pass(output, render_pass, &render_data.damage);
	pixman_region32_fini(&render_data.damage);

	if (!wlr_render_pass_submit(render_pass)) {
		wlr_buffer_unlock(buffer);

		// if we failed to render the buffer, it will have undefined contents
		// Trash the damage ring
		wlr_damage_ring_add_whole(&scene_output->damage_ring);
		return false;
	}

	wlr_output_state_set_buffer(state, buffer);
	wlr_buffer_unlock(buffer);

	if (scene_output->in_timeline != NULL) {
		wlr_output_state_set_wait_timeline(state, scene_output->in_timeline,
			scene_output->in_point);
		scene_output->out_point++;
		wlr_output_state_set_signal_timeline(state, scene_output->out_timeline,
			scene_output->out_point);
	}

	if (!render_gamma_lut) {
		scene_output_state_attempt_gamma(scene_output, state);
	}

	return true;
}

int64_t wlr_scene_timer_get_duration_ns(struct wlr_scene_timer *timer) {
	int64_t pre_render = timer->pre_render_duration;
	if (!timer->render_timer) {
		return pre_render;
	}
	int64_t render = wlr_render_timer_get_duration_ns(timer->render_timer);
	return render != -1 ? pre_render + render : -1;
}

bool wlr_scene_timer_wait(struct wlr_scene_timer *timer, int64_t timeout_ns) {
	if (timer->render_timer == NULL) {
		// Nothing was rendered for this frame (it was scanned out, or the pass
		// never started): the duration is whatever was measured while building
		// the state, and it is there already
		return true;
	}
	return wlr_render_timer_wait(timer->render_timer, timeout_ns);
}

void wlr_scene_timer_finish(struct wlr_scene_timer *timer) {
	if (timer->render_timer) {
		wlr_render_timer_destroy(timer->render_timer);
	}
}

static void scene_node_send_frame_done(struct wlr_scene_node *node,
		struct wlr_scene_output *scene_output, struct timespec *now) {
	if (!node->enabled) {
		return;
	}

	if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_buffer *scene_buffer =
			wlr_scene_buffer_from_node(node);
		struct wlr_scene_frame_done_event event = {
			.output = scene_output,
			.when = *now,
		};
		wlr_scene_buffer_send_frame_done(scene_buffer, &event);
	} else if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *scene_tree = wlr_scene_tree_from_node(node);
		struct wlr_scene_node *child;
		wl_list_for_each(child, &scene_tree->children, link) {
			scene_node_send_frame_done(child, scene_output, now);
		}
	}
}

void wlr_scene_output_send_frame_done(struct wlr_scene_output *scene_output,
		struct timespec *now) {
	scene_node_send_frame_done(&scene_output->scene->tree.node,
		scene_output, now);
}

static void scene_output_for_each_scene_buffer(const struct wlr_box *output_box,
		struct wlr_scene_node *node, int lx, int ly,
		wlr_scene_buffer_iterator_func_t user_iterator, void *user_data) {
	if (!node->enabled) {
		return;
	}

	lx += node->x;
	ly += node->y;

	if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_box node_box = { .x = lx, .y = ly };
		scene_node_get_size(node, &node_box.width, &node_box.height);

		if (wlr_box_intersects(output_box, &node_box)) {
			struct wlr_scene_buffer *scene_buffer =
				wlr_scene_buffer_from_node(node);
			user_iterator(scene_buffer, lx, ly, user_data);
		}
	} else if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *scene_tree = wlr_scene_tree_from_node(node);
		struct wlr_scene_node *child;
		wl_list_for_each(child, &scene_tree->children, link) {
			scene_output_for_each_scene_buffer(output_box, child, lx, ly,
				user_iterator, user_data);
		}
	}
}

void wlr_scene_output_for_each_buffer(struct wlr_scene_output *scene_output,
		wlr_scene_buffer_iterator_func_t iterator, void *user_data) {
	struct wlr_box box = { .x = scene_output->x, .y = scene_output->y };
	wlr_output_effective_resolution(scene_output->output,
		&box.width, &box.height);
	scene_output_for_each_scene_buffer(&box, &scene_output->scene->tree.node, 0, 0,
		iterator, user_data);
}
