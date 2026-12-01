"""Exercise actual retry planning and complete-install acknowledgment blocks."""
from pathlib import Path
import sys
root = Path(__file__).resolve().parents[1]
source = (root / "src/TaskManager.cpp").read_text(encoding="utf-8-sig")
a = source.index("const bool buffersPending = !unavailableGroups.empty();")
b = source.index("// Preflight is complete:", a)
c = source.index("// Only an installed complete group")
d = source.index("\n            });", c)
prefix = r'''
#include "GeometryRetry.h"
#include <cassert>
#include <string>
#include <unordered_set>
#include <vector>
struct Update { unsigned slot=2; std::string textureName; };
using UpdateSet=std::vector<std::pair<int,Update>>;
struct Harness {
    Mus::GeometryRetry geometryRetry;
    std::mutex updateSlotQueueLock;
    struct PendingBufferGroups {
        std::uintptr_t root; unsigned race; std::unordered_set<std::string> names;
        std::uint64_t epoch=0; bool finalReconcile=false;
        std::unordered_set<int> readyGeometries;
        std::unordered_set<std::string> readyGroups;
    };
    std::unordered_map<unsigned,PendingBufferGroups> pendingBufferGroups;
    std::unordered_map<unsigned,unsigned> updateSlotQueue;
    std::uint64_t nextBufferRetryEpoch=0;
    bool Plan(UpdateSet& newUpdateSet, std::unordered_set<std::string> unavailableGroups, bool& reachedSideEffects,
              std::vector<int> weldOnly = {}) {
        const unsigned id=7,raceID=1;
        const std::uintptr_t rootIdentity=100;
        std::unordered_set<std::string> retryOnly,previousReadyGroups;
        std::unordered_set<int> previousReadyGeometries;
        bool finalReconcile=false;
        if(auto old=pendingBufferGroups.find(id);old!=pendingBufferGroups.end()) {
            retryOnly=old->second.names;finalReconcile=old->second.finalReconcile;
            previousReadyGroups=old->second.readyGroups;previousReadyGeometries=old->second.readyGeometries;
        }
        struct Captured { struct Shape {int geometry;}; std::vector<Shape> geometries; } captured;
        for(const auto& entry:newUpdateSet) captured.geometries.push_back({entry.first});
        for(int id:weldOnly)captured.geometries.push_back({id});
        const auto* newGeometryData=&captured;
        reachedSideEffects=false;
'''
bridge = r'''
        reachedSideEffects=true;
        return !retry;
    }
    void Complete(std::uint64_t expectedBufferEpoch,
        const std::unordered_map<std::string,std::unordered_set<int>>& expectedBufferGroups,
        const std::unordered_set<int>& installedBufferGeometries) {
        const unsigned a_actorID=7;
        struct Root {void* get()const{return reinterpret_cast<void*>(100);}} sourceRoot;
'''
suffix = r'''
    }
};
UpdateSet Ready(){return {{1,{2,"body"}},{2,{2,"attachment"}}};}
int main(){
    Harness h;bool commit=false;
    for(int i=0;i<2;++i){auto ready=Ready();assert(!h.Plan(ready,{"attachment"},commit)&&!commit);}
    auto ready=Ready();assert(!h.Plan(ready,{"attachment"},commit)&&commit);
    assert(ready.size()==1&&ready[0].second.textureName=="body");
    auto first=h.pendingBufferGroups.at(7).epoch;
    assert(h.pendingBufferGroups.at(7).names.contains("body")); // Submission is not completion.
    ready=Ready();assert(!h.Plan(ready,{"attachment"},commit)&&commit&&ready.size()==1);
    auto current=h.pendingBufferGroups.at(7).epoch;
    h.Complete(first,{{"body",{1}}},{1});
    assert(h.pendingBufferGroups.at(7).names.contains("body")); // Old callback cannot consume this retry.
    h.Complete(current,{{"body",{1,99}}},{1});
    assert(h.pendingBufferGroups.at(7).names.contains("body")); // Missing result/material in the group.
    h.Complete(current,{{"body",{1}}},{1});
    assert(!h.pendingBufferGroups.at(7).names.contains("body"));
    for(int i=0;i<8;++i){ready=Ready();assert(!h.Plan(ready,{"attachment"},commit)&&commit&&ready.empty());}
    // A new ready attachment changes welded context even while another stays missing.
    ready=Ready();ready.push_back({4,{2,"late"}});
    assert(!h.Plan(ready,{"attachment"},commit)&&ready.size()==2);
    assert(ready[0].second.textureName=="body"&&ready[1].second.textureName=="late");
    current=h.pendingBufferGroups.at(7).epoch;
    h.Complete(current,{{"body",{1}},{"late",{4}}},{1,4});
    ready=Ready();ready.push_back({4,{2,"late"}});
    assert(!h.Plan(ready,{"attachment"},commit)&&ready.empty());
    // First all-ready attempt is one complete reconciliation, retained until ack.
    ready=Ready();ready.push_back({3,{2,"attachment"}});ready.push_back({4,{2,"late"}});
    assert(!h.Plan(ready,{},commit)&&commit&&ready.size()==4);
    current=h.pendingBufferGroups.at(7).epoch;h.updateSlotQueue[7]=4;
    assert(h.pendingBufferGroups.at(7).finalReconcile);
    h.Complete(current,{{"body",{1}},{"attachment",{2,3}},{"late",{4}}},{1,2,4});
    assert(h.pendingBufferGroups.contains(7)&&h.updateSlotQueue.contains(7));
    ready=Ready();ready.push_back({3,{2,"attachment"}});ready.push_back({4,{2,"late"}});
    assert(!h.Plan(ready,{},commit)&&ready.size()==2);
    assert(ready[0].second.textureName=="attachment"&&ready[1].second.textureName=="attachment");
    current=h.pendingBufferGroups.at(7).epoch;
    h.Complete(current,{{"attachment",{2,3}}},{2,3});
    assert(h.pendingBufferGroups.empty()&&h.updateSlotQueue.empty());
    // A ready weld-only neighbor has no texture result but must affect the retry context.
    Harness neighbor;
    bool observed=false;
    for(int i=0;i<12;++i){
        ready=Ready();neighbor.Plan(ready,{"attachment"},commit,{90,90});
        if(commit){observed=true;break;}
    }
    assert(observed && neighbor.pendingBufferGroups.at(7).readyGeometries.contains(90));
    neighbor.Complete(neighbor.pendingBufferGroups.at(7).epoch,{{"body",{1}}},{1});
    ready=Ready();neighbor.Plan(ready,{"attachment"},commit,{90});
    assert(commit && ready.empty());
    ready=Ready();neighbor.Plan(ready,{"attachment"},commit,{91});
    assert(commit && ready.size()==1 && ready.front().second.textureName=="body");
    // Fresh requests erase pending state first; an old ack cannot erase their queue.
    h.updateSlotQueue[7]=8;
    h.Complete(current,{{"attachment",{2,3}}},{2,3});
    assert(h.updateSlotQueue.at(7)==8);
}
'''
Path(sys.argv[1]).write_text(prefix+source[a:b].replace("RE::BSGeometry*", "int")+bridge+source[c:d]+suffix,encoding="utf-8")
