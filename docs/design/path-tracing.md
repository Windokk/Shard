# Real-time path tracing

**Status : steps 1 to 4 are built. The NVIDIA parts (DLSS Ray Reconstruction in step 3, RTXDI in step 4) are off by default and for developer builds only. Step 5 is a proposal.** Written 2026-12-28.

A rendering mode for high-end GPUs where all the lighting is path traced, then denoised and upscaled. The rasterised pipelines stay the default. The GI models of [`realtime-gi.md`](realtime-gi.md) are unchanged.

## Scope

| First version | Left out |
|---|---|
| Vulkan, a GPU with `VK_KHR_ray_query` | OpenGL |
| opaque and alpha tested surfaces | path traced transparency and glass (drawn forward on top) |
| direct and indirect, diffuse and specular | volumetrics, fog, subsurface scattering |
| suns, local and area lights, emissive triangles, sky | particles lit by paths |
| the main view | split screen, VR, thumbnails |

## NVIDIA libraries

| Library | Use | Step |
|---|---|---|
| DLSS, Super Resolution and Ray Reconstruction (RR) | denoising and upscaling | 3 |
| RTXDI (ReSTIR DI, GI, PT) | better sampling, many lights | 4 |
| SHaRC | radiance cache, fewer bounces to trace | 5 |
| Opacity Micro-Map SDK | faster alpha tested rays | 5 |
| NRD | denoiser that does not depend on NVIDIA hardware | 5 |

Hardware ray tracing and accumulation need no SDK. `rtxgi` (RTXGI-DDGI, probes) is a GI model and plays no part here.

## Where the engine stands

| Needed | Today | Missing |
|---|---|---|
| path tracer | the `path-traced` pipeline : accumulation (step 2), DLSS Ray Reconstruction in developer builds (step 3) | a denoiser in the builds players get : a moving picture is noisy |
| acceleration structures | `TracedScene` : one structure per mesh, instances (step 1). `RaytracingScene`, flattened world space triangles, still serves DDGI, radiance cascades and `rt` | GPU generated instances |
| hit data | `GPUMaterial`, normal maps, texture LOD from ray cones, posed skinned meshes (step 1) | what a custom surface shader computes |
| terrain | `TiledSurface`, drawn by its own renderer ; its tiles and their look are traced (step 1) | grass and scatter |
| primary surfaces | the deferred G-buffer ; the path tracer writes the denoiser's guides from it (step 3) | |
| motion vectors | velocity pass : object, bone and instance motion, `uv(current) - uv(previous)`, scaled by `(-width, -height)` for DLSS (step 3) | |
| sub-pixel jitter | Halton (2, 3), `TaaManager` : 8 positions for TAA, 32 or more for DLSS (step 3) | |
| reference | the offline path tracer (`path_trace.comp`, `common/path_tracing.glsl`) : emissive NEE, glass, clear coat, normal maps | |
| NVIDIA shader code | written in HLSL ; the engine writes GLSL, and compiles Slang through `slangc`. The path tracer is Slang on the engine's bindings (step 2) | |
| render resolution | the picture's, or a smaller one for a pipeline that asks (step 3) | |

## Architecture

The path tracer is a **render pipeline** (`RenderPipelineRegistry`, next to `deferred` and `forward+`), not a GI model. A `GIProvider` only supplies indirect light to the surface shader ; path tracing also replaces the direct lighting, the shadow maps, SSAO and SSR.

Primary visibility stays rasterised : the G-buffer exists, terrain and wind work in it, and DLSS and RTXDI both want a G-buffer. Rays start from it.

```
render resolution   G-buffer (jittered) + velocity
                    acceleration structures update
                    path trace (compute, ray queries)     noisy HDR colour, specular hit distance
                    guides (compute)                      albedos, normals, roughness
                        |
                    DLSS Ray Reconstruction, or accumulation
                        |
display resolution  post effects, tonemap, overlays, UI
```

Without ray queries, or on OpenGL, the pipeline falls back to `deferred`.

## Step 1 : the ray tracing scene

Everything else depends on it, and it is the largest step. No NVIDIA code.

The current scene flattens every model into one triangle list, and gives each instance of a batch its own copy (`SceneBuilder::CaptureSnapshot`). On Sponza it takes 990 MB of buffers and 305 MB of structures. A forest cannot be built that way.

| Work | Notes |
|---|---|
| one bottom level per mesh, compacted | a geometry per submesh, opaque unless its material needs the alpha test |
| a top level of instances, updated every frame | instance batches become instances ; carry the previous transform |
| geometry read in place | device addresses of the meshes' vertex and index buffers, which need the usage flags ; a table per instance gives buffers and material |
| full materials at the hits | normal maps ; texture LOD from ray cones instead of the fixed `HIT_TEXTURE_LOD` |
| skinned meshes | compute skinning into a buffer, then refit |
| terrain | triangles of the selected tiles, rebuilt when the selection changes |
| wind | the raster moves instances in the vertex shader. Start by leaving traced instances still and measure what shows |
| lights | analytic lights plus a list of emissive triangles (`GPUEmissiveTriangle` already exists) and an importance map of the sky |

The traced geometry must match the drawn one (level of detail, geomorphing, wind). Where it does not, rays start inside or above the surface.

Keep `ProbeManager`'s flattened buffers : DDGI, radiance cascades, `rt` and the bakers use them. The new scene sits beside it, and `rt` can move to it later.

Touches : `rhi/resources/acceleration/`, `rhi/backends/vulkan/vk_raytracing_scene.*`, a new scene manager in `features/raytracing/`, buffer usage in the Vulkan backend.

**Done when** a debug view tracing primary rays (albedo, normal, instance) matches the G-buffer on Sponza, a posed character, a large instance batch and a terrain ; build time and video memory are measured.

### What is built

`rt.scene albedo|normal|instance|difference|off|status` traces one primary ray a pixel, shows what it hits in place of the picture, and counts it against the G-buffer. It needs the deferred pipeline and ray queries, and says so otherwise.

| Where | What |
|---|---|
| `rhi/resources/acceleration/instanced_scene.*`, `rhi/backends/vulkan/vk_instanced_scene.*` | bottom levels and the top level |
| `features/raytracing/traced_scene.*` | the snapshot and the tiles turned into models, instances and the hit tables |
| `features/raytracing/traced_scene_view.*` | the debug view |
| `shaders/common/traced_hit.glsl`, `shaders/compute/traced/` | reading a hit, the view, skinning, tile vertices |

- A bottom level per mesh and per choice of which submeshes are alpha tested, compacted, at most 4 million triangles a frame. The top level is rebuilt when an instance or a bottom level changes.
- A posed mesh is skinned into a buffer of its own when its bones change, and its bottom level is updated in place (so it is not compacted).
- A terrain tile gets a buffer and a bottom level when it is selected, and again when its page changes. Tiles are those around the camera up to the shadow distance, plus those of the view.
- A tile's look (what its surface shader makes of the layers : albedo, roughness, bent normal, metallic) is drawn into a square of 64 x 64 texels of an atlas, which the hits read. 1024 squares (32 MiB), or 4096 (128 MiB) when there are more tiles. `lit.frag` has a permutation for it (`SHARD_SURFACE_BAKE`), and a square is drawn again when the tile or the material changes.

### Measured

RTX 4070 Laptop, 1280 x 720, Release. The share of the pixels both the G-buffer and the rays see that differ, with the validation layer on and silent :

| Scene | Distance over 1 % | Vertex normal over 5 degrees | With normal maps | Albedo over 0.1 |
|---|---|---|---|---|
| Sponza, three views | 0.004 % at most | 0.005 % at most | 6 to 11 % | 0.24 % at most |
| posed character, pose changing every frame | 0 | 0 | 0 | 0 |
| batch of 22 500 cubes | 0.04 % | 0.08 % | 0.08 % | 0 |
| MSAA, 4 samples (first sample compared) | 0.03 % | 0.04 % | 0.04 % | 0 |
| terrain, far view | 0.4 % | 5.1 % | 5.8 % | 0 |
| terrain, on the ground, grass | 16 % | 0.5 % | 2.6 % | 0.12 % |

The character's bones and the batch were driven by temporary code : the animation plugin played no clip in the player.

What differs, and why :

- **Sponza, normal maps** : mip choice alone. A ray cone is isotropic, the raster filters anisotropically. With exact ray differentials (a temporary test) the figure falls under 0.04 %.
- **Terrain, albedo** : it was 99 % and 12 % before the atlas, the hits reading the material's own parameters.
- **Terrain, far normals** : tiles are traced without geomorphing. Applying it when the tiles are computed (a temporary test) brings 5.1 % to 0.15 %.
- **Terrain, grass** : the instances the GPU generates are not traced.

| | Sponza | Terrain (`space.world`) |
|---|---|---|
| bottom levels | 34 | 805 |
| triangles | 5.7 million | 7.1 million |
| structures, compacted | 132 MB | 192 MB, and 151 MB of tile vertices |
| first build, GPU | 31 ms over 2 frames | 222 ms over 4 frames |
| still frame, GPU | nothing | nothing |
| update, CPU | 0.1 to 0.2 ms | 0.5 ms |
| primary rays | 0.71 ms | 0.28 ms |
| process video memory | + 263 MB | + 790 MB |

- The atlas of the terrain, on top of the figures above : the first drawing of its squares about 130 ms of GPU, a jump of the camera about 120 ms (spread over 4 frames), 0.6 to 0.75 ms on the CPU for a still frame, 32 MiB.
- The batch of 22 500 instances : 0.56 ms on the CPU, a top level of 11 MB.
- Skinning, refit and top level for the test character (about 1 200 triangles) : 0.10 ms of GPU.
- The `rt` scene takes 305 MB of structures and 990 MB of buffers on Sponza.
- The video memory grows by much more than the data, mostly on the terrain. The likely cause is allocator blocks left half empty by the compaction (not verified). A memory pool of their own for the structures before compaction is the thing to try.

### Left

| Left | Notes |
|---|---|
| GPU generated instances (grass, scatter) | a compute pass would have to write their top level instances |
| previous transforms | not carried |
| wind | traced instances are still ; what shows has not been measured |
| geomorphing | a ray leaving the drawn (morphed) terrain may start under the traced one : step 2 moves the start of its paths onto the traced surface |
| level of detail | instance batches draw coarser meshes and impostors at distance, and fade out : the rays see every instance at full detail |
| not tried | the editor, a rebase of the render origin, several terrains |

## Step 2 : the path tracer

No NVIDIA code.

**First, a throwaway test** : a Slang compute shader that reads the acceleration structure, the storage buffers, the bindless table (`uShardBindless2D`, set 4) and uniforms set by name. The binding sets are those of `BindingSets` (textures 0, storage buffers 1, storage images 2, uniforms 3, bindless 4). The `slangc` path gets none of the preamble the GLSL path adds. Also settle how a shipped game gets its SPIR-V without `slangc`.

Then :

- Pipeline type `path-traced` : G-buffer, structure update, `PathTracePass`, lighting from its result. Shadow, SSAO, SSR, cascade and probe passes are not added. MSAA is off.
- Shaders in `shaders/compute/pt/`, in Slang, so that RTXDI and SHaRC can be included in steps 4 and 5.
- Material and light model ported from `common/path_tracing.glsl`, the reference, not from `rt_trace.comp`, which only follows diffuse bounces and clamps the roughness.
- Next event estimation with MIS, Russian roulette, a firefly clamp that the accumulation mode turns off.
- White noise per pixel and frame (the PCG hash of the reference). Not `rt_trace.comp`'s screen space offset : Ray Reconstruction wants uncorrelated samples.
- Write a path as separate functions (sample, trace, shade), so that ReSTIR PT can replay one in step 4.
- Output : linear HDR radiance and specular hit distance.
- Accumulation mode : average while camera and scene are still, restart on any change.
- Transparent surfaces drawn forward over the result.

The BRDF then exists in GLSL (raster, reference) and in Slang. A test must compare the two.

**Done when** the accumulated picture matches the offline reference, one lighting term at a time. `scripts/compare_frames.py` compares the raster with the reference today : it needs to take this pipeline. Set the thresholds once the first numbers exist.

### What is built

`render.pipeline path-traced` (Vulkan with ray queries ; elsewhere the renderer says so and takes `deferred`). `pt.status` says what is traced and how many frames are averaged.

| Where | What |
|---|---|
| `frontend/pipelines/builtin_pipelines.cpp` | the pipeline : G-buffer, `PathTracePass`, `PathCompositePass`, the forward pass |
| `features/raytracing/path_tracer.*` | the lights, the sky's importance map, the accumulation, the dispatch |
| `shaders/compute/pt/` | `path_trace.slang` (the paths), `pt_scene.slang` (rays and hits), `sky_map.slang`, `pt_glsl.slang` (the GLSL shared with the reference) |
| `shaders/traced/path_composite.*` | the result and the G-buffer's depth into the scene target |

- The BRDF, the lights and the sampling are the reference's GLSL, which the Slang shader includes (`common/pbr_direct.glsl`, `light.glsl`, `path_sampling.glsl`...). One source, so no test compares two. The choice of lobe and its weights are written again in Slang : the comparison with the reference is their test.
- Next event estimation : one analytic light a surface, emissive triangles picked by their power (the traced scene lists them, 65 536 at most), the sky through a 256 x 128 importance map. MIS (balance heuristic) for the diffuse lobe, as the reference does for emitters.
- The average restarts when the camera, the traced scene, a light, the sky, the lighting terms, the bounces or the size change (`pt.accumulate 0` : one path a pixel every frame). `pt.bounces` is 6 ; `pt.firefly_clamp` is 10, off while averaging.
- Shadow, SSAO, SSR, cascade and probe passes are not run. When something is drawn forward (translucent surfaces, particles, fog), the shadow maps and the ambient occlusion it is lit with still are.
- Terrain is traced without its morphing, and instance batches at full detail and still. Where the scene has either, a short ray towards each pixel's surface moves the start of the path onto the traced surface. Without it, morphed terrain shows black notches.
- The trace runs between passes that read what was bound once a frame (the lights, the clusters, the shadow and probe textures), so it has storage binding points (34 to 39) and texture units (60 to 68) of its own. A new pass placed there needs its own too : sharing them showed as wrongly lit glass.
- Drawing the next ray and tracing it are functions of their own. The shading is still in the loop : take it out when ReSTIR PT replays a path (step 4).

### Measured

**Against the offline reference** (`scripts/compare_frames.py reference --pipeline path-traced`, 640 x 360, accumulated) : the bias of the whole term in stops, then the error per area of 8 x 8 pixels over the term's light.

| Term | Cornell box (dragon, area light, emissive cube, sky) | Sponza, four views |
|---|---|---|
| whole picture | +0.02, 1.7 % | 0.00, 6.0 % (3.8 to 10.5 % a view) |
| direct | 0.00, 2.7 % | -0.03, 6.3 % |
| indirect diffuse | +0.01, 2.0 % | +0.07, 13.4 % |
| indirect specular | +0.13, 13.9 % | +0.03, 5.5 % |
| emission | +0.02, 1.4 % | 0.00, 0.2 % |

- **Cornell, specular** : the dragon's material has a roughness of 1.45. The raster clamps it to 1, the reference does not, and the path tracer's first surface is the raster's. With 1.0 in the material : +0.01 and 5.1 %, and 1.3 % on the whole picture.
- **Sponza, fog** : the world has volumetric fog, drawn only when all the terms are, and the reference has none. Its "whole picture" row is the four terms added up.
- **Sponza, what is left** : mostly normal mapped stone seen at an angle, where the mips of the raster and of the reference differ (as in step 1).

Thresholds to hold from now on, on the whole picture : over the views of a scene, a bias within 0.05 stop and an error within 8 % ; 12 % for a single view.

**GPU**, RTX 4070 Laptop, 1280 x 720, Release, one path a pixel :

| | Sponza | Terrain (`space.world`, from the ground) |
|---|---|---|
| G-buffer | 2.4 ms | 0.24 ms |
| path trace, 6 surfaces | 8.8 ms | 1.4 ms |
| path trace, 2 | 2.2 ms | |
| path trace, 1 (direct light) | 0.33 ms | |

The ray that moves a path onto the traced surface costs about 0.1 ms on the terrain ; on Sponza it would cost 0.3 to 0.7 ms for nothing, which is why it runs only where the geometry can differ.

### Left

| Left | Notes |
|---|---|
| noise | a picture that moves holds one path a pixel, until step 3 |
| anti-aliasing | the average is jittered only with TAA on |
| emitters on posed meshes and terrain tiles, textured ones | not in the list : found by chance, so noisier |
| roughness above 1 | the reference does not clamp it, the raster does |
| what the reference ignores too | subsurface scattering, foliage translucency, the material's ambient occlusion, lightmaps |
| glass and translucent surfaces | drawn forward over the result, lit by the raster |
| fog | drawn over the result, not path traced |
| instance batches | a path that starts on a distant impostor or a swaying one is only moved as far as its short ray reaches : not measured |
| not tried | the editor, several views, a long session |

## Step 3 : render resolution and DLSS

The first NVIDIA code. See [Licence](#licence).

### Render resolution

- G-buffer, velocity and path tracer at render resolution ; post effects, overlays, billboards, picking and UI at display resolution. `PostProcessContext` needs both sizes.
- Jitter positions : `8 x (display / render)^2`, and at least 32 for Ray Reconstruction.
- Texture mip bias : `log2(render width / display width) - 1`.
- Motion vectors : DLSS wants current to previous, in render pixels. From the engine's `current - previous` in UV, the scale is `(-width, -height)`. Check the sign of Y with DLSS's debug overlay.
- Depth is reversed : `NVSDK_NGX_DLSS_Feature_Flags_DepthInverted`.

### Guides

| Ray Reconstruction input | Source | Sky |
|---|---|---|
| colour, noisy linear HDR | path tracer | |
| diffuse albedo (not an sRGB format) | `albedo * (1 - metallic)` | 0.5 |
| specular albedo (not an sRGB format) | `SpecularAlbedoApprox(F0, roughness, NdotV)`, already in `path_tracing.glsl` | 0 |
| normals, RGB16F | G-buffer shading normals, decoded from octahedral, world space | 0 |
| linear roughness | G-buffer | 0 |
| depth | G-buffer | |
| motion vectors | velocity pass | |
| specular hit distance, with world to view and view to clip matrices (row major) | path tracer | `FP16_MAX` |

Rules from NVIDIA's integration guide : evaluate before tonemapping and before depth of field ; no exposure or sharpness input ; no dynamic resolution ; no checkerboard, no screen space dithering.

### Integration

- Ask NGX for its Vulkan extensions (`NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements` and `...DeviceExtensionRequirements`) before the instance and the device are created (`vk_context.cpp`).
- **Linux** : link `libnvsdk_ngx.a`, ship `libnvidia-ngx-dlssd.so`.
- **Windows** : NVIDIA ships `nvsdk_ngx_s.lib` / `nvsdk_ngx_d.lib` for Visual Studio, and Shard builds with MinGW. Put NGX in a small DLL built with MSVC, with a C interface that takes Vulkan handles, loaded at run time. Ship it with `nvngx_dlssd.dll` (the release one, never the develop one). Without the DLL the pipeline accumulates.
- CMake option `SHARD_DLSS`, off by default.

Without DLSS (other GPUs, option off), this pipeline only offers the accumulation mode, until NRD is added if that is wanted.

### What is built

In a build made with `SHARD_DLSS`, on a GPU that has it, `path-traced` denoises and enlarges with DLSS Ray Reconstruction. `pt.dlss` picks the mode : `quality` (the default), `off`, `dlaa`, `balanced`, `performance`, `ultra`. In every other build, and on every other GPU, the pipeline accumulates as in step 2.

```
git clone https://github.com/NVIDIA/DLSS ../DLSS      # or point SHARD_DLSS_SDK at a checkout
cmake -S . -B build -DSHARD_DLSS=ON                   # needs Visual Studio 2022 besides MinGW
cmake --build build
```

This puts `shard_dlss.dll` and `nvngx_dlssd.dll` next to the executables. They are NVIDIA code : configure with `-DSHARD_DLSS=OFF` and delete both before packaging anything.

| Where | What |
|---|---|
| `src/dlss_bridge/` | `shard_dlss.dll` : NGX behind a C interface that takes Vulkan handles, built by MSVC |
| `cmake/ShardDLSS.cmake` | the option, the checks on the SDK, the build of the bridge |
| `rhi/backends/vulkan/vk_dlss.*` | loading the DLL, NGX's extensions, the image layouts, the evaluation |
| `features/raytracing/path_tracer.*` | the mode, the guides, what one evaluation is given |

- **Two sizes** : a pipeline says at what fraction of the display it draws the scene (`RenderPipeline::RenderScale`). The scene target, the passes, velocity, the light clusters and the path tracer follow it ; the viewport, the post effects, sprites, billboards and overlays stay at the display's. The scene's depth is drawn over the viewport's when the sizes differ.
- **The upscaler's place** : `RenderPipeline::JitterPhases` and `Upscale`. Above 0 phases the camera is jittered for it, TAA stays out, velocity is on and the project's textures take the mip bias `log2(render / display) - 1`. The ray cones of the path tracer cancel it.
- **Guides** : the path tracer writes diffuse albedo, specular albedo, world normal with roughness in its fourth channel (DLSS's packed mode) and the specular hit distance.
- `pt.render_scale` (0.25 to 1) is for builds without DLSS : it draws and traces small, then enlarges bilinearly.
- The virtual functions added to `RendererAPI` and `IRenderContext` are at the end of each class, so that native plugins built before still match.

### Measured

RTX 4070 Laptop, driver 621.47, DLSS 310.9, Release. The Vulkan validation layer says nothing about the engine or NGX, through changes of mode, of size, of MSAA and of pipeline.

**Image** against the converged average of the same view, 1280 x 720 : mean absolute error of the tone mapped luminance, over its mean.

| View | No denoiser, one path a pixel | `dlaa` | `quality` | `performance` |
|---|---|---|---|---|
| Cornell box | 7.8 % | 1.3 % | 1.3 % | 1.4 % |
| Sponza, the world's camera (close to a vase) | 17.6 % | 2.2 % | 2.2 % | 2.2 % |

The DLSS pictures are 0.03 to 0.04 stop darker than the average.

**Moving**, Sponza's atrium, the camera turning 3 degrees a frame, against the average of the view it reaches :

| | Error |
|---|---|
| held still, `quality` | 1.44 % |
| turning, `quality` | 1.72 % |
| turning, `dlaa` | 1.55 % |
| turning, no denoiser | 7.07 % |

- Cornell box with mirror walls, the camera sliding 0.25 m a frame, `quality` : 1.8 % still, 2.1 % sliding.
- With nothing moving, two frames in a row differ by 1.5 % with one path a pixel and by 0.06 % with `quality` (atrium).
- Moving spheres (`physics.world`) leave no trail that shows in the pictures. Judged by eye.

**GPU time**, Sponza's atrium, 1920 x 1080 on screen :

| `pt.dlss` | Rendered at | Frame | Path trace | DLSS |
|---|---|---|---|---|
| `off` (noisy) | 1920 x 1080 | 28.3 ms | 21.5 ms | |
| `dlaa` | 1920 x 1080 | 35.4 ms | 21.8 ms | 6.8 ms |
| `quality` | 1280 x 720 | 18.7 ms | 9.6 ms | 3.4 ms |
| `balanced` | 1114 x 626 | 15.6 ms | 7.3 ms | 2.8 ms |
| `performance` | 960 x 540 | 12.9 ms | 5.4 ms | 2.2 ms |
| `ultra` | 640 x 360 | 8.8 ms | 2.5 ms | 1.4 ms |

**Conventions**, checked by flipping them in temporary code, since only the release DLL is used and it has no debug overlay :

- jitter : passed as the engine has it. Each other choice of signs gives a larger error, on the Cornell box and on Sponza.
- motion vector scale : `(-width, -height)`. Flipping X or Y alone raises the error of a moving camera, from 1.7 to 2.1 or 2.2 %.
- the view to clip matrix has Y flipped, to match pictures whose first row is at the bottom of clip space. Not flipping it changed nothing measurable.

### Left

| Left | Notes |
|---|---|
| translucent surfaces, particles, fog | drawn at render resolution before DLSS, and the guides describe what is behind them. Not tested |
| not tried with DLSS | terrain, skinned characters, the editor, several views, a long session |
| video memory | not measured |
| Linux | the bridge is for Windows only |
| DLSS Super Resolution for the raster pipelines | not done : only Ray Reconstruction, in `path-traced` |

## Step 4 : RTXDI

ReSTIR DI first ; then ReSTIR GI or PT. GI was picked : it takes the path tracer's samples as they are, where PT needs paths that can be replayed.

- [RTXDI-Library](https://github.com/NVIDIA-RTX/RTXDI-Library) 3.2, CMake option `SHARD_RTXDI`, off by default. A checkout beside the repository, like DLSS : no submodule. The library calls no graphics API : the engine allocates and dispatches everything.
- Reuse correlates samples, which Ray Reconstruction does not expect : randomise the temporal reuse (permutation sampling).

**Done when** a scene with many lights has less error against the accumulated reference at equal frame time.

### What is built

In a build made with `SHARD_RTXDI`, `path-traced` lights each pixel from reservoirs. `pt.restir_di` (1) and `pt.restir_gi` (1) turn each half off, `pt.restir_rays` (1) checks reused samples with rays. `pt.status` says which run and what they hold. Without the option the path tracer is as in step 3.

```
git clone https://github.com/NVIDIA-RTX/RTXDI-Library ../RTXDI-Library   # or point SHARD_RTXDI_SDK at a checkout
cmake -S . -B build -DSHARD_RTXDI=ON                                     # -DSHARD_DLSS=ON for both
cmake --build build
```

The library's shader headers and the engine's passes are then copied to `build/engine_resources/shaders/compute/rtxdi/`. They hold NVIDIA code : configure with `-DSHARD_RTXDI=OFF`, which removes them and their SPIR-V, and rebuild before packaging anything.

| Where | What |
|---|---|
| `cmake/ShardRTXDI.cmake` | the option, the library's host code (`ShardRtxdi`), the copy of the shaders |
| `features/raytracing/reservoirs.*` | the buffers, the RTXDI contexts, the five passes ; says it has nothing in a build without the library |
| `features/raytracing/rtxdi/` | the passes and the `RAB_*` functions, in Slang : surfaces, lights and visibility for DI, samples for GI |
| `shaders/compute/pt/` | `pt_lights.slang`, `pt_surface.slang`, `pt_secondary.slang` and `pt_accumulate.slang`, shared between the path tracer and the passes |

- **Surfaces** : a pass turns the G-buffer into surfaces and keeps the previous frame's. The history is dropped when the size, the render origin, the number of lights or of emissive triangles changes, or a frame is not traced.
- **DI** : 8 analytic lights picked uniformly and 8 emissive triangles picked by power a pixel, then visibility, temporal and spatial reuse. The engine samples its lights itself, without the library's presampled tiles. The sky stays with the path tracer's importance map.
- **GI** : the sample is where the path's diffuse ray landed, with the light leaving it. A specular ray or a miss is a candidate that brought nothing. The last GI pass adds the light, clamps and averages.
- **Specular** light bounced once or more stays with the path tracer, as does the sky.
- The path tracer works as before in every build : it declares two more bindings and takes dummies without the library.

### Measured

RTX 4070 Laptop, driver 621.47, Release, 1280 x 720. The validation layer says nothing, through changes of ReSTIR cvar, size, pipeline, bounces and `pt.dlss`.

The many-lights scene was made for the test, and is not in the repository : the Cornell box with 120 shadowed point lights and 96 small emissive cubes (1 152 triangles).

**One frame** as it reaches the screen (TAA and firefly clamp on, no DLSS), against the average of 2 000 frames without ReSTIR : mean absolute error of the tone mapped luminance, over its mean.

| Scene | Off | DI alone | GI alone | DI and GI |
|---|---|---|---|---|
| Cornell box (area light, emissive cube) | 7.9 % | 6.9 % | 5.1 % | 4.1 % |
| many lights | 14.5 % | 9.4 % | 10.2 % | 6.1 % |
| Sponza, atrium (a sun and the sky) | 6.7 % | not measured | 4.0 % | 3.1 % |

- **At equal GPU time**, on the many-lights scene : two or three paths a pixel without ReSTIR cost about as much and leave 12.4 to 12.9 %, against 6.1 %.
- **Bias**, accumulated, camera still : +0.002, -0.005 and +0.002 stop on the three scenes. Without the rays (`pt.restir_rays 0`) : -0.07 and -0.09 stop on the first two, at 0.06 ms less.
- **Camera moving** (many lights, TAA and clamp off, so that nothing but the estimator counts) : -0.002 stop still, 0.000 strafing, and the same error (12.2 and 12.3 %).

**With DLSS**, `quality`, many lights :

| | Off | DI and GI |
|---|---|---|
| still | 1.70 % | 1.51 % |
| strafing | 1.98 % | 1.75 % |
| between two frames in a row, still | 0.06 % | 0.05 % |
| Sponza, still | 1.34 % | 1.25 % |

The error hides most of what shows : without ReSTIR, the reflections of the lamps on the walls are lost.

**GPU time** of `PathTracePass`, the reservoir passes included, without DLSS at 1280 x 720, then with `quality` (traced at 853 x 480) :

| Scene | Off | DI and GI | `quality`, off | `quality`, DI and GI |
|---|---|---|---|---|
| many lights | 2.5 ms | 4.6 ms | | 2.2 ms (1.1 ms of ReSTIR) |
| Sponza, atrium | 12.7 ms | 16.2 ms | 5.7 ms | 7.3 ms |

Video memory of the surfaces and reservoirs, both halves : about 200 MB at 1280 x 720 (computed), 91 MB at 853 x 480.

On Sponza, with one analytic light, DI still lowers the noise (3.1 % against 4.0 % with GI alone) for 1 ms ; with `quality` it changes nothing measurable.

### Left

| Left | Notes |
|---|---|
| ReSTIR PT | specular and glossy bounces get nothing from GI. Needs `RAB_PathTrace`, a replayable path |
| the sky | not in the reservoirs |
| lights that move, appear or vanish | the lists are this frame's for both : a change of count drops the history, a reordering at equal count reuses the wrong light for a frame |
| moving geometry | visibility of the last frame's surfaces is traced against this frame's structures ; GI samples age out after 30 frames. Not measured |
| RTXDI's decorrelation for Ray Reconstruction, boiling filter, presampling | not used |
| not tried | terrain, skinned characters, several views, a long session |
| video memory | two or three reservoirs and two surfaces a pixel : large at 4K |

## Settings and the editor

The knobs are console variables, so that the player, the console and `project.cfg` share them : `pt.dlss`, `pt.render_scale`, `pt.accumulate`, `pt.samples`, `pt.bounces`, `pt.indirect_intensity`, `pt.firefly_clamp`, and with RTXDI `pt.restir_di`, `pt.restir_gi`, `pt.restir_rays`, `pt.restir_candidates`, `pt.restir_spatial_samples`, `pt.restir_radius`, `pt.restir_history`. The editor writes the project layer from Project Settings > Rendering > Path Tracing.

With `pt.samples` above 1, the guides and the sample ReSTIR GI takes are the first path's ; the other paths leave the same diffuse bounce out, so the average holds. On the many-lights scene, one frame's error goes from 5.95 % to 4.46 % with 4 paths (ReSTIR on, no DLSS ; cost not measured). Averaged, 4 paths with 32 candidates, 5 spatial samples, a radius of 64 and a history of 40 come within 0.002 stop of the reference.

Picking the pipeline is picking the global illumination : the world settings offer "Hardware path tracing" alone while it draws, and offer it as a way to switch to it from the other pipelines. The world's `gi.model` is not changed.

The editor's selection outlines were lost whenever the scene was smaller than the display (DLSS, `pt.render_scale`) : `ResizeScene` gave their targets the scene's size. `RenderPass::displaySized` keeps a target at the display's.

## Step 5 : optimisations

One at a time, each kept only if it pays on the test scenes.

| Optimisation | What it takes |
|---|---|
| [SHaRC](https://github.com/NVIDIA-RTX/SHARC) | three passes (sparse update, resolve, query), three buffers, 160 MiB at 2^22 entries. Needs 16-bit floats in shaders, which the device does not enable today. Compare with `rt_cache.glsl` |
| Opacity micro-maps | `VK_EXT_opacity_micromap`, baked with NVIDIA's SDK. Every candidate hit on foliage now runs the alpha test in the shader |
| Shader execution reordering | needs ray tracing pipelines ; the engine has compute and ray queries only. Only if profiling shows divergence |

## Licence

Shard is GPLv3. The NVIDIA RTX SDKs licence covers DLSS, NRD, RTXDI, RTXGI and SHaRC, and forbids using them in a way that subjects them to an open source licence. It also asks for an attribution notice. The DLSS terms restrict applications to systems with NVIDIA GPUs and ask for NVIDIA to be notified before a commercial release. Read the [current text](https://github.com/NVIDIA/DLSS/blob/main/LICENSE.txt) ; this is not legal advice.

| Option | Consequence |
|---|---|
| NVIDIA code off by default, developer builds only, never distributed | nothing to change, players do not get the feature |
| a linking exception (GPLv3 section 7) | every copyright holder must agree (two authors in the history), and it has to cover the games shipped with the engine |
| relicense | same agreement needed, a bigger decision |

A plugin or a bridge DLL does not settle this by itself. Steps 3 and 4 are built under the first row : nothing of NVIDIA's is in the repository or in a default build, and steps 1 and 2 use none of it.

## To decide

1. The licence option, before distributing anything built with `SHARD_DLSS` or `SHARD_RTXDI`.
2. Whether AMD and Intel GPUs must run this mode (then NRD and an upscaler).
3. How far transparency and glass must go in the first version.

## Not checked yet

- NRD built with MinGW.
- The licence of the Opacity Micro-Map SDK.

## Sources

Read in December 2026 : [RTXDI](https://github.com/NVIDIA-RTX/RTXDI) and its integration and bridge documents, [DLSS](https://github.com/NVIDIA/DLSS) (programming guide, RR integration guide, licence), [SHaRC integration](https://github.com/NVIDIA-RTX/SHARC/blob/main/docs/Integration.md), [RTXPT](https://github.com/NVIDIA-RTX/RTXPT), [NRD](https://github.com/NVIDIA-RTX/NRD), [Falcor](https://github.com/NVIDIAGameWorks/Falcor).
