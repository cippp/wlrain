/*
 * Per-node effect slots, ported from umbrielfx (MIT).
 *
 * The slot registry is scene state, not renderer state: it exists whether or not
 * a renderer was compiled in, and the drawing side (which does need one) reads
 * it. It lives in the node's addon set rather than in `node->data`, which belongs
 * to the compositor, and the addon is destroyed with the node, so a slot cannot
 * outlive what it is attached to.
 */

#include <stdlib.h>
#include <wayland-server-core.h>
#include <wlr/render/fx_effect.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/addon.h>
#include <wlr/util/log.h>
#include "types/wlr_scene.h"

struct fx_slot_internal {
	unsigned slot;
	struct wlr_fx_effect_shader *shader;
	enum fx_animation_builtin builtin;
	struct fx_animation_parameters parameters;
	struct wl_list link; /* fx_node_state.slots, ascending slot */
};

struct fx_node_state {
	struct wlr_addon addon;
	struct wl_list slots; /* struct fx_slot_internal */
};

static void fx_node_state_destroy(struct fx_node_state *state) {
	struct fx_slot_internal *slot, *tmp;
	wl_list_for_each_safe(slot, tmp, &state->slots, link) {
		wl_list_remove(&slot->link);
		wlr_fx_effect_shader_unref(slot->shader);
		free(slot);
	}
	free(state);
}

static void fx_node_state_handle_destroy(struct wlr_addon *addon) {
	struct fx_node_state *state = wl_container_of(addon, state, addon);
	wlr_addon_finish(addon);
	fx_node_state_destroy(state);
}

static const struct wlr_addon_interface fx_node_state_impl = {
	.name = "fx_node_state",
	.destroy = fx_node_state_handle_destroy,
};

static struct fx_node_state *fx_node_state_get(struct wlr_scene_node *node) {
	struct wlr_addon *addon = wlr_addon_find(&node->addons, NULL, &fx_node_state_impl);
	if (addon == NULL) {
		return NULL;
	}
	struct fx_node_state *state = wl_container_of(addon, state, addon);
	return state;
}

/* A slot is either a program the caller compiled (`shader`) or one of the
 * built-ins, resolved to the renderer's program when it is drawn; neither means
 * "remove this slot". */
static void
fx_set_slot(struct wlr_scene_node *node, unsigned slot,
		struct wlr_fx_effect_shader *shader, enum fx_animation_builtin builtin,
		const struct fx_animation_parameters *parameters) {
	if (node == NULL) {
		return;
	}
	if (slot >= FX_ANIMATION_SLOTS) {
		wlr_log(WLR_ERROR, "Effect slot %u is out of range", slot);
		return;
	}

	struct fx_node_state *state = fx_node_state_get(node);

	struct fx_slot_internal *old = NULL;
	if (state != NULL) {
		struct fx_slot_internal *iter;
		wl_list_for_each(iter, &state->slots, link) {
			if (iter->slot == slot) {
				old = iter;
				break;
			}
		}
	}
	if (old != NULL) {
		wl_list_remove(&old->link);
		wlr_fx_effect_shader_unref(old->shader);
		free(old);
	}

	if (shader == NULL && builtin == FX_ANIMATION_BUILTIN_NONE) {
		// Removing the last slot takes the state with it, so an unused node
		// does not keep an addon around.
		if (state != NULL && wl_list_empty(&state->slots)) {
			wlr_addon_finish(&state->addon);
			fx_node_state_destroy(state);
		}
		// The node may have grown past its box (parameters.expand) and does
		// not now: what was drawn out there has to be repainted.
		scene_node_damage_extents(node);
		return;
	}

	if (state == NULL) {
		state = calloc(1, sizeof(*state));
		if (state == NULL) {
			return;
		}
		wl_list_init(&state->slots);
		wlr_addon_init(&state->addon, &node->addons, NULL, &fx_node_state_impl);
	}

	struct fx_slot_internal *slot_entry = calloc(1, sizeof(*slot_entry));
	if (slot_entry == NULL) {
		return;
	}
	*slot_entry = (struct fx_slot_internal){
		.slot = slot,
		.shader = wlr_fx_effect_shader_ref(shader),
		.builtin = builtin,
	};
	if (parameters != NULL) {
		slot_entry->parameters = *parameters;
	}

	// Ascending slot order is the composition order.
	struct wl_list *before = &state->slots;
	struct fx_slot_internal *iter;
	wl_list_for_each(iter, &state->slots, link) {
		if (iter->slot > slot) {
			before = &iter->link;
			break;
		}
	}
	wl_list_insert(before, &slot_entry->link);

	// A slot can draw outside the node's box (parameters.expand), and the scene
	// has to damage that area too: it asks the slots for it (see
	// wlr_scene_node_animation_expand()).
	scene_node_damage_extents(node);
}

void wlr_scene_node_set_animation(struct wlr_scene_node *node, unsigned slot,
		struct wlr_fx_effect_shader *shader,
		const struct fx_animation_parameters *parameters) {
	fx_set_slot(node, slot, shader, FX_ANIMATION_BUILTIN_NONE, parameters);
}

void wlr_scene_node_set_animation_builtin(struct wlr_scene_node *node,
		unsigned slot, enum fx_animation_builtin builtin,
		const struct fx_animation_parameters *parameters) {
	fx_set_slot(node, slot, NULL, builtin, parameters);
}

/* The slot a running transition belongs to, by what it animates. A slot that is
 * not a window appearing or leaving has no other owner, so the progress of one
 * transition lands in one place and two of them do not fight over a slot. */
static void fx_set_transition_ex(struct wlr_scene_node *node, unsigned slot,
		enum fx_animation_builtin builtin, float progress, float squash,
		float edge_fade) {
	/* A finished transition is the node's own frame: the slot goes away instead
	 * of being drawn with a program that would return the frame unchanged.
	 * `!(p < 1)` and not `p >= 1` so a NaN removes the slot too rather than
	 * leaving it stuck at a progress nobody can advance. */
	if (!(progress < 1.0f)) {
		fx_set_slot(node, slot, NULL, FX_ANIMATION_BUILTIN_NONE, NULL);
		return;
	}
	if (progress < 0.0f) {
		progress = 0.0f;
	}

	struct fx_animation_parameters parameters = {0};
	parameters.progress = progress;
	parameters.linear_progress = progress;
	parameters.squash = squash;
	parameters.edge_fade = edge_fade;
	fx_set_slot(node, slot, NULL, builtin, &parameters);
}

static void fx_set_transition(struct wlr_scene_node *node, unsigned slot,
		enum fx_animation_builtin builtin, float progress) {
	fx_set_transition_ex(node, slot, builtin, progress, 0.0f, 0.0f);
}

void wlr_scene_node_set_animation_fade(struct wlr_scene_node *node,
		enum wlr_scene_animation_fade fade, float progress) {
	switch (fade) {
	case WLR_SCENE_ANIMATION_FADE_IN:
		fx_set_transition(node, FX_SLOT_WINDOWS_IN,
			FX_ANIMATION_BUILTIN_FADE_IN, progress);
		break;
	case WLR_SCENE_ANIMATION_FADE_OUT:
		fx_set_transition(node, FX_SLOT_WINDOWS_OUT,
			FX_ANIMATION_BUILTIN_FADE_OUT, progress);
		break;
	case WLR_SCENE_ANIMATION_FADE_THROUGH:
		fx_set_transition(node, FX_SLOT_WORKSPACES,
			FX_ANIMATION_BUILTIN_FADE_THROUGH, progress);
		break;
	}
}

void wlr_scene_node_set_animation_move(struct wlr_scene_node *node,
		float progress) {
	fx_set_transition(node, FX_SLOT_WINDOWS_MOVE,
		FX_ANIMATION_BUILTIN_SQUASH, progress);
}

void wlr_scene_node_set_animation_squash(struct wlr_scene_node *node,
		float progress, float squash, float edge_fade) {
	/* Written as positive tests so a NaN lands on off */
	if (!(squash > 0.0f)) {
		squash = 0.0f;
	} else if (squash > 1.0f) {
		squash = 1.0f;
	}
	if (!(edge_fade > 0.0f)) {
		edge_fade = 0.0f;
	} else if (edge_fade > 1.0f) {
		edge_fade = 1.0f;
	}
	fx_set_transition_ex(node, FX_SLOT_WINDOWS_MOVE,
		FX_ANIMATION_BUILTIN_SQUASH, progress, squash, edge_fade);
}

void wlr_scene_node_set_animation_zoom(struct wlr_scene_node *node,
		enum wlr_scene_animation_zoom zoom, float progress) {
	switch (zoom) {
	case WLR_SCENE_ANIMATION_ZOOM_IN:
		fx_set_transition(node, FX_SLOT_WINDOWS_IN,
			FX_ANIMATION_BUILTIN_ZOOM_IN, progress);
		break;
	case WLR_SCENE_ANIMATION_ZOOM_OUT:
		fx_set_transition(node, FX_SLOT_WINDOWS_OUT,
			FX_ANIMATION_BUILTIN_ZOOM_OUT, progress);
		break;
	}
}

void wlr_scene_node_clear_animations(struct wlr_scene_node *node) {
	if (node == NULL) {
		return;
	}
	struct fx_node_state *state = fx_node_state_get(node);
	if (state == NULL) {
		return;
	}
	wlr_addon_finish(&state->addon);
	fx_node_state_destroy(state);

	scene_node_damage_extents(node);
}

struct fx_effect_requirements wlr_scene_node_effect_requirements(struct wlr_scene_node *node) {
	struct fx_effect_requirements requirements = {0};
	struct fx_node_state *state = node != NULL ? fx_node_state_get(node) : NULL;
	if (state == NULL) {
		return requirements;
	}

	struct fx_slot_internal *slot;
	wl_list_for_each(slot, &state->slots, link) {
		requirements.persistent |= fx_slot_persistent(slot->slot);
		requirements.in_place |= fx_slot_in_place(slot->slot);
	}
	return requirements;
}

int wlr_scene_node_animation_expand(struct wlr_scene_node *node) {
	struct fx_node_state *state = node != NULL ? fx_node_state_get(node) : NULL;
	if (state == NULL) {
		return 0;
	}

	int expand = 0;
	struct fx_slot_internal *slot;
	wl_list_for_each(slot, &state->slots, link) {
		if (slot->parameters.expand > expand) {
			expand = slot->parameters.expand;
		}
	}
	return expand;
}

void wlr_scene_output_damage_whole_for_test(struct wlr_scene_output *scene_output) {
	if (scene_output == NULL) {
		return;
	}
	pixman_region32_t region;
	pixman_region32_init_rect(&region, 0, 0,
		scene_output->output->width, scene_output->output->height);
	wlr_scene_output_damage(scene_output, &region);
	pixman_region32_fini(&region);
}

unsigned wlr_scene_node_animation_slots(struct wlr_scene_node *node,
		struct fx_slot *slots, unsigned max_slots) {
	if (node == NULL || slots == NULL || max_slots == 0) {
		return 0;
	}

	struct fx_node_state *state = fx_node_state_get(node);
	if (state == NULL) {
		return 0;
	}

	unsigned count = 0;
	struct fx_slot_internal *iter;
	wl_list_for_each(iter, &state->slots, link) {
		if (count < max_slots) {
			slots[count] = (struct fx_slot){
				.slot = iter->slot,
				.shader = iter->shader,
				.builtin = iter->builtin,
				.parameters = iter->parameters,
			};
			// Take a reference so the caller's copy stays valid
			if (slots[count].shader != NULL) {
				wlr_fx_effect_shader_ref(slots[count].shader);
			}
			count++;
		} else {
			break;
		}
	}
	return count;
}
