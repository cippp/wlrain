#version 450

#extension GL_GOOGLE_include_directive : require

#include "corner_alpha.glsl"

/*
 * Gradient rect fragment shader: the same CSS-convention gradients as
 * render/gles2/shaders/gradient.frag, which is the reference for the math, and
 * the same corner rounding as quad.frag's FX variant.
 *
 * The interpolation happens in sRGB space, where the stops are given and where
 * GLES2 interpolates them too. What happens at the end depends on the pass: a
 * colour-managed one composites in linear light and encodes on the copy out, so
 * the result is linearized here (the same compensation the rect path applies to
 * a solid colour on the CPU); a display-space pass writes these bytes directly,
 * and linearizing them would move the middle of the ramp by the difference
 * between the two spaces - which is how this shader came to disagree with GLES2
 * about every gradient with a soft stop, the border's included.
 */

#define GRADIENT_LINEAR 0
#define GRADIENT_RADIAL 1
#define GRADIENT_CONIC 2

layout(location = 0) in vec2 uv;
layout(location = 1) flat in vec4 grad_params;
layout(location = 2) flat in vec4 grad_range;
layout(location = 3) flat in vec4 grad_origin;
layout(location = 4) flat in vec4 color0;
layout(location = 5) flat in vec4 color1;
layout(location = 6) flat in vec4 color2;
layout(location = 7) flat in vec4 color3;
layout(location = 8) flat in vec4 color4;
layout(location = 9) flat in vec4 color5;
layout(location = 10) flat in vec4 color6;
layout(location = 11) flat in vec4 color7;
layout(location = 12) flat in vec4 fx_box;
layout(location = 13) flat in vec4 fx_radii;
layout(location = 14) flat in vec4 fx_clip_box;
layout(location = 15) flat in vec4 fx_clip_radii;

layout(location = 0) out vec4 out_color;

layout(push_constant) uniform UBO {
	// Film grain, as in quad.frag: 0 (the default) leaves the colour alone
	layout(offset = 64) float grain;
} data;

float grain_amount(vec2 p) {
	vec3 p3 = fract(vec3(p.xyx) * 1689.1984);
	p3 += dot(p3, p3.yzx + 33.33);
	float hash = fract((p3.x + p3.y) * p3.z);
	return (mod(hash, 1.0) - 0.5) * data.grain;
}

vec4 gradient_color_from_factor(vec4 colors[8], int count, float factor,
		bool blend) {
	if (count <= 1) {
		return colors[0];
	}

	if (!blend) {
		int inx = int(clamp(float(count) * factor, 0.0, float(count - 1)));
		return colors[inx];
	}

	float smooth_inx = clamp(factor * float(count - 1), 0.0, float(count - 1));
	int inx = int(smooth_inx);
	if (inx >= count - 1) {
		return colors[count - 1];
	}
	float blend_factor = clamp(smooth_inx - floor(smooth_inx), 0.0, 1.0);
	return mix(colors[inx], colors[inx + 1], blend_factor);
}

vec4 gradient_linear(vec4 colors[8], int count, vec2 pos, float angle,
		bool blend) {
	// CSS linear-gradient: n is the unit vector of the axis, and the gradient
	// runs between the farthest endpoints of the box projected onto it.
	vec2 n = vec2(-sin(angle), cos(angle));
	float axis_length = abs(n.x) + abs(n.y);
	float factor = dot(pos - vec2(0.5, 0.5), n) / axis_length + 0.5;
	factor = clamp(1.0 - factor, 0.0, 1.0);
	return gradient_color_from_factor(colors, count, factor, blend);
}

vec4 gradient_radial(vec4 colors[8], int count, vec2 pos, vec2 origin,
		bool blend) {
	// CSS radial-gradient, `ellipsis` shape and `farthest-corner` size.
	vec2 farthest_corner = vec2(
		origin.x < 0.5 ? 1.0 : 0.0,
		origin.y < 0.5 ? 1.0 : 0.0);
	float factor = distance(pos, origin) / distance(farthest_corner, origin);
	return gradient_color_from_factor(colors, count, factor, blend);
}

vec4 gradient_conic(vec4 colors[8], int count, vec2 pos, vec2 origin,
		float angle, bool blend) {
	const float PI = 3.14159265;

	// Rotated 90deg so that 0deg is the vertical axis; the coordinates rotate
	// counterclockwise so the gradient rotates clockwise, like CSS.
	vec2 rel = vec2(-(pos.y - origin.y), pos.x - origin.x);
	float a;
	if (rel.x == 0.0 && rel.y == 0.0) {
		a = 0.0;
	} else {
		a = atan(rel.y, rel.x);
	}
	a -= angle;
	float factor = mod(a / PI * 0.5, 1.0);
	return gradient_color_from_factor(colors, count, factor, blend);
}

// sRGB to linear, per channel: the target converts the other way on write.
float srgb_to_linear(float x) {
	return x <= 0.04045 ? x / 12.92 : pow((x + 0.055) / 1.055, 2.4);
}

void main() {
	vec4 colors[8] = {
		color0, color1, color2, color3, color4, color5, color6, color7,
	};

	int kind = int(grad_params.x);
	float angle = radians(grad_params.y);
	int count = int(grad_params.z);
	bool blend = grad_params.w != 0.0;

#ifdef MESH
	// A warped rect: the fragment is measured on the box-space point its
	// triangle came from, not in the framebuffer the triangles land in (the
	// same rule quad.frag's MESH variant follows, and GLES2's `mesh_space`)
	vec2 frag_pos = fx_box.xy + uv * fx_box.zw;
#else
	vec2 frag_pos = gl_FragCoord.xy;
#endif

	// The uv frame: the range is in output pixels and frag_pos is in them too,
	// with the same top-left origin the corner math below relies on.
	vec2 pos = (frag_pos - grad_range.xy) /
		max(grad_range.zw, vec2(1.0));

	vec4 color;
	if (kind == GRADIENT_LINEAR) {
		color = gradient_linear(colors, count, pos, angle, blend);
	} else if (kind == GRADIENT_RADIAL) {
		color = gradient_radial(colors, count, pos, grad_origin.xy, blend);
	} else if (kind == GRADIENT_CONIC) {
		color = gradient_conic(colors, count, pos, grad_origin.xy, angle, blend);
	} else {
		color = vec4(1.0, 0.0, 1.0, 1.0);
	}

	// The same rounding and cutout quad.frag applies, so a gradient border is
	// rounded like a solid one — including the shape of the corner, which rides
	// in the free half of the origin vec4 (the pipeline is at the sixteen vertex
	// attributes the spec guarantees, so there is no attribute to give it)
	float squircle = max(grad_origin.w, 2.0);
	float quad_alpha = fx_corner_alpha(
		fx_box.zw - 1.0,
		fx_box.xy + 0.5,
		frag_pos,
		false,
		fx_radii.x,
		fx_radii.y,
		fx_radii.z,
		fx_radii.w,
		squircle
	);

	float clip_alpha = 1.0;
	if (fx_clip_box.z > 0.0 && fx_clip_box.w > 0.0) {
		clip_alpha = fx_corner_alpha(
			fx_clip_box.zw - 1.0,
			fx_clip_box.xy + 0.5,
			frag_pos,
			true,
			fx_clip_radii.x,
			fx_clip_radii.y,
			fx_clip_radii.z,
			fx_clip_radii.w,
			squircle
		);
	}

	// grad_origin.z is the pass's space: 1 in a display-space pass, where the
	// stops are already the values to write
	vec3 rgb = grad_origin.z > 0.0 ? color.rgb : vec3(
		srgb_to_linear(color.r),
		srgb_to_linear(color.g),
		srgb_to_linear(color.b)
	);
	out_color = vec4(rgb, color.a) * quad_alpha * clip_alpha;
	if (data.grain > 0.0) {
		out_color.rgb += grain_amount(frag_pos) * out_color.a;
	}
}
