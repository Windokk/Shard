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
        RCDebug debug = RCDebug::Off;

        // The spacing and the first interval the settings mean (the automatic ones resolved)
        float EffectiveSpacing() const;
        float EffectiveFirstInterval() const;

        // Probes per axis of cascade 0
        int Grid() const;
        // Cascades the grid allows (every grid is halved by each cascade down to 2 probes)
        int MaxCascades() const;
        int EffectiveCascades() const;
        int EffectiveDirections() const;

        static RCSettings FromJson(const nlohmann::json& json);
        nlohmann::json ToJson() const;
        static std::vector<GISettingDesc> Describe();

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

            void InvalidateHistory() { m_Reset = true; }

            // Once per frame : enables the pass, asks the BVH of the scene.
            void Update();

            // Moves the cascade windows with the camera and traces, merges and projects the cascades.
            void Execute();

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

                std::shared_ptr<Texture2D> raw;         // the rays, with their temporal history
                std::shared_ptr<Texture2D> merged;      // after the merge (the last cascade reads raw directly)
                std::shared_ptr<Texture2D> visibility;  // which upper probes each probe sees (not for the last cascade)
                std::shared_ptr<Texture2D> mergeVis;    // per texel, the wall tests of the merge : 9 bits for each of the 4 upper rays (not for the last cascade)
            };

            bool EnsureResources();
            void UploadLights();
            std::shared_ptr<ComputePipeline> Pipeline(const std::shared_ptr<ComputeShader>& shader, const char* name);

            IRenderContext* m_Renderer = nullptr;
            std::shared_ptr<ProbeManager> m_Probes;
            bool m_Ready = false;
            bool m_Active = false;
            bool m_Produced = false;
            bool m_Reset = true;

            RCSettings m_Settings;
            int m_Cascades = 0;
            int m_Directions = 0;
            int m_Grid = 0;

            std::shared_ptr<ComputeShader> m_TraceShader, m_VisibilityShader, m_MergeVisShader, m_MergeShader, m_SHShader;
            std::shared_ptr<ComputePipeline> m_TracePipeline, m_VisibilityPipeline, m_MergeVisPipeline, m_MergePipeline, m_SHPipeline;

            Cascade m_Cascade[kMaxCascades];
            std::shared_ptr<Texture2D> m_Dist;      // cascade 0's hit distances
            std::shared_ptr<Texture2D> m_Neighbors; // cascade 0 : which of the 26 probes around each one it sees (27 bits in 3 floats), packed in the SH atlas by rc_sh.comp
            std::shared_ptr<Texture2D> m_SH;

            std::shared_ptr<StorageBuffer> m_LightBuffer;
            int m_LightCount = 0;
            std::shared_ptr<Cubemap> m_Sky;
            float m_SkyIntensity = 1.0f;

            uint64_t m_SceneSignature = 0;

            // The models that move : they are found by comparing the matrices from a frame to the next (a model that is not static lighting is one from the start). Dynamic traces from a BVH of
            // their own at once ; excluded is what the static BVH was built without, it catches up once nothing new has moved for a while (building the static one takes seconds).
            void TrackMovingModels(const RenderSnapshot& snapshot);
            std::unordered_map<uint64_t, glm::mat4> m_LastMatrix;
            std::unordered_set<uint64_t> m_Dynamic, m_Excluded;
            int m_DynamicStable = 0;
            uint64_t m_VramBytes = 0;
            uint32_t m_Frame = 0;
            bool m_HaveBases = false;
            bool m_HaveBounce = false;
    };

}
