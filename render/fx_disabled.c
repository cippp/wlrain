/*
 * The effect API with the effects compiled out (`-Dfx=disabled`).
 *
 * The rule from docs/design-decisions/fx-build-option.md: only code is
 * conditional. The headers, the struct layouts and the entry points are the same
 * in both configurations and these entry points become no-ops, so a compositor
 * built once runs against either build — it just draws no effect. Returning a
 * failure instead of a half-built object is what makes a disabled build honest:
 * a caller that needed the object sees NULL, it does not get one that draws
 * nothing.
 *
 * The scene nodes themselves (blur, shadow, corner radius) are not conditional:
 * they are part of wlr_scene.c, they draw through the render pass hooks, and a
 * renderer built without the effects reports those hooks as NULL — which the
 * public entry points already treat as "draw nothing".
 */

#include <wlr/render/fx_effect.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_ext_background_effect_v1.h>
#include <wlr/types/wlr_scene.h>

/* ---- Effect programs ---- */

struct wlr_fx_effect_shader *wlr_fx_effect_shader_create(struct wlr_renderer *renderer,
		enum fx_effect_kind kind, const char *source, const char *label) {
	return NULL;
}

struct wlr_fx_effect_shader *wlr_fx_effect_shader_ref(
		struct wlr_fx_effect_shader *shader) {
	return NULL;
}

void wlr_fx_effect_shader_unref(struct wlr_fx_effect_shader *shader) {
}

void wlr_fx_effect_shader_set_shape_preserving(
		struct wlr_fx_effect_shader *shader, bool shape_preserving) {
}

bool wlr_fx_effect_shader_reads(const struct wlr_fx_effect_shader *shader,
		const char *uniform) {
	return false;
}

enum fx_effect_kind wlr_fx_effect_shader_kind(
		const struct wlr_fx_effect_shader *shader) {
	return FX_EFFECT_ANIMATION;
}

GLuint wlr_fx_effect_shader_get_program(const struct wlr_fx_effect_shader *shader) {
	return 0;
}

/* ---- Renderer and pass ---- */

struct wlr_renderer *wlr_fx_renderer_create_with_drm_fd(int drm_fd) {
	return NULL;
}

struct wlr_renderer *wlr_fx_renderer_create(struct wlr_egl *egl) {
	return NULL;
}

struct wlr_gles2_renderer *wlr_fx_get_renderer(struct wlr_renderer *wlr_renderer) {
	return NULL;
}

struct wlr_gles2_render_pass *wlr_fx_get_render_pass(
		struct wlr_render_pass *render_pass) {
	return NULL;
}

/* ---- Scene nodes ---- */

void wlr_scene_node_set_animation(struct wlr_scene_node *node, unsigned slot,
		struct wlr_fx_effect_shader *shader,
		const struct fx_animation_parameters *parameters) {
}

void wlr_scene_node_set_animation_builtin(struct wlr_scene_node *node,
		unsigned slot, enum fx_animation_builtin builtin,
		const struct fx_animation_parameters *parameters) {
}

void wlr_scene_node_set_animation_fade(struct wlr_scene_node *node,
		enum wlr_scene_animation_fade fade, float progress) {
}

void wlr_scene_node_set_animation_move(struct wlr_scene_node *node,
		float progress) {
}

void wlr_scene_node_clear_animations(struct wlr_scene_node *node) {
}

struct wlr_fx_effect_shader *wlr_fx_effect_shader_get_builtin(
		struct wlr_renderer *renderer, enum fx_animation_builtin builtin) {
	return NULL;
}

struct fx_effect_requirements wlr_scene_node_effect_requirements(
		struct wlr_scene_node *node) {
	struct fx_effect_requirements requirements = {0};
	return requirements;
}

int wlr_scene_node_animation_expand(struct wlr_scene_node *node) {
	return 0;
}

unsigned wlr_scene_node_animation_slots(struct wlr_scene_node *node,
		struct fx_slot *slots, unsigned max_slots) {
	return 0;
}

void wlr_scene_output_damage_whole_for_test(
		struct wlr_scene_output *scene_output) {
}

void wlr_fx_render_pass_end_animation(struct wlr_render_pass *wlr_pass,
		struct wlr_scene_output *scene_output) {
}

void wlr_fx_render_pass_apply_effect(struct wlr_render_pass *wlr_pass,
		struct wlr_fx_effect_shader *shader,
		const struct fx_animation_parameters *params,
		const struct wlr_box *box) {
}

/* ---- The protocol the effects answer to ---- */

struct wlr_ext_background_effect_manager_v1 *wlr_ext_background_effect_manager_v1_create(
		struct wl_display *display, uint32_t version, uint32_t capabilities) {
	return NULL;
}
