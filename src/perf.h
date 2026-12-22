// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

namespace df::perf {
enum Slot { kStep, kPreRender, kWake, kSlots };

void Add(Slot a_slot, double a_ms);

class Scope {
public:
    explicit Scope(Slot a_slot) : m_slot(a_slot) { ::QueryPerformanceCounter(&m_t0); }
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    Slot m_slot;
    LARGE_INTEGER m_t0;
};

void NoteAreaLoad(float a_ms);

void Frame(float a_frameMs, bool a_riding, std::size_t a_decals, std::size_t a_trees, float a_seconds);

}
