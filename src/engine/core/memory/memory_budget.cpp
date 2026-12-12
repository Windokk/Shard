#include "engine/core/memory/memory_budget.hpp"

namespace Shard::Engine::Core {

    bool MemoryBudget::TryReserve(uint64_t bytes)
    {
        uint64_t used = m_Used.load(std::memory_order_relaxed);
        for (;;)
        {
            const uint64_t limit = Limit();
            if (limit != 0 && used != 0 && (used > limit || bytes > limit - used))
            {
                m_Refused.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            if (m_Used.compare_exchange_weak(used, used + bytes, std::memory_order_relaxed))
            {
                RaisePeak(used + bytes);
                return true;
            }
        }
    }

    void MemoryBudget::Reserve(uint64_t bytes)
    {
        RaisePeak(m_Used.fetch_add(bytes, std::memory_order_relaxed) + bytes);
    }

    void MemoryBudget::Release(uint64_t bytes)
    {
        uint64_t used = m_Used.load(std::memory_order_relaxed);
        while (!m_Used.compare_exchange_weak(used, used > bytes ? used - bytes : 0, std::memory_order_relaxed)) {}
    }

    void MemoryBudget::SetUsed(uint64_t bytes)
    {
        m_Used.store(bytes, std::memory_order_relaxed);
        RaisePeak(bytes);
    }

    void MemoryBudget::RaisePeak(uint64_t used)
    {
        uint64_t peak = m_Peak.load(std::memory_order_relaxed);
        while (peak < used && !m_Peak.compare_exchange_weak(peak, used, std::memory_order_relaxed)) {}
    }

    namespace MemoryBudgets {

        MemoryBudget& Get(BudgetCategory category)
        {
            static std::array<MemoryBudget, size_t(BudgetCategory::Count)> budgets;
            return budgets[size_t(category)];
        }

        const char* Name(BudgetCategory category)
        {
            switch (category)
            {
                case BudgetCategory::TextureStreaming: return "streamed textures";
                case BudgetCategory::MeshStreaming:    return "streamed meshes";
                case BudgetCategory::StreamingStaging: return "streaming staging";
                case BudgetCategory::PluginStreaming:  return "plugin streaming";
                default:                               return "?";
            }
        }

        std::string Report()
        {
            const auto mb = [](uint64_t bytes) { return std::to_string(bytes / (1024 * 1024)) + " MB"; };
            std::string text;
            for (size_t i = 0; i < size_t(BudgetCategory::Count); i++)
            {
                const MemoryBudget& budget = Get(BudgetCategory(i));
                if (i)
                    text += "\n";
                text += std::string(Name(BudgetCategory(i))) + " : " + mb(budget.Used()) + " / " +
                        (budget.Limit() ? mb(budget.Limit()) : std::string("unlimited")) + " (peak " + mb(budget.Peak()) + ")";
            }
            return text;
        }
    }
}
