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
}
