#version 450

/*
 * Vertex shader of the box shadow pipeline: common.vert plus the per-instance
 * shadow parameters.
 *
 * The shadow needs one value the fx pipelines do not carry: the Gaussian
 * sigma the fragment stage integrates with. It rides in the instance buffer,
 * for the reason the fx data does - the fragment push constants already use
 * 120 of the 128 bytes the spec guarantees - and the instance buffer is
 * written per draw anyway.
 */

layout(push_constant) uniform UBO {
	float proj_packed[6];
	vec2 uv_offset;
	vec2 uv_size;
	vec2 padding;
} data;

layout(location = 0) in vec4 inst_rect;
// The box the shadow is cast from (x, y, width, height, in output pixels), its
// corner radii (all four equal; .x is the one the shadow math uses), the box
// cut out of it, that cutout's radii, and .x of the last one is the sigma (see
// fill_shadow_instance() in pass.c).
layout(location = 1) in vec4 inst_box;
layout(location = 2) in vec4 inst_radii;
layout(location = 3) in vec4 inst_clip_box;
layout(location = 4) in vec4 inst_clip_radii;
// The corner's shape (.x, 2 = a circle)
layout(location = 5) in vec4 inst_squircle;
layout(location = 6) in vec4 inst_params;

// Box-relative fragment position (0..1 on the box), which is the space the
// shadow math wants: unlike gl_FragCoord it is in the box's own coordinates,
// so it behaves the same on a rotated output, like the GLES2 vertex path this
// replaces.
layout(location = 0) out vec2 v_pos;
layout(location = 1) flat out vec4 sh_box;
layout(location = 2) flat out vec4 sh_radii;
layout(location = 3) flat out vec4 sh_clip_box;
layout(location = 4) flat out vec4 sh_clip_radii;
layout(location = 5) flat out vec4 sh_squircle;
layout(location = 6) flat out vec4 sh_params;

void main() {
	mat3 proj = mat3(data.proj_packed[0], data.proj_packed[3], 0,
		data.proj_packed[1], data.proj_packed[4], 0,
		data.proj_packed[2], data.proj_packed[5], 1);
	vec2 corner = vec2(float((gl_VertexIndex + 1) & 2) * 0.5f,
		float(gl_VertexIndex & 2) * 0.5f);
	v_pos = inst_rect.xy + corner * inst_rect.zw;
	sh_box = inst_box;
	sh_radii = inst_radii;
	sh_clip_box = inst_clip_box;
	sh_clip_radii = inst_clip_radii;
	sh_squircle = inst_squircle;
	sh_params = inst_params;
	gl_Position = vec4(proj * vec3(v_pos, 1.0), 1.0);
}
