#include "gi_registry.hpp"

#include "engine/renderer/features/gi/ssgi_manager.hpp"
#include "engine/renderer/features/lighting/probe_manager.hpp"
#include "engine/renderer/frontend/renderer.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"

namespace Shard::Engine::Rendering {

    namespace {

        GIVolumeParams VolumeSlot(ProbeManager& probes, int volumeIndex)
        {
            GIVolumeParams volume;
            std::shared_ptr<Texture2D> irradiance = probes.GetIrradianceAtlas(volumeIndex);
            std::shared_ptr<Texture2D> distance = probes.GetDistanceAtlas(volumeIndex);
            volume.irradianceHandle = irradiance ? irradiance->GetBindlessHandle() : 0;
            volume.distanceHandle = distance ? distance->GetBindlessHandle() : 0;
            volume.probeState = probes.GetProbeStateBuffer(volumeIndex);
            return volume;
        }

        // The ready volumes first, then padding slots that repeat the last ready one.
        void BindProbeVolumes(ProbeManager& probes, GIParams& params)
        {
            static_assert(kGIMaxVolumes == kMaxProbeVolumes, "GIParams and ProbeManager must agree on the volume count");

            if (!probes.IsReady())
                return;

            params.probes = true;

            int lastReady = -1;
            for (int i = 0; i < probes.GetActiveVolumeCount(); i++)
            {
                if (!probes.IsVolumeReady(i))
                    continue;

                GIVolumeParams& volume = params.volumes[size_t(params.volumeCount)];
                volume = VolumeSlot(probes, i);
                volume.full = true;
                volume.origin = probes.GetGridOrigin(i);
                volume.spacing = probes.GetGridSpacing(i);
                volume.probeCounts = glm::vec3(probes.GetProbeCounts(i));
                volume.tileSize = int(probes.GetTileSize(i));
                volume.atlasProbesPerRow = int(probes.GetAtlasProbesPerRow(i));
                volume.atlasSize = int(probes.GetAtlasSize(i));

                lastReady = i;
                params.volumeCount++;
            }

            for (int s = params.volumeCount; lastReady >= 0 && s < kGIMaxVolumes; s++)
            {
                params.volumes[size_t(s)] = VolumeSlot(probes, lastReady);
                params.volumes[size_t(s)].padding = true;
            }
        }

        // No indirect light from the world : the sky (IBL) and the ambient colour only.
        class OffProvider final : public GIProvider
        {
            public:
                const char* GetId() const override { return "off"; }
                const char* GetDisplayName() const override { return "Off"; }
                const char* GetShaderDefine() const override { return "SHARD_GI_MODEL_OFF"; }
                GIUsage GetUsage() const override { return GIUsage{false, false}; }
        };

        // Lightmaps on the static models, nothing dynamic. Frozen : a moved light or model does not change the lighting.
        class BakedProvider final : public GIProvider
        {
            public:
                const char* GetId() const override { return "baked"; }
                const char* GetDisplayName() const override { return "Baked lightmaps"; }
                const char* GetShaderDefine() const override { return "SHARD_GI_MODEL_BAKED"; }
                GICapabilities GetCapabilities() const override
                {
                    GICapabilities caps;
                    caps.usesBakedData = true;
                    return caps;
                }
                GIUsage GetUsage() const override { return GIUsage{true, false}; }
        };

        // Probe volumes (ProbeManager), with the lightmaps as the base layer on the models that have one. Where no volume exists the sky lights the surface :
        // this is also what the "auto" setting resolves to, which is the behaviour before the switchable GI.
        class DDGIProvider final : public GIProvider
        {
            public:
                const char* GetId() const override { return "ddgi"; }
                const char* GetDisplayName() const override { return "Probe volumes (DDGI)"; }
                const char* GetShaderDefine() const override { return "SHARD_GI_MODEL_DDGI"; }
                GICapabilities GetCapabilities() const override
                {
                    GICapabilities caps;
                    caps.needsRaytraceScene = true;
                    caps.usesBakedData = true;
                    caps.providesSpecular = true;
                    return caps;
                }
                GIUsage GetUsage() const override { return GIUsage{true, true}; }

                void Activate(Renderer& renderer) override { m_Probes = renderer.GetProbeManager(); }
                void Deactivate(Renderer&) override { m_Probes.reset(); }

                void Bind(const GIViewContext& view, GIParams& params) override
                {
                    GIProvider::Bind(view, params);

                    if (!view.studio && m_Probes)
                        BindProbeVolumes(*m_Probes, params);
                }

            private:

                std::shared_ptr<ProbeManager> m_Probes;
        };

        // Screen-space GI : the light of what the camera sees, from the depth, the normals and the previous frame's colour. What the screen knows nothing about (off screen, beyond the range)
        // is lit by the world's own GI, the lightmaps and the probe volumes, or by the sky when the "fallback" setting says so.
        class SSGIProvider final : public GIProvider
        {
            public:
                const char* GetId() const override { return "ssgi"; }
                const char* GetDisplayName() const override { return "Screen-space GI"; }
                const char* GetShaderDefine() const override { return "SHARD_GI_MODEL_SSGI"; }
                GICapabilities GetCapabilities() const override
                {
                    GICapabilities caps;
                    caps.needsDepthNormals = true;
                    caps.needsColorHistory = true;
                    return caps;
                }
                GIUsage GetUsage() const override
                {
                    const bool world = m_Settings.fallback == SSGIFallback::World;
                    return GIUsage{world, world};
                }

                void Activate(Renderer& renderer) override
                {
                    m_Probes = renderer.GetProbeManager();
                    m_Manager = renderer.GetSSGIManager();
                    if (m_Manager)
                    {
                        m_Manager->SetSettings(m_Settings);
                        m_Manager->SetActive(true);
                    }
                }

                void Deactivate(Renderer&) override
                {
                    if (m_Manager)
                        m_Manager->SetActive(false);
                    m_Manager.reset();
                    m_Probes.reset();
                }

                void InvalidateHistory() override
                {
                    if (m_Manager)
                        m_Manager->InvalidateHistory();
                }

                void Bind(const GIViewContext& view, GIParams& params) override
                {
                    GIProvider::Bind(view, params);

                    if (view.studio || !m_Manager || !m_Manager->HasResult())
                        return;

                    params.ssgi = true;
                    params.ssgiHandle = m_Manager->GetResultHandle();
                    params.ssgiSkyHandle = m_Manager->GetSkyHandle();
                    params.ssgiIntensity = m_Settings.intensity;

                    if (m_Settings.fallback == SSGIFallback::World && m_Probes)
                    {
                        params.ssgiWorldFallback = true;
                        BindProbeVolumes(*m_Probes, params);
                    }
                }

                nlohmann::json GetSettings() const override { return m_Settings.ToJson(); }

                void SetSettings(const nlohmann::json& settings) override
                {
                    m_Settings = SSGISettings::FromJson(settings);
                    if (m_Manager)
                        m_Manager->SetSettings(m_Settings);
                }

                std::vector<GISettingDesc> DescribeSettings() const override { return SSGISettings::Describe(); }

                GIStats GetStats() const override
                {
                    GIStats stats;
                    stats.vramBytes = m_Manager ? m_Manager->GetVramBytes() : 0;
                    return stats;
                }

            private:

                std::shared_ptr<SSGIManager> m_Manager;
                std::shared_ptr<ProbeManager> m_Probes;
                SSGISettings m_Settings;
        };

    }

    void RegisterBuiltinGIModels()
    {
        GIRegistry& registry = GIRegistry::Get();

        registry.RegisterModel("off", "Off : the sky and the ambient colour only, no indirect light from the world",
            []() { return std::make_unique<OffProvider>(); });

        registry.RegisterModel("baked", "Baked lightmaps on the static models, frozen",
            []() { return std::make_unique<BakedProvider>(); });

        registry.RegisterModel("ssgi", "Screen-space GI : the light of what the camera sees, the lightmaps and probes (or the sky) for the rest",
            []() { return std::make_unique<SSGIProvider>(); });

        registry.RegisterModel("ddgi", "Probe volumes (DDGI), the lightmaps as the base layer where a model has one",
            []() { return std::make_unique<DDGIProvider>(); });
    }

}
