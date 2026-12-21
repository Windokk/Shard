#include <gtest/gtest.h>

#include <random>
#include <vector>

#include "engine/core/jobs/job_system.hpp"
#include "engine/renderer/features/raytracing/bvh.hpp"
#include "support/test_engine_context.hpp"

using namespace Shard::Engine::Rendering::Raytracing;
using Shard::Engine::Core::JobSystem;
using Shard::Engine::Core::JobSystemDesc;

namespace {
    std::vector<BVHPrimitive> RandomTriangles(size_t n) {
        std::mt19937 rng(1234);
        std::uniform_real_distribution<float> pos(-100.0f, 100.0f), size(0.01f, 1.0f);
        std::vector<BVHPrimitive> prims(n);
        for (BVHPrimitive& p : prims) {
            glm::vec3 c(pos(rng), pos(rng), pos(rng));
            glm::vec3 e(size(rng), size(rng), size(rng));
            p.boundsMin = c - e;
            p.boundsMax = c + e;
            p.centroid = c;
        }
        return prims;
    }

    uint32_t CheckNode(const std::vector<BVHNode>& nodes, uint32_t idx, const std::vector<BVHPrimitive>& prims,
                       const std::vector<uint32_t>& order, std::vector<int>& seenSlots) {
        const BVHNode& n = nodes[idx];
        if (n.triCount > 0) {
            for (uint32_t i = 0; i < n.triCount; ++i) {
                ++seenSlots[n.leftFirst + i];
                const BVHPrimitive& p = prims[order[n.leftFirst + i]];
                EXPECT_TRUE(glm::all(glm::greaterThanEqual(p.boundsMin, n.boundsMin)));
                EXPECT_TRUE(glm::all(glm::lessThanEqual(p.boundsMax, n.boundsMax)));
            }
            return n.triCount;
        }
        const uint32_t left = n.leftFirst, right = n.leftFirst + 1;      // The GPU hard-codes right = left + 1.
        for (uint32_t child : {left, right}) {
            EXPECT_TRUE(glm::all(glm::greaterThanEqual(nodes[child].boundsMin, n.boundsMin)));
            EXPECT_TRUE(glm::all(glm::lessThanEqual(nodes[child].boundsMax, n.boundsMax)));
        }
        return CheckNode(nodes, left, prims, order, seenSlots) + CheckNode(nodes, right, prims, order, seenSlots);
    }

    void BuildAndCheck(size_t count) {
        std::vector<BVHPrimitive> prims = RandomTriangles(count);
        std::vector<uint32_t> order;
        std::atomic<int> progressCalls{0};
        std::vector<BVHNode> nodes = BVHBuilder::Build(prims, order, [&](float) { progressCalls.fetch_add(1); });

        ASSERT_EQ(order.size(), count);
        std::vector<int> originalSeen(count, 0);
        for (uint32_t o : order) { ASSERT_LT(o, count); ++originalSeen[o]; }
        for (size_t i = 0; i < count; ++i) ASSERT_EQ(originalSeen[i], 1) << "primitive " << i;

        std::vector<int> slotSeen(count, 0);
        EXPECT_EQ(CheckNode(nodes, 0, prims, order, slotSeen), count);
        for (size_t i = 0; i < count; ++i) ASSERT_EQ(slotSeen[i], 1) << "slot " << i;
    }
}

TEST(BVHBuilder, SerialBuild) {
    Shard::Tests::TestEngineContext context;
    Shard::Engine::Core::SetEngine(&context);
    BuildAndCheck(30000);
    Shard::Engine::Core::SetEngine(nullptr);
}

TEST(BVHBuilder, ParallelBuildIsValid) {
    JobSystemDesc desc;
    desc.workerCount = 3;
    JobSystem jobs(desc);
    Shard::Tests::TestEngineContext context;
    context.jobSystem = &jobs;
    Shard::Engine::Core::SetEngine(&context);
    for (int rep = 0; rep < 5; ++rep) BuildAndCheck(60000);
    Shard::Engine::Core::SetEngine(nullptr);
}

TEST(BVHBuilder, ConcurrentBuildsShareOnePool) {
    JobSystemDesc desc;
    desc.workerCount = 2;
    JobSystem jobs(desc);
    Shard::Tests::TestEngineContext context;
    context.jobSystem = &jobs;
    Shard::Engine::Core::SetEngine(&context);
    std::vector<std::thread> builders;
    for (int i = 0; i < 3; ++i) builders.emplace_back([] { BuildAndCheck(40000); });
    for (auto& t : builders) t.join();
    Shard::Engine::Core::SetEngine(nullptr);
}

// Two BVHs side by side in the arrays a shader reads : the static one, then the moving models' one appended (what the radiance cascades trace)
TEST(BVHBuilder, AppendedBVHReachesEveryTriangleOfBoth) {
    std::vector<BVHPrimitive> staticPrims = RandomTriangles(500);
    std::vector<uint32_t> staticOrder;
    std::vector<BVHNode> nodes = BVHBuilder::Build(staticPrims, staticOrder);

    std::vector<BVHPrimitive> movingPrims = RandomTriangles(40);
    for (BVHPrimitive& p : movingPrims) { p.boundsMin += 300.0f; p.boundsMax += 300.0f; p.centroid += 300.0f; }
    std::vector<uint32_t> movingOrder;
    const std::vector<BVHNode> moving = BVHBuilder::Build(movingPrims, movingOrder);

    const uint32_t staticNodes = (uint32_t)nodes.size();
    const BVHNode staticRoot = nodes[0];
    const BVHAppend appended = AppendBVH(staticRoot, staticNodes, 500, moving);

    nodes[0] = appended.top;
    nodes.insert(nodes.end(), appended.tail.begin(), appended.tail.end());

    // Every triangle slot, static [0, 500) and moving [500, 540), is reached exactly once from node 0
    std::vector<int> seen(540, 0);
    std::vector<uint32_t> stack{0};
    while (!stack.empty()) {
        const BVHNode node = nodes[stack.back()];
        stack.pop_back();
        if (node.triCount > 0) {
            for (uint32_t i = 0; i < node.triCount; ++i) {
                ASSERT_LT(node.leftFirst + i, 540u);
                ++seen[node.leftFirst + i];
            }
        } else {
            ASSERT_LT(node.leftFirst + 1, nodes.size());
            stack.push_back(node.leftFirst);
            stack.push_back(node.leftFirst + 1);
        }
    }
    for (int i = 0; i < 540; ++i) ASSERT_EQ(seen[i], 1) << "slot " << i;

    // The top box holds both
    EXPECT_TRUE(glm::all(glm::lessThanEqual(nodes[0].boundsMin, staticRoot.boundsMin)));
    EXPECT_TRUE(glm::all(glm::greaterThanEqual(nodes[0].boundsMax, moving[0].boundsMax)));
    // Node 0 is the only one of the static array that changed
    EXPECT_EQ(nodes[staticNodes].leftFirst, staticRoot.leftFirst);
}
