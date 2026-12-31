find_package(Threads REQUIRED)
add_executable(ShardShaderc ${CMAKE_CURRENT_SOURCE_DIR}/main.cpp)

target_compile_definitions(ShardShaderc PRIVATE BUILD_ENGINE)
target_include_directories(ShardShaderc PRIVATE ${Shard_SOURCE_DIR}/src/)
target_link_libraries(ShardShaderc PRIVATE ShardShaderCompiler Threads::Threads)

set_target_properties(ShardShaderc PROPERTIES
    WIN32_EXECUTABLE FALSE
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

set(SHARD_SHADER_ROOT "${Shard_SOURCE_DIR}/resources/engine_resources/shaders")
set(SHARD_SHADER_OUT "${CMAKE_BINARY_DIR}/engine_resources/shaders_spv")
add_custom_target(ShardShaders
    COMMAND ShardShaderc "${SHARD_SHADER_ROOT}" "${SHARD_SHADER_OUT}" --quiet
    COMMENT "Compiling the shaders to SPIR-V"
    VERBATIM
)
add_dependencies(ShardShaders ShardShaderc)

# The RTXDI passes are only in the build folder too (cmake/ShardRTXDI.cmake)
if(SHARD_RTXDI_ENABLED)
    add_custom_command(TARGET ShardShaders POST_BUILD
        COMMAND ShardShaderc "${CMAKE_BINARY_DIR}/engine_resources/shaders/compute/rtxdi" "${SHARD_SHADER_OUT}/compute/rtxdi" --quiet
        VERBATIM
    )
    add_dependencies(ShardShaders ShardResources)
endif()

# The RTXGI shaders are only in the build folder (cmake/ShardRTXGI.cmake), where ShardResources puts them
if(SHARD_RTXGI_ENABLED)
    add_custom_command(TARGET ShardShaders POST_BUILD
        COMMAND ShardShaderc "${CMAKE_BINARY_DIR}/engine_resources/shaders/compute/rtxgi" "${SHARD_SHADER_OUT}/compute/rtxgi" --quiet
        VERBATIM
    )
    add_dependencies(ShardShaders ShardResources)
endif()
