#include "../include/AsyncWork.h"
#include <cassert>
#include <cstdlib>
#include <new>
#include <stdexcept>
#include <thread>

static thread_local bool rejectAllocations = false;
void* operator new(std::size_t n) {
    if (!rejectAllocations) if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

static void Pump(Mus::FrameTaskQueue& queue) {
    Mus::FrameTaskQueue::ReadyBatch ready;
    queue.TakeReady(ready);
    for (std::size_t i = 0; i < ready.count; ++i) ready.callbacks[i]();
}

int main() {
    // Bursts for one actor share a refresh only within the same due frame.
    {
        Mus::FrameTaskQueue burst;
        std::vector<int> calls;
        for (int i = 0; i < 100; ++i)
            burst.Enqueue(1, [&] { calls.push_back(1); }, 17);
        burst.Enqueue(1, [&] { calls.push_back(2); }, 18);
        burst.Enqueue(1, [&] { calls.push_back(3); });
        Pump(burst);
        assert(calls.empty());
        burst.Enqueue(1, [&] { calls.push_back(4); }, 17);
        Pump(burst);
        assert((calls == std::vector<int>{1, 2, 3}));
        Pump(burst);
        assert((calls == std::vector<int>{1, 2, 3, 4}));
    }
    // Negative and zero delays run on the next pump; N runs on pump N+1.
    Mus::FrameTaskQueue queue;
    int tick = 0;
    int hits = 0;
    for (int delay : {-1, 0, 1, 3, 100}) {
        queue.Enqueue(static_cast<std::int16_t>(delay), [&, delay] {
            assert(tick == (delay > 0 ? delay : 0) + 1);
            ++hits;
        });
    }
    for (tick = 1; tick <= 101; ++tick) Pump(queue);
    assert(hits == 5);
    Mus::FrameTaskQueue::ReadyBatch ready;
    queue.TakeReady(ready);
    assert(!ready.count);

    // A full frame slice advances the clock. A partial time-budgeted slice stays
    // ahead of both the overdue batch tail and newly queued completion work.
    {
        Mus::FrameTaskQueue backlog;
        std::vector<int> order;
        order.reserve(1002);
        for (int i = 0; i < 1000; ++i)
            backlog.Enqueue(0, [&, i] { order.push_back(i); });
        backlog.Enqueue(1, [&] { order.push_back(1000); });
        rejectAllocations = true;
        backlog.TakeReady(ready);
        assert(ready.count == 4);
        ready.callbacks[0]();
        ready.DiscardFirst(1); // simulate the time budget expiring
        rejectAllocations = false;
        backlog.Enqueue(0, [&] { order.push_back(1001); });
        rejectAllocations = true;
        for (int frame = 0; order.size() < 1002 && frame < 260; ++frame) {
            backlog.TakeReady(ready);
            assert(ready.count > 0 && ready.count <= 4);
            for (std::size_t i = 0; i < ready.count; ++i) ready.callbacks[i]();
            ready.DiscardFirst(ready.count);
        }
        rejectAllocations = false;
        assert(order.size() == 1002);
        for (int i = 0; i < 1002; ++i) assert(order[i] == i);
    }

    // Reentrant enqueue must not deadlock or execute in the current snapshot.
    int nested = 0;
    queue.Enqueue(0, [&] { ++nested; queue.Enqueue(0, [&] { ++nested; }); });
    Pump(queue); assert(nested == 1);
    Pump(queue); assert(nested == 2);

    // The last capture may enqueue work from its destructor, including when
    // allocation of the original callback's queue node fails.
    {
        Mus::FrameTaskQueue callbacks;
        callbacks.Enqueue(0, [] {});
        int cleanupCalls = 0;
        auto owner = std::shared_ptr<int>(&cleanupCalls, [&](int* calls) {
            rejectAllocations = false;
            callbacks.Enqueue(0, [calls] { ++*calls; });
        });
        std::function<void()> original = [owner = std::move(owner)] {};
        rejectAllocations = true;
        try { callbacks.Enqueue(0, std::move(original)); }
        catch (const std::bad_alloc&) {}
        rejectAllocations = false;
        Pump(callbacks);
        Pump(callbacks);
        assert(cleanupCalls == 1);
    }

    // Concurrent producers and a concurrent consumer: no lost/duplicate work.
    constexpr int producers = 8, perProducer = 2000;
    std::vector<std::atomic<int>> visited(producers * perProducer);
    std::atomic<int> completed = 0;
    std::atomic<bool> done = false;
    std::thread consumer([&] {
        while (!done.load()) { Pump(queue); std::this_thread::yield(); }
    });
    std::vector<std::thread> workers;
    for (int p = 0; p < producers; ++p) {
        workers.emplace_back([&, p] {
            for (int i = 0; i < perProducer; ++i) {
                const int id = p * perProducer + i;
                queue.Enqueue(i % 4, [&, id] { ++visited[id]; ++completed; });
            }
        });
    }
    for (auto& worker : workers) worker.join();
    done = true; consumer.join();
    for (int i = 0; completed != producers * perProducer && i < producers * perProducer / 4 + 5; ++i) Pump(queue);
    assert(completed == producers * perProducer);
    for (const auto& count : visited) assert(count == 1);

    // Occupied at submission time; retained across copies; released on unwind.
    Mus::SingleFlightGate gate;
    auto ticket = gate.TryAcquire();
    assert(ticket && gate.Busy() && !gate.TryAcquire());
    auto queuedTicket = ticket;
    ticket.reset(); assert(gate.Busy());
    queuedTicket.reset(); assert(!gate.Busy());
    try {
        auto exceptionalTicket = gate.TryAcquire();
        assert(exceptionalTicket);
        throw std::runtime_error("submission failure");
    } catch (const std::runtime_error&) {}
    assert(!gate.Busy());

    // Contention: retain the winner so exactly one submission can acquire.
    std::atomic<int> winners = 0;
    std::vector<std::shared_ptr<Mus::SingleFlightGate::Ticket>> held(16);
    workers.clear();
    for (int i = 0; i < 16; ++i) workers.emplace_back([&, i] {
        held[i] = gate.TryAcquire();
        if (held[i]) ++winners;
    });
    for (auto& worker : workers) worker.join();
    assert(winners == 1);
    held.clear(); assert(!gate.Busy());
}
