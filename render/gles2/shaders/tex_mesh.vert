uniform mat3 proj;
attribute vec2 pos;
attribute vec2 uv;
varying vec2 v_texcoord;

void main() {
	vec3 pos3 = vec3(pos, 1.0);
	gl_Position = vec4(pos3 * proj, 1.0);
	v_texcoord = uv;
}
