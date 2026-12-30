/*
 * This an unstable interface of wlroots. No guarantees are made regarding the
 * future consistency of this API.
 */
#ifndef WLR_USE_UNSTABLE
#error "Add -DWLR_USE_UNSTABLE to enable unstable wlroots features"
#endif

#ifndef WLR_TYPES_WLR_SCENE_H
#define WLR_TYPES_WLR_SCENE_H

/**
 * The scene-graph API provides a declarative way to display surfaces. The
 * compositor creates a scene, adds surfaces, then renders the scene on
 * outputs.
 *
 * The scene-graph API only supports basic 2D composition operations (like the
 * KMS API or the Wayland protocol does). For anything more complicated,
 * compositors need to implement custom rendering logic.
 */

#include <pixman.h>
#include <time.h>
#include <wayland-server-core.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/util/addon.h>
#include <wlr/types/fx/blur_data.h>
#include <wlr/types/fx/clipped_region.h>
#include <wlr/types/fx/gradient.h>
#include <wlr/types/fx/vignette.h>
#include <wlr/types/fx/warp.h>
#include <wlr/util/box.h>
#include <wlr/util/edges.h>

struct wlr_output;
struct wlr_output_layout;
struct wlr_output_layout_output;
struct wlr_xdg_surface;
struct wlr_layer_surface_v1;
struct wlr_drag_icon;
struct wlr_surface;

struct wlr_scene_node;
struct wlr_scene_buffer;
struct wlr_scene_output_layout;

struct wlr_presentation;
struct wlr_linux_dmabuf_v1;
struct wlr_gamma_control_manager_v1;
struct wlr_color_manager_v1;
struct wlr_output_state;

typedef bool (*wlr_scene_buffer_point_accepts_input_func_t)(
	struct wlr_scene_buffer *buffer, double *sx, double *sy);

typedef void (*wlr_scene_buffer_iterator_func_t)(
	struct wlr_scene_buffer *buffer, int sx, int sy, void *user_data);

enum wlr_scene_node_type {
	WLR_SCENE_NODE_TREE,
	WLR_SCENE_NODE_RECT,
	WLR_SCENE_NODE_BUFFER,
	WLR_SCENE_NODE_BLUR,
	WLR_SCENE_NODE_OPTIMIZED_BLUR,
	WLR_SCENE_NODE_SHADOW,
};

/** A node is an object in the scene. */
struct wlr_scene_node {
	enum wlr_scene_node_type type;
	struct wlr_scene_tree *parent;

	struct wl_list link; // wlr_scene_tree.children

	bool enabled;
	/* A node that is drawn like any other but that no pointer event lands on:
	 * an overlay over the whole screen is a picture, not something to click.
	 * Hit-testing (`wlr_scene_node_at()`) walks past it to what is below. */
	bool accepts_input;
	int x, y; // relative to parent

	struct {
		struct wl_signal destroy;
	} events;

	void *data;

	struct wlr_addon_set addons;

	struct {
		pixman_region32_t visible;
	} WLR_PRIVATE;
};

enum wlr_scene_debug_damage_option {
	WLR_SCENE_DEBUG_DAMAGE_NONE,
	WLR_SCENE_DEBUG_DAMAGE_RERENDER,
	WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT
};

/** A sub-tree in the scene-graph. */
struct wlr_scene_tree {
	struct wlr_scene_node node;

	struct wl_list children; // wlr_scene_node.link

	struct {
		struct wlr_box bounding_box;
		bool bounding_box_valid;
	} WLR_PRIVATE;
};

/** The root scene-graph node. */
struct wlr_scene {
	struct wlr_scene_tree tree;

	struct wl_list outputs; // wlr_scene_output.link

	// May be NULL
	struct wlr_linux_dmabuf_v1 *linux_dmabuf_v1;
	struct wlr_gamma_control_manager_v1 *gamma_control_manager_v1;
	struct wlr_color_manager_v1 *color_manager_v1;

	bool restack_xwayland_surfaces;

	struct {
		struct wl_listener linux_dmabuf_v1_destroy;
		struct wl_listener gamma_control_manager_v1_destroy;
		struct wl_listener gamma_control_manager_v1_set_gamma;
		struct wl_listener color_manager_v1_destroy;

		enum wlr_scene_debug_damage_option debug_damage_option;
		bool direct_scanout;
		bool calculate_visibility;
		bool highlight_transparent_region;
	} WLR_PRIVATE;

	// The shape of the rounded corners the scene draws: 2.0 (the default) is a
	// circle, larger is a superellipse that bulges towards the diagonal and still
	// fits the corner's square (4 to 8 look like a display's corners). Set with
	// wlr_scene_set_corner_squircle().
	float corner_squircle;

	// Parameters of every blur node of this scene. Zeroed (= no blur) until
	// wlr_scene_set_blur_data() is called. Appended after the upstream fields,
	// so their offsets stay what upstream's headers say (see test/abi.c).
	struct blur_data blur_data;

	// Every blur cache of the scene, so a parameter change invalidates the
	// handful of nodes that cache without walking the tree
	struct wl_list optimized_blur_nodes; // wlr_scene_optimized_blur.link

	// Every blur node of the scene. A parameter change is drawn again by each
	// of them, and their boxes are what has to be damaged: the rest of the tree
	// did not change.
	struct wl_list blur_nodes; // wlr_scene_blur.link

	// The corners every xdg popup of this scene is drawn with. Zeroed (= square)
	// until wlr_scene_set_popup_corner_radii() is called.
	struct fx_corner_radii popup_corners;

	// Every popup the scene lays out, so that a new set of radii reaches the
	// menus already on screen without walking the tree
	struct wl_list popup_xdg_surfaces; // wlr_scene_xdg_surface.popup_link
};

/** A scene-graph node displaying a single surface. */
struct wlr_scene_surface {
	struct wlr_scene_buffer *buffer;
	struct wlr_surface *surface;

	struct {
		struct wlr_box clip;

		// The backdrop blur of ext-background-effect-v1, if the surface asked for
		// one: a blur node below the surface's content, kept in step with the
		// committed region by the scene (types/scene/surface.c)
		struct wlr_scene_blur *background_effect;
		struct wl_listener background_effect_destroy;

		struct wlr_addon addon;

		struct wl_listener outputs_update;
		struct wl_listener output_sample;
		struct wl_listener frame_done;
		struct wl_listener surface_destroy;
		struct wl_listener surface_commit;
	} WLR_PRIVATE;
};

/** A scene-graph node displaying a rectangle: a color, or a gradient */
struct wlr_scene_rect {
	struct wlr_scene_node node;
	int width, height;
	float color[4];

	// Per-corner radii in logical pixels, 0 = square corner
	struct fx_corner_radii corners;
	// Node-relative hole cut out of the rect when rendering
	struct clipped_region clipped_region;
	// Darkened towards the edges of the rect's box, 0 strength = off (see
	// wlr_scene_rect_set_vignette())
	struct fx_vignette vignette;
	// Film grain over the rect's colour: 0 (the default) is off and leaves
	// the colour alone (see wlr_scene_rect_set_grain())
	float grain;

	// The gradient, drawn instead of `color` when `has_gradient` is set: the
	// last call wins between wlr_scene_rect_set_color() and
	// wlr_scene_rect_set_gradient(). `gradient.colors` points into
	// `gradient_colors`, so the node owns its stops (the setter copies them).
	// Unlike scenefx, which grows a fill union here, the fields are appended:
	// the offset of `color` is part of the ABI test (see test/abi.c).
	bool has_gradient;
	struct fx_gradient gradient;
	float gradient_colors[FX_GRADIENT_MAX_COLORS * 4];

	// The warp it is drawn through, if any (see wlr_scene_rect_set_warp()), where
	// the rect sits in that warp's space, and the bounds it covered on the last
	// frame, for the refresh's damage
	struct wlr_fx_warp *warp;
	int warp_x, warp_y;
	struct wlr_box warp_damage;

	// Per-node corner exponent, 0 = the scene's (see
	// wlr_scene_rect_set_squircle())
	float squircle;
};

/**
 * A node blurring whatever is already drawn below it in the scene-graph and
 * drawing the result over its own box. The blur is read from the output's
 * buffer, so the node has to be drawn (i.e. placed) before anything that must
 * not appear in the blur.
 *
 * The blur parameters are the scene's (wlr_scene_set_blur_data): with 0 passes
 * or a 0 radius the node draws nothing.
 */
struct wlr_scene_blur {
	struct wlr_scene_node node;
	int width, height;

	// Per-corner radii in logical pixels, 0 = square corner
	struct fx_corner_radii corners;
	// Node-relative hole cut out of the blur when rendering
	struct clipped_region clipped_region;

	float alpha;
	// Scaling of the blur, 1.0 = the full effect, 0.0 = none
	float strength;

	// Per-node blur parameters, when set (see wlr_scene_blur_set_blur_data()):
	// the scene's wlr_scene_set_blur_data() values apply otherwise
	struct blur_data blur_data;
	bool has_blur_data;

	// Adaptive shading per node: 0 (the default) is off; adaptive_min (dark
	// backdrop) and adaptive_max (bright one) are the brightness factors
	// (see wlr_scene_blur_set_adaptive())
	float adaptive;
	float adaptive_min;
	float adaptive_max;

	bool should_only_blur_bottom_layer;
	struct wlr_scene_buffer *transparency_mask_source;

	// The scene's list of blur nodes: a parameter change has to damage every
	// one of them, and finding them by walking the tree costs the tree
	struct wl_list link; // wlr_scene.blur_nodes

	// The warp it is drawn through, if any (see wlr_scene_blur_set_warp()),
	// where the blur sits in that warp's space, and the bounds it covered on
	// the last frame, for the refresh's damage
	struct wlr_fx_warp *warp;
	int warp_x, warp_y;
	struct wlr_box warp_damage;

	// Per-node corner exponent, 0 = the scene's (see
	// wlr_scene_blur_set_squircle())
	float squircle;
};

/**
 * A cache for the blurred background of a whole output, so that tiled windows
 * can sample it instead of re-blurring the backdrop every frame.
 */
struct wlr_scene_optimized_blur {
	struct wlr_scene_node node;
	int width, height;

	bool dirty;

	// The scene's list of caches: a parameter change has to invalidate every
	// one of them, and finding them by walking the tree costs the tree
	struct wl_list link; // wlr_scene.optimized_blur_nodes
};

/**
 * A drop shadow drawn below a window: an analytic box shadow (madebyevan
 * algorithm), no offscreen rendering needed.
 */
struct wlr_scene_shadow {
	struct wlr_scene_node node;
	int width, height;
	// How far the shadow is moved from its box, in scene pixels (0, 0 = the
	// old centered shadow); the clipped region stays where it is
	int offset_x, offset_y;

	// Per-corner radii in logical pixels, 0 = square corner
	struct fx_corner_radii corners;
	float blur_sigma;
	// When glow_range > 0 and glow_power > 0 the node draws a glow ring
	// instead of a shadow (see wlr_scene_shadow_set_glow()); the node box is
	// the window grown by glow_range on each side
	float glow_range;
	float glow_power;
	float color[4];

	// Node-relative hole cut out of the shadow (e.g. to clip it to a monitor)
	struct clipped_region clipped_region;

	// The warp it is drawn through, if any (see wlr_scene_shadow_set_warp()),
	// and where its top-left sits in the warp's own space
	struct wlr_fx_warp *warp;
	int warp_x, warp_y;
	// The hull of the deformed grid, kept from one frame to the next so a move
	// damages where the shadow was as well as where it is
	struct wlr_box warp_damage;

	// Per-node corner exponent, 0 = the scene's (see
	// wlr_scene_shadow_set_squircle())
	float squircle;
};

struct wlr_scene_outputs_update_event {
	struct wlr_scene_output **active;
	size_t size;
};

struct wlr_scene_output_sample_event {
	struct wlr_scene_output *output;
	bool direct_scanout;
	struct wlr_drm_syncobj_timeline *release_timeline;
	uint64_t release_point;
};

struct wlr_scene_frame_done_event {
	struct wlr_scene_output *output;
	struct timespec when;
};

/** A scene-graph node displaying a buffer */
struct wlr_scene_buffer {
	struct wlr_scene_node node;

	// May be NULL
	struct wlr_buffer *buffer;

	struct {
		struct wl_signal outputs_update; // struct wlr_scene_outputs_update_event
		struct wl_signal output_sample; // struct wlr_scene_output_sample_event
		struct wl_signal frame_done; // struct wlr_scene_frame_done_event
	} events;

	// May be NULL
	wlr_scene_buffer_point_accepts_input_func_t point_accepts_input;

	/**
	 * The output that the largest area of this buffer is displayed on.
	 * This may be NULL if the buffer is not currently displayed on any
	 * outputs.
	 */
	struct wlr_scene_output *primary_output;

	float opacity;
	enum wlr_scale_filter_mode filter_mode;
	struct wlr_fbox src_box;
	int dst_width, dst_height;
	enum wl_output_transform transform;
	pixman_region32_t opaque_region;
	enum wlr_color_transfer_function transfer_function;
	enum wlr_color_named_primaries primaries;
	enum wlr_color_encoding color_encoding;
	enum wlr_color_range color_range;

	struct {
		uint64_t active_outputs;
		struct wlr_texture *texture;
		struct wlr_linux_dmabuf_feedback_v1_init_options prev_feedback_options;

		bool own_buffer;
		int buffer_width, buffer_height;
		bool buffer_is_opaque;

		struct wlr_drm_syncobj_timeline *wait_timeline;
		uint64_t wait_point;

		struct wl_listener buffer_release;
		struct wl_listener renderer_destroy;

		// True if the underlying buffer is a wlr_single_pixel_buffer_v1
		bool is_single_pixel_buffer;
		// If is_single_pixel_buffer is set, contains the color of the buffer
		// as {R, G, B, A} where the max value of each component is UINT32_MAX
		uint32_t single_pixel_buffer_color[4];
	} WLR_PRIVATE;

	// Per-corner radii in logical pixels, 0 = square corner. Appended after the
	// upstream fields, so their offsets stay what upstream's headers say (see
	// test/abi.c).
	struct fx_corner_radii corners;
	// The buffer's colour filter, all knobs 1 (untouched) until
	// wlr_scene_buffer_set_color_filter() is called (see struct
	// fx_color_filter).
	struct fx_color_filter color_filter;
	// 0 leaves the buffer's own alpha alone; 1 draws pixels whose alpha is at
	// least half as opaque (see wlr_scene_buffer_set_force_opaque)
	float force_opaque;
	// The model that deforms this buffer (see struct wlr_fx_warp), or NULL (the
	// default) for the plain rectangle draw. The node does not own it, and the
	// model's coordinates are the buffer's own pixels; it is drawn as a grid of
	// triangles, so a deformed buffer is a shape, not a box.
	struct wlr_fx_warp *warp;
	// The warp's bounds when the last frame was drawn, in the buffer's pixels:
	// what has to be damaged along with the new bounds when the model moves
	struct wlr_box warp_damage;
	// Where the buffer's top-left sits in the model's own space, in pixels:
	// 0,0 for a buffer that is the whole of the model (see
	// wlr_scene_buffer_set_warp_at())
	int warp_x, warp_y;

	// Per-node corner exponent, 0 = the scene's (see
	// wlr_scene_buffer_set_squircle())
	float squircle;
};

/**
 * Draw a buffer through a warp model instead of as its box's quad.
 *
 * The caller owns the model: it sets its geometry to the buffer's size, grabs and
 * releases its points, and steps it once per frame (see struct wlr_fx_warp).
 * After every step it calls wlr_scene_buffer_warp_refresh() so the pixels the
 * patch left and the ones it moved to are damaged.
 *
 * A NULL model draws the buffer as before, which is the only path a compositor
 * without the effects takes.
 */
void wlr_scene_buffer_set_warp(struct wlr_scene_buffer *scene_buffer,
	struct wlr_fx_warp *warp);

/**
 * The same, for a buffer that is a part of the model: `x` and `y` are where its
 * top-left sits in the model's own space, as `wlr_scene_rect_set_warp()` takes
 * them. The buffer is then drawn through the field of that part of the patch,
 * not through the whole patch squeezed into its box — the bar's title is a
 * buffer above the window's body, inside the model the whole window is drawn
 * through.
 *
 * wlr_scene_buffer_set_warp() is this call at (0, 0).
 */
void wlr_scene_buffer_set_warp_at(struct wlr_scene_buffer *scene_buffer,
	struct wlr_fx_warp *warp, int x, int y);

/**
 * Damage what the warp model has moved across since the last frame.
 *
 * Call it after stepping the model; doing nothing on a buffer with no model.
 */
void wlr_scene_buffer_warp_refresh(struct wlr_scene_buffer *scene_buffer);

/** A viewport for an output in the scene-graph */
struct wlr_scene_output {
	struct wlr_output *output;
	struct wl_list link; // wlr_scene.outputs
	struct wlr_scene *scene;
	struct wlr_addon addon;

	struct wlr_damage_ring damage_ring;

	int x, y;

	struct {
		struct wl_signal destroy;
	} events;

	struct {
		pixman_region32_t pending_commit_damage;

		uint8_t index;

		/**
		 * When scanout is applicable, we increment this every time a frame is rendered until
		 * DMABUF_FEEDBACK_DEBOUNCE_FRAMES is hit to debounce the scanout dmabuf feedback. Likewise,
		 * when scanout is no longer applicable, we decrement this until zero is hit to debounce
		 * composition dmabuf feedback.
		 */
		uint8_t dmabuf_feedback_debounce;
		bool prev_scanout;

		bool gamma_lut_changed;
		struct wlr_gamma_control_v1 *gamma_lut;
		struct wlr_color_transform *gamma_lut_color_transform;

		struct wlr_color_transform *prev_gamma_lut_color_transform;
		struct wlr_color_transform *prev_supplied_color_transform;
		struct wlr_color_transform *combined_color_transform;

		struct wl_listener output_commit;
		struct wl_listener output_damage;
		struct wl_listener output_needs_frame;

		struct wl_list damage_highlight_regions;

		struct wl_array render_list;

		struct wlr_drm_syncobj_timeline *in_timeline;
		uint64_t in_point;
		struct wlr_drm_syncobj_timeline *out_timeline;
		uint64_t out_point;
	} WLR_PRIVATE;
};

struct wlr_scene_timer {
	int64_t pre_render_duration;
	struct wlr_render_timer *render_timer;
};

/** A layer shell scene helper */
struct wlr_scene_layer_surface_v1 {
	struct wlr_scene_tree *tree;
	struct wlr_layer_surface_v1 *layer_surface;

	struct {
		struct wl_listener tree_destroy;
		struct wl_listener layer_surface_destroy;
		struct wl_listener layer_surface_map;
		struct wl_listener layer_surface_unmap;
	} WLR_PRIVATE;
};

/**
 * Log what a frame is made of, one line each on stderr. `1` logs the entries
 * that draw nothing and the buffers an update leaves with no visible region;
 * `n > 1` logs every entry of the next n frames and then switches itself off.
 * `0` is off, which is the default: a compositor turns it on while it asks why
 * a node it places is not in the frame.
 */
void wlr_scene_set_render_log(int frames);
/**
 * Immediately destroy the scene-graph node.
 */
void wlr_scene_node_destroy(struct wlr_scene_node *node);
/**
 * Enable or disable this node. If a node is disabled, all of its children are
 * implicitly disabled as well.
 */
void wlr_scene_node_set_enabled(struct wlr_scene_node *node, bool enabled);
/**
 * Whether the point under the pointer can be this node. A node that does not
 * accept input is still drawn and still occludes what is below it in the frame,
 * but `wlr_scene_node_at()` walks past it: a fullscreen overlay (the vignette)
 * is the screen's picture and not a thing to click on.
 *
 * Default: true, which is every node that existed before this.
 */
void wlr_scene_node_set_accepts_input(struct wlr_scene_node *node,
		bool accepts_input);
/**
 * The two fades every compositor has: a node appearing out of black and one
 * disappearing into it.
 */
enum wlr_scene_animation_fade {
	WLR_SCENE_ANIMATION_FADE_IN = 0,
	WLR_SCENE_ANIMATION_FADE_OUT,
	/* Unchanged at 0, black at 0.5, unchanged at 1: the two halves of a
	 * workspace switch, on the tree that leaves and on the tree that arrives */
	WLR_SCENE_ANIMATION_FADE_THROUGH,
};

/**
 * Fade the node's own frame by @progress (0 to 1, clamped): from black for
 * WLR_SCENE_ANIMATION_FADE_IN, to black for WLR_SCENE_ANIMATION_FADE_OUT,
 * through black and back for WLR_SCENE_ANIMATION_FADE_THROUGH. The program is
 * wlroots' — a compositor that only wants a fade does not write GLSL and does
 * not need the renderer's headers. At 1 the slot is taken off, so a finished
 * fade leaves the frame the node has without one; there is nothing to undo and
 * no final frame to draw. On a renderer without the animation pass (Vulkan
 * today) the fade is a no-op that still ends at 1.
 */
void wlr_scene_node_set_animation_fade(struct wlr_scene_node *node,
	enum wlr_scene_animation_fade fade, float progress);

/**
 * Squash the node's frame a little while it moves or resizes, by @progress (0
 * to 1, clamped): unchanged at both ends, compressed by 2% across and 4.5% down
 * at the middle. The node's position is the scene's business — this is only the
 * frame, so a compositor animating a window into place composites the movement
 * and calls this with the same progress. At 1 the slot is taken off; like the
 * fades, nothing is left to undo.
 */
void wlr_scene_node_set_animation_move(struct wlr_scene_node *node,
	float progress);

/**
 * The squash with its two knobs: `squash` is how far the frame is compressed
 * across at the middle (0 is the built-in's 2%; the vertical is 2.25 times it,
 * e.g. 0.10 for a tenth across and 22.5% down), and `edge_fade` (0..1,
 * clamped) is the edge fade: the band outside the squeezed frame, where the
 * squash would sample past the node's edge and repeat its border texels, is
 * blended toward the pixel already drawn there (the node's own frame at that
 * spot) by `edge_fade` at the box edge. Both 0 is the same frame as
 * `wlr_scene_node_set_animation_move()` at the same progress, byte for byte.
 * The program is the renderer's built-in one and both renderers draw it.
 */
void wlr_scene_node_set_animation_squash(struct wlr_scene_node *node,
	float progress, float squash, float edge_fade);

/**
 * The zoom a window appears or disappears with: `ZOOM_IN` starts magnified 12%
 * about the middle and settles on the node's own frame, `ZOOM_OUT` starts on the
 * frame and magnifies 12% (a window on its way out).
 */
enum wlr_scene_animation_zoom {
	WLR_SCENE_ANIMATION_ZOOM_IN = 0,
	WLR_SCENE_ANIMATION_ZOOM_OUT,
};

/**
 * Zoom the node's own frame about its middle by @progress (0 to 1, clamped):
 * `ZOOM_IN` draws it magnified 12% at 0 and settles to the frame at 1,
 * `ZOOM_OUT` draws the frame at 0 and magnified 12% at 1. The program is
 * wlroots' and both renderers draw it, like the fades. The zoom samples the
 * node's own box only: the pass has no backdrop behind the node, so the frame
 * grows from a magnified copy and cannot shrink into a smaller one. At 1 the
 * slot is taken off, so a finished zoom leaves the frame the node has without
 * one; nothing is left to undo.
 */
void wlr_scene_node_set_animation_zoom(struct wlr_scene_node *node,
	enum wlr_scene_animation_zoom zoom, float progress);

/**
 * Limit what the node draws to `region`, in the node's own coordinates: every
 * pixel outside it is left untouched, and so is every pixel outside the clip
 * of a parent (a tree's node clips its whole subtree, which is how a snapshot
 * is cut to an output). Damage, hit-testing and the opaque region follow the
 * clip: a clipped-away part neither occludes what is below it nor receives
 * input, and changing the clip damages both the old and the new shape.
 *
 * A NULL or empty region removes the clip.
 */
void wlr_scene_node_set_clip_region(struct wlr_scene_node *node,
	const pixman_region32_t *region);

/**
 * Set the position of the node relative to its parent.
 */
void wlr_scene_node_set_position(struct wlr_scene_node *node, int x, int y);
/**
 * Move the node right above the specified sibling.
 * Asserts that node and sibling are distinct and share the same parent.
 */
void wlr_scene_node_place_above(struct wlr_scene_node *node,
	struct wlr_scene_node *sibling);
/**
 * Move the node right below the specified sibling.
 * Asserts that node and sibling are distinct and share the same parent.
 */
void wlr_scene_node_place_below(struct wlr_scene_node *node,
	struct wlr_scene_node *sibling);
/**
 * Move the node above all of its sibling nodes.
 */
void wlr_scene_node_raise_to_top(struct wlr_scene_node *node);
/**
 * Move the node below all of its sibling nodes.
 */
void wlr_scene_node_lower_to_bottom(struct wlr_scene_node *node);
/**
 * Move the node to another location in the tree.
 */
void wlr_scene_node_reparent(struct wlr_scene_node *node,
	struct wlr_scene_tree *new_parent);
/**
 * Get the node's layout-local coordinates.
 *
 * True is returned if the node and all of its ancestors are enabled.
 */
bool wlr_scene_node_coords(struct wlr_scene_node *node, int *lx, int *ly);
/**
 * Get the node's bounding box in layout-local coordinates, with the animation
 * slot's growth if there is one. True is returned if the node and all of its
 * ancestors are enabled and it has a box: the same extents the capture sources
 * and hit testing use.
 */
bool wlr_scene_node_get_extents(struct wlr_scene_node *node, struct wlr_box *box);
/**
 * Call `iterator` on each buffer in the scene-graph, with the buffer's
 * position in layout coordinates. The function is called from root to leaves
 * (in rendering order).
 */
void wlr_scene_node_for_each_buffer(struct wlr_scene_node *node,
	wlr_scene_buffer_iterator_func_t iterator, void *user_data);
/**
 * Find the topmost node in this scene-graph that contains the point at the
 * given layout-local coordinates. (For surface nodes, this means accepting
 * input events at that point.) Returns the node and coordinates relative to the
 * returned node, or NULL if no node is found at that location.
 */
struct wlr_scene_node *wlr_scene_node_at(struct wlr_scene_node *node,
	double lx, double ly, double *nx, double *ny);

/**
 * Copy the visible part of a scene-graph subtree into `parent` as a new tree
 * of nodes and return its root. Disabled nodes and node types with no draw
 * state of their own are skipped: trees, rects and buffers are copied, blur
 * and shadow nodes are not.
 *
 * The copy keeps how the nodes are drawn: the rect's colour, corners, clipped
 * region, vignette, gradient and warp, and the buffer's destination size,
 * opaque region, opacity, force-opaque flag, filter, transfer function,
 * primaries, colour encoding and range, source box, transform, corners, colour
 * filter, warp with its position in the model and buffer reference. Every
 * copied node gets `data` as its `node.data`. When `node` shares `parent` with
 * the copy, the copy is placed above `node`.
 *
 * The warp model is not owned: the caller keeps it alive while the copy is
 * drawn. The copy takes its own reference on the buffers, so a buffer outlives
 * the nodes it was copied from.
 */
struct wlr_scene_node *wlr_scene_node_snapshot(struct wlr_scene_node *node,
	struct wlr_scene_tree *parent, void *data);

/**
 * Create a new scene-graph.
 *
 * The graph is also a struct wlr_scene_node. Associated resources can be
 * destroyed through wlr_scene_node_destroy().
 */
struct wlr_scene *wlr_scene_create(void);

/**
 * Handles linux_dmabuf_v1 feedback for all surfaces in the scene.
 *
 * Asserts that a struct wlr_linux_dmabuf_v1 hasn't already been set for the scene.
 */
void wlr_scene_set_linux_dmabuf_v1(struct wlr_scene *scene,
	struct wlr_linux_dmabuf_v1 *linux_dmabuf_v1);

/**
 * Handles gamma_control_v1 for all outputs in the scene.
 *
 * Asserts that a struct wlr_gamma_control_manager_v1 hasn't already been set
 * for the scene.
 */
void wlr_scene_set_gamma_control_manager_v1(struct wlr_scene *scene,
	struct wlr_gamma_control_manager_v1 *gamma_control);

/**
 * Handles color_management_v1 feedback for all surfaces in the scene.
 *
 * Asserts that a struct wlr_color_manager_v1 hasn't already been set for the scene.
 */
void wlr_scene_set_color_manager_v1(struct wlr_scene *scene, struct wlr_color_manager_v1 *manager);

/**
 * Add a node displaying nothing but its children.
 */
struct wlr_scene_tree *wlr_scene_tree_create(struct wlr_scene_tree *parent);

/**
 * Add a node displaying a single surface to the scene-graph.
 *
 * The child sub-surfaces are ignored. See wlr_scene_subsurface_tree_create()
 *
 * Note that this helper does multiple things on behalf of the compositor. Some
 * of these include protocol implementations where compositors just need to enable
 * the protocols:
 *  - wp_viewporter
 *  - wp_presentation_time
 *  - wp_fractional_scale_v1
 *  - wp_alpha_modifier_v1
 *  - wp_linux_drm_syncobj_v1
 *  - zwp_linux_dmabuf_v1 presentation feedback with wlr_scene_set_linux_dmabuf_v1()
 *
 * This helper will also transparently:
 *  - Send preferred buffer scale¹
 *  - Send preferred buffer transform¹
 *  - Restack xwayland surfaces. See wlr_xwayland_surface_restack()²
 *  - Send output enter/leave events.
 *
 * ¹ Note that scale and transform sent to the surface will be based on the output
 * which has the largest visible surface area. Intelligent visibility calculations
 * influence this.
 * ² xwayland stacking order is undefined when the xwayland surfaces do not
 * intersect.
 */
struct wlr_scene_surface *wlr_scene_surface_create(struct wlr_scene_tree *parent,
	struct wlr_surface *surface);

/**
 * If this node represents a wlr_scene_buffer, that buffer will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_buffer.
 */
struct wlr_scene_buffer *wlr_scene_buffer_from_node(struct wlr_scene_node *node);

/**
 * If this node represents a wlr_scene_tree, that tree will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_tree.
 */
struct wlr_scene_tree *wlr_scene_tree_from_node(struct wlr_scene_node *node);

/**
 * If this node represents a wlr_scene_rect, that rect will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_rect.
 */
struct wlr_scene_rect *wlr_scene_rect_from_node(struct wlr_scene_node *node);

/**
 * If this buffer is backed by a surface, then the struct wlr_scene_surface is
 * returned. If not, NULL will be returned.
 */
struct wlr_scene_surface *wlr_scene_surface_try_from_buffer(
	struct wlr_scene_buffer *scene_buffer);

/**
 * The blur node the scene keeps below a surface's content for
 * ext-background-effect-v1, or NULL when the surface asked for no effect. The
 * node is the scene's own: it is made, sized and destroyed on the client's
 * commits, so a compositor reads it again every time it draws it and keeps no
 * pointer to it across frames.
 */
struct wlr_scene_blur *wlr_scene_surface_get_background_effect(
	struct wlr_scene_surface *scene_surface);

/**
 * Call wlr_surface_send_frame_done() if the surface is visible.
 */
void wlr_scene_surface_send_frame_done(struct wlr_scene_surface *scene_surface,
	const struct timespec *when);

/**
 * Add a node displaying a solid-colored rectangle to the scene-graph.
 *
 * The color argument must be a premultiplied color value.
 */
struct wlr_scene_rect *wlr_scene_rect_create(struct wlr_scene_tree *parent,
		int width, int height, const float color[static 4]);

/**
 * Change the width and height of an existing rectangle node.
 */
void wlr_scene_rect_set_size(struct wlr_scene_rect *rect, int width, int height);

/**
 * Change the color of an existing rectangle node, replacing a gradient if it
 * had one.
 *
 * The color argument must be a premultiplied color value.
 */
void wlr_scene_rect_set_color(struct wlr_scene_rect *rect, const float color[static 4]);

/**
 * Fill an existing rectangle node with a gradient, replacing its color.
 *
 * At most FX_GRADIENT_MAX_COLORS stops are kept; the rest are dropped. The
 * stops are copied, so the caller may free them after the call.
 */
void wlr_scene_rect_set_gradient(struct wlr_scene_rect *rect,
	const struct fx_gradient *gradient);

/**
 * Round the corners of an existing rectangle node. A radius of 0 disables
 * rounding for that corner.
 */
void wlr_scene_rect_set_corner_radius(struct wlr_scene_rect *rect, int corner_radius);
void wlr_scene_rect_set_corner_radii(struct wlr_scene_rect *rect, struct fx_corner_radii);

/**
 * The corner exponent of this node alone (see wlr_scene_set_corner_squircle()):
 * 2 is a circle, larger is a superellipse, and 0 follows the scene's exponent
 * again. Other values below 2 are taken as 2 and values above 12 as 12. Only
 * matters when the node has non-zero corner radii. The same setter exists on
 * `wlr_scene_buffer`, `wlr_scene_shadow` and `wlr_scene_blur`.
 */
void wlr_scene_rect_set_squircle(struct wlr_scene_rect *rect, float squircle);

/**
 * Darken the rectangle towards the edges of its box, e.g. a fullscreen rect
 * used as a vignette over everything below it. FX_VIGNETTE_NONE turns it off,
 * which is the default and leaves the color alone.
 */
void wlr_scene_rect_set_vignette(struct wlr_scene_rect *rect,
	struct fx_vignette vignette);

/**
 * Add film grain to the rectangle's colour: a static per-pixel noise of up to
 * ±grain/2, in display values. 0 (the default) is off and the draw is byte for
 * byte the one without it; the value is clamped to 0..1 (a NaN lands on 0).
 * The grain is the rect's own: it is not a blur parameter and does not enter
 * the blur chain.
 */
void wlr_scene_rect_set_grain(struct wlr_scene_rect *rect, float grain);

/**
 * Set a node-relative hole to cut out of the rectangle when rendering, e.g.
 * to draw only the ring of a rounded border. Use clipped_region_get_default()
 * to remove the hole.
 */
void wlr_scene_rect_set_clipped_region(struct wlr_scene_rect *rect,
	struct clipped_region clipped_region);

/**
 * Draw the rect through `warp`, a Bezier patch, instead of as its box: the
 * corners, the cutout, the vignette and the gradient are measured on the box as
 * it was, so they travel with the rect instead of staying where it used to be.
 * This is what keeps a window's frame on its window while the window wobbles.
 * Pass NULL to draw the plain box again (and `x`, `y` 0).
 *
 * (x, y) is where the rect's top-left sits in the warp's own space — the
 * coordinates the model's geometry was given — so one model over a window draws
 * the window's body, its frame a pixel around it and its bar above it, all
 * bending together. The point is passed rather than the geometry shifted, so the
 * same model serves every node of the window and nothing has to be kept in step
 * beyond the model itself.
 *
 * The model may be re-evaluated in place: call wlr_scene_rect_warp_refresh()
 * after changing it, or the pixels it left behind stay on screen.
 */
void wlr_scene_rect_set_warp(struct wlr_scene_rect *rect,
	struct wlr_fx_warp *warp, int x, int y);

/**
 * Re-read the warp after its model has moved: damages where the rect was and
 * where it is now. Does nothing for a rect without a warp.
 */
void wlr_scene_rect_warp_refresh(struct wlr_scene_rect *rect);

/**
 * Add a node blurring what is already drawn below it. A scene with a 0 blur
 * radius or 0 passes (see wlr_scene_set_blur_data()) draws nothing for it.
 */
struct wlr_scene_blur *wlr_scene_blur_create(struct wlr_scene_tree *parent,
	int width, int height);

struct wlr_scene_blur *wlr_scene_blur_from_node(struct wlr_scene_node *node);

void wlr_scene_blur_set_size(struct wlr_scene_blur *blur, int width, int height);

/**
 * Round the corners of the blurred area. A radius of 0 disables rounding for
 * that corner.
 */
void wlr_scene_blur_set_corner_radius(struct wlr_scene_blur *blur, int corner_radius);
void wlr_scene_blur_set_corner_radii(struct wlr_scene_blur *blur,
	struct fx_corner_radii corners);

/** Per-node corner exponent; 0 follows the scene's (like the rect's). */
void wlr_scene_blur_set_squircle(struct wlr_scene_blur *blur, float squircle);

/**
 * Set a node-relative hole to cut out of the blur when rendering, e.g. to keep
 * it inside a rounded border. Use clipped_region_get_default() to remove it.
 */
void wlr_scene_blur_set_clipped_region(struct wlr_scene_blur *blur,
	struct clipped_region clipped_region);

void wlr_scene_blur_set_alpha(struct wlr_scene_blur *blur, float alpha);

/**
 * Scale the blur between none (0.0) and the scene's full blur (1.0), for fade
 * in/out animations.
 */
void wlr_scene_blur_set_strength(struct wlr_scene_blur *blur, float strength);

/**
 * Set blur parameters for this node only, instead of the scene's
 * (wlr_scene_set_blur_data()). The values are clamped like the scene's, a
 * radius or 0 passes draws nothing for this node, and the call resets the
 * node's tint to off. A node with its own parameters does not sample the
 * optimized-blur cache; it blurs the pass' buffer live.
 */
void wlr_scene_blur_set_blur_data(struct wlr_scene_blur *blur, int num_passes,
	int radius, float noise, float brightness, float contrast,
	float saturation);

/** Drop the node's own parameters and use the scene's again. */
void wlr_scene_blur_reset_blur_data(struct wlr_scene_blur *blur);

/**
 * Adaptive shading of this node's blurred backdrop: `amount` (0..1) mixes the
 * brightness factor picked from the backdrop's luma between `adaptive_min`
 * (dark backdrop) and `adaptive_max` (bright one, default 0.72). 0 (the
 * default) is off and leaves the frame byte for byte as before. The luma is
 * read from the blur chain's own result in the shader; no GPU-to-CPU readback.
 * A node with adaptive shading does not sample the optimized-blur cache.
 */
void wlr_scene_blur_set_adaptive(struct wlr_scene_blur *blur, float amount);

/** Set the two brightness factors (0..2; default 1.0 for dark, 0.72 for bright). */
void wlr_scene_blur_set_adaptive_range(struct wlr_scene_blur *blur,
	float min, float max);

/**
 * When set, the blur only samples the bottom layer (the backdrop) instead of
 * everything drawn below it. Used for tiled windows with a cached backdrop.
 */
void wlr_scene_blur_set_should_only_blur_bottom_layer(struct wlr_scene_blur *blur,
	bool should_only_blur_bottom_layer);

/**
 * Set a buffer whose alpha acts as a stencil for the blur: only pixels where
 * the mask buffer has alpha are blurred. Used to keep blur from bleeding
 * through transparent clients.
 */
void wlr_scene_blur_set_transparency_mask_source(struct wlr_scene_blur *blur,
	struct wlr_scene_buffer *source);
struct wlr_scene_buffer *wlr_scene_blur_get_transparency_mask_source(
	struct wlr_scene_blur *blur);

/**
 * Draw the blurred backdrop through `warp` instead of as its box: the blur
 * reads its source from the box as it was and is drawn through the patch's
 * triangles, so it bends with the window instead of staying square under it.
 * `x` and `y` are where the blur's top-left sits in the warp's space, the same
 * coordinates the window's other nodes are given. Pass NULL to draw the plain
 * box again.
 *
 * The model may be re-evaluated in place: call wlr_scene_blur_warp_refresh()
 * after changing it, like a warped rect.
 */
void wlr_scene_blur_set_warp(struct wlr_scene_blur *blur,
	struct wlr_fx_warp *warp, int x, int y);

/**
 * Re-read the warp after its model has moved: damages where the blur was and
 * where it is now. Does nothing for a blur without a warp.
 */
void wlr_scene_blur_warp_refresh(struct wlr_scene_blur *blur);

/**
 * Set the blur parameters used by every blur node of the scene. With 0 passes
 * or a 0 radius the blur is disabled completely: no blur node renders anything
 * and no offscreen buffer is touched.
 *
 * The values are clamped to what the chain can draw: num_passes to
 * BLUR_MAX_NUM_PASSES (10) and radius to BLUR_MAX_RADIUS, and a negative one
 * to 0, which disables the blur like any other 0. The size of the chain, and
 * the number of draws it takes, both grow with these two, so a config with a
 * large value is reduced rather than followed.
 */
/* The shape of every rounded corner this scene draws (rects, buffers, their
 * cutouts and the blur behind them): 2.0 is a circle, which is the default and
 * what the mask was before this setting; a larger exponent is a superellipse,
 * |x|^n + |y|^n <= 1, whose diagonal reaches further than a circle's while the
 * shape still fits inside the corner's radius box. Below 2 is taken as 2 and
 * above 12 as 12. A change damages every output: nothing else knows about it. */
void wlr_scene_set_corner_squircle(struct wlr_scene *scene, float squircle);

void wlr_scene_set_blur_data(struct wlr_scene *scene, int num_passes, int radius,
	float noise, float brightness, float contrast, float saturation);

/**
 * Set the colour laid over the blurred backdrop (display values 0..1) and how
 * much of it (0..1). 0 is off and changes nothing. `wlr_scene_set_blur_data()`
 * resets the tint to off, the way it resets the other post-processing
 * parameters; the individual setters keep it.
 */
void wlr_scene_set_blur_tint(struct wlr_scene *scene, float r, float g, float b,
	float amount);

void wlr_scene_set_blur_num_passes(struct wlr_scene *scene, int num_passes);
void wlr_scene_set_blur_radius(struct wlr_scene *scene, int radius);
void wlr_scene_set_blur_noise(struct wlr_scene *scene, float noise);
void wlr_scene_set_blur_brightness(struct wlr_scene *scene, float brightness);
void wlr_scene_set_blur_contrast(struct wlr_scene *scene, float contrast);
void wlr_scene_set_blur_saturation(struct wlr_scene *scene, float saturation);
/* Which kernel the chain runs (see enum blur_kind): BLUR_KIND_KAWASE is the
 * default and the frame without this call; BLUR_KIND_BOX is the box filter.
 * The parameters (passes, radius, effects) are not changed by it, and
 * wlr_scene_set_blur_data() leaves the kind as it is. */
void wlr_scene_set_blur_kind(struct wlr_scene *scene, enum blur_kind kind);

/**
 * Add a node caching the blurred backdrop of a whole output. Tiled windows
 * sample this instead of re-blurring every frame.
 */
struct wlr_scene_optimized_blur *wlr_scene_optimized_blur_create(
	struct wlr_scene_tree *parent, int width, int height);
struct wlr_scene_optimized_blur *wlr_scene_optimized_blur_from_node(
	struct wlr_scene_node *node);
void wlr_scene_optimized_blur_set_size(struct wlr_scene_optimized_blur *blur_node,
	int width, int height);
void wlr_scene_optimized_blur_mark_dirty(struct wlr_scene_optimized_blur *blur_node);

/**
 * Add a drop shadow node. The shadow is an analytic box shadow (no offscreen
 * rendering). A blur_sigma of 0 draws a plain rounded rect instead.
 */
struct wlr_scene_shadow *wlr_scene_shadow_create(struct wlr_scene_tree *parent,
	int width, int height, int corner_radius, float blur_sigma,
	const float color[static 4]);
struct wlr_scene_shadow *wlr_scene_shadow_from_node(struct wlr_scene_node *node);
void wlr_scene_shadow_set_size(struct wlr_scene_shadow *shadow, int width, int height);
/* Move the shadow by (dx, dy) in scene pixels, like a compositor's drop-shadow
 * offset: the silhouette, the blur and the box move, the cutout stays at the
 * window. 0, 0 is the default and the same frame as before the call. */
void wlr_scene_shadow_set_offset(struct wlr_scene_shadow *shadow, int dx, int dy);
/* The same radius on all four corners, or one per corner: a shadow drawn under
 * a window with a single rounded corner needs the radii of that corner, or it
 * rounds a corner the window has square. */
void wlr_scene_shadow_set_corner_radius(struct wlr_scene_shadow *shadow, int corner_radius);
void wlr_scene_shadow_set_corner_radii(struct wlr_scene_shadow *shadow,
	struct fx_corner_radii corners);
/** Per-node corner exponent; 0 follows the scene's (like the rect's). */
void wlr_scene_shadow_set_squircle(struct wlr_scene_shadow *shadow, float squircle);
void wlr_scene_shadow_set_blur_sigma(struct wlr_scene_shadow *shadow, float blur_sigma);
/* Turn the node's ring into a glow: a light outside the window that starts
 * at the edge and fades out at `range` pixels, with a falloff raised to
 * `power`. The caller sizes and places the node like a shadow, grown by
 * `range` on each side, and cuts the window out with its clipped region.
 * Either value at 0 turns the glow off and draws the ordinary shadow. */
void wlr_scene_shadow_set_glow(struct wlr_scene_shadow *shadow,
	float range, float power);
void wlr_scene_shadow_set_color(struct wlr_scene_shadow *shadow, const float color[static 4]);
void wlr_scene_shadow_set_clipped_region(struct wlr_scene_shadow *shadow,
	struct clipped_region clipped_region);

/**
 * Draw the shadow through `warp` instead of as its box: its silhouette, its
 * falloff and its cutout are measured on the box as it was, so a shadow under a
 * window that wobbles bends with the window instead of staying under the box it
 * used to be. `x` and `y` are where the shadow's top-left sits in the warp's
 * space, the same coordinates the window's other nodes are given. Pass NULL to
 * draw the plain box again.
 *
 * The model may be re-evaluated in place: call
 * wlr_scene_shadow_warp_refresh() after changing it, like a warped rect.
 */
void wlr_scene_shadow_set_warp(struct wlr_scene_shadow *shadow,
	struct wlr_fx_warp *warp, int x, int y);

/**
 * Re-read the warp after its model has moved: damages where the shadow was and
 * where it is now. Does nothing for a shadow without a warp.
 */
void wlr_scene_shadow_warp_refresh(struct wlr_scene_shadow *shadow);

/**
 * A window's decoration: the border, the drop shadow and the blur behind the
 * content, positioned and sized together from one state (see
 * wlr_scene_decoration_apply()). A compositor builds the tree once per window
 * and describes the window on every move, resize and focus change; the nodes
 * are created, ordered and reused here.
 *
 * The decoration is a scene tree of its own:
 *
 *   blur (bottom) -> shadow -> rounded border -> content -> four plain borders
 *
 * The window's surface tree goes in wlr_scene_decoration_content(), so it is
 * drawn above the blur, the shadow and the rounded border and below the plain
 * ones.
 */
struct wlr_scene_decoration;

/**
 * One state of the window. Everything is in scene coordinates, except where a
 * comment says otherwise.
 */
struct wlr_scene_decoration_state {
	// The window's box, border included
	struct wlr_box box;
	int border_width;
	// The content's radii: the border is the same arc, one border width further
	// out, so the content ends where the border's own hole ends
	struct fx_corner_radii corners;

	// Premultiplied colour of the border. NULL draws no border at all (a lone
	// tiled window with a smart border, a fullscreen one)
	const float *border_color;

	float shadow_color[4];
	float shadow_sigma;
	// Off means the node is disabled, not painted transparent: an enabled node
	// is an entry in the render list (see docs/design-decisions/scanout-guarantee.md)
	bool shadow_enabled;

	// Off disables the node, for the same reason
	bool blur_enabled;
	// Tiled windows sample the cached backdrop of the whole output instead of
	// blurring what is actually behind them
	bool blur_bottom_layer_only;
};

/**
 * Create the decoration tree of a window. The nodes start out disabled: the
 * first wlr_scene_decoration_apply() places them and turns on what the state
 * asks for.
 */
struct wlr_scene_decoration *wlr_scene_decoration_create(
	struct wlr_scene_tree *parent);

/**
 * The decoration's own tree, which is where the WM reparents or enables the
 * window. Its position is the window's box: wlr_scene_decoration_apply() sets it.
 */
struct wlr_scene_tree *wlr_scene_decoration_tree(
	struct wlr_scene_decoration *decoration);

/**
 * The tree the window's content goes in. Adding a node here keeps it above the
 * blur, the shadow and the rounded border, below the plain borders.
 */
struct wlr_scene_tree *wlr_scene_decoration_content(
	struct wlr_scene_decoration *decoration);

/**
 * Position, size and colour every node from one window state. Calling it with
 * an unchanged state costs nothing: each node compares before it invalidates.
 */
void wlr_scene_decoration_apply(struct wlr_scene_decoration *decoration,
	const struct wlr_scene_decoration_state *state);

/**
 * A node of the decoration, for the compositor to tag with its own data (what
 * hit-testing a border needs). The rounded border and the four plain ones are
 * created eagerly; with a 0 radius the rounded one is hidden and the plain ones
 * are what the state sees.
 */
struct wlr_scene_rect *wlr_scene_decoration_border(
	struct wlr_scene_decoration *decoration);
struct wlr_scene_rect *wlr_scene_decoration_border_edge(
	struct wlr_scene_decoration *decoration, enum wlr_edges edge);

/**
 * The blur node, e.g. to set a transparency mask on it.
 */
struct wlr_scene_blur *wlr_scene_decoration_blur(
	struct wlr_scene_decoration *decoration);

struct wlr_scene_shadow *wlr_scene_decoration_shadow(
	struct wlr_scene_decoration *decoration);

/**
 * Add a node displaying a buffer to the scene-graph.
 *
 * If the buffer is NULL, this node will not be displayed.
 */
struct wlr_scene_buffer *wlr_scene_buffer_create(struct wlr_scene_tree *parent,
	struct wlr_buffer *buffer);

/**
 * Sets the buffer's backing buffer.
 *
 * If the buffer is NULL, the buffer node will not be displayed.
 */
void wlr_scene_buffer_set_buffer(struct wlr_scene_buffer *scene_buffer,
	struct wlr_buffer *buffer);

/**
 * Sets the buffer's backing buffer with a custom damage region.
 *
 * The damage region is in buffer-local coordinates. If the region is NULL,
 * the whole buffer node will be damaged.
 */
void wlr_scene_buffer_set_buffer_with_damage(struct wlr_scene_buffer *scene_buffer,
	struct wlr_buffer *buffer, const pixman_region32_t *region);

/**
 * Options for wlr_scene_buffer_set_buffer_with_options().
 */
struct wlr_scene_buffer_set_buffer_options {
	// The damage region is in buffer-local coordinates. If the region is NULL,
	// the whole buffer node will be damaged.
	const pixman_region32_t *damage;

	// Wait for a timeline synchronization point before reading from the buffer.
	struct wlr_drm_syncobj_timeline *wait_timeline;
	uint64_t wait_point;
};

/**
 * Sets the buffer's backing buffer.
 *
 * If the buffer is NULL, the buffer node will not be displayed. If options is
 * NULL, empty options are used.
 */
void wlr_scene_buffer_set_buffer_with_options(struct wlr_scene_buffer *scene_buffer,
	struct wlr_buffer *buffer, const struct wlr_scene_buffer_set_buffer_options *options);

/**
 * Sets the buffer's opaque region. This is an optimization hint used to
 * determine if buffers which reside under this one need to be rendered or not.
 */
void wlr_scene_buffer_set_opaque_region(struct wlr_scene_buffer *scene_buffer,
	const pixman_region32_t *region);

/**
 * Set the source rectangle describing the region of the buffer which will be
 * sampled to render this node. This allows cropping the buffer.
 *
 * If NULL, the whole buffer is sampled. By default, the source box is NULL.
 */
void wlr_scene_buffer_set_source_box(struct wlr_scene_buffer *scene_buffer,
	const struct wlr_fbox *box);

/**
 * Set the destination size describing the region of the scene-graph the buffer
 * will be painted onto. This allows scaling the buffer.
 *
 * If zero, the destination size will be the buffer size. By default, the
 * destination size is zero.
 */
void wlr_scene_buffer_set_dest_size(struct wlr_scene_buffer *scene_buffer,
	int width, int height);

/**
 * Set a transform which will be applied to the buffer.
 */
void wlr_scene_buffer_set_transform(struct wlr_scene_buffer *scene_buffer,
	enum wl_output_transform transform);

/**
* Sets the opacity of this buffer
*/
void wlr_scene_buffer_set_opacity(struct wlr_scene_buffer *scene_buffer,
	float opacity);

/**
 * Sets how strongly the buffer's own alpha is lifted toward opaque, between 0
 * (the default, the buffer as it is) and 1 (pixels whose alpha is at least
 * half are drawn opaque). Pixels below half keep their alpha, so transparent
 * corners and faint shadows stay see-through. The scene's `opacity` still
 * multiplies the result.
 */
void wlr_scene_buffer_set_force_opaque(struct wlr_scene_buffer *scene_buffer,
	float force_opaque);

/**
* Sets the filter mode to use when scaling the buffer
*/
void wlr_scene_buffer_set_filter_mode(struct wlr_scene_buffer *scene_buffer,
	enum wlr_scale_filter_mode filter_mode);

void wlr_scene_buffer_set_transfer_function(struct wlr_scene_buffer *scene_buffer,
	enum wlr_color_transfer_function transfer_function);

void wlr_scene_buffer_set_primaries(struct wlr_scene_buffer *scene_buffer,
	enum wlr_color_named_primaries primaries);

void wlr_scene_buffer_set_color_encoding(struct wlr_scene_buffer *scene_buffer,
	enum wlr_color_encoding encoding);

void wlr_scene_buffer_set_color_range(struct wlr_scene_buffer *scene_buffer,
	enum wlr_color_range range);

/**
 * Round the corners of the buffer. A radius of 0 disables rounding for that
 * corner.
 */
void wlr_scene_buffer_set_corner_radius(struct wlr_scene_buffer *scene_buffer,
	int radii);
void wlr_scene_buffer_set_corner_radii(struct wlr_scene_buffer *scene_buffer,
	struct fx_corner_radii corner_radii);
/** Per-node corner exponent; 0 follows the scene's (like the rect's). */
void wlr_scene_buffer_set_squircle(struct wlr_scene_buffer *scene_buffer,
	float squircle);
/**
 * Give each buffer in the tree the corner radii of `box` that it reaches: a
 * buffer takes a corner's radius only when it touches both edges of that
 * corner. A buffer that ends inside the box keeps square corners. `box` is in
 * the tree's own coordinates; a buffer with no size gets all four radii.
 */
void wlr_scene_tree_set_corner_radii(struct wlr_scene_tree *tree,
	struct wlr_box box, struct fx_corner_radii radii);

/**
 * Bind every buffer, rect and shadow in the tree to one warp model: a buffer
 * is drawn through the field of the part of the patch its box covers
 * (wlr_scene_buffer_set_warp_at()), a rect and a shadow bend through the same
 * field (wlr_scene_rect_set_warp(), wlr_scene_shadow_set_warp()). One model is
 * enough for all of them — the window, its frame and its bar bend together
 * instead of the frame standing still while the window moves inside it.
 *
 * `x` and `y` are the model's origin in the tree's own coordinates, the space
 * the tree's children are placed in: a node's place in the model is its
 * position against that origin, which is what makes one model fit nodes that
 * sit anywhere in the tree.
 *
 * The binding is kept on the tree: the nodes one call bound are the ones the
 * next call hands back when they left the subtree (hidden, rebuilt, taken
 * out), and a destroyed node only drops its record. A NULL model unbinds
 * everything the tree ever bound, nodes past the subtree included, and damages
 * the shapes they were drawn as. The setters damage the old and the new shape
 * themselves; the walk owes no damage of its own. A tree that is destroyed
 * drops its binding with its nodes.
 *
 * The caller owns the model: it sets its geometry, grabs and releases its
 * points and steps it once per frame (see struct wlr_fx_warp). After every
 * step, wlr_scene_tree_warp_refresh() damages the shapes the tree drew.
 */
void wlr_scene_tree_set_warp(struct wlr_scene_tree *tree,
	struct wlr_fx_warp *warp, int x, int y);

/**
 * The model a wlr_scene_tree_set_warp() bound has been stepped in place:
 * damage, for every node the tree still binds, the shape the last frame drew
 * and the shape the field draws now. A tree with no binding does nothing.
 */
void wlr_scene_tree_warp_refresh(struct wlr_scene_tree *tree);

/**
 * Bend the buffer's colour before it is blended: the saturation, brightness and
 * contrast of struct fx_color_filter. All three at 1 (FX_COLOR_FILTER_NONE)
 * draw the buffer untouched, which is the default.
 */
void wlr_scene_buffer_set_color_filter(struct wlr_scene_buffer *scene_buffer,
	const struct fx_color_filter *filter);

/**
 * Calls the buffer's frame_done signal.
 */
void wlr_scene_buffer_send_frame_done(struct wlr_scene_buffer *scene_buffer,
	struct wlr_scene_frame_done_event *event);

/**
 * Add a viewport for the specified output to the scene-graph.
 *
 * An output can only be added once to the scene-graph.
 */
struct wlr_scene_output *wlr_scene_output_create(struct wlr_scene *scene,
	struct wlr_output *output);
/**
 * Destroy a scene-graph output.
 */
void wlr_scene_output_destroy(struct wlr_scene_output *scene_output);

/**
 * Damage a region of the scene output, in output-local (logical) coordinates.
 *
 * This schedules a new frame and makes the damaged region be re-rendered.
 */
void wlr_scene_output_damage(struct wlr_scene_output *scene_output,
	const pixman_region32_t *damage);
/**
 * Set the output's position in the scene-graph.
 */
void wlr_scene_output_set_position(struct wlr_scene_output *scene_output,
	int lx, int ly);

struct wlr_scene_output_state_options {
	struct wlr_scene_timer *timer;

	/**
	 * Color transform to apply before the output's color transform. Cannot be
	 * used when the output has a non-NULL image description set.
	 */
	struct wlr_color_transform *color_transform;

	/**
	 * Allows use of a custom swapchain. This can be useful when trying out an
	 * output configuration. The swapchain dimensions must match the respective
	 * wlr_output_state or output size if not specified.
	 */
	struct wlr_swapchain *swapchain;
};

/**
 * Returns true if scene wants to render a new frame. False, if no new frame
 * is needed and an output commit can be skipped for the current frame.
 */
bool wlr_scene_output_needs_frame(struct wlr_scene_output *scene_output);

/**
 * Render and commit an output.
 */
bool wlr_scene_output_commit(struct wlr_scene_output *scene_output,
	const struct wlr_scene_output_state_options *options);

/**
 * Render and populate given output state.
 */
bool wlr_scene_output_build_state(struct wlr_scene_output *scene_output,
	struct wlr_output_state *state, const struct wlr_scene_output_state_options *options);

/**
 * Retrieve the duration in nanoseconds between the last wlr_scene_output_commit() call and the end
 * of its operations, including those on the GPU that may have finished after the call returned.
 *
 * Returns -1 if the duration is unavailable.
 */
int64_t wlr_scene_timer_get_duration_ns(struct wlr_scene_timer *timer);

/**
 * Wait, up to timeout_ns, for the frame this timer measured to finish on the
 * GPU, so that its duration can be read.
 *
 * Returns true if the duration can be read now. A timer of a frame that was
 * scanned out directly is always ready: it has no GPU pass of its own.
 */
bool wlr_scene_timer_wait(struct wlr_scene_timer *timer, int64_t timeout_ns);
void wlr_scene_timer_finish(struct wlr_scene_timer *timer);

/**
 * Call wlr_surface_send_frame_done() on all surfaces in the scene rendered by
 * wlr_scene_output_commit() for which wlr_scene_surface.primary_output
 * matches the given scene_output.
 */
void wlr_scene_output_send_frame_done(struct wlr_scene_output *scene_output,
	struct timespec *now);
/**
 * Call `iterator` on each buffer in the scene-graph visible on the output,
 * with the buffer's position in layout coordinates. The function is called
 * from root to leaves (in rendering order).
 */
void wlr_scene_output_for_each_buffer(struct wlr_scene_output *scene_output,
	wlr_scene_buffer_iterator_func_t iterator, void *user_data);
/**
 * Get a scene-graph output from a struct wlr_output.
 *
 * If the output hasn't been added to the scene-graph, returns NULL.
 */
struct wlr_scene_output *wlr_scene_get_scene_output(struct wlr_scene *scene,
	struct wlr_output *output);

/**
 * Attach an output layout to a scene.
 *
 * The resulting scene output layout allows to synchronize the positions of scene
 * outputs with the positions of corresponding layout outputs.
 *
 * It is automatically destroyed when the scene or the output layout is destroyed.
 */
struct wlr_scene_output_layout *wlr_scene_attach_output_layout(struct wlr_scene *scene,
	struct wlr_output_layout *output_layout);

/**
 * Add an output to the scene output layout.
 *
 * When the layout output is repositioned, the scene output will be repositioned
 * accordingly.
 */
void wlr_scene_output_layout_add_output(struct wlr_scene_output_layout *sol,
	struct wlr_output_layout_output *lo, struct wlr_scene_output *so);

/**
 * Add a node displaying a surface and all of its sub-surfaces to the
 * scene-graph.
 */
struct wlr_scene_tree *wlr_scene_subsurface_tree_create(
	struct wlr_scene_tree *parent, struct wlr_surface *surface);

/**
 * Sets a cropping region for any subsurface trees that are children of this
 * scene node. The clip coordinate space will be that of the root surface of
 * the subsurface tree.
 *
 * A NULL or empty clip will disable clipping
 */
void wlr_scene_subsurface_tree_set_clip(struct wlr_scene_node *node,
	const struct wlr_box *clip);

/**
 * Add a node displaying an xdg_surface and all of its sub-surfaces to the
 * scene-graph.
 *
 * The origin of the returned scene-graph node will match the top-left corner
 * of the xdg_surface window geometry.
 */
struct wlr_scene_tree *wlr_scene_xdg_surface_create(
	struct wlr_scene_tree *parent, struct wlr_xdg_surface *xdg_surface);

/**
 * Round the corners of every xdg popup the scene draws: menus, tooltips and the
 * menus a panel hands over with get_popup. A radius of 0 disables rounding for
 * that corner, and all of them at 0 leave the popups square, which is what "no
 * effect" means.
 *
 * The popups a compositor draws itself are its own to round; this is about the
 * ones the scene builds. A popup draws its content in its own surface or in a
 * subsurface (Firefox paints its menus in one), so the radii go to every buffer
 * of the popup that reaches the edges of the popup's own box, and a buffer that
 * ends inside it keeps square corners — the same rule a window's content gets.
 * A corner at the edge of an output is rounded like any other: a popup never
 * covers the screen.
 */
void wlr_scene_set_popup_corner_radii(struct wlr_scene *scene,
	struct fx_corner_radii radii);

/**
 * Add a node displaying a layer_surface_v1 and all of its sub-surfaces to the
 * scene-graph.
 *
 * The origin of the returned scene-graph node will match the top-left corner
 * of the layer surface.
 */
struct wlr_scene_layer_surface_v1 *wlr_scene_layer_surface_v1_create(
	struct wlr_scene_tree *parent, struct wlr_layer_surface_v1 *layer_surface);

/**
 * Configure a layer_surface_v1, position its scene node in accordance to its
 * current state, and update the remaining usable area.
 *
 * full_area represents the entire area that may be used by the layer surface
 * if its exclusive_zone is -1, and is usually the output dimensions.
 * usable_area represents what remains of full_area that can be used if
 * exclusive_zone is >= 0. usable_area is updated if the surface has a positive
 * exclusive_zone, so that it can be used for the next layer surface.
 */
void wlr_scene_layer_surface_v1_configure(
	struct wlr_scene_layer_surface_v1 *scene_layer_surface,
	const struct wlr_box *full_area, struct wlr_box *usable_area);

/**
 * Add a node displaying a drag icon and all its sub-surfaces to the
 * scene-graph.
 */
struct wlr_scene_tree *wlr_scene_drag_icon_create(
	struct wlr_scene_tree *parent, struct wlr_drag_icon *drag_icon);

#endif
