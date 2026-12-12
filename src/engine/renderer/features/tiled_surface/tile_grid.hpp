#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

// The mesh every tile is an instance of : a grid of quads x quads in the tile's (u, v) square, with a skirt hanging from its four edges. A vertex's position is not a
// point of space but (u, v, skirt) : shaders/common/tiled_surface.glsl places it from the tile's record.
//
// Triangles are counter-clockwise seen from the side u x v points to (the outside of the surface). The diagonal of every quad runs from (0, 0) to (1, 1), so that
// a grid whose odd vertices have moved onto the even ones (geomorphing) triangulates exactly like the parent's grid.
namespace Shard::Engine::Rendering::TiledSurface {

    // The engine's mesh vertex : what every material pipeline is built for
    struct GridVertex {
        glm::vec3 position;      // u, v, 1 on the skirt and 0 elsewhere
        glm::vec2 texCoord;
        glm::vec3 normal;
        glm::vec4 color;
        glm::vec3 tangent;
        glm::vec2 lightmapUV;
    };

    struct TileGrid {
        std::vector<GridVertex> vertices;
        std::vector<uint32_t> indices;
    };

    // `quads` per side, even (geomorphing pairs the vertices) and at least 2 : other values are rounded up
    inline TileGrid MakeTileGrid(uint32_t quads)
    {
        quads = quads < 2 ? 2 : quads + (quads & 1u);
        const uint32_t side = quads + 1;

        TileGrid grid;
        grid.vertices.reserve(size_t(side) * side + 4 * size_t(side));
        grid.indices.reserve(6 * (size_t(quads) * quads + 4 * size_t(quads)));

        const auto vertex = [&](uint32_t i, uint32_t j, float skirt) {
            const float u = float(i) / float(quads), v = float(j) / float(quads);
            grid.vertices.push_back({ glm::vec3(u, v, skirt), glm::vec2(u, v), glm::vec3(0, 1, 0), glm::vec4(1), glm::vec3(1, 0, 0), glm::vec2(0) });
            return uint32_t(grid.vertices.size() - 1);
        };

        for (uint32_t j = 0; j < side; ++j)
            for (uint32_t i = 0; i < side; ++i)
                vertex(i, j, 0.0f);
        for (uint32_t j = 0; j < quads; ++j)
            for (uint32_t i = 0; i < quads; ++i) {
                const uint32_t a = j * side + i, b = a + 1, c = a + side + 1, d = a + side;
                grid.indices.insert(grid.indices.end(), { a, b, c, a, c, d });
            }

        // The skirt : each edge walked counter-clockwise around the tile, so that its triangles face away from it
        for (int edge = 0; edge < 4; ++edge) {
            const auto at = [&](uint32_t k, uint32_t& i, uint32_t& j) {
                switch (edge) {
                    case 0: i = k; j = 0; break;
                    case 1: i = quads; j = k; break;
                    case 2: i = quads - k; j = quads; break;
                    default: i = 0; j = quads - k; break;
                }
            };
            uint32_t previousTop = 0, previousBottom = 0;
            for (uint32_t k = 0; k <= quads; ++k) {
                uint32_t i = 0, j = 0;
                at(k, i, j);
                const uint32_t top = j * side + i;
                const uint32_t bottom = vertex(i, j, 1.0f);
                if (k > 0)
                    grid.indices.insert(grid.indices.end(), { previousTop, previousBottom, bottom, previousTop, bottom, top });
                previousTop = top;
                previousBottom = bottom;
            }
        }
        return grid;
    }
}
