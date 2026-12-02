#include "../include/SceneRefreshQueue.h"
#include <cassert>

int main() {
    using Queue = Mus::SceneRefreshQueue;
    const auto start = Queue::Clock::time_point{};
    constexpr std::uint32_t head = 1, body = 4, hands = 8;
    Queue queue;
    const auto job = queue.Track(10, hands);
    const auto otherJob = queue.Track(20, head);
    assert(!queue.Observe(10, false, false, start, ~0u));
    auto* actor = queue.Observe(10, true, true, start, ~0u);
    assert(actor && actor->held && actor->needsScan && !actor->resumeAt);
    assert(job->superseded && !otherJob->superseded);
    assert(queue.MergeHeld(10, body));
    assert(queue.MergeHeld(10, head));
    assert(queue.MergeHeld(10, body));
    assert(!queue.MergeHeld(20, body));
    assert(actor->slots == (hands | body | head) && queue.actors.size() == 2);

    const auto left = start + std::chrono::seconds(2);
    assert(queue.Observe(10, false, false, left, ~0u)->resumeAt == left + Queue::settleTime);
    assert(queue.Observe(10, false, false, left + std::chrono::milliseconds(50), ~0u)->resumeAt == left + Queue::settleTime);
    assert(!queue.Observe(10, true, false, left + std::chrono::milliseconds(100), ~0u)->resumeAt);
    assert(actor->slots == (hands | body | head));
    assert(job->superseded);

    // A scene without explicit refresh requests still arms one catch-up scan.
    const auto* scanOnly = queue.Observe(30, true, true, start, ~0u);
    assert(scanOnly->needsScan && scanOnly->slots == 0);

    const auto delayed = queue.Schedule(40);
    assert(delayed && !queue.Schedule(40));
    assert(queue.Observe(40, true, false, start, ~0u)->slots == ~0u);
    assert(!queue.ConsumeSchedule(40, *delayed));
    queue.actors.erase(40);
    const auto next = queue.Schedule(40);
    assert(next && *next != *delayed && !queue.ConsumeSchedule(40, *delayed));
    assert(queue.ConsumeSchedule(40, *next));
    queue.Clear();
    assert(queue.actors.empty() && otherJob->superseded);
}
