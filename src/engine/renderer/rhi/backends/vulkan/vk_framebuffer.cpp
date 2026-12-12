#include "vk_framebuffer.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>

#include "vk_buffer.hpp"
#include "vk_texture.hpp"
#include "vk_vma.hpp"

#include "engine/renderer/rhi/gpu_memory.hpp"
#include "engine/renderer/rhi/render_thread.hpp"

namespace Shard::Engine::Rendering {

    using namespace VK;

    namespace {

        uint32_t NextFramebufferHandle()
        {
            static std::atomic<uint32_t> counter{1};
            return counter++;
        }

        void ClearToResting(VkCommandBuffer cmd, Image& image)
        {
            image.Transition(cmd, image.RestingLayout());
        }

        void GlobalBarrier(VkCommandBuffer cmd, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess)
        {
            VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            barrier.srcStageMask = srcStage;
            barrier.srcAccessMask = srcAccess;
            barrier.dstStageMask = dstStage;
            barrier.dstAccessMask = dstAccess;

            VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dependency.memoryBarrierCount = 1;
            dependency.pMemoryBarriers = &barrier;
            vkCmdPipelineBarrier2(cmd, &dependency);
        }

        // vkCmdResolveImage does not take depth : an empty rendering pass resolves it. Sample zero is the only mode every device has, and what OpenGL's blit
        // keeps ; it is a depth that was really drawn whatever the direction of the buffer, where min or max would grow the far or the near side of each edge.
        void ResolveDepth(VkCommandBuffer cmd, Image& source, Image& destination)
        {
            constexpr VkPipelineStageFlags2 kDepthStages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
            constexpr VkAccessFlags2 kDepthAccess = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            // A resolve, of a depth attachment too, runs in the colour output stage with colour accesses
            constexpr VkPipelineStageFlags2 kResolveStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            constexpr VkAccessFlags2 kResolveAccess = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;

            source.Transition(cmd, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
            destination.Transition(cmd, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
            GlobalBarrier(cmd, kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, kDepthStages | kResolveStage, kDepthAccess | kResolveAccess);

            VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            attachment.imageView = source.SubView(0, 1, 0, 1, VK_IMAGE_VIEW_TYPE_2D);
            attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            attachment.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
            attachment.resolveImageView = destination.SubView(0, 1, 0, 1, VK_IMAGE_VIEW_TYPE_2D);
            attachment.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

            VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
            info.renderArea = {{0, 0}, {source.width, source.height}};
            info.layerCount = 1;
            info.pDepthAttachment = &attachment;
            vkCmdBeginRendering(cmd, &info);
            vkCmdEndRendering(cmd);

            // The transitions below wait on the depth stages, which the resolve's write has to reach first
            GlobalBarrier(cmd, kResolveStage, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, kDepthStages, kDepthAccess);

            ClearToResting(cmd, source);
            ClearToResting(cmd, destination);
        }

        // Missing channels read 0 and alpha 1, like glReadPixels.
        void TexelToRGBA(const uint8_t* in, VkFormat format, uint32_t texel, float out[4])
        {
            out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 1.0f;

            switch (format)
            {
                case VK_FORMAT_R8_UNORM:
                case VK_FORMAT_R8G8_UNORM:
                case VK_FORMAT_R8G8B8A8_UNORM:
                case VK_FORMAT_R8G8B8A8_SRGB:
                    for (uint32_t c = 0; c < texel; c++)
                        out[c] = in[c] / 255.0f;
                    break;
                case VK_FORMAT_B8G8R8A8_UNORM:
                    out[0] = in[2] / 255.0f; out[1] = in[1] / 255.0f; out[2] = in[0] / 255.0f; out[3] = in[3] / 255.0f;
                    break;
                case VK_FORMAT_R16_UNORM:
                {
                    uint16_t value;
                    std::memcpy(&value, in, sizeof(value));
                    out[0] = value / 65535.0f;
                    break;
                }
                case VK_FORMAT_R16_SFLOAT:
                case VK_FORMAT_R16G16_SFLOAT:
                case VK_FORMAT_R16G16B16A16_SFLOAT:
                {
                    uint16_t halves[4];
                    std::memcpy(halves, in, texel);
                    for (uint32_t c = 0; c < texel / 2; c++)
                        out[c] = HalfToFloat(halves[c]);
                    break;
                }
                case VK_FORMAT_R32_SFLOAT:
                case VK_FORMAT_R32G32B32A32_SFLOAT:
                    std::memcpy(out, in, texel);
                    break;
                default:
                    break;
            }
        }
    }

    uint64_t VK::RenderTarget::Key() const
    {
        uint64_t key = static_cast<uint64_t>(ColorFormat());
        key = HashCombine64(key, static_cast<uint64_t>(DepthFormat()));
        key = HashCombine64(key, static_cast<uint64_t>(samples));
        for (uint32_t i = 0; i < extraColorCount; i++)
            key = HashCombine64(key, static_cast<uint64_t>(extraColors[i] ? extraColors[i]->format : VK_FORMAT_UNDEFINED));
        return key;
    }

    VKFramebuffer::VKFramebuffer(const FramebufferSpecifications& specs)
    {
        m_Specifications = specs;
        m_Handle = NextFramebufferHandle();
        Allocate();
    }

    VKFramebuffer::~VKFramebuffer()
    {
        if (!m_Destroyed)
            Destroy();
    }

    VkSampleCountFlagBits VKFramebuffer::ChooseSamples() const
    {
        const VkSampleCountFlags supported = Context::Get().GetCaps().sampleCounts;
        uint32_t wanted = std::max(m_Specifications.samplesCount, 1u);

        for (uint32_t samples = 64; samples >= 1; samples /= 2)
        {
            if (samples <= wanted && (supported & samples))
                return static_cast<VkSampleCountFlagBits>(samples);
        }
        return VK_SAMPLE_COUNT_1_BIT;
    }

    void VKFramebuffer::Allocate()
    {
        const FramebufferSpecifications& specs = m_Specifications;
        const VkSampleCountFlagBits samples = specs.multisampled ? ChooseSamples() : VK_SAMPLE_COUNT_1_BIT;
        const bool multisampled = specs.multisampled && samples != VK_SAMPLE_COUNT_1_BIT;

        const VkImageUsageFlags colorUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        const VkImageUsageFlags depthUsage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

        auto make = [&](std::unique_ptr<TextureResource>& resource, const TextureSpecifications& textureSpecs, bool depth, VkSampleCountFlagBits count, const char* name)
        {
            if (!resource)
                resource = std::make_unique<TextureResource>();

            ImageCreateInfo info;
            info.width = std::max(specs.width, 1u);
            info.height = std::max(specs.height, 1u);
            info.format = ToVkFormat(textureSpecs.internalFormat, textureSpecs.srgb);
            info.samples = count;
            info.usage = depth ? depthUsage : colorUsage;
            info.name = name;

            if (!resource->image.Create(info))
            {
                DEBUG_ERROR("Could not create the ", name, " of a framebuffer (", info.width, "x", info.height, ")");
                return;
            }

            SamplerKey sampler = MakeSamplerKey(textureSpecs, 1);
            if (count != VK_SAMPLE_COUNT_1_BIT)
                sampler.compare = false;
            resource->SetSampler(sampler);
            resource->PublishBindless();
        };

        if (specs.hasColor)
            make(m_Color, specs.colorSpecs, false, multisampled ? samples : VK_SAMPLE_COUNT_1_BIT, "Framebuffer color");
        if (specs.hasDepth)
            make(m_Depth, specs.depthSpecs, true, multisampled ? samples : VK_SAMPLE_COUNT_1_BIT, "Framebuffer depth");

        if (specs.hasColor)
        {
            // Extra outputs have the colour's sample count and are never resolved, a G-buffer is read per sample.
            m_ExtraColors.resize(specs.extraColorSpecs.size());
            for (size_t i = 0; i < specs.extraColorSpecs.size(); i++)
                make(m_ExtraColors[i], specs.extraColorSpecs[i], false, multisampled ? samples : VK_SAMPLE_COUNT_1_BIT, "Framebuffer extra color");
        }

        if (multisampled)
        {
            if (specs.hasColor)
                make(m_ResolveColor, specs.colorSpecs, false, VK_SAMPLE_COUNT_1_BIT, "Framebuffer resolved color");
            if (specs.hasDepth)
                make(m_ResolveDepth, specs.depthSpecs, true, VK_SAMPLE_COUNT_1_BIT, "Framebuffer resolved depth");
        }
        else
        {
            m_ResolveColor.reset();
            m_ResolveDepth.reset();
        }

        int64_t bytes = 0;
        std::vector<const std::unique_ptr<TextureResource>*> everything = {&m_Color, &m_Depth, &m_ResolveColor, &m_ResolveDepth};
        for (const auto& extra : m_ExtraColors)
            everything.push_back(&extra);
        for (const auto* resource : everything)
        {
            if (*resource && (*resource)->image.IsValid())
            {
                const Image& image = (*resource)->image;
                bytes += int64_t(image.width) * image.height * TexelSize(image.format) * static_cast<int64_t>(image.samples);
            }
        }
        GpuMemory::Add(GpuMemory::Kind::RenderTarget, bytes - m_GpuBytes);
        m_GpuBytes = bytes;
    }

    void VKFramebuffer::Release()
    {
        VKRendererAPI* api = VKRendererAPI::Get();
        if (api)
            api->ForgetTarget(this);

        for (auto* resource : {&m_Color, &m_Depth, &m_ResolveColor, &m_ResolveDepth})
        {
            if (*resource)
                (*resource)->image.Destroy();
        }
        for (auto& extra : m_ExtraColors)
        {
            if (extra)
                extra->image.Destroy();
        }
    }

    void VKFramebuffer::Destroy()
    {
        if (m_Destroyed)
            return;

        GpuMemory::Add(GpuMemory::Kind::RenderTarget, -m_GpuBytes);
        m_GpuBytes = 0;
        m_Destroyed = true;

        RenderThread& thread = RenderThread::Get();
        if (!thread.IsGraphicsThread())
        {
            auto held = std::make_shared<std::vector<std::unique_ptr<TextureResource>>>();
            held->push_back(std::move(m_Color));
            held->push_back(std::move(m_Depth));
            held->push_back(std::move(m_ResolveColor));
            held->push_back(std::move(m_ResolveDepth));
            for (auto& extra : m_ExtraColors)
                held->push_back(std::move(extra));
            m_ExtraColors.clear();

            const VKFramebuffer* self = this;
            thread.Post([self, held] {
                if (VKRendererAPI* api = VKRendererAPI::Get())
                    api->ForgetTarget(self);
                for (auto& resource : *held)
                {
                    if (resource)
                        resource->image.Destroy();
                }
                held->clear();
            });
            return;
        }

        Release();
        m_Color.reset();
        m_Depth.reset();
        m_ResolveColor.reset();
        m_ResolveDepth.reset();
        m_ExtraColors.clear();
    }

    void VKFramebuffer::Bind()
    {
        if (VKRendererAPI* api = VKRendererAPI::Get())
            api->SetTarget(this);
    }

    void VKFramebuffer::Unbind()
    {
        if (VKRendererAPI* api = VKRendererAPI::Get())
        {
            if (api->GetTarget() == this)
                api->SetTarget(nullptr);
        }
    }

    uint32_t VKFramebuffer::GetResolveColorAttachment() const
    {
        if (m_ResolveColor)
            return m_ResolveColor->GetId();
        return m_Color ? m_Color->GetId() : 0;
    }

    uint32_t VKFramebuffer::GetResolveDepthAttachment() const
    {
        if (m_ResolveDepth)
            return m_ResolveDepth->GetId();
        return m_Depth ? m_Depth->GetId() : 0;
    }

    Image* VKFramebuffer::ResolvedColorImage()
    {
        if (m_ResolveColor)
            return &m_ResolveColor->image;
        return m_Color ? &m_Color->image : nullptr;
    }

    RenderTarget VKFramebuffer::GetRenderTarget()
    {
        RenderTarget target;
        target.width = m_Specifications.width;
        target.height = m_Specifications.height;

        if (m_Color && m_Color->image.IsValid())
        {
            target.color = &m_Color->image;
            target.colorView = m_Color->image.SubView(0, 1, 0, 1, VK_IMAGE_VIEW_TYPE_2D);
            target.samples = m_Color->image.samples;

            for (size_t i = 0; i < m_ExtraColors.size() && i < RenderTarget::kMaxExtraColors; i++)
            {
                if (!m_ExtraColors[i] || !m_ExtraColors[i]->image.IsValid())
                    break;
                target.extraColors[i] = &m_ExtraColors[i]->image;
                target.extraColorViews[i] = m_ExtraColors[i]->image.SubView(0, 1, 0, 1, VK_IMAGE_VIEW_TYPE_2D);
                target.extraColorCount++;
            }
        }

        if (m_AttachedCubemap != 0)
        {
            // Point light shadow cubes: every layer is a target, the geometry shader picks the layer.
            if (TextureResource* cubemap = TextureResource::Find(m_AttachedCubemap); cubemap && cubemap->image.IsValid())
            {
                target.depth = &cubemap->image;
                target.depthView = cubemap->image.SubView(0, 1, 0, cubemap->image.layers, VK_IMAGE_VIEW_TYPE_2D_ARRAY);
                target.layers = cubemap->image.layers;
                target.width = cubemap->image.width;
                target.height = cubemap->image.height;
                target.samples = cubemap->image.samples;
            }
        }
        else if (m_AttachedLayerTexture != 0)
        {
            TextureResource* array = TextureResource::Find(m_AttachedLayerTexture);
            if (array && array->image.IsValid() && m_AttachedLayer < array->image.layers)
            {
                target.depth = &array->image;
                target.depthView = array->image.SubView(0, 1, m_AttachedLayer, 1, VK_IMAGE_VIEW_TYPE_2D);
                target.width = array->image.width;
                target.height = array->image.height;
                if (!target.color)
                    target.samples = array->image.samples;
            }
        }
        else if (m_Depth && m_Depth->image.IsValid())
        {
            target.depth = &m_Depth->image;
            target.depthView = m_Depth->image.SubView(0, 1, 0, 1, VK_IMAGE_VIEW_TYPE_2D);
            if (!target.color)
                target.samples = m_Depth->image.samples;
        }

        return target;
    }

    void VKFramebuffer::Resize(uint32_t width, uint32_t height)
    {
        m_Specifications.width = width;
        m_Specifications.height = height;

        Context::Get().WaitIdle();
        Release();
        Allocate();
    }

    void VKFramebuffer::SetSamplesCount(uint32_t samples)
    {
        if (!m_Specifications.multisampled || samples == m_Specifications.samplesCount)
            return;

        m_Specifications.samplesCount = std::max(samples, 1u);
        Resize(m_Specifications.width, m_Specifications.height);
    }

    void VKFramebuffer::AttachCubemapArray(uint32_t texture)
    {
        m_AttachedCubemap = texture;
        if (VKRendererAPI* api = VKRendererAPI::Get())
            api->ForgetTarget(this);
    }

    void VKFramebuffer::DetachCubemapArray()
    {
        m_AttachedCubemap = 0;
        if (VKRendererAPI* api = VKRendererAPI::Get())
            api->ForgetTarget(this);
    }

    void VKFramebuffer::AttachDepthLayer(uint32_t texture, uint32_t layer)
    {
        m_AttachedLayerTexture = texture;
        m_AttachedLayer = layer;
        if (VKRendererAPI* api = VKRendererAPI::Get())
            api->ForgetTarget(this);
    }

    void VKFramebuffer::ResolveMultisampled()
    {
        const bool color = m_Color && m_ResolveColor && m_Color->image.IsValid() && m_ResolveColor->image.IsValid();
        const bool depth = m_Depth && m_ResolveDepth && m_Depth->image.IsValid() && m_ResolveDepth->image.IsValid();
        if (!m_Specifications.multisampled || (!color && !depth))
            return;

        Context& context = Context::Get();
        context.EnsureOutsideRendering();
        VkCommandBuffer cmd = context.Cmd();

        if (color)
        {
            Image& source = m_Color->image;
            Image& destination = m_ResolveColor->image;

            source.Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            destination.Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

            VkImageResolve region{};
            region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.extent = {source.width, source.height, 1};
            vkCmdResolveImage(cmd, source.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

            ClearToResting(cmd, source);
            ClearToResting(cmd, destination);
        }

        if (depth)
            ResolveDepth(cmd, m_Depth->image, m_ResolveDepth->image);
    }

    void VKFramebuffer::CopyFrom(std::shared_ptr<Framebuffer> src)
    {
        VKFramebuffer* source = dynamic_cast<VKFramebuffer*>(src.get());
        if (!source)
            return;

        Context& context = Context::Get();
        context.EnsureOutsideRendering();
        VkCommandBuffer cmd = context.Cmd();

        for (int pass = 0; pass < 2; pass++)
        {
            const bool depth = pass == 1;
            auto& from = depth ? source->m_Depth : source->m_Color;
            auto& to = depth ? m_Depth : m_Color;
            if (!from || !to || !from->image.IsValid() || !to->image.IsValid())
                continue;

            Image& a = from->image;
            Image& b = to->image;
            const bool sameKind = a.format == b.format && a.samples == b.samples;

            if (a.width == b.width && a.height == b.height && sameKind)
            {
                a.Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                b.Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

                VkImageCopy region{};
                region.srcSubresource = {a.aspect, 0, 0, 1};
                region.dstSubresource = {b.aspect, 0, 0, 1};
                region.extent = {a.width, a.height, 1};
                vkCmdCopyImage(cmd, a.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            }
            else if (a.samples == VK_SAMPLE_COUNT_1_BIT && b.samples == VK_SAMPLE_COUNT_1_BIT)
            {
                a.Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                b.Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

                VkImageBlit region{};
                region.srcSubresource = {a.aspect, 0, 0, 1};
                region.srcOffsets[1] = {static_cast<int32_t>(a.width), static_cast<int32_t>(a.height), 1};
                region.dstSubresource = {b.aspect, 0, 0, 1};
                region.dstOffsets[1] = {static_cast<int32_t>(b.width), static_cast<int32_t>(b.height), 1};
                vkCmdBlitImage(cmd, a.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, depth ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
            }
            else
            {
                DEBUG_WARNING("Framebuffer::CopyFrom between two multisampled targets of another format is not supported by the Vulkan backend.");
                continue;
            }

            ClearToResting(cmd, a);
            ClearToResting(cmd, b);
        }
    }

    void VKFramebuffer::CopyDepthFrom(std::shared_ptr<Framebuffer> src)
    {
        VKFramebuffer* source = dynamic_cast<VKFramebuffer*>(src.get());
        if (!source || !source->m_Depth || !m_Depth || !source->m_Depth->image.IsValid() || !m_Depth->image.IsValid())
            return;

        Image& a = source->m_Depth->image;
        Image& b = m_Depth->image;
        if (a.format != b.format || a.samples != b.samples || a.width != b.width || a.height != b.height)
        {
            DEBUG_WARNING("Framebuffer::CopyDepthFrom needs two depth targets of the same size, format and samples : nothing was copied.");
            return;
        }

        Context& context = Context::Get();
        context.EnsureOutsideRendering();
        VkCommandBuffer cmd = context.Cmd();

        a.Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        b.Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

        VkImageCopy region{};
        region.srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
        region.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
        region.extent = {a.width, a.height, 1};
        vkCmdCopyImage(cmd, a.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        ClearToResting(cmd, a);
        ClearToResting(cmd, b);
    }

    void VKFramebuffer::BlitToScreen(uint32_t screenWidth, uint32_t screenHeight)
    {
        VKRendererAPI* api = VKRendererAPI::Get();
        Image* color = ResolvedColorImage();
        if (api && color)
            api->PresentImage(*color, screenWidth, screenHeight);
    }

    bool VKFramebuffer::ReadColorTexels(std::vector<uint8_t>& outTexels, VkFormat& outFormat, uint32_t& outWidth, uint32_t& outHeight)
    {
        Image* image = ResolvedColorImage();
        if (!m_Specifications.hasColor || !image || !image->IsValid())
            return false;

        Context& context = Context::Get();
        context.EnsureOutsideRendering();
        context.Flush();

        switch (image->format)
        {
            case VK_FORMAT_R8_UNORM:
            case VK_FORMAT_R8G8_UNORM:
            case VK_FORMAT_R8G8B8A8_UNORM:
            case VK_FORMAT_R8G8B8A8_SRGB:
            case VK_FORMAT_B8G8R8A8_UNORM:
            case VK_FORMAT_R16_UNORM:
            case VK_FORMAT_R16_SFLOAT:
            case VK_FORMAT_R16G16_SFLOAT:
            case VK_FORMAT_R16G16B16A16_SFLOAT:
            case VK_FORMAT_R32_SFLOAT:
            case VK_FORMAT_R32G32B32A32_SFLOAT:
                break;
            default:
                DEBUG_WARNING("Framebuffer::ReadPixels does not support this color format : nothing was read.");
                return false;
        }

        const uint32_t width = image->width;
        const uint32_t height = image->height;
        const uint32_t texel = TexelSize(image->format);
        const VkDeviceSize bytes = VkDeviceSize(width) * height * texel;

        VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufferInfo.size = bytes;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VmaAllocationCreateInfo allocationInfo{};
        allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
        allocationInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;

        VkBuffer readback = VK_NULL_HANDLE;
        VmaAllocation allocation = nullptr;
        VmaAllocationInfo result{};
        if (VK_CHECK(vmaCreateBuffer(context.GetAllocator(), &bufferInfo, &allocationInfo, &readback, &allocation, &result)) != VK_SUCCESS)
            return false;

        context.ImmediateSubmit([&](VkCommandBuffer cmd) {
            const VkImageLayout before = image->layout == VK_IMAGE_LAYOUT_UNDEFINED ? image->RestingLayout() : image->layout;
            image->Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {width, height, 1};
            vkCmdCopyImageToBuffer(cmd, image->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &region);

            image->Transition(cmd, before);
        });

        vmaInvalidateAllocation(context.GetAllocator(), allocation, 0, bytes);
        const uint8_t* gpu = static_cast<const uint8_t*>(result.pMappedData);
        outTexels.assign(gpu, gpu + bytes);
        vmaDestroyBuffer(context.GetAllocator(), readback, allocation);

        outFormat = image->format;
        outWidth = width;
        outHeight = height;
        return true;
    }

    bool VKFramebuffer::ReadPixelsRGBA8(std::vector<uint8_t>& outPixels)
    {
        std::vector<uint8_t> texels;
        VkFormat format = VK_FORMAT_UNDEFINED;
        uint32_t width = 0, height = 0;
        if (!ReadColorTexels(texels, format, width, height))
            return false;

        const uint32_t texel = TexelSize(format);
        const size_t rowBytes = size_t(width) * 4;
        outPixels.resize(rowBytes * height);

        for (uint32_t y = 0; y < height; y++)
        {
            uint8_t* destination = outPixels.data() + size_t(y) * rowBytes;
            const uint8_t* row = texels.data() + size_t(height - 1 - y) * width * texel;

            if (format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_R8G8B8A8_SRGB)
            {
                std::memcpy(destination, row, rowBytes);
                continue;
            }

            for (uint32_t x = 0; x < width; x++)
            {
                float rgba[4];
                TexelToRGBA(row + size_t(x) * texel, format, texel, rgba);
                for (uint32_t c = 0; c < 4; c++)
                    destination[size_t(x) * 4 + c] = static_cast<uint8_t>(std::clamp(rgba[c], 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }
        return true;
    }

    bool VKFramebuffer::ReadPixelsRGBAFloat(std::vector<float>& outPixels)
    {
        std::vector<uint8_t> texels;
        VkFormat format = VK_FORMAT_UNDEFINED;
        uint32_t width = 0, height = 0;
        if (!ReadColorTexels(texels, format, width, height))
            return false;

        const uint32_t texel = TexelSize(format);
        outPixels.resize(size_t(width) * height * 4);
        for (uint32_t y = 0; y < height; y++)
        {
            const uint8_t* row = texels.data() + size_t(height - 1 - y) * width * texel;
            for (uint32_t x = 0; x < width; x++)
                TexelToRGBA(row + size_t(x) * texel, format, texel, outPixels.data() + (size_t(y) * width + x) * 4);
        }
        return true;
    }

    void VKFramebuffer::UploadColorRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const uint8_t* rgba)
    {
        if (!m_Specifications.hasColor || m_Specifications.multisampled || !m_Color || !m_Color->image.IsValid())
            return;

        Image& image = m_Color->image;
        if (image.format != VK_FORMAT_R8G8B8A8_UNORM && image.format != VK_FORMAT_R8G8B8A8_SRGB)
        {
            DEBUG_WARNING("Framebuffer::UploadColorRegion needs an 8 bit RGBA target.");
            return;
        }

        Context& context = Context::Get();
        context.EnsureOutsideRendering();

        const size_t rowBytes = size_t(width) * 4;
        VkBuffer staging = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        void* mapped = nullptr;
        if (!context.AllocStaging(rowBytes * height, staging, offset, mapped))
            return;

        for (uint32_t row = 0; row < height; row++)
            std::memcpy(static_cast<uint8_t*>(mapped) + size_t(row) * rowBytes, rgba + size_t(height - 1 - row) * rowBytes, rowBytes);

        VkCommandBuffer cmd = context.Cmd();
        image.Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

        VkBufferImageCopy region{};
        region.bufferOffset = offset;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageOffset = {static_cast<int32_t>(x), static_cast<int32_t>(y), 0};
        region.imageExtent = {width, height, 1};
        vkCmdCopyBufferToImage(cmd, staging, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        ClearToResting(cmd, image);
    }

    void VKFramebuffer::BlitColorTo(Framebuffer& dst, uint32_t dstX, uint32_t dstY, uint32_t dstWidth, uint32_t dstHeight)
    {
        VKFramebuffer* destination = dynamic_cast<VKFramebuffer*>(&dst);
        Image* source = ResolvedColorImage();
        if (!destination || !source || !destination->m_Color || !destination->m_Color->image.IsValid() || !source->IsValid())
            return;

        Image& target = destination->m_Color->image;
        if (target.samples != VK_SAMPLE_COUNT_1_BIT)
            return;

        Context& context = Context::Get();
        context.EnsureOutsideRendering();
        VkCommandBuffer cmd = context.Cmd();

        source->Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        target.Transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

        VkImageBlit region{};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.srcOffsets[1] = {static_cast<int32_t>(source->width), static_cast<int32_t>(source->height), 1};
        region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstOffsets[0] = {static_cast<int32_t>(dstX), static_cast<int32_t>(dstY), 0};
        region.dstOffsets[1] = {static_cast<int32_t>(dstX + dstWidth), static_cast<int32_t>(dstY + dstHeight), 1};
        vkCmdBlitImage(cmd, source->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_LINEAR);

        ClearToResting(cmd, *source);
        ClearToResting(cmd, target);
    }

}
