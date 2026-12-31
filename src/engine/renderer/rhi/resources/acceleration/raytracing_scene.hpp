#pragma once

#include <cstdint>
#include <memory>

namespace Shard::Engine::Rendering {

    class StorageBuffer;

    // Hardware acceleration structures over a triangle buffer, for GL_EXT_ray_query shaders (Vulkan only) : two bottom levels, the static triangles and the moving
    // ones, under one top level. A hit's instance custom index + primitive index is the triangle in the buffer.
    class RaytracingScene
    {
        public:

            struct Triangles
            {
                std::shared_ptr<StorageBuffer> buffer;     // three vec4 per triangle, a corner in each xyz
                uint32_t staticCount = 0;
                uint32_t dynamicCount = 0;                  // stored after the static ones
                uint64_t staticRevision = 0;                // the static part is rebuilt when it changes
                uint64_t dynamicRevision = 0;               // the same for the moving part
                bool opaque = true;                         // false : the shader is asked about every candidate hit (alpha tests)
            };

            // nullptr : the backend or the GPU has no ray queries (RendererAPI::SupportsRayQuery)
            static std::shared_ptr<RaytracingScene> Create();

            virtual ~RaytracingScene() = default;

            // Records, in the frame's commands, the builds of what changed since the last call. False : there is nothing to trace.
            virtual bool Update(const Triangles& triangles) = 0;

            // Makes the top level the one a shader declares as `layout(binding = N) uniform accelerationStructureEXT`. The binding points are those of the storage
            // buffers. Not through a device address : glslang's relaxed Vulkan rules, which every shader here is compiled with, mangle accelerationStructureEXT(uvec2).
            virtual void Bind(uint32_t binding) const = 0;

            virtual uint64_t GetMemoryBytes() const = 0;
    };

}
