/*
 * A window's decoration as one object: is it drawn around the window it was
 * given, and does it follow the window when the window moves?
 *
 * No renderer, no output: every assertion reads the scene nodes the decoration
 * built. That is enough to pin the parts a capture cannot separate from each
 * other — the ring is one border width inside the box, the shadow is the box
 * grown by its sigma, the blur sits inside the border — and it is the only way
 * to say what "off" is: a disabled node, not a transparent one.
 *
 * The two states that would look identical in a capture and are not:
 *
 * - a border width of 0 has to draw *no* border. The rounded rect covers the
 *   whole window, so a colour on it fills the window with an opaque plate; dwl
 *   used to pass a transparent colour for exactly this case;
 * - a window without a shadow has a disabled shadow node. A transparent shadow
 *   is still an entry in the render list, and direct scanout (the case a
 *   fullscreen window exists for) needs a frame with a single one.
 */
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wlr/types/wlr_scene.h>

static const float BORDER_COLOR[4] = {0.2f, 0.4f, 0.6f, 1.0f};
static const float SHADOW_COLOR[4] = {0.1f, 0.1f, 0.1f, 0.5f};

#define BORDER_WIDTH 1
#define SIGMA 8.0f

static struct fx_corner_radii radii_all(int r) {
	return (struct fx_corner_radii) {
		.top_left = r, .top_right = r, .bottom_right = r, .bottom_left = r,
	};
}

/* A decoration in a scene, with the state a scenario starts from */
struct fixture {
	struct wlr_scene *scene;
	struct wlr_scene_decoration *decoration;
	struct wlr_scene_decoration_state state;
};

static void fixture_init(struct fixture *fx, struct fx_corner_radii corners) {
	fx->scene = wlr_scene_create();
	assert(fx->scene != NULL);

	fx->decoration = wlr_scene_decoration_create(&fx->scene->tree);
	assert(fx->decoration != NULL);

	fx->state = (struct wlr_scene_decoration_state) {
		.box = { .x = 100, .y = 50, .width = 400, .height = 300 },
		.border_width = BORDER_WIDTH,
		.corners = corners,
		.border_color = BORDER_COLOR,
		.shadow_sigma = SIGMA,
		.shadow_enabled = true,
		.blur_enabled = true,
		.blur_bottom_layer_only = true,
	};
	memcpy(fx->state.shadow_color, SHADOW_COLOR,
		sizeof(fx->state.shadow_color));
}

static void fixture_fini(struct fixture *fx) {
	wlr_scene_node_destroy(&fx->scene->tree.node);
}

/* The window moved: everything the decoration draws is at the new place, and
 * nothing of it is left at the old one. The node positions are relative to the
 * decoration's tree, so the tree is what carries the move. */
static bool test_box_follows(void) {
	struct fixture fx;
	fixture_init(&fx, radii_all(12));

	struct wlr_scene_rect *border = wlr_scene_decoration_border(fx.decoration);
	struct wlr_scene_shadow *shadow =
		wlr_scene_decoration_shadow(fx.decoration);
	struct wlr_scene_blur *blur = wlr_scene_decoration_blur(fx.decoration);

	struct wlr_box moved = { .x = 640, .y = 20, .width = 200, .height = 120 };
	fx.state.box = moved;
	wlr_scene_decoration_apply(fx.decoration, &fx.state);

	// Read back what the scene would draw with
	int tree_x, tree_y;
	wlr_scene_node_coords(&border->node, &tree_x, &tree_y);
	bool ok = true;
	if (tree_x != moved.x || tree_y != moved.y) {
		fprintf(stderr, "border: at (%d, %d), expected (%d, %d)\n",
			tree_x, tree_y, moved.x, moved.y);
		ok = false;
	}
	if (border->width != moved.width || border->height != moved.height) {
		fprintf(stderr, "border: %dx%d, expected %dx%d\n",
			border->width, border->height, moved.width, moved.height);
		ok = false;
	}

	// The shadow is the box grown by sigma, positioned so that its own
	// centre stays on the box
	wlr_scene_node_coords(&shadow->node, &tree_x, &tree_y);
	int sigma = (int)SIGMA;
	if (tree_x != moved.x - sigma || tree_y != moved.y - sigma) {
		fprintf(stderr, "shadow: at (%d, %d), expected (%d, %d)\n",
			tree_x, tree_y, moved.x - sigma, moved.y - sigma);
		ok = false;
	}
	if (shadow->width != moved.width + sigma * 2 ||
			shadow->height != moved.height + sigma * 2) {
		fprintf(stderr, "shadow: %dx%d, expected %dx%d\n",
			shadow->width, shadow->height,
			moved.width + sigma * 2, moved.height + sigma * 2);
		ok = false;
	}
	// The clipped area is the window, node-relative: the part the window
	// covers gets no shadow
	if (shadow->clipped_region.area.x != sigma ||
			shadow->clipped_region.area.y != sigma ||
			shadow->clipped_region.area.width != moved.width ||
			shadow->clipped_region.area.height != moved.height) {
		fprintf(stderr, "shadow: clip (%d, %d, %d, %d), expected "
			"(%d, %d, %d, %d)\n",
			shadow->clipped_region.area.x, shadow->clipped_region.area.y,
			shadow->clipped_region.area.width,
			shadow->clipped_region.area.height,
			sigma, sigma, moved.width, moved.height);
		ok = false;
	}

	// The blur is the content: the box inside the border
	wlr_scene_node_coords(&blur->node, &tree_x, &tree_y);
	if (tree_x != moved.x + BORDER_WIDTH || tree_y != moved.y + BORDER_WIDTH) {
		fprintf(stderr, "blur: at (%d, %d), expected (%d, %d)\n",
			tree_x, tree_y, moved.x + BORDER_WIDTH, moved.y + BORDER_WIDTH);
		ok = false;
	}
	if (blur->width != moved.width - BORDER_WIDTH * 2 ||
			blur->height != moved.height - BORDER_WIDTH * 2) {
		fprintf(stderr, "blur: %dx%d, expected %dx%d\n",
			blur->width, blur->height,
			moved.width - BORDER_WIDTH * 2,
			moved.height - BORDER_WIDTH * 2);
		ok = false;
	}

	fixture_fini(&fx);
	return ok;
}

/* The ring is one border width thick all the way round: the outer radius is the
 * content's plus the border, the hole is the content's own radius, and the hole
 * starts one border width in. Per corner, so a window rounded on one corner gets
 * a ring rounded on that corner only. */
static bool test_ring_geometry(void) {
	struct fx_corner_radii corners = {
		.top_left = 0, .top_right = 12, .bottom_right = 4, .bottom_left = 0,
	};
	struct fixture fx;
	fixture_init(&fx, corners);
	wlr_scene_decoration_apply(fx.decoration, &fx.state);

	struct wlr_scene_rect *border = wlr_scene_decoration_border(fx.decoration);
	struct fx_corner_radii outer = {
		.top_left = corners.top_left + BORDER_WIDTH,
		.top_right = corners.top_right + BORDER_WIDTH,
		.bottom_right = corners.bottom_right + BORDER_WIDTH,
		.bottom_left = corners.bottom_left + BORDER_WIDTH,
	};

	bool ok = true;
	if (memcmp(&border->corners, &outer, sizeof(outer)) != 0) {
		fprintf(stderr, "ring: outer radii are not the content's plus the "
			"border\n");
		ok = false;
	}
	if (memcmp(&border->clipped_region.corners, &corners,
			sizeof(corners)) != 0) {
		fprintf(stderr, "ring: the hole is not the content's radii\n");
		ok = false;
	}
	if (border->clipped_region.area.x != BORDER_WIDTH ||
			border->clipped_region.area.y != BORDER_WIDTH ||
			border->clipped_region.area.width
				!= fx.state.box.width - BORDER_WIDTH * 2 ||
			border->clipped_region.area.height
				!= fx.state.box.height - BORDER_WIDTH * 2) {
		fprintf(stderr, "ring: the hole is not one border width in\n");
		ok = false;
	}
	// The shadow rounds the same corners as the window
	struct wlr_scene_shadow *shadow =
		wlr_scene_decoration_shadow(fx.decoration);
	if (memcmp(&shadow->corners, &outer, sizeof(outer)) != 0) {
		fprintf(stderr, "shadow: the radii are not the window's\n");
		ok = false;
	}
	if (memcmp(&wlr_scene_decoration_blur(fx.decoration)->corners, &corners,
			sizeof(corners)) != 0) {
		fprintf(stderr, "blur: the radii are not the content's\n");
		ok = false;
	}

	fixture_fini(&fx);
	return ok;
}

/* Radius 0: the rounded rect is not a valid region with a square hole, so it is
 * disabled and the four strips are the border */
static bool test_square_border(void) {
	struct fixture fx;
	fixture_init(&fx, radii_all(0));
	wlr_scene_decoration_apply(fx.decoration, &fx.state);

	struct wlr_scene_rect *border = wlr_scene_decoration_border(fx.decoration);
	bool ok = true;
	if (border->node.enabled) {
		fprintf(stderr, "square: the rounded border is still enabled\n");
		ok = false;
	}

	struct wlr_scene_rect *top =
		wlr_scene_decoration_border_edge(fx.decoration, WLR_EDGE_TOP);
	struct wlr_scene_rect *bottom =
		wlr_scene_decoration_border_edge(fx.decoration, WLR_EDGE_BOTTOM);
	struct wlr_scene_rect *left =
		wlr_scene_decoration_border_edge(fx.decoration, WLR_EDGE_LEFT);
	struct wlr_scene_rect *right =
		wlr_scene_decoration_border_edge(fx.decoration, WLR_EDGE_RIGHT);
	if (!top || !bottom || !left || !right) {
		fprintf(stderr, "square: an edge is missing\n");
		fixture_fini(&fx);
		return false;
	}
	if (!top->node.enabled || !bottom->node.enabled || !left->node.enabled
			|| !right->node.enabled) {
		fprintf(stderr, "square: an edge is disabled\n");
		ok = false;
	}

	int w = fx.state.box.width, h = fx.state.box.height, bw = BORDER_WIDTH;
	if (top->width != w || top->height != bw || bottom->width != w
			|| bottom->height != bw || left->width != bw
			|| left->height != h - bw * 2 || right->width != bw
			|| right->height != h - bw * 2) {
		fprintf(stderr, "square: the strips are not the frame\n");
		ok = false;
	}
	if (top->has_gradient ||
			memcmp(top->color, BORDER_COLOR, sizeof(top->color)) != 0) {
		fprintf(stderr, "square: the strip is not the border colour\n");
		ok = false;
	}
	// And they sit on the frame, not inside the window
	if (bottom->node.y != h - bw || left->node.x != 0
			|| left->node.y != bw || right->node.x != w - bw) {
		fprintf(stderr, "square: a strip is in the wrong place\n");
		ok = false;
	}

	fixture_fini(&fx);
	return ok;
}

/* A border width of 0 draws no border at all: not a plate of border colour over
 * the whole window */
static bool test_no_border(void) {
	struct fixture fx;
	fixture_init(&fx, radii_all(12));
	fx.state.border_width = 0;
	wlr_scene_decoration_apply(fx.decoration, &fx.state);

	struct wlr_scene_rect *border = wlr_scene_decoration_border(fx.decoration);
	bool ok = true;
	if (border->node.enabled) {
		fprintf(stderr, "no_border: the rounded border is enabled\n");
		ok = false;
	}
	if (border->color[3] != 0.0f) {
		fprintf(stderr, "no_border: alpha %.2f, expected 0\n", border->color[3]);
		ok = false;
	}
	for (int i = 0; i < 4; i++) {
		enum wlr_edges edges[] = {WLR_EDGE_TOP, WLR_EDGE_BOTTOM,
			WLR_EDGE_LEFT, WLR_EDGE_RIGHT};
		struct wlr_scene_rect *rect =
			wlr_scene_decoration_border_edge(fx.decoration, edges[i]);
		// Zero area is what "no border" is for the strips: one dimension is
		// the border width, the other is the window's
		if (rect->node.enabled && (rect->width != 0 && rect->height != 0)) {
			fprintf(stderr, "no_border: strip %d draws %dx%d\n", i,
				rect->width, rect->height);
			ok = false;
		}
	}
	// The shadow is the window's, not the border's: it stays
	if (!wlr_scene_decoration_shadow(fx.decoration)->node.enabled) {
		fprintf(stderr, "no_border: the shadow went away too\n");
		ok = false;
	}

	fixture_fini(&fx);
	return ok;
}

/* Off is a disabled node. The difference from a transparent one is invisible in
 * a capture and decides whether the frame can be scanned out directly. */
static bool test_off_is_disabled(void) {
	struct fixture fx;
	fixture_init(&fx, radii_all(12));
	fx.state.shadow_enabled = false;
	fx.state.blur_enabled = false;
	wlr_scene_decoration_apply(fx.decoration, &fx.state);

	bool ok = true;
	struct wlr_scene_shadow *shadow =
		wlr_scene_decoration_shadow(fx.decoration);
	struct wlr_scene_blur *blur = wlr_scene_decoration_blur(fx.decoration);
	if (shadow->node.enabled) {
		fprintf(stderr, "off: the shadow node is enabled\n");
		ok = false;
	}
	if (blur->node.enabled) {
		fprintf(stderr, "off: the blur node is enabled\n");
		ok = false;
	}

	// And on again, with the right shape
	fx.state.shadow_enabled = true;
	fx.state.blur_enabled = true;
	wlr_scene_decoration_apply(fx.decoration, &fx.state);
	if (!shadow->node.enabled || !blur->node.enabled) {
		fprintf(stderr, "off: a node did not come back\n");
		ok = false;
	}

	// Turning the effect off globally (a 0 sigma, the same as set_effects 0)
	// is the shadow's own business, but a 0 sigma shadow is a plain rounded
	// rect in the renderer: the state decides, not the radius
	fixture_fini(&fx);
	return ok;
}

/* The window's content goes between the shadow and the plain borders */
static bool test_order(void) {
	struct fixture fx;
	fixture_init(&fx, radii_all(12));

	struct wlr_scene_tree *content =
		wlr_scene_decoration_content(fx.decoration);
	struct wlr_scene_rect *marker =
		wlr_scene_rect_create(content, 10, 10, BORDER_COLOR);
	assert(marker != NULL);

	/* Walk the scene from the root and record in which order the decoration's
	 * nodes are reached: that is the drawing order. */
	enum { MAX_NODES = 32 };
	struct wlr_scene_node *seen[MAX_NODES];
	int count = 0;
	struct wlr_scene_node *stack[MAX_NODES];
	int depth = 0;
	stack[depth++] = &fx.scene->tree.node;
	while (depth > 0 && count < MAX_NODES) {
		struct wlr_scene_node *node = stack[--depth];
		seen[count++] = node;
		if (node->type != WLR_SCENE_NODE_TREE) {
			continue;
		}
		struct wlr_scene_tree *tree = wlr_scene_tree_from_node(node);
		// Children are linked front to back, i.e. last drawn first
		struct wlr_scene_node *child;
		wl_list_for_each_reverse(child, &tree->children, link) {
			stack[depth++] = child;
		}
	}

	int blur_at = -1, shadow_at = -1, border_at = -1, content_at = -1;
	int strip_at = -1;
	for (int i = 0; i < count; i++) {
		if (seen[i] == &wlr_scene_decoration_blur(fx.decoration)->node) {
			blur_at = i;
		} else if (seen[i] == &wlr_scene_decoration_shadow(
				fx.decoration)->node) {
			shadow_at = i;
		} else if (seen[i] == &wlr_scene_decoration_border(
				fx.decoration)->node) {
			border_at = i;
		} else if (seen[i] == &marker->node) {
			content_at = i;
		} else if (seen[i] == &wlr_scene_decoration_border_edge(
				fx.decoration, WLR_EDGE_TOP)->node) {
			strip_at = i;
		}
	}

	bool ok = true;
	if (blur_at < 0 || shadow_at < 0 || border_at < 0 || content_at < 0
			|| strip_at < 0) {
		fprintf(stderr, "order: a node is not in the scene\n");
		fixture_fini(&fx);
		return false;
	}
	if (!(blur_at < shadow_at && shadow_at < border_at
			&& border_at < content_at && content_at < strip_at)) {
		fprintf(stderr, "order: blur %d, shadow %d, border %d, content %d, "
			"strip %d\n", blur_at, shadow_at, border_at, content_at,
			strip_at);
		ok = false;
	}

	fixture_fini(&fx);
	return ok;
}

struct check {
	const char *name;
	bool (*run)(void);
};

int main(void) {
	const struct check checks[] = {
		{"box_follows", test_box_follows},
		{"ring_geometry", test_ring_geometry},
		{"square_border", test_square_border},
		{"no_border", test_no_border},
		{"off_is_disabled", test_off_is_disabled},
		{"order", test_order},
	};

	bool ok = true;
	for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); i++) {
		bool pass = checks[i].run();
		fprintf(stderr, "scene_decoration: %s: %s\n", checks[i].name,
			pass ? "ok" : "FAILED");
		ok = pass && ok;
	}

	if (!ok) {
		fprintf(stderr, "scene_decoration: FAILED\n");
		return 1;
	}
	fprintf(stderr, "scene_decoration: the decoration follows the window\n");
	return 0;
}
