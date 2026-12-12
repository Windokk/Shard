#pragma once

#include <cstdint>
#include <functional>

// The address of one tile of a tiled surface (a terrain, a planet) : which face of the topology it is on, how deep in the quadtree, and where.
//
//   level 0 is a whole face. Each level halves the tile on both axes : a tile of level L has the four children (L + 1, 2x + {0, 1}, 2y + {0, 1}).
//   x grows with the surface's u axis and y with its v axis (see ITileTopology), both from 0 at the face's first edge.
//
// A tile fits in 64 bits (Key), so it is a map key and a file name. 24 levels are addressable : on the Earth that is a tile of a few centimetres,
// far under what a sample can hold.
namespace Shard::Engine::Rendering::TiledSurface {

    constexpr uint32_t kMaxLevel = 24;

    struct TileId {
        uint8_t face = 0;
        uint8_t level = 0;
        uint32_t x = 0;
        uint32_t y = 0;

        constexpr uint64_t Key() const { return (uint64_t(face) << 56) | (uint64_t(level) << 48) | (uint64_t(y & 0xFFFFFFu) << 24) | uint64_t(x & 0xFFFFFFu); }

        // The tile that holds this one, one level up. A level 0 tile is its own parent.
        constexpr TileId Parent() const { return level == 0 ? *this : TileId{ face, uint8_t(level - 1), x >> 1, y >> 1 }; }

        // The four tiles inside this one : bit 0 of `index` is the x half, bit 1 the y half.
        constexpr TileId Child(uint32_t index) const { return TileId{ face, uint8_t(level + 1), (x << 1) | (index & 1u), (y << 1) | ((index >> 1) & 1u) }; }

        // The ancestor `levelsUp` above, stopping at level 0
        constexpr TileId Ancestor(uint32_t levelsUp) const
        {
            const uint32_t up = levelsUp > level ? level : levelsUp;
            return TileId{ face, uint8_t(level - up), x >> up, y >> up };
        }

        // How many tiles a face has along one axis at this level
        constexpr uint32_t TilesPerSide() const { return 1u << level; }

        constexpr bool operator==(const TileId& o) const { return Key() == o.Key(); }
        constexpr bool operator!=(const TileId& o) const { return Key() != o.Key(); }
        constexpr bool operator<(const TileId& o) const { return Key() < o.Key(); }
    };

    struct TileIdHash {
        size_t operator()(const TileId& id) const noexcept { return std::hash<uint64_t>()(id.Key()); }
    };
}
