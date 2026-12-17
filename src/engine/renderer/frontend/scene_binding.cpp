#include "renderer.hpp"
#include "engine/renderer/rhi/material/material.hpp"

#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"
#include "engine/renderer/rhi/resources/texture/cubemap/envmap.hpp"
#include "engine/renderer/features/lighting/light_manager.hpp"
#include "engine/renderer/features/lighting/shadow_manager.hpp"
#include "engine/renderer/features/lighting/probe_manager.hpp"
#include "engine/renderer/features/lighting/ssao_manager.hpp"
#include "engine/renderer/features/lighting/ssr_manager.hpp"
#include "engine/renderer/features/lighting/light_culling_manager.hpp"
#include "engine/renderer/features/lighting/transmission_manager.hpp"

#include <algorithm>

namespace Shard::Engine::Rendering{

    namespace {
        constexpr size_t kMaxReflectionProbes = 4;
    }

    void Renderer::BindWorldState(RendererAPI& api, std::shared_ptr<Shader> shader, glm::mat4 modelMatrix, int objectID, bool applyPassGlobals)
    {
        shader->SetMat4("model", modelMatrix);
        shader->SetInt("objID", objectID);

        shader->SetVec3("emissive", glm::vec3(0.0f));
        shader->SetBool("masked", false);
        shader->SetFloat("opacity", 1.0f);
        shader->SetFloat("alphaCutoff", 0.5f);
        shader->SetFloat("normalStrength", 1.0f);
        shader->SetFloat("metallic", 0.0f);
        shader->SetFloat("roughness", 1.0f);
        shader->SetBool("useEnvReflections", true);
        shader->SetFloat("clearcoat", 0.0f);
        shader->SetFloat("clearcoatRoughness", 0.1f);
        shader->SetFloat("translucency", 0.0f);
        shader->SetFloat("instanceVariation", 0.0f);
        shader->SetFloat("foliageNormal", 0.0f);
        shader->SetFloat("foliageGradient", 0.0f);
        shader->SetFloat("foliageRootShade", 0.0f);
        shader->SetFloat("foliageGroundBlend", 0.0f);
        shader->SetFloat("transmission", 0.0f);
        shader->SetFloat("ior", 1.5f);
        shader->SetFloat("thickness", 0.0f);
        shader->SetVec3("attenuationColor", glm::vec3(1.0f));
        shader->SetFloat("attenuationDistance", 0.0f);

        shader->SetUVec2("transmissionHandle", static_cast<uint32_t>(m_TransmissionHandle & 0xFFFFFFFFu), static_cast<uint32_t>(m_TransmissionHandle >> 32));
        if (m_TransmissionHandle != 0)
        {
            RenderView view;
            GetCurrentView(view);
            shader->SetMat4("transmissionViewProjection", view.projection * view.view);
            shader->SetFloat("transmissionMaxLod", m_TransmissionManager->GetMaxLod());
        }

        {
            RenderView view;
            const bool studioView = GetCurrentView(view) && view.lighting == ViewLighting::Studio;
            const DebugViewState& dv = api.GetDebugView();
            shader->SetInt("viewMode", studioView ? 0 : static_cast<int>(dv.mode));
            shader->SetBool("showLighting", studioView || dv.showLighting);
            shader->SetBool("showShadows", studioView || dv.showShadows);
            // Stores the excluded terms, so a shader nobody sets it for (0) draws them all.
            shader->SetInt("excludedLightingTerms", studioView ? 0 : static_cast<int>(LightingTermsAll & ~dv.lightingTerms));
        }

        if (m_ShadowManager)
        {
            const Projects::ShadowSettings& shadows = m_ShadowManager->GetSettings();
            shader->SetBool("shadowsEnabled", shadows.enabled);
            shader->SetFloat("shadowDistance", shadows.distance);
            shader->SetInt("dirShadowFilterRadius", int(shadows.directionalFilterRadius));
            shader->SetFloat("dirShadowFilterSpread", shadows.directionalFilterSpread);
            shader->SetFloat("dirShadowNormalBias", shadows.directionalNormalBias);
            shader->SetFloat("dirShadowDepthBias", shadows.directionalDepthBias);
            shader->SetFloat("dirShadowSlopeBias", shadows.directionalSlopeBias);
            shader->SetInt("dirCascadeCount", int(shadows.CascadeCount()));
            for (uint32_t c = 0; c < shadows.CascadeCount(); ++c)
                shader->SetVec3("dirCascadeColors[" + std::to_string(c) + "]", shadows.cascadeColors[c]);
            shader->SetInt("spotShadowFilterRadius", int(shadows.spotFilterRadius));
            shader->SetFloat("spotShadowFilterSpread", shadows.spotFilterSpread);
            shader->SetFloat("spotShadowDepthBias", shadows.spotDepthBias);
            shader->SetFloat("spotShadowMinDepthBias", shadows.spotMinDepthBias);
            shader->SetInt("pointShadowFilterSamples", int(shadows.pointFilterSamples));
            shader->SetFloat("pointShadowFilterRadius", shadows.pointFilterRadius);
            shader->SetFloat("pointShadowDepthBias", shadows.pointDepthBias);
        }

        const EnvironmentProxy& environment = GetSnapshot().environment;

        RenderView currentView;
        GetCurrentView(currentView);
        const bool studio = currentView.lighting == ViewLighting::Studio;

        // Studio views draw straight into an 8-bit target, so the shader maps the light itself.
        shader->SetBool("outputDisplayColors", studio);

        if (studio)
        {
            shader->SetVec3("ambientColor", glm::vec3(currentView.studioAmbient));
            shader->SetBool("ssaoEnabled", false);
        }
        else
        {
            shader->SetVec3("ambientColor", environment.ambientColor);

            shader->SetBool("ssaoEnabled", environment.ssaoEnabled);
            shader->SetFloat("ssaoIntensity", environment.ssaoIntensity);
        }

        shader->SetInt("noiseFrame", studio ? 0 : GetNoiseFrame());
        shader->SetVec3("contactDirection", studio || !GetSSAOManager() ? glm::vec3(0.0f) : GetSSAOManager()->GetContactDirection());

        if (!applyPassGlobals)
            return;

        std::shared_ptr<EnvironmentMap> envMap;
        if (studio)
            envMap = currentView.studioEnvironment;
        else
            envMap = environment.skybox;

        if(envMap){
            const auto& samplers = shader->GetActiveSamplersMap();

            auto bindIfUsed = [&](const char* name, const auto& texture)
            {
                auto sampler = samplers.find(name);
                if (sampler != samplers.end())
                    api.BindTextureUnit(sampler->second.binding, texture->GetHandle());
            };

            bindIfUsed("ibl_irradianceMap", envMap->GetIrradiance());
            bindIfUsed("ibl_prefilteredEnvMap", envMap->GetPrefilter());
        }

        shader->SetFloat("skyIntensity", studio ? 1.0f : environment.skyIntensity);

        std::shared_ptr<EnvironmentMap> lutSource = envMap;
        for (const ReflectionProbeProxy& probe : GetSnapshot().reflectionProbes)
            if (!lutSource)
                lutSource = probe.environment;
        const uint64_t lutHandle = lutSource && lutSource->GetBRDFLUT() ? lutSource->GetBRDFLUT()->GetBindlessHandle() : 0;
        shader->SetUVec2("brdfLutHandle", static_cast<uint32_t>(lutHandle & 0xFFFFFFFFu), static_cast<uint32_t>(lutHandle >> 32));

        auto probeManager = GetProbeManager();
        bool ddgiReady = !studio && probeManager && probeManager->IsReady();
        shader->SetBool("ddgi_enabled", ddgiReady);

        if (ddgiReady)
        {
            int volumeCount = 0;
            int lastReady = -1;

            // Atlases are bindless handles (low and high 32 bits), lit.frag has no sampler unit for them.
            auto setHandle = [&](const std::string& name, const std::shared_ptr<Texture2D>& atlas)
            {
                const uint64_t handle = atlas ? atlas->GetBindlessHandle() : 0;
                shader->SetUVec2(name, static_cast<uint32_t>(handle & 0xFFFFFFFFu), static_cast<uint32_t>(handle >> 32));
            };

            for (int i = 0; i < probeManager->GetActiveVolumeCount(); i++)
            {
                if (!probeManager->IsVolumeReady(i))
                    continue;

                std::string idx = "[" + std::to_string(volumeCount) + "]";

                setHandle("ddgi_irradianceAtlasHandle" + idx, probeManager->GetIrradianceAtlas(i));
                setHandle("ddgi_distanceAtlasHandle" + idx, probeManager->GetDistanceAtlas(i));

                auto probeStateBuffer = probeManager->GetProbeStateBuffer(i);
                if (probeStateBuffer)
                    probeStateBuffer->Bind(14 + volumeCount);

                shader->SetVec3("ddgi_gridOrigin" + idx, probeManager->GetGridOrigin(i));
                shader->SetVec3("ddgi_gridSpacing" + idx, probeManager->GetGridSpacing(i));
                glm::ivec3 counts = probeManager->GetProbeCounts(i);
                shader->SetVec3("ddgi_probeCounts" + idx, glm::vec3(counts));
                shader->SetInt("ddgi_tileSize" + idx, (int)probeManager->GetTileSize(i));
                shader->SetInt("ddgi_atlasProbesPerRow" + idx, (int)probeManager->GetAtlasProbesPerRow(i));
                shader->SetInt("ddgi_atlasSize" + idx, (int)probeManager->GetAtlasSize(i));

                lastReady = i;
                volumeCount++;
            }

            for (int s = volumeCount; lastReady >= 0 && s < kMaxProbeVolumes; s++)
            {
                std::string idx = "[" + std::to_string(s) + "]";

                setHandle("ddgi_irradianceAtlasHandle" + idx, probeManager->GetIrradianceAtlas(lastReady));
                setHandle("ddgi_distanceAtlasHandle" + idx, probeManager->GetDistanceAtlas(lastReady));

                auto padStateBuffer = probeManager->GetProbeStateBuffer(lastReady);
                if (padStateBuffer)
                    padStateBuffer->Bind(14 + s);
            }

            shader->SetInt("ddgi_volumeCount", volumeCount);
        }

        {
            struct Candidate { const ReflectionProbeProxy* probe; float distance; float volume; };
            std::vector<Candidate> candidates;

            if (!studio)
            {
                for (const ReflectionProbeProxy& probe : GetSnapshot().reflectionProbes)
                {
                    if (!probe.volume.active || !probe.environment || !probe.environment->GetPrefilter())
                        continue;

                    const glm::vec3 outside = glm::max(glm::abs(currentView.position - probe.volume.center) - probe.volume.halfExtent, glm::vec3(0.0f));
                    const float volume = probe.volume.halfExtent.x * probe.volume.halfExtent.y * probe.volume.halfExtent.z;
                    candidates.push_back({&probe, glm::length(outside), volume});
                }
            }

            std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
                return a.distance != b.distance ? a.distance < b.distance : a.volume < b.volume;
            });
            candidates.resize(std::min<size_t>(candidates.size(), kMaxReflectionProbes));
            std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return a.volume < b.volume; });

            shader->SetInt("rp_count", static_cast<int>(candidates.size()));

            const auto& samplers = shader->GetActiveSamplersMap();
            for (size_t i = 0; i < candidates.size(); i++)
            {
                const ReflectionProbeProxy& probe = *candidates[i].probe;
                const std::string idx = "[" + std::to_string(i) + "]";

                auto sampler = samplers.find("rp_prefilter" + std::to_string(i));
                if (sampler != samplers.end())
                    api.BindTextureUnit(sampler->second.binding, probe.environment->GetPrefilter()->GetHandle());

                shader->SetVec3("rp_center" + idx, probe.volume.center);
                shader->SetVec3("rp_halfExtent" + idx, probe.volume.halfExtent);
                shader->SetInt("rp_shape" + idx, (int)probe.shape);
                shader->SetVec3("rp_params" + idx, glm::vec3(probe.intensity, probe.blendDistance, probe.boxProjection ? 1.0f : 0.0f));
            }
        }

        shader->SetInt("lightNB", studio ? currentView.studioLightCount : GetLightManager()->GetLightsCount());
        shader->SetVec3("camPos", currentView.position);
        auto lightCullingManager = GetLightCullingManager();
        if (studio)
        {
            shader->SetUVec2("clusterGridSizeXY", 1, 1);
            shader->SetFloat("clusterScaleZ", 0.0f);
            shader->SetFloat("clusterBiasZ", 0.0f);
        }
        else if (lightCullingManager)
        {
            shader->SetUVec2("clusterGridSizeXY", lightCullingManager->GetGridSizeX(), lightCullingManager->GetGridSizeY());
            shader->SetFloat("clusterScaleZ", lightCullingManager->GetClusterScaleZ());
            shader->SetFloat("clusterBiasZ", lightCullingManager->GetClusterBiasZ());
        }
    }

    void Renderer::BindMaterialScene(std::shared_ptr<Material> material, const std::shared_ptr<Shader>& shader)
    {
        if(material->GetRecieveShadows())
            GetShadowManager()->BindShadowMaps(material);
        // on the shader of the draw : the material's own, or one of its variants (skinned, instanced, tiled)
        GetSSAOManager()->BindSSAOTexture(shader);

        bool screenSpaceView = true;
        if (HasViewOverride())
        {
            RenderView currentView;
            if (GetCurrentView(currentView))
                screenSpaceView = currentView.lighting != ViewLighting::Studio;
        }
        GetSSRManager()->BindSSR(shader, screenSpaceView);
    }
}
