// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "procedural.h"

#include "config.h"
#include "flight.h"
#include "globals.h"

#include <cstring>

namespace df {
namespace {
using M3 = RE::NiMatrix3;
using V3 = RE::NiPoint3;

M3 Mul(const M3& a, const M3& b) {
    M3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r.entry[i][j] = a.entry[i][0] * b.entry[0][j] + a.entry[i][1] * b.entry[1][j] + a.entry[i][2] * b.entry[2][j];
    return r;
}

M3 Transposed(const M3& a) {
    M3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.entry[i][j] = a.entry[j][i];
    return r;
}

V3 Col(const M3& m, int c) { return {m.entry[0][c], m.entry[1][c], m.entry[2][c]}; }

V3 MulV(const M3& m, const V3& v) {
    return {m.entry[0][0] * v.x + m.entry[0][1] * v.y + m.entry[0][2] * v.z,
            m.entry[1][0] * v.x + m.entry[1][1] * v.y + m.entry[1][2] * v.z,
            m.entry[2][0] * v.x + m.entry[2][1] * v.y + m.entry[2][2] * v.z};
}

V3 Norm(const V3& v) {
    const float l = v.Length();
    return l > 1e-6f ? v / l : V3{0, 1, 0};
}

M3 AxisAngle(const V3& k, float a) {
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

bool Same(const RE::NiTransform& a, const RE::NiTransform& b) { return std::memcmp(&a, &b, sizeof(RE::NiTransform)) == 0; }

bool FiniteT(const RE::NiTransform& t) {
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            if (!std::isfinite(t.rotate.entry[i][j])) return false;
    return Finite(t.translate) && std::isfinite(t.scale);
}

V3 Slerp(const V3& a, const V3& b, float t) {
    const float d = clampf(a.Dot(b), -1.0f, 1.0f);
    const float th = std::acos(d);
    if (th < 1e-4f) return b;
    const float s = std::sin(th);
    return a * (std::sin((1 - t) * th) / s) + b * (std::sin(t * th) / s);
}

constexpr std::array<float, 3> kNeckWeights{0.35f, 0.25f, 0.40f};

struct Quat {
    float w, x, y, z;
};

Quat ToQuat(const M3& m) {
    const float m00 = m.entry[0][0], m11 = m.entry[1][1], m22 = m.entry[2][2];
    const float tr = m00 + m11 + m22;
    Quat q{};
    if (tr > 0.0f) {
        const float s = std::sqrt(tr + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (m.entry[2][1] - m.entry[1][2]) / s;
        q.y = (m.entry[0][2] - m.entry[2][0]) / s;
        q.z = (m.entry[1][0] - m.entry[0][1]) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(std::max(0.0f, 1.0f + m00 - m11 - m22)) * 2.0f;
        q.w = (m.entry[2][1] - m.entry[1][2]) / s;
        q.x = 0.25f * s;
        q.y = (m.entry[0][1] + m.entry[1][0]) / s;
        q.z = (m.entry[0][2] + m.entry[2][0]) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(std::max(0.0f, 1.0f + m11 - m00 - m22)) * 2.0f;
        q.w = (m.entry[0][2] - m.entry[2][0]) / s;
        q.x = (m.entry[0][1] + m.entry[1][0]) / s;
        q.y = 0.25f * s;
        q.z = (m.entry[1][2] + m.entry[2][1]) / s;
    } else {
        const float s = std::sqrt(std::max(0.0f, 1.0f + m22 - m00 - m11)) * 2.0f;
        q.w = (m.entry[1][0] - m.entry[0][1]) / s;
        q.x = (m.entry[0][2] + m.entry[2][0]) / s;
        q.y = (m.entry[1][2] + m.entry[2][1]) / s;
        q.z = 0.25f * s;
    }
    return q;
}

M3 ToMatrix(const Quat& q) {
    M3 m;
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    m.entry[0][0] = 1.0f - 2.0f * (yy + zz);
    m.entry[0][1] = 2.0f * (xy - wz);
    m.entry[0][2] = 2.0f * (xz + wy);
    m.entry[1][0] = 2.0f * (xy + wz);
    m.entry[1][1] = 1.0f - 2.0f * (xx + zz);
    m.entry[1][2] = 2.0f * (yz - wx);
    m.entry[2][0] = 2.0f * (xz - wy);
    m.entry[2][1] = 2.0f * (yz + wx);
    m.entry[2][2] = 1.0f - 2.0f * (xx + yy);
    return m;
}

RE::NiTransform Ease(const RE::NiTransform& from, const RE::NiTransform& to, float t) {
    if (t >= 0.999f) return to;
    const Quat a = ToQuat(from.rotate);
    Quat b = ToQuat(to.rotate);
    if (a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z < 0.0f) b = {-b.w, -b.x, -b.y, -b.z};
    Quat q{a.w + (b.w - a.w) * t, a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
    const float n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    if (!(n > 1e-6f)) return to;
    q = {q.w / n, q.x / n, q.y / n, q.z / n};
    RE::NiTransform out = to;
    out.rotate = ToMatrix(q);
    out.translate = from.translate + (to.translate - from.translate) * t;
    out.scale = from.scale + (to.scale - from.scale) * t;
    return FiniteT(out) ? out : to;
}

void Collect(RE::NiAVObject* o, std::vector<RE::NiPointer<RE::NiAVObject>>& out) {
    auto* n = o ? o->AsNode() : nullptr;
    if (!n) return;
    for (auto& c : n->GetChildren()) {
        if (c && c->AsNode()) {
            out.push_back(c);
            Collect(c.get(), out);
        }
    }
}

bool IsWingBone(std::string_view n) {
    for (const char* k : {"Collarbone", "UpArm", "Forearm", "Hand", "Thumb", "Finger", "Elbow"})
        if (n.find(k) != std::string_view::npos) return true;
    return false;
}

}

Procedural& Procedural::Get() {
    static Procedural& p = *new Procedural();
    return p;
}

bool Procedural::Resolve(RE::Actor* d) {
    auto* root = d->Get3D(false);
    if (!root) return false;
    if (root == b_.root.get() && b_.ok) return true;
    b_ = {};
    anim_.clear();
    smooth_.clear();
    left_.clear();
    b_.root.reset(root);
    auto find = [&](const char* n) { return root->GetObjectByName(RE::BSFixedString(n)); };
    b_.com = find("NPC COM");
    const char* neck[3] = {"NPC Neck5", "NPC NeckHub", "NPC Head"};
    for (int i = 0; i < 3; ++i) b_.neck[i] = find(neck[i]);
    b_.head = b_.neck[2];
    b_.hmag = find("NPC Head MagicNode [Hmag]");
    for (int i = 0; i < 8; ++i) b_.tail[i] = find(std::format("NPC Tail{}", i + 1).c_str());
    const char* spine[7] = {"NPC Spine1", "NPC Spine2", "NPC Spine3", "NPC Hub01", "NPC Neck1", "NPC Neck2", "NPC Neck3"};
    for (int i = 0; i < 7; ++i) b_.spine[i] = find(spine[i]);
    b_.hub = find("NPC Hub01");
    b_.hand = {find("NPC LHand"), find("NPC RHand")};
    b_.tongue = find("NPC Tongue1");
    int found = (b_.com ? 1 : 0) + (b_.hmag ? 1 : 0);
    for (auto* n : b_.neck) found += n ? 1 : 0;
    for (auto* n : b_.tail) found += n ? 1 : 0;
    int spineFound = 0, wings = 0;
    for (auto* n : b_.spine) spineFound += n ? 1 : 0;
    Collect(root, b_.all);
    b_.wing.resize(b_.all.size());
    for (std::size_t i = 0; i < b_.all.size(); ++i) {
        b_.wing[i] = IsWingBone(b_.all[i]->name.c_str() ? b_.all[i]->name.c_str() : "") ? 1 : 0;
        wings += b_.wing[i];
    }
    b_.ok = true;
    if (!loggedBones_) {
        loggedBones_ = true;
        spdlog::info("Procedural bones: {}/13 found (COM {}, Hmag {}, head {}, tail1 {}), spine chain {}/7, {} wing bones, {} nodes", found,
                     b_.com != nullptr, b_.hmag != nullptr, b_.head != nullptr, b_.tail[0] != nullptr, spineFound, wings, b_.all.size());
        const auto& r = root->world.rotate;
        const float yaw = d->GetAngleZ();
        spdlog::info("Root axes check: col1=({:.2f},{:.2f},{:.2f}) expected forward=({:.2f},{:.2f},0)", r.entry[0][1],
                     r.entry[1][1], r.entry[2][1], std::sin(yaw), std::cos(yaw));
    }
    return true;
}

void Procedural::RotateEdit(RE::NiAVObject* bone, const M3& R) {
    if (!bone || !bone->parent) return;
    const M3& P = bone->parent->world.rotate;
    bone->local.rotate = Mul(Mul(Transposed(P), Mul(R, P)), bone->local.rotate);
    RE::NiUpdateData ud{};
    bone->Update(ud);
}

void Procedural::Release() {
    const bool have = left_.size() == b_.all.size() && anim_.size() == b_.all.size();
    if (have && b_.root) {
        for (std::size_t i = 0; i < b_.all.size(); ++i)
            if (Same(b_.all[i]->local, left_[i]) && FiniteT(anim_[i])) b_.all[i]->local = anim_[i];
    }
    anim_.clear();
    smooth_.clear();
    left_.clear();
    tailYaw_ = tailYawVel_ = tailPitch_ = tailPitchVel_ = 0.0f;
    waveYaw_.fill(0.0f);
    wavePitch_.fill(0.0f);
    rollLead_ = 0.0f;
    heaveInit_ = false;
    aimInit_ = false;
}

void Procedural::Apply(RE::Actor* d, float) {
    const Shared s = Flight::Get().GetShared();
    if (!d || s.dragonID == 0 || d->GetFormID() != s.dragonID) return;

    const float dt = clampf(RE::GetSecondsSinceLastFrame(), 0.0f, 0.05f);
    if (dt <= 0.0f) return;
    if (s.steering) Flight::Get().NoteDrift((d->GetPosition() - s.setPos).Length());

    blend_ += (s.steering ? dt : -dt) / 0.4f;
    blend_ = clampf(blend_, 0.0f, 1.0f);
    if (blend_ <= 1e-3f) {
        if (d->Get3D(false) == b_.root.get()) Release();
        anim_.clear();
        smooth_.clear();
        left_.clear();
        Flight::Get().SetNose(false, {});
        return;
    }
    const Config c = CfgSnapshot();

    if (!(c.proceduralBank || !c.pitchViaAngle || c.slither || c.neckAim || c.tailLag || c.hideTongue || c.poseSmoothTime > 0.0f ||
          c.wingSmoothTime > 0.0f || c.bodyHeave > 0.0f)) {
        if (d->Get3D(false) == b_.root.get()) Release();
        anim_.clear();
        smooth_.clear();
        left_.clear();
        Flight::Get().SetNose(false, {});
        return;
    }
    if (!Resolve(d)) return;
    const std::size_t N = b_.all.size();

    const bool have = left_.size() == N && anim_.size() == N && smooth_.size() == N;
    if (!have) {
        anim_.resize(N);
        smooth_.resize(N);
        left_.resize(N);
    }
    int written = 0;
    for (std::size_t i = 0; i < N; ++i) {
        auto* n = b_.all[i].get();
        if (!have || !Same(n->local, left_[i])) {
            if (!FiniteT(n->local)) continue;
            anim_[i] = n->local;
            ++written;
            if (!have) smooth_[i] = n->local;
        }
        const float tau = b_.wing[i] ? c.wingSmoothTime : c.poseSmoothTime;

        const float a = 1.0f - (1.0f - smoothAlpha(dt, tau)) * blend_;
        smooth_[i] = FiniteT(smooth_[i]) ? Ease(smooth_[i], anim_[i], a) : anim_[i];
        n->local = smooth_[i];
    }
    g_boneTotal = static_cast<int>(N);
    g_boneStale = written;
    g_boneSync = 0;
    {
        RE::NiUpdateData ud{};
        b_.root->Update(ud);
    }
    const M3& R0 = b_.root->world.rotate;
    const V3 right = Norm(Col(R0, 0)), fwd = Norm(Col(R0, 1)), up = Norm(Col(R0, 2));

    if (c.bodyHeave > 0.0f && s.steering && b_.com && b_.com->parent && b_.hub && b_.hand[0] && b_.hand[1]) {
        const V3 mid = (b_.hand[0]->world.translate + b_.hand[1]->world.translate) * 0.5f;
        const float hgt = (mid - b_.hub->world.translate).Dot(up);
        if (!heaveInit_) {
            heaveInit_ = true;
            heaveAvg_ = hgt;
        }
        heaveAvg_ += (hgt - heaveAvg_) * smoothAlpha(dt, 1.5f);
        const float heave = clampf(-(hgt - heaveAvg_) * c.bodyHeave, -28.0f, 28.0f) * blend_;
        const auto& P = b_.com->parent->world;
        const float ps = std::fabs(P.scale) > 1e-4f ? P.scale : 1.0f;
        b_.com->local.translate = b_.com->local.translate + MulV(Transposed(P.rotate), up * heave) / ps;
        RE::NiUpdateData ud{};
        b_.com->Update(ud);
    } else {
        heaveInit_ = false;
    }

    if (b_.com && (c.proceduralBank || !c.pitchViaAngle)) {
        M3 R = AxisAngle(fwd, (c.proceduralBank ? s.bankRad * c.extraBoneBankScale : 0.0f) * blend_);
        if (!c.pitchViaAngle) R = Mul(AxisAngle(right, s.bodyPitchUpRad * blend_), R);
        RotateEdit(b_.com, R);
    }

    wavePhase_ = std::fmod(wavePhase_ + dt * 2.0f * kPi * 0.55f, 2.0f * kPi);
    const float cruise = clampf(s.speed / 1500.0f, 0.0f, 1.0f);
    const float idleAmp = c.slitherIdleDeg * kDeg * cruise;
    if (c.slither && s.steering) {
        const float v = std::max(s.speed, 900.0f);
        const float maxB = c.slitherMaxDeg * kDeg;
        const float slow = clampf(s.speed / 1200.0f, 0.25f, 1.0f);
        const float bendYaw = clampf(s.yawRate / v * 59.0f * c.slitherGain, -maxB, maxB) * slow;
        const float bendPitch = clampf(s.pitchRate / v * 59.0f * c.slitherGain, -maxB, maxB) * slow;

        {
            const float maxBank = c.maxBankDeg * kDeg;
            const float need = clampf(std::atan(s.speed * s.yawRate / std::max(1.0f, c.bankGravity)), -maxBank, maxBank);
            rollLead_ += (clampf((need - s.bankRad) * c.neckRollLead, -25.0f * kDeg, 25.0f * kDeg) - rollLead_) * smoothAlpha(dt, 0.12f);
        }
        for (int j = 0; j < 7; ++j) {
            const int k = 6 - j;
            const float a = smoothAlpha(dt, c.slitherTime * (1.0f + 0.6f * static_cast<float>(k)));
            waveYaw_[j] += (bendYaw - waveYaw_[j]) * a;
            wavePitch_[j] += (bendPitch - wavePitch_[j]) * a;
            if (!b_.spine[j]) continue;
            const float idle = idleAmp * std::sin(wavePhase_ - 0.7f * static_cast<float>(k));

            M3 R = Mul(AxisAngle(up, (-waveYaw_[j] + idle) * blend_), AxisAngle(right, wavePitch_[j] * blend_));
            if (j >= 4) R = Mul(AxisAngle(Norm(Col(b_.spine[j]->world.rotate, 0)), rollLead_ / 3.0f * blend_), R);
            RotateEdit(b_.spine[j], R);
        }
    } else {
        waveYaw_.fill(0.0f);
        wavePitch_.fill(0.0f);
        rollLead_ = 0.0f;
    }

    if (b_.head && b_.hmag) {
        const V3 headPos = b_.head->world.translate;
        V3 snout = b_.hmag->world.translate - headPos;
        snout = snout.Length() > 1.0f ? Norm(snout) : fwd;
        if (c.neckAim && s.aimValid) {
            V3 want = Norm(s.aimPoint - headPos);
            const float maxA = c.neckMaxDeg * kDeg;
            const float ang = std::acos(clampf(fwd.Dot(want), -1.0f, 1.0f));

            const float behindFade = maxA > 1e-3f ? clampf((maxA * 1.6f - ang) / (maxA * 0.6f), 0.0f, 1.0f) : 0.0f;
            if (ang > maxA && ang > 1e-4f) want = Norm(Slerp(fwd, want, maxA / ang));
            if (!aimInit_) {
                aimDir_ = snout;
                aimInit_ = true;
            }
            aimDir_ = Norm(Slerp(aimDir_, want, smoothAlpha(dt, c.neckTime)));
            const V3 axis = snout.Cross(aimDir_);
            const float sinA = axis.Length();
            const float total = std::atan2(sinA, clampf(snout.Dot(aimDir_), -1.0f, 1.0f)) * s.neckWeight * blend_ * behindFade;
            if (sinA > 1e-5f && total > 1e-3f) {
                const V3 k = axis / sinA;
                for (int i = 0; i < 3; ++i)
                    if (b_.neck[i]) RotateEdit(b_.neck[i], AxisAngle(k, total * kNeckWeights[i]));
            }
        }
        const V3 nose = Norm(b_.hmag->world.translate - b_.head->world.translate);
        Flight::Get().SetNose(true, b_.hmag->world.translate + nose * 6000.0f);
    }

    if (c.tailLag && b_.tail[0]) {
        const float maxT = c.tailMaxDeg * kDeg;
        const float yawT = clampf(s.yawRate * c.tailYawLag, -maxT, maxT) * blend_;
        const float pitchT = clampf(-s.pitchRate * c.tailPitchLag, -maxT, maxT) * blend_;
        tailYawVel_ += (c.tailStiffness * (yawT - tailYaw_) - c.tailDamping * tailYawVel_) * dt;
        tailYaw_ += tailYawVel_ * dt;
        tailPitchVel_ += (c.tailStiffness * (pitchT - tailPitch_) - c.tailDamping * tailPitchVel_) * dt;
        tailPitch_ += tailPitchVel_ * dt;
        tailYaw_ = clampf(tailYaw_, -maxT * 1.3f, maxT * 1.3f);
        tailPitch_ = clampf(tailPitch_, -maxT * 1.3f, maxT * 1.3f);
        for (int i = 0; i < 8; ++i) {
            if (!b_.tail[i]) continue;
            const float idle = c.slither && s.steering ? idleAmp * 1.6f * blend_ * std::sin(wavePhase_ - 0.7f * static_cast<float>(7 + i)) : 0.0f;
            RotateEdit(b_.tail[i], Mul(AxisAngle(up, tailYaw_ / 8.0f + idle), AxisAngle(right, tailPitch_ / 8.0f)));
        }
    }

    if (c.hideTongue && s.steering && b_.tongue && b_.tongue->parent) {
        b_.tongue->local.scale = std::max(0.02f, 1.0f - blend_);
        RE::NiUpdateData ud{};
        b_.tongue->Update(ud);
    }

    bool bad = false;
    for (std::size_t i = 0; i < N; ++i) bad |= !FiniteT(b_.all[i]->local);
    if (bad) {
        for (std::size_t i = 0; i < N; ++i)
            if (FiniteT(anim_[i])) b_.all[i]->local = smooth_[i] = anim_[i];
        RE::NiUpdateData ud{};
        b_.root->Update(ud);
        if (!loggedNaN_) {
            loggedNaN_ = true;
            spdlog::error("Procedural: a bone edit came out non-finite (bank {:.3f} pitch {:.3f} aim ({:.0f},{:.0f},{:.0f}) "
                          "tail {:.3f}/{:.3f}) - edits undone", s.bankRad, s.bodyPitchUpRad, s.aimPoint.x, s.aimPoint.y,
                          s.aimPoint.z, tailYaw_, tailPitch_);
        }
        tailYaw_ = tailYawVel_ = tailPitch_ = tailPitchVel_ = 0.0f;
        waveYaw_.fill(0.0f);
        wavePitch_.fill(0.0f);
        aimInit_ = false;
    }
    for (std::size_t i = 0; i < N; ++i) left_[i] = b_.all[i]->local;
}

}
