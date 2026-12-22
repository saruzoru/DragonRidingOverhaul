// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include "pch.h"

namespace df {
class Procedural {
public:
    static Procedural& Get();
    void Apply(RE::Actor* a_dragon, float a_dt);

private:
    struct Bones {
        RE::NiPointer<RE::NiAVObject> root;
        RE::NiAVObject* com = nullptr;
        std::array<RE::NiAVObject*, 3> neck{};
        RE::NiAVObject* head = nullptr;
        RE::NiAVObject* hmag = nullptr;
        std::array<RE::NiAVObject*, 8> tail{};
        std::array<RE::NiAVObject*, 7> spine{};
        RE::NiAVObject* hub = nullptr;
        std::array<RE::NiAVObject*, 2> hand{};
        RE::NiAVObject* tongue = nullptr;
        std::vector<RE::NiPointer<RE::NiAVObject>> all;
        std::vector<std::uint8_t> wing;
        bool ok = false;
    };
    bool Resolve(RE::Actor* d);
    void RotateEdit(RE::NiAVObject* bone, const RE::NiMatrix3& R);
    void Release();

    std::vector<RE::NiTransform> anim_, smooth_, left_;
    bool loggedNaN_ = false;

    Bones b_{};
    float blend_ = 0.0f;
    RE::NiPoint3 aimDir_{0, 1, 0};
    bool aimInit_ = false;
    float tailYaw_ = 0.0f, tailYawVel_ = 0.0f, tailPitch_ = 0.0f, tailPitchVel_ = 0.0f;
    std::array<float, 7> waveYaw_{}, wavePitch_{};
    float wavePhase_ = 0.0f;
    float rollLead_ = 0.0f;
    float heaveAvg_ = 0.0f;
    bool heaveInit_ = false;
    bool loggedBones_ = false;
};

}
