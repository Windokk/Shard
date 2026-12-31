#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "engine/renderer/rhi/frustum.hpp"
#include "engine/renderer/rhi/instance_draw.hpp"

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class StorageBuffer;
    class ComputeShader;
    class ComputePipeline;
    class Mesh;
    struct DrawCommand;

    // Per-instance GPU culling and level of detail of the instance batches. For each view, a compute pass keeps the instances that are in the frustum and not
    // faded out, sorts them by level of detail into a list of indices, and writes the indirect arguments of the draws (one per batch, level and submesh).
    class InstanceCullingManager
    {
        public:
            struct View
            {
                FrustumPlanes planes{};
                bool hasPlanes = false;
                glm::vec3 eye{ 0.0f };      // the main camera, in render space : what fading and levels of detail measure from
                float lodScale = 0.0f;      // projection[1][1] of the main camera, biased ; 0 : everything at the first level
                float foliageBias = 1.0f;   // multiplies lodScale for batches that sway (grass : its blades are thin, a level a little too coarse is hardly seen)
                float thinning = 0.0f;      // share of a fading batch's instances left out at the far end of its fade, the rest growing to cover
                float foliageDensity = 1.0f;    // share of the small swaying batches' instances drawn, the rest growing to cover
                bool crossfade = false;     // two levels near a change, dithered : for what the camera sees
                bool shadow = false;        // a shadow map : the batches' own shadow distance applies, and so does shadowDistance
                float shadowDistance = 0.0f;    // metres from the camera past which a shadow map holds no instance, 0 : no limit
            };

            static constexpr uint32_t kMaxLods = 4;

            void Init(IRenderContext* renderer);

            bool IsReady() const { return m_Ready; }

            // The lower levels of detail of a mesh, made at the first call (empty : the mesh has none worth drawing). Call on the graphics thread.
            const std::vector<std::shared_ptr<Mesh>>& LodsOf(const std::shared_ptr<Mesh>& mesh);

            void BeginFrame() { ++m_Frame; }

            // Culls the instance batches of `drawList` for the view `key`, once a frame : later calls with the same key reuse the result. Sets `instanceArgs` on
            // the instanced commands of the list. To be called outside a render pass.
            bool Prepare(const std::string& key, std::vector<DrawCommand>& drawList, const View& view);

            // What the draw of `command` reads in the view `key`. False : that batch was not culled for this view.
            bool Find(const std::string& key, const DrawCommand& command, CulledInstances& out) const;

            // The indirect arguments of the view, for the occlusion culling (null : nothing culled this frame)
            StorageBuffer* ArgsOf(const std::string& key) const;

        private:
            struct Batch
            {
                uint32_t firstVisible = 0;
                uint32_t firstDraw = 0;
                uint32_t count = 0;
                uint32_t lods = 1;
                uint32_t submeshes = 1;
            };

            struct ViewState
            {
                uint64_t frame = 0;
                std::unordered_map<const InstanceDraw*, Batch> batches;
                std::shared_ptr<StorageBuffer> visible;
                std::shared_ptr<StorageBuffer> args;
                uint32_t visibleCapacity = 0;
                uint32_t drawCapacity = 0;
                std::vector<uint32_t> argData;
            };

            struct LodEntry
            {
                std::weak_ptr<Mesh> source;
                std::vector<std::shared_ptr<Mesh>> levels;
            };

            static constexpr uint32_t kArgsBinding = 23;
            static constexpr uint32_t kFieldBinding = 32;

            // Has the GPU make the transforms that fields of ground describe : those of a batch once, those a group has been given since
            void Generate(const InstanceDraw& instances);
            void Generate(const InstanceField& field, StorageBuffer& transforms, StorageBuffer& samples, uint32_t first, const glm::vec3& offset);

            IRenderContext* m_Renderer = nullptr;
            bool m_Ready = false;
            uint64_t m_Frame = 1;

            std::shared_ptr<ComputeShader> m_Shader;
            std::shared_ptr<ComputePipeline> m_Pipeline;
            std::shared_ptr<ComputeShader> m_GenerateShader;
            std::shared_ptr<ComputePipeline> m_GeneratePipeline;

            std::unordered_map<std::string, ViewState> m_Views;
            std::unordered_map<const Mesh*, LodEntry> m_Lods;
    };
}
