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
