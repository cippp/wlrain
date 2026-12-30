/*
 * One pass of the box kind of the blur: a 1-D box filter along `halfpixel`,
 * reading and writing the deepest level of the chain (the same resolution, so
 * uv = v_texcoord). Six of these steps run in place of the spread the Kawase
 * passes would do (see enum blur_kind in blur_data.h): the chain downsamples
 * and upsamples with the blur1/blur2 shaders at radius 0, and the mean over
 * the box is taken here, three times per axis.
 *
 * The taps sit on texel centres and are paired two at a time: a bilinear fetch
 * halfway between two neighbouring taps returns their average, so a box of
 * half-width r costs r+1 fetches per written pixel instead of 2r+1. The sample
 * positions are at 0.5, 1.5, ... texels from the centre, which the sampler
 * resolves to the average of taps i and i+1; the weights add up to 2r+1.
 *
 * `radius` is the half-width in level pixels, already rounded by
 * blur_data_box_radius(). Samples are clamped to the rendered part of the
 * level like every other step.
 */

#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif

varying vec2 v_texcoord;
uniform sampler2D tex;

uniform float radius;
// One texel of the level along the axis this pass runs on, the other component
// is 0: (1 / width, 0) for the horizontal passes and (0, 1 / height) for the
// vertical ones.
uniform vec2 halfpixel;
// Valid (already rendered) area of the level, in texture coordinates.
uniform vec2 uv_min;
uniform vec2 uv_max;

#define BOX_MAX_RADIUS 63

vec4 sample_tex(vec2 p) {
	return texture2D(tex, clamp(p, uv_min, uv_max));
}

void main() {
	vec2 uv = v_texcoord;

	int r = int(radius + 0.5);
	if (r > BOX_MAX_RADIUS) {
		r = BOX_MAX_RADIUS;
	}
	if (r < 0) {
		r = 0;
	}

	vec4 sum = sample_tex(uv);
	float weight = 1.0;
	for (int i = 0; i < BOX_MAX_RADIUS; i++) {
		if (i >= r) {
			break;
		}
		float offset = float(i) + 0.5;
		sum += sample_tex(uv + halfpixel * offset);
		sum += sample_tex(uv - halfpixel * offset);
		weight += 2.0;
	}

	gl_FragColor = sum / weight;
}
