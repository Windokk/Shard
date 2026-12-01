#include <gtest/gtest.h>

#include "engine/core/memory/memory_budget.hpp"

using Shard::Engine::Core::MemoryBudget;

TEST(MemoryBudget, RefusesPastTheLimit) {
    MemoryBudget budget;
    budget.SetLimit(100);
    EXPECT_TRUE(budget.TryReserve(60));
    EXPECT_FALSE(budget.TryReserve(50));
    EXPECT_TRUE(budget.TryReserve(40));
    EXPECT_EQ(budget.Used(), 100u);
    EXPECT_EQ(budget.Peak(), 100u);
    EXPECT_EQ(budget.Refused(), 1u);
    budget.Release(500);
    EXPECT_EQ(budget.Used(), 0u);
}

TEST(MemoryBudget, OversizedRequestPassesWhenEmpty) {
    MemoryBudget budget;
    budget.SetLimit(10);
    EXPECT_TRUE(budget.TryReserve(50));
    EXPECT_TRUE(budget.Over());
    EXPECT_FALSE(budget.TryReserve(1));
}

TEST(MemoryBudget, ZeroMeansNoLimit) {
    MemoryBudget budget;
    EXPECT_TRUE(budget.TryReserve(1ull << 40));
    EXPECT_TRUE(budget.TryReserve(1ull << 40));
    EXPECT_FALSE(budget.Over());
}
