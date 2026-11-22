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
 * What it does: the same detailed, opaque backdrop and the same node go through
 * the render pass with the clip set to the node, to a band that reaches past the
 * node's right edge (the damage a window leaving from there produces), to a
 * sliver inside the node, to the whole buffer, and the node twice in a row.
 * Before each measured run the chain's own buffers are filled with a black
 * backdrop, so a step that samples outside the part of a level it wrote brings
 * black in rather than a pixel that happens to match.
 *
 * GLES2 (checked twice, identical):
 *
 *   node vs sharp backdrop      43200 px (worst 127)   the chain does draw
 *   node twice in a row             0 px               repeatable
 *   band past the edge vs node      0 px               region-independent
 *   the same band again             0 px               repeatable
 *   sliver inside the node          0 px               on both sides of the edge
 *   whole buffer vs sharp       43200 px               the whole of the node
 *
 * So on GLES2 the region the chain runs over does not change its output over the
 * drawn area — the damage `damage_blur` renders around is not what made the
 * pictures differ. That is the answer to the question the probe was written for.
 *
 * Vulkan does not measure anything with this binary, and the numbers it prints
 * are not the chain's: in the node's box the readback is zero even in the
 * comparison against the sharp backdrop, with the whole buffer as the clip, and
 * with a magenta rect drawn after the blur (which does come back on GLES2). The
 * reason is the readback, not the pass: with the backdrop dumped to a file, what
 * Vulkan reads back is not what was drawn — the coloured pattern that covers the
 * buffer comes back as content in the left quarter of it (grey diagonal streaks)
 * and black everywhere else, while GLES2's dump of the same run is the whole
 * pattern. Drawing the same backdrop twice and reading it twice gives identical
 * pictures, so it is not a missing wait for the GPU: the image itself is wrong.
 * The pass there is the two-pass one in the display space, the same the
 * compositor uses, and the scene harness does blur on Vulkan
 * (test_blur_properties passes with WLR_TEST_RENDERER=vulkan), where the target
 * is the output's own buffer. So the region question is answered for GLES2 here;
 * on Vulkan it cannot be asked until this binary reads back the buffer it drew.
 */
#include <assert.h>
#include <drm_fourcc.h>
#include <pixman.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/pass.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/fx/blur_data.h>
#include <wlr/types/wlr_buffer.h>

#include "render_fixture.h"

#define W 640
#define H 480

/* The node, the clip that is the whole node, a band that covers it and reaches
 * past its right edge, a sliver inside it, and the whole buffer (only used to
 * leave a black backdrop in the chain's buffers) */
static const struct wlr_box NODE = {200, 150, 240, 180};
static const struct wlr_box WIDE = {200, 150, 300, 180};
static const struct wlr_box SLIVER = {400, 200, 40, 80};
static const struct wlr_box ALL = {0, 0, W, H};

enum backdrop { BLACK, PATTERN };

/* Detail at the pixel scale, so a chain that samples the wrong texel shows it.
 * Opaque everywhere: the node is drawn back over it with the premultiplied blend,
 * so a backdrop with transparent gaps would let the sharp one show through the
 * blurred copy and amplify differences that are not the chain's. */
static void draw_pattern(struct wlr_render_pass *pass) {
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, W, H},
		.color = {0.1f, 0.2f, 0.3f, 1.0f},
	});
	for (int y = 0; y < H; y += 4) {
		for (int x = 0; x < W; x += 4) {
			float r = (float)((x * 37 + y * 11) % 255) / 255.0f;
			float g = (float)((x * 13 + y * 67) % 255) / 255.0f;
			float b = (float)((x * 91 + y * 5) % 255) / 255.0f;
			wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
				.box = {x, y, 4, 4},
				.color = {r, g, b, 1.0f},
			});
		}
	}
}

static uint32_t *blur_region(struct render_fixture *fx, struct wlr_buffer *buffer,
		const struct wlr_box *clip, enum backdrop backdrop) {
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(fx->renderer,
		buffer, NULL);
	assert(pass != NULL);
	if (backdrop == PATTERN) {
		draw_pattern(pass);
	} else {
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
			.box = {0, 0, W, H},
			.color = {0.0f, 0.0f, 0.0f, 1.0f},
		});
	}

	if (clip == NULL) {
		/* No node: the backdrop as it is drawn */
		assert(wlr_render_pass_submit(pass));
		goto read_back;
	}

	pixman_region32_t region;
	pixman_region32_init_rect(&region, clip->x, clip->y, clip->width,
		clip->height);
	struct blur_data data = {
		.num_passes = 3,
		.radius = 5,
		.brightness = 1.0f,
		.contrast = 1.0f,
		.saturation = 1.0f,
		.noise = 0.0f,
	};
	wlr_render_pass_add_blur(pass, &(struct wlr_blur_options){
		.base = {
			.dst_box = NODE,
			.clip = &region,
			.blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
		},
		.blur_data = &data,
		.blur_strength = 1.0f,
	}, fx->output);
	assert(wlr_render_pass_submit(pass));
	pixman_region32_fini(&region);

read_back:
	;
	struct wlr_texture *texture = wlr_texture_from_buffer(fx->renderer, buffer);
	assert(texture != NULL);
	uint32_t *pixels = malloc((size_t)W * H * 4);
	assert(pixels != NULL);
	assert(wlr_texture_read_pixels(texture, &(struct wlr_texture_read_pixels_options){
		.data = pixels,
		.format = wlr_texture_preferred_read_format(texture),
		.stride = W * 4,
	}));
	wlr_texture_destroy(texture);
	return pixels;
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
			uint32_t pa = a[y * W + x], pb = b[y * W + x];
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

int main(void) {
	struct render_fixture fx;
	assert(render_fixture_init(&fx, W, H));

	const struct wlr_drm_format_set *formats =
		wlr_renderer_get_texture_formats(fx.renderer, DRM_FORMAT_ARGB8888);
	assert(formats != NULL && formats->len > 0);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(fx.allocator,
		W, H, &formats->formats[0]);
	assert(buffer != NULL);

	/* A first look at the chain itself: with no blur node drawn the backdrop is
	 * sharp, so this is the number the rest is measured against */
	uint32_t *sharp = blur_region(&fx, buffer, NULL, PATTERN);
	uint32_t *node = blur_region(&fx, buffer, &NODE, PATTERN);
	report("the node against its sharp backdrop", compare(node, sharp, &NODE));
	uint32_t *node2 = blur_region(&fx, buffer, &NODE, PATTERN);
	report("the node twice in a row, before any poison", compare(node, node2, &NODE));
	free(node2);
	free(sharp);

	/* Each measured run starts from the chain's buffers holding black */
	uint32_t *poison = blur_region(&fx, buffer, &ALL, BLACK);
	free(poison);
	node = blur_region(&fx, buffer, &NODE, PATTERN);

	poison = blur_region(&fx, buffer, &ALL, BLACK);
	free(poison);
	uint32_t *wide = blur_region(&fx, buffer, &WIDE, PATTERN);

	poison = blur_region(&fx, buffer, &ALL, BLACK);
	free(poison);
	uint32_t *wide_again = blur_region(&fx, buffer, &WIDE, PATTERN);

	poison = blur_region(&fx, buffer, &ALL, BLACK);
	free(poison);
	uint32_t *sliver = blur_region(&fx, buffer, &SLIVER, PATTERN);

	report("a band past the node's edge, against the node",
		compare(node, wide, &NODE));
	report("the same band again, against the first one",
		compare(wide, wide_again, &NODE));
	report("a sliver inside the node, against the node",
		compare(node, sliver, &SLIVER));

	poison = blur_region(&fx, buffer, &ALL, BLACK);
	free(poison);
	uint32_t *whole = blur_region(&fx, buffer, &ALL, PATTERN);
	uint32_t *sharpAll = blur_region(&fx, buffer, NULL, PATTERN);
	report("the whole buffer, against its sharp backdrop",
		compare(whole, sharpAll, &NODE));
	free(sharpAll);
	free(whole);

	free(node);
	free(wide);
	free(wide_again);
	free(sliver);
	wlr_buffer_drop(buffer);
	render_fixture_fini(&fx);
	return 0;
}
