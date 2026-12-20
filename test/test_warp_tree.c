/*
 * A whole tree bound to one warp model, through wlr_scene_tree_set_warp().
 *
 * The model itself has its own test (test_warp); the per-node setters have
 * theirs (test_warp_scene, test_warp_rect, test_warp_damage). This is the
 * walk's half: one call binds a tree's buffers, rects and shadows — the body,
 * a picture over it, a rect behind it, a node in a nested subtree, a shadow —
 * and every one of them has to come out as if the compositor had bound it by
 * hand. That is what the first half checks, by building the same scene twice,
 * once through the helper and once node by node, and requiring the same
 * picture at rest and in the middle of a throw.
 *
 * The second half is the state the helper keeps on the tree: a node that
 * leaves the subtree between two calls (a subsurface that is hidden, a frame
 * that is rebuilt) is handed back by the next call — it renders as its box
 * again while the rest still bends — and a NULL model unbinds everything the
 * tree ever bound, which renders the scene as it was before the model was
 * laid over it.
 *
 * The damage half renders one frame from the scene's own damage after a step
 * plus wlr_scene_tree_warp_refresh(), then the same state whole: the two have
 * to be the same picture, which is what fails when the walk bound a node but
 * the refresh missed it.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drm_fourcc.h>
#include <pixman.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/pass.h>
#include <wlr/types/fx/warp.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>

#include "render_fixture.h"

#define SIZE 256

// The tree sits here on the backdrop; its own coordinates are the space its
// children are placed in
#define TX 32
#define TY 32

// The body the model is laid over, in the tree's coordinates
#define BX 16
#define BY 16
#define BODY 96

// A picture over the body's top edge, outside its box: the warp_at case
#define TITLE_H 8

// A rect behind the body, grown by the frame it stands for
#define FRAME_GROW 3

#define BASE_R 25
#define BASE_G 40
#define BASE_B 90

static bool checks_ok = true;

static void expect(const char *what, bool ok) {
	if (!ok) {
		fprintf(stderr, "warp tree: %s\n", what);
		checks_ok = false;
	}
}

/* How many pixels the two frames differ in, and where the first one is */
static int difference_words(const uint32_t *a, const uint32_t *b, int *x,
		int *y) {
	int count = 0;
	*x = -1;
	*y = -1;
	for (int j = 0; j < SIZE; j++) {
		for (int i = 0; i < SIZE; i++) {
			if (render_frame_pixel(a, SIZE, i, j) !=
					render_frame_pixel(b, SIZE, i, j)) {
				count++;
				if (*x < 0) {
					*x = i;
					*y = j;
				}
			}
		}
	}
	return count;
}

static bool is_body(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_red(px) > 200 && render_frame_green(px) > 200 &&
		render_frame_blue(px) > 200;
}

static bool is_frame_rect(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_red(px) > 200 && render_frame_green(px) < 60 &&
		render_frame_blue(px) < 60;
}

static bool is_title(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_red(px) < 80 && render_frame_green(px) > 80 &&
		render_frame_green(px) < 160 && render_frame_blue(px) > 200;
}

static bool is_inner(const uint32_t *frame, int x, int y) {
	uint32_t px = render_frame_pixel(frame, SIZE, x, y);
	return render_frame_red(px) > 150 && render_frame_green(px) < 100 &&
		render_frame_blue(px) > 150;
}

/* One solid ARGB buffer of w x h, drawn through a pass of the fixture's. */
static struct wlr_buffer *make_solid(struct render_fixture *fx, int w, int h,
		float r, float g, float b) {
	const struct wlr_drm_format_set *formats = wlr_renderer_get_texture_formats(
		fx->renderer, fx->renderer->render_buffer_caps);
	const struct wlr_drm_format *format =
		wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
	assert(format != NULL);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(fx->allocator,
		w, h, format);
	assert(buffer != NULL);

	struct wlr_render_pass *pass =
		wlr_renderer_begin_buffer_pass(fx->renderer, buffer, NULL);
	assert(pass != NULL);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, w, h},
		.color = {r, g, b, 1.0f},
	});
	assert(wlr_render_pass_submit(pass));
	return buffer;
}

/* The scene the test watches: a tree with a rect behind the body, the body, a
 * picture over its top edge, a node in a nested subtree, and a shadow. Bound
 * through the helper, or node by node the way a compositor did before it. */
struct scene_state {
	bool manual;
	struct render_fixture fx;
	struct wlr_scene_tree *tree;
	struct wlr_scene_rect *frame;
	struct wlr_scene_buffer *body, *title;
	struct wlr_scene_tree *nested;
	struct wlr_scene_buffer *nested_body;
	struct wlr_scene_shadow *shadow;
	struct wlr_fx_warp *model;
	struct wlr_buffer *body_buffer, *title_buffer, *nested_buffer;
};

static bool scene_state_init(struct scene_state *s, bool manual) {
	s->manual = manual;
	if (!render_fixture_init(&s->fx, SIZE, SIZE)) {
		return false;
	}
	s->tree = wlr_scene_tree_create(&s->fx.scene->tree);
	assert(s->tree != NULL);
	wlr_scene_node_set_position(&s->tree->node, TX, TY);

	// A shadow under everything, the way a window's shadow sits under it: a
	// node created after the body would be drawn on top of it and tint the
	// whole scene
	s->shadow = wlr_scene_shadow_create(s->tree, BODY + 2 * FRAME_GROW + 8,
		BODY + 2 * FRAME_GROW + 8, 0, 4.0f,
		(float[4]){0.0f, 0.2f, 0.0f, 0.6f});
	wlr_scene_node_set_position(&s->shadow->node,
		BX - FRAME_GROW - 4, BY - FRAME_GROW - 4);

	// The rect behind the body: the frame the window wears, grown by FRAME_GROW
	s->frame = wlr_scene_rect_create(s->tree, BODY + 2 * FRAME_GROW,
		BODY + 2 * FRAME_GROW, (float[4]){1.0f, 0.0f, 0.0f, 1.0f});
	wlr_scene_node_set_position(&s->frame->node, BX - FRAME_GROW,
		BY - FRAME_GROW);

	// The body the model is laid over
	s->body_buffer = make_solid(&s->fx, BODY, BODY, 1.0f, 1.0f, 1.0f);
	s->body = wlr_scene_buffer_create(s->tree, s->body_buffer);
	wlr_scene_node_set_position(&s->body->node, BX, BY);

	// A picture over the body's top edge, outside its box
	s->title_buffer = make_solid(&s->fx, BODY, TITLE_H, 0.0f, 0.5f, 1.0f);
	s->title = wlr_scene_buffer_create(s->tree, s->title_buffer);
	wlr_scene_node_set_position(&s->title->node, BX, BY - TITLE_H);

	// A nested subtree with its own buffer, the way a subsurface hangs under
	// the toplevel's tree
	s->nested = wlr_scene_tree_create(s->tree);
	assert(s->nested != NULL);
	wlr_scene_node_set_position(&s->nested->node, 0, 0);
	s->nested_buffer = make_solid(&s->fx, 24, 24, 0.7f, 0.0f, 0.7f);
	s->nested_body = wlr_scene_buffer_create(s->nested, s->nested_buffer);
	wlr_scene_node_set_position(&s->nested_body->node, BX + 32, BY + 32);

	// The model is the body's box, grabbed in the middle
	s->model = wlr_fx_warp_create(0, 0, BODY, BODY);
	assert(s->model != NULL);
	wlr_fx_warp_grab(s->model, BODY / 2.0, BODY / 2.0);

	if (manual) {
		// The way a compositor bound them before the helper: the body through
		// the whole model, every other node at its place in the model's space
		wlr_scene_buffer_set_warp(s->body, s->model);
		wlr_scene_buffer_set_warp_at(s->title, s->model, 0, -TITLE_H);
		wlr_scene_buffer_set_warp_at(s->nested_body, s->model, 32, 32);
		wlr_scene_rect_set_warp(s->frame, s->model, -FRAME_GROW, -FRAME_GROW);
		wlr_scene_shadow_set_warp(s->shadow, s->model,
			-FRAME_GROW - 4, -FRAME_GROW - 4);
	} else {
		wlr_scene_tree_set_warp(s->tree, s->model, BX, BY);
	}
	return true;
}

static void scene_state_fini(struct scene_state *s) {
	wlr_fx_warp_destroy(s->model);
	wlr_buffer_drop(s->body_buffer);
	wlr_buffer_drop(s->title_buffer);
	wlr_buffer_drop(s->nested_buffer);
	render_fixture_fini(&s->fx);
}

/* Throw the middle sideways, in the steps a compositor takes: the model moves,
 * the tree is refreshed, the frame is drawn from the scene's own damage. */
static void throw_steps(struct scene_state *s, int steps) {
	wlr_fx_warp_move(s->model, BODY / 2.0 + 12, BODY / 2.0 - 6);
	for (int i = 0; i < steps; i++) {
		wlr_fx_warp_step(s->model, 16);
		// The compositor's own walk: the helper's tree is refreshed in one
		// call; the hand-bound nodes are refreshed each by name, which is
		// what the helper has to spare it
		if (s->manual) {
			wlr_scene_buffer_warp_refresh(s->body);
			wlr_scene_buffer_warp_refresh(s->title);
			wlr_scene_buffer_warp_refresh(s->nested_body);
			wlr_scene_rect_warp_refresh(s->frame);
			wlr_scene_shadow_warp_refresh(s->shadow);
		} else {
			wlr_scene_tree_warp_refresh(s->tree);
		}
		pixman_region32_t damage;
		pixman_region32_init(&damage);
		assert(render_fixture_frame_damage(&s->fx, &damage));
		pixman_region32_fini(&damage);
	}
}

/* Where a run of `is_*` pixels ending at x ends on its left side */
static int run_left(const uint32_t *frame, int x, int y,
		bool (*is)(const uint32_t *, int, int)) {
	while (x > 0 && is(frame, x - 1, y)) {
		x--;
	}
	return x;
}

int main(int argc, char *argv[]) {
	(void)argc;
	(void)argv;

	/* The helper's picture and the hand-bound one have to be the same, at
	 * rest and in the middle of a throw. */
	struct scene_state helper, hand;
	if (!scene_state_init(&helper, false) || !scene_state_init(&hand, true)) {
		fprintf(stderr, "warp tree: no fixture\n");
		return 1;
	}

	// At rest the grid is straight: both scenes render the boxes. The helper's
	// rest picture is kept for the last check, the one after the unbind
	uint32_t *rest_helper = render_fixture_frame(&helper.fx);
	uint32_t *rest_hand = render_fixture_frame(&hand.fx);
	expect("no rest frame (helper)", rest_helper != NULL);
	expect("no rest frame (hand-bound)", rest_hand != NULL);
	if (rest_helper != NULL && rest_hand != NULL) {
		int x = -1, y = -1;
		expect("the helper's rest picture is the hand-bound one",
			difference_words(rest_helper, rest_hand, &x, &y) == 0);
	}

	// The same throw, the same steps, on both
	throw_steps(&helper, 4);
	throw_steps(&hand, 4);

	uint32_t *mid_helper = render_fixture_frame(&helper.fx);
	uint32_t *mid_hand = render_fixture_frame(&hand.fx);
	expect("no mid-throw frame (helper)", mid_helper != NULL);
	expect("no mid-throw frame (hand-bound)", mid_hand != NULL);
	if (mid_helper != NULL && mid_hand != NULL) {
		int x = -1, y = -1;
		int diff = difference_words(mid_helper, mid_hand, &x, &y);
		expect("the helper's mid-throw picture is the hand-bound one",
			diff == 0);
		if (diff > 0) {
			fprintf(stderr, "warp tree: first differing pixel at %d,%d\n",
				x, y);
		}
	}
	free(mid_hand);

	/* What the shared picture shows, in words a failure can be read from: the
	 * body's edge has moved into the backdrop, the rect behind it moved with
	 * it, the picture over the edge follows the same field, and the nested
	 * node moved with the mesh. */
	if (mid_helper != NULL) {
		// The pointer took the middle to the right, so the body's left edge
		// at the middle row is right of its rest place
		int y = TY + BY + BODY / 2;
		int body_left = run_left(mid_helper, TX + BX + 20, y, is_body);
		expect("the throw moved the body's edge at all",
			body_left > TX + BX);
		// The rect behind the body bent through the same field: the pixels
		// immediately left of the body's edge are still the rect's, with no
		// backdrop gap between them
		expect("the rect behind the body moved with it",
			is_frame_rect(mid_helper, body_left - 1, y) &&
			is_frame_rect(mid_helper, body_left - 2, y));
		// The picture over the top edge is drawn through the field of its
		// place: its band at the middle row sits against the body's bent edge
		int ty = TY + BY - TITLE_H / 2;
		int title_left = run_left(mid_helper, TX + BX + BODY / 2, ty, is_title);
		expect("the picture over the edge follows the same field",
			title_left > TX + BX);
		// The nested subtree's node is drawn through its own place in the
		// field: its right edge is right of its rest place, tearing nothing
		int iy = TY + BY + 32 + 12;
		int inner_right = TX + BX + 32 + 16;
		while (inner_right < SIZE - 1 &&
				is_inner(mid_helper, inner_right, iy)) {
			inner_right++;
		}
		expect("the nested node moved with the field",
			inner_right > TX + BX + 32 + 24);
	}
	free(mid_helper);

	/* The damage half: after a step and the tree's refresh, the frame the
	 * scene's own damage asks for is the whole picture — the walk bound the
	 * node and the refresh damaged it, for every kind there is. */
	wlr_fx_warp_move(helper.model, BODY / 2.0 + 20, BODY / 2.0 + 8);
	wlr_fx_warp_step(helper.model, 16);
	wlr_scene_tree_warp_refresh(helper.tree);
	pixman_region32_t damage;
	pixman_region32_init(&damage);
	assert(render_fixture_frame_damage(&helper.fx, &damage));
	pixman_region32_fini(&damage);
	uint32_t *partial = render_fixture_read(&helper.fx);
	wlr_damage_ring_add_whole(&helper.fx.scene_output->damage_ring);
	pixman_region32_init(&damage);
	assert(render_fixture_frame_damage(&helper.fx, &damage));
	pixman_region32_fini(&damage);
	uint32_t *whole = render_fixture_read(&helper.fx);
	expect("no partial readback", partial != NULL);
	expect("no whole readback", whole != NULL);
	if (partial != NULL && whole != NULL) {
		int x = -1, y = -1;
		expect("the damage asked for the whole of what the tree drew",
			difference_words(partial, whole, &x, &y) == 0);
	}
	free(partial);
	free(whole);

	/* A node that left the subtree is handed back by the next call: the
	 * picture over the edge goes back to its box while the rest still bends. */
	wlr_scene_node_reparent(&helper.title->node, &helper.fx.scene->tree);
	// Far enough that the bending body cannot reach it: what the check reads
	// is the node's own paint, not an overlap
	wlr_scene_node_set_position(&helper.title->node, SIZE - BODY - 8, 16);
	// The next frame's bind: the walk does not reach the node that left, so
	// this is the call that hands it back
	wlr_scene_tree_set_warp(helper.tree, helper.model, BX, BY);
	wlr_fx_warp_move(helper.model, BODY / 2.0 - 10, BODY / 2.0 + 4);
	wlr_fx_warp_step(helper.model, 16);
	wlr_scene_tree_warp_refresh(helper.tree);
	pixman_region32_init(&damage);
	assert(render_fixture_frame_damage(&helper.fx, &damage));
	pixman_region32_fini(&damage);
	uint32_t *after = render_fixture_frame(&helper.fx);
	expect("no frame after the handback", after != NULL);
	if (after != NULL && getenv("WARP_TREE_DUMP") != NULL) {
		FILE *out = fopen("/tmp/after.ppm", "wb");
		fprintf(out, "P6\n%d %d\n255\n", SIZE, SIZE);
		for (int j = 0; j < SIZE; j++) {
			for (int i = 0; i < SIZE; i++) {
				uint32_t px = render_frame_pixel(after, SIZE, i, j);
				fputc(render_frame_red(px), out);
				fputc(render_frame_green(px), out);
				fputc(render_frame_blue(px), out);
			}
		}
		fclose(out);
	}
	if (after != NULL) {
		// The body still bends: its edge is off its rest place
		int y = TY + BY + BODY / 2;
		int body_left = run_left(after, TX + BX + BODY / 2, y, is_body);
		expect("the rest of the tree still bends after the handback",
			body_left != TX + BX);
		// The picture that left is its box again: its band is straight at the
		// place it was put, unbent by the model it kept
		int ty = 16 + TITLE_H / 2;
		int title_left = run_left(after, SIZE - 16, ty, is_title);
		expect("the node that left the tree renders as its box again",
			title_left == SIZE - BODY - 8);
	}
	free(after);

	/* A NULL model unbinds everything the tree ever bound: the whole scene is
	 * the picture it was before the model was laid over it, shadow and all.
	 * The node that left goes back to its rest place first, so the picture is
	 * comparable with the rest one. */
	wlr_scene_node_set_position(&helper.title->node, TX + BX, TY + BY - TITLE_H);
	wlr_scene_tree_set_warp(helper.tree, NULL, 0, 0);
	uint32_t *plain = render_fixture_frame(&helper.fx);
	expect("no frame after the unbind", plain != NULL);
	if (plain != NULL && rest_helper != NULL) {
		int x = -1, y = -1;
		expect("a NULL model renders the scene as it was",
			difference_words(plain, rest_helper, &x, &y) == 0);
	}
	free(plain);
	free(rest_helper);
	free(rest_hand);

	scene_state_fini(&helper);
	scene_state_fini(&hand);

	if (!checks_ok) {
		return 1;
	}
	printf("warp tree: ok\n");
	return 0;
}
