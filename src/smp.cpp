// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "smp.h"

#include "config.h"
#include "hdtsmp/PluginAPI.h"

#include <unordered_set>

namespace df::smp {
namespace {
bool HasStaticFunction(const char* a_script, const char* a_fn) {
    auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
    if (!vm) return false;
    const RE::BSFixedString script(a_script), fn(a_fn);
    if (!vm->TypeIsValid(script)) return false;
    RE::BSTSmartPointer<RE::BSScript::ObjectTypeInfo> type;
    if (!vm->GetScriptObjectType(script, type) || !type || !type->IsLinkedValid()) return false;
    const auto* it = type->GetGlobalFuncIter();
    for (std::uint32_t i = 0; it && i < type->GetNumGlobalFuncs(); ++i) {
        if (it[i].func && it[i].func->GetName() == fn) return true;
    }
    return false;
}

hdt::PluginInterface* g_hdt = nullptr;
bool g_gpuSmp = false;
bool g_ownerAdded = false;
std::atomic<bool> g_takeRider{false};
std::atomic<int> g_riderClaims{0};
std::atomic<int> g_claimLogs{0};
bool g_ownerFrozen = false;

class RiderClaim final : public hdt::IMeshClaim {
public:
    RiderClaim() { g_riderClaims.fetch_add(1); }

    void release() override {
        g_riderClaims.fetch_sub(1);
        delete this;
    }
};

class RiderOwner final : public hdt::IMeshOwner {
public:

    hdt::IMeshClaim* claim(const hdt::IMeshClaimContext& a_ctx) override {
        try {
            if (!g_takeRider.load(std::memory_order_acquire)) return nullptr;
            RE::Actor* pl = RE::PlayerCharacter::GetSingleton();
            if (!pl || a_ctx.getActor() != pl) return nullptr;
            if (g_claimLogs.fetch_add(1) < 40) {
                const char* f = a_ctx.getPhysicsFile();
                spdlog::info("GPU SMP hand-off: the rider's {} '{}' is held still for the ride",
                             a_ctx.getKind() == hdt::MeshKind::HeadPart ? "head part" : "armour", f ? f : "?");
            }
            return new RiderClaim();
        } catch (...) {
            return nullptr;
        }
    }
};
RiderOwner g_riderOwner;

void OnHdtSmpMessage(SKSE::MessagingInterface::Message* a_msg) {
    if (!a_msg || a_msg->type != hdt::PluginInterface::MSG_STARTUP || !a_msg->data || g_hdt) return;
    auto* iface = static_cast<hdt::PluginInterface*>(a_msg->data);
    const auto v = iface->getVersionInfo().interfaceVersion;
    g_gpuSmp = ::GetModuleHandleW(L"GPUSMPPhysicsNG.dll") != nullptr;
    if (v.major != 2 || v.minor < 2) {
        spdlog::info("hdtSMP64 plugin interface {}.{}.{} (no mesh owners before 2.2): the rider's SMP physics are frozen through "
                     "DynamicHDT{}", v.major, v.minor, v.patch, g_gpuSmp ? "; GPU SMP Physics NG needs 2.2 as well" : "");
        return;
    }
    g_hdt = iface;
    if (!g_gpuSmp) {
        spdlog::info("hdtSMP64 plugin interface {}.{}.{}, GPU SMP Physics NG not loaded: the rider's SMP physics are frozen through "
                     "DynamicHDT", v.major, v.minor, v.patch);
        return;
    }
    iface->addMeshOwner(&g_riderOwner, hdt::MeshOwnerInfo{"Dragon Riding Overhaul", 1000});
    g_ownerAdded = true;
    spdlog::info("GPU SMP Physics NG found (hdtSMP64 plugin interface {}.{}.{}): while riding, the rider's SMP armour and hair are "
                 "taken from it and held still{}", v.major, v.minor, v.patch, Cfg().gpuSmpHandOff ? "" : " - OFF now (gpuSmpHandOff = 0)");
}

void ReloadRiderPhysics(RE::Actor* a_p, bool a_taking) {
    auto h = a_p->GetHandle();
    SKSE::GetTaskInterface()->AddTask([h, a_taking]() {
        auto a = h.get();
        if (!a || !g_hdt || g_takeRider.load() != a_taking) return;

        if (auto* ui = RE::UI::GetSingleton(); ui && ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) return;
        const int held = g_riderClaims.load();
        g_hdt->reloadActorPhysics(a.get());
        spdlog::info("GPU SMP hand-off: {} ({} mesh(es) held before the rebuild)",
                     a_taking ? "the rider's SMP meshes are rebuilt without GPU SMP for the ride"
                              : "the rider's SMP meshes go back to GPU SMP / hdtSMP64, rebuilt at rest",
                     held);
    });
}

}

void ListenForHdtSmp() {
    auto* msg = SKSE::GetMessagingInterface();
    if (!msg || !msg->RegisterListener("hdtsmp64", OnHdtSmpMessage))
        spdlog::info("hdtSMP64 is not loaded: no SMP physics to freeze on the rider");
}

bool GpuSmpHandOff() { return g_ownerAdded && g_hdt && Cfg().gpuSmpHandOff; }

namespace {
bool g_frozen = false;
float g_nextReassert = 0.0f;
int g_reassertCount = 0;
RE::NiAVObject* g_frozenRoot = nullptr;
std::vector<std::string> g_offered;

std::mutex g_dynMutex;
std::unordered_set<std::string> g_wasDynamic;

bool Available() {
    static const bool a = ::GetModuleHandleW(L"hdtsmp64.dll") != nullptr;
    return a;
}

void AddNames(const std::string& n, bool hair, std::unordered_set<std::string>& seen, std::vector<std::string>& out) {
    static const std::string kPrefix = "hdtSSEPhysics_AutoRename_";
    auto add = [&](std::string v) {
        if (!v.empty() && seen.insert(v).second) out.push_back(std::move(v));
    };
    if (n.rfind(kPrefix, 0) == 0) {
        const bool head = n.compare(kPrefix.size(), 5, "Head_") == 0;
        if (head && !hair) return;
        if (const auto sp = n.find(' ', kPrefix.size()); sp != std::string::npos) add(n.substr(sp + 1));
        add(n);
        return;
    }
    add(n);
}

void Collect(RE::NiAVObject* o, bool hair, std::unordered_set<std::string>& seen, std::vector<std::string>& out) {
    if (!o || out.size() >= 3000) return;
    if (!o->name.empty()) AddNames(o->name.c_str(), hair, seen, out);
    if (auto* n = o->AsNode()) {
        for (auto& c : n->GetChildren()) Collect(c.get(), hair, seen, out);
    }
}

std::vector<std::string> PhysicsCandidates(RE::Actor* a) {
    std::unordered_set<std::string> seen;
    std::vector<std::string> out;
    Collect(a->Get3D(false), Cfg().freezeRiderHair, seen, out);
    return out;
}

class ToggleResult : public RE::BSScript::IStackCallbackFunctor {
public:
    ToggleResult(std::vector<std::string> a_names, bool a_freezing) : names_(std::move(a_names)), freezing_(a_freezing) {}

    void operator()(RE::BSScript::Variable a_result) override {
        if (!a_result.IsArray()) {
            spdlog::warn("FSMP TogglePhysics returned no array");
            return;
        }
        auto arr = a_result.GetArray();
        if (!arr) return;
        int dynamic = 0;
        std::string sample;
        for (std::uint32_t i = 0; i < arr->size() && i < names_.size(); ++i) {
            if (!(*arr)[i].GetBool()) continue;
            ++dynamic;
            if (freezing_) {
                std::lock_guard l(g_dynMutex);
                g_wasDynamic.insert(names_[i]);
            }
            if (dynamic <= 48) sample += (sample.empty() ? "" : ", ") + names_[i];
        }
        if (dynamic > 0 || !freezing_) {
            spdlog::info("FSMP: {} {} bone(s) {}{}{}", freezing_ ? "froze" : "re-enabled", dynamic,
                         freezing_ ? "that were simulating" : "", sample.empty() ? "" : ": ", sample);
        }
    }
    bool CanSave() const override { return false; }
    void SetObject(const RE::BSTSmartPointer<RE::BSScript::Object>&) override {}

private:
    std::vector<std::string> names_;
    bool freezing_;
};

bool Dispatch(const char* fn, RE::BSScript::IFunctionArguments* args, RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb) {
    auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
    if (!vm || !HasStaticFunction("DynamicHDT", fn)) {
        delete args;
        return false;
    }
    return vm->DispatchStaticCall("DynamicHDT", fn, args, cb);
}

void Toggle(RE::Actor* a, const std::vector<std::string>& names, bool on) {
    if (names.empty()) return;
    std::vector<RE::BSFixedString> fixed;
    fixed.reserve(names.size());
    for (const auto& b : names) fixed.emplace_back(b);
    auto* args = RE::MakeFunctionArguments(std::move(a), std::move(fixed), std::move(on));
    RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb{new ToggleResult(names, !on)};
    const bool ok = Dispatch("TogglePhysics", args, cb);
    spdlog::debug("FSMP TogglePhysics({} names, on={}) dispatched={}", names.size(), on, ok);
}

}

void Freeze(RE::Actor* p) {
    if (!p) return;
    if (GpuSmpHandOff()) {
        g_ownerFrozen = true;
        g_claimLogs = 0;
        g_takeRider.store(true, std::memory_order_release);
        ReloadRiderPhysics(p, true);
        return;
    }
    if (!Available() || !Cfg().freezePlayerSMP) return;
    {
        std::lock_guard l(g_dynMutex);
        g_wasDynamic.clear();
    }
    g_reassertCount = 0;
    g_frozenRoot = nullptr;
    auto h = p->GetHandle();
    SKSE::GetTaskInterface()->AddTask([h]() {
        auto a = h.get();
        if (!a) return;
        if (!HasStaticFunction("DynamicHDT", "TogglePhysics")) {
            static bool logged = false;
            if (!logged) {
                logged = true;
                spdlog::warn("FSMP: the installed DynamicHDT script has no TogglePhysics - the rider's SMP physics stay on ("
                             "Faster HDT-SMP 3.0.0 or newer has it)");
            }
            return;
        }
        g_frozenRoot = a->Get3D(false);
        g_offered = PhysicsCandidates(a.get());
        Toggle(a.get(), g_offered, false);
        g_frozen = true;
        spdlog::info("FSMP: freezing the rider's physics ({} names offered, hair {})", g_offered.size(),
                     Cfg().freezeRiderHair ? "included" : "left on");
    });
    g_nextReassert = 0.0f;
}

void Tick(RE::Actor* p, float now) {
    if (!g_frozen || !p) return;

    const bool rootChanged = (p->Get3D(false) != g_frozenRoot);
    if (!rootChanged && now < g_nextReassert) return;
    if (rootChanged && now + 14.5f < g_nextReassert) return;
    ++g_reassertCount;
    g_nextReassert = now + (g_reassertCount <= 1 ? 2.0f : 15.0f);
    auto h = p->GetHandle();
    SKSE::GetTaskInterface()->AddTask([h]() {
        auto a = h.get();
        if (!a || !g_frozen) return;
        g_frozenRoot = a->Get3D(false);
        g_offered = PhysicsCandidates(a.get());
        Toggle(a.get(), g_offered, false);
    });
}

namespace {
std::atomic<bool> g_iedBlocked{false};
}

void BlockGear(RE::Actor* p, bool a_block) {
    if (!p || g_iedBlocked.load() == a_block) return;
    g_iedBlocked = a_block;
    auto h = p->GetHandle();
    SKSE::GetTaskInterface()->AddTask([h, a_block]() {
        auto a = h.get();
        if (!a) return;
        const char* fn = a_block ? "AddActorBlock" : "RemoveActorBlock";
        auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
        if (!vm || !HasStaticFunction("IED", fn)) {
            static bool logged = false;
            if (!logged) {
                logged = true;
                spdlog::info("IED: its script is not loaded or has no {} - nothing to switch off", fn);
            }
            return;
        }
        auto* args = RE::MakeFunctionArguments(std::move(a.get()), RE::BSFixedString("Dragonborn.esm"));
        RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> none;
        const bool ok = vm->DispatchStaticCall("IED", fn, args, none);
        spdlog::info("IED: {} for the rider (dispatched={})", a_block ? "switched off" : "switched back on", ok);
    });
}

void UnblockGearAfterLoad() {
    g_iedBlocked = true;
    if (auto* pl = RE::PlayerCharacter::GetSingleton()) BlockGear(pl, false);
}

bool IsFrozen() { return g_frozen || g_ownerFrozen; }

void Restore(RE::Actor* p) {
    if (g_ownerFrozen) {
        g_ownerFrozen = false;
        g_takeRider.store(false, std::memory_order_release);
        if (p) ReloadRiderPhysics(p, false);
    }
    if (!g_frozen || !p) return;
    g_frozen = false;
    g_frozenRoot = nullptr;
    g_reassertCount = 0;
    auto h = p->GetHandle();
    SKSE::GetTaskInterface()->AddTask([h]() {
        auto a = h.get();
        if (!a) return;
        std::vector<std::string> back;
        {
            std::lock_guard l(g_dynMutex);
            back.assign(g_wasDynamic.begin(), g_wasDynamic.end());
            g_wasDynamic.clear();
        }
        Toggle(a.get(), back, true);
        auto* args = RE::MakeFunctionArguments(std::move(a.get()), true);
        Dispatch("ResetPhysics", args, {});
        spdlog::info("FSMP: restoring {} bone(s) and resetting the rider's physics", back.size());
    });
}

}
