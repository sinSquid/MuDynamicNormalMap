"""Exercise the actual preflight retry/commit decision from TaskManager."""
from pathlib import Path
import sys
root = Path(__file__).resolve().parents[1]
source = (root / "src/TaskManager.cpp").read_text(encoding="utf-8-sig")
a = source.index("const bool retry = !unavailableGroups.empty();")
b = source.index("// Preflight is complete:", a)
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
    struct PendingBufferGroups { std::uintptr_t root; unsigned race; std::unordered_set<std::string> names; };
    std::unordered_map<unsigned,PendingBufferGroups> pendingBufferGroups;
    bool Plan(UpdateSet& newUpdateSet, std::unordered_set<std::string> unavailableGroups,
        const std::unordered_set<std::string>& retryOnly, bool& reachedSideEffects) {
        const unsigned id=7,raceID=1;
        const std::uintptr_t rootIdentity=100;
        reachedSideEffects=false;
'''
suffix = r'''
        reachedSideEffects=true;
        return !retry;
    }
};
UpdateSet Ready(){return {{1,{2,"body"}},{2,{2,"attachment"}}};}
int main(){
    Harness h; bool commit=false;
    for(int pass=0;pass<2;++pass){
        auto ready=Ready();
        assert(!h.Plan(ready,{"attachment"},{},commit));
        assert(!commit && h.pendingBufferGroups.empty());
    }
    auto ready=Ready();
    assert(!h.Plan(ready,{"attachment"},{},commit));
    assert(commit && ready.size()==1 && ready[0].second.textureName=="body");
    assert(h.pendingBufferGroups.at(7).names==std::unordered_set<std::string>{"attachment"});
    // Same slot does not cause already submitted body textures to repeat.
    for(int pass=0;pass<8;++pass){
        ready=Ready();
        assert(!h.Plan(ready,{"attachment"},{"attachment"},commit));
        assert(commit && ready.empty());
    }
    ready=Ready();
    assert(h.Plan(ready,{}, {"attachment"},commit));
    assert(commit && ready.size()==2 && h.pendingBufferGroups.empty());
    // The final complete snapshot includes body again exactly once to update
    // welding across the newly available attachment, not a missing-only bake.
    assert(ready[0].second.textureName=="body" && ready[1].second.textureName=="attachment");
    ready=Ready();
    assert(!h.Plan(ready,{"attachment"},{},commit) && !commit); // New cycle gets fast retries.
}
'''
Path(sys.argv[1]).write_text(prefix + source[a:b] + suffix, encoding="utf-8")
