#version 450
#extension GL_GOOGLE_include_directive : require

/*
 * Box shadow: the port of render/gles2/shaders/box_shadow.frag, which is the
 * reference - the two renderers have to cast the same shadow.
 *
 * The falloff is analytic: the Gaussian of the box is integrated along y with
 * four samples of the error function, so no offscreen blur is needed and the
 * shadow costs one draw.
 *
 * Writeup: https://madebyevan.com/shaders/fast-rounded-rectangle-shadows/
 */

#include "corner_alpha.glsl"

layout(location = 0) out vec4 out_color;

// struct wlr_vk_frag_...: the same slot the rect pipeline keeps its color in
layout(push_constant) uniform UBO {
	layout(offset = 48) vec4 color;
} data;

layout(location = 0) in vec2 v_pos;
layout(location = 1) flat in vec4 sh_box;
layout(location = 2) flat in vec4 sh_radii;
layout(location = 3) flat in vec4 sh_clip_box;
layout(location = 4) flat in vec4 sh_clip_radii;
layout(location = 5) flat in vec4 sh_params;

float gaussian(float x, float sigma) {
	const float pi = 3.141592653589793;
	return exp(-(x * x) / (2.0 * sigma * sigma)) / (sqrt(2.0 * pi) * sigma);
}

// approximates the error function, needed for the gaussian integral
vec2 erf(vec2 x) {
	vec2 s = sign(x), a = abs(x);
	x = 1.0 + (0.278393 + (0.230389 + 0.078108 * (a * a)) * a) * a;
	x *= x;
	return s - s / (x * x);
}

// return the blurred mask along the x dimension
float rounded_box_shadow_x(float x, float y, float sigma, float extent,
		float corner, vec2 half_size) {
	float delta = min(half_size.y - corner - abs(y), 0.0);
	float curved = half_size.x - corner + sqrt(max(0.0, corner * corner - delta * delta));
	vec2 edges = clamp(x + vec2(-curved, curved), -extent, extent);
	vec2 integral = 0.5 + 0.5 * erf(edges * (sqrt(0.5) / sigma));
	return integral.y - integral.x;
}

// return the mask for the shadow of a box from lower to upper
float rounded_box_shadow(vec2 lower, vec2 upper, vec2 point, float sigma,
		float corner_radius) {
	// Center everything to make the math easier
	vec2 center = (lower + upper) * 0.5;
	vec2 half_size = (upper - lower) * 0.5;
	point -= center;

	// The signal is only non-zero in a limited range, so don't waste samples
	float extent = sigma * 2.0;
	float low = point.y - half_size.y;
	float high = point.y + half_size.y;
	float start = clamp(-extent, low, high);
	float end = clamp(extent, low, high);

	// Accumulate samples (we can get away with surprisingly few samples)
	float step = (end - start) / 4.0;
	float y = start + step * 0.5;
	float value = 0.0;
	for (int i = 0; i < 4; i++) {
		value += rounded_box_shadow_x(point.x, point.y - y, sigma, extent,
			corner_radius, half_size) * gaussian(y, sigma) * step;
		y += step;
	}

	// Normalize the truncated gaussian
	const float x_whole = 0.954644; // erf(2*sqrt(0.5))
	const float y_sum = 0.963166;
	return value / (x_whole * y_sum);
}

// Carve the window's own rounded rect out of the shadow. Unlike the shared
// fx_corner_alpha(), a zero radius still carves a square hole, and the corner
// a radius belongs to is not swapped top to bottom.
float shadow_cutout_alpha(vec2 pos) {
	if (sh_clip_box.z <= 0.0 || sh_clip_box.w <= 0.0) {
		return 1.0;
	}

	vec2 size = sh_clip_box.zw;
	vec2 relative_pos = pos - sh_clip_box.xy;

	vec2 top_left = abs(relative_pos - size) - size + sh_clip_radii.x;
	vec2 top_right = abs(relative_pos - vec2(0.0, size.y)) - size + sh_clip_radii.y;
	vec2 bottom_left = abs(relative_pos - vec2(size.x, 0.0)) - size + sh_clip_radii.z;
	vec2 bottom_right = abs(relative_pos) - size + sh_clip_radii.w;

	float dist = max(
		max(fx_corner_dist(top_left, sh_clip_radii.x),
			fx_corner_dist(top_right, sh_clip_radii.y)),
		max(fx_corner_dist(bottom_left, sh_clip_radii.z),
			fx_corner_dist(bottom_right, sh_clip_radii.w))
	);

	/* The cutout must cut the shadow just *inside* the window, not at its
	 * edge: otherwise the edge pixel (where the shadow has maximum
	 * intensity, ~50% of alpha) is attenuated by anti-aliasing and a 1 px
	 * line almost without shadow remains between the window and its shadow.
	 * With the window opaque on top it is never visible, so we cut from -1
	 * (1 px inside) to 0 (the edge): the shadow is complete up to the edge. */
	return smoothstep(-1.0, 0.0, dist);
}

void main() {
	vec2 size = sh_box.zw;
	vec2 position = sh_box.xy;
	vec2 pos = position + v_pos * size;
	float sigma = sh_params.x;

	float shadow_alpha = rounded_box_shadow(
		position + sigma, position + size - sigma, pos, sigma * 0.5,
		sh_radii.x);

	/* The coverage of the shadow is the mask itself, and the color only tints
	 * it: `data.color` carries the tint (linearized as it is, see
	 * render_pass_add_rect_blurred()) and a mask of `mask * color.a`, which is
	 * why `color.a` is not multiplied in again here. The GLES2 shadow writes
	 * exactly this, and the two renderers have to cast the same shadow. */
	out_color = vec4(data.color.rgb * shadow_alpha, shadow_alpha)
		* shadow_cutout_alpha(pos);
}
