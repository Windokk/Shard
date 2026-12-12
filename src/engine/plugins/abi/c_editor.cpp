#include <algorithm>
#include <atomic>
#include <cctype>
#include <map>
#include <memory>
#include <mutex>

#include <shard/shard_editor.h>

#include "engine/world/actor.hpp"
#include "engine/world/engine.hpp"
#include "engine/plugins/abi/c_internal.hpp"
#include "engine/plugins/abi/c_plugin.hpp"
#include "engine/plugins/context.hpp"
#include "engine/plugins/manager.hpp"

namespace Shard::Engine::Plugins {

    namespace {
        std::atomic<const EditorUiBackend*> gBackend{ nullptr };

        struct SelectionSubscription {
            PluginOwner owner = 0;
            ShardSelectionFn fn = nullptr;
            void* user = nullptr;
            std::atomic<uint32_t>* active = nullptr;
            std::function<void(PluginOwner, const std::string&)> report;
        };
        std::mutex gSelectionMutex;
        std::vector<SelectionSubscription> gSelection;
    }

    void SetEditorUiBackend(const EditorUiBackend* backend) { gBackend.store(backend); }

    uint64_t EditorActorHandle(const std::shared_ptr<Objects::Actor>& actor) { return CAbi::ActorHandle(actor); }

    void NotifyEditorSelection(const std::vector<std::shared_ptr<Objects::Actor>>& selected)
    {
        std::vector<ShardActor> handles;
        std::vector<std::string> paths;
        for (const auto& actor : selected) {
            handles.push_back(CAbi::ActorHandle(actor));
            paths.push_back(CAbi::ActorPath(handles.back()));
        }
        std::vector<SelectionSubscription> subscribers;
        {
            std::lock_guard<std::mutex> lock(gSelectionMutex);
            subscribers = gSelection;
        }
        for (const SelectionSubscription& s : subscribers) {
            CAbi::ActiveScope scope(s.active, s.owner);
            try {
                s.fn(s.user, handles.data(), uint32_t(handles.size()));
            } catch (const std::exception& e) {
                if (s.report) s.report(s.owner, std::string("a selection handler threw : ") + e.what());
            } catch (...) {
                if (s.report) s.report(s.owner, "a selection handler threw");
            }
        }
        PluginManager::Get().NotifySelectionChanged(paths);
    }

    namespace CAbi {

        bool EditorUiAvailable()
        {
            const EditorUiBackend* b = gBackend.load();
            return b && b->widgets && b->begin && b->end;
        }

        namespace {
            PluginContext* Contribution(ShardPluginCtx handle, ShardResult& result)
            {
                result = SHARD_OK;
                PluginContext* ctx = FindContext(handle);
                if (!ctx) { result = SHARD_E_STALE_HANDLE; return nullptr; }
                if (!OnMainThread()) { result = SHARD_E_WRONG_THREAD; return nullptr; }
                if (!EditorUiAvailable()) { result = SHARD_E_UNSUPPORTED; return nullptr; }
                return ctx;
            }

            template <typename F>
            void Guarded(std::atomic<uint32_t>* active, PluginOwner owner, const std::function<void(PluginOwner, const std::string&)>& report, const std::string& what, F&& f)
            {
                ActiveScope scope(active, owner);
                try {
                    f();
                } catch (const std::exception& e) {
                    if (report) report(owner, what + " threw : " + e.what());
                } catch (...) {
                    if (report) report(owner, what + " threw");
                }
            }

            ShardResult SHARD_CALL AddPanel(ShardPluginCtx handle, ShardStr title, ShardPanelFn draw, void* user)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    const std::string name = ToString(title);
                    if (name.empty() || !draw) return SHARD_E_INVALID_ARG;

                    std::atomic<uint32_t>* active = ActiveCounter(*ctx);
                    auto report = ctx->Bindings().reportError;
                    const PluginOwner owner = PluginOwner(handle);
                    auto item = std::make_shared<EditorPanelItem>();
                    item->title = name;
                    item->draw = [name, draw, user, active, report, owner](bool* open) {
                        const EditorUiBackend* backend = gBackend.load();
                        if (!backend || !backend->widgets || !backend->begin || !backend->end) return;
                        if (backend->begin(name.c_str(), open))
                            Guarded(active, owner, report, "panel '" + name + "'", [&] { draw(user, backend->widgets); });
                        backend->end();
                    };
                    return ctx->Assets().Add<EditorPanelItem>("editor.panel", name, std::move(item)) ? SHARD_OK : SHARD_E_ALREADY_EXISTS;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL AddMenuItem(ShardPluginCtx handle, ShardStr path, ShardStr shortcut, ShardEditorActionFn run, void* user)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    const std::string where = ToString(path);
                    const size_t slash = where.find('/');
                    if (!run || slash == std::string::npos || slash == 0 || where.back() == '/' || where.find("//") != std::string::npos) return SHARD_E_INVALID_ARG;
                    std::atomic<uint32_t>* active = ActiveCounter(*ctx);
                    auto report = ctx->Bindings().reportError;
                    const PluginOwner owner = PluginOwner(handle);
                    auto item = std::make_shared<EditorMenuItem>();
                    item->path = where;
                    item->shortcut = ToString(shortcut);
                    item->run = [where, run, user, active, report, owner] { Guarded(active, owner, report, "menu item '" + where + "'", [&] { run(user); }); };
                    return ctx->Assets().Add<EditorMenuItem>("editor.menu", where, std::move(item)) ? SHARD_OK : SHARD_E_ALREADY_EXISTS;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL AddToolbarButton(ShardPluginCtx handle, ShardStr label, ShardStr tooltip, ShardEditorActionFn run, void* user)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    const std::string name = ToString(label);
                    if (!run || name.empty()) return SHARD_E_INVALID_ARG;
                    std::atomic<uint32_t>* active = ActiveCounter(*ctx);
                    auto report = ctx->Bindings().reportError;
                    const PluginOwner owner = PluginOwner(handle);
                    auto item = std::make_shared<EditorToolbarItem>();
                    item->label = name;
                    item->tooltip = ToString(tooltip);
                    item->run = [name, run, user, active, report, owner] { Guarded(active, owner, report, "toolbar button '" + name + "'", [&] { run(user); }); };
                    return ctx->Assets().Add<EditorToolbarItem>("editor.toolbar", name, std::move(item)) ? SHARD_OK : SHARD_E_ALREADY_EXISTS;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL AddInspector(ShardPluginCtx handle, ShardStr type, ShardInspectorFn draw, void* user)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    if (!draw) return SHARD_E_INVALID_ARG;
                    static std::atomic<uint32_t> counter{ 0 };
                    const std::string componentType = ToString(type);
                    std::atomic<uint32_t>* active = ActiveCounter(*ctx);
                    auto report = ctx->Bindings().reportError;
                    const PluginOwner owner = PluginOwner(handle);
                    auto item = std::make_shared<EditorInspectorItem>();
                    item->componentType = componentType;
                    item->draw = [componentType, draw, user, active, report, owner](const ShardUiApi* ui, uint64_t actor) {
                        Guarded(active, owner, report, "inspector of '" + componentType + "'", [&] { draw(user, ui, actor); });
                    };
                    return ctx->Assets().Add<EditorInspectorItem>("editor.inspector", componentType + "#" + std::to_string(counter++), std::move(item)) ? SHARD_OK : SHARD_E_ALREADY_EXISTS;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL AddGizmo(ShardPluginCtx handle, ShardStr name, ShardGizmoFn draw, void* user)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    const std::string gizmoName = ToString(name);
                    if (!draw || gizmoName.empty()) return SHARD_E_INVALID_ARG;
                    std::atomic<uint32_t>* active = ActiveCounter(*ctx);
                    auto report = ctx->Bindings().reportError;
                    const PluginOwner owner = PluginOwner(handle);
                    auto item = std::make_shared<EditorGizmoItem>();
                    item->name = gizmoName;
                    item->draw = [gizmoName, draw, user, active, report, owner](const ShardGizmoApi* gizmo, uint64_t actor) {
                        Guarded(active, owner, report, "gizmo '" + gizmoName + "'", [&] { draw(user, gizmo, actor); });
                    };
                    return ctx->Assets().Add<EditorGizmoItem>("editor.gizmo", gizmoName, std::move(item)) ? SHARD_OK : SHARD_E_ALREADY_EXISTS;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL SubscribeSelection(ShardPluginCtx handle, ShardSelectionFn fn, void* user)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    if (!fn) return SHARD_E_INVALID_ARG;
                    const PluginOwner owner = PluginOwner(handle);
                    bool first = false;
                    {
                        std::lock_guard<std::mutex> lock(gSelectionMutex);
                        first = std::none_of(gSelection.begin(), gSelection.end(), [&](const SelectionSubscription& s) { return s.owner == owner; });
                        gSelection.push_back(SelectionSubscription{ owner, fn, user, ActiveCounter(*ctx), ctx->Bindings().reportError });
                    }
                    if (first)
                        ctx->OnRelease("editor-selection", [owner] {
                            std::lock_guard<std::mutex> lock(gSelectionMutex);
                            gSelection.erase(std::remove_if(gSelection.begin(), gSelection.end(), [&](const SelectionSubscription& s) { return s.owner == owner; }), gSelection.end());
                        });
                    return SHARD_OK;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL GetSelection(ShardActor* out, uint32_t capacity, uint32_t* count)
            {
                try {
                    if (!count || (!out && capacity != 0)) return SHARD_E_INVALID_ARG;
                    if (!OnMainThread()) return SHARD_E_WRONG_THREAD;
                    const EditorUiBackend* backend = gBackend.load();
                    if (!backend || !backend->selection) return SHARD_E_UNSUPPORTED;
                    const auto selected = backend->selection();
                    *count = uint32_t(selected.size());
                    for (uint32_t i = 0; i < capacity && i < selected.size(); ++i) out[i] = ActorHandle(selected[i]);
                    return SHARD_OK;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL Notify(ShardPluginCtx handle, uint32_t level, ShardStr message)
            {
                try {
                    if (!FindContext(handle)) return SHARD_E_STALE_HANDLE;
                    if (!OnMainThread()) return SHARD_E_WRONG_THREAD;
                    const EditorUiBackend* backend = gBackend.load();
                    if (!backend || !backend->notify) return SHARD_E_UNSUPPORTED;
                    backend->notify(std::min<uint32_t>(level, SHARD_EDITOR_NOTIFY_ERROR), ToString(message).c_str());
                    return SHARD_OK;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL SetPanelVisible(ShardPluginCtx handle, ShardStr title, int32_t visible)
            {
                try {
                    if (!FindContext(handle)) return SHARD_E_STALE_HANDLE;
                    if (!OnMainThread()) return SHARD_E_WRONG_THREAD;
                    const std::string name = ToString(title);
                    for (const auto& item : PluginManager::Get().Extensions().List("editor.panel")) {
                        if (item.owner != PluginOwner(handle) || item.name != name) continue;
                        std::static_pointer_cast<EditorPanelItem>(item.object)->visible = visible != 0;
                        return SHARD_OK;
                    }
                    return SHARD_E_NOT_FOUND;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            // The panels name the actor under a drop by its object id, a plugin only knows handles
            ShardActor HandleOfObject(int32_t id)
            {
                Core::IEngineContext* engine = Core::gSharedEnginePtr;
                Core::ObjectIDManager* objects = engine ? engine->GetObjectIDManager() : nullptr;
                if (!id || !objects) return 0;
                return ActorHandle(std::dynamic_pointer_cast<Objects::Actor>(objects->GetObjectFromID(Core::ObjectID(id))));
            }

            // Above 0 while a callback of a plugin's asset window runs : what it records is about the asset, not the world
            thread_local int tAssetEditorDepth = 0;
            struct AssetEditorScope {
                AssetEditorScope() { ++tAssetEditorDepth; }
                ~AssetEditorScope() { --tAssetEditorDepth; }
            };

            std::mutex gUndoMutex;
            std::map<PluginOwner, std::shared_ptr<std::atomic<bool>>> gUndoAlive;

            ShardResult SHARD_CALL UndoPush(ShardPluginCtx handle, ShardStr label, ShardUndoFn undo, ShardUndoFn redo, void* user)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    if (!undo || !redo) return SHARD_E_INVALID_ARG;
                    const EditorUiBackend* backend = gBackend.load();
                    if (!backend || !backend->pushUndo) return SHARD_E_UNSUPPORTED;
                    const PluginOwner owner = PluginOwner(handle);
                    std::shared_ptr<std::atomic<bool>> alive;
                    {
                        std::lock_guard<std::mutex> lock(gUndoMutex);
                        auto& slot = gUndoAlive[owner];
                        if (!slot) {
                            slot = std::make_shared<std::atomic<bool>>(true);
                            ctx->OnRelease("editor-undo", [owner] {
                                std::lock_guard<std::mutex> lock(gUndoMutex);
                                auto it = gUndoAlive.find(owner);
                                if (it != gUndoAlive.end()) { *it->second = false; gUndoAlive.erase(it); }
                            });
                        }
                        alive = slot;
                    }
                    std::atomic<uint32_t>* active = ActiveCounter(*ctx);
                    auto report = ctx->Bindings().reportError;
                    auto call = [alive, active, owner, report, user](ShardUndoFn fn, const char* what) {
                        return [=] {
                            if (!alive->load()) return;
                            Guarded(active, owner, report, what, [&] { fn(user); });
                        };
                    };
                    backend->pushUndo(ToString(label), call(undo, "undo"), call(redo, "redo"), tAssetEditorDepth == 0);
                    return SHARD_OK;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL AddAssetOpener(ShardPluginCtx handle, ShardStr extension, ShardOpenAssetFn open, void* user)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    std::string ext = ToString(extension);
                    if (!open || ext.size() < 2 || ext[0] != '.') return SHARD_E_INVALID_ARG;
                    for (char& c : ext) c = char(std::tolower((unsigned char)c));
                    for (const auto& existing : PluginManager::Get().Extensions().Get<EditorAssetOpenerItem>("editor.assetopener"))
                        if (existing->extension == ext) return SHARD_E_ALREADY_EXISTS;
                    std::atomic<uint32_t>* active = ActiveCounter(*ctx);
                    auto report = ctx->Bindings().reportError;
                    const PluginOwner owner = PluginOwner(handle);
                    auto item = std::make_shared<EditorAssetOpenerItem>();
                    item->extension = ext;
                    item->open = [ext, open, user, active, report, owner](const std::string& path) {
                        Guarded(active, owner, report, "asset opener of '" + ext + "'", [&] { open(user, ToStr(path)); });
                    };
                    return ctx->Assets().Add<EditorAssetOpenerItem>("editor.assetopener", ext, std::move(item)) ? SHARD_OK : SHARD_E_ALREADY_EXISTS;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL AddAssetTemplate(ShardPluginCtx handle, ShardStr label, ShardStr defaultName, const void* data, uint64_t size)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    const std::string name = ToString(label), file = ToString(defaultName);
                    if (name.empty() || file.empty() || file.find('/') != std::string::npos || file.find('\\') != std::string::npos || file.find("..") != std::string::npos || (!data && size)) return SHARD_E_INVALID_ARG;
                    auto item = std::make_shared<EditorAssetTemplateItem>();
                    item->label = name;
                    item->defaultName = file;
                    if (size) item->bytes.assign(static_cast<const char*>(data), size_t(size));
                    return ctx->Assets().Add<EditorAssetTemplateItem>("editor.assettemplate", name, std::move(item)) ? SHARD_OK : SHARD_E_ALREADY_EXISTS;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            bool ValidMenuPath(const std::string& path)
            {
                return !path.empty() && path.front() != '/' && path.back() != '/' && path.find("//") == std::string::npos;
            }

            ShardResult SHARD_CALL AddActorTemplate(ShardPluginCtx handle, ShardStr path, const ShardStr* components, uint32_t count)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    const std::string where = ToString(path);
                    if (!ValidMenuPath(where) || (!components && count)) return SHARD_E_INVALID_ARG;
                    auto item = std::make_shared<EditorActorTemplateItem>();
                    item->path = where;
                    for (uint32_t i = 0; i < count; ++i) {
                        item->components.push_back(ToString(components[i]));
                    }
                    return ctx->Assets().Add<EditorActorTemplateItem>("editor.actortemplate", where, std::move(item)) ? SHARD_OK : SHARD_E_ALREADY_EXISTS;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL AddAssetAction(ShardPluginCtx handle, ShardStr extension, ShardStr label, ShardAssetActionFn run, void* user)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    std::string ext = ToString(extension);
                    const std::string name = ToString(label);
                    if (!run || ext.size() < 2 || ext[0] != '.' || !ValidMenuPath(name)) return SHARD_E_INVALID_ARG;
                    for (char& c : ext) c = char(std::tolower((unsigned char)c));
                    std::atomic<uint32_t>* active = ActiveCounter(*ctx);
                    auto report = ctx->Bindings().reportError;
                    const PluginOwner owner = PluginOwner(handle);
                    auto item = std::make_shared<EditorAssetActionItem>();
                    item->extension = ext;
                    item->label = name;
                    item->run = [name, run, user, active, report, owner](const std::string& path) {
                        Guarded(active, owner, report, "asset action '" + name + "'", [&] { run(user, ToStr(path)); });
                    };
                    return ctx->Assets().Add<EditorAssetActionItem>("editor.assetaction", ext + "|" + name, std::move(item)) ? SHARD_OK : SHARD_E_ALREADY_EXISTS;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL AddActorAction(ShardPluginCtx handle, ShardStr label, ShardActorActionFn run, void* user)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    const std::string name = ToString(label);
                    if (!run || !ValidMenuPath(name)) return SHARD_E_INVALID_ARG;
                    std::atomic<uint32_t>* active = ActiveCounter(*ctx);
                    auto report = ctx->Bindings().reportError;
                    const PluginOwner owner = PluginOwner(handle);
                    auto item = std::make_shared<EditorActorActionItem>();
                    item->label = name;
                    item->run = [name, run, user, active, report, owner](const std::vector<std::shared_ptr<Objects::Actor>>& actors) {
                        std::vector<ShardActor> handles;
                        for (const auto& actor : actors) handles.push_back(ActorHandle(actor));
                        Guarded(active, owner, report, "actor action '" + name + "'", [&] { run(user, handles.data(), uint32_t(handles.size())); });
                    };
                    return ctx->Assets().Add<EditorActorActionItem>("editor.actoraction", name, std::move(item)) ? SHARD_OK : SHARD_E_ALREADY_EXISTS;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL AddViewportTool(ShardPluginCtx handle, const ShardViewportToolDesc* desc)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    if (!desc || desc->structSize < offsetof(ShardViewportToolDesc, user) + sizeof(desc->user) || !desc->input) return SHARD_E_INVALID_ARG;
                    const std::string name = ToString(desc->name);
                    if (name.empty()) return SHARD_E_INVALID_ARG;

                    std::atomic<uint32_t>* active = ActiveCounter(*ctx);
                    auto report = ctx->Bindings().reportError;
                    const PluginOwner owner = PluginOwner(handle);
                    // The descriptor is the plugin's stack : copy what the callbacks need
                    const ShardViewportInputFn inputFn = desc->input;
                    const ShardViewportDrawFn drawFn = desc->draw;
                    const ShardViewportActiveFn activeFn = desc->on_active;
                    void* const user = desc->user;

                    auto item = std::make_shared<EditorViewportToolItem>();
                    item->name = name;
                    item->tooltip = ToString(desc->tooltip);
                    item->input = [=](const ShardViewportInput& in) {
                        uint32_t verdict = SHARD_VIEWPORT_PASS;
                        Guarded(active, owner, report, "viewport tool '" + name + "'", [&] { verdict = inputFn(user, &in); });
                        return verdict == SHARD_VIEWPORT_CONSUMED;
                    };
                    if (drawFn)
                        item->draw = [=](const ShardGizmoApi* gizmo, const ShardViewportInput& in) {
                            Guarded(active, owner, report, "viewport tool '" + name + "' (draw)", [&] { drawFn(user, gizmo, &in); });
                        };
                    if (activeFn)
                        item->onActive = [=](bool on) {
                            Guarded(active, owner, report, "viewport tool '" + name + "' (switch)", [&] { activeFn(user, on ? 1 : 0); });
                        };
                    return ctx->Assets().Add<EditorViewportToolItem>("editor.viewporttool", name, std::move(item)) ? SHARD_OK : SHARD_E_ALREADY_EXISTS;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL SetViewportToolActive(ShardPluginCtx handle, ShardStr name, int32_t activate)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    const std::string wanted = ToString(name);
                    const PluginOwner owner = PluginOwner(handle);
                    for (const auto& entry : PluginManager::Get().Extensions().List("editor.viewporttool")) {
                        if (entry.owner != owner || entry.name != wanted) continue;
                        auto item = std::static_pointer_cast<EditorViewportToolItem>(entry.object);
                        item->request = activate ? EditorViewportToolItem::Request::Activate : EditorViewportToolItem::Request::Deactivate;
                        return SHARD_OK;
                    }
                    return SHARD_E_NOT_FOUND;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            std::string LowerExtension(const std::string& path)
            {
                const size_t dot = path.find_last_of('.');
                const size_t slash = path.find_last_of("/\\");
                if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return {};
                std::string ext = path.substr(dot);
                for (char& c : ext) c = char(std::tolower((unsigned char)c));
                return ext;
            }

            ShardResult SHARD_CALL AddDropHandler(ShardPluginCtx handle, uint32_t slot, ShardStr extensions, ShardDropFn fn, void* user)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    if (!fn || slot > SHARD_DROP_SLOT_PROPERTIES) return SHARD_E_INVALID_ARG;

                    std::vector<std::string> list;
                    const std::string raw = ToString(extensions);
                    for (size_t i = 0; i < raw.size();) {
                        size_t end = raw.find(';', i);
                        if (end == std::string::npos) end = raw.size();
                        std::string ext = raw.substr(i, end - i);
                        for (char& c : ext) c = char(std::tolower((unsigned char)c));
                        if (!ext.empty()) {
                            if (ext[0] != '.' || ext.size() < 2) return SHARD_E_INVALID_ARG;
                            list.push_back(std::move(ext));
                        }
                        i = end + 1;
                    }

                    static std::atomic<uint32_t> counter{ 0 };
                    std::atomic<uint32_t>* active = ActiveCounter(*ctx);
                    auto report = ctx->Bindings().reportError;
                    const PluginOwner owner = PluginOwner(handle);
                    auto item = std::make_shared<EditorDropHandlerItem>();
                    item->slot = slot;
                    item->extensions = list;
                    item->handle = [slot, list, fn, user, active, report, owner](const EditorDropEvent& event) {
                        std::vector<std::string> matching;
                        for (const std::string& asset : event.assets) {
                            if (list.empty() || std::find(list.begin(), list.end(), LowerExtension(asset)) != list.end())
                                matching.push_back(asset);
                        }
                        if (matching.empty()) return false;
                        std::vector<ShardStr> strs;
                        strs.reserve(matching.size());
                        for (const std::string& s : matching) strs.push_back(ToStr(s));
                        ShardDropEvent e{};
                        e.structSize = sizeof(ShardDropEvent);
                        e.slot = slot;
                        e.target_actor = HandleOfObject(event.targetObject);
                        e.folder = ToStr(event.folder);
                        for (int k = 0; k < 3; ++k) e.position[k] = event.position[k];
                        e.has_position = event.hasPosition ? 1u : 0u;
                        e.asset_count = uint32_t(strs.size());
                        e.assets = strs.data();
                        bool handled = false;
                        Guarded(active, owner, report, "drop handler", [&] { handled = fn(user, &e) != 0; });
                        return handled;
                    };
                    return ctx->Assets().Add<EditorDropHandlerItem>("editor.drophandler", std::to_string(slot) + "#" + std::to_string(counter++), std::move(item)) ? SHARD_OK : SHARD_E_ALREADY_EXISTS;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL AddAssetEditor(ShardPluginCtx handle, const ShardAssetEditorDesc* desc)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    if (!desc || desc->structSize < sizeof(ShardAssetEditorDesc) || !desc->draw) return SHARD_E_INVALID_ARG;
                    std::string ext = ToString(desc->extension);
                    if (ext.size() < 2 || ext[0] != '.') return SHARD_E_INVALID_ARG;
                    for (char& c : ext) c = char(std::tolower((unsigned char)c));
                    for (const auto& existing : PluginManager::Get().Extensions().Get<EditorAssetOpenerItem>("editor.assetopener"))
                        if (existing->extension == ext) return SHARD_E_ALREADY_EXISTS;
                    for (const auto& existing : PluginManager::Get().Extensions().Get<EditorAssetEditorItem>("editor.asseteditor"))
                        if (existing->extension == ext) return SHARD_E_ALREADY_EXISTS;

                    std::string title = ToString(desc->title);
                    if (title.empty()) title = "Asset Editor";
                    std::atomic<uint32_t>* active = ActiveCounter(*ctx);
                    auto report = ctx->Bindings().reportError;
                    const PluginOwner owner = PluginOwner(handle);
                    const ShardAssetEditorDesc d = *desc;
                    void* user = d.user;
                    auto item = std::make_shared<EditorAssetEditorItem>();
                    item->extension = ext;
                    item->title = title;
                    item->draw = [d, user, active, report, owner, ext](const ShardUiApi* ui, const std::string& path) {
                        AssetEditorScope scope;
                        Guarded(active, owner, report, "asset editor of '" + ext + "'", [&] { d.draw(user, ui, ToStr(path)); });
                    };
                    auto event = [user, active, report, owner, ext](ShardAssetEditorEventFn fn, const char* what) -> std::function<void(const std::string&)> {
                        if (!fn) return nullptr;
                        return [=](const std::string& path) {
                            AssetEditorScope scope;
                            Guarded(active, owner, report, std::string("asset editor of '") + ext + "' (" + what + ")", [&] { fn(user, ToStr(path)); });
                        };
                    };
                    item->onOpen = event(d.on_open, "on_open");
                    item->onClose = event(d.on_close, "on_close");
                    item->onSave = event(d.on_save, "on_save");
                    return ctx->Assets().Add<EditorAssetEditorItem>("editor.asseteditor", ext, std::move(item)) ? SHARD_OK : SHARD_E_ALREADY_EXISTS;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL SetAssetEditorDirty(ShardPluginCtx handle, ShardStr path, int32_t dirty)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    const EditorUiBackend* backend = gBackend.load();
                    if (!backend || !backend->setAssetEditorDirty) return SHARD_E_UNSUPPORTED;
                    return backend->setAssetEditorDirty(ToString(path), dirty != 0) ? SHARD_OK : SHARD_E_NOT_FOUND;
                } catch (...) { return SHARD_E_INTERNAL; }
            }

            ShardResult SHARD_CALL OpenAssetEditor(ShardPluginCtx handle, ShardStr path)
            {
                try {
                    ShardResult result;
                    PluginContext* ctx = Contribution(handle, result);
                    if (!ctx) return result;
                    const EditorUiBackend* backend = gBackend.load();
                    if (!backend || !backend->openAssetEditor) return SHARD_E_UNSUPPORTED;
                    return backend->openAssetEditor(ToString(path)) ? SHARD_OK : SHARD_E_NOT_FOUND;
                } catch (...) { return SHARD_E_INTERNAL; }
            }
        }

        const void* EditorApi()
        {
            static const ShardEditorApi api = { sizeof(ShardEditorApi), &AddPanel, &AddMenuItem, &AddToolbarButton, &AddInspector, &AddGizmo,
                                                &SubscribeSelection, &GetSelection, &Notify, &SetPanelVisible, &UndoPush, &AddAssetOpener, &AddAssetTemplate,
                                                &AddActorTemplate, &AddAssetAction, &AddActorAction,
                                                &AddDropHandler, &AddAssetEditor, &SetAssetEditorDirty, &OpenAssetEditor,
                                                &AddViewportTool, &SetViewportToolActive };
            return &api;
        }
    }
}
