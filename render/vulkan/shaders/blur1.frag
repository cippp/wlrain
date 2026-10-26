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
 * Neither the sampler's interpolation nor the weights of the taps change.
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

vec3 to_linear(vec3 c) {
	return pow(max(c, vec3(0.0)), vec3(2.2));
}

vec4 sample_tex(vec2 p) {
	vec4 c = texture(tex, clamp(p, data.uv_min, data.uv_max));
	// The alpha is left alone, linear and premultiplied: the backdrop a blur
	// samples is opaque, so there is no premultiply to split here
	return vec4(to_display(c.rgb), c.a);
}

void main() {
	vec2 uv = uv_in * 2.0;

	vec4 sum = sample_tex(uv) * 4.0;
	sum += sample_tex(uv - data.halfpixel.xy * data.radius);
	sum += sample_tex(uv + data.halfpixel.xy * data.radius);
	sum += sample_tex(uv + vec2(data.halfpixel.x, -data.halfpixel.y) * data.radius);
	sum += sample_tex(uv - vec2(data.halfpixel.x, -data.halfpixel.y) * data.radius);

	out_color = vec4(to_linear(sum.rgb / 8.0), sum.a / 8.0);
}
