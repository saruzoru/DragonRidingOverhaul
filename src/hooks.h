// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include "pch.h"

namespace df::hooks {
void Install();

void RegisterSmoothCamListener();
void ConnectExternalAPIs();

void SyncExternalCameraAPIs(bool a_ridingSteeredDragon, bool a_firstPerson);

void RegisterSinks();

void InstallDescriptionOverride();
float PrecisionCapsuleLength(RE::Actor* a);
void BreathOrderSample(int a_point);

void MeasureBreathMouth(RE::Actor* a_dragon, const RE::NiPoint3& a_vel);
std::string TakeBreathMouthProbe();
void ResetBreathState();

void CatchStrayBreath();

void StopFlameSounds();

void NoteJawOpen(float a_signedAngle);
void NoteJawRestored();

void ProbeFireballsAtPicture();

void HideBreathBehindMouth(RE::Actor* a_dragon);
}
