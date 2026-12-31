#pragma once

#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

namespace Shard::Engine::Physics
{
    struct ConvexDecompositionSettings
    {
        float concavity = 0.05f;
        int maxPieces = 16;
    };

    // Splits a triangle soup into groups that are each close to convex, and returns the points of every group.
    // The mesh does not need to be closed or manifold. concavity is how far the hull of a group may stray from the mesh,
    // as a fraction of half the largest side of the mesh.
    std::vector<std::vector<glm::vec3>> DecomposeIntoConvexPieces(const std::vector<glm::vec3>& positions, const std::vector<uint32_t>& indices,
                                                                  const ConvexDecompositionSettings& settings);
}
