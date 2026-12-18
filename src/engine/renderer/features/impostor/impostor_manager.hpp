#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class ImmediateRenderer;
    class Material;
    class Mesh;
    class Pipeline;
    class Shader;
    class Texture2D;

    // The billboard that stands for a mesh far away : views of it from the hemisphere above (hemi-octahedral, `views` x `views`), drawn once into an atlas of
    // colour and an atlas of normals in the mesh's own space. A batch of instances uses it as its last level of detail ; the vertex shader turns the quad to
    // the camera and the fragment shader picks the views nearest to the way it is seen from (shaders/impostor).
    class ImpostorManager
    {
        public:
            struct Impostor
            {
                std::shared_ptr<Mesh> quad;
                std::shared_ptr<Material> material;
                std::vector<std::shared_ptr<Texture2D>> textures;      // kept alive with the material
                glm::vec3 center{ 0.0f };
                float radius = 0.0f;
                uint32_t views = 0;
                uint64_t serial = 0;
            };

            void Init(IRenderContext* renderer, ImmediateRenderer* immediate);
            void Shutdown();

            // The impostor of `mesh` drawn with `materials`, null until it is baked (the first call asks for it). Graphics thread.
            const Impostor* Get(const std::shared_ptr<Mesh>& mesh, const std::vector<std::shared_ptr<Material>>& materials, uint32_t views);

            // Bakes the next one waiting, if the mesh is resident : at most one a call, from the start of a frame
            void Process();

        private:
            struct Key
            {
                const Mesh* mesh = nullptr;
                uint32_t views = 0;
                uint64_t materials = 0;
                bool operator==(const Key& other) const { return mesh == other.mesh && views == other.views && materials == other.materials; }
            };
            struct KeyHash
            {
                size_t operator()(const Key& key) const;
            };
            struct Entry
            {
                std::weak_ptr<Mesh> source;
                std::vector<std::shared_ptr<Material>> materials;
                Impostor impostor;
                uint32_t views = 0;
                bool ready = false;
                bool failed = false;
            };

            std::shared_ptr<Shader> LoadShader(const std::string& name);
            bool EnsurePipeline();
            bool Bake(Entry& entry);

            IRenderContext* m_Renderer = nullptr;
            ImmediateRenderer* m_Immediate = nullptr;
            std::shared_ptr<Pipeline> m_BakePipeline;
            std::unordered_map<std::string, std::shared_ptr<Shader>> m_Shaders;
            std::unordered_map<Key, Entry, KeyHash> m_Entries;
            std::deque<Key> m_Queue;
            uint64_t m_Serial = 0;
    };
}
