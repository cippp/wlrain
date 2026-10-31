/*
 * Test-only failure injection for the effects' error paths.
 *
 * The effects allocate offscreen buffers per output, copy regions into them and
 * (on Vulkan) read the composition back out of the blend image. Every one of
 * those can fail — an allocation returns NULL, a copy draws nothing — and no
 * test can arrange it from the outside: the failures need driver trouble, not a
 * scene a test can build. What the code promises when one of them happens is
 * checkable, though, and it is the same promise for all three: the frame is
 * drawn as if the effect was off. Nothing crashes, nothing half-drawn reaches
 * the screen, and a cache that could not be filled is not claimed.
 *
 * So the renderers carry these hooks instead. They are never enabled by a
 * compositor: a test sets them, asserts, and clears them.
 *
 * Not a public interface: this header is not installed with wlroots.
 */

#ifndef RENDER_FX_FAILURES_H
#define RENDER_FX_FAILURES_H

#include <stdbool.h>

struct wlr_renderer;

struct wlr_fx_failures {
	/* The output's offscreen buffers cannot be allocated:
	 * wlr_gles2_fx_buffers_try_get() / fx_try_get() return NULL, so the blur
	 * draws nothing and the save/restore of a region is a no-op. */
	bool effect_buffers;
	/* There is no blend image to read the composition back from (Vulkan
	 * only: GLES2 reads its own framebuffer): the blur draws nothing and the
	 * cache is not filled. */
	bool effect_capture;
	/* Every copy into or out of an effect buffer fails: the blur's cache
	 * cannot be filled, and a saved region cannot be restored. */
	bool target_copies;
};

/* GLES2, implemented in render/gles2/fx_offscreen.c. */
void wlr_gles2_fx_set_failures_for_test(struct wlr_renderer *renderer,
	const struct wlr_fx_failures *failures);

/* Vulkan, implemented in render/vulkan/fx.c. Only linked in a build with the
 * Vulkan renderer. */
void wlr_vk_fx_set_failures_for_test(struct wlr_renderer *renderer,
	const struct wlr_fx_failures *failures);

#endif
