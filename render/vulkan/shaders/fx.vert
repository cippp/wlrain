#version 450

/*
 * Vertex shader of the fx pipelines (rounded corners, clipped-region cutout):
 * common.vert plus the four per-instance parameters the fragment shader rounds
 * with.
 *
 * A separate module rather than a specialization constant of common.vert
 * because the extra attributes are part of the module's interface: the plain
 * pipelines do not declare them in their vertex input state, and a shader that
 * consumes an input the pipeline does not provide is invalid
 * (VUID-VkGraphicsPipelineCreateInfo-Input-07904) even when the specialization
 * constant would make the value unused.
 */

layout(push_constant) uniform UBO {
	float proj_packed[6];
	vec2 uv_offset;
	vec2 uv_size;
	vec2 padding;
} data;

layout(location = 0) in vec4 inst_rect;
// The box whose corners are rounded, its radii, the clipped-region box and its
// radii, all in output pixels (see fill_fx_instance() in pass.c).
layout(location = 1) in vec4 inst_fx_box;
layout(location = 2) in vec4 inst_fx_radii;
layout(location = 3) in vec4 inst_fx_clip_box;
layout(location = 4) in vec4 inst_fx_clip_radii;
// The corner's shape: .x is the exponent (2 = a circle, larger = a superellipse)
layout(location = 5) in vec4 inst_fx_params;

layout(location = 0) out vec2 uv;
layout(location = 1) flat out vec4 fx_box;
layout(location = 2) flat out vec4 fx_radii;
layout(location = 3) flat out vec4 fx_clip_box;
layout(location = 4) flat out vec4 fx_clip_radii;
layout(location = 5) flat out vec4 fx_params;

void main() {
	mat3 proj = mat3(data.proj_packed[0], data.proj_packed[3], 0,
		data.proj_packed[1], data.proj_packed[4], 0,
		data.proj_packed[2], data.proj_packed[5], 1);
	vec2 pos = vec2(float((gl_VertexIndex + 1) & 2) * 0.5f,
		float(gl_VertexIndex & 2) * 0.5f);
	pos = inst_rect.xy + pos * inst_rect.zw;
	uv = data.uv_offset + pos * data.uv_size;
	fx_box = inst_fx_box;
	fx_radii = inst_fx_radii;
	fx_clip_box = inst_fx_clip_box;
	fx_clip_radii = inst_fx_clip_radii;
	fx_params = inst_fx_params;
	gl_Position = vec4(proj * vec3(pos, 1.0), 1.0);
}
