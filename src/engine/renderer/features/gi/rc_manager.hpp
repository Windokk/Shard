#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "engine/renderer/features/lighting/light_manager.hpp"

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class ProbeManager;
    class StorageBuffer;
    class Texture2D;
    class Cubemap;
    class ComputeShader;
    class ComputePipeline;
    struct GISettingDesc;

    enum class RCQuality { Low, Medium, High, Ultra };

    // What the surface shader shows of the cascades (the "debug" setting) : the lit result, or one of the intermediate quantities.
    enum class RCDebug { Off, Irradiance, Confidence, Weight };

    // The "rc" model's settings (GIProvider::GetSettings / SetSettings, stored as settings.gi.settings of the world).
    struct RCSettings
    {
        RCQuality quality = RCQuality::Medium;
        int cascades = 4;                // wanted : the grid of the quality caps it
        float spacing = 0.0f;            // metres between two probes of cascade 0 ; 0 : automatic, the cube is 16 m wide whatever the quality (the quality buys density)
        int directions = 4;              // texels per side of cascade 0's direction tile ; doubles on each cascade
        float firstInterval = 0.0f;      // metres : the length of cascade 0's rays, each cascade's is 4 times the one below ; 0 : automatic, twice the spacing
        float bounce = 0.9f;             // gain of the light read back from the previous frame at a hit (below 1)
        float intensity = 1.0f;
        int mergeVisibility = 2;         // the merge's rays against the walls : 0 none (the cheapest, leaks through thin walls), 1 the cone of each texel, 2 and the start of the upper probes' rays
        int farInterval = 2;             // the cascades from the third on are traced one frame in this many
        float farExtent = 64.0f;         // metres : the side of the far field, a coarse grid of probes for what is past the cascades ; 0 (or no more than the cascades) : none
        RCDebug debug = RCDebug::Off;
        bool reflections = true;         // the screen-space reflections' misses are traced in the BVH (needs SSR, deferred with its temporal filtering)
        float gpuBudget = 0.0f;          // milliseconds the cascades may cost on the GPU ; over it, their rays are traced less often (0 : no budget)

        // The budget's levels : 0 everything as set, then the far cascades and the far field, cascade 1, and cascade 0 are each traced half as often
        static constexpr int kMaxThrottle = 3;
        // Cascade n (0 ... EffectiveCascades() - 1) is traced one probe in that many each frame ; FarStride : the same for the far field
        int Stride(int cascade, int level) const;
        int FarStride(int level) const;
        double RaysPerFrame(int level) const;
        // The level to run next, `level` having cost `gpuMs` (0 : not measured, nothing changes). It goes down only where the lower level is expected to fit, so that it does not go back and forth.
        int NextThrottle(int level, float gpuMs) const;

        // The spacing and the first interval the settings mean (the automatic ones resolved)
        float EffectiveSpacing() const;
        float EffectiveFirstInterval() const;

        // Probes per axis of cascade 0
        int Grid() const;
        // Probes per axis of the far field (0 : none) and the metres between two of them
        int FarGrid() const;
        float FarSpacing() const;
        // Cascades the grid allows (every grid is halved by each cascade down to 2 probes)
        int MaxCascades() const;
        int EffectiveCascades() const;
        int EffectiveDirections() const;

        static RCSettings FromJson(const nlohmann::json& json);
        nlohmann::json ToJson() const;
        static std::vector<GISettingDesc> Describe();

        // What runs under a quality preset's cap (RenderingSettings::giQuality : 0 off, 1 low ... 4 no cap) ; false : no cascades at all
        bool Capped(uint32_t maxQuality, RCSettings& out) const;

        bool SameLayout(const RCSettings& other) const;
    };

    const char* RCQualityName(RCQuality quality);
    const char* RCDebugName(RCDebug debug);

    // What GI_Evaluate needs to read cascade 0 (gi_provider.hpp GIParams)
    struct RCReadParams
    {
        uint64_t shHandle = 0;
        uint64_t distHandle = 0;
        int grid = 0;
        int tile = 0;
        float spacing = 0.0f;
        glm::ivec3 base = glm::ivec3(0);
        int farGrid = 0;
        float farSpacing = 0.0f;
        glm::ivec3 farBase = glm::ivec3(0);
    };

    // What the screen-space reflections hand over for their misses (RCManager::TraceReflections). trace : world-space hits, read and written ; traced : receives the light (rgb) and its share (a).
    struct RCReflectTargets
    {
        std::shared_ptr<Texture2D> trace, traced, surface;
        uint32_t hiz = 0, normal = 0;       // texture handles : depth chain and view-space geometric normals
        glm::mat4 invProjection = glm::mat4(1.0f), invView = glm::mat4(1.0f);
        uint32_t width = 0, height = 0, traceWidth = 0, traceHeight = 0;
        int divisor = 1;
        uint32_t frame = 0;
        float maxRoughness = 0.6f;
    };

    // 3D radiance cascades (docs/design/realtime-gi.md). A camera-centred clipmap : K cascades that cover the same cube, the cascade n with 2^n times fewer probes per axis than the one below,
    // 4 times more directions per probe and rays 4 times longer, traced in the persistent BVH. The cascades are merged from the coarsest to cascade 0, whose probes are projected on L1 SH
    // for the surface shader. Runs while the "rc" model is active, before the forward pass.
    class RCManager
    {
        public:
            static constexpr const char* kPassName = "RCPass";
            static constexpr int kMaxCascades = 5;

            void Init(IRenderContext* renderer, std::shared_ptr<ProbeManager> probes);

            bool IsReady() const { return m_Ready; }

            // The "rc" provider turns it on and off.
            void SetActive(bool active);

            void SetSettings(const RCSettings& settings);
            const RCSettings& GetSettings() const { return m_Settings; }

            // The GPU time of the pass in the last frame the timers measured, 0 with render.gpu_timers off
            float GetGpuMs() const;

            // A budget is set on a running model : the renderer keeps the GPU timers on for it
            bool NeedsGpuTimers() const { return m_Active && m_Settings.gpuBudget > 0.0f; }
            // The budget's level in force (RCSettings::NextThrottle)
            int GetThrottle() const { return m_Throttle; }

            void InvalidateHistory() { m_Reset = true; }

            // The first cell of a cascade's window of `grid` cells per axis. It follows the camera in whole cells, and each axis only once the camera is a quarter of a cell past the window's
            // centre cell : a camera going back and forth across a boundary would otherwise bring the same probes in again and again, without their history.
            static glm::ivec3 WindowBase(const glm::vec3& camera, float spacing, int grid, const glm::ivec3& previous, bool reset);

            // Once per frame : enables the pass, asks the BVH of the scene.
            void Update();

            // Moves the cascade windows with the camera and traces, merges and projects the cascades.
            void Execute();

            // Traces in the BVH the reflection rays the screen could not answer and lights them like a probe ray. false : nothing was traced (model off or without a result, reflections off).
            bool TraceReflections(const RCReflectTargets& targets);

            // A result of this frame exists : the surface shader may read it.
            bool HasResult() const { return m_Produced; }
            RCReadParams GetReadParams() const;

            uint64_t GetVramBytes() const { return m_VramBytes; }

        private:
            struct Cascade
            {
                int grid = 0;
                int tile = 0;
                float spacing = 0.0f;
                float tMin = 0.0f;
                float tMax = 0.0f;
                int stride = 1;
                glm::ivec3 base = glm::ivec3(0);
                glm::ivec3 oldBase = glm::ivec3(0);

                // The cells [validLo, validHi) whose visibility tests are up to date, traced against the upper window at validParent ; cycle* : the same once the slices under way are done
                glm::ivec3 validLo = glm::ivec3(0), validHi = glm::ivec3(0), validParent = glm::ivec3(0);
                glm::ivec3 cycleLo = glm::ivec3(0), cycleHi = glm::ivec3(0), cycleParent = glm::ivec3(0);

                std::shared_ptr<Texture2D> raw;         // the rays, with their temporal history
                std::shared_ptr<Texture2D> age;         // per probe, how long it has been in the window : what its history's blend goes by
                std::shared_ptr<Texture2D> merged;      // after the merge (the last cascade reads raw directly)
                std::shared_ptr<Texture2D> visibility;  // which upper probes each probe sees (not for the last cascade)
                std::shared_ptr<Texture2D> mergeVis;    // per texel, the wall tests of the merge : 9 bits for each of the 4 upper rays (not for the last cascade)
            };

            bool EnsureResources();
            void ReleaseResources();
            void UploadLights();
            // The scene, the lights, the sky and the probes a hit is lit by (rc_hit.glsl)
            void BindHitInputs(ComputeShader& shader);
            void UpdateThrottle();
            std::shared_ptr<ComputePipeline> Pipeline(const std::shared_ptr<ComputeShader>& shader, const char* name);

            IRenderContext* m_Renderer = nullptr;
            std::shared_ptr<ProbeManager> m_Probes;
            bool m_Ready = false;
            bool m_Active = false;
            bool m_Produced = false;
            bool m_Reset = true;

            RCSettings m_Settings;           // what runs : the requested ones under the quality preset's cap
            RCSettings m_Requested;
            int m_Cascades = 0;
            int m_Directions = 0;
            int m_Grid = 0;

            std::shared_ptr<ComputeShader> m_TraceShader, m_VisibilityShader, m_MergeVisShader, m_MergeShader, m_SHShader, m_ReflectShader;
            std::shared_ptr<ComputePipeline> m_TracePipeline, m_VisibilityPipeline, m_MergeVisPipeline, m_MergePipeline, m_SHPipeline, m_ReflectPipeline;

            Cascade m_Cascade[kMaxCascades];
            Cascade m_Far;                                  // the far field : one set of probes, no merge ; grid 0 : none
            std::shared_ptr<Texture2D> m_FarNeighbors;
            std::shared_ptr<Texture2D> m_Dist;      // cascade 0's hit distances
            std::shared_ptr<Texture2D> m_Neighbors; // cascade 0 : which of the 26 probes around each one it sees (27 bits in 3 floats), packed in the SH atlas by rc_sh.comp
            std::shared_ptr<Texture2D> m_SH;

            std::shared_ptr<StorageBuffer> m_LightBuffer;
            int m_LightCount = 0;
            std::shared_ptr<Cubemap> m_Sky;
            float m_SkyIntensity = 1.0f;

            uint64_t m_SceneSignature = 0;

            // The visibility tests only depend on the geometry : traced often for a while after it changed, rarely once it has settled
            uint64_t m_SceneRevision = 0;
            uint64_t m_LightHash = 0;         // of the uploaded lights
            uint64_t m_LightingHash = 0;      // of everything a hit is lit by : the lights, the geometry, the sky, the bounce gain
            uint32_t m_Still = 0;             // frames since it changed
            int m_Moving = 0;                 // frames left during which something moves in the scene : the histories keep following
            int m_FreshGeometry = 0;
            int m_Slice = 0;                  // of the probes a camera move brought in, the share traced this frame

            // The models that move : they are found by comparing the matrices from a frame to the next (a model that is not static lighting is one from the start). Dynamic traces from a BVH of
            // their own at once ; excluded is what the static BVH was built without, it catches up once nothing new has moved for a while (building the static one takes seconds).
            void TrackMovingModels(const RenderSnapshot& snapshot);
            std::unordered_map<uint64_t, glm::mat4> m_LastMatrix;
            std::unordered_set<uint64_t> m_Dynamic, m_Excluded;
            int m_DynamicStable = 0;
            uint64_t m_VramBytes = 0;
            uint32_t m_Frame = 0;

            // The budget : the measures are averaged over a while, and the ones a level change has not reached yet are skipped
            int m_Throttle = 0;
            uint64_t m_TimingSequence = 0;
            float m_TimingSum = 0.0f;
            int m_TimingCount = 0;
            int m_TimingSkip = 0;
            bool m_HaveBases = false;
            bool m_HaveBounce = false;
    };

}
