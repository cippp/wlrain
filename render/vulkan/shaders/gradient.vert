#version 450

/*
 * Vertex shader of the gradient rect pipeline.
 *
 * The gradient's stops do not fit in the push constants (the fragment range is
 * already at 120 of the 128 bytes the spec guarantees), so everything the
 * fragment stage needs travels per instance, like the fx parameters do. Three
 * vec4s carry the parameters and eight the stops: with the rect and the fx
 * attributes that is exactly the 16 vertex input attributes the spec guarantees,
 * which is why the stops are capped at eight and the fx data is always present
 * (zeroed when the rect is not rounded, and the corner math returns 1).
 *
 * One pipeline for both cases rather than an fx variant: the rounding costs a
 * few ALU on a draw that only happens for gradients.
 */

layout(push_constant) uniform UBO {
	float proj_packed[6];
	vec2 uv_offset;
	vec2 uv_size;
	vec2 padding;
} data;

#ifdef MESH
// A rect drawn through a warp: the caller's own triangles. The quads' rectangle
// is not among the attributes any more — there is nothing to bend, and the
// mesh's four floats take the location it had, which is what keeps the pipeline
// at the sixteen attributes the spec guarantees. .xy is the vertex in 0..1 of
// the box, .zw the box-space point it came from (see fx_mesh.vert).
layout(location = 0) in vec4 mesh_vertex;
#else
layout(location = 0) in vec4 inst_rect;
#endif
// kind, angle in degrees, stop count, blend
layout(location = 1) in vec4 inst_grad_params;
// The range the gradient is drawn in, in output pixels
layout(location = 2) in vec4 inst_grad_range;
// origin.x, origin.y, the pass's space, the corner's exponent
layout(location = 3) in vec4 inst_grad_origin;
// The stops, premultiplied
layout(location = 4) in vec4 inst_color0;
layout(location = 5) in vec4 inst_color1;
layout(location = 6) in vec4 inst_color2;
layout(location = 7) in vec4 inst_color3;
layout(location = 8) in vec4 inst_color4;
layout(location = 9) in vec4 inst_color5;
layout(location = 10) in vec4 inst_color6;
layout(location = 11) in vec4 inst_color7;
// The rounding and the cutout, as in fx.vert
layout(location = 12) in vec4 inst_fx_box;
layout(location = 13) in vec4 inst_fx_radii;
layout(location = 14) in vec4 inst_fx_clip_box;
layout(location = 15) in vec4 inst_fx_clip_radii;

layout(location = 0) out vec2 uv;
layout(location = 1) flat out vec4 grad_params;
layout(location = 2) flat out vec4 grad_range;
layout(location = 3) flat out vec4 grad_origin;
layout(location = 4) flat out vec4 color0;
layout(location = 5) flat out vec4 color1;
layout(location = 6) flat out vec4 color2;
layout(location = 7) flat out vec4 color3;
layout(location = 8) flat out vec4 color4;
layout(location = 9) flat out vec4 color5;
layout(location = 10) flat out vec4 color6;
layout(location = 11) flat out vec4 color7;
layout(location = 12) flat out vec4 fx_box;
layout(location = 13) flat out vec4 fx_radii;
layout(location = 14) flat out vec4 fx_clip_box;
layout(location = 15) flat out vec4 fx_clip_radii;

void main() {
	mat3 proj = mat3(data.proj_packed[0], data.proj_packed[3], 0,
		data.proj_packed[1], data.proj_packed[4], 0,
		data.proj_packed[2], data.proj_packed[5], 1);
#ifdef MESH
	vec2 pos = mesh_vertex.xy;
	// The box-space point, 0..1 of it: the space the gradient, the corners
	// and the cutout are measured in
	uv = mesh_vertex.zw;
#else
	vec2 pos = vec2(float((gl_VertexIndex + 1) & 2) * 0.5f,
		float(gl_VertexIndex & 2) * 0.5f);
	pos = inst_rect.xy + pos * inst_rect.zw;
	uv = data.uv_offset + pos * data.uv_size;
#endif
	grad_params = inst_grad_params;
	grad_range = inst_grad_range;
	grad_origin = inst_grad_origin;
	color0 = inst_color0;
	color1 = inst_color1;
	color2 = inst_color2;
	color3 = inst_color3;
	color4 = inst_color4;
	color5 = inst_color5;
	color6 = inst_color6;
	color7 = inst_color7;
	fx_box = inst_fx_box;
	fx_radii = inst_fx_radii;
	fx_clip_box = inst_fx_clip_box;
	fx_clip_radii = inst_fx_clip_radii;
	gl_Position = vec4(proj * vec3(pos, 1.0), 1.0);
}
