# NVIDIA RTXGI-DDGI (submodules/RTXGI-DDGI) : the probe update of the "rtxgi" GI model. What is used of it : the C++ volume descriptor (rtxgi-sdk/src) and the HLSL probe shaders, unmodified.
# Its licence (NVIDIA RTX SDKs) does not allow the SDK under an open source licence, and Shard is GPLv3 : build what you distribute with -DSHARD_RTXGI=OFF.

option(SHARD_RTXGI "Build the NVIDIA RTXGI-DDGI global illumination model (NVIDIA RTX SDKs licence)" ON)

set(SHARD_RTXGI_SDK "${Shard_SOURCE_DIR}/submodules/RTXGI-DDGI/rtxgi-sdk")
set(SHARD_RTXGI_ENABLED ${SHARD_RTXGI})
if(SHARD_RTXGI AND NOT EXISTS "${SHARD_RTXGI_SDK}/include/rtxgi/ddgi/DDGIVolume.h")
    message(STATUS "submodules/RTXGI-DDGI is not checked out : the rtxgi GI model is not built")
    set(SHARD_RTXGI_ENABLED OFF)
endif()

# The CPU side of the SDK, without its D3D12 and Vulkan backends : the engine drives the GPU through its own RHI
if(SHARD_RTXGI_ENABLED)
    add_library(ShardRTXGI STATIC
        ${SHARD_RTXGI_SDK}/src/Math.cpp
        ${SHARD_RTXGI_SDK}/src/ddgi/DDGIVolume.cpp)
    target_include_directories(ShardRTXGI SYSTEM PUBLIC ${SHARD_RTXGI_SDK}/include)
    # Coordinate system 2 : right handed, Y up
    target_compile_definitions(ShardRTXGI PUBLIC RTXGI_DDGI_RESOURCE_MANAGEMENT=0 RTXGI_COORDINATE_SYSTEM=2 RTXGI_DDGI_USE_SHADER_CONFIG_FILE=0)
    if(NOT MSVC)
        # The SDK's headers use size_t without including it (MSVC brings it in)
        target_compile_options(ShardRTXGI PRIVATE -w "SHELL:-include cstddef" "SHELL:-include cstring")
    endif()
endif()

# Puts the SDK's shaders and the engine's wrappers of them next to the engine's shaders of `resourcesTarget`'s output, or removes them when the option is off.
# They are not in resources/ : the source tree's shaders compile without the submodule.
function(shard_rtxgi_shaders resourcesTarget)
    set(shaders "${CMAKE_BINARY_DIR}/engine_resources/shaders")
    if(SHARD_RTXGI_ENABLED)
        add_custom_command(TARGET ${resourcesTarget} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${SHARD_RTXGI_SDK}/shaders ${shaders}/rtxgi-sdk/shaders
            COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${SHARD_RTXGI_SDK}/include ${shaders}/rtxgi-sdk/include
            COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${Shard_SOURCE_DIR}/src/engine/renderer/features/gi/rtxgi/shaders ${shaders}/compute/rtxgi
            VERBATIM)
    else()
        add_custom_command(TARGET ${resourcesTarget} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -rf ${shaders}/rtxgi-sdk ${shaders}/compute/rtxgi
            VERBATIM)
    endif()
endfunction()
