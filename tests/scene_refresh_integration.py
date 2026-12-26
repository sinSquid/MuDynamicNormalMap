"""Generate a C++20 fixture around TaskManager's real scene gate and resume path."""
from pathlib import Path
import sys

root = Path(__file__).resolve().parents[1]
source = (root / "src/TaskManager.cpp").read_text(encoding="utf-8-sig")
start = source.index("bool TaskManager::SceneRefreshEnabled()")
finish = source.index("void TaskManager::QueueMenuApply(", start)
implementation = source[start:finish].replace("SceneRefreshQueue::Clock::now()", "testNow")

fixture = r"""
#include "SceneRefreshQueue.h"
#include "ActorRefresh.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <mutex>
using namespace Mus;
using bSlotbit = std::uint32_t;
namespace RE {
    using FormID = std::uint32_t;
    struct TESFaction {};
    struct Actor {
        FormID formID;
        bool active=false, loaded=true, deleted=false;
        bool IsInFaction(const TESFaction*) const { return active; }
        bool IsDeleted() const { return deleted; }
    };
}
RE::Actor first{10},second{20};
SceneRefreshQueue::Clock::time_point testNow{};
template<class T> T GetFormByID(RE::FormID id) {
    if (id == first.formID) return &first;
    return id == second.formID ? &second : nullptr;
}
bool IsInvalidActor(RE::Actor* actor) { return !actor || !actor->loaded; }
struct Config {
    bool DeferDuringSexLab=true;
    bool realtime=true, head=true;
    static Config& GetSingleton(){static Config config; return config;}
    const Config* GetRuntimeTuning() const {return this;}
    bool GetRealtimeDetect() const{return realtime;}
    bool GetHeadEnable() const{return head;}
};
struct ActorVertexHasher {
    std::optional<bool> result{false};
    unsigned scans=0;
    static ActorVertexHasher& GetSingleton(){static ActorVertexHasher detector;return detector;}
    std::optional<bool> ScanAfterScene(RE::Actor*) {++scans;return result;}
};
struct Retry { void Forget(RE::FormID) {} };
struct TaskManager {
    static constexpr bSlotbit kHead=1, kAll=~bSlotbit{0};
    RE::TESFaction faction;
    RE::TESFaction* sexLabAnimatingFaction=&faction;
    RE::FormID sceneRefreshCursor=0;
    std::atomic<bool> sceneRefreshTracking{false};
    SceneRefreshQueue sceneRefresh;
    std::map<RE::FormID,bSlotbit> updateSlotQueue;
    std::map<RE::FormID,int> refreshTiming;
    DeferredRefreshes deferredRefreshes;
    std::map<RE::FormID,int> pendingBufferGroups, actorRestores, inputRetries;
    RE::FormID restoreCursor=0;
    std::optional<RE::FormID> priorityQueuedActor;
    mutable std::mutex updateSlotQueueLock;
    Retry geometryRetry;
    bool IsActorInRange(RE::Actor*){return true;}
    bool SceneRefreshEnabled() const;
    bool ChecksSceneRefresh() const;
    void ResetSessionUpdates();
    bool DeferSceneScanIfHeld(RE::FormID);
    bool DeferSceneRefresh(RE::Actor*,bool=false);
    bool HoldLayerRestore(RE::Actor*, std::function<void()>);
    std::function<void()> delayed;
    void RegisterDelayTask(std::function<void()> task) { assert(!delayed); delayed=std::move(task); }
    void RunSceneRefreshes();
};
"""
checks = r"""
int main() {
    constexpr bSlotbit body=4,skin=8;
    TaskManager tasks;
    auto& detector=ActorVertexHasher::GetSingleton();
    first.active=true;
    tasks.updateSlotQueue[first.formID]=body;
    assert(tasks.DeferSceneRefresh(&first));
    unsigned restores=0;
    assert(tasks.HoldLayerRestore(&first,[&] {
        std::lock_guard lock(tasks.updateSlotQueueLock);
        ++restores;
    }));
    assert(tasks.DeferSceneScanIfHeld(first.formID));
    assert(tasks.updateSlotQueue.empty());
    assert(tasks.sceneRefresh.MergeHeld(first.formID,TaskManager::kHead));
    assert(tasks.sceneRefresh.MergeHeld(first.formID,body));
    assert(!tasks.DeferSceneRefresh(&second));
    first.active=false;
    tasks.RunSceneRefreshes();
    testNow+=std::chrono::milliseconds(399);
    tasks.RunSceneRefreshes();
    assert(tasks.updateSlotQueue.empty() && detector.scans==0);
    first.active=true;
    testNow+=std::chrono::milliseconds(1);
    tasks.RunSceneRefreshes();
    assert(tasks.updateSlotQueue.empty() && detector.scans==0);
    first.active=false;
    tasks.RunSceneRefreshes();
    first.loaded=false;
    testNow+=SceneRefreshQueue::settleTime;
    tasks.RunSceneRefreshes();
    assert(tasks.DeferSceneScanIfHeld(first.formID) && detector.scans==0);
    assert(restores==0);
    first.loaded=true;
    tasks.RunSceneRefreshes();
    assert(tasks.updateSlotQueue.at(first.formID)==(body|TaskManager::kHead) && detector.scans==1);
    assert(restores==0 && tasks.delayed);
    auto resume=std::move(tasks.delayed);
    resume();
    assert(restores==1);
    tasks.updateSlotQueue.clear();
    tasks.RunSceneRefreshes();
    assert(tasks.updateSlotQueue.empty() && detector.scans==1 && restores==1);

    first.active=true;
    assert(tasks.DeferSceneRefresh(&first,true));
    Config::GetSingleton().DeferDuringSexLab=false;
    tasks.RunSceneRefreshes();
    testNow+=SceneRefreshQueue::settleTime;
    detector.result=true;
    tasks.RunSceneRefreshes();
    assert(tasks.updateSlotQueue.at(first.formID)==TaskManager::kAll);
    tasks.pendingBufferGroups[first.formID]=1;
    tasks.priorityQueuedActor=first.formID;
    const auto job=tasks.sceneRefresh.Track(second.formID,skin);
    tasks.ResetSessionUpdates();
    assert(tasks.updateSlotQueue.empty() && tasks.pendingBufferGroups.empty() && !tasks.priorityQueuedActor);
    assert(job->superseded && !tasks.DeferSceneScanIfHeld(first.formID));
}
"""
Path(sys.argv[1]).write_text(fixture + implementation + checks, encoding="utf8")
