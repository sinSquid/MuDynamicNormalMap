#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>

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
            const bool burst = lastRequest && now - *lastRequest < 1250ms;
            if (immediate) urgent = true;
            due = burst && !urgent ? std::min(*deadline, now + 1200ms) : now;
            lastRequest = now;
            return slots;
        }
        bool Ready(Clock::time_point now) const { return !deadline || now >= due; }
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
}
