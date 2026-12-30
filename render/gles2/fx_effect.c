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
#include <wayland-server-core.h>

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#include <wlr/render/egl.h>
#include <wlr/render/fx_effect.h>
#include <wlr/render/wlr_renderer.h>

#include "render/fx_animation.h"
#include "render/gles2.h"

#include <wlr/types/wlr_scene.h>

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
		"uniform float umbriel_squash;\n"
		"uniform float umbriel_edge_fade;\n"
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

/* The programs that ship with wlroots. Both are the same fragment function with
 * the progress used one way or the other: a compositor that wants a window to
 * appear or disappear should not have to write these down, and a WM with GLSL in
 * it is the thing this is here to avoid. */
static const struct {
	const char *source;
	const char *label;
} builtin_sources[] = {
	[FX_ANIMATION_BUILTIN_FADE_IN - 1] = {
		"vec4 window(vec2 uv) {\n"
		"  vec4 src = umbriel_sample(uv);\n"
		"  return vec4(src.rgb * umbriel_clamped_progress, src.a);\n"
		"}\n",
		"wlroots: fade in",
	},
	[FX_ANIMATION_BUILTIN_FADE_OUT - 1] = {
		"vec4 window(vec2 uv) {\n"
		"  vec4 src = umbriel_sample(uv);\n"
		"  return vec4(src.rgb * (1.0 - umbriel_clamped_progress), src.a);\n"
		"}\n",
		"wlroots: fade out",
	},
	[FX_ANIMATION_BUILTIN_FADE_THROUGH - 1] = {
		"vec4 window(vec2 uv) {\n"
		"  vec4 src = umbriel_sample(uv);\n"
		"  return vec4(src.rgb * abs(2.0 * umbriel_clamped_progress - 1.0),"
		"    src.a);\n"
		"}\n",
		"wlroots: fade through",
	},
	[FX_ANIMATION_BUILTIN_SQUASH - 1] = {
		"vec4 window(vec2 uv) {\n"
		"  float p = umbriel_clamped_progress;\n"
		"  float pulse = 16.0 * p * p * (1.0 - p) * (1.0 - p);\n"
		"  float s = umbriel_squash > 0.0 ? umbriel_squash : 0.02;\n"
		"  vec2 scale = vec2(1.0 - s * pulse, 1.0 - 2.25 * s * pulse);\n"
		"  vec2 src = (uv - 0.5) / scale + 0.5;\n"
		"  vec4 squeezed = umbriel_sample(clamp(src, 0.0, 1.0));\n"
		// The band where the squash samples past the node's edge: how far
		// past, over the widest the box edge gets, 0 inside and 1 at the
		// edge. `edge_fade` blends it toward the pixel already there.
		"  vec2 edge = 0.5 * (1.0 / scale - 1.0);\n"
		"  vec2 over = max(max(-src, src - 1.0), vec2(0.0));\n"
		"  float m = clamp(max(over.x / max(edge.x, 1e-6),\n"
		"    over.y / max(edge.y, 1e-6)), 0.0, 1.0);\n"
		"  return mix(squeezed, umbriel_sample(uv), m * umbriel_edge_fade);\n"
		"}\n",
		"wlroots: squash",
	},
	[FX_ANIMATION_BUILTIN_ZOOM_IN - 1] = {
		"vec4 window(vec2 uv) {\n"
		"  float p = umbriel_clamped_progress;\n"
		"  float scale = 1.0 + 0.12 * (1.0 - p);\n"
		"  return umbriel_sample((uv - 0.5) / scale + 0.5);\n"
		"}\n",
		"wlroots: zoom in",
	},
	[FX_ANIMATION_BUILTIN_ZOOM_OUT - 1] = {
		"vec4 window(vec2 uv) {\n"
		"  float p = umbriel_clamped_progress;\n"
		"  float scale = 1.0 + 0.12 * p;\n"
		"  return umbriel_sample((uv - 0.5) / scale + 0.5);\n"
		"}\n",
		"wlroots: zoom out",
	},
};

_Static_assert(FX_ANIMATION_BUILTIN_COUNT - 1 ==
		sizeof(((struct wlr_gles2_renderer *)0)->anim_builtins) /
		sizeof(((struct wlr_gles2_renderer *)0)->anim_builtins[0]),
	"the renderer's built-in cache and enum fx_animation_builtin disagree");

struct wlr_fx_effect_shader *wlr_fx_effect_shader_get_builtin(
		struct wlr_renderer *renderer, enum fx_animation_builtin builtin) {
	if (renderer == NULL || !wlr_renderer_is_gles2(renderer)) {
		/* On Vulkan a built-in is not a program at all: the pass draws it
		 * from the slot's enum (render/vulkan/fx.c), so there is nothing to
		 * return here and nothing is missing */
		return NULL;
	}
	if (builtin <= FX_ANIMATION_BUILTIN_NONE ||
			builtin >= FX_ANIMATION_BUILTIN_COUNT) {
		return NULL;
	}

	struct wlr_gles2_renderer *gles2 = gles2_get_renderer(renderer);
	struct wlr_fx_effect_shader **cache =
		&gles2->anim_builtins[builtin - 1];
	if (*cache == NULL) {
		*cache = wlr_fx_effect_shader_create(renderer, FX_EFFECT_WINDOW,
			builtin_sources[builtin - 1].source,
			builtin_sources[builtin - 1].label);
	}
	return *cache;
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

	// A compositor builds its programs at startup, when the renderer has already
	// released the context it created them with. The call takes it for its own
	// length and puts back what was there, like every other renderer operation,
	// so creating a program from outside needs no EGL knowledge.
	struct wlr_gles2_renderer *gles2 = gles2_get_renderer(renderer);
	struct wlr_egl_context prev_ctx;
	if (!wlr_egl_make_current(gles2->egl, &prev_ctx)) {
		return NULL;
	}

	char *frag_src = fx_build_fragment_src(kind, source);
	if (frag_src == NULL) {
		wlr_egl_restore_context(&prev_ctx);
		return NULL;
	}
	GLuint program = link_program(gles2, fx_vertex_shader_src, frag_src, label);
	free(frag_src);
	if (program == 0) {
		wlr_egl_restore_context(&prev_ctx);
		return NULL;
	}

	struct wlr_fx_effect_shader *shader = calloc(1, sizeof(*shader));
	if (shader == NULL) {
		glDeleteProgram(program);
		wlr_egl_restore_context(&prev_ctx);
		return NULL;
	}
	*shader = (struct wlr_fx_effect_shader){
		.renderer = gles2,
		.kind = kind,
		.program = program,
		.refcount = 1,
	};
	wlr_egl_restore_context(&prev_ctx);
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
	if (shader->program != 0 && shader->renderer != NULL) {
		// Same as the creation: the program is deleted with the renderer's
		// context, which may not be current by now.
		struct wlr_egl_context prev_ctx;
		if (wlr_egl_make_current(shader->renderer->egl, &prev_ctx)) {
			glDeleteProgram(shader->program);
			wlr_egl_restore_context(&prev_ctx);
		}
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
	// A pass from another renderer is not this struct: reading it would take
	// the Vulkan pass' renderer as the GLES2 buffer's (the animation API is
	// GLES2-only, see design-decisions/renderer-divergences.md)
	if (!is_gles2_render_pass(render_pass)) {
		return NULL;
	}
	struct wlr_gles2_render_pass *pass = wl_container_of(render_pass, pass, base);
	return pass;
}

/* ---- Animation pass ---- */

/* ---- Animation pass ---- */

/* Apply a single animation effect: bind the shader, upload uniforms, sample
 * the current framebuffer, and draw over the box. */
void wlr_fx_render_pass_apply_effect(struct wlr_render_pass *wlr_pass,
		struct wlr_fx_effect_shader *shader,
		const struct fx_animation_parameters *params,
		const struct wlr_box *box);

struct gles2_animation_ctx {
	struct wlr_render_pass *wlr_pass;
	struct wlr_renderer *renderer;
};

/* Draw one slot over the node's box. A built-in slot has no program of its own:
 * this renderer owns one, compiled on first use (see
 * wlr_fx_effect_shader_get_builtin). */
static void gles2_apply_effect(struct wlr_render_pass *wlr_pass,
		struct wlr_fx_effect_shader *shader,
		const struct fx_animation_parameters *params,
		const struct wlr_box *box, const pixman_region32_t *clip);

static void gles2_draw_animation_slot(void *data, const struct fx_slot *slot,
		const struct wlr_box *box, const pixman_region32_t *clip) {
	struct gles2_animation_ctx *ctx = data;

	struct wlr_fx_effect_shader *shader = slot->shader;
	if (shader == NULL && slot->builtin != FX_ANIMATION_BUILTIN_NONE) {
		shader = wlr_fx_effect_shader_get_builtin(ctx->renderer,
			slot->builtin);
	}

	gles2_apply_effect(ctx->wlr_pass, shader, &slot->parameters, box, clip);
}

/* Apply a single animation effect: bind the shader, upload uniforms, sample
 * the current framebuffer, and draw over the box. The public entry point has
 * no clip: it draws over the whole box, which is what a caller that owns the
 * box already asks for. The scene's walk passes the node's visible region, so
 * a slot never reworks a pixel a node above it drew there. */
void wlr_fx_render_pass_apply_effect(struct wlr_render_pass *wlr_pass,
		struct wlr_fx_effect_shader *shader,
		const struct fx_animation_parameters *params,
		const struct wlr_box *box) {
	gles2_apply_effect(wlr_pass, shader, params, box, NULL);
}

static void gles2_apply_effect(struct wlr_render_pass *wlr_pass,
		struct wlr_fx_effect_shader *shader,
		const struct fx_animation_parameters *params,
		const struct wlr_box *box, const pixman_region32_t *clip) {
	struct wlr_gles2_render_pass *pass = wlr_fx_get_render_pass(wlr_pass);
	if (pass == NULL || shader == NULL) {
		return;
	}
	struct wlr_gles2_renderer *renderer = pass->buffer->renderer;
	int buf_w = pass->buffer->buffer->width;
	int buf_h = pass->buffer->buffer->height;

	/* Only the box is saved, not the whole framebuffer: a 400x300 window on a
	 * 1280x720 output copies a tenth of the pixels, and the copy is what an
	 * animated frame costs (measured: 6.4 ms of 7.4 ms per frame on llvmpipe
	 * with the whole buffer, see umbrella/tools/animation_cost.py). The box is
	 * clipped to the buffer here and the uv is taken from the clipped region,
	 * so a window hanging off the edge still samples the right texels —
	 * GL_CLAMP_TO_EDGE covers the part outside. */
	int cx1 = box->x < 0 ? 0 : box->x;
	int cy1 = box->y < 0 ? 0 : box->y;
	int cx2 = box->x + box->width > buf_w ? buf_w : box->x + box->width;
	int cy2 = box->y + box->height > buf_h ? buf_h : box->y + box->height;
	if (cx2 <= cx1 || cy2 <= cy1) {
		return;
	}
	int copy_w = cx2 - cx1;
	int copy_h = cy2 - cy1;

	/* The pixels to draw over: the box where it is on the buffer, and where
	 * the node itself is visible when the walk passes a clip. */
	pixman_region32_t region;
	pixman_region32_init_rect(&region, cx1, cy1, copy_w, copy_h);
	if (clip != NULL) {
		pixman_region32_intersect(&region, &region, clip);
	}
	if (pixman_region32_empty(&region)) {
		pixman_region32_fini(&region);
		return;
	}

	/* Capture the box into a texture. The copy has to have the read buffer's
	 * component count and not more: the target is an XRGB8888 dmabuf on some
	 * machines, which is a three-component framebuffer there, and a driver
	 * refuses to up-convert it into an RGBA texture (Mesa: "Unable to
	 * up-convert the component count") — the copy is then empty and the effect
	 * draws white over the node. Asking GL what it can read keeps the texture
	 * RGBA where the buffer is, and RGB where it is not, without guessing from
	 * the DRM format. */
	GLint read_format = GL_RGBA;
	glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &read_format);
	GLenum tex_format = read_format == GL_RGB ? GL_RGB : GL_RGBA;

	GLuint tex = 0;
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, tex_format, copy_w, copy_h, 0, tex_format,
		GL_UNSIGNED_BYTE, NULL);
	/* The box' y is already a row of this framebuffer: the pass draws with the
	 * scene's y flip in its projection matrix, so the framebuffer's row 0 is the
	 * scene's top row, which is also how the uv below reads it back. */
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, cx1, cy1, copy_w, copy_h);

	push_gles2_debug(renderer);
	glUseProgram(shader->program);

	/* Bind the snapshot texture to unit 0 */
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, tex);

	GLint tex_loc = glGetUniformLocation(shader->program, "umbriel_sample_tex");
	if (tex_loc >= 0) {
		glUniform1i(tex_loc, 0);
	}

	/* Upload uniforms */
	GLint time_loc = glGetUniformLocation(shader->program, "umbriel_time");
	if (time_loc >= 0) {
		glUniform4f(time_loc, 0.0f, 0.0f, 0.0f, 1.0f);
	}

	GLint progress_loc = glGetUniformLocation(shader->program, "umbriel_progress");
	if (progress_loc >= 0 && params) {
		glUniform1f(progress_loc, params->progress);
	}

	GLint clamped_loc = glGetUniformLocation(shader->program, "umbriel_clamped_progress");
	if (clamped_loc >= 0 && params) {
		glUniform1f(clamped_loc, params->linear_progress);
	}

	GLint pointer_loc = glGetUniformLocation(shader->program, "umbriel_pointer");
	if (pointer_loc >= 0) {
		glUniform2f(pointer_loc, 0.0f, 0.0f);
	}

	GLint scale_loc = glGetUniformLocation(shader->program, "umbriel_scale");
	if (scale_loc >= 0) {
		glUniform2f(scale_loc, 1.0f, 1.0f);
	}

	GLint expand_loc = glGetUniformLocation(shader->program, "umbriel_expand");
	if (expand_loc >= 0 && params) {
		glUniform2f(expand_loc, (float)params->expand, (float)params->expand);
	}

	GLint squash_loc = glGetUniformLocation(shader->program, "umbriel_squash");
	if (squash_loc >= 0 && params) {
		glUniform1f(squash_loc, params->squash);
	}

	GLint fade_loc = glGetUniformLocation(shader->program, "umbriel_edge_fade");
	if (fade_loc >= 0 && params) {
		glUniform1f(fade_loc, params->edge_fade);
	}

	/* Upload custom uniforms */
	if (params) {
		for (unsigned i = 0; i < params->uniform_count; i++) {
			const struct fx_uniform *u = &params->uniforms[i];
			GLint u_loc = glGetUniformLocation(shader->program, u->name);
			if (u_loc < 0) continue;

			switch (u->type) {
			case FX_UNIFORM_FLOAT:
				glUniform1fv(u_loc, u->count, u->floats);
				break;
			case FX_UNIFORM_VEC2:
				glUniform2fv(u_loc, u->count, u->floats);
				break;
			case FX_UNIFORM_VEC3:
				glUniform3fv(u_loc, u->count, u->floats);
				break;
			case FX_UNIFORM_VEC4:
				glUniform4fv(u_loc, u->count, u->floats);
				break;
			case FX_UNIFORM_INT:
				glUniform1iv(u_loc, u->count, u->ints);
				break;
			case FX_UNIFORM_BOOL:
				glUniform1iv(u_loc, u->count, u->ints);
				break;
			}
		}
	}

	/* Draw a quad for each rectangle of the region, in clip space. The
	 * renderer's other passes carry their y flip in the projection matrix,
	 * which this raw quad does not have: clip y grows the other way round from
	 * the scene's, so the box's top edge takes the smaller value. The texture
	 * read of the framebuffer keeps the scene's rows, which is why the uv stays
	 * as it was. The uv is taken from the copied box, not from the rectangle,
	 * so a partial draw samples the same texels the whole box would. */
	GLint pos_attrib = glGetAttribLocation(shader->program, "position");
	GLint uv_attrib = glGetAttribLocation(shader->program, "uv");

	glEnableVertexAttribArray(pos_attrib);
	glEnableVertexAttribArray(uv_attrib);

	int rects_len = 0;
	const pixman_box32_t *rects =
		pixman_region32_rectangles(&region, &rects_len);
	for (int i = 0; i < rects_len; i++) {
		const pixman_box32_t *rect = &rects[i];
		float x1 = 2.0f * rect->x1 / buf_w - 1.0f;
		float y1 = 2.0f * rect->y1 / buf_h - 1.0f;
		float x2 = 2.0f * rect->x2 / buf_w - 1.0f;
		float y2 = 2.0f * rect->y2 / buf_h - 1.0f;

		float uv_x1 = (float)(rect->x1 - cx1) / copy_w;
		float uv_y1 = (float)(rect->y1 - cy1) / copy_h;
		float uv_x2 = (float)(rect->x2 - cx1) / copy_w;
		float uv_y2 = (float)(rect->y2 - cy1) / copy_h;

		GLfloat verts[] = {
			x1, y1,   uv_x1, uv_y1,
			x2, y1,   uv_x2, uv_y1,
			x1, y2,   uv_x1, uv_y2,
			x2, y1,   uv_x2, uv_y1,
			x2, y2,   uv_x2, uv_y2,
			x1, y2,   uv_x1, uv_y2,
		};
		glVertexAttribPointer(pos_attrib, 2, GL_FLOAT, GL_FALSE,
			4 * sizeof(GLfloat), verts);
		glVertexAttribPointer(uv_attrib, 2, GL_FLOAT, GL_FALSE,
			4 * sizeof(GLfloat), verts + 2);
		glDrawArrays(GL_TRIANGLES, 0, 6);
	}

	glDisableVertexAttribArray(pos_attrib);
	glDisableVertexAttribArray(uv_attrib);

	glBindTexture(GL_TEXTURE_2D, 0);
	glDeleteTextures(1, &tex);

	pop_gles2_debug(renderer);
	pixman_region32_fini(&region);
}

void wlr_gles2_fx_end_animation(struct wlr_render_pass *wlr_pass,
		struct wlr_scene_output *scene_output) {
	struct wlr_gles2_render_pass *pass = wlr_fx_get_render_pass(wlr_pass);
	if (pass == NULL) {
		return;
	}

	struct gles2_animation_ctx ctx = {
		.wlr_pass = wlr_pass,
		.renderer = &pass->buffer->renderer->wlr_renderer,
	};
	fx_animation_walk(&scene_output->scene->tree.node,
		gles2_draw_animation_slot, &ctx);
}
