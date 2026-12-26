#include "../include/GPURasterDispatch.h"
#include <cassert>
#include <iostream>
int main() {
    using namespace Mus;
    assert(RasterTileEdge(4096,4096,true)==8 && RasterTileEdge(2048,2048,true)==4);
    assert(RasterTileEdge(4096,4096,false)==1 && RasterTileEdge(2049,2048,true)==1);
    for (unsigned edge : {1u,4u,8u}) {
        const auto limit=RasterChunkLimit(5000000,edge);
        assert(limit*edge*edge==65535*64);
        const auto split=PlanGPURasterChunks(6,limit+1,limit,[](auto,auto,bool&){return true;});
        assert(split.size()==2 && split.back().indicesEnd==6+(limit+1)*3);
        for(auto chunk:split) assert(((chunk.indicesEnd-chunk.indicesStart)/3*edge*edge+63)/64<=65535);
    }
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
    {
        constexpr auto last=(std::numeric_limits<std::uint32_t>::max)();
        unsigned calls=0;
        auto classify=[&](auto begin,auto end,bool& large){
            ++calls;
            assert(begin==last-3 && end==last);
            large=true;
            return true;
        };
        assert(PlanGPURasterChunks(last-2,1,64,classify).empty());
        assert(PlanGPURasterChunks(last,0,64,classify).empty());
        if constexpr(sizeof(std::size_t)>sizeof(std::uint32_t))
            assert(PlanGPURasterChunks(0,std::size_t(last)+2,64,classify).empty());
        assert(calls==0);
        const auto valid=PlanGPURasterChunks(last-3,1,64,classify);
        assert(calls==1 && valid.size()==1 && valid[0].indicesStart==last-3 && valid[0].indicesEnd==last && valid[0].parallelRaster);
        const std::uint8_t flag=1;
        const std::span<const std::uint8_t> one(&flag,1);
        assert(PlanGPURasterChunks(last-2,one,64).empty());
        assert(PlanGPURasterChunks(last,one.first(0),64).empty());
        const auto spanValid=PlanGPURasterChunks(last-3,one,64);
        assert(spanValid.size()==1 && spanValid[0].indicesEnd==last && spanValid[0].parallelRaster);
    }
    for(auto limit:{1u,17u,63u,64u,65u,128u,137u,4096u}){
        const auto expected=PlanGPURasterChunks(9,faces,limit);
        std::size_t visited=0;
        auto planned=PlanGPURasterChunks(9,static_cast<unsigned>(faces.size()),limit,
            [&](unsigned begin,unsigned end,bool& large){
                for(auto i=begin;i<end;i+=3){
                    assert(i==9+visited*3);
                    large|=faces[visited++]!=0;
                }
                return true;
            });
        assert(visited==faces.size() && expected.size()==planned.size());
        for(std::size_t i=0;i<expected.size();++i){
            assert(expected[i].indicesStart==planned[i].indicesStart && expected[i].indicesEnd==planned[i].indicesEnd &&
                expected[i].parallelRaster==planned[i].parallelRaster);
        }
        visited=0;
        auto refused=PlanGPURasterChunks(9,static_cast<unsigned>(faces.size()),limit,
            [&](unsigned begin,unsigned end,bool&){
                for(auto i=begin;i<end;i+=3)if(++visited==130)return false;
                return true;
            });
        assert(visited==130 && refused.empty());
    }
    std::vector<std::uint8_t> alternating(6400);
    for (unsigned i=0; i<6400; i+=128) alternating[i]=1;
    auto mixedBlocks=PlanGPURasterChunks(9,alternating,6400);
    assert(mixedBlocks.size()==100);
    for (unsigned limit : {6400u, 3200u, 640u}) {
        unsigned submitted=0, next=9;
        ForEachRasterBatch(mixedBlocks,limit,[&](auto batch){
            ++submitted;
            assert(batch.front().indicesStart==next);
            next=batch.back().indicesEnd;
        });
        assert(next==9+6400*3 && submitted==6400/limit);
    }
    std::cout << "PASS dispatch classification, absolute IDs, full coverage, homogeneous coalescing; mixed case groups 4096 -> 127\n";
}
