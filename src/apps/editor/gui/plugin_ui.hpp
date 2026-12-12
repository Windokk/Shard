#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

struct ShardUiApi;
struct ShardViewportInput;
namespace Shard::Engine::Objects { class Actor; }
namespace Shard::Engine::Plugins { struct EditorDropEvent; }
namespace Shard::Editor::Core { class EditorMainWindow; }

namespace Shard::Editor::GUI {

    void InstallPluginUi(Core::EditorMainWindow* window);
    void RemovePluginUi();

    struct PathEntry {
        std::string path;
        std::function<void()> run;
    };
    /// The entries of a menu, grouped in submenus by the '/' of their path
    void DrawPathEntries(const std::vector<PathEntry>& entries);

    void DrawPluginMenuItems(const char* menu, bool separator = true);
    std::vector<std::string> PluginMenuNames();
    void DrawPluginToolbar();
    void DrawPluginInspectors(const std::string& componentType, const std::shared_ptr<Engine::Objects::Actor>& actor);

    const ShardUiApi* PluginWidgets();

    // ---- Asset editors of plugins (shard.editor 1.4) : one window per open asset, managed here ----
    /// True when a plugin registered an editor for this asset's extension
    bool HasPluginAssetEditor(const std::string& pathInProject);
    /// Opens (or focuses) the window of the asset. False when no plugin has an editor for it.
    bool OpenPluginAssetEditor(const std::string& pathInProject);
    bool SetPluginAssetEditorDirty(const std::string& pathInProject, bool dirty);
    /// Draws the open windows, once per frame
    void DrawPluginAssetEditors();
    /// The paths of the open assets with unsaved changes
    std::vector<std::string> UnsavedPluginAssetEditors();
    /// Saves them. False when one is still dirty : it failed, or its editor has no on_save
    bool SavePluginAssetEditors();

    // ---- Drop hooks of plugins : true when a plugin took the drop, the editor then does nothing with it ----
    bool DispatchPluginDrop(const Engine::Plugins::EditorDropEvent& event);

    void DrawPluginGizmos(const glm::mat4& viewProjection, const float min[2], const float max[2],
                          const std::vector<std::shared_ptr<Engine::Objects::Actor>>& selected);

    // ---- Viewport tools of plugins (ShardViewportToolDesc) : a mode where the mouse of the viewport belongs to one plugin ----
    // The viewport calls them in this order each editor frame : ApplyPluginViewportToolRequests, then (when a tool is active) RunPluginViewportTool and DrawPluginViewportTool.
    /// Applies what plugins asked with set_viewport_tool_active, and drops the activation of a tool whose plugin went away. True when a tool is active.
    bool ApplyPluginViewportToolRequests();
    /// The toggle buttons, in the viewport's toolbar. Clicking one switches it on (and the active one off), clicking the active one switches it off.
    void DrawPluginViewportToolButtons();
    /// Gives the active tool the input of this frame. True when it used it (the viewport then neither selects nor box selects).
    bool RunPluginViewportTool(const ShardViewportInput& input);
    /// The active tool's cursor and overlay, drawn in the viewport image [min, max] with the camera's view-projection
    void DrawPluginViewportTool(const glm::mat4& viewProjection, const float min[2], const float max[2], const ShardViewportInput& input);
}
