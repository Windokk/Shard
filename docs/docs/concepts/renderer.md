# Renderer

Shard renders with OpenGL 4.6 (default) or Vulkan 1.3. Both backends use the same shaders and produce the same image. Select one with `--api opengl|vulkan` (player, editor, headless) or the `"api"` field of the project.

## Requirements

Nothing to install. The Vulkan headers, volk, vk-bootstrap, VMA, glslang and SPIRV-Reflect are submodules, and the Vulkan runtime comes with your GPU driver.

You only need the Vulkan SDK for:

- the validation layers (`SHARD_VULKAN_VALIDATION=1`)
- `slangc`, to compile Slang shaders
- `vulkaninfo` and the other SDK tools

## Render graph

Each pass declares what it reads and writes (`RenderPass::graphAccesses` and its target). `RenderGraph` (in `renderer/rhi/graph`) uses that to work out:

- the order of the passes
- which passes can be skipped because nobody uses their output
- the barriers needed between two uses of a resource
- which transient targets can share memory

The graph is independent of the graphics API and has its own unit tests.

- `render.graph [file.dot]` prints the current frame's graph, and can write it as a Graphviz file.
- A pass that names the passes it runs after reads what they wrote. This is how ping-pong targets work.

## Depth

Both backends write clip z in `[0, 1]` (OpenGL through `glClipControl`), and `engine/renderer/rhi/depth_convention.hpp` is the one place that says what the values mean.

| | Near | Far | Nearer passes | Cleared to |
|---|---|---|---|---|
| View passes (scene, prepass, G-buffer, velocity) | 1 | 0, or infinity | `Greater` | 0 |
| Shadow maps | 0 | 1 | `Less` | 1 |

Views use **reversed Z** in a `D32F` buffer : the precision of a float then spreads evenly over the distance, so a scene can reach the horizon without the far surfaces flickering. Set `infiniteFarPlane` on a camera to stop clipping at all ; `farPlane` still bounds lights, shadows and fog. Shadow maps keep the standard direction, their range being short and their biases tuned for it.

In a pipeline of your own :

- build a view projection with `Depth::ViewPerspective` or `Depth::ViewOrtho`, a shadow one with `Depth::ShadowPerspective` or `Depth::ShadowOrtho` ;
- use `Depth::kViewNearer` (the default of a pipeline) rather than a literal compare operation ;
- in a shader, include `common/depth.glsl` : `IsEmptyDepth`, `PositionFromDepth` and `LinearViewDepth`. A depth value is the NDC z itself, with no `* 2 - 1`.

`Camera::GetGizmoProjection` gives a conventional OpenGL projection for libraries that expect one (ImGuizmo).

## Shaders

Shaders are written in GLSL 4.3. For Vulkan, `ShardShaderCompiler` compiles them with glslang using the relaxed Vulkan rules:

- loose uniforms are collected into one uniform block
- resources are assigned a descriptor set by kind: 0 textures, 1 storage buffers, 2 storage images, 3 uniforms, 4 bindless textures
- `sampler2D(handle)` reads from the bindless array

Some drivers allow only 32 samplers in a fragment shader. `lit.frag` keeps its sampler units for the material's textures (or the G-buffer), the sky, four reflection probes, one array per kind of shadow map, and the emission, occlusion and subsurface maps. The engine's other textures (AO, reflections, lightmap pages, GI probe atlases) are read through bindless handles. The layout is listed at the top of `lit.frag`.

SPIRV-Reflect runs on the output. A compiled program is saved as a `.spvpack` (SPIR-V plus reflection data), keyed on a hash of the sources, defines and compiler version, so a stale file is never loaded. For shaders inside a plugin folder (one that holds `shard-plugin.json`) the file is written to the user's cache directory instead, never next to the plugin, so the plugin's signature stays valid. A `.spvpack` placed there before signing is read first.

```
ShardShaderc <shader root> <output dir> [--define NAME[=VALUE]] [--only name] [--reflect] [--force] [-j n]
```

`--define` builds a permutation. At runtime `Shader::GetVariant` does the same, for example for the G-buffer and deferred variants of `lit.frag`.

### Slang

`.slang` files work on Vulkan only. They are compiled with `slangc` (from the Vulkan SDK, or the path in `SHARD_SLANGC`), with `vertexMain`, `fragmentMain` and `computeMain` as entry points.

Uniforms that the engine sets by name go in the constant buffer at `[[vk::binding(0, 3)]]`. Textures are `Sampler2D`. See `shaders/examples/slang_tint.slang`.

On Vulkan, `Shader::Create(file, file)` loads a Slang shader directly, and shaderc precompiles them (skipped when `slangc` isn't found). Materials can't use Slang shaders, and there is no Slang compute asset.

## Render pipelines

A render pipeline asset defines how a frame is built. They live in `resources/engine_resources/pipelines/*.renderpipeline`. Pick one with `"renderPipeline"` in the project, or switch at runtime with `render.pipeline <name>`. The name `auto` lets the renderer choose : forward+, then deferred once the scene holds 20000 instances or more (grass, trees), because deferred shades each pixel once however many blades overlap. It goes back to forward+ only after 3600 frames under 2000 instances, as every switch rebuilds the frame. The deferred G-buffer pass has a depth prepass like the forward one.

| Pipeline   | Description                                                                                                   |
|------------|---------------------------------------------------------------------------------------------------------------|
| `forward+` | Default. Meshes are lit while drawn, using clustered lights, a depth prepass and MSAA.                         |
| `deferred` | Opaque and masked geometry is written to a G-buffer and lit in one fullscreen pass. With MSAA on, the G-buffer is multisampled and the pass lights every sample, so the edges are anti-aliased as in `forward+`. Translucent geometry and the sky are still drawn forward. |
| `path-traced` | The G-buffer's surfaces are lit by a path tracer on the GPU's ray tracing hardware : direct and bounced light, shadows and reflections. Vulkan and a GPU with ray queries ; `deferred` elsewhere. The picture is clean once the camera and the scene are still and the frames are averaged, noisy while they move ; developer builds made with `SHARD_DLSS` denoise and enlarge it with DLSS Ray Reconstruction, and those made with `SHARD_RTXDI` pick and reuse their light samples with ReSTIR. No MSAA. See [`path-tracing.md`](../../design/path-tracing.md). |

To add one, implement `RenderPipeline` and register it with `RenderPipelineRegistry`.

`pt.status` says what `path-traced` traces and how many frames it has averaged ; `pt.accumulate`, `pt.bounces` (6) and `pt.firefly_clamp` set it, and `pt.render_scale` (1) draws and traces the scene smaller, then enlarges it. In a build with DLSS, `pt.dlss` (`quality` ; `off`, `dlaa`, `balanced`, `performance`, `ultra`) picks its mode and `pt.render_scale` is ignored while it is on. `pt.samples` (1) traces that many paths a pixel every frame. `pt.indirect_intensity` (1) multiplies the light bounced between surfaces ; direct light, reflections and what is seen through glass are unchanged. In a build with RTXDI, `pt.restir_di`, `pt.restir_gi` and `pt.restir_rays` (all 1) set ReSTIR, and `pt.restir_candidates` (8), `pt.restir_spatial_samples` (2), `pt.restir_radius` (32 pixels) and `pt.restir_history` (20 frames) tune it.

In the editor, all of these are in **Project Settings > Rendering > Path Tracing**, shown while the path-traced pipeline is picked, and saved to `project.cfg`. The pipeline computes all the lighting, so the world's **Global Illumination** model then reads **Hardware path tracing** and nothing else, and SSAO and screen-space reflections are greyed out (translucent surfaces, drawn forward, still take them). The world keeps its own choices for the other pipelines. Picking **Hardware path tracing** as the model while `forward+` or `deferred` draws switches the project to `path-traced`.

It draws the Lit view only, and `forward+` draws the others.

The editor's view modes work with both raster pipelines. In `deferred`, the lighting pass draws the Normals, Depth, Unlit, GI, SSAO and Shadow Cascades views from the G-buffer. The G-buffer pass writes the UVs, Lightmap UVs and Wireframe colours in place of the albedo. The Shaded Wireframe lines come from one more sweep over the G-buffer's draws. To support the view modes in your own pipeline, set `RenderPass::debugViewRole` on its passes. A pipeline whose `SupportsView` returns false for a view falls back to `forward+` while that view is on.

**Lighting programs** (deferred) : the lighting is compiled to hold only what the frame uses among local lights, subsurface / clear coat / translucency, probes and screen or probe reflections, and a sun with a size. A debug view takes the program that holds everything. The picture is the same as with the single program that holds everything ; on an RTX 4070, the pass of a sunlit outdoor scene costs 0.22 ms instead of 0.38 in Vulkan and 0.24 ms instead of 0.99 in OpenGL. Each program is compiled the first time it is needed (about 0.2 s), then cached. `+render.lighting_variants=0` keeps the single program.

## Ambient occlusion and contact shadows

The screen-space pass computes ground-truth ambient occlusion (GTAO) from the depth and normal prepass. It darkens indirect diffuse light, with a multiple-bounce correction from the surface colour, and indirect specular light. *Power* 1 is the physical value. The same pass traces short contact shadows towards the first shadow-casting directional light, over *Contact Shadows* meters (`ssao.contactShadowLength`, 0 turns them off). Both need *Enabled* in the world's SSAO settings.

A directional light with a non-zero *Source Size* (angular radius in degrees, about 0.27 for the sun) casts percentage-closer soft shadows: the penumbra widens with the distance to the occluder, as in the path tracer. At 0 the shadow keeps the fixed filter of the project settings. TAA hides the sampling noise of both effects.

**Half resolution** : both are computed at half the width and height, then brought back up along the depth of the full picture (`render.ssao_half_resolution`, on by default ; off computes every pixel, about 4 times the cost of the pass). Thin creases come out a little lighter at half resolution. Each of the 3 directions takes 6 samples per side (`render.ssao_steps`, 2 to 16 ; 8 is a little smoother and about a quarter slower).

The GPU occlusion culling of a pass is skipped below `render.occlusion_min_triangles` submitted triangles (250000), where its depth pyramid and dispatches cost more than drawing everything.

## Anti-aliasing

Only one anti-aliasing system runs at a time : *Project Settings > Rendering > Anti-aliasing > Method* is **None**, **MSAA** or **TAA** (`rendering.antiAliasing` in the project file : `none`, `msaa` or `taa`). MSAA is the default, with the samples chosen below it. `render.msaa on` turns TAA off and `render.taa on` turns MSAA off. A project file that turns both on is read as TAA.

MSAA smooths geometry edges only. Temporal anti-aliasing (`render.taa on|off` at run time) offsets the camera by a sub-pixel amount every frame and accumulates the previous frames, which also smooths shading and highlights. It runs on the linear HDR scene before the post-process effects, follows motion with the velocity map and clips the history against the neighbourhood of the current frame. It is off in the debug view modes. Overlays drawn on the finished image (editor gizmos, grid) are not offset.

Independently of TAA, the lit shader widens the roughness where the normal changes quickly across a pixel, so small curved or normal-mapped highlights do not sparkle.

## Shadows

The shadow settings are in *Project Settings > Rendering*, in the *Shadows*, *Directional Shadows*, *Spot Shadows* and *Point Shadows* groups. They are saved in `rendering.shadows` in the project file and applied at once (the shadow maps are rebuilt when a resolution, the number of cascades, *Double-sided Casters* or *Conservative Rasterization* changes; everything else takes effect on the next frame).

The suns share 9 cascade map slots, and each takes one per cascade : with 3 cascades 3 suns cast shadows, with 4 or 5 only 2, with 6 only 1. The suns beyond that are unshadowed.

Resolutions are the side of a square map in texels. A sun has one map per cascade (three by default), so its memory is the number of cascades times the square of its resolution.

The maps of each kind of light are the layers of one texture array : one for the suns' cascades, one for the spot lights, one cube map array for the point lights. `lit.frag` reads each array through a single sampler, so the number of shadowed lights does not use up sampler units. The arrays are sized to the lights that have a shadow slot, and are rebuilt when one is added beyond their size.

| Setting | Key | Default | |
|---|---|---|---|
| Enable Shadows | `enabled` | on | Off, every light is unshadowed. |
| Distance | `distance` | 0 | How far from the camera (along its view direction) shadows are drawn, in world units, for every kind of light and the fog. They fade out over the last 10 %. The camera still renders up to its own far plane. The sun's cascades are fitted to this range, and point and spot lights entirely beyond it render no shadow map. 0 follows the camera's far plane. `directionalDistance` is accepted as another name of `distance`. |
| **Directional** | | | |
| Resolution | `directionalResolution` | 2048 | Side of each cascade's map. |
| Cascades | `cascadeSplits`, `cascadeColors` | 3 cascades (splits 0.27, 0.54; red, green, blue) | Edited as a bar : drag a handle to move the split between two cascades, right-click it to merge them, *Split* / *Remove* add or drop one. `cascadeSplits` holds where each cascade but the last ends, as a fraction (0 to 1, ascending) of the range from the camera's near plane to *Distance* ; `cascadeColors` holds one `[r, g, b]` per cascade, shown in the Shadow Cascades debug view. 1 to 6 cascades. |
| Stabilize Cascades | `stabilizeCascades` | on | Snaps each cascade to its texels so shadows don't shimmer when the camera moves. |
| Caster Range | `casterRange` | 500 | How far from a cascade, towards the sun, casters are still drawn. A caster further than this casts no shadow on it. |
| Double-sided Casters | `directionalDoubleSided` | on | Draws both faces into the sun's maps. With it off, only the faces turned away from the sun are drawn, which lets light through the edges of single-surface roofs and walls. |
| Conservative Rasterization | `directionalConservativeRaster` | off | Draws every texel a caster touches (it costs about three times the time of a cascade on a dense level, hence off by default), so a gap thinner than a texel (the joints of a model) doesn't let a line of light through. Needs `GL_NV_conservative_raster` (OpenGL) or `VK_EXT_conservative_rasterization` (Vulkan) ; ignored on a GPU without it, and the two APIs then differ by a thin line of light. Tiled surfaces (terrain) are never drawn conservatively : Vulkan would rasterize the zero-area triangles of their skirts and draw lines of shadow along the tile edges. |
| Normal Bias | `directionalNormalBias` | 2 | Texels the lit point is moved along the normal before the lookup, more on a surface that grazes the light. |
| Depth Bias | `directionalDepthBias` | 0.75 | Constant depth offset, in texels. |
| Slope Bias | `directionalSlopeBias` | 1 | Scale of the receiver plane bias that follows the surface's slope across the filter. |
| Filter Radius | `directionalFilterRadius` | 2 | The filter takes (2 × radius + 1)² taps. 0 is a single hardware filtered tap. |
| Filter Spread | `directionalFilterSpread` | 1 | Distance between two taps, in texels. |
| **Spot** | | | |
| Resolution | `spotResolution` | 1024 | Side of a spot light's map. |
| Depth Bias / Minimum Depth Bias | `spotDepthBias` / `spotMinDepthBias` | 0.0005 / 0.00005 | Slope scaled bias and its floor, in depth units of the map. |
| Filter Radius / Spread | `spotFilterRadius` / `spotFilterSpread` | 2 / 1 | Same as the sun's filter. |
| **Point** | | | |
| Resolution | `pointResolution` | 1024 | Side of each of the six faces of a point light's cube map. |
| Depth Bias | `pointDepthBias` | 0.02 | In world units. |
| Filter Samples / Radius | `pointFilterSamples` / `pointFilterRadius` | 20 / 0.05 | Taps (1 to 20) spread on a disc of that radius, in world units at the surface. 1 is a hard edge. |

**Shadow cache** : the maps of a frame are kept while nothing that casts into them changes, so a still scene pays nothing for them. `+render.shadow_cache=0` draws them every frame, to profile them.

## Area lights

A light of type `Rect` or `Disc` emits from a surface facing the actor's forward direction, on one side only. `width` and `height` are its size in meters (a disc uses `width` as its diameter), and the scale of the actor does not change it. *Intensity* is the one of a point light seen from far in front : the emitting surface has a radiance of intensity divided by its area, so a larger light at the same intensity is softer, not brighter.

In real time the diffuse light is the exact irradiance of the rectangle (a disc is an eight-sided polygon of the same area). The reflection is the share of the specular lobe that the shape of the light covers, with the lobe approximated by a stretched cosine lobe : it keeps the shape and the grazing-angle elongation of the reflection, with a brightness between 25 % below and 10 % above the path tracer's on the test floors. The path tracer, the lightmaps and the GI probes sample the surface, so they also give the soft shadows ; in real time the shadow is the one of a point light at the centre, with a hard edge, and takes one of the point light shadow slots. The emitter itself is not drawn : add an emissive mesh to see it.

## Material layers

The lit shader (`shaders/mesh/lit`) has two optional inputs besides albedo, metallic, roughness, normal and emission. Add them with *Add parameter* in the material editor.

| Parameter | Default | |
|---|---|---|
| `aoMap` | white | Ambient occlusion baked in the model's UVs (red channel, so a packed occlusion-roughness-metallic texture works). It darkens indirect light only, combined with the screen-space occlusion by taking the darker of the two. |
| `clearcoat` | 0 | Strength of a thin transparent varnish over the material (car paint, lacquered wood, wet surfaces). |
| `clearcoatRoughness` | 0.1 | Roughness of the varnish. |
| `normalStrength` | 1 | Scales the slopes of `normalMap`: 0 ignores it, below 1 softens an overly strong map that speckles folds and grazing surfaces. |

The varnish reflects like a dielectric along the geometric normal, without the normal map, and takes from the layers below what it reflects. It reflects lights, the sky and reflection probes, not screen-space reflections. The path tracer renders it too ; it ignores `aoMap`, since it traces the occlusion itself, and the GI probe and lightmap bakes ignore the varnish.

## Opacity

A `lit` material computes its opacity as albedo alpha × `opacityMask` (red channel) × `opacity`.

| Render mode | Settings | Effect |
| --- | --- | --- |
| Opaque | none | the opacity is ignored |
| Masked | `opacityMask`, `alphaCutoff` (0.5) | pixels below the cutoff are not drawn |
| Translucent | `opacity` (1), `opacityMask` | blended over what is behind |

The Material Editor shows these in its Opacity section. Every edit applies to the loaded material at once ; Save writes the file, Revert goes back to it.

A shader groups its parameters for the Material Editor with a comment : `// @group Subsurface` before a uniform or a sampler opens a group, which holds every declaration up to the next `// @group` (alone, it closes the group). The editor shows each group as a collapsible section and as a submenu of *Add parameter*, and the comment at the end of a declaration is the tooltip of the parameter. The groups may be declared in an included file too. The `lit` shader has the groups Clear coat, Foliage, Emissive, SSR, RC (both set by the engine), Subsurface and Transmission. A material whose `recievesShadows` is false gets neither the shadow maps nor the contact shadow, in the forward and deferred pipelines.

Shadow maps read the mask too : a masked surface casts a shadow with the same holes.

Limits : the SSAO prepass, the path tracer and the bakes do not read the mask. The `unlit` shader keeps its fixed 0.5 cutoff on its texture alpha.

## Foliage

Two parameters of the `lit` material (add them with *Add parameter*), both off at 0, for leaves and grass :

| Parameter | Default | |
|---|---|---|
| `translucency` | 0 | Thin surface : the share of the light that reaches its back and comes through, lighter when looking into the light. It works with every light, in the forward and the deferred path (the G-buffer's fourth extra channel carries it), also with a light strictly behind the surface : the shadow of that light is looked up from the far side, so a sheet does not shadow itself (a grass batch keeps its own shading). Combine with `Double-sided` casters for the shadows. |
| `instanceVariation` | 0 | On an instance batch, each instance is a little lighter or darker and off in hue, from 0 (none) to 1. Ignored outside a batch, and by a shader that includes `lit.frag` with `SHARD_CUSTOM_SURFACE`. |

The path tracer and the bakes read neither.

## Subsurface scattering

Skin, wax, jade, marble, ears and fingers in front of a light : the light that enters the surface scatters inside it and comes out somewhere else, softer and tinted. Six parameters of the `lit` material (add them with *Add parameter*), all off while `subsurface` is 0 :

| Parameter | Default | |
|---|---|---|
| `subsurface` | 0 | From 0 to 1, how much of the diffuse light scatters. |
| `subsurfaceColor` | `[1, 0.4, 0.25]` | The colour the light takes in the surface. Only the proportions between the channels count : the channel that stays high is the one that goes furthest (red for skin, green for jade). |
| `subsurfaceRadius` | 0.01 | Meters : how far the light spreads. Under a centimeter the effect fades, because it would not show. It is also the unit of the thickness below. |
| `thickness` | 0 | Meters, the thickness of the part where `thicknessMap` is 1. The light that reaches the back of a part comes out of the front tinted by the depth it crossed (the thickness over `subsurfaceRadius`). The depth is the larger of this thickness and the one the shadow map measures (below), so it can stay 0 on a closed mesh. The glass reads the same parameter. |
| `subsurfaceMap` | white | Texture : the rgb multiplies `subsurfaceColor` (veins, lips), the alpha is a weight, so that skin scatters and the eyes, hair or clothes of the same material do not. |
| `thicknessMap` | white | Texture : the red channel is the local thickness from 0 to 1, bake it from the mesh (ears, fingertips, nostrils thin, the skull thick). |

What it does, with every directional, spot and point light, in the forward and the deferred path (the G-buffer's sixth target carries it, RGBA8 : the amount times the colour, and the optical depth) :

- the diffuse light wraps past the terminator, the further for the channel that scatters the furthest, so that the shadow edge turns red instead of going black (near the terminator that part ignores the shadow map, which only holds the object's own back there, so a real occluder close to the terminator can leak a little) ;
- the light that reaches the back of a part comes through, tinted, brighter when looking into the light. On a closed mesh (a hand, an ear) the distance it crosses is read from the light's shadow map, between the first surface it meets and the point you see, so the fingers glow and the thick wrist stays dark ;
- the screen-space occlusion weighs less in the crevices, because the scattered light comes back out of them.

In the deferred pipeline a screen-space blur finishes the job : after the lighting (before the fog and the anti-aliasing), the diffuse light of the subsurface pixels is blurred along x, then along y. The kernel is the radial distribution of Burley's normalized diffusion : a sharp core, so that the relief and the shadows keep their shape, and a long tail that carries the colour. Its width per channel is `subsurfaceRadius` times the tint of `subsurfaceColor` (red wider than blue for skin). A neighbour is weighed by its distance in the scene, depth included, not on the screen : light does not jump from a finger to what is behind it, and the blur narrows on a slope. Only subsurface pixels are gathered. The strength is the `subsurface` amount times the console variable `render.sss.blur` (0 off, 1 default).

The highlights, the reflections and the emission are not blurred : the lighting pass writes in the alpha of each subsurface pixel the share of its colour that is diffuse light. That light is divided by the albedo before the blur and multiplied back after, so the texture stays sharp. The narrowest channel keeps at least 35 % of the width of the widest, to avoid a colour fringe on a lit edge next to a shadow. With the temporal anti-aliasing the taps move from frame to frame. The forward pipeline has no blur.

Limits : the in-shader part is a model in the lighting, so it does not bleed across a shadow edge, and the blur only reaches the pixels of the screen. The thickness read from the shadow map is the distance to the first surface the light meets : it ignores the shape of the object between, so a thin gap between two fingers counts as thickness, and an unrelated occluder dims the light by its distance. It needs the light to cast shadows. A sheet (a leaf, a petal) lets the light of a spot, point or sun behind it through with its shadow looked up from the far side. For a leaf use a masked, double-sided material, a `thickness` of a millimeter or two and a `subsurfaceRadius` of a few millimeters. Area lights, the grass shading, the path tracer and the bakes do not read it. The two maps take sampler units 20 and 21.

## Glass

A material with `renderMode` `translucent` and a `transmission` above 0 is glass : light goes through it instead of scattering back as diffuse. The albedo tints what is seen through it, and its reflections stay as for any material.

| Parameter | Default | |
|---|---|---|
| `transmission` | 0 | Share of the diffuse light replaced by what is behind, 1 for clear glass. Write it with a decimal point (`1.0`). |
| `ior` | 1.5 | Index of refraction (water 1.33, glass 1.5, diamond 2.4). |
| `thickness` | 0 | Metres of material behind the surface. 0 is a thin wall (window pane, bulb) : nothing bends. Above 0 it is a solid body ; give about its depth. |
| `attenuationColor` | 1, 1, 1 | Colour white light has after `attenuationDistance` inside a solid body. |
| `attenuationDistance` | 0 | Metres. 0 turns the absorption off. |

Roughness frosts the glass. `transmission` does nothing in the other render modes.

The rasterizer draws glass after everything else, sky included, and reads a blurred-by-level copy of that image behind each pixel. Limits of that :

- glass is not seen through other glass : only the nearest transmissive surface shows ;
- one bend over `thickness`, not one on entry and one on exit, so a solid sphere does not turn the image upside down as it does in the path tracer ;
- only what is on screen can be refracted, and screen-space reflections are not applied to glass in deferred ;
- fog is added afterwards, from the depth of what is behind or of the glass itself, not both.

Glass casts no shadow, neither in the shadow maps nor in the path tracer and the bakes : no tinted shadows, no caustics from lights. The path tracer refracts on each face of a solid body (use a closed mesh) and lights seen through glass are reached by chance, so it needs more samples there ; it draws no highlight of point, spot or directional lights on the glass itself. The GI probe bounces that hit glass treat it as opaque.

## Volumetric fog

*World Settings > Volumetric Fog* (`fog` in the world file) fills the world with a participating medium that the sun, the spot lights and the point lights scatter in, with the shadows of the sun and the spot lights. It is marched at half resolution in the `deferred` and `forward+` pipelines, on the linear HDR scene before TAA, in the Lit view only.

| Setting | Default | |
|---|---|---|
| Density | 0.02 | Extinction per meter at the base height. |
| Albedo | 0.9 | Colour of the scattered light. |
| Anisotropy | 0.5 | 0 scatters evenly ; towards 1 the glow concentrates around the lights seen head on. |
| Base Height / Height Falloff | 0 / 0.1 | The density decreases exponentially above the base height. |
| Max Distance | 60 | How far the fog is marched, and how much of it covers the sky. |
| Ambient | `[0.02, 0.025, 0.03]` | Light scattered where no light reaches. |

Limits : the path tracer and the bakes have no fog, a translucent surface takes the fog of the opaque surface behind it, and point and area lights are not shadowed in it.

## Ambient

*World Settings > Ambient* sets `ambient_color` in the world file : an HDR `[r, g, b]` (a component can exceed 1) added to every surface, scaled by its albedo, on top of the lighting. A single number `ambient_intensity` is accepted too and read as a grey. A material can override it with an `ambientColor` uniform (`[r, g, b]`).

## Global illumination

*World Settings > Global Illumination* picks how a world gets its indirect light (`settings.gi` in the world file, `gi.model` in the console) :

| Model | What it does |
|---|---|
| Auto (default) | The lightmaps on static models, the probe volumes where one exists, else the sky. |
| Off | The sky and the ambient colour only. |
| Baked lightmaps | The lightmaps on static models, frozen. |
| Probe volumes (DDGI) | Probe volumes, with the lightmaps as the base layer. |
| Probe volumes (NVIDIA RTXGI) | The same volumes, updated by the [NVIDIA RTXGI-DDGI](https://github.com/NVIDIAGameWorks/RTXGI-DDGI) SDK. Vulkan only (elsewhere it behaves as Probe volumes (DDGI)), and only in a build with `SHARD_RTXGI` on. |
| Radiance cascades | Camera-centred 3D cascades traced in the scene (below). Where they do not reach, the probe volumes and the lightmaps light the surface. |
| Ray traced (hardware) | Rays from every visible pixel, traced by the GPU's ray tracing hardware (below). Vulkan, a GPU with ray queries and the deferred pipeline ; elsewhere it behaves as Probe volumes (DDGI). |

Each model has settings the editor generates (`gi.settings`, saved with the world). `gi.status` says which model is in use, `gi.timings` the GPU time of its passes (with `render.gpu_timers true`). Bakes (lightmaps, probes) work whatever the model.

### Ray traced (hardware)

From every visible pixel, paths are traced in acceleration structures built over the scene's triangles (`VK_KHR_ray_query`), lit at each hit by the lights, their shadows, the emissive surfaces and the sky. One frame is noisy : it is averaged with the previous frames, followed through motion, then filtered across neighbouring pixels of the same surface. The indirect diffuse light has the detail of the picture, contact shadows included, and there are no probes to place or to leak.

| Setting | Default | |
|---|---|---|
| `samples` | 1 | paths per pixel and per frame (1 to 8) |
| `bounces` | 2 | surfaces a path goes through (1 to 4). A bright closed room is too dark with 2 ; 4 is closer to the path tracer and costs about twice the tracing time |
| `feedback` | on | a path ends with the light the last frame found on the surface it reached, so more bounces add up over the frames at almost no cost. Only surfaces that were on screen have it |
| `cache` | on | accumulation in the world : the light is also added up in cells laid on the surfaces, which keep it while off screen. What comes into view while the camera turns starts from there instead of from its own ray |
| `history` | 32 | frames averaged at most. Higher is calmer and follows a change of light more slowly |
| `filterPasses` | 4 | passes of the spatial filter (0 to 5) |
| `intensity` | 1 | |
| `debug` | off | `irradiance` shows the light alone, `noisy` one frame of it, without the reused light |

The quality presets cap them : `low` traces one path of one bounce, `medium` one of two bounces, `high` at most two paths.

Lightmapped surfaces keep their lightmap. Glass and the forward+ pipeline are lit by the probe volumes and the sky. Bounce light ignores normal maps, and a skinned mesh is traced in its bind pose.

### Radiance cascades

A cube of cascades follows the camera. Cascade 0 has the densest probes (every 0.5 m by default) with a few directions each (4x4) and short rays (1 m) ; each cascade above has 2x fewer probes per axis, 4x more directions and rays 4x longer, so together the rays go out to tens of metres. The rays are traced in the scene's BVH (the one the probe volumes use, built once when the model is chosen) and shaded like a probe's : the lights, their shadows, the materials, and the light the surface already gets, read back from the previous frame. A ray that finds nothing in its interval lets the cascade above complete it ; the sky only enters at the last cascade, and a scene with no sky gets none. The cascades are merged from the coarsest to cascade 0, each probe interpolating the 8 probes above it and dropping the ones a wall hides from it ; cascade 0 is projected on L2 spherical harmonics, which the surface shader reads (8 probes, weighted by distance, the side of the surface and what the probe sees in its direction). The diffuse light does not depend on the screen : there is no off-screen case, and glass and the forward and deferred pipelines are lit the same way. Models that move (a changed world matrix, or static lighting off) are traced from a second BVH, so they light and shade their surroundings ; a skinned mesh is traced in its bind pose and an instance batch (grass) stays static. Rough surfaces (roughness above 0.2, fully from 0.6) also reflect the cascades' light, blurred by their roughness ; smooth ones keep the sky, the reflection probes and SSR.

**Stability.** Each frame adds new rays to what the probes remember. After a light, a model or the sky changes they all follow quickly ; while the lighting stays the same each probe relies more and more on what it remembers, and the noise of the indirect light dies down. A camera move only brings new probes in at the edge of the cascades : those follow quickly, the others keep what they have gathered.

**Past the cube.** A *far field*, one coarse set of probes (at most 24 per axis, 64 m wide by default, so 2.7 m apart), is traced a few probes at a time and takes over from the cascades towards the edge of their cube. It lights what is in the distance and the bounces out there ; being coarse, it can let light through a thin wall that the cascades would stop.

**Sharp reflections.** When SSR runs (deferred pipeline, with its temporal filtering), the reflection rays that leave the screen or that the screen cannot answer are traced in the BVH and lit like a probe ray, so a smooth surface reflects what is behind the camera. It costs about one ray per traced pixel (SSR's *Resolution* divides it) : 2.6 ms at 1280x720 at full resolution on an RTX 4070 laptop. Only pixels under SSR's *Max Roughness* trace.

Limits : thin walls do not leak in the test scene (two rooms and a 0.2 m wall, whatever the position of the world against the probes) but a thin wall that moves leaks for up to half a second ; without SSR the specular is only the soft SH reflection.

| Setting | Default | |
|---|---|---|
| Quality | medium | The probes of cascade 0 per axis : 16, 24, 32, 48 (the cube stays 16 m wide at the automatic spacing : 1, 0.67, 0.5 and 0.33 m). More probes means more rays : see the timings below. |
| Cascades | 4 | 2 to 5, within what the grid allows (each cascade halves it). |
| Cascade 0 spacing | auto | Distance between probes of cascade 0 ; 0 is `16 m / grid`. The cube is `grid x spacing` wide, so a large scene wants more. |
| Cascade 0 directions | 4 | Texels per side of the direction map of cascade 0 ; each cascade doubles it. |
| First interval | auto | Length of cascade 0's rays, 0 is twice the spacing (never less than a cell's diagonal) ; each cascade's interval is 4 times the one below. |
| Bounce gain | 0.9 | Share of the light of a surface that its neighbours read back (below 1). |
| Intensity | 1 | |
| Far cascades : trace 1 frame in | 2 | The cascades from the third on change slowly and are traced in turns. |
| Merge wall rays | 2 | 0 none (cheapest, the light of the next room leaks through walls), 1 each direction checks its own path, 2 also checks that the upper probes are on the same side of a wall. The tests are refreshed over 32 frames while the geometry changes, so a moving model takes that long to be seen. |
| Far field size | 64 m | Side of the far field ; 0, or no more than the cube of the cascades, turns it off. |
| GPU budget | 0 (none) | Milliseconds the cascades may cost. Over it, their rays are traced less often, in three steps : the far cascades and the far field first, then cascade 1, then cascade 0. Light then takes longer to follow a change. It is a best effort : at the last step the pass can still be over (medium on Sponza goes from 2.6 to 1.9 ms). The GPU timers are switched on while a budget is set. |
| Traced reflections | on | The SSR misses traced in the BVH (above). Off under the Low quality preset. |
| Debug view | off | irradiance, confidence (how much of the probes around the pixel are usable), weight. |

**Cost.** `RCPass` on Sponza at 1280x720, RTX 4070 laptop, camera still : low 1.2 ms, medium 2.6 ms, high 3.6 ms plus the far field, ultra 9 ms plus the far field (OpenGL ; Vulkan is a little cheaper). A moving camera averages about 5 ms at medium, with peaks around 14 ms, as the probes entering the windows are tested. The project's [quality preset](#quality-presets) caps the quality.

`gi.timings` lists the passes : RC Trace, RC Visibility, RC Merge, RC SH (the traced reflections are part of `SSRPass`).

Other limits : past the far field the probe volumes and the lightmaps of the world, or nothing, light the surface ; a lightmapped surface keeps its lightmap, the cascades only light the dynamic ones ; 16 directions per probe make the shadows of thin things soft.

## Reflection probes

A **Reflection Probe** (*Add Component > Reflection Probe*) is a box of the world whose surfaces reflect a picture of what surrounds its actor, instead of the sky : indoors, a glossy surface reflects the walls of the room, not a sky it cannot see. Without a probe the reflection is the world's skybox, filtered by roughness. *Intensity*, under the skybox in the World Settings (`skyIntensity` in the world file, default 1), scales the sky everywhere it lights or shows : the background, the image-based lighting, the GI probes, the path tracer and the bakes. Rebake probes, lightmaps and reflection probes after changing it.

*Bake* path traces the whole sphere around the actor with the offline raytracer (so the picture holds the lights, the bounces and the sky as the world has them) and saves it as an equirectangular `.hdr` in the project's `reflection_probes` folder, referenced by the world file like the baked GI probes. The picture is then loaded as a skybox would be : a cubemap, and a prefiltered cubemap with one level per roughness. `reflection.bake` and `reflection.status` do the same from the console.

| Field | Default | Meaning |
| --- | --- | --- |
| Half Extent | 5, 3, 5 | The box the probe covers, centered on the actor (it does not follow the actor's rotation or scale). |
| Bake Resolution / Samples / Bounces | 1024 / 256 / 4 | Width in pixels of the picture (the height is half), samples per pixel, light bounces. |
| Intensity | 1 | Multiplier on the light of the reflection. |
| Blend Distance | 1 | Distance inside the edge of the box over which the reflection fades into the sky's. |
| Box Projection | on | Corrects the lookup for the size of the box, so the reflection of a wall lands where the wall is. Turn it off for an open area. |

Only a material with *useEnvReflections* reflects a probe. **Up to four probes are used at a time**, the ones nearest to the camera. Where their regions overlap, the smaller box comes first and the larger ones fill what its fade leaves, so a probe for an alcove can sit inside the one of the hall. Overlap two neighbours by about their Blend Distance for a seamless transition.

## Screen-space reflections

*World Settings > Screen-Space Reflections* (`ssr` in the world file, off by default) makes a shiny surface reflect what the screen shows where its reflected ray lands, in place of the reflection probe's or the sky's. What the screen does not show falls back to them : a ray that leaves the screen, goes behind an object or finds nothing weighs 0. Only a material with *useEnvReflections* takes it, like the probe and the sky. Same shaders on OpenGL and Vulkan.

It is a chain of compute passes, the `SSRPass` of the render graph (after the SSAO depth + normal prepass, which it reads, and before the lighting) :

There are two paths. The **filtered** one runs with the deferred pipeline and *Temporal* on, the **mirror** one otherwise.

1. **Hi-Z** : a pyramid of the closest depth of the prepass. Built by the shared `ScreenSpaceService`, like the colour pyramid (the occlusion culling builds its own chains through it, in the opposite "farthest depth" mode).
2. **Colour** : the previous frame's HDR picture and its mips (the blur of a rough reflection). The scene is lit after the chain, so the colour a reflection shows is the last frame's, looked up where the camera had it.
3. **Surface** (filtered path) : the normal-mapped normal and the roughness, copied from the G-buffer (first sample with MSAA).
4. **Trace** : the hierarchical march of one ray per pixel through the Hi-Z, at 1, 1/2 or 1/4 of the screen. Filtered path : a GGX-sampled ray, different every frame. Mirror path : the mirror ray of the prepass normal, blended with the frame before's hit when *Temporal* is on.
5. Filtered path, **Reuse** then **Temporal** : each pixel gathers the hits of its neighbours, weighted by its own GGX lobe, and accumulates the result over frames (reprojected, clamped to the current neighbourhood).
6. Mirror path, **Resolve** : one entry per pixel (edge-aware upsample) : where the hit is in the previous picture, how wide the specular lobe is there, and a confidence. `lit.frag` blurs by reading a level of the colour pyramid.

In the filtered path, reflections follow the normal maps and spread with the roughness of each surface. They take a few frames to settle and may trail behind fast moving objects. The forward+ pipeline has no G-buffer, so it keeps the mirror path. In both, surfaces rougher than *Max Roughness* are left to the probes and the sky.

| Field | Default | Meaning |
| --- | --- | --- |
| Quality | Medium | A preset of Max Steps, Resolution and Temporal (Low 32 / 1/4, Medium 48 / 1/2, High 64 / 1/2, Ultra 96 / 1). Touching one of them makes it Custom. |
| Max Steps / Resolution / Temporal | 48 / Half / on | `maxSteps`, `resolutionDivisor` (1, 2, 4), `temporal`. |
| Temporal Blend | 0.85 | How much of the previous frame stays. On the mirror path, lowered by itself while the camera moves. |
| Intensity | 1 | How much of the reflection replaces the probe / sky one where a ray hit. |
| Max Distance | 50 | How far a ray travels, in world units. |
| Thickness | 0.3 | How far behind a surface of the depth buffer a ray may pass and still hit it. |
| Max Roughness | 0.6 | Beyond it the surface is left to the probes and the sky (the fade starts at 60% of it). |
| Roughness Blur | 1 | Scales the blur of a rough reflection. |
| Edge Fade | 0.1 | Fraction of the screen from its edges over which a reflection fades out. |

Orthographic cameras and the studio views (material previews) have no SSR. The textures are the size of the viewport (Hi-Z, colour pyramid, results and histories : about 520 MB at 4K on Half, 130 MB at 1080p), and the `SSR Hi-Z`, `SSR Colour`, `SSR Surface`, `SSR Trace`, `SSR Reuse`, `SSR Temporal` and `SSR Resolve` GPU scopes show in the profiler.

## Instance batches

An instance batch (`instance_batch_create` in `shard.render`, up to 4096 instances) is one mesh drawn many times : grass, debris, props. The renderer draws each sub-mesh of a batch with **one draw call**, in every pass. The transforms sit in a storage buffer (binding 30) that the `INSTANCED` variant of the pass's vertex shader reads. The batch is culled as a whole, against the box of all its instances, so a batch should hold instances that stand close together ; on Vulkan its instances are also culled one by one (below).

A vertex shader of your own does what `lit.vert` does under `#ifdef INSTANCED` (`#include "engine:common/instancing.glsl"`, then `model * InstanceMatrix()` instead of `model`). One that does not, is drawn one instance at a time.

A batch with a translucent material is drawn one instance at a time, so that its instances are sorted against the rest of the scene, unless it has `SHARD_OBJECT_SINGLE_DRAW`. The OpenGL backend draws batches in one call too, with the first level of detail only. A batch without `SHARD_OBJECT_CAST_SHADOWS` is left out of the shadow maps.

### Instances made by the GPU

With `instance_batch_generate`, the plugin gives a batch a *field of ground* instead of a list : the height and a density from 0 to 1 at the samples of a square grid around the batch's origin, plus the cell size, the seed, the scale range, how much to follow the ground's normal and the slope range. `shaders/compute/instances/generate_instances.comp` puts one jittered candidate in each cell, keeps it by the density and the slope, and writes its transform into the batch's buffer, once, at the first culling ; a dropped candidate is a zero matrix, which the culling skips. Nothing is listed on the CPU, so a patch costs its field (a few tens of kilobytes) and not 64 bytes an instance, and the same seed always gives the same instances. Several meshes share one rule by each keeping the candidates a seeded draw sends to it (`pickIndex` of `pickCount`). The landscape plugin does this for its foliage on flat grids ; on round planets, and for props, it lists the instances.

### Culling and levels of detail

On Vulkan, before each pass, a compute shader (`compute/culling/instance_cull.comp`) keeps the instances of a batch that the view's frustum holds and that have not faded out, and sorts them by level of detail ; the draws are indirect. The camera's passes share one result, each shadow view has its own. `InstanceMatrix()` follows, so a shader of your own needs nothing more.

The engine makes up to three lower levels of a batch's mesh the first time it is used, from 300 triangles up, skinned meshes excepted : about 25 %, 8 % and 2 % of the triangles. A level that would not remove at least 30 % of the triangles of the one before it ends the chain. A mesh of many small separate pieces (blades, leaf cards) keeps fewer pieces and widens them ; edges are then collapsed by the quadric error metric. A level takes over when an instance's radius on screen falls under 25 %, 8 %, then 2.5 % of half the screen height, measured from the main camera, shadows included. Around a switch both levels are drawn for a short range of distance, dithered, each with a share of the pixels.

**Impostors** (`impostor` in the batch description, 4 to 16 views). The engine bakes the batch's mesh once, in the background (one mesh a frame), into an albedo atlas and a normal atlas of `views x views` views from the hemisphere above. The billboard replaces the last mesh level under 6 % of half the screen height : a quad turned to the camera whose fragment shader blends the nearest views. It is drawn in the main pass only, never in shadows or depth passes. Until it is ready the mesh's own last level stays. `shadowDistance` in the same description leaves the batch out of the shadow maps past that many metres.

### Wind and fade

A batch asks for both in its `ShardInstanceBatchDesc` (`shard.render` 1.3), and every pass applies them in the vertex shader, so shadows and motion vectors follow :

- `windStrength` : how far, in metres, the top of an instance sways. The lowest point of the mesh stays put and the bend grows with the square of the height. Gusts travel along `render.wind_direction` and carry on from one batch to the next ; a quicker flutter across the wind, out of step from one instance to the next, rides on top. `render.wind` scales it for the whole scene (0 to 2).
- `fadeStart`, `fadeEnd` : the distance to the main camera where an instance starts to shrink towards its origin, and where it is gone. It needs no transparency, so it works with opaque materials.

A shader of your own gets them with `InstanceWorldPosition(model, localPosition)` in place of `model * InstanceMatrix() * position`. A batch drawn one instance at a time has neither.

A batch that casts shadows and sways has them drawn again while it moves : for grass, shadows cost far more than the wind itself.

**Hierarchical wind** (`windMode` 1). The vertex colour of the mesh drives the sway : red is the branch, green the flutter of a leaf, blue its phase. `windMode` 0 sways by height.

**Wind zones** (`shard.render` 1.5, `set_wind_zones`). A zone is a sphere (`ShardWindZone` : position, radius, strength, direction, directionWeight) inside which the wind is the zone's at the centre and the scene's at its edge. A plugin's zones replace the ones it set before ; of every plugin's, the 8 nearest the camera apply. Gusts (`render.wind_gust`) make the wind stronger or weaker from place to place on top of it.

### Foliage batches

A batch is foliage (grass) when it sways (`windStrength` above 0) or when the GPU makes it from a field of ground (`instance_batch_generate`), wind or not. Foliage gets the foliage console variables below, the grass parameters, the interactors and the quality preset's foliage distance and density (those two not with `windMode` 1).

**Grass look.** Parameters of the `lit` material shape a foliage batch, all 0 by default. `foliageGradient` (0 to 1) darkens and enriches the root of a blade and lightens and yellows its tip ; `foliageRootShade` (0 to 1) darkens the foot, in place of the screen-space occlusion that grass does not get ; `foliageGroundBlend` (0 to 1) fades the foot into the colour of the ground, when the batch knows it (a batch made by `instance_batch_generate` carries it : the field's samples hold 5 floats, the height, the density and the ground's linear RGB, which the plugin may leave at 0) ; `foliageNormal` (0 to 1) bends the normals towards the instance's up direction. With `translucency` and `instanceVariation` (see [Foliage](#foliage)), they work in the forward and deferred pipelines and cost a few instructions in the fragment shader. The root-to-tip coordinate comes from the mesh's height and the batch's wind range, or from the vertex colour's red in hierarchical mode.

**Per-instance custom data** (`instance_batch_set_custom`). Four floats an instance, read by the `lit` shader (the first drives the colour variation, and a material shader reads all four with `InstanceCustom()`). A batch without them falls back to a hash of the instance.

**Pushing the foliage aside.** `Render::SetInteractors` (`shard.render` 1.4) gives up to 64 spheres ; the 8 nearest to the camera lean the foliage away and flatten it. The shadows of swaying batches are redrawn at `render.foliage_shadow_rate`, when the camera has moved `render.foliage_shadow_step`, or when an interactor has moved.

### Console variables

| Console variable | Default | |
| --- | --- | --- |
| `render.instance_culling` | true | false : every instance of a visible batch is drawn |
| `render.instance_grouping` | true | draw by one call the batches that share a mesh, materials, wind and fade and stand in the same square of 1 km ; false : one call each (needs `render.instance_culling`) |
| `render.instance_lod` | true | false : the full mesh at every distance |
| `render.instance_lod_bias` | 1 | above 1 the levels switch farther away, below 1 closer |
| `render.instance_thinning` | 0.75 | share of a fading batch's instances left out at the far end of its fade (0 to 0.9) ; the ones that stay grow to cover for it |
| `render.instance_shadow_lod_bias` | 0.5 | multiplies the level-of-detail distances in shadow views : a coarser mesh in the shadow maps |
| `render.instance_shadow_distance` | 0 | metres past which instances leave the shadow maps (0 : each batch's `shadowDistance`, or all) |
| `render.impostors` | true | draw a batch's last level as its baked billboard when it asks for one |
| `render.wind_direction` | 21.8 | the horizontal way the wind blows, in degrees from +X towards +Z |
| `render.wind_gust` | 0.5 | how much the wind rises and falls from place to place (0 to 1) |
| `render.wind_gust_scale` | 90 | metres between two gusts |
| `render.foliage_lod_bias` | 0.5 | multiplies `render.instance_lod_bias` for foliage batches : their levels switch closer |
| `render.ssao_foliage` | false | draw foliage batches into the occlusion prepass too |
| `render.velocity_foliage` | false | draw foliage batches into the velocity pass too (TAA reads it) ; off, the blades are drawn with the history clipping alone |
| `render.foliage_lighting` | true | light foliage batches with a shader path of their own in the forward pipelines : the sun with its cascade shadows, the point and spot lights and the sky diffuse, without the normal map, the reflections (environment, probes, SSR), the screen-space occlusion or the contact shadow. It falls back to the full shading with a lightmap, GI probes, a clear coat, transmission, emission, a metallic material, the debug views or excluded lighting terms. About 4 ms less on 500000 blades at 1080p |
| `render.foliage_shadow_rate` | 15 | updates per second of the shadows of swaying batches |
| `render.foliage_shadow_step` | 4 | metres the camera moves before those shadows are drawn again |

## Tiled surfaces

A terrain or a planet is drawn by the engine from pages of heights that its owner supplies. The owner (game code, a native plugin) creates it through `IRenderContext::CreateTiledSurface` (`features/tiled_surface/tiled_surface.hpp`) and then only answers page requests, on any thread :

```cpp
using namespace Shard::Engine::Rendering::TiledSurface;

TiledSurfaceDesc desc;
desc.topology     = std::make_shared<EllipsoidTopology>(Core::Ellipsoid::Wgs84(), planetCentre);   // or PlaneTopology(origin, size)
desc.material     = material;                  // any lit or unlit mesh material
desc.heightOffset = -11000.0f;
desc.heightScale  = 20000.0f;                  // a sample s is heightOffset + s / 65535 * heightScale metres, unless its page says otherwise
m_Surface = renderContext->CreateTiledSurface(desc);

// whenever convenient
for (const TileRequest& request : m_Surface->TakeRequests(8))
    m_Surface->SupplyPage(request.id, LoadHeights(request.id));      // pageSize x pageSize samples, or FailPage
```

Releasing the handle removes the surface. A plugin releases it when it is disabled : the topology may be code of its own.

**A range per page.** One range for a whole planet makes steps of 31 cm (20 km over 65536 values). A page may be supplied with the range its own samples stand for, and keeps the steps of its relief (1.5 mm for a page that spans 100 m) :

```cpp
const PageHeightRange range{ lowest, highest - lowest };              // metres, of this page
m_Surface->SupplyPage(request.id, Quantize(heights, range), {}, range);
```

The description's range should still cover everything the surface reaches : a tile is culled within it (widened by every page range supplied since) before its page has arrived. Neighbouring pages with different steps agree at their shared samples only to within one step, which the skirts hide ; pages with the same step, offsets multiples of it, agree exactly.

**Materials of the ground.** Beside its heights, a page may carry up to 4 images of the same size and layout, the *channels* (`ChannelFormat` : `R8`, `RG8`, `RGBA8`, `R16`) : material weights and indices, a wetness, a mask of holes. They are declared in the description and supplied with the heights :

```cpp
desc.channels    = { ChannelFormat::RGBA8, ChannelFormat::RGBA8, ChannelFormat::R8 };   // weights, material indices, holes
desc.holeChannel = 2;
m_Surface->SupplyPage(id, heights, { weights, indices, holes });
```

The surface's shader writes only the material, inside the engine's `lit` shader, so lighting, shadows, the G-buffer, probes and debug views stay the engine's :

```glsl
// terrain.vert
#version 430 core
#include "engine:mesh/lit.vert"

// terrain.frag
#version 430 core
#define SHARD_CUSTOM_SURFACE
#include "engine:mesh/lit.frag"

layout(binding = 20) uniform sampler2DArray layerAlbedo;      // units 20 to 29 are free

void CustomSurface(inout SurfaceMaterial surface)
{
    vec4 weights = TiledSample(0);                            // filtered
    vec4 layers  = TiledTexel(1, ivec2(0)) * 255.0;           // one sample, unfiltered : indices are not blended
    surface.baseColor.rgb = texture(layerAlbedo, vec3(texCoord, layers.r)).rgb * weights.r /* + ... */;
}
```

`surface` comes in filled from the material's parameters. `TiledTexelPosition`, `TiledUp` (slope : `dot(N, TiledUp())`) and `TiledHeightAboveReference` say where the fragment is (`shaders/common/tiled_surface_material.glsl`). Indices blended by hand read the four samples around the fragment (`ivec2(0, 0)` to `(1, 1)`, weighted by `fract(TiledTexelPosition())`). On an ordinary mesh there is no page and the functions answer zeros : use `TiledHasData()` to give a preview its own look. `engine:` in an `#include` names the engine's shader folder, from any shader.

**Holes** (`holeChannel`, red above 0.5) drop the triangles of the grid that touch such a sample, in every pass, as a height field collider does for a sample without collision. They follow the grid : a hole narrower than the spacing of a distant tile closes there.

**A page** is `pageSize x pageSize` 16 bit samples, `gridQuads * k + 1 + 2 * pageBorder` per side. Inside its border it is aligned on the tile's corners, so neighbours share their edge samples ; the border samples lie outside the tile and give seamless normals. A page should keep every other sample of its children's pages : geomorphing then closes exactly. A tile whose page has not arrived is drawn from its nearest loaded ancestor.

**What the engine does each frame** that the view moves or a page arrives :

- selects the tiles whose sample spacing covers at most `maxScreenError` pixels, frustum and horizon culled, within `maxTiles` ; a second selection, in every direction up to `shadowDistance`, feeds the shadow maps and other views (probe captures) ;
- uploads the pages that arrived (16 per frame at most) into a `Texture2DArray` of `pageCapacity` layers, evicting the least recently used ones (never a page on screen, never a root page) ;
- draws the tiles as instances of one grid mesh in the depth pre-pass, shadow, forward or G-buffer, and velocity passes. The material's vertex shader, compiled with `TILED_SURFACE`, places them (`shaders/common/tiled_surface.glsl`) : a biquadratic patch through nine points of the reference surface (round on a planet seen from orbit, precise at the ground : points are relative to the render origin), heights and normals from the page, geomorphing towards the parent's grid with the distance, and a skirt under each edge.

**Shaders.** The engine's `lit` and `unlit` shaders support surfaces. A vertex shader of your own does what `lit.vert` does under `#ifdef TILED_SURFACE` (`#include "engine:common/tiled_surface.glsl"`) ; one that does not is not drawn. Reading the channels needs `lit.vert`, or a copy of its outputs in the same order. Texture coordinates are metres along the surface divided by `texturePeriod`, continuous across the tiles of a face.

**Limits.** No editor outline or picking per tile (`objectId` answers for the whole surface), no lightmaps, and the surface is not part of the ray traced scene (path tracer, probe and lightmap bakes). The C ABI does not offer it : sandboxed and C plugins cannot create one. Collision is the owner's (`SHARD_COLLIDER_HEIGHTFIELD`, which a C++ plugin reaches [through the SDK](plugins.md#the-sdk-in-a-c-plugin)).

The CPU parts have no GPU object, are deterministic and are tested without a window : `tile_id.hpp`, `tile_topology.hpp`, `tile_selector.hpp` (`SelectTiles`), `tile_page_cache.hpp` (`TilePageCache`), `tile_instance.hpp` (the 224 byte record a shader reads), `tile_grid.hpp`. `SHARD_TEXTURE_R16` / `TextureInternalFormat::R16` is the 16 bit normalized format for heights ; plugins drawing their own way have texture arrays in `shard.render` 1.2.

## Texture filtering

Textures that have mips are sampled with anisotropic filtering, 16x by default (`render.anisotropy`, 1 to 16, capped by the GPU). It is read when a texture is loaded, so a texture already in memory keeps its level until it is loaded again. `rendering.maxAnisotropy` in the project file (set by the [quality presets](#quality-presets)) caps it : the smaller of the two applies.

## Quality presets

A quality preset is a named set of values for settings the project already has : MSAA, the shadow maps, SSAO and SSR, anisotropy, occlusion culling, and the physics solver and time step. There are five, **Ultra Low**, **Low**, **Medium**, **High** and **Ultra High**, and the engine can pick one for the machine it runs on. **High matches the defaults** of *Project Settings > Rendering* and *Physics*, and a project that says nothing about quality is `custom` : its own values are used as they are.

### Choosing

| Choice | Meaning |
|---|---|
| `custom` | No preset : the values of the Rendering and Physics categories. The default. |
| `auto` | The preset recommended for this machine (below). |
| `ultra_low`, `low`, `medium`, `high`, `ultra_high` | That preset, whatever the machine. |

- In the editor, *Project Settings > Quality* has the *Quality Preset* list, what the engine found of the machine, the preset *Auto* would use and why, and the values in use. *Copy Into Project Settings* writes those values into the Rendering and Physics categories and goes back to Custom, to tune them by hand. While a preset is in use, the rows it covers in the Rendering category (and the time step and solver in Physics) are disabled and show the project's own values.
- In the project file : `"quality": { "preset": "auto" }`. It is saved with the project and shared by everyone who runs it.
- With the `quality.preset` variable : `project` (the default : defer to the project file) or one of the choices above. It is what a player sets, so it wins over the file : `ShardGame --project p.json +quality.preset=low`, a `quality.preset = low` line in `user.cfg` next to the executable, or the console while the game runs (the new preset is applied at once, and a value set from the console is written to `user.cfg` when the engine shuts down ; one from the command line is not). A name that is not a preset is ignored.
- The `quality` console command prints the selection, the machine, the recommendation and the values in use ; `quality presets` lists the names.

The preset overrides the values it covers **while the engine runs** and never rewrites the project's own : saving the project saves what the Rendering and Physics categories say, plus the choice.

### What a preset sets

| Setting | Ultra Low | Low | Medium | High | Ultra High |
|---|---|---|---|---|---|
| MSAA | off | off | 2x | 4x | 8x |
| Anisotropy cap (`maxAnisotropy`) | 1x | 4x | 8x | 16x | 16x |
| SSAO / SSR allowed (`ssao`, `ssr`) | off / off | off / off | on / off | on / on | on / on |
| Dynamic GI, highest quality allowed (`giQuality`) | off | low | medium | as the world asks | as the world asks |
| Occlusion culling | on | on | on | on | on |
| Sun shadows : map size × cascades | 512 × 2 | 1024 × 2 | 1024 × 3 | 2048 × 3 | 4096 × 4 |
| Sun shadows : filter radius | 0 | 1 | 1 | 2 | 3 |
| Sun casters | double-sided | double-sided | double-sided | double-sided | double-sided |
| Conservative rasterization | off | off | off | off | on (if the GPU has it) |
| Spot shadow map / filter radius | 512 / 0 | 512 / 1 | 1024 / 1 | 1024 / 2 | 2048 / 3 |
| Point shadow map / filter samples | 512 / 4 | 512 / 8 | 1024 / 12 | 1024 / 20 | 2048 / 20 |
| Physics time step | project's × 2 | × 1.5 | × 1 | × 1 | × 0.5 |
| Velocity / position iterations, collision steps | 4 / 1, 1 | 6 / 1, 1 | 8 / 2, 1 | 10 / 2, 1 | 14 / 3, 1 |

Every preset draws both faces into the sun's maps : with back faces only, sunlight leaks along the edges of single-surface roofs and walls.

What a preset does not cover keeps the project's value : the render pipeline, the biases, the shadow distance, the cascade splits when the project already has as many cascades as the preset asks for, the gravity.

- `ssao` and `ssr` are switches of the *project* (`rendering.ssao`, `rendering.ssr`, on by default) : a world turns SSAO and SSR on in its own settings, and a preset that switches them off wins over the world. With both off the SSAO depth and normal prepass, a second sweep over the scene, is skipped too.
- `giQuality` (`rendering.giQuality` : 0 off, 1 low, 2 medium, 3 high, 4 no cap, the default) caps the quality a world asks of [radiance cascades](#radiance-cascades) and of the [ray traced](#ray-traced-hardware) model ; it never raises it.
- `maxAnisotropy` (`rendering.maxAnisotropy`, 16 by default) caps `render.anisotropy` : the smaller of the two applies, to the textures loaded afterwards.
- `velocitySteps`, `positionSteps` and `collisionSteps` (`physics.*`, Jolt's 10, 2 and 1) are the solver's iterations per step and the collision sub-steps of a step.
- MSAA off (`msaaSamples` 1) is accepted in the project file and in the editor's list (*Off*).
- **The simulation follows the preset only when it can.** In a deterministic run (one that records or replays), the time step and the solver are left as the project has them, so that every machine computes the same simulation ; the image still follows. Elsewhere, remember that a preset changes the physics too : a project whose gameplay needs the same simulation on every machine (lockstep multiplayer, for one) should use `custom`, or `high`, rather than `auto`.

### Choosing for the machine

`auto` reads the machine once, after the renderer starts : the GPU's name (`GL_RENDERER`, or the Vulkan device name), its dedicated video memory, the logical cores and the physical memory. The video memory comes from the graphics API (`GL_NVX_gpu_memory_info` on OpenGL, the device-local heap on Vulkan, nothing for an integrated GPU, whose heap is the system's), or else from the system (DXGI on Windows, `amdgpu` on Linux). `RecommendQuality` (`engine/assets/project/quality.hpp`) turns it into a preset in three steps :

1. **The kind of GPU.** A software renderer (`llvmpipe`, SwiftShader, Microsoft Basic Render Driver, a headless run) gets Ultra Low. An integrated GPU (Intel UHD, HD, Iris and Xe, the Radeon Graphics and Vega of an APU, Apple, Adreno, Mali) starts at Low.
2. **A discrete GPU is placed by its video memory** : under 1.5 GB Ultra Low, under 3 GB Low, under 7 GB Medium, under 15 GB High, and Ultra High above. The thresholds sit under the round sizes because the figures reported do (an 8 GB card shows 8151 MB on OpenGL and 7895 MB on Vulkan). When the memory is not known the answer is Medium. An older discrete card, whose memory flatters it (the GTX 9 and 10 series and before, the RX 400 and 500, Radeon R9 and HD), is capped at Medium.
3. **The system caps it.** Under 3.5 GB of RAM : Ultra Low ; under 7 GB : at most Low ; under 11 GB : at most Medium. Two logical cores or fewer : at most Low ; four or fewer : at most Medium. An unknown figure (0) caps nothing.

The memory is a crude measure of a GPU's speed, and the name lists are short on purpose : the recommendation is a starting point, which the *Quality* category and the `quality` command explain line by line (*"NVIDIA GeForce RTX 4090 : 24564 MB of video memory, starts at Ultra High"*, *"4 logical cores : capped at Medium"*). The test machines of `tests/assets/quality_tests.cpp` (a RTX 5060 gets High, a 4090 Ultra High, a GTX 1060 Medium, an Intel UHD Low, llvmpipe Ultra Low...) pin the heuristic down ; it needs no GPU to run, since the machine is a `HardwareProfile` that the test fills in. To change a threshold, change the constants at the top of `quality.cpp` and the test that names them.

### What they cost

`ShardGame --bench --bench-warmup 100 --frames 300 +render.gpu_timers=true +quality.preset=<name>` on Sponza (1.9 M triangles, the project's `deferred` pipeline) at 1920x1080, on an RTX 5060 with a Ryzen 7 9800X3D, in the `build/` of the repository ; the game is GPU-bound there (a Debug build gives the same figures). One run of each, vsync off ; a run varies by about 5 to 8% (the scene is dynamic), so two figures closer than that are the same.

| Preset | OpenGL fps | GPU frame | gain over `custom` | Vulkan fps | Render targets |
|---|---|---|---|---|---|
| `custom` (= High) | 74.1 | 13.4 ms | : | 83.3 | 671 MB |
| Ultra Low | 174.0 | 5.6 ms | x 2.3 | 203.7 | 249 MB |
| Low | 154.9 | 6.3 ms | x 2.1 | 199.4 | 255 MB |
| Medium | 97.4 | 10.2 ms | x 1.3 | 111.0 | 429 MB |
| High | 73.3 | 13.5 ms | x 1.0 | 89.9 | 671 MB |
| Ultra High | 34.3 | 29.1 ms | x 0.46 | 49.8 | 1290 MB |

`custom` and High agree, as they must : on this project they are the same settings (the figures differ by the noise). Ultra Low, Low and Medium are measured with single-faced sun casters, so their shadow passes cost somewhat more than shown. Where the time goes, in ms of GPU time on OpenGL :

| Pass | Low | Medium | High | Ultra High |
|---|---|---|---|---|
| G-buffer | 2.1 | 2.3 | 3.1 | 4.8 |
| Lighting (interior + edge pixels) | 2.2 | 3.4 | 5.0 | 7.5 |
| Sun cascades (each) | 0.8 | 0.8 | 1.0 | 3.0 to 4.2 |
| SSAO (prepass, raw, blur) | off | 1.5 | 1.6 | 1.6 |

- High to Low saves 7.2 ms : about 2.8 in the lighting (no samples to light at the edges), 1.6 for the SSAO (with SSAO and SSR off, the prepass that redraws the scene is skipped), 1.4 in the cascades (one less, and 1024 instead of 2048), 1.0 in the G-buffer and 0.15 in the MSAA resolve.
- Medium keeps 2x MSAA and the SSAO, and drops SSR, the cascade size and a ring of the filter.
- Ultra High costs more than twice High : 8x samples, a fourth cascade and the conservative rasterization (which triples the cost of each cascade on this level). It is for a GPU that has time to spare : `auto` never picks it on this one.
- The video memory of the process went from 2.5 GB (Ultra Low) to 2.9 GB (High) and 3.5 GB (Ultra High) : the render targets and the shadow maps, the textures and the meshes are the same.
- The physics changes are not in these figures : the scene has few bodies, and the physics took 6 ms of CPU time per frame, in parallel with the GPU.

## Debugging

- Passes are labelled for RenderDoc with `DebugScope`. When RenderDoc is attached, the engine uses its in-app API (`render.renderdoc`, `render.capture`).
- `render.dump <dir>` saves every pass target as a PNG, along with the graph.
- `render.screenshot <file>` saves the last frame: a `.hdr` holds the scene in linear light, before exposure and tonemapping; a `.png` holds the picture as shown.
- `SHARD_VULKAN_VALIDATION=1` turns on the validation layers.

## Comparing against the path tracer

The offline path tracer (`raytrace.render`) is the reference the real-time lighting aims for. To find out which approximation is wrong, both renderers split the light leaving a surface into four terms (`rhi/lighting_terms.hpp`, `LIGHTING_TERM_*` in `light.glsl`):

| Term | What it is | Real time |
|---|---|---|
| `direct` | the lights, straight onto the surface, shadowed | clustered lights, shadow maps |
| `indirect_diffuse` | everything else arriving through the diffuse lobe: sky, bounces, emissive surfaces, ambient floor | GI probes, lightmaps, sky irradiance, SSAO |
| `indirect_specular` | everything else arriving through the specular lobe | environment map, reflection probes, SSR |
| `emission` | the surface's own light, and the sky where no surface is seen | emission, skybox |

- `render.lighting_terms <terms>` makes the main view draw only some terms (`all`, `none`, or names joined by `+`). While it is not `all`, SSR keeps the reflections of the last full frame, and the sky is drawn only with `emission`.
- `raytrace.render <file.hdr> <w> <h> <spp> <bounces> terms` also writes `<file>.<term>.hdr`. Every contribution of a path is tagged by the first surface it leaves (its own emission, the lights sampled from it, or the lobe the path continues by), so the term images add up exactly to the picture.
- `render.camera <px> <py> <pz> <tx> <ty> <tz> [fov]` draws the frames (and what `raytrace.render` traces) from another view: a position, the point it looks at, the vertical field of view. It leaves the simulation alone. `render.camera off` goes back to the active camera, and `render.camera` alone prints the view and the extent of the meshes.
- `python scripts/compare_frames.py reference --world sponza.world` runs both from the world's views in `scripts/reference_views.json` (or its camera) and writes `build/reference_compare/<world>/report.html`. For each term, over all views and for each view, it gives the term's share of the light, the overall bias in stops, the error per area (too bright / too dark), and an error map. With `--keep-reference`, only the real-time side is rendered again.

A lightmapped surface takes the direct light of `Static` lights from its lightmap, so in real time that light counts as `indirect_diffuse`. Compare with Dynamic or Stationary lights to keep the terms apart.

## Performance

`bash scripts/bench.sh --api vulkan --script my.txt` (with `my.txt` holding `0 render.pipeline deferred`, for example) prints the frame time, the GPU time of every pass and the memory. The figures below are Sponza at 1280x720 with 4x MSAA, 700 frames of which the first 120 are ignored, on an RTX 5060, in a Debug build of the engine. Only the GPU figures mean something in a Debug build (the CPU side is several times slower than in Release).

GPU time per frame, in ms, over three runs of each (a run made while another program was using the machine was left out : OpenGL took 23 to 31 ms then, Vulkan 6 to 7 ms) :

| | `forward+` | `deferred` |
|---|---|---|
| OpenGL | 8.2 to 8.5 | 7.0 (12.7 in one run) |
| Vulkan | 6.9 to 7.2 | 6.1 to 6.9 |

| Render targets (engine count) | `forward+` | `deferred` |
|---|---|---|
| OpenGL | 149 MB | 290 MB |
| Vulkan | 149 MB | 269 MB |

- Both pipelines cost about the same : `deferred` is at most a little cheaper, by the 5 to 15% the runs show, which is about the noise. Its G-buffer and lighting passes (1.5 and 3.2 ms on Vulkan) replace the depth sweep and the shaded sweep (0.75 and 5.0 ms).
- Vulkan is a little faster than OpenGL on the same scene (by about 1 ms for `forward+`), and a lot more stable when the machine is busy.
- The video memory the driver reports is 2.2 to 2.8 GB for all four, and varies from one run to the next (Vulkan `forward+` gave 2686 then 2238 MB) : it is no figure to compare.
- The pictures of the four combinations agree to a mean error of 0.3 of 255 or less (see above).

## Editor on Vulkan

`ShardEditor --api vulkan` draws Dear ImGui to the swapchain with `imgui_impl_vulkan` (see `RendererAPI::PresentUI`). Textures reach ImGui as descriptor sets created on the render thread.

## Comparing OpenGL and Vulkan

`python scripts/compare_frames.py apis --world sponza.world` renders the world with `--api opengl`, then with `--api vulkan`, from the same views and the same seed, and reports how the pictures differ: mean error in levels of 255, RMSE, PSNR, percentiles of the pixel error, the share of pixels off by more than 1 to 32 levels, and the areas that differ most. `build/api_compare/<world>/diff.<view>.png` shows opengl | vulkan | difference map. `--max-mean`, `--max-p99` and `--max-over` make it exit with 1 (also when a picture is blank), and `compare_frames.py diff a.png b.png` compares any two pictures. `--a vulkan:forward_plus --b vulkan:deferred` compares two pipelines on one API. `bash scripts/parity_test.sh apis` does the comparison with limits, and the CI runs `parity_test.sh pipelines` on a software Vulkan. See `scripts/README.md`.

On Sponza the two APIs agree to a mean error of 0.15 to 0.3 of 255 (99% of the pixels within 3 levels), and so do the pipelines. The path tracer gives the same picture on both.
