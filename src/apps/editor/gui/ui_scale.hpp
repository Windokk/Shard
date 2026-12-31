#pragma once

#include "imgui/imgui.h"

// The editor's sizes are written in pixels of a 100 % display at 100 % UI scale. The fonts and the style (paddings, spacings, scrollbars) are scaled already
// (EditorMainWindow::ApplyAppearance) ; what the code gives ImGui itself (a width, a column, a radius, a line) goes through here.
namespace Shard::Editor::GUI {

    // The display's scale (2 on a screen at 200 %) times the UI scale preference
    inline float UiScale()
    {
        const ImGuiStyle& style = ImGui::GetStyle();
        return style.FontScaleMain * style.FontScaleDpi;
    }

    inline float Px(float value) { return value * UiScale(); }

    inline ImVec2 Px(float x, float y) { return ImVec2(Px(x), Px(y)); }

}
