/*
 * A window's frame drawn through a warp model, with the window's content next
 * to it.
 *
 * The frame is a rounded rect with the window's box cut out of it — the ring a
 * window wears — and the content is a plain rounded rect inside that hole. Both
 * are drawn through one model: the frame's place in the model's space is a
 * couple of pixels up and left of the window's, so the same patch bends the
 * window, the frame around it and everything the frame is drawn from.
 *
 * What the test watches is the seam between the two: the frame's inner edge and
 * the window's edge have to be the same edge, at rest and in the middle of a
 * drag. Before the rects took a model, the frame stayed where it was while the
 * window slid out of it, and the backdrop showed in the gap — the artifact a
 * drag of a tiled window left behind.
 *
 * Every state is a scene of its own, built and drawn once: a fixture renders
 * the scene's damage, and a test that reads one picture wants the whole of it,
 * not what a frame after another frame happened to touch.
 *
 * The last check is a rect drawn straight through a pass, with a mesh bent past
 * its own box: the warp's bulge is the node's shape, and a renderer that clips
 * a mesh to the box cuts it to a straight edge (the model over a whole window
 * has no displacement left at the window's own border, so the scenes above
 * cannot see it).
 */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drm_fourcc.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/pass.h>
#include <wlr/types/fx/gradient.h>
#include <wlr/types/fx/warp.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>

#include "render_fixture.h"

#define SIZE 256
#define WINDOW 192
#define BORDER 2
#define RADIUS 12

// The window's box, and the frame's: the window's grown by the border
#define WX 32
#define WY 32
#define FX (WX - BORDER)
#define FY (WY - BORDER)

#define BASE_R 25
#define BASE_G 40
#define BASE_B 90

// The bar over the window: the one decoration that sits outside the model's box,
// which is the window's own pixels
#define TITLE 24

static bool checks_ok = true;

static bool is_backdrop(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_red(px) == BASE_R && render_frame_green(px) == BASE_G &&
		render_frame_blue(px) == BASE_B;
}

static bool is_frame(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_red(px) > 200 && render_frame_green(px) > 200 &&
		render_frame_blue(px) > 200;
}

// A two-stop red-to-green gradient with blend off is a hard step at half: a
// sample is one stop or the other
static bool ramp_is_red(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_red(px) > 200 && render_frame_green(px) < 60;
}

static bool ramp_is_green(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_green(px) > 200 && render_frame_red(px) < 60;
}

static bool is_bar(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_red(px) < 80 && render_frame_green(px) > 80 &&
		render_frame_green(px) < 160 && render_frame_blue(px) > 200;
}

static bool is_window(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_green(px) > 150 && render_frame_red(px) < 120 &&
		render_frame_blue(px) < 120;
}

static void expect(const char *what, bool ok) {
	if (!ok) {
		fprintf(stderr, "warp rect: %s\n", what);
		checks_ok = false;
	}
}

/* The gap of one row's seam: how much backdrop the frame's inner edge and the
 * window's content left between them, for the left edge and the right one. The
 * scan starts past the corners, which are round: there the frame and the window
 * part by design. */
static void row_seams(const uint32_t *frame, int y, int *worst) {
	int left = WX + WINDOW / 2;
	while (left > 0 && is_window(frame, left - 1, y)) {
		left--;
	}
	int right = WX + WINDOW / 2;
	while (right < SIZE - 1 && is_window(frame, right + 1, y)) {
		right++;
	}
	if (!is_window(frame, left, y) || !is_window(frame, right, y)) {
		return;
	}

	int inner = left - 1;
	while (inner >= 0 && !is_frame(frame, inner, y)) {
		inner--;
	}
	if (inner >= 0 && left - inner - 1 > *worst) {
		*worst = left - inner - 1;
	}
	inner = right + 1;
	while (inner < SIZE && !is_frame(frame, inner, y)) {
		inner++;
	}
	if (inner < SIZE && inner - right - 1 > *worst) {
		*worst = inner - right - 1;
	}
}

static void column_seams(const uint32_t *frame, int x, int *worst) {
	int top = WY + WINDOW / 2;
	while (top > 0 && is_window(frame, x, top - 1)) {
		top--;
	}
	int bottom = WY + WINDOW / 2;
	while (bottom < SIZE - 1 && is_window(frame, x, bottom + 1)) {
		bottom++;
	}
	if (!is_window(frame, x, top) || !is_window(frame, x, bottom)) {
		return;
	}

	int inner = top - 1;
	while (inner >= 0 && !is_frame(frame, x, inner)) {
		inner--;
	}
	if (inner >= 0 && top - inner - 1 > *worst) {
		*worst = top - inner - 1;
	}
	inner = bottom + 1;
	while (inner < SIZE && !is_frame(frame, x, inner)) {
		inner++;
	}
	if (inner < SIZE && inner - bottom - 1 > *worst) {
		*worst = inner - bottom - 1;
	}
}

/* The worst gap along the seam of all four sides, in the straight parts of
 * them: the corners are round, so there the frame and the window part */
static int worst_gap(const uint32_t *frame) {
	int worst = 0;
	for (int y = WY + RADIUS + 2; y < WY + WINDOW - RADIUS - 2; y++) {
		row_seams(frame, y, &worst);
	}
	for (int x = WX + RADIUS + 2; x < WX + WINDOW - RADIUS - 2; x++) {
		column_seams(frame, x, &worst);
	}
	return worst;
}

/* The bar's height in one column of the picture, and how much backdrop is left
 * between the bar's bottom edge and the window's top one: a bar that does not go
 * through the model keeps its box while the window moves, and one that goes
 * through the wrong part of it is squeezed to a line */
static void bar_column(const uint32_t *frame, int x, int *height, int *gap) {
	int top = -1, bottom = -1;
	for (int y = 0; y < SIZE; y++) {
		if (!is_bar(frame, x, y)) {
			continue;
		}
		top = top < 0 ? y : top;
		bottom = y;
	}
	*height = top < 0 ? 0 : bottom - top + 1;
	*gap = -1;
	if (bottom < 0) {
		return;
	}
	int y = bottom + 1;
	while (y < SIZE && !is_window(frame, x, y) && !is_frame(frame, x, y)) {
		y++;
	}
	*gap = y - bottom - 1;
}

/* The box one thing covers in a picture */
static void content_box(const uint32_t *frame, bool want_frame, int box[4]) {
	box[0] = box[1] = SIZE;
	box[2] = box[3] = -1;
	for (int y = 0; y < SIZE; y++) {
		for (int x = 0; x < SIZE; x++) {
			bool here = want_frame ? is_frame(frame, x, y) : is_window(frame, x, y);
			if (!here) {
				continue;
			}
			box[0] = x < box[0] ? x : box[0];
			box[1] = y < box[1] ? y : box[1];
			box[2] = x > box[2] ? x : box[2];
			box[3] = y > box[3] ? y : box[3];
		}
	}
}

static bool same_box(const int a[4], const int b[4], int slack) {
	for (int i = 0; i < 4; i++) {
		if (abs(a[i] - b[i]) > slack) {
			return false;
		}
	}
	return true;
}

/* How many pixels of one thing moved between two pictures: what says the model
 * reached it at all */
static int moved_pixels(const uint32_t *a, const uint32_t *b, bool want_frame) {
	int moved = 0;
	for (int y = 0; y < SIZE; y++) {
		for (int x = 0; x < SIZE; x++) {
			bool before = want_frame ? is_frame(a, x, y) : is_window(a, x, y);
			bool after = want_frame ? is_frame(b, x, y) : is_window(b, x, y);
			if (before != after) {
				moved++;
			}
		}
	}
	return moved;
}

enum state {
	// Both rects as their boxes: the picture the warp has to match at rest
	STATE_PLAIN,
	// Both through a model that has not moved
	STATE_REST,
	// Both through a model mid-drag
	STATE_DRAGGED,
	// Both through a model that has settled after the drag
	STATE_SETTLED,
};

/* One scene, drawn once: the window and its frame through a model, or as their
 * boxes. The fixture renders the damage, so a state that wants a whole picture
 * gets a scene that has only ever been drawn once. */
static uint32_t *build(enum state state) {
	struct render_fixture fixture;
	if (!render_fixture_init(&fixture, SIZE, SIZE)) {
		return NULL;
	}

	uint32_t *picture = NULL;
	struct wlr_fx_warp *warp = NULL;

	wlr_scene_rect_create(&fixture.scene->tree, SIZE, SIZE,
		(float[4]){BASE_R / 255.0f, BASE_G / 255.0f, BASE_B / 255.0f, 1.0f});

	struct wlr_scene_rect *window = wlr_scene_rect_create(
		&fixture.scene->tree, WINDOW, WINDOW, (float[4]){0.2f, 0.8f, 0.2f, 1.0f});
	assert(window != NULL);
	wlr_scene_node_set_position(&window->node, WX, WY);
	wlr_scene_rect_set_corner_radius(window, RADIUS);

	struct wlr_scene_rect *frame = wlr_scene_rect_create(
		&fixture.scene->tree, WINDOW + 2 * BORDER, WINDOW + 2 * BORDER,
		(float[4]){1.0f, 1.0f, 1.0f, 1.0f});
	assert(frame != NULL);
	wlr_scene_node_set_position(&frame->node, FX, FY);
	wlr_scene_rect_set_corner_radius(frame, RADIUS + BORDER);
	wlr_scene_rect_set_clipped_region(frame, (struct clipped_region){
		.area = {BORDER, BORDER, WINDOW, WINDOW},
		.corners = {RADIUS, RADIUS, RADIUS, RADIUS},
	});

	// The bar is above the window, outside the model's box: the same field, read
	// past its own edge, is what keeps it glued to the window's top
	struct wlr_scene_rect *bar = wlr_scene_rect_create(&fixture.scene->tree,
		WINDOW + 2 * BORDER, TITLE, (float[4]){0.1f, 0.4f, 0.9f, 1.0f});
	assert(bar != NULL);
	wlr_scene_node_set_position(&bar->node, FX, FY - TITLE);

	if (state != STATE_PLAIN) {
		warp = wlr_fx_warp_create(0, 0, WINDOW, WINDOW);
		assert(warp != NULL);
		// The frame sits a border up and left of the window in the model's space
		wlr_scene_rect_set_warp(window, warp, 0, 0);
		wlr_scene_rect_set_warp(frame, warp, -BORDER, -BORDER);
		wlr_scene_rect_set_warp(bar, warp, -BORDER, -BORDER - TITLE);

		if (state != STATE_REST) {
			wlr_fx_warp_grab(warp, WINDOW / 2.0, WINDOW / 2.0);
			wlr_fx_warp_move(warp, WINDOW / 2.0 + 16, WINDOW / 2.0);
			// No refresh: a scene drawn for the first time is drawn whole, and
			// the refresh is the damage between one frame and the next
			for (int t = 0; t < 96; t += 16) {
				if (!wlr_fx_warp_step(warp, 16)) {
					break;
				}
			}
		}
		if (state == STATE_SETTLED) {
			wlr_fx_warp_release(warp);
			for (int t = 0; t < 4000; t += 16) {
				if (!wlr_fx_warp_step(warp, 16)) {
					break;
				}
			}
			if (wlr_fx_warp_is_active(warp)) {
				expect("the warp does not settle", false);
			}
		}
	}

	picture = render_fixture_frame(&fixture);
	assert(picture != NULL);

	wlr_scene_rect_set_warp(window, NULL, 0, 0);
	wlr_scene_rect_set_warp(frame, NULL, 0, 0);
	wlr_scene_rect_set_warp(bar, NULL, 0, 0);
	wlr_fx_warp_destroy(warp);
	render_fixture_fini(&fixture);
	return picture;
}

/* A rect drawn through a mesh that is bent past its own box, straight through a
 * render pass. The scene grows a warped node's region to the hull of its model
 * (the node is drawn as the shape the model makes, outside its own box), and what
 * the pass is given here is that region: the bulge is the node's shape, and a
 * renderer that cuts the mesh at the box draws a straight edge where a curve is.
 * Nothing else in this file can see it: the model over a whole window has no
 * displacement left at the window's own border. */

/* A gradient over a mesh that shears the box: the ramp must be read at the
 * box-space point each triangle carries, not at the framebuffer pixel the
 * triangle lands on. The shear pushes the top edge 32 px right, so the box-space
 * line where the ramp changes hands (a two-stop gradient with blend off steps at
 * half) runs from (64, 0) to (32, 64) *inside the box*: at row 24 it is at 52,
 * at row 44 at 42. A renderer that reads the ramp in framebuffer space puts that
 * line at 32 on both rows — which is why the row 44 sample at 36 tells them
 * apart, and nothing else does. */
static int sheared_gradient_uses_box_space(void) {
	struct render_fixture fixture;
	if (!render_fixture_init(&fixture, SIZE, SIZE)) {
		return -1;
	}
	const struct wlr_drm_format_set *formats = wlr_renderer_get_texture_formats(
		fixture.renderer, fixture.renderer->render_buffer_caps);
	const struct wlr_drm_format *format =
		wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
	struct wlr_buffer *buffer = format != NULL ?
		wlr_allocator_create_buffer(fixture.allocator, SIZE, SIZE, format) : NULL;
	if (buffer == NULL) {
		fprintf(stderr, "warp rect: no %dx%d buffer for the gradient\n",
			SIZE, SIZE);
		render_fixture_fini(&fixture);
		return -1;
	}

	struct wlr_render_pass *pass =
		wlr_renderer_begin_buffer_pass(fixture.renderer, buffer, NULL);
	assert(pass != NULL);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, SIZE, SIZE},
		.color = {BASE_R / 255.0f, BASE_G / 255.0f, BASE_B / 255.0f, 1.0f},
	});

	const int BX = 96, BY = 96, SIDE = 64, SHEAR = 32;
	static const float stops[] = { 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f };
	struct fx_gradient gradient = {
		.kind = FX_GRADIENT_LINEAR,
		.angle = 90,
		.colors = stops,
		.colors_size = 2,
		.range = {0, 0, SIDE, SIDE},
	};
	struct wlr_fx_mesh_vertex verts[6];
	const double corner[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
	const int order[6] = {0, 1, 2, 1, 3, 2};
	for (int i = 0; i < 6; i++) {
		int c = order[i];
		double x = corner[c][0], y = corner[c][1];
		verts[i] = (struct wlr_fx_mesh_vertex){
			.x = x + (c < 2 ? (double)SHEAR / SIDE : 0),
			.y = y,
			.u = x,
			.v = y,
		};
	}
	struct wlr_fx_mesh mesh = { .vertices = verts, .len = 6 };
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {BX, BY, SIDE, SIDE},
		.color = {1.0f, 1.0f, 1.0f, 1.0f},
		.gradient = &gradient,
		.blend_mode = WLR_RENDER_BLEND_MODE_NONE,
		.mesh = &mesh,
	});
	assert(wlr_render_pass_submit(pass));

	uint32_t *frame = render_fixture_read_buffer(&fixture, buffer, SIZE, SIZE);
	if (frame == NULL) {
		wlr_buffer_drop(buffer);
		render_fixture_fini(&fixture);
		return -1;
	}
	// Two rows, two sides of the line, both inside the sheared shape
	bool top_near = ramp_is_red(frame, BX + 44, BY + 24);
	bool top_far = ramp_is_green(frame, BX + 60, BY + 24);
	bool low_near = ramp_is_red(frame, BX + 36, BY + 44);
	bool low_far = ramp_is_green(frame, BX + 48, BY + 44);

	free(frame);
	wlr_buffer_drop(buffer);
	render_fixture_fini(&fixture);
	expect("a sheared gradient reads its ramp at the fragment's box point", top_near);
	expect("a sheared gradient's far side is the far stop", top_far);
	expect("the sheared ramp's line leans with the shear, it does not stay on the box's middle", low_near);
	expect("the sheared ramp's far side is the far stop lower down too", low_far);
	return 0;
}

/* A box shadow is a shader over a box: its silhouette and its falloff are read
 * at a point in the box. Drawn through a mesh those points come from the
 * triangles, so a shadow cast by a window that wobbles bends with the window
 * instead of staying under the box the window left. The shear here moves the
 * top edge 32 px right: the top-left corner of the shape is no longer over the
 * box's own top-left, so just left of it the sheared shadow has nothing to cast
 * from, while the undeformed one is a few pixels from its edge and dark. */
static int shadow_follows_the_mesh(void) {
	const int BX = 96, BY = 96, SIDE = 64, SHEAR = 32;
	const float sigma = 8.0f;
	uint32_t *frames[2];

	for (int mode = 0; mode < 2; mode++) {
		struct render_fixture fixture;
		if (!render_fixture_init(&fixture, SIZE, SIZE)) {
			return -1;
		}
		const struct wlr_drm_format_set *formats = wlr_renderer_get_texture_formats(
			fixture.renderer, fixture.renderer->render_buffer_caps);
		const struct wlr_drm_format *format =
			wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
		struct wlr_buffer *buffer = format != NULL ?
			wlr_allocator_create_buffer(fixture.allocator, SIZE, SIZE, format) : NULL;
		if (buffer == NULL) {
			render_fixture_fini(&fixture);
			return -1;
		}

		struct wlr_render_pass *pass =
			wlr_renderer_begin_buffer_pass(fixture.renderer, buffer, NULL);
		assert(pass != NULL);
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
			.box = {0, 0, SIZE, SIZE},
			.color = {BASE_R / 255.0f, BASE_G / 255.0f, BASE_B / 255.0f, 1.0f},
		});

		struct wlr_fx_mesh_vertex verts[6];
		const double corner[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
		const int order[6] = {0, 1, 2, 1, 3, 2};
		for (int i = 0; i < 6; i++) {
			int c = order[i];
			double x = corner[c][0], y = corner[c][1];
			verts[i] = (struct wlr_fx_mesh_vertex){
				.x = x + (mode == 1 && c < 2 ? (double)SHEAR / SIDE : 0),
				.y = y,
				.u = x,
				.v = y,
			};
		}
		struct wlr_fx_mesh mesh = { .vertices = verts, .len = 6 };

		wlr_render_pass_add_box_shadow(pass, &(struct wlr_box_shadow_options){
			.base = {
				.box = {BX, BY, SIDE, SIDE},
				.color = {0.0f, 0.0f, 0.0f, 1.0f},
				.blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
				.mesh = mode == 1 ? &mesh : NULL,
			},
			.blur_sigma = sigma,
		});
		assert(wlr_render_pass_submit(pass));

		frames[mode] = render_fixture_read_buffer(&fixture, buffer, SIZE, SIZE);
		wlr_buffer_drop(buffer);
		render_fixture_fini(&fixture);
		if (frames[mode] == NULL) {
			free(frames[0]);
			return -1;
		}
	}

	// Just left of the box's top-left, inside the falloff of the undeformed
	// shadow, and outside anything the sheared one can cast from
	// A point 4 px inside the box's left edge at mid height: the undeformed
	// shadow is already dark there, the sheared one has not reached it (its own
	// left edge is 16 px further right at that height)
	int quad_near = render_frame_red(
		render_frame_pixel(frames[0], SIZE, BX + 4, BY + 32));
	int mesh_near = render_frame_red(
		render_frame_pixel(frames[1], SIZE, BX + 4, BY + 32));
	// ...and 24 px in, low down where the shear has carried the edge: the
	// sheared shadow is dark, the backdrop is what it replaced
	int mesh_low = render_frame_red(
		render_frame_pixel(frames[1], SIZE, BX + 24, BY + 48));

	free(frames[0]);
	free(frames[1]);
	expect("the box casts its shadow at its own edge", quad_near < BASE_R - 1);
	expect("a shadow drawn through a sheared mesh is not cast where the box was",
		mesh_near >= BASE_R - 1);
	expect("the sheared shadow is cast under the shape it belongs to",
		mesh_low <= 6);
	return 0;
}

static int bulge_outside_the_box(bool with_gradient) {
	struct render_fixture fixture;
	if (!render_fixture_init(&fixture, SIZE, SIZE)) {
		return -1;
	}

	const struct wlr_drm_format_set *formats = wlr_renderer_get_texture_formats(
		fixture.renderer, fixture.renderer->render_buffer_caps);
	const struct wlr_drm_format *format =
		wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
	struct wlr_buffer *buffer = format != NULL ?
		wlr_allocator_create_buffer(fixture.allocator, SIZE, SIZE, format) : NULL;
	if (buffer == NULL) {
		fprintf(stderr, "warp rect: no %dx%d buffer to draw the bulge into\n",
			SIZE, SIZE);
		render_fixture_fini(&fixture);
		return -1;
	}

	struct wlr_render_pass *pass =
		wlr_renderer_begin_buffer_pass(fixture.renderer, buffer, NULL);
	assert(pass != NULL);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, SIZE, SIZE},
		.color = {BASE_R / 255.0f, BASE_G / 255.0f, BASE_B / 255.0f, 1.0f},
	});

	// A 64x64 white box at BX,BY, its top-left corner pulled 20 px up and left
	// of the box: the same displacement a drag puts on the patch's edge
	const int BX = 96, BY = 96, SIDE = 64, PULL = 20;
	struct wlr_fx_mesh_vertex verts[6];
	const double corner[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
	const int order[6] = {0, 1, 2, 1, 3, 2};
	for (int i = 0; i < 6; i++) {
		int c = order[i];
		double x = corner[c][0], y = corner[c][1];
		verts[i] = (struct wlr_fx_mesh_vertex){
			.x = x - (c == 0 ? (double)PULL / SIDE : 0),
			.y = y - (c == 0 ? (double)PULL / SIDE : 0),
			.u = x,
			.v = y,
		};
	}
	struct wlr_fx_mesh mesh = { .vertices = verts, .len = 6 };
	// A gradient's stops are red and green, and the backdrop is blue: a bumped
	// pixel and the backdrop never look alike, so "painted at all" is a check
	static const float stops[] = { 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f };
	struct fx_gradient gradient = {
		.kind = FX_GRADIENT_LINEAR,
		.angle = 90,
		.colors = stops,
		.colors_size = 2,
		.range = {0, 0, SIDE, SIDE},
	};
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {BX, BY, SIDE, SIDE},
		.color = {1.0f, 1.0f, 1.0f, 1.0f},
		.gradient = with_gradient ? &gradient : NULL,
		.blend_mode = WLR_RENDER_BLEND_MODE_NONE,
		.mesh = &mesh,
	});
	assert(wlr_render_pass_submit(pass));

	uint32_t *frame = render_fixture_read_buffer(&fixture, buffer, SIZE, SIZE);
	if (frame == NULL) {
		wlr_buffer_drop(buffer);
		render_fixture_fini(&fixture);
		return -1;
	}
	// Inside the pulled corner, outside the box: painted at all is the check —
	// a white pixel for a solid rect, anything but the backdrop for a gradient
	bool bulge = with_gradient ?
		!is_backdrop(frame, BX - PULL / 2, BY - PULL / 2) :
		is_frame(frame, BX - PULL / 2, BY - PULL / 2);
	// ...and the box itself is still drawn
	bool inside = with_gradient ?
		!is_backdrop(frame, BX + SIDE / 2, BY + SIDE / 2) :
		is_frame(frame, BX + SIDE / 2, BY + SIDE / 2);
	// The rest of the picture is the backdrop the rect was drawn over
	bool backdrop = is_backdrop(frame, BX + SIDE + 8, BY + SIDE + 8);

	free(frame);
	wlr_buffer_drop(buffer);
	render_fixture_fini(&fixture);
	expect(with_gradient ? "the warp's gradient is cut at the rect's box" :
		"the warp's bulge is cut at the rect's box", bulge);
	expect(with_gradient ? "the warped gradient is not drawn inside its box" :
		"the warped rect is not drawn inside its box", inside);
	expect("the warped rect painted past the region it was given", backdrop);
	return 0;
}

/* A node drawn through a warp is painted into its own box, and the mesh's
 * positions are 0..1 of that box. The box the node *covers* is the hull of the
 * deformed grid, which starts at a different place and reaches further: painting
 * the mesh into that one stretches the shape by the ratio of the two, and every
 * shape the shader measures in the box — the corners, the cutout, the vignette —
 * lands past the geometry that should have been clipped by it. A rounded corner
 * then comes out square, which is what a frame mid-drag looked like.
 *
 * The corner is the feature to read: the extent of the picture cannot tell the
 * two apart (the clip is the hull, so a stretched shape is cut back to within a
 * pixel of where it belongs), and only what the stretch moves *inside* can.
 */
static int scene_warps_into_the_node_box(void) {
	struct render_fixture fixture;
	if (!render_fixture_init(&fixture, SIZE, SIZE)) {
		return -1;
	}

	const int RX = 28, RY = 78, RW = 200, RH = 100, CORNER = 24;
	const int MW = RW - 40, MH = RH - 40, DRAG = 40;
	struct wlr_scene_rect *backdrop = wlr_scene_rect_create(&fixture.scene->tree,
		SIZE, SIZE, (float[4]){BASE_R / 255.0f, BASE_G / 255.0f,
			BASE_B / 255.0f, 1.0f});
	struct wlr_scene_rect *rect = wlr_scene_rect_create(&fixture.scene->tree,
		RW, RH, (float[4]){1.0f, 1.0f, 1.0f, 1.0f});
	assert(backdrop != NULL && rect != NULL);
	wlr_scene_node_set_position(&rect->node, RX, RY);
	wlr_scene_rect_set_corner_radii(rect, (struct fx_corner_radii){
		.top_left = CORNER, .top_right = CORNER,
		.bottom_right = CORNER, .bottom_left = CORNER,
	});

	// The model's box is the rect's middle, the way a window's model is the
	// window and the frame around it sits outside: the rect's own edges then lie
	// in the patch's extrapolation, which the drag shifts, so the box the node
	// covers is wider than the node's own
	struct wlr_fx_warp *warp = wlr_fx_warp_create(RX, RY, MW, MH);
	assert(warp != NULL);
	wlr_fx_warp_grab(warp, MW / 2.0, MH / 2.0);
	wlr_fx_warp_move(warp, MW / 2.0 + DRAG, MH / 2.0);
	wlr_scene_rect_set_warp(rect, warp, RX, RY);

	uint32_t *frame = render_fixture_frame(&fixture);
	if (frame == NULL) {
		wlr_fx_warp_destroy(warp);
		render_fixture_fini(&fixture);
		return -1;
	}

	// The corner the model gives the rect's bottom-right: outside the arc (the
	// corner pixel itself), and just inside the shape a few pixels along the
	// edges. Both are read at the rect's own corner, which is where the arc is
	// drawn when the node's box is the box the mesh was built for
	double corner_x = 0, corner_y = 0, edge_x = 0, edge_y = 0;
	wlr_fx_warp_evaluate_at(warp, RX + RW - 1, RY + RH - 1, &corner_x, &corner_y);
	wlr_fx_warp_evaluate_at(warp, RX + RW - 4, RY + RH - CORNER, &edge_x, &edge_y);
	bool corner_painted = is_frame(frame, (int)corner_x, (int)corner_y);
	bool edge_painted = is_frame(frame, (int)edge_x, (int)edge_y);

	if (corner_painted) {
		fprintf(stderr, "warp rect: the warped node's corner is square at %d,%d\n",
			(int)corner_x, (int)corner_y);
	}
	expect("a warped node's rounded corner is drawn square", !corner_painted);
	expect("the warped node is not drawn along its edge", edge_painted);

	free(frame);
	wlr_fx_warp_destroy(warp);
	render_fixture_fini(&fixture);
	return 0;
}

int main(int argc, char **argv) {
	(void) argc;
	(void) argv;

	if (shadow_follows_the_mesh() < 0 || sheared_gradient_uses_box_space() < 0) {
		return 1;
	}
	if (scene_warps_into_the_node_box() < 0) {
		return 1;
	}
	if (bulge_outside_the_box(false) < 0 || bulge_outside_the_box(true) < 0) {
		return 1;
	}

	uint32_t *plain = build(STATE_PLAIN);
	uint32_t *rest = build(STATE_REST);
	uint32_t *dragged = build(STATE_DRAGGED);
	uint32_t *settled = build(STATE_SETTLED);
	assert(plain != NULL && rest != NULL && dragged != NULL && settled != NULL);

	expect("the frame does not meet the window at rest", worst_gap(plain) <= 1);
	expect("the frame is not drawn round the window",
		is_frame(plain, FX + 1, FY + (WINDOW + 2 * BORDER) / 2) &&
		// The corners are round, so the corner of the frame's box is the backdrop
		is_backdrop(plain, FX, FY) && is_backdrop(plain, FX + 1, FY + 1));

	// A model that has not moved draws the boxes: the same picture
	expect("the warp at rest is not the plain picture", worst_gap(rest) <= 1);
	expect("the frame moved while the warp was at rest",
		moved_pixels(plain, rest, true) == 0);
	expect("the window moved while the warp was at rest",
		moved_pixels(plain, rest, false) == 0);

	// A drag of the window's middle: the patch follows and the window bulges,
	// and the frame has to bulge with it
	expect("the drag did not move the frame at all",
		moved_pixels(rest, dragged, true) > 8);
	expect("the drag did not move the window at all",
		moved_pixels(rest, dragged, false) > 8);
	expect("the backdrop shows between the frame and the window",
		worst_gap(dragged) <= 1);

	// The bar, which lives above the model's own box, read through the same field
	int bar_height = 0, bar_gap = 0;
	for (int y = 0; y < SIZE; y++) {
		if (!is_bar(dragged, WX + WINDOW / 2, y)) {
			continue;
		}
		bar_column(dragged, WX + WINDOW / 2, &bar_height, &bar_gap);
		break;
	}
	expect("the bar is not drawn at all mid-drag", bar_height > 0);
	// It stretches and squeezes with the window, but a bar read through the wrong
	// part of the field comes out a line, not a bar
	expect("the bar is squeezed by the warp", abs(bar_height - TITLE) <= TITLE / 2);
	expect("the window came out from under its bar", bar_gap <= 1);

	// The springs settle both back onto their boxes. The last step of a settling
	// model leaves it a fraction of a pixel short, so the boxes are what has to
	// match — the compositor drops the model at that moment and draws the node
	// as its box again (see wet's warp_drop())
	int rest_frame_box[4], settled_frame_box[4];
	int rest_window_box[4], settled_window_box[4];
	content_box(rest, true, rest_frame_box);
	content_box(settled, true, settled_frame_box);
	content_box(rest, false, rest_window_box);
	content_box(settled, false, settled_window_box);
	expect("the frame did not settle on its box",
		worst_gap(settled) <= 1 &&
		same_box(rest_frame_box, settled_frame_box, 1));
	expect("the window did not settle on its box",
		same_box(rest_window_box, settled_window_box, 1));

	free(plain);
	free(rest);
	free(dragged);
	free(settled);

	if (!checks_ok) {
		return 1;
	}
	printf("warp rect: the frame bends with the window, a bulge past the box is "
		"drawn, and both settle on their boxes\n");
	return 0;
}
