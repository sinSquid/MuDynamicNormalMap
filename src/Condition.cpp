#include "Condition.h"
#include "ConditionSyntax.h"
#include <charconv>

namespace Mus {
	void ConditionManager::InitialConditionMap()
	{
		ConditionMap.clear();
		auto types = magic_enum::enum_entries<ConditionType>();
		for (auto& type : types)
		{
			ConditionMap.emplace(lowLetter(type.second.data()), type.first);
		}
	}

	bool ConditionManager::ConditionCheck(RE::Actor* a_actor, const Condition& condition)
	{
		if (!std::ranges::all_of(condition.AND, [&](auto& AND)
			{
				return std::ranges::any_of(AND, [&](auto& OR)
					{
						bool isTrue = OR.NOT ? !OR.conditionFunction->Condition(a_actor) : OR.conditionFunction->Condition(a_actor);
						if (Config::GetSingleton().GetLogLevel() <= spdlog::level::level_enum::debug)
							Logging(a_actor, OR, isTrue);
						return isTrue;
					}
				);
			}
		))
			return false;
		return true;
	}

	const ConditionManager::Condition ConditionManager::GetCondition(RE::Actor* a_actor)
	{
		std::shared_lock sl(ConditionListLock);
		for (auto& condition : ConditionList)
		{
			if (ConditionCheck(a_actor, condition))
			{
				return condition;
			}
		}
        Condition fallback;
        const auto tuning = Config::GetSingleton().GetRuntimeTuning();
        fallback.HeadEnable = tuning->HeadEnable;
        fallback.DetailStrength = tuning->DetailStrength;
		return fallback;
	}

    bool ConditionManager::ReplaceConditions(std::vector<Condition> conditions)
    {
        bool valid = true;
        for (auto& condition : conditions) {
            condition = ParseConditions(std::move(condition));
            if (std::ranges::any_of(condition.AND, [](const auto& group) { return group.empty(); }))
                valid = false;
        }
        std::ranges::sort(conditions, [](const Condition& a, const Condition& b) {
            return a.Priority != b.Priority ? a.Priority > b.Priority : a.fileName < b.fileName;
        });
        std::lock_guard lock(ConditionListLock);
        if (!valid && hasPublishedConditions) {
            logger::error("Invalid condition file; keeping previously loaded rules");
            return false;
        }
        // On first load, valid files can still operate. Malformed rules never match.
        ConditionList.swap(conditions);
        hasPublishedConditions = true;
        return valid;
    }

	ConditionManager::Condition ConditionManager::ParseConditions(Condition condition)
	{
		condition.AND.clear();
        const bool unconditional = TrimConditionToken(condition.originalCondition).empty();
		std::vector<std::string> splittedANDs = SplitTopLevelConditions(condition.originalCondition, "AND");

		bool firstAND = true;
		for (auto& strAnd : splittedANDs)
		{
			if (!firstAND)
				logger::debug("AND ...");
			firstAND = false;
			std::vector<std::string> splittedORs = SplitTopLevelConditions(strAnd, "OR");
			ConditionItemOr conditionOr;

			bool firstOR = true;
			for (auto& strOr : splittedORs)
			{
				ConditionItem Item;
				if (stringStartsWith(strOr, "NOT"))
				{
					Item.NOT = true;
					strOr.erase(0, 3);
					trim(strOr);
				}

				bool invalid = false;
				if ((!unconditional && strOr.empty()) || GetConditionType(strOr, Item) == ConditionType::Error)
					invalid = true;
				else
				{
					if (GetConditionFunction(Item))
					{
						conditionOr.emplace_back(Item);
						logger::debug("{}{}{} ...", firstOR ? "" : "OR ", Item.NOT ? "NOT " : "", magic_enum::enum_name(Item.type).data());
					}
					else
						invalid = true;
				}

				if (invalid)
				{
					logger::error("Found invalid condition! : {}{}{}", firstOR ? "" : "OR ", Item.NOT ? "NOT " : "", strOr);
					logger::error("Cause file : {}", condition.fileName);
                    // Invalid/missing OR operands cannot become None(true) or
                    // disappear from an otherwise valid expression.
                    condition.AND.clear();
                    condition.AND.emplace_back();
                    return condition;
				}
				firstOR = false;
			}
			condition.AND.emplace_back(conditionOr);
		}
		return condition;
	}

	const ConditionManager::ConditionType ConditionManager::GetConditionType(std::string line, ConditionItem& item)
	{
		std::string name, arguments;
        if (!ReadConditionCall(line, name, arguments)) {
            item.type = ConditionType::Error;
            return item.type;
        }
		if (name.empty())
		{
			item.type = ConditionType::None;
			return ConditionType::None;
		}
		std::string low = lowLetter(name);
		if (auto found = ConditionMap.find(low); found != ConditionMap.end())
			item.type = found->second;
		else
		{
			item.type = ConditionType::Error;
			return ConditionType::Error;
		}

        auto invalid = [&]() { return item.type = ConditionType::Error; };
        if (item.type == ConditionType::None || item.type == ConditionType::IsFemale || item.type == ConditionType::IsChild)
            return arguments.empty() ? item.type : invalid();
        if (arguments.empty()) return invalid();
        if (item.type == ConditionType::HasKeywordEditorID || item.type == ConditionType::HasHeadPartEditorID) {
            if (arguments.find('|') != std::string::npos) return invalid();
            item.arg = arguments;
            return item.type;
        }

        const auto fields = split(arguments, "|");
        const bool factionRank = item.type == ConditionType::IsFactionRankGreaterOrEqual ||
            item.type == ConditionType::IsFactionRankGreaterOrEquel;
        if (fields.empty() || fields.size() > (factionRank ? 3u : 2u) ||
            std::count(arguments.begin(), arguments.end(), '|') + 1 != fields.size() ||
            std::ranges::any_of(fields, [](const auto& field) { return field.empty(); })) return invalid();

        auto id = std::string_view(fields[fields.size() == 1 ? 0 : 1]);
        if (id.starts_with("0x") || id.starts_with("0X")) id.remove_prefix(2);
        const auto parsed = std::from_chars(id.data(), id.data() + id.size(), item.id, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != id.data() + id.size() || item.id == 0) return invalid();
        if (fields.size() >= 2) item.pluginName = fields[0];
        if (fields.size() == 3) {
            std::int32_t rank{};
            const auto& value = fields[2];
            const auto result = std::from_chars(value.data(), value.data() + value.size(), rank);
            if (result.ec != std::errc{} || result.ptr != value.data() + value.size() || rank < 0) return invalid();
            item.arg = value;
        }

		return item.type;
	}

	bool ConditionManager::GetConditionFunction(ConditionItem& item)
	{
		switch (item.type) {
		case ConditionType::HasKeyword:
			item.conditionFunction = std::make_shared<ConditionFragment::HasKeyword>();
			break;
		case ConditionType::HasKeywordEditorID:
			item.conditionFunction = std::make_shared<ConditionFragment::HasKeywordEditorID>();
			break;
		case ConditionType::IsActorBase:
			item.conditionFunction = std::make_shared<ConditionFragment::IsActorBase>();
			break;
		case ConditionType::IsActor:
			item.conditionFunction = std::make_shared<ConditionFragment::IsActor>();
			break;
		case ConditionType::IsRace:
			item.conditionFunction = std::make_shared<ConditionFragment::IsRace>();
			break;
		case ConditionType::IsInFaction:
			item.conditionFunction = std::make_shared<ConditionFragment::IsInFaction>();
			break;
		case ConditionType::IsFactionRankGreaterOrEquel:
		case ConditionType::IsFactionRankGreaterOrEqual:
			item.conditionFunction = std::make_shared<ConditionFragment::IsFactionRankGreaterOrEqual>();
			break;
		case ConditionType::HasHeadPart:
			item.conditionFunction = std::make_shared<ConditionFragment::HasHeadPart>();
			break;
		case ConditionType::HasHeadPartEditorID:
			item.conditionFunction = std::make_shared<ConditionFragment::HasHeadPartEditorID>();
			break;
		case ConditionType::IsFemale:
			item.conditionFunction = std::make_shared<ConditionFragment::IsFemale>();
			break;
		case ConditionType::IsChild:
			item.conditionFunction = std::make_shared<ConditionFragment::IsChild>();
			break;
		case ConditionType::None:
			item.conditionFunction = std::make_shared<ConditionFragment::NoneCondition>();
			break;
		}
		if (!item.conditionFunction)
			return false;
		item.conditionFunction->Initial(item);
		return true;
	}

	static RE::NiStream* NiStream_ctor(RE::NiStream* stream) {
		using func_t = decltype(&NiStream_ctor);
		REL::VariantID offset(68971, 70324, 0x00C9EC40);
		REL::Relocation<func_t> func{ offset };
		return func(stream);
	}
	static void NiStream_dtor(RE::NiStream* stream) {
		using func_t = decltype(&NiStream_dtor);
		REL::VariantID offset(68972, 70325, 0x00C9EEA0);
		REL::Relocation<func_t> func{ offset };
		return func(stream);
	}
	namespace ConditionFragment
	{
		void HasKeyword::Initial(ConditionManager::ConditionItem& item)
		{
			keyword = GetFormByID<RE::BGSKeyword*>(item.id, item.pluginName);
		}
		bool HasKeyword::Condition(RE::Actor* actor)
		{
			if (!actor || !keyword)
				return false;
			RE::TESRace* race = actor->GetRace();
			return (actor->HasKeyword(keyword) || (race ? race->HasKeyword(keyword) : false));
		}

		void HasKeywordEditorID::Initial(ConditionManager::ConditionItem& item)
		{
			keywordEditorID = item.arg;
		}
		bool HasKeywordEditorID::Condition(RE::Actor* actor)
		{
			if (!actor || keywordEditorID.empty())
				return false;
			RE::TESRace* race = actor->GetRace();
			return (actor->HasKeywordString(keywordEditorID.c_str()) || (race ? race->HasKeywordString(keywordEditorID.c_str()) : false));
		}

		void IsActorBase::Initial(ConditionManager::ConditionItem& item)
		{
			form = GetFormByID(item.id, item.pluginName);
		}
		bool IsActorBase::Condition(RE::Actor* actor)
		{
			if (!actor || !form)
				return false;
			RE::TESNPC* actorBase = actor->GetActorBase();
			return actorBase && actorBase->formID == form->formID;
		}

		void IsActor::Initial(ConditionManager::ConditionItem& item)
		{
			form = GetFormByID(item.id, item.pluginName);
		}
		bool IsActor::Condition(RE::Actor* actor)
		{
			if (!actor || !form)
				return false;
			return actor->formID == form->formID;
		}

		void IsRace::Initial(ConditionManager::ConditionItem& item)
		{
			form = GetFormByID(item.id, item.pluginName);
		}
		bool IsRace::Condition(RE::Actor* actor)
		{
			if (!actor || !form)
				return false;
			RE::TESRace* race = actor->GetRace();
			return race && race->formID == form->formID;
		}

		void IsInFaction::Initial(ConditionManager::ConditionItem& item)
		{
			form = GetFormByID(item.id, item.pluginName);
		}
		bool IsInFaction::Condition(RE::Actor* actor)
		{
			if (!actor || !form)
				return false;
			RE::TESFaction* faction = skyrim_cast<RE::TESFaction*>(form);
			if (!faction)
				return false;
			return actor->IsInFaction(faction);
		}

		void IsFactionRankGreaterOrEqual::Initial(ConditionManager::ConditionItem& item)
		{
			form = GetFormByID(item.id, item.pluginName);
			rank = item.arg.empty() ? 0 : GetUInt(item.arg);
		}
		bool IsFactionRankGreaterOrEqual::Condition(RE::Actor* actor)
		{
			if (!actor || !form)
				return false;
			RE::TESFaction* faction = skyrim_cast<RE::TESFaction*>(form);
			if (!faction)
				return false;
			return actor->IsInFaction(faction) && actor->GetFactionRank(faction, IsPlayer(actor->formID)) >= rank;
		}

		void HasHeadPart::Initial(ConditionManager::ConditionItem& item)
		{
			form = GetFormByID(item.id, item.pluginName);
		}
		bool HasHeadPart::Condition(RE::Actor* actor)
		{
			if (!actor || !form)
				return false;
			auto npc = actor->GetActorBase();
			if (!npc)
				return false;
			RE::BGSHeadPart** headParts = npc->HasOverlays() ? npc->GetBaseOverlays() : npc->headParts;
			std::uint32_t numHeadParts = npc->HasOverlays() ? npc->GetNumBaseOverlays() : npc->numHeadParts;
			for (std::uint32_t i = 0; i < numHeadParts; i++)
			{
				if (headParts[i] && headParts[i]->formID == form->formID)
					return true;
			}
			return false;
		}

		void HasHeadPartEditorID::Initial(ConditionManager::ConditionItem& item)
		{
			headPartEditorID = item.arg;
		}
		bool HasHeadPartEditorID::Condition(RE::Actor* actor)
		{
			if (!actor || headPartEditorID.empty())
				return false;
			auto npc = actor->GetActorBase();
			if (!npc)
				return false;
			RE::BGSHeadPart** headParts = npc->HasOverlays() ? npc->GetBaseOverlays() : npc->headParts;
			std::uint32_t numHeadParts = npc->HasOverlays() ? npc->GetNumBaseOverlays() : npc->numHeadParts;
			for (std::uint32_t i = 0; i < numHeadParts; i++)
			{
				if (headParts[i] && IsSameString(headParts[i]->GetFormEditorID(), headPartEditorID))
					return true;
			}
			return false;
		}

		void IsFemale::Initial(ConditionManager::ConditionItem& item)
		{
		}
		bool IsFemale::Condition(RE::Actor* actor)
		{
			if (!actor)
				return false;
			RE::TESNPC* actorBase = actor->GetActorBase();
			return actorBase && actorBase->GetSex() == RE::SEX::kFemale;
		}

		void IsChild::Initial(ConditionManager::ConditionItem& item)
		{
		}
		bool IsChild::Condition(RE::Actor* actor)
		{
			if (!actor)
				return false;
			return actor->IsChild();
		}

		void NoneCondition::Initial(ConditionManager::ConditionItem& item)
		{
		}
		bool NoneCondition::Condition(RE::Actor* actor)
		{
			return true;
		}
	}
}
