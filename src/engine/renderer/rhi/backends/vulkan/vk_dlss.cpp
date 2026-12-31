#include "vk_dlss.hpp"

#ifdef SHARD_HAS_DLSS

#include <cstring>
#include <filesystem>

#include <VkBootstrap.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "shard_dlss.h"

#include "vk_context.hpp"
#include "vk_image.hpp"
#include "engine/platform/lib_loader/dynlib.hpp"
#include "engine/platform/process/process.hpp"

namespace Shard::Engine::Rendering::VK {

    struct RayReconstruction::Library {
        Core::Platform::DynLib dll;
        std::wstring data;
        std::wstring folder;
        ShardDlssPaths paths{};
        bool initialised = false;

        decltype(&ShardDlss_Version) Version = nullptr;
        decltype(&ShardDlss_Error) Error = nullptr;
        decltype(&ShardDlss_InstanceExtensions) InstanceExtensions = nullptr;
        decltype(&ShardDlss_DeviceExtensions) DeviceExtensions = nullptr;
        decltype(&ShardDlss_Init) Init = nullptr;
        decltype(&ShardDlss_Shutdown) Shutdown = nullptr;
        decltype(&ShardDlss_Create) Create = nullptr;
        decltype(&ShardDlss_Release) Release = nullptr;
        decltype(&ShardDlss_Evaluate) Evaluate = nullptr;

        template <typename F>
        bool Find(F& function, const char* name)
        {
            function = dll.Symbol<F>(name);
            return function != nullptr;
        }

        // shard_dlss.dll next to the executable. null : no DLSS, and the log says why.
        static std::shared_ptr<Library> Load(const std::string& cachePath)
        {
            namespace fs = std::filesystem;
            std::error_code error;
            const fs::path executable = fs::u8path(Core::Platform::ExecutablePath()).parent_path();

            auto library = std::make_shared<Library>();
            if (!library->dll.Open((executable / "shard_dlss.dll").u8string()))
            {
                DEBUG_WARNING("DLSS : shard_dlss.dll is not there (", library->dll.LastError(), ").");
                return nullptr;
            }

            const bool complete = library->Find(library->Version, "ShardDlss_Version") && library->Find(library->Error, "ShardDlss_Error")
                && library->Find(library->InstanceExtensions, "ShardDlss_InstanceExtensions") && library->Find(library->DeviceExtensions, "ShardDlss_DeviceExtensions")
                && library->Find(library->Init, "ShardDlss_Init") && library->Find(library->Shutdown, "ShardDlss_Shutdown")
                && library->Find(library->Create, "ShardDlss_Create") && library->Find(library->Release, "ShardDlss_Release")
                && library->Find(library->Evaluate, "ShardDlss_Evaluate");
            if (!complete || library->Version() != SHARD_DLSS_VERSION)
            {
                DEBUG_WARNING("DLSS : shard_dlss.dll was built for another version of the engine.");
                return nullptr;
            }

            // NGX writes its files next to the project's other caches
            fs::path data = cachePath.empty() ? fs::temp_directory_path(error) / "shard-dlss" : fs::u8path(cachePath).parent_path().parent_path() / "dlss";
            fs::create_directories(data, error);
            library->data = data.wstring();
            library->folder = executable.wstring();
            library->paths = {library->data.c_str(), library->folder.c_str()};
            return library;
        }
    };

    namespace {

        // Everything before the evaluation is visible to it, and what it writes to everything after
        void Barrier(VkCommandBuffer cmd)
        {
            VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;

            VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dependency.memoryBarrierCount = 1;
            dependency.pMemoryBarriers = &barrier;
            vkCmdPipelineBarrier2(cmd, &dependency);
        }
    }

    void RayReconstruction::RequestInstanceExtensions(vkb::InstanceBuilder& builder, const std::string& cachePath)
    {
        m_Library = Library::Load(cachePath);
        if (!m_Library)
            return;

        const VkExtensionProperties* extensions = nullptr;
        uint32_t count = 0;
        if (!m_Library->InstanceExtensions(&m_Library->paths, &extensions, &count))
        {
            DEBUG_INFO("DLSS : ", m_Library->Error());
            m_Library = nullptr;
            return;
        }

        // Asking for one that is not there would fail the whole instance
        const auto system = vkb::SystemInfo::get_system_info();
        for (uint32_t i = 0; i < count; i++)
        {
            if (system && system.value().is_extension_available(extensions[i].extensionName))
                builder.enable_extension(extensions[i].extensionName);
        }
    }

    void RayReconstruction::RequestDeviceExtensions(VkInstance instance, vkb::PhysicalDevice& physical)
    {
        if (!m_Library)
            return;

        const VkExtensionProperties* extensions = nullptr;
        uint32_t count = 0;
        if (!m_Library->DeviceExtensions(&m_Library->paths, instance, physical.physical_device, &extensions, &count))
        {
            DEBUG_INFO("DLSS : ", m_Library->Error());
            m_Library = nullptr;
            return;
        }

        for (uint32_t i = 0; i < count; i++)
        {
            // The device already has buffer addresses from Vulkan 1.2, which forbids asking for the old extension too
            if (std::strcmp(extensions[i].extensionName, VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) == 0)
                continue;
            if (!physical.enable_extension_if_present(extensions[i].extensionName))
                DEBUG_INFO("DLSS : the GPU has no ", extensions[i].extensionName, ".");
        }
    }

    void RayReconstruction::Init(VkInstance instance, VkPhysicalDevice physical, VkDevice device)
    {
        if (!m_Library)
            return;

        m_Library->initialised = true;
        m_Available = m_Library->Init(&m_Library->paths, instance, physical, device, vkGetInstanceProcAddr, vkGetDeviceProcAddr) != 0;
        if (m_Available)
            DEBUG_INFO("DLSS Ray Reconstruction is available.");
        else
            DEBUG_INFO("DLSS : ", m_Library->Error());
    }

    void RayReconstruction::Shutdown(VkDevice device)
    {
        if (!m_Library)
            return;

        m_Library->Release(m_Feature);
        m_Feature = nullptr;
        if (m_Library->initialised)
            m_Library->Shutdown(device);
        m_Library = nullptr;
        m_Available = false;
    }

    bool RayReconstruction::Evaluate(const RayReconstructionFrame& frame)
    {
        if (!m_Available)
            return false;

        const uint32_t ids[] = {frame.color, frame.depth, frame.velocity, frame.diffuseAlbedo, frame.specularAlbedo, frame.normalRoughness,
                                frame.specularDistance, frame.output};
        constexpr size_t kImages = sizeof(ids) / sizeof(ids[0]);
        constexpr size_t kOutput = kImages - 1;
        Image* images[kImages] = {};
        for (size_t i = 0; i < kImages; i++)
        {
            TextureResource* texture = TextureResource::Find(ids[i]);
            if (!texture || !texture->image.IsValid() || texture->image.samples != VK_SAMPLE_COUNT_1_BIT)
                return false;
            images[i] = &texture->image;
        }

        Context& context = Context::Get();
        VkCommandBuffer cmd = context.Cmd();

        const uint32_t size[4] = {frame.renderWidth, frame.renderHeight, frame.outputWidth, frame.outputHeight};
        bool reset = frame.reset;
        if (!m_Feature || std::memcmp(size, m_Size, sizeof(size)) != 0 || frame.quality != m_Quality)
        {
            if (m_Feature)
                context.Defer([library = m_Library, feature = m_Feature] { library->Release(feature); });

            std::memcpy(m_Size, size, sizeof(size));
            m_Quality = frame.quality;
            Barrier(cmd);
            m_Feature = m_Library->Create(context.GetDevice(), cmd, size[0], size[1], size[2], size[3], static_cast<ShardDlssQuality>(frame.quality));
            if (!m_Feature)
            {
                // Once : trying again every frame would fill the log
                DEBUG_WARNING("DLSS : ", m_Library->Error());
                m_Available = false;
                return false;
            }
            reset = true;
        }

        for (size_t i = 0; i < kImages; i++)
            images[i]->Transition(cmd, i == kOutput ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        Barrier(cmd);

        ShardDlssFrame data{};
        ShardDlssImage* targets[kImages] = {&data.color, &data.depth, &data.motion, &data.diffuseAlbedo, &data.specularAlbedo, &data.normalRoughness,
                                            &data.specularDistance, &data.output};
        for (size_t i = 0; i < kImages; i++)
            *targets[i] = {images[i]->image, images[i]->view, images[i]->format, images[i]->IsDepth() ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT)
                                                                                                    : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT)};

        data.jitter[0] = frame.jitter.x;
        data.jitter[1] = frame.jitter.y;
        // Velocity is where a pixel came from, the other way round and in uv
        data.motionScale[0] = -float(frame.renderWidth);
        data.motionScale[1] = -float(frame.renderHeight);
        // Column major with column vectors is, in memory, row major with row vectors. The images hold clip y = -1 in their first row and NGX expects +1.
        const glm::mat4 viewToClip = glm::scale(glm::mat4(1.0f), glm::vec3(1.0f, -1.0f, 1.0f)) * frame.viewToClip;
        std::memcpy(data.worldToView, glm::value_ptr(frame.worldToView), sizeof(data.worldToView));
        std::memcpy(data.viewToClip, glm::value_ptr(viewToClip), sizeof(data.viewToClip));
        data.reset = reset ? 1 : 0;

        const bool done = m_Library->Evaluate(cmd, m_Feature, &data) != 0;
        if (!done)
        {
            DEBUG_WARNING("DLSS : ", m_Library->Error());
            m_Available = false;
        }

        Barrier(cmd);
        for (Image* image : images)
            image->TransitionToResting(cmd);
        return done;
    }

}

#else

namespace Shard::Engine::Rendering::VK {

    struct RayReconstruction::Library {};

    void RayReconstruction::RequestInstanceExtensions(vkb::InstanceBuilder&, const std::string&) {}
    void RayReconstruction::RequestDeviceExtensions(VkInstance, vkb::PhysicalDevice&) {}
    void RayReconstruction::Init(VkInstance, VkPhysicalDevice, VkDevice) {}
    void RayReconstruction::Shutdown(VkDevice) {}
    bool RayReconstruction::Evaluate(const RayReconstructionFrame&) { return false; }

}

#endif
