#include "material.hpp"

#include <mutex>
#include <unordered_set>

#include "engine/world/engine.hpp"

#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/render_thread.hpp"

#include "engine/renderer/rhi/backends/opengl/material/gl_material.hpp"
#include "engine/renderer/rhi/backends/null/null_rhi.hpp"
#include "engine/renderer/rhi/backends/vulkan/vk_material.hpp"

#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/pipelines/pipeline.hpp"

namespace Shard::Engine::Rendering{

    namespace {
        struct MaterialRegistry {
            std::mutex mutex;
            std::unordered_set<Material*> materials;
        };

        MaterialRegistry& Registry()
        {
            static MaterialRegistry* registry = new MaterialRegistry();
            return *registry;
        }

        void Register(Material* material)
        {
            std::lock_guard<std::mutex> lock(Registry().mutex);
            Registry().materials.insert(material);
        }
    }

    Material::Material()
    {
        Register(this);
    }

    Material::Material(const Material& other)
        : m_Revision(other.m_Revision), m_Shader(other.m_Shader), m_Pipeline(other.m_Pipeline), m_ReceivesShadows(other.m_ReceivesShadows),
          m_Opacity(other.m_Opacity), m_DoubleSided(other.m_DoubleSided), m_ScalarParameters(other.m_ScalarParameters),
          m_SamplersParameters(other.m_SamplersParameters), m_StorageBuffers(other.m_StorageBuffers), m_AssetID(other.m_AssetID)
    {
        Register(this);
    }

    void Material::SetStorageBuffer(uint32_t binding, std::shared_ptr<StorageBuffer> buffer)
    {
        if (!RenderThread::Get().IsGraphicsThread())
        {
            RenderThread::Get().Invoke([this, binding, buffer = std::move(buffer)]() mutable { SetStorageBuffer(binding, std::move(buffer)); });
            return;
        }

        for (size_t i = 0; i < m_StorageBuffers.size(); i++)
        {
            if (m_StorageBuffers[i].first != binding)
                continue;
            if (buffer)
                m_StorageBuffers[i].second = std::move(buffer);
            else
                m_StorageBuffers.erase(m_StorageBuffers.begin() + i);
            ++m_Revision;
            return;
        }
        if (buffer)
        {
            m_StorageBuffers.emplace_back(binding, std::move(buffer));
            ++m_Revision;
        }
    }

    Material::~Material()
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        Registry().materials.erase(this);
    }

    void Material::RemapTexture(uint32_t from, uint32_t to)
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        for (Material* material : Registry().materials)
        {
            for (auto& [name, handle] : material->m_SamplersParameters)
            {
                if (handle == from)
                {
                    handle = to;
                    ++material->m_Revision;
                }
            }
        }
    }

    uint64_t Material::GetLookHash() const
    {
        const auto mix = [](uint64_t hash, const void* data, size_t size) {
            for (size_t i = 0; i < size; i++)
                hash = (hash ^ static_cast<const uint8_t*>(data)[i]) * 1099511628211ULL;
            return hash;
        };
        const auto start = [&mix](const std::string& name) { return mix(1469598103934665603ULL, name.data(), name.size()); };

        uint64_t hash = mix(start(""), &m_Revision, sizeof(m_Revision));
        const Shader* shader = m_Shader.get();
        hash = mix(hash, &shader, sizeof(shader));

        // Summed : the maps have no order of their own
        for (const auto& [name, texture] : m_SamplersParameters)
            hash += mix(start(name), &texture, sizeof(texture));
        for (const auto& [name, value] : m_ScalarParameters)
            hash += std::visit([&](const auto& held) { return mix(start(name), &held, sizeof(held)); }, value);
        return hash;
    }

    void Material::PreloadDefaultTextures()
    {
        if (RendererAPI::Current() && RendererAPI::Current()->GetAPI() == RendererAPI::API::OpenGL)
            GLMaterial::PreloadDefaultTextures();
        else if (RendererAPI::Current() && RendererAPI::Current()->GetAPI() == RendererAPI::API::Vulkan)
            VKMaterial::PreloadDefaultTextures();
    }

    std::shared_ptr<Material> Material::Create(std::shared_ptr<Shader> shader, std::shared_ptr<Pipeline> pipeline, bool receivesShadows, Opacity opacity)
    {
        if(!shader || !pipeline){
            DEBUG_ERROR("Attempted to create a material using an invalid shader and/or pipeline, aborting.");
            return nullptr;
        }

        if(shader != pipeline->GetSpecifications().shader){
            DEBUG_ERROR("Tried creating a material with different shaders. Specified shader and specified pipeline's shader are not the same !");
            return nullptr;
        }

        switch(RendererAPI::Current()->GetAPI())
        {
            case RendererAPI::API::OpenGL:
                return std::make_shared<GLMaterial>(shader, pipeline, receivesShadows, opacity);

            case RendererAPI::API::Vulkan:
                return std::make_shared<VKMaterial>(shader, pipeline, receivesShadows, opacity);

            case RendererAPI::API::Null:
                return std::make_shared<Null::NullMaterial>(shader, pipeline, receivesShadows, opacity);

            /*case RendererAPI::API::Vulkan:
                return std::make_shared<VKFramebuffer>(spec);

            case RendererAPI::API::DX11:
                return std::make_shared<DX11Framebuffer>(spec);

            case RendererAPI::API::DX12:
                return std::make_shared<DX12Framebuffer>(spec);*/

            default:
                return nullptr;
        }
    }

}