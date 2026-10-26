#version 450

/*
 * Optional post-processing of the blurred texture: brightness, contrast,
 * saturation and noise. The pass is skipped when all of them are neutral (see
 * blur_data_should_parameters_blur_effects()).
 *
 * Ported from render/gles2/shaders/blur_effects.frag, which is the reference.
 * That shader comes from scenefx (https://github.com/wlrfx/scenefx), MIT
 * licensed.
 */

layout(set = 0, binding = 0) uniform sampler2D tex;

layout(location = 0) in vec2 uv_in;
layout(location = 0) out vec4 out_color;

// struct wlr_vk_frag_blur_effects_pcr_data, in the texture pipeline's fragment
// range (see blur1.frag)
layout(push_constant) uniform UBO {
	layout(offset = 48) float brightness;
	layout(offset = 52) float contrast;
	layout(offset = 56) float saturation;
	layout(offset = 60) float noise;
} data;

mat4 brightness_matrix() {
	float b = data.brightness - 1.0;
	return mat4(1, 0, 0, 0,
		0, 1, 0, 0,
		0, 0, 1, 0,
		b, b, b, 1);
}

mat4 contrast_matrix() {
	float t = (1.0 - data.contrast) / 2.0;
	return mat4(data.contrast, 0, 0, 0,
		0, data.contrast, 0, 0,
		0, 0, data.contrast, 0,
		t, t, t, 1);
}

mat4 saturation_matrix() {
	vec3 luminance = vec3(0.3086, 0.6094, 0.0820) * (1.0 - data.saturation);
	vec3 red = vec3(luminance.x);
	red.x += data.saturation;
	vec3 green = vec3(luminance.y);
	green.y += data.saturation;
	vec3 blue = vec3(luminance.z);
	blue.z += data.saturation;
	return mat4(red, 0,
		green, 0,
		blue, 0,
		0, 0, 0, 1);
}

float noise_amount(vec2 p) {
	vec3 p3 = fract(vec3(p.xyx) * 1689.1984);
	p3 += dot(p3, p3.yzx + 33.33);
	float hash = fract((p3.x + p3.y) * p3.z);
	return (mod(hash, 1.0) - 0.5) * data.noise;
}

void main() {
	// The matrices are the ones of the GLES2 shader, which works on display
	// values: encode, apply, decode (see blur1.frag). A contrast of 0.9 has to
	// pull towards 128, the middle of the display range, not towards 188, which
	// is what 0.5 means once the output subpass has encoded it
	vec4 color = texture(tex, uv_in);
	vec4 display = vec4(pow(max(color.rgb, vec3(0.0)), vec3(1.0 / 2.2)),
		color.a);
	// Do *not* transpose the combined matrix when multiplying
	display = brightness_matrix() * contrast_matrix() * saturation_matrix() *
		display;
	display.xyz += noise_amount(uv_in);
	out_color = vec4(pow(max(display.rgb, vec3(0.0)), vec3(2.2)), color.a);
}
