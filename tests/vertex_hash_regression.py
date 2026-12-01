"""Generate a C++20 test of the real vertex hash record and Update method.
Usage: python tests/vertex_hash_regression.py OUTPUT.cpp
Compile with the project's xxhash headers and library.
"""
from pathlib import Path
import sys

root = Path(__file__).resolve().parents[1]
header = (root / 'include/ActorVertexHasher.h').read_text(encoding='utf-8-sig')
record = header[header.index('class Hash {'):header.index('using GeometryHash =')]
source = (root / 'src/ActorVertexHasher.cpp').read_text(encoding='utf-8-sig')
begin = source.index('bool ActorVertexHasher::Hash::Update(')
method = source[begin:source.index('bool ActorVertexHasher::Hash::CheckTexture(', begin)]
fixture = r"""
#include <xxhash.h>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>
#include <iostream>
namespace DirectX { struct XMVECTOR { float v[4]; }; }
namespace RE {
    namespace BSGraphics { enum Vertex { VF_VERTEX=1, VF_UV=2 }; }
    struct NiPoint3 { float v[3]; };
    template<class T> using NiPointer=T*;
    struct Data { std::uint8_t* rawVertexData{}; };
    struct Partition { Data* buffData{}; };
    struct NiSkinPartition { unsigned numPartitions=1, vertexCount=0; std::vector<Partition> partitions; };
    struct BSGeometry;
    using BSTriShape=BSGeometry;
    using BSDynamicTriShape=BSGeometry;
    struct BSGeometry {
        bool tri=true, dynamic=false;
        struct { unsigned vertexCount=0; } shapeData;
        struct { DirectX::XMVECTOR* dynamicData{}; } dynamicData;
        struct Desc { unsigned flags=3, stride=32;
            bool HasFlag(unsigned flag) const {return (flags&flag)!=0;} unsigned GetSize() const {return stride;} };
        struct { Desc vertexDesc; } runtime;
        NiSkinPartition* partition{};
        struct { unsigned modelVertexCount=0; NiPoint3* vertexData{}; } morph;
        BSTriShape* AsTriShape() { return tri?this:nullptr; }
        BSDynamicTriShape* AsDynamicTriShape() { return dynamic?this:nullptr; }
        const auto& GetTrishapeRuntimeData() const { return shapeData; }
        const auto& GetDynamicTrishapeRuntimeData() const { return dynamicData; }
        const auto& GetGeometryRuntimeData() const { return runtime; }
    };
}
auto GetSkinPartition(RE::BSGeometry* mesh) {return mesh->partition;}
struct GeometryData { static auto GetMorphExtraData(RE::BSGeometry* mesh){return &mesh->morph;} };
struct Config { int mode=0; static Config& GetSingleton(){static Config instance;return instance;}
    int GetRealtimeDetectHead() const{return mode;} };
bool failCreate=false; unsigned allocations=0, releases=0, textureChecks=0;
XXH3_state_t* TrackCreate(){ if(failCreate)return nullptr; ++allocations;return XXH3_createState(); }
void TrackFree(XXH3_state_t* state){++releases;XXH3_freeState(state);}
#define XXH3_createState TrackCreate
#define XXH3_freeState TrackFree
struct ActorVertexHasher {
"""
checks = r"""
bool ActorVertexHasher::Hash::CheckTexture(RE::BSGeometry*) { ++textureChecks; return true; }
int main() {
    RE::BSGeometry mesh;
    RE::NiSkinPartition skin;
    RE::Data buffer;
    mesh.partition=&skin; skin.partitions={{&buffer}};
    std::vector<std::uint8_t> raw(32*8192);
    std::vector<RE::NiPoint3> morph(8192);
    std::vector<DirectX::XMVECTOR> dynamic(8192);
    for (std::size_t i=0;i<raw.size();++i) raw[i]=static_cast<std::uint8_t>(7+i*83);
    std::memcpy(morph.data(),raw.data(),sizeof(morph[0])*morph.size());
    std::memcpy(dynamic.data(),raw.data()+13,sizeof(dynamic[0])*dynamic.size());
    buffer.rawVertexData=raw.data();
    unsigned cases=0;
    for (unsigned n:{1u,8u,25u,257u,8192u}) for(bool useSkinCount:{true,false})
        for(bool isDynamic:{true,false}) for(int mode:{0,1,2,3}) for(int prefix:{0,1,2}) {
            const auto initialAllocs=allocations;
            mesh.dynamic=isDynamic; Config::GetSingleton().mode=mode;
            mesh.shapeData.vertexCount=useSkinCount?0:n; skin.vertexCount=n;
            mesh.morph.vertexData=prefix?morph.data():nullptr;
            mesh.morph.modelVertexCount=prefix==1?n-1:n;
            mesh.dynamicData.dynamicData=prefix?dynamic.data():nullptr;
            bool valid=!isDynamic || mode==1 || mode==2;
            const void* extra=nullptr; std::size_t extraSize=0;
            if(isDynamic && mode==1 && prefix==2) {extra=morph.data(); extraSize=n*sizeof(morph[0]);}
            if(isDynamic && mode==2 && prefix!=0) {extra=dynamic.data();extraSize=n*sizeof(dynamic[0]);}
            auto expected=[&] {
                std::vector<std::uint8_t> bytes(extraSize+n*32);
                if(extraSize)std::memcpy(bytes.data(),extra,extraSize);
                std::memcpy(bytes.data()+extraSize,raw.data(),n*32);
                return valid?XXH3_64bits(bytes.data(),bytes.size()):0;
            };
            {
                ActorVertexHasher::Hash h(&mesh);
                const auto first=expected();
                assert(h.GetHash()==first && h.GetOldHash()==first);
                const auto checked=textureChecks;
                h.SetCheckTexture(true); raw[0]^=0x1c;
                assert(h.Update(&mesh)==valid);
                assert(h.GetHash()==expected() && h.GetOldHash()==first);
                assert(textureChecks==checked+(valid?1:0));
                raw[0]^=0x1c;
                assert(allocations-initialAllocs==(extra?1u:0u));
            }
            assert(allocations==releases); ++cases;
        }
    mesh.dynamic=false; skin.vertexCount=64; mesh.shapeData.vertexCount=0;
    ActorVertexHasher::Hash retry(&mesh);
    const auto original=retry.GetHash();
    failCreate=true;mesh.dynamic=true;Config::GetSingleton().mode=2;mesh.dynamicData.dynamicData=dynamic.data();
    assert(!retry.Update(&mesh) && retry.GetHash()==original && retry.GetOldHash()==original);
    ActorVertexHasher::Hash pending(&mesh);
    assert(pending.GetOldHash()==0 && pending.GetHash()==0);
    failCreate=false; assert(retry.Update(&mesh) && retry.GetOldHash()==original);
    assert(pending.Update(&mesh) && pending.GetOldHash()==0 && pending.GetHash()==retry.GetHash());
    const auto updated=retry.GetHash(); buffer.rawVertexData=nullptr;
    assert(!retry.Update(&mesh) && retry.GetHash()==updated && retry.GetOldHash()==original);
    std::cout<<"PASS "<<cases<<" vertex layouts/head modes, hash bytes/history, lazy state and allocation-failure retry\n";
}
"""
Path(sys.argv[1]).write_text(fixture+record+'};\n'+method+checks,encoding='utf8')
