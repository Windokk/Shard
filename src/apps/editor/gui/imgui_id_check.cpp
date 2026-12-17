// Logs every ImGui ID that two items of one frame share. Built with -DSHARD_IMGUI_ID_CHECK=ON : ImGui only says so under the mouse, this also sees the
// items nobody hovers. It listens through the hooks ImGui has for its test engine.
#ifdef IMGUI_ENABLE_TEST_ENGINE

#include <imgui.h>
#include <imgui_internal.h>

#include <unordered_map>
#include <unordered_set>

#include "engine/core/diagnostics/logger.hpp"

namespace {
    struct Seen {
        int frame = -1;
        ImRect rect;
    };
    std::unordered_map<ImGuiID, Seen> gSeen;
    std::unordered_set<ImGuiID> gReported, gUnnamed;
}

void ImGuiTestEngineHook_ItemAdd(ImGuiContext* context, ImGuiID id, const ImRect& rect, const ImGuiLastItemData* item)
{
    // no item data : a window registering itself
    if (!id || !item || (item->ItemFlags & ImGuiItemFlags_AllowDuplicateId)) return;
    Seen& seen = gSeen[id];
    // a widget may submit itself again over the same rectangle (a drag turned into a text field)
    const bool elsewhere = seen.rect.Min.x != rect.Min.x || seen.rect.Min.y != rect.Min.y;
    if (seen.frame == context->FrameCount && elsewhere && gReported.insert(id).second) {
        gUnnamed.insert(id);
        DEBUG_WARNING("ImGui ID conflict in window '", context->CurrentWindow ? context->CurrentWindow->Name : "?", "' : items at y=",
                      int(seen.rect.Min.y), " and y=", int(rect.Min.y), " share id ", id);
    }
    seen.frame = context->FrameCount;
    seen.rect = rect;
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags)
{
    if (label && gUnnamed.erase(id)) DEBUG_WARNING("ImGui ID conflict ", id, " is the item labelled '", label, "'");
}

void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return nullptr; }

#endif
