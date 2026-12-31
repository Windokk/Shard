#pragma once

#include <atomic>
#include <memory>
#include <vector>
#include <cstdint>
#include <functional>
#include <future>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include <glm/glm.hpp>

#include "engine/assets/vfs/filesystem.hpp"
#include "engine/renderer/features/lighting/light_manager.hpp"
#include "engine/renderer/features/lighting/probe_bake.hpp"
#include "engine/renderer/features/raytracing/bvh.hpp"
#include "engine/renderer/features/raytracing/raytrace_scene.hpp"
#include "engine/renderer/rhi/render_snapshot.hpp"

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class StorageBuffer;
    class Texture2D;
    class Cubemap;
    class ComputeShader;
    class ComputePipeline;
    class RTXGIPrograms;
    class RTXGIVolume;

    struct GPUProbe
    {
        glm::vec4 position = glm::vec4(0.0f);
    };

    // Fixed cap so lit.frag can declare fixed-size arrays. Must match MAX_PROBE_VOLUMES in lit.frag.
    constexpr int kMaxProbeVolumes = 2;

    // Must match MAX_TILE_TEXELS in probe_irradiance_convolve.comp (16x16 octahedral tile in shared memory).
    constexpr int kMaxRaysPerProbe = 256;

    constexpr int kMaxProbeUpdateStride = 8;

    // Base hysteresis. 0.97 settles in ~33 frames with a ~12% noise floor. Kept low because bounces feed back across frames and lag multiplies per hop.
    constexpr float kBaseTemporalHysteresis = 0.97f;

    constexpr int kBakeConvergenceIterations = 256;
    constexpr int kBakeAveragingIterations = 256;
    constexpr float kBakeConvergenceHysteresis = 0.95f;

    constexpr uint32_t kBakeRaysPerFrame = 1u << 20;
    constexpr int kBakeMaxIterationsPerFrame = 16;

    // Whether two sets of models (their keys, sorted) hold the same ones, those in `moving` left aside : a model that comes or goes changes the world's content, one that passes from the
    // static BVH to the moving models' does not.
    bool SameSceneContent(const std::vector<uint64_t>& a, const std::vector<uint64_t>& b, const std::unordered_set<uint64_t>& moving);

    // DDGI-like diffuse GI.
    // Per probe: rays against a persistent BVH, octahedral irradiance atlas plus a distance atlas for the Chebyshev visibility test (DDGI_VisibilityWeight). Bounces feed back across frames via the published atlas. Volumes can be baked.
    class ProbeManager
    {
        public:
            ProbeManager();
            ~ProbeManager();

            void RebuildScene(const RenderSnapshot& scene, bool keepOldScene = false);

            void Sync(const RenderSnapshot& scene);

            bool IsVolumeBaked(uint64_t key) const;

            bool BeginBake(uint64_t key, const RenderSnapshot& scene, const Filesystem::Path& file);

            std::function<void(uint64_t, const Filesystem::Path&)> onBakeFinished;

            std::function<void(const std::string&)> requestBakedData;
            void ProvideBakedData(const std::string& path, std::shared_ptr<const ProbeBakeData> data);

            std::function<void(const std::string&)> releaseBakedData;

            void CancelBake();

            bool IsBaking() const { std::lock_guard<std::mutex> lock(m_StatusMutex); return m_Status.baking; }
            uint64_t GetBakingKey() const { std::lock_guard<std::mutex> lock(m_StatusMutex); return m_Status.baking ? m_Status.bakingKey : 0; }

            float GetBakeProgress() const;
            const char* GetBakePhase() const;

            bool DidLastBakeSucceed() const { std::lock_guard<std::mutex> lock(m_StatusMutex); return m_Status.lastBakeSucceeded; }

            void Update();

            // Off : the live volumes are not traced (the GI model does not read probes), the scene build, the baked data and the bakes go on. A running bake traces anyway.
            void SetLiveTracing(bool enabled) { m_LiveTracing = enabled; }

            // On : the live volumes are updated by the NVIDIA RTXGI SDK (the "rtxgi" GI model, Vulkan) instead of the engine's passes. Baked volumes and bakes stay the engine's.
            // Where it cannot run (built without SHARD_RTXGI, another backend) the engine's passes go on.
            void SetRTXGI(bool enabled) { m_UseRTXGI = enabled; }

            void PublishStatus();

            void WaitForSceneBuilds();

            bool HasActiveVolume() const { return !m_Volumes.empty(); }
            int GetActiveVolumeCount() const { return (int)m_Volumes.size(); }

            bool IsSceneBuilding() const { return m_SceneBuilding.load(std::memory_order_relaxed); }
            float GetSceneBuildProgress() const { return m_SceneBuildProgress.load(std::memory_order_relaxed); }
            const char* GetSceneBuildPhase() const { return m_SceneBuildPhase.load(std::memory_order_relaxed); }

            bool IsReady() const;

            // Another consumer of the BVH (the radiance cascades) asks for the scene to be built even when no probe volume needs it. It is built once per request ; `signature` changes
            // (a model added or removed) when the world's geometry did, and the scene is built again.
            // staticExcluded : the models left out of the static BVH because they move (UpdateDynamicScene traces them from a second one).
            void SetSceneRequested(bool requested, uint64_t signature = 0, std::unordered_set<uint64_t> staticExcluded = {});
            bool IsSceneBuilt() const { return m_SceneBuilt; }

            // Called every frame by a consumer of the BVH, with the keys of the models that move : they are rebuilt into a small BVH of their own, on a worker, each time one of them moves,
            // and appended to the static one (the same buffers, so every trace sees them). Instance batches are not supported.
            void UpdateDynamicScene(const RenderSnapshot& scene, const std::unordered_set<uint64_t>& dynamicKeys);

            struct SceneBuffers
            {
                std::shared_ptr<StorageBuffer> bvh, positions, attribs, materials;
                uint64_t revision = 0;      // GetSceneRevision
                uint64_t contentRevision = 0;   // only goes up when models come or go (SameSceneContent), not when they move

                // For the hardware ray tracing (RaytracingScene) : the static triangles come first in `positions`, those of the moving models after
                uint32_t staticTriangles = 0, dynamicTriangles = 0;
                uint64_t staticRevision = 0;    // goes up when the static ones change
                bool needsCandidates = false;   // alpha tested or see-through materials : a hit is only one once its material says so
            };
            SceneBuffers GetSceneBuffers() const
            {
                return SceneBuffers{m_BVHBuffer, m_PosBuffer, m_AttribBuffer, m_MatBuffer, m_SceneRevision, m_ContentRevision,
                                    m_StaticTris, m_LastDynTris, m_StaticRevision, m_StaticNeedsCandidates || (m_LastDynTris > 0 && m_DynNeedsCandidates)};
            }
            // Goes up each time the geometry in those buffers changes : a consumer that caches what it traced looks again
            uint64_t GetSceneRevision() const { return m_SceneRevision; }

            bool IsVolumeReady(int index) const;
            std::shared_ptr<Texture2D> GetIrradianceAtlas(int index) const;
            std::shared_ptr<Texture2D> GetDistanceAtlas(int index) const;
            std::shared_ptr<StorageBuffer> GetProbeStateBuffer(int index) const;
            glm::vec3 GetGridOrigin(int index) const;
            glm::vec3 GetGridSpacing(int index) const;
            glm::ivec3 GetProbeCounts(int index) const;
            uint32_t GetTileSize(int index) const;
            uint32_t GetAtlasProbesPerRow(int index) const;
            uint32_t GetAtlasSize(int index) const;

        private:
            struct VolumeSlot
            {
                uint64_t key = 0;
                ProbeVolumeProxy params;

                std::shared_ptr<StorageBuffer> probeBuffer;
                uint32_t probeCount = 0;

                // Per-probe vec4 at SSBO 14. w: classification (0 inactive, 1 active). xyz: relocation offset. Initialised to (0,0,0,1).
                std::shared_ptr<StorageBuffer> probeStateBuffer;

                // rayAtlas is scratch. irradianceAtlas is this frame's raw result. publishedAtlas is blended over time and is what lit.frag samples and the next trace reads as bounce.
                std::shared_ptr<Texture2D> rayAtlas;
                std::shared_ptr<Texture2D> irradianceAtlas;
                std::shared_ptr<Texture2D> publishedAtlas;

                std::shared_ptr<Texture2D> rayDistAtlas;
                std::shared_ptr<Texture2D> distanceAtlas;
                std::shared_ptr<Texture2D> publishedDistanceAtlas;

                uint32_t tileSize = 0;
                uint32_t atlasProbesPerRow = 0;
                uint32_t atlasSize = 0;

                uint32_t frameIndex = 0;

                bool baked = false;

                glm::vec3 bakedOrigin = glm::vec3(0.0f);
                glm::vec3 bakedSpacing = glm::vec3(1.0f);

                std::shared_ptr<RTXGIVolume> rtxgi;     // while RTXGI updates this volume : the atlases and states it reads from are these
            };

            struct BakeStep
            {
                float hysteresis = 0.0f;
                bool averaging = false;
            };

            struct BakeJob
            {
                bool active = false;
                uint64_t key = 0;
                Filesystem::Path file;
                int iteration = 0;
            };

            void EnsureShaders();
            void UploadScene(const Raytracing::RaytraceScene& scene);
            uint64_t m_SceneRevision = 0;
            // The models of the scene in the buffers and of the one being built (sorted keys, moving ones included), and the ones that build leaves out
            std::vector<uint64_t> m_ContentKeys, m_PendingContentKeys;
            std::unordered_set<uint64_t> m_PendingContentMoving;
            uint64_t m_ContentRevision = 0;
            // Writes the moving models after the static BVH : the top node (0) becomes the parent of the static root (moved to the end) and of the root of the moving models' own BVH
            void ApplyDynamicScene();

            VolumeSlot* FindSlot(uint64_t key);
            const VolumeSlot* FindSlot(uint64_t key) const;

            bool AddActiveVolume(const ProbeVolumeProxy& proxy, const std::shared_ptr<const ProbeBakeData>& baked = nullptr);
            void RemoveActiveVolume(uint64_t key);
            void RebuildGrid(uint64_t key);
            const VolumeSlot* FindSlot(int index) const;

            void RebuildGrid(VolumeSlot& slot);

            void ApplyBake(VolumeSlot& slot, const ProbeBakeData& baked);

            void MarkBaked(VolumeSlot& slot, const glm::vec3& origin, const glm::vec3& spacing);

            static bool IsSlotReady(const VolumeSlot& slot, bool sceneBuilt);

            void UpdateVolume(VolumeSlot& slot, IRenderContext* renderer, const BakeStep* bake = nullptr);
            // False : RTXGI is off or cannot run, the caller updates the volume itself
            bool UpdateRTXGI(VolumeSlot& slot, IRenderContext* renderer);
            // The RTXGI volume whose outputs stand for the slot's, or nullptr
            const RTXGIVolume* LiveRTXGI(const VolumeSlot& slot) const;

            bool m_UseRTXGI = false;
            bool m_RTXGIFailed = false;
            std::shared_ptr<RTXGIPrograms> m_RTXGIPrograms;

            void StepBake(IRenderContext* renderer);
            void FinishBake(VolumeSlot& slot);
            void EndBake(bool succeeded);

            std::vector<VolumeSlot> m_Volumes;
            bool m_LiveTracing = true;

            BakeJob m_Bake;
            bool m_LastBakeSucceeded = false;

            struct Status {
                bool baking = false;
                uint64_t bakingKey = 0;
                float bakeProgress = 0.0f;
                const char* bakePhase = "";
                bool lastBakeSucceeded = false;
                std::vector<uint64_t> bakedKeys;
            };
            Status m_Status;
            mutable std::mutex m_StatusMutex;
            float GetBakeProgressNow() const;
            const char* GetBakePhaseNow() const;

            std::mutex m_BakedInboxMutex;
            std::unordered_map<std::string, std::shared_ptr<const ProbeBakeData>> m_BakedInbox;
            std::unordered_set<std::string> m_BakedRequested;

            bool m_SceneBuilt = false;
            bool m_SceneRequested = false;
            bool m_SceneRequestServed = false;
            uint64_t m_SceneRequestSignature = 0;
            std::unordered_set<uint64_t> m_StaticExcluded;

            // The moving models' BVH, appended to the static one in the same buffers
            Raytracing::BVHNode m_StaticRoot{};
            uint32_t m_StaticNodes = 0, m_StaticTris = 0, m_StaticMats = 0;
            uint32_t m_NodeCapacity = 0, m_TriCapacity = 0, m_MatCapacity = 0;     // elements of the buffers
            uint32_t m_DynTriReserve = 16384, m_DynMatReserve = 64;
            Raytracing::RaytraceScene m_DynScene;      // material ids relative to its own list
            bool m_HaveDynScene = false;
            uint32_t m_LastDynTris = 0;
            uint64_t m_StaticRevision = 0;
            bool m_StaticNeedsCandidates = false, m_DynNeedsCandidates = false;
            std::future<Raytracing::RaytraceScene> m_PendingDynBuild;
            uint64_t m_DynBuildHash = 0, m_DynSubmittedHash = 0;
            std::shared_ptr<StorageBuffer> m_BVHBuffer;
            std::shared_ptr<StorageBuffer> m_PosBuffer;
            std::shared_ptr<StorageBuffer> m_AttribBuffer;
            std::shared_ptr<StorageBuffer> m_MatBuffer;

            std::future<Raytracing::RaytraceScene> m_PendingSceneBuild;
            std::atomic<uint64_t> m_SceneBuildGeneration{ 0 };
            uint64_t m_PendingSceneBuildGeneration = 0;
            std::vector<std::future<Raytracing::RaytraceScene>> m_AbandonedSceneBuilds;

            std::atomic<bool> m_SceneBuilding{ false };
            std::atomic<float> m_SceneBuildProgress{ 0.0f };
            std::atomic<const char*> m_SceneBuildPhase{ "" };

            std::shared_ptr<StorageBuffer> m_LightBuffer;
            std::vector<LightData> m_FlatLights;

            // Same cubemap lit.frag samples as ibl_irradianceMap. Re-read every frame so a skybox swap can't leave it dangling.
            std::shared_ptr<Cubemap> m_SkyRadiance;
            float m_SkyIntensity = 1.0f;

            std::shared_ptr<ComputeShader> m_TraceShader;
            std::shared_ptr<ComputePipeline> m_TracePipeline;
            std::shared_ptr<ComputeShader> m_ConvolveShader;
            std::shared_ptr<ComputePipeline> m_ConvolvePipeline;
            std::shared_ptr<ComputeShader> m_BorderFixupShader;
            std::shared_ptr<ComputePipeline> m_BorderFixupPipeline;
            std::shared_ptr<ComputeShader> m_ClassifyShader;
            std::shared_ptr<ComputePipeline> m_ClassifyPipeline;
            std::shared_ptr<ComputeShader> m_RelocateShader;
            std::shared_ptr<ComputePipeline> m_RelocatePipeline;
            std::shared_ptr<ComputeShader> m_TemporalBlendShader;
            std::shared_ptr<ComputePipeline> m_TemporalBlendPipeline;
            // Separate shader, the rgba16f image format of the other one can't bind an RG16F atlas.
            std::shared_ptr<ComputeShader> m_DistanceTemporalBlendShader;
            std::shared_ptr<ComputePipeline> m_DistanceTemporalBlendPipeline;

            std::mt19937 m_RayRNG;
    };
}
