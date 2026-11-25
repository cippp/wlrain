/*
 * What a pass actually draws, asserted on pixels instead of on a golden image.
 *
 * Each case builds the smallest scene that has the path under test, renders it
 * through the headless fixture and checks a few pixels: a few milliseconds, no
 * compositor, no capture, and nothing that depends on the config of a WM. The
 * cases are the ones the effect code keeps breaking:
 *
 *   - the background covers the whole output (nothing left uncleared);
 *   - an opaque node above another hides it (occlusion), and moving it away
 *     brings the other one back (the damage-less case);
 *   - a rounded rectangle lets what is below it show through at the corner,
 *     while its centre stays its own colour (the fx rect path in the pass);
 *   - a buffer of the renderer's own, not the output's, comes back with what
 *     was drawn into it (the readback path a capture takes).
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <drm_fourcc.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/pass.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>

#include "render_fixture.h"

#define WIDTH 16
#define HEIGHT 16

static const float RED[4] = {1.0f, 0.0f, 0.0f, 1.0f};
static const float GREEN[4] = {0.0f, 1.0f, 0.0f, 1.0f};
static const float WHITE[4] = {1.0f, 1.0f, 1.0f, 1.0f};
static const float BLACK[4] = {0.0f, 0.0f, 0.0f, 1.0f};

static bool check_pixel(const char *what, const uint32_t *frame, int x, int y,
		uint8_t r, uint8_t g, uint8_t b) {
	uint32_t px = render_frame_pixel(frame, WIDTH, x, y);
	uint8_t got_r = render_frame_red(px), got_g = render_frame_green(px),
		got_b = render_frame_blue(px);
	if (got_r != r || got_g != g || got_b != b) {
		fprintf(stderr, "%s: pixel %d,%d is %d,%d,%d, expected %d,%d,%d\n",
			what, x, y, got_r, got_g, got_b, r, g, b);
		return false;
	}
	return true;
}

/* The background node covers the output, so every pixel is its colour: a pass
 * that does not clear (or that clears after drawing) shows here. */
static bool test_background_covers_the_output(void) {
	struct render_fixture fx;
	assert(render_fixture_init(&fx, WIDTH, HEIGHT));

	wlr_scene_rect_create(&fx.scene->tree, WIDTH, HEIGHT, RED);
	uint32_t *frame = render_fixture_frame(&fx);
	assert(frame);

	bool ok = check_pixel("background", frame, 0, 0, 255, 0, 0) &&
		check_pixel("background", frame, WIDTH - 1, 0, 255, 0, 0) &&
		check_pixel("background", frame, 0, HEIGHT - 1, 255, 0, 0) &&
		check_pixel("background", frame, WIDTH - 1, HEIGHT - 1, 255, 0, 0) &&
		check_pixel("background", frame, WIDTH / 2, HEIGHT / 2, 255, 0, 0);

	free(frame);
	render_fixture_fini(&fx);
	return ok;
}

/* An opaque node hides what is below it; disabling it brings it back. This is
 * the occlusion rule the render list is built on, and the reason a blur node
 * cannot be covered by an opaque rect that claims more than it draws. */
static bool test_occlusion(void) {
	struct render_fixture fx;
	assert(render_fixture_init(&fx, WIDTH, HEIGHT));

	wlr_scene_rect_create(&fx.scene->tree, WIDTH, HEIGHT, GREEN);
	struct wlr_scene_rect *cover =
		wlr_scene_rect_create(&fx.scene->tree, 8, 8, BLACK);
	wlr_scene_node_set_position(&cover->node, 4, 4);

	uint32_t *frame = render_fixture_frame(&fx);
	assert(frame);
	bool ok = check_pixel("occlusion", frame, 5, 5, 0, 0, 0) &&
		check_pixel("occlusion", frame, 1, 1, 0, 255, 0);
	free(frame);

	wlr_scene_node_set_enabled(&cover->node, false);
	frame = render_fixture_frame(&fx);
	assert(frame);
	ok = ok && check_pixel("occlusion removed", frame, 5, 5, 0, 255, 0);
	free(frame);

	render_fixture_fini(&fx);
	return ok;
}

/* The rounded rect goes through the fx path of the pass: the corner it cuts has
 * to show the node below, the centre has to stay its own colour. */
static bool test_rounded_corner(void) {
	struct render_fixture fx;
	assert(render_fixture_init(&fx, WIDTH, HEIGHT));

	wlr_scene_rect_create(&fx.scene->tree, WIDTH, HEIGHT, WHITE);
	struct wlr_scene_rect *rounded =
		wlr_scene_rect_create(&fx.scene->tree, WIDTH, HEIGHT, RED);
	wlr_scene_rect_set_corner_radii(rounded,
		(struct fx_corner_radii){ .top_left = 8, .top_right = 8,
			.bottom_left = 8, .bottom_right = 8 });

	uint32_t *frame = render_fixture_frame(&fx);
	assert(frame);
	bool ok = check_pixel("rounded corner", frame, 0, 0, 255, 255, 255) &&
		check_pixel("rounded corner", frame, WIDTH - 1, HEIGHT - 1, 255, 255, 255) &&
		check_pixel("rounded centre", frame, WIDTH / 2, HEIGHT / 2, 255, 0, 0);
	free(frame);

	// Radius 0 is "the effect off": the square corner comes back, and the path
	// is the plain rect one
	wlr_scene_rect_set_corner_radii(rounded, (struct fx_corner_radii){0});
	frame = render_fixture_frame(&fx);
	assert(frame);
	ok = ok && check_pixel("square corner", frame, 0, 0, 255, 0, 0);
	free(frame);

	render_fixture_fini(&fx);
	return ok;
}

/* A buffer of the allocator's, drawn into by a pass and read back through a
 * texture of the renderer's: the second half of what a compositor does with a
 * buffer (a capture, a preview, an effect's offscreen) and a different path
 * from the output's swapchain. On Vulkan this used to come back with only the
 * left quarter of the picture — the rest of the pattern black — so the four
 * quadrants are the point: red | green over blue | white, each read in the
 * middle, where an image that was copied with the wrong stride or only partly
 * copied leaves a quadrant at 0,0,0. */
static bool test_buffer_readback(void) {
	struct render_fixture fx;
	assert(render_fixture_init(&fx, WIDTH, HEIGHT));

	const struct wlr_drm_format_set *formats = wlr_renderer_get_texture_formats(
		fx.renderer, fx.renderer->render_buffer_caps);
	assert(formats != NULL);
	const struct wlr_drm_format *format =
		wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888);
	assert(format != NULL);
	struct wlr_buffer *buffer = wlr_allocator_create_buffer(fx.allocator,
		WIDTH, HEIGHT, format);
	assert(buffer != NULL);

	// Opaque everywhere: what the buffer holds is what was drawn into it, and
	// not what an allocator handed out before
	struct wlr_render_pass *pass =
		wlr_renderer_begin_buffer_pass(fx.renderer, buffer, NULL);
	assert(pass != NULL);
	int half = WIDTH / 2;
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, 0, half, half}, .color = {1.0f, 0.0f, 0.0f, 1.0f}});
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {half, 0, half, half}, .color = {0.0f, 1.0f, 0.0f, 1.0f}});
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {0, half, half, half}, .color = {0.0f, 0.0f, 1.0f, 1.0f}});
	wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
		.box = {half, half, half, half}, .color = {1.0f, 1.0f, 1.0f, 1.0f}});
	assert(wlr_render_pass_submit(pass));

	uint32_t *frame = render_fixture_read_buffer(&fx, buffer, WIDTH, HEIGHT);
	assert(frame);
	int q = WIDTH / 4;
	bool ok = check_pixel("readback top left", frame, q, q, 255, 0, 0) &&
		check_pixel("readback top right", frame, WIDTH - q, q, 0, 255, 0) &&
		check_pixel("readback bottom left", frame, q, HEIGHT - q, 0, 0, 255) &&
		check_pixel("readback bottom right", frame, WIDTH - q, HEIGHT - q,
			255, 255, 255);
	free(frame);
	wlr_buffer_drop(buffer);
	render_fixture_fini(&fx);
	return ok;
}

int main(void) {
	bool ok = test_background_covers_the_output();
	ok = test_occlusion() && ok;
	ok = test_rounded_corner() && ok;
	ok = test_buffer_readback() && ok;

	if (!ok) {
		fprintf(stderr, "the render fixture disagreed with the pass\n");
		return 1;
	}
	printf("ok\n");
	return 0;
}
