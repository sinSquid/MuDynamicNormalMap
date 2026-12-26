#include "TaskManager.h"
#include "Rendering/MuBridge.h"
#include "Compat/OSkin.h"
#include "Compat/SkinPaths.h"
#include "Lifecycle.h"
#include "RestoreQueue.h"
#include "SettingsCatalog.h"
#include "RuntimeSettingsFiles.h"
#include "SourceAssetVersion.h"

namespace Mus {
    namespace {
        bool IsOverlayGeometryName(std::string_view lowerName) {
            return lowerName.contains("[ovl") || lowerName.contains("[sovl") || lowerName.contains("overlay");
        }

        bool GeometryBuffersPending(RE::BSGeometry* geometry) {
            const auto* shape = geometry ? geometry->AsTriShape() : nullptr;
            if (!shape) return false;
            auto desc = geometry->GetGeometryRuntimeData().vertexDesc;
            if (!desc.HasFlag(RE::BSGraphics::Vertex::VF_VERTEX) ||
                !desc.HasFlag(RE::BSGraphics::Vertex::VF_UV)) return false;
            const auto partition = GetSkinPartition(geometry);
            if (!partition) return true;
            const auto count = shape->GetTrishapeRuntimeData().vertexCount ?
                shape->GetTrishapeRuntimeData().vertexCount : partition->vertexCount;
            if (!count || !desc.GetSize() || !partition->numPartitions || partition->partitions.empty()) return true;
            const auto* buffer = partition->partitions[0].buffData;
            if (!buffer || !buffer->rawVertexData) return true;
            for (const auto& part : partition->partitions)
                if (part.triangles && !part.triList) return true;
            return false;
        }

        // Material writes target the game's renderer even when compute uses a second GPU.
        class MaterialLock {
        public:
            MaterialLock() : renderer(RE::BSGraphics::Renderer::GetSingleton()) { renderer->Lock(); }
            ~MaterialLock() { renderer->Unlock(); }
            MaterialLock(const MaterialLock&) = delete;
            MaterialLock& operator=(const MaterialLock&) = delete;
        private:
            RE::BSGraphics::Renderer* renderer;
        };
    }
    bool TaskManager::IsActorEnabled(RE::Actor* actor) const {
        if (!actor) return false;
        const auto tuning = Config::GetSingleton().GetRuntimeTuning();
        if (IsPlayer(actor->formID) ? !tuning->PlayerEnable : !tuning->NPCEnable) return false;
        const auto sex = GetSex(actor);
        return !(sex == RE::SEX::kMale && !tuning->MaleEnable) &&
               !(sex == RE::SEX::kFemale && !tuning->FemaleEnable);
    }
    bool TaskManager::IsActorInRange(RE::Actor* actor) const {
        if (IsInvalidActor(actor)) return false;
        if (IsPlayer(actor->formID)) return true;
        const auto tuning = Config::GetSingleton().GetRuntimeTuning();
        const float distance = tuning->updateDistance * tuning->updateDistance;
        if (distance <= floatPrecision) return true;
        const auto camera = RE::PlayerCamera::GetSingleton();
        return camera && camera->GetRuntimeData2().pos.GetSquaredDistance(
            actor->loadedData->data3D->world.translate) <= distance;
    }
    bool TaskManager::SceneRefreshEnabled() const {
        return sexLabAnimatingFaction && Config::GetSingleton().GetRuntimeTuning()->DeferDuringSexLab;
    }

    bool TaskManager::ChecksSceneRefresh() const {
        return sceneRefreshTracking.load() || SceneRefreshEnabled();
    }

    void TaskManager::ResetSessionUpdates() {
        std::lock_guard lock(updateSlotQueueLock);
        sceneRefresh.Clear();
        sceneRefreshTracking.store(false);
        sceneRefreshCursor = 0;
        actorRestores.clear();
        restoreCursor = 0;
        inputRetries.clear();
        updateSlotQueue.clear();
        deferredRefreshes.Clear();
        refreshTiming.clear();
        pendingBufferGroups.clear();
        priorityQueuedActor.reset();
    }

    bool TaskManager::DeferSceneScanIfHeld(RE::FormID id) {
        if (!sceneRefreshTracking.load()) return false;
        std::lock_guard lock(updateSlotQueueLock);
        const auto found = sceneRefresh.actors.find(id);
        if (found == sceneRefresh.actors.end() || !found->second.held) return false;
        found->second.needsScan = true;
        return true;
    }

    bool TaskManager::DeferSceneRefresh(RE::Actor* actor, bool skippedScan) {
        const bool enabled = SceneRefreshEnabled();
        if (!enabled && !sceneRefreshTracking.load()) return false;
        const bool inScene = enabled && !actor->IsDeleted() && actor->IsInFaction(sexLabAnimatingFaction);
        const auto id = actor->formID;
        std::lock_guard lock(updateSlotQueueLock);
        auto* entry = sceneRefresh.Observe(id, inScene, skippedScan, SceneRefreshQueue::Clock::now(), kAll);
        if (!entry) return false;
        sceneRefreshTracking.store(true);
        entry->slots |= deferredRefreshes.Take(id);
        refreshTiming.erase(id);
        if (const auto queued = updateSlotQueue.find(id); queued != updateSlotQueue.end()) {
            entry->slots |= queued->second;
            updateSlotQueue.erase(queued);
        }
        return true;
    }

    bool TaskManager::HoldLayerRestore(RE::Actor* actor, std::function<void()> resume) {
        if (!DeferSceneRefresh(actor)) return false;
        std::lock_guard lock(updateSlotQueueLock);
        const auto it = sceneRefresh.actors.find(actor->formID);
        if (it == sceneRefresh.actors.end() || !it->second.held) return false;
        it->second.restoreLayer = std::move(resume);
        return true;
    }

    void TaskManager::RunSceneRefreshes() {
        if (!sceneRefreshTracking.load()) return;
        std::array<RE::FormID, 32> ids{};
        std::size_t count = 0;
        {
            std::lock_guard lock(updateSlotQueueLock);
            auto& actors = sceneRefresh.actors;
            const auto limit = std::min(ids.size(), actors.size());
            auto it = actors.upper_bound(sceneRefreshCursor);
            while (count < limit) {
                if (it == actors.end()) it = actors.begin();
                ids[count++] = it++->first;
            }
        }
        auto& detector = ActorVertexHasher::GetSingleton();
        unsigned resumed = 0;
        bool scanned = false;
        for (std::size_t i = 0; i < count; ++i) {
            const auto id = ids[i];
            sceneRefreshCursor = id;
            auto* actor = GetFormByID<RE::Actor*>(id);
            if (!actor || actor->IsDeleted()) {
                std::lock_guard lock(updateSlotQueueLock);
                if (const auto found = sceneRefresh.actors.find(id); found != sceneRefresh.actors.end()) {
                    if (auto job = found->second.job.lock()) job->superseded.store(true);
                    sceneRefresh.actors.erase(found);
                    sceneRefreshTracking.store(!sceneRefresh.actors.empty());
                }
                continue;
            }
            DeferSceneRefresh(actor);
            bool needsScan = false;
            {
                std::lock_guard lock(updateSlotQueueLock);
                const auto found = sceneRefresh.actors.find(id);
                if (found == sceneRefresh.actors.end()) continue;
                const auto& entry = found->second;
                if (!entry.held) {
                    if (entry.job.expired() && !entry.scheduledRefresh) sceneRefresh.actors.erase(found);
                    sceneRefreshTracking.store(!sceneRefresh.actors.empty());
                    continue;
                }
                // Retain merged slots across a temporary 3D unload.
                if (IsInvalidActor(actor)) continue;
                if (resumed >= 2 || !entry.resumeAt || SceneRefreshQueue::Clock::now() < *entry.resumeAt) continue;
                needsScan = entry.needsScan;
            }
            std::function<void()> restoreLayer;
            bSlotbit slots = 0;
            if (needsScan && !actorRestores.contains(id) && Config::GetSingleton().GetRealtimeDetect()) {
                if (!IsActorInRange(actor)) {
                    // A full refresh will be queued when the actor returns to range.
                    slots = kAll;
                } else {
                    if (scanned) continue;
                    const auto changed = detector.ScanAfterScene(actor);
                    if (!changed) continue;
                    scanned = true;
                    if (*changed) slots = kAll;
                }
            }
            {
                std::lock_guard lock(updateSlotQueueLock);
                const auto found = sceneRefresh.actors.find(id);
                if (found == sceneRefresh.actors.end()) continue;
                slots |= found->second.slots;
                restoreLayer = std::move(found->second.restoreLayer);
                sceneRefresh.actors.erase(found);
                sceneRefreshTracking.store(!sceneRefresh.actors.empty());
                if (slots) {
                    if (!Config::GetSingleton().GetHeadEnable()) slots &= ~kHead;
                    if (slots) {
                        pendingBufferGroups.erase(id);
                        refreshTiming.erase(id);
                        updateSlotQueue[id] |= slots;
                    }
                }
            }
            if (slots) geometryRetry.Forget(id);
            // Recheck the session and actor under the normal frame callback budget.
            if (restoreLayer) RegisterDelayTask(std::move(restoreLayer));
            ++resumed;
        }
    }
    void TaskManager::QueueMenuApply(const RuntimeTuning& tuning, MenuApplyCompletion completion) {
        if (stoppingComputations.load() || pendingMenuApply) {
            completion(false, "已有配置正在应用，或游戏正在退出。");
            return;
        }
        RuntimeTuning normalized;
        std::string error;
        if (!NormalizeRuntimeTuning(tuning, normalized, error)) {
            completion(false, error);
            return;
        }
        pendingMenuApply = MenuApplyRequest{std::move(normalized), false, std::move(completion), std::chrono::steady_clock::now()};
        ActorVertexHasher::GetSingleton().PauseForMenuApply(true);
    }

    void TaskManager::FinishMenuApply(bool success, const std::string& status) {
        if (!pendingMenuApply) return;
        auto completion = std::move(pendingMenuApply->completion);
        pendingMenuApply.reset();
        ActorVertexHasher::GetSingleton().PauseForMenuApply(false);
        if (completion) completion(success, status);
    }

    void TaskManager::RefreshRegisteredActors(bool discoverLoaded) {
        std::vector<RE::FormID> actors;
        {
            std::shared_lock lock(isActiveActorsLock);
            actors.reserve(isActiveActors.size());
            for (const auto& [id, active] : isActiveActors) actors.push_back(id);
        }
        // This is an explicit menu-apply pass on the main thread, never a frame scan.
        // Include actors which were already loaded before a disabled category was enabled.
        if (discoverLoaded) {
            if (auto world = RE::TES::GetSingleton()) {
                world->ForEachReference([&actors](RE::TESObjectREFR* reference) {
                    if (auto actor = skyrim_cast<RE::Actor*>(reference); !IsInvalidActor(actor))
                        actors.push_back(actor->formID);
                    return RE::BSContainer::ForEachResult::kContinue;
                });
            }
            if (auto player = RE::PlayerCharacter::GetSingleton(); !IsInvalidActor(player))
                actors.push_back(player->formID);
            std::sort(actors.begin(), actors.end());
            actors.erase(std::unique(actors.begin(), actors.end()), actors.end());
        }
        std::map<RE::FormID, RestoreRequest> pending;
        for (auto id : actors) pending.insert_or_assign(id, RestoreRequest{});
        {
            std::lock_guard lock(updateSlotQueueLock);
            // Preserve requests that arrived before the actor registry was captured.
            for (const auto& [id, _] : updateSlotQueue) pending.try_emplace(id);
            for (const auto& [id, _] : deferredRefreshes.Waiting()) pending.try_emplace(id);
            updateSlotQueue.clear();
            deferredRefreshes.Clear();
            refreshTiming.clear();
            pendingBufferGroups.clear();
        }
        pending.merge(actorRestores);
        actorRestores.swap(pending);
        ActorVertexHasher::GetSingleton().ResetRegistrations();
        geometryRetry.Clear();
        inputRetries.clear();
    }

    void TaskManager::RunActorRestores() {
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        const auto session = PNS::SessionGeneration();
        const auto limit = std::min<std::size_t>(32, actorRestores.size());
        unsigned processed = 0;
        for (std::size_t i = 0; i < limit && !actorRestores.empty() && processed < 2; ++i) {
            if (i && Clock::now() - start >= std::chrono::milliseconds(2)) break;
            auto it = actorRestores.upper_bound(restoreCursor);
            if (it == actorRestores.end()) it = actorRestores.begin();
            const auto id = restoreCursor = it->first;
            if (it->second.due > start || GetIsUpdating(id)) continue;
            auto* actor = GetFormByID<RE::Actor*>(id);
            if (IsInvalidActor(actor)) {
                actorRestores.erase(it);
                continue;
            }
            if (DeferSceneRefresh(actor)) continue;
            ++processed;
            bool restored = false;
            try {
                const bool debugReady = Config::GetSingleton().GetDebugTexture() || PNS::RestoreDisabledDebugLayers(id);
                restored = debugReady && RemoveNormalMap(actor);
            }
            catch (const std::exception& error) {
                logger::warn("Normal map restore for {:x} failed: {}", id, error.what());
            }
            // Engine loads can reenter and change the session.
            if (session != PNS::SessionGeneration() || IsSaveLoading.load()) return;
            it = actorRestores.find(id);
            if (it == actorRestores.end()) continue;
            if (!restored) {
                if (++it->second.failures < 3) {
                    it->second.due = Clock::now() + std::chrono::milliseconds(500);
                    continue;
                }
                logger::error("Could not restore original normals for {:x} after 3 attempts", id);
                RE::SendHUDMessage::ShowHUDMessage("MDNM : Normal map restore failed. Check log.");
            }
            actorRestores.erase(it);
            if (auto* live = GetFormByID<RE::Actor*>(id); !IsInvalidActor(live))
                QUpdateNormalMap(live, BipedObjectSlot::kAll, false, true);
        }
    }

    void TaskManager::ProcessMenuApply() {
        if (!pendingMenuApply || menuApplyScheduled) return;
        if (std::chrono::steady_clock::now() - pendingMenuApply->queuedAt > std::chrono::seconds(30)) {
            FinishMenuApply(false, "等待当前法线任务结束超时；配置未应用，请稍后重试。");
            return;
        }
        auto& updater = ObjectNormalMapUpdater::GetSingleton();
        if (HasPendingUpdates() || ActorVertexHasher::GetSingleton().HasPendingDetection() ||
            updater.GetCount() > 0 || updater.HasPendingCleanup() ||
            NormalMapStore::GetSingleton().HasPendingDiskWrites()) return;

        // Frame dispatch holds the event registry's reader lock. Pool recreation
        // registers/unregisters listeners, so commit from a separate SKSE main task.
        const auto tasks = SKSE::GetTaskInterface();
        if (!tasks) { FinishMenuApply(false, "主线程任务接口不可用。"); return; }
        menuApplyScheduled = true;
        const auto alive = menuApplyAlive;
        try {
            tasks->AddTask([this, alive] { if (alive->load()) ExecuteMenuApply(); });
        } catch (const std::exception& e) {
            menuApplyScheduled = false;
            FinishMenuApply(false, e.what());
        }
    }

    void TaskManager::ExecuteMenuApply() {
        menuApplyScheduled = false;
        // An SKSE task may run after loading began, before the next frame callback.
        if (!pendingMenuApply || stoppingComputations.load() || IsInLoading.load() || IsSaveLoading.load()) return;
        if (std::chrono::steady_clock::now() - pendingMenuApply->queuedAt > std::chrono::seconds(30)) {
            FinishMenuApply(false, "主线程调度已超时，配置未应用，请重试。");
            return;
        }
        auto& updater = ObjectNormalMapUpdater::GetSingleton();
        if (HasPendingUpdates() || ActorVertexHasher::GetSingleton().HasPendingDetection() ||
            updater.GetCount() > 0 || updater.HasPendingCleanup() ||
            NormalMapStore::GetSingleton().HasPendingDiskWrites()) return;

        // A regenerate-only apply must see the normal GPU selection, even if
        // this is the first frame after the temporary loading override.
        if (!RestoreLoadingDevice()) return;
        const auto before = Config::GetSingleton().GetRuntimeTuning();
        const bool reload = pendingMenuApply->reloadFiles;
        auto desired = reload ? pendingMenuApply->tuning : *before;
        if (!reload) {
            for (const auto& setting : GetMenuSettingsCatalog())
                setting.assign(desired, setting.read(pendingMenuApply->tuning));
        }
        bool reconfigure = reload, regenerate = reload;
        std::size_t appliedCount = 0, restartCount = 0;
        for (const auto& setting : GetSettingsCatalog()) {
            if (setting.read(*before) == setting.read(desired)) continue;
            if (setting.policy == ApplyPolicy::Restart) ++restartCount;
            else {
                ++appliedCount;
                reconfigure |= setting.policy == ApplyPolicy::IdleReconfigure;
                regenerate |= setting.policy == ApplyPolicy::Regenerate;
            }
        }
        CopyRestartFields(*before, desired);
        std::string error;
        try {
            if (!Config::GetSingleton().ApplyRuntimeTuning(desired, error)) {
                FinishMenuApply(false, error);
                return;
            }
            spdlog::set_level(Config::GetSingleton().GetLogLevel());
            spdlog::flush_on(Config::GetSingleton().GetFlushLevel());
            if (reconfigure || regenerate) {
                // GeometryProcessing reads these derived thresholds directly.
                weldDistance = std::max(floatPrecision, Config::GetSingleton().GetWeldDistance());
                weldDistanceMult = 1.0f / weldDistance;
                boundaryWeldDistance = std::max(floatPrecision, Config::GetSingleton().GetBoundaryWeldDistance());
                boundaryWeldDistanceMult = 1.0f / boundaryWeldDistance;
                if (reconfigure) InitialSetting();
                if (!static_cast<MultipleConfig*>(&Config::GetSingleton())->LoadConditionFile())
                    throw std::runtime_error("无法读取条件文件");
                if (regenerate && !updater.Init()) {
                    throw std::runtime_error("无法重新建立法线生成资源");
                }
                if (reload) {
                    NormalMapStore::GetSingleton().Init();
                    RefreshSourceAssetVersions();
                }
                if (regenerate) RefreshRegisteredActors(
                    (!before->PlayerEnable && desired.PlayerEnable) || (!before->NPCEnable && desired.NPCEnable) ||
                    (!before->MaleEnable && desired.MaleEnable) || (!before->FemaleEnable && desired.FemaleEnable));
            }
            if (desired.HotKey1 != before->HotKey1 || desired.HotKey2 != before->HotKey2) {
                isPressedHotKey1 = false;
                isResetTasks = false;
            }
            if (desired.DiskCacheLimitMB != before->DiskCacheLimitMB)
                NormalMapStore::GetSingleton().CheckDiskCacheCapacity();
            auto status = "已应用 " + std::to_string(appliedCount) + " 项设置；此操作未写入 INI。";
            if (restartCount) status += "另有 " + std::to_string(restartCount) + " 项需保存到 INI 后重启游戏。";
            if (regenerate) status += " 已将 " + std::to_string(actorRestores.size()) + " 个角色加入分帧恢复队列。";
            FinishMenuApply(true, status);
        } catch (const std::exception& e) {
            std::string ignored;
            Config::GetSingleton().ApplyRuntimeTuning(*before, ignored);
            spdlog::set_level(Config::GetSingleton().GetLogLevel());
            spdlog::flush_on(Config::GetSingleton().GetFlushLevel());
            weldDistance = std::max(floatPrecision, Config::GetSingleton().GetWeldDistance());
            weldDistanceMult = 1.0f / weldDistance;
            boundaryWeldDistance = std::max(floatPrecision, Config::GetSingleton().GetBoundaryWeldDistance());
            boundaryWeldDistanceMult = 1.0f / boundaryWeldDistance;
            try {
                if (reconfigure) InitialSetting();
                if (reconfigure || regenerate) {
                    static_cast<MultipleConfig*>(&Config::GetSingleton())->LoadConditionFile();
                }
                if (regenerate && !updater.Init()) logger::error("Could not reinitialize GPU resources during rollback");
            } catch (...) { logger::error("Unable to restore all processing resources after failed settings apply"); }
            FinishMenuApply(false, std::string("应用失败，已恢复原配置：") + e.what());
        }
    }

    TaskManager::~TaskManager() {
        menuApplyAlive->store(false);
        WaitForComputations();
    }

    void TaskManager::PruneCompletedComputations() {
        std::erase_if(pendingComputations, [](auto& computation) {
            return !computation.valid() || computation.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        });
    }

    void TaskManager::WaitForComputations() {
        stoppingComputations.store(true);
        // Computations can wait for more GPU tasks after frame pumping has ended.
        if (gpuTask)
            gpuTask->BeginDrain();
        // Completion callbacks may retain busy tickets until a frame runs. Wait
        // only for computation futures, with all TaskManager members still alive.
        for (auto& computation : pendingComputations)
            if (computation.valid()) computation.wait();
        pendingComputations.clear();
    }

    void TaskManager::onEvent(const QuitGameEvent& e) {
        menuApplyAlive->store(false);
        if (pendingMenuApply) FinishMenuApply(false, "游戏正在退出，配置未应用。");
        WaitForComputations();
    }

	void TaskManager::Init()
	{
        if (auto* data = RE::TESDataHandler::GetSingleton())
            sexLabAnimatingFaction = data->LookupForm<RE::TESFaction>(0xE50F, "SexLab.esm");
		if (const auto Menu = RE::UI::GetSingleton(); Menu)
			Menu->AddEventSink<RE::MenuOpenCloseEvent>(this);
		if (const auto NiNodeEvent = SKSE::GetNiNodeUpdateEventSource(); NiNodeEvent)
			NiNodeEvent->AddEventSink<SKSE::NiNodeUpdateEvent>(this);
		if (const auto inputManager = RE::BSInputDeviceManager::GetSingleton(); inputManager)
			inputManager->AddEventSink<RE::InputEvent*>(this);
	}

	void TaskManager::onEvent(const FrameEvent& e)
	{
        if (stoppingComputations.load())
            return;
        PruneCompletedComputations();
        if (IsSaveLoading.load() || IsInLoading.load()) {
            geometryRetry.Clear();
            { std::lock_guard lock(updateSlotQueueLock); pendingBufferGroups.clear(); }
            return;
        }

		RunDelayTask();
        ProcessMenuApply();
		if (pendingMenuApply) return;
        if (!IsGamePaused.load() || IsRaceSexMenu.load()) RunSceneRefreshes();
        RunActorRestores();
		RunUpdateQueue();
		RunManageResource(false);
	}
    void TaskManager::ScheduleActorRefresh(RE::FormID id) {
        const auto session = PNS::SessionGeneration();
        if (IsSaveLoading.load()) return;
        const bool enabled = SceneRefreshEnabled();
        std::optional<std::uint64_t> token;
        if (enabled || sceneRefreshTracking.load()) {
            std::lock_guard lock(updateSlotQueueLock);
            if (session != PNS::SessionGeneration() || IsSaveLoading.load()) return;
            if (sceneRefresh.MergeHeld(id, kAll)) return;
            if (enabled) {
                token = sceneRefresh.Schedule(id);
                if (!token) return;
                sceneRefreshTracking.store(true);
            }
        }
        geometryRetry.Forget(id);
        auto refresh = [this, id, session, token] {
            if (session != PNS::SessionGeneration() || IsSaveLoading.load()) return;
            if (token) {
                std::lock_guard lock(updateSlotQueueLock);
                if (!sceneRefresh.ConsumeSchedule(id, *token)) return;
            }
            auto actor = GetFormByID<RE::Actor*>(id);
            if (!IsInvalidActor(actor) || (actor && DeferSceneRefresh(actor)))
                QUpdateNormalMap(actor, kAll);
        };
        try {
            delayTasks.Enqueue(Config::GetSingleton().GetUpdateDelayTick(), std::move(refresh),
                token ? std::nullopt : std::optional{id});
            // This callback refreshes all slots. Once safely enqueued, it owns
            // any older capture even during the equipment settling delay.
            std::lock_guard lock(updateSlotQueueLock);
            if (session == PNS::SessionGeneration()) {
                if (const auto timing = refreshTiming.find(id); timing != refreshTiming.end())
                    timing->second.Supersede(ActorRefresh::Clock::now());
            }
        } catch (...) {
            if (token) {
                std::lock_guard lock(updateSlotQueueLock);
                sceneRefresh.ConsumeSchedule(id, *token);
            }
            throw;
        }
    }
	void TaskManager::onEvent(const FacegenNiNodeEvent& e)
	{
		if (!e.facegenNiNode)
			return;
		RE::Actor* actor = skyrim_cast<RE::Actor*>(e.facegenNiNode->GetUserData());
		if (!actor)
			return;

		ScheduleActorRefresh(actor->formID);
	}
	void TaskManager::onEvent(const ActorChangeHeadPartEvent& e)
	{
		if (!e.actor)
			return;

		ScheduleActorRefresh(e.actor->formID);
	}
	void TaskManager::onEvent(const ArmorAttachEvent& e)
	{
		if (!e.actor)
			return;
		if (!e.hasAttached)
			return;

		ScheduleActorRefresh(e.actor->formID);
	}

    bool TaskManager::RestoreLoadingDevice() {
        if (isRevertDone) return true;
        if (!SetImmediately(false, HasPendingUpdates())) return false;
        isAfterLoading = false;
        isRevertDone = true;
        return true;
    }

	void TaskManager::RunUpdateQueue()
	{
		if (Config::GetSingleton().GetQueueTime())
			PerformanceLog(std::string("updateSlotQueue"), false, false);

        if (!isAfterLoading && !RestoreLoadingDevice()) return;

		auto camera = RE::PlayerCamera::GetSingleton();
		if (!camera)
			return;
		const auto cameraPosition = camera->GetRuntimeData2().pos;
        const auto tuning = Config::GetSingleton().GetRuntimeTuning();
        const float rangeSquared = tuning->updateDistance * tuning->updateDistance;

        // Persistent ordered registries allow bounded maintenance without copying the
        // entire population or reinserting busy/cooling requests on every frame.
        const auto distanceStart = GeometryRetry::Clock::now();
        std::size_t distanceCount;
        { std::shared_lock lock(isActiveActorsLock); distanceCount = std::min<std::size_t>(32, isActiveActors.size()); }
        for (std::size_t i = 0; i < distanceCount; ++i) {
            if (i && GeometryRetry::Clock::now() - distanceStart >= std::chrono::milliseconds(2)) break;
            RE::FormID id;
            bool wasActive;
            {
                std::unique_lock lock(isActiveActorsLock);
                if (isActiveActors.empty()) break;
                auto it = isActiveActors.upper_bound(lastDistanceActor);
                if (it == isActiveActors.end()) it = isActiveActors.begin();
                id = lastDistanceActor = it->first;
                wasActive = it->second;
            }
            auto actor = GetFormByID<RE::Actor*>(id);
            if (IsInvalidActor(actor)) {
                { std::unique_lock lock(isActiveActorsLock); isActiveActors.erase(id); }
                {
                    std::lock_guard lock(updateSlotQueueLock);
                    const auto deferred = deferredRefreshes.Take(id);
                    refreshTiming.erase(id);
                    if (deferred) updateSlotQueue[id] |= deferred;
                }
                PNS::ForgetInstalledLayer(id);
                inputRetries.erase(id);
                RemoveLastNormalMap(id);
                geometryRetry.Forget(id);
                continue;
            }
            const bool inRange = IsPlayer(id) || rangeSquared <= floatPrecision ||
                cameraPosition.GetSquaredDistance(actor->loadedData->data3D->world.translate) <= rangeSquared;
            if (inRange != wasActive) SetIsActiveActor(id, inRange);
            // Check independently of the old active bit: enabling VRAM saving must
            // also release maps of actors that were already outside the range.
            if (!inRange && tuning->UpdateDistanceVramSave && !actorRestores.contains(id) &&
                !GetIsUpdating(id) && (IsExistLastNormalMap(id) || PNS::HasInstalledLayer(id)) &&
                !DeferSceneRefresh(actor)) RemoveNormalMap(actor);
            if (inRange && !wasActive) QUpdateNormalMap(actor, kAll, false, true);
        }

        const auto scanStart = GeometryRetry::Clock::now();
        std::array<RE::FormID, 32> waitingActors{};
        std::size_t waitingCount = 0;
        {
            std::lock_guard lock(updateSlotQueueLock);
            const auto now = ActorRefresh::Clock::now();
            deferredRefreshes.Promote(updateSlotQueue, now);
            if (!deferredRefreshes.Waiting().empty() && ChecksSceneRefresh())
                waitingCount = deferredRefreshes.ObserveDue(waitingActors, now);
        }
        for (std::size_t i = 0; i < waitingCount; ++i) {
            if (auto* actor = GetFormByID<RE::Actor*>(waitingActors[i])) DeferSceneRefresh(actor);
        }
        unsigned scans = 0;
        // Alternate priority frames with an unconditional round-robin first turn.
        // Even a single slow player scan cannot starve the rest of the queue.
        std::size_t inspections = 0, inspectionLimit;
        { std::lock_guard lock(updateSlotQueueLock); inspectionLimit = std::min<std::size_t>(32, updateSlotQueue.size()); }
        const auto workers = inspectionLimit ? currentActorThreads.load() : nullptr;
        const auto capacity = workers ? workers->GetThreads() : 0;
        for (; inspections < inspectionLimit; ++inspections) {
            // Keep queued work as slot masks. Finished jobs retain actor ownership
            // through installation but release their compute capacity.
            if (scans >= 2 || (inspections && GeometryRetry::Clock::now() - scanStart >= std::chrono::milliseconds(2))) break;
            const bool available = actorWorkState->CanCapture(capacity);
            if (!available && !ChecksSceneRefresh()) break;
            const bool allowPriority = available && !inspections && prioritizeQueueNextFrame;
            if (available && !inspections) prioritizeQueueNextFrame = !prioritizeQueueNextFrame;
            RE::FormID id;
            {
                std::lock_guard lock(updateSlotQueueLock);
                if (updateSlotQueue.empty()) break;
                auto it = updateSlotQueue.end();
                if (allowPriority) {
                    if (auto player = RE::PlayerCharacter::GetSingleton()) it = updateSlotQueue.find(player->formID);
                    if (it == updateSlotQueue.end() && priorityQueuedActor) it = updateSlotQueue.find(*priorityQueuedActor);
                    priorityQueuedActor.reset();
                }
                if (it == updateSlotQueue.end()) {
                    // Watching for scene entry must not consume another actor's
                    // round-robin dispatch turn while all workers are occupied.
                    auto& cursor = available ? lastScanActor : lastWaitingActor;
                    it = updateSlotQueue.upper_bound(cursor);
                    if (it == updateSlotQueue.end()) it = updateSlotQueue.begin();
                    cursor = it->first;
                }
                id = it->first;
            }
            auto actor = GetFormByID<RE::Actor*>(id);
            if (actorRestores.contains(id) || (actor && DeferSceneRefresh(actor))) continue;
            if (IsInvalidActor(actor) || !IsActorEnabled(actor)) {
                geometryRetry.Forget(id);
                std::lock_guard lock(updateSlotQueueLock);
                updateSlotQueue.erase(id);
                refreshTiming.erase(id);
                pendingBufferGroups.erase(id);
                continue;
            }
            // Recheck actual distance at dispatch, rather than waiting for the
            // bounded distance sweep to reach a newly queued/moving actor.
            if (!available) continue;
            if (!IsActorInRange(actor) || GetIsUpdating(id)) continue;
            auto root = actor->loadedData->data3D.get();
            auto race = actor->GetRace();
            const auto retryState = geometryRetry.Check(id, reinterpret_cast<std::uintptr_t>(root), race ? race->formID : 0);
            if (retryState == GeometryRetry::State::CoolingDown) continue;
            const auto condition = ConditionManager::GetSingleton().GetCondition(actor);
            if (!condition.Enable) {
                std::lock_guard lock(updateSlotQueueLock);
                updateSlotQueue.erase(id);
                refreshTiming.erase(id);
                pendingBufferGroups.erase(id);
                continue;
            }
            bSlotbit slots;
            std::shared_ptr<ActorRefresh::Capture> capture;
            {
                std::lock_guard lock(updateSlotQueueLock);
                auto it = updateSlotQueue.find(id);
                if (it == updateSlotQueue.end()) continue;
                slots = it->second;
                auto& timing = refreshTiming[id];
                const auto now = ActorRefresh::Clock::now();
                if (!timing.Ready(now)) continue;
                capture = timing.Start(slots, now);
                updateSlotQueue.erase(it);
            }
            if (retryState == GeometryRetry::State::Blacklisted) {
                std::lock_guard lock(updateSlotQueueLock);
                pendingBufferGroups.erase(id);
                continue;
            }
            ++scans;
            auto geometries = GetAllGeometries(actor);
            if (geometries.empty()) {
                if (!geometryRetry.Failed(id, reinterpret_cast<std::uintptr_t>(root), race ? race->formID : 0)) {
                    std::lock_guard lock(updateSlotQueueLock);
                    deferredRefreshes.Retry(updateSlotQueue, id, slots);
                }
            } else {
                if (!QUpdateNormalMapImpl(actor, std::move(geometries), slots, condition, capture) && !stoppingComputations.load()) {
                    std::lock_guard lock(updateSlotQueueLock);
                    deferredRefreshes.Retry(updateSlotQueue, id, slots);
                }
            }
        }

        if (isAfterLoading) {
            isAfterLoading = false;
            RestoreLoadingDevice();
        }

		if (Config::GetSingleton().GetQueueTime() && inspections > 0)
            PerformanceLog(std::string("updateSlotQueue"), true, false, inspections);
	}

	void TaskManager::RunDelayTask()
	{
        if (runningCallbacks) return;
        delayTasks.TakeReady(deferredCallbacks);
        if (!deferredCallbacks.count) return;
        struct FinishFrame {
            FrameTaskQueue::ReadyBatch& batch;
            bool& running;
            std::size_t completed = 0;
            ~FinishFrame() { batch.DiscardFirst(completed); running = false; }
        } frame{ deferredCallbacks, runningCallbacks };
        runningCallbacks = true;
		if (Config::GetSingleton().GetQueueTime())
			PerformanceLog(std::string(__func__), false, false);
        // Completion callbacks can write live materials; never dispatch them via TBB.
        const auto callbackStart = GeometryRetry::Clock::now();
        while (frame.completed < deferredCallbacks.count) {
            if (frame.completed && GeometryRetry::Clock::now() - callbackStart >= std::chrono::milliseconds(2))
                break;
            try { deferredCallbacks.callbacks[frame.completed++](); }
            catch (const std::exception& e) { logger::error("Delayed task failed: {}", e.what()); }
            catch (...) { logger::error("Delayed task failed with unknown exception"); }
        }

		if (Config::GetSingleton().GetQueueTime())
			PerformanceLog(std::string(__func__), true, false, frame.completed);
	}
	void TaskManager::RegisterDelayTask(std::function<void()> func) 
	{
		delayTasks.Enqueue(0, std::move(func));
	}
	void TaskManager::RegisterDelayTask(std::int16_t delayTick, std::function<void()> func) 
	{
		delayTasks.Enqueue(delayTick, std::move(func));
	}

	void TaskManager::RunManageResource(bool isImminently)
	{
		static std::clock_t lastTickTime = currentTime;
		if (lastTickTime + 1000 > currentTime && !isImminently) //1sec
			return;
		lastTickTime = currentTime;
		ReleaseResourceOnUnloadActors();
	}

	TaskManager::GeometryList TaskManager::GetAllGeometries(RE::Actor* a_actor)
	{
        GeometryList geometries;
		if (IsInvalidActor(a_actor))
			return geometries;
		auto root = a_actor->loadedData->data3D.get();
		if (!root)
            return geometries;
		RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* geometry) -> RE::BSVisit::BSVisitControl {
			using Feature = RE::BSShaderMaterial::Feature;
			if (!geometry || geometry->name.empty())
				return RE::BSVisit::BSVisitControl::kContinue;
            auto effect = geometry->GetGeometryRuntimeData().shaderProperty.get();
			if (!effect)
				return RE::BSVisit::BSVisitControl::kContinue;
            if (IsOverlayGeometryName(lowLetter(geometry->name.c_str())))
                return RE::BSVisit::BSVisitControl::kContinue;
			auto lightingShader = netimmerse_cast<RE::BSLightingShaderProperty*>(effect);
			if (!lightingShader || !lightingShader->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals))
				return RE::BSVisit::BSVisitControl::kContinue;
            if (auto alphaProperty = geometry->GetGeometryRuntimeData().alphaProperty.get(); alphaProperty)
                return RE::BSVisit::BSVisitControl::kContinue;
            geometries.push_back(geometry);
			return RE::BSVisit::BSVisitControl::kContinue;
        });
		return geometries;
	}
    bool TaskManager::QUpdateNormalMap(RE::Actor* a_actor, bSlotbit bipedSlot, bool requireEnqueue, bool immediate)
    {
        const auto session = PNS::SessionGeneration();
        if (stoppingComputations.load() || IsSaveLoading.load())
            return false;
        if (!a_actor || bipedSlot == 0)
            return false;
        RE::FormID id = a_actor->formID;
        std::string actorName = a_actor->GetName();
        // Remember disabled actors as well, for subsequent category enable.
        SetIsActiveActor(id, IsActorInRange(a_actor));
        if (IsPlayer(id) && !Config::GetSingleton().GetPlayerEnable())
            return !requireEnqueue;
        if (!IsPlayer(id) && !Config::GetSingleton().GetNPCEnable())
            return !requireEnqueue;
        if (GetSex(a_actor) == RE::SEX::kMale && !Config::GetSingleton().GetMaleEnable())
            return !requireEnqueue;
        if (GetSex(a_actor) == RE::SEX::kFemale && !Config::GetSingleton().GetFemaleEnable())
            return !requireEnqueue;
        if (bipedSlot & BipedObjectSlot::kHead && !Config::GetSingleton().GetHeadEnable())
            bipedSlot &= ~BipedObjectSlot::kHead;
        if (!bipedSlot)
            return !requireEnqueue;
        bool reactivatedBuffers = false;
        {
            std::lock_guard lg(updateSlotQueueLock);
            if (session != PNS::SessionGeneration() || IsSaveLoading.load()) return false;
            if (sceneRefresh.MergeHeld(id, bipedSlot)) return true;
            reactivatedBuffers = pendingBufferGroups.erase(id) != 0;
            const auto now = ActorRefresh::Clock::now();
            auto& timing = refreshTiming[id];
            const auto slots = timing.Request(bipedSlot, now, immediate || isImmediately.load());
            deferredRefreshes.Queue(updateSlotQueue, id, slots, timing.Due(), now);
            priorityQueuedActor = id;
        }
        if (reactivatedBuffers) geometryRetry.Forget(id);
        logger::debug("{}::{:x}::{} : queue added 0x{:x}", __func__, id, actorName, bipedSlot);
        return true;
    }

	bool TaskManager::QUpdateNormalMapImpl(RE::Actor* a_actor, GeometryList a_srcGeometies, bSlotbit bipedSlot,
        const ConditionManager::Condition& condition, const std::shared_ptr<ActorRefresh::Capture>& capture)
	{
		if (stoppingComputations.load())
            return false;
		if (!a_actor || bipedSlot == 0)
			return false;
        if (!IsActorEnabled(a_actor)) return true;

        if (!condition.Enable)
            return true;

		if (a_srcGeometies.empty())
		{
			logger::error("{}::{:x}::{} : no valid geometry found", __func__, a_actor->formID, a_actor->GetName());
			return false;
		}

		logger::debug("{}::{:x}::{} : get geometry datas...", __func__, a_actor->formID, a_actor->GetName());
		RE::FormID id = a_actor->formID;
		std::string actorName = a_actor->GetName();
        const auto sourceRoot = a_actor->loadedData->data3D;
        const auto rootIdentity = reinterpret_cast<std::uintptr_t>(sourceRoot.get());
        const auto race = a_actor->GetRace();
        const auto raceID = race ? race->formID : 0;
        std::unordered_set<std::string> retryOnly;
        std::unordered_set<RE::BSGeometry*> previousReadyGeometries;
        std::unordered_set<std::string> previousReadyGroups;
        bool finalReconcile = false;
        {
            std::lock_guard lock(updateSlotQueueLock);
            const auto found = pendingBufferGroups.find(id);
            if (found != pendingBufferGroups.end()) {
                if (found->second.root == rootIdentity && found->second.race == raceID) {
                    retryOnly = found->second.names;
                    finalReconcile = found->second.finalReconcile;
                    previousReadyGeometries = found->second.readyGeometries;
                    previousReadyGroups = found->second.readyGroups;
                }
                else pendingBufferGroups.erase(found);
            }
        }
        std::unordered_set<std::string> unavailableGroups;
		const float detailStrength = Papyrus::ReadDetailStrength(id, condition.DetailStrength);
        const auto saveDetailTexturePath = GetDetailNormalMapPath(a_actor);
        const auto saveOverlayTexturePath = GetOverlayNormalMapPath(a_actor);
        const auto saveMaskTexturePath = GetMaskNormalMapPath(a_actor);
        auto gender = GetSex(a_actor);
		GeometryDataPtr newGeometryData = std::make_shared<GeometryData>();
		UpdateSet newUpdateSet;
        struct LayerPaths { std::string detail, overlay, mask; };
        std::unordered_map<std::string, LayerPaths> pathsBySource;
		for (auto* geo : a_srcGeometies)
        {
			using Feature = RE::BSShaderMaterial::Feature;
			if (!geo || geo->name.empty())
                continue;
			if (auto extraData = geo->GetExtraData<RE::NiIntegerExtraData>(NoDynamicNormalMapExtraDataName); extraData && extraData->value > 0)
				continue;
			if (!geo->GetGeometryRuntimeData().shaderProperty)
				continue;
            auto effect = geo->GetGeometryRuntimeData().shaderProperty.get();
			auto lightingShader = netimmerse_cast<RE::BSLightingShaderProperty*>(effect);
			if (!lightingShader || !lightingShader->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals))
				continue;
            if (auto alphaProperty = geo->GetGeometryRuntimeData().alphaProperty.get(); alphaProperty)
                continue;
			RE::BSLightingShaderMaterialBase* material = skyrim_cast<RE::BSLightingShaderMaterialBase*>(lightingShader->material);
			if (!material || !material->normalTexture || material->normalTexture->name.empty())
				continue;
			std::string texturePath = GetOriginalTexturePath(lowLetter(material->normalTexture->name.c_str()));
            if (PNS::ModuleEnabled() && PNS::OSkin::Active() && material->textureSet) {
                const auto* path = material->textureSet->GetTexturePath(RE::BSTextureSet::Texture::kNormal);
                if (path && *path && PNS::SkinPaths::Stale(texturePath, path))
                    texturePath = FixTexturePath(PNS::SkinPaths::Relative(path));
            }
			if (texturePath.empty() || !IsExistFile(texturePath, ExistType::textures))
			{
				if (material->textureSet)
				{
					texturePath = GetTexturePath(material->textureSet.get(), RE::BGSTextureSet::Textures::kNormal);
					if (texturePath.empty() || !IsExistFile(texturePath, ExistType::textures))
						continue;
				}
			}
			if (!geo->GetGeometryRuntimeData().skinInstance)
                continue;

			bSlot slot = nif::GetBipedSlot(geo, condition.DynamicTriShapeAsHead);
			if ((!condition.HeadEnable || !Config::GetSingleton().GetHeadEnable()) && slot == RE::BIPED_OBJECT::kHead)
				continue;

            const bool requested = (bipedSlot & (1u << slot)) != 0;
			if (!newGeometryData->CopyGeometryData(geo)) {
                if (requested && GeometryBuffersPending(geo))
                    unavailableGroups.insert(GetTextureName(a_actor, slot, texturePath));
                continue;
            }

			if (requested)
            {
                UpdateTextureSet newSet;
                newSet.slot = slot;
                newSet.geometryName = geo->name.c_str();
                newSet.textureName = GetTextureName(a_actor, slot, texturePath);
                newSet.srcTexturePath = texturePath;

                auto [paths, inserted] = pathsBySource.try_emplace(texturePath);
                if (inserted) {
                    paths->second.detail = saveDetailTexturePath.empty()
                        ? GetDetailNormalMapPath(texturePath, condition.ProxyDetailTextureFolder, condition.ProxyFirstScan) : saveDetailTexturePath;
                    paths->second.overlay = saveOverlayTexturePath.empty()
                        ? GetOverlayNormalMapPath(texturePath, condition.ProxyOverlayTextureFolder, condition.ProxyFirstScan) : saveOverlayTexturePath;
                    paths->second.mask = saveMaskTexturePath.empty()
                        ? GetMaskNormalMapPath(texturePath, condition.ProxyMaskTextureFolder, condition.ProxyFirstScan) : saveMaskTexturePath;
                }
                newSet.detailTexturePath = paths->second.detail;
                newSet.overlayTexturePath = paths->second.overlay;
                newSet.maskTexturePath = paths->second.mask;

				newSet.detailStrength = detailStrength;

                newUpdateSet.push_back(std::make_pair(geo, std::move(newSet)));
			}
        }

        const bool buffersPending = !unavailableGroups.empty();
        const bool retry = buffersPending || !retryOnly.empty();
        if (retry) {
            // No live writes during the bounded initial retries. A changed
            // geometry context refreshes ready groups once; otherwise retry only
            // the groups not yet acknowledged by the installation callback.
            const bool fastRetry = geometryRetry.Defer(id, rootIdentity, raceID);
            if (buffersPending && fastRetry) return false;
            // The captured batch also contains ready weld neighbors outside the requested slots.
            std::unordered_set<RE::BSGeometry*> readyGeometries;
            readyGeometries.reserve(newGeometryData->geometries.size());
            for (const auto& captured : newGeometryData->geometries)
                readyGeometries.insert(captured.geometry);
            std::unordered_set<std::string> readyGroups;
            for (const auto& entry : newUpdateSet)
                if (!unavailableGroups.contains(entry.second.textureName)) readyGroups.insert(entry.second.textureName);
            const bool contextChanged = readyGeometries != previousReadyGeometries || readyGroups != previousReadyGroups;
            std::erase_if(newUpdateSet, [&](const auto& entry) {
                return unavailableGroups.contains(entry.second.textureName) ||
                    (!contextChanged && (buffersPending || finalReconcile) &&
                        !retryOnly.empty() && !retryOnly.contains(entry.second.textureName));
            });
            // Submission is not completion: preserve ready groups too until
            // their entire requested membership is installed successfully.
            for (const auto& entry : newUpdateSet) unavailableGroups.insert(entry.second.textureName);
            if (unavailableGroups.empty()) {
                geometryRetry.Forget(id);
                std::lock_guard lock(updateSlotQueueLock);
                pendingBufferGroups.erase(id);
                return true;
            }
            std::lock_guard lock(updateSlotQueueLock);
            pendingBufferGroups.insert_or_assign(id, PendingBufferGroups{rootIdentity, raceID, std::move(unavailableGroups),
                ++nextBufferRetryEpoch, !buffersPending, std::move(readyGeometries), std::move(readyGroups)});
        } else {
            // No partial retry cycle exists: retain the ordinary request path.
            geometryRetry.Forget(id);
            std::lock_guard lock(updateSlotQueueLock);
            pendingBufferGroups.erase(id);
        }

        // Preflight is complete: side effects apply only to groups being submitted.
        for (auto it = newUpdateSet.begin(); it != newUpdateSet.end();) {
            auto* geo = it->first;
            const auto& newSet = it->second;
            const auto slot = newSet.slot;
            auto* shader = netimmerse_cast<RE::BSLightingShaderProperty*>(geo->GetGeometryRuntimeData().shaderProperty.get());
            auto* material = shader ? skyrim_cast<RE::BSLightingShaderMaterialBase*>(shader->material) : nullptr;
            if (!material) { it = newUpdateSet.erase(it); continue; }
            if (!Config::GetSingleton().GetRevertNormalMap()) {
                MaterialLock materialLock;
                if (IsExistLastNormalMap(id, newSet.slot, newSet.textureName) && !PNS::OwnsInstalledGeometry(id, geo)) {
                    if (PNS::ModuleEnabled()) {
                        material = PNS::PrivateNormalMaterial(id, geo);
                        if (!material) { it = newUpdateSet.erase(it); continue; }
                    }
                    if (Shader::TextureLoadManager::CreateSourceTexture(newSet.textureName, material->normalTexture) >= 0 &&
                        !Config::GetSingleton().GetDebugTexture()) PNS::RetireInstalledGeometry(id, geo);
                }
            }
            ActorVertexHasher::GetSingleton().Register(a_actor, geo);
            if (overrideInterfaceAPI->OverrideInterfaceload()) {
                if (Config::GetSingleton().GetRemoveSkinOverrides())
                    overrideInterfaceAPI->RemoveSkinOverride(a_actor, gender == RE::SEX::kFemale, false, 1u << slot,
                        OverrideInterfaceAPI::Key::ShaderTexture, RE::BGSTextureSet::Textures::kNormal);
                if (Config::GetSingleton().GetRemoveNodeOverrides())
                    overrideInterfaceAPI->RemoveNodeOverride(a_actor, gender == RE::SEX::kFemale, geo->name,
                        OverrideInterfaceAPI::Key::ShaderTexture, RE::BGSTextureSet::Textures::kNormal);
            }
            ++it;
        }
        QUpdateNormalMapImpl(a_actor->formID, actorName, newGeometryData, newUpdateSet, sourceRoot, bipedSlot, capture);
        return !retry;
	}
	void TaskManager::QUpdateNormalMapImpl(RE::FormID a_actorID, std::string a_actorName, GeometryDataPtr a_geoData,
        UpdateSet& a_updateSet, RE::NiPointer<RE::NiAVObject> sourceRoot, bSlotbit slots,
        const std::shared_ptr<ActorRefresh::Capture>& capture)
	{
        if (stoppingComputations.load() || !a_geoData || a_updateSet.empty() || GetIsUpdating(a_actorID))
			return;

        // Keep the busy state until the frame-thread completion is consumed.
        auto busyTicket = ActorWorkState::Claim(actorWorkState, a_actorID);
        const auto session = PNS::SessionGeneration();
        std::unordered_map<std::string, std::unordered_set<RE::BSGeometry*>> expectedBufferGroups;
        std::uint64_t expectedBufferEpoch = 0;
        std::shared_ptr<SceneRefreshQueue::Job> sceneJob;
        {
            std::lock_guard lock(updateSlotQueueLock);
            if (SceneRefreshEnabled()) {
                sceneJob = sceneRefresh.Track(a_actorID, slots);
                sceneRefreshTracking.store(true);
            }
            if (const auto pending = pendingBufferGroups.find(a_actorID); pending != pendingBufferGroups.end() &&
                pending->second.root == reinterpret_cast<std::uintptr_t>(sourceRoot.get())) {
                expectedBufferEpoch = pending->second.epoch;
                for (const auto& update : a_updateSet)
                    expectedBufferGroups[update.second.textureName].insert(update.first);
            }
        }
        auto func = [this, a_actorID, a_actorName, a_geoData, sourceRoot, session, slots, capture, sceneJob = std::move(sceneJob), expectedBufferEpoch, expectedBufferGroups = std::move(expectedBufferGroups), busyTicket = std::move(busyTicket), a_updateSet = std::move(a_updateSet)]() mutable {
          // A stored future retains its callable; the frame completion owns busy.
          auto activeTicket = std::move(busyTicket);
          auto job = std::move(sceneJob);
          try {
            const auto obsolete = [&] {
                return stoppingComputations.load() || session != PNS::SessionGeneration() ||
                    (job && job->superseded.load()) ||
                    capture->state.load() == ActorRefresh::Capture::State::Superseded;
            };
            if (obsolete()) return;
            if (Config::GetSingleton().GetFullUpdateTime())
                PerformanceLog(std::string("QUpdateNormalMapImpl") + "::" + SetHex(a_actorID, false), false, false);

            if (!ObjectNormalMapUpdater::GetSingleton().CreateGeometryResourceData(a_actorID, a_geoData))
            {
                logger::error("{:x}::{} : Failed to get geometry data", a_actorID, a_actorName);
                return;
            }

            std::unordered_set<std::string> incomplete;
            ObjectNormalMapUpdater::UpdateResult textures;
            if (obsolete()) return;
            if (Config::GetSingleton().GetGPUEnable()) {
                textures = ObjectNormalMapUpdater::GetSingleton().UpdateObjectNormalMapGPU(
                    a_actorID, a_geoData, a_updateSet, incomplete, [&] { return !obsolete() && capture->BeginGeneration(); });
                if (obsolete()) return;
            } else {
                if (!capture->BeginGeneration()) return;
                textures = ObjectNormalMapUpdater::GetSingleton().UpdateObjectNormalMap(a_actorID, a_geoData, a_updateSet, incomplete);
            }
            if (textures.empty() && incomplete.empty())
            {
                logger::error("{:x}::{} : Failed to update object normalmap", a_actorID, a_actorName);
                return;
            }

            auto failures = TextureInputRetries::FailedSlots(a_updateSet, textures, incomplete);
            actorWorkState->AwaitInstallation(a_actorID);
            RegisterDelayTask([this, a_actorID, a_actorName, sourceRoot, session, slots, job = std::move(job), expectedBufferEpoch, expectedBufferGroups = std::move(expectedBufferGroups), busyTicket = activeTicket, failures = std::move(failures), textures = std::move(textures)]() mutable {
                if (stoppingComputations.load() || session != PNS::SessionGeneration() || !PNS::SessionActive()) return;
                auto actor = GetFormByID<RE::Actor*>(a_actorID);
                if (IsInvalidActor(actor))
                {
                    logger::error("{:x}::{} : invalid reference", a_actorID, a_actorName);
                    return;
                }

                // A bounded distance sweep may not have visited this actor yet.
                // Never reattach an in-flight result after it left the VRAM range.
                if (!IsActorEnabled(actor)) return;
                if (DeferSceneRefresh(actor)) {
                    std::lock_guard lock(updateSlotQueueLock);
                    sceneRefresh.MergeHeld(a_actorID, slots);
                    return;
                }
                if (job && job->superseded.load()) return;
                if (Config::GetSingleton().GetUpdateDistanceVramSave() && !IsActorInRange(actor)) {
                    // Keep a dirty request even if the bounded sweep never observed
                    // this brief exit. Dispatch will wait until the actor is in range.
                    QUpdateNormalMap(actor, BipedObjectSlot::kAll);
                    return;
                }
                auto root = actor->loadedData->data3D.get();
                if (root != sourceRoot.get())
                {
                    // A load or 3D rebuild replaced the graph while work was in flight.
                    // Retain the current materials and request fresh data next frame.
                    geometryRetry.Forget(a_actorID);
                    QUpdateNormalMap(actor, BipedObjectSlot::kAll);
                    return;
                }
                // Equipment can replace a shape without replacing the actor's root.
                // Do not install a cached/baked old mesh via the slot/path fallback below.
                std::unordered_set<RE::BSGeometry*> liveShapes;
                RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* geometry) {
                    liveShapes.insert(geometry);
                    return RE::BSVisit::BSVisitControl::kContinue;
                });
                if (std::ranges::any_of(textures, [&](const auto& result) { return !liveShapes.contains(result.geometry); })) {
                    geometryRetry.Forget(a_actorID);
                    QUpdateNormalMap(actor, BipedObjectSlot::kAll);
                    return;
                }
                bSlotbit completed = 0;
                for (const auto& result : textures)
                    if (result.slot < 32) completed |= 1u << result.slot;
                inputRetries.Complete(a_actorID, reinterpret_cast<std::uintptr_t>(root), completed, std::move(failures),
                    [this, session](TextureInputRetries::Ticket ticket) {
                        RegisterDelayTask(ticket.delay, [this, session, ticket] {
                            if (session != PNS::SessionGeneration()) return;
                            auto* current = GetFormByID<RE::Actor*>(ticket.actor);
                            const auto identity = IsInvalidActor(current) ? 0 :
                                reinterpret_cast<std::uintptr_t>(current->loadedData->data3D.get());
                            if (inputRetries.Consume(ticket, identity) && identity)
                                QUpdateNormalMap(current, 1u << ticket.slot);
                        });
                    });
                if (textures.empty()) return;
                PNS::PruneInstalledLayers(a_actorID, liveShapes);
                // Preserve the first matching result when a geometry appears twice.
                using ResultIterator = decltype(textures.cbegin());
                using FallbackSlots = std::unordered_map<bSlot, std::vector<ResultIterator>>;
                struct ResultIndex {
                    std::unordered_map<RE::BSGeometry*, ResultIterator> byGeometry;
                    std::unordered_map<bSlot, ResultIterator> overlayBySlot;
                    std::unordered_map<std::string, FallbackSlots> fallbackByPath;
                };
                const auto acceptsOverlay = [](std::string_view name) {
                    return !name.contains("vagina") && !name.contains("anus") && !name.contains("canal");
                };
                const bool applyOverlay = Config::GetSingleton().GetApplyOverlay();
                const bool singleResult = textures.size() == 1;
                std::optional<ResultIndex> index;
                std::string singlePath, singleName;
                bool singleOverlay = false;
                if (singleResult) {
                    singlePath = lowLetter(textures.front().texturePath);
                    singleName = lowLetter(textures.front().geoName);
                    singleOverlay = applyOverlay && acceptsOverlay(singleName);
                } else {
                    index.emplace();
                    index->byGeometry.reserve(textures.size());
                    for (auto it = textures.cbegin(); it != textures.cend(); ++it) {
                        index->byGeometry.try_emplace(it->geometry, it);
                        if (applyOverlay && !index->overlayBySlot.contains(it->slot) && acceptsOverlay(lowLetter(it->geoName)))
                            index->overlayBySlot.emplace(it->slot, it);
                        if (!it->texturePath.empty())
                            index->fallbackByPath[lowLetter(it->texturePath)][it->slot].push_back(it);
                    }
                }
                // Only mesh snapshots need the renderer. Rasterize before taking the installation lock.
                std::unordered_map<std::string_view, PNS::BodyMask> bodyMasks;
                if (PNS::ModuleEnabled()) {
                    for (const auto& result : textures) {
                        if (result.slot != RE::BIPED_OBJECT::kBody || bodyMasks.contains(result.textureName)) continue;
                        std::vector<RE::BSGeometry*> shapes;
                        for (const auto& other : textures)
                            if (other.slot == result.slot && other.textureName == result.textureName)
                                shapes.push_back(other.geometry);
                        bodyMasks.emplace(result.textureName, PNS::PrepareBodyMask(actor, shapes));
                    }
                }
                // Serialize material installation and GPU composition with the renderer.
                MaterialLock materialLock;
                struct PreparedNormal {
                    RE::NiSourceTexturePtr texture;
                    RE::NiSourceTexturePtr restoreBase; // nonempty only for a composed pregnancy layer
                    RE::NiSourceTexturePtr debugDiffuse;
                };
                std::unordered_map<std::string, PreparedNormal> createdTextures;
                std::unordered_set<RE::BSGeometry*> installedBufferGeometries;
                RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* geo) -> RE::BSVisit::BSVisitControl {
                    using Feature = RE::BSShaderMaterial::Feature;
                    if (!geo || geo->name.empty())
                        return RE::BSVisit::BSVisitControl::kContinue;
                    if (auto extraData = geo->GetExtraData<RE::NiIntegerExtraData>(NoDynamicNormalMapExtraDataName); extraData && extraData->value == 2)
                        return RE::BSVisit::BSVisitControl::kContinue;

                    ResultIterator found = textures.end();
                    const auto lowerName = lowLetter(geo->name.c_str());
                    if (IsOverlayGeometryName(lowerName))
                    {
                        if (!applyOverlay)
                            return RE::BSVisit::BSVisitControl::kContinue;

                        bSlot slot = 0;
                        if (lowerName.contains("body"))
                            slot = RE::BIPED_OBJECT::kBody;
                        else if (lowerName.contains("hands"))
                            slot = RE::BIPED_OBJECT::kHands;
                        else if (lowerName.contains("feet"))
                            slot = RE::BIPED_OBJECT::kFeet;
                        else if (lowerName.contains("overlay") || lowerName.contains("face"))
                            slot = RE::BIPED_OBJECT::kHead;
                        else
                            return RE::BSVisit::BSVisitControl::kContinue;

                        if (singleResult) {
                            if (singleOverlay && textures.front().slot == slot) found = textures.cbegin();
                        } else if (auto it = index->overlayBySlot.find(slot); it != index->overlayBySlot.end())
                            found = it->second;
                    }
                    else
                    {
                        if (singleResult) {
                            if (textures.front().geometry == geo) found = textures.begin();
                        } else if (auto it = index->byGeometry.find(geo); it != index->byGeometry.end()) {
                            found = it->second;
                        }
                    }

                    auto effect = geo->GetGeometryRuntimeData().shaderProperty.get();
                    if (!effect)
                        return RE::BSVisit::BSVisitControl::kContinue;
                    auto lightingShader = netimmerse_cast<RE::BSLightingShaderProperty*>(effect);
                    if (!lightingShader || !lightingShader->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals))
                        return RE::BSVisit::BSVisitControl::kContinue;
                    RE::BSLightingShaderMaterialBase* material = skyrim_cast<RE::BSLightingShaderMaterialBase*>(lightingShader->material);
                    if (!material || !material->normalTexture)
                        return RE::BSVisit::BSVisitControl::kContinue;

                    if (found == textures.end())
                    {
                        auto& skinInstance = geo->GetGeometryRuntimeData().skinInstance;
                        if (!skinInstance)
                            return RE::BSVisit::BSVisitControl::kContinue;

                        auto dismember = netimmerse_cast<RE::BSDismemberSkinInstance*>(skinInstance.get());
                        if (dismember)
                        {
                            const auto texturePath = lowLetter(GetOriginalTexturePath(lowLetter(material->normalTexture->name.c_str())));
                            const FallbackSlots* fallbackSlots = nullptr;
                            if (singleResult) {
                                if (singlePath.empty() || texturePath != singlePath || (!lowerName.empty() && singleName == lowerName))
                                    return RE::BSVisit::BSVisitControl::kContinue;
                            } else {
                                const auto path = index->fallbackByPath.find(texturePath);
                                if (path == index->fallbackByPath.end()) return RE::BSVisit::BSVisitControl::kContinue;
                                fallbackSlots = &path->second;
                            }
                            const auto& partitions = dismember->GetRuntimeData();
                            for (int p = 0; p < partitions.numPartitions; ++p) {
                                const auto part = partitions.partitions[p].slot;
                                bSlot slot;
                                if (part >= 30 && part < RE::BIPED_OBJECT::kEditorTotal + 30)
                                    slot = part - 30;
                                else if (geo->AsDynamicTriShape())
                                    slot = RE::BIPED_OBJECT::kHead;
                                else if (part == 0)
                                    slot = RE::BIPED_OBJECT::kBody;
                                else continue;
                                if (singleResult) {
                                    if (textures.front().slot == slot) {
                                        found = textures.cbegin();
                                        break;
                                    }
                                    continue;
                                }
                                const auto candidates = fallbackSlots->find(slot);
                                if (candidates == fallbackSlots->end()) continue;
                                // Across partitions the earliest result in the original batch wins.
                                for (auto it : candidates->second) {
                                    if (it >= found) break;
                                    if (lowerName.empty() || lowLetter(it->geoName) != lowerName) {
                                        found = it;
                                        break;
                                    }
                                }
                            }
                        }
                        if (found == textures.end())
                            return RE::BSVisit::BSVisitControl::kContinue;
                    }
                    if (PNS::ModuleEnabled() && PNS::OSkin::Active() && material->textureSet) {
                        const auto* path = material->textureSet->GetTexturePath(RE::BSTextureSet::Texture::kNormal);
                        if (PNS::SkinPaths::Stale(found->texturePath, path ? path : ""))
                            return RE::BSVisit::BSVisitControl::kContinue;
                    }
                    if (!found->texture || !found->texture->normalmapTexture2D || !found->texture->normalmapShaderResourceView)
                        return RE::BSVisit::BSVisitControl::kContinue;

                    RE::NiSourceTexturePtr normalmap = nullptr;
                    RE::NiSourceTexturePtr restoreBase, debugDiffuse;
                    const bool debugOverride = Config::GetSingleton().GetDebugTexture();
                    if (auto texIt = createdTextures.find(found->textureName); texIt != createdTextures.end())
                    {
                        normalmap = texIt->second.texture;
                        restoreBase = texIt->second.restoreBase;
                        debugDiffuse = texIt->second.debugDiffuse;
                    }
                    else
                    {
                        // Never mutate the shared Mu cache wrapper with an actor-specific layer.
                        auto texture = found->texture->normalmapTexture2D;
                        auto view = found->texture->normalmapShaderResourceView;
                        auto baseTexture = texture;
                        auto baseView = view;
                        if (PNS::ModuleEnabled()) {
                            const bool dinoBody = found->slot == RE::BIPED_OBJECT::kBody && PNS::HasDinoBridge();
                            const bool oskinSource = PNS::OSkin::Active() && (found->slot == RE::BIPED_OBJECT::kBody ||
                                PNS::SkinPaths::IsPackPath(found->texturePath));
                            if ((dinoBody || oskinSource) && !PNS::ReadAssignedNormal(found->texturePath, texture, view))
                                return RE::BSVisit::BSVisitControl::kContinue;
                            baseTexture = texture;
                            baseView = view;
                            if (const auto mask = bodyMasks.find(found->textureName); mask != bodyMasks.end())
                                PNS::ComposeMuBody(actor, mask->second, texture, view, found->texturePath, dinoBody);
                        }
                        // The named Mu wrapper is mutable and shared by aliases/fast
                        // reattach. Keep it base-only; pregnancy outputs are private.
                        if (Shader::TextureLoadManager::GetSingleton().CreateNiTexture(found->textureName, baseTexture, baseView, normalmap) < 0 || !normalmap || !normalmap->rendererTexture || !normalmap->rendererTexture->texture || !normalmap->rendererTexture->resourceView)
                        {
                            logger::error("{:x}::{}::{} : Failed to create NiTexture", a_actorID, a_actorName, geo->name.c_str());
                            return RE::BSVisit::BSVisitControl::kContinue;
                        }
                        if (view.Get() != baseView.Get()) {
                            auto privateOutput = PNS::CreatePrivateNormalTexture(found->textureName, texture, view);
                            auto privateBase = PNS::CreatePrivateNormalTexture(found->textureName, baseTexture, baseView);
                            if (!privateOutput || !privateBase)
                                return RE::BSVisit::BSVisitControl::kContinue;
                            normalmap = std::move(privateOutput);
                            restoreBase = std::move(privateBase);
                        }
                        if (debugOverride) {
                            // A named Mu wrapper may be rebound or released by a later update.
                            // Use immutable resources for the independently owned debug channel.
                            debugDiffuse = restoreBase ? normalmap :
                                PNS::CreatePrivateNormalTexture(found->textureName, texture, view);
                            if (!debugDiffuse) return RE::BSVisit::BSVisitControl::kContinue;
                        }
                        createdTextures.emplace(found->textureName, PreparedNormal{normalmap, restoreBase, debugDiffuse});
                        if (Config::GetSingleton().GetLogLevel() <= spdlog::level::level_enum::debug)
                        {
                            TextureLog(found->texture->normalmapTexture2D.Get());
                            TextureLog(found->texture->normalmapShaderResourceView.Get());
                        }
                    }

                    if (PNS::ModuleEnabled() || debugOverride) {
                        // A shared skin material/property must not transmit this actor's layer.
                        material = PNS::PrivateNormalMaterial(a_actorID, geo);
                        if (!material) return RE::BSVisit::BSVisitControl::kContinue;
                    }
                    // All resources are ready. Retire the previous layer only now;
                    // this also recovers the original diffuse across repeated debug bakes.
                    PNS::RetireInstalledGeometry(a_actorID, geo);
                    auto originalDiffuse = material->diffuseTexture;
                    if (debugDiffuse)
                        material->diffuseTexture = debugDiffuse;
                    material->normalTexture = normalmap;
                    if (restoreBase || debugDiffuse)
                        PNS::RecordInstalledLayer(actor, geo, material, normalmap.get(), restoreBase.get(),
                            debugDiffuse.get(), originalDiffuse.get());
					ActorVertexHasher::GetSingleton().RegisterCheckTexture(actor, geo);
                    InsertLastNormalMap(a_actorID, found->slot, found->textureName);
                    if (!expectedBufferGroups.empty() && found->geometry == geo)
                        installedBufferGeometries.insert(geo);
                    logger::info("{:x}::{}::{} : update object normalmap done", a_actorID, a_actorName, geo->name.c_str());
                    return RE::BSVisit::BSVisitControl::kContinue;
                });
                // Only an installed complete group can leave the automatic
                // buffer retry set; missing GPU results and skipped materials retry.
                if (!expectedBufferGroups.empty()) {
                    std::lock_guard lock(updateSlotQueueLock);
                    const auto pending = pendingBufferGroups.find(a_actorID);
                    if (pending != pendingBufferGroups.end() &&
                        pending->second.epoch == expectedBufferEpoch &&
                        pending->second.root == reinterpret_cast<std::uintptr_t>(sourceRoot.get())) {
                        for (const auto& [name, members] : expectedBufferGroups)
                            if (std::ranges::all_of(members, [&](auto geometry) { return installedBufferGeometries.contains(geometry); }))
                                pending->second.names.erase(name);
                        if (pending->second.names.empty()) {
                            pendingBufferGroups.erase(pending);
                            updateSlotQueue.erase(a_actorID);
                            geometryRetry.Forget(a_actorID);
                        }
                    }
                }
            });

            if (Config::GetSingleton().GetFullUpdateTime())
                PerformanceLog(std::string("QUpdateNormalMapImpl") + "::" + SetHex(a_actorID, false), true, false);
          } catch (const std::exception& e) {
            logger::error("{:x} : normal-map task failed: {}", a_actorID, e.what());
          } catch (...) {
            logger::error("{:x} : normal-map task failed with unknown exception", a_actorID);
          }
        };
        if (isImmediately)
        {
            currentActorThreads.load()->submitAsync(std::move(func)).get();
        }
        else {
            // Allocate ownership before dispatch so an allocation failure cannot
            // leave an untracked computation referring to this TaskManager.
            pendingComputations.emplace_back();
            pendingComputations.back() = currentActorThreads.load()->submitAsync(std::move(func));
        }
	}

	std::string TaskManager::GetDetailNormalMapPath(std::string a_normalMapPath)
	{
		constexpr std::string_view prefix = "Textures\\";
		constexpr std::string_view msn_suffix = "_msn";
		constexpr std::string_view n_suffix = "_n";
		if (a_normalMapPath.empty())
			return "";
		if (!stringStartsWith(a_normalMapPath, prefix.data()))
			a_normalMapPath = prefix.data() + a_normalMapPath;
		std::filesystem::path file(a_normalMapPath);
		std::string filename = file.stem().string();
		if (stringEndsWith(filename, msn_suffix.data())) //_msn -> _n
		{
			filename = stringRemoveEnds(filename, msn_suffix.data());
			filename += n_suffix;
			std::string fullPath = (file.parent_path() / (filename + ".dds")).string();
			if (IsExistFile(fullPath, ExistType::textures))
				return fullPath;
		}
		else if (stringEndsWith(filename, n_suffix.data())) //_n
		{
			if (IsExistFile(a_normalMapPath, ExistType::textures))
				return a_normalMapPath;
		}
		return "";
	}
	std::string TaskManager::GetDetailNormalMapPath(std::string a_normalMapPath, const std::vector<std::string>& a_proxyFolder, bool a_proxyFirstScan)
	{
		std::string result;
		if (!a_proxyFirstScan)
		{
			result = GetDetailNormalMapPath(a_normalMapPath);
			if (!result.empty() || a_proxyFolder.empty())
				return result;
		}
		std::filesystem::path file(a_normalMapPath);
		std::string filename = file.stem().string();
		for (auto& folder : a_proxyFolder)
		{
			result = GetDetailNormalMapPath(folder + "\\" + filename + ".dds");
			if (!result.empty())
				return result;
		}
		if (a_proxyFirstScan)
		{
			result = GetDetailNormalMapPath(a_normalMapPath);
			if (!result.empty())
				return result;
		}
		return "";
	}
	std::string TaskManager::GetDetailNormalMapPath(RE::Actor* a_actor)
	{
		if (!a_actor)
			return "";
		return Papyrus::ReadNormalMap(a_actor->formID, Papyrus::normalmapTypes::detail);
	}

	std::string TaskManager::GetOverlayNormalMapPath(std::string a_normalMapPath)
	{
		constexpr std::string_view prefix = "Textures\\";
		constexpr std::string_view msn_suffix = "_msn";
		constexpr std::string_view n_suffix = "_n";
		constexpr std::string_view ov_suffix = "_ov";
		if (a_normalMapPath.empty())
			return "";
		if (!stringStartsWith(a_normalMapPath, prefix.data()))
			a_normalMapPath = prefix.data() + a_normalMapPath;
		std::filesystem::path file(a_normalMapPath);
		std::string filename = file.stem().string();

		if (stringEndsWith(filename, msn_suffix.data())) //_msn -> _n_ov
		{
			std::string filename_n_ov = stringRemoveEnds(filename, msn_suffix.data());
			filename_n_ov += n_suffix;
			filename_n_ov += ov_suffix;
			std::string fullPath = (file.parent_path() / (filename_n_ov + ".dds")).string();
			if (IsExistFile(fullPath, ExistType::textures))
				return fullPath;
		}
		if (stringEndsWith(filename, n_suffix.data())) //_n -> _n_ov
		{
			std::string filename_n_ov = filename + ov_suffix.data();
			std::string fullPath = (file.parent_path() / (filename_n_ov + ".dds")).string();
			if (IsExistFile(fullPath, ExistType::textures))
				return fullPath;
		}
		return "";
	}
	std::string TaskManager::GetOverlayNormalMapPath(std::string a_normalMapPath, const std::vector<std::string>& a_proxyFolder, bool a_proxyFirstScan)
	{
		std::string result;
		if (!a_proxyFirstScan)
		{
			result = GetOverlayNormalMapPath(a_normalMapPath);
			if (!result.empty() || a_proxyFolder.empty())
				return result;
		}
		std::filesystem::path file(a_normalMapPath);
		std::string filename = file.stem().string();
		for (auto& folder : a_proxyFolder)
		{
			result = GetOverlayNormalMapPath(folder + "\\" + filename + ".dds");
			if (!result.empty())
				return result;
		}
		if (a_proxyFirstScan)
		{
			result = GetOverlayNormalMapPath(a_normalMapPath);
			if (!result.empty())
				return result;
		}
		return "";
	}
	std::string TaskManager::GetOverlayNormalMapPath(RE::Actor* a_actor)
	{
		if (!a_actor)
			return "";
		return Papyrus::ReadNormalMap(a_actor->formID, Papyrus::normalmapTypes::overlay);
	}

	std::string TaskManager::GetMaskNormalMapPath(std::string a_normalMapPath)
	{
		constexpr std::string_view prefix = "Textures\\";
		constexpr std::string_view msn_suffix = "_msn";
		constexpr std::string_view n_suffix = "_n";
		constexpr std::string_view m_suffix = "_m";
		if (a_normalMapPath.empty())
			return "";
		if (!stringStartsWith(a_normalMapPath, prefix.data()))
			a_normalMapPath = prefix.data() + a_normalMapPath;
		std::filesystem::path file(a_normalMapPath);
		std::string filename = file.stem().string();

		if (stringEndsWith(filename, msn_suffix.data())) //_msn -> _n_m
		{
			std::string filename_n_m = stringRemoveEnds(filename, msn_suffix.data());
			filename_n_m += n_suffix;
			filename_n_m += m_suffix;
			std::string fullPath = (file.parent_path() / (filename_n_m + ".dds")).string();
			if (IsExistFile(fullPath, ExistType::textures))
				return fullPath;
		}
		if (stringEndsWith(filename, n_suffix.data())) //_n -> _n_m
		{
			std::string filename_n_m = filename + m_suffix.data();
			std::string fullPath = (file.parent_path() / (filename_n_m + ".dds")).string();
			if (IsExistFile(fullPath, ExistType::textures))
				return fullPath;
		}
		return "";
	}
	std::string TaskManager::GetMaskNormalMapPath(std::string a_normalMapPath, const std::vector<std::string>& a_proxyFolder, bool a_proxyFirstScan)
	{
		std::string result;
		if (!a_proxyFirstScan)
		{
			result = GetMaskNormalMapPath(a_normalMapPath);
			if (!result.empty() || a_proxyFolder.empty())
				return result;
		}
		std::filesystem::path file(a_normalMapPath);
		std::string filename = file.stem().string();
		for (auto& folder : a_proxyFolder)
		{
			result = GetMaskNormalMapPath(folder + "\\" + filename + ".dds");
			if (!result.empty())
				return result;
		}
		if (a_proxyFirstScan)
		{
			result = GetMaskNormalMapPath(a_normalMapPath);
			if (!result.empty())
				return result;
		}
		return "";
	}
	std::string TaskManager::GetMaskNormalMapPath(RE::Actor* a_actor)
	{
		if (!a_actor)
			return "";
		return Papyrus::ReadNormalMap(a_actor->formID, Papyrus::normalmapTypes::mask);
	}

	std::string TaskManager::FixTexturePath(std::string texturePath)
	{
		texturePath = FixPath(texturePath);
		texturePath = stringRemoveStarts(texturePath, "data\\");
		if (!stringStartsWith(texturePath, "textures\\"))
			texturePath = "textures\\" + texturePath;
		return texturePath;
	}

	std::string TaskManager::GetTextureName(RE::Actor* a_actor, bSlot a_bipedSlot, std::string a_texturePath)
	{ // ActorID + BipedSlot + TexturePath
		if (!a_actor || a_texturePath.empty())
			return "";
        a_texturePath = stringRemoveStarts(a_texturePath, "data\\");
        if (!stringStartsWith(a_texturePath, "textures\\"))
            a_texturePath = "textures\\" + a_texturePath;
		return MDNMPrefix + GetHexStr(a_actor->formID) + "::" + std::to_string(a_bipedSlot) + "::" + a_texturePath;
	}
	bool TaskManager::GetTextureInfo(std::string a_textureName, TextureInfo& a_textureInfo)
	{ // ActorID + BipedSlot + TexturePath
		if (a_textureName.empty() || !IsCreatedByMDNM(a_textureName))
			return false;
		a_textureName = stringRemoveStarts(a_textureName, MDNMPrefix);
		auto frag = split(a_textureName, "::");
		if (frag.size() < 3)
			return false;
		a_textureInfo.actorID = GetHex(frag[0]);
		a_textureInfo.bipedSlot = Config::GetUIntValue(frag[1]);
		a_textureInfo.texturePath = frag[2];
		return true;
	}
	std::string TaskManager::GetOriginalTexturePath(std::string a_textureName)
	{
		TextureInfo info;
		if (GetTextureInfo(a_textureName, info))
			return info.texturePath;
		return FixTexturePath(a_textureName);
	}

    bool TaskManager::RemoveNormalMap(RE::Actor* a_actor)
    {
        if (IsInvalidActor(a_actor)) return false;
        const RE::NiPointer<RE::Actor> actorLifetime{a_actor};
        const auto actorID = a_actor->formID;
        const auto session = PNS::SessionGeneration();
        if (!IsExistLastNormalMap(actorID) && !PNS::HasInstalledLayer(actorID)) return true;

        struct RestoreTarget {
            RE::NiPointer<RE::BSGeometry> geometry;
            RE::NiPointer<RE::BSLightingShaderProperty> shader;
            RE::BSTSmartPointer<RE::BSLightingShaderMaterialBase> material;
            RE::NiSourceTexturePtr normal;
            Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
            std::string path;
        };
        const auto root = a_actor->loadedData->data3D;
        const auto readPath = [](RE::BSLightingShaderMaterialBase* material) {
            return material->textureSet
                ? lowLetter(GetTexturePath(material->textureSet.get(), RE::BSTextureSet::Texture::kNormal))
                : std::string{};
        };
        const auto readView = [](RE::NiSourceTexture* normal) -> ID3D11ShaderResourceView* {
            return normal && normal->rendererTexture
                ? reinterpret_cast<ID3D11ShaderResourceView*>(normal->rendererTexture->resourceView) : nullptr;
        };
        const auto collectLive = [&] {
            std::unordered_set<RE::BSGeometry*> live;
            RE::BSVisit::TraverseScenegraphGeometries(root.get(), [&](RE::BSGeometry* geometry) {
                if (geometry) live.insert(geometry);
                return RE::BSVisit::BSVisitControl::kContinue;
            });
            return live;
        };

        bool restoredAll = true;
        std::vector<RestoreTarget> targets;
        {
            MaterialLock materialLock;
            const auto live = collectLive();
            PNS::PruneInstalledLayers(actorID, live);
            for (auto* geometry : live) {
                const bool ownedLayer = PNS::OwnsInstalledGeometry(actorID, geometry);
                if (!ownedLayer && PNS::RetireInstalledGeometry(actorID, geometry)) continue;
                auto* shader = netimmerse_cast<RE::BSLightingShaderProperty*>(
                    geometry->GetGeometryRuntimeData().shaderProperty.get());
                auto* material = shader ? skyrim_cast<RE::BSLightingShaderMaterialBase*>(shader->material) : nullptr;
                if (!material || !material->normalTexture ||
                    !shader->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals)) {
                    if (ownedLayer) restoredAll = false;
                    continue;
                }
                auto& normal = material->normalTexture;
                if (normal->name.empty() || !IsCreatedByMDNM(normal->name.c_str())) continue;
                if (!ownedLayer && !Shader::TextureLoadManager::GetSingleton().OwnsNamedTexture(normal.get())) continue;
                auto path = readPath(material);
                if (path.empty()) {
                    restoredAll = false;
                    continue;
                }
                targets.push_back({RE::NiPointer<RE::BSGeometry>{geometry},
                    RE::NiPointer<RE::BSLightingShaderProperty>{shader},
                    RE::BSTSmartPointer<RE::BSLightingShaderMaterialBase>{material},
                    normal, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>{readView(normal.get())},
                    std::move(path)});
            }
        }

        // Engine texture loading stays on the game thread, outside our renderer
        // lock, and each path is loaded only once per restore operation.
        std::unordered_map<std::string, RE::NiSourceTexturePtr> originals;
        for (const auto& target : targets) {
            auto [entry, inserted] = originals.try_emplace(target.path);
            if (inserted)
                Shader::TextureLoadManager::LoadTexture(target.path.c_str(), 1, entry->second, false);
        }

        {
            MaterialLock materialLock;
            if (IsInvalidActor(a_actor) || a_actor->loadedData->data3D.get() != root.get() ||
                PNS::SessionGeneration() != session || GetIsUpdating(actorID)) return false;
            const auto live = collectLive();
            PNS::PruneInstalledLayers(actorID, live);
            for (const auto& target : targets) {
                auto* geometry = target.geometry.get();
                if (!live.contains(geometry)) {
                    restoredAll = false;
                    continue;
                }
                auto* material = target.material.get();
                if (geometry->GetGeometryRuntimeData().shaderProperty.get() != target.shader.get() ||
                    target.shader->material != material ||
                    !target.shader->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals) ||
                    material->normalTexture.get() != target.normal.get() ||
                    readView(material->normalTexture.get()) != target.view.Get() ||
                    readPath(material) != target.path) {
                    restoredAll = false;
                    continue;
                }
                const auto& texture = originals.at(target.path);
                if (!texture) {
                    restoredAll = false;
                    continue;
                }
                material->normalTexture = texture;
                PNS::RetireInstalledGeometry(actorID, geometry);
            }
            if (restoredAll) {
                // Loading can reenter and install a result on a shape absent
                // from targets, or start a new generation. Recheck current users
                // of every cache entry we are about to release, under this same
                // renderer lock. Names alone do not establish texture ownership.
                if (GetIsUpdating(actorID)) return false;
                std::unordered_set<std::string> retiringNames;
                {
                    std::shared_lock lock(lastNormalMapLock);
                    if (const auto found = lastNormalMap.find(actorID); found != lastNormalMap.end())
                        for (const auto& entry : found->second) retiringNames.insert(entry->GetTextureName());
                }
                const auto referencesRetiringTexture = [&](const RE::NiSourceTexturePtr& texture) {
                    return texture && retiringNames.contains(texture->name.c_str()) &&
                        Shader::TextureLoadManager::GetSingleton().OwnsNamedTexture(texture.get());
                };
                const auto currentLive = collectLive();
                PNS::PruneInstalledLayers(actorID, currentLive);
                for (auto* geometry : currentLive) {
                    if (PNS::OwnsInstalledGeometry(actorID, geometry)) return false;
                    PNS::RetireInstalledGeometry(actorID, geometry);
                    auto* shader = netimmerse_cast<RE::BSLightingShaderProperty*>(
                        geometry->GetGeometryRuntimeData().shaderProperty.get());
                    auto* material = shader ? skyrim_cast<RE::BSLightingShaderMaterialBase*>(shader->material) : nullptr;
                    if (material && referencesRetiringTexture(material->normalTexture)) return false;
                }
                RemoveLastNormalMap(actorID);
            }
        }
        return restoredAll;
    }

	EventResult TaskManager::ProcessEvent(const SKSE::NiNodeUpdateEvent* evn, RE::BSTEventSource<SKSE::NiNodeUpdateEvent>*)
	{
		if (!evn || !evn->reference)
			return EventResult::kContinue;
		auto actor = skyrim_cast<RE::Actor*>(evn->reference);
		if (!actor)
			return EventResult::kContinue; 
        ScheduleActorRefresh(actor->formID);
		return EventResult::kContinue;
	}

	EventResult TaskManager::ProcessEvent(RE::InputEvent* const* evn, RE::BSTEventSource<RE::InputEvent*>*)
	{
		if (!evn || !*evn)
			return EventResult::kContinue;

		for (RE::InputEvent* input = *evn; input != nullptr; input = input->next)
		{
			if (input->eventType.all(RE::INPUT_EVENT_TYPE::kButton))
			{
				RE::ButtonEvent* button = input->AsButtonEvent();
				if (!button)
					continue;

				using namespace InputManager;
				std::uint32_t keyCode = 0;
				std::uint32_t keyMask = button->GetIDCode();
				if (button->device.all(RE::INPUT_DEVICE::kMouse))
					keyCode = InputMap::kMacro_MouseButtonOffset + keyMask;
				else if (REL::Module::IsVR() &&
						 button->device.underlying() >= INPUT_DEVICE_CROSS_VR::kVirtualKeyboard &&
						 button->device.underlying() <= INPUT_DEVICE_CROSS_VR::kDeviceType_WindowsMRSecondary) {
					keyCode = GetDeviceOffsetForDevice(button->device.underlying()) + keyMask;
				}
				else if (button->device.all(RE::INPUT_DEVICE::kGamepad))
					keyCode = InputMap::GamepadMaskToKeycode(keyMask);
				else
					keyCode = keyMask;

				if (!REL::Module::IsVR())
				{
					if (keyCode >= InputMap::kMaxMacros)
						continue;
				}
				else
				{
					if (keyCode >= InputMap::kMaxMacrosVR)
						continue;
				}

				if (Config::GetSingleton().GetHotKey1() != 0 && keyCode == Config::GetSingleton().GetHotKey1())
				{
					isPressedHotKey1 = button->IsPressed();
				}
				else if (Config::GetSingleton().GetHotKey2() != 0 && keyCode == Config::GetSingleton().GetHotKey2())
				{
                    if (button->IsUp())
                    {
                        isResetTasks = false;
                        if (button->HeldDuration() < 3.0f && (isPressedHotKey1 || Config::GetSingleton().GetHotKey1() == 0))
						{
							RE::Actor* target = nullptr;
							if (auto consoleRef = RE::Console::GetSelectedRef(); consoleRef && Config::GetSingleton().GetUseConsoleRef())
							{
								target = skyrim_cast<RE::Actor*>(consoleRef.get());
							}
							else if (auto crossHair = RE::CrosshairPickData::GetSingleton(); crossHair && crossHair->targetActor)
							{
#ifndef ENABLE_SKYRIM_VR
								target = skyrim_cast<RE::Actor*>(crossHair->targetActor.get().get());
#else
								for (std::uint32_t i = 0; i < RE::VRControls::VR_DEVICE::kTotal; i++)
								{
									target = skyrim_cast<RE::Actor*>(crossHair->targetActor[i].get().get());
									if (target)
										break;
								}
#endif
							}
							if (!target)
								target = RE::PlayerCharacter::GetSingleton();
							if (target) geometryRetry.Forget(target->formID);
                            QUpdateNormalMap(target, BipedObjectSlot::kAll, false, true);
							std::string notification = "MDNM : Re-update ";
							notification += target->GetName();
							notification += " " + GetHexStr(target->formID);
                            RE::SendHUDMessage::ShowHUDMessage(notification.c_str());
						}
					}
                    else if (button->HeldDuration() >= 3.0f) // forced reset
                    {
                        if (isResetTasks)
                            return EventResult::kContinue;
                        isResetTasks = true;
                        if (pendingMenuApply) return EventResult::kContinue;
                        RuntimeTuning desired;
                        std::string error;
                        const auto folder = std::filesystem::path(GetRuntimeSKSEDirectory());
                        if (!LoadRuntimeSettingsFiles(folder / "MuDynamicNormalMap.ini", folder / "MuDynamicNormalMap_User.ini",
                            *Config::GetSingleton().GetRuntimeTuning(), desired, error)) {
                            logger::error("Reload failed: {}", error);
                            RE::SendHUDMessage::ShowHUDMessage("MDNM : Reload failed; check configuration");
                            return EventResult::kContinue;
                        }
                        pendingMenuApply = MenuApplyRequest{std::move(desired), true,
                            [](bool success, const std::string& status) {
                                if (success) logger::info("Reload: {}", status);
                                else logger::error("Reload failed: {}", status);
                                RE::SendHUDMessage::ShowHUDMessage(success ? "MDNM : Reloaded, refresh queued" : "MDNM : Reload failed");
                            }, std::chrono::steady_clock::now()};
                        ActorVertexHasher::GetSingleton().PauseForMenuApply(true);
                    }
				}
				else if (keyCode == 29) //ctrl
				{
					if (button->IsDown())
					{
						isPressedExportHotkey1 = true;
					}
					else if (button->IsUp())
					{
						isPressedExportHotkey1 = false;
					}
				}
				else if (keyCode == 87) //F11
				{
                    if (button->IsUp() && isPressedExportHotkey1)
                    {
                        if (Config::GetSingleton().GetLogLevel() >= spdlog::level::level_enum::info)
                            continue;

                        logger::info("Print meshes...");

                        RE::Actor* target = nullptr;
                        if (auto consoleRef = RE::Console::GetSelectedRef(); consoleRef && Config::GetSingleton().GetUseConsoleRef())
                        {
                            target = skyrim_cast<RE::Actor*>(consoleRef.get());
                        }
                        if (auto crossHair = RE::CrosshairPickData::GetSingleton(); !target && crossHair && crossHair->targetActor)
                        {
#ifndef ENABLE_SKYRIM_VR
                            target = skyrim_cast<RE::Actor*>(crossHair->targetActor.get().get());
#else
                            for (std::uint32_t i = 0; i < RE::VRControls::VR_DEVICE::kTotal; i++)
                            {
                                target = skyrim_cast<RE::Actor*>(crossHair->targetActor[i].get().get());
                                if (target)
                                    break;
                            }
#endif
                        }
                        if (!target)
                            target = RE::PlayerCharacter::GetSingleton();

                        auto condition = ConditionManager::GetSingleton().GetCondition(target);
                        if (!condition.Enable)
                            continue;

                        auto gender = GetSex(target);
                        GeometryData geoData;
                        auto geometries = GetAllGeometries(target);
                        for (auto* geo : geometries)
                        {
                            using Feature = RE::BSShaderMaterial::Feature;
                            if (!geo || geo->name.empty())
                                continue;
                            if (auto extraData = geo->GetExtraData<RE::NiIntegerExtraData>(NoDynamicNormalMapExtraDataName); extraData && extraData->value > 0)
                                continue;
                            if (!geo->GetGeometryRuntimeData().shaderProperty)
                                continue;
                            auto effect = geo->GetGeometryRuntimeData().shaderProperty.get();
                            auto lightingShader = netimmerse_cast<RE::BSLightingShaderProperty*>(effect);
                            if (!lightingShader || !lightingShader->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals))
                                continue;
                            if (auto alphaProperty = geo->GetGeometryRuntimeData().alphaProperty.get(); alphaProperty)
                                continue;
                            RE::BSLightingShaderMaterialBase* material = skyrim_cast<RE::BSLightingShaderMaterialBase*>(lightingShader->material);
                            if (!material || !material->normalTexture || material->normalTexture->name.empty())
                                continue;
                            if (!geo->GetGeometryRuntimeData().skinInstance)
                                continue;
                            bSlot slot = nif::GetBipedSlot(geo, condition.DynamicTriShapeAsHead);
                            if ((!condition.HeadEnable || !Config::GetSingleton().GetHeadEnable()) && slot == RE::BIPED_OBJECT::kHead)
                                continue;
                            geoData.CopyGeometryData(geo);
                        }
                        geoData.GetGeometryData();

                        if (geoData.vertices.empty() 
							|| geoData.indices.empty() 
							|| geoData.vertices.size() != geoData.uvs.size() 
							|| geoData.geometries.empty())
                        {
                            logger::error("{} : Invalid parameters", __func__);
                            continue;
                        }
                        geoData.GeometryProcessing();
                        std::string filePath = GetRuntimeSKSEDirectory() + "MuDynamicNormalMap\\" + GetHexStr(target->formID) + ".glb";
                        if (geoData.PrintGeometry(filePath))
                        {
                            logger::info("Print mesh done : {}", filePath);
                            RE::SendHUDMessage::ShowHUDMessage("MDNM : Print mesh done");
                        }
						else
                        {
                            logger::info("Failed to print the mesh : {}", filePath);
                            RE::SendHUDMessage::ShowHUDMessage("MDNM : Failed to print the mesh ");
						}
                    }
				}
				else if (keyCode == 88) //F12
				{
                    if (button->IsUp() && isPressedExportHotkey1)
                    {
                        if (Config::GetSingleton().GetLogLevel() >= spdlog::level::level_enum::info)
                            continue;

                        logger::info("Print textures...");
                        RE::Actor* target = nullptr;
                        if (auto consoleRef = RE::Console::GetSelectedRef(); consoleRef && Config::GetSingleton().GetUseConsoleRef())
                        {
                            target = skyrim_cast<RE::Actor*>(consoleRef.get());
                        }
                        if (auto crossHair = RE::CrosshairPickData::GetSingleton(); !target && crossHair && crossHair->targetActor)
                        {
#ifndef ENABLE_SKYRIM_VR
                            target = skyrim_cast<RE::Actor*>(crossHair->targetActor.get().get());
#else
                            for (std::uint32_t i = 0; i < RE::VRControls::VR_DEVICE::kTotal; i++)
                            {
                                target = skyrim_cast<RE::Actor*>(crossHair->targetActor[i].get().get());
                                if (target)
                                    break;
                            }
#endif
                        }
                        if (!target)
                            target = RE::PlayerCharacter::GetSingleton();

						LastNormalMapSet a_set;
                        {
                            std::shared_lock sl(lastNormalMapLock);
                            if (auto found = lastNormalMap.find(target->formID); found != lastNormalMap.end())
                                a_set = found->second;
                        }
                        bool isPrinted = false;
                        for (const auto& pair : a_set)
                        {
                            const std::string textureName = pair->GetTextureName();
                            auto texture = Shader::TextureLoadManager::GetSingleton().GetNiTexture(textureName);
                            if (!texture)
                                continue;

                            TextureInfo info;
                            if (!GetTextureInfo(textureName, info))
                                continue;

                            auto texturePath = stringRemoveEnds(info.texturePath, ".dds");
                            texturePath = texturePath + "_" + SetHex(info.actorID, false) + "_" + std::to_string(info.bipedSlot) + ".dds";
                            ;

                            if (!stringStartsWith(texturePath, "Textures\\"))
                                texturePath = GetRuntimeTexturesDirectory() + texturePath;
                            else if (!stringStartsWith(texturePath, "Data\\"))
                                texturePath = GetRuntimeDataDirectory() + texturePath;

                            if (Shader::TextureLoadManager::GetSingleton().PrintTexture(texturePath, texture.Get()))
                            {
                                logger::info("Print texture done : {}", texturePath);
                                isPrinted = true;
                            }
                        }
                        if (isPrinted)
                            RE::SendHUDMessage::ShowHUDMessage("MDNM : Print texture done");
						else
                        {
                            logger::info("Failed to print texture");
                            RE::SendHUDMessage::ShowHUDMessage("MDNM : Failed to print texture");
						}
					}
				}
			}
		}
		return EventResult::kContinue;
	}

	EventResult TaskManager::ProcessEvent(const RE::MenuOpenCloseEvent* evn, RE::BSTEventSource<RE::MenuOpenCloseEvent>*)
	{
		if (!evn || !evn->menuName.c_str())
			return EventResult::kContinue;

		if (evn->opening)
		{
			if (IsSameString(evn->menuName.c_str(), "RaceSex Menu"))
			{
                logger::info("RaceSexMenu Open");
				IsRaceSexMenu.store(true);
			}
			else if (IsSameString(evn->menuName.c_str(), "Loading Menu"))
            {
                //logger::info("Loading Menu Open");
                IsInLoading.store(true);
                if (SetImmediately(true, HasPendingUpdates()))
                {
                    isAfterLoading = true;
                    isRevertDone = false;
                }
			}
		}
		else
		{
			if (IsSameString(evn->menuName.c_str(), "RaceSex Menu"))
            {
                logger::info("RaceSexMenu Close");
				IsRaceSexMenu.store(false);
            }
            else if (IsSameString(evn->menuName.c_str(), "Loading Menu"))
            {
                IsInLoading.store(false);
                //logger::info("Loading Menu Close");
            }
        }
        return EventResult::kContinue;
	}


	void TaskManager::ReleaseResourceOnUnloadActors()
	{
        {
            std::lock_guard lg(lastNormalMapLock);
            auto count = lastNormalMap.size();
            for (auto it = lastNormalMap.begin(); it != lastNormalMap.end();)
            {
                RE::Actor* actor = GetFormByID<RE::Actor*>(it->first);
                if (!IsInvalidActor(actor))
                {
                    it++;
                    continue;
                }
                if (GetIsUpdating(it->first))
                {
                    it++;
                    continue;
                }
                PNS::ForgetInstalledLayer(it->first);
                it = lastNormalMap.erase(it);
            }
            if (count != lastNormalMap.size())
                logger::debug("Current remain NiTexture {}", lastNormalMap.size());
        }
	}
}

unsigned PNS::MuUpdateDelayFrames() { return Mus::Config::GetSingleton().GetUpdateDelayTick(); }
bool PNS::QueueMuSlots(RE::Actor* actor, std::uint32_t slots) {
    if (!ModuleEnabled() || !SessionActive()) return false;
    return Mus::TaskManager::GetSingleton().QUpdateNormalMap(actor, slots, true);
}
bool PNS::QueueMuBody(RE::Actor* actor) { return QueueMuSlots(actor, 1u << RE::BIPED_OBJECT::kBody); }

bool PNS::DeferLayerRestore(RE::Actor* actor, std::function<void()> resume) {
    return Mus::TaskManager::GetSingleton().HoldLayerRestore(actor, std::move(resume));
}

bool PNS::QueueLayerRestore(std::function<void()> restore) {
    if (!ModuleEnabled() || !SessionActive() || !restore) return false;
    Mus::TaskManager::GetSingleton().RegisterDelayTask(std::move(restore));
    return true;
}

RE::NiSourceTexturePtr PNS::ResolveRestoredBase(RE::NiSourceTexture* savedBase) {
    if (!savedBase || savedBase->name.empty() || !savedBase->rendererTexture) return {};
    const auto name = savedBase->name.c_str();
    auto& textures = Mus::Shader::TextureLoadManager::GetSingleton();
    RE::NiSourceTexturePtr base;
    if (textures.CreateSourceTexture(name, base) < 0 || !base) return {};
    if (base->rendererTexture && base->rendererTexture->texture && base->rendererTexture->resourceView) return base;
    // An evicted base can be rebuilt from the saved resources. Use the named
    // base so Mu can still release it when the actor moves out of range.
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture =
        reinterpret_cast<ID3D11Texture2D*>(savedBase->rendererTexture->texture);
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view =
        reinterpret_cast<ID3D11ShaderResourceView*>(savedBase->rendererTexture->resourceView);
    if (textures.CreateNiTexture(name, texture, view, base) < 0) return {};
    return base;
}

RE::NiSourceTexturePtr PNS::CreatePrivateNormalTexture(const std::string& sourceName,
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture,
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view) {
    if (!texture || !view) return {};
    // CreateTexture allocates the engine object; CreateSourceTexture would also
    // register/reuse it in Mu's mutable name cache, which is deliberately bypassed.
    static std::uint64_t sequence = 0; // game thread only
    const auto allocationName = sourceName + "::PNSPrivate::" + std::to_string(++sequence);
    RE::NiSourceTexturePtr result{static_cast<RE::NiSourceTexture*>(
        Mus::Shader::TextureLoadManager::CreateTexture(allocationName.c_str()))};
    if (!result || result->rendererTexture) return {};
    auto renderer = std::make_unique<RE::BSGraphics::Texture>();
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    renderer->width = static_cast<std::uint16_t>(desc.Width);
    renderer->height = static_cast<std::uint16_t>(desc.Height);
    renderer->mips = static_cast<std::uint8_t>(desc.MipLevels);
    renderer->format = static_cast<std::uint8_t>(desc.Format);
    renderer->texture = reinterpret_cast<REX::W32::ID3D11Texture2D*>(texture.Detach());
    renderer->resourceView = reinterpret_cast<REX::W32::ID3D11ShaderResourceView*>(view.Detach());
    result->rendererTexture = renderer.release();
    // Preserve the canonical metadata consumed by Mu and Dino path parsers.
    Mus::nif::setBSFixedString(result->name, sourceName.c_str());
    return result;
}
