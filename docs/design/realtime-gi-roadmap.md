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

## Phase 2: SSGI (DONE 2026-12-18, v1)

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

## Phase 3: radiance cascades (≈ 3-4 weeks for v1, v2 uncertain)

- Screen v1: 2^n / 4^n direction cascades, growing intervals, top-down merge (visibility and borders are the hard part, plan a dedicated iteration). Reuses the phase 1 service.
- Go/no-go before v2: v1 quality vs path tracer and GPU cost. World v2 on a persistent BVH (`features/raytracing`) only if v1 is convincing.

## Phase 4: composition and extension (≈ 2 weeks)

- Stacking (SSGI on top of DDGI), presets, GPU budget.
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
-1 harness ──> 0 refactor ──> 1 Hi-Z ──> 2 SSGI ──> 3 RC v1 ──> (go/no-go) RC v2 ──> 4 stacking/plugins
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
