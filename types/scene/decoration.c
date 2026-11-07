/*
 * A window's decoration as one scene object: border, drop shadow and blur,
 * ordered and sized together.
 *
 * The shapes here are the ones dwl draws around a window (see its
 * update_client_decorations()), moved out of the compositor so that a WM only
 * describes the window. Nothing in this file is conditional on the effects being
 * built in: the nodes exist either way and a renderer without the effect hooks
 * draws nothing for them, exactly as for a shadow or a blur created by hand.
 *
 * Two rules from the project, both about what "off" means:
 *
 * - a shadow or blur that is off is a *disabled node*, not a transparent one: an
 *   enabled node is an entry in the render list, and direct scanout needs a frame
 *   with a single one (docs/design-decisions/scanout-guarantee.md);
 * - a border that is off paints nothing: the rounded rect goes fully transparent
 *   and the plain strips collapse to zero size, so a window with no border is a
 *   window with no border, not a ring of zeros.
 */

#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/edges.h>

struct wlr_scene_decoration {
	struct wlr_scene_tree *tree;
	// Blur, shadow and the rounded border: below the window's content
	struct wlr_scene_tree *under;
	struct wlr_scene_tree *content;
	// The four strips of a square border: above it
	struct wlr_scene_tree *over;

	struct wlr_scene_blur *blur;
	struct wlr_scene_shadow *shadow;
	struct wlr_scene_rect *border;
	struct wlr_scene_rect *border_edge[4];
	enum wlr_edges edge[4];
};

/* The border as a rounded ring: the rect is the whole window, the ring is what
 * the clipped region leaves of it */
static void update_rounded_border(struct wlr_scene_decoration *decoration,
		const struct wlr_scene_decoration_state *state, bool decorated) {
	struct wlr_scene_rect *border = decoration->border;
	if (border == NULL) {
		return;
	}

	/* The ring is one border width thick all the way round, corners included,
	 * so the hole is concentric with the outer arc: its radius is the outer one
	 * minus the border width, which is the content's radius. With the outer
	 * radius the hole sat one pixel off and the ring vanished in the corners. */
	int bw = state->border_width;
	struct fx_corner_radii outer = {
		.top_left = state->corners.top_left + bw,
		.top_right = state->corners.top_right + bw,
		.bottom_right = state->corners.bottom_right + bw,
		.bottom_left = state->corners.bottom_left + bw,
	};

	wlr_scene_rect_set_size(border, state->box.width, state->box.height);
	wlr_scene_rect_set_corner_radii(border, outer);
	wlr_scene_rect_set_clipped_region(border, (struct clipped_region) {
		.area = {
			.x = bw, .y = bw,
			.width = state->box.width - bw * 2,
			.height = state->box.height - bw * 2,
		},
		.corners = state->corners,
	});
	if (decorated) {
		wlr_scene_rect_set_color(border, state->border_color);
	} else {
		static const float transparent[4] = {0};
		wlr_scene_rect_set_color(border, transparent);
	}
	wlr_scene_node_set_enabled(&border->node, decorated);
}

/* The four strips of a square border, which are also what the rounded one
 * replaces when a radius is set: at radius 0 the hole of the rounded rect is not
 * a valid region for the renderer, so the strips are the border then */
static void update_plain_borders(struct wlr_scene_decoration *decoration,
		const struct wlr_scene_decoration_state *state, bool decorated) {
	int bw = state->border_width;
	int w = state->box.width, h = state->box.height;
	static const float transparent[4] = {0};

	// top, bottom, left, right: a zero border width collapses all four
	struct {
		enum wlr_edges edge;
		int width, height, x, y;
	} strips[] = {
		{WLR_EDGE_TOP, w, bw, 0, 0},
		{WLR_EDGE_BOTTOM, w, bw, 0, h - bw},
		{WLR_EDGE_LEFT, bw, h - bw * 2, 0, bw},
		{WLR_EDGE_RIGHT, bw, h - bw * 2, w - bw, bw},
	};

	for (size_t i = 0; i < sizeof(strips) / sizeof(strips[0]); i++) {
		struct wlr_scene_rect *rect = decoration->border_edge[i];
		if (rect == NULL) {
			continue;
		}

		wlr_scene_node_set_position(&rect->node, strips[i].x, strips[i].y);
		wlr_scene_rect_set_size(rect, strips[i].width, strips[i].height);
		wlr_scene_rect_set_color(rect,
			decorated ? state->border_color : transparent);
	}
}

static void update_shadow(struct wlr_scene_decoration *decoration,
		const struct wlr_scene_decoration_state *state, bool enabled) {
	struct wlr_scene_shadow *shadow = decoration->shadow;
	if (shadow == NULL) {
		return;
	}

	if (!enabled) {
		wlr_scene_node_set_enabled(&shadow->node, false);
		return;
	}

	int sigma = (int)state->shadow_sigma;

	/* The scene is one coordinate space shared by every output, and each one
	 * draws the part of the node that falls in its rectangle: the ring is not
	 * clipped to anything, because half of a shadow that crosses a seam is the
	 * other output's to draw. */
	int bom = state->border_width;
	struct fx_corner_radii outer = {
		.top_left = state->corners.top_left + bom,
		.top_right = state->corners.top_right + bom,
		.bottom_right = state->corners.bottom_right + bom,
		.bottom_left = state->corners.bottom_left + bom,
	};

	wlr_scene_node_set_position(&shadow->node, -sigma, -sigma);
	wlr_scene_shadow_set_size(shadow, state->box.width + sigma * 2,
		state->box.height + sigma * 2);
	wlr_scene_shadow_set_blur_sigma(shadow, (float)sigma);
	wlr_scene_shadow_set_corner_radii(shadow, outer);
	// The area is node-relative, and the node just moved
	wlr_scene_shadow_set_clipped_region(shadow, (struct clipped_region) {
		.area = { sigma, sigma, state->box.width, state->box.height },
		.corners = outer,
	});
	wlr_scene_shadow_set_color(shadow, state->shadow_color);
	wlr_scene_node_set_enabled(&shadow->node, true);
}

static void update_blur(struct wlr_scene_decoration *decoration,
		const struct wlr_scene_decoration_state *state) {
	struct wlr_scene_blur *blur = decoration->blur;
	if (blur == NULL) {
		return;
	}

	if (!state->blur_enabled) {
		wlr_scene_node_set_enabled(&blur->node, false);
		return;
	}

	int bw = state->border_width;
	wlr_scene_node_set_position(&blur->node, bw, bw);
	wlr_scene_blur_set_size(blur, state->box.width - bw * 2,
		state->box.height - bw * 2);
	wlr_scene_blur_set_corner_radii(blur, state->corners);
	wlr_scene_blur_set_should_only_blur_bottom_layer(blur,
		state->blur_bottom_layer_only);
	wlr_scene_node_set_enabled(&blur->node, true);
}

struct wlr_scene_decoration *wlr_scene_decoration_create(
		struct wlr_scene_tree *parent) {
	struct wlr_scene_decoration *decoration = calloc(1, sizeof(*decoration));
	if (decoration == NULL) {
		return NULL;
	}

	static const float transparent[4] = {0};

	/* Three trees, so that the window's content can be added to the middle one
	 * and still be above the shadow and below the plain borders */
	decoration->tree = wlr_scene_tree_create(parent);
	if (decoration->tree == NULL) {
		goto error;
	}
	decoration->under = wlr_scene_tree_create(decoration->tree);
	decoration->content = wlr_scene_tree_create(decoration->tree);
	decoration->over = wlr_scene_tree_create(decoration->tree);
	if (decoration->under == NULL || decoration->content == NULL
			|| decoration->over == NULL) {
		goto error;
	}

	// Bottom to top
	decoration->blur = wlr_scene_blur_create(decoration->under, 0, 0);
	decoration->shadow = wlr_scene_shadow_create(decoration->under, 0, 0,
		0, 0, transparent);
	decoration->border = wlr_scene_rect_create(decoration->under, 0, 0,
		transparent);
	if (decoration->blur == NULL || decoration->shadow == NULL
			|| decoration->border == NULL) {
		goto error;
	}

	static const enum wlr_edges edges[] = {
		WLR_EDGE_TOP, WLR_EDGE_BOTTOM, WLR_EDGE_LEFT, WLR_EDGE_RIGHT,
	};
	for (size_t i = 0; i < sizeof(edges) / sizeof(edges[0]); i++) {
		decoration->edge[i] = edges[i];
		decoration->border_edge[i] = wlr_scene_rect_create(decoration->over,
			0, 0, transparent);
		if (decoration->border_edge[i] == NULL) {
			goto error;
		}
	}

	// Nothing draws before the first apply(): the window has no state yet
	wlr_scene_node_set_enabled(&decoration->blur->node, false);
	wlr_scene_node_set_enabled(&decoration->shadow->node, false);
	wlr_scene_node_set_enabled(&decoration->border->node, false);

	return decoration;

error:
	wlr_scene_node_destroy(&decoration->tree->node);
	free(decoration);
	return NULL;
}

struct wlr_scene_tree *wlr_scene_decoration_tree(
		struct wlr_scene_decoration *decoration) {
	return decoration->tree;
}

struct wlr_scene_tree *wlr_scene_decoration_content(
		struct wlr_scene_decoration *decoration) {
	return decoration->content;
}

struct wlr_scene_rect *wlr_scene_decoration_border(
		struct wlr_scene_decoration *decoration) {
	return decoration->border;
}

struct wlr_scene_rect *wlr_scene_decoration_border_edge(
		struct wlr_scene_decoration *decoration, enum wlr_edges edge) {
	for (size_t i = 0; i < sizeof(decoration->border_edge)
			/ sizeof(decoration->border_edge[0]); i++) {
		if (decoration->edge[i] == edge) {
			return decoration->border_edge[i];
		}
	}
	return NULL;
}

struct wlr_scene_blur *wlr_scene_decoration_blur(
		struct wlr_scene_decoration *decoration) {
	return decoration->blur;
}

struct wlr_scene_shadow *wlr_scene_decoration_shadow(
		struct wlr_scene_decoration *decoration) {
	return decoration->shadow;
}

void wlr_scene_decoration_apply(struct wlr_scene_decoration *decoration,
		const struct wlr_scene_decoration_state *state) {
	// The tree is where the window is; everything inside is box-relative
	wlr_scene_node_set_position(&decoration->tree->node,
		state->box.x, state->box.y);

	// A radius of 0 needs the strips: a hole with square corners is not a
	// valid region for the renderer
	bool rounded = state->corners.top_left > 0 || state->corners.top_right > 0
		|| state->corners.bottom_right > 0 || state->corners.bottom_left > 0;
	/* A border width of 0 is no border, whatever colour came with it: the whole
	 * window would otherwise be filled with that colour, which is exactly the
	 * plate a compositor's rounded border has to be told not to paint */
	bool decorated = state->border_color != NULL && state->border_width > 0;

	update_rounded_border(decoration, state, decorated && rounded);
	update_plain_borders(decoration, state, decorated && !rounded);
	update_shadow(decoration, state, state->shadow_enabled);
	update_blur(decoration, state);
}
