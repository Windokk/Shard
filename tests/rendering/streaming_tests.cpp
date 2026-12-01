#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

#include <glm/gtc/matrix_transform.hpp>

#include "engine/core/config/cvar.hpp"
#include "engine/platform/filesystem/io_scheduler.hpp"
#include "engine/renderer/features/streaming/asset_streamer.hpp"
#include "engine/renderer/features/streaming/streaming_policy.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"

using namespace Shard::Engine::Rendering;
namespace Platform = Shard::Engine::Core::Platform;

namespace {
    Streaming::TextureDemand Demand(float importance) {
        Streaming::TextureDemand demand;
        demand.mipBytes = {1600, 400, 100, 25};
        demand.coarsestMip = 2;
        demand.importance = importance;
        return demand;
    }

    class StreamingNull : public ::testing::Test {
        protected:
            void SetUp() override {
                api = RendererAPI::Create(RendererAPI::API::Null);
                previous = RendererAPI::Current();
                RendererAPI::SetCurrent(api.get());
            }
            void TearDown() override {
                AssetStreamer::Get().Shutdown();
                RendererAPI::SetCurrent(previous);
            }

            std::shared_ptr<RendererAPI> api;
            RendererAPI* previous = nullptr;
    };

    CompressedImage MakeImage(uint32_t side) {
        CompressedImage image;
        image.width = image.height = side;
        image.format = BlockFormat::BC7;
        uint32_t size = side;
        for (uint32_t i = 0; i < MipCount(side, side); i++) {
            image.mips.emplace_back(MipBytes(image.format, size, size), uint8_t(i + 1));
            size = std::max(1u, size / 2);
        }
        return image;
    }
}

TEST(StreamingPolicy, KeepsEverythingWithoutALimit) {
    const auto mips = Streaming::FitToBudget({Demand(1.0f), Demand(2.0f)}, 0);
    EXPECT_EQ(mips, (std::vector<uint32_t>{0, 0}));
}

TEST(StreamingPolicy, TheLessImportantLosesLevelsFirst) {
    const auto mips = Streaming::FitToBudget({Demand(1.0f), Demand(100.0f)}, 2700);
    EXPECT_EQ(mips[1], 0u);
    EXPECT_GT(mips[0], 0u);
}

TEST(StreamingPolicy, NeverGoesPastTheCoarsestLevel) {
    const auto mips = Streaming::FitToBudget({Demand(1.0f), Demand(1.0f)}, 1);
    EXPECT_EQ(mips, (std::vector<uint32_t>{2, 2}));
}

TEST(StreamingPolicy, MipFollowsScreenSize) {
    EXPECT_EQ(Streaming::MipForScreenSize(1024, 2048.0f, 4), 0u);
    EXPECT_EQ(Streaming::MipForScreenSize(1024, 256.0f, 4), 2u);
    EXPECT_EQ(Streaming::MipForScreenSize(1024, 1.0f, 4), 4u);
    EXPECT_EQ(Streaming::MipForScreenSize(1024, 0.0f, 4), 4u);
    EXPECT_EQ(Streaming::MipForSide(1024, 512, 64), 4u);
}

TEST(StreamingPolicy, EvictsTheLeastRecentlyWanted) {
    const std::vector<Streaming::MeshCandidate> meshes = {{100, 500}, {100, 10}, {100, 100}, {100, 1000}};
    EXPECT_EQ(Streaming::PickEvictions(meshes, 400, 250, 1000, 120), (std::vector<size_t>{1, 2}));
    EXPECT_EQ(Streaming::PickEvictions(meshes, 400, 0, 1000, 120), std::vector<size_t>{});
    EXPECT_EQ(Streaming::PickEvictions(meshes, 400, 1, 1000, 120), (std::vector<size_t>{1, 2, 0}));
}

TEST(StreamingFiles, ReadsTheTailOfAStxFile) {
    const CompressedImage image = MakeImage(256);
    const auto path = (std::filesystem::temp_directory_path() / "shard_tail.stx").string();
    const std::vector<uint8_t> bytes = TextureCache::Serialize(image);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));

    TextureCache::FileLayout layout;
    ASSERT_TRUE(TextureCache::ReadLayout(path, layout));
    ASSERT_EQ(layout.mipSizes.size(), image.mips.size());

    const auto read = Platform::ReadFileRange(path, layout.mipOffsets[3], 0);
    ASSERT_TRUE(read.ok);
    CompressedImage tail;
    ASSERT_TRUE(TextureCache::DeserializeTail(read.data.data(), read.data.size(), layout, 3, tail));
    EXPECT_EQ(tail.width, 32u);
    ASSERT_EQ(tail.mips.size(), image.mips.size() - 3);
    for (size_t i = 0; i < tail.mips.size(); i++)
        EXPECT_EQ(tail.mips[i], image.mips[i + 3]);
}

TEST_F(StreamingNull, MeshLeavesAndComesBack) {
    MeshCPUData data;
    data.success = true;
    data.layout = VertexLayout({{"aPos", ShaderDataType::Vec3, 0, 0}}, 12);
    data.vertices.assign(36, 0);
    data.indices = {0, 1, 2};
    data.submeshes.push_back({0, 3, 3});

    auto mesh = Mesh::Create();
    mesh->CreateFromData(data);
    ASSERT_TRUE(mesh->Evict());
    EXPECT_FALSE(mesh->IsResident());
    EXPECT_EQ(mesh->AcquireCPUData(), nullptr);
    EXPECT_EQ(mesh->GetIndexCount(), 3u);

    MeshCPUData wrong = data;
    wrong.indices.push_back(0);
    EXPECT_FALSE(mesh->Restore(wrong));
    EXPECT_TRUE(mesh->Restore(data));
    EXPECT_TRUE(mesh->IsResident());
    EXPECT_NE(mesh->AcquireCPUData(), nullptr);
}

TEST_F(StreamingNull, TextureGetsItsFineLevels) {
    const CompressedImage image = MakeImage(512);
    const auto path = (std::filesystem::temp_directory_path() / "shard_stream.stx").string();
    const std::vector<uint8_t> bytes = TextureCache::Serialize(image);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    TextureCache::FileLayout layout;
    ASSERT_TRUE(TextureCache::ReadLayout(path, layout));

    auto texture = Texture2D::Create(TextureSpecifications(), image, 3);
    ASSERT_EQ(texture->GetWidth(), 64u);
    AssetStreamer::Get().RegisterTexture(texture, path, layout, 3);

    const RenderSnapshot scene;
    for (int i = 0; i < 1000 && texture->GetWidth() != 512u; i++) {
        AssetStreamer::Get().Update(scene, nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(texture->GetWidth(), 512u);
    EXPECT_EQ(AssetStreamer::Get().GetStats().textureUploads, 1u);
}
