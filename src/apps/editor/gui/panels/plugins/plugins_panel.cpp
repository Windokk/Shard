#include "plugins_panel.hpp"

#include "apps/editor/gui/IconsLucide.h"
#include "apps/editor/gui/popups.hpp"
#include "apps/editor/gui/panels/asset_browser/asset_operations.hpp"
#include "engine/core/text/fuzzy_match.hpp"
#include "engine/plugins/manager.hpp"
#include "engine/platform/clipboard/clipboard.hpp"
#include "engine/platform/windowing/iwindow.hpp"
#include "engine/world/engine.hpp"

#include "imgui/imgui.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cstdio>
#include <filesystem>
#include <sstream>
#include "apps/editor/gui/ui_scale.hpp"

namespace Shard::Editor::GUI{

    using namespace Shard::Engine::Plugins;

    namespace {
        const ImVec4 kGreen(0.30f, 0.80f, 0.40f, 1.0f);
        const ImVec4 kRed(0.95f, 0.35f, 0.30f, 1.0f);
        const ImVec4 kYellow(0.90f, 0.75f, 0.30f, 1.0f);
        const ImVec4 kBlue(0.40f, 0.65f, 0.95f, 1.0f);
        const ImVec4 kGrey(0.65f, 0.65f, 0.65f, 1.0f);

        const char* const kStatusNames[] = { "Enabled", "Disabled", "Failed", "Pending", "Not loaded" };
        const char* const kTrustNames[] = { "Built-in", "Signed", "Untrusted publisher", "Unsigned", "Blocked", "Unknown" };
        const char* const kSortNames[] = { "Load order", "Name", "State", "Trust", "Publisher", "Frame cost" };

        const ImVec4 kStatusColors[] = { kGreen, kGrey, kRed, kYellow, kYellow };
        const ImVec4 kTrustColors[] = { kBlue, kGreen, kYellow, kGrey, kRed, kGrey };
        const char* const kTrustIcons[] = { ICON_LC_PACKAGE, ICON_LC_SHIELD_CHECK, ICON_LC_SHIELD_ALERT, ICON_LC_SHIELD_OFF, ICON_LC_SHIELD_X, ICON_LC_SHIELD };

        const char* KindLabel(const PluginManifest& m)
        {
            return m.moduleKind != ModuleKind::None ? ModuleKindName(m.moduleKind) : PluginKindName(m.kind);
        }

        const char* TierLabel(TrustTier tier)
        {
            switch(tier){
                case TrustTier::FirstParty: return "First party (full access)";
                case TrustTier::Native:     return "Native (full access)";
                case TrustTier::Sandboxed:  return "Sandboxed";
                case TrustTier::Data:       return "Data only";
            }
            return "?";
        }

        std::string Lower(std::string text)
        {
            for(char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return text;
        }

        bool IsListed(const Rejection& rejection)
        {
            return rejection.kind != Rejection::Kind::WrongHost && rejection.kind != Rejection::Kind::Duplicate;
        }

        bool IsProblem(const Rejection& rejection)
        {
            return IsListed(rejection) && rejection.kind != Rejection::Kind::Disabled;
        }

        bool IsTrustedNow(const std::string& publisher, const std::string& key)
        {
            const auto& publishers = PluginManager::Get().Trust().Publishers();
            auto it = publishers.find(publisher);
            return it != publishers.end() && Lower(it->second) == Lower(key);
        }

        void Badge(const char* text, const ImVec4& color)
        {
            const ImVec2 padding = Px(6.0f, 2.0f);
            const ImVec2 size = ImGui::CalcTextSize(text);
            const ImVec2 min = ImGui::GetCursorScreenPos();
            const ImVec2 max(min.x + size.x + padding.x * 2.0f, min.y + size.y + padding.y * 2.0f);
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(min, max, ImGui::GetColorU32(ImVec4(color.x, color.y, color.z, 0.18f)), Px(4.0f));
            draw->AddText(ImVec2(min.x + padding.x, min.y + padding.y), ImGui::GetColorU32(color), text);
            ImGui::Dummy(ImVec2(max.x - min.x, max.y - min.y));
        }

        void NextBadge(const char* text)
        {
            const float width = ImGui::CalcTextSize(text).x + Px(12.0f);
            const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
            if(ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width < right)
                ImGui::SameLine();
        }

        void Wrapped(const ImVec4& color, const std::string& text)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            ImGui::TextWrapped("%s", text.c_str());
            ImGui::PopStyleColor();
        }

        bool BeginProperties(const char* id)
        {
            if(!ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchProp))
                return false;
            ImGui::TableSetupColumn("##label", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 8.0f);
            ImGui::TableSetupColumn("##value", ImGuiTableColumnFlags_WidthStretch);
            return true;
        }

        void PropertyLabel(const char* label)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", label);
            ImGui::TableNextColumn();
        }

        void Property(const char* label, const std::string& value)
        {
            PropertyLabel(label);
            ImGui::TextWrapped("%s", value.c_str());
        }

        void CopyableKey(const std::string& key)
        {
            const std::string shown = key.size() > 24 ? key.substr(0, 12) + "..." + key.substr(key.size() - 8) : key;
            ImGui::TextUnformatted(shown.c_str());
            if(ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", key.c_str());
            ImGui::SameLine();
            ImGui::PushID(key.c_str());
            if(ImGui::SmallButton(ICON_LC_COPY))
                ImGui::SetClipboardText(key.c_str());
            ImGui::PopID();
        }
    }

    void PluginsPanel::Draw(bool* open)
    {
        ImGui::SetNextWindowSize(Px(920, 600), ImGuiCond_FirstUseEver);
        if(!ImGui::Begin("Plugins", open)){
            ImGui::End();
            return;
        }

        PluginManager& manager = PluginManager::Get();
        if(!manager.IsStarted()){
            ImGui::TextDisabled("The plugin system is not running.");
            ImGui::End();
            return;
        }

        ProcessImports();
        DrawHeader();
        DrawMessage();

        if(ImGui::BeginTabBar("##pluginTabs")){
            const ImGuiTabItemFlags flags = m_ShowPluginsTab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
            m_ShowPluginsTab = false;
            if(ImGui::BeginTabItem(ICON_LC_PUZZLE " Plugins###plugins", nullptr, flags)){
                DrawPluginsTab();
                ImGui::EndTabItem();
            }
            if(ImGui::BeginTabItem(ICON_LC_SHIELD " Trust###trust")){
                DrawTrustTab();
                ImGui::EndTabItem();
            }
            const int problems = CountProblems();
            const std::string label = std::string(ICON_LC_TRIANGLE_ALERT " Problems") + (problems ? " (" + std::to_string(problems) + ")" : "") + "###problems";
            if(ImGui::BeginTabItem(label.c_str())){
                DrawProblemsTab();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }

        ImGui::End();
    }

    void PluginsPanel::DrawHeader()
    {
        PluginManager& manager = PluginManager::Get();
        const bool canInstall = !manager.InstallDirectory().empty();

        ImGui::BeginDisabled(!canInstall);
        if(ImGui::Button(ICON_LC_DOWNLOAD " Import"))
            ImGui::OpenPopup("##import");
        ImGui::EndDisabled();
        if(ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)){
            if(canInstall)
                ImGui::SetTooltip("Into %s\nArchives must be signed by a trusted publisher.", manager.InstallDirectory().c_str());
            else
                ImGui::SetTooltip("Open a project : plugins are installed in its plugins folder.");
        }
        if(ImGui::BeginPopup("##import")){
            if(ImGui::MenuItem("Plugin archive..."))
                OpenImportDialog(false, false);
            ImGui::SeparatorText("Bundle");
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0f);
            ImGui::InputTextWithHint("##installOnly", "only these ids, empty for all", m_InstallOnly, sizeof(m_InstallOnly));
            if(ImGui::MenuItem("Bundle file..."))
                OpenImportDialog(true, false);
            if(ImGui::MenuItem("Bundle folder..."))
                OpenImportDialog(true, true);
            ImGui::EndPopup();
        }

        if(!manager.Config().lockfilePath.empty()){
            ImGui::SameLine();
            if(ImGui::Button(ICON_LC_LOCK " Write plugins.lock")){
                const bool written = manager.WriteLockfile(manager.Config().lockfilePath);
                Report(!written, written ? "Wrote plugins.lock" : "Could not write plugins.lock");
            }
        }

        char hashText[32];
        std::snprintf(hashText, sizeof(hashText), "%016llx", static_cast<unsigned long long>(manager.SimulationPluginHash()));
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("simulation set %s", hashText);
        if(ImGui::IsItemHovered())
            ImGui::SetTooltip("What a replay records and a server compares : the plugins that change the simulation,\nwith their versions and content. Click to copy.");
        if(ImGui::IsItemClicked())
            ImGui::SetClipboardText(hashText);
    }

    void PluginsPanel::DrawMessage()
    {
        if(m_LastMessage.empty())
            return;
        ImGui::PushID("##message");
        const bool dismiss = ImGui::SmallButton(ICON_LC_X);
        ImGui::SameLine();
        Wrapped(m_LastMessageIsError ? kRed : kGreen, m_LastMessage);
        ImGui::PopID();
        if(dismiss)
            m_LastMessage.clear();
    }

    std::vector<PluginsPanel::Entry> PluginsPanel::CollectEntries() const
    {
        PluginManager& manager = PluginManager::Get();
        std::vector<Entry> entries;

        for(const auto& record : manager.Plugins()){
            const PluginRecord& r = *record;
            Entry e;
            e.key = r.manifest.id;
            e.id = r.manifest.id;
            e.name = r.manifest.name.empty() ? r.manifest.id : r.manifest.name;
            e.version = r.manifest.version.ToString();
            e.kind = KindLabel(r.manifest);
            e.description = r.manifest.description;
            e.publisher = !r.signature.publisher.empty() ? r.signature.publisher : r.manifest.authors.empty() ? std::string() : r.manifest.authors.front();
            e.loadOrder = r.owner;
            e.ms = r.IsRunning() ? r.systemsMsAverage + r.frameMsAverage : 0.0;

            switch(r.state){
                case PluginState::Enabled:  e.status = Status::Enabled; break;
                case PluginState::Disabled: e.status = Status::Disabled; break;
                case PluginState::Failed:   e.status = Status::Failed; break;
                default:                    e.status = Status::Pending; break;
            }

            if(r.isStatic) e.trust = Trust::BuiltIn;
            else if(r.signature.status == SignatureInfo::Status::Valid) e.trust = Trust::Signed;
            else if(r.signature.status == SignatureInfo::Status::Untrusted) e.trust = Trust::Untrusted;
            else e.trust = Trust::Unsigned;

            entries.push_back(std::move(e));
        }

        const auto& rejections = manager.Rejections();
        for(size_t i = 0; i < rejections.size(); i++){
            const Rejection& rej = rejections[i];
            if(!IsListed(rej))
                continue;
            Entry e;
            e.key = "rejected:" + std::to_string(i) + ":" + rej.id;
            e.id = rej.id;
            e.name = rej.id;
            e.version = rej.version;
            e.publisher = rej.publisher;
            e.description = rej.reason;
            e.status = rej.kind == Rejection::Kind::Disabled ? Status::Disabled : Status::NotLoaded;
            e.trust = rej.kind == Rejection::Kind::Untrusted ? Trust::Blocked : Trust::Unknown;
            e.loadOrder = UINT32_MAX;
            e.rejection = static_cast<int>(i);
            entries.push_back(std::move(e));
        }

        return entries;
    }

    std::vector<PluginsPanel::Entry> PluginsPanel::FilterAndSort(const std::vector<Entry>& all) const
    {
        const bool searching = m_Search[0] != '\0';
        std::vector<Entry> out;
        for(const Entry& source : all){
            if(m_HiddenStatus & (1u << static_cast<int>(source.status))) continue;
            if(m_HiddenTrust & (1u << static_cast<int>(source.trust))) continue;
            if(!m_ShowBuiltIn && source.trust == Trust::BuiltIn) continue;
            if(std::find(m_HiddenKinds.begin(), m_HiddenKinds.end(), source.kind) != m_HiddenKinds.end()) continue;

            Entry e = source;
            if(searching){
                const auto match = Engine::Core::Text::FuzzyMatchAny(m_Search, { e.name, e.id, e.publisher, e.kind }, { 100, 90, 70, 60 });
                if(match.matched)
                    e.score = match.score;
                else if(Lower(e.description).find(Lower(m_Search)) != std::string::npos)
                    e.score = 1;
                else
                    continue;
            }
            out.push_back(std::move(e));
        }

        std::stable_sort(out.begin(), out.end(), [&](const Entry& a, const Entry& b){
            const Entry& x = m_Descending ? b : a;
            const Entry& y = m_Descending ? a : b;
            switch(m_Sort){
                case Sort::Name:      return Lower(x.name) < Lower(y.name);
                case Sort::State:     if(x.status != y.status) return x.status < y.status; break;
                case Sort::Trust:     if(x.trust != y.trust) return x.trust < y.trust; break;
                case Sort::Publisher: if(Lower(x.publisher) != Lower(y.publisher)) return Lower(x.publisher) < Lower(y.publisher); break;
                case Sort::Cost:      if(x.ms != y.ms) return x.ms > y.ms; break;
                case Sort::LoadOrder:
                    if(searching && x.score != y.score) return x.score > y.score;
                    return x.loadOrder < y.loadOrder;
            }
            return Lower(x.name) < Lower(y.name);
        });

        return out;
    }

    void PluginsPanel::DrawPluginsTab()
    {
        const std::vector<Entry> all = CollectEntries();
        DrawToolbar(all);
        const std::vector<Entry> shown = FilterAndSort(all);

        ImGui::TextDisabled("%zu of %zu plugins", shown.size(), all.size());
        if(HasFilters()){
            ImGui::SameLine();
            if(ImGui::SmallButton("Clear search and filters"))
                ResetFilters();
        }

        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const bool wide = avail.x > ImGui::GetFontSize() * 42.0f;
        const ImVec2 listSize = wide ? ImVec2(avail.x * 0.42f, 0.0f) : ImVec2(0.0f, avail.y * 0.45f);
        const ImGuiChildFlags resize = wide ? ImGuiChildFlags_ResizeX : ImGuiChildFlags_ResizeY;

        if(ImGui::BeginChild(wide ? "##listWide" : "##listTall", listSize, ImGuiChildFlags_Borders | resize))
            DrawList(shown);
        ImGui::EndChild();

        if(wide)
            ImGui::SameLine();

        if(ImGui::BeginChild("##detailsPane", ImVec2(0, 0), ImGuiChildFlags_Borders))
            DrawDetails(all);
        ImGui::EndChild();
    }

    void PluginsPanel::DrawToolbar(const std::vector<Entry>& all)
    {
        const ImGuiStyle& style = ImGui::GetStyle();
        const char* filterLabel = HasFilters() ? ICON_LC_FUNNEL " Filter *###filter" : ICON_LC_FUNNEL " Filter###filter";
        const float filterWidth = ImGui::CalcTextSize(ICON_LC_FUNNEL " Filter *").x + style.FramePadding.x * 2.0f;
        const float sortWidth = ImGui::GetFontSize() * 9.0f;
        const float directionWidth = ImGui::GetFrameHeight();
        const float trailing = filterWidth + sortWidth + directionWidth + style.ItemSpacing.x * 3.0f;

        ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - trailing, ImGui::GetFontSize() * 8.0f));
        ImGui::InputTextWithHint("##search", ICON_LC_SEARCH " Search name, id, publisher...", m_Search, sizeof(m_Search));

        ImGui::SameLine();
        if(ImGui::Button(filterLabel, ImVec2(filterWidth, 0)))
            ImGui::OpenPopup("##filters");
        DrawFilterPopup(all);

        ImGui::SameLine();
        ImGui::SetNextItemWidth(sortWidth);
        int sort = static_cast<int>(m_Sort);
        if(ImGui::Combo("##sort", &sort, kSortNames, IM_ARRAYSIZE(kSortNames)))
            m_Sort = static_cast<Sort>(sort);
        if(ImGui::IsItemHovered())
            ImGui::SetTooltip("Order by");

        ImGui::SameLine();
        if(ImGui::Button(m_Descending ? ICON_LC_ARROW_DOWN "##direction" : ICON_LC_ARROW_UP "##direction", ImVec2(directionWidth, 0)))
            m_Descending = !m_Descending;
        if(ImGui::IsItemHovered())
            ImGui::SetTooltip(m_Descending ? "Reversed order" : "Normal order");
    }

    void PluginsPanel::DrawFilterPopup(const std::vector<Entry>& all)
    {
        if(!ImGui::BeginPopup("##filters"))
            return;

        auto maskRow = [](const char* name, uint32_t& hidden, int bit, size_t count){
            bool shown = !(hidden & (1u << bit));
            const std::string label = std::string(name) + " (" + std::to_string(count) + ")###" + name;
            if(ImGui::Checkbox(label.c_str(), &shown))
                hidden ^= 1u << bit;
        };

        ImGui::SeparatorText("State");
        ImGui::PushID("state");
        for(int i = 0; i < IM_ARRAYSIZE(kStatusNames); i++){
            const size_t count = std::count_if(all.begin(), all.end(), [i](const Entry& e){ return static_cast<int>(e.status) == i; });
            maskRow(kStatusNames[i], m_HiddenStatus, i, count);
        }
        ImGui::PopID();

        ImGui::SeparatorText("Trust");
        ImGui::PushID("trust");
        for(int i = 0; i < IM_ARRAYSIZE(kTrustNames); i++){
            const size_t count = std::count_if(all.begin(), all.end(), [i](const Entry& e){ return static_cast<int>(e.trust) == i; });
            maskRow(kTrustNames[i], m_HiddenTrust, i, count);
        }
        ImGui::PopID();

        ImGui::SeparatorText("Kind");
        std::vector<std::string> kinds;
        for(const Entry& e : all)
            if(!e.kind.empty() && std::find(kinds.begin(), kinds.end(), e.kind) == kinds.end())
                kinds.push_back(e.kind);
        std::sort(kinds.begin(), kinds.end());
        ImGui::PushID("kind");
        for(const std::string& kind : kinds){
            auto it = std::find(m_HiddenKinds.begin(), m_HiddenKinds.end(), kind);
            bool shown = it == m_HiddenKinds.end();
            if(ImGui::Checkbox(kind.c_str(), &shown)){
                if(shown) m_HiddenKinds.erase(it);
                else m_HiddenKinds.push_back(kind);
            }
        }
        ImGui::PopID();

        ImGui::Separator();
        ImGui::Checkbox("Show built-in plugins", &m_ShowBuiltIn);
        if(ImGui::Button("Reset", ImVec2(-FLT_MIN, 0)))
            ResetFilters();

        ImGui::EndPopup();
    }

    void PluginsPanel::DrawList(const std::vector<Entry>& entries)
    {
        if(entries.empty()){
            ImGui::TextDisabled("No plugin matches.");
            return;
        }
        for(const Entry& entry : entries)
            DrawRow(entry);
    }

    void PluginsPanel::DrawRow(const Entry& entry)
    {
        const ImGuiStyle& style = ImGui::GetStyle();
        const float line = ImGui::GetTextLineHeight();
        const float height = line * 2.0f + style.FramePadding.y * 2.0f;

        ImGui::PushID(entry.key.c_str());
        if(ImGui::Selectable("##row", m_Selected == entry.key, ImGuiSelectableFlags_None, ImVec2(0, height)))
            m_Selected = entry.key;

        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        const bool visible = ImGui::IsItemVisible();

        if(ImGui::BeginPopupContextItem("##context")){
            m_Selected = entry.key;
            if(entry.rejection < 0){
                PluginRecord* r = PluginManager::Get().Find(entry.id);
                if(r){
                    const bool on = r->state == PluginState::Enabled || r->state == PluginState::Initialized;
                    const bool enginePart = r->isStatic && entry.id.compare(0, 6, "shard.") == 0;
                    if(ImGui::MenuItem(on ? "Disable" : "Enable", nullptr, false, !enginePart))
                        SetEnabled(entry.id, !on);
                    if(!r->manifest.rootDir.empty() && ImGui::MenuItem("Show in file explorer"))
                        AssetOperations::RevealInFileExplorer(r->manifest.rootDir, false);
                }
            }
            if(ImGui::MenuItem("Copy id"))
                ImGui::SetClipboardText(entry.id.c_str());
            ImGui::EndPopup();
        }

        if(visible){
            ImDrawList* draw = ImGui::GetWindowDrawList();
            const float iconWidth = ImGui::GetFontSize() * 1.8f;
            const float top = min.y + style.FramePadding.y;
            const float left = min.x + style.FramePadding.x;
            const float textLeft = left + iconWidth;
            const int status = static_cast<int>(entry.status);
            const int trust = static_cast<int>(entry.trust);

            draw->AddText(ImVec2(left, top + line * 0.5f), ImGui::GetColorU32(kTrustColors[trust]), kTrustIcons[trust]);

            const char* state = kStatusNames[status];
            const float stateWidth = ImGui::CalcTextSize(state).x;
            const float right = max.x - style.FramePadding.x;
            draw->AddText(ImVec2(right - stateWidth, top), ImGui::GetColorU32(kStatusColors[status]), state);

            char cost[32] = {};
            float costWidth = 0.0f;
            if(entry.status == Status::Enabled){
                std::snprintf(cost, sizeof(cost), "%.2f ms", entry.ms);
                costWidth = ImGui::CalcTextSize(cost).x;
                draw->AddText(ImVec2(right - costWidth, top + line), ImGui::GetColorU32(ImGuiCol_TextDisabled), cost);
            }

            draw->PushClipRect(ImVec2(textLeft, min.y), ImVec2(right - stateWidth - style.ItemSpacing.x, top + line), true);
            draw->AddText(ImVec2(textLeft, top), ImGui::GetColorU32(ImGuiCol_Text), entry.name.c_str());
            if(!entry.version.empty())
                draw->AddText(ImVec2(textLeft + ImGui::CalcTextSize(entry.name.c_str()).x + style.ItemSpacing.x, top),
                              ImGui::GetColorU32(ImGuiCol_TextDisabled), entry.version.c_str());
            draw->PopClipRect();

            std::string second = entry.id;
            if(!entry.kind.empty()) second += "  ·  " + entry.kind;
            if(!entry.publisher.empty()) second += "  ·  " + entry.publisher;
            draw->PushClipRect(ImVec2(textLeft, top + line), ImVec2(right - costWidth - style.ItemSpacing.x, max.y), true);
            draw->AddText(ImVec2(textLeft, top + line), ImGui::GetColorU32(ImGuiCol_TextDisabled), second.c_str());
            draw->PopClipRect();

            if(ImGui::IsMouseHoveringRect(min, ImVec2(textLeft, max.y)) && ImGui::IsWindowHovered())
                ImGui::SetTooltip("%s", kTrustNames[trust]);
        }
        ImGui::PopID();
    }

    void PluginsPanel::DrawDetails(const std::vector<Entry>& all)
    {
        auto it = std::find_if(all.begin(), all.end(), [this](const Entry& e){ return e.key == m_Selected; });
        if(it == all.end()){
            ImGui::TextDisabled("Select a plugin to see what it registered and to control it.");
            return;
        }

        const Entry& entry = *it;
        ImGui::PushID(entry.key.c_str());
        ImGui::TextUnformatted(entry.name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", entry.version.c_str());
        ImGui::TextDisabled("%s", entry.id.c_str());
        ImGui::SameLine();
        if(ImGui::SmallButton(ICON_LC_COPY))
            ImGui::SetClipboardText(entry.id.c_str());

        const int status = static_cast<int>(entry.status);
        const int trust = static_cast<int>(entry.trust);
        Badge(kStatusNames[status], kStatusColors[status]);
        const std::string trustText = std::string(kTrustIcons[trust]) + " " + kTrustNames[trust];
        NextBadge(trustText.c_str());
        Badge(trustText.c_str(), kTrustColors[trust]);
        if(!entry.kind.empty()){
            NextBadge(entry.kind.c_str());
            Badge(entry.kind.c_str(), kGrey);
        }

        if(entry.rejection < 0)
            DrawRecordDetails(entry);
        else
            DrawRejectionDetails(entry);
        ImGui::PopID();
    }

    void PluginsPanel::DrawRecordDetails(const Entry& entry)
    {
        PluginManager& manager = PluginManager::Get();
        PluginRecord* r = manager.Find(entry.id);
        if(!r)
            return;

        const std::string id = entry.id;
        const PluginManifest& m = r->manifest;
        const bool enginePart = r->isStatic && id.compare(0, 6, "shard.") == 0;
        const bool on = r->state == PluginState::Enabled || r->state == PluginState::Initialized;

        ImGui::Spacing();
        ImGui::BeginDisabled(enginePart);
        const bool toggle = ImGui::Button(on ? ICON_LC_POWER " Disable" : r->state == PluginState::Failed ? ICON_LC_REFRESH_CW " Try again" : ICON_LC_POWER " Enable");
        ImGui::EndDisabled();
        if(enginePart && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Part of the engine, it cannot be turned off.");

        const bool canReload = manager.Config().allowHotReload && !r->isStatic && m.moduleKind != ModuleKind::Datapack && !r->legacy;
        ImGui::SameLine();
        ImGui::BeginDisabled(!canReload);
        const bool reload = ImGui::Button(ICON_LC_REFRESH_CW " Reload");
        ImGui::EndDisabled();
        if(!canReload && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Only a library built with SHARD_PLUGIN can be reloaded, and only while the editor is not deterministic.");

        if(r->installed){
            ImGui::SameLine();
            ImGui::BeginDisabled(r->IsLive());
            if(ImGui::Button(ICON_LC_TRASH_2 " Uninstall"))
                AskUninstall(id);
            ImGui::EndDisabled();
            if(r->IsLive() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Disable the plugin and restart before removing it.");
        }

        if(toggle){
            SetEnabled(id, !on);
            return;
        }
        if(reload){
            Reload(id);
            return;
        }

        if(!r->error.empty())
            Wrapped(kRed, ICON_LC_CIRCLE_ALERT " " + r->error);
        for(const std::string& warning : r->warnings)
            Wrapped(kYellow, ICON_LC_TRIANGLE_ALERT " " + warning);

        if(!m.description.empty()){
            ImGui::Spacing();
            ImGui::TextWrapped("%s", m.description.c_str());
        }
        if(!m.authors.empty()){
            std::string authors;
            for(const std::string& author : m.authors)
                authors += (authors.empty() ? "" : ", ") + author;
            ImGui::TextDisabled("By %s", authors.c_str());
        }

        ImGui::SeparatorText("Trust");
        if(BeginProperties("##trustProps")){
            Property("Access", TierLabel(m.tier));
            Property("Signature", r->isStatic ? "built into the application" : SignatureStatusName(r->signature.status));
            if(!r->signature.publisher.empty())
                Property("Publisher", r->signature.publisher);
            if(!r->signature.publicKey.empty()){
                PropertyLabel("Key");
                CopyableKey(r->signature.publicKey);
            }
            if(!m.permissions.empty()){
                std::string permissions;
                for(const std::string& permission : m.permissions)
                    permissions += (permissions.empty() ? "" : ", ") + permission;
                Property("Permissions", permissions);
            }
            ImGui::EndTable();
        }
        if(r->signature.status == SignatureInfo::Status::Untrusted){
            if(IsTrustedNow(r->signature.publisher, r->signature.publicKey))
                Wrapped(kGreen, "Publisher trusted. Restart to apply.");
            else if(ImGui::Button(ICON_LC_SHIELD_CHECK " Trust publisher..."))
                AskTrust(r->signature.publisher, r->signature.publicKey);
        }

        if(!m.dependencies.empty() || !m.conflicts.empty() || !m.provides.empty()){
            ImGui::SeparatorText("Relations");
            auto spec = [this, &manager](const DependencySpec& dependency, bool conflict){
                PluginRecord* other = manager.Find(dependency.id);
                std::string label = dependency.id + " " + dependency.range.Text();
                if(dependency.optional) label += " (optional)";
                if(conflict) label = "conflicts with " + label;
                const ImVec4 color = conflict ? (other ? kRed : kGrey) : other && other->IsRunning() ? kGreen : dependency.optional ? kGrey : kYellow;
                ImGui::PushStyleColor(ImGuiCol_Text, color);
                if(ImGui::Selectable(label.c_str(), false, other ? 0 : ImGuiSelectableFlags_Disabled))
                    Select(dependency.id);
                ImGui::PopStyleColor();
            };
            for(const DependencySpec& dependency : m.dependencies) spec(dependency, false);
            for(const DependencySpec& conflict : m.conflicts) spec(conflict, true);
            for(const ProvidedService& service : m.provides)
                ImGui::TextDisabled("provides %s %s", service.service.c_str(), service.version.ToString().c_str());
        }

        ImGui::SeparatorText("Runtime");
        if(BeginProperties("##runtimeProps")){
            char text[96];
            Property("Load order", std::to_string(r->owner) + (r->required ? " (required by the project)" : ""));
            std::snprintf(text, sizeof(text), "%.2f ms systems, %.2f ms frame", r->systemsMsAverage, r->frameMsAverage);
            Property(r->overBudget ? "Cost (over)" : "Cost", text);
            if(r->memoryMB > 0.0){
                std::snprintf(text, sizeof(text), "%.1f MB%s", r->memoryMB, r->overMemoryBudget ? " (over budget)" : "");
                Property("Memory", text);
            }
            if(r->errorCount) Property("Errors", std::to_string(r->errorCount));
            if(r->reloadCount) Property("Reloads", std::to_string(r->reloadCount));
            Property("Simulation", m.affectsSimulation ? "changes the simulation" : "does not change the simulation");
            if(!r->loadedFrom.empty()) Property("Loaded from", r->loadedFrom);
            ImGui::EndTable();
        }
        if(!m.rootDir.empty() && ImGui::Button(ICON_LC_FOLDER_OPEN " Open folder"))
            AssetOperations::RevealInFileExplorer(m.rootDir, false);

        ImGui::Spacing();
        if(ImGui::CollapsingHeader("Registrations and full report")){
            const std::string report = manager.DescribePlugin(id);
            if(ImGui::SmallButton(ICON_LC_COPY " Copy report"))
                ImGui::SetClipboardText(report.c_str());
            ImGui::TextUnformatted(report.c_str());
        }
    }

    void PluginsPanel::DrawRejectionDetails(const Entry& entry)
    {
        const auto& rejections = PluginManager::Get().Rejections();
        if(entry.rejection >= static_cast<int>(rejections.size()))
            return;
        const Rejection& rej = rejections[entry.rejection];

        ImGui::SeparatorText("Why it is not loaded");
        Wrapped(rej.kind == Rejection::Kind::Disabled ? kGrey : kYellow, rej.reason);

        if(rej.publicKey.empty())
            return;

        ImGui::SeparatorText("Trust");
        if(BeginProperties("##rejectedProps")){
            Property("Publisher", rej.publisher);
            PropertyLabel("Key");
            CopyableKey(rej.publicKey);
            ImGui::EndTable();
        }
        if(IsTrustedNow(rej.publisher, rej.publicKey))
            Wrapped(kGreen, "Publisher trusted. Restart to load the plugin.");
        else if(ImGui::Button(ICON_LC_SHIELD_CHECK " Trust publisher..."))
            AskTrust(rej.publisher, rej.publicKey);
    }

    void PluginsPanel::DrawTrustTab()
    {
        PluginManager& manager = PluginManager::Get();
        const auto& publishers = manager.Trust().Publishers();
        const auto& files = manager.Config().trustFiles;

        if(files.empty())
            Wrapped(kYellow, "No trust file : changes last until the application closes.");
        else
            ImGui::TextDisabled("Saved in %s. Changes apply after a restart.", files.front().c_str());

        if(publishers.empty())
            ImGui::TextDisabled("No trusted publisher yet.");
        else if(ImGui::BeginTable("##publishers", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable)){
            ImGui::TableSetupColumn("Publisher", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthStretch, 1.6f);
            ImGui::TableSetupColumn("Plugins", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 5.0f);
            ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 3.0f);
            ImGui::TableHeadersRow();
            for(const auto& [name, key] : publishers){
                ImGui::PushID(name.c_str());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(name.c_str());
                ImGui::TableNextColumn();
                CopyableKey(key);
                ImGui::TableNextColumn();
                size_t count = 0;
                for(const auto& record : manager.Plugins())
                    if(record->signature.publisher == name && Lower(record->signature.publicKey) == Lower(key))
                        count++;
                ImGui::Text("%zu", count);
                ImGui::TableNextColumn();
                if(ImGui::SmallButton(ICON_LC_TRASH_2))
                    AskUntrust(name);
                if(ImGui::IsItemHovered())
                    ImGui::SetTooltip("Stop trusting this publisher");
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        ImGui::SeparatorText("Add a publisher");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##publisher", "publisher name", m_NewPublisher, sizeof(m_NewPublisher));
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##key", "public key, 64 hexadecimal digits", m_NewKey, sizeof(m_NewKey), ImGuiInputTextFlags_CharsHexadecimal);
        ImGui::BeginDisabled(m_NewPublisher[0] == '\0' || std::string(m_NewKey).size() != 64);
        if(ImGui::Button(ICON_LC_SHIELD_CHECK " Trust..."))
            AskTrust(m_NewPublisher, m_NewKey);
        ImGui::EndDisabled();
    }

    int PluginsPanel::CountProblems() const
    {
        PluginManager& manager = PluginManager::Get();
        const auto& rejections = manager.Rejections();
        size_t count = std::count_if(rejections.begin(), rejections.end(), IsProblem);
        for(const auto& record : manager.Plugins())
            if(record->state == PluginState::Failed)
                count++;
        count += manager.LockfileProblems().size();
        count += manager.Content().FindConflicts().size();
        return static_cast<int>(count);
    }

    void PluginsPanel::DrawProblemsTab()
    {
        PluginManager& manager = PluginManager::Get();
        if(CountProblems() == 0){
            ImGui::TextColored(kGreen, ICON_LC_CIRCLE_CHECK " No problem.");
            return;
        }

        if(ImGui::BeginChild("##problems")){
            auto link = [this](const std::string& text, const ImVec4& color, const std::string& key){
                ImGui::PushStyleColor(ImGuiCol_Text, color);
                ImGui::PushID(key.c_str());
                ImGui::Bullet();
                ImGui::TextWrapped("%s", text.c_str());
                if(ImGui::IsItemHovered())
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                if(ImGui::IsItemClicked())
                    Select(key);
                ImGui::PopID();
                ImGui::PopStyleColor();
            };

            for(const auto& record : manager.Plugins())
                if(record->state == PluginState::Failed)
                    link(record->manifest.id + " failed : " + record->error, kRed, record->manifest.id);

            const auto& rejections = manager.Rejections();
            for(size_t i = 0; i < rejections.size(); i++){
                const Rejection& rej = rejections[i];
                if(IsProblem(rej))
                    link(rej.id + " " + rej.version + " not loaded : " + rej.reason, kYellow, "rejected:" + std::to_string(i) + ":" + rej.id);
            }
            for(const std::string& line : manager.LockfileProblems())
                Wrapped(kYellow, "plugins.lock : " + line);
            for(const ContentConflict& c : manager.Content().FindConflicts())
                Wrapped(kYellow, c.logicalPath + " : " + c.keptFrom + " is used, " + c.rejectedFrom + " is ignored (no content.overrides)");
        }
        ImGui::EndChild();
    }

    void PluginsPanel::SetEnabled(const std::string& id, bool enabled)
    {
        PluginManager& manager = PluginManager::Get();
        const std::string target = id;
        std::string error;
        const bool done = enabled ? manager.Enable(target, &error) : manager.Disable(target, true, &error);
        Report(!done, done ? target + (enabled ? " enabled" : " disabled") : error);
    }

    void PluginsPanel::Reload(const std::string& id)
    {
        const std::string target = id;
        std::string error;
        const bool done = PluginManager::Get().Reload(target, &error);
        Report(!done, done ? target + " reloaded" : error);
    }

    void PluginsPanel::AskUninstall(const std::string& id)
    {
        Popups::Show(Popups::PopupType::Warning, "Uninstall plugin",
            "Delete the files of " + id + " from the project ?",
            {
                { "Uninstall", [this, id]{
                    auto removed = PluginInstaller::Uninstall(PluginManager::Get().InstallDirectory(), id);
                    Report(!removed, removed ? id + " removed : restart to apply" : removed.GetError().message);
                } },
                { "Cancel", nullptr }
            });
    }

    void PluginsPanel::AskTrust(const std::string& publisher, const std::string& key)
    {
        const auto& publishers = PluginManager::Get().Trust().Publishers();
        const auto it = publishers.find(publisher);
        const std::string replaces = it != publishers.end() && Lower(it->second) != Lower(key)
            ? "\n\nThis replaces the different key already trusted under this name." : "";

        Popups::Show(Popups::PopupType::Warning, "Trust publisher",
            "Trust " + publisher + " ?\n\n" + key + "\n\nPlugins signed with this key will be able to run code on this machine." + replaces,
            {
                { "Trust", [this, publisher, key]{
                    auto done = PluginManager::Get().TrustPublisher(publisher, key);
                    Report(!done, done ? publisher + " is trusted : restart to apply" : done.GetError().message);
                    if(done){
                        m_NewPublisher[0] = '\0';
                        m_NewKey[0] = '\0';
                    }
                } },
                { "Cancel", nullptr }
            });
    }

    void PluginsPanel::AskUntrust(const std::string& publisher)
    {
        Popups::Show(Popups::PopupType::Warning, "Stop trusting publisher",
            "Remove " + publisher + " from the trusted publishers ?\nIts signed plugins can be refused at the next start.",
            {
                { "Remove", [this, publisher]{
                    auto done = PluginManager::Get().UntrustPublisher(publisher);
                    Report(!done, done ? publisher + " is no longer trusted : restart to apply" : done.GetError().message);
                } },
                { "Cancel", nullptr }
            });
    }

    void PluginsPanel::Report(bool isError, const std::string& message)
    {
        m_LastMessageIsError = isError;
        m_LastMessage = message;
    }

    void PluginsPanel::Select(const std::string& key)
    {
        ResetFilters();
        m_Selected = key;
        m_ShowPluginsTab = true;
    }

    void PluginsPanel::ResetFilters()
    {
        m_Search[0] = '\0';
        m_HiddenStatus = 0;
        m_HiddenTrust = 0;
        m_HiddenKinds.clear();
        m_ShowBuiltIn = true;
    }

    bool PluginsPanel::HasFilters() const
    {
        return m_Search[0] != '\0' || m_HiddenStatus || m_HiddenTrust || !m_HiddenKinds.empty() || !m_ShowBuiltIn;
    }

    void PluginsPanel::OpenImportDialog(bool bundle, bool folder)
    {
        namespace Dialogs = Engine::Core::Platform::Dialogs;

        {
            std::lock_guard<std::mutex> lock(m_Imports->mutex);
            if(m_Imports->pending)
                return;
        }

        Dialogs::FileDialogDesc desc;
        desc.title = folder ? "Import a plugin bundle folder" : bundle ? "Import a plugin bundle" : "Import a plugin";
        desc.parentWindow = Engine::Core::GetEngine().GetWindow()->GetNativeHandle();
        {
            std::lock_guard<std::mutex> lock(m_Imports->mutex);
            desc.defaultPath = m_Imports->lastFolder;
        }
        if(!folder){
            if(bundle)
                desc.filters.push_back({ "Plugin bundles", "zip" });
            else
                desc.filters.push_back({ "Plugin archives", "shardplugin" });
            desc.filters.push_back({ "All files", "*" });
        }

        auto callback = [queue = m_Imports, bundle](const std::vector<std::string>& paths)
        {
            if(paths.empty())
                return;
            std::lock_guard<std::mutex> lock(queue->mutex);
            queue->lastFolder = std::filesystem::u8path(paths[0]).parent_path().u8string();
            queue->paths = paths;
            queue->bundle = bundle;
            queue->pending = true;
        };

        if(folder)
            Dialogs::ShowOpenFolderDialog(desc, callback);
        else
            Dialogs::ShowOpenFileDialog(desc, callback);
    }

    void PluginsPanel::ProcessImports()
    {
        std::vector<std::string> paths;
        bool bundle = false;
        {
            std::lock_guard<std::mutex> lock(m_Imports->mutex);
            if(!m_Imports->pending)
                return;
            paths.swap(m_Imports->paths);
            bundle = m_Imports->bundle;
            m_Imports->pending = false;
        }

        PluginManager& manager = PluginManager::Get();
        const std::string& path = paths.front();
        if(bundle){
            std::vector<std::string> only;
            std::istringstream ids(m_InstallOnly);
            for(std::string id; ids >> id;) only.push_back(id);
            auto installed = manager.InstallBundle(path, only);
            m_LastMessageIsError = !installed;
            m_LastMessage = installed ? "Installed " + std::to_string(installed.Value().size()) + " plugins : restart to load them" : installed.GetError().message;
        }
        else{
            auto installed = manager.InstallArchive(path);
            m_LastMessageIsError = !installed;
            m_LastMessage = installed ? "Installed " + installed.Value().id + " " + installed.Value().version + " : restart to load it" : installed.GetError().message;
        }
    }
}
