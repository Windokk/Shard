#include "engine/renderer/rhi/surface_draw.hpp"

#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/texture/texture_array.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"

namespace Shard::Engine::Rendering {

    uint32_t BindSurfaceDraw(RendererAPI& api, const SurfaceDraw& surface, const SurfaceDraw::Range& range, Shader& shader)
    {
        if (range.count == 0 || !surface.instances || !surface.heights)
            return 0;
        if (shader.GetActiveUniformsMap().count("uTiledFirst") == 0)
            return 0;

        surface.instances->Bind(SurfaceDraw::kInstanceBinding);
        api.BindTextureUnit(SurfaceDraw::kHeightUnit, surface.heights->GetHandle());
        // Every unit a shader may declare gets an array : the heights stand in for the channels the surface does not have
        const auto bind = [&](uint32_t unit, const std::shared_ptr<Texture2DArray>& atlas)
        {
            api.BindTextureUnit(unit, (atlas ? atlas : surface.heights)->GetHandle());
        };
        for (uint32_t i = 0; i < SurfaceDraw::kChannelCount; ++i)
            bind(SurfaceDraw::kChannelUnit + i, surface.channels[i]);
        const bool holes = surface.holeChannel >= 0;
        bind(SurfaceDraw::kHoleUnit, holes ? surface.channels[surface.holeChannel] : nullptr);
        shader.SetBool("uTiledHasHoles", holes);
        shader.SetInt("uTiledFirst", int(range.first));
        shader.SetVec4("uTiledPage", surface.page);
        shader.SetVec4("uTiledEye", glm::vec4(surface.eye, surface.gridQuads));
        return range.count;
    }
}
