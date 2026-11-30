#include "../include/GPURasterDispatch.h"
#include <cassert>
#include <iostream>
int main() {
    using namespace Mus;
    std::vector<std::uint8_t> faces(4096);
    auto chunks=PlanGPURasterChunks(9,faces,4096);
    assert(chunks.size()==1 && !chunks[0].parallelRaster && chunks[0].indicesStart==9 && chunks[0].indicesEnd==12297);
    faces[2000]=1;
    chunks=PlanGPURasterChunks(9,faces,4096);
    assert(chunks.size()==3);
    unsigned wide=0,small=0,next=9,groups=0;
    for(const auto& chunk:chunks){
        assert(chunk.indicesStart==next);next=chunk.indicesEnd;
        auto count=(chunk.indicesEnd-chunk.indicesStart)/3;
        (chunk.parallelRaster ? wide : small)+=count;
        groups+=(count+63)/64*(chunk.parallelRaster?64:1);
    }
    assert(wide==64 && small==4032 && next==12297 && groups==127);
    for(unsigned i=0;i<faces.size();++i)faces[i]=i%2;
    assert(PlanGPURasterChunks(0,faces,4096).size()==1);
    chunks=PlanGPURasterChunks(9,faces,17);
    next=9;
    for(const auto& chunk:chunks){assert(chunk.indicesStart==next);next=chunk.indicesEnd;assert((chunk.indicesEnd-chunk.indicesStart)/3<=17);}
    assert(next==12297 && PlanGPURasterChunks(0,{},1).empty() && PlanGPURasterChunks(0,faces,0).empty());
    std::cout << "PASS dispatch classification, absolute IDs, full coverage, homogeneous coalescing; mixed case groups 4096 -> 127\n";
}
