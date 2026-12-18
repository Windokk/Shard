#include "impostor_manager.hpp"

#include "engine/world/engine.hpp"
#include "engine/assets/resources_manager.hpp"

#include "engine/renderer/features/immediate/immediate_renderer.hpp"
#include "engine/renderer/rhi/depth_convention.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/pipelines/pipeline.hpp"
#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh_cooked.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"

#include "engine/core/diagnostics/logger.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Shard::Engine::Rendering {

    namespace {

        glm::vec3 DirectionOf(float u, float v)
        {
            const float a = u * 2.0f - 1.0f, b = v * 2.0f - 1.0f;
            const float x = (a + b) * 0.5f, z = (a - b) * 0.5f;
            const float y = std::max(1.0f - std::abs(x) - std::abs(z), 0.0f);
            return glm::normalize(glm::vec3(x, y, z));
        }

        // The same turn as instancing.glsl gives the billboard, so that a view is drawn upright
        glm::mat4 ViewFrom(const glm::vec3& eye, const glm::vec3& center, const glm::vec3& toEye)
        {
            glm::vec3 up(0.0f, 1.0f, 0.0f);
            const glm::vec3 right = glm::cross(up, toEye);
            if (glm::dot(right, right) <= 1e-6f)
                up = glm::vec3(0.0f, 0.0f, -1.0f);
            return glm::lookAt(eye, center, up);
        }

        std::shared_ptr<Mesh> MakeQuad(float radius)
        {
            struct Vertex { float position[3], uv[2], normal[3], color[4], tangent[3], lightmap[2]; };
            static_assert(sizeof(Vertex) == 17 * sizeof(float));
            const float r = radius;
            const Vertex vertices[4] = {
                { { -r, -r, 0 }, { 0, 1 }, { 0, 0, 1 }, { 1, 1, 1, 1 }, { 1, 0, 0 }, { 0, 0 } },
                { {  r, -r, 0 }, { 1, 1 }, { 0, 0, 1 }, { 1, 1, 1, 1 }, { 1, 0, 0 }, { 0, 0 } },
                { {  r,  r, 0 }, { 1, 0 }, { 0, 0, 1 }, { 1, 1, 1, 1 }, { 1, 0, 0 }, { 0, 0 } },
                { { -r,  r, 0 }, { 0, 0 }, { 0, 0, 1 }, { 1, 1, 1, 1 }, { 1, 0, 0 }, { 0, 0 } },
            };
            MeshCPUData data;
            data.vertices.resize(sizeof(vertices));
            std::memcpy(data.vertices.data(), vertices, sizeof(vertices));
            data.indices = { 0, 1, 2, 0, 2, 3 };
            SubMesh sub;
            sub.indexOffset = 0;
            sub.indexCount = 6;
            sub.vertexCount = 4;
            sub.materialIndex = 0;
            sub.boundsMin = glm::vec3(-r, -r, 0.0f);
            sub.boundsMax = glm::vec3(r, r, 0.0f);
            data.submeshes = { sub };
            data.layout = StandardMeshLayout();
            data.boundsMin = sub.boundsMin;
            data.boundsMax = sub.boundsMax;
            data.success = true;
            std::shared_ptr<Mesh> mesh = Mesh::Create();
            if (mesh)
                mesh->CreateFromData(data);
            return mesh;
        }
    }

    std::shared_ptr<Shader> ImpostorManager::LoadShader(const std::string& name)
    {
        const auto found = m_Shaders.find(name);
        if (found != m_Shaders.end())
            return found->second;
        const Filesystem::Path root = Core::GetEngine().GetFileManager()->GetEngineResRoot();
        std::shared_ptr<Shader> shader = Shader::Create(root / (name + ".vert"), root / (name + ".frag"), Filesystem::Path(""));
        m_Shaders.emplace(name, shader);
        return shader;
    }

    size_t ImpostorManager::KeyHash::operator()(const Key& key) const
    {
        size_t h = std::hash<const Mesh*>()(key.mesh);
        h ^= std::hash<uint64_t>()(key.materials) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        h ^= std::hash<uint32_t>()(key.views) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        return h;
    }

    void ImpostorManager::Init(IRenderContext* renderer, ImmediateRenderer* immediate)
    {
        m_Renderer = renderer;
        m_Immediate = immediate;
    }

    void ImpostorManager::Shutdown()
    {
        m_Entries.clear();
        m_Queue.clear();
        m_BakePipeline.reset();
        m_Shaders.clear();
    }

    const ImpostorManager::Impostor* ImpostorManager::Get(const std::shared_ptr<Mesh>& mesh, const std::vector<std::shared_ptr<Material>>& materials, uint32_t views)
    {
        if (!m_Renderer || !m_Immediate || !mesh || views < 2)
            return nullptr;

        Key key;
        key.mesh = mesh.get();
        key.views = views;
        key.materials = 1469598103934665603ULL;
        for (const std::shared_ptr<Material>& material : materials)
        {
            key.materials ^= reinterpret_cast<uint64_t>(material.get());
            key.materials *= 1099511628211ULL;
        }

        auto it = m_Entries.find(key);
        if (it != m_Entries.end() && it->second.source.lock() != mesh)
        {
            m_Entries.erase(it);        // another mesh at the address of one that is gone
            it = m_Entries.end();
        }
        if (it == m_Entries.end())
        {
            Entry entry;
            entry.source = mesh;
            entry.materials = materials;
            entry.views = views;
            it = m_Entries.emplace(key, std::move(entry)).first;
            m_Queue.push_back(key);
        }
        return it->second.ready ? &it->second.impostor : nullptr;
    }

    bool ImpostorManager::EnsurePipeline()
    {
        if (m_BakePipeline)
            return true;
        PipelineSpecifications specs;
        specs.shader = LoadShader("shaders/impostor/impostor_bake");
        if (!specs.shader)
        {
            DEBUG_ERROR("ImpostorManager : no shader shaders/impostor/impostor_bake");
            return false;
        }
        specs.depthTest = true;
        specs.depthWrite = true;
        specs.blending = false;
        specs.cullMode = CullMode::None;
        specs.debugName = "ImpostorBake";
        m_BakePipeline = m_Renderer->GetOrAddPipeline(specs);
        return m_BakePipeline != nullptr;
    }

    void ImpostorManager::Process()
    {
        while (!m_Queue.empty())
        {
            const Key key = m_Queue.front();
            const auto it = m_Entries.find(key);
            if (it == m_Entries.end() || it->second.ready || it->second.failed)
            {
                m_Queue.pop_front();
                continue;
            }
            const std::shared_ptr<Mesh> mesh = it->second.source.lock();
            if (!mesh)
            {
                m_Entries.erase(it);
                m_Queue.pop_front();
                continue;
            }
            if (!mesh->IsResident())
            {
                // tried again once it is : another one may be ready meanwhile
                m_Queue.pop_front();
                m_Queue.push_back(key);
                return;
            }
            m_Queue.pop_front();
            if (!Bake(it->second))
            {
                it->second.failed = true;
                DEBUG_ERROR("Impostor bake failed");
            }
            return;
        }
    }

    bool ImpostorManager::Bake(Entry& entry)
    {
        const std::shared_ptr<Mesh> mesh = entry.source.lock();
        if (!mesh || !EnsurePipeline())
            return false;

        const uint32_t n = entry.views;
        if (n < 2)
            return false;

        const uint32_t cell = n <= 8 ? 128u : 64u;
        const uint32_t side = n * cell;

        const glm::vec3 lo = mesh->GetBoundsMin(), hi = mesh->GetBoundsMax();
        const glm::vec3 center = (lo + hi) * 0.5f;
        const float radius = std::max(glm::length(hi - lo) * 0.5f, 1e-3f);

        std::vector<DrawCommand> commands = mesh->CreateDrawCommands(glm::mat4(1.0f), 0, 0, entry.materials);
        commands.erase(std::remove_if(commands.begin(), commands.end(), [](const DrawCommand& c) { return !c.material || !c.mesh || c.indexCount == 0; }), commands.end());
        if (commands.empty())
            return false;

        std::vector<uint8_t> albedo(size_t(side) * side * 4, 0), normals(size_t(side) * side * 4, 0);
        std::vector<uint8_t> pixels;
        const float distance = radius * 3.0f;
        for (uint32_t j = 0; j < n; ++j)
            for (uint32_t i = 0; i < n; ++i)
            {
                const glm::vec3 toEye = DirectionOf(float(i) / float(n - 1), float(j) / float(n - 1));
                const glm::vec3 eye = center + toEye * distance;

                for (int pass = 0; pass < 2; ++pass)
                {
                    ImmediateDesc desc;
                    desc.width = desc.height = cell;
                    desc.lighting = ImmediateLighting::Custom;
                    desc.multisample = false;
                    desc.clearColor = glm::vec4(0.0f);
                    desc.pipeline = m_BakePipeline;
                    desc.uniforms["uBakeNormal"] = pass;
                    desc.view.view = ViewFrom(eye, center, toEye);
                    desc.view.projection = Depth::ViewOrtho(-radius, radius, -radius, radius, distance - radius * 1.05f, distance + radius * 1.05f);
                    desc.view.position = eye;
                    desc.view.orthographic = true;

                    ImmediateTarget target = m_Immediate->Render(desc, commands);
                    if (!target.IsValid() || !m_Immediate->ReadPixels(target, pixels) || pixels.size() != size_t(cell) * cell * 4)
                        return false;

                    std::vector<uint8_t>& atlas = pass == 0 ? albedo : normals;
                    for (uint32_t y = 0; y < cell; ++y)
                    {
                        const uint8_t* from = pixels.data() + size_t(y) * cell * 4;
                        uint8_t* to = atlas.data() + (size_t(j) * cell + y) * side * 4 + size_t(i) * cell * 4;
                        std::memcpy(to, from, size_t(cell) * 4);
                    }
                }
            }

        auto upload = [&](std::vector<uint8_t>& data, bool srgb)
        {
            TextureSpecifications spec;
            spec.width = spec.height = side;
            spec.format = TextureFormat::RGBA;
            spec.internalFormat = TextureInternalFormat::RGBA8;
            spec.minFilter = TextureFilter::Linear;
            spec.magFilter = TextureFilter::Linear;
            spec.wrapS = spec.wrapT = TextureWrap::ClampEdge;
            spec.generateMips = false;
            spec.srgb = srgb;
            return Texture2D::Create(spec, data.data());
        };
        const std::shared_ptr<Texture2D> colorTexture = upload(albedo, true);
        const std::shared_ptr<Texture2D> normalTexture = upload(normals, false);
        if (!colorTexture || !normalTexture)
            return false;

        std::shared_ptr<Shader> shader = LoadShader("shaders/impostor/impostor");
        if (!shader)
        {
            DEBUG_ERROR("ImpostorManager : no shader shaders/impostor/impostor");
            return false;
        }
        PipelineSpecifications specs{ shader };
        specs.cullMode = CullMode::None;
        std::shared_ptr<Material> material = Material::Create(shader, m_Renderer->GetOrAddPipeline(specs), true, Opacity::Masked);
        if (!material)
            return false;
        material->SetDoubleSided(true);
        material->SetTextureParameter("uImpostorAlbedo", colorTexture->GetHandle());
        material->SetTextureParameter("uImpostorNormal", normalTexture->GetHandle());
        material->SetScalarParameter("uImpostorViews", float(n));

        entry.impostor.quad = MakeQuad(radius);
        if (!entry.impostor.quad)
            return false;
        entry.impostor.quad->SetAssetID(mesh->GetAssetID());
        entry.impostor.material = std::move(material);
        entry.impostor.textures = { colorTexture, normalTexture };
        entry.impostor.center = center;
        entry.impostor.radius = radius;
        entry.impostor.views = n;
        entry.impostor.serial = ++m_Serial;
        entry.ready = true;
        DEBUG_INFO("Impostor baked : ", n, " x ", n, " views of ", cell, " px");
        return true;
    }
}
