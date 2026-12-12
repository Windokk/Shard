#include "engine/platform/filesystem/data_folder.hpp"
#include "resources_manager.hpp"

#include <algorithm>
#include <filesystem>

#include "engine/assets/asset_database_serializer.hpp"
#include "engine/core/diagnostics/logger.hpp"

namespace Shard::Engine::Core::Resources{

    using namespace Filesystem;

    ResourcesManager::ResourcesManager(Filesystem::FileManager& fileManager, Filesystem::AssetIDManager& assetIDManager)
        : files(&fileManager), ids(&assetIDManager)
    {
    }

    void ResourcesManager::RegisterKind(AssetKind kind, AssetKindInfo info)
    {
        const size_t index = static_cast<size_t>(kind);
        if(kinds.size() <= index){
            kinds.resize(index + 1);
            resident.resize(index + 1);
        }
        kinds[index] = std::move(info);
    }

    AssetKind ResourcesManager::AllocateUserKind() const
    {
        size_t index = static_cast<size_t>(AssetKind::FirstUser);
        while(index < kinds.size() && kinds[index])
            ++index;
        return static_cast<AssetKind>(index);
    }

    bool ResourcesManager::UnregisterKind(AssetKind kind)
    {
        const size_t index = static_cast<size_t>(kind);
        if(index >= kinds.size() || !kinds[index])
            return false;

        for(auto it = dependencies.begin(); it != dependencies.end();){
            if(it->first.kind == kind) it = dependencies.erase(it); else ++it;
        }
        for(auto it = retainCount.begin(); it != retainCount.end();){
            if(it->first.kind == kind) it = retainCount.erase(it); else ++it;
        }
        for(auto it = evictionCandidates.begin(); it != evictionCandidates.end();){
            if(it->kind == kind) it = evictionCandidates.erase(it); else ++it;
        }
        if(index < resident.size())
            resident[index].clear();
        kinds[index].reset();
        return true;
    }

    const AssetKindInfo* ResourcesManager::KindInfo(AssetKind kind) const
    {
        const size_t index = static_cast<size_t>(kind);
        if(index >= kinds.size() || !kinds[index])
            return nullptr;
        return &*kinds[index];
    }

    int ResourcesManager::ConstructGlobalFileIndex(const Filesystem::Path &projectResDir, const Filesystem::Path &projectDatabasePath)
    {
        Filesystem::Path engineDataBasePath = files->GetEngineResRoot() / "asset_database.json";

        Serialization::DeserializeAssetDataBase(files->GetEngineResRoot(), engineDataBasePath, *files, *ids);

        Serialization::DeserializeAssetDataBase(projectResDir, projectDatabasePath, *files, *ids, Filesystem::kFirstProjectAssetID);

        return RegisterUnknownFiles(projectResDir);
    }

    int ResourcesManager::RegisterUnknownFiles(const Filesystem::Path &directory)
    {
        namespace fs = std::filesystem;

        std::error_code ec;
        std::vector<fs::path> found;
        fs::recursive_directory_iterator it(fs::u8path(directory.full), fs::directory_options::skip_permission_denied, ec), end;
        for(; !ec && it != end; it.increment(ec)){
            // The data folder of an asset (a landscape's packs) is not made of assets : leave it alone, whatever it holds
            if(it->is_directory(ec) && Core::Platform::DataFolder::IsDataFolder(it->path())){
                it.disable_recursion_pending();
                continue;
            }

            const std::string name = it->path().filename().u8string();
            const std::string extension = it->path().extension().u8string();
            if(name.empty() || name.front() == '.' || name.front() == '~' || name.back() == '~' ||
               extension == ".tmp" || extension == ".swp" || extension == ".part" || extension == ".bak"){
                if(it->is_directory(ec))
                    it.disable_recursion_pending();
                continue;
            }
            if(it->is_regular_file(ec))
                found.push_back(it->path());
        }
        // The same files give the same IDs on every machine.
        std::sort(found.begin(), found.end());

        const size_t before = ids->AssetIDMap.size();
        for(const fs::path& file : found)
            files->RegisterAsset(Filesystem::Path(file.u8string(), true));
        return int(ids->AssetIDMap.size() - before);
    }

    std::shared_ptr<void> ResourcesManager::GetRaw(AssetKind kind, const std::string &pathInProject)
    {
        const size_t index = static_cast<size_t>(kind);

        if(index < resident.size()){
            auto it = resident[index].find(pathInProject);
            if(it != resident[index].end())
                return it->second;
        }

        const AssetKindInfo* info = KindInfo(kind);
        if(!info || !info->load){
            DEBUG_ERROR("No loader registered for asset kind " + std::to_string(index) + " (" + pathInProject + ")");
            return nullptr;
        }

        const std::string databaseName = pathInProject + info->nameSuffix;
        const Filesystem::AssetID id = ids->GetIDFromNameInProject(databaseName);
        std::shared_ptr<Filesystem::AssetInfos> assetInfos = ids->GetAssetFromID(id);

        if(assetInfos == nullptr){
            if(!info->unknownMessage.empty())
                DEBUG_ERROR(info->unknownMessage + pathInProject);
            return nullptr;
        }

        std::shared_ptr<void> resource = info->load(pathInProject, *assetInfos);
        if(!resource)
            return nullptr;

        resident[index].emplace(pathInProject, resource);
        if(info->setAssetID)
            info->setAssetID(resource.get(), id);

        // A material stores raw GL texture handles, so the graph edge (not its own pointers) keeps them alive. Same for a world and its meshes.
        if(info->dependencies)
            SetDependencies({kind, pathInProject}, info->dependencies(assetInfos->baseInfos.path));

        return resource;
    }

    void ResourcesManager::AdoptRaw(AssetKind kind, const std::string &pathInProject, std::shared_ptr<void> resource)
    {
        const AssetKindInfo* info = KindInfo(kind);
        if(!info){
            DEBUG_ERROR("No kind registered for asset kind " + std::to_string(static_cast<size_t>(kind)) + " (" + pathInProject + ")");
            return;
        }

        auto [it, inserted] = resident[static_cast<size_t>(kind)].emplace(pathInProject, std::move(resource));
        if(inserted && info->setAssetID)
            info->setAssetID(it->second.get(), ids->GetIDFromNameInProject(pathInProject + info->nameSuffix));
    }

    bool ResourcesManager::Reload(AssetKind kind, const std::string &pathInProject)
    {
        const size_t index = static_cast<size_t>(kind);
        if(index >= resident.size())
            return false;
        auto it = resident[index].find(pathInProject);
        if(it == resident[index].end())
            return false;

        const AssetKindInfo* info = KindInfo(kind);
        if(!info || !info->reload)
            return false;

        std::shared_ptr<Filesystem::AssetInfos> assetInfos = ids->GetAssetFromID(ids->GetIDFromNameInProject(pathInProject + info->nameSuffix));
        if(!assetInfos || assetInfos->baseInfos.nameInProject != pathInProject + info->nameSuffix)
            return false;

        // Held across the reload: the resource must not go away if the reload callback touches the cache
        std::shared_ptr<void> keepAlive = it->second;
        if(!info->reload(keepAlive.get(), pathInProject, *assetInfos))
            return false;

        if(info->dependencies)
            SetDependencies({kind, pathInProject}, info->dependencies(assetInfos->baseInfos.path));
        return true;
    }

    bool ResourcesManager::Replace(AssetKind kind, const std::string &pathInProject)
    {
        const size_t index = static_cast<size_t>(kind);
        if(index >= resident.size() || resident[index].find(pathInProject) == resident[index].end())
            return false;

        const AssetKindInfo* info = KindInfo(kind);
        if(!info || !info->load)
            return false;

        const std::string databaseName = pathInProject + info->nameSuffix;
        const Filesystem::AssetID id = ids->GetIDFromNameInProject(databaseName);
        std::shared_ptr<Filesystem::AssetInfos> assetInfos = ids->GetAssetFromID(id);
        if(!assetInfos || assetInfos->baseInfos.nameInProject != databaseName)
            return false;

        std::shared_ptr<void> fresh = info->load(pathInProject, *assetInfos);
        if(!fresh)
            return false;

        if(info->setAssetID)
            info->setAssetID(fresh.get(), id);
        resident[index][pathInProject] = std::move(fresh);

        if(info->dependencies)
            SetDependencies({kind, pathInProject}, info->dependencies(assetInfos->baseInfos.path));
        return true;
    }

    std::vector<ResourceKey> ResourcesManager::ResidentOwnersOf(const ResourceKey &key) const
    {
        std::vector<ResourceKey> owners;
        for(const auto& [owner, deps] : dependencies){
            if(std::find(deps.begin(), deps.end(), key) != deps.end() && IsResident(owner))
                owners.push_back(owner);
        }
        return owners;
    }

    std::vector<std::string> ResourcesManager::ResidentPaths(AssetKind kind) const
    {
        std::vector<std::string> paths;
        const size_t index = static_cast<size_t>(kind);
        if(index < resident.size()){
            for(const auto& entry : resident[index])
                paths.push_back(entry.first);
        }
        return paths;
    }

    void ResourcesManager::RenameResident(const std::string &oldName, const std::string &newName, bool isDirectory)
    {
        auto renamed = [&](const std::string& path, std::string& out){
            if(path == oldName){ out = newName; return true; }
            if(isDirectory && path.size() > oldName.size() && path.compare(0, oldName.size(), oldName) == 0 && path[oldName.size()] == '/'){
                out = newName + path.substr(oldName.size());
                return true;
            }
            return false;
        };
        auto follows = [&](AssetKind kind){
            const AssetKindInfo* info = KindInfo(kind);
            return info && info->nameSuffix.empty();
        };
        auto remap = [&](ResourceKey& key){
            std::string target;
            if(follows(key.kind) && renamed(key.path, target))
                key.path = target;
        };

        for(size_t i = 0; i < resident.size(); i++){
            if(!follows(static_cast<AssetKind>(i)))
                continue;
            std::unordered_map<std::string, std::shared_ptr<void>> moved;
            for(auto it = resident[i].begin(); it != resident[i].end();){
                std::string target;
                if(renamed(it->first, target)){
                    moved.emplace(std::move(target), std::move(it->second));
                    it = resident[i].erase(it);
                }
                else
                    ++it;
            }
            for(auto& entry : moved)
                resident[i].emplace(entry.first, std::move(entry.second));
        }

        decltype(retainCount) newRetains;
        for(auto& [key, count] : retainCount){
            ResourceKey k = key;
            remap(k);
            newRetains[k] += count;
        }
        retainCount = std::move(newRetains);

        decltype(dependencies) newDependencies;
        for(auto& [owner, deps] : dependencies){
            ResourceKey o = owner;
            remap(o);
            for(ResourceKey& dep : deps)
                remap(dep);
            newDependencies[o] = std::move(deps);
        }
        dependencies = std::move(newDependencies);

        decltype(evictionCandidates) newCandidates;
        for(const ResourceKey& key : evictionCandidates){
            ResourceKey k = key;
            remap(k);
            newCandidates.insert(k);
        }
        evictionCandidates = std::move(newCandidates);
    }

    bool ResourcesManager::Has(AssetKind kind, const std::string &pathInProject) const
    {
        const size_t index = static_cast<size_t>(kind);
        return index < resident.size() && resident[index].find(pathInProject) != resident[index].end();
    }

    void ResourcesManager::Unload(AssetKind kind, const std::string &pathInProject)
    {
        const size_t index = static_cast<size_t>(kind);
        if(index < resident.size())
            resident[index].erase(pathInProject);

        const AssetKindInfo* info = KindInfo(kind);
        if(info && info->dependencies)
            ReleaseDependencies({kind, pathInProject});
    }

    bool ResourcesManager::ResolveAsset(const std::string& pathInProject, Filesystem::AssetID& outID) const
    {
        Filesystem::AssetID id = ids->GetIDFromNameInProject(pathInProject);
        auto info = ids->GetAssetFromID(id);
        if(!info || info->baseInfos.nameInProject != pathInProject)
            return false;
        outID = id;
        return true;
    }

    std::vector<PrefetchTask> ResourcesManager::PlanPrefetch(const std::string& ownerPathInProject)
    {
        std::vector<PrefetchTask> tasks;
        std::unordered_set<ResourceKey, ResourceKeyHash> seen;

        std::function<void(const std::string&, const Filesystem::Path&, const AssetKindInfo&)> visitOwner =
            [&](const std::string&, const Filesystem::Path& file, const AssetKindInfo& ownerInfo)
        {
            for(const ResourceKey& key : ownerInfo.dependencies(file)){
                if(!seen.insert(key).second)
                    continue;

                const AssetKindInfo* info = KindInfo(key.kind);
                if(!info)
                    continue;

                Filesystem::AssetID id;
                if(!ResolveAsset(key.path, id))
                    continue;
                Filesystem::Path keyFile = ids->GetAssetFromID(id)->baseInfos.path;

                if(info->dependencies)
                    visitOwner(key.path, keyFile, *info);

                if(!info->prefetch || Has(key.kind, key.path))
                    continue;

                PrefetchTask task;
                task.key = key;
                task.decode = [this, fn = info->prefetch, key, keyFile](){ return fn(*this, key.path, keyFile); };
                tasks.push_back(std::move(task));
            }
        };

        Filesystem::AssetID ownerID;
        if(!ResolveAsset(ownerPathInProject, ownerID))
            return tasks;

        auto ownerAsset = ids->GetAssetFromID(ownerID);
        for(size_t i = 0; i < kinds.size(); i++){
            if(kinds[i] && kinds[i]->dependencies && kinds[i]->ownerType && *kinds[i]->ownerType == ownerAsset->baseInfos.type){
                visitOwner(ownerPathInProject, ownerAsset->baseInfos.path, *kinds[i]);
                break;
            }
        }

        return tasks;
    }

    long ResourcesManager::UseCount(const ResourceKey& key) const
    {
        const size_t index = static_cast<size_t>(key.kind);
        if(index >= resident.size())
            return 0;
        auto it = resident[index].find(key.path);
        return it == resident[index].end() ? 0 : it->second.use_count();
    }

    void ResourcesManager::SetDependencies(const ResourceKey &owner, const std::vector<ResourceKey> &deps)
    {
        ReleaseDependencies(owner);

        std::vector<ResourceKey> unique;
        std::unordered_set<ResourceKey, ResourceKeyHash> seen;
        for(auto& dep : deps){
            if(seen.insert(dep).second){
                unique.push_back(dep);
                retainCount[dep]++;
            }
        }
        dependencies[owner] = unique;

        StoreDependencies(owner, unique);
    }

    void ResourcesManager::StoreDependencies(const ResourceKey &owner, const std::vector<ResourceKey> &unique)
    {
        Filesystem::AssetID ownerID;
        if(!ResolveAsset(owner.path, ownerID))
            return;

        std::vector<Filesystem::AssetID> assetIDs;
        auto addID = [&](const std::string& name){
            Filesystem::AssetID id;
            if(ResolveAsset(name, id) && std::find(assetIDs.begin(), assetIDs.end(), id) == assetIDs.end())
                assetIDs.push_back(id);
        };
        for(auto& dep : unique){
            const AssetKindInfo* info = KindInfo(dep.kind);
            if(info){
                for(const std::string& suffix : info->dependencySuffixes)
                    addID(dep.path + suffix);
            }
            else
                addID(dep.path);
        }
        ids->GetAssetFromID(ownerID)->dependencies = assetIDs;
    }

    void ResourcesManager::ReleaseDependencies(const ResourceKey &owner)
    {
        auto it = dependencies.find(owner);
        if(it == dependencies.end())
            return;

        for(auto& dep : it->second){
            auto count = retainCount.find(dep);
            if(count != retainCount.end() && --count->second <= 0)
                retainCount.erase(count);
            evictionCandidates.insert(dep);
        }
        dependencies.erase(it);
    }

    bool ResourcesManager::IsResident(const ResourceKey &key) const
    {
        return Has(key.kind, key.path);
    }

    bool ResourcesManager::IsEvictable(const ResourceKey &key) const
    {
        // Worlds are owned by the WorldManager (Unload), never swept
        const AssetKindInfo* info = KindInfo(key.kind);
        if(!info || !info->evictable || retainCount.count(key) > 0)
            return false;

        if(UseCount(key) != 1)
            return false;

        // Engine resources back the renderer and are used by materials without being listed anywhere, so always resident
        const std::string assetName = key.path + info->nameSuffix;

        Filesystem::AssetID id = ids->GetIDFromNameInProject(assetName);
        auto assetInfos = ids->GetAssetFromID(id);
        return assetInfos && assetInfos->baseInfos.nameInProject == assetName && id.GetAsInt() >= Filesystem::kFirstProjectAssetID;
    }

    void ResourcesManager::Evict(const ResourceKey &key)
    {
        Unload(key.kind, key.path);
    }

    int ResourcesManager::CollectUnused()
    {
        int evicted = 0;
        std::vector<ResourceKey> deferred;

        while(!evictionCandidates.empty()){
            ResourceKey key = *evictionCandidates.begin();
            evictionCandidates.erase(evictionCandidates.begin());

            if(!IsResident(key))
                continue;

            if(IsEvictable(key)){
                Evict(key);
                evicted++;
            }
            else{
                const AssetKindInfo* info = KindInfo(key.kind);
                if(retainCount.count(key) == 0 && info && info->evictable)
                    deferred.push_back(key);
            }
        }

        evictionCandidates.insert(deferred.begin(), deferred.end());
        return evicted;
    }

    void ResourcesManager::RefreshDependencies(const std::string &pathInProject)
    {
        Filesystem::AssetID id;
        if(!ResolveAsset(pathInProject, id))
            return;

        auto info = ids->GetAssetFromID(id);

        std::optional<AssetKind> ownerKind;
        for(size_t i = 0; i < kinds.size(); i++){
            if(kinds[i] && kinds[i]->dependencies && kinds[i]->ownerType && *kinds[i]->ownerType == info->baseInfos.type){
                ownerKind = static_cast<AssetKind>(i);
                break;
            }
        }
        if(!ownerKind)
            return;

        ResourceKey owner{*ownerKind, pathInProject};
        ApplyDependencies(owner, kinds[static_cast<size_t>(*ownerKind)]->dependencies(info->baseInfos.path));
    }

    void ResourcesManager::RefreshDependencies(const std::string &pathInProject, const std::vector<ResourceKey> &keys)
    {
        Filesystem::AssetID id;
        if(!ResolveAsset(pathInProject, id))
            return;

        auto info = ids->GetAssetFromID(id);

        for(size_t i = 0; i < kinds.size(); i++){
            if(kinds[i] && kinds[i]->dependencies && kinds[i]->ownerType && *kinds[i]->ownerType == info->baseInfos.type){
                ApplyDependencies({static_cast<AssetKind>(i), pathInProject}, keys);
                return;
            }
        }
    }

    void ResourcesManager::ApplyDependencies(const ResourceKey &owner, const std::vector<ResourceKey> &keys)
    {
        if(IsResident(owner))
            SetDependencies(owner, keys);
        else{
            std::vector<ResourceKey> unique;
            for(auto& k : keys)
                if(std::find(unique.begin(), unique.end(), k) == unique.end())
                    unique.push_back(k);
            StoreDependencies(owner, unique);
        }
    }

    bool ResourcesManager::IsInUse(const std::string &pathInProject) const
    {
        const std::string withoutExtension = pathInProject.substr(0, pathInProject.rfind('.'));

        for(size_t i = 0; i < kinds.size(); i++){
            if(!kinds[i])
                continue;

            const std::string& path = kinds[i]->nameSuffix.empty() ? pathInProject : withoutExtension;
            const ResourceKey key{static_cast<AssetKind>(i), path};

            if(retainCount.count(key) > 0 || UseCount(key) > 1)
                return true;
        }
        return false;
    }

    bool ResourcesManager::TryUnloadAsset(const std::string &pathInProject)
    {
        if(IsInUse(pathInProject))
            return false;

        const std::string withoutExtension = pathInProject.substr(0, pathInProject.rfind('.'));

        for(size_t i = 0; i < kinds.size(); i++){
            if(!kinds[i])
                continue;
            Unload(static_cast<AssetKind>(i), kinds[i]->nameSuffix.empty() ? pathInProject : withoutExtension);
        }

        CollectUnused();
        return true;
    }

    void ResourcesManager::UnLoadDependencies(const std::string &assetName)
    {
        Filesystem::AssetID id;
        if(!ResolveAsset(assetName, id))
            return;

        const Filesystem::Type type = ids->GetAssetFromID(id)->baseInfos.type;

        for(size_t i = 0; i < kinds.size(); i++){
            if(!kinds[i] || !kinds[i]->dependencies || !kinds[i]->ownerType || *kinds[i]->ownerType != type)
                continue;

            const ResourceKey key{static_cast<AssetKind>(i), assetName};

            if(kinds[i]->evictable){
                if(!IsEvictable(key))
                    return;
                Evict(key);
            }
            else
                Unload(key.kind, key.path);

            CollectUnused();
            return;
        }
    }
}
