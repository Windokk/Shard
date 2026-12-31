#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "engine/renderer/features/tiled_surface/tile_instance.hpp"
#include "engine/renderer/features/tiled_surface/tiled_surface.hpp"
#include "engine/renderer/rhi/render_snapshot.hpp"

namespace Shard::Engine::Rendering {
    class IRenderContext;
    class Material;
    class Mesh;
    struct SurfaceDraw;
}

namespace Shard::Engine::Rendering::TiledSurface {

    class Surface;

    // The tiles of a surface as the ray traced scene (features/raytracing/traced_scene) takes them : those of every direction around the camera, and those of its view
    struct TracedTiles {
        const SurfaceDraw* draw = nullptr;       // the page atlases
        std::shared_ptr<Mesh> grid;              // the mesh every tile is an instance of
        std::shared_ptr<Material> material;
        std::vector<TileInstance> records;       // relative to the render origin
        std::vector<uint64_t> shapes;            // one per record : changes with whatever changes the tile's shape about its middle point
    };

    // The renderer's side of the tiled surfaces : every frame, for each of them, selects the tiles, uploads the pages that arrived and keeps its draw commands
    // in the scene passes and the shadow list up to date.
    class TiledSurfaceRenderer {
    public:
        TiledSurfaceRenderer();
        ~TiledSurfaceRenderer();

        // Any thread. null when the description is refused (the reason is logged).
        std::shared_ptr<ITiledSurface> Create(const TiledSurfaceDesc& desc);

        // Graphics thread, once a frame, before the passes are run
        void Sync(IRenderContext& renderer, const RenderSnapshot& snapshot);

        // Graphics thread, after Sync. `tiles` is only good during the call.
        void VisitTracedTiles(const std::function<void(const TracedTiles& tiles)>& visit);

        // Graphics thread : releases the GPU objects while the device is still there, whoever still holds a surface
        void Shutdown(IRenderContext& renderer);

    private:
        std::mutex m_Mutex;                                 // guards m_Created
        std::vector<std::shared_ptr<Surface>> m_Created;    // not yet taken in by Sync
        std::vector<std::shared_ptr<Surface>> m_Surfaces;   // graphics thread only
        uint64_t m_Frame = 0;
        uint32_t m_Serial = 0;
    };
}
