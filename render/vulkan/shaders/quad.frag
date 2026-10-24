#version 450
#ifdef FX
#extension GL_GOOGLE_include_directive : require

#include "corner_alpha.glsl"
#endif

layout(location = 0) out vec4 out_color;
layout(push_constant) uniform UBO {
	layout(offset = 48) vec4 color;
} data;

#ifdef FX
layout(location = 1) flat in vec4 fx_box;
layout(location = 2) flat in vec4 fx_radii;
layout(location = 3) flat in vec4 fx_clip_box;
layout(location = 4) flat in vec4 fx_clip_radii;
#endif

void main() {
	vec4 color = data.color;

#ifdef FX
	{
		float quad_alpha = fx_corner_alpha(
			fx_box.zw - 1.0,
			fx_box.xy + 0.5,
			false,
			fx_radii.x,
			fx_radii.y,
			fx_radii.z,
			fx_radii.w
		);

		float clip_alpha = 1.0;
		if (fx_clip_box.z > 0.0 && fx_clip_box.w > 0.0) {
			clip_alpha = fx_corner_alpha(
				fx_clip_box.zw - 1.0,
				fx_clip_box.xy + 0.5,
				true,
				fx_clip_radii.x,
				fx_clip_radii.y,
				fx_clip_radii.z,
				fx_clip_radii.w
			);
		}

		color *= quad_alpha * clip_alpha;
	}
#endif

	out_color = color;
}
