/*
 * Gradient fills for quad.frag and quad_round.frag: the same CSS-convention
 * gradients scenefx draws, with the stop count fixed at compile time.
 *
 * Ported from scenefx (https://github.com/wlrfx/scenefx), MIT licensed.
 * Copyright (c) 2017, 2018 Drew DeVault
 * Copyright (c) 2014 Jari Vetoniemi
 *
 * Prepended to the two fragment sources (see link_fx_program) and only to the
 * gradient programs: it declares their extra uniforms and provides the color
 * function, and the define below switches quad.frag and quad_round.frag to the
 * gradient body. A solid rect therefore runs the plain programs, without any of
 * this: with the branch in the shared program, the fill-rate-bound benchmark
 * (1024 stacked rects) ran 72% slower even though it never takes it. The uniforms are globals rather than
 * function parameters because GLSL ES 1.00 is not a given on array parameters,
 * and scenefx's version passes the stops as one.
 */

#define GRADIENT_FILL 1

#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif

#define MAX_GRADIENT_COLORS 8
#define GRADIENT_LINEAR 0
#define GRADIENT_RADIAL 1
#define GRADIENT_CONIC 2

uniform int gradient_kind;
uniform int gradient_colors_size;
uniform vec4 gradient_colors[MAX_GRADIENT_COLORS];
/* uv = (gl_FragCoord.xy - gradient_uv_offset) * gradient_uv_scale, so that uv
 * is (0, 0) at the top-left of the gradient's range: the scale's y is negative
 * on GLES2, where gl_FragCoord counts up from the bottom of the framebuffer. */
uniform vec2 gradient_uv_offset;
uniform vec2 gradient_uv_scale;
uniform float gradient_angle;
uniform vec2 gradient_origin;
uniform bool gradient_blend;

/* The index is picked with float clamping: GLSL ES 1.00 has no clamp(int) and
 * redefining the built-in one is an error on Mesa. Everything here is >= 0, so
 * the float-to-int conversion truncates, which is the floor the stops want. */
vec4 gradient_color_from_factor(float factor) {
	int count = gradient_colors_size;
	if (count <= 1) {
		return gradient_colors[0];
	}

	if (!gradient_blend) {
		int inx = int(clamp(float(count) * factor, 0.0, float(count - 1)));
		return gradient_colors[inx];
	}

	float smooth_inx = clamp(factor * float(count - 1), 0.0, float(count - 1));
	int inx = int(smooth_inx);
	if (inx >= count - 1) {
		return gradient_colors[count - 1];
	}
	float blend_factor = clamp(smooth_inx - floor(smooth_inx), 0.0, 1.0);
	return mix(gradient_colors[inx], gradient_colors[inx + 1], blend_factor);
}

vec4 gradient_linear(vec2 uv, float angle) {
	// For reference, see CSS linear-gradient.
	//
	// n is the unit vector of the axis, derived from the angle; the gradient
	// runs between the two farthest endpoints of the box projected onto it.
	// Their distance is 2 * max(|s + c|, |s - c|) = 2 * (|s| + |c|), which is
	// where axis_length comes from.
	vec2 n = vec2(-sin(angle), cos(angle));
	float axis_length = abs(n.x) + abs(n.y);
	float factor = dot(uv - vec2(0.5, 0.5), n) / axis_length + 0.5;
	// Reversed to match CSS's order.
	factor = clamp(1.0 - factor, 0.0, 1.0);
	return gradient_color_from_factor(factor);
}

vec4 gradient_radial(vec2 uv) {
	// CSS radial-gradient, `ellipsis` shape and `farthest-corner` size.
	vec2 farthest_corner = vec2(
		gradient_origin.x < 0.5 ? 1.0 : 0.0,
		gradient_origin.y < 0.5 ? 1.0 : 0.0);
	float factor = distance(uv, gradient_origin) /
		distance(farthest_corner, gradient_origin);
	return gradient_color_from_factor(factor);
}

vec4 gradient_conic(vec2 uv) {
	const float PI = 3.14159265;

	// Relative to the origin, rotated 90deg so that 0deg is the vertical
	// axis; the coordinates rotate counterclockwise so the gradient rotates
	// clockwise, like CSS conic-gradient.
	uv = vec2(-(uv.y - gradient_origin.y), uv.x - gradient_origin.x);
	float angle;
	if (uv.x == 0.0 && uv.y == 0.0) {
		// atan(y, x) is undefined at (0, 0).
		angle = 0.0;
	} else {
		angle = atan(uv.y, uv.x);
	}
	angle -= gradient_angle;
	// Remap from [-pi, pi] to [0, 1].
	float factor = mod(angle / PI * 0.5, 1.0);
	return gradient_color_from_factor(factor);
}

/* `frag_pos` is the fragment's place in the space the gradient is measured
 * in: the framebuffer for a quad, and the box before the warp for a mesh
 * (quad_round.frag passes that). */
vec4 gradient_fill(vec2 frag_pos) {
	vec2 uv = (frag_pos - gradient_uv_offset) * gradient_uv_scale;
	float angle = radians(gradient_angle);
	if (gradient_kind == GRADIENT_LINEAR) {
		return gradient_linear(uv, angle);
	} else if (gradient_kind == GRADIENT_RADIAL) {
		return gradient_radial(uv);
	} else if (gradient_kind == GRADIENT_CONIC) {
		return gradient_conic(uv);
	}
	return vec4(1.0, 0.0, 1.0, 1.0);
}
