#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "raytrace_scene.hpp"

#include "engine/renderer/features/tiled_surface/tiled_surface_renderer.hpp"
#include "engine/renderer/rhi/render_snapshot.hpp"
#include "engine/renderer/rhi/resources/acceleration/instanced_scene.hpp"

namespace Shard::Engine::Rendering {
    class ComputePipeline;
    class ComputeShader;
    class Framebuffer;
    class Renderer;
    class Shader;
    class StorageBuffer;
}

namespace Shard::Engine::Rendering::Raytracing {

    // What a hit needs to read its triangle : one per submesh of a model, at the instance custom index + the geometry index.
    // std430 twin of TracedGeometry in shaders/common/traced_hit.glsl.
    struct GPUTracedGeometry
    {
        glm::uvec2 vertices{0};         // device address of the vertices
        glm::uvec2 indices{0};          // of the submesh's first index
        uint32_t stride = 0;            // of a vertex, in 32-bit words, as are the offsets
        uint32_t normalOffset = 0;      // ~0 : the mesh has no such attribute
        uint32_t uvOffset = 0;
        uint32_t tangentOffset = 0;
        uint32_t material = 0;
        uint32_t square = ~0u;          // of the atlas where the surface's look is baked. ~0 : the material's parameters say it
        glm::uvec2 grid{0};             // with a square : the vertices of the tile's grid, (u, v) first
        uint32_t gridStride = 0;        // in 32-bit words
        uint32_t flags = 0;             // kTracedListsEmitters
    };

    // GPUTracedGeometry::flags : the geometry's triangles are in the list of emitters, which a path tracer samples
    constexpr uint32_t kTracedListsEmitters = 1u;

    // An emissive triangle of an instance, in render space. std430 twin of Emitter in shaders/compute/pt/pt_scene.slang.
    struct GPUTracedEmitter
    {
        glm::vec4 v0{0.0f};             // w : the share of the power up to this triangle included, the CDF a random number is looked up in
        glm::vec4 v1{0.0f};
        glm::vec4 v2{0.0f};
        glm::vec4 emission{0.0f};       // w : its luminance
    };
    static_assert(sizeof(GPUTracedEmitter) == 64, "GPUTracedEmitter must match the std430 array stride of its Slang twin");
    static_assert(sizeof(GPUTracedGeometry) == 56, "GPUTracedGeometry must match the std430 array stride of its GLSL twin");

    // std430 twin of SkinJob in shaders/compute/traced/skin.comp
    struct GPUSkinJob
    {
        glm::uvec2 source{0};
        glm::uvec2 target{0};
        uint32_t sourceStride = 0;
        uint32_t jointsOffset = 0;
        uint32_t weightsOffset = 0;
        uint32_t uvOffset = 0;
        uint32_t normalOffset = 0;
        uint32_t tangentOffset = 0;
        uint32_t boneOffset = 0;
        uint32_t vertexCount = 0;
    };
    static_assert(sizeof(GPUSkinJob) == 48, "GPUSkinJob must match the std430 array stride of its GLSL twin");

    // The snapshot's meshes and the tiled surfaces as an InstancedScene, with the geometry and material tables its hits are read through
    // (docs/design/path-tracing.md, step 1). Posed skinned meshes are skinned again into buffers of the scene, and tiles are computed into them.
    // What a tiled surface looks like is its shader's to say (a terrain mixes its layers there) : each tile is drawn once with it, flat, into a square of
    // an atlas that the hits read.
    // Not in it : the instances the GPU generates (InstanceSet::field). Instances do not sway.
    class TracedScene
    {
        public:

            struct Stats
            {
                InstancedScene::Stats structures;
                uint32_t geometries = 0, materials = 0;
                uint32_t posed = 0, skinnedNow = 0;             // posed meshes, those skinned by the last Update
                uint32_t tiles = 0, bakedNow = 0;
                uint32_t surfaced = 0, surfacedNow = 0;         // tiles with their look in the atlas, those drawn into it by the last Update
                uint64_t atlasBytes = 0;
                uint32_t generatedBatches = 0, notResident = 0; // proxies left out
                uint32_t batches = 0;                           // of instances, which the raster draws coarser at distance and sways
                uint32_t emitters = 0, unlistedEmitters = 0;    // emissive triangles in the list, and those that did not fit in it
                uint64_t tableBytes = 0, deformedBytes = 0;
                double cpuMilliseconds = 0.0;                   // of the last Update
            };

            TracedScene();
            ~TracedScene();

            // False : the GPU or the backend has no ray queries
            bool IsSupported() const { return m_Structures != nullptr; }

            // On the graphics thread, once a frame. False : there is nothing to trace.
            // `lighting` : what a path tracer needs besides, the list of emitters and the state hash.
            bool Update(Renderer& renderer, const RenderSnapshot& snapshot, bool lighting = false);

            // The binding points of the storage buffers, the acceleration structure included, and the texture units of the atlas
            void Bind(uint32_t structure, uint32_t geometries, uint32_t materials, uint32_t surfaceColor, uint32_t surfaceNormal) const;

            // With Update's `lighting` : the list of emissive triangles, how many it holds and what they add up to (luminance times area)
            void BindEmitters(uint32_t binding) const;
            uint32_t GetEmitterCount() const { return m_Stats.emitters; }
            float GetEmitterPower() const { return m_EmitterPower; }

            // With Update's `lighting` : changes whenever what a ray could see does (instances, shapes, materials, looks of tiles)
            uint64_t GetStateHash() const { return m_StateHash; }

            const Stats& GetStats() const { return m_Stats; }

        private:

            // Where the vertices of a model are and how they are laid out
            struct Vertices
            {
                uint64_t address = 0;
                uint32_t stride = 0, normalOffset = 0, uvOffset = 0, tangentOffset = 0;     // in 32-bit words
            };

            struct Posed
            {
                std::shared_ptr<InstancedScene::VertexBuffer> vertices;
                std::shared_ptr<const std::vector<glm::mat4>> bones;    // those the vertices were skinned with
                const Mesh* mesh = nullptr;
                uint64_t revision = 0, used = 0;
            };

            struct Tile
            {
                std::shared_ptr<InstancedScene::VertexBuffer> vertices;
                uint32_t square = ~0u;      // of the atlas
                uint64_t look = 0;          // the material's when the square was drawn
                uint64_t used = 0;
            };

            using ModelKey = std::pair<const Mesh*, std::vector<const Material*>>;

            uint32_t MaterialIndex(const std::shared_ptr<Material>& material);
            // Appends the model and its geometry records
            uint32_t AddModel(InstancedScene::Model model, const std::vector<std::shared_ptr<Material>>& materials, const Vertices& vertices, uint64_t indices);
            // ~0u : the mesh cannot be traced
            uint32_t ModelIndex(const MeshProxy& proxy);
            uint32_t PosedModel(const MeshProxy& proxy);
            void AddTiles(const TiledSurface::TracedTiles& tiles);
            // Room for `tiles` squares. A new atlas is empty : every tile is drawn into it again.
            void PrepareAtlas(size_t tiles);
            // The shader that draws a tile of this material into the atlas, null when the surface cannot be drawn there
            std::shared_ptr<Shader> SurfaceShader(const std::shared_ptr<Material>& material) const;
            // The tiles of `records`, each into the square its record names
            void DrawSurfaces(const TiledSurface::TracedTiles& tiles, const std::vector<TiledSurface::TileInstance>& records, Shader& shader);
            void Skin(Renderer& renderer);
            // The emissive triangles of the instances, and the geometries flagged as listed. Before the geometry table is uploaded.
            void ListEmitters();
            uint64_t HashState() const;
            bool LoadShaders(Renderer& renderer);
            void Upload(std::shared_ptr<StorageBuffer>& buffer, std::vector<uint8_t>& uploaded, const void* data, size_t size);

            std::shared_ptr<InstancedScene> m_Structures;

            // Filled anew by each Update, kept to reuse their memory
            std::vector<InstancedScene::Model> m_Models;
            std::vector<uint32_t> m_FirstGeometry;      // per model
            std::vector<InstancedScene::Instance> m_Instances;
            std::vector<GPUTracedGeometry> m_Geometries;
            std::vector<GPUMaterial> m_Materials;
            std::map<ModelKey, uint32_t> m_ModelIndices;
            std::unordered_map<const Material*, uint32_t> m_MaterialIndices;
            ModelKey m_Key;
            std::vector<GPUSkinJob> m_SkinJobs;
            std::vector<glm::mat4> m_Bones;

            std::unordered_map<uint64_t, Posed> m_Posed;    // by proxy key
            std::unordered_map<uint64_t, Tile> m_Tiles;     // by shape
            uint64_t m_Update = 0;

            static constexpr uint32_t kSquare = 64;         // texels of a side : TRACED_SQUARE in shaders/common/traced_hit.glsl
            // Triangles beyond this stay out of the list : the paths that hit them still see their light, with more noise
            static constexpr uint32_t kMaxEmitters = 1u << 16;
            struct EmitterMesh
            {
                std::shared_ptr<const MeshCPUCopy> cpu;
                uint64_t used = 0;
            };
            std::unordered_map<const Mesh*, EmitterMesh> m_EmitterMeshes;
            std::vector<GPUTracedEmitter> m_Emitters;
            std::shared_ptr<StorageBuffer> m_EmitterBuffer;
            std::vector<uint8_t> m_UploadedEmitters;
            float m_EmitterPower = 0.0f;
            uint64_t m_StateHash = 0;
            uint64_t m_Looks = 0;                           // tiles drawn into the atlas, since the start

            std::shared_ptr<Framebuffer> m_Atlas;           // albedo and roughness, world normal and metallic
            uint32_t m_SquaresPerSide = 0;
            std::vector<uint32_t> m_FreeSquares;
            bool m_AtlasIsNew = false;                      // to be cleared by its first draw
            std::shared_ptr<StorageBuffer> m_SurfaceRecords;
            glm::vec3 m_Eye{0.0f};                          // the camera, in render space

            Renderer* m_Renderer = nullptr;                 // of the Update under way
            std::shared_ptr<ComputeShader> m_SkinShader, m_BakeShader;
            std::shared_ptr<ComputePipeline> m_SkinPipeline, m_BakePipeline;
            std::shared_ptr<StorageBuffer> m_GeometryBuffer, m_MaterialBuffer, m_BoneBuffer, m_JobBuffer, m_RecordBuffer;
            std::vector<uint8_t> m_UploadedGeometries, m_UploadedMaterials;
            Stats m_Stats;
    };

}
