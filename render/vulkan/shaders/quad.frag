#version 450
#ifdef FX
#extension GL_GOOGLE_include_directive : require

#include "corner_alpha.glsl"
#endif

layout(location = 0) out vec4 out_color;
layout(push_constant) uniform UBO {
	layout(offset = 48) vec4 color;
	// Film grain: 0 (the default) is off and leaves the colour alone. It sits
	// where the texture push constant block has spare room (offsets 64..112).
	layout(offset = 64) float grain;
} data;

#ifdef FX
layout(location = 1) flat in vec4 fx_box;
layout(location = 2) flat in vec4 fx_radii;
layout(location = 3) flat in vec4 fx_clip_box;
layout(location = 4) flat in vec4 fx_clip_radii;
// The corner's shape (.x, 2 = a circle), then the vignette's strength, the
// distance it starts at and the one it is at full strength on (.yzw), both in
// fractions of the box's half-size from its centre
layout(location = 5) flat in vec4 fx_params;
#endif

#ifdef MESH
// The mesh's own uv: 0..1 of the rounded box, the point of the undeformed box
// this triangle's vertex came from
layout(location = 0) in vec2 uv;
#endif

float grain_amount(vec2 p) {
	vec3 p3 = fract(vec3(p.xyx) * 1689.1984);
	p3 += dot(p3, p3.yzx + 33.33);
	float hash = fract((p3.x + p3.y) * p3.z);
	return (mod(hash, 1.0) - 0.5) * data.grain;
}

void main() {
	vec4 color = data.color;

#ifdef FX
	{
#ifdef MESH
		// The triangles carry the box-space point they came from in their uv: the
		// corners, the cutout and the vignette are measured on the box as it was,
		// not in the framebuffer the deformed triangles land in (the GLES2 mesh
		// path's `mesh_space`)
		vec2 frag_pos = fx_box.xy + uv * fx_box.zw;
#else
		vec2 frag_pos = gl_FragCoord.xy;
#endif
		float quad_alpha = fx_corner_alpha(
			fx_box.zw - 1.0,
			fx_box.xy + 0.5,
			frag_pos,
			false,
			fx_radii.x,
			fx_radii.y,
			fx_radii.z,
			fx_radii.w,
			fx_params.x
		);

		float clip_alpha = 1.0;
		if (fx_clip_box.z > 0.0 && fx_clip_box.w > 0.0) {
			clip_alpha = fx_corner_alpha(
				fx_clip_box.zw - 1.0,
				fx_clip_box.xy + 0.5,
				frag_pos,
				true,
				fx_clip_radii.x,
				fx_clip_radii.y,
				fx_clip_radii.z,
				fx_clip_radii.w,
				fx_params.x
			);
		}

		color *= quad_alpha * clip_alpha;

		// The vignette: 0 at the centre, 1 in the middle of an edge, and a
		// falloff that does not rise (outer <= inner) is a hard edge
		if (fx_params.y > 0.0) {
			vec2 half_size = max(fx_box.zw * 0.5, vec2(1.0));
			vec2 q = (frag_pos - (fx_box.xy + half_size)) / half_size;
			float t = fx_params.z < fx_params.w
				? smoothstep(fx_params.z, fx_params.w, length(q))
				: step(fx_params.z, length(q));
			color *= fx_params.y * t;
		}

		// The grain is premultiplied like the colour it is added to, and
		// masked by the corner/clip alpha.
		if (data.grain > 0.0) {
			color.rgb += grain_amount(frag_pos) * color.a;
		}
	}
#endif

	out_color = color;
}
