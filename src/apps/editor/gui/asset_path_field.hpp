#pragma once

#include <string>

namespace Shard::Editor::GUI{

    class AssetBrowser;

    enum class AssetPathMode{
        File,
        ShaderName
    };

    // `width` : of the field and its buttons together, 0 = what is left of the line
    bool DrawAssetPathField(const char* id, std::string& value, const char* extensions, AssetBrowser* browser, AssetPathMode mode = AssetPathMode::File, const char* emptyLabel = "None", float width = 0.0f);
}
