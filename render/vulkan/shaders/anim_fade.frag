#version 450

/*
 * The squash's edge fade, for the Vulkan animation pass (see
 * apply_animation_draw() in render/vulkan/fx.c): the node's box is copied to an
 * offscreen image and drawn back over itself with the squeeze's scale around
 * the box's middle, the same arithmetic as the GLES2 built-in program in
 * render/gles2/fx_effect.c.
 *
 * The band outside the squeezed frame is where the squash samples past the
 * node's edge. There the result is mixed toward the pixel that is already
 * there (the copy at the pixel's own position) by `fade` times how far past
 * the edge the sample is: 0 at the inner boundary, 1 at the box edge. The
 * image is the size of the output and only the box holds the copied pixels, so
 * both samples clamp to the box.
 */

layout(set = 0, binding = 0) uniform sampler2D tex;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 out_color;

layout (constant_id = 0) const int TEXTURE_TRANSFORM = 0;

layout(push_constant) uniform UBO {
	// The copied box in the pass' normalized coordinates: the texel centres it
	// clamps to (min/max), and its full size (for the band's width)
	layout(offset = 48) vec2 clamp_min;
	layout(offset = 56) vec2 clamp_max;
	layout(offset = 64) vec2 box_size;
	layout(offset = 72) vec2 middle; // the box's middle, normalized
	layout(offset = 80) vec2 scale;  // the squeeze's scale per axis
	layout(offset = 88) float fade;  // the edge fade, 0..1
} data;

void main() {
	// Clamping to the texel centres is GLES2's clamp-to-edge: the bounds are
	// the edge texels' centres, not the box edge
	vec2 here = clamp(uv, data.clamp_min, data.clamp_max);
	vec2 src = data.middle + (uv - data.middle) / data.scale;
	vec2 squeezed = clamp(src, data.clamp_min, data.clamp_max);
	vec2 edge = 0.5 * data.box_size * (1.0 / data.scale - 1.0);
	vec2 over = max(max(data.clamp_min - src, src - data.clamp_max), vec2(0.0));
	float m = clamp(max(over.x / max(edge.x, 1e-6),
		over.y / max(edge.y, 1e-6)), 0.0, 1.0);
	vec4 a = texture(tex, squeezed);
	vec4 b = texture(tex, here);
	out_color = mix(a, b, m * data.fade);
}
