/*
 * The colour filter: a texture's colour bent before it is blended.
 *
 * The three knobs are saturation, brightness and contrast, each with 1 as its
 * neutral value, so the identity is a filter that changes nothing. The order is
 * fixed (contrast, brightness, saturation) and this is where it is pinned:
 *
 *   - a saturation of 0 turns the texture's colour into its own luma, which is
 *     the one answer that does not depend on the order;
 *   - a brightness halves the channels it is given;
 *   - a contrast of 0 flattens the colour to the middle grey, 0.5;
 *   - and the three together are exactly the three steps, in that order.
 *
 * With all three at 1 the frame has to be the one without the filter, byte for
 * byte: the identity is the path a compositor that does not ask for a filter
 * takes. It is checked twice — a filter that is all ones, and a NULL filter.
 *
 * The source is a texture of the renderer's, drawn into a pass of its own first:
 * this is the texture path, which is the one a window takes. Both renderers run
 * it (the Vulkan entry skips itself, 77, where that renderer is not there).
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drm_fourcc.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/pass.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/fx/color_filter.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>

#include "render_fixture.h"

#define SIZE 64

// An opaque colour with three different channels, so a filter's effect on each
// one is visible
#define BASE_R 0.8f
#define BASE_G 0.4f
#define BASE_B 0.2f

// A pixel may be a level or two off: the mix is in floating point
#define TOLERANCE 3

static bool checks_ok = true;

static struct wlr_buffer *alloc_buffer(struct render_fixture *fx) {
	const struct wlr_drm_format_set *formats = wlr_renderer_get_texture_formats(
		fx->renderer, fx->renderer->render_buffer_caps);
	const struct wlr_drm_format *format =
		wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
	assert(format != NULL);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(fx->allocator,
		SIZE, SIZE, format);
	assert(buffer != NULL);
	return buffer;
}

/* The texture under test: a pass filled with one colour, read back as a
 * texture. The buffer stays the caller's — the texture keeps its own reference
 * to what it needs. */
static struct wlr_texture *source_texture(struct render_fixture *fx,
		struct wlr_buffer **buffer_out) {
	struct wlr_buffer *buffer = alloc_buffer(fx);
	struct wlr_render_pass *pass =
		wlr_renderer_begin_buffer_pass(fx->renderer, buffer, NULL);
	assert(pass != NULL);
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, SIZE, SIZE},
		.color = {BASE_R, BASE_G, BASE_B, 1.0f},
	});
	assert(wlr_render_pass_submit(pass));

	struct wlr_texture *texture = wlr_texture_from_buffer(fx->renderer, buffer);
	assert(texture != NULL);
	*buffer_out = buffer;
	return texture;
}

/* One pass: the texture, with `filter` (NULL for none). */
static uint32_t *render(struct render_fixture *fx, struct wlr_texture *texture,
		const struct fx_color_filter *filter) {
	struct wlr_buffer *buffer = alloc_buffer(fx);
	struct wlr_render_pass *pass =
		wlr_renderer_begin_buffer_pass(fx->renderer, buffer, NULL);
	assert(pass != NULL);

	struct wlr_render_texture_options options = {
		.texture = texture,
		.dst_box = {0, 0, SIZE, SIZE},
		.color_filter = filter,
	};
	wlr_render_pass_add_texture(pass, &options);
	assert(wlr_render_pass_submit(pass));

	uint32_t *frame = render_fixture_read_buffer(fx, buffer, SIZE, SIZE);
	assert(frame != NULL);
	wlr_buffer_drop(buffer);
	return frame;
}

static void expect_color(const char *what, const uint32_t *frame,
		int expected_r, int expected_g, int expected_b) {
	uint32_t px = render_frame_pixel(frame, SIZE, SIZE / 2, SIZE / 2);
	int r = render_frame_red(px), g = render_frame_green(px),
		b = render_frame_blue(px);
	if (abs(r - expected_r) > TOLERANCE || abs(g - expected_g) > TOLERANCE ||
			abs(b - expected_b) > TOLERANCE) {
		fprintf(stderr, "color_filter: %s is (%d,%d,%d), expected (%d,%d,%d)\n",
			what, r, g, b, expected_r, expected_g, expected_b);
		checks_ok = false;
	}
}

static int byte(float channel) {
	return (int) (channel * 255.0f + 0.5f);
}

int main(int argc, char **argv) {
	(void) argc;
	(void) argv;

	struct render_fixture fixture;
	if (!render_fixture_init(&fixture, SIZE, SIZE)) {
		return 77;
	}

	struct wlr_buffer *source_buffer = NULL;
	struct wlr_texture *texture = source_texture(&fixture, &source_buffer);

	// The texture alone, for the "identity is identity" checks
	uint32_t *plain = render(&fixture, texture, NULL);
	uint32_t *none = render(&fixture, texture, &FX_COLOR_FILTER_NONE);
	if (memcmp(plain, none, sizeof(uint32_t) * SIZE * SIZE) != 0) {
		fprintf(stderr, "color_filter: a filter of all ones changed the frame\n");
		checks_ok = false;
	}
	free(none);

	// The texture's own colour, which is what the filters below start from
	expect_color("the unfiltered texture", plain, byte(BASE_R), byte(BASE_G),
		byte(BASE_B));

	// Saturation 0: the luma of the colour, on every channel
	float luma = 0.2126f * BASE_R + 0.7152f * BASE_G + 0.0722f * BASE_B;
	struct fx_color_filter grey = { .saturation = 0.0f,
		.brightness = 1.0f, .contrast = 1.0f };
	uint32_t *frame = render(&fixture, texture, &grey);
	expect_color("saturation 0", frame, byte(luma), byte(luma), byte(luma));
	free(frame);

	// Brightness 0.5: half of every channel
	struct fx_color_filter darker = { .saturation = 1.0f,
		.brightness = 0.5f, .contrast = 1.0f };
	frame = render(&fixture, texture, &darker);
	expect_color("brightness 0.5", frame, byte(BASE_R * 0.5f),
		byte(BASE_G * 0.5f), byte(BASE_B * 0.5f));
	free(frame);

	// Contrast 0: everything at the middle grey
	struct fx_color_filter flat = { .saturation = 1.0f,
		.brightness = 1.0f, .contrast = 0.0f };
	frame = render(&fixture, texture, &flat);
	expect_color("contrast 0", frame, 128, 128, 128);
	free(frame);

	// Contrast -1: the inverse, around the middle grey
	struct fx_color_filter inverted = { .saturation = 1.0f,
		.brightness = 1.0f, .contrast = -1.0f };
	frame = render(&fixture, texture, &inverted);
	expect_color("contrast -1", frame, byte(1.0f - BASE_R),
		byte(1.0f - BASE_G), byte(1.0f - BASE_B));
	free(frame);

	// The three together, in the order they are applied: contrast moves the
	// channels away from 0.5, brightness scales them, and the saturation takes
	// the luma of the result
	struct fx_color_filter all = { .saturation = 0.0f,
		.brightness = 0.5f, .contrast = 0.5f };
	frame = render(&fixture, texture, &all);
	float r = (BASE_R - 0.5f) * 0.5f + 0.5f;
	float g = (BASE_G - 0.5f) * 0.5f + 0.5f;
	float b = (BASE_B - 0.5f) * 0.5f + 0.5f;
	r *= 0.5f;
	g *= 0.5f;
	b *= 0.5f;
	float mixed = 0.2126f * r + 0.7152f * g + 0.0722f * b;
	expect_color("contrast 0.5, brightness 0.5, saturation 0", frame,
		byte(mixed), byte(mixed), byte(mixed));
	free(frame);

	free(plain);
	wlr_texture_destroy(texture);
	wlr_buffer_drop(source_buffer);

	// The scene's own path: a buffer node, drawn by the output's frame, with the
	// filter set on the node and nothing else
	struct wlr_buffer *scene_source = NULL;
	struct wlr_texture *scene_texture = source_texture(&fixture, &scene_source);
	(void) scene_texture;
	struct wlr_scene_buffer *node =
		wlr_scene_buffer_create(&fixture.scene->tree, scene_source);
	wlr_scene_buffer_set_dest_size(node, SIZE, SIZE);

	uint32_t *node_plain = render_fixture_frame(&fixture);
	node_plain = node_plain != NULL ? node_plain : render_fixture_read(&fixture);
	expect_color("an untouched scene buffer", node_plain, byte(BASE_R),
		byte(BASE_G), byte(BASE_B));
	free(node_plain);

	wlr_scene_buffer_set_color_filter(node, &grey);
	uint32_t *node_grey = render_fixture_frame(&fixture);
	node_grey = node_grey != NULL ? node_grey : render_fixture_read(&fixture);
	expect_color("a desaturated scene buffer", node_grey, byte(luma),
		byte(luma), byte(luma));
	free(node_grey);

	wlr_buffer_drop(scene_source);
	render_fixture_fini(&fixture);

	if (!checks_ok) {
		return 1;
	}
	printf("color_filter: bends the colour in one order, identity is byte for "
		"byte\n");
	return 0;
}
