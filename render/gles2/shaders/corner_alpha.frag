/*
 * SDF corner alpha helper, shared by the rounded-rect and rounded-texture
 * shaders. This file has no main(): it is compiled together with the
 * shaders that use it.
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

// The distance to the corner's shape: a circle for the default exponent, a
// superellipse (a "squircle") for anything above it. The shape is
// |x|^n + |y|^n <= 1 instead of x^2 + y^2 <= 1, with the exponent between 4 and
// 8 being the ones that look like a display's rounded corner rather than a
// circle: the diagonal bulges out while the shape still fits the radius box.
float get_dist(vec2 q, float radius, float exponent) {
	float outside = min(max(q.x, q.y), 0.0);
	vec2 v = max(q, 0.0);
	if (exponent <= 2.0) {
		return outside + length(v) - radius;
	}
	return outside + pow(pow(v.x, exponent) + pow(v.y, exponent),
		1.0 / exponent) - radius;
}

// Note: Returns 0.0 if outside, 1.0 if inside the bounds. The is_cutout parameter
// reverses this, 0.0 inside cutout and 1.0 for outside cutout.
//
// `frag_pos` is where this fragment sits in the space the shape is measured in:
// the framebuffer for everything drawn as its box's quad, and the box before
// the warp for a mesh, whose triangles carry the point they came from in
// their uv (see quad_round.frag and the mesh path in pass.c).
float corner_alpha(vec2 size, vec2 position, vec2 frag_pos, bool is_cutout,
		float radius_tl, float radius_tr, float radius_bl, float radius_br,
		float exponent) {
	if (radius_tl <= 0.0
			&& radius_tr <= 0.0
			&& radius_bl <= 0.0
			&& radius_br <= 0.0) {
		return 1.0;
	}

	vec2 relative_pos = (frag_pos - position);

	if (relative_pos.x < 0.0 || relative_pos.y < 0.0
			|| relative_pos.x > size.x || relative_pos.y > size.y) {
		if (is_cutout) {
			return 1.0;
		}
		discard;
	}

	bool is_top_left = radius_tl > 0.0
		&& relative_pos.x <= radius_tl
		&& relative_pos.y <= radius_tl;
	bool is_top_right = radius_tr > 0.0
		&& relative_pos.x >= size.x - radius_tr
		&& relative_pos.y <= radius_tr;
	bool is_bottom_left = radius_bl > 0.0
		&& relative_pos.x <= radius_bl
		&& relative_pos.y >= size.y - radius_bl;
	bool is_bottom_right = radius_br > 0.0
		&& relative_pos.x >= size.x - radius_br
		&& relative_pos.y >= size.y - radius_br;
	if (!is_top_left && !is_top_right && !is_bottom_left && !is_bottom_right) {
		if (is_cutout) {
			discard;
		}
		return 1.0;
	}

	vec2 top_left = abs(relative_pos - size) - size + radius_tl;
	vec2 top_right = abs(relative_pos - vec2(0, size.y)) - size + radius_tr;
	vec2 bottom_left = abs(relative_pos - vec2(size.x, 0)) - size + radius_bl;
	vec2 bottom_right = abs(relative_pos) - size + radius_br;

	float dist = max(
		max(get_dist(top_left, radius_tl, exponent),
			get_dist(top_right, radius_tr, exponent)),
		max(get_dist(bottom_left, radius_bl, exponent),
			get_dist(bottom_right, radius_br, exponent))
	);

	float result = smoothstep(0.0, 1.0, dist);
	return is_cutout ? result : 1.0 - result;
}
