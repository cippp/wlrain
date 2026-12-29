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
 * Software GL by default (WLR_RENDERER_FORCE_SOFTWARE=1) so it runs without a
 * DRM node, like shader_programs.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <wlr/render/wlr_renderer.h>

#include "render/egl.h"
#include "render/gles2.h"
#include "render_fixture.h"

struct state {
	bool debug;
	bool sync;
};

/* 0 = checked, 1 = no KHR_debug to check, -1 = fixture failed */
static int read_state(bool want_sync, struct state *out) {
	if (want_sync) {
		setenv("WLR_GL_DEBUG", "1", 1);
	} else {
		unsetenv("WLR_GL_DEBUG");
	}

	struct render_fixture fx;
	if (!render_fixture_init(&fx, 16, 16)) {
		fprintf(stderr, "gl_debug: no renderer available\n");
		return -1;
	}
	if (!wlr_renderer_is_gles2(fx.renderer)) {
		render_fixture_fini(&fx);
		fprintf(stderr, "gl_debug: no GLES2 renderer\n");
		return -1;
	}

	struct wlr_gles2_renderer *renderer = gles2_get_renderer(fx.renderer);
	if (!renderer->exts.KHR_debug) {
		render_fixture_fini(&fx);
		return 1;
	}

	struct wlr_egl *egl = wlr_gles2_renderer_get_egl(fx.renderer);
	assert(egl != NULL);
	assert(wlr_egl_make_current(egl, NULL));

	out->debug = glIsEnabled(GL_DEBUG_OUTPUT_KHR) == GL_TRUE;
	out->sync = glIsEnabled(GL_DEBUG_OUTPUT_SYNCHRONOUS_KHR) == GL_TRUE;

	wlr_egl_unset_current(egl);
	render_fixture_fini(&fx);
	return 0;
}

int main(void) {
	// Keep the test independent of the caller's shell: pick the GLES2
	// renderer and software GL (a real device still works when forced off
	// by the caller). WLR_GL_DEBUG is set or cleared per case below.
	setenv("WLR_RENDERER", "gles2", 1);
	setenv("WLR_RENDERER_FORCE_SOFTWARE", "1", 0);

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
