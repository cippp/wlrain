# Used to test internal symbols
lib_wlr_internal = static_library(
	versioned_name + '-internal',
	objects: lib_wlr.extract_all_objects(recursive: false),
	dependencies: wlr_deps,
	include_directories: [wlr_inc],
	install: false,
)

test(
	'box',
	executable('test-box', 'test_box.c', dependencies: wlroots),
)

# The GLES2 programs compiled and linked by the real GL implementation, on a
# headless backend with llvmpipe: no DRM node, so it runs in CI. Not tagged
# gpu on purpose — it is the shader link check, not a pixel test.
if features.get('gles2-renderer')
	test(
		'shader_programs',
		executable(
			'test-shader-programs',
			'test_shader_programs.c',
			dependencies: wlroots,
		),
	)

	# Synchronous GL debug output costs Mesa's worker thread; off by default,
	# on when WLR_GL_DEBUG=1. Device-free: software GL by default.
	test(
		'gl_debug',
		executable(
			'test-gl-debug',
			'test_gl_debug.c',
			'render_fixture.c',
			link_with: lib_wlr_internal,
			dependencies: wlr_deps,
			include_directories: wlr_inc,
		),
	)
endif

if features.get('vulkan-renderer')
	test(
		'vulkan_stage_buffer',
		executable(
			'test-vulkan-stage-buffer',
			'test_vulkan_stage_buffer.c',
			link_with: lib_wlr_internal,
			dependencies: wlr_deps,
			include_directories: wlr_inc,
		),
	)
endif

# The warp's springs: a model with no renderer, stepped with the clock the test
# passes it. Pure arithmetic, no scene.
test(
	'warp',
	executable(
		'test-warp',
		'test_warp.c',
		link_with: lib_wlr_internal,
		dependencies: wlr_deps,
		include_directories: wlr_inc,
	),
)

# The spring behind the box animation: pure arithmetic, stepped with the
# intervals the test passes it. No scene, no renderer.
test(
	'spring',
	executable(
		'test-spring',
		'test_spring.c',
		link_with: lib_wlr_internal,
		dependencies: wlr_deps,
		include_directories: wlr_inc,
	),
)

# The rectangle a shadow may skip: the interior of the client's rounded rect,
# which the shader cuts out. Pure arithmetic, no renderer.
test(
	'fx_shadow',
	executable(
		'test-fx-shadow',
		'test_fx_shadow.c',
		link_with: lib_wlr_internal,
		dependencies: wlr_deps,
		include_directories: wlr_inc,
	),
)

# A window's decoration as one object: the border, the shadow and the blur
# placed and sized together, read back from the nodes the decoration built.
test(
	'scene_decoration',
	executable(
		'test-scene-decoration',
		'test_scene_decoration.c',
		link_with: lib_wlr_internal,
		dependencies: wlr_deps,
		include_directories: wlr_inc,
	),
)

test(
	'scene',
	executable(
		'test-scene',
		'test_scene.c',
		link_with: lib_wlr_internal,
		dependencies: wlr_deps,
		include_directories: wlr_inc,
	),
)

#
# The tests tagged 'gpu' build a renderer on the fixture, which needs an EGL
# device: CI runs `--no-suite gpu` (a hosted runner has no DRM node) and they
# run here. Everything else is device-free.

# What a frame asks to be re-rendered: read from the scene's own output state,
# which the pixel tests cannot see (they damage everything first).
test(
	'damage',
	executable(
		'test-damage',
		'test_damage.c',
		'render_fixture.c',
		dependencies: wlroots,
		include_directories: wlr_inc,
	),
	suite: 'gpu',
)

# The direct scanout decision: no pixels, but the same render data and render
# list entry the frame builds (types/wlr_scene.h).
test(
	'scanout',
	executable(
		'test-scanout',
		'test_scanout.c',
		'render_fixture.c',
		link_with: lib_wlr_internal,
		dependencies: wlr_deps,
		include_directories: wlr_inc,
	),
)

# Tests of the effect code itself: not registered when it is built out
# (-Dfx=disabled), because there is nothing to run them against. The tests
# that only go through the scene and the pass interface stay in both
# configurations.
if fx_enabled

test(
	'fx',
	executable(
		'test-fx',
		'test_fx.c',
		link_with: lib_wlr_internal,
		dependencies: wlr_deps,
		include_directories: wlr_inc,
	),
)

test(
	'abi',
	executable(
		'test-abi',
		'abi.c',
		dependencies: wlr_deps,
		include_directories: wlr_inc,
		c_args: '-DABI_PROBE_HEADER=<wlr/types/wlr_scene.h>',
	),
	# Offsets from the upstream headers: an inserted field fails, an appended
	# one does not. Regenerate after a rebase (see abi.c).
	args: files('abi-expected.txt'),
)

# The box shadow's corner radii, measured on a rendered frame: one radius per
# corner, because a window can have a single rounded corner. Needs the shadow
# path (a build without the effects draws nothing for the node).
test(
	'scene_shadow',
	executable(
		'test-scene-shadow',
		'test_scene_shadow.c',
		'render_fixture.c',
		dependencies: wlroots,
		include_directories: wlr_inc,
	),
	suite: 'gpu',
)

# A rect filled with a gradient, measured on the frame: the ends and the middle
# of a linear one, a hard step, the radial center, and the rounded path. Both
# renderers draw gradients through separate code (GLES2 in the quad programs,
# Vulkan in a pipeline of its own), and they disagree about which way y counts,
# so the assertions are in scene coordinates and run on both.
# A built-in fade drawn by the scene, measured on the frame at four progress
# values. GLES2 runs a compiled program for it, Vulkan multiplies a sampled copy
# of the node's box, and the two have to produce the same picture — before the
# Vulkan pass existed, the fade simply was not drawn there and the first frame
# of this test was the node itself.
test(
	'animation',
	executable(
		'test-animation',
		'test_animation.c',
		'render_fixture.c',
		dependencies: wlroots,
		include_directories: wlr_inc,
	),
	suite: 'gpu',
)

test(
	'gradient',
	executable(
		'test-gradient',
		'test_gradient.c',
		'render_fixture.c',
		dependencies: wlroots,
		include_directories: wlr_inc,
	),
	suite: 'gpu',
)

# ext-background-effect-v1 as a client sees it: eight cases over a socketpair, no
# compositor and no renderer (docs/plan-umbrella.md F2b and F3 — the last one puts
# the surface in a scene and watches the node the scene creates). It needs
# the generated client header and its own copy of the interface code — the way
# examples/ does it — and it cannot be built with the effects out, because the
# protocol is not generated then.
if fx_enabled
	wayland_client_dep = dependency('wayland-client', required: false,
		disabler: true)
	test(
		'ext_background_effect',
		executable(
			'test-ext-background-effect',
			[
				'test_ext_background_effect.c',
				protocols_code['ext-background-effect-v1'],
				protocols_client_header['ext-background-effect-v1'],
			],
			dependencies: [wlroots, wayland_client_dep],
		),
	)
endif

# The compatibility shim's only justification (scenefx-compat-shim.md): a
# consumer written for scenefx, built through the shim's headers. A rename of a
# canonical symbol that the shim does not follow fails this at compile time.
if get_option('fx_scenefx_compat')
	test(
		'scenefx_compat',
		executable(
			'test-scenefx-compat',
			'scenefx_compat.c',
			dependencies: wlroots,
		),
	)
endif

test(
	'fx_effect',
	executable(
		'test-fx-effect',
		'test_fx_effect.c',
		'render_fixture.c',
		# The extents and damage of an animated node are internal symbols
		link_with: lib_wlr_internal,
		dependencies: wlr_deps,
		include_directories: wlr_inc,
	),
)

test(
	'effects',
	executable(
		'test-effects',
		'test_effects.c',
		'render_fixture.c',
		dependencies: wlroots,
		include_directories: wlr_inc,
	),
)

test(
	'render_pixels',
	executable(
		'test-render-pixels',
		'test_render_pixels.c',
		'render_fixture.c',
		dependencies: wlroots,
	),
	suite: 'gpu',
)

# The effects' error paths, made to happen through the renderers' test-only
# hooks (render/fx_failures.h) instead of waiting for driver trouble.
test(
	'fx_failures',
	executable(
		'test-fx-failures',
		'test_fx_failures.c',
		'render_fixture.c',
		link_with: lib_wlr_internal,
		dependencies: wlr_deps,
		include_directories: wlr_inc,
		c_args: features.get('vulkan-renderer') ? '-DWLR_TEST_HAVE_VULKAN' : [],
	),
	suite: 'gpu',
)

# A frame drawn with the damage the compositor asked for, compared with a full
# render of the same state: what a partial render leaves behind (a node moved in
# small steps over a blurred backdrop).
test(
	'partial_frame',
	executable(
		'test-partial-frame',
		'test_partial_frame.c',
		'render_fixture.c',
		dependencies: wlroots,
	),
	suite: ['property', 'gpu'],
)

# Properties of the effects rather than golden images: they hold across Mesa and
# across the effect parameters, and say how far off a failure is. `meson test
# --suite property` runs only these.
# Reference values for the color primaries math, from umbrielfx's tests/color.c:
# no renderer, so a wrong constant cannot hide behind a Mesa version.
test(
	'color',
	executable(
		'test-color',
		'test_color.c',
		link_with: lib_wlr_internal,
		dependencies: wlr_deps,
		include_directories: wlr_inc,
	),
	suite: 'property',
)

# Not a `test`: it prints whether the blur chain's result depends on the region
# it is run over, and the numbers are the point (see the file's header).
executable(
	'test-blur-region-probe',
	'test_blur_region.c',
	'render_fixture.c',
	dependencies: wlroots,
)

blur_properties_exe = executable(
	'test-blur-properties',
	'test_blur_properties.c',
	'render_fixture.c',
	dependencies: wlroots,
)
test('blur_properties', blur_properties_exe, suite: ['property', 'gpu'])
test(
	'blur_properties_vulkan',
	blur_properties_exe,
	suite: 'gpu',
	env: ['WLR_TEST_RENDERER=vulkan'],
)

endif

# Not a `test`: renderer create/destroy cycles with descriptor counting, from
# umbrielfx's tests/renderer.c. It needs a DRM render node and an EGL, so it is
# built and run by hand: build/test/test-renderer-fds /dev/dri/renderD128
#
executable(
	'test-renderer-fds',
	'test_renderer_fds.c',
	link_with: lib_wlr_internal,
	dependencies: wlr_deps,
	include_directories: wlr_inc,
)

# Frame pacing of a surface two scenes draw, from umbrielfx's
# tests/capture_pacing.c: membership, suspended outputs and cursor damage on a
# rotated output, without a renderer.
test(
	'capture_pacing',
	executable(
		'test-capture-pacing',
		'test_capture_pacing.c',
		dependencies: wlroots,
	),
	suite: 'property',
)

test(
	'xdg_positioner',
	executable(
		'test-xdg-positioner',
		'test_xdg_positioner.c',
		link_with: lib_wlr_internal,
		dependencies: wlr_deps,
		include_directories: wlr_inc,
	),
)

benchmark(
	'scene',
	executable('bench-scene', 'bench_scene.c', dependencies: wlroots),
	timeout: 30,
)

benchmark(
	'render-pass',
	executable('bench-render-pass', 'bench_render_pass.c', dependencies: wlroots),
	timeout: 30,
)

# The effects at a fractional output scale. The corner radii and the shadow's
# sigma reach the render pass in output buffer pixels, but the nodes are in the
# scene's coordinates; the test renders the same scene at 1.0 and at 1.25 and
# samples the two frames at the same place, so what it asserts is that the
# effect does not change shape with the scale. It runs on both renderers, which
# is the parity case: the second entry asks for Vulkan and skips itself (77) on
# a build or a machine without it.
fx_scale_exe = executable(
	'test-fx-scale',
	'test_fx_scale.c',
	'render_fixture.c',
	dependencies: wlroots,
	include_directories: wlr_inc,
)

test('fx_scale', fx_scale_exe, suite: 'gpu')

test(
	'fx_scale_vulkan',
	fx_scale_exe,
	suite: 'gpu',
	env: ['WLR_TEST_RENDERER=vulkan'],
)

# The corner's shape: a circle (the default) or a superellipse, set on the
# scene. Both renderers draw it, so the case runs twice; the Vulkan entry skips
# itself (77) where that renderer is not there.
squircle_exe = executable(
	'test-squircle',
	'test_squircle.c',
	'render_fixture.c',
	dependencies: wlroots,
	include_directories: wlr_inc,
)

test('squircle', squircle_exe, suite: 'gpu')

test(
	'squircle_vulkan',
	squircle_exe,
	suite: 'gpu',
	env: ['WLR_TEST_RENDERER=vulkan'],
)

# A rect darkened towards the edges of its box: the "over the whole screen"
# effect a compositor draws as one fullscreen node. Both renderers, and the
# Vulkan entry skips itself (77) where that renderer is not there.
# A texture drawn as a triangle list instead of its box's quad: the mesh a
# warp's patch is. Both renderers draw it, so the case runs twice.
mesh_exe = executable(
	'test-mesh',
	'test_mesh.c',
	'render_fixture.c',
	dependencies: wlroots,
	include_directories: wlr_inc,
)

test('mesh', mesh_exe, suite: 'gpu')

test(
	'mesh_vulkan',
	mesh_exe,
	suite: 'gpu',
	env: ['WLR_TEST_RENDERER=vulkan'],
)

# The scene's half of the warp: a buffer drawn through the model, deformed by a
# drag and back on its box once the springs settle
warp_scene_exe = executable(
	'test-warp-scene',
	'test_warp_scene.c',
	'render_fixture.c',
	dependencies: wlroots,
	include_directories: wlr_inc,
)

test('warp_scene', warp_scene_exe, suite: 'gpu')

test(
	'warp_scene_vulkan',
	warp_scene_exe,
	suite: 'gpu',
	env: ['WLR_TEST_RENDERER=vulkan'],
)

# The walk's half: a whole tree bound to one model, the state that hands back
# the nodes that left, and the unbind that renders the scene as it was
warp_tree_exe = executable(
	'test-warp-tree',
	'test_warp_tree.c',
	'render_fixture.c',
	dependencies: wlroots,
	include_directories: wlr_inc,
)

test('warp_tree', warp_tree_exe, suite: 'gpu')

test(
	'warp_tree_vulkan',
	warp_tree_exe,
	suite: 'gpu',
	env: ['WLR_TEST_RENDERER=vulkan'],
)

# The rects' half: a window's frame is a rounded rect with the window cut out of
# it, and it is drawn through the same model as the window, so the two keep the
# same seam while the window moves
warp_rect_exe = executable(
	'test-warp-rect',
	'test_warp_rect.c',
	'render_fixture.c',
	dependencies: wlroots,
	include_directories: wlr_inc,
)

test('warp_rect', warp_rect_exe, suite: 'gpu')

# ...and the damage: a compositor draws only what the scene reported, so a warped
# rect whose paint reaches past its damage leaves the deformation of an older
# frame on the screen
warp_damage_exe = executable(
	'test-warp-damage',
	'test_warp_damage.c',
	'render_fixture.c',
	dependencies: wlroots,
	include_directories: wlr_inc,
)

test('warp_damage', warp_damage_exe, suite: 'gpu')

vignette_exe = executable(
	'test-vignette',
	'test_vignette.c',
	'render_fixture.c',
	dependencies: wlroots,
	include_directories: wlr_inc,
)

test('vignette', vignette_exe, suite: 'gpu')

test(
	'vignette_vulkan',
	vignette_exe,
	suite: 'gpu',
	env: ['WLR_TEST_RENDERER=vulkan'],
)

grain_exe = executable(
	'test-grain',
	'test_grain.c',
	'render_fixture.c',
	dependencies: wlroots,
	include_directories: wlr_inc,
)

test('grain', grain_exe, suite: 'gpu')

test(
	'grain_vulkan',
	grain_exe,
	suite: 'gpu',
	env: ['WLR_TEST_RENDERER=vulkan'],
)

# A texture's colour bent before it is blended: saturation, brightness and
# contrast, with all three at 1 as the identity. Both renderers, and the Vulkan
# entry skips itself (77) where that renderer is not there.
color_filter_exe = executable(
	'test-color-filter',
	'test_color_filter.c',
	'render_fixture.c',
	dependencies: wlroots,
	include_directories: wlr_inc,
)

test('color_filter', color_filter_exe, suite: 'gpu')

test(
	'color_filter_vulkan',
	color_filter_exe,
	suite: 'gpu',
	env: ['WLR_TEST_RENDERER=vulkan'],
)
