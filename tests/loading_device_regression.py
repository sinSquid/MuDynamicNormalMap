"""Exercise production loading overrides and the device barrier before applying settings."""
from pathlib import Path
import sys

root = Path(__file__).resolve().parents[1]
cfg = (root / "src/Config.cpp").read_text(encoding="utf-8-sig")
tasks = (root / "src/TaskManager.cpp").read_text(encoding="utf-8-sig")
apply = tasks[tasks.index("void TaskManager::ExecuteMenuApply"):tasks.index("TaskManager::~TaskManager")]
assert apply.index("IsInLoading.load()") < apply.index("RestoreLoadingDevice()") < apply.index("updater.Init()")
state = cfg[cfg.index("struct LoadingOverride"):cfg.index("    void InitialSetting()")].split("\n    }")[0]
switch = cfg[cfg.index("bool SetImmediately(bool"):cfg.rindex("}")].rstrip()
barrier = tasks[tasks.index("bool TaskManager::RestoreLoadingDevice()"):tasks.index("void TaskManager::RunUpdateQueue()")]
prefix = """
#include <atomic>
#include <cassert>
#include <optional>
struct Config {
    bool enabled=true, mainGPU=true;
    static Config& GetSingleton(){static Config c;return c;}
    bool GetProcessingInLoading(){return enabled;}
    bool GetProcessingInLoadingWithMainGPU(){return mainGPU;}
};
struct ObjectNormalMapUpdater {
    int busy=0;
    static ObjectNormalMapUpdater& GetSingleton(){static ObjectNormalMapUpdater u;return u;}
    int GetCount(){return busy;}
};
namespace logger {void warn(const char*){}}
std::atomic_bool isImmediately=false, isNoSplitGPU=false, isSecondGPUEnabled=true;
int currentProcessingThreads=1,processingThreads=1,processingThreadsFull=2;
int currentActorThreads=1,actorThreads=1,actorThreadsFull=2;
struct TaskManager {
    bool isRevertDone=false, isAfterLoading=true;
    bool pending=false;
    bool HasPendingUpdates() const { return pending; }
    bool RestoreLoadingDevice();
};
"""
check = """
int main(){
    TaskManager tasks;
    auto& updater=ObjectNormalMapUpdater::GetSingleton();
    assert(!SetImmediately(true,true) && isSecondGPUEnabled);
    assert(SetImmediately(true,false) && !isSecondGPUEnabled && isNoSplitGPU);
    assert(SetImmediately(true,false));
    tasks.pending=true;
    assert(!tasks.RestoreLoadingDevice() && !isSecondGPUEnabled && !tasks.isRevertDone);
    tasks.pending=false;
    updater.busy=1;
    assert(!tasks.RestoreLoadingDevice() && !tasks.isRevertDone);
    updater.busy=0;
    assert(tasks.RestoreLoadingDevice() && isSecondGPUEnabled && !isNoSplitGPU);
    assert(!tasks.isAfterLoading && tasks.isRevertDone && currentProcessingThreads==1);
    Config::GetSingleton().mainGPU=false;
    isNoSplitGPU=true;
    assert(SetImmediately(true,false) && SetImmediately(false,false));
    isNoSplitGPU=false;
    assert(SetImmediately(true,false) && SetImmediately(false,false) && !isNoSplitGPU);
}
"""
Path(sys.argv[1]).write_text(prefix + state + switch + barrier + check, encoding="utf-8")
