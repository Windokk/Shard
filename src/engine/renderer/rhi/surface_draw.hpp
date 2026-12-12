#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include <glm/glm.hpp>

namespace Shard::Engine::Rendering {

    class RendererAPI;
    class Shader;
    class StorageBuffer;
    class Texture2DArray;

    // What a draw command needs to draw the tiles of a tiled surface (features/tiled_surface) : instances of one grid mesh, placed by the "TILED_SURFACE" variant of
    // the pass's vertex shader (shaders/common/tiled_surface.glsl) from a buffer of TileInstance records and texture arrays of pages :
    // the heights, and the channels the surface's own shader reads (shaders/common/tiled_surface_material.glsl).
    // Like a SkinPalette it is shared by the commands and changes in place : `revision` says so to the passes that cache their output.
    struct SurfaceDraw {
        static constexpr uint32_t kInstanceBinding = 29;   // tiled_surface.glsl
        static constexpr uint32_t kHeightUnit = 30;
        static constexpr uint32_t kHoleUnit = 31;
        static constexpr uint32_t kChannelUnit = 16;       // tiled_surface_material.glsl : units 16 to 19
        static constexpr uint32_t kChannelCount = 4;

        struct Range {
            uint32_t first = 0;
            uint32_t count = 0;
        };

        std::shared_ptr<StorageBuffer> instances;
        std::shared_ptr<Texture2DArray> heights;
        std::array<std::shared_ptr<Texture2DArray>, kChannelCount> channels;
        int holeChannel = -1;
        Range view;          // the tiles in the camera's frustum
        Range around;        // the tiles of every direction : shadow maps and other views
        glm::vec4 page{ 0.0f };   // height offset, height scale, samples per side of a page, border samples
        glm::vec3 eye{ 0.0f };    // in render space : geomorphing measures from it in every pass, so that a shadow matches its caster
        float gridQuads = 2.0f;
        uint64_t revision = 0;
    };

    // Binds what `range` needs on `shader`, which is bound. Returns the instances to draw : 0 when the shader has no TILED_SURFACE support (a custom
    // vertex shader that does not include tiled_surface.glsl), rather than drawing the flat grid at the origin.
    uint32_t BindSurfaceDraw(RendererAPI& api, const SurfaceDraw& surface, const SurfaceDraw::Range& range, Shader& shader);
}
