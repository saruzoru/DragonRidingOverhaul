// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <spdlog/spdlog.h>

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace df {
constexpr float kPi = 3.14159265358979f;
constexpr float kDeg = kPi / 180.0f;

inline float clampf(float v, float lo, float hi) { return !(v >= lo) ? lo : (v > hi ? hi : v); }

inline float smoothAlpha(float dt, float tau) { return tau <= 1e-4f ? 1.0f : 1.0f - std::exp(-dt / tau); }

inline float wrapPi(float a) {
    if (!std::isfinite(a)) return 0.0f;
    return std::remainder(a, 2.0f * kPi);
}

inline bool Finite(const RE::NiPoint3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }
}
