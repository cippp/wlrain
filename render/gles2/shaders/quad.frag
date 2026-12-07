#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif

varying vec2 v_texcoord;
uniform vec4 color;

void main() {
#ifdef GRADIENT_FILL
	// The gradient program links gradient.frag, which defines this and provides
	// gradient_fill(); the plain program is compiled without either.
	gl_FragColor = gradient_fill(gl_FragCoord.xy);
#else
	gl_FragColor = color;
#endif
}
