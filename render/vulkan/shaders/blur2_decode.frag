#version 450

/*
 * The last upsample step: the same 8-tap tent as blur2.frag, decoded on the way
 * out.
 *
 * The chain works in display values (see blur1.frag), and everything that
 * consumes the result — the composition, the optimized blur cache, blur_effects
 * — is linear, like the rest of the pass. Decoding here, once, keeps that
 * contract and lets every step before it stay encoded; decoded in each step
 * instead, every step would pay the exponent twice per tap, which is what the
 * chain did before this split.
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

	vec4 value = sum / 12.0;
	out_color = vec4(pow(max(value.rgb, vec3(0.0)), vec3(2.2)), value.a);
}
