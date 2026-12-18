#include "screen_space_service.hpp"

#include <algorithm>
#include <cmath>

#include "engine/core/diagnostics/logger.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"
#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/world/engine.hpp"

namespace Shard::Engine::Rendering {

    namespace {

        // Texture units of the depth / colour the init shaders sample (the binding in the shaders).
        constexpr uint32_t kUnitDepth = 47;
        constexpr uint32_t kUnitColor = 49;

        std::shared_ptr<ComputeShader> LoadShader(const Filesystem::Path& root, const char* name)
        {
            std::shared_ptr<ComputeShader> shader = ComputeShader::Create(root / "shaders/compute/screenspace" / name);
            if (!shader)
                DEBUG_ERROR(std::string("ScreenSpaceService : failed to load ") + name);
            return shader;
        }

        std::shared_ptr<ComputePipeline> MakePipeline(IRenderContext* renderer, const std::shared_ptr<ComputeShader>& shader, const char* debugName)
        {
            if (!shader)
                return nullptr;

            ComputePipelineSpecifications specs;
            specs.shader = shader;
            specs.debugName = debugName;
            return renderer->GetOrAddComputePipeline(specs);
        }

        std::shared_ptr<Texture2D> MakeChain(uint32_t width, uint32_t height, TextureFormat format, TextureInternalFormat internalFormat, TextureFilter minFilter, TextureFilter magFilter)
        {
            TextureSpecifications specs;
            specs.width = width;
            specs.height = height;
            specs.format = format;
            specs.internalFormat = internalFormat;
            // A mip min filter keeps every level of the immutable chain complete, also for what is only read with texelFetch.
            specs.minFilter = minFilter;
            specs.magFilter = magFilter;
            specs.wrapS = TextureWrap::ClampEdge;
            specs.wrapT = TextureWrap::ClampEdge;
            specs.generateMips = true;
            specs.immutableStorage = true;

            return Texture2D::Create(specs, static_cast<const void*>(nullptr));
        }

    }

    void ScreenSpaceService::Init(IRenderContext* renderer)
    {
        m_Renderer = renderer;
        m_Ready = false;

        const Filesystem::Path root = Core::GetEngine().GetFileManager()->GetEngineResRoot();

        m_HiZInitShader = LoadShader(root, "hiz_init.comp");
        m_HiZInitMsShader = LoadShader(root, "hiz_init_ms.comp");
        m_HiZReduceShader = LoadShader(root, "hiz_reduce.comp");
        m_ColorInitShader = LoadShader(root, "color_init.comp");
        m_ColorReduceShader = LoadShader(root, "color_reduce.comp");

        m_HiZInitPipeline = MakePipeline(renderer, m_HiZInitShader, "HiZInit");
        m_HiZInitMsPipeline = MakePipeline(renderer, m_HiZInitMsShader, "HiZInitMS");
        m_HiZReducePipeline = MakePipeline(renderer, m_HiZReduceShader, "HiZReduce");
        m_ColorInitPipeline = MakePipeline(renderer, m_ColorInitShader, "ColorPyramidInit");
        m_ColorReducePipeline = MakePipeline(renderer, m_ColorReduceShader, "ColorPyramidReduce");

        m_Ready = m_HiZInitPipeline && m_HiZInitMsPipeline && m_HiZReducePipeline && m_ColorInitPipeline && m_ColorReducePipeline;
        if (!m_Ready)
            DEBUG_ERROR("ScreenSpaceService : a shader is missing, the Hi-Z and colour pyramids cannot be built.");
    }

    uint32_t ScreenSpaceService::MipLevels(uint32_t width, uint32_t height)
    {
        return static_cast<uint32_t>(std::floor(std::log2(static_cast<double>(std::max({width, height, 1u}))))) + 1;
    }

    void ScreenSpaceService::Dispatch(const std::shared_ptr<ComputePipeline>& pipeline, uint32_t width, uint32_t height)
    {
        m_Renderer->DispatchCompute(pipeline, (width + 7) / 8, (height + 7) / 8, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
    }

    bool ScreenSpaceService::EnsureHiZ(HiZPyramid& pyramid, uint32_t width, uint32_t height, HiZMode mode, uint32_t maxLevels)
    {
        const uint32_t levels = maxLevels ? std::min(MipLevels(width, height), maxLevels) : MipLevels(width, height);

        if (pyramid.texture && pyramid.width == width && pyramid.height == height && pyramid.levels == levels && pyramid.mode == mode)
            return true;

        pyramid.texture = MakeChain(width, height, TextureFormat::RED, TextureInternalFormat::R32F, TextureFilter::NearestMipmapNearest, TextureFilter::Nearest);
        pyramid.width = width;
        pyramid.height = height;
        pyramid.levels = levels;
        pyramid.mode = mode;

        if (!pyramid.texture)
        {
            pyramid = HiZPyramid{};
            DEBUG_ERROR("ScreenSpaceService : the Hi-Z texture could not be created.");
            return false;
        }
        return true;
    }

    void ScreenSpaceService::BuildHiZ(const HiZPyramid& pyramid, const HiZSource& source)
    {
        if (!m_Ready || !pyramid.texture)
            return;

        RendererAPI* api = m_Renderer->GetRendererAPI();
        const int closest = pyramid.mode == HiZMode::Closest ? 1 : 0;

        const std::shared_ptr<ComputePipeline>& initPipeline = source.multisampled ? m_HiZInitMsPipeline : m_HiZInitPipeline;
        const std::shared_ptr<ComputeShader>& initShader = source.multisampled ? m_HiZInitMsShader : m_HiZInitShader;

        initPipeline->Bind();
        api->BindTextureUnit(kUnitDepth, source.depthTexture);
        pyramid.texture->BindImage(0, TextureAccess::WriteOnly, 0);
        initShader->SetInt("uSizeX", static_cast<int>(pyramid.width));
        initShader->SetInt("uSizeY", static_cast<int>(pyramid.height));
        if (source.multisampled)
        {
            initShader->SetInt("uSampleCount", static_cast<int>(source.samples));
            initShader->SetInt("uClosest", closest);
        }
        Dispatch(initPipeline, pyramid.width, pyramid.height);

        uint32_t srcWidth = pyramid.width, srcHeight = pyramid.height;
        for (uint32_t level = 1; level < pyramid.levels; level++)
        {
            const uint32_t dstWidth = std::max(srcWidth / 2, 1u);
            const uint32_t dstHeight = std::max(srcHeight / 2, 1u);

            m_HiZReducePipeline->Bind();
            pyramid.texture->BindImage(0, TextureAccess::ReadOnly, level - 1);
            pyramid.texture->BindImage(1, TextureAccess::WriteOnly, level);
            m_HiZReduceShader->SetInt("uSrcSizeX", static_cast<int>(srcWidth));
            m_HiZReduceShader->SetInt("uSrcSizeY", static_cast<int>(srcHeight));
            m_HiZReduceShader->SetInt("uDstSizeX", static_cast<int>(dstWidth));
            m_HiZReduceShader->SetInt("uDstSizeY", static_cast<int>(dstHeight));
            m_HiZReduceShader->SetInt("uClosest", closest);
            Dispatch(m_HiZReducePipeline, dstWidth, dstHeight);

            srcWidth = dstWidth;
            srcHeight = dstHeight;
        }
    }

    void ScreenSpaceService::BeginFrame()
    {
        m_MainHiZBuilt = false;
        m_MainColorBuilt = false;
    }

    bool ScreenSpaceService::PrepareMainHiZ(uint32_t width, uint32_t height, const HiZSource& source)
    {
        if (!m_Ready || !EnsureHiZ(m_MainHiZ, width, height, HiZMode::Closest, kMainHiZLevels))
            return false;

        if (!m_MainHiZBuilt)
        {
            BuildHiZ(m_MainHiZ, source);
            m_MainHiZBuilt = true;
        }
        return true;
    }

    bool ScreenSpaceService::PrepareMainColor(uint32_t width, uint32_t height, uint32_t sceneColorTexture)
    {
        if (!m_Ready || sceneColorTexture == 0 || !EnsureColorPyramid(m_MainColor, width, height, kMainColorLevels))
            return false;

        if (!m_MainColorBuilt)
        {
            BuildColorPyramid(m_MainColor, sceneColorTexture);
            m_MainColorBuilt = true;
        }
        return true;
    }

    bool ScreenSpaceService::EnsureColorPyramid(ColorPyramid& pyramid, uint32_t width, uint32_t height, uint32_t maxLevels)
    {
        const uint32_t levels = maxLevels ? std::min(MipLevels(width, height), maxLevels) : MipLevels(width, height);

        if (pyramid.texture && pyramid.width == width && pyramid.height == height && pyramid.levels == levels)
            return true;

        pyramid.texture = MakeChain(width, height, TextureFormat::RGBA, TextureInternalFormat::RGBA16F, TextureFilter::LinearMipmapLinear, TextureFilter::Linear);
        pyramid.width = width;
        pyramid.height = height;
        pyramid.levels = levels;
        pyramid.bindlessHandle = pyramid.texture ? pyramid.texture->GetBindlessHandle() : 0;

        if (!pyramid.texture)
        {
            pyramid = ColorPyramid{};
            DEBUG_ERROR("ScreenSpaceService : the colour pyramid texture could not be created.");
            return false;
        }
        return true;
    }

    void ScreenSpaceService::BuildColorPyramid(const ColorPyramid& pyramid, uint32_t sceneColorTexture)
    {
        if (!m_Ready || !pyramid.texture || sceneColorTexture == 0)
            return;

        RendererAPI* api = m_Renderer->GetRendererAPI();

        m_ColorInitPipeline->Bind();
        api->BindTextureUnit(kUnitColor, sceneColorTexture);
        pyramid.texture->BindImage(0, TextureAccess::WriteOnly, 0);
        m_ColorInitShader->SetInt("uSizeX", static_cast<int>(pyramid.width));
        m_ColorInitShader->SetInt("uSizeY", static_cast<int>(pyramid.height));
        Dispatch(m_ColorInitPipeline, pyramid.width, pyramid.height);

        uint32_t srcWidth = pyramid.width, srcHeight = pyramid.height;
        for (uint32_t level = 1; level < pyramid.levels; level++)
        {
            const uint32_t dstWidth = std::max(srcWidth / 2, 1u);
            const uint32_t dstHeight = std::max(srcHeight / 2, 1u);

            m_ColorReducePipeline->Bind();
            pyramid.texture->BindImage(0, TextureAccess::ReadOnly, level - 1);
            pyramid.texture->BindImage(1, TextureAccess::WriteOnly, level);
            m_ColorReduceShader->SetInt("uSrcSizeX", static_cast<int>(srcWidth));
            m_ColorReduceShader->SetInt("uSrcSizeY", static_cast<int>(srcHeight));
            m_ColorReduceShader->SetInt("uDstSizeX", static_cast<int>(dstWidth));
            m_ColorReduceShader->SetInt("uDstSizeY", static_cast<int>(dstHeight));
            Dispatch(m_ColorReducePipeline, dstWidth, dstHeight);

            srcWidth = dstWidth;
            srcHeight = dstHeight;
        }
    }

}
