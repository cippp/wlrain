#version 450

/*
 * First pass of the dual-Kawase blur: downsamples the source by two while
 * doing a 5-tap cross blur.
 *
 * Ported from render/gles2/shaders/blur1.frag, which is the reference: the two
 * renderers have to blur the same way. That shader comes from scenefx
 * (https://github.com/wlrfx/scenefx), MIT licensed, and originally from picom.
 *
 * Every buffer of the chain is the size of the pass' target; the downsampling
 * comes from sampling at twice the written position, so the valid content of a
 * level lives in the top-left 1/2^level of its buffer.
 */

layout(set = 0, binding = 0) uniform sampler2D tex;

layout(location = 0) in vec2 uv_in;
layout(location = 0) out vec4 out_color;

// struct wlr_vk_frag_blur_pcr_data: it reuses the texture pipeline's fragment
// range (the matrix and the alpha are not needed here).
layout(push_constant) uniform UBO {
	layout(offset = 48) float radius;
	layout(offset = 56) vec2 halfpixel;
	layout(offset = 64) vec2 uv_min;
	layout(offset = 72) vec2 uv_max;
} data;

vec4 sample_tex(vec2 p) {
	return texture(tex, clamp(p, data.uv_min, data.uv_max));
}

void main() {
	vec2 uv = uv_in * 2.0;

	vec4 sum = sample_tex(uv) * 4.0;
	sum += sample_tex(uv - data.halfpixel.xy * data.radius);
	sum += sample_tex(uv + data.halfpixel.xy * data.radius);
	sum += sample_tex(uv + vec2(data.halfpixel.x, -data.halfpixel.y) * data.radius);
	sum += sample_tex(uv - vec2(data.halfpixel.x, -data.halfpixel.y) * data.radius);

	out_color = sum / 8.0;
}
