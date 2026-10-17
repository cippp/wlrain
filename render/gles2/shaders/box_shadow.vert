// The shadow computes its mask in scene coordinates, so it does not want
// common.vert's tex_proj texture mapping: pass the (box-normalized) vertex
// position straight through and let the fragment stage scale it back with
// the position/size uniforms.
uniform mat3 proj;
attribute vec2 pos;
varying vec2 v_texcoord;

void main() {
	v_texcoord = pos;
	gl_Position = vec4(vec3(pos, 1.0) * proj, 1.0);
}
