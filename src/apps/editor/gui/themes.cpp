#include "apps/editor/gui/themes.hpp"

#include "imgui/imgui.h"

namespace Shard::Editor::GUI{

    namespace {

        ImVec4 Rgb(int r, int g, int b, float a = 1.0f)
        {
            return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a);
        }

        struct ThemePalette{
            ImVec4 text, textDisabled;
            ImVec4 window, popup, menuBar, titleBar, border;
            ImVec4 field, fieldHovered, fieldActive;
            ImVec4 button, buttonHovered, buttonActive;
            ImVec4 header, headerHovered, headerActive;
            ImVec4 tabBar, tab, tabHovered, tabSelected, tabOverline;
            ImVec4 scrollGrab, scrollGrabHovered;
            ImVec4 accent, accentHovered, checkMark;
        };

        ImVec4 WithAlpha(ImVec4 colour, float alpha)
        {
            colour.w = alpha;
            return colour;
        }

        void ApplyPalette(ImGuiStyle& style, const ThemePalette& p)
        {
            const ImVec4 none(0.0f, 0.0f, 0.0f, 0.0f);
            ImVec4* colors = style.Colors;
            colors[ImGuiCol_Text                       ] = p.text;
            colors[ImGuiCol_TextDisabled               ] = p.textDisabled;
            colors[ImGuiCol_WindowBg                   ] = p.window;
            colors[ImGuiCol_ChildBg                    ] = none;
            colors[ImGuiCol_PopupBg                    ] = p.popup;
            colors[ImGuiCol_Border                     ] = p.border;
            colors[ImGuiCol_BorderShadow               ] = none;
            colors[ImGuiCol_FrameBg                    ] = p.field;
            colors[ImGuiCol_FrameBgHovered             ] = p.fieldHovered;
            colors[ImGuiCol_FrameBgActive              ] = p.fieldActive;
            colors[ImGuiCol_TitleBg                    ] = p.titleBar;
            colors[ImGuiCol_TitleBgActive              ] = p.titleBar;
            colors[ImGuiCol_TitleBgCollapsed           ] = p.titleBar;
            colors[ImGuiCol_MenuBarBg                  ] = p.menuBar;
            colors[ImGuiCol_ScrollbarBg                ] = none;
            colors[ImGuiCol_ScrollbarGrab              ] = p.scrollGrab;
            colors[ImGuiCol_ScrollbarGrabHovered       ] = p.scrollGrabHovered;
            colors[ImGuiCol_ScrollbarGrabActive        ] = p.scrollGrabHovered;
            colors[ImGuiCol_CheckMark                  ] = p.checkMark;
            colors[ImGuiCol_SliderGrab                 ] = p.accent;
            colors[ImGuiCol_SliderGrabActive           ] = p.accentHovered;
            colors[ImGuiCol_Button                     ] = p.button;
            colors[ImGuiCol_ButtonHovered              ] = p.buttonHovered;
            colors[ImGuiCol_ButtonActive               ] = p.buttonActive;
            colors[ImGuiCol_Header                     ] = p.header;
            colors[ImGuiCol_HeaderHovered              ] = p.headerHovered;
            colors[ImGuiCol_HeaderActive               ] = p.headerActive;
            colors[ImGuiCol_Separator                  ] = p.border;
            colors[ImGuiCol_SeparatorHovered           ] = p.accent;
            colors[ImGuiCol_SeparatorActive            ] = p.accentHovered;
            colors[ImGuiCol_ResizeGrip                 ] = none;
            colors[ImGuiCol_ResizeGripHovered          ] = WithAlpha(p.accent, 0.67f);
            colors[ImGuiCol_ResizeGripActive           ] = p.accent;
            colors[ImGuiCol_InputTextCursor            ] = p.text;
            colors[ImGuiCol_TabHovered                 ] = p.tabHovered;
            colors[ImGuiCol_Tab                        ] = p.tab;
            colors[ImGuiCol_TabSelected                ] = p.tabSelected;
            colors[ImGuiCol_TabSelectedOverline        ] = p.tabOverline;
            colors[ImGuiCol_TabDimmed                  ] = p.tab;
            colors[ImGuiCol_TabDimmedSelected          ] = p.tabSelected;
            colors[ImGuiCol_TabDimmedSelectedOverline  ] = none;
            colors[ImGuiCol_DockingPreview             ] = WithAlpha(p.accent, 0.60f);
            colors[ImGuiCol_DockingEmptyBg             ] = p.tabBar;
            colors[ImGuiCol_PlotLines                  ] = p.textDisabled;
            colors[ImGuiCol_PlotLinesHovered           ] = p.accentHovered;
            colors[ImGuiCol_PlotHistogram              ] = p.accent;
            colors[ImGuiCol_PlotHistogramHovered       ] = p.accentHovered;
            colors[ImGuiCol_TableHeaderBg              ] = p.header;
            colors[ImGuiCol_TableBorderStrong          ] = p.border;
            colors[ImGuiCol_TableBorderLight           ] = WithAlpha(p.border, 0.60f);
            colors[ImGuiCol_TableRowBg                 ] = none;
            colors[ImGuiCol_TableRowBgAlt              ] = ImVec4(1.0f, 1.0f, 1.0f, 0.03f);
            colors[ImGuiCol_TextLink                   ] = p.accentHovered;
            colors[ImGuiCol_TextSelectedBg             ] = WithAlpha(p.accent, 0.55f);
            colors[ImGuiCol_TreeLines                  ] = p.border;
            colors[ImGuiCol_DragDropTarget             ] = p.accentHovered;
            colors[ImGuiCol_DragDropTargetBg           ] = none;
            colors[ImGuiCol_UnsavedMarker              ] = p.text;
            colors[ImGuiCol_NavCursor                  ] = p.accent;
            colors[ImGuiCol_NavWindowingHighlight      ] = ImVec4(1.0f, 1.0f, 1.0f, 0.70f);
            colors[ImGuiCol_NavWindowingDimBg          ] = ImVec4(0.0f, 0.0f, 0.0f, 0.40f);
            colors[ImGuiCol_ModalWindowDimBg           ] = ImVec4(0.0f, 0.0f, 0.0f, 0.50f);
        }

    }

    void ApplyUnrealTheme(ImGuiStyle& style)
    {
        style.WindowPadding = ImVec2(8.0f, 8.0f);
        style.ItemSpacing = ImVec2(8.0f, 5.0f);
        style.FrameRounding = 4.0f;
        style.FrameBorderSize = 1.0f;
        style.GrabRounding = 3.0f;
        style.PopupRounding = 4.0f;
        style.TabRounding = 5.0f;
        style.TabBarOverlineSize = 2.0f;
        style.ScrollbarSize = 12.0f;
        style.ScrollbarRounding = 9.0f;

        ThemePalette p;
        p.text              = Rgb(192, 192, 192);
        p.textDisabled      = Rgb(110, 110, 110);
        p.window            = Rgb(36, 36, 36);
        p.popup             = Rgb(26, 26, 26);
        p.menuBar           = Rgb(21, 21, 21);
        p.titleBar          = Rgb(21, 21, 21);
        p.border            = Rgb(13, 13, 13);
        p.field             = Rgb(15, 15, 15);
        p.fieldHovered      = Rgb(24, 24, 24);
        p.fieldActive       = Rgb(10, 10, 10);
        p.button            = Rgb(56, 56, 56);
        p.buttonHovered     = Rgb(87, 87, 87);
        p.buttonActive      = Rgb(40, 40, 40);
        p.header            = Rgb(47, 47, 47);
        p.headerHovered     = Rgb(64, 64, 64);
        p.headerActive      = Rgb(0, 112, 224);
        p.tabBar            = Rgb(21, 21, 21);
        p.tab               = Rgb(26, 26, 26);
        p.tabHovered        = Rgb(47, 47, 47);
        p.tabSelected       = Rgb(36, 36, 36);
        p.tabOverline       = Rgb(0, 112, 224);
        p.scrollGrab        = Rgb(87, 87, 87);
        p.scrollGrabHovered = Rgb(128, 128, 128);
        p.accent            = Rgb(0, 112, 224);
        p.accentHovered     = Rgb(14, 134, 255);
        p.checkMark         = Rgb(14, 134, 255);

        ApplyPalette(style, p);
    }

    void ApplyUnityTheme(ImGuiStyle& style)
    {
        style.WindowPadding = ImVec2(6.0f, 6.0f);
        style.ItemSpacing = ImVec2(6.0f, 3.0f);
        style.FrameRounding = 3.0f;
        style.FrameBorderSize = 1.0f;
        style.GrabRounding = 2.0f;
        style.PopupRounding = 2.0f;
        style.TabRounding = 2.0f;
        style.TabBarOverlineSize = 2.0f;
        style.IndentSpacing = 15.0f;
        style.ScrollbarSize = 13.0f;
        style.ScrollbarRounding = 6.0f;

        ThemePalette p;
        p.text              = Rgb(210, 210, 210);
        p.textDisabled      = Rgb(127, 127, 127);
        p.window            = Rgb(56, 56, 56);
        p.popup             = Rgb(48, 48, 48);
        p.menuBar           = Rgb(25, 25, 25);
        p.titleBar          = Rgb(40, 40, 40);
        p.border            = Rgb(26, 26, 26);
        p.field             = Rgb(42, 42, 42);
        p.fieldHovered      = Rgb(50, 50, 50);
        p.fieldActive       = Rgb(36, 36, 36);
        p.button            = Rgb(88, 88, 88);
        p.buttonHovered     = Rgb(103, 103, 103);
        p.buttonActive      = Rgb(70, 96, 124);
        p.header            = Rgb(62, 62, 62);
        p.headerHovered     = Rgb(71, 71, 71);
        p.headerActive      = Rgb(44, 93, 135);
        p.tabBar            = Rgb(40, 40, 40);
        p.tab               = Rgb(40, 40, 40);
        p.tabHovered        = Rgb(48, 48, 48);
        p.tabSelected       = Rgb(60, 60, 60);
        p.tabOverline       = Rgb(58, 121, 187);
        p.scrollGrab        = Rgb(95, 95, 95);
        p.scrollGrabHovered = Rgb(104, 104, 104);
        p.accent            = Rgb(58, 121, 187);
        p.accentHovered     = Rgb(76, 126, 255);
        p.checkMark         = Rgb(222, 222, 222);

        ApplyPalette(style, p);
    }

}
