#include "engine/assets/asset_importer.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string_view>

namespace Shard::Engine::Filesystem {

    namespace {
        std::string Lower(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            return s;
        }

        namespace fs = std::filesystem;

        constexpr std::string_view kFbxMagic("Kaydara FBX Binary  \0\x1a\0", 23);
        constexpr size_t kFbxHeaderSize = 27;

        struct FbxRecord {
            std::string name;
            uint64_t propertyCount = 0;
            std::string properties;
            bool nested = false;
            std::vector<FbxRecord> children;
        };

        // Binary FBX as a tree of records whose properties are kept as raw bytes, so that what is not removed is written back unchanged.
        struct FbxDocument {
            std::string header;
            std::vector<FbxRecord> records;
            std::string footer;
            size_t offsetSize = 4;

            bool Read(const std::string& data)
            {
                if(data.size() < kFbxHeaderSize || std::string_view(data).substr(0, kFbxMagic.size()) != kFbxMagic)
                    return false;
                header = data.substr(0, kFbxHeaderSize);
                uint32_t version = 0;
                std::memcpy(&version, data.data() + kFbxMagic.size(), sizeof(version));
                offsetSize = version >= 7500 ? 8 : 4;

                size_t at = kFbxHeaderSize;
                if(!ReadList(data, at, data.size(), records, 0))
                    return false;
                footer = data.substr(at);
                return true;
            }

            std::string Write() const
            {
                std::string out = header;
                for(const FbxRecord& record : records)
                    WriteRecord(out, record);
                out.append(offsetSize * 3 + 1, '\0');
                return out + footer;
            }

        private:
            // Stops after the null record that closes a list.
            bool ReadList(const std::string& data, size_t& at, size_t end, std::vector<FbxRecord>& out, int depth) const
            {
                const size_t headerSize = offsetSize * 3 + 1;
                while(depth < 64 && at + headerSize <= end){
                    uint64_t values[3] = {};
                    for(int i = 0; i < 3; i++)
                        std::memcpy(&values[i], data.data() + at + offsetSize * i, offsetSize);
                    const size_t nameLength = uint8_t(data[at + offsetSize * 3]);
                    if(values[0] == 0){
                        at += headerSize;
                        return true;
                    }
                    const size_t body = at + headerSize + nameLength;
                    if(values[0] > end || body > values[0] || values[2] > values[0] - body)
                        return false;

                    FbxRecord record;
                    record.name = data.substr(at + headerSize, nameLength);
                    record.propertyCount = values[1];
                    record.properties = data.substr(body, size_t(values[2]));
                    size_t child = body + size_t(values[2]);
                    record.nested = child < values[0];
                    if(record.nested && !ReadList(data, child, size_t(values[0]), record.children, depth + 1))
                        return false;
                    at = size_t(values[0]);
                    out.push_back(std::move(record));
                }
                return false;
            }

            void WriteRecord(std::string& out, const FbxRecord& record) const
            {
                const size_t start = out.size();
                out.append(offsetSize * 3, '\0');
                out += char(record.name.size());
                out += record.name;
                out += record.properties;
                for(const FbxRecord& child : record.children)
                    WriteRecord(out, child);
                if(record.nested)
                    out.append(offsetSize * 3 + 1, '\0');
                const uint64_t values[3] = { out.size(), record.propertyCount, record.properties.size() };
                for(int i = 0; i < 3; i++)
                    std::memcpy(out.data() + start + offsetSize * i, &values[i], offsetSize);
            }
        };

        struct FbxProperty {
            int64_t integer = 0;
            std::string text;
        };

        // The leading integer and string properties, which is all an object or a connection needs.
        std::vector<FbxProperty> LeadingProperties(const FbxRecord& record)
        {
            std::vector<FbxProperty> out;
            const std::string& p = record.properties;
            size_t at = 0;
            while(at < p.size()){
                const char type = p[at++];
                FbxProperty property;
                if(type == 'L' && at + 8 <= p.size()){
                    std::memcpy(&property.integer, p.data() + at, 8);
                    at += 8;
                } else if(type == 'S' && at + 4 <= p.size()){
                    uint32_t length = 0;
                    std::memcpy(&length, p.data() + at, 4);
                    at += 4;
                    if(length > p.size() - at)
                        break;
                    property.text = p.substr(at, length);
                    at += length;
                } else {
                    break;
                }
                out.push_back(std::move(property));
            }
            return out;
        }

        std::string FileSafe(const std::string& name)
        {
            std::string out;
            for(const char c : name)
                out += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || static_cast<unsigned char>(c) >= 0x80) ? c : '_';
            return out.empty() ? "mesh" : out;
        }

        fs::path Unused(const fs::path& directory, const std::string& stem, const std::string& extension)
        {
            fs::path candidate = directory / fs::u8path(stem + extension);
            for(int n = 1; fs::exists(candidate); n++)
                candidate = directory / fs::u8path(stem + "_" + std::to_string(n) + extension);
            return candidate;
        }

        struct FbxMeshNode {
            int64_t model = 0;
            std::string name;
        };

        // What the split needs to know of a file, whatever its format. `ref` is the position of the entry in its section.
        struct FbxObject {
            std::string kind;
            int64_t id = 0;
            std::string name;
            std::string type;
            size_t ref = 0;
        };

        struct FbxLink {
            int64_t child = 0, parent = 0;
            size_t ref = 0;
        };

        struct FbxContent {
            std::vector<FbxObject> objects;
            std::vector<FbxLink> links;
        };

        struct FbxRemoval {
            std::set<size_t> objects, links;
        };

        FbxContent ContentOf(const FbxDocument& document)
        {
            FbxContent content;
            for(const FbxRecord& section : document.records){
                for(size_t i = 0; i < section.children.size(); i++){
                    const FbxRecord& record = section.children[i];
                    const std::vector<FbxProperty> p = LeadingProperties(record);
                    if(section.name == "Objects" && !p.empty())
                        content.objects.push_back({ record.name, p[0].integer, p.size() >= 2 ? p[1].text.substr(0, p[1].text.find('\0')) : std::string(), p.size() >= 3 ? p[2].text : std::string(), i });
                    else if(section.name == "Connections" && p.size() >= 3)
                        content.links.push_back({ p[1].integer, p[2].integer, i });
                }
            }
            return content;
        }

        std::string Without(const FbxDocument& source, const FbxRemoval& removal)
        {
            FbxDocument out = source;
            for(FbxRecord& section : out.records){
                const std::set<size_t>* refs = section.name == "Objects" ? &removal.objects : section.name == "Connections" ? &removal.links : nullptr;
                if(!refs)
                    continue;
                std::vector<FbxRecord> kept;
                for(size_t i = 0; i < section.children.size(); i++)
                    if(!refs->count(i))
                        kept.push_back(std::move(section.children[i]));
                section.children = std::move(kept);
            }
            return out.Write();
        }

        // ASCII FBX (7.x, where objects have numeric ids) : the entries are located in the text, which is cut and otherwise left untouched.
        struct FbxTextEntry {
            std::string key;
            size_t begin = 0, end = 0;
            size_t properties = 0, propertiesEnd = 0;
            size_t body = 0, bodyEnd = 0;
        };

        // Past the string or comment starting at `at`, or `at` itself when there is none.
        size_t SkipQuoted(const std::string& text, size_t at, size_t end)
        {
            if(at >= end || (text[at] != '"' && text[at] != ';'))
                return at;
            const size_t close = text.find(text[at] == '"' ? '"' : '\n', at + 1);
            if(close == std::string::npos || close >= end)
                return end;
            return text[at] == '"' ? close + 1 : close;
        }

        std::vector<FbxTextEntry> TextEntries(const std::string& text, size_t at, size_t end)
        {
            auto space = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
            std::vector<FbxTextEntry> out;
            while(at < end){
                if(space(text[at])){
                    at++;
                    continue;
                }
                if(text[at] == ';'){
                    at = SkipQuoted(text, at, end);
                    continue;
                }
                const size_t colon = text.find(':', at);
                if(colon == std::string::npos || colon >= end)
                    break;

                FbxTextEntry entry;
                entry.key = text.substr(at, colon - at);
                entry.begin = at;
                entry.properties = colon + 1;

                char last = ':';
                size_t i = colon + 1;
                while(i < end){
                    const char c = text[i];
                    if(c == '"'){
                        i = SkipQuoted(text, i, end);
                        last = '"';
                        continue;
                    }
                    if(c == '{' || c == ';')
                        break;
                    if(c == '\n' && last != ',' && last != ':'){
                        size_t next = i;
                        while(next < end && space(text[next]))
                            next++;
                        if(next >= end || text[next] != ',')
                            break;
                    }
                    if(!space(c))
                        last = c;
                    i++;
                }
                entry.propertiesEnd = i;

                if(i < end && text[i] == '{'){
                    entry.body = ++i;
                    for(int depth = 1; i < end && depth > 0;){
                        const size_t skipped = SkipQuoted(text, i, end);
                        if(skipped != i){
                            i = skipped;
                            continue;
                        }
                        depth += text[i] == '{' ? 1 : text[i] == '}' ? -1 : 0;
                        i++;
                    }
                    entry.bodyEnd = i > entry.body ? i - 1 : entry.body;
                } else if(i < end && text[i] == ';'){
                    i = SkipQuoted(text, i, end);
                }
                entry.end = i;
                at = std::max(i, colon + 1);
                out.push_back(std::move(entry));
            }
            return out;
        }

        std::vector<std::string> TextProperties(const std::string& text, const FbxTextEntry& entry)
        {
            std::vector<std::string> out(1);
            bool quoted = false;
            for(size_t i = entry.properties; i < entry.propertiesEnd; i++){
                const char c = text[i];
                if(c == '"')
                    quoted = !quoted;
                else if(c == ',' && !quoted)
                    out.emplace_back();
                else if(quoted || !std::isspace(static_cast<unsigned char>(c)))
                    out.back() += c;
            }
            return out;
        }

        bool TextId(const std::string& property, int64_t& id)
        {
            const char* end = property.data() + property.size();
            const auto parsed = std::from_chars(property.data(), end, id);
            return parsed.ec == std::errc() && parsed.ptr == end;
        }

        struct FbxText {
            std::string text;
            std::vector<FbxTextEntry> objects, connections;

            FbxContent Read(std::string data)
            {
                text = std::move(data);
                for(const FbxTextEntry& section : TextEntries(text, 0, text.size())){
                    if(section.key == "Objects")
                        objects = TextEntries(text, section.body, section.bodyEnd);
                    else if(section.key == "Connections")
                        connections = TextEntries(text, section.body, section.bodyEnd);
                }

                FbxContent content;
                for(size_t i = 0; i < objects.size(); i++){
                    const std::vector<std::string> p = TextProperties(text, objects[i]);
                    int64_t id = 0;
                    if(!TextId(p[0], id))
                        continue;
                    std::string name = p.size() >= 2 ? p[1] : std::string();
                    if(const size_t prefix = name.find("::"); prefix != std::string::npos)
                        name.erase(0, prefix + 2);
                    content.objects.push_back({ objects[i].key, id, name, p.size() >= 3 ? p[2] : std::string(), i });
                }
                for(size_t i = 0; i < connections.size(); i++){
                    const std::vector<std::string> p = TextProperties(text, connections[i]);
                    int64_t child = 0, parent = 0;
                    if(p.size() >= 3 && TextId(p[1], child) && TextId(p[2], parent))
                        content.links.push_back({ child, parent, i });
                }
                return content;
            }

            std::string Without(const FbxRemoval& removal) const
            {
                std::vector<std::pair<size_t, size_t>> cuts;
                for(const size_t ref : removal.objects)
                    cuts.emplace_back(objects[ref].begin, objects[ref].end);
                for(const size_t ref : removal.links)
                    cuts.emplace_back(connections[ref].begin, connections[ref].end);
                std::sort(cuts.begin(), cuts.end());

                std::string out;
                out.reserve(text.size());
                size_t at = 0;
                for(const auto& [begin, end] : cuts){
                    out.append(text, at, begin - at);
                    at = end;
                }
                out.append(text, at, std::string::npos);
                return out;
            }
        };

        // The geometry of the other meshes goes, and what only served it (skins, blend shapes and their curves). Nodes, bones and animations stay.
        FbxRemoval KeepOneMesh(const FbxContent& content, int64_t keptModel, const std::set<int64_t>& meshModels,
                               const std::set<int64_t>& geometries, const std::set<int64_t>& dependents)
        {
            auto dropped = [&](int64_t child, int64_t parent) {
                return geometries.count(child) && meshModels.count(parent) && parent != keptModel;
            };

            std::map<int64_t, std::vector<int64_t>> parents;
            std::set<int64_t> linked;
            for(const FbxLink& link : content.links){
                linked.insert(link.child);
                if(!dropped(link.child, link.parent))
                    parents[link.child].push_back(link.parent);
            }

            std::set<int64_t> removed;
            for(bool changed = true; changed;){
                changed = false;
                for(const int64_t id : linked){
                    if(removed.count(id) || (!geometries.count(id) && !dependents.count(id)))
                        continue;
                    const std::vector<int64_t>& list = parents[id];
                    if(std::all_of(list.begin(), list.end(), [&](int64_t parent) { return removed.count(parent) > 0; })){
                        removed.insert(id);
                        changed = true;
                    }
                }
            }

            FbxRemoval removal;
            for(const FbxObject& object : content.objects)
                if(removed.count(object.id))
                    removal.objects.insert(object.ref);
            for(const FbxLink& link : content.links)
                if(removed.count(link.child) || removed.count(link.parent) || dropped(link.child, link.parent))
                    removal.links.insert(link.ref);
            return removal;
        }

        // An FBX with several meshes becomes a folder with one FBX per mesh. Any other file is copied as it is.
        ImportResult ImportFbx(const std::string& sourcePath, const std::string& outputDirectory)
        {
            ImportResult result;
            const fs::path source = fs::u8path(sourcePath), directory = fs::u8path(outputDirectory);

            std::string data;
            {
                std::ifstream in(source, std::ios::binary);
                if(!in.is_open()){
                    result.message = "couldn't read '" + sourcePath + "'";
                    return result;
                }
                data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            }

            FbxDocument document;
            FbxText ascii;
            const bool binary = std::string_view(data).substr(0, kFbxMagic.size()) == kFbxMagic;
            FbxContent content;
            if(!binary)
                content = ascii.Read(std::move(data));
            else if(document.Read(data))
                content = ContentOf(document);
            data = std::string();

            std::set<int64_t> geometries, dependents;
            std::map<int64_t, std::string> models;
            std::vector<FbxMeshNode> meshes;
            std::set<int64_t> meshModels;
            for(const FbxObject& object : content.objects){
                // Curves and surfaces are geometries too : they are left where they are.
                if(object.kind == "Geometry" && object.type == "Mesh")
                    geometries.insert(object.id);
                else if((object.kind == "Geometry" && object.type == "Shape") || object.kind == "Deformer" || object.kind == "AnimationCurveNode" || object.kind == "AnimationCurve")
                    dependents.insert(object.id);
                else if(object.kind == "Model")
                    models[object.id] = object.name;
            }
            for(const FbxLink& link : content.links){
                if(!geometries.count(link.child))
                    continue;
                const auto model = models.find(link.parent);
                if(model != models.end() && meshModels.insert(model->first).second)
                    meshes.push_back({ model->first, model->second });
            }

            std::error_code ec;
            if(meshes.size() < 2){
                const fs::path target = Unused(directory, source.stem().u8string(), source.extension().u8string());
                fs::copy_file(source, target, ec);
                if(ec){
                    result.message = ec.message();
                    return result;
                }
                result.outputs.push_back(target.u8string());
                result.ok = true;
                return result;
            }

            const fs::path folder = Unused(directory, source.stem().u8string(), "");
            fs::create_directories(folder, ec);
            std::set<std::string> used;
            for(const FbxMeshNode& mesh : meshes){
                const std::string base = FileSafe(mesh.name);
                std::string name = base;
                for(int n = 1; !used.insert(Lower(name)).second; n++)
                    name = base + "_" + std::to_string(n);

                const fs::path target = folder / fs::u8path(name + ".fbx");
                const FbxRemoval removal = KeepOneMesh(content, mesh.model, meshModels, geometries, dependents);
                const std::string bytes = binary ? Without(document, removal) : ascii.Without(removal);
                std::ofstream out(target, std::ios::binary | std::ios::trunc);
                out.write(bytes.data(), std::streamsize(bytes.size()));
                out.flush();
                if(!out.good()){
                    result.message = "couldn't write '" + target.u8string() + "'";
                    return result;
                }
                result.outputs.push_back(target.u8string());
            }
            result.ok = true;
            return result;
        }

        const std::shared_ptr<AssetImporterExtension>& BuiltinFbxImporter()
        {
            static const auto importer = std::make_shared<AssetImporterExtension>(AssetImporterExtension{ "fbx", { ".fbx" }, ImportFbx });
            return importer;
        }
    }

    AssetImporters& AssetImporters::Get()
    {
        static AssetImporters importers;
        return importers;
    }

    void AssetImporters::Register(std::shared_ptr<AssetImporterExtension> importer)
    {
        if(!importer)
            return;
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Importers.push_back(std::move(importer));
    }

    void AssetImporters::Unregister(const std::shared_ptr<AssetImporterExtension>& importer)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Importers.erase(std::remove(m_Importers.begin(), m_Importers.end(), importer), m_Importers.end());
    }

    std::shared_ptr<AssetImporterExtension> AssetImporters::Find(const std::string& path) const
    {
        const std::string ext = Lower(std::filesystem::path(path).extension().string());
        if(ext.empty())
            return nullptr;
        std::lock_guard<std::mutex> lock(m_Mutex);
        for(const auto& importer : m_Importers){
            for(const std::string& e : importer->extensions){
                std::string want = Lower(e);
                if(!want.empty() && want[0] != '.')
                    want = "." + want;
                if(want == ext)
                    return importer;
            }
        }
        // After the plugins, which may replace it.
        return ext == ".fbx" ? BuiltinFbxImporter() : nullptr;
    }

    ImportResult AssetImporters::Import(const std::string& sourcePath, const std::string& outputDirectory) const
    {
        ImportResult result;
        std::error_code ec;
        if(!std::filesystem::is_regular_file(sourcePath, ec)){
            result.message = "'" + sourcePath + "' does not exist";
            return result;
        }
        auto importer = Find(sourcePath);
        if(!importer || !importer->import){
            result.message = "no importer takes '" + std::filesystem::path(sourcePath).extension().string() + "' files";
            return result;
        }
        std::filesystem::create_directories(outputDirectory, ec);
        try{
            result = importer->import(sourcePath, outputDirectory);
        } catch(const std::exception& e){
            result = ImportResult{};
            result.message = std::string("the importer '") + importer->name + "' threw : " + e.what();
        } catch(...){
            result = ImportResult{};
            result.message = std::string("the importer '") + importer->name + "' threw";
        }
        return result;
    }

    std::vector<std::string> AssetImporters::Extensions() const
    {
        std::vector<std::string> out;
        std::lock_guard<std::mutex> lock(m_Mutex);
        for(const auto& importer : m_Importers)
            for(const std::string& e : importer->extensions)
                out.push_back(Lower(e));
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }
}
