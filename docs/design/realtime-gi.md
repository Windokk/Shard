# Switchable realtime GI

Design notes. Status (2026-12-21) : phases 0 to 3 are done, the models are `off`, `baked`, `ddgi` and `rc` ; the screen-space model (SSGI) was implemented then removed, radiance cascades replace it (see "Radiance cascades as built"). The roadmap has the history.

## Goal

Pick a world's GI model in the editor, switchable at runtime: baked lightmaps, DDGI, radiance cascades, others later (VCT, SDFGI, ReSTIR GI). One model = one module behind a common interface, the surface shader only sees the result. Lightmaps are also a base layer: a dynamic model completes them on lightmapped objects.

Out of scope: direct lighting, shadows, the lightmap baker, the offline path tracer (it is the reference).

## Existing

- Lightmaps: `LightmapManager`, bindless page in `lit.frag`.
- DDGI: `ProbeManager`, `ProbeVolume`, bindless atlases, SSBO 14+, 2 volumes max (`kMaxProbeVolumes`).
- SSAO (`SSAOManager`) and SSR (`SSRManager`: Hi-Z, previous frame color pyramid, hierarchical trace, temporal).
- Persistent BVH (`features/raytracing`), already used by DDGI.
- forward+ and deferred pipelines, render graph with `graphAccesses`.
- World settings in `RenderWorldData` (`ssr`, `display`, `lightmapSettings`) + World Settings panel.

Problem: the choice is hardwired in `ShadeSurface` (DDGI if a volume is ready, else lightmap, else IBL), and the managers are members of `Renderer`. Every new model would add more `if`s.

## Architecture

```
settings.gi.model = "ddgi"
   GIRegistry -> GIProvider (one per world, histories per view)
        Sync() / Update()  CPU state, view-independent work
        BuildPasses()      per-view compute passes in the render graph
        Bind()             fills GIParams (bindless handles)
        GetShaderDefine()  SHARD_GI_MODEL_xxx
   lit.frag / deferred lighting : GI_Evaluate(GISurface)
```

### Interface (`renderer/features/gi/`)

```cpp
struct GICapabilities {
    bool needsDepthNormals, needsGBuffer, needsVelocity, needsColorHistory, needsRaytraceScene;
    bool usesBakedData, providesOcclusion, providesSpecular;
};

class GIProvider {
public:
    virtual const char* GetId() const = 0;   // "off", "baked", "ddgi", "rc"
    virtual GICapabilities GetCapabilities() const = 0;
    virtual bool Supports(const RendererCaps&, const RenderPipeline&) const;
    virtual void Activate(Renderer&);
    virtual void Deactivate(Renderer&);      // frees VRAM and histories
    virtual void Sync(const RenderSnapshot&);
    virtual void Update(Renderer&);
    virtual void BuildPasses(const GIViewContext&, GIPassBuilder&);
    virtual void Bind(const GIViewContext&, GIParams&);
    virtual void InvalidateHistory();
    virtual IGIBaker* GetBaker() { return nullptr; }
    virtual const char* GetShaderDefine() const;
    virtual nlohmann::json GetSettings() const;
    virtual void SetSettings(const nlohmann::json&);
    virtual std::vector<GISettingDesc> DescribeSettings() const;  // the editor generates the UI
    virtual GIStats GetStats() const;        // GPU ms, VRAM
};
```

- `Sync` and `Update` keep the current split of the `ProbeManager` calls in `renderer.cpp`.
- `GIViewContext` identifies the view; histories are indexed by it.
- `Bind` takes no `Shader&`: the `ddgi_*` uniforms of `scene_binding.cpp` move into `GIParams`.
- `IGIBaker` (begin, cancel, progress, phase, baked state, data load and release) replaces the direct `GetProbeManager()` / `GetLightmapManager()` calls of the editor, engine, console and components. The lightmap baker is reachable even when the active model is not `baked`. Per-volume bake targets one key.

`GIRegistry` copies the type registration of `RenderPipelineRegistry`. Baked and DDGI wrap `LightmapManager` and `ProbeManager`, no rewrite.

### Shader contract (`shaders/common/gi.glsl`)

```glsl
struct GISurface { vec3 P, N, V, albedo; float roughness, metallic; vec2 screenUV; vec3 bakedIrradiance; bool hasBaked, isTransparent; };
struct GIResult  { vec3 diffuse; vec3 specular; float diffuseConfidence; float specularConfidence; float skyVisibility; float occlusion; };
GIResult GI_Evaluate(GISurface s);
```

- No lightmap UV: deferred lighting only gets the irradiance sampled in the G-buffer pass.
- Confidences < 1 blend with the fallback (IBL, or DDGI): screen-space model with no data (off screen, invalid history), or DDGI specular, mixed with IBL by roughness.
- `skyVisibility` (from lightmap or probes) attenuates IBL specular and the clear coat.
- `isTransparent`: screen-space results don't match the depth of glass, those models return zero confidence.
- When `hasBaked`, diffuse comes from the lightmap and the dynamic model only adds specular and sky visibility, as DDGI does today.
- The GI block of `ShadeSurface` is replaced by this call. The rest stays: reflection probes, SSR, ambient, SSAO (unless `providesOcclusion`), excluded terms.
- Selection by permutation (`Shader::GetVariant`, `ShardShaderc --define`): resources differ from one model to another. Async recompile, the old variant stays until the new one is ready.
- `lit.frag` already uses 11 samplers: all GI data goes bindless through `GIParams`.

### Settings and editor

- `RenderWorldData::gi { model, settings }`, serialized in `settings.gi` only when different from the default.
- Default: `auto`, the current behavior (lightmap on statics, DDGI if a volume exists, else IBL). Existing worlds don't change.
- World Settings > Rendering > Global Illumination: model combo (greyed out when `Supports` is false), generated settings, Bake/Clear, GPU ms and VRAM.
- Console: `gi.model <id>`, `gi.status`, `gi.settings <json>`. Debug views: GI only, plus one per model (probes, cascades, confidence).
- Switching model: `Deactivate` the old one, `Activate` the new one, histories invalidated.

## Models

| Model | Principle | Limits |
|---|---|---|
| Off | IBL + ambient | no GI |
| Baked | lightmaps on statics, baked probes for dynamics | frozen |
| SSGI | (removed 2026-12-21 : screen only, replaced by `rc`) | |
| DDGI | current `ProbeManager` | 2 volumes, light leaks |
| Radiance cascades | camera-centred clipmap, cascade n with 2^n spacing, 4^n directions, 4^n interval, top-down merge, world space on the BVH | moving models traced from a second BVH (bind pose for skinned ones), 16 directions at cascade 0, the cube is `grid x spacing` wide, thin walls still leak a little |

One main model per world. Stacking comes last.

## Phases

0. Refactor with no visual change: interface, registry, `gi.glsl`, `GIParams`, `IGIBaker`, Off/Baked/DDGI providers, `auto` mode, settings, panel, console. Done when: Sponza and `lightmaps.world` match the previous output (mean diff < 1/255), forward+ and deferred, GL and Vulkan, existing tests green.
1. Move the Hi-Z and color pyramid out of `SSRManager` into a shared service (SSR, occlusion culling). Done when: SSR unchanged.
2. SSGI: done, then removed in favour of 3.
3. Radiance cascades: built directly in world space on the BVH (the screen v1 was skipped).
4. Model stacking, presets, GPU budget, plugin extension (ABI).

## Watch out

- Samplers: bindless is mandatory.
- Permutations: model x forward/deferred x MSAA. Precompile with shaderc.
- MSAA: screen-space models run at half resolution, bilateral upsample (depth + normal).
- Double counting: Static lights already in the lightmap, SSAO already applied if `providesOcclusion`, `ambientColor` once.
- Vulkan: DDGI and lightmaps not verified. New models pass `parity_test.sh` from their phase on.
- Headless: GI must not touch the simulation or the state hash, providers inactive on the null RHI.

## Validation

- Unit tests: registry, `gi` serialization (missing = `auto`), model switch without leaks.
- Each model compared to the path tracer's indirect diffuse term (`raytrace.render ... terms`) on the Cornell box and Sponza.
- GL/VK and forward+/deferred parity, clean Vulkan validation.
- GPU ms and VRAM measured on Sponza.

## Radiance cascades as built

`features/gi/rc_manager.*`, `shaders/compute/rc/*.comp`, `shaders/common/rc_common.glsl`, `GI_Evaluate` in `gi.glsl`.

- **Layout** (`rc_common.glsl`) : every cascade covers the same cube centred on the camera. Cascade n : `G / 2^n` probes per axis spaced `s * 2^n`, an octahedral tile of `T * 2^n` texels per side, rays over `[t0 * 4^(n-1), t0 * 4^n]` (cascade 0 : `[0, t0]`). A probe is addressed by its world index and stored toroidally (`slot = index mod G`) : a camera move only gives new indices to the cells entering the window, which restart without history.
- **Trace** (`rc_trace.comp`) : per texel one ray jittered inside the texel, in the DDGI BVH (`TraceRay`, back faces hit, alpha test). A hit is shaded as a DDGI probe hit and adds the bounce read from last frame's cascade 0 (gain capped at 0.95) ; a back face gives black. A miss gives transmission 1, except in the last cascade where it gives the sky (or nothing). A temporal blend of 1/4 accumulates the jitter. Cascades from the third on trace every `farInterval` frames.
- **Visibility** (`rc_visibility.comp`) : one any-hit ray from each probe to each of the 8 probes above it, a bit each, refreshed one frame in 8 (all at once for new probes). Cascade 0 also writes the 27 bits of its visibility of the 26 probes around it (3 floats in `m_Neighbors`, copied by `rc_sh.comp` to the alpha of the SH rows 1 to 3).
- **Merge** (`rc_merge.comp`, `rc_mergevis.comp`) : `L = own + 0.25 * sum over the 4 sub-rays of upper`. Each of the 4 texels of the upper tile that cover the texel is a ray of its own. The wall tests (setting `mergeVisibility`, 2 by default) are made by `rc_mergevis.comp`, which traces the BVH once per texel and every 32 frames (a new probe at once), and stores 9 bits per sub-ray in `mergeVis` : (1) the cone of the sub-ray is open over the interval, (2) for each upper probe the probe-to-probe bits say is visible, the ray of that probe starts in the space this ray ended in. Every test traces the centre of the upper texel's cone and two rays on its sides (the rays of a texel are spread over it : the centre alone let the edge of a cone cross a thin wall). The merge itself traces nothing. Mode 1 keeps (1) only, mode 0 none.
- **Resolve** (`rc_sh.comp`, `RC_SampleIrradiance`) : cascade 0 projected on L2 SH (9 RGBA16F texels per probe, the share of rays not ending behind a back face in the alpha). A pixel takes 8 probes weighted by trilinear x window edge x validity x (distance of the probe to the pixel against its hit distance in that direction), and drops the probes the nearest one does not see (the 27 neighbour bits). L1 was tried first : it lights the surfaces that face away from a bright patch, and the bounces read it back.
- **Contract** : confidence = `smoothstep(0.02, 0.35, weight)` blends the cascades with `GI_EvaluateWorld` (probe volumes, sky). A lightmapped surface keeps its lightmap. `providesSpecular` is true : the same 8 probes give the radiance towards the reflection direction from the SH with each band attenuated by `exp(-l(l+1) * 0.2 * roughness^2)` ; it replaces the sky's specular by `confidence * smoothstep(0.2, 0.6, roughness)` (a smooth surface keeps the sky, the reflection probes and SSR : 9 coefficients are too soft for it).
- **Scene** : `ProbeManager::SetSceneRequested` makes the probe manager build the BVH whether a volume needs it or not, again when the set of models changes.
- **Moving models** : `RCManager::TrackMovingModels` marks a model that moved (its world matrix changed between frames, or `staticLighting` off ; instance batches excluded, skinned meshes stay in bind pose). It goes to a second BVH (`ProbeManager::UpdateDynamicScene`, built on the IO pool, hashed on the matrices) appended to the static one : node 0 becomes a top node with the static root (copied at index N) and the dynamic root as children, dynamic triangles and materials follow the static ones (buffers over-allocated, grown on the GPU, tails written with `SetSubData`). The static BVH is rebuilt without the model after 90 stable frames (the old scene stays traceable meanwhile). Checked : a Dragon `staticLighting` off renders within 0.9/255 of the same Dragon static ; a real physics run on Sponza (Dragon and Rubik fall) does not crash. The `JPH_ASSERT(false, "No jobs available!")` of `jolt_job_system.hpp` is gone : it aborted Debug builds when a scene build saturated the shared job system.

Leaks, measured with `scripts/rc_leak/` (two closed rooms split by a 0.2 m wall, a lamp in one, nothing else lights them ; the mean level of the dark room, 0-255, the lit one is at 248) : 62-75 at the start, 0.00 now (and in every phase of the world against the grid : shifts of 0.2, 0.33, -10, 3.1 m), 2 pixels at 120 left at the corner of the wall and the back wall in the unshifted world. Three causes, in the order they were found :
  1. **Negative modulo** (the big one) : GLSL leaves `%` undefined for a negative operand and NVIDIA computes it unsigned (`-1 % 6` is 3), so the toroidal slot of every cell with a negative world index collided with another cell's : probes of one side of the world read the data of another (the leak depended on the position of the world, 4 to 74 by moving it 10 m). `RC_WrapSlot` and `RC_WorldIndex` add a large multiple of the grid before the `%`.
  2. **Averaged transmission** : see the merge above, per sub-ray.
  3. **Narrow tests** : see the merge above, the cone and its sides.
A probe whose rays end behind a back face for more than 5-25 % (`smoothstep(0.75, 0.95, valid)`) is left out of the resolve, and a point the probes barely cover no longer feeds the bounce with their normalised weights. The runaway of the bounce (gain 0.9, up to 10x) turned 0.07 seeds into visible light : at gain 0.6 the same seeds gave 0.2 of mean level.
Cost : `RC Visibility` now holds the merge tests (about 10 ms of 26 for the whole pass at medium, Sponza, 1280x720, on this machine in its current state ; the old figures of the roadmap are about 5 times lower for every pass, compare the ratios) ; `RC Merge` is back to 0.1 ms. A moving model changes the tests of its surroundings within 32 frames (a leak or a shadow of light for half a second).

Cost : the merge's wall rays make `RC Merge` as long as `RC Trace` (medium, Sponza, 1280x720, this machine in its current state : trace 16.8 ms, merge 18 ms at `mergeVisibility` 2, 3.4 at 1, 0.7 at 0 ; the earlier figures of the roadmap, taken in another state of the machine, are about 5 times lower for every pass, so compare the ratios).

GL / Vulkan with the new merge, SH atlas and specular (`compare_frames.py apis`, rc active) : mean 0.03 to 0.29 / 255 over the 4 views.

Not done : a bigger cube than `grid x spacing` (a fixed-extent clipmap where the cube doubles per cascade would need a different merge), per-pixel traced specular (the SH reflection is soft).
