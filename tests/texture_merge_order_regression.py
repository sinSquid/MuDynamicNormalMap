"""Exercise the production merge planner and cache-certificate builder for both backends.
Usage: python tests/texture_merge_order_regression.py OUTPUT.cpp
"""
from pathlib import Path
import sys
root=Path(__file__).resolve().parents[1]
s=(root/'src/ObjectNormalMapUpdater.cpp').read_text(encoding='utf-8-sig')
start = s.index('const auto rejectTexture', s.index('void ObjectNormalMapUpdater::PostProcessing('))
post = s[start:s.index('const bool isSecondGPU', start)]
prefix=r"""
#include <algorithm>
#include "TextureInputRetries.h"
using Mus::TextureInputRetries;
#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
namespace logger{template<class...T>void info(T&&...){};}
struct Image{std::array<int,3> pixels;};
struct Pointer{Image* value;Image* Get()const{return value;}};
struct Texture{std::shared_ptr<Image> image;Pointer normalmapTexture2D,normalmapUnorderedAccessView,normalmapShaderResourceView;
    int id; std::vector<std::uint64_t> componentHashes;
    explicit Texture(int id):image(std::make_shared<Image>()),id(id){
        image->pixels={id,id==10?0:id,id<30?0:id};
        normalmapTexture2D=normalmapUnorderedAccessView=normalmapShaderResourceView={image.get()};
    }};
struct NormalMapResult{int geometry;unsigned vertexCount;std::uint64_t hash;std::string textureName="body",geoName="mesh";std::shared_ptr<Texture> texture;bool existResource=false;Mus::TextureMergePriority mergePriority;};
struct TextureResourceData{int geometry;unsigned serial=0;};using TextureResourceDataPtr=std::shared_ptr<TextureResourceData>;
using UpdateResult=std::vector<NormalMapResult>;using ResourceDatas=std::vector<TextureResourceDataPtr>;using MergedTextureGeometries=std::unordered_set<int>;
using Publication=std::pair<std::uint64_t,std::vector<std::uint64_t>>;
struct NormalMapStore{
    static NormalMapStore& GetSingleton(){static NormalMapStore store;return store;}
    std::vector<Publication> published;
    void AddResource(std::uint64_t hash,const std::shared_ptr<Texture>& texture){published.emplace_back(hash,texture->componentHashes);}
};
std::vector<unsigned> mergeCalls; unsigned failAt=0;
bool MergeTexture(void*,void*,TextureResourceDataPtr& resource,Image* dst,Image* src){
    mergeCalls.push_back(resource->serial);
    if(mergeCalls.size()==failAt)return false;
    for(int i=0;i<3;++i)if(!dst->pixels[i])dst->pixels[i]=src->pixels[i];
    return true;
}
bool MergeTextureGPU(void* d,void* c,TextureResourceDataPtr& r,Image*,Image* dst,Image* src){return MergeTexture(d,c,r,dst,src);}
"""
def method(code):
    # Game geometry identities are represented by integers in this standalone test.
    code=code.replace("RE::BSGeometry*", "int")
    return '''void Actual(bool gpuGeneration,UpdateResult& results,ResourceDatas& resourceDatas,MergedTextureGeometries& mergedTextureGeometries,
        std::unordered_set<int>& failedCopyResources,const std::unordered_set<const Texture*>& compressionFallbacks, std::vector<std::pair<int,NormalMapResult>> requested={}){
        void* device=nullptr;void* context=nullptr;
        std::unordered_set<std::string> incomplete{"0"};
        if(requested.empty())for(const auto& result:results)
            if(!result.existResource)requested.emplace_back(result.geometry,result);
    '''+code+'''for(const auto& result:results)
        if(!result.existResource&&!failedCopyResources.contains(result.geometry)&&!mergedTextureGeometries.contains(result.geometry)) publishResource(result);
    }\n'''
suffix=r"""
void Reference(UpdateResult& results,ResourceDatas& resources,MergedTextureGeometries& merged,
        std::unordered_set<int>& failed,const std::unordered_set<const Texture*>& fallbacks) {
    auto reject=[&](const auto& rejected){
        for(const auto& result:results)
            if (result.texture==rejected.texture || (!result.existResource && result.textureName==rejected.textureName))
                failed.insert(result.geometry);
    };
    std::vector<NormalMapResult*> order;
    for(auto& result:results)order.push_back(&result);
    std::sort(order.begin(),order.end(),[](auto* a,auto* b){
        return Mus::BeforeTextureMerge(a->vertexCount,a->mergePriority,b->vertexCount,b->mergePriority);
    });
    for(const auto* dst:order) {
        if(dst->existResource||failed.contains(dst->geometry)||merged.contains(dst->geometry))continue;
        for(auto* src:order) {
            if(src->existResource||failed.contains(src->geometry)||merged.contains(src->geometry)||
               src->geometry==dst->geometry||src->textureName!=dst->textureName||src->vertexCount>dst->vertexCount)continue;
            auto it=std::find_if(resources.begin(),resources.end(),[&](const auto& r){return r->geometry==src->geometry;});
            if(it==resources.end()||!MergeTexture(nullptr,nullptr,*it,dst->texture->image.get(),src->texture->image.get())){
                reject(*dst);reject(*src);break;
            }
            src->texture=dst->texture;merged.insert(src->geometry);
        }
    }
    for(const auto& result:results){
        if(result.textureName=="0"||result.existResource||failed.contains(result.geometry)||merged.contains(result.geometry)||fallbacks.contains(result.texture.get()))continue;
        std::vector<std::uint64_t> hashes;
        for(const auto& alias:results)if(!alias.existResource&&alias.texture==result.texture)hashes.push_back(alias.hash);
        std::sort(hashes.begin(),hashes.end());hashes.erase(std::unique(hashes.begin(),hashes.end()),hashes.end());
        result.texture->componentHashes=std::move(hashes);
        NormalMapStore::GetSingleton().AddResource(result.hash,result.texture);
    }
}
struct Run {
    std::vector<std::pair<int,std::array<int,3>>> images;
    MergedTextureGeometries merged;
    std::unordered_set<int> failed;
    std::vector<unsigned> merges;
    std::vector<Publication> publications;
    bool operator==(const Run&) const=default;
};
Run Exercise(unsigned seed,bool reference,bool gpu,int boundary=0) {
    std::mt19937 random(seed);
    const int count=boundary?boundary:(seed%31==1)?192:(seed%8==0)?0:1+static_cast<int>(random()%96);
    const int groups=1+static_cast<int>(random()%19);
    UpdateResult results;ResourceDatas resources;Run run;
    std::unordered_set<const Texture*> fallback;
    if(boundary){
        // An earlier cached slot supplies the first resource for geometry 8.
        results.push_back({-1,0,0,"cached","mesh",std::make_shared<Texture>(2000),true,{}});
        resources.push_back(std::make_shared<TextureResourceData>(TextureResourceData{8,9999}));
    }
    for(int i=0;i<count;++i) {
        auto image=std::make_shared<Texture>(i+1);
        if(boundary){
            results.push_back({i,20u,static_cast<unsigned>(i),std::to_string(i%2),"mesh",image,false,{static_cast<unsigned>(i),0,0}});
            resources.push_back(std::make_shared<TextureResourceData>(TextureResourceData{i,static_cast<unsigned>(i)}));
            continue;
        }
        // Some synthetic callers arrive with shared wrappers and cached entries.
        if(i && random()%9==0)image=results[random()%i].texture;
        const int geometry=random()%4?i:static_cast<int>(random()%(i+1));
        results.push_back({geometry,static_cast<unsigned>(random()%4),random()%17,std::to_string(random()%groups),
            "mesh",image,random()%5==0,{random()%3,random()%3,static_cast<unsigned>(random()%3)}});
        resources.push_back(std::make_shared<TextureResourceData>(TextureResourceData{
            random()%11==0?-1:geometry,static_cast<unsigned>(i)}));
        if(random()%12==0)run.merged.insert(geometry);
        if(random()%17==0)fallback.insert(image.get());
    }
    auto& publications=NormalMapStore::GetSingleton().published;
    publications.clear();mergeCalls.clear();failAt=boundary?20:(seed%3==0)?1+random()%10:0;
    if(reference)Reference(results,resources,run.merged,run.failed,fallback);
    else Actual(gpu,results,resources,run.merged,run.failed,fallback);
    for(const auto& r:results)run.images.emplace_back(r.texture->id,r.texture->image->pixels);
    run.merges=mergeCalls;run.publications=publications;
    return run;
}
int main(){
    unsigned cases=0;
    for(bool gpu:{false,true}){
        // A failed allocation removed one output before merge. No fragment
        // of its group may be published, but an unrelated group is still valid.
        {
            NormalMapResult a{10,10,101,"body","a",std::make_shared<Texture>(10)};
            NormalMapResult b{20,10,102,"body","b",std::make_shared<Texture>(20)};
            NormalMapResult c{30,10,103,"hands","c",std::make_shared<Texture>(30)};
            UpdateResult results{a,c}; ResourceDatas resources;
            MergedTextureGeometries merged; std::unordered_set<int> failed;
            auto& published = NormalMapStore::GetSingleton().published;
            published.clear();
            Actual(gpu,results,resources,merged,failed,{},{{10,a},{20,b},{30,c}});
            assert(failed.contains(10)&&!failed.contains(30));
            assert(published.size()==1 && published[0].first==103);
        }
        std::array<int,4> order{10,20,30,40};
        do{
            UpdateResult results;ResourceDatas resources;MergedTextureGeometries merged;
            for(int id:order){
                // Layer priority stays independent of the cache hashes, which rank in reverse.
                Mus::TextureMergePriority priority{static_cast<unsigned>(id == 10 ? 1 : 2),
                    static_cast<unsigned>(id < 30 ? 0 : 1), static_cast<unsigned>(id)};
                results.push_back({id,id==40?50u:100u,static_cast<std::uint64_t>(100-id),"body","mesh",std::make_shared<Texture>(id),false,priority});
                resources.push_back(std::make_shared<TextureResourceData>(TextureResourceData{id}));
            }
            std::unordered_set<int> failed;
            Actual(gpu,results,resources,merged,failed,{});
            for(std::size_t i=0;i<results.size();++i){
                assert(results[i].geometry==order[i] && resources[i]->geometry==order[i]);
                assert((results[i].texture->image->pixels==std::array<int,3>{10,20,30}));
                assert(results[i].texture==results.front().texture);
            }
            assert(!merged.contains(10)&&merged.size()==3);
            ++cases;
        }while(std::next_permutation(order.begin(),order.end()));
    }
    for(unsigned seed=0;seed<2000;++seed) {
        auto baseline=Exercise(seed,true,false);
        assert(Exercise(seed,false,false)==baseline);
        assert(Exercise(seed,false,true)==baseline);
    }
    for(int count:{47,48,127,128,192}){
        const auto baseline=Exercise(0,true,false,count);
        for(bool gpu:{false,true}){
            auto checked=Exercise(0,false,gpu,count);
            assert(checked==baseline && checked.failed.contains(0) && checked.failed.contains(40));
            assert(checked.failed.contains(8) && checked.merges.at(3)==9999 && checked.merges.size()>20);
        }
    }
    std::cout<<"PASS: "<<cases<<" layer permutations and 4000 CPU/GPU differential cases, including aliases, duplicate identities, missing resources, failures and certificates\n";
}
"""
order=(root/'include/TextureMergeOrder.h').read_text()
Path(sys.argv[1]).write_text(order+'\nusing Mus::BeforeTextureMerge;\n'+prefix+
 method(post)+suffix,encoding='utf-8')
