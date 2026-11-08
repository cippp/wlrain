/*
 * A compositor written for scenefx 0.5.0, compiled against the compatibility
 * shim: the only headers it includes and the only names it calls are scenefx's.
 * Registered only with -Dfx_scenefx_compat=true.
 *
 * What this test is for: the shim maps names, so the way it breaks is a rename
 * of a canonical symbol that nobody propagated. A rename fails this at compile
 * time — the build, not the run, is the assertion — and that is the signal the
 * lifetime rule in docs/design-decisions/scenefx-compat-shim.md asks for.
 *
 * It runs too, because a shim that compiles but does not link (a name mapped to
 * a function that does not exist) would otherwise pass: the tree it builds is a
 * window, its border ring, the blur under it and its shadow.
 */
#include <assert.h>
#include <stdio.h>

#include <scenefx/types/wlr_scene.h>
#include <scenefx/types/fx/blur_data.h>
#include <scenefx/types/fx/clipped_region.h>
#include <scenefx/types/fx/gradient.h>

static const float BORDER[4] = {0.2f, 0.4f, 0.6f, 1.0f};

int main(void) {
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene != NULL);

	// The window the decorations belong to, as a plain solid rect
	struct wlr_scene_rect *window = wlr_scene_rect_create(&scene->tree,
		640, 480, BORDER);
	assert(window != NULL);
	wlr_scene_rect_set_corner_radii(window, corner_radii_all(12));

	// The border: a rounded rect with the interior cut out
	struct wlr_scene_rect *border = wlr_scene_rect_create(&scene->tree,
		648, 488, BORDER);
	assert(border != NULL);
	wlr_scene_rect_set_corner_radii(border, corner_radii_all(12));

	struct clipped_region ring = clipped_region_get_default();
	ring.area = (struct wlr_box) {
		.x = 4, .y = 4, .width = 640, .height = 480,
	};
	ring.corners = corner_radii_all(8);
	wlr_scene_rect_set_clipped_region(border, ring);

	// The backdrop: a blur the scene's parameters drive
	struct wlr_scene_blur *blur = wlr_scene_blur_create(&scene->tree, 640, 480);
	assert(blur != NULL);
	wlr_scene_blur_set_size(blur, 648, 488);
	assert(blur_data_get_default().num_passes >= 0);

	// The shadow behind both
	struct wlr_scene_shadow *shadow = wlr_scene_shadow_create(&scene->tree,
		648, 488, 12, 20.0f, (const float[4]) {0.0f, 0.0f, 0.0f, 0.5f});
	assert(shadow != NULL);
	wlr_scene_shadow_set_corner_radius(shadow, 12);
	wlr_scene_shadow_set_blur_sigma(shadow, 20.0f);
	wlr_scene_shadow_set_color(shadow, (const float[4]) {0.0f, 0.0f, 0.0f, 0.5f});

	// A gradient border, the way scenefx builds one: the fill of the ring is a
	// gradient whose range is the window's size, and the stops are not owned by
	// the rect
	const float stops[] = {
		0.16f, 0.16f, 0.16f, 1.0f,
		0.08f, 0.08f, 0.08f, 1.0f,
	};
	struct fx_gradient gradient = {
		.kind = FX_GRADIENT_LINEAR,
		.angle = 90.0f,
		.range = { .x = 0, .y = 0, .width = 648, .height = 488 },
		.origin = { 0.5f, 0.5f },
		.blend = true,
		.colors_size = 2,
		.colors = stops,
	};
	wlr_scene_rect_set_gradient(border, &gradient);
	assert(fx_gradient_compare_equal(&gradient, &gradient));

	wlr_scene_node_set_position(&shadow->node, 8, 8);
	wlr_scene_node_set_position(&blur->node, 4, 4);
	wlr_scene_node_set_position(&border->node, 0, 0);
	wlr_scene_node_set_position(&window->node, 4, 4);

	wlr_scene_node_destroy(&scene->tree.node);

	printf("scenefx_compat: a scenefx scene compiles and links\n");
	return 0;
}
