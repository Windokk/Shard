#pragma once

#include <vector>

#include "engine/renderer/rhi/resources/mesh/mesh.hpp"

namespace Shard::Engine::Rendering {

    // One level of detail to make from a mesh
    struct MeshLodTarget {
        float triangles = 0.25f;    // share of the source's triangles to get down to
        float parts = 0.5f;         // foliage : share of the small parts (blades, leaves) that stay
        float widen = 1.7f;         // foliage : how much the parts that stay widen, to cover for the others
    };

    // Lower levels of detail of a mesh, from the finest to the coarsest. Each is a mesh of its own, with the layout and the submeshes of the source.
    //
    // A mesh made of many small separate pieces (grass blades, leaf cards) first drops pieces and widens the others : collapsing edges alone cannot take a
    // blade of a few triangles far. Edges are then collapsed by the quadric error metric, without moving vertices, so attributes and UV seams hold.
    //
    // A level that would not remove at least 30 % of the triangles of the one before it ends the chain. Pure CPU work, no graphics call.
    std::vector<MeshCPUData> BuildMeshLods(const MeshCPUData& source, const std::vector<MeshLodTarget>& targets);
}
