project(
	'wlrain',
	'c',
	'cpp',
	# The fork's own version; the ABI it forks is in the `-0.21` suffix below
	version: '0.3.0',
	license: 'MIT',
	meson_version: '>=1.3',
	default_options: [
		'c_std=' + (meson.version().version_compare('>=1.4.0') ? 'c23,c11' : 'c11'),
		'warning_level=2',
		'werror=true',
		'wrap_mode=nodownload',
	],
)

# The wlroots ABI this fork follows, not the fork's version: it is what makes
# a library and a `pkg-config` file that cannot be mistaken for upstream's
# `wlroots-0.21`. The SONAME is `libwlrain-0.21.so.0`, and the file keeps the
# project version, `libwlrain-0.21.so.0.3.0`.
versioned_name = 'wlrain-0.21'

little_endian = target_machine.endian() == 'little'
big_endian = target_machine.endian() == 'big'

add_project_arguments([
	'-D_POSIX_C_SOURCE=200809L',
	'-DWLR_USE_UNSTABLE',
	'-DWLR_PRIVATE=',
	'-DWLR_LITTLE_ENDIAN=@0@'.format(little_endian.to_int()),
	'-DWLR_BIG_ENDIAN=@0@'.format(big_endian.to_int()),
], language: 'c')

cc = meson.get_compiler('c')

if get_option('tracy-profiler')
	add_project_arguments('-DTRACY_ENABLE', language: 'c')
	# Tracy is third-party code and its client does not build warning-free with
	# the fork's -Werror; built-in options cannot be scoped to a subproject, so
	# relax -Werror for C++ (wlroots itself is C) in profiling builds only.
	# Must be called before dependency() configures the subproject.
	add_global_arguments('-Wno-error', language: 'cpp')
	# The Tracy client is linked into libwlroots, so a compositor only has to
	# link against wlroots: no LD_PRELOAD and no unresolved symbols at runtime.
	# The wrap pins the client to the profiler version used by the project.
	# With the default 'wrap_mode=nodownload', run `meson subprojects download
	# tracy` once (or configure with --wrap-mode=default).
	tracy_dep = dependency('tracy',
		fallback: ['tracy', 'tracy'],
		default_options: ['tracy_enable=true'],
		static: true,
		required: true)
endif

add_project_arguments(cc.get_supported_arguments([
	'-Wundef',
	'-Wlogical-op',
	'-Wmissing-include-dirs',
	'-Wold-style-definition',
	'-Wpointer-arith',
	'-Winit-self',
	'-Wstrict-prototypes',
	'-Wimplicit-fallthrough=2',
	'-Wendif-labels',
	'-Wstrict-aliasing=2',
	'-Woverflow',
	'-Wmissing-prototypes',
	'-Walloca',

	'-Wno-missing-braces',
	'-Wno-missing-field-initializers',
	'-Wno-unused-parameter',
]), language: 'c')

fs = import('fs')

# Strip relative path prefixes from the code if possible, otherwise hide them.
relative_dir = fs.relative_to(meson.current_source_dir(), meson.global_build_root()) + '/'
if cc.has_argument('-fmacro-prefix-map=/prefix/to/hide=')
	add_project_arguments(
		'-fmacro-prefix-map=@0@='.format(relative_dir),
		language: 'c',
	)
else
	add_project_arguments(
		'-D_WLR_REL_SRC_DIR="@0@"'.format(relative_dir),
		language: 'c',
	)
endif

features = {
	'drm-backend': false,
	'x11-backend': false,
	'libinput-backend': false,
	'xwayland': false,
	'gles2-renderer': false,
	'vulkan-renderer': false,
	'gbm-allocator': false,
	'udmabuf-allocator': false,
	'session': false,
	'icc-profile': false,
}
fx_enabled = get_option('fx').enabled()
if get_option('fx_scenefx_compat') and (not fx_enabled)
	error('fx_scenefx_compat=true needs fx enabled: the shim maps the effect API')
endif
# A compile-time gate for the effect code only: the public headers, the struct
# layouts and the entry points are the same in both configurations (the entry
# points become no-ops), so a compositor built once runs against either build.
# See docs/design-decisions/fx-build-option.md.
if fx_enabled
	add_project_arguments('-DWLR_HAS_FX', language: 'c')
endif

internal_features = {
	'xcb-errors': false,
	'egl': false,
	'libliftoff': false,
}
internal_config = configuration_data()

wayland_kwargs = {
	'version': '>=1.24.0',
	'fallback': 'wayland',
	'default_options': [
		'tests=false',
		'documentation=false',
	],
}
wayland_server = dependency('wayland-server',
	kwargs: wayland_kwargs,
)

drm = dependency('libdrm',
	version: '>=2.4.134',
	fallback: 'libdrm',
	default_options: [
		'auto_features=disabled',
		'tests=false',
	],
)
xkbcommon = dependency('xkbcommon',
	version: '>=1.8.0',
	fallback: 'libxkbcommon',
	default_options: [
		'enable-tools=false',
		'enable-x11=false',
		'enable-docs=false',
		'enable-xkbregistry=false',
	],
)
pixman = dependency('pixman-1',
	version: '>=0.46.0',
	fallback: 'pixman',
	default_options: ['werror=false'],
)
math = cc.find_library('m')
rt = cc.find_library('rt')

wlr_files = []
wlr_deps = [
	wayland_server,
	drm,
	xkbcommon,
	pixman,
	math,
	rt,
]

if get_option('tracy-profiler')
	# Propagated to the shared library, the internal static library and every
	# test that links either of them.
	wlr_deps += [tracy_dep]
endif

subdir('protocol')
subdir('render')

subdir('backend')
subdir('types')
subdir('util')
subdir('xcursor')
subdir('xwayland')

subdir('include')

wlr_inc = include_directories('include')

symbols_file = 'wlroots.syms'
symbols_flag = '-Wl,--version-script,@0@/@1@'.format(meson.current_source_dir(), symbols_file)
lib_wlr = library(
	versioned_name, wlr_files,
	version: meson.project_version(),
	soversion: '0',
	dependencies: wlr_deps,
	include_directories: [wlr_inc],
	install: true,
	link_args: [symbols_flag],
	link_depends: symbols_file,
)

wlr_vars = {
	# Not a feature of the base library like a renderer or a backend: it says
	# whether the effect code was compiled in (see the fx build option).
	'have_fx': fx_enabled.to_string(),
}
foreach name, have : features
	wlr_vars += { 'have_' + name.underscorify(): have.to_string() }
endforeach

wlroots = declare_dependency(
	link_with: lib_wlr,
	dependencies: wlr_deps,
	include_directories: wlr_inc,
	variables: wlr_vars,
)

meson.override_dependency(versioned_name, wlroots)

summary(features + internal_features, bool_yn: true)

if get_option('examples')
	subdir('examples')
	subdir('tinywl')
endif

if get_option('tests')
	subdir('test')
endif

pkgconfig = import('pkgconfig')
pkgconfig.generate(
	lib_wlr,
	name: versioned_name,
	description: 'wlroots 0.21 with the fork visual effects',
	subdirs: versioned_name,
	url: 'https://github.com/cippp/dwl2-wlroots',
	variables: wlr_vars,
)
