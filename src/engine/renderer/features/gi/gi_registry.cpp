#include "gi_registry.hpp"

#include <algorithm>

namespace Shard::Engine::Rendering {

    std::string ResolveGIModel(const std::string& requested)
    {
        // The screen-space model was removed : the worlds that asked for it get the radiance cascades, the model that replaced it
        if (requested == "ssgi")
            return GIRegistry::Get().Has("rc") ? "rc" : "ddgi";

        if (requested == kGIModelAuto || !GIRegistry::Get().Has(requested))
            return "ddgi";
        return requested;
    }

    GIRegistry& GIRegistry::Get()
    {
        static GIRegistry registry;
        return registry;
    }

    void GIRegistry::RegisterModel(const std::string& id, const std::string& description, Factory factory)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Models[id] = Entry{description, std::move(factory)};
    }

    bool GIRegistry::UnregisterModel(const std::string& id)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Models.erase(id) > 0;
    }

    bool GIRegistry::Has(const std::string& id) const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Models.count(id) != 0;
    }

    std::vector<GIModelInfo> GIRegistry::List() const
    {
        std::vector<GIModelInfo> out;
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            out.reserve(m_Models.size());
            for (const auto& [id, entry] : m_Models)
                out.push_back(GIModelInfo{id, entry.description});
        }
        std::sort(out.begin(), out.end(), [](const GIModelInfo& a, const GIModelInfo& b) { return a.id < b.id; });
        return out;
    }

    std::unique_ptr<GIProvider> GIRegistry::Create(const std::string& id) const
    {
        Factory factory;
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            auto it = m_Models.find(id);
            if (it == m_Models.end())
                return nullptr;
            factory = it->second.factory;
        }
        return factory ? factory() : nullptr;
    }

}
