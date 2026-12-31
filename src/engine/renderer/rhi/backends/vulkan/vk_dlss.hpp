#pragma once

#include <string>

#include "vk_common.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"

namespace vkb {
    class InstanceBuilder;
    struct PhysicalDevice;
}

namespace Shard::Engine::Rendering::VK {

    // NVIDIA DLSS Ray Reconstruction, through shard_dlss.dll (src/dlss_bridge). Without SHARD_HAS_DLSS, or the DLL, or a GPU that has it, nothing happens
    // and IsAvailable() stays false.
    class RayReconstruction {
        public:
            // Before the instance is created, then before the device is : what NGX asks to have enabled. `cachePath` places NGX's own files.
            void RequestInstanceExtensions(vkb::InstanceBuilder& builder, const std::string& cachePath);
            void RequestDeviceExtensions(VkInstance instance, vkb::PhysicalDevice& physical);
            void Init(VkInstance instance, VkPhysicalDevice physical, VkDevice device);
            // Once the device is idle
            void Shutdown(VkDevice device);

            bool IsAvailable() const { return m_Available; }

            // Records into the frame's command buffer, outside a rendering. What was bound in it is lost.
            bool Evaluate(const RayReconstructionFrame& frame);

        private:
            struct Library;                     // the DLL and its functions
            std::shared_ptr<Library> m_Library;
            bool m_Available = false;

            void* m_Feature = nullptr;          // NGX's, made for one pair of sizes and a quality
            uint32_t m_Size[4] = {};
            ReconstructionQuality m_Quality = ReconstructionQuality::Quality;
    };

}
