/*
 * The rectangle a box shadow can skip: the interior of the client's own
 * rounded rect, which the shader cuts out and would otherwise rasterise and
 * throw away. render/fx_shadow.h.
 */

#include <assert.h>
#include <stdio.h>

#include "render/fx_shadow.h"

static struct clipped_fregion cutout(int x, int y, int w, int h, float radius) {
	return (struct clipped_fregion) {
		.area = { .x = x, .y = y, .width = w, .height = h },
		.corners = {
			.top_left = radius, .top_right = radius,
			.bottom_right = radius, .bottom_left = radius,
		},
	};
}

static void test_skips_the_interior(void) {
	struct clipped_fregion clip = cutout(10, 20, 900, 600, 12.0f);
	struct wlr_box skip;
	assert(fx_shadow_cutout_rect(&clip, &skip));

	/* Strictly inside the cutout, with room for the anti-aliasing band */
	assert(skip.x > clip.area.x);
	assert(skip.y > clip.area.y);
	assert(skip.x + skip.width < clip.area.x + clip.area.width);
	assert(skip.y + skip.height < clip.area.y + clip.area.height);

	/* And it is most of the area: that is the point of the optimisation */
	int64_t whole = (int64_t)clip.area.width * clip.area.height;
	int64_t kept = whole - (int64_t)skip.width * skip.height;
	assert(kept * 10 < whole); /* under a tenth left to rasterise */

	/* A smaller radius must not skip less: the inset follows it */
	struct clipped_fregion square = cutout(10, 20, 900, 600, 0.0f);
	struct wlr_box skip_square;
	assert(fx_shadow_cutout_rect(&square, &skip_square));
	assert(skip_square.width > skip.width);
	assert(skip_square.height > skip.height);
}

static void test_no_cutout_draws_everything(void) {
	/* No clipped region: the shadow fills its box, nothing may be skipped */
	struct clipped_fregion none = {0};
	struct wlr_box skip;
	assert(!fx_shadow_cutout_rect(&none, &skip));

	/* A cutout too small to inset: same answer */
	struct clipped_fregion tiny = cutout(0, 0, 3, 3, 12.0f);
	assert(!fx_shadow_cutout_rect(&tiny, &skip));
}

static void test_a_rectangular_cutout_is_skipped(void) {
	/* A zero radius still carves a square hole in the shadow */
	struct clipped_fregion square = cutout(0, 0, 100, 100, 0.0f);
	struct wlr_box skip;
	assert(fx_shadow_cutout_rect(&square, &skip));
	assert(skip.width > 90 && skip.height > 90);
}

int main(void) {
	test_skips_the_interior();
	test_no_cutout_draws_everything();
	test_a_rectangular_cutout_is_skipped();
	printf("fx_shadow: all tests passed\n");
	return 0;
}
