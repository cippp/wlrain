/*
 * Effect programs and slots against a real GLES2 context, on the render
 * fixture. The assertions are about what the code does, not that it exists:
 *
 * - the kind's entry point is what main() calls, so a source for another kind
 *   does not link and a broken source is rejected instead of half-used;
 * - a uniform the source reads resolves, one it does not shrinks away;
 * - slot state lives in the node's addons, so the compositor keeps node->data,
 *   and destroying the node frees the slots (leak check catches a regression).
 *
 * Runs wherever the fixture runs (llvmpipe by default). Skipped, not failed, on a
 * renderer that is not GLES2 — there is no Vulkan implementation to test.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <wlr/render/fx_effect.h>
#include <wlr/render/interface.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_scene.h>

#include "render/egl.h"
#include "render_fixture.h"
#include "types/wlr_scene.h"

static const char *source_reads_progress =
	"vec4 window(vec2 uv) {\n"
	"  return vec4(umbriel_progress, uv.x, uv.y, 1.0);\n"
	"}\n";

static const char *source_samples =
	"vec4 window(vec2 uv) {\n"
	"  return umbriel_sample(uv);\n"
	"}\n";

static const char *source_broken =
	"vec4 window(vec2 uv) {\n"
	"  return vec4(1.0\n"
	"}\n";

/* Valid GLSL, but for another kind: window's wrapper has no animation() call to
 * satisfy, so the fragment shader never defines main(). */
static const char *source_magenta =
	"vec4 window(vec2 uv) {\n"
	"  return vec4(1.0, 0.0, 1.0, 1.0);\n"
	"}\n";

static const char *source_wrong_kind =
	"vec4 animation(vec2 uv) {\n"
	"  return vec4(1.0);\n"
	"}\n";

static bool box_is(const struct wlr_box *box, int x, int y, int width, int height) {
	return box->x == x && box->y == y && box->width == width &&
		box->height == height;
}

/* A slot can draw past the node's box, and the scene has to cover that: the
 * node's extents grow with `expand`, and a frame after the slot is added or
 * removed asks for the grown area, not only for the box. */
static bool test_animation_expand(struct render_fixture *fx,
		struct wlr_fx_effect_shader *shader) {
	struct wlr_scene_rect *rect = wlr_scene_rect_create(&fx->scene->tree,
		16, 16, (const float[4]){0.0f, 1.0f, 0.0f, 1.0f});
	assert(rect != NULL);
	wlr_scene_node_set_position(&rect->node, 20, 20);

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	// Consume the damage of the setup, so the next frame's is the change.
	assert(render_fixture_frame_damage(fx, &damage));

	bool ok = true;
	struct wlr_box extents;
	assert(scene_node_get_extents(&rect->node, &extents));
	if (!box_is(&extents, 20, 20, 16, 16)) {
		fprintf(stderr, "fx_effect: the node's extents are %dx%d+%d+%d without "
			"a slot\n", extents.width, extents.height, extents.x, extents.y);
		ok = false;
	}

	struct fx_animation_parameters parameters = {0};
	parameters.expand = 6;
	wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOW, shader, &parameters);

	extents = (struct wlr_box){0};
	if (!scene_node_get_extents(&rect->node, &extents) ||
			!box_is(&extents, 14, 14, 28, 28)) {
		fprintf(stderr, "fx_effect: a slot with expand 6 did not grow the "
			"extents (%dx%d+%d+%d, expected 28x28+14+14)\n",
			extents.width, extents.height, extents.x, extents.y);
		ok = false;
	}

	if (!render_fixture_frame_damage(fx, &damage)) {
		fprintf(stderr, "fx_effect: the frame did not commit\n");
		return false;
	}
	// 14,14 is outside the node's box and inside what the effect may draw.
	if (!pixman_region32_contains_point(&damage, 15, 15, NULL) ||
			!pixman_region32_contains_point(&damage, 41, 41, NULL)) {
		fprintf(stderr, "fx_effect: adding the slot did not damage the grown "
			"area\n");
		ok = false;
	}

	// And taking it out again has to repaint what it drew out there.
	wlr_scene_node_clear_animations(&rect->node);
	extents = (struct wlr_box){0};
	if (!scene_node_get_extents(&rect->node, &extents) ||
			!box_is(&extents, 20, 20, 16, 16)) {
		fprintf(stderr, "fx_effect: the extents did not shrink back (%dx%d+%d+%d)\n",
			extents.width, extents.height, extents.x, extents.y);
		ok = false;
	}
	if (!render_fixture_frame_damage(fx, &damage)) {
		fprintf(stderr, "fx_effect: the frame did not commit\n");
		return false;
	}
	if (!pixman_region32_contains_point(&damage, 15, 15, NULL)) {
		fprintf(stderr, "fx_effect: removing the slot left the grown area "
			"undamaged\n");
		ok = false;
	}

	pixman_region32_fini(&damage);
	wlr_scene_node_destroy(&rect->node);
	return ok;
}

/* A slot is only state; the scene is what draws it, inside the pass it builds
 * and submits. The compositor cannot: the pass does not outlive the commit. This
 * program ignores the frame and paints magenta, so the assertion is about the
 * slots being drawn at all, and about the box they are drawn over (a tree
 * reports the bounding box of its children). */
/* The built-in fades: the node asks for one by name and the renderer owns the
 * program, so a compositor does not need a shader of its own. Three states have
 * to be told apart — progress 0 (the node is black), progress 1 (the slot is
 * gone and the node is itself) and half way (its colour halved) — because the
 * point of the built-in is that the frame at 1 is the frame without one. */
static bool test_scene_draws_builtin_fade(struct render_fixture *fx) {
	struct wlr_scene_tree *tree = wlr_scene_tree_create(&fx->scene->tree);
	assert(tree != NULL);
	struct wlr_scene_rect *rect = wlr_scene_rect_create(tree, 16, 16,
		(const float[4]){0.0f, 1.0f, 0.0f, 1.0f});
	assert(rect != NULL);
	wlr_scene_node_set_position(&tree->node, 24, 24);

	bool ok = true;
	uint32_t *frame = render_fixture_frame(fx);
	if (frame == NULL) {
		fprintf(stderr, "fx_effect: the frame did not render\n");
		return false;
	}
	const uint32_t plain = render_frame_pixel(frame, fx->width, 30, 30);
	const uint32_t corner = render_frame_pixel(frame, fx->width, 2, 2);
	free(frame);

	wlr_scene_node_set_animation_fade(&tree->node,
		WLR_SCENE_ANIMATION_FADE_IN, 0.0f);
	frame = render_fixture_frame(fx);
	if (frame == NULL) {
		fprintf(stderr, "fx_effect: the frame at progress 0 did not render\n");
		return false;
	}
	const uint32_t start = render_frame_pixel(frame, fx->width, 30, 30);
	free(frame);
	if (render_frame_red(start) != 0 || render_frame_green(start) != 0 ||
			render_frame_blue(start) != 0) {
		fprintf(stderr, "fx_effect: the fade at 0 drew #%06x, expected black\n",
			start);
		ok = false;
	}

	wlr_scene_node_set_animation_fade(&tree->node,
		WLR_SCENE_ANIMATION_FADE_IN, 0.5f);
	frame = render_fixture_frame(fx);
	if (frame == NULL) {
		fprintf(stderr, "fx_effect: the frame at progress 0.5 did not render\n");
		return false;
	}
	const uint32_t half = render_frame_pixel(frame, fx->width, 30, 30);
	const uint32_t half_corner = render_frame_pixel(frame, fx->width, 2, 2);
	free(frame);
	if (half == plain || half == start) {
		fprintf(stderr, "fx_effect: the fade at 0.5 drew #%06x, which is not "
			"between black and the node\n", half);
		ok = false;
	} else if (render_frame_red(half) != 0 ||
			render_frame_green(half) < 120 || render_frame_green(half) > 135 ||
			render_frame_blue(half) != 0) {
		fprintf(stderr, "fx_effect: the fade at 0.5 drew #%06x, not half of "
			"#%06x\n", half, plain);
		ok = false;
	}
	if (half_corner != corner) {
		fprintf(stderr, "fx_effect: the fade drew outside its box\n");
		ok = false;
	}

	// At 1 there is no slot left: the node is drawn as it is, and a caller does
	// not have to remember to take anything off.
	wlr_scene_node_set_animation_fade(&tree->node,
		WLR_SCENE_ANIMATION_FADE_IN, 1.0f);
	struct fx_slot slots[FX_ANIMATION_SLOTS];
	if (wlr_scene_node_animation_slots(&tree->node, slots,
			FX_ANIMATION_SLOTS) != 0) {
		fprintf(stderr, "fx_effect: the fade at 1 left its slot behind\n");
		ok = false;
	}
	frame = render_fixture_frame(fx);
	if (frame == NULL) {
		fprintf(stderr, "fx_effect: the frame at progress 1 did not render\n");
		return false;
	}
	const uint32_t end = render_frame_pixel(frame, fx->width, 30, 30);
	free(frame);
	if (end != plain) {
		fprintf(stderr, "fx_effect: the frame at 1 is #%06x, the node without "
			"a fade is #%06x\n", end, plain);
		ok = false;
	}

	wlr_scene_node_destroy(&tree->node);
	return ok;
}

/* The first row of the frame that is blue, which is where the boundary between
 * the two rects is drawn. */
static bool first_blue_row(struct render_fixture *fx, int *row) {
	uint32_t *frame = render_fixture_frame(fx);
	if (frame == NULL) {
		return false;
	}
	bool found = false;
	for (int y = 0; y < fx->height; y++) {
		uint32_t pixel = render_frame_pixel(frame, fx->width, 10, y);
		if (render_frame_blue(pixel) > 200 && render_frame_red(pixel) < 60) {
			*row = y;
			found = true;
			break;
		}
	}
	free(frame);
	return found;
}

/* The move transition: the node's frame is squashed around its centre while the
 * node travels, so a feature away from the centre is drawn further out at the
 * middle of the transition. The boundary between the two rects is a quarter of
 * the way down; at the middle of the squash it has to move down by a pixel and
 * at both ends the node is drawn as it is. */
static bool test_scene_draws_squash(struct render_fixture *fx) {
	struct wlr_scene_tree *tree = wlr_scene_tree_create(&fx->scene->tree);
	assert(tree != NULL);
	struct wlr_scene_rect *top = wlr_scene_rect_create(tree, fx->width,
		fx->height / 4, (const float[4]){0.0f, 1.0f, 0.0f, 1.0f});
	assert(top != NULL);
	struct wlr_scene_rect *bottom = wlr_scene_rect_create(tree, fx->width,
		fx->height - fx->height / 4, (const float[4]){0.0f, 0.0f, 1.0f, 1.0f});
	assert(bottom != NULL);
	wlr_scene_node_set_position(&bottom->node, 0, fx->height / 4);

	bool ok = true;
	int plain = 0, start = 0, middle = 0, end = 0;
	if (!first_blue_row(fx, &plain)) {
		fprintf(stderr, "fx_effect: the two rects did not render\n");
		wlr_scene_node_destroy(&tree->node);
		return false;
	}
	if (plain != fx->height / 4) {
		fprintf(stderr, "fx_effect: the boundary is at row %d, not %d\n",
			plain, fx->height / 4);
		ok = false;
	}

	wlr_scene_node_set_animation_move(&tree->node, 0.0f);
	if (!first_blue_row(fx, &start)) {
		fprintf(stderr, "fx_effect: the frame at progress 0 did not render\n");
		wlr_scene_node_destroy(&tree->node);
		return false;
	}
	if (start != plain) {
		fprintf(stderr, "fx_effect: the squash at 0 moved the boundary to "
			"row %d, expected %d\n", start, plain);
		ok = false;
	}

	wlr_scene_node_set_animation_move(&tree->node, 0.5f);
	if (!first_blue_row(fx, &middle)) {
		fprintf(stderr, "fx_effect: the frame at progress 0.5 did not "
			"render\n");
		wlr_scene_node_destroy(&tree->node);
		return false;
	}
	/* 4.5% of a 64 pixel box is 2.88 pixels at the box's edge, and the
	 * boundary a quarter of the way down sits at 0.26125 of the height: one
	 * pixel lower than where it is without the squash */
	if (middle != plain + 1) {
		fprintf(stderr, "fx_effect: the squash at 0.5 drew the boundary at "
			"row %d, expected %d\n", middle, plain + 1);
		ok = false;
	}

	wlr_scene_node_set_animation_move(&tree->node, 1.0f);
	struct fx_slot slots[FX_ANIMATION_SLOTS];
	if (wlr_scene_node_animation_slots(&tree->node, slots,
			FX_ANIMATION_SLOTS) != 0) {
		fprintf(stderr, "fx_effect: the squash at 1 left its slot behind\n");
		ok = false;
	}
	if (!first_blue_row(fx, &end)) {
		fprintf(stderr, "fx_effect: the frame at progress 1 did not render\n");
		wlr_scene_node_destroy(&tree->node);
		return false;
	}
	if (end != plain) {
		fprintf(stderr, "fx_effect: the frame at 1 has the boundary at row "
			"%d, the node without a squash at %d\n", end, plain);
		ok = false;
	}

	wlr_scene_node_destroy(&tree->node);
	return ok;
}

/* A workspace switch through black: the tree that leaves darkens to nothing at
 * the middle of the transition and the one that arrives comes back out of it, so
 * both ends are the frame the node has without the effect. */
static bool test_scene_draws_fade_through(struct render_fixture *fx) {
	struct wlr_scene_tree *tree = wlr_scene_tree_create(&fx->scene->tree);
	assert(tree != NULL);
	struct wlr_scene_rect *rect = wlr_scene_rect_create(tree, 16, 16,
		(const float[4]){0.0f, 1.0f, 0.0f, 1.0f});
	assert(rect != NULL);
	wlr_scene_node_set_position(&tree->node, 24, 24);

	bool ok = true;
	uint32_t *frame = render_fixture_frame(fx);
	if (frame == NULL) {
		fprintf(stderr, "fx_effect: the frame did not render\n");
		return false;
	}
	const uint32_t plain = render_frame_pixel(frame, fx->width, 30, 30);
	free(frame);

	const float progresses[] = {0.0f, 0.25f, 0.5f, 0.75f};
	const uint32_t expected_green[] = {255, 127, 0, 127};
	for (size_t i = 0; i < 4; i++) {
		wlr_scene_node_set_animation_fade(&tree->node,
			WLR_SCENE_ANIMATION_FADE_THROUGH, progresses[i]);
		frame = render_fixture_frame(fx);
		if (frame == NULL) {
			fprintf(stderr, "fx_effect: the frame at progress %g did not "
				"render\n", (double)progresses[i]);
			wlr_scene_node_destroy(&tree->node);
			return false;
		}
		const uint32_t drawn = render_frame_pixel(frame, fx->width, 30, 30);
		free(frame);
		const uint32_t green = render_frame_green(drawn);
		if (render_frame_red(drawn) != 0 || render_frame_blue(drawn) != 0 ||
				green + 2 < expected_green[i] ||
				green > expected_green[i] + 2) {
			fprintf(stderr, "fx_effect: the fade through at %g drew "
				"#%06x, expected green %u (the node is #%06x)\n",
				(double)progresses[i], drawn, expected_green[i], plain);
			ok = false;
		}
	}

	wlr_scene_node_set_animation_fade(&tree->node,
		WLR_SCENE_ANIMATION_FADE_THROUGH, 1.0f);
	struct fx_slot slots[FX_ANIMATION_SLOTS];
	if (wlr_scene_node_animation_slots(&tree->node, slots,
			FX_ANIMATION_SLOTS) != 0) {
		fprintf(stderr, "fx_effect: the fade through at 1 left its slot "
			"behind\n");
		ok = false;
	}
	frame = render_fixture_frame(fx);
	if (frame == NULL) {
		fprintf(stderr, "fx_effect: the frame at progress 1 did not render\n");
		wlr_scene_node_destroy(&tree->node);
		return false;
	}
	const uint32_t end = render_frame_pixel(frame, fx->width, 30, 30);
	free(frame);
	if (end != plain) {
		fprintf(stderr, "fx_effect: the frame at 1 is #%06x, the node "
			"without a fade is #%06x\n", end, plain);
		ok = false;
	}

	wlr_scene_node_destroy(&tree->node);
	return ok;
}

static bool test_scene_draws_animation(struct render_fixture *fx,
		struct wlr_fx_effect_shader *shader) {
	struct wlr_scene_tree *tree = wlr_scene_tree_create(&fx->scene->tree);
	assert(tree != NULL);
	struct wlr_scene_rect *rect = wlr_scene_rect_create(tree, 16, 16,
		(const float[4]){0.0f, 1.0f, 0.0f, 1.0f});
	assert(rect != NULL);
	wlr_scene_node_set_position(&tree->node, 24, 24);

	bool ok = true;
	uint32_t *frame = render_fixture_frame(fx);
	if (frame == NULL) {
		fprintf(stderr, "fx_effect: the frame did not render\n");
		return false;
	}
	const uint32_t plain = render_frame_pixel(frame, fx->width, 30, 30);
	const uint32_t corner = render_frame_pixel(frame, fx->width, 2, 2);
	free(frame);

	struct fx_animation_parameters parameters = {0};
	wlr_scene_node_set_animation(&tree->node, FX_SLOT_WINDOW, shader, &parameters);

	frame = render_fixture_frame(fx);
	if (frame == NULL) {
		fprintf(stderr, "fx_effect: the frame with a slot did not render\n");
		return false;
	}
	const uint32_t drawn = render_frame_pixel(frame, fx->width, 30, 30);
	const uint32_t corner_drawn = render_frame_pixel(frame, fx->width, 2, 2);
	free(frame);

	if (drawn == plain) {
		fprintf(stderr, "fx_effect: the slot was not drawn over its box\n");
		ok = false;
	} else if (render_frame_red(drawn) != 255 || render_frame_green(drawn) != 0 ||
			render_frame_blue(drawn) != 255) {
		fprintf(stderr, "fx_effect: the slot drew #%06x, not the shader's "
			"colour\n", drawn);
		ok = false;
	}
	if (corner_drawn != corner) {
		fprintf(stderr, "fx_effect: the slot drew outside its box\n");
		ok = false;
	}

	// Removing it has to bring the node back: the same frame as before.
	wlr_scene_node_clear_animations(&tree->node);
	frame = render_fixture_frame(fx);
	if (frame == NULL) {
		fprintf(stderr, "fx_effect: the frame after the slot did not render\n");
		return false;
	}
	const uint32_t after = render_frame_pixel(frame, fx->width, 30, 30);
	free(frame);
	if (after != plain) {
		fprintf(stderr, "fx_effect: the slot's box is still #%06x after being "
			"removed, expected #%06x\n", after, plain);
		ok = false;
	}

	wlr_scene_node_destroy(&tree->node);
	return ok;
}

int main(void) {
	struct render_fixture fx;
	if (!render_fixture_init(&fx, 64, 64)) {
		fprintf(stderr, "fx_effect: no renderer available\n");
		return 77;
	}
	if (!wlr_renderer_is_gles2(fx.renderer)) {
		fprintf(stderr, "fx_effect: skipped, the renderer is not GLES2\n");
		render_fixture_fini(&fx);
		return 77;
	}
	assert(wlr_fx_get_renderer(fx.renderer) != NULL);

	// Compiling needs the renderer's context current, and nothing else is
	// drawing at this point.
	struct wlr_egl *egl = wlr_gles2_renderer_get_egl(fx.renderer);
	assert(egl != NULL);
	assert(wlr_egl_make_current(egl, NULL));

	struct wlr_fx_effect_shader *shader = wlr_fx_effect_shader_create(
		fx.renderer, FX_EFFECT_WINDOW, source_reads_progress, "fixture: progress");
	assert(shader != NULL);
	assert(wlr_fx_effect_shader_kind(shader) == FX_EFFECT_WINDOW);
	assert(wlr_fx_effect_shader_get_program(shader) != 0);
	// The wrapper's interface is reachable from the source...
	assert(wlr_fx_effect_shader_reads(shader, "umbriel_progress"));
	// ...and a uniform the source does not read is not in the program, so the
	// lookup has to say so rather than report the declaration.
	assert(!wlr_fx_effect_shader_reads(shader, "umbriel_scale"));

	struct wlr_fx_effect_shader *sampler = wlr_fx_effect_shader_create(
		fx.renderer, FX_EFFECT_WINDOW, source_samples, "fixture: sample");
	assert(sampler != NULL);
	assert(wlr_fx_effect_shader_reads(sampler, "umbriel_sample_tex"));
	wlr_fx_effect_shader_unref(sampler);

	assert(wlr_fx_effect_shader_create(fx.renderer, FX_EFFECT_WINDOW,
		source_broken, "fixture: broken") == NULL);
	assert(wlr_fx_effect_shader_create(fx.renderer, FX_EFFECT_BORDER,
		source_wrong_kind, "fixture: wrong kind") == NULL);

	// A second reference keeps the program alive after the first is dropped;
	// the shader is freed with the last one.
	assert(wlr_fx_effect_shader_ref(shader) == shader);
	wlr_fx_effect_shader_unref(shader);
	assert(wlr_fx_effect_shader_reads(shader, "umbriel_progress"));

	struct wlr_scene_rect *rect = wlr_scene_rect_create(&fx.scene->tree,
		16, 16, (const float[4]){1.0f, 0.0f, 0.0f, 1.0f});
	assert(rect != NULL);

	// The compositor's own pointer: the slot registry must not touch it.
	void *const compositor_data = (void *)(uintptr_t)0x5ce7e;
	rect->node.data = compositor_data;

	struct fx_animation_parameters parameters = {0};
	parameters.expand = 7;
	wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOW, shader, &parameters);

	assert(rect->node.data == compositor_data);
	struct fx_effect_requirements requirements =
		wlr_scene_node_effect_requirements(&rect->node);
	assert(requirements.persistent);
	assert(requirements.in_place);
	assert(wlr_scene_node_animation_expand(&rect->node) == 7);

	// A transient slot on the same node: the node as a whole is now required to
	// be both, and expand is the largest of the two.
	parameters.expand = 2;
	wlr_scene_node_set_animation(&rect->node, FX_SLOT_DRAG, shader, &parameters);
	assert(wlr_scene_node_animation_expand(&rect->node) == 7);

	struct wlr_scene_rect *transient = wlr_scene_rect_create(&fx.scene->tree,
		8, 8, (const float[4]){0.0f, 1.0f, 0.0f, 1.0f});
	assert(transient != NULL);
	wlr_scene_node_set_animation(&transient->node, FX_SLOT_DRAG, shader, &parameters);
	requirements = wlr_scene_node_effect_requirements(&transient->node);
	assert(!requirements.persistent);
	assert(!requirements.in_place);
	assert(wlr_scene_node_animation_expand(&transient->node) == 2);

	// A NULL shader removes the slot, and the last removal takes the state with
	// it; an out-of-range slot is refused rather than stored.
	wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOW, NULL, NULL);
	wlr_scene_node_set_animation(&rect->node, FX_SLOT_DRAG, NULL, NULL);
	requirements = wlr_scene_node_effect_requirements(&rect->node);
	assert(!requirements.persistent);
	assert(!requirements.in_place);
	assert(wlr_scene_node_animation_expand(&rect->node) == 0);

	wlr_scene_node_set_animation(&rect->node, FX_ANIMATION_SLOTS, shader, NULL);
	assert(!wlr_scene_node_effect_requirements(&rect->node).persistent);

	// Clearing takes every slot at once, whatever their kind; nothing of the
	// node's own is touched.
	wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOW, shader, &parameters);
	wlr_scene_node_set_animation(&rect->node, FX_SLOT_DRAG, shader, &parameters);
	assert(wlr_scene_node_effect_requirements(&rect->node).persistent);
	wlr_scene_node_clear_animations(&rect->node);
	assert(!wlr_scene_node_effect_requirements(&rect->node).persistent);
	assert(!wlr_scene_node_effect_requirements(&rect->node).in_place);
	assert(wlr_scene_node_animation_expand(&rect->node) == 0);
	assert(rect->node.data == compositor_data);

	// Destroying a node with a slot still bound frees the slot through the
	// node's addons: a leak checker reports it if that stops happening.
	wlr_scene_node_set_animation(&rect->node, FX_SLOT_BORDER_EFFECT, shader, &parameters);
	wlr_scene_node_destroy(&rect->node);
	wlr_scene_node_destroy(&transient->node);

	// The program and animation API is GLES2-only. A pass from another renderer
	// (impossible to build here without a Vulkan device, but the type is what it
	// is) has to be refused: taking it for a GLES2 pass reads its renderer as the
	// GLES2 buffer's, and the slots below would draw through it. The assertion
	// that matters is that nothing crashes and get_render_pass says no.
	static const struct wlr_render_pass_impl foreign_impl;
	struct wlr_render_pass foreign = { .impl = &foreign_impl };
	assert(wlr_fx_get_render_pass(NULL) == NULL);
	assert(wlr_fx_get_render_pass(&foreign) == NULL);

	struct wlr_scene_rect *animated = wlr_scene_rect_create(&fx.scene->tree,
		16, 16, (const float[4]){0.0f, 0.0f, 1.0f, 1.0f});
	assert(animated != NULL);
	wlr_scene_node_set_animation(&animated->node, FX_SLOT_WINDOW, shader, &parameters);
	wlr_fx_render_pass_end_animation(&foreign, fx.scene_output);
	wlr_fx_render_pass_apply_effect(&foreign, shader, &parameters,
		&(struct wlr_box){0, 0, 16, 16});
	wlr_scene_node_destroy(&animated->node);

	if (!test_animation_expand(&fx, shader)) {
		fprintf(stderr, "fx_effect: the animation expand is not in the scene\n");
		wlr_fx_effect_shader_unref(shader);
		render_fixture_fini(&fx);
		return 1;
	}

	struct wlr_fx_effect_shader *magenta = wlr_fx_effect_shader_create(fx.renderer,
		FX_EFFECT_WINDOW, source_magenta, "fixture: magenta");
	assert(magenta != NULL);
	if (!test_scene_draws_builtin_fade(&fx)) {
		fprintf(stderr, "fx_effect: the built-in fades do not draw\n");
		wlr_fx_effect_shader_unref(magenta);
		wlr_fx_effect_shader_unref(shader);
		render_fixture_fini(&fx);
		return 1;
	}

	if (!test_scene_draws_fade_through(&fx)) {
		fprintf(stderr, "fx_effect: the fade through does not draw\n");
		wlr_fx_effect_shader_unref(magenta);
		wlr_fx_effect_shader_unref(shader);
		render_fixture_fini(&fx);
		return 1;
	}

	if (!test_scene_draws_squash(&fx)) {
		fprintf(stderr, "fx_effect: the squash does not draw\n");
		wlr_fx_effect_shader_unref(magenta);
		wlr_fx_effect_shader_unref(shader);
		render_fixture_fini(&fx);
		return 1;
	}

	if (!test_scene_draws_animation(&fx, magenta)) {
		fprintf(stderr, "fx_effect: the scene does not draw the slots\n");
		wlr_fx_effect_shader_unref(magenta);
		wlr_fx_effect_shader_unref(shader);
		render_fixture_fini(&fx);
		return 1;
	}
	wlr_fx_effect_shader_unref(magenta);

	wlr_fx_effect_shader_unref(shader);
	wlr_egl_unset_current(egl);
	render_fixture_fini(&fx);

	printf("fx_effect: programs, uniform reads and slots behave\n");
	return 0;
}
