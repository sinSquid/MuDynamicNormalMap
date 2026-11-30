#include "../include/GeometryRetry.h"
#include "../include/VertexDetectionCycle.h"
#include <cassert>
#include <future>
#include <map>
#include <shared_mutex>
#include <thread>
#include <vector>

int main() {
    using namespace std::chrono_literals;
    Mus::GeometryRetry retry;
    const auto start = Mus::GeometryRetry::Clock::time_point{};
    // Two rapid retries, then bounded slow retries without model blacklisting.
    auto now = start;
    for (int probe = 0; probe < 40; ++probe) {
        assert(retry.Check(7, 100, 1, now) == Mus::GeometryRetry::State::Ready);
        const bool fast = retry.Defer(7, 100, 1, now);
        assert(fast == (probe < 2));
        const auto delay = fast ? 250ms : 5000ms;
        assert(retry.Check(7, 100, 1, now + delay - 1ms) == Mus::GeometryRetry::State::CoolingDown);
        now += delay;
    }
    assert(retry.Check(7, 200, 1, start) == Mus::GeometryRetry::State::Ready);
    retry.Defer(7, 200, 1, start);
    assert(retry.Check(7, 200, 2, start) == Mus::GeometryRetry::State::Ready);
    assert(!retry.Failed(8, 100, 1, start));
    assert(!retry.Failed(8, 100, 1, start + 5s));
    assert(retry.Failed(8, 100, 1, start + 10s));
    assert(retry.Check(8, 100, 1, start + 20s) == Mus::GeometryRetry::State::Blacklisted);
    retry.Forget(8);
    assert(retry.Check(8, 100, 1, start) == Mus::GeometryRetry::State::Ready);

    std::map<std::uint32_t, int> actors{{10, 1}, {20, 2}, {30, 3}};
    std::shared_mutex mutex;
    Mus::VertexDetectionCycle cycle;
    std::promise<void> entered, finishFirst, betweenActors, resume;
    auto firstDone = finishFirst.get_future();
    auto continued = resume.get_future();
    std::vector<unsigned> visited;
    std::thread background([&] {
        { std::lock_guard lock(mutex); cycle.Begin(actors); }
        assert(cycle.VisitNext(actors, mutex, [&](auto id, auto&) {
            visited.push_back(id); entered.set_value(); firstDone.wait(); return true;
        }));
        betweenActors.set_value(); continued.wait();
        while (cycle.VisitNext(actors, mutex, [&](auto id, auto& value) {
            visited.push_back(id);
            if (id == 20) assert(value == 99); // Registration changed state between actors.
            return id != 30;
        })) {}
    });
    entered.get_future().wait();
    assert(!mutex.try_lock()); // A current actor is still fully protected.
    finishFirst.set_value();
    betweenActors.get_future().wait();
    assert(mutex.try_lock()); // Registration need not await the rest of the scan.
    actors[20] = 99;
    actors.emplace(5, 5);
    actors.emplace(40, 4);
    mutex.unlock();
    resume.set_value();
    background.join();
    assert((visited == std::vector<unsigned>{10, 20, 30}));
    assert(!actors.contains(30));
    cycle.Begin(actors);
    visited.clear();
    while (cycle.VisitNext(actors, mutex, [&](auto id, auto&) { visited.push_back(id); return true; })) {}
    assert((visited == std::vector<unsigned>{5, 10, 20, 40}));
}
