#include "bvh.hpp"
#include "engine/core/jobs/job_system.hpp"
#include "engine/world/engine.hpp"

#include <algorithm>
#include <atomic>
#include <future>
#include <limits>
#include <system_error>
#include <thread>

namespace Shard::Engine::Rendering::Raytracing {

    namespace {

        constexpr int kSAHBins = 12;
        constexpr uint32_t kMaxLeafTriangles = 4;

        constexpr uint32_t kMinTrianglesToParallelize = 8192;

        float SurfaceArea(const glm::vec3& boundsMin, const glm::vec3& boundsMax)
        {
            glm::vec3 e = boundsMax - boundsMin;
            if (e.x < 0.0f || e.y < 0.0f || e.z < 0.0f)
                return 0.0f;
            return 2.0f * (e.x * e.y + e.y * e.z + e.z * e.x);
        }

        void UpdateBounds(BVHNode& node, const std::vector<BVHPrimitive>& prims, const std::vector<uint32_t>& order)
        {
            glm::vec3 boundsMin(std::numeric_limits<float>::max());
            glm::vec3 boundsMax(std::numeric_limits<float>::lowest());

            for (uint32_t i = 0; i < node.triCount; i++)
            {
                const BVHPrimitive& p = prims[order[node.leftFirst + i]];
                boundsMin = glm::min(boundsMin, p.boundsMin);
                boundsMax = glm::max(boundsMax, p.boundsMax);
            }

            node.boundsMin = boundsMin;
            node.boundsMax = boundsMax;
        }

        bool FindBestSplit(const BVHNode& node, const std::vector<BVHPrimitive>& prims, const std::vector<uint32_t>& order,
            int& outAxis, float& outSplitPos, float& outCost)
        {
            outCost = std::numeric_limits<float>::max();
            bool found = false;

            for (int axis = 0; axis < 3; axis++)
            {
                float centroidMin = std::numeric_limits<float>::max();
                float centroidMax = std::numeric_limits<float>::lowest();

                for (uint32_t i = 0; i < node.triCount; i++)
                {
                    float c = prims[order[node.leftFirst + i]].centroid[axis];
                    centroidMin = std::min(centroidMin, c);
                    centroidMax = std::max(centroidMax, c);
                }

                if (centroidMax - centroidMin < 1e-8f)
                    continue;

                struct Bin
                {
                    glm::vec3 boundsMin{ std::numeric_limits<float>::max() };
                    glm::vec3 boundsMax{ std::numeric_limits<float>::lowest() };
                    uint32_t count = 0;
                };

                Bin bins[kSAHBins];
                float scale = kSAHBins / (centroidMax - centroidMin);

                for (uint32_t i = 0; i < node.triCount; i++)
                {
                    const BVHPrimitive& p = prims[order[node.leftFirst + i]];
                    int binIdx = std::min(kSAHBins - 1, (int)((p.centroid[axis] - centroidMin) * scale));
                    bins[binIdx].count++;
                    bins[binIdx].boundsMin = glm::min(bins[binIdx].boundsMin, p.boundsMin);
                    bins[binIdx].boundsMax = glm::max(bins[binIdx].boundsMax, p.boundsMax);
                }

                float leftArea[kSAHBins - 1];
                float rightArea[kSAHBins - 1];
                uint32_t leftCount[kSAHBins - 1];
                uint32_t rightCount[kSAHBins - 1];

                glm::vec3 lMin(std::numeric_limits<float>::max());
                glm::vec3 lMax(std::numeric_limits<float>::lowest());
                uint32_t lCount = 0;

                for (int i = 0; i < kSAHBins - 1; i++)
                {
                    lCount += bins[i].count;
                    lMin = glm::min(lMin, bins[i].boundsMin);
                    lMax = glm::max(lMax, bins[i].boundsMax);
                    leftCount[i] = lCount;
                    leftArea[i] = lCount > 0 ? SurfaceArea(lMin, lMax) : 0.0f;
                }

                glm::vec3 rMin(std::numeric_limits<float>::max());
                glm::vec3 rMax(std::numeric_limits<float>::lowest());
                uint32_t rCount = 0;

                for (int i = kSAHBins - 1; i >= 1; i--)
                {
                    rCount += bins[i].count;
                    rMin = glm::min(rMin, bins[i].boundsMin);
                    rMax = glm::max(rMax, bins[i].boundsMax);
                    rightCount[i - 1] = rCount;
                    rightArea[i - 1] = rCount > 0 ? SurfaceArea(rMin, rMax) : 0.0f;
                }

                float binWidth = (centroidMax - centroidMin) / kSAHBins;

                for (int i = 0; i < kSAHBins - 1; i++)
                {
                    float cost = leftCount[i] * leftArea[i] + rightCount[i] * rightArea[i];
                    if (cost < outCost)
                    {
                        outCost = cost;
                        outAxis = axis;
                        outSplitPos = centroidMin + binWidth * (i + 1);
                        found = true;
                    }
                }
            }

            return found;
        }

        struct BuildProgress
        {
            const BVHBuilder::ProgressFn* fn = nullptr;
            size_t total = 0;
            std::atomic<size_t> done{ 0 };
            std::atomic<float> reported{ 0.0f };

            void leaf(uint32_t triCount)
            {
                size_t newDone = done.fetch_add(triCount, std::memory_order_relaxed) + triCount;
                if (!fn || !*fn)
                    return;

                float frac = total ? (float)newDone / (float)total : 1.0f;

                float prev = reported.load(std::memory_order_relaxed);
                while (frac > prev)
                {
                    if (reported.compare_exchange_weak(prev, frac, std::memory_order_relaxed))
                    {
                        (*fn)(frac);
                        break;
                    }
                }
            }
        };

        // Levels a tree of median splits needs below a node of this many triangles
        uint32_t MedianLevels(uint32_t triCount)
        {
            uint32_t levels = 0;
            while (triCount > kMaxLeafTriangles)
            {
                triCount = (triCount + 1) / 2;
                levels++;
            }
            return levels;
        }

        void Subdivide(std::vector<BVHNode>& nodes, std::atomic<uint32_t>& nodesUsed, uint32_t nodeIdx,
            const std::vector<BVHPrimitive>& prims, std::vector<uint32_t>& order, BuildProgress& progress, uint32_t depth)
        {
            BVHNode& node = nodes[nodeIdx];

            if (node.triCount <= kMaxLeafTriangles)
            {
                progress.leaf(node.triCount);
                return;
            }

            auto rangeBegin = order.begin() + node.leftFirst;
            auto rangeEnd = rangeBegin + node.triCount;
            uint32_t leftCount = 0;

            // Lopsided splits could go past the bound : once only halving still fits under it, halve
            if (depth + MedianLevels(node.triCount) >= BVHBuilder::kMaxDepth)
            {
                if (depth >= BVHBuilder::kMaxDepth)
                {
                    progress.leaf(node.triCount);
                    return;
                }
                const glm::vec3 extent = node.boundsMax - node.boundsMin;
                const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
                leftCount = node.triCount / 2;
                std::nth_element(rangeBegin, rangeBegin + leftCount, rangeEnd, [&](uint32_t a, uint32_t b) {
                    return prims[a].centroid[axis] < prims[b].centroid[axis];
                });
            }
            else
            {
                int axis = 0;
                float splitPos = 0.0f, splitCost = 0.0f;
                if (!FindBestSplit(node, prims, order, axis, splitPos, splitCost)
                    || splitCost >= node.triCount * SurfaceArea(node.boundsMin, node.boundsMax))
                {
                    progress.leaf(node.triCount);
                    return;
                }

                auto mid = std::partition(rangeBegin, rangeEnd, [&](uint32_t primIdx) {
                    return prims[primIdx].centroid[axis] < splitPos;
                });

                leftCount = (uint32_t)std::distance(rangeBegin, mid);
                if (leftCount == 0 || leftCount == node.triCount)
                {
                    progress.leaf(node.triCount);
                    return;
                }
            }

            uint32_t leftFirst = node.leftFirst;
            uint32_t rightFirst = leftFirst + leftCount;
            uint32_t rightCount = node.triCount - leftCount;

            // Claim both children in one fetch_add. GPU traversal assumes right child = leftFirst + 1.
            uint32_t leftIdx = nodesUsed.fetch_add(2, std::memory_order_relaxed);
            uint32_t rightIdx = leftIdx + 1;

            nodes[leftIdx].leftFirst = leftFirst;
            nodes[leftIdx].triCount = leftCount;
            nodes[rightIdx].leftFirst = rightFirst;
            nodes[rightIdx].triCount = rightCount;

            node.leftFirst = leftIdx;
            node.triCount = 0;

            UpdateBounds(nodes[leftIdx], prims, order);
            UpdateBounds(nodes[rightIdx], prims, order);

            if (rightCount >= kMinTrianglesToParallelize)
            {
                if (Core::JobSystem* jobs = Core::GetEngine().GetJobSystem())
                {
                    Core::JobGroup group;
                    jobs->Submit(group, [&] { Subdivide(nodes, nodesUsed, rightIdx, prims, order, progress, depth + 1); });
                    Subdivide(nodes, nodesUsed, leftIdx, prims, order, progress, depth + 1);
                    jobs->Wait(group);
                    return;
                }
            }

            Subdivide(nodes, nodesUsed, leftIdx, prims, order, progress, depth + 1);
            Subdivide(nodes, nodesUsed, rightIdx, prims, order, progress, depth + 1);
        }

    }

    std::vector<BVHNode> BVHBuilder::Build(const std::vector<BVHPrimitive>& primitives, std::vector<uint32_t>& outOrder,
        const ProgressFn& onProgress)
    {
        size_t n = primitives.size();

        outOrder.resize(n);
        for (size_t i = 0; i < n; i++)
            outOrder[i] = (uint32_t)i;

        if (n == 0)
            return { BVHNode{ glm::vec3(0.0f), 0, glm::vec3(0.0f), 0 } };

        // Allocate 2n-1 nodes up front so BVHNode& references stay valid.
        std::vector<BVHNode> nodes(2 * n);
        std::atomic<uint32_t> nodesUsed{ 1 };

        nodes[0].leftFirst = 0;
        nodes[0].triCount = (uint32_t)n;
        UpdateBounds(nodes[0], primitives, outOrder);

        BuildProgress progress;
        progress.fn = &onProgress;
        progress.total = n;

        Subdivide(nodes, nodesUsed, 0, primitives, outOrder, progress, 0);

        if (onProgress)
            onProgress(1.0f);

        nodes.resize(nodesUsed.load(std::memory_order_relaxed));
        return nodes;
    }

    BVHAppend AppendBVH(const BVHNode& staticRoot, uint32_t staticNodes, uint32_t staticTriangles, const std::vector<BVHNode>& second)
    {
        BVHAppend out;
        out.tail.reserve(1 + second.size());
        out.tail.push_back(staticRoot);
        for (BVHNode node : second)
        {
            node.leftFirst += node.triCount == 0 ? staticNodes + 1u : staticTriangles;
            out.tail.push_back(node);
        }

        out.top.boundsMin = glm::min(staticRoot.boundsMin, out.tail.size() > 1 ? out.tail[1].boundsMin : staticRoot.boundsMin);
        out.top.boundsMax = glm::max(staticRoot.boundsMax, out.tail.size() > 1 ? out.tail[1].boundsMax : staticRoot.boundsMax);
        out.top.leftFirst = staticNodes;
        out.top.triCount = 0;
        return out;
    }

}
