#version 450

/*
 * Vertex shader of the mesh pipeline: the texture draw with the caller's own
 * triangles instead of the generated quad.
 *
 * The plain pipelines build their four corners from gl_VertexIndex and take the
 * rectangle and the uv range per instance; a mesh has neither, so this one takes
 * a position and a texture coordinate per vertex. The positions are 0..1 of the
 * destination box, the space the quad's own corners use, and the uv is already
 * what the fragment shader should sample — there is no uv range to apply.
 */

layout(push_constant) uniform UBO {
	float proj_packed[6];
	vec2 uv_offset;
	vec2 uv_size;
	vec2 padding;
} data;

layout(location = 0) in vec2 pos;
layout(location = 1) in vec2 in_uv;

layout(location = 0) out vec2 uv;

void main() {
	mat3 proj = mat3(data.proj_packed[0], data.proj_packed[3], 0,
		data.proj_packed[1], data.proj_packed[4], 0,
		data.proj_packed[2], data.proj_packed[5], 1);
	// The push constants carry a 2x3 matrix from the undeformed point of the
	// destination box (0..1, in the output buffer's orientation) to the source
	// texture's coordinates (see mesh_texture_matrix() in pass.c).
	uv = vec2(dot(data.uv_offset, in_uv) + data.padding.x,
		dot(data.uv_size, in_uv) + data.padding.y);
	gl_Position = vec4(proj * vec3(pos, 1.0), 1.0);
}
