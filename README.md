# wlrain

**wlrain** is a fork of [wlroots](https://gitlab.freedesktop.org/wlroots/wlroots)
0.21. It adds optional visual effects to the scene graph and to both renderers
(GLES2 and Vulkan): blur, shadow, corner radius, squircle, glow, vignette,
colour filter, warp and scene animations. It has no scenefx dependency.

The headers stay under `wlr/` and the API is wlroots' own, with additions. The
library and its pkg-config name are the fork's own, so a build cannot mistake
it for upstream: `libwlrain-0.21.so.0` (file `libwlrain-0.21.so.0.3.0`),
pkg-config `wlrain-0.21`, headers installed under `wlrain-0.21/wlr/`. A
compositor asks pkg-config for `wlrain-0.21`.

## Branches and patches

- `main` — clean upstream.
- `cippp` — the work branch. One commit per effect, each independent, so each
  can be reverted alone and the fork stays comparable with upstream.
- `git format-patch main..cippp` exports the series. The fork is rebased onto
  upstream, so commit hashes are not stable identifiers; pin a branch, a tag or
  the patch series.
- Each effect is off at `0` (`blur_passes = 0`, `shadow = 0`,
  `corner_radius = 0`; animations are off by default). With all effects off,
  the render path takes no extra pass and behaves like upstream.

## Build and test

Dependencies are wlroots' own. Install the development packages for: meson,
ninja, wayland (>= 1.24), wayland-protocols, libdrm, libxkbcommon (>= 1.8),
pixman (>= 0.46), libinput, libudev, libseat, libdisplay-info, libliftoff,
hwdata, lcms2, EGL/GLESv2, the Vulkan loader with glslang, and libxcb for
XWayland support.

```sh
meson setup build -Dexamples=true -Dtests=true
ninja -C build
meson test -C build
```

Tests that create a renderer are tagged `gpu`; on a machine without a device
run `meson test -C build --suite wlroots --no-suite gpu`. To install:

```sh
sudo ninja -C build install
```

Another tree can also build against the uninstalled files of a wlrain build
directory:

```sh
PKG_CONFIG_PATH=$PWD/wlrain/build/meson-uninstalled \
	meson setup ../wet-wm/build ../wet-wm
```

Used by [`wet-wm`](https://github.com/cippp/wet-wm) and
[`dwl-wlrain`](https://github.com/cippp/dwl-wlrain).

## Vibe coding

This is a **vibe coding** project: most of the code and documentation were
written with [DeepSeek](https://www.deepseek.com) in
[Freebuff](https://freebuff.com), after many discussions with
[Lumo](https://lumo.proton.me), and with ideas and shaders from
[scenefx](https://github.com/wlrfx/scenefx). The human maintainer set the
direction and tested the result; correctness rests on the test suites, pixel
checks and benchmarks, not on the authorship.

## Licence

MIT; upstream copyrights are preserved, and scenefx- and Compiz/Wayfire-derived
parts are noted in the source. See [`LICENSE`](LICENSE). Upstream's contributing
guide is [CONTRIBUTING.md](https://gitlab.freedesktop.org/wlroots/wlroots/-/blob/master/CONTRIBUTING.md).
