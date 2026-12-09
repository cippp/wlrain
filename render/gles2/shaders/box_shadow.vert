// The shadow computes its mask in scene coordinates, so it does not want
// common.vert's tex_proj texture mapping: pass the (box-normalized) vertex
// position straight through and let the fragment stage scale it back with
// the position/size uniforms.
uniform mat3 proj;
attribute vec2 pos;
// Unused by the quad: a shadow drawn through a mesh takes its box-space point
// from here, the way the fx rects do (a shadow that is not drawn as four
// vertices cannot read its own shape from its corner)
attribute vec2 uv;
varying vec2 v_texcoord;
varying vec2 v_uv;

void main() {
	v_texcoord = pos;
	v_uv = uv;
	gl_Position = vec4(vec3(pos, 1.0) * proj, 1.0);
}
