#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "engine/renderer/rhi/backends/vulkan/vk_context.hpp"
#include "engine/renderer/rhi/backends/vulkan/vk_shader.hpp"
#include "engine/renderer/rhi/backends/vulkan/vk_vma.hpp"

using namespace Shard::Engine::Rendering;

namespace {

    // The uniform block is about 1 KiB : a ring of 4 KiB per frame is full after a few dispatches.
    constexpr uint32_t kInitialBytes = 4u * 1024u;
    constexpr uint32_t kMaximumBytes = 16u * 1024u;
    constexpr uint32_t kResults = 256;

    const char* kShader = R"(#version 460
layout(local_size_x = 1) in;
layout(std430, binding = 0) buffer Results { uint results[]; };
uniform uint uIndex;
uniform uint uValue;
uniform vec4 uPadding[64];
void main()
{
    if (uIndex < uint(results.length()))
        results[uIndex] = uValue + uint(uPadding[63].x);
}
)";

    // A program with the few objects a dispatch needs, on a context of its own without a window.
    class VulkanUniformRing : public ::testing::Test
    {
        protected:

            void SetUp() override
            {
                VK::InitInfo info;
                info.validation = std::getenv("SHARD_TEST_VK_VALIDATION") != nullptr;
                info.uniformBytesPerSlot = kInitialBytes;
                info.maxUniformBytesPerSlot = kMaximumBytes;
                if (VK::Context::Exists() || !context.Init(info))
                    GTEST_SKIP() << "no Vulkan 1.3 device";
                initialised = true;

                directory = std::filesystem::temp_directory_path() / "shard_uniform_ring_test";
                std::filesystem::create_directories(directory);
                const std::filesystem::path file = directory / "ring.comp";
                std::ofstream(file) << kShader;
                ASSERT_TRUE(program.Load({{ShaderStageKind::Compute, file.string()}}, "uniform ring test"));

                VkComputePipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
                pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                pipelineInfo.stage.module = program.GetModule(ShaderStageKind::Compute);
                pipelineInfo.stage.pName = "main";
                pipelineInfo.layout = program.GetPipelineLayout();
                ASSERT_EQ(vkCreateComputePipelines(context.GetDevice(), VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline), VK_SUCCESS);

                VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
                bufferInfo.size = kResults * sizeof(uint32_t);
                bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
                VmaAllocationCreateInfo allocationInfo{};
                allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
                allocationInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
                allocationInfo.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
                VmaAllocationInfo result{};
                ASSERT_EQ(vmaCreateBuffer(context.GetAllocator(), &bufferInfo, &allocationInfo, &buffer, &allocation, &result), VK_SUCCESS);
                results = static_cast<uint32_t*>(result.pMappedData);
                std::memset(results, 0, bufferInfo.size);
            }

            void TearDown() override
            {
                if (!initialised)
                    return;
                context.WaitIdle();
                if (pipeline)
                    vkDestroyPipeline(context.GetDevice(), pipeline, nullptr);
                if (buffer)
                    vmaDestroyBuffer(context.GetAllocator(), buffer, allocation);
                program.Release();
                ClearShaderLayoutCache();
                context.Shutdown();
                std::filesystem::remove_all(directory);
            }

            // False when the ring had no room : nothing is dispatched then.
            bool Dispatch(VKProgram& target, bool priority = false)
            {
                VkCommandBuffer cmd = context.Cmd();
                uint32_t offset = 0;
                if (!target.FlushUniforms(offset, priority))
                    return false;

                const VkDescriptorSet storage = context.AllocateSet(target.GetSetLayout(BindingSets::StorageBuffers));
                const VkDescriptorBufferInfo storageInfo{buffer, 0, VK_WHOLE_SIZE};
                VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                write.dstSet = storage;
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                write.pBufferInfo = &storageInfo;
                vkUpdateDescriptorSets(context.GetDevice(), 1, &write, 0, nullptr);

                const VkDescriptorSet uniforms = target.GetUniformSet();
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, target.GetPipelineLayout(), BindingSets::StorageBuffers, 1, &storage, 0, nullptr);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, target.GetPipelineLayout(), BindingSets::Uniforms, 1, &uniforms, 1, &offset);
                vkCmdDispatch(cmd, 1, 1, 1);
                return true;
            }

            bool Write(uint32_t index, uint32_t value)
            {
                return program.WriteUniform("uIndex", &index, sizeof(index)) && program.WriteUniform("uValue", &value, sizeof(value));
            }

            void Finish()
            {
                VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                vkCmdPipelineBarrier(context.Cmd(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
                context.Flush();
            }

            VK::Context context;
            VKProgram program;
            VkPipeline pipeline = VK_NULL_HANDLE;
            VkBuffer buffer = VK_NULL_HANDLE;
            VmaAllocation allocation = nullptr;
            uint32_t* results = nullptr;
            std::filesystem::path directory;
            bool initialised = false;
    };
}

TEST_F(VulkanUniformRing, GrowsWhenAFrameFillsIt)
{
    constexpr uint32_t count = 10;
    for (uint32_t i = 0; i < count; i++)
    {
        ASSERT_TRUE(Write(i, 100 + i));
        ASSERT_TRUE(Dispatch(program)) << i;
    }
    Finish();

    EXPECT_GE(context.GetUniformRingGeneration(), 1u);
    // Each dispatch read its own uniforms, those recorded before the ring was replaced too.
    for (uint32_t i = 0; i < count; i++)
        EXPECT_EQ(results[i], 100 + i) << i;

    // Enough frames for the old rings to be destroyed, with the set of the program pointing at the new one.
    for (uint32_t frame = 0; frame < VK::Context::kSlots * 2; frame++)
    {
        ASSERT_TRUE(Write(count + frame, 200 + frame));
        ASSERT_TRUE(Dispatch(program));
        Finish();
        EXPECT_EQ(results[count + frame], 200 + frame) << frame;
    }
}

TEST_F(VulkanUniformRing, SkipsWhenFullAtItsMaximum)
{
    constexpr uint32_t count = 64;
    std::vector<bool> dispatched;
    for (uint32_t i = 0; i < count; i++)
    {
        ASSERT_TRUE(Write(i, 100 + i));
        dispatched.push_back(Dispatch(program));
    }

    // What is left for the fullscreen passes and compute.
    ASSERT_TRUE(Write(count, 7));
    EXPECT_TRUE(Dispatch(program, true));
    Finish();

    EXPECT_TRUE(dispatched.front());
    EXPECT_FALSE(dispatched.back());
    for (uint32_t i = 0; i < count; i++)
        EXPECT_EQ(results[i], dispatched[i] ? 100 + i : 0u) << i;
    EXPECT_EQ(results[count], 7u);

    // The next frame starts empty.
    ASSERT_TRUE(Write(count + 1, 9));
    EXPECT_TRUE(Dispatch(program));
    Finish();
    EXPECT_EQ(results[count + 1], 9u);
}
