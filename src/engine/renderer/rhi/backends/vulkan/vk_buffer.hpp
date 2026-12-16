#pragma once

#include <string>

#include "vk_context.hpp"

namespace Shard::Engine::Rendering::VK {

    struct Buffer
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = nullptr;
        VkDeviceSize size = 0;
        VkBufferUsageFlags usage = 0;
        uint8_t* mapped = nullptr;

        bool IsValid() const { return buffer != VK_NULL_HANDLE; }

        bool Create(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible, const std::string& name);

        void Destroy();
    };

    bool CreateBufferWithData(Buffer& out, VkDeviceSize size, VkBufferUsageFlags usage, const void* data, const std::string& name);

    // Recorded in the frame's command stream: earlier commands see the old content, later ones the new.
    bool RecordBufferUpdate(Buffer& destination, VkDeviceSize offset, const void* data, VkDeviceSize size);

    bool ReadBuffer(const Buffer& source, VkDeviceSize offset, VkDeviceSize size, void* out);

    // Like RecordBufferUpdate, in the frame's command stream : sets every 32-bit word of the range to `value`.
    bool RecordBufferFill(Buffer& destination, VkDeviceSize offset, VkDeviceSize size, uint32_t value);

    // Like RecordBufferUpdate, in the frame's command stream : copies between two buffers.
    bool RecordBufferCopy(const Buffer& source, VkDeviceSize sourceOffset, Buffer& destination, VkDeviceSize destinationOffset, VkDeviceSize size);

    // Records a copy of the range into a new host-readable buffer without waiting for it. The data is there once the frame's submission has finished.
    bool RecordBufferReadback(const Buffer& source, VkDeviceSize offset, VkDeviceSize size, Buffer& staging);

    // Reads what RecordBufferReadback copied, once the submission that holds the copy has completed.
    void ReadStaging(const Buffer& staging, VkDeviceSize size, void* out);

    void GlobalBarrier(VkCommandBuffer cmd, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess);

}
