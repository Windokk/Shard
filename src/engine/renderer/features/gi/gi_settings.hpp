#pragma once

#include <string>

#include <nlohmann/json.hpp>

#include "engine/renderer/features/gi/gi_registry.hpp"

namespace Shard::Engine::Rendering {

    // The GI choice of a world (RenderWorldData::gi). Serialized in settings.gi only when it differs from the default, so existing worlds do not change.
    struct GISettings
    {
        // A registered model id, or kGIModelAuto : lightmap on statics, DDGI if a volume exists, else IBL (the behaviour before the switchable GI).
        std::string model = kGIModelAuto;

        // Per-model settings, as GIProvider::GetSettings returns them. Kept even for an inactive model so that switching back restores them.
        nlohmann::json settings = nlohmann::json::object();

        bool IsDefault() const { return model == kGIModelAuto && (settings.is_null() || settings.empty()); }

        bool operator==(const GISettings& other) const { return model == other.model && settings == other.settings; }
        bool operator!=(const GISettings& other) const { return !(*this == other); }
    };

    // Reads settings.gi. A missing, malformed or non-object value gives the default ; an id that is not a string is ignored.
    // Unknown model ids are kept as they are (a plugin's model may not be registered yet) : the renderer falls back to auto and warns.
    GISettings ParseGISettings(const nlohmann::json& worldSettings);

    // Writes settings["gi"] when `gi` is not the default.
    void WriteGISettings(const GISettings& gi, nlohmann::ordered_json& worldSettings);

}
