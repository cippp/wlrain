check = find_program('./check.sh', native: true)
check_concat = find_program('./check_concat.sh', native: true)
embed = find_program('./embed.sh', native: true)

shaders = [
	'common.vert',
	'tex_mesh.vert',
	'quad.frag',
	'quad_round.frag',
	'tex_rgba.frag',
	'tex_rgbx.frag',
	'tex_external.frag',
	'corner_alpha.frag',
	'gradient.frag',
	'tex_round_rgba.frag',
	'tex_round_rgbx.frag',
	'blur1.frag',
	'blur2.frag',
	'blur2_effects.frag',
	'blur_box.frag',
	'box_shadow.vert',
	'box_shadow.frag',
]

# The two rect shaders are compiled together with their helper sources, so they
# are checked below as the concatenation the renderer builds (link_fx_program),
# not as fragments on their own.
concat_checked = ['quad.frag', 'quad_round.frag']

foreach name : shaders
	if not (name in concat_checked)
		custom_target(
			'gles2-' + name,
			input: name,
			output: name + '_check',
			command: [check, glslang, '@INPUT@'],
			capture: true,
			build_by_default: true,
		)
	endif

	output = name.underscorify() + '_src.h'
	var = name.underscorify() + '_src'
	wlr_files += custom_target(
		output,
		command: [embed, var],
		input: name,
		output: output,
		feed: true,
		capture: true,
	)
endforeach

# The two rect shaders are compiled together with their helper sources, so what
# is checked is the concatenation the renderer builds (link_fx_program), not the
# fragment alone: gradient.frag provides the gradient_fill() the shaders read
# when it defines GRADIENT_FILL, and corner_alpha.frag the function
# quad_round.frag calls. Each shader has a solid and a gradient program, and all
# four concatenations are checked.
quad_shaders = {
	'quad': ['quad.frag'],
	'quad_gradient': ['gradient.frag', 'quad.frag'],
	'quad_round': ['corner_alpha.frag', 'quad_round.frag'],
	'quad_round_gradient': ['corner_alpha.frag', 'gradient.frag', 'quad_round.frag'],
}
foreach name, sources : quad_shaders
	custom_target(
		'gles2-' + name + '-concat-check',
		input: sources,
		output: name + '_concat_check',
		command: [check_concat, '@OUTPUT@', glslang, '@INPUT@'],
		capture: false,
		build_by_default: true,
	)
endforeach
