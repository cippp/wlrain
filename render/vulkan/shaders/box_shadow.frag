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
layout(location = 5) flat in vec4 sh_squircle;
layout(location = 6) flat in vec4 sh_params;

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

// The arc of one corner, `delta` inside the corner band, for the superellipse
// the window's mask is (`sh_squircle.x`, 2 is a circle): the shadow's silhouette
// bends where the window bends, or the window cuts the shadow at its own corner
// and the corner reads as a straight cut at 45 degrees. `n = 2` keeps the circle
// exactly, as the same expression rather than the general one evaluated there.
float corner_arc(float corner, float delta, float n) {
	if (corner <= 0.0 || n <= 2.0) {
		return sqrt(max(0.0, corner * corner - delta * delta));
	}
	float t = clamp(abs(delta) / corner, 0.0, 1.0);
	return corner * pow(max(0.0, 1.0 - pow(t, n)), 1.0 / n);
}

// How far the box reaches along x at height y: the straight edge, grown by the
// arc of that side's corner once y is inside the corner band.
float rounded_box_shadow_curve(float y, float half_size_x, float half_size_y,
		float corner) {
	float delta = min(half_size_y - corner - abs(y), 0.0);
	return half_size_x - corner + corner_arc(corner, delta, sh_squircle.x);
}

// return the blurred mask along the x dimension. `corners` is (top left, top
// right) for a row above the centre and (bottom left, bottom right) below it, as
// in the GLES2 shader: a window can have a single rounded corner, and its shadow
// has to round the same one — and only that one.
float rounded_box_shadow_x(float x, float y, float sigma, float extent,
		vec2 half_size, vec4 corners) {
	// y < 0 is above the centre (scene coordinates grow downwards)
	vec2 side = y < 0.0 ? vec2(corners.x, corners.y)
		: vec2(corners.z, corners.w);
	float left = rounded_box_shadow_curve(y, half_size.x, half_size.y, side.x);
	float right = rounded_box_shadow_curve(y, half_size.x, half_size.y, side.y);
	vec2 edges = clamp(vec2(x - left, x + right), -extent, extent);
	vec2 integral = 0.5 + 0.5 * erf(edges * (sqrt(0.5) / sigma));
	return integral.y - integral.x;
}

// return the mask for the shadow of a box from lower to upper
// Signed distance to the rounded rect [lower, upper]: negative inside, positive
// outside. The glow ring needs the distance itself, not the shadow's coverage.
float rounded_box_sdf(vec2 lower, vec2 upper, vec2 point, vec4 corners) {
	vec2 size = upper - lower;
	vec2 relative_pos = point - lower;
	vec2 top_left = abs(relative_pos - size) - size + corners.x;
	vec2 top_right = abs(relative_pos - vec2(0.0, size.y)) - size + corners.y;
	vec2 bottom_left = abs(relative_pos - vec2(size.x, 0.0)) - size + corners.z;
	vec2 bottom_right = abs(relative_pos) - size + corners.w;
	return max(
		max(fx_corner_dist(top_left, corners.x, sh_squircle.x),
			fx_corner_dist(top_right, corners.y, sh_squircle.x)),
		max(fx_corner_dist(bottom_left, corners.z, sh_squircle.x),
			fx_corner_dist(bottom_right, corners.w, sh_squircle.x)));
}

float rounded_box_shadow(vec2 lower, vec2 upper, vec2 point, float sigma,
		vec4 corners) {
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
		// The row is at height point.y - y, and its own corner decides how far
		// the box reaches on each side there
		value += rounded_box_shadow_x(point.x, point.y - y, sigma, extent,
			half_size, corners) * gaussian(y, sigma) * step;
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
		max(fx_corner_dist(top_left, sh_clip_radii.x, sh_squircle.x),
			fx_corner_dist(top_right, sh_clip_radii.y, sh_squircle.x)),
		max(fx_corner_dist(bottom_left, sh_clip_radii.z, sh_squircle.x),
			fx_corner_dist(bottom_right, sh_clip_radii.w, sh_squircle.x))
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
	// The pass' projection mirrors each box in x (it is what the texture shaders
	// want), so x has to be flipped back here: with v_pos.x alone the box is
	// mirrored, which no one noticed while all four corners took the same radius
	// and the shadow was symmetric. Same flip as the GLES2 shader.
	vec2 pos = position + vec2(size.x * (1.0 - v_pos.x), size.y * v_pos.y);
	float sigma = sh_params.x;

	float glow_range = sh_params.y;
	float glow_power = sh_params.z;
	float shadow_alpha;
	if (glow_range > 0.0 && glow_power > 0.0) {
		/* A glow ring: strongest at the window's edge, gone glow_range px out.
		 * The node is the window grown by glow_range, so the silhouette sits
		 * glow_range in from the node's edge, like the shadow's box. */
		float d = rounded_box_sdf(position + glow_range,
			position + size - glow_range, pos, sh_radii);
		float t = clamp(1.0 - d / glow_range, 0.0, 1.0);
		shadow_alpha = pow(t, glow_power);
	} else {
		shadow_alpha = rounded_box_shadow(
			position + sigma, position + size - sigma, pos, sigma * 0.5,
			sh_radii);
	}

	/* The coverage of the shadow is the mask itself, and the color only tints
	 * it: `data.color` carries the tint (linearized as it is, see
	 * render_pass_add_rect_blurred()) and a mask of `mask * color.a`, which is
	 * why `color.a` is not multiplied in again here. The GLES2 shadow writes
	 * exactly this, and the two renderers have to cast the same shadow. */
	out_color = vec4(data.color.rgb * shadow_alpha, shadow_alpha)
		* shadow_cutout_alpha(pos);
}
