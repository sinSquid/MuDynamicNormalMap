#include "../include/DiskWriteQueue.h"
#include <cassert>
#include <future>

int main() {
    using namespace std::chrono_literals;
    std::promise<void> submitted, otherDone, replaced;
    std::promise<void> release;
    auto proceed = release.get_future().share();
    std::atomic<bool> newCompleted{false};
    Mus::DiskWriteQueue<int> queue([&](std::uint64_t hash, int& stage) {
        if (hash == 1 && stage == 0) {
            submitted.set_value();
            proceed.wait();
            stage = 1;
            return false;
        }
        if (hash == 1 && stage == 1) {
            assert(!newCompleted);
            return false;
        }
        if (hash == 2) otherDone.set_value();
        if (stage == 3) {
            newCompleted = true;
            replaced.set_value();
        }
        return true;
    }, 2, 10);
    assert(queue.Submit(1, 0, 6));
    assert(submitted.get_future().wait_for(2s) == std::future_status::ready);
    assert(!queue.Submit(2, 0, 5));
    assert(queue.Submit(2, 0, 4));
    release.set_value();
    assert(otherDone.get_future().wait_for(2s) == std::future_status::ready);
    assert(queue.Busy());
    assert(queue.Submit(1, 3, 4));
    assert(replaced.get_future().wait_for(2s) == std::future_status::ready);
    queue.PauseAndDiscard();
    assert(!queue.Busy() && !queue.Submit(9, 9, 1));
    newCompleted = false;
    queue.Resume();
    assert(queue.Submit(1, 1, 6));
    queue.Stop();
    assert(!queue.Busy() && !queue.Submit(1, 3, 1));
}
