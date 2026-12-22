// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include "config.h"

namespace df::treeshake {
void Update(RE::Actor* a_dragon, bool a_airborne, const RE::NiPoint3& a_vel, float a_dt, const Config& c, bool a_allowScan = true);

void RestoreAll();
std::size_t Count();

}
