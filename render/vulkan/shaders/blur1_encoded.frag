#version 450

/*
 * The downsample steps after the first one: the same 5-tap cross as blur1.frag,
 * on a source that already holds display values.
 *
 * blur1.frag has to encode by hand because it reads the blend image, which is
 * linear, and the sampler interpolates before the fragment shader can encode
 * anything. Every image after that step holds encoded values, so interpolation
 * *is* the blend in the space of the display (that is what GLES2's 8-bit
 * framebuffer does on its own), and `texture()` costs one fetch instead of four
 * plus the exponent. See blur1.frag for the rest: the weights, the offsets and
 * the clamping of the valid part of the level are its, unchanged.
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
	vec2 uv = uv_in * 2.0;

	vec4 sum = sample_tex(uv) * 4.0;
	sum += sample_tex(uv - data.halfpixel.xy * data.radius);
	sum += sample_tex(uv + data.halfpixel.xy * data.radius);
	sum += sample_tex(uv + vec2(data.halfpixel.x, -data.halfpixel.y) * data.radius);
	sum += sample_tex(uv - vec2(data.halfpixel.x, -data.halfpixel.y) * data.radius);

	out_color = sum / 8.0;
}
