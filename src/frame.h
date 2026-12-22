// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include "pch.h"

namespace df::frame {
void Install();

int SkippedInARow();
int SkippedTotal();

std::string StackText(int a_skip, int a_max);

}
