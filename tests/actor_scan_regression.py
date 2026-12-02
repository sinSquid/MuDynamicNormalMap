"""Generate a C++20 differential of the registered mesh scan, including interrupted passes.

Usage: python tests/actor_scan_regression.py OUTPUT.cpp [BASELINE_ActorVertexHasher.cpp]
"""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
source = root / "src/ActorVertexHasher.cpp"
baseline = (Path(sys.argv[2]).read_text(encoding="utf-8-sig") if len(sys.argv) > 2 else
            subprocess.check_output(["git", "show", "08c6b6a:src/ActorVertexHasher.cpp"],
                                    cwd=root).decode("utf-8-sig"))

def body(text, name):
    start = text.index("bool ActorVertexHasher::GetHash(")
    end = text.index("bool ActorVertexHasher::Hash::Update(", start)
    extracted=text[start:end].replace("ActorVertexHasher::GetHash(", "Scanner::" + name + "(", 1)
    return extracted.replace("GeometryHashData& scan", "BaselineRegistry& scan") if name=="Old" else extracted

fixture = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <new>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
static unsigned allocations = 0;
static bool counting = false;
void* operator new(std::size_t size) {
    if (void* ptr = std::malloc(size ? size : 1)) {
        if (counting) ++allocations;
        return ptr;
    }
    throw std::bad_alloc();
}
void operator delete(void* ptr) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { std::free(ptr); }
namespace RE {
    struct BSShaderMaterial { enum Feature {}; };
    struct BSGeometry { std::string name="mesh"; unsigned value=0; bool eligible=true, readable=true; };
    using Nodes = std::vector<BSGeometry*>;
    struct Loaded { std::shared_ptr<Nodes> data3D=std::make_shared<Nodes>(); };
    struct Actor { unsigned formID=1; std::shared_ptr<Loaded> loadedData=std::make_shared<Loaded>(); };
    namespace BSVisit {
        enum class BSVisitControl { kContinue, kStop };
        template<class Fn> void TraverseScenegraphGeometries(Nodes* nodes, Fn visit) {
            for (auto* geo : *nodes) if (visit(geo)==BSVisitControl::kStop) break;
        }
    }
}
struct Config {
    static Config& GetSingleton() { static Config cfg; return cfg; }
    bool GetActorVertexHasherTime2() { return false; }
};
template<class... Args> void PerformanceLog(Args&&...) {}
struct Hash {
    std::uint64_t lastSeenScan=0;
    unsigned value=0, previous=0;
    bool dirtyTexture=false;
    bool Update(RE::BSGeometry* geo) {
        if (!geo->readable) return false;
        previous=value; value=geo->value; return true;
    }
    unsigned GetHash() const { return value; }
    unsigned GetOldHash() const { return previous; }
    bool IsChangedTexture() const { return dirtyTexture; }
    void SetCheckTexture(bool value) { dirtyTexture=value; }
};
template<class T> struct Registry {
    std::unordered_map<RE::BSGeometry*, T> hash;
    std::uint64_t scanID=0;
    bool refreshPending=false;
};
using GeometryHashData=Registry<Hash>;
using BaselineRegistry=Registry<std::shared_ptr<Hash>>;
struct Scanner {
    unsigned checks=0, stopAt=0;
    bool IsBlocked(unsigned) { return ++checks==stopAt; }
    bool IsInvalidActor(RE::Actor* a) { return !a; }
    bool CanDetectGeometry(RE::BSGeometry* mesh) { return mesh->eligible; }
    bool Old(RE::Actor*, BaselineRegistry&);
    bool New(RE::Actor*, GeometryHashData&, bool* = nullptr);
};
"""
checks = r"""
int main() {
    Scanner a,b;
    BaselineRegistry old;
    GeometryHashData updated;
    RE::Actor actor;
    auto& nodes=*actor.loadedData->data3D;
    std::array<RE::BSGeometry,64> meshes;
    for(auto& mesh:meshes){
        nodes.push_back(&mesh);
        old.hash.emplace(&mesh,std::make_shared<Hash>());
        updated.hash.try_emplace(&mesh);
    }
    unsigned initialAllocs=0;
    for(bool legacy:{true,false}){
        allocations=0; counting=true;
        for(unsigned i=0;i<100;++i) {
            const bool ok=legacy ? a.Old(&actor,old) : b.New(&actor,updated);
            assert(ok);
        }
        counting=false;
        if(legacy) initialAllocs=allocations;
        else assert(allocations==0);
    }
    assert(initialAllocs>0);
    std::mt19937 random(173);
    for(unsigned pass=0;pass<5000;++pass) {
        nodes.clear();
        for(auto& mesh:meshes){
            if(random()%3==0 && !old.hash.contains(&mesh)) {
                old.hash.emplace(&mesh,std::make_shared<Hash>());
                updated.hash.try_emplace(&mesh);
            }
            mesh.value+=random()%3==0;
            mesh.name=random()%10 ? "mesh" : "";
            mesh.eligible=random()%8!=0; mesh.readable=random()%3!=0;
            if(old.hash.contains(&mesh) && random()%6==0)
                old.hash.at(&mesh)->dirtyTexture=updated.hash.at(&mesh).dirtyTexture=true;
            if(random()%5) nodes.push_back(&mesh);
            if(random()%4==0) nodes.push_back(&mesh);
            if(random()%8==0) nodes.push_back(nullptr);
        }
        if(pass%37==0) updated.scanID=std::numeric_limits<std::uint64_t>::max();
        a.checks=b.checks=0;
        a.stopAt=b.stopAt=random()%3 ? 0 : 1+random()%(nodes.size()+2);
        const bool complete=a.Old(&actor,old);
        const bool newComplete=b.New(&actor,updated);
        assert(complete==newComplete && old.refreshPending==updated.refreshPending);
        assert(old.hash.size()==updated.hash.size());
        for(const auto& [mesh,hash]:old.hash){
            const auto& other=updated.hash.at(mesh);
            assert(other.value==hash->value && other.previous==hash->previous &&
                   other.dirtyTexture==hash->dirtyTexture);
        }
        if(complete) old.refreshPending=updated.refreshPending=false;
    }
    std::cout<<"PASS: 5000 registered-mesh scans; 100 stable 64-mesh passes allocated "
             <<initialAllocs<<" times before and zero after\n";
}
"""
Path(sys.argv[1]).write_text(fixture + body(baseline, "Old") +
                             body(source.read_text(encoding="utf-8-sig"), "New") + checks, encoding="utf8")
