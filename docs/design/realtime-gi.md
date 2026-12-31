# Real-time global illumination

How the engine lights a world indirectly : the models a world can pick, the interface they share, and how the radiance cascades work inside. What each model and setting does for a user is in [`docs/docs/concepts/renderer.md`](../docs/concepts/renderer.md#global-illumination).

## Models

A world picks one model (`settings.gi.model`), switchable at runtime. One model is one `GIProvider` behind a common interface, and the surface shader only sees the result.

| Id | Principle | Lightmaps | Probe volumes | Limits |
|---|---|---|---|---|
| `off` | sky (IBL) and ambient colour | no | no | no indirect light from the world |
| `baked` | lightmaps on static models, the sky elsewhere | yes | no | frozen |
| `ddgi` | probe volumes (`ProbeManager`), lightmaps as the base layer | yes | yes | 2 volumes (`kMaxProbeVolumes`), light leaks |
| `rtxgi` | the `ddgi` volumes, updated by the NVIDIA RTXGI-DDGI SDK | yes | yes | Vulkan, `SHARD_RTXGI` builds, see [RTXGI](#rtxgi) |
| `rc` | radiance cascades (`RCManager`), the `ddgi` data where they do not reach | yes | yes | see [Radiance cascades](#radiance-cascades) |
| `rt` | paths from every pixel, hardware ray queries (`RTManager`) | yes | no | Vulkan, ray queries, deferred, see [Hardware ray traced](#hardware-ray-traced) |

`auto`, the default, and a model the registry does not know resolve to `ddgi`. A lightmapped surface keeps its lightmap under every model that reads lightmaps.

Out of scope of these models : direct lighting, shadows, the lightmap baker, and the offline path tracer (it is the reference they are measured against).

## Architecture

```
settings.gi.model
   ResolveGIModel -> GIRegistry -> GIProvider
        Sync() / Update()  CPU state, view independent
        BuildPasses()      per-view passes
        Bind()             fills GIParams (bindless handles)
   lit.frag / deferred lighting : GI_Evaluate(GISurface)
```

- `renderer/features/gi/` holds the interface (`gi_provider.hpp`), the registry, the settings, `GIParams`, `IGIBaker` and the cascades. The built-in providers are in `renderer/frontend/gi_builtin_models.cpp`.
- `GIUsage` says which data the surface shaders may read under a model (lightmaps, probe volumes). The renderer turns live probe tracing off when the model does not read the probes.
- `GICapabilities` says what a model needs from the frame. `Supports` greys a model out in the editor : none runs headless, and `rc` needs bindless textures and compute.
- Models act through uniforms (`ddgi_enabled`, `gi_disableLightmap`, `rc_enabled`), so there is one permutation of the lit shader for all of them.
- The lightmap and probe managers are also the bake services, so the renderer updates them whatever the model. Bakes work under `off`, and switching models frees no bake data.
- The editor, the console and the components reach the bakers through `IGIBaker` (`GetGIBaker`).
- `rc` runs its passes itself (`RCPass`), before the forward pass. `rt` too (`RTGIPass`), after the G-buffer.
- All GI data reaches `lit.frag` through bindless handles in `GIParams` : the shader has no sampler unit to spare.

### Shader contract (`shaders/common/gi.glsl`)

```glsl
struct GISurface { vec3 P, N, V, albedo; float roughness, metallic; vec2 screenUV; vec3 bakedIrradiance; bool hasBaked, isTransparent; };
struct GIResult  { vec3 diffuse; vec3 specular; float diffuseConfidence; float specularConfidence; float skyVisibility; float occlusion; };
GIResult GI_Evaluate(GISurface s);
```

- There is no lightmap UV in the deferred lighting pass : it gets the irradiance sampled by the G-buffer pass.
- A confidence below 1 blends with the fallback (the sky, or the probe volumes).
- `skyVisibility`, from the lightmap or the probes, attenuates the sky specular and the clear coat.
- When `hasBaked`, diffuse light comes from the lightmap and a dynamic model only adds specular light and sky visibility.
- Reflection probes, SSR, the ambient colour, SSAO and the excluded lighting terms are applied around this call, in `ShadeSurface`.

### Settings and tools

- `RenderWorldData::gi { model, settings }`, written to `settings.gi` of the world file only when it differs from the default.
- *World Settings > Global Illumination* : the model, the settings the model describes (`DescribeSettings`), the lightmap state and the statistics.
- Console : `gi.model [id|auto|list]`, `gi.settings [json|key=value...]`, `gi.status`, `gi.timings`.

## RTXGI

`rtxgi` uses [RTXGI-DDGI](https://github.com/NVIDIAGameWorks/RTXGI-DDGI) 1.3 (`submodules/RTXGI-DDGI`, never modified) to update the live probe volumes. `features/gi/rtxgi/`, `cmake/ShardRTXGI.cmake`.

| Step | Code |
|---|---|
| volume descriptor, random ray rotation | the SDK's `DDGIVolumeBase` (C++, library `ShardRTXGI`) |
| rays and hit shading | the engine : `probe_trace.comp` with `SHARD_RTXGI`, compute BVH, no hardware ray tracing |
| irradiance and distance blending, relocation, classification | the SDK's HLSL shaders, compiled by `slangc` through the wrappers of `features/gi/rtxgi/shaders` |
| into the engine's atlases and probe states | `rtxgi_resolve.comp` |
| surface lookup | the engine : the same as `ddgi` in `lit.frag` (the SDK's `DDGIGetVolumeIrradiance` is not used) |

- Every probe traces `raysPerProbe` rays (16 to 256) plus the 32 fixed rays of the SDK, and both atlases have 14 texels a side. The engine's update derives its ray count from its tile size, so the two models do not trace the same number of rays.
- Baked volumes and bakes stay the engine's : under `rtxgi` a bake runs the engine's passes, then the volume reads the baked data.
- The engine's update takes over wherever RTXGI cannot run (another backend, a shader that does not compile), with one message in the log.
- CMake copies the wrappers to `engine_resources/shaders/compute/rtxgi` and the SDK's shaders and headers to `engine_resources/shaders/rtxgi-sdk` of the build folder ; they are not in `resources/`, so the source tree builds without the submodule.
- **Licence** : the SDK is under the NVIDIA RTX SDKs licence, which does not allow it to be placed under an open source licence, and Shard is GPLv3. Build what you distribute with `-DSHARD_RTXGI=OFF`.

## Hardware ray traced

`rt` runs `RTManager` (`features/gi/rt_manager.*`, `compute/rt/*.comp`) between the G-buffer and the deferred lighting. rgb of its image is the mean incoming light over cosine weighted directions, a the share that sees the sky ; `gi.glsl` reads it at the pixel.

- **Scene.** The triangle buffers of `ProbeManager` (the ones the software tracer uses), in world space, static triangles first. `RaytracingScene` (RHI) builds two bottom levels over them, static and moving, and a top level whose instance custom index is the first triangle of each. The static one is built again only when the static set changes ; the moving one is rebuilt in place.
- **Binding.** The top level is a descriptor, in the storage buffers' set (`BindingKind::AccelerationStructure`). `accelerationStructureEXT(uvec2 address)` cannot be used : under glslang's relaxed Vulkan rules, which every shader is compiled with, it compiles without an error to a variable nothing is bound to, and the device is lost.
- **Tracing.** Alpha tested and see-through materials are candidate hits the shader decides. Each directional light has its shadow ray ; among the lights that have a place, one is drawn per hit in proportion to what it would give (one more shadow ray).
- **Reuse.** The last surface of a path adds the denoised light of the last frame at that point (`feedback`), read through the last frame's view-projection and rejected when the pixel there was at another distance or faced elsewhere. That light already holds what was reused before it, so bounces add up over the frames ; each is attenuated by the albedo, at most 0.96, so the loop settles (about 120 frames on the Cornell box).
- **Denoising.** Temporal accumulation (reprojection by the velocity, rejected on a change of distance or normal), then an edge-avoiding à-trous filter whose first pass feeds the history.
- **Accumulation in the world** (`cache`, `common/rt_cache.glsl`, `compute/rt/rt_cache.comp`). A pixel that comes into view has no history : while the camera turns, a large part of the picture holds a handful of rays. Every frame each pixel adds its rays to a cell of a hash table (2^18 cells of 64 bytes : position on a grid about 20 pixels wide, doubling with the distance, and the way the surface faces), then each cell averages what it was given with what it held (at most 1024 rays). A pixel with no history takes the cells around it, counted as 4 frames at most, and its own rays take over from there : a still picture is the same as without. A cell is freed after 900 frames with nothing added. The cells are laid from a fixed point of the world, not from the render origin.
- **More rays for what is new.** A pixel the last frame did not see traces 4 times `samples`.
- **Invalid values.** A G-buffer normal can be NaN (a degenerate triangle, seen in Sponza). The filter would spread one such pixel over the whole image through the history : `LoadSurface`, the history taps and the filter weights all reject invalid values.

Without ray queries, or in a forward pipeline, the provider behaves as `ddgi`.

### Cost

GPU frame time at 1280x720 on Sponza (5.7 million triangles), RTX 4070 laptop, camera still : `off` 4.9 ms, `ddgi` baked 5.1 ms, `rt` 7.6 ms (4.4 in `RTGIPass`), `rt` with 4 bounces 11.9 ms, all before the accumulation in the world. Video memory : 305 MB of acceleration structures, 11 RGBA16F images of the frame's size, 16 MB for the accumulation in the world, and the scene buffers the software tracer shares (990 MB there).

Stability while the camera turns 3 degrees a frame, indirect diffuse light against the same view held still, on Sponza's atrium view (the world's own settings : 2 samples, history 128) : 15.1 % of error without the accumulation in the world and the extra rays, 10.7 % with them ; on the quarter of the picture coming into view, 26.9 % and 15.3 %. Cost : 0.3 ms a frame for the accumulation, and 0.4 ms more while turning for the extra rays.

Against the path tracer, indirect diffuse term, 2 bounces, without and with the reuse : Cornell box 33 % and 25 % (whole picture 14.4 % and 12.1 % ; `ddgi` : 27 % and 20.9 %), Sponza's atrium view 29 % and 28 % (baked `ddgi` : 96 %). 4 bounces without the reuse : 22 % on the Cornell box. The reuse costs 0.02 ms of frame time on the Cornell box at 960x720, 0.1 ms on Sponza.

### Limits

- Past `bounces` surfaces, only the reuse stands for the further ones, and only where the last surface was on screen : 68 % of the paths on the Cornell box, 26 % on Sponza's atrium view. Elsewhere rooms are too dark.
- The reused light is one frame late, so a change of lighting takes longer to settle ; a moving surface is reprojected with the camera's motion alone, and mostly rejected.
- The accumulation in the world holds the light of where a surface was last seen : after the lighting changes, what comes back into view starts from the old light and settles over a few frames. It is not read by the paths themselves.
- The software BVH of `ProbeManager` is still built and uploaded, unused by the rays.
- The static structure is not compacted, and is built again whenever a model starts or stops moving.
- No normal maps at the hits, skinned meshes in their bind pose, instance batches static.

## Radiance cascades

`features/gi/rc_manager.*`, `shaders/compute/rc/*.comp`, `shaders/common/rc_common.glsl`, `GI_Evaluate` in `gi.glsl`.

- **Layout** (`rc_common.glsl`) : every cascade covers the same cube, centred on the camera. Cascade n has `G / 2^n` probes per axis spaced `s * 2^n`, an octahedral tile of `T * 2^n` texels per side, and rays over `[t0 * 4^(n-1), t0 * 4^n]` (cascade 0 : `[0, t0]`). A probe is addressed by its world index and stored toroidally (`slot = index mod G`), so a camera move only gives new indices to the cells entering the window, which start without history. A window follows the camera in whole cells, and on each axis only once the camera is a quarter of a cell past its centre cell (`RCManager::WindowBase`) : a camera going back and forth across a boundary brings nothing in and out.
- **Trace** (`rc_trace.comp`) : one ray per texel, jittered inside the texel, in the DDGI BVH (`TraceRay`, back faces hit, alpha test). A hit is shaded like a DDGI probe hit and adds the bounce read from last frame's cascade 0 (gain capped at 0.95) ; a back face gives black. A miss gives transmission 1, except in the last cascade where it gives the sky (or nothing). The jitter follows an R2 sequence per texel.
- **History** : it takes 1/4 of a new ray for the first 16 updates, then 4/n of it, down to 2 %, n being the lower of the probe's age (`uAge`, updates since it entered the window) and the updates since lights, geometry, sky or bounce gain last changed. A still camera on a still scene converges, and the age is per probe so that a camera move only resets the probes it brings in. A model that moves is not a change of the lighting : the histories are kept, and for 30 frames after the last change of the BVH their floor is 5 % instead of 2 %. What counts is the set of models (`SceneBuffers::contentRevision`). Cascades from the third on are traced every `farInterval` frames.
- **Visibility** (`rc_visibility.comp`) : one any-hit ray from each probe to each of the 8 probes above it, one bit each. Cascade 0 also records which of the 26 probes around it each probe sees (27 bits in 3 floats, copied by `rc_sh.comp` into the alpha of SH rows 1 to 3).
- **Merge** (`rc_merge.comp`, `rc_mergevis.comp`) : `L = own + 0.25 * sum over the 4 sub-rays of upper`. Each of the 4 texels of the upper tile that cover a texel is a ray of its own. With `mergeVisibility` 2 (the default), `rc_mergevis.comp` stores 9 bits per sub-ray : whether the cone of the sub-ray is open over the interval, and, for each upper probe the probe-to-probe bits say is visible, whether its ray starts in the space this ray ended in. Every test traces the centre of the upper texel's cone and four rays on its sides. Mode 1 keeps the cone test only, mode 0 none. The merge itself traces nothing.
- **When the tests are traced** : they only depend on the geometry. While it changes, a share of the probes is traced each frame (visibility over 8 frames, merge tests over 32). Once it is still, only the probes a camera move brings in are traced, spread over 8 frames, plus a full recheck every 2048 frames ; the passes are not dispatched at all when there is nothing to test.
- **Resolve** (`rc_sh.comp`, `RC_SampleIrradiance`) : cascade 0 is projected on L2 SH (9 RGBA16F texels per probe, the share of rays not ending behind a back face in the alpha). A pixel takes 8 probes weighted by trilinear position, window edge, validity and the distance to the probe against its hit distance in that direction, and drops the probes the nearest one does not see. L2 rather than L1 keeps surfaces facing away from a bright patch from being lit.
- **Filter** (`rc_sh.comp`) : the SH of the previous frames keep 90 % (70 % for 16 frames after the lighting changed), for the changes the rays' history does not cover : the merge's tests, the scrolls of the upper windows, the validity of a probe. The visibility bits are not averaged, and a probe that just entered the window is overwritten, then takes a running average. The surfaces, the bounce and the reflections all read the filtered SH.
- **Contract** : confidence `smoothstep(0.02, 0.35, weight)` blends the cascades with `GI_EvaluateWorld` (lightmaps, probe volumes, sky). The same 8 probes give the radiance towards the reflection direction from the SH, each band attenuated by `exp(-l(l+1) * 0.2 * roughness^2)` ; it replaces the sky's specular by `confidence * smoothstep(0.2, 0.6, roughness)`. A smooth surface keeps the sky, the reflection probes and SSR, 9 coefficients being too soft for it. SSAO applies in full.
- **Scene** : `ProbeManager::SetSceneRequested` makes the probe manager build the BVH whether a volume needs it or not, and again when the set of models changes. A world has no cascade light until its BVH is built.
- **Moving models** : `RCManager::TrackMovingModels` marks a model whose world matrix changed between frames, or with `staticLighting` off (instance batches excluded). Those go into a second BVH (`ProbeManager::UpdateDynamicScene`, built on the IO pool, hashed on the matrices) appended to the static one : node 0 becomes a top node with the static and dynamic roots as children, and the dynamic triangles and materials follow the static ones. The static BVH is rebuilt without the model after 90 stable frames. A skinned mesh is traced in its bind pose.

### Keeping walls from leaking

- `RC_WrapSlot` and `RC_WorldIndex` add a large multiple of the grid before `%` : GLSL leaves `%` undefined for a negative operand, and NVIDIA computes it unsigned.
- The merge applies transmission per sub-ray rather than averaged.
- The wall tests of the merge trace the four sides of each cone as well as its centre, as the rays of a texel are spread over it. With two of the four, a 0.2 m wall let light through at some alignments of the walls with the probe grid. Four cost 40 to 60 % more when the walls are tested again.
- A probe whose rays end behind a back face for more than 5 to 25 % (`smoothstep(0.75, 0.95, valid)`) is left out of the resolve, and a point the probes barely cover does not feed the bounce.

`scripts/rc_leak/` measures it : two closed rooms split by a 0.2 m wall, a lamp in one. With the walls at 20 positions against the probe grid, at each of the four qualities, the dark room stays under 0.2 / 255 in 79 of the 80 cases (0.15 at most). The other one is the junction leak of the limits below.

### Far field

One extra set of probes (at most 24 per axis over `farExtent`, 64 m by default), 64 rays each, one probe in 8 per frame, with no merge : its rays go to the sky. It shares the SH and distance atlases (rows under cascade 0, `RCGrid::shRow` / `distRow`). `GI_Evaluate` and the bounce blend it in towards the edge of the cascades : for a surface over a band of 1.5 cells measured from the camera, so that it slides with the camera while the window moves in whole cells ; for the bounce from two cells inside the window (`RC_Outside`). It can let light through a thin wall seen only by the far field.

### Traced reflections

`rc_reflect.comp` runs between `ssr_trace.comp` and `ssr_reflect.comp` (deferred pipeline, SSR with its temporal filter). A trace texel whose march has less than full confidence gets the same GGX ray (`ssr_ray.glsl`) traced in the BVH and shaded by `rc_hit.glsl`, shared with `rc_trace.comp`. The light goes to a second trace-size texture with its share, the spatial reuse mixes it with the screen colour, and the temporal filter applies to both. Traced pixels override reflection probes.

### GPU budget

With `gpuBudget` (ms) above 0, `RCSettings::NextThrottle` picks one of 4 levels from the average of 30 timings : the far cascades and the far field, then cascade 1, then cascade 0 are traced half as often (whole work groups). It steps down only when the rays of the lower level predict a cost under 90 % of the budget, so it does not oscillate. There is no reallocation and no history reset.

### Cost

`RCPass` in ms on Sponza at 1280x720, RTX 4070 laptop, camera still, far field excluded (it adds about 0.7 ms at medium) :

| | low | medium | high | ultra |
|---|---|---|---|---|
| OpenGL | 1.18 | 1.92 | 3.64 | 9.12 |
| Vulkan | 0.99 | 1.53 | 3.23 | 6.76 |

Two constraints on the shaders follow from it :

- No large local arrays : NVIDIA's OpenGL compiler runs a shader that has them several times slower. `RC_Sample` loops twice over its 8 probes instead of keeping their data.
- The BVH traversal stack has 32 entries, which `BVH::kMaxDepth` guarantees are enough.

### Limits

- The cube of the cascades is `grid x spacing` wide (16 m by default). Past it, the far field, then the probe volumes and lightmaps of the world, light the surface.
- Traced reflections need SSR, so the forward+ pipeline has the SH reflection only.
- A thin wall can leak where it meets other walls : a surface point next to the junction gives its largest weight to a probe on the other side, and keeps only the probes that one sees. The bounce then spreads the light through the room. Seen at low quality with the 0.2 m wall of `scripts/rc_leak/` moved by 0.25 m : the dark room reads 46 / 255, and only the junctions stay lit with `bounce=0`. The surfaces' read of the probes (`RC_Sample`) does it, not the merge.
- A thin wall that moves leaks for up to half a second.
- Instance batches are traced as static geometry, skinned meshes in their bind pose.

## Validation

- Unit tests : `tests/rendering/gi_registry_tests.cpp`, `gi_settings_tests.cpp`, `rc_tests.cpp`, `rt_gi_tests.cpp`, `rtxgi_tests.cpp`.
- Against the path tracer, one lighting term at a time : `python scripts/compare_frames.py reference --world sponza.world`. With `rc` and its far field, over the four Sponza views of `reference_views.json`, the error is 55.9 % on the whole picture, 32.5 % on the indirect diffuse term and 68.1 % on the indirect specular term.
- OpenGL against Vulkan and forward+ against deferred : `bash scripts/parity_test.sh apis` / `pipelines`.
- Image regression of the models : `python scripts/gi_baseline.py check`.
- Light leaks : `scripts/rc_leak/run.sh`.
