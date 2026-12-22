// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

namespace df::sound {
const char* ChoiceName(int a_choice);
constexpr int kChoices = 3;

void Preload(int a_choice);

void PlayKill(int a_choice, float a_volume);

void PreloadRadarPulse();
void PlayRadarPulse(float a_volume);

void PreloadKnockImpact();
void PlayKnockImpact(float a_volume);

void PreloadKnockCries();
bool PlayKnockCry(const std::string& a_voiceFolder, const std::vector<std::string>& a_creatureKeys, float a_volume);

int PlayBreathingLoop(int a_variant, float a_volume);

void SetLoudness(RE::BSSoundHandle& a_handle, RE::BGSSoundDescriptorForm* a_desc, float a_volume);

}
