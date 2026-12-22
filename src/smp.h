// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include "pch.h"

namespace df::smp {
void Freeze(RE::Actor* a_player);
void Tick(RE::Actor* a_player, float a_now);
bool IsFrozen();
void Restore(RE::Actor* a_player);

void ListenForHdtSmp();
bool GpuSmpHandOff();

void BlockGear(RE::Actor* a_player, bool a_block);
void UnblockGearAfterLoad();
}
