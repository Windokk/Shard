#pragma once

#include "engine/world/actor.hpp"

#include "imgui/imgui.h"

#include <memory>

namespace Shard::Editor::GUI::ActorPicker
{
    /// The payload the level tree sets while dragging actors: an array of actor IDs (int)
    inline constexpr const char* kActorsPayload = "SHARD_OUTLINER_ACTORS";

    namespace detail
    {
        struct State
        {
            ImGuiID owner = 0;                          // the field that asked for an actor, 0 when nobody is picking
            int lastTouchFrame = -100;                  // the last frame the owner's widget was drawn
            std::weak_ptr<Engine::Objects::Actor> result;
            bool hasResult = false;
        };

        inline State& Get() { static State state; return state; }
    }

    /// A field started picking: the next actor clicked in the viewport or the level tree goes to it
    inline void Begin(ImGuiID owner)
    {
        detail::State& s = detail::Get();
        s = {};
        s.owner = owner;
        s.lastTouchFrame = ImGui::GetFrameCount();
    }

    inline void Cancel() { detail::Get() = {}; }

    inline bool IsPicking(ImGuiID owner) { return owner != 0 && detail::Get().owner == owner; }

    /// The field calls it every frame it is drawn while picking: a picker whose field vanished (selection changed) stops by itself
    inline void Touch(ImGuiID owner)
    {
        detail::State& s = detail::Get();
        if (s.owner == owner)
            s.lastTouchFrame = ImGui::GetFrameCount();
    }

    /// True while some field waits for an actor: the viewport and the level tree then pick instead of selecting
    inline bool Active()
    {
        detail::State& s = detail::Get();
        if (s.owner == 0)
            return false;
        if (ImGui::GetFrameCount() - s.lastTouchFrame > 2)
        {
            s = {};
            return false;
        }
        return true;
    }

    /// Hands an actor to the field that waits. False (and nothing done) if no one waits or the actor is null
    inline bool Submit(const std::shared_ptr<Engine::Objects::Actor>& actor)
    {
        if (!Active() || !actor)
            return false;
        detail::State& s = detail::Get();
        s.result = actor;
        s.hasResult = true;
        return true;
    }

    /// The field collects what was picked for it, once
    inline bool Take(ImGuiID owner, std::shared_ptr<Engine::Objects::Actor>& out)
    {
        detail::State& s = detail::Get();
        if (s.owner != owner || !s.hasResult)
            return false;
        out = s.result.lock();
        s = {};
        return out != nullptr;
    }
}
