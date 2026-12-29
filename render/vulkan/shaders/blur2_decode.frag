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
#ifdef BLUR_EFFECTS
	layout(offset = 80) float brightness;
	layout(offset = 84) float contrast;
	layout(offset = 88) float saturation;
	layout(offset = 92) float noise;
	layout(offset = 96) vec4 tint;
	layout(offset = 112) float adaptive;
	layout(offset = 116) float adaptive_min;
	layout(offset = 120) float adaptive_max;
#endif
} data;

vec4 sample_tex(vec2 p) {
	return texture(tex, clamp(p, data.uv_min, data.uv_max));
}

#ifdef BLUR_EFFECTS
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
#endif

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
#ifdef BLUR_EFFECTS
	// The blurred backdrop's luma, before the post effects: adaptive shading
	// darkens a bright backdrop (or lightens a dark one) with no readback.
	vec3 avg = value.rgb / max(value.a, 0.0001);
	float luma = dot(avg, vec3(0.2126, 0.7152, 0.0722));
	// The optional post-processing, folded in: it is per-pixel and works on
	// display values, which is what the chain holds at this point — the
	// standalone pass used to decode, apply and encode again for nothing
	// (see blur_effects.frag, which is no longer a pass of its own)
	value = brightness_matrix() * contrast_matrix() * saturation_matrix() *
		value;
	// The tint is premultiplied like the colour it is laid over, so a blur
	// over a transparent backdrop keeps its alpha; the noise stays on top of it
	value.rgb = mix(value.rgb, data.tint.rgb * value.a, data.tint.a);
	if (data.adaptive > 0.0) {
		float factor = mix(data.adaptive_min, data.adaptive_max,
			smoothstep(0.35, 0.75, luma));
		value.rgb *= mix(1.0, factor, data.adaptive);
	}
	value.xyz += noise_amount(uv_in);
#endif
#ifndef KEEP_DISPLAY
	out_color = vec4(pow(max(value.rgb, vec3(0.0)), vec3(2.2)), value.a);
#else
	// The pass composites in the display space, so the chain stays there: what
	// is above is already what the display gets, nothing to decode.
	out_color = value;
#endif
}
