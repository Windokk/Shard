#include "engine/core/text/fuzzy_match.hpp"
#include "apps/editor/debug/collision_debug_state.hpp"
#include "properties_panel.hpp"
#include "apps/editor/gui/plugin_ui.hpp"
#include "engine/plugins/plugin.hpp"
#include "imgui/imgui_internal.h"

#include "engine/assets/reflection/reflection_fields.hpp"
#include "engine/world/engine.hpp"
#include "engine/world/world.hpp"
#include "engine/world/world_manager.hpp"

#include "apps/editor/gui/main_window.hpp"
#include "apps/editor/gui/dragdrop/asset_drag_drop.hpp"
#include "apps/editor/gui/IconsLucide.h"
#include "apps/editor/gui/tag_widgets.hpp"
#include "apps/editor/gui/actor_picker.hpp"
#include "apps/editor/gui/asset_path_field.hpp"
#include "apps/editor/commands/command_stack.hpp"

#include <glm/glm.hpp>
#include <cmath>
#include <type_traits>
#include <unordered_map>
#include <algorithm>
#include <vector>
#include <functional>
#include <tuple>
#include <string>
#include <optional>

#include "engine/audio/audio_source.hpp"
#include "engine/audio/audio_listener.hpp"
#include "engine/audio/reverb_zone.hpp"
#include "engine/world/components/transform.hpp"
#include "engine/renderer/components/camera.hpp"
#include "engine/renderer/components/model_component.hpp"
#include "engine/renderer/components/light_component.hpp"
#include "engine/renderer/components/probe_volume.hpp"
#include "engine/renderer/features/gi/gi_baker.hpp"
#include "engine/renderer/components/reflection_probe.hpp"
#include "engine/physics/constraints/physics_constraint.hpp"
#include "engine/physics/physics_body.hpp"
#include "engine/physics/gravity_field.hpp"
#include "engine/world/components/registry/component_registry.hpp"
#include "engine/renderer/frontend/renderer.hpp"
#include "engine/renderer/features/lighting/probe_manager.hpp"
#include "apps/editor/gui/ui_scale.hpp"

using namespace Shard::Engine::Objects;
using namespace Shard::Engine::Objects::Components;

namespace Shard::Editor::GUI{

    static void MarkWorldDirty()
    {
        if (auto* world = Engine::Core::GetEngine().GetWorldManager()->GetWorldAt(0))
            world->SetDirty(true);
    }

    template<typename T>
    bool InputVector4(const char* label, T v[4], float speed = 0.1f, float min = 0.0f, float max = 0.0f)
    {
        bool changed = false;

        ImGui::PushID(label);

        float lineHeight = ImGui::GetFrameHeight();
        ImVec2 fieldSize = ImVec2(ImGui::GetContentRegionAvail().x / 4.0f - Px(4.0f), 0);

        const ImU32 colors[4] = {
            IM_COL32(220, 50, 50, 255),
            IM_COL32(50, 200, 70, 255),
            IM_COL32(80, 120, 255, 255),
            IM_COL32(220, 180, 60, 255)
        };

        for (int i = 0; i < 4; i++)
        {
            ImGui::PushID(i);

            ImVec2 cursorPos = ImGui::GetCursorScreenPos();

            ImGui::GetWindowDrawList()->AddRectFilled(
                cursorPos,
                ImVec2(cursorPos.x + Px(3.0f), cursorPos.y + lineHeight),
                colors[i]
            );

            ImGui::SetCursorScreenPos(ImVec2(cursorPos.x + Px(4.0f), cursorPos.y));

            ImGui::PushItemWidth(fieldSize.x - Px(4.0f));

            if constexpr (std::is_same_v<T, int>) {
                changed |= ImGui::DragInt("##v", &v[i], speed, (int)min, (int)max);
            } else if constexpr (std::is_same_v<T, unsigned int>) {
                int temp = static_cast<int>(v[i]);
                if (ImGui::DragInt("##v", &temp, speed, 0, (int)max)) {
                    v[i] = static_cast<unsigned int>(temp);
                    changed = true;
                }
            } else if constexpr (std::is_floating_point_v<T>) {
                changed |= ImGui::DragFloat("##v", &v[i], speed, min, max);
            }

            ImGui::PopItemWidth();

            if (i < 3)
                ImGui::SameLine();

            ImGui::PopID();
        }

        ImGui::PopID();

        return changed;
    }

    template<typename T>
    bool InputVector3(const char* label, T v[3], float speed = 0.1f, float min = 0.0f, float max = 0.0f)
    {
        bool changed = false;

        ImGui::PushID(label);

        float lineHeight = ImGui::GetFrameHeight();
        ImVec2 fieldSize = ImVec2(ImGui::GetContentRegionAvail().x / 3.0f - Px(4.0f), 0);

        const ImU32 colors[3] = {
            IM_COL32(220, 50, 50, 255),
            IM_COL32(50, 200, 70, 255),
            IM_COL32(80, 120, 255, 255)
        };

        for (int i = 0; i < 3; i++)
        {
            ImGui::PushID(i);

            ImVec2 cursorPos = ImGui::GetCursorScreenPos();

            ImGui::GetWindowDrawList()->AddRectFilled(
                cursorPos,
                ImVec2(cursorPos.x + Px(3.0f), cursorPos.y + lineHeight),
                colors[i]
            );

            ImGui::SetCursorScreenPos(ImVec2(cursorPos.x + Px(4.0f), cursorPos.y));

            ImGui::PushItemWidth(fieldSize.x - Px(4.0f));
            
            if constexpr (std::is_same_v<T, int>) {
                changed |= ImGui::DragInt("##v", &v[i], speed, (int)min, (int)max);
            } else if constexpr (std::is_same_v<T, unsigned int>) {
                int temp = static_cast<int>(v[i]);
                if (ImGui::DragInt("##v", &temp, speed, 0, (int)max)) {
                    v[i] = static_cast<unsigned int>(temp);
                    changed = true;
                }
            } else if constexpr (std::is_floating_point_v<T>) {
                changed |= ImGui::DragFloat("##v", &v[i], speed, min, max);
            }
            
            ImGui::PopItemWidth();

            if (i < 2)
                ImGui::SameLine();

            ImGui::PopID();
        }

        ImGui::PopID();

        return changed;
    }

    template<typename T>
    bool InputVector2(const char* label, T v[2], float speed = 0.1f, float min = -FLT_MAX, float max = FLT_MAX)
    {
        bool changed = false;
        ImGui::PushID(label);

        float lineHeight = ImGui::GetFrameHeight();
        ImVec2 fieldSize = ImVec2(ImGui::GetContentRegionAvail().x / 2.0f - Px(4.0f), 0);

        const ImU32 colors[2] = {
            IM_COL32(220, 50, 50, 255),
            IM_COL32(50, 200, 70, 255),
        };

        for (int i = 0; i < 2; i++)
        {
            ImGui::PushID(i);
            ImVec2 cursorPos = ImGui::GetCursorScreenPos();

            ImGui::GetWindowDrawList()->AddRectFilled(
                cursorPos,
                ImVec2(cursorPos.x + Px(3.0f), cursorPos.y + lineHeight),
                colors[i]
            );

            ImGui::SetCursorScreenPos(ImVec2(cursorPos.x + Px(4.0f), cursorPos.y));
            ImGui::PushItemWidth(fieldSize.x - Px(4.0f));

            if constexpr (std::is_same_v<T, int>) {
                changed |= ImGui::DragInt("##v", &v[i], speed, (int)min, (int)max);
            } else if constexpr (std::is_same_v<T, unsigned int>) {
                int temp = static_cast<int>(v[i]);
                if (ImGui::DragInt("##v", &temp, speed, 0, (int)max)) {
                    v[i] = static_cast<unsigned int>(temp);
                    changed = true;
                }
            } else if constexpr (std::is_floating_point_v<T>) {
                changed |= ImGui::DragFloat("##v", &v[i], speed, min, max);
            }

            ImGui::PopItemWidth();
            if (i < 1) ImGui::SameLine();
            ImGui::PopID();
        }

        ImGui::PopID();
        return changed;
    }

    template<typename MatType>
    bool InputMatrix(const char* label, MatType& m, float speed = 0.1f)
    {
        constexpr int C = MatType::length();
        constexpr int R = MatType::col_type::length();

        static const ImU32 axisColors[4] =
        {
            IM_COL32(220, 50, 50, 255),
            IM_COL32(80, 200, 80, 255),
            IM_COL32(80, 120, 220, 255),
            IM_COL32(220, 180, 60, 255)
        };

        bool changed = false;

        ImGui::PushID(label);

        float cellWidth = ImGui::GetContentRegionAvail().x / C;
        float lineHeight = ImGui::GetFrameHeight();

        ImVec2 pos = ImGui::GetCursorScreenPos();

        for (int r = 0; r < R; r++)
        {
            for (int c = 0; c < C; c++)
            {
                ImGui::PushID(r * C + c);

                ImGui::SetCursorScreenPos(ImVec2(pos.x + Px(8.0f) + cellWidth * c, pos.y + Px(4) + lineHeight * r));

                ImGui::GetWindowDrawList()->AddRectFilled(
                    ImGui::GetCursorScreenPos(),
                    ImVec2(ImGui::GetCursorScreenPos().x - Px(3.0f), ImGui::GetCursorScreenPos().y + lineHeight),
                    axisColors[r]
                );

                ImGui::PushItemWidth(cellWidth - Px(6.0f));

                float v = m[c][r];

                if (ImGui::DragFloat("##cell", &v, speed))
                {
                    m[c][r] = v;
                    changed = true;
                }

                ImGui::PopItemWidth();

                if (c < C - 1)
                    ImGui::SameLine();

                ImGui::PopID();
            }
        }

        ImGui::PopID();

        return changed;
    }

    bool DrawQuatEuler(const char* label, glm::quat& rot, float min = 0.0f, float max = 0.0f)
    {
        static std::unordered_map<void*, glm::vec3> cachedEuler;
        glm::vec3& vec = cachedEuler[&rot];

        glm::quat cachedQuat = glm::quat(glm::radians(vec));
        if (glm::abs(glm::dot(cachedQuat, rot)) < 0.9999f)
            vec = glm::degrees(glm::eulerAngles(rot));

        if (InputVector3<float>(label, &vec.x, 0.1f, min, max))
        {
            rot = glm::quat(glm::radians(vec));
            return true;
        }

        return false;
    }

    static bool HasExtension(const std::string& name, const char* extension)
    {
        const size_t length = std::strlen(extension);
        if (name.size() < length)
            return false;
        for (size_t i = 0; i < length; ++i)
            if (std::tolower(static_cast<unsigned char>(name[name.size() - length + i])) != std::tolower(static_cast<unsigned char>(extension[i])))
                return false;
        return true;
    }

    static bool MatchesAssetFilter(const std::string& name, const char* filter)
    {
        const std::string list = filter;
        size_t begin = 0;
        while (begin <= list.size())
        {
            size_t end = list.find(';', begin);
            if (end == std::string::npos)
                end = list.size();
            const std::string extension = list.substr(begin, end - begin);
            if (!extension.empty() && HasExtension(name, extension.c_str()))
                return true;
            begin = end + 1;
        }
        return false;
    }

    static bool DropAssetsOnText(std::string& value, const FieldInfo* field)
    {
        if (!ImGui::BeginDragDropTarget())
            return false;

        std::vector<std::string> matching;
        for (std::string& name : DragDrop::PeekAssetDragDropPayload())
            if (name.find(';') == std::string::npos && MatchesAssetFilter(name, field->assetFilter))
                matching.push_back(std::move(name));

        bool changed = false;
        if (!matching.empty() && !DragDrop::AcceptAssetDragDropPayload().empty())
        {
            if (field->flags & AssetList)
            {
                const std::string current = ";" + value + ";";
                for (const std::string& name : matching)
                {
                    if (current.find(";" + name + ";") != std::string::npos)
                        continue;
                    if (!value.empty())
                        value += ';';
                    value += name;
                    changed = true;
                }
            }
            else if (value != matching[0])
            {
                value = matching[0];
                changed = true;
            }
        }
        ImGui::EndDragDropTarget();
        return changed;
    }

    // The button after a text field that takes project assets (the field's assetFilter) : opens a searchable list of the matching ones.
    // Picking sets the text, or appends to it when the field holds a list. Returns true when the text changed.
    static bool PickAssetForString(const std::string& id, std::string& value, const FieldInfo* field)
    {
        auto* manager = Engine::Core::GetEngine().GetAssetIDManager();
        if (!manager)
            return false;

        const bool isList = (field->flags & AssetList) != 0;
        bool changed = false;

        ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
        const float buttonSize = ImGui::GetFrameHeight();
        if (ImGui::Button((std::string(ICON_LC_FOLDER_SEARCH) + id + "Pick").c_str(), ImVec2(buttonSize, buttonSize)))
            ImGui::OpenPopup("##StringAssetPicker");
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("Pick an asset (%s)", field->assetFilter);

        ImGui::SetNextWindowSizeConstraints(Px(280.0f, 120.0f), ImVec2(FLT_MAX, Px(420.0f)));
        if (!ImGui::BeginPopup("##StringAssetPicker"))
            return false;

        static char filter[128] = "";
        // Ranked list, rebuilt when the popup opens or the search text changes (the same cache as the asset slots).
        static std::string builtFor;
        static std::vector<std::string> candidates;
        const bool appearing = ImGui::IsWindowAppearing();
        if (appearing)
        {
            filter[0] = '\0';
            ImGui::SetKeyboardFocusHere();
        }

        ImGui::SetNextItemWidth(-FLT_MIN);
        const bool enterPressed = ImGui::InputTextWithHint("##PickerFilter", ICON_LC_SEARCH "  Search...", filter, sizeof(filter), ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::Separator();

        auto pick = [&](const std::string& name)
        {
            if (isList)
            {
                if ((";" + value + ";").find(";" + name + ";") == std::string::npos)
                {
                    if (!value.empty())
                        value += ';';
                    value += name;
                    changed = true;
                }
            }
            else if (value != name)
            {
                value = name;
                changed = true;
            }
        };

        if (!isList && ImGui::Selectable("None", value.empty()))
        {
            if (!value.empty())
            {
                value.clear();
                changed = true;
            }
            ImGui::CloseCurrentPopup();
        }

        if (appearing || builtFor != filter)
        {
            builtFor = filter;
            candidates.clear();

            struct Ranked { std::string name; int score; };
            std::vector<Ranked> ranked;
            for (const auto& [assetId, info] : manager->AssetIDMap)
            {
                if (!info || info->baseInfos.isDirectory || info->baseInfos.nameInProject.empty())
                    continue;
                const std::string& path = info->baseInfos.nameInProject;
                if (!MatchesAssetFilter(path, field->assetFilter))
                    continue;

                int score = 0;
                if (filter[0] != '\0')
                {
                    const size_t slash = path.find_last_of("/\\");
                    const std::string_view fileName = slash == std::string::npos ? std::string_view(path) : std::string_view(path).substr(slash + 1);
                    const Engine::Core::Text::FuzzyResult match = Engine::Core::Text::FuzzyMatchAny(filter, { fileName, std::string_view(path) }, { 100, 55 });
                    if (!match.matched)
                        continue;
                    score = match.score;
                }
                ranked.push_back({ path, score });
            }
            std::sort(ranked.begin(), ranked.end(), [](const Ranked& l, const Ranked& r)
            {
                if (l.score != r.score)
                    return l.score > r.score;
                return l.name < r.name;
            });
            for (Ranked& r : ranked)
                candidates.push_back(std::move(r.name));
        }

        if (enterPressed && filter[0] != '\0' && !candidates.empty())
        {
            pick(candidates[0]);
            ImGui::CloseCurrentPopup();
        }

        ImGui::BeginChild("##PickerList", Px(0.0f, 260.0f));
        if (candidates.empty())
            ImGui::TextDisabled("No matching asset in the project");
        ImGuiListClipper clipper;
        clipper.Begin((int)candidates.size());
        while (clipper.Step())
        {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
            {
                const bool selected = !isList && candidates[i] == value;
                if (ImGui::Selectable(candidates[i].c_str(), selected))
                {
                    pick(candidates[i]);
                    // A list stays open : several files can be added in a row.
                    if (!isList)
                        ImGui::CloseCurrentPopup();
                }
                if (selected && ImGui::IsWindowAppearing())
                    ImGui::SetScrollHereY();
            }
        }
        ImGui::EndChild();
        ImGui::EndPopup();
        return changed;
    }

    static bool DrawAssetField(const std::string& id, Filesystem::AssetID& value, AssetBrowser* browser, std::optional<Filesystem::Type> expected, const char* extensions = nullptr);

    template<class Row>
    static bool DrawMeshShapeFields(PhysicsBody& body, size_t index, Row&& row)
    {
        auto& p = body.GetShapeParams<MeshParams>(index);
        bool changed = false;
        const bool dynamic = body.motionType == JPH::EMotionType::Dynamic;
        Physics::PhysicsManager* physics = Engine::Core::GetEngine().GetPhysicsManager();

        row("Mesh");
        changed |= DrawAssetField("##MeshAsset", p.mesh, nullptr, Filesystem::Type::T_MODEL);
        if (p.mesh.GetAsInt() == 0)
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(1);
            ImGui::TextDisabled("Empty : the model of this actor");
        }

        row("Show in Viewport");
        changed |= ImGui::Checkbox("##ShowInViewport", &p.showInViewport);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Draws this collider when Show Physics Shapes is on. Above 400000 triangles only the bounding box is drawn.");

        static const char* approximationNames[] = { "Auto", "Exact", "Hull", "Hulls", "Bounds" };
        int approximation = static_cast<int>(p.approximation);
        row("Approximation");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::Combo("##Approximation", &approximation, approximationNames, IM_ARRAYSIZE(approximationNames)))
        {
            p.approximation = static_cast<Physics::MeshApproximation>(approximation);
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Auto : triangles for a static or kinematic body, convex pieces for a dynamic one.\nExact : the triangles, for bodies that physics does not move.\nHull : one convex shape around the mesh.\nHulls : several convex pieces that follow a concave mesh.\nBounds : the box around the mesh.");

        const Physics::MeshApproximation resolved = Physics::ResolveApproximation(p.approximation, dynamic);
        const bool usesHulls = resolved == Physics::MeshApproximation::Hulls;
        const bool usesConvex = usesHulls || resolved == Physics::MeshApproximation::Hull;
        const bool usesTriangles = resolved == Physics::MeshApproximation::Exact;

        row("Submeshes");
        {
            char buffer[64];
            std::snprintf(buffer, sizeof(buffer), "%s", p.submeshes.c_str());
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputTextWithHint("##Submeshes", "all  (0,2 or 1-3)", buffer, sizeof(buffer)))
            {
                p.submeshes = buffer;
                changed = true;
            }
        }

        if (usesConvex)
        {
            row("Convex Radius");
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::DragFloat("##ConvexRadius", &p.convexRadius, 0.005f, 0.0f, 0.5f, "%.3f");
            row("Max Vertices");
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::DragInt("##MaxHullVertices", &p.maxHullVertices, 1.0f, 8, 256);
        }
        if (usesHulls)
        {
            row("Concavity");
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::DragFloat("##Concavity", &p.concavity, 0.005f, 0.01f, 1.0f, "%.3f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("How far a piece may stray from the mesh. Lower fits tighter and gives more pieces");
            row("Max Pieces");
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::DragInt("##MaxHulls", &p.maxHulls, 0.2f, 1, 64);
        }
        if (usesTriangles)
        {
            row("Edge Angle");
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::DragFloat("##EdgeAngle", &p.edgeAngle, 0.1f, 0.0f, 90.0f, "%.1f deg");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Edges flatter than this are treated as smooth, so a body does not catch on the seams of a floor");
        }

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(1);
        if (p.approximation == Physics::MeshApproximation::Exact && dynamic)
            ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.3f, 1.0f), "Exact does not work on a dynamic body : a hull is used");
        else
            ImGui::TextDisabled("Uses : %s", Physics::ApproximationName(resolved));

        if (physics && usesHulls && physics->MeshColliders().PendingJobs() > 0)
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(1);
            ImGui::TextColored(ImVec4(0.55f, 0.75f, 0.95f, 1.0f), "Building the convex pieces, a hull stands in");
        }

        if (physics)
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(1);
            if (ImGui::Button("Rebuild collider"))
            {
                Physics::MeshColliderSettings settings;
                if (body.GetMeshSettings(index, settings))
                    physics->MeshColliders().Invalidate(settings.mesh);
                changed = true;
            }
        }
        return changed;
    }

    void DrawPhysicsBodyShapes(std::shared_ptr<Component> comp)
    {
        auto body = std::dynamic_pointer_cast<PhysicsBody>(comp);
        if (!body)
            return;

        ImGui::Separator();
        {
            auto& debug = Debug::CollisionDebugState::Get();
            const bool active = body->parent && debug.highlight.lock() == body->parent;
            if (active)
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::Button(ICON_LC_SCAN_EYE " Highlight collisions"))
            {
                if (active)
                    debug.highlight.reset();
                else
                    debug.highlight = body->parent;
            }
            if (active)
                ImGui::PopStyleColor();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Colors every collider by what this one does with it : red blocks, blue overlaps, dark ignores");
        }
        ImGui::Separator();
        ImGui::Text("Shapes");

        static const char* shapeTypeNames[] = { "Sphere", "Box", "Capsule", "Cylinder", "Mesh" };

        size_t indexToRemove = static_cast<size_t>(-1);

        for (size_t i = 0; i < body->GetShapeCount(); i++)
        {
            ImGui::PushID((int)i);

            bool removable = body->GetShapeCount() > 1;
            float removeButtonWidth = ImGui::GetFrameHeight();
            float rightAlignX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - removeButtonWidth;

            if (removable)
                ImGui::SetNextItemAllowOverlap();

            std::string label = "Shape " + std::to_string(i);
            bool open = ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_DefaultOpen);

            if (removable)
            {
                ImGui::SameLine();
                ImGui::SetCursorPosX(rightAlignX);

                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, removeButtonWidth * 0.5f);
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.85f, 0.27f, 0.27f, 0.45f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.85f, 0.27f, 0.27f, 0.70f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.45f, 0.45f, 1.0f));

                if (ImGui::Button((std::string(ICON_LC_X) + "##RemoveShape").c_str(), ImVec2(removeButtonWidth, removeButtonWidth)))
                    indexToRemove = i;

                ImGui::PopStyleColor(4);
                ImGui::PopStyleVar();

                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Remove Shape");
            }

            if (open)
            {
                bool paramsChanged = false;

                if (ImGui::BeginTable("##ShapeTable", 2, ImGuiTableFlags_SizingStretchProp))
                {
                    ImGui::TableSetupColumn("##Property", ImGuiTableColumnFlags_WidthStretch, 90.0f);
                    ImGui::TableSetupColumn("##Value", ImGuiTableColumnFlags_WidthStretch, 90.0f);

                    auto row = [](const char* label)
                    {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        ImGui::AlignTextToFramePadding();
                        ImGui::Text(label);
                        ImGui::TableSetColumnIndex(1);
                    };

                    int currentType = static_cast<int>(body->GetShapeType(i));

                    row("Type");
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    if (ImGui::Combo("##ShapeType", &currentType, shapeTypeNames, IM_ARRAYSIZE(shapeTypeNames)))
                    {
                        body->SetShapeType(i, static_cast<Physics::PhysicsShape>(currentType));
                        MarkWorldDirty();
                    }

                    switch (body->GetShapeType(i))
                    {
                        case Physics::PhysicsShape::SPHERE:
                        {
                            auto& p = body->GetShapeParams<SphereParams>(i);
                            row("Radius");
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            paramsChanged |= ImGui::DragFloat("##Radius", &p.radius, 0.05f, 0.001f, FLT_MAX);
                            break;
                        }
                        case Physics::PhysicsShape::BOX:
                        {
                            auto& p = body->GetShapeParams<BoxParams>(i);
                            row("Half Extent");
                            paramsChanged |= InputVector3<float>("HalfExtent", &p.halfExtent.x, 0.05f);
                            break;
                        }
                        case Physics::PhysicsShape::CAPSULE:
                        {
                            auto& p = body->GetShapeParams<CapsuleParams>(i);
                            row("Radius");
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            paramsChanged |= ImGui::DragFloat("##Radius", &p.radius, 0.05f, 0.001f, FLT_MAX);
                            row("Half Height");
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            paramsChanged |= ImGui::DragFloat("##HalfHeight", &p.halfHeight, 0.05f, 0.001f, FLT_MAX);
                            break;
                        }
                        case Physics::PhysicsShape::CYLINDER:
                        {
                            auto& p = body->GetShapeParams<CylinderParams>(i);
                            row("Radius");
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            paramsChanged |= ImGui::DragFloat("##Radius", &p.radius, 0.05f, 0.001f, FLT_MAX);
                            row("Half Height");
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            paramsChanged |= ImGui::DragFloat("##HalfHeight", &p.halfHeight, 0.05f, 0.001f, FLT_MAX);
                            break;
                        }
                        case Physics::PhysicsShape::MESH:
                        {
                            paramsChanged |= DrawMeshShapeFields(*body, i, row);
                            break;
                        }
                    }

                    row("Offset");
                    paramsChanged |= InputVector3<float>("Offset", &body->GetShapeOffset(i).x, 0.05f);

                    row("Rotation");
                    paramsChanged |= DrawQuatEuler("Rotation", body->GetShapeRotation(i));

                    ImGui::EndTable();
                }

                if (paramsChanged)
                {
                    body->MarkShapesDirty();
                    MarkWorldDirty();
                }

                ImGui::TreePop();
            }

            ImGui::PopID();
        }

        if (indexToRemove != static_cast<size_t>(-1))
        {
            body->RemoveShape(indexToRemove);
            MarkWorldDirty();
        }

        if (ImGui::Button("Add Shape"))
        {
            body->AddShape();
            MarkWorldDirty();
        }
    }

    void DrawProbeVolumeBake(std::shared_ptr<Component> comp)
    {
        auto volume = std::dynamic_pointer_cast<ProbeVolume>(comp);
        if (!volume)
            return;

        Engine::Rendering::IGIBaker* probeBaker = Engine::Core::GetEngine().GetRenderer()->GetGIBaker(Engine::Rendering::GIBakeKind::Probes);
        if (!probeBaker)
            return;

        const Engine::Rendering::GIBakeStatus bakeStatus = probeBaker->GetStatus();

        ImGui::Separator();
        ImGui::Text("Baked GI");

        const bool baking = bakeStatus.baking;
        const bool bakingThis = bakeStatus.baking && bakeStatus.bakingKey == volume->GetRenderKey();
        const bool baked = probeBaker->IsBaked(volume->GetRenderKey());
        const bool hasFile = !volume->bakedData.empty();

        if (bakingThis)
        {
            ImGui::TextDisabled("Baking - %s (%d%%)", bakeStatus.phase, (int)std::lround(bakeStatus.progress * 100.0f));
        }
        else if (baked)
        {
            ImGui::TextDisabled("Baked : %s", volume->bakedData.c_str());
            ImGui::TextDisabled("Static - re-bake to pick up lighting or geometry changes.");
        }
        else if (hasFile)
        {
            ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.30f, 1.0f), "%s is out of date - running live.", volume->bakedData.c_str());
        }
        else
        {
            ImGui::TextDisabled("Live (not baked) - traced every frame.");
        }

        // Only an active volume in the loaded world can be baked (needs its GPU grid), one bake at a time.
        ImGui::BeginDisabled(baking || !volume->Active());
        if (ImGui::Button((std::string(baked || hasFile ? "Re-bake" : "Bake") + "##ProbeVolumeBake").c_str()))
            volume->Bake();
        ImGui::EndDisabled();

        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Traces this volume to convergence and saves the result next to the world,\nso it loads instantly instead of being recomputed on every world load.");

        if (hasFile)
        {
            ImGui::SameLine();

            ImGui::BeginDisabled(baking);
            if (ImGui::Button("Delete Bake##ProbeVolumeBake"))
            {
                volume->ClearBake();
                MarkWorldDirty();
            }
            ImGui::EndDisabled();

            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Deletes the baked file and puts this volume back on live, real-time updates.");
        }
    }

    void DrawReflectionProbeBake(std::shared_ptr<Component> comp)
    {
        auto probe = std::dynamic_pointer_cast<ReflectionProbe>(comp);
        if (!probe)
            return;

        ImGui::Separator();
        ImGui::Text("Baked reflection");

        const float progress = probe->GetBakeProgress();
        const bool bakingThis = progress >= 0.0f;
        const bool hasFile = !probe->bakedData.empty();

        if (bakingThis)
        {
            ImGui::ProgressBar(progress, ImVec2(-FLT_MIN, 0.0f));
        }
        else if (hasFile)
        {
            ImGui::TextDisabled("Baked : %s", probe->bakedData.c_str());
            ImGui::TextDisabled("Static - re-bake to pick up lighting or geometry changes.");
        }
        else
        {
            ImGui::TextDisabled("Not baked - this probe reflects nothing yet.");
        }

        ImGui::BeginDisabled(bakingThis || !probe->Active());
        if (ImGui::Button((std::string(hasFile ? "Re-bake" : "Bake") + "##ReflectionProbeBake").c_str()))
            probe->Bake();
        ImGui::EndDisabled();

        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Path traces the whole sphere around this actor and saves it in the project's reflection_probes folder.\nThe surfaces inside the box reflect that picture.");

        if (bakingThis)
        {
            ImGui::SameLine();
            if (ImGui::Button("Cancel##ReflectionProbeBake"))
                probe->CancelBake();
        }
        else if (hasFile)
        {
            ImGui::SameLine();
            if (ImGui::Button("Delete Bake##ReflectionProbeBake"))
            {
                probe->ClearBake();
                MarkWorldDirty();
            }

            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Deletes the baked file : the probe reflects nothing again.");
        }
    }

    void PropertiesPanel::Draw(std::shared_ptr<Actor> actor, int selectionCount)
    {
        ImGui::Begin("Properties");

        drawnActor = actor;

        if(actor){

            if(selectionCount > 1)
                ImGui::TextDisabled("%d actors selected - editing \"%s\" (the last one selected)", selectionCount, actor->GetName().c_str());

            DrawActorInfo(actor);

            std::shared_ptr<Component> componentToRemove = nullptr;

            for (int i = 0; i < static_cast<int>(actor->GetComponents().size()); i++)
            {
                // Keyed by the component, not its place : its open / closed state follows it when the list is reordered
                ImGui::PushID(actor->GetComponents()[i].get());
                if (DrawComponent(actor->GetComponents()[i]))
                    componentToRemove = actor->GetComponents()[i];
                if (const ClassDescriptor* described = actor->GetComponents()[i]->GetDescriptor())
                    DrawPluginInspectors(described->name, actor);
                ImGui::PopID();
            }
            DrawPluginInspectors("", actor);

            if (componentToRemove)
                Commands::Actions::EditActor(actor, "Remove Component", [&]{ actor->RemoveComponent(componentToRemove); });
            else if (pendingComponentMove.requested)
                Commands::Actions::MoveComponent(actor, pendingComponentMove.from, pendingComponentMove.to);
            pendingComponentMove.requested = false;

            ImGui::Separator();

            ImGuiStyle& style = ImGui::GetStyle();

            float size = ImGui::CalcTextSize("Add Component...").x + style.FramePadding.x * 2.0f;
            float avail = ImGui::GetContentRegionAvail().x;

            float off = (avail - size) * .5f;
            if (off > 0.0f)
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + off);


            if (ImGui::Button("Add Component...")) {
                ImGui::OpenPopup("AddComponentPopup");
            }

            if (ImGui::BeginPopup("AddComponentPopup")) {
                DrawAddComponentMenu(actor);
                ImGui::EndPopup();
            }

            if (ImGui::BeginPopupContextWindow("##PropertiesAddComponentContext",
                    ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
                DrawAddComponentMenu(actor);
                ImGui::EndPopup();
            }

            // Assets dropped on the empty part of the panel only mean something to plugin drop hooks (slot "properties")
            if (!ImGui::IsAnyItemHovered())
            {
                const ImVec2 windowMin = ImGui::GetWindowPos();
                const ImVec2 windowMax(windowMin.x + ImGui::GetWindowWidth(), windowMin.y + ImGui::GetWindowHeight());
                if (ImGui::BeginDragDropTargetCustom(ImRect(windowMin, windowMax), ImGui::GetID("##PropertiesDropZone")))
                {
                    std::vector<std::string> dropped = DragDrop::AcceptAssetDragDropPayload();
                    if (!dropped.empty())
                    {
                        Engine::Plugins::EditorDropEvent dropEvent;
                        dropEvent.slot = 3;
                        dropEvent.targetObject = actor->GetID().GetAsInt();
                        dropEvent.assets = std::move(dropped);
                        DispatchPluginDrop(dropEvent);
                    }
                    ImGui::EndDragDropTarget();
                }
            }
        }

        CommitPendingEdits();

        drawnActor = nullptr;

        ImGui::End();
    }

    namespace
    {
        // A root actor's position is shown and typed as an absolute double position in the world. A child's stays relative to its parent.
        bool IsAbsolutePosition(const FieldInfo* field, const std::shared_ptr<Component>& comp, const Container* container)
        {
            if (container || !field || std::string(field->name) != "position")
                return false;
            auto transform = std::dynamic_pointer_cast<Transform>(comp);
            return transform && transform->parent && !std::dynamic_pointer_cast<Engine::Objects::Actor>(transform->parent->GetParent());
        }

        struct PlacementState
        {
            uint32_t frame = 0;
            glm::vec3 position = glm::vec3(0.0f);
        };

        class PlaceCommand final : public Commands::Command
        {
        public:
            PlaceCommand(const std::shared_ptr<Transform>& t, PlacementState from, PlacementState to) : transform(t), before(from), after(to) {}

            void Undo() override { Apply(before); }
            void Redo() override { Apply(after); }
            bool IsValid() const override { return before.frame != after.frame || before.position != after.position; }
            const std::string& GetName() const override { return name; }

        private:
            void Apply(const PlacementState& state)
            {
                if (auto t = transform.lock()) {
                    t->frame = state.frame;
                    t->SetPosition(state.position);
                }
            }

            std::weak_ptr<Transform> transform;
            PlacementState before, after;
            std::string name = "position";
        };

        bool InputAbsolutePosition(const char* id, const std::shared_ptr<Transform>& transform)
        {
            static PlacementState beforeEdit;
            static bool editing = false;

            glm::dvec3 value = transform->GetWorldCoords().ToDVec3();
            bool changed = false;

            const ImU32 colors[3] = { IM_COL32(220, 50, 50, 255), IM_COL32(50, 200, 70, 255), IM_COL32(80, 120, 255, 255) };
            const float lineHeight = ImGui::GetFrameHeight();
            const float width = ImGui::GetContentRegionAvail().x / 3.0f - Px(4.0f);

            ImGui::PushID(id);
            for (int i = 0; i < 3; i++)
            {
                ImGui::PushID(i);
                const ImVec2 cursor = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddRectFilled(cursor, ImVec2(cursor.x + Px(3.0f), cursor.y + lineHeight), colors[i]);
                ImGui::SetCursorScreenPos(ImVec2(cursor.x + Px(4.0f), cursor.y));
                ImGui::SetNextItemWidth(width - Px(4.0f));

                glm::dvec3 edited = value;
                // Scientific notation only for what would not fit, 10 reads "10.000" not "1.00e+01".
                const char* format = std::abs(value[i]) >= 1.0e7 ? "%.3e" : "%.3f";
                const bool dragged = ImGui::DragScalar("##v", ImGuiDataType_Double, &edited[i], 0.1f, nullptr, nullptr, format);
                if (ImGui::IsItemActivated() && !editing) {
                    beforeEdit = { transform->frame, transform->position };
                    editing = true;
                }
                if (dragged && std::isfinite(edited[i])) {
                    value = edited;
                    transform->PlaceAt(Engine::Core::WorldPosition::FromDVec3(value));
                    changed = true;
                }
                if (ImGui::IsItemDeactivatedAfterEdit() && editing) {
                    editing = false;
                    Commands::CommandStack::Get().Record(std::make_unique<PlaceCommand>(
                        transform, beforeEdit, PlacementState{ transform->frame, transform->position }));
                }
                else if (ImGui::IsItemDeactivated())
                    editing = false;

                if (i < 2)
                    ImGui::SameLine();
                ImGui::PopID();
            }
            ImGui::PopID();
            return changed;
        }
    }

    void PropertiesPanel::DrawRecordedField(const FieldInfo* field, std::shared_ptr<Component> comp, Commands::FieldOwnerLocator locate)
    {
        void* owner = locate ? locate(*comp) : static_cast<void*>(comp.get());
        if (!owner)
            return;

        void* valuePtr = FieldRead(*field, owner);

        if (!Commands::CanRecordField(field) || IsAbsolutePosition(field, comp, nullptr))
        {
            DrawField(field, valuePtr, comp);
            return;
        }

        Commands::ValueBuffer old(field);
        old.Capture(valuePtr);

        DrawField(field, valuePtr, comp);

        if (old.EqualsValue(valuePtr))
            return;

        for (const PendingFieldEdit& edit : pendingFieldEdits)
            if (edit.component == comp && edit.field == field)
                return;

        pendingFieldEdits.push_back(PendingFieldEdit{ comp, field, std::move(locate), std::move(old) });
    }

    void PropertiesPanel::CommitPendingEdits()
    {
        if (pendingFieldEdits.empty() && !pendingActorEdit)
            return;

        auto& history = Commands::CommandStack::Get();
        if (ImGui::IsAnyItemActive() || history.IsActive())
            return;

        history.Begin("Edit Properties");

        for (PendingFieldEdit& edit : pendingFieldEdits)
            history.Add(std::make_unique<Commands::ModifyFieldCommand>(edit.component, edit.field, std::move(edit.before), std::move(edit.locate)));
        pendingFieldEdits.clear();

        if (pendingActorEdit)
            history.Add(std::move(pendingActorEdit));

        history.End();
    }

    void PropertiesPanel::DrawAddComponentMenu(std::shared_ptr<Actor> actor)
    {
        namespace C = Engine::Objects::Components;

        struct Entry { std::vector<std::string> path; std::string label, name; };
        std::vector<Entry> entries;
        for (auto& [name, factory] : GetComponentRegistry().GetAll())
        {
            const ClassDescriptor* descriptor = GetComponentRegistry().DescriptorOf(name);
            Entry entry{ {}, descriptor && !descriptor->displayName.empty() ? descriptor->displayName : name, name };
            if (descriptor) {
                size_t start = 0;
                const std::string& category = descriptor->category;
                while (start < category.size()) {
                    size_t end = category.find('/', start);
                    if (end == std::string::npos) end = category.size();
                    if (end > start) entry.path.push_back(category.substr(start, end - start));
                    start = end + 1;
                }
            }
            entries.push_back(std::move(entry));
        }
        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return std::tie(a.label, a.name) < std::tie(b.label, b.name); });

        std::function<void(const std::vector<const Entry*>&, size_t)> drawGroup = [&](const std::vector<const Entry*>& group, size_t depth)
        {
            std::vector<std::string> submenus;
            for (const Entry* entry : group)
                if (entry->path.size() > depth && std::find(submenus.begin(), submenus.end(), entry->path[depth]) == submenus.end())
                    submenus.push_back(entry->path[depth]);
            std::sort(submenus.begin(), submenus.end());
            for (const std::string& submenu : submenus)
            {
                if (!ImGui::BeginMenu(submenu.c_str())) continue;
                std::vector<const Entry*> inside;
                for (const Entry* entry : group) if (entry->path.size() > depth && entry->path[depth] == submenu) inside.push_back(entry);
                drawGroup(inside, depth + 1);
                ImGui::EndMenu();
            }
            for (const Entry* entry : group)
            {
                if (entry->path.size() != depth || !ImGui::MenuItem(entry->label.c_str())) continue;
                std::shared_ptr<Component> component = GetComponentRegistry().CreateComponentByName(entry->name);
                if (component) Commands::Actions::EditActor(actor, "Add Component", [&]{ actor->AddComponentRaw(component); });
            }
        };
        auto inCategory = [&](const std::string& root) {
            std::vector<const Entry*> group;
            for (const Entry& entry : entries) if (!entry.path.empty() && entry.path[0] == root) group.push_back(&entry);
            return group;
        };
        auto drawPlugins = [&](const std::string& root) {
            const std::vector<const Entry*> group = inCategory(root);
            if (!group.empty()) { ImGui::Separator(); drawGroup(group, 1); }
        };

        #define SHARD_ADD_ITEM(label, Type) \
            if (ImGui::MenuItem(label)) \
                Commands::Actions::EditActor(actor, "Add Component", [&]{ actor->AddComponent<C::Type>(); })

        if (ImGui::BeginMenu("Rendering")) {
            SHARD_ADD_ITEM("Model", Model);
            SHARD_ADD_ITEM("Light", Light);
            SHARD_ADD_ITEM("Camera", Camera);
            ImGui::Separator();
            SHARD_ADD_ITEM("Probe Volume", ProbeVolume);
            SHARD_ADD_ITEM("Reflection Probe", ReflectionProbe);
            drawPlugins("Rendering");
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Physics")) {
            SHARD_ADD_ITEM("Physics Body", PhysicsBody);
            if (ImGui::BeginMenu("Gravity Field")) {
                SHARD_ADD_ITEM("Uniform", UniformGravityField);
                SHARD_ADD_ITEM("Point", PointGravityField);
                SHARD_ADD_ITEM("Radial (Planet)", RadialGravityField);
                SHARD_ADD_ITEM("Volume", GravityVolume);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Constraint")) {
                SHARD_ADD_ITEM("Fixed", FixedConstraint);
                SHARD_ADD_ITEM("Point", PointConstraint);
                SHARD_ADD_ITEM("Hinge", HingeConstraint);
                SHARD_ADD_ITEM("Slider", SliderConstraint);
                SHARD_ADD_ITEM("Distance", DistanceConstraint);
                SHARD_ADD_ITEM("Cone", ConeConstraint);
                SHARD_ADD_ITEM("Swing Twist", SwingTwistConstraint);
                ImGui::EndMenu();
            }
            drawPlugins("Physics");
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Audio")) {
            SHARD_ADD_ITEM("Audio Source", AudioSource);
            SHARD_ADD_ITEM("Audio Listener", AudioListener);
            SHARD_ADD_ITEM("Reverb Zone", ReverbZone);
            drawPlugins("Audio");
            ImGui::EndMenu();
        }

        #undef SHARD_ADD_ITEM

        std::vector<const Entry*> uncategorized;
        std::vector<std::string> roots;
        for (const Entry& entry : entries)
        {
            if (entry.path.empty()) { uncategorized.push_back(&entry); continue; }
            const std::string& root = entry.path[0];
            if (root != "Rendering" && root != "Physics" && root != "Audio" && std::find(roots.begin(), roots.end(), root) == roots.end()) roots.push_back(root);
        }
        std::sort(roots.begin(), roots.end());
        for (const std::string& root : roots)
            if (ImGui::BeginMenu(root.c_str())) { drawGroup(inCategory(root), 1); ImGui::EndMenu(); }
        if (!uncategorized.empty() && ImGui::BeginMenu("Scripts")) { drawGroup(uncategorized, 0); ImGui::EndMenu(); }
    }

    void PropertiesPanel::DrawActorInfo(std::shared_ptr<Actor> actor)
    {
        char buffer[256];
        strcpy(buffer, actor->GetName().c_str());

        ImGui::AlignTextToFramePadding();
        ImGui::Text("Name");
        ImGui::SameLine();

        const std::string nameBefore = actor->GetName();

        if (ImGui::InputText("##ActorName", buffer, sizeof(buffer)))
        {
            actor->SetName(buffer);
            MarkWorldDirty();
        }

        if (ImGui::IsItemActivated())
        {
            nameEditActor = actor;
            nameBeforeEdit = nameBefore;
        }

        if (ImGui::IsItemDeactivated() && nameEditActor)
        {
            Commands::CommandStack::Get().Record(std::make_unique<Commands::RenameActorCommand>(nameEditActor, nameBeforeEdit, nameEditActor->GetName()));
            nameEditActor = nullptr;
        }

        ImGui::AlignTextToFramePadding();
        ImGui::Text("Tags");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("What this actor is : found with World::FindActorsWithTag, tested by tag queries. The children do not inherit them.");
        ImGui::SameLine();
        Engine::Core::TagContainer tags = actor->GetTags();
        if (TagWidgets::TagContainerEditor("##ActorTags", tags))
        {
            Commands::Actions::EditActor(actor, "Edit Tags", [&]{ actor->GetTags() = tags; });
            MarkWorldDirty();
        }

        ImGui::Text("Object ID: %d", actor->GetID().GetAsInt());
        ImGui::Text("Components: %zu", actor->GetComponents().size());
    }

    bool PropertiesPanel::DrawComponent(std::shared_ptr<Component> comp)
    {
        const ClassDescriptor* desc = comp->GetDescriptor();
        bool removeRequested = false;

        bool removable = !comp->IsInstanceOf<Transform>();

        bool active = comp->Active();
        std::string id = "##" + desc->name + "Active";

        ImGui::AlignTextToFramePadding();
        if (ImGui::Checkbox(id.c_str(), &active))
            Commands::Actions::SetComponentActive(comp, active);

        ImGui::SameLine();

        float removeButtonWidth = ImGui::GetFrameHeight();
        float rightAlignX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - removeButtonWidth;

        if (removable)
            ImGui::SetNextItemAllowOverlap();

        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_DefaultOpen;
        const std::string& title = desc->displayName.empty() ? desc->name : desc->displayName;
        bool open = ImGui::CollapsingHeader(title.c_str(), flags);

        // Drag the header to reorder the components (the Transform stays first : it is neither moved nor a drop target)
        if (drawnActor)
        {
            const auto& list = drawnActor->GetComponents();
            const size_t self = static_cast<size_t>(std::find(list.begin(), list.end(), comp) - list.begin());
            const ImVec2 headerMin = ImGui::GetItemRectMin();
            const ImVec2 headerMax = ImGui::GetItemRectMax();

            if (removable && self < list.size() && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
            {
                const int dragged = static_cast<int>(self);
                ImGui::SetDragDropPayload("SHARD_COMPONENT_ORDER", &dragged, sizeof(dragged));
                ImGui::TextUnformatted(title.c_str());
                ImGui::EndDragDropSource();
            }

            if (removable && self < list.size() && ImGui::BeginDragDropTarget())
            {
                const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SHARD_COMPONENT_ORDER",
                    ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
                if (payload && payload->DataSize == sizeof(int))
                {
                    const size_t from = static_cast<size_t>(*static_cast<const int*>(payload->Data));
                    const bool after = ImGui::GetIO().MousePos.y > (headerMin.y + headerMax.y) * 0.5f;

                    // Final index of the moved component once it is taken out and put back
                    size_t to;
                    if (from < self)
                        to = after ? self : self - 1;
                    else
                        to = after ? self + 1 : self;

                    const float lineY = after ? headerMax.y : headerMin.y;
                    ImGui::GetForegroundDrawList()->AddLine(ImVec2(headerMin.x, lineY), ImVec2(headerMax.x, lineY),
                                                            ImGui::GetColorU32(ImGuiCol_DragDropTarget), Px(2.5f));

                    if (payload->IsDelivery() && from < list.size() && to < list.size() && from != to)
                        pendingComponentMove = { from, to, true };
                }
                ImGui::EndDragDropTarget();
            }
        }

        if (removable)
        {
            ImGui::SameLine();
            ImGui::SetCursorPosX(rightAlignX);

            std::string removeId = std::string(ICON_LC_X) + "##" + desc->name + "Remove";

            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, removeButtonWidth * 0.5f);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.85f, 0.27f, 0.27f, 0.45f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.85f, 0.27f, 0.27f, 0.70f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.45f, 0.45f, 1.0f));

            if (ImGui::Button(removeId.c_str(), ImVec2(removeButtonWidth, removeButtonWidth)))
            {
                removeRequested = true;
            }

            ImGui::PopStyleColor(4);
            ImGui::PopStyleVar();

            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Remove Component");
        }

        if (open)
        {
            if (ImGui::BeginTable("##PropertiesTable", 2, ImGuiTableFlags_SizingStretchProp))
            {
                ImGui::TableSetupColumn("##Property", ImGuiTableColumnFlags_WidthStretch, 90.0f);
                ImGui::TableSetupColumn("##Value", ImGuiTableColumnFlags_WidthStretch, 90.0f);

                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted("tags");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("What this part of the actor is (a hitbox, an interaction...) : found with World::FindComponentsWithTag.");
                ImGui::TableSetColumnIndex(1);
                Engine::Core::TagContainer componentTags = comp->GetTags();
                if (TagWidgets::TagContainerEditor("##ComponentTags", componentTags))
                {
                    if (drawnActor)
                        Commands::Actions::EditActor(drawnActor, "Edit Component Tags", [&]{ comp->GetTags() = componentTags; });
                    else
                        comp->GetTags() = componentTags;
                    MarkWorldDirty();
                }

                for (FieldInfo* field : desc->fields)
                {
                    if (field->type == TypeID::Struct)
                    {
                        uint8_t* base = reinterpret_cast<uint8_t*>(comp.get()) + field->offset;
                        InstancedStruct* structPtr = reinterpret_cast<InstancedStruct*>(base);

                        // Read through the component each time, undo may apply the value to a rebuilt one.
                        const uint32_t offset = field->offset;
                        Commands::FieldOwnerLocator locate = [offset](Component& owner) -> void* {
                            return reinterpret_cast<InstancedStruct*>(reinterpret_cast<uint8_t*>(&owner) + offset)->data;
                        };

                        for (auto& subField : structPtr->descriptor->fields)
                            DrawRecordedField(subField, comp, locate);
                    }
                    else
                    {
                        DrawRecordedField(field, comp);
                    }
                }
                
                ImGui::EndTable();
            }

            if (comp->IsInstanceOf<PhysicsBody>() && drawnActor)
            {
                ordered_json shapesBefore = comp->Serialize();
                DrawPhysicsBodyShapes(comp);

                if (!pendingActorEdit && comp->Serialize() != shapesBefore)
                {
                    Commands::ActorState before = Commands::ActorState::Capture(drawnActor);

                    const auto& components = drawnActor->GetComponents();
                    const size_t index = std::find(components.begin(), components.end(), comp) - components.begin();
                    if (before.data["components"].is_array() && index < before.data["components"].size())
                        before.data["components"][index] = shapesBefore;

                    pendingActorEdit = std::make_unique<Commands::ActorSnapshotCommand>("Edit Physics Shapes", drawnActor, true);
                    pendingActorEdit->SetBefore(std::move(before));
                }
            }
            else
            {
                DrawPhysicsBodyShapes(comp);
            }

            DrawProbeVolumeBake(comp);
            DrawReflectionProbeBake(comp);
        }

        return removeRequested;
    }

    static std::optional<Filesystem::Type> ExpectedAssetType(const FieldInfo* field, const std::shared_ptr<Component>& comp)
    {
        const std::string_view name = field->name;
        if (std::dynamic_pointer_cast<Engine::Objects::Components::Model>(comp))
        {
            if (name == "mesh")
                return Filesystem::Type::T_MODEL;
            if (name == "materials")
                return Filesystem::Type::T_MATERIAL;
        }
        if (std::dynamic_pointer_cast<Engine::Objects::Components::AudioSource>(comp) && name == "assetID")
            return Filesystem::Type::T_SOUND;
        return std::nullopt;
    }

    static bool DrawAssetField(const std::string& id, Filesystem::AssetID& value, AssetBrowser* browser, std::optional<Filesystem::Type> expected, const char* extensions)
    {
        auto* manager = Engine::Core::GetEngine().GetAssetIDManager();
        if (!manager)
            return false;

        std::shared_ptr<Filesystem::AssetInfos> current = manager->GetAssetFromID(value);
        const std::string currentName = current ? current->baseInfos.nameInProject : std::string();
        if (!expected && current)
            expected = current->baseInfos.type;

        auto accepts = [&](const Filesystem::AssetInfos& info)
        {
            if (expected && info.baseInfos.type != *expected)
                return false;
            return !extensions || !extensions[0] || MatchesAssetFilter(info.baseInfos.nameInProject, extensions);
        };

        auto resolve = [&](const std::string& name) -> std::shared_ptr<Filesystem::AssetInfos>
        {
            if (name.empty())
                return nullptr;
            auto info = manager->GetAssetFromID(manager->GetIDFromNameInProject(name));
            if (!info || info->baseInfos.nameInProject != name || info->baseInfos.isDirectory)
                return nullptr;
            if (!accepts(*info))
                return nullptr;
            return info;
        };

        bool changed = false;
        auto assign = [&](const std::shared_ptr<Filesystem::AssetInfos>& info)
        {
            const Filesystem::AssetID newValue = info ? manager->GetIDFromNameInProject(info->baseInfos.nameInProject) : Filesystem::AssetID();
            DEBUG_INFO("Asset field " + id + " assign : " + (info ? info->baseInfos.nameInProject : std::string("<none>")) + " id " + std::to_string(newValue.GetAsInt()) + " / baseInfos.ID " + (info ? std::to_string(info->baseInfos.ID.GetAsInt()) : std::string("-")) + " (was " + currentName + ")");
            if (newValue != value)
            {
                value = newValue;
                changed = true;
            }
        };

        const ImGuiStyle& style = ImGui::GetStyle();
        const float buttonSize = ImGui::GetFrameHeight();
        const float fieldWidth = ImGui::GetContentRegionAvail().x - 3.0f * (buttonSize + style.ItemInnerSpacing.x);

        const std::string label = (current ? currentName : std::string("None")) + id;
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
        if (!current)
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        if (ImGui::Button(label.c_str(), ImVec2(fieldWidth, 0.0f)))
            ImGui::OpenPopup("##AssetPicker");
        if (!current)
            ImGui::PopStyleColor();
        ImGui::PopStyleVar();

        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("%s\nClick to pick an asset, or drop one from the browser", current ? currentName.c_str() : "No asset");

        if (ImGui::BeginDragDropTarget())
        {
            std::vector<std::string> dropped = DragDrop::AcceptAssetDragDropPayload();
            if (!dropped.empty())
                assign(resolve(dropped[0]));
            ImGui::EndDragDropTarget();
        }

        ImGui::SetNextWindowSizeConstraints(Px(280.0f, 120.0f), ImVec2(FLT_MAX, Px(420.0f)));
        if (ImGui::BeginPopup("##AssetPicker"))
        {
            static char filter[128] = "";
            // Ranked list, rebuilt when the popup opens or the search text changes, not every frame : scoring every asset of a big project is not free.
            static std::string builtFor;
            static std::vector<std::shared_ptr<Filesystem::AssetInfos>> candidates;
            const bool appearing = ImGui::IsWindowAppearing();
            if (appearing)
            {
                filter[0] = '\0';
                ImGui::SetKeyboardFocusHere();
            }

            ImGui::SetNextItemWidth(-FLT_MIN);
            const bool enterPressed = ImGui::InputTextWithHint("##PickerFilter", ICON_LC_SEARCH "  Search...", filter, sizeof(filter), ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::Separator();

            if (ImGui::Selectable("None", !current))
            {
                assign(nullptr);
                ImGui::CloseCurrentPopup();
            }

            if (appearing || builtFor != filter)
            {
                builtFor = filter;
                candidates.clear();

                struct Ranked { std::shared_ptr<Filesystem::AssetInfos> info; int score; };
                std::vector<Ranked> ranked;
                for (const auto& [assetId, info] : manager->AssetIDMap)
                {
                    if (!info || info->baseInfos.isDirectory || info->baseInfos.nameInProject.empty())
                        continue;
                    if (!accepts(*info))
                        continue;

                    int score = 0;
                    if (filter[0] != '\0')
                    {
                        // The file name outranks the folders in front of it.
                        const std::string& path = info->baseInfos.nameInProject;
                        const size_t slash = path.find_last_of("/\\");
                        const std::string_view fileName = slash == std::string::npos ? std::string_view(path) : std::string_view(path).substr(slash + 1);
                        const Engine::Core::Text::FuzzyResult match = Engine::Core::Text::FuzzyMatchAny(filter, { fileName, std::string_view(path) }, { 100, 55 });
                        if (!match.matched)
                            continue;
                        score = match.score;
                    }
                    ranked.push_back({ info, score });
                }
                std::sort(ranked.begin(), ranked.end(), [](const Ranked& l, const Ranked& r)
                {
                    if (l.score != r.score)
                        return l.score > r.score;
                    return l.info->baseInfos.nameInProject < r.info->baseInfos.nameInProject;
                });
                for (Ranked& r : ranked)
                    candidates.push_back(std::move(r.info));
            }

            // Enter takes the best match.
            if (enterPressed && filter[0] != '\0' && !candidates.empty())
            {
                assign(candidates[0]);
                ImGui::CloseCurrentPopup();
            }

            ImGui::BeginChild("##PickerList", Px(0.0f, 260.0f));
            ImGuiListClipper clipper;
            clipper.Begin((int)candidates.size());
            while (clipper.Step())
            {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
                {
                    const auto& info = candidates[i];
                    const bool selected = info->baseInfos.ID == value;
                    if (ImGui::Selectable(info->baseInfos.nameInProject.c_str(), selected))
                    {
                        assign(info);
                        ImGui::CloseCurrentPopup();
                    }
                    if (selected && ImGui::IsWindowAppearing())
                        ImGui::SetScrollHereY();
                }
            }
            ImGui::EndChild();
            ImGui::EndPopup();
        }

        ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
        const std::string selectedName = browser ? browser->GetSelectedAssetName() : std::string();
        const auto selectedInfo = resolve(selectedName);
        ImGui::BeginDisabled(!selectedInfo);
        if (ImGui::Button((std::string(ICON_LC_CIRCLE_ARROW_LEFT) + id + "Use").c_str(), ImVec2(buttonSize, buttonSize)))
            assign(selectedInfo);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
        {
            if (selectedInfo)
                ImGui::SetTooltip("Use the asset selected in the browser\n%s", selectedName.c_str());
            else if (!selectedName.empty())
                ImGui::SetTooltip("The asset selected in the browser is not the type this field takes");
            else
                ImGui::SetTooltip("Select an asset in the browser to use it here");
        }

        ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
        ImGui::BeginDisabled(!current || !browser);
        if (ImGui::Button((std::string(ICON_LC_FOLDER_SEARCH) + id + "Browse").c_str(), ImVec2(buttonSize, buttonSize)))
            browser->RevealAsset(currentName);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Browse to the asset in the Asset Browser");

        ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
        ImGui::BeginDisabled(!current);
        if (ImGui::Button((std::string(ICON_LC_X) + id + "Clear").c_str(), ImVec2(buttonSize, buttonSize)))
            assign(nullptr);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Clear");

        return changed;
    }

    namespace
    {
        std::string ActorReferencePath(const std::shared_ptr<Actor>& actor)
        {
            std::vector<std::string> names;
            for (std::shared_ptr<Engine::Objects::WorldObject> at = actor; at; at = at->GetParent())
            {
                auto a = std::dynamic_pointer_cast<Actor>(at);
                if (!a)
                    break;
                names.push_back(a->GetName());
            }
            std::string path;
            for (auto it = names.rbegin(); it != names.rend(); ++it)
                path += (path.empty() ? "" : "/") + *it;
            return path;
        }

        bool DrawActorReferenceField(const char* id, std::string& path)
        {
            bool changed = false;
            ImGui::PushID(id);

            const float side = ImGui::GetFrameHeight();
            const ImGuiID pickId = ImGui::GetID("##pick");
            const bool picking = ActorPicker::IsPicking(pickId);

            if (picking)
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            const bool pressed = ImGui::Button(ICON_LC_PIPETTE "##pick", ImVec2(side, side));
            if (picking)
                ImGui::PopStyleColor();
            if (pressed)
            {
                if (picking)
                    ActorPicker::Cancel();
                else
                    ActorPicker::Begin(pickId);
            }
            else if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("Pick an actor in the viewport or the level tree");

            std::shared_ptr<Actor> dropped;
            auto acceptDrop = [&]
            {
                if (!ImGui::BeginDragDropTarget())
                    return;
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(ActorPicker::kActorsPayload))
                {
                    const int* ids = static_cast<const int*>(payload->Data);
                    if (payload->DataSize >= int(sizeof(int)))
                        dropped = std::dynamic_pointer_cast<Actor>(
                            Engine::Core::GetEngine().GetObjectIDManager()->GetObjectFromID(Engine::Core::ObjectID(ids[0])));
                }
                ImGui::EndDragDropTarget();
            };
            acceptDrop();

            ImGui::SameLine(0.f, ImGui::GetStyle().ItemInnerSpacing.x);
            ImGui::SetNextItemWidth(-FLT_MIN);
            char buffer[1024];
            strncpy(buffer, path.c_str(), sizeof(buffer) - 1);
            buffer[sizeof(buffer) - 1] = '\0';
            if (ImGui::InputTextWithHint("##path", "None (drop an actor, or use the pipette)", buffer, sizeof(buffer)))
            {
                path = buffer;
                changed = true;
            }
            acceptDrop();

            if (dropped)
            {
                path = ActorReferencePath(dropped);
                changed = true;
            }

            if (picking)
            {
                ActorPicker::Touch(pickId);
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                ImGui::SetTooltip("Click an actor in the viewport or the level tree\nEsc or right click to cancel");
                if (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                    ActorPicker::Cancel();

                std::shared_ptr<Actor> picked;
                if (ActorPicker::Take(pickId, picked))
                {
                    path = ActorReferencePath(picked);
                    changed = true;
                }
            }

            ImGui::PopID();
            return changed;
        }
    }

    void PropertiesPanel::DrawField(const FieldInfo *field, void *value, std::shared_ptr<Engine::Objects::Components::Component> comp, const Container *container, const int valueIndexInContainer)
    {
        // The string must outlive this function's widgets (a temporary's c_str() dangled).
        const std::string indexLabel = valueIndexInContainer != -1 ? std::to_string(valueIndexInContainer) : std::string();
        const char * fieldName = valueIndexInContainer != -1 ? indexLabel.c_str() : field->name;

        bool readOnly = (field->flags & ReadOnly) && !(field->flags & Editable);

        ImGui::TableNextRow();

        ImGui::TableSetColumnIndex(0);

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(fieldName);
        if(field->tooltip && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", field->tooltip);

        ImGui::TableSetColumnIndex(1);

        std::string id = "##" + std::string(fieldName);

        if(readOnly)
            ImGui::BeginDisabled();

        switch(container ? container->elementType : field->type){
            case TypeID::Float:
            {
                float* v = static_cast<float*>(value);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::DragFloat(id.c_str(), v, 0.05f, field->min, field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Double:
            {
                double* v = static_cast<double*>(value);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::DragScalar(id.c_str(), ImGuiDataType_Double, v, 0.05f, &field->min, &field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Int8:
            {
                int8_t* v = static_cast<int8_t*>(value);
                int tmp = static_cast<int>(*v);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::DragInt(id.c_str(), &tmp, 0.05f, (int8_t)field->min, (int8_t)field->max))
                {
                    *v = static_cast<int8_t>(tmp);
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Int16:
            {
                int16_t* v = static_cast<int16_t*>(value);
                int tmp = static_cast<int>(*v);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::DragInt(id.c_str(), &tmp, 1.0f, (int16_t)field->min, (int16_t)field->max))
                {
                    *v = static_cast<int16_t>(tmp);
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Int32:
            {
                int* v = static_cast<int*>(value);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::DragInt(id.c_str(), v, 0.05f, (int32_t)field->min, (int32_t)field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Int64:
            {
                int64_t* v = static_cast<int64_t*>(value);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::DragScalar(id.c_str(), ImGuiDataType_S64, v, 0.05f, (int64_t*)&field->min, (int64_t*)&field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::UInt8:
            {
                uint8_t* v = static_cast<uint8_t*>(value);
                int tmp = static_cast<int>(*v);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::DragInt(id.c_str(), &tmp, 1.0f, 0, (uint8_t)field->max))
                {
                    *v = static_cast<uint8_t>(tmp);
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::UInt16:
            {
                uint16_t* v = static_cast<uint16_t*>(value);
                int tmp = static_cast<int>(*v);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::DragInt(id.c_str(), &tmp, 1.0f, 0, (uint16_t)field->max))
                {
                    *v = static_cast<uint16_t>(tmp);
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::UInt32:
            {
                uint32_t* v = static_cast<uint32_t*>(value);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::DragScalar(id.c_str(), ImGuiDataType_U32, v, 0, (uint32_t*)&field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::UInt64:
            {
                uint64_t* v = static_cast<uint64_t*>(value);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::DragScalar(id.c_str(), ImGuiDataType_U64, v, 0, (uint64_t*)&field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Bool:
            {
                bool* v = static_cast<bool*>(value);
                if (ImGui::Checkbox(id.c_str(), v))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::BVec3:
            {
                bool* v = static_cast<bool*>(value);
                bool changed = false;
                static constexpr const char* axes[] = { "X", "Y", "Z" };
                for (int i = 0; i < 3; i++)
                {
                    if (i > 0)
                        ImGui::SameLine();
                    changed |= ImGui::Checkbox((std::string(axes[i]) + id).c_str(), &v[i]);
                }
                if (changed)
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Asset:
            {
                Filesystem::AssetID* asset = static_cast<Filesystem::AssetID*>(value);
                if (asset && DrawAssetField(id, *asset, assetBrowser, ExpectedAssetType(field, comp), field->assetFilter))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Tag:
            {
                if (TagWidgets::TagPicker(id.c_str(), *static_cast<Engine::Core::Tag*>(value)))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::TagContainer:
            {
                if (TagWidgets::TagContainerEditor(id.c_str(), *static_cast<Engine::Core::TagContainer*>(value)))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::TagQuery:
            {
                if (TagWidgets::TagQueryInput(id.c_str(), *static_cast<Engine::Core::TagQuery*>(value)))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::String:
            {
                std::string* str = static_cast<std::string*>(value);
                char buffer[1024];
                strncpy(buffer, str->c_str(), sizeof(buffer) - 1);
                buffer[sizeof(buffer) - 1] = '\0';

                if (field->flags & ActorRef)
                {
                    if (DrawActorReferenceField(id.c_str(), *str))
                    {
                        FieldChangedEvent evt{ field };
                        comp->OnFieldChanged(evt); MarkWorldDirty();
                    }
                    break;
                }

                const bool takesAssets = field->assetFilter && field->assetFilter[0];
                if (takesAssets && !(field->flags & AssetList))
                {
                    if (DrawAssetPathField(id.c_str(), *str, field->assetFilter, assetBrowser))
                    {
                        FieldChangedEvent evt{ field };
                        comp->OnFieldChanged(evt); MarkWorldDirty();
                    }
                    break;
                }
                // Room for the picker button after the text.
                ImGui::SetNextItemWidth(takesAssets ? -(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x) : -FLT_MIN);
                if (ImGui::InputText(id.c_str(), buffer, sizeof(buffer)))
                {
                    *str = std::string(buffer);
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                else if (takesAssets)
                {
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                        ImGui::SetTooltip("Drop %s here (%s)", (field->flags & AssetList) ? "assets" : "an asset", field->assetFilter);
                    if (DropAssetsOnText(*str, field))
                    {
                        FieldChangedEvent evt{ field };
                        comp->OnFieldChanged(evt); MarkWorldDirty();
                    }
                }
                if (takesAssets && PickAssetForString(id, *str, field))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Quat:
            {
                glm::quat* quat = static_cast<glm::quat*>(value);

                if (DrawQuatEuler(fieldName, *quat, field->min, field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Enum:
            {
                // Zeroed first, an enum can be narrower than int (uint8_t) and memcpy would leave garbage in the upper bytes.
                int current = 0;
                memcpy(&current, value, field->enumDesc->size);
                if (current < 0 || current >= (int)field->enumDesc->values.size())
                    current = 0;

                std::vector<const char*> items;
                for (auto& e : field->enumDesc->values)
                    items.push_back(e.name);

                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::Combo(id.c_str(), &current,
                                items.data(), items.size()))
                {
                    memcpy(value, &current, field->enumDesc->size);

                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Vector:
            {
                if (!field->container)
                    break;

                if (ImGui::TreeNode(id.c_str()))
                {
                    size_t count = field->container->Size(value);

                    for (size_t i = 0; i < count; i++)
                    {
                        void* element = field->container->GetByIndex(value, i);

                        ImGui::PushID((int)i);
                        DrawField(field, element, comp, field->container, i);
                        ImGui::PopID();
                    }

                    ImGui::TreePop();
                }
                break;
            }
            case TypeID::Vec4:
            {
                glm::vec4* vec = static_cast<glm::vec4*>(value);

                if (InputVector4<float>(fieldName, &vec->x, 0.1f, field->min, field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            } 
            case TypeID::Vec3:
            {
                if (IsAbsolutePosition(field, comp, container))
                {
                    if (InputAbsolutePosition(id.c_str(), std::static_pointer_cast<Transform>(comp)))
                    {
                        MarkWorldDirty();
                    }
                    break;
                }

                glm::vec3* vec = static_cast<glm::vec3*>(value);

                if (InputVector3<float>(fieldName, &vec->x, 0.1f, field->min, field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Vec2:
            {
                glm::vec2* vec = static_cast<glm::vec2*>(value);

                if (InputVector2<float>(fieldName, &vec->x, 0.1f, field->min, field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::IVec2:
            {
                glm::ivec2* vec = static_cast<glm::ivec2*>(value);

                if (InputVector2<int>(fieldName, &vec->x, 1.0f, (int)field->min, (int)field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            } 
            case TypeID::IVec3:
            {
                glm::ivec3* vec = static_cast<glm::ivec3*>(value);

                if (InputVector3<int>(fieldName, &vec->x, 1.0f, (int)field->min, (int)field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::IVec4:
            {
                glm::ivec2* vec = static_cast<glm::ivec2*>(value);

                if (InputVector4<int>(fieldName, &vec->x, 1.0f, (int)field->min, (int)field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::UVec2:
            {
                glm::uvec2* vec = static_cast<glm::uvec2*>(value);

                if (InputVector2<unsigned int>(fieldName, &vec->x, 1.0f, 0.0f, (int)field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            } 
            case TypeID::UVec3:
            {
                glm::uvec3* vec = static_cast<glm::uvec3*>(value);

                if (InputVector3<unsigned int>(fieldName, &vec->x, 1.0f, 0.0f, (int)field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::UVec4:
            {
                glm::uvec2* vec = static_cast<glm::uvec2*>(value);

                if (InputVector4<unsigned int>(fieldName, &vec->x, 1.0f, 0.0f, (int)field->max))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Mat2:
            {
                glm::mat2* mat = static_cast<glm::mat2*>(value);

                if (InputMatrix(field->name, *mat))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Mat3:
            {
                glm::mat3* mat = static_cast<glm::mat3*>(value);

                if (InputMatrix(field->name, *mat))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::Mat4:
            {
                glm::mat4* mat = static_cast<glm::mat4*>(value);

                if (InputMatrix(field->name, *mat))
                {
                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::ColorRGB:
            {
                COL_RGB* v = static_cast<COL_RGB*>(value);
                float value[3] = {v->r(), v->g(), v->b()};
                ImGui::SetNextItemWidth(-FLT_MIN);
                if(ImGui::ColorEdit3(id.c_str(), value)){

                    *v = COL_RGB(value[0], value[1], value[2]);

                    FieldChangedEvent evt{field};
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::ColorRGBA:
            {
                COL_RGBA* v = static_cast<COL_RGBA*>(value);
                float value[4] = {v->r(), v->g(), v->b(), v->a()};
                ImGui::SetNextItemWidth(-FLT_MIN);
                if(ImGui::ColorEdit4(id.c_str(), value)){

                    *v = COL_RGBA(value[0], value[1], value[2], value[3]);

                    FieldChangedEvent evt{field};
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }
                break;
            }
            case TypeID::CString:
            {
                char* str = static_cast<char*>(value);

                static char buffer[256];

                strncpy(buffer, str, sizeof(buffer) - 1);
                buffer[sizeof(buffer) - 1] = '\0';

                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::InputText(id.c_str(), buffer, sizeof(buffer)))
                {
                    strncpy(str, buffer, 255);
                    str[255] = '\0';

                    FieldChangedEvent evt{ field };
                    comp->OnFieldChanged(evt); MarkWorldDirty();
                }

                break;
            }

            case TypeID::Map:
            case TypeID::Struct:
            case TypeID::Unknown:
                break;
        }

        if(readOnly)
            ImGui::EndDisabled();
    }
}