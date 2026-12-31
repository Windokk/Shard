#pragma once

#include <atomic>
#include <mutex>
#include <vector>
#include <memory>
#include <limits>
#include <algorithm>
#include <array>

#include "engine/renderer/rhi/resources/mesh/lightmap_uv.hpp"
#include "engine/core/color.hpp"

#include "engine/assets/vfs/filesystem.hpp"

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/glm.hpp>
#include <glm/gtx/vector_angle.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_precision.hpp>
#include <string>

#include "engine/renderer/rhi/pipelines/pipeline.hpp"

#include <ufbx/ufbx.h>

#include "engine/renderer/rhi/surface_draw.hpp"

namespace Shard::Engine::Rendering {

    struct SubMesh {
        size_t indexOffset;
        size_t indexCount;
        size_t vertexCount;
        uint32_t materialIndex = 0;
        glm::vec3 boundsMin = glm::vec3(0);
        glm::vec3 boundsMax = glm::vec3(0);
        // UV units per meter of surface, 0 when unknown. Texture streaming picks mips from it. Not stored in cooked files.
        float uvDensity = 0.0f;
    };

    inline constexpr size_t kMaxSubMeshTriangles = 32768;

    class Material;
    class CommandBuffer;
    class Mesh;
    class Pipeline;
    class VertexLayout;
    struct InstanceDraw;

    // The bone matrices of a skinned object, shared by every draw command of it. The renderer packs the palettes of the frame into one GPU buffer
    // (`gpuOffset` : the first matrix of this one, set when it does) and the shaders skin the vertices from it. `revision` changes with the bones, so a
    // pass that caches its output (shadow maps) draws again.
    struct SkinPalette
    {
        std::vector<glm::mat4> bones;
        uint32_t gpuOffset = 0;
        uint64_t revision = 0;

        std::vector<glm::mat4> previousBones;
        uint32_t previousGpuOffset = 0;
        bool moving = false;
    };

    // The pages of tiles 1 to 3 of a tiled lightmap, all zero when the mesh is not tiled. Tile 0 is the lightmap handle itself.
    using LightmapTileHandles = std::array<uint64_t, 3>;

    class StorageBuffer;

    struct DrawCommand
    {
        uint32_t indexOffset;
        uint32_t indexCount;
        uint32_t vertexCount;

        std::shared_ptr<Mesh> mesh;
        std::shared_ptr<Material> material;
        glm::mat4 modelMatrix;

        glm::mat4 previousModelMatrix = glm::mat4(1.0f);
        bool hasPreviousModel = false;

        // Set for a skinned mesh that is posed : the draw uses the "SKINNED" variant of its shader and reads its bones from the palette
        std::shared_ptr<SkinPalette> skin;

        // Set for the tiles of a tiled surface : the draw uses the "TILED_SURFACE" variant of its shader and draws one instance of the mesh (a grid) per tile
        std::shared_ptr<const SurfaceDraw> surface;
        bool surfaceAround = false;     // the tiles of every direction (the shadow list) rather than those in the camera's frustum

        // Set for an instance batch : the draw uses the "INSTANCED" variant of its shader and draws one instance per transform
        std::shared_ptr<const InstanceDraw> instances;
        uint16_t instanceSubmesh = 0;
        uint8_t instanceLod = 0;        // above 0 : `mesh` is a lower level of detail, drawn only with the instances culled for it
        int32_t instanceArgs = -1;      // the draw's slot in the indirect arguments of the view being prepared (InstanceCullingManager)
        bool instanceBillboard = false; // the level is a baked billboard : instancing.glsl turns each instance to face the camera

        glm::vec3 boundsMin = glm::vec3(0);
        glm::vec3 boundsMax = glm::vec3(0);

        uint32_t objectID;
        uint32_t modelID;

        bool fullscreenTri = false;

        uint32_t proceduralVertexCount = 0;
        uint32_t instanceCount = 1;

        bool bindCameraState = true;

        uint64_t lightmapHandle = 0;
        glm::vec4 lightmapScaleOffset = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
        LightmapTileHandles lightmapTileHandles{};

        int32_t cullSlot = -1;
        
        uint64_t sortKey = 0;
        uint64_t commandID;
        // Counts written by the GPU : 4 words (vertex, instance, firstVertex, firstInstance) for a procedural draw, 5 for a mesh draw
        std::shared_ptr<StorageBuffer> indirectArgs;
        uint32_t indirectOffset = 0;
    };

    // Use everywhere a commandID is built. Do not pack or truncate the values by hand.
    inline uint64_t MakeCommandID(uint64_t meshAssetID, uint64_t componentID, uint64_t submeshID)
    {
        // Each value goes through the whole of splitmix64 before the next one comes in : mesh assets and components are numbered one after
        // the other, and with a lighter mix one difference made up for the other, two draws then having one id
        auto mix = [](uint64_t x) {
            x += 0x9e3779b97f4a7c15ULL;
            x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
            x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
            return x ^ (x >> 31);
        };
        return mix(mix(mix(meshAssetID) ^ componentID) ^ submeshID);
    }

    // A node of the model's hierarchy (bones and what they hang from). The local rest transform is in meters, so that a pose built
    // from these nodes lands in the mesh's own space.
    struct MeshSkinNode
    {
        std::string name;
        int32_t parent = -1;
        glm::vec3 translation = glm::vec3(0.0f);
        glm::quat rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        glm::vec3 scale = glm::vec3(1.0f);
    };

    // What a skinned FBX adds to its mesh. joints/weights are per vertex of the mesh, in the order of its vertex buffer (4 influences,
    // weights summing to 1). A joint is a node (jointNodes) with its inverse bind matrix, in the mesh's space.
    struct MeshSkin
    {
        std::vector<glm::u16vec4> joints;
        std::vector<glm::vec4> weights;
        std::vector<MeshSkinNode> nodes;
        std::vector<int32_t> jointNodes;
        std::vector<glm::mat4> inverseBind;
    };

    struct MeshCPUData
    {
        bool success = false;
        std::vector<uint8_t> vertices;
        std::vector<uint32_t> indices;
        std::vector<SubMesh> submeshes;
        VertexLayout layout;
        glm::vec3 boundsMin = glm::vec3(std::numeric_limits<float>::max());
        glm::vec3 boundsMax = glm::vec3(std::numeric_limits<float>::lowest());
        std::shared_ptr<MeshSkin> skin;     // null for a mesh that is not skinned
        uint32_t lightmapTiles = 1;
    };

    MeshCPUData BuildMeshCPUDataFromFBX(const ufbx_mesh *ufbx_mesh, double scene_unit_meters,
        ufbx_material_list& ufbx_mats, ufbx_node* mesh_node, COL_RGBA vertexColor = COL_RGBA(0.99f,0.06f,0.75f,1.0f));

    // The vertices of a skinned mesh as the GPU skins them : each vertex gets its 4 joints and 4 weights after its own bytes (as floats, so every backend
    // reads them the same way), at the attribute locations kSkinJointsLocation and kSkinWeightsLocation. A mesh that has no skin, or whose skin does not
    // cover its vertices, comes back as it was.
    constexpr uint32_t kSkinJointsLocation = 6;
    constexpr uint32_t kSkinWeightsLocation = 7;
    MeshCPUData AddGpuSkin(MeshCPUData data, const std::vector<glm::u16vec4>& joints, const std::vector<glm::vec4>& weights);
    inline MeshCPUData AddGpuSkin(MeshCPUData data)
    {
        if (!data.skin) return data;
        const std::shared_ptr<MeshSkin> skin = data.skin;
        return AddGpuSkin(std::move(data), skin->joints, skin->weights);
    }

    // Every mesh of the scene in one mesh : the material slots follow one another (the slots of the first mesh, then those of the second...),
    // and a skinned scene brings its skeleton and skin weights along.
    MeshCPUData BuildMeshCPUDataFromScene(const ufbx_scene* scene, COL_RGBA vertexColor = COL_RGBA(0.99f,0.06f,0.75f,1.0f), const LightmapDensities& densities = {});

    MeshCPUData DecodeMeshFile(const Filesystem::Path& path);
    MeshCPUData DecodeMeshBytes(const std::vector<uint8_t>& bytes, bool cooked, const LightmapDensities& densities = {});

    void ComputeUVDensities(MeshCPUData& data);

    struct MeshCPUCopy
    {
        std::vector<uint8_t> vertices;
        std::vector<uint32_t> indices;
    };

    class Mesh : public std::enable_shared_from_this<Mesh>
    {
        public:

            static std::shared_ptr<Mesh> Create();

            virtual void Create(std::vector<uint8_t> vertices, std::vector<uint32_t> indices, const VertexLayout& layout) = 0;

            virtual void CreateFromFBX(const ufbx_mesh *ufbx_mesh, double scene_unit_meters,
                ufbx_material_list& ufbx_mats, ufbx_node* mesh_node, COL_RGBA vertexColor = COL_RGBA(0.99f,0.06f,0.75f,1.0f)) = 0;

            virtual void CreateFromData(const MeshCPUData& data) = 0;

            virtual ~Mesh() = default;

            uint32_t GetLightmapTiles() const { return m_LightmapTiles; }

            int SubMeshesCount() const { return static_cast<int>(m_Submeshes.size()); }
            const std::vector<SubMesh>& GetSubMeshes() const { return m_Submeshes; }

            size_t GetMaterialSlotCount() const
            {
                size_t slots = 1;
                for (const SubMesh& submesh : m_Submeshes)
                    slots = std::max<size_t>(slots, (size_t)submesh.materialIndex + 1);
                return slots;
            }

            size_t GetIndexCount() const { return m_IndexCount; }
            size_t GetVertexCount() const { return m_VertexCount; }

            std::shared_ptr<const MeshCPUCopy> AcquireCPUData();

            const glm::vec3 GetBoundsMax() const { return m_BoundsMax; }
            const glm::vec3 GetBoundsMin() const { return m_BoundsMin; }

            // `skin` : the bones of a posed skinned mesh (see SkinPalette). Its draws get the bounds of the mesh grown, since the pose moves the vertices.
            std::vector<DrawCommand> CreateDrawCommands(const glm::mat4& worldMatrix, int objectID, int modelID, std::vector<std::shared_ptr<Material>> mats,
                uint64_t lightmapHandle = 0, const glm::vec4& lightmapScaleOffset = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f),
                const std::shared_ptr<SkinPalette>& skin = nullptr, const LightmapTileHandles& lightmapTileHandles = {});

            // The vertices carry joints and weights (AddGpuSkin) : the mesh can be drawn skinned
            bool IsSkinnable() const
            {
                for (const VertexElement& element : m_VertexLayout.GetElements())
                    if (element.location == kSkinJointsLocation) return true;
                return false;
            }

            void SetAssetID(Filesystem::AssetID assetID) {
                m_AssetID = assetID;
            }

            Filesystem::AssetID GetAssetID() {
                return m_AssetID;
            }

            const VertexLayout& GetVertexLayout() const { return m_VertexLayout; }

            // A mesh without its buffers keeps its bounds, submeshes and counts, and is not drawn
            bool IsResident() const { return m_Resident.load(std::memory_order_acquire); }
            size_t GetGpuByteSize() const { return m_VertexCount * m_VertexLayout.GetStride() + m_IndexCount * sizeof(uint32_t); }
            bool Evict();
            bool Restore(const MeshCPUData& data);
            static uint64_t GetResidencyRevision() { return s_ResidencyRevision.load(std::memory_order_relaxed); }

            // The skeleton and weights an FBX brought, null when the mesh is not skinned. The mesh is drawn in its bind pose either way.
            void SetSkin(std::shared_ptr<const MeshSkin> skin) { m_Skin = std::move(skin); }
            const std::shared_ptr<const MeshSkin>& GetSkin() const { return m_Skin; }

        protected:

            std::shared_ptr<const MeshSkin> m_Skin;

            Filesystem::AssetID m_AssetID;

            std::vector<SubMesh> m_Submeshes;
            uint32_t m_LightmapTiles = 1;
            std::vector<uint8_t> m_Vertices;
            std::vector<uint32_t> m_Indices;
            size_t m_VertexCount = 0;
            size_t m_IndexCount = 0;

            void FinishCPUData();

            virtual bool ReadBackCPUData(MeshCPUCopy& out) { (void)out; return false; }

            virtual void ReleaseBuffers() {}
            virtual void UploadBuffers(std::vector<uint8_t> vertices, std::vector<uint32_t> indices) { (void)vertices; (void)indices; }

            std::atomic<bool> m_Resident{true};
            static inline std::atomic<uint64_t> s_ResidencyRevision{0};
            
            VertexLayout m_VertexLayout;

            glm::vec3 m_BoundsMin = glm::vec3(std::numeric_limits<float>::max());
            glm::vec3 m_BoundsMax = glm::vec3(std::numeric_limits<float>::lowest());

        private:

            std::mutex m_CPUMutex;
            std::shared_ptr<MeshCPUCopy> m_KeptCPU;
            std::weak_ptr<MeshCPUCopy> m_ReadBackCPU;

        public:

            int m_MaterialsSlots = 0;
    };
}
