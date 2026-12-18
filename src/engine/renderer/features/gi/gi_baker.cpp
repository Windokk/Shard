#include "gi_baker.hpp"

#include "engine/renderer/features/lighting/lightmap_manager.hpp"
#include "engine/renderer/features/lighting/probe_manager.hpp"

namespace Shard::Engine::Rendering {

    namespace {

        class LightmapBaker final : public IGIBaker
        {
            public:

                explicit LightmapBaker(std::shared_ptr<LightmapManager> manager) : m_Manager(std::move(manager)) {}

                GIBakeKind Kind() const override { return GIBakeKind::Lightmaps; }

                GIBakeStatus GetStatus() const override
                {
                    GIBakeStatus status;
                    status.baking = m_Manager->IsBaking();
                    status.progress = m_Manager->GetBakeProgress();
                    status.phase = m_Manager->GetBakePhase();
                    status.lastSucceeded = m_Manager->DidLastBakeSucceed();
                    return status;
                }

                bool Begin(const RenderSnapshot& scene, const GIBakeRequest& request) override
                {
                    return m_Manager->BeginBake(scene, request.lightmapSettings, request.file);
                }

                void Cancel() override { m_Manager->CancelBake(); }

                bool IsBaked(uint64_t) const override { return m_Manager->HasPages(); }

                void ProvideBakedData(const std::string& path, std::shared_ptr<const void> data) override
                {
                    m_Manager->ProvideData(path, std::static_pointer_cast<const LightmapData>(data));
                }

            private:

                std::shared_ptr<LightmapManager> m_Manager;
        };

        class ProbeBaker final : public IGIBaker
        {
            public:

                explicit ProbeBaker(std::shared_ptr<ProbeManager> manager) : m_Manager(std::move(manager)) {}

                GIBakeKind Kind() const override { return GIBakeKind::Probes; }

                GIBakeStatus GetStatus() const override
                {
                    GIBakeStatus status;
                    status.baking = m_Manager->IsBaking();
                    status.progress = m_Manager->GetBakeProgress();
                    status.phase = m_Manager->GetBakePhase();
                    status.lastSucceeded = m_Manager->DidLastBakeSucceed();
                    status.preparing = m_Manager->IsSceneBuilding();
                    status.preparationProgress = m_Manager->GetSceneBuildProgress();
                    status.preparationPhase = m_Manager->GetSceneBuildPhase();
                    status.bakingKey = m_Manager->GetBakingKey();
                    return status;
                }

                bool Begin(const RenderSnapshot& scene, const GIBakeRequest& request) override
                {
                    return m_Manager->BeginBake(request.key, scene, request.file);
                }

                void Cancel() override { m_Manager->CancelBake(); }

                bool IsBaked(uint64_t key) const override { return m_Manager->IsVolumeBaked(key); }

                void ProvideBakedData(const std::string& path, std::shared_ptr<const void> data) override
                {
                    m_Manager->ProvideBakedData(path, std::static_pointer_cast<const ProbeBakeData>(data));
                }

            private:

                std::shared_ptr<ProbeManager> m_Manager;
        };

    }

    std::unique_ptr<IGIBaker> MakeLightmapBaker(std::shared_ptr<LightmapManager> manager)
    {
        return manager ? std::make_unique<LightmapBaker>(std::move(manager)) : nullptr;
    }

    std::unique_ptr<IGIBaker> MakeProbeBaker(std::shared_ptr<ProbeManager> manager)
    {
        return manager ? std::make_unique<ProbeBaker>(std::move(manager)) : nullptr;
    }

}
