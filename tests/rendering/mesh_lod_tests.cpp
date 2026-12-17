#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <iostream>
#include <set>

#include "engine/renderer/rhi/resources/mesh/mesh_cooked.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh_lod.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"

using namespace Shard::Engine::Rendering;

namespace {

    // A mesh with positions and UVs only
    struct Builder {
        MeshCPUData data;
        static constexpr uint32_t kStride = 5 * sizeof(float);

        Builder() { data.layout = VertexLayout({ {"aPos", ShaderDataType::Vec3, 0, 0}, {"aTexCoord", ShaderDataType::Vec2, 1, 12} }, kStride); }

        uint32_t Vertex(glm::vec3 p)
        {
            const float v[5] = { p.x, p.y, p.z, p.x, p.y };
            const uint8_t* bytes = reinterpret_cast<const uint8_t*>(v);
            data.vertices.insert(data.vertices.end(), bytes, bytes + kStride);
            return uint32_t(data.vertices.size() / kStride - 1);
        }

        void Quad(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { for (uint32_t i : { a, b, c, a, c, d }) data.indices.push_back(i); }

        MeshCPUData Done()
        {
            SubMesh submesh{};
            submesh.indexCount = data.indices.size();
            submesh.vertexCount = data.vertices.size() / kStride;
            data.submeshes = { submesh };
            data.success = true;
            return data;
        }
    };

    MeshCPUData Grid(int quads)
    {
        Builder b;
        for (int z = 0; z <= quads; ++z)
            for (int x = 0; x <= quads; ++x)
                b.Vertex({ float(x) / quads, 0.0f, float(z) / quads });
        const int row = quads + 1;
        for (int z = 0; z < quads; ++z)
            for (int x = 0; x < quads; ++x)
                b.Quad(z * row + x, z * row + x + 1, (z + 1) * row + x + 1, (z + 1) * row + x);
        return b.Done();
    }

    // `count` separate upright blades, `segments` quads each
    MeshCPUData Blades(int count, int segments)
    {
        Builder b;
        for (int i = 0; i < count; ++i)
        {
            const glm::vec3 base(float(i % 16), 0.0f, float(i / 16));
            uint32_t left = 0, right = 0;
            for (int s = 0; s <= segments; ++s)
            {
                const float t = float(s) / segments;
                const uint32_t l = b.Vertex(base + glm::vec3(-0.05f, t, 0.2f * t * t));
                const uint32_t r = b.Vertex(base + glm::vec3(0.05f, t, 0.2f * t * t));
                if (s > 0) b.Quad(left, right, r, l);
                left = l;
                right = r;
            }
        }
        return b.Done();
    }

    glm::vec3 PositionOf(const MeshCPUData& data, uint32_t index)
    {
        size_t offset = 0;
        for (const VertexElement& element : data.layout.GetElements())
            if (element.name == "aPos") offset = element.offset;
        glm::vec3 p;
        std::memcpy(&p, data.vertices.data() + size_t(index) * data.layout.GetStride() + offset, sizeof(p));
        return p;
    }

    void ExpectConsistent(const MeshCPUData& data)
    {
        const size_t vertexCount = data.vertices.size() / data.layout.GetStride();
        size_t next = 0;
        for (const SubMesh& submesh : data.submeshes)
        {
            EXPECT_EQ(submesh.indexOffset, next);
            EXPECT_EQ(submesh.indexCount % 3, 0u);
            next += submesh.indexCount;
        }
        EXPECT_EQ(next, data.indices.size());
        for (uint32_t index : data.indices) ASSERT_LT(index, vertexCount);
    }

    const std::vector<MeshLodTarget> kTargets = { { 0.25f, 0.5f, 1.7f }, { 0.08f, 0.2f, 2.8f } };
}

TEST(MeshLod, FlatGridKeepsItsOutline)
{
    const std::vector<MeshCPUData> levels = BuildMeshLods(Grid(32), kTargets);
    ASSERT_EQ(levels.size(), 2u);

    size_t previous = 32 * 32 * 6;
    for (const MeshCPUData& level : levels)
    {
        ExpectConsistent(level);
        EXPECT_LT(level.indices.size(), previous / 2);
        previous = level.indices.size();

        float area = 0.0f;
        for (size_t i = 0; i + 2 < level.indices.size(); i += 3)
        {
            const glm::vec3 a = PositionOf(level, level.indices[i]);
            const glm::vec3 n = glm::cross(PositionOf(level, level.indices[i + 1]) - a, PositionOf(level, level.indices[i + 2]) - a);
            EXPECT_LT(n.y, 0.0f) << "a triangle turned over";
            area += glm::length(n) * 0.5f;
        }
        EXPECT_NEAR(area, 1.0f, 0.02f);
    }
}

TEST(MeshLod, FoliageDropsBladesAndWidensTheOthers)
{
    const MeshCPUData source = Blades(200, 6);
    const std::vector<MeshCPUData> levels = BuildMeshLods(source, kTargets);
    ASSERT_EQ(levels.size(), 2u);
    for (const MeshCPUData& level : levels) ExpectConsistent(level);

    EXPECT_LT(levels[0].indices.size(), source.indices.size() * 3 / 10);
    EXPECT_LT(levels[1].indices.size(), source.indices.size() / 8);

    // a blade that stays keeps its height and gets wider
    const auto widthOfFirstRoot = [](const MeshCPUData& data) {
        float widest = 0.0f;
        for (uint32_t i : data.indices)
            for (uint32_t j : data.indices)
            {
                const glm::vec3 a = PositionOf(data, i), b = PositionOf(data, j);
                if (std::abs(a.y) < 1e-4f && std::abs(b.y) < 1e-4f && std::abs(a.x - b.x) < 0.5f && std::abs(a.z - b.z) < 0.1f)
                    widest = std::max(widest, std::abs(a.x - b.x));
            }
        return widest;
    };
    EXPECT_NEAR(widthOfFirstRoot(levels[0]), 0.17f, 0.01f);
    EXPECT_GT(levels[0].boundsMax.y, 0.99f);
}

TEST(MeshLod, TheSameMeshGivesTheSameLevels)
{
    const std::vector<MeshCPUData> a = BuildMeshLods(Blades(100, 5), kTargets), b = BuildMeshLods(Blades(100, 5), kTargets);
    ASSERT_EQ(a.size(), b.size());
    for (size_t i = 0; i < a.size(); ++i)
    {
        EXPECT_EQ(a[i].vertices, b[i].vertices);
        EXPECT_EQ(a[i].indices, b[i].indices);
    }
}

TEST(MeshLod, AMeshThatCannotBeReducedHasNoLevel)
{
    Builder b;
    for (int i = 0; i < 8; ++i)
    {
        const float x = float(i) * 2.0f;
        b.Quad(b.Vertex({ x, 0, 0 }), b.Vertex({ x + 1, 0, 0 }), b.Vertex({ x + 1, 1, 0 }), b.Vertex({ x, 1, 0 }));
    }
    EXPECT_TRUE(BuildMeshLods(b.Done(), kTargets).empty());
}

// What the grass of the example project gives
TEST(MeshLod, ExampleGrass)
{
    for (const char* path : { "../example_project/resources/models/grass_a.fbx", "example_project/resources/models/grass_a.fbx" })
    {
        if (!std::filesystem::exists(path)) continue;
        const MeshCPUData source = DecodeMeshFile(Shard::Engine::Filesystem::Path(path));
        ASSERT_TRUE(source.success);
        const std::vector<MeshCPUData> levels = BuildMeshLods(source, kTargets);
        ASSERT_EQ(levels.size(), 2u);
        std::cout << "grass_a : " << source.indices.size() / 3 << " triangles";
        for (const MeshCPUData& level : levels) { ExpectConsistent(level); std::cout << ", " << level.indices.size() / 3; }
        std::cout << std::endl;
        return;
    }
    GTEST_SKIP() << "no example project";
}
