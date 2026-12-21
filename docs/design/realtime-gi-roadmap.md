# Roadmap: switchable real-time GI

Derived from `realtime-gi.md` (2026-12-18).

## Findings on the current code

- Direct coupling: ~16 calls to `GetProbeManager()` / `GetLightmapManager()` (editor `main_window`, `properties_panel`, `world_settings_panel`, `engine`, `engine_commands`, `probe_volume`, `render_world_data`, `scene_binding`, `render_context`). This is the surface `IGIBaker` has to absorb.
- `ddgi_*` uniforms: 13 occurrences in `scene_binding.cpp`, 33 in `lit.frag`. This is the surface of `GIParams` / `GI_Evaluate`.
- Hi-Z: present in `SSRManager` **and** `OcclusionCullingManager` (38 occurrences). The shared service of phase 1 had to settle it: one Hi-Z for SSR, SSGI, RC and culling, or two (culling has its own constraints: current-frame depth, no colour pyramid).
- The existing rendering tests (`tests/rendering/`) do not compare images: the "mean diff < 1/255" criterion of phase 0 required building the comparison tooling first.
- The working tree holds a lot of uncommitted renderer WIP (`lit.frag`, `renderer.cpp`, `render_pass.hpp`, shaders). The phase 0 refactor touches the same files: do it once that WIP has settled, or expect conflicts.

## Phase -1: prerequisites (DONE 2026-12-18)

1. WIP in `lit.frag` / `renderer.cpp`: not stabilised here, to be reviewed before 0.3 (the harness detects drifts, not their origin).
2. **Image harness**: `scripts/gi_baseline.py` (`capture` / `check` / `selfcheck` / `list`). Matrix: Sponza × {OpenGL, Vulkan} × {forward+, deferred} × 4 views, plus `sponza_baked` (`--baked` option) and, from phase 1, `sponza_ssr` (screen-space reflections on). References live in `~/shard_gi_baselines/<tag>` (or `$SHARD_GI_BASELINE_DIR`), outside the repo, with a `meta.json` (commit, number of modified files). The `main` reference was captured on the WIP of 2026-12-18. Default limit: mean < 1/255.
   - Measurement noise: two identical runs are pixel-identical (mean ≤ 0.001) on the 8 cells covered by `selfcheck`.
   - `compare_frames.py` now picks the MSYS2 toolchain read from `CMakeCache.txt` (ucrt64) instead of a hardcoded mingw64.
3. **Baked scene**: `example_project/resources/lightmaps/` is empty in a checkout (Git LFS). `scripts/gi_baked_project.py setup` + `bake` build a scratch project outside the repo (junctions to the heavy folders, real copies of `data/`, the world, the probes and the lightmaps) and bake Sponza in it (128 samples, 32 texels/m, 3 bounces, ≈ 25 min in Debug, 9000 frames). The checkout is not touched. The baked scene differs from the scene without a lightmap (mean 7/255 on the atrium view): the lightmaps are active.
4. Shared Hi-Z: **decided, yes** (see phase 1).
5. **Vulkan audit** (RTX 5060, Debug, 900 warm-up frames, 640×360):

| Comparison | Sponza | Baked Sponza |
|---|---|---|
| GL vs VK, mean (out of 255) | 0.11 to 0.17 | 0.10 to 0.16 |
| GL vs VK, p99 | 1 | 1 to 2 |
| VK forward+ vs VK deferred, mean | 0.03 to 0.04 | 0.02 to 0.04 |
| Path tracer GL vs VK, bias | ≈ 0 | not measured |
| Vulkan validation | no engine error | same |

   **No GL/VK gap to fix** on these views, baked lightmaps and probes included. Limits of the audit: Sponza loads **baked** probes (896 probes), live DDGI is not shown to be active; only the 4 views of `reference_views.json` are tested; the validation-layer noise comes from the loader (Epic Online Services layer), not from the engine.
6. **Official plugins not loaded**: `advanced-inputs`, `landscape`, `particles` and `post-processing` are built in release while `build/` is debug ("build fingerprint mismatch"). The reference images are therefore made without them. It is stable from run to run. To include post-processing, rebuild the plugins in debug.

Output: references outside the repo, `capture` / `check` commands that say OK / KO.

Usage:

```
python scripts/gi_baseline.py check --baked     # compares the current render to the "main" reference
python scripts/gi_baseline.py capture --tag x --baked --force
```

(Run with the toolchain on the PATH: `export PATH="/c/msys64/ucrt64/bin:$PATH"` under Git Bash.)

## Phase 0: refactor with no visual change (DONE 2026-12-18)

Exit criterion: Sponza and baked Sponza identical to the reference (< 1/255), forward+ / deferred, GL / VK, existing tests green. `gi_baseline.py check --baked`: mean difference 0.000 over 32 images after each increment; `ShardTests` 1394 tests green; `Determinism.*` green.

| # | Increment | Status |
|---|---|---|
| 0.1 | `GIProvider`, `GICapabilities`, `GIRegistry`, tests (`features/gi/`, `tests/rendering/gi_registry_tests.cpp`) | **done** |
| 0.2 | `GIParams`: migration of the `ddgi_*` uniforms out of `scene_binding.cpp` | **done**: `GIParams` / `GIVolumeParams` carry `ddgi_enabled`, `gi_disableLightmap` and the volumes (bindless handles, SSBO 14+, grid); `DDGIProvider::Bind` fills them, `ApplyGIParams` (`gi_params.cpp`) writes them; `scene_binding.cpp` has no DDGI code left. The shader uniform names do not change. Identical image (0.000), 1395 tests |
| 0.3 | `gi.glsl`, `GISurface`, `GIResult`, `GI_Evaluate` replaces the GI block of `ShadeSurface` | **done**, pixel-identical. Deviation from the plan: no `SHARD_GI_MODEL_xxx` permutations; the model acts through `ddgi_enabled` and `gi_disableLightmap` (no extra permutation, no async-compile risk). Permutations arrive with the first model whose resources differ (SSGI) |
| 0.4 | Off / Baked / DDGI providers (`gi_builtin_models.cpp`), `auto` = DDGI | **done** (see the deviation below): providers declare what the shader reads (`GIUsage`), `DDGIProvider` fills `GIParams`, and the renderer turns off live probe tracing when the model does not read the probes (`ProbeManager::SetLiveTracing`); the scene, baked data and bakes keep working. Deviation from the plan: the managers' `Sync` / `Update` are still called by `renderer.cpp` (they are also the bake services, which must work under Off); `Deactivate` therefore frees no VRAM, only the GPU time of the live trace |
| 0.5 | `IGIBaker`: `GetGIBaker(kind)`, lightmap / probe adapters | **done**: main_window, properties, world settings, console, `probe_volume`, `render_world_data` migrated. Still direct: the callback wiring in `engine.cpp` and `scene_binding.cpp` (probe state). Real lightmap bake verified on cornell |
| 0.6 | `RenderWorldData::gi`, serialisation (absent = `auto`) | **done**, 7 tests |
| 0.7 | World Settings > Global Illumination panel, console | **done**: combo (unsupported models greyed out), lightmap state, generated settings, stats; `gi.model [id\|auto\|list]`, `gi.settings [json]`, `gi.status`. "GI only" = the existing "indirect" debug view (`viewMode 7`), no new view until a model has data to show. Bake / Delete stay in the Lightmaps section (the baker works whatever the model). `gi.settings` stores and saves the JSON; no provider reads it yet (the first will be SSGI) |
| 0.8 | Async compile of the variants, leak-free switch | **not applicable for now** (no permutations). The switch is hot (`UpdateGIModel`), verified on the baked scene: `off` (mean gap 23/255), `baked` (2.8/255), `ddgi` (identical) |

Vulkan: the `baked` and `off` models, forced, pass GL/VK parity on the baked scene (mean 0.10-0.18 for `baked`, 0.00-0.09 for `off`, out of 255).

Left (outside the exit criterion): "leak-free switch" test (needs an RHI), settings read by the providers, VRAM freed by `Deactivate`.

## Phase 1: shared Hi-Z + colour pyramid (DONE 2026-12-18)

Exit criterion: SSR unchanged (image harness), culling unchanged, tests green. Result: `gi_baseline.py check --tag phase1 --baked` passes with a mean gap of 0.000 on every cell after both increments; `ShardTests` 1395 green; `Determinism|Headless|Replay` 21/21 green; no compiler warning.

What was built (`features/screenspace/screen_space_service.{hpp,cpp}`, shaders in `shaders/compute/screenspace/`):

- `ScreenSpaceService`, owned by the `Renderer` (`GetScreenSpaceService()`), initialised before SSR and the culling. It owns the compute pipelines and builds the chains; the *owner of a chain* is whoever builds it.
- `HiZPyramid` (R32F mip chain) with a `HiZMode`: `Farthest` (occlusion culling: never culls what could be visible) or `Closest` (SSR, and the future SSGI / RC march: a ray in front of a cell cannot hit inside it). One reduce shader handles both modes (`uClosest`), one init shader handles single- and multisampled depth.
- `ColorPyramid` (RGBA16F, bright texels weighted down) with its bindless handle.
- Which Hi-Z is valid when (the point flagged in the plan): the service keeps **one chain per depth buffer**, nothing is shared across different depths. `MainHiZ()` / `MainColor()` are the main view's chains, built by SSR in `SSRPass` (after the prepass and the forward pass, `Closest` mode, from the SSAO prepass depth). The culling keeps one `Farthest` chain per pass (`PassState::hiz`), built in phase 2 of the two-phase culling from the previous depth. The two never overwrite each other. SSGI / RC will read `MainHiZ()` after `SSRPass`, or build their own chain if they need another depth.
- `SSRManager` and `OcclusionCullingManager` no longer carry Hi-Z shaders or pipelines; `TransmissionManager` loads the shared colour shaders (its own pyramid logic is unchanged).
- The 4 SSR shaders and the 3 culling Hi-Z shaders were deleted (their content moved, unchanged apart from the mode switch).

Test tooling added for this phase:

- Console: `render.ssr [on|off] [maxRoughness <v>] [intensity <v>] [maxDistance <v>]`.
- Harness cell `sponza_ssr` (SSR on, roughness 1), in a scratch project where SSR is allowed (`python scripts/gi_baked_project.py setup --ssr`; the example project has SSR off and the "low" quality preset forbids it). It is a real test: it differs from the plain scene by a mean 2.96/255, and is repeatable (selfcheck 0.000). Skip it with `--no-ssr`. The reference `phase1` was captured **before** the extraction, so `check --tag phase1` is exactly the before/after comparison.
- Culling: with the culling on, the migrated build is pixel-identical to the pre-migration reference. `check --tag phase1 --only sponza --command "render.occlusion off"` passes (worst mean 0.011/255, 0.02% of the pixels above 8 levels in the gallery view): culling off differs very slightly from culling on, which was already the case before the migration (not investigated).

Left: the transmission pyramid could move onto `ColorPyramid`; no unit test of the service itself (it needs an RHI); the Hi-Z build is not yet a render-graph resource (`graphAccesses`), it is dispatched from the passes that need it, which is enough until a second consumer reads `MainHiZ()` (SSGI, phase 2).

## Phase 2: SSGI (DONE 2026-12-18, v1 ; REMOVED 2026-12-21, replaced by the radiance cascades of phase 3)

> The model, its shaders (`shaders/compute/ssgi`), `render.ssgi.feedback` and the deferred-alpha "diffuse source" are gone. The Hi-Z, the colour pyramid and `ScreenSpaceService` stay (SSR, occlusion culling). A world that asked for `ssgi`, or that kept its settings, opens with `rc` and its defaults (`ParseGISettings`). The subsurface blur (`SubsurfaceBlurManager`, `shaders/sss`) reads the deferred G-buffer and never depended on the SSGI : untouched. The history below is kept as it was.

`gi.model ssgi` (editor: World Settings > Global Illumination > "Screen-space GI"). Plan items and what was done:

| # | Item | Status |
|---|---|---|
| 1 | Half-resolution trace in the Hi-Z, 1 cosine ray per texel, reads the previous frame's colour pyramid | **done** (`ssgi_trace.comp`). The pass runs after the prepass and before the forward pass, so the colour pyramid it reads is the previous frame's scene colour (the same ordering as SSR), reprojected to this frame's hit point with the previous camera. The Hi-Z march moved into `shaders/common/hiz_march.glsl`, shared with SSR (SSR is pixel-identical) |
| 2 | Temporal accumulation, history invalidation | **done** (`ssgi_temporal.comp`): camera reprojection, history rejected by depth (3 %), clamped to the 3x3 neighbourhood of this frame's samples, ~10 frames of history. Invalidated on model switch, resize, quality change, inactive pass. **Deviation:** the velocity buffer is not used (`needsVelocity` stays false) : moving objects leave a short trail |
| 3 | A-trous, bilateral depth + normal upsample | **done** (`ssgi_atrous.comp`, 1 to 3 passes by quality; `ssgi_upsample.comp`). The prepass depth and normals are not multisampled, so no MSAA-specific upsample was needed |
| 4 | Confidence < 1 off-screen / invalid history → IBL fallback; transparent → confidence 0 | **done, inside the model** instead of through `GIResult::diffuseConfidence`: the texture holds (light x weight, weight), `GI_Evaluate` adds the sky (`IBL_Diffuse`) times `1 - weight`. A ray that leaves the screen, ends beyond `maxDistance`, ends in the sky or hits a back face is a miss. `isTransparent` surfaces get the sky alone. A history that was rejected simply restarts from this frame's samples |
| 5 | Low → Ultra qualities, debug view | **done**: `quality` low / medium / high / ultra (trace at 1/4, 1/2, 1/2, 1/1 of the screen; 24 / 40 / 64 / 96 steps; 1 / 2 / 3 / 3 filter passes), `intensity`, `maxDistance`, `thickness`. They are the model's `gi.settings` (the editor generates the UI), now read by the provider (`SSGISettings`). Console: `gi.settings quality=low` (key=value, the console strips double quotes), `gi.timings` (needs `render.gpu_timers true`). No debug view of its own : the existing "indirect" view shows what the model gives |
| 6 | Validation | see below |

Design choices worth knowing:

- **No shader permutation.** The model acts through `ssgi_enabled` / `ssgiHandle` / `ssgiIntensity` (`GIParams`, `ApplyGIParams`), like `ddgi_enabled`: the forward+ / deferred / MSAA variant matrix does not grow, and every other model's picture is unchanged. The first model that really needs different shader resources will bring the permutations.
- The model **replaces** the lightmaps and the probes (`GIUsage{false, false}`): stacking it on top of DDGI / baked is phase 4.
- `ScreenSpaceService::PrepareMainHiZ` / `PrepareMainColor` build the main view's chains once per frame, so SSR and SSGI share them (the service's `BeginFrame` resets them).
- New files: `features/gi/ssgi_manager.{hpp,cpp}`, `shaders/compute/ssgi/*.comp`, `tests/rendering/ssgi_tests.cpp` (9 tests: settings parsing / clamping / round trip, quality ladder, provider registration, capabilities, no screen data without a result). The settings reach the provider through `EnvironmentProxy::giSettings`.
- When `render.lighting_terms` is not `all`, the pass is skipped and the last full frame's result is kept (like SSR), which is what the path-tracer comparison relies on.

Validation (Sponza, 640x360 unless noted, RTX 5060, Debug build):

- **GPU time of the pass** (OpenGL, 1280x720, atrium view): low 0.28 ms, medium 0.45 ms, high 0.61 ms, ultra 2.14 ms. At high: pyramids 0.09, trace 0.18, temporal 0.02, filter 0.27, upsample 0.05. VRAM at 1280x720 is reported in the editor panel.
- **Against the path tracer** (`compare_frames.py reference`, atrium + gallery views, 128 spp, 4 bounces, 300 warm-up frames; block error, bias in stops, raster brighter is positive): whole picture 86 % (SSGI) vs 204 % (auto = baked probes), indirect diffuse term 297 % vs 772 %, bias +1.3 vs +3.1 stops. SSGI is closer than the default here, but **it is not close**: the floor is too bright and the walls and curtains too dark (the screen only knows what it shows, the rest is the sky), and a red haze builds up under the gallery (the ambient colour and the specular of what the rays hit are re-bounced : the double counting listed in "Cross-cutting"). **The Cornell box could not be compared**: its world has no camera and `raytrace.render` needs one.
- **GL vs Vulkan** with the model on, mean gap over 255: forward+ 0.03 to 0.34, deferred 0.004 to 0.10. **Forward+ vs deferred** (Vulkan): 0.002 to 0.025. No engine Vulkan validation message.
- **Repeatability**: `gi_baseline.py selfcheck --only sponza_ssgi` passes on the 16 cells (worst mean 0.000).
- **Nothing else moved**: `check --tag phase1 --baked` (default model, baked scene, SSR scene) passes at 0.000 after the SSR march refactor and the new pass; `ShardTests` 1404 green.
- References: tag `phase2` (all cells, `sponza_ssgi` included).

Left, in order of what hurts most: (1) the double counting of the ambient colour and the specular in what the rays read, (2) off-screen rays are lit by the sky instead of staying unknown, which leaks light into closed rooms, (3) no velocity reprojection, (4) no Cornell comparison, (5) `GIStats::gpuMs` is not filled (use `gi.timings`), (6) the model has no editor-side debug view.

## Phase 2b: world fallback for SSGI (2026-12-19)

Surveyed implementations (HDRP, Lumen, UE4 SSGI, Godot SSIL, Brixelizer GI): none repairs the screen's blind spots by guessing, they all ask another source (probes, sky, a world representation). None documents removing the specular or the ambient from the colour the rays read, so the double counting is an accepted approximation.

Implemented: the `fallback` setting of the ssgi model (`world` | `sky`, default `world`). With `world`, the provider also binds the probe volumes and keeps the lightmaps and the live probe tracing on (`GIUsage{true, true}`), and `gi.glsl` blends the screen's light with `GI_EvaluateWorld` (the old non-SSGI path, now a function) by the share of rays that found something. Where the world has no lightmap or volume it keeps the sky behaviour. `ssgi_worldFallback` is the new uniform. `sky` mode is unchanged (39.1 % against 39.0 % before).

Measurement (Linux, RTX 4090, Release, no plugins, Sponza, 4 views, 128 spp, 4 bounces, error against the path tracer):

| Model | `indirectIntensity` 10 (the world as shipped) | gain 1 |
|---|---|---|
| `ssgi`, fallback `world` | 203 % | **22.4 %** (indirect diffuse 45.8 %) |
| `ddgi` | 231 % | 23.1 % (indirect diffuse 47.5 %) |
| `ssgi`, fallback `sky` | 39 % | 39 % (indirect diffuse 116.8 %) |
| `off` | 71 % | |

The 3.3 stops of excess with the shipped world are not a bug: `sponza.world` sets `indirectIntensity` to 10 on the probe volume (and 7 on the lightmaps), log2(10) = 3.3, an art-direction gain the path tracer does not have. The measurements at gain 1 come from a scratch project with the gain at 1 and the probes re-baked. The fallback follows the world's gain, like the `auto` model does. The gallery view stays far off for every model (about 104 % for `world`): not specific to SSGI.

Scratch projects for the harness must be a real copy of `resources/` (`cp -r`, 2.8 GB) : with symlinked resources the world loses its skybox and `probes.bake` finds no meshes ("the world has no geometry to trace against").

### The gallery view (2026-12-19)

With the gain at 1 the gallery view stays the worst one (about 104-127 % error for every model, `ddgi` included). Findings:

- The picture is almost entirely in shadow: the sun only lights the curtains. The `direct` term is tiny in absolute terms (reference mean 0.0002, raster 0.0011, about 0.1 % of the sun) but it is 10 % of the light of the view, and the raster carries a faint copy of the whole scene there that the reference does not. Not found yet. Checked and ruled out: the shadow biases explain part of it (normalBias 2 / depthBias 0.75 / slope 1 to 0.1 / 0.05 / 0.2 take the `direct` error from 450 % to 283 %, the world's values are art direction, not changed), TAA ghosting does not (direct unchanged with TAA off), the lights (the world has a single sun), `TerminatorSoften`, translucency and the shadow function have no floor.
- TAA does ghost the other terms: `compare_frames.py reference` now sends `render.taa off` (unless a `--command` sets it), because a term captured 9 to 36 frames after `all` held 39 % to 2 % of the whole picture. With TAA off the lantern bulbs show up in the raster `emission` term (values up to 376, a few pixels) while the path tracer has none: the emission error of the sky and gallery views is that, not the GI. Numbers measured before this change (39 %, 22 %...) had TAA on.
- The probes give an orange cast in the shadowed corridor (curtain bounce spread by the volume), the reference is blue-grey.

### The orange cast (2026-12-19)

Measured on indirect_diffuse (mean colour x 1000, gain 1, TAA off), gallery view: reference (2.5, 1.43, 1.54), probes / `ssgi` world (3.5 to 3.8, 1.4 to 1.6, 1.2 to 1.35) : red about 1.5x, blue about 0.85x, green right. The foreground pillar (a face in shadow, blue-grey in the reference, (1.2, 1.2, 1.6)) comes out (6.6, 2.0, 1.1) : 5x too red.

- Not the bounce feedback of the probes: with `indirectIntensity` 0 (first bounce only) the pillar is still (7.0, 1.8, 0.8). Not the sun: with the sun at 0 the probes are still 1.65x too red. Not the path tracer's bounce count: 4 or 16 bounces give the same reference. Not `ssgi`: `ddgi` alone gives the same cast. Not the ambient colour (0 in the world).
- Probe resolution is a large part of the pillar. The example volume is 8x14x8 probes over 40x24x24 m (about 5 x 1.7 x 3 m apart), so a pillar thinner than a cell is crossed by the interpolation and by the probes' view of the sunlit curtains. With 20x14x12 probes (3360) the pillar goes from 7.0 to 3.5 red (reference 1.2), at 0.4x the probe-grid spacing. The world as shipped was not changed.
- Left: a global red excess (about 1.5-1.9x in the atrium and the gallery, even with the denser grid) and a blue deficit, independent of the grid, the gain and the sun. It was not tracked to its source. Checked since: the sky the probes read (mip 0 of the prefiltered cube instead of mip 2, re-baked on the dense grid: red 4.8 -> 4.7, nothing), the albedo tint (raster and both tracers use the texture alone), the path tracer's firefly clamp (off in `raytrace.render`). The cast is spatial rather than a uniform saturation: on the red brick of the left corridor the raster is too weak in red (1.9 against 3.05) while on the pillar and the gallery it is too strong, which points at the probes spreading the colour (resolution, interpolation) more than at a wrong albedo or sky. Cornell box (scratch copy with a camera added, `raytrace.render` refuses a world without one; view `room=14 0 0 -0.8 0 0 40`, 256 spp, 8 bounces, `ddgi`): indirect diffuse error 24 %, mean colour reference (0.134, 0.140, 0.114) against raster (0.119, 0.135, 0.109), green wall (0.014, 0.089, 0.018) against (0.012, 0.080, 0.016), red wall (0.077, 0.007, 0.007) against (0.070, 0.006, 0.006). The colour bleeding is right and slightly weak (about -10 % on every channel), with no red excess. So the probe trace, convolve and sampling chain does not tint by itself: the Sponza cast comes from the scene (probe spacing against thin geometry, sun-lit curtains and floor seen by probes).
- The bright points of the raster `emission` term are the `light_bulb.mat` lantern (emissive 1000, 200, 0). The reference shows none of them although `raytrace.render` does handle emission (`path_tracing.glsl`); why this bulb is missing there was not found.

### Denser Sponza volume (2026-12-19)

`example_project/resources/sponza.world`: probeCounts 8x14x8 -> 20x14x12 (3360 probes), re-baked at the shipped `indirectIntensity` 10 (`probes/sponza_ddgi_probes.probes`, 3.5 MB -> 13 MB). The 4-view error against the path tracer stays at 237 % (231 % before): the shipped gain of 10 (+3.3 stops) dominates every other error, so density alone does not show there. At gain 1 the dense grid gave 21.7 % on the indirect diffuse of the gallery and atrium views.

Then `indirectIntensity` set to 1 on the Sponza volume and re-baked: 4-view error 237 % -> 55.8 % (`ddgi`), 54.6 % (`ssgi` world fallback); indirect diffuse 76.9 % / 72.7 %. The 4 views include the sky and gallery views, where direct (25 %) and emission (bulbs) weigh in, so this is not comparable with the 21.7 % of the two interior views.

### Baked model (2026-12-19)

`example_project/resources/lightmaps/` holds no lightmap file, so `gi.model baked` on `sponza.world` shows no baked indirect light there (98 % over the 4 views). A bake with the world's own settings (15 pages of 4096x4096, 128 texels per metre, 1024 samples) did not finish in 30 minutes on the RTX 4090.

On the Cornell box (scratch copy with a camera, 256 samples, 64 texels per metre, 8 bounces, 171 s, view `room`): `baked` gives 3.7 % overall and 3.3 % on indirect diffuse, bias 0.00, at `indirectIntensity` 1. An earlier run showed black walls and a lit dragon only; that was a harness mistake, not an engine bug: a bake writes each model's lightmap page and `lightmapScaleOffset` into the world, and they only reach the file with `world.save` (script: `lightmaps.bake ...`, wait, `world.save`). With only the `lightmaps.data` key set, every model samples the default placement. The previous commit's shaders gave the same black result, which is consistent.

Consequence for Sponza: the world's lightmap `indirectIntensity` is 7, the Cornell matches the path tracer at 1, so a Sponza bake at 7 would be about 2.8 stops too bright, like the probes were (gain 10).

The lightmap `indirectIntensity` of `sponza.world` is now 1 (was 7); no Sponza bake was redone.

## Phase 3: radiance cascades (DONE 2026-12-21, world space, v1)

Built directly in world space on the BVH (the screen v1 was skipped) as a camera-centred clipmap ; design and layout in `realtime-gi.md` ("Radiance cascades as built"), user doc in `renderer.md`. `gi.model rc`.

Measured (Sponza, 4 views, 640x360, 64 spp, 6 bounces, OpenGL, warm-up 900 Debug frames, `compare_frames.py reference`, High, 4 cascades, 0.5 m ; the default is now Medium, 24 probes at the automatic 0.67 m, the cube stays 16 m wide) :

| Model | whole picture | indirect diffuse | bias of the indirect diffuse |
|---|---|---|---|
| `ddgi` (the shipped baked volume) | 79.8 % | 214.8 % | +1.65 stops |
| `rc`, deferred | 59.1 % | **72.4 %** | +0.33 |
| `rc`, forward+ | 59.4 % | 72.5 % | +0.33 |
| `rc`, deferred, **medium (the default since 2026-12-21)** | 59.9 % | 91.6 % | +0.28 |

- On the atrium view alone : `rc` 51.5 % (bias -0.05), `ddgi` 119 %. Without the bounce read-back (`bounce` 0) the first bounce alone is about 2 stops too dark.
- GL / Vulkan (`compare_frames.py apis`, rc active on both, checked against `off`) : mean 0.03 to 0.29 / 255 over the 4 views, 0.19 % of the pixels above 8 levels at worst.
- Forward+ / deferred : within 0.3 % on every term.
- Temporal : 0.13 / 255 between two consecutive frames, 0.37 / 255 over 20 frames, no NaN / Inf in the HDR frame.
- GPU (RTX 5060, 1280x720, Sponza, `gi.timings`) : low 1.9 ms, medium 4.2, high 6.9, ultra 13.3 (trace 74 to 90 % of it, visibility 0.4-0.8, merge 0.03-0.6, SH below 0.11).
- The bias found on the way : the world file carried the settings of the removed SSGI (intensity 5, quality ultra) in the blob the models share, which made `rc` 3.4 stops too bright until the migration dropped them. An L1 SH projection was replaced by L2 for the surfaces facing away from a bright patch.

Known limits : the cube is `grid x spacing` wide (16 m by default), beyond it the probe volumes light the surface (some of the too bright areas of the gallery view are that fallback, and a few enclosed corners still leak) ; the BVH is rebuilt only when the set of models changes ; no specular from the cascades ; `indirect_specular` is not improved (+1.4 stops, same as before) ; the passes run only outside the partial lighting terms views (the last full result stays) ; the world has to have a built BVH (a few seconds after the model is chosen, nothing before) ; the Debug build with physics can starve Jolt's job pool while the BVH is built (assert in `jolt_job_system.hpp`, `timescale 0` avoids it : not seen in a Release build, not tried).

**Update 2026-12-21 (later) : moving models, specular, leaks** (details and numbers in `realtime-gi.md`, "Radiance cascades as built") :
- Moving models are traced from a second BVH appended to the static one (`AppendBVH`, `UpdateDynamicScene`) ; the static BVH drops them after 90 stable frames. A dynamic Dragon renders within 0.9/255 of the static one. Skinned meshes stay in bind pose, instance batches stay static. The Debug-only Jolt assert "No jobs available" was removed.
- Specular : `providesSpecular` is true, from the L2 SH along the reflection direction with per-band attenuation, for roughness above 0.2. Sponza `indirect_specular` : error 192 % -> 120 %, bias +1.42 -> +0.53 stops ; whole picture 59.9 % -> 58.8 % ; indirect diffuse unchanged (93 %).
- Leaks : 62-75 -> 0 (2 pixels left) on `scripts/rc_leak/`, in every phase of the world against the grid. The main cause was a **negative modulo** in the slot computation (NVIDIA computes `%` unsigned for negative operands, the cells with a negative index collided with others), then the per-texel transmission, then the narrow wall tests (now the cone and its sides, `rc_mergevis.comp`, cached 32 frames). Sponza indirect diffuse improved with it : error 93 % -> 73 %, bias +0.25 -> +0.38 ; indirect specular 120 % -> 101 %. Cost : the merge tests ~10 ms of 26 on the medium pass (this machine, ratios only) ; `mergeVisibility` 0 turns them off.


## Phase 4: composition and extension (≈ 2 weeks)

- Stacking (a screen-space refinement over DDGI or `rc`), presets, GPU budget.
- Plugin extension: adding a GI provider through the ABI. Caution: the WIP already touches `shard_abi.h` (1.19 → next version); follow the header-change rules (layout tests, SDK, out-of-tree MSVC/Clang).
- Later candidates: VCT, SDFGI, ReSTIR GI.

## Cross-cutting (all phases)

- Permutation matrix model × forward/deferred × MSAA: precompile through shaderc, measure the variant count from 0.3 on.
- Double counting: static lights already in the lightmap, SSAO if `providesOcclusion`, `ambientColor` only once.
- Vulkan: DDGI and lightmaps fixed in phase 0 (decided); the phase 0 exit criterion requires GL/VK parity, clean Vulkan validation included. Each new model passes `parity_test.sh` in its own phase.
- Headless: providers inactive on the null RHI, no effect on simulation / hash.
- Docs: update `docs/docs/concepts/renderer.md` and `lightmaps.md` at the end of each phase.

## Order and milestones

```
-1 harness ──> 0 refactor ──> 1 Hi-Z ──> 2 SSGI (removed) ──> 3 RC (world space, done) ──> 4 stacking/plugins
                  │
                  └─ milestone M1: "auto" identical, panel + console usable
```

| Milestone | Content | Cumulative estimate |
|---|---|---|
| M1 | Phase 0 (phase -1 done; the Vulkan fix is probably unnecessary on these views, the 3-5 day margin remains for live DDGI) | ~2.5-3 weeks |
| M2 | Phases 1 + 2 (playable SSGI, shared Hi-Z including culling) | ~6-7 weeks |
| M3 | Phase 3 v1 | ~9-10 weeks |
| M4 | Phase 4 | ~11-12 weeks |

Rough estimates, to be recalibrated after 0.3 (the most uncertain).

## Open questions

All settled:

- Hi-Z shared with culling: yes.
- Vulkan fixed in phase 0: yes.
- Image harness references: **outside the repo** (configurable local folder, e.g. an environment variable; the script generates / compares, nothing is versioned). Consequence: the harness must be able to regenerate references from a given commit, and CI cannot compare them without external storage (to handle if we want this test in CI).
- Plugin ABI: **phase 4 only**. The `GIProvider` interface stays internal until then, free to evolve during phases 0-3 without touching `shard_abi.h`.

## SSGI : diffuse source for the rays (2026-12-20)

What the rays hit is read from the colour pyramid of the previous frame. In the deferred pipeline `lit.frag` now writes into the alpha of the lit colour the share of it that is diffuse light (the colour minus the sky / probe specular, the coat and the flat `ambientColor` term, by luminance) ; `color_init.comp` and `color_reduce.comp` carry it down the pyramid and `ssgi_trace.comp` multiplies the radiance of a hit by it. The pyramid's rgb is unchanged, so SSR reads the same reflections as before. Switch : console variable `render.ssgi.diffuse_source` (default on). Forward+ keeps the old behaviour (its opaque surfaces keep alpha 1), and the direct specular of the lights is still in the colour (it cannot be told apart from the direct diffuse after `ComputeLightDisney`).

Measured (Sponza, the four views, 640x360, 128 spp, 4 bounces, `ssgi` with the `world` fallback, `compare_frames.py reference`): whole picture 27.5 % -> 26.9 %, indirect diffuse 91.0 % -> 86.6 %, bias +0.25 -> +0.24 stops (indirect diffuse +0.82 -> +0.78). Atrium 15.2 % -> 14.1 %, sky 42.6 % -> 41.9 %, gallery 21.9 % -> 21.6 %, camera 47.1 % -> 47.0 %. So the double counting was real but small here : the remaining error of the indirect diffuse (86 %, about 0.8 stops too bright) comes from something else (the feedback of the GI into the colour the rays read, the world fallback's blend, the brightness of the probes) and is the next thing to look at.

### Feedback of the GI into the rays (2026-12-20)

`render.ssgi.feedback` (0..1, default 1) is the share of a surface's indirect diffuse that the rays hitting it read back : 0 leaves only the direct light and the emission (one bounce), 1 reads the whole lit colour (the GI of the previous frame included, so more bounces). Same four views and settings as above, on a re-baked Sponza (probe gain 1 ; the example world has since been edited, so these absolute numbers are not those of the previous table) :

| feedback | whole picture | indirect diffuse | bias of the indirect diffuse | share of the indirect diffuse that is too dark |
|---|---|---|---|---|
| 1 | 57.3 % | 64.5 % | +0.54 stop | 9.5 % |
| 0.5 | 56.0 % | 55.6 % | +0.40 | 12.0 % |
| 0 | 55.0 % | 50.9 % | +0.25 | 15.8 % |

The feedback explains part of the excess, not all of it, and cutting it all makes the light too dark in places (it is what carries the second bounce).

