#include "vk_instanced_scene.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>

#include "vk_api.hpp"
#include "vk_mesh.hpp"

#include "engine/core/diagnostics/logger.hpp"

namespace Shard::Engine::Rendering {

    using namespace VK;

    namespace {

        // Triangles a frame builds bottom levels for : past it, the rest waits for the next frames (a mesh larger than this is built alone)
        constexpr uint64_t kTrianglesPerFrame = 4'000'000;

        constexpr uint32_t kQueries = 1024;

        const VertexElement* PositionOf(const Mesh& mesh)
        {
            for (const VertexElement& element : mesh.GetVertexLayout().GetElements())
                if (element.name == "aPos")
                    return element.type == ShaderDataType::Vec3 ? &element : nullptr;
            return nullptr;
        }

        class VKVertexBuffer final : public InstancedScene::VertexBuffer
        {
            public:

                ~VKVertexBuffer() override
                {
                    if (Context::Exists())
                        buffer.Destroy();
                }

                uint64_t GetAddress() const override { return address; }
                uint32_t GetSize() const override { return static_cast<uint32_t>(buffer.size); }
                uint64_t GetId() const override { return id; }

                Buffer buffer;
                uint64_t address = 0;
                uint64_t id = 0;
        };

        uint32_t NextPowerOfTwo(uint32_t value)
        {
            uint32_t result = 16;
            while (result < value)
                result *= 2;
            return result;
        }
    }

    VKInstancedScene::~VKInstancedScene()
    {
        if (!Context::Exists())
            return;

        for (auto& [key, bottom] : m_Bottoms)
            bottom.structure.Destroy();
        m_Top.Destroy();
        m_InstanceBuffer.Destroy();
        m_Scratch.Destroy();
        m_TopScratch.Destroy();
        if (m_Queries != VK_NULL_HANDLE)
        {
            VkDevice device = Context::Get().GetDevice();
            VkQueryPool pool = m_Queries;
            Context::Get().Defer([device, pool] { vkDestroyQueryPool(device, pool, nullptr); });
        }
    }

    bool VKInstancedScene::GetAddresses(const Mesh& mesh, Addresses& out) const
    {
        const VKMesh& vk = static_cast<const VKMesh&>(mesh);
        const VertexElement* position = PositionOf(mesh);
        if (!position || vk.GetVertexBuffer() == VK_NULL_HANDLE || vk.GetIndexBuffer() == VK_NULL_HANDLE || !vk.HasDeviceAddresses())
            return false;

        VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        info.buffer = vk.GetVertexBuffer();
        out.vertices = vkGetBufferDeviceAddress(Context::Get().GetDevice(), &info);
        info.buffer = vk.GetIndexBuffer();
        out.indices = vkGetBufferDeviceAddress(Context::Get().GetDevice(), &info);
        return true;
    }

    std::shared_ptr<InstancedScene::VertexBuffer> VKInstancedScene::CreateVertexBuffer(uint32_t size)
    {
        static std::atomic<uint64_t> s_Id{1};

        auto result = std::make_shared<VKVertexBuffer>();
        if (!result->buffer.Create(size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                         VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, false, "Traced vertices"))
            return nullptr;
        result->address = DeviceAddress(result->buffer);
        result->id = s_Id++;
        return result;
    }

    bool VKInstancedScene::Build(Bottom& bottom, const Model& model, bool update)
    {
        const Mesh& mesh = *model.mesh;
        Addresses addresses;
        if (!GetAddresses(mesh, addresses))
            return false;

        VkDeviceAddress vertices = 0;
        VkDeviceSize stride = 0;
        uint32_t vertexCount = 0;
        if (model.vertices)
        {
            vertices = model.vertices->GetAddress();
            stride = model.stride;
            vertexCount = stride ? model.vertices->GetSize() / model.stride : 0;
        }
        else
        {
            vertices = addresses.vertices + PositionOf(mesh)->offset;
            stride = mesh.GetVertexLayout().GetStride();
            vertexCount = static_cast<uint32_t>(mesh.GetVertexCount());
        }
        if (vertexCount == 0)
            return false;

        const std::vector<SubMesh>& submeshes = mesh.GetSubMeshes();

        // One geometry per submesh, skipped ones with no triangle : a hit's geometry index is the submesh
        std::vector<VkAccelerationStructureGeometryKHR> geometries(submeshes.size());
        std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges(submeshes.size());
        std::vector<uint32_t> counts(submeshes.size());
        uint64_t total = 0;
        for (size_t i = 0; i < submeshes.size(); i++)
        {
            const Geometry kind = i < model.geometries.size() ? model.geometries[i] : Geometry::Opaque;
            counts[i] = kind == Geometry::Skipped ? 0 : static_cast<uint32_t>(submeshes[i].indexCount / 3);
            total += counts[i];

            VkAccelerationStructureGeometryKHR& geometry = geometries[i];
            geometry = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
            geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            geometry.flags = kind == Geometry::Tested ? VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR : VK_GEOMETRY_OPAQUE_BIT_KHR;

            VkAccelerationStructureGeometryTrianglesDataKHR& triangles = geometry.geometry.triangles;
            triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
            triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
            triangles.vertexData.deviceAddress = vertices;
            triangles.vertexStride = stride;
            triangles.maxVertex = vertexCount - 1;
            triangles.indexType = VK_INDEX_TYPE_UINT32;
            triangles.indexData.deviceAddress = addresses.indices;

            ranges[i] = {counts[i], static_cast<uint32_t>(submeshes[i].indexOffset * sizeof(uint32_t)), 0, 0};
        }
        if (total == 0)
            return false;

        VkAccelerationStructureBuildGeometryInfoKHR build{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        build.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        // Vertices that move : an update is a small part of a build, at the price of compaction
        build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
                      (model.moves ? VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR : VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR);
        build.mode = update ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        build.geometryCount = static_cast<uint32_t>(geometries.size());
        build.pGeometries = geometries.data();

        VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        vkGetAccelerationStructureBuildSizesKHR(Context::Get().GetDevice(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, counts.data(), &sizes);

        const VkDeviceAddress scratch = ScratchFor(m_Scratch, update ? sizes.updateScratchSize : sizes.buildScratchSize);
        if (scratch == 0 ||
            (!update && !bottom.structure.Create(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, sizes.accelerationStructureSize, "Mesh bottom level")))
            return false;

        if (update)
            build.srcAccelerationStructure = bottom.structure.handle;
        build.dstAccelerationStructure = bottom.structure.handle;
        build.scratchData.deviceAddress = scratch;

        BarrierBeforeBuild();
        const VkAccelerationStructureBuildRangeInfoKHR* first = ranges.data();
        vkCmdBuildAccelerationStructuresKHR(Context::Get().Cmd(), 1, &build, &first);
        BarrierAfterBuild();

        bottom.triangles = total;
        bottom.revision = model.revision;
        if (!model.moves && !m_FreeQueries.empty())
        {
            bottom.query = m_FreeQueries.back();
            m_FreeQueries.pop_back();
            bottom.frame = Context::Get().FrameIndex();
            vkCmdResetQueryPool(Context::Get().Cmd(), m_Queries, bottom.query, 1);
            vkCmdWriteAccelerationStructuresPropertiesKHR(Context::Get().Cmd(), 1, &bottom.structure.handle,
                                                          VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, m_Queries, bottom.query);
        }
        return true;
    }

    // Copies the bottom levels whose compacted size is known into structures of that size
    void VKInstancedScene::Compact()
    {
        for (auto& [key, bottom] : m_Bottoms)
        {
            if (bottom.query == kNoQuery || !Context::Get().IsSubmissionComplete(bottom.frame))
                continue;

            VkDeviceSize size = 0;
            const VkResult result = vkGetQueryPoolResults(Context::Get().GetDevice(), m_Queries, bottom.query, 1, sizeof(size), &size, sizeof(size),
                                                          VK_QUERY_RESULT_64_BIT);
            if (result == VK_NOT_READY)
                continue;
            m_FreeQueries.push_back(bottom.query);
            bottom.query = kNoQuery;
            if (result != VK_SUCCESS || size == 0 || size >= bottom.structure.buffer.size)
                continue;

            VK::AccelerationStructure compact;
            if (!compact.Create(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, size, "Compacted bottom level"))
                continue;

            VkCopyAccelerationStructureInfoKHR copy{VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR};
            copy.src = bottom.structure.handle;
            copy.dst = compact.handle;
            copy.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;

            BarrierBeforeBuild();
            vkCmdCopyAccelerationStructureKHR(Context::Get().Cmd(), &copy);
            BarrierAfterBuild();

            bottom.structure.Destroy();
            bottom.structure = compact;
            bottom.compacted = true;
            m_Changed = true;
        }
    }

    void VKInstancedScene::Release(Bottom& bottom)
    {
        // A query still in flight stays taken until its frame is over : it is reset before it is written again
        if (bottom.query != kNoQuery)
            m_FreeQueries.push_back(bottom.query);
        bottom.structure.Destroy();
        m_Changed = true;
    }

    bool VKInstancedScene::BuildTop()
    {
        const uint32_t count = static_cast<uint32_t>(m_Instances.size());

        VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;

        VkAccelerationStructureBuildGeometryInfoKHR build{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        build.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        build.geometryCount = 1;
        build.pGeometries = &geometry;

        const uint32_t capacity = count > m_TopCapacity ? NextPowerOfTwo(count) : m_TopCapacity;
        VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        vkGetAccelerationStructureBuildSizesKHR(Context::Get().GetDevice(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, &capacity, &sizes);

        if (capacity > m_TopCapacity || m_Top.handle == VK_NULL_HANDLE)
        {
            m_InstanceBuffer.Destroy();
            m_TopCapacity = 0;
            if (!m_InstanceBuffer.Create(capacity * sizeof(VkAccelerationStructureInstanceKHR),
                                         VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                             VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, "Instances") ||
                !m_Top.Create(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, sizes.accelerationStructureSize, "Instance top level"))
                return false;
            m_TopCapacity = capacity;
        }

        const VkDeviceAddress scratch = ScratchFor(m_TopScratch, sizes.buildScratchSize);
        if (scratch == 0 || !RecordBufferUpdate(m_InstanceBuffer, 0, m_Instances.data(), count * sizeof(VkAccelerationStructureInstanceKHR)))
            return false;

        geometry.geometry.instances.data.deviceAddress = DeviceAddress(m_InstanceBuffer);
        build.dstAccelerationStructure = m_Top.handle;
        build.scratchData.deviceAddress = scratch;

        BarrierBeforeBuild();
        const VkAccelerationStructureBuildRangeInfoKHR range{count, 0, 0, 0};
        const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
        vkCmdBuildAccelerationStructuresKHR(Context::Get().Cmd(), 1, &build, &ranges);
        BarrierAfterBuild();
        return true;
    }

    bool VKInstancedScene::Update(const std::vector<Model>& models, const std::vector<Instance>& instances)
    {
        Context::Get().EnsureOutsideRendering();
        m_Update++;

        if (m_Queries == VK_NULL_HANDLE)
        {
            VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            info.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
            info.queryCount = kQueries;
            if (VK_CHECK(vkCreateQueryPool(Context::Get().GetDevice(), &info, nullptr, &m_Queries)) == VK_SUCCESS)
                for (uint32_t i = 0; i < kQueries; i++)
                    m_FreeQueries.push_back(i);
            else
                m_Queries = VK_NULL_HANDLE;
        }

        Compact();

        // The bottom level of each model, built here while the frame's budget lasts
        std::vector<const Bottom*> bottoms(models.size(), nullptr);
        uint64_t built = 0;
        uint32_t pending = 0;
        for (size_t i = 0; i < models.size(); i++)
        {
            const Model& model = models[i];
            if (!model.mesh)
                continue;

            const VKMesh& mesh = static_cast<const VKMesh&>(*model.mesh);
            Bottom& bottom = m_Bottoms[Key{mesh.GetBufferRevision(), model.vertices ? model.vertices->GetId() : 0, model.geometries}];
            bottom.used = m_Update;

            if (bottom.structure.handle == VK_NULL_HANDLE && !bottom.failed)
            {
                if (built >= kTrianglesPerFrame)
                {
                    pending++;
                    continue;
                }
                if (Build(bottom, model))
                {
                    built += bottom.triangles;
                    m_Changed = true;
                }
                else
                    bottom.failed = true;       // tried again when the mesh's buffers change, which changes the key
            }
            else if (model.moves && bottom.structure.handle != VK_NULL_HANDLE && bottom.revision != model.revision)
            {
                // Never put off : what has moved is traced where it is
                if (Build(bottom, model, true))
                    m_Changed = true;
            }
            if (bottom.structure.handle != VK_NULL_HANDLE)
                bottoms[i] = &bottom;
        }

        for (auto it = m_Bottoms.begin(); it != m_Bottoms.end();)
        {
            if (it->second.used == m_Update)
            {
                ++it;
                continue;
            }
            Release(it->second);
            it = m_Bottoms.erase(it);
        }

        m_Instances.clear();
        uint64_t instancedTriangles = 0;
        for (const Instance& instance : instances)
        {
            const Bottom* bottom = instance.model < bottoms.size() ? bottoms[instance.model] : nullptr;
            if (!bottom)
                continue;

            VkAccelerationStructureInstanceKHR& out = m_Instances.emplace_back();
            for (int row = 0; row < 3; row++)
                for (int column = 0; column < 4; column++)
                    out.transform.matrix[row][column] = instance.transform[column][row];
            out.instanceCustomIndex = instance.customIndex & 0xFFFFFFu;
            out.mask = 0xFF;
            out.instanceShaderBindingTableRecordOffset = 0;
            out.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;      // the shader decides what a back face does
            out.accelerationStructureReference = bottom->structure.address;
            instancedTriangles += bottom->triangles;
        }

        if (pending == 0)
            m_Scratch.Destroy();

        m_Stats = {};
        m_Stats.pendingModels = pending;
        m_Stats.instances = static_cast<uint32_t>(m_Instances.size());
        m_Stats.instancedTriangles = instancedTriangles;
        for (const auto& [key, bottom] : m_Bottoms)
        {
            if (bottom.structure.handle == VK_NULL_HANDLE)
                continue;
            m_Stats.models++;
            m_Stats.compactedModels += bottom.compacted ? 1 : 0;
            m_Stats.triangles += bottom.triangles;
            m_Stats.bottomBytes += bottom.structure.buffer.size;
        }

        if (m_Instances.empty())
        {
            m_Uploaded.clear();
            return false;
        }

        // Rebuilt only when something in it differs from what it was built with
        const bool same = !m_Changed && m_Top.handle != VK_NULL_HANDLE && m_Instances.size() == m_Uploaded.size() &&
                          std::memcmp(m_Instances.data(), m_Uploaded.data(), m_Instances.size() * sizeof(VkAccelerationStructureInstanceKHR)) == 0;
        if (!same)
        {
            if (!BuildTop())
            {
                DEBUG_ERROR("Ray tracing : cannot build the top level of ", m_Instances.size(), " instances.");
                m_Uploaded.clear();
                return false;
            }
            m_Uploaded = m_Instances;
            m_Changed = false;
        }

        m_Stats.topBytes = m_Top.buffer.size + m_InstanceBuffer.size;
        m_Stats.scratchBytes = m_Scratch.size + m_TopScratch.size;
        return true;
    }

    void VKInstancedScene::Bind(uint32_t binding) const
    {
        if (VKRendererAPI* api = VKRendererAPI::Get())
            api->BindAccelerationStructure(binding, m_Top.handle);
    }

    InstancedScene::Stats VKInstancedScene::GetStats() const
    {
        return m_Stats;
    }

}
