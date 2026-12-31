#include "profiler_panel.hpp"

#include "engine/world/engine.hpp"

#include "imgui/imgui.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include "apps/editor/gui/ui_scale.hpp"

namespace Shard::Editor::GUI{

    using Shard::Engine::Debugging::ProfileCategory;
    using Shard::Engine::Debugging::FrameProfile;
    using Shard::Engine::Debugging::Profiler;
    using Shard::Engine::Debugging::kProfileCategoryCount;

    static ImU32 CategoryColor(ProfileCategory category)
    {
        switch(category){
            case ProfileCategory::Physics:      return IM_COL32(231, 76, 60, 255);
            case ProfileCategory::Audio:        return IM_COL32(155, 89, 182, 255);
            case ProfileCategory::Scripting:    return IM_COL32(46, 204, 113, 255);
            case ProfileCategory::Rendering:    return IM_COL32(52, 152, 219, 255);
            case ProfileCategory::Input:        return IM_COL32(241, 196, 15, 255);
            case ProfileCategory::Presentation: return IM_COL32(230, 126, 34, 255);
            case ProfileCategory::Waiting:      return IM_COL32(86, 98, 112, 255);
            case ProfileCategory::Other:        return IM_COL32(127, 140, 141, 255);
            default:                            return IM_COL32(255, 255, 255, 255);
        }
    }

    static float ThreadCategoryMs(const Engine::Debugging::FrameProfile& frame, size_t category, bool renderThread)
    {
        const float renderMs = frame.renderCategoryMs[category];
        return renderThread ? renderMs : std::max(0.0f, frame.categoryMs[category] - renderMs);
    }

    static bool HasRenderThreadSamples(const Engine::Debugging::FrameProfile& frame)
    {
        return std::any_of(frame.renderCategoryMs.begin(), frame.renderCategoryMs.end(), [](float ms){ return ms > 0.0f; });
    }

    void ProfilerPanel::Draw()
    {
        ImGui::Begin("Profiler");

        Profiler* profiler = Engine::Core::GetEngine().GetProfiler();

        timeSinceRefresh += ImGui::GetIO().DeltaTime;
        if (timeSinceRefresh >= refreshIntervalSeconds)
        {
            displayedFrame = profiler->GetLastFrameProfile();
            timeSinceRefresh = 0.0f;
        }

        ImGui::SetNextItemWidth(Px(150.0f));
        ImGui::SliderFloat("Refresh interval", &refreshIntervalSeconds, 0.05f, 2.0f, "%.2f s");

        ImGui::Text("Main thread time: %.2f ms", displayedFrame.totalMs);
        ImGui::Text("Render thread time: %.2f ms", displayedFrame.renderMs);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("With a render thread : from the start of the frame on the main thread to the end of its swap on the render thread.\nWithout one (render.thread 0) : time the main thread spent drawing and presenting, already part of the main thread time.");

        // With the render thread a frame behind, frames alternate between cheap and waiting on the display. The average over the history is the sustained rate.
        {
            const auto& history = profiler->GetProfileHistory();
            const size_t count = profiler->GetProfileHistoryCount();
            float sum = 0.0f;
            for (size_t i = 0; i < count; i++)
                sum += history[i].totalMs;
            if (count > 0 && sum > 0.0f)
            {
                const float average = sum / static_cast<float>(count);
                ImGui::Text("Average (last %zu frames): %.2f ms (%.1f FPS)", count, average, 1000.0f / average);
            }
        }

        ImGui::Separator();
        const bool hasRenderThread = HasRenderThreadSamples(displayedFrame);

        ImGui::TextUnformatted("Main thread (last frame)");
        ImGui::TextDisabled("Click a category to expand its sub-counters");
        DrawBreakdown(displayedFrame, false);
        if (hasRenderThread)
        {
            ImGui::Separator();
            ImGui::TextUnformatted("Render thread (last frame)");
            ImGui::TextDisabled("Runs in parallel with the main thread");
            DrawBreakdown(displayedFrame, true);
        }

        ImGui::Separator();
        ImGui::TextUnformatted(hasRenderThread ? "Main thread history" : "History");
        DrawHistory(*profiler, false);
        if (hasRenderThread)
        {
            ImGui::TextUnformatted("Render thread history");
            DrawHistory(*profiler, true);
        }
        ImGui::TextDisabled("White line = 16.6 ms (60 FPS budget)");

        ImGui::End();
    }

    void ProfilerPanel::DrawBreakdown(const FrameProfile& frame, bool renderThread)
    {
        ImGui::PushID(renderThread);

        struct Entry { ProfileCategory category; float ms; };

        std::array<Entry, kProfileCategoryCount> entries{};
        for (size_t i = 0; i < kProfileCategoryCount; i++)
            entries[i] = { static_cast<ProfileCategory>(i), ThreadCategoryMs(frame, i, renderThread) };

        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b){
            return a.ms > b.ms;
        });

        // Shares are of this thread's own frame.
        float categorySum = 0.0f;
        for (const Entry& entry : entries)
            categorySum += entry.ms;
        const float denominator = std::max(renderThread ? frame.renderMs : frame.totalMs, categorySum);

        ImVec2 barPos = ImGui::GetCursorScreenPos();
        ImVec2 barSize = ImVec2(ImGui::GetContentRegionAvail().x, Px(20.0f));
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(barPos, ImVec2(barPos.x + barSize.x, barPos.y + barSize.y), IM_COL32(30, 30, 30, 255));

        float x = barPos.x;
        for (const Entry& entry : entries)
        {
            if (denominator <= 0.0f || entry.ms <= 0.0f)
                continue;

            float w = (entry.ms / denominator) * barSize.x;
            draw->AddRectFilled(ImVec2(x, barPos.y), ImVec2(x + w, barPos.y + barSize.y), CategoryColor(entry.category));
            x += w;
        }
        ImGui::Dummy(barSize);

        ImGui::Spacing();

        for (size_t i = 0; i < entries.size(); i++)
        {
            const Entry& entry = entries[i];
            float pct = denominator > 0.0f ? (entry.ms / denominator) * 100.0f : 0.0f;
            int categoryIndex = static_cast<int>(entry.category);
            bool isSelected = (selectedCategory == categoryIndex);

            ImGui::PushID(categoryIndex);

            ImVec4 swatch = ImGui::ColorConvertU32ToFloat4(CategoryColor(entry.category));
            ImGui::ColorButton("##swatch", swatch, ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder, Px(12, 12));
            ImGui::SameLine();

            bool isTop = (i == 0 && entry.ms > 0.0f);
            if (isTop)
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.3f, 1.0f));

            char label[128];
            snprintf(label, sizeof(label), "%-12s %6.2f ms (%4.1f%%)", Engine::Debugging::ProfileCategoryName(entry.category), entry.ms, pct);

            if (ImGui::Selectable(label, isSelected))
                selectedCategory = isSelected ? -1 : categoryIndex;

            if (isTop)
                ImGui::PopStyleColor();

            if (entry.category == ProfileCategory::Waiting && ImGui::IsItemHovered())
                ImGui::SetTooltip("The main thread is idle, waiting for the render thread (vsync / GPU pacing).\nNot work : a frame made of this is limited by the display or the GPU.");
            else if (entry.category == ProfileCategory::Presentation && ImGui::IsItemHovered())
                ImGui::SetTooltip("Handing the picture to the display : it blocks on vsync / the swapchain / the GPU, so it is waiting more than work.\nTaken on the render thread, a frame or so behind : a hitch (a resize, a swapchain rebuild) shows here against a later, shorter frame.");
            else if (entry.category == ProfileCategory::Rendering && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", renderThread ? "Drawing the frame." : "Snapshot extraction, or the whole drawing without a render thread.");

            if (isSelected && entry.category == ProfileCategory::Rendering)
                DrawRenderingDetail(frame, renderThread, entry.ms);

            ImGui::PopID();
        }

        ImGui::PopID();
    }

    // The rows, "Other" included, add up to this thread's Rendering time
    void ProfilerPanel::DrawRenderingDetail(const FrameProfile& frame, bool renderThread, float renderingMs)
    {
        struct Row { const char* name; float ms; };

        std::array<Row, Engine::Debugging::kRenderSubSampleCount> rows{};
        size_t count = 0;
        float listed = 0.0f;
        for (size_t s = 0; s < Engine::Debugging::kRenderSubSampleCount; s++)
        {
            const float ms = renderThread ? frame.renderThreadSubMs[s] : frame.renderSubMs[s] - frame.renderThreadSubMs[s];
            if (ms < 0.005f)
                continue;       // would read 0.00 : counted in Other
            rows[count++] = { Engine::Debugging::RenderSubSampleName(static_cast<Engine::Debugging::RenderSubSample>(s)), ms };
            listed += ms;
        }
        std::sort(rows.begin(), rows.begin() + count, [](const Row& a, const Row& b){ return a.ms > b.ms; });

        const float total = std::max(renderingMs, listed);
        const auto draw = [total](const char* name, float ms){
            ImGui::TextDisabled("%-18s %6.2f ms (%4.1f%% of Rendering)", name, ms, total > 0.0f ? (ms / total) * 100.0f : 0.0f);
        };

        ImGui::Indent(Px(20.0f));
        for (size_t i = 0; i < count; i++)
            draw(rows[i].name, rows[i].ms);
        draw("Other", total - listed);
        ImGui::Unindent(Px(20.0f));
    }

    void ProfilerPanel::DrawHistory(const Profiler& profiler, bool renderThread)
    {
        const auto& history = profiler.GetProfileHistory();
        size_t count = profiler.GetProfileHistoryCount();
        size_t cursor = profiler.GetProfileHistoryCursor();

        if (count == 0)
        {
            ImGui::TextDisabled("Not enough frames yet.");
            return;
        }

        float maxMs = 16.6f;
        for (size_t i = 0; i < count; i++)
        {
            float stack = 0.0f;
            for (size_t c = 0; c < kProfileCategoryCount; c++)
                stack += ThreadCategoryMs(history[i], c, renderThread);
            maxMs = std::max(maxMs, stack);
        }
        maxMs *= 1.1f;

        ImVec2 size = ImVec2(ImGui::GetContentRegionAvail().x, Px(120.0f));
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImVec2 p1 = ImVec2(p0.x + size.x, p0.y + size.y);

        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(p0, p1, IM_COL32(20, 20, 20, 255));
        draw->PushClipRect(p0, p1, true);

        float colWidth = size.x / static_cast<float>(Profiler::kHistoryLength);

        for (size_t i = 0; i < count; i++)
        {
            size_t idx = (cursor + Profiler::kHistoryLength - count + i) % Profiler::kHistoryLength;
            const FrameProfile& frame = history[idx];

            float x0 = p0.x + i * colWidth;
            float x1 = x0 + colWidth + 1.0f;

            float yBase = p1.y;
            for (size_t c = 0; c < kProfileCategoryCount; c++)
            {
                float h = (ThreadCategoryMs(frame, c, renderThread) / maxMs) * size.y;
                if (h <= 0.0f)
                    continue;

                float yTop = std::max(yBase - h, p0.y);
                draw->AddRectFilled(ImVec2(x0, yTop), ImVec2(x1, yBase), CategoryColor(static_cast<ProfileCategory>(c)));
                yBase = yTop;
            }
        }

        float y60 = p1.y - (16.6f / maxMs) * size.y;
        draw->AddLine(ImVec2(p0.x, y60), ImVec2(p1.x, y60), IM_COL32(255, 255, 255, 130), Px(3.0f));

        draw->PopClipRect();

        ImGui::Dummy(size);
    }
}
