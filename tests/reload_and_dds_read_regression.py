from pathlib import Path
import sys
r=Path(__file__).resolve().parents[1]
cfg=(r/'src/Config.cpp').read_text(encoding='utf-8-sig')
fn=cfg[cfg.index('bool Config::LoadConfig(bool'):cfg.index('bool Config::LoadConfig(std::ifstream')].replace('Config::LoadConfig','LoadConfig')
sh=(r/'src/ShaderManager.cpp').read_text(encoding='utf-8-sig')
i=sh.index('std::vector<std::uint8_t> buffer(file.stream->totalSize)')
j=sh.index('DirectX::ScratchImage image;',i)
body=sh[i:j]
code=r"""
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cassert>
#include <sstream>
#include <cstring>
#include "RuntimeSettingsFiles.h"
namespace Mus {
RuntimeTuning current;
const RuntimeTuning* GetRuntimeTuning(){return &current;}
bool ApplyRuntimeTuning(const RuntimeTuning& x,std::string&){current=x;return true;}
void RefreshSourceAssetVersions(){}
std::filesystem::path fixtureFolder; std::filesystem::path GetRuntimeSKSEDirectory(){return fixtureFolder;}
namespace logger{template<class...T>void error(T...){}}
"""+fn+r"""
}
namespace logger{template<class...T>void error(T...){}}
namespace RE::BSResource{enum class ErrorCode{kNone,kError};}
struct Stream{
 std::string data="abcdefgh";size_t totalSize=8, offset=0;int fail=0;
 RE::BSResource::ErrorCode DoRead(void* p,size_t remaining,uint64_t& read){
  if(fail==1){read=0;return RE::BSResource::ErrorCode::kNone;}
  if(fail==2){read=remaining+1;return RE::BSResource::ErrorCode::kNone;}
  if(fail==3){return RE::BSResource::ErrorCode::kError;}
  read=std::min<size_t>(remaining,3);std::memcpy(p,data.data()+offset,read);offset+=read;return RE::BSResource::ErrorCode::kNone;}
};
bool load(Stream* input){struct {Stream* stream;}file{input};std::string filePath;
"""+body+r"""
return std::string(buffer.begin(),buffer.end())==input->data;}
int main(){
Mus::fixtureFolder=std::filesystem::temp_directory_path()/("mu-reload-check-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())); assert(std::filesystem::create_directory(Mus::fixtureFolder)); std::ofstream(Mus::fixtureFolder/"MuDynamicNormalMap.ini")<<"[Performance]\nGPUEnable=false\nUpdateDistance=1024\n";
Mus::current.GPUEnable=true;
assert(Mus::LoadConfig(true)&&Mus::current.GPUEnable&&Mus::current.updateDistance==1024);
assert(Mus::LoadConfig(false)&&!Mus::current.GPUEnable);std::filesystem::remove(Mus::fixtureFolder/"MuDynamicNormalMap.ini"); std::filesystem::remove(Mus::fixtureFolder); Stream stream;
assert(load(&stream));for(stream.fail=1;stream.fail<=3;stream.fail++)assert(!load(&stream));
}
"""
Path(sys.argv[1]).write_text(code, encoding='utf-8')
