uniform mat3 proj;
// Maps the undeformed point of the destination box (0..1, already rotated
// into the output buffer) to the source texture's coordinates, source box and
// output transform included.
uniform mat3 tex_proj;
attribute vec2 pos;
attribute vec2 uv;
varying vec2 v_texcoord;

void main() {
	vec3 pos3 = vec3(pos, 1.0);
	gl_Position = vec4(pos3 * proj, 1.0);
	v_texcoord = (vec3(uv, 1.0) * tex_proj).xy;
}
