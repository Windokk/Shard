#pragma once

#include "engine/renderer/rhi/resources/mesh/mesh.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"

#include "vk_buffer.hpp"

namespace Shard::Engine::Rendering {

    class VKMesh final : public Mesh
    {
        public:

            VKMesh() = default;
            ~VKMesh() override;

            void Create(std::vector<uint8_t> vertices, std::vector<uint32_t> indices, const VertexLayout& layout) override;

            void CreateFromFBX(const ufbx_mesh* ufbx_mesh, double scene_unit_meters, ufbx_material_list& ufbx_mats, ufbx_node* mesh_node,
                               COL_RGBA vertexColor = COL_RGBA(0.99f, 0.06f, 0.75f, 1.0f)) override;

            void CreateFromData(const MeshCPUData& data) override;

            VkBuffer GetVertexBuffer() const { return m_Vertex.buffer; }
            VkBuffer GetIndexBuffer() const { return m_Index.buffer; }

            // A new one each time the buffers are made, never reused : what was built from the previous ones is stale
            uint64_t GetBufferRevision() const { return m_BufferRevision; }
            // The buffers have device addresses and can be what an acceleration structure is built from (GPUs with ray queries)
            bool HasDeviceAddresses() const { return m_DeviceAddresses; }

            bool ReadBackCPUData(MeshCPUCopy& out) override;

        protected:

            void ReleaseBuffers() override;
            void UploadBuffers(std::vector<uint8_t> vertices, std::vector<uint32_t> indices) override;

        private:

            void CreateBuffers();

            VK::Buffer m_Vertex;
            VK::Buffer m_Index;
            int64_t m_GpuBytes = 0;
            size_t m_VertexBytes = 0;
            uint64_t m_BufferRevision = 0;
            bool m_DeviceAddresses = false;
    };

    class VKStorageBuffer final : public StorageBuffer
    {
        public:

            explicit VKStorageBuffer(uint32_t size);
            ~VKStorageBuffer() override;

            void SetData(const void* data, uint32_t size) override;
            void SetSubData(const void* data, uint32_t size, uint32_t offset) override;
            void Fill(uint32_t value, uint32_t offset = 0, uint32_t size = kToEnd) override;
            void CopyFrom(const StorageBuffer& source, uint32_t srcOffset, uint32_t dstOffset, uint32_t size) override;
            void GetData(void* outData, uint32_t size, uint32_t offset = 0) const override;
            uint32_t RequestReadback(uint32_t offset, uint32_t size) override;
            bool PollReadback(uint32_t ticket, void* out) override;
            void Bind(uint32_t binding) override;
            uint32_t GetSize() const override { return m_Size; }
            uint32_t GetHandle() const override { return m_Id; }

            VkBuffer GetBuffer() const { return m_Buffer.buffer; }

            static VKStorageBuffer* Find(uint32_t id);

        private:

            void Allocate(uint32_t size);

            struct Readback
            {
                uint32_t ticket = 0;
                uint32_t size = 0;
                uint64_t frame = 0;
                VK::Buffer staging;
            };

            VK::Buffer m_Buffer;
            uint32_t m_Size = 0;
            uint32_t m_Id = 0;
            uint32_t m_NextTicket = 1;
            std::vector<Readback> m_Readbacks;
    };

}
