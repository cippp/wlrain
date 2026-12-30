#version 450

/*
 * One pass of the box kind of the blur: the Vulkan copy of
 * render/gles2/shaders/blur_box.frag, which is the reference.
 *
 * A 1-D box filter along `halfpixel`, reading and writing the deepest level of
 * the chain in place (uv = uv_in). The chain downsamples and upsamples with
 * blur1/blur2 at radius 0 for this kind, and six of these steps run at the
 * deepest level: H, V, H, V, H, V (see enum blur_kind in blur_data.h).
 *
 * This reads a level the chain already wrote encoded, like blur1_encoded.frag,
 * so the sampler's interpolation is the blend in display space: texture()
 * clamps to the valid part of the level, and the taps pair into bilinear
 * fetches halfway between neighbours (offset 0.5, 1.5, ... texels).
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

#define BOX_MAX_RADIUS 63

// Samples outside of the valid part of the level would read stale contents
vec4 sample_tex(vec2 p) {
	return texture(tex, clamp(p, data.uv_min, data.uv_max));
}

void main() {
	vec2 uv = uv_in;

	int r = int(data.radius + 0.5);
	r = clamp(r, 0, BOX_MAX_RADIUS);

	vec4 sum = sample_tex(uv);
	float weight = 1.0;
	for (int i = 0; i < BOX_MAX_RADIUS; i++) {
		if (i >= r) {
			break;
		}
		float offset = float(i) + 0.5;
		sum += sample_tex(uv + data.halfpixel * offset);
		sum += sample_tex(uv - data.halfpixel * offset);
		weight += 2.0;
	}

	out_color = sum / weight;
}
