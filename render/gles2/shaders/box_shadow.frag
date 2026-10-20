// Writeup: https://madebyevan.com/shaders/fast-rounded-rectangle-shadows/

#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif

varying vec2 v_texcoord;

uniform vec4 color;
uniform vec2 position;
uniform vec2 size;
uniform float blur_sigma;
uniform float corner_radius;
uniform vec2 clip_position;
uniform vec2 clip_size;
uniform float clip_radius_top_left;
uniform float clip_radius_top_right;
uniform float clip_radius_bottom_left;
uniform float clip_radius_bottom_right;

float gaussian(float x, float sigma) {
    const float pi = 3.141592653589793;
    return exp(-(x * x) / (2.0 * sigma * sigma)) / (sqrt(2.0 * pi) * sigma);
}

// approximates the error function, needed for the gaussian integral
vec2 erf(vec2 x) {
    vec2 s = sign(x), a = abs(x);
    x = 1.0 + (0.278393 + (0.230389 + 0.078108 * (a * a)) * a) * a;
    x *= x;
    return s - s / (x * x);
}

// return the blurred mask along the x dimension
float roundedBoxShadowX(float x, float y, float sigma, float extent, float corner, vec2 halfSize) {
    float delta = min(halfSize.y - corner - abs(y), 0.0);
    float curved = halfSize.x - corner + sqrt(max(0.0, corner * corner - delta * delta));
    vec2 edges = clamp(x + vec2(-curved, curved), -extent, extent);
    vec2 integral = 0.5 + 0.5 * erf(edges * (sqrt(0.5) / sigma));
    return integral.y - integral.x;
}

// return the mask for the shadow of a box from lower to upper
float roundedBoxShadow(vec2 lower, vec2 upper, vec2 point, float sigma, float corner_radius) {
    // Center everything to make the math easier
    vec2 center = (lower + upper) * 0.5;
    vec2 halfSize = (upper - lower) * 0.5;
    point -= center;

    // The signal is only non-zero in a limited range, so don't waste samples
    float extent = sigma * 2.0;
    float low = point.y - halfSize.y;
    float high = point.y + halfSize.y;
    float start = clamp(-extent, low, high);
    float end = clamp(extent, low, high);

    // Accumulate samples (we can get away with surprisingly few samples)
    float step = (end - start) / 4.0;
    float y = start + step * 0.5;
    float value = 0.0;
    for (int i = 0; i < 4; i++) {
        value += roundedBoxShadowX(point.x, point.y - y, sigma, extent, corner_radius, halfSize) * gaussian(y, sigma) * step;
        y += step;
    }

    // Normalize the truncated gaussian
    const float x_whole = 0.954644; // erf(2*sqrt(0.5))
    const float y_sum = 0.963166;
    return value / (x_whole * y_sum);
}

float get_dist(vec2 q, float radius);

// Carve the client's own rounded rect out of the shadow. Everything here is
// in scene coordinates: render() feeds the vertices box-normalized (0..1),
// so position + v_texcoord * size is the fragment's scene position, the same
// space as clip_* (gl_FragCoord would be y-mirrored and buffer-relative,
// which misplaced the cutout). Unlike the shared corner_alpha(), a zero
// radius still carves a square hole, and the corner that a radius belongs to
// is not swapped top to bottom.
float shadow_cutout_alpha(vec2 frag_pos) {
    vec2 relative_pos = frag_pos - clip_position;

    vec2 top_left = abs(relative_pos - clip_size) - clip_size
        + clip_radius_top_left;
    vec2 top_right = abs(relative_pos - vec2(0.0, clip_size.y)) - clip_size
        + clip_radius_top_right;
    vec2 bottom_left = abs(relative_pos - vec2(clip_size.x, 0.0)) - clip_size
        + clip_radius_bottom_left;
    vec2 bottom_right = abs(relative_pos) - clip_size + clip_radius_bottom_right;

    float dist = max(
        max(get_dist(top_left, clip_radius_top_left),
            get_dist(top_right, clip_radius_top_right)),
        max(get_dist(bottom_left, clip_radius_bottom_left),
            get_dist(bottom_right, clip_radius_bottom_right))
    );	/* The cutout must cut the shadow just *inside* the window, not at
	 * its edge: otherwise the edge pixel (where the shadow has maximum
	 * intensity, ~50% of alpha) is attenuated by anti-aliasing and a 1 px
	 * line almost without shadow remains between the window and its shadow.
	 * With the window opaque on top it is never visible, so we cut from -1
	 * (1 px inside) to 0 (the edge): the shadow is complete up to the edge. */
	return smoothstep(-1.0, 0.0, dist);
}

void main() {
    // render() passes the vertex position box-normalized: scale it back to
    // scene coordinates, which position/size/clip_* are in
    vec2 scene_pos = position + v_texcoord * size;

    float shadow_alpha = color.a * roundedBoxShadow(
            position + blur_sigma,
            position + size - blur_sigma,
            scene_pos, blur_sigma * 0.5,
            corner_radius);

    // The pass blends with (GL_ONE, GL_ONE_MINUS_SRC_ALPHA): the rgb has to
    // be premultiplied by the alpha, otherwise the shadow paints its full
    // color everywhere the quad covers and only the alpha gradient is lost.
    gl_FragColor = vec4(color.rgb * shadow_alpha, shadow_alpha)
        * shadow_cutout_alpha(scene_pos);
}
