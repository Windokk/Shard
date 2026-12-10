#pragma once

#include <string>

namespace Shard::Editor::GUI{

    class AssetBrowser;

    enum class AssetPathMode{
        File,
        ShaderName
    };

    bool DrawAssetPathField(const char* id, std::string& value, const char* extensions, AssetBrowser* browser, AssetPathMode mode = AssetPathMode::File, const char* emptyLabel = "None");
}
