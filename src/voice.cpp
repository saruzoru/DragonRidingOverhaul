// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "voice.h"

#include <unordered_map>

namespace df::voice {
namespace {
constexpr RE::FormID kDialogueGeneric = 0x00013EB3;

RE::TESTopic* TopicFor(RE::DIALOGUE_DATA::Subtype a_subtype) {
    static std::unordered_map<int, RE::TESTopic*> cache;
    const int key = static_cast<int>(a_subtype);
    if (const auto it = cache.find(key); it != cache.end()) return it->second;
    RE::TESTopic* best = nullptr;
    RE::TESTopic* generic = nullptr;
    int candidates = 0;
    if (auto* dh = RE::TESDataHandler::GetSingleton()) {
        for (auto* t : dh->GetFormArray<RE::TESTopic>()) {
            if (!t || t->data.subtype.get() != a_subtype || t->numTopicInfos == 0) continue;
            ++candidates;
            if (t->ownerQuest && t->ownerQuest->GetFormID() == kDialogueGeneric && (!generic || t->numTopicInfos > generic->numTopicInfos)) generic = t;
            if (!best || t->numTopicInfos > best->numTopicInfos) best = t;
        }
    }
    if (generic) best = generic;
    cache[key] = best;
    spdlog::info("Voice: subtype {} -> {} topic(s); using {:08X} ({} responses, quest {})", key, candidates, best ? best->GetFormID() : 0,
                 best ? best->numTopicInfos : 0, best && best->ownerQuest ? best->ownerQuest->GetFormEditorID() : "-");
    return best;
}

}

bool Say(RE::Actor* a_speaker, RE::DIALOGUE_DATA::Subtype a_subtype, bool a_inPlayersHead) {
    auto* topic = TopicFor(a_subtype);
    if (!a_speaker || !topic) return false;
    auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
    if (!vm) return false;
    auto* policy = vm->GetObjectHandlePolicy();
    if (!policy) return false;
    const RE::VMHandle handle = policy->GetHandleForObject(a_speaker->GetFormType(), a_speaker);
    if (handle == policy->EmptyHandle()) return false;
    auto* args = RE::MakeFunctionArguments(static_cast<RE::TESTopic*>(topic), static_cast<RE::Actor*>(nullptr), static_cast<bool>(a_inPlayersHead));
    RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
    const bool ok = vm->DispatchMethodCall2(handle, "ObjectReference", "Say", args, cb);
    static int logged = 0;
    if (logged < 12) {
        ++logged;
        auto* npc = a_speaker->GetActorBase();
        auto* vt = npc ? npc->voiceType : nullptr;
        spdlog::info("Voice: {} Say(topic {:08X}{}) {} (voice type {:08X})", a_speaker->GetName(), topic->GetFormID(), a_inPlayersHead ? ", in the player's head" : "",
                     ok ? "sent" : "REFUSED", vt ? vt->GetFormID() : 0);
    }
    return ok;
}

bool PlayerSay(RE::DIALOGUE_DATA::Subtype a_subtype) {
    auto* pl = RE::PlayerCharacter::GetSingleton();
    if (!pl) return false;
    auto* npc = pl->GetActorBase();
    if (npc && !npc->voiceType) {
        auto* race = pl->GetRace();
        const int sex = npc->IsFemale() ? 1 : 0;
        if (race && race->defaultVoiceTypes[sex]) {
            npc->voiceType = race->defaultVoiceTypes[sex];
            spdlog::info("Voice: the player had no voice type - set to the race's default {:08X}", npc->voiceType->GetFormID());
        }
    }
    return Say(pl, a_subtype, true);
}

bool RemoveFromFaction(RE::Actor* a_actor, RE::TESFaction* a_faction) {
    if (!a_actor || !a_faction) return false;
    auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
    auto* policy = vm ? vm->GetObjectHandlePolicy() : nullptr;
    if (!policy) return false;
    const RE::VMHandle handle = policy->GetHandleForObject(a_actor->GetFormType(), a_actor);
    if (handle == policy->EmptyHandle()) return false;
    auto* args = RE::MakeFunctionArguments(static_cast<RE::TESFaction*>(a_faction));
    RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
    return vm->DispatchMethodCall2(handle, "Actor", "RemoveFromFaction", args, cb);
}

}
