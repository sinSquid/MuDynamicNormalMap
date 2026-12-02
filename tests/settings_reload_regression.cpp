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
}
