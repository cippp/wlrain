/*
 * Every GLES2 program the renderer builds, compiled and linked by the real GL
 * implementation. The build-time glslang checks in render/gles2/shaders/ see
 * one shader at a time (or a fragment concatenation); only the link catches a
 * mismatch between the vertex and the fragment stage, and only the GL driver
 * the renderer uses says whether the program is valid there.
 *
 * The renderer is created on a headless backend and nothing is rendered: the
 * programs are built in renderer_init(), so a shader that fails to compile or
 * link makes wlr_renderer_autocreate() return NULL. With
 * WLR_RENDERER_FORCE_SOFTWARE=1 (the default here) EGL picks llvmpipe and no
 * DRM node is needed, which is what lets the test run in CI.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/util/log.h>

int main(void) {
	// Do not inherit a renderer from the caller's shell; FORCE_SOFTWARE only
	// when it is not set, so a local run can pick a hardware driver.
	setenv("WLR_RENDERER", "gles2", 0);
	setenv("WLR_RENDERER_FORCE_SOFTWARE", "1", 0);

	if (getenv("WLR_LOG") != NULL) {
		wlr_log_init(wlr_log_get_verbosity(), NULL);
	} else {
		wlr_log_init(WLR_ERROR, NULL);
	}

	struct wl_event_loop *event_loop = wl_event_loop_create();
	assert(event_loop != NULL);
	struct wlr_backend *backend = wlr_headless_backend_create(event_loop);
	if (backend == NULL) {
		fprintf(stderr, "could not create the headless backend\n");
		return 1;
	}
	struct wlr_renderer *renderer = wlr_renderer_autocreate(backend);
	if (renderer == NULL) {
		fprintf(stderr, "GLES2 renderer creation failed: a shader did not "
			"compile or link\n");
		return 1;
	}
	wlr_renderer_destroy(renderer);
	wlr_backend_destroy(backend);
	wl_event_loop_destroy(event_loop);
	printf("ok\n");
	return 0;
}
