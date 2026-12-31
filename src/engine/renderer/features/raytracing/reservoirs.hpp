#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include <glm/glm.hpp>

#include "engine/core/math/large_world.hpp"

namespace Shard::Engine::Rendering {
    class Renderer;
    class Texture2D;
}

namespace Shard::Engine::Rendering::Raytracing {

    // ReSTIR on NVIDIA's RTXDI library, in builds made with SHARD_RTXDI (cmake/ShardRTXDI.cmake ; developer builds only). Each pixel of the path tracer keeps a
    // sample in a reservoir, reused over time and between neighbours, and is lit by it : a point on a light (DI), then the point its diffuse ray landed on
    // (GI). Without the library every method says it has nothing.
    class Reservoirs
    {
        public:

            // What the reservoir passes need of the frame. The path tracer has bound the G-buffer, the traced scene, the lights and the emitters.
            struct View
            {
                glm::mat4 invViewProjection{1.0f};      // jittered as the G-buffer was drawn
                glm::vec3 cameraPosition{0.0f};
                glm::vec3 cameraForward{0.0f, 0.0f, -1.0f};
                Core::WorldPosition renderOrigin;
                uint32_t width = 0, height = 0;
                uint32_t terms = 0;                     // lighting terms drawn
                float mipBias = 0.0f;
                bool standOnTraced = false;
                uint32_t velocity = 0;                  // texture ; 0 : none, the history is not reused
                bool historyValid = false;              // of the velocity
                uint32_t localLights = 0, directionalLights = 0, emitters = 0;
                float emitterPower = 0.0f;
                int bounces = 1;                        // below 2 there is no indirect light to resample
                float fireflyClamp = 0.0f;              // 0 : none
                float indirectIntensity = 1.0f;         // of the light ReSTIR GI adds (cvar pt.indirect_intensity)
                uint32_t samples = 0;                   // frames already in the average
            };

            // What the path tracer is to leave to the reservoirs
            struct Plan
            {
                std::shared_ptr<Texture2D> direct;      // the light of the lights and emissive triangles on the first surfaces ; null : the tracer does its own
                bool indirect = false;                  // the tracer writes its samples at binding 43, and Finish adds their light
            };

            Reservoirs();
            ~Reservoirs();

            static bool IsBuilt();

            // Cvars pt.restir_di or pt.restir_gi, in a build that has the library
            static bool Wanted();

            // Of the cvars : what a still picture's average depends on
            static uint64_t SettingsKey();

            // Before the trace : the surfaces, then ReSTIR DI. Nothing in the plan : off, or not ready.
            Plan Begin(Renderer& renderer, const View& view);

            // After the trace, with a plan.indirect : ReSTIR GI, which adds its light to the traced picture (image 0) and averages it (image 1)
            void Finish(Renderer& renderer);

            // A frame went by without resampling : what was kept is stale
            void Drop();

            std::string Report() const;

        private:

            struct Impl;
            std::unique_ptr<Impl> m_Impl;
    };

}
