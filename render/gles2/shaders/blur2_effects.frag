/*
 * The last upsample of the dual-Kawase chain, with the optional
 * brightness/contrast/saturation/noise post-processing folded in.
 *
 * The effects are per-pixel, so applying them here instead of in a pass of
 * their own is the same arithmetic on the same value — it just saves a whole
 * fullscreen pass over the node, which is what the pass cost (83 us per chain
 * at 1080p on the measured GPU). The standalone shader stays for the paths
 * that do not run a chain (the cached backdrop).
 *
 * Everything below the `blur` uniforms is blur2.frag; the tail is
 * blur_effects.frag.
 *
 * Ported from scenefx (https://github.com/wlrfx/scenefx), MIT licensed.
 * The original shaders come from picom (https://github.com/wlrfx/picom).
 */

#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif

varying vec2 v_texcoord;
uniform sampler2D tex;

uniform float radius;
uniform vec2 halfpixel;
// Valid (already rendered) area of the source level, in texture coordinates.
// Samples outside of it would read stale buffer contents.
uniform vec2 uv_min;
uniform vec2 uv_max;

uniform float brightness;
uniform float contrast;
uniform float saturation;
uniform float noise;
uniform vec3 tint;
uniform float tint_amount;
uniform float adaptive;
uniform float adaptive_min;
uniform float adaptive_max;

vec4 sample_tex(vec2 p) {
	return texture2D(tex, clamp(p, uv_min, uv_max));
}

mat4 brightnessMatrix() {
	float b = brightness - 1.0;
	return mat4(1, 0, 0, 0,
			0, 1, 0, 0,
			0, 0, 1, 0,
			b, b, b, 1);
}

mat4 contrastMatrix() {
	float t = (1.0 - contrast) / 2.0;
	return mat4(contrast, 0, 0, 0,
			0, contrast, 0, 0,
			0, 0, contrast, 0,
			t, t, t, 1);
}

mat4 saturationMatrix() {
	vec3 luminance = vec3(0.3086, 0.6094, 0.0820) * (1.0 - saturation);
	vec3 red = vec3(luminance.x);
	red.x += saturation;
	vec3 green = vec3(luminance.y);
	green.y += saturation;
	vec3 blue = vec3(luminance.z);
	blue.z += saturation;
	return mat4(red, 0,
			green, 0,
			blue, 0,
			0, 0, 0, 1);
}

float noiseAmount(vec2 p) {
	vec3 p3 = fract(vec3(p.xyx) * 1689.1984);
	p3 += dot(p3, p3.yzx + 33.33);
	float hash = fract((p3.x + p3.y) * p3.z);
	return (mod(hash, 1.0) - 0.5) * noise;
}

void main() {
	vec2 uv = v_texcoord / 2.0;

	vec4 sum = sample_tex(uv + vec2(-halfpixel.x * 2.0, 0.0) * radius);

	sum += sample_tex(uv + vec2(-halfpixel.x, halfpixel.y) * radius) * 2.0;
	sum += sample_tex(uv + vec2(0.0, halfpixel.y * 2.0) * radius);
	sum += sample_tex(uv + vec2(halfpixel.x, halfpixel.y) * radius) * 2.0;
	sum += sample_tex(uv + vec2(halfpixel.x * 2.0, 0.0) * radius);
	sum += sample_tex(uv + vec2(halfpixel.x, -halfpixel.y) * radius) * 2.0;
	sum += sample_tex(uv + vec2(0.0, -halfpixel.y * 2.0) * radius);
	sum += sample_tex(uv + vec2(-halfpixel.x, -halfpixel.y) * radius) * 2.0;

	vec4 color = sum / 12.0;

	// The blurred backdrop's luma, before the post effects: adaptive shading
	// darkens a bright backdrop (or lightens a dark one) with no readback.
	vec3 avg = color.rgb / max(color.a, 0.0001);
	float luma = dot(avg, vec3(0.2126, 0.7152, 0.0722));

	// Do *not* transpose the combined matrix when multiplying
	color = brightnessMatrix() * contrastMatrix() * saturationMatrix() * color;
	// The tint is premultiplied like the colour it is laid over, so a blur
	// over a transparent backdrop keeps its alpha; the noise stays on top of it
	color.rgb = mix(color.rgb, tint * color.a, tint_amount);
	if (adaptive > 0.0) {
		float factor = mix(adaptive_min, adaptive_max, smoothstep(0.35, 0.75, luma));
		color.rgb *= mix(1.0, factor, adaptive);
	}
	color.xyz += noiseAmount(v_texcoord);

	gl_FragColor = color;
}
