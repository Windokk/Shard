#pragma once

#include <memory>
#include <cstdint>

namespace Shard::Engine::Rendering{

    class StorageBuffer
    {
        public:
            // Size argument of Fill : up to the end of the buffer
            static constexpr uint32_t kToEnd = 0xFFFFFFFFu;
            // A buffer keeps this many tickets at most : one more spends the oldest, which then polls false
            static constexpr uint32_t kMaxPendingReadbacks = 32;

            virtual ~StorageBuffer() = default;

            // A size different from the current one reallocates the buffer (the content is replaced, the handle changes on OpenGL).
            virtual void SetData(const void* data, uint32_t size) = 0;

            // Writes `size` bytes at `offset` and leaves the rest alone. The range must lie inside the buffer, the size never changes.
            virtual void SetSubData(const void* data, uint32_t size, uint32_t offset) = 0;

            // Sets every 32-bit word of [offset, offset + size) to `value`, on the GPU. offset and size are multiples of 4, size may be kToEnd.
            // Resets a counter or clears a list without uploading anything.
            virtual void Fill(uint32_t value, uint32_t offset = 0, uint32_t size = kToEnd) = 0;

            // Copies `size` bytes from `source` (a buffer of the same backend) into this one, on the GPU. The ranges must lie inside the buffers and not overlap if it is the same buffer.
            virtual void CopyFrom(const StorageBuffer& source, uint32_t srcOffset, uint32_t dstOffset, uint32_t size) = 0;

            // Needs a MemoryBarrierBit::BufferUpdate barrier after a compute write, or the read may be stale.
            // Blocks until the GPU is done : prefer RequestReadback outside of tools.
            virtual void GetData(void* outData, uint32_t size, uint32_t offset = 0) const = 0;

            virtual uint32_t RequestReadback(uint32_t offset, uint32_t size) = 0;

            // True once the data of `ticket` is in `out` (at least the requested size) ; the ticket is then spent. False while it is not ready, or if the ticket is unknown.
            virtual bool PollReadback(uint32_t ticket, void* out) = 0;

            virtual void Bind(uint32_t binding) = 0;

            virtual uint32_t GetSize() const = 0;

            virtual uint32_t GetHandle() const = 0;

            static std::shared_ptr<StorageBuffer> Create(uint32_t size);
    };

}
