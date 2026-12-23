#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>

namespace Mus {
    // TaskManager holds updateSlotQueueLock for changes to these records.
    class SceneRefreshQueue {
    public:
        using Clock = std::chrono::steady_clock;
        struct Job {
            explicit Job(std::uint32_t requestedSlots) : slots(requestedSlots) {}
            const std::uint32_t slots;
            std::atomic<bool> superseded{false};
        };
        struct Entry {
            std::weak_ptr<Job> job;
            std::function<void()> restoreLayer;
            std::uint32_t slots = 0;
            bool held = false;
            bool needsScan = false;
            std::uint64_t scheduledRefresh = 0;
            std::optional<Clock::time_point> resumeAt;
        };

        std::shared_ptr<Job> Track(std::uint32_t id, std::uint32_t slots) {
            auto job = std::make_shared<Job>(slots);
            actors[id].job = job;
            return job;
        }

        Entry* Observe(std::uint32_t id, bool inScene, bool skippedScan, Clock::time_point now,
            std::uint32_t allSlots) {
            auto it = actors.find(id);
            if (inScene) {
                auto& entry = it == actors.end() ? actors.try_emplace(id).first->second : it->second;
                entry.held = true;
                entry.resumeAt.reset();
                entry.needsScan |= skippedScan;
                if (entry.scheduledRefresh) {
                    entry.scheduledRefresh = 0;
                    entry.slots |= allSlots;
                }
                if (auto job = entry.job.lock(); job && !job->superseded.exchange(true))
                    entry.slots |= job->slots;
                return &entry;
            }
            if (it == actors.end() || !it->second.held) return nullptr;
            auto& entry = it->second;
            if (!entry.resumeAt) entry.resumeAt = now + settleTime;
            entry.needsScan |= skippedScan;
            return &entry;
        }

        bool MergeHeld(std::uint32_t id, std::uint32_t slots) {
            const auto it = actors.find(id);
            if (it == actors.end() || !it->second.held) return false;
            it->second.slots |= slots;
            return true;
        }

        std::optional<std::uint64_t> Schedule(std::uint32_t id) {
            auto& entry = actors[id];
            if (entry.scheduledRefresh) return std::nullopt;
            entry.scheduledRefresh = ++nextSchedule;
            return entry.scheduledRefresh;
        }

        bool ConsumeSchedule(std::uint32_t id, std::uint64_t token) {
            const auto found = actors.find(id);
            if (found == actors.end() || found->second.scheduledRefresh != token) return false;
            found->second.scheduledRefresh = 0;
            return true;
        }

        void Clear() {
            for (auto& [id, entry] : actors)
                if (auto job = entry.job.lock()) job->superseded.store(true);
            actors.clear();
        }

        static constexpr auto settleTime = std::chrono::milliseconds(400);
        std::map<std::uint32_t, Entry> actors;
    private:
        std::uint64_t nextSchedule = 0;
    };
}
