// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "flight.h"

#include <optional>
#include "hooks.h"
#include "smp.h"

#include "frame.h"
#include "globals.h"
#include "probe.h"
#include "sound.h"
#include "voice.h"
#include "audio.h"
#include "perf.h"
#include "treeshake.h"
#include "wake.h"

#include <cstring>
#include <functional>

namespace df {
namespace {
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
M3 MAxis(const RE::NiPoint3& axis, float rad) {
    const float len = axis.Length();
    if (len < 1e-6f) {
        M3 id{};
        id.entry[0][0] = id.entry[1][1] = id.entry[2][2] = 1.0f;
        return id;
    }
    const float ux = axis.x / len, uy = axis.y / len, uz = axis.z / len;
    const float c = std::cos(rad), s = std::sin(rad), t = 1.0f - c;
    M3 m{};
    m.entry[0][0] = c + ux * ux * t;      m.entry[0][1] = ux * uy * t - uz * s; m.entry[0][2] = ux * uz * t + uy * s;
    m.entry[1][0] = uy * ux * t + uz * s; m.entry[1][1] = c + uy * uy * t;      m.entry[1][2] = uy * uz * t - ux * s;
    m.entry[2][0] = uz * ux * t - uy * s; m.entry[2][1] = uz * uy * t + ux * s; m.entry[2][2] = c + uz * uz * t;
    return m;
}
bool MFinite(const RE::NiTransform& t) {
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            if (!std::isfinite(t.rotate.entry[i][j])) return false;
    return Finite(t.translate) && std::isfinite(t.scale);
}

float AngleDeg(const M3& a, const M3& b) {
    float tr = 0.0f;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) tr += a.entry[i][j] * b.entry[i][j];
    return std::acos(clampf((tr - 1.0f) * 0.5f, -1.0f, 1.0f)) / kDeg;
}

void Apart(const RE::NiTransform& a, const RE::NiTransform& b, float& pos, float& rot) {
    pos = (a.translate - b.translate).Length();
    rot = 0.0f;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) rot = std::max(rot, std::fabs(a.rotate.entry[i][j] - b.rotate.entry[i][j]));
}

void MoveSubtree(RE::NiAVObject* o, const M3& D, const RE::NiPoint3& from, const RE::NiPoint3& to, int depth) {
    if (!o || depth > 200) return;
    o->world.rotate = MMul(D, o->world.rotate);
    o->world.translate = to + MV(D, o->world.translate - from);
    o->worldBound.center = to + MV(D, o->worldBound.center - from);
    if (auto* n = o->AsNode())
        for (auto& c : n->GetChildren()) MoveSubtree(c.get(), D, from, to, depth + 1);
}

void CollectMov(RE::NiAVObject* o, std::vector<RE::NiAVObject*>& out, int depth) {
    if (!o || depth > 200 || out.size() >= 96) return;
    if (!o->name.empty() && std::string_view(o->name.c_str()).rfind("MOV ", 0) == 0) out.push_back(o);
    if (auto* n = o->AsNode())
        for (auto& c : n->GetChildren()) CollectMov(c.get(), out, depth + 1);
}

void MoveRefToCell(RE::TESObjectCELL* cell, RE::TESObjectREFR* ref) {
    static const REL::Relocation<void (*)(RE::TESObjectCELL*, RE::TESObjectREFR*, bool)> fn{RELOCATION_ID(19000, 19411)};
    fn(cell, ref, false);
}

bool IsSkyCell(const RE::TESObjectCELL* c) { return c && (c->formFlags & 0x2000) != 0; }

bool LoadedGrid(std::int32_t& gx, std::int32_t& gy, std::int32_t& half) {
    auto* tes = RE::TES::GetSingleton();
    if (!tes || !tes->gridCells) return false;
    gx = tes->currentGridX;
    gy = tes->currentGridY;
    half = static_cast<std::int32_t>(tes->gridCells->length / 2);
    return gx != 0x7FFFFFFF && gy != 0x7FFFFFFF && half > 0 && half < 16;
}

bool IsFlyer(RE::Actor* a) {
    auto* race = a ? a->GetRace() : nullptr;
    return race && race->data.flags.any(RE::RACE_DATA::Flag::kFlies);
}

}

namespace {
struct StampCtx {
    std::size_t i = 0;
    int stamped = 0, off = 0;
    float offMax = 0.0f;
    RE::NiAVObject* skip = nullptr;
};
template <class V>
void StampWalk(RE::NiAVObject* o, V& v, bool apply, StampCtx& c, int depth) {
    if (!o || o == c.skip || depth > 200 || c.i > 6000) return;
    if (c.i < v.size() && v[c.i].node == o) {
        if (apply && MFinite(v[c.i].world)) {
            if (Finite(o->previousWorld.translate)) {
                const float d = (o->previousWorld.translate - v[c.i].world.translate).Length();
                if (std::isfinite(d) && d > 0.5f) {
                    ++c.off;
                    c.offMax = std::max(c.offMax, d);
                }
            }
            o->previousWorld = v[c.i].world;
            ++c.stamped;
        }
    } else {
        if (apply) {
            const std::size_t lo = c.i > 32 ? c.i - 32 : 0;
            const std::size_t hi = std::min(v.size(), c.i + 64);
            for (std::size_t k = lo; k < hi; ++k) {
                if (v[k].node == o && MFinite(v[k].world)) {
                    o->previousWorld = v[k].world;
                    ++c.stamped;
                    break;
                }
            }
        }
        if (c.i >= v.size()) v.emplace_back();
        v[c.i].node = o;
    }
    v[c.i].world = o->world;
    v[c.i].local = o->local;
    v[c.i].prevT = o->previousWorld.translate;
    ++c.i;
    if (auto* n = o->AsNode())
        for (auto& ch : n->GetChildren()) StampWalk(ch.get(), v, apply, c, depth + 1);
}

template <class V, class M>
void CensusWalk(RE::NiAVObject* o, const V& v, std::size_t& i, M& out, int& bones, int depth) {
    if (!o || depth > 200 || i >= v.size()) return;
    if (v[i].node == o) {
        float dp = 0.0f, dr = 0.0f;
        Apart(o->local, v[i].local, dp, dr);
        if (dp > 0.01f || dr > 1e-4f) {
            const std::string name = o->name.empty() ? std::string("(unnamed)") : std::string(o->name.c_str());
            if (name.rfind("NPC ", 0) == 0) {
                ++bones;
            } else if (out.size() < 400 || out.contains(name)) {
                auto& e = out[name];
                ++e.n;
                e.pos = std::max(e.pos, dp);
                e.rot = std::max(e.rot, dr);
            }
        }
    }
    ++i;
    if (auto* n = o->AsNode())
        for (auto& ch : n->GetChildren()) CensusWalk(ch.get(), v, i, out, bones, depth + 1);
}
}

void Flight::NoteActivatePress() {
    if (m_dragonID != 0) return;
    auto* pick = RE::CrosshairPickData::GetSingleton();
    if (!pick) return;
    auto ref = pick->target.get();
    if (!ref) ref = pick->targetActor.get();
    NoteMountActivate(ref ? ref->As<RE::Actor>() : nullptr, "Activate pressed with the crosshair");
}

void Flight::NoteMountActivate(RE::Actor* a, const char* a_how) {
    if (m_dragonID != 0 || !a || a->IsDead() || !IsFlyer(a)) return;
    const std::uint64_t now = ::GetTickCount64();
    const std::uint64_t was = m_gearHoldUntil.exchange(now + 4000);
    if (was < now) spdlog::info("{} on {} ({:08X}), a flying mount: the rider's gear is held from this moment", a_how, a->GetName(), a->GetFormID());
}

std::string Flight::DrawnListing(RE::NiAVObject* rroot, RE::NiAVObject* droot, RE::NiAVObject* saddle) {
    auto* cam = RE::Main::WorldRootCamera();
    if (!cam) return "no camera";
    const auto& rt = cam->GetRuntimeData();
    const auto& port = cam->GetRuntimeData2().port;
    std::string s = std::format("frame {} time {:.3f} dt {:.4f} speed {:.0f} riderNodes {}\nw2c", m_frameNo, m_time, m_lastDt, m_vel.Length(), m_drawnRider.size());
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) s += std::format(" {:.9g}", rt.worldToCam[i][j]);
    s += "\nw2cPrev";
    if (m_prevW2CValid) {
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j) s += std::format(" {:.9g}", m_prevW2C[i][j]);
    } else {
        s += " none";
    }
    const float* pf = reinterpret_cast<const float*>(&port);
    s += std::format("\nport {} {} {} {}\ncam {:.2f} {:.2f} {:.2f}\n", pf[0], pf[1], pf[2], pf[3], cam->world.translate.x,
                     cam->world.translate.y, cam->world.translate.z);
    auto scr = [&](const float m[4][4], const RE::NiPoint3& p) {
        float x = 0.0f, y = 0.0f, z = 0.0f;
        RE::NiCamera::WorldPtToScreenPt3(m, port, p, x, y, z, 1e-5f);
        return std::format("{:.5f} {:.5f} {:.6f}", x, y, z);
    };
    int lines = 0;
    auto line = [&](RE::NiAVObject* o, const char* kind) {
        if (lines++ > 900) return;
        const char* pn = o->parent ? o->parent->name.c_str() : "";
        const char* gn = (o->parent && o->parent->parent) ? o->parent->parent->name.c_str() : "";
        const auto& w = o->world.translate;
        const auto& pv = o->previousWorld.translate;
        const auto& b = o->worldBound;
        s += std::format("node|{}|{}|{}|{}|w {:.2f} {:.2f} {:.2f}|p {:.2f} {:.2f} {:.2f}|b {:.2f} {:.2f} {:.2f} {:.2f}|sw {}|sp {}|sb {}\n", o->name.c_str(), pn, gn, kind,
                         w.x, w.y, w.z, pv.x, pv.y, pv.z, b.center.x, b.center.y, b.center.z, b.radius, scr(rt.worldToCam, w),
                         scr(m_prevW2CValid ? m_prevW2C : rt.worldToCam, pv), scr(rt.worldToCam, b.center));
    };
    auto walk = [&](auto&& self, RE::NiAVObject* o, int depth, bool all) -> void {
        if (!o || depth > 200) return;
        if (auto* g = o->AsGeometry()) {
            line(o, g->GetGeometryRuntimeData().skinInstance ? "skinned" : "rigid");
        } else if (all || depth == 0) {
            const std::string_view n = o->name.c_str();
            if (depth == 0 || n.rfind("MOV ", 0) == 0 || n.rfind("Weapon", 0) == 0 || n.rfind("QUIVER", 0) == 0 || n.rfind("SHIELD", 0) == 0 ||
                n.rfind("NPC Spine2", 0) == 0 || n.rfind("NPC Head [", 0) == 0 || n.rfind("NPC COM", 0) == 0)
                line(o, "node");
        }
        if (auto* n = o->AsNode())
            for (auto& ch : n->GetChildren()) self(self, ch.get(), depth + 1, all);
    };
    s += "# rider\n";
    walk(walk, rroot, 0, true);
    s += "# dragon\n";
    if (saddle) line(saddle, "node");
    walk(walk, droot, 0, false);
    return s;
}

void Flight::RenderMark(int a_which) {
    if (a_which < 0 || a_which > 2 || ::GetCurrentThreadId() != g_mainThreadId) return;
    if (a_which == 0 && !m_mountRows.empty() && m_mountRows.back().relDraw < 0.0f && m_mpBack && m_mpSpine)
        m_mountRows.back().relDraw = AngleDeg(m_mpSpine->world.rotate, m_mpBack->world.rotate);
    if (!m_preValid || m_dragonID == 0 || !Cfg().frameProbe) return;
    auto* pl = RE::PlayerCharacter::GetSingleton();
    auto* rroot = pl ? pl->Get3D(false) : nullptr;
    auto* saddle = m_saddleNode.get();
    if (!rroot || !saddle) return;
    Mark& m = m_marks[a_which];
    m.saddle = std::max(m.saddle, (saddle->world.translate - m_preS).Length());
    m.rider = std::max(m.rider, (rroot->world.translate - m_preR).Length());
    if (m_drawnFrame == m_frameNo && rroot == m_drawnRiderRoot) {
        int pc = 0, wc = 0;
        for (const auto& dn : m_drawnRider) {
            if (!dn.node) continue;
            const float dp = (dn.node->previousWorld.translate - dn.prevT).Length();
            if (dp > 0.01f) {
                ++pc;
                m.prevWorst = std::max(m.prevWorst, dp);
            }
            if ((dn.node->world.translate - dn.world.translate).Length() > 0.01f) ++wc;
        }
        m.prevChanged = std::max(m.prevChanged, pc);
        m.worldChanged = std::max(m.worldChanged, wc);
        m.checked = static_cast<int>(m_drawnRider.size());
    }
    auto* cam = RE::Main::WorldRootCamera();
    if (a_which == 0 && cam) {
        const auto& ct = cam->world;
        const RE::NiPoint3 rel = MV(MT(ct.rotate), rroot->world.translate - ct.translate);
        float x = 0.0f, y = 0.0f, z = 0.0f;
        const bool on = RE::NiCamera::WorldPtToScreenPt3(cam->GetRuntimeData().worldToCam, cam->GetRuntimeData2().port, rroot->world.translate, x, y, z, 1e-5f);
        if (on && m_scrValid && m_scrFrame + 1 == m_frameNo) {
            float sw = 3840.0f, sh = 2160.0f;
            if (auto* r = RE::BSGraphics::Renderer::GetSingleton()) {
                const auto& w = r->GetRuntimeData().renderWindows[0];
                if (w.windowWidth > 320 && w.windowWidth < 20000 && w.windowHeight > 200 && w.windowHeight < 20000) {
                    sw = static_cast<float>(w.windowWidth);
                    sh = static_cast<float>(w.windowHeight);
                }
            }
            const float px = std::hypot((x - m_scrX) * sw, (y - m_scrY) * sh);
            const float du = (rel - m_camRel).Length();
            m_scrStepSum += px;
            m_scrStepMax = std::max(m_scrStepMax, px);
            m_camRelStepSum += du;
            m_camRelStepMax = std::max(m_camRelStepMax, du);
            ++m_scrN;
        }
        m_scrValid = on;
        m_scrFrame = m_frameNo;
        m_scrX = x;
        m_scrY = y;
        m_camRel = rel;
        if (m_preCamValid) m_camMovedAfterPre = std::max(m_camMovedAfterPre, (ct.translate - m_preCam).Length());
    }
    if (a_which == 2) {
        if (m_rtDumpLeft > 0) {
            auto d = m_dragon.get();
            probe::Capture(DrawnListing(rroot, d ? d->Get3D(false) : nullptr, saddle));
            if (--m_rtDumpLeft == 0) m_rtFlush = true;
        }
        if (cam) {
            std::memcpy(m_prevW2C, cam->GetRuntimeData().worldToCam, sizeof(m_prevW2C));
            m_prevW2CValid = true;
        }
    }
}

void Flight::NoteCameraUpdate(RE::ThirdPersonState* a_state) {
    m_camSeenValid = false;
    if (!a_state || m_dragonID == 0) return;
    auto d = m_dragon.get();
    auto* pl = RE::PlayerCharacter::GetSingleton();
    auto* droot = d ? d->Get3D(false) : nullptr;
    auto* rroot = pl ? pl->Get3D(false) : nullptr;
    if (!droot || !rroot) return;
    m_camSeenD = droot->world.translate;
    m_camSeenU = rroot->world.translate;

    RE::NiAVObject* t = a_state->thirdPersonCameraObj;
    bool live = false;
    if (t) {
        if (t == m_camSeenObj.get() && rroot == m_camObjRoot.get()) {
            live = true;
        } else {
            const std::function<bool(RE::NiAVObject*, int)> inTree = [&](RE::NiAVObject* o, int depth) -> bool {
                if (!o || depth > 80) return false;
                if (o == t) return true;
                if (auto* n = o->AsNode()) {
                    for (auto& ch : n->GetChildren())
                        if (inTree(ch.get(), depth + 1)) return true;
                }
                return false;
            };
            live = inTree(rroot, 0);
            if (!live) {
                static std::uint64_t s_nextLog = 0;
                if (const auto now = ::GetTickCount64(); now >= s_nextLog) {
                    s_nextLog = now + 10000;
                    spdlog::warn("Camera: the camera's node is not part of the rider's skeleton (stale after a 3D rebuild, or another camera mod's) - not followed this frame");
                }
            }
        }
    }
    if (live) {
        m_camSeenObj = RE::NiPointer<RE::NiAVObject>(t);
        m_camObjRoot = RE::NiPointer<RE::NiAVObject>(rroot);
        m_camSeenTgt = t->world.translate;
        if (m_camSeenName.empty()) m_camSeenName = std::format("{} (parent {})", t->name.c_str(), t->parent ? t->parent->name.c_str() : "-");
    } else {
        m_camSeenObj.reset();
        m_camObjRoot.reset();
    }
    m_camSeenEarly = m_earlyPlaced;
    m_camSeenFrame = m_frameNo + 1;
    m_camSeenValid = true;
}

bool Flight::FollowCamera(const Config& c) {
    if (!c.camFollow || !m_camSeenValid || m_camSeenFrame != m_frameNo || !m_camSeenObj) return false;
    auto* pc = RE::PlayerCamera::GetSingleton();
    auto* root = pc ? pc->cameraRoot.get() : nullptr;
    if (!root) return false;
    const RE::NiPoint3 delta = m_camSeenObj->world.translate - m_camSeenTgt;
    const float len = delta.Length();
    if (!Finite(delta) || len > 1500.0f) return false;
    m_camShiftSum += len;
    m_camShiftMax = std::max(m_camShiftMax, len);
    ++m_camShiftN;
    if (len < 1e-3f) return true;
    if (auto* par = root->parent) {
        const float ps = std::fabs(par->world.scale) > 1e-4f ? par->world.scale : 1.0f;
        root->local.translate += MV(MT(par->world.rotate), delta) / ps;
    } else {
        root->local.translate += delta;
    }
    RE::NiUpdateData ud{};
    root->Update(ud);
    return true;
}

void Flight::SteadyGrabCamera(const Config& c, bool a_fp, bool a_followed, RE::NiAVObject* droot, RE::NiAVObject* rroot) {
    if (!droot || !rroot || !MFinite(droot->world)) return;
    const float dt = clampf(m_lastFrameMs * 0.001f, 0.001f, 0.1f);

    const int kind = a_fp ? 1 : 2;
    std::optional<RE::NiPoint3> anchor;
    if (a_fp) {
        if (auto* h = m_fpHead.get()) anchor = h->world.translate;
    } else if (m_camSeenValid && m_camSeenFrame == m_frameNo && m_camSeenObj) {
        anchor = a_followed ? m_camSeenObj->world.translate : m_camSeenTgt;
    }
    if (droot != m_grabCamRoot || kind != m_grabCamKind) {
        m_grabCamRoot = droot;
        m_grabCamKind = kind;
        m_grabCamOffValid = false;
        m_grabCamW = 0.0f;
    }
    if (!anchor || !Finite(*anchor)) return;
    const RE::NiPoint3 offNow = MV(MT(droot->world.rotate), *anchor - droot->world.translate);
    if (!Finite(offNow)) return;
    const bool active = c.grabSteadyCamera && m_grabActive.load();
    if (!active) {
        if (m_grabCamW <= 0.0f) {
            if (m_mode.load() != Mode::kLanded) {
                m_grabCamOffValid = false;
            } else if (!m_grabCamOffValid || (offNow - m_grabCamOff).Length() > 2000.0f) {
                m_grabCamOff = offNow;
                m_grabCamOffValid = true;
            } else {
                m_grabCamOff += (offNow - m_grabCamOff) * std::min(1.0f, dt / 0.5f);
            }
            return;
        }
        m_grabCamW = std::max(0.0f, m_grabCamW - dt / 0.6f);
        if (m_grabCamW <= 0.0f) {
            spdlog::info("Grab camera: back on the rider (largest correction {:.0f} units)", m_grabCamCorrMax);
            return;
        }
    } else {
        if (!m_grabCamOffValid) {
            m_grabCamOff = offNow;
            m_grabCamOffValid = true;
        }
        if (m_grabCamW <= 0.0f) {
            m_grabCamCorrMax = 0.0f;
            spdlog::info("Grab camera: held at the usual seat ({} anchor {:.0f},{:.0f},{:.0f} in the dragon's frame; now {:.0f} from it)",
                         a_fp ? "first-person" : "third-person", m_grabCamOff.x, m_grabCamOff.y, m_grabCamOff.z, (offNow - m_grabCamOff).Length());
        }
        m_grabCamW = std::min(1.0f, m_grabCamW + dt / 0.25f);
    }
    auto* pc = RE::PlayerCamera::GetSingleton();
    auto* root = pc ? pc->cameraRoot.get() : nullptr;
    if (!root) return;
    const RE::NiPoint3 steady = droot->world.translate + MV(droot->world.rotate, m_grabCamOff);
    const float w = m_grabCamW * m_grabCamW * (3.0f - 2.0f * m_grabCamW);
    const RE::NiPoint3 corr = (steady - *anchor) * w;
    const float len = corr.Length();
    if (!Finite(corr) || len > 3000.0f || len < 0.01f) return;
    m_grabCamCorrMax = std::max(m_grabCamCorrMax, len);
    if (auto* par = root->parent) {
        const float ps = std::fabs(par->world.scale) > 1e-4f ? par->world.scale : 1.0f;
        root->local.translate += MV(MT(par->world.rotate), corr) / ps;
    } else {
        root->local.translate += corr;
    }
    RE::NiUpdateData ud{};
    root->Update(ud);
}

void Flight::NoteFirstPersonLookDelta(float a_dYaw, float a_dPitch, RE::ThirdPersonState* a_state) {
    if (!m_firstPerson.load() || m_dragonID == 0 || !m_enabled.load()) return;
    if (std::isfinite(a_dYaw)) m_fpPendingDYaw += a_dYaw;
    if (std::isfinite(a_dPitch)) m_fpPendingDPitch += a_dPitch;
    m_fpSawHandleLook = true;
    if (a_state && m_fpYawActive) {
        a_state->freeRotation.y = clampf(m_fpPitch + m_fpPendingDPitch, -85.0f * kDeg, 85.0f * kDeg);
    }
}

void Flight::FirstPersonInput(const InputSnapshot& in, const Config& c) {
    if (!c.firstPerson || m_dragonID == 0 || !m_enabled) {
        if (m_firstPerson.exchange(false)) {
            hooks::SyncExternalCameraAPIs(m_dragonID != 0 && m_enabled, false);
        }
        m_fpYawActive = false;
        m_fpPendingDYaw = m_fpPendingDPitch = 0.0f;
        m_fpSawHandleLook = false;
        m_fpClampedValid = false;
        m_lastZoomTarget = 1.0e9f;
        return;
    }
    bool want = m_firstPerson.load();
    if (in.povPressed) want = !want;
    auto* pc = RE::PlayerCamera::GetSingleton();
    auto* st = pc ? pc->currentState.get() : nullptr;
    if (st && st->id == RE::CameraState::kDragon) {
        auto* tps = static_cast<RE::ThirdPersonState*>(st);
        const float zoom = tps->targetZoomOffset;

        if (in.zoomInPressed && !want && std::isfinite(zoom) && zoom >= m_lastZoomTarget - 1e-4f) want = true;
        if (in.zoomOutPressed && want && !in.povPressed) want = false;
        m_lastZoomTarget = zoom;
    }
    if (c.apEnable && c.apFirstPerson) want = true;
    if (want != m_firstPerson.load()) {
        if (!want && m_fpYawActive && st && st->id == RE::CameraState::kDragon) {
            auto* tps = static_cast<RE::ThirdPersonState*>(st);
            if (std::isfinite(tps->freeRotation.x)) {
                tps->freeRotation.x += wrapPi(m_fpRelYaw - wrapPi(tps->freeRotation.x));
            }
            tps->freeRotation.y = clampf(m_fpPitch, -85.0f * kDeg, 22.0f * kDeg);
        } else if (want) {
            float dx = 0.0f, dy = 0.0f, rx = 0.0f, ry = 0.0f;
            Input::Get().TakeFallbackLook(dx, dy, rx, ry);
        }
        m_firstPerson = want;
        m_fpYawActive = false;
        m_fpPendingDYaw = m_fpPendingDPitch = 0.0f;
        m_fpSawHandleLook = false;
        m_fpClampedValid = false;
        m_fpLogged = false;
        hooks::SyncExternalCameraAPIs(m_dragonID != 0 && m_enabled, want);
        spdlog::info("First person {}", want ? "ON" : "off");
    }
}

bool CurrentViewForward(RE::NiPoint3& a_fwd);

namespace {
M3 AttitudeMatrix(float a_yaw, float a_pitchUp, float a_bankRightDown) {
    const float sy = std::sin(a_yaw), cy = std::cos(a_yaw);
    const float sp = std::sin(a_pitchUp), cp = std::cos(a_pitchUp);
    const float sb = std::sin(a_bankRightDown), cb = std::cos(a_bankRightDown);
    const RE::NiPoint3 fwd{sy * cp, cy * cp, sp};
    const RE::NiPoint3 right0{cy, -sy, 0.0f};
    const RE::NiPoint3 up0{-sy * sp, -cy * sp, cp};
    const RE::NiPoint3 right = right0 * cb - up0 * sb;
    const RE::NiPoint3 up = right0 * sb + up0 * cb;
    M3 m{};
    m.entry[0][0] = right.x; m.entry[1][0] = right.y; m.entry[2][0] = right.z;
    m.entry[0][1] = fwd.x;   m.entry[1][1] = fwd.y;   m.entry[2][1] = fwd.z;
    m.entry[0][2] = up.x;    m.entry[1][2] = up.y;    m.entry[2][2] = up.z;
    return m;
}
}

bool Flight::FirstPersonView(const Config& c, RE::NiAVObject* rroot) {
    m_fpCamSaved = false;
    if (!m_firstPerson || !rroot || m_dragonID == 0) {
        m_fpYawActive = false;
        m_fpPendingDYaw = m_fpPendingDPitch = 0.0f;
        m_fpSawHandleLook = false;
        m_fpClampedValid = false;
        if (m_dragonID == 0) {
            m_fpEyeSmoothValid = false;
            m_fpSaddleValid = false;
            m_fpSaddleDragonRoot = nullptr;
        }
        return false;
    }
    auto* pl = RE::PlayerCharacter::GetSingleton();
    if (!pl || pl->AsActorState()->GetSitSleepState() != RE::SIT_SLEEP_STATE::kIsSitting) return false;
    if (rroot != m_fpHeadRoot || !m_fpHead) {
        m_fpHeadRoot = rroot;
        m_fpHead = RE::NiPointer<RE::NiAVObject>(rroot->GetObjectByName(RE::BSFixedString("NPC Head [Head]")));
        m_fpEye = RE::NiPointer<RE::NiAVObject>(rroot->GetObjectByName(RE::BSFixedString("NPCEyeBone")));
        m_fpEyeSmoothValid = false;
        if (!m_fpHead) spdlog::warn("First person: the rider has no 'NPC Head [Head]' node - staying in third person");
    }
    if (m_fpShrunk) {
        m_fpShrunk = false;
        if (auto* h = m_fpHead.get()) {
            h->local.scale = std::isfinite(m_fpHeadScale) && m_fpHeadScale > 0.01f ? m_fpHeadScale : 1.0f;
            RE::NiUpdateData ud{};
            h->Update(ud);
        }
    }
    auto* head = m_fpHead.get();
    auto* pc = RE::PlayerCamera::GetSingleton();
    auto* root = pc ? pc->cameraRoot.get() : nullptr;
    auto* st = pc ? pc->currentState.get() : nullptr;
    if (!head || !root || !st || st->id != RE::CameraState::kDragon || !MFinite(head->world) || !MFinite(rroot->world) ||
        !MFinite(root->local) || !Finite(m_camFwd)) {
        return false;
    }

    RE::NiPoint3 vfPre = m_camFwd;
    CurrentViewForward(vfPre);
    m_fpSavedCamLocal = root->local;
    m_fpCamSaved = true;

    auto dd = m_dragon.get();

    const Mode curMode = m_mode.load();
    const bool airborne = m_enabled && (curMode == Mode::kFlying || curMode == Mode::kDescending);
    const bool steering = airborne || (m_enabled && curMode == Mode::kLanded && m_groundEngaged.load());
    const float heading = (steering && std::isfinite(m_yaw))
                              ? m_yaw
                              : ((dd && std::isfinite(dd->GetAngleZ())) ? dd->GetAngleZ() : m_yaw);
    auto* tps = static_cast<RE::ThirdPersonState*>(st);
    const float fdt = clampf(m_lastFrameMs * 0.001f, 0.001f, 0.1f);

    float fbMouseDX = 0.0f, fbMouseDY = 0.0f, fbRightX = 0.0f, fbRightY = 0.0f;
    Input::Get().TakeFallbackLook(fbMouseDX, fbMouseDY, fbRightX, fbRightY);

    if (!m_fpYawActive) {
        const float seedYaw = std::hypot(vfPre.x, vfPre.y) > 0.05f ? std::atan2(vfPre.x, vfPre.y) : heading;
        const float seedPitch = clampf(std::asin(clampf(vfPre.z, -1.0f, 1.0f)), -85.0f * kDeg, 85.0f * kDeg);
        m_fpRelYaw = wrapPi(seedYaw - heading);
        if (c.fpLimitLook) {
            const float lim = clampf(c.fpLookMaxDeg, 30.0f, 180.0f) * kDeg;
            m_fpRelYaw = clampf(m_fpRelYaw, -lim, lim);
        }
        m_fpWorldYaw = wrapPi(heading + m_fpRelYaw);
        m_fpPitch = seedPitch;
        m_fpLastHeading = heading;
        m_fpPendingDYaw = m_fpPendingDPitch = 0.0f;
        m_fpSawHandleLook = false;
        m_fpYawActive = true;
    } else {
        float dYaw = 0.0f, dPitch = 0.0f;
        if (m_fpSawHandleLook) {
            dYaw = m_fpPendingDYaw;
            dPitch = m_fpPendingDPitch;
        } else if (fbMouseDX != 0.0f || fbMouseDY != 0.0f || fbRightX != 0.0f || fbRightY != 0.0f) {
            static REL::Relocation<float*> kLookRotSpeed{RELOCATION_ID(370185, 382636)};
            float rotSpeed = *kLookRotSpeed;
            if (!std::isfinite(rotSpeed) || rotSpeed <= 0.05f || rotSpeed > 50.0f) rotSpeed = 3.0f;
            float sens = 0.0125f, xScale = 0.020f;
            bool invertY = false;
            if (auto* pref = RE::INIPrefSettingCollection::GetSingleton()) {
                if (auto* s = pref->GetSetting("fMouseHeadingSensitivity:Controls")) sens = s->GetFloat();
                if (auto* s = pref->GetSetting("bInvertYValues:Controls")) invertY = s->GetBool();
            }
            if (auto* ini = RE::INISettingCollection::GetSingleton()) {
                if (auto* s = ini->GetSetting("fMouseHeadingXScale:Controls")) xScale = s->GetFloat();
            }
            const float ySign = invertY ? -1.0f : 1.0f;
            const float mouseScale = rotSpeed * xScale * sens;
            dYaw = fbMouseDX * mouseScale + fbRightX * rotSpeed * fdt;
            dPitch = (-fbMouseDY * mouseScale + fbRightY * rotSpeed * fdt) * ySign;
        }
        m_fpPendingDYaw = m_fpPendingDPitch = 0.0f;
        m_fpSawHandleLook = false;

        const float dHeading = wrapPi(heading - m_fpLastHeading);
        m_fpLastHeading = heading;
        const float relStep = c.worldLockedCamera ? (dYaw - dHeading) : dYaw;
        if (c.fpLimitLook) {
            const float lim = clampf(c.fpLookMaxDeg, 30.0f, 180.0f) * kDeg;
            m_fpRelYaw = clampf(m_fpRelYaw + relStep, -lim, lim);
        } else {
            m_fpRelYaw = wrapPi(m_fpRelYaw + relStep);
        }
        m_fpWorldYaw = wrapPi(heading + m_fpRelYaw);
        m_fpPitch = clampf(m_fpPitch + dPitch, -85.0f * kDeg, 85.0f * kDeg);
    }

    float wantYaw = m_fpWorldYaw;
    float wantPitch = m_fpPitch;
    {
        float ty = 0.0f, tp = 0.0f, tz = -1.0f;
        if (TestCamera(ty, tp, tz)) {
            wantYaw = wrapPi(heading + ty);
            wantPitch = clampf(tp, -85.0f * kDeg, 85.0f * kDeg);
        }
    }
    if (std::isfinite(tps->freeRotation.x)) {
        tps->freeRotation.x += wrapPi(m_fpRelYaw - wrapPi(tps->freeRotation.x));
    } else {
        tps->freeRotation.x = m_fpRelYaw;
    }
    tps->freeRotation.y = wantPitch;
    const RE::NiPoint3 wantFwd{std::sin(wantYaw) * std::cos(wantPitch), std::cos(wantYaw) * std::cos(wantPitch), std::sin(wantPitch)};

    RE::NiPoint3 rawEye = head->world.translate + MV(rroot->world.rotate, RE::NiPoint3{0.0f, 8.0f, 9.5f});
    if (auto* e = m_fpEye.get(); e && MFinite(e->world)) {
        const float dHead = (e->world.translate - head->world.translate).Length();
        if (dHead > 0.5f && dHead < 45.0f) rawEye = e->world.translate;
    }
    const RE::NiPoint3 eye =
        rawEye + MV(rroot->world.rotate, RE::NiPoint3{c.fpEyeRight, c.fpEyeForward, c.fpEyeUp});
    if (!Finite(eye)) {
        m_fpCamSaved = false;
        return false;
    }

    m_fpSavedChildCount = 0;
    if (RE::NiAVObject* wcam = RE::Main::WorldRootCamera(); wcam && wcam != static_cast<RE::NiAVObject*>(root)) {
        for (RE::NiAVObject* cur = wcam;
             cur && cur != static_cast<RE::NiAVObject*>(root) && m_fpSavedChildCount < static_cast<int>(m_fpSavedChildren.size());
             cur = cur->parent) {
            m_fpSavedChildren[m_fpSavedChildCount++] = {cur, cur->local};
            cur->local.translate = {0.0f, 0.0f, 0.0f};
            if (cur != wcam) {
                RE::NiMatrix3 id{};
                id.entry[0][0] = id.entry[1][1] = id.entry[2][2] = 1.0f;
                cur->local.rotate = id;
            }
        }
    }

    if (auto* par = root->parent) {
        const float ps = std::fabs(par->world.scale) > 1e-4f ? par->world.scale : 1.0f;
        root->local.translate = MV(MT(par->world.rotate), eye - par->world.translate) / ps;
    } else {
        root->local.translate = eye;
    }

    {
        const float sy = std::sin(wantYaw), cy = std::cos(wantYaw);
        const float sp = std::sin(wantPitch), cp = std::cos(wantPitch);
        RE::NiMatrix3 wantW{};
        wantW.entry[0][0] = cy;        wantW.entry[1][0] = -sy;       wantW.entry[2][0] = 0.0f;
        wantW.entry[0][1] = sy * cp;   wantW.entry[1][1] = cy * cp;   wantW.entry[2][1] = sp;
        wantW.entry[0][2] = -sy * sp;  wantW.entry[1][2] = -cy * sp;  wantW.entry[2][2] = cp;
        if (auto* par = root->parent) root->local.rotate = MMul(MT(par->world.rotate), wantW);
        else root->local.rotate = wantW;
    }
    RE::NiUpdateData ud{};
    root->Update(ud);

    m_fpClampedPos = eye;
    m_fpClampedValid = CurrentViewForward(m_fpClampedFwd);
    if (!m_fpClampedValid) {
        m_fpClampedFwd = wantFwd;
        m_fpClampedValid = true;
    }
    if (c.logProbe) {
        static std::uint64_t s_next = 0;
        if (const auto now = ::GetTickCount64(); now >= s_next) {
            s_next = now + 500;
            const float rel = wrapPi(std::atan2(m_fpClampedFwd.x, m_fpClampedFwd.y) - heading);
            const float el = std::asin(clampf(m_fpClampedFwd.z, -1.0f, 1.0f));
            spdlog::info("FP look: view {:+.1f} deg off heading, pitch {:+.1f} deg (freeRot {:+.1f}/{:+.1f}, limit {:.0f}, stops turning {}) freeLook={} yawRate={:.2f}",
                         rel / kDeg, el / kDeg, tps->freeRotation.x / kDeg, tps->freeRotation.y / kDeg,
                         c.fpLookMaxDeg, c.fpLookStopsTurn, m_freeLookActive, m_yawRate);
        }
    }
    if (!m_fpShrunk) {
        m_fpHeadScale = head->local.scale;
        m_fpShrunk = true;
    }
    head->local.scale = 0.002f;
    head->Update(ud);
    if (!m_fpLogged) {
        m_fpLogged = true;
        const auto* wc = RE::Main::WorldRootCamera();
        const RE::NiPoint3 wcPos = wc ? wc->world.translate : eye;
        spdlog::info("First person: camera at the rider's eyes ({:.0f},{:.0f},{:.0f}) [worldCam ({:.0f},{:.0f},{:.0f}), childrenZeroed={}], eye bone {}, head scale was {:.2f}",
                     eye.x, eye.y, eye.z, wcPos.x, wcPos.y, wcPos.z, m_fpSavedChildCount,
                     m_fpEye ? "found" : "not in this skeleton (head bone + 9)", m_fpHeadScale);
    }
    return true;
}

void Flight::FirstPersonRestore() {
    if (m_fpCamSaved) {
        m_fpCamSaved = false;
        for (int i = 0; i < m_fpSavedChildCount; ++i) {
            if (auto* n = m_fpSavedChildren[i].node) n->local = m_fpSavedChildren[i].local;
        }
        m_fpSavedChildCount = 0;
        auto* pc = RE::PlayerCamera::GetSingleton();
        if (auto* root = pc ? pc->cameraRoot.get() : nullptr) {
            root->local = m_fpSavedCamLocal;
            RE::NiUpdateData ud{};
            root->Update(ud);
        }
    }
    if (!m_fpShrunk) return;
    m_fpShrunk = false;
    auto* head = m_fpHead.get();
    if (!head) return;
    head->local.scale = std::isfinite(m_fpHeadScale) && m_fpHeadScale > 0.01f ? m_fpHeadScale : 1.0f;
    RE::NiUpdateData ud{};
    head->Update(ud);
}

void Flight::NoteAggressor(RE::TESObjectREFR* a_attacker) {
    auto* a = a_attacker ? a_attacker->As<RE::Actor>() : nullptr;
    if (!a || a->IsPlayerRef() || m_dragonID == 0 || a->GetFormID() == m_dragonID) return;
    std::lock_guard l(m_crimeMutex);
    m_crimeAggressors[a->GetFormID()] = ::GetTickCount64();
}

void Flight::ReportAssault(RE::Actor* t, const char* a_how) {
    if (!Cfg().crimesAsRider || !t || !m_enabled.load() || m_dragonID == 0) return;
    auto* pl = RE::PlayerCharacter::GetSingleton();
    if (!pl || t == pl || t->GetFormID() == m_dragonID) return;
    if (t->IsPlayerTeammate() || t->IsCommandedActor() || t->IsChild() || t->IsHostileToActor(pl)) return;

    if (const auto* owner = t->GetOwner(); owner && (owner == pl || owner == pl->GetActorBase())) return;

    if (t->IsInCombat()) {
        auto tgt = t->GetActorRuntimeData().currentCombatTarget.get();
        if (tgt && (tgt.get() == pl || tgt->GetFormID() == m_dragonID)) {
            static std::atomic<std::uint64_t> s_logged{0};
            if (const std::uint64_t n = ::GetTickCount64(); n - s_logged.load() > 2000) {
                s_logged = n;
                spdlog::debug("Crime: {} ({:08X}) is already fighting you or the dragon - no assault", t->GetName() ? t->GetName() : "?", t->GetFormID());
            }
            return;
        }
    }
    const std::uint64_t now = ::GetTickCount64();
    {
        std::lock_guard l(m_crimeMutex);
        if (const auto it = m_crimeAggressors.find(t->GetFormID()); it != m_crimeAggressors.end() && now - it->second < 120000)
            return;
        auto& last = m_crimeReported[t->GetFormID()];
        if (last != 0 && now - last < 15000) return;
        last = now;
        if (m_crimeReported.size() > 256) std::erase_if(m_crimeReported, [now](const auto& p) { return now - p.second > 15000; });
        if (m_crimeAggressors.size() > 256) std::erase_if(m_crimeAggressors, [now](const auto& p) { return now - p.second > 120000; });
    }
    spdlog::info("Crime: your dragon's {} on {} ({:08X}) counts as your own assault", a_how, t->GetName() ? t->GetName() : "?", t->GetFormID());
    SKSE::GetTaskInterface()->AddTask([h = t->GetHandle()]() {
        auto a = h.get();
        if (!a) return;

        auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
        auto* policy = vm ? vm->GetObjectHandlePolicy() : nullptr;
        if (!vm || !policy) return;
        const RE::VMHandle vh = policy->GetHandleForObject(a->GetFormType(), a.get());
        if (vh == policy->EmptyHandle()) {
            spdlog::warn("Crime: no script handle for {:08X} - no alarm", a->GetFormID());
            return;
        }
        RE::BSTSmartPointer<RE::BSScript::Object> obj;
        bool temporary = false;
        if (!vm->FindBoundObject(vh, "Actor", obj) || !obj) {
            if (!vm->CreateObject2("Actor", obj) || !obj) {
                spdlog::warn("Crime: could not create a script object for {:08X} - no alarm", a->GetFormID());
                return;
            }
            vm->BindObject(obj, vh, false);
            temporary = true;
        }
        class Done : public RE::BSScript::IStackCallbackFunctor {
        public:
            Done(RE::BSTSmartPointer<RE::BSScript::Object> a_obj, RE::FormID a_id) : m_obj(std::move(a_obj)), m_id(a_id) {}

            ~Done() override { Release(); }
            void operator()(RE::BSScript::Variable) override { Release(); }
            void SetObject(const RE::BSTSmartPointer<RE::BSScript::Object>&) override {}

        private:

            void Release() {
                if (!m_obj) return;
                auto obj = std::move(m_obj);
                m_obj = nullptr;
                const RE::FormID id = m_id;
                if (auto* ti = SKSE::GetTaskInterface()) {
                    ti->AddTask([obj, id]() {
                        if (auto* v = RE::BSScript::Internal::VirtualMachine::GetSingleton()) v->UnbindObject(obj);
                        spdlog::debug("Crime: temporary script object on {:08X} unbound", id);
                    });
                }
            }
            RE::BSTSmartPointer<RE::BSScript::Object> m_obj;
            RE::FormID m_id;
        };
        RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
        if (temporary) cb.reset(new Done(obj, a->GetFormID()));
        const bool ok = vm->DispatchMethodCall(obj, "SendAssaultAlarm", RE::MakeFunctionArguments(), cb);

        static int s_logged = 0;
        if (!ok || s_logged++ < 5)
            spdlog::info("Crime: Actor.SendAssaultAlarm on {:08X} {} ({} script object)", a->GetFormID(), ok ? "sent" : "REFUSED by the VM",
                         temporary ? "a temporary" : "its own");
    });
}

void Flight::NoteHit(RE::Actor* a_target) {
    if (m_dragonID == 0 || !a_target) return;
    const double now = FxClock();
    {
        std::lock_guard l(m_fxMutex);
        m_recentHits[a_target->GetFormID()] = now;
        if (m_recentHits.size() > 64) {
            for (auto it = m_recentHits.begin(); it != m_recentHits.end();) it = now - it->second > 5.0 ? m_recentHits.erase(it) : std::next(it);
        }
    }

    if (const Config& cc = Cfg(); cc.deathVoiceNear && cc.hurtVoiceVolume > 0.0f) {
        static auto* npcKw = RE::TESForm::LookupByID<RE::BGSKeyword>(0x00013794);
        const bool person = npcKw && a_target->HasKeyword(npcKw);
        CaptureVoice(a_target, cc.hurtVoiceVolume, 1.5, person ? CaptureFallback::kSayHit : CaptureFallback::kRaceHurtSound, 1.5);
    }

    if (now - m_hitFxAt.load() < 0.15 || now - m_killFxAt.load() < 0.35) return;
    m_hitRollSign = -m_hitRollSign;
    m_hitFxAt = now;
    static double s_nextLog = 0.0;
    if (now >= s_nextLog) {
        s_nextLog = now + 1.0;
        spdlog::debug("Hit: {} ({:08X})", a_target->GetName(), a_target->GetFormID());
    }
}

void Flight::CaptureVoice(RE::Actor* a_actor, float a_volume, double a_seconds, CaptureFallback a_fallback, double a_minGap) {
    if (!a_actor) return;
    std::lock_guard lock(m_voiceMutex);
    const double now = FxClock();
    const auto isDeath = [](CaptureFallback f) { return f == CaptureFallback::kSayDeath || f == CaptureFallback::kRaceDeathSound; };
    for (auto& vc : m_voiceCaptures) {
        if (vc.id != a_actor->GetFormID()) continue;
        vc.until = std::max(vc.until, now + a_seconds);
        vc.volume = a_volume;
        vc.minGap = a_minGap;

        if (a_fallback != CaptureFallback::kNone && (vc.fallback == CaptureFallback::kNone || (isDeath(a_fallback) && !isDeath(vc.fallback)))) {
            vc.fallback = a_fallback;
            vc.fallbackAt = isDeath(a_fallback) ? now + 0.5 : std::max(now + 0.5, vc.lastFallbackAt + a_minGap);
        }
        return;
    }
    VoiceCapture vc;
    vc.id = a_actor->GetFormID();
    vc.volume = a_volume;
    vc.until = now + a_seconds;
    vc.fallback = a_fallback;
    vc.fallbackAt = now + 0.5;
    vc.minGap = a_minGap;
    m_voiceCaptures.push_back(vc);
    if (m_voiceCaptures.size() > 32) m_voiceCaptures.erase(m_voiceCaptures.begin());
}

namespace {
int TakeCryNode();
RE::NiAVObject* PlaceCryNode(int a_spot, RE::Actor* a_actor, float a_distance);
}

void Flight::UpdateVoiceCaptures() {
    struct Pending {
        RE::FormID id;
        CaptureFallback fb;
        float volume;
        RE::NiAVObject* follow;
    };
    std::vector<Pending> todo;
    {
    std::lock_guard lock(m_voiceMutex);
    if (m_voiceCaptures.empty()) return;
    const double now = FxClock();
    auto* pc = RE::PlayerCamera::GetSingleton();
    RE::NiAVObject* listener = pc ? pc->cameraRoot.get() : nullptr;
    for (auto it = m_voiceCaptures.begin(); it != m_voiceCaptures.end();) {
        VoiceCapture& vc = *it;
        auto* a = RE::TESForm::LookupByID<RE::Actor>(vc.id);
        if (!a || now > vc.until) {
            it = m_voiceCaptures.erase(it);
            continue;
        }

        const float cryDist = (a->IsPlayerRef() || a->GetFormID() == m_dragonID) ? 0.0f : Cfg().victimSoundDistance;
        if (cryDist > 1.0f && vc.spot < 0) vc.spot = TakeCryNode();
        RE::NiAVObject* follow = cryDist > 1.0f ? PlaceCryNode(vc.spot, a, cryDist) : listener;
        auto* proc = a->GetActorRuntimeData().currentProcess;
        auto* high = proc ? proc->high : nullptr;
        if (high) {
            for (int i = 0; i < 2; ++i) {
                auto& h = high->soundHandles[i];
                if (!h.IsValid() || !h.IsPlaying() || h.soundID == vc.moved[i]) continue;
                vc.moved[i] = h.soundID;
                vc.any = true;
                vc.lastMovedAt = now;
                if (follow) h.SetObjectToFollow(follow);
                h.SetVolume(clampf(vc.volume, 0.0f, 4.0f));
                spdlog::debug("Voice of {} ({:08X}) moved to the camera at volume {:.2f}", a->GetName(), vc.id, vc.volume);
            }
        }
        if (vc.fallback != CaptureFallback::kNone && now >= vc.fallbackAt) {
            const CaptureFallback fb = vc.fallback;
            vc.fallback = CaptureFallback::kNone;

            if (now - vc.lastMovedAt > 1.0) {
                const bool hurt = fb == CaptureFallback::kSayHit || fb == CaptureFallback::kRaceHurtSound;
                if (!(hurt && a->IsDead())) {
                    vc.lastFallbackAt = now;
                    todo.push_back({vc.id, fb, vc.volume, follow});
                }
            }
        }
        ++it;
    }
    }
    for (const auto& pd : todo) {
        auto* a = RE::TESForm::LookupByID<RE::Actor>(pd.id);
        if (!a) continue;
        if (pd.fb == CaptureFallback::kSayDeath) voice::Say(a, RE::DIALOGUE_DATA::Subtype::kDeath, true);
        else if (pd.fb == CaptureFallback::kRaceDeathSound) PlayCreatureDeathSound(a, pd.volume, false, pd.follow);
        else if (pd.fb == CaptureFallback::kSayHit) voice::Say(a, RE::DIALOGUE_DATA::Subtype::kHit, true);
        else if (pd.fb == CaptureFallback::kRaceHurtSound) {
            const std::string sd = PlayCreatureDeathSound(a, pd.volume, true, pd.follow);
            static int logged = 0;
            if (logged < 8) {
                ++logged;
                spdlog::info("Hurt cry: {} ({}) - {}", a->GetName(), a->GetRace() && a->GetRace()->GetFormEditorID() ? a->GetRace()->GetFormEditorID() : "?",
                             sd.empty() ? "no injured sound found for its race" : sd);
            }
        }
    }
}

namespace {
bool PlayStacked(RE::BGSSoundDescriptorForm* a_desc, const char* a_editorID, RE::NiAVObject* a_follow, float a_volume,
                 std::vector<RE::BSSoundHandle>* a_out = nullptr) {
    auto* audio = RE::BSAudioManager::GetSingleton();
    if (!audio || (!a_desc && (!a_editorID || !*a_editorID))) return false;
    const float want = clampf(a_volume, 0.0f, 4.0f);
    if (want <= 0.0f) return true;
    if (!a_desc) a_desc = RE::TESForm::LookupByEditorID<RE::BGSSoundDescriptorForm>(a_editorID);
    RE::BSSoundHandle h{};
    if (a_desc) audio->GetSoundHandle(h, a_desc);
    else audio->GetSoundHandleByName(h, a_editorID, 0x11);
    if (!h.IsValid()) return false;
    if (a_follow) h.SetObjectToFollow(a_follow);
    sound::SetLoudness(h, a_desc, want);
    h.Play();
    if (a_out) a_out->push_back(h);
    return true;
}

RE::NiAVObject* CameraNode() {
    auto* pc = RE::PlayerCamera::GetSingleton();
    return pc ? pc->cameraRoot.get() : nullptr;
}

auto& g_cryNodes = *new std::array<RE::NiPointer<RE::NiNode>, 16>();
int g_cryNext = 0;
int TakeCryNode() {
    const int i = g_cryNext;
    g_cryNext = (g_cryNext + 1) % static_cast<int>(g_cryNodes.size());
    if (!g_cryNodes[i]) g_cryNodes[i] = RE::NiPointer<RE::NiNode>(RE::NiNode::Create(0));
    return g_cryNodes[i] ? i : -1;
}

RE::NiAVObject* PlaceCryNode(int a_spot, RE::Actor* a_actor, float a_distance) {
    RE::NiAVObject* cam = CameraNode();
    if (a_spot < 0 || a_distance <= 1.0f || !a_actor || !cam || !g_cryNodes[a_spot]) return cam;
    const RE::NiPoint3 from = cam->world.translate;
    const RE::NiPoint3 to = a_actor->GetPosition() + RE::NiPoint3{0.0f, 0.0f, 100.0f};
    RE::NiPoint3 d = to - from;
    const float len = d.Length();
    if (!(len > 1.0f) || !std::isfinite(len)) return cam;
    d = d / len;
    g_cryNodes[a_spot]->world.translate = from + d * std::min(len, a_distance);
    return g_cryNodes[a_spot].get();
}

std::string KnockVoiceFolder(RE::Actor* a) {
    static const std::unordered_map<RE::FormID, const char*> kVoices = {
        {0x013AEE, "maleargonian"},      {0x09843B, "malebandit"},       {0x013ADA, "malebrute"},         {0x013AD8, "malecommander"},
        {0x013AD3, "malecommoner"},      {0x0EA266, "malecommoneraccented"}, {0x013AD9, "malecondescending"}, {0x013ADB, "malecoward"},
        {0x013AF2, "maledarkelf"},       {0x013AD4, "maledrunk"},        {0x013AF0, "maleelfhaughty"},    {0x013AD2, "maleeventoned"},
        {0x0EA267, "maleeventonedaccented"}, {0x09844F, "maleforsworn"}, {0x0AA8D3, "maleguard"},         {0x013AEC, "malekhajiit"},
        {0x013AE6, "malenord"},          {0x0E5003, "malenordcommander"}, {0x013AD7, "maleoldgrumpy"},    {0x013AD6, "maleoldkindly"},
        {0x013AEA, "maleorc"},           {0x013AD5, "maleslycynical"},   {0x01B55F, "malesoldier"},       {0x013AD1, "maleyoungeager"},
        {0x013AEF, "femaleargonian"},    {0x013AE3, "femalecommander"},  {0x013ADE, "femalecommoner"},    {0x013AE4, "femalecondescending"},
        {0x013AE5, "femalecoward"},      {0x013AF3, "femaledarkelf"},    {0x013AF1, "femaleelfhaughty"},  {0x013ADD, "femaleeventoned"},
        {0x013AED, "femalekhajiit"},     {0x013AE7, "femalenord"},       {0x013AE2, "femaleoldgrumpy"},   {0x013AE1, "femaleoldkindly"},
        {0x013AEB, "femaleorc"},         {0x013BC3, "femaleshrill"},     {0x013AE0, "femalesultry"},      {0x013ADC, "femaleyoungeager"},
    };
    if (!a || a->IsChild()) return {};
    auto* base = a->GetActorBase();
    if (base && base->voiceType) {
        if (const auto it = kVoices.find(base->voiceType->GetFormID()); it != kVoices.end()) return it->second;
    }
    const bool female = base && base->GetSex() == RE::SEX::kFemale;
    std::string race;
    if (auto* r = a->GetRace(); r && r->GetFormEditorID()) race = r->GetFormEditorID();
    const auto has = [&](const char* k) { return race.find(k) != std::string::npos; };
    const char* kind = has("Khajiit") ? "khajiit" : has("Argonian") ? "argonian" : has("Orc") ? "orc" : has("DarkElf") ? "darkelf"
                       : (has("HighElf") || has("WoodElf")) ? "elfhaughty" : "eventoned";
    return std::string(female ? "female" : "male") + kind;
}

std::vector<std::string> KnockCreatureKeys(RE::Actor* a) {
    static const std::unordered_map<std::string, const char*> kAlias = {
        {"deer", "elk"}, {"frostbitespider", "spiderfrostbite"}, {"dwarvencenturion", "dwarvencenturtion"}, {"deathhound", "dogdeathhound"},
        {"husky", "doghusky"}, {"fox", "dog"}, {"chaurushunter", "chaurusinsect"}, {"sabrecat", "sabrecat"},
    };
    std::vector<std::string> out;
    auto* race = a ? a->GetRace() : nullptr;
    std::string name = race && race->GetFormEditorID() ? race->GetFormEditorID() : "";
    if (const auto at = name.rfind("Race"); at != std::string::npos && at + 4 == name.size()) name.resize(at);
    for (const char* prefix : {"DLC1", "DLC2", "DLC01", "DLC02"}) {
        if (name.rfind(prefix, 0) == 0) name.erase(0, std::strlen(prefix));
    }
    while (!name.empty()) {
        std::string low = name;
        for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        out.push_back(low);
        if (const auto it = kAlias.find(low); it != kAlias.end()) out.push_back(it->second);
        std::size_t cut = name.size() - 1;
        while (cut > 0 && !std::isupper(static_cast<unsigned char>(name[cut]))) --cut;
        if (cut == 0) break;
        name.resize(cut);
    }
    if (!out.empty() && out.back().find("spider") != std::string::npos) out.push_back("spiderfrostbite");
    return out;
}
}

void Flight::PlayKnockSounds(RE::Actor* a_victim) {
    if (!a_victim) return;
    const Config c = CfgSnapshot();
    if (c.knockImpactVolume > 0.0f) sound::PlayKnockImpact(c.knockImpactVolume);
    const char* how = "off";
    std::string what;
    if (c.knockHurtVolume > 0.0f && !a_victim->IsDead() && !a_victim->IsPlayerRef()) {
        static auto* npcKw = RE::TESForm::LookupByID<RE::BGSKeyword>(0x00013794);
        const bool person = npcKw && a_victim->HasKeyword(npcKw);
        bool played = false;
        if (person) {
            what = KnockVoiceFolder(a_victim);
            played = !what.empty() && sound::PlayKnockCry(what, {}, c.knockHurtVolume);
        } else {
            const auto keys = KnockCreatureKeys(a_victim);
            what = keys.empty() ? std::string("?") : keys.front();
            played = sound::PlayKnockCry({}, keys, c.knockHurtVolume);
        }
        how = played ? "played by the plugin" : "the game's way (no file of its own)";
        if (!played) CaptureVoice(a_victim, c.knockHurtVolume, 1.5, person ? CaptureFallback::kSayHit : CaptureFallback::kRaceHurtSound, 1.5);
    }
    static int s_infos = 0;
    if (s_infos < 12) {
        ++s_infos;
        spdlog::info("Knock-down sounds for {} ({:08X}): impact {:.2f}, cry {:.2f} '{}' {}", a_victim->GetName(), a_victim->GetFormID(),
                     c.knockImpactVolume, c.knockHurtVolume, what, how);
    }
}

std::string Flight::PlayCreatureDeathSound(RE::Actor* a_victim, float a_volume, bool a_hurt, RE::NiAVObject* a_follow) {
    auto* race = a_victim ? a_victim->GetRace() : nullptr;
    auto* audio = RE::BSAudioManager::GetSingleton();
    auto* pl = RE::PlayerCharacter::GetSingleton();
    if (!race || !audio || !pl) return {};
    std::string name = race->GetFormEditorID() ? race->GetFormEditorID() : "";
    if (const auto at = name.rfind("Race"); at != std::string::npos && at + 4 == name.size()) name.resize(at);
    for (const char* prefix : {"DLC1", "DLC2", "DLC01", "DLC02"}) {
        if (name.rfind(prefix, 0) == 0) name.erase(0, std::strlen(prefix));
    }
    while (!name.empty()) {
        const char* const death[2] = {"Death", "DeathSD"};
        const char* const hurt[2] = {"Injured", "InjuredSD"};
        for (const char* suffix : a_hurt ? hurt : death) {
            const std::string sd = "NPC" + name + suffix;

            RE::NiAVObject* follow = a_follow ? a_follow : CameraNode();
            if (!follow) follow = pl->Get3D(false);
            if (PlayStacked(nullptr, sd.c_str(), follow, a_volume)) return sd;
        }

        std::size_t cut = name.size() - 1;
        while (cut > 0 && !std::isupper(static_cast<unsigned char>(name[cut]))) --cut;
        if (cut == 0) break;
        name.resize(cut);
    }
    return {};
}

float Flight::DragonSoundVolume(const char* a_descriptor) {
    if (!a_descriptor || !*a_descriptor) return 1.0f;
    std::string low = a_descriptor;
    for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    const auto has = [&](const char* k) { return low.find(k) != std::string::npos; };
    const Config& c = Cfg();
    if (has("injured") || has("pain") || has("hurt")) return c.dragonHurtVolume;
    if (has("attack") || has("roar") || has("breath") || has("shout") || has("death") || has("kill") || has("idle")) return 1.0f;
    if (has("wing") || has("flap") || has("takeoff") || has("land") || has("foot") || has("walk") || has("step") || has("flyby") ||
        has("glide") || has("hover") || has("body") || has("kickup") || has("swoop"))
        return c.dragonMoveVolume;
    return 1.0f;
}

bool Flight::PlayDragonSound(RE::Actor* a_dragon, const char* a_descriptor, float a_volume) {
    auto* root = a_dragon ? a_dragon->Get3D(false) : nullptr;
    if (!root || !a_descriptor || !*a_descriptor) return false;
    const bool ok = PlayStacked(nullptr, a_descriptor, root, a_volume);
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 6)
        spdlog::info("Dragon sound '{}' at volume {:.2f}: {}", a_descriptor, a_volume, ok ? "played by the plugin" : "not found - left to the game");
    return ok;
}

void Flight::NoteDragonHurt(RE::Actor* a_dragon) {
    m_dragonHurtRevealUntil = ::GetTickCount64() + 4500;
    const Config& c = Cfg();
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 5) spdlog::info("Your dragon was hit (its hurt sounds at volume {:.2f})", c.dragonHurtVolume);
    if (!a_dragon || std::fabs(c.dragonHurtVolume - 1.0f) < 0.01f) return;
    CaptureVoice(a_dragon, c.dragonHurtVolume, 1.5, CaptureFallback::kNone);
}

void Flight::RequestTestSound(TestSound a_which) {
    if (auto* ti = SKSE::GetTaskInterface()) ti->AddTask([a_which]() { Flight::Get().PlayTestSound(a_which); });
}

void Flight::PlayTestSound(TestSound a_which) {
    const Config c = CfgSnapshot();
    auto* pl = RE::PlayerCharacter::GetSingleton();
    RE::NiAVObject* cam = CameraNode();
    if (!cam && pl) cam = pl->Get3D(false);
    const auto form = [](RE::FormID id) { return RE::TESForm::LookupByID<RE::BGSSoundDescriptorForm>(id); };
    for (auto& h : m_testHandles)
        if (h.IsValid()) h.Stop();
    m_testHandles.clear();
    if (m_testAudio != 0) {
        audio::Stop(m_testAudio);
        m_testAudio = 0;
    }

    RestoreTestCategory();
    const auto PlayMagicTest = [&](RE::BGSSoundDescriptorForm* a_desc, RE::NiAVObject* a_at, float a_vol, std::vector<RE::BSSoundHandle>* a_out) {
        auto* ui = RE::UI::GetSingleton();
        auto* sfx = RE::TESForm::LookupByID<RE::BGSSoundCategory>(0x000172A1);
        if (a_desc && a_desc->soundDescriptor && sfx && ui && ui->GameIsPaused() && a_desc->soundDescriptor->category != sfx) {
            m_testCatDesc = a_desc->soundDescriptor;
            m_testCatSaved = m_testCatDesc->category;
            m_testCatDesc->category = sfx;
            m_testCatRestoreAt = FxClock() + 0.3;
        }
        return PlayStacked(a_desc, nullptr, a_at, a_vol, a_out);
    };
    bool ok = false;
    switch (a_which) {
    case TestSound::kBreath:
        ok = PlayMagicTest(m_testBreathLoop ? m_testBreathLoop : form(0x03EF56), cam, c.breathSoundVolume, &m_testHandles);
        m_testStopAt = FxClock() + 2.5;
        break;
    case TestSound::kFireball:
        ok = PlayMagicTest(m_testFireball ? m_testFireball : form(0x0EA653), cam, c.fireballSoundVolume, nullptr);
        break;
    case TestSound::kDeathCry:
        ok = PlayStacked(form(0x0A85C8), nullptr, cam, c.deathVoiceVolume);
        break;
    case TestSound::kHurtCry:
        ok = PlayStacked(form(0x0A91FD), nullptr, cam, c.hurtVoiceVolume);
        break;
    case TestSound::kRiderBreath:
        if (pl) m_testAudio = sound::PlayBreathingLoop(BreathingVariant(pl), c.playerVoiceVolume);
        m_testAudioStopAt = FxClock() + 3.0;
        ok = m_testAudio != 0;
        break;
    case TestSound::kRiderHurt:
        if (pl) {
            voice::PlayerSay(RE::DIALOGUE_DATA::Subtype::kHit);
            CaptureVoice(pl, c.playerHurtVolume, 2.0, CaptureFallback::kNone);
            ok = true;
        }
        break;
    case TestSound::kDragonMove:
        ok = PlayStacked(form(0x03CE00), nullptr, cam, c.dragonMoveVolume);
        break;
    case TestSound::kDragonHurt:
        ok = PlayStacked(form(0x03F248), nullptr, cam, c.dragonHurtVolume);
        break;
    case TestSound::kDragonBreathe:

        ok = PlayMagicTest(form(0x03CDFF), cam, clampf(c.dragonBreatheVolume, 0.0f, 1.0f), &m_testHandles);
        m_testStopAt = FxClock() + 2.5;
        break;
    case TestSound::kOutOfMana:
        ok = PlayStacked(form(0x03F248), nullptr, cam, c.outOfManaVolume);
        break;
    case TestSound::kRadarRoar:
        ok = PlayStacked(form(0x03F35F), nullptr, cam, c.radarRoarVolume);
        break;
    case TestSound::kKnockImpact:
        sound::PlayKnockImpact(c.knockImpactVolume);
        ok = true;
        break;
    case TestSound::kKnockHurt:
        ok = sound::PlayKnockCry({}, {"wolf"}, c.knockHurtVolume);
        if (!ok) ok = PlayStacked(form(0x0A91FD), nullptr, cam, c.knockHurtVolume);
        break;
    }
    if (!ok) spdlog::warn("Test sound {}: could not be played", static_cast<int>(a_which));
}

void Flight::RestoreTestCategory() {
    if (m_testCatDesc) m_testCatDesc->category = m_testCatSaved;
    m_testCatDesc = nullptr;
    m_testCatSaved = nullptr;
}

void Flight::UpdateDragonBreathe() {
    const RE::FormID riding = m_dragonID;
    if (riding == 0 && m_breatheDragon == 0) return;
    const auto handleOf = [](RE::Actor* a) -> RE::BSSoundHandle* {
        auto* x = a ? a->extraList.GetByType<RE::ExtraCreatureAwakeSound>() : nullptr;
        return x && x->handle.IsValid() ? &x->handle : nullptr;
    };
    if (m_breatheDragon != 0 && m_breatheDragon != riding) {
        if (auto* old = RE::TESForm::LookupByID<RE::Actor>(m_breatheDragon); old && old->Get3D(false)) {
            if (auto* h = handleOf(old); h && h->soundID == m_breatheSoundID) h->SetVolume(1.0f);
        }
        ClearDragonBreathe();
    }
    if (riding == 0) return;
    auto d = m_dragon.get();
    auto* h = handleOf(d.get());
    if (!h || !h->IsPlaying()) return;
    const float v = clampf(Cfg().dragonBreatheVolume, 0.0f, 1.0f);
    const double now = FxClock();
    if (m_breatheDragon == riding && h->soundID == m_breatheSoundID && std::fabs(v - m_breatheApplied) < 0.001f && now < m_breatheNextAt) return;
    const bool changed = h->soundID != m_breatheSoundID || std::fabs(v - m_breatheApplied) > 0.01f;
    h->SetVolume(v);
    if (changed) {
        static int s_logged = 0;
        if (s_logged < 20) {
            ++s_logged;
            spdlog::info("Dragon breathing (sound {:08X}) at volume {:.2f}", h->soundID, v);
        }
    }
    m_breatheDragon = riding;
    m_breatheSoundID = h->soundID;
    m_breatheApplied = v;
    m_breatheNextAt = now + 1.0;
}

void Flight::ClearDragonBreathe() {
    m_breatheDragon = 0;
    m_breatheSoundID = 0;
    m_breatheApplied = -1.0f;
    m_breatheNextAt = 0.0;
}

void Flight::TickTestSounds() {
    UpdateDragonBreathe();
    const double now = FxClock();
    if (m_testCatDesc && now >= m_testCatRestoreAt) RestoreTestCategory();
    if (!m_testHandles.empty() && now >= m_testStopAt) {
        for (auto& h : m_testHandles)
            if (h.IsValid()) h.Stop();
        m_testHandles.clear();
    }
    if (m_testAudio != 0 && now >= m_testAudioStopAt) {
        audio::Stop(m_testAudio);
        m_testAudio = 0;
    }
}

void Flight::NoteVictimSound(RE::TESObjectREFR* a_ref, const char* a_sound) {
    if (!a_ref || !a_sound || !*a_sound || m_dragonID == 0 || !Cfg().deathVoiceNear) return;

    std::string low = a_sound;
    for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (low.find("death") == std::string::npos) return;
    const RE::FormID id = a_ref->GetFormID();
    {
        std::lock_guard l(m_fxMutex);
        const auto it = m_killedAt.find(id);
        if (it == m_killedAt.end() || FxClock() - it->second > 6.0) return;
    }
    SKSE::GetTaskInterface()->AddTask([id, name = std::string(a_sound)]() {
        auto* pl = RE::PlayerCharacter::GetSingleton();
        auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
        if (!pl || !ref || (ref->GetPosition() - pl->GetPosition()).Length() <= 500.0f) return;
        if (auto* a = ref->As<RE::Actor>(); a && !a->HasKeyword(RE::TESForm::LookupByID<RE::BGSKeyword>(0x00013794))) return;
        auto* audio = RE::BSAudioManager::GetSingleton();
        if (!audio) return;
        RE::BSSoundHandle sh{};
        audio->GetSoundHandleByName(sh, name.c_str(), 0x11);
        if (!sh.IsValid()) return;
        if (auto* root = pl->Get3D(false)) sh.SetObjectToFollow(root);
        sh.SetVolume(clampf(Cfg().deathVoiceVolume, 0.0f, 1.0f));
        sh.Play();
        spdlog::debug("Death sound '{}' of {:08X} replayed at the rider", name, id);
    });
}

bool Flight::HitRecently(RE::FormID a_id, double a_window) const {
    std::lock_guard l(m_fxMutex);
    const auto it = m_recentHits.find(a_id);
    return it != m_recentHits.end() && FxClock() - it->second <= a_window;
}

void Flight::NoteKill(RE::Actor* a_victim, bool a_byUs) {
    if (m_dragonID == 0 || !a_victim || !a_byUs) return;
    const double now = FxClock();
    {
        std::lock_guard l(m_fxMutex);

        const auto it = m_killedAt.find(a_victim->GetFormID());
        if (it != m_killedAt.end() && now - it->second < 30.0) return;
        if (m_killedAt.size() > 128) {
            for (auto k = m_killedAt.begin(); k != m_killedAt.end();) k = now - k->second > 30.0 ? m_killedAt.erase(k) : std::next(k);
        }
        m_killedAt[a_victim->GetFormID()] = now;
        m_lastKillID = a_victim->GetFormID();
        m_killFrom = a_victim->GetPosition() + RE::NiPoint3{0.0f, 0.0f, 0.5f * a_victim->GetHeight()};
    }
    m_killFxAt = now;
    const Config c = CfgSnapshot();
    if (c.killSound && c.killSoundVolume > 0.0f) sound::PlayKill(c.killSoundChoice, c.killSoundVolume);

    if (c.deathVoiceNear) {
        auto* pl = RE::PlayerCharacter::GetSingleton();
        static auto* npcKw = RE::TESForm::LookupByID<RE::BGSKeyword>(0x00013794);
        const float dist = pl ? (a_victim->GetPosition() - pl->GetPosition()).Length() : 0.0f;
        const bool person = npcKw && a_victim->HasKeyword(npcKw);
        const char* how = "near - the game's own cry is heard";
        std::string sd;

        if (pl) {
            if (person) {
                CaptureVoice(a_victim, c.deathVoiceVolume, 4.0, dist > 500.0f ? CaptureFallback::kSayDeath : CaptureFallback::kNone);
                how = "its own death cry moved to the camera";
            } else {
                CaptureVoice(a_victim, c.deathVoiceVolume, 4.0, CaptureFallback::kRaceDeathSound);
                how = "its own cry moved to the camera (its race's death sound if none)";
            }
        }
        static int logged = 0;
        if (logged < 20) {
            ++logged;
            auto* race = a_victim->GetRace();
            spdlog::info("Death cry: {} ({}), {:.0f} units away, race {}: {}{}", a_victim->GetName(), person ? "person" : "creature", dist,
                         race ? race->GetFormEditorID() : "?", how, sd.empty() ? "" : std::format(" ({})", sd));
        }
    }
    spdlog::debug("Kill: {} ({:08X})", a_victim->GetName(), a_victim->GetFormID());
}

void Flight::ApplyCameraShake(const Config& c) {
    m_camShaken = false;
    m_fovKicked = false;
    if (FreeCamera()) {
        m_hoverCamValid = false;
        return;
    }
    float sy = 0.0f, sp = 0.0f;
    if (c.enableCameraShake && c.attackShake > 0.0f) ShakeAngles(sy, sp);
    float sr = (sy - sp) * 0.35f;

    const float hitAge = HitFxAge();
    if (c.hitCamShake && c.hitShakeDeg > 0.0f && hitAge >= 0.0f && hitAge < 0.08f) {
        const float u = hitAge / 0.08f;
        const float amp = c.hitShakeDeg * kDeg;
        sr += m_hitRollSign * amp * std::sin(kPi * u);
        const float j = amp * 0.25f * (1.0f - u);
        sy += j * std::sin(hitAge * 2.0f * kPi * 55.0f);
        sp += j * std::sin(hitAge * 2.0f * kPi * 71.0f + 1.1f);
    }

    const float killAge = KillFxAge();
    RE::NiPoint3 push{};
    float fovScale = 1.0f;
    if (killAge >= 0.0f && killAge < 0.45f) {
        auto* wcam = RE::Main::WorldRootCamera();
        if (!m_firstPerson.load() && c.killCamPunch && c.killPunchDist > 0.0f && killAge < 0.15f && wcam) {
            RE::NiPoint3 from;
            {
                std::lock_guard l(m_fxMutex);
                from = m_killFrom;
            }
            RE::NiPoint3 away = wcam->world.translate - from;
            const float len = away.Length();
            away = len > 1.0f ? away / len : m_camFwd * -1.0f;
            const float t = killAge / 0.15f;
            const float k = 0.233f;
            float env = 0.0f;
            if (t < k) {
                const float v = t / k;
                env = 1.0f - (1.0f - v) * (1.0f - v);
            } else {
                const float v = (t - k) / (1.0f - k);
                env = (1.0f - v) * (1.0f - v);
            }
            if (Finite(away)) push = away * (c.killPunchDist * env);
        }

        if (c.killFovKick && c.killFovKickPct > 0.0f && killAge < 0.40f) {
            float env = 0.0f;
            if (killAge < 0.06f) {
                const float v = killAge / 0.06f;
                env = 1.0f - (1.0f - v) * (1.0f - v);
            } else {
                const float v = (killAge - 0.06f) / 0.34f;
                env = 1.0f - v * v * (3.0f - 2.0f * v);
            }
            fovScale = 1.0f + clampf(c.killFovKickPct, 0.0f, 8.0f) * 0.01f * env;
        }
    }

    if (!m_firstPerson.load() && m_enabled && m_mode == Mode::kFlying && c.useHoverAnimation) {
        auto dd = m_dragon.get();
        auto* droot = dd ? dd->Get3D(false) : nullptr;
        RE::NiAVObject* anchor = m_camSeenObj ? m_camSeenObj.get() : m_saddleNode.get();
        if (dd && droot && anchor && MFinite(droot->world) && MFinite(anchor->world)) {
            const float yaw = dd->GetAngleZ();
            const RE::NiPoint3 fwdH{std::sin(yaw), std::cos(yaw), 0.0f};
            const RE::NiPoint3 rightH{std::cos(yaw), -std::sin(yaw), 0.0f};
            const RE::NiPoint3 rel = anchor->world.translate - droot->world.translate;
            const RE::NiPoint3 localAnchor{rel.Dot(rightH), rel.Dot(fwdH), rel.z};

            float wExit = 0.0f;
            if (!m_hovering) {
                const float exitAge = m_time - m_hoverExitedAt;
                if (exitAge >= 0.0f && exitAge < 2.2f) {
                    if (exitAge <= 1.25f) {
                        wExit = 1.0f;
                    } else {
                        const float u = (exitAge - 1.25f) / 0.95f;
                        wExit = 1.0f - u * u * (3.0f - 2.0f * u);
                    }
                }
            }
            float wEnter = 0.0f;
            if (m_hovering) {
                const float enterAge = m_time - m_hoverEnteredAt;

                if (enterAge >= 0.0f && enterAge < 2.6f) {
                    if (enterAge <= 1.85f) {
                        wEnter = 1.0f;
                    } else {
                        const float u = (enterAge - 1.85f) / 0.75f;
                        wEnter = 1.0f - u * u * (3.0f - 2.0f * u);
                    }
                }
            }
            const float wHover = std::max(wExit, wEnter);
            const float tauHover = (wExit >= wEnter) ? (0.12f + 0.48f * wExit) : (0.14f + 0.36f * wEnter);
            if (!m_hoverCamValid || m_hoverCamFrame + 1 != m_frameNo) {
                m_hoverCamAnchor = localAnchor;
                m_hoverCamValid = true;
            } else if (wHover > 1e-4f) {
                const float fdt = clampf(m_lastFrameMs * 0.001f, 0.001f, 0.1f);
                m_hoverCamAnchor += (localAnchor - m_hoverCamAnchor) * smoothAlpha(fdt, tauHover);
            } else {
                m_hoverCamAnchor = localAnchor;
            }
            m_hoverCamFrame = m_frameNo;
            if (wHover > 1e-4f) {
                const RE::NiPoint3 dLocal = (m_hoverCamAnchor - localAnchor) * (0.85f * wHover);
                const RE::NiPoint3 hoverOff = rightH * dLocal.x + fwdH * dLocal.y + RE::NiPoint3{0.0f, 0.0f, dLocal.z};
                if (Finite(hoverOff) && hoverOff.Length() < 600.0f) push += hoverOff;
            }
        }
    } else {
        m_hoverCamValid = false;
    }

    if (sy == 0.0f && sp == 0.0f && sr == 0.0f && push.Length() < 1e-3f && fovScale == 1.0f) return;
    auto* pc = RE::PlayerCamera::GetSingleton();
    auto* root = pc ? pc->cameraRoot.get() : nullptr;
    if (!root) return;
    m_savedCamLocal = root->local;
    m_camShaken = true;
    if (fovScale != 1.0f) {
        if (auto* wcam = RE::Main::WorldRootCamera()) {
            auto& fr = wcam->GetRuntimeData2().viewFrustum;
            if (!fr.bOrtho && std::isfinite(fr.fLeft) && std::isfinite(fr.fTop)) {
                m_savedFrustum = fr;
                m_fovKicked = true;
                fr.fLeft *= fovScale;
                fr.fRight *= fovScale;
                fr.fTop *= fovScale;
                fr.fBottom *= fovScale;
            }
        }
    }

    const float cy = std::cos(sy), ny = std::sin(sy);
    const float cp = std::cos(sp), np = std::sin(sp);
    const float cr = std::cos(sr), nr = std::sin(sr);
    M3 rz{};
    rz.entry[0][0] = cy;  rz.entry[0][1] = -ny; rz.entry[0][2] = 0.0f;
    rz.entry[1][0] = ny;  rz.entry[1][1] = cy;  rz.entry[1][2] = 0.0f;
    rz.entry[2][0] = 0.0f; rz.entry[2][1] = 0.0f; rz.entry[2][2] = 1.0f;
    M3 rx{};
    rx.entry[0][0] = 1.0f; rx.entry[0][1] = 0.0f; rx.entry[0][2] = 0.0f;
    rx.entry[1][0] = 0.0f; rx.entry[1][1] = cp;  rx.entry[1][2] = -np;
    rx.entry[2][0] = 0.0f; rx.entry[2][1] = np;  rx.entry[2][2] = cp;
    M3 ry{};
    ry.entry[0][0] = cr;  ry.entry[0][1] = 0.0f; ry.entry[0][2] = nr;
    ry.entry[1][0] = 0.0f; ry.entry[1][1] = 1.0f; ry.entry[1][2] = 0.0f;
    ry.entry[2][0] = -nr; ry.entry[2][1] = 0.0f; ry.entry[2][2] = cr;

    root->local.rotate = MMul(root->local.rotate, MMul(rz, MMul(rx, ry)));

    if (!m_firstPerson.load()) {
        root->local.translate.x += sy * 220.0f;
        root->local.translate.z += sp * 220.0f;
    }
    if (push.Length() >= 1e-3f) {
        if (auto* par = root->parent) {
            const float ps = std::fabs(par->world.scale) > 1e-4f ? par->world.scale : 1.0f;
            root->local.translate += MV(MT(par->world.rotate), push) / ps;
        } else {
            root->local.translate += push;
        }
    }
    RE::NiUpdateData ud{};
    root->Update(ud);
}

void Flight::RestoreCameraShake() {
    if (!m_camShaken) return;
    m_camShaken = false;
    if (m_fovKicked) {
        m_fovKicked = false;
        if (auto* wcam = RE::Main::WorldRootCamera()) wcam->GetRuntimeData2().viewFrustum = m_savedFrustum;
    }
    auto* pc = RE::PlayerCamera::GetSingleton();
    auto* root = pc ? pc->cameraRoot.get() : nullptr;
    if (!root) return;
    root->local = m_savedCamLocal;
    RE::NiUpdateData ud{};
    root->Update(ud);
}

void Flight::DumpMountTrace() {
    if (m_mountRows.empty()) return;
    spdlog::info("MOUNT TRACE {} frames (the sword on the back from the Activate press on). On foot just before: sword against spine {:.1f} deg. Columns: seconds | "
                 "IED had the node turned from rest by (deg, before the hold) | nodes held this frame | sword against spine before the draw / while drawn (deg) | "
                 "player 3D moved since the last frame (units) | WeaponBack's parent | camera state, sit state, mount known",
                 m_mountRows.size(), m_mpOnFoot);
    for (std::size_t i = 0; i < m_mountRows.size(); ++i) {
        const auto& r = m_mountRows[i];
        spdlog::info("MT {:3} | {:5.2f} | ied {:6.1f} | held {} | sword {:6.1f} / {:6.1f} | moved {:8.1f} | {} | cam {} sit {} mount {}", i, r.t, r.devDeg, r.held, r.relPre,
                     r.relDraw, r.worldStep, r.parent, r.camState, r.sit, r.mount);
    }
    m_mountRows.clear();
    m_mountProbeStart = 0;
}

void Flight::DumpFrameTrace() {
    if (m_ftRows.size() < 3) return;
    RE::NiPoint3 dir = m_ftRows.back().L - m_ftRows.front().L;
    const float len = dir.Length();
    if (len < 1.0f) dir = {0.0f, 1.0f, 0.0f};
    else dir = dir / len;
    spdlog::info("FRAME TRACE {} frames: flight direction ({:.3f},{:.3f},{:.3f}), {:.0f} units covered; camera state {} hangs on '{}'. Columns: frame ms | gameDt ms | "
                 "advance along the flight path since the previous frame of: camera, cameraRoot, state.translation, camera's node, rider before latch, rider drawn, saddle, "
                 "dragon root, dragon actor pos, player pos | rider drawn ahead of camera (along path, up) | at camera time: dragon root and rider behind their drawn "
                 "places | camera shift applied | flags (E = dragon placed early before the camera was worked out, lag = frames between camera and picture)",
                 m_ftRows.size(), dir.x, dir.y, dir.z, len, m_ftRows.back().stateId, m_camSeenName);
    for (std::size_t i = 1; i < m_ftRows.size(); ++i) {
        const auto& a = m_ftRows[i - 1];
        const auto& b = m_ftRows[i];
        auto adv = [&](const RE::NiPoint3& x, const RE::NiPoint3& y) { return (y - x).Dot(dir); };
        spdlog::info("FT {:3} | {:5.1f} | {:5.1f} | cam {:7.1f} root {:7.1f} st {:7.1f} node {:7.1f} | riderBefore {:7.1f} riderDrawn {:7.1f} saddle {:7.1f} | dragonRoot {:7.1f} "
                     "actor {:7.1f} player {:7.1f} | ahead {:8.1f} up {:7.1f} | camTime: dragonBehind {:7.1f} riderBehind {:7.1f} | shift {:6.1f} | {}{} lag {}",
                     i, b.ms, b.dt * 1000.0f, adv(a.cam, b.cam), adv(a.camRoot, b.camRoot), adv(a.tpsT, b.tpsT), adv(a.tgt, b.tgt), adv(a.U, b.U), adv(a.L, b.L), adv(a.S, b.S),
                     adv(a.D, b.D), adv(a.actor, b.actor), adv(a.player, b.player), (b.L - b.cam).Dot(dir), b.L.z - b.cam.z, (b.D - b.camD).Dot(dir), (b.L - b.camU).Dot(dir),
                     b.shift.Length(), b.early ? "e" : "-", b.camEarly ? "E" : "-", b.camLag);
    }
    m_ftRows.clear();
}

void Flight::StampDrawn(RE::NiAVObject* root, std::vector<Drawn>& store, bool apply) {
    StampCtx c;
    c.skip = m_sonarArtRoot;
    StampWalk(root, store, apply, c, 0);
    store.resize(c.i);
    m_prevStamped += c.stamped;
    m_prevOff += c.off;
    m_prevOffMax = std::max(m_prevOffMax, c.offMax);
}

RE::NiAVObject* Flight::SaddleOf(RE::NiAVObject* a_dragonRoot) {
    if (!a_dragonRoot) return nullptr;
    if (a_dragonRoot != m_saddleRoot.get() || !m_saddleNode) {
        m_saddleRoot.reset(a_dragonRoot);
        auto* s = a_dragonRoot->GetObjectByName(RE::BSFixedString("NPC Saddlebone"));
        if (!s) s = a_dragonRoot->GetObjectByName(RE::BSFixedString("SaddleBone"));
        m_saddleNode = RE::NiPointer<RE::NiAVObject>(s);
        m_hubNode = RE::NiPointer<RE::NiAVObject>(a_dragonRoot->GetObjectByName(RE::BSFixedString("NPC Hub01")));
    }
    return m_saddleNode.get();
}

void ResetMeters();

void Flight::NoteGameLoaded() {
    ResetMeters();
    m_loadTick = ::GetTickCount64();
    m_apTries = 0;
    m_apNextTry = 0;
    m_apDone = false;
    m_apNotified = false;
    m_gearNodes.clear();
    m_gearRest.clear();
    m_gearRoot = nullptr;
    m_watchInit = false;
    m_inSky = false;
}

std::string Flight::PlayerStateText() {
    auto* pl = RE::PlayerCharacter::GetSingleton();
    if (!pl) return "no player";
    const auto p = pl->GetPosition();
    auto describe = [](RE::TESObjectCELL* cell) {
        if (!cell) return std::string("NONE");
        const auto* xy = cell->GetCoordinates();
        return std::format("{:08X} ({},{}) state {} {}", cell->GetFormID(), xy ? xy->cellX : 0, xy ? xy->cellY : 0,
                           static_cast<int>(cell->cellState.underlying()), cell->IsAttached() ? "attached" : "NOT attached");
    };
    auto* tes = RE::TES::GetSingleton();
    std::int32_t gx = 0, gy = 0, qx = 0, qy = 0;
    RE::TESObjectCELL* under = nullptr;
    if (tes) {
        gx = tes->currentGridX;
        gy = tes->currentGridY;
        qx = tes->currentQueuedX;
        qy = tes->currentQueuedY;
        if (::GetCurrentThreadId() == g_mainThreadId) under = tes->GetCell(p);
    }
    auto* r3 = pl->Get3D(false);
    return std::format("player ({:.0f},{:.0f},{:.0f}) in grid square ({},{}); his cell {}; cell under him {}; 3D for the draw {}, 3rd-person 3D {}{}, "
                       "loadedData {}; grid centre ({},{}) queued ({},{}); mode {}, flown {:.1f} s, speed {:.0f}",
                       p.x, p.y, p.z, static_cast<int>(std::floor(p.x / 4096.0f)), static_cast<int>(std::floor(p.y / 4096.0f)),
                       describe(pl->GetParentCell()), describe(under), pl->Get3D() ? "present" : "MISSING", r3 ? "present" : "MISSING",
                       r3 ? (r3->parent ? "" : " (not attached to the scene)") : "", pl->loadedData ? "present" : "MISSING", gx, gy, qx, qy,
                       ModeName(m_mode), FlightTime(), m_vel.Length());
}

bool Flight::OnPlayerSet3D(RE::NiAVObject* a_object) {
    if (a_object || m_dragonID == 0) return true;
    return Cfg().keepPlayer3D == 0;
}

void Flight::WatchPlayer(RE::PlayerCharacter* pl, bool riding) {
    auto* cell = pl->GetParentCell();
    const bool has3D = pl->Get3D() != nullptr;
    auto* tes = RE::TES::GetSingleton();
    std::int32_t gx = 0, gy = 0, qx = 0, qy = 0;
    if (tes) {
        gx = tes->currentGridX;
        gy = tes->currentGridY;
        qx = tes->currentQueuedX;
        qy = tes->currentQueuedY;
    }
    if (!m_watchInit) {
        m_watchInit = true;
        m_watchCell = cell;
        m_watchHad3D = has3D;
        m_gridX = gx, m_gridY = gy, m_queuedX = qx, m_queuedY = qy;
        return;
    }
    if (has3D != m_watchHad3D) {
        spdlog::warn("PLAYER 3D {} | {}", has3D ? "is back" : "is GONE", PlayerStateText());
        m_watchHad3D = has3D;
    }
    if (!riding) {
        m_watchCell = cell;
        m_gridX = gx, m_gridY = gy, m_queuedX = qx, m_queuedY = qy;
        return;
    }
    const std::uint64_t now = ::GetTickCount64();
    if (cell != m_watchCell) {
        spdlog::debug("Player cell changed | {}", PlayerStateText());
        m_watchCell = cell;
    }
    if (qx != m_queuedX || qy != m_queuedY) {
        spdlog::debug("Loaded area: move to ({},{}) QUEUED (it is at ({},{})) | {:.1f} s into the flight", qx, qy, gx, gy, FlightTime());
        m_queuedX = qx, m_queuedY = qy;
        m_queuedTick = now;
    }
    if (gx != m_gridX || gy != m_gridY) {
        const auto p = pl->GetPosition();
        spdlog::debug("Loaded area: now centred on ({},{}), was ({},{}); took {} ms since it was queued; the player is in ({},{}) | {:.1f} s into the flight",
                     gx, gy, m_gridX, m_gridY, m_queuedTick ? now - m_queuedTick : 0, static_cast<int>(std::floor(p.x / 4096.0f)),
                     static_cast<int>(std::floor(p.y / 4096.0f)), FlightTime());
        if (m_queuedTick) perf::NoteAreaLoad(static_cast<float>(now - m_queuedTick));
        m_gridX = gx, m_gridY = gy;
    }
}

void Flight::LoaderBudget(bool riding, const Config& c) {
    auto* ini = RE::INISettingCollection::GetSingleton();
    auto* s = ini ? ini->GetSetting("iPostProcessMilliseconds:BackgroundLoad") : nullptr;
    if (!s) return;
    if (riding && c.loaderBudgetMs > 0) {
        if (m_savedLoaderBudget < 0) {
            m_savedLoaderBudget = s->data.i;
            spdlog::info("Loader: iPostProcessMilliseconds {} -> {} while riding", m_savedLoaderBudget, c.loaderBudgetMs);
        }
        s->data.i = c.loaderBudgetMs;
    } else if (m_savedLoaderBudget >= 0) {
        s->data.i = m_savedLoaderBudget;
        spdlog::info("Loader: iPostProcessMilliseconds back to {}", m_savedLoaderBudget);
        m_savedLoaderBudget = -1;
    }
}

void Flight::GearTick(RE::PlayerCharacter* pl, RE::NiAVObject* rroot, const Config& c, bool riding, float a_weight) {
    m_gearDevNow = 0.0f;
    if (!rroot) {
        m_gearNodes.clear();
        m_gearRoot = nullptr;
        return;
    }
    const std::uint64_t now = ::GetTickCount64();
    if (rroot != m_gearRoot || (!riding && now - m_gearScanTick > 3000)) {
        std::vector<RE::NiAVObject*> found;
        CollectMov(rroot, found, 0);
        std::vector<Gear> fresh;
        fresh.reserve(found.size());
        for (auto* n : found) {
            Gear g;
            g.node = RE::NiPointer<RE::NiAVObject>(n);
            g.name = n->name.c_str();
            g.last = n->local;
            bool same = false;
            for (const auto& old : m_gearNodes) {
                if (old.node.get() == n) {
                    g = old;
                    same = true;
                    break;
                }
            }
            if (!same) {
                if (const auto it = m_gearRest.find(g.name); it != m_gearRest.end()) {
                    g.rest = it->second.rest;
                    g.haveRest = true;
                    g.settled = it->second.settled;
                } else if (!riding) {
                    g.rest = n->local;
                    g.haveRest = true;
                    m_gearRest[g.name] = GearRest{g.rest, false};
                }
            }
            fresh.push_back(std::move(g));
        }
        m_gearNodes = std::move(fresh);
        m_gearRoot = rroot;
        m_gearScanTick = now;
    }
    if (!riding) {
        const RE::NiPoint3 p = pl->GetPosition();
        const bool still = (p - m_gearLastPos).Length() < 0.25f;
        m_gearLastPos = p;
        for (auto& g : m_gearNodes) {
            float dp = 0.0f, dr = 0.0f;
            Apart(g.node->local, g.last, dp, dr);
            g.stable = (still && dp < 0.01f && dr < 1e-4f) ? g.stable + 1 : 0;
            g.last = g.node->local;
            if (g.stable >= 30) {
                g.rest = g.node->local;
                g.haveRest = g.settled = true;
                m_gearRest[g.name] = GearRest{g.rest, true};
            }
        }
        return;
    }
    int known = 0;
    for (auto& g : m_gearNodes) {
        if (!g.haveRest) continue;
        ++known;
        float dp = 0.0f, dr = 0.0f;
        Apart(g.node->local, g.rest, dp, dr);
        if (dp < 1e-4f && dr < 1e-6f) continue;
        m_gearDevMax = std::max(m_gearDevMax, std::max(dp, dr * 57.3f));
        m_gearDevNow = std::max(m_gearDevNow, dr * 57.3f);
        if (!c.gearCalm) continue;
        if (a_weight < 0.999f) {
            const RE::NiTransform cur = g.node->local;
            RE::NiTransform t = cur;
            const float w = clampf(a_weight, 0.0f, 1.0f);
            t.translate = cur.translate + (g.rest.translate - cur.translate) * w;
            t.scale = cur.scale + (g.rest.scale - cur.scale) * w;
            RE::NiPoint3 r[3];
            for (int i = 0; i < 3; ++i)
                r[i] = RE::NiPoint3{cur.rotate.entry[i][0] + (g.rest.rotate.entry[i][0] - cur.rotate.entry[i][0]) * w,
                                    cur.rotate.entry[i][1] + (g.rest.rotate.entry[i][1] - cur.rotate.entry[i][1]) * w,
                                    cur.rotate.entry[i][2] + (g.rest.rotate.entry[i][2] - cur.rotate.entry[i][2]) * w};
            const float l0 = r[0].Length();
            if (l0 > 1e-4f) {
                r[0] = r[0] / l0;
                r[1] = r[1] - r[0] * r[1].Dot(r[0]);
                const float l1 = r[1].Length();
                if (l1 > 1e-4f) {
                    r[1] = r[1] / l1;
                    r[2] = r[0].Cross(r[1]);
                    for (int i = 0; i < 3; ++i) {
                        t.rotate.entry[i][0] = r[i].x;
                        t.rotate.entry[i][1] = r[i].y;
                        t.rotate.entry[i][2] = r[i].z;
                    }
                }
            }
            g.node->local = t;
            RE::NiUpdateData ud{};
            g.node->Update(ud);
            ++m_gearHeld;
            continue;
        }
        g.node->local = g.rest;
        RE::NiUpdateData ud{};
        g.node->Update(ud);
        ++m_gearHeld;
    }
    m_gearKnown = known;
    if (!m_gearLogged) {
        m_gearLogged = true;
        std::string names;
        int settled = 0;
        for (const auto& g : m_gearNodes) {
            if (g.settled) ++settled;
            if (names.size() < 600) names += std::format("{}{}{}", names.empty() ? "" : ", ", g.node->name.c_str(), g.settled ? "" : (g.haveRest ? " (first pose)" : " (unknown)"));
        }
        spdlog::info("Rider gear: {} 'MOV' nodes, rest pose known for {} ({} measured standing still): {}", m_gearNodes.size(), known, settled, names);
    }
}

namespace {
RE::NiAVObject* SkinBoneNamed(RE::NiAVObject* a_obj, const RE::BSFixedString& a_name, RE::NiAVObject** a_geom, int a_depth = 0) {
    if (!a_obj || a_depth > 24) return nullptr;
    if (auto* g = a_obj->AsGeometry()) {
        auto* skin = g->GetGeometryRuntimeData().skinInstance.get();
        if (skin && skin->skinData && skin->bones) {
            const std::uint32_t n = std::min<std::uint32_t>(skin->skinData->bones, 512);
            for (std::uint32_t i = 0; i < n; ++i) {
                if (auto* b = skin->bones[i]; b && b->name == a_name) {
                    if (a_geom) *a_geom = a_obj;
                    return b;
                }
            }
        }
    }
    if (auto* node = a_obj->AsNode()) {
        for (auto& ch : node->GetChildren())
            if (auto* r = SkinBoneNamed(ch.get(), a_name, a_geom, a_depth + 1)) return r;
    }
    return nullptr;
}
const char* NodeName(const RE::NiAVObject* o) { return o && o->name.c_str() ? o->name.c_str() : "-"; }

M3 RotZ(float a) {
    M3 m{};
    m.entry[0][0] = std::cos(a); m.entry[0][1] = -std::sin(a); m.entry[0][2] = 0.0f;
    m.entry[1][0] = std::sin(a); m.entry[1][1] = std::cos(a);  m.entry[1][2] = 0.0f;
    m.entry[2][0] = 0.0f;        m.entry[2][1] = 0.0f;         m.entry[2][2] = 1.0f;
    return m;
}

M3 BlendRot(const M3& a, const M3& b, float t) {
    M3 m{};
    for (int r = 0; r < 3; ++r)
        for (int k = 0; k < 3; ++k) m.entry[r][k] = a.entry[r][k] + (b.entry[r][k] - a.entry[r][k]) * t;
    RE::NiPoint3 x{m.entry[0][0], m.entry[1][0], m.entry[2][0]}, y{m.entry[0][1], m.entry[1][1], m.entry[2][1]};
    const float xl = x.Length();
    if (xl < 1e-4f) return a;
    x = x / xl;
    y = y - x * x.Dot(y);
    const float yl = y.Length();
    if (yl < 1e-4f) return a;
    y = y / yl;
    const RE::NiPoint3 z{x.y * y.z - x.z * y.y, x.z * y.x - x.x * y.z, x.x * y.y - x.y * y.x};
    m.entry[0][0] = x.x; m.entry[1][0] = x.y; m.entry[2][0] = x.z;
    m.entry[0][1] = y.x; m.entry[1][1] = y.y; m.entry[2][1] = y.z;
    m.entry[0][2] = z.x; m.entry[1][2] = z.y; m.entry[2][2] = z.z;
    return m;
}

void PlaceWorld(RE::NiAVObject* a_node, const RE::NiTransform& a_world) {
    auto* p = a_node->parent;
    if (!p) {
        a_node->local = a_world;
        return;
    }
    const float ps = std::fabs(p->world.scale) > 1e-4f ? p->world.scale : 1.0f;
    a_node->local.rotate = MMul(MT(p->world.rotate), a_world.rotate);
    a_node->local.translate = MV(MT(p->world.rotate), a_world.translate - p->world.translate) / ps;
    a_node->local.scale = a_world.scale / ps;
}
RE::NiTransform Child(const RE::NiTransform& a_parent, const RE::NiPoint3& a_t, const M3& a_r, float a_s) {
    RE::NiTransform w;
    w.rotate = MMul(a_parent.rotate, a_r);
    w.translate = a_parent.translate + MV(a_parent.rotate, a_t) * a_parent.scale;
    w.scale = a_parent.scale * a_s;
    return w;
}
}

void Flight::FindTongueSkinBones(RE::NiAVObject* a_droot) {
    static constexpr const char* kMouthBones[] = {"NPC Head",   "NPC Jaw",    "NPC Tongue1", "NPC Tongue2", "NPC LUpLip", "NPC RUpLip",
                                                  "NPC LLBrow", "NPC RLBrow", "NPC LUBrow",  "NPC RUBrow",  "NPC Neck4",  "NPC Neck5",
                                                  "NPC NeckHub"};
    m_mouthBones.clear();
    for (const char* nm : kMouthBones) {
        RE::BSFixedString key(nm);
        if (auto* n = a_droot->GetObjectByName(key)) m_mouthBones.emplace_back(key, RE::NiPointer<RE::NiAVObject>(n));
    }
    m_boneCopies.clear();
    m_skinSeen.clear();
    m_skinScanAt = -100.0f;
    ScanMouthSkins(a_droot);
}

namespace {
RE::NiAVObject* OwnerOfWorld(const RE::NiTransform* a_wt) {
    if (!a_wt) return nullptr;
    const auto base = REL::Module::get().base();
    constexpr std::uintptr_t size = 0x4000000;
    __try {
        auto* o = reinterpret_cast<RE::NiAVObject*>(reinterpret_cast<std::uintptr_t>(a_wt) - 0x7C);
        const auto vt = *reinterpret_cast<const std::uintptr_t*>(o);
        if (vt < base || vt >= base + size) return nullptr;
        const char* nm = o->name.c_str();
        if (nm) {
            volatile char c = nm[0];
            (void)c;
        }
        return o;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
}

void Flight::ScanMouthSkins(RE::NiAVObject* a_droot) {
    m_boneCopies.clear();
    std::function<void(RE::NiAVObject*, int)> walk = [&](RE::NiAVObject* o, int depth) {
        if (!o || depth > 24) return;
        if (auto* g = o->AsGeometry()) {
            auto* skin = g->GetGeometryRuntimeData().skinInstance.get();
            if (skin && skin->skinData && skin->bones) {
                const std::uint32_t n = std::min<std::uint32_t>(skin->skinData->bones, 512);
                std::string same, copies;
                for (std::uint32_t i = 0; i < n; ++i) {
                    auto* bone = skin->bones[i];
                    if (!bone) bone = OwnerOfWorld(skin->boneWorldTransforms ? skin->boneWorldTransforms[i] : nullptr);
                    if (!bone) continue;
                    for (auto& [key, sk] : m_mouthBones) {
                        if (bone->name != key) continue;
                        if (bone == sk.get()) {
                            same += std::format("{}{}", same.empty() ? "" : ", ", key.c_str());
                        } else {
                            copies += std::format("{}{}", copies.empty() ? "" : ", ", key.c_str());
                            bool have = false;
                            for (auto& [cp, skn] : m_boneCopies) have = have || cp.get() == bone;
                            if (!have) m_boneCopies.emplace_back(RE::NiPointer<RE::NiAVObject>(bone), sk);
                        }
                        break;
                    }
                }
                const void* id = o;
                if ((!same.empty() || !copies.empty()) && std::find(m_skinSeen.begin(), m_skinSeen.end(), id) == m_skinSeen.end() &&
                    m_skinSeen.size() < 40) {
                    m_skinSeen.push_back(id);
                    spdlog::info("Mouth skin '{}' (under '{}', {} bones{}): skeleton's own [{}] | COPIES [{}]", NodeName(o), NodeName(o->parent), n,
                                 o->GetFlags().any(RE::NiAVObject::Flag::kHidden) ? ", hidden" : "", same, copies);

                    std::string all;
                    for (std::uint32_t i = 0; i < n; ++i) {
                        auto* bone = skin->bones[i];
                        const RE::NiTransform* wt = skin->boneWorldTransforms ? skin->boneWorldTransforms[i] : nullptr;
                        const char* tag = "?";
                        if (!bone) {
                            auto* ow = OwnerOfWorld(wt);
                            std::string what = "NULL, transform -> none";
                            if (ow) {
                                const char* t2 = "not a mouth bone";
                                for (auto& [key, sk] : m_mouthBones)
                                    if (ow == sk.get()) t2 = "the SKELETON's";
                                    else if (ow->name == key) t2 = "a COPY";
                                what = std::format("NULL, transform -> '{}' {} parent '{}' = {}", NodeName(ow), fmt::ptr(ow), NodeName(ow->parent), t2);
                            } else if (wt) {
                                what = std::format("NULL, transform at {} (no node found)", fmt::ptr(wt));
                            }
                            all += std::format(" [{}] {}", i, what);
                            continue;
                        } else {
                            tag = "not a mouth bone";
                            for (auto& [key, sk] : m_mouthBones)
                                if (bone == sk.get()) tag = "skeleton's";
                                else if (bone->name == key) tag = "COPY";
                        }
                        all += std::format(" [{}] '{}' {} parent '{}' {}{}", i, bone ? NodeName(bone) : "-", fmt::ptr(bone),
                                           bone ? NodeName(bone->parent) : "-", tag,
                                           wt && bone && wt != &bone->world ? " (world transform read ELSEWHERE)" : "");
                    }
                    spdlog::info("Mouth skin '{}' bones:{}", NodeName(o), all);
                    std::string named;
                    for (auto& [key, sk] : m_mouthBones)
                        named += std::format(" '{}' {} parent '{}';", key.c_str(), fmt::ptr(sk.get()), sk ? NodeName(sk->parent) : "-");
                    if (m_skinSeen.size() == 1) spdlog::info("Mouth: the skeleton's bones by name:{}", named);
                }
            }
        }
        if (auto* node = o->AsNode())
            for (auto& ch : node->GetChildren()) walk(ch.get(), depth + 1);
    };
    walk(a_droot, 0);
}

void Flight::TongueOnJaw(RE::NiAVObject* a_droot, const Config& c) {
    (void)a_droot;
    auto* jaw = m_jaw.get();
    auto* n1 = m_tongue1.get();
    auto* n2 = m_tongue2.get();
    RE::NiUpdateData ud{};
    const float e = c.tongueFloored ? m_jawOpen * m_jawOpen * (3.0f - 2.0f * m_jawOpen) : 0.0f;
    if (jaw && n1 && e > 0.0f && MFinite(jaw->world) && MFinite(n1->world)) {
        if (!m_tongueMoved) {
            m_tongueRest1 = n1->local.rotate;
            if (n2) m_tongueRest2 = n2->local.rotate;
        }
        n1->local.rotate = BlendRot(m_tongueRest1, RotZ((-12.0f + clampf(c.tongueFloorDeg, -40.0f, 40.0f)) * kDeg), e);
        if (n2) n2->local.rotate = BlendRot(m_tongueRest2, RotZ(10.0f * kDeg), e);
        m_tongueMoved = true;
        n1->Update(ud);
    }

    for (auto& [cp, sk] : m_boneCopies) {
        auto* copy = cp.get();
        auto* bone = sk.get();
        if (!copy || !bone || !MFinite(bone->world)) continue;
        PlaceWorld(copy, bone->world);
        copy->Update(ud);
    }
    if (!m_boneCopies.empty() && !m_tongueCopyLogged) {
        m_tongueCopyLogged = true;
        spdlog::info("Mouth: {} copied bone(s) put on the skeleton's bones every frame", m_boneCopies.size());
    }

    for (auto& lt : m_leafTransforms) {
        auto* skin = lt.skin.get();
        auto* bone = lt.bone.get();
        if (!skin || !bone || !skin->skinData || !skin->boneWorldTransforms || lt.index >= skin->skinData->bones) continue;
        if (skin->bones && skin->bones[lt.index]) continue;
        auto* wt = const_cast<RE::NiTransform*>(skin->boneWorldTransforms[lt.index]);
        if (!wt || !MFinite(bone->world)) continue;
        if (!lt.written) lt.saved = *wt;
        lt.written = true;
        *wt = bone->world;
    }
}

void Flight::MatchMouthLeafTransforms(RE::NiAVObject* a_droot) {
    m_leafTransforms.clear();
    std::string log;
    int unmatched = 0;
    std::function<void(RE::NiAVObject*, int)> walk = [&](RE::NiAVObject* o, int depth) {
        if (!o || depth > 24) return;
        if (auto* g = o->AsGeometry()) {
            auto* skin = g->GetGeometryRuntimeData().skinInstance.get();
            if (skin && skin->skinData && skin->bones && skin->boneWorldTransforms) {
                const std::uint32_t n = std::min<std::uint32_t>(skin->skinData->bones, 512);
                for (std::uint32_t i = 0; i < n; ++i) {
                    if (skin->bones[i]) continue;
                    const RE::NiTransform* wt = skin->boneWorldTransforms[i];
                    if (!wt || !Finite(wt->translate)) continue;
                    RE::NiAVObject* best = nullptr;
                    float bestD = 0.5f;
                    for (auto& [key, sk] : m_mouthBones) {
                        if (!sk || !Finite(sk->world.translate)) continue;
                        const float dd = (sk->world.translate - wt->translate).Length();
                        if (dd < bestD) {
                            bestD = dd;
                            best = sk.get();
                        }
                    }

                    if (!best) {
                        if (m_jawHead && (m_jawHead->world.translate - wt->translate).Length() < 250.0f * std::max(0.1f, m_jawHead->world.scale)) ++unmatched;
                        continue;
                    }
                    LeafTransform lt;
                    lt.skin = RE::NiPointer<RE::NiSkinInstance>(skin);
                    lt.index = i;
                    lt.bone = RE::NiPointer<RE::NiAVObject>(best);
                    m_leafTransforms.push_back(std::move(lt));
                    log += std::format(" {}[{}]={} ({:.2f})", NodeName(o), i, NodeName(best), bestD);
                }
            }
        }
        if (auto* node = o->AsNode())
            for (auto& ch : node->GetChildren()) walk(ch.get(), depth + 1);
    };
    walk(a_droot, 0);
    if (m_leafLogs < 3) {
        ++m_leafLogs;
        spdlog::info("Mouth: {} end-of-chain transform(s) matched to the skeleton's mouth bones:{}; {} near the head left unmatched",
                     m_leafTransforms.size(), log.empty() ? " none" : log, unmatched);
    }
}

void Flight::OpenJawForBreath(RE::NiAVObject* a_droot, float a_dt, const Config& c) {
    const bool ball = m_time < m_ballJawUntil;
    const bool radarRoar = m_time < m_radarJawUntil;
    const bool want = c.breathJawDeg > 0.0f && ((c.breathOpenJaw && m_breathMode != BreathMode::kNone) || ball || radarRoar);
    m_jawOpen = clampf(m_jawOpen + (want ? (ball ? 20.0f : 8.0f) : -5.0f) * clampf(a_dt, 0.0f, 0.1f), 0.0f, 1.0f);

    if (a_droot && a_droot != m_jawRoot.get()) {
        m_jawRoot.reset(a_droot);
        m_jaw = RE::NiPointer<RE::NiAVObject>(a_droot->GetObjectByName(RE::BSFixedString("NPC Jaw")));
        m_jawHead = RE::NiPointer<RE::NiAVObject>(a_droot->GetObjectByName(RE::BSFixedString("NPC Head")));
        m_jawMag = RE::NiPointer<RE::NiAVObject>(a_droot->GetObjectByName(RE::BSFixedString("NPC Head MagicNode [Hmag]")));
        m_tongue1 = RE::NiPointer<RE::NiAVObject>(a_droot->GetObjectByName(RE::BSFixedString("NPC Tongue1")));
        m_tongue2 = RE::NiPointer<RE::NiAVObject>(a_droot->GetObjectByName(RE::BSFixedString("NPC Tongue2")));
        m_tongueMoved = false;
        FindTongueSkinBones(a_droot);
        if ((!m_jaw || !m_jawHead) && !m_jawLogged) {
            m_jawLogged = true;
            spdlog::warn("Breath: the dragon has no 'NPC Jaw' / 'NPC Head' bone - the mouth is left to the animation");
        }
    }
    if (m_jawOpen <= 0.0f || !a_droot) {
        hooks::NoteJawOpen(0.0f);
        return;
    }
    auto* jaw = m_jaw.get();
    auto* head = m_jawHead.get();

    if (!jaw || !head || !jaw->parent || !MFinite(jaw->world) || !MFinite(head->world)) {
        hooks::NoteJawOpen(0.0f);
        return;
    }

    const float e = m_jawOpen * m_jawOpen * (3.0f - 2.0f * m_jawOpen);
    const float ang = clampf(c.breathJawDeg, 0.0f, 45.0f) * kDeg * e;
    if (!m_jawMoved) {
        m_jawRest = jaw->local.rotate;
        m_jawMoved = true;
    }
    {
        M3 rz{};
        rz.entry[0][0] = std::cos(ang); rz.entry[0][1] = -std::sin(ang); rz.entry[0][2] = 0.0f;
        rz.entry[1][0] = std::sin(ang); rz.entry[1][1] = std::cos(ang);  rz.entry[1][2] = 0.0f;
        rz.entry[2][0] = 0.0f;          rz.entry[2][1] = 0.0f;           rz.entry[2][2] = 1.0f;
        jaw->local.rotate = MMul(jaw->local.rotate, rz);
    }
    RE::NiUpdateData ud{};
    jaw->Update(ud);
    hooks::NoteJawOpen(ang);
    if (!m_jawLogged) {
        m_jawLogged = true;
        spdlog::info("Breath: jaw opened ({:.0f} deg) while breathing", ang / kDeg);
    }
}

namespace {
void QFromM(const RE::NiMatrix3& m, float q[4]) {
    const float tr = m.entry[0][0] + m.entry[1][1] + m.entry[2][2];
    if (tr > 0.0f) {
        const float s = std::sqrt(tr + 1.0f) * 2.0f;
        q[3] = 0.25f * s;
        q[0] = (m.entry[2][1] - m.entry[1][2]) / s;
        q[1] = (m.entry[0][2] - m.entry[2][0]) / s;
        q[2] = (m.entry[1][0] - m.entry[0][1]) / s;
    } else if (m.entry[0][0] > m.entry[1][1] && m.entry[0][0] > m.entry[2][2]) {
        const float s = std::sqrt(1.0f + m.entry[0][0] - m.entry[1][1] - m.entry[2][2]) * 2.0f;
        q[3] = (m.entry[2][1] - m.entry[1][2]) / s;
        q[0] = 0.25f * s;
        q[1] = (m.entry[0][1] + m.entry[1][0]) / s;
        q[2] = (m.entry[0][2] + m.entry[2][0]) / s;
    } else if (m.entry[1][1] > m.entry[2][2]) {
        const float s = std::sqrt(1.0f + m.entry[1][1] - m.entry[0][0] - m.entry[2][2]) * 2.0f;
        q[3] = (m.entry[0][2] - m.entry[2][0]) / s;
        q[0] = (m.entry[0][1] + m.entry[1][0]) / s;
        q[1] = 0.25f * s;
        q[2] = (m.entry[1][2] + m.entry[2][1]) / s;
    } else {
        const float s = std::sqrt(1.0f + m.entry[2][2] - m.entry[0][0] - m.entry[1][1]) * 2.0f;
        q[3] = (m.entry[1][0] - m.entry[0][1]) / s;
        q[0] = (m.entry[0][2] + m.entry[2][0]) / s;
        q[1] = (m.entry[1][2] + m.entry[2][1]) / s;
        q[2] = 0.25f * s;
    }
    const float l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (l > 1e-6f)
        for (int i = 0; i < 4; ++i) q[i] /= l;
}
RE::NiMatrix3 MFromQ(const float q[4]) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    RE::NiMatrix3 m{};
    m.entry[0][0] = 1 - 2 * (y * y + z * z); m.entry[0][1] = 2 * (x * y - z * w);     m.entry[0][2] = 2 * (x * z + y * w);
    m.entry[1][0] = 2 * (x * y + z * w);     m.entry[1][1] = 1 - 2 * (x * x + z * z); m.entry[1][2] = 2 * (y * z - x * w);
    m.entry[2][0] = 2 * (x * z - y * w);     m.entry[2][1] = 2 * (y * z + x * w);     m.entry[2][2] = 1 - 2 * (x * x + y * y);
    return m;
}
void QSlerp(const float a[4], const float b0[4], float t, float out[4]) {
    float b[4] = {b0[0], b0[1], b0[2], b0[3]};
    float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (d < 0.0f) {
        d = -d;
        for (auto& v : b) v = -v;
    }
    float ka = 1.0f - t, kb = t;
    if (d < 0.9995f) {
        const float th = std::acos(std::min(d, 1.0f));
        const float s = std::sin(th);
        ka = std::sin((1.0f - t) * th) / s;
        kb = std::sin(t * th) / s;
    }
    float l = 0.0f;
    for (int i = 0; i < 4; ++i) {
        out[i] = ka * a[i] + kb * b[i];
        l += out[i] * out[i];
    }
    l = std::sqrt(l);
    if (l > 1e-6f)
        for (int i = 0; i < 4; ++i) out[i] /= l;
}
constexpr const char* kSteadyBones[] = {"NPC Neck5", "NPC NeckHub", "NPC Head"};
}

void Flight::SteadyHeadForBreath(RE::NiAVObject* a_droot, float a_dt, const Config& c) {
    const bool aimWant = (c.breathHeadFollowJet == 2 && m_breathMode != BreathMode::kNone) ||
                         (c.breathHeadFollowJet >= 1 && m_breathMode == BreathMode::kDownward);
    const bool want = (c.breathSteadyHead && m_breathMode != BreathMode::kNone) || aimWant;
    const float dt = clampf(a_dt, 0.0f, 0.1f);
    m_headAimW = clampf(m_headAimW + (aimWant ? 3.0f : -1.0f) * dt, 0.0f, 1.0f);
    if (aimWant) {
        const RE::NiPoint3 tgt = m_breathMode == BreathMode::kDownward && Finite(m_downAimPoint) ? m_downAimPoint : m_aimPoint;
        if (auto* hd = m_steady[2].node.get(); hd && Finite(tgt)) {
            RE::NiPoint3 v = tgt - hd->world.translate;
            if (v.Length() > 1.0f) m_headAimDir = v / v.Length();
        }
    }

    m_steadyHold = clampf(m_steadyHold + (want ? 4.0f : -1.0f) * dt, 0.0f, 1.0f);
    if (a_droot && a_droot != m_steadyRoot.get()) {
        m_steadyRoot.reset(a_droot);
        m_steadyBody = RE::NiPointer<RE::NiAVObject>(a_droot->GetObjectByName(RE::BSFixedString("NPC Hub01")));
        for (std::size_t i = 0; i < m_steady.size(); ++i) {
            m_steady[i].node = RE::NiPointer<RE::NiAVObject>(a_droot->GetObjectByName(RE::BSFixedString(kSteadyBones[i])));
            m_steady[i].moved = false;
        }
        m_steadyInit = false;
    }
    if (m_steadyHold <= 0.0f || !a_droot || dt <= 0.0f) {
        m_steadyInit = false;
        return;
    }
    auto* body = m_steadyBody.get();
    auto* head = m_steady[2].node.get();
    if (!body || !head || !MFinite(body->world) || !MFinite(head->world)) return;
    for (auto& b : m_steady)
        if (!b.node || !b.node->parent || !MFinite(b.node->world)) return;

    float qRel[4];
    QFromM(MMul(MT(body->world.rotate), head->world.rotate), qRel);
    if (!m_steadyInit) std::copy(qRel, qRel + 4, m_steadyQ);
    else QSlerp(m_steadyQ, qRel, 1.0f - std::exp(-dt / clampf(c.breathSteadyHeadSec, 0.1f, 2.0f)), m_steadyQ);
    m_steadyInit = true;
    const float w = m_steadyHold * m_steadyHold * (3.0f - 2.0f * m_steadyHold);
    float qWant[4];
    QSlerp(qRel, c.breathSteadyHead ? m_steadyQ : qRel, w, qWant);
    RE::NiMatrix3 headWant = MMul(body->world.rotate, MFromQ(qWant));

    if (m_headAimW > 0.0f && m_headAimDir.Length() > 0.5f) {
        RE::NiPoint3 snout{headWant.entry[0][0], headWant.entry[1][0], headWant.entry[2][0]};
        const float sl = snout.Length();
        if (sl > 1e-4f) {
            snout = snout / sl;
            RE::NiPoint3 ax{snout.y * m_headAimDir.z - snout.z * m_headAimDir.y, snout.z * m_headAimDir.x - snout.x * m_headAimDir.z,
                            snout.x * m_headAimDir.y - snout.y * m_headAimDir.x};
            const float axl = ax.Length();
            const float full = std::atan2(axl, clampf(snout.Dot(m_headAimDir), -1.0f, 1.0f));
            if (axl > 1e-4f && full > 1e-3f) {
                ax = ax / axl;
                const float hw = m_headAimW * m_headAimW * (3.0f - 2.0f * m_headAimW);
                const float ang = std::min(full, clampf(c.breathHeadFollowMaxDeg, 0.0f, 90.0f) * kDeg) * hw;
                const float co = std::cos(ang), si = std::sin(ang), t = 1.0f - co;
                M3 R{};
                R.entry[0][0] = t * ax.x * ax.x + co;        R.entry[0][1] = t * ax.x * ax.y - si * ax.z; R.entry[0][2] = t * ax.x * ax.z + si * ax.y;
                R.entry[1][0] = t * ax.x * ax.y + si * ax.z; R.entry[1][1] = t * ax.y * ax.y + co;        R.entry[1][2] = t * ax.y * ax.z - si * ax.x;
                R.entry[2][0] = t * ax.x * ax.z - si * ax.y; R.entry[2][1] = t * ax.y * ax.z + si * ax.x; R.entry[2][2] = t * ax.z * ax.z + co;
                headWant = MMul(R, headWant);
            }
        }
    }

    float qC[4];
    QFromM(MMul(headWant, MT(head->world.rotate)), qC);
    const float qI[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float qD[4];
    QSlerp(qI, qC, 1.0f / 3.0f, qD);
    const RE::NiMatrix3 D = MFromQ(qD);
    RE::NiUpdateData ud{};
    for (auto& b : m_steady) {
        auto* n = b.node.get();
        b.anim = n->local.rotate;
        b.moved = true;
        n->local.rotate = MMul(MT(n->parent->world.rotate), MMul(D, n->world.rotate));
        n->Update(ud);
    }
    if (!m_steadyLogged) {
        m_steadyLogged = true;
        spdlog::info("Breath: head held steady while breathing (Neck5 / NeckHub / Head, smoothed over {:.2f} s; the seat on Neck4 untouched)",
                     c.breathSteadyHeadSec);
    }
}

void Flight::RestoreSteadyHead() {
    bool any = false;
    for (auto it = m_steady.rbegin(); it != m_steady.rend(); ++it) {
        if (!it->moved) continue;
        it->moved = false;
        if (auto* n = it->node.get()) {
            n->local.rotate = it->anim;
            any = true;
        }
    }
    if (any)
        if (auto* first = m_steady[0].node.get()) {
            RE::NiUpdateData ud{};
            first->Update(ud);
        }
}

void Flight::RestoreJaw() {
    for (auto it = m_leafTransforms.rbegin(); it != m_leafTransforms.rend(); ++it) {
        auto& lt = *it;
        if (!lt.written) continue;
        lt.written = false;
        auto* skin = lt.skin.get();
        if (!skin || !skin->skinData || !skin->boneWorldTransforms || lt.index >= skin->skinData->bones) continue;
        if (auto* wt = const_cast<RE::NiTransform*>(skin->boneWorldTransforms[lt.index])) *wt = lt.saved;
    }
    hooks::NoteJawRestored();
    if (m_tongueMoved) {
        m_tongueMoved = false;
        if (auto* t = m_tongue1.get()) t->local.rotate = m_tongueRest1;
        if (auto* t = m_tongue2.get()) t->local.rotate = m_tongueRest2;
        if (!m_jawMoved)
            if (auto* j = m_jaw.get()) {
                RE::NiUpdateData ud{};
                j->Update(ud);
            }
    }
    if (!m_jawMoved) return;
    m_jawMoved = false;
    if (auto* j = m_jaw.get()) {
        j->local.rotate = m_jawRest;
        RE::NiUpdateData ud{};
        j->Update(ud);
    }
}

void Flight::HideColdBreath(RE::NiAVObject* a_droot) {
    const std::uint64_t now = ::GetTickCount64();

    if (a_droot != m_breathRoot || now >= m_breathScanAt) {
        m_breathScanAt = now;
        m_breathRoot = a_droot;
        m_breathNodes.clear();
        std::function<void(RE::NiAVObject*, int)> walk = [&](RE::NiAVObject* o, int depth) {
            if (!o || depth > 40) return;
            const char* n = o->name.c_str();
            if (n && _strnicmp(n, "TFXManBreath", 12) == 0) {
                m_breathNodes.emplace_back(o);
                return;
            }
            if (auto* node = o->AsNode()) {
                for (auto& ch : node->GetChildren()) walk(ch.get(), depth + 1);
            }
        };
        walk(a_droot, 0);
        if (!m_breathNodes.empty() && !m_breathLogged) {
            m_breathLogged = true;
            spdlog::info("Wet and Cold cold-breath puff found on the ridden dragon ('{}', parent '{}') - hidden", m_breathNodes[0]->name.c_str(),
                         m_breathNodes[0]->parent ? m_breathNodes[0]->parent->name.c_str() : "-");
        }
    }
    for (auto& n : m_breathNodes) {
        if (n && !n->GetAppCulled()) n->SetAppCulled(true);
    }
}

void Flight::ScanDragonEffects(RE::Actor* d, const Config& c) {
    const std::uint64_t now = ::GetTickCount64();
    if (now < m_effectScanAt) {
        for (auto& o : m_hiddenEffects) {
            if (o && !o->GetAppCulled()) o->SetAppCulled(true);
        }
        return;
    }
    m_effectScanAt = now;
    m_hiddenEffects.clear();
    m_sonarArtRoot = nullptr;
    auto* pls = RE::ProcessLists::GetSingleton();
    if (!pls || !d) return;
    const RE::FormID dragon = d->GetFormID();

    const bool roarProbe = c.logProbe && m_time < m_roarProbeUntil.load();
    const float sinceRoar = m_time - m_roarProbeUntil.load() + 5.0f;
    if (m_roarSeenReset.exchange(false)) m_roarSeen.clear();
    auto* droot = d->Get3D(false);
    const RE::NiPoint3 dpos = droot ? droot->world.translate : d->GetPosition();
    const auto nearDragon = [&](RE::TESObjectREFR* r) { return r && (r->GetPosition() - dpos).Length() < 2500.0f; };
    pls->ForEachModelEffect([&](RE::ModelReferenceEffect* ePtr) {
        if (!ePtr) return RE::BSContainer::ForEachResult::kContinue;
        RE::ModelReferenceEffect& e = *ePtr;
        auto t = e.target.get();
        if (!t || e.finished) return RE::BSContainer::ForEachResult::kContinue;
        const bool onDragon = t->GetFormID() == dragon;

        const bool onRider = t->IsPlayerRef();
        if (!onDragon && !onRider && !(roarProbe && nearDragon(t.get()))) return RE::BSContainer::ForEachResult::kContinue;
        const char* model = e.artObject ? e.artObject->GetModel() : nullptr;
        std::string path = model ? model : "?";
        std::string low = path;
        for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        const bool hide = (onDragon || onRider) && c.hideColdBreath && low.find("coldbreath") != std::string::npos;
        if (roarProbe && m_roarSeen.insert(&e).second && m_roarSeen.size() < 200)
            spdlog::info("Roar probe +{:.2f} s: model effect '{}' (art {:08X}) on {} ({:08X})", sinceRoar, path, e.artObject ? e.artObject->GetFormID() : 0,
                         t->GetName(), t->GetFormID());
        if ((onDragon || (onRider && hide)) && m_effectsSeen.insert(low).second && m_effectsSeen.size() < 60) {
            spdlog::info("Effect on the {}: art {:08X} '{}'{}", onDragon ? "ridden dragon" : "rider", e.artObject ? e.artObject->GetFormID() : 0, path,
                         hide ? " - Wet and Cold cold breath, hidden" : "");
        }
        if (hide) {
            if (auto* o = e.artObject3D.get()) {
                o->SetAppCulled(true);
                m_hiddenEffects.emplace_back(o);
            }
        } else if (onDragon && e.artObject && e.artObject->GetFormID() == 0x0007534B) {
            if (auto* o = e.artObject3D.get()) {
                m_sonarArtRoot = o;
            }
        }
        return RE::BSContainer::ForEachResult::kContinue;
    });
    if (!roarProbe) return;
    pls->ForEachShaderEffect([&](RE::ShaderReferenceEffect* ePtr) {
        if (!ePtr) return RE::BSContainer::ForEachResult::kContinue;
        RE::ShaderReferenceEffect& e = *ePtr;
        auto t = e.target.get();
        if (!t || e.finished || !nearDragon(t.get()) || !m_roarSeen.insert(&e).second || m_roarSeen.size() >= 200) return RE::BSContainer::ForEachResult::kContinue;
        spdlog::info("Roar probe +{:.2f} s: effect shader {:08X} on {} ({:08X})", sinceRoar, e.effectData ? e.effectData->GetFormID() : 0, t->GetName(),
                     t->GetFormID());
        return RE::BSContainer::ForEachResult::kContinue;
    });
    {
        RE::BSSpinLockGuard g(pls->globalEffectsLock);
        for (auto& te : pls->globalTempEffects) {
            auto* p = te ? netimmerse_cast<RE::BSTempEffectParticle*>(te.get()) : nullptr;
            if (!p || !m_roarSeen.insert(p).second || m_roarSeen.size() >= 200) continue;
            auto* o = p->particleObject.get();
            if (!o) continue;
            const float dist = (o->world.translate - dpos).Length();
            if (dist > 2500.0f) continue;
            spdlog::info("Roar probe +{:.2f} s: world particle '{}' {:.0f} units from the dragon (impact data {:08X})", sinceRoar,
                         p->modelName ? p->modelName : "?", dist, p->impactData ? p->impactData->GetFormID() : 0);
        }
    }
}

void Flight::PreRender() {
    perf::Scope perfScope(perf::kPreRender);
    hooks::BreathOrderSample(1);
    hooks::CatchStrayBreath();
    ++m_frameNo;
    {
        perf::Scope wakeScope(perf::kWake);
        wake::Update();
    }
    UpdateVoiceCaptures();
    audio::Tick();
    m_preValid = false;
    {
        LARGE_INTEGER q, f;
        ::QueryPerformanceCounter(&q);
        ::QueryPerformanceFrequency(&f);
        if (m_lastFrameQpc != 0) {
            m_lastFrameMs = static_cast<float>(q.QuadPart - m_lastFrameQpc) * 1000.0f / static_cast<float>(f.QuadPart);
            m_frameMsMax = std::max(m_frameMsMax, m_lastFrameMs);
            perf::Frame(m_lastFrameMs, m_dragonID != 0, wake::Count(), treeshake::Count(), Cfg().perfLogSeconds);
        }
        m_lastFrameQpc = q.QuadPart;
    }
    auto* pl = RE::PlayerCharacter::GetSingleton();
    if (!pl) return;
    const bool riding = m_dragonID != 0;
    WatchPlayer(pl, riding);
    auto* rroot = pl->Get3D(false);
    if (ReloadConfigIfChanged()) {
        const Config& n = Cfg();
        spdlog::warn("INI re-read while running: riderLatch={} gearCalm={} renderGuard={} skyRider={} gridLead={:.2f} leash({:.0f}-{:.0f} at {:.0f}) terrainHold={} "
                     "earlyPlace={} loaderBudgetMs={} boostSpeed={:.0f} apRun={}", n.riderLatch, n.gearCalm, n.renderGuard, n.skyRider, n.gridLead, n.leashStart,
                     n.leashEnd, n.leashSpeed, n.terrainHold, n.earlyPlace, n.loaderBudgetMs, n.boostSpeed, n.apRun);
    }
    const Config c = CfgSnapshot();
    if (c.apEnable && c.apRun != m_apRunSeen) {
        m_apRunSeen = c.apRun;
        if (riding) {
            m_apDone = false;
            m_apLegStart = m_time;
            spdlog::warn("AUTOPILOT: leg {} - heading {:.0f} deg, {} for {:.0f} s at {:.0f} above ground, heading swing {:.0f} deg / {:.1f} s, aim swing {:.0f} deg / {:.1f} s | {}",
                         c.apRun, c.apHeadingDeg, c.apBoost ? "boost" : "cruise", c.apFlySeconds, c.apAltitude, c.apSweepDeg, c.apSweepPeriod,
                         c.apAimSweepDeg, c.apAimSweepPeriod, PlayerStateText());
        }
    }
    const bool inHoverTrans = riding && m_enabled && c.useHoverAnimation &&
                              ((m_hovering && m_time - m_hoverEnteredAt < 2.0f) || (!m_hovering && m_time - m_hoverExitedAt < 2.0f));

    LoaderBudget(riding && (m_mode == Mode::kFlying || m_mode == Mode::kDescending) && (!inHoverTrans || m_outDist > 0.0f), c);
    {
        const Mode md = m_mode;
        const bool airborne = riding && (md == Mode::kFlying || md == Mode::kDescending || md == Mode::kTakingOff || md == Mode::kLanding);

        auto dr = riding ? m_dragon.get() : RE::NiPointer<RE::Actor>{};
        perf::Scope treeScope(perf::kWake);
        treeshake::Update(dr.get(), airborne, m_vel, clampf(m_lastFrameMs * 0.001f, 0.0f, 0.1f), c, !inHoverTrans);
    }
    if (c.frameProbe) {
        if (m_rtDumpSeen < 0) m_rtDumpSeen = c.rtDump;
        if (m_ftSeen < 0) m_ftSeen = c.frameTrace;
        if (c.frameTrace != m_ftSeen) {
            m_ftSeen = c.frameTrace;
            if (riding && c.frameTrace > 0 && m_ftLeft == 0) {
                m_ftRows.clear();
                m_ftLeft = 91;
            }
        }
        if (c.rtDump != m_rtDumpSeen) {
            m_rtDumpSeen = c.rtDump;
            if (riding && c.rtDump > 0 && m_rtDumpLeft == 0) {
                m_rtDumpRun = c.rtDump;
                m_rtDumpLeft = 3;
                spdlog::warn("RT dump {}: the next three frames | {}", c.rtDump, PlayerStateText());
            }
        }
        if (riding && rroot && rroot == m_drawnRiderRoot && m_drawnFrame + 1 == m_frameNo) {
            std::size_t i = 0;
            CensusWalk(rroot, m_drawnRider, i, m_census, m_censusBones, 0);
        }
        if (auto* cam = RE::Main::WorldRootCamera()) {
            m_preCam = cam->world.translate;
            m_preCamValid = true;
        }
    }

    bool gearHold = riding;
    bool mountKnown = false;
    if (!riding) {
        RE::NiPointer<RE::Actor> m;
        if (pl->GetMount(m) && m && IsFlyer(m.get())) gearHold = mountKnown = true;
    }
    const std::uint64_t tick = ::GetTickCount64();

    float gearWeight = 0.0f;
    const bool gearRide = gearHold;
    if (gearHold) {
        m_gearHoldUntil = tick + 2000;
        m_gearHoldMax = tick + 9000;
        gearWeight = 1.0f;
    } else {
        const std::uint64_t until = m_gearHoldUntil.load();
        if (tick < until) {
            gearHold = true;
            gearWeight = 1.0f;
        } else if (tick < until + 1000) {
            gearHold = true;
            const float k = static_cast<float>(tick - until) / 1000.0f;
            gearWeight = 1.0f - k * k * (3.0f - 2.0f * k);
        }
    }

    const bool mountProbe = c.frameProbe && !riding && rroot;
    float mpDev = -1.0f;
    if (mountProbe) {
        if (rroot != m_mountProbeRoot) {
            m_mountProbeRoot = rroot;
            m_mpMov = RE::NiPointer<RE::NiAVObject>(rroot->GetObjectByName(RE::BSFixedString("MOV WeaponBackDefault")));
            m_mpBack = RE::NiPointer<RE::NiAVObject>(rroot->GetObjectByName(RE::BSFixedString("WeaponBack")));
            m_mpSpine = RE::NiPointer<RE::NiAVObject>(rroot->GetObjectByName(RE::BSFixedString("NPC Spine2 [Spn2]")));
        }
        if (m_mpMov) {
            for (const auto& g : m_gearNodes) {
                if (g.node.get() == m_mpMov.get() && g.haveRest) {
                    mpDev = AngleDeg(g.rest.rotate, m_mpMov->local.rotate);
                    break;
                }
            }
        }
    }
    const int heldBefore = m_gearHeld;
    GearTick(pl, rroot, c, gearHold, gearWeight);
    if (!gearRide && gearHold && gearWeight >= 1.0f && m_gearDevNow > 25.0f && tick < m_gearHoldMax) {
        const std::uint64_t until = m_gearHoldUntil.load();
        if (until < tick + 400) m_gearHoldUntil = tick + 400;
    }
    if (m_smpRestorePending && (!gearHold || tick > m_smpRestoreBy)) {
        m_smpRestorePending = false;
        spdlog::info("Rider's gear let go {:.1f} s after the ride (IED's worst node {:.0f} deg from rest): SMP physics back on",
                     static_cast<float>(tick + 12000 - m_smpRestoreBy) / 1000.0f, m_gearDevNow);
        smp::Restore(pl);
    }
    if (mountProbe && m_mpBack && m_mpSpine) {
        const float rel = AngleDeg(m_mpSpine->world.rotate, m_mpBack->world.rotate);
        if (!gearHold) {
            m_mpOnFoot = rel;
            if (!m_mountRows.empty()) DumpMountTrace();
        } else if (m_mountRows.size() < 400) {
            MountRow r;
            if (m_mountProbeStart == 0) m_mountProbeStart = tick;
            r.t = static_cast<float>(tick - m_mountProbeStart) * 0.001f;
            r.devDeg = mpDev;
            r.relPre = rel;
            r.held = m_gearHeld - heldBefore;
            r.worldStep = (rroot->world.translate - m_mpLastPos).Length();
            r.parent = m_mpBack->parent ? m_mpBack->parent->name.c_str() : "-";
            r.sit = static_cast<int>(pl->AsActorState()->GetSitSleepState());
            r.mount = mountKnown;
            if (auto* pc = RE::PlayerCamera::GetSingleton(); pc && pc->currentState) r.camState = static_cast<int>(pc->currentState->id);
            m_mountRows.push_back(std::move(r));
        }
        m_mpLastPos = rroot->world.translate;
    } else if (!m_mountRows.empty()) {
        DumpMountTrace();
    }
    if (!riding) {
        if (!m_leafTransforms.empty() || !m_boneCopies.empty()) {
            m_leafTransforms.clear();
            m_boneCopies.clear();
        }
        hooks::SyncExternalCameraAPIs(false, false);
        m_drawnDragon.clear();
        m_drawnCam.clear();
        m_drawnCamRoot = nullptr;
        if (!gearHold || !rroot) {
            if (!gearHold) m_gearLogged = false;
            m_drawnRider.clear();
            m_drawnRiderRoot = nullptr;
            return;
        }

        StampDrawn(rroot, m_drawnRider, c.motionFix && rroot == m_drawnRiderRoot && m_drawnFrame + 1 == m_frameNo);
        m_drawnRiderRoot = rroot;
        m_drawnFrame = m_frameNo;
        return;
    }
    auto d = m_dragon.get();
    auto* droot = d ? d->Get3D(false) : nullptr;

    if (droot != m_jawRoot.get() && (!m_leafTransforms.empty() || !m_boneCopies.empty())) {
        m_leafTransforms.clear();
        m_boneCopies.clear();
    }
    if (droot && c.hideColdBreath) HideColdBreath(droot);
    if (d) ScanDragonEffects(d.get(), c);

    if (droot) {
        if (droot->GetAppCulled()) droot->SetAppCulled(false);
        droot->GetFlags().set(RE::NiAVObject::Flag::kAlwaysDraw, RE::NiAVObject::Flag::kIgnoreFade);
        if (!std::isfinite(droot->fadeAmount) || droot->fadeAmount < 1.0f) droot->fadeAmount = 1.0f;
        if (auto* fn = droot->AsFadeNode()) {
            auto& frt = fn->GetRuntimeData();
            if (!std::isfinite(frt.currentFade) || frt.currentFade < 1.0f) frt.currentFade = 1.0f;
        }
        if (MFinite(droot->world)) {
            if (!Finite(droot->worldBound.center) || (droot->worldBound.center - droot->world.translate).Length() > 2500.0f) {
                droot->worldBound.center = droot->world.translate;
            }
            if (!std::isfinite(droot->worldBound.radius) || droot->worldBound.radius < 1200.0f) {
                droot->worldBound.radius = 1800.0f;
            }
        }
    }
    auto* saddle = SaddleOf(droot);

    if (droot && MFinite(droot->world)) {
        RE::NiPoint3 sonarCenter = droot->world.translate + RE::NiPoint3{0.0f, 0.0f, 240.0f};
        if (m_hubNode && MFinite(m_hubNode->world)) {
            sonarCenter = m_hubNode->world.translate;
        } else if (saddle && MFinite(saddle->world)) {
            sonarCenter = saddle->world.translate;
        }
        if (m_sonarArtRoot && c.radarFxScale > 0.01f) {
            if (auto* par = m_sonarArtRoot->parent; par && MFinite(par->world)) {
                const float ps = std::fabs(par->world.scale) > 1e-4f ? par->world.scale : 1.0f;
                const float sc = clampf(c.radarFxScale, 0.05f, 15.0f);
                m_sonarArtRoot->local.translate = MV(MT(par->world.rotate), sonarCenter - par->world.translate) / ps;
                m_sonarArtRoot->local.rotate = MT(par->world.rotate);
                m_sonarArtRoot->local.scale = sc / ps;
                RE::NiUpdateData ud{};
                m_sonarArtRoot->UpdateDownwardPass(ud, 0);
            }
        }
        if (m_radarFx) {
            if (m_radarFx->initialized && m_radarFx->age >= m_radarFx->lifetime) {
                m_radarFx.reset();
            } else if (auto* po = m_radarFx->particleObject.get(); po && po->parent && MFinite(po->parent->world)) {
                const float ps = std::fabs(po->parent->world.scale) > 1e-4f ? po->parent->world.scale : 1.0f;
                po->local.translate = MV(MT(po->parent->world.rotate), sonarCenter - po->parent->world.translate) / ps;
                RE::NiUpdateData ud{};
                po->UpdateDownwardPass(ud, 0);
            }
        }
    } else if (m_radarFx) {
        m_radarFx.reset();
    }
    if (droot && m_jawRoot.get() == droot && (m_leafTransforms.empty() ? m_time - m_skinScanAt > 2.0f : (m_jawOpen > 0.0f && m_time - m_skinScanAt > 0.5f))) {
        m_skinScanAt = m_time;
        ScanMouthSkins(droot);
        MatchMouthLeafTransforms(droot);
    }
    if (droot) SteadyHeadForBreath(droot, m_lastFrameMs * 0.001f, c);
    if (droot) OpenJawForBreath(droot, m_lastFrameMs * 0.001f, c);
    if (droot) TongueOnJaw(droot, c);
    if (d) hooks::MeasureBreathMouth(d.get(), m_vel);
    hooks::ProbeFireballsAtPicture();
    if (d) hooks::HideBreathBehindMouth(d.get());
    if (!rroot || !droot || !saddle) return;
    const RE::NiTransform S = saddle->world;
    const RE::NiTransform R = rroot->world;
    if (!MFinite(S) || !MFinite(R)) return;

    if (m_afterPlValid) {
        m_probe.afterPlayerGap = std::max(m_probe.afterPlayerGap, (m_afterPlR - m_afterPlS).Length());
        m_probe.saddleSincePlayer = std::max(m_probe.saddleSincePlayer, (S.translate - m_afterPlS).Length());
    }
    const LateSeat& L = m_lateSeat;
    RE::NiPoint3 riderNow = R.translate;
    if (L.valid && L.frame + 1 == m_frameNo && L.riderRoot == rroot && L.dragonRoot == droot && L.saddle.get() == saddle &&
        pl->AsActorState()->GetSitSleepState() == RE::SIT_SLEEP_STATE::kIsSitting) {
        const M3 turn = MMul(S.rotate, MT(L.S.rotate));
        const M3 wantRot = MMul(turn, L.R.rotate);
        RE::NiPoint3 want = S.translate + MV(turn, L.R.translate - L.S.translate);
        want += MV(wantRot, RE::NiPoint3{0.0f, c.seatForward, c.seatUp});
        const float gap = (want - R.translate).Length();
        const float ang = AngleDeg(R.rotate, wantRot);
        ++m_probe.n;
        m_probe.gapSum += gap;
        m_probe.gapMax = std::max(m_probe.gapMax, gap);
        m_probe.rotMax = std::max(m_probe.rotMax, ang);
        if (c.riderLatch && gap < 3000.0f && (gap > 0.01f || ang > 0.005f)) {
            const M3 D = MMul(wantRot, MT(R.rotate));
            MoveSubtree(rroot, D, R.translate, want, 0);
            if (auto* par = rroot->parent) {
                const M3 Pt = MT(par->world.rotate);
                const float ps = std::fabs(par->world.scale) > 1e-4f ? par->world.scale : 1.0f;
                rroot->local.rotate = MMul(Pt, rroot->world.rotate);
                rroot->local.translate = MV(Pt, rroot->world.translate - par->world.translate) / ps;
            } else {
                rroot->local.rotate = rroot->world.rotate;
                rroot->local.translate = rroot->world.translate;
            }
            ++m_probe.latched;
            riderNow = want;
        }
    }
    m_preS = S.translate;
    m_preR = riderNow;
    m_preValid = true;
    const RE::NiPoint3 camBefore = RE::Main::WorldRootCamera() ? RE::Main::WorldRootCamera()->world.translate : RE::NiPoint3{};
    {
        const bool fpView = FirstPersonView(c, rroot);
        const bool followed = !fpView && FollowCamera(c);
        SteadyGrabCamera(c, fpView, followed, droot, rroot);
    }
    ApplyCameraShake(c);
    if (m_ftLeft > 0) {
        TraceRow r{};
        r.ms = m_lastFrameMs;
        r.dt = m_lastDt;
        r.early = m_earlyPlaced;
        r.U = R.translate;
        r.L = riderNow;
        r.S = S.translate;
        r.D = droot->world.translate;
        r.actor = d->GetPosition();
        r.player = pl->GetPosition();
        r.camEarly = m_camSeenEarly;
        r.camLag = m_camSeenValid ? static_cast<int>(m_frameNo - m_camSeenFrame) : -9;
        r.camD = m_camSeenD;
        r.camU = m_camSeenU;
        r.camTgt = m_camSeenTgt;
        if (auto* cam = RE::Main::WorldRootCamera()) {
            r.cam = cam->world.translate;
            r.shift = r.cam - camBefore;
        }
        if (auto* pc = RE::PlayerCamera::GetSingleton()) {
            if (pc->cameraRoot) r.camRoot = pc->cameraRoot->world.translate;
            if (auto* st = pc->currentState.get()) {
                r.stateId = static_cast<int>(st->id);
                if (r.stateId == 9 || r.stateId == 10 || r.stateId == 12) {
                    auto* tps = static_cast<RE::ThirdPersonState*>(st);
                    r.tpsT = tps->translation;
                    r.zoom = tps->currentZoomOffset;
                    if (tps->thirdPersonCameraObj) r.tgt = tps->thirdPersonCameraObj->world.translate;
                }
            }
        }
        m_ftRows.push_back(r);
        if (--m_ftLeft == 0) DumpFrameTrace();
    }

    const bool consecutive = c.motionFix && m_drawnFrame + 1 == m_frameNo;
    StampDrawn(droot, m_drawnDragon, consecutive);
    StampDrawn(rroot, m_drawnRider, consecutive && rroot == m_drawnRiderRoot);

    auto* pcNow = RE::PlayerCamera::GetSingleton();
    RE::NiAVObject* camRoot = (pcNow && pcNow->cameraRoot) ? static_cast<RE::NiAVObject*>(pcNow->cameraRoot.get())
                                                           : static_cast<RE::NiAVObject*>(RE::Main::WorldRootCamera());
    if (camRoot) {
        StampDrawn(camRoot, m_drawnCam, consecutive && camRoot == m_drawnCamRoot);
        m_drawnCamRoot = camRoot;
    }
    m_drawnRiderRoot = rroot;
    m_drawnFrame = m_frameNo;
}

void Flight::PostRender() {
    hooks::BreathOrderSample(2);
    RestoreCameraShake();
    FirstPersonRestore();
    RestoreJaw();
    RestoreSteadyHead();
    if (m_rtFlush) {
        m_rtFlush = false;
        probe::Flush(m_rtDumpRun);
    }
    if (!m_preValid || m_dragonID == 0) return;
    auto* pl = RE::PlayerCharacter::GetSingleton();
    auto* rroot = pl ? pl->Get3D(false) : nullptr;
    auto* saddle = m_saddleNode.get();
    if (!rroot || !saddle) return;
    m_probe.saddleInDraw = std::max(m_probe.saddleInDraw, (saddle->world.translate - m_preS).Length());
    m_probe.riderInDraw = std::max(m_probe.riderInDraw, (rroot->world.translate - m_preR).Length());
    if (Cfg().gearCalm) {
        for (const auto& g : m_gearNodes) {
            if (!g.haveRest) continue;
            float dp = 0.0f, dr = 0.0f;
            Apart(g.node->local, g.rest, dp, dr);
            if (dp > 1e-3f || dr > 1e-5f) ++m_gearDirtyAfterDraw;
        }
    }

    if (Cfg().motionFix && m_drawnFrame == m_frameNo) {
        for (const auto& dn : m_drawnDragon) {
            if (dn.node && MFinite(dn.world) &&
                (!Finite(dn.node->previousWorld.translate) || (dn.node->previousWorld.translate - dn.prevT).Length() > 0.01f)) {
                dn.node->previousWorld = dn.world;
            }
        }
    }
}

float Flight::BeyondLoadedArea(const RE::NiPoint3& p) const {
    std::int32_t gx = 0, gy = 0, half = 0;
    if (!LoadedGrid(gx, gy, half)) return 0.0f;
    const float x0 = static_cast<float>(gx - half) * 4096.0f, x1 = static_cast<float>(gx + half + 1) * 4096.0f;
    const float y0 = static_cast<float>(gy - half) * 4096.0f, y1 = static_cast<float>(gy + half + 1) * 4096.0f;
    const float dx = p.x < x0 ? x0 - p.x : (p.x > x1 ? p.x - x1 : 0.0f);
    const float dy = p.y < y0 ? y0 - p.y : (p.y > y1 ? p.y - y1 : 0.0f);
    return std::hypot(dx, dy);
}

void Flight::SkyCellTick(RE::PlayerCharacter* pl, RE::Actor* mount) {
    if (!pl || ::GetCurrentThreadId() != g_mainThreadId) return;
    const Config& c = Cfg();
    auto* cell = pl->GetParentCell();
    const bool inSky = IsSkyCell(cell);
    const auto pos = pl->GetPosition();
    auto* tes = RE::TES::GetSingleton();
    auto* under = tes ? tes->GetCell(pos) : nullptr;
    const bool underLoaded = under && under->IsAttached() && !IsSkyCell(under);

    bool flying = mount && m_dragonID != 0 && mount->GetFormID() == m_dragonID &&
                  (m_mode == Mode::kFlying || m_mode == Mode::kDescending || m_mode == Mode::kTakingOff || m_mode == Mode::kLanding);
    if (!flying && mount && m_dragonID != 0 && mount->GetFormID() == m_dragonID) {
        const auto fs = mount->AsActorState()->GetFlyState();
        flying = fs == RE::FLY_STATE::kTakeOff || fs == RE::FLY_STATE::kCruising || fs == RE::FLY_STATE::kHovering ||
                 fs == RE::FLY_STATE::kLanding;
    }
    m_outDist = flying ? BeyondLoadedArea(pos) : 0.0f;

    if (inSky) {
        if (underLoaded) {
            MoveRefToCell(under, pl);
            ++m_skyMoves;
            spdlog::info("Rider back in the cell under him after {} ms in the sky cell | {}", m_skySince ? ::GetTickCount64() - m_skySince : 0, PlayerStateText());
            m_inSky = false;
        }
        return;
    }
    m_inSky = false;
    if (!c.skyRider || !flying || underLoaded || !cell || cell->IsInteriorCell()) return;
    auto* ws = mount->GetWorldspace();
    auto* sky = ws ? ws->GetSkyCell() : nullptr;
    if (!sky || !IsSkyCell(sky) || !sky->IsAttached()) {
        if (!m_skyInfoLogged) {
            m_skyInfoLogged = true;
            spdlog::error("Sky cell not usable ({}): the rider stays where he is", sky ? std::format("{:08X} flags {:#x} state {}", sky->GetFormID(), sky->formFlags, static_cast<int>(sky->cellState.underlying())) : "none");
        }
        return;
    }
    spdlog::info("Terrain under the rider is not loaded: into the sky cell {:08X} (flags {:#x}, state {}) | {}", sky->GetFormID(), sky->formFlags,
                 static_cast<int>(sky->cellState.underlying()), PlayerStateText());
    MoveRefToCell(sky, pl);
    ++m_skyMoves;
    m_inSky = true;
    m_skySince = ::GetTickCount64();
    if (!IsSkyCell(pl->GetParentCell()) || !pl->Get3D())
        spdlog::error("After the move: the rider's cell is {:08X}, 3D {} | {}", pl->GetParentCell() ? pl->GetParentCell()->GetFormID() : 0u,
                      pl->Get3D() ? "present" : "MISSING", PlayerStateText());
}

bool Flight::GridPosition(const RE::NiPoint3& a_real, RE::NiPoint3& a_out) {
    m_gridEngine = a_real;
    m_gridGiven = a_real;
    const Config& c = Cfg();
    auto* pl = RE::PlayerCharacter::GetSingleton();

    if (m_dragonID == 0 || !pl) {
        m_lastLeadCellX = m_lastLeadCellY = 0x7FFFFFFF;
        m_prevLeadCellX = m_prevLeadCellY = 0x7FFFFFFF;
        m_gridStraight = 1.0f;
        return false;
    }
    const RE::NiPoint3 at = pl->GetPosition();
    if (!Finite(at)) return false;
    RE::NiPoint3 out = at;
    const Mode m = m_mode;
    const bool inHover = m_hovering || m_hoverWalkHeld.load();
    const bool inHoverExit = !inHover && m_time - m_hoverExitedAt >= 0.0f && m_time - m_hoverExitedAt < 2.0f;
    if (c.gridLead > 0.0f && (m == Mode::kFlying || m == Mode::kDescending) && Finite(m_vel)) {
        RE::NiPoint3 lead{m_vel.x * c.gridLead, m_vel.y * c.gridLead, 0.0f};
        const float len = lead.Length(), maxLead = std::max(0.0f, c.gridLeadMax);
        if (len > maxLead && len > 1.0f) lead = lead * (maxLead / len);

        if (inHover || inHoverExit) {
            m_gridStraight = 0.0f;
        } else {
            const float straightNow = clampf(1.0f - std::fabs(m_yawRate) / 0.6f, 0.0f, 1.0f);
            m_gridStraight += (straightNow - m_gridStraight) * clampf(m_lastDt / 1.5f, 0.0f, 1.0f);
        }
        out = at + lead * m_gridStraight;
    }

    const auto cx = static_cast<std::int32_t>(std::floor(out.x / 4096.0f));
    const auto cy = static_cast<std::int32_t>(std::floor(out.y / 4096.0f));
    const bool backAgain = cx == m_prevLeadCellX && cy == m_prevLeadCellY && m_time - m_gridSwitchT < 2.0f;
    const float kOut = inHoverExit ? 2800.0f : (backAgain ? 1200.0f : 400.0f);
    if (m_lastLeadCellX == 0x7FFFFFFF) {
        m_lastLeadCellX = cx, m_lastLeadCellY = cy;
    } else if (cx != m_lastLeadCellX || cy != m_lastLeadCellY) {
        const float x0 = static_cast<float>(m_lastLeadCellX) * 4096.0f, y0 = static_cast<float>(m_lastLeadCellY) * 4096.0f;
        const float dx = std::max({x0 - out.x, out.x - (x0 + 4096.0f), 0.0f});
        const float dy = std::max({y0 - out.y, out.y - (y0 + 4096.0f), 0.0f});
        if (std::max(dx, dy) < kOut) {
            out.x = clampf(out.x, x0 + 32.0f, x0 + 4096.0f - 32.0f);
            out.y = clampf(out.y, y0 + 32.0f, y0 + 4096.0f - 32.0f);
        } else {
            m_prevLeadCellX = m_lastLeadCellX, m_prevLeadCellY = m_lastLeadCellY;
            m_lastLeadCellX = cx, m_lastLeadCellY = cy;
            m_gridSwitchT = m_time;
        }
    }
    a_out = out;
    m_gridGiven = out;
    ++m_gridLeads;
    return true;
}

bool Flight::TestCamera(float& a_yaw, float& a_pitch, float& a_zoom) const {
    const Config& c = Cfg();
    if (!c.apEnable || !c.apCam || m_dragonID == 0) return false;
    a_yaw = c.apCamYawDeg * kDeg;
    a_pitch = c.apCamPitchDeg * kDeg;
    a_zoom = c.apCamZoom;
    return true;
}

void Flight::TestTick(RE::PlayerCharacter* pl, RE::Actor* mount) {
    const Config& c = Cfg();
    if (!c.apEnable || !pl || m_loadTick == 0) return;
    const std::uint64_t now = ::GetTickCount64();
    if (!m_apNotified && now - m_loadTick > 1500) {
        m_apNotified = true;
        RE::SendHUDMessage::ShowHUDMessage("Dragon Riding Overhaul: TEST AUTOPILOT is on (apEnable in DragonFlight.ini)");
        spdlog::warn("AUTOPILOT: on. Mounting the nearest dragon {:.0f} s after the load, heading {:.0f} deg, {} for {:.0f} s at {:.0f} above ground",
                     c.apMountDelay, c.apHeadingDeg, c.apBoost ? "boost" : "cruise", c.apFlySeconds, c.apAltitude);
    }
    if (mount || m_apTries >= 6) return;
    if (now - m_loadTick < static_cast<std::uint64_t>(c.apMountDelay * 1000.0f) || now < m_apNextTry) return;
    if (auto* ui = RE::UI::GetSingleton(); ui && ui->GameIsPaused()) return;
    m_apNextTry = now + 4000;
    ++m_apTries;
    RE::Actor* best = nullptr;
    float bestDist = 8000.0f;
    if (auto* pls = RE::ProcessLists::GetSingleton()) {
        for (auto& h : pls->highActorHandles) {
            auto a = h.get();
            if (!a || a->IsPlayerRef() || a->IsDead() || !a->Get3D(false) || !IsFlyer(a.get())) continue;
            const float dist = (a->GetPosition() - pl->GetPosition()).Length();
            if (dist < bestDist) {
                bestDist = dist;
                best = a.get();
            }
        }
    }
    if (!best) {
        spdlog::warn("AUTOPILOT: no dragon within 8000 units (try {})", m_apTries);
        return;
    }
    spdlog::warn("AUTOPILOT: activating {} ({:08X}), {:.0f} units away, IsAMount={} (try {})", best->GetName(), best->GetFormID(), bestDist,
                 best->IsAMount(), m_apTries);
    auto h = best->GetHandle();
    SKSE::GetTaskInterface()->AddTask([h]() {
        auto a = h.get();
        auto* p = RE::PlayerCharacter::GetSingleton();
        if (a && p) a->ActivateRef(p, 0, nullptr, 0, false);
    });
}

void Flight::AutoInput(InputSnapshot& in, const Config& c) {
    in = {};
    const Mode m = m_mode;

    const int hold = c.apHold;
    auto applyHold = [&]() {
        in.forward = (hold & 1) != 0;
        in.back = (hold & 2) != 0;
        in.left = (hold & 4) != 0;
        in.right = (hold & 8) != 0;
        in.up = (hold & 16) != 0;
        in.down = (hold & 32) != 0;
        in.boost = (hold & 64) != 0;
        in.kbForward = in.forward, in.kbBack = in.back, in.kbLeft = in.left, in.kbRight = in.right;
        const bool prim = (hold & 128) != 0, sec = (hold & 256) != 0, act = (hold & 512) != 0, jump = (hold & 1024) != 0;
        const bool tap = (hold & 2048) != 0, lock = (hold & 4096) != 0;
        in.fireballHeld = prim;
        in.fireballPressed = prim && !m_apPrimPrev;
        in.fireballReleased = !prim && m_apPrimPrev;
        in.breathHeld = sec;
        in.breathPressed = sec && !m_apSecPrev;
        in.breathReleased = !sec && m_apSecPrev;
        in.activatePressed = act && !m_apActPrev;
        in.jumpPressed = jump && !m_apJumpPrev;

        if (tap && !m_apTapPrev && !prim) m_apTapFrames = 3;
        if (m_apTapFrames > 0 && !prim) {
            in.fireballPressed = m_apTapFrames == 3;
            in.fireballHeld = m_apTapFrames > 1;
            in.fireballReleased = m_apTapFrames == 1;
            --m_apTapFrames;
        }

        const bool tap2 = (hold & 8192) != 0;
        if (tap2 && !m_apTap2Prev && !sec) m_apTap2Frames = 3;
        if (m_apTap2Frames > 0 && !sec) {
            in.breathPressed = m_apTap2Frames == 3;
            in.breathHeld = m_apTap2Frames > 1;
            in.breathReleased = m_apTap2Frames == 1;
            --m_apTap2Frames;
        }
        m_apTap2Prev = tap2;
        in.targetLockPressed = lock && !m_apLockPrev;
        m_apPrimPrev = prim, m_apSecPrev = sec, m_apActPrev = act, m_apJumpPrev = jump, m_apTapPrev = tap, m_apLockPrev = lock;
    };
    if (m == Mode::kLanded) {
        if (c.apGround || m_apDone) {
            applyHold();
            return;
        }
        if (m_time - m_mountTime > c.apTakeoffDelay && m_time >= m_apNextJump) {
            m_apNextJump = m_time + 6.0f;
            in.jumpPressed = true;
            spdlog::warn("AUTOPILOT: take-off");
        }
        return;
    }
    if (m != Mode::kFlying) {
        if (hold != 0) applyHold();
        in.forward = in.back = in.left = in.right = in.up = in.down = in.boost = false;
        return;
    }
    const float t = m_time - m_apLegStart;
    if (hold != 0) {
        applyHold();
        return;
    }
    if (t < c.apFlySeconds) {
        in.forward = in.kbForward = c.apBoost;
        return;
    }
    in.back = in.kbBack = true;
    if (!m_apDone) {
        m_apDone = true;
        spdlog::warn("AUTOPILOT: done after {:.1f} s of flight - hovering. World not drawn: {} frame(s) in all | {}", t, frame::SkippedTotal(),
                     PlayerStateText());
        if (c.apEnd == 1) in.activatePressed = true;
    }
}

}
