// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "hooks.h"

#include "config.h"
#include "detour.h"
#include "flight.h"
#include "frame.h"
#include "globals.h"
#include "input.h"
#include "probe.h"
#include "procedural.h"
#include "sound.h"

#include <array>

namespace df::hooks {
namespace {
std::atomic<RE::FormID> g_playerMount{0};

std::atomic<RE::Actor*> g_mountPtr{nullptr};

std::atomic<RE::hkbBehaviorGraph*> g_dragonBG{nullptr};
std::atomic<RE::hkbCharacter*> g_dragonChar{nullptr};
GraphVarPtrs g_varBuf[2];
std::atomic<int> g_varIdx{0};

void FillFrom(RE::BSAnimationGraphVariableCache* cache, GraphVarPtrs& v, int& n, bool log) {
    if (!cache) return;
    auto pick = [](const char* name, std::string_view have) {
        return have.size() == std::strlen(name) && _strnicmp(have.data(), name, have.size()) == 0;
    };
    auto take = [](RE::hkbVariableValue*& s, RE::hkbVariableValue* p) {
        if (!s) s = p;
    };
    for (auto& e : cache->variableCache) {
        const std::string_view nm = e.variableName.c_str() ? e.variableName.c_str() : "";
        if (!e.variable) continue;
        ++n;
        if (pick("Speed", nm)) take(v.speed, e.variable);
        else if (pick("TargetSpeed", nm)) take(v.targetSpeed, e.variable);
        else if (pick("TurnDelta", nm)) take(v.turnDelta, e.variable);
        else if (pick("PitchDelta", nm)) take(v.pitchDelta, e.variable);
        else if (pick("HasTweenSpeed", nm)) take(v.hasTween, e.variable);
        else if (pick("TweenSpeed", nm)) take(v.tweenSpeed, e.variable);
        else if (pick("DistToGoal", nm)) take(v.distToGoal, e.variable);
        else if (pick("Direction", nm)) take(v.direction, e.variable);
        else if (pick("bHeadTracking", nm)) take(v.headTracking, e.variable);
        else if (pick("TweenEntryDirection", nm)) take(v.tweenEntryDirection, e.variable);
    }
    if (log) {
        std::string all;
        for (auto& e : cache->variableCache) {
            if (!all.empty()) all += ' ';
            all += e.variableName.c_str() ? e.variableName.c_str() : "?";
        }
        spdlog::info("Graph variable cache ({} entries): {}", cache->variableCache.size(), all);
    }
}

RE::hkbVariableValue* GraphVarByName(const RE::hkArray<RE::hkStringPtr>* a_names, RE::hkArray<RE::hkbVariableValue>* a_words, const char* a_nm) {
    const int nn = a_names->size();
    for (int i = 0; i < nn; ++i) {
        const char* s = (*a_names)[i].c_str();
        if (s && _stricmp(s, a_nm) == 0) return &(*a_words)[i];
    }
    return nullptr;
}

struct GraphAnchor {
    const char* name;
    RE::hkbVariableValue* ptr;
};
constexpr int kMaxAnchors = 64;
void CollectAnchors(RE::BSAnimationGraphVariableCache* cache, GraphAnchor* out, int& n) {
    if (!cache) return;
    for (auto& e : cache->variableCache) {
        if (n >= kMaxAnchors) return;
        const char* nm = e.variableName.c_str();
        if (!nm || !*nm || !e.variable) continue;

        bool dup = false;
        for (int i = 0; i < n && !dup; ++i) dup = out[i].ptr == e.variable;
        if (!dup) out[n++] = {nm, e.variable};
    }
}

struct TableKey {
    RE::hkbBehaviorGraph* bg = nullptr;
    const void* set = nullptr;
    const void* words = nullptr;
    const void* names = nullptr;
    int nn = 0, nw = 0;
    std::uint64_t caches = 0;
    bool operator==(const TableKey&) const = default;
};
bool ReadTableKey(RE::hkbBehaviorGraph* bg, TableKey* k) {
    __try {
        auto* data = bg->data.get();
        auto* sd = data ? data->stringData.get() : nullptr;
        auto* set = bg->variableValueSet.get();
        if (!sd || !set) return false;
        auto* words = reinterpret_cast<RE::hkArray<RE::hkbVariableValue>*>(reinterpret_cast<std::uintptr_t>(set) + 0x10);
        k->set = set;
        k->words = words->data();
        k->names = sd->variableNames.data();
        k->nn = sd->variableNames.size();
        k->nw = words->size();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
std::uint64_t HashCache(RE::BSAnimationGraphVariableCache* cache, std::uint64_t h) {
    if (!cache) return h;
    for (auto& e : cache->variableCache) h = (h ^ reinterpret_cast<std::uintptr_t>(e.variable)) * 0x100000001B3ull;
    return (h ^ cache->variableCache.size()) * 0x100000001B3ull;
}

struct TableCheck {
    int matched = 0, mismatched = 0;
    bool viaTurnDelta = false;
};
bool FillFromGraphRaw(RE::hkbBehaviorGraph* bg, GraphVarPtrs* v, const GraphAnchor* anchors, int nAnchors, TableCheck* chk) {
    __try {
        auto* data = bg->data.get();
        auto* sd = data ? data->stringData.get() : nullptr;
        auto* set = bg->variableValueSet.get();
        if (!sd || !set) return false;
        const auto* names = &sd->variableNames;
        auto* words = reinterpret_cast<RE::hkArray<RE::hkbVariableValue>*>(reinterpret_cast<std::uintptr_t>(set) + 0x10);
        const int nn = names->size(), nw = words->size();
        if (nn <= 0 || nn > 8192 || nw < nn || nw > 8192) return false;

        if (v->turnDelta) {
            chk->viaTurnDelta = true;
            if (GraphVarByName(names, words, "TurnDelta") != v->turnDelta) return false;
        } else {
            for (int i = 0; i < nAnchors; ++i) {
                auto* p = GraphVarByName(names, words, anchors[i].name);
                if (!p) continue;
                (p == anchors[i].ptr ? chk->matched : chk->mismatched)++;
            }
            if (chk->matched < 2 || chk->mismatched != 0) return false;
            v->turnDelta = GraphVarByName(names, words, "TurnDelta");
            if (!v->turnDelta) return false;
        }
        if (!v->speed) v->speed = GraphVarByName(names, words, "Speed");
        if (!v->targetSpeed) v->targetSpeed = GraphVarByName(names, words, "TargetSpeed");
        if (!v->pitchDelta) v->pitchDelta = GraphVarByName(names, words, "PitchDelta");
        if (!v->hasTween) v->hasTween = GraphVarByName(names, words, "HasTweenSpeed");
        if (!v->tweenSpeed) v->tweenSpeed = GraphVarByName(names, words, "TweenSpeed");
        if (!v->distToGoal) v->distToGoal = GraphVarByName(names, words, "DistToGoal");
        if (!v->direction) v->direction = GraphVarByName(names, words, "Direction");
        if (!v->headTracking) v->headTracking = GraphVarByName(names, words, "bHeadTracking");
        if (!v->tweenEntryDirection) v->tweenEntryDirection = GraphVarByName(names, words, "TweenEntryDirection");
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void PublishGraph(RE::Actor* mount) {
    static bool logged = false;
    static std::uint32_t s_loggedMask = 0xFFFFFFFFu;
    static TableKey s_tableKey{};
    static GraphVarPtrs s_tableIn{}, s_tableOut{};
    static bool s_tableOk = false;
    static int s_tableLog = -1;
    RE::hkbBehaviorGraph* bg = nullptr;
    RE::hkbCharacter* ch = nullptr;
    GraphVarPtrs v{};
    if (mount && Cfg().graphUpdateHook && Flight::Get().IsRidingDragon() && mount->Get3D(false)) {
        RE::BSTSmartPointer<RE::BSAnimationGraphManager> mgr;
        if (mount->GetAnimationGraphManager(mgr) && mgr && !mgr->graphs.empty()) {
            std::uint32_t i = mgr->GetRuntimeData().activeGraph;
            if (i >= mgr->graphs.size()) i = 0;
            if (auto& sp = mgr->graphs[i]) {
                bg = sp->behaviorGraph;
                ch = &sp->characterInstance;
            }
            int n = 0;
            auto* proc = mount->GetActorRuntimeData().currentProcess;
            auto* pc = proc && proc->middleHigh ? proc->middleHigh->animationVariableCache : nullptr;
            FillFrom(pc, v, n, !logged);

            FillFrom(&mgr->variableCache, v, n, !logged && (!pc || !v.turnDelta));
            if (bg && (!v.turnDelta || !v.speed || !v.targetSpeed || !v.pitchDelta || !v.hasTween || !v.tweenSpeed || !v.distToGoal ||
                       !v.direction || !v.headTracking || !v.tweenEntryDirection)) {
                TableKey key{};
                key.bg = bg;
                const bool keyOk = ReadTableKey(bg, &key);
                if (!v.turnDelta) key.caches = HashCache(&mgr->variableCache, HashCache(pc, 0xCBF29CE484222325ull));
                if (!keyOk) {
                    s_tableKey = {};
                    s_tableOk = false;
                } else if (!(key == s_tableKey) || !(v == s_tableIn)) {
                    s_tableKey = key;
                    s_tableIn = v;
                    s_tableOut = v;
                    GraphAnchor anchors[kMaxAnchors];
                    int nAnchors = 0;
                    if (!v.turnDelta) {
                        CollectAnchors(pc, anchors, nAnchors);
                        CollectAnchors(&mgr->variableCache, anchors, nAnchors);
                    }
                    TableCheck chk{};
                    s_tableOk = FillFromGraphRaw(bg, &s_tableOut, anchors, nAnchors, &chk);
                    const int outcome = (s_tableOk ? 1 : 0) | (chk.viaTurnDelta ? 2 : 0) | (std::min(chk.matched, 255) << 2) |
                                        (std::min(chk.mismatched, 255) << 10);
                    if (outcome != s_tableLog) {
                        s_tableLog = outcome;
                        if (chk.viaTurnDelta)
                            spdlog::info("Graph variables: {} from the graph's own table", s_tableOk ? "missing ones filled" : "NOT filled (table layout check failed)");
                        else
                            spdlog::info("Graph variables: no TurnDelta in either cache - {} from the graph's own table ({} cached variables at "
                                         "the table's address, {} elsewhere)",
                                         s_tableOk ? "TurnDelta and the other missing ones filled" : "NOT filled (table layout check failed)",
                                         chk.matched, chk.mismatched);
                    }
                }
                if (s_tableOk) v = s_tableOut;
            }
            const std::uint32_t mask = (v.speed ? 1u : 0u) | (v.targetSpeed ? 2u : 0u) | (v.turnDelta ? 4u : 0u) | (v.pitchDelta ? 8u : 0u) |
                                       (v.hasTween ? 16u : 0u) | (v.tweenSpeed ? 32u : 0u) | (v.distToGoal ? 64u : 0u) |
                                       (v.direction ? 128u : 0u) | (v.headTracking ? 256u : 0u) | (pc ? 512u : 0u) |
                                       (v.tweenEntryDirection ? 1024u : 0u);
            if (mask != s_loggedMask) {
                s_loggedMask = mask;
                logged = false;
                if (!v.targetSpeed) spdlog::warn("Graph variable TargetSpeed not reachable on this dragon: the wing pose follows the AI's target speed");
            }
            if (!logged) {
                logged = true;
                spdlog::info("Graph variables found in the cache: Speed {} TargetSpeed {} TurnDelta {} PitchDelta {} HasTweenSpeed {} "
                             "TweenSpeed {} DistToGoal {} Direction {} bHeadTracking {} TweenEntryDirection {} (process cache {})",
                             v.speed != nullptr, v.targetSpeed != nullptr, v.turnDelta != nullptr, v.pitchDelta != nullptr,
                             v.hasTween != nullptr, v.tweenSpeed != nullptr, v.distToGoal != nullptr, v.direction != nullptr,
                             v.headTracking != nullptr, v.tweenEntryDirection != nullptr, pc != nullptr);
            }
        }
    }
    if (!bg) {
        s_tableKey = {};
        s_tableIn = s_tableOut = {};
        s_tableOk = false;
        s_tableLog = -1;
    }
    if (g_dragonBG.load() != bg) spdlog::info("Graph hook target: {}", bg ? "ridden dragon" : "none");
    const int cur = g_varIdx.load();
    if (!(g_varBuf[cur] == v)) {
        g_dragonBG = nullptr;
        g_dragonChar = nullptr;
        g_varBuf[1 - cur] = v;
        g_varIdx = 1 - cur;
    }
    g_dragonChar = ch;
    g_dragonBG = bg;
}

RE::Actor* PlayerMount(RE::PlayerCharacter* pl) {
    if (!pl || !pl->IsOnMount()) return nullptr;
    RE::NiPointer<RE::Actor> m;
    return pl->GetMount(m) ? m.get() : nullptr;
}

REL::Relocation<void (*)(RE::PlayerCharacter*, float)> g_playerUpdate;
void PlayerUpdate(RE::PlayerCharacter* pl, float dt) {
    auto* mount = PlayerMount(pl);
    g_playerMount = mount ? mount->GetFormID() : 0;
    g_mountPtr = mount;
    if (!mount && Flight::Get().IsRidingDragon()) Flight::Get().Reset("player dismounted");
    Flight::Get().TestTick(pl, mount);
    if (mount) Flight::Get().Step(mount);
    PublishGraph(mount);
    Flight::Get().FallGuard(pl);
    g_playerUpdate(pl, dt);
    Flight::Get().AfterPlayerUpdate(pl, mount);

    Flight::Get().SkyCellTick(pl, mount);
}

REL::Relocation<bool (*)(RE::Character*, RE::hkpCollidable*, float, float)> g_processInWater;
std::atomic<RE::FormID> g_wadeClearedFor{0};
bool ProcessInWater(RE::Character* a, RE::hkpCollidable* a_col, float a_waterZ, float a_dt) {
    const RE::FormID rid = Flight::Get().RiddenDragonID();
    if (a && rid != 0 && a->GetFormID() == rid && Cfg().noDragonWading) {
        if (g_wadeClearedFor.exchange(rid) != rid) {
            using Queue_t = void (*)(RE::TaskQueueInterface*, RE::ActorHandle*, bool);
            static REL::Relocation<Queue_t> queueWading{RELOCATION_ID(36009, 36984)};
            RE::ActorHandle h = a->GetHandle();
            if (auto* tq = RE::TaskQueueInterface::GetSingleton()) queueWading(tq, &h, false);
            spdlog::info("Ridden dragon: no wading wake in water (noDragonWading)");
        }
        return false;
    }
    if (a && rid != 0 && a->GetFormID() == rid) g_wadeClearedFor = 0;
    return g_processInWater(a, a_col, a_waterZ, a_dt);
}

REL::Relocation<void (*)(RE::FastTravelConfirmCallback*, std::uint8_t)> g_fastTravelConfirm;

void FastTravelConfirmRun(RE::FastTravelConfirmCallback* a_cb, std::uint8_t a_msg) {
    if (a_msg == 1 && Cfg().noFastTravelRiding && Flight::Get().IsRidingDragon()) {
        RE::SendHUDMessage::ShowHUDMessage("You can't fast travel while riding a dragon.");
        spdlog::info("Fast travel refused: riding a dragon");
        g_fastTravelConfirm(a_cb, 0);
        return;
    }
    g_fastTravelConfirm(a_cb, a_msg);
}

REL::Relocation<void (*)(RE::Character*, float)> g_charUpdate;
void CharUpdate(RE::Character* a, float dt) {
    const bool ours = a && g_playerMount != 0 && a->GetFormID() == g_playerMount;
    RE::NiTransform savedLocal{};
    bool hasSaved = false;
    if (ours) {
        if (auto* r = a->Get3D(false)) {
            savedLocal = r->local;
            hasSaved = true;
        }
    }
    g_charUpdate(a, dt);
    if (ours) {
        g_updateSeen = true;
        Flight::Get().Apply(a, hasSaved ? &savedLocal : nullptr);
    }
}

REL::Relocation<void (*)(RE::Actor*, float)> g_animInternal;
std::uintptr_t g_animDetourGateway = 0;
inline void AnimPre(RE::Actor* a) { Flight::Get().WriteGraph(a); }
inline void AnimPost(RE::Actor* a, float dt, const RE::NiTransform* a_savedLocal) {
    (g_updateSeen.exchange(false) ? g_animAfterUpdate : g_animWithoutUpdate)++;
    g_animThread = ::GetCurrentThreadId();
    Flight::Get().LockRootAfterAnim(a, a_savedLocal);
    Procedural::Get().Apply(a, dt);
}
void AnimInternal(RE::Actor* a, float dt) {
    const bool ours = a && a == g_mountPtr.load();
    RE::NiTransform savedLocal{};
    bool hasSaved = false;
    if (ours) {
        if (auto* r = a->Get3D(false)) {
            savedLocal = r->local;
            hasSaved = true;
        }
        AnimPre(a);
    }
    if (ours) dt *= Flight::Get().AnimRate();
    g_animInternal(a, dt);
    if (ours) AnimPost(a, dt, hasSaved ? &savedLocal : nullptr);
}
void AnimDetour(RE::Actor* a, float dt) {
    const bool ours = a && a == g_mountPtr.load();
    RE::NiTransform savedLocal{};
    bool hasSaved = false;
    if (ours) {
        if (auto* r = a->Get3D(false)) {
            savedLocal = r->local;
            hasSaved = true;
        }
        AnimPre(a);
    }
    if (ours) dt *= Flight::Get().AnimRate();
    reinterpret_cast<void (*)(RE::Actor*, float)>(g_animDetourGateway)(a, dt);
    if (ours) AnimPost(a, dt, hasSaved ? &savedLocal : nullptr);
}

REL::Relocation<void (*)(RE::hkbBehaviorGraph*, const RE::hkbContext&, float)> g_bgUpdate;
REL::Relocation<void (*)(RE::hkbBehaviorGraph*, const RE::hkbContext&)> g_bgGenerate;
std::atomic<int> g_bgUpdateCalls{0}, g_bgGenerateCalls{0};
void BGUpdate(RE::hkbBehaviorGraph* bg, const RE::hkbContext& ctx, float ts) {
    if (bg && bg == g_dragonBG.load()) {
        ++g_bgUpdateCalls;
        const GraphVarPtrs v = g_varBuf[g_varIdx.load()];
        Flight::Get().OverrideGraph(v);
    }
    g_bgUpdate(bg, ctx, ts);
}
void BGGenerate(RE::hkbBehaviorGraph* bg, const RE::hkbContext& ctx) {
    if (bg && bg == g_dragonBG.load()) {
        ++g_bgGenerateCalls;
        const GraphVarPtrs v = g_varBuf[g_varIdx.load()];
        Flight::Get().OverrideGraph(v);
    }
    g_bgGenerate(bg, ctx);
}

REL::Relocation<void (*)(void*, const RE::hkbContext&, void*)> g_tweenerModify;
std::atomic<int> g_tweenerBlocked{0};
void TweenerModify(void* a_this, const RE::hkbContext& a_ctx, void* a_inout) {
    if (((a_ctx.character && a_ctx.character == g_dragonChar.load()) ||
         (a_ctx.behavior && a_ctx.behavior == g_dragonBG.load())) &&
        Flight::Get().ShouldBlockTweener()) {
        if (g_tweenerBlocked.fetch_add(1) == 0) {
            spdlog::info("Blocked BSTweenerModifier::Modify on steered dragon (prevents async HoverStart root shake)");
        }
        return;
    }
    g_tweenerModify(a_this, a_ctx, a_inout);
}

REL::Relocation<RE::BSEventNotifyControl (*)(void*, const void*, void*)> g_transformDeltaSink;
std::atomic<int> g_transformDeltaBlocked{0};
RE::BSEventNotifyControl TransformDeltaSink(void* a_sink, const void* a_event, void* a_src) {
    auto* mount = g_mountPtr.load();
    if (a_sink && mount) {
        const auto sAddr = reinterpret_cast<std::uintptr_t>(a_sink);
        const auto mAddr = reinterpret_cast<std::uintptr_t>(mount);

        if ((sAddr == mAddr + 0xD0u || sAddr == mAddr + 0xC8u) && Flight::Get().ShouldBlockTweener()) {
            if (g_transformDeltaBlocked.fetch_add(1) == 0) {
                spdlog::info("Blocked async BSTransformDeltaEvent on steered dragon (prevents mid-render SetPosition/SetRotationZ)");
            }
            return RE::BSEventNotifyControl::kContinue;
        }
    }
    return g_transformDeltaSink(a_sink, a_event, a_src);
}

REL::Relocation<bool (*)(RE::IAnimationGraphManagerHolder*, const RE::BSFixedString&)> g_notifyGraph;
bool NotifyGraph(RE::IAnimationGraphManagerHolder* h, const RE::BSFixedString& ev) {
    auto* mount = g_mountPtr.load();
    if (!h || !mount || h != static_cast<RE::IAnimationGraphManagerHolder*>(mount)) return g_notifyGraph(h, ev);
    auto& f = Flight::Get();
    const bool ours = Flight::SendingOwnEvent();
    const char* name = ev.c_str() ? ev.c_str() : "";
    if (!f.AllowGraphEvent(name, ours)) {
        f.NoteGraphEventIn(name, false, ours, true);
        return false;
    }
    const bool r = g_notifyGraph(h, ev);
    f.NoteGraphEventIn(name, r, ours, false);
    return r;
}

REL::Relocation<RE::BSEventNotifyControl (*)(RE::BSTEventSink<RE::BSAnimationGraphEvent>*, const RE::BSAnimationGraphEvent*,
                                              RE::BSTEventSource<RE::BSAnimationGraphEvent>*)> g_graphEventOut;
RE::BSEventNotifyControl GraphEventOut(RE::BSTEventSink<RE::BSAnimationGraphEvent>* sink, const RE::BSAnimationGraphEvent* e,
                                       RE::BSTEventSource<RE::BSAnimationGraphEvent>* src) {
    auto* mount = g_mountPtr.load();

    if (e && mount && sink != static_cast<RE::BSTEventSink<RE::BSAnimationGraphEvent>*>(mount)) {
        const char* tag = e->tag.c_str();
        if (tag && _strnicmp(tag, "SoundPlay.", 10) == 0) Flight::Get().NoteVictimSound(static_cast<RE::TESObjectREFR*>(sink), tag + 10);
    }
    if (e && mount && sink == static_cast<RE::BSTEventSink<RE::BSAnimationGraphEvent>*>(mount)) {
        Flight::Get().NoteGraphEventOut(e->tag.c_str(), e->payload.c_str());

        bool muted = false;
        RE::BSFixedString soundTag;
        if (const char* st = e->tag.c_str()) {
            const char* desc = nullptr;
            if (_strnicmp(st, "SoundPlay.", 10) == 0) desc = st + 10;
            else if (_stricmp(st, "SoundPlay") == 0) desc = e->payload.c_str();
            if (desc && *desc) {
                bool isRoar = false;
                for (const char* p = desc; *p; ++p) {
                    if (_strnicmp(p, "roar", 4) == 0) {
                        isRoar = true;
                        break;
                    }
                }
                if (isRoar && Flight::Get().ControlEnabled() &&
                    (Flight::Get().IsAttackingNoRoar() || Flight::Get().IsRadarRoaring())) {
                    soundTag = e->tag;
                    const_cast<RE::BSFixedString&>(e->tag) = "DragonFlightMutedSound";
                    muted = true;
                } else {
                    const float vol = Flight::DragonSoundVolume(desc);
                    if (std::fabs(vol - 1.0f) > 0.01f && Flight::PlayDragonSound(mount, desc, vol)) {
                        soundTag = e->tag;
                        const_cast<RE::BSFixedString&>(e->tag) = "DragonFlightMutedSound";
                        muted = true;
                    }
                }
            }
        }
        if (muted) {
            const auto r = g_graphEventOut(sink, e, src);
            const_cast<RE::BSFixedString&>(e->tag) = soundTag;
            return r;
        }

        const float extra = Flight::Get().MeleeReachExtra();
        const char* tag = e->tag.c_str();
        if (extra != 1.0f && tag && _stricmp(tag, "Collision_Add") == 0) {
            std::string pay = e->payload.c_str() ? e->payload.c_str() : "";
            std::string low = pay;
            for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            float had = 1.0f;
            if (const auto at = low.find("scale("); at != std::string::npos) {
                const auto end = low.find(')', at);
                if (end != std::string::npos) {
                    had = std::strtof(pay.substr(at + 6, end - at - 6).c_str(), nullptr);
                    if (!(had > 0.0f)) had = 1.0f;
                    auto cut = at;
                    if (cut > 0 && pay[cut - 1] == '|') --cut;
                    pay.erase(cut, end + 1 - cut);
                    if (!pay.empty() && pay[0] == '|') pay.erase(0, 1);
                }
            }

            const float scaled = std::min(had * extra, std::max(had, Cfg().meleeCapsuleMaxScale));
            pay += std::format("{}scale({:.3f})", pay.empty() ? "" : "|", scaled);
            static std::atomic<int> logged{0};
            if (logged.fetch_add(1) < 12) spdlog::info("Melee hit box x{:.2f}: Precision collision '{}' -> '{}'", extra, e->payload.c_str() ? e->payload.c_str() : "", pay);
            const_cast<RE::BSFixedString&>(e->payload) = pay.c_str();
        }

        if (const char* t = e->tag.c_str()) {
            const Config& c = Cfg();
            const bool puff = c.hideDragonPuffs && (_stricmp(t, "DragonTakeOffEffect") == 0 || _stricmp(t, "DragonLandEffect") == 0 ||
                                                    _stricmp(t, "DragonForcefulLandEffect") == 0 || _stricmp(t, "DragonPassByEffect") == 0);
            const bool aoe = c.noMeleeExplosions && (_stricmp(t, "DragonLeftWingAttackEffect") == 0 || _stricmp(t, "DragonRightWingAttackEffect") == 0 ||
                                                     _stricmp(t, "DragonTailAttackEffect") == 0);
            if (puff || aoe) {
                static std::atomic<int> logged{0};
                if (logged.fetch_add(1) < 6) spdlog::info("Ridden dragon's '{}' kept from other mods' scripts ({})", t, puff ? "puff" : "melee explosion");
                const_cast<RE::BSFixedString&>(e->tag) = "DragonFlightKeptEffect";
            }
        }
        return g_graphEventOut(sink, e, src);
    }
    return g_graphEventOut(sink, e, src);
}

struct PrecisionApi {
    virtual int U0(SKSE::PluginHandle, void*) noexcept = 0;
    virtual int U1(SKSE::PluginHandle, void*) noexcept = 0;
    virtual int U2(SKSE::PluginHandle, void*) noexcept = 0;
    virtual int U3(SKSE::PluginHandle, void*) noexcept = 0;
    virtual int U4(SKSE::PluginHandle) noexcept = 0;
    virtual int U5(SKSE::PluginHandle) noexcept = 0;
    virtual int U6(SKSE::PluginHandle) noexcept = 0;
    virtual int U7(SKSE::PluginHandle) noexcept = 0;
    virtual float GetAttackCollisionCapsuleLength(RE::ActorHandle a_actorHandle, std::uint8_t a_collisionType) const noexcept = 0;
};

std::string ModuleOf(std::uintptr_t addr) {
    HMODULE m = nullptr;
    if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(addr), &m) || !m)
        return "?";
    wchar_t buf[MAX_PATH]{};
    ::GetModuleFileNameW(m, buf, MAX_PATH);
    return std::filesystem::path(buf).filename().string();
}

void InstallAnimHook() {
    const REL::Relocation<std::uintptr_t> job{RELOCATION_ID(40436, 41453)};
    const std::uintptr_t site = job.address() + 0x74;
    const auto* b = reinterpret_cast<const std::uint8_t*>(site);
    if (b[0] == 0xE8) {
        const std::uintptr_t target = site + 5 + *reinterpret_cast<const std::int32_t*>(b + 1);
        g_animInternal = SKSE::GetTrampoline().write_call<5>(site, AnimInternal);
        spdlog::info("Animation hook: RunOneActorAnimationUpdateJob+0x74 (call to {} +{:#x}; another mod hooking it is fine)",
                     ModuleOf(target), target - reinterpret_cast<std::uintptr_t>(::GetModuleHandleW(nullptr)));
        return;
    }
    spdlog::warn("Animation hook: no call at RunOneActorAnimationUpdateJob+0x74 (byte {:02X}) - detouring the vfunc body",
                 b[0]);
    const REL::Relocation<std::uintptr_t> vt{RE::VTABLE_Character[0]};
    const std::uintptr_t body = *reinterpret_cast<const std::uintptr_t*>(vt.address() + 0x7D * sizeof(void*));
    g_animDetourGateway = InstallDetour(body, reinterpret_cast<const void*>(&AnimDetour), "Actor::UpdateAnimation");
    if (!g_animDetourGateway) spdlog::error("Animation hook NOT installed: no neck aim, tail or body bank");
}

enum class Kind { kJump, kSneak, kAttack, kActivate, kMovement, kShout };
template <Kind K>
struct CanProcess {
    static inline REL::Relocation<bool (*)(RE::PlayerInputHandler*, RE::InputEvent*)> orig;
    static inline std::atomic<bool> logged{false};
    static bool thunk(RE::PlayerInputHandler* h, RE::InputEvent* e) {
        auto& f = Flight::Get();
        bool block = false;
        if (Cfg().blockVanillaInput) {
            switch (K) {
            case Kind::kJump:
            case Kind::kSneak: block = f.BlockJumpSneak(); break;
            case Kind::kAttack: block = f.BlockAttack(); break;
            case Kind::kActivate: block = f.BlockActivate(); break;
            case Kind::kMovement: block = f.BlockMovement(); break;
            case Kind::kShout: block = f.BlockShout(); break;
            }
        }
        if (block) {
            if (!logged.exchange(true)) spdlog::info("Blocking vanilla handler {} while riding", static_cast<int>(K));
            return false;
        }
        return orig(h, e);
    }
    static void Install(REL::VariantID vt) {
        REL::Relocation<std::uintptr_t> vtbl{vt};
        orig = vtbl.write_vfunc(0x1, thunk);
    }
};

REL::Relocation<void (*)(RE::ThirdPersonState*)> g_camUpdateRotation;
REL::Relocation<void (*)(RE::ThirdPersonState*, const RE::NiPoint2&)> g_camHandleLookInput;

void CamHandleLookInput(RE::ThirdPersonState* s, const RE::NiPoint2& a_input) {
    auto dragon = Flight::Get().CameraDragon();
    if (!s || !dragon || !Flight::Get().FirstPerson()) {
        g_camHandleLookInput(s, a_input);
        return;
    }
    const RE::NiPoint2 rawInput = a_input;
    const float prevX = std::isfinite(s->freeRotation.x) ? s->freeRotation.x : 0.0f;
    g_camHandleLookInput(s, a_input);
    const float postX = std::isfinite(s->freeRotation.x) ? s->freeRotation.x : prevX;
    const float dYaw = postX - prevX;

    static REL::Relocation<float*> kLookRotSpeed{RELOCATION_ID(370185, 382636)};
    float rotSpeed = *kLookRotSpeed;
    if (!std::isfinite(rotSpeed) || rotSpeed <= 0.05f || rotSpeed > 50.0f) rotSpeed = 3.0f;
    const float dtReal = clampf(RE::GetSecondsSinceLastFrame(), 0.001f, 0.1f);
    float dPitch = 0.0f;
    if (std::isfinite(rawInput.y) && std::fabs(rawInput.y) > 1e-7f) {
        const float yScale = Input::Get().UsingGamepad() ? (rotSpeed * dtReal) : (rotSpeed * (1.0f / 42.5f));
        dPitch = rawInput.y * yScale;
    }
    Flight::Get().NoteFirstPersonLookDelta(dYaw, dPitch, s);
}

bool g_fpPrevValid = false;
float g_fpPrevFreeX = 0.0f;
float ClampedFirstPersonFreeX(const RE::ThirdPersonState* s) {
    if (!s || !std::isfinite(s->freeRotation.x)) {
        g_fpPrevValid = false;
        return 0.0f;
    }
    const Config& c = Cfg();
    if (!c.fpLimitLook || !Flight::Get().FirstPerson()) {
        g_fpPrevValid = false;
        return s->freeRotation.x;
    }
    const float lim = clampf(c.fpLookMaxDeg, 30.0f, 180.0f) * kDeg;
    const float raw = s->freeRotation.x;
    const float wrapped = wrapPi(raw);
    const float turnBase = raw - wrapped;
    if (!g_fpPrevValid) {
        g_fpPrevFreeX = clampf(wrapped, -lim, lim);
        g_fpPrevValid = true;
    } else {
        const float step = wrapPi(wrapped - g_fpPrevFreeX);
        g_fpPrevFreeX = clampf(g_fpPrevFreeX + step, -lim, lim);
    }
    return turnBase + g_fpPrevFreeX;
}
void CamUpdateRotation(RE::ThirdPersonState* s) {
    Flight::Get().NoteCameraUpdate(s);
    auto dragon = Flight::Get().CameraDragon();
    if (!s || !dragon || !Cfg().worldLockedCamera) {
        g_fpPrevValid = false;
        g_camUpdateRotation(s);
        return;
    }
    float& lastHeading = *reinterpret_cast<float*>(reinterpret_cast<std::byte*>(s) + 0xEC);
    if (!std::isfinite(dragon->GetAngleZ()) || !std::isfinite(lastHeading) || !std::isfinite(s->freeRotation.x) ||
        !std::isfinite(s->freeRotation.y)) {
        if (!std::isfinite(s->freeRotation.x)) s->freeRotation.x = 0.0f;
        if (!std::isfinite(s->freeRotation.y)) s->freeRotation.y = 0.0f;
        if (!std::isfinite(lastHeading)) lastHeading = 0.0f;
        static std::atomic<bool> warned{false};
        if (!warned.exchange(true)) spdlog::error("Camera: non-finite heading or rotation - left to vanilla this frame");
        g_camUpdateRotation(s);
        return;
    }
    const float savedHeading = lastHeading;
    const float savedFreeX = s->freeRotation.x;
    s->freeRotationEnabled = true;
    g_camUpdateRotation(s);
    lastHeading = savedHeading;
    const float heading = dragon->GetAngleZ();

    const float dh = wrapPi(lastHeading - heading);
    s->freeRotation.x = std::fabs(savedFreeX) < 100.0f * kPi ? (savedFreeX + dh) : wrapPi(savedFreeX + dh);
    {
        float ty = 0.0f, tp = 0.0f, tz = -1.0f;
        if (Flight::Get().TestCamera(ty, tp, tz)) {
            s->freeRotation.x = ty;
            s->freeRotation.y = tp;
            if (tz >= 0.0f) s->targetZoomOffset = tz;
        }
    }
    using QuatFromEuler_t = void (*)(RE::NiQuaternion&, float, float, float);
    static REL::Relocation<QuatFromEuler_t> quatFromEuler{RELOCATION_ID(69466, 70843)};

    const float rotFreeX = ClampedFirstPersonFreeX(s);
    quatFromEuler(s->rotation, -s->freeRotation.y, 0.0f, heading + rotFreeX);
    lastHeading = heading;
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true)) spdlog::info("Dragon camera world-locked (heading {:.1f} deg)", heading / kDeg);
}

std::mutex g_noGravMutex;
struct NoGravEntry {
    RE::FormID id = 0;
    bool stripped = false;
};
std::array<NoGravEntry, 256> g_noGrav{};
std::size_t g_noGravHead = 0;

void TrackNoGrav(RE::FormID id) {
    if (id == 0) return;
    std::lock_guard l(g_noGravMutex);
    for (auto& e : g_noGrav) {
        if (e.id == id) {
            e.stripped = false;
            return;
        }
    }
    g_noGrav[g_noGravHead] = {id, false};
    g_noGravHead = (g_noGravHead + 1) % g_noGrav.size();
}

bool IsNoGrav(RE::FormID id, bool* a_needsStrip = nullptr) {
    if (id == 0) return false;
    std::lock_guard l(g_noGravMutex);
    for (const auto& e : g_noGrav) {
        if (e.id == id) {
            if (a_needsStrip) *a_needsStrip = !e.stripped;
            return true;
        }
    }
    return false;
}

void MarkNoGravStripped(RE::FormID id) {
    std::lock_guard l(g_noGravMutex);
    for (auto& e : g_noGrav) {
        if (e.id == id) {
            e.stripped = true;
            return;
        }
    }
}

int StripParticleGravity(RE::NiAVObject* obj, int depth = 0) {
    if (!obj || depth > 64) return 0;
    int count = 0;
    if (auto* ps = netimmerse_cast<RE::NiParticleSystem*>(obj)) {
        for (auto& modPtr : ps->modifierList) {
            auto* mod = modPtr.get();
            if (!mod) continue;
            if (auto* gm = netimmerse_cast<RE::NiPSysGravityModifier*>(mod)) {
                gm->strength = 0.0f;
                gm->active = false;
                ++count;
            }
        }
    }
    if (auto* node = obj->AsNode()) {
        for (auto& ch : node->GetChildren()) {
            count += StripParticleGravity(ch.get(), depth + 1);
        }
    }
    return count;
}

std::mutex g_headMutex;

auto& g_headRoot = *new RE::NiPointer<RE::NiAVObject>();
auto& g_headBone = *new RE::NiPointer<RE::NiAVObject>();
auto& g_headMag = *new RE::NiPointer<RE::NiAVObject>();
auto& g_lipL = *new RE::NiPointer<RE::NiAVObject>();
auto& g_lipR = *new RE::NiPointer<RE::NiAVObject>();
auto& g_jaw = *new RE::NiPointer<RE::NiAVObject>();
bool HeadNodes(RE::TESObjectREFR* a_ref, RE::NiPointer<RE::NiAVObject>& a_head, RE::NiPointer<RE::NiAVObject>& a_mag) {
    auto* root = a_ref ? a_ref->Get3D(false) : nullptr;
    if (!root) return false;
    std::lock_guard l(g_headMutex);
    if (g_headRoot.get() != root) {
        g_headRoot.reset(root);
        g_headBone.reset(root->GetObjectByName(RE::BSFixedString("NPC Head")));
        g_headMag.reset(root->GetObjectByName(RE::BSFixedString("NPC Head MagicNode [Hmag]")));
        g_lipL.reset(root->GetObjectByName(RE::BSFixedString("NPC LUpLip")));
        g_lipR.reset(root->GetObjectByName(RE::BSFixedString("NPC RUpLip")));
        g_jaw.reset(root->GetObjectByName(RE::BSFixedString("NPC Jaw")));
    }
    a_head = g_headBone;
    a_mag = g_headMag;
    return a_head && a_mag;
}

std::atomic<float> g_jawAng{0.0f};
std::atomic<bool> g_jawApplied{false};
RE::NiPoint3 RotateAbout(const RE::NiPoint3& v, const RE::NiPoint3& a, float ang) {
    const float co = std::cos(ang), si = std::sin(ang);
    const RE::NiPoint3 axv{a.y * v.z - a.z * v.y, a.z * v.x - a.x * v.z, a.x * v.y - a.y * v.x};
    const float ad = a.x * v.x + a.y * v.y + a.z * v.z;
    return v * co + axv * si + a * (ad * (1.0f - co));
}
bool MouthPoint(RE::TESObjectREFR* shooter, RE::NiPoint3& out, RE::NiPoint3* a_snout = nullptr) {
    RE::NiPointer<RE::NiAVObject> head, hmag, lipL, lipR, jaw;
    if (!HeadNodes(shooter, head, hmag)) return false;
    {
        std::lock_guard l(g_headMutex);
        lipL = g_lipL;
        lipR = g_lipR;
        jaw = g_jaw;
    }
    const RE::NiPoint3 hb = head->world.translate;
    RE::NiPoint3 snoutEnd{};
    if (lipL && lipR) {
        const RE::NiPoint3 lips = (lipL->world.translate + lipR->world.translate) * 0.5f;
        out = lips;
        snoutEnd = lips;
        const float drop = clampf(Cfg().breathMouthDrop, 0.0f, 1.0f);
        if (jaw && drop > 0.001f) {
            const RE::NiPoint3 jp = jaw->world.translate;
            const auto& jm = jaw->world.rotate;
            RE::NiPoint3 jd{jm.entry[0][0], jm.entry[1][0], jm.entry[2][0]};
            const float ang = g_jawAng.load();
            if (ang != 0.0f && !g_jawApplied.load()) {
                const RE::NiPoint3 jy{jm.entry[0][1], jm.entry[1][1], jm.entry[2][1]};
                jd = jd * std::cos(ang) + jy * std::sin(ang);
            }
            const float jl = jd.Length();
            const float reach = (lips - jp).Length();
            const float sc = std::max(head->world.scale, 0.1f);
            if (Finite(jd) && jl > 0.5f && reach > 10.0f && reach < 400.0f * sc) {
                const RE::NiPoint3 low = jp + jd * (reach / jl);
                RE::NiPoint3 off = (low - lips) * drop;

                const RE::NiPoint3 snoutVec = snoutEnd - hb;
                const float snoutLen = snoutVec.Length();
                if (snoutLen > 1.0f) {
                    const RE::NiPoint3 snoutDir = snoutVec / snoutLen;
                    const float alongSnout = off.Dot(snoutDir);
                    if (alongSnout < 0.0f) off -= snoutDir * alongSnout;
                }
                const float ol = off.Length();
                if (ol > 150.0f * sc) off = off * (150.0f * sc / ol);
                if (Finite(off)) out = lips + off;
            }
        }
    } else {
        const auto& m = head->world.rotate;
        out = hb + RE::NiPoint3{m.entry[0][0], m.entry[1][0], m.entry[2][0]} * (97.5f * head->world.scale);
        snoutEnd = out;
    }
    const RE::NiPoint3 d = snoutEnd - hb;
    const float len = d.Length();
    if (!(len > 1.0f) || !Finite(out)) return false;
    if (a_snout) *a_snout = d / len;
    return true;
}

struct MouthLag {
    RE::NiPoint3 raw{}, used{};
    float dt = 0.0f;
    bool pending = false;
    RE::NiPoint3 last{};
    float lastDt = 0.0f;
    double lastAt = -1.0;
    float frames = 1.0f;

    float lagMax = 0.0f, errMax = 0.0f, behindMax = -1e9f;
    int n = 0;
};
std::mutex g_mouthLagMutex;
MouthLag g_mouthLag;

RE::NiPoint3 PredictMouthLag(const Shared& sh, float a_dt) {
    std::lock_guard l(g_mouthLagMutex);
    const auto& m = g_mouthLag;
    RE::NiPoint3 off{};
    if (m.lastAt >= 0.0 && FxClock() - m.lastAt < 0.25 && m.lastDt > 1e-4f) {
        off = m.last * std::clamp(a_dt / m.lastDt, 0.5f, 2.0f);
    } else if (Finite(sh.vel)) {
        off = sh.vel * (a_dt * m.frames);
    }
    const float len = off.Length();
    if (!std::isfinite(len)) return {};
    return len > 400.0f ? off * (400.0f / len) : off;
}

void NoteBreathMouth(const RE::NiPoint3& a_raw, const RE::NiPoint3& a_used, float a_dt) {
    std::lock_guard l(g_mouthLagMutex);
    g_mouthLag.raw = a_raw;
    g_mouthLag.used = a_used;
    g_mouthLag.dt = a_dt;
    g_mouthLag.pending = true;
}

bool ClampToCone(RE::NiPoint3& a_dir, const RE::NiPoint3& a_axis, float a_lim) {
    const float c = std::clamp(a_dir.Dot(a_axis), -1.0f, 1.0f);
    if (std::acos(c) <= a_lim) return false;
    RE::NiPoint3 perp = a_dir - a_axis * c;
    float pl = perp.Length();
    if (pl < 1e-4f) {
        perp = RE::NiPoint3{0.0f, 0.0f, 1.0f} - a_axis * a_axis.z;
        pl = perp.Length();
        if (pl < 1e-4f) {
            perp = RE::NiPoint3{1.0f, 0.0f, 0.0f} - a_axis * a_axis.x;
            pl = perp.Length();
        }
    }
    perp = perp / pl;
    a_dir = a_axis * std::cos(a_lim) + perp * std::sin(a_lim);
    return true;
}

struct FlameAimEntry {
    RE::FormID id = 0;
    BreathMode mode = BreathMode::kAimed;
};
std::array<FlameAimEntry, 64> g_flameAim{};
std::size_t g_flameAimHead = 0;

BreathMode RememberFlameMode(RE::FormID id, BreathMode active) {
    std::lock_guard l(g_noGravMutex);
    for (auto& e : g_flameAim) {
        if (e.id == id) {
            if (active != BreathMode::kNone) e.mode = active;
            return e.mode;
        }
    }
    const BreathMode m = active != BreathMode::kNone ? active : BreathMode::kAimed;
    g_flameAim[g_flameAimHead] = {id, m};
    g_flameAimHead = (g_flameAimHead + 1) % g_flameAim.size();
    return m;
}

struct EmitterBase {
    const RE::NiPSysModifier* mod = nullptr;
    RE::FormID projID = 0;
    float speed = 0.0f;
    float speedVar = 0.0f;
    float radius = 0.0f;
    float radiusVar = 0.0f;
    float lifeSpan = 0.0f;
};
std::array<EmitterBase, 64> g_emitterBases{};
std::size_t g_emitterBaseHead = 0;

EmitterBase SnapshotEmitterBase(const RE::NiPSysModifier* mod, RE::FormID projID) {
    auto* bytes = reinterpret_cast<const std::byte*>(mod);
    std::lock_guard l(g_noGravMutex);
    for (const auto& e : g_emitterBases) {
        if (e.mod == mod && e.projID == projID) return e;
    }

    EmitterBase b{};
    b.mod = mod;
    b.projID = projID;
    b.speed = *reinterpret_cast<const float*>(bytes + 0x34);
    b.speedVar = *reinterpret_cast<const float*>(bytes + 0x38);
    b.radius = *reinterpret_cast<const float*>(bytes + 0x5C);
    b.radiusVar = *reinterpret_cast<const float*>(bytes + 0x60);
    b.lifeSpan = *reinterpret_cast<const float*>(bytes + 0x64);
    g_emitterBases[g_emitterBaseHead] = b;
    g_emitterBaseHead = (g_emitterBaseHead + 1) % g_emitterBases.size();
    return b;
}

const char* SeqStateName(std::uint32_t s) {
    static const char* const kNames[] = {"inactive", "animating", "easeIn", "easeOut", "transSource", "transDest", "morphSource"};
    return s < std::size(kNames) ? kNames[s] : "?";
}
void LogBreathSequences(RE::NiControllerManager* mgr) {
    static std::mutex m;
    static std::unordered_map<const void*, std::string> last;
    static int logged = 0;
    std::string sig, text;
    for (std::uint16_t i = 0; i < mgr->sequenceArray.size(); ++i) {
        auto* seq = mgr->sequenceArray[i].get();
        if (!seq) continue;
        const auto st = static_cast<std::uint32_t>(seq->state.get());
        const char* nm = seq->name.c_str() ? seq->name.c_str() : "?";
        sig += std::format("{}:{};", nm, st);
        text += std::format(" {}[{} {} {:.2f}-{:.2f} t={:.2f}]", nm, SeqStateName(st),
                            seq->cycleType.get() == RE::NiTimeController::CycleType::kLoop ? "loop" : "clamp", seq->beginKeyTime,
                            seq->endKeyTime, seq->lastScaledTime);
    }
    std::lock_guard l(m);
    if (logged >= 80) return;
    auto& prev = last[mgr];
    if (prev == sig) return;
    prev = sig;
    if (last.size() > 64) last.clear();
    ++logged;
    spdlog::info("Breath timeline:{}", text);
}

void KeepBreathControllersLooping(RE::NiAVObject* obj, bool hasManager = false, int depth = 0) {
    if (!obj || depth > 32) return;
    for (auto* ctlr = obj->GetControllers(); ctlr; ctlr = ctlr->GetNext()) {
        if (auto* mgr = ctlr->AsNiControllerManager()) {
            hasManager = true;
            RE::NiControllerSequence* main = nullptr;
            for (std::uint16_t i = 0; i < mgr->sequenceArray.size(); ++i) {
                auto* seq = mgr->sequenceArray[i].get();
                if (!seq || seq->endKeyTime <= 1.30f) continue;
                seq->cycleType = RE::NiTimeController::CycleType::kLoop;
                seq->endKeyTime = 1.35f;
                if (seq->beginKeyTime < 0.05f) {
                    seq->beginKeyTime = 0.05f;
                }
                if (!main) main = seq;
            }

            if (main && Cfg().breathKeepAutoLoop) {
                const std::size_t n = std::min(main->interpArray.size(), main->idTagArray.size());
                for (std::uint16_t i = 0; i < mgr->sequenceArray.size(); ++i) {
                    auto* seq = mgr->sequenceArray[i].get();
                    if (!seq || seq == main || seq->interpArray.size() != main->interpArray.size() ||
                        seq->idTagArray.size() != main->idTagArray.size())
                        continue;
                    bool same = n > 0, differs = false;
                    for (std::size_t k = 0; k < n && same; ++k) {
                        const auto& a = seq->idTagArray[k];
                        const auto& b = main->idTagArray[k];
                        same = a.avObjectName == b.avObjectName && a.ctlrType == b.ctlrType && a.ctlrID == b.ctlrID &&
                               a.interpolatorID == b.interpolatorID;
                        differs = differs || seq->interpArray[k].interpolator.get() != main->interpArray[k].interpolator.get();
                    }
                    if (!same || !differs) continue;
                    if (seq->state.get() != RE::NiControllerSequence::AnimState::kInactive) {
                        static std::atomic<int> late{0};
                        if (late.fetch_add(1) < 5)
                            spdlog::info("Breath: sequence '{}' already running when seen - its own channels left as they are", seq->name.c_str() ? seq->name.c_str() : "?");
                        continue;
                    }
                    for (std::size_t k = 0; k < n; ++k) seq->interpArray[k].interpolator = main->interpArray[k].interpolator;
                    seq->cycleType = RE::NiTimeController::CycleType::kLoop;
                    seq->beginKeyTime = main->beginKeyTime;
                    seq->endKeyTime = main->endKeyTime;
                    static std::atomic<int> told{0};
                    if (told.fetch_add(1) < 5)
                        spdlog::info("Breath: sequence '{}' given '{}''s channels ({} of them) - the held stream keeps emitting if the game switches to it",
                                     seq->name.c_str() ? seq->name.c_str() : "?", main->name.c_str() ? main->name.c_str() : "?", n);
                }
            }
            LogBreathSequences(mgr);
        } else if (!hasManager && ctlr->hiKeyTime > 1.35f) {
            using F = RE::NiTimeController::Flag;
            std::uint16_t raw = ctlr->flags.underlying();
            raw = static_cast<std::uint16_t>((raw & ~static_cast<std::uint16_t>(F::kCycleType_Mask)) |
                                             static_cast<std::uint16_t>(F::kCycleType_Loop) |
                                             static_cast<std::uint16_t>(F::kActive));
            ctlr->flags = static_cast<F>(raw);
            ctlr->hiKeyTime = 1.35f;
        }
    }
    if (auto* node = obj->AsNode()) {
        for (auto& ch : node->GetChildren()) {
            KeepBreathControllersLooping(ch.get(), hasManager, depth + 1);
        }
    }
}

std::mutex g_fadeMutex;
std::unordered_map<RE::FormID, double> g_breathFadeStart;
constexpr double kBreathTail = 0.75;

double BreathFadeAge(RE::FormID a_id) {
    std::lock_guard l(g_fadeMutex);
    const auto it = g_breathFadeStart.find(a_id);
    return it == g_breathFadeStart.end() ? -1.0 : FxClock() - it->second;
}

std::mutex g_flameLightMutex;
struct FlameLightBase {
    std::vector<float> fade;
    bool dimmed = false;
    std::vector<std::pair<int, std::string>> hiddenGeom;
    bool meshesHidden = false;
    std::uint64_t at = 0;
};
std::unordered_map<RE::FormID, FlameLightBase> g_flameLightBase;

void CollectFlameMeshes(RE::NiAVObject* a_obj, std::vector<RE::NiAVObject*>& a_out, int a_depth) {
    if (!a_obj || a_depth > 10 || a_out.size() >= 16) return;
    if (!netimmerse_cast<RE::NiParticleSystem*>(a_obj) && a_obj->AsGeometry()) a_out.push_back(a_obj);
    if (auto* n = a_obj->AsNode())
        for (auto& c : n->GetChildren()) CollectFlameMeshes(c.get(), a_out, a_depth + 1);
}
void CollectFlameLights(RE::NiAVObject* a_obj, std::vector<RE::NiLight*>& a_out, int a_depth) {
    if (!a_obj || a_depth > 10 || a_out.size() >= 8) return;
    if (auto* l = netimmerse_cast<RE::NiLight*>(a_obj)) a_out.push_back(l);
    if (auto* n = a_obj->AsNode())
        for (auto& c : n->GetChildren()) CollectFlameLights(c.get(), a_out, a_depth + 1);
}

void ForgetFlameLights(RE::FormID a_id) {
    std::lock_guard l(g_flameLightMutex);
    g_flameLightBase.erase(a_id);
}
void FadeFlameLights(RE::Projectile* a_p, double a_fadeAge, float a_fadeT) {
    if (!a_p) return;
    std::vector<RE::NiLight*> lights;

    CollectFlameLights(a_p->Get3D(), lights, 0);
    if (a_fadeAge >= 0.0) {
        static std::atomic<int> s_logged{0};
        if (s_logged.fetch_add(1) < 2) {
            std::string names;
            for (auto* li : lights) names += std::string(names.empty() ? "" : ", ") + (li->name.c_str() ? li->name.c_str() : "?");

            std::string parts;
            std::function<void(RE::NiAVObject*, int)> walk = [&](RE::NiAVObject* o, int depth) {
                if (!o || depth > 10 || parts.size() > 900) return;
                const char* nm = o->name.c_str() ? o->name.c_str() : "";
                if (netimmerse_cast<RE::NiParticleSystem*>(o)) parts += std::format(" [psys {}{}]", nm, o->GetFlags().any(RE::NiAVObject::Flag::kHidden) ? " hidden" : "");
                else if (o->AsGeometry()) parts += std::format(" [geom {}{}]", nm, o->GetFlags().any(RE::NiAVObject::Flag::kHidden) ? " hidden" : "");
                if (auto* n = o->AsNode())
                    for (auto& c : n->GetChildren()) walk(c.get(), depth + 1);
            };
            walk(a_p->Get3D(), 0);
            spdlog::info("Breath: released flame {:08X} has {} light(s) in its 3D{}{} | drawn parts:{}", a_p->GetFormID(), lights.size(),
                         lights.empty() ? "" : ": ", names, parts.empty() ? " none" : parts);
        }
    }
    std::vector<RE::NiAVObject*> meshes;
    CollectFlameMeshes(a_p->Get3D(), meshes, 0);
    std::lock_guard l(g_flameLightMutex);
    if (lights.empty() && meshes.empty()) {
        g_flameLightBase.erase(a_p->GetFormID());
        return;
    }
    const std::uint64_t now = ::GetTickCount64();

    if (g_flameLightBase.size() > 16) std::erase_if(g_flameLightBase, [now](const auto& x) { return now - x.second.at > 5000; });
    auto& e = g_flameLightBase[a_p->GetFormID()];
    if (e.at != 0 && now - e.at > 5000) e = FlameLightBase{};
    e.at = now;
    if (a_fadeAge < 0.0) {
        if (e.dimmed && e.fade.size() == lights.size())
            for (std::size_t i = 0; i < lights.size(); ++i) lights[i]->GetLightRuntimeData().fade = e.fade[i];
        for (const auto& [gi, nm] : e.hiddenGeom) {
            if (gi < 0 || gi >= static_cast<int>(meshes.size())) continue;
            const char* cur = meshes[gi]->name.c_str();
            if (nm == (cur ? cur : "")) meshes[gi]->SetAppCulled(false);
        }
        e.hiddenGeom.clear();
        e.meshesHidden = false;
        e.fade.clear();
        for (auto* li : lights) e.fade.push_back(li->GetLightRuntimeData().fade);
        e.dimmed = false;
        return;
    }
    if (!e.dimmed || e.fade.size() != lights.size()) {
        e.fade.clear();
        for (auto* li : lights) e.fade.push_back(li->GetLightRuntimeData().fade);
        e.dimmed = true;
    }
    if (!e.meshesHidden) {
        e.meshesHidden = true;
        e.hiddenGeom.clear();
        for (int gi = 0; gi < static_cast<int>(meshes.size()); ++gi) {
            if (meshes[gi]->GetAppCulled()) continue;
            meshes[gi]->SetAppCulled(true);
            const char* nm = meshes[gi]->name.c_str();
            e.hiddenGeom.emplace_back(gi, nm ? nm : "");
        }
    }
    if (lights.empty()) return;
    const float k = a_fadeT > 0.01f ? clampf(1.0f - static_cast<float>(a_fadeAge) / a_fadeT, 0.0f, 1.0f) : 0.0f;
    const float found0 = lights[0]->GetLightRuntimeData().fade;
    for (std::size_t i = 0; i < lights.size(); ++i) {
        const float want = e.fade[i] * k;
        if (std::isfinite(want)) lights[i]->GetLightRuntimeData().fade = want;
    }
    if (a_fadeAge > a_fadeT + 0.2) {
        static std::atomic<int> s_late{0};
        if (s_late.fetch_add(1) < 2)
            spdlog::info("Breath: released flame {:08X} {:.2f} s after release - light fade found {:.3f} before this update's write (full {:.3f}; "
                         "{})", a_p->GetFormID(), a_fadeAge, found0, e.fade[0], found0 < 0.01f ? "our dimming holds" : "SOMETHING SETS IT BACK");
    }
}

std::mutex g_fireSmoothMutex;
std::uint32_t g_fireSmoothDone[32]{};
int g_fireSmoothAt = 0;

void CollectParticleSystemsByName(RE::NiAVObject* o, RE::NiParticleSystem*& spray, RE::NiParticleSystem*& glow, int depth = 0) {
    if (!o || depth > 24) return;
    if (auto* ps = netimmerse_cast<RE::NiParticleSystem*>(o)) {
        if (const char* nm = ps->name.c_str()) {
            if (_stricmp(nm, "SuperSprayFast") == 0) spray = ps;
            else if (_stricmp(nm, "PGlow") == 0) glow = ps;
        }
    }
    if (auto* node = o->AsNode()) {
        for (auto& ch : node->GetChildren()) CollectParticleSystemsByName(ch.get(), spray, glow, depth + 1);
    }
}

bool ContainsCi(const char* hay, const char* needle) {
    if (!hay || !needle || !*needle) return false;
    const std::size_t nlen = std::strlen(needle);
    for (const char* p = hay; *p; ++p) {
        if (_strnicmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

void SmoothFireBreathJet(RE::FlameProjectile* p, RE::NiAVObject* r3) {
    if (!p || !r3) return;
    const std::uint32_t key = p->GetHandle().native_handle();
    if (key == 0) return;
    {
        std::lock_guard l(g_fireSmoothMutex);
        for (auto d : g_fireSmoothDone) {
            if (d == key) return;
        }
    }
    RE::NiParticleSystem* spray = nullptr;
    RE::NiParticleSystem* glow = nullptr;
    CollectParticleSystemsByName(r3, spray, glow);
    if (!spray || !glow) return;

    auto* sprayProp = netimmerse_cast<RE::BSEffectShaderProperty*>(spray->GetGeometryRuntimeData().shaderProperty.get());
    auto* glowProp = netimmerse_cast<RE::BSEffectShaderProperty*>(glow->GetGeometryRuntimeData().shaderProperty.get());
    if (!sprayProp || !glowProp || !sprayProp->material || !glowProp->material) return;
    if (sprayProp->material->GetType() != RE::BSShaderMaterial::Type::kEffect ||
        glowProp->material->GetType() != RE::BSShaderMaterial::Type::kEffect) return;

    auto* sprayMat = static_cast<RE::BSEffectShaderMaterial*>(sprayProp->material);
    auto* glowMat = static_cast<RE::BSEffectShaderMaterial*>(glowProp->material);
    const char* sprayTexPath = sprayMat->sourceTexturePath.c_str();
    const char* glowTexPath = glowMat->sourceTexturePath.c_str();

    {
        std::lock_guard l(g_fireSmoothMutex);
        g_fireSmoothDone[g_fireSmoothAt] = key;
        g_fireSmoothAt = (g_fireSmoothAt + 1) % 32;
    }

    if (!ContainsCi(sprayTexPath, "fxfireanim04loop") || !glowMat->sourceTexture) return;

    auto* sprayData = spray->particleData.get();
    auto* glowData = glow->particleData.get();
    if (!sprayData || !glowData || !sprayData->subtextureOffsets || !glowData->subtextureOffsets ||
        glowData->subTextureOffsetsCount == 0 || sprayData->subTextureOffsetsCount < glowData->subTextureOffsetsCount) {
        return;
    }

    if (auto* clonedBase = sprayMat->Create()) {
        auto* cloned = static_cast<RE::BSEffectShaderMaterial*>(clonedBase);
        cloned->CopyMembers(sprayMat);
        cloned->sourceTexture = glowMat->sourceTexture;
        cloned->sourceTexturePath = glowMat->sourceTexturePath;
        sprayProp->SetMaterial(cloned, true);
        if (sprayProp->effectData) {
            auto* fresh = new RE::BSEffectShaderData();
            *fresh = *sprayProp->effectData;
            fresh->baseTexture = glowMat->sourceTexture;
            RE::BSTSmartPointer<RE::BSEffectShaderData> ptr{fresh};
            sprayProp->SetEffectShaderData(ptr);
        } else {
            sprayProp->SetupGeometry(spray);
        }
    }

    const std::uint32_t quadCount = glowData->subTextureOffsetsCount;
    for (std::uint32_t i = 0; i < quadCount; ++i) {
        sprayData->subtextureOffsets[i] = glowData->subtextureOffsets[i];
    }
    sprayData->subTextureOffsetsCount = quadCount;
    if (sprayData->textureIndices && sprayData->maxNumVertices > 0 && sprayData->maxNumVertices <= 8192) {
        for (std::uint16_t i = 0; i < sprayData->maxNumVertices; ++i) {
            sprayData->textureIndices[i] = static_cast<std::uint8_t>(i % quadCount);
        }
    }
    for (auto& modPtr : spray->modifierList) {
        auto* mod = modPtr.get();
        const auto* rtti = mod ? mod->GetRTTI() : nullptr;
        if (rtti && rtti->GetName() && ContainsCi(rtti->GetName(), "SubTexModifier")) {
            mod->active = false;
        }
    }

    const auto sprayCap = sprayData->maxNumVertices;
    const auto glowCap = glowData->maxNumVertices;
    if (sprayCap >= 400 || glowCap >= 400) {
        for (auto* ctlr = r3->GetControllers(); ctlr; ctlr = ctlr->GetNext()) {
            auto* mgr = ctlr->AsNiControllerManager();
            if (!mgr) continue;
            for (std::uint16_t si = 0; si < mgr->sequenceArray.size(); ++si) {
                auto* seq = mgr->sequenceArray[si].get();
                if (!seq) continue;
                const auto count = std::min(seq->interpArray.size(), seq->idTagArray.size());
                for (std::size_t k = 0; k < count; ++k) {
                    const char* avName = seq->idTagArray[k].avObjectName.c_str();
                    const char* cType = seq->idTagArray[k].ctlrType.c_str();
                    if (!avName || !cType || std::strcmp(cType, "NiPSysEmitterCtlr") != 0) continue;
                    const bool isSpray = (_stricmp(avName, "SuperSprayFast") == 0 && sprayCap >= 400);
                    const bool isGlow = (_stricmp(avName, "PGlow") == 0 && glowCap >= 400);
                    if (!isSpray && !isGlow) continue;
                    if (auto* fi = netimmerse_cast<RE::NiFloatInterpolator*>(seq->interpArray[k].interpolator.get())) {
                        if (!fi->floatData && std::isfinite(fi->floatValue) && fi->floatValue >= 100.0f && fi->floatValue <= 260.0f) {
                            fi->floatValue = std::min(fi->floatValue * 1.45f, 320.0f);
                        }
                    }
                }
            }
        }
    }

    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 3) {
        spdlog::info("Breath: smoothed Fire Breath SuperSprayFast on {:08X} ('{}' -> '{}', {} subtex quads)",
                     p->GetFormID(), sprayTexPath ? sprayTexPath : "?", glowTexPath ? glowTexPath : "?", quadCount);
    }
}

void TuneDragonBreathParticles(RE::NiAVObject* obj, RE::FormID projID, float reachMult, float minRelSpeed, float fwdSpd,
                               bool stripGrav, const RE::NiPoint3& boundCenter, bool a_zeroInherit = false, float a_sizeMult = 1.0f, int depth = 0) {
    if (!obj || depth > 32) return;
    static const REL::Relocation<const RE::NiRTTI*> rttiEmitter{RE::NiRTTI_NiPSysEmitter};
    static const REL::Relocation<const RE::NiRTTI*> rttiDrag{RE::NiRTTI_NiPSysDragModifier};
    if (auto* ps = netimmerse_cast<RE::NiParticleSystem*>(obj)) {
        for (auto& modPtr : ps->modifierList) {
            auto* mod = modPtr.get();
            if (!mod) continue;
            const auto* rtti = mod->GetRTTI();
            if (a_zeroInherit && rtti && rtti->GetName() && std::strcmp(rtti->GetName(), "BSPSysInheritVelocityModifier") == 0) {
                auto* mult = reinterpret_cast<float*>(reinterpret_cast<std::byte*>(mod) + 0x58);
                const float had = *mult;
                if (std::isfinite(had) && had > 0.0f && had <= 4.0f) {
                    *mult = 0.0f;
                    static std::atomic<int> logged{0};
                    if (logged.fetch_add(1) < 3) spdlog::info("Breath: the NIF's inherited velocity ({:.2f}) switched off - new particles take the mouth's velocity", had);
                } else if (had != 0.0f) {
                    static std::atomic<int> warned{0};
                    if (warned.fetch_add(1) < 3) spdlog::warn("Breath: inherit-velocity modifier with an unexpected multiplier {} - left alone", had);
                }
            } else if (auto* gm = netimmerse_cast<RE::NiPSysGravityModifier*>(mod)) {
                if (stripGrav) {
                    gm->strength = 0.0f;
                    gm->active = false;
                }
            } else if (rtti && rttiDrag.get() && rtti->IsKindOf(rttiDrag.get())) {
                mod->active = false;
                *reinterpret_cast<float*>(reinterpret_cast<std::byte*>(mod) + 0x44) = 0.0f;
            } else if (rtti && rttiEmitter.get() && rtti->IsKindOf(rttiEmitter.get())) {
                const EmitterBase base = SnapshotEmitterBase(mod, projID);
                if (base.speed > 1.0f && std::isfinite(base.speed)) {
                    const float relSpd = std::clamp(std::max(base.speed * reachMult, minRelSpeed), minRelSpeed, 5800.0f);
                    const float wantVar = std::clamp(std::max(base.speedVar, relSpd * 0.22f), relSpd * 0.18f, relSpd * 0.28f);
                    const float wantSpd = relSpd + fwdSpd * 1.15f + wantVar * 0.25f;
                    const float radScale = std::clamp((wantSpd / std::max(base.speed, 1200.0f)) * 0.72f, 1.0f, 1.85f);
                    auto* bytes = reinterpret_cast<std::byte*>(mod);
                    *reinterpret_cast<float*>(bytes + 0x34) = wantSpd;
                    *reinterpret_cast<float*>(bytes + 0x38) = wantVar;
                    if (base.radius > 0.1f && std::isfinite(base.radius)) {
                        *reinterpret_cast<float*>(bytes + 0x5C) = base.radius * radScale * std::max(a_sizeMult, 0.001f);
                        *reinterpret_cast<float*>(bytes + 0x60) = base.radiusVar * radScale * std::max(a_sizeMult, 0.001f);
                    }
                    if (base.lifeSpan > 0.01f && std::isfinite(base.lifeSpan)) {
                        *reinterpret_cast<float*>(bytes + 0x64) = base.lifeSpan;
                    }
                }
            }
        }
        ps->worldBound.center = boundCenter;
        ps->worldBound.radius = std::max(ps->worldBound.radius, 6500.0f);
    }
    if (auto* node = obj->AsNode()) {
        for (auto& ch : node->GetChildren()) {
            TuneDragonBreathParticles(ch.get(), projID, reachMult, minRelSpeed, fwdSpd, stripGrav, boundCenter, a_zeroInherit, a_sizeMult, depth + 1);
        }
    }
}

void UpdateNodeTransformsOnly(RE::NiAVObject* obj, RE::NiUpdateData& ud, int depth = 0) {
    if (!obj || depth > 32) return;
    if (netimmerse_cast<RE::NiParticleSystem*>(obj)) return;
    obj->UpdateWorldData(&ud);
    if (auto* node = obj->AsNode()) {
        for (auto& ch : node->GetChildren()) {
            UpdateNodeTransformsOnly(ch.get(), ud, depth + 1);
        }
    }
}

float ClampLandedBreathYaw(RE::TESObjectREFR* a_shooter, const Shared& sh, float a_yaw) {
    if (!a_shooter || sh.mode != Mode::kLanded || sh.dragonID == 0 || a_shooter->GetFormID() != sh.dragonID) return a_yaw;
    const float lim = clampf(Cfg().landedBreathConeDeg, 5.0f, 180.0f) * kDeg;

    float head = a_shooter->GetAngleZ();
    RE::NiPoint3 tip{}, ax{};
    if (MouthPoint(a_shooter, tip, &ax) && std::hypot(ax.x, ax.y) > 0.05f) head = std::atan2(ax.x, ax.y);
    return head + clampf(wrapPi(a_yaw - head), -lim, lim);
}

bool ComputeDragonFlameAim(RE::FlameProjectile* p, const Shared& sh, RE::NiPoint3& outMouth, float& outX, float& outZ,
                           BreathMode& outMode, RE::NiPoint3* a_outRaw = nullptr, float a_dt = 0.0f) {
    if (!p || sh.dragonID == 0) return false;
    auto shooter = p->GetProjectileRuntimeData().shooter.get();
    if (!shooter || shooter->GetFormID() != sh.dragonID) return false;

    if (!Flight::Get().ControlEnabled()) return false;
    outMode = RememberFlameMode(p->GetFormID(), sh.breathMode);
    const RE::NiPoint3 target = (outMode == BreathMode::kDownward && Finite(sh.downAimPoint)) ? sh.downAimPoint : sh.aimPoint;

    const auto refuse = [&](const char* why) {
        static std::atomic<int> logged{0};
        if (Cfg().logProbe && logged.fetch_add(1) < 20)
            spdlog::info("Breath aim refused for flame {:08X} ({}, mode {}, living {:.2f} s) - the game's own direction stays", p->GetFormID(), why,
                         static_cast<int>(outMode), p->GetProjectileRuntimeData().livingTime);
        return false;
    };
    if (!Finite(target)) return refuse("no aim point");
    RE::NiPoint3 snout{};
    if (!MouthPoint(shooter.get(), outMouth, &snout) || !Finite(outMouth)) {
        outMouth = p->GetPosition();
        snout = {};
    }
    if (a_outRaw) *a_outRaw = outMouth;
    const auto& c = Cfg();

    const bool follow = c.breathFollowMouth && sh.mode != Mode::kLanded;
    if (follow) outMouth += PredictMouthLag(sh, clampf(a_dt > 0.0f ? a_dt : RE::GetSecondsSinceLastFrame(), 0.0f, 0.1f));
    const float dx = target.x - outMouth.x;
    const float dy = target.y - outMouth.y;
    const float dz = target.z - outMouth.z;
    const float h = std::hypot(dx, dy);
    if (h < 1.0f && std::abs(dz) < 1.0f) return refuse("aim point at the mouth");
    outZ = ClampLandedBreathYaw(shooter.get(), sh, std::atan2(dx, dy));
    outX = -std::atan2(dz, h);
    if (!std::isfinite(outX) || !std::isfinite(outZ)) return refuse("non-finite angle");

    if (sh.mode != Mode::kLanded && outMode == BreathMode::kAimed && c.flightBreathConeDeg < 179.5f && snout.Length() > 0.5f) {
        RE::NiPoint3 d{std::sin(outZ) * std::cos(outX), std::cos(outZ) * std::cos(outX), -std::sin(outX)};
        if (ClampToCone(d, snout, clampf(c.flightBreathConeDeg, 5.0f, 180.0f) * kDeg)) {
            outZ = std::atan2(d.x, d.y);
            outX = -std::atan2(d.z, std::hypot(d.x, d.y));
            if (!std::isfinite(outX) || !std::isfinite(outZ)) return false;
            ++g_flameProbe.coneClamped;
        }
    }
    if (!follow) {
        const RE::NiPoint3 dir{std::sin(outZ) * std::cos(outX), std::cos(outZ) * std::cos(outX), -std::sin(outX)};
        const float fwdSpd = Finite(sh.vel) ? std::max(0.0f, sh.vel.Dot(dir)) : 0.0f;
        outMouth = outMouth + dir * std::clamp(fwdSpd * 0.045f, 0.0f, 180.0f);
    }
    return true;
}

constexpr float kStrayCos = 0.6428f;
inline bool StrayFromStream(const RE::NiPoint3& v, const RE::NiPoint3& dir, float& sp3) {
    sp3 = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (!(sp3 > 200.0f) || !(sp3 < 100000.0f)) return false;
    return (v.x * dir.x + v.y * dir.y + v.z * dir.z) / sp3 < kStrayCos;
}

inline bool NearStart(const RE::NiPoint3& p, const RE::NiPoint3& s, float sp, float age, float slack) {
    const float dx = p.x - s.x, dy = p.y - s.y, dz = p.z - s.z;
    const float lim = sp * std::max(0.0f, age) + slack;
    return dx * dx + dy * dy + dz * dz < lim * lim;
}

inline float MarkTolerance(float dt) { return std::clamp(0.5f * dt, 0.004f, 0.02f); }

struct StrayState {
    RE::ObjectRefHandle flame[4];
    double flameAt[4]{-1.0, -1.0, -1.0, -1.0};
    RE::NiPoint3 start{}, dir{};
    float dt = 0.0f;
    double at = -1.0;
};
std::mutex g_strayMutex;
StrayState g_stray;

std::atomic<std::uint32_t> g_currentFlame{0};
bool IsCurrentFlame(RE::Projectile* p) {
    const std::uint32_t cur = g_currentFlame.load();
    return cur == 0 || (p && p->GetHandle().native_handle() == cur);
}

struct FireballProbe {
    RE::ObjectRefHandle h;
    RE::NiPoint3 origin{};
    int pictures = 0;
    RE::NiPoint3 lastSet{};
    bool hold = false;
    bool log = false;
};
std::mutex g_fbMutex;
FireballProbe g_fb[4];
std::atomic<int> g_fbNoted{0};

void NoteFireballLaunch(RE::Projectile* p, const RE::NiPoint3& a_origin) {
    if (!p) return;
    const RE::ObjectRefHandle h = p->GetHandle();
    const bool log = Cfg().logProbe && g_fbNoted.load() < 12;
    std::lock_guard l(g_fbMutex);
    for (auto& sl : g_fb) {
        if (sl.pictures > 0) continue;
        sl.h = h;
        sl.origin = a_origin;
        sl.lastSet = a_origin;
        sl.hold = true;
        sl.log = log;
        sl.pictures = 6;
        if (log) ++g_fbNoted;
        return;
    }
}

std::mutex g_flameSoundMutex;
struct FlameSound {
    RE::BSSoundHandle h;
    double at;
};
std::vector<FlameSound> g_flameSounds;
std::uint32_t g_flameSoundsDone[32]{};
int g_flameSoundsDoneAt = 0;
std::atomic<int> g_flameSoundsMuted{0};
std::uint32_t g_flameSoundsMutedIds[64]{};
int g_flameSoundsMutedAt = 0;
void MuteFlameSound(RE::Projectile* p) {
    if (!p) return;
    auto& snd = p->GetProjectileRuntimeData().sndHandle;
    if (!snd.IsValid()) return;

    std::lock_guard l(g_flameSoundMutex);
    for (auto id : g_flameSoundsDone)
        if (id != 0 && id == snd.soundID) return;
    if (Flight::Get().PluginBreathLoop()) {
        bool muted = false;
        for (auto id : g_flameSoundsMutedIds) muted |= id == snd.soundID;
        if (!muted && snd.soundID != 0) {
            snd.SetVolume(0.0f);
            snd.Stop();
            g_flameSoundsMutedIds[g_flameSoundsMutedAt] = snd.soundID;
            g_flameSoundsMutedAt = (g_flameSoundsMutedAt + 1) % 64;
        }
    }
    for (auto& x : g_flameSounds)
        if (x.h.soundID == snd.soundID) return;
    g_flameSounds.push_back({snd, FxClock()});
    if (g_flameSounds.size() > 16) {
        auto& f = g_flameSounds.front();
        if (f.h.IsValid()) Flight::Get().ReleaseBreathSound(f.h, false, FxClock() - f.at, 50);
        g_flameSounds.erase(g_flameSounds.begin());
    }
    const int n = ++g_flameSoundsMuted;
    if (n <= 3 || n % 50 == 0)
        spdlog::info("Breath: flame {:08X} plays its own copy of the breath loop at the mouth (sound {}) - muted, the plugin's camera copy plays instead; {} so far",
                     p->GetFormID(), snd.soundID, n);
}
std::atomic<int> g_strayCaught{0}, g_strayPoseOff{0};
void NoteStrayFlame(RE::TESObjectREFR* a_flame, const RE::NiPoint3& a_start, float a_wantX, float a_wantZ, float a_dt) {
    if (!a_flame) return;
    const RE::ObjectRefHandle h = a_flame->GetHandle();
    const RE::NiPoint3 dir{std::sin(a_wantZ) * std::cos(a_wantX), std::cos(a_wantZ) * std::cos(a_wantX), -std::sin(a_wantX)};
    const double now = FxClock();
    std::lock_guard l(g_strayMutex);
    int slot = -1;
    for (int i = 0; i < 4; ++i)
        if (g_stray.flame[i] == h) slot = i;
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < 4; ++i)
            if (g_stray.flameAt[i] < g_stray.flameAt[slot]) slot = i;
        g_stray.flame[slot] = h;
    }
    g_stray.flameAt[slot] = now;
    g_stray.start = a_start;
    g_stray.dir = dir;
    g_stray.dt = a_dt;
    g_stray.at = now;
}

}

void MeasureBreathMouth(RE::Actor* a_dragon, const RE::NiPoint3& a_vel) {
    RE::NiPoint3 raw, used;
    float dt = 0.0f;
    {
        std::lock_guard l(g_mouthLagMutex);
        if (!g_mouthLag.pending) return;
        g_mouthLag.pending = false;
        raw = g_mouthLag.raw;
        used = g_mouthLag.used;
        dt = g_mouthLag.dt;
    }
    RE::NiPoint3 drawn{}, snout{};
    if (!a_dragon || !MouthPoint(a_dragon, drawn, &snout) || !Finite(drawn) || !Finite(raw)) return;
    const RE::NiPoint3 lag = drawn - raw;
    const float ll = lag.Length();
    if (!std::isfinite(ll) || ll > 1500.0f) return;
    const RE::NiPoint3 miss = lag - used;
    std::lock_guard l(g_mouthLagMutex);
    auto& m = g_mouthLag;
    m.last = lag;
    m.lastDt = dt;
    m.lastAt = FxClock();
    const float v2 = a_vel.x * a_vel.x + a_vel.y * a_vel.y + a_vel.z * a_vel.z;
    if (v2 > 300.0f * 300.0f && dt > 1e-4f && Finite(a_vel)) {
        const float f = lag.Dot(a_vel) / (v2 * dt);
        if (std::isfinite(f)) m.frames = std::clamp(m.frames * 0.9f + f * 0.1f, 0.0f, 3.0f);
    }
    m.lagMax = std::max(m.lagMax, ll);
    m.errMax = std::max(m.errMax, miss.Length());
    m.behindMax = std::max(m.behindMax, miss.Dot(snout));
    ++m.n;
}

std::string TakeBreathMouthProbe() {
    std::lock_guard l(g_mouthLagMutex);
    auto& m = g_mouthLag;
    std::string s = m.n > 0 ? std::format("mouth(lag={:.0f} miss={:.0f} behind={:.0f} frames={:.2f} n={})", m.lagMax, m.errMax, m.behindMax, m.frames, m.n)
                            : std::format("mouth(n=0 frames={:.2f})", m.frames);
    m.lagMax = m.errMax = 0.0f;
    m.behindMax = -1e9f;
    m.n = 0;
    return s;
}

void ResetBreathState() {
    g_currentFlame = 0;
    g_jawAng = 0.0f;
    g_jawApplied = false;
    {
        std::lock_guard l(g_fbMutex);
        for (auto& sl : g_fb) sl.pictures = 0;
    }
    g_wadeClearedFor = 0;
    {
        std::lock_guard l(g_headMutex);
        g_headRoot.reset();
        g_headBone.reset();
        g_headMag.reset();
        g_lipL.reset();
        g_lipR.reset();
        g_jaw.reset();
    }
    {
        std::lock_guard l(g_strayMutex);
        g_stray = {};
    }
    std::lock_guard l(g_mouthLagMutex);
    const float frames = g_mouthLag.frames;
    g_mouthLag = {};
    g_mouthLag.frames = frames;
}

namespace {
RE::NiMatrix3 BuildFlameMatrix(float wantZ, float wantX) {
    RE::NiMatrix3 rot{};
    rot.EulerAnglesToAxesZXY(wantX, 0.0f, wantZ);
    static std::atomic<bool> checked{false};
    if (REL::Module::IsAE() && !checked.exchange(true)) {
        using FromEuler_t = void (*)(RE::NiMatrix3&, float, float, float);
        static REL::Relocation<FromEuler_t> gameFromEuler{REL::ID(70225)};
        RE::NiMatrix3 g{};
        gameFromEuler(g, wantZ, 0.0f, wantX);
        float worst = 0.0f;
        for (int r = 0; r < 3; ++r)
            for (int k = 0; k < 3; ++k) worst = std::max(worst, std::fabs(g.entry[r][k] - rot.entry[r][k]));
        spdlog::info("Flame matrix check (AE 70225 vs our own, yaw {:.1f} pitch {:.1f}): largest difference {:.6f}{}", wantZ / kDeg,
                     wantX / kDeg, worst, worst < 1e-4f ? " - identical" : " - DIFFERENT");
    }
    return rot;
}

RE::NiAVObject* FindBreathEmitter(RE::NiAVObject* o, int depth = 0) {
    if (!o || depth > 24) return nullptr;
    if (const char* n = o->name.c_str()) {
        std::string low = n;
        for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (low.find("emitter") != std::string::npos) return o;
    }
    if (auto* node = o->AsNode())
        for (auto& ch : node->GetChildren())
            if (auto* f = FindBreathEmitter(ch.get(), depth + 1)) return f;
    return nullptr;
}

int HideBreathAddonNodes(RE::NiAVObject* o, int depth = 0) {
    if (!o || depth > 24) return 0;
    int n = 0;
    if (const char* nm = o->name.c_str(); nm && _strnicmp(nm, "AddOnNode", 9) == 0) {
        o->local.scale = 0.001f;
        o->SetAppCulled(true);
        ++n;
    }
    if (auto* node = o->AsNode())
        for (auto& ch : node->GetChildren()) n += HideBreathAddonNodes(ch.get(), depth + 1);
    return n;
}
RE::NiAVObject* FirstWorldSystemParent(RE::NiAVObject* o, int depth = 0) {
    if (!o || depth > 24) return nullptr;
    if (auto* ps = netimmerse_cast<RE::NiParticleSystem*>(o); ps && ps->isWorldspace) return ps->parent;
    if (auto* node = o->AsNode())
        for (auto& ch : node->GetChildren())
            if (auto* f = FirstWorldSystemParent(ch.get(), depth + 1)) return f;
    return nullptr;
}

RE::NiPoint3 ApplyDragonFlamePose(RE::FlameProjectile* p, const Shared& sh, BreathMode mode, const RE::NiPoint3& mouth,
                                  float wantX, float wantZ, bool update3D) {
    RE::NiPoint3 start = mouth;
    const Config c = CfgSnapshot();
    const bool downward = (mode == BreathMode::kDownward);
    p->data.angle.x = wantX;
    p->data.angle.y = 0.0f;
    p->data.angle.z = wantZ;
    p->data.location = mouth;
    auto& rt = p->GetProjectileRuntimeData();
    const RE::NiPoint3 dir{std::sin(wantZ) * std::cos(wantX), std::cos(wantZ) * std::cos(wantX), -std::sin(wantX)};
    const float fwdSpd = (c.projectileInheritSpeed && Finite(sh.vel)) ? std::max(0.0f, sh.vel.Dot(dir)) : 0.0f;
    const float reachMult = downward ? std::clamp(c.downBreathSpeed / 1000.0f, 1.8f, 5.0f)
                                     : std::clamp(c.breathSpeedMult * 1.15f, 1.5f, 6.0f);
    const float minRelSpd = downward ? std::max(2400.0f, c.downBreathSpeed)
                                     : std::max(2400.0f, c.breathMinSpeed * 0.80f);
    const auto* pb = p->GetProjectileBase();
    const float baseSpd = (pb && pb->data.speed > 1.0f) ? pb->data.speed : 1500.0f;
    const float relSpd = downward ? std::max(1500.0f, c.downBreathSpeed)
                                  : std::max(baseSpd * reachMult, c.breathMinSpeed);
    const float spd = relSpd + fwdSpd;
    rt.linearVelocity = dir * spd;
    rt.velocity = dir * spd;

    const float baseRange = (pb && pb->data.range > 100.0f) ? pb->data.range : 2500.0f;
    rt.range = std::clamp(std::max(baseRange * reachMult, 6500.0f) + fwdSpd * 0.60f, 4500.0f, 12000.0f);
    const RE::NiMatrix3 rot = BuildFlameMatrix(wantZ, wantX);
    rt.unk0A8.rotate = rot;
    if (update3D) {
        if (auto* r3 = p->Get3D()) {
            r3->local.rotate = rot;
            r3->local.translate = mouth;
            if (sh.breathMode != BreathMode::kNone) {
                KeepBreathControllersLooping(r3);
            }
            const RE::NiPoint3 boundCenter = mouth + dir * 1800.0f;

            const double fadeAge = BreathFadeAge(p->GetFormID());
            const float sizeMult = fadeAge < 0.0 ? 1.0f : (c.breathFadeTime > 0.01f ? clampf(1.0f - static_cast<float>(fadeAge) / c.breathFadeTime, 0.0f, 1.0f) : 0.0f);
            SmoothFireBreathJet(p, r3);
            TuneDragonBreathParticles(r3, p->GetFormID(), reachMult, minRelSpd, c.breathInheritMouth ? 0.0f : fwdSpd,
                                      c.breathNoGravity || downward, boundCenter, c.breathInheritMouth, sizeMult);
            if (c.breathNoHeadSmoke) {
                const int hidden = HideBreathAddonNodes(r3);
                static std::atomic<int> logged{0};
                if (hidden > 0 && logged.fetch_add(1) < 2) spdlog::info("Breath: {} addon smoke node(s) on flame {:08X} hidden (shrunk and culled)", hidden, p->GetFormID());
            }

            RE::NiUpdateData ud{};
            UpdateNodeTransformsOnly(r3, ud);

            if (c.breathEmitterOnMouth) {
                RE::NiAVObject* em = FindBreathEmitter(r3);
                if (!em) em = FirstWorldSystemParent(r3);
                if (em && em != r3) {
                    const RE::NiPoint3 want = mouth + dir * c.breathEmitForward;
                    const RE::NiPoint3 off = em->world.translate - r3->world.translate;
                    if (Finite(off) && Finite(want) && off.Length() < 300.0f) {
                        r3->local.translate = want - off;
                        UpdateNodeTransformsOnly(r3, ud);
                        start = em->world.translate;
                        static std::atomic<int> logged{0};
                        if (logged.fetch_add(1) < 2)
                            spdlog::info("Breath jet emitter '{}' at ({:.0f},{:.0f},{:.0f}) from the projectile's origin: put {:.0f} units ahead of the upper lip",
                                         em->name.c_str() ? em->name.c_str() : "", off.x, off.y, off.z, c.breathEmitForward);
                    }
                }
            }
            r3->worldBound.center = boundCenter;
            r3->worldBound.radius = std::max(r3->worldBound.radius, 5500.0f);
            if (sh.breathMode != BreathMode::kNone) {
                if (auto* fn = r3->AsFadeNode()) {
                    fn->GetRuntimeData().currentFade = 1.0f;
                }
            }
        }
    }
    return start;
}

struct ParticleSums {
    RE::NiPoint3 pos{}, vel{};
    int n = 0, young = 0;
};

bool SumParticlesRaw(const RE::NiPoint3* positions, const RE::NiParticleInfo* info, int count, const RE::NiTransform* toWorld, ParticleSums* out) {
    __try {
        for (int i = 0; i < count; ++i) {
            RE::NiPoint3 p = positions[i];
            RE::NiPoint3 v = info ? info[i].velocity : RE::NiPoint3{};
            if (toWorld) {
                const auto& m = toWorld->rotate;
                const RE::NiPoint3 q{m.entry[0][0] * p.x + m.entry[0][1] * p.y + m.entry[0][2] * p.z,
                                     m.entry[1][0] * p.x + m.entry[1][1] * p.y + m.entry[1][2] * p.z,
                                     m.entry[2][0] * p.x + m.entry[2][1] * p.y + m.entry[2][2] * p.z};
                p = toWorld->translate + q * toWorld->scale;
                v = RE::NiPoint3{m.entry[0][0] * v.x + m.entry[0][1] * v.y + m.entry[0][2] * v.z,
                                 m.entry[1][0] * v.x + m.entry[1][1] * v.y + m.entry[1][2] * v.z,
                                 m.entry[2][0] * v.x + m.entry[2][1] * v.y + m.entry[2][2] * v.z};
            }
            out->pos += p;
            ++out->n;
            if (info && info[i].age < 0.12f) {
                out->vel += v;
                ++out->young;
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void ProbeParticles(RE::NiAVObject* obj, ParticleSums& sums, int& systems, int& worldSpace, int depth = 0) {
    if (!obj || depth > 32) return;
    if (auto* ps = netimmerse_cast<RE::NiParticleSystem*>(obj)) {
        ++systems;
        if (ps->isWorldspace) ++worldSpace;
        if (auto* pd = ps->particleData.get(); pd && pd->positions) {
            const int n = std::min<int>(pd->numVertices, pd->maxNumVertices);
            auto* psd = pd;
            if (n > 0 && n < 4096) SumParticlesRaw(pd->positions, psd ? psd->particleInfo : nullptr, n, ps->isWorldspace ? nullptr : &ps->world, &sums);
        }
    }
    if (auto* node = obj->AsNode())
        for (auto& ch : node->GetChildren()) ProbeParticles(ch.get(), sums, systems, worldSpace, depth + 1);
}

void AzEl(const RE::NiPoint3& v, std::atomic<float>& az, std::atomic<float>& el) {
    const float l = v.Length();
    if (!(l > 1e-4f) || !Finite(v)) return;
    az = std::atan2(v.x, v.y) / kDeg;
    el = std::asin(clampf(v.z / l, -1.0f, 1.0f)) / kDeg;
}

struct SysStat {
    int n = 0, young = 0, above = 0, behind = 0;
    float yf = 0, yu = 0, yr = 0, af = 0, au = 0, maxU = -1e9f;
};
bool SysStatRaw(const RE::NiPoint3* pos, const RE::NiParticleInfo* info, int count, const RE::NiPoint3* m, const RE::NiPoint3* f, const RE::NiPoint3* u,
                const RE::NiPoint3* r, SysStat* st) {
    __try {
        for (int i = 0; i < count; ++i) {
            const float dx = pos[i].x - m->x, dy = pos[i].y - m->y, dz = pos[i].z - m->z;
            const float df = dx * f->x + dy * f->y + dz * f->z;
            const float du = dx * u->x + dy * u->y + dz * u->z;
            const float dr = dx * r->x + dy * r->y + dz * r->z;
            if (!std::isfinite(df) || !std::isfinite(du) || !std::isfinite(dr)) continue;
            ++st->n;
            st->af += df;
            st->au += du;
            if (du > st->maxU) st->maxU = du;
            if (du > 60.0f && df < 150.0f) ++st->above;
            if (df < -60.0f) ++st->behind;
            if (info[i].age < 0.3f) {
                ++st->young;
                st->yf += df;
                st->yu += du;
                st->yr += dr;
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void CollectSystems(RE::NiAVObject* o, std::vector<RE::NiParticleSystem*>& out, int depth = 0) {
    if (!o || depth > 24) return;
    if (auto* ps = netimmerse_cast<RE::NiParticleSystem*>(o)) out.push_back(ps);
    if (auto* node = o->AsNode())
        for (auto& ch : node->GetChildren()) CollectSystems(ch.get(), out, depth + 1);
}
void ProbeBreathSystems(RE::FlameProjectile* p, const RE::NiPoint3& a_start) {
    static double s_last = -1.0;
    const double now = FxClock();
    if (now - s_last < 0.5) return;
    auto* r3 = p->Get3D();
    auto shooter = p->GetProjectileRuntimeData().shooter.get();
    RE::NiPoint3 mp{}, f{};
    if (!r3 || !shooter || !MouthPoint(shooter.get(), mp, &f)) return;
    s_last = now;
    RE::NiPoint3 r{f.y, -f.x, 0.0f};
    r = r / std::max(r.Length(), 1e-3f);
    const RE::NiPoint3 u{r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x};
    std::vector<RE::NiParticleSystem*> systems;
    CollectSystems(r3, systems);
    std::string line;
    for (auto* ps : systems) {
        SysStat st{};
        auto* pd = ps->particleData.get();
        auto* psd = pd;
        const int n = pd ? std::min<int>(pd->numVertices, pd->maxNumVertices) : 0;
        if (psd && psd->particleInfo && pd->positions && n > 0 && n < 4096) SysStatRaw(pd->positions, psd->particleInfo, n, &a_start, &f, &u, &r, &st);
        const float yn = std::max(1, st.young), an = std::max(1, st.n);
        line += std::format("{}{} n={} young={} youngAt(f {:.0f} u {:.0f} r {:.0f}) all(f {:.0f} u {:.0f}) maxUp {:.0f} aboveHead {} behindStart {} | ",
                            ps->name.c_str() ? ps->name.c_str() : "?", ps->isWorldspace ? "" : " (LOCAL)", st.n, st.young, st.yf / yn, st.yu / yn,
                            st.yr / yn, st.af / an, st.au / an, st.n ? st.maxU : 0.0f, st.above, st.behind);
    }
    spdlog::info("Breath systems of flame {:08X} (from the stream's start: f = along the snout, u = up from the head, r = right): {}", p->GetFormID(), line);
}

void ProbeFlame(RE::FlameProjectile* p, const RE::NiPoint3& mouth, float wantX, float wantZ, float expIn) {
    auto& fp = g_flameProbe;
    ++fp.ticks;
    if (fp.lastId.exchange(p->GetFormID()) != p->GetFormID()) ++fp.idChanges;
    fp.expIn = expIn;
    fp.living = p->GetProjectileRuntimeData().livingTime;
    fp.wantAz = wantZ / kDeg;
    fp.wantEl = -wantX / kDeg;
    auto* r3 = p->Get3D();
    if (!r3) return;
    const auto& m = r3->world.rotate;
    AzEl(RE::NiPoint3{m.entry[0][1], m.entry[1][1], m.entry[2][1]}, fp.nodeYAz, fp.nodeYEl);
    AzEl(RE::NiPoint3{m.entry[0][2], m.entry[1][2], m.entry[2][2]}, fp.nodeZAz, fp.nodeZEl);
    ParticleSums sums;
    int systems = 0, worldSpace = 0;
    ProbeParticles(r3, sums, systems, worldSpace);
    fp.systems = systems;
    fp.worldSpace = worldSpace;
    fp.particles = sums.n;
    fp.young = sums.young;
    if (sums.n > 0) {
        const RE::NiPoint3 c = sums.pos / static_cast<float>(sums.n) - mouth;
        AzEl(c, fp.cloudAz, fp.cloudEl);
        fp.cloudDist = c.Length();
    }
    if (sums.young > 0) {
        const RE::NiPoint3 v = sums.vel / static_cast<float>(sums.young);
        AzEl(v, fp.velAz, fp.velEl);
        fp.velSpeed = v.Length();
    }
}

REL::Relocation<float (*)(RE::FlameProjectile*)> g_flameGetGravity;
float FlameGetGravity(RE::FlameProjectile* p) {
    if (p && IsNoGrav(p->GetFormID())) return 0.0f;
    return g_flameGetGravity(p);
}

REL::Relocation<void (*)(RE::FlameProjectile*)> g_flameHandle3D;

void FlameHandle3DLoaded(RE::FlameProjectile* p) {
    if (!p) {
        g_flameHandle3D(p);
        return;
    }
    const Shared sh = Flight::Get().GetShared();
    RE::NiPoint3 mouth{};
    float wantX = 0.0f, wantZ = 0.0f;
    BreathMode mode = BreathMode::kAimed;
    if (ComputeDragonFlameAim(p, sh, mouth, wantX, wantZ, mode)) {
        TrackNoGrav(p->GetFormID());
        ApplyDragonFlamePose(p, sh, mode, mouth, wantX, wantZ, p->Get3D() != nullptr);
        RE::NiNode* fireNode = p->GetFireNode();
        RE::NiMatrix3 savedRot{};
        RE::NiPoint3 savedPos{};
        if (fireNode) {
            savedRot = fireNode->world.rotate;
            savedPos = fireNode->world.translate;
            fireNode->world.rotate = BuildFlameMatrix(wantZ, wantX);
            fireNode->world.translate = mouth;
        }
        g_flameHandle3D(p);
        if (fireNode) {
            fireNode->world.rotate = savedRot;
            fireNode->world.translate = savedPos;
        }
        const RE::NiPoint3 start = ApplyDragonFlamePose(p, sh, mode, mouth, wantX, wantZ, true);
        MuteFlameSound(p);
        NoteStrayFlame(p, start, wantX, wantZ, clampf(RE::GetSecondsSinceLastFrame(), 0.005f, 0.1f));
        MarkNoGravStripped(p->GetFormID());
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 3) spdlog::info("Breath: new flame {:08X} aimed before its 3D was set up (fire node {})", p->GetFormID(), fireNode ? "pointed our way" : "none");
        return;
    }
    g_flameHandle3D(p);
    bool needs = false;
    if (IsNoGrav(p->GetFormID(), &needs)) {
        if (auto* r = p->Get3D()) {
            StripParticleGravity(r);
            MarkNoGravStripped(p->GetFormID());
        }
    }
}

REL::Relocation<void (*)(RE::FlameProjectile*)> g_flameProcess3D;
void FlameProcess3D(RE::FlameProjectile* p) {
    if (!p) {
        g_flameProcess3D(p);
        return;
    }
    const Shared sh = Flight::Get().GetShared();
    RE::NiPoint3 mouth{};
    float wantX = 0.0f, wantZ = 0.0f;
    BreathMode mode = BreathMode::kAimed;
    RE::NiPoint3 rawMouth{};
    const bool ours = ComputeDragonFlameAim(p, sh, mouth, wantX, wantZ, mode, &rawMouth);
    if (ours) NoteBreathMouth(rawMouth, mouth - rawMouth, clampf(RE::GetSecondsSinceLastFrame(), 0.0f, 0.1f));
    RE::NiNode* fireNode = ours ? p->GetFireNode() : nullptr;
    RE::NiMatrix3 savedRot{};
    RE::NiPoint3 savedPos{};
    if (fireNode) {
        savedRot = fireNode->world.rotate;
        savedPos = fireNode->world.translate;
        fireNode->world.rotate = BuildFlameMatrix(wantZ, wantX);
        fireNode->world.translate = mouth;
    }
    g_flameProcess3D(p);
    if (fireNode) {
        fireNode->world.rotate = savedRot;
        fireNode->world.translate = savedPos;
    }
    if (ours) {
        ApplyDragonFlamePose(p, sh, mode, mouth, wantX, wantZ, true);
    }
}

REL::Relocation<void (*)(RE::FlameProjectile*, float)> g_flameUpdateImpl;

struct SmearSeen {
    std::uint32_t sig[768];
    int n = 0;
};
inline std::uint32_t ParticleSig(const RE::NiParticleInfo& pi) {
    std::uint32_t bx, by, bz, bl;
    std::memcpy(&bx, &pi.velocity.x, 4);
    std::memcpy(&by, &pi.velocity.y, 4);
    std::memcpy(&bz, &pi.velocity.z, 4);
    std::memcpy(&bl, &pi.lifespan, 4);
    const std::uint32_t sg = bx * 2654435761u ^ ((by << 13) | (by >> 19)) * 40503u ^ ((bz << 7) | (bz >> 25)) ^ bl * 2246822519u;
    return sg ? sg : 1;
}

bool SmearRaw(RE::NiPoint3* positions, RE::NiParticleInfo* info, int count, float dt, const RE::NiPoint3* mouth, const RE::NiPoint3* dir,
              float* phase, float a_lead, int* moved, const RE::NiPoint3* a_addVel, bool a_spread, int* a_inherited, bool a_killAgainst,
              int* a_killed, const RE::NiPoint3* a_mouthVel, float a_markDt) {
    __try {
        for (int i = 0; i < count; ++i) {
            const float age = info[i].age;
            if (!(age >= 0.0f && age <= 0.25f)) continue;
            const float birth = info[i].lastUpdate - age;
            float mark = 0.0f;
            std::memcpy(&mark, &info[i].pad1C, sizeof(float));
            if (std::isfinite(mark) && std::isfinite(birth) && std::fabs(mark - birth) < MarkTolerance(a_markDt)) continue;
            std::memcpy(&info[i].pad1C, &birth, sizeof(float));
            const RE::NiPoint3 v = info[i].velocity;
            {
                const float spv = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
                const float addL = a_mouthVel ? std::sqrt(a_mouthVel->x * a_mouthVel->x + a_mouthVel->y * a_mouthVel->y + a_mouthVel->z * a_mouthVel->z) * dt : 0.0f;

                if (std::isfinite(spv) && std::isfinite(addL) && !NearStart(positions[i], *mouth, spv, age, 1000.0f + addL)) continue;
            }
            float sp3 = 0.0f;
            if (a_killAgainst && StrayFromStream(v, *dir, sp3)) {
                info[i].velocity = RE::NiPoint3{dir->x * sp3, dir->y * sp3, dir->z * sp3};
                const float along = sp3 * std::max(0.0f, age);

                const RE::NiPoint3 b0 = a_mouthVel ? RE::NiPoint3{mouth->x - a_mouthVel->x * dt, mouth->y - a_mouthVel->y * dt, mouth->z - a_mouthVel->z * dt} : *mouth;
                positions[i] = RE::NiPoint3{b0.x + dir->x * along, b0.y + dir->y * along, b0.z + dir->z * along};
                ++*a_killed;
            }
            const RE::NiPoint3 vNow = info[i].velocity;
            if (a_addVel) {
                const float catchUp = std::clamp(age, 0.0f, 0.10f);
                positions[i].x += a_addVel->x * catchUp;
                positions[i].y += a_addVel->y * catchUp;
                positions[i].z += a_addVel->z * catchUp;
                info[i].velocity.x += a_addVel->x;
                info[i].velocity.y += a_addVel->y;
                info[i].velocity.z += a_addVel->z;
                ++*a_inherited;
            }
            if (!a_spread) continue;
            const float sp = std::sqrt(vNow.x * vNow.x + vNow.y * vNow.y + vNow.z * vNow.z);
            if (!(sp > 600.0f) || !(sp < 40000.0f)) continue;
            *phase += 0.61803399f;
            if (*phase >= 1.0f) *phase -= 1.0f;

            const float dtSpread = std::min(dt, 0.04f);
            const float D = sp * dtSpread;

            const RE::NiPoint3 m0 = *mouth;
            const float s = (positions[i].x - m0.x) * dir->x + (positions[i].y - m0.y) * dir->y + (positions[i].z - m0.z) * dir->z;

            if (s > std::min(a_lead * D + 150.0f, 600.0f)) continue;
            const float sPred = s + a_lead * D;
            float shift = sPred > 0.3f * D ? (*phase - 1.0f) * sPred : *phase * D;

            const float minShift = -s - 0.85f * a_lead * D;
            if (shift < minShift) shift = minShift;
            const float tt = shift / sp;
            positions[i].x += vNow.x * tt;
            positions[i].y += vNow.y * tt;
            positions[i].z += vNow.z * tt;
            ++*moved;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int SmearBreath(RE::NiAVObject* obj, float dt, const RE::NiPoint3& mouth, const RE::NiPoint3& dir, float& phase, float a_lead,
                const RE::NiPoint3* a_addVel, bool a_spread, int& a_inherited, bool a_killAgainst, int& a_killed, const RE::NiPoint3* a_mouthVel,
                float a_markDt, int depth = 0) {
    if (!obj || depth > 32) return 0;
    int moved = 0;
    if (auto* ps = netimmerse_cast<RE::NiParticleSystem*>(obj)) {
        if (ps->isWorldspace) {
            if (auto* pd = ps->particleData.get(); pd && pd->positions) {
                const int n = std::min<int>(pd->numVertices, pd->maxNumVertices);
                auto* psd = pd;
                if (psd && psd->particleInfo && n > 0 && n < 4096)
                    SmearRaw(pd->positions, psd->particleInfo, n, dt, &mouth, &dir, &phase, a_lead, &moved, a_addVel, a_spread, &a_inherited, a_killAgainst,
                             &a_killed, a_mouthVel, a_markDt);
            }
        }
    }
    if (auto* node = obj->AsNode())
        for (auto& ch : node->GetChildren())
            moved += SmearBreath(ch.get(), dt, mouth, dir, phase, a_lead, a_addVel, a_spread, a_inherited, a_killAgainst, a_killed, a_mouthVel, a_markDt,
                                 depth + 1);
    return moved;
}

bool CatchStrayRaw(RE::NiPoint3* positions, RE::NiParticleInfo* info, int count, const RE::NiPoint3* start, const RE::NiPoint3* dir, float a_maxAge,
                   float a_tol, int* caught) {
    __try {
        for (int i = 0; i < count; ++i) {
            const float age = info[i].age;
            if (!(age >= 0.0f && age <= a_maxAge)) continue;
            const float birth = info[i].lastUpdate - age;
            float mark = 0.0f;
            std::memcpy(&mark, &info[i].pad1C, sizeof(float));
            if (std::isfinite(mark) && std::isfinite(birth) && std::fabs(mark - birth) < a_tol) continue;
            float sp3 = 0.0f;
            if (!StrayFromStream(info[i].velocity, *dir, sp3) || !NearStart(positions[i], *start, sp3, age, 500.0f)) continue;
            info[i].velocity = RE::NiPoint3{dir->x * sp3, dir->y * sp3, dir->z * sp3};
            const float along = sp3 * age;
            positions[i] = RE::NiPoint3{start->x + dir->x * along, start->y + dir->y * along, start->z + dir->z * along};
            ++*caught;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
int CatchStrayIn(RE::NiAVObject* obj, const RE::NiPoint3& start, const RE::NiPoint3& dir, float a_maxAge, float a_tol, int depth = 0) {
    if (!obj || depth > 32) return 0;
    int caught = 0;
    if (auto* ps = netimmerse_cast<RE::NiParticleSystem*>(obj); ps && ps->isWorldspace) {
        if (auto* pd = ps->particleData.get(); pd && pd->positions) {
            const int n = std::min<int>(pd->numVertices, pd->maxNumVertices);
            auto* psd = pd;
            if (psd && psd->particleInfo && n > 0 && n < 4096) CatchStrayRaw(pd->positions, psd->particleInfo, n, &start, &dir, a_maxAge, a_tol, &caught);
        }
    }
    if (auto* node = obj->AsNode())
        for (auto& ch : node->GetChildren()) caught += CatchStrayIn(ch.get(), start, dir, a_maxAge, a_tol, depth + 1);
    return caught;
}

std::atomic<bool> g_breathLate{true};
struct OrderProbe {
    RE::NiPointer<RE::NiParticlesData> data;
    int idx = -1;
    std::uint32_t sig = 0;
    RE::NiPoint3 pos{}, posPre{};
    float need = 0.0f;
    bool armed = false, decided = false;
    int n = 0, movedPre = 0, movedPost = 0;
};
OrderProbe& g_order = *new OrderProbe();
bool PeekParticle(const RE::NiPoint3* positions, const RE::NiParticleInfo* info, int idx, RE::NiPoint3* pos, std::uint32_t* sig, float* speed, float* age) {
    __try {
        *pos = positions[idx];
        *sig = ParticleSig(info[idx]);
        const RE::NiPoint3 v = info[idx].velocity;
        *speed = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
        *age = info[idx].age;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool ArmOrderProbe(RE::NiAVObject* obj, float dt, int depth = 0) {
    if (!obj || depth > 32) return false;
    if (auto* ps = netimmerse_cast<RE::NiParticleSystem*>(obj); ps && ps->isWorldspace) {
        if (auto* pd = ps->particleData.get(); pd && pd->positions) {
            const int n = std::min<int>(pd->numVertices, pd->maxNumVertices);
            auto* psd = pd;
            if (psd && psd->particleInfo && n > 8 && n < 4096) {
                for (int i = n / 2; i < n && i < n / 2 + 8; ++i) {
                    RE::NiPoint3 p{};
                    std::uint32_t sg = 0;
                    float sp = 0.0f, age = 0.0f;

                    if (!PeekParticle(pd->positions, psd->particleInfo, i, &p, &sg, &sp, &age) || sp < 2000.0f || age < 3.5f * dt) continue;
                    g_order.data = RE::NiPointer<RE::NiParticlesData>(pd);
                    g_order.idx = i;
                    g_order.sig = sg;
                    g_order.pos = p;
                    g_order.need = 0.4f * sp * dt;
                    g_order.armed = true;
                    return true;
                }
            }
        }
    }
    if (auto* node = obj->AsNode())
        for (auto& ch : node->GetChildren())
            if (ArmOrderProbe(ch.get(), dt, depth + 1)) return true;
    return false;
}

void FlameUpdateImpl(RE::FlameProjectile* p, float dt) {
    if (!p) {
        g_flameUpdateImpl(p, dt);
        return;
    }
    const Shared sh = Flight::Get().GetShared();
    RE::NiPoint3 mouth{};
    float wantX = 0.0f, wantZ = 0.0f;
    BreathMode mode = BreathMode::kAimed;
    RE::NiPoint3 rawMouth{};
    const bool ours = ComputeDragonFlameAim(p, sh, mouth, wantX, wantZ, mode, &rawMouth, dt);
    if (ours) NoteBreathMouth(rawMouth, mouth - rawMouth, clampf(dt > 0.0f ? dt : RE::GetSecondsSinceLastFrame(), 0.0f, 0.1f));
    RE::NiNode* fireNode = nullptr;
    RE::NiMatrix3 savedRot{};
    RE::NiPoint3 savedPos{};
    const float expIn = ours ? p->GetFlameRuntimeData().expirationTimer : -1.0f;
    if (ours) {
        TrackNoGrav(p->GetFormID());
        auto& frt = p->GetFlameRuntimeData();
        if (sh.breathMode != BreathMode::kNone && IsCurrentFlame(p)) {
            Flight::Get().NoteFlameUpdate();
            frt.expirationTimer = 0.0f;
            std::lock_guard l(g_fadeMutex);
            g_breathFadeStart.erase(p->GetFormID());
        } else {
            const float fadeT = clampf(Cfg().breathFadeTime, 0.0f, 1.0f);
            bool keep = false;
            if (fadeT > 0.0f) {
                std::lock_guard l(g_fadeMutex);
                const double tNow = FxClock();
                if (g_breathFadeStart.size() > 32) {
                    for (auto it = g_breathFadeStart.begin(); it != g_breathFadeStart.end();) it = tNow - it->second > 5.0 ? g_breathFadeStart.erase(it) : std::next(it);
                }
                const double start = g_breathFadeStart.try_emplace(p->GetFormID(), tNow).first->second;
                keep = tNow - start < fadeT + kBreathTail;
            }
            frt.expirationTimer = keep ? 0.0f : std::max(frt.expirationTimer, 0.15f);
        }

        if (frt.expirationTimer > 0.0f) ForgetFlameLights(p->GetFormID());
        else FadeFlameLights(p, BreathFadeAge(p->GetFormID()), clampf(Cfg().breathFadeTime, 0.0f, 1.0f));
        ApplyDragonFlamePose(p, sh, mode, mouth, wantX, wantZ, false);
        fireNode = p->GetFireNode();
        if (fireNode) {
            savedRot = fireNode->world.rotate;
            savedPos = fireNode->world.translate;
            fireNode->world.rotate = BuildFlameMatrix(wantZ, wantX);
            fireNode->world.translate = mouth;
        }
    } else {
        bool needs = false;
        if (IsNoGrav(p->GetFormID(), &needs) && needs) {
            if (auto* r = p->Get3D()) {
                StripParticleGravity(r);
                MarkNoGravStripped(p->GetFormID());
            }
        }
    }
    RE::BGSProjectile* pbRangeOverride = nullptr;
    float savedBaseRange = 0.0f;
    if (ours) {
        if (auto* pb = p->GetProjectileBase()) {
            pbRangeOverride = pb;
            savedBaseRange = pb->data.range;
            pb->data.range = std::max(pb->data.range, p->GetProjectileRuntimeData().range);
        }
    }
    g_flameUpdateImpl(p, dt);
    if (pbRangeOverride) {
        pbRangeOverride->data.range = savedBaseRange;
    }
    if (fireNode) {
        fireNode->world.rotate = savedRot;
        fireNode->world.translate = savedPos;
    }
    if (ours) {
        const RE::NiPoint3 start = ApplyDragonFlamePose(p, sh, mode, mouth, wantX, wantZ, true);
        MuteFlameSound(p);
        NoteStrayFlame(p, start, wantX, wantZ, dt);

        static RE::NiPoint3 s_prevRaw{}, s_mouthVel{};
        static double s_prevAt = -1.0;

        static float s_frameDt = 0.0f, s_lastFrameDt = 0.0f;
        const double tNow = FxClock();
        const double gap = tNow - s_prevAt;
        if (gap > 0.004) {
            s_lastFrameDt = s_frameDt;
            s_frameDt = dt;
            const RE::NiPoint3 body = Finite(sh.vel) ? sh.vel : RE::NiPoint3{};
            RE::NiPoint3 vm = body;
            if (gap < 0.25 && dt > 1e-4f) {
                const RE::NiPoint3 m = (rawMouth - s_prevRaw) / dt;
                if (Finite(m) && m.Length() < 10000.0f) {
                    RE::NiPoint3 headPart = m - body;
                    const float hl = headPart.Length();
                    if (hl > 500.0f) headPart = headPart * (500.0f / hl);
                    vm = body + headPart;
                }
            }
            s_mouthVel = vm;
            s_prevRaw = rawMouth;
            s_prevAt = tNow;
        }
        const Config& cc = Cfg();
        const bool spread = cc.breathSmooth;
        const bool inherit = cc.breathInheritMouth;
        if ((spread || inherit) && dt > 0.001f && dt < 0.2f) {
            if (auto* r3 = p->Get3D()) {
                static float phase = 0.0f;
                const RE::NiPoint3 dir{std::sin(wantZ) * std::cos(wantX), std::cos(wantZ) * std::cos(wantX), -std::sin(wantX)};
                int inherited = 0, killed = 0;

                const bool young = cc.breathFixStray;
                const float markDt = s_lastFrameDt > 0.0f ? std::min(dt, s_lastFrameDt) : dt;
                const int moved = SmearBreath(r3, dt, start, dir, phase, g_breathLate.load() ? 1.0f : 0.0f, inherit ? &s_mouthVel : nullptr, spread,
                                              inherited, young, killed, &s_mouthVel, markDt);
                if (killed > 0) {
                    static std::atomic<int> logged{0};
                    if (logged.fetch_add(1) < 12) spdlog::info("Breath: {} particle(s) flew against the stream (the game's own direction) - re-aimed onto it (flame alive {:.2f} s)", killed,
                                                               p->GetProjectileRuntimeData().livingTime);
                }
                g_flameProbe.smeared += spread ? moved : 0;
                g_flameProbe.inherited += inherited;
                g_flameProbe.mouthSpeed = s_mouthVel.Length();

            }
        }
        if (cc.logProbe) ProbeFlame(p, mouth, wantX, wantZ, expIn);
        if (cc.logProbe) ProbeBreathSystems(p, start);
    }
}

REL::Relocation<bool (*)(RE::FlameProjectile*)> g_flameRunTargetPick;
bool FlameRunTargetPick(RE::FlameProjectile* p) {
    if (!p) return g_flameRunTargetPick(p);
    const Shared sh = Flight::Get().GetShared();
    RE::BGSProjectile* pbOverride = nullptr;
    float savedRange = 0.0f;
    if (sh.dragonID != 0) {
        auto shooter = p->GetProjectileRuntimeData().shooter.get();
        if (shooter && shooter->GetFormID() == sh.dragonID && BreathFadeAge(p->GetFormID()) >= 0.0) return false;
        if (shooter && shooter->GetFormID() == sh.dragonID) {
            if (auto* pb = p->GetProjectileBase()) {
                pbOverride = pb;
                savedRange = pb->data.range;
                pb->data.range = std::max(pb->data.range, p->GetProjectileRuntimeData().range);
            }
        }
    }
    const bool hit = g_flameRunTargetPick(p);
    if (pbOverride) {
        pbOverride->data.range = savedRange;
    }
    return hit;
}

REL::Relocation<float (*)(RE::ConeProjectile*)> g_coneGetGravity;
float ConeGetGravity(RE::ConeProjectile* p) {
    if (p && IsNoGrav(p->GetFormID())) return 0.0f;
    return g_coneGetGravity(p);
}

REL::Relocation<void (*)(RE::ConeProjectile*)> g_coneHandle3D;
void ConeHandle3DLoaded(RE::ConeProjectile* p) {
    g_coneHandle3D(p);
    if (p && IsNoGrav(p->GetFormID())) {
        if (auto* r = p->Get3D()) {
            StripParticleGravity(r);
            MarkNoGravStripped(p->GetFormID());
        }
    }
}

struct SmallFxRec {
    RE::FormID id = 0;
    float scale = 1.0f;
    bool applied3D = false;
};
std::mutex g_smallFxMutex;
std::array<SmallFxRec, 64> g_smallMissiles{};
std::size_t g_smallMissileHead = 0;
std::array<SmallFxRec, 64> g_smallExplosions{};
std::size_t g_smallExplHead = 0;
std::array<RE::FormID, 16> g_ballExplBaseIDs{};
std::size_t g_ballExplBaseHead = 0;

void TrackSmallMissile(RE::FormID id, float scale) {
    if (id == 0) return;
    std::lock_guard l(g_smallFxMutex);
    for (auto& r : g_smallMissiles) {
        if (r.id == id) { r.scale = scale; r.applied3D = false; return; }
    }
    g_smallMissiles[g_smallMissileHead] = {id, scale, false};
    g_smallMissileHead = (g_smallMissileHead + 1) % g_smallMissiles.size();
}

bool GetSmallMissileScale(RE::FormID id, float& outScale, bool* outNeedsParticles = nullptr) {
    if (id == 0) return false;
    std::lock_guard l(g_smallFxMutex);
    for (auto& r : g_smallMissiles) {
        if (r.id == id) {
            outScale = r.scale;
            if (outNeedsParticles) {
                *outNeedsParticles = !r.applied3D;
                r.applied3D = true;
            }
            return true;
        }
    }
    return false;
}

void RememberBallExplosionBase(RE::FormID baseId) {
    if (baseId == 0) return;
    std::lock_guard l(g_smallFxMutex);
    for (auto id : g_ballExplBaseIDs) {
        if (id == baseId) return;
    }
    g_ballExplBaseIDs[g_ballExplBaseHead] = baseId;
    g_ballExplBaseHead = (g_ballExplBaseHead + 1) % g_ballExplBaseIDs.size();
}

bool IsBallExplosionBase(RE::FormID baseId) {
    if (baseId == 0) return false;
    std::lock_guard l(g_smallFxMutex);
    for (auto id : g_ballExplBaseIDs) {
        if (id == baseId) return true;
    }
    return false;
}

void TrackSmallExplosion(RE::FormID id, float scale) {
    if (id == 0) return;
    std::lock_guard l(g_smallFxMutex);
    for (auto& r : g_smallExplosions) {
        if (r.id == id) { r.scale = scale; r.applied3D = false; return; }
    }
    g_smallExplosions[g_smallExplHead] = {id, scale, false};
    g_smallExplHead = (g_smallExplHead + 1) % g_smallExplosions.size();
}

bool TakeSmallExplosion(RE::FormID id, float& outScale) {
    if (id == 0) return false;
    std::lock_guard l(g_smallFxMutex);
    for (auto& r : g_smallExplosions) {
        if (r.id == id && !r.applied3D) {
            r.applied3D = true;
            outScale = r.scale;
            return true;
        }
    }
    return false;
}

void ScaleParticleRadii(RE::NiAVObject* obj, float scale, bool scaleSpeed = false, int depth = 0) {
    if (!obj || depth > 32) return;
    static const REL::Relocation<const RE::NiRTTI*> rttiEmitter{RE::NiRTTI_NiPSysEmitter};
    if (auto* ps = netimmerse_cast<RE::NiParticleSystem*>(obj)) {
        for (auto& modPtr : ps->modifierList) {
            auto* mod = modPtr.get();
            if (!mod) continue;
            const auto* rtti = mod->GetRTTI();
            if (rtti && rttiEmitter.get() && rtti->IsKindOf(rttiEmitter.get())) {
                auto* bytes = reinterpret_cast<std::byte*>(mod);
                *reinterpret_cast<float*>(bytes + 0x5C) *= scale;
                *reinterpret_cast<float*>(bytes + 0x60) *= scale;
                if (scaleSpeed) {
                    *reinterpret_cast<float*>(bytes + 0x34) *= scale;
                    *reinterpret_cast<float*>(bytes + 0x38) *= scale;
                }
            }
        }
    }
    if (auto* node = obj->AsNode()) {
        for (auto& ch : node->GetChildren()) {
            ScaleParticleRadii(ch.get(), scale, scaleSpeed, depth + 1);
        }
    }
}

void ApplyMissileVisualScale(RE::MissileProjectile* p) {
    if (!p) return;
    float sc = 1.0f;
    bool needsParticles = false;
    if (!GetSmallMissileScale(p->GetFormID(), sc, &needsParticles)) return;
    if (auto* r3 = p->Get3D()) {
        r3->local.scale = sc;
        if (needsParticles) {
            ScaleParticleRadii(r3, sc, true);
        }
    }
}

std::mutex g_trailMutex;
std::uint32_t g_trailDone[32]{};
int g_trailDoneAt = 0;
int TrimEmitterLife(RE::NiAVObject* o, float a_mult, int depth = 0) {
    if (!o || depth > 24) return 0;
    static const REL::Relocation<const RE::NiRTTI*> rttiEmitter{RE::NiRTTI_NiPSysEmitter};
    int n = 0;
    if (auto* ps = netimmerse_cast<RE::NiParticleSystem*>(o)) {
        for (auto& modPtr : ps->modifierList) {
            auto* mod = modPtr.get();
            const auto* rtti = mod ? mod->GetRTTI() : nullptr;
            if (!rtti || !rttiEmitter.get() || !rtti->IsKindOf(rttiEmitter.get())) continue;
            auto* life = reinterpret_cast<float*>(reinterpret_cast<std::byte*>(mod) + 0x64);
            auto* var = reinterpret_cast<float*>(reinterpret_cast<std::byte*>(mod) + 0x68);
            if (std::isfinite(*life) && *life > 0.0f && *life < 60.0f) {
                *life *= a_mult;
                if (std::isfinite(*var) && *var > 0.0f) *var *= a_mult;
                ++n;
            }
        }
    }
    if (auto* node = o->AsNode())
        for (auto& ch : node->GetChildren()) n += TrimEmitterLife(ch.get(), a_mult, depth + 1);
    return n;
}
void TrimFireballTrail(RE::MissileProjectile* p) {
    if (!p) return;
    const float mult = clampf(Cfg().fireballTrailLife, 0.05f, 1.0f);
    if (mult > 0.999f) return;
    const Shared sh = Flight::Get().GetShared();
    if (sh.dragonID == 0 || !Flight::Get().ControlEnabled()) return;
    auto* r3 = p->Get3D();
    if (!r3) return;
    const auto shooter = p->GetProjectileRuntimeData().shooter.get();
    if (!shooter || shooter->GetFormID() != sh.dragonID) return;
    const std::uint32_t id = p->GetFormID();
    const std::uint32_t key = p->GetHandle().native_handle();
    {
        std::lock_guard l(g_trailMutex);
        for (auto d : g_trailDone)
            if (d == key) return;
        g_trailDone[g_trailDoneAt] = key;
        g_trailDoneAt = (g_trailDoneAt + 1) % 32;
    }
    const int n = TrimEmitterLife(r3, mult);
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 3) spdlog::info("Fireball {:08X}: trail life x{:.2f} ({} emitter(s))", id, mult, n);
}

int HideFireballSmokeNodes(RE::NiAVObject* o, int depth = 0) {
    if (!o || depth > 24) return 0;
    int n = 0;
    if (auto* vn = netimmerse_cast<RE::BSValueNode*>(o)) {
        const auto val = REL::RelocateMember<std::uint32_t>(vn, 0x12C, 0x154);
        const char* nm = o->name.c_str();

        if (val == 6 || val == 74 || val == 71 || ContainsCi(nm, "smoketrail") || ContainsCi(nm, "muzflashdust")) {
            if (!o->GetAppCulled()) ++n;
            o->local.scale = 0.001f;
            o->SetAppCulled(true);
        }
    } else if (const char* nm = o->name.c_str(); ContainsCi(nm, "muzflashdust")) {
        if (!o->GetAppCulled()) ++n;
        o->local.scale = 0.001f;
        o->SetAppCulled(true);
    }
    if (auto* node = o->AsNode()) {
        for (auto& ch : node->GetChildren()) n += HideFireballSmokeNodes(ch.get(), depth + 1);
    }
    return n;
}

void SuppressFireballSmokeAddons(RE::MissileProjectile* p) {
    if (!p) return;
    const Shared sh = Flight::Get().GetShared();
    if (sh.dragonID == 0 || !Flight::Get().ControlEnabled()) return;
    auto* r3 = p->Get3D();
    if (!r3) return;
    const auto shooter = p->GetProjectileRuntimeData().shooter.get();
    if (!shooter || shooter->GetFormID() != sh.dragonID) return;
    const int hidden = HideFireballSmokeNodes(r3);
    if (hidden > 0) {
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 3) {
            spdlog::info("Fireball {:08X}: {} stationary world-space smoke addon node(s) culled", p->GetFormID(), hidden);
        }
    }
}

REL::Relocation<void (*)(RE::MissileProjectile*)> g_missileHandle3D;
void MissileHandle3DLoaded(RE::MissileProjectile* p) {
    SuppressFireballSmokeAddons(p);
    g_missileHandle3D(p);
    SuppressFireballSmokeAddons(p);
    TrimFireballTrail(p);
    ApplyMissileVisualScale(p);
}

REL::Relocation<void (*)(RE::MissileProjectile*)> g_missileUpdate3D;
void MissileUpdate3D(RE::MissileProjectile* p) {
    SuppressFireballSmokeAddons(p);
    TrimFireballTrail(p);
    g_missileUpdate3D(p);

    ApplyMissileVisualScale(p);
}

REL::Relocation<void (*)(RE::Explosion*)> g_explInit;
void ExplosionInitialize(RE::Explosion* e) {
    g_explInit(e);
    if (!e) return;
    const Shared sh = Flight::Get().GetShared();
    if (sh.dragonID == 0) return;
    auto& ert = e->GetExplosionRuntimeData();
    auto owner = ert.actorOwner.get();
    if (!owner || owner->GetFormID() != sh.dragonID) return;
    const Config c = CfgSnapshot();
    const float sc = std::clamp(c.fireballImpactScale, 0.1f, 3.0f);
    if (std::fabs(sc - 1.0f) < 0.01f) return;
    auto* base = e->GetBaseObject() ? e->GetBaseObject()->As<RE::BGSExplosion>() : nullptr;
    const bool isBallExpl = (e->GetScale() < 0.99f) || (base && IsBallExplosionBase(base->GetFormID()));
    if (!isBallExpl) return;
    if (base && base->data.radius > 1.0f) {
        ert.radius = base->data.radius * sc;
        ert.imodRadius = base->data.imageSpaceRadius * sc;
    } else {
        ert.radius *= sc;
        ert.imodRadius *= sc;
    }
    TrackSmallExplosion(e->GetFormID(), sc);
    if (auto* r3 = e->Get3D()) {
        float taken = sc;
        if (TakeSmallExplosion(e->GetFormID(), taken)) {
            r3->local.scale = taken;
            ScaleParticleRadii(r3, taken, true);
        }
    }
}

REL::Relocation<void (*)(RE::Explosion*, float)> g_explUpdate;
void ExplosionUpdate(RE::Explosion* e, float dt) {
    g_explUpdate(e, dt);
    if (!e) return;
    if (auto* r3 = e->Get3D()) {
        float sc = 1.0f;
        if (TakeSmallExplosion(e->GetFormID(), sc)) {
            r3->local.scale = sc;
            ScaleParticleRadii(r3, sc, true);
        }
    }
}

std::uintptr_t g_doDamage = 0;

float DifficultyCut() {
    static constexpr std::array<const char*, 6> kNames = {"fDiffMultHPByPCVE", "fDiffMultHPByPCE", "fDiffMultHPByPCN",
                                                          "fDiffMultHPByPCH", "fDiffMultHPByPCVH", "fDiffMultHPByPCL"};
    auto* pl = RE::PlayerCharacter::GetSingleton();
    auto* gs = RE::GameSettingCollection::GetSingleton();
    if (!pl || !gs) return 1.0f;
    const int diff = pl->GetGameStatsData().difficulty;
    if (diff < 0 || diff >= static_cast<int>(kNames.size())) return 1.0f;
    auto* s = gs->GetSetting(kNames[static_cast<std::size_t>(diff)]);
    const float m = s ? s->GetFloat() : 1.0f;
    return m > 0.01f && m < 1.0f ? m : 1.0f;
}

float RiddenDamageFactor(const Config& c) {
    float f = std::clamp(c.dragonDamagePercent, 1.0f, 1000.0f) * 0.01f;
    if (c.dragonFullDamage) f /= DifficultyCut();
    return f;
}

bool DoDamage(RE::Actor* self, float damage, RE::Actor* source, bool dontAdjustDifficulty) {
    if (source && self && damage > 0.0f && source != self) {
        const RE::FormID ridden = Flight::Get().RiddenDragonID();
        if (ridden != 0 && source->GetFormID() == ridden && !self->IsPlayerRef()) {
            const float f = RiddenDamageFactor(CfgSnapshot());
            if (f != 1.0f) {
                static std::atomic<int> logged{0};
                if (logged.fetch_add(1) < 5) spdlog::info("Dragon damage: {:.1f} x {:.2f} (difficulty cut {:.2f})", damage, f, DifficultyCut());
                damage *= f;
            }
        }
    }
    return reinterpret_cast<bool (*)(RE::Actor*, float, RE::Actor*, bool)>(g_doDamage)(self, damage, source, dontAdjustDifficulty);
}

std::uintptr_t g_hitDataPopulate = 0;

void HitDataPopulate(RE::HitData* self, RE::Actor* aggressor, RE::Actor* target, RE::InventoryEntryData* weapon, bool leftHand) {
    reinterpret_cast<void (*)(RE::HitData*, RE::Actor*, RE::Actor*, RE::InventoryEntryData*, bool)>(g_hitDataPopulate)(
        self, aggressor, target, weapon, leftHand);
    if (!self || !aggressor) return;
    const Shared sh = Flight::Get().GetShared();
    if (sh.dragonID == 0 || aggressor->GetFormID() != sh.dragonID) return;

    if (target && target->IsPlayerRef()) {
        self->totalDamage = 0.0f;
        self->physicalDamage = 0.0f;
        self->targetedLimbDamage = 0.0f;
        self->reflectedDamage = 0.0f;
        self->stagger = 0.0f;
        self->pushBack = 0.0f;
        self->sneakAttackBonus = 0.0f;
        self->bonusHealthDamageMult = 0.0f;
        self->criticalEffect = nullptr;
        self->attackDataSpell = nullptr;
        self->flags.reset(RE::HitData::Flag::kCritical, RE::HitData::Flag::kCriticalOnDeath, RE::HitData::Flag::kFatal,
                          RE::HitData::Flag::kSneakAttack, RE::HitData::Flag::kPowerAttack, RE::HitData::Flag::kDisarm,
                          RE::HitData::Flag::kDismemberLimb, RE::HitData::Flag::kExplodeLimb, RE::HitData::Flag::kCrippleLimb);
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 5) spdlog::info("Rider guard: the ridden dragon's own hit on its rider was emptied (no damage, no stagger)");
        return;
    }
    if (!self->flags.any(RE::HitData::Flag::kMeleeAttack)) return;
    const Config c = CfgSnapshot();
    const float mult = std::clamp(c.meleeDamageMult, 0.1f, 10.0f) * (g_doDamage == 0 ? RiddenDamageFactor(c) : 1.0f);
    if (mult != 1.0f) {
        self->totalDamage *= mult;
        self->physicalDamage *= mult;
    }
}

REL::Relocation<void (*)(RE::Actor*)> g_charWeaponSwing;
void CharWeaponSwing(RE::Actor* a) {
    const Shared sh = Flight::Get().GetShared();
    const Config c = CfgSnapshot();
    RE::TESRace* raceOverride = nullptr;
    float savedReach = 0.0f;
    RE::BGSAttackData* atkOverride = nullptr;
    float savedStrikeAngle = 0.0f;
    float savedDamageMult = 0.0f;
    bool scaledDamageFallback = false;
    if (a && sh.dragonID != 0 && a->GetFormID() == sh.dragonID) {
        const float rMult = std::clamp(c.meleeReachMult, 0.5f, 3.0f) * Flight::Get().MeleeReachExtra();
        if (rMult != 1.0f) {
            if (auto* race = a->GetRace()) {
                raceOverride = race;
                savedReach = race->data.unarmedReach;
                race->data.unarmedReach = savedReach * rMult;
            }
        }
        if (auto* proc = a->GetActorRuntimeData().currentProcess; proc && proc->high) {
            if (auto* atk = proc->high->attackData.get()) {
                atkOverride = atk;
                savedStrikeAngle = atk->data.strikeAngle;
                savedDamageMult = atk->data.damageMult;
                if (rMult != 1.0f) {
                    atk->data.strikeAngle = std::min(180.0f, savedStrikeAngle * rMult);
                }
                const float dmg = std::clamp(c.meleeDamageMult, 0.1f, 10.0f) * (g_doDamage == 0 ? RiddenDamageFactor(c) : 1.0f);
                if (g_hitDataPopulate == 0 && dmg != 1.0f) {
                    atk->data.damageMult = savedDamageMult * dmg;
                    scaledDamageFallback = true;
                }
            }
        }
    }
    g_charWeaponSwing(a);
    if (atkOverride) {
        atkOverride->data.strikeAngle = savedStrikeAngle;
        if (scaledDamageFallback) atkOverride->data.damageMult = savedDamageMult;
    }
    if (raceOverride) {
        raceOverride->data.unarmedReach = savedReach;
    }
}

std::uintptr_t g_launch = 0;
RE::ProjectileHandle* Launch(RE::ProjectileHandle* r, RE::Projectile::LaunchData& d) {
    const auto* pb = d.projectileBase;
    const bool missile = pb && pb->data.types.any(RE::BGSProjectileData::Type::kMissile, RE::BGSProjectileData::Type::kGrenade);
    const bool flame = pb && pb->data.types.any(RE::BGSProjectileData::Type::kFlamethrower, RE::BGSProjectileData::Type::kCone, RE::BGSProjectileData::Type::kBeam);
    std::optional<Flight::AimInfo> aim;
    if (Cfg().aimProjectiles) {
        aim = Flight::Get().AimFor(d.shooter, flame);
        if (aim && Finite(aim->point)) {
            if (flame) {
                Flight::Get().NoteFlameLaunch();
                ++g_flameProbe.launches;
            }
            RE::NiPoint3 mouth;
            if ((missile || flame) && MouthPoint(d.shooter, mouth)) {
                const float moved = (mouth - d.origin).Length();
                if (moved < 4000.0f) {
                    d.origin = mouth;
                    d.useOrigin = true;
                }
            }
            const float dx = aim->point.x - d.origin.x, dy = aim->point.y - d.origin.y, dz = aim->point.z - d.origin.z;
            const float oldZ = d.angleZ, oldX = d.angleX;
            d.angleZ = flame ? ClampLandedBreathYaw(d.shooter, Flight::Get().GetShared(), std::atan2(dx, dy)) : std::atan2(dx, dy);
            d.angleX = -std::atan2(dz, std::hypot(dx, dy));
            spdlog::debug("Re-aimed {} '{}': angleZ {:.1f}->{:.1f} angleX {:.1f}->{:.1f} noGrav={} down={}",
                          flame ? "breath" : "projectile", pb ? pb->GetName() : "?",
                          oldZ / kDeg, d.angleZ / kDeg, oldX / kDeg, d.angleX / kDeg, aim->noGravity, aim->downward);
        }
    }
    const Config c = CfgSnapshot();
    const Shared shPre = Flight::Get().GetShared();
    const bool ourMountedDragon = (shPre.dragonID != 0 && d.shooter && d.shooter->GetFormID() == shPre.dragonID) && Flight::Get().ControlEnabled();
    const float ballSc = std::clamp(c.fireballScale, 0.1f, 3.0f);
    const float impactSc = std::clamp(c.fireballImpactScale, 0.1f, 3.0f);
    const float allDmg = g_doDamage == 0 && ourMountedDragon ? RiddenDamageFactor(c) : 1.0f;
    const float powerMult = (flame ? std::clamp(c.breathDamageMult, 0.1f, 20.0f) : missile ? std::clamp(c.fireballDamageMult, 0.1f, 20.0f) : 1.0f) *
                            (flame || missile ? allDmg : 1.0f);
    if (ourMountedDragon) {
        if (powerMult != 1.0f) d.power *= powerMult;
        if (missile && !flame) {
            if (std::fabs(ballSc - 1.0f) >= 0.01f) {
                d.scale = (d.scale > 0.01f ? d.scale : 1.0f) * ballSc;
            }
            if (std::fabs(impactSc - 1.0f) >= 0.01f) {
                if (d.area > 0) {
                    d.area = std::max(1, static_cast<std::int32_t>(std::lround(static_cast<float>(d.area) * impactSc)));
                }
                if (pb && pb->data.explosionType) RememberBallExplosionBase(pb->data.explosionType->GetFormID());
                if (d.spell) {
                    if (auto* eff = d.spell->GetCostliestEffectItem(); eff && eff->baseEffect && eff->baseEffect->data.explosion) {
                        RememberBallExplosionBase(eff->baseEffect->data.explosion->GetFormID());
                    }
                }
            }
        }
    }
    auto* ret = reinterpret_cast<RE::ProjectileHandle* (*)(RE::ProjectileHandle*, RE::Projectile::LaunchData&)>(g_launch)(r, d);
    if (ret && d.shooter && pb) {
        const Shared sh = Flight::Get().GetShared();
        if (sh.dragonID != 0 && d.shooter->GetFormID() == sh.dragonID && Flight::Get().ControlEnabled()) {
            if (auto p = ret->get()) {
                if (missile) NoteFireballLaunch(p.get(), d.origin);
                if (flame) g_currentFlame = p->GetHandle().native_handle();
                auto& rt = p->GetProjectileRuntimeData();
                if (powerMult != 1.0f) {
                    rt.power = d.power;
                }
                if (missile) {
                    if (auto* mp = p->As<RE::MissileProjectile>()) {
                        SuppressFireballSmokeAddons(mp);
                    }
                }
                if (missile && std::fabs(ballSc - 1.0f) >= 0.01f) {
                    rt.scale = d.scale;
                    TrackSmallMissile(p->GetFormID(), ballSc);
                    if (auto* mp = p->As<RE::MissileProjectile>()) {
                        ApplyMissileVisualScale(mp);
                    }
                }
                const RE::NiPoint3 dir{std::sin(d.angleZ) * std::cos(d.angleX), std::cos(d.angleZ) * std::cos(d.angleX), -std::sin(d.angleX)};
                const float base = std::max(1.0f, pb->data.speed);
                const float mult0 = rt.speedMult > 0.01f ? rt.speedMult : 1.0f;
                if (missile && (c.projectileSpeedMult != 1.0f || c.projectileMinSpeed > 0.0f)) {
                    float want = std::max(base * mult0 * c.projectileSpeedMult, c.projectileMinSpeed);
                    if (c.projectileInheritSpeed && Finite(sh.vel)) want += std::max(0.0f, sh.vel.Dot(dir));
                    const float k = want / (base * mult0);
                    if (std::isfinite(k) && k > 0.05f && k < 200.0f) {
                        rt.speedMult = mult0 * k;
                        if (Finite(rt.linearVelocity)) rt.linearVelocity = rt.linearVelocity * k;
                        if (Finite(rt.velocity)) rt.velocity = rt.velocity * k;
                        static int logged = 0;
                        if (logged++ < 4)
                            spdlog::info("Projectile '{}' speed {:.0f} -> {:.0f} (x{:.2f}, dragon {:.0f})", pb->GetName(), base * mult0, want, k, sh.speed);
                    }
                } else if (flame) {
                    const bool downward = aim && aim->downward;
                    float want = downward ? std::max(500.0f, c.downBreathSpeed)
                                          : std::max(base * mult0 * c.breathSpeedMult, c.breathMinSpeed);
                    if (c.projectileInheritSpeed && Finite(sh.vel)) want += std::max(0.0f, sh.vel.Dot(dir));
                    const float k = want / (base * mult0);
                    if (std::isfinite(k) && k > 0.05f && k < 200.0f) {
                        rt.speedMult = mult0 * k;
                        if (Finite(rt.linearVelocity)) rt.linearVelocity = dir * want;
                        if (Finite(rt.velocity)) rt.velocity = dir * want;
                    }
                    if (aim && aim->noGravity) {
                        TrackNoGrav(p->GetFormID());
                        if (auto* r3 = p->Get3D()) {
                            StripParticleGravity(r3);
                            MarkNoGravStripped(p->GetFormID());
                        }
                    }
                    if (auto* fp = p->As<RE::FlameProjectile>()) {
                        ApplyDragonFlamePose(fp, sh, downward ? BreathMode::kDownward : BreathMode::kAimed,
                                             d.origin, d.angleX, d.angleZ, true);
                    }
                }
            }
        }
    }
    return ret;
}

struct ApocryphaMsgs {
    RE::TESForm* targetLock = nullptr;
    RE::TESForm* switchTargets = nullptr;
    RE::TESForm* attackTarget = nullptr;
    RE::TESForm* landMsg = nullptr;
    RE::TESForm* learnRiding = nullptr;
    RE::TESForm* helpPC = nullptr;
    RE::TESForm* helpConsole = nullptr;
} g_apocMsgs;

void ResolveApocryphaMessages() {
    auto* dh = RE::TESDataHandler::GetSingleton();
    if (!dh) return;
    auto find = [&](RE::FormID id) -> RE::TESForm* { return dh->LookupForm(id, "Dragonborn.esm"); };
    g_apocMsgs.targetLock = find(0x02C89C);
    g_apocMsgs.switchTargets = find(0x02C89D);
    g_apocMsgs.attackTarget = find(0x032673);
    g_apocMsgs.landMsg = find(0x03D07D);
    g_apocMsgs.learnRiding = find(0x03D24D);
    g_apocMsgs.helpPC = find(0x030EBE);
    g_apocMsgs.helpConsole = find(0x030EBF);
    spdlog::info("Apocrypha tutorial messages resolved: lock={} switch={} attack={} land={} learn={} pc={} console={}",
                 g_apocMsgs.targetLock != nullptr, g_apocMsgs.switchTargets != nullptr, g_apocMsgs.attackTarget != nullptr,
                 g_apocMsgs.landMsg != nullptr, g_apocMsgs.learnRiding != nullptr, g_apocMsgs.helpPC != nullptr,
                 g_apocMsgs.helpConsole != nullptr);
}

std::string LockControlLabel(const Config& c, bool gamepad) {
    if (gamepad) return c.gpTargetLockButton > 0 ? GamepadButtonName(c.gpTargetLockButton) : "Unbound";
    if (c.targetLockMouse >= 0) return MouseButtonName(c.targetLockMouse);
    if (c.targetLockKey > 0) return KeyName(c.targetLockKey);
    return "Unbound";
}

std::string ToggleControlLabel(const Config& c, bool gamepad) {
    if (gamepad) return c.gpToggleButton > 0 ? GamepadButtonName(c.gpToggleButton) : "Unbound";
    return c.toggleKey > 0 ? KeyName(c.toggleKey) : "Unbound";
}

std::string LandControlLabel(const Config& c, bool gamepad) {
    if (gamepad && c.gpLandButton > 0) return GamepadButtonName(c.gpLandButton);
    return "[Activate]";
}

std::uintptr_t g_getDescription = 0;
void GetDescriptionHook(RE::TESDescription* a_this, RE::BSString& a_out, RE::TESForm* a_parent, std::uint32_t a_fieldType) {
    if (g_getDescription) {
        reinterpret_cast<void (*)(RE::TESDescription*, RE::BSString&, RE::TESForm*, std::uint32_t)>(g_getDescription)(a_this, a_out, a_parent, a_fieldType);
    }
    if (!a_parent || !Cfg().patchApocryphaHelp) return;
    if (a_parent != g_apocMsgs.targetLock && a_parent != g_apocMsgs.switchTargets && a_parent != g_apocMsgs.attackTarget &&
        a_parent != g_apocMsgs.landMsg && a_parent != g_apocMsgs.learnRiding && a_parent != g_apocMsgs.helpPC && a_parent != g_apocMsgs.helpConsole)
        return;

    if (Cfg().vanillaInApocrypha && PlayerInApocrypha()) return;
    const Config c = CfgSnapshot();
    const bool gp = Input::Get().UsingGamepad();
    const std::string primary = gp ? GamepadButtonName(c.gpPrimaryButton) : MouseButtonName(c.fireballButton);
    const std::string secondary = gp ? GamepadButtonName(c.gpSecondaryButton) : MouseButtonName(c.breathButton);
    const std::string lockBtn = LockControlLabel(c, gp);
    const std::string landBtn = LandControlLabel(c, gp);
    const std::string toggleBtn = ToggleControlLabel(c, gp);

    if (a_parent == g_apocMsgs.targetLock) {
        a_out = std::format("[{}] Target Lock", lockBtn);
    } else if (a_parent == g_apocMsgs.switchTargets) {
        a_out = std::format("[{}] Toggle Target Lock  |  [{}] Toggle Vanilla/Free Flight", lockBtn, toggleBtn);
    } else if (a_parent == g_apocMsgs.attackTarget) {
        a_out = std::format("[{}] Tap: Fireball / Hold: Aimed Breath  |  [{}] Breath Below (Landed: Melee)", primary, secondary);
    } else if (a_parent == g_apocMsgs.landMsg) {
        a_out = std::format("Press {} to land (or [Jump] to cancel / take off).", landBtn);
    } else if (a_parent == g_apocMsgs.learnRiding) {
        a_out = std::format(
            "You have full responsive control of the dragon.\r\n\r\n"
            "Steer with the camera. Boost with Forward/Sprint, brake to hover with Back, hold Shift (or light stick tilt) to glide while hovering, climb with [Jump], dive with [Sneak], toggle First Person with [Toggle POV].\r\n"
            "In Flight: Tap {} for Fireball, Hold {} for Aimed Breath, Hold {} for Forward-Down Breath.\r\n"
            "On Ground: Tap {} for Fireball, Hold {} for Aimed Breath, {} for Melee Bite/Wing/Tail.\r\n"
            "Target Lock: {}  |  Land: {}  |  Toggle Vanilla Auto-Flight: {}.\r\n\r\n"
            "You can still Fast Travel via the World Map and customize all controls in the SKSE Menu (Dragon Riding Overhaul).",
            primary, primary, secondary, primary, primary, secondary, lockBtn, landBtn, toggleBtn);
    } else if (a_parent == g_apocMsgs.helpPC) {
        const std::string p = MouseButtonName(c.fireballButton);
        const std::string s = MouseButtonName(c.breathButton);
        const std::string lk = LockControlLabel(c, false);
        const std::string tg = ToggleControlLabel(c, false);
        a_out = std::format(
            "Dragon Riding Overhaul (Mouse & Keyboard):\r\n\r\n"
            "- Mouse: Steer toward the crosshair. [Toggle POV] / Zoom In: First Person.\r\n"
            "- W / Alt: Boost speed. Hold S: Brake into Hover idle. Hold Shift + WASD: Hover-move.\r\n"
            "- [Jump]: Climb (or Take Off when landed / cancel landing). [Sneak]: Dive.\r\n"
            "- In Flight: {} Tap for Fireball / Hold for Aimed Breath; {} Hold for Forward-Down Breath.\r\n"
            "- On Ground: {} Tap for Fireball / Hold for Aimed Breath; {} Melee Bite/Wing/Tail (hold to repeat).\r\n"
            "- {}: Toggle Target Lock on the enemy near your crosshair.\r\n"
            "- [Activate]: Land (press again while landed to dismount).\r\n"
            "- {}: Switch between Responsive Flight and Vanilla Automated Dragon Riding.\r\n\r\n"
            "Customize all settings and keybinds in the SKSE Menu Framework under Dragon Riding Overhaul.",
            p, s, p, s, lk, tg);
    } else if (a_parent == g_apocMsgs.helpConsole) {
        const std::string p = GamepadButtonName(c.gpPrimaryButton);
        const std::string s = GamepadButtonName(c.gpSecondaryButton);
        const std::string lk = LockControlLabel(c, true);
        const std::string ln = LandControlLabel(c, true);
        const std::string tg = ToggleControlLabel(c, true);
        a_out = std::format(
            "Dragon Riding Overhaul (Controller):\r\n\r\n"
            "- Right Stick: Steer toward the crosshair.\r\n"
            "- Left Stick Forward / Sprint: Boost. Back: Brake into Hover. Light tilt in Hover: glide without resuming flight.\r\n"
            "- [Jump]: Climb (or Take Off when landed / cancel landing). [Sneak]: Dive.\r\n"
            "- In Flight: {} Tap for Fireball / Hold for Aimed Breath; {} Hold for Forward-Down Breath.\r\n"
            "- On Ground: {} Tap for Fireball / Hold for Aimed Breath; {} Melee Bite/Wing/Tail (hold to repeat).\r\n"
            "- {}: Toggle Target Lock on the enemy near your crosshair.\r\n"
            "- {}: Land (press again while landed to dismount).\r\n"
            "- {}: Switch between Responsive Flight and Vanilla Automated Dragon Riding.\r\n\r\n"
            "Customize all settings and button bindings in the SKSE Menu Framework under Dragon Riding Overhaul.",
            p, s, p, s, lk, ln, tg);
    }
}

REL::Relocation<std::uintptr_t (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t)> g_lateOrig;
std::uintptr_t LateThunk(std::uintptr_t a, std::uintptr_t b, std::uintptr_t c, std::uintptr_t e) {
    const std::uintptr_t r = g_lateOrig(a, b, c, e);
    Flight::Get().LateFrame();
    return r;
}

class ActivateSink : public RE::BSTEventSink<RE::TESActivateEvent> {
public:
    RE::BSEventNotifyControl ProcessEvent(const RE::TESActivateEvent* e, RE::BSTEventSource<RE::TESActivateEvent>*) override {
        if (e && e->actionRef && e->objectActivated && e->actionRef->IsPlayerRef()) {
            if (auto* a = e->objectActivated->As<RE::Actor>()) Flight::Get().NoteMountActivate(a, "activated");
        }
        return RE::BSEventNotifyControl::kContinue;
    }
};
ActivateSink g_activateSink;

bool OursWhileRiding(RE::TESObjectREFR* a_ref) {
    const RE::FormID dragon = Flight::Get().RiddenDragonID();
    if (dragon == 0 || !a_ref) return false;
    return a_ref->GetFormID() == dragon || a_ref->IsPlayerRef();
}

class HitSink : public RE::BSTEventSink<RE::TESHitEvent> {
public:
    RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent* e, RE::BSTEventSource<RE::TESHitEvent>*) override {
        if (!e || !e->target) return RE::BSEventNotifyControl::kContinue;

        if (const RE::FormID rid = Flight::Get().RiddenDragonID(); rid != 0 && e->target->GetFormID() == rid) {
            if (auto* dragon = e->target->As<RE::Actor>()) Flight::Get().NoteDragonHurt(dragon);
            Flight::Get().NoteAggressor(e->cause.get());
            return RE::BSEventNotifyControl::kContinue;
        }
        if (Flight::Get().RiddenDragonID() != 0 && e->target->IsPlayerRef()) {
            if (e->cause && e->cause->GetFormID() == Flight::Get().RiddenDragonID()) return RE::BSEventNotifyControl::kContinue;
            Flight::Get().NoteAggressor(e->cause.get());
        }
        if (!OursWhileRiding(e->cause.get())) return RE::BSEventNotifyControl::kContinue;
        auto* t = e->target->As<RE::Actor>();
        if (!t || t->IsPlayerRef() || t->GetFormID() == Flight::Get().RiddenDragonID() || t->IsDead()) return RE::BSEventNotifyControl::kContinue;

        if (e->cause && e->cause->GetFormID() == Flight::Get().RiddenDragonID()) Flight::Get().ReportAssault(t, "hit");
        Flight::Get().NoteHit(t);
        return RE::BSEventNotifyControl::kContinue;
    }
};
HitSink g_hitSink;

class DeathSink : public RE::BSTEventSink<RE::TESDeathEvent> {
public:
    RE::BSEventNotifyControl ProcessEvent(const RE::TESDeathEvent* e, RE::BSTEventSource<RE::TESDeathEvent>*) override {
        auto& f = Flight::Get();

        if (!e || !e->actorDying || f.RiddenDragonID() == 0) return RE::BSEventNotifyControl::kContinue;
        auto* v = e->actorDying->As<RE::Actor>();
        if (!v || v->IsPlayerRef() || v->GetFormID() == f.RiddenDragonID()) return RE::BSEventNotifyControl::kContinue;
        const bool byUs = OursWhileRiding(e->actorKiller.get()) || (!e->actorKiller && f.HitRecently(v->GetFormID(), 4.0));

        if (e->actorKiller && e->actorKiller->GetFormID() == f.RiddenDragonID()) f.ReportAssault(v, "kill");
        f.NoteKill(v, byUs);
        return RE::BSEventNotifyControl::kContinue;
    }
};
DeathSink g_deathSink;

}

void StopFlameSounds() {
    std::lock_guard l(g_flameSoundMutex);
    for (auto& x : g_flameSounds) {
        if (x.h.IsValid()) Flight::Get().ReleaseBreathSound(x.h, false, FxClock() - x.at, 100);
        g_flameSoundsDone[g_flameSoundsDoneAt] = x.h.soundID;
        g_flameSoundsDoneAt = (g_flameSoundsDoneAt + 1) % 32;
    }
    g_flameSounds.clear();
}

void CatchStrayBreath() {
    if (!Cfg().breathFixStray) return;
    StrayState s;
    {
        std::lock_guard l(g_strayMutex);
        s = g_stray;
    }
    const double now = FxClock();
    if (s.at < 0.0 || now - s.at > 0.3) return;
    const float maxAge = std::clamp(1.5f * s.dt, 0.01f, 0.25f);
    const float tol = MarkTolerance(s.dt);
    const bool probe = Cfg().logProbe;
    const auto az = [](const RE::NiPoint3& v) { return std::atan2(v.x, v.y) / kDeg; };
    const auto el = [](const RE::NiPoint3& v, float l) { return std::asin(std::clamp(v.z / l, -1.0f, 1.0f)) / kDeg; };

    const auto offDeg = [&](const RE::NiAVObject* o, int col, RE::NiPoint3* axis) {
        const auto& m = o->world.rotate;
        const RE::NiPoint3 a{m.entry[0][col], m.entry[1][col], m.entry[2][col]};
        const float l = a.Length();
        if (!(l > 0.5f) || !std::isfinite(l)) return -1.0f;
        *axis = a * (1.0f / l);
        return std::acos(std::clamp(a.Dot(s.dir) / l, -1.0f, 1.0f)) / kDeg;
    };
    int caught = 0;
    for (int f = 0; f < 4; ++f) {
        if (s.flameAt[f] < 0.0 || now - s.flameAt[f] > 0.3) continue;
        const auto ref = s.flame[f].get();
        auto* r3 = ref ? ref->Get3D() : nullptr;
        if (!r3) continue;
        if (probe) {
            RE::NiPoint3 ry{}, ez{};
            const float rootOff = offDeg(r3, 1, &ry);
            const RE::NiAVObject* em = FindBreathEmitter(r3);
            const float emOff = em ? offDeg(em, 2, &ez) : -1.0f;
            if (rootOff > 20.0f || emOff > 20.0f) {
                const int n = ++g_strayPoseOff;
                if (n <= 8 || n % 100 == 0)
                    spdlog::info("Breath: right before the picture flame {:08X} pointed {:.0f} deg off our aim (root az {:.0f} el {:.0f}; jet emitter {:.0f} deg off, "
                                 "az {:.0f} el {:.0f}; ours az {:.0f} el {:.0f}) - turned after its update; {} frame(s) so far",
                                 ref->GetFormID(), rootOff, az(ry), el(ry, 1.0f), emOff, az(ez), el(ez, 1.0f), az(s.dir), el(s.dir, 1.0f), n);
            }
        }
        caught += CatchStrayIn(r3, s.start, s.dir, maxAge, tol);
    }
    if (caught > 0) {
        const int n = ++g_strayCaught;
        if (n <= 12 || n % 100 == 0)
            spdlog::info("Breath: {} new particle(s) left the game's way - turned onto the stream before the picture ({} time(s) so far)", caught, n);
    }
}

using SetPos_t = void (*)(RE::TESObjectREFR*, const RE::NiPoint3*);
REL::Relocation<SetPos_t> g_newFlameSetPos;
std::atomic<int> g_newFlameKept{0};

void NewFlameSetPos(RE::TESObjectREFR* a_ref, const RE::NiPoint3* a_pos) {
    if (a_ref && a_pos && Cfg().breathFixStray) {
        if (auto* p = a_ref->As<RE::FlameProjectile>()) {
            const Shared sh = Flight::Get().GetShared();
            if (sh.dragonID != 0) {
                const auto shooter = p->GetProjectileRuntimeData().shooter.get();
                auto* r3 = p->Get3D();
                if (shooter && shooter->GetFormID() == sh.dragonID && r3 && Flight::Get().ControlEnabled()) {
                    const RE::NiPoint3 ours = r3->local.translate;
                    const float d = (ours - *a_pos).Length();
                    if (Finite(ours) && std::isfinite(d) && d < 1500.0f) {
                        const int n = ++g_newFlameKept;
                        if (n <= 3 || n % 50 == 0)
                            spdlog::info("Breath: new flame {:08X} kept on the mouth for its first flames (the game put it on the head's magic node, {:.0f} units away; {} so far)",
                                         a_ref->GetFormID(), d, n);
                        g_newFlameSetPos(a_ref, &ours);
                        return;
                    }
                }
            }
        }
    }
    g_newFlameSetPos(a_ref, a_pos);
}

void NoteJawOpen(float a_signedAngle) {
    g_jawAng = a_signedAngle;
    g_jawApplied = a_signedAngle != 0.0f;
}
void NoteJawRestored() { g_jawApplied = false; }

bool HideBehindRaw(RE::NiPoint3* pos, float* sizes, float* radii, const RE::NiParticleInfo* info, int count,
                   const RE::NiPoint3* mouth, const RE::NiPoint3* snout, const RE::NiPoint3* dir,
                   const RE::NiPoint3* headPos, float a_back, float a_r2, int* hidden, int* pulled) {
    __try {
        const bool hasDir = dir && (dir->x * dir->x + dir->y * dir->y + dir->z * dir->z > 0.5f);

        float shift = 0.0f;
        if (hasDir) {
            float minAlong = 0.0f;
            for (int i = 0; i < count; ++i) {
                if (info[i].age >= 0.12f) continue;
                const float a = (pos[i].x - mouth->x) * dir->x + (pos[i].y - mouth->y) * dir->y + (pos[i].z - mouth->z) * dir->z;
                if (a < minAlong && a > -900.0f) minAlong = a;
            }
            if (minAlong < -5.0f) shift = std::min(5.0f - minAlong, 400.0f);
        }
        for (int i = 0; i < count; ++i) {
            if (shift > 0.0f && info[i].age < 0.12f) {
                const float a = (pos[i].x - mouth->x) * dir->x + (pos[i].y - mouth->y) * dir->y + (pos[i].z - mouth->z) * dir->z;

                if (a < -5.0f && a > -1800.0f) {
                    if (a + shift < -5.0f) {
                        if (sizes) sizes[i] = 0.0f;
                        else if (radii) radii[i] = 0.0f;
                        ++*hidden;
                        continue;
                    }
                    pos[i].x += dir->x * shift;
                    pos[i].y += dir->y * shift;
                    pos[i].z += dir->z * shift;
                    ++*pulled;
                }
            }
            const float dx = pos[i].x - mouth->x, dy = pos[i].y - mouth->y, dz = pos[i].z - mouth->z;
            if (hasDir) {
                const float alongDir = dx * dir->x + dy * dir->y + dz * dir->z;
                if (info[i].age >= 0.10f && alongDir < -25.0f) {
                    const float hx = pos[i].x - headPos->x, hy = pos[i].y - headPos->y, hz = pos[i].z - headPos->z;
                    if (hx * hx + hy * hy + hz * hz <= a_r2 * 2.25f) {
                        if (sizes) sizes[i] = 0.0f;
                        else if (radii) radii[i] = 0.0f;
                        ++*hidden;
                        continue;
                    }
                }
            }
            if (info[i].age < 0.1f) continue;
            if (dx * snout->x + dy * snout->y + dz * snout->z > a_back) continue;

            if (hasDir && dx * dir->x + dy * dir->y + dz * dir->z > a_back) continue;
            const float hx = pos[i].x - headPos->x, hy = pos[i].y - headPos->y, hz = pos[i].z - headPos->z;
            if (hx * hx + hy * hy + hz * hz > a_r2) continue;
            if (sizes) sizes[i] = 0.0f;
            else if (radii) radii[i] = 0.0f;
            ++*hidden;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
int HideBehindIn(RE::NiAVObject* o, const RE::NiPoint3& mouth, const RE::NiPoint3& snout, const RE::NiPoint3& dir,
                 const RE::NiPoint3& headPos, float a_back, float a_r2, int& a_pulled, int depth = 0) {
    if (!o || depth > 24) return 0;
    int n = 0;
    if (auto* ps = netimmerse_cast<RE::NiParticleSystem*>(o); ps && ps->isWorldspace) {
        if (auto* pd = ps->particleData.get(); pd && pd->positions && (pd->sizes || pd->radii)) {
            auto* psd = pd;
            const int cnt = std::min<int>(pd->numVertices, pd->maxNumVertices);
            if (psd && psd->particleInfo && cnt > 0 && cnt < 4096)
                HideBehindRaw(pd->positions, pd->sizes, pd->radii, psd->particleInfo, cnt, &mouth, &snout, &dir, &headPos, a_back, a_r2, &n, &a_pulled);
        }
    }
    if (auto* node = o->AsNode())
        for (auto& ch : node->GetChildren()) n += HideBehindIn(ch.get(), mouth, snout, dir, headPos, a_back, a_r2, a_pulled, depth + 1);
    return n;
}

void HideBreathBehindMouth(RE::Actor* a_dragon) {
    if (!a_dragon || !Cfg().breathHideBehindMouth || !Flight::Get().ControlEnabled()) return;
    StrayState s;
    {
        std::lock_guard l(g_strayMutex);
        s = g_stray;
    }
    const double now = FxClock();
    if (s.at < 0.0 || now - s.at > 2.0) return;
    RE::NiPoint3 mouth{}, snout{};
    RE::NiPointer<RE::NiAVObject> head, hmag;
    if (!MouthPoint(a_dragon, mouth, &snout) || !HeadNodes(a_dragon, head, hmag)) return;
    const float sc = std::max(head->world.scale, 0.1f);
    const float back = -30.0f * sc, r2 = (650.0f * sc) * (650.0f * sc);
    const RE::NiPoint3 headPos = head->world.translate;
    int hidden = 0, pulled = 0;
    for (int f = 0; f < 4; ++f) {
        if (s.flameAt[f] < 0.0 || now - s.flameAt[f] > 2.0) continue;
        const auto ref = s.flame[f].get();
        if (auto* r3 = ref ? ref->Get3D() : nullptr) hidden += HideBehindIn(r3, mouth, snout, s.dir, headPos, back, r2, pulled);
    }
    if ((hidden > 0 || pulled > 0) && Cfg().logProbe) {
        static double s_last = -1.0;
        static int s_sum = 0, s_pulled = 0;
        s_sum += hidden;
        s_pulled += pulled;
        if (now - s_last > 1.0) {
            s_last = now;
            spdlog::info("Breath: in the last second {} flame particle(s) behind the mouth / round the head not drawn, {} young one(s) behind it pulled onto the mouth",
                         s_sum, s_pulled);
            s_sum = s_pulled = 0;
        }
    }
}

void UpdateWorldTree(RE::NiAVObject* o, RE::NiUpdateData& ud, int depth = 0) {
    if (!o || depth > 32) return;
    o->UpdateWorldData(&ud);
    if (auto* node = o->AsNode())
        for (auto& ch : node->GetChildren()) UpdateWorldTree(ch.get(), ud, depth + 1);
}

void ProbeFireballsAtPicture() {
    FireballProbe slots[4];
    {
        std::lock_guard l(g_fbMutex);
        for (int i = 0; i < 4; ++i) slots[i] = g_fb[i];
    }
    for (int i = 0; i < 4; ++i) {
        auto& sl = slots[i];
        if (sl.pictures <= 0) continue;
        const auto ref = sl.h.get();
        auto* mp = ref ? ref->As<RE::MissileProjectile>() : nullptr;
        auto shooter = mp ? mp->GetProjectileRuntimeData().shooter.get() : RE::NiPointer<RE::TESObjectREFR>{};
        RE::NiPoint3 mouth{}, f{};

        if (!mp || !shooter || shooter->GetFormID() != Flight::Get().GetShared().dragonID || !MouthPoint(shooter.get(), mouth, &f)) {
            std::lock_guard l(g_fbMutex);
            g_fb[i].pictures = 0;
            continue;
        }
        auto* r3 = mp->Get3D();
        bool held = false;
        if (sl.hold) {
            const RE::NiPoint3 now = mp->data.location;
            if ((now - sl.lastSet).Length() < 1.0f && Finite(mouth) && (mouth - now).Length() < 1500.0f) {
                mp->data.location = mouth;
                if (r3) {
                    r3->local.translate = mouth;
                    RE::NiUpdateData ud{};
                    UpdateWorldTree(r3, ud);
                }
                sl.lastSet = mouth;
                held = true;
            } else {
                sl.hold = false;
            }
        }
        if (sl.log) {
            const RE::NiPoint3 at = r3 ? r3->world.translate : mp->GetPosition();
            RE::NiPoint3 r{f.y, -f.x, 0.0f};
            r = r / std::max(r.Length(), 1e-3f);
            const RE::NiPoint3 u{r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x};
            const RE::NiPoint3 dv = at - mouth;
            spdlog::info("Fireball {:08X} picture {}: drawn {:.0f} from the mouth (f {:.0f} u {:.0f} r {:.0f}; f = along the snout, u = up from the head); "
                         "launched {:.0f} from where the mouth is now; 3D {}{}",
                         mp->GetFormID(), 7 - sl.pictures, dv.Length(), dv.Dot(f), dv.Dot(u), dv.Dot(r), (sl.origin - mouth).Length(), r3 ? "drawn" : "NOT loaded",
                         held ? " (held on the mouth: not moving yet)" : "");
        }
        std::lock_guard l(g_fbMutex);
        if (g_fb[i].h == sl.h) {
            g_fb[i].lastSet = sl.lastSet;
            g_fb[i].hold = sl.hold;
            --g_fb[i].pictures;
        }
    }
}

void BreathOrderSample(int a_point) {
    auto& o = g_order;
    if (!o.armed || o.decided || !o.data) return;
    auto* psd = netimmerse_cast<RE::NiPSysData*>(o.data.get());
    const int n = std::min<int>(o.data->numVertices, o.data->maxNumVertices);
    RE::NiPoint3 p{};
    std::uint32_t sg = 0;
    float sp = 0.0f, age = 0.0f;
    if (!psd || !psd->particleInfo || !o.data->positions || o.idx >= n || !PeekParticle(o.data->positions, psd->particleInfo, o.idx, &p, &sg, &sp, &age) ||
        sg != o.sig) {
        o.armed = false;
        o.data = nullptr;
        return;
    }
    if (a_point == 1) {
        if ((p - o.pos).Length() > o.need) ++o.movedPre;
        o.posPre = p;
        return;
    }
    if ((p - o.posPre).Length() > o.need) ++o.movedPost;
    ++o.n;
    o.armed = false;
    o.data = nullptr;
    if (o.n >= 40) {
        const int late = o.movedPre + o.movedPost;
        if (late >= 30 || late <= 10) {
            o.decided = true;
            g_breathLate = late >= 30;
            spdlog::info("Breath particles are advanced {} the projectile's update ({} of {} samples had moved before the picture, {} during it): "
                         "new particles are spread {}", late >= 30 ? "AFTER" : "BEFORE", o.movedPre, o.n, o.movedPost,
                         late >= 30 ? "back from where they will be drawn" : "forward from the mouth");
        } else {
            spdlog::info("Breath particle order unclear ({} of {} samples moved before the picture, {} during it) - measuring again", o.movedPre, o.n, o.movedPost);
            o.n = o.movedPre = o.movedPost = 0;
        }
    }
}

float PrecisionCapsuleLength(RE::Actor* a) {
    static PrecisionApi* api = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (const HMODULE m = ::GetModuleHandleA("Precision.dll")) {
            using Req = void* (*)(std::uint8_t);
            if (const auto req = reinterpret_cast<Req>(::GetProcAddress(m, "RequestPluginAPI"))) api = static_cast<PrecisionApi*>(req(0));
        }
        spdlog::info("Precision interface for the capsule probe: {}", api ? "found" : "not there");
    }
    if (!api || !a) return -1.0f;
    return api->GetAttackCollisionCapsuleLength(a->GetHandle(), 1);
}

namespace {
struct IVSmoothCam {
    virtual std::uint32_t GetInterfaceVersion() const noexcept = 0;
    virtual std::uint8_t RequestCameraControl(SKSE::PluginHandle a_myHandle) noexcept = 0;
    virtual std::uint8_t RequestCrosshairControl(SKSE::PluginHandle a_myHandle, bool a_restore) noexcept = 0;
    virtual std::uint8_t RequestStealthMeterControl(SKSE::PluginHandle a_myHandle, bool a_restore) noexcept = 0;
    virtual SKSE::PluginHandle GetCameraOwner() const noexcept = 0;
    virtual SKSE::PluginHandle GetCrosshairOwner() const noexcept = 0;
    virtual SKSE::PluginHandle GetStealthMeterOwner() const noexcept = 0;
    virtual std::uint8_t ReleaseCameraControl(SKSE::PluginHandle a_myHandle) noexcept = 0;
    virtual std::uint8_t ReleaseCrosshairControl(SKSE::PluginHandle a_myHandle) noexcept = 0;
};

struct SmoothCamReqContainer {
    std::uint8_t interfaceVersion = 2;
    void* interfaceInstance = nullptr;
};
static_assert(sizeof(SmoothCamReqContainer) == 0x10);

struct SmoothCamExchangeMsg {
    std::uint32_t type = 0x9007CA50u;
    bool outbound = false;
    SmoothCamReqContainer* payload = nullptr;
};
static_assert(sizeof(SmoothCamExchangeMsg) == 0x10);

struct IVTDM1 {
    virtual DWORD GetTDMThreadId() const noexcept = 0;
    virtual bool GetDirectionalMovementState() const noexcept = 0;
    virtual bool GetTargetLockState() const noexcept = 0;
    virtual RE::ActorHandle GetCurrentTarget() const noexcept = 0;
    virtual std::uint8_t RequestDisableDirectionalMovement(SKSE::PluginHandle a_myHandle) noexcept = 0;
    virtual std::uint8_t RequestDisableHeadtracking(SKSE::PluginHandle a_myHandle) noexcept = 0;
    virtual SKSE::PluginHandle GetDisableDirectionalMovementOwner() const noexcept = 0;
    virtual SKSE::PluginHandle GetDisableHeadtrackingOwner() const noexcept = 0;
    virtual std::uint8_t ReleaseDisableDirectionalMovement(SKSE::PluginHandle a_myHandle) noexcept = 0;
    virtual std::uint8_t ReleaseDisableHeadtracking(SKSE::PluginHandle a_myHandle) noexcept = 0;
};

std::atomic<IVSmoothCam*> g_smoothCam{nullptr};
std::atomic<IVTDM1*> g_tdm{nullptr};
std::atomic<bool> g_scListenerRegistered{false};
std::atomic<bool> g_scCamHeld{false}, g_scCrossHeld{false};
std::atomic<bool> g_tdmDirDisabled{false}, g_tdmHeadDisabled{false};
std::mutex g_extApiMutex;

void OnSmoothCamMessage(SKSE::MessagingInterface::Message* m) {
    if (!m || m->type != 0 || m->dataLen != 0x10 || !m->data) return;
    const auto* bytes = static_cast<const std::uint8_t*>(m->data);

    if (bytes[0] != 1) {
        spdlog::warn("SmoothCam API reported InterfaceError (code {})", bytes[0]);
        return;
    }
    const auto* container = *reinterpret_cast<const std::uint8_t* const*>(bytes + 8);
    if (!container) return;
    auto* inst = *reinterpret_cast<IVSmoothCam* const*>(container + 0);
    const std::uint8_t ver = container[8];
    if (inst) {
        g_smoothCam.store(inst);
        spdlog::info("SmoothCam API connected (interface v{})", static_cast<int>(ver) + 1);
    }
}

}

void RegisterSmoothCamListener() {
    if (g_scListenerRegistered.exchange(true)) return;
    if (!::GetModuleHandleW(L"SmoothCam.dll")) return;
    if (auto* msg = SKSE::GetMessagingInterface()) {
        if (msg->RegisterListener("SmoothCam", OnSmoothCamMessage)) {
            spdlog::info("Registered SmoothCam messaging listener");
        } else {
            g_scListenerRegistered = false;
        }
    }
}

void ConnectExternalAPIs() {
    RegisterSmoothCamListener();
    if (!g_smoothCam.load() && ::GetModuleHandleW(L"SmoothCam.dll")) {
        if (auto* msg = SKSE::GetMessagingInterface()) {
            SmoothCamReqContainer req{};
            req.interfaceVersion = 2;
            SmoothCamExchangeMsg ex{};
            ex.type = 0x9007CA50u;
            ex.outbound = false;
            ex.payload = &req;
            msg->Dispatch(0, &ex, sizeof(ex), "SmoothCam");
        }
    }
    if (!g_tdm.load()) {
        if (HMODULE hTdm = ::GetModuleHandleW(L"TrueDirectionalMovement.dll")) {
            using RequestPluginAPI_t = void*(__cdecl*)(int);
            if (auto fn = reinterpret_cast<RequestPluginAPI_t>(::GetProcAddress(hTdm, "RequestPluginAPI"))) {
                if (auto* api = static_cast<IVTDM1*>(fn(0))) {
                    g_tdm.store(api);
                    spdlog::info("TrueDirectionalMovement API connected");
                }
            }
        }
    }
}

void SyncExternalCameraAPIs(bool a_ridingSteeredDragon, bool a_firstPerson) {
    if (g_pluginHandle == kInvalidHandle) return;
    auto* sc = g_smoothCam.load(std::memory_order_relaxed);
    auto* tdm = g_tdm.load(std::memory_order_relaxed);
    const bool wantSC = a_ridingSteeredDragon && a_firstPerson;
    const bool wantTdmDir = a_ridingSteeredDragon;
    const bool wantTdmHead = a_ridingSteeredDragon && a_firstPerson;

    const bool scMatch = !sc || (g_scCamHeld.load(std::memory_order_relaxed) == wantSC &&
                                 g_scCrossHeld.load(std::memory_order_relaxed) == wantSC);
    const bool tdmMatch = !tdm || (g_tdmDirDisabled.load(std::memory_order_relaxed) == wantTdmDir &&
                                   g_tdmHeadDisabled.load(std::memory_order_relaxed) == wantTdmHead);
    if (scMatch && tdmMatch) return;

    std::lock_guard lock(g_extApiMutex);
    if (sc) {
        if (wantSC) {
            if (!g_scCamHeld.load()) {
                const auto r = sc->RequestCameraControl(g_pluginHandle);
                if (r == 0 || r == 3) {
                    g_scCamHeld = true;
                    static bool s_logged = false;
                    if (!s_logged) {
                        s_logged = true;
                        spdlog::info("SmoothCam: yielded camera control to Dragon Riding Overhaul during First Person");
                    }
                }
            }
            if (!g_scCrossHeld.load()) {
                const auto r = sc->RequestCrosshairControl(g_pluginHandle, true);
                if (r == 0 || r == 3) g_scCrossHeld = true;
            }
        } else {
            if (g_scCamHeld.load()) {
                sc->ReleaseCameraControl(g_pluginHandle);
                g_scCamHeld = false;
            }
            if (g_scCrossHeld.load()) {
                sc->ReleaseCrosshairControl(g_pluginHandle);
                g_scCrossHeld = false;
            }
        }
    }
    if (tdm) {
        if (wantTdmDir && !g_tdmDirDisabled.load()) {
            const auto r = tdm->RequestDisableDirectionalMovement(g_pluginHandle);
            if (r == 0 || r == 3) {
                g_tdmDirDisabled = true;
                static bool s_logged = false;
                if (!s_logged) {
                    s_logged = true;
                    spdlog::info("TDM: disabled ground directional movement & target lock while riding steered dragon");
                }
            }
        } else if (!wantTdmDir && g_tdmDirDisabled.load()) {
            tdm->ReleaseDisableDirectionalMovement(g_pluginHandle);
            g_tdmDirDisabled = false;
        }
        if (wantTdmHead && !g_tdmHeadDisabled.load()) {
            const auto r = tdm->RequestDisableHeadtracking(g_pluginHandle);
            if (r == 0 || r == 3) g_tdmHeadDisabled = true;
        } else if (!wantTdmHead && g_tdmHeadDisabled.load()) {
            tdm->ReleaseDisableHeadtracking(g_pluginHandle);
            g_tdmHeadDisabled = false;
        }
    }
}

void RegisterSinks() {
    {
        REL::Relocation<std::uintptr_t> vtOut{RE::VTABLE_Character[2]};
        g_graphEventOut = vtOut.write_vfunc(0x1, GraphEventOut);
        spdlog::info("Graph event-out hook installed (Character, slot 1; the one before it: {})", ModuleOf(g_graphEventOut.address()));
    }
    {
        REL::Relocation<std::uintptr_t> vtCam{RE::VTABLE_DragonCameraState[0]};
        g_camUpdateRotation = vtCam.write_vfunc(0xE, CamUpdateRotation);
        g_camHandleLookInput = vtCam.write_vfunc(0xF, CamHandleLookInput);
        spdlog::info("DragonCameraState hooks installed (UpdateRotation before us: {}, HandleLookInput before us: {})",
                     ModuleOf(g_camUpdateRotation.address()), ModuleOf(g_camHandleLookInput.address()));
    }
    if (auto* src = RE::ScriptEventSourceHolder::GetSingleton()) {
        src->AddEventSink<RE::TESActivateEvent>(&g_activateSink);
        spdlog::info("Activation sink registered (gear held from the moment a flying mount is activated)");
        src->AddEventSink<RE::TESHitEvent>(&g_hitSink);
        src->AddEventSink<RE::TESDeathEvent>(&g_deathSink);
        spdlog::info("Hit and death sinks registered (hit / kill feedback)");
    }
    sound::Preload(Cfg().killSoundChoice);
    ResolveApocryphaMessages();

}

void InstallDescriptionOverride() {
    static bool s_tried = false;
    if (s_tried) return;
    s_tried = true;
    const REL::Relocation<std::uintptr_t> getDesc{RELOCATION_ID(14399, 14552)};
    const auto* code = reinterpret_cast<const std::uint8_t*>(getDesc.address());
    const bool hookedBefore = code[0] == 0xE9 || (code[0] == 0xFF && code[1] == 0x25);
    InstallDetour(getDesc.address(), reinterpret_cast<const void*>(&GetDescriptionHook), "TESDescription::GetDescription",
                  &g_getDescription);
    spdlog::info("Apocrypha tutorial override: {} (another plugin hooked it first: {}, Dynamic String Distributor loaded: {})",
                 g_getDescription ? "on" : "OFF - prologue mismatch", hookedBefore,
                 ::GetModuleHandleW(L"DynamicStringDistributor.dll") != nullptr);
}

void Install() {
    {
        REL::Relocation<std::uintptr_t> vt{RE::VTABLE_PlayerCharacter[0]};
        g_playerUpdate = vt.write_vfunc(0xAD, PlayerUpdate);
    }
    {
        REL::Relocation<std::uintptr_t> vt{RE::VTABLE_Character[0]};
        g_charUpdate = vt.write_vfunc(0xAD, CharUpdate);
        g_charWeaponSwing = vt.write_vfunc(0xEF, CharWeaponSwing);
        g_processInWater = vt.write_vfunc(0x9C, ProcessInWater);
    }
    {
        REL::Relocation<std::uintptr_t> vt{RE::VTABLE___FastTravelConfirmCallback[0]};
        g_fastTravelConfirm = vt.write_vfunc(0x1, FastTravelConfirmRun);
    }
    InstallAnimHook();
    {
        REL::Relocation<std::uintptr_t> vtIn{RE::VTABLE_Character[3]};
        g_notifyGraph = vtIn.write_vfunc(0x1, NotifyGraph);
        spdlog::info("Graph event hooks installed (Character: NotifyAnimationGraph, animation graph events)");
    }
    frame::Install();
    if (Cfg().frameProbe) probe::Install();
    {
        REL::Relocation<std::uintptr_t> vt{RE::VTABLE_hkbBehaviorGraph[0]};
        g_bgUpdate = vt.write_vfunc(0x05, BGUpdate);
        g_bgGenerate = vt.write_vfunc(0x17, BGGenerate);
        spdlog::info("Graph hooks installed (hkbBehaviorGraph Update/Generate)");
    }
    {
        REL::Relocation<std::uintptr_t> vtTw{RE::VTABLE_BSTweenerModifier[0]};
        g_tweenerModify = vtTw.write_vfunc(0x17, TweenerModify);
        REL::Relocation<std::uintptr_t> vtTd{RE::VTABLE_Character[7]};
        g_transformDeltaSink = vtTd.write_vfunc(0x1, TransformDeltaSink);
        spdlog::info("Tweener & TransformDelta hooks installed (BSTweenerModifier::Modify, Character BSTransformDeltaEvent)");
    }
    CanProcess<Kind::kJump>::Install(RE::VTABLE_JumpHandler[0]);
    CanProcess<Kind::kSneak>::Install(RE::VTABLE_SneakHandler[0]);
    CanProcess<Kind::kAttack>::Install(RE::VTABLE_AttackBlockHandler[0]);
    CanProcess<Kind::kActivate>::Install(RE::VTABLE_ActivateHandler[0]);
    CanProcess<Kind::kMovement>::Install(RE::VTABLE_MovementHandler[0]);
    CanProcess<Kind::kShout>::Install(RE::VTABLE_ShoutHandler[0]);

    {
        REL::Relocation<std::uintptr_t> vt{RE::VTABLE_FlameProjectile[0]};
        g_flameProcess3D = vt.write_vfunc(0xA9, FlameProcess3D);
        g_flameUpdateImpl = vt.write_vfunc(0xAB, FlameUpdateImpl);
        g_flameGetGravity = vt.write_vfunc(0xB5, FlameGetGravity);
        g_flameRunTargetPick = vt.write_vfunc(0xB7, FlameRunTargetPick);
        g_flameHandle3D = vt.write_vfunc(0xC0, FlameHandle3DLoaded);
    }
    {
        REL::Relocation<std::uintptr_t> vt{RE::VTABLE_ConeProjectile[0]};
        g_coneGetGravity = vt.write_vfunc(0xB5, ConeGetGravity);
        g_coneHandle3D = vt.write_vfunc(0xC0, ConeHandle3DLoaded);
    }
    {
        REL::Relocation<std::uintptr_t> vt{RE::VTABLE_MissileProjectile[0]};
        g_missileUpdate3D = vt.write_vfunc(0xAD, MissileUpdate3D);
        g_missileHandle3D = vt.write_vfunc(0xC0, MissileHandle3DLoaded);
    }
    {
        REL::Relocation<std::uintptr_t> vt{RE::VTABLE_Explosion[0]};
        g_explInit = vt.write_vfunc(0xA2, ExplosionInitialize);
        g_explUpdate = vt.write_vfunc(0xA3, ExplosionUpdate);
    }

    {
        const REL::Relocation<std::uintptr_t> upd{RELOCATION_ID(35565, 36564)};
        const REL::Relocation<std::uintptr_t> draw{RELOCATION_ID(35556, 36555)};
        const std::uintptr_t drawSite = FindCallTo(upd.address(), 0x1400, draw.address(), REL::Module::IsAE() ? 0xA97 : -1);
        const bool newer = REL::Module::get().version() >= REL::Version(1, 7, 99, 0);

        const std::size_t scanStart = drawSite ? static_cast<std::size_t>(drawSite - upd.address() + 5) : newer ? 0xAAE : (REL::Module::IsAE() ? 0x900 : 0x500);

        const std::ptrdiff_t lateHint = !REL::Module::IsAE() ? 0x748 : newer ? 0xC38 : 0xC26;
        const std::uintptr_t site = FindNullsubCall(upd.address(), scanStart, 0x1400, lateHint);
        if (site != 0) {
            g_lateOrig = SKSE::GetTrampoline().write_call<5>(site, LateThunk);
            Flight::Get().SetLateHooked(true);
            spdlog::info("Late-frame hook installed (Main::Update+{:#x}, after the actor jobs): rider seating", site - upd.address());
        } else {
            spdlog::warn("Late-frame hook NOT installed: no nullsub call found in Main::Update - the rider is not re-seated after the actor jobs (the meters are driven from the draw hook instead) | at +{:#x}: {}", lateHint,
                         DescribeCallSite(upd.address() + lateHint));
        }
    }
    if (REL::Module::IsAE()) {
        const REL::Relocation<std::uintptr_t> setup{REL::ID(44222)};
        const REL::Relocation<std::uintptr_t> target{RELOCATION_ID(19363, 19790)};
        const std::uintptr_t site = FindCallTo(setup.address(), 0x900, target.address(), 0x484);
        if (site != 0) {
            g_newFlameSetPos = SKSE::GetTrampoline().write_call<5>(site, NewFlameSetPos);
            spdlog::info("New-flame hook installed (44222+{:#x}): the ridden dragon's new breath starts on the mouth", site - setup.address());
        } else {
            spdlog::warn("New-flame hook NOT installed: call to SetPos not found in 44222 - a new breath's first flames start at the magic node");
        }
    }
    const REL::Relocation<std::uintptr_t> launch{RELOCATION_ID(42928, 44108)};
    g_launch = InstallDetour(launch.address(), reinterpret_cast<const void*>(&Launch), "Projectile::Launch");
    const REL::Relocation<std::uintptr_t> hitPop{RELOCATION_ID(42832, 44001)};
    g_hitDataPopulate = InstallDetour(hitPop.address(), reinterpret_cast<const void*>(&HitDataPopulate), "HitData::Populate");
    const REL::Relocation<std::uintptr_t> doDamage{RELOCATION_ID(36345, 37335)};
    InstallDetour(doDamage.address(), reinterpret_cast<const void*>(&DoDamage), "Actor::DoDamage", &g_doDamage);
    spdlog::info("Hooks installed (projectile aim {}, melee damage {}, Apocrypha tutorial override deferred to the first game load)",
                 g_launch ? "on" : "OFF - prologue mismatch",
                 g_hitDataPopulate ? "HitData::Populate" : "WeaponSwing fallback");
}

}
