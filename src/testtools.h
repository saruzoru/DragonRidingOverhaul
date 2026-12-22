// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include "pch.h"

#include <string>

namespace df::testtools {
enum class Breath { kFire, kFrost };

int TierCount();
const char* TierName(int a_tier);

void RequestSpawnDragon(Breath a_breath, int a_tier);
void RequestLearnBendWill();

std::string Status();

}
