/*
 * First pass of the dual-Kawase blur: downsamples the source by two while
 * doing a 5-tap cross blur.
 *
 * Ported from scenefx (https://github.com/wlrfx/scenefx), MIT licensed.
 * The original shaders come from picom (https://github.com/wlrfx/picom).
 */

#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif

varying vec2 v_texcoord;
uniform sampler2D tex;

uniform float radius;
uniform vec2 halfpixel;
// Valid (already rendered) area of the source level, in texture coordinates.
// Samples outside of it would read stale buffer contents.
uniform vec2 uv_min;
uniform vec2 uv_max;

vec4 sample_tex(vec2 p) {
	return texture2D(tex, clamp(p, uv_min, uv_max));
}

void main() {
	vec2 uv = v_texcoord * 2.0;

	vec4 sum = sample_tex(uv) * 4.0;
	sum += sample_tex(uv - halfpixel.xy * radius);
	sum += sample_tex(uv + halfpixel.xy * radius);
	sum += sample_tex(uv + vec2(halfpixel.x, -halfpixel.y) * radius);
	sum += sample_tex(uv - vec2(halfpixel.x, -halfpixel.y) * radius);

	gl_FragColor = sum / 8.0;
}
