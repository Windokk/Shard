# NVIDIA RTXDI (ReSTIR DI and GI), for the path-traced pipeline. Off by default : the library is under the NVIDIA RTX SDKs licence, which does not allow it under
# an open source licence, and Shard is GPLv3. Developer builds only : do not distribute what is built with it. The library stays outside this repository.
# What is used of it : the C++ contexts (parameters and buffer layouts) and the HLSL headers, unmodified, which the engine's Slang shaders include.

option(SHARD_RTXDI "ReSTIR DI and GI (NVIDIA RTX SDKs licence : developer builds only, never distribute)" OFF)
set(SHARD_RTXDI_SDK "${Shard_SOURCE_DIR}/../RTXDI-Library" CACHE PATH "Checkout of github.com/NVIDIA-RTX/RTXDI-Library (Include, Source)")

set(SHARD_RTXDI_ENABLED OFF)
if(SHARD_RTXDI)
    get_filename_component(SHARD_RTXDI_ROOT "${SHARD_RTXDI_SDK}" ABSOLUTE)
    foreach(_file Include/Rtxdi/DI/ReSTIRDI.h Include/Rtxdi/GI/ReSTIRGI.h Source/ReSTIRDI.cpp)
        if(NOT EXISTS "${SHARD_RTXDI_ROOT}/${_file}")
            message(FATAL_ERROR "SHARD_RTXDI : ${SHARD_RTXDI_ROOT}/${_file} is missing. Point SHARD_RTXDI_SDK at a checkout of github.com/NVIDIA-RTX/RTXDI-Library.")
        endif()
    endforeach()
    set(SHARD_RTXDI_ENABLED ON)

    add_library(ShardRtxdi STATIC
        ${SHARD_RTXDI_ROOT}/Source/ReSTIRDI.cpp
        ${SHARD_RTXDI_ROOT}/Source/ReSTIRGI.cpp
        ${SHARD_RTXDI_ROOT}/Source/RtxdiUtils.cpp)
    target_include_directories(ShardRtxdi SYSTEM PUBLIC ${SHARD_RTXDI_ROOT}/Include)
    if(NOT MSVC)
        target_compile_options(ShardRtxdi PRIVATE -w)
    endif()
endif()

# Puts the library's shader headers and the engine's passes next to the engine's shaders of `resourcesTarget`'s output, or removes them when the option is off.
# They are not in resources/ : the source tree's shaders compile without the library.
function(shard_rtxdi_shaders resourcesTarget)
    set(shaders "${CMAKE_BINARY_DIR}/engine_resources/shaders/compute/rtxdi")
    if(SHARD_RTXDI_ENABLED)
        add_custom_command(TARGET ${resourcesTarget} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${SHARD_RTXDI_ROOT}/Include/Rtxdi ${shaders}/Rtxdi
            COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${Shard_SOURCE_DIR}/src/engine/renderer/features/raytracing/rtxdi ${shaders}
            VERBATIM)
    else()
        add_custom_command(TARGET ${resourcesTarget} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -rf ${shaders} ${CMAKE_BINARY_DIR}/engine_resources/shaders_spv/compute/rtxdi
            VERBATIM)
    endif()
endfunction()
