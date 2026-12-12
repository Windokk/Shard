#include "texture_array.hpp"
#include "engine/renderer/rhi/render_thread.hpp"

#include "engine/renderer/rhi/backends/opengl/texture/gl_texture_array.hpp"
#include "engine/renderer/rhi/backends/null/null_rhi.hpp"
#include "engine/renderer/rhi/backends/vulkan/vk_texture_array.hpp"

#include "engine/renderer/rhi/renderer_api.hpp"

namespace Shard::Engine::Rendering{

    uint32_t TextureArrayTexelBytes(const TextureSpecifications& specs)
    {
        switch (specs.internalFormat)
        {
            case TextureInternalFormat::RED:     return 1;
            case TextureInternalFormat::RG:
            case TextureInternalFormat::R16:     return 2;
            case TextureInternalFormat::R16F:    return specs.halfFloatPixelData ? 2 : 4;
            case TextureInternalFormat::RG16F:   return specs.halfFloatPixelData ? 4 : 8;
            case TextureInternalFormat::RGBA:
            case TextureInternalFormat::RGBA8:
            case TextureInternalFormat::R32F:    return 4;
            case TextureInternalFormat::RGBA16F: return specs.halfFloatPixelData ? 8 : 16;
            case TextureInternalFormat::RGBA32F: return 16;
            default:                             return 0;
        }
    }

    uint32_t TextureArrayMipLevels(const TextureSpecifications& specs)
    {
        if (!specs.generateMips || specs.format == TextureFormat::Depth)
            return 1;

        uint32_t levels = 1;
        for (uint32_t side = std::max(specs.width, specs.height); side > 1; side /= 2)
            levels++;
        return levels;
    }

    bool ValidateLayerUpload(const TextureSpecifications& specs, uint32_t layerCount, const TextureLayerUpload& upload, const char** why)
    {
        const char* reason = nullptr;
        if (!upload.pixels)                                     reason = "no pixels";
        else if (upload.layer >= layerCount)                    reason = "the layer does not exist";
        else if (upload.width == 0 || upload.height == 0)       reason = "an empty rectangle";
        else if (uint64_t(upload.x) + upload.width > specs.width || uint64_t(upload.y) + upload.height > specs.height) reason = "the rectangle leaves the layer";
        else if (TextureArrayTexelBytes(specs) == 0)            reason = "this format cannot be uploaded to an array";
        else if (upload.rowPitchBytes != 0 && upload.rowPitchBytes < upload.width * TextureArrayTexelBytes(specs)) reason = "the row pitch is shorter than a row";
        if (why) *why = reason;
        return reason == nullptr;
    }

    std::shared_ptr<Texture2DArray> Texture2DArray::Create(const TextureSpecifications& specs, uint32_t layers)
    {
        if (layers == 0)
            return nullptr;

        switch(RendererAPI::Current()->GetAPI())
        {
            case RendererAPI::API::OpenGL:
                return OnGraphicsThread([&]() -> std::shared_ptr<Texture2DArray> { return std::make_shared<GLTexture2DArray>(specs, layers); });

            case RendererAPI::API::Vulkan:
                return OnGraphicsThread([&]() -> std::shared_ptr<Texture2DArray> { return std::make_shared<VKTexture2DArray>(specs, layers); });

            case RendererAPI::API::Null:
                return std::make_shared<Null::NullTexture2DArray>(specs, layers);

            default:
                return nullptr;
        }
    }
}
