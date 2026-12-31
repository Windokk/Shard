#include "reservoirs.hpp"

#include "engine/core/config/cvar.hpp"

#ifdef SHARD_HAS_RTXDI

#include <algorithm>
#include <cstdio>
#include <vector>

#include <Rtxdi/DI/ReSTIRDI.h>
#include <Rtxdi/GI/ReSTIRGI.h>
#include <Rtxdi/RtxdiUtils.h>

#include "engine/renderer/frontend/renderer.hpp"
#include "engine/renderer/rhi/gpu_profiler.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/world/engine.hpp"

#endif

namespace Shard::Engine::Rendering::Raytracing {

#ifdef SHARD_HAS_RTXDI

    namespace {

        Core::CVar<bool> cvDirect("pt.restir_di", true,
            "Path traced pipeline : ReSTIR DI picks the light each pixel is lit by among all lights and emissive triangles, and reuses it over time and space");
        Core::CVar<bool> cvIndirect("pt.restir_gi", true,
            "Path traced pipeline : ReSTIR GI reuses over time and space the points the diffuse rays of the pixels landed on, for the light that bounced once or more");
        Core::CVar<bool> cvRayBias("pt.restir_rays", true,
            "Path traced pipeline : ReSTIR checks with rays that reused samples are seen by the surfaces they come from. Off : fewer rays, shadows and their edges come out a few percent dark");
        Core::CVar<int> cvCandidates("pt.restir_candidates", 8,
            "Path traced pipeline : the lights, and the emissive triangles, each pixel tries every frame before ReSTIR DI keeps one", Core::CVarFlags::None, 1, 32);
        Core::CVar<int> cvSpatialSamples("pt.restir_spatial_samples", 2,
            "Path traced pipeline : the neighbours each pixel takes from in the spatial passes of ReSTIR (0 : none)", Core::CVarFlags::None, 0, 8);
        Core::CVar<float> cvRadius("pt.restir_radius", 32.0f,
            "Path traced pipeline : how far, in pixels of the traced picture, those neighbours are taken", Core::CVarFlags::None, 1.0f, 128.0f);
        Core::CVar<int> cvHistory("pt.restir_history", 20,
            "Path traced pipeline : the frames a reservoir is reused over at most (ReSTIR GI : two fifths of it). More : less noise, and lights and objects that move are followed later",
            Core::CVarFlags::None, 1, 60);

        // The shaders in compute/rtxdi declare the same. The path tracer's are kept as it bound them.
        constexpr uint32_t kSurfaceBinding = 40, kReservoirBinding = 41, kOffsetBinding = 42;
        constexpr uint32_t kSecondaryBinding = 43, kGIReservoirBinding = 44;
        constexpr uint32_t kVelocityUnit = 69;
        constexpr uint32_t kDirectImage = 6;

        constexpr uint32_t kSurfaceStride = 32;                 // StoredSurface
        constexpr uint32_t kSecondaryStride = 32;               // SecondarySample
        constexpr uint32_t kNeighborOffsets = 8192;

        struct Pass
        {
            std::shared_ptr<ComputeShader> shader;
            std::shared_ptr<ComputePipeline> pipeline;

            void Load(Renderer& renderer, const Filesystem::Path& path, const char* debugName)
            {
                shader = ComputeShader::Create(path);
                if (!shader)
                    return;
                ComputePipelineSpecifications specs;
                specs.shader = shader;
                specs.debugName = debugName;
                pipeline = renderer.GetOrAddComputePipeline(specs);
            }

            bool Ready() { return pipeline && shader->Poll(); }
        };

        std::shared_ptr<Texture2D> CreateLightImage(uint32_t width, uint32_t height)
        {
            TextureSpecifications specs;
            specs.width = width;
            specs.height = height;
            specs.format = TextureFormat::RGBA;
            specs.internalFormat = TextureInternalFormat::RGBA16F;
            specs.minFilter = TextureFilter::Nearest;
            specs.magFilter = TextureFilter::Nearest;
            specs.wrapS = TextureWrap::ClampEdge;
            specs.wrapT = TextureWrap::ClampEdge;
            specs.generateMips = false;
            specs.immutableStorage = true;
            return Texture2D::Create(specs, static_cast<const void*>(nullptr));
        }
    }

    struct Reservoirs::Impl
    {
        bool loaded = false;
        Pass surfaces, directTemporal, directSpatial, indirectTemporal, indirectSpatial;

        std::unique_ptr<rtxdi::ReSTIRDIContext> direct;
        std::unique_ptr<rtxdi::ReSTIRGIContext> indirect;
        std::shared_ptr<StorageBuffer> surfaceBuffer, offsetBuffer, directReservoirs, secondaryBuffer, indirectReservoirs;
        std::shared_ptr<Texture2D> directImage;
        uint32_t width = 0, height = 0;

        // Of the last frame resampled
        uint32_t frame = 0;
        bool hasSurfaces = false, hasDirect = false, hasIndirect = false;
        glm::vec3 cameraPosition{0.0f}, cameraForward{0.0f};
        Core::WorldPosition origin;
        uint32_t localLights = 0, directionalLights = 0, emitters = 0;

        // Of this one, between Begin and Finish
        View view;
        bool history = false, pendingIndirect = false;

        void Forget() { hasSurfaces = hasDirect = hasIndirect = pendingIndirect = false; }

        void Resize(uint32_t newWidth, uint32_t newHeight)
        {
            width = newWidth;
            height = newHeight;
            surfaceBuffer = StorageBuffer::Create(width * height * 2 * kSurfaceStride);
            surfaceBuffer->Fill(0);
            direct.reset();
            indirect.reset();
            directReservoirs.reset();
            directImage.reset();
            secondaryBuffer.reset();
            indirectReservoirs.reset();
            Forget();

            if (!offsetBuffer)
            {
                std::vector<uint8_t> packed(kNeighborOffsets * 2);
                rtxdi::FillNeighborOffsetBuffer(packed.data(), kNeighborOffsets, ReSTIRDI_SpatialSamplingMode::StratifiedLowDiscrepancy);
                std::vector<glm::vec2> offsets(kNeighborOffsets);
                for (uint32_t i = 0; i < kNeighborOffsets; i++)
                    offsets[i] = glm::max(glm::vec2(static_cast<int8_t>(packed[i * 2]), static_cast<int8_t>(packed[i * 2 + 1])) / 127.0f, glm::vec2(-1.0f));
                offsetBuffer = StorageBuffer::Create(static_cast<uint32_t>(offsets.size() * sizeof(glm::vec2)));
                offsetBuffer->SetData(offsets.data(), static_cast<uint32_t>(offsets.size() * sizeof(glm::vec2)));
            }
        }

        void CreateDirect()
        {
            rtxdi::ReSTIRDIStaticParameters params;
            params.NeighborOffsetCount = kNeighborOffsets;
            params.RenderWidth = width;
            params.RenderHeight = height;
            direct = std::make_unique<rtxdi::ReSTIRDIContext>(params);
            directReservoirs = StorageBuffer::Create(direct->GetReservoirBufferParameters().reservoirArrayPitch * rtxdi::c_NumReSTIRDIReservoirBuffers
                * static_cast<uint32_t>(sizeof(RTXDI_PackedDIReservoir)));
            directReservoirs->Fill(0);
            directImage = CreateLightImage(width, height);
        }

        void CreateIndirect()
        {
            rtxdi::ReSTIRGIStaticParameters params;
            params.RenderWidth = width;
            params.RenderHeight = height;
            indirect = std::make_unique<rtxdi::ReSTIRGIContext>(params);
            indirect->SetResamplingMode(rtxdi::ReSTIRGI_ResamplingMode::TemporalAndSpatial);
            secondaryBuffer = StorageBuffer::Create(width * height * kSecondaryStride);
            secondaryBuffer->Fill(0);
            indirectReservoirs = StorageBuffer::Create(indirect->GetReservoirBufferParameters().reservoirArrayPitch * rtxdi::c_NumReSTIRGIReservoirBuffers
                * static_cast<uint32_t>(sizeof(RTXDI_PackedGIReservoir)));
            indirectReservoirs->Fill(0);
        }

        struct Buffers
        {
            RTXDI_ReservoirBufferParameters layout;
            uint32_t temporalInput, temporalOutput, spatialOutput;
            uint32_t permutation;
        };

        void Run(Renderer& renderer, Pass& pass, const char* name, const Buffers& buffers, bool reuse, MemoryBarrierBit barrier)
        {
            GpuScope scope(renderer.GetRendererAPI()->GetGpuProfiler(), name);
            pass.pipeline->Bind();
            ComputeShader& shader = *pass.shader;
            shader.SetMat4("uInvViewProjection", view.invViewProjection);
            shader.SetVec3("uCameraPosition", view.cameraPosition);
            shader.SetFloat("uMipBias", view.mipBias);
            shader.SetVec3("uCameraForward", view.cameraForward);
            shader.SetInt("uFrame", static_cast<int>(frame));
            shader.SetVec3("uPreviousCameraPosition", reuse ? cameraPosition : view.cameraPosition);
            shader.SetInt("uStandOnTraced", view.standOnTraced ? 1 : 0);
            shader.SetVec3("uPreviousCameraForward", reuse ? cameraForward : view.cameraForward);
            shader.SetInt("uHistory", reuse ? 1 : 0);
            shader.SetInt("uWidth", static_cast<int>(width));
            shader.SetInt("uHeight", static_cast<int>(height));
            shader.SetInt("uTerms", static_cast<int>(view.terms));
            shader.SetInt("uSurfaceSlot", static_cast<int>(frame & 1u));
            shader.SetInt("uLocalLights", static_cast<int>(view.localLights));
            shader.SetInt("uDirectionalLights", static_cast<int>(view.directionalLights));
            shader.SetInt("uEmitterCount", static_cast<int>(view.emitters));
            shader.SetFloat("uEmitterPower", view.emitterPower);
            shader.SetInt("uRayTracedBias", cvRayBias.Get() ? 1 : 0);
            shader.SetInt("uCandidates", cvCandidates.Get());
            shader.SetInt("uSpatialSamples", cvSpatialSamples.Get());
            shader.SetFloat("uSpatialRadius", cvRadius.Get());
            shader.SetInt("uHistoryLength", cvHistory.Get());
            shader.SetInt("uNeighborOffsetMask", static_cast<int>(kNeighborOffsets - 1));
            shader.SetInt("uReservoirRowPitch", static_cast<int>(buffers.layout.reservoirBlockRowPitch));
            shader.SetInt("uReservoirArrayPitch", static_cast<int>(buffers.layout.reservoirArrayPitch));
            shader.SetInt("uBufferTemporalInput", static_cast<int>(buffers.temporalInput));
            shader.SetInt("uBufferTemporalOutput", static_cast<int>(buffers.temporalOutput));
            shader.SetInt("uBufferSpatialOutput", static_cast<int>(buffers.spatialOutput));
            shader.SetInt("uPermutationRandom", static_cast<int>(buffers.permutation));
            shader.SetFloat("uFireflyClamp", view.fireflyClamp);
            shader.SetFloat("uIndirectIntensity", view.indirectIntensity);
            shader.SetInt("uSample", static_cast<int>(view.samples));
            renderer.DispatchCompute(pass.pipeline, (width + 7) / 8, (height + 7) / 8, 1, barrier);
        }

        void EndFrame()
        {
            hasSurfaces = true;
            frame++;
            cameraPosition = view.cameraPosition;
            cameraForward = view.cameraForward;
            origin = view.renderOrigin;
            localLights = view.localLights;
            directionalLights = view.directionalLights;
            emitters = view.emitters;
        }
    };

    Reservoirs::Reservoirs() : m_Impl(std::make_unique<Impl>()) {}

    Reservoirs::~Reservoirs() = default;

    bool Reservoirs::IsBuilt() { return true; }

    bool Reservoirs::Wanted() { return cvDirect.Get() || cvIndirect.Get(); }

    uint64_t Reservoirs::SettingsKey()
    {
        const uint64_t passes = (cvDirect.Get() ? 1u : 0u) | (cvRayBias.Get() ? 2u : 0u) | (cvIndirect.Get() ? 4u : 0u);
        return passes | uint64_t(cvCandidates.Get()) << 8 | uint64_t(cvSpatialSamples.Get()) << 16 | uint64_t(cvHistory.Get()) << 24
            | uint64_t(cvRadius.Get() * 16.0f) << 32;
    }

    Reservoirs::Plan Reservoirs::Begin(Renderer& renderer, const View& view)
    {
        Impl& impl = *m_Impl;
        Plan plan;
        impl.pendingIndirect = false;
        const bool wantsDirect = cvDirect.Get(), wantsIndirect = cvIndirect.Get() && view.bounces >= 2;
        if ((!wantsDirect && !wantsIndirect) || view.width == 0 || view.height == 0)
        {
            impl.Forget();
            return plan;
        }

        if (!impl.loaded)
        {
            impl.loaded = true;
            const Filesystem::Path shaders = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/compute/rtxdi";
            impl.surfaces.Load(renderer, shaders / "restir_surfaces.slang", "RestirSurfaces");
            impl.directTemporal.Load(renderer, shaders / "restir_di_temporal.slang", "RestirDITemporal");
            impl.directSpatial.Load(renderer, shaders / "restir_di_spatial.slang", "RestirDISpatial");
            impl.indirectTemporal.Load(renderer, shaders / "restir_gi_temporal.slang", "RestirGITemporal");
            impl.indirectSpatial.Load(renderer, shaders / "restir_gi_spatial.slang", "RestirGISpatial");
        }
        const bool surfacesReady = impl.surfaces.Ready();
        const bool directTemporalReady = impl.directTemporal.Ready(), directSpatialReady = impl.directSpatial.Ready();
        const bool indirectTemporalReady = impl.indirectTemporal.Ready(), indirectSpatialReady = impl.indirectSpatial.Ready();
        const bool direct = wantsDirect && surfacesReady && directTemporalReady && directSpatialReady;
        const bool indirect = wantsIndirect && surfacesReady && indirectTemporalReady && indirectSpatialReady;
        if (!direct && !indirect)
        {
            impl.Forget();
            return plan;
        }

        if (impl.width != view.width || impl.height != view.height)
            impl.Resize(view.width, view.height);
        if (direct && !impl.direct)
            impl.CreateDirect();
        if (indirect && !impl.indirect)
            impl.CreateIndirect();

        // Reused only from the frame just before, of the same lights laid out the same way, and in the same world space
        impl.history = impl.hasSurfaces && view.historyValid && view.velocity != 0 && impl.origin == view.renderOrigin && impl.localLights == view.localLights
            && impl.directionalLights == view.directionalLights && impl.emitters == view.emitters;
        impl.view = view;

        RendererAPI& api = *renderer.GetRendererAPI();
        impl.surfaceBuffer->Bind(kSurfaceBinding);
        impl.offsetBuffer->Bind(kOffsetBinding);
        api.BindTextureUnit(kVelocityUnit, view.velocity);

        Impl::Buffers none{};
        impl.Run(renderer, impl.surfaces, "ReSTIR surfaces", none, impl.history, MemoryBarrierBit::ShaderStorage);

        if (direct)
        {
            impl.direct->SetFrameIndex(impl.frame);
            const RTXDI_DIBufferIndices indices = impl.direct->GetBufferIndices();
            const Impl::Buffers buffers{impl.direct->GetReservoirBufferParameters(), indices.temporalResamplingInputBufferIndex,
                indices.temporalResamplingOutputBufferIndex, indices.spatialResamplingOutputBufferIndex,
                impl.direct->GetTemporalResamplingParameters().uniformRandomNumber};
            impl.directReservoirs->Bind(kReservoirBinding);
            impl.directImage->BindImage(kDirectImage, TextureAccess::WriteOnly, 0);
            impl.Run(renderer, impl.directTemporal, "ReSTIR DI temporal", buffers, impl.history && impl.hasDirect, MemoryBarrierBit::ShaderStorage);
            impl.Run(renderer, impl.directSpatial, "ReSTIR DI spatial", buffers, impl.history && impl.hasDirect,
                MemoryBarrierBit::ShaderStorage | MemoryBarrierBit::ImageAccess);
            plan.direct = impl.directImage;
        }
        impl.hasDirect = direct;

        if (indirect)
        {
            impl.secondaryBuffer->Bind(kSecondaryBinding);
            impl.pendingIndirect = plan.indirect = true;
        }
        else
        {
            impl.hasIndirect = false;
            impl.EndFrame();
        }
        return plan;
    }

    void Reservoirs::Finish(Renderer& renderer)
    {
        Impl& impl = *m_Impl;
        if (!impl.pendingIndirect)
            return;
        impl.pendingIndirect = false;

        impl.indirect->SetFrameIndex(impl.frame);
        const RTXDI_GIBufferIndices indices = impl.indirect->GetBufferIndices();
        const Impl::Buffers buffers{impl.indirect->GetReservoirBufferParameters(), indices.temporalResamplingInputBufferIndex,
            indices.temporalResamplingOutputBufferIndex, indices.spatialResamplingOutputBufferIndex,
            impl.indirect->GetTemporalResamplingParameters().uniformRandomNumber};
        impl.indirectReservoirs->Bind(kGIReservoirBinding);
        const bool reuse = impl.history && impl.hasIndirect;
        impl.Run(renderer, impl.indirectTemporal, "ReSTIR GI temporal", buffers, reuse, MemoryBarrierBit::ShaderStorage);
        impl.Run(renderer, impl.indirectSpatial, "ReSTIR GI spatial", buffers, reuse,
            MemoryBarrierBit::ShaderStorage | MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
        impl.hasIndirect = true;
        impl.EndFrame();
    }

    void Reservoirs::Drop() { m_Impl->Forget(); }

    std::string Reservoirs::Report() const
    {
        const Impl& impl = *m_Impl;
        if (!Wanted())
            return "ReSTIR off";
        if (!impl.surfaceBuffer || !impl.hasSurfaces)
            return "ReSTIR : no frame yet";
        uint64_t bytes = impl.surfaceBuffer->GetSize();
        for (const std::shared_ptr<StorageBuffer>& buffer : {impl.directReservoirs, impl.secondaryBuffer, impl.indirectReservoirs})
            bytes += buffer ? buffer->GetSize() : 0;
        char text[160];
        std::snprintf(text, sizeof(text), "ReSTIR %s at %u x %u, %.0f MB of surfaces and reservoirs",
            impl.hasDirect ? (impl.hasIndirect ? "DI and GI" : "DI") : "GI", impl.width, impl.height, bytes / (1024.0 * 1024.0));
        return text;
    }

#else

    struct Reservoirs::Impl {};

    Reservoirs::Reservoirs() = default;

    Reservoirs::~Reservoirs() = default;

    bool Reservoirs::IsBuilt() { return false; }

    bool Reservoirs::Wanted() { return false; }

    uint64_t Reservoirs::SettingsKey() { return 0; }

    Reservoirs::Plan Reservoirs::Begin(Renderer&, const View&) { return {}; }

    void Reservoirs::Finish(Renderer&) {}

    void Reservoirs::Drop() {}

    std::string Reservoirs::Report() const { return {}; }

#endif

}
