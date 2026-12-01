#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include "engine/platform/filesystem/io_scheduler.hpp"

using namespace Shard::Engine::Core::Platform;

namespace {
    std::string WriteTemp(const std::string& name, const std::string& content) {
        const auto path = std::filesystem::temp_directory_path() / name;
        std::ofstream(path, std::ios::binary) << content;
        return path.string();
    }

    struct Order {
        std::mutex mutex;
        std::vector<int> ids;
        std::function<void(IOResult&&)> Record(int id) {
            return [this, id](IOResult&&) { std::lock_guard<std::mutex> lock(mutex); ids.push_back(id); };
        }
    };

    IORequestDesc Request(const std::string& path, IOPriority priority, std::function<void(IOResult&&)> done) {
        IORequestDesc desc;
        desc.path = path;
        desc.priority = priority;
        desc.onComplete = std::move(done);
        return desc;
    }
}

TEST(IOScheduler, ReadsARange) {
    const std::string path = WriteTemp("shard_io_range.bin", "0123456789");
    IOScheduler scheduler;
    std::string got;
    IORequestDesc desc = Request(path, IOPriority::Normal, [&](IOResult&& r) { got.assign(r.data.begin(), r.data.end()); });
    desc.offset = 3;
    desc.size = 4;
    auto handle = scheduler.Submit(std::move(desc));
    scheduler.WaitIdle();
    EXPECT_EQ(got, "3456");
    EXPECT_EQ(handle->Status(), IOStatus::Done);
}

TEST(IOScheduler, ReportsFailures) {
    const std::string path = WriteTemp("shard_io_short.bin", "abc");
    EXPECT_FALSE(ReadFileRange(path, 4, 0).ok);
    EXPECT_FALSE(ReadFileRange(path, 1, 5).ok);
    EXPECT_FALSE(ReadFileRange(path + ".missing", 0, 0).ok);
    EXPECT_TRUE(ReadFileRange(path, 3, 0).ok);
}

TEST(IOScheduler, ServesUrgentRequestsFirst) {
    const std::string path = WriteTemp("shard_io_order.bin", "x");
    IOScheduler scheduler({1, 1000});
    Order order;
    scheduler.SetPaused(true);
    scheduler.Submit(Request(path, IOPriority::Idle, order.Record(4)));
    scheduler.Submit(Request(path, IOPriority::Normal, order.Record(2)));
    auto raised = scheduler.Submit(Request(path, IOPriority::Low, order.Record(0)));
    scheduler.Submit(Request(path, IOPriority::High, order.Record(1)));
    scheduler.Submit(Request(path, IOPriority::Normal, order.Record(3)));
    scheduler.SetPriority(raised, IOPriority::Critical);
    scheduler.SetPaused(false);
    scheduler.WaitIdle();
    EXPECT_EQ(order.ids, (std::vector<int>{0, 1, 2, 3, 4}));
}

TEST(IOScheduler, AgingPreventsStarvation) {
    const std::string path = WriteTemp("shard_io_aging.bin", "x");
    IOScheduler scheduler({1, 2});
    Order order;
    scheduler.SetPaused(true);
    scheduler.Submit(Request(path, IOPriority::Idle, order.Record(99)));
    for (int i = 0; i < 6; i++)
        scheduler.Submit(Request(path, IOPriority::Critical, order.Record(i)));
    scheduler.SetPaused(false);
    scheduler.WaitIdle();
    EXPECT_EQ(order.ids, (std::vector<int>{0, 1, 99, 2, 3, 4, 5}));
}

TEST(IOScheduler, CancelledRequestsNeverComplete) {
    const std::string path = WriteTemp("shard_io_cancel.bin", "x");
    IOScheduler scheduler;
    Order order;
    scheduler.SetPaused(true);
    auto handle = scheduler.Submit(Request(path, IOPriority::Normal, order.Record(1)));
    EXPECT_TRUE(scheduler.Cancel(handle));
    scheduler.SetPaused(false);
    scheduler.WaitIdle();
    EXPECT_TRUE(order.ids.empty());
    EXPECT_EQ(handle->Status(), IOStatus::Cancelled);
    EXPECT_EQ(scheduler.Stats().cancelled, 1u);
}
