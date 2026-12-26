#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <map>
#include <set>
#include <span>

namespace Mus {
    // Access under updateSlotQueueLock. Only the worker transitions a capture
    // to Generating; a newer request can reclaim its slots until that point.
    class ActorRefresh {
    public:
        using Clock = std::chrono::steady_clock;
        struct Capture {
            enum class State { Captured, Superseded, Generating };
            std::atomic<State> state{State::Captured};
            const std::uint32_t slots;
            const Clock::time_point deadline;

            Capture(std::uint32_t mask, Clock::time_point limit) : slots(mask), deadline(limit) {}
            bool BeginGeneration() {
                auto expected = State::Captured;
                return state.compare_exchange_strong(expected, State::Generating);
            }
        };

        std::uint32_t Supersede(Clock::time_point now) {
            if (auto previous = active.lock(); previous && now < previous->deadline) {
                auto expected = Capture::State::Captured;
                if (previous->state.compare_exchange_strong(expected, Capture::State::Superseded)) {
                    if (!deadline || previous->deadline < *deadline) deadline = previous->deadline;
                    return previous->slots;
                }
            }
            return 0;
        }
        // A single request runs immediately. During a burst wait for quiet,
        // but retain the original deadline even if a snapshot was superseded.
        std::uint32_t Request(std::uint32_t slots, Clock::time_point now, bool immediate) {
            using namespace std::chrono_literals;
            slots |= Supersede(now);
            if (!deadline) deadline = now + 2400ms;
            constexpr auto quiet = 1200ms;
            const bool burst = lastRequest && now - *lastRequest < quiet;
            if (immediate) urgent = true;
            due = burst && !urgent ? std::min(*deadline, now + quiet) : now;
            lastRequest = now;
            return slots;
        }
        bool Ready(Clock::time_point now) const { return !deadline || now >= due; }
        Clock::time_point Due() const { return due; }
        std::shared_ptr<Capture> Start(std::uint32_t slots, Clock::time_point now) {
            auto request = std::make_shared<Capture>(slots, urgent ? now : deadline.value_or(now));
            active = request;
            deadline.reset();
            urgent = false;
            return request;
        }
    private:
        std::optional<Clock::time_point> lastRequest;
        std::optional<Clock::time_point> deadline;
        Clock::time_point due{};
        std::weak_ptr<Capture> active;
        bool urgent = false;
    };

    // Both indexes and the ordinary ready queue share updateSlotQueueLock.
    // Each sleeping actor has one deadline, even under continuous morph events.
    class DeferredRefreshes {
    public:
        using Clock = ActorRefresh::Clock;
        using Id = std::uint32_t;
        using Slots = std::uint32_t;
        using ReadyQueue = std::map<Id, Slots>;

        void Queue(ReadyQueue& ready, Id id, Slots slots, Clock::time_point due, Clock::time_point now) {
            if (due <= now) {
                auto& target = ready[id];
                target |= slots | Take(id);
                return;
            }
            const auto existing = ready.find(id);
            if (existing != ready.end()) slots |= existing->second;
            auto [it, inserted] = waiting.try_emplace(id);
            auto& entry = it->second;
            if (inserted || entry.due != due) {
                try { schedule.emplace(due, id); }
                catch (...) {
                    if (inserted) waiting.erase(it);
                    throw;
                }
                if (!inserted) schedule.erase({entry.due, id});
                entry.due = due;
            }
            entry.slots |= slots;
            if (existing != ready.end()) ready.erase(existing);
        }
        Slots Take(Id id) {
            const auto it = waiting.find(id);
            if (it == waiting.end()) return 0;
            const auto entry = it->second;
            schedule.erase({entry.due, id});
            waiting.erase(it);
            return entry.slots;
        }
        void Retry(ReadyQueue& ready, Id id, Slots slots) {
            // A fresh request can arrive while the old capture is in progress.
            const auto it = waiting.find(id);
            if (it != waiting.end()) it->second.slots |= slots;
            else ready[id] |= slots;
        }
        void Promote(ReadyQueue& ready, Clock::time_point now) {
            for (unsigned count = 0; count < 32 && !schedule.empty() && schedule.begin()->first <= now; ++count) {
                const auto id = schedule.begin()->second;
                auto& target = ready[id];
                target |= Take(id);
            }
        }
        // Periodic membership checks also cover scenes entirely inside a quiet window.
        std::size_t ObserveDue(std::span<Id> ids, Clock::time_point now) {
            if (waiting.empty() || now < nextPoll) return 0;
            nextPoll = now + std::chrono::milliseconds(100);
            auto it = waiting.upper_bound(cursor);
            const auto count = std::min(ids.size(), waiting.size());
            for (std::size_t i = 0; i < count; ++i) {
                if (it == waiting.end()) it = waiting.begin();
                ids[i] = cursor = it++->first;
            }
            return count;
        }
        const auto& Waiting() const { return waiting; }
        void Clear() {
            waiting.clear();
            schedule.clear();
            nextPoll = {};
            cursor = 0;
        }
    private:
        struct Entry { Clock::time_point due{}; Slots slots{}; };
        std::map<Id, Entry> waiting;
        std::set<std::pair<Clock::time_point, Id>> schedule;
        Clock::time_point nextPoll{};
        Id cursor = 0;
    };
}
