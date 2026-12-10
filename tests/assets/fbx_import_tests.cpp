#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "engine/assets/asset_importer.hpp"

using namespace Shard::Engine;

namespace {

    struct Record
    {
        std::string name;
        std::vector<int64_t> ids;
        std::string text;
        std::vector<Record> children;
        std::string type;
    };

    void Append(std::string& out, const void* data, size_t size) { out.append(static_cast<const char*>(data), size); }

    void Write(std::string& out, const Record& record)
    {
        std::string properties;
        const bool link = record.name == "C";
        if (link)
            properties.append("S\2\0\0\0OO", 7);
        for (const int64_t id : record.ids)
        {
            properties += 'L';
            Append(properties, &id, 8);
        }
        if (!record.text.empty())
        {
            const uint32_t length = uint32_t(record.text.size());
            properties += 'S';
            Append(properties, &length, 4);
            properties += record.text;
        }
        if (!record.type.empty())
        {
            const uint32_t length = uint32_t(record.type.size());
            properties += 'S';
            Append(properties, &length, 4);
            properties += record.type;
        }

        const size_t start = out.size();
        out.append(12, '\0');
        out += char(record.name.size());
        out += record.name + properties;
        for (const Record& child : record.children)
            Write(out, child);
        if (!record.children.empty())
            out.append(13, '\0');
        const uint32_t values[3] = { uint32_t(out.size()), uint32_t(record.ids.size() + (record.text.empty() ? 0 : 1) + (record.type.empty() ? 0 : 1) + (link ? 1 : 0)), uint32_t(properties.size()) };
        std::memcpy(out.data() + start, values, sizeof(values));
    }

    std::string Read(const std::string& path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    Record Link(int64_t child, int64_t parent) { return { "C", { child, parent }, "", {} }; }
}

TEST(FbxImport, FileWithoutSeveralMeshesIsCopiedNeverOverwritten)
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "shard_fbx_import";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    std::ofstream(root / "one.fbx") << "; not binary";

    const Filesystem::ImportResult result = Filesystem::AssetImporters::Get().Import((root / "one.fbx").string(), root.string());
    ASSERT_TRUE(result.ok) << result.message;
    ASSERT_EQ(result.outputs.size(), 1u);
    EXPECT_EQ(std::filesystem::path(result.outputs[0]).filename(), "one_1.fbx");
    std::filesystem::remove_all(root);
}

TEST(FbxImport, SeveralMeshesBecomeOneFileEachWithTheirAnimations)
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "shard_fbx_split";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);

    const Record objects{ "Objects", {}, "", {
        { "Geometry", { 1 }, "first_geometry", {}, "Mesh" }, { "Geometry", { 2 }, "second_geometry", {}, "Mesh" },
        { "Model", { 11 }, "first", {} }, { "Model", { 12 }, "second", {} },
        { "Deformer", { 21 }, "second_skin", {} }, { "AnimationCurveNode", { 31 }, "node_motion", {} } } };
    const Record connections{ "Connections", {}, "", { Link(1, 11), Link(2, 12), Link(21, 2), Link(31, 12) } };

    std::string bytes("Kaydara FBX Binary  \0\x1a\0", 23);
    const uint32_t version = 7400;
    Append(bytes, &version, 4);
    Write(bytes, objects);
    Write(bytes, connections);
    bytes.append(13, '\0');
    std::ofstream(root / "two.fbx", std::ios::binary) << bytes;

    const Filesystem::ImportResult result = Filesystem::AssetImporters::Get().Import((root / "two.fbx").string(), (root / "out").string());
    ASSERT_TRUE(result.ok) << result.message;
    ASSERT_EQ(result.outputs.size(), 2u);

    const std::string first = Read(result.outputs[0]), second = Read(result.outputs[1]);
    EXPECT_NE(first.find("first_geometry"), std::string::npos);
    EXPECT_EQ(first.find("second_geometry"), std::string::npos);
    EXPECT_EQ(first.find("second_skin"), std::string::npos);
    EXPECT_NE(second.find("second_skin"), std::string::npos);
    EXPECT_EQ(second.find("first_geometry"), std::string::npos);
    EXPECT_NE(first.find("node_motion"), std::string::npos) << "the animation of a node stays";
    EXPECT_NE(second.find("node_motion"), std::string::npos);
    std::filesystem::remove_all(root);
}

TEST(FbxImport, AsciiFileIsSplitToo)
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "shard_fbx_ascii";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    std::ofstream(root / "two.fbx") << "; FBX 7.4.0 project file\n"
        "Objects:  {\n"
        "  Geometry: 1, \"Geometry::\", \"Mesh\" { Note: \"first_geometry }\" }\n"
        "  Geometry: 2, \"Geometry::\", \"Mesh\" { Note: \"second_geometry\" }\n"
        "  Model: 11, \"Model::first\", \"Mesh\" {\n  }\n"
        "  Model: 12, \"Model::second\", \"Mesh\" {\n  }\n"
        "}\n"
        "Connections:  {\n"
        "  ;Geometry::, Model::first\n  C: \"OO\",1,11\n\n"
        "  C: \"OO\",2,12\n"
        "}\n";

    const Filesystem::ImportResult result = Filesystem::AssetImporters::Get().Import((root / "two.fbx").string(), (root / "out").string());
    ASSERT_TRUE(result.ok) << result.message;
    ASSERT_EQ(result.outputs.size(), 2u);
    EXPECT_EQ(std::filesystem::path(result.outputs[1]).filename(), "second.fbx");

    const std::string first = Read(result.outputs[0]);
    EXPECT_NE(first.find("first_geometry"), std::string::npos);
    EXPECT_EQ(first.find("second_geometry"), std::string::npos);
    EXPECT_NE(first.find("C: \"OO\",1,11"), std::string::npos);
    EXPECT_EQ(first.find("C: \"OO\",2,12"), std::string::npos);
    EXPECT_NE(first.find("Model::second"), std::string::npos) << "nodes stay";
    std::filesystem::remove_all(root);
}
