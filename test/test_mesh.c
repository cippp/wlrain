/*
 * A texture drawn as a triangle list: the mesh a warp's patch is.
 *
 * The plain texture draw is one quad over the destination box. A mesh replaces
 * the box's four corners with the caller's triangles, in the same 0..1 of the
 * box the quad's corners use, and takes the texture coordinates from the mesh
 * instead of mapping the source rect onto the quad.
 *
 * The case draws a white 8x8 texture over a dark blue backdrop three ways:
 *
 *   - with no mesh, it is the quad, byte for byte;
 *   - with a mesh that covers the left half, the right half is the backdrop;
 *   - with a mesh whose top-left corner is pulled in, the notch shows the
 *     backdrop and the rest is still white.
 *
 * The draw goes straight into a pass, not through the scene: this is the
 * renderer's half. The Vulkan entry skips itself (77) until that renderer draws
 * meshes as well.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drm_fourcc.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/pass.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/util/box.h>

#include "render_fixture.h"

#define SIZE 64
#define PATCH 8

// The backdrop, an opaque dark blue, and the patch drawn over it: white
#define BASE_R 51
#define BASE_G 102
#define BASE_B 204

static bool checks_ok = true;

static struct wlr_texture *make_patch(struct render_fixture *fx) {
	size_t stride = PATCH * 4;
	uint8_t *data = malloc(stride * PATCH);
	assert(data != NULL);
	for (size_t i = 0; i < stride * PATCH; i += 4) {
		data[i + 0] = 0xFF;
		data[i + 1] = 0xFF;
		data[i + 2] = 0xFF;
		data[i + 3] = 0xFF;
	}
	struct wlr_texture *texture = wlr_texture_from_pixels(fx->renderer,
		DRM_FORMAT_ARGB8888, stride, PATCH, PATCH, data);
	free(data);
	assert(texture != NULL);
	return texture;
}

/* One pass over the backdrop: the patch, with `mesh` or as a plain quad, and
 * with or without the rounded corners an effect on a window brings. */
static uint32_t *render(struct render_fixture *fx, struct wlr_texture *texture,
		const struct wlr_fx_mesh *mesh, int radius) {
	const struct wlr_drm_format_set *formats = wlr_renderer_get_texture_formats(
		fx->renderer, fx->renderer->render_buffer_caps);
	const struct wlr_drm_format *format =
		wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
	assert(format != NULL);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(fx->allocator,
		SIZE, SIZE, format);
	assert(buffer != NULL);

	struct wlr_render_pass *pass =
		wlr_renderer_begin_buffer_pass(fx->renderer, buffer, NULL);
	assert(pass != NULL);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, SIZE, SIZE},
		.color = {BASE_R / 255.0f, BASE_G / 255.0f, BASE_B / 255.0f, 1.0f},
	});
	wlr_render_pass_add_texture(pass, &(struct wlr_render_texture_options){
		.texture = texture,
		.dst_box = {0, 0, SIZE, SIZE},
		.mesh = mesh,
		.corners = { .top_left = radius, .top_right = radius,
			.bottom_right = radius, .bottom_left = radius },
	});
	assert(wlr_render_pass_submit(pass));

	uint32_t *frame = render_fixture_read_buffer(fx, buffer, SIZE, SIZE);
	assert(frame != NULL);
	wlr_buffer_drop(buffer);
	return frame;
}

static bool is_backdrop(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_red(px) == BASE_R && render_frame_green(px) == BASE_G &&
		render_frame_blue(px) == BASE_B;
}

static bool is_white(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_red(px) > 250 && render_frame_green(px) > 250 &&
		render_frame_blue(px) > 250;
}

// A corner big enough to be seen at the patch's scale, and small enough to
// leave the middle of the box alone
enum { CORNER = SIZE / 8 };

static void expect(const char *what, bool ok) {
	if (!ok) {
		fprintf(stderr, "mesh: %s\n", what);
		checks_ok = false;
	}
}

int main(int argc, char **argv) {
	(void) argc;
	(void) argv;

	struct render_fixture fixture;
	if (!render_fixture_init(&fixture, SIZE, SIZE)) {
		return 77;
	}
	struct wlr_texture *texture = make_patch(&fixture);

	// The quad, for the "no mesh is the quad" check
	uint32_t *quad = render(&fixture, texture, NULL, 0);
	expect("the quad did not draw the patch",
		is_white(quad, SIZE / 4, SIZE / 4) && is_white(quad, SIZE / 2, SIZE / 2));

	// A quad from the left edge to the middle, u, v the patch's own
	struct wlr_fx_mesh_vertex left_half[] = {
		{0.0f, 0.0f, 0.0f, 0.0f}, {0.5f, 0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f},
		{0.5f, 0.0f, 1.0f, 0.0f}, {0.5f, 1.0f, 1.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 1.0f},
	};
	struct wlr_fx_mesh mesh = {left_half, 6};
	uint32_t *half = render(&fixture, texture, &mesh, 0);
	expect("the mesh's left half is not the patch",
		is_white(half, SIZE / 4, SIZE / 2));
	expect("the patch drew past the mesh's right edge",
		is_backdrop(half, SIZE * 3 / 4, SIZE / 2));

	// The same quad with its top-left corner pulled a quarter of the way in:
	// the notch is outside the triangles, so the backdrop shows through
	struct wlr_fx_mesh_vertex notched[] = {
		{0.25f, 0.25f, 0.0f, 0.0f}, {1.0f, 0.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f},
		{0.25f, 0.25f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 1.0f},
	};
	struct wlr_fx_mesh notch_mesh = {notched, 6};
	uint32_t *notch = render(&fixture, texture, &notch_mesh, 0);
	expect("the notch is not the backdrop",
		is_backdrop(notch, 2, 2) && !is_white(notch, 2, 2));
	expect("the deformed triangle stopped covering the patch",
		is_white(notch, SIZE * 3 / 4, SIZE / 2) &&
		is_white(notch, SIZE / 2, SIZE - 4));

	// A grid as fine as a warp's on a big window: 24x24 cells are 3456 vertices,
	// more than one draw's array. It maps the box onto itself, so the patch is
	// the whole quad — and it used to be no quad at all, because a mesh past the
	// array was dropped whole rather than drawn in pieces
	#define GRID 24
	enum { GRID_VERTICES = GRID * GRID * 6 };
	struct wlr_fx_mesh_vertex *grid = malloc(sizeof(*grid) * GRID_VERTICES);
	assert(grid != NULL);
	size_t n = 0;
	for (int j = 0; j < GRID; j++) {
		for (int i = 0; i < GRID; i++) {
			float u0 = (float)i / GRID, u1 = (float)(i + 1) / GRID;
			float v0 = (float)j / GRID, v1 = (float)(j + 1) / GRID;
			struct wlr_fx_mesh_vertex cell[6] = {
				{u0, v0, u0, v0}, {u1, v0, u1, v0}, {u0, v1, u0, v1},
				{u1, v0, u1, v0}, {u1, v1, u1, v1}, {u0, v1, u0, v1},
			};
			memcpy(&grid[n], cell, sizeof(cell));
			n += 6;
		}
	}
	struct wlr_fx_mesh grid_mesh = {grid, n};
	uint32_t *gridded = render(&fixture, texture, &grid_mesh, 0);
	expect("a mesh bigger than one draw's vertices is not drawn",
		is_white(gridded, SIZE / 2, SIZE / 2) &&
		is_white(gridded, 3, 3) && is_white(gridded, SIZE - 4, SIZE - 4));

	// A window with rounded corners drawn through a mesh (a drag) and then as
	// the quad it is at rest: the corners are read on gl_FragCoord again. The
	// mesh leaves the program saying its shapes come from a texture coordinate,
	// a uniform outlives the draw, and a quad has none — its every fragment
	// measured a corner outside the box, so the quad drew nothing at all
	uint32_t *rounded_mesh = render(&fixture, texture, &grid_mesh, CORNER);
	expect("the rounded mesh did not draw the patch",
		is_white(rounded_mesh, SIZE / 2, SIZE / 2));
	uint32_t *rounded_quad = render(&fixture, texture, NULL, CORNER);
	expect("the quad after a mesh did not draw the patch",
		is_white(rounded_quad, SIZE / 2, SIZE / 2) &&
		is_white(rounded_quad, SIZE / 4, SIZE / 4));
	expect("the quad after a mesh squared off its corners",
		is_backdrop(rounded_quad, 1, 1));
	free(rounded_mesh);
	free(rounded_quad);

	free(gridded);
	free(grid);
	free(quad);
	free(half);
	free(notch);
	wlr_texture_destroy(texture);
	render_fixture_fini(&fixture);

	if (!checks_ok) {
		return 1;
	}
	printf("mesh: triangles replace the quad, off is the quad\n");
	return 0;
}
