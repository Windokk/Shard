#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/renderer/features/gi/gi_provider.hpp"

namespace Shard::Engine::Rendering {

    struct GIModelInfo
    {
        std::string id;
        std::string description;
    };

    // Type registration copied from RenderPipelineRegistry : a model is created by id, one instance per world.
    class GIRegistry
    {
        public:

            using Factory = std::function<std::unique_ptr<GIProvider>()>;

            static GIRegistry& Get();

            // Replaces an existing registration of the same id.
            void RegisterModel(const std::string& id, const std::string& description, Factory factory);

            bool UnregisterModel(const std::string& id);

            bool Has(const std::string& id) const;

            // Sorted by id.
            std::vector<GIModelInfo> List() const;

            // nullptr for an unknown id.
            std::unique_ptr<GIProvider> Create(const std::string& id) const;

        private:

            struct Entry
            {
                std::string description;
                Factory factory;
            };

            mutable std::mutex m_Mutex;
            std::unordered_map<std::string, Entry> m_Models;
    };

    // "off", "baked", "ddgi" (gi_builtin_models.cpp)
    void RegisterBuiltinGIModels();

    // The model a world's setting resolves to : "auto" gives "ddgi" (lightmap on statics, DDGI where a volume exists, else the sky), an unknown id gives "ddgi" too.
    std::string ResolveGIModel(const std::string& requested);

    // The id stored in settings when nothing is chosen : the current behaviour (lightmap on statics, DDGI if a volume exists, else IBL).
    constexpr const char* kGIModelAuto = "auto";

}
