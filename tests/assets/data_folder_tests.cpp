#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <set>

#include "engine/assets/pak/pak.hpp"
#include "engine/assets/resources_manager.hpp"
#include "engine/assets/vfs/filesystem.hpp"
#include "engine/platform/filesystem/data_folder.hpp"

using namespace Shard::Engine;
namespace fs = std::filesystem;
namespace DataFolder = Core::Platform::DataFolder;

namespace {

    void Touch(const fs::path& file, const std::string& bytes = "x")
    {
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << bytes;
    }

    class DataFolderTest : public ::testing::Test {
    protected:
        fs::path root;
        Filesystem::AssetIDManager ids;
        Filesystem::FileManager files{ids};

        void SetUp() override
        {
            root = fs::temp_directory_path() / ("shard_data_folder_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            fs::create_directories(root / "resources");
            fs::create_directories(root / "engine");
            files.Init(Filesystem::Path(fs::absolute(root / "resources").generic_string(), true), Filesystem::Path(fs::absolute(root / "engine").generic_string(), true),
                       Filesystem::Path(fs::absolute(root).generic_string(), true));
            ids.InitCounter(501);

            // A landscape with its packs, a plain image, and a folder that merely looks like a data folder
            Touch(root / "engine/asset_database.json", "{}");
            Touch(root / "resources/terrain/earth.landscape", "{}");
            Touch(root / "resources/terrain/earth.landscape.d/layers/height/0.pack", "pack0");
            Touch(root / "resources/terrain/earth.landscape.d/layers/height/1.pack", "pack1");
            Touch(root / "resources/textures/rock.png", "png");
            Touch(root / "resources/shaders.d/plain.txt", "ordinary");
            Touch(root / "resources/orphan.landscape.d/pack", "no asset beside it");
        }

        void TearDown() override
        {
            std::error_code ec;
            fs::remove_all(root, ec);
        }

        std::set<std::string> Names(const std::vector<Filesystem::FileInfos>& list)
        {
            std::set<std::string> names;
            for (const auto& info : list)
                names.insert(fs::path(info.path.full).lexically_relative(fs::absolute(root / "resources")).generic_string());
            return names;
        }
    };
}

TEST(DataFolderNames, OnlyAnExtensionPlusDotDLooksLikeOne)
{
    EXPECT_TRUE(DataFolder::LooksLikeDataFolder("earth.landscape.d"));
    EXPECT_TRUE(DataFolder::LooksLikeDataFolder("a.b.d"));
    EXPECT_TRUE(DataFolder::LooksLikeDataFolder("x.Y.D"));

    EXPECT_FALSE(DataFolder::LooksLikeDataFolder("shaders.d"));      // no extension in front of ".d"
    EXPECT_FALSE(DataFolder::LooksLikeDataFolder(".landscape.d"));   // the asset would have no name
    EXPECT_FALSE(DataFolder::LooksLikeDataFolder("earth.d"));
    EXPECT_FALSE(DataFolder::LooksLikeDataFolder("earth.landscape"));
    EXPECT_FALSE(DataFolder::LooksLikeDataFolder("a.b."));
    EXPECT_FALSE(DataFolder::LooksLikeDataFolder(""));
}

TEST(DataFolderNames, FolderAndOwnerAreInverse)
{
    EXPECT_EQ(DataFolder::FolderOf("terrain/earth.landscape"), "terrain/earth.landscape.d");
    EXPECT_EQ(DataFolder::OwnerOf("terrain/earth.landscape.d"), "terrain/earth.landscape");
    EXPECT_EQ(DataFolder::OwnerOf("terrain\\earth.landscape.d"), "terrain\\earth.landscape");
    EXPECT_EQ(DataFolder::OwnerOf("terrain/shaders.d"), "");
    EXPECT_EQ(DataFolder::OwnerOf("terrain/earth.landscape"), "");
}

TEST_F(DataFolderTest, AFolderIsDataOnlyWhenItsAssetExists)
{
    EXPECT_TRUE(DataFolder::IsDataFolder(root / "resources/terrain/earth.landscape.d"));
    EXPECT_FALSE(DataFolder::IsDataFolder(root / "resources/orphan.landscape.d"));
    EXPECT_FALSE(DataFolder::IsDataFolder(root / "resources/shaders.d"));
    EXPECT_FALSE(DataFolder::IsDataFolder(root / "resources/terrain"));

    EXPECT_TRUE(DataFolder::IsInsideDataFolder(root / "resources/terrain/earth.landscape.d/layers/height/0.pack"));
    EXPECT_TRUE(DataFolder::IsInsideDataFolder(root / "resources/terrain/earth.landscape.d/a/new/file"));   // not there yet : a watcher event
    EXPECT_FALSE(DataFolder::IsInsideDataFolder(root / "resources/terrain/earth.landscape.d"));              // the folder itself is not inside
    EXPECT_FALSE(DataFolder::IsInsideDataFolder(root / "resources/shaders.d/plain.txt"));
    EXPECT_FALSE(DataFolder::IsInsideDataFolder(root / "resources/orphan.landscape.d/pack"));
    EXPECT_FALSE(DataFolder::IsInsideDataFolder(root / "resources/textures/rock.png"));
}

TEST_F(DataFolderTest, ListingNeitherShowsNorEntersADataFolder)
{
    const Filesystem::Path resources(fs::absolute(root / "resources").generic_string(), true);

    const auto all = Names(files.ListDirectory(resources, {}, true, true));
    EXPECT_TRUE(all.count("terrain/earth.landscape"));
    EXPECT_TRUE(all.count("textures/rock.png"));
    EXPECT_FALSE(all.count("terrain/earth.landscape.d"));
    EXPECT_FALSE(all.count("terrain/earth.landscape.d/layers/height/0.pack"));
    // What is not a data folder is listed as ever
    EXPECT_TRUE(all.count("shaders.d"));
    EXPECT_TRUE(all.count("shaders.d/plain.txt"));
    EXPECT_TRUE(all.count("orphan.landscape.d/pack"));

    const auto terrain = Names(files.ListDirectory(Filesystem::Path(fs::absolute(root / "resources/terrain").generic_string(), true), {}, true, false));
    EXPECT_EQ(terrain, std::set<std::string>({ "terrain/earth.landscape" }));
}

TEST_F(DataFolderTest, ScanningTheProjectRegistersNoFileOfADataFolder)
{
    Core::Resources::ResourcesManager manager(files, ids);
    Touch(root / "database.json", "{}");
    manager.ConstructGlobalFileIndex(Filesystem::Path(fs::absolute(root / "resources").generic_string(), true), Filesystem::Path(fs::absolute(root / "database.json").generic_string(), true));

    EXPECT_NE(ids.GetIDFromNameInProject("terrain/earth.landscape").GetAsInt(), ids.GetIDFromNameInProject("nothing/here").GetAsInt());
    for (const auto& [id, info] : ids.AssetIDMap)
        EXPECT_EQ(info->baseInfos.nameInProject.find("earth.landscape.d"), std::string::npos) << info->baseInfos.nameInProject;
    EXPECT_NE(ids.GetAssetFromID(ids.GetIDFromNameInProject("shaders.d/plain.txt")), nullptr);
}

TEST_F(DataFolderTest, ThePakLeavesDataFoldersOutAndReportsThem)
{
    Pak::PakWriter writer;
    std::vector<std::string> dataFolders;
    const size_t added = writer.AddFolder((root / "resources").string(), {}, nullptr, &dataFolders);

    EXPECT_EQ(dataFolders, std::vector<std::string>({ "terrain/earth.landscape.d" }));
    // earth.landscape, rock.png, shaders.d/plain.txt, orphan.landscape.d/pack
    EXPECT_EQ(added, 4u);

    Pak::PakWriter plain;
    EXPECT_EQ(plain.AddFolder((root / "resources").string()), 4u);   // callers that do not ask still never get a data folder in their pak
}

TEST_F(DataFolderTest, DataFolderPathBesideTheAssetThenShippedThenCreated)
{
    const std::string beside = files.DataFolderPath("terrain/earth.landscape");
    EXPECT_EQ(fs::path(beside), (fs::absolute(root / "resources/terrain/earth.landscape.d")));

    EXPECT_TRUE(files.DataFolderPath("textures/rock.png").empty());
    EXPECT_TRUE(files.DataFolderPath("missing.landscape").empty());

    // Created beside the asset in the editor
    const std::string made = files.DataFolderPath("textures/rock.png", true);
    EXPECT_TRUE(fs::is_directory(made));
    EXPECT_EQ(fs::path(made), fs::absolute(root / "resources/textures/rock.png.d"));

    // Names that climb out of the project are refused, create or not
    EXPECT_TRUE(files.DataFolderPath("../outside.landscape", true).empty());
    EXPECT_TRUE(files.DataFolderPath("/etc/passwd", true).empty());
    EXPECT_TRUE(files.DataFolderPath("c:/windows/x.landscape", true).empty());
    EXPECT_TRUE(files.DataFolderPath("", true).empty());
}

TEST_F(DataFolderTest, ACookedProjectFindsItsDataFolderBesideThePak)
{
    // Cooked : resources are unpacked in a cache outside the project, the cooker shipped the folder under shardpak-data
    const fs::path cache = fs::temp_directory_path() / ("shard_cooked_cache_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(cache);
    Filesystem::FileManager cooked(ids);
    cooked.Init(Filesystem::Path(fs::absolute(cache).generic_string(), true), Filesystem::Path(fs::absolute(root / "engine").generic_string(), true),
                Filesystem::Path(fs::absolute(root).generic_string(), true));
    Touch(root / Filesystem::FileManager::kShippedDataFolder / "terrain/earth.landscape.d/layers/height/0.pack");

    EXPECT_EQ(fs::path(cooked.DataFolderPath("terrain/earth.landscape")), fs::absolute(root / Filesystem::FileManager::kShippedDataFolder / "terrain/earth.landscape.d"));

    // Writing from a cooked game goes beside the pak as well, never in the read only cache
    const std::string created = cooked.DataFolderPath("terrain/moon.landscape", true);
    EXPECT_EQ(fs::path(created), fs::absolute(root / Filesystem::FileManager::kShippedDataFolder / "terrain/moon.landscape.d"));
    EXPECT_TRUE(fs::is_directory(created));
    EXPECT_FALSE(fs::exists(cache / "terrain/moon.landscape.d"));

    std::error_code ec;
    fs::remove_all(cache, ec);
}
