#include "apps/editor/gui/popups.hpp"

#include "imgui/imgui.h"

#include "apps/editor/gui/IconsLucide.h"

#include <cstdint>
#include <deque>
#include "apps/editor/gui/ui_scale.hpp"

namespace Shard::Editor::GUI::Popups
{
    namespace
    {
        struct PendingPopup
        {
            uint64_t id = 0;
            PopupType type = PopupType::Info;
            std::string title;
            std::string message;
            std::vector<PopupButton> buttons;
        };

        std::deque<PendingPopup> g_queue;
        uint64_t g_nextId = 1;

        uint64_t g_activeId = 0;
        bool g_activeOpenedOnce = false;

        const char* GetIcon(PopupType type)
        {
            switch (type)
            {
                case PopupType::Error:   return ICON_LC_CIRCLE_ALERT;
                case PopupType::Warning: return ICON_LC_TRIANGLE_ALERT;
                case PopupType::Info:    return ICON_LC_INFO;
            }
            return ICON_LC_INFO;
        }

        ImU32 GetAccentColor(PopupType type)
        {
            switch (type)
            {
                case PopupType::Error:   return IM_COL32(214, 100, 100, 255);
                case PopupType::Warning: return IM_COL32(224, 178, 90, 255);
                case PopupType::Info:    return IM_COL32(130, 178, 212, 255);
            }
            return IM_COL32(255, 255, 255, 255);
        }
    }

    void Show(PopupType type, const std::string& title, const std::string& message, std::vector<PopupButton> buttons)
    {
        PendingPopup popup;
        popup.id = g_nextId++;
        popup.type = type;
        popup.title = title;
        popup.message = message;
        popup.buttons = std::move(buttons);

        if (popup.buttons.empty())
            popup.buttons.push_back(PopupButton{"OK", nullptr});

        g_queue.push_back(std::move(popup));
    }

    void ConfirmUnsavedChanges(const std::string& itemName, const std::function<void()>& onSave, const std::function<void()>& onDiscard)
    {
        Show(PopupType::Warning, "Unsaved Changes",
            itemName + " has unsaved changes. Save them before continuing?",
            {
                PopupButton{"Save", onSave},
                PopupButton{"Discard", onDiscard},
                PopupButton{"Cancel", nullptr}
            });
    }

    void Draw()
    {
        if (g_queue.empty())
            return;

        PendingPopup& popup = g_queue.front();

        constexpr const char* kPopupId = "##ShardPopupModal";

        if (g_activeId != popup.id)
        {
            g_activeId = popup.id;
            g_activeOpenedOnce = false;
            ImGui::OpenPopup(kPopupId);
        }

        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                        viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                                 ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(Px(420.0f, 0.0f), ImGuiCond_Always);

        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.09f, 0.10f, 0.11f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.09f, 0.10f, 0.11f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.30f, 0.34f, 0.38f, 1.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, Px(12.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, Px(1.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Px(24.0f, 20.0f));

        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;

        const bool isOpen = ImGui::BeginPopupModal(kPopupId, nullptr, flags);
        if (isOpen)
        {
            g_activeOpenedOnce = true;

            const ImU32 accent = GetAccentColor(popup.type);
            const ImVec4 accentVec4 = ImGui::ColorConvertU32ToFloat4(accent);

            ImGui::TextColored(accentVec4, "%s", GetIcon(popup.type));
            ImGui::SameLine();
            ImGui::TextColored(accentVec4, "%s", popup.title.c_str());

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + Px(380.0f));
            ImGui::TextUnformatted(popup.message.c_str());
            ImGui::PopTextWrapPos();

            ImGui::Spacing();
            ImGui::Spacing();

            const float buttonWidth = Px(100.0f);
            const size_t buttonCount = popup.buttons.size();
            const float totalWidth = buttonCount * buttonWidth + (float)(buttonCount - 1) * ImGui::GetStyle().ItemSpacing.x;
            ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - totalWidth);

            int clickedIndex = -1;
            for (int i = 0; i < (int)buttonCount; ++i)
            {
                ImGui::PushID(i);
                if (i > 0)
                    ImGui::SameLine();
                if (ImGui::Button(popup.buttons[i].label.c_str(), ImVec2(buttonWidth, 0.0f)))
                    clickedIndex = i;
                ImGui::PopID();
            }

            if (clickedIndex >= 0)
            {
                // Copy out before popping, `popup` references g_queue.front() which pop_front() invalidates.
                std::function<void()> onClick = popup.buttons[clickedIndex].onClick;

                ImGui::CloseCurrentPopup();
                g_queue.pop_front();
                g_activeId = 0;
                g_activeOpenedOnce = false;

                if (onClick)
                    onClick();
            }

            ImGui::EndPopup();
        }
        else if (g_activeOpenedOnce)
        {
            g_queue.pop_front();
            g_activeId = 0;
            g_activeOpenedOnce = false;
        }

        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(3);
    }
}
