#include "vk_raytracing_scene.hpp"

#include <algorithm>

#include "vk_api.hpp"
#include "vk_mesh.hpp"

#include "engine/core/diagnostics/logger.hpp"

namespace Shard::Engine::Rendering {

    using namespace VK;

    namespace {

        constexpr VkDeviceSize kTriangleBytes = 3 * 4 * sizeof(float);
        constexpr VkDeviceSize kVertexStride = 4 * sizeof(float);

        constexpr VkBufferUsageFlags kBuildInput = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

        VkAccelerationStructureGeometryKHR TriangleGeometry(VkDeviceAddress vertices, uint32_t count, bool opaque)
        {
            VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
            geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            geometry.flags = opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;

            VkAccelerationStructureGeometryTrianglesDataKHR& triangles = geometry.geometry.triangles;
            triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
            triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
            triangles.vertexData.deviceAddress = vertices;
            triangles.vertexStride = kVertexStride;
            triangles.maxVertex = count * 3 - 1;
            triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
            return geometry;
        }

        VkAccelerationStructureBuildSizesInfoKHR BuildSizes(const VkAccelerationStructureBuildGeometryInfoKHR& build, uint32_t primitives)
        {
            VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
            vkGetAccelerationStructureBuildSizesKHR(Context::Get().GetDevice(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, &primitives, &sizes);
            return sizes;
        }

        void Build(const VkAccelerationStructureBuildGeometryInfoKHR& build, uint32_t primitives)
        {
            const VkAccelerationStructureBuildRangeInfoKHR range{primitives, 0, 0, 0};
            const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
            vkCmdBuildAccelerationStructuresKHR(Context::Get().Cmd(), 1, &build, &ranges);
        }

    }

    void VKRaytracingScene::Bottom::Destroy()
    {
        structure.Destroy();
        vertices.Destroy();
        capacity = 0;
        count = 0;
        revision = ~0ull;
    }

    VKRaytracingScene::~VKRaytracingScene()
    {
        if (!Context::Exists())
            return;

        m_Top.Destroy();
        m_Static.Destroy();
        m_Dynamic.Destroy();
        m_Instances.Destroy();
        m_Scratch.Destroy();
    }

    void VKRaytracingScene::Bind(uint32_t binding) const
    {
        if (VKRendererAPI* api = VKRendererAPI::Get())
            api->BindAccelerationStructure(binding, m_Top.handle);
    }

    uint64_t VKRaytracingScene::GetMemoryBytes() const
    {
        return uint64_t(m_Static.structure.buffer.size) + m_Static.vertices.size + m_Dynamic.structure.buffer.size + m_Dynamic.vertices.size +
               m_Top.buffer.size + m_Instances.size + m_Scratch.size;
    }

    bool VKRaytracingScene::BuildBottom(Bottom& bottom, const VkBuffer source, VkDeviceSize sourceOffset, uint32_t count, uint32_t capacity, bool opaque,
                                        VkBuildAccelerationStructureFlagsKHR flags)
    {
        VkAccelerationStructureGeometryKHR geometry = TriangleGeometry(0, capacity, opaque);
        VkAccelerationStructureBuildGeometryInfoKHR build{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        build.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        build.flags = flags;
        build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        build.geometryCount = 1;
        build.pGeometries = &geometry;

        // Room for `capacity` triangles : a smaller build fits in it
        if (bottom.capacity < capacity || bottom.opaque != opaque)
        {
            const VkAccelerationStructureBuildSizesInfoKHR sizes = BuildSizes(build, capacity);
            bottom.Destroy();
            if (!bottom.vertices.Create(capacity * kTriangleBytes, kBuildInput, false, "Acceleration structure triangles") ||
                !bottom.structure.Create(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, sizes.accelerationStructureSize, "Bottom level"))
            {
                bottom.Destroy();
                return false;
            }
            bottom.capacity = capacity;
            bottom.opaque = opaque;
        }

        const VkDeviceAddress scratch = ScratchFor(m_Scratch, BuildSizes(build, capacity).buildScratchSize);
        if (scratch == 0)
            return false;

        BarrierBeforeBuild();
        const VkBufferCopy region{sourceOffset, 0, count * kTriangleBytes};
        vkCmdCopyBuffer(Context::Get().Cmd(), source, bottom.vertices.buffer, 1, &region);
        GlobalBarrier(Context::Get().Cmd(), VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_SHADER_READ_BIT);

        geometry = TriangleGeometry(DeviceAddress(bottom.vertices), count, opaque);
        build.dstAccelerationStructure = bottom.structure.handle;
        build.scratchData.deviceAddress = scratch;
        Build(build, count);
        BarrierAfterBuild();

        bottom.count = count;
        return true;
    }

    bool VKRaytracingScene::BuildTop(uint32_t staticCount)
    {
        VkAccelerationStructureInstanceKHR instances[2]{};
        uint32_t instanceCount = 0;
        auto add = [&](const Bottom& bottom, uint32_t firstTriangle)
        {
            if (bottom.count == 0)
                return;

            VkAccelerationStructureInstanceKHR& instance = instances[instanceCount++];
            instance.transform.matrix[0][0] = instance.transform.matrix[1][1] = instance.transform.matrix[2][2] = 1.0f;   // the triangles are in world space
            instance.instanceCustomIndex = firstTriangle;
            instance.mask = 0xFF;
            instance.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;     // the shader decides what a back face does
            instance.accelerationStructureReference = bottom.structure.address;
        };
        add(m_Static, 0);
        add(m_Dynamic, staticCount);
        if (instanceCount == 0)
            return false;

        if (!m_Instances.IsValid() && !m_Instances.Create(sizeof(instances), kBuildInput, false, "Acceleration structure instances"))
            return false;

        VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        geometry.geometry.instances.data.deviceAddress = DeviceAddress(m_Instances);

        VkAccelerationStructureBuildGeometryInfoKHR build{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        build.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        build.geometryCount = 1;
        build.pGeometries = &geometry;

        // Always sized for both instances : the structure is created once
        const VkAccelerationStructureBuildSizesInfoKHR sizes = BuildSizes(build, 2);
        if (m_Top.handle == VK_NULL_HANDLE && !m_Top.Create(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, sizes.accelerationStructureSize, "Top level"))
            return false;

        const VkDeviceAddress scratch = ScratchFor(m_Scratch, sizes.buildScratchSize);
        if (scratch == 0 || !RecordBufferUpdate(m_Instances, 0, instances, sizeof(instances)))
            return false;

        BarrierBeforeBuild();
        build.dstAccelerationStructure = m_Top.handle;
        build.scratchData.deviceAddress = scratch;
        Build(build, instanceCount);
        BarrierAfterBuild();
        return true;
    }

    bool VKRaytracingScene::Update(const Triangles& triangles)
    {
        VKStorageBuffer* source = static_cast<VKStorageBuffer*>(triangles.buffer.get());
        if (!source || source->GetBuffer() == VK_NULL_HANDLE || triangles.staticCount + triangles.dynamicCount == 0)
            return false;

        if (triangles.staticRevision == m_FailedRevision)
            return false;

        const bool staticStale = triangles.staticCount != m_Static.count || triangles.staticRevision != m_Static.revision || triangles.opaque != m_Static.opaque;
        const bool dynamicStale = triangles.dynamicCount != m_Dynamic.count || (triangles.dynamicCount > 0 &&
                                  (triangles.dynamicRevision != m_Dynamic.revision || triangles.opaque != m_Dynamic.opaque || staticStale));
        if (!staticStale && !dynamicStale && m_Top.handle != VK_NULL_HANDLE)
            return true;

        Context::Get().EnsureOutsideRendering();

        if (staticStale)
        {
            // A new structure : the frames in flight may still trace the old one
            m_Static.Destroy();
            if (triangles.staticCount > 0 && !BuildBottom(m_Static, source->GetBuffer(), 0, triangles.staticCount, triangles.staticCount, triangles.opaque,
                                                          VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR))
            {
                DEBUG_ERROR("Ray tracing : cannot build the acceleration structure of ", triangles.staticCount, " triangles.");
                m_FailedRevision = triangles.staticRevision;
                return false;
            }
            m_Static.revision = triangles.staticRevision;
            m_Static.opaque = triangles.opaque;
            // A static structure is only ever built whole : the copy it was built from can go (the destruction waits for the frame)
            m_Static.vertices.Destroy();
        }

        if (dynamicStale)
        {
            if (triangles.dynamicCount == 0)
                m_Dynamic.count = 0;
            else
            {
                // Rebuilt in place while they fit : some room, so that a model more does not reallocate
                const uint32_t capacity = m_Dynamic.capacity >= triangles.dynamicCount ? m_Dynamic.capacity : triangles.dynamicCount + triangles.dynamicCount / 2;
                if (!BuildBottom(m_Dynamic, source->GetBuffer(), triangles.staticCount * kTriangleBytes, triangles.dynamicCount, capacity, triangles.opaque,
                                 VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR))
                {
                    DEBUG_ERROR("Ray tracing : cannot build the acceleration structure of the moving models.");
                    return false;
                }
                m_Dynamic.revision = triangles.dynamicRevision;
            }
        }

        const bool built = BuildTop(triangles.staticCount);

        if (staticStale)
        {
            // The build of the static scene needs far more working memory than what follows, which is only for the moving models
            m_Scratch.Destroy();

            // Once : a model that starts or stops moving has the static part built again
            if (!m_Reported)
            {
                DEBUG_LOG("Ray tracing : ", triangles.staticCount, " static and ", triangles.dynamicCount, " moving triangles, ", GetMemoryBytes() / (1024 * 1024),
                          " MB of acceleration structures.");
                m_Reported = true;
            }
        }
        return built;
    }

}
