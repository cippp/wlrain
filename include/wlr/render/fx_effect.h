/*
 * This an unstable interface of wlroots. No guarantees are made regarding the
 * future consistency of this API.
 *
 * Effect programs and per-node effect slots, ported from umbrielfx
 * (https://gitlab.com/cippp/umbriel/umbrielfx, MIT).
 *
 * What is here is what exists: a compiled program per effect kind, the slot
 * registry on a scene node, and the parameter/uniform table the programs read.
 * Nothing applies a program yet — there is no compositor animation to apply it
 * for, and the drawing side belongs to the render pass, not to this header.
 *
 * Everything is GLES2 only. The constructors take a wlr_renderer because that is
 * what a compositor has after autocreate; they refuse anything else instead of
 * casting it.
 */

#ifndef WLR_USE_UNSTABLE
#error "Add -DWLR_USE_UNSTABLE to enable unstable wlroots features"
#endif

#ifndef WLR_FX_EFFECT_H
#define WLR_FX_EFFECT_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <wlr/render/gles2.h>

struct wlr_egl;
struct wlr_renderer;
struct wlr_scene_node;
struct wlr_scene_output;

struct wlr_fx_effect_shader;

/* Composition slots. Slots 0..2 are persistent window effects and never count as
 * running animations. */
#define FX_ANIMATION_SLOTS 12
#define FX_SLOT_WINDOW 0
#define FX_SLOT_OVERLAY 1
#define FX_SLOT_BORDER_EFFECT 2
#define FX_SLOT_BORDER 3
#define FX_SLOT_DIM_UNFOCUSED 4
#define FX_SLOT_WINDOWS_MOVE 5
#define FX_SLOT_DRAG 6
#define FX_SLOT_WINDOWS_IN 7
#define FX_SLOT_WINDOWS_OUT 8
#define FX_SLOT_SCRATCHPAD 9
#define FX_SLOT_LAYERS 10
#define FX_SLOT_WORKSPACES 11

static inline bool fx_slot_persistent(unsigned slot) { return slot <= FX_SLOT_BORDER_EFFECT; }
static inline bool fx_slot_in_place(unsigned slot) { return slot <= FX_SLOT_OVERLAY; }
static inline bool fx_slot_expands(unsigned slot) { return slot == FX_SLOT_BORDER_EFFECT || slot == FX_SLOT_DRAG; }

/* Programs that ship with wlroots. The two fades are what every compositor
 * writes first, and writing them meant a WM with GLSL in it: a node asks for one
 * by name and the renderer that draws the slot compiles it, once, when the slot
 * is first drawn. */
enum fx_animation_builtin {
	FX_ANIMATION_BUILTIN_NONE = 0,
	/* Out of black: rgb * progress */
	FX_ANIMATION_BUILTIN_FADE_IN,
	/* Into black: rgb * (1 - progress) */
	FX_ANIMATION_BUILTIN_FADE_OUT,
	/* Through black: rgb * |2 * progress - 1|, unchanged at both ends and
	 * black in the middle — one workspace leaves, the other arrives */
	FX_ANIMATION_BUILTIN_FADE_THROUGH,
	/* A restrained squash-and-settle: the frame compressed by 2% across and
	 * 4.5% down at the middle, unchanged at both ends */
	FX_ANIMATION_BUILTIN_SQUASH,
	/* A zoom about the middle: the frame magnified 12% at progress 0 and
	 * settling to the node's own frame at 1 (a window appearing) */
	FX_ANIMATION_BUILTIN_ZOOM_IN,
	/* The other way round: the node's own frame at progress 0, magnified
	 * 12% at 1 (a window leaving) */
	FX_ANIMATION_BUILTIN_ZOOM_OUT,
	FX_ANIMATION_BUILTIN_COUNT,
};

/* The program for a built-in effect on this renderer, compiled on first use and
 * owned by the renderer; NULL when the renderer cannot draw the animation pass
 * at all (Vulkan today) or the built-in is unknown. The caller does not unref
 * it. */
struct wlr_fx_effect_shader *wlr_fx_effect_shader_get_builtin(
	struct wlr_renderer *renderer, enum fx_animation_builtin builtin);

/* Each kind has its own entry point, which is all the wrapper below needs to
 * know about it: the source supplies that function instead of a main(). */
enum fx_effect_kind {
	FX_EFFECT_ANIMATION,
	FX_EFFECT_BORDER,
	FX_EFFECT_WINDOW,
	FX_EFFECT_SCREEN,
	FX_EFFECT_CURSOR,
};

enum fx_uniform_type {
	FX_UNIFORM_FLOAT,
	FX_UNIFORM_VEC2,
	FX_UNIFORM_VEC3,
	FX_UNIFORM_VEC4,
	FX_UNIFORM_INT,
	FX_UNIFORM_BOOL,
};

static inline unsigned fx_uniform_components(enum fx_uniform_type type) {
	switch (type) {
	case FX_UNIFORM_VEC2:
		return 2;
	case FX_UNIFORM_VEC3:
		return 3;
	case FX_UNIFORM_VEC4:
		return 4;
	default:
		return 1;
	}
}

#define FX_UNIFORM_NAME_MAX 32
#define FX_UNIFORM_FLOATS_MAX 32
#define FX_UNIFORMS_MAX 8

/* A named uniform value, uploaded by whoever draws the program. Names are looked
 * up in the program each time it is drawn; nothing is cached here. */
struct fx_uniform {
	char name[FX_UNIFORM_NAME_MAX];
	enum fx_uniform_type type;
	unsigned count;                      /* array elements; 1 for a scalar or vector */
	float floats[FX_UNIFORM_FLOATS_MAX]; /* FLOAT/VEC*: count * components values */
	int32_t ints[4];                     /* INT/BOOL: count values, count <= 4 */
};

struct fx_animation_parameters {
	float progress;
	float linear_progress;
	float direction;
	/* Nonzero and unique for each logical transition, stable while it runs. */
	uint64_t transition_id;
	/* Stable values in [0, 1) for the lifetime of transition_id. */
	float random_seed[4];
	/* Logical pixels the drawn rectangle grows past the node bounds. Recorded
	 * and reported by wlr_scene_node_animation_expand(); nothing honours it
	 * yet. */
	int expand;
	/* Scene logical pixels per effect logical pixel; zero means 1. */
	float scale;
	/* The squash's own two knobs, used by the SQUASH built-in: `squash` is the
	 * horizontal compression at the middle (0 is the built-in's 2%, the
	 * vertical is 2.25 times it), and `edge_fade` (0..1, clamped) blends the
	 * band the squash samples past the node's edge toward the pixel that is
	 * already there, so a larger squash does not stretch the edge texels.
	 * 0 in both is the built-in's own frame. */
	float squash;
	float edge_fade;
	unsigned uniform_count;
	struct fx_uniform uniforms[FX_UNIFORMS_MAX];
};

/* Appends a zeroed uniform entry; NULL when the table is full or the name is
 * too long. Callers fill floats[] or ints[] on the returned entry. */
static inline struct fx_uniform *fx_parameters_add_uniform(
	struct fx_animation_parameters *parameters, const char *name, enum fx_uniform_type type, unsigned count
) {
	struct fx_uniform *uniform;

	if (parameters->uniform_count >= FX_UNIFORMS_MAX
	    || strlen(name) >= FX_UNIFORM_NAME_MAX
	    || count == 0
	    || count * fx_uniform_components(type) > FX_UNIFORM_FLOATS_MAX
	    || ((type == FX_UNIFORM_INT || type == FX_UNIFORM_BOOL) && count > 4)) {
		return NULL;
	}
	uniform = &parameters->uniforms[parameters->uniform_count++];
	memset(uniform, 0, sizeof(*uniform));
	strcpy(uniform->name, name);
	uniform->type = type;
	uniform->count = count;
	return uniform;
}

/* Compiles with the renderer's context, taken for the length of the call and
 * restored afterwards: a compositor can build its programs at startup, when the
 * renderer is not current. The source provides the kind's
 * entry point (vec4 animation(vec2 uv), border, window, screen, cursor) and may
 * use umbriel_time, umbriel_progress, umbriel_clamped_progress, umbriel_pointer,
 * umbriel_scale, umbriel_expand, umbriel_squash, umbriel_edge_fade,
 * umbriel_sample() and umbriel_sample_tex; the
 * wrapper supplies version, precision and main(). Returns NULL for a renderer
 * that is not GLES2, a source that does not compile, or a missing entry point.
 * `label` only names the program in the error log. */
struct wlr_fx_effect_shader *wlr_fx_effect_shader_create(struct wlr_renderer *renderer,
	enum fx_effect_kind kind, const char *source, const char *label);
struct wlr_fx_effect_shader *wlr_fx_effect_shader_ref(struct wlr_fx_effect_shader *shader);
void wlr_fx_effect_shader_unref(struct wlr_fx_effect_shader *shader);
/* A shape-preserving shader only scales its input's alpha uniformly. */
void wlr_fx_effect_shader_set_shape_preserving(struct wlr_fx_effect_shader *shader, bool shape_preserving);
/* True when the linked program has an active uniform of that name. */
bool wlr_fx_effect_shader_reads(const struct wlr_fx_effect_shader *shader, const char *uniform);
enum fx_effect_kind wlr_fx_effect_shader_kind(const struct wlr_fx_effect_shader *shader);
/* The GL program handle, for raw GL calls that upload the uniforms above. */
GLuint wlr_fx_effect_shader_get_program(const struct wlr_fx_effect_shader *shader);

/* ---- Renderer and pass ---- */

/* Create a GLES2 renderer backed by a drm fd. */
struct wlr_renderer *wlr_fx_renderer_create_with_drm_fd(int drm_fd);
/* Create a GLES2 renderer from an existing EGL context. */
struct wlr_renderer *wlr_fx_renderer_create(struct wlr_egl *egl);
/* The GLES2 renderer behind a wlr_renderer; asserts the renderer is GLES2. */
struct wlr_gles2_renderer *wlr_fx_get_renderer(struct wlr_renderer *wlr_renderer);
/* The GLES2 render pass behind a wlr render pass; NULL for a pass that another
 * renderer started (the program and animation API exists on GLES2 only). */
struct wlr_gles2_render_pass *wlr_fx_get_render_pass(struct wlr_render_pass *render_pass);

/* ---- Scene nodes ---- */

/* Slots on one node compose in ascending slot order; a NULL shader removes the
 * slot and frees its parameters. The node holds its own reference to the
 * program. State lives in the node's addon set, so it is freed with the node and
 * `node->data` stays the compositor's. */
void wlr_scene_node_set_animation(struct wlr_scene_node *node, unsigned slot,
	struct wlr_fx_effect_shader *shader,
	const struct fx_animation_parameters *parameters);
void wlr_scene_node_clear_animations(struct wlr_scene_node *node);

/* The same slot, but drawn by a program that ships with wlroots instead of one
 * the compositor compiled: a node that fades does not need GLSL in the WM. A
 * `builtin` of FX_ANIMATION_BUILTIN_NONE (or a NULL slot) removes the slot, the
 * way a NULL shader does. */
void wlr_scene_node_set_animation_builtin(struct wlr_scene_node *node,
	unsigned slot, enum fx_animation_builtin builtin,
	const struct fx_animation_parameters *parameters);

/* What the programs bound on this node require: a persistent slot means the
 * subtree cannot be culled, an in-place one means it cannot be captured. */
struct fx_effect_requirements {
	bool persistent;
	bool in_place;
};
struct fx_effect_requirements wlr_scene_node_effect_requirements(struct wlr_scene_node *node);

/* The largest expand among the slots on this node; 0 without any. */
int wlr_scene_node_animation_expand(struct wlr_scene_node *node);

/* A slot on a scene node: slot number, shader, and parameters. */
struct fx_slot {
	unsigned slot;
	struct wlr_fx_effect_shader *shader;
	/* Set when the slot asked for a built-in instead of a shader: `shader` is
	 * NULL and the drawing side resolves this to the renderer's program. */
	enum fx_animation_builtin builtin;
	struct fx_animation_parameters parameters;
};

/* Iterate over animation slots on a node. Returns the number of slots and
 * fills @slots (up to @max_slots) with slot data. */
unsigned wlr_scene_node_animation_slots(struct wlr_scene_node *node,
	struct fx_slot *slots, unsigned max_slots);
void wlr_scene_output_damage_whole_for_test(struct wlr_scene_output *scene_output);

/* Apply animation effects (slots on scene nodes) to the render pass buffer.
 * Called after all scene content has been rendered but before
 * wlr_render_pass_submit. Walks the scene tree for @scene_output and draws every
 * slot over the box of the node it is on.
 *
 * GLES2 draws the built-in effects with a program compiled on first use and a
 * caller's program as given. Vulkan has no runtime compiler, so it draws the
 * built-ins from the slot's enum instead — the same arithmetic on a copy of the
 * box: the fades multiply it, the squash samples it larger — and skips a slot
 * that carries a program, where the program cannot run (see
 * design-decisions/renderer-divergences.md). */
void wlr_fx_render_pass_end_animation(struct wlr_render_pass *wlr_pass,
		struct wlr_scene_output *scene_output);

/* Apply a single effect program over @box, sampling the current contents of
 * the pass buffer through umbriel_sample(). Exists for tests and for callers
 * that want to drive the effect pipeline directly instead of going through
 * the scene-node slot registry. */
void wlr_fx_render_pass_apply_effect(struct wlr_render_pass *wlr_pass,
		struct wlr_fx_effect_shader *shader,
		const struct fx_animation_parameters *params,
		const struct wlr_box *box);

#endif
