#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <vector>

#include "engine/renderer/rhi/backends/null/null_rhi.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"
#include "engine/renderer/rhi/resources/texture/texture_array.hpp"

using namespace Shard::Engine::Rendering;

namespace {
    TextureSpecifications Spec(TextureInternalFormat format, uint32_t size)
    {
        TextureSpecifications specs;
        specs.width = specs.height = size;
        specs.internalFormat = format;
        specs.format = TextureFormat::RED;
        specs.generateMips = false;
        return specs;
    }

    class TextureArrayOnNull : public ::testing::Test {
        protected:
            void SetUp() override
            {
                api = RendererAPI::Create(RendererAPI::API::Null);
                previous = RendererAPI::Current();
                RendererAPI::SetCurrent(api.get());
            }
            void TearDown() override { RendererAPI::SetCurrent(previous); }

            std::shared_ptr<RendererAPI> api;
            RendererAPI* previous = nullptr;
    };
}

TEST(TextureArrayFormats, TexelBytesFollowTheCpuData)
{
    EXPECT_EQ(TextureArrayTexelBytes(Spec(TextureInternalFormat::RED, 4)), 1u);
    EXPECT_EQ(TextureArrayTexelBytes(Spec(TextureInternalFormat::RG, 4)), 2u);
    EXPECT_EQ(TextureArrayTexelBytes(Spec(TextureInternalFormat::R16, 4)), 2u);
    EXPECT_EQ(TextureArrayTexelBytes(Spec(TextureInternalFormat::RGBA8, 4)), 4u);
    EXPECT_EQ(TextureArrayTexelBytes(Spec(TextureInternalFormat::R32F, 4)), 4u);

    // Half floats are 2 bytes when the data says so, 4 when it is floats the backend converts
    TextureSpecifications half = Spec(TextureInternalFormat::R16F, 4);
    EXPECT_EQ(TextureArrayTexelBytes(half), 4u);
    half.halfFloatPixelData = true;
    EXPECT_EQ(TextureArrayTexelBytes(half), 2u);

    // Formats the GPU widens or that are not colour cannot be uploaded to an array
    EXPECT_EQ(TextureArrayTexelBytes(Spec(TextureInternalFormat::RGB8, 4)), 0u);
    EXPECT_EQ(TextureArrayTexelBytes(Spec(TextureInternalFormat::Depth32F, 4)), 0u);
}

TEST(TextureArrayFormats, EveryRefusalSaysWhy)
{
    const TextureSpecifications specs = Spec(TextureInternalFormat::R16, 64);
    std::vector<uint16_t> pixels(64 * 64, 7);
    TextureLayerUpload ok;
    ok.layer = 2; ok.x = 8; ok.y = 8; ok.width = 16; ok.height = 16; ok.pixels = pixels.data();
    const char* why = nullptr;
    EXPECT_TRUE(ValidateLayerUpload(specs, 4, ok, &why));
    EXPECT_EQ(why, nullptr);

    auto refused = [&](TextureLayerUpload u) { why = nullptr; const bool r = ValidateLayerUpload(specs, 4, u, &why); EXPECT_NE(why, nullptr); return r; };
    TextureLayerUpload u = ok; u.pixels = nullptr;                EXPECT_FALSE(refused(u));
    u = ok; u.layer = 4;                                          EXPECT_FALSE(refused(u));   // layers are 0 to 3
    u = ok; u.width = 0;                                          EXPECT_FALSE(refused(u));
    u = ok; u.x = 60;                                             EXPECT_FALSE(refused(u));   // 60 + 16 leaves the layer
    u = ok; u.y = 0xFFFFFFF0u;                                    EXPECT_FALSE(refused(u));   // the sum must not wrap
    u = ok; u.rowPitchBytes = 8;                                  EXPECT_FALSE(refused(u));   // 16 texels of 2 bytes do not fit in 8
    u = ok; u.rowPitchBytes = 128;                                EXPECT_TRUE(ValidateLayerUpload(specs, 4, u, &why));

    // A rectangle that exactly fills the layer is fine
    u = ok; u.x = u.y = 0; u.width = u.height = 64;               EXPECT_TRUE(ValidateLayerUpload(specs, 4, u, &why));
}

TEST_F(TextureArrayOnNull, CreatesAndAcceptsGoodUploadsOnly)
{
    const TextureSpecifications specs = Spec(TextureInternalFormat::R16, 32);
    std::shared_ptr<Texture2DArray> atlas = Texture2DArray::Create(specs, 8);
    ASSERT_NE(atlas, nullptr);
    EXPECT_EQ(atlas->GetLayerCount(), 8u);
    EXPECT_EQ(atlas->GetWidth(), 32u);
    EXPECT_EQ(Texture2DArray::Create(specs, 0), nullptr);

    std::vector<uint16_t> page(32 * 32, 0x8000);
    TextureLayerUpload good;
    good.layer = 7; good.width = good.height = 32; good.pixels = page.data();
    EXPECT_TRUE(atlas->UpdateLayers(&good, 1));

    TextureLayerUpload both[2] = { good, good };
    both[1].layer = 8;   // does not exist
    EXPECT_FALSE(atlas->UpdateLayers(both, 2));
    EXPECT_FALSE(atlas->UpdateLayers(nullptr, 0));
}
