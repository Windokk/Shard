#include "render_asset_kinds.hpp"

#include "engine/assets/resources_manager.hpp"
#include "engine/assets/serialization/material/material_asset_refs.hpp"
#include "engine/core/diagnostics/logger.hpp"
#include "engine/platform/filesystem/io_scheduler.hpp"

#include "engine/renderer/features/streaming/asset_streamer.hpp"
#include "engine/renderer/features/streaming/streaming_policy.hpp"

#include "engine/renderer/features/material/material_serializer.hpp"

#include "engine/renderer/rhi/resources/texture/texture.hpp"
#include "engine/renderer/rhi/resources/texture/texture_settings.hpp"
#include "engine/renderer/rhi/resources/texture/cubemap/envmap.hpp"
#include "engine/renderer/features/lighting/probe_bake.hpp"
#include "engine/renderer/features/lighting/lightmap_data.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh_cooked.hpp"
#include "engine/renderer/rhi/pipelines/pipeline.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/render_thread.hpp"

#include <algorithm>
#include <thread>

namespace Shard::Engine::Rendering{

    using namespace Core::Resources;

    namespace {

        std::shared_ptr<Mesh> LoadModel(const Filesystem::Path &path)
        {
            // Every mesh of the file, in one : a character is often several (body, clothes, eyes), and its skeleton comes along
            // (the cooked <file>.smesh, if there is one, is looked for first)
            const MeshCPUData data = DecodeMeshFile(path);
            if (!data.success)
                return nullptr;

            std::shared_ptr<Mesh> mesh = Mesh::Create();
            // A skinned model brings its joints and weights to the GPU, which skins it (AddGpuSkin)
            mesh->CreateFromData(AddGpuSkin(data));
            mesh->SetSkin(data.skin);
            if(AssetStreamer::MeshesEnabled())
                AssetStreamer::Get().RegisterMesh(mesh, path.GetNativePath());

            return mesh;
        }

        struct PreparedTexture
        {
            TextureDecodeResult data;
            std::string streamFile;
            TextureCache::FileLayout layout;
            uint32_t residentMip = 0;
        };

        bool FindStreamSource(const Filesystem::Path &path, bool srgb, PreparedTexture &out)
        {
            out.streamFile = FindStreamFile(path, srgb);
            return !out.streamFile.empty() && TextureCache::ReadLayout(out.streamFile, out.layout) &&
                   std::max(out.layout.width, out.layout.height) >= AssetStreamer::MinStreamedSide() && out.layout.mipSizes.size() > 1;
        }

        PreparedTexture PrepareTexture(const Filesystem::Path &path, const TextureImportSettings &settings, bool srgb, unsigned threads, bool stream)
        {
            PreparedTexture prepared;
            TextureSpecifications specs;
            ApplyTextureSettings(settings, specs);
            stream = stream && specs.generateMips && AssetStreamer::TexturesEnabled();

            if(stream && FindStreamSource(path, srgb, prepared))
            {
                const uint32_t tail = std::max(Streaming::MipForSide(prepared.layout.width, prepared.layout.height, AssetStreamer::ResidentTailSide()),
                                               MipsToSkip(prepared.layout.width, prepared.layout.height));
                const uint32_t mip = std::min<uint32_t>(tail, uint32_t(prepared.layout.mipSizes.size()) - 1);
                const Core::Platform::IOResult read = Core::Platform::ReadFileRange(prepared.streamFile, prepared.layout.mipOffsets[mip], 0);
                auto image = std::make_shared<CompressedImage>();
                if(read.ok && TextureCache::DeserializeTail(read.data.data(), read.data.size(), prepared.layout, mip, *image))
                {
                    prepared.data.success = true;
                    prepared.data.width = int(image->width);
                    prepared.data.height = int(image->height);
                    prepared.data.compressed = std::move(image);
                    prepared.residentMip = mip;
                    return prepared;
                }
            }

            prepared.data = DecodeTextureFileForUpload(path, settings, threads, srgb);
            if(stream && prepared.data.success && prepared.data.compressed && FindStreamSource(path, srgb, prepared))
                prepared.residentMip = MipsToSkip(prepared.layout.width, prepared.layout.height);
            else
                prepared.streamFile.clear();
            return prepared;
        }

        std::shared_ptr<Texture2D> FinishTexture(const PreparedTexture &prepared, const TextureImportSettings &settings, bool srgb)
        {
            TextureSpecifications specs;
            specs.internalFormat = prepared.data.format;
            specs.width = prepared.data.width;
            specs.height = prepared.data.height;
            specs.srgb = srgb;
            ApplyTextureSettings(settings, specs);

            std::shared_ptr<Texture2D> texture = Texture2D::Create(specs, prepared.data);
            if(texture && !prepared.streamFile.empty())
                AssetStreamer::Get().RegisterTexture(texture, prepared.streamFile, prepared.layout, prepared.residentMip);
            return texture;
        }

        std::shared_ptr<Texture2D> LoadTexture(const Filesystem::Path &path, bool srgb, bool stream)
        {
            const TextureImportSettings settings = LoadTextureSettings(path);
            const PreparedTexture prepared = PrepareTexture(path, settings, srgb, std::max(1u, std::thread::hardware_concurrency() / 2), stream);
            return FinishTexture(prepared, settings, srgb);
        }

        std::shared_ptr<EnvironmentMap> LoadEnvMap(const Filesystem::Path &path)
        {
            TextureSpecifications specs = {};
            std::shared_ptr<EnvironmentMap> envMap = EnvironmentMap::Create(specs, path);
            if(!envMap){
                DEBUG_ERROR("Error during cubemap import");
                return nullptr;
            }
            return envMap;
        }

        std::shared_ptr<Shader> LoadShader(const Filesystem::AssetInfos &infos)
        {
            Filesystem::Path vertPath = Filesystem::Path(infos.baseInfos.path.GetParent()) / (infos.baseInfos.name + ".vert");
            Filesystem::Path fragPath = Filesystem::Path(infos.baseInfos.path.GetParent()) / (infos.baseInfos.name + ".frag");
            Filesystem::Path geomPath = Filesystem::Path(infos.baseInfos.path.GetParent()) / (infos.baseInfos.name + ".geom");
            return Shader::Create(vertPath, fragPath, geomPath.Exists() ? geomPath : Filesystem::Path(""));
        }

        std::shared_ptr<Material> LoadMaterial(const Filesystem::Path &path)
        {
            std::shared_ptr<Material> mat = Serialization::DeserializeMaterial(path);
            if(!mat){
                DEBUG_ERROR("Error during material import.");
                return nullptr;
            }
            return mat;
        }

        template<class T>
        std::function<void(void*, Filesystem::AssetID)> AssetIDSetter()
        {
            return [](void* resource, Filesystem::AssetID id){ static_cast<T*>(resource)->SetAssetID(id); };
        }
    }

    void RegisterAssetKinds(ResourcesManager &resources)
    {
        {
            AssetKindInfo info;
            info.load = [](const std::string&, const Filesystem::AssetInfos& infos) -> std::shared_ptr<void> { return LoadModel(infos.baseInfos.path); };
            info.setAssetID = AssetIDSetter<Mesh>();
            info.prefetch = [](ResourcesManager& resources, const std::string& pathInProject, const Filesystem::Path& file) -> std::function<void()> {
                auto data = std::make_shared<MeshCPUData>(DecodeMeshFile(file));
                if(!data->success)
                    return nullptr;

                return [&resources, pathInProject, data, source = file.GetNativePath()](){
                    std::shared_ptr<Mesh> mesh = Mesh::Create();
                    mesh->CreateFromData(AddGpuSkin(*data));
                    mesh->SetSkin(data->skin);
                    if(AssetStreamer::MeshesEnabled())
                        AssetStreamer::Get().RegisterMesh(mesh, source);
                    resources.Adopt(AssetKind::Mesh, pathInProject, mesh);
                };
            };
            resources.RegisterKind(AssetKind::Mesh, std::move(info));
        }

        // Each image loads twice: Texture (linear data) and ColorTexture (same file through sRGB, for material colours).
        for (const bool srgb : { false, true })
        {
            const AssetKind kind = srgb ? AssetKind::ColorTexture : AssetKind::Texture;

            AssetKindInfo info;
            info.load = [srgb](const std::string&, const Filesystem::AssetInfos& infos) -> std::shared_ptr<void> { return LoadTexture(infos.baseInfos.path, srgb, true); };
            info.setAssetID = AssetIDSetter<Texture2D>();
            info.reload = [srgb](void* existing, const std::string&, const Filesystem::AssetInfos& infos) -> bool {
                std::shared_ptr<Texture2D> fresh = LoadTexture(infos.baseInfos.path, srgb, false);
                if(!fresh)
                    return false;
                AssetStreamer::Get().Forget(static_cast<Texture2D*>(existing));
                return OnGraphicsThread([&]() -> bool { return static_cast<Texture2D*>(existing)->SwapContents(*fresh); });
            };
            info.prefetch = [kind, srgb](ResourcesManager& resources, const std::string& pathInProject, const Filesystem::Path& file) -> std::function<void()> {
                const TextureImportSettings settings = LoadTextureSettings(file);
                auto prepared = std::make_shared<PreparedTexture>(PrepareTexture(file, settings, srgb, 1, true));
                if(!prepared->data.success)
                    return nullptr;

                return [&resources, kind, srgb, pathInProject, prepared, settings](){
                    resources.Adopt(kind, pathInProject, FinishTexture(*prepared, settings, srgb));
                };
            };
            resources.RegisterKind(kind, std::move(info));
        }

        {
            AssetKindInfo info;
            info.load = [](const std::string&, const Filesystem::AssetInfos& infos) -> std::shared_ptr<void> { return LoadEnvMap(infos.baseInfos.path); };
            info.setAssetID = AssetIDSetter<EnvironmentMap>();
            resources.RegisterKind(AssetKind::EnvMap, std::move(info));
        }

        {
            AssetKindInfo info;
            info.load = [](const std::string&, const Filesystem::AssetInfos& infos) -> std::shared_ptr<void> { return LoadShader(infos); };
            info.setAssetID = AssetIDSetter<Shader>();
            info.reload = [](void* existing, const std::string&, const Filesystem::AssetInfos&) -> bool {
                return OnGraphicsThread([&]() -> bool { return static_cast<Shader*>(existing)->Reload(); });
            };
            info.nameSuffix = ".vert";
            info.dependencySuffixes = {".vert", ".frag", ".geom"};
            resources.RegisterKind(AssetKind::Shader, std::move(info));
        }

        {
            AssetKindInfo info;
            info.load = [](const std::string&, const Filesystem::AssetInfos& infos) -> std::shared_ptr<void> { return ComputeShader::Create(infos.baseInfos.path); };
            info.setAssetID = AssetIDSetter<ComputeShader>();
            info.reload = [](void* existing, const std::string&, const Filesystem::AssetInfos&) -> bool {
                return OnGraphicsThread([&]() -> bool { return static_cast<ComputeShader*>(existing)->Reload(); });
            };
            info.nameSuffix = ".comp";
            resources.RegisterKind(AssetKind::ComputeShader, std::move(info));
        }

        {
            AssetKindInfo info;
            info.load = [](const std::string&, const Filesystem::AssetInfos& infos) -> std::shared_ptr<void> { return LoadMaterial(infos.baseInfos.path); };
            info.setAssetID = AssetIDSetter<Material>();
            info.reload = [](void* existing, const std::string&, const Filesystem::AssetInfos& infos) -> bool {
                std::shared_ptr<Material> fresh = Serialization::DeserializeMaterial(infos.baseInfos.path);
                if(!fresh)
                    return false;
                OnGraphicsThread([&] { static_cast<Material*>(existing)->AssignContent(*fresh); });
                return true;
            };
            info.ownerType = Filesystem::Type::T_MATERIAL;
            info.dependencies = [](const Filesystem::Path& path){
                std::vector<ResourceKey> keys;
                Serialization::MaterialAssetRefs refs = Serialization::PeekMaterialAssetRefs(path);
                if(!refs.shaderPathInProject.empty())
                    keys.push_back({AssetKind::Shader, refs.shaderPathInProject});
                for(auto& texture : refs.textures)
                    keys.push_back({Serialization::IsColorTextureSlot(texture.slot) ? AssetKind::ColorTexture : AssetKind::Texture, texture.pathInProject});
                return keys;
            };
            resources.RegisterKind(AssetKind::Material, std::move(info));
        }

        {
            AssetKindInfo info;
            info.load = [](const std::string& pathInProject, const Filesystem::AssetInfos& infos) -> std::shared_ptr<void> {
                if(infos.baseInfos.nameInProject != pathInProject){
                    DEBUG_ERROR("Unknown probe bake : " + pathInProject);
                    return nullptr;
                }
                return DecodeProbeBakeFile(infos.baseInfos.path);
            };
            info.prefetch = [](ResourcesManager& resources, const std::string& pathInProject, const Filesystem::Path& file) -> std::function<void()> {
                std::shared_ptr<ProbeBakeData> data = DecodeProbeBakeFile(file);
                if(!data)
                    return nullptr;

                return [&resources, pathInProject, data](){ resources.Adopt(AssetKind::ProbeBake, pathInProject, data); };
            };
            info.unknownMessage = "Unknown probe bake : ";
            resources.RegisterKind(AssetKind::ProbeBake, std::move(info));
        }

        {
            AssetKindInfo info;
            info.load = [](const std::string& pathInProject, const Filesystem::AssetInfos& infos) -> std::shared_ptr<void> {
                if(infos.baseInfos.nameInProject != pathInProject){
                    DEBUG_ERROR("Unknown lightmap : " + pathInProject);
                    return nullptr;
                }
                return DecodeLightmapFile(infos.baseInfos.path);
            };
            info.prefetch = [](ResourcesManager& resources, const std::string& pathInProject, const Filesystem::Path& file) -> std::function<void()> {
                std::shared_ptr<LightmapData> data = DecodeLightmapFile(file);
                if(!data)
                    return nullptr;

                return [&resources, pathInProject, data](){ resources.Adopt(AssetKind::Lightmap, pathInProject, data); };
            };
            info.unknownMessage = "Unknown lightmap : ";
            resources.RegisterKind(AssetKind::Lightmap, std::move(info));
        }
    }

}
