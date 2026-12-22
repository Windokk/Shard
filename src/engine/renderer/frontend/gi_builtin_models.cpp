#include "engine/renderer/features/gi/gi_registry.hpp"

#include "engine/renderer/features/gi/rc_manager.hpp"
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

        // 3D radiance cascades : camera-centred cascades traced in the BVH, merged top-down, read as SH probes. No screen-space data. Where the cascades do not reach (and on the models that have a
        // lightmap) the world's own GI and the sky light the surface.
        class RCProvider final : public GIProvider
        {
            public:
                const char* GetId() const override { return "rc"; }
                const char* GetDisplayName() const override { return "Radiance cascades"; }
                const char* GetShaderDefine() const override { return "SHARD_GI_MODEL_RC"; }
                GICapabilities GetCapabilities() const override
                {
                    GICapabilities caps;
                    caps.needsRaytraceScene = true;
                    caps.usesBakedData = true;
                    caps.providesSpecular = true;
                    return caps;
                }
                GIUsage GetUsage() const override { return GIUsage{true, true}; }

                bool Supports(const GIRendererCaps& caps) const override { return !caps.headless && caps.bindlessTextures && caps.compute; }

                void Activate(Renderer& renderer) override
                {
                    m_Probes = renderer.GetProbeManager();
                    m_Manager = renderer.GetRCManager();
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

                    // Beyond the cascades the probe volumes of the world, where there are any, light the surface
                    if (m_Probes)
                        BindProbeVolumes(*m_Probes, params);

                    const RCReadParams read = m_Manager->GetReadParams();
                    if (read.shHandle == 0 || read.distHandle == 0)
                        return;

                    params.rc = true;
                    params.rcSHHandle = read.shHandle;
                    params.rcDistHandle = read.distHandle;
                    params.rcGrid = read.grid;
                    params.rcTile = read.tile;
                    params.rcSpacing = read.spacing;
                    params.rcBase = read.base;
                    params.rcIntensity = m_Settings.intensity;
                    params.rcDebug = int(m_Settings.debug);
                }

                nlohmann::json GetSettings() const override { return m_Settings.ToJson(); }

                void SetSettings(const nlohmann::json& settings) override
                {
                    m_Settings = RCSettings::FromJson(settings);
                    if (m_Manager)
                        m_Manager->SetSettings(m_Settings);
                }

                std::vector<GISettingDesc> DescribeSettings() const override { return RCSettings::Describe(); }

                GIStats GetStats() const override
                {
                    GIStats stats;
                    stats.vramBytes = m_Manager ? m_Manager->GetVramBytes() : 0;
                    return stats;
                }

            private:

                std::shared_ptr<RCManager> m_Manager;
                std::shared_ptr<ProbeManager> m_Probes;
                RCSettings m_Settings;
        };

    }

    void RegisterBuiltinGIModels()
    {
        GIRegistry& registry = GIRegistry::Get();

        registry.RegisterModel("off", "Off : the sky and the ambient colour only, no indirect light from the world",
            []() { return std::make_unique<OffProvider>(); });

        registry.RegisterModel("baked", "Baked lightmaps on the static models, frozen",
            []() { return std::make_unique<BakedProvider>(); });

        registry.RegisterModel("rc", "Radiance cascades : camera-centred 3D cascades traced in the scene, no screen-space limit",
            []() { return std::make_unique<RCProvider>(); });

        registry.RegisterModel("ddgi", "Probe volumes (DDGI), the lightmaps as the base layer where a model has one",
            []() { return std::make_unique<DDGIProvider>(); });
    }

}
