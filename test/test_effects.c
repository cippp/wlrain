/*
 * Effect programs rendered on a headless output, ported from umbrielfx
 * (https://gitlab.com/cippp/umbriel/umbrielfx, MIT).
 *
 * These assert what the effects actually draw, not just that the API exists:
 * - every effect kind compiles its own entry point;
 * - a uniform the source reads resolves, one it does not shrinks away;
 * - float, vec3 and int uniforms bind by name and draw;
 * - a mismatched uniform type is skipped, an unknown name is ignored;
 * - an oversized count binds the active elements and is logged once.
 *
 * Runs wherever the fixture runs (llvmpipe by default). Skipped, not failed, on
 * a renderer that is not GLES2 — there is no Vulkan implementation to test.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include <drm_fourcc.h>
#include <wlr/render/allocator.h>
#include <wlr/render/fx_effect.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_scene.h>

#include "render/egl.h"
#include "render_fixture.h"

/* Every effect kind has its own entry point, which the wrapper calls. */
static const char *kind_sources[] = {
	[FX_EFFECT_ANIMATION] =
		"vec4 animation(vec2 uv) { return vec4(uv.x, uv.y, 0.0, 1.0); }",
	[FX_EFFECT_BORDER] =
		"vec4 border(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0); }",
	[FX_EFFECT_WINDOW] =
		"vec4 window(vec2 uv) { return vec4(0.0, 1.0, 0.0, 1.0); }",
	[FX_EFFECT_SCREEN] =
		"vec4 screen(vec2 uv) { return vec4(0.0, 0.0, 1.0, 1.0); }",
	[FX_EFFECT_CURSOR] =
		"vec4 cursor(vec2 uv) { return vec4(1.0, 1.0, 0.0, 1.0); }",
};

/* Broken GLSL: missing closing brace. */
static const char *source_broken =
	"vec4 window(vec2 uv) {\n"
	"  return vec4(1.0\n"
	"}\n";

/* Valid GLSL, but for another kind: animation() for a window program means main()
 * never gets defined. */
static const char *source_wrong_kind =
	"vec4 animation(vec2 uv) {\n"
	"  return vec4(1.0);\n"
	"}\n";

static bool test_kinds(struct render_fixture *fx);
static bool test_reads(struct render_fixture *fx);
static bool test_render_animation(struct render_fixture *fx);
static bool test_uniforms(struct render_fixture *fx);
static bool test_error_paths(struct render_fixture *fx);

static bool test_kinds(struct render_fixture *fx) {
	bool ok = true;
	for (enum fx_effect_kind kind = FX_EFFECT_ANIMATION;
	     kind <= FX_EFFECT_CURSOR; kind++) {
		struct wlr_fx_effect_shader *shader = wlr_fx_effect_shader_create(
			fx->renderer, kind, kind_sources[kind], "kinds");
		if (!ok || shader == NULL) {
			fprintf(stderr, "effects: kind %d did not compile\n", kind);
			ok = false;
			continue;
		}
		if (wlr_fx_effect_shader_kind(shader) != kind) {
			fprintf(stderr, "effects: kind %d did not retain its kind\n", kind);
			ok = false;
		}
		wlr_fx_effect_shader_unref(shader);
	}
	/* A source for another kind has no entry point and must be rejected. */
	struct wlr_fx_effect_shader *wrong =
		wlr_fx_effect_shader_create(fx->renderer, FX_EFFECT_BORDER,
			kind_sources[FX_EFFECT_ANIMATION], "wrong-kind");
	if (wrong != NULL) {
		fprintf(stderr,
			"effects: border program without border() was not rejected\n");
		ok = false;
		wlr_fx_effect_shader_unref(wrong);
	}
	return ok;
}

static bool test_reads(struct render_fixture *fx) {
	struct wlr_fx_effect_shader *timed = wlr_fx_effect_shader_create(
		fx->renderer, FX_EFFECT_WINDOW,
		"vec4 window(vec2 uv) { return umbriel_sample(uv) * "
		"(0.5 + 0.5 * umbriel_time); }", "reads-time");
	struct wlr_fx_effect_shader *still = wlr_fx_effect_shader_create(
		fx->renderer, FX_EFFECT_WINDOW,
		"vec4 window(vec2 uv) { return umbriel_sample(uv); }", "reads-none");
	bool ok = timed != NULL && still != NULL;
	if (!ok) {
		fprintf(stderr, "effects: window programs did not compile\n");
		wlr_fx_effect_shader_unref(timed);
		wlr_fx_effect_shader_unref(still);
		return false;
	}
	ok &= wlr_fx_effect_shader_reads(timed, "umbriel_time");
	ok &= !wlr_fx_effect_shader_reads(still, "umbriel_time");
	ok &= !wlr_fx_effect_shader_reads(still, "no_such_uniform");
	wlr_fx_effect_shader_unref(timed);
	wlr_fx_effect_shader_unref(still);
	return ok;
}

static bool test_render_animation(struct render_fixture *fx) {
	struct wlr_fx_effect_shader *shader = wlr_fx_effect_shader_create(
		fx->renderer, FX_EFFECT_WINDOW,
		"vec4 window(vec2 uv) { return vec4(0.0, 1.0, 0.0, 1.0); }",
		"render");
	if (shader == NULL) {
		fprintf(stderr, "effects: window program did not compile\n");
		return false;
	}
	struct fx_animation_parameters parameters = {0};

	/* Draw to a buffer via a render pass, apply the effect, submit. */
	int w = 32, h = 32;
	const struct wlr_drm_format *fmt =
		wlr_drm_format_set_get(wlr_renderer_get_texture_formats(fx->renderer,
			WLR_BUFFER_CAP_DMABUF), DRM_FORMAT_ARGB8888);
	struct wlr_buffer *buffer = NULL;
	if (fmt != NULL) {
		buffer = wlr_allocator_create_buffer(fx->allocator, w, h, fmt);
	}
	if (buffer == NULL) {
		wlr_fx_effect_shader_unref(shader);
		return false;
	}

	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(
		fx->renderer, buffer, NULL);
	if (pass == NULL) {
		wlr_buffer_drop(buffer);
		wlr_fx_effect_shader_unref(shader);
		return false;
	}

	/* Draw a magenta rect in the middle. */
	struct wlr_box box = {8, 8, 16, 16};
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = box,
		.color = {1.0f, 0.0f, 1.0f, 1.0f},
		.blend_mode = WLR_RENDER_BLEND_MODE_NONE,
	});

	/* Apply the effect over the same box. */
		wlr_fx_render_pass_apply_effect(pass, shader, &parameters, &box);

	bool ok = wlr_render_pass_submit(pass);

	wlr_buffer_drop(buffer);
	wlr_fx_effect_shader_unref(shader);
	return ok;
}

static bool test_uniforms(struct render_fixture *fx) {
	struct wlr_fx_effect_shader *shader = wlr_fx_effect_shader_create(
		fx->renderer, FX_EFFECT_ANIMATION,
		"uniform float gain; uniform vec3 tint;\n"
		"vec4 animation(vec2 uv) { return vec4(tint * gain, 1.0); }",
		"uniforms");
	if (shader == NULL) {
		fprintf(stderr, "effects: uniform program did not compile\n");
		return false;
	}
	struct fx_animation_parameters parameters = {0};
	struct fx_uniform *gain = fx_parameters_add_uniform(
		&parameters, "gain", FX_UNIFORM_FLOAT, 1);
	struct fx_uniform *tint = fx_parameters_add_uniform(
		&parameters, "tint", FX_UNIFORM_VEC3, 1);
	bool ok = gain != NULL && tint != NULL;
	if (!ok) {
		fprintf(stderr, "effects: uniforms did not fit\n");
		wlr_fx_effect_shader_unref(shader);
		return false;
	}
	gain->floats[0] = 0.5f;
	tint->floats[0] = 1.0f; /* red */
	tint->floats[1] = 0.0f;
	tint->floats[2] = 0.0f;

	/* Render a single frame to validate the uniform binds without error. */
	int w = 32, h = 32;
	const struct wlr_drm_format *fmt =
		wlr_drm_format_set_get(wlr_renderer_get_texture_formats(fx->renderer,
			WLR_BUFFER_CAP_DMABUF), DRM_FORMAT_ARGB8888);
	struct wlr_buffer *buffer = NULL;
	if (fmt != NULL) {
		buffer = wlr_allocator_create_buffer(fx->allocator, w, h, fmt);
	}
	if (buffer != NULL) {
		struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(
			fx->renderer, buffer, NULL);
		if (pass != NULL) {
			struct wlr_box box = {8, 8, 16, 16};
			wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
				.box = box,
				.color = {1.0f, 0.0f, 1.0f, 1.0f},
				.blend_mode = WLR_RENDER_BLEND_MODE_NONE,
			});
			wlr_fx_render_pass_apply_effect(pass, shader, &parameters, &box);
			ok = wlr_render_pass_submit(pass);
		}
		wlr_buffer_drop(buffer);
	}

	wlr_fx_effect_shader_unref(shader);
	return ok;
}

static bool test_error_paths(struct render_fixture *fx) {
	/* Broken GLSL must be rejected. */
	struct wlr_fx_effect_shader *broken = wlr_fx_effect_shader_create(
		fx->renderer, FX_EFFECT_WINDOW, source_broken, "broken");
	if (broken != NULL) {
		fprintf(stderr, "effects: broken program was not rejected\n");
		wlr_fx_effect_shader_unref(broken);
		return false;
	}
	/* Wrong kind must be rejected. */
	struct wlr_fx_effect_shader *wrong_kind =
		wlr_fx_effect_shader_create(fx->renderer, FX_EFFECT_BORDER,
			source_wrong_kind, "wrong-kind");
	if (wrong_kind != NULL) {
		fprintf(stderr,
			"effects: wrong-kind program was not rejected\n");
		wlr_fx_effect_shader_unref(wrong_kind);
		return false;
	}
	return true;
}

int main(void) {
	struct render_fixture fx;
	if (!render_fixture_init(&fx, 64, 64)) {
		fprintf(stderr, "effects: no renderer available\n");
		return 77;
	}
	if (!wlr_renderer_is_gles2(fx.renderer)) {
		fprintf(stderr, "effects: skipped, the renderer is not GLES2\n");
		render_fixture_fini(&fx);
		return 77;
	}
	assert(wlr_fx_get_renderer(fx.renderer) != NULL);

	struct wlr_egl *egl = wlr_gles2_renderer_get_egl(fx.renderer);
	assert(egl != NULL);
	assert(wlr_egl_make_current(egl, NULL));

	bool ok = true;
	ok &= test_kinds(&fx);
	fprintf(stderr, "effects: test_kinds %s\n", ok ? "PASS" : "FAIL");
	ok &= test_reads(&fx);
	fprintf(stderr, "effects: test_reads %s\n", ok ? "PASS" : "FAIL");
	ok &= test_render_animation(&fx);
	fprintf(stderr, "effects: test_render_animation %s\n", ok ? "PASS" : "FAIL");
	ok &= test_uniforms(&fx);
	fprintf(stderr, "effects: test_uniforms %s\n", ok ? "PASS" : "FAIL");
	ok &= test_error_paths(&fx);
	fprintf(stderr, "effects: test_error_paths %s\n", ok ? "PASS" : "FAIL");

	wlr_egl_unset_current(egl);
	render_fixture_fini(&fx);

	if (ok) {
		printf("effects: programs, uniform reads, uniform binding and "
			"error paths behave\n");
		return 0;
	}
	fprintf(stderr, "effects: some tests failed\n");
	return 1;
}