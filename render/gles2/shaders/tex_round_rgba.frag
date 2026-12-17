/*
 * Textured quad (RGBA source) with optional per-corner rounded corners and an
 * optional clipped-region cutout.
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
// The mesh's own texture coordinate, bound only when the quad is drawn as
// triangles (see the uniform below)
varying vec2 v_uv;
uniform sampler2D tex;
uniform float alpha;
uniform float force_opaque;

// True when the quad is drawn through a mesh (a warp): the triangles carry the
// texture coordinate, and the box's own point is recovered from it with tex_src
// (the source box, 0..1 of the frame). The corners are then measured on that
// point, so a deformed window keeps its rounded corner wherever its body goes,
// instead of the corner staying on the box it used to fill.
uniform bool mesh_space;
// Maps the mesh's undeformed destination-box point (0..1, in the output
// buffer's orientation) to the texture's coordinates.
uniform mat3 tex_proj;

uniform vec2 size;
uniform vec2 position;
// The corner's shape: 2 is a circle, the default, and above it a superellipse.
uniform float squircle;
uniform float radius_top_left;
uniform float radius_top_right;
uniform float radius_bottom_left;
uniform float radius_bottom_right;

// The colour filter: (saturation, brightness, contrast), 1 is untouched, see
// struct fx_color_filter. Sent to the rounded program, where the effects are.
uniform vec3 color_filter;

uniform vec2 clip_size;
uniform vec2 clip_position;
uniform float clip_radius_top_left;
uniform float clip_radius_top_right;
uniform float clip_radius_bottom_left;
uniform float clip_radius_bottom_right;

float corner_alpha(vec2 size, vec2 position, vec2 frag_pos, bool is_cutout,
		float radius_tl, float radius_tr, float radius_bl, float radius_br,
		float exponent);

void main() {
	vec2 texcoord = mesh_space
		? (vec3(v_uv, 1.0) * tex_proj).xy
		: v_texcoord;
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

	vec4 color = texture2D(tex, texcoord);
	if (force_opaque > 0.0 && color.a >= 0.5) {
		float lifted = mix(color.a, 1.0, force_opaque);
		color.rgb *= lifted / color.a;
		color.a = lifted;
	}
	color *= alpha;
	if (color_filter != vec3(1.0)) {
		// Contrast and brightness act on the colour the texture has, and the
		// saturation on the one they produce; the alpha is not the filter's
		float a = color.a;
		vec3 rgb = a > 0.0 ? color.rgb / a : vec3(0.0);
		rgb = (rgb - 0.5) * color_filter.z + 0.5;
		rgb *= color_filter.y;
		float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
		rgb = mix(vec3(luma), rgb, color_filter.x);
		color = vec4(clamp(rgb, 0.0, 1.0) * a, a);
	}

	gl_FragColor = color * quad_corner_alpha * clip_corner_alpha;
}
