#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include <glm/glm.hpp>

namespace Shard::Engine::Rendering::Raytracing {

    // Mirrors BVHNode in path_trace.comp, 32 bytes std430. triCount 0 is an internal node, right child = leftFirst + 1.
    struct BVHNode
    {
        glm::vec3 boundsMin;
        uint32_t  leftFirst;
        glm::vec3 boundsMax;
        uint32_t  triCount;
    };

    struct BVHPrimitive
    {
        glm::vec3 centroid;
        glm::vec3 boundsMin;
        glm::vec3 boundsMax;
    };

    // Puts a second BVH after a first one in the same arrays (the buffers the shaders read, root at node 0) : `top` replaces node 0 (the parent of both roots), `tail` goes from node
    // `staticNodes` on : a copy of the static root, then the second BVH's nodes with their indices moved past the static ones. The second BVH's triangles go after the static triangles.
    struct BVHAppend
    {
        BVHNode top;
        std::vector<BVHNode> tail;
    };
    BVHAppend AppendBVH(const BVHNode& staticRoot, uint32_t staticNodes, uint32_t staticTriangles, const std::vector<BVHNode>& second);

    class BVHBuilder
    {
        public:
            // No tree is deeper than this (the root is at depth 0) : the traversal stack of raytracing_trace.glsl holds it, the node AppendBVH puts above included.
            static constexpr uint32_t kMaxDepth = 30;

            // outOrder[i] is the original index of the primitive at slot i. Callers must reorder their payload arrays the same way. onProgress is monotonic and may run on a worker thread.
            using ProgressFn = std::function<void(float)>;
            static std::vector<BVHNode> Build(const std::vector<BVHPrimitive>& primitives, std::vector<uint32_t>& outOrder,
                const ProgressFn& onProgress = {});
    };

}
