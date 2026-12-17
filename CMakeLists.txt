cmake_minimum_required(VERSION 3.28.2)

project(Shard VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_COLOR_MAKEFILE ON)

if(UNIX)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    set(QT_NO_PRIVATE_MODULE_WARNING ON)
endif()

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif()

# -DOUTPUT_DIR=<dir> keeps the executables and libraries of a second build tree (another checkout state, a side session) out of build/
if(NOT OUTPUT_DIR)
    set(OUTPUT_DIR "${Shard_SOURCE_DIR}/build")
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${OUTPUT_DIR}")

set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${OUTPUT_DIR}")

set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${OUTPUT_DIR}")

foreach(OUTPUTCONFIG Debug Release RelWithDebInfo MinSizeRel)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${OUTPUTCONFIG} "${OUTPUT_DIR}")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_${OUTPUTCONFIG} "${OUTPUT_DIR}")
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY_${OUTPUTCONFIG} "${OUTPUT_DIR}")
endforeach()

configure_file(${Shard_SOURCE_DIR}/src/config.h.in ${CMAKE_BINARY_DIR}/config.h)

include_directories(${CMAKE_BINARY_DIR})

include(${Shard_SOURCE_DIR}/cmake/ShardWarnings.cmake)
include(${Shard_SOURCE_DIR}/cmake/ShardPlugin.cmake)

add_subdirectory(submodules/freetype SYSTEM)

include(${Shard_SOURCE_DIR}/cmake/ShardWasmtime.cmake)

set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(submodules/SDL EXCLUDE_FROM_ALL SYSTEM)
if(UNIX AND NOT APPLE AND TARGET SDL3-shared)
    target_compile_definitions(SDL3-shared PRIVATE posix_spawn_file_actions_addchdir=posix_spawn_file_actions_addchdir_np)
endif()
add_subdirectory(submodules/glm SYSTEM)

set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_PCH OFF CACHE BOOL "" FORCE)
set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
add_subdirectory(submodules/glslang EXCLUDE_FROM_ALL SYSTEM)

set(VK_BOOTSTRAP_VULKAN_HEADER_DIR "${Shard_SOURCE_DIR}/submodules/Vulkan-Headers/include" CACHE FILEPATH "" FORCE)
set(VK_BOOTSTRAP_TEST OFF CACHE BOOL "" FORCE)
set(VK_BOOTSTRAP_INSTALL OFF CACHE BOOL "" FORCE)
set(VK_BOOTSTRAP_DISABLE_WARNINGS ON CACHE BOOL "" FORCE)
add_subdirectory(submodules/vk-bootstrap EXCLUDE_FROM_ALL SYSTEM)
set_target_properties(vk-bootstrap PROPERTIES POSITION_INDEPENDENT_CODE ON)
# Cross-platform deterministic Jolt (no FMA, own sin/cos), and no fused a*b+c in our code, so replays match on Windows and Linux.
option(SHARD_DETERMINISTIC_PHYSICS "Build Jolt in cross platform deterministic mode (same simulation on every platform)" ON)
if(SHARD_DETERMINISTIC_PHYSICS)
    set(CROSS_PLATFORM_DETERMINISTIC ON CACHE BOOL "Cross platform deterministic" FORCE)
    add_compile_definitions(SHARD_DETERMINISTIC_PHYSICS=1)
    if(NOT MSVC)
        add_compile_options(-ffp-contract=off)
    endif()
endif()

# Jolt keeps body positions in double (JPH::RVec3), sizes and velocities stay float. A float is only exact to a mm within ~10 km of the origin.
option(SHARD_DOUBLE_PRECISION_PHYSICS "Build Jolt with double precision positions (large worlds)" ON)
if(SHARD_DOUBLE_PRECISION_PHYSICS)
    set(DOUBLE_PRECISION ON CACHE BOOL "Use double precision math" FORCE)
    add_compile_definitions(SHARD_DOUBLE_PRECISION_PHYSICS=1)
endif()

# Jolt needs RTTI: without it a class deriving from JPH::JobSystemWithBarrier fails to link on Linux (no typeinfo).
set(CPP_RTTI_ENABLED ON CACHE BOOL "" FORCE)
add_subdirectory(submodules/jolt/Build SYSTEM)

file(GLOB COACD_SOURCES CONFIGURE_DEPENDS
    "${Shard_SOURCE_DIR}/submodules/coacd/src/*.cpp"
    "${Shard_SOURCE_DIR}/submodules/coacd/src/btConvexHull/*.cpp"
    "${Shard_SOURCE_DIR}/submodules/coacd/src/quickhull/*.cpp")
list(FILTER COACD_SOURCES EXCLUDE REGEX ".*preprocess.*")
add_library(CoACD STATIC ${COACD_SOURCES} "${Shard_SOURCE_DIR}/submodules/coacd/public/coacd.cpp")
target_include_directories(CoACD PUBLIC "${Shard_SOURCE_DIR}/submodules/coacd/public")
target_include_directories(CoACD PRIVATE "${Shard_SOURCE_DIR}/submodules/coacd/3rd/cdt/CDT/include" "${Shard_SOURCE_DIR}/cmake/coacd_shim")
target_compile_definitions(CoACD PUBLIC COACD_STATIC PRIVATE WITH_3RD_PARTY_LIBS=0 WITH_STD_THREADS=1)
target_compile_features(CoACD PRIVATE cxx_std_20)
set_target_properties(CoACD PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(CoACD PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-w> $<$<CXX_COMPILER_ID:MSVC>:/W0 /bigobj>)
find_package(Threads REQUIRED)
target_link_libraries(CoACD PRIVATE Threads::Threads)

add_subdirectory(src/apps/tools/reflect)

add_subdirectory(src/engine)
add_subdirectory(src/apps/tools/shaderc)
add_subdirectory(src/apps/tools/shardpkg)
add_subdirectory(src/apps/tools/shard_cli)
add_subdirectory(src/apps/tools/asset_validator)
add_subdirectory(src/apps/tools/cooker)
add_subdirectory(src/apps/game)
add_subdirectory(src/apps/editor)
add_subdirectory(src/apps/player)
add_subdirectory(src/apps/headless)

add_custom_target(ShardResources ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${Shard_SOURCE_DIR}/resources/engine_resources ${CMAKE_BINARY_DIR}/engine_resources
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${Shard_SOURCE_DIR}/resources/editor_resources ${CMAKE_BINARY_DIR}/editor_resources
    VERBATIM
)
foreach(_app ShardEditor ShardGame ShardHeadless)
    add_dependencies(${_app} ShardResources)
endforeach()

# The official plugins live in the Shard-Plugins repository. Pointing this at its checkout builds them in this tree, against this engine.
set(SHARD_PLUGINS_DIR "" CACHE PATH "Folder of the Shard-Plugins repository, built along with the engine")
if(SHARD_PLUGINS_DIR)
    add_subdirectory(${SHARD_PLUGINS_DIR} ${CMAKE_BINARY_DIR}/shard_plugins)
endif()

file(READ ${Shard_SOURCE_DIR}/sdk/VERSION SHARD_SDK_VERSION)
string(STRIP "${SHARD_SDK_VERSION}" SHARD_SDK_VERSION)
install(DIRECTORY ${Shard_SOURCE_DIR}/sdk/include/ DESTINATION sdk/include COMPONENT sdk)
install(DIRECTORY ${Shard_SOURCE_DIR}/sdk/cmake/ DESTINATION sdk/cmake COMPONENT sdk)
install(DIRECTORY ${Shard_SOURCE_DIR}/sdk/templates/ DESTINATION sdk/templates COMPONENT sdk)
install(FILES ${Shard_SOURCE_DIR}/sdk/VERSION ${Shard_SOURCE_DIR}/sdk/README.md DESTINATION sdk COMPONENT sdk)
install(TARGETS ShardPkg ShardCli RUNTIME DESTINATION sdk/bin COMPONENT sdk)
add_custom_target(ShardSDKArchive
    COMMAND ${CMAKE_COMMAND} -E rm -rf ${CMAKE_BINARY_DIR}/sdk_stage
    COMMAND ${CMAKE_COMMAND} --install ${CMAKE_BINARY_DIR} --component sdk --prefix ${CMAKE_BINARY_DIR}/sdk_stage
    COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_BINARY_DIR}/sdk_stage ${CMAKE_COMMAND} -E tar cf ${CMAKE_BINARY_DIR}/shard-sdk-${SHARD_SDK_VERSION}.zip --format=zip sdk
    COMMENT "Packing the SDK into shard-sdk-${SHARD_SDK_VERSION}.zip"
    VERBATIM)
add_dependencies(ShardSDKArchive ShardPkg ShardCli)

enable_testing()
add_subdirectory(tests)

shard_enable_warnings(
    ShardCore ShardPlatform ShardAssets ShardWorld ShardPhysics ShardAudio ShardShaderCompiler ShardRHI ShardRenderer ShardEngine
    ShardEditor ShardGame ShardHeadless ShardShaderc ShardPkg ShardCli ShardAssetValidator ShardCooker ShardTests
)