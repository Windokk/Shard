#include "vk_mesh.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "vk_api.hpp"

#include "engine/renderer/rhi/gpu_memory.hpp"
#include "engine/renderer/rhi/render_thread.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"

namespace Shard::Engine::Rendering {

    using namespace VK;

    VKMesh::~VKMesh()
    {
        GpuMemory::Add(GpuMemory::Kind::Mesh, -m_GpuBytes);
        if (Context::Exists())
        {
            m_Vertex.Destroy();
            m_Index.Destroy();
        }
    }

    void VKMesh::Create(std::vector<uint8_t> vertices, std::vector<uint32_t> indices, const VertexLayout& layout)
    {
        m_Vertices.clear();
        m_Submeshes.clear();
        m_Indices.clear();

        m_Vertices = vertices;
        m_Indices = indices;
        m_Submeshes.push_back({0, indices.size(), vertices.size() / layout.GetStride()});

        m_VertexCount = vertices.size() / layout.GetStride();
        m_VertexLayout = layout;

        m_BoundsMin = glm::vec3(std::numeric_limits<float>::max());
        m_BoundsMax = glm::vec3(std::numeric_limits<float>::lowest());

        const uint32_t stride = layout.GetStride();
        auto position = std::find_if(layout.GetElements().begin(), layout.GetElements().end(), [](const VertexElement& e) { return e.name == "aPos"; });

        if (position != layout.GetElements().end() && stride > 0)
        {
            for (size_t i = 0; i < m_VertexCount; i++)
            {
                glm::vec3 pos;
                std::memcpy(&pos, vertices.data() + i * stride + position->offset, sizeof(glm::vec3));
                m_BoundsMin = glm::min(m_BoundsMin, pos);
                m_BoundsMax = glm::max(m_BoundsMax, pos);
            }
        }

        m_Submeshes[0].boundsMin = m_BoundsMin;
        m_Submeshes[0].boundsMax = m_BoundsMax;

        CreateBuffers();
    }

    void VKMesh::CreateFromFBX(const ufbx_mesh* ufbx_mesh, double scene_unit_meters, ufbx_material_list& ufbx_mats, ufbx_node* mesh_node, COL_RGBA vertexColor)
    {
        CreateFromData(BuildMeshCPUDataFromFBX(ufbx_mesh, scene_unit_meters, ufbx_mats, mesh_node, vertexColor));
    }

    void VKMesh::CreateFromData(const MeshCPUData& data)
    {
        m_Vertices = data.vertices;
        m_Indices = data.indices;
        m_Submeshes = data.submeshes;
        m_LightmapTiles = data.lightmapTiles;
        m_VertexLayout = data.layout;
        m_VertexCount = data.vertices.size() / (data.layout.GetStride() ? data.layout.GetStride() : 1);
        m_BoundsMin = data.boundsMin;
        m_BoundsMax = data.boundsMax;

        CreateBuffers();
    }

    void VKMesh::ReleaseBuffers()
    {
        m_Vertex.Destroy();
        m_Index.Destroy();
        GpuMemory::Add(GpuMemory::Kind::Mesh, -m_GpuBytes);
        m_GpuBytes = 0;
    }

    void VKMesh::UploadBuffers(std::vector<uint8_t> vertices, std::vector<uint32_t> indices)
    {
        m_Vertices = std::move(vertices);
        m_Indices = std::move(indices);
        CreateBuffers();
    }

    void VKMesh::CreateBuffers()
    {
        SHARD_FORWARD_TO_GRAPHICS_THREAD(CreateBuffers())

        m_Vertex.Destroy();
        m_Index.Destroy();

        VkBufferUsageFlags readable = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        // For the ray traced scene (vk_instanced_scene) : bottom levels are built from these buffers, and hits read their triangles from them
        m_DeviceAddresses = Context::Get().GetCaps().rayQuery;
        if (m_DeviceAddresses)
            readable |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;

        static std::atomic<uint64_t> s_Revision{1};
        m_BufferRevision = s_Revision++;

        CreateBufferWithData(m_Vertex, m_Vertices.size(), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | readable, m_Vertices.data(), "Mesh vertices");
        CreateBufferWithData(m_Index, m_Indices.size() * sizeof(uint32_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT | readable, m_Indices.data(), "Mesh indices");

        const int64_t bytes = int64_t(m_Vertices.size()) + int64_t(m_Indices.size() * sizeof(uint32_t));
        GpuMemory::Add(GpuMemory::Kind::Mesh, bytes - m_GpuBytes);
        m_GpuBytes = bytes;
        m_VertexBytes = m_Vertices.size();

        FinishCPUData();
    }

    bool VKMesh::ReadBackCPUData(MeshCPUCopy& out)
    {
        return OnGraphicsThread([&]() -> bool {
            if (!m_Vertex.IsValid() || !m_Index.IsValid())
                return false;

            out.vertices.resize(m_VertexBytes);
            out.indices.resize(m_IndexCount);
            return ReadBuffer(m_Vertex, 0, out.vertices.size(), out.vertices.data()) &&
                   ReadBuffer(m_Index, 0, out.indices.size() * sizeof(uint32_t), out.indices.data());
        });
    }

    namespace {
        std::mutex g_BufferMutex;
        std::unordered_map<uint32_t, VKStorageBuffer*> g_Buffers;
        uint32_t g_NextBufferId = 1;
    }

    VKStorageBuffer* VKStorageBuffer::Find(uint32_t id)
    {
        std::lock_guard<std::mutex> lock(g_BufferMutex);
        auto it = g_Buffers.find(id);
        return it == g_Buffers.end() ? nullptr : it->second;
    }

    VKStorageBuffer::VKStorageBuffer(uint32_t size)
    {
        {
            std::lock_guard<std::mutex> lock(g_BufferMutex);
            m_Id = g_NextBufferId++;
            g_Buffers[m_Id] = this;
        }

        Allocate(size);
        GpuMemory::Add(GpuMemory::Kind::Buffer, int64_t(size));
    }

    VKStorageBuffer::~VKStorageBuffer()
    {
        {
            std::lock_guard<std::mutex> lock(g_BufferMutex);
            g_Buffers.erase(m_Id);
        }

        GpuMemory::Add(GpuMemory::Kind::Buffer, -int64_t(m_Size));
        if (Context::Exists())
        {
            m_Buffer.Destroy();
            for (Readback& readback : m_Readbacks)
                readback.staging.Destroy();
        }
    }

    void VKStorageBuffer::Allocate(uint32_t size)
    {
        m_Buffer.Destroy();
        m_Size = size;

        const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        if (!m_Buffer.Create(std::max(size, 4u), usage, false, "Storage buffer"))
        {
            DEBUG_ERROR("Could not create a storage buffer of ", size, " bytes.");
            return;
        }

        Context::Get().ImmediateSubmit([&](VkCommandBuffer cmd) { vkCmdFillBuffer(cmd, m_Buffer.buffer, 0, VK_WHOLE_SIZE, 0); });
    }

    void VKStorageBuffer::SetData(const void* data, uint32_t size)
    {
        if (size != m_Size)
        {
            GpuMemory::Add(GpuMemory::Kind::Buffer, int64_t(size) - int64_t(m_Size));

            m_Buffer.Destroy();
            m_Size = size;

            const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
            if (!CreateBufferWithData(m_Buffer, std::max(size, 4u), usage, data, "Storage buffer"))
                DEBUG_ERROR("Could not create a storage buffer of ", size, " bytes.");
            return;
        }

        if (m_Buffer.IsValid() && data)
            RecordBufferUpdate(m_Buffer, 0, data, size);
    }

    void VKStorageBuffer::SetSubData(const void* data, uint32_t size, uint32_t offset)
    {
        if (!data || size == 0)
            return;
        if ((uint64_t)offset + (uint64_t)size > (uint64_t)m_Size)
        {
            DEBUG_ERROR("SetSubData range [" + std::to_string(offset) + ", " + std::to_string(uint64_t(offset) + size) + ") exceeds storage buffer size (" + std::to_string(m_Size) + ") - nothing was written.");
            return;
        }

        if (m_Buffer.IsValid())
            RecordBufferUpdate(m_Buffer, offset, data, size);
    }

    void VKStorageBuffer::Fill(uint32_t value, uint32_t offset, uint32_t size)
    {
        if (offset > m_Size)
            return;
        if (size == kToEnd || (uint64_t)offset + (uint64_t)size > (uint64_t)m_Size)
            size = m_Size - offset;
        if (size == 0 || (offset % 4) != 0 || (size % 4) != 0)
        {
            if (size != 0)
                DEBUG_ERROR("Fill needs an offset and a size that are multiples of 4 (" + std::to_string(offset) + ", " + std::to_string(size) + ") - nothing was written.");
            return;
        }

        if (m_Buffer.IsValid())
            RecordBufferFill(m_Buffer, offset, size, value);
    }

    void VKStorageBuffer::CopyFrom(const StorageBuffer& source, uint32_t srcOffset, uint32_t dstOffset, uint32_t size)
    {
        if (size == 0)
            return;
        if ((uint64_t)srcOffset + (uint64_t)size > (uint64_t)source.GetSize() || (uint64_t)dstOffset + (uint64_t)size > (uint64_t)m_Size)
        {
            DEBUG_ERROR("CopyFrom range exceeds a storage buffer (source " + std::to_string(source.GetSize()) + " bytes, destination " + std::to_string(m_Size) + " bytes) - nothing was copied.");
            return;
        }

        VKStorageBuffer* from = VKStorageBuffer::Find(source.GetHandle());
        if (from && from->m_Buffer.IsValid() && m_Buffer.IsValid())
            RecordBufferCopy(from->m_Buffer, srcOffset, m_Buffer, dstOffset, size);
    }

    uint32_t VKStorageBuffer::RequestReadback(uint32_t offset, uint32_t size)
    {
        if (size == 0 || (uint64_t)offset + (uint64_t)size > (uint64_t)m_Size || !m_Buffer.IsValid())
            return 0;

        Readback readback;
        readback.ticket = m_NextTicket++;
        readback.size = size;
        readback.frame = Context::Get().FrameIndex();
        if (!RecordBufferReadback(m_Buffer, offset, size, readback.staging))
            return 0;

        if (m_Readbacks.size() >= kMaxPendingReadbacks)
        {
            m_Readbacks.front().staging.Destroy();
            m_Readbacks.erase(m_Readbacks.begin());
        }
        m_Readbacks.push_back(std::move(readback));
        return m_Readbacks.back().ticket;
    }

    bool VKStorageBuffer::PollReadback(uint32_t ticket, void* out)
    {
        for (size_t i = 0; i < m_Readbacks.size(); i++)
        {
            Readback& readback = m_Readbacks[i];
            if (readback.ticket != ticket)
                continue;

            if (!Context::Get().IsSubmissionComplete(readback.frame))
                return false;

            ReadStaging(readback.staging, readback.size, out);
            readback.staging.Destroy();
            m_Readbacks.erase(m_Readbacks.begin() + i);
            return true;
        }
        return false;
    }

    void VKStorageBuffer::GetData(void* outData, uint32_t size, uint32_t offset) const
    {
        if ((uint64_t)offset + (uint64_t)size > (uint64_t)m_Size)
        {
            DEBUG_ERROR("GetData range [" + std::to_string(offset) + ", " + std::to_string(offset + size) + ") exceeds storage buffer size (" + std::to_string(m_Size) + ") - buffer was not read back.");
            return;
        }

        ReadBuffer(m_Buffer, offset, size, outData);
    }

    void VKStorageBuffer::Bind(uint32_t binding)
    {
        if (VKRendererAPI* api = VKRendererAPI::Get())
            api->BindStorageBuffer(binding, m_Id);
    }

}
