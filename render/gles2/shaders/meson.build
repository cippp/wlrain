check = find_program('./check.sh', native: true)
embed = find_program('./embed.sh', native: true)

shaders = [
	'common.vert',
	'quad.frag',
	'tex_rgba.frag',
	'tex_rgbx.frag',
	'tex_external.frag',
	'corner_alpha.frag',
	'quad_round.frag',
	'tex_round_rgba.frag',
	'tex_round_rgbx.frag',
	'blur1.frag',
	'blur2.frag',
	'blur2_effects.frag',
	'box_shadow.vert',
	'box_shadow.frag',
]

foreach name : shaders
	custom_target(
		'gles2-' + name,
		input: name,
		output: name + '_check',
		command: [check, glslang, '@INPUT@'],
		capture: true,
		build_by_default: true,
	)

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
