// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include "pch.h"

namespace df {
std::uintptr_t InstallDetour(std::uintptr_t a_target, const void* a_hook, const char* a_name, std::uintptr_t* a_origOut = nullptr);

std::uintptr_t FindCallTo(std::uintptr_t a_funcStart, std::size_t a_maxBytes, std::uintptr_t a_target, std::ptrdiff_t a_hintOffset = -1);

std::uintptr_t FindNullsubCall(std::uintptr_t a_funcStart, std::size_t a_scanStart, std::size_t a_maxBytes, std::ptrdiff_t a_hintOffset = -1);

std::string DescribeCallSite(std::uintptr_t a_site);

}
