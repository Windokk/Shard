#ifdef SHARD_HAS_RTXGI

#include "rtxgi_volume.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>      // before the SDK's headers, which use size_t without including it
#include <vector>

#include <rtxgi/ddgi/DDGIVolume.h>

#include "engine/assets/vfs/filesystem.hpp"
#include "engine/core/diagnostics/logger.hpp"
#include "engine/renderer/features/lighting/probe_manager.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"
#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/texture/cubemap/cubemap.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"
#include "engine/renderer/rhi/resources/texture/texture_array.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/world/engine.hpp"

namespace Shard::Engine::Rendering {

    namespace {

        constexpr uint32_t kTileTexels = kRTXGIProbeTexels + 2;     // with the border

        TextureSpecifications Spec(uint32_t width, uint32_t height, TextureInternalFormat format)
        {
            TextureSpecifications spec;
            spec.width = width;
            spec.height = height;
            spec.internalFormat = format;
            spec.generateMips = false;
            spec.immutableStorage = true;
            spec.minFilter = TextureFilter::Linear;
            spec.magFilter = TextureFilter::Linear;
            spec.wrapS = TextureWrap::ClampEdge;
            spec.wrapT = TextureWrap::ClampEdge;
            spec.storage = true;        // the texture arrays are compute images
            return spec;
        }

        rtxgi::float3 ToSDK(const glm::vec3& v) { return { v.x, v.y, v.z }; }
    }

    struct RTXGIVolume::Descriptor final : rtxgi::DDGIVolumeBase
    {
        void Set(const rtxgi::DDGIVolumeDesc& desc) { m_desc = desc; }
        void Destroy() override {}
    };

    bool RTXGIPrograms::Load(IRenderContext& renderer)
    {
        if (m_Loaded || m_Failed)
            return m_Loaded;

        if (!RendererAPI::Current() || RendererAPI::Current()->GetAPI() != RendererAPI::API::Vulkan)
        {
            DEBUG_WARNING("RTXGI : the \"rtxgi\" GI model needs the Vulkan backend. The probe volumes keep the engine's own update.");
            m_Failed = true;
            return false;
        }

        const Filesystem::Path shaders = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders";

        auto load = [&](Program& program, const char* file, const char* name, const std::vector<std::string>& defines) {
            program.shader = ComputeShader::Create(shaders / file, defines);
            if (!program.shader || !program.shader->IsValid())
            {
                DEBUG_ERROR("RTXGI : ", file, " did not load. The probe volumes keep the engine's own update.");
                return false;
            }
            ComputePipelineSpecifications specs;
            specs.shader = program.shader;
            specs.debugName = name;
            program.pipeline = renderer.GetOrAddComputePipeline(specs);
            return program.pipeline != nullptr;
        };

        m_Loaded = load(trace, "compute/probes/probe_trace.comp", "RTXGITrace", { "SHARD_RTXGI" })
                && load(blendIrradiance, "compute/rtxgi/blend_irradiance.slang", "RTXGIBlendIrradiance", {})
                && load(blendDistance, "compute/rtxgi/blend_distance.slang", "RTXGIBlendDistance", {})
                && load(relocate, "compute/rtxgi/relocate.slang", "RTXGIRelocate", {})
                && load(classify, "compute/rtxgi/classify.slang", "RTXGIClassify", {})
                && load(resolve, "compute/probes/rtxgi_resolve.comp", "RTXGIResolve", {});
        m_Failed = !m_Loaded;
        return m_Loaded;
    }

    RTXGIVolume::RTXGIVolume() : m_Descriptor(std::make_unique<Descriptor>()) {}
    RTXGIVolume::~RTXGIVolume() = default;

    bool RTXGIVolume::Matches(const ProbeVolumeProxy& volume) const
    {
        return m_Counts == glm::max(volume.probeCounts, glm::ivec3(1)) && m_Origin == volume.GridOrigin() && m_Spacing == volume.GridSpacing() &&
               m_Relocation == volume.enableRelocation && m_RaysPerProbe == std::clamp(volume.raysPerProbe, 16, kMaxRaysPerProbe) + kRTXGIFixedRays;
    }

    bool RTXGIVolume::Build(const ProbeVolumeProxy& volume)
    {
        m_Counts = glm::max(volume.probeCounts, glm::ivec3(1));
        m_Origin = volume.GridOrigin();
        m_Spacing = volume.GridSpacing();
        m_Relocation = volume.enableRelocation;
        m_RaysPerProbe = std::clamp(volume.raysPerProbe, 16, kMaxRaysPerProbe) + kRTXGIFixedRays;
        m_Frame = 0;
        m_Updates = 0;

        // The descriptor is centred, the engine's grid starts at its first probe
        rtxgi::DDGIVolumeDesc desc;
        desc.origin = ToSDK(m_Origin + m_Spacing * glm::vec3(m_Counts - 1) * 0.5f);
        desc.probeSpacing = ToSDK(m_Spacing);
        desc.probeCounts = { m_Counts.x, m_Counts.y, m_Counts.z };
        desc.probeNumRays = m_RaysPerProbe;
        desc.probeNumIrradianceTexels = int(kTileTexels);
        desc.probeNumIrradianceInteriorTexels = int(kRTXGIProbeTexels);
        desc.probeNumDistanceTexels = int(kTileTexels);
        desc.probeNumDistanceInteriorTexels = int(kRTXGIProbeTexels);
        desc.probeRayDataFormat = rtxgi::EDDGIVolumeTextureFormat::F32x4;
        desc.probeIrradianceFormat = rtxgi::EDDGIVolumeTextureFormat::F16x4;
        desc.probeDistanceFormat = rtxgi::EDDGIVolumeTextureFormat::F16x2;
        desc.probeDataFormat = rtxgi::EDDGIVolumeTextureFormat::F16x4;
        desc.probeVariabilityFormat = rtxgi::EDDGIVolumeTextureFormat::F32;
        desc.probeRelocationEnabled = m_Relocation;
        desc.probeClassificationEnabled = true;     // the engine always classifies
        desc.probeMinFrontfaceDistance = 0.2f * std::min({ m_Spacing.x, m_Spacing.y, m_Spacing.z });
        m_Descriptor->Set(desc);

        const uint32_t probeCount = uint32_t(m_Counts.x * m_Counts.y * m_Counts.z);
        const uint32_t layers = uint32_t(m_Counts.y);
        const uint32_t planeX = uint32_t(m_Counts.x), planeZ = uint32_t(m_Counts.z);

        // New arrays read zero : offsets at zero, every probe active, and black irradiance, which the blending shader overwrites without history
        m_RayData = Texture2DArray::Create(Spec(uint32_t(m_RaysPerProbe), planeX * planeZ, TextureInternalFormat::RGBA32F), layers);
        m_Irradiance = Texture2DArray::Create(Spec(planeX * kTileTexels, planeZ * kTileTexels, TextureInternalFormat::RGBA16F), layers);
        m_Distance = Texture2DArray::Create(Spec(planeX * kTileTexels, planeZ * kTileTexels, TextureInternalFormat::RG16F), layers);
        m_ProbeData = Texture2DArray::Create(Spec(planeX, planeZ, TextureInternalFormat::RGBA16F), layers);
        m_Variability = Texture2DArray::Create(Spec(planeX * kRTXGIProbeTexels, planeZ * kRTXGIProbeTexels, TextureInternalFormat::R32F), layers);

        for (const auto& texture : { m_RayData, m_Irradiance, m_Distance, m_ProbeData, m_Variability })
            if (!texture || !texture->IsValid() || !texture->BindImage(0, TextureAccess::ReadWrite))
                return false;

        m_Constants = StorageBuffer::Create(uint32_t(sizeof(rtxgi::DDGIVolumeDescGPUPacked)));

        std::vector<glm::vec4> positions;
        positions.reserve(probeCount);
        for (int z = 0; z < m_Counts.z; z++)
            for (int y = 0; y < m_Counts.y; y++)
                for (int x = 0; x < m_Counts.x; x++)
                    positions.emplace_back(m_Origin + m_Spacing * glm::vec3(float(x), float(y), float(z)), 0.0f);
        m_ProbePositions = StorageBuffer::Create(probeCount * uint32_t(sizeof(glm::vec4)));
        m_ProbePositions->SetData(positions.data(), probeCount * uint32_t(sizeof(glm::vec4)));

        const std::vector<glm::vec4> state(probeCount, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
        m_ProbeState = StorageBuffer::Create(probeCount * uint32_t(sizeof(glm::vec4)));
        m_ProbeState->SetData(state.data(), probeCount * uint32_t(sizeof(glm::vec4)));

        m_AtlasProbesPerRow = std::max(1u, uint32_t(std::ceil(std::sqrt(float(probeCount)))));
        m_AtlasSize = m_AtlasProbesPerRow * kTileTexels;

        const std::vector<float> zeros(size_t(m_AtlasSize) * m_AtlasSize * 4, 0.0f);
        TextureSpecifications irradianceAtlas = Spec(m_AtlasSize, m_AtlasSize, TextureInternalFormat::RGBA16F);
        TextureSpecifications distanceAtlas = Spec(m_AtlasSize, m_AtlasSize, TextureInternalFormat::RG16F);
        m_IrradianceAtlas = Texture2D::Create(irradianceAtlas, zeros.data());
        m_DistanceAtlas = Texture2D::Create(distanceAtlas, zeros.data());

        return m_IrradianceAtlas && m_DistanceAtlas;
    }

    void RTXGIVolume::Update(IRenderContext& renderer, const RTXGIPrograms& programs, const ProbeVolumeProxy& volume, const RTXGIWorld& world, float hysteresis)
    {
        const uint32_t stride = uint32_t(std::clamp(volume.probeUpdateStride, 1, kMaxProbeUpdateStride));
        if (m_Frame++ % stride != 0)
            return;

        // The hysteresis is raised to the stride so that the response time in seconds stays the same
        m_Descriptor->SetProbeHysteresis(std::pow(hysteresis, float(stride)));
        m_Descriptor->Update();     // a new random rotation of the rays
        const rtxgi::DDGIVolumeDescGPUPacked packed = m_Descriptor->GetDescGPUPacked();
        m_Constants->SetData(&packed, uint32_t(sizeof(packed)));

        const uint32_t probeCount = uint32_t(m_Counts.x * m_Counts.y * m_Counts.z);
        const MemoryBarrierBit images = MemoryBarrierBit::ImageAccess;

        // Trace : ray data
        {
            programs.trace.pipeline->Bind();
            ComputeShader& shader = *programs.trace.shader;

            world.bvh->Bind(8);
            world.positions->Bind(9);
            world.attribs->Bind(10);
            world.materials->Bind(11);
            if (world.lights)
                world.lights->Bind(12);
            m_ProbePositions->Bind(13);
            m_ProbeState->Bind(14);

            m_RayData->BindImage(0, TextureAccess::WriteOnly);
            // The bounce reads last frame's atlases
            m_IrradianceAtlas->Bind(40);
            m_DistanceAtlas->Bind(41);
            if (world.sky)
                world.sky->Bind(46);

            const rtxgi::DDGIVolumeDescGPU gpu = m_Descriptor->GetDescGPU();

            shader.SetInt("uProbeCount", int(probeCount));
            shader.SetInt("uTileSize", int(kRTXGIProbeTexels));
            shader.SetInt("uAtlasProbesPerRow", int(m_AtlasProbesPerRow));
            shader.SetInt("uAtlasSize", int(m_AtlasSize));
            shader.SetInt("uLightCount", world.lightCount);
            shader.SetBool("uHasSky", world.sky != nullptr);
            shader.SetFloat("uSkyIntensity", world.skyIntensity);
            shader.SetVec3("uGridOrigin", m_Origin);
            shader.SetVec3("uGridSpacing", m_Spacing);
            shader.SetVec3("uProbeCounts", glm::vec3(m_Counts));
            shader.SetFloat("uIndirectIntensity", std::max(volume.indirectIntensity, 0.0f));
            shader.SetBool("uUseIndirect", m_Updates > 0);
            shader.SetInt("uRaysPerProbe", m_RaysPerProbe);
            shader.SetInt("uFixedRays", kRTXGIFixedRays);
            shader.SetVec4("uRayQuaternion", glm::vec4(gpu.probeRayRotation.x, gpu.probeRayRotation.y, gpu.probeRayRotation.z, gpu.probeRayRotation.w));

            renderer.DispatchCompute(programs.trace.pipeline, (uint32_t(m_RaysPerProbe) + 63) / 64, probeCount, 1, images);
        }

        // The SDK's shaders. Units : shard_rtxgi.hlsli.
        auto bindSDK = [&](const RTXGIPrograms::Program& program, const std::shared_ptr<Texture2DArray>& output) {
            program.pipeline->Bind();
            m_Constants->Bind(8);
            m_RayData->BindImage(0, TextureAccess::ReadOnly);
            if (output)
                output->BindImage(1, TextureAccess::ReadWrite);
            m_ProbeData->BindImage(2, TextureAccess::ReadWrite);
        };

        // Blending : one group per probe
        bindSDK(programs.blendIrradiance, m_Irradiance);
        m_Variability->BindImage(3, TextureAccess::ReadWrite);
        renderer.DispatchCompute(programs.blendIrradiance.pipeline, uint32_t(m_Counts.x), uint32_t(m_Counts.z), uint32_t(m_Counts.y), images);

        bindSDK(programs.blendDistance, m_Distance);
        renderer.DispatchCompute(programs.blendDistance.pipeline, uint32_t(m_Counts.x), uint32_t(m_Counts.z), uint32_t(m_Counts.y), images);

        const uint32_t probeGroups = (probeCount + 31) / 32;
        if (m_Relocation)
        {
            bindSDK(programs.relocate, nullptr);
            renderer.DispatchCompute(programs.relocate.pipeline, probeGroups, 1, 1, images);
        }
        bindSDK(programs.classify, nullptr);
        renderer.DispatchCompute(programs.classify.pipeline, probeGroups, 1, 1, images);

        // Into the engine's atlases and state buffer
        {
            programs.resolve.pipeline->Bind();
            ComputeShader& shader = *programs.resolve.shader;

            m_Irradiance->BindImage(0, TextureAccess::ReadOnly);
            m_Distance->BindImage(1, TextureAccess::ReadOnly);
            m_ProbeData->BindImage(2, TextureAccess::ReadOnly);
            m_IrradianceAtlas->BindImage(3, TextureAccess::WriteOnly);
            m_DistanceAtlas->BindImage(4, TextureAccess::WriteOnly);
            m_ProbeState->Bind(14);

            shader.SetInt("uProbeCount", int(probeCount));
            shader.SetVec3("uProbeCounts", glm::vec3(m_Counts));
            shader.SetVec3("uGridSpacing", m_Spacing);
            shader.SetInt("uAtlasProbesPerRow", int(m_AtlasProbesPerRow));
            shader.SetFloat("uEncodingGamma", m_Descriptor->GetProbeIrradianceEncodingGamma());

            // lit.frag samples the atlases and reads the states
            renderer.DispatchCompute(programs.resolve.pipeline, probeCount, 1, 1,
                                     MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch | MemoryBarrierBit::ShaderStorage);
        }

        m_Updates++;
    }

}

#endif
