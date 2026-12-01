#include <stdlib.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_xdg_shell.h>
#include "types/wlr_scene.h"

struct wlr_scene_xdg_surface {
	struct wlr_scene_tree *tree;
	struct wlr_xdg_surface *xdg_surface;
	struct wlr_scene_tree *surface_tree;

	// A popup is in its scene's list, so that a new set of radii reaches the
	// menus already on screen; a toplevel is not (see
	// wlr_scene_set_popup_corner_radii())
	bool is_popup;
	struct wl_list popup_link; // wlr_scene.popup_xdg_surfaces

	struct wl_listener tree_destroy;
	struct wl_listener xdg_surface_destroy;
	struct wl_listener xdg_surface_commit;
};

static void scene_xdg_surface_handle_tree_destroy(struct wl_listener *listener,
		void *data) {
	struct wlr_scene_xdg_surface *scene_xdg_surface =
		wl_container_of(listener, scene_xdg_surface, tree_destroy);
	// tree and surface_node will be cleaned up by scene_node_finish
	wl_list_remove(&scene_xdg_surface->tree_destroy.link);
	wl_list_remove(&scene_xdg_surface->xdg_surface_destroy.link);
	wl_list_remove(&scene_xdg_surface->xdg_surface_commit.link);
	if (scene_xdg_surface->is_popup) {
		wl_list_remove(&scene_xdg_surface->popup_link);
	}
	free(scene_xdg_surface);
}

static void scene_xdg_surface_handle_xdg_surface_destroy(struct wl_listener *listener,
		void *data) {
	struct wlr_scene_xdg_surface *scene_xdg_surface =
		wl_container_of(listener, scene_xdg_surface, xdg_surface_destroy);
	wlr_scene_node_destroy(&scene_xdg_surface->tree->node);
}

/* The radii a popup's content is drawn with, and the box they belong to: the
 * popup's own box, in the coordinates of the tree the scene made for it. */
struct popup_corners {
	struct fx_corner_radii radii;
	struct wlr_box box;
};

/* One buffer of a popup: the radii go to the corners of the box that the buffer
 * reaches, so a menu drawn in a subsurface that fills the popup is rounded like
 * a menu drawn in the popup's own surface. A buffer that ends inside the box gets
 * nothing — a radius there is a notch the client did not ask for. */
static void set_popup_buffer_corners(struct wlr_scene_buffer *buffer, int sx,
		int sy, void *data) {
	const struct popup_corners *source = data;
	int width = buffer->dst_width > 0 ? buffer->dst_width
		: buffer->buffer != NULL ? buffer->buffer->width : 0;
	int height = buffer->dst_height > 0 ? buffer->dst_height
		: buffer->buffer != NULL ? buffer->buffer->height : 0;
	if (width <= 0 || height <= 0) {
		// Nothing to place: the radii are the popup's own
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

/* The corners of a popup's content, as the scene's setting asks for them. The
 * box is the popup's geometry, which the positioner (and the compositor's
 * unconstrain) decided, and not the popup's buffer: Firefox draws the whole menu
 * in a subsurface and leaves the popup's own surface with a placeholder. It
 * begins at the tree's origin because the surface tree is placed at
 * (-geometry.x, -geometry.y) inside it (scene_xdg_surface_update_position()). */
static void scene_xdg_surface_update_corner_radii(
		struct wlr_scene_xdg_surface *scene_xdg_surface) {
	struct wlr_xdg_surface *xdg_surface = scene_xdg_surface->xdg_surface;
	struct wlr_scene *scene =
		scene_node_get_root(&scene_xdg_surface->tree->node);

	struct wlr_box box = {0};
	if (xdg_surface->popup != NULL) {
		box.width = xdg_surface->popup->current.geometry.width;
		box.height = xdg_surface->popup->current.geometry.height;
	}
	if (box.width <= 0 || box.height <= 0) {
		// Before the first configure there is no box, and after it a client may
		// draw nothing: then the surface that did commit is what there is
		box.width = xdg_surface->surface->current.width;
		box.height = xdg_surface->surface->current.height;
	}
	if (box.width <= 0 || box.height <= 0) {
		return;
	}
	struct popup_corners corners = {
		.radii = scene->popup_corners,
		.box = box,
	};
	wlr_scene_node_for_each_buffer(&scene_xdg_surface->tree->node,
		set_popup_buffer_corners, &corners);
}

static void scene_xdg_surface_update_position(
		struct wlr_scene_xdg_surface *scene_xdg_surface) {
	struct wlr_xdg_surface *xdg_surface = scene_xdg_surface->xdg_surface;

	wlr_scene_node_set_position(&scene_xdg_surface->surface_tree->node,
		-xdg_surface->geometry.x, -xdg_surface->geometry.y);

	if (xdg_surface->role == WLR_XDG_SURFACE_ROLE_POPUP) {
		struct wlr_xdg_popup *popup = xdg_surface->popup;
		if (popup != NULL) {
			wlr_scene_node_set_position(&scene_xdg_surface->tree->node,
				popup->current.geometry.x, popup->current.geometry.y);
		}
	}
}

static void scene_xdg_surface_handle_xdg_surface_commit(struct wl_listener *listener,
		void *data) {
	struct wlr_scene_xdg_surface *scene_xdg_surface =
		wl_container_of(listener, scene_xdg_surface, xdg_surface_commit);
	scene_xdg_surface_update_position(scene_xdg_surface);
	// A commit can bring the buffer that reaches the popup's edges — a menu's
	// content is committed after the popup's own empty one — and a subsurface
	// can move the content's edge, so the corners follow every commit
	if (scene_xdg_surface->is_popup) {
		scene_xdg_surface_update_corner_radii(scene_xdg_surface);
	}
}

struct wlr_scene_tree *wlr_scene_xdg_surface_create(
		struct wlr_scene_tree *parent, struct wlr_xdg_surface *xdg_surface) {
	struct wlr_scene_xdg_surface *scene_xdg_surface =
		calloc(1, sizeof(*scene_xdg_surface));
	if (scene_xdg_surface == NULL) {
		return NULL;
	}

	scene_xdg_surface->xdg_surface = xdg_surface;

	scene_xdg_surface->tree = wlr_scene_tree_create(parent);
	if (scene_xdg_surface->tree == NULL) {
		free(scene_xdg_surface);
		return NULL;
	}

	scene_xdg_surface->surface_tree = wlr_scene_subsurface_tree_create(
		scene_xdg_surface->tree, xdg_surface->surface);
	if (scene_xdg_surface->surface_tree == NULL) {
		wlr_scene_node_destroy(&scene_xdg_surface->tree->node);
		free(scene_xdg_surface);
		return NULL;
	}

	scene_xdg_surface->tree_destroy.notify =
		scene_xdg_surface_handle_tree_destroy;
	wl_signal_add(&scene_xdg_surface->tree->node.events.destroy,
		&scene_xdg_surface->tree_destroy);

	scene_xdg_surface->xdg_surface_destroy.notify =
		scene_xdg_surface_handle_xdg_surface_destroy;
	wl_signal_add(&xdg_surface->events.destroy, &scene_xdg_surface->xdg_surface_destroy);

	scene_xdg_surface->xdg_surface_commit.notify =
		scene_xdg_surface_handle_xdg_surface_commit;
	wl_signal_add(&xdg_surface->surface->events.commit,
		&scene_xdg_surface->xdg_surface_commit);

	scene_xdg_surface_update_position(scene_xdg_surface);

	// A toplevel is the compositor's to decorate; a popup is the scene's, here
	if (xdg_surface->role == WLR_XDG_SURFACE_ROLE_POPUP) {
		struct wlr_scene *scene = scene_node_get_root(&parent->node);
		scene_xdg_surface->is_popup = true;
		wl_list_insert(&scene->popup_xdg_surfaces,
			&scene_xdg_surface->popup_link);
		scene_xdg_surface_update_corner_radii(scene_xdg_surface);
	}

	return scene_xdg_surface->tree;
}

void wlr_scene_set_popup_corner_radii(struct wlr_scene *scene,
		struct fx_corner_radii radii) {
	scene->popup_corners = radii;
	struct wlr_scene_xdg_surface *scene_xdg_surface;
	wl_list_for_each(scene_xdg_surface, &scene->popup_xdg_surfaces,
			popup_link) {
		scene_xdg_surface_update_corner_radii(scene_xdg_surface);
	}
}
