#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif

varying vec2 v_texcoord;
uniform sampler2D tex;
uniform float alpha;
uniform float force_opaque;

void main() {
	vec4 color = texture2D(tex, v_texcoord);
	if (force_opaque > 0.0 && color.a >= 0.5) {
		float lifted = mix(color.a, 1.0, force_opaque);
		color.rgb *= lifted / color.a;
		color.a = lifted;
	}
	gl_FragColor = color * alpha;
}
