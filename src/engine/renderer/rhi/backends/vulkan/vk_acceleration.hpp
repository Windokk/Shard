#pragma once

#include "vk_buffer.hpp"

// What the two ray tracing scenes share (vk_raytracing_scene, vk_instanced_scene).
namespace Shard::Engine::Rendering::VK {

    // An acceleration structure and the buffer it lives in
    struct AccelerationStructure
    {
        VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
        Buffer buffer;
        VkDeviceAddress address = 0;

        // Destroys what was there first. False : the structure or its buffer cannot be created
        bool Create(VkAccelerationStructureTypeKHR type, VkDeviceSize size, const char* name);

        // Deferred : the frames in flight may still trace it
        void Destroy();
    };

    VkDeviceAddress DeviceAddress(const Buffer& buffer);

    // The aligned address of scratch memory for a build that needs `size` bytes, `scratch` grown when too small. 0 : cannot be allocated
    VkDeviceAddress ScratchFor(Buffer& scratch, VkDeviceSize size);

    // What was written before is what a build reads, and no build or ray query of earlier commands still uses what this one writes
    void BarrierBeforeBuild();

    void BarrierAfterBuild();

}
