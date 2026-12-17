file(GLOB_RECURSE EDITOR_SOURCES
  ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp
  ${Shard_SOURCE_DIR}/submodules/imguizmo/ImGuizmo.cpp
  ${Shard_SOURCE_DIR}/submodules/imgui/imgui_demo.cpp
  ${Shard_SOURCE_DIR}/submodules/imgui/imgui.cpp
  ${Shard_SOURCE_DIR}/submodules/imgui/imgui_widgets.cpp
  ${Shard_SOURCE_DIR}/submodules/imgui/imgui_tables.cpp
  ${Shard_SOURCE_DIR}/submodules/imgui/imgui_draw.cpp
  ${Shard_SOURCE_DIR}/submodules/imgui/backends/imgui_impl_sdl3.cpp
  ${Shard_SOURCE_DIR}/submodules/imgui/backends/imgui_impl_opengl3.cpp
  ${Shard_SOURCE_DIR}/submodules/imgui/backends/imgui_impl_vulkan.cpp
)

add_executable(ShardEditor ${EDITOR_SOURCES})

target_compile_definitions(ShardEditor PRIVATE BUILD_ENGINE BUILD_EDITOR IMGUI_IMPL_VULKAN_USE_VOLK)

option(SHARD_IMGUI_ID_CHECK "Editor : log every ImGui ID two items of a frame share" OFF)
if(SHARD_IMGUI_ID_CHECK)
  target_compile_definitions(ShardEditor PRIVATE IMGUI_ENABLE_TEST_ENGINE)
endif()

target_include_directories(ShardEditor PRIVATE
  ${Shard_SOURCE_DIR}/src/
  ${CMAKE_CURRENT_SOURCE_DIR}/third-party/include/
  ${Shard_SOURCE_DIR}/submodules/imgui/
  ${Shard_SOURCE_DIR}/submodules/imguizmo/
)

set_target_properties(ShardEditor PROPERTIES
    ${BUNDLE_ID_OPTION}
    WIN32_EXECUTABLE FALSE
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

target_link_libraries(ShardEditor PRIVATE Engine)
