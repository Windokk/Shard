#include "viewport_window.hpp"
#include "apps/editor/gui/plugin_ui.hpp"
#include "engine/c_abi_render.hpp"
#include "engine/plugins/plugin.hpp"
#include <shard/shard_editor.h>

#include "engine/world/engine.hpp"
#include "engine/platform/windowing/iplatform.hpp"
#include "engine/world/world_manager.hpp"
#include "engine/world/components/transform.reflection.hpp"

#include "apps/editor/gui/IconsLucide.h"
#include "apps/editor/gui/main_window.hpp"
#include "apps/editor/gui/actor_picker.hpp"
#include "apps/editor/gui/panels/common.hpp"
#include "apps/editor/gui/imoguizmo.hpp"
#include "apps/editor/gui/dragdrop/asset_drag_drop.hpp"

#include "engine/renderer/components/model_component.hpp"
#include "engine/renderer/components/render_world_data.hpp"
#include "engine/renderer/components/camera_manager.hpp"
#include "engine/renderer/components/camera.hpp"
#include "engine/renderer/features/billboards/billboard_renderer.hpp"
#include "engine/physics/constraints/physics_constraint.hpp"
#include "engine/physics/physics_body.hpp"
#include "engine/physics/physics_manager.hpp"
#include "engine/renderer/rhi/pipelines/pipeline.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"
#include "engine/physics/collision/collision_system.hpp"
#include "apps/editor/debug/collision_debug_state.hpp"


#include <glm/gtx/string_cast.hpp>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>

#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Body/BodyFilter.h>

#include <unordered_set>

#include "engine/core/diagnostics/profiler.hpp"
#include "engine/world/time_manager.hpp"
#include "apps/editor/gui/ui_scale.hpp"

namespace {

    // Slab method. `dir` must be normalized. Only reports a hit closer than maxDistance.
    bool RayIntersectsAABB(const glm::vec3& origin, const glm::vec3& dir,
                            const glm::vec3& boundsMin, const glm::vec3& boundsMax,
                            float maxDistance, float& outT)
    {
        float tMin = 0.0f;
        float tMax = maxDistance;

        for (int axis = 0; axis < 3; ++axis)
        {
            float invD = 1.0f / dir[axis];
            float t0 = (boundsMin[axis] - origin[axis]) * invD;
            float t1 = (boundsMax[axis] - origin[axis]) * invD;

            if (invD < 0.0f)
                std::swap(t0, t1);

            tMin = std::max(tMin, t0);
            tMax = std::min(tMax, t1);

            if (tMax < tMin)
                return false;
        }

        outT = tMin;
        return true;
    }

    // Recomputed on every call (click only), the world matrix can change between clicks with no event.
    void ComputeWorldBounds(const glm::vec3& localMin, const glm::vec3& localMax,
                             const glm::mat4& worldMatrix, glm::vec3& worldMin, glm::vec3& worldMax)
    {
        worldMin = glm::vec3(FLT_MAX);
        worldMax = glm::vec3(-FLT_MAX);

        for (int i = 0; i < 8; ++i)
        {
            glm::vec3 corner(
                (i & 1) ? localMax.x : localMin.x,
                (i & 2) ? localMax.y : localMin.y,
                (i & 4) ? localMax.z : localMin.z);

            glm::vec3 worldCorner = glm::vec3(worldMatrix * glm::vec4(corner, 1.0f));
            worldMin = glm::min(worldMin, worldCorner);
            worldMax = glm::max(worldMax, worldCorner);
        }
    }

    std::unordered_set<uint32_t> CollectHierarchyIDs(const std::shared_ptr<Shard::Engine::Objects::Actor>& actor)
    {
        std::unordered_set<uint32_t> ids;
        ids.insert(actor->GetID().GetAsInt());
        for (const auto& childID : actor->GetChildrenID(true))
            ids.insert(childID.GetAsInt());
        return ids;
    }

    bool ComputeHierarchyBounds(Shard::Engine::Worlds::World* world, const std::unordered_set<uint32_t>& ids,
                                glm::vec3& outMin, glm::vec3& outMax)
    {
        outMin = glm::vec3(FLT_MAX);
        outMax = glm::vec3(-FLT_MAX);
        bool found = false;

        for (auto& modelEntry : world->Ext<Shard::Engine::Rendering::RenderWorldData>().models)
        {
            auto& modelComp = modelEntry.second;
            if (!modelComp || !modelComp->parent || !ids.count(modelComp->parent->GetID().GetAsInt()))
                continue;

            auto mesh = modelComp->GetMesh();
            if (!mesh || mesh->GetBoundsMin().x > mesh->GetBoundsMax().x)
                continue;

            glm::vec3 worldMin, worldMax;
            ComputeWorldBounds(mesh->GetBoundsMin(), mesh->GetBoundsMax(),
                               modelComp->parent->transform->GetWorldMatrix(), worldMin, worldMax);
            outMin = glm::min(outMin, worldMin);
            outMax = glm::max(outMax, worldMax);
            found = true;
        }

        return found;
    }

    // Double sided, from inside a closed mesh as well. `t` is in the units of `dir`, so the caller's distances stay comparable.
    bool RayHitsMeshTriangles(Shard::Engine::Rendering::Mesh& mesh, const glm::mat4& meshToRay, const glm::vec3& origin, const glm::vec3& dir, float maxDistance, float& outT)
    {
        const std::shared_ptr<const Shard::Engine::Rendering::MeshCPUCopy> cpu = mesh.AcquireCPUData();
        if (!cpu || cpu->indices.size() < 3)
            return false;

        const Shard::Engine::Rendering::VertexElement* position = nullptr;
        for (const Shard::Engine::Rendering::VertexElement& element : mesh.GetVertexLayout().GetElements())
            if (element.location == 0) { position = &element; break; }
        const uint32_t stride = mesh.GetVertexLayout().GetStride();
        if (!position || stride < position->offset + sizeof(float) * 3 || cpu->vertices.size() % stride != 0)
            return false;

        const glm::mat4 toLocal = glm::inverse(meshToRay);
        const glm::vec3 o = glm::vec3(toLocal * glm::vec4(origin, 1.0f));
        const glm::vec3 d = glm::vec3(toLocal * glm::vec4(dir, 0.0f));
        const size_t vertexCount = cpu->vertices.size() / stride;

        auto vertex = [&](uint32_t index) {
            glm::vec3 p(0.0f);
            if (index < vertexCount)
                std::memcpy(&p, cpu->vertices.data() + size_t(index) * stride + position->offset, sizeof(float) * 3);
            return p;
        };

        bool hit = false;
        float best = maxDistance;
        for (size_t i = 0; i + 2 < cpu->indices.size(); i += 3)
        {
            const glm::vec3 a = vertex(cpu->indices[i]);
            const glm::vec3 e1 = vertex(cpu->indices[i + 1]) - a;
            const glm::vec3 e2 = vertex(cpu->indices[i + 2]) - a;
            const glm::vec3 p = glm::cross(d, e2);
            const float det = glm::dot(e1, p);
            if (std::abs(det) < 1e-12f)
                continue;
            const float inv = 1.0f / det;
            const glm::vec3 s = o - a;
            const float u = glm::dot(s, p) * inv;
            if (u < 0.0f || u > 1.0f)
                continue;
            const glm::vec3 q = glm::cross(s, e1);
            const float v = glm::dot(d, q) * inv;
            if (v < 0.0f || u + v > 1.0f)
                continue;
            const float t = glm::dot(e2, q) * inv;
            if (t > 1e-5f && t < best)
            {
                best = t;
                hit = true;
            }
        }
        outT = best;
        return hit;
    }

    ImU32 StyleColor(const glm::vec4& color, float alpha = 1.0f)
    {
        return ImGui::ColorConvertFloat4ToU32(ImVec4(color.r, color.g, color.b, color.a * alpha));
    }

}

namespace Shard::Editor::GUI {

    namespace {
        // The view-projection of the camera at the origin, turned as it is in the root frame : it projects (root position - camera's root position)
        glm::mat4 RootViewProjection(Engine::Objects::Components::Camera& camera, Engine::Objects::Actor& actor)
        {
            return camera.GetProjection() * glm::mat4_cast(glm::quat(glm::conjugate(actor.transform->GetWorldRotationD())));
        }
    }

    ImVec2 ViewportWindow::prev_size = ImVec2(0, 0);

    void ViewportWindow::Draw()
    {
        // Loading a world rebinds the active camera (to a world camera or nothing), which left the viewport with none. Re-assert the editor camera every editor frame, it is a cheap no-op once active.
        if (cameraActor && !Engine::Core::GetEngine().IsInPlayMode())
        {
            auto* cameraManager = Engine::Core::GetEngine().GetCameraManager();
            if (cameraManager->GetActiveCamera() != camera)
            {
                if (!cameraManager->GetCamera(cameraActor->GetID()))
                    cameraManager->AddCamera(cameraActor->GetID(), camera);
                cameraManager->SetActiveCamera(cameraActor->GetID());
            }
        }

        if (camera && parent && !Engine::Core::GetEngine().IsInPlayMode())
        {
            const Core::CameraPreferences& prefs = parent->preferences.camera;
            camera->SetNearFarPlanes(prefs.nearPlane, std::max(prefs.farPlane, prefs.nearPlane + 0.01f));
            camera->SetFOV(prefs.fieldOfView);
        }

        // One sample per editor frame while a raytrace is active, even with the settings window closed.
        if (raytracer && raytracer->IsActive())
            raytracer->Update();

        if (focusAnimating && cameraActor && !Engine::Core::GetEngine().IsInPlayMode())
        {
            float dt = Engine::Core::GetEngine().GetTimeManager()->GetDeltaTime();
            const float rate = parent ? parent->preferences.camera.focusSpeed : 15.0f;
            glm::vec3 pos = cameraActor->transform->GetPosition();
            pos = rate > 0.0f ? glm::mix(pos, focusTarget, 1.0f - std::exp(-rate * dt)) : focusTarget;

            // Relative tolerance, far from the origin a float step exceeds a millimetre and the glide would never end.
            const float tolerance = std::max(0.001f, glm::length(focusTarget) * 1.0e-6f);
            if (!(glm::distance(pos, focusTarget) >= tolerance))
            {
                pos = focusTarget;
                focusAnimating = false;
            }
            cameraActor->transform->SetPosition(pos);
        }

        const bool gameView = parent && parent->IsGameView();

        if (gameView)
        {
            const ImGuiViewport* host = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(host->Pos);
            ImGui::SetNextWindowSize(host->Size);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::Begin("Game View", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove
                | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus);
            ImGui::PopStyleVar(2);
        }
        else
        {
            ImGui::Begin("Viewport");

            float toolbarHeight = ImGui::GetFrameHeight() + ImGui::GetStyle().WindowPadding.y * 2;
            ImGui::BeginChild("ToolbarArea", ImVec2(0, toolbarHeight), false, ImGuiWindowFlags_NoScrollbar);
            DrawToolbar();
            ImGui::EndChild();
        }

        ImVec2 current_size = ImGui::GetWindowSize();

        uint32_t textureID = Engine::Core::GetEngine().GetRenderer()->GetViewportTextureHandle();

        ImVec2 avail = ImGui::GetContentRegionAvail();
        viewportSize = glm::vec2(avail.x, avail.y);

        if ((current_size.x != prev_size.x || current_size.y != prev_size.y || gameView != gameViewShown)
            && avail.x > 0 && avail.y > 0)
        {
            Engine::Core::GetEngine().GetRenderer()->RescaleFramebuffers(avail.x, avail.y);
        }

        prev_size = current_size;
        gameViewShown = gameView;

        if (textureID != 0)
        {
            ImGui::Image(
                (void*)(intptr_t)textureID,
                ImVec2(viewportSize.x, viewportSize.y),
                ImVec2(0, 1),
                ImVec2(1, 0)
            );
        }

        viewportHovered = ImGui::IsItemHovered();
        viewportFocused = ImGui::IsWindowFocused();

        viewportImageMin = ImGui::GetItemRectMin();
        viewportImageMax = ImGui::GetItemRectMax();

        // A tool of a plugin owns the mouse in the editor view : the selection gizmo would only get in its way
        pluginToolActive = ApplyPluginViewportToolRequests() && !gameView && !Engine::Core::GetEngine().IsInPlayMode();
        if (!pluginToolActive)
            pluginToolStroke = 0;

        // Plugin overlays draw in this image, their UI maps window positions of input events into it.
        {
            const ImVec2 windowPos = ImGui::GetMainViewport()->Pos;
            Engine::Plugins::CAbi::SetPluginOverlayOrigin(viewportImageMin.x - windowPos.x, viewportImageMin.y - windowPos.y);
        }

        if (!gameView)
        {
            HandleAssetDrop();

            HandleShortcuts();
        }

        if(!gameView && !pluginToolActive && parent && parent->GetSelectedActor() && parent->settings.showGizmos)
            DrawObjectGizmo();

        if(!gameView && parent && parent->HasSelection() && parent->settings.showGizmos && camera)
        {
            const float low[2] = { viewportImageMin.x, viewportImageMin.y }, high[2] = { viewportImageMax.x, viewportImageMax.y };
            DrawPluginGizmos(camera->GetProjection(), cameraActor, low, high, parent->GetSelectedActors());
        }

        UpdatePluginTool(gameView);

        DrawCollisionOverlay(gameView);

        if(!gameView && parent && parent->HasSelection() && parent->settings.showGizmos && camera)
        {
            DrawConstraintGizmos();
            DrawCameraGizmos();
        }

        if(marqueeActive)
        {
            ImDrawList* drawList = ImGui::GetWindowDrawList();
            const ImVec2 low(std::min(marqueeStart.x, marqueeEnd.x), std::min(marqueeStart.y, marqueeEnd.y));
            const ImVec2 high(std::max(marqueeStart.x, marqueeEnd.x), std::max(marqueeStart.y, marqueeEnd.y));
            drawList->PushClipRect(viewportImageMin, viewportImageMax, true);
            drawList->AddRectFilled(low, high, StyleColor(parent->preferences.style.selectionBox, 0.18f));
            drawList->AddRect(low, high, StyleColor(parent->preferences.style.selectionBox));
            drawList->PopClipRect();
        }

        viewportPos = ImGui::GetWindowPos();

        ImGui::SameLine();

        if(!gameView && parent->settings.showGizmos)
            DrawViewGizmo();
        else
            isUsingViewGizmo = false;

        uiHovered = ImGui::IsAnyItemHovered();
    
        ImGui::End();

    }

    void ViewportWindow::SetParentWindow(Core::EditorMainWindow *parent)
    {
        this->parent = parent;

        cameraActor = Engine::Core::Object::CreateWithContext<Engine::Objects::Actor>(&Engine::Core::GetEngine(), "[EDITOR] Camera", &Engine::Core::GetEngine());
        cameraActor->AddComponent<Engine::Objects::Components::Camera>();
        int width = Engine::Core::GetEngine().GetWindow()->GetFramebufferWidth();
        int height = Engine::Core::GetEngine().GetWindow()->GetFramebufferHeight();
        cameraActor->GetComponent<Engine::Objects::Components::Camera>()->Init(width, height, 0.1f, 100.0f, 60, false, 10);
        Engine::Core::GetEngine().GetCameraManager()->AddCamera(cameraActor->GetID(), cameraActor->GetComponent<Engine::Objects::Components::Camera>());
        Engine::Core::GetEngine().GetCameraManager()->SetActiveCamera(cameraActor->GetID());

        cameraActor->transform->SetPosition(glm::vec3(10, 0, 0));

        camera = cameraActor->GetComponent<Engine::Objects::Components::Camera>();

        camera->UpdateMatrix();
    }

    void ViewportWindow::DrawToolbar()
    {
        ImGui::SetCursorPos(Px(10, 0));

        float toolbarWidth = ImGui::GetContentRegionAvail().x;

        DrawViewportModeSelector();
        ImGui::SameLine();

        const char* items[2] = { ICON_LC_LOCATE " Local  ", ICON_LC_EARTH " World  " };
        static int item_selected_idx = 0;
        const char* combo_preview_value = items[item_selected_idx];
        if (ImGui::BeginCombo("##GizmoSpace", combo_preview_value, ImGuiComboFlags_WidthFitPreview))
        {
            for (int n = 0; n < IM_ARRAYSIZE(items); n++)
            {
                const bool is_selected = (item_selected_idx == n);
                if (ImGui::Selectable(items[n], is_selected))
                    item_selected_idx = n;
                if (is_selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }

        currentGizmoMode = (item_selected_idx == 0) ? ImGuizmo::LOCAL : ImGuizmo::WORLD;

        ImGui::SameLine();

        auto DrawGizmoButton = [&](const char* icon, ImGuizmo::OPERATION op)
        {
            bool selected = (currentGizmoOp == op);
            if (selected) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::Button(icon)) currentGizmoOp = op;
            if (selected) ImGui::PopStyleColor();
        };

        DrawGizmoButton(ICON_LC_MOVE, ImGuizmo::TRANSLATE);
        ImGui::SameLine();
        DrawGizmoButton(ICON_LC_REFRESH_CW, ImGuizmo::ROTATE);
        ImGui::SameLine();
        DrawGizmoButton(ICON_LC_SCALING, ImGuizmo::SCALE);

        ImGui::SameLine(0.0f, ImGui::GetStyle().ItemSpacing.x * 3.0f);
        DrawSnapControls();

        DrawPluginToolbar();

        ImGui::SameLine();

        float playButtonWidth = ImGui::CalcTextSize(ICON_LC_PLAY).x + ImGui::GetStyle().FramePadding.x * 2;
        float centerX = std::max(0.0f, (toolbarWidth - playButtonWidth) / 2.0f);
        ImGui::SetCursorPosX(std::max(centerX, ImGui::GetCursorPosX()));

        if (Engine::Core::GetEngine().IsInPlayMode())
        {
            if (ImGui::Button(ICON_LC_SQUARE)){
                Engine::Core::GetEngine().SetPlayMode(false);
                Engine::Core::GetEngine().GetCameraManager()->SetActiveCamera(cameraActor->GetID());
            }
        }
        else
        {
            if (ImGui::Button(ICON_LC_PLAY))
                parent->RequestPlay();
        }

        
        ImGui::SameLine();
        
        float frameStatsWidth = ImGui::CalcTextSize(ICON_LC_CHART_PIE).x + ImGui::GetStyle().FramePadding.x * 2;
        float cameraWidth = ImGui::CalcTextSize(ICON_LC_CAMERA).x + ImGui::GetStyle().FramePadding.x * 2;
        float eyeWidth = ImGui::CalcTextSize(ICON_LC_EYE_OFF).x + ImGui::GetStyle().FramePadding.x * 2;
        float raytraceWidth = ImGui::CalcTextSize(ICON_LC_APERTURE).x + ImGui::GetStyle().FramePadding.x * 2;
        float rightX = toolbarWidth - (frameStatsWidth + cameraWidth + eyeWidth + raytraceWidth + Px(16));
        ImGui::SetCursorPosX(rightX);

        {
            if(showFrameStats)
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            else
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_Button));
            if(ImGui::Button(ICON_LC_CHART_PIE))
                showFrameStats = !showFrameStats;
            ImGui::PopStyleColor();

            if(showFrameStats)
            {
                ShowFrameStats();
            }
        }

        ImGui::SameLine();

        {
            if(showCamSettings)
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            else
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_Button));
            if(ImGui::Button(ICON_LC_CAMERA))
                showCamSettings = !showCamSettings;
            ImGui::PopStyleColor();

            if(showCamSettings)
            {
                ShowCamSettings();
            }
        }

        ImGui::SameLine();

        {
            if(showViewportVisibility)
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            else
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_Button));
            if(ImGui::Button(showViewportVisibility ? ICON_LC_EYE : ICON_LC_EYE_OFF))
                showViewportVisibility = !showViewportVisibility;
            ImGui::PopStyleColor();

            if(showViewportVisibility)
            {
                ShowViewportVisSettings();
            }
        }

        ImGui::SameLine();

        {
            if(showRaytraceSettings)
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            else
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_Button));
            if(ImGui::Button(ICON_LC_APERTURE))
                showRaytraceSettings = !showRaytraceSettings;
            ImGui::PopStyleColor();

            if(ImGui::IsItemHovered())
                ImGui::SetTooltip("Offline raytrace");

            if(showRaytraceSettings)
            {
                ShowRaytraceSettings();
            }
        }
    }

    void ViewportWindow::DrawViewGizmo(){
        ImVec2 gizmoPos = ImGui::GetCursorScreenPos();
        gizmoPos.x -= Px(128);

        ImOGuizmo::SetRect(gizmoPos.x, gizmoPos.y, Px(120.0f));

        static glm::mat4 gizmoProj = glm::perspective(glm::radians(90.0f), 4/3.0f, 0.01f, 1000.0f);

        auto cam = Engine::Core::GetEngine().GetCameraManager()->GetActiveCamera();

        glm::mat4 view = cam->GetView();

        {
            const Editor::Core::ViewportStyle& style = parent->preferences.style;
            auto back = [](const glm::vec4& color) { return StyleColor(glm::vec4(color.r * 0.6f, color.g * 0.6f, color.b * 0.6f, color.a)); };
            ImOGuizmo::config.xCircleFrontColor = StyleColor(style.axisX);
            ImOGuizmo::config.xCircleBackColor = back(style.axisX);
            ImOGuizmo::config.yCircleFrontColor = StyleColor(style.axisY);
            ImOGuizmo::config.yCircleBackColor = back(style.axisY);
            ImOGuizmo::config.zCircleFrontColor = StyleColor(style.axisZ);
            ImOGuizmo::config.zCircleBackColor = back(style.axisZ);
        }

        int axis = ImOGuizmo::DrawGizmo(glm::value_ptr(view), glm::value_ptr(gizmoProj), 0.1f);
        if(axis != -1 && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
            glm::vec3 euler;
            switch(axis)
            {
                case 0: euler = glm::vec3(0, 90, 0); break;
                case 1: euler = glm::vec3(-90, 0, 0); break;
                case 2: euler = glm::vec3(0, 180, 0); break;
                case 3: euler = glm::vec3(0, -90, 0); break;
                case 4: euler = glm::vec3(90, 0, 0); break;
                case 5: euler = glm::vec3(0, 0, 0); break;
            }
            cam->parent->transform->SetRotation(glm::quat(glm::radians(euler)));

            pitch = euler.x;
            yaw = euler.y;

            isUsingViewGizmo = true;
        }
        else if(axis != -1 && ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            isUsingViewGizmo = true;
        }
        else{
            isUsingViewGizmo = false;
        }
    }

    void ViewportWindow::DrawObjectGizmo()
    {
        auto selected = parent->GetSelectedActor();
        if (!selected)
            return;

        if (cameraActor && cameraActor->transform && selected->transform->GetFrame() != cameraActor->transform->GetFrame())
            return;
            
        auto cam = Engine::Core::GetEngine().GetCameraManager()->GetActiveCamera();

        ImGuizmo::SetDrawlist();
        ImGuizmo::SetOrthographic(cam->IsOrthographic());

        ImVec2 imageSize = ImVec2(
            viewportImageMax.x - viewportImageMin.x,
            viewportImageMax.y - viewportImageMin.y
        );

        ImGuizmo::SetRect(
            viewportImageMin.x,
            viewportImageMin.y,
            imageSize.x,
            imageSize.y
        );
        glm::mat4 view = cam->GetView();
        glm::mat4 proj = cam->GetGizmoProjection();

        // ImGuizmo works in world space (driven by the camera's world view matrix). Give it the actor's world matrix and convert back to local on write.
        glm::mat4 transform = selected->transform->GetWorldMatrix();
        const glm::mat4 transformBefore = transform;

        // Far from the origin view and object translations are huge floats that nearly cancel and the gizmo jumps. Give ImGuizmo a camera at the origin and the object relative to it (subtract in double, add the camera position back).
        glm::dvec3 gizmoOffset(0.0);
        if (cameraActor && cameraActor->transform)
        {
            gizmoOffset = glm::dvec3(cameraActor->transform->GetWorldPosition());
            view[3] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            transform[3] = glm::vec4(glm::vec3(glm::dvec3(transform[3]) - gizmoOffset), transform[3].w);
        }

        // nullptr = free movement. Translate reads one step per axis, rotate (degrees) and scale read only the first component.
        const auto& settings = parent->settings;
        float snapValues[3] = { 0.0f, 0.0f, 0.0f };
        const float* snap = nullptr;

        auto ApplySnap = [&](bool enabled, float step)
        {
            if (!enabled)
                return;
            snapValues[0] = snapValues[1] = snapValues[2] = step;
            snap = snapValues;
        };

        switch (currentGizmoOp)
        {
            case ImGuizmo::TRANSLATE: ApplySnap(settings.snapLocation, settings.locationSnap); break;
            case ImGuizmo::ROTATE:    ApplySnap(settings.snapRotation, settings.rotationSnap); break;
            case ImGuizmo::SCALE:     ApplySnap(settings.snapScale,    settings.scaleSnap);    break;
            default: break;
        }

        {
            const Editor::Core::ViewportStyle& style = parent->preferences.style;
            ImGuizmo::Style& gizmoStyle = ImGuizmo::GetStyle();
            const glm::vec4 axes[3] = { style.axisX, style.axisY, style.axisZ };
            for (int axis = 0; axis < 3; ++axis)
            {
                gizmoStyle.Colors[ImGuizmo::DIRECTION_X + axis] = ImVec4(axes[axis].r, axes[axis].g, axes[axis].b, 1.0f);
                gizmoStyle.Colors[ImGuizmo::PLANE_X + axis] = ImVec4(axes[axis].r, axes[axis].g, axes[axis].b, 0.38f);
            }
            gizmoStyle.Colors[ImGuizmo::SELECTION] = ImVec4(style.gizmoSelection.r, style.gizmoSelection.g, style.gizmoSelection.b, style.gizmoSelection.a);
            gizmoStyle.Colors[ImGuizmo::ROTATION_USING_BORDER] = ImVec4(style.gizmoSelection.r, style.gizmoSelection.g, style.gizmoSelection.b, 1.0f);
            gizmoStyle.Colors[ImGuizmo::ROTATION_USING_FILL] = ImVec4(style.gizmoSelection.r, style.gizmoSelection.g, style.gizmoSelection.b, 0.5f);

            const ImGuizmo::Style defaults;
            gizmoStyle.TranslationLineThickness = Px(defaults.TranslationLineThickness);
            gizmoStyle.TranslationLineArrowSize = Px(defaults.TranslationLineArrowSize);
            gizmoStyle.RotationLineThickness = Px(defaults.RotationLineThickness);
            gizmoStyle.RotationOuterLineThickness = Px(defaults.RotationOuterLineThickness);
            gizmoStyle.ScaleLineThickness = Px(defaults.ScaleLineThickness);
            gizmoStyle.ScaleLineCircleSize = Px(defaults.ScaleLineCircleSize);
            gizmoStyle.HatchedAxisLineThickness = Px(defaults.HatchedAxisLineThickness);
            gizmoStyle.CenterCircleSize = Px(defaults.CenterCircleSize);
        }

        ImGuizmo::Manipulate(
            glm::value_ptr(view),
            glm::value_ptr(proj),
            currentGizmoOp,
            currentGizmoMode,
            glm::value_ptr(transform),
            nullptr,
            snap
        );

        if (ImGuizmo::IsUsing() && !gizmoActive)
        {
            gizmoActive = true;

            auto& stack = Commands::CommandStack::Get();

            gizmoTargets.clear();
            for (const auto& actor : Commands::Actions::TopLevel(parent->GetSelectedActors()))
            {
                if (!actor->transform || actor->transform->GetFrame() != selected->transform->GetFrame())
                    continue;
                gizmoTargets.push_back({ actor, actor->transform->GetWorldMatrix() });
            }

            gizmoStartMatrix = transformBefore;
            gizmoStartMatrix[3] = glm::vec4(glm::vec3(glm::dvec3(gizmoStartMatrix[3]) - gizmoOffset), gizmoStartMatrix[3].w);

            stack.Begin(gizmoTargets.size() > 1 ? "Transform Objects" : "Transform Object");

            for (const auto& target : gizmoTargets)
            {
                FieldInfo* positionField = target.actor->transform->GetDescriptor()->fields[0];
                FieldInfo* rotationField = target.actor->transform->GetDescriptor()->fields[1];
                FieldInfo* scaleField    = target.actor->transform->GetDescriptor()->fields[2];

                stack.Add(std::make_unique<Commands::ModifyFieldCommand>(target.actor->transform, positionField));
                stack.Add(std::make_unique<Commands::ModifyFieldCommand>(target.actor->transform, rotationField));
                stack.Add(std::make_unique<Commands::ModifyFieldCommand>(target.actor->transform, scaleField));
            }
        }

        if (ImGuizmo::IsUsing()) {
            const bool onlyPrimary = gizmoTargets.size() == 1 && gizmoTargets[0].actor == selected;

            if (onlyPrimary)
            {
                transform[3] = glm::vec4(glm::vec3(glm::dvec3(transform[3]) + gizmoOffset), transform[3].w);
                selected->transform->SetFromWorldMatrix(transform);
            }
            else
            {
                const glm::mat4 delta = transform * glm::inverse(gizmoStartMatrix);

                for (const auto& target : gizmoTargets)
                {
                    glm::mat4 relative = target.startWorld;
                    relative[3] = glm::vec4(glm::vec3(glm::dvec3(relative[3]) - gizmoOffset), relative[3].w);

                    glm::mat4 moved = delta * relative;
                    moved[3] = glm::vec4(glm::vec3(glm::dvec3(moved[3]) + gizmoOffset), moved[3].w);
                    target.actor->transform->SetFromWorldMatrix(moved);
                }
            }
        }

        if (!ImGuizmo::IsUsing() && gizmoActive) {
            Commands::CommandStack::Get().End();
            gizmoActive = false;
            gizmoTargets.clear();

            if (auto* world = Engine::Core::GetEngine().GetWorldManager()->GetWorldAt(0))
                world->SetDirty(true);
        }
    }

    void ViewportWindow::FocusSelected()
    {
        auto selected = parent ? parent->GetSelectedActor() : nullptr;
        auto* world = Engine::Core::GetEngine().GetWorldManager()->GetWorldAt(0);
        if (!selected || !world || !cameraActor)
            return;

        bool jumpToTarget = false;

        // Far from the origin a float step is huge (1e23 m at 1e30), so the camera would land inside the object. A root actor is placed in a nearby frame (Transform::PlaceAt), its world place does not change.
        if (!std::dynamic_pointer_cast<Engine::Objects::Actor>(selected->GetParent()))
        {
            const Engine::Core::WorldPosition where = selected->transform->GetWorldCoords();
            selected->transform->PlaceAt(where);
            world->SetDirty(true);
        }

        {
            const Engine::Core::FrameId objectFrame = selected->transform->GetFrame();
            if (cameraActor->transform->GetFrame() != objectFrame)
            {
                const Engine::Core::WorldPosition where = cameraActor->transform->GetWorldCoords();
                cameraActor->transform->frame = objectFrame;
                cameraActor->transform->SetWorldCoords(where);
                const glm::vec3 now = cameraActor->transform->GetPosition();
                jumpToTarget = !std::isfinite(now.x) || glm::length(now) > 1.0e6f;
            }
        }

        std::unordered_set<uint32_t> focusIds;
        glm::vec3 center(0.0f);
        int focusCount = 0;
        for (const auto& actor : Commands::Actions::TopLevel(parent->GetSelectedActors()))
        {
            if (!actor->transform)
                continue;
            const auto hierarchy = CollectHierarchyIDs(actor);
            focusIds.insert(hierarchy.begin(), hierarchy.end());
            center += actor->transform->GetWorldPosition();
            ++focusCount;
        }
        center = focusCount > 0 ? center / static_cast<float>(focusCount) : selected->transform->GetWorldPosition();

        glm::vec3 boundsMin, boundsMax;
        float radius = 1.0f;

        if (ComputeHierarchyBounds(world, focusIds, boundsMin, boundsMax))
        {
            center = (boundsMin + boundsMax) * 0.5f;
            radius = std::max(glm::length(boundsMax - boundsMin) * 0.5f, 0.1f);
        }

        float distance;
        if (camera->IsOrthographic())
        {
            *camera->GetOrthoSize() = radius * 1.1f;
            distance = radius * 2.0f;
        }
        else
        {
            float aspect = viewportSize.y > 0.0f ? viewportSize.x / viewportSize.y : 1.0f;
            float halfV = glm::radians(*camera->GetFOV()) * 0.5f;
            float halfH = std::atan(std::tan(halfV) * aspect);
            distance = radius / std::sin(std::min(halfV, halfH)) * 1.1f;
        }

        const glm::vec3 target = center - cameraActor->transform->GetForward() * distance;
        // Overflowed bounds (actor near FLT_MAX) give inf or NaN, moving the camera there would break the view for good.
        if (!std::isfinite(target.x) || !std::isfinite(target.y) || !std::isfinite(target.z) || !std::isfinite(radius))
            return;

        focusTarget = target;
        focusAnimating = !jumpToTarget;
        if (jumpToTarget)
            cameraActor->transform->SetPosition(target);
    }

    void ViewportWindow::SnapSelectedToFloor()
    {
        auto selected = parent ? parent->GetSelectedActor() : nullptr;
        auto* world = Engine::Core::GetEngine().GetWorldManager()->GetWorldAt(0);
        if (!selected || !world)
            return;

        const auto actors = Commands::Actions::TopLevel(parent->GetSelectedActors());

        std::unordered_set<uint32_t> allIds;
        for (const auto& actor : actors)
        {
            const auto hierarchy = CollectHierarchyIDs(actor);
            allIds.insert(hierarchy.begin(), hierarchy.end());
        }

        JPH::IgnoreMultipleBodiesFilter ignoreSelf;
        auto* idManager = Engine::Core::GetEngine().GetObjectIDManager();
        for (uint32_t id : allIds)
        {
            auto actor = std::dynamic_pointer_cast<Engine::Objects::Actor>(idManager->GetObjectFromID(Engine::Core::ObjectID(id)));
            if (!actor)
                continue;
            for (auto& body : actor->GetComponents<Engine::Objects::Components::PhysicsBody>())
                if (!body->GetBodyID().IsInvalid())
                    ignoreSelf.IgnoreBody(body->GetBodyID());
        }

        // Start a hair above the bottom so an object already resting on the floor still finds it.
        const float startOffset = 0.01f;
        const float maxDistance = 10000.0f;

        auto& stack = Commands::CommandStack::Get();
        stack.Begin("Snap To Floor");

        for (const auto& actor : actors)
        {
            if (!actor->transform)
                continue;

            auto ids = CollectHierarchyIDs(actor);

            glm::vec3 boundsMin, boundsMax;
            glm::vec3 origin = actor->transform->GetWorldPosition();
            if (ComputeHierarchyBounds(world, ids, boundsMin, boundsMax))
                origin = glm::vec3((boundsMin.x + boundsMax.x) * 0.5f, boundsMin.y, (boundsMin.z + boundsMax.z) * 0.5f);

            origin.y += startOffset;

            Engine::Physics::RaycastRequest request{glm::dvec3(origin), glm::vec3(0, -1, 0), maxDistance};
            request.bodyFilter = &ignoreSelf;
            Engine::Physics::RaycastResult hit = Engine::Core::GetEngine().GetPhysicsManager()->RayCast(request);
            float floorDistance = hit.hit ? hit.hitDistance : FLT_MAX;

            for (auto& modelEntry : world->Ext<Engine::Rendering::RenderWorldData>().models)
            {
                auto& modelComp = modelEntry.second;
                if (!modelComp || !modelComp->parent || allIds.count(modelComp->parent->GetID().GetAsInt()))
                    continue;
                if (modelComp->parent->HasComponent<Engine::Objects::Components::PhysicsBody>())
                    continue;

                auto mesh = modelComp->GetMesh();
                if (!mesh || mesh->GetBoundsMin().x > mesh->GetBoundsMax().x)
                    continue;

                glm::vec3 worldMin, worldMax;
                ComputeWorldBounds(mesh->GetBoundsMin(), mesh->GetBoundsMax(),
                                   modelComp->parent->transform->GetWorldMatrix(), worldMin, worldMax);

                bool underneath = origin.x >= worldMin.x && origin.x <= worldMax.x &&
                                  origin.z >= worldMin.z && origin.z <= worldMax.z &&
                                  worldMax.y <= origin.y;
                if (underneath)
                    floorDistance = std::min(floorDistance, origin.y - worldMax.y);
            }

            if (floorDistance > maxDistance)
                continue;

            float drop = floorDistance - startOffset;
            if (std::abs(drop) < 1e-5f)
                continue;

            stack.Add(std::make_unique<Commands::ModifyFieldCommand>(
                actor->transform, actor->transform->GetDescriptor()->fields[0]));

            glm::mat4 worldMatrix = actor->transform->GetWorldMatrix();
            worldMatrix[3].y -= drop;
            actor->transform->SetFromWorldMatrix(worldMatrix);
        }

        stack.End();
        world->SetDirty(true);
    }

    void ViewportWindow::HandleAssetDrop()
    {
        if (!ImGui::BeginDragDropTarget())
            return;

        std::vector<std::string> dropped = DragDrop::AcceptAssetDragDropPayload();
        if (!dropped.empty())
        {
            auto world = Engine::Core::GetEngine().GetWorldManager()->GetWorldAt(0);
            if (world)
            {
                ImVec2 mouse = ImGui::GetMousePos();
                float localX = mouse.x - viewportImageMin.x;
                float localY = mouse.y - viewportImageMin.y;

                glm::vec3 nearPoint, dir;
                camera->ScreenRay(localX, localY, nearPoint, dir);

                Engine::Physics::RaycastResult hit = Engine::Core::GetEngine().GetPhysicsManager()->RayCast({nearPoint, dir, 10000.0f});
                glm::vec3 spawnPos = nearPoint + dir * (hit.hit ? hit.hitDistance : 15.0f);

                // A plugin drop hook can take the drop (slot "viewport") before the editor spawns anything
                Engine::Plugins::EditorDropEvent dropEvent;
                dropEvent.slot = 0;
                dropEvent.hasPosition = true;
                dropEvent.position[0] = spawnPos.x;
                dropEvent.position[1] = spawnPos.y;
                dropEvent.position[2] = spawnPos.z;
                dropEvent.assets = dropped;
                if (DispatchPluginDrop(dropEvent))
                {
                    ImGui::EndDragDropTarget();
                    return;
                }

                std::shared_ptr<Engine::Objects::Actor> lastSpawned;

                auto& history = Commands::CommandStack::Get();
                history.Begin("Place Actors");

                for (const auto& nameInProject : dropped)
                {
                    const auto type = Engine::Filesystem::Path(nameInProject).GetExtensionType();
                    if (type == Engine::Filesystem::Type::T_PREFAB)
                    {
                        if (auto instance = Commands::Actions::PlacePrefab(nameInProject, &spawnPos))
                            lastSpawned = instance;
                        continue;
                    }

                    if (type != Engine::Filesystem::Type::T_MODEL)
                        continue;

                    auto actor = Engine::Core::Object::CreateWithContext<Engine::Objects::Actor>(
                        &Engine::Core::GetEngine(),
                        Engine::Filesystem::Path(nameInProject).GetFilename(false),
                        &Engine::Core::GetEngine());

                    world->AddActor(actor);
                    actor->transform->SetPosition(spawnPos);

                    auto model = actor->AddComponent<Engine::Objects::Components::Model>();
                    if (model)
                        model->SetMesh(nameInProject);

                    lastSpawned = actor;
                    Commands::Actions::RecordCreated(actor, "Place Actor");
                }

                history.End();

                if (lastSpawned && parent)
                    parent->SetSelectedActor(lastSpawned);
            }
        }

        ImGui::EndDragDropTarget();
    }

    void ViewportWindow::ShowFrameStats(){

        ImGui::Begin("Statistics", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize);

        Engine::Debugging::MinimalStatistics stats = Engine::Core::GetEngine().GetProfiler()->GetStats();
        static Engine::Core::Platform::SystemInfos system;
        
        if(ImGui::GetFrameCount() % 5 == 0)
        {
            system = Engine::Core::GetEngine().GetWindow()->GetSystemInfos();
        }

        ImGui::Text("Sounds: %d", stats.sounds);

        ImGui::Separator();

        ImGui::Text("Frame Time: %.2f ms (%.1f FPS)", stats.frameTimeMs, stats.fps);
        ImGui::Text("Draw Calls: %d", stats.cmds);
        ImGui::Text("Primitives: %d", stats.primitives);
        ImGui::Text("Vertices: %d", stats.vertices);
        ImGui::Text("RAM Usage: %.1f MB", stats.ramUsageMB);
        ImGui::Text("GPU Memory: %.1f MB", stats.gpuMemoryMB);

        ImGui::Separator();

        ImGui::Text("Actors: %d", stats.actors);
        ImGui::Text("Lights: %d", stats.lights);

        ImGui::Separator();

        std::string text = "Renderer : " + system.gpu_renderer;
        TextEllipsis(text.c_str());
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%s", system.gpu_renderer.c_str());
        }

        ImGui::End();
    }

    void ViewportWindow::ShowCamSettings(){
        
        ImGui::Begin("Scene Camera", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize);
        std::shared_ptr<Engine::Objects::Components::Camera> cam = cameraActor->GetComponent<Engine::Objects::Components::Camera>();

        ImGui::Text("Camera width : %f px", cam->GetSize().x);
        ImGui::Text("Camera height : %f px", cam->GetSize().y);

        ImGui::Separator();

        Core::CameraPreferences& prefs = parent->preferences.camera;

        const Core::PreferenceRange speedRange = PREFERENCE_RANGE(Core::CameraPreferences, speed);
        const Core::PreferenceRange sensitivityRange = PREFERENCE_RANGE(Core::CameraPreferences, mouseSensitivity);
        const Core::PreferenceRange nearRange = PREFERENCE_RANGE(Core::CameraPreferences, nearPlane);
        const Core::PreferenceRange farRange = PREFERENCE_RANGE(Core::CameraPreferences, farPlane);
        const Core::PreferenceRange fovRange = PREFERENCE_RANGE(Core::CameraPreferences, fieldOfView);

        ImGui::DragFloat("Camera speed", &prefs.speed, 0.1f, speedRange.min, speedRange.max, "%.1f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::DragFloat("Mouse sensitivity", &prefs.mouseSensitivity, 0.002f, sensitivityRange.min, sensitivityRange.max, "%.3f", ImGuiSliderFlags_AlwaysClamp);

        ImGui::Separator();

        ImGui::DragFloat("Near plane", &prefs.nearPlane, 0.005f, nearRange.min, nearRange.max, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::DragFloat("Far plane", &prefs.farPlane, 1.0f, farRange.min, farRange.max, "%.0f", ImGuiSliderFlags_AlwaysClamp);
        prefs.farPlane = std::max(prefs.farPlane, prefs.nearPlane + 0.01f);

        ImGui::Checkbox("Ortho ?", &cam->orthographic);

        if(cam->IsOrthographic()){
            ImGui::SliderFloat("Ortho size", cam->GetOrthoSize(), 1.0f, 100.0f);
        }
        else{
            ImGui::SliderFloat("FOV", &prefs.fieldOfView, fovRange.min, fovRange.max, "%.0f deg", ImGuiSliderFlags_AlwaysClamp);
        }

        ImGui::End();
    }

    void ViewportWindow::ShowViewportVisSettings()
    {
        ImGui::Begin("Visibility", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::Separator();

        ImGui::Checkbox("Show Outlines ?", &parent->settings.showOutlines);
        ImGui::Checkbox("Show Gizmos ?", &parent->settings.showGizmos);

        ImGui::Checkbox("Show DDGI Gizmos ?", &parent->settings.showDDGIGizmos);

        ImGui::Checkbox("Show Physics Shapes ?", &parent->settings.showPhysicsShapes);

        ImGui::Checkbox("Show Billboards ?", &parent->settings.showBillboards);

        ImGui::Separator();

        ImGui::Checkbox("Show Grid ?", &parent->settings.showGrid);
        if (parent->settings.showGrid)
        {
            ImGui::Indent();
            ImGui::Checkbox("X axis", &parent->settings.showGridX);
            ImGui::SameLine();
            ImGui::Checkbox("Y axis", &parent->settings.showGridY);
            ImGui::SameLine();
            ImGui::Checkbox("Z axis", &parent->settings.showGridZ);
            ImGui::Unindent();
        }

        ImGui::Separator();

        ImGui::Checkbox("Show Lighting ?", &parent->settings.showLighting);
        ImGui::Checkbox("Show Shadows ?", &parent->settings.showShadows);

        namespace Rendering = Engine::Rendering;
        static const struct { const char* label; Rendering::ViewMode mode; } viewModes[] = {
            { "Lit", Rendering::ViewMode::Lit },
            { "Unlit", Rendering::ViewMode::Unlit },
            { "Wireframe", Rendering::ViewMode::Wireframe },
            { "Shaded + Wireframe", Rendering::ViewMode::ShadedWireframe },
            { "Normals", Rendering::ViewMode::Normals },
            { "Depth", Rendering::ViewMode::Depth },
            { "UVs", Rendering::ViewMode::UVs },
            { "Global Illumination", Rendering::ViewMode::GlobalIllumination },
            { "SSAO", Rendering::ViewMode::SSAO },
            { "Lightmap UVs", Rendering::ViewMode::LightmapUVs },
            { "Shadow Cascades", Rendering::ViewMode::ShadowCascades },
        };

        const char* currentLabel = "Lit";
        for (auto& vm : viewModes)
            if (vm.mode == parent->settings.viewMode)
                currentLabel = vm.label;

        if (ImGui::BeginCombo("View Mode", currentLabel))
        {
            for (auto& vm : viewModes)
            {
                const bool selected = (vm.mode == parent->settings.viewMode);
                if (ImGui::Selectable(vm.label, selected))
                    parent->settings.viewMode = vm.mode;
                if (selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }

        ImGui::End();
    }

    void ViewportWindow::DrawSnapControls()
    {
        static const float locationSteps[] = { 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 50.0f, 100.0f };
        static const float rotationSteps[] = { 5.0f, 10.0f, 15.0f, 30.0f, 45.0f, 60.0f, 90.0f, 120.0f };
        static const float scaleSteps[]    = { 0.03125f, 0.0625f, 0.125f, 0.25f, 0.5f, 1.0f, 5.0f, 10.0f };

        auto& s = parent->settings;
        bool* enabled = nullptr;
        float* value = nullptr;
        const float* steps = nullptr;
        int stepCount = 0;
        const char* suffix = "";
        const char* tooltip = "";

        switch (currentGizmoOp)
        {
            case ImGuizmo::TRANSLATE:
                enabled = &s.snapLocation; value = &s.locationSnap;
                steps = locationSteps; stepCount = IM_ARRAYSIZE(locationSteps);
                tooltip = "Location snap";
                break;
            case ImGuizmo::ROTATE:
                enabled = &s.snapRotation; value = &s.rotationSnap;
                steps = rotationSteps; stepCount = IM_ARRAYSIZE(rotationSteps);
                suffix = "\xC2\xB0";
                tooltip = "Rotation snap";
                break;
            case ImGuizmo::SCALE:
                enabled = &s.snapScale; value = &s.scaleSnap;
                steps = scaleSteps; stepCount = IM_ARRAYSIZE(scaleSteps);
                tooltip = "Scale snap";
                break;
            default:
                return;
        }

        ImGui::PushID("GizmoSnap");

        // Latch before the click: the button flips *enabled and the pop must match the push.
        const bool wasEnabled = *enabled;
        if (wasEnabled) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (ImGui::Button(ICON_LC_MAGNET)) *enabled = !*enabled;
        if (wasEnabled) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s (%s)", tooltip, *enabled ? "on" : "off");

        ImGui::SameLine(0.0f, Px(2.0f));

        char preview[32];
        snprintf(preview, sizeof(preview), "%g%s", *value, suffix);

        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (*enabled ? 1.0f : 0.6f));
        ImGui::SetNextItemWidth(Px(72.0f));
        if (ImGui::BeginCombo("##SnapValue", preview))
        {
            for (int i = 0; i < stepCount; i++)
            {
                char item[32];
                snprintf(item, sizeof(item), "%g%s", steps[i], suffix);
                const bool selected = (*value == steps[i]);
                if (ImGui::Selectable(item, selected))
                    *value = steps[i];
                if (selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::PopStyleVar();

        ImGui::PopID();
    }

    void ViewportWindow::ShowRaytraceSettings()
    {
        namespace Raytracing = Engine::Rendering::Raytracing;

        ImGui::Begin("Offline Raytrace", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize);

        if (raytracer && raytracer->IsPreparing())
        {
            ImGui::TextWrapped("%s", raytracer->GetStatusMessage().c_str());
            ImGui::TextDisabled("This can take a few seconds on large scenes.");

            if (ImGui::Button(ICON_LC_X " Cancel"))
            {
                raytracer->Cancel();
                raytraceStatusMessage = raytracer->GetStatusMessage();
                raytracer.reset();
            }
        }
        else if (raytracer && raytracer->IsRendering())
        {
            ImGui::ProgressBar(raytracer->GetProgress());
            ImGui::TextWrapped("%s", raytracer->GetStatusMessage().c_str());

            if (ImGui::Button(ICON_LC_X " Cancel"))
            {
                raytracer->Cancel();
                raytraceStatusMessage = raytracer->GetStatusMessage();
                raytracer.reset();
            }
        }
        else
        {
            if (raytracer)
            {
                raytraceStatusMessage = raytracer->GetStatusMessage();
                raytracer.reset();
            }

            int width = (int)raytraceSettings.width;
            if (ImGui::InputInt("Width", &width))
                raytraceSettings.width = (uint32_t)std::max(1, width);

            int height = (int)raytraceSettings.height;
            if (ImGui::InputInt("Height", &height))
                raytraceSettings.height = (uint32_t)std::max(1, height);

            int samples = (int)raytraceSettings.samplesPerPixel;
            if (ImGui::InputInt("Samples per pixel", &samples))
                raytraceSettings.samplesPerPixel = (uint32_t)std::max(1, samples);

            int bounces = (int)raytraceSettings.maxBounces;
            if (ImGui::InputInt("Max bounces", &bounces))
                raytraceSettings.maxBounces = (uint32_t)std::max(1, bounces);

            ImGui::Checkbox("Use the world's sky", &raytraceSettings.useLevelSky);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Rays that leave the scene see the world's skybox (what the viewport draws).\nWithout one, or when this is off, they see the flat colour below.");

            ImGui::BeginDisabled(raytraceSettings.useLevelSky);
            ImGui::ColorEdit3("Sky color", &raytraceSettings.skyColor.x);
            ImGui::EndDisabled();

            ImGui::DragFloat("Firefly clamp", &raytraceSettings.fireflyClamp, 0.5f, 0.0f, 1000.0f, raytraceSettings.fireflyClamp > 0.0f ? "%.1f" : "off");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Limits the brightness one sample may carry, so a rare very bright path doesn't leave a white speck.\n0 = off.");

            ImGui::Separator();

            ImGui::InputText("Output file", raytraceOutputPath, sizeof(raytraceOutputPath));
            ImGui::TextDisabled("Relative to the project's resources folder. Saved as linear HDR (.hdr).");

            ImGui::Separator();

            const Engine::Rendering::RenderSnapshot& scene = Engine::Core::GetEngine().GetRenderContext()->GetSnapshot();
            bool canRender = scene.camera.valid;

            ImGui::BeginDisabled(!canRender);
            if (ImGui::Button(ICON_LC_APERTURE " Render"))
            {
                std::string filename = raytraceOutputPath[0] != '\0' ? raytraceOutputPath : "render.hdr";
                auto outputPath = Engine::Filesystem::Path(
                    Engine::Core::GetEngine().GetFileManager()->GetProjectRoot().full + "/" + filename, true);

                raytraceStatusMessage.clear();

                auto newRaytracer = std::make_unique<Raytracing::Raytracer>();
                if (newRaytracer->Start(scene, scene.camera, raytraceSettings, outputPath))
                    raytracer = std::move(newRaytracer);
                else
                    raytraceStatusMessage = newRaytracer->GetStatusMessage();
            }
            ImGui::EndDisabled();

            if (!canRender)
                ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "Need a loaded world and an active camera.");
        }

        if (!raytraceStatusMessage.empty())
            ImGui::TextWrapped("%s", raytraceStatusMessage.c_str());

        ImGui::End();
    }

    void ViewportWindow::UpdatePluginTool(bool gameView)
    {
        if (!pluginToolActive || gameView || !camera || !cameraActor)
            return;

        const ImGuiIO& io = ImGui::GetIO();
        const bool hovered = viewportHovered && !uiHovered && !ImGuizmo::IsUsing() && !isUsingViewGizmo;

        // A stroke belongs to the tool from the press over the image to the release, wherever the cursor goes in between
        constexpr uint32_t kButtonBits[3] = { SHARD_VIEWPORT_BUTTON_LEFT, SHARD_VIEWPORT_BUTTON_RIGHT, SHARD_VIEWPORT_BUTTON_MIDDLE };
        constexpr int kImGuiButtons[3] = { ImGuiMouseButton_Left, ImGuiMouseButton_Right, ImGuiMouseButton_Middle };
        uint32_t held = 0, pressed = 0, released = 0;
        for (int i = 0; i < 3; ++i)
        {
            const uint32_t bit = kButtonBits[i];
            const int button = kImGuiButtons[i];
            if (hovered && ImGui::IsMouseClicked(button, false))
            {
                pluginToolStroke |= bit;
                pressed |= bit;
            }
            if (!(pluginToolStroke & bit))
                continue;
            if (ImGui::IsMouseDown(button))
                held |= bit;
            else
            {
                pluginToolStroke &= ~bit;
                released |= bit;
            }
        }

        const float localX = io.MousePos.x - viewportImageMin.x;
        const float localY = io.MousePos.y - viewportImageMin.y;
        glm::vec3 nearPoint, direction;
        camera->ScreenRay(localX, localY, nearPoint, direction);
        const glm::dvec3 origin = cameraActor->transform->GetWorldPositionD();
        // ScreenRay answers in the camera's reference frame, the plugin works in the root one
        const glm::dquat frameToRoot = cameraActor->transform->GetWorldRotationD() * glm::inverse(glm::dquat(cameraActor->transform->GetWorldRotationQuat()));
        direction = glm::vec3(frameToRoot * glm::dvec3(direction));

        ShardViewportInput input{};
        input.structSize = sizeof(input);
        input.hovered = hovered ? 1u : 0u;
        input.ray_origin[0] = origin.x; input.ray_origin[1] = origin.y; input.ray_origin[2] = origin.z;
        input.ray_direction[0] = direction.x; input.ray_direction[1] = direction.y; input.ray_direction[2] = direction.z;
        input.mouse[0] = localX; input.mouse[1] = localY;
        input.mouse_delta[0] = io.MouseDelta.x; input.mouse_delta[1] = io.MouseDelta.y;
        input.viewport_size[0] = viewportSize.x; input.viewport_size[1] = viewportSize.y;
        input.scroll = hovered ? io.MouseWheel : 0.0f;
        input.buttons = held;
        input.pressed = pressed;
        input.released = released;
        input.modifiers = (io.KeyCtrl ? SHARD_VIEWPORT_MOD_CTRL : 0u) | (io.KeyShift ? SHARD_VIEWPORT_MOD_SHIFT : 0u) | (io.KeyAlt ? SHARD_VIEWPORT_MOD_ALT : 0u);
        input.delta_time = io.DeltaTime;

        RunPluginViewportTool(input);

        const float low[2] = { viewportImageMin.x, viewportImageMin.y }, high[2] = { viewportImageMax.x, viewportImageMax.y };
        DrawPluginViewportTool(RootViewProjection(*camera, *cameraActor), origin, low, high, input);
    }

    void ViewportWindow::ProcessInputs()
    {
        Engine::Core::Platform::IInput* input = Engine::Core::GetEngine().GetInputManager();

        bool isDragging = !firstClick;

        if (!viewportFocused && isDragging) {
            input->SetCursorVisibility(Engine::Core::Platform::CursorVisibility::Visible);
            firstClick = true;
            isDragging = false;
        }

        bool canStartInteraction = cameraActor && viewportHovered && !uiHovered && !ImGuizmo::IsUsing() && !isUsingViewGizmo;

        const bool gameView = parent && parent->IsGameView();

        if (HandleMarquee(canStartInteraction && !isDragging && !gameView && !pluginToolActive))
            return;

        // The left button is a plugin tool's while one is active : the camera looks with the right one
        const Engine::Input::MouseButton lookButton = pluginToolActive ? Engine::Input::MouseButton::Right : Engine::Input::MouseButton::Left;

        if (!cameraActor || (!isDragging && !canStartInteraction))
            return;

        Engine::Time::TimeManager* time = Engine::Core::GetEngine().GetTimeManager();

        const Core::CameraPreferences& cameraPrefs = parent->preferences.camera;
        const float cameraSpeed = cameraPrefs.speed;

        if (input->IsKeyDown(Engine::Input::Key::W) || input->IsKeyDown(Engine::Input::Key::A) ||
            input->IsKeyDown(Engine::Input::Key::S) || input->IsKeyDown(Engine::Input::Key::D) ||
            input->IsMouseDown(lookButton))
            focusAnimating = false;

        // Under a tool the keys are the tool's too, unless the camera is flying
        const bool moveKeys = !ImGui::GetIO().KeyCtrl && (!pluginToolActive || input->IsMouseDown(lookButton));

        if(moveKeys && input->IsKeyDown(Engine::Input::Key::W)){
            cameraActor->transform->Translate(cameraActor->transform->GetForward() * cameraSpeed * time->GetDeltaTime());
        }
        if(moveKeys && input->IsKeyDown(Engine::Input::Key::A)){
            cameraActor->transform->Translate(glm::normalize(glm::cross(cameraActor->transform->GetForward(), cameraActor->transform->GetUp())) * -cameraSpeed * time->GetDeltaTime());
        }
        if(moveKeys && input->IsKeyDown(Engine::Input::Key::S)){
            cameraActor->transform->Translate(cameraActor->transform->GetForward() * -cameraSpeed * time->GetDeltaTime());
        }
        if(moveKeys && input->IsKeyDown(Engine::Input::Key::D)){
            cameraActor->transform->Translate(glm::normalize(glm::cross(cameraActor->transform->GetForward(), cameraActor->transform->GetUp())) * cameraSpeed * time->GetDeltaTime());
        }
        
        if (input->IsMouseDown(lookButton))
        {
            if (firstClick)
            {
                input->SetCursorVisibility(Engine::Core::Platform::CursorVisibility::Disabled);
                input->GetCursorPos(&lockedMouseX, &lockedMouseY);
                firstClickTime = Engine::Core::GetEngine().GetTimeManager()->CurrentAppTime().seconds;
                firstClick = false;
            }

            double mouseX, mouseY;
            input->GetCursorPos(&mouseX, &mouseY);

            double deltaX = mouseX - lockedMouseX;
            double deltaY = lockedMouseY - mouseY;

            lockedMouseX = mouseX;
            lockedMouseY = mouseY;

            pitch += deltaY * cameraPrefs.mouseSensitivity * (cameraPrefs.invertY ? -1.0f : 1.0f);
            yaw   -= deltaX * cameraPrefs.mouseSensitivity;

            pitch = glm::clamp(pitch, -90.0f, 90.0f);

            glm::quat qPitch = glm::angleAxis(glm::radians(pitch), glm::vec3(1, 0, 0));
            glm::quat qYaw   = glm::angleAxis(glm::radians(yaw),   glm::vec3(0, 1, 0));
            glm::quat rotation = qYaw * qPitch;
            
            cameraActor->transform->SetRotation(rotation);
        }
        if(input->IsMouseUp(lookButton))
        {
            if (!firstClick)
                input->SetCursorVisibility(Engine::Core::Platform::CursorVisibility::Visible);
            firstClick = true;
        }
    
        if(!gameView && !pluginToolActive && input->WasMouseReleased(Engine::Input::MouseButton::Left)){
            
            if(Engine::Core::GetEngine().GetTimeManager()->CurrentAppTime().seconds - firstClickTime > 0.3f){
                return;
            }

            ImVec2 mouse = ImGui::GetMousePos();

            glm::vec2 max = camera->GetSize();
            max.x += viewportImageMin.x;
            max.y += viewportImageMin.y;

            if (mouse.x >= viewportImageMin.x && mouse.x <= max.x &&
                mouse.y >= viewportImageMin.y && mouse.y <= max.y)
            {
                float localX = mouse.x - viewportImageMin.x;
                float localY = mouse.y - viewportImageMin.y;

                ApplyPick(PickActor(localX, localY));
            }
        }

    }
    
    std::shared_ptr<Engine::Objects::Actor> ViewportWindow::PickActor(float localX, float localY)
    {
        Engine::Core::IEngineContext* engine = &Engine::Core::GetEngine();

        glm::vec3 origin, dir;
        camera->ScreenRay(localX, localY, origin, dir);

        // The ray is in the camera's frame, physics works in the root frame. Only ask physics when the camera is there, otherwise every model goes through the bounds test.
        const Engine::Core::ReferenceFrameTree* frames = cameraActor && cameraActor->transform ? cameraActor->transform->GetFrameTree() : nullptr;
        const Engine::Core::FrameId cameraFrame = cameraActor && cameraActor->transform ? cameraActor->transform->GetFrame() : Engine::Core::kRootFrame;
        const bool cameraInRoot = cameraFrame == Engine::Core::kRootFrame;

        Engine::Physics::RaycastResult result;
        if (cameraInRoot)
            result = Engine::Core::GetEngine().GetPhysicsManager()->RayCast({origin, dir, 10000.0f});

        std::shared_ptr<Engine::Objects::Actor> pickedActor = nullptr;
        float pickedDistance = result.hit ? result.hitDistance : 10000.0f;

        // A plugin's collider (terrain, voxels) belongs to no actor : it hides what is behind it and selects nothing
        if (result.hit && result.hitBody)
            pickedActor = result.hitBody->parent;

        // A body the raycast can see is picked through its real collider, whatever its shape (mesh colliders included). A model without one, or whose body queries cannot see (collision Disabled, a mesh collider still missing its model), is tested against its mesh AABB.
        Engine::Physics::CollisionSystem* collision = cameraInRoot ? &Engine::Core::GetEngine().GetPhysicsManager()->Collision() : nullptr;
        auto seenByRaycast = [collision](Engine::Objects::Actor& actor) {
            if (!collision)
                return false;
            for (const auto& body : actor.GetComponents<Engine::Objects::Components::PhysicsBody>())
            {
                const JPH::BodyID id = body->GetBodyID();
                const Engine::Physics::ColliderState* state = id.IsInvalid() ? nullptr : collision->StateOf(id);
                if (state && state->mode != Engine::Collision::Mode::Disabled)
                    return true;
            }
            return false;
        };

        // Models without a queryable body are invisible to the raycast, so test them against mesh AABBs.
        if (auto* world = engine->GetWorldManager()->GetWorldAt(0))
        {
            for (auto& modelEntry : world->Ext<Engine::Rendering::RenderWorldData>().models)
            {
                auto& modelComp = modelEntry.second;

                if (!modelComp || !modelComp->parent)
                    continue;

                if (seenByRaycast(*modelComp->parent))
                    continue;

                auto mesh = modelComp->GetMesh();
                if (!mesh)
                    continue;

                glm::vec3 boundsMin = mesh->GetBoundsMin();
                glm::vec3 boundsMax = mesh->GetBoundsMax();
                if (boundsMin.x > boundsMax.x)
                    continue;

                glm::mat4 worldMatrix = modelComp->parent->transform->GetWorldMatrix();

                const Engine::Core::FrameId modelFrame = modelComp->parent->transform->GetFrame();
                if (frames && modelFrame != cameraFrame)
                    worldMatrix = glm::mat4(frames->GetRelativePose(modelFrame, cameraFrame).ToMatrix()) * worldMatrix;

                glm::vec3 worldMin, worldMax;
                ComputeWorldBounds(boundsMin, boundsMax, worldMatrix, worldMin, worldMax);

                // Inside the bounds the slab test would answer 0 wherever the click landed, so the triangles decide : a room is picked when the ray reaches one of its walls.
                bool cameraInside =
                    origin.x >= worldMin.x && origin.x <= worldMax.x &&
                    origin.y >= worldMin.y && origin.y <= worldMax.y &&
                    origin.z >= worldMin.z && origin.z <= worldMax.z;
                if (cameraInside)
                {
                    float t;
                    if (RayHitsMeshTriangles(*mesh, worldMatrix, origin, dir, pickedDistance, t) && t < pickedDistance)
                    {
                        pickedDistance = t;
                        pickedActor = modelComp->parent;
                    }
                    continue;
                }

                float t;
                if (RayIntersectsAABB(origin, dir, worldMin, worldMax, pickedDistance, t) && t < pickedDistance)
                {
                    pickedDistance = t;
                    pickedActor = modelComp->parent;
                }
            }
        }

        {
            const Engine::Rendering::BillboardPick icon = Engine::Rendering::BillboardRenderer::Pick(
                engine->GetRenderContext()->GetSnapshot(), parent->settings.showBillboards, localX, localY, camera->GetSize().x, camera->GetSize().y);

            if (icon.hit && icon.distance < pickedDistance)
            {
                auto iconActor = std::dynamic_pointer_cast<Engine::Objects::Actor>(
                    engine->GetObjectIDManager()->GetObjectFromID(Engine::Core::ObjectID(icon.objectId)));
                if (iconActor)
                    pickedActor = iconActor;
            }
        }

        return pickedActor;
    }

    void ViewportWindow::ApplyPick(const std::shared_ptr<Engine::Objects::Actor>& actor)
    {
        if (ActorPicker::Active())
        {
            ActorPicker::Submit(actor);
            return;
        }

        const ImGuiIO& io = ImGui::GetIO();

        if (io.KeyCtrl)
        {
            if (actor)
                parent->ToggleSelection(actor);
        }
        else if (io.KeyShift)
        {
            if (actor)
                parent->AddToSelection(actor);
        }
        else
        {
            parent->SetSelectedActor(actor);
        }
    }

    bool ViewportWindow::HandleMarquee(bool canStart)
    {
        const ImGuiIO& io = ImGui::GetIO();
        const ImVec2 mouse = ImGui::GetMousePos();

        if (!marqueePending)
        {
            if (canStart && firstClick && (io.KeyCtrl || io.KeyShift) && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                marqueePending = true;
                marqueeActive = false;
                marqueeStart = mouse;
                marqueeEnd = mouse;
                return true;
            }
            return false;
        }

        if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            marqueeEnd = mouse;

            const float dx = mouse.x - marqueeStart.x;
            const float dy = mouse.y - marqueeStart.y;
            if (!marqueeActive && dx * dx + dy * dy > Px(4.0f) * Px(4.0f))
                marqueeActive = true;
            return true;
        }

        marqueePending = false;

        if (marqueeActive)
        {
            marqueeActive = false;
            SelectInRect(marqueeStart, mouse, io.KeyCtrl);
        }
        else if (camera && mouse.x >= viewportImageMin.x && mouse.x <= viewportImageMax.x &&
                 mouse.y >= viewportImageMin.y && mouse.y <= viewportImageMax.y)
        {
            ApplyPick(PickActor(mouse.x - viewportImageMin.x, mouse.y - viewportImageMin.y));
        }

        return true;
    }

    void ViewportWindow::DrawCameraGizmos()
    {
        using Engine::Objects::Components::Camera;

        const glm::mat4 viewProjection = camera->GetProjection() * camera->GetView();
        const ImVec2 size(viewportImageMax.x - viewportImageMin.x, viewportImageMax.y - viewportImageMin.y);
        auto toScreen = [&](const glm::vec4& clip){
            return ImVec2(viewportImageMin.x + (clip.x / clip.w * 0.5f + 0.5f) * size.x,
                          viewportImageMin.y + (1.0f - (clip.y / clip.w * 0.5f + 0.5f)) * size.y);
        };

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->PushClipRect(viewportImageMin, viewportImageMax, true);
        const ImU32 color = StyleColor(parent->preferences.style.volume);

        // Cut at the camera plane, so an edge going behind the view still shows its visible part.
        auto line = [&](const glm::vec3& from, const glm::vec3& to){
            glm::vec4 a = viewProjection * glm::vec4(from, 1.0f), b = viewProjection * glm::vec4(to, 1.0f);
            constexpr float kNear = 1.0e-3f;
            if (a.w < kNear && b.w < kNear)
                return;
            if (a.w < kNear)
                a = glm::mix(a, b, (kNear - a.w) / (b.w - a.w));
            else if (b.w < kNear)
                b = glm::mix(b, a, (kNear - b.w) / (a.w - b.w));
            drawList->AddLine(toScreen(a), toScreen(b), color, Px(1.5f));
        };

        for (const auto& actor : parent->GetSelectedActors())
        {
            if (!actor || !actor->transform)
                continue;

            for (const auto& source : actor->GetComponents<Camera>())
            {
                // From the fields, not the matrices : those are only updated for an active camera.
                const glm::vec3 position = actor->transform->GetWorldPosition();
                const glm::quat rotation = actor->transform->GetWorldRotationQuat();
                // The viewport's : an inactive camera has no meaningful size of its own.
                const float aspect = size.x / std::max(size.y, 1.0f);

                glm::vec3 corners[2][4];
                const float distances[2] = { source->nearPlane, source->farPlane };
                for (int plane = 0; plane < 2; ++plane)
                {
                    const float halfHeight = source->orthographic ? source->orthoSize : distances[plane] * std::tan(glm::radians(source->fov) * 0.5f);
                    const float halfWidth = halfHeight * aspect;
                    const glm::vec2 signs[4] = { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f } };
                    for (int i = 0; i < 4; ++i)
                        corners[plane][i] = position + rotation * glm::vec3(signs[i].x * halfWidth, signs[i].y * halfHeight, -distances[plane]);
                }

                for (int i = 0; i < 4; ++i)
                {
                    line(corners[0][i], corners[0][(i + 1) % 4]);
                    line(corners[1][i], corners[1][(i + 1) % 4]);
                    line(corners[0][i], corners[1][i]);
                    if (!source->orthographic)
                        line(position, corners[0][i]);
                }

                // A roof on the far plane tells which way is up.
                const glm::vec3 top = (corners[1][2] + corners[1][3]) * 0.5f;
                const glm::vec3 peak = top + (top - (corners[1][0] + corners[1][1]) * 0.5f) * 0.15f;
                line(glm::mix(corners[1][3], corners[1][2], 0.35f), peak);
                line(glm::mix(corners[1][3], corners[1][2], 0.65f), peak);
            }
        }

        drawList->PopClipRect();
    }

    void ViewportWindow::DrawConstraintGizmos()
    {
        using namespace Engine::Objects::Components;

        const glm::mat4 viewProjection = camera->GetProjection() * camera->GetView();
        const ImVec2 size(viewportImageMax.x - viewportImageMin.x, viewportImageMax.y - viewportImageMin.y);
        auto project = [&](const glm::vec3& point, ImVec2& out){
            const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
            if (clip.w <= 1.0e-5f)
                return false;
            out = ImVec2(viewportImageMin.x + (clip.x / clip.w * 0.5f + 0.5f) * size.x,
                         viewportImageMin.y + (1.0f - (clip.y / clip.w * 0.5f + 0.5f)) * size.y);
            return true;
        };

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->PushClipRect(viewportImageMin, viewportImageMax, true);

        for (const auto& actor : parent->GetSelectedActors())
        {
            if (!actor || !actor->transform)
                continue;

            const glm::vec3 origin = actor->transform->GetWorldPosition();
            const glm::quat rotation = actor->transform->GetWorldRotationQuat();
            const glm::vec3 scale = actor->transform->GetWorldScale();

            for (const auto& constraint : actor->GetComponents<PhysicsConstraint>())
            {
                const glm::vec3 pivot = origin + rotation * (constraint->anchor * scale);
                const Editor::Core::ViewportStyle& style = parent->preferences.style;
                const ImU32 color = StyleColor(constraint->IsBroken() ? style.constraintBroken : style.constraint);

                ImVec2 at;
                if (!project(pivot, at))
                    continue;
                drawList->AddCircleFilled(at, Px(5.0f), color);
                drawList->AddCircle(at, Px(8.0f), color, 0, Px(1.5f));

                glm::vec3 axis(0.0f);
                if (auto hinge = std::dynamic_pointer_cast<HingeConstraint>(constraint))
                    axis = hinge->axis;
                else if (auto slider = std::dynamic_pointer_cast<SliderConstraint>(constraint))
                    axis = slider->axis;
                else if (auto cone = std::dynamic_pointer_cast<ConeConstraint>(constraint))
                    axis = cone->axis;
                else if (auto joint = std::dynamic_pointer_cast<SwingTwistConstraint>(constraint))
                    axis = joint->twistAxis;

                if (glm::dot(axis, axis) > 1.0e-8f)
                {
                    const glm::vec3 direction = rotation * glm::normalize(axis);
                    ImVec2 from, to;
                    if (project(pivot - direction * 0.6f, from) && project(pivot + direction * 0.6f, to))
                        drawList->AddLine(from, to, color, Px(2.0f));
                }

                std::shared_ptr<Engine::Objects::Actor> other = constraint->GetTarget();
                if (!other && !constraint->target.IsEmpty() && actor->world)
                {
                    for (const auto& candidate : actor->world->FindActors(constraint->target))
                        if (candidate && candidate != actor)
                        {
                            other = candidate;
                            break;
                        }
                }
                if (other && other->transform)
                {
                    ImVec2 to;
                    if (project(other->transform->GetWorldPosition(), to))
                    {
                        drawList->AddLine(at, to, StyleColor(style.constraint, 0.55f), Px(1.5f));
                        drawList->AddCircle(to, Px(4.0f), StyleColor(style.constraint, 0.8f));
                    }
                }
            }
        }

        drawList->PopClipRect();
    }

    void ViewportWindow::DrawCollisionOverlay(bool gameView)
    {
        Engine::Physics::PhysicsManager* physics = Engine::Core::GetEngine().GetPhysicsManager();
        if (!physics)
            return;
        Engine::Physics::CollisionSystem& system = physics->Collision();
        Debug::CollisionDebugState& state = Debug::CollisionDebugState::Get();

        const bool wanted = state.overlay && !gameView && camera;
        if (system.DebugTap() != wanted)
            system.SetDebugTap(wanted);
        if (!wanted)
            return;

        Engine::Time::TimeManager* time = Engine::Core::GetEngine().GetTimeManager();
        const float stepSeconds = time && time->GetFixedDeltaTime() > 0.0f ? time->GetFixedDeltaTime() : 1.0f / 60.0f;
        const double fadeSteps = std::max(1.0, double(state.fadeSeconds / stepSeconds));
        const uint64_t now = system.CurrentStep();

        const glm::mat4 viewProjection = camera->GetProjection() * camera->GetView();
        const ImVec2 size(viewportImageMax.x - viewportImageMin.x, viewportImageMax.y - viewportImageMin.y);
        auto project = [&](const glm::dvec3& point, ImVec2& out){
            const glm::vec4 clip = viewProjection * glm::vec4(glm::vec3(point), 1.0f);
            if (clip.w <= 1.0e-5f)
                return false;
            out = ImVec2(viewportImageMin.x + (clip.x / clip.w * 0.5f + 0.5f) * size.x,
                         viewportImageMin.y + (1.0f - (clip.y / clip.w * 0.5f + 0.5f)) * size.y);
            return true;
        };
        auto alphaOf = [&](uint64_t step){
            if (step > now)
                return 0.0f;
            return float(std::clamp(1.0 - double(now - step) / fadeSteps, 0.0, 1.0));
        };

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->PushClipRect(viewportImageMin, viewportImageMax, true);

        if (state.contacts)
        {
            for (const Engine::Physics::DebugContact& contact : system.DebugContacts())
            {
                const float alpha = alphaOf(contact.step);
                if (alpha <= 0.0f)
                    continue;
                ImVec2 from;
                if (!project(contact.point, from))
                    continue;
                const bool block = contact.response == Engine::Collision::Response::Block;
                const Editor::Core::ViewportStyle& style = parent->preferences.style;
                const ImU32 color = StyleColor(block ? style.contactBlock : style.contactOverlap, alpha);
                drawList->AddCircleFilled(from, Px(contact.persisted ? 2.5f : 4.5f), color);
                if (state.normals)
                {
                    ImVec2 to;
                    if (project(contact.point + glm::dvec3(contact.normal) * 0.5, to))
                        drawList->AddLine(from, to, StyleColor(parent->preferences.style.contactNormal, 0.86f * alpha), Px(1.5f));
                }
            }
        }

        if (state.events)
        {
            static const char* kinds[] = { "Begin", "End", "Hit" };
            static const char* causes[] = { "", " separated", " destroyed", " disabled", " profile changed", " teleported" };
            const ImVec2 origin(viewportImageMin.x + Px(10.0f), viewportImageMin.y + Px(40.0f));
            float y = 0.0f;
            const auto& events = system.DebugEvents();
            for (auto it = events.rbegin(); it != events.rend(); ++it)
            {
                const float alpha = alphaOf(it->step);
                if (alpha <= 0.0f)
                    continue;

                char line[256];
                if (it->kind == Engine::Collision::EventKind::Hit)
                    std::snprintf(line, sizeof(line), "Hit %s / %s %.1f m/s", it->self.c_str(), it->other.c_str(), it->impactSpeed);
                else
                    std::snprintf(line, sizeof(line), "%s %s / %s%s", kinds[int(it->kind)], it->self.c_str(), it->other.c_str(), causes[std::min<int>(int(it->cause), 5)]);

                const ImU32 color = StyleColor(parent->preferences.style.eventText, alpha);
                if (y < Px(160.0f))
                {
                    drawList->AddText(ImVec2(origin.x, origin.y + y), color, line);
                    y += ImGui::GetTextLineHeightWithSpacing();
                }
                ImVec2 at;
                if (it->hasPoint && project(it->point, at))
                    drawList->AddText(ImVec2(at.x + Px(6.0f), at.y - Px(14.0f)), color, line);
            }
        }

        drawList->PopClipRect();
    }

    void ViewportWindow::SelectInRect(const ImVec2& a, const ImVec2& b, bool toggle)
    {
        if (!camera || !cameraActor || !cameraActor->transform)
            return;

        const ImVec2 low(std::min(a.x, b.x), std::min(a.y, b.y));
        const ImVec2 high(std::max(a.x, b.x), std::max(a.y, b.y));

        const glm::mat4 viewProjection = camera->GetProjection() * camera->GetView();
        const ImVec2 size(viewportImageMax.x - viewportImageMin.x, viewportImageMax.y - viewportImageMin.y);
        const Engine::Core::FrameId cameraFrame = cameraActor->transform->GetFrame();

        auto project = [&](const glm::vec3& point, ImVec2& out){
            const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
            if (clip.w <= 1.0e-5f)
                return false;
            out = ImVec2(viewportImageMin.x + (clip.x / clip.w * 0.5f + 0.5f) * size.x,
                         viewportImageMin.y + (1.0f - (clip.y / clip.w * 0.5f + 0.5f)) * size.y);
            return true;
        };

        std::vector<std::shared_ptr<Engine::Objects::Actor>> covered;

        for (const auto& actor : parent->GetAllActors())
        {
            if (!actor->transform || actor->transform->GetFrame() != cameraFrame)
                continue;

            bool hit = false;
            bool hasMesh = false;

            for (const auto& model : actor->GetComponents<Engine::Objects::Components::Model>())
            {
                auto mesh = model->GetMesh();
                if (!mesh || mesh->GetBoundsMin().x > mesh->GetBoundsMax().x)
                    continue;

                hasMesh = true;
                const glm::mat4 world = actor->transform->GetWorldMatrix();
                ImVec2 boxLow(FLT_MAX, FLT_MAX), boxHigh(-FLT_MAX, -FLT_MAX);
                bool any = false;

                for (int corner = 0; corner < 8; ++corner)
                {
                    const glm::vec3 local(
                        (corner & 1) ? mesh->GetBoundsMax().x : mesh->GetBoundsMin().x,
                        (corner & 2) ? mesh->GetBoundsMax().y : mesh->GetBoundsMin().y,
                        (corner & 4) ? mesh->GetBoundsMax().z : mesh->GetBoundsMin().z);

                    ImVec2 pixel;
                    if (!project(glm::vec3(world * glm::vec4(local, 1.0f)), pixel))
                        continue;

                    boxLow = ImVec2(std::min(boxLow.x, pixel.x), std::min(boxLow.y, pixel.y));
                    boxHigh = ImVec2(std::max(boxHigh.x, pixel.x), std::max(boxHigh.y, pixel.y));
                    any = true;
                }

                if (any && boxLow.x <= high.x && boxHigh.x >= low.x && boxLow.y <= high.y && boxHigh.y >= low.y)
                {
                    hit = true;
                    break;
                }
            }

            if (!hasMesh)
            {
                ImVec2 pixel;
                hit = project(actor->transform->GetWorldPosition(), pixel) &&
                      pixel.x >= low.x && pixel.x <= high.x && pixel.y >= low.y && pixel.y <= high.y;
            }

            if (hit)
                covered.push_back(actor);
        }

        std::vector<std::shared_ptr<Engine::Objects::Actor>> selection = parent->GetSelectedActors();

        if (toggle)
        {
            std::unordered_set<int> coveredIds;
            for (const auto& actor : covered)
                coveredIds.insert(actor->GetID().GetAsInt());

            selection.erase(std::remove_if(selection.begin(), selection.end(), [&](const auto& actor){
                return coveredIds.count(actor->GetID().GetAsInt()) > 0;
            }), selection.end());

            for (const auto& actor : covered)
                if (!parent->IsSelected(actor))
                    selection.push_back(actor);
        }
        else
        {
            selection.insert(selection.end(), covered.begin(), covered.end());
        }

        parent->SetSelectedActors(std::move(selection));
    }

    void ViewportWindow::HandleShortcuts()
    {
        if (!parent || Engine::Core::GetEngine().IsInPlayMode())
            return;

        const ImGuiIO& io = ImGui::GetIO();
        if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || io.WantTextInput || ImGuizmo::IsUsing())
            return;

        auto pressed = [&](ImGuiKey key, bool ctrl = false){
            return io.KeyCtrl == ctrl && !io.KeyShift && !io.KeyAlt && ImGui::IsKeyPressed(key, false);
        };

        const bool hasSelection = parent->HasSelection();

        if (pressed(ImGuiKey_Delete) && hasSelection)
            parent->DeleteSelection();
        else if (pressed(ImGuiKey_C, true) && hasSelection)
            parent->CopySelection();
        else if (pressed(ImGuiKey_X, true) && hasSelection)
            parent->CutSelection();
        else if (pressed(ImGuiKey_V, true) && parent->CanPaste())
            parent->PasteClipboard();
        else if (pressed(ImGuiKey_D, true) && hasSelection)
            parent->DuplicateSelection();
        else if (pressed(ImGuiKey_A, true))
            parent->SelectAll();
        else if (pressed(ImGuiKey_G, true) && hasSelection)
            parent->GroupSelection();
        else if (pressed(ImGuiKey_F2) && hasSelection)
            parent->RenameSelection();
        else if (pressed(ImGuiKey_Escape) && hasSelection)
            parent->ClearSelection();
    }

    ViewportWindow::ViewportWindow() {}

    ViewportWindow::~ViewportWindow() = default;
}