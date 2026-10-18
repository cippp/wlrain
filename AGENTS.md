# AGENTS.md — fork wlroots: portare efecte scenefx

## Bază

- upstream: `master`, commit `08a9f9f1` (0.20.0-rc4+186); meson version
  `0.21.0-dev` → `versioned_name` = `wlroots-0.21`, deci pc `wlroots-0.21`,
  biblioteca `libwlroots-0.21.so` și `meson-uninstalled/wlroots-0.21-uninstalled.pc`
  (pkg-config îl găsește automat pentru numele `wlroots-0.21`). dwl linkuiește
  `wlroots-0.21`.
- branch-uri: `main` = upstream curat, `cippp` = toate modificările
- referință de implementare: `../scenefx-git` (scenefx 0.5.0, MIT)

## Arhitectura wlroots pe care o extindem

### Scenegraph — `types/scene/wlr_scene.c`

- tipuri de nod: doar `WLR_SCENE_NODE_TREE / RECT / BUFFER`
  (`include/wlr/types/wlr_scene.h`); restul (subsurface tree, layer shell, …)
  sunt tree-uri + buffer nodes
- fiecare setter public → `scene_node_update()` (`wlr_scene.c`) → revalidare
  vizibilitate + damage
- randarea: `wlr_scene_output_commit` → `wlr_scene_output_build_state`
  (wlr_scene.c:2370) → render list (`construct_render_list_iterator`) →
  `scene_entry_render()` (wlr_scene.c:1501):
  - `RECT` → `wlr_render_pass_add_rect` (wlr_scene.c:1538)
  - `BUFFER` → `wlr_render_pass_add_texture` (wlr_scene.c:1591)
  - noduri de efect noi vor fi tratate aici
- regiuni per nod:
  - `node->visible` = clip-ul de damage/draw per cadru (wlr_scene.c:1504)
  - `scene_node_opaque_region()` (wlr_scene.c:329) — occludare + blend mode
- direct scanout: `scene_entry_try_direct_scanout()` (wlr_scene.c:2111) — doar
  când lista are **exact un** nod BUFFER cu transform == output; orice efect
  adaugă noduri → scanout implicit dezactivat (necesar!)

### Render pipeline — `render/`, `render/gles2/`

- API public de pass: `include/wlr/render/pass.h`
  (`wlr_renderer_begin_buffer_pass`, `wlr_render_pass_submit/add_texture/add_rect`)
- vtable: `struct wlr_render_pass_impl {submit, add_texture, add_rect}`
  (`render/pass.c`) — **nu are hook-uri**; tot ce e nou trece pe lângă
- GLES (`render/gles2/`):
  - `pass.c`: `render_pass_add_rect` (:256), `render_pass_add_texture` (:167),
    `render()` (:78), `set_proj_matrix` (:127), `setup_blending` (:156)
  - `renderer.c`: linkarea programelor în `wlr_gles2_renderer_create`
    (pattern-ul `quad` :640, `tex_rgbx` :660)
  - shaderele `render/gles2/shaders/`: `common.vert`, `quad.frag`,
    `tex_rgba/rgbx/external.frag`; `shaders/meson.build` + `embed.sh`
    (od → C array → `*_src.h` include în `renderer.c`)
- offscreen/damage: damage-ul ajunge la draw ca `clip` region, nu ca stare de pass
- conversions helpers existente: `logical_to_buffer_coords`,
  `output_to_buffer_coords`, `scale_box`, `transform_output_box`
- structură internă de pass: `include/render/gles2.h` (`wlr_gles2_render_pass`)

## Mapare scenefx → fork, fișier cu fișier

| scenefx | fork | notă |
|---|---|---|
| `render/fx_renderer/fx_renderer.c` | `render/gles2/renderer.c` | NU e renderer nou — extindem `struct wlr_gles2_renderer` in-place |
| `render/fx_renderer/fx_pass.c` | `render/gles2/pass.c` | funcții noi `gles2_render_pass_add_fx_*`, interne (header privat) |
| `fx_pass.c` (offscreen) | `render/gles2/fx_offscreen.c` (nou) | addon pe `wlr_output->addons` |
| `fx_framebuffer.c` | `render/gles2/renderer.c` | deja există (`gles2_buffer_get_fbo`, :86) |
| `fx_texture.c` | `render/gles2/texture.c` | identic, nimic de făcut |
| `types/fx/{blur_data,clipped_region}.c` | `types/fx/*.c` | NOI |
| `types/scene/linked_node.c` | `types/fx/linked_node.c` | NOU |
| `render/fx_renderer/shaders/*` | `render/gles2/shaders/*` | adăugăm `corner_alpha`, `quad_round`, `box_shadow`, `blur1`, `blur2`, `blur_effects`; `tex.frag` → effects variant de `tex_rgba/rgbx/external` |
| `types/scene/wlr_scene.c` | `types/scene/wlr_scene.c` | noduri noi SHADOW / BLUR / OPTIMIZED_BLUR + hook-uri de render |

Public: scenefx instalează doar `include/scenefx/**`; fork-ul expune API-ul
compatibil scenefx prin header-ele wlroots existente (`include/wlr/types/…`),
ca portul dwl să fie mecanic (`dwl/AGENTS.md`).

## Decizii de port

1. Efectele trăiesc la nivelul **scene + renderer GLES**; dwl nu apelează
   niciodată API de pass (în scenefx tot ce e `fx_render_pass_*` e intern
   `wlr_scene.c`-ului lor) → tot ce e `fx_*` la nivel de pass rămâne în
   headerul privat `include/render/gles2.h`.
2. API public de scenă: denumiri compatibile scenefx (`wlr_scene_blur_*`,
   `wlr_scene_shadow_*`, `wlr_scene_rect_set_corner_radii`, …), tipurile
   `fx_corner_radii` / `clipped_region` / `blur_data` mută în
   `include/wlr/types/fx/`.
3. Fiecare efect se **oprește complet** la 0 (radii empty / sigma ≤ 0 /
   radius == 0 sau num_passes == 0) → codul trece pe calea upstream
   (`quad`/`tex_rgba`, fără pași extra).
4. Rendererele non-GLES (vulkan, pixman) ignoră efectele până la paritate
   (decizia de arhitectură din AGENTS.md-ul rădăcinii: GLES întâi).
5. damage pentru blur: regiunea extinsă cu `blur_data_calc_size()`; buffer-ele
   offscreen sunt per-output; efectele active dezactivează direct scanout-ul.

## Ordonare commit-uri (branch `cippp`)

1. `types/fx: add corner radius / clipped region helpers` (tipuri, fără efect)
   — **făcut**
2. `scene: corner radius for rects and buffers` (gles2 shaders + API scenă)
   — **făcut și verificat vizual** (vezi `../dwl/AGENTS.md`)
3. `scene: shadow nodes` (nod nou + `box_shadow.frag`) — neînceput
4. `scene: dual-Kawase blur` (noduri blur/optimized blur, offscreen buffers,
   damage machinery) — **în lucru**, vezi mai jos

## Portul blur-ului (commit 4) — stare și mecanism

Mecanismul e complet (offscreen buffers, pass GLES, nod de scenă, damage extins)
și verificat vizual; vezi „Stare” mai jos. Rămân opțiunile scenefx neportate
(`OPTIMIZED_BLUR`, blur pe layer surfaces, `blur_ignore_transparent`) și
paritatea Vulkan.

### Stare: blurul funcționează (verificat 2026-10-17)

**Cauza reală a „output-ului greșit” (2026-10-16) nu era randarea, ci faptul că
nodul de blur nu ajungea niciodată în render list.** `wlr_scene_blur_set_size()`
seta `width`/`height` fără să invalideze bounding box-ul cache-uit al arborilor
părinți (`scene_tree->bounding_box` + `bounding_box_valid`, folosite de
`_scene_nodes_in_box()` pentru pruning). Nodul e creat cu `0x0` (ca în scenefx,
unde dimensiunea se dă după creare), deci arborele părinte (ex. `LyrOverlay`)
rămânea cu bounding box `0x0` și `scene_nodes_in_box()` sărea peste tot
subarborele: fără intrare în render list, fără `scene_entry_render()`, fără
`wlr_gles2_render_pass_add_blur()`. Fixul (commit `scene: fix the blur node
never being rendered`) invalidează bounding box-ul în `wlr_scene_blur_set_size()`,
exact cum face upstream în `wlr_scene_rect_set_size()`.

Simptomele „medie ≈ 27, min 0, max 216” măsurate pe 2026-10-16 erau de fapt
capturi ale unui ecran acoperit complet de clientul de test (alacritty, fundal
închis uniform) — nu ale blurului. Curățarea buffer-elor offscreen cu `glClear`
a fost încercată ca fix și apoi scoasă: nu era necesară (fiecare pas de blur
scrie integral regiunea de damage, iar desenul final citește doar din `clip`).

Alte două bug-uri au ieșit la iveală la testarea unui nod care **nu** acoperă tot
output-ul (cazul real al ferestrelor) — ambele reparate:

1. **maparea texturii de blur** (`render/gles2/pass.c`): desenul final folosea
   `dst_box`-ul nodului, deci textura de blur a întregului buffer ajungea
   comprimată în dreptunghiul nodului (`src_box` = buffer întreg → `dst_box` =
   nod). Acum `src_box`/`dst_box` sunt amândouă buffer-ul întreg (ca în scenefx
   `fx_render_pass_add_blur`), iar limitarea la nod o face `clip` = regiunea de
   render. Ca să rămână corecte razele, `wlr_gles2_fx_options` are acum
   `clip_box`: cutia față de care se calculează razele (și „scissor”-ul din
   shader), diferită de cutia desenată.
2. **occludarea de către un rect cu regiune decupată**
   (`types/scene/wlr_scene.c`): `scene_node_opaque_region()` scădea colțurile
   rotunjite, dar nu și `clipped_region`, așa că `round_border`-ul lui dwl
   (care desenează doar inelul de bordură) era considerat opac pe toată
   suprafața ferestrei și ascundea nodul de blur de sub el (regiunea vizibilă
   rămânea doar cele 4 pătrate de colț: 4 × 12² = 576 px). scenefx scade
   `clipped_region` în același loc; acum și fork-ul.

Măsurători după fixuri (sesiune nested, `WLR_RENDERER=gles2`, 1280x720,
`blur_data` = 3 pass-uri / radius 5; media, deviația standard și energia HF
`mean|p(x+1)-p(x)|` pe crop central):

| scenariu | fără blur | cu blur |
|---|---|---|
| nod fullscreen, tapet tablă de șah 8px | medie 127.5, std 127.50, HF 31.13 | medie 127.6, std 0.48, HF 0.25 |
| nod fullscreen, tapet fotografie | medie 44.4, std 43.69, HF 5.69 | medie 44.4, std 26.18, HF 0.39 |
| nod 600×400 la (200,150), rază 30 (fără client) | blur absent | blur exact în dreptunghiul nodului, colțuri rotunjite |
| fereastră `foot` translucidă (`alpha=0.6`) peste tablă de șah | medie 72.0, std 51.00 | medie 72.0, std 0.00 |

Deci: luminozitatea medie se păstrează exact, iar energia de înaltă frecvență
scade de ~14×; blurul iese din nod exact pe aria nodului (nimic în afara lui) și
se vede prin fereastra translucidă. Direct scanout nu mai e eligibil când un nod
de blur e în scenă (lista de randare nu mai are un singur nod `BUFFER`). Metoda de
test reproductibilă: `../tools/nested-test.sh` (`NO_TERM=1` pentru măsurători fără
client, `TERM_CMD=foot` + `alpha` în `foot.ini` pentru testul cu fereastră
translucidă) + `PIL`/`ImageStat` pe captura `grim`.

### Damage-ul extins pentru blur (implementat 2026-10-17)

Al patrulea pas din listă: un nod de blur citește pixelii din jurul cutiei pe
care o desenează, deci conținut care se schimbă *lângă* el (sau în spatele lui,
cu damage care nu ajunge la nod) îi schimbă output-ul, chiar dacă damage-ul nu
atinge niciodată nodul. Înainte, damage-ul era doar intersectat cu
`node->visible`, deci nodul își continua să deseneze output-ul vechi.

Reparat în `wlr_scene_output_build_state()`:

- `scene_output_extend_blur_damage()` (nou): pentru fiecare nod `BLUR` vizibil
  din render list, dacă `damage` extins cu `blur_data_calc_size(&blur_data)`
  (calculat după `strength`-ul nodului, ca în scenefx) atinge `node->visible`,
  regiunea de intersecție se adaugă în `render_data.damage` **și** în
  `state->damage` (backend-ul trebuie să știe); se sare peste tot când damage-ul
  acoperă deja tot buffer-ul;
- pixeli citiți de blurul re-randat dar care nu s-au schimbat se strâng în
  `blur_padding_region` (intersecția extinsă încă o dată cu `sample_size`, minus
  damage-ul de render), se salvează înainte de render cu
  `wlr_gles2_render_pass_save_region()` și se pun la loc după (peste blurul
  re-randat) cu `..._restore_region()` — așa doar zona de damage se schimbă
  vizibil. Al doilea buffer per output e `saved_pixels_buffer` (fără alpha).

Verificat pe 1280×720, `WLR_RENDERER=gles2`, dwl nested, wallpaper tablă de șah
8 px, două ferestre `foot`: master animat alb/negru (0.4 s) la stânga și un
client static translucid (`alpha=0.6`) în stack la dreapta. Nodul de blur al
ferestrei din stânga e vizibil prin ea și își ia sampling-ul din fereastra
vecină; `sample = blur_data_calc_size()` = 80 px (3 pass-uri, radius 5), damage-ul
vecinului `[1,1 703,715]` se extinde la x=783, deci nodul (1..702) e re-randat pe
ultimii ~78 px. Capturi `grim` la 0.3 s (14 cadre), medii pe benzi de 40×300 la
y 300..600:

| bandă | x | rol | rezultat |
|---|---|---|---|
| `master` | 200..500 | departe de vecin | 72.00 constant |
| `padding` | 560..620 | re-randată, apoi restaurată | 72.00 constant |
| `changed` | 660..700 | în raza de sampling | 65.87 (vecin negru) / 78.01 (alb) |
| `neighbour` | 706..800 | fereastra care pulsează | 36 / 230 |

| variantă | `changed` | corr(`changed`, `neighbour`) | `padding` |
|---|---|---|---|
| fără extinderea damage-ului (`ce0cb11e`) | 67.98 / 78.01, în blocuri — stale, se actualizează doar la re-randarea completă a buffer-ului | 0.000 | 72.00 |
| extindere + save/restore (`f7d15b98`) | 65.87 / 78.01, exact câte un cadru | 1.000 | 72.00 |
| extindere fără save/restore | 65.87 / 78.01 | 1.000 | 70.86 (banda re-randată pierde 1.14 niveluri) |

Falloff (|alb − negru| la y=400, x 640..700, din 5 în 5 px):
`0 0 0 0 2 2 4 6 10 14 20 26 33` — zero în afara distanței de sampling, creștere
monotonă spre marginea vecinului. Geometria reproduce calculul: damage
`[1,1 703,715]` → extins cu 80 → intersectat cu nodul `[1..702]` → `[626..702]`.

Nodul de blur stă în spatele ferestrei, deci efectul se vede doar prin fereastra
translucidă; clienții opaci (alacritty 0.17) își ascund complet blurul — aceeași
semantică ca scenefx. Pentru măsurători, fereastra de lângă nod trebuie să fie
translucidă și să stea lângă conținutul animat.

#### Extinderea e condiționată pe inelul de sampling (2026-10-18)

Primele rânduri de mai sus descriau extinderea făcută pentru *orice* damage care
atingea `node->visible`. Așa, un damage care cădea exclusiv în INTERIORUL
nodului (cursorul care clipește, tastarea — conținut desenat **peste** nod, care
nu schimbă nimic din ce citește blurul) re-randa nodul întreg și trecea prin
salvarea/restaurarea benzii de padding la fiecare eveniment mic. Scenefx sare
complet peste compensare pentru nodurile cu `should_only_blur_bottom_layer` (în
practică: ferestrele lui tiling) — de acolo consumul de GPU timp liber măsurat
1% (scenefx) vs ~2% (fork-ul nostru).

Se verifică acum doar **inelul**: `expand(node.visible, sample_size)` minus
nodul. Damage-ul din inel înseamnă că vecinătatea s-a schimbat → blurul trebuie
refăcut; damage-ul doar din interior înseamnă conținut desenat deasupra → nodul
nu e atins. Testul și expansiunea folosesc damage-ul cadrului în forma lui
inițială (`original_damage`), ca în scenefx, ca extinderea unui nod să nu
declanșeze nodurile următoare.

Verificat nested (14 cadre, client animat lângă o fereastră translucidă
statică): reacția la vecin se păstrează identic — `19 → 13 → 8 → 5 → 3 → 0`
niveluri pe ~40 px de la marginea nodului, `corr(reacție, vecin) = 1.000`, iar
în banda dintotdeauna în afara re-randării (x 794..854) diferența e `0.00` în
toate cadrele. Prețul asumat: un fundal animat de sub o fereastră translucidă
intră în blur doar la următorul damage care atinge inelul sau la damage total —
aceeași clasă de întârziere o acceptă și scenefx. Consumul de GPU timp liber se
măsoară pe hardware (diferența față de scenefx de mai sus e ipoteza care a
produs regula, nu încă o măsurătoare a ei).

### Lista de lucru (1-4 făcute și verificate, 5 rămasă)

1. *(făcut și verificat: vezi „Stare”)* **buffere offscreen per output** —
   `render/gles2/fx_offscreen.c` (nou), addon pe `wlr_output->addons`:
   `effects_buffer` + `effects_buffer_swapped` (ping-pong) și
   `saved_pixels_buffer` (pentru damage-ul extins, fără alpha; nu există
   `optimized_*` — alea țin de `OPTIMIZED_BLUR` + transparency mask,
   neportate), create la dimensiunea output-ului cu
   `output->allocator` (referință: scenefx `fx_offscreen_buffers.c`,
   `fx_pass.c:fx_render_pass_init_offscreen_buffers`).
   Accesul e prin `wlr_gles2_fx_buffers_try_get(output, w, h)` (lookup prin
   addon), iar FBO-ul vine din `gles2_buffer_get_fbo()` — nu e nevoie de
   bookkeeping-ul de framebuffer din scenefx (`fx_framebuffer.c`).
2. *(făcut și verificat: vezi „Stare”)* **pass-ul GLES
   `wlr_gles2_render_pass_add_blur()`** în
   `render/gles2/pass.c` — mecanismul din scenefx `get_main_buffer_blur`: se ia
   un texture din buffer-ul curent al pass-ului, apoi `num_passes` pași `blur1`
   (downscale, ping-pong între `effects_buffer` și `_swapped`) urmați de
   `num_passes` pași `blur2` (upscale), opțional un pas `blur_effects`, apoi
   textura rezultată se desenează în pass-ul principal cu `corners` +
   `clipped_region`. Se sare complet când `is_scene_blur_enabled()` e fals
   (`radius == 0` sau `num_passes == 0`) — cerința „0 dezactivează efectul”.
3. *(făcut pentru `BLUR`; `OPTIMIZED_BLUR` + `linked_node` lipsesc)* **API de
   scenă** în `types/scene/wlr_scene.c` și `include/wlr/types/wlr_scene.h`:
   tipul de nod `WLR_SCENE_NODE_BLUR`,
   `wlr_scene_blur_create/set_size/set_corner_radii/set_clipped_region/
   set_alpha/set_strength`, `wlr_scene_set_blur_data()`.
4. *(făcut și verificat: vezi „Damage-ul extins” mai jos)* **damage** —
   `scene_output` extinde damage-ul cu `blur_data_calc_size()` pentru nodurile
   de blur vizibile și ține `blur_padding_region` (referință:
   `apply_blur_region()`, `should_blur_node_extend_damage()` din scenefx
   `types/scene/wlr_scene.c`). Nodul se desenează doar în
   `damage ∩ node->visible`, deci fără pasul ăsta un blur care se schimbă fără
   ca zona lui să intre în damage-ul produs de altcineva poate rămâne desenat
   pe bucăți (sau deloc). Costul la efecte oprite: zero, nodurile inexistente
   nu produc damage.
5. **dwl** — nodul de blur per client există (coborât sub suprafață, cu
   `wlr_scene_blur_set_size`/`set_corner_radius` la fiecare `resizeclient`),
   plus `blur` / `blur_data` în `config.def.h`; sonda temporară de test a fost
   scoasă. Rămân opțiunile din scenefx (`blur_radius`, `blur_num_passes`,
   `blur_xray`, `blur_ignore_transparent`) și nodul de blur pentru layer
   surfaces de deasupra.

### De reținut

- shaderele de blur folosesc `common.vert` ca atare (nu au nevoie de
  `corner_alpha`), deci se linkuiesc cu `link_program`, nu `link_fx_program`.
- `uv_min`/`uv_max` din shadere există pentru că la nivelele mici de downscale
  restul buffer-ului conține date vechi; se calculează din
  `ceilf(tex_size / (1 << level))`.
- `blur_data_apply_strength()` e folosit la fade-uri; cu `strength == 1`
  întoarce datele neschimbate.

### Capcane găsite la portare

- `quad_round.frag` citea `varying vec4 v_color`, dar `common.vert` din wlroots
  (spre deosebire de cel din scenefx, care are uniform `color` și îl scrie în
  varying) nu are niciun color varying. Un varying citit în shader-ul de
  fragment și nescris în cel de vertex = **link error** în GLSL ES 1.00, iar
  `wlr_gles2_renderer_create()` eșua complet — deci nici un dwl cu efectele
  „oprite” nu mai pornea. Shader-ele rotunjite folosesc acum `uniform vec4
  color`, ca `quad.frag`.
- Atenție la orice shader preluat din scenefx: pipeline-ul de vertex din
  wlroots e mai sărac (un singur `common.vert`, fără atribute de culoare).

## Comenzi

```bash
meson setup build -Dexamples=true -Dtests=true
ninja -C build && meson test -C build
# dwl folosește acest build prin subprojects/wlroots și îl rebuild-uiește singur:
cd ../dwl && make
```

detalii complete în AGENTS.md din rădăcina proiectului (`docs/references.md`
pentru sursele de referință).
