#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

namespace Shard::Engine::Rendering {

    class Mesh;

    // Hardware acceleration structures for the path tracer (docs/design/path-tracing.md), for GL_EXT_ray_query shaders (Vulkan only) : one bottom level per mesh, one
    // top level instance per drawn object. The triangles stay in the meshes' own vertex and index buffers, which a shader reads through the addresses GetAddresses gives.
    // Vertices a compute shader moves (a posed character, a terrain tile) are in buffers of CreateVertexBuffer instead.
    class InstancedScene
    {
        public:

            // What rays do with a submesh. Tested : the shader is asked about every candidate hit (alpha test).
            enum class Geometry : uint8_t { Skipped = 0, Opaque, Tested };

            // Vertices a compute shader writes through their device address
            class VertexBuffer
            {
                public:
                    virtual ~VertexBuffer() = default;
                    virtual uint64_t GetAddress() const = 0;
                    virtual uint32_t GetSize() const = 0;
                    virtual uint64_t GetId() const = 0;     // never reused
            };

            // What a bottom level is built from. Instances of the same mesh with the same geometries (and the same vertices) share it.
            struct Model
            {
                std::shared_ptr<Mesh> mesh;             // its indices and submeshes, and its vertices when `vertices` is null
                std::vector<Geometry> geometries;       // one per submesh : a hit's geometry index is the submesh

                // Vertices of the model's own, positions first, `stride` bytes apart, written by commands recorded before Update
                std::shared_ptr<VertexBuffer> vertices;
                uint32_t stride = 0;
                bool moves = false;                     // written again as time goes : the bottom level is updated in place, and not compacted
                uint64_t revision = 0;                  // a new one says they were written again
            };

            struct Instance
            {
                uint32_t model = 0;             // index in the models
                uint32_t customIndex = 0;       // 24 bits : what a hit reads as the instance custom index
                glm::mat4 transform{1.0f};      // object to world
            };

            // Device addresses of a mesh's buffers
            struct Addresses
            {
                uint64_t vertices = 0;
                uint64_t indices = 0;
            };

            struct Stats
            {
                uint32_t models = 0, pendingModels = 0, compactedModels = 0, instances = 0;
                uint64_t triangles = 0;                 // in the bottom levels, each mesh once
                uint64_t instancedTriangles = 0;        // what the instances add up to
                uint64_t bottomBytes = 0, topBytes = 0, scratchBytes = 0;
            };

            // nullptr : the backend or the GPU has no ray queries (RendererAPI::SupportsRayQuery)
            static std::shared_ptr<InstancedScene> Create();

            virtual ~InstancedScene() = default;

            // False : the mesh is not on the GPU (released by streaming), or has no positions the structures can read
            virtual bool GetAddresses(const Mesh& mesh, Addresses& out) const = 0;

            // nullptr : it cannot be allocated
            virtual std::shared_ptr<VertexBuffer> CreateVertexBuffer(uint32_t size) = 0;

            // Records, in the frame's commands, what makes the structures match. New bottom levels are built over several frames : an instance whose model is not built yet
            // is left out until it is (Stats::pendingModels). A model no longer named is destroyed. False : there is nothing to trace.
            virtual bool Update(const std::vector<Model>& models, const std::vector<Instance>& instances) = 0;

            // Makes the top level the one a shader declares as `layout(binding = N) uniform accelerationStructureEXT` (the binding points of the storage buffers)
            virtual void Bind(uint32_t binding) const = 0;

            virtual Stats GetStats() const = 0;
    };

}
