#pragma once
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace Mus {
    // Optional work only: full/paused queues reject instead of delaying publication.
    template<class Resource>
    class DiskWriteQueue {
    public:
        // A GPU copy in progress returns false. Retain its byte charge and
        // yield to ready entries instead of waiting inside the renderer lock.
        using Write = std::function<bool(std::uint64_t, Resource&)>;
        explicit DiskWriteQueue(Write write, std::size_t limit = 8, std::uint64_t bytes = 128ull * 1024 * 1024)
            : write(std::move(write)), limit(limit), byteLimit(bytes) {}
        ~DiskWriteQueue() { Stop(); }
        DiskWriteQueue(const DiskWriteQueue&) = delete;
        DiskWriteQueue& operator=(const DiskWriteQueue&) = delete;

        bool Submit(std::uint64_t hash, Resource resource, std::uint64_t bytes) {
            std::lock_guard lock(mutex);
            if (stopped || paused || bytes > byteLimit) return false;
            for (auto& item : pending) {
                if (item.hash != hash) continue;
                if (bytes > byteLimit - activeBytes - (pendingBytes - item.bytes)) return false;
                pendingBytes = pendingBytes - item.bytes + bytes;
                item = {hash, std::move(resource), bytes};
                cv.notify_one();
                return true;
            }
            if (pending.size() + (active ? 1 : 0) >= limit || bytes > byteLimit - activeBytes - pendingBytes)
                return false;
            // A failed thread allocation must not strand a queued resource.
            if (!worker.joinable()) worker = std::thread([this] { Run(); });
            pending.push_back({hash, std::move(resource), bytes});
            pendingBytes += bytes;
            cv.notify_one();
            return true;
        }
        bool Busy() const {
            std::lock_guard lock(mutex);
            return active || !pending.empty();
        }
        bool IsWriting(std::uint64_t hash) const {
            std::lock_guard lock(mutex);
            return active && activeHash == hash;
        }
        // Caller serializes Pause/Resume/Stop with its lifecycle operations.
        void PauseAndDiscard() {
            std::unique_lock lock(mutex);
            paused = true;
            pending.clear();
            pendingBytes = 0;
            cv.wait(lock, [this] { return !active; });
        }
        void Resume() {
            std::lock_guard lock(mutex);
            paused = false;
            cv.notify_one();
        }
        void Stop() {
            {
                std::lock_guard lock(mutex);
                stopped = true;
                pending.clear();
                pendingBytes = 0;
            }
            cv.notify_all();
            if (worker.joinable()) worker.join();
        }
    private:
        using Clock = std::chrono::steady_clock;
        struct Item {
            std::uint64_t hash;
            Resource resource;
            std::uint64_t bytes;
            Clock::time_point readyAt{};
        };
        void Run() {
            for (;;) {
                Item item;
                {
                    std::unique_lock lock(mutex);
                    cv.wait(lock, [this] { return stopped || (!paused && !pending.empty()); });
                    if (stopped) return;
                    const auto now = Clock::now();
                    const auto ready = std::find_if(pending.begin(), pending.end(),
                        [&](const Item& candidate) { return candidate.readyAt <= now; });
                    if (ready == pending.end()) {
                        const auto wake = pending.front().readyAt;
                        cv.wait_until(lock, wake);
                        continue;
                    }
                    item = std::move(*ready);
                    pending.erase(ready);
                    pendingBytes -= item.bytes;
                    active = true;
                    activeHash = item.hash;
                    activeBytes = item.bytes;
                }
                bool done = true;
                try { done = write(item.hash, item.resource); }
                catch (...) { /* Optional cache failure never kills the writer. */ }
                if (done) item.resource = {};
                {
                    std::lock_guard lock(mutex);
                    if (!done && !paused && !stopped &&
                        std::none_of(pending.begin(), pending.end(), [&](const Item& other) { return other.hash == item.hash; })) {
                        item.readyAt = Clock::now() + std::chrono::milliseconds(1);
                        try {
                            pending.push_back(std::move(item));
                            pendingBytes += activeBytes;
                        } catch (...) { /* Optional cache can drop this retry. */ }
                    }
                    item.resource = {};
                    active = false;
                    activeBytes = 0;
                }
                cv.notify_all();
            }
        }
        Write write;
        const std::size_t limit;
        const std::uint64_t byteLimit;
        mutable std::mutex mutex;
        std::condition_variable cv;
        std::deque<Item> pending;
        std::uint64_t pendingBytes = 0, activeBytes = 0;
        std::uint64_t activeHash = 0;
        bool active = false, paused = false, stopped = false;
        std::thread worker;
    };
}
