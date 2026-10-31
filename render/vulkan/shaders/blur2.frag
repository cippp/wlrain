#version 450

/*
 * Second pass of the dual-Kawase blur: upsamples the source by two with an
 * 8-tap tent filter.
 *
 * Ported from render/gles2/shaders/blur2.frag, which is the reference: the two
 * renderers have to blur the same way. That shader comes from scenefx
 * (https://github.com/wlrfx/scenefx), MIT licensed, and originally from picom.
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

// The taps are averaged in the space of the display, like in blur1.frag (see
// there for why): encoded on the way in, decoded on the way out. The four
// texels of the footprint are fetched by hand for the same reason — the
// sampler would mix radiance before the fragment shader could encode it.
vec3 to_display(vec3 c) {
	return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2));
}

vec3 to_linear(vec3 c) {
	return pow(max(c, vec3(0.0)), vec3(2.2));
}

vec4 fetch_texel(ivec2 coord, ivec2 size) {
	return texelFetch(tex, clamp(coord, ivec2(0), size - 1), 0);
}

vec4 sample_tex(vec2 p) {
	ivec2 size = textureSize(tex, 0);
	vec2 pos = clamp(p, data.uv_min, data.uv_max) * vec2(size) - 0.5;
	vec2 base_f = floor(pos);
	ivec2 base = ivec2(base_f);
	vec2 f = pos - base_f;

	vec4 c00 = fetch_texel(base + ivec2(0, 0), size);
	vec4 c10 = fetch_texel(base + ivec2(1, 0), size);
	vec4 c01 = fetch_texel(base + ivec2(0, 1), size);
	vec4 c11 = fetch_texel(base + ivec2(1, 1), size);

	vec3 top = mix(to_display(c00.rgb), to_display(c10.rgb), f.x);
	vec3 bottom = mix(to_display(c01.rgb), to_display(c11.rgb), f.x);

	return vec4(mix(top, bottom, f.y),
		mix(mix(c00.a, c10.a, f.x), mix(c01.a, c11.a, f.x), f.y));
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

	out_color = vec4(to_linear(sum.rgb / 12.0), sum.a / 12.0);
}
