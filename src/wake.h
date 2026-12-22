// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

namespace df::wake {
struct Decal {
    RE::NiPoint3 pos{};
    RE::NiPoint3 vel{};
    float yaw = 0.0f;
    float life = 3.0f;
    float size0 = 1.0f;
    float size1 = 1.0f;
    float alpha = 0.1f;
};

void Add(RE::BSTempEffectParticle* a_fx, const Decal& a_decal);

void Update();
std::size_t Count();

}
