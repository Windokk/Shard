#pragma once

#include <map>
#include <tuple>
#include <vector>

#include "vk_acceleration.hpp"

#include "engine/renderer/rhi/resources/acceleration/instanced_scene.hpp"

namespace Shard::Engine::Rendering {

    class VKInstancedScene final : public InstancedScene
    {
        public:

            ~VKInstancedScene() override;

            bool GetAddresses(const Mesh& mesh, Addresses& out) const override;
            std::shared_ptr<VertexBuffer> CreateVertexBuffer(uint32_t size) override;
            bool Update(const std::vector<Model>& models, const std::vector<Instance>& instances) override;
            void Bind(uint32_t binding) const override;
            Stats GetStats() const override;

        private:

            static constexpr uint32_t kNoQuery = ~0u;

            // The mesh's buffers (VKMesh::GetBufferRevision), the model's own vertices (0 : the mesh's), neither ever reused, and what rays do with each submesh
            using Key = std::tuple<uint64_t, uint64_t, std::vector<Geometry>>;

            struct Bottom
            {
                VK::AccelerationStructure structure;
                uint64_t triangles = 0;
                uint32_t query = kNoQuery;      // its compacted size was asked for
                uint64_t frame = 0;             // when
                bool compacted = false;
                bool failed = false;
                uint64_t used = 0;              // the last Update that named it
                uint64_t revision = 0;          // of the vertices it holds
            };

            // `update` : the bottom level holds the same triangles, their vertices have moved
            bool Build(Bottom& bottom, const Model& model, bool update = false);
            void Compact();
            bool BuildTop();
            void Release(Bottom& bottom);

            std::map<Key, Bottom> m_Bottoms;
            uint64_t m_Update = 0;
            bool m_Changed = false;                 // a bottom level was built, replaced or destroyed since the top one was built

            VkQueryPool m_Queries = VK_NULL_HANDLE;
            std::vector<uint32_t> m_FreeQueries;

            VK::AccelerationStructure m_Top;
            uint32_t m_TopCapacity = 0;
            std::vector<VkAccelerationStructureInstanceKHR> m_Instances, m_Uploaded;
            VK::Buffer m_InstanceBuffer;

            VK::Buffer m_Scratch, m_TopScratch;     // the bottom levels' is freed once nothing is left to build
            Stats m_Stats;
    };

}
