#version 450
#ifdef FX
#extension GL_GOOGLE_include_directive : require

#include "corner_alpha.glsl"
#endif

layout(set = 0, binding = 0) uniform sampler2D tex;

layout(location = 0) in vec2 uv;
#ifdef MESH
// The box point this fragment came from (see fx_mesh.vert's TEXTURE_MESH): the
// shapes below are measured on it, so they follow the deformation instead of
// staying on the box the buffer used to fill
layout(location = 6) in vec2 uv_box;
#endif
layout(location = 0) out vec4 out_color;

// struct wlr_vk_frag_texture_pcr_data
layout(push_constant, row_major) uniform UBO {
	layout(offset = 48) mat4 matrix;
	float alpha;
	float luminance_multiplier;
	float force_opaque;
} data;

layout (constant_id = 0) const int TEXTURE_TRANSFORM = 0;

#ifdef FX
layout(location = 1) flat in vec4 fx_box;
layout(location = 2) flat in vec4 fx_radii;
layout(location = 3) flat in vec4 fx_clip_box;
layout(location = 4) flat in vec4 fx_clip_radii;
// The corner's shape (.x, 2 = a circle) and the colour filter (.yzw:
// saturation, brightness, contrast, all 1 for untouched — see
// struct fx_color_filter). A texture has no vignette, so it does not use them.
layout(location = 5) flat in vec4 fx_params;
#endif

// Matches enum wlr_vk_texture_transform
#define TEXTURE_TRANSFORM_IDENTITY 0
#define TEXTURE_TRANSFORM_SRGB 1
#define TEXTURE_TRANSFORM_ST2084_PQ 2
#define TEXTURE_TRANSFORM_GAMMA22 3
#define TEXTURE_TRANSFORM_BT1886 4

float srgb_channel_to_linear(float x) {
	return mix(x / 12.92,
		pow((x + 0.055) / 1.055, 2.4),
		x > 0.04045);
}

vec3 srgb_color_to_linear(vec3 color) {
	return vec3(
		srgb_channel_to_linear(color.r),
		srgb_channel_to_linear(color.g),
		srgb_channel_to_linear(color.b)
	);
}

vec3 pq_color_to_linear(vec3 color) {
	float inv_m1 = 1 / 0.1593017578125;
	float inv_m2 = 1 / 78.84375;
	float c1 = 0.8359375;
	float c2 = 18.8515625;
	float c3 = 18.6875;
	vec3 num = max(pow(color, vec3(inv_m2)) - c1, 0);
	vec3 denom = c2 - c3 * pow(color, vec3(inv_m2));
	return pow(num / denom, vec3(inv_m1));
}

vec3 bt1886_color_to_linear(vec3 color) {
	float Lmin = 0.01;
	float Lmax = 100.0;
	float lb = pow(Lmin, 1.0 / 2.4);
	float lw = pow(Lmax, 1.0 / 2.4);
	float a  = pow(lw - lb, 2.4);
	float b  = lb / (lw - lb);
	vec3 L = a * pow(color + vec3(b), vec3(2.4));
	return (L - Lmin) / (Lmax - Lmin);
}

void main() {
	vec4 in_color = textureLod(tex, uv, 0);

	// Convert from pre-multiplied alpha to straight alpha
	float alpha = in_color.a;
	vec3 rgb;
	if (alpha == 0) {
		rgb = vec3(0);
	} else {
		rgb = in_color.rgb / alpha;
	}

	if (TEXTURE_TRANSFORM != TEXTURE_TRANSFORM_IDENTITY) {
		rgb = max(rgb, vec3(0));
	}
	if (TEXTURE_TRANSFORM == TEXTURE_TRANSFORM_SRGB) {
		rgb = srgb_color_to_linear(rgb);
	} else if (TEXTURE_TRANSFORM == TEXTURE_TRANSFORM_ST2084_PQ) {
		rgb = pq_color_to_linear(rgb);
	} else if (TEXTURE_TRANSFORM == TEXTURE_TRANSFORM_GAMMA22) {
		rgb = pow(rgb, vec3(2.2));
	} else if (TEXTURE_TRANSFORM == TEXTURE_TRANSFORM_BT1886) {
		rgb = bt1886_color_to_linear(rgb);
	}

	rgb *= data.luminance_multiplier;

	rgb = mat3(data.matrix) * rgb;

#ifdef FX
	// Contrast and brightness act on the colour the texture has, and the
	// saturation on the one they produce; the alpha is not the filter's
	if (fx_params.yzw != vec3(1.0)) {
		rgb = (rgb - 0.5) * fx_params.w + 0.5;
		rgb *= fx_params.z;
		float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
		rgb = mix(vec3(luma), rgb, fx_params.y);
		rgb = clamp(rgb, 0.0, 1.0);
	}
#endif

	// Back to pre-multiplied alpha
	out_color = vec4(rgb * alpha, alpha);

	if (data.force_opaque > 0.0 && alpha >= 0.5) {
		float lifted = mix(alpha, 1.0, data.force_opaque);
		out_color = vec4(rgb * lifted, lifted);
	}

	out_color *= data.alpha;

#ifdef FX
	{
#ifdef MESH
		vec2 frag_pos = fx_box.xy + uv_box * fx_box.zw;
#else
		vec2 frag_pos = gl_FragCoord.xy;
#endif
		float quad_alpha = fx_corner_alpha(
			fx_box.zw - 1.0,
			fx_box.xy + 0.5,
			frag_pos,
			false,
			fx_radii.x,
			fx_radii.y,
			fx_radii.z,
			fx_radii.w,
			fx_params.x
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
				fx_params.x
			);
		}

		out_color *= quad_alpha * clip_alpha;
	}
#endif
}
