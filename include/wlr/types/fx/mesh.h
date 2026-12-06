/*
 * A mesh: the triangles a texture is drawn with, instead of one quad.
 *
 * The plain texture draw is a rectangle mapped onto a rectangle. A warp is not:
 * the sixteen points of its model describe a curved patch, and the way to draw
 * that with a GPU is a grid of triangles whose corners are where the patch
 * says. This is the small type that carries such a grid to the renderers — the
 * scene builds one from `wlr_fx_warp_evaluate()`, and the pass draws it.
 *
 * Coordinates are the ones the quad draw already uses: each corner is a
 * position in 0..1 of the destination box (where the projection the pass sets
 * up puts the box's corners at 0,0 and 1,1) and a texture coordinate in 0..1 of
 * the source rect. The vertices are a triangle list: three corners per triangle,
 * in order.
 */

#ifndef WLR_TYPES_FX_MESH_H
#define WLR_TYPES_FX_MESH_H

#include <stdbool.h>
#include <stddef.h>

struct wlr_fx_mesh_vertex {
	float x, y;
	float u, v;
};

struct wlr_fx_mesh {
	const struct wlr_fx_mesh_vertex *vertices;
	/* How many vertices, not triangles: it is a triangle list, so this is
	 * three times the triangle count */
	size_t len;
};

static inline bool wlr_fx_mesh_is_empty(const struct wlr_fx_mesh *mesh) {
	return mesh == NULL || mesh->vertices == NULL || mesh->len < 3;
}

#endif
