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
 *
 * The taps are averaged in the space of the display, not in linear light.
 * GLES2 blurs the already encoded contents of its framebuffer, and the two
 * renderers have to produce the same picture: averaging radiance is the
 * physically right thing to do, but it is visibly lighter (a black and white
 * checker blurs to 128 on GLES2 and to 188 here) and it washes the structure
 * of the backdrop out. The chain starts from the blend image, which is linear,
 * so every sample is encoded on the way in and the result decoded on the way
 * out; the images of the chain stay linear, like everything else a pass draws.
 *
 * Encoding after the fetch is not enough, because the sampler interpolates
 * before the fragment shader runs: a texture() between two texels of the blend
 * image still averages their radiance (a 1 px black and white checkerboard
 * blurs to 128 on GLES2 and to 186 here). sample_tex() therefore fetches the
 * four texels of the footprint at their centres, which leaves the sampler
 * nothing to filter, encodes each of them and mixes the encoded values by
 * hand. That costs four fetches and four encodes per tap; the weights of the
 * taps are unchanged.
 *
 * This is the only step that pays it. Its result is written *encoded*, and the
 * images of the chain keep display values from here on, so every later step can
 * let the sampler interpolate (blur1_encoded.frag, blur2.frag) and only the
 * last one decodes (blur2_decode.frag). Doing that costs one step its decode
 * and buys five steps their four fetches and four exponents per tap.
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

// The transfer function the output subpass applies (gamma 2.2, see output.frag),
// inverted: the value the display gets for this linear colour
vec3 to_display(vec3 c) {
	return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2));
}

// One texel, with neither the sampler's filtering nor its addressing in the
// way: texelFetch takes integer coordinates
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

	// Encoded one by one, then mixed: it is the weights that are blended in
	// the space of the display, not the radiance
	vec3 top = mix(to_display(c00.rgb), to_display(c10.rgb), f.x);
	vec3 bottom = mix(to_display(c01.rgb), to_display(c11.rgb), f.x);
	// The alpha is premultiplied and linear in both spaces, so it is mixed as
	// it is; the backdrop a blur samples is opaque anyway
	return vec4(mix(top, bottom, f.y),
		mix(mix(c00.a, c10.a, f.x), mix(c01.a, c11.a, f.x), f.y));
}

void main() {
	vec2 uv = uv_in * 2.0;

	vec4 sum = sample_tex(uv) * 4.0;
	sum += sample_tex(uv - data.halfpixel.xy * data.radius);
	sum += sample_tex(uv + data.halfpixel.xy * data.radius);
	sum += sample_tex(uv + vec2(data.halfpixel.x, -data.halfpixel.y) * data.radius);
	sum += sample_tex(uv - vec2(data.halfpixel.x, -data.halfpixel.y) * data.radius);

	// Encoded on purpose: see the header. The linear value is what the last
	// step of the chain produces, once.
	out_color = vec4(sum.rgb / 8.0, sum.a / 8.0);
}
