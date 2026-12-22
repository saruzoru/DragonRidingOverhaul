// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include "pch.h"

namespace df::probe {
void Install();

bool Capture(const std::string& a_note);

void Flush(int a_run);

}
