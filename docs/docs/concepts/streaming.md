# Streaming

The engine can keep in video memory only the texture levels and meshes the view needs. Both are off by default.

```
streaming.textures true
streaming.meshes true
```

Set them before the assets load (project or user config) : they apply to assets loaded afterwards.

## IO scheduler

`Platform::IOScheduler` reads files, or byte ranges of them, on its own threads. Requests have a priority (`Critical`, `High`, `Normal`, `Low`, `Idle`), can be cancelled or re-prioritised while they wait, and an old request is eventually served even when more urgent ones keep arriving. The completion callback runs on an IO thread.

## Textures

A streamed texture loads with its small levels only (`streaming.tail_size`). Each frame the streamer works out, from the distance, the screen size and the UV density of the meshes that sample it, which level is needed. When the pool is too small, the levels that matter least on screen are dropped first.

Only block compressed textures with mips stream, from the cooked `.stx` file or the texture cache. A texture at least four times `streaming.tail_size` on its longest side is eligible. A texture no mesh samples (sprites, interface, sky) is loaded in full.

## Meshes

A mesh keeps its bounds and submeshes when its buffers are dropped, and is not drawn until they are back. Nothing is dropped while the streamed meshes fit in `streaming.mesh_pool_mb`. Over it, the meshes out of view for the longest go first. Meshes closer than `streaming.mesh_keep_distance` stay. Skinned meshes are never dropped.

## Budgets

| Variable | Meaning |
|---|---|
| `streaming.texture_pool_mb` | video memory of the streamed textures |
| `streaming.mesh_pool_mb` | video memory of the streamed meshes |
| `memory.vram_budget_mb` | total video memory target : the textures get what the rest leaves |
| `streaming.staging_mb` | RAM for data read and not yet uploaded |
| `streaming.upload_ms` | time per frame spent uploading |

0 means no limit for the memory budgets. The budgets are targets : the small texture levels and the meshes in view are loaded even when they do not fit. `streaming.stats` and `render.memory` show the current use.

## Limits

- On OpenGL a texture that the ray traced GI or the lightmap baker has taken a bindless handle of stays at its current level.
- A mesh that is out of memory when the GI scene or a lightmap bake is built is left out of it.
- UV tiling done in a material is not measured. `streaming.mip_bias` (negative : sharper) makes up for it.
- There are no mesh LODs : a mesh is loaded whole or not at all.
