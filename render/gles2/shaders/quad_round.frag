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
// The box-space point this fragment came from, when the rect is drawn as a mesh
// (see the uniform below)
varying vec2 v_uv;
uniform vec4 color;

uniform vec2 size;
uniform vec2 position;
// The corner's shape: 2 is a circle, the default, and above it a superellipse.
uniform float squircle;
uniform float radius_top_left;
uniform float radius_top_right;
uniform float radius_bottom_left;
uniform float radius_bottom_right;

// The vignette: strength, the distance the darkening starts at and the one it
// is at full strength on, both as fractions of the box's half-size from its
// centre (see fx_vignette). Strength 0 is off.
uniform vec3 vignette;

// Film grain: 0 (the default) is off and leaves the colour alone. The noise is
// a static per-pixel hash of the output position, the same function the blur
// tail uses for its noise.
uniform float grain;

// True when the rect is drawn through a mesh (a warp): the triangles carry the
// point they came from in their uv, and every shape here — the corners, the
// cutout, the vignette, the gradient — is measured in the box as it was, not in
// the framebuffer the deformed triangles land in. That is what keeps a deformed
// inner radius round instead of letting the hole stay where the box was.
uniform bool mesh_space;

uniform vec2 clip_size;
uniform vec2 clip_position;
uniform float clip_radius_top_left;
uniform float clip_radius_top_right;
uniform float clip_radius_bottom_left;
uniform float clip_radius_bottom_right;

float grain_amount(vec2 p) {
	vec3 p3 = fract(vec3(p.xyx) * 1689.1984);
	p3 += dot(p3, p3.yzx + 33.33);
	float hash = fract((p3.x + p3.y) * p3.z);
	return (mod(hash, 1.0) - 0.5) * grain;
}

float corner_alpha(vec2 size, vec2 position, bool is_cutout,
		float radius_tl, float radius_tr, float radius_bl, float radius_br,
		float exponent);

void main() {
	// Where this fragment is in the space the shapes are measured in
	vec2 frag_pos = mesh_space ? position + v_uv * size : gl_FragCoord.xy;

	float quad_corner_alpha = corner_alpha(
		size - 1.0,
		position + 0.5,
		frag_pos,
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
		frag_pos,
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
	vec4 fill = gradient_fill(frag_pos);
#else
	vec4 fill = color;
#endif

	// Darken towards the edges of the box: 0 at the centre, 1 in the middle of
	// an edge. A falloff that does not rise (outer <= inner) is a hard edge at
	// inner, so strength 1 with both at 0 dims the whole box evenly.
	if (vignette.x > 0.0) {
		vec2 half_size = max(size * 0.5, vec2(1.0));
		vec2 q = (frag_pos - (position + half_size)) / half_size;
		float t = vignette.y < vignette.z
			? smoothstep(vignette.y, vignette.z, length(q))
			: step(vignette.y, length(q));
		fill *= vignette.x * t;
	}

	gl_FragColor = fill * quad_corner_alpha * clip_corner_alpha;
	// The grain is premultiplied like the colour it is added to, and masked by
	// the corner/clip alpha, so a transparent draw stays transparent.
	if (grain > 0.0) {
		gl_FragColor.rgb += grain_amount(frag_pos) * gl_FragColor.a;
	}
}
