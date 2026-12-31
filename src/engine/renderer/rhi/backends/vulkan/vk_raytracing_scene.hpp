#pragma once

#include "vk_acceleration.hpp"

#include "engine/renderer/rhi/resources/acceleration/raytracing_scene.hpp"

namespace Shard::Engine::Rendering {

    class VKRaytracingScene final : public RaytracingScene
    {
        public:

            ~VKRaytracingScene() override;

            bool Update(const Triangles& triangles) override;
            void Bind(uint32_t binding) const override;
            uint64_t GetMemoryBytes() const override;

        private:

            // A bottom level and the copy of the triangles it is built from
            struct Bottom
            {
                VK::AccelerationStructure structure;
                VK::Buffer vertices;
                uint32_t capacity = 0;      // triangles the buffer and the structure hold
                uint32_t count = 0;         // built
                uint64_t revision = ~0ull;
                bool opaque = true;

                void Destroy();
            };

            bool BuildBottom(Bottom& bottom, const VkBuffer source, VkDeviceSize sourceOffset, uint32_t count, uint32_t capacity, bool opaque,
                             VkBuildAccelerationStructureFlagsKHR flags);
            bool BuildTop(uint32_t staticCount);

            Bottom m_Static, m_Dynamic;
            VK::AccelerationStructure m_Top;
            VK::Buffer m_Instances;
            VK::Buffer m_Scratch;
            uint64_t m_FailedRevision = ~0ull;     // static scene too big to build : not tried again
            bool m_Reported = false;
    };

}
