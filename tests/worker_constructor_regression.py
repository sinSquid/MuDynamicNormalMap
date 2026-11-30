"""Compile the actual worker-pool constructor with injected thread-start failures."""
from pathlib import Path
import sys
root = Path(__file__).resolve().parents[1]
source = (root / "src/ThreadPool.cpp").read_text(encoding="utf-8-sig")
a = source.index("ThreadPool_ParallelModule::ThreadPool_ParallelModule(")
b = source.index("ThreadPool_ParallelModule::~ThreadPool_ParallelModule()", a)
prefix = r'''
#define NOMINMAX
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>
namespace Mus {
int failAfter = -1, attempts = 0, joined = 0;
std::atomic<int> running = 0;
class TestThread {
    std::thread worker;
public:
    template<class Work> explicit TestThread(Work work) {
        if (attempts++ == failAfter) throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
        worker = std::thread(std::move(work));
    }
    TestThread(TestThread&&) noexcept = default;
    bool joinable() const { return worker.joinable(); }
    void join() { worker.join(); ++joined; }
};
class ThreadPool_ParallelModule {
    const std::uint64_t coreMask;
    std::atomic<bool> stop;
    std::vector<std::uint64_t> threadIDs;
    std::vector<TestThread> workers;
    std::mutex queueMutex;
    std::condition_variable cv;
    void workerLoop() {
        ++running;
        std::unique_lock lock(queueMutex);
        cv.wait(lock, [&] { return stop.load(); });
        --running;
    }
public:
    ThreadPool_ParallelModule(std::uint32_t, std::uint64_t);
    ~ThreadPool_ParallelModule() {
        { std::lock_guard lock(queueMutex); stop = true; }
        cv.notify_all();
        for (auto& worker : workers) if (worker.joinable()) worker.join();
    }
};
'''
suffix = r'''
}
int main() {
    for (int fail : {0, 1, 3}) {
        Mus::failAfter = fail; Mus::attempts = Mus::joined = 0;
        bool caught = false;
        try { Mus::ThreadPool_ParallelModule pool(4, 0); }
        catch (const std::system_error&) { caught = true; }
        assert(caught && Mus::joined == fail && Mus::running == 0);
    }
    Mus::failAfter = -1; Mus::attempts = Mus::joined = 0;
    { Mus::ThreadPool_ParallelModule pool(4, 0); }
    assert(Mus::joined == 4 && Mus::running == 0);
}
'''
Path(sys.argv[1]).write_text(prefix + source[a:b] + suffix, encoding="utf-8")
