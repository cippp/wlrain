#include <assert.h>
#include <math.h>
#include <wlr/render/pass.h>
#include <wlr/types/wlr_scene.h>

#include "render/fx_animation.h"
#include "types/wlr_scene.h"
#include "render/gles2.h"
#include "render/vulkan.h"

/* The box a node covers, in the scene output's coordinates. A buffer node is
 * its buffer; a tree node is its bounding box when it has one, because a tree
 * has no geometry of its own. */
static bool node_box(struct wlr_scene_node *node, int lx, int ly,
		struct wlr_box *box) {
	if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(node);
		if (buffer->buffer == NULL) {
			return false;
		}
		*box = (struct wlr_box){
			.x = lx,
			.y = ly,
			.width = buffer->buffer->width,
			.height = buffer->buffer->height,
		};
		return true;
	}

	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *tree = wlr_scene_tree_from_node(node);
		if (!tree->bounding_box_valid) {
			return false;
		}
		*box = (struct wlr_box){
			.x = lx + tree->bounding_box.x,
			.y = ly + tree->bounding_box.y,
			.width = tree->bounding_box.width,
			.height = tree->bounding_box.height,
		};
		return true;
	}

	return false;
}

static void walk(struct wlr_scene_node *node, int lx, int ly,
		fx_animation_draw_fn draw, void *ctx) {
	if (!node->enabled) {
		return;
	}

	lx += node->x;
	ly += node->y;

	struct fx_slot slots[FX_ANIMATION_SLOTS];
	unsigned count = wlr_scene_node_animation_slots(node, slots,
		FX_ANIMATION_SLOTS);
	if (count > 0) {
		pixman_region32_t visible;
		pixman_region32_init(&visible);
		scene_node_get_visible_region(node, &visible);

		struct wlr_box box;
		if (node_box(node, lx, ly, &box) &&
				box.width > 0 && box.height > 0 &&
				!pixman_region32_empty(&visible)) {
			for (unsigned i = 0; i < count; i++) {
				draw(ctx, &slots[i], &box, &visible);
			}
		}
		pixman_region32_fini(&visible);
		// The slots hold a reference each, whether they were drawn or not
		for (unsigned i = 0; i < count; i++) {
			if (slots[i].shader != NULL) {
				wlr_fx_effect_shader_unref(slots[i].shader);
			}
		}
	}

	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *tree = wlr_scene_tree_from_node(node);
		struct wlr_scene_node *child;
		wl_list_for_each(child, &tree->children, link) {
			walk(child, lx, ly, draw, ctx);
		}
	}
}

void fx_animation_walk(struct wlr_scene_node *node, fx_animation_draw_fn draw,
		void *ctx) {
	if (node == NULL || draw == NULL) {
		return;
	}
	walk(node, 0, 0, draw, ctx);
}

bool fx_animation_builtin_at(enum fx_animation_builtin builtin,
		float progress, float squash, float edge_fade, float *factor,
		float *scale_x, float *scale_y, float *out_edge_fade) {
	if (progress < 0.0f) {
		progress = 0.0f;
	} else if (progress > 1.0f) {
		progress = 1.0f;
	}

	*factor = 1.0f;
	*scale_x = 1.0f;
	*scale_y = 1.0f;
	*out_edge_fade = 0.0f;

	switch (builtin) {
	case FX_ANIMATION_BUILTIN_FADE_IN:
		*factor = progress;
		return true;
	case FX_ANIMATION_BUILTIN_FADE_OUT:
		*factor = 1.0f - progress;
		return true;
	case FX_ANIMATION_BUILTIN_FADE_THROUGH:
		*factor = fabsf(2.0f * progress - 1.0f);
		return true;
	case FX_ANIMATION_BUILTIN_SQUASH:
		/* The same numbers as the GLES2 built-in's program
		 * (render/gles2/fx_effect.c): a pulse that is 0 at both ends and 1 in
		 * the middle, shrinking the box by 2% across and 4.5% down (squash 0
		 * is those, a larger value scales both), which is drawn by sampling it
		 * larger - `(uv - 0.5) / scale + 0.5` there, the inverse scale here.
		 * `edge_fade` is the edge fade the Vulkan draw needs to mix the outer
		 * band with the pixel already there. A test asserts both on the same
		 * pixels (test/test_animation.c), so the two cannot drift apart
		 * quietly. */
		{
			float s = squash > 0.0f ? squash : 0.02f;
			float pulse = 16.0f * progress * progress *
				(1.0f - progress) * (1.0f - progress);
			*scale_x = 1.0f - s * pulse;
			*scale_y = 1.0f - 2.25f * s * pulse;
			*out_edge_fade = edge_fade > 0.0f ? (edge_fade < 1.0f ?
				edge_fade : 1.0f) : 0.0f;
		}
		return true;
	case FX_ANIMATION_BUILTIN_ZOOM_IN:
		/* The same numbers as the GLES2 built-in's program
		 * (render/gles2/fx_effect.c): the frame magnified 12% at progress 0,
		 * settling on its own frame at 1. The Vulkan draw takes the same
		 * scale as the content magnification, the inverse of what the program
		 * divides by. */
		*scale_x = *scale_y = 1.0f + 0.12f * (1.0f - progress);
		return true;
	case FX_ANIMATION_BUILTIN_ZOOM_OUT:
		*scale_x = *scale_y = 1.0f + 0.12f * progress;
		return true;
	case FX_ANIMATION_BUILTIN_NONE:
	case FX_ANIMATION_BUILTIN_COUNT:
		break;
	}
	return false;
}

void wlr_fx_render_pass_end_animation(struct wlr_render_pass *wlr_pass,
		struct wlr_scene_output *scene_output) {
	if (wlr_pass == NULL || scene_output == NULL) {
		return;
	}

	if (is_gles2_render_pass(wlr_pass)) {
		wlr_gles2_fx_end_animation(wlr_pass, scene_output);
	} else if (is_vulkan_render_pass(wlr_pass)) {
		struct wlr_vk_render_pass *pass =
			wl_container_of(wlr_pass, pass, base);
		vulkan_fx_end_animation(pass, scene_output);
	}
}
