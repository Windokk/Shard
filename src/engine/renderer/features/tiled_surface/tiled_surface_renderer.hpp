#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "engine/renderer/features/tiled_surface/tiled_surface.hpp"
#include "engine/renderer/rhi/render_snapshot.hpp"

namespace Shard::Engine::Rendering {
    class IRenderContext;
}

namespace Shard::Engine::Rendering::TiledSurface {

    class Surface;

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
