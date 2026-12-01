#pragma once

#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine/platform/filesystem/async_io.hpp"

namespace Shard::Engine::Core::Platform {

    enum class IOPriority : uint8_t { Critical = 0, High, Normal, Low, Idle, Count };

    enum class IOStatus : uint8_t { Queued, Reading, Done, Failed, Cancelled };

    struct IORequestDesc {
        std::string path;
        uint64_t offset = 0;
        uint64_t size = 0;
        IOPriority priority = IOPriority::Normal;
        // Runs on an IO thread, exactly once unless the request is cancelled before it. Keep it short : hand heavy work to the job system.
        std::function<void(IOResult&&)> onComplete;
    };

    class IORequest {
    public:
        IOStatus Status() const;
        IOPriority Priority() const;
        const std::string& Path() const { return m_Desc.path; }

    private:
        friend class IOScheduler;
        IORequestDesc m_Desc;
        IOStatus m_Status = IOStatus::Queued;
        bool m_CancelWanted = false;
        uint64_t m_Passed = 0;
        uint64_t m_Sequence = 0;
        class IOScheduler* m_Owner = nullptr;
    };

    using IORequestHandle = std::shared_ptr<IORequest>;

    struct IOSchedulerDesc {
        unsigned threadCount = 2;
        unsigned agingThreshold = 32;
    };

    struct IOSchedulerStats {
        std::array<uint32_t, size_t(IOPriority::Count)> queued{};
        uint32_t reading = 0;
        uint64_t completed = 0;
        uint64_t failed = 0;
        uint64_t cancelled = 0;
        uint64_t bytesRead = 0;
    };

    class IOScheduler {
    public:
        explicit IOScheduler(IOSchedulerDesc desc = {});
        ~IOScheduler();

        IOScheduler(const IOScheduler&) = delete;
        IOScheduler& operator=(const IOScheduler&) = delete;

        static IOScheduler& Get();

        IORequestHandle Submit(IORequestDesc desc);

        // True when onComplete will never run. A read already started finishes, its result is dropped.
        bool Cancel(const IORequestHandle& request);

        void SetPriority(const IORequestHandle& request, IOPriority priority);

        void WaitIdle();

        void SetPaused(bool paused);

        IOSchedulerStats Stats() const;

    private:
        friend class IORequest;

        void ThreadMain(unsigned index);
        IORequestHandle PickLocked();
        bool IdleLocked() const;

        IOSchedulerDesc m_Desc;
        mutable std::mutex m_Mutex;
        std::condition_variable m_Wake;
        std::condition_variable m_Idle;
        std::array<std::deque<IORequestHandle>, size_t(IOPriority::Count)> m_Queues;
        std::vector<std::thread> m_Threads;
        IOSchedulerStats m_Stats;
        uint64_t m_Picks = 0;
        uint64_t m_Submitted = 0;
        bool m_Paused = false;
        bool m_Stopping = false;
    };

    IOResult ReadFileRange(const std::string& path, uint64_t offset, uint64_t size);
}
