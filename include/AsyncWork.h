#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <unordered_set>
#include <unordered_map>
#include <vector>

namespace Mus {
    // Tickets may outlive the owning TaskManager during static destruction.
    // Keep their synchronization and actor state independently owned.
    class ActorWorkState {
    public:
        bool CanCapture(std::size_t workers) const {
            std::lock_guard lock(mutex);
            // Keep at most two extra results queued for the frame thread.
            return actors.size() - installing < workers && actors.size() < workers + 2;
        }
        void AwaitInstallation(std::uint32_t id) {
            std::lock_guard lock(mutex);
            const auto it = actors.find(id);
            if (it != actors.end() && !it->second) {
                it->second = true;
                ++installing;
            }
        }
        std::size_t Count() const {
            std::lock_guard lock(mutex);
            return actors.size();
        }
        bool Any() const {
            std::lock_guard lock(mutex);
            return !actors.empty();
        }
        bool Contains(std::uint32_t id) const {
            std::lock_guard lock(mutex);
            return actors.find(id) != actors.end();
        }
        void Set(std::uint32_t id, bool busy) {
            std::lock_guard lock(mutex);
            if (busy) actors.try_emplace(id, false);
            else if (const auto it = actors.find(id); it != actors.end()) {
                if (it->second) --installing;
                actors.erase(it);
            }
        }
        void Clear() {
            std::lock_guard lock(mutex);
            actors.clear();
            installing = 0;
        }
        static std::shared_ptr<void> Claim(const std::shared_ptr<ActorWorkState>& state, std::uint32_t id) {
            auto ticket = std::shared_ptr<void>(nullptr, [state, id](void*) { state->Set(id, false); });
            state->Set(id, true);
            return ticket;
        }
    private:
        mutable std::mutex mutex;
        std::unordered_map<std::uint32_t, bool> actors;
        std::size_t installing = 0;
    };

    // A delay of N preserves the old N wrappers + one execution-pump semantics.
    // Callbacks are detached under the lock and invoked by the caller without it.
    class FrameTaskQueue {
    public:
        struct ReadyBatch {
            std::array<std::function<void()>, 4> callbacks;
            std::size_t count = 0;

            void DiscardFirst(std::size_t completed) noexcept {
                if (!completed) return;
                const auto remaining = count - completed;
                for (std::size_t i = 0; i < remaining; ++i)
                    callbacks[i] = std::move(callbacks[i + completed]);
                while (count > remaining) callbacks[--count] = nullptr;
            }
        };

        void Enqueue(std::int16_t delay, std::function<void()> callback,
            std::optional<std::uint32_t> refreshActor = std::nullopt) {
            std::lock_guard lock(mutex);
            const auto ticks = delay > 0 ? static_cast<std::uint64_t>(delay) : 0;
            auto& batch = pending[frame + ticks + 1];
            if (refreshActor && !batch.refreshActors.insert(*refreshActor).second) return;
            try {
                auto& entry = batch.callbacks.emplace_back();
                entry.callback = std::move(callback);
                entry.refreshActor = refreshActor;
            }
            catch (...) {
                if (refreshActor) batch.refreshActors.erase(*refreshActor);
                throw;
            }
        }

        void TakeReady(ReadyBatch& ready) {
            std::lock_guard lock(mutex);
            ++frame;
            auto it = pending.begin();
            while (ready.count < ready.callbacks.size() && it != pending.end() && it->first <= frame) {
                auto& batch = it->second;
                if (!batch.callbacks.empty()) {
                    auto& entry = batch.callbacks.front();
                    ready.callbacks[ready.count++] = std::move(entry.callback);
                    if (entry.refreshActor) batch.refreshActors.erase(*entry.refreshActor);
                    batch.callbacks.pop_front();
                }
                if (batch.callbacks.empty())
                    it = pending.erase(it);
            }
        }

    private:
        std::mutex mutex;
        std::uint64_t frame = 0;
        struct Batch {
            struct Entry {
                std::function<void()> callback;
                std::optional<std::uint32_t> refreshActor;
            };
            std::list<Entry> callbacks;
            std::unordered_set<std::uint32_t> refreshActors;
        };
        std::map<std::uint64_t, Batch> pending;
    };

    class SingleFlightGate {
    public:
        class Ticket {
        public:
            explicit Ticket(std::atomic<bool>& flag) : busy(flag) {}
            ~Ticket() { busy.store(false); }
            Ticket(const Ticket&) = delete;
            Ticket& operator=(const Ticket&) = delete;
        private:
            std::atomic<bool>& busy;
        };

        bool Busy() const { return busy.load(); }
        std::shared_ptr<Ticket> TryAcquire() {
            bool expected = false;
            if (!busy.compare_exchange_strong(expected, true))
                return {};
            try {
                return std::make_shared<Ticket>(busy);
            } catch (...) {
                busy.store(false);
                throw;
            }
        }
    private:
        std::atomic<bool> busy = false;
    };
}
