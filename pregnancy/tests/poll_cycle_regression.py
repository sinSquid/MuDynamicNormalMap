"""Extract the real actor poll scheduler/Clear methods; engine lookup is stubbed.
Generate OUTPUT.cpp, compile as C++20+, and run it (no Skyrim or GPU required).
"""
from pathlib import Path
import sys

source = (Path(__file__).resolve().parents[1] / "src/Actor/ActorManager.cpp").read_text(encoding="utf-8-sig")
def extract(marker):
    start = source.index(marker)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]

prefix = r'''
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
namespace RE {
using FormID=std::uint32_t;
struct Actor;
struct ActorHandle {
    std::shared_ptr<Actor> value;
    auto get()const{return value;}
    bool operator==(const ActorHandle&)const=default;
};
struct Actor : std::enable_shared_from_this<Actor> {
    unsigned id; bool loaded=true;
    bool Is3DLoaded()const{return loaded;}
    ActorHandle GetHandle(){return {shared_from_this()};}
};
std::unordered_map<unsigned,std::shared_ptr<Actor>> actors;
struct TESForm {template<class T>static T* LookupByID(unsigned id){auto it=actors.find(id);return it==actors.end()?nullptr:it->second.get();}};
struct PlayerCharacter {static Actor* GetSingleton(){return actors.at(0).get();}};
struct ProcessLists {
    std::vector<ActorHandle> highActorHandles;
    static ProcessLists* GetSingleton(){static ProcessLists lists;return &lists;}
};
}
namespace logger {template<class...T>void debug(T&&...){} }
namespace PNS {
bool active=true;
bool ModuleEnabled(){return true;} bool SessionActive(){return active;}
namespace BodyProviders {void Clear(){} }
void ClearInstalledLayers(){}
struct ActorManager {
    std::vector<RE::ActorHandle> pollActors_;
    std::vector<RE::FormID> pollCleanup_;
    std::size_t pollActorCursor_=0,pollCleanupCursor_=0;
    bool pollActive_=false,pollForce_=false,pollForceAgain_=false;
    std::unordered_map<RE::FormID,int> trackedActors_;
    std::mutex mutex_;
    std::vector<std::pair<unsigned,bool>> visited;
    std::vector<unsigned> removed;
    bool slow=false;
    void ProcessActor(RE::Actor* actor,bool force){visited.emplace_back(actor->id,force);trackedActors_[actor->id]=0;if(slow)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
    void RemoveActor(unsigned id){removed.push_back(id);trackedActors_.erase(id);}
    void Clear(); void PollUpdate(); void ProcessAllLoaded();void BeginPoll(bool);void TickPoll();
};
'''
suffix = r'''
}
void Check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
int main(){
    for(unsigned i=0;i<41;++i){auto actor=std::make_shared<RE::Actor>();actor->id=i;RE::actors[i]=actor;RE::ProcessLists::GetSingleton()->highActorHandles.push_back(actor->GetHandle());}
    PNS::ActorManager manager;
    manager.PollUpdate();
    manager.ProcessAllLoaded(); // Must not restart the active ordinary cycle.
    for(unsigned frames=0;manager.pollActive_ && frames<100;++frames){
        auto previous=manager.visited.size();manager.PollUpdate();manager.TickPoll();
        Check(manager.visited.size()-previous<=16,"per-frame actor count exceeded");
    }
    Check(!manager.pollActive_ && manager.visited.size()==82,"poll/forced follow-up lost or duplicated actors");
    for(unsigned id=0;id<41;++id){unsigned plain=0,force=0;for(auto [actor,f]:manager.visited)if(actor==id)(f?force:plain)++;
        Check(plain==1 && force==1,"forced request did not visit every actor exactly once");}
    manager.Clear();manager.visited.clear();manager.slow=true;manager.PollUpdate();manager.TickPoll();
    Check(manager.visited.size()==1,"slow callback did not yield at soft deadline");
    PNS::active=false;manager.TickPoll();Check(manager.visited.size()==1,"inactive session polled");
    manager.Clear();PNS::active=true;manager.TickPoll();Check(manager.visited.size()==1,"old cycle survived session clear");
    manager.slow=false;manager.visited.clear();manager.trackedActors_[999]=0;
    manager.ProcessAllLoaded();
    RE::actors[5]->loaded=false;
    for(unsigned frames=0;manager.pollActive_ && frames<100;++frames)manager.TickPoll();
    Check(manager.visited.size()==40,"unloaded snapshot actor was processed");
    Check(std::find(manager.removed.begin(),manager.removed.end(),999)!=manager.removed.end(),"unloaded cleanup lost");
    Check(!manager.pollActive_,"cycle failed to finish");
    std::cout<<"PASS real poll scheduler: 16-item/2ms budget, fairness, force coalescing, inactive/clear and unload\n";
}
'''
methods = '\n'.join(extract('void ActorManager::'+name) for name in (
    'ProcessAllLoaded()', 'Clear()', 'PollUpdate()', 'BeginPoll(bool force)', 'TickPoll()'))
Path(sys.argv[1]).write_text(prefix+methods+suffix,encoding='utf-8')
