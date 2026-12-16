#version 450

/*
 * Vertex shader of a warped rect: the rounded-rect draw with the caller's own
 * triangles instead of the generated quad.
 *
 * The quad pipelines build their four corners from gl_VertexIndex and take the
 * rectangle and the fx parameters per instance. A mesh has no rectangle to
 * bend: it brings a position and a uv per vertex, where the position is 0..1 of
 * the box (the space the quad's corners use, so the same projection lands it
 * where the box is) and the uv is the point of the *undeformed* box the vertex
 * came from, in 0..1 of it. The fragment shader measures the corners, the cutout
 * and the vignette on that uv, which is what keeps a deformed ring's hole where
 * the window is instead of where the box used to be.
 *
 * The fx parameters are still per instance: a warp is one draw of one node, so
 * its radii, clip box and corner shape are the same for every triangle. They
 * are a second vertex binding, one instance's worth, read at locations 6..10 —
 * the mesh's own two attributes take 0 and 1.
 */

layout(push_constant) uniform UBO {
	float proj_packed[6];
	vec2 uv_offset;
	vec2 uv_size;
	vec2 padding;
} data;

layout(location = 0) in vec2 pos;
layout(location = 1) in vec2 in_uv;

// The box whose corners are rounded, its radii, the clipped-region box and its
// radii, all in output pixels (see vulkan_fill_fx_instance() in pass.c)
layout(location = 6) in vec4 inst_fx_box;
layout(location = 7) in vec4 inst_fx_radii;
layout(location = 8) in vec4 inst_fx_clip_box;
layout(location = 9) in vec4 inst_fx_clip_radii;
// The corner's shape: .x is the exponent and .yzw the vignette (see quad.frag)
layout(location = 10) in vec4 inst_fx_params;

#ifdef TEXTURE_MESH
// The box point the vertex came from, which the texture's own coordinate cannot
// give it: a buffer's mesh uv is 0..1 of the frame it samples, and this shader
// maps it back through the source box in the push constants. The corners are
// measured on this, so a deformed window keeps them (see texture.frag).
layout(location = 6) out vec2 uv_box;
#endif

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
	uv = in_uv;
#ifdef TEXTURE_MESH
	// uv_offset/uv_size/padding carry the 2x3 matrix from the undeformed point
	// of the destination box (0..1, in the output buffer's orientation) to the
	// source texture's coordinates; uv_box stays the box-space point the shapes
	// are measured on (see pass.c, mesh_texture_matrix()).
	uv = vec2(dot(data.uv_offset, in_uv) + data.padding.x,
		dot(data.uv_size, in_uv) + data.padding.y);
	uv_box = in_uv;
#endif
	fx_box = inst_fx_box;
	fx_radii = inst_fx_radii;
	fx_clip_box = inst_fx_clip_box;
	fx_clip_radii = inst_fx_clip_radii;
	fx_params = inst_fx_params;
	gl_Position = vec4(proj * vec3(pos, 1.0), 1.0);
}
