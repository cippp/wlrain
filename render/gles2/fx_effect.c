/*
 * Effect programs for the GLES2 renderer, ported from umbrielfx (MIT).
 *
 * A caller writes the kind's entry point and the wrapper supplies the version,
 * precision, the umbriel_* uniforms and main(). Everything here needs the
 * renderer's GL context, so the constructors take the renderer and refuse
 * anything that is not GLES2 rather than casting it.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#include <wlr/render/egl.h>
#include <wlr/render/fx_effect.h>
#include <wlr/render/wlr_renderer.h>

#include "render/gles2.h"

struct wlr_fx_effect_shader {
	struct wlr_gles2_renderer *renderer;
	enum fx_effect_kind kind;
	GLuint program;
	bool shape_preserving;
	unsigned refcount;
};

static GLuint compile_shader(struct wlr_gles2_renderer *renderer,
		GLenum type, const GLchar *src, const char *label) {
	push_gles2_debug(renderer);

	GLuint shader = glCreateShader(type);
	glShaderSource(shader, 1, &src, NULL);
	glCompileShader(shader);

	GLint ok;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
	if (ok == GL_FALSE) {
		GLint len = 0;
		glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &len);
		char *log = len > 0 ? malloc((size_t)len) : NULL;
		if (log != NULL) {
			glGetShaderInfoLog(shader, len, NULL, log);
			wlr_log(WLR_ERROR, "Effect shader '%s' failed to compile: %s",
				label, log);
			free(log);
		} else {
			wlr_log(WLR_ERROR, "Effect shader '%s' failed to compile", label);
		}
		glDeleteShader(shader);
		shader = 0;
	}

	pop_gles2_debug(renderer);
	return shader;
}

static GLuint link_program(struct wlr_gles2_renderer *renderer,
		const GLchar *vert_src, const GLchar *frag_src, const char *label) {
	push_gles2_debug(renderer);

	GLuint vert = compile_shader(renderer, GL_VERTEX_SHADER, vert_src, label);
	if (!vert) goto error;

	GLuint frag = compile_shader(renderer, GL_FRAGMENT_SHADER, frag_src, label);
	if (!frag) {
		glDeleteShader(vert);
		goto error;
	}

	GLuint prog = glCreateProgram();
	glAttachShader(prog, vert);
	glAttachShader(prog, frag);
	glLinkProgram(prog);

	glDetachShader(prog, vert);
	glDetachShader(prog, frag);
	glDeleteShader(vert);
	glDeleteShader(frag);

	GLint ok;
	glGetProgramiv(prog, GL_LINK_STATUS, &ok);
	if (ok == GL_FALSE) {
		wlr_log(WLR_ERROR, "Effect shader '%s' failed to link", label);
		glDeleteProgram(prog);
		goto error;
	}

	pop_gles2_debug(renderer);
	return prog;

error:
	pop_gles2_debug(renderer);
	return 0;
}

/* Passes uv and position through; the programs only shade. */
static const char *fx_vertex_shader_src =
	"#version 100\n"
	"precision mediump float;\n"
	"attribute vec2 position;\n"
	"attribute vec2 uv;\n"
	"varying vec2 v_uv;\n"
	"void main() {\n"
	"  gl_Position = vec4(position, 0.0, 1.0);\n"
	"  v_uv = uv;\n"
	"}\n";

static const char *fx_entry_point(enum fx_effect_kind kind) {
	switch (kind) {
	case FX_EFFECT_BORDER: return "border";
	case FX_EFFECT_WINDOW: return "window";
	case FX_EFFECT_SCREEN: return "screen";
	case FX_EFFECT_CURSOR: return "cursor";
	case FX_EFFECT_ANIMATION:
		break;
	}
	return "animation";
}

/* Wraps the caller's source: version, precision, the umbriel_* interface, then a
 * main() that returns the kind's entry point. The wrapper is the same for every
 * kind; only the entry point name changes. */
static char *fx_build_fragment_src(enum fx_effect_kind kind, const char *user_src) {
	const char *entry_point = fx_entry_point(kind);
	const char *preamble =
		"#version 100\n"
		"precision mediump float;\n"
		"uniform vec4 umbriel_time;\n"
		"uniform float umbriel_progress;\n"
		"uniform float umbriel_clamped_progress;\n"
		"uniform vec2 umbriel_pointer;\n"
		"uniform vec2 umbriel_scale;\n"
		"uniform vec2 umbriel_expand;\n"
		"uniform sampler2D umbriel_sample_tex;\n"
		"varying vec2 v_uv;\n"
		"vec4 umbriel_sample(vec2 uv) { return texture2D(umbriel_sample_tex, uv); }\n";

	size_t len = strlen(preamble) + strlen(user_src) + strlen(entry_point) + 128;
	char *src = malloc(len);
	if (src == NULL) {
		return NULL;
	}

	int n = snprintf(src, len, "%s%s\nvoid main() {\n  gl_FragColor = %s(v_uv);\n}\n",
		preamble, user_src, entry_point);
	if (n < 0 || (size_t)n >= len) {
		free(src);
		return NULL;
	}
	return src;
}

struct wlr_fx_effect_shader *wlr_fx_effect_shader_create(struct wlr_renderer *renderer,
		enum fx_effect_kind kind, const char *source, const char *label) {
	if (renderer == NULL || source == NULL) {
		return NULL;
	}
	if (!wlr_renderer_is_gles2(renderer)) {
		wlr_log(WLR_ERROR, "Effect programs need the GLES2 renderer");
		return NULL;
	}
	if (label == NULL) {
		label = "(unlabelled)";
	}

	char *frag_src = fx_build_fragment_src(kind, source);
	if (frag_src == NULL) {
		return NULL;
	}
	GLuint program = link_program(gles2_get_renderer(renderer),
		fx_vertex_shader_src, frag_src, label);
	free(frag_src);
	if (program == 0) {
		return NULL;
	}

	struct wlr_fx_effect_shader *shader = calloc(1, sizeof(*shader));
	if (shader == NULL) {
		glDeleteProgram(program);
		return NULL;
	}
	*shader = (struct wlr_fx_effect_shader){
		.renderer = gles2_get_renderer(renderer),
		.kind = kind,
		.program = program,
		.refcount = 1,
	};
	return shader;
}

struct wlr_fx_effect_shader *wlr_fx_effect_shader_ref(struct wlr_fx_effect_shader *shader) {
	if (shader != NULL) {
		shader->refcount++;
	}
	return shader;
}

void wlr_fx_effect_shader_unref(struct wlr_fx_effect_shader *shader) {
	if (shader == NULL) {
		return;
	}
	if (--shader->refcount > 0) {
		return;
	}
	if (shader->program != 0) {
		glDeleteProgram(shader->program);
	}
	free(shader);
}

void wlr_fx_effect_shader_set_shape_preserving(struct wlr_fx_effect_shader *shader,
		bool shape_preserving) {
	if (shader != NULL) {
		shader->shape_preserving = shape_preserving;
	}
}

bool wlr_fx_effect_shader_reads(const struct wlr_fx_effect_shader *shader,
		const char *uniform) {
	if (shader == NULL || uniform == NULL || shader->renderer == NULL) {
		return false;
	}
	push_gles2_debug(shader->renderer);
	GLint location = glGetUniformLocation(shader->program, uniform);
	pop_gles2_debug(shader->renderer);
	return location >= 0;
}

enum fx_effect_kind wlr_fx_effect_shader_kind(const struct wlr_fx_effect_shader *shader) {
	return shader != NULL ? shader->kind : FX_EFFECT_ANIMATION;
}

GLuint wlr_fx_effect_shader_get_program(const struct wlr_fx_effect_shader *shader) {
	return shader != NULL ? shader->program : 0;
}

/* ---- Renderer and pass ---- */

struct wlr_renderer *wlr_fx_renderer_create_with_drm_fd(int drm_fd) {
	return wlr_gles2_renderer_create_with_drm_fd(drm_fd);
}

struct wlr_renderer *wlr_fx_renderer_create(struct wlr_egl *egl) {
	return wlr_gles2_renderer_create(egl);
}

struct wlr_gles2_renderer *wlr_fx_get_renderer(struct wlr_renderer *wlr_renderer) {
	return gles2_get_renderer(wlr_renderer);
}

struct wlr_gles2_render_pass *wlr_fx_get_render_pass(struct wlr_render_pass *render_pass) {
	struct wlr_gles2_render_pass *pass = wl_container_of(render_pass, pass, base);
	return pass;
}
