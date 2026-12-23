// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "flight.h"
#include "hooks.h"

#include "frame.h"
#include "globals.h"
#include "smp.h"
#include "voice.h"
#include "audio.h"
#include "perf.h"
#include "sound.h"
#include "wake.h"

#include <cstring>
#include <functional>

namespace df {
namespace {
using StartVoiceShoutCast_t = std::uintptr_t (*)(RE::Character*, RE::TESShout*, std::uint32_t, RE::Actor*);
using InitiateForcedLanding_t = void (*)(RE::Actor*, RE::TESForm*, bool, bool);

bool StartVoiceShoutCast(RE::Character* a, RE::TESShout* s, std::uint32_t w, RE::Actor* t) {
    static REL::Relocation<StartVoiceShoutCast_t> fn{RELOCATION_ID(37850, 38804)};
    const auto r = fn(a, s, w, t);
    const bool ok = (r & 0xFF) != 0;
    spdlog::debug("StartVoiceShoutCast({}, word {}, target {}) -> {:#x} ({})", s ? s->GetName() : "null", w,
                  t ? t->GetName() : "none", r, ok ? "started" : "refused");
    return ok;
}

void InitiateForcedLanding(RE::Actor* a, RE::TESForm* target, bool f3, bool f4) {
    static REL::Relocation<InitiateForcedLanding_t> fn{RELOCATION_ID(36417, 37411)};
    fn(a, target, f3, f4);
}

RE::NiPoint3 Normalized(const RE::NiPoint3& v) {
    const float l = v.Length();
    return l > 1e-5f ? v / l : RE::NiPoint3{0, 1, 0};
}

bool IsFlyingRace(RE::Actor* a) {
    auto* race = a ? a->GetRace() : nullptr;
    return race && race->data.flags.any(RE::RACE_DATA::Flag::kFlies);
}

bool ContainsICase(const char* a_haystack, std::string_view a_needle) {
    if (!a_haystack || !*a_haystack) return false;
    const std::string_view h(a_haystack);
    if (h.size() < a_needle.size()) return false;
    for (std::size_t i = 0; i + a_needle.size() <= h.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < a_needle.size(); ++j) {
            const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(h[i + j])));
            const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(a_needle[j])));
            if (a != b) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

bool IsInApocrypha(RE::Actor* d, RE::PlayerCharacter* pl) {
    static RE::TESWorldSpace* s_apocrypha = nullptr;
    static bool s_lookedUp = false;
    if (!s_lookedUp) {
        s_lookedUp = true;
        if (auto* dh = RE::TESDataHandler::GetSingleton()) {
            s_apocrypha = dh->LookupForm<RE::TESWorldSpace>(0x01C0B2, "Dragonborn.esm");
        }
    }
    auto checkWS = [&](RE::TESWorldSpace* ws) {
        if (!ws) return false;
        if (s_apocrypha && ws == s_apocrypha) return true;
        if (ContainsICase(ws->GetFormEditorID(), "apocrypha")) return true;
        if (ContainsICase(ws->GetName(), "apocrypha")) return true;
        return false;
    };
    auto checkCell = [&](RE::TESObjectCELL* cell) {
        if (!cell) return false;
        if (ContainsICase(cell->GetFormEditorID(), "apocrypha")) return true;
        if (ContainsICase(cell->GetName(), "apocrypha")) return true;
        return false;
    };
    if (pl && (checkWS(pl->GetWorldspace()) || checkCell(pl->GetParentCell()))) return true;
    if (d && (checkWS(d->GetWorldspace()) || checkCell(d->GetParentCell()))) return true;
    return false;
}

RE::TESObjectCELL* LoadedCellAt(const RE::NiPoint3& p);

std::optional<float> WaterHeightAt(RE::Actor* d, const RE::NiPoint3& p) {
    if (auto* cell = LoadedCellAt(p)) {
        float w = -RE::NI_INFINITY;
        if (cell->GetWaterHeight(p, w) && w > -1.0e6f && w < 1.0e6f) return w;
        if (auto* tes = RE::TES::GetSingleton()) {
            const float tw = tes->GetWaterHeight(p, cell);
            if (tw > -1.0e6f && tw < 1.0e6f) return tw;
        }
    }
    if (d) {
        if (auto* cell = d->GetParentCell(); cell && (cell->formFlags & 0x2000) == 0) {
            float w = -RE::NI_INFINITY;
            if (cell->GetWaterHeight(p, w) && w > -1.0e6f && w < 1.0e6f) return w;
        }
    }
    return std::nullopt;
}

std::optional<float> GroundHeight(RE::Actor* d, const RE::NiPoint3& p) {
    float h = 0.0f;
    std::optional<float> out;
    if (auto* tes = RE::TES::GetSingleton(); tes && tes->GetLandHeight(p, h)) out = h;
    if (auto w = WaterHeightAt(d, p)) out = out ? std::max(*out, *w) : *w;
    return out;
}

std::optional<float> RayFraction(RE::Actor* d, const RE::NiPoint3& from, const RE::NiPoint3& to);

std::optional<float> GroundBelow(RE::Actor* d, const RE::NiPoint3& p) {
    std::optional<float> out = GroundHeight(d, p);
    const RE::NiPoint3 from = p - RE::NiPoint3{0, 0, 60.0f};
    const RE::NiPoint3 to = from - RE::NiPoint3{0, 0, 30000.0f};
    if (auto f = RayFraction(d, from, to)) {
        const float z = from.z + (to.z - from.z) * *f;
        out = out ? std::max(*out, z) : z;
    }
    return out;
}

bool SolidLayer(RE::COL_LAYER l) {
    using L = RE::COL_LAYER;
    switch (l) {
    case L::kStatic:
    case L::kAnimStatic:
    case L::kTransparent:
    case L::kTrees:
    case L::kProps:
    case L::kTerrain:
    case L::kGround:
    case L::kDebrisLarge:
    case L::kTransparentSmall:
    case L::kInvisibleWall:
    case L::kTransparentSmallAnim:
    case L::kStairHelper:
        return true;
    default:
        return false;
    }
}

bool BlockingLayer(RE::COL_LAYER l) {
    using L = RE::COL_LAYER;
    switch (l) {
    case L::kStatic:
    case L::kTerrain:
    case L::kGround:
    case L::kTransparent:
        return true;
    default:
        return false;
    }
}

std::atomic<int> g_raySkips{0};
std::atomic<int> g_lastSkipLayer{-1};

struct RayHit {
    float frac = 1.0f;
    RE::NiPoint3 normal{};
    RE::COL_LAYER layer = RE::COL_LAYER::kUnidentified;
};
using LayerTest = bool (*)(RE::COL_LAYER);

std::optional<RayHit> RayCast(RE::Actor* d, const RE::NiPoint3& from, const RE::NiPoint3& to, LayerTest accept) {
    auto* cell = d->GetParentCell();
    auto* world = cell ? cell->GetbhkWorld() : nullptr;
    if (!world) return std::nullopt;
    const float s = RE::bhkWorld::GetWorldScale();
    const RE::NiPoint3 seg = to - from;
    const float len = std::max(1.0f, seg.Length());
    float start = 0.0f;
    for (int i = 0; i < 8 && start < 1.0f; ++i) {
        const RE::NiPoint3 a = from + seg * start;
        RE::bhkPickData pick{};
        pick.rayInput.from = RE::hkVector4(a.x * s, a.y * s, a.z * s, 0.0f);
        pick.rayInput.to = RE::hkVector4(to.x * s, to.y * s, to.z * s, 0.0f);
        pick.rayInput.filterInfo.filter = static_cast<std::uint32_t>(RE::COL_LAYER::kLOS);
        world->PickObject(pick);
        if (!pick.rayOutput.HasHit()) return std::nullopt;
        const float f = start + (1.0f - start) * pick.rayOutput.hitFraction;
        const auto layer = pick.rayOutput.rootCollidable->GetCollisionLayer();
        if (accept(layer)) {
            RayHit h;
            h.frac = f;
            h.layer = layer;
            const auto& q = pick.rayOutput.normal.quad;
            const RE::NiPoint3 n{q.m128_f32[0], q.m128_f32[1], q.m128_f32[2]};
            const float nl = n.Length();
            if (Finite(n) && nl > 0.5f && nl < 1.5f) h.normal = n / nl;
            return h;
        }
        ++g_raySkips;
        g_lastSkipLayer = static_cast<int>(layer);
        start = f + 15.0f / len;
    }
    return std::nullopt;
}

std::optional<float> RayFraction(RE::Actor* d, const RE::NiPoint3& from, const RE::NiPoint3& to) {
    if (const auto h = RayCast(d, from, to, SolidLayer)) return h->frac;
    return std::nullopt;
}

std::optional<float> SurfaceUnder(RE::Actor* d, const RE::NiPoint3& p, float above, float depth) {
    const RE::NiPoint3 from = p + RE::NiPoint3{0, 0, above};
    const RE::NiPoint3 to = p - RE::NiPoint3{0, 0, depth};
    if (auto f = RayFraction(d, from, to)) return from.z + (to.z - from.z) * *f;
    return std::nullopt;
}

int g_camAxis = 0;
float g_camSign = 1.0f;

void ReadCamera(RE::NiPoint3& pos, RE::NiPoint3& fwd) {
    if (auto* cam = RE::Main::WorldRootCamera()) {
        const auto& r = cam->world.rotate;
        const RE::NiPoint3 axis{r.entry[0][g_camAxis], r.entry[1][g_camAxis], r.entry[2][g_camAxis]};
        const RE::NiPoint3 p = cam->world.translate;
        if (!Finite(axis) || !Finite(p)) return;
        fwd = Normalized(axis * g_camSign);
        pos = p;
    }
}

void CalibrateCameraAxis(const RE::NiPoint3& subject) {
    auto* cam = RE::Main::WorldRootCamera();
    if (!cam) return;
    const auto& r = cam->world.rotate;
    const RE::NiPoint3 toSubject = Normalized(subject - cam->world.translate);
    float best = -2.0f;
    for (int c = 0; c < 3; ++c) {
        for (float sgn : {1.0f, -1.0f}) {
            const RE::NiPoint3 axis = RE::NiPoint3{r.entry[0][c], r.entry[1][c], r.entry[2][c]} * sgn;
            const float d = Normalized(axis).Dot(toSubject);
            if (d > best) {
                best = d;
                g_camAxis = c;
                g_camSign = sgn;
            }
        }
    }
    spdlog::info("Camera view axis: column {} sign {:+.0f} (alignment with rider {:.2f})", g_camAxis, g_camSign, best);
}

RE::TESObjectCELL* LoadedCellAt(const RE::NiPoint3& p) {
    auto* tes = RE::TES::GetSingleton();
    auto* cell = tes ? tes->GetCell(p) : nullptr;
    return cell && cell->IsAttached() ? cell : nullptr;
}

float DistanceToUnloaded(const RE::NiPoint3& from, const RE::NiPoint3& dir, float a_max) {
    if (!LoadedCellAt(from)) return 0.0f;
    float t = 0.0f;
    RE::NiPoint3 p = from;
    for (int i = 0; i < 8; ++i) {
        const float cx = std::floor(p.x / 4096.0f), cy = std::floor(p.y / 4096.0f);
        float tx = 1.0e9f, ty = 1.0e9f;
        if (dir.x > 1e-4f) tx = ((cx + 1.0f) * 4096.0f - p.x) / dir.x;
        else if (dir.x < -1e-4f) tx = (cx * 4096.0f - p.x) / dir.x;
        if (dir.y > 1e-4f) ty = ((cy + 1.0f) * 4096.0f - p.y) / dir.y;
        else if (dir.y < -1e-4f) ty = (cy * 4096.0f - p.y) / dir.y;
        t += std::min(tx, ty) + 2.0f;
        if (!(t < a_max)) return -1.0f;
        p = from + dir * t;
        if (!LoadedCellAt(p)) return t;
    }
    return -1.0f;
}

using M3 = RE::NiMatrix3;
M3 MMul(const M3& a, const M3& b) {
    M3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r.entry[i][j] = a.entry[i][0] * b.entry[0][j] + a.entry[i][1] * b.entry[1][j] + a.entry[i][2] * b.entry[2][j];
    return r;
}
M3 MT(const M3& a) {
    M3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.entry[i][j] = a.entry[j][i];
    return r;
}
RE::NiPoint3 MV(const M3& m, const RE::NiPoint3& v) {
    return {m.entry[0][0] * v.x + m.entry[0][1] * v.y + m.entry[0][2] * v.z,
            m.entry[1][0] * v.x + m.entry[1][1] * v.y + m.entry[1][2] * v.z,
            m.entry[2][0] * v.x + m.entry[2][1] * v.y + m.entry[2][2] * v.z};
}
bool MFinite(const RE::NiTransform& t) {
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            if (!std::isfinite(t.rotate.entry[i][j])) return false;
    return Finite(t.translate) && std::isfinite(t.scale);
}
bool SameT(const RE::NiTransform& a, const RE::NiTransform& b) { return std::memcmp(&a, &b, sizeof(RE::NiTransform)) == 0; }

M3 MAxis(const RE::NiPoint3& k, float a) {
    const float c = std::cos(a), s = std::sin(a), t = 1.0f - c;
    M3 r;
    r.entry[0][0] = c + k.x * k.x * t;
    r.entry[0][1] = k.x * k.y * t - k.z * s;
    r.entry[0][2] = k.x * k.z * t + k.y * s;
    r.entry[1][0] = k.y * k.x * t + k.z * s;
    r.entry[1][1] = c + k.y * k.y * t;
    r.entry[1][2] = k.y * k.z * t - k.x * s;
    r.entry[2][0] = k.z * k.x * t - k.y * s;
    r.entry[2][1] = k.z * k.y * t + k.x * s;
    r.entry[2][2] = c + k.z * k.z * t;
    return r;
}
bool StartsWith(const RE::NiAVObject* o, std::string_view prefix) {
    return o && !o->name.empty() && std::string_view(o->name.c_str()).rfind(prefix, 0) == 0;
}
void CollectGear(RE::NiAVObject* o, std::vector<std::pair<RE::NiPointer<RE::NiAVObject>, RE::NiTransform>>& out) {
    if (!o) return;
    if (StartsWith(o, "MOV ")) out.emplace_back(RE::NiPointer<RE::NiAVObject>(o), o->local);
    if (auto* n = o->AsNode())
        for (auto& c : n->GetChildren()) CollectGear(c.get(), out);
}

}

bool CurrentViewForward(RE::NiPoint3& a_fwd) {
    RE::NiPoint3 pos{}, fwd{};
    ReadCamera(pos, fwd);
    if (!Finite(fwd) || fwd.Length() < 0.5f) return false;
    a_fwd = fwd;
    return true;
}

namespace {
bool Knockable(RE::Actor* a, const Config& c) {
    if (!a || a->IsPlayerRef() || a->IsDead() || a->IsGhost() || a->IsOnMount()) return false;
    if (!c.knockAllies && a->IsPlayerTeammate()) return false;
    const auto* race = a->GetRace();
    if (!race) return false;
    using F = RE::RACE_DATA::Flag;
    if (race->data.flags.any(F::kNoKnockdowns) || race->data.flags.any(F::kFlies)) return false;
    return true;
}

void EngineSetFlyState(RE::Actor* a, RE::FLY_STATE s) {
    if (!a) return;
    using func_t = bool (*)(RE::Actor*, std::uint32_t);
    static REL::Relocation<func_t> fn{RELOCATION_ID(36922, 37947)};
    fn(a, static_cast<std::uint32_t>(s));
}

bool EngineDismount(RE::Actor* a) {
    if (!a) return false;
    using func_t = bool (*)(RE::Actor*);
    static REL::Relocation<func_t> fn{RELOCATION_ID(36882, 37906)};
    return fn(a);
}

const char* WalledCityAt(RE::Actor* d, const RE::NiPoint3& p) {
    static constexpr const char* kCity[] = {"Whiterun", "Solitude", "Windhelm", "Riften", "Markarth"};
    struct Row {
        std::int16_t city, y, x0, x1;
    };
    static constexpr Row kRows[] = {
        {0, -11, 22, 25}, {0, -10, 20, 26}, {0, -9, 18, 26}, {0, -8, 18, 26}, {0, -7, 18, 26}, {0, -6, 18, 29},
        {0, -5, 18, 29}, {0, -4, 19, 29}, {0, -3, 19, 28}, {0, -2, 19, 28}, {0, -1, 24, 28}, {0, 0, 24, 29},
        {0, 1, 24, 29}, {0, 2, 25, 28}, {0, 3, 26, 27}, {1, 97, -52, -50}, {1, 98, -52, -50}, {1, 99, -54, -50},
        {1, 100, -64, -51}, {1, 101, -65, -52}, {1, 102, -65, -53}, {1, 103, -65, -53}, {1, 104, -64, -53}, {1, 105, -63, -56},
        {1, 106, -63, -57}, {1, 107, -61, -56}, {1, 108, -60, -56}, {1, 109, -58, -58}, {2, 33, 131, 134}, {2, 34, 127, 134},
        {2, 35, 127, 134}, {2, 36, 126, 135}, {2, 37, 126, 137}, {2, 38, 127, 137}, {2, 39, 126, 136}, {2, 40, 126, 132},
        {2, 41, 127, 132}, {3, -100, 170, 171}, {3, -99, 168, 171}, {3, -98, 167, 172}, {3, -97, 167, 173}, {3, -96, 167, 173},
        {3, -95, 167, 173}, {3, -94, 168, 173}, {3, -93, 167, 172}, {3, -92, 167, 173}, {3, -91, 168, 171}, {4, -1, -171, -170},
        {4, 0, -174, -170}, {4, 1, -175, -170}, {4, 2, -175, -169}, {4, 3, -175, -169}, {4, 4, -176, -170}, {4, 5, -175, -170},
        {4, 6, -174, -170}, {4, 7, -171, -170}};
    auto* ws = d ? d->GetWorldspace() : nullptr;
    if (!ws || ws->GetFormID() != 0x0000003C) return nullptr;
    const float m = clampf(Cfg().cityMargin, 0.0f, 4096.0f);
    for (const auto& r : kRows) {
        if (p.y < r.y * 1024.0f - m || p.y > (r.y + 1) * 1024.0f + m) continue;
        if (p.x < r.x0 * 1024.0f - m || p.x > (r.x1 + 1) * 1024.0f + m) continue;
        return kCity[r.city];
    }
    return nullptr;
}

const char* CityUnder(RE::Actor* d, const RE::NiPoint3& pos, const RE::NiPoint3& vel) {
    if (!Cfg().noCityLanding) return nullptr;
    if (const char* city = WalledCityAt(d, pos)) return city;
    const float spdH = std::hypot(vel.x, vel.y);
    if (spdH < 50.0f) return nullptr;
    const float ahead = std::min(spdH * 0.9f, 2500.0f);
    return WalledCityAt(d, pos + RE::NiPoint3{vel.x / spdH * ahead, vel.y / spdH * ahead, 0.0f});
}

void SayNoCityLanding(const char* city) {
    static std::uint64_t next = 0;
    const std::uint64_t now = ::GetTickCount64();
    if (now < next) return;
    next = now + 3000;
    const std::string msg = std::format("The dragon will not land inside the walls of {}", city);
    RE::SendHUDMessage::ShowHUDMessage(msg.c_str());
}

bool WorldBounds(RE::Actor* d, RE::NiPoint2& a_lo, RE::NiPoint2& a_hi) {
    static RE::TESWorldSpace* cached = nullptr;
    static bool have = false;
    static RE::NiPoint2 lo{}, hi{};
    auto* ws = d ? d->GetWorldspace() : nullptr;
    if (!ws) return false;
    if (ws != cached) {
        cached = ws;
        lo = ws->minimumCoords;
        hi = ws->maximumCoords;
        if (std::fabs(lo.x) < 600.0f && std::fabs(hi.x) < 600.0f && std::fabs(lo.y) < 600.0f && std::fabs(hi.y) < 600.0f) {
            lo.x *= 4096.0f, lo.y *= 4096.0f, hi.x *= 4096.0f, hi.y *= 4096.0f;
        }
        have = std::isfinite(lo.x) && std::isfinite(hi.x) && std::isfinite(lo.y) && std::isfinite(hi.y) && hi.x - lo.x > 60000.0f && hi.y - lo.y > 60000.0f;
        spdlog::info("World '{}' ({:08X}) extends from ({:.0f},{:.0f}) to ({:.0f},{:.0f}){}", ws->GetFullName() ? ws->GetFullName() : "", ws->GetFormID(), lo.x, lo.y,
                     hi.x, hi.y, have ? " - the dragon turns back at its edge" : " - too small / unknown: no edge kept");
    }
    a_lo = lo;
    a_hi = hi;
    return have;
}

struct BorderPoly {
    std::vector<RE::NiPoint2> pts;
    RE::NiPoint2 centre{};
};

const std::vector<BorderPoly>* WorldBorder(RE::Actor* d) {
    static RE::TESWorldSpace* cached = nullptr;
    static std::vector<BorderPoly> polys;
    auto* ws = d ? d->GetWorldspace() : nullptr;
    if (!ws) return nullptr;
    if (ws != cached) {
        cached = ws;
        polys.clear();
        std::string names;
        if (auto* dh = RE::TESDataHandler::GetSingleton()) {
            for (auto* r : dh->GetFormArray<RE::TESRegion>()) {
                if (!r || r->worldSpace != ws || !r->pointLists) continue;
                if (!(r->formFlags & RE::TESRegion::RecordFlags::kBorderRegion) || (r->formFlags & RE::TESRegion::RecordFlags::kDeleted)) continue;
                for (auto* pl : *r->pointLists) {
                    if (!pl) continue;
                    BorderPoly b;
                    for (auto* p : *pl) {
                        if (p && std::isfinite(p->point.x) && std::isfinite(p->point.y)) b.pts.push_back(p->point);
                    }
                    if (b.pts.size() < 3) continue;
                    double area = 0.0, cx = 0.0, cy = 0.0;
                    for (std::size_t i = 0, n = b.pts.size(); i < n; ++i) {
                        const auto& a = b.pts[i];
                        const auto& c = b.pts[(i + 1) % n];
                        area += static_cast<double>(a.x) * c.y - static_cast<double>(c.x) * a.y;
                        cx += a.x;
                        cy += a.y;
                    }
                    if (std::fabs(area) * 0.5 < 1024.0 * 1024.0) continue;
                    b.centre = {static_cast<float>(cx / b.pts.size()), static_cast<float>(cy / b.pts.size())};
                    polys.push_back(std::move(b));
                    names += std::format("{}{:08X} ({} points)", names.empty() ? "" : ", ", r->GetFormID(), polys.back().pts.size());
                }
            }
        }
        if (polys.empty())
            spdlog::info("World border: none in '{}' - the map's own edge is used", ws->GetFullName() ? ws->GetFullName() : "");
        else
            spdlog::info("World border of '{}': region {} - the dragon turns back there", ws->GetFullName() ? ws->GetFullName() : "", names);
    }
    return polys.empty() ? nullptr : &polys;
}

bool InBorderPoly(const BorderPoly& b, const RE::NiPoint2& p) {
    bool in = false;
    for (std::size_t i = 0, n = b.pts.size(), j = n - 1; i < n; j = i++) {
        const auto& a = b.pts[i];
        const auto& c = b.pts[j];
        if ((a.y > p.y) != (c.y > p.y) && p.x < (c.x - a.x) * (p.y - a.y) / (c.y - a.y) + a.x) in = !in;
    }
    return in;
}

bool InsideBorder(const std::vector<BorderPoly>& ps, const RE::NiPoint2& p) {
    for (const auto& b : ps)
        if (InBorderPoly(b, p)) return true;
    return false;
}

float BorderDist(const std::vector<BorderPoly>& ps, const RE::NiPoint2& p, RE::NiPoint2* a_near = nullptr, RE::NiPoint2* a_inward = nullptr,
                 const BorderPoly** a_poly = nullptr) {
    float best = std::numeric_limits<float>::max();
    for (const auto& b : ps) {
        for (std::size_t i = 0, n = b.pts.size(); i < n; ++i) {
            const auto& a = b.pts[i];
            const auto& c = b.pts[(i + 1) % n];
            const float ex = c.x - a.x, ey = c.y - a.y;
            const float len2 = ex * ex + ey * ey;
            if (len2 < 1.0f) continue;
            const float t = clampf(((p.x - a.x) * ex + (p.y - a.y) * ey) / len2, 0.0f, 1.0f);
            const RE::NiPoint2 q{a.x + ex * t, a.y + ey * t};
            const float dd = std::hypot(p.x - q.x, p.y - q.y);
            if (dd >= best) continue;
            best = dd;
            if (a_near) *a_near = q;
            if (a_poly) *a_poly = &b;
            if (a_inward) {
                const float len = std::sqrt(len2);
                RE::NiPoint2 nrm{-ey / len, ex / len};
                if (!InBorderPoly(b, {q.x + nrm.x * 64.0f, q.y + nrm.y * 64.0f})) nrm = {-nrm.x, -nrm.y};
                *a_inward = nrm;
            }
        }
    }
    return best;
}

RE::NiPoint2 BorderGoal(const std::vector<BorderPoly>& ps, const RE::NiPoint2& p, float depth) {
    RE::NiPoint2 q{}, nrm{};
    const BorderPoly* poly = nullptr;
    BorderDist(ps, p, &q, &nrm, &poly);
    if (!poly) return p;
    for (const float k : {1.0f, 1.5f, 2.0f, 3.0f}) {
        const RE::NiPoint2 g{q.x + nrm.x * depth * k, q.y + nrm.y * depth * k};
        if (InBorderPoly(*poly, g) && BorderDist(ps, g) >= depth * 0.9f) return g;
    }

    for (const float step : {1000.0f, 400.0f, 150.0f}) {
        const RE::NiPoint2 g{q.x + nrm.x * step, q.y + nrm.y * step};
        if (InBorderPoly(*poly, g)) return g;
    }
    return poly->centre;
}

bool LandLayer(RE::COL_LAYER l) {
    using L = RE::COL_LAYER;
    return l == L::kStatic || l == L::kAnimStatic || l == L::kTerrain || l == L::kGround || l == L::kTransparent;
}

std::optional<float> LandSurface(RE::Actor* d, const RE::NiPoint3& p, float above, float depth) {
    const RE::NiPoint3 from = p + RE::NiPoint3{0, 0, above};
    const RE::NiPoint3 to = p - RE::NiPoint3{0, 0, depth};
    if (const auto h = RayCast(d, from, to, LandLayer)) return from.z + (to.z - from.z) * h->frac;
    float land = 0.0f;
    if (auto* tes = RE::TES::GetSingleton(); tes && tes->GetLandHeight(p, land) && land < p.z + above) return land;
    return std::nullopt;
}

bool WaterObjectsAtRaw(RE::TESWaterSystem* a_ws, const RE::NiPoint3* a_p, float* a_best, int* a_seen) {
    __try {
        auto& arr = a_ws->waterObjects;
        const std::uint32_t n = arr.size();
        if (n > 4096) return false;
        for (std::uint32_t i = 0; i < n; ++i) {
            RE::TESWaterObject* wo = arr[i].get();
            if (!wo) continue;
            const float nz = wo->plane.normal.z;
            if (!(std::fabs(nz) > 0.9f)) continue;
            const float z = wo->plane.constant / nz;
            if (!std::isfinite(z) || std::fabs(z) > 1.0e6f) continue;
            const RE::NiPoint3 q{a_p->x, a_p->y, z};
            bool inside = false;
            for (std::uint32_t k = 0; k < wo->multiBounds.size() && k < 64; ++k) {
                RE::BSMultiBoundAABB* b = wo->multiBounds[k].get();
                if (b && b->GetWithinPoint(q)) {
                    inside = true;
                    break;
                }
            }
            ++*a_seen;
            if (inside && z > *a_best) *a_best = z;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
std::optional<float> WaterSurfaceAt(RE::Actor* d, const RE::NiPoint3& p, int* a_seen = nullptr, bool* a_fromObjects = nullptr) {
    std::optional<float> w = WaterHeightAt(d, p);
    if (a_fromObjects) *a_fromObjects = false;
    if (auto* ws = RE::TESWaterSystem::GetSingleton()) {
        float best = -RE::NI_INFINITY;
        int seen = 0;
        if (WaterObjectsAtRaw(ws, &p, &best, &seen) && best > -1.0e6f && (!w || best > *w)) {
            w = best;
            if (a_fromObjects) *a_fromObjects = true;
        }
        if (a_seen) *a_seen = seen;
    }
    return w;
}

bool LandableAt(RE::Actor* d, const RE::NiPoint3& a_from, RE::NiPoint3& a_spot, const char*& a_why) {
    if (!LoadedCellAt(a_from)) {
        a_why = "the ground there is not loaded";
        return false;
    }
    if (Cfg().worldBorderTurn) {
        if (const auto* border = WorldBorder(d); border && !InsideBorder(*border, {a_from.x, a_from.y})) {
            a_why = "beyond the border of the map";
            return false;
        }
    }
    {
        RE::NiPoint2 lo{}, hi{};
        if (Cfg().worldEdgeTurn && WorldBounds(d, lo, hi)) {
            const float m = clampf(Cfg().worldEdgeMargin, 0.0f, 40000.0f);
            if (a_from.x < lo.x + m || a_from.x > hi.x - m || a_from.y < lo.y + m || a_from.y > hi.y - m) {
                a_why = "beyond the edge of the map";
                return false;
            }
        }
    }
    if (Cfg().noCityLanding) {
        if (const char* city = WalledCityAt(d, a_from)) {
            static std::string msg;
            msg = std::format("inside the walls of {}", city);
            a_why = msg.c_str();
            return false;
        }
    }
    const auto z = LandSurface(d, a_from, 200.0f, 8000.0f);
    if (!z) {
        a_why = "no ground";
        return false;
    }

    int seen = 0;
    bool fromObjects = false;
    if (const auto w = WaterSurfaceAt(d, a_from, &seen, &fromObjects); w && *w > *z - 30.0f) {
        a_why = "water";
        static std::uint64_t s_lastLog = 0;
        if (const auto t = ::GetTickCount64(); t - s_lastLog > 2000) {
            s_lastLog = t;
            spdlog::info("Landing check: water at {:.0f}, ground {:.0f} ({} - {} water surfaces loaded)", *w, *z,
                         fromObjects ? "a loaded water surface; the cell reports none or lower" : "the cell's water", seen);
        }
        return false;
    }
    float lo = *z, hi = *z;
    static constexpr float kOff[4][2] = {{220.0f, 0.0f}, {-220.0f, 0.0f}, {0.0f, 220.0f}, {0.0f, -220.0f}};
    for (const auto& o : kOff) {
        const RE::NiPoint3 q{a_from.x + o[0], a_from.y + o[1], *z};
        const auto zq = LandSurface(d, q, 320.0f, 700.0f);
        if (!zq) {
            a_why = "a drop next to it";
            return false;
        }
        if (const auto wq = WaterSurfaceAt(d, RE::NiPoint3{q.x, q.y, *zq}); wq && *wq > *zq - 30.0f) {
            a_why = "water next to it";
            return false;
        }
        lo = std::min(lo, *zq);
        hi = std::max(hi, *zq);
    }
    if (hi - lo > 270.0f) {
        a_why = "too steep";
        return false;
    }
    a_spot = {a_from.x, a_from.y, *z};
    return true;
}
}

std::optional<float> SpawnGroundZ(RE::Actor* a_near, const RE::NiPoint3& a_p) {
    const auto z = LandSurface(a_near, a_p, 2000.0f, 4000.0f);
    if (!z) return std::nullopt;
    if (const auto w = WaterHeightAt(a_near, a_p); w && *w > *z + 30.0f) return std::nullopt;
    return z;
}

const char* ModeName(Mode m) {
    switch (m) {
    case Mode::kOff: return "off";
    case Mode::kLanded: return "landed";
    case Mode::kTakingOff: return "taking off";
    case Mode::kFlying: return "flying";
    case Mode::kDescending: return "descending";
    case Mode::kLanding: return "landing";
    }
    return "?";
}

Flight& Flight::Get() {
    static Flight& f = *new Flight();
    return f;
}

Shared Flight::GetShared() {
    std::lock_guard l(m_sharedMutex);
    return m_shared;
}

namespace {
thread_local int t_ownEvent = 0;

constexpr RE::FormID kGrabIdle = 0x000C1F21;
constexpr const char* kGrabEvent = "pa_KillMove_Ground_Bite_Grapple";
constexpr RE::FormID kActorTypeNPC = 0x00013794;
}

bool Flight::SendEvent(RE::Actor* a, const char* a_event) {
    if (!a || !a_event) return false;
    ++t_ownEvent;
    const bool r = a->NotifyAnimationGraph(a_event);
    --t_ownEvent;
    return r;
}

bool Flight::SendingOwnEvent() { return t_ownEvent > 0; }

bool Flight::IsAttackingNoRoar() const {
    return m_breathOrBallActive.load() || m_time < m_noRoarUntil.load();
}

bool Flight::AllowGraphEvent(const char* a_event, bool a_ours) {
    if (a_ours || !a_event || !m_enabled || m_dragonID == 0) return true;
    const Mode m = m_mode;

    if ((m == Mode::kFlying || m == Mode::kDescending || m == Mode::kLanded || m == Mode::kTakingOff) &&
        _stricmp(a_event, "roarStart") == 0 && IsAttackingNoRoar()) {
        return false;
    }
    if (m == Mode::kFlying || m == Mode::kDescending) {
        if (_stricmp(a_event, "roarStart") == 0) {
            if (Cfg().blockFlightRoar) return false;

            const float gap = Cfg().roarMinSeconds;
            if (gap > 0.0f && m_time - m_lastRoarAt.load() < gap) return false;
            m_lastRoarAt = m_time;
            m_roarProbeUntil = m_time + 5.0f;
            m_roarSeenReset = true;
        }

        if (m_hovering || m_hoverWalkHeld.load()) {
            if (_stricmp(a_event, "HoverStop") == 0 ||
                _stricmp(a_event, "HoverStopVertical") == 0 ||
                _stricmp(a_event, "HoverToCruise") == 0 ||
                _stricmp(a_event, "FlyStartCruise") == 0 ||
                _stricmp(a_event, "turnLeft") == 0 ||
                _stricmp(a_event, "turnRight") == 0) {
                return false;
            }
        } else {
            if (_stricmp(a_event, "HoverStart") == 0 ||
                _stricmp(a_event, "HoverStartSafe") == 0 ||
                _stricmp(a_event, "FlyStartHover") == 0) {
                return false;
            }
        }

        if (m == Mode::kFlying) {
            if (_strnicmp(a_event, "FlyStop", 7) == 0 ||
                _stricmp(a_event, "BeginLand") == 0 ||
                _stricmp(a_event, "PerchStart") == 0) {
                return false;
            }
        }

        if (m == Mode::kDescending && m_landPhase.load() > 0) {
            if (_strnicmp(a_event, "FlyStop", 7) == 0 || _strnicmp(a_event, "FlyStart", 8) == 0 ||
                _strnicmp(a_event, "Hover", 5) == 0 || _strnicmp(a_event, "TakeOff", 7) == 0 ||
                _stricmp(a_event, "BeginLand") == 0 || _stricmp(a_event, "LandEnd") == 0 ||
                _stricmp(a_event, "PerchStart") == 0) {
                return false;
            }
        }
    }

    if (m == Mode::kLanded && m_dismountPending.load() && _stricmp(a_event, "equip") == 0) return false;
    if (m == Mode::kLanded && !m_landedDismounting) {
        if (_stricmp(a_event, "unequip") == 0) {
            return false;
        }
    }

    if (::GetTickCount64() < m_grabEventUntilTick.load() && _stricmp(a_event, kGrabEvent) == 0) return true;
    if (::GetTickCount64() < m_ownShoutUntilTick.load() && _strnicmp(a_event, "ShoutStart", 10) == 0) return true;

    if (_strnicmp(a_event, "attackStart", 11) == 0 || _strnicmp(a_event, "pa_KillMove", 11) == 0 || _strnicmp(a_event, "ShoutStart", 10) == 0) {
        return false;
    }

    if ((m == Mode::kLanded || m == Mode::kOff) && _strnicmp(a_event, "TakeOff", 7) == 0) return false;
    return true;
}

namespace {
struct EventLog {
    std::mutex m;
    std::unordered_map<std::string, std::pair<std::uint64_t, int>> last;
    void Line(const std::string& text) {
        const std::uint64_t now = ::GetTickCount64();
        int skipped = 0;
        {
            std::lock_guard l(m);
            auto& e = last[text];
            if (e.first != 0 && now - e.first < 500) {
                ++e.second;
                return;
            }
            skipped = e.second;
            e = {now, 0};
            if (last.size() > 600) last.clear();
        }
        if (skipped > 0) spdlog::debug("{} (+{} more since the last line)", text, skipped);
        else spdlog::debug("{}", text);
    }
};
EventLog g_eventLog;
}

void Flight::NoteGraphEventIn(const char* a_event, bool a_taken, bool a_ours, bool a_blocked) {
    if (a_event && a_taken && _stricmp(a_event, "pa_DragonMountExit") == 0) m_dismountExit = true;

    if (a_event && a_taken && !a_ours && _stricmp(a_event, "roarStart") == 0) m_roarStartTick = ::GetTickCount64();

    else if (a_event && a_taken && (_strnicmp(a_event, "attackStart", 11) == 0 || _strnicmp(a_event, "pa_", 3) == 0))
        m_roarStartTick = 0;
    if (!Cfg().logGraphEvents || !a_event) return;
    g_eventLog.Line(std::format("GRAPH <- {} '{}' {} [{}]", a_ours ? "plugin" : "engine", a_event, a_blocked ? "BLOCKED" : (a_taken ? "taken" : "refused"),
                                ModeName(m_mode)));
}

void Flight::NoteGraphEventOut(const char* a_tag, const char* a_payload) {
    if (a_tag && m_landPhase.load() > 0) {
        if (_stricmp(a_tag, "FlightLanding") == 0) m_landEvents |= 1;
        else if (_stricmp(a_tag, "BeginLand") == 0) m_landEvents |= 2;
        else if (_stricmp(a_tag, "FlightLanded") == 0) m_landEvents |= 4;
        else if (_stricmp(a_tag, "LandEnd") == 0) m_landEvents |= 8;
    }

    if (a_tag) {
        if (_stricmp(a_tag, "roarStop") == 0) m_roarStartTick = 0;
        if (_stricmp(a_tag, "FlightCruising") == 0) m_graphCruiseAt = static_cast<float>(m_time);
        else if (_stricmp(a_tag, "FlightHovering") == 0) m_graphHoverAt = static_cast<float>(m_time);
    }
    OnGraphEventOut(a_tag);
    if (!Cfg().logGraphEvents || !a_tag) return;
    g_eventLog.Line(a_payload && *a_payload ? std::format("GRAPH -> '{}' ({})", a_tag, a_payload) : std::format("GRAPH -> '{}'", a_tag));
}

void Flight::SetNose(bool a_valid, const RE::NiPoint3& a_point) {
    std::lock_guard l(m_sharedMutex);
    m_shared.noseValid = a_valid;
    m_shared.nosePoint = a_point;
}

bool Flight::BlockJumpSneak() const { return m_enabled && m_dragonID != 0; }
bool Flight::BlockAttack() const {
    const Mode m = m_mode;
    return m_enabled && (m == Mode::kFlying || m == Mode::kDescending || m == Mode::kLanded);
}
bool Flight::BlockActivate() const {
    const Mode m = m_mode;

    return m_enabled && (m == Mode::kFlying || m == Mode::kDescending || m == Mode::kLanding || m == Mode::kTakingOff ||
                         (m == Mode::kLanded && m_grabActive.load()));
}
bool Flight::BlockMovement() const {
    if (FreeCamera()) return false;
    const Mode m = m_mode;
    return m_enabled && (m == Mode::kFlying || m == Mode::kDescending || (m == Mode::kLanded && Cfg().groundControl));
}
bool Flight::BlockShout() const {
    return m_dragonID != 0 && (m_enabled || Cfg().gpToggleButton == RE::BSWin32GamepadDevice::Key::kRightShoulder);
}

bool PlayerInApocrypha() { return IsInApocrypha(nullptr, RE::PlayerCharacter::GetSingleton()); }

void Flight::ToggleControl() { SetControl(!m_enabled.load()); }

void Flight::SetControl(bool a_on, const char* a_note) {
    if (m_enabled.load() == a_on) return;
    m_enabled = a_on;
    RE::SendHUDMessage::ShowHUDMessage(a_note ? a_note : (m_enabled ? "Dragon Riding Overhaul: Responsive control ON" : "Dragon Riding Overhaul: Vanilla automated control ON"));
    spdlog::info("Control {}: {}", a_note ? "switched" : "toggled", m_enabled ? "responsive" : "vanilla automated");
    if (!m_enabled) {
        m_firstPerson = false;
        m_fpYawActive = false;
        m_fpPendingDYaw = m_fpPendingDPitch = 0.0f;
        m_fpSawHandleLook = false;
        m_fpEyeSmoothValid = false;
        m_fpSaddleValid = false;
        m_fpClampedValid = false;
        hooks::SyncExternalCameraAPIs(false, false);
        StopBreathCaster("vanilla control");
        m_hovering = false;
        m_primaryDown = false;
        m_primaryBreathActive = false;
        m_downBreathActive = false;
        m_breathMode = BreathMode::kNone;
        m_lockedTarget = {};
        m_groundEngaged = false;

        if (m_mode == Mode::kFlying || m_mode == Mode::kDescending) StopSteering(Mode::kOff, "toggled to vanilla");
        ClearGrab("control switched to vanilla");

        if (auto d = m_dragon.get(); d && m_dragonID != 0 && m_weGrounded) AllowFlying(d.get(), true);
        {
            std::lock_guard l(m_sharedMutex);
            m_packet.valid = false;
            m_shared.steering = false;
            m_shared.controlEnabled = false;
            m_shared.hardLocked = false;
            m_shared.breathMode = BreathMode::kNone;
        }
    } else {
        if (auto d = m_dragon.get(); d && m_dragonID != 0 && d->AsActorState()->GetFlyState() == RE::FLY_STATE::kNone && !m_weGrounded)
            AllowFlying(d.get(), false);
        std::lock_guard l(m_sharedMutex);
        m_shared.controlEnabled = true;
    }
}

std::optional<Flight::AimInfo> Flight::AimFor(RE::TESObjectREFR* a_shooter, bool a_isFlame) {
    if (!a_shooter || a_shooter->GetFormID() != m_dragonID) return std::nullopt;
    if (!m_enabled) return std::nullopt;
    std::lock_guard l(m_sharedMutex);

    const BreathMode effMode = (m_shared.breathMode != BreathMode::kNone)
                                   ? m_shared.breathMode
                                   : (m_breathStopAt >= 0.0f ? m_lastBreathMode : BreathMode::kNone);
    if (a_isFlame && effMode == BreathMode::kDownward && Finite(m_shared.downAimPoint)) {
        AimInfo info{};
        info.point = m_shared.downAimPoint;
        info.downward = true;
        info.noGravity = Cfg().breathNoGravity;
        return info;
    }
    if (!m_shared.aimValid) return std::nullopt;
    AimInfo info{};
    info.point = m_shared.aimPoint;
    info.downward = false;
    info.noGravity = a_isFlame && Cfg().breathNoGravity;
    return info;
}

std::string Flight::StatusText() {
    const Shared s = GetShared();
    return std::format("mode: {}{}  speed: {:.0f}  hover: {}  bank: {:.0f} deg  pitch: {:.0f} deg\nfireball: {}  breath: {}{}",
                       ModeName(s.mode), m_enabled ? "" : " (VANILLA AUTOMATED)", s.speed, s.hovering ? "yes" : "no",
                       s.bankRad / kDeg, s.bodyPitchUpRad / kDeg, m_ballShout ? m_ballShout->GetName() : "none",
                       m_breathShout ? m_breathShout->GetName() : "none",
                       s.manaEnabled ? std::format("  mana: {:.0f}/{:.0f}", s.mana, s.manaMax) : "");
}

void Flight::Reset(const char* a_why) {
    if (m_dragonID != 0) spdlog::info("Reset ({})", a_why);
    if (auto d = m_dragon.get(); d && m_ccFlagSet) {
        if (auto* cc = d->GetCharController()) cc->flags.reset(RE::CHARACTER_FLAGS::kNoCharacterCollisions);
    }
    m_ccFlagSet = false;
    m_grabActive = false;
    m_grabPhase = 0;
    m_grabEventUntilTick = 0;
    m_grabVictim = {};

    if (auto d = m_dragon.get(); d && m_weGrounded) {
        spdlog::info("Restoring allowFlying on {} so it can leave", d->GetName());
        AllowFlying(d.get(), true);
    }
    m_weGrounded = false;
    if (auto* pl = RE::PlayerCharacter::GetSingleton()) {
        if (smp::IsFrozen() && Cfg().gearCalm) {
            m_smpRestorePending = true;
            m_smpRestoreBy = ::GetTickCount64() + 12000;
        } else {
            smp::Restore(pl);
        }
        smp::BlockGear(pl, false);
    }
    CleanupMarker();
    {
        std::lock_guard l(m_sharedMutex);
        m_packet = {};
        m_shared.nearbyEnemyCount = 0;
        m_shared.nearbyEnemyAlpha = 0.0f;
    }
    RestoreSkyFallers();
    m_dragonID = 0;
    m_mode = Mode::kOff;
    m_dragon = {};
    m_prevValid = false;
    m_breathing = false;
    m_breathMode = BreathMode::kNone;
    m_lastBreathMode = BreathMode::kNone;
    m_noRoarUntil = -100.0f;
    m_breathOrBallActive = false;
    m_enemyToggleOn = false;
    m_radarActive = false;
    m_radarStartTime = -100.0f;
    m_radarRoarUntil = -100.0f;
    m_radarJawUntil = -100.0f;
    m_radarOverlayAt = -1.0e9;
    m_radarTargets.clear();
    m_radarFx.reset();
    m_sonarArtRoot = nullptr;
    m_hubNode.reset();
    m_dragonHurtRevealUntil = 0;
    m_fpSaddleValid = false;
    m_fpSaddleDragonRoot = nullptr;
    m_primaryDown = false;
    m_primaryBreathActive = false;
    m_downBreathActive = false;
    m_primaryManaRejected = false;
    m_downBreathManaRejected = false;
    m_manaDepletedLock = false;
    m_pendingMelee = nullptr;
    m_pendingMeleeUntil = 0.0f;
    m_nextMeleeRetry = 0.0f;
    m_meleePauseWalkUntil = 0.0f;
    m_meleeWant = 0;
    m_secDown = m_secHold = m_secSwitch = false;
    m_meleeActive = false;
    m_lastEquipKick = -10.0f;
    m_landedEquipSent = false;
    m_landedDismounting = false;
    m_hovering = false;
    m_hoverWalkHeld = false;
    m_hoverRetrySent = false;
    m_lockedTarget = {};
    BreathSoundStop();
    if (m_breathingAudio != 0) {
        audio::Stop(m_breathingAudio);
        m_breathingAudio = 0;
    }
    m_firstPerson = false;
    m_fpYawActive = false;
    m_fpPendingDYaw = m_fpPendingDPitch = 0.0f;
    m_fpSawHandleLook = false;
    m_fpEyeSmoothValid = false;
    m_fpSaddleValid = false;
    m_fpClampedValid = false;
    hooks::SyncExternalCameraAPIs(false, false);
    m_hoverCamValid = false;
    m_drawnCam.clear();
    m_drawnCamRoot = nullptr;
    m_freeLookActive = false;
    m_lastZoomTarget = 1.0e9f;
    m_attackLanded = false;
    m_meleeWantedUntil = 0.0f;
    m_mana = Cfg().dragonManaMax;
    m_manaFlashPending = false;
    m_manaBarColor = 0x9BC7DE;
    m_manaFlashColor = 0xDCF0FA;
    m_waterRippleTimer = 0.0f;
    m_waterSplashCooldown = 0.0f;
    m_wasNearWater = false;
    m_manualTouchdownSent = false;
    m_manualTouchdownTimer = 0.0f;
    m_landPhase = 0;
    m_landRate = 1.0f;
    m_climbRate = 1.0f;
    m_dismountAskedAt = -1.0f;
    m_dismountPending = false;
    m_edgeTurn = false;
    m_edgeBorder = false;
    m_edgeRetryAt = 0.0f;
    m_grabCamW = 0.0f;
    m_grabCamOffValid = false;
    m_grabCamRoot = nullptr;
    m_landEvents = 0;
    m_diveLandT = 0.0f;
    m_wakeDist = m_sprayDist = 0.0f;
    m_knocked.clear();
    m_airColorSet = false;
    m_pending = 0;
    m_graphMaxSpeed = 0.0f;
    m_groundEngaged = false;
    m_groundSpeed = 0.0f;
    m_landRetries = 0;
    m_ballShout = m_breathShout = nullptr;
    m_cellSyncBroken = false;
    m_edgeLogged = false;
    m_edgeHold = 0.0f;
    m_edgeDist = -1.0f;
    m_noCellLogged = false;
    m_unloadedT = 0.0f;
    m_instantBreathBroken = m_breathHeldPrev = m_ballQueued = false;
    m_lateSeat = {};
    m_preValid = m_afterPlValid = false;
    m_saddleNode = nullptr;
    m_saddleRoot.reset();
    m_saddleNode.reset();
    if (m_wetIgnoreFaction) {
        if (auto wd = m_wetIgnoreDragon.get()) {
            const bool ok = voice::RemoveFromFaction(wd.get(), m_wetIgnoreFaction);
            spdlog::info("Wet and Cold: the dragon leaves _WetIgnoreFaction ({})", ok ? "queued" : "REFUSED - it keeps no cold breath");
        }
        m_wetIgnoreFaction = nullptr;
        m_wetIgnoreDragon = {};
    }

    m_jawOpen = 0.0f;
    m_ballJawUntil = -100.0f;
    StopBreathCaster("the ride ended");
    hooks::ResetBreathState();
    hooks::StopFlameSounds();
    m_probe = {};
    m_mountTime = 0.0f;
    m_apNextJump = 0.0f;
    LoaderBudget(false, Cfg());
    m_leafTransforms.clear();
    m_boneCopies.clear();
    m_offLogged = false;
    m_dragonNodes.clear();
    m_wing = Wing::kGlide;
    m_wingSince = m_flapBurstUntil = 0.0f;
    m_gTurn = m_gPitch = 0.0f;
    m_air = 1.0f;
    m_thinAir = m_airWarned = false;
    m_seat = {};
    std::lock_guard l(m_sharedMutex);
    m_shared = {};
}

void Flight::FallGuard(RE::PlayerCharacter* pl) {
    if (!pl || m_fallGuard <= 0.0f) return;
    if (m_dragonID != 0) {
        m_dismountProbe = 5;
        m_dismountProbeT = 0.0f;
    }
    if (m_dragonID == 0) m_fallGuard -= clampf(RE::GetSecondsSinceLastFrame(), 0.0f, 0.1f);

    if (m_dragonID == 0 && pl->GetWorldspace()) {
        const RE::NiPoint3 pp = pl->GetPosition();
        float land = 0.0f;
        const bool haveLand = RE::TES::GetSingleton() && RE::TES::GetSingleton()->GetLandHeight(pp, land);
        auto* cell = pl->GetParentCell();
        const bool sky = cell && (cell->formFlags & 0x2000) != 0;
        if (haveLand && pp.z < land - 150.0f && cell && cell->IsExteriorCell()) {
            spdlog::warn("After the dismount the player is {:.0f} UNDER the terrain at ({:.0f},{:.0f},{:.0f}) - put back on it", land - pp.z, pp.x, pp.y, pp.z);
            pl->SetPosition(RE::NiPoint3{pp.x, pp.y, land + 30.0f}, true);
            auto* cc = pl->GetCharController();
            if (cc) cc->SetLinearVelocityImpl(RE::hkVector4(0.0f, 0.0f, 0.0f, 0.0f));

            static int s_putLogs = 0;
            if (s_putLogs < 6) {
                ++s_putLogs;
                RE::hkVector4 hp;
                if (cc) cc->GetPositionImpl(hp, false);
                spdlog::info("  put back: actor z now {:.0f}, controller z {:.0f}, controller state {}, sitting state {}", pl->GetPosition().z,
                             cc ? hp.quad.m128_f32[2] / 0.0142875f : -99999.0f, cc ? static_cast<int>(cc->context.currentState) : -1,
                             static_cast<int>(pl->AsActorState()->GetSitSleepState()));
            }
        }
        m_dismountProbeT -= clampf(RE::GetSecondsSinceLastFrame(), 0.0f, 0.1f);
        if (m_dismountProbe > 0 && m_dismountProbeT <= 0.0f) {
            m_dismountProbeT = 1.0f;
            --m_dismountProbe;
            const auto surf = LandSurface(pl, pp, 150.0f, 6000.0f);
            spdlog::info("After the dismount: player at ({:.0f},{:.0f},{:.0f}), {:.0f} above the surface under him, terrain {:.0f}, cell {:08X}{}{}", pp.x, pp.y,
                         pp.z, surf ? pp.z - *surf : -9999.0f, haveLand ? land : -9999.0f, cell ? cell->GetFormID() : 0u, sky ? " (THE SKY CELL)" : "",
                         cell ? "" : " (NO CELL)");
        }
    }
    if (auto* cc = pl->GetCharController()) {
        cc->fallStartHeight = std::min(cc->fallStartHeight, pl->GetPositionZ());
        cc->fallTime = 0.0f;
    }
}

bool Flight::WorldFrozen() {
    if (!Cfg().holdInFrozenWorld) return false;
    auto* mainObj = RE::Main::GetSingleton();
    return mainObj && mainObj->GetRuntimeData().freezeTime;
}

bool Flight::FreeCamera() {
    auto* pc = RE::PlayerCamera::GetSingleton();
    auto* st = pc ? pc->currentState.get() : nullptr;
    return st && st->id == RE::CameraState::kFree;
}

void Flight::ReadAim(const RE::Actor* d) {
    if (FreeCamera()) {
        if (!m_freeCamAim) {
            m_freeCamAim = true;
            m_freeCamOffset = m_camPos - d->GetPosition();
            if (!Finite(m_freeCamOffset) || m_freeCamOffset.Length() > 5000.0f) m_freeCamOffset = m_camFwd * -900.0f + RE::NiPoint3{0.0f, 0.0f, 300.0f};
            spdlog::info("Free camera on: movement keys go to the camera, the dragon keeps its course");
        }
        m_camPos = d->GetPosition() + m_freeCamOffset;
        return;
    }
    m_freeCamAim = false;
    ReadCamera(m_camPos, m_camFwd);
    if (m_firstPerson.load() && m_fpClampedValid && Finite(m_fpClampedFwd)) {
        m_camPos = m_fpClampedPos;
        m_camFwd = m_fpClampedFwd;
    }
}

void Flight::Step(RE::Actor* d) {
    perf::Scope perfScope(perf::kStep);
    auto* player = RE::PlayerCharacter::GetSingleton();
    if (!player || !d) return;
    if (!IsFlyingRace(d)) return;
    if (!m_loggedThread) {
        m_loggedThread = true;
        spdlog::info("Step thread {} (main thread {})", ::GetCurrentThreadId(), g_mainThreadId);
    }

    m_lastStepTick = ::GetTickCount64();
    const float dt = clampf(RE::GetSecondsSinceLastFrame(), 0.0f, 0.1f);
    if (!(dt > 0.0f)) return;

    if (WorldFrozen()) {
        (void)Input::Get().Take();
        if (!m_frozenLogged) {
            m_frozenLogged = true;
            spdlog::info("World frozen without a pause (a menu with freeze time, e.g. SKSE Menu Framework): the flight is held until it ends");
        }
        return;
    }
    m_time += dt;
    m_lastDt = dt;
    const Config c = CfgSnapshot();
    InputSnapshot in = Input::Get().Take();
    if (FreeCamera()) {
        const bool pad = in.gamepadActive;
        in = InputSnapshot{};
        in.gamepadActive = pad;
    }
    if (c.apEnable && m_dragonID == d->GetFormID()) AutoInput(in, c);

    if (m_dragonID != d->GetFormID()) {
        Reset("new dragon");
        m_dragonID = d->GetFormID();
        m_dragon = d->GetHandle();
        Input::Get().ResolveBindings();
        Input::Get().Take();
        ResolveShouts(d, c);
        spdlog::info("Riding {} ({:08X}), fly state {}", d->GetName(), d->GetFormID(),
                     static_cast<int>(d->AsActorState()->GetFlyState()));

        if (c.hideColdBreath) {
            if (auto* dh = RE::TESDataHandler::GetSingleton()) {
                constexpr std::int8_t kOurRank = 77;
                if (auto* fac = dh->LookupForm<RE::TESFaction>(0x0A264D, "WetandCold.esp")) {
                    const bool member = d->IsInFaction(fac);
                    const bool ours = member && d->GetFactionRank(fac, false) == kOurRank;
                    if (!member) d->AddToFaction(fac, kOurRank);
                    if (!member || ours) {
                        m_wetIgnoreFaction = fac;
                        m_wetIgnoreDragon = d->GetHandle();
                        spdlog::info("Wet and Cold: the ridden dragon is in _WetIgnoreFaction for the ride - no cold breath on it{}", ours ? " (already, from a save)" : "");
                    }
                }
            }
        }
        {
            auto gf = [&](const char* n) {
                float v = -999.0f;
                d->GetGraphVariableFloat(n, v);
                return v;
            };
            m_graphMaxSpeed = gf("MaxSpeed");
            spdlog::info("Graph: MaxSpeed={:.0f} MinSpeed={:.0f} ThrMin={:.2f} ThrMax={:.2f} TargetSpeedMaxScale={:.2f} "
                         "TurnDeltaScale={:.3f} PathAngleThreshold={:.1f} MaxAcc={:.0f} MaxDec={:.0f} Drag={:.2f}",
                         m_graphMaxSpeed, gf("MinSpeed"), gf("TargetSpeedThresholdMin"), gf("TargetSpeedThresholdMax"),
                         gf("TargetSpeedMaxScale"), gf("TurnDeltaScale"), gf("PathAngleThreshold"), gf("MaxAcc"),
                         gf("MaxDec"), gf("Drag"));
        }
        if (m_smpRestorePending) m_smpRestorePending = false;
        else if (c.freezePlayerSMP || smp::GpuSmpHandOff()) smp::Freeze(player);
        if (c.blockIED) smp::BlockGear(player, true);
        m_mountTime = m_time;
        m_apDone = false;
        m_apHome = d->GetPosition();
        hooks::SyncExternalCameraAPIs(m_enabled.load(), false);

        if (m_enabled.load() && d->AsActorState()->GetFlyState() == RE::FLY_STATE::kNone) {
            AllowFlying(d, false);
            spdlog::info("Mounted on the ground: the dragon stays down until you take off (allowFlying 0)");
        }
        return;
    }
    if (c.freezePlayerSMP) {
        const bool inHoverTrans = (m_hovering && m_time - m_hoverEnteredAt < 2.0f) || (!m_hovering && m_time - m_hoverExitedAt < 2.0f);
        if (!inHoverTrans) smp::Tick(player, m_time);
    }
    if (m_rumbling && m_time >= m_rumbleUntil) {
        m_rumbling = false;
        if (auto* idm = RE::BSInputDeviceManager::GetSingleton())
            if (auto* pad = idm->GetGamepad()) pad->SetVibration(0.0f, 0.0f);
    }
    CountOffBones(d, m_offStart, m_offStartMax, false, c);

    if (m_seat.lateValid && m_seat.saddle && m_seat.riderRoot == player->Get3D(false) && m_seat.dragonRoot == d->Get3D(false)) {
        const RE::NiPoint3 r = m_seat.riderRoot->world.translate, sd = m_seat.saddle->world.translate;
        m_postRider = std::max(m_postRider, (r - m_seat.lateRider).Length());
        m_postSaddle = std::max(m_postSaddle, (sd - m_seat.lateSaddle).Length());
        m_postGap = std::max(m_postGap, (r - sd).Length());
        if (m_seat.tongue && m_seat.jaw)
            m_postTongue = std::max(m_postTongue, (m_seat.tongue->world.translate - m_seat.jaw->world.translate).Length());
    }

    if (!player->GetParentCell() && !m_noCellLogged) {
        m_noCellLogged = true;
        const auto pp = player->GetPosition();
        spdlog::error("The player has NO CELL at ({:.0f},{:.0f},{:.0f}), dragon at ({:.0f},{:.0f},{:.0f}), mode {} - the world is not drawn in "
                      "this state and the frame after it never ends", pp.x, pp.y, pp.z, m_pos.x, m_pos.y, m_pos.z, ModeName(m_mode));
    }

    if (auto* cc = d->GetCharController()) {
        const bool want = c.noActorCollision && m_enabled && (m_mode == Mode::kFlying || m_mode == Mode::kDescending);
        if (want && !cc->flags.all(RE::CHARACTER_FLAGS::kNoCharacterCollisions)) {
            cc->flags.set(RE::CHARACTER_FLAGS::kNoCharacterCollisions);
            m_ccFlagSet = true;
        } else if (!want && m_ccFlagSet) {
            cc->flags.reset(RE::CHARACTER_FLAGS::kNoCharacterCollisions);
            m_ccFlagSet = false;
        }
    }
    m_fallGuard = c.fallProtectSeconds;
    UpdateSkyFallers(d, c);

    {
        const bool apoc = c.vanillaInApocrypha && IsInApocrypha(d, player);
        if (apoc != m_inApoc) {
            m_inApoc = apoc;
            if (apoc) {
                m_apocSwitched = m_enabled.load();
                if (m_apocSwitched) SetControl(false, "Dragon Riding Overhaul: the game's own dragon controls in Apocrypha");
                spdlog::info("Apocrypha: the game's own dragon controls{}", m_apocSwitched ? "" : " (control was already vanilla)");
            } else if (m_apocSwitched) {
                m_apocSwitched = false;
                SetControl(true, "Dragon Riding Overhaul: Responsive control ON");
            }
        }
    }
    if (in.togglePressed) {
        ToggleControl();
    }
    FirstPersonInput(in, c);
    hooks::SyncExternalCameraAPIs(m_dragonID != 0 && m_enabled, m_firstPerson.load());
    if (!m_firstPerson.load()) {
        float dx = 0.0f, dy = 0.0f, rx = 0.0f, ry = 0.0f;
        Input::Get().TakeFallbackLook(dx, dy, rx, ry);
    }
    BreathSoundTick(d, c);

    const auto fly = d->AsActorState()->GetFlyState();
    const bool airborne = fly == RE::FLY_STATE::kCruising || fly == RE::FLY_STATE::kHovering;
    Trace(d, c, false);

    const Mode mode = m_mode;
    if (!m_enabled) {
        m_prevPos = d->GetPosition();
        m_prevValid = true;
        {
            std::lock_guard l(m_sharedMutex);
            m_shared.dragonID = m_dragonID;
            m_shared.steering = false;
            m_shared.controlEnabled = false;
            m_shared.mode = mode;
            m_shared.manaEnabled = false;
            m_shared.nearbyEnemyCount = 0;
        }
        return;
    }

    UpdateNearbyEnemies(d, player, in, c);

    switch (mode) {
    case Mode::kOff:
    case Mode::kLanded:
    case Mode::kTakingOff:
        if (airborne) {
            BeginFlight(d, mode == Mode::kTakingOff ? "take-off finished" : "dragon is airborne");
        } else if (fly == RE::FLY_STATE::kNone) {
            if (mode != Mode::kLanded && mode != Mode::kTakingOff) {
                m_mode = Mode::kLanded;
                m_modeSince = m_time;
            }

            if (m_mode == Mode::kLanded && !m_weGrounded) AllowFlying(d, false);

            const bool grabbing = m_grabActive.load();
            if (in.jumpPressed && m_mode == Mode::kLanded && !grabbing) {
                m_groundEngaged = false;
                m_landedEquipSent = false;
                m_landedDismounting = false;
                m_pendingMelee = nullptr;
                RequestTakeOff(d);
            } else if (m_mode == Mode::kLanded) {
                if (in.activatePressed && !grabbing) {
                    m_groundEngaged = false;
                    m_landedDismounting = true;
                    m_groundSpeed = 0.0f;
                    m_pendingMelee = nullptr;
                    m_meleeWantedUntil = 0.0f;
                    m_meleePauseWalkUntil = 0.0f;
                    spdlog::info("Landed Activate pressed: releasing ground steering for vanilla dismount");
                    m_dismountAskedAt = m_time;
                    m_dismountNextTry = m_time + 0.25f;
                    m_dismountTries = 0;
                    m_dismountExit = false;
                    m_dismountPending = true;
                }
                DismountTick(d, player);

                const bool riderSeated = player && player->AsActorState()->GetSitSleepState() == RE::SIT_SLEEP_STATE::kIsSitting;
                if (riderSeated && !m_landedEquipSent) {
                    m_landedEquipSent = true;
                    auto h = d->GetHandle();
                    SKSE::GetTaskInterface()->AddTask([h]() {
                        if (auto a = h.get()) {
                            a->SetGraphVariableBool("bEquipOK", true);
                            a->SetGraphVariableInt("iCombat", 1);
                            a->SetGraphVariableBool("IsIdle", false);
                            SendEvent(a.get(), "to_Ground_Default");
                            SendEvent(a.get(), "equip");
                        }
                    });
                }
                ReadAim(d);
                if (c.apEnable && (c.apGround || m_apDone)) {
                    const float hy = c.apHeadingDeg * kDeg, ap = clampf(c.apAimPitchDeg, -89.0f, 89.0f) * kDeg;
                    m_camFwd = {std::sin(hy) * std::cos(ap), std::cos(hy) * std::cos(ap), std::sin(ap)};
                    m_camPos = d->GetPosition() - RE::NiPoint3{std::sin(hy), std::cos(hy), 0.0f} * 900.0f + RE::NiPoint3{0.0f, 0.0f, 300.0f};
                }

                if (in.freeLookHeld) {
                    if (!m_freeLookActive) {
                        m_freeLookActive = true;
                        m_freeLookYaw = d->GetAngleZ();
                        m_freeLookPitch = 0.0f;
                        m_freeLookAimDir = m_camFwd;
                    }
                } else {
                    m_freeLookActive = false;
                }
                if (in.targetLockPressed) ToggleTargetLock(d, c);
                UpdateAim(d, c);
                if (c.engineHeadTrack && m_aimValid && Finite(m_aimPoint)) {
                    if (auto* proc = d->GetActorRuntimeData().currentProcess) {
                        RE::NiPoint3 look = m_aimPoint;
                        proc->SetHeadtrackTarget(d, look);
                    }
                }
                UpdateMana(dt, c);
                if (c.logProbe) {
                    if (m_meleeActive.load()) {
                        m_capsuleMax = std::max(m_capsuleMax, hooks::PrecisionCapsuleLength(d));
                        m_capsuleSeen = true;
                    } else if (m_capsuleSeen) {
                        spdlog::info("Melee probe: Precision's largest attack capsule in that attack was {:.3f} long (attack kind {}: bite x{:.2f}, wing x{:.2f}; "
                                     "0 = no capsule seen, -1 = no Precision)", m_capsuleMax, m_meleeKind.load(), c.biteReachMult, c.wingReachMult);
                        m_capsuleSeen = false;
                        m_capsuleMax = 0.0f;
                    }
                }
                Attacks(d, dt, in, c, true);

                GrabTick(d);
                KeepUpright(d);
                if (c.groundControl && !in.activatePressed && !m_dismountPending.load()) GroundStep(d, dt, in, c);
            }
            if (m_mode == Mode::kTakingOff && m_time - m_modeSince > 4.0f) {
                spdlog::warn("Take-off did not start within 4 s (fly state still 0)");
                m_mode = Mode::kLanded;
                m_modeSince = m_time;
                AllowFlying(d, false);
            }
        } else if (fly == RE::FLY_STATE::kTakeOff && mode != Mode::kTakingOff) {
            m_mode = Mode::kTakingOff;
            m_modeSince = m_time;
        }
        break;
    case Mode::kFlying: {
        if (m_edgeTurn) in.activatePressed = false;

        bool engineWantsLand = (!airborne && fly != RE::FLY_STATE::kNone);
        if (engineWantsLand && !in.activatePressed && !d->IsDead()) {
            if (m_time >= m_nextLandRefuseLog) {
                m_nextLandRefuseLog = m_time + 2.0f;
                spdlog::info("Engine fly state {} while the player flies - refused, back to cruising | {}", static_cast<int>(fly), PlayerStateText());
            }
            d->AsActorState()->actorState1.flyState = RE::FLY_STATE::kCruising;
            if (m_weGrounded) AllowFlying(d, true);
            engineWantsLand = false;
        }
        if (in.activatePressed && !engineWantsLand) {
            if (const char* city = CityUnder(d, m_pos, m_vel)) {
                spdlog::info("Landing refused at ({:.0f},{:.0f},{:.0f}): over the walls of {} - staying in the air", m_pos.x, m_pos.y, m_pos.z, city);
                SayNoCityLanding(city);
                FlyStep(d, dt, in, c, false);
                break;
            }
        }
        if (in.activatePressed && !engineWantsLand && c.manualLanding) {
            RequestLand(d, c);
            FlyStep(d, dt, in, c, true);
            break;
        }
        if (in.activatePressed || engineWantsLand) {
            if (in.activatePressed && !engineWantsLand) {
                const auto g = GroundBelow(d, m_pos);
                const float agl = g ? (m_pos.z - *g) : 1.0e6f;
                if (agl > 1200.0f) {
                    RequestLand(d, c);
                    FlyStep(d, dt, in, c, true);
                    break;
                }
            }
            if (m_hovering) {
                m_hovering = false;
                m_hoverExitedAt = m_time;
                auto h = d->GetHandle();
                SKSE::GetTaskInterface()->AddTask([h]() {
                    if (auto a = h.get()) {
                        SendEvent(a.get(), "HoverStop");
                        SendEvent(a.get(), "HoverToCruise");
                    }
                });
            }
            if (in.activatePressed) {
                AllowFlying(d, false);
            }

            d->SetLooking(0.0f);
            m_bodyPitchUp = 0.0f;
            m_bank = 0.0f;
            StopSteering(Mode::kLanding, in.activatePressed ? "vanilla landing requested (stay mounted)" : "engine started vanilla landing");
            break;
        }
        if (!airborne && fly == RE::FLY_STATE::kNone) {
            StopSteering(Mode::kLanded, "engine says landed");
            break;
        }
        FlyStep(d, dt, in, c, false);
        break;
    }
    case Mode::kDescending:
        if (m_landPhase.load() > 0) {
            LandStep(d, dt, in, c);
            break;
        }
        if (in.jumpPressed) {
            spdlog::info("Landing cancelled by the player (still in the air)");
            m_mode = Mode::kFlying;
            m_modeSince = m_time;
            AllowFlying(d, true);
            FlyStep(d, dt, in, c, false);
            break;
        }
        if (const char* city = CityUnder(d, m_pos, {})) {
            spdlog::info("Landing given up at ({:.0f},{:.0f},{:.0f}): over the walls of {} - back to flying", m_pos.x, m_pos.y, m_pos.z, city);
            SayNoCityLanding(city);
            m_mode = Mode::kFlying;
            m_modeSince = m_time;
            AllowFlying(d, true);
            FlyStep(d, dt, in, c, false);
            break;
        }
        if (fly == RE::FLY_STATE::kNone && m_time - m_modeSince > 0.5f && m_time > m_nextGroundWarn) {
            m_nextGroundWarn = m_time + 1.0f;
            const auto g = GroundBelow(d, m_pos);
            spdlog::warn("Engine says landed during our descent ({:.0f} above ground) - continuing down",
                         g ? m_pos.z - *g : -1.0f);
        }
        FlyStep(d, dt, in, c, true);
        break;
    case Mode::kLanding:
        if (fly == RE::FLY_STATE::kNone) {
            spdlog::info("Landed (vanilla) after {:.1f} s", m_time - m_modeSince);
            m_mode = Mode::kLanded;
            m_modeSince = m_time;
            m_landedEquipSent = false;
            m_landedDismounting = false;
        } else if (in.jumpPressed) {
            spdlog::info("Vanilla landing cancelled by the player (fly={})", static_cast<int>(fly));
            AllowFlying(d, true);
            CleanupMarker();

            d->AsActorState()->actorState1.flyState = RE::FLY_STATE::kCruising;
            d->SetLooking(0.0f);
            auto h = d->GetHandle();
            SKSE::GetTaskInterface()->AddTask([h]() {
                if (auto a = h.get()) {
                    a->AsActorState()->actorState1.flyState = RE::FLY_STATE::kCruising;
                    SendEvent(a.get(), "FlyStartCruise");
                    SendEvent(a.get(), "HoverToCruise");
                }
            });
            BeginFlight(d, "landing cancelled");
        }
        break;
    }

    if (m_mode != Mode::kFlying && m_mode != Mode::kDescending) ThinAir(d, player, dt, 0.0f, c);

    m_earlyPlaced = false;
    if (c.earlyPlace && (m_mode == Mode::kFlying || m_mode == Mode::kDescending || (m_mode == Mode::kLanded && m_groundEngaged)))
        PlaceEarly(d, c);

    const bool walking = m_mode == Mode::kLanded && m_groundEngaged;
    if (m_mode != Mode::kLanded) m_groundEngaged = false;
    if (m_mode != Mode::kFlying && m_mode != Mode::kDescending && !walking) {
        m_prevPos = d->GetPosition();
        m_prevValid = true;
        auto locked = m_lockedTarget.get();
        std::lock_guard l(m_sharedMutex);
        m_shared.dragonID = m_dragonID;
        m_shared.steering = false;
        m_shared.controlEnabled = m_enabled.load();
        m_shared.mode = m_mode;
        m_shared.hovering = false;

        m_shared.dismounting = m_mode == Mode::kLanded && m_dismountPending.load() && !m_dismountExit.load() && m_dismountAskedAt >= 0.0f &&
                               m_time - m_dismountAskedAt > 0.5f && m_time - m_dismountAskedAt < 6.5f;
        if (m_shared.dismounting) m_shared.dismountTick = ::GetTickCount64();
        m_shared.aimValid = m_aimValid;
        m_shared.aimPoint = m_aimPoint;
        m_shared.aimLocked = static_cast<bool>(m_aimTarget.get());
        m_shared.hardLocked = static_cast<bool>(locked);
        m_shared.lockPoint = locked ? (locked->GetPosition() + RE::NiPoint3{0, 0, locked->GetHeight() * 0.6f}) : RE::NiPoint3{};
        m_shared.lockName = locked && locked->GetName() ? locked->GetName() : "";
        m_shared.breathMode = m_breathMode;
        m_shared.mana = m_mana;
        m_shared.manaMax = std::max(1.0f, c.dragonManaMax);
        m_shared.manaEnabled = c.useDragonMana;
        m_shared.manaExternal = m_manaExternal.load();
        m_shared.manaBarColor = m_manaBarColor;
        m_shared.manaFlashColor = m_manaFlashColor;
        m_packet.valid = false;
    } else if (walking) {
        m_prevPos = d->GetPosition();
        m_prevValid = true;
    }
}

void Flight::WriteVars(RE::Actor* d, const Packet& p) {
    if (p.headTrackingOn) d->SetGraphVariableBool("bHeadTracking", true);
    else if (p.headTrackingOff) d->SetGraphVariableBool("bHeadTracking", false);
    if (p.landedCombat) {
        d->SetGraphVariableInt("iCombat", 1);
        d->SetGraphVariableBool("IsIdle", false);
        d->SetGraphVariableBool("IsAttackReady", true);
    }
    if (p.ground) {
        if (!p.landing) d->SetGraphVariableBool("bAnimationDriven", false);
        d->SetGraphVariableFloat("Speed", p.speed);
        d->SetGraphVariableFloat("Direction", p.direction);
        d->SetGraphVariableFloat("TurnDelta", p.turnDelta);
        return;
    }
    if (!p.landing) d->SetGraphVariableBool("bAnimationDriven", false);
    d->SetGraphVariableFloat("Speed", p.speed);
    d->SetGraphVariableFloat("TargetSpeed", p.targetSpeed);
    d->SetGraphVariableFloat("TurnDelta", p.turnDelta);
    d->SetGraphVariableFloat("PitchDelta", p.pitchDelta);
    RE::NiPoint3 md = p.moveDir;
    d->SetGraphVariableNiPoint3("MovementDirection", md);

    RE::NiPoint3 tp = p.pos;
    d->SetGraphVariableNiPoint3("TweenPosition", tp);

    d->SetGraphVariableFloat("TweenEntryDirection", 0.0f);
    d->SetGraphVariableFloat("Direction", 0.0f);

    d->SetGraphVariableBool("HasTweenSpeed", p.hover);
    d->SetGraphVariableFloat("TweenSpeed", p.hover ? 0.0f : 1000.0f);
    d->SetGraphVariableFloat("DistToGoal", p.hover ? 0.0f : 100000.0f);
}

void Flight::Apply(RE::Actor* d, const RE::NiTransform* a_savedLocal) {
    Packet p;
    {
        std::lock_guard l(m_sharedMutex);
        if (!m_packet.valid || m_packet.id != d->GetFormID()) return;
        p = m_packet;
        m_packet.featherEvent = 0;
        m_packet.hoverEvent = 0;
        m_packet.landEvent = 0;
        m_packet.cruiseNudge = false;
    }
    if (!Finite(p.pos) || !std::isfinite(p.yaw) || !std::isfinite(p.angleX)) return;
    g_applyThread = ::GetCurrentThreadId();

    d->SetPosition(p.pos, true);
    if (p.update3D) d->Update3DPosition(false);
    if (auto* root = d->Get3D(false)) {
        if (!root->parent || root->parent->world.translate.Length() < 1.0f) {
            if (a_savedLocal && MFinite(*a_savedLocal)) root->local.rotate = a_savedLocal->rotate;
            root->local.translate = p.pos;
            root->world.translate = p.pos;
        }
    }
    if (p.ccVel != 0) {
        if (auto* cc = d->GetCharController()) {
            const float ws = RE::bhkWorld::GetWorldScale();
            const RE::NiPoint3 v = p.ccVel == 2 ? p.vel * ws : RE::NiPoint3{};
            cc->SetLinearVelocityImpl(RE::hkVector4(v.x, v.y, v.z, 0.0f));
        }
    }
    d->SetHeading(p.yaw);
    if (p.setPitch) d->SetLooking(p.angleX);
    auto* st = d->AsActorState();
    if (p.forceCruise && st->GetFlyState() == RE::FLY_STATE::kHovering) st->actorState1.flyState = RE::FLY_STATE::kCruising;
    if (p.cruiseNudge) SendEvent(d, "HoverToCruise");

    if (p.headTrackingOn && Finite(p.headtrackTarget)) {
        if (auto* proc = d->GetActorRuntimeData().currentProcess) {
            RE::NiPoint3 look = p.headtrackTarget;
            proc->SetHeadtrackTarget(d, look);
        }
    }
    if (p.driveGraph) {
        WriteVars(d, p);
        if (p.ground) {
            bool isMoving = false, isBusy = false;
            d->GetGraphVariableBool("IsMoving", isMoving);
            d->GetGraphVariableBool("IsBusy", isBusy);
            d->SetGraphVariableBool("bAnimationDriven", false);
            if (p.speed > 5.0f) {
                if (!isMoving && !isBusy) {
                    SendEvent(d, "moveStart");
                }
                bool isFwd = false, isBack = false;
                d->GetGraphVariableBool("IsMovingForward", isFwd);
                d->GetGraphVariableBool("IsMovingBackward", isBack);
                if (p.direction < 0.25f && isBack) SendEvent(d, "moveStartForward");
                else if (p.direction >= 0.25f && isFwd) SendEvent(d, "moveStartBack");
            } else if (isMoving) {
                SendEvent(d, "moveStop");
            }
        }
        if (p.hoverEvent == 1) {
            d->SetGraphVariableFloat("TweenEntryDirection", 0.0f);
            const bool ok = SendEvent(d, "HoverStart");
            m_hoverStartRefused = !ok;
            if (ok) m_hoverAcceptedAt = m_time;
            spdlog::debug("NotifyAnimationGraph(HoverStart) -> {}", ok);
        } else if (p.hoverEvent == 2) {
            bool ok = SendEvent(d, "HoverStop");
            if (!ok) {
                SendEvent(d, "HoverIdle");
                ok = SendEvent(d, "HoverStop") || SendEvent(d, "HoverToCruise") || SendEvent(d, "FlyStartCruise");
            }
            spdlog::debug("NotifyAnimationGraph(HoverStop) -> {}", ok);
        } else if (p.hoverEvent == 3) {
            d->SetGraphVariableFloat("TweenEntryDirection", 0.0f);
            const bool ok = SendEvent(d, "HoverStartSafe") || SendEvent(d, "FlyStartHover");
            spdlog::debug("NotifyAnimationGraph(HoverStartSafe) -> {}", ok);
        }
        if (p.landEvent == 1 || p.landEvent == 2) {
            d->SetGraphVariableFloat("TweenEntryDirection", 0.0f);
            const bool ok = SendEvent(d, p.landEvent == 1 ? "FlyStopDefault" : "FlyStopDefaultSafe");
            m_landTaken = ok ? 1 : 0;
        } else if (p.landEvent == 3) {
            const bool ok = SendEvent(d, "BeginLand");
            spdlog::info("Landing: BeginLand sent by the plugin (the approach clip did not send it) -> {}", ok);
        } else if (p.landEvent == 4) {
            const bool a = SendEvent(d, "FlyStartCruise");
            const bool b = SendEvent(d, "HoverToCruise");
            spdlog::info("Landing cancelled: FlyStartCruise={} HoverToCruise={}", a, b);
        }
        if (p.featherEvent == 1) SendEvent(d, "FlightCruiseToFeatherStop");
        if (p.featherEvent == 2) SendEvent(d, "FlightFeatherStopToCruise");
    }
    if (!m_loggedApplyThread.exchange(true)) spdlog::info("Apply thread {}", ::GetCurrentThreadId());
}

void Flight::LockRootAfterAnim(RE::Actor* d, const RE::NiTransform* a_savedLocal) {
    if (!d) return;
    Packet p;
    {
        std::lock_guard l(m_sharedMutex);
        if (!m_packet.valid || m_packet.id != d->GetFormID()) return;
        p = m_packet;
    }
    if (!Finite(p.pos) || !std::isfinite(p.yaw)) return;

    if ((d->GetPosition() - p.pos).Length() > 0.5f) {
        d->SetPosition(p.pos, true);
    }
    d->SetHeading(p.yaw);
    if (p.setPitch && std::isfinite(p.angleX)) d->SetLooking(p.angleX);
    if (auto* root = d->Get3D(false)) {
        if (!root->parent || root->parent->world.translate.Length() < 1.0f) {
            bool dirty = false;
            if (a_savedLocal && MFinite(*a_savedLocal) &&
                std::memcmp(&root->local.rotate, &a_savedLocal->rotate, sizeof(RE::NiMatrix3)) != 0) {
                root->local.rotate = a_savedLocal->rotate;
                dirty = true;
            }
            if ((root->world.translate - p.pos).Length() > 0.5f || (root->local.translate - p.pos).Length() > 0.5f) {
                root->local.translate = p.pos;
                dirty = true;
            }
            if (dirty) {
                RE::NiUpdateData ud{};
                root->Update(ud);
            }
        }
    }
}

void Flight::WriteGraph(RE::Actor* d) {
    Packet p;
    {
        std::lock_guard l(m_sharedMutex);
        if (!m_packet.valid || m_packet.id != d->GetFormID() || !m_packet.driveGraph) return;
        p = m_packet;
    }
    WriteVars(d, p);
}

void Flight::OverrideGraph(const GraphVarPtrs& v) {
    Packet p;
    {
        std::lock_guard l(m_sharedMutex);
        if (!m_packet.valid || !m_packet.driveGraph) return;
        p = m_packet;
    }
    ++m_graphHookCalls;

    auto setF = [](RE::hkbVariableValue* x, float f) {
        if (x && std::isfinite(f)) x->f = f;
    };
    auto setB = [](RE::hkbVariableValue* x, bool b) {
        if (x) x->i = b ? 1 : 0;
    };
    if (v.turnDelta) m_engTurnDelta = v.turnDelta->f;
    if (v.pitchDelta) m_engPitchDelta = v.pitchDelta->f;
    if (v.targetSpeed) m_engTargetSpeed = v.targetSpeed->f;
    if (p.headTrackingOn) setB(v.headTracking, true);
    else if (p.headTrackingOff) setB(v.headTracking, false);
    setF(v.speed, p.speed);
    setF(v.turnDelta, p.turnDelta);
    if (p.ground) {
        setF(v.direction, p.direction);
        return;
    }
    setF(v.direction, 0.0f);
    setF(v.tweenEntryDirection, 0.0f);
    setF(v.targetSpeed, p.targetSpeed);
    setF(v.pitchDelta, p.pitchDelta);
    setB(v.hasTween, p.hover);
    setF(v.tweenSpeed, p.hover ? 0.0f : 1000.0f);
    setF(v.distToGoal, p.hover ? 0.0f : 100000.0f);
}

void Flight::AllowFlying(RE::Actor* d, bool a_allow) {
    m_weGrounded = !a_allow;
    auto h = d->GetHandle();
    SKSE::GetTaskInterface()->AddTask([h, a_allow]() {
        if (auto a = h.get()) {
            a->AsActorState()->actorState2.allowFlying = a_allow ? 1 : 0;
            a->EvaluatePackage(true, false);
        }
    });
}

void Flight::BeginFlight(RE::Actor* d, const char* why) {
    ClearGrab("airborne");
    const auto pos = d->GetPosition();

    RE::NiPoint3 vel{};
    if (m_prevValid && m_lastDt > 1e-4f) {
        vel = (pos - m_prevPos) / m_lastDt;
        if (vel.Length() > 6000.0f) vel = {};
    }
    m_pos = pos;
    m_vel = vel;
    m_yaw = d->GetAngleZ();
    m_yawRate = 0.0f;
    m_bodyPitchUp = -d->GetAngleX();
    m_bank = 0.0f;
    m_featherStop = false;
    m_hovering = false;
    m_hoverWalkHeld = false;
    m_hoverRetrySent = false;
    m_mode = Mode::kFlying;
    m_modeSince = m_time;
    m_apLegStart = m_time;
    Input::Get().ResolveBindings();
    if (auto* pl = RE::PlayerCharacter::GetSingleton(); pl && !FreeCamera()) CalibrateCameraAxis(pl->GetPosition() + RE::NiPoint3{0, 0, 100.0f});
    spdlog::info("Steering ON ({}) at ({:.0f},{:.0f},{:.0f}) yaw {:.1f} inherited speed {:.0f}", why, pos.x, pos.y,
                 pos.z, m_yaw / kDeg, vel.Length());
}

void Flight::StopSteering(Mode next, const char* why) {
    spdlog::info("Steering OFF ({}) -> {}", why, ModeName(next));
    m_mode = next;
    m_modeSince = m_time;
    m_breathing = false;
    m_breathMode = BreathMode::kNone;
    m_lastBreathMode = BreathMode::kNone;
    m_noRoarUntil = -100.0f;
    m_breathOrBallActive = false;
    m_primaryBreathActive = false;
    m_downBreathActive = false;
    m_hovering = false;
    m_aimValid = false;
    std::lock_guard l(m_sharedMutex);
    m_shared.steering = false;
    m_shared.hovering = false;
    m_shared.breathMode = BreathMode::kNone;
    m_shared.aimValid = false;
    m_shared.mode = next;
}

void Flight::NoteDrift(float a_units) {
    float cur = m_maxDrift.load();
    while (a_units > cur && !m_maxDrift.compare_exchange_weak(cur, a_units)) {}
}

RE::NiPoint3 Flight::SweepSolid(RE::Actor* d, const RE::NiPoint3& a_step, const Config& c) {
    if (!Finite(a_step)) return {};
    struct Probe {
        float right, fwd, up;
    };
    static constexpr Probe kProbes[] = {{0.0f, 450.0f, 150.0f},   {0.0f, 200.0f, 120.0f},   {0.0f, 0.0f, 60.0f},  {0.0f, 200.0f, 300.0f},
                                        {280.0f, 50.0f, 150.0f},  {-280.0f, 50.0f, 150.0f}, {0.0f, -250.0f, 120.0f}};
    const RE::NiPoint3 fwd{std::sin(m_yaw), std::cos(m_yaw), 0.0f};
    const RE::NiPoint3 right{std::cos(m_yaw), -std::sin(m_yaw), 0.0f};
    const float skin = clampf(c.solidSkin, 5.0f, 400.0f);
    RE::NiPoint3 total{};
    RE::NiPoint3 move = a_step;
    for (int iter = 0; iter < 3; ++iter) {
        const float len = move.Length();
        if (!(len > 0.01f)) break;
        const RE::NiPoint3 dir = move / len;
        float best = len;
        RE::NiPoint3 bestN{};
        bool hit = false;
        for (const auto& p : kProbes) {
            const RE::NiPoint3 from = m_pos + total + right * p.right + fwd * p.fwd + RE::NiPoint3{0.0f, 0.0f, p.up};
            const auto h = RayCast(d, from, from + dir * (len + skin), BlockingLayer);
            if (!h) continue;
            RE::NiPoint3 n = h->normal;
            if (n.Length() < 0.5f) n = dir * -1.0f;
            if (n.Dot(dir) > -0.02f) continue;
            const float allowed = std::max(0.0f, h->frac * (len + skin) - skin);
            if (allowed < best) {
                best = allowed;
                bestN = n;
                hit = true;
            }
        }
        if (!hit) {
            total += move;
            break;
        }
        total += dir * best;
        RE::NiPoint3 rest = dir * (len - best);
        rest -= bestN * rest.Dot(bestN);
        const float vn = m_vel.Dot(bestN);
        if (vn < 0.0f) m_vel -= bestN * vn;
        move = rest;
        ++m_solidHits;
        m_solidLost += len - best;
    }
    return Finite(total) ? total : RE::NiPoint3{};
}

void Flight::FlyStep(RE::Actor* d, float dt, const InputSnapshot& a_in, const Config& c, bool descend) {
    if (dt <= 0.0f) return;
    InputSnapshot in = a_in;
    ReadAim(d);
    float camYaw = std::atan2(m_camFwd.x, m_camFwd.y);
    float camPitch = m_freeCamAim ? 0.0f : std::asin(clampf(m_camFwd.z, -1.0f, 1.0f));

    bool edgeTurning = false;
    if (!descend) {
        const auto* border = c.worldBorderTurn ? WorldBorder(d) : nullptr;
        RE::NiPoint2 lo{}, hi{};
        bool steer = false;
        RE::NiPoint2 goal{};
        if (border) {
            const float beyond = clampf(c.worldBorderBeyond, 0.0f, 40000.0f);
            const RE::NiPoint2 p{m_pos.x, m_pos.y};
            const bool inside = InsideBorder(*border, p);
            const float dist = BorderDist(*border, p);
            if (m_edgeTurn && !m_edgeBorder) m_edgeTurn = false;
            if (!inside && dist >= beyond && !m_edgeTurn && m_time >= m_edgeRetryAt) {
                m_edgeTurn = true;
                m_edgeBorder = true;
                m_edgeTurnSince = m_time;
                m_edgeGoal = BorderGoal(*border, p, 3500.0f);
                RE::SendHUDMessage::ShowHUDMessage("The edge of the world - the dragon turns back");
                spdlog::info("World border: {:.0f} past it at ({:.0f},{:.0f}) - the dragon turns back by itself, toward ({:.0f},{:.0f})", dist, m_pos.x, m_pos.y,
                             m_edgeGoal.x, m_edgeGoal.y);
            }
            if (m_edgeTurn) {
                const float dx = m_edgeGoal.x - p.x, dy = m_edgeGoal.y - p.y;
                const bool gaveUp = m_time - m_edgeTurnSince > 30.0f;
                if ((inside && dist >= 1500.0f) || std::hypot(dx, dy) < 300.0f || gaveUp) {
                    m_edgeTurn = false;
                    if (!inside) m_edgeRetryAt = m_time + 10.0f;
                    spdlog::info("{} at ({:.0f},{:.0f}), {:.0f} {} the border: control returned",
                                 gaveUp ? "Turn-back gave up after 30 s" : (inside ? "Back inside the border" : "Turn-back goal reached"), m_pos.x, m_pos.y,
                                 dist, inside ? "inside" : "outside");
                } else {
                    steer = true;
                    goal = m_edgeGoal;
                }
            }
        } else if (c.worldEdgeTurn && WorldBounds(d, lo, hi)) {
            if (m_edgeTurn && m_edgeBorder) m_edgeTurn = false;
            m_edgeBorder = false;
            const float m = clampf(c.worldEdgeMargin, 0.0f, 40000.0f);
            const bool outside = m_pos.x < lo.x + m || m_pos.x > hi.x - m || m_pos.y < lo.y + m || m_pos.y > hi.y - m;
            if (outside && !m_edgeTurn) {
                m_edgeTurn = true;
                RE::SendHUDMessage::ShowHUDMessage("The edge of the world - the dragon turns back");
                spdlog::info("Edge of the map at ({:.0f},{:.0f}): the dragon turns back by itself (world ({:.0f},{:.0f}) - ({:.0f},{:.0f}), margin {:.0f})", m_pos.x,
                             m_pos.y, lo.x, lo.y, hi.x, hi.y, m);
            }
            if (m_edgeTurn) {
                const float in4 = m + 4000.0f;
                goal = {clampf(m_pos.x, lo.x + in4, hi.x - in4), clampf(m_pos.y, lo.y + in4, hi.y - in4)};
                if (std::hypot(goal.x - m_pos.x, goal.y - m_pos.y) < 200.0f) {
                    m_edgeTurn = false;
                    spdlog::info("Back inside the map at ({:.0f},{:.0f}): control returned", m_pos.x, m_pos.y);
                } else {
                    steer = true;
                }
            }
        } else {
            m_edgeTurn = false;
        }
        if (steer) {
            const float dx = goal.x - m_pos.x, dy = goal.y - m_pos.y;
            edgeTurning = true;
            camYaw = std::atan2(dx, dy);
            camPitch = 0.0f;
            in.kbForward = in.forward = true;
            in.kbBack = in.back = in.kbLeft = in.left = in.kbRight = in.right = false;
            in.stickX = 0.0f;
            in.stickY = 1.0f;
            in.up = in.down = in.walk = in.freeLookHeld = false;
            in.boost = false;
        }
    }
    const bool autopilot = c.apEnable && (!m_apDone || c.apHold != 0) && !descend && !edgeTurning;
    if (autopilot) {
        const float t = m_time - m_apLegStart;
        camYaw = wrapPi(c.apHeadingDeg * kDeg + c.apSweepDeg * kDeg * std::sin(2.0f * kPi * t / std::max(0.2f, c.apSweepPeriod)));
        if (c.apGoHome) camYaw = std::atan2(m_apHome.x - m_pos.x, m_apHome.y - m_pos.y);
        camPitch = 0.0f;
        const float aimYaw = camYaw + c.apAimSweepDeg * kDeg * std::sin(2.0f * kPi * t / std::max(0.2f, c.apAimSweepPeriod));
        const float ap = clampf(c.apAimPitchDeg, -89.0f, 89.0f) * kDeg;
        m_camFwd = {std::sin(aimYaw) * std::cos(ap), std::cos(aimYaw) * std::cos(ap), std::sin(ap)};
        m_camPos = m_pos - RE::NiPoint3{std::sin(camYaw), std::cos(camYaw), 0.0f} * 900.0f + RE::NiPoint3{0.0f, 0.0f, 300.0f};
    }

    const float kbF = (in.kbForward ? 1.0f : 0.0f) - (in.kbBack ? 1.0f : 0.0f);
    const float kbS = (in.kbRight ? 1.0f : 0.0f) - (in.kbLeft ? 1.0f : 0.0f);
    const bool hasKbMove = (kbF != 0.0f || kbS != 0.0f);
    const float stickMag = std::hypot(in.stickX, in.stickY);
    float f = hasKbMove ? kbF : in.stickY;
    float s = hasKbMove ? kbS : in.stickX;
    float u = (in.up ? 1.0f : 0.0f) - (in.down ? 1.0f : 0.0f);

    constexpr float kStickHoverExitY = 0.68f;
    constexpr float kStickHoverEnter = 0.55f;

    const bool kbHoverWalk = !descend && in.walk;
    m_hoverWalkHeld = kbHoverWalk;
    const bool gpHoverWalk = !descend && in.gamepadActive && !hasKbMove && !in.boost && u <= 0.0f &&
                             (m_hovering ? (in.stickY <= kStickHoverExitY)
                                         : (!c.autoForward && stickMag > 0.01f && in.stickY <= kStickHoverEnter));
    const bool hoverWalk = kbHoverWalk || gpHoverWalk;

    const bool century = c.autoForward && !descend && !hoverWalk;
    const bool braking = century && (in.kbBack || (!hasKbMove && in.stickY < -0.30f));
    const bool boosting = hoverWalk ? false
                                    : (century ? (in.kbForward || in.boost || (!hasKbMove && in.stickY > 0.80f)) && !braking
                                               : in.boost);
    if (century) f = braking ? 0.0f : 1.0f;

    if (descend) u = 0.0f;
    const bool attacking = m_time < m_attackFocusUntil || m_breathing || m_primaryBreathActive || m_downBreathActive || m_pending != 0;
    const bool anyMove = std::fabs(f) > 0.01f || std::fabs(s) > 0.01f || u != 0.0f;

    const auto below = GroundBelow(d, m_pos);
    const float height = below ? m_pos.z - *below : 1.0e6f;
    auto* pl = RE::PlayerCharacter::GetSingleton();
    const bool inApocrypha = c.airDisableInApocrypha && IsInApocrypha(d, pl);
    ThinAir(d, pl, dt, height, c);
    if (autopilot && height < 1.0e5f && (c.apHold & (16 | 32)) == 0)
        u = height < c.apAltitude - 250.0f ? 1.0f : (height > c.apAltitude + 500.0f ? -1.0f : 0.0f);

    const float maxPitch = c.maxFlightPitchDeg * kDeg;
    if (in.freeLookHeld && !descend && !autopilot) {
        if (!m_freeLookActive) {
            m_freeLookActive = true;
            m_freeLookYaw = m_yaw;
            m_freeLookPitch = clampf(camPitch * c.lookPitchFollow, -maxPitch, maxPitch);
            m_freeLookAimDir = m_camFwd;
        }
    } else {
        m_freeLookActive = false;
    }

    const float speedH = std::hypot(m_vel.x, m_vel.y);
    const float t = clampf(speedH / std::max(1.0f, c.cruiseSpeed), 0.0f, 1.0f);
    const float maxRate = c.turnRateSlow + (c.turnRateFast - c.turnRateSlow) * t;

    float steerYaw = camYaw;
    if (m_firstPerson.load() && c.fpLimitLook && c.fpLookStopsTurn && !autopilot && !m_edgeTurn) {
        const float lim = clampf(c.fpLookMaxDeg, 30.0f, 180.0f) * kDeg, cone = 0.5f * lim;
        const float rel = m_fpYawActive ? m_fpRelYaw : wrapPi(camYaw - m_yaw);
        const float ar = std::fabs(rel);
        if (ar > cone) steerYaw = wrapPi(m_yaw + rel * clampf((lim - ar) / std::max(1e-4f, lim - cone), 0.0f, 1.0f));
    }
    const float hdgTarget = m_freeLookActive
        ? m_freeLookYaw
        : ((century || anyMove || attacking || descend || c.faceCameraWhenIdle) ? steerYaw : m_yaw);
    const float err = wrapPi(hdgTarget - m_yaw);
    const float desiredRate = clampf(err * c.turnStiffness, -maxRate, maxRate);
    m_yawRate += (desiredRate - m_yawRate) * smoothAlpha(dt, c.turnInertia);
    const float dyaw = m_yawRate * dt;
    m_yaw = wrapPi(m_yaw + dyaw);

    const float pitchCmd = (f > 0.0f && !descend)
        ? (m_freeLookActive ? m_freeLookPitch : clampf(camPitch * c.lookPitchFollow, -maxPitch, maxPitch))
        : 0.0f;
    const RE::NiPoint3 fwd3{std::sin(m_yaw) * std::cos(pitchCmd), std::cos(m_yaw) * std::cos(pitchCmd), std::sin(pitchCmd)};
    const RE::NiPoint3 right{std::cos(m_yaw), -std::sin(m_yaw), 0.0f};
    float spd = f > 0.0f ? (boosting ? c.boostSpeed : c.cruiseSpeed) : (f < 0.0f ? -c.hoverMoveSpeed : 0.0f);
    if (descend) {
        const float hScale = clampf(height / 600.0f, 0.25f, 1.0f);
        spd = f * c.hoverMoveSpeed * 1.4f * hScale;
    }

    bool leashed = false;
    if (!c.terrainHold && c.skyRider && spd > 0.0f && m_outDist > c.leashStart) {
        const float k = clampf((m_outDist - c.leashStart) / std::max(1.0f, c.leashEnd - c.leashStart), 0.0f, 1.0f);
        const float cap = c.boostSpeed + (std::min(c.leashSpeed, c.boostSpeed) - c.boostSpeed) * k;
        if (spd > cap) {
            spd = cap;
            leashed = k > 0.3f;
        }
    }
    RE::NiPoint3 vDes{};
    if (hoverWalk) {
        const RE::NiPoint3 fwdH{std::sin(m_yaw), std::cos(m_yaw), 0.0f};
        float hf = f, hs = s;
        if (gpHoverWalk && !hasKbMove) {
            hf = clampf(in.stickY / kStickHoverExitY, -1.0f, 1.0f);
            hs = clampf(in.stickX / kStickHoverExitY, -1.0f, 1.0f);
        }
        const float mag = std::hypot(hf, hs);
        if (mag > 1.0f) {
            hf /= mag;
            hs /= mag;
        }
        vDes = fwdH * (hf * c.hoverMoveSpeed) + right * (hs * c.hoverMoveSpeed);
    } else {
        vDes = fwd3 * spd + right * (s * c.hoverMoveSpeed * (1.0f - 0.6f * t));
    }

    vDes.z += kbHoverWalk ? (u * c.hoverMoveSpeed * 0.75f) : (u > 0.0f ? c.climbSpeed : (u < 0.0f ? -c.diveSpeed : 0.0f));
    if (descend) {
        vDes.z = -clampf(height * 1.35f, 180.0f, c.descentSpeed);
    }

    {
        const float a = dyaw * clampf(c.grip, 0.0f, 1.0f);
        const float ca = std::cos(a), sa = std::sin(a);
        const float vx = m_vel.x * ca + m_vel.y * sa;
        const float vy = -m_vel.x * sa + m_vel.y * ca;
        m_vel.x = vx;
        m_vel.y = vy;
    }
    {
        const float curH = std::hypot(m_vel.x, m_vel.y);
        float desH = std::hypot(vDes.x, vDes.y);

        if (c.useHoverAnimation && m_hovering && desH > c.hoverMoveSpeed && desH > 1.0f) {
            vDes.x *= c.hoverMoveSpeed / desH;
            vDes.y *= c.hoverMoveSpeed / desH;
            desH = c.hoverMoveSpeed;
        }
        if (c.useHoverAnimation && !m_hovering && m_time - m_hoverRampAt < 1.65f && desH > m_hoverExitSpeed + 1.0f) {
            const float k = clampf((m_time - m_hoverRampAt) / 1.65f, 0.0f, 1.0f);

            const float ease = k * k * k * (k * (k * 6.0f - 15.0f) + 10.0f);
            const float cap = m_hoverExitSpeed + (desH - m_hoverExitSpeed) * ease;
            vDes.x *= cap / desH;
            vDes.y *= cap / desH;
            desH = cap;
        }
        const bool hoverBrake = c.useHoverAnimation && (m_hovering || kbHoverWalk) && (kbHoverWalk || m_time - m_hoverEnteredAt < 2.0f);
        const float ah = smoothAlpha(dt, desH > curH + 1.0f ? c.accelTime : (hoverBrake ? std::max(c.brakeTime, 0.9f) : c.brakeTime));
        m_vel.x += (vDes.x - m_vel.x) * ah;
        m_vel.y += (vDes.y - m_vel.y) * ah;
        m_vel.z += (vDes.z - m_vel.z) * smoothAlpha(dt, c.verticalTime);
    }

    if (!inApocrypha && c.airCeiling > 0.0f && height < 1.0e5f && m_vel.z > 0.0f) {
        const float top = c.airCeiling + c.airHardCeiling;
        if (height > top - 1500.0f) m_vel.z *= clampf((top - height) / 1500.0f, 0.0f, 1.0f);
    }

    float floorZ = -1.0e9f;
    if (auto g = GroundHeight(d, m_pos)) floorZ = *g;
    if (auto g = GroundHeight(d, m_pos + m_vel * c.lookAhead)) floorZ = std::max(floorZ, *g);
    if (below) floorZ = std::max(floorZ, *below);

    const auto waterHere = WaterHeightAt(d, m_pos);
    float landHere = -1.0e9f;
    if (auto* tes = RE::TES::GetSingleton()) tes->GetLandHeight(m_pos, landHere);
    const bool overOpenWater = waterHere && (*waterHere > landHere + 60.0f);
    const bool skimmingWater = overOpenWater && !descend && (u < 0.0f || pitchCmd < -5.0f * kDeg);
    const float clearance = descend ? 65.0f : (skimmingWater ? std::min(c.minClearance, 110.0f) : c.minClearance);
    if (floorZ > -1.0e8f) {
        const float want = floorZ + clearance;
        if (m_pos.z < want) {
            const float need = (want - m_pos.z) * c.groundPush;
            if (need > m_vel.z) m_vel.z += (need - m_vel.z) * smoothAlpha(dt, 0.12f);
        }
        const float predicted = m_pos.z + m_vel.z * c.lookAhead;
        if (predicted < want && m_vel.z < 0.0f) m_vel.z *= std::max(0.0f, 1.0f - (want - predicted) / std::max(1.0f, clearance));
    }

    if (!descend && c.actorClearance > 0.0f) {
        if (auto* pls = RE::ProcessLists::GetSingleton()) {
            const RE::NiPoint3 ahead = m_pos + RE::NiPoint3{m_vel.x, m_vel.y, 0.0f} * 0.35f;
            float top = -1.0e9f;
            for (auto& h : pls->highActorHandles) {
                auto a = h.get();
                if (!a || a.get() == d || a->IsPlayerRef() || !a->Get3D(false)) continue;

                if (c.knockDown && m_vel.Length() >= c.knockMinSpeed && Knockable(a.get(), c)) continue;
                const RE::NiPoint3 p = a->GetPosition();
                const float nearest = std::min(std::hypot(p.x - m_pos.x, p.y - m_pos.y), std::hypot(p.x - ahead.x, p.y - ahead.y));
                if (nearest > 650.0f) continue;
                const float t = p.z + std::max(120.0f, a->GetHeight());
                if (t > m_pos.z + 500.0f) continue;

                if (const auto g = GroundHeight(d, p); !g || p.z - *g > 200.0f) continue;
                top = std::max(top, t);
            }
            if (top > -1.0e8f) {
                const float want = top + c.actorClearance;
                if (m_pos.z < want) {
                    const float need = (want - m_pos.z) * c.groundPush;
                    if (need > m_vel.z) m_vel.z += (need - m_vel.z) * smoothAlpha(dt, 0.12f);
                }
            }
        }
    }

    const float speed = m_vel.Length();
    if (!descend && c.avoidObstacles) {
        const float sh0 = std::hypot(m_vel.x, m_vel.y);
        if (sh0 > 300.0f) {
            const RE::NiPoint3 dir{m_vel.x / sh0, m_vel.y / sh0, 0.0f};
            const RE::NiPoint3 from = m_pos + dir * 900.0f + RE::NiPoint3{0, 0, 100.0f};
            const RE::NiPoint3 to = from + dir * std::max(600.0f, sh0 * 1.0f);
            if (auto hit = RayFraction(d, from, to)) {
                const float urgency = 1.0f - *hit;
                const float need = c.climbSpeed * (0.5f + 1.5f * urgency);
                if (need > m_vel.z) m_vel.z += (need - m_vel.z) * smoothAlpha(dt, 0.15f);
                m_vel.x *= 1.0f - 0.6f * urgency * dt * 4.0f;
                m_vel.y *= 1.0f - 0.6f * urgency * dt * 4.0f;
            }
        }
    }

    m_edgeDist = -1.0f;
    if (c.terrainHold && d->GetWorldspace()) {
        const float sh = std::hypot(m_vel.x, m_vel.y);
        const RE::NiPoint3 dir = sh > 50.0f ? RE::NiPoint3{m_vel.x / sh, m_vel.y / sh, 0.0f} : RE::NiPoint3{std::sin(m_yaw), std::cos(m_yaw), 0.0f};
        float lead = 0.0f;
        if (auto* pl = RE::PlayerCharacter::GetSingleton()) {
            const RE::NiPoint3 pp = pl->GetPosition();
            lead = clampf((pp.x - m_pos.x) * dir.x + (pp.y - m_pos.y) * dir.y, 0.0f, 1200.0f);
        }
        const float margin = std::max(150.0f, c.edgeMargin);
        const float edge = DistanceToUnloaded(m_pos + dir * lead, dir, margin + 6000.0f);
        m_edgeDist = edge;
        if (edge >= 0.0f) {
            const float cap = std::max(0.0f, edge - margin) * 3.0f;
            if (sh > cap && sh > 1.0f) {
                const float k = cap / sh;
                m_vel.x *= k;
                m_vel.y *= k;
            }
            if (edge < margin * 0.5f) {
                m_vel.x = -dir.x * 400.0f;
                m_vel.y = -dir.y * 400.0f;
            }
            if (sh > cap + 1.0f) m_edgeHold += dt;
            else if (cap > c.boostSpeed) m_edgeHold = 0.0f;
            if (!m_edgeLogged && sh > cap + 1.0f) {
                m_edgeLogged = true;
                spdlog::info("Terrain ahead not loaded yet ({:.0f} units from the rider at ({:.0f},{:.0f})) - slowing down until it is", edge,
                             m_pos.x, m_pos.y);
            }
        } else {
            if (m_edgeHold > 2.0f) spdlog::info("Terrain ahead loaded again after {:.1f} s", m_edgeHold);
            m_edgeHold = 0.0f;
            m_edgeLogged = false;
        }
    }

    if (!c.terrainHold && d->GetWorldspace()) {
        auto* pl = RE::PlayerCharacter::GetSingleton();
        const bool loaded = !pl || LoadedCellAt(pl->GetPosition()) != nullptr;
        if (!loaded) {
            if (m_unloadedT == 0.0f) spdlog::info("Over terrain that is not loaded yet at ({:.0f},{:.0f}) - flying on over the distant terrain", m_pos.x, m_pos.y);
            m_unloadedT += dt;
        } else {
            if (m_unloadedT > 0.0f) spdlog::info("Back over loaded terrain after {:.1f} s", m_unloadedT);
            m_unloadedT = 0.0f;
        }
        m_edgeHold = leashed ? 1.0f : 0.0f;

        if (floorZ > -1.0e8f) m_lastFloorZ = floorZ;
        else if (m_lastFloorZ > -1.0e8f && m_pos.z < m_lastFloorZ + 2000.0f && m_vel.z < 0.0f) m_vel.z *= std::max(0.0f, 1.0f - 6.0f * dt);
    }

    m_pos += (c.solidWorld && !descend) ? SweepSolid(d, m_vel * dt, c) : m_vel * dt;
    if (floorZ > -1.0e8f) m_pos.z = std::max(m_pos.z, floorZ + (descend ? 30.0f : 80.0f));
    WaterStep(d, dt, c);
    if (!descend) KnockStep(d, c);

    if (!descend && !kbHoverWalk && c.manualLanding && c.landByDive && u < 0.0f &&
        (braking || m_hovering || (!century && f <= 0.0f)) && speedH < 550.0f && height < c.minClearance + 160.0f && !skimmingWater) {
        m_diveLandT += dt;
        if (m_diveLandT > 0.35f) {
            m_diveLandT = 0.0f;
            if (const char* city = CityUnder(d, m_pos, m_vel)) {
                SayNoCityLanding(city);
            } else {
                spdlog::info("Landing by dive: braking and diving {:.0f} above the ground", height);
                RequestLand(d, c);
            }
        }
    } else {
        m_diveLandT = 0.0f;
    }

    const float newSpeedH = std::hypot(m_vel.x, m_vel.y);
    const float flightPitchUp = std::atan2(m_vel.z, std::max(newSpeedH, 1.0f));
    const float maxBody = c.maxBodyPitchDeg * kDeg;

    m_hoverW += (((m_hovering || kbHoverWalk) ? 1.0f : 0.0f) - m_hoverW) * smoothAlpha(dt, (m_hovering || kbHoverWalk) ? 0.55f : 0.45f);
    const float pitchTarget = (speed > 200.0f && !descend ? clampf(flightPitchUp * c.bodyPitchScale, -maxBody, maxBody) : 0.0f) * (1.0f - m_hoverW);
    const float prevPitch = m_bodyPitchUp;
    m_bodyPitchUp += (pitchTarget - m_bodyPitchUp) * smoothAlpha(dt, c.bodyTime);
    m_pitchRate = (m_bodyPitchUp - prevPitch) / dt;
    const float maxBank = c.maxBankDeg * kDeg;
    const float bankTarget = (1.0f - m_hoverW) * clampf(std::atan(newSpeedH * m_yawRate / std::max(1.0f, c.bankGravity)) + s * c.strafeBankDeg * kDeg, -maxBank, maxBank);
    m_bank += (bankTarget - m_bank) * smoothAlpha(dt, c.bodyTime);

    if (descend && c.manualLanding) {
        if (m_mode == Mode::kDescending && m_landPhase.load() == 0 && height <= c.landApproachHeight && m_time >= m_nextApproachTry) {
            m_nextApproachTry = m_time + 0.2f;
            BeginApproach(d, c);
        }
    } else if (descend && below && !overOpenWater && height <= 1050.0f) {
        d->SetLooking(0.0f);
        m_bodyPitchUp = 0.0f;
        m_bank = 0.0f;
        AllowFlying(d, false);
        StopSteering(Mode::kLanding, "descended to vanilla landing altitude (stay mounted)");
        return;
    }

    int featherEvent = 0;
    int hoverEvent = 0;
    bool nudge = false;
    if (c.driveGraph) {
        if (c.useHoverAnimation) {
            if (m_featherStop) {
                m_featherStop = false;
                featherEvent = 2;
            }

            const bool wantIdleHover = !descend && (kbHoverWalk || (u <= 0.0f && (gpHoverWalk || braking || (!century && std::fabs(f) < 0.05f && std::fabs(s) < 0.05f))));
            const bool wantAccelOut = !hoverWalk && (descend || u > 0.0f || boosting || (century && !braking) || (!century && (f > 0.1f || speed > c.hoverExitSpeed)));

            const float enterThresh = kbHoverWalk ? 1e9f
                                                  : (hoverWalk ? std::max(c.hoverEnterSpeed, c.hoverMoveSpeed + 250.0f)
                                                               : (braking ? std::max(c.hoverEnterSpeed, 780.0f) : c.hoverEnterSpeed));

            m_hoverWantFor = wantIdleHover ? m_hoverWantFor + dt : 0.0f;
            const float cruiseAt = m_graphCruiseAt.load();

            const bool cruiseSettled = (cruiseAt <= 0.0f) || (m_time - cruiseAt >= 0.75f);
            const bool graphCruising = (cruiseAt > m_hoverExitedAt && cruiseSettled) || (m_time - m_hoverExitedAt > 2.5f);
            const bool urgentOut = !kbHoverWalk && (descend || u > 0.0f || boosting);
            const float hoverEnterWait = kbHoverWalk ? 0.0f : 0.35f;
            if (!m_hovering && wantIdleHover && speed < enterThresh && m_hoverWantFor >= hoverEnterWait && graphCruising) {
                m_hovering = true;
                m_hoverEnteredAt = m_time;
                m_hoverRetrySent = false;
                m_hoverStartRefused = false;
                hoverEvent = 1;
                spdlog::debug("Dragon Hover enter (HoverStart, speed={:.0f})", speed);
            } else if (m_hovering) {
                if (m_hoverStartRefused.load() && m_time - m_hoverEnteredAt < 1.5f && cruiseSettled) {
                    hoverEvent = 1;
                } else if (!m_hoverRetrySent && cruiseSettled && m_time - m_hoverEnteredAt > 1.5f && d->AsActorState()->GetFlyState() != RE::FLY_STATE::kHovering) {
                    m_hoverRetrySent = true;
                    hoverEvent = 3;
                    spdlog::debug("Dragon Hover retry (HoverStartSafe)");
                }

                const float accepted = m_hoverAcceptedAt.load();
                const float hoverSince = accepted >= m_hoverEnteredAt ? accepted : m_hoverEnteredAt;

                if (!wantAccelOut && accepted >= m_hoverEnteredAt && cruiseAt > accepted + 0.3f &&
                    cruiseSettled && m_time - m_hoverResentAt > 1.0f) {
                    m_hoverResentAt = m_time;
                    m_hoverEnteredAt = m_time;
                    m_hoverStartRefused = false;
                    hoverEvent = 1;
                    spdlog::debug("Dragon Hover: the graph left it by itself - HoverStart again (after settle)");
                }
                if (wantAccelOut && (m_time - hoverSince > 2.0f || (urgentOut && m_time - m_hoverEnteredAt > 0.15f))) {
                    m_hovering = false;
                    m_hoverExitedAt = m_time;
                    hoverEvent = 2;
                    m_wing = Wing::kFlap;
                    m_wingSince = m_time;
                    m_flapBurstUntil = m_time + 1.8f;
                    m_hoverExitSpeed = std::hypot(m_vel.x, m_vel.y);
                    m_hoverRampAt = m_time;
                    spdlog::debug("Dragon Hover exit (HoverStop -> fast flight, speed={:.0f})", speed);
                }
            }

            if (c.forceCruiseState && !m_hovering && m_time - m_hoverExitedAt > 1.8f &&
                d->AsActorState()->GetFlyState() == RE::FLY_STATE::kHovering && m_time - m_lastCruiseNudge > 1.0f) {
                m_lastCruiseNudge = m_time;
                nudge = true;
                spdlog::info("Engine stayed in hovering after exit - nudging HoverToCruise");
            }
        } else {
            m_hovering = false;
            const bool canHover = !attacking && m_time >= m_hoverBlockUntil && !descend;
            if (!m_featherStop && canHover && speed < c.featherStopSpeed) {
                m_featherStop = true;
                featherEvent = 1;
                spdlog::debug("FeatherStop enter");
            } else if (m_featherStop && (speed > c.featherStopSpeed * 1.6f || !canHover)) {
                m_featherStop = false;
                featherEvent = 2;
                spdlog::debug("FeatherStop exit{}", canHover ? "" : " (attack / landing)");
            }
            if (c.forceCruiseState && d->AsActorState()->GetFlyState() == RE::FLY_STATE::kHovering && m_time - m_lastCruiseNudge > 1.0f) {
                m_lastCruiseNudge = m_time;
                nudge = true;
                spdlog::info("Engine switched to hovering - forcing cruising");
            }
        }
    }

    if (!StateFinite()) {
        Recover(d, "flight");
        return;
    }

    if (in.targetLockPressed && !descend) ToggleTargetLock(d, c);
    UpdateAim(d, c);

    {
        const float downRad = clampf(c.downBreathPitchDeg, 10.0f, 85.0f) * kDeg;
        const RE::NiPoint3 fwdH{std::sin(m_yaw), std::cos(m_yaw), 0.0f};
        const RE::NiPoint3 snoutApprox = m_pos + fwdH * 450.0f;
        const RE::NiPoint3 downDir{std::sin(m_yaw) * std::cos(downRad), std::cos(m_yaw) * std::cos(downRad), -std::sin(downRad)};
        m_downAimPoint = snoutApprox + downDir * 6000.0f;
    }
    UpdateMana(dt, c);
    if (!descend) Attacks(d, dt, in, c, false);

    if (c.engineHeadTrack && m_aimValid && Finite(m_aimPoint)) {
        if (auto* proc = d->GetActorRuntimeData().currentProcess) {
            RE::NiPoint3 look = (m_breathMode == BreathMode::kDownward && Finite(m_downAimPoint)) ? m_downAimPoint : m_aimPoint;
            proc->SetHeadtrackTarget(d, look);
        }
    }

    float gs = std::min(1.0f, c.graphSpeedCeiling / std::max(1.0f, c.boostSpeed));
    if (m_graphMaxSpeed > 100.0f) gs = std::min(gs, 0.8f * m_graphMaxSpeed / std::max(1.0f, c.boostSpeed));

    const float desired = vDes.Length();

    const bool climbing = !kbHoverWalk && !m_hovering && (u > 0.0f || m_vel.z > 250.0f);
    {
        const float want = (u > 0.0f && !descend && !m_hovering && !kbHoverWalk) ? clampf(c.climbFlapRate, 1.0f, 2.2f) : 1.0f;
        const float cur = m_climbRate.load();
        m_climbRate = cur + (want - cur) * smoothAlpha(dt, want > cur ? 0.25f : 0.5f);
    }
    const bool diving = m_vel.z < -400.0f && speed > 900.0f;
    const bool wantFlap = !descend && (climbing || speed < 900.0f ||
                                       (!diving && (desired > speed * 1.08f || (boosting && speed < c.boostSpeed * 0.97f))));

    const bool wantBrake = !wantFlap && !(c.useHoverAnimation && kbHoverWalk) &&
                           (braking || descend || u < 0.0f || desired < speed * 0.80f);
    if (m_wing == Wing::kGlide && c.glideFlapEvery > 0.0f && m_time - m_wingSince > c.glideFlapEvery && m_time > m_flapBurstUntil)
        m_flapBurstUntil = m_time + 1.8f;
    const Wing want = wantFlap || m_time < m_flapBurstUntil ? Wing::kFlap : (wantBrake ? Wing::kFeather : Wing::kGlide);
    if (want != m_wing && (m_time - m_wingSince >= c.wingStateMinTime || (wantFlap && m_time - m_wingSince > 0.25f))) {
        m_wing = want;
        m_wingSince = m_time;
    }
    const float ratio = m_wing == Wing::kFlap ? 1.0f / std::max(1.15f, c.flapTargetScale) : (m_wing == Wing::kFeather ? 1.32f : 1.0f);

    const float rawTarget = speed / ratio;
    const float target = m_wing == Wing::kFlap ? std::max(rawTarget, speed + 850.0f) : rawTarget;

    {
        const float ga = smoothAlpha(dt, c.graphSmoothTime);
        float td = clampf(-(m_yawRate / kDeg) * c.graphTurnScale, -22.0f, 22.0f);
        float pd = clampf(-(m_pitchRate / kDeg) * c.graphPitchScale, -8.0f, 8.0f);
        if (std::fabs(td) + std::fabs(pd) > 24.0f) pd *= std::max(0.0f, 24.0f - std::fabs(td)) / std::max(0.01f, std::fabs(pd));
        m_gTurn += (td - m_gTurn) * ga;
        m_gPitch += (pd - m_gPitch) * ga;
    }

    std::lock_guard l(m_sharedMutex);
    m_packet.valid = true;
    m_packet.id = m_dragonID;
    m_packet.pos = m_pos;
    m_packet.vel = m_vel;
    m_packet.yaw = m_yaw;
    m_packet.angleX = -m_bodyPitchUp;
    m_packet.setPitch = c.pitchViaAngle;

    if (m_hovering) {
        m_packet.speed = 0.0f;
        m_packet.targetSpeed = 0.0f;
        m_gTurn = 0.0f;
        m_gPitch = 0.0f;
    } else {
        m_packet.speed = speed * gs;
        m_packet.targetSpeed = m_wing == Wing::kFlap ? std::max(target * gs, m_packet.speed + 650.0f) : target * gs;
    }

    m_packet.turnDelta = m_hovering ? 0.0f : m_gTurn;
    m_packet.pitchDelta = m_hovering ? 0.0f : m_gPitch;
    RE::NiPoint3 md = speed > 50.0f ? m_vel / speed : RE::NiPoint3{};
    if (u > 0.0f && !m_hovering && !kbHoverWalk) md.z = std::max(md.z, 0.9f);
    m_packet.moveDir = md;
    m_packet.hover = m_featherStop;
    m_packet.driveGraph = c.driveGraph;
    m_packet.ccVel = c.charControllerVelocity;
    m_packet.update3D = c.update3DAfterMove;
    m_packet.early = c.earlyPlace;
    m_packet.forceCruise = c.forceCruiseState && !m_hovering && (!c.useHoverAnimation || m_time - m_hoverExitedAt > 1.8f);
    m_packet.ground = false;
    m_packet.direction = 0.0f;
    m_packet.headTrackingOff = c.disableHeadTracking && !c.engineHeadTrack;
    m_packet.headTrackingOn = c.engineHeadTrack && m_aimValid;
    m_packet.headtrackTarget = (m_breathMode == BreathMode::kDownward && Finite(m_downAimPoint)) ? m_downAimPoint : m_aimPoint;
    if (featherEvent) m_packet.featherEvent = featherEvent;
    if (hoverEvent) m_packet.hoverEvent = hoverEvent;
    if (nudge) m_packet.cruiseNudge = true;
    auto locked = m_lockedTarget.get();
    m_shared.dragonID = m_dragonID;
    m_shared.steering = true;
    m_shared.controlEnabled = m_enabled.load();
    m_shared.mode = m_mode;
    m_shared.hovering = m_hovering;
    m_shared.bankRad = m_bank;
    m_shared.bodyPitchUpRad = m_bodyPitchUp;
    m_shared.yawRate = m_yawRate;
    m_shared.pitchRate = m_pitchRate;
    m_shared.aimValid = m_aimValid;
    m_shared.aimPoint = m_aimPoint;
    m_shared.downAimPoint = m_downAimPoint;
    m_shared.breathMode = m_breathMode;
    m_shared.aimLocked = static_cast<bool>(m_aimTarget.get());
    m_shared.hardLocked = static_cast<bool>(locked);
    m_shared.lockPoint = locked ? (locked->GetPosition() + RE::NiPoint3{0, 0, locked->GetHeight() * 0.6f}) : RE::NiPoint3{};
    m_shared.lockName = locked && locked->GetName() ? locked->GetName() : "";
    m_shared.mana = m_mana;
    m_shared.manaMax = std::max(1.0f, c.dragonManaMax);
    m_shared.manaEnabled = c.useDragonMana;
    m_shared.manaExternal = m_manaExternal.load();
    m_shared.manaBarColor = m_manaBarColor;
    m_shared.manaFlashColor = m_manaFlashColor;
    m_shared.neckWeight = attacking ? c.neckAttackWeight : c.neckLookWeight;
    m_shared.speed = speed;
    m_shared.vel = m_vel;
    m_shared.setPos = m_pos;
    m_shared.air = m_air;
    m_shared.thinAir = m_thinAir;
    m_shared.waitingForTerrain = m_edgeHold > 0.3f;
    m_shared.edgeTurn = m_edgeTurn;
}

void Flight::ThinAir(RE::Actor* d, RE::PlayerCharacter* pl, float dt, float height, const Config& c) {
    if (c.airDisableInApocrypha && IsInApocrypha(d, pl)) {
        m_thinAir = false;
        m_air = 1.0f;
        m_airWarned = false;
        if (m_mode != Mode::kFlying && m_mode != Mode::kDescending) {
            std::lock_guard l(m_sharedMutex);
            m_shared.air = 1.0f;
            m_shared.thinAir = false;
        }
        return;
    }
    m_thinAir = c.airCeiling > 0.0f && height < 1.0e5f && height > c.airCeiling;
    if (m_thinAir) m_air -= dt / std::max(1.0f, c.airSeconds);
    else m_air += dt / std::max(1.0f, c.airSeconds * 0.35f);
    m_air = clampf(m_air, 0.0f, 1.0f);
    if (m_thinAir && !m_airWarned) {
        m_airWarned = true;
        RE::SendHUDMessage::ShowHUDMessage("The air is too thin up here - dive!");
        spdlog::info("Thin air: {:.0f} above the ground (ceiling {:.0f})", height, c.airCeiling);
    }
    if (!m_thinAir && m_air >= 1.0f) m_airWarned = false;
    const bool hurting = m_thinAir && m_air <= 0.0f && pl && !pl->IsDead() && c.airDamagePerSec > 0.0f;
    if (hurting) {
        auto* av = pl->AsActorValueOwner();
        const float maxHp = std::max(1.0f, av->GetPermanentActorValue(RE::ActorValue::kHealth));
        av->DamageActorValue(RE::ActorValue::kHealth, maxHp * c.airDamagePerSec * 0.01f * dt);
    }

    if (c.airVoice && pl && !pl->IsDead()) {
        const float secondsLeft = m_air * std::max(1.0f, c.airSeconds);
        const bool hurtSoon = m_thinAir && c.airDamagePerSec > 0.0f && secondsLeft <= 0.5f;
        if (hurtSoon && !m_airHurtVoicing) m_nextAirHurtVoice = m_time;
        m_airHurtVoicing = hurtSoon;
        const bool wantBreath = m_thinAir && m_air < 0.985f && !hurtSoon;
        if (wantBreath) {
            if (m_breathingAudio == 0 || !audio::IsPlaying(m_breathingAudio)) {
                m_breathingAudio = m_breathingTried ? 0 : sound::PlayBreathingLoop(BreathingVariant(pl), c.playerVoiceVolume);
                if (m_breathingAudio == 0) m_breathingTried = true;
            } else {
                audio::SetVolume(m_breathingAudio, c.playerVoiceVolume);
            }
            if (m_breathingAudio == 0 && m_air > 0.0f && m_time >= m_nextAirBreathVoice) {
                m_nextAirBreathVoice = m_time + 7.0f;
                voice::PlayerSay(RE::DIALOGUE_DATA::Subtype::kOutofBreath);
                CaptureVoice(pl, c.playerVoiceVolume, 3.0, CaptureFallback::kNone);
            }
        } else if (m_breathingAudio != 0) {
            audio::Stop(m_breathingAudio);
            m_breathingAudio = 0;
        }
        if (hurtSoon && m_time >= m_nextAirHurtVoice) {
            m_nextAirHurtVoice = m_time + 2.5f;
            voice::PlayerSay(RE::DIALOGUE_DATA::Subtype::kHit);
            CaptureVoice(pl, c.playerHurtVolume, 2.0, CaptureFallback::kNone);
        }
        if (!m_thinAir) m_nextAirBreathVoice = std::min(m_nextAirBreathVoice, m_time + 1.0f);
    }
    if (m_mode != Mode::kFlying && m_mode != Mode::kDescending) {
        std::lock_guard l(m_sharedMutex);
        m_shared.air = m_air;
        m_shared.thinAir = false;
    }
}

int Flight::BreathingVariant(RE::PlayerCharacter* pl) {
    auto* npc = pl ? pl->GetActorBase() : nullptr;
    const int female = npc && npc->IsFemale() ? 1 : 0;
    auto* race = pl ? pl->GetRace() : nullptr;
    const std::string rn = race && race->GetFormEditorID() ? race->GetFormEditorID() : "";
    if (rn.find("Khajiit") != std::string::npos) return 2 + female;
    if (rn.find("Orc") != std::string::npos) return 4 + female;
    return female;
}

void Flight::CountOffBones(RE::Actor* d, int& n, float& worst, bool log, const Config& c) {
    if (!c.logProbe) return;
    auto* root = d->Get3D(false);
    if (!root || m_mode != Mode::kFlying) return;

    m_dragonNodes.clear();
    {
        static thread_local std::vector<RE::NiAVObject*> stack;
        stack.clear();
        stack.push_back(root);
        while (!stack.empty() && m_dragonNodes.size() < 4096) {
            auto* node = stack.back()->AsNode();
            stack.pop_back();
            if (!node) continue;
            for (auto& ch : node->GetChildren()) {
                if (!ch || !ch->AsNode()) continue;
                m_dragonNodes.push_back(ch.get());
                stack.push_back(ch.get());
            }
        }
    }
    int count = 0;
    float worstHere = 0.0f;
    std::string names;
    for (auto* b : m_dragonNodes) {
        auto* p = b->parent;
        if (!p) continue;
        const RE::NiPoint3 want = p->world.translate + MV(p->world.rotate, b->local.translate * p->world.scale);
        const M3 R = MMul(p->world.rotate, b->local.rotate);
        float dr = 0.0f;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) dr = std::max(dr, std::fabs(R.entry[i][j] - b->world.rotate.entry[i][j]));
        const float dp = (want - b->world.translate).Length();
        if (dp > 0.5f || dr > 0.01f) {
            ++count;
            worstHere = std::max(worstHere, std::max(dp, dr * 100.0f));
            if (log && count <= 14) names += std::format("{}{} ({:.0f}/{:.2f})", names.empty() ? "" : ", ", b->name.c_str(), dp, dr);
        }
    }
    n = std::max(n, count);
    worst = std::max(worst, worstHere);
    if (log && count > 0 && !m_offLogged) {
        m_offLogged = true;
        spdlog::info("Dragon bones not at parent x local at the end of the frame's updates: {} of {} - name (units off / rotation off): {}",
                     count, m_dragonNodes.size(), names);
    }
}

void Flight::AfterPlayerUpdate(RE::PlayerCharacter* pl, RE::Actor* mount) {
    m_afterPlValid = false;
    if (!pl || !mount || m_dragonID == 0 || mount->GetFormID() != m_dragonID) return;
    auto* rroot = pl->Get3D(false);
    auto* saddle = SaddleOf(mount->Get3D(false));
    if (!rroot || !saddle) return;
    m_afterPlS = saddle->world.translate;
    m_afterPlR = rroot->world.translate;
    m_afterPlValid = Finite(m_afterPlS) && Finite(m_afterPlR);
}

void Flight::MetersTick() {
    const Config c = CfgSnapshot();
    TickBreathReleases();
    TickTestSounds();
    AirUI(c);
    ManaUI(c);
    HealthUI(c);
}

void Flight::LateFrame() {
    const Config c = CfgSnapshot();
    MetersTick();
    if (m_dragonID == 0 || !m_enabled) return;
    auto* pl = RE::PlayerCharacter::GetSingleton();
    auto d = m_dragon.get();
    if (!pl || !d) return;
    if (auto* ui = RE::UI::GetSingleton(); ui && ui->GameIsPaused()) return;
    if (WorldFrozen()) return;
    GlueRider(d.get(), pl, c);
    CountOffBones(d.get(), m_offLate, m_offLateMax, true, c);
}

void Flight::AirUI(const Config& c) {
    RE::GPtr<RE::GFxMovieView> movie;
    if (c.airUseOxygenMeter) {
        if (auto* ui = RE::UI::GetSingleton()) {
            for (const char* name : {"oxygenMeter2", "OxygenMeter2", "Oxygen Meter 2"}) {
                if (auto menu = ui->GetMenu(name); menu && menu->uiMovie) {
                    movie = menu->uiMovie;
                    break;
                }
            }
        }
    }
    m_airExternal = static_cast<bool>(movie);
    if (!m_airMenuLogged && m_dragonID != 0) {
        m_airMenuLogged = true;
        spdlog::info("Air meter: {}", movie ? "OxygenMeter2's meter" : "no OxygenMeter2 menu found");
    }
    if (!movie) {
        m_airShown = false;
        m_airColorSet = false;
        return;
    }
    const bool want = m_dragonID != 0 && (m_thinAir || m_air < 0.995f);
    if (want) {
        const RE::GFxValue pct(static_cast<double>(clampf(m_air, 0.0f, 1.0f) * 100.0f));
        const RE::GFxValue full(100.0), yes(true);
        movie->SetVisible(true);
        movie->SetVariable("main._alpha", full, RE::GFxMovie::SetVarType::kNormal);
        movie->SetVariable("main._visible", yes, RE::GFxMovie::SetVarType::kNormal);

        if (c.airBarBlueColor && (!m_airColorSet || !m_airShown)) {
            RE::GFxValue cols[2];
            cols[0].SetNumber(static_cast<double>(0x3A9DFF));
            cols[1].SetNumber(static_cast<double>(0x80C8FF));
            movie->Invoke("main.setBarAndFlashColor", nullptr, cols, 2);
            m_airColorSet = true;
        }
        bool a = true;
        if (!m_airShown) {
            movie->Invoke("main.doShow", nullptr, nullptr, 0);
            a = movie->Invoke("main.setMeterPercent", nullptr, &pct, 1);
        }
        const bool b = movie->Invoke("main.updateMeterPercent", nullptr, &pct, 1);
        if (!m_airShown) {
            m_airShown = true;
            spdlog::info("Air meter shown on OxygenMeter2 (blue): setMeterPercent {} updateMeterPercent {} visible {}", a, b, movie->GetVisible());
        }
        if (m_air < 0.35f && m_time > m_airFlashAt) {
            m_airFlashAt = m_time + 1.0f;
            movie->Invoke("main.doFlash", nullptr, nullptr, 0);
        }
    } else if (m_airShown) {
        m_airShown = false;
        m_airColorSet = false;
        movie->Invoke("main.doFadeOut", nullptr, nullptr, 0);
        movie->SetVisible(false);
    }
}

namespace {
class MeterMenu : public RE::IMenu {
public:
    static constexpr const char* MENU_PATH = "oxygenMeter2";

    MeterMenu() {
        inputContext = Context::kNone;
        depthPriority = 0;
        menuFlags.set(RE::UI_MENU_FLAGS::kAlwaysOpen);
        menuFlags.set(RE::UI_MENU_FLAGS::kRequiresUpdate);
        menuFlags.set(RE::UI_MENU_FLAGS::kAllowSaving);

        if (auto* sm = RE::BSScaleformManager::GetSingleton()) {
            sm->LoadMovie(this, this->uiMovie, MENU_PATH);
        }
        if (uiMovie) {
            uiMovie->SetMouseCursorCount(0);
            uiMovie->SetVisible(false);
        }
    }

    static RE::IMenu* Creator() { return new MeterMenu(); }
};

struct Meter {
    const char* name;
    const char* what;
    bool registered = false, shown = false;
    bool unknown = true;
    const void* lastMovie = nullptr;
    std::uint64_t nextOpenTry = 0;
    std::uint32_t lastColor = 0xFFFFFFFF;
    float lastX = -1.0f, lastY = -1.0f, lastScale = -1.0f;

    bool Drive(bool a_mayOpen, bool a_want, float a_frac, float a_x, float a_y, float a_scale, std::uint32_t a_color, std::uint32_t a_flash,
               bool a_flashNow) {
        auto* ui = RE::UI::GetSingleton();
        if (!ui) return false;
        if (!registered) {
            registered = true;
            ui->Register(name, MeterMenu::Creator);
            spdlog::info("Registered Scaleform menu '{}' (loads '{}')", name, MeterMenu::MENU_PATH);
        }
        RE::GPtr<RE::IMenu> menu = ui->GetMenu(name);
        if (!menu) {
            shown = false;
            const std::uint64_t now = ::GetTickCount64();
            if (a_mayOpen && now >= nextOpenTry) {
                nextOpenTry = now + 5000;
                if (auto* mq = RE::UIMessageQueue::GetSingleton()) mq->AddMessage(name, RE::UI_MESSAGE_TYPE::kShow, nullptr);
            }
            return false;
        }
        RE::GPtr<RE::GFxMovieView> movie = menu->uiMovie;
        if (!movie) return false;

        if (movie.get() != lastMovie) {
            lastMovie = movie.get();
            shown = false;
            unknown = true;
            lastColor = 0xFFFFFFFF;
            lastX = lastY = lastScale = -1.0f;
        }
        if (a_want) {
            unknown = false;
            movie->SetVisible(true);
            const RE::GFxValue full(100.0), yes(true);
            movie->SetVariable("main._alpha", full, RE::GFxMovie::SetVarType::kNormal);
            movie->SetVariable("main._visible", yes, RE::GFxMovie::SetVarType::kNormal);

            if (!shown || std::fabs(a_x - lastX) > 0.05f || std::fabs(a_y - lastY) > 0.05f || std::fabs(a_scale - lastScale) > 0.05f) {
                if (auto* def = movie->GetMovieDef()) {
                    const double w = def->GetWidth() > 0.0f ? def->GetWidth() : 1280.0;
                    const double h = def->GetHeight() > 0.0f ? def->GetHeight() : 720.0;
                    RE::GFxValue posArray[5]{RE::GFxValue((static_cast<double>(a_x) / 100.0) * w), RE::GFxValue((static_cast<double>(a_y) / 100.0) * h),
                                             RE::GFxValue(-90.0), RE::GFxValue(static_cast<double>(a_scale) * 0.60),
                                             RE::GFxValue(static_cast<double>(a_scale))};
                    movie->Invoke("main.setLocation", nullptr, posArray, 5);
                    lastX = a_x, lastY = a_y, lastScale = a_scale;
                }
            }
            if (!shown || lastColor != a_color) {
                RE::GFxValue cols[2]{RE::GFxValue(static_cast<double>(a_color)), RE::GFxValue(static_cast<double>(a_flash))};
                movie->Invoke("main.setBarAndFlashColor", nullptr, cols, 2);
                lastColor = a_color;
            }
            const RE::GFxValue pct(static_cast<double>(clampf(a_frac, 0.0f, 1.0f) * 100.0f));
            if (!shown) {
                movie->Invoke("main.doShow", nullptr, nullptr, 0);
                movie->Invoke("main.setMeterPercent", nullptr, &pct, 1);
                shown = true;
                spdlog::info("{} meter shown (color #{:06X}, at {:.1f} % / {:.1f} % of the screen)", what, a_color, a_x, a_y);
            } else {
                movie->Invoke("main.updateMeterPercent", nullptr, &pct, 1);
            }
            if (a_flashNow) movie->Invoke("main.doFlash", nullptr, nullptr, 0);
        } else if (shown || unknown) {
            shown = false;
            unknown = false;
            movie->Invoke("main.doFadeOut", nullptr, nullptr, 0);
            movie->SetVisible(false);
        }
        return true;
    }
};
Meter g_manaMeter{"DragonFlightManaMeter", "Dragon Mana"};
Meter g_healthMeter{"DragonFlightHealthMeter", "Dragon health"};
}

void ResetMeters() {
    for (auto* m : {&g_manaMeter, &g_healthMeter}) {
        m->shown = false;
        m->unknown = true;
        m->lastMovie = nullptr;
        m->lastColor = 0xFFFFFFFF;
        m->lastX = m->lastY = m->lastScale = -1.0f;
        m->nextOpenTry = 0;
    }
}

void Flight::ManaUI(const Config& c) {
    static float s_lastFrac = 1.0f;
    static std::uint64_t s_revealUntil = 0;
    static float s_nextFlash = 0.0f;

    const std::uint64_t now = ::GetTickCount64();
    const float frac = clampf(m_mana / std::max(1.0f, c.dragonManaMax), 0.0f, 1.0f);
    if (std::fabs(frac - s_lastFrac) > 0.002f) {
        s_revealUntil = now + 3000;
        s_lastFrac = frac;
    }
    const bool on = m_dragonID != 0 && m_enabled && c.useDragonMana;
    const bool want = on && (c.manaBarAlwaysShow || frac < 0.995f || now <= s_revealUntil || m_manaFlashPending);
    bool flash = false;
    if (want && (m_manaFlashPending || frac < 0.15f) && m_time >= s_nextFlash) {
        flash = true;
        s_nextFlash = m_time + 0.8f;
    }
    const bool external = g_manaMeter.Drive(m_dragonID != 0 && c.useDragonMana, want, frac, c.manaBarX, c.manaBarY, c.manaBarScale, m_manaBarColor,
                                            m_manaFlashColor, flash);
    if (external && flash) m_manaFlashPending = false;
    m_manaExternal = external;
}

void Flight::HealthUI(const Config& c) {
    static RE::FormID s_lastDragon = 0;
    static float s_lastFrac = 1.0f;
    static std::uint64_t s_revealUntil = 0;
    static float s_nextFlash = 0.0f;

    const std::uint64_t now = ::GetTickCount64();
    const RE::FormID curDragon = m_dragonID.load();
    const bool on = curDragon != 0 && m_enabled && c.showDragonHealth;
    float frac = 1.0f;
    if (on) {
        if (auto d = m_dragon.get()) {
            const float cur = d->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth);
            const float max = d->AsActorValueOwner()->GetPermanentActorValue(RE::ActorValue::kHealth) +
                              d->GetActorValueModifier(RE::ACTOR_VALUE_MODIFIER::kTemporary, RE::ActorValue::kHealth);
            if (std::isfinite(cur) && std::isfinite(max) && max > 1.0f) frac = clampf(cur / max, 0.0f, 1.0f);
        }
    }
    if (curDragon != s_lastDragon) {
        s_lastDragon = curDragon;
        s_lastFrac = frac;
        s_revealUntil = 0;
    } else if (frac < s_lastFrac - 0.001f || frac > s_lastFrac + 0.005f) {
        s_revealUntil = now + 4500;
        s_lastFrac = frac;
    } else {
        s_lastFrac = frac;
    }

    const bool want = on && (c.healthBarAlwaysShow || now <= s_revealUntil || now <= m_dragonHurtRevealUntil.load());
    bool flash = false;
    if (want && frac < 0.25f && m_time >= s_nextFlash) {
        flash = true;
        s_nextFlash = m_time + 1.0f;
    }
    const std::uint32_t color = static_cast<std::uint32_t>(c.healthBarColor) & 0xFFFFFF;

    const std::uint32_t flashColor = (((((color >> 16) & 0xFF) + 255) / 2) << 16) | (((((color >> 8) & 0xFF) + 255) / 2) << 8) | (((color & 0xFF) + 255) / 2);
    const bool external = g_healthMeter.Drive(m_dragonID != 0 && c.showDragonHealth, want, frac, c.healthBarX, c.healthBarY, c.manaBarScale, color,
                                              flashColor, flash);
    std::lock_guard l(m_sharedMutex);
    m_shared.health = frac;
    m_shared.healthShown = want;
    m_shared.healthExternal = external;
    m_shared.healthBarColor = color;
}

void Flight::GlueRider(RE::Actor* d, RE::PlayerCharacter* pl, const Config& c) {
    auto* droot = d->Get3D(false);
    auto* rroot = pl->Get3D(false);
    if (!droot || !rroot) {
        m_seat = {};
        return;
    }
    Seat& s = m_seat;
    if (s.dragonRoot != droot || s.riderRoot != rroot) {
        s = {};
        s.dragonRoot = droot;
        s.riderRoot = rroot;
        auto find = [&](const char* n) { return RE::NiPointer<RE::NiAVObject>(droot->GetObjectByName(RE::BSFixedString(n))); };
        s.saddle = find("NPC Saddlebone");
        s.jaw = find("NPC Jaw");
        s.tongue = find("NPC Tongue2");
        if (c.calmRiderGear) CollectGear(rroot, s.gear);
    }
    bool dirty = false;
    if (c.calmRiderGear) {
        for (auto& [n, t] : s.gear) {
            if (SameT(n->local, t)) continue;
            n->local = t;
            dirty = true;
        }
    }
    if (dirty) {
        RE::NiUpdateData ud{};
        rroot->Update(ud);
    }
    s.lateValid = s.saddle != nullptr;
    if (s.saddle) {
        s.lateRider = rroot->world.translate;
        s.lateSaddle = s.saddle->world.translate;
        const float gap = (s.lateRider - s.lateSaddle).Length();
        float cur = m_glueMax.load();
        while (gap > cur && !m_glueMax.compare_exchange_weak(cur, gap)) {}
    }
    if (s.tongue && s.jaw) {
        s.lateTongue = (s.tongue->world.translate - s.jaw->world.translate).Length();
        m_lateTongueMax = std::max(m_lateTongueMax, s.lateTongue);
    }

    m_lateSeat.valid = false;
    if (s.saddle && MFinite(s.saddle->world) && MFinite(rroot->world)) {
        const float gap = (rroot->world.translate - s.saddle->world.translate).Length();
        m_probe.lateGap = std::max(m_probe.lateGap, gap);
        if (m_preValid) m_probe.saddleAfterDraw = std::max(m_probe.saddleAfterDraw, (s.saddle->world.translate - m_preS).Length());
        if (pl->AsActorState()->GetSitSleepState() == RE::SIT_SLEEP_STATE::kIsSitting && gap < 60.0f) {
            m_lateSeat.valid = true;
            m_lateSeat.frame = m_frameNo;
            m_lateSeat.dragonRoot = droot;
            m_lateSeat.riderRoot = rroot;
            m_lateSeat.saddle = s.saddle;
            m_lateSeat.S = s.saddle->world;
            m_lateSeat.R = rroot->world;
        }
    }
}

bool Flight::StateFinite() const {
    return Finite(m_pos) && Finite(m_vel) && std::isfinite(m_yaw) && std::isfinite(m_yawRate) && std::isfinite(m_bank) &&
           std::isfinite(m_bodyPitchUp) && std::isfinite(m_pitchRate);
}

void Flight::Recover(RE::Actor* d, const char* where) {
    ++m_nanCount;
    if (m_time >= m_nextNanLog) {
        m_nextNanLog = m_time + 2.0f;
        spdlog::error("Non-finite {} state (#{}): pos ({},{},{}) vel ({},{},{}) yaw {} yawRate {} bank {} pitch {} pitchRate {} | "
                      "camPos ({},{},{}) camFwd ({},{},{}) dt {} dragon ({},{},{}) angZ {} - reset to the dragon's position",
                      where, m_nanCount, m_pos.x, m_pos.y, m_pos.z, m_vel.x, m_vel.y, m_vel.z, m_yaw, m_yawRate, m_bank,
                      m_bodyPitchUp, m_pitchRate, m_camPos.x, m_camPos.y, m_camPos.z, m_camFwd.x, m_camFwd.y, m_camFwd.z,
                      m_lastDt, d->GetPositionX(), d->GetPositionY(), d->GetPositionZ(), d->GetAngleZ());
    }
    const auto pos = d->GetPosition();
    m_pos = Finite(pos) ? pos : (Finite(m_prevPos) ? m_prevPos : RE::NiPoint3{});
    m_vel = {};
    m_yaw = std::isfinite(d->GetAngleZ()) ? wrapPi(d->GetAngleZ()) : 0.0f;
    m_yawRate = m_bank = m_bodyPitchUp = m_pitchRate = 0.0f;
    m_groundSpeed = 0.0f;
    std::lock_guard l(m_sharedMutex);
    m_packet.valid = false;
}

void Flight::PlaceEarly(RE::Actor* d, const Config&) {
    Packet p;
    {
        std::lock_guard l(m_sharedMutex);
        if (!m_packet.valid || m_packet.id != d->GetFormID()) return;
        p = m_packet;
    }
    if (!Finite(p.pos) || !std::isfinite(p.yaw)) return;
    const float oldYaw = d->GetAngleZ();
    d->SetPosition(p.pos, true);
    d->SetHeading(p.yaw);
    if (p.setPitch && std::isfinite(p.angleX)) d->SetLooking(p.angleX);
    auto* root = d->Get3D(false);

    if (root && root->parent) {
        const auto& P = root->parent->world;
        if (P.translate.Length() > 1.0f || std::fabs(P.rotate.entry[0][0] - 1.0f) > 1e-3f || std::fabs(P.rotate.entry[1][1] - 1.0f) > 1e-3f) {
            static bool logged = false;
            if (!logged) {
                logged = true;
                spdlog::warn("Early placement: the dragon's parent node is not at the origin ({:.0f},{:.0f},{:.0f}) - 3D not moved early",
                             P.translate.x, P.translate.y, P.translate.z);
            }
            root = nullptr;
        }
    }
    if (root) {
        const float th = std::isfinite(oldYaw) ? -wrapPi(p.yaw - oldYaw) : 0.0f;
        const float cs = std::cos(th), sn = std::sin(th);
        RE::NiMatrix3 r = root->local.rotate;
        for (int j = 0; j < 3; ++j) {
            const float x = r.entry[0][j], y = r.entry[1][j];
            r.entry[0][j] = cs * x - sn * y;
            r.entry[1][j] = sn * x + cs * y;
        }
        root->local.rotate = r;
        root->local.translate = p.pos;
        RE::NiUpdateData ud{};
        root->Update(ud);
    }
    m_earlyPlaced = true;
}

void PlayOnCamera(RE::BGSSoundDescriptorForm* a_sound, float a_volume);

namespace {
bool IsHostileEnemy(RE::Actor* a, RE::Actor* d, RE::PlayerCharacter* player, const RE::Actor* lockedPtr) {
    if (!a || a == d || a->IsPlayerRef() || a->IsDead() || a->IsDisabled() || !a->Get3D(false)) return false;
    if (lockedPtr && a == lockedPtr) return false;
    if (a->IsPlayerTeammate()) return false;
    if (a->IsCommandedActor()) {
        if (auto cmd = a->GetCommandingActor(); cmd && (cmd.get() == player || cmd.get() == d)) return false;
    }
    bool hostile = (player && a->IsHostileToActor(player)) || (d && a->IsHostileToActor(d));
    if (!hostile && a->IsInCombat()) {
        if (auto tgt = a->GetActorRuntimeData().currentCombatTarget.get();
            tgt && (tgt.get() == player || tgt.get() == d)) {
            hostile = true;
        }
    }
    return hostile;
}

void CopyEnemyName(char (&dst)[48], RE::Actor* a) {
    const char* nm = a ? a->GetDisplayFullName() : nullptr;
    if (!nm || !*nm) nm = a ? a->GetName() : nullptr;
    if (!nm) {
        dst[0] = '\0';
        return;
    }
    std::strncpy(dst, nm, sizeof(dst) - 1);
    dst[sizeof(dst) - 1] = '\0';
}
}

void Flight::UpdateNearbyEnemies(RE::Actor* d, RE::PlayerCharacter* player, const InputSnapshot& in, const Config& c) {
    if (!d || !m_enabled) {
        m_enemyToggleOn = false;
        m_radarActive = false;
        m_radarTargets.clear();
        std::lock_guard l(m_sharedMutex);
        m_shared.nearbyEnemyCount = 0;
        m_shared.nearbyEnemyAlpha = 0.0f;
        return;
    }

    const int mode = std::clamp(c.enemyMarkerMode, 0, 2);
    if (mode != 1) m_enemyToggleOn = false;
    if (mode != 2) {
        m_radarActive = false;
        m_radarTargets.clear();
    }

    const float maxR = clampf(c.enemyMarkerRange, 500.0f, 40000.0f);
    const float maxR2 = maxR * maxR;
    const RE::NiPoint3 origin = d->GetPosition();
    const auto lockedPtr = m_lockedTarget.get();

    if (mode == 2) {
        const bool canRoarMode = (m_mode == Mode::kFlying || m_mode == Mode::kLanded);
        const bool midAttack = (m_breathMode != BreathMode::kNone) || m_breathing || m_meleeActive.load() || (m_pendingMelee != nullptr);
        if (in.enemyScanPressed && canRoarMode && !midAttack && m_time >= m_radarRoarUntil.load()) {
            if (!SpendMana(c.radarManaCost, c)) {
                return;
            }

            m_radarRoarUntil = m_time + 1.55f;
            m_primaryDown = m_primaryBreathActive = m_downBreathActive = false;
            m_ballQueued = false;
            m_pending = 0;
            m_secDown = m_secHold = m_secSwitch = false;
            m_meleeWant = 0;
            m_noRoarUntil = -100.0f;
            m_breathOrBallActive = false;
            m_lastRoarAt = m_time;
            m_radarOverlayAt = FxClock();

            const bool graphRoar = (m_mode == Mode::kFlying && !m_hovering) ? SendEvent(d, "roarStart") : false;
            if (!graphRoar) {
                m_radarJawUntil = m_time + 1.35f;
            }

            if (c.radarRoarVolume > 0.0f) {
                if (auto* roarDesc = RE::TESForm::LookupByID<RE::BGSSoundDescriptorForm>(0x0003F35F)) {
                    PlayOnCamera(roarDesc, clampf(c.radarRoarVolume, 0.0f, 4.0f));
                } else {
                    PlayDragonSound(d, "NPCDragonFlightRoarSD", clampf(c.radarRoarVolume, 0.0f, 4.0f));
                }
            }
            if (c.radarPulseVolume > 0.0f) {
                sound::PlayRadarPulse(c.radarPulseVolume);
            }

            if (c.radarFxScale > 0.01f) {
                const float sc = clampf(c.radarFxScale, 0.05f, 15.0f);
                if (auto* artObj = RE::TESForm::LookupByID<RE::BGSArtObject>(0x0007534B)) {
                    d->ApplyArtObject(artObj, 3.0f);
                }
                RE::TESObjectCELL* fxCell = d->GetParentCell() ? d->GetParentCell() : (player ? player->GetParentCell() : nullptr);
                if (fxCell) {
                    RE::NiPoint3 fxPos = origin + RE::NiPoint3{0.0f, 0.0f, 240.0f};
                    if (auto* dr = d->Get3D(false)) {
                        if (auto* hub = dr->GetObjectByName(RE::BSFixedString("NPC Hub01")); hub && Finite(hub->world.translate)) {
                            fxPos = hub->world.translate;
                        }
                    }
                    const RE::NiPoint3 fxDir{std::sin(m_yaw), std::cos(m_yaw), 0.12f};
                    auto* fx = RE::BSTempEffectParticle::Spawn(fxCell, 3.0f, "Magic\\VoiceClearSkiesProject03.nif",
                                                               fxDir, fxPos, sc, 7, nullptr);
                    m_radarFx = RE::NiPointer<RE::BSTempEffectParticle>(fx);
                }
            }

            if (auto* imod = RE::TESForm::LookupByID<RE::TESImageSpaceModifier>(0x0009E586)) {
                RE::ImageSpaceModifierInstanceForm::Trigger(imod, 1.0f, nullptr);
            }

            struct RadarCand {
                float d2;
                RE::ActorHandle h;
            };
            RadarCand cands[48]{};
            int nCands = 0;
            if (auto* pl = RE::ProcessLists::GetSingleton()) {
                for (auto& h : pl->highActorHandles) {
                    auto a = h.get();
                    if (!IsHostileEnemy(a.get(), d, player, nullptr)) continue;
                    const RE::NiPoint3 p = a->GetPosition() + RE::NiPoint3{0.0f, 0.0f, a->GetHeight() * 0.6f};
                    if (!Finite(p)) continue;
                    const RE::NiPoint3 diff = p - origin;
                    const float d2 = diff.x * diff.x + diff.y * diff.y + diff.z * diff.z;
                    if (!(d2 <= maxR2)) continue;
                    if (nCands < 48) {
                        cands[nCands++] = {d2, a->GetHandle()};
                    } else {
                        int worst = 0;
                        for (int i = 1; i < 48; ++i) {
                            if (cands[i].d2 > cands[worst].d2) worst = i;
                        }
                        if (d2 < cands[worst].d2) cands[worst] = {d2, a->GetHandle()};
                    }
                }
            }
            std::sort(cands, cands + nCands, [](const RadarCand& a, const RadarCand& b) { return a.d2 < b.d2; });
            m_radarTargets.clear();
            m_radarTargets.reserve(nCands);
            for (int i = 0; i < nCands; ++i) m_radarTargets.push_back({cands[i].h, std::sqrt(cands[i].d2)});
            m_radarRange = maxR;
            m_radarActive = true;
            m_radarStartTime = m_time;
            spdlog::info("Dragon Sonar: {} nearby enemies queued for wave reveal within {:.0f} units (graphRoar={}, fxScale={:.2f})",
                         nCands, maxR, graphRoar, c.radarFxScale);
        }

        if (!m_radarActive) {
            std::lock_guard l(m_sharedMutex);
            m_shared.nearbyEnemyCount = 0;
            m_shared.nearbyEnemyAlpha = 0.0f;
            return;
        }

        constexpr float kWaveSpan = 1.35f;
        const float fadeStart = std::max(0.1f, c.enemyRadarFadeStart);
        const float fadeEnd = std::max(fadeStart + 0.2f, c.enemyRadarFadeEnd);
        const float elapsed = m_time - m_radarStartTime;
        if (elapsed >= kWaveSpan + fadeEnd) {
            m_radarActive = false;
            m_radarTargets.clear();
            std::lock_guard l(m_sharedMutex);
            m_shared.nearbyEnemyCount = 0;
            m_shared.nearbyEnemyAlpha = 0.0f;
            return;
        }

        Shared::NearbyEnemyHud out[48]{};
        int outCount = 0;
        const float denomR = std::max(500.0f, m_radarRange);
        for (const auto& rt : m_radarTargets) {
            if (outCount >= 48) break;
            const float revealAt = clampf(rt.dist / denomR, 0.0f, 1.0f) * kWaveSpan;
            const float sinceReveal = elapsed - revealAt;
            if (sinceReveal < 0.0f || sinceReveal >= fadeEnd) continue;
            auto a = rt.handle.get();
            if (!a || a.get() == d || a->IsDead() || a->IsDisabled() || !a->Get3D(false)) continue;
            if (lockedPtr && a.get() == lockedPtr.get()) continue;
            const RE::NiPoint3 p = a->GetPosition() + RE::NiPoint3{0.0f, 0.0f, a->GetHeight() * 0.6f};
            if (!Finite(p)) continue;
            const float fadeIn = clampf(sinceReveal / 0.15f, 0.0f, 1.0f);
            const float fadeOut = sinceReveal <= fadeStart ? 1.0f : clampf((fadeEnd - sinceReveal) / (fadeEnd - fadeStart), 0.0f, 1.0f);
            out[outCount].pos = p;
            out[outCount].alpha = fadeIn * fadeOut;
            CopyEnemyName(out[outCount].name, a.get());
            ++outCount;
        }
        std::lock_guard l(m_sharedMutex);
        m_shared.nearbyEnemyCount = outCount;
        m_shared.nearbyEnemyAlpha = 1.0f;
        for (int i = 0; i < outCount; ++i) m_shared.nearbyEnemies[i] = out[i];
        return;
    }

    if (mode == 1 && in.enemyScanPressed) {
        m_enemyToggleOn = !m_enemyToggleOn;
    }
    const bool active = (mode == 1) ? m_enemyToggleOn : in.enemyScanHeld;
    if (!active) {
        std::lock_guard l(m_sharedMutex);
        m_shared.nearbyEnemyCount = 0;
        m_shared.nearbyEnemyAlpha = 0.0f;
        return;
    }

    struct Cand {
        float d2;
        Shared::NearbyEnemyHud item;
    };
    Cand best[48]{};
    int count = 0;

    if (auto* pl = RE::ProcessLists::GetSingleton()) {
        for (auto& h : pl->highActorHandles) {
            auto a = h.get();
            if (!IsHostileEnemy(a.get(), d, player, lockedPtr.get())) continue;

            const RE::NiPoint3 p = a->GetPosition() + RE::NiPoint3{0.0f, 0.0f, a->GetHeight() * 0.6f};
            if (!Finite(p)) continue;
            const RE::NiPoint3 diff = p - origin;
            const float d2 = diff.x * diff.x + diff.y * diff.y + diff.z * diff.z;
            if (!(d2 <= maxR2)) continue;

            Shared::NearbyEnemyHud item{};
            item.pos = p;
            item.alpha = 1.0f;
            CopyEnemyName(item.name, a.get());
            if (count < 48) {
                best[count++] = {d2, item};
            } else {
                int worst = 0;
                for (int i = 1; i < 48; ++i) {
                    if (best[i].d2 > best[worst].d2) worst = i;
                }
                if (d2 < best[worst].d2) best[worst] = {d2, item};
            }
        }
    }

    std::lock_guard l(m_sharedMutex);
    m_shared.nearbyEnemyCount = count;
    m_shared.nearbyEnemyAlpha = 1.0f;
    for (int i = 0; i < count; ++i) {
        m_shared.nearbyEnemies[i] = best[i].item;
    }
}

void Flight::ToggleTargetLock(RE::Actor* d, const Config& c) {
    if (auto cur = m_lockedTarget.get(); cur && !cur->IsDead() && !cur->IsDisabled()) {
        spdlog::info("Target lock OFF (was {})", cur->GetName());
        m_lockedTarget = {};
        return;
    }
    m_lockedTarget = {};
    float bestScore = c.targetLockConeDeg * kDeg;
    RE::Actor* bestActor = nullptr;
    auto* player = RE::PlayerCharacter::GetSingleton();
    if (auto* pl = RE::ProcessLists::GetSingleton()) {
        for (auto& h : pl->highActorHandles) {
            auto a = h.get();
            if (!a || a.get() == d || a->IsPlayerRef() || a->IsDead() || a->IsDisabled() || !a->Get3D(false)) continue;
            const RE::NiPoint3 p = a->GetPosition() + RE::NiPoint3{0, 0, a->GetHeight() * 0.6f};
            const RE::NiPoint3 to = p - m_camPos;
            const float dist = to.Length();
            if (dist < 150.0f || dist > c.targetLockMaxDist) continue;
            const float ang = std::acos(clampf(to.Dot(m_camFwd) / dist, -1.0f, 1.0f));
            if (ang > c.targetLockConeDeg * kDeg) continue;

            const bool hostile = player && a->IsHostileToActor(player);
            const float score = hostile ? ang * 0.75f : ang;
            if (score < bestScore) {
                bestScore = score;
                bestActor = a.get();
            }
        }
    }
    if (bestActor) {
        m_lockedTarget = bestActor->GetHandle();
        spdlog::info("Target lock ON: {} ({:08X})", bestActor->GetName(), bestActor->GetFormID());
    } else {
        spdlog::debug("Target lock: no actor within {:.0f} deg / {:.0f} units", c.targetLockConeDeg, c.targetLockMaxDist);
    }
}

void Flight::UpdateAim(RE::Actor* d, const Config& c) {
    if (auto locked = m_lockedTarget.get()) {
        const RE::NiPoint3 lp = locked->GetPosition() + RE::NiPoint3{0, 0, locked->GetHeight() * 0.6f};
        const float dist = (lp - d->GetPosition()).Length();
        if (locked->IsDead() || locked->IsDisabled() || !locked->Get3D(false) || dist > c.targetLockMaxDist * 1.25f) {
            spdlog::info("Target lock cleared (target lost/dead/out of range)");
            m_lockedTarget = {};
        } else {
            m_aimTarget = m_lockedTarget;
            m_aimPoint = lp;
            m_aimValid = true;
            return;
        }
    } else {
        m_lockedTarget = {};
    }

    if (m_freeLookActive && Finite(m_freeLookAimDir) && m_freeLookAimDir.Length() > 0.1f) {
        const float dragonYaw = d->GetAngleZ();
        const RE::NiPoint3 dragonFwdH{std::sin(dragonYaw), std::cos(dragonYaw), 0.0f};
        const RE::NiPoint3 approxMouth = d->GetPosition() + dragonFwdH * 450.0f + RE::NiPoint3{0.0f, 0.0f, 180.0f};
        m_aimTarget = {};
        m_aimPoint = approxMouth + m_freeLookAimDir * std::max(c.aimMinDist, 5000.0f);
        m_aimValid = true;
        return;
    }

    m_aimTarget = {};
    float best = c.aimAssistDeg * kDeg;
    RE::Actor* bestActor = nullptr;
    const float dragonYaw = d->GetAngleZ();
    const RE::NiPoint3 dragonFwdH{std::sin(dragonYaw), std::cos(dragonYaw), 0.0f};
    const RE::NiPoint3 approxMouth = d->GetPosition() + dragonFwdH * 450.0f + RE::NiPoint3{0.0f, 0.0f, 180.0f};
    if (auto* pl = RE::ProcessLists::GetSingleton(); pl && best > 0.0f) {
        for (auto& h : pl->highActorHandles) {
            auto a = h.get();
            if (!a || a.get() == d || a->IsPlayerRef() || a->IsDead()) continue;
            const RE::NiPoint3 p = a->GetPosition() + RE::NiPoint3{0, 0, a->GetHeight() * 0.6f};
            const RE::NiPoint3 to = p - m_camPos;
            const float dist = to.Length();
            if (dist < 300.0f || dist > c.aimMaxDist) continue;

            const RE::NiPoint3 fromMouth = p - approxMouth;
            const float mouthHoriz = std::hypot(fromMouth.x, fromMouth.y);
            if (mouthHoriz < 350.0f || (fromMouth.x * m_camFwd.x + fromMouth.y * m_camFwd.y) < 250.0f) continue;
            if (fromMouth.z > mouthHoriz * 1.4f) continue;
            const float ang = std::acos(clampf(to.Dot(m_camFwd) / dist, -1.0f, 1.0f));
            if (ang < best) {
                best = ang;
                bestActor = a.get();
            }
        }
    }
    if (bestActor) {
        m_aimTarget = bestActor->GetHandle();
        m_aimPoint = bestActor->GetPosition() + RE::NiPoint3{0, 0, bestActor->GetHeight() * 0.6f};
        m_aimValid = true;
        return;
    }

    const float toDragon = (d->GetPosition() - m_camPos).Length();
    const float skip = toDragon + 700.0f;
    const float reach = std::max(c.aimMaxDist, skip + 100.0f);
    const RE::NiPoint3 from = m_camPos + m_camFwd * skip;
    const RE::NiPoint3 to = m_camPos + m_camFwd * reach;
    float along = reach;
    if (auto hit = RayFraction(d, from, to)) along = skip + (reach - skip) * *hit;

    along = std::max(along, std::min(reach, toDragon + std::max(0.0f, c.aimMinDist)));
    m_aimPoint = m_camPos + m_camFwd * along;
    if (m_mode == Mode::kLanded) {
        const float yaw = d->GetAngleZ();
        const RE::NiPoint3 mouth = d->GetPosition() + RE::NiPoint3{std::sin(yaw) * 450.0f, std::cos(yaw) * 450.0f, 200.0f};
        const float h = std::max(200.0f, std::hypot(m_aimPoint.x - mouth.x, m_aimPoint.y - mouth.y));
        const float lowest = mouth.z - std::tan(clampf(c.groundAimMaxDownDeg, 0.0f, 80.0f) * kDeg) * h;
        if (m_aimPoint.z < lowest) m_aimPoint.z = lowest;
    }
    m_aimValid = true;
}

void Flight::ResolveShouts(RE::Actor* d, const Config& c) {
    m_ballShout = m_breathShout = nullptr;
    std::vector<RE::TESShout*> shouts;
    auto collect = [&](RE::TESSpellList::SpellData* sd) {
        if (!sd || !sd->shouts) return;
        for (std::uint32_t i = 0; i < sd->numShouts; ++i)
            if (sd->shouts[i]) shouts.push_back(sd->shouts[i]);
    };
    if (auto* npc = d->GetActorBase()) collect(npc->GetSpellList());
    if (auto* race = d->GetRace()) collect(race->actorEffects);

    for (auto* sh : shouts) {
        const int w = std::clamp(c.shoutWordIndex, 0, 2);
        auto* spell = sh->variations[w].spell ? sh->variations[w].spell : sh->variations[0].spell;
        if (!spell) continue;
        const std::string name = sh->GetName();
        auto* eff = spell->GetCostliestEffectItem();
        auto* proj = eff && eff->baseEffect ? eff->baseEffect->data.projectileBase : nullptr;
        const auto ptype = proj ? proj->data.types.get() : RE::BGSProjectileData::Type::kMissile;
        const bool conc = spell->GetCastingType() == RE::MagicSystem::CastingType::kConcentration;
        const bool flame = proj && ptype == RE::BGSProjectileData::Type::kFlamethrower;
        const bool missile = proj && (ptype == RE::BGSProjectileData::Type::kMissile || ptype == RE::BGSProjectileData::Type::kGrenade);
        const bool namedBreath = name.find("Breath") != std::string::npos || name.find("Drain") != std::string::npos;
        const bool namedBall = name.find("Ball") != std::string::npos || name.find("Storm") != std::string::npos;
        spdlog::info("  shout '{}' {:08X}: spell '{}' concentration={} projectile type={}", name, sh->GetFormID(),
                     spell->GetName(), conc, proj ? static_cast<int>(ptype) : -1);
        if (!m_breathShout && (namedBreath || conc || flame)) m_breathShout = sh;
        else if (!m_ballShout && (namedBall || (missile && !conc))) m_ballShout = sh;
    }
    spdlog::info("Fireball shout: {}  breath shout: {}", m_ballShout ? m_ballShout->GetName() : "none",
                 m_breathShout ? m_breathShout->GetName() : "none");

    struct Tint {
        std::uint32_t bar, flash;
    };
    constexpr Tint kFrost{0x9BC7DE, 0xDCF0FA}, kFire{0xDEB593, 0xFAEBDC}, kShock{0xB79BDE, 0xEADCFA}, kDrain{0x9BDEB1, 0xDCFAE6};
    Tint tint = kFrost;
    std::string elemText;
    if (m_breathShout && m_breathShout->GetName()) elemText += m_breathShout->GetName();
    if (m_ballShout && m_ballShout->GetName()) {
        elemText += " ";
        elemText += m_ballShout->GetName();
    }
    if (d->GetName()) {
        elemText += " ";
        elemText += d->GetName();
    }
    auto has = [&](std::initializer_list<const char*> words) {
        for (const char* w : words)
            if (ContainsICase(elemText.c_str(), w)) return true;
        return false;
    };
    if (has({"fire", "flame", "sun", "scorch"})) {
        tint = kFire;
    } else if (has({"frost", "ice", "cold", "snow"})) {
        tint = kFrost;
    } else if (has({"shock", "storm", "lightning", "spark"})) {
        tint = kShock;
    } else if (has({"drain", "poison", "venom", "blood", "soul"})) {
        tint = kDrain;
    } else if (m_breathShout) {
        const int w = std::clamp(c.shoutWordIndex, 0, 2);
        auto* spell = m_breathShout->variations[w].spell ? m_breathShout->variations[w].spell : m_breathShout->variations[0].spell;
        auto* eff = spell ? spell->GetCostliestEffectItem() : nullptr;
        const auto res = (eff && eff->baseEffect) ? eff->baseEffect->data.resistVariable : RE::ActorValue::kNone;
        if (res == RE::ActorValue::kResistFire) tint = kFire;
        else if (res == RE::ActorValue::kResistFrost) tint = kFrost;
        else if (res == RE::ActorValue::kResistShock) tint = kShock;
        else if (res == RE::ActorValue::kPoisonResist || res == RE::ActorValue::kResistMagic) tint = kDrain;
    }
    m_manaBarColor = tint.bar;
    m_manaFlashColor = tint.flash;
    spdlog::info("Dragon Mana bar color: #{:06X} (flash #{:06X})", m_manaBarColor, m_manaFlashColor);
}

void Flight::UpdateMana(float dt, const Config& c) {
    const float maxMana = std::max(1.0f, c.dragonManaMax);
    if (!c.useDragonMana) {
        m_mana = maxMana;
        m_manaDepletedLock = false;
        return;
    }
    m_mana = clampf(m_mana, 0.0f, maxMana);
    if (m_time >= m_lastManaSpend + std::max(0.0f, c.dragonManaRegenDelay)) {
        m_mana = std::min(maxMana, m_mana + std::max(0.0f, c.dragonManaRegenPerSec) * dt);
    }
    if (m_manaDepletedLock && m_mana >= maxMana * 0.12f) {
        m_manaDepletedLock = false;
    }
}

void Flight::NoteOutOfMana(RE::Actor* d, const Config& c) {
    m_manaFlashPending = true;
    if (!c.useDragonMana || c.outOfManaVolume <= 0.0f) return;
    const double now = FxClock();
    if (now < m_nextOutOfManaSoundAt) return;
    m_nextOutOfManaSoundAt = now + 2.2;
    const float vol = clampf(c.outOfManaVolume, 0.0f, 4.0f);
    if (auto* sfx = RE::TESForm::LookupByID<RE::BGSSoundDescriptorForm>(0x0003F248)) {
        PlayOnCamera(sfx, vol);
        spdlog::debug("Out of Dragon Mana: played dragon hurt sound (volume {:.2f})", vol);
    } else if (d) {
        PlayCreatureDeathSound(d, vol, true);
    }
}

bool Flight::SpendMana(float amount, const Config& c) {
    if (!c.useDragonMana || amount <= 0.0f) return true;
    if (m_mana < amount) {
        NoteOutOfMana(m_dragon.get().get(), c);
        return false;
    }
    m_mana = std::max(0.0f, m_mana - amount);
    m_lastManaSpend = m_time;
    return true;
}

void Flight::TriggerMeleeAttack(RE::Actor* d, const Config& c, bool a_bite, bool a_cancel) {
    m_nextMelee = m_time + clampf(c.meleeCooldown, 0.15f, 5.0f);
    m_attackFocusUntil = m_time + 1.0f;

    const float camYaw = std::atan2(m_camFwd.x, m_camFwd.y);
    const float relDeg = wrapPi(camYaw - d->GetAngleZ()) / kDeg;
    const char* ev = "attackStartBite";
    if (!a_bite) {
        if (m_meleeDirHint == 2 || std::fabs(relDeg) >= 135.0f) {
            ev = "attackStartTail";
        } else if (m_meleeDirHint == -1 || (m_meleeDirHint == 0 && relDeg <= -45.0f)) {
            ev = "attackStartWingLeft";
        } else if (m_meleeDirHint == 1 || (m_meleeDirHint == 0 && relDeg >= 45.0f)) {
            ev = "attackStartWingRight";
        } else {
            ev = (m_meleeCycle++ % 2 == 0) ? "attackStartBiteLeft" : "attackStartBiteRight";
        }
    }
    spdlog::info("Landed {}: {} (relYaw {:.0f} deg{}{})", a_bite ? "bite (click)" : "melee (hold)", ev, relDeg,
                 a_bite ? "" : (m_meleeDirHint == 2 ? ", Back held" : (m_meleeDirHint == -1 ? ", Left held" : (m_meleeDirHint == 1 ? ", Right held" : ""))),
                 a_cancel ? ", cutting the running attack short" : "");
    AttackFeedback(c);

    m_groundSpeed = 0.0f;
    m_meleePauseWalkUntil = m_time + 0.55f;
    m_pendingMelee = ev;
    m_pendingMeleeUntil = m_time + 1.0f;
    m_pendingCancel = a_cancel;
    m_pendingIsBite = a_bite;
    m_nextMeleeRetry = m_time + 0.03f;
    SendMelee(d, true);
}

void Flight::SendMelee(RE::Actor* d, bool a_first) {
    const char* ev = m_pendingMelee;
    if (!ev) return;
    auto h = d->GetHandle();
    const bool allowEquipKick = a_first && (m_time - m_lastEquipKick) > 1.5f;
    SKSE::GetTaskInterface()->AddTask([this, h, ev, a_first, allowEquipKick]() {
        if (m_pendingMelee != ev) return;
        auto a = h.get();
        if (!a) return;
        a->SetGraphVariableFloat("Speed", 0.0f);
        a->SetGraphVariableBool("bEquipOK", true);
        a->SetGraphVariableInt("iCombat", 1);
        a->SetGraphVariableBool("IsIdle", false);
        a->SetGraphVariableBool("IsAttackReady", true);
        const bool running = m_meleeActive.load();
        bool ok = SendEvent(a.get(), ev);
        if (!ok && running && m_pendingCancel) {
            const bool cut = SendEvent(a.get(), "endGroundAttack");
            ok = SendEvent(a.get(), ev);
            if (a_first) spdlog::debug("Landed melee: cut the running attack (endGroundAttack={}) -> '{}' {}", cut, ev, ok);
        }
        const char* took = ev;
        if (!ok && !running && std::strcmp(ev, "attackStartBite") != 0) {
            ok = SendEvent(a.get(), "attackStartBite");
            took = "attackStartBite";
        }
        if (ok) {
            m_meleeKind = _strnicmp(took, "attackStartBite", 15) == 0 ? 1 : (_strnicmp(took, "attackStartWing", 15) == 0 ? 2 : 0);
            const std::uint64_t now = ::GetTickCount64();
            if (a_first) spdlog::debug("Landed melee '{}' taken at the first try", ev);
            else spdlog::debug("Landed melee '{}' taken {:.0f} ms after the trigger", ev, (m_time - (m_pendingMeleeUntil - 1.0f)) * 1000.0f);
            m_pendingMelee = nullptr;
            m_meleeIsBite = m_pendingIsBite;
            m_meleeHits = 0;
            m_meleeStartTick = now;
            m_meleeHitTick = 0;
            m_meleeActive = true;
        } else if (allowEquipKick && !running) {
            m_lastEquipKick = m_time;
            const bool s1 = SendEvent(a.get(), "to_Ground_Default");
            const bool s2 = SendEvent(a.get(), "equip");
            spdlog::info("Landed melee state kick: to_Ground_Default={} equip={}", s1, s2);
        }
    });
}

namespace {
const char* GrabRefusal(RE::Actor* t, RE::Actor* dragon, RE::PlayerCharacter* pl, const RE::BGSKeyword* npcKw, bool anyNpc) {
    if (!t || t == dragon || t == pl) return "self";
    if (t->IsDead() || t->IsDisabled() || !t->Is3DLoaded() || !t->Get3D(false)) return "dead / disabled / not loaded";
    auto* cell = t->GetParentCell();
    if (!cell || !cell->IsAttached()) return "cell not attached";
    if (!npcKw || !t->HasKeyword(npcKw)) return "not an NPC";
    if (t->IsChild()) return "a child";
    if (t->IsEssential() || t->IsProtected()) return "essential / protected";
    if (auto* base = t->GetActorBase(); !base || base->IsEssential() || base->IsProtected()) return "essential / protected (base)";
    if (t->IsPlayerTeammate() || t->IsCommandedActor()) return "a follower / summon";
    if (t->IsGhost()) return "a ghost";
    if (t->IsInKillMove()) return "already in a kill move";
    if (t->IsOnMount()) return "mounted";
    if (t->IsInRagdollState()) return "ragdolled";
    auto* st = t->AsActorState();
    if (st->IsBleedingOut()) return "bleeding out";
    if (st->GetSitSleepState() != RE::SIT_SLEEP_STATE::kNormal) return "sitting / in furniture";
    if (st->IsFlying()) return "flying";
    if (!anyNpc) {
        bool enemy = t->IsHostileToActor(pl);
        if (!enemy && t->IsInCombat()) {
            auto tgt = t->GetActorRuntimeData().currentCombatTarget.get();
            enemy = tgt && (tgt.get() == pl || tgt.get() == dragon);
        }
        if (!enemy) return "not hostile (grabAnyNpc off)";
    }
    return nullptr;
}
}

RE::Actor* Flight::FindGrabVictim(RE::Actor* d, const Config& c, std::string& a_whyNot) {
    auto* pl = RE::PlayerCharacter::GetSingleton();
    auto* lists = RE::ProcessLists::GetSingleton();
    if (!pl || !lists || !d) {
        a_whyNot = "no process lists";
        return nullptr;
    }
    static const RE::BGSKeyword* npcKw = RE::TESForm::LookupByID<RE::BGSKeyword>(kActorTypeNPC);

    const RE::NiPoint3 origin = d->GetPosition();
    RE::NiPoint3 head = origin;
    if (auto* root = d->Get3D(false))
        if (auto* h = root->GetObjectByName(RE::BSFixedString("NPC Head"))) head = h->world.translate;
    const float yaw = d->GetAngleZ();
    const RE::NiPoint3 fwd{std::sin(yaw), std::cos(yaw), 0.0f};
    const float maxCos = std::cos(clampf(c.grabMaxAngleDeg, 10.0f, 90.0f) * kDeg);
    RE::Actor* best = nullptr;
    float bestDist = 1e30f;
    std::string nearest;
    float nearestDist = 1e30f;
    int seen = 0;
    for (auto& h : lists->highActorHandles) {
        auto ap = h.get();
        RE::Actor* t = ap.get();
        if (!t || t == d) continue;
        const RE::NiPoint3 tp = t->GetPosition();
        RE::NiPoint3 toT = tp - head;
        toT.z = 0.0f;
        const float dist = toT.Length();
        if (dist > c.grabReach + 600.0f) continue;
        ++seen;
        const char* why = GrabRefusal(t, d, pl, npcKw, c.grabAnyNpc);
        if (!why) {
            RE::NiPoint3 fromBody = tp - origin;
            fromBody.z = 0.0f;
            const float fl = fromBody.Length();
            if (dist > c.grabReach) why = "out of reach";
            else if (fl < 1.0f || (fromBody.x * fwd.x + fromBody.y * fwd.y) / fl < maxCos) why = "not in front of the jaws";
            else if (std::fabs(tp.z - origin.z) > 300.0f) why = "too far above or below";
        }
        if (!why) {
            if (dist < bestDist) {
                bestDist = dist;
                best = t;
            }
        } else if (dist < nearestDist) {
            nearestDist = dist;
            nearest = std::format("{} ({:08X}) {:.0f} away: {}", t->GetName() ? t->GetName() : "?", t->GetFormID(), dist, why);
        }
    }
    if (!best) a_whyNot = seen ? std::format("{} actor(s) near; nearest refused: {}", seen, nearest) : "no actor near";
    return best;
}

bool Flight::TryGrab(RE::Actor* d, const Config& c) {
    if (m_grabActive.load() || !d) return false;
    if (m_time < m_nextGrab) {
        RE::SendHUDMessage::ShowHUDMessage("The dragon is not ready to grab again");
        return false;
    }
    auto* pl = RE::PlayerCharacter::GetSingleton();
    const char* busy = nullptr;
    if (!m_enabled.load() || m_mode != Mode::kLanded || d->AsActorState()->GetFlyState() != RE::FLY_STATE::kNone)
        busy = "not standing on the ground";
    else if (m_time - m_modeSince < 1.0f) busy = "still settling";
    else if (!pl || pl->AsActorState()->GetSitSleepState() != RE::SIT_SLEEP_STATE::kIsSitting) busy = "the rider is not seated yet";
    else if (m_dismountPending.load() || m_landedDismounting) busy = "getting off";
    else if (d->IsInKillMove()) busy = "already in a kill move";
    else if (!d->Get3D(false) || !d->GetActorRuntimeData().currentProcess) busy = "no 3D / process";
    if (busy) {
        spdlog::info("Grab: refused ({})", busy);
        return false;
    }
    std::string why;
    RE::Actor* v = FindGrabVictim(d, c, why);
    if (!v) {
        spdlog::info("Grab: nothing to grab - {}", why);
        RE::SendHUDMessage::ShowHUDMessage(c.grabAnyNpc ? "Nothing to grab in reach" : "No enemy to grab in reach");
        return false;
    }
    auto* idle = RE::TESForm::LookupByID<RE::TESIdleForm>(kGrabIdle);
    const char* ev = idle ? idle->animEventName.c_str() : nullptr;
    if (!ev || _stricmp(ev, kGrabEvent) != 0) {
        spdlog::error("Grab: idle {:08X} missing or changed by another mod (event '{}') - no grab", kGrabIdle, ev ? ev : "none");
        return false;
    }
    m_nextGrab = m_time + clampf(c.grabCooldown, 1.0f, 30.0f);
    m_grabActive = true;
    m_grabPhase = 1;
    m_grabSeenRunning = false;
    m_grabStartAt = m_time;
    m_grabTakenAt = 0.0f;
    m_grabVictim = v->GetHandle();
    m_groundEngaged = false;
    m_groundSpeed = 0.0f;
    m_pendingMelee = nullptr;

    const bool cut = m_meleeActive.load();
    m_grabAskAt = m_time + (cut ? 0.12f : 0.0f);
    if (cut) {
        SKSE::GetTaskInterface()->AddTask([dh = d->GetHandle()]() {
            if (auto a = dh.get()) SendEvent(a.get(), "endGroundAttack");
        });
    }
    spdlog::info("Grab: {} ({:08X}) at {:.0f} from the dragon{} - asking for {}", v->GetName() ? v->GetName() : "?", v->GetFormID(),
                 (v->GetPosition() - d->GetPosition()).Length(), cut ? ", ending the bite first" : "", kGrabEvent);
    return true;
}

void Flight::ClearGrab(const char* a_why) {
    if (!m_grabActive.load() && m_grabPhase == 0) return;
    spdlog::info("Grab: called off ({}) in phase {}", a_why, m_grabPhase);
    m_grabActive = false;
    m_grabPhase = 0;
    m_grabEventUntilTick = 0;
    m_grabVictim = {};
}

void Flight::GrabTick(RE::Actor* d) {
    if (!m_grabActive.load()) return;

    if (m_grabPhase == 1 && m_time - m_grabStartAt > 0.5f) {
        ClearGrab("too late to ask for the idle");
        return;
    }
    if (m_grabPhase == 1 && m_time >= m_grabAskAt) {
        m_grabPhase = 2;
        m_grabEventUntilTick = ::GetTickCount64() + 1500;
        auto* idle = RE::TESForm::LookupByID<RE::TESIdleForm>(kGrabIdle);
        SKSE::GetTaskInterface()->AddTask([this, dh = d ? d->GetHandle() : RE::ActorHandle{}, vh = m_grabVictim, idle]() {
            auto a = dh.get();
            auto t = vh.get();
            auto* pl = RE::PlayerCharacter::GetSingleton();
            static const RE::BGSKeyword* npcKw = RE::TESForm::LookupByID<RE::BGSKeyword>(kActorTypeNPC);

            const char* why = nullptr;
            if (!m_grabActive.load() || m_grabPhase != 2) why = "the grab was called off";
            else if (!a || a->GetFormID() != m_dragonID || !m_enabled.load() || m_mode != Mode::kLanded) why = "no longer riding on the ground";
            else if (!t) why = "victim gone";
            else if (!idle) why = "no idle";
            else why = GrabRefusal(t.get(), a.get(), pl, npcKw, true);
            if (!why) {
                RE::NiPoint3 head = a->GetPosition();
                if (auto* root = a->Get3D(false))
                    if (auto* h = root->GetObjectByName(RE::BSFixedString("NPC Head"))) head = h->world.translate;
                RE::NiPoint3 to = t->GetPosition() - head;
                const float dz = std::fabs(t->GetPosition().z - a->GetPosition().z);
                to.z = 0.0f;
                if (to.Length() > Cfg().grabReach + 150.0f || dz > 300.0f) why = "the victim moved out of reach";
            }
            if (!why && a->IsInKillMove()) why = "dragon already in a kill move";
            auto* proc = (!why && a) ? a->GetActorRuntimeData().currentProcess : nullptr;
            if (!why && !proc) why = "dragon has no process";
            bool ok = false;
            if (!why) {
                bool syncedBefore = false;
                a->GetGraphVariableBool("bIsSynced", syncedBefore);
                m_grabSyncedBefore = syncedBefore;
                a->SetGraphVariableFloat("Speed", 0.0f);
                ++t_ownEvent;
                ok = proc->PlayIdle(a.get(), idle, t.get());
                --t_ownEvent;
            }
            spdlog::info("Grab: {}", why ? std::format("dropped before the idle ({})", why) : (ok ? "the game took the kill move" : "the game REFUSED the kill move"));
            if (!why && !ok && a) {
                auto* r3 = a->Get3D(false);
                spdlog::info("Grab refused: dragon angles x {:.0f} y {:.0f} z {:.0f} deg, root up z {:.2f}, victim {:.0f} away", a->data.angle.x / kDeg,
                             a->data.angle.y / kDeg, a->data.angle.z / kDeg, r3 ? r3->world.rotate.entry[2][2] : -9.0f,
                             t ? (t->GetPosition() - a->GetPosition()).Length() : -1.0f);
            }
            if (ok) {
                m_grabPhase = 3;
                m_grabTakenAt = m_time;
            } else if (m_grabActive.load()) {
                m_grabActive = false;
                m_grabPhase = 0;
                m_grabEventUntilTick = 0;
                m_grabVictim = {};
                m_nextGrab = m_time + 1.0f;
                if (!why) RE::SendHUDMessage::ShowHUDMessage("The dragon could not grab that one");
            }
        });
        return;
    }
    auto v = m_grabVictim.get();

    constexpr float kMinHold = 6.0f;
    bool synced = false;
    if (d) d->GetGraphVariableBool("bIsSynced", synced);
    const bool running = (d && d->IsInKillMove()) || (v && v->IsInKillMove()) || (synced && !m_grabSyncedBefore);
    if (running && m_grabPhase == 3) m_grabSeenRunning = true;
    const float age = m_time - m_grabStartAt;
    const float sinceTaken = m_grabPhase == 3 ? m_time - m_grabTakenAt : 0.0f;
    const char* end = nullptr;
    if (m_mode != Mode::kLanded) end = "no longer landed";
    else if (age > 15.0f) end = "timed out";
    else if (m_grabPhase == 3 && m_grabSeenRunning && !running && sinceTaken > 0.5f) end = "the kill move ended";
    else if (m_grabPhase == 3 && !m_grabSeenRunning && sinceTaken > kMinHold) end = "the kill move's time is up (never seen running)";
    else if (m_grabPhase == 2 && age > 3.0f) end = "the game never answered";
    if (!end) return;
    spdlog::info("Grab: over after {:.1f} s ({}); victim {}", age, end, !v ? "gone" : (v->IsDead() ? "dead" : "ALIVE"));
    m_grabActive = false;
    m_grabPhase = 0;
    m_grabEventUntilTick = 0;
    m_grabVictim = {};
}

void Flight::KeepUpright(RE::Actor* d) {
    if (!d || m_grabActive.load() || d->IsInKillMove()) return;
    auto* root = d->Get3D(false);
    if (!root || !MFinite(root->world)) return;
    const float upZ = root->world.rotate.entry[2][2];
    const float ax = d->data.angle.x, ay = d->data.angle.y, az = d->data.angle.z;
    const bool anglesOff = (std::isfinite(ax) && std::fabs(wrapPi(ax)) > 1.05f) || (std::isfinite(ay) && std::fabs(wrapPi(ay)) > 1.05f);
    static std::uint64_t s_nextLog = 0;
    const std::uint64_t now = ::GetTickCount64();
    if (upZ >= 0.5f && !anglesOff) {
        static RE::NiAVObject* s_comRoot = nullptr;
        static auto& s_com = *new RE::NiPointer<RE::NiAVObject>();
        if (root != s_comRoot) {
            s_comRoot = root;
            s_com = RE::NiPointer<RE::NiAVObject>(root->GetObjectByName(RE::BSFixedString("NPC COM [COM ]")));
            if (!s_com) s_com = RE::NiPointer<RE::NiAVObject>(root->GetObjectByName(RE::BSFixedString("NPC Root [Root]")));
        }
        if (auto* com = s_com.get(); com && com->parent && MFinite(com->world) && now >= s_nextLog) {
            static RE::NiMatrix3 s_rest{};
            static RE::NiAVObject* s_restCom = nullptr;
            const RE::NiMatrix3 rel = MMul(MT(root->world.rotate), com->world.rotate);
            if (s_restCom != com) {
                s_restCom = com;
                s_rest = rel;
            } else {
                float tr = 0.0f;
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j) tr += s_rest.entry[i][j] * rel.entry[i][j];
                const float deg = std::acos(clampf((tr - 1.0f) * 0.5f, -1.0f, 1.0f)) / kDeg;
                if (deg > 120.0f) {
                    s_nextLog = now + 3000;
                    bool synced = false;
                    d->GetGraphVariableBool("bIsSynced", synced);
                    spdlog::warn("Dragon's skeleton is turned {:.0f} deg from its usual pose on an upright root (bIsSynced {}, fly state {}) - "
                                 "an animation stuck in a pose? Not changed", deg, synced, static_cast<int>(d->AsActorState()->GetFlyState()));
                }
            }
        }
        return;
    }
    if (now >= s_nextLog) {
        s_nextLog = now + 2000;
        bool synced = false;
        d->GetGraphVariableBool("bIsSynced", synced);
        spdlog::warn("Dragon tipped over on the ground: root {:.0f} deg off upright, angles x {:.0f} y {:.0f} z {:.0f} deg, bIsSynced {}, fly state {} - stood up again",
                     std::acos(clampf(upZ, -1.0f, 1.0f)) / kDeg, ax / kDeg, ay / kDeg, az / kDeg, synced, static_cast<int>(d->AsActorState()->GetFlyState()));
    }
    d->data.angle.x = 0.0f;
    d->data.angle.y = 0.0f;
    const float yaw = std::isfinite(az) ? az : m_yaw;
    const float s = std::sin(yaw), cy = std::cos(yaw);
    RE::NiMatrix3 m{};
    m.entry[0][0] = cy;
    m.entry[1][0] = -s;
    m.entry[0][1] = s;
    m.entry[1][1] = cy;
    m.entry[2][2] = 1.0f;
    if (auto* par = root->parent; par && MFinite(par->world)) root->local.rotate = MMul(MT(par->world.rotate), m);
    else root->local.rotate = m;
    RE::NiUpdateData ud{};
    root->Update(ud);
}

void Flight::OnGraphEventOut(const char* a_tag) {
    if (!a_tag || !m_meleeActive.load()) return;
    if (_stricmp(a_tag, "HitFrame") == 0) {
        ++m_meleeHits;
        m_meleeHitTick = ::GetTickCount64();
    } else if (_stricmp(a_tag, "attackStop") == 0 || _stricmp(a_tag, "endGroundAttack") == 0) {
        if (::GetTickCount64() - m_meleeStartTick.load() > 300) m_meleeActive = false;
    }
}

float Flight::MeleeReachExtra() const {
    if (!m_meleeActive.load() || !m_enabled || m_dragonID == 0) return 1.0f;
    const int k = m_meleeKind.load();
    if (k == 1) return clampf(Cfg().biteReachMult, 0.5f, 3.0f);
    if (k == 2) return clampf(Cfg().wingReachMult, 0.5f, 3.0f);
    return 1.0f;
}

float Flight::AnimRate() const {
    if (m_landPhase.load() == 2 && m_enabled) return clampf(m_landRate.load(), 1.0f, 2.0f);
    if (m_mode == Mode::kFlying && m_enabled) return clampf(m_climbRate.load(), 1.0f, 2.2f);
    if (!m_meleeActive.load() || m_mode != Mode::kLanded || !m_enabled) return 1.0f;
    return clampf(Cfg().meleeAnimSpeed, 1.0f, 1.15f);
}

void Flight::Attacks(RE::Actor* d, float dt, const InputSnapshot& in, const Config& c, bool landed) {
    if (const int r = m_castResult.exchange(-1); r >= 0) {
        const int kind = m_lastCastKind;
        if (r == 1) {
            if (kind == 2) {
                AttackFeedback(c);
                m_breathing = true;
                m_breathEnd = m_time + 3.0f;
            }
        } else if (m_pendingTries < 10) {
            spdlog::debug("Cast refused - retrying");
            m_pending = kind;
            m_castNotBefore = m_time + 0.05f;
        } else {
            spdlog::info("Cast refused too many times - shot dropped");
        }
    }

    if (landed != m_attackLanded) {
        m_attackLanded = landed;
        m_primaryDown = m_primaryBreathActive = m_downBreathActive = false;
        m_primaryManaRejected = m_downBreathManaRejected = false;
        m_meleeWantedUntil = 0.0f;
        m_meleeWant = 0;
        m_secDown = m_secHold = m_secSwitch = false;
        m_meleeActive = false;
    }

    const bool radarRoaring = (m_time < m_radarRoarUntil.load());
    if (radarRoaring) {
        m_primaryDown = m_primaryBreathActive = m_downBreathActive = false;
        m_ballQueued = false;
        m_pending = 0;
        m_secDown = m_secHold = m_secSwitch = false;
        m_meleeWant = 0;
        m_meleeWantedUntil = 0.0f;
    }
    bool thPressed = !radarRoaring && in.fireballPressed;
    const bool thHeld = !radarRoaring && in.fireballHeld;
    const bool thReleased = in.fireballReleased;
    bool secPressed = !radarRoaring && in.breathPressed;

    if (landed) {
        if (m_grabActive) {
            thPressed = secPressed = false;
        } else if (c.grabEnable && !radarRoaring) {
            if (thPressed) m_lastPrimaryPressAt = m_time;
            if (secPressed) m_lastSecPressAt = m_time;

            const float window = std::min(clampf(c.grabChordSec, 0.05f, 0.6f),
                                          std::min(clampf(c.meleeHoldSec, 0.08f, 0.6f), clampf(c.primaryBreathHoldSec, 0.08f, 0.8f)) - 0.02f);
            const bool both = (thPressed || thHeld) && (secPressed || in.breathHeld);
            if ((thPressed || secPressed) && both && std::fabs(m_lastPrimaryPressAt - m_lastSecPressAt) <= window) {
                m_lastPrimaryPressAt = m_lastSecPressAt = -100.0f;

                if (TryGrab(d, c)) {
                    m_primaryDown = m_primaryBreathActive = false;
                    m_ballQueued = false;
                    m_secDown = m_secHold = m_secSwitch = false;
                    m_meleeWant = 0;
                    m_meleeWantedUntil = 0.0f;
                    m_pendingMelee = nullptr;
                    thPressed = secPressed = false;
                }
            }
        }
    }

    const float holdThresh = clampf(c.primaryBreathHoldSec, 0.08f, 0.80f);
    if (thPressed) {
        m_primaryDown = true;
        m_primaryDownAt = m_time;
        m_primaryBreathActive = false;
        m_primaryManaRejected = false;
    }
    if (m_primaryDown && thHeld && !m_primaryBreathActive && (m_time - m_primaryDownAt) >= holdThresh) {
        if (!m_breathShout) {
            RE::SendHUDMessage::ShowHUDMessage("This dragon has no breath-type shout");
            m_primaryDown = false;
        } else if (!c.useDragonMana || (!m_manaDepletedLock && m_mana > 1.0f)) {
            m_primaryBreathActive = true;
            m_breathHoldTick = ::GetTickCount64();
            m_breathPulses = 0;
            m_nextBreathPulse = 0.0f;
            AttackFeedback(c);
        } else {
            m_primaryDown = false;
            if (!m_primaryManaRejected) {
                m_primaryManaRejected = true;
                NoteOutOfMana(d, c);
            }
        }
    }
    if (m_primaryDown && (!thHeld || thReleased)) {
        const bool wasTap = !m_primaryBreathActive;
        m_primaryDown = false;
        m_primaryBreathActive = false;
        if (wasTap) {
            if (!m_ballShout) {
                RE::SendHUDMessage::ShowHUDMessage("This dragon has no fireball-type shout");
            } else if (c.fireballInstant) {
                m_ballQueued = true;
            } else if (m_pending == 0 && !m_breathing && m_time >= m_nextBall) {
                if (SpendMana(c.fireballManaCost, c)) {
                    m_pending = 1;
                    m_pendingSince = m_time;
                    m_pendingTries = 0;
                }
            }
        }
    }

    if (m_ballQueued && c.fireballInstant && m_ballShout && m_time >= m_nextBall) {
        m_ballQueued = false;
        if (SpendMana(c.fireballManaCost, c)) {
            StopBreathCaster("a fireball");
            if (c.fireballOpenJaw) m_ballJawUntil = m_time + 0.6f;
            m_noRoarUntil = std::max(m_noRoarUntil.load(), m_time + 1.8f);
            CastInstant(d, m_ballShout, c);
            AttackFeedback(c, 0.75f);
            m_nextBall = m_time + c.fireballCooldown;
            m_attackFocusUntil = m_time + 0.8f;
        }
    }

    if (landed) {
        m_downBreathActive = false;
        m_downBreathManaRejected = false;
        const float holdT = clampf(c.meleeHoldSec, 0.08f, 0.6f);
        const std::uint64_t nowTick = ::GetTickCount64();

        if (m_meleeActive.load() && nowTick - m_meleeStartTick.load() > 7000) m_meleeActive = false;
        if (secPressed) {
            m_secDown = true;
            m_secDownAt = m_time;
            m_secHold = false;
            if (c.meleeBiteOnPress) {
                m_meleeWant = 1;
                m_meleeWantedUntil = m_time + 0.8f;
            }
        }
        if (m_secDown && !radarRoaring && in.breathHeld && !m_secHold && m_time - m_secDownAt >= holdT) {
            m_secHold = true;
            m_secSwitch = c.meleeBiteOnPress;
        }
        if (m_secDown && (radarRoaring || !in.breathHeld)) {
            if (!radarRoaring && !m_secHold && !c.meleeBiteOnPress) {
                m_meleeWant = 1;
                m_meleeWantedUntil = m_time + 0.8f;
            }
            m_secDown = m_secHold = m_secSwitch = false;
        }
        if (m_secHold) {
            m_meleeWant = 2;
            m_meleeWantedUntil = m_time + 0.2f;
        }
        if (m_meleeWant != 0 && m_time >= m_meleeWantedUntil) m_meleeWant = 0;
        if (m_meleeWant != 0 && !radarRoaring) {
            const bool running = m_meleeActive.load();
            const int hits = m_meleeHits.load();
            bool go = false, cancel = false;
            if (m_pendingMelee) {
                if (m_meleeWant == 2 && m_secSwitch && m_pendingIsBite) {
                    go = true;
                    cancel = m_pendingCancel;
                }
            } else if (!running) {
                go = m_time >= m_nextMelee;
            } else if (c.meleeChain) {
                if (m_meleeWant == 2 && m_secSwitch && m_meleeIsBite && hits == 0) {
                    go = cancel = true;
                } else if (m_meleeWant == 1 && hits > 0 && nowTick - m_meleeHitTick.load() >= 150 && m_time >= m_nextMelee) {
                    go = cancel = true;
                }
            }
            if (go) {
                const bool bite = m_meleeWant == 1;
                m_meleeWant = 0;
                if (!bite) m_secSwitch = false;

                const bool kL = in.left || in.stickX < -0.5f, kR = in.right || in.stickX > 0.5f, kB = in.back || in.stickY < -0.5f;
                m_meleeDirHint = bite ? 0 : (kB ? 2 : (kL && !kR ? -1 : (kR && !kL ? 1 : 0)));
                TriggerMeleeAttack(d, c, bite, cancel);
            }
        }
    } else {
        if (!in.breathHeld) m_downBreathManaRejected = false;
        if (!radarRoaring && in.breathHeld) {
            if (!m_downBreathActive) {
                if (!m_breathShout) {
                    if (in.breathPressed) RE::SendHUDMessage::ShowHUDMessage("This dragon has no breath-type shout");
                } else if (!c.useDragonMana || (!m_manaDepletedLock && m_mana > 1.0f && !m_downBreathManaRejected)) {
                    m_downBreathActive = true;
                    m_breathHoldTick = ::GetTickCount64();
                    m_breathPulses = 0;
                    m_nextBreathPulse = 0.0f;
                    AttackFeedback(c);
                } else if (in.breathPressed || !m_downBreathManaRejected) {
                    m_downBreathManaRejected = true;
                    NoteOutOfMana(d, c);
                }
            }
        } else {
            m_downBreathActive = false;
        }
    }

    const BreathMode activeBreath = m_primaryBreathActive ? BreathMode::kAimed
                                  : (m_downBreathActive ? BreathMode::kDownward : BreathMode::kNone);
    m_breathMode = activeBreath;
    if (activeBreath != BreathMode::kNone) {
        m_lastBreathMode = activeBreath;
    }

    const bool attackingNow = (m_breathMode != BreathMode::kNone) || m_breathing || (m_breathStopAt >= 0.0f) ||
                              m_primaryDown || m_ballQueued || (m_pending != 0) || (m_time < m_ballJawUntil);
    m_breathOrBallActive = attackingNow;

    if (attackingNow && c.breathInstant && c.fireballInstant) {
        std::uint64_t rs = m_roarStartTick.load();

        if (rs != 0 && ::GetTickCount64() - rs < 4600 && m_roarStartTick.compare_exchange_strong(rs, 0)) {
            SKSE::GetTaskInterface()->AddTask([h = d->GetHandle(), age = ::GetTickCount64() - rs]() {
                if (auto a = h.get()) {
                    const bool ok = SendEvent(a.get(), "roarStop");
                    spdlog::info("Breath: the dragon's roar ({} ms old) ended for the attack - roarStop {}", age, ok ? "taken" : "REFUSED");
                }
            });
        }
    }
    if (attackingNow) {
        m_noRoarUntil = std::max(m_noRoarUntil.load(), m_time + 1.5f);
    }

    if (activeBreath != BreathMode::kNone && m_breathShout) {
        if (c.useDragonMana && c.breathManaPerSec > 0.0f) {
            const float drain = c.breathManaPerSec * dt;
            if (m_mana <= drain) {
                m_mana = 0.0f;
                m_lastManaSpend = m_time;
                m_manaDepletedLock = true;
                m_primaryDown = false;
                m_primaryManaRejected = true;
                m_downBreathManaRejected = true;
                m_primaryBreathActive = false;
                m_downBreathActive = false;
                m_breathMode = BreathMode::kNone;
                NoteOutOfMana(d, c);
            } else {
                m_mana -= drain;
                m_lastManaSpend = m_time;
            }
        }
    }

    if (landed && m_pendingMelee) {
        if (m_time > m_pendingMeleeUntil) {
            spdlog::debug("Landed melee '{}' was not taken within 1 s - dropped", m_pendingMelee);
            m_pendingMelee = nullptr;
        } else if (m_time >= m_nextMeleeRetry) {
            m_nextMeleeRetry = m_time + 0.03f;
            SendMelee(d, false);
        }
    }

    if (m_breathMode != BreathMode::kNone && m_breathShout) {
        {
            std::lock_guard l(m_sharedMutex);
            m_shared.breathMode = m_breathMode;
            m_shared.aimValid = m_aimValid;
            m_shared.aimPoint = m_aimPoint;
            m_shared.downAimPoint = m_downAimPoint;
        }
        if (c.breathInstant) {
            bool casterActive = false;
            if (auto* caster = d->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant)) {
                const auto state = caster->state.get();
                if (caster->currentSpell &&
                    (state == RE::MagicCaster::State::kCasting || state == RE::MagicCaster::State::kCharging ||
                     state == RE::MagicCaster::State::kUnk01 || state == RE::MagicCaster::State::kUnk02)) {
                    casterActive = true;
                    if (state == RE::MagicCaster::State::kCasting && caster->castingTimer > 0.5f) {
                        const float rem = std::max(0.0f, caster->nextTargetUpdate - caster->castingTimer);
                        caster->castingTimer = 0.1f;
                        caster->nextTargetUpdate = 0.1f + rem;
                    }
                }
            }
            const std::uint64_t nowTick = ::GetTickCount64();
            const std::uint64_t sinceStart = nowTick - m_breathHoldTick;
            const bool startupGrace = (m_breathPulses == 1 && sinceStart < 350);
            if ((m_breathPulses == 0 || (!casterActive && !startupGrace)) && m_time >= m_nextBreathPulse) {
                StopBreathCaster("a new breath");
                CastInstant(d, m_breathShout, c, m_breathPulses > 0);
                ++m_breathPulses;
                m_nextBreathPulse = m_time + 0.25f;
            }
            m_attackFocusUntil = m_time + 0.6f;
        } else {
            if (!m_breathing && m_pending == 0 && m_time >= m_nextBreath) {
                m_pending = 2;
                m_pendingSince = m_time;
                m_pendingTries = 0;
            } else if (m_breathing && m_time > m_breathEnd && m_pending == 0) {
                m_breathing = false;
                m_pending = 2;
                m_pendingSince = m_time;
                m_pendingTries = 0;
            }
        }
    }

    if (m_pending != 0) {
        StopBreathCaster("a new attack");
        bool shouting = false;
        d->GetGraphVariableBool("IsShouting", shouting);
        if (m_featherStop) {
            m_hoverBlockUntil = m_time + 1.5f;
            m_castNotBefore = std::max(m_castNotBefore, m_time + 0.35f);
        } else if (m_time - m_pendingSince > 2.5f) {
            spdlog::info("Shot dropped: the dragon stayed busy for 2.5 s (IsShouting={})", shouting);
            m_pending = 0;
        } else if (!shouting && m_time >= m_castNotBefore) {
            const int kind = m_pending;
            m_pending = 0;
            ++m_pendingTries;
            m_lastCastKind = kind;
            CastShout(d, kind == 1 ? m_ballShout : m_breathShout, c, kind == 2);
            m_hoverBlockUntil = m_time + 1.5f;
            if (kind == 1) {
                m_nextBall = m_time + c.fireballCooldown;
                m_attackFocusUntil = m_time + 1.6f;
            } else {
                m_nextBreath = m_time + c.breathCooldown;
            }
        }
    }

    if ((m_breathing || m_breathPulses > 0) && m_breathMode == BreathMode::kNone) {
        const bool hadShoutBreath = m_breathing;
        const bool hadInstantBreath = (m_breathPulses > 0);
        m_breathing = false;
        m_breathPulses = 0;
        m_attackFocusUntil = m_time + 0.8f;

        m_breathStopActor = d->GetHandle();
        m_breathStopShout = m_breathStopShout || hadShoutBreath;
        m_breathStopInstant = m_breathStopInstant || hadInstantBreath;
        const float fadeT = clampf(c.breathFadeTime, 0.0f, 1.0f);
        m_breathStopAt = m_time + (fadeT > 0.0f ? fadeT + 0.75f : 0.0f);
        spdlog::debug("Breath stopped (its caster in {:.2f} s)", m_breathStopAt - m_time);
    }
    if (m_breathStopAt >= 0.0f) {
        if (m_time >= m_breathStopAt) {
            StopBreathCaster("the stream has faded");
        } else if (m_breathStopInstant) {
            if (auto* caster = d->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant)) {
                if (caster->currentSpell && caster->state.get() == RE::MagicCaster::State::kCasting && caster->castingTimer > 0.5f &&
                    caster->currentSpell->GetCastingType() == RE::MagicSystem::CastingType::kConcentration) {
                    const float rem = std::max(0.0f, caster->nextTargetUpdate - caster->castingTimer);
                    caster->castingTimer = 0.1f;
                    caster->nextTargetUpdate = 0.1f + rem;
                }
            }
        }
    }
}

void Flight::StopBreathCaster(const char* a_why) {
    if (m_breathStopAt < 0.0f) return;
    m_breathStopAt = -1.0f;
    const auto h = m_breathStopActor;
    const bool hadShoutBreath = m_breathStopShout, hadInstantBreath = m_breathStopInstant;
    m_breathStopShout = m_breathStopInstant = false;
    spdlog::debug("Breath caster stopped ({})", a_why);
    SKSE::GetTaskInterface()->AddTask([h, hadShoutBreath, hadInstantBreath]() {
        if (auto a = h.get()) {
            if (hadInstantBreath) {
                if (auto* caster = a->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant)) {
                    if (caster->currentSpell &&
                        caster->currentSpell->GetCastingType() == RE::MagicSystem::CastingType::kConcentration) {
                        caster->FinishCast();
                        caster->InterruptCast(false);
                    }
                }
            }
            if (hadShoutBreath) {
                a->InterruptCast(false);
                SendEvent(a.get(), "shoutStop");
            }
        }
    });
}

void Flight::AttackFeedback(const Config& c, float shakeMult) {
    const float t = clampf(c.attackRumbleTime, 0.05f, 1.5f);
    if (c.enableCameraShake && c.attackShake > 0.0f) {
        m_shakeAmp = c.attackShake * shakeMult * kDeg;
        m_shakeUntilTick = ::GetTickCount64() + static_cast<std::uint64_t>(t * 1000.0f);
    }
    if (c.enableRumble && c.attackRumble > 0.0f) {
        if (auto* idm = RE::BSInputDeviceManager::GetSingleton(); idm && idm->IsGamepadEnabled()) {
            if (auto* pad = idm->GetGamepad()) {
                const float v = clampf(c.attackRumble, 0.0f, 1.0f);
                pad->SetVibration(v, v * 0.6f);
                m_rumbling = true;
                m_rumbleUntil = m_time + t;
            }
        }
    }
}

void Flight::ShakeAngles(float& a_yaw, float& a_pitch) {
    const std::uint64_t now = ::GetTickCount64(), until = m_shakeUntilTick.load();
    if (now >= until) return;
    const float amp = m_shakeAmp.load() * clampf(static_cast<float>(until - now) / 200.0f, 0.0f, 1.0f);
    const float t = static_cast<float>(now % 100000) * 0.001f;
    a_yaw = amp * std::sin(t * 97.0f);
    a_pitch = amp * std::sin(t * 131.0f + 1.3f);
}

void Flight::CastShout(RE::Actor* d, RE::TESShout* shout, const Config& c, bool breath) {
    if (!shout) return;
    d->GetActorRuntimeData().voiceTimer = 0.0f;
    auto h = d->GetHandle();
    auto t = m_aimTarget;
    const std::uint32_t w = static_cast<std::uint32_t>(std::clamp(c.shoutWordIndex, 0, 2));
    spdlog::debug("Cast {} '{}' at ({:.0f},{:.0f},{:.0f}) target {} (try {})", breath ? "breath" : "fireball", shout->GetName(),
                 m_aimPoint.x, m_aimPoint.y, m_aimPoint.z, t.get() ? t.get()->GetName() : "none", m_pendingTries);
    SKSE::GetTaskInterface()->AddTask([this, h, shout, t, w]() {
        auto a = h.get();
        if (!a) return;
        auto target = t.get();

        m_ownShoutUntilTick = ::GetTickCount64() + 1500;
        const bool ok = StartVoiceShoutCast(static_cast<RE::Character*>(a.get()), shout, w, target.get());
        if (!ok) {
            bool busy = false, ready = false, want = false, shouting = false;
            a->GetGraphVariableBool("IsBusy", busy);
            a->GetGraphVariableBool("bVoiceReady", ready);
            a->GetGraphVariableBool("bWantCastVoice", want);
            a->GetGraphVariableBool("IsShouting", shouting);
            auto* vc = a->GetMagicCaster(RE::MagicSystem::CastingSource::kOther);
            spdlog::debug("  refused: IsBusy={} bVoiceReady={} bWantCastVoice={} IsShouting={} voiceCaster state={} spell={}",
                          busy, ready, want, shouting, vc ? static_cast<int>(vc->state.get()) : -1,
                          vc && vc->currentSpell ? vc->currentSpell->GetName() : "none");
            a->InterruptCast(false);
        }
        m_castResult = ok ? 1 : 0;
    });
}

void PlayOnCamera(RE::BGSSoundDescriptorForm* a_sound, float a_volume) {
    auto* audio = RE::BSAudioManager::GetSingleton();
    auto* pcam = RE::PlayerCamera::GetSingleton();
    RE::NiAVObject* cam = pcam ? pcam->cameraRoot.get() : nullptr;
    if (!a_sound || !audio || !cam || a_volume <= 0.0f) return;

    RE::BSSoundHandle h{};
    if (!audio->GetSoundHandle(h, a_sound)) return;
    h.SetObjectToFollow(cam);
    sound::SetLoudness(h, a_sound, a_volume);
    h.Play();
}

void Flight::CastInstant(RE::Actor* d, RE::TESShout* shout, const Config& c, bool quiet) {
    if (!shout) return;
    const int w = std::clamp(c.shoutWordIndex, 0, 2);
    RE::SpellItem* spell = shout->variations[w].spell ? shout->variations[w].spell : shout->variations[0].spell;
    if (!spell) return;

    if (spell->GetCastingType() != RE::MagicSystem::CastingType::kConcentration && c.fireballSoundVolume > 0.0f) {
        RE::BGSSoundDescriptorForm* rel = nullptr;
        for (auto* e : spell->effects) {
            auto* mgef = e ? e->baseEffect : nullptr;
            if (!mgef) continue;
            for (const auto& sp : mgef->effectSounds) {
                if (sp.id == RE::MagicSystem::SoundID::kRelease && sp.sound) {
                    rel = sp.sound;
                    break;
                }
            }
            if (rel) break;
        }
        static bool logged = false;
        if (!logged) {
            logged = true;
            spdlog::info("Fireball launch sound: '{}' release sound {:08X}", spell->GetName(), rel ? rel->GetFormID() : 0);
        }
        if (rel) m_testFireball = rel;
        PlayOnCamera(rel, c.fireballSoundVolume);
    }
    auto h = d->GetHandle();
    auto t = m_aimTarget;
    if (!quiet)
        spdlog::debug("Instant cast '{}' at ({:.0f},{:.0f},{:.0f}) target {}", spell->GetName(), m_aimPoint.x, m_aimPoint.y, m_aimPoint.z,
                     t.get() ? t.get()->GetName() : "none");
    SKSE::GetTaskInterface()->AddTask([h, t, spell]() {
        auto a = h.get();
        if (!a) return;
        auto* caster = a->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant);
        if (!caster) {
            spdlog::warn("No instant magic caster on the dragon - fireball not cast");
            return;
        }

        if (spell->GetCastingType() == RE::MagicSystem::CastingType::kConcentration &&
            caster->state.get() != RE::MagicCaster::State::kNone) {
            caster->InterruptCast(false);
        }
        auto target = t.get();
        caster->CastSpellImmediate(spell, false, target.get(), 1.0f, false, 0.0f, a.get());
    });
}

void Flight::BreathSoundTick(RE::Actor* d, const Config& c) {
    const bool want = c.breathSoundLoop && m_enabled && m_breathMode != BreathMode::kNone && m_breathShout && d;
    if (!want) {
        BreathSoundStop();
        return;
    }
    m_pluginBreathLoop = false;
    const int w = std::clamp(c.shoutWordIndex, 0, 2);
    RE::SpellItem* spell = m_breathShout->variations[w].spell ? m_breathShout->variations[w].spell : m_breathShout->variations[0].spell;
    RE::BGSSoundDescriptorForm* loop = nullptr;
    if (spell) {
        for (auto* e : spell->effects) {
            auto* mgef = e ? e->baseEffect : nullptr;
            if (!mgef) continue;
            for (const auto& sp : mgef->effectSounds) {
                if (sp.id == RE::MagicSystem::SoundID::kCastLoop && sp.sound) {
                    loop = sp.sound;
                    break;
                }
            }
            if (loop) break;
        }
    }
    if (loop) m_testBreathLoop = loop;
    if (!loop) {
        if (!m_breathSoundWarned) {
            m_breathSoundWarned = true;
            spdlog::warn("Breath sound: '{}' has no cast loop sound - left to the game", spell ? spell->GetName() : "?");
        }
        return;
    }

    if (auto* caster = d->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant)) {
        for (auto& s : caster->sounds) {
            if (!s.IsValid() || s.soundID == 0) continue;
            bool done = false;
            for (auto id : m_casterSoundsStopped) done |= id == s.soundID;
            if (done) continue;
            s.SetVolume(0.0f);
            s.Stop();
            m_casterSoundsStopped[m_casterSoundsStoppedAt] = s.soundID;
            m_casterSoundsStoppedAt = (m_casterSoundsStoppedAt + 1) % 64;
        }
    }
    const double now = FxClock();
    const float volWanted = clampf(c.breathSoundVolume, 0.0f, 4.0f);
    const int copies = 1;
    const bool valid = m_breathSound.IsValid();
    const bool playing = valid && m_breathSound.IsPlaying();
    if (playing) m_breathSoundSeen = true;

    if (valid && loop == m_breathSoundForm && (playing || !m_breathSoundSeen || m_breathSoundStarts > 4)) {
        if (std::fabs(volWanted - m_breathSoundVol) > 0.01f) {
            sound::SetLoudness(m_breathSound, loop, volWanted);
            m_breathSoundVol = volWanted;
        }
        m_pluginBreathLoop = true;
        return;
    }
    if (valid && m_breathSoundStartsLogged < 20) {
        ++m_breathSoundStartsLogged;
        spdlog::info("Breath sound: {} after {:.2f} s - started again", m_breathSoundSeen ? "it stopped by itself" : "it never started", now - m_breathSoundAt);
    }
    if (valid) ReleaseBreathSound(m_breathSound, m_breathSoundSeen, now - m_breathSoundAt, 60);
    for (auto& x : m_breathSoundExtra) {
        if (x.IsValid()) ReleaseBreathSound(x, false, 0.0, 60);
        x = RE::BSSoundHandle{};
    }
    m_breathSound = RE::BSSoundHandle{};
    auto* audio = RE::BSAudioManager::GetSingleton();
    if (!audio || !audio->GetSoundHandle(m_breathSound, loop)) {
        if (m_breathSoundStartsLogged < 5) {
            ++m_breathSoundStartsLogged;
            spdlog::warn("Breath sound: the game would not build {:08X}", loop->GetFormID());
        }
        return;
    }
    auto* pcam = RE::PlayerCamera::GetSingleton();
    RE::NiAVObject* at = pcam ? pcam->cameraRoot.get() : nullptr;
    if (!at) at = d->Get3D(false);
    if (at) m_breathSound.SetObjectToFollow(at);
    else m_breathSound.SetPosition(d->GetPosition());
    sound::SetLoudness(m_breathSound, loop, volWanted);
    m_breathSound.Play();
    m_pluginBreathLoop = true;
    m_breathSoundVol = volWanted;
    m_breathSoundSeen = false;
    m_breathSoundCopies = copies;
    if (m_breathSoundForm != loop || !m_breathSoundLogged) {
        m_breathSoundLogged = true;
        spdlog::info("Breath sound: playing {:08X} for the held breath (on the camera, volume {:.2f})", loop->GetFormID(), volWanted);
    }
    m_breathSoundForm = loop;
    m_breathSoundAt = now;
    ++m_breathSoundStarts;
}

void Flight::ReleaseBreathSound(RE::BSSoundHandle& a_h, bool a_seenPlaying, double a_age, std::uint32_t a_fadeMs) {
    if (!a_h.IsValid()) return;
    if (a_seenPlaying || a_age >= 1.0 || a_h.IsPlaying()) {
        a_h.FadeOutAndRelease(static_cast<std::uint16_t>(a_fadeMs));
        return;
    }
    std::lock_guard l(m_releaseMutex);
    if (m_releaseLater.size() >= 8) {
        if (m_releaseLater.front().h.IsValid()) m_releaseLater.front().h.FadeOutAndRelease(60);
        m_releaseLater.erase(m_releaseLater.begin());
    }
    m_releaseLater.push_back({a_h, FxClock() - a_age, a_fadeMs});
}

void Flight::ClearBreathReleases() {
    std::lock_guard l(m_releaseMutex);
    m_releaseLater.clear();
}

void Flight::TickBreathReleases() {
    std::lock_guard l(m_releaseMutex);
    if (m_releaseLater.empty()) return;
    const double now = FxClock();
    for (auto it = m_releaseLater.begin(); it != m_releaseLater.end();) {
        if (!it->h.IsValid()) {
            it = m_releaseLater.erase(it);
        } else if (it->h.IsPlaying() || now - it->startedAt >= 1.0) {
            it->h.FadeOutAndRelease(static_cast<std::uint16_t>(it->fadeMs));
            it = m_releaseLater.erase(it);
        } else {
            ++it;
        }
    }
}

void Flight::BreathSoundStop() {
    m_pluginBreathLoop = false;

    if (m_breathMode == BreathMode::kNone) hooks::StopFlameSounds();
    for (auto& x : m_breathSoundExtra) {
        if (x.IsValid()) ReleaseBreathSound(x, false, 0.0, 150);
        x = RE::BSSoundHandle{};
    }
    if (m_breathSound.IsValid()) {
        if (!m_breathSoundSeen) {
            static int s_silent = 0;
            if (s_silent < 20) {
                ++s_silent;
                spdlog::warn("Breath sound: {:08X} never started during that {:.1f} s breath - the breath was silent", m_breathSoundForm ? m_breathSoundForm->GetFormID() : 0u,
                             FxClock() - m_breathSoundAt);
            }
        }
        ReleaseBreathSound(m_breathSound, m_breathSoundSeen, FxClock() - m_breathSoundAt, 150);
        if (m_breathSoundStarts > 1 && m_breathSoundStartsLogged < 20) {
            ++m_breathSoundStartsLogged;
            spdlog::info("Breath sound: restarted {} times during that breath (it had stopped by itself)", m_breathSoundStarts - 1);
        }
    }
    m_breathSound = RE::BSSoundHandle{};
    m_breathSoundStarts = 0;
}

void Flight::GroundStep(RE::Actor* d, float dt, const InputSnapshot& in, const Config& c) {
    float f = (in.forward ? 1.0f : 0.0f) - (in.back ? 1.0f : 0.0f);
    float turn = (in.right ? 1.0f : 0.0f) - (in.left ? 1.0f : 0.0f);
    if (std::fabs(in.stickY) > 0.01f && !in.forward && !in.back) f = in.stickY;
    if (std::fabs(in.stickX) > 0.01f && !in.left && !in.right) turn = in.stickX;
    if (m_grabActive) return;
    if (!m_groundEngaged) {
        if (m_time - m_modeSince < 1.0f || (std::fabs(f) < 0.05f && std::fabs(turn) < 0.05f && m_breathMode == BreathMode::kNone)) return;
        m_groundEngaged = true;
        m_pos = d->GetPosition();
        m_yaw = d->GetAngleZ();
        m_yawRate = 0.0f;
        m_groundSpeed = 0.0f;
        m_vel = {};
        Input::Get().ResolveBindings();
        spdlog::info("Ground control ON at ({:.0f},{:.0f},{:.0f}) yaw {:.1f}", m_pos.x, m_pos.y, m_pos.z, m_yaw / kDeg);
    }
    const float camYaw = std::atan2(m_camFwd.x, m_camFwd.y);

    const bool meleePause = (m_pendingMelee != nullptr) || (m_time < m_meleePauseWalkUntil) ||
                            (m_meleeDirHint != 0 && m_meleeActive.load());
    if (meleePause) {
        m_groundSpeed = 0.0f;
    } else {
        const float target = f > 0.0f ? (in.boost ? c.groundRunSpeed : c.groundWalkSpeed) : (f < 0.0f ? -0.5f * c.groundWalkSpeed : 0.0f);
        m_groundSpeed += (target - m_groundSpeed) * smoothAlpha(dt, target == 0.0f ? 0.25f : 0.45f);
        if (std::fabs(m_groundSpeed) < 2.0f && target == 0.0f) m_groundSpeed = 0.0f;
    }

    float desiredRate = turn * c.groundTurnRate;
    if (turn == 0.0f && f > 0.0f && !in.freeLookHeld) desiredRate = clampf(wrapPi(camYaw - m_yaw) * 3.0f, -c.groundTurnRate, c.groundTurnRate);

    if (turn == 0.0f && f == 0.0f && m_breathMode != BreathMode::kNone && !in.freeLookHeld)
        desiredRate = clampf(wrapPi(camYaw - m_yaw) * 4.0f, -1.5f * c.groundTurnRate, 1.5f * c.groundTurnRate);

    if (meleePause && m_meleeDirHint != 0) desiredRate = 0.0f;
    m_yawRate += (desiredRate - m_yawRate) * smoothAlpha(dt, 0.15f);
    m_yaw = wrapPi(m_yaw + m_yawRate * dt);

    const RE::NiPoint3 fwd{std::sin(m_yaw), std::cos(m_yaw), 0.0f};
    RE::NiPoint3 next = m_pos;
    if (m_groundSpeed != 0.0f) {
        next = m_pos + fwd * (m_groundSpeed * dt);
        const float sgn = m_groundSpeed > 0.0f ? 1.0f : -1.0f;

        const RE::NiPoint3 from = m_pos + RE::NiPoint3{0, 0, 180.0f};
        bool blocked = RayFraction(d, from, from + fwd * (sgn * 450.0f)).has_value();
        const auto g = SurfaceUnder(d, next, 250.0f, 1500.0f);
        if (g && (*g - m_pos.z > 120.0f || m_pos.z - *g > 300.0f)) blocked = true;

        if (!blocked && c.actorClearance > 0.0f) {
            if (auto* pls = RE::ProcessLists::GetSingleton()) {
                for (auto& h : pls->highActorHandles) {
                    auto a = h.get();
                    if (!a || a.get() == d || a->IsPlayerRef() || a->IsDead()) continue;
                    const RE::NiPoint3 to = a->GetPosition() - m_pos;
                    const float along = (to.x * fwd.x + to.y * fwd.y) * sgn;
                    const float side = std::fabs(to.x * fwd.y - to.y * fwd.x);
                    if (along > 0.0f && along < 520.0f && side < 260.0f && std::fabs(to.z) < 400.0f) {
                        blocked = true;
                        break;
                    }
                }
            }
        }
        if (blocked) {
            m_groundSpeed = 0.0f;
            next = m_pos;
        } else if (g) {
            next.z = *g;
        }
    }
    m_vel = (next - m_pos) / dt;
    m_pos = next;
    if (!StateFinite()) {
        Recover(d, "ground");
        return;
    }

    auto locked = m_lockedTarget.get();
    std::lock_guard l(m_sharedMutex);
    m_packet = {};
    m_packet.valid = true;
    m_packet.id = m_dragonID;
    m_packet.pos = m_pos;
    m_packet.vel = m_vel;
    m_packet.yaw = m_yaw;
    m_packet.angleX = 0.0f;
    m_packet.setPitch = c.pitchViaAngle;
    m_packet.ground = true;
    m_packet.speed = std::fabs(m_groundSpeed);
    m_packet.targetSpeed = std::fabs(m_groundSpeed);
    m_packet.direction = m_groundSpeed < -1.0f ? 0.5f : 0.0f;

    m_packet.turnDelta = -(m_yawRate / kDeg) * c.groundTurnDeltaScale;
    m_packet.moveDir = fwd;
    m_packet.driveGraph = c.driveGraph;
    m_packet.ccVel = c.charControllerVelocity;
    m_packet.update3D = c.update3DAfterMove;
    m_packet.early = c.earlyPlace;
    m_packet.forceCruise = false;
    m_packet.headTrackingOff = c.disableHeadTracking && !c.engineHeadTrack;
    m_packet.headTrackingOn = c.engineHeadTrack && m_aimValid;
    m_packet.headtrackTarget = (m_breathMode == BreathMode::kDownward && Finite(m_downAimPoint)) ? m_downAimPoint : m_aimPoint;
    m_shared.dragonID = m_dragonID;
    m_shared.steering = false;
    m_shared.controlEnabled = m_enabled.load();
    m_shared.mode = m_mode;
    m_shared.hovering = false;
    m_shared.aimValid = m_aimValid;
    m_shared.aimPoint = m_aimPoint;
    m_shared.breathMode = m_breathMode;
    m_shared.aimLocked = static_cast<bool>(m_aimTarget.get());
    m_shared.hardLocked = static_cast<bool>(locked);
    m_shared.lockPoint = locked ? (locked->GetPosition() + RE::NiPoint3{0, 0, locked->GetHeight() * 0.6f}) : RE::NiPoint3{};
    m_shared.lockName = locked && locked->GetName() ? locked->GetName() : "";
    m_shared.mana = m_mana;
    m_shared.manaMax = std::max(1.0f, c.dragonManaMax);
    m_shared.manaEnabled = c.useDragonMana;
    m_shared.manaExternal = m_manaExternal.load();
    m_shared.manaBarColor = m_manaBarColor;
    m_shared.manaFlashColor = m_manaFlashColor;
    m_shared.speed = std::fabs(m_groundSpeed);
}

void Flight::WaterStep(RE::Actor* d, float dt, const Config& c) {
    if (!d || dt <= 0.0f) return;
    if (!c.waterWake) return;
    const auto w = WaterHeightAt(d, m_pos);
    float landZ = -1.0e9f;
    if (auto* tes = RE::TES::GetSingleton()) tes->GetLandHeight(m_pos, landZ);
    if (!w || *w <= landZ + 10.0f) {
        m_wasNearWater = false;
        return;
    }
    const float h = m_pos.z - *w;
    g_waterProbe.overWater = h;

    const float topH = c.wakeDecals ? std::max(420.0f, c.wakeMaxHeight) : 420.0f;
    if (h > topH || h < -300.0f) {
        m_wasNearWater = false;
        return;
    }
    const float spdH = std::hypot(m_vel.x, m_vel.y);
    const RE::NiPoint3 fwd{std::sin(m_yaw), std::cos(m_yaw), 0.0f};
    const RE::NiPoint3 right{std::cos(m_yaw), -std::sin(m_yaw), 0.0f};
    const RE::NiPoint3 surf{m_pos.x, m_pos.y, *w};
    const float close = clampf(1.0f - (h - 100.0f) / 320.0f, 0.0f, 1.0f);

    const float fade = clampf((420.0f - h) / 90.0f, 0.0f, 1.0f);
    const RE::NiPoint3 dirH = spdH > 50.0f ? RE::NiPoint3{m_vel.x / spdH, m_vel.y / spdH, 0.0f} : fwd;

    const float decalTop = std::max(c.wakeMaxHeight, 320.0f);

    const float decalFade = h > decalTop ? 0.0f
                          : (h <= std::min(600.0f, decalTop) ? 1.0f : clampf(1.0f - 0.3f * (h - 600.0f) / std::max(1.0f, decalTop - 600.0f), 0.0f, 1.0f));
    if (c.wakeDecals && decalFade > 0.0f && spdH > 150.0f) {
        m_decalDist += spdH * dt;
        const float spacing = std::max(clampf(c.wakeSpacing, 20.0f, 400.0f), spdH * 0.06f);
        if (m_decalDist >= spacing) {
            m_decalDist = std::fmod(m_decalDist, spacing);
            const RE::NiPoint3 across{dirH.y, -dirH.x, 0.0f};
            const RE::NiPoint3 tail = surf - fwd * 260.0f + RE::NiPoint3{0.0f, 0.0f, 3.0f};
            const float ang = clampf(c.wakeAngleDeg, 0.0f, 30.0f) * kDeg;
            const float life = clampf(c.wakeLife, 0.5f, 8.0f);
            std::vector<std::pair<const char*, wake::Decal>> lay;

            auto ringPair = [&](float offset, float angDeg, float alpha, float s0, float s1) {
                if (alpha <= 0.0f) return;
                const float a = clampf(angDeg, 0.0f, 40.0f) * kDeg;
                for (const float side : {-1.0f, 1.0f}) {
                    wake::Decal r;
                    r.pos = tail + across * (side * offset);
                    r.vel = across * (side * spdH * std::tan(a));
                    const RE::NiPoint3 line = dirH * -std::cos(a) + across * (side * std::sin(a));
                    r.yaw = std::atan2(line.y, line.x);
                    r.life = life;
                    r.size0 = s0 * c.wakeDecalScale;
                    r.size1 = s1 * c.wakeDecalScale;
                    r.alpha = alpha * decalFade;
                    lay.emplace_back("DragonFlight\\WakeRing.nif", r);
                }
            };

            ringPair(c.wakeLineOffset, c.wakeAngleDeg, c.wakeRingAlpha, 0.6f, 1.0f);
            ringPair(c.wakeOuterOffset, c.wakeOuterAngleDeg, c.wakeOuterAlpha, 0.75f, 1.2f);
            (void)ang;
            if (c.wakeFoamAlpha > 0.0f) {
                wake::Decal f;
                const float jitter = static_cast<float>((m_trailN * 7919) % 21) - 10.0f;
                f.pos = tail + across * jitter;
                f.yaw = static_cast<float>((m_trailN * 2654435761u) % 6283) * 0.001f;
                f.life = life * 0.75f;
                f.size0 = 0.7f * c.wakeDecalScale;
                f.size1 = 1.3f * c.wakeDecalScale;
                f.alpha = c.wakeFoamAlpha * decalFade;
                lay.emplace_back("DragonFlight\\WakeFoam.nif", f);
            }
            ++m_trailN;
            SKSE::GetTaskInterface()->AddTask([lay = std::move(lay)]() {
                for (const auto& [model, dec] : lay) {
                    auto* cell = LoadedCellAt(dec.pos);
                    if (!cell) continue;

                    auto* fx = RE::BSTempEffectParticle::Spawn(cell, dec.life + 3.3f, model, RE::NiPoint3{0.0f, 0.0f, 1.0f}, dec.pos, dec.size0, 7, nullptr);
                    if (fx) {
                        ++g_waterProbe.splashes;
                        wake::Add(fx, dec);
                    } else {
                        ++g_waterProbe.splashFailed;
                    }
                }
            });
        }
    }

    if (!c.wakeDecals && fade > 0.0f && c.waterRippleStrength > 0.0f) {
        RE::NiPoint3 rider = m_pos + fwd * 450.0f;
        if (auto* pl = RE::PlayerCharacter::GetSingleton()) rider = pl->GetPosition();
        const RE::NiPoint3 base{rider.x, rider.y, *w};
        const float step = clampf(c.waterRippleSpacing, 20.0f, 300.0f);
        const float flown = std::max(spdH, 150.0f) * dt;
        m_wakeDist += flown;
        if (auto* tq = RE::TaskQueueInterface::GetSingleton(); tq && m_wakeDist >= step) {
            const float size = clampf(c.waterRippleSize * c.waterRippleStrength * fade * (0.6f + 0.4f * close), 4.0f, 300.0f);
            const float wsize = size * 0.6f;
            const float spread = 170.0f + 60.0f * (1.0f - close);

            const RE::NiPoint3 across{dirH.y, -dirH.x, 0.0f};
            auto stampRow = [&](const RE::NiPoint3& centre, float width) {
                const int k = c.waterRippleAlign ? std::clamp(static_cast<int>(std::lround(width / 40.0f)), 1, 4) : 1;
                const float sub = k == 1 ? width : width * 0.55f;
                for (int i = 0; i < k; ++i) {
                    const float t = k == 1 ? 0.0f : (static_cast<float>(i) / static_cast<float>(k - 1) - 0.5f) * (width - sub);
                    const RE::NiPoint3 p = centre + across * t;
                    tq->QueueAddRipple(sub / 512.0f, p - RE::NiPoint3{sub * 0.5f, sub * 0.5f, 0.0f});
                    ++g_waterProbe.ripples;
                }
            };
            int n = 0;
            while (m_wakeDist >= step && n < 6) {
                m_wakeDist -= step;
                const float back = std::min(std::min(m_wakeDist, flown), 200.0f);
                stampRow(base - dirH * back - fwd * 110.0f, size);
                const RE::NiPoint3 wing = base - dirH * std::min(back, 100.0f) - fwd * 250.0f + right * (((m_sprayN + n) % 2 == 0) ? spread : -spread);
                stampRow(wing, wsize);
                ++n;
            }
            m_sprayN += n;
            if (m_wakeDist >= step) m_wakeDist = std::fmod(m_wakeDist, step);
        }
    }

    static std::atomic<int> s_ringFails{0};
    if (!c.wakeDecals && fade > 0.0f && h >= 135.0f && c.waterTrailScale > 0.0f && spdH > 300.0f && s_ringFails.load() < 3) {
        m_trailDist += spdH * dt;
        const float tstep = std::max(240.0f, spdH * 0.10f);
        if (m_trailDist >= tstep) {
            m_trailDist = std::fmod(m_trailDist, tstep);
            const RE::NiPoint3 at = surf - fwd * 380.0f + right * ((m_trailN++ % 2 == 0) ? 70.0f : -70.0f);
            const float rs = (1.2f + 0.9f * close) * (0.5f + 0.5f * fade) * c.waterTrailScale;
            SKSE::GetTaskInterface()->AddTask([at, rs]() {
                auto* cell = LoadedCellAt(at);
                if (!cell) return;
                if (RE::BSTempEffectParticle::Spawn(cell, 2.0f, "Effects\\waterNoSplash.nif", RE::NiPoint3{0.0f, 0.0f, 1.0f}, at, rs, 7, nullptr)) {
                    s_ringFails = 0;
                    ++g_waterProbe.splashes;
                } else if (++s_ringFails == 3) {
                    spdlog::info("Water trail: Effects\\waterNoSplash.nif (Splashes of Skyrim) could not be spawned - no ring trail behind the tail");
                }
            });
        }
    }

    const bool skim = h < 135.0f;
    const bool entry = skim && !m_wasNearWater && (m_vel.z < -200.0f || spdH > 500.0f);
    float scale = 0.0f;
    RE::NiPoint3 at = surf;
    const char* sound = nullptr;
    if (entry) {
        scale = clampf(0.9f + (-m_vel.z) / 1500.0f, 0.9f, 1.5f);
        at = surf + fwd * 60.0f;
        sound = "CWaterMedium";
        m_sprayDist = 0.0f;
        m_nextWaterSound = m_time + 1.2f;
    } else if (skim && spdH > 250.0f) {
        m_sprayDist += spdH * dt;
        const float step = std::max(230.0f, spdH * 0.10f);
        if (m_sprayDist >= step) {
            m_sprayDist = std::fmod(m_sprayDist, step);

            static constexpr float kSide[3] = {-95.0f, 95.0f, 0.0f};
            static constexpr float kBack[3] = {60.0f, 60.0f, 330.0f};
            const int k = m_sprayN++ % 3;
            at = surf + right * kSide[k] - fwd * kBack[k];
            scale = clampf(0.42f + 0.30f * spdH / 1900.0f, 0.42f, 0.85f) * (0.75f + 0.25f * clampf((135.0f - h) / 60.0f, 0.0f, 1.0f));
            if (m_time >= m_nextWaterSound) {
                m_nextWaterSound = m_time + 0.9f;
                sound = "CWaterSmall";
            }
        }
    }
    if (skim) m_wasNearWater = true;
    else if (h > 220.0f) m_wasNearWater = false;
    scale *= c.waterSprayScale;
    if (!(scale > 0.05f)) return;
    SKSE::GetTaskInterface()->AddTask([at, scale, sound]() {
        auto* cell = LoadedCellAt(at);
        if (!cell) return;
        ++g_waterProbe.splashes;
        if (!RE::BSTempEffectParticle::Spawn(cell, 1.7f, "Effects\\waterSplash.NIF", RE::NiPoint3{0.0f, 0.0f, 1.0f}, at, scale, 7, nullptr))
            ++g_waterProbe.splashFailed;
        if (sound) {
            if (auto* audio = RE::BSAudioManager::GetSingleton()) {
                RE::BSSoundHandle sh{};
                audio->GetSoundHandleByName(sh, sound, 0x11);
                if (sh.IsValid()) {
                    sh.SetPosition(at);
                    sh.Play();
                }
            }
        }
    });
}

void Flight::KnockStep(RE::Actor* d, const Config& c) {
    if (!c.knockDown || m_time < m_nextKnockScan) return;
    m_nextKnockScan = m_time + 0.05f;
    const float spd = m_vel.Length();
    const float spdH = std::hypot(m_vel.x, m_vel.y);
    if (spd < c.knockMinSpeed || spdH < 200.0f) return;
    auto* pls = RE::ProcessLists::GetSingleton();
    if (!pls) return;
    const RE::NiPoint3 fwd{std::sin(m_yaw), std::cos(m_yaw), 0.0f};
    const RE::NiPoint3 dirH{m_vel.x / spdH, m_vel.y / spdH, 0.0f};
    const float reach = clampf(c.knockRadius, 50.0f, 1200.0f);
    for (auto& hnd : pls->highActorHandles) {
        auto a = hnd.get();
        if (!a || a.get() == d || !a->Get3D(false)) continue;
        const RE::NiPoint3 p = a->GetPosition();
        const RE::NiPoint3 rel = p - m_pos;
        if (std::fabs(rel.x) > 1500.0f || std::fabs(rel.y) > 1500.0f) continue;
        const float dz = m_pos.z - p.z;
        if (dz < -200.0f || dz > c.knockHeight) continue;

        const float along = clampf(rel.x * fwd.x + rel.y * fwd.y, -350.0f, 520.0f + spdH * 0.05f);
        const float side = std::hypot(rel.x - fwd.x * along, rel.y - fwd.y * along);
        if (side > reach) continue;
        if (!Knockable(a.get(), c) || a->IsInRagdollState()) continue;
        if (const auto it = m_knocked.find(a->GetFormID()); it != m_knocked.end() && m_time - it->second < 3.0f) continue;
        m_knocked[a->GetFormID()] = m_time;

        RE::NiPoint3 out{rel.x - fwd.x * along, rel.y - fwd.y * along, 0.0f};
        const float ol = out.Length();
        out = ol > 1.0f ? out / ol : RE::NiPoint3{};
        const RE::NiPoint3 origin = p - dirH * 120.0f - out * 60.0f - RE::NiPoint3{0.0f, 0.0f, 50.0f};
        const float force = c.knockForce * clampf(spd / std::max(1.0f, c.cruiseSpeed), 0.5f, 2.0f);
        ++m_knockCount;
        spdlog::debug("Low pass: knocked down {} ({:08X}) - {:.0f} to the side of the body, dragon {:.0f} above its feet, speed {:.0f}, force {:.1f}",
                     a->GetName(), a->GetFormID(), side, dz, spd, force);
        SKSE::GetTaskInterface()->AddTask([h = a->GetHandle(), origin, force]() {
            auto t = h.get();
            if (!t || t->IsDead()) return;
            auto* proc = t->GetActorRuntimeData().currentProcess;
            if (!proc) return;
            proc->KnockExplosion(t.get(), origin, force);
            Flight::Get().PlayKnockSounds(t.get());
        });
    }
    if (m_knocked.size() > 200) m_knocked.clear();
}

void Flight::RequestLand(RE::Actor* d, const Config&) {
    const auto g = GroundBelow(d, m_pos);
    spdlog::info("Landing requested: descending from {:.0f} above ground", g ? m_pos.z - *g : -1.0f);
    m_landRetries = 0;
    m_landPhase = 0;
    m_landRate = 1.0f;
    m_nextApproachTry = 0.0f;
    m_manualTouchdownSent = false;
    m_manualTouchdownTimer = 0.0f;
    m_mode = Mode::kDescending;
    m_modeSince = m_time;
    m_pending = 0;
    if (m_hovering) {
        m_hovering = false;
        m_hoverExitedAt = m_time;
        std::lock_guard l(m_sharedMutex);
        m_packet.hoverEvent = 2;
    }
    m_primaryDown = false;
    m_primaryBreathActive = false;
    m_downBreathActive = false;
    m_breathMode = BreathMode::kNone;
    if (m_breathing) {
        m_breathing = false;
        auto h = d->GetHandle();
        SKSE::GetTaskInterface()->AddTask([h]() {
            if (auto a = h.get()) a->InterruptCast(false);
        });
    }
}

bool Flight::BeginApproach(RE::Actor* d, const Config& c) {
    const float spdH = std::hypot(m_vel.x, m_vel.y);
    RE::NiPoint3 spot{};
    const char* why = "";
    bool found = false, glide = false;
    float T = 1.9f;
    if (spdH > 450.0f) {
        const RE::NiPoint3 dir{m_vel.x / spdH, m_vel.y / spdH, 0.0f};
        for (int i = 0; i < 2 && !found; ++i) {
            const float dist = spdH * T / 2.4f;
            if (!LandableAt(d, m_pos + dir * dist, spot, why)) break;
            const float h = m_pos.z - spot.z;
            if (h < 60.0f) {
                why = "the ground ahead is higher";
                break;
            }
            const float T2 = clampf(3.333f * std::hypot(dist, h) / 2896.0f, 1.7f, 3.333f);
            if (i == 0 && T2 > T * 1.15f) {
                T = T2;
                continue;
            }
            if (RayCast(d, m_pos + RE::NiPoint3{0, 0, 120.0f}, spot + RE::NiPoint3{0, 0, 170.0f}, BlockingLayer)) {
                why = "something in the way";
                break;
            }
            T = T2;
            glide = dist > 0.5f * h;
            found = true;
        }
    }
    if (!found) {
        if (spdH > 900.0f) return false;
        if (!LandableAt(d, m_pos, spot, why)) {
            if (m_time >= m_nextLandMsg) {
                m_nextLandMsg = m_time + 4.0f;
                const std::string msg = std::format("The dragon cannot land here ({}) - move on, or Jump to keep flying", why);
                RE::SendHUDMessage::ShowHUDMessage(msg.c_str());
                spdlog::info("Landing: no place to stand under the dragon at ({:.0f},{:.0f},{:.0f}): {}", m_pos.x, m_pos.y, m_pos.z, why);
            }
            return false;
        }
        const float h = m_pos.z - spot.z;
        T = clampf(3.333f * h / 2048.0f, 1.7f, 3.333f);
        glide = false;
    }
    m_landSpot = spot;
    m_landFrom = m_pos;
    m_landV0 = m_vel;
    m_landDur = T;
    m_landGlide = glide;
    m_landForced = false;
    m_landT = 0.0f;
    m_landEvents = 0;
    m_landTaken = -1;
    m_landPhaseSince = m_time;
    m_landSendAt = m_time;
    m_landRate = 1.0f;
    if (m_hovering) {
        m_hovering = false;
        m_hoverExitedAt = m_time;
        m_landSendAt = m_time + 0.35f;
        std::lock_guard l(m_sharedMutex);
        m_packet.hoverEvent = 2;
    }
    m_landPhase = 1;
    spdlog::info("Landing: final approach from ({:.0f},{:.0f},{:.0f}) to ({:.0f},{:.0f},{:.0f}) - {:.0f} down, {:.0f} ahead, {} clip, {:.2f} s, "
                 "speed {:.0f} (vertical {:.0f})",
                 m_pos.x, m_pos.y, m_pos.z, spot.x, spot.y, spot.z, m_pos.z - spot.z, std::hypot(spot.x - m_pos.x, spot.y - m_pos.y),
                 glide ? "45-degree" : "vertical", T, m_vel.Length(), m_vel.z);
    return true;
}

void Flight::CancelApproach(RE::Actor* d, const char* a_why) {
    spdlog::info("Landing cancelled ({}) in phase {} at ({:.0f},{:.0f},{:.0f})", a_why, m_landPhase.load(), m_pos.x, m_pos.y, m_pos.z);
    m_landPhase = 0;
    m_landRate = 1.0f;

    d->AsActorState()->actorState1.flyState = RE::FLY_STATE::kCruising;
    AllowFlying(d, true);
    m_mode = Mode::kFlying;
    m_modeSince = m_time;
    m_hovering = false;
    m_hoverExitedAt = m_time;
    m_wing = Wing::kFlap;
    m_wingSince = m_time;
    m_flapBurstUntil = m_time + 1.8f;
    if (m_vel.z < 0.0f) m_vel.z = 0.0f;
    std::lock_guard l(m_sharedMutex);
    m_packet.landing = false;
    m_packet.landEvent = 4;
}

void Flight::VanillaLanding(RE::Actor* d, const char* a_why) {
    spdlog::warn("Landing: {} - handing the landing to the dragon's AI", a_why);
    m_landPhase = 0;
    m_landRate = 1.0f;
    d->SetLooking(0.0f);
    m_bodyPitchUp = 0.0f;
    m_bank = 0.0f;
    AllowFlying(d, false);
    StopSteering(Mode::kLanding, "vanilla landing (fallback)");
}

void Flight::FinishLanding(RE::Actor* d, const char* a_how) {
    const auto before = d->AsActorState()->GetFlyState();

    EngineSetFlyState(d, RE::FLY_STATE::kNone);
    const RE::NiPoint3 pos = d->GetPosition();
    const auto surf = LandSurface(d, pos, 250.0f, 3000.0f);
    auto* cell = d->GetParentCell();
    int ccState = -1;
    if (auto* cc = d->GetCharController()) ccState = static_cast<int>(cc->context.currentState);
    spdlog::info("Landed ({}) after {:.2f} s of approach at ({:.0f},{:.0f},{:.0f}), {:.0f} above the surface; fly state {} -> {}, controller state {}, "
                 "dragon's cell {:08X}{}, events {:#x}",
                 a_how, m_landT, pos.x, pos.y, pos.z, surf ? pos.z - *surf : -9999.0f, static_cast<int>(before),
                 static_cast<int>(d->AsActorState()->GetFlyState()), ccState, cell ? cell->GetFormID() : 0u,
                 cell && (cell->formFlags & 0x2000) ? " (STILL THE SKY CELL)" : "", m_landEvents.load());
    m_landPhase = 0;
    m_landRate = 1.0f;
    m_pos = pos;
    m_vel = {};
    m_groundSpeed = 0.0f;
    m_groundEngaged = false;
    m_landedEquipSent = false;
    m_landedDismounting = false;
    m_bodyPitchUp = 0.0f;
    m_bank = 0.0f;
    AllowFlying(d, false);
    StopSteering(Mode::kLanded, "touched down (own landing)");
}

void Flight::LandStep(RE::Actor* d, float dt, const InputSnapshot& in, const Config& c) {
    if (dt <= 0.0f) return;
    const auto fly = d->AsActorState()->GetFlyState();
    const int ev = m_landEvents.load();
    int landEvent = 0;
    int phase = m_landPhase.load();

    if (phase == 1) {
        const int taken = m_landTaken.exchange(-1);
        if (taken == 1 || (ev & 1)) {
            phase = 2;
            m_landPhase = 2;
            m_landT = 0.0f;
            m_landFrom = m_pos;
            m_landV0 = m_vel;
            m_landRate = clampf(3.333f / std::max(0.5f, m_landDur), 1.0f, 2.0f);
            m_landDur = 3.333f / m_landRate.load();
            spdlog::info("Landing: the graph took FlyStop after {:.2f} s; approach clip at x{:.2f} ({:.2f} s)", m_time - m_landPhaseSince, m_landRate.load(), m_landDur);
        } else if (in.jumpPressed) {
            CancelApproach(d, "Jump");
            return;
        } else if (m_time - m_landPhaseSince > 2.5f) {
            VanillaLanding(d, "the graph did not take FlyStop within 2.5 s");
            return;
        } else {
            if (m_time >= m_landSendAt) {
                landEvent = m_landGlide ? 1 : 2;
                m_landSendAt = m_time + 0.12f;
            }
            m_vel *= std::max(0.0f, 1.0f - 1.2f * dt);
            m_pos += m_vel * dt;
            m_pos.z = std::max(m_pos.z, m_landSpot.z + 40.0f);
        }
    }
    if (phase == 2) {
        if (in.jumpPressed && !(ev & 6)) {
            CancelApproach(d, "Jump");
            return;
        }
        m_landT += dt;
        const float T = m_landDur;
        const float s = clampf(m_landT / T, 0.0f, 1.0f);

        RE::NiPoint3 v0 = m_landV0;
        const float dist = (m_landSpot - m_landFrom).Length();
        if (const float vl = v0.Length(); vl * T > 2.5f * dist && vl > 1.0f) v0 *= 2.5f * dist / (vl * T);
        const RE::NiPoint3 v1{0.0f, 0.0f, -std::min(140.0f, dist / T)};
        const float s2 = s * s, s3 = s2 * s;
        RE::NiPoint3 np = m_landFrom * (2.0f * s3 - 3.0f * s2 + 1.0f) + v0 * ((s3 - 2.0f * s2 + s) * T) + m_landSpot * (-2.0f * s3 + 3.0f * s2) +
                          v1 * ((s3 - s2) * T);
        np.z = std::max(np.z, m_landSpot.z);
        m_vel = (np - m_pos) / dt;
        m_pos = np;
        if (ev & 6) {
            if (s < 0.9f) spdlog::warn("Landing: BeginLand came at {:.0f} % of the way down ({:.0f} above the spot)", s * 100.0f, m_pos.z - m_landSpot.z);
            phase = 3;
            m_landPhase = 3;
            m_landPhaseSince = m_time;
        } else if (m_landT > T + 0.5f && !m_landForced) {
            m_landForced = true;
            landEvent = 3;
        } else if (m_landT > T + 2.5f) {
            VanillaLanding(d, "no BeginLand from the graph");
            return;
        }
    }
    if (phase == 3) {
        m_pos = m_landSpot;
        m_vel = {};
        if ((ev & 4) || fly == RE::FLY_STATE::kNone) {
            FinishLanding(d, (ev & 4) ? "FlightLanded" : "engine fly state");
            return;
        }
        if (m_time - m_landPhaseSince > 1.5f) {
            FinishLanding(d, "no FlightLanded within 1.5 s of BeginLand");
            return;
        }
    }
    if (!StateFinite()) {
        Recover(d, "landing");
        return;
    }

    m_yawRate += (0.0f - m_yawRate) * smoothAlpha(dt, 0.1f);
    m_yaw = wrapPi(m_yaw + m_yawRate * dt);
    const float prevPitch = m_bodyPitchUp;
    m_bodyPitchUp += (0.0f - m_bodyPitchUp) * smoothAlpha(dt, 0.2f);
    m_pitchRate = (m_bodyPitchUp - prevPitch) / dt;
    m_bank += (0.0f - m_bank) * smoothAlpha(dt, 0.2f);
    m_gTurn = m_gPitch = 0.0f;
    WaterStep(d, dt, c);

    const float speed = m_vel.Length();
    std::lock_guard l(m_sharedMutex);
    m_packet.valid = true;
    m_packet.id = m_dragonID;
    m_packet.pos = m_pos;
    m_packet.vel = m_vel;
    m_packet.yaw = m_yaw;
    m_packet.angleX = -m_bodyPitchUp;
    m_packet.setPitch = c.pitchViaAngle;
    m_packet.speed = std::min(speed, 1200.0f);
    m_packet.targetSpeed = m_packet.speed;
    m_packet.turnDelta = 0.0f;
    m_packet.pitchDelta = 0.0f;
    m_packet.moveDir = speed > 50.0f ? m_vel / speed : RE::NiPoint3{};
    m_packet.hover = false;
    m_packet.driveGraph = c.driveGraph;
    m_packet.ccVel = c.charControllerVelocity;
    m_packet.update3D = c.update3DAfterMove;
    m_packet.early = c.earlyPlace;
    m_packet.forceCruise = false;
    m_packet.cruiseNudge = false;
    m_packet.ground = false;
    m_packet.landedCombat = false;
    m_packet.direction = 0.0f;
    m_packet.headTrackingOff = true;
    m_packet.headTrackingOn = false;
    m_packet.landing = true;
    if (landEvent) m_packet.landEvent = landEvent;
    m_shared.dragonID = m_dragonID;
    m_shared.steering = true;
    m_shared.controlEnabled = m_enabled.load();
    m_shared.mode = m_mode;
    m_shared.hovering = false;
    m_shared.bankRad = m_bank;
    m_shared.bodyPitchUpRad = m_bodyPitchUp;
    m_shared.yawRate = m_yawRate;
    m_shared.pitchRate = m_pitchRate;
    m_shared.aimValid = false;
    m_shared.breathMode = BreathMode::kNone;
    m_shared.speed = speed;
    m_shared.vel = m_vel;
    m_shared.setPos = m_pos;
    m_shared.waitingForTerrain = false;
}

void Flight::DismountTick(RE::Actor* d, RE::PlayerCharacter* pl) {
    if (m_dismountAskedAt < 0.0f || !d || !pl) return;
    const auto sit = pl->AsActorState()->GetSitSleepState();
    const float since = m_time - m_dismountAskedAt;
    if (m_dismountExit.load() || sit != RE::SIT_SLEEP_STATE::kIsSitting) {
        spdlog::info("Dismount under way {:.2f} s after the press ({} call(s) by the plugin; {})", since, m_dismountTries,
                     m_dismountExit.load() ? "the graph took pa_DragonMountExit" : "the rider is getting off");
        m_dismountAskedAt = -1.0f;
        m_dismountPending = false;
        return;
    }
    if (since > 6.0f) {
        const bool fighting = d->IsInCombat();
        spdlog::warn("Dismount did NOT start within 6 s ({} call(s)): dragon in combat={}, weapon drawn={}, at ({:.0f},{:.0f},{:.0f})", m_dismountTries, fighting,
                     d->AsActorState()->IsWeaponDrawn(), d->GetPosition().x, d->GetPosition().y, d->GetPosition().z);
        RE::SendHUDMessage::ShowHUDMessage(fighting ? "The dragon will not let you down while it is fighting here - move it, or try again"
                                       : "You cannot get off the dragon here - move it a little and try again");
        m_dismountAskedAt = -1.0f;
        m_dismountPending = false;
        m_landedDismounting = false;
        m_landedEquipSent = false;
        return;
    }
    if (m_time < m_dismountNextTry) return;
    m_dismountNextTry = m_time + 0.45f;
    const int n = ++m_dismountTries;
    SKSE::GetTaskInterface()->AddTask([this, dh = d->GetHandle(), n]() {
        auto a = dh.get();
        auto* p = RE::PlayerCharacter::GetSingleton();
        if (!a || !p || !m_dismountPending.load() || m_dismountExit.load()) return;
        const bool drawn = a->AsActorState()->IsWeaponDrawn();
        bool busy = false;
        a->GetGraphVariableBool("IsBusy", busy);

        const bool un = SendEvent(a.get(), "unequip");
        bool called = false, ok = false;
        if (!drawn || n >= 2) {
            called = true;
            ok = EngineDismount(p);
        }
        spdlog::info("Dismount call {}: dragon weapon drawn={} IsBusy={} in combat={}; 'unequip' {}; engine dismount {}", n, drawn, busy, a->IsInCombat(),
                     un ? "taken" : "refused", called ? (ok ? "-> started" : "-> refused") : "not yet");
    });
}

void Flight::RequestTakeOff(RE::Actor* d) {
    ClearGrab("take-off");
    m_mode = Mode::kTakingOff;
    m_modeSince = m_time;
    AllowFlying(d, true);
    CleanupMarker();
    spdlog::info("Take-off requested (allowFlying=1, package re-evaluated)");
}

void Flight::RestoreSkyFallers() {
    for (const auto& f : m_hiddenFallers) {
        if (auto a = f.handle.get()) {
            if (auto* r = a->Get3D(false)) {
                r->SetAppCulled(false);
            }
        }
    }
    m_hiddenFallers.clear();
    m_nextFallerScan = 0.0f;
}

void Flight::UpdateSkyFallers(RE::Actor* d, const Config& c) {
    if (!c.hideSkySpawnNPCs) {
        if (!m_hiddenFallers.empty()) RestoreSkyFallers();
        return;
    }

    for (const auto& f : m_hiddenFallers) {
        if (auto a = f.handle.get()) {
            if (auto* r = a->Get3D(false); r && !r->GetAppCulled()) r->SetAppCulled(true);
        }
    }

    if (m_time < m_nextFallerScan || (!m_hovering && m_time - m_hoverExitedAt >= 0.0f && m_time - m_hoverExitedAt < 1.8f)) return;
    m_nextFallerScan = m_time + 0.25f;
    auto* tes = RE::TES::GetSingleton();
    auto* pls = RE::ProcessLists::GetSingleton();
    if (!tes || !pls) return;

    enum class Ground { kNotLoaded, kStanding, kHigh };

    auto groundOf = [&](RE::Actor* a, float& a_agl) {
        const RE::NiPoint3 pos = a->GetPosition();
        if (!LoadedCellAt(pos)) return Ground::kNotLoaded;
        const auto floor = GroundHeight(a, pos);
        if (!floor) return Ground::kStanding;
        a_agl = pos.z - *floor;
        if (a_agl < 260.0f) return Ground::kStanding;

        if (auto surf = SurfaceUnder(a, pos, 80.0f, 12000.0f)) a_agl = std::min(a_agl, pos.z - *surf);
        return a_agl > 240.0f ? Ground::kHigh : Ground::kStanding;
    };
    auto belongsInTheAir = [](RE::Actor* a) {
        if (a->AsActorState()->GetFlyState() != RE::FLY_STATE::kNone) return true;
        RE::NiPointer<RE::Actor> mount;
        if (a->GetMount(mount) && mount && mount->AsActorState()->GetFlyState() != RE::FLY_STATE::kNone) return true;
        auto* race = a->GetRace();
        if (!race) return true;
        using F = RE::RACE_DATA::Flag;
        if (race->data.flags.any(F::kFlies)) return true;
        if (race->data.flags.any(F::kSwims) && !race->data.flags.any(F::kWalks)) return true;
        if (const char* edid = race->GetFormEditorID(); edid && *edid) {
            for (const char* kw : {"dragon", "bird", "hawk", "netch", "wisp", "moth", "butterfly", "bee", "dartwing", "torchbug",
                                   "gargoyle", "chaurusflyer", "fish"})
                if (ContainsICase(edid, kw)) {
                    if (std::strcmp(kw, "moth") == 0 && ContainsICase(edid, "mammoth")) continue;
                    return true;
                }
        }
        return false;
    };

    for (auto it = m_hiddenFallers.begin(); it != m_hiddenFallers.end();) {
        auto a = it->handle.get();
        auto* r = a ? a->Get3D(false) : nullptr;
        float agl = 0.0f;
        const Ground g = (a && r) ? groundOf(a.get(), agl) : Ground::kStanding;

        const bool down = g == Ground::kStanding || (g == Ground::kHigh && !a->IsInMidair() && m_time - it->since > 20.0f && agl < 700.0f);
        if (!a || !r || down || a->IsDead() || a->IsInRagdollState()) {
            if (r) r->SetAppCulled(false);
            if (a && ++m_fallersShown <= 60)
                spdlog::debug("Shown again after {:.1f} s: {} ({:08X}){}", m_time - it->since, a->GetName(), a->GetFormID(), r ? "" : " - its 3D is gone");
            it = m_hiddenFallers.erase(it);
        } else {
            ++it;
        }
    }

    auto scan = [&](const RE::BSTArray<RE::ActorHandle>& list) {
        for (const auto& h : list) {
            auto a = h.get();
            if (!a || a.get() == d || a->IsPlayerRef() || a->IsDead()) continue;
            auto* r = a->Get3D(false);
            if (!r || r->GetAppCulled()) continue;
            float agl = 0.0f;
            const Ground g = groundOf(a.get(), agl);
            if (g == Ground::kStanding) continue;
            if (a->IsInRagdollState() || belongsInTheAir(a.get())) continue;
            r->SetAppCulled(true);
            m_hiddenFallers.push_back({h, m_time});
            if (++m_fallersHidden <= 60) {
                const auto pos = a->GetPosition();
                spdlog::debug("Hidden until it stands on loaded ground: {} ({:08X}) at ({:.0f},{:.0f},{:.0f}) - {}", a->GetName(), a->GetFormID(),
                             pos.x, pos.y, pos.z,
                             g == Ground::kNotLoaded ? std::string("its cell is not attached yet") : std::format("{:.0f} units above the ground", agl));
            }
        }
    };
    scan(pls->highActorHandles);
    scan(pls->middleHighActorHandles);
    scan(pls->middleLowActorHandles);
}

void Flight::CleanupMarker() {
    if (auto m = m_marker.get()) {
        m->Disable();
        m->SetDelete(true);
    }
    m_marker = {};
}

void Flight::Trace(RE::Actor* d, const Config& c, bool force) {
    if (!c.debugLog || (!force && m_time < m_nextTrace)) return;
    m_nextTrace = m_time + c.logInterval;

    auto gf = [&](const char* n) {
        float v = -999.0f;
        d->GetGraphVariableFloat(n, v);
        return v;
    };
    auto gb = [&](const char* n) {
        bool v = false;
        d->GetGraphVariableBool(n, v);
        return v;
    };
    Packet p;
    {
        std::lock_guard l(m_sharedMutex);
        p = m_packet;
    }
    const auto pos = d->GetPosition();
    const auto g = GroundBelow(d, pos);

    RE::NiPoint3 off{};
    bool offOk = false;
    if (auto* pl = RE::PlayerCharacter::GetSingleton(); pl && d->Get3D(false)) {
        auto* saddle = SaddleOf(d->Get3D(false));
        if (saddle) {
            const RE::NiPoint3 dlt = pl->GetPosition() - saddle->world.translate;
            const float yaw = d->GetAngleZ();
            off = {dlt.x * std::cos(yaw) - dlt.y * std::sin(yaw), dlt.x * std::sin(yaw) + dlt.y * std::cos(yaw), dlt.z};
            offOk = true;
        }
    }
    spdlog::info(
        "[{:.2f}] {} fly={} wing={}{}{}{} shout={} | graph: Speed={:.0f} Target={:.0f} TSDamped={:.0f} TurnDelta={:.1f} "
        "TDDamped={:.1f} PitchDelta={:.1f} MoveDirZ={:.2f} FPBlend={:.2f} PathAngle={:.0f} | ours: spd={:.0f} tgt={:.0f} "
        "td={:.1f} pd={:.1f} hover={} |v|={:.0f} vz={:.0f} yaw={:.1f} yawRate={:.2f} bank={:.1f} pitch={:.1f} "
        "agl={:.0f} angX={:.1f} pending={} anim(calls={} drift={:.1f} thread={}) | graphHook(calls={} engTD={:.1f} "
        "engPD={:.1f} engTgt={:.0f}) rays(skipped={} layer={}) bones(sync={} anim={} of {}) walk={} gs={:.0f} | "
        "rider(ok={} right={:.0f} fwd={:.0f} up={:.0f} vdt={:.0f} early={} sit={}) nan={} cells(main={} workerSkips={}) | "
        "cell({:08X}) wingState={} air={:.2f} seat(offsetWrites={} riderToSaddleAtFrameEnd={:.1f} | since then: riderMoved={:.1f} saddleMoved={:.1f} gapAtFrameStart={:.1f}) tongue(jawToTip end={:.0f} start={:.0f}) edge={:.0f} offBones(frameEnd={} worst={:.0f} frameStart={} worst={:.0f}) skyCellFixes={} unloadedFor={:.1f} "
        "solid(hits={} lost={:.0f})",
        m_time, ModeName(m_mode), static_cast<int>(d->AsActorState()->GetFlyState()), gb("IsFlapping") ? "Flap" : "",
        gb("IsGliding") ? "Glide" : "", gb("IsFeathering") ? "Feather" : "", m_featherStop ? "+Stop" : "",
        gb("IsShouting"), gf("Speed"), gf("TargetSpeed"), gf("TargetSpeedDamped"), gf("TurnDelta"), gf("TurnDeltaDamped"),
        gf("PitchDelta"), gf("MoveDirZ"), gf("FlightPitchBlend"), gf("PathAngle"), p.speed, p.targetSpeed, p.turnDelta,
        p.pitchDelta, m_hovering, m_vel.Length(), m_vel.z, m_yaw / kDeg, m_yawRate, m_bank / kDeg, m_bodyPitchUp / kDeg,
        g ? pos.z - *g : -1.0f, d->GetAngleX() / kDeg, m_pending, g_animAfterUpdate.exchange(0) + g_animWithoutUpdate.exchange(0),
        m_maxDrift.exchange(0.0f), g_animThread.load(), m_graphHookCalls.exchange(0), m_engTurnDelta.load(),
        m_engPitchDelta.load(), m_engTargetSpeed.load(), g_raySkips.exchange(0), g_lastSkipLayer.load(), g_boneSync.load(),
        g_boneStale.load(), g_boneTotal.load(), m_groundEngaged.load(), m_groundSpeed, offOk, off.x, off.y, off.z,
        m_vel.Length() * m_lastDt, m_earlyPlaced,
        RE::PlayerCharacter::GetSingleton() ? static_cast<int>(RE::PlayerCharacter::GetSingleton()->AsActorState()->GetSitSleepState()) : -1,
        m_nanCount, m_mainCellMoves.exchange(0), m_workerCellSkips.exchange(0), d->GetParentCell() ? d->GetParentCell()->GetFormID() : 0u,
        m_wing == Wing::kFlap ? "flap" : (m_wing == Wing::kFeather ? "brake" : "glide"), m_air,
        m_glued.exchange(0), m_glueMax.exchange(0.0f), std::exchange(m_postRider, 0.0f), std::exchange(m_postSaddle, 0.0f), std::exchange(m_postGap, 0.0f),
        std::exchange(m_lateTongueMax, 0.0f), std::exchange(m_postTongue, 0.0f), m_edgeDist, std::exchange(m_offLate, 0),
        std::exchange(m_offLateMax, 0.0f), std::exchange(m_offStart, 0), std::exchange(m_offStartMax, 0.0f), m_skyCellFixes.exchange(0), m_unloadedT,
        std::exchange(m_solidHits, 0), std::exchange(m_solidLost, 0.0f));
    if (c.logProbe) {
        auto& fp = g_flameProbe;
        auto& wp = g_waterProbe;
        bool isMoving = false, isBusy = false, attackReady = false;
        d->GetGraphVariableBool("IsMoving", isMoving);
        d->GetGraphVariableBool("IsBusy", isBusy);
        d->GetGraphVariableBool("IsAttackReady", attackReady);
        int casterState = -1;
        if (auto* caster = d->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant)) casterState = static_cast<int>(caster->state.get());
        spdlog::info("[{:.2f}] test: breath(mode={} pulses={} ticks={} launches={} flames={} id={:08X} expIn={:.2f} living={:.1f} caster={} | want az={:.0f} el={:.0f} | "
                     "node Y az={:.0f} el={:.0f} Z az={:.0f} el={:.0f} | cloud az={:.0f} el={:.0f} dist={:.0f} n={} | young vel az={:.0f} el={:.0f} speed={:.0f} n={} | "
                     "systems={} worldSpace={}) water(over={:.0f} ripples={} splashes={} failed={}) smeared={} ground(IsMoving={} IsBusy={} IsAttackReady={}) hovering={} firstPerson={} "
                     "{} coneClamped={} inherit(n={} mouthSpeed={:.0f})",
                     m_time, static_cast<int>(m_breathMode), m_breathPulses, fp.ticks.exchange(0), fp.launches.exchange(0), fp.idChanges.exchange(0), fp.lastId.load(),
                     fp.expIn.load(), fp.living.load(), casterState, fp.wantAz.load(), fp.wantEl.load(), fp.nodeYAz.load(), fp.nodeYEl.load(), fp.nodeZAz.load(),
                     fp.nodeZEl.load(), fp.cloudAz.load(), fp.cloudEl.load(), fp.cloudDist.load(), fp.particles.exchange(0), fp.velAz.load(), fp.velEl.load(),
                     fp.velSpeed.load(), fp.young.exchange(0), fp.systems.load(), fp.worldSpace.load(), wp.overWater.exchange(-99999.0f), wp.ripples.exchange(0),
                     wp.splashes.exchange(0), wp.splashFailed.exchange(0), fp.smeared.exchange(0), isMoving, isBusy, attackReady, m_hovering, m_firstPerson.load(),
                     hooks::TakeBreathMouthProbe(), fp.coneClamped.exchange(0), fp.inherited.exchange(0), fp.mouthSpeed.load());
    }

    const SeatProbe pr = std::exchange(m_probe, {});
    spdlog::info("[{:.2f}] frame: riderOffSaddleBeforeDraw(max={:.1f} mean={:.1f} turnedDeg={:.1f} n={}) latched={} | rightAfterPlayerUpdate(riderOff={:.1f}) "
                 "saddleMoved(playerUpdateToDraw={:.1f} duringDraw={:.1f} afterDraw={:.1f}) riderMovedDuringDraw={:.1f} endOfFrameGap={:.1f} flownPerFrame={:.0f} | "
                 "gear(known={} held={} worstSwing={:.1f}) | worldNotDrawn(total={} inARow={}) | worstFrameMs={:.0f} beyondLoaded={:.0f} inSky={} skyMoves={} "
                 "grid(leads={} given=({},{}) engineHad=({},{})) | motion(stamped={} gameValueWasOff={} worstOff={:.0f}) gearRewrittenDuringDraw={}",
                 m_time, pr.gapMax, pr.n ? pr.gapSum / static_cast<float>(pr.n) : 0.0f, pr.rotMax, pr.n, pr.latched, pr.afterPlayerGap, pr.saddleSincePlayer,
                 pr.saddleInDraw, pr.saddleAfterDraw, pr.riderInDraw, pr.lateGap, m_vel.Length() * m_lastDt, m_gearKnown, std::exchange(m_gearHeld, 0),
                 std::exchange(m_gearDevMax, 0.0f), frame::SkippedTotal(), frame::SkippedInARow(), std::exchange(m_frameMsMax, 0.0f), m_outDist, m_inSky,
                 m_skyMoves, std::exchange(m_gridLeads, 0), static_cast<int>(std::floor(m_gridGiven.x / 4096.0f)), static_cast<int>(std::floor(m_gridGiven.y / 4096.0f)),
                 static_cast<int>(std::floor(m_gridEngine.x / 4096.0f)), static_cast<int>(std::floor(m_gridEngine.y / 4096.0f)), std::exchange(m_prevStamped, 0),
                 std::exchange(m_prevOff, 0), std::exchange(m_prevOffMax, 0.0f), std::exchange(m_gearDirtyAfterDraw, 0));
    if (c.frameProbe) {
        std::vector<std::pair<std::string, Cen>> top(m_census.begin(), m_census.end());
        std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.second.n != b.second.n ? a.second.n > b.second.n : a.second.pos > b.second.pos; });
        std::string names;
        for (std::size_t k = 0; k < top.size() && k < 16; ++k)
            names += std::format("{}{} x{} ({:.2f} u, {:.2f} deg)", k ? "; " : "", top[k].first, top[k].second.n, top[k].second.pos, top[k].second.rot * 57.3f);
        const Mark m0 = std::exchange(m_marks[0], {}), m1 = std::exchange(m_marks[1], {}), m2 = std::exchange(m_marks[2], {});
        const float n = m_scrN ? static_cast<float>(m_scrN) : 1.0f;
        spdlog::info("[{:.2f}] probe: sceneMovedSinceBeforeDraw(atShadowCullEnd saddle={:.1f} rider={:.1f} | atEvent6 saddle={:.1f} rider={:.1f} | atWorldDrawEnd saddle={:.1f} rider={:.1f}) "
                     "riderNodesAtWorldDrawEnd(previousChanged={} worst={:.1f} worldChanged={} of {}) | riderOnScreen(stepPx mean={:.1f} max={:.1f} n={}) "
                     "riderInCameraSpace(step mean={:.1f} max={:.1f}) cameraMovedAfterPreRender={:.1f} camFollow(mode={} shift mean={:.1f} max={:.1f}) | "
                     "rewrittenSinceLastDraw(bones={} otherNodes={}: {})",
                     m_time, m0.saddle, m0.rider, m1.saddle, m1.rider, m2.saddle, m2.rider, m2.prevChanged, m2.prevWorst, m2.worldChanged, m2.checked,
                     m_scrStepSum / n, m_scrStepMax, m_scrN, m_camRelStepSum / n, m_camRelStepMax, m_camMovedAfterPre, c.camFollow,
                     m_camShiftN ? m_camShiftSum / static_cast<float>(m_camShiftN) : 0.0f, m_camShiftMax, m_censusBones, top.size(), names);
        m_camShiftSum = m_camShiftMax = 0.0f;
        m_camShiftN = 0;
        m_scrStepSum = m_scrStepMax = m_camRelStepSum = m_camRelStepMax = m_camMovedAfterPre = 0.0f;
        m_scrN = 0;
        m_census.clear();
        m_censusBones = 0;
    }
}

}
