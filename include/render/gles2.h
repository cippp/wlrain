#ifndef RENDER_GLES2_H
#define RENDER_GLES2_H

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include <wlr/render/egl.h>
#include <wlr/render/gles2.h>
#include <wlr/render/interface.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/util/addon.h>
#include <wlr/util/log.h>

#include "render/egl.h"
#include "types/fx.h"
#include "wlr/types/fx/blur_data.h"
#include "wlr/types/fx/vignette.h"

// mesa ships old GL headers that don't include this type, so for distros that use headers from
// mesa we need to def it ourselves until they update.
// https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/23144
typedef void (GL_APIENTRYP PFNGLGETINTEGER64VEXTPROC) (GLenum pname, GLint64 *data);

// libglvnd ships old GL headers that don't include this constant:
// https://gitlab.freedesktop.org/glvnd/libglvnd/-/merge_requests/299
#define GL_PACK_ROW_LENGTH_NV 0x0D02

struct wlr_output;

struct wlr_gles2_pixel_format {
	uint32_t drm_format;
	// optional field, if empty then internalformat = format
	GLint gl_internalformat;
	GLint gl_format, gl_type;
};

struct wlr_gles2_tex_shader {
	GLuint program;
	GLint proj;
	GLint tex_proj;
	GLint tex;
	GLint alpha;
	GLint force_opaque;
	GLint pos_attrib;
	// The rounded programs can draw a mesh as well as a quad: the triangles
	// carry the texture coordinate in this attribute, and the shapes are
	// measured on the box point it came from, which tex_src recovers from it
	// (the source box, 0..1 of the frame). Zero on the plain programs, whose
	// shaders have neither.
	GLint uv_attrib;
	GLint mesh_space;
	GLint tex_src;
};

// A texture drawn as a triangle list: the position is the same 0..1 of the
// destination box the quad uses, and the texture coordinate is the mesh's own
// (there is no tex_proj: a mesh is not a rectangle to map a rect onto)
struct wlr_gles2_mesh_shader {
	GLuint program;
	GLint proj;
	GLint tex_proj;
	GLint tex;
	GLint alpha;
	GLint force_opaque;
	GLint pos_attrib;
	GLint uv_attrib;
};

// Effects (corner radii + clipped region cutout) need extra uniforms beyond
// what the plain quad/tex shaders have. size and position are in framebuffer
// coordinates. The clip_* uniforms describe the cutout hole.
struct wlr_gles2_fx_corners_locations {
	GLint size;
	GLint position;
	GLint radius_top_left;
	GLint radius_top_right;
	GLint radius_bottom_left;
	GLint radius_bottom_right;
	GLint clip_size;
	GLint clip_position;
	GLint clip_radius_top_left;
	GLint clip_radius_top_right;
	GLint clip_radius_bottom_left;
	GLint clip_radius_bottom_right;
	// The corner shape's exponent: 2 (the default) is a circle
	GLint squircle;
	// Vignette: (strength, inner, outer), see struct fx_vignette
	GLint vignette;
	// Film grain, see wlr_scene_rect_set_grain(). -1 in the programs that do
	// not carry it, which glUniform1f ignores.
	GLint grain;
	// The texture's colour filter: (saturation, brightness, contrast), see
	// struct fx_color_filter. -1 in the rect programs, which do not filter.
	GLint color_filter;
};

struct wlr_gles2_tex_round_shader {
	struct wlr_gles2_tex_shader base;
	struct wlr_gles2_fx_corners_locations corners;
};

// The gradient fill of a rect, in the gradient programs only (gradient.frag,
// prepended to the quad sources). uv is derived from gl_FragCoord with the offset
// and the (signed) scale, so the range is given in the renderer's own y
// direction: the scale's y is negative on GLES2, where gl_FragCoord counts up
// from the bottom.
struct wlr_gles2_gradient_locations {
	GLint kind;
	GLint colors_size;
	GLint colors;
	GLint uv_offset;
	GLint uv_scale;
	GLint angle;
	GLint origin;
	GLint blend;
};

struct wlr_gles2_quad_shader {
	GLuint program;
	GLint proj;
	GLint color;
	GLint pos_attrib;
	struct wlr_gles2_gradient_locations gradient;
};

struct wlr_gles2_quad_round_shader {
	GLuint program;
	GLint proj;
	GLint color;
	GLint pos_attrib;
	/* The mesh path (a warp): the triangles' uv, and the uniform that tells the
	 * fragment shader to measure its shapes in the box they came from */
	GLint uv_attrib;
	GLint mesh_space;
	struct wlr_gles2_gradient_locations gradient;
	struct wlr_gles2_fx_corners_locations corners;
};

// Dual-Kawase blur: blur1 downsamples, blur2 upsamples, both by two. Their
// extra uniforms are the blur radius and the size of a texel at half (blur1)
// or double (blur2) the source resolution. uv_min/uv_max clamp the samples to
// the part of the source that has actually been rendered.
struct wlr_gles2_blur_shader {
	GLuint program;
	GLint proj;
	GLint tex_proj;
	GLint tex;
	GLint pos_attrib;
	GLint radius;
	GLint halfpixel;
	GLint uv_min;
	GLint uv_max;
};

// The last upsample with the brightness/contrast/saturation/noise pass folded
// into it: the effects are per-pixel, so one fullscreen pass fewer gives the
// same pixels. The standalone shader is kept for the paths that do not run a
// chain at all (a cached backdrop).
struct wlr_gles2_blur_effects_tail_shader {
	struct wlr_gles2_blur_shader base;
	GLint brightness;
	GLint contrast;
	GLint saturation;
	GLint noise;
	GLint tint;
	GLint tint_amount;
	GLint adaptive;
	GLint adaptive_min;
	GLint adaptive_max;
};

// Offscreen buffers the dual-Kawase blur renders into, one set per output. They
// are all the size of that output's back buffer, so the blur can reuse the
// render pass projection matrix for them; the downscaling is done by the
// shaders (and by clipping to the already rendered part), not by allocating
// smaller buffers. Allocated on the first blur of an output.
struct wlr_gles2_fx_buffers {
	struct wlr_addon addon;
	struct wl_list link; // wlr_gles2_renderer.fx_buffers
	// The output they belong to, for the release counter below
	struct wlr_output *output;
	struct wl_listener output_frame;
	int width, height;
	// Whether an effect drew into these buffers since the last output frame,
	// and for how many frames in a row none did. A compositor that stops
	// drawing its blur nodes calls nothing in the renderer, so the frame
	// itself is the only place that can notice the effects are gone; after a
	// run of such frames the buffers are dropped and allocated again on the
	// next blur.
	bool used_this_frame;
	unsigned int disabled_frames;
	size_t allocated_bytes;

	// Ping-pong targets of the downsample/upsample passes
	struct wlr_buffer *effects_buffer;
	struct wlr_buffer *effects_buffer_swapped;

	// Copy of the pixels around a re-rendered blur (see
	// wlr_render_pass_save_region())
	struct wlr_buffer *saved_pixels_buffer;

	// Cached blurred backdrop of the output (the optimized blur node) plus the
	// clean unblurred source, so a partial-strength re-blur can start from it
	struct wlr_buffer *optimized_blur_buffer;
	struct wlr_buffer *optimized_no_blur_buffer;
	// Whether the two buffers above hold a backdrop rendered at this size. A
	// blur node must not sample them before that: the buffers are created
	// lazily, and they are empty again after an output resize.
	bool optimized_blur_valid;
};

// Returns the effect buffers of an output, creating them (and allocating the
// wlr_buffers at that size) when needed. NULL when the output has no allocator
// or the format is unsupported.
struct wlr_gles2_fx_buffers *wlr_gles2_fx_buffers_try_get(struct wlr_output *output,
	int width, int height);
void wlr_gles2_fx_buffers_destroy(struct wlr_gles2_fx_buffers *buffers);

// Whether the output has a cached optimized blur the blur nodes may sample.
// False until the optimized blur node has rendered its cache once at the
// output's current size (see wlr_render_pass_add_optimized_blur()).
bool wlr_gles2_fx_buffers_has_optimized_blur(struct wlr_output *output);

struct wlr_fx_effect_shader;

struct wlr_gles2_renderer {
	struct wlr_renderer wlr_renderer;

	struct wlr_egl *egl;
	int drm_fd;

	/* The programs that ship with wlroots for the animation slots
	 * (`wlr_fx_effect_shader_get_builtin()`), compiled by the first slot that
	 * asks for one and freed with the renderer: entry i is the program for
	 * builtin i + 1, i.e. FX_ANIMATION_BUILTIN_FADE_IN at 0. The size is
	 * FX_ANIMATION_BUILTIN_COUNT - 1 (checked in fx_effect.c). */
	struct wlr_fx_effect_shader *anim_builtins[6];

	struct wlr_drm_format_set shm_texture_formats;

	const char *exts_str;
	struct {
		bool KHR_debug;
		bool OES_egl_image_external;
		bool OES_egl_image;
		bool EXT_texture_type_2_10_10_10_REV;
		bool OES_texture_half_float_linear;
		bool EXT_texture_norm16;
		bool EXT_disjoint_timer_query;
		bool NV_pack_subimage;
	} exts;

	struct {
		PFNGLEGLIMAGETARGETTEXTURE2DOESPROC glEGLImageTargetTexture2DOES;
		PFNGLDEBUGMESSAGECALLBACKKHRPROC glDebugMessageCallbackKHR;
		PFNGLDEBUGMESSAGECONTROLKHRPROC glDebugMessageControlKHR;
		PFNGLPOPDEBUGGROUPKHRPROC glPopDebugGroupKHR;
		PFNGLPUSHDEBUGGROUPKHRPROC glPushDebugGroupKHR;
		PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC glEGLImageTargetRenderbufferStorageOES;
		PFNGLGETGRAPHICSRESETSTATUSKHRPROC glGetGraphicsResetStatusKHR;
		PFNGLGENQUERIESEXTPROC glGenQueriesEXT;
		PFNGLDELETEQUERIESEXTPROC glDeleteQueriesEXT;
		PFNGLQUERYCOUNTEREXTPROC glQueryCounterEXT;
		PFNGLGETQUERYOBJECTIVEXTPROC glGetQueryObjectivEXT;
		PFNGLGETQUERYOBJECTUI64VEXTPROC glGetQueryObjectui64vEXT;
		PFNGLGETINTEGER64VEXTPROC glGetInteger64vEXT;
	} procs;

	struct {
		struct wlr_gles2_quad_shader quad;
		struct wlr_gles2_quad_shader quad_gradient;
		struct wlr_gles2_tex_shader tex_rgba;
		struct wlr_gles2_tex_shader tex_rgbx;
		struct wlr_gles2_tex_shader tex_ext;
		struct wlr_gles2_mesh_shader tex_mesh;
		// The same triangles for a dma-buf, which is sampled through
		// samplerExternalOES and not through tex_mesh's sampler2D
		struct wlr_gles2_mesh_shader tex_mesh_ext;
		struct wlr_gles2_quad_round_shader quad_round;
		struct wlr_gles2_quad_round_shader quad_round_gradient;
		struct wlr_gles2_tex_round_shader tex_round_rgba;
		struct wlr_gles2_tex_round_shader tex_round_rgbx;
		struct wlr_gles2_blur_shader blur1;
		struct wlr_gles2_blur_shader blur2;
		// The box kind's in-place passes: same uniforms as blur1/blur2
		struct wlr_gles2_blur_shader blur_box;
		struct wlr_gles2_blur_effects_tail_shader blur2_effects;
		struct {
			GLuint program;
			GLint proj;
			GLint color;
			GLint pos_attrib;
			GLint uv_attrib;
			// 1 when the shadow is drawn through a mesh: its uv is the box-space
			// point, and the silhouette follows the shape (see box_shadow.frag)
			GLint mesh_space;
			GLint blur_sigma;
			GLint glow_range;
			GLint glow_power;
			// The same per-corner radii and cutout uniforms as the other fx
			// shaders, so the same lookup table describes it
			struct wlr_gles2_fx_corners_locations corners;
		} box_shadow;
	} shaders;

	struct wl_list buffers; // wlr_gles2_buffer.link
	struct wl_list textures; // wlr_gles2_texture.link
	struct wl_list fx_buffers; // wlr_gles2_fx_buffers.link

	// Test-only failures of the effects' error paths, set through
	// wlr_gles2_fx_set_failures_for_test() (render/fx_failures.h)
	bool fx_fail_effect_buffers;
	bool fx_fail_target_copies;

	// Tracy profiler context, set through wlr_gles2_tracy_gpu_context_new()
	// when TRACY_ENABLE is defined.
	void *tracy;
};

struct wlr_gles2_render_timer {
	struct wlr_render_timer base;
	struct wlr_gles2_renderer *renderer;
	struct timespec cpu_start;
	struct timespec cpu_end;
	GLuint id;
	GLint64 gl_cpu_end;
};

struct wlr_gles2_buffer {
	struct wlr_buffer *buffer;
	struct wlr_gles2_renderer *renderer;
	struct wl_list link; // wlr_gles2_renderer.buffers
	bool external_only;

	EGLImageKHR image;
	GLuint rbo;
	GLuint fbo;
	GLuint tex;

	struct wlr_addon addon;
};

struct wlr_gles2_texture {
	struct wlr_texture wlr_texture;
	struct wlr_gles2_renderer *renderer;
	struct wl_list link; // wlr_gles2_renderer.textures

	GLenum target;

	// If this texture is imported from a buffer, the texture does not own
	// these states. They cannot be destroyed along with the texture in this
	// case.
	GLuint tex;
	GLuint fbo;

	bool has_alpha;

	uint32_t drm_format; // for mutable textures only, used to interpret upload data
	struct wlr_gles2_buffer *buffer; // for DMA-BUF imports only
};

struct wlr_gles2_render_pass {
	struct wlr_render_pass base;
	struct wlr_gles2_buffer *buffer;
	float projection_matrix[9];
	struct wlr_egl_context prev_ctx;
	struct wlr_gles2_render_timer *timer;
	struct wlr_drm_syncobj_timeline *signal_timeline;
	uint64_t signal_point;
};

/* True when the pass was started by a GLES2 renderer. The effect-program API
 * (wlr_fx_*) is GLES2-only, so a pass from another renderer has to be refused
 * rather than read as this one - see design-decisions/renderer-divergences.md. */
bool is_gles2_render_pass(const struct wlr_render_pass *render_pass);

/* Draws the animation slots of @scene_output's scene over the pass: the uniform
 * and shader part is shared, the copy of the box and the draw are not. */
struct wlr_scene_output;
void wlr_gles2_fx_end_animation(struct wlr_render_pass *wlr_pass,
	struct wlr_scene_output *scene_output);

bool is_gles2_pixel_format_supported(const struct wlr_gles2_renderer *renderer,
	const struct wlr_gles2_pixel_format *format);
const struct wlr_gles2_pixel_format *get_gles2_format_from_drm(uint32_t fmt);
const struct wlr_gles2_pixel_format *get_gles2_format_from_gl(
	GLint gl_format, GLint gl_type, bool alpha);
void get_gles2_shm_formats(const struct wlr_gles2_renderer *renderer,
	struct wlr_drm_format_set *out);

GLuint gles2_buffer_get_fbo(struct wlr_gles2_buffer *buffer);

struct wlr_gles2_renderer *gles2_get_renderer(
	struct wlr_renderer *wlr_renderer);
struct wlr_gles2_render_timer *gles2_get_render_timer(
	struct wlr_render_timer *timer);
struct wlr_gles2_texture *gles2_get_texture(
	struct wlr_texture *wlr_texture);
struct wlr_gles2_buffer *gles2_buffer_get_or_create(struct wlr_gles2_renderer *renderer,
	struct wlr_buffer *wlr_buffer);

struct wlr_texture *gles2_texture_from_buffer(struct wlr_renderer *wlr_renderer,
	struct wlr_buffer *buffer);
void gles2_texture_destroy(struct wlr_gles2_texture *texture);

void push_gles2_debug_(struct wlr_gles2_renderer *renderer,
	const char *file, const char *func);
#define push_gles2_debug(renderer) push_gles2_debug_(renderer, _WLR_FILENAME, __func__)
void pop_gles2_debug(struct wlr_gles2_renderer *renderer);

struct wlr_gles2_render_pass *begin_gles2_buffer_pass(struct wlr_gles2_buffer *buffer,
	struct wlr_egl_context *prev_ctx, struct wlr_gles2_render_timer *timer,
	struct wlr_drm_syncobj_timeline *signal_timeline, uint64_t signal_point);

// Visual effects: rounded corners (per-corner radii) and a clipped-region
// cutout. Coordinates are in framebuffer pixels. The underlying pass must be
// a wlr_gles2 pass (see wlr_renderer_is_gles2). When both the radii and the
// clipped region are empty/zero, these are equivalent to the plain
// wlr_render_pass_add_rect/wlr_render_pass_add_texture.
struct wlr_gles2_fx_options {
	struct fx_corner_fradii corners; // per-corner radii, 0 = square corner
	struct clipped_fregion clipped_region; // cutout hole, 0 radii/box = no hole
	// The shape of every corner above: 0 or 2 is a circle (the default), a
	// larger exponent a superellipse that bulges towards the diagonal and still
	// fits the corner's square. Shared by the box and the cutout.
	float squircle;
	// Darken the draw towards the edges of its box, see struct fx_vignette
	struct fx_vignette vignette;
	// Film grain over the colour, 0 = off (see wlr_render_rect_options.grain)
	float grain;
	// The texture's colour bent before it is blended, see struct fx_color_filter
	struct fx_color_filter color_filter;
	// empty it is the drawn box. Needed when the drawn box is bigger than the
	// effect's area, e.g. the blur, which maps a whole-output texture 1:1 and
	// still has to round the corners of the node it was drawn for.
	struct wlr_box clip_box;
};

void wlr_gles2_render_pass_add_fx_rect(struct wlr_render_pass *wlr_pass,
	const struct wlr_render_rect_options *options,
	const struct wlr_gles2_fx_options *fx);
void wlr_gles2_render_pass_add_fx_texture(struct wlr_render_pass *wlr_pass,
	const struct wlr_render_texture_options *options,
	const struct wlr_gles2_fx_options *fx);

#endif
