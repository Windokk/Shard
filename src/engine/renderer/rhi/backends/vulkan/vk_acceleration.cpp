#include "vk_acceleration.hpp"

#include "vk_api.hpp"

namespace Shard::Engine::Rendering::VK {

    bool AccelerationStructure::Create(VkAccelerationStructureTypeKHR type, VkDeviceSize size, const char* name)
    {
        Destroy();
        if (!buffer.Create(size, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false, name))
            return false;

        VkAccelerationStructureCreateInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        info.buffer = buffer.buffer;
        info.size = size;
        info.type = type;
        if (VK_CHECK(vkCreateAccelerationStructureKHR(Context::Get().GetDevice(), &info, nullptr, &handle)) != VK_SUCCESS)
        {
            handle = VK_NULL_HANDLE;
            buffer.Destroy();
            return false;
        }

        VkAccelerationStructureDeviceAddressInfoKHR addressInfo{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        addressInfo.accelerationStructure = handle;
        address = vkGetAccelerationStructureDeviceAddressKHR(Context::Get().GetDevice(), &addressInfo);
        return true;
    }

    void AccelerationStructure::Destroy()
    {
        if (handle != VK_NULL_HANDLE)
        {
            VkDevice device = Context::Get().GetDevice();
            VkAccelerationStructureKHR old = handle;
            // Queued before the buffer's own deferred destruction : the structure goes first
            Context::Get().Defer([device, old] { vkDestroyAccelerationStructureKHR(device, old, nullptr); });
            handle = VK_NULL_HANDLE;
        }
        buffer.Destroy();
        address = 0;
    }

    VkDeviceAddress DeviceAddress(const Buffer& buffer)
    {
        VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        info.buffer = buffer.buffer;
        return vkGetBufferDeviceAddress(Context::Get().GetDevice(), &info);
    }

    VkDeviceAddress ScratchFor(Buffer& scratch, VkDeviceSize size)
    {
        const VkDeviceSize alignment = Context::Get().GetCaps().scratchAlignment;
        if (scratch.size < size + alignment)
        {
            scratch.Destroy();
            if (!scratch.Create(size + alignment, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false, "Acceleration structure scratch"))
                return 0;
        }
        const VkDeviceAddress address = DeviceAddress(scratch);
        return (address + alignment - 1) / alignment * alignment;
    }

    void BarrierBeforeBuild()
    {
        GlobalBarrier(Context::Get().Cmd(), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT,
                      VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                      VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT);
    }

    void BarrierAfterBuild()
    {
        GlobalBarrier(Context::Get().Cmd(), VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                      VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    }

}
