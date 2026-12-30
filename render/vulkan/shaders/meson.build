vulkan_shaders_src = [
	'common.vert',
	'fx.vert',
	'fx_mesh.vert',
	'mesh.vert',
	'gradient.vert',
	'gradient.frag',
	'box_shadow.vert',
	'texture.frag',
	'quad.frag',
	'box_shadow.frag',
	'blur1.frag',
	'blur1_encoded.frag',
	'blur2.frag',
	'blur2_decode.frag',
	'blur_box.frag',
	'anim_fade.frag',
	'output.frag',
]

vulkan_shaders = []
foreach shader : vulkan_shaders_src
	name = shader.underscorify() + '_data'
	args = [glslang, '-V', '@INPUT@', '-o', '@OUTPUT@', '--vn', name]
	if glslang_version.version_compare('>=11.0.0')
		args += '--quiet'
	endif
	header = custom_target(
		shader + '_spv',
		output: shader + '.h',
		input: shader,
		depend_files: 'corner_alpha.glsl',
		command: args)

	vulkan_shaders += [header]
endforeach

# The fx variants: the same fragment sources, compiled with FX defined, so the
# corner math and the extra inputs exist only there. A specialization constant
# could not do this - the interface of a module is fixed when it is compiled, and
# a shader input that the pipeline's vertex input does not provide is invalid
# (VUID-VkGraphicsPipelineCreateInfo-Input-07904).
foreach shader : ['texture.frag', 'quad.frag']
	name = shader.underscorify() + '_fx_data'
	args = [glslang, '-V', '@INPUT@', '-o', '@OUTPUT@', '--vn', name, '-DFX']
	if glslang_version.version_compare('>=11.0.0')
		args += '--quiet'
	endif
	header = custom_target(
		shader + '_fx_spv',
		output: shader + '.fx.h',
		input: shader,
		depend_files: 'corner_alpha.glsl',
		command: args)

	vulkan_shaders += [header]
endforeach

# The mesh variants: the same geometry as fx.vert's triangles, with the shapes
# measured on the box the mesh came from (see corner_alpha.glsl). Compiled
# separately for the same reason the FX variants are - the interface of a module
# is fixed when it is compiled.
foreach shader : ['quad.frag', 'gradient.vert', 'gradient.frag', 'box_shadow.vert', 'texture.frag']
	name = shader.underscorify() + '_fx_mesh_data'
	args = [glslang, '-V', '@INPUT@', '-o', '@OUTPUT@', '--vn', name, '-DFX',
		'-DMESH']
	if glslang_version.version_compare('>=11.0.0')
		args += '--quiet'
	endif
	header = custom_target(
		shader + '_fx_mesh_spv',
		output: shader + '.fx_mesh.h',
		input: shader,
		depend_files: 'corner_alpha.glsl',
		command: args)

	vulkan_shaders += [header]
endforeach

# A warped texture: the same triangles as fx_mesh.vert, with the box point the
# fragment needs to measure the corners on handed over as well (see the shader).
tex_mesh_vert_args = [glslang, '-V', '@INPUT@', '-o', '@OUTPUT@',
	'--vn', 'fx_mesh_tex_vert_data', '-DTEXTURE_MESH']
if glslang_version.version_compare('>=11.0.0')
	tex_mesh_vert_args += '--quiet'
endif
vulkan_shaders += custom_target(
	'fx_mesh.vert.tex_spv',
	output: 'fx_mesh.vert.tex.h',
	input: 'fx_mesh.vert',
	command: tex_mesh_vert_args)

# The last upsample with the effects folded in: same source, one more fragment
# tail, so the chain is one pass shorter when brightness/contrast/saturation or
# noise are not neutral.
blur2_decode_effects_args = [glslang, '-V', '@INPUT@', '-o', '@OUTPUT@',
	'--vn', 'blur2_decode_frag_effects_data', '-DBLUR_EFFECTS']
if glslang_version.version_compare('>=11.0.0')
	blur2_decode_effects_args += '--quiet'
endif
wlr_files += custom_target(
	'blur2_decode.frag.effects_spv',
	output: 'blur2_decode.frag.effects.h',
	input: 'blur2_decode.frag',
	command: blur2_decode_effects_args)

# The same upsample for a pass that composites in the display space: the
# effects, and no decode at the end (see blur2_decode.frag's KEEP_DISPLAY).
blur2_effects_display_args = [glslang, '-V', '@INPUT@', '-o', '@OUTPUT@',
	'--vn', 'blur2_effects_display_frag_data', '-DBLUR_EFFECTS',
	'-DKEEP_DISPLAY']
if glslang_version.version_compare('>=11.0.0')
	blur2_effects_display_args += '--quiet'
endif
wlr_files += custom_target(
	'blur2_decode.frag.effects_display_spv',
	output: 'blur2_decode.frag.effects_display.h',
	input: 'blur2_decode.frag',
	command: blur2_effects_display_args)

wlr_files += vulkan_shaders
