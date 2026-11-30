"""Generate a concurrent first-read and reload test of the production DDS fingerprint cache using a mock resource stream."""
from pathlib import Path
import sys
r=Path(__file__).resolve().parents[1]
s=(r/'src/ObjectNormalMapUpdater.cpp').read_text('utf-8-sig')
start=s.index('        struct AssetVersionShard');end=s.index('    namespace {',s.index('void RefreshSourceAssetVersions()',start))
body=s[start:end]
prefix=r"""
#include <Windows.h>
#include <xxhash.h>
#include <memory>
#include <algorithm>
#include <unordered_map>
#include <chrono>
#include <cassert>
#include <atomic>
#include <array>
#include <string>
#include <mutex>
#include <cstring>
#include <vector>
#include <future>
struct Tuning {bool DiskCache=true,ClearDiskCache=false;};
struct Config {Tuning t;static Config& GetSingleton(){static Config c;return c;}Tuning* GetRuntimeTuning(){return &t;}};
struct UpdateTextureSet{std::string srcTexturePath,detailTexturePath,overlayTexturePath,maskTexturePath;};
std::string lowLetter(std::string s){for(auto& c:s)if(c>=65 && c<=90)c+=32;return s;}std::string stringRemoveStarts(std::string s,std::string p){return s.starts_with(p)?s.substr(p.size()):s;}bool stringStartsWith(std::string s,std::string p){return s.starts_with(p);}
std::string contents(280000,'A'); std::atomic<unsigned> opens=0;
namespace RE {namespace BSResource{enum ErrorCode{kNone,kFail};}
struct MockStream{uint32_t totalSize=static_cast<uint32_t>(contents.size());size_t pos=0;auto DoOpen(){++opens;return BSResource::kNone;}
auto DoRead(void* buf,uint64_t size,uint64_t& n){n=std::min<uint64_t>(size,8173);memcpy(buf, contents.data()+pos,n);pos+=n;return BSResource::kNone;}};
struct BSResourceNiBinaryStream{std::unique_ptr<MockStream> stream;BSResourceNiBinaryStream(std::string s){if(s=="textures\\base.dds")stream=std::make_unique<MockStream>();}bool good(){return bool(stream);}};}
namespace Mus {namespace {
"""
post=r"""
}
int main(){using namespace Mus; UpdateTextureSet input{"textures\\base.dds","","",""};
auto first=PersistentInputVersions(input);assert(opens==1);
auto second=PersistentInputVersions(input);assert(first==second&&opens==1);
contents.back()='B';RefreshSourceAssetVersions();
std::vector<std::future<std::string>> jobs;for(int i=0;i<8;++i)jobs.push_back(std::async(std::launch::async,[&]{return PersistentInputVersions(input);}));
for(auto& j:jobs)assert(j.get()!=first);assert(opens==2);
Config::GetSingleton().t.ClearDiskCache=true;assert(PersistentInputVersions(input).empty()&&opens==2);
}
"""
Path(sys.argv[1]).write_text(prefix+body+post, encoding='utf-8')
