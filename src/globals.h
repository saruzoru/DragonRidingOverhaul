// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include "pch.h"

namespace df {
inline DWORD g_mainThreadId = 0;
inline constexpr SKSE::PluginHandle kInvalidHandle = static_cast<SKSE::PluginHandle>(-1);
inline SKSE::PluginHandle g_pluginHandle = kInvalidHandle;
inline std::filesystem::path g_logDir;

inline std::atomic<bool> g_updateSeen{false};
inline std::atomic<int> g_animAfterUpdate{0}, g_animWithoutUpdate{0};
inline std::atomic<DWORD> g_animThread{0};
inline std::atomic<DWORD> g_applyThread{0};

inline std::atomic<int> g_boneSync{0}, g_boneStale{0}, g_boneTotal{0};

struct FlameProbe {
    std::atomic<int> ticks{0}, launches{0}, idChanges{0};
    std::atomic<std::uint32_t> lastId{0};
    std::atomic<float> expIn{-1.0f}, living{-1.0f};
    std::atomic<float> wantAz{0.0f}, wantEl{0.0f};
    std::atomic<float> nodeYAz{0.0f}, nodeYEl{0.0f}, nodeZAz{0.0f}, nodeZEl{0.0f};
    std::atomic<float> cloudAz{0.0f}, cloudEl{0.0f}, cloudDist{0.0f};
    std::atomic<float> velAz{0.0f}, velEl{0.0f}, velSpeed{0.0f};
    std::atomic<int> particles{0}, young{0}, systems{0}, worldSpace{0};
    std::atomic<int> smeared{0};
    std::atomic<int> coneClamped{0};
    std::atomic<int> inherited{0};
    std::atomic<float> mouthSpeed{0.0f};
};
inline FlameProbe g_flameProbe;
struct WaterProbe {
    std::atomic<int> ripples{0}, splashes{0}, splashFailed{0};
    std::atomic<float> overWater{-99999.0f};
};
inline WaterProbe g_waterProbe;
}
