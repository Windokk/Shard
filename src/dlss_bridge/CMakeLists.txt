# shard_dlss.dll : built apart from the engine, with MSVC, by cmake/ShardDLSS.cmake
cmake_minimum_required(VERSION 3.28.2)

# NGX's library is built with the static runtime
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

project(ShardDlssBridge LANGUAGES CXX)

set(SHARD_DLSS_SDK "" CACHE PATH "Checkout of github.com/NVIDIA/DLSS")
set(SHARD_VULKAN_HEADERS "" CACHE PATH "Vulkan headers")
set(SHARD_OUTPUT_DIR "" CACHE PATH "Folder of the engine's executables")

find_library(SHARD_VULKAN_LIBRARY NAMES vulkan-1 HINTS "$ENV{VULKAN_SDK}/Lib" REQUIRED)

add_library(shard_dlss SHARED shard_dlss.cpp)
set_target_properties(shard_dlss PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${SHARD_OUTPUT_DIR}")
target_include_directories(shard_dlss SYSTEM PRIVATE "${SHARD_DLSS_SDK}/include" "${SHARD_VULKAN_HEADERS}")
target_link_libraries(shard_dlss PRIVATE "${SHARD_DLSS_SDK}/lib/Windows_x86_64/x64/nvsdk_ngx_s.lib" "${SHARD_VULKAN_LIBRARY}" advapi32 user32)

# NGX looks for the model's library next to the bridge
add_custom_command(TARGET shard_dlss POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SHARD_DLSS_SDK}/lib/Windows_x86_64/rel/nvngx_dlssd.dll" "${SHARD_OUTPUT_DIR}"
    VERBATIM)
