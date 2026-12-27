# AGENTS.md — wlrain: the wlroots fork with effects

Fork of wlroots that implements the effects (blur, shadow, corner radius, squircle,
glow, vignette, colour filter, warp, animations) directly in the scene graph and
both renderers (GLES2 and Vulkan). See `README.md` for build and test commands and
`docs/architecture.md` for the fork's own summary.

## Base

- upstream: `master`, commit `9c05a3a16` (0.20.0-rc4-266, rebased 2026-12-27); meson version
  `0.21.0-dev` → `versioned_name` = `wlrain-0.21` (pc `wlrain-0.21`,
  `libwlrain-0.21.so`, `meson-uninstalled/wlrain-0.21-uninstalled.pc`).
  dwl links `wlrain-0.21`.
- branches: `main` = clean upstream, `cippp` = all changes.
- implementation reference: scenefx 0.5.0 (MIT), read only, outside this repository.

## What is specific to this fork

- The effects live at the **scene + renderer** level (GLES2 and Vulkan); the pass
  level entry points are public (`fx_*` lives in `include/wlr/render/pass.h` after the port moved it there).
- Public API added by the fork: `wlr_scene_blur_*`, `wlr_scene_shadow_*`,
  `wlr_scene_rect_set_corner_radii`, the types in `include/wlr/types/fx/`, and
  the animation calls in `wlr_scene.h` (`wlr_scene_node_set_animation_fade()`,
  `..._set_animation_move()`). The names started as scenefx's; compatibility is
  no longer a constraint, and additions are how an effect stays here instead of
  in the WM.
- Each effect **stops completely** at 0 (empty radii / sigma ≤ 0 / radius == 0
  or num_passes == 0) → the upstream path (`quad`/`tex_rgba`, with no extra steps).
- Non-GLES renderers (Vulkan, pixman) implement the effects as well now; the
  GLES2-first ordering only decided which renderer landed first.
- Active effects directly disable scanout; blur damage is extended by
  `blur_data_calc_size()`.

## Commit order (branch `cippp`)

1. `types/fx`: corner radius / clipped region helpers — done.
2. `scene`: corner radius for rects and buffers — done, verified.
3. `scene`: shadow nodes + `box_shadow.frag` — done.
4. `scene`: dual-Kawase blur (nodes, offscreen buffers, damage) — done.
5. `scene`: damage extended only on the sampling ring — done.
6. `OPTIMIZED_BLUR` and blur on layer surfaces — done, on both renderers.

One commit per effect, independent.

## Commands

```bash
meson setup build -Dexamples=true -Dtests=true
ninja -C build && meson test -C build
# dwl uses this build through subprojects/wlroots and rebuilds it itself:
cd ../dwl && make
```

## Porting pitfalls

- Any shader taken from scenefx: the vertex pipeline in wlroots is poorer
  (a single `common.vert`, no color attributes). A varying read in the fragment
  shader and not written in the vertex one = **link error** in GLSL ES 1.00 →
  `wlr_gles2_renderer_create()` failed completely.
- `uv_min`/`uv_max` exist because at low downscale levels the rest of the
  buffer contains old data.
- The size setters of the new nodes must invalidate the cached bounding box
  of the parent trees (otherwise the node does not make it into the render list).
