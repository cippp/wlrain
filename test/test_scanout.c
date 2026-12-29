/*
 * The direct scanout decision — the project's only performance promise that is
 * not a pixel one: a frame that is a single buffer is handed to the backend
 * without the renderer, and nothing else is.
 *
 * What is worth pinning is not the happy path but the reasons to refuse, and in
 * particular the one this fork adds: the corner radii are an attribute of the
 * buffer node, not separate nodes, so the caller's "one entry in the render
 * list" check cannot see them. Scanning the buffer out would put its square
 * corners on screen instead of the rounded ones the renderer draws. Delete that
 * check and the rounded case comes back a candidate, which is what this test
 * reports.
 *
 * The other half of the same promise is what counts as an entry: a node that
 * draws nothing (a transparent rect or shadow, an empty buffer) is not in the
 * render list, so `scene_node_is_invisible()` has to agree with what the scene
 * draws. The shadow is the one that used to disagree, and it cost a fullscreen
 * window its scanout. And a frame whose top entry is an opaque buffer covering
 * the whole output scans out even when an effect under it (a dirty optimized
 * blur cache) is still in the list: the buffer hides every other entry. Without
 * that exception the dirty cache costs a fullscreen window its scanout.
 *
 * No GPU is needed: the decision reads a scene, a headless output and a buffer,
 * nothing else. What it does not check is whether the backend accepts the
 * buffer — that is the output's business, and a headless one says no — so the
 * cases assert "not ineligible" rather than "scanned out".
 */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>

#include <drm_fourcc.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>

#include "render_fixture.h"
#include "types/wlr_scene.h"

#define SIZE 64

static enum scene_direct_scanout_result try_scan_out(struct render_fixture *fx,
		struct wlr_scene_node *node) {
	struct wlr_output_state state;
	wlr_output_state_init(&state);

	struct render_data data = {
		.transform = WL_OUTPUT_TRANSFORM_NORMAL,
		.scale = 1.0f,
		.logical = { .width = SIZE, .height = SIZE },
		.trans_width = SIZE,
		.trans_height = SIZE,
		.output = fx->scene_output,
	};
	struct render_list_entry entry = { .node = node };

	enum scene_direct_scanout_result result =
		scene_entry_try_direct_scanout(&entry, &state, &data);
	wlr_output_state_finish(&state);
	return result;
}

static struct wlr_buffer *create_buffer(struct render_fixture *fx) {
	const struct wlr_drm_format_set *formats = wlr_renderer_get_texture_formats(
		fx->renderer, fx->renderer->render_buffer_caps);
	assert(formats != NULL);
	const struct wlr_drm_format *format =
		wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
	assert(format != NULL);

	return wlr_allocator_create_buffer(fx->allocator, SIZE, SIZE, format);
}

int main(void) {
	struct render_fixture fx;
	if (!render_fixture_init(&fx, SIZE, SIZE)) {
		fprintf(stderr, "scanout: no renderer available\n");
		return 77;
	}

	// The environment can turn direct scanout off for the whole scene
	// (WLR_SCENE_DISABLE_DIRECT_SCANOUT); these cases are about the decision, so
	// it is on.
	fx.scene->direct_scanout = true;

	struct wlr_buffer *buffer = create_buffer(&fx);
	assert(buffer != NULL);
	struct wlr_scene_buffer *node = wlr_scene_buffer_create(&fx.scene->tree,
		buffer);
	assert(node != NULL);
	wlr_scene_buffer_set_dest_size(node, SIZE, SIZE);
	// The scene buffer holds its own reference
	wlr_buffer_drop(buffer);

	bool ok = true;

	// A buffer node with nothing on it is a candidate
	enum scene_direct_scanout_result result = try_scan_out(&fx, &node->node);
	if (result == SCANOUT_INELIGIBLE) {
		fprintf(stderr, "scanout: a plain buffer node was refused\n");
		ok = false;
	}

	// Rounded corners are drawn by the renderer; scanned out, the buffer's
	// square ones would be what the screen shows
	wlr_scene_buffer_set_corner_radius(node, 12);
	if (try_scan_out(&fx, &node->node) != SCANOUT_INELIGIBLE) {
		fprintf(stderr, "scanout: a rounded buffer node was not refused, its "
			"corners would be square on screen\n");
		ok = false;
	}

	// Back to square: the refusal above was about the radii, not about the node
	wlr_scene_buffer_set_corner_radius(node, 0);
	if (try_scan_out(&fx, &node->node) == SCANOUT_INELIGIBLE) {
		fprintf(stderr, "scanout: the node was still refused after the radius "
			"was cleared\n");
		ok = false;
	}

	// A rect is drawn by the pass, never handed to the backend
	struct wlr_scene_rect *rect = wlr_scene_rect_create(&fx.scene->tree, SIZE,
		SIZE, (const float[4]){0.5f, 0.5f, 0.5f, 1.0f});
	assert(rect != NULL);
	if (try_scan_out(&fx, &rect->node) != SCANOUT_INELIGIBLE) {
		fprintf(stderr, "scanout: a rect node was not refused\n");
		ok = false;
	}

	// An effect that is off is not in the frame. A shadow turned off by a
	// transparent colour draws nothing, so it must not count as the second
	// entry that makes the scene give up on scanout: with one, a fullscreen
	// window (the case scanout exists for) never got its buffer through.
	struct wlr_scene_shadow *shadow = wlr_scene_shadow_create(&fx.scene->tree,
		SIZE, SIZE, 0, 8.0f, (const float[4]){0.0f, 0.0f, 0.0f, 0.0f});
	assert(shadow != NULL);
	if (!scene_node_is_invisible(&shadow->node)) {
		fprintf(stderr, "scanout: a shadow with no alpha is not invisible, it "
			"would keep the frame from being a single entry\n");
		ok = false;
	}

	// And a shadow that draws something is a node like any other
	wlr_scene_shadow_set_color(shadow, (const float[4]){0.0f, 0.0f, 0.0f, 0.5f});
	if (scene_node_is_invisible(&shadow->node)) {
		fprintf(stderr, "scanout: a visible shadow was reported invisible\n");
		ok = false;
	}

	// And the scene can turn it off for everything
	fx.scene->direct_scanout = false;
	if (try_scan_out(&fx, &node->node) != SCANOUT_INELIGIBLE) {
		fprintf(stderr, "scanout: a buffer node was accepted with direct "
			"scanout disabled\n");
		ok = false;
	}

	// The nodes above were only for the decision cases; the frames below want
	// a scene of their own pieces
	wlr_scene_node_destroy(&node->node);
	wlr_scene_node_destroy(&rect->node);
	wlr_scene_node_destroy(&shadow->node);

	// A fullscreen opaque buffer hides everything below it, including a blur
	// node: the visibility pass culls the blur out of the render list, so the
	// frame is still a single buffer and scans out
	fx.scene->direct_scanout = true;
	struct wlr_scene_blur *blur = wlr_scene_blur_create(&fx.scene->tree,
		SIZE, SIZE);
	assert(blur != NULL);
	wlr_scene_set_blur_data(fx.scene, 1, 4, 0.0f, 1.0f, 1.0f, 1.0f);

	struct wlr_buffer *full_buffer = create_buffer(&fx);
	assert(full_buffer != NULL);
	struct wlr_scene_buffer *full = wlr_scene_buffer_create(&fx.scene->tree,
		full_buffer);
	assert(full != NULL);
	wlr_buffer_drop(full_buffer);
	wlr_scene_buffer_set_dest_size(full, SIZE, SIZE);
	pixman_region32_t opaque;
	pixman_region32_init_rect(&opaque, 0, 0, SIZE, SIZE);
	wlr_scene_buffer_set_opaque_region(full, &opaque);
	pixman_region32_fini(&opaque);

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	if (!render_fixture_frame_damage(&fx, &damage) ||
			!fx.scene_output->prev_scanout) {
		fprintf(stderr, "scanout: a fullscreen opaque buffer over a blur "
			"node did not scan out\n");
		ok = false;
	}

	// A dirty optimized-blur cache below it keeps itself and its backdrop in
	// the render list so they can be composed, even though the opaque buffer
	// hides all of them. The top entry covering the output is still a single
	// buffer on screen, so it scans out and the cache stays dirty for when it
	// is visible again.
	struct wlr_scene_optimized_blur *cache =
		wlr_scene_optimized_blur_create(&fx.scene->tree, SIZE, SIZE);
	assert(cache != NULL);
	wlr_scene_node_lower_to_bottom(&cache->node);
	wlr_scene_optimized_blur_mark_dirty(cache);
	fx.scene_output->prev_scanout = false;
	if (!render_fixture_frame_damage(&fx, &damage) ||
			!fx.scene_output->prev_scanout) {
		fprintf(stderr, "scanout: a fullscreen opaque buffer over a dirty "
			"blur cache did not scan out\n");
		ok = false;
	}
	pixman_region32_fini(&damage);

	render_fixture_fini(&fx);

	if (!ok) {
		fprintf(stderr, "scanout: FAILED\n");
		return 1;
	}

	printf("scanout: only a square, single-buffer frame goes to the backend\n");
	return 0;
}
