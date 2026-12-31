#pragma once

#include <atomic>
#include <variant>
#include <stdexcept>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "engine/assets/vfs/filesystem.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"

namespace Shard::Engine::Rendering {

    class Shader;
    class Pipeline;
    class CommandBuffer;

    enum class Opacity{
        Opaque,
        Masked,
        Translucent
    };

    using NumericValue = std::variant<bool, float, int, glm::vec2, glm::vec3, glm::vec4, glm::mat4>;

    class Material {
        public:

            Material();
            Material(const Material& other);
            virtual ~Material();

            // Every live material that samples `from` samples `to` instead. Main thread, with the graphics thread not drawing (OnGraphicsThread).
            static void RemapTexture(uint32_t from, uint32_t to);

            std::vector<uint32_t> GetSamplerHandles() const
            {
                std::vector<uint32_t> handles;
                handles.reserve(m_SamplersParameters.size());
                for (const auto& [name, handle] : m_SamplersParameters)
                    handles.push_back(handle);
                return handles;
            }

            virtual void SetScalarParameter(
                const std::string& name,
                const NumericValue& value) = 0;

            virtual void SetTextureParameter(
                const std::string& name,
                uint64_t texture) = 0;

            virtual std::optional<NumericValue>
            GetScalarParameter(const std::string& name) = 0;

            virtual uint64_t GetTextureParameter(const std::string& name) const = 0;

            virtual uint32_t GetTexturesCount() const = 0;

            // Storage buffers bound before every draw of this material, by slot. A null buffer removes the slot. Any thread.
            void SetStorageBuffer(uint32_t binding, std::shared_ptr<StorageBuffer> buffer);

            const std::vector<std::pair<uint32_t, std::shared_ptr<StorageBuffer>>>& GetStorageBuffers() const { return m_StorageBuffers; }

            std::shared_ptr<Shader> GetShader() const { return m_Shader; }
            std::shared_ptr<Pipeline> GetPipeline() const { return m_Pipeline; }

            void SetAssetID(Filesystem::AssetID assetID) {
                m_AssetID = assetID;
            }

            Filesystem::AssetID GetAssetID() {
                return m_AssetID;
            }

            static void PreloadDefaultTextures();

            static std::shared_ptr<Material> Create(std::shared_ptr<Shader> shader, std::shared_ptr<Pipeline> pipeline, bool receivesShadows = true, Opacity opacity = Opacity::Opaque);

            bool GetRecieveShadows() const { return m_ReceivesShadows; }

            Opacity GetOpacity() const { return m_Opacity; }

            bool IsTransmissive() {
                if (m_Opacity != Opacity::Translucent)
                    return false;
                const std::optional<NumericValue> parameter = GetScalarParameter("transmission");
                if (!parameter)
                    return false;
                const float* value = std::get_if<float>(&*parameter);
                return value && *value > 0.0f;
            }

            // The parameter is set, and above 0
            bool HasPositiveParameter(const std::string& name) {
                const std::optional<NumericValue> parameter = GetScalarParameter(name);
                if (!parameter)
                    return false;
                const float* value = std::get_if<float>(&*parameter);
                return value && *value > 0.0f;
            }

            // Its surfaces scatter light under the skin : the deferred pipeline blurs them after the lighting
            bool IsSubsurface() { return HasPositiveParameter("subsurface"); }

            // Something the deferred lighting only computes for the materials that ask for it
            bool HasSurfaceExtras() { return IsSubsurface() || HasPositiveParameter("clearcoat") || HasPositiveParameter("translucency"); }

            bool IsDoubleSided() const { return m_DoubleSided; }
            void SetDoubleSided(bool doubleSided) { m_DoubleSided = doubleSided; ++m_Revision; }

            uint64_t GetRevision() const { return m_Revision; }

            // Changes with what a surface drawn with this material looks like : its shader, textures and parameters, the ones set one by one included, which
            // GetRevision does not count. For what is made from them and kept.
            uint64_t GetLookHash() const;

            // Moves when a material changes pass or pipeline: draw commands built before have to be submitted again.
            static uint64_t GetRoutingRevision() { return s_RoutingRevision; }

            // Hot reload: copy the content of `other` but keep this object, so the asset id and pointers to it stay valid. Graphics thread.
            void AssignContent(const Material& other)
            {
                if (m_Shader != other.m_Shader || m_Pipeline != other.m_Pipeline || m_Opacity != other.m_Opacity)
                    ++s_RoutingRevision;
                ++m_Revision;
                m_Shader = other.m_Shader;
                m_Pipeline = other.m_Pipeline;
                m_ReceivesShadows = other.m_ReceivesShadows;
                m_Opacity = other.m_Opacity;
                m_DoubleSided = other.m_DoubleSided;
                m_ScalarParameters = other.m_ScalarParameters;
                m_SamplersParameters = other.m_SamplersParameters;
                m_StorageBuffers = other.m_StorageBuffers;
            }

            void SetPipeline(std::shared_ptr<Pipeline> pipeline){
                m_Pipeline = pipeline;
                ++s_RoutingRevision;
            }

        protected:

            static inline std::atomic<uint64_t> s_RoutingRevision{0};
            uint64_t m_Revision = 0;

            std::shared_ptr<Shader> m_Shader;
            std::shared_ptr<Pipeline> m_Pipeline;
            bool m_ReceivesShadows = false;
            Opacity m_Opacity;
            bool m_DoubleSided = false;
            std::unordered_map<std::string, NumericValue> m_ScalarParameters;
            std::unordered_map<std::string, uint32_t> m_SamplersParameters;
            std::vector<std::pair<uint32_t, std::shared_ptr<StorageBuffer>>> m_StorageBuffers;
            Filesystem::AssetID m_AssetID;
    };

}