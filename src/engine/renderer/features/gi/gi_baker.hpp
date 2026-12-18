#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "engine/assets/vfs/filesystem.hpp"
#include "engine/renderer/features/lighting/lightmap_data.hpp"
#include "engine/renderer/rhi/render_snapshot.hpp"

namespace Shard::Engine::Rendering {

    class LightmapManager;
    class ProbeManager;

    // What a model can bake. A bake belongs to the data, not to the model in use : the lightmap baker is reachable even when the world's model is not "baked".
    enum class GIBakeKind { Lightmaps, Probes };

    struct GIBakeStatus
    {
        bool baking = false;
        float progress = 0.0f;
        const char* phase = "";
        bool lastSucceeded = false;

        // Probes only : the BVH the bake traces against is built first, also when no bake was asked for.
        bool preparing = false;
        float preparationProgress = 0.0f;
        const char* preparationPhase = "";

        // Probes only : the volume being baked (0 when none)
        uint64_t bakingKey = 0;
    };

    struct GIBakeRequest
    {
        // Probes : the render key of the volume to bake.
        uint64_t key = 0;

        // Lightmaps : how to bake.
        LightmapSettings lightmapSettings;

        // Where the result goes.
        Filesystem::Path file;
    };

    // Bake control seen by the editor, the engine, the console and the components, in place of the direct manager calls.
    class IGIBaker
    {
        public:

            virtual ~IGIBaker() = default;

            virtual GIBakeKind Kind() const = 0;

            virtual GIBakeStatus GetStatus() const = 0;

            // false when the bake could not start (see the log).
            virtual bool Begin(const RenderSnapshot& scene, const GIBakeRequest& request) = 0;

            virtual void Cancel() = 0;

            // Probes : the volume `key` holds baked data. Lightmaps : the world has baked pages (the key is ignored).
            virtual bool IsBaked(uint64_t key) const = 0;

            // Hands over baked data that was loaded or just baked (LightmapData / ProbeBakeData). The type follows Kind().
            virtual void ProvideBakedData(const std::string& path, std::shared_ptr<const void> data) = 0;
    };

    std::unique_ptr<IGIBaker> MakeLightmapBaker(std::shared_ptr<LightmapManager> manager);
    std::unique_ptr<IGIBaker> MakeProbeBaker(std::shared_ptr<ProbeManager> manager);

}
