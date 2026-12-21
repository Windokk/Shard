#include "gi_settings.hpp"

namespace Shard::Engine::Rendering {

    GISettings ParseGISettings(const nlohmann::json& worldSettings)
    {
        GISettings gi;

        if (!worldSettings.is_object() || !worldSettings.contains("gi") || !worldSettings["gi"].is_object())
            return gi;

        const nlohmann::json& json = worldSettings["gi"];

        if (json.contains("model") && json["model"].is_string() && !json["model"].get<std::string>().empty())
            gi.model = json["model"].get<std::string>();

        if (json.contains("settings") && json["settings"].is_object())
            gi.settings = json["settings"];

        // The screen-space model was removed : its settings (the blob is shared by the models, kept when another one is chosen) mean nothing to the others, and its
        // quality / intensity keys would be read as theirs. A world that asked for it gets the radiance cascades with their defaults.
        const bool legacy = gi.model == "ssgi" || gi.settings.contains("maxDistance") || gi.settings.contains("thickness") || gi.settings.contains("fallback");
        if (legacy)
        {
            gi.settings = nlohmann::json::object();
            if (gi.model == "ssgi")
                gi.model = "rc";
        }

        return gi;
    }

    void WriteGISettings(const GISettings& gi, nlohmann::ordered_json& worldSettings)
    {
        if (gi.IsDefault())
            return;

        nlohmann::ordered_json& json = worldSettings["gi"];
        json["model"] = gi.model;
        if (gi.settings.is_object() && !gi.settings.empty())
            json["settings"] = nlohmann::ordered_json::parse(gi.settings.dump());
    }

}
