#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "engine/renderer/features/tiled_surface/tile_page_cache.hpp"
#include "engine/renderer/features/tiled_surface/tile_selector.hpp"
#include "engine/renderer/features/tiled_surface/tile_topology.hpp"

// A terrain or a planet drawn by the engine from pages of heights its owner supplies : IRenderContext::CreateTiledSurface.
//
// The owner describes the shape (a topology), the material and the range of the heights, then, on any thread and at its own pace, answers requests :
//
//   for (const TileRequest& request : surface->TakeRequests(8))
//       surface->SupplyPage(request.id, LoadHeights(request.id));        // or FailPage
//
// Everything else is the engine's : which tiles to draw for the camera, their geometry and morphing, the atlas of pages, the draws in the depth, shadow,
// forward / G-buffer and velocity passes. A tile whose page is not there yet is drawn from its nearest loaded ancestor, so the ground is never missing.
//
// A page is pageSize x pageSize samples of 16 bits, row by row, u growing along a row and v from row to row. A sample s is a height of
// heightOffset + s / 65535 * heightScale metres above the reference surface : the surface's range, or one given with the page. One range for a whole
// planet makes steps of tens of centimetres ; a page that carries its own keeps the steps of its relief. Where neighbouring pages have different steps
// their shared samples agree only to within one, which the skirts hide (pages with the same step, offsets multiples of it, agree exactly). Without its border a page is aligned on the tile's corners : sample
// (border, border) is at (u, v) = (0, 0) of the tile and sample (pageSize - 1 - border) at 1, so neighbouring pages share their edge samples. The border
// samples lie outside the tile, one sample spacing apart : the normals at the edges are computed from them, so no seam shows between tiles.
// For geomorphing to close exactly, the samples a page shares with its parent's should be equal (a parent keeps every other sample of its children).
//
// Beside its heights a page may hold up to kMaxChannels other images of the same size and layout (TiledSurfaceDesc::channels) : the weights and indices of the
// materials of the ground, a wetness, a hole mask... The surface's shader reads them (shaders/common/tiled_surface_material.glsl) ; the engine only gives a
// meaning to the one named by holeChannel.
//
// The material is any mesh material whose vertex shader supports tiled surfaces (the engine's lit and unlit do ; a custom one includes the same code, see
// shaders/common/tiled_surface.glsl). Its texture coordinates are in metres along the surface divided by texturePeriod. To blend materials of its own it writes
// only that part of the lit shader, and keeps the engine's lighting in every pass :
//
//   #version 430 core
//   #define SHARD_CUSTOM_SURFACE
//   #include "engine:mesh/lit.frag"
//   void CustomSurface(inout SurfaceMaterial surface) { surface.baseColor.rgb = ... TiledSample(0) ...; }
//
// (its vertex shader being `#version 430 core` and `#include "engine:mesh/lit.vert"`).
namespace Shard::Engine::Rendering {
    class Material;
}

namespace Shard::Engine::Rendering::TiledSurface {

    // What a sample of a channel is. All are unsigned normalized (0 to 1 in the shader) ; R16 is given as two bytes a sample, low byte first.
    enum class ChannelFormat : uint8_t { R8, RG8, RGBA8, R16 };

    constexpr uint32_t BytesPerSample(ChannelFormat format)
    {
        return format == ChannelFormat::R8 ? 1u : format == ChannelFormat::RGBA8 ? 4u : 2u;
    }

    constexpr uint32_t kMaxChannels = 4;


    struct TiledSurfaceDesc {
        std::shared_ptr<const ITileTopology> topology;
        std::shared_ptr<Material> material;
        uint32_t gridQuads = 64;         // quads per side of a tile : even, 2 to 254
        uint32_t pageSize = 67;          // samples per side, border included : gridQuads * k + 1 + 2 * pageBorder
        uint32_t pageBorder = 1;
        uint32_t pageCapacity = 1024;    // pages resident at once (layers of the atlas), up to 2048 ; more than the tiles of a view, or some stay coarse
        float heightOffset = 0.0f;       // metres : the range of a page supplied without one of its own
        float heightScale = 1000.0f;     // metres
        std::vector<ChannelFormat> channels;   // the other images of a page, at most kMaxChannels
        // The channel whose red says where the ground is open (above 0.5 : a cave mouth, a tunnel), -1 for none. A triangle of the grid with such a vertex is
        // not drawn in any pass, as a height field collider drops it for a sample without collision. A hole narrower than the grid of a distant tile closes.
        int holeChannel = -1;
        double maxScreenError = 3.0;     // pixels a sample spacing may cover ; far below 2, geomorphing has no room and tiles get dense
        uint8_t maxLevel = 18;
        uint32_t maxTiles = 2048;        // per list (in view, around)
        double shadowDistance = 2000.0;  // tiles further than this are left out of the shadow maps
        double texturePeriod = 16.0;     // metres
        bool castShadows = true;
        int objectId = -1;               // what picking answers for the surface
        // The heights a tile really spans when the owner knows them (see SelectionParams::heightRange). Called on the render thread, and must not call the surface.
        std::function<bool(const TileId&, double& minHeight, double& maxHeight)> heightRange;
    };

    struct TiledSurfaceStats {
        uint32_t viewTiles = 0;      // drawn for the camera in the last frame
        uint32_t aroundTiles = 0;    // drawn in the shadow maps and other views
        PageCacheStats pages;
    };

    // Every method may be called from any thread. Releasing the last reference removes the surface from the picture.
    class ITiledSurface {
    public:
        virtual ~ITiledSurface() = default;

        // The pages to load, the most useful first. They are not returned again until answered.
        virtual std::vector<TileRequest> TakeRequests(size_t maxCount) = 0;
        // `channels` holds one block per channel of the description, in order, of pageSize x pageSize samples. `range` is what the samples of this page
        // stand for, the description's when there is none. Tiles are culled within the description's range, widened by every page range supplied since.
        // false : a size does not match, or the range is not finite. The page is uploaded at a following frame.
        virtual bool SupplyPage(const TileId& id, std::vector<uint16_t> heights, std::vector<std::vector<uint8_t>> channels = {},
                                std::optional<PageHeightRange> range = std::nullopt) = 0;
        // No data for this tile : it is not asked for again for a while
        virtual void FailPage(const TileId& id) = 0;
        // A request the owner dropped : it may be returned again at once
        virtual void CancelPage(const TileId& id) = 0;
        // The data of a tile changed : its page is dropped and asked for again
        virtual void Invalidate(const TileId& id) = 0;

        virtual void SetVisible(bool visible) = 0;
        virtual TiledSurfaceStats GetStats() const = 0;
    };

    // What is wrong with a description, empty when it can be created
    inline const char* ValidateDesc(const TiledSurfaceDesc& d)
    {
        if (!d.topology) return "a topology is needed";
        if (!d.material) return "a material is needed";
        if (d.gridQuads < 2 || d.gridQuads > 254 || (d.gridQuads & 1u)) return "gridQuads is an even number from 2 to 254";
        if (d.pageSize < 2 * d.pageBorder + 2 || (d.pageSize - 1 - 2 * d.pageBorder) % d.gridQuads != 0) return "pageSize is gridQuads * k + 1 + 2 * pageBorder";
        if (d.pageSize > 1027) return "pageSize is at most 1027";
        if (d.pageCapacity == 0 || d.pageCapacity > 2048) return "pageCapacity is from 1 to 2048";
        if (d.channels.size() > kMaxChannels) return "a page has at most 4 channels";
        if (d.holeChannel < -1 || d.holeChannel >= int(d.channels.size())) return "holeChannel is -1 or the index of a channel";
        uint64_t bytesPerSample = 2u;
        for (const ChannelFormat format : d.channels)
            bytesPerSample += BytesPerSample(format);
        if (uint64_t(d.pageSize) * d.pageSize * d.pageCapacity * bytesPerSample > (uint64_t(1) << 31)) return "the atlases would be larger than 2 GiB";
        if (d.maxTiles < 16 || d.maxTiles > 65536) return "maxTiles is from 16 to 65536";
        return "";
    }
}
