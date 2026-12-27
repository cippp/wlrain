/*
 * This an unstable interface of wlroots. No guarantees are made regarding the
 * future consistency of this API.
 */
#ifndef WLR_USE_UNSTABLE
#error "Add -DWLR_USE_UNSTABLE to enable unstable wlroots features"
#endif

#ifndef WLR_RENDER_PASS_H
#define WLR_RENDER_PASS_H

#include <pixman.h>
#include <stdint.h>
#include <wayland-server-core.h>
#include <wlr/render/color.h>
#include <wlr/types/fx/blur_data.h>
#include <wlr/types/fx/clipped_region.h>
#include <wlr/types/fx/color_filter.h>
#include <wlr/types/fx/gradient.h>
#include <wlr/types/fx/mesh.h>
#include <wlr/types/fx/vignette.h>
#include <wlr/util/box.h>

struct wlr_renderer;
struct wlr_buffer;

/**
 * A render pass accumulates drawing operations until submitted to the GPU.
 */
struct wlr_render_pass;

/**
 * An object that can be queried after a render to get the duration of the render.
 */
struct wlr_render_timer;

struct wlr_buffer_pass_options {
	/* Timer to measure the duration of the render pass */
	struct wlr_render_timer *timer;
	/* Color transform to apply to the output of the render pass.
	 * Leave NULL to indicate the default transform (Gamma 2.2 encoding for
	 * sRGB monitors) */
	struct wlr_color_transform *color_transform;

	/* Signal a timeline synchronization point when the render pass completes.
	 *
	 * When a compositor provides a signal timeline, the renderer may skip
	 * implicit signal synchronization.
	 *
	 * Support for this feature is advertised by features.timeline in
	 * struct wlr_renderer.
	 */
	struct wlr_drm_syncobj_timeline *signal_timeline;
	uint64_t signal_point;
};

/**
 * Begin a new render pass with the supplied destination buffer.
 *
 * Callers must call wlr_render_pass_submit() once they are done with the
 * render pass.
 */
struct wlr_render_pass *wlr_renderer_begin_buffer_pass(struct wlr_renderer *renderer,
	struct wlr_buffer *buffer, const struct wlr_buffer_pass_options *options);

/**
 * Submit the render pass.
 *
 * The render pass cannot be used after this function is called.
 */
bool wlr_render_pass_submit(struct wlr_render_pass *render_pass);

/**
 * Blend modes.
 */
enum wlr_render_blend_mode {
	/* Pre-multiplied alpha (default) */
	WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
	/* Blending is disabled */
	WLR_RENDER_BLEND_MODE_NONE,
};

/**
 * Filter modes.
 */
enum wlr_scale_filter_mode {
	/* bilinear texture filtering (default) */
	WLR_SCALE_FILTER_BILINEAR,
	/* nearest texture filtering */
	WLR_SCALE_FILTER_NEAREST,
};

struct wlr_render_texture_options {
	/* Source texture */
	struct wlr_texture *texture;
	/* Source coordinates, leave empty to render the whole texture */
	struct wlr_fbox src_box;
	/* Destination coordinates, width/height default to the texture size */
	struct wlr_box dst_box;
	/* Opacity between 0 (transparent) and 1 (opaque), leave NULL for opaque */
	const float *alpha;
	/* Lift the texture's own alpha toward opaque: 0 or NULL leaves it alone,
	 * 1 draws pixels whose alpha is at least 0.5 as opaque. Pixels below 0.5
	 * keep their alpha, so transparent corners and faint shadows stay see-through */
	const float *force_opaque;
	/* Clip region, leave NULL to disable clipping */
	const pixman_region32_t *clip;
	/* Transform applied to the source texture */
	enum wl_output_transform transform;
	/* Filtering */
	enum wlr_scale_filter_mode filter_mode;
	/* Blend mode */
	enum wlr_render_blend_mode blend_mode;
	/* Transfer function the source texture is encoded with */
	enum wlr_color_transfer_function transfer_function;
	/* Primaries describing the color volume of the source texture */
	const struct wlr_color_primaries *primaries;
	/* Color encoding of the source texture for YCbCr conversion to RGB */
	enum wlr_color_encoding color_encoding;
	/* Color range of the source texture */
	enum wlr_color_range color_range;
	/* Default: 1.0 */
	const float *luminance_multiplier;

	/* Wait for a timeline synchronization point before texturing.
	 *
	 * When a compositor provides a wait timeline, the renderer may skip
	 * implicit wait synchronization.
	 *
	 * Support for this feature is advertised by features.timeline in
	 * struct wlr_renderer.
	 */
	struct wlr_drm_syncobj_timeline *wait_timeline;
	uint64_t wait_point;

	/* Rounded corners of the destination box: per-corner radii in output
	 * buffer pixels, already mapped for the output transform. All zero (the
	 * default) for square corners. */
	struct fx_corner_fradii corners;
	/* The shape of those corners: 0 or 2 (the default) is a circle, a larger
	 * exponent a superellipse — |x|^n + |y|^n <= 1 — that reaches further
	 * along the diagonal and still fits the corner's radius box. It shapes the
	 * cutout below as well. */
	float squircle;
	/* Area cut out of the destination box, in output buffer pixels. An empty
	 * area (the default) means no cutout. */
	struct clipped_fregion clipped_region;
	/* The texture's colour bent before it is blended. NULL (the default) or a
	 * filter whose three knobs are 1 leaves it alone. */
	const struct fx_color_filter *color_filter;
	/* The triangles the texture is drawn with, instead of the destination box's
	 * quad: a warp's mesh. NULL (the default) is the quad, and the corner radii
	 * and the cutout above belong to the quad path — a mesh is a shape of its
	 * own and is drawn as it is given. */
	const struct wlr_fx_mesh *mesh;
};

/**
 * Render a texture.
 */
void wlr_render_pass_add_texture(struct wlr_render_pass *render_pass,
	const struct wlr_render_texture_options *options);

/**
 * A color value.
 *
 * Each channel has values between 0 and 1 inclusive. The R, G, B
 * channels need to be pre-multiplied by A.
 */
struct wlr_render_color {
	float r, g, b, a;
};

struct wlr_render_rect_options {
	/* Rectangle coordinates */
	struct wlr_box box;
	/* Source color, used when gradient is NULL */
	struct wlr_render_color color;
	/* Gradient fill, drawn instead of the color. Its range is relative to the
	 * box: { 0, 0, box.width, box.height } covers the whole rectangle. NULL
	 * (the default) fills with the color. */
	const struct fx_gradient *gradient;
	/* Clip region, leave NULL to disable clipping */
	const pixman_region32_t *clip;
	/* Blend mode */
	enum wlr_render_blend_mode blend_mode;
	/* Rounded corners of the box: per-corner radii in output buffer pixels,
	 * already mapped for the output transform. All zero (the default) for a
	 * plain rectangle. */
	struct fx_corner_fradii corners;
	/* The shape of those corners, as in wlr_render_texture_options: 0 or 2 (the
	 * default) is a circle, larger is a superellipse. */
	float squircle;
	/* Area cut out of the box (e.g. the hole of a rounded border), in output
	 * buffer pixels. An empty area (the default) means no cutout. */
	struct clipped_fregion clipped_region;
	/* Darken the rect towards the edges of its box: strength 0 (the default)
	 * is off and leaves the color alone. The box is the rect's, so a vignette
	 * over the whole screen is a fullscreen rect. */
	struct fx_vignette vignette;
	/* Film grain over the colour: a static per-pixel noise of up to ±grain/2 in
	 * display values, added to rgb (premultiplied, so scaled by alpha). 0 (the
	 * default) is off and leaves the colour alone; clamped to 0..1. */
	float grain;
	/* The triangles the rect is drawn with, instead of its box's quad: a warp's
	 * mesh. Unlike the texture's, the rect's uv is not a texture coordinate but
	 * the point of the box the vertex came from — the corners, the cutout, the
	 * vignette and the gradient are measured on the box the rect was, so they
	 * travel with it instead of staying where the quad used to be. NULL (the
	 * default) is the quad. */
	const struct wlr_fx_mesh *mesh;
};

/**
 * Render a rectangle.
 */
void wlr_render_pass_add_rect(struct wlr_render_pass *render_pass,
	const struct wlr_render_rect_options *options);

/**
 * A box shadow: the soft, blurred outline a window casts on what is behind it.
 *
 * `base.box` is the box the shadow is cast from, not the area it covers: the
 * shadow is drawn over that box, grown by the blur on each side, which is why
 * a caller sizes the node like that (dwl grows the shadow node by the sigma).
 * The shadow is cut out where `base.clipped_region` is, so it does not show
 * under the window it belongs to, and `base.corners` rounds it like the window
 * it belongs to.
 */
struct wlr_box_shadow_options {
	struct wlr_render_rect_options base;
	/* Standard deviation of the Gaussian falloff, in output buffer pixels.
	 * Leave 0 for a plain rounded rect (wlr_render_pass_add_box_shadow then
	 * draws nothing, unless glow_range and glow_power are set). */
	float blur_sigma;
	/* A glow ring instead of the shadow. It is drawn over the same box, with
	 * the box the glow belongs to at base.box inset by glow_range on each
	 * side; the light is strongest at the edge and fades out at glow_range
	 * pixels, as base.color's alpha raised to glow_power. Leave either at 0
	 * to draw the box shadow as usual. */
	float glow_range;
	float glow_power;
};

/**
 * Render a box shadow. Renderers without a shadow implementation ignore it.
 */
void wlr_render_pass_add_box_shadow(struct wlr_render_pass *render_pass,
	const struct wlr_box_shadow_options *options);

struct wlr_output;

/**
 * A blur of what is already in the pass' buffer, drawn over `base.dst_box`.
 *
 * The source is the current content of that buffer, so the caller has to draw
 * the blur before anything that must not appear in it: dwl keeps the blur node
 * below the surface whose backdrop it blurs. The result is rounded and cut like
 * any other draw (`base.corners`, `base.clipped_region`), and only the node's
 * region (`base.clip`) is affected.
 *
 * `output` is where the offscreen buffers of the effect live: they come from
 * the output's allocator and die with it.
 */
struct wlr_blur_options {
	struct wlr_render_texture_options base;
	/* Parameters of the dual-Kawase chain: the number of passes, the radius and
	 * the post-blur effects (see wlr/types/fx/blur_data.h). */
	const struct blur_data *blur_data;
	/* 0 disables the effect entirely; 1 is the strength the parameters were
	 * tuned for. In between, fewer passes and a smaller radius are used, so the
	 * cost follows the effect. */
	float blur_strength;
	/* Sample the cached backdrop of the optimized blur node (wlr_scene's
	 * OPTIMIZED_BLUR) instead of blurring the pass' own buffer; below full
	 * strength the clean source saved with the cache is re-blurred. */
	bool use_optimized_blur;
};

void wlr_render_pass_add_blur(struct wlr_render_pass *render_pass,
	const struct wlr_blur_options *options, struct wlr_output *output);

/**
 * Refresh the cached blurred backdrop of an output: blur the pass' buffer over
 * `base.dst_box` and keep the result, together with the clean source, so that
 * blur nodes can sample it instead of blurring again. Returns true when the
 * cache holds a valid backdrop afterwards.
 */
struct wlr_blur_cache_options {
	struct wlr_render_texture_options base;
	const struct blur_data *blur_data;
};

bool wlr_render_pass_add_optimized_blur(struct wlr_render_pass *render_pass,
	const struct wlr_blur_cache_options *options, struct wlr_output *output);

/**
 * Copy `region` of the pass' buffer aside, so that wlr_render_pass_restore_region()
 * can put it back.
 *
 * A blur samples further out than the box it draws, so re-rendering it costs the
 * pixels around it their content even though they did not change; holding a
 * copy of them keeps the result identical outside the damage.
 */
void wlr_render_pass_save_region(struct wlr_render_pass *render_pass,
	const pixman_region32_t *region, struct wlr_output *output);
void wlr_render_pass_restore_region(struct wlr_render_pass *render_pass,
	const pixman_region32_t *region, struct wlr_output *output);

#endif
