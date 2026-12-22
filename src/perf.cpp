// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "perf.h"

namespace df::perf {
namespace {
double g_ms[kSlots]{};
std::vector<float> g_frames;
double g_window = 0.0;
int g_stalls = 0;
std::size_t g_decalsMax = 0;
std::size_t g_treesMax = 0;
int g_areas = 0;
float g_areaSum = 0.0f, g_areaMax = 0.0f;

void Reset() {
    for (auto& v : g_ms) v = 0.0;
    g_frames.clear();
    g_window = 0.0;
    g_stalls = 0;
    g_decalsMax = 0;
    g_treesMax = 0;
    g_areas = 0;
    g_areaSum = g_areaMax = 0.0f;
}
}

void Add(Slot a_slot, double a_ms) { g_ms[a_slot] += a_ms; }

void NoteAreaLoad(float a_ms) {
    ++g_areas;
    g_areaSum += a_ms;
    g_areaMax = std::max(g_areaMax, a_ms);
}

Scope::~Scope() {
    LARGE_INTEGER t1, f;
    ::QueryPerformanceCounter(&t1);
    ::QueryPerformanceFrequency(&f);
    g_ms[m_slot] += static_cast<double>(t1.QuadPart - m_t0.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart);
}

void Frame(float a_frameMs, bool a_riding, std::size_t a_decals, std::size_t a_trees, float a_seconds) {
    if (!a_riding || a_seconds <= 0.0f || !(a_frameMs > 0.0f)) {
        if (!g_frames.empty() || g_window > 0.0) Reset();
        return;
    }
    if (a_frameMs > 250.0f) {
        ++g_stalls;
        return;
    }
    if (g_frames.capacity() < 4096) g_frames.reserve(4096);
    g_frames.push_back(a_frameMs);
    g_window += a_frameMs;
    g_decalsMax = std::max(g_decalsMax, a_decals);
    g_treesMax = std::max(g_treesMax, a_trees);
    if (g_window < a_seconds * 1000.0 || g_frames.size() < 10) return;

    const std::size_t n = g_frames.size();
    std::vector<float> s = g_frames;
    std::sort(s.begin(), s.end());
    const float worst = s.back();
    const float p99 = s[std::min(n - 1, static_cast<std::size_t>(n * 0.99))];
    const double avgMs = g_window / static_cast<double>(n);
    spdlog::info("Perf {:.0f} s: {:.1f} fps ({:.1f} ms), 1% low {:.1f} fps, worst frame {:.1f} ms{} | plugin per frame: step {:.3f} ms, pre-draw {:.3f} ms "
                 "(wake + trees {:.3f} ms) | wake decals up to {}, trees moving up to {}{}",
                 g_window / 1000.0, 1000.0 / avgMs, avgMs, 1000.0 / p99, worst, g_stalls ? std::format(", {} stalls over 250 ms", g_stalls) : std::string{},
                 g_ms[kStep] / n, g_ms[kPreRender] / n, g_ms[kWake] / n, g_decalsMax, g_treesMax,
                 g_areas ? std::format(" | new areas {}, arrived {:.0f} ms after asked (worst {:.0f} ms)", g_areas, g_areaSum / g_areas, g_areaMax) : std::string{});
    Reset();
}

}
