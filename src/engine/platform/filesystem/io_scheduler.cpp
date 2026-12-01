#include "engine/platform/filesystem/io_scheduler.hpp"

#include "engine/platform/thread/thread.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace Shard::Engine::Core::Platform {

    IOResult ReadFileRange(const std::string& path, uint64_t offset, uint64_t size)
    {
        IOResult result;
        std::ifstream file(std::filesystem::u8path(path), std::ios::binary | std::ios::ate);
        if (!file)
        {
            result.error = "can't open " + path;
            return result;
        }

        const uint64_t length = static_cast<uint64_t>(file.tellg());
        if (offset > length || (size != 0 && size > length - offset))
        {
            result.error = "range past the end of " + path;
            return result;
        }

        const uint64_t wanted = size != 0 ? size : length - offset;
        result.data.resize(static_cast<size_t>(wanted));
        file.seekg(static_cast<std::streamoff>(offset));
        if (wanted > 0 && !file.read(reinterpret_cast<char*>(result.data.data()), static_cast<std::streamsize>(wanted)))
        {
            result.data.clear();
            result.error = "can't read " + path;
            return result;
        }

        result.ok = true;
        return result;
    }

    IOStatus IORequest::Status() const
    {
        std::lock_guard<std::mutex> lock(m_Owner->m_Mutex);
        return m_Status;
    }

    IOPriority IORequest::Priority() const
    {
        std::lock_guard<std::mutex> lock(m_Owner->m_Mutex);
        return m_Desc.priority;
    }

    IOScheduler& IOScheduler::Get()
    {
        static IOScheduler scheduler;
        return scheduler;
    }

    IOScheduler::IOScheduler(IOSchedulerDesc desc) : m_Desc(desc)
    {
        const unsigned count = std::max(1u, m_Desc.threadCount);
        m_Threads.reserve(count);
        for (unsigned i = 0; i < count; i++)
            m_Threads.emplace_back([this, i] { ThreadMain(i); });
    }

    IOScheduler::~IOScheduler()
    {
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Stopping = true;
            for (auto& queue : m_Queues)
            {
                for (const IORequestHandle& request : queue)
                {
                    request->m_Status = IOStatus::Cancelled;
                    m_Stats.cancelled++;
                }
                queue.clear();
            }
        }
        m_Wake.notify_all();
        for (std::thread& thread : m_Threads)
            thread.join();
    }

    IORequestHandle IOScheduler::Submit(IORequestDesc desc)
    {
        auto request = std::make_shared<IORequest>();
        request->m_Desc = std::move(desc);
        request->m_Desc.priority = std::min(request->m_Desc.priority, IOPriority::Idle);
        request->m_Owner = this;
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            request->m_Passed = m_Picks;
            request->m_Sequence = m_Submitted++;
            m_Queues[size_t(request->m_Desc.priority)].push_back(request);
        }
        m_Wake.notify_one();
        return request;
    }

    bool IOScheduler::Cancel(const IORequestHandle& request)
    {
        if (!request)
            return false;

        std::unique_lock<std::mutex> lock(m_Mutex);
        if (request->m_Status == IOStatus::Queued)
        {
            auto& queue = m_Queues[size_t(request->m_Desc.priority)];
            queue.erase(std::remove(queue.begin(), queue.end(), request), queue.end());
            request->m_Status = IOStatus::Cancelled;
            m_Stats.cancelled++;
            const bool idle = IdleLocked();
            lock.unlock();
            if (idle)
                m_Idle.notify_all();
            return true;
        }
        if (request->m_Status == IOStatus::Reading)
        {
            request->m_CancelWanted = true;
            return true;
        }
        return request->m_Status == IOStatus::Cancelled;
    }

    void IOScheduler::SetPriority(const IORequestHandle& request, IOPriority priority)
    {
        if (!request)
            return;

        std::lock_guard<std::mutex> lock(m_Mutex);
        priority = std::min(priority, IOPriority::Idle);
        if (request->m_Status != IOStatus::Queued || request->m_Desc.priority == priority)
            return;

        auto& from = m_Queues[size_t(request->m_Desc.priority)];
        from.erase(std::remove(from.begin(), from.end(), request), from.end());
        request->m_Desc.priority = priority;
        m_Queues[size_t(priority)].push_back(request);
    }

    void IOScheduler::SetPaused(bool paused)
    {
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Paused = paused;
        }
        m_Wake.notify_all();
    }

    bool IOScheduler::IdleLocked() const
    {
        return m_Stats.reading == 0 && std::all_of(m_Queues.begin(), m_Queues.end(), [](const auto& queue) { return queue.empty(); });
    }

    void IOScheduler::WaitIdle()
    {
        std::unique_lock<std::mutex> lock(m_Mutex);
        m_Idle.wait(lock, [this] { return IdleLocked(); });
    }

    IOSchedulerStats IOScheduler::Stats() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        IOSchedulerStats stats = m_Stats;
        for (size_t i = 0; i < m_Queues.size(); i++)
            stats.queued[i] = static_cast<uint32_t>(m_Queues[i].size());
        return stats;
    }

    IORequestHandle IOScheduler::PickLocked()
    {
        size_t chosen = m_Queues.size();
        for (size_t i = 0; i < m_Queues.size(); i++)
        {
            if (m_Queues[i].empty())
                continue;
            if (chosen == m_Queues.size())
                chosen = i;
            else if (m_Picks - m_Queues[i].front()->m_Passed >= m_Desc.agingThreshold &&
                     m_Queues[i].front()->m_Sequence < m_Queues[chosen].front()->m_Sequence)
                chosen = i;
        }
        if (chosen == m_Queues.size())
            return nullptr;

        IORequestHandle request = std::move(m_Queues[chosen].front());
        m_Queues[chosen].pop_front();
        m_Picks++;
        return request;
    }

    void IOScheduler::ThreadMain(unsigned index)
    {
        SetCurrentThreadName("Shard Stream " + std::to_string(index));

        std::unique_lock<std::mutex> lock(m_Mutex);
        for (;;)
        {
            m_Wake.wait(lock, [this] {
                return m_Stopping || (!m_Paused && std::any_of(m_Queues.begin(), m_Queues.end(), [](const auto& queue) { return !queue.empty(); }));
            });
            if (m_Stopping)
                return;

            IORequestHandle request = PickLocked();
            if (!request)
                continue;
            request->m_Status = IOStatus::Reading;
            m_Stats.reading++;
            lock.unlock();

            IOResult result = ReadFileRange(request->m_Desc.path, request->m_Desc.offset, request->m_Desc.size);

            lock.lock();
            const bool cancelled = request->m_CancelWanted;
            const bool ok = result.ok;
            const uint64_t bytes = result.data.size();
            std::function<void(IOResult&&)> callback = std::move(request->m_Desc.onComplete);
            lock.unlock();

            if (!cancelled && callback)
            {
                try { callback(std::move(result)); }
                catch (...) {}
            }
            callback = nullptr;

            lock.lock();
            request->m_Status = cancelled ? IOStatus::Cancelled : (ok ? IOStatus::Done : IOStatus::Failed);
            m_Stats.reading--;
            (cancelled ? m_Stats.cancelled : (ok ? m_Stats.completed : m_Stats.failed))++;
            m_Stats.bytesRead += bytes;
            if (IdleLocked())
                m_Idle.notify_all();
        }
    }
}
