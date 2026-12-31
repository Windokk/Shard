#include "world_settings_panel.hpp"

#include "engine/world/engine.hpp"
#include "engine/assets/vfs/filesystem.hpp"
#include "engine/world/world.hpp"
#include "engine/world/world_manager.hpp"
#include "engine/renderer/components/render_world_data.hpp"
#include "engine/renderer/frontend/renderer.hpp"
#include "engine/renderer/features/gi/gi_registry.hpp"
#include "engine/renderer/features/gi/gi_baker.hpp"
#include "engine/renderer/features/lighting/lightmap_manager.hpp"

#include "apps/editor/gui/dragdrop/asset_drag_drop.hpp"
#include "apps/editor/gui/IconsLucide.h"
#include "apps/editor/gui/tag_widgets.hpp"
#include "apps/editor/gui/notifications.hpp"
#include "apps/editor/gui/panels/path_tracing.hpp"
#include "engine/assets/project/project.hpp"

#include "imgui/imgui.h"

#include <cstring>
#include "apps/editor/gui/ui_scale.hpp"

using namespace Shard::Engine;
using Shard::Engine::Core::GetEngine;

namespace Shard::Editor::GUI{

    void WorldSettingsPanel::Draw()
    {
        if (!ImGui::Begin("World Settings"))
        {
            ImGui::End();
            return;
        }

        Worlds::World* world = GetEngine().GetWorldManager()->GetWorldAt(0);
        if (!world)
        {
            ImGui::TextDisabled("No world loaded");
            ImGui::End();
            return;
        }

        DrawGeneralCategory();
        DrawRenderingCategory();

        ImGui::End();
    }

    void WorldSettingsPanel::DrawGeneralCategory()
    {
        Worlds::World* world = GetEngine().GetWorldManager()->GetWorldAt(0);

        if (!ImGui::CollapsingHeader("General", ImGuiTreeNodeFlags_DefaultOpen))
            return;

        ImGui::BeginDisabled();

        char nameBuffer[256];
        strncpy(nameBuffer, world->GetName().c_str(), sizeof(nameBuffer) - 1);
        nameBuffer[sizeof(nameBuffer) - 1] = '\0';
        ImGui::InputText("Name", nameBuffer, sizeof(nameBuffer));

        char pathBuffer[512];
        strncpy(pathBuffer, world->GetPath().full.c_str(), sizeof(pathBuffer) - 1);
        pathBuffer[sizeof(pathBuffer) - 1] = '\0';
        ImGui::InputText("Path", pathBuffer, sizeof(pathBuffer));

        ImGui::EndDisabled();

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Tags");
        ImGui::SameLine();
        Core::TagContainer tags = world->GetTags();
        if (TagWidgets::TagContainerEditor("##WorldTags", tags))
        {
            world->GetTags() = tags;
            world->SetDirty(true);
        }
    }

    void WorldSettingsPanel::ApplySkybox(Worlds::World* world, const std::string& pathInProject)
    {
        m_SkyboxError.clear();

        if (pathInProject.empty())
        {
            world->Ext<Rendering::RenderWorldData>().ClearSkybox();
            world->SetDirty(true);
            return;
        }

        auto* assets = Core::GetEngine().GetAssetIDManager();
        std::shared_ptr<Filesystem::AssetInfos> info = assets->GetAssetFromID(assets->GetIDFromNameInProject(pathInProject));

        if (!info || info->baseInfos.nameInProject != pathInProject)
        {
            m_SkyboxError = "Unknown asset : " + pathInProject;
            return;
        }

        if (info->baseInfos.type != Filesystem::Type::T_IMAGE)
        {
            m_SkyboxError = pathInProject + " isn't an image.";
            return;
        }

        if (pathInProject == world->Ext<Rendering::RenderWorldData>().GetSkyboxPath())
            return;

        if (!world->Ext<Rendering::RenderWorldData>().SetSkybox(pathInProject))
        {
            m_SkyboxError = "Couldn't use " + pathInProject + " as a skybox : it must be an equirectangular RGB image (see the console).";
            return;
        }

        world->SetDirty(true);
    }

    void WorldSettingsPanel::DrawSkyboxSection(Worlds::World* world)
    {
        if (!ImGui::TreeNodeEx("Skybox", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_Framed))
            return;

        if (world != m_LastWorld)
        {
            m_LastWorld = world;
            m_SkyboxInputActive = false;
            m_SkyboxError.clear();
        }

        if (!m_SkyboxInputActive)
            m_SkyboxInput = world->Ext<Rendering::RenderWorldData>().GetSkyboxPath();

        char buffer[256];
        strncpy(buffer, m_SkyboxInput.c_str(), sizeof(buffer) - 1);
        buffer[sizeof(buffer) - 1] = '\0';

        const float clearWidth = ImGui::GetFrameHeight();

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Skybox file");
        ImGui::SameLine();

        ImGui::SetNextItemWidth(-(clearWidth + ImGui::GetStyle().ItemSpacing.x));
        const bool submitted = ImGui::InputTextWithHint("##SkyboxFile", "None - drop an image here", buffer, sizeof(buffer),
                                                        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        m_SkyboxInputActive = ImGui::IsItemActive();
        if (m_SkyboxInputActive)
            m_SkyboxInput = buffer;

        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Equirectangular image used as the world's sky and image-based lighting.\nDrag one from the asset browser, or type its path and press Enter.");

        if (submitted)
            ApplySkybox(world, buffer);

        if (ImGui::BeginDragDropTarget())
        {
            std::vector<std::string> dropped = DragDrop::AcceptAssetDragDropPayload();
            if (!dropped.empty())
                ApplySkybox(world, dropped[0]);
            ImGui::EndDragDropTarget();
        }

        ImGui::SameLine();

        ImGui::BeginDisabled(world->Ext<Rendering::RenderWorldData>().GetSkyboxPath().empty());
        if (ImGui::Button((std::string(ICON_LC_X) + "##ClearSkybox").c_str(), ImVec2(clearWidth, clearWidth)))
            ApplySkybox(world, "");
        ImGui::EndDisabled();

        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Remove the skybox");

        if (ImGui::DragFloat("Intensity", &world->Ext<Rendering::RenderWorldData>().skyIntensity, 0.05f, 0.0f, 100.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
            world->SetDirty(true);

        if (!m_SkyboxError.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.45f, 0.40f, 1.0f));
            ImGui::TextWrapped("%s", m_SkyboxError.c_str());
            ImGui::PopStyleColor();
        }

        ImGui::TreePop();
    }

    void WorldSettingsPanel::DrawDisplaySection(Worlds::World* world)
    {
        if (!ImGui::TreeNodeEx("Display", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_Framed))
            return;

        Rendering::DisplaySettings& display = world->Ext<Rendering::RenderWorldData>().display;
        bool changed = false;

        struct Entry { Rendering::Tonemapper tonemapper; const char* label; const char* hint; };
        static const Entry kEntries[] = {
            { Rendering::Tonemapper::ACES, "ACES (filmic)", "The Academy filmic curve : contrasty, bright colours roll off toward white. The look of most games." },
            { Rendering::Tonemapper::Neutral, "Neutral", "Khronos PBR Neutral : leaves what is below ~0.8 as it is and only compresses highlights, so a material keeps its colour." },
            { Rendering::Tonemapper::AgX, "AgX", "Filmic with a long, gentle shoulder : very bright coloured light fades to white without shifting hue. Flatter than ACES." },
            { Rendering::Tonemapper::Reinhard, "Reinhard", "A simple soft shoulder on the luminance." },
            { Rendering::Tonemapper::None, "None (clamp)", "No curve : everything brighter than white is white. Exposure and the sRGB curve still apply." },
        };

        int current = 0;
        for (int i = 0; i < IM_ARRAYSIZE(kEntries); i++)
            if (kEntries[i].tonemapper == display.tonemapper)
                current = i;

        if (ImGui::BeginCombo("Tonemapper", kEntries[current].label))
        {
            for (int i = 0; i < IM_ARRAYSIZE(kEntries); i++)
            {
                if (ImGui::Selectable(kEntries[i].label, i == current))
                {
                    display.tonemapper = kEntries[i].tonemapper;
                    changed = true;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", kEntries[i].hint);
            }
            ImGui::EndCombo();
        }

        changed |= ImGui::SliderFloat("Exposure (EV)", &display.exposure, -6.0f, 6.0f, "%+.2f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Stops of light added before the curve : +1 doubles the brightness of the scene, -1 halves it.\nCtrl+click to type a value.");

        ImGui::SameLine();
        if (ImGui::Button("Reset##Exposure"))
        {
            display.exposure = 0.0f;
            changed = true;
        }

        if (changed)
            world->SetDirty(true);

        ImGui::TreePop();
    }

    bool WorldSettingsPanel::IsPathTraced()
    {
        Rendering::Renderer* renderer = GetEngine().GetRenderer();
        return renderer && renderer->GetGICaps().rayQuery && PathTracing::IsPathTraced(renderer->GetRenderPipelineName());
    }

    void WorldSettingsPanel::DrawReflectionsSection(Worlds::World* world)
    {
        if (!ImGui::TreeNodeEx("Screen-Space Reflections", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_Framed))
            return;

        const bool pathTraced = IsPathTraced();
        if (pathTraced)
            ImGui::TextDisabled("Not used by the path-traced pipeline.");
        ImGui::BeginDisabled(pathTraced);

        Rendering::SSRSettings& ssr = world->Ext<Rendering::RenderWorldData>().ssr;
        bool changed = false;

        changed |= ImGui::Checkbox("Enabled", &ssr.enabled);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("What the screen shows is reflected by the shiny surfaces, in place of the probe's / the sky's reflection.\nOnly what is on the screen can be reflected : the rest falls back to the probes and the sky.");

        if (!ssr.enabled)
            ImGui::BeginDisabled();

        struct QualityEntry { Rendering::SSRQuality quality; const char* label; };
        static const QualityEntry kQualities[] = {
            { Rendering::SSRQuality::Low, "Low" },
            { Rendering::SSRQuality::Medium, "Medium" },
            { Rendering::SSRQuality::High, "High" },
            { Rendering::SSRQuality::Ultra, "Ultra" },
            { Rendering::SSRQuality::Custom, "Custom" },
        };

        int currentQuality = 4;
        for (int i = 0; i < 5; i++)
            if (kQualities[i].quality == ssr.quality)
                currentQuality = i;

        if (ImGui::BeginCombo("Quality", kQualities[currentQuality].label))
        {
            for (int i = 0; i < 5; i++)
            {
                if (ImGui::Selectable(kQualities[i].label, i == currentQuality))
                {
                    ssr.ApplyQuality(kQualities[i].quality);
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("A preset of the cost knobs below (steps, resolution, temporal).\nLow : a quarter of the screen. Ultra : the whole screen, 96 steps.");

        bool costChanged = false;
        costChanged |= ImGui::SliderInt("Max steps", &ssr.maxSteps, 8, 128);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Iterations of the depth march, at most. A ray that has not found anything by then is a miss.");

        static const int kDivisors[] = { 1, 2, 4 };
        static const char* kDivisorLabels[] = { "Full", "Half", "Quarter" };
        int divisorIndex = ssr.resolutionDivisor >= 4 ? 2 : (ssr.resolutionDivisor >= 2 ? 1 : 0);
        if (ImGui::BeginCombo("Resolution", kDivisorLabels[divisorIndex]))
        {
            for (int i = 0; i < 3; i++)
            {
                if (ImGui::Selectable(kDivisorLabels[i], i == divisorIndex))
                {
                    ssr.resolutionDivisor = kDivisors[i];
                    costChanged = true;
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("The size of the trace relative to the screen (1, 1/2, 1/4 of each side). The result is upsampled, aware of the edges.");

        costChanged |= ImGui::Checkbox("Temporal", &ssr.temporal);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Blends the hit of a pixel with the one of the frame before : steadier edges, especially on a small trace.");

        if (!ssr.temporal)
            ImGui::BeginDisabled();
        changed |= ImGui::SliderFloat("Temporal blend", &ssr.temporalBlend, 0.0f, 0.98f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("How much of the previous frame stays. It is lowered by itself while the camera moves.");
        if (!ssr.temporal)
            ImGui::EndDisabled();

        if (costChanged)
        {
            ssr.quality = Rendering::SSRQuality::Custom;
            changed = true;
        }

        ImGui::Separator();

        changed |= ImGui::SliderFloat("Intensity", &ssr.intensity, 0.0f, 1.0f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("How much of the screen-space reflection replaces the probe / sky reflection where a ray found something.");

        changed |= ImGui::DragFloat("Max distance", &ssr.maxDistance, 0.5f, 1.0f, 500.0f, "%.1f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("How far a reflected ray travels, in world units.");

        changed |= ImGui::DragFloat("Thickness", &ssr.thickness, 0.005f, 0.01f, 5.0f, "%.3f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("How far behind a surface of the depth buffer a ray may pass and still hit it : the buffer has no back of things.\nToo small : rays slip behind thin objects. Too big : objects smear into the reflections behind them.");

        changed |= ImGui::SliderFloat("Max roughness", &ssr.maxRoughness, 0.05f, 1.0f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Beyond this roughness a surface is left to the probes and the sky. The reflection fades out from 60%% of it.");

        changed |= ImGui::SliderFloat("Roughness blur", &ssr.roughnessBlur, 0.0f, 4.0f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Scales how much a rough surface blurs what it reflects (1 : the width of its specular lobe).");

        changed |= ImGui::SliderFloat("Edge fade", &ssr.edgeFade, 0.0f, 0.5f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Fraction of the screen, from its edges, over which a reflection fades out : what it reflected is leaving the screen.");

        if (ImGui::Button("Reset##SSR"))
        {
            const bool wasEnabled = ssr.enabled;
            ssr = Rendering::SSRSettings{};
            ssr.enabled = wasEnabled;
            changed = true;
        }

        if (!ssr.enabled)
            ImGui::EndDisabled();

        if (changed)
            world->SetDirty(true);

        ImGui::EndDisabled();

        ImGui::TreePop();
    }

    void WorldSettingsPanel::DrawLightmapsSection(Worlds::World* world)
    {
        if (!ImGui::TreeNodeEx("Lightmaps", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_Framed))
            return;

        Rendering::RenderWorldData& data = world->Ext<Rendering::RenderWorldData>();
        Rendering::LightmapSettings& settings = data.lightmapSettings;
        Rendering::IGIBaker* lightmaps = GetEngine().GetRenderer() ? GetEngine().GetRenderer()->GetGIBaker(Rendering::GIBakeKind::Lightmaps) : nullptr;
        const Rendering::GIBakeStatus bakeStatus = lightmaps ? lightmaps->GetStatus() : Rendering::GIBakeStatus{};

        const bool baking = lightmaps && bakeStatus.baking;
        const bool baked = !data.lightmapData.empty();

        // Still bakeable : the other pipelines use them, and this one where it falls back to deferred
        if (IsPathTraced())
            ImGui::TextDisabled("Not used by the path-traced pipeline.");

        if (baking)
            ImGui::TextDisabled("Baking - %s (%d%%)", bakeStatus.phase, int(bakeStatus.progress * 100.0f + 0.5f));
        else if (baked)
            ImGui::TextDisabled("Baked : %s", data.lightmapData.c_str());
        else
            ImGui::TextDisabled("Not baked - the models are lit by the probes and the sky.");

        bool changed = false;

        ImGui::BeginDisabled(baking);

        changed |= ImGui::DragFloat("Texels per meter", &settings.texelsPerMeter, 0.5f, 1.0f, 512.0f, "%.1f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("How sharp the baked light is : the lightmap texels one meter of surface gets, on every model.\n8 is soft light on large surfaces, 32 is a crisp shadow edge, 64+ is for hero props.");

        int samples = int(settings.samples);
        if (ImGui::DragInt("Samples", &samples, 1.0f, 1, 16384))
        {
            settings.samples = uint32_t(std::max(samples, 1));
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Light paths traced from every texel. The noise falls with the square root of this ;\nthe denoiser removes most of what is left. 256 is a clean result, 1024+ a final one.");

        int bounces = int(settings.maxBounces);
        if (ImGui::DragInt("Bounces", &bounces, 0.1f, 1, 16))
        {
            settings.maxBounces = uint32_t(std::max(bounces, 1));
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("How many times the light can bounce before it is dropped : 1 is direct light only (and sky),\neach more adds the light the walls throw on each other (colour bleeding).");

        changed |= ImGui::DragFloat("Indirect intensity", &settings.indirectIntensity, 0.01f, 0.0f, 16.0f, "%.2f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("A multiplier on the light bounced between surfaces and brought in by the sky (not on a Static light's own\ndirect light). 1 is physically correct ; 2-4 fills the shadows for a brighter, flatter look.");

        changed |= ImGui::Checkbox("Denoise", &settings.denoise);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Filters the noise of the bake with an edge aware filter that follows the surfaces and the shadows.");

        if (ImGui::TreeNode("Denoiser settings"))
        {
            ImGui::BeginDisabled(!settings.denoise);

            int passes = int(settings.denoiseIterations);
            if (ImGui::SliderInt("Passes", &passes, 1, 8))
            {
                settings.denoiseIterations = uint32_t(std::max(passes, 1));
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Filter passes. Each one doubles the reach (taps 1, 2, 4... texels apart), so more passes smooth wider blotches\nof noise, and cost a little more. 5 is the default.");

            changed |= ImGui::SliderFloat("Light tolerance", &settings.denoiseLuminanceSigma, 0.5f, 16.0f, "%.1f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("How many standard deviations of noise a difference of light may be and still be averaged away.\nHigher : smoother, but soft shadow edges and small bright details blur. Lower : sharper, noisier. Default 4.");

            changed |= ImGui::SliderFloat("Normal sharpness", &settings.denoiseNormalPower, 1.0f, 256.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("How fast a neighbour on a surface facing another way stops counting (exponent of the dot product of the normals).\nHigher keeps corners and creases crisp ; lower lets light mix across them. Default 48.");

            changed |= ImGui::SliderFloat("Plane tolerance", &settings.denoisePlaneSigma, 0.25f, 8.0f, "%.2f texels");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("How far, in texels, a neighbour may stand from the surface's plane and still count. Default 2.");

            if (ImGui::Button("Reset denoiser"))
            {
                const Rendering::LightmapSettings defaults;
                settings.denoiseIterations = defaults.denoiseIterations;
                settings.denoiseLuminanceSigma = defaults.denoiseLuminanceSigma;
                settings.denoiseNormalPower = defaults.denoiseNormalPower;
                settings.denoisePlaneSigma = defaults.denoisePlaneSigma;
                changed = true;
            }

            ImGui::EndDisabled();
            ImGui::TreePop();
        }

        ImGui::SetNextItemWidth(Px(120.0f));
        changed |= ImGui::DragFloat("Firefly clamp", &settings.fireflyClamp, 0.5f, 0.0f, 1000.0f, settings.fireflyClamp > 0.0f ? "%.1f" : "off");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Limits the brightness one path may bring back, so a rare very bright one doesn't leave a white speck. 0 = off.");

        static const int kPageSizes[] = { 512, 1024, 2048, 4096, 8192 };
        int pageIndex = 2;
        for (int i = 0; i < 5; i++)
            if (int(settings.maxPageSize) == kPageSizes[i])
                pageIndex = i;
        const char* pageLabels[] = { "512", "1024", "2048", "4096", "8192" };
        if (ImGui::Combo("Max page size", &pageIndex, pageLabels, 5))
        {
            settings.maxPageSize = uint32_t(kPageSizes[pageIndex]);
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("The lightmaps of the models are packed into pages (textures) of at most this size, 4 bytes a texel.");

        int maxResolution = int(settings.maxResolution);
        if (ImGui::DragInt("Max resolution per model", &maxResolution, 8.0f, 16, 4096))
        {
            settings.maxResolution = uint32_t(std::max(maxResolution, 16));
            changed = true;
        }

        ImGui::EndDisabled();

        if (changed)
            world->SetDirty(true);

        ImGui::Spacing();

        if (baking)
        {
            ImGui::ProgressBar(bakeStatus.progress, ImVec2(-1.0f, 0.0f));
            if (ImGui::Button(ICON_LC_X " Cancel##LightmapBake"))
                lightmaps->Cancel();
        }
        else
        {
            ImGui::BeginDisabled(!lightmaps);
            if (ImGui::Button((std::string(baked ? ICON_LC_REFRESH_CW " Re-bake" : ICON_LC_SUN " Bake") + "##LightmapBake").c_str()))
                data.BakeLightmaps(*world);
            ImGui::EndDisabled();

            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Bakes the diffuse light of the sky, the Static lights and everything they bounce off into lightmaps\nfor the models marked Static, and saves them next to the world. Save the world afterwards to keep the result.");

            if (baked)
            {
                ImGui::SameLine();
                if (ImGui::Button(ICON_LC_TRASH_2 " Delete##LightmapBake"))
                    data.ClearLightmaps(*world);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Deletes the baked lightmaps : the models are lit by the probes again.");
            }
        }

        ImGui::TreePop();
    }

    void WorldSettingsPanel::DrawGISection(Worlds::World* world)
    {
        if (!ImGui::TreeNodeEx("Global Illumination", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_Framed))
            return;

        Rendering::GISettings& gi = world->Ext<Rendering::RenderWorldData>().gi;
        Rendering::Renderer* renderer = GetEngine().GetRenderer();
        // A copy : the model belongs to the render thread, which destroys it when the choice below changes
        const Rendering::GIStatus active = renderer ? renderer->GetGIStatus() : Rendering::GIStatus{};

        Rendering::GIRendererCaps caps;
        caps.headless = true;
        if (renderer)
            caps = renderer->GetGICaps();

        // The path tracer computes all the lighting : while its pipeline draws, it is the one choice. The world's model is left as it is, for the other pipelines.
        if (IsPathTraced())
        {
            if (ImGui::BeginCombo("Model", PathTracing::kName))
            {
                ImGui::Selectable(PathTracing::kName, true);
                ImGui::EndCombo();
            }
            if (ImGui::Button(ICON_LC_SETTINGS " Path tracing settings"))
                PathTracing::SettingsRequested() = true;

            ImGui::TreePop();
            return;
        }

        const std::vector<Rendering::GIModelInfo> models = Rendering::GIRegistry::Get().List();

        auto labelOf = [&](const std::string& id) -> std::string {
            if (id == Rendering::kGIModelAuto)
                return "Auto";
            if (std::unique_ptr<Rendering::GIProvider> provider = Rendering::GIRegistry::Get().Create(id))
                return provider->GetDisplayName();
            return id + " (not registered)";
        };

        if (ImGui::BeginCombo("Model", labelOf(gi.model).c_str()))
        {
            const bool autoSelected = gi.model == Rendering::kGIModelAuto;
            if (ImGui::Selectable("Auto", autoSelected) && !autoSelected)
            {
                gi.model = Rendering::kGIModelAuto;
                world->SetDirty(true);
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The lightmaps on the static models, the probe volumes where one exists, else the sky.\nWhat a world did before the model could be picked.");

            for (const Rendering::GIModelInfo& info : models)
            {
                std::unique_ptr<Rendering::GIProvider> provider = Rendering::GIRegistry::Get().Create(info.id);
                const bool supported = provider && provider->Supports(caps);
                const bool selected = gi.model == info.id;

                if (!supported)
                    ImGui::BeginDisabled();
                if (ImGui::Selectable(provider ? provider->GetDisplayName() : info.id.c_str(), selected) && !selected)
                {
                    gi.model = info.id;
                    world->SetDirty(true);
                }
                if (!supported)
                    ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", info.description.c_str());
            }

            // Not a model of the world's : the project's render pipeline
            ImGui::Separator();
            auto project = GetEngine().GetCurrentProject();
            const bool available = caps.rayQuery && project && !GetEngine().GetSettings().readOnly;
            ImGui::BeginDisabled(!available);
            if (ImGui::Selectable(PathTracing::kName, false))
            {
                project->GetRenderingSettings()->renderPipeline = PathTracing::kPipeline;
                renderer->SetRenderPipeline(PathTracing::kPipeline);
                Notifications::Info("Render pipeline switched to path-traced. Save the project settings to keep it.");
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip(available ? "Switches the project to the path-traced render pipeline, which computes all the lighting."
                                            : "Needs hardware ray tracing (Vulkan and a GPU with it), and a project that can be changed.");
            ImGui::EndCombo();
        }

        if (!active.id.empty())
        {
            ImGui::TextDisabled("In use : %s", active.displayName.c_str());

            const Rendering::GIStats& stats = active.stats;
            if (stats.gpuMs > 0.0f)
                ImGui::TextDisabled("%.2f ms GPU, %.1f MB", stats.gpuMs, double(stats.vramBytes) / (1024.0 * 1024.0));
            else if (stats.vramBytes > 0)
            {
                ImGui::TextDisabled("%.1f MB", double(stats.vramBytes) / (1024.0 * 1024.0));
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("GPU time : set render.gpu_timers to true");
            }
            if (!stats.note.empty())
                ImGui::TextDisabled("%s", stats.note.c_str());
        }

        {
            const Rendering::RenderWorldData& data = world->Ext<Rendering::RenderWorldData>();
            ImGui::TextDisabled("Lightmaps : %s%s", data.lightmapData.empty() ? "not baked" : "baked", active.usage.lightmaps ? "" : " (not used by this model)");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Bake or delete them in the Lightmaps section below : the lightmap baker works whatever the model.");
        }

        // The settings of the model, generated from what it describes.
        if (std::unique_ptr<Rendering::GIProvider> editing = Rendering::GIRegistry::Get().Create(Rendering::ResolveGIModel(gi.model)))
        {
            const std::vector<Rendering::GISettingDesc> descs = editing->DescribeSettings();
            if (!descs.empty())
            {
                nlohmann::json values = gi.settings.is_object() ? gi.settings : nlohmann::json::object();
                bool changed = false;
                for (const Rendering::GISettingDesc& desc : descs)
                {
                    using Type = Rendering::GISettingDesc::Type;
                    nlohmann::json& slot = values[desc.key];
                    if (slot.is_null())
                        slot = desc.defaultValue;

                    if (desc.type == Type::Bool)
                    {
                        bool value = slot.get<bool>();
                        if (ImGui::Checkbox(desc.label.c_str(), &value)) { slot = value; changed = true; }
                    }
                    else if (desc.type == Type::Int)
                    {
                        int value = slot.get<int>();
                        if (ImGui::SliderInt(desc.label.c_str(), &value, int(desc.min), int(desc.max))) { slot = value; changed = true; }
                    }
                    else if (desc.type == Type::Float)
                    {
                        float value = slot.get<float>();
                        if (ImGui::SliderFloat(desc.label.c_str(), &value, float(desc.min), float(desc.max))) { slot = value; changed = true; }
                    }
                    else if (desc.type == Type::Enum && !desc.options.empty())
                    {
                        int index = 0;
                        for (size_t i = 0; i < desc.options.size(); i++)
                            if (desc.options[i] == slot.get<std::string>())
                                index = int(i);
                        if (ImGui::BeginCombo(desc.label.c_str(), desc.options[size_t(index)].c_str()))
                        {
                            for (size_t i = 0; i < desc.options.size(); i++)
                                if (ImGui::Selectable(desc.options[i].c_str(), int(i) == index)) { slot = desc.options[i]; changed = true; }
                            ImGui::EndCombo();
                        }
                    }
                }
                if (changed)
                {
                    gi.settings = values;
                    world->SetDirty(true);
                }
            }
        }

        ImGui::TreePop();
    }

    void WorldSettingsPanel::DrawRenderingCategory()
    {
        Worlds::World* world = GetEngine().GetWorldManager()->GetWorldAt(0);

        if (!ImGui::CollapsingHeader("Rendering", ImGuiTreeNodeFlags_DefaultOpen))
            return;

        ImGui::Indent();

        DrawSkyboxSection(world);

        if (ImGui::TreeNodeEx("Ambient", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_Framed))
        {
            if (ImGui::ColorEdit3("Color", &world->ambientColor.x, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float))
                world->SetDirty(true);
            ImGui::TreePop();
        }

        if (ImGui::TreeNodeEx("Screen-Space Ambient Occlusion", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_Framed))
        {
            const bool pathTraced = IsPathTraced();
            if (pathTraced)
                ImGui::TextDisabled("Not used by the path-traced pipeline.");
            ImGui::BeginDisabled(pathTraced);

            if (ImGui::Checkbox("Enabled", &world->ssaoEnabled))
                world->SetDirty(true);

            if (!world->ssaoEnabled)
                ImGui::BeginDisabled();

            bool changed = false;
            changed |= ImGui::DragFloat("Radius", &world->ssaoRadius, 0.01f, 0.01f, 5.0f);
            changed |= ImGui::DragFloat("Bias", &world->ssaoBias, 0.001f, 0.0f, 0.5f);
            changed |= ImGui::DragFloat("Power", &world->ssaoPower, 0.05f, 0.5f, 6.0f);
            changed |= ImGui::DragFloat("Intensity", &world->ssaoIntensity, 0.01f, 0.0f, 3.0f);
            changed |= ImGui::DragFloat("Contact Shadows", &world->contactShadowLength, 0.01f, 0.0f, 2.0f, "%.2f m");

            if (changed)
                world->SetDirty(true);

            if (!world->ssaoEnabled)
                ImGui::EndDisabled();
            ImGui::EndDisabled();

            ImGui::TreePop();
        }

        DrawReflectionsSection(world);

        if (ImGui::TreeNodeEx("Volumetric Fog", ImGuiTreeNodeFlags_Framed))
        {
            Rendering::FogSettings& fog = world->Ext<Rendering::RenderWorldData>().fog;
            bool changed = ImGui::Checkbox("Enabled", &fog.enabled);

            if (!fog.enabled)
                ImGui::BeginDisabled();

            changed |= ImGui::DragFloat("Density", &fog.density, 0.001f, 0.0f, 1.0f, "%.3f");
            changed |= ImGui::ColorEdit3("Albedo", &fog.albedo.x);
            changed |= ImGui::SliderFloat("Anisotropy", &fog.anisotropy, -0.9f, 0.9f, "%.2f");
            changed |= ImGui::DragFloat("Base Height", &fog.baseHeight, 0.1f);
            changed |= ImGui::DragFloat("Height Falloff", &fog.heightFalloff, 0.005f, 0.0f, 5.0f, "%.3f");
            changed |= ImGui::DragFloat("Max Distance", &fog.maxDistance, 1.0f, 1.0f, 2000.0f, "%.0f m");
            changed |= ImGui::ColorEdit3("Ambient Light", &fog.ambient.x, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);

            if (!fog.enabled)
                ImGui::EndDisabled();

            if (changed)
                world->SetDirty(true);

            ImGui::TreePop();
        }

        DrawDisplaySection(world);

        DrawGISection(world);

        DrawLightmapsSection(world);

        ImGui::Unindent();
    }
}
