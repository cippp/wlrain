uniform mat3 proj;
uniform mat3 tex_proj;
attribute vec2 pos;
/* The mesh's texture coordinate, bound only when the pass draws triangles
 * instead of the box's quad (a warp). An unbound attribute reads as (0, 0) on
 * every driver we run on, and the fragment shaders that take it ask for it with
 * a uniform of their own, so the quad path never looks at it. */
attribute vec2 uv;
varying vec2 v_texcoord;
varying vec2 v_uv;

void main() {
	vec3 pos3 = vec3(pos, 1.0);
	gl_Position = vec4(pos3 * proj, 1.0);
	v_texcoord = (pos3 * tex_proj).xy;
	v_uv = uv;
}
