#pragma once

#include <cstdint>

#include "engine/renderer/features/tiled_surface/tile_page_cache.hpp"
#include "engine/renderer/features/tiled_surface/tile_topology.hpp"

// What the GPU is given for one tile : a record of 224 bytes, one per instance of the tile's grid mesh (tile_grid.hpp). The record is the contract between this
// module and shaders/common/tiled_surface.glsl, so its layout is pinned (static_assert here, and a test).
//
// The tile's shape is nine points of the reference surface (height 0), on a 3 x 3 grid of the tile, *relative to the render origin*, in float : the double position of a
// point minus the double render origin is small near the camera, so a float holds it to the millimetre even on a planet. The vertex shader interpolates them
// biquadratically. That is exact for a plane, and on a planet the error stays a small fraction of the tile's size (under a pixel at the distances where a tile of
// that size is drawn), where interpolating the four corners would turn a planet seen from orbit into a cube. The surface's normal is the derivative of the same patch.
namespace Shard::Engine::Rendering::TiledSurface {

    struct TileInstance {
        // xyz : the surface at (u, v) = (i / 2, j / 2) of the tile, at index j * 3 + i ; w : 0
        float points[9][4];
        // The page of the tile's data and where the tile is in it : uv * pageScaleOffset.xy + pageScaleOffset.zw
        float pageScaleOffset[4];
        // The material's texture coordinates : uv * textureScaleOffset.xy + textureScaleOffset.zw, continuous across the tiles of a face
        float textureScaleOffset[4];
        int32_t pageLayer;       // -1 : no data, the shader draws the flat reference surface
        float skirt;             // metres the edges hang down, to hide cracks
        uint32_t level;
        uint32_t flags;          // bit 0 : the page is an ancestor's (the data is coarser than the tile)
        // Geomorphing : a vertex further than morphStart from the eye moves towards the grid of the parent tile, and is on it from morphEnd
        float morphStart;
        float morphEnd;
        float orientation;       // +1 when u x v points out of the surface, -1 when it points in (the shader then walks v backwards)
        // What the page's samples stand for : heightOffset + s * heightScale metres, s from 0 to 1
        float heightOffset;
        float heightScale;
        float padding[3];
    };
    static_assert(sizeof(TileInstance) == 224, "TileInstance is read by shaders : its layout is pinned");

    // The height of the skirt as a fraction of the tile's size. A crack between two levels is at most the coarser tile's height error, itself a small part of its size.
    constexpr double kSkirtFraction = 0.04;
    // Where geomorphing begins, as a fraction of the distance where it is complete
    constexpr double kMorphStartFraction = 0.7;

    struct TileInstanceParams {
        // Metres one repetition of the material's textures spans
        double texturePeriod = 16.0;
        // The distance under which the parent of the tile is refined (RefinementRange) : the tile has the parent's shape there. 0 : never morphs.
        double parentRange = 0.0;
        // Of the page the tile is drawn from
        PageHeightRange heightRange{};
    };

    // The record of `id` as seen from a render origin, with the page the cache gave. `renderOrigin` is in the topology's world space.
    inline TileInstance MakeTileInstance(const ITileTopology& topology, const TileId& id, const TileBinding& binding, const DVec3& renderOrigin,
                                         const TileInstanceParams& params = {})
    {
        TileInstance instance{};
        const double scale = 1.0 / double(id.TilesPerSide());
        const double u0 = double(id.x) * scale, v0 = double(id.y) * scale;

        DVec3 points[9];
        for (int j = 0; j < 3; ++j)
            for (int i = 0; i < 3; ++i) {
                const int n = j * 3 + i;
                points[n] = topology.Surface(id.face, u0 + 0.5 * i * scale, v0 + 0.5 * j * scale) - renderOrigin;
                instance.points[n][0] = float(points[n].x); instance.points[n][1] = float(points[n].y); instance.points[n][2] = float(points[n].z);
            }

        const DVec3 across = glm::cross(points[5] - points[3], points[7] - points[1]);
        instance.orientation = glm::dot(across, topology.Up(id.face, u0 + 0.5 * scale, v0 + 0.5 * scale)) < 0.0 ? -1.0f : 1.0f;

        instance.pageScaleOffset[0] = binding.scale;
        instance.pageScaleOffset[1] = binding.scale;
        instance.pageScaleOffset[2] = binding.offsetX;
        instance.pageScaleOffset[3] = binding.offsetY;

        // The whole repetitions are dropped in double : what is left fits a float without losing the texels, even far along a planet
        const double faceSize = topology.FaceSize(), period = params.texturePeriod > 1e-6 ? params.texturePeriod : 1e-6;
        const double repeats = faceSize * scale / period;
        const double startU = u0 * faceSize / period, startV = v0 * faceSize / period;
        instance.textureScaleOffset[0] = float(repeats);
        instance.textureScaleOffset[1] = float(repeats);
        instance.textureScaleOffset[2] = float(startU - std::floor(startU));
        instance.textureScaleOffset[3] = float(startV - std::floor(startV));

        instance.pageLayer = binding.layer;
        instance.heightOffset = params.heightRange.offset;
        instance.heightScale = params.heightRange.scale;
        instance.skirt = float(faceSize * scale * kSkirtFraction);
        instance.level = id.level;
        instance.flags = binding.levelsUp != 0 ? 1u : 0u;

        const bool morphs = id.level > 0 && params.parentRange > 0.0;
        instance.morphStart = morphs ? float(params.parentRange * kMorphStartFraction) : 1e30f;
        instance.morphEnd = morphs ? float(params.parentRange) : 2e30f;
        return instance;
    }
}
