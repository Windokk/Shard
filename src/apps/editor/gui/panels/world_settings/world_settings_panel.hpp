#pragma once

#include <string>

namespace Shard::Engine::Worlds{
    class World;
}

namespace Shard::Editor::GUI{

    class WorldSettingsPanel
    {
        public:
            void Draw();

        private:
            void DrawGeneralCategory();
            void DrawRenderingCategory();
            void DrawSkyboxSection(Engine::Worlds::World* world);
            void DrawLightmapsSection(Engine::Worlds::World* world);
            void DrawGISection(Engine::Worlds::World* world);
            void DrawDisplaySection(Engine::Worlds::World* world);
            void DrawReflectionsSection(Engine::Worlds::World* world);
            // The path-traced pipeline draws : the other lighting settings of the world are not used
            static bool IsPathTraced();

            void ApplySkybox(Engine::Worlds::World* world, const std::string& pathInProject);

            std::string m_SkyboxInput;
            bool m_SkyboxInputActive = false;
            std::string m_SkyboxError;
            Engine::Worlds::World* m_LastWorld = nullptr;
    };
}
