#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <string>

namespace Shard::Engine::Core {

    // PluginStreaming is for what a plugin streams on its own (a terrain's tiles) : the plugin sets its limit and reserves against it, the host reports it with the others.
    enum class BudgetCategory : uint8_t { TextureStreaming = 0, MeshStreaming, StreamingStaging, PluginStreaming, Count };

    // A limit of 0 means no limit. Reservations are cooperative : whoever allocates asks first.
    class MemoryBudget {
    public:
        void SetLimit(uint64_t bytes) { m_Limit.store(bytes, std::memory_order_relaxed); }
        uint64_t Limit() const { return m_Limit.load(std::memory_order_relaxed); }
        uint64_t Used() const { return m_Used.load(std::memory_order_relaxed); }
        uint64_t Peak() const { return m_Peak.load(std::memory_order_relaxed); }
        uint64_t Refused() const { return m_Refused.load(std::memory_order_relaxed); }
        bool Over() const { return Limit() != 0 && Used() > Limit(); }

        // A request larger than the whole limit passes when nothing else is reserved, so it cannot be stuck forever
        bool TryReserve(uint64_t bytes);
        void Reserve(uint64_t bytes);
        void Release(uint64_t bytes);
        void SetUsed(uint64_t bytes);

    private:
        void RaisePeak(uint64_t used);

        std::atomic<uint64_t> m_Limit{0};
        std::atomic<uint64_t> m_Used{0};
        std::atomic<uint64_t> m_Peak{0};
        std::atomic<uint64_t> m_Refused{0};
    };

    namespace MemoryBudgets {
        MemoryBudget& Get(BudgetCategory category);
        const char* Name(BudgetCategory category);
        std::string Report();
    }
}
