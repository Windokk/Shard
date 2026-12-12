#pragma once

#include <filesystem>
#include <string>
#include <string_view>

// Data folders : the bulk data of one asset, next to it.
//
// An asset whose payload is too big or too numerous for a file of its own (a landscape : packs of tiles, painted masks, imported sources, up to
// many gigabytes) keeps it in a folder named after the file with ".d" added : "terrain/earth.landscape" owns "terrain/earth.landscape.d/".
// The asset file stays small and readable, the folder is the plugin's own : its content is NOT made of assets of the project. So the engine
//   - does not scan it (its files get no asset id, are not listed in the content browser, are not imported, and no watch is placed inside it),
//   - moves, renames, copies and deletes it together with its asset,
//   - does not put it in the project's pak : a cooked project ships it as loose files beside the pak (see ProjectDataFolder),
//   - gives it to the plugin by its path on disk (the plugin reads and writes it as it wants, streaming included).
//
// A folder is a data folder only when its asset exists : "earth.landscape.d" without "earth.landscape" beside it is an ordinary folder, and so is a
// folder whose name has no extension in front of ".d" ("shaders.d"). Nothing is lost or hidden by a name that happens to end in ".d".
namespace Shard::Engine::Core::Platform::DataFolder {

    inline constexpr std::string_view kSuffix = ".d";

    // "earth.landscape.d" : a name that could be an asset's data folder, whether or not the asset is there. Lower case compare of the suffix only.
    inline bool LooksLikeDataFolder(std::string_view name)
    {
        if (name.size() < 5 || (name.substr(name.size() - 2) != ".d" && name.substr(name.size() - 2) != ".D"))
            return false;
        const std::string_view owner = name.substr(0, name.size() - 2);
        const size_t dot = owner.find_last_of('.');
        return dot != std::string_view::npos && dot != 0 && dot + 1 < owner.size();
    }

    // The folder of the asset file "a/b.landscape" : "a/b.landscape.d". Pure string work, the folder may not exist.
    inline std::string FolderOf(const std::string& assetPath) { return assetPath + std::string(kSuffix); }

    // The asset a folder belongs to ("a/b.landscape.d" -> "a/b.landscape"), empty when the name does not look like a data folder.
    inline std::string OwnerOf(const std::string& folderPath)
    {
        const size_t slash = folderPath.find_last_of("/\\");
        const std::string_view name = std::string_view(folderPath).substr(slash == std::string::npos ? 0 : slash + 1);
        return LooksLikeDataFolder(name) ? folderPath.substr(0, folderPath.size() - kSuffix.size()) : std::string();
    }

    // True for the data folder of an asset that exists. One stat, so call it on the directories met by a walk, not on every file.
    inline bool IsDataFolder(const std::filesystem::path& directory)
    {
        const std::string owner = OwnerOf(directory.generic_string());
        if (owner.empty())
            return false;
        std::error_code ec;
        return std::filesystem::is_regular_file(std::filesystem::path(owner), ec);
    }

    // True for a file or folder inside a data folder, at any depth. The path may name something that was just deleted (a file watcher
    // event) : the check is on the folders above it, whose asset is still there while the plugin works.
    inline bool IsInsideDataFolder(const std::filesystem::path& path)
    {
        std::filesystem::path current = path.parent_path();
        while (!current.empty() && current != current.parent_path()) {
            if (LooksLikeDataFolder(current.filename().generic_string()) && IsDataFolder(current))
                return true;
            current = current.parent_path();
        }
        return false;
    }
}
