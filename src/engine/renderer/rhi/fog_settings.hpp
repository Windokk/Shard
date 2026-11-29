#pragma once

#include <glm/glm.hpp>

namespace Shard::Engine::Rendering {

    struct FogSettings
    {
        bool enabled = false;
        float density = 0.02f;
        glm::vec3 albedo = glm::vec3(0.9f);
        float anisotropy = 0.5f;
        float baseHeight = 0.0f;
        float heightFalloff = 0.1f;
        float maxDistance = 60.0f;
        glm::vec3 ambient = glm::vec3(0.02f, 0.025f, 0.03f);
    };

}
