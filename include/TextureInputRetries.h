#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <map>
#include <string>
#include <vector>
#include <utility>

namespace Mus {
    // Main-thread retry tickets. Only completed slots may clear their own failures.
    class TextureInputRetries {
    public:
        using Failures = std::map<std::uint32_t, std::vector<std::string>>;
        // Papyrus can replace the auxiliary inputs without replacing a model or its base normal.
        template<class Input>
        static std::size_t AuxiliaryKey(const Input& input) {
            std::size_t key = 0;
            const auto mix = [&](const std::string& path) {
                key *= 1099511628211ull;
                if (!path.empty()) key ^= std::hash<std::string>{}(path);
            };
            mix(input.detailTexturePath);
            mix(input.overlayTexturePath);
            mix(input.maskTexturePath);
            return key;
        }

        // Only allocate the group counters on the error path. A missing output
        // must not leave a partial mesh group available for installation or caching.
        template<class Updates, class Results, class Missing, class Rejected>
        static void RejectPartialGroups(const Updates& updates, const Results& results,
                                        std::size_t generated, Missing& missing, Rejected& rejected) {
            if (generated == updates.size()) return;
            std::unordered_map<std::string, std::size_t> remaining;
            for (const auto& item : updates) ++remaining[item.second.textureName];
            for (const auto& result : results) {
                if (result.existResource) continue;
                auto& count = remaining.at(result.textureName);
                if (count) --count;
            }
            for (const auto& [name, count] : remaining)
                if (count) missing.insert(name);
            for (const auto& result : results)
                if (!result.existResource && remaining.at(result.textureName))
                    rejected.insert(result.geometry);
        }

        // Cache hits have already been removed from updates. Include them when
        // identifying a slot, so alternating failed members cannot reset its budget.
        template<class Updates, class Results, class Missing>
        static Failures FailedSlots(const Updates& updates, const Results& results, const Missing& missing) {
            Failures slots;
            if (missing.empty()) return slots;
            for (const auto& item : updates)
                if (missing.contains(item.second.textureName)) slots.try_emplace(item.second.slot);
            const auto add = [&](const auto* shape, const auto& input, std::size_t auxiliaryKey) {
                const auto found = slots.find(input.slot);
                if (found != slots.end())
                    found->second.push_back(input.textureName + "|" +
                        std::to_string(reinterpret_cast<std::uintptr_t>(shape)) + "|" + std::to_string(auxiliaryKey));
            };
            for (const auto& [shape, input] : updates) add(shape, input, AuxiliaryKey(input));
            for (const auto& result : results)
                if (result.existResource) add(result.geometry, result, result.auxiliaryKey);
            return slots;
        }

        struct Ticket {
            std::uint32_t actor, slot;
            std::uint64_t serial;
            std::int16_t delay;
        };

        template<class Schedule>
        void Complete(std::uint32_t actor, std::uintptr_t root, std::uint32_t completed,
                      Failures failures, Schedule schedule) {
            if (failures.empty() && !actors.contains(actor)) return;
            auto& slots = actors[actor];
            std::erase_if(slots, [&](const auto& item) {
                return item.second.root != root ||
                    ((completed & (1u << item.first)) && !failures.contains(item.first));
            });
            for (auto& [slot, paths] : failures) {
                if (slot >= 32) continue;
                std::sort(paths.begin(), paths.end());
                auto& state = slots[slot];
                if (state.paths != paths) state = State{root, std::move(paths)};
                if (state.serial || state.attempts >= 2) continue;
                const Ticket ticket{actor, slot, ++serial, static_cast<std::int16_t>(30 * (state.attempts + 1))};
                schedule(ticket);
                state.serial = ticket.serial;
            }
            if (slots.empty()) actors.erase(actor);
        }

        bool Consume(Ticket ticket, std::uintptr_t root) {
            const auto actor = actors.find(ticket.actor);
            if (actor == actors.end()) return false;
            const auto slot = actor->second.find(ticket.slot);
            if (slot == actor->second.end() || slot->second.serial != ticket.serial) return false;
            if (slot->second.root != root) {
                actor->second.erase(slot);
                if (actor->second.empty()) actors.erase(actor);
                return false;
            }
            slot->second.serial = 0;
            ++slot->second.attempts;
            return true;
        }

        void erase(std::uint32_t actor) { actors.erase(actor); }
        void clear() { actors.clear(); }

    private:
        struct State {
            std::uintptr_t root{};
            std::vector<std::string> paths;
            unsigned attempts{};
            std::uint64_t serial{};
        };
        std::map<std::uint32_t, std::map<std::uint32_t, State>> actors;
        std::uint64_t serial{};
    };
}
