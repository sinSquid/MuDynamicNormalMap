#include "pch.h"
#include <chrono>
#include <set>
#include "Actor/ActorManager.h"
#include "Compat/BodyProviders.h"
#include "Compat/ProviderMorphs.h"
#include "Compat/OSkin.h"
#include "Core/SKEEInterface.h"
#include "Rendering/MuBridge.h"
#include "Lifecycle.h"

namespace PNS::BodyProviders {
    namespace {
        ProviderMorphs::Providers providers;
        std::unordered_map<RE::FormID, ProviderMorphs::Snapshot> snapshots;

        struct Pending {
            RE::ActorHandle handle;
            std::uint32_t slots;
            std::uint64_t due;
        };
        std::mutex pendingMutex;
        std::uint64_t frame = 0;
        std::unordered_map<RE::FormID, Pending> pending;
        std::set<std::pair<std::uint64_t, RE::FormID>> deadlines;

        struct Collector : IBodyMorphInterface::MorphValueVisitor {
            ProviderMorphs::Snapshot value;
            void Visit(RE::TESObjectREFR*, const char* slider, const char* key, float amount) override {
                value.Add(slider, key, amount, providers);
            }
        };
    }

    void Initialize() {
        OSkin::Initialize();
        if (auto* data = RE::TESDataHandler::GetSingleton()) {
            providers.obody = data->LookupModByName("OBody.esp") != nullptr;
            providers.abba = data->LookupModByName("ABBA.esp") != nullptr;
            providers.abm = data->LookupModByName("ArousedBodyMorphs.esp") != nullptr;
            providers.slif = providers.abba && data->LookupModByName("SexLab Inflation Framework.esp") != nullptr;
        }
        logger::info("Body compatibility: OBody={}, ABBA={}, Aroused BodyMorphs={}, ABBA/SLIF={}",
            providers.obody, providers.abba, providers.abm, providers.slif);
    }

    void Observe(RE::Actor* actor) {
        if (!ModuleEnabled() || !SessionActive()) return;
        OSkin::Observe(actor);
        if (!providers.Active() || !actor || !actor->Is3DLoaded()) return;
        auto* morphs = SKEEInterface::GetSingleton().GetBodyMorphInterface();
        if (!morphs) return;
        Collector collector;
        morphs->VisitMorphValues(actor, collector);
        const auto id = actor->GetFormID();
        auto it = snapshots.find(id);
        if (collector.value.Empty() && it == snapshots.end()) return;
        static const ProviderMorphs::Snapshot empty;
        const auto slots = collector.value.ChangedSlots(it == snapshots.end() ? empty : it->second);
        if (!slots) return;
        if (collector.value.Empty()) snapshots.erase(id);
        else snapshots.insert_or_assign(id, std::move(collector.value));
        Request(actor, slots);
    }

    void Request(RE::Actor* actor, std::uint32_t slots) {
        if (!ModuleEnabled() || !SessionActive() || !actor || !slots) return;
        std::lock_guard lock(pendingMutex);
        // Merge bursts without postponing an actor indefinitely during continuous updates.
        auto [it, added] = pending.try_emplace(actor->GetFormID(), Pending{
            actor->GetHandle(), slots, frame + std::max(1u, MuUpdateDelayFrames())});
        if (added) deadlines.emplace(it->second.due, it->first);
        else it->second.slots |= slots;
    }

    void Tick() {
        if (!ModuleEnabled() || !SessionActive()) return;
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        const auto session = SessionGeneration();
        for (unsigned i = 0; i < 16; ++i) {
            if (i && (Clock::now() - start >= std::chrono::milliseconds(2) ||
                      session != SessionGeneration() || !SessionActive())) break;
            Pending item;
            {
                std::lock_guard lock(pendingMutex);
                if (!i) ++frame;
                if (deadlines.empty() || deadlines.begin()->first > frame) break;
                auto found = pending.find(deadlines.begin()->second);
                deadlines.erase(deadlines.begin());
                item = found->second;
                pending.erase(found);
            }
            auto actor = item.handle.get();
            if (actor && actor->Is3DLoaded()) {
                ActorManager::GetSingleton().UpdatePregnancy(actor.get());
                QueueMuSlots(actor.get(), item.slots);
            }
        }
    }

    void Forget(RE::FormID actor) {
        OSkin::Forget(actor);
        snapshots.erase(actor);
        std::lock_guard lock(pendingMutex);
        if (auto it = pending.find(actor); it != pending.end()) {
            deadlines.erase({it->second.due, actor});
            pending.erase(it);
        }
    }
    void Clear() {
        OSkin::Clear();
        snapshots.clear();
        std::lock_guard lock(pendingMutex);
        pending.clear();
        deadlines.clear();
    }
}

