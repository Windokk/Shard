#pragma once

#include <vector>

#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"

namespace Shard::Engine::Rendering{

    class GLStorageBuffer : public StorageBuffer
    {
        public:
            GLStorageBuffer(uint32_t size);
            
            ~GLStorageBuffer();

            void SetData(const void* data, uint32_t size) override;

            void SetSubData(const void* data, uint32_t size, uint32_t offset) override;

            void Fill(uint32_t value, uint32_t offset = 0, uint32_t size = kToEnd) override;

            void CopyFrom(const StorageBuffer& source, uint32_t srcOffset, uint32_t dstOffset, uint32_t size) override;

            void GetData(void* outData, uint32_t size, uint32_t offset = 0) const override;

            uint32_t RequestReadback(uint32_t offset, uint32_t size) override;

            bool PollReadback(uint32_t ticket, void* out) override;

            void Bind(uint32_t binding) override;

            uint32_t GetSize() const override { return m_Size; }

            uint32_t GetHandle() const override { return m_Buffer; }

        private:
            struct Readback
            {
                uint32_t ticket = 0;
                uint32_t size = 0;
                uint32_t staging = 0;
                void* fence = nullptr;
            };

            void ReleaseReadback(Readback& readback);

            uint32_t m_Buffer;
            uint32_t m_Size;
            uint32_t m_NextTicket = 1;
            std::vector<Readback> m_Readbacks;
    };
}
