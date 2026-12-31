#include "vk_texture_array.hpp"

#include "engine/renderer/rhi/gpu_memory.hpp"

#include "vk_api.hpp"
#include "vk_texture.hpp"

namespace Shard::Engine::Rendering {

    using namespace VK;

    VKTexture2DArray::VKTexture2DArray(const TextureSpecifications& specs, uint32_t layers)
    {
        m_Specifications = specs;
        m_Layers = layers;

        const VkFormat format = ToVkFormat(specs.internalFormat, specs.srgb);
        const bool depth = IsDepthFormat(format);

        ImageCreateInfo info;
        info.width = specs.width;
        info.height = specs.height;
        info.layers = layers;
        info.mips = TextureArrayMipLevels(specs);
        info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        info.format = format;
        info.name = "Texture array";
        info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (depth)
            info.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        else if (SupportsColorAttachment(format))
            info.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(Context::Get().GetPhysicalDevice(), format, &properties);
        if (specs.storage && !depth && (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))
            info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;

        Image& image = m_Resource.image;
        if (!image.Create(info))
        {
            DEBUG_ERROR("Could not create a texture array (", specs.width, "x", specs.height, ", ", layers, " layers)");
            return;
        }

        Context::Get().ImmediateSubmit([&](VkCommandBuffer cmd) {
            image.Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

            VkImageSubresourceRange range{depth ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : image.aspect, 0, image.mips, 0, image.layers};
            if (depth)
            {
                VkClearDepthStencilValue value{1.0f, 0};
                vkCmdClearDepthStencilImage(cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &range);
            }
            else
            {
                VkClearColorValue value{};
                vkCmdClearColorImage(cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &range);
            }

            image.TransitionToResting(cmd);
        });

        m_Resource.followsMipBias = true;
        m_Resource.SetSampler(MakeSamplerKey(specs, image.mips));

        m_GpuBytes = int64_t(image.width) * int64_t(image.height) * int64_t(image.layers) * int64_t(TexelSize(format));
        if (image.mips > 1)
            m_GpuBytes += m_GpuBytes / 3;
        GpuMemory::Add(GpuMemory::Kind::RenderTarget, m_GpuBytes);
    }

    bool VKTexture2DArray::UpdateLayers(const TextureLayerUpload* uploads, size_t count)
    {
        Image& image = m_Resource.image;
        if (!image.IsValid() || !uploads || count == 0)
            return false;

        Context& context = Context::Get();
        context.EnsureOutsideRendering();

        const uint32_t texelBytes = TextureArrayTexelBytes(m_Specifications);

        // The rectangles are staged first, so that a refused one does not leave the image half way through a layout change
        struct Staged { VkBuffer buffer; VkBufferImageCopy region; };
        std::vector<Staged> staged;
        staged.reserve(count);
        bool all = true;
        for (size_t i = 0; i < count; i++)
        {
            const TextureLayerUpload& u = uploads[i];
            const char* why = nullptr;
            if (!ValidateLayerUpload(m_Specifications, m_Layers, u, &why))
            {
                DEBUG_WARNING("Texture2DArray::UpdateLayers : ", why);
                all = false;
                continue;
            }

            const VkDeviceSize rowBytes = VkDeviceSize(u.width) * texelBytes;
            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceSize offset = 0;
            void* mapped = nullptr;
            if (!context.AllocStaging(rowBytes * u.height, buffer, offset, mapped))
            {
                all = false;
                continue;
            }

            // Packed rows : the staging copy drops the caller's pitch, so the GPU copy needs no row length
            const uint8_t* source = static_cast<const uint8_t*>(u.pixels);
            const size_t pitch = u.rowPitchBytes ? u.rowPitchBytes : size_t(rowBytes);
            for (uint32_t row = 0; row < u.height; row++)
                std::memcpy(static_cast<uint8_t*>(mapped) + row * rowBytes, source + row * pitch, size_t(rowBytes));

            VkBufferImageCopy region{};
            region.bufferOffset = offset;
            region.imageSubresource = {image.aspect, 0, u.layer, 1};
            region.imageOffset = {int32_t(u.x), int32_t(u.y), 0};
            region.imageExtent = {u.width, u.height, 1};
            staged.push_back({buffer, region});
        }

        if (staged.empty())
            return false;

        // One transition pair around every copy of the call (the staging ring is one buffer, so the copies share it)
        VkCommandBuffer cmd = context.Cmd();
        image.Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        for (const Staged& s : staged)
            vkCmdCopyBufferToImage(cmd, s.buffer, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &s.region);
        if (image.mips > 1)
            GenerateMips(cmd, image, image.RestingLayout());
        else
            image.TransitionToResting(cmd);
        return all;
    }

    VKTexture2DArray::~VKTexture2DArray()
    {
        GpuMemory::Add(GpuMemory::Kind::RenderTarget, -m_GpuBytes);
    }

    void VKTexture2DArray::Bind(uint32_t slot) const
    {
        if (VKRendererAPI* api = VKRendererAPI::Get())
            api->BindTextureUnit(slot, m_Resource.GetId());
    }

    bool VKTexture2DArray::BindImage(uint32_t unit, TextureAccess access) const
    {
        VKRendererAPI* api = VKRendererAPI::Get();
        if (!api || !(m_Resource.image.usage & VK_IMAGE_USAGE_STORAGE_BIT))
            return false;
        api->BindStorageImage(unit, m_Resource.GetId(), access, 0);
        return true;
    }

}
