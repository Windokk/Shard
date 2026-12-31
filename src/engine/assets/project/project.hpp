#pragma once

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "engine/assets/project/quality_types.hpp"
#include "engine/assets/vfs/filesystem.hpp"
#include "engine/core/collision/collision_profile.hpp"
#include "engine/core/collision/interaction_table.hpp"
#include "engine/core/diagnostics/logger.hpp"

namespace Shard::Engine::Projects{

    struct BuildSettings{
        // TODO : Target system


        std::vector<Filesystem::Path> buildIndex;
        

        int GetWorldBuildIndex(const Filesystem::Path worldPath) {

            for(int i = 0; i < static_cast<int>(buildIndex.size()); i++){
                if(buildIndex[i] == worldPath){
                    return i;
                }
            }
            return -1;
        }

        void AddToBuildSettings(Filesystem::Path worldPath){
            
            for(int i = 0; i < static_cast<int>(buildIndex.size()); i++){
                if(buildIndex[i] == worldPath){
                    DEBUG_INFO("World already added to build settings, not re-adding it");
                    return;
                }
            }

            buildIndex.push_back(worldPath);
        }

        void ChangeBuildIndex(Filesystem::Path worldPath, int newBuildIndex) {
            int oldBuildIndex = GetWorldBuildIndex(worldPath);
            if (oldBuildIndex == -1) {
                DEBUG_ERROR("Tried to change world's build index, but world is not yet registered in the build settings");
                return;
            }

            auto& indexList = buildIndex;

            indexList.erase(indexList.begin() + oldBuildIndex);

            if (newBuildIndex > oldBuildIndex) {
                --newBuildIndex;
            }

            newBuildIndex = std::clamp(newBuildIndex, 0, static_cast<int>(indexList.size()));

            indexList.insert(indexList.begin() + newBuildIndex, worldPath);
        }
    };

    struct PhysicsSettings{
        // World units per second squared. Default is 1 unit = 1 m. Projects at another scale must rescale it.
        glm::vec3 gravity = glm::vec3(0.0f, -9.81f, 0.0f);

        float fixedTimeStep = 1.0f / 60.0f;

        // Caps how much real time one frame feeds the simulation, so a stall does not spiral.
        float maxAccumulatedTime = 0.25f;

        // Jolt's solver : iterations of the velocity and position constraints per step, and how many times a step is cut into collision sub-steps.
        // Fewer is cheaper and less stable (stacks sag, bodies sink a little) ; the defaults are Jolt's.
        uint32_t velocitySteps = 10;
        uint32_t positionSteps = 2;
        uint32_t collisionSteps = 1;
    };

    // Resolutions are the side of a square shadow map in texels. Biases are in texels where stated, in world units for point lights.
    struct ShadowSettings{
        bool enabled = true;

        uint32_t directionalResolution = 2048;

        float distance = 0.0f;

        // The suns' shadow maps share a fixed budget of texture units in lit.frag
        static constexpr uint32_t MaxCascades = 6;

        // Fractions (0..1, ascending) of the near plane to shadow distance range. The last cascade has no entry, so N splits make N + 1 cascades.
        std::vector<float> cascadeSplits = { 0.27f, 0.54f };

        std::vector<glm::vec3> cascadeColors = { glm::vec3(1.0f, 0.2f, 0.2f), glm::vec3(0.2f, 1.0f, 0.2f), glm::vec3(0.3f, 0.4f, 1.0f) };

        uint32_t CascadeCount() const { return uint32_t(cascadeSplits.size()) + 1; }

        void SanitizeCascades()
        {
            if (cascadeSplits.size() > MaxCascades - 1)
                cascadeSplits.resize(MaxCascades - 1);
            const float minGap = 0.001f;
            float previous = 0.0f;
            for (size_t i = 0; i < cascadeSplits.size(); i++)
            {
                const float remaining = float(cascadeSplits.size() - i);
                cascadeSplits[i] = std::clamp(cascadeSplits[i], previous + minGap, 1.0f - minGap * remaining);
                previous = cascadeSplits[i];
            }
            const glm::vec3 fill = cascadeColors.empty() ? glm::vec3(1.0f) : cascadeColors.back();
            cascadeColors.resize(CascadeCount(), fill);
        }

        // Snaps cascades to shadow map texels so shadows do not shimmer when the camera moves
        bool stabilizeCascades = true;

        float casterRange = 500.0f;

        // Levels are rarely closed volumes (a roof is often one surface), and back faces only would leak light through edges. Off is cheaper and can reduce acne on closed meshes.
        bool directionalDoubleSided = true;

        // Closes sub-texel gaps (joints between model pieces). Needs GL_NV_conservative_raster (OpenGL) or VK_EXT_conservative_rasterization (Vulkan), ignored otherwise.
        // Off by default : it rasterizes every texel a triangle touches, which tripled the cost of each cascade on a dense level (Sponza : 2.9 ms against 1.0 ms per cascade at 2048).
        bool directionalConservativeRaster = false;

        float directionalNormalBias = 2.0f;

        float directionalDepthBias = 0.75f;

        float directionalSlopeBias = 1.0f;

        uint32_t directionalFilterRadius = 2;

        float directionalFilterSpread = 1.0f;

        uint32_t spotResolution = 1024;

        float spotDepthBias = 0.0005f;

        float spotMinDepthBias = 0.00005f;

        uint32_t spotFilterRadius = 2;

        float spotFilterSpread = 1.0f;

        uint32_t pointResolution = 1024;

        float pointDepthBias = 0.02f;

        uint32_t pointFilterSamples = 20;

        float pointFilterRadius = 0.05f;
    };

    // One anti-aliasing system at a time : MSAA and TAA together blur the image twice and cost both
    enum class AntiAliasingMode : uint8_t { None, MSAA, TAA };

    struct RenderingSettings{
        bool occlusionCulling = true;

        AntiAliasingMode antiAliasing = AntiAliasingMode::MSAA;

        // Used when antiAliasing is MSAA ; 1 is no multisampling
        uint32_t msaaSamples = 4;

        std::string renderPipeline = "forward+";

        // Switches for what a world turns on itself : off here, the effect is off whatever the world says.
        bool ssao = true;
        bool ssr = true;

        // Cap on the quality of a dynamic GI model (radiance cascades) : 0 off, 1 low, 2 medium, 3 high, 4 no cap. A world asks, the lower of the two applies.
        uint32_t giQuality = 4;

        // Cap on the anisotropic filtering (the `render.anisotropy` variable asks for up to 16 ; the smaller of the two applies)
        uint32_t maxAnisotropy = 16;

        // Small swaying instance batches (grass) : the share of them drawn and how far, as shares of what their owner asks. Set by the quality presets.
        float foliageDensity = 1.0f;
        float foliageDistance = 1.0f;
        // Multiplies render.foliage_lod_bias : below 1 their levels of detail switch closer
        float foliageDetail = 1.0f;

        ShadowSettings shadows;
    };

    // What the renderer is given : the samples of the viewport and whether the temporal pass runs. Never both.
    inline uint32_t EffectiveMsaaSamples(const RenderingSettings& rendering){ return rendering.antiAliasing == AntiAliasingMode::MSAA ? rendering.msaaSamples : 1u; }
    inline bool EffectiveTaa(const RenderingSettings& rendering){ return rendering.antiAliasing == AntiAliasingMode::TAA; }

    struct TagSettings{
        std::map<std::string, std::string> tags;

        std::map<std::string, std::string> redirects;

        std::set<std::string> collisionTags;
    };

    struct CollisionSettings{
        std::vector<Collision::Profile> profiles;

        std::vector<Collision::InteractionRow> interactions;
    };

    void ApplyTagSettings(const TagSettings& settings);

    void ApplyCollisionSettings(const CollisionSettings& settings);

    void ReloadPhysicsMaterials(const Filesystem::AssetIDManager& ids);

    class Project{
        public:

            std::string name;

            int versionMajor;
            int versionMinor;
            int versionPatch;

            Project(std::string name, Filesystem::Path projectRoot,
                    Filesystem::Path projectResourcesRoot,
                    Filesystem::Path pluginsFolder,
                    BuildSettings buildSettings, Filesystem::Path assetDatabasePath);

            void Shutdown(const Filesystem::AssetIDManager& assetIDManager);

            bool Save(const std::string& path);
            void MarkSaved();
            bool HasUnsavedChanges();

            void RemapWorlds(const std::string& oldName, const std::string& newName, bool isDirectory, const std::string& path);
            void RemapPhysicsMaterials(const std::string& oldName, const std::string& newName, bool isDirectory, const std::string& path);

            Filesystem::Path GetProjectResourcesPath() { return projectResourcesRoot; }
            Filesystem::Path GetProjectRoot() { return projectRoot; }
            Filesystem::Path GetAssetDatabasePath() { return assetDatabasePath; }
            Filesystem::Path GetPluginsFolderPath() { return pluginsFolder; }

            // The "plugins" array as the file has it, kept untouched so saving does not lose what the plugin manager reads
            const nlohmann::json& GetPluginsConfig() const { return pluginsConfig; }
            void SetPluginsConfig(nlohmann::json config) { pluginsConfig = std::move(config); }

            BuildSettings* GetBuildSettings() { return &buildSettings; }

            PhysicsSettings* GetPhysicsSettings() { return &physicsSettings; }

            RenderingSettings* GetRenderingSettings() { return &renderingSettings; }

            QualitySettings* GetQualitySettings() { return &qualitySettings; }

            TagSettings* GetTagSettings() { return &tagSettings; }

            CollisionSettings* GetCollisionSettings() { return &collisionSettings; }

        private:
            Filesystem::Path projectRoot = Filesystem::Path("");
            Filesystem::Path projectResourcesRoot = Filesystem::Path("");
            Filesystem::Path pluginsFolder = Filesystem::Path("");
            nlohmann::json pluginsConfig;
            Filesystem::Path assetDatabasePath = Filesystem::Path("");
            BuildSettings buildSettings;
            PhysicsSettings physicsSettings;
            RenderingSettings renderingSettings;
            QualitySettings qualitySettings;
            TagSettings tagSettings;
            CollisionSettings collisionSettings;

            std::string savedState;
    };

}