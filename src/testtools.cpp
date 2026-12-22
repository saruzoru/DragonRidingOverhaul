// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "testtools.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <mutex>
#include <optional>
#include <vector>

#undef GetObject

namespace df {
std::optional<float> SpawnGroundZ(RE::Actor* a_near, const RE::NiPoint3& a_p);
}

namespace df::testtools {
namespace {
struct DragonTier {
    const char* name;
    const char* plugin;
    RE::FormID fire;
    RE::FormID frost;
};
constexpr DragonTier kTiers[] = {
    {"Dragon", "Skyrim.esm", 0x01CA03, 0x0F80FA},
    {"Blood Dragon", "Skyrim.esm", 0x0F80FD, 0x0F77F8},
    {"Elder Dragon", "Skyrim.esm", 0x0F811B, 0x0F811A},
    {"Ancient Dragon", "Skyrim.esm", 0x0F811C, 0x0F811E},
    {"Legendary Dragon (Dawnguard)", "Dawnguard.esm", 0x00C5F5, 0x00C5FD},
    {"Serpentine Dragon (Dragonborn)", "Dragonborn.esm", 0x03612E, 0x02C88A},
};

constexpr RE::FormID kTameQuest = 0x0179E2;
constexpr RE::FormID kTameWorldspaces = 0x0200E8;
constexpr RE::FormID kBendWillShout = 0x0179D8;
constexpr RE::FormID kBendWillWords[] = {0x0179D9, 0x0179DA, 0x0179DB};

constexpr const char* kTameScenes[] = {"DLC2TameDragonScene1", "DLC2TameDragonScene2", "DLC2TameDragonReleaseScene"};

constexpr float kSpawnDistance = 1400.0f;
constexpr auto kBusyTimeout = std::chrono::seconds(120);

std::mutex g_statusMutex;
std::string g_status;

std::vector<RE::FormID> g_spawned;

bool g_busy = false;
std::chrono::steady_clock::time_point g_busySince{};

void SetStatus(std::string s) {
    spdlog::info("Test: {}", s);
    std::lock_guard l(g_statusMutex);
    g_status = std::move(s);
}

void Finish(std::string s) {
    g_busy = false;
    SetStatus(std::move(s));
}

template <class T>
T* Lookup(RE::FormID a_local, const char* a_plugin) {
    auto* dh = RE::TESDataHandler::GetSingleton();
    return dh ? dh->LookupForm<T>(a_local, a_plugin) : nullptr;
}

bool IsTestDragonBase(const RE::TESForm* a_base) {
    if (!a_base) return false;
    for (const auto& t : kTiers)
        for (const RE::FormID id : {t.fire, t.frost})
            if (Lookup<RE::TESNPC>(id, t.plugin) == a_base) return true;
    return false;
}

RE::Actor* LiveTestDragon(RE::FormID a_id) {
    auto* a = RE::TESForm::LookupByID<RE::Actor>(a_id);
    if (!a || !a->IsDynamicForm() || !IsTestDragonBase(a->GetActorBase())) return nullptr;
    if (a->IsDead() || a->IsDisabled() || a->IsMarkedForDeletion() || a->IsDeleted()) return nullptr;
    return a;
}

bool IsOurs(const RE::Actor* a) {
    for (const RE::FormID id : g_spawned)
        if (a && a->GetFormID() == id) return true;
    return false;
}

class Then : public RE::BSScript::IStackCallbackFunctor {
public:
    explicit Then(std::function<void()> a_next) : m_next(std::move(a_next)) {}
    void operator()(RE::BSScript::Variable) override {
        if (!m_next) return;
        auto next = std::move(m_next);
        m_next = nullptr;
        if (auto* ti = SKSE::GetTaskInterface()) ti->AddTask(std::move(next));
    }
    void SetObject(const RE::BSTSmartPointer<RE::BSScript::Object>&) override {}

private:
    std::function<void()> m_next;
};

RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> After(std::function<void()> a_next) {
    return RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor>(new Then(std::move(a_next)));
}

using ObjPtr = RE::BSTSmartPointer<RE::BSScript::Object>;

RE::BSScript::Internal::VirtualMachine* VM() { return RE::BSScript::Internal::VirtualMachine::GetSingleton(); }

RE::VMHandle HandleOf(RE::TESForm* a_form) {
    auto* vm = VM();
    auto* policy = vm ? vm->GetObjectHandlePolicy() : nullptr;
    if (!policy || !a_form) return 0;
    const RE::VMHandle h = policy->GetHandleForObject(a_form->GetFormType(), a_form);
    return h == policy->EmptyHandle() ? 0 : h;
}

RE::TESQuest* TameQuest() { return Lookup<RE::TESQuest>(kTameQuest, "Dragonborn.esm"); }

ObjPtr TameScript() {
    ObjPtr out;
    const RE::VMHandle h = HandleOf(TameQuest());
    if (!h || !VM()->FindBoundObject(h, "DLC2TameDragonScript", out)) return {};
    return out;
}

ObjPtr ObjectProperty(const ObjPtr& a_script, const char* a_name) {
    if (!a_script) return {};
    auto* v = a_script->GetProperty(a_name);
    return v && v->IsObject() ? v->GetObject() : ObjPtr{};
}

RE::Actor* AliasActor(const char* a_aliasName) {
    auto* q = TameQuest();
    if (!q) return nullptr;
    for (auto* base : q->aliases) {
        if (!base || base->aliasName != a_aliasName) continue;
        if (auto* ra = skyrim_cast<RE::BGSRefAlias*>(base)) return ra->GetActorReference();
    }
    return nullptr;
}

void CallThen(const ObjPtr& a_obj, const char* a_fn, std::function<void()> a_next) {
    if (!a_obj) {
        spdlog::warn("Test: no script object for {}()", a_fn);
        a_next();
        return;
    }
    ObjPtr obj = a_obj;
    auto cb = After(a_next);
    if (!VM()->DispatchMethodCall(obj, a_fn, RE::MakeFunctionArguments(), cb)) {
        spdlog::warn("Test: {}() refused", a_fn);
        a_next();
    }
}

void GroundDragon(RE::Actor* a_dragon) {
    if (!a_dragon) return;
    a_dragon->AsActorState()->actorState2.allowFlying = 0;
    a_dragon->AsActorState()->actorState1.flyState = RE::FLY_STATE::kNone;
    a_dragon->StopCombat();
    a_dragon->EvaluatePackage(true, false);
}

void Tame(RE::FormID a_dragon, std::string a_name) {
    auto* dragon = LiveTestDragon(a_dragon);
    if (!dragon) return Finish(a_name + " is gone before it could be tamed.");
    auto script = TameScript();
    if (!script) return Finish("Could not reach the Tame Dragon quest (Dragonborn.esm) - " + a_name + " is NOT tamed.");
    GroundDragon(dragon);
    auto done = After([a_dragon, a_name]() {
        auto* d = LiveTestDragon(a_dragon);
        if (d && AliasActor("Dragon") == d) {
            GroundDragon(d);
            Finish(a_name + " is tamed: walk up to it and activate it to ride.");
        } else {
            Finish("The game did not take " + a_name + " as your tamed dragon - it is NOT tamed (see the log).");
        }
    });
    if (!VM()->DispatchMethodCall(script, "TameDragon", RE::MakeFunctionArguments(static_cast<RE::Actor*>(dragon)), done))
        Finish("TameDragon was refused - " + a_name + " is NOT tamed.");
}

void RemoveOldDragons(const std::vector<RE::FormID>& a_old) {
    RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> none;
    for (const RE::FormID id : a_old) {
        auto* old = LiveTestDragon(id);
        if (!old) continue;
        const RE::VMHandle h = HandleOf(old);
        auto gone = After([id]() {
            if (auto* o = LiveTestDragon(id); o && !o->IsBeingRidden()) {
                o->Disable();
                o->SetDelete(true);
            }
        });
        if (!h || !VM()->DispatchMethodCall2(h, "Actor", "SetPlayerTeammate", RE::MakeFunctionArguments(false, false), gone)) {
            old->Disable();
            old->SetDelete(true);
        }
    }
}

void ResetQuestThenTame(std::vector<RE::FormID> a_old, RE::FormID a_new, std::string a_name) {
    auto script = TameScript();
    if (!script) return Finish("Could not reach the Tame Dragon quest (Dragonborn.esm) - " + a_name + " is NOT tamed.");
    RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> none;
    for (const char* scene : kTameScenes) {
        auto s = ObjectProperty(script, scene);
        if (s) VM()->DispatchMethodCall(s, "Stop", RE::MakeFunctionArguments(), none);
    }
    std::function<void()> rest = [a_old, a_new, a_name]() {
        auto sc = TameScript();
        CallThen(sc, "UnregisterForUpdateGameTime", [sc, a_old, a_new, a_name]() {
            CallThen(ObjectProperty(sc, "dragonAlias"), "Clear", [sc, a_old, a_new, a_name]() {
                CallThen(ObjectProperty(sc, "dragonReleasedAlias"), "Clear", [a_old, a_new, a_name]() {
                    RemoveOldDragons(a_old);
                    Tame(a_new, a_name);
                });
            });
        });
    };
    auto afterWait = After(rest);
    if (!VM()->DispatchStaticCall("Utility", "Wait", RE::MakeFunctionArguments(0.5f), afterWait)) {
        spdlog::warn("Test: Utility.Wait refused - going on without the pause");
        if (auto* ti = SKSE::GetTaskInterface()) ti->AddTask(rest);
    }
}

void SpawnDragon(Breath a_breath, int a_tier) {
    auto* pl = RE::PlayerCharacter::GetSingleton();
    if (!pl || !pl->Is3DLoaded()) return SetStatus("Load a game first.");
    if (g_busy && std::chrono::steady_clock::now() - g_busySince < kBusyTimeout)
        return SetStatus("Still taming the last dragon - close the menu and wait a moment.");
    if (a_tier < 0 || a_tier >= static_cast<int>(std::size(kTiers))) a_tier = 0;
    const DragonTier& t = kTiers[a_tier];
    const char* breath = a_breath == Breath::kFire ? "fire" : "frost";
    const std::string name = std::string(t.name) + " (" + breath + ")";

    if (pl->IsOnMount()) return SetStatus("Get off your mount first.");
    auto* cell = pl->GetParentCell();
    if (!cell || cell->IsInteriorCell()) return SetStatus("Dragons can only be spawned outdoors.");
    auto* ws = pl->GetWorldspace();
    auto* allowed = Lookup<RE::BGSListForm>(kTameWorldspaces, "Dragonborn.esm");
    if (!ws || (allowed && !allowed->HasForm(ws)))
        return SetStatus("Bend Will cannot tame a dragon in this worldspace (the game allows Skyrim and Solstheim).");
    auto* npc = Lookup<RE::TESNPC>(a_breath == Breath::kFire ? t.fire : t.frost, t.plugin);
    if (!npc) return SetStatus(std::string("Not found: ") + name + " in " + t.plugin + ".");

    std::vector<RE::FormID> old;
    for (const RE::FormID id : g_spawned)
        if (LiveTestDragon(id)) old.push_back(id);
    for (const char* alias : {"Dragon", "DragonReleased"}) {
        auto* a = AliasActor(alias);
        if (!a || a->IsDead() || a->IsDisabled()) continue;
        if (a->IsBeingRidden()) return SetStatus("Get off your dragon first.");

        if (LiveTestDragon(a->GetFormID())) {
            if (!IsOurs(a)) old.push_back(a->GetFormID());
            continue;
        }
        return SetStatus(std::string("A dragon you tamed with Bend Will is still ") +
                         (std::string_view(alias) == "Dragon" ? "with you - spawning would strand it. Ride it away or wait until it leaves."
                                                              : "flying off - try again once it has gone."));
    }

    const float yaw = pl->GetAngleZ();
    std::optional<RE::NiPoint3> spot;
    float faceYaw = 0.0f;
    for (const float turn : {0.0f, 0.5f * RE::NI_PI, -0.5f * RE::NI_PI, RE::NI_PI}) {
        const float a = yaw + turn;
        RE::NiPoint3 p = pl->GetPosition() + RE::NiPoint3{std::sin(a), std::cos(a), 0.0f} * kSpawnDistance;
        if (const auto z = SpawnGroundZ(pl, p)) {
            p.z = *z + 20.0f;
            spot = p;
            faceYaw = a + RE::NI_PI;
            break;
        }
    }
    if (!spot) return SetStatus("No dry ground around you for a dragon - move away from water and cliffs.");

    auto ref = pl->PlaceObjectAtMe(npc, false);
    auto* dragon = ref ? ref->As<RE::Actor>() : nullptr;
    if (!dragon) return SetStatus("The game refused to place " + name + ".");
    dragon->data.angle = {0.0f, 0.0f, faceYaw};
    dragon->SetPosition(*spot, true);
    GroundDragon(dragon);

    const RE::FormID id = dragon->GetFormID();
    g_spawned = old;
    g_spawned.push_back(id);
    g_busy = true;
    g_busySince = std::chrono::steady_clock::now();
    SetStatus(name + " spawned - it is tamed as soon as the game runs again (close the menu).");
    ResetQuestThenTame(std::move(old), id, name);
}

void LearnBendWill() {
    auto* pl = RE::PlayerCharacter::GetSingleton();
    auto* shout = Lookup<RE::TESShout>(kBendWillShout, "Dragonborn.esm");
    if (!pl || !shout) return SetStatus("Bend Will not found (Dragonborn.esm).");
    auto* vm = VM();
    int sent = 0;
    RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> none;
    for (const RE::FormID w : kBendWillWords) {
        auto* word = Lookup<RE::TESWordOfPower>(w, "Dragonborn.esm");
        if (!word || !vm) continue;

        const bool taught = vm->DispatchStaticCall("Game", "TeachWord", RE::MakeFunctionArguments(static_cast<RE::TESWordOfPower*>(word)), none);
        const bool unlocked = vm->DispatchStaticCall("Game", "UnlockWord", RE::MakeFunctionArguments(static_cast<RE::TESWordOfPower*>(word)), none);
        if (taught && unlocked) ++sent;
    }
    pl->AddShout(shout);
    SetStatus(sent == 3 ? "Bend Will added with all three words (GOL HAH DOV) - unlocked once the game runs again (close the menu)."
                        : "Bend Will added, but only " + std::to_string(sent) + " of 3 words could be taught.");
}

}

int TierCount() { return static_cast<int>(std::size(kTiers)); }
const char* TierName(int a_tier) { return a_tier >= 0 && a_tier < TierCount() ? kTiers[a_tier].name : ""; }

void RequestSpawnDragon(Breath a_breath, int a_tier) {
    if (auto* ti = SKSE::GetTaskInterface()) ti->AddTask([a_breath, a_tier]() { SpawnDragon(a_breath, a_tier); });
}

void RequestLearnBendWill() {
    if (auto* ti = SKSE::GetTaskInterface()) ti->AddTask([]() { LearnBendWill(); });
}

std::string Status() {
    std::lock_guard l(g_statusMutex);
    return g_status;
}

}
