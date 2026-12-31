#define SHARD_DLSS_BUILD
#include "shard_dlss.h"

#include <cstdio>
#include <cstdlib>
#include <string>

// In this order : the second uses the first without including it
#include <nvsdk_ngx_helpers_vk.h>
#include <nvsdk_ngx_helpers_dlssd_vk.h>

namespace {

    // NGX knows an engine of its own by a GUID of the engine's choosing
    constexpr const char* kProjectId = "8c4f2b6e-3a17-4d9b-a2c5-71e0f3b9d8a4";
    constexpr const char* kEngineVersion = "0.1";

    std::string g_Error;
    NVSDK_NGX_Parameter* g_Capabilities = nullptr;
    bool g_Initialised = false;

    struct Feature {
        NVSDK_NGX_Handle* handle = nullptr;
        NVSDK_NGX_Parameter* parameters = nullptr;
        uint32_t renderWidth = 0, renderHeight = 0, outputWidth = 0, outputHeight = 0;
    };

    int Fail(const char* what)
    {
        g_Error = what;
        return 0;
    }

    int Fail(const char* what, NVSDK_NGX_Result result)
    {
        const wchar_t* text = GetNGXResultAsString(result);
        std::string name;
        for (; text && *text; ++text)
            name += char(*text);

        char code[16];
        std::snprintf(code, sizeof(code), "0x%08x", unsigned(result));
        g_Error = std::string(what) + " : " + name + " (" + code + ")";
        return 0;
    }

    void NVSDK_CONV Log(const char* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature)
    {
        std::fputs(message, stderr);
    }

    // What every NGX call that looks for the feature's library is handed
    struct Discovery {
        const wchar_t* path[1] = {};
        NVSDK_NGX_FeatureCommonInfo common{};
        NVSDK_NGX_FeatureDiscoveryInfo info{};

        explicit Discovery(const ShardDlssPaths& paths)
        {
            path[0] = paths.library;
            common.PathListInfo.Path = path;
            common.PathListInfo.Length = 1;
            // SHARD_DLSS_LOG=1 : NGX's own log on the error output
            if (std::getenv("SHARD_DLSS_LOG"))
            {
                common.LoggingInfo.LoggingCallback = Log;
                common.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_ON;
            }

            info.SDKVersion = NVSDK_NGX_Version_API;
            info.FeatureID = NVSDK_NGX_Feature_RayReconstruction;
            info.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id;
            info.Identifier.v.ProjectDesc.ProjectId = kProjectId;
            info.Identifier.v.ProjectDesc.EngineType = NVSDK_NGX_ENGINE_TYPE_CUSTOM;
            info.Identifier.v.ProjectDesc.EngineVersion = kEngineVersion;
            info.ApplicationDataPath = paths.data;
            info.FeatureInfo = &common;
        }
    };

    NVSDK_NGX_Resource_VK Wrap(const ShardDlssImage& image, uint32_t width, uint32_t height, bool written)
    {
        const VkImageSubresourceRange range{image.aspect, 0, 1, 0, 1};
        return NVSDK_NGX_Create_ImageView_Resource_VK(image.view, image.image, range, image.format, width, height, written);
    }

    NVSDK_NGX_PerfQuality_Value Quality(ShardDlssQuality quality)
    {
        switch (quality)
        {
            case SHARD_DLSS_DLAA:              return NVSDK_NGX_PerfQuality_Value_DLAA;
            case SHARD_DLSS_QUALITY:           return NVSDK_NGX_PerfQuality_Value_MaxQuality;
            case SHARD_DLSS_BALANCED:          return NVSDK_NGX_PerfQuality_Value_Balanced;
            case SHARD_DLSS_PERFORMANCE:       return NVSDK_NGX_PerfQuality_Value_MaxPerf;
            case SHARD_DLSS_ULTRA_PERFORMANCE: return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
        }
        return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    }
}

extern "C" {

    uint32_t ShardDlss_Version(void) { return SHARD_DLSS_VERSION; }

    const char* ShardDlss_Error(void) { return g_Error.c_str(); }

    int ShardDlss_InstanceExtensions(const ShardDlssPaths* paths, const VkExtensionProperties** extensions, uint32_t* count)
    {
        const Discovery discovery(*paths);
        VkExtensionProperties* found = nullptr;
        const NVSDK_NGX_Result result = NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(&discovery.info, count, &found);
        if (NVSDK_NGX_FAILED(result))
            return Fail("NGX could not say which instance extensions it needs", result);

        *extensions = found;
        return 1;
    }

    int ShardDlss_DeviceExtensions(const ShardDlssPaths* paths, VkInstance instance, VkPhysicalDevice physicalDevice,
        const VkExtensionProperties** extensions, uint32_t* count)
    {
        const Discovery discovery(*paths);
        VkExtensionProperties* found = nullptr;
        const NVSDK_NGX_Result result = NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements(instance, physicalDevice, &discovery.info, count, &found);
        if (NVSDK_NGX_FAILED(result))
            return Fail("NGX could not say which device extensions it needs", result);

        *extensions = found;
        return 1;
    }

    int ShardDlss_Init(const ShardDlssPaths* paths, VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device,
        PFN_vkGetInstanceProcAddr getInstanceProcAddr, PFN_vkGetDeviceProcAddr getDeviceProcAddr)
    {
        const Discovery discovery(*paths);
        NVSDK_NGX_Result result = NVSDK_NGX_VULKAN_Init_with_ProjectID(kProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, kEngineVersion, paths->data,
            instance, physicalDevice, device, getInstanceProcAddr, getDeviceProcAddr, &discovery.common, NVSDK_NGX_Version_API);
        if (NVSDK_NGX_FAILED(result))
            return Fail("NGX did not start", result);
        g_Initialised = true;

        result = NVSDK_NGX_VULKAN_GetCapabilityParameters(&g_Capabilities);
        if (NVSDK_NGX_FAILED(result))
            return Fail("NGX has no capability parameters", result);

        int available = 0;
        g_Capabilities->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &available);
        if (!available)
        {
            int driver = 0;
            g_Capabilities->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_NeedsUpdatedDriver, &driver);
            if (driver)
                return Fail("Ray Reconstruction needs a newer driver");

            int reason = 0;
            g_Capabilities->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_FeatureInitResult, &reason);
            return Fail("Ray Reconstruction is not available on this GPU", static_cast<NVSDK_NGX_Result>(reason));
        }
        return 1;
    }

    void ShardDlss_Shutdown(VkDevice device)
    {
        if (g_Capabilities)
            NVSDK_NGX_VULKAN_DestroyParameters(g_Capabilities);
        g_Capabilities = nullptr;

        if (g_Initialised)
            NVSDK_NGX_VULKAN_Shutdown1(device);
        g_Initialised = false;
    }

    void* ShardDlss_Create(VkDevice device, VkCommandBuffer commandBuffer, uint32_t renderWidth, uint32_t renderHeight,
        uint32_t outputWidth, uint32_t outputHeight, ShardDlssQuality quality)
    {
        Feature* feature = new Feature{nullptr, nullptr, renderWidth, renderHeight, outputWidth, outputHeight};
        NVSDK_NGX_Result result = NVSDK_NGX_VULKAN_AllocateParameters(&feature->parameters);
        if (NVSDK_NGX_FAILED(result))
        {
            Fail("NGX has no parameters for the feature", result);
            delete feature;
            return nullptr;
        }

        NVSDK_NGX_DLSSD_Create_Params create{};
        create.InDenoiseMode = NVSDK_NGX_DLSS_Denoise_Mode_DLUnified;
        create.InRoughnessMode = NVSDK_NGX_DLSS_Roughness_Mode_Packed;
        create.InUseHWDepth = NVSDK_NGX_DLSS_Depth_Type_HW;
        create.InWidth = renderWidth;
        create.InHeight = renderHeight;
        create.InTargetWidth = outputWidth;
        create.InTargetHeight = outputHeight;
        create.InPerfQualityValue = Quality(quality);
        // Linear HDR input, motion vectors at the render size and without the jitter, reversed depth
        create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;

        result = NGX_VULKAN_CREATE_DLSSD_EXT1(device, commandBuffer, 1, 1, &feature->handle, feature->parameters, &create);
        if (NVSDK_NGX_FAILED(result))
        {
            Fail("Ray Reconstruction could not be created", result);
            ShardDlss_Release(feature);
            return nullptr;
        }
        return feature;
    }

    void ShardDlss_Release(void* handle)
    {
        Feature* feature = static_cast<Feature*>(handle);
        if (!feature)
            return;

        if (feature->handle)
            NVSDK_NGX_VULKAN_ReleaseFeature(feature->handle);
        if (feature->parameters)
            NVSDK_NGX_VULKAN_DestroyParameters(feature->parameters);
        delete feature;
    }

    int ShardDlss_Evaluate(VkCommandBuffer commandBuffer, void* handle, const ShardDlssFrame* frame)
    {
        Feature* feature = static_cast<Feature*>(handle);
        const uint32_t width = feature->renderWidth;
        const uint32_t height = feature->renderHeight;

        NVSDK_NGX_Resource_VK color = Wrap(frame->color, width, height, false);
        NVSDK_NGX_Resource_VK depth = Wrap(frame->depth, width, height, false);
        NVSDK_NGX_Resource_VK motion = Wrap(frame->motion, width, height, false);
        NVSDK_NGX_Resource_VK diffuseAlbedo = Wrap(frame->diffuseAlbedo, width, height, false);
        NVSDK_NGX_Resource_VK specularAlbedo = Wrap(frame->specularAlbedo, width, height, false);
        NVSDK_NGX_Resource_VK normalRoughness = Wrap(frame->normalRoughness, width, height, false);
        NVSDK_NGX_Resource_VK specularDistance = Wrap(frame->specularDistance, width, height, false);
        NVSDK_NGX_Resource_VK output = Wrap(frame->output, feature->outputWidth, feature->outputHeight, true);

        float worldToView[16];
        float viewToClip[16];
        for (int i = 0; i < 16; i++)
        {
            worldToView[i] = frame->worldToView[i];
            viewToClip[i] = frame->viewToClip[i];
        }

        NVSDK_NGX_VK_DLSSD_Eval_Params eval{};
        eval.pInColor = &color;
        eval.pInOutput = &output;
        eval.pInDepth = &depth;
        eval.pInMotionVectors = &motion;
        eval.pInDiffuseAlbedo = &diffuseAlbedo;
        eval.pInSpecularAlbedo = &specularAlbedo;
        eval.pInNormals = &normalRoughness;
        eval.pInSpecularHitDistance = &specularDistance;
        eval.pInWorldToViewMatrix = worldToView;
        eval.pInViewToClipMatrix = viewToClip;
        eval.InJitterOffsetX = frame->jitter[0];
        eval.InJitterOffsetY = frame->jitter[1];
        eval.InMVScaleX = frame->motionScale[0];
        eval.InMVScaleY = frame->motionScale[1];
        eval.InRenderSubrectDimensions = {width, height};
        eval.InReset = frame->reset;

        const NVSDK_NGX_Result result = NGX_VULKAN_EVALUATE_DLSSD_EXT(commandBuffer, feature->handle, feature->parameters, &eval);
        if (NVSDK_NGX_FAILED(result))
            return Fail("Ray Reconstruction did not run", result);
        return 1;
    }

}
