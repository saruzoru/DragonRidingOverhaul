// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include "pch.h"

namespace df {
struct InputSnapshot {
    bool forward = false, back = false, left = false, right = false;
    bool kbForward = false, kbBack = false, kbLeft = false, kbRight = false;
    float stickX = 0.0f, stickY = 0.0f;
    bool up = false, down = false, boost = false, walk = false;
    bool freeLookHeld = false;
    bool enemyScanHeld = false;
    bool enemyScanPressed = false;
    bool fireballHeld = false, breathHeld = false;

    bool activatePressed = false, jumpPressed = false;
    bool fireballPressed = false, fireballReleased = false;
    bool breathPressed = false, breathReleased = false;
    bool targetLockPressed = false;
    bool togglePressed = false;
    bool povPressed = false;
    bool zoomInPressed = false, zoomOutPressed = false;
    bool gamepadActive = false;
};

const char* KeyName(int a_dik);
const char* MouseButtonName(int a_btn);
const char* GamepadButtonName(int a_code);

class Input : public RE::BSTEventSink<RE::InputEvent*> {
public:
    static Input& Get();
    void Register();
    void ResolveBindings();
    InputSnapshot Take();

    void TakeFallbackLook(float& a_mouseDX, float& a_mouseDY, float& a_rightX, float& a_rightY);
    void ClearAll();
    bool UsingGamepad() const { return m_gamepadActive.load(); }

    RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* a_event, RE::BSTEventSource<RE::InputEvent*>*) override;

private:
    std::mutex m_;

    bool kbFwd_ = false, kbBack_ = false, kbLeft_ = false, kbRight_ = false;
    bool kbUp_ = false, kbDown_ = false, kbBoost_ = false, kbWalk_ = false, kbFreeLook_ = false, kbEnemyScan_ = false;
    bool msPrimary_ = false, msSecondary_ = false, msFreeLook_ = false;
    std::uint64_t msFreeLookDownTick_ = 0;
    std::uint64_t kbEnemyScanDownTick_ = 0;
    std::uint64_t gpEnemyScanDownTick_ = 0;

    bool gpUp_ = false, gpDown_ = false, gpBoost_ = false, gpFreeLook_ = false, gpEnemyScan_ = false;
    bool gpPrimary_ = false, gpSecondary_ = false;
    float gpStickX_ = 0.0f, gpStickY_ = 0.0f;
    float gpRightX_ = 0.0f, gpRightY_ = 0.0f;
    float lookMouseDX_ = 0.0f, lookMouseDY_ = 0.0f;

    bool eActivate_ = false, eJump_ = false;
    bool ePrimaryDown_ = false, ePrimaryUp_ = false;
    bool eSecondaryDown_ = false, eSecondaryUp_ = false;
    bool eTargetLock_ = false, eToggle_ = false, eEnemyScan_ = false;
    bool ePov_ = false, eZoomIn_ = false, eZoomOut_ = false;
    std::atomic<bool> m_gamepadActive{false};

    std::uint32_t kFwd_ = 0x11, kBack_ = 0x1F, kLeft_ = 0x1E, kRight_ = 0x20;
    std::uint32_t kJump_ = 0x39, kSneak_ = 0x1D, kSprint_ = 0x38, kRun_ = 0x2A, kActivate_ = 0x12;

    std::uint32_t gpJump_ = 0x8000;
    std::uint32_t gpSneak_ = 0x0040;
    std::uint32_t gpSprint_ = 0x0100;
    std::uint32_t gpActivate_ = 0x1000;
};

}
