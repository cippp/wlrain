# AGENTS.md — fork wlroots: efectele

Fork de wlroots care implementează efectele (blur, shadow, corner radius) direct
în scenă și renderer-ul GLES2. Arhitectura completă: `../docs/architecture.md`.
Motivele alegerilor: `../docs/design-decisions/`.

## Bază

- upstream: `master`, commit `08a9f9f1` (0.20.0-rc4+186); meson version
  `0.21.0-dev` → `versioned_name` = `wlroots-0.21` (pc `wlroots-0.21`,
  `libwlroots-0.21.so`, `meson-uninstalled/wlroots-0.21-uninstalled.pc`).
  dwl linkuiește `wlroots-0.21`.
- branch-uri: `main` = upstream curat, `cippp` = toate modificările.
- referință de implementare: `../scenefx-git` (scenefx 0.5.0, MIT), read-only.

## Ce e specific acestui fork

- Efectele trăiesc la nivelul **scene + renderer GLES**; nimic la nivel de pass nu
  e public (`fx_*` rămâne în headerul privat `include/render/gles2.h`).
- API public compatibil scenefx: `wlr_scene_blur_*`, `wlr_scene_shadow_*`,
  `wlr_scene_rect_set_corner_radii`, tipurile din `include/wlr/types/fx/`.
- Fiecare efect se **oprește complet** la 0 (radii empty / sigma ≤ 0 / radius == 0
  sau num_passes == 0) → calea upstream (`quad`/`tex_rgba`, fără pași extra).
- Rendererele non-GLES ignoră efectele până la paritate (GLES întâi).
- Efectele active dezactivează direct scanout-ul; damage-ul de blur se extinde cu
  `blur_data_calc_size()`.

## Ordine commit-uri (branch `cippp`)

1. `types/fx`: corner radius / clipped region helpers — făcut.
2. `scene`: corner radius pentru rects și buffers — făcut, verificat.
3. `scene`: shadow nodes + `box_shadow.frag` — făcut.
4. `scene`: dual-Kawase blur (noduri, offscreen buffers, damage) — făcut.
5. `scene`: damage extins doar pe inelul de sampling — făcut.
6. Rămân: `OPTIMIZED_BLUR`, blur pe layer surfaces, paritatea Vulkan.

Un commit per efect, independent (vezi
`../docs/design-decisions/one-commit-per-effect.md`).

## Comenzi

```bash
meson setup build -Dexamples=true -Dtests=true
ninja -C build && meson test -C build
# dwl folosește acest build prin subprojects/wlroots și îl rebuild-uiește singur:
cd ../dwl && make
```

## Capcane la portare

- Orice shader preluat din scenefx: pipeline-ul de vertex din wlroots e mai sărac
  (un singur `common.vert`, fără atribute de culoare). Un varying citit în shader-ul
  de fragment și nescris în cel de vertex = **link error** în GLSL ES 1.00 →
  `wlr_gles2_renderer_create()` eșua complet.
- `uv_min`/`uv_max` există pentru că la nivelele mici de downscale restul
  buffer-ului conține date vechi.
- Setter-ii de dimensiune ai nodurilor noi trebuie să invalideze bounding box-ul
  cache-uit al arborilor părinți (altfel nodul nu ajunge în render list).
