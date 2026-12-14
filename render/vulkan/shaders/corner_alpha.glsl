/*
 * SDF corner alpha helper, shared by the rounded-rect and rounded-texture
 * shaders. No main(): it is included by them (GL_GOOGLE_include_directive,
 * and glslang searches the includer's directory first).
 *
 * The same math as render/gles2/shaders/corner_alpha.frag, which is the
 * reference: the two renderers have to round a window the same way.
 *
 * Ported from scenefx (https://github.com/wlrfx/scenefx), MIT licensed:
 * Copyright (c) 2017, 2018 Drew DeVault
 * Copyright (c) 2014 Jari Vetoniemi
 */

// The distance to the corner's shape: a circle for the default exponent, a
// superellipse (|x|^n + |y|^n <= 1) for anything above it, which reaches
// further along the diagonal and still fits the radius box.
float fx_corner_dist(vec2 q, float radius, float exponent) {
	float outside = min(max(q.x, q.y), 0.0);
	vec2 v = max(q, 0.0);
	if (exponent <= 2.0) {
		return outside + length(v) - radius;
	}
	return outside + pow(pow(v.x, exponent) + pow(v.y, exponent),
		1.0 / exponent) - radius;
}

// 0.0 outside the shape, 1.0 inside. `is_cutout` reverses it: 0.0 inside the
// hole, 1.0 outside it. `frag_pos` is where the fragment is in the space the
// box is measured in: gl_FragCoord for a quad, and the box-space point the
// triangle came from for a mesh (a warp), which is measured on the box as it
// was and not on the framebuffer the deformed triangles land in.
float fx_corner_alpha(vec2 size, vec2 position, vec2 frag_pos, bool is_cutout,
		float radius_tl, float radius_tr, float radius_bl, float radius_br,
		float exponent) {
	if (radius_tl <= 0.0
			&& radius_tr <= 0.0
			&& radius_bl <= 0.0
			&& radius_br <= 0.0) {
		return 1.0;
	}

	vec2 relative_pos = (frag_pos - position);

	// A mesh's uv runs edge to edge, and `size` here is the box's pixels, so the
	// edge of a warped node fell outside the shape and was discarded: half a
	// pixel at the top and the left, a pixel at the bottom and the right. Held
	// at the edge instead, as render/gles2/shaders/corner_alpha.frag does — the
	// two renderers round a window the same way
	if (!is_cutout) {
		relative_pos = clamp(relative_pos, vec2(0.0), size);
	}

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
		max(fx_corner_dist(top_left, radius_tl, exponent),
			fx_corner_dist(top_right, radius_tr, exponent)),
		max(fx_corner_dist(bottom_left, radius_bl, exponent),
			fx_corner_dist(bottom_right, radius_br, exponent))
	);

	float result = smoothstep(0.0, 1.0, dist);
	return is_cutout ? result : 1.0 - result;
}
