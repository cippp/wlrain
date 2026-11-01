#version 450

/*
 * Second pass of the dual-Kawase blur: upsamples the source by two with an
 * 8-tap tent filter.
 *
 * Ported from render/gles2/shaders/blur2.frag, which is the reference: the two
 * renderers have to blur the same way. That shader comes from scenefx
 * (https://github.com/wlrfx/scenefx), MIT licensed, and originally from picom.
 *
 * The taps are averaged in the space of the display, like in blur1.frag (see
 * there for why). The difference is where the conversion happens: this step
 * reads a level the chain already wrote encoded, so the sampler's interpolation
 * *is* the blend in display space — one fetch per tap, no exponent. Only the
 * first downsample (blur1.frag) and the last upsample (blur2_decode.frag) touch
 * the transfer function.
 */

layout(set = 0, binding = 0) uniform sampler2D tex;

layout(location = 0) in vec2 uv_in;
layout(location = 0) out vec4 out_color;

// See blur1.frag for the push constant block
layout(push_constant) uniform UBO {
	layout(offset = 48) float radius;
	layout(offset = 56) vec2 halfpixel;
	layout(offset = 64) vec2 uv_min;
	layout(offset = 72) vec2 uv_max;
} data;

// Samples outside of the valid part of the level would read stale contents
vec4 sample_tex(vec2 p) {
	return texture(tex, clamp(p, data.uv_min, data.uv_max));
}

void main() {
	vec2 uv = uv_in / 2.0;

	vec4 sum = sample_tex(uv + vec2(-data.halfpixel.x * 2.0, 0.0) * data.radius);

	sum += sample_tex(uv + vec2(-data.halfpixel.x, data.halfpixel.y) * data.radius) * 2.0;
	sum += sample_tex(uv + vec2(0.0, data.halfpixel.y * 2.0) * data.radius);
	sum += sample_tex(uv + vec2(data.halfpixel.x, data.halfpixel.y) * data.radius) * 2.0;
	sum += sample_tex(uv + vec2(data.halfpixel.x * 2.0, 0.0) * data.radius);
	sum += sample_tex(uv + vec2(data.halfpixel.x, -data.halfpixel.y) * data.radius) * 2.0;
	sum += sample_tex(uv + vec2(0.0, -data.halfpixel.y * 2.0) * data.radius);
	sum += sample_tex(uv + vec2(-data.halfpixel.x, -data.halfpixel.y) * data.radius) * 2.0;

	out_color = sum / 12.0;
}
