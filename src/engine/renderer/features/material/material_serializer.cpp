#include "material_serializer.hpp"

#include "engine/assets/resources_manager.hpp"
#include "engine/assets/serialization/material/material_asset_refs.hpp"

#include "engine/world/engine.hpp"

#include <nlohmann/json.hpp>

#include "engine/renderer/rhi/pipelines/pipeline.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/material/material.hpp"

#include "engine/renderer/rhi/render_context.hpp"

using namespace nlohmann;

namespace Shard::Engine::Serialization{

    using namespace Core::Resources;
    using namespace Rendering;

    std::shared_ptr<Material> DeserializeMaterial(Filesystem::Path path)
    {
        if(!path.Exists()){
            DEBUG_ERROR("World at path : \"" + path.full +"\" doesn't exist !");
            return nullptr; 
        }

        return DeserializeMaterialSource(path.ReadFile());
    }

    std::shared_ptr<Material> DeserializeMaterialSource(const std::string& src)
    {
        try {
            json data = json::parse(src);

            std::shared_ptr<Shader> shader = Core::GetEngine().GetResourcesManager()->Get<Shader>(AssetKind::Shader, data["shader"]);

            if(!shader){
                DEBUG_ERROR("No shader found : " + ((std::string)data["shader"]));
                return nullptr;
            }

            if(!data.contains("recievesShadows")){
                DEBUG_ERROR("Material doesn't specify required field : recievesShadows");
                return nullptr;
            }
            
            if (!data.contains("renderMode") || !data["renderMode"].is_string()) {
                DEBUG_ERROR("Material doesn't specify required field: renderMode");
                return nullptr;
            }

            const std::string& mode = data["renderMode"];
            if (mode != "opaque" && mode != "translucent" && mode != "masked") {
                DEBUG_ERROR("Unknown value \"" + mode + "\" for field \"renderMode\"");
                return nullptr;
            }

            Opacity renderMode = Opacity::Opaque;
            if(mode == "translucent")
                renderMode = Opacity::Translucent;
            else if(mode == "masked")
                renderMode = Opacity::Masked;
                
            const bool doubleSided = data.contains("doubleSided") && data["doubleSided"].is_boolean() && data["doubleSided"].get<bool>();

            PipelineSpecifications pipelineSpecs{shader};
            if(doubleSided)
                pipelineSpecs.cullMode = CullMode::None;
            if(renderMode == Opacity::Translucent){
                pipelineSpecs.blending = true;
                pipelineSpecs.srcBlend = BlendFactor::SrcAlpha;
                pipelineSpecs.dstBlend = BlendFactor::OneMinusSrcAlpha;
            }

            std::shared_ptr<Material> mat = Material::Create(shader, Core::GetEngine().GetRenderContext()->GetOrAddPipeline(pipelineSpecs), data["recievesShadows"], renderMode);
            if(!mat)
                return nullptr;
            mat->SetDoubleSided(doubleSided);

            for(auto& uniform : data["uniforms"]){
                for (auto it = uniform.begin(); it != uniform.end(); ++it) {
                    const std::string& name = it.key();
                    const auto& value = it.value();

                    if (value.is_string()) {
                        // Get<Texture2D> returns null for unregistered paths. Colour slots (albedo, emission) are sRGB, the GPU linearizes on sample.
                        std::shared_ptr<Texture2D> texture = Core::GetEngine().GetResourcesManager()->Get<Texture2D>(IsColorTextureSlot(name) ? AssetKind::ColorTexture : AssetKind::Texture, value.get<std::string>());
                        uint32_t tex = texture ? texture->GetHandle() : 0;
                        if(tex){
                            mat->SetTextureParameter(name, tex);
                        }
                        else{
                            DEBUG_ERROR("No texture found : " + value.get<std::string>());
                            return nullptr;
                        }
                    }
                    else if(value.is_boolean()){
                        mat->SetScalarParameter(name, value.get<bool>());
                    }
                    else if (value.is_number_float()) {
                        mat->SetScalarParameter(name, value.get<float>());
                    }
                    else if (value.is_number_integer()) {
                        mat->SetScalarParameter(name, value.get<int>());
                    }
                    else if (value.is_array()) {
                        size_t len = value.size();
                        if (len == 2) {
                            mat->SetScalarParameter(name, glm::vec2(value[0].get<float>(), value[1].get<float>()));
                        }
                        else if (len == 3) {
                            mat->SetScalarParameter(name, glm::vec3(value[0].get<float>(), value[1].get<float>(), value[2].get<float>()));
                        }
                        else if (len == 4) {
                            mat->SetScalarParameter(name, glm::vec4(value[0].get<float>(), value[1].get<float>(), value[2].get<float>(), value[3].get<float>()));
                        }
                        else if (len == 16) {
                            glm::mat4 mat4;
                            for (int i = 0; i < 16; ++i)
                                mat4[i / 4][i % 4] = value[i].get<float>();
                            mat->SetScalarParameter(name, mat4);
                        } else {
                            DEBUG_ERROR("Unknown array size for uniform: " + name);
                        }
                    }
                    else {
                        DEBUG_ERROR("Unsupported uniform value type for: " + name);
                    }
                }

                
            }

            return mat;

        } catch (const json::exception& e) {
            DEBUG_ERROR("JSON parse error: " + (std::string)e.what());
            return nullptr;
        }
    }
}