#pragma once

#include "engine/assets/vfs/filesystem.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/shader/shader_param_layout.hpp"

#include "apps/editor/gui/panels/asset_editor.hpp"

#include <glm/glm.hpp>

#include <nlohmann/json_fwd.hpp>

#include <string>
#include <vector>
#include <memory>

namespace Shard::Editor::GUI{

    class AssetBrowser;

    enum class MatParamKind{
        Bool,
        Int,
        Float,
        Vec2,
        Vec3,
        Vec4,
        Mat4,
        Texture
    };

    struct MatParam{
        std::string name;
        MatParamKind kind;

        bool boolValue = false;
        int intValue = 0;
        float floatValue = 0.0f;
        glm::vec2 vec2Value{0.0f};
        glm::vec3 vec3Value{0.0f};
        glm::vec4 vec4Value{0.0f};
        glm::mat4 mat4Value{1.0f};
        std::string texturePath;
    };

    class MaterialEditorPanel : public IAssetEditor
    {
        public:
            void SetAssetBrowser(AssetBrowser* browser) { assetBrowser = browser; }
            void Open(const Engine::Filesystem::Path& path) override;
            void Draw() override;
            bool IsOpen() const override { return isOpen; }

        private:
            void Load();
            void Save();
            void Revert();
            void LoadShader();
            nlohmann::json ToJson() const;
            void ApplyLive();
            bool DrawParam(MatParam& param);
            bool DrawTexturePath(std::string& texturePath, const char* hint);
            bool DrawOpacitySection();
            bool DrawAddParameterPopup();
            MatParam* FindParam(const std::string& name);
            const Engine::Rendering::ShaderParamLayoutEntry* FindLayout(const std::string& name) const;
            int GroupIndex(const std::string& group) const;
            bool DrawParamRows(const std::vector<int>& indices, int& removeIndex);
            bool HasOpacitySettings() const;

            AssetBrowser* assetBrowser = nullptr;
            bool isOpen = false;
            bool focusRequested = false;
            bool dirty = false;

            Engine::Filesystem::Path path;
            std::string shaderPath;
            bool receivesShadows = true;
            bool doubleSided = false;
            int renderModeIndex = 0;

            std::shared_ptr<Engine::Rendering::Shader> shader;
            std::vector<MatParam> params;
            std::vector<Engine::Rendering::ShaderParamLayoutEntry> layout;
            std::vector<std::string> groupOrder;
            std::unordered_map<std::string, Engine::Rendering::UniformInfo> materialUniforms;   // of the shader, its instanced variant's included
    };
}
