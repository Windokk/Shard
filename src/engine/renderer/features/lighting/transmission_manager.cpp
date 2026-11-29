#include "transmission_manager.hpp"

#include "engine/world/engine.hpp"
#include "engine/core/diagnostics/logger.hpp"

#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/gpu_profiler.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"

#include <algorithm>
#include <cmath>

namespace Shard::Engine::Rendering {

    namespace {
        constexpr uint32_t kUnitSource = 49;
        constexpr uint32_t kMaxLevels = 9;
    }

    void TransmissionManager::Init(IRenderContext* renderer)
    {
        m_Renderer = renderer;

        if (RendererAPI::Current() && RendererAPI::Current()->GetAPI() == RendererAPI::API::Null)
            return;

        const Filesystem::Path root = Core::GetEngine().GetFileManager()->GetEngineResRoot();

        auto load = [&](const char* name, const char* debugName, std::shared_ptr<ComputeShader>& shader) -> std::shared_ptr<ComputePipeline>
        {
            shader = ComputeShader::Create(root / "shaders/compute/ssr" / name);
            if (!shader)
            {
                DEBUG_ERROR(std::string("TransmissionManager : failed to load ") + name);
                return nullptr;
            }
            ComputePipelineSpecifications specs;
            specs.shader = shader;
            specs.debugName = debugName;
            return renderer->GetOrAddComputePipeline(specs);
        };

        m_InitPipeline = load("ssr_color_init.comp", "TransmissionColorInit", m_InitShader);
        m_ReducePipeline = load("ssr_color_reduce.comp", "TransmissionColorReduce", m_ReduceShader);
    }

    bool TransmissionManager::Capture(uint32_t sceneColor, uint32_t width, uint32_t height)
    {
        if (!IsReady() || sceneColor == 0 || width == 0 || height == 0)
            return false;

        if (!m_Pyramid || m_Width != width || m_Height != height)
        {
            m_Width = width;
            m_Height = height;
            m_Levels = std::min(static_cast<uint32_t>(std::floor(std::log2(static_cast<double>(std::max(width, height))))) + 1, kMaxLevels);

            TextureSpecifications specs;
            specs.width = width;
            specs.height = height;
            specs.format = TextureFormat::RGBA;
            specs.internalFormat = TextureInternalFormat::RGBA16F;
            specs.minFilter = TextureFilter::LinearMipmapLinear;
            specs.magFilter = TextureFilter::Linear;
            specs.wrapS = TextureWrap::ClampEdge;
            specs.wrapT = TextureWrap::ClampEdge;
            specs.generateMips = true;
            specs.immutableStorage = true;

            m_Pyramid = Texture2D::Create(specs, static_cast<const void*>(nullptr));
            m_Handle = m_Pyramid ? m_Pyramid->GetBindlessHandle() : 0;
            if (!m_Pyramid)
            {
                DEBUG_ERROR("TransmissionManager : the texture could not be created.");
                return false;
            }
        }

        RendererAPI* api = m_Renderer->GetRendererAPI();
        GpuScope scope(api->GetGpuProfiler(), "Transmission background");
        const MemoryBarrierBit barriers = MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch;

        m_InitPipeline->Bind();
        api->BindTextureUnit(kUnitSource, sceneColor);
        m_Pyramid->BindImage(0, TextureAccess::WriteOnly, 0);
        m_InitShader->SetInt("uSizeX", static_cast<int>(width));
        m_InitShader->SetInt("uSizeY", static_cast<int>(height));
        m_Renderer->DispatchCompute(m_InitPipeline, (width + 7) / 8, (height + 7) / 8, 1, barriers);

        uint32_t srcWidth = width, srcHeight = height;
        for (uint32_t level = 1; level < m_Levels; level++)
        {
            const uint32_t dstWidth = std::max(srcWidth / 2, 1u);
            const uint32_t dstHeight = std::max(srcHeight / 2, 1u);

            m_ReducePipeline->Bind();
            m_Pyramid->BindImage(0, TextureAccess::ReadOnly, level - 1);
            m_Pyramid->BindImage(1, TextureAccess::WriteOnly, level);
            m_ReduceShader->SetInt("uSrcSizeX", static_cast<int>(srcWidth));
            m_ReduceShader->SetInt("uSrcSizeY", static_cast<int>(srcHeight));
            m_ReduceShader->SetInt("uDstSizeX", static_cast<int>(dstWidth));
            m_ReduceShader->SetInt("uDstSizeY", static_cast<int>(dstHeight));
            m_Renderer->DispatchCompute(m_ReducePipeline, (dstWidth + 7) / 8, (dstHeight + 7) / 8, 1, barriers);

            srcWidth = dstWidth;
            srcHeight = dstHeight;
        }

        return true;
    }
}
