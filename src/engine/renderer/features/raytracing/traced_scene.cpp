#include "traced_scene.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

#include <glm/gtc/matrix_transform.hpp>

#include "engine/renderer/frontend/renderer.hpp"
#include "engine/renderer/rhi/instance_draw.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"
#include "engine/renderer/rhi/pipelines/pipeline.hpp"
#include "engine/renderer/rhi/render_pass.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"
#include "engine/renderer/rhi/resources/texture/texture_array.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/surface_draw.hpp"
#include "engine/world/engine.hpp"

namespace Shard::Engine::Rendering::Raytracing {

    namespace {

        constexpr uint32_t kNone = ~0u;

        // The vertices the scene computes : position, uv, normal, tangent (compute/traced/*.comp)
        constexpr uint32_t kStride = 11, kUVOffset = 3, kNormalOffset = 5, kTangentOffset = 8;

        // In 32-bit words
        uint32_t OffsetOf(const VertexLayout& layout, const char* name)
        {
            for (const VertexElement& element : layout.GetElements())
                if (element.name == name)
                    return element.offset / 4;
            return kNone;
        }

        glm::uvec2 Split(uint64_t address)
        {
            return glm::uvec2(static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32));
        }
    }

    TracedScene::TracedScene() : m_Structures(InstancedScene::Create()) {}

    TracedScene::~TracedScene() = default;

    uint32_t TracedScene::MaterialIndex(const std::shared_ptr<Material>& material)
    {
        const auto [it, added] = m_MaterialIndices.try_emplace(material.get(), static_cast<uint32_t>(m_Materials.size()));
        if (added)
            m_Materials.push_back(ExtractMaterial(material));
        return it->second;
    }

    uint32_t TracedScene::AddModel(InstancedScene::Model model, const std::vector<std::shared_ptr<Material>>& materials, const Vertices& vertices, uint64_t indices)
    {
        const std::vector<SubMesh>& submeshes = model.mesh->GetSubMeshes();
        model.geometries.reserve(submeshes.size());

        const uint32_t first = static_cast<uint32_t>(m_Geometries.size());
        for (const SubMesh& submesh : submeshes)
        {
            const std::shared_ptr<Material>& material = materials[std::min<size_t>(submesh.materialIndex, materials.size() - 1)];

            GPUTracedGeometry geometry;
            geometry.vertices = Split(vertices.address);
            geometry.indices = Split(indices + submesh.indexOffset * sizeof(uint32_t));
            geometry.stride = vertices.stride;
            geometry.normalOffset = vertices.normalOffset;
            geometry.uvOffset = vertices.uvOffset;
            geometry.tangentOffset = vertices.tangentOffset;
            geometry.material = MaterialIndex(material);
            m_Geometries.push_back(geometry);

            // Transmissive too : a shadow ray of a path tracer passes through glass, so it has to be asked about it
            const bool tested = (m_Materials[geometry.material].flags & GPUMaterialAlphaTested) != 0 || m_Materials[geometry.material].glass.x >= 0.5f;
            model.geometries.push_back(tested ? InstancedScene::Geometry::Tested : InstancedScene::Geometry::Opaque);
        }

        const uint32_t index = static_cast<uint32_t>(m_Models.size());
        m_Models.push_back(std::move(model));
        m_FirstGeometry.push_back(first);
        return index;
    }

    uint32_t TracedScene::ModelIndex(const MeshProxy& proxy)
    {
        m_Key.first = proxy.mesh.get();
        m_Key.second.clear();
        for (const std::shared_ptr<Material>& material : proxy.materials)
            m_Key.second.push_back(material.get());

        if (const auto found = m_ModelIndices.find(m_Key); found != m_ModelIndices.end())
            return found->second;

        uint32_t& index = m_ModelIndices[m_Key];
        index = kNone;

        InstancedScene::Addresses addresses;
        if (!m_Structures->GetAddresses(*proxy.mesh, addresses))
            return index;

        const VertexLayout& layout = proxy.mesh->GetVertexLayout();
        InstancedScene::Model model;
        model.mesh = proxy.mesh;
        index = AddModel(std::move(model), proxy.materials,
                         {addresses.vertices, static_cast<uint32_t>(layout.GetStride() / 4), OffsetOf(layout, "aNormal"), OffsetOf(layout, "aTexCoord"),
                          OffsetOf(layout, "aTangent")},
                         addresses.indices);
        return index;
    }

    // A posed mesh is a model of its own, with its own vertices, skinned again when its bones change
    uint32_t TracedScene::PosedModel(const MeshProxy& proxy)
    {
        InstancedScene::Addresses addresses;
        if (!m_Structures->GetAddresses(*proxy.mesh, addresses))
            return kNone;

        const VertexLayout& layout = proxy.mesh->GetVertexLayout();
        const uint32_t count = static_cast<uint32_t>(proxy.mesh->GetVertexCount());
        const uint32_t joints = OffsetOf(layout, "aJoints"), weights = OffsetOf(layout, "aWeights");
        if (count == 0 || joints == kNone || weights == kNone)
            return kNone;

        Posed& posed = m_Posed[proxy.key];
        posed.used = m_Update;
        const uint32_t size = count * kStride * sizeof(uint32_t);
        if (!posed.vertices || posed.mesh != proxy.mesh.get() || posed.vertices->GetSize() != size)
        {
            posed.vertices = m_Structures->CreateVertexBuffer(size);
            posed.mesh = proxy.mesh.get();
            posed.bones.reset();
            if (!posed.vertices)
                return kNone;
        }

        if (posed.bones != proxy.bones)
        {
            posed.bones = proxy.bones;
            posed.revision++;

            GPUSkinJob job;
            job.source = Split(addresses.vertices);
            job.target = Split(posed.vertices->GetAddress());
            job.sourceStride = layout.GetStride() / 4;
            job.jointsOffset = joints;
            job.weightsOffset = weights;
            job.uvOffset = OffsetOf(layout, "aTexCoord");
            job.normalOffset = OffsetOf(layout, "aNormal");
            job.tangentOffset = OffsetOf(layout, "aTangent");
            job.boneOffset = static_cast<uint32_t>(m_Bones.size());
            job.vertexCount = count;
            m_SkinJobs.push_back(job);
            m_Bones.insert(m_Bones.end(), proxy.bones->begin(), proxy.bones->end());
        }

        InstancedScene::Model model;
        model.mesh = proxy.mesh;
        model.vertices = posed.vertices;
        model.stride = kStride * sizeof(uint32_t);
        model.moves = true;
        model.revision = posed.revision;
        return AddModel(std::move(model), proxy.materials,
                        {posed.vertices->GetAddress(), kStride, kNormalOffset, kUVOffset, kTangentOffset}, addresses.indices);
    }

    void TracedScene::Skin(Renderer& renderer)
    {
        if (m_SkinJobs.empty() || !m_SkinShader || !m_SkinShader->Poll())
            return;

        const uint32_t jobBytes = static_cast<uint32_t>(m_SkinJobs.size() * sizeof(GPUSkinJob));
        const uint32_t boneBytes = static_cast<uint32_t>(m_Bones.size() * sizeof(glm::mat4));
        if (!m_JobBuffer)
            m_JobBuffer = StorageBuffer::Create(jobBytes);
        if (!m_BoneBuffer)
            m_BoneBuffer = StorageBuffer::Create(boneBytes);
        m_JobBuffer->SetData(m_SkinJobs.data(), jobBytes);
        m_BoneBuffer->SetData(m_Bones.data(), boneBytes);

        m_BoneBuffer->Bind(0);
        m_JobBuffer->Bind(1);
        for (size_t i = 0; i < m_SkinJobs.size(); i++)
        {
            m_SkinPipeline->Bind();
            m_SkinShader->SetInt("uJob", static_cast<int>(i));
            renderer.DispatchCompute(m_SkinPipeline, (m_SkinJobs[i].vertexCount + 63) / 64, 1, 1,
                                     i + 1 == m_SkinJobs.size() ? MemoryBarrierBit::ShaderStorage : MemoryBarrierBit::None);
        }
    }

    // Tiles whose shape is new are computed now ; the others are the vertices they had
    void TracedScene::AddTiles(const TiledSurface::TracedTiles& tiles)
    {
        InstancedScene::Addresses grid;
        if (!tiles.material || !m_Structures->GetAddresses(*tiles.grid, grid))
            return;

        const uint32_t count = static_cast<uint32_t>(tiles.grid->GetVertexCount());
        const uint32_t size = count * kStride * sizeof(uint32_t);
        const std::vector<std::shared_ptr<Material>> materials{tiles.material};
        const uint32_t gridStride = tiles.grid->GetVertexLayout().GetStride() / 4;

        const std::shared_ptr<Shader> surface = SurfaceShader(tiles.material);
        const uint64_t look = surface ? tiles.material->GetLookHash() : 0;

        std::vector<TiledSurface::TileInstance> records, surfaces;
        std::vector<uint64_t> targets;
        for (size_t i = 0; i < tiles.records.size(); i++)
        {
            const TiledSurface::TileInstance& record = tiles.records[i];
            const uint64_t key = tiles.shapes[i] ^ (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tiles.draw)) * 0x9E3779B97F4A7C15ULL);

            Tile& tile = m_Tiles[key];
            tile.used = m_Update;
            const glm::vec3 centre(record.points[4][0], record.points[4][1], record.points[4][2]);
            if (!tile.vertices)
            {
                if (!m_BakeShader || !m_BakeShader->Poll())
                    continue;
                tile.vertices = m_Structures->CreateVertexBuffer(size);
                if (!tile.vertices)
                    continue;

                TiledSurface::TileInstance local = record;
                for (int point = 0; point < 9; point++)
                    for (int axis = 0; axis < 3; axis++)
                        local.points[point][axis] -= centre[axis];
                local.morphStart = 1e30f;       // the tile's own shape, whatever the distance
                local.morphEnd = 2e30f;
                records.push_back(local);
                targets.push_back(tile.vertices->GetAddress());
            }

            if (surface && tile.square == kNone && !m_FreeSquares.empty())
            {
                tile.square = m_FreeSquares.back();
                m_FreeSquares.pop_back();
                tile.look = ~look;
            }
            if (surface && tile.square != kNone && tile.look != look)
            {
                tile.look = look;
                TiledSurface::TileInstance flat = record;       // where it stands : its shader looks at the distance to it
                flat.morphStart = 1e30f;
                flat.morphEnd = 2e30f;
                flat.padding[0] = static_cast<float>(tile.square % m_SquaresPerSide);
                flat.padding[1] = static_cast<float>(tile.square / m_SquaresPerSide);
                surfaces.push_back(flat);
            }

            InstancedScene::Model model;
            model.mesh = tiles.grid;
            model.vertices = tile.vertices;
            model.stride = kStride * sizeof(uint32_t);
            const size_t firstGeometry = m_Geometries.size();
            const uint32_t index = AddModel(std::move(model), materials,
                                            {tile.vertices->GetAddress(), kStride, kNormalOffset, kUVOffset, kTangentOffset}, grid.indices);
            if (surface && tile.square != kNone)
            {
                for (size_t geometry = firstGeometry; geometry < m_Geometries.size(); geometry++)
                {
                    m_Geometries[geometry].square = tile.square;
                    m_Geometries[geometry].grid = Split(grid.vertices);
                    m_Geometries[geometry].gridStride = gridStride;
                }
                m_Stats.surfaced++;
            }

            InstancedScene::Instance instance;
            instance.model = index;
            instance.customIndex = m_FirstGeometry[index];
            instance.transform = glm::translate(glm::mat4(1.0f), centre);
            m_Instances.push_back(instance);
            m_Stats.tiles++;
        }

        if (!surfaces.empty())
            DrawSurfaces(tiles, surfaces, *surface);

        if (records.empty())
            return;

        const uint32_t bytes = static_cast<uint32_t>(records.size() * sizeof(TiledSurface::TileInstance));
        if (!m_RecordBuffer)
            m_RecordBuffer = StorageBuffer::Create(bytes);
        m_RecordBuffer->SetData(records.data(), bytes);

        const SurfaceDraw& draw = *tiles.draw;
        const bool holes = draw.holeChannel >= 0;
        RendererAPI& api = *m_Renderer->GetRendererAPI();
        m_RecordBuffer->Bind(SurfaceDraw::kInstanceBinding);
        api.BindTextureUnit(SurfaceDraw::kHeightUnit, draw.heights->GetHandle());
        api.BindTextureUnit(SurfaceDraw::kHoleUnit, (holes && draw.channels[draw.holeChannel] ? draw.channels[draw.holeChannel] : draw.heights)->GetHandle());

        for (size_t i = 0; i < records.size(); i++)
        {
            m_BakePipeline->Bind();
            m_BakeShader->SetBool("uTiledHasHoles", holes);
            m_BakeShader->SetInt("uTiledFirst", static_cast<int>(i));
            m_BakeShader->SetVec4("uTiledPage", draw.page);
            m_BakeShader->SetVec4("uTiledEye", glm::vec4(0.0f, 0.0f, 0.0f, draw.gridQuads));
            m_BakeShader->SetInt("uGridAddressLow", static_cast<int>(Split(grid.vertices).x));
            m_BakeShader->SetInt("uGridAddressHigh", static_cast<int>(Split(grid.vertices).y));
            m_BakeShader->SetInt("uTargetAddressLow", static_cast<int>(Split(targets[i]).x));
            m_BakeShader->SetInt("uTargetAddressHigh", static_cast<int>(Split(targets[i]).y));
            m_BakeShader->SetInt("uGridStride", static_cast<int>(gridStride));
            m_BakeShader->SetInt("uVertexCount", static_cast<int>(count));
            m_Renderer->DispatchCompute(m_BakePipeline, (count + 63) / 64, 1, 1,
                                        i + 1 == records.size() ? MemoryBarrierBit::ShaderStorage : MemoryBarrierBit::None);
        }
        m_Stats.bakedNow += static_cast<uint32_t>(records.size());
    }

    void TracedScene::PrepareAtlas(size_t tiles)
    {
        // Squares per side : 1 without tiles (the shaders still want a texture), then 32 or 64, and never fewer than before
        const uint32_t wanted = tiles == 0 ? 1u : tiles <= 32u * 32u ? 32u : 64u;
        if (m_Atlas && wanted <= m_SquaresPerSide)
            return;

        TextureSpecifications color;
        color.internalFormat = TextureInternalFormat::RGBA8;
        color.minFilter = TextureFilter::Linear;
        color.magFilter = TextureFilter::Linear;
        color.wrapS = color.wrapT = TextureWrap::ClampEdge;
        color.generateMips = false;

        FramebufferSpecifications specs;
        specs.width = specs.height = wanted * kSquare;
        specs.hasDepth = false;
        specs.colorSpecs = color;
        specs.extraColorSpecs = {color};
        std::shared_ptr<Framebuffer> atlas = Framebuffer::Create(specs);
        if (!atlas || !atlas->IsValid())
            return;

        m_Atlas = std::move(atlas);
        m_SquaresPerSide = wanted;
        m_AtlasIsNew = true;
        m_FreeSquares.clear();
        for (uint32_t square = wanted * wanted; square > 0; square--)
            m_FreeSquares.push_back(square - 1);
        for (auto& [key, tile] : m_Tiles)
            tile.square = kNone;
    }

    std::shared_ptr<Shader> TracedScene::SurfaceShader(const std::shared_ptr<Material>& material) const
    {
        // The variant DrawSurfaces ends up with : the pass's, then the tiles'
        std::shared_ptr<Pipeline> pipeline = material ? material->GetPipeline() : nullptr;
        for (const char* define : {"SHARD_SURFACE_BAKE", "TILED_SURFACE"})
            pipeline = pipeline ? pipeline->GetVariant(define) : nullptr;
        const std::shared_ptr<Shader> shader = pipeline ? pipeline->GetSpecifications().shader : nullptr;
        // A surface with a vertex shader of its own does not put its tiles in their squares
        return shader && shader->GetActiveUniformsMap().count("uTiledBakeSquare") != 0 ? shader : nullptr;
    }

    void TracedScene::DrawSurfaces(const TiledSurface::TracedTiles& tiles, const std::vector<TiledSurface::TileInstance>& records, Shader& shader)
    {
        const uint32_t bytes = static_cast<uint32_t>(records.size() * sizeof(TiledSurface::TileInstance));
        if (!m_SurfaceRecords)
            m_SurfaceRecords = StorageBuffer::Create(bytes);
        m_SurfaceRecords->SetData(records.data(), bytes);

        auto draw = std::make_shared<SurfaceDraw>(*tiles.draw);     // the same pages, instances of its own
        draw->instances = m_SurfaceRecords;
        draw->view = draw->around = {0, static_cast<uint32_t>(records.size())};

        DrawCommand command{};
        command.indexCount = static_cast<uint32_t>(tiles.grid->GetIndexCount());
        command.vertexCount = static_cast<uint32_t>(tiles.grid->GetVertexCount());
        command.mesh = tiles.grid;
        command.material = tiles.material;
        command.modelMatrix = glm::mat4(1.0f);
        command.surface = draw;

        auto pass = std::make_shared<RenderPass>();
        pass->target = m_Atlas;
        pass->clearColor = m_AtlasIsNew;
        pass->clearDepth = false;
        pass->allowResize = false;
        pass->allowCulling = false;
        pass->jitterCamera = false;
        pass->shaderVariant = "SHARD_SURFACE_BAKE";
        pass->drawList = {command};

        RenderView view;
        view.position = m_Eye;

        shader.SetFloat("uTiledBakeSquare", 1.0f / m_SquaresPerSide);
        RendererAPI& api = *m_Renderer->GetRendererAPI();
        api.InvalidateStateCache();         // nothing of an earlier draw is taken as still bound
        m_Renderer->RenderImmediate(pass, view);
        m_Atlas->Unbind();
        api.InvalidateStateCache();

        m_AtlasIsNew = false;
        m_Stats.surfacedNow += static_cast<uint32_t>(records.size());
        m_Looks += records.size();
    }

    bool TracedScene::LoadShaders(Renderer& renderer)
    {
        if (m_SkinPipeline && m_BakePipeline)
            return true;

        const Filesystem::Path shaders = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/compute/traced";
        const auto load = [&](const char* name, const char* debugName, std::shared_ptr<ComputeShader>& shader, std::shared_ptr<ComputePipeline>& pipeline) {
            shader = ComputeShader::Create(shaders / name);
            if (!shader)
                return;
            ComputePipelineSpecifications specs;
            specs.shader = shader;
            specs.debugName = debugName;
            pipeline = renderer.GetOrAddComputePipeline(specs);
        };
        load("skin.comp", "TracedSkinning", m_SkinShader, m_SkinPipeline);
        load("bake_tile.comp", "TracedTiles", m_BakeShader, m_BakePipeline);
        return m_SkinPipeline && m_BakePipeline;
    }

    void TracedScene::Upload(std::shared_ptr<StorageBuffer>& buffer, std::vector<uint8_t>& uploaded, const void* data, size_t size)
    {
        if (buffer && uploaded.size() == size && std::memcmp(uploaded.data(), data, size) == 0)
            return;

        if (!buffer)
            buffer = StorageBuffer::Create(static_cast<uint32_t>(size));
        buffer->SetData(data, static_cast<uint32_t>(size));
        uploaded.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
    }

    void TracedScene::ListEmitters()
    {
        m_Emitters.clear();
        m_EmitterPower = 0.0f;

        const auto luminanceOf = [this](uint32_t material) {
            const GPUMaterial& m = m_Materials[material];
            // A textured emitter is left to the paths that hit it, as in the offline reference (EmissiveIsSampled in common/path_tracing.glsl)
            return (m.textureFlags & GPUMaterialTexEmissive) != 0 ? 0.0f : glm::dot(glm::vec3(m.emissive), glm::vec3(0.2126f, 0.7152f, 0.0722f));
        };

        std::vector<uint32_t> instances(m_Models.size(), 0);
        for (const InstancedScene::Instance& instance : m_Instances)
            instances[instance.model]++;

        // Which models are listed : the flag is in the geometry records, which all instances of a model share, so all of them or none
        std::vector<uint8_t> listed(m_Models.size(), 0);
        uint64_t total = 0;
        for (size_t model = 0; model < m_Models.size(); model++)
        {
            const InstancedScene::Model& built = m_Models[model];
            // Vertices of their own : posed meshes and tiles, whose shapes are on the GPU alone
            if (built.vertices || instances[model] == 0)
                continue;

            const std::vector<SubMesh>& submeshes = built.mesh->GetSubMeshes();
            uint64_t triangles = 0;
            for (size_t i = 0; i < submeshes.size(); i++)
                if (luminanceOf(m_Geometries[m_FirstGeometry[model] + i].material) > 0.0f)
                    triangles += submeshes[i].indexCount / 3;
            if (triangles == 0)
                continue;

            triangles *= instances[model];
            if (total + triangles > kMaxEmitters)
            {
                m_Stats.unlistedEmitters += static_cast<uint32_t>(std::min<uint64_t>(triangles, ~0u));
                continue;
            }

            EmitterMesh& mesh = m_EmitterMeshes[built.mesh.get()];
            if (!mesh.cpu)
                mesh.cpu = built.mesh->AcquireCPUData();
            mesh.used = m_Update;
            if (!mesh.cpu)
                continue;

            total += triangles;
            listed[model] = 1;
            for (size_t i = 0; i < submeshes.size(); i++)
            {
                GPUTracedGeometry& geometry = m_Geometries[m_FirstGeometry[model] + i];
                if (luminanceOf(geometry.material) > 0.0f)
                    geometry.flags |= kTracedListsEmitters;
            }
        }

        double power = 0.0;
        std::vector<double> cumulative;
        for (const InstancedScene::Instance& instance : m_Instances)
        {
            if (!listed[instance.model])
                continue;

            const Mesh& mesh = *m_Models[instance.model].mesh;
            const MeshCPUCopy& cpu = *m_EmitterMeshes[&mesh].cpu;
            const size_t stride = mesh.GetVertexLayout().GetStride();
            const std::vector<SubMesh>& submeshes = mesh.GetSubMeshes();
            for (size_t s = 0; s < submeshes.size(); s++)
            {
                const GPUTracedGeometry& geometry = m_Geometries[m_FirstGeometry[instance.model] + s];
                if ((geometry.flags & kTracedListsEmitters) == 0)
                    continue;

                const glm::vec3 emission(m_Materials[geometry.material].emissive);
                const float luminance = luminanceOf(geometry.material);
                const size_t end = std::min(submeshes[s].indexOffset + submeshes[s].indexCount, cpu.indices.size());
                for (size_t first = submeshes[s].indexOffset; first + 2 < end; first += 3)
                {
                    glm::vec3 corners[3] = {};
                    for (int c = 0; c < 3; c++)
                    {
                        const size_t at = cpu.indices[first + c] * stride;
                        glm::vec3 position(0.0f);
                        if (at + sizeof(position) <= cpu.vertices.size())
                            std::memcpy(&position, cpu.vertices.data() + at, sizeof(position));
                        corners[c] = glm::vec3(instance.transform * glm::vec4(position, 1.0f));
                    }

                    const float area = 0.5f * glm::length(glm::cross(corners[1] - corners[0], corners[2] - corners[0]));
                    if (area <= 1e-10f)
                        continue;

                    power += double(luminance) * double(area);
                    cumulative.push_back(power);
                    m_Emitters.push_back({glm::vec4(corners[0], 0.0f), glm::vec4(corners[1], 0.0f), glm::vec4(corners[2], 0.0f), glm::vec4(emission, luminance)});
                }
            }
        }

        for (size_t i = 0; i < m_Emitters.size(); i++)
            m_Emitters[i].v0.w = static_cast<float>(cumulative[i] / power);
        if (!m_Emitters.empty())
            m_Emitters.back().v0.w = 1.0f;
        m_EmitterPower = static_cast<float>(power);
        m_Stats.emitters = static_cast<uint32_t>(m_Emitters.size());

        for (auto it = m_EmitterMeshes.begin(); it != m_EmitterMeshes.end();)
            it = it->second.used == m_Update ? std::next(it) : m_EmitterMeshes.erase(it);
    }

    uint64_t TracedScene::HashState() const
    {
        uint64_t hash = 1469598103934665603ULL;
        const auto mix = [&hash](const void* data, size_t size) {
            const uint8_t* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i + sizeof(uint64_t) <= size; i += sizeof(uint64_t))
            {
                uint64_t word;
                std::memcpy(&word, bytes + i, sizeof(word));
                hash = (hash ^ word) * 1099511628211ULL;
            }
            for (size_t i = size & ~size_t(7); i < size; i++)
                hash = (hash ^ bytes[i]) * 1099511628211ULL;
        };

        mix(m_Geometries.data(), m_Geometries.size() * sizeof(GPUTracedGeometry));
        mix(m_Materials.data(), m_Materials.size() * sizeof(GPUMaterial));
        for (const InstancedScene::Instance& instance : m_Instances)
        {
            const uint64_t revision = m_Models[instance.model].revision;
            mix(&instance.transform, sizeof(instance.transform));
            mix(&revision, sizeof(revision));
        }
        // Bottom levels built over several frames appear, and tiles are drawn again
        const uint64_t built[3] = {m_Stats.structures.models, m_Stats.structures.pendingModels, m_Looks};
        mix(built, sizeof(built));
        return hash;
    }

    bool TracedScene::Update(Renderer& renderer, const RenderSnapshot& snapshot, bool lighting)
    {
        if (!m_Structures || !LoadShaders(renderer))
            return false;

        const auto started = std::chrono::steady_clock::now();

        m_Renderer = &renderer;
        m_Update++;
        m_Models.clear();
        m_FirstGeometry.clear();
        m_Instances.clear();
        m_Geometries.clear();
        m_Materials.clear();
        m_ModelIndices.clear();
        m_MaterialIndices.clear();
        m_SkinJobs.clear();
        m_Bones.clear();
        m_Stats = {};

        for (const MeshProxy& proxy : snapshot.meshes)
        {
            if (!proxy.mesh || proxy.materials.empty())
                continue;
            if (proxy.instances && proxy.instances->field)
            {
                m_Stats.generatedBatches++;
                continue;
            }

            const bool posed = proxy.bones && !proxy.bones->empty() && proxy.mesh->IsSkinnable();
            const uint32_t model = posed ? PosedModel(proxy) : ModelIndex(proxy);
            if (model == kNone)
            {
                m_Stats.notResident++;
                continue;
            }

            InstancedScene::Instance instance;
            instance.model = model;
            instance.customIndex = m_FirstGeometry[model];
            if (!proxy.instances)
            {
                instance.transform = proxy.worldMatrix;
                m_Instances.push_back(instance);
                continue;
            }
            m_Stats.batches++;
            for (const glm::mat4& transform : proxy.instances->transforms)
            {
                instance.transform = proxy.worldMatrix * transform;
                m_Instances.push_back(instance);
            }
        }

        // What has not been named is gone. A posed mesh whose skinning could not run is skinned again next time.
        for (auto it = m_Posed.begin(); it != m_Posed.end();)
            it = it->second.used == m_Update ? std::next(it) : m_Posed.erase(it);
        m_Stats.skinnedNow = static_cast<uint32_t>(m_SkinJobs.size());
        Skin(renderer);
        if (!m_SkinJobs.empty() && !m_SkinShader->Poll())
            for (auto& [key, posed] : m_Posed)
                posed.bones.reset();

        // The atlas first, sized for all of them
        std::vector<TiledSurface::TracedTiles> surfaces;
        size_t tiles = 0;
        renderer.GetTiledSurfaces().VisitTracedTiles([&](const TiledSurface::TracedTiles& surface) {
            surfaces.push_back(surface);
            tiles += surface.records.size();
        });
        PrepareAtlas(tiles);
        m_Eye = snapshot.camera.position;
        for (const TiledSurface::TracedTiles& surface : surfaces)
            AddTiles(surface);

        for (auto it = m_Tiles.begin(); it != m_Tiles.end();)
        {
            if (it->second.used == m_Update && it->second.vertices)
            {
                ++it;
                continue;
            }
            if (it->second.square != kNone)
                m_FreeSquares.push_back(it->second.square);
            it = m_Tiles.erase(it);
        }

        if (lighting)
            ListEmitters();

        const bool traceable = m_Structures->Update(m_Models, m_Instances);
        if (traceable)
        {
            if (lighting)
            {
                // Never an empty buffer
                const GPUTracedEmitter none;
                const bool empty = m_Emitters.empty();
                Upload(m_EmitterBuffer, m_UploadedEmitters, empty ? &none : m_Emitters.data(), (empty ? 1 : m_Emitters.size()) * sizeof(GPUTracedEmitter));
            }
            Upload(m_GeometryBuffer, m_UploadedGeometries, m_Geometries.data(), m_Geometries.size() * sizeof(GPUTracedGeometry));
            Upload(m_MaterialBuffer, m_UploadedMaterials, m_Materials.data(), m_Materials.size() * sizeof(GPUMaterial));
        }

        m_Stats.structures = m_Structures->GetStats();
        m_Stats.geometries = static_cast<uint32_t>(m_Geometries.size());
        m_Stats.materials = static_cast<uint32_t>(m_Materials.size());
        m_Stats.posed = static_cast<uint32_t>(m_Posed.size());
        for (const auto& [key, posed] : m_Posed)
            m_Stats.deformedBytes += posed.vertices ? posed.vertices->GetSize() : 0;
        for (const auto& [key, tile] : m_Tiles)
            m_Stats.deformedBytes += tile.vertices->GetSize();
        m_Stats.tableBytes = m_UploadedGeometries.size() + m_UploadedMaterials.size();
        m_Stats.atlasBytes = m_Atlas ? 2ull * 4ull * m_Atlas->GetSpecifications().width * m_Atlas->GetSpecifications().height : 0;
        if (lighting)
            m_StateHash = HashState();
        m_Stats.cpuMilliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();

        // The models hold the meshes and buffers of this frame : let them go, so that nothing outlives its owner here
        m_Models.clear();
        return traceable;
    }

    void TracedScene::BindEmitters(uint32_t binding) const
    {
        if (m_EmitterBuffer)
            m_EmitterBuffer->Bind(binding);
    }

    void TracedScene::Bind(uint32_t structure, uint32_t geometries, uint32_t materials, uint32_t surfaceColor, uint32_t surfaceNormal) const
    {
        if (!m_Structures || !m_GeometryBuffer || !m_MaterialBuffer || !m_Atlas || !m_Renderer)
            return;

        m_Structures->Bind(structure);
        m_GeometryBuffer->Bind(geometries);
        m_MaterialBuffer->Bind(materials);
        m_Renderer->GetRendererAPI()->BindTextureUnit(surfaceColor, m_Atlas->GetColorAttachmentAt(0));
        m_Renderer->GetRendererAPI()->BindTextureUnit(surfaceNormal, m_Atlas->GetColorAttachmentAt(1));
    }

}
