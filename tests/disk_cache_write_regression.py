"""Test actual disk writer/reader methods; D3D calls alone use CPU fixtures.
Usage: python tests/disk_cache_write_regression.py OUTPUT.cpp
"""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1])
subprocess.run([sys.executable, str(root / 'tests/disk_cache_snapshot_regression.py'), str(out)], check=True)
s = out.read_text(encoding='utf-8')
s = s[:s.index('int main(int argc,char** argv)')]
source = (root / 'src/NormalMapStore.cpp').read_text(encoding='utf-8-sig')

def extract(marker):
    start = source.index(marker)
    pos = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[start:pos]

s = s.replace('    D3D11_TEXTURE2D_DESC desc{};', '    D3D11_TEXTURE2D_DESC desc{};\n    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};', 1)
s = s.replace('    void GetDesc(D3D11_TEXTURE2D_DESC* out) const { *out=desc; }',
    '    void GetDesc(D3D11_TEXTURE2D_DESC* out) const { *out=desc; }\n    void GetDesc(D3D11_SHADER_RESOURCE_VIEW_DESC* out) const { *out=srv; }', 1)
s = s.replace('''            auto* bytes=static_cast<const char*>(data[mip].pSysMem);
            out->value->mips.emplace_back(bytes,bytes+data[mip].SysMemPitch*std::max(1u,desc->Height>>mip));''', '''            if(data) {
                auto* bytes=static_cast<const char*>(data[mip].pSysMem);
                const auto height=std::max(1u,desc->Height>>mip);
                const auto rows=desc->Format==DXGI_FORMAT_R8G8B8A8_UNORM?height:(height+3)/4;
                out->value->mips.emplace_back(bytes,bytes+data[mip].SysMemPitch*rows);
            } else out->value->mips.emplace_back(std::max(1u,desc->Width>>mip)*4*std::max(1u,desc->Height>>mip),0);''')
s = s.replace('    bool failTexture=false, failView=false;', '''    bool failTexture=false, failView=false;
    HRESULT CreateQuery(const D3D11_QUERY_DESC*,FakePointer* q) {
        q->value=std::make_shared<FakeTexture>();return S_OK;
    }''')
s = s.replace('namespace Shader { struct ShaderManager {', r'''
namespace Microsoft::WRL { template<class T> using ComPtr=FakePointer; }
std::function<void()> mapHook,compressHook;
bool failMap=false,failCompress=false,busyMap=false;
struct Context {
    HRESULT status=S_OK;
    unsigned copies=0;
    void CopyResource(FakeTexture* dst,FakeTexture* src){dst->mips=src->mips;++copies;}
    void End(FakeTexture*){}
    HRESULT GetData(FakeTexture*,void*,UINT,UINT flags){
        Check(flags==D3D11_ASYNC_GETDATA_DONOTFLUSH,"query forced a flush");return status;
    }
} context;
int ObservedCompress(const char* input,char* output,int size,int capacity){
    if(compressHook)compressHook();
    return failCompress ? 0 : LZ4_compress_default(input,output,size,capacity);
}
namespace Shader {
struct ShaderLocker{explicit ShaderLocker(Context*){}};
struct ShaderLockGuard{explicit ShaderLockGuard(ShaderLocker&){}};
struct MapGuard{
    FakeTexture* texture;unsigned mip;
    MapGuard(Context*,FakeTexture* value,unsigned level,D3D11_MAP,bool,UINT flags):texture(value),mip(level){
        Check(flags==D3D11_MAP_FLAG_DO_NOT_WAIT && context.status==S_OK,"blocking or premature Map");
        if(mapHook)mapHook();
    }
    bool IsValid()const{return !failMap && !busyMap;}HRESULT GetHR()const{return busyMap?DXGI_ERROR_WAS_STILL_DRAWING:E_FAIL;}
    unsigned GetRowPitch()const{
        const auto height=std::max(1u,texture->desc.Height>>mip);
        const auto rows=texture->desc.Format==DXGI_FORMAT_R8G8B8A8_UNORM?height:(height+3)/4;
        return static_cast<unsigned>(texture->mips[mip].size()/rows);
    }
    template<class T>T* Get(){return reinterpret_cast<T*>(texture->mips[mip].data());}
};
struct ShaderManager {''')
s = s.replace('    Device* GetDevice(){return &device;}', '    Device* GetDevice(){return &device;}\n    Context* GetContext(){return &context;}')
s = s.replace('    bool GetDiskCache()const{return true;}', '    bool enabled=true;\n    bool GetDiskCache()const{return enabled;}')
s = s.replace('struct Readback { TextureResourcePtr source; std::uint64_t generation{}; };',
              '''struct Readback { TextureResourcePtr source; FakePointer staging,ready;
                  std::vector<std::uint64_t> componentHashes; D3D11_SHADER_RESOURCE_VIEW_DESC view{};
                  std::chrono::steady_clock::time_point started{}; std::uint64_t generation{}; };''')
s = s.replace('    fs::path folder;', '''    fs::path folder;
    std::string baseFolder;
    std::uint64_t currentDiskCacheSize=0;
    void AddDiskCacheSize(std::uint64_t bytes){currentDiskCacheSize+=bytes;}
    void RemoveDiskCacheSize(std::uint64_t bytes){currentDiskCacheSize-=std::min(bytes,currentDiskCacheSize);}
    void Init();
    bool AdvanceReadback(std::uint64_t,Readback&);
    bool CreateDiskCache(std::uint64_t,const Readback&);
    void CreateDiskCache(std::uint64_t key,TextureResourcePtr resource) {
        Readback item;item.source=resource;item.generation=diskGeneration.load();
        Check(!AdvanceReadback(key,item),"missing async copy");
        Check(AdvanceReadback(key,item),"missing ready event");
    }
    void RemoveDiskCache(std::uint64_t);''')
methods = '\n'.join(extract(marker) for marker in ['bool NormalMapStore::AdvanceReadback','bool NormalMapStore::CreateDiskCache',
    'void NormalMapStore::Init()', 'void NormalMapStore::RemoveDiskCache'])
methods = methods.replace('LZ4_compress_default(', 'ObservedCompress(')
suffix = r'''
TextureResourcePtr MakeInput(std::uint64_t hash,char tag){
    auto resource=std::make_shared<TextureResource>();resource->componentHashes={hash};
    resource->normalmapTexture2D.value=std::make_shared<FakeTexture>();
    auto& texture=*resource->normalmapTexture2D.value;auto& desc=texture.desc;
    desc.Width=desc.Height=4;desc.MipLevels=2;desc.ArraySize=desc.SampleDesc.Count=1;
    desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    texture.mips={std::vector<char>(64,tag),std::vector<char>(16,tag+1)};
    resource->normalmapShaderResourceView.value=std::make_shared<FakeTexture>();
    auto& srv=resource->normalmapShaderResourceView.value->srv;
    srv.Format=desc.Format;srv.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;srv.Texture2D.MipLevels=2;
    return resource;
}
int main(int argc,char** argv){
    Check(argc==2,"supply isolated fixture directory");
    NormalMapStore store;store.folder=argv[1];fs::create_directories(store.folder);
    NormalMapStore::Readback pending;
    pending.source=MakeInput(6,'X');
    context.status=S_FALSE;
    Check(!store.AdvanceReadback(6,pending) && !store.AdvanceReadback(6,pending),"copy must remain pending");
    Check(!pending.source && pending.staging,"queue retained both source and staging");
    Check(context.copies==1 && !store.GetDiskCache(6),"copy repeated or published early");
    context.status=S_OK;
    busyMap=true;
    Check(!store.AdvanceReadback(6,pending) && !store.GetDiskCache(6),"busy Map did not defer");
    busyMap=false;
    Check(store.AdvanceReadback(6,pending) && context.copies==1,"readback retry failed");
    CheckTag(store.GetDiskCache(6),'X');
    pending={}; pending.source=MakeInput(7,'Y');
    Check(!store.AdvanceReadback(7,pending),"missing timeout fixture");
    pending.started-=std::chrono::seconds(3);
    Check(store.AdvanceReadback(7,pending) && !store.GetDiskCache(7),"expired event published");
    context.status=S_OK;
    WriteEntry(store,29,'L',true);
    Check(!store.GetDiskCache(29),"legacy metadata reused a possibly position-dependent image");
    store.CreateDiskCache(29,MakeInput(29,'S'));
    NormalMapStore reopened;reopened.folder=store.folder;
    CheckTag(reopened.GetDiskCache(29),'S');
    for (auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC3_UNORM, DXGI_FORMAT_BC7_UNORM}) {
        const std::uint64_t key=1000+format;
        auto input=MakeInput(key,'P');
        auto& texture=*input->normalmapTexture2D.Get();
        texture.desc.Width=7; texture.desc.Height=9; texture.desc.MipLevels=3; texture.desc.Format=format;
        auto& view=input->normalmapShaderResourceView->srv;
        view.Format=format; view.Texture2D.MipLevels=3;
        texture.mips.resize(3);
        for(unsigned level=0;level<3;++level){
            const auto height=std::max(1u,9u>>level);
            const auto rows=format==DXGI_FORMAT_R8G8B8A8_UNORM?height:(height+3)/4;
            auto& bytes=texture.mips[level]; bytes.resize(64*rows);
            for(std::size_t i=0;i<bytes.size();++i) bytes[i]=static_cast<char>((17*i+level)&255);
        }
        store.CreateDiskCache(key,input);
        auto loaded=reopened.GetDiskCache(key);
        Check(loaded && loaded->normalmapTexture2D->mips==texture.mips,"padded mip readback changed");
    }
    for(unsigned mode=0;mode<4;++mode){
        Config::GetSingleton().clear=false;Config::GetSingleton().enabled=true;
        const auto hash=30+mode;
        store.CreateDiskCache(hash,MakeInput(hash,'A'));
        CheckTag(store.GetDiskCache(hash),'A');
        std::promise<void> entered,resume;auto proceed=resume.get_future().share();std::atomic<bool> first=true;
        compressHook=[&]{if(first.exchange(false)){entered.set_value();proceed.wait();}};
        bool mapUnlocked=true;
        mapHook=[&]{std::thread probe([&]{bool free=store.diskIOLock.try_lock();if(free)store.diskIOLock.unlock();mapUnlocked &= free;});probe.join();};
        auto write=std::async(std::launch::async,[&]{store.CreateDiskCache(hash,MakeInput(hash,'B'));});
        const bool ready=entered.get_future().wait_for(5s)==std::future_status::ready;
        const bool unlocked=ready && store.diskIOLock.try_lock();
        if(unlocked){
            store.diskIOLock.unlock();
            CheckTag(store.GetDiskCache(hash),'A');
            if(mode==1){Config::GetSingleton().clear=true;store.ClearDiskCache();Config::GetSingleton().clear=false;}
            if(mode==2)store.Init();
            if(mode==3)Config::GetSingleton().enabled=false;
        }
        resume.set_value();write.get();compressHook={};mapHook={};
        Check(ready&&unlocked&&mapUnlocked,"GPU readback/compression held disk transaction lock");
        Config::GetSingleton().enabled=true;
        if(mode==1){Check(!fs::exists(store.GetCacheFileName(hash,-1)),"old generation resurrected cleared files");Check(store.diskCacheInfoMap.empty(),"old generation resurrected metadata");}
        else CheckTag(store.GetDiskCache(hash),mode==0?'B':'A');
    }
    store.CreateDiskCache(60,MakeInput(60,'C'));
    failMap=true;store.CreateDiskCache(60,MakeInput(60,'D'));failMap=false;CheckTag(store.GetDiskCache(60),'C');
    failCompress=true;store.CreateDiskCache(60,MakeInput(60,'E'));failCompress=false;CheckTag(store.GetDiskCache(60),'C');
    Config::GetSingleton().clear=true;store.ClearDiskCache();
    std::cout<<"PASS actual disk writer: unlocked GPU/LZ4 preparation, concurrent reader, clear/init generation, disabled cache and failure preservation\n";
}
'''
out.write_text(s + methods + suffix, encoding='utf-8')
