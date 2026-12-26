#include <algorithm>
#include <cassert>
#include <cmath>
#include <sstream>
#include "../include/SettingsCatalog.h"

int main() {
    Mus::RuntimeTuning defaults, live, full, logging;
    live.updateDistance = 1234.f;
    std::string error;
    std::istringstream removedKey("[Performance]\n");
    assert(Mus::ParseRuntimeTuningIni(removedKey, live, full, error));
    assert(full.updateDistance == defaults.updateDistance);
    std::istringstream loggingOnly("[Performance]\nUpdateDistance=9000\n");
    assert(Mus::ParseRuntimeTuningIni(loggingOnly, live, logging, error, true));
    assert(logging.updateDistance == live.updateDistance);
    std::istringstream scene("[Performance]\nDeferDuringSexLab=true\n");
    assert(!defaults.DeferDuringSexLab);
    assert(Mus::ParseRuntimeTuningIni(scene, live, full, error));
    assert(full.DeferDuringSexLab);
    assert(std::ranges::any_of(Mus::GetMenuSettingsCatalog(),
        [](const auto& setting) { return std::string_view(setting.key) == "DeferDuringSexLab"; }));
    full = defaults;
    full.DeferDuringSexLab = true;
    assert(Mus::DiffApplyPolicy(defaults, full) == Mus::ApplyPolicy::Immediate);
    assert(Mus::RuntimeGenerationSignature(defaults) == Mus::RuntimeGenerationSignature(full));
    std::istringstream capped("[Texture]\nMaxTextureSize=2048\n");
    assert(Mus::ParseRuntimeTuningIni(capped, defaults, full, error));
    assert(defaults.MaxTextureSize==0 && full.MaxTextureSize==2048);
    assert(Mus::DiffApplyPolicy(defaults,full)==Mus::ApplyPolicy::Regenerate);
    assert(Mus::RuntimeGenerationSignature(defaults)==Mus::RuntimeGenerationSignature(full));
    assert(std::ranges::any_of(Mus::GetMenuSettingsCatalog(),
        [](const auto& setting){return std::string_view(setting.key)=="MaxTextureSize";}));
    unsigned w=4096,h=2048;
    Mus::LimitTextureSize(w,h,0,false);
    assert(w==4096 && h==2048);
    Mus::LimitTextureSize(w,h,full.MaxTextureSize,false);
    assert(w==2048 && h==1024);
    w=1;h=16384;
    Mus::LimitTextureSize(w,h,1024,false);
    assert(w==1 && h==1024);
    w=4096;h=2052;
    Mus::LimitTextureSize(w,h,1023,true);
    assert(w==1020 && h==512);
    w=1;h=16384;
    Mus::LimitTextureSize(w,h,1024,true);
    assert(w==4 && h==1024);
}
