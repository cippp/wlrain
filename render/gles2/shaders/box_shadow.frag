// Writeup: https://madebyevan.com/shaders/fast-rounded-rectangle-shadows/

#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif

varying vec2 v_texcoord;
// The box-space point this fragment came from, when the shadow is drawn through
// a mesh (a window that wobbles casts a shadow that wobbles with it)
varying vec2 v_uv;
uniform bool mesh_space;

uniform vec4 color;
uniform vec2 position;
uniform vec2 size;
uniform float blur_sigma;
uniform float glow_range;
uniform float glow_power;
// One radius per corner, like the rect, the buffer and the blur nodes: a window
// can have a single rounded corner, and its shadow has to follow the same one
uniform float radius_top_left;
uniform float radius_top_right;
uniform float radius_bottom_left;
uniform float radius_bottom_right;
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

// The arc of one corner, `delta` inside the corner band, for the superellipse
// the window's mask is (`squircle`, 2 is a circle). The shadow's silhouette has
// to bend where the window bends: a circle here leaves the diagonal's corner
// outside the mask, the window cuts the shadow along its own edge there, and the
// corner reads as a straight cut at 45 degrees. `n = 2` keeps the circle exactly
// — the same expression as before, not the general one evaluated there
float cornerArc(float corner, float delta, float n) {
    if (corner <= 0.0 || n <= 2.0) {
        return sqrt(max(0.0, corner * corner - delta * delta));
    }
    float t = clamp(abs(delta) / corner, 0.0, 1.0);
    return corner * pow(max(0.0, 1.0 - pow(t, n)), 1.0 / n);
}

// How far the box reaches along x at height y: the straight edge, grown by the
// arc of that side's corner once y is inside the corner band. y is the height
// of the sample row, so its sign says which row of corners it belongs to.
float roundedBoxShadowCurve(float y, float half_size_x, float half_size_y,
        float corner, float n) {
    float delta = min(half_size_y - corner - abs(y), 0.0);
    return half_size_x - corner + cornerArc(corner, delta, n);
}

// return the blurred mask along the x dimension
float roundedBoxShadowX(float x, float y, float sigma, float extent,
        vec2 halfSize, vec4 corners, float n) {
    // y < 0 is above the centre (scene coordinates grow downwards)
    vec2 side = y < 0.0
        ? vec2(corners.x, corners.y)   /* top left, top right */
        : vec2(corners.z, corners.w);  /* bottom left, bottom right */
    float left = roundedBoxShadowCurve(y, halfSize.x, halfSize.y, side.x, n);
    float right = roundedBoxShadowCurve(y, halfSize.x, halfSize.y, side.y, n);
    vec2 edges = clamp(vec2(x - left, x + right), -extent, extent);
    vec2 integral = 0.5 + 0.5 * erf(edges * (sqrt(0.5) / sigma));
    return integral.y - integral.x;
}

// return the mask for the shadow of a box from lower to upper
float roundedBoxShadow(vec2 lower, vec2 upper, vec2 point, float sigma,
        vec4 corners, float n) {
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
        // The row is at height point.y - y, and its own corner decides how far
        // the box reaches on each side there
        value += roundedBoxShadowX(point.x, point.y - y, sigma, extent,
            halfSize, corners, n) * gaussian(y, sigma) * step;
        y += step;
    }

    // Normalize the truncated gaussian
    const float x_whole = 0.954644; // erf(2*sqrt(0.5))
    const float y_sum = 0.963166;
    return value / (x_whole * y_sum);
}

// The corner's shape, as in corner_alpha.frag: 2 (the default) is a circle.
uniform float squircle;
float get_dist(vec2 q, float radius, float exponent);

// Signed distance to the rounded rect [lower, upper]: negative inside, positive
// outside, and the same corner shape and squircle as the cutout below. The glow
// ring needs the distance itself, not the shadow's integrated coverage.
float roundedBoxSDF(vec2 lower, vec2 upper, vec2 point, vec4 corners, float n) {
    vec2 size = upper - lower;
    vec2 relative_pos = point - lower;
    vec2 top_left = abs(relative_pos - size) - size + corners.x;
    vec2 top_right = abs(relative_pos - vec2(0.0, size.y)) - size + corners.y;
    vec2 bottom_left = abs(relative_pos - vec2(size.x, 0.0)) - size + corners.z;
    vec2 bottom_right = abs(relative_pos) - size + corners.w;
    return max(
        max(get_dist(top_left, corners.x, n), get_dist(top_right, corners.y, n)),
        max(get_dist(bottom_left, corners.z, n), get_dist(bottom_right, corners.w, n))
    );
}

// Carve the client's own rounded rect out of the shadow. Everything here is
// in scene coordinates: render() feeds the vertices box-normalized (0..1),
// so position + v_texcoord * size is the fragment's scene position, the same
// space as clip_* (gl_FragCoord would be y-mirrored and buffer-relative,
// which misplaced the cutout). Unlike the shared corner_alpha(), a zero
// radius still carves a square hole, and the corner that a radius belongs to
// is not swapped top to bottom.
// The cutout takes the scene's exponent, like the silhouette above it: the hole
// that is cut is the window's own mask, and a circle cut out of a squircle's
// shadow would leave a rim of shadow inside the window's corner.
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
        max(get_dist(top_left, clip_radius_top_left, squircle),
            get_dist(top_right, clip_radius_top_right, squircle)),
        max(get_dist(bottom_left, clip_radius_bottom_left, squircle),
            get_dist(bottom_right, clip_radius_bottom_right, squircle))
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
    // scene coordinates, which position/size/clip_* are in. The pass' projection
    // mirrors each box in x (it is what the texture shaders want), so x has to
    // be flipped back: with v_texcoord.x alone, a corner radius landed on the
    // mirror-image corner and the cutout carved the window out mirrored.
    // A mesh's uv is not projected, so it needs no flip: it is the box-space
    // point the triangle came from, and the silhouette follows the shape.
    vec2 scene_pos = mesh_space ? position + v_uv * size : position
        + vec2(size.x * (1.0 - v_texcoord.x), size.y * v_texcoord.y);

    vec4 radii = vec4(radius_top_left, radius_top_right,
        radius_bottom_left, radius_bottom_right);
    float shadow_alpha;
    if (glow_range > 0.0 && glow_power > 0.0) {
        // A glow ring: strongest at the window's edge, gone glow_range px out.
        // The node is the window grown by glow_range, so the silhouette sits
        // glow_range in from the node's edge, exactly like the shadow's box.
        float d = roundedBoxSDF(position + glow_range,
            position + size - glow_range, scene_pos, radii, squircle);
        float t = clamp(1.0 - d / glow_range, 0.0, 1.0);
        shadow_alpha = color.a * pow(t, glow_power);
    } else {
        shadow_alpha = color.a * roundedBoxShadow(
            position + blur_sigma,
            position + size - blur_sigma,
            scene_pos, blur_sigma * 0.5, radii, squircle);
    }

    // The pass blends with (GL_ONE, GL_ONE_MINUS_SRC_ALPHA): the rgb has to
    // be premultiplied by the alpha, otherwise the shadow paints its full
    // color everywhere the quad covers and only the alpha gradient is lost.
    gl_FragColor = vec4(color.rgb * shadow_alpha, shadow_alpha)
        * shadow_cutout_alpha(scene_pos);
}
