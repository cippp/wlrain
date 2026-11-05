/*
 * The effects' error paths, which nothing else reaches: the offscreen buffers
 * cannot be allocated, a copy into them fails, or (on Vulkan) there is no
 * composition to read back.
 *
 * None of them can be arranged from the outside — they need driver trouble, not
 * a scene — so the renderers carry a test-only hook for them
 * (render/fx_failures.h). What the code promises when one of them happens is one
 * property, checked here three times: the frame is drawn as if the effect was
 * off. The blur draws nothing, the cache is not claimed, nothing crashes, and no
 * garbage reaches the screen.
 *
 * Every case also checks that it can fail: with the hook off, the same scene
 * does draw the effect (the frames differ) or does fill the cache.
 */
#include <assert.h>
#include <pixman.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_scene.h>

#include "render/fx_failures.h"
#include "render/gles2.h"
#include "render_fixture.h"

#define SIZE 64

static const float WHITE[4] = {1.0f, 1.0f, 1.0f, 1.0f};
static const float BLACK[4] = {0.0f, 0.0f, 0.0f, 1.0f};

/* Half white, half black: a blur moves the seam, nothing else does. */
static void add_backdrop(struct wlr_scene *scene) {
	struct wlr_scene_rect *left = wlr_scene_rect_create(&scene->tree,
		SIZE / 2, SIZE, WHITE);
	struct wlr_scene_rect *right = wlr_scene_rect_create(&scene->tree,
		SIZE / 2, SIZE, BLACK);
	assert(left != NULL && right != NULL);
	wlr_scene_node_set_position(&right->node, SIZE / 2, 0);
}

/* Two passes at a small radius, neutral everywhere else: enough to move
 * pixels, and a frame the blur did not touch compares equal to one it did not
 * touch at all. */
static void set_blur_data(struct wlr_scene *scene) {
	wlr_scene_set_blur_data(scene, 2, 3, 0.0f, 1.0f, 1.0f, 1.0f);
}

static void set_failures(struct render_fixture *fx,
		struct wlr_fx_failures failures) {
	if (wlr_renderer_is_gles2(fx->renderer)) {
		wlr_gles2_fx_set_failures_for_test(fx->renderer, &failures);
		return;
	}

#ifdef WLR_TEST_HAVE_VULKAN
	// There are two renderers, so this one is Vulkan
	wlr_vk_fx_set_failures_for_test(fx->renderer, &failures);
#else
	fprintf(stderr, "fx_failures: unexpected renderer\n");
	abort();
#endif
}

static bool frames_equal(const uint32_t *a, const uint32_t *b) {
	for (int i = 0; i < SIZE * SIZE; i++) {
		if (a[i] != b[i]) {
			return false;
		}
	}
	return true;
}

/* Two frames of the same scene and nothing changed in between: the second one
 * has no damage, so the scene would draw nothing into it and the readback would
 * be the first frame again. Every frame these tests compare has to be a real
 * one, so each is preceded by a full damage. */
static uint32_t *render_full_frame(struct render_fixture *fx) {
	pixman_region32_t damage;
	pixman_region32_init_rect(&damage, 0, 0, SIZE, SIZE);
	wlr_scene_output_damage(fx->scene_output, &damage);
	pixman_region32_fini(&damage);

	return render_fixture_frame(fx);
}

static bool init_fixture(struct render_fixture *fx) {
	if (!render_fixture_init(fx, SIZE, SIZE)) {
		fprintf(stderr, "fx_failures: no renderer available\n");
		return false;
	}
	set_blur_data(fx->scene);
	add_backdrop(fx->scene);
	return true;
}

/* The buffers of the whole effect set are missing: every effect node draws
 * nothing, and the frame is the one of a scene without the effect. */
static bool test_effect_buffers_unavailable(void) {
	struct render_fixture fx;
	if (!init_fixture(&fx)) {
		return false;
	}

	struct wlr_scene_blur *blur = wlr_scene_blur_create(&fx.scene->tree,
		SIZE, SIZE);
	assert(blur != NULL);

	wlr_scene_node_set_enabled(&blur->node, false);
	uint32_t *off = render_full_frame(&fx);
	assert(off != NULL);
	wlr_scene_node_set_enabled(&blur->node, true);

	set_failures(&fx, (struct wlr_fx_failures){ .effect_buffers = true });
	uint32_t *failed = render_full_frame(&fx);
	assert(failed != NULL);

	bool ok = true;
	if (!frames_equal(failed, off)) {
		fprintf(stderr, "no effect buffers: the frame is not the one without "
			"the blur\n");
		ok = false;
	}

	// And the scene does blur when it can: the case above would pass on a
	// renderer that draws nothing anyway
	set_failures(&fx, (struct wlr_fx_failures){0});
	uint32_t *blurred = render_full_frame(&fx);
	assert(blurred != NULL);
	if (frames_equal(blurred, off)) {
		fprintf(stderr, "no effect buffers: the scene never blurred, the case "
			"proves nothing\n");
		ok = false;
	}

	free(off);
	free(failed);
	free(blurred);
	render_fixture_fini(&fx);
	return ok;
}

/* The copies into the cache fail: the scene must not clear the node's dirty
 * flag, and the blur nodes fall back to blurring the pass' own buffer instead
 * of sampling a backdrop nothing wrote. */
static bool test_target_copies_unavailable(void) {
	struct render_fixture fx;
	if (!init_fixture(&fx)) {
		return false;
	}

	struct wlr_scene_blur *blur = wlr_scene_blur_create(&fx.scene->tree,
		SIZE, SIZE);
	assert(blur != NULL);
	// What a tiled window does: sample the cached backdrop when there is one
	wlr_scene_blur_set_should_only_blur_bottom_layer(blur, true);

	// The same blur with no cache at all: what it has to fall back to
	uint32_t *uncached = render_full_frame(&fx);
	assert(uncached != NULL);

	struct wlr_scene_optimized_blur *cache =
		wlr_scene_optimized_blur_create(&fx.scene->tree, SIZE, SIZE);
	assert(cache != NULL);
	wlr_scene_optimized_blur_mark_dirty(cache);

	set_failures(&fx, (struct wlr_fx_failures){ .target_copies = true });
	uint32_t *failed = render_full_frame(&fx);
	assert(failed != NULL);

	bool ok = true;
	// The scene clears this only when the renderer says the backdrop is
	// there: claiming it after a failed copy hands the blur nodes a buffer
	// neither filled nor initialized
	if (!cache->dirty) {
		fprintf(stderr, "failed copy: the cache was claimed anyway, the blur "
			"nodes will sample a buffer nothing wrote\n");
		ok = false;
	}
	if (!frames_equal(failed, uncached)) {
		fprintf(stderr, "failed copy: the frame is not the one without the "
			"cache\n");
		ok = false;
	}
	// GLES2 keeps the flag the blur nodes read; Vulkan decides per pass
	if (wlr_renderer_is_gles2(fx.renderer) &&
			wlr_gles2_fx_buffers_has_optimized_blur(fx.output)) {
		fprintf(stderr, "failed copy: GLES2 reports a valid cached backdrop\n");
		ok = false;
	}

	// With the copy working again the cache is filled, so the case above is
	// about the failure and not about a cache that never fills
	set_failures(&fx, (struct wlr_fx_failures){0});
	wlr_scene_optimized_blur_mark_dirty(cache);
	uint32_t *filled = render_full_frame(&fx);
	assert(filled != NULL);
	if (cache->dirty) {
		fprintf(stderr, "working copy: the cache was not filled, the case "
			"above proves nothing\n");
		ok = false;
	}

	free(uncached);
	free(failed);
	free(filled);
	render_fixture_fini(&fx);
	return ok;
}

/* Vulkan reads the composition back from the blend image, and that can be
 * missing. GLES2 reads the framebuffer it is drawing into, so there is no
 * capture to fail and nothing to check. */
static bool test_effect_capture_unavailable(void) {
	struct render_fixture fx;
	if (!init_fixture(&fx)) {
		return false;
	}
	if (wlr_renderer_is_gles2(fx.renderer)) {
		render_fixture_fini(&fx);
		printf("fx_failures: no blend capture on this renderer\n");
		return true;
	}

	struct wlr_scene_blur *blur = wlr_scene_blur_create(&fx.scene->tree,
		SIZE, SIZE);
	assert(blur != NULL);

	wlr_scene_node_set_enabled(&blur->node, false);
	uint32_t *off = render_full_frame(&fx);
	assert(off != NULL);
	wlr_scene_node_set_enabled(&blur->node, true);

	set_failures(&fx, (struct wlr_fx_failures){ .effect_capture = true });
	uint32_t *failed = render_full_frame(&fx);
	assert(failed != NULL);

	bool ok = true;
	if (!frames_equal(failed, off)) {
		fprintf(stderr, "no blend capture: the frame is not the one without "
			"the blur\n");
		ok = false;
	}

	// The composition is readable again: the same scene does blur
	set_failures(&fx, (struct wlr_fx_failures){0});
	uint32_t *blurred = render_full_frame(&fx);
	assert(blurred != NULL);
	if (frames_equal(blurred, off)) {
		fprintf(stderr, "no blend capture: the scene never blurred, the case "
			"proves nothing\n");
		ok = false;
	}

	free(off);
	free(failed);
	free(blurred);
	render_fixture_fini(&fx);
	return ok;
}

/* A fresh node has nothing cached, so the first frame has to fill it. A node
 * that starts out not dirty never refreshes: every blur node falls back to the
 * chain for the rest of the session, while the cache still widens the frame's
 * damage — slower than not having it. */
static bool test_fresh_cache_is_dirty(void) {
	struct render_fixture fx;
	if (!init_fixture(&fx)) {
		return false;
	}

	struct wlr_scene_optimized_blur *cache =
		wlr_scene_optimized_blur_create(&fx.scene->tree, SIZE, SIZE);
	assert(cache != NULL);

	bool ok = true;
	if (!cache->dirty) {
		fprintf(stderr, "fresh cache: a node with nothing cached claims to "
			"be filled, so it will never be\n");
		ok = false;
	}

	// ...and a frame fills it without anyone asking
	uint32_t *frame = render_full_frame(&fx);
	assert(frame != NULL);
	free(frame);
	if (cache->dirty) {
		fprintf(stderr, "fresh cache: the first frame did not fill it\n");
		ok = false;
	}

	render_fixture_fini(&fx);
	return ok;
}

int main(void) {
	bool ok = true;
	ok = test_effect_buffers_unavailable() && ok;
	ok = test_target_copies_unavailable() && ok;
	ok = test_effect_capture_unavailable() && ok;
	ok = test_fresh_cache_is_dirty() && ok;

	if (!ok) {
		fprintf(stderr, "fx_failures: FAILED\n");
		return 1;
	}

	printf("fx_failures: a failed effect draws as if the effect was off\n");
	return 0;
}
