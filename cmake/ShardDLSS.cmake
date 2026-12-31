# NVIDIA DLSS Ray Reconstruction, for the path-traced pipeline. Off by default : the SDK is under the NVIDIA RTX SDKs licence, which does not allow it under
# an open source licence, and Shard is GPLv3. Developer builds only : do not distribute what is built with it. The SDK stays outside this repository.
# The engine is built as usual ; the one part that sees the SDK is shard_dlss.dll (src/dlss_bridge), built with MSVC and loaded at run time.

option(SHARD_DLSS "DLSS Ray Reconstruction (NVIDIA RTX SDKs licence : developer builds only, never distribute)" OFF)
set(SHARD_DLSS_SDK "${Shard_SOURCE_DIR}/../DLSS" CACHE PATH "Checkout of github.com/NVIDIA/DLSS (include, lib/Windows_x86_64)")
set(SHARD_DLSS_GENERATOR "Visual Studio 17 2022" CACHE STRING "The MSVC generator the DLSS bridge is built with")

set(SHARD_DLSS_ENABLED OFF)
if(SHARD_DLSS)
    if(NOT WIN32)
        message(WARNING "SHARD_DLSS is for Windows : not built")
    else()
        get_filename_component(_dlss_sdk "${SHARD_DLSS_SDK}" ABSOLUTE)
        foreach(_file include/nvsdk_ngx_helpers_dlssd_vk.h lib/Windows_x86_64/x64/nvsdk_ngx_s.lib lib/Windows_x86_64/rel/nvngx_dlssd.dll)
            if(NOT EXISTS "${_dlss_sdk}/${_file}")
                message(FATAL_ERROR "SHARD_DLSS : ${_dlss_sdk}/${_file} is missing. Point SHARD_DLSS_SDK at a checkout of github.com/NVIDIA/DLSS.")
            endif()
        endforeach()
        set(SHARD_DLSS_ENABLED ON)

        include(ExternalProject)
        ExternalProject_Add(ShardDlssBridge
            SOURCE_DIR "${Shard_SOURCE_DIR}/src/dlss_bridge"
            BINARY_DIR "${CMAKE_BINARY_DIR}/dlss_bridge"
            CMAKE_GENERATOR "${SHARD_DLSS_GENERATOR}"
            CMAKE_GENERATOR_PLATFORM x64
            CMAKE_ARGS
                "-DSHARD_DLSS_SDK=${_dlss_sdk}"
                "-DSHARD_VULKAN_HEADERS=${Shard_SOURCE_DIR}/submodules/Vulkan-Headers/include"
                "-DSHARD_OUTPUT_DIR=${OUTPUT_DIR}"
            BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --config Release
            INSTALL_COMMAND ""
            BUILD_ALWAYS ON)
    endif()
endif()
