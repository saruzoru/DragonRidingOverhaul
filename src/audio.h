// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include <memory>

namespace df::audio {
int Play(std::shared_ptr<const std::vector<std::uint8_t>> a_wav, float a_volume, bool a_loop);
void SetVolume(int a_id, float a_volume);
void Stop(int a_id);
bool IsPlaying(int a_id);

void Tick();

}
