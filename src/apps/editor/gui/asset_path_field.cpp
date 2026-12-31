#include "asset_path_field.hpp"

#include "engine/world/engine.hpp"
#include "engine/assets/assetID.hpp"
#include "engine/assets/vfs/filesystem.hpp"
#include "engine/core/text/fuzzy_match.hpp"

#include "imgui/imgui.h"

#include "apps/editor/gui/IconsLucide.h"
#include "apps/editor/gui/notifications.hpp"
#include "apps/editor/gui/dragdrop/asset_drag_drop.hpp"
#include "apps/editor/gui/panels/asset_browser/asset_browser.hpp"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <filesystem>
#include <set>
#include <string_view>
#include <vector>
#include "apps/editor/gui/ui_scale.hpp"

namespace Shard::Editor::GUI{

    namespace{

        bool HasExtension(const std::string& name, const std::string& extension)
        {
            if(name.size() < extension.size())
                return false;
            for(size_t i = 0; i < extension.size(); ++i)
                if(std::tolower(static_cast<unsigned char>(name[name.size() - extension.size() + i])) != std::tolower(static_cast<unsigned char>(extension[i])))
                    return false;
            return true;
        }

        bool MatchesExtensions(const std::string& name, const char* extensions)
        {
            if(!extensions || !extensions[0])
                return true;
            const std::string list = extensions;
            size_t begin = 0;
            while(begin <= list.size()){
                size_t end = list.find(';', begin);
                if(end == std::string::npos)
                    end = list.size();
                const std::string extension = list.substr(begin, end - begin);
                if(!extension.empty() && HasExtension(name, extension))
                    return true;
                begin = end + 1;
            }
            return false;
        }

        std::string StripExtension(const std::string& name)
        {
            const size_t dot = name.find_last_of('.');
            const size_t slash = name.find_last_of("/\\");
            if(dot == std::string::npos || (slash != std::string::npos && dot < slash))
                return name;
            return name.substr(0, dot);
        }

        void CollectCandidates(std::vector<std::string>& out, const char* extensions, AssetPathMode mode)
        {
            std::set<std::string> names;

            auto* manager = Engine::Core::GetEngine().GetAssetIDManager();
            if(manager){
                for(const auto& [assetId, info] : manager->AssetIDMap){
                    if(!info || info->baseInfos.isDirectory || info->baseInfos.nameInProject.empty())
                        continue;
                    const std::string& path = info->baseInfos.nameInProject;
                    if(!MatchesExtensions(path, extensions))
                        continue;
                    names.insert(mode == AssetPathMode::ShaderName ? StripExtension(path) : path);
                }
            }

            if(mode == AssetPathMode::ShaderName){
                auto* files = Engine::Core::GetEngine().GetFileManager();
                if(files){
                    namespace fs = std::filesystem;
                    std::error_code ec;
                    const fs::path root = fs::path(files->GetCurrentExecutablePath().full) / "engine_resources";
                    if(fs::exists(root, ec)){
                        for(fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)){
                            if(!it->is_regular_file(ec))
                                continue;
                            const std::string relative = it->path().lexically_relative(root).generic_string();
                            if(relative.rfind("shaders/", 0) == 0 && MatchesExtensions(relative, extensions))
                                names.insert(StripExtension(relative));
                        }
                    }
                }
            }

            out.assign(names.begin(), names.end());
        }

        std::string ToStoredName(const std::string& dropped, AssetPathMode mode)
        {
            return mode == AssetPathMode::ShaderName ? StripExtension(dropped) : dropped;
        }
    }

    bool DrawAssetPathField(const char* id, std::string& value, const char* extensions, AssetBrowser* browser, AssetPathMode mode, const char* emptyLabel, float width)
    {
        const ImGuiStyle& style = ImGui::GetStyle();
        const float buttonSize = ImGui::GetFrameHeight();
        const float fieldWidth = (width > 0.0f ? width : ImGui::GetContentRegionAvail().x) - 3.0f * (buttonSize + style.ItemInnerSpacing.x);
        const bool empty = value.empty();
        const std::string idString = id;
        const std::string popupId = "##AssetPathPicker" + idString;

        bool changed = false;
        auto assign = [&](const std::string& name){
            if(value != name){
                value = name;
                changed = true;
            }
        };

        const std::string label = (empty ? std::string(emptyLabel) : value) + idString;
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
        if(empty)
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        if(ImGui::Button(label.c_str(), ImVec2(fieldWidth, 0.0f)))
            ImGui::OpenPopup(popupId.c_str());
        if(empty)
            ImGui::PopStyleColor();
        ImGui::PopStyleVar();

        if(ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("%s\nClick to pick, or drop one from the browser", empty ? "Nothing selected" : value.c_str());

        if(ImGui::BeginDragDropTarget()){
            const std::vector<std::string> payload = DragDrop::PeekAssetDragDropPayload();
            const auto match = std::find_if(payload.begin(), payload.end(), [&](const std::string& name){ return MatchesExtensions(name, extensions); });
            if(match != payload.end()){
                if(!DragDrop::AcceptAssetDragDropPayload().empty())
                    assign(ToStoredName(*match, mode));
            }
            else if(!payload.empty() && ImGui::IsMouseReleased(ImGuiMouseButton_Left)){
                DEBUG_WARNING(payload.front(), " : this field takes ", extensions, " assets");
                Notifications::Error("%s : this field takes %s assets", payload.front().c_str(), extensions);
            }
            ImGui::EndDragDropTarget();
        }

        ImGui::SetNextWindowSizeConstraints(Px(280.0f, 120.0f), ImVec2(FLT_MAX, Px(420.0f)));
        if(ImGui::BeginPopup(popupId.c_str())){
            static char filter[128] = "";
            static std::string builtFor;
            static std::vector<std::string> candidates;
            const bool appearing = ImGui::IsWindowAppearing();
            if(appearing){
                filter[0] = '\0';
                ImGui::SetKeyboardFocusHere();
            }

            ImGui::SetNextItemWidth(-FLT_MIN);
            const bool enterPressed = ImGui::InputTextWithHint("##PickerFilter", ICON_LC_SEARCH "  Search...", filter, sizeof(filter), ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::Separator();

            if(ImGui::Selectable("None", empty)){
                assign(std::string());
                ImGui::CloseCurrentPopup();
            }

            if(appearing || builtFor != filter){
                builtFor = filter;

                std::vector<std::string> all;
                CollectCandidates(all, extensions, mode);

                struct Ranked { std::string name; int score; };
                std::vector<Ranked> ranked;
                for(std::string& path : all){
                    int score = 0;
                    if(filter[0] != '\0'){
                        const size_t slash = path.find_last_of("/\\");
                        const std::string_view fileName = slash == std::string::npos ? std::string_view(path) : std::string_view(path).substr(slash + 1);
                        const Engine::Core::Text::FuzzyResult match = Engine::Core::Text::FuzzyMatchAny(filter, { fileName, std::string_view(path) }, { 100, 55 });
                        if(!match.matched)
                            continue;
                        score = match.score;
                    }
                    ranked.push_back({ std::move(path), score });
                }
                std::sort(ranked.begin(), ranked.end(), [](const Ranked& l, const Ranked& r){
                    if(l.score != r.score)
                        return l.score > r.score;
                    return l.name < r.name;
                });
                candidates.clear();
                for(Ranked& r : ranked)
                    candidates.push_back(std::move(r.name));
            }

            if(enterPressed && filter[0] != '\0' && !candidates.empty()){
                assign(candidates[0]);
                ImGui::CloseCurrentPopup();
            }

            ImGui::BeginChild("##PickerList", Px(0.0f, 260.0f));
            if(candidates.empty())
                ImGui::TextDisabled("No matching asset");
            ImGuiListClipper clipper;
            clipper.Begin((int)candidates.size());
            while(clipper.Step()){
                for(int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++){
                    const bool selected = candidates[i] == value;
                    if(ImGui::Selectable(candidates[i].c_str(), selected)){
                        assign(candidates[i]);
                        ImGui::CloseCurrentPopup();
                    }
                    if(selected && ImGui::IsWindowAppearing())
                        ImGui::SetScrollHereY();
                }
            }
            ImGui::EndChild();
            ImGui::EndPopup();
        }

        ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
        const std::string selectedName = browser ? browser->GetSelectedAssetName() : std::string();
        const bool canUse = !selectedName.empty() && MatchesExtensions(selectedName, extensions);
        ImGui::BeginDisabled(!canUse);
        if(ImGui::Button((std::string(ICON_LC_CIRCLE_ARROW_LEFT) + idString + "Use").c_str(), ImVec2(buttonSize, buttonSize)))
            assign(ToStoredName(selectedName, mode));
        ImGui::EndDisabled();
        if(ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)){
            if(canUse)
                ImGui::SetTooltip("Use the asset selected in the browser\n%s", selectedName.c_str());
            else if(!selectedName.empty())
                ImGui::SetTooltip("The asset selected in the browser is not the type this field takes");
            else
                ImGui::SetTooltip("Select an asset in the browser to use it here");
        }

        ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
        ImGui::BeginDisabled(empty || !browser || mode != AssetPathMode::File);
        if(ImGui::Button((std::string(ICON_LC_FOLDER_SEARCH) + idString + "Browse").c_str(), ImVec2(buttonSize, buttonSize)))
            browser->RevealAsset(value);
        ImGui::EndDisabled();
        if(ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Browse to the asset in the Asset Browser");

        ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
        ImGui::BeginDisabled(empty);
        if(ImGui::Button((std::string(ICON_LC_X) + idString + "Clear").c_str(), ImVec2(buttonSize, buttonSize)))
            assign(std::string());
        ImGui::EndDisabled();
        if(ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Clear");

        return changed;
    }
}
