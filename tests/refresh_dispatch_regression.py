"""Compile the frame dispatch loop with a controlled clock and fake actors.

Generate with python tests/refresh_dispatch_regression.py output.cpp, then
compile as C++20 with the Mu include directory and assertions enabled.
"""
from pathlib import Path
import sys

root = Path(__file__).resolve().parents[1]
source = (root / "src/TaskManager.cpp").read_text(encoding="utf-8-sig")
start = source.index("const auto scanStart =", source.index("void TaskManager::RunUpdateQueue()"))
end = source.index("if (isAfterLoading)", start)
loop = source[start:end].replace("ActorRefresh::Clock::now()", "nowForTest")
prefix = r"""
#include "ActorRefresh.h"
#include "AsyncWork.h"
#include "GeometryRetry.h"
#include <cassert>
using namespace Mus;
using namespace std::chrono_literals;
using bSlotbit=unsigned;
namespace RE {
    using FormID=unsigned;
    struct Actor {
        unsigned formID;
        struct Root { void* get() const {return nullptr;} };
        struct Data { Root data3D; } data;
        Data* loadedData=&data;
        Actor* GetRace(){return nullptr;}
    };
    struct PlayerCharacter { static Actor* GetSingleton(){return nullptr;} };
}
RE::Actor actors[]={{0},{1},{2},{3},{4}};
template<class T> T GetFormByID(unsigned id){return &actors[id];}
bool IsInvalidActor(RE::Actor*){return false;}
struct ConditionManager {
    struct Condition {bool Enable=true;};
    static ConditionManager& GetSingleton(){static ConditionManager m;return m;}
    Condition GetCondition(RE::Actor*){return {};}
};
struct Workers {
    std::size_t size=1;
    Workers* load(){return this;}
    std::size_t GetThreads() const{return size;}
} currentActorThreads;
struct Dispatch {
    std::mutex updateSlotQueueLock;
    std::map<unsigned,unsigned> updateSlotQueue, actorRestores, pendingBufferGroups;
    std::map<unsigned,ActorRefresh> refreshTiming;
    std::optional<unsigned> priorityQueuedActor;
    bool prioritizeQueueNextFrame=true;
    unsigned lastScanActor=0,lastWaitingActor=0;
    GeometryRetry geometryRetry;
    std::atomic<bool> stoppingComputations=false;
    std::shared_ptr<ActorWorkState> actorWorkState=std::make_shared<ActorWorkState>();
    std::vector<std::shared_ptr<void>> tickets;
    std::vector<std::shared_ptr<ActorRefresh::Capture>> jobs;
    ActorRefresh::Clock::time_point nowForTest{};
    unsigned scene=0,held=0,captures=0;
    bool IsActorInRange(RE::Actor*){return true;}
    bool IsActorEnabled(RE::Actor*){return true;}
    bool ChecksSceneRefresh(){return scene!=0;}
    bool DeferSceneRefresh(RE::Actor* actor){
        if (actor->formID!=scene) return false;
        held|=updateSlotQueue.at(scene);updateSlotQueue.erase(scene);return true;
    }
    bool GetIsUpdating(unsigned id){return actorWorkState->Contains(id);}
    std::vector<int> GetAllGeometries(RE::Actor*){++captures;return {1};}
    bool QUpdateNormalMapImpl(RE::Actor* actor,std::vector<int>,unsigned,const ConditionManager::Condition&,
                              const std::shared_ptr<ActorRefresh::Capture>& job){
        tickets.push_back(ActorWorkState::Claim(actorWorkState,actor->formID));jobs.push_back(job);return true;
    }
    void request(unsigned id,unsigned slots) {
        updateSlotQueue[id]|=refreshTiming[id].Request(slots,nowForTest,false);
    }
    void frame(){
"""
suffix = r"""
    }
};
int main(){
    Dispatch busy;
    for(unsigned id : {1,2,3,4})busy.request(id,4);
    busy.frame();
    assert(busy.captures==1 && busy.updateSlotQueue.size()==3);
    busy.scene=2;
    busy.frame();
    assert(busy.captures==1 && busy.held==4 && busy.updateSlotQueue.size()==2);
    busy.scene=0;
    busy.tickets.clear();
    currentActorThreads.size=2;
    busy.frame();
    assert(busy.captures==3 && busy.updateSlotQueue.empty());

    Dispatch repeated;
    repeated.request(1,4);repeated.frame();
    repeated.nowForTest+=100ms;
    repeated.request(1,1);
    assert(!repeated.jobs.front()->BeginGeneration());
    repeated.tickets.clear();
    repeated.frame();
    assert(repeated.captures==1);
    repeated.nowForTest+=1200ms;repeated.frame();
    assert(repeated.captures==2 && repeated.jobs.back()->slots==5);
    assert(repeated.jobs.back()->BeginGeneration());
}
"""
Path(sys.argv[1]).write_text(prefix + loop + suffix,encoding="utf8")
