/*
 * Does the blur chain's result depend on the region it is run over?
 *
 * A blur node is re-rendered only where the frame was damaged, so the chain
 * covers the damaged part of the node (plus the reach of its own samples). The
 * question this probe answers is whether running it over a smaller region gives
 * a different picture of the same scene state — the symptom `damage_blur` shows
 * but cannot attribute to the chain, because it renders through a whole
 * compositor.
 *
 * Built and run by hand, like `test-renderer-fds`: it prints numbers instead of
 * asserting, so it can be rerun after a change to the chain's level geometry.
 *
 *     build/test/test-blur-region-probe
 *     WLR_TEST_RENDERER=vulkan build/test/test-blur-region-probe
 *
 * What it does: one scene, one detailed opaque backdrop and one blur node over
 * the middle of it, and the frame is read where the compositor reads it — the
 * output's own buffer, through `render_fixture_read()`. The state never changes
 * between the runs; what changes is the damage, which is how a run is narrowed
 * to a region: a rect of no colour, drawn over everything and invisible, is
 * moved onto the region, so the frame that follows re-renders exactly there and
 * not one pixel of the picture differs. The runs are the damage a real session
 * makes: the node's own box, a band that reaches past its right edge (a window
 * leaving from there), a sliver inside it, and the whole output.
 *
 * The comparison is against a full frame of the same state, not against a
 * poisoned chain: on this path the chain reads the pass' buffer, and a full
 * frame has just made that buffer the picture, so there is nothing to poison —
 * what a wrong region can still do is sample the wrong texel for the region's
 * origin, which is what the numbers show.
 *
 * GLES2:
 *
 *   the node against its sharp backdrop  43200 px (worst 127)  the chain draws
 *   the node twice in a row                  0 px              repeatable
 *   a band past the node's edge              0 px              region-independent
 *   a sliver inside the node                 0 px              of the region's origin
 *   the whole buffer                         0 px              the same node
 *
 * Vulkan gives the same five numbers, pixel for pixel.
 *
 * So the region the chain runs over does not change its output over the drawn
 * area — the damage `damage_blur` renders around is not what made the pictures
 * differ.
 *
 * The numbers were checked against a mutation: an opaque marker instead of the
 * transparent one, and every partial run reports exactly its region (43200 px
 * for the band, 3200 px for the sliver), which is what makes a 0 above mean
 * "the region was redrawn and came out the same" and not "nothing was read".
 *
 * The first line is the guard: a blur that silently draws nothing would make
 * every other number 0 and the probe look perfect, so the program fails when the
 * node's box does not differ from the sharp backdrop.
 *
 * Vulkan: this used to draw into an allocator buffer of its own and read that
 * back, and on Vulkan the readback returned an image that was never drawn (the
 * pattern came back in the left quarter, black everywhere else), so the numbers
 * were not the chain's and the question could not be asked. The target is the
 * output's buffer now, the path the compositor and `test_blur_properties` use,
 * and it reads back on both renderers.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include <drm_fourcc.h>
#include <pixman.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/fx_effect.h>
#include <wlr/render/pass.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_scene.h>

#include "render_fixture.h"

#define W 640
#define H 480
#define CELL 16

/* The node, a band that covers it and reaches past its right edge, a sliver
 * inside it, and the whole output */
static const struct wlr_box NODE = {200, 150, 240, 180};
static const struct wlr_box WIDE = {200, 150, 300, 180};
static const struct wlr_box SLIVER = {400, 200, 40, 80};
static const struct wlr_box ALL = {0, 0, W, H};

struct probe {
	struct render_fixture fx;
	struct wlr_scene_blur *blur;
	/* No colour at all, and drawn above everything: moving it damages the
	 * region it covers and leaves the picture alone */
	struct wlr_scene_rect *marker;
};

/* Detail at the pixel scale, so a chain that samples the wrong texel shows it.
 * Opaque everywhere: the blur reads this, and a backdrop with transparent gaps
 * would let the output's own previous pixels through it. */
static struct wlr_buffer *create_pattern(struct render_fixture *fx) {
	const struct wlr_drm_format_set *formats =
		wlr_renderer_get_texture_formats(fx->renderer,
			fx->renderer->render_buffer_caps);
	assert(formats != NULL);
	const struct wlr_drm_format *format =
		wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
	assert(format != NULL);

	struct wlr_buffer *buffer =
		wlr_allocator_create_buffer(fx->allocator, W, H, format);
	assert(buffer != NULL);

	struct wlr_render_pass *pass =
		wlr_renderer_begin_buffer_pass(fx->renderer, buffer, NULL);
	assert(pass != NULL);
	for (int y = 0; y < H; y += CELL) {
		for (int x = 0; x < W; x += CELL) {
			float r = (float)((x * 37 + y * 11) % 255) / 255.0f;
			float g = (float)((x * 13 + y * 67) % 255) / 255.0f;
			float b = (float)((x * 91 + y * 5) % 255) / 255.0f;
			wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
				.box = {x, y, CELL, CELL},
				.color = {r, g, b, 1.0f},
			});
		}
	}
	assert(wlr_render_pass_submit(pass));
	return buffer;
}

struct diff {
	int count, worst;
	int min_x, max_x, min_y, max_y;
};

static struct diff compare(const uint32_t *a, const uint32_t *b,
		const struct wlr_box *box) {
	struct diff d = { .count = 0, .worst = 0,
		.min_x = 1 << 30, .min_y = 1 << 30, .max_x = -1, .max_y = -1 };
	for (int y = box->y; y < box->y + box->height; y++) {
		for (int x = box->x; x < box->x + box->width; x++) {
			uint32_t pa = render_frame_pixel(a, W, x, y);
			uint32_t pb = render_frame_pixel(b, W, x, y);
			int delta = 0;
			for (int shift = 0; shift < 24; shift += 8) {
				int da = abs((int)((pa >> shift) & 0xff) -
					(int)((pb >> shift) & 0xff));
				if (da > delta) {
					delta = da;
				}
			}
			if (delta != 0) {
				d.count++;
				if (delta > d.worst) {
					d.worst = delta;
				}
				if (x < d.min_x) d.min_x = x;
				if (x > d.max_x) d.max_x = x;
				if (y < d.min_y) d.min_y = y;
				if (y > d.max_y) d.max_y = y;
			}
		}
	}
	return d;
}

static void report(const char *name, struct diff d) {
	printf("%s: %d pixels differ, worst %d", name, d.count, d.worst);
	if (d.count > 0) {
		printf(", x %d..%d, y %d..%d", d.min_x, d.max_x, d.min_y, d.max_y);
	}
	printf("\n");
}

/* The state in full, over the whole output, and the frame it draws */
static uint32_t *full_frame(struct probe *p) {
	wlr_scene_node_set_enabled(&p->marker->node, false);
	wlr_scene_output_damage_whole_for_test(p->fx.scene_output);
	uint32_t *frame = render_fixture_frame(&p->fx);
	assert(frame != NULL);
	return frame;
}

struct pair {
	uint32_t *reference;
	uint32_t *after;
	int damaged;
};

/* The state in full once, then the same state with only `region` damaged: the
 * frame that comes back is the partial render over a picture that was already
 * right everywhere */
static struct pair partial(struct probe *p, const struct wlr_box *region) {
	struct pair out = {0};

	/* The swapchain keeps more than one buffer and a partial render lands on
	 * whichever comes next: all of them have to hold the state before the
	 * damage is asked for, or the frame read is the picture of another buffer */
	for (int i = 0; i < 4; i++) {
		free(out.reference);
		out.reference = full_frame(p);
	}

	wlr_scene_rect_set_size(p->marker, region->width, region->height);
	wlr_scene_node_set_position(&p->marker->node, region->x, region->y);
	wlr_scene_node_set_enabled(&p->marker->node, true);

	pixman_region32_t damage;
	pixman_region32_init(&damage);
	assert(render_fixture_frame_damage(&p->fx, &damage));
	int n = 0;
	const pixman_box32_t *rects = pixman_region32_rectangles(&damage, &n);
	for (int i = 0; i < n; i++) {
		out.damaged += (rects[i].x2 - rects[i].x1) *
			(rects[i].y2 - rects[i].y1);
	}
	pixman_region32_fini(&damage);

	out.after = render_fixture_read(&p->fx);
	assert(out.after != NULL);
	return out;
}

int main(void) {
	struct probe p;
	assert(render_fixture_init(&p.fx, W, H));
	/* The output's buffer is the target of every pass here: a direct scanout
	 * of the backdrop would be a frame the chain never touched */
	p.fx.scene->direct_scanout = false;
	wlr_scene_set_blur_data(p.fx.scene, 3, 5, 0.0f, 1.0f, 1.0f, 1.0f);

	struct wlr_buffer *pattern = create_pattern(&p.fx);
	struct wlr_scene_buffer *backdrop =
		wlr_scene_buffer_create(&p.fx.scene->tree, pattern);
	assert(backdrop != NULL);
	/* The node holds its own reference */
	wlr_buffer_drop(pattern);

	p.blur = wlr_scene_blur_create(&p.fx.scene->tree, NODE.width, NODE.height);
	assert(p.blur != NULL);
	wlr_scene_node_set_position(&p.blur->node, NODE.x, NODE.y);

	/* Last, so it is above the blur, and of no colour, so it is never seen */
	p.marker = wlr_scene_rect_create(&p.fx.scene->tree, 1, 1,
		(float[4]){0.0f, 0.0f, 0.0f, 0.0f});
	assert(p.marker != NULL);
	wlr_scene_node_set_enabled(&p.marker->node, false);

	/* The chain draws: the node against the same backdrop without it */
	wlr_scene_node_set_enabled(&p.blur->node, false);
	uint32_t *sharp = full_frame(&p);
	wlr_scene_node_set_enabled(&p.blur->node, true);
	uint32_t *node = full_frame(&p);
	struct diff drawn = compare(node, sharp, &NODE);
	report("the node against its sharp backdrop", drawn);
	free(sharp);

	/* Twice in a row, before any partial run: the same frame is the same
	 * picture */
	uint32_t *again = full_frame(&p);
	report("the node twice in a row", compare(node, again, &NODE));
	free(again);

	/* A band that reaches past the node's right edge: the damage of a window
	 * leaving from there, and of a pointer at that edge */
	struct pair wide = partial(&p, &WIDE);
	printf("  (the band's damage: %d px)\n", wide.damaged);
	report("a band past the node's edge, against the node",
		compare(node, wide.after, &NODE));
	free(wide.reference);
	free(wide.after);

	/* A sliver inside the node */
	struct pair sliver = partial(&p, &SLIVER);
	printf("  (the sliver's damage: %d px)\n", sliver.damaged);
	report("a sliver inside the node, against the node",
		compare(node, sliver.after, &SLIVER));
	free(sliver.reference);
	free(sliver.after);

	/* The whole output: the chain runs over everything it could want */
	struct pair all = partial(&p, &ALL);
	printf("  (the whole output's damage: %d px)\n", all.damaged);
	report("the whole buffer, against the node",
		compare(node, all.after, &NODE));
	free(all.reference);
	free(all.after);
	free(node);

	render_fixture_fini(&p.fx);

	/* A chain that drew nothing would make every number below the first one 0
	 * and read as a perfect result: the node's own box is the guard */
	if (drawn.count == 0) {
		fprintf(stderr, "the blur drew nothing over the node: the numbers "
			"above say nothing about the region\n");
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}
