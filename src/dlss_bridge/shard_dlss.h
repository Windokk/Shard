#ifndef SHARD_DLSS_H
#define SHARD_DLSS_H

/* The C interface of shard_dlss.dll, the only code of the engine that sees NVIDIA's NGX SDK (DLSS Ray Reconstruction). It is built apart, with MSVC (NGX's
   library is MSVC's), only when the engine is configured with SHARD_DLSS. The engine loads it at run time and hands it Vulkan handles.
   Functions that return an int : 1 on success, 0 on failure, and ShardDlss_Error() says why. */

#include <stdint.h>
#include <wchar.h>

#include <vulkan/vulkan_core.h>

#ifdef SHARD_DLSS_BUILD
    #define SHARD_DLSS_API __declspec(dllexport)
#else
    #define SHARD_DLSS_API
#endif

/* Raised when anything below changes : the engine refuses a DLL of another number */
#define SHARD_DLSS_VERSION 1

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ShardDlssImage {
    VkImage image;
    VkImageView view;
    VkFormat format;
    VkImageAspectFlags aspect;
} ShardDlssImage;

typedef struct ShardDlssPaths {
    const wchar_t* data;        /* a folder NGX may write its logs and files in */
    const wchar_t* library;     /* the folder of nvngx_dlssd.dll */
} ShardDlssPaths;

typedef struct ShardDlssFrame {
    /* The inputs, at the render size, in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL */
    ShardDlssImage color;               /* noisy linear HDR */
    ShardDlssImage depth;               /* hardware depth, 1 at the near plane */
    ShardDlssImage motion;
    ShardDlssImage diffuseAlbedo;
    ShardDlssImage specularAlbedo;
    ShardDlssImage normalRoughness;     /* world normal, roughness in alpha */
    ShardDlssImage specularDistance;    /* from the surface seen to what its reflection ray met */
    /* At the output size, in VK_IMAGE_LAYOUT_GENERAL */
    ShardDlssImage output;

    float jitter[2];            /* how far the picture moved within its pixel, in render pixels, rows as they are stored */
    float motionScale[2];       /* from the motion texture to render pixels, pointing at the previous frame */
    float worldToView[16];      /* row major, row vectors */
    float viewToClip[16];       /* without the jitter, clip y growing towards the first row */
    int32_t reset;              /* 1 : nothing of the previous frames may be used */
} ShardDlssFrame;

typedef enum ShardDlssQuality {
    SHARD_DLSS_DLAA = 0,
    SHARD_DLSS_QUALITY = 1,
    SHARD_DLSS_BALANCED = 2,
    SHARD_DLSS_PERFORMANCE = 3,
    SHARD_DLSS_ULTRA_PERFORMANCE = 4
} ShardDlssQuality;

SHARD_DLSS_API uint32_t ShardDlss_Version(void);
SHARD_DLSS_API const char* ShardDlss_Error(void);

/* What NGX asks to have enabled. Call before the instance and the device are created. The array belongs to NGX. */
SHARD_DLSS_API int ShardDlss_InstanceExtensions(const ShardDlssPaths* paths, const VkExtensionProperties** extensions, uint32_t* count);
SHARD_DLSS_API int ShardDlss_DeviceExtensions(const ShardDlssPaths* paths, VkInstance instance, VkPhysicalDevice physicalDevice,
    const VkExtensionProperties** extensions, uint32_t* count);

/* Fails when the GPU or its driver has no Ray Reconstruction */
SHARD_DLSS_API int ShardDlss_Init(const ShardDlssPaths* paths, VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device,
    PFN_vkGetInstanceProcAddr getInstanceProcAddr, PFN_vkGetDeviceProcAddr getDeviceProcAddr);
SHARD_DLSS_API void ShardDlss_Shutdown(VkDevice device);

/* The command buffer is recording, outside a rendering. null on failure. */
SHARD_DLSS_API void* ShardDlss_Create(VkDevice device, VkCommandBuffer commandBuffer, uint32_t renderWidth, uint32_t renderHeight,
    uint32_t outputWidth, uint32_t outputHeight, ShardDlssQuality quality);
/* Once the GPU is done with every command that used it */
SHARD_DLSS_API void ShardDlss_Release(void* feature);

/* Records the denoising and upscaling. It leaves every image in the layout it was given in, but the command buffer's pipeline and descriptor bindings changed. */
SHARD_DLSS_API int ShardDlss_Evaluate(VkCommandBuffer commandBuffer, void* feature, const ShardDlssFrame* frame);

#ifdef __cplusplus
}
#endif

#endif
