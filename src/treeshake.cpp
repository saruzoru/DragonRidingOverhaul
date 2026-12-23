// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "treeshake.h"

#include "flight.h"

#include <functional>
#include <unordered_map>

namespace df::treeshake {
namespace {
struct Tree {
    RE::ObjectRefHandle ref;
    RE::NiPointer<RE::NiAVObject> obj;
    RE::NiTransform rest{};
    RE::NiPoint3 base{};
    float ground = 0.0f;
    float tx = 0.0f, ty = 0.0f;
    float vx = 0.0f, vy = 0.0f;
    float drive = 0.0f;
    float dx = 0.0f, dy = 0.0f;
    float phase = 0.0f;
    float gust = 0.0f, gust2 = 0.0f;
    float chaosT = 0.0f;
    float idle = 0.0f;
    float hit = 0.0f;
    float hitPeak = 0.0f;
    float hx = 0.0f, hy = 0.0f;
    bool loggedLean = false;
    float watch = 0.0f, watchNext = 0.0f;
};
int g_leanLogged = 0;

auto& g_trees = *new std::unordered_map<RE::FormID, Tree>();
float g_scanIn = 0.0f;
int g_logged = 0;

struct Candidate {
    RE::ObjectRefHandle ref;
    RE::NiPointer<RE::NiAVObject> obj;
    RE::NiPoint3 base{};
    float radius = 0.0f;
    float zMin = 0.0f, zMax = 0.0f;
    float dist2 = 0.0f;
};
auto& g_candidates = *new std::vector<Candidate>();
int g_hitLogged = 0;
int g_watched = 0;

bool IsTree(RE::TESObjectREFR& r) {
    auto* base = r.GetBaseObject();
    if (!base || (base->GetFormType() != RE::FormType::Tree && base->GetFormType() != RE::FormType::Static)) return false;
    auto* model = base->As<RE::TESModel>();
    const char* path = model ? model->GetModel() : nullptr;
    if (!path) return false;
    std::string low = path;
    for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (low.find("trees\\") == std::string::npos) return false;
    const auto slash = low.find_last_of('\\');
    const std::string file = slash == std::string::npos ? low : low.substr(slash + 1);
    for (const char* bad : {"lod", "stump", "log", "root", "pile", "branch", "fallen", "trunk", "driftwood", "dead"}) {
        if (file.find(bad) != std::string::npos) return false;
    }
    if (file.find("tree") != std::string::npos) return true;

    auto* bound = base->As<RE::TESBoundObject>();
    if (!bound) return false;
    const float height = static_cast<float>(bound->boundData.boundMax.z - bound->boundData.boundMin.z) * r.GetScale();
    return height >= 400.0f;
}

RE::NiMatrix3 AxisAngle(const RE::NiPoint3& a, float ang) {
    const float c = std::cos(ang), s = std::sin(ang), t = 1.0f - c;
    RE::NiMatrix3 m{};
    m.entry[0][0] = t * a.x * a.x + c;       m.entry[0][1] = t * a.x * a.y - s * a.z; m.entry[0][2] = t * a.x * a.z + s * a.y;
    m.entry[1][0] = t * a.x * a.y + s * a.z; m.entry[1][1] = t * a.y * a.y + c;       m.entry[1][2] = t * a.y * a.z - s * a.x;
    m.entry[2][0] = t * a.x * a.z - s * a.y; m.entry[2][1] = t * a.y * a.z + s * a.x; m.entry[2][2] = t * a.z * a.z + c;
    return m;
}

RE::NiMatrix3 Mul(const RE::NiMatrix3& a, const RE::NiMatrix3& b) {
    RE::NiMatrix3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.entry[i][j] = a.entry[i][0] * b.entry[0][j] + a.entry[i][1] * b.entry[1][j] + a.entry[i][2] * b.entry[2][j];
    return r;
}

RE::NiPoint3 TApply(const RE::NiMatrix3& m, const RE::NiPoint3& v) {
    return {m.entry[0][0] * v.x + m.entry[1][0] * v.y + m.entry[2][0] * v.z, m.entry[0][1] * v.x + m.entry[1][1] * v.y + m.entry[2][1] * v.z,
            m.entry[0][2] * v.x + m.entry[1][2] * v.y + m.entry[2][2] * v.z};
}

void PutBack(Tree& t) {
    auto r = t.ref.get();
    if (!t.obj || !r || r->Get3D() != t.obj.get()) return;
    t.obj->local = t.rest;
    RE::NiUpdateData ud{};
    t.obj->Update(ud);
}

struct ScanStats {
    int cells = 0, objects = 0, trees = 0, treeFolder = 0;
    std::string rejected;
};

template <class F>
void ForEachDrawnObjectNear(const RE::NiPoint3& p, float radius, ScanStats& st, F&& f) {
    auto* tes = RE::TES::GetSingleton();
    auto* grid = tes ? tes->gridCells : nullptr;
    if (!grid || tes->interiorCell) return;
    const std::uint32_t len = grid->length;
    std::function<void(RE::NiAVObject*, int)> walk = [&](RE::NiAVObject* o, int depth) {
        if (!o || depth > 8) return;
        if (auto* ref = o->GetUserData(); ref && depth > 0 && ref->Get3D() == o) {
            ++st.objects;
            f(*ref, o);
            return;
        }
        if (auto* n = o->AsNode()) {
            for (auto& ch : n->GetChildren()) walk(ch.get(), depth + 1);
        }
    };
    for (std::uint32_t x = 0; x < len; ++x) {
        for (std::uint32_t y = 0; y < len; ++y) {
            auto* cell = grid->GetCell(x, y);
            if (!cell || !cell->IsAttached()) continue;
            auto* ext = cell->GetCoordinates();
            if (!ext) continue;
            const float wx = static_cast<float>(ext->cellX) * 4096.0f, wy = static_cast<float>(ext->cellY) * 4096.0f;
            if (wx > p.x + radius || wx + 4096.0f < p.x - radius || wy > p.y + radius || wy + 4096.0f < p.y - radius) continue;
            auto* ld = cell->GetRuntimeData().loadedData;
            if (!ld || !ld->cell3D) continue;
            ++st.cells;
            walk(ld->cell3D.get(), 0);
        }
    }
}

Tree* Track(RE::TESObjectREFR& r, RE::NiAVObject* obj, float dist, float above) {
    const RE::NiPoint3 tp = r.GetPosition();
    auto it = g_trees.find(r.GetFormID());
    if (it == g_trees.end()) {
        if (g_trees.size() >= 64) {
            auto still = g_trees.end();
            float least = 1e9f;
            for (auto i2 = g_trees.begin(); i2 != g_trees.end(); ++i2) {
                const Tree& o = i2->second;
                const float m = std::hypot(o.tx, o.ty) + 0.1f * std::hypot(o.vx, o.vy) + o.drive;
                if (m < least) {
                    least = m;
                    still = i2;
                }
            }
            if (still == g_trees.end() || still->second.drive > 0.05f || still->second.hitPeak > 0.05f) return nullptr;
            PutBack(still->second);
            g_trees.erase(still);
        }
        Tree t;
        t.ref = r.CreateRefHandle();
        t.obj = RE::NiPointer<RE::NiAVObject>(obj);
        t.rest = obj->local;
        t.base = tp;

        if (float land = 0.0f; RE::TES::GetSingleton() && RE::TES::GetSingleton()->GetLandHeight(tp, land) && land > tp.z - 60.0f && land < tp.z + 400.0f) {
            t.ground = land - tp.z;
        }
        t.phase = static_cast<float>(r.GetFormID() % 628) * 0.01f;
        t.gust = static_cast<float>((r.GetFormID() >> 3) % 628) * 0.01f;
        t.gust2 = static_cast<float>((r.GetFormID() >> 7) % 628) * 0.01f;
        it = g_trees.emplace(r.GetFormID(), t).first;
        if (g_logged < 3) {
            ++g_logged;
            auto* model = r.GetBaseObject() ? r.GetBaseObject()->As<RE::TESModel>() : nullptr;
            spdlog::info("Tree shake: '{}' ({:08X}) {:.0f} units from the dragon, {:.0f} below it", model && model->GetModel() ? model->GetModel() : "?",
                         r.GetFormID(), dist, above);
        }
    }
    return &it->second;
}

void Scan(RE::Actor* d, const RE::NiPoint3& vel, const Config& c, bool a_downwash) {
    g_candidates.clear();
    if (!d) return;
    const RE::NiPoint3 dp = d->GetPosition();
    const float reach = clampf(c.treeShakeRadius, 100.0f, 4000.0f);
    const float speed = vel.Length();
    const float speedK = clampf(speed / 1500.0f, 0.25f, 1.6f);
    ScanStats st;
    ForEachDrawnObjectNear(dp, c.treeShakeBody ? std::max(reach + 200.0f, 2600.0f) : reach + 200.0f, st, [&](RE::TESObjectREFR& r, RE::NiAVObject* obj) {
        if (!IsTree(r)) {
            if (auto* base = r.GetBaseObject(); base && st.rejected.size() < 160) {
                auto* model = base->As<RE::TESModel>();
                const char* path = model ? model->GetModel() : nullptr;
                if (path) {
                    std::string low = path;
                    for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    if (low.find("trees\\") != std::string::npos) {
                        ++st.treeFolder;
                        st.rejected += std::format("{}{}", st.rejected.empty() ? "" : ", ", low.substr(low.find_last_of('\\') + 1));
                    }
                }
            }
            return;
        }
        ++st.trees;
        const RE::NiPoint3 tp = r.GetPosition();
        const float hx = tp.x - dp.x, hy = tp.y - dp.y;
        const float dist = std::hypot(hx, hy);
        const float above = dp.z - tp.z;
        if (c.treeShakeBody && dist < 2600.0f && g_candidates.size() < 160) {
            Candidate k;
            k.ref = r.CreateRefHandle();
            k.obj = RE::NiPointer<RE::NiAVObject>(obj);
            k.base = tp;
            k.dist2 = dist * dist;
            const float sc = r.GetScale();
            if (auto* bound = r.GetBaseObject() ? r.GetBaseObject()->As<RE::TESBoundObject>() : nullptr) {
                const auto& bd = bound->boundData;
                const float ex = static_cast<float>(bd.boundMax.x - bd.boundMin.x) * sc, ey = static_cast<float>(bd.boundMax.y - bd.boundMin.y) * sc;
                k.radius = clampf(0.3f * 0.5f * (ex + ey), 50.0f, 420.0f);
                k.zMin = tp.z + static_cast<float>(bd.boundMin.z) * sc;
                k.zMax = tp.z + static_cast<float>(bd.boundMax.z) * sc;
            } else {
                k.radius = 120.0f;
                k.zMin = tp.z;
                k.zMax = tp.z + 1000.0f;
            }
            if (k.zMax - k.zMin < 200.0f) k.zMax = k.zMin + 200.0f;
            g_candidates.push_back(std::move(k));
        }
        if (!a_downwash) return;
        if (dist > reach || above < -300.0f || above > c.treeShakeMaxHeight) return;
        Tree* tp2 = Track(r, obj, dist, above);
        if (!tp2) return;
        Tree& t = *tp2;
        if (t.obj.get() != obj) return;

        const float closeK = 1.0f - dist / reach;
        const float lowK = 1.0f - clampf((above - 300.0f) / std::max(1.0f, c.treeShakeMaxHeight - 300.0f), 0.0f, 1.0f);
        const float k = closeK * closeK * lowK * speedK;
        float ux = hx, uy = hy;
        if (dist < 60.0f) {
            const float vs = std::hypot(vel.x, vel.y);
            ux = vs > 1.0f ? -vel.y / vs : 1.0f;
            uy = vs > 1.0f ? vel.x / vs : 0.0f;
        } else {
            ux /= dist;
            uy /= dist;
        }
        t.drive = std::max(t.drive, k);
        t.dx = ux;
        t.dy = uy;
    });
    static int s_logged = 0;
    static double s_next = 0.0;
    const double now = FxClock();
    if (s_logged < 8 && now >= s_next && (st.trees > 0 || st.objects > 0)) {
        ++s_logged;
        s_next = now + 4.0;
        spdlog::info("Tree scan: {} cells, {} objects within {:.0f} of the dragon, {} trees taken, {} moving; in a trees folder but not taken: {} ({})",
                     st.cells, st.objects, reach + 200.0f, st.trees, g_trees.size(), st.treeFolder, st.rejected.empty() ? "-" : st.rejected);
    }
}

struct BodyPoint {
    const char* name;
    float radius;
};
constexpr BodyPoint kBody[] = {{"NPC Head", 110.0f},     {"NPC Neck2", 110.0f},    {"NPC Neck4", 110.0f},    {"NPC Spine1", 200.0f},
                               {"NPC Spine2", 230.0f},   {"NPC Spine3", 220.0f},   {"NPC Pelvis", 200.0f},   {"NPC Tail2", 130.0f},
                               {"NPC Tail4", 110.0f},    {"NPC Tail6", 90.0f},     {"NPC Tail8", 70.0f},     {"NPC LLegCalf", 90.0f},
                               {"NPC RLegCalf", 90.0f},  {"NPC LLegFoot", 80.0f},  {"NPC RLegFoot", 80.0f},  {"NPC LHand", 90.0f},
                               {"NPC RHand", 90.0f},     {"NPC LForearm2", 90.0f}, {"NPC RForearm2", 90.0f}};
constexpr std::size_t kBodyN = std::size(kBody);
std::array<RE::NiPoint3, kBodyN> g_prevPts{};
std::array<bool, kBodyN> g_prevOk{};
RE::FormID g_prevDragon = 0;

void BodyContact(RE::Actor* d, float dt, const Config& c) {
    auto* root = d->Get3D(false);
    if (!root || g_candidates.empty()) {
        g_prevOk.fill(false);
        return;
    }
    if (g_prevDragon != d->GetFormID()) {
        g_prevDragon = d->GetFormID();
        g_prevOk.fill(false);
    }
    const float scale = clampf(d->GetScale(), 0.3f, 4.0f);
    std::array<RE::NiPoint3, kBodyN> pts{}, vel{};
    std::array<bool, kBodyN> ok{};
    for (std::size_t i = 0; i < kBodyN; ++i) {
        auto* n = root->GetObjectByName(RE::BSFixedString(kBody[i].name));
        if (!n) continue;
        pts[i] = n->world.translate;
        ok[i] = true;
        if (g_prevOk[i] && dt > 0.0f) {
            vel[i] = (pts[i] - g_prevPts[i]) / dt;
            if (vel[i].Length() > 20000.0f) vel[i] = {};
        }
    }
    g_prevPts = pts;
    g_prevOk = ok;
    const float strength = clampf(c.treeShakeBodyStrength, 0.0f, 3.0f);
    const float bodyMax = clampf(c.treeShakeBodyMaxDeg, 0.5f, 30.0f) * kDeg;
    const RE::NiPoint3 dp = d->GetPosition();
    for (auto& k : g_candidates) {
        auto r = k.ref.get();
        if (!r || !k.obj || r->Get3D() != k.obj.get()) continue;
        float best = 0.0f, bx = 0.0f, by = 0.0f;
        std::size_t bestI = 0;
        for (std::size_t i = 0; i < kBodyN; ++i) {
            if (!ok[i]) continue;
            const float br = kBody[i].radius * scale;
            const RE::NiPoint3& p = pts[i];
            if (p.z < k.zMin - br || p.z > k.zMax + br) continue;
            const float ox = k.base.x - p.x, oy = k.base.y - p.y;
            const float hd = std::hypot(ox, oy);
            const float lim = k.radius + br;
            if (hd >= lim) continue;
            const float pen = 1.0f - hd / lim;
            const float hk = clampf((p.z - k.zMin) / std::max(1.0f, k.zMax - k.zMin), 0.15f, 1.0f);
            const float pvs = std::hypot(vel[i].x, vel[i].y);
            const float spdK = clampf(0.35f + pvs / 1500.0f, 0.35f, 1.6f);
            const float contact = std::min(1.0f, pen * hk * spdK);
            if (contact <= best) continue;
            best = contact;
            bestI = i;

            float ux = hd > 1.0f ? ox / hd : 0.0f, uy = hd > 1.0f ? oy / hd : 0.0f;
            const float along = std::min(1.0f, pvs / 800.0f);
            if (pvs > 1.0f) {
                ux = 0.6f * ux + along * vel[i].x / pvs;
                uy = 0.6f * uy + along * vel[i].y / pvs;
            }
            const float ul = std::hypot(ux, uy);
            if (ul < 1e-3f) {
                ux = 1.0f;
                uy = 0.0f;
            } else {
                ux /= ul;
                uy /= ul;
            }
            bx = ux;
            by = uy;
        }
        if (best <= 0.0f) continue;
        const float dist = std::hypot(k.base.x - dp.x, k.base.y - dp.y);
        Tree* tp = Track(*r, k.obj.get(), dist, dp.z - k.base.z);
        if (!tp || tp->obj.get() != k.obj.get()) continue;
        Tree& t = *tp;
        const float hitNow = clampf(best * strength, 0.0f, 1.0f);
        const bool onset = t.hit < 0.1f && hitNow >= 0.1f;
        t.hit = std::max(t.hit, hitNow);
        t.hitPeak = std::max(t.hitPeak, t.hit);
        t.hx = bx;
        t.hy = by;
        if (onset) {
            t.vx += bx * bodyMax * hitNow * 9.0f;
            t.vy += by * bodyMax * hitNow * 9.0f;
            if (t.watch <= 0.0f && g_watched < 40) {
                ++g_watched;
                t.watch = 3.0f;
                t.watchNext = 0.0f;
            }
        }
        if (g_hitLogged < 6 && onset) {
            ++g_hitLogged;
            spdlog::info("Tree shake: '{}' hit by the dragon's {} (contact {:.2f})", k.obj->name.c_str() ? k.obj->name.c_str() : "?",
                         kBody[bestI].name, hitNow);
        }
    }
}

void Watch(Tree& t, RE::FormID id, float dt) {
    if (t.watch <= 0.0f) return;
    t.watch -= dt;
    t.watchNext -= dt;
    if (t.watchNext > 0.0f) return;
    t.watchNext = 0.25f;
    int shapes = 0, culled = 0, triangles = 0;
    float reach = 0.0f;
    std::function<void(RE::NiAVObject*, bool, int)> walk = [&](RE::NiAVObject* o, bool hidden, int depth) {
        if (!o || depth > 12) return;
        hidden = hidden || o->GetAppCulled();
        if (auto* s = o->AsTriShape()) {
            ++shapes;
            if (hidden) ++culled;
            else triangles += s->GetTrishapeRuntimeData().triangleCount;
            reach = std::max(reach, (o->worldBound.center - t.base).Length());
        } else if (auto* n = o->AsNode()) {
            for (auto& ch : n->GetChildren()) walk(ch.get(), hidden, depth + 1);
        }
    };
    walk(t.obj.get(), false, 0);
    const auto& b = t.obj->worldBound;
    auto* fade = t.obj->AsFadeNode();
    const auto* f = fade ? &fade->GetRuntimeData() : nullptr;
    spdlog::debug("Hit tree {:08X}: lean {:.1f} deg | {} shapes, {} hidden, {} triangles shown | bound {:.0f} from its base, radius {:.0f}, shapes up to {:.0f} | "
                  "fade {:.2f} / {:.2f}, drawn {}, lod {:02X} {:02X}, flags {:08X}, parent {}",
                  id, std::hypot(t.tx, t.ty) / kDeg, shapes, culled, triangles, (b.center - t.base).Length(), b.radius, reach, f ? f->currentFade : -1.0f,
                  t.obj->GetFadeAmount(), f ? f->unk13C : 0u, f ? f->unk152 : 0, f ? f->unk153 : 0, t.obj->GetFlags().underlying(), t.obj->parent ? "yes" : "NO");
}

}

std::size_t Count() { return g_trees.size(); }

void RestoreAll() {
    for (auto& [id, t] : g_trees) PutBack(t);
    g_trees.clear();
    g_candidates.clear();
    g_prevOk.fill(false);
}

void Update(RE::Actor* a_dragon, bool a_airborne, const RE::NiPoint3& a_vel, float a_dt, const Config& c, bool a_allowScan) {
    if (!c.treeShake) {
        if (!g_trees.empty()) RestoreAll();
        return;
    }
    const float dt = clampf(a_dt, 0.0f, 0.1f);
    if (dt <= 0.0f) return;
    if (a_dragon) {
        g_scanIn -= dt;
        if (g_scanIn <= 0.0f && a_allowScan) {
            g_scanIn = 0.15f;
            for (auto& [id, t] : g_trees) t.drive *= 0.0f;
            Scan(a_dragon, a_vel, c, a_airborne);
        }
        if (c.treeShakeBody) BodyContact(a_dragon, dt, c);
    } else if (!g_candidates.empty()) {
        g_candidates.clear();
        g_prevOk.fill(false);
    }
    if (g_trees.empty()) return;
    const float maxTilt = clampf(c.treeShakeMaxDeg, 0.5f, 20.0f) * kDeg;
    const float strength = clampf(c.treeShakeStrength, 0.0f, 5.0f);

    constexpr float kStiff = 90.0f, kDamp = 1.5f;
    const float buffet = clampf(c.treeShakeGust, 0.0f, 2.0f);
    const float bodyMax = std::max(maxTilt, clampf(c.treeShakeBodyMaxDeg, 0.5f, 30.0f) * kDeg);
    RE::NiUpdateData ud{};
    for (auto it = g_trees.begin(); it != g_trees.end();) {
        Tree& t = it->second;
        auto r = t.ref.get();
        if (!r || !t.obj || r->Get3D() != t.obj.get()) {
            it = g_trees.erase(it);
            continue;
        }

        const float push01 = clampf(t.drive * strength, 0.0f, 1.0f);
        t.gust += dt * 2.0f * kPi * 3.1f;
        t.gust2 += dt * 2.0f * kPi * 7.3f;
        if (t.gust > 2.0f * kPi) t.gust -= 2.0f * kPi;
        if (t.gust2 > 2.0f * kPi) t.gust2 -= 2.0f * kPi;
        const float pulse = 1.0f + buffet * (0.35f * std::sin(t.gust) + 0.2f * std::sin(t.gust2));
        const float side = buffet * 0.18f * std::sin(t.gust * 1.37f + 1.1f);
        const float pushTo = maxTilt * push01 * pulse;
        const float sideTo = maxTilt * push01 * side;
        const float hitTo = bodyMax * clampf(t.hit, 0.0f, 1.0f);
        float ax = kStiff * (t.dx * pushTo - t.dy * sideTo + t.hx * hitTo - t.tx) - kDamp * t.vx;
        float ay = kStiff * (t.dy * pushTo + t.dx * sideTo + t.hy * hitTo - t.ty) - kDamp * t.vy;
        {
            t.chaosT += dt;

            const float swing = clampf(std::hypot(t.tx, t.ty) / maxTilt + std::hypot(t.vx, t.vy) / (maxTilt * 9.5f), 0.0f, 1.0f);
            const float k = kStiff * maxTilt * 0.22f * buffet * (push01 + 0.35f * swing * swing);
            ax += k * (std::sin(t.chaosT * 5.3f + t.gust2) + 0.6f * std::sin(t.chaosT * 11.9f + 1.7f));
            ay += k * (std::sin(t.chaosT * 4.1f + 2.3f) + 0.6f * std::sin(t.chaosT * 9.7f + t.gust2 * 0.5f));
        }
        t.vx += ax * dt;
        t.vy += ay * dt;
        t.tx += t.vx * dt;
        t.ty += t.vy * dt;
        float len = std::hypot(t.tx, t.ty);
        const float limit = maxTilt + (bodyMax - maxTilt) * clampf(t.hitPeak, 0.0f, 1.0f);
        if (len > limit) {
            t.tx *= limit / len;
            t.ty *= limit / len;
            len = limit;
        }
        t.drive *= std::exp(-dt * 4.0f);
        t.hit *= std::exp(-dt * 8.0f);
        t.hitPeak *= std::exp(-dt * 0.7f);

        if (t.drive < 0.01f && t.hit < 0.01f && len < 0.0005f && std::hypot(t.vx, t.vy) < 0.002f) {
            t.idle += dt;
            if (t.idle > 0.3f) {
                PutBack(t);
                it = g_trees.erase(it);
                continue;
            }
        } else {
            t.idle = 0.0f;
        }

        t.phase += dt * 2.0f * kPi * 9.0f;
        if (t.phase > 2.0f * kPi) t.phase -= 2.0f * kPi;
        const float speedNow = std::hypot(t.vx, t.vy);
        const float shiver = std::min(0.026f, (0.02f * push01 + speedNow * 0.05f) * buffet) * std::sin(t.phase);
        float tx = t.tx + t.dx * shiver, ty = t.ty + t.dy * shiver;
        const float ang = std::hypot(tx, ty);
        if (ang > 1e-5f) {
            RE::NiPoint3 axis{-ty / ang, tx / ang, 0.0f}, foot{0.0f, 0.0f, t.ground};
            if (auto* par = t.obj->parent) {
                axis = TApply(par->world.rotate, axis);
                foot = TApply(par->world.rotate, foot);
                if (par->world.scale > 0.001f) foot = foot / par->world.scale;
            }
            const RE::NiMatrix3 turn = AxisAngle(axis, ang);
            t.obj->local.rotate = Mul(turn, t.rest.rotate);
            t.obj->local.translate = t.rest.translate + foot - turn * foot;
        } else {
            t.obj->local.rotate = t.rest.rotate;
            t.obj->local.translate = t.rest.translate;
        }
        t.obj->Update(ud);
        Watch(t, it->first, dt);
        if (!t.loggedLean && g_leanLogged < 3 && ang > 3.0f * kDeg) {
            t.loggedLean = true;
            ++g_leanLogged;
            const auto& m = t.obj->world.rotate;
            spdlog::info("Tree shake: '{}' leans {:.1f} deg (its up axis is now {:.1f} deg off vertical), ground {:.0f} above its origin",
                         t.obj->name.c_str(), ang / kDeg, std::atan2(std::hypot(m.entry[0][2], m.entry[1][2]), m.entry[2][2]) / kDeg, t.ground);
        }
        ++it;
    }
}

}
