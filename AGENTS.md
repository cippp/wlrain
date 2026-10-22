# AGENTS.md — wlroots fork: the effects

Fork of wlroots that implements the effects (blur, shadow, corner radius) directly
in the scene and the GLES2 renderer. Full architecture: `../docs/architecture.md`.
Reasons for the choices: `../docs/design-decisions/`.

## Base

- upstream: `master`, commit `f9d2520f` (0.20.0-rc4+188); meson version
  `0.21.0-dev` → `versioned_name` = `wlroots-0.21` (pc `wlroots-0.21`,
  `libwlroots-0.21.so`, `meson-uninstalled/wlroots-0.21-uninstalled.pc`).
  dwl links `wlroots-0.21`.
- branches: `main` = clean upstream, `cippp` = all changes.
- implementation reference: `../scenefx-git` (scenefx 0.5.0, MIT), read-only.

## What is specific to this fork

- The effects live at the **scene + GLES renderer** level; nothing at the pass level is
  public (`fx_*` remains in the private header `include/render/gles2.h`).
- Public scenefx-compatible API: `wlr_scene_blur_*`, `wlr_scene_shadow_*`,
  `wlr_scene_rect_set_corner_radii`, the types in `include/wlr/types/fx/`.
- Each effect **stops completely** at 0 (empty radii / sigma ≤ 0 / radius == 0
  or num_passes == 0) → the upstream path (`quad`/`tex_rgba`, with no extra steps).
- Non-GLES renderers ignore the effects until parity (GLES first).
- Active effects directly disable scanout; blur damage is extended by
  `blur_data_calc_size()`.

## Commit order (branch `cippp`)

1. `types/fx`: corner radius / clipped region helpers — done.
2. `scene`: corner radius for rects and buffers — done, verified.
3. `scene`: shadow nodes + `box_shadow.frag` — done.
4. `scene`: dual-Kawase blur (nodes, offscreen buffers, damage) — done.
5. `scene`: damage extended only on the sampling ring — done.
6. `OPTIMIZED_BLUR` and blur on layer surfaces — done. Remaining: Vulkan parity.

One commit per effect, independent (see
`../docs/design-decisions/one-commit-per-effect.md`).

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
