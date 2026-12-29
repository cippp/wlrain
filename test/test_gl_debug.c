/*
 * Synchronous GL debug output costs frames. With GL_KHR_debug advertised,
 * Mesa runs every GL call on the calling thread instead of its worker thread
 * (mesa_glthread is disabled for good) when GL_DEBUG_OUTPUT_SYNCHRONOUS is on.
 * The renderer keeps GL_DEBUG_OUTPUT on for messages but leaves synchronous
 * output off unless WLR_GL_DEBUG=1 asks for it.
 *
 * The test builds a fresh renderer with the variable unset and then set, and
 * reads the two states back from GL. It is skipped, not failed, on a driver
 * without GL_KHR_debug, where there is nothing to switch on.
 *
 * Like shader_programs, it needs only the renderer (no allocator and no
 * output): software GL by default (WLR_RENDERER_FORCE_SOFTWARE=1), so it runs
 * without a DRM node.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/util/log.h>

#include "render/egl.h"
#include "render/gles2.h"

struct state {
	bool debug;
	bool sync;
};

/* 0 = checked, 1 = no KHR_debug to check, -1 = renderer failed */
static int read_state(bool want_sync, struct state *out) {
	if (want_sync) {
		setenv("WLR_GL_DEBUG", "1", 1);
	} else {
		unsetenv("WLR_GL_DEBUG");
	}

	struct wl_event_loop *event_loop = wl_event_loop_create();
	assert(event_loop != NULL);
	struct wlr_backend *backend = wlr_headless_backend_create(event_loop);
	if (backend == NULL) {
		fprintf(stderr, "gl_debug: no headless backend\n");
		wl_event_loop_destroy(event_loop);
		return -1;
	}
	struct wlr_renderer *renderer = wlr_renderer_autocreate(backend);
	if (renderer == NULL) {
		fprintf(stderr, "gl_debug: no renderer available\n");
		wlr_backend_destroy(backend);
		wl_event_loop_destroy(event_loop);
		return -1;
	}
	if (!wlr_renderer_is_gles2(renderer)) {
		fprintf(stderr, "gl_debug: no GLES2 renderer\n");
		wlr_renderer_destroy(renderer);
		wlr_backend_destroy(backend);
		wl_event_loop_destroy(event_loop);
		return -1;
	}

	struct wlr_gles2_renderer *gles2 = gles2_get_renderer(renderer);
	if (!gles2->exts.KHR_debug) {
		wlr_renderer_destroy(renderer);
		wlr_backend_destroy(backend);
		wl_event_loop_destroy(event_loop);
		return 1;
	}

	struct wlr_egl *egl = gles2->egl;
	assert(egl != NULL);
	assert(wlr_egl_make_current(egl, NULL));

	out->debug = glIsEnabled(GL_DEBUG_OUTPUT_KHR) == GL_TRUE;
	out->sync = glIsEnabled(GL_DEBUG_OUTPUT_SYNCHRONOUS_KHR) == GL_TRUE;

	wlr_egl_unset_current(egl);
	wlr_renderer_destroy(renderer);
	wlr_backend_destroy(backend);
	wl_event_loop_destroy(event_loop);
	return 0;
}

int main(void) {
	// Do not inherit a renderer from the caller's shell; FORCE_SOFTWARE only
	// when it is not set, so a local run can pick a hardware driver.
	setenv("WLR_RENDERER", "gles2", 1);
	setenv("WLR_RENDERER_FORCE_SOFTWARE", "1", 0);

	if (getenv("WLR_LOG") != NULL) {
		wlr_log_init(wlr_log_get_verbosity(), NULL);
	} else {
		wlr_log_init(WLR_ERROR, NULL);
	}

	struct state off, on;
	int r = read_state(false, &off);
	if (r < 0) {
		return 1;
	}
	if (r > 0) {
		printf("gl_debug: skipped, GL_KHR_debug is not advertised\n");
		return 77;
	}
	r = read_state(true, &on);
	assert(r == 0);

	bool ok = true;

	// Default: messages on, synchronous output off.
	if (!off.debug || off.sync) {
		fprintf(stderr, "gl_debug: without WLR_GL_DEBUG: "
			"GL_DEBUG_OUTPUT=%d (want 1), SYNCHRONOUS=%d (want 0)\n",
			off.debug, off.sync);
		ok = false;
	}

	// Opt-in: synchronous output on.
	if (!on.debug || !on.sync) {
		fprintf(stderr, "gl_debug: with WLR_GL_DEBUG=1: "
			"GL_DEBUG_OUTPUT=%d (want 1), SYNCHRONOUS=%d (want 1)\n",
			on.debug, on.sync);
		ok = false;
	}

	if (!ok) {
		return 1;
	}
	printf("gl_debug: synchronous output is off unless WLR_GL_DEBUG=1\n");
	return 0;
}
