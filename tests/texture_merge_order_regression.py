"""Execute the actual CPU/GPU merge blocks for every input permutation.
Usage: python tests/texture_merge_order_regression.py OUTPUT.cpp
"""
from pathlib import Path
import sys
root=Path(__file__).resolve().parents[1]
s=(root/'src/ObjectNormalMapUpdater.cpp').read_text(encoding='utf-8-sig')
def block(function,comment):
 a=s.index(function);a=s.index(comment,a);b=s.index('const bool isSecondGPU',a)
 return s[a:b]
prefix=r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>
namespace logger{template<class...T>void info(T&&...){};}
struct Image{std::array<int,3> pixels;};
struct Pointer{Image* value;Image* Get()const{return value;}};
struct Texture{std::shared_ptr<Image> image;Pointer normalmapTexture2D,normalmapUnorderedAccessView,normalmapShaderResourceView;
    explicit Texture(int id):image(std::make_shared<Image>()){
        image->pixels={id,id==10?0:id,id<30?0:id};
        normalmapTexture2D=normalmapUnorderedAccessView=normalmapShaderResourceView={image.get()};
    }};
struct NormalMapResult{int geometry;unsigned vertexCount;std::uint64_t hash;std::string textureName="body",geoName="mesh";std::shared_ptr<Texture> texture;bool existResource=false;};
struct TextureResourceData{int geometry;};using TextureResourceDataPtr=std::shared_ptr<TextureResourceData>;
using UpdateResult=std::vector<NormalMapResult>;using ResourceDatas=std::vector<TextureResourceDataPtr>;using MergedTextureGeometries=std::unordered_set<int>;
bool MergeTexture(void*,void*,TextureResourceDataPtr&,Image* dst,Image* src){for(int i=0;i<3;++i)if(!dst->pixels[i])dst->pixels[i]=src->pixels[i];return true;}
bool MergeTextureGPU(void* d,void* c,TextureResourceDataPtr& r,Image*,Image* dst,Image* src){return MergeTexture(d,c,r,dst,src);}
"""
def method(name,code):
 return 'void '+name+'(UpdateResult& results,ResourceDatas& resourceDatas,MergedTextureGeometries& mergedTextureGeometries){\nvoid* device=nullptr;void* context=nullptr;std::unordered_set<int> failedCopyResources;auto rejectTexture=[&](const NormalMapResult& failed){for(const auto& candidate:results)if(candidate.texture==failed.texture)failedCopyResources.insert(candidate.geometry);};\n'+code+'}\n'
suffix=r"""
int main(){
    unsigned cases=0;
    for(bool gpu:{false,true}){
        std::array<int,4> order{10,20,30,40};
        do{
            UpdateResult results;ResourceDatas resources;MergedTextureGeometries merged;
            for(int id:order){results.push_back({id,id==40?50u:100u,static_cast<std::uint64_t>(id),"body","mesh",std::make_shared<Texture>(id),false});resources.push_back(std::make_shared<TextureResourceData>(TextureResourceData{id}));}
            if(gpu)GPU(results,resources,merged);else CPU(results,resources,merged);
            for(std::size_t i=0;i<results.size();++i){
                assert(results[i].geometry==order[i] && resources[i]->geometry==order[i]);
                assert((results[i].texture->image->pixels==std::array<int,3>{10,20,30}));
                assert(results[i].texture==results.front().texture);
            }
            assert(!merged.contains(10)&&merged.size()==3);
            ++cases;
        }while(std::next_permutation(order.begin(),order.end()));
    }
    std::cout<<"PASS: "<<cases<<" actual CPU/GPU merge input permutations; content priority and resource alignment stable\n";
}
"""
order=(root/'include/TextureMergeOrder.h').read_text()
Path(sys.argv[1]).write_text(order+'\nusing Mus::BeforeTextureMerge;\n'+prefix+
 method('CPU',block('void ObjectNormalMapUpdater::PostProcessing(', '//merge texture'))+
 method('GPU',block('void ObjectNormalMapUpdater::PostProcessingGPU(', '// merge texture'))+suffix,encoding='utf-8')
