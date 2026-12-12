/*
 * A buffer drawn through a warp model, in a scene.
 *
 * The model itself has its own test (test_warp); this is the scene's half: the
 * node draws the buffer as the patch's triangles, its bounds grow to the bulge,
 * and the pixels the patch leaves are the ones the refresh damages.
 *
 * The frame is a white 64x64 buffer on a dark blue scene. At rest the patch is
 * the box, so the frame is the buffer's own rectangle, byte for byte. A drag
 * pulls the patch's middle sideways until the white reaches into a column that
 * was backdrop — proof that the triangles are drawn, not the quad. Once the
 * springs settle, the frame is the rectangle again.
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
#include <wlr/types/fx/warp.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>

#include "render_fixture.h"

#define SIZE 128
#define PATCH 64
#define ORIGIN ((SIZE - PATCH) / 2)

#define BASE_R 51
#define BASE_G 102
#define BASE_B 204

static bool checks_ok = true;

/* A white PATCH x PATCH buffer: a pass into a buffer of the fixture's. */
static struct wlr_buffer *make_patch(struct render_fixture *fx) {
	const struct wlr_drm_format_set *formats = wlr_renderer_get_texture_formats(
		fx->renderer, fx->renderer->render_buffer_caps);
	const struct wlr_drm_format *format =
		wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
	assert(format != NULL);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(fx->allocator,
		PATCH, PATCH, format);
	assert(buffer != NULL);

	struct wlr_render_pass *pass =
		wlr_renderer_begin_buffer_pass(fx->renderer, buffer, NULL);
	assert(pass != NULL);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, PATCH, PATCH},
		.color = {1.0f, 1.0f, 1.0f, 1.0f},
	});
	assert(wlr_render_pass_submit(pass));
	return buffer;
}

/* A 100x100 white buffer whose last column is red, and the number of red pixels
 * a frame draws outside the box's rectangle: what a mesh cell that opens at the
 * edge smears of the edge itself. */
#define EDGE 100

static struct wlr_buffer *make_edge(struct render_fixture *fx) {
	const struct wlr_drm_format_set *formats = wlr_renderer_get_texture_formats(
		fx->renderer, fx->renderer->render_buffer_caps);
	const struct wlr_drm_format *format =
		wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
	assert(format != NULL);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(fx->allocator,
		EDGE, EDGE, format);
	assert(buffer != NULL);

	struct wlr_render_pass *pass =
		wlr_renderer_begin_buffer_pass(fx->renderer, buffer, NULL);
	assert(pass != NULL);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, EDGE, EDGE},
		.color = {1.0f, 1.0f, 1.0f, 1.0f},
	});
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {EDGE - 1, 0, 1, EDGE},
		.color = {1.0f, 0.0f, 0.0f, 1.0f},
	});
	assert(wlr_render_pass_submit(pass));
	return buffer;
}

static void step(struct wlr_scene_buffer *buffer, struct wlr_fx_warp *warp,
		int ms) {
	for (int t = 0; t < ms; t += 16) {
		if (!wlr_fx_warp_step(warp, 16)) {
			break;
		}
		wlr_scene_buffer_warp_refresh(buffer);
	}
}

static bool is_white(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_red(px) > 250 && render_frame_green(px) > 250 &&
		render_frame_blue(px) > 250;
}

static bool is_backdrop(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_red(px) == BASE_R && render_frame_green(px) == BASE_G &&
		render_frame_blue(px) == BASE_B;
}

static void expect(const char *what, bool ok) {
	if (!ok) {
		fprintf(stderr, "warp scene: %s\n", what);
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

	wlr_scene_rect_create(&fixture.scene->tree, SIZE, SIZE,
		(float[4]){BASE_R / 255.0f, BASE_G / 255.0f, BASE_B / 255.0f, 1.0f});

	struct wlr_buffer *patch = make_patch(&fixture);
	struct wlr_scene_buffer *node =
		wlr_scene_buffer_create(&fixture.scene->tree, patch);
	assert(node != NULL);
	wlr_scene_node_set_position(&node->node, ORIGIN, ORIGIN);
	wlr_scene_node_set_enabled(&node->node, true);

	struct wlr_fx_warp *warp = wlr_fx_warp_create(0, 0, PATCH, PATCH);
	assert(warp != NULL);

	// Without the warp, the rectangle is the frame the warp has to match at rest
	uint32_t *plain = render_fixture_frame(&fixture);
	assert(plain != NULL);
	expect("the plain buffer is not its rectangle",
		is_white(plain, ORIGIN + 4, ORIGIN + 4) &&
		is_white(plain, ORIGIN + PATCH - 5, ORIGIN + PATCH / 2));
	expect("the backdrop is not the backdrop", is_backdrop(plain, 2, 2));

	wlr_scene_buffer_set_warp(node, warp);
	uint32_t *rest = render_fixture_frame(&fixture);
	assert(rest != NULL);
	expect("the warp at rest is not the plain rectangle",
		memcmp(plain, rest, sizeof(uint32_t) * SIZE * SIZE) == 0);

	// Drag the middle 24 pixels to the right: the patch follows, and the middle
	// band is drawn outside the box's rectangle
	wlr_fx_warp_grab(warp, PATCH / 2.0, PATCH / 2.0);
	wlr_fx_warp_move(warp, PATCH / 2.0 + 24, PATCH / 2.0);
	step(node, warp, 96);
	uint32_t *deformed = render_fixture_frame(&fixture);
	assert(deformed != NULL);
	// The patch is white on blue, so what a deformation shows is its edge: the
	// middle of the right edge went out past the box, and the middle of the left
	// edge came in off it
	expect("the drag did not pull the right edge out",
		is_white(deformed, ORIGIN + PATCH + 3, ORIGIN + PATCH / 2));
	expect("the drag did not pull the left edge in",
		is_backdrop(deformed, ORIGIN + 1, ORIGIN + PATCH / 2));

	// The springs settle it back onto its box
	wlr_fx_warp_release(warp);
	step(node, warp, 4000);
	expect("the warp is still moving", !wlr_fx_warp_is_active(warp));
	uint32_t *settled = render_fixture_frame(&fixture);
	assert(settled != NULL);
	expect("the patch did not settle on the rectangle",
		memcmp(plain, settled, sizeof(uint32_t) * SIZE * SIZE) == 0);

	free(plain);
	free(rest);
	free(deformed);
	free(settled);
	wlr_fx_warp_destroy(warp);
	wlr_buffer_drop(patch);

	// A buffer that is a part of the model and not the whole of it — the bar's
	// title drawn through the model the window's body is drawn through. The
	// model is twice the buffer's box and the buffer sits at its centre; at rest
	// the frame is the buffer's own box. Read with no place in the model (the
	// buffer taken as the whole patch), the same frame is the patch's whole box
	// squeezed into it, which is twice the size here — the try that catches it
	// draws the buffer over the backdrop it has no box on.
	wlr_scene_node_set_enabled(&node->node, false);
	struct wlr_buffer *part = make_patch(&fixture);
	struct wlr_scene_buffer *part_node =
		wlr_scene_buffer_create(&fixture.scene->tree, part);
	assert(part_node != NULL);
	wlr_scene_node_set_position(&part_node->node, PATCH, PATCH);
	struct wlr_fx_warp *big = wlr_fx_warp_create(0, 0, SIZE, SIZE);
	assert(big != NULL);
	wlr_scene_buffer_set_warp_at(part_node, big, PATCH, PATCH);
	uint32_t *part_frame = render_fixture_frame(&fixture);
	assert(part_frame != NULL);
	expect("the part of the model is not drawn at its box",
		is_white(part_frame, PATCH + 4, PATCH + 4) &&
		is_white(part_frame, SIZE - 5, PATCH + PATCH / 2));

	// The pull is at the model's other corner, and the buffer is a part of the
	// model far from it: the field there has to be the field at the buffer's
	// own place. A buffer read as the whole patch takes the pull instead, and
	// its box deforms.
	wlr_fx_warp_grab(big, 16.0, 16.0);
	wlr_fx_warp_move(big, 56.0, 16.0);
	for (int t = 0; t < 96; t += 16) {
		if (!wlr_fx_warp_step(big, 16)) {
			break;
		}
		wlr_scene_buffer_warp_refresh(part_node);
	}
	uint32_t *part_pulled = render_fixture_frame(&fixture);
	assert(part_pulled != NULL);
	// The edge of the buffer's box at that row: 16 px in with its own place in
	// the model, 40 px in with the whole patch read into it
	expect("the part of the model took the pull from the other corner",
		is_backdrop(part_pulled, PATCH - 4, PATCH + 8) &&
		is_white(part_pulled, PATCH + 28, PATCH + 8));
	free(part_pulled);

	free(part_frame);
	wlr_fx_warp_destroy(big);
	wlr_buffer_drop(part);

	// A rounded corner on a deformed buffer: the corner mask is measured on the
	// box point each triangle came from, so it goes with the body. Without it a
	// warped buffer went through the plain mesh program, which has no corners:
	// the window squared off for as long as the drag lasted (seen on a real
	// panel, not here) and came back round at the settle. The corner is read at
	// rest and mid-drag, where the pull in the middle leaves it where it was.
	wlr_scene_node_set_enabled(&part_node->node, false);
	wlr_scene_node_set_enabled(&node->node, true);
	wlr_scene_buffer_set_corner_radii(node,
		(struct fx_corner_radii){20.0f, 20.0f, 20.0f, 20.0f});
	struct wlr_fx_warp *round = wlr_fx_warp_create(0, 0, PATCH, PATCH);
	assert(round != NULL);
	wlr_scene_buffer_set_warp(node, round);
	uint32_t *round_rest = render_fixture_frame(&fixture);
	assert(round_rest != NULL);
	expect("the rounded corner is not cut at rest",
		is_backdrop(round_rest, ORIGIN + 2, ORIGIN + 2) &&
		is_white(round_rest, ORIGIN + 8, ORIGIN + 8));
	wlr_fx_warp_grab(round, PATCH / 2.0, PATCH / 2.0);
	wlr_fx_warp_move(round, PATCH / 2.0 + 24, PATCH / 2.0);
	step(node, round, 96);
	uint32_t *round_drag = render_fixture_frame(&fixture);
	assert(round_drag != NULL);
	expect("the deformed buffer lost the pull it had",
		is_white(round_drag, ORIGIN + PATCH + 3, ORIGIN + PATCH / 2));
	// What the corners take away is what the two frames differ by. The shape
	// moved, so there is no fixed pixel to read them at: the same deformed body
	// drawn without a radius is the honest comparison. Without the rounded mesh
	// program the two frames are the same one — the mask was not drawn at all —
	// and a mask drawn over the whole box instead of on its corners differs
	// everywhere.
	wlr_scene_buffer_set_corner_radii(node, (struct fx_corner_radii){0});
	uint32_t *square_drag = render_fixture_frame(&fixture);
	assert(square_drag != NULL);
	int cut = 0;
	for (int i = 0; i < SIZE * SIZE; i++) {
		if (round_drag[i] != square_drag[i]) {
			cut++;
		}
	}
	expect("the rounded corner is not drawn on the deformed buffer",
		cut > 20 && cut < SIZE * SIZE / 8);
	free(round_rest);
	free(round_drag);
	free(square_drag);
	wlr_fx_warp_destroy(round);
	// The cell at the edge of a deformed buffer: its text and its border row
	// are stretched over the whole cell a deformation opens there. Sampling on
	// the texel centres instead of edge to edge is what keeps that smear to the
	// half texel the edge still has, and the red column of this buffer is the
	// border row to count it with.
	wlr_scene_node_set_enabled(&node->node, false);
	struct wlr_buffer *edge_buffer = make_edge(&fixture);
	struct wlr_scene_buffer *edge_node =
		wlr_scene_buffer_create(&fixture.scene->tree, edge_buffer);
	assert(edge_node != NULL);
	wlr_scene_node_set_position(&edge_node->node, 0, 0);
	struct wlr_fx_warp *edge_warp = wlr_fx_warp_create(0, 0, EDGE, EDGE);
	assert(edge_warp != NULL);
	wlr_scene_buffer_set_warp(edge_node, edge_warp);
	wlr_fx_warp_grab(edge_warp, EDGE / 2.0, EDGE / 2.0);
	wlr_fx_warp_move(edge_warp, EDGE / 2.0 + 40, EDGE / 2.0);
	for (int t = 0; t < 96; t += 16) {
		if (!wlr_fx_warp_step(edge_warp, 16)) {
			break;
		}
		wlr_scene_buffer_warp_refresh(edge_node);
	}
	uint32_t *edge_frame = render_fixture_frame(&fixture);
	assert(edge_frame != NULL);
	int red_out = 0;
	for (int y = 0; y < EDGE; y++) {
		for (int x = EDGE; x < SIZE; x++) {
			uint32_t px = render_frame_pixel(edge_frame, SIZE, x, y);
			if (render_frame_red(px) > 150 && render_frame_green(px) < 100) {
				red_out++;
			}
		}
	}
	// Measured on both renderers: 34 of the 408 red pixels a frame draws outside
	// the box are the edge's own (34 with the texel centres, 80 without). What
	// is left is the half texel the edge still has, which only a finer grid at
	// the edge would take away
	expect("the edge column smears over the whole cell the deformation opens",
		red_out <= 40);
	printf("warp scene: the edge column smears %d pixels past the box\n", red_out);
	free(edge_frame);
	wlr_fx_warp_destroy(edge_warp);
	wlr_buffer_drop(edge_buffer);

	render_fixture_fini(&fixture);

	if (!checks_ok) {
		return 1;
	}
	printf("warp scene: the patch deforms the buffer and settles on its box\n");
	return 0;
}
