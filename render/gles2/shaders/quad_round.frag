/*
 * Flat-color rect with optional per-corner rounded corners and an optional
 * clipped-region cutout (e.g. to draw only the ring of a rounded border).
 * Same uniforms as quad.frag plus corner/clip radii; size and position are in
 * framebuffer coordinates (see gles2_render_pass_add_fx_rect).
 *
 * Note: upstream common.vert provides no color varying, so the color is read
 * from the color uniform like quad.frag does (scenefx passes it through a
 * varying because its vertex shader has a color uniform).
 *
 * Ported from scenefx (https://github.com/wlrfx/scenefx), MIT licensed:
 * Copyright (c) 2017, 2018 Drew DeVault
 * Copyright (c) 2014 Jari Vetoniemi
 */

#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif

varying vec2 v_texcoord;
uniform vec4 color;

uniform vec2 size;
uniform vec2 position;
// The corner's shape: 2 is a circle, the default, and above it a superellipse.
uniform float squircle;
uniform float radius_top_left;
uniform float radius_top_right;
uniform float radius_bottom_left;
uniform float radius_bottom_right;

uniform vec2 clip_size;
uniform vec2 clip_position;
uniform float clip_radius_top_left;
uniform float clip_radius_top_right;
uniform float clip_radius_bottom_left;
uniform float clip_radius_bottom_right;

float corner_alpha(vec2 size, vec2 position, bool is_cutout,
		float radius_tl, float radius_tr, float radius_bl, float radius_br,
		float exponent);

void main() {
	float quad_corner_alpha = corner_alpha(
		size - 1.0,
		position + 0.5,
		false,
		radius_top_left,
		radius_top_right,
		radius_bottom_left,
		radius_bottom_right,
		squircle
	);

	// Clipping
	float clip_corner_alpha = corner_alpha(
		clip_size - 1.0,
		clip_position + 0.5,
		true,
		clip_radius_top_left,
		clip_radius_top_right,
		clip_radius_bottom_left,
		clip_radius_bottom_right,
		squircle
	);

	// A gradient is rounded and cut out like a solid fill: the corners are an
	// alpha mask over whatever the fill produced. Only the gradient program
	// links gradient.frag (see quad.frag).
#ifdef GRADIENT_FILL
	vec4 fill = gradient_fill();
#else
	vec4 fill = color;
#endif
	gl_FragColor = fill * quad_corner_alpha * clip_corner_alpha;
}
