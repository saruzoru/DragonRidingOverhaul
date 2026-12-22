// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "input.h"

#include "config.h"
#include "flight.h"

#include <cmath>

namespace df {
namespace {
bool IsTriggerCode(std::uint32_t id) {
    return id == RE::BSWin32GamepadDevice::Key::kLeftTrigger || id == RE::BSWin32GamepadDevice::Key::kRightTrigger;
}

float ApplyDeadzone(float v, float dz = 0.15f) {
    const float a = std::fabs(v);
    if (a < dz) return 0.0f;
    const float scaled = (a - dz) / (1.0f - dz);
    return v < 0.0f ? -scaled : scaled;
}

}

const char* KeyName(int a_dik) {
    switch (a_dik) {
    case 0: return "None";
    case 0x01: return "Esc";
    case 0x02: return "1";
    case 0x03: return "2";
    case 0x04: return "3";
    case 0x05: return "4";
    case 0x06: return "5";
    case 0x07: return "6";
    case 0x08: return "7";
    case 0x09: return "8";
    case 0x0A: return "9";
    case 0x0B: return "0";
    case 0x0F: return "Tab";
    case 0x10: return "Q";
    case 0x11: return "W";
    case 0x12: return "E";
    case 0x13: return "R";
    case 0x14: return "T";
    case 0x15: return "Y";
    case 0x16: return "U";
    case 0x17: return "I";
    case 0x18: return "O";
    case 0x19: return "P";
    case 0x1D: return "LCtrl";
    case 0x1E: return "A";
    case 0x1F: return "S";
    case 0x20: return "D";
    case 0x21: return "F";
    case 0x22: return "G";
    case 0x23: return "H";
    case 0x24: return "J";
    case 0x25: return "K";
    case 0x26: return "L";
    case 0x2A: return "LShift";
    case 0x2C: return "Z";
    case 0x2D: return "X";
    case 0x2E: return "C";
    case 0x2F: return "V";
    case 0x30: return "B";
    case 0x31: return "N";
    case 0x32: return "M";
    case 0x38: return "LAlt";
    case 0x39: return "Space";
    case 0x3B: return "F1";
    case 0x3C: return "F2";
    case 0x3D: return "F3";
    case 0x3E: return "F4";
    case 0x3F: return "F5";
    case 0x40: return "F6";
    case 0x41: return "F7";
    case 0x42: return "F8";
    case 0x43: return "F9";
    case 0x44: return "F10";
    case 0x57: return "F11";
    case 0x58: return "F12";
    case 0xB8: return "RAlt";
    case 0x9D: return "RCtrl";
    default: return "Key";
    }
}

const char* MouseButtonName(int a_btn) {
    switch (a_btn) {
    case -1: return "None";
    case 0: return "Left Click";
    case 1: return "Right Click";
    case 2: return "Middle Click";
    case 3: return "Mouse 4";
    case 4: return "Mouse 5";
    case 5: return "Mouse 6";
    case 6: return "Mouse 7";
    case 7: return "Mouse 8";
    default: return "Mouse";
    }
}

const char* GamepadButtonName(int a_code) {
    using K = RE::BSWin32GamepadDevice::Key;
    switch (a_code) {
    case 0: return "Default / None";
    case K::kUp: return "D-Pad Up";
    case K::kDown: return "D-Pad Down";
    case K::kLeft: return "D-Pad Left";
    case K::kRight: return "D-Pad Right";
    case K::kStart: return "Start";
    case K::kBack: return "Back / Select";
    case K::kLeftThumb: return "L3 (Left Stick)";
    case K::kRightThumb: return "R3 (Right Stick)";
    case K::kLeftShoulder: return "LB";
    case K::kRightShoulder: return "RB";
    case K::kA: return "A";
    case K::kB: return "B";
    case K::kX: return "X";
    case K::kY: return "Y";
    case K::kLeftTrigger: return "LT";
    case K::kRightTrigger: return "RT";
    default: return "Button";
    }
}

Input& Input::Get() {
    static Input i;
    return i;
}

void Input::Register() {
    if (auto* mgr = RE::BSInputDeviceManager::GetSingleton()) {
        mgr->AddEventSink(this);
        spdlog::info("Input sink registered (keyboard + mouse + gamepad)");
    }
}

void Input::ResolveBindings() {
    auto* cm = RE::ControlMap::GetSingleton();
    auto* ue = RE::UserEvents::GetSingleton();
    if (!cm || !ue) return;

    auto kbKey = [&](const RE::BSFixedString& ev, std::uint32_t& out) {
        const auto k = cm->GetMappedKey(ev.c_str(), RE::INPUT_DEVICE::kKeyboard, RE::ControlMap::InputContextID::kGameplay);
        if (k < 0xFF) out = k;
    };
    auto gpKey = [&](const RE::BSFixedString& ev, std::uint32_t& out) {
        const auto k = cm->GetMappedKey(ev.c_str(), RE::INPUT_DEVICE::kGamepad, RE::ControlMap::InputContextID::kGameplay);
        if (k != 0 && k != 0xFF && k != 0xFFFF && k != 0xFFFFFFFFu) out = k;
    };
    std::lock_guard l(m_);
    kbKey(ue->forward, kFwd_);
    kbKey(ue->back, kBack_);
    kbKey(ue->strafeLeft, kLeft_);
    kbKey(ue->strafeRight, kRight_);
    kbKey(ue->jump, kJump_);
    kbKey(ue->sneak, kSneak_);
    kbKey(ue->sprint, kSprint_);
    kbKey(ue->run, kRun_);
    kbKey(ue->activate, kActivate_);

    gpKey(ue->jump, gpJump_);
    gpKey(ue->sneak, gpSneak_);
    gpKey(ue->sprint, gpSprint_);
    gpKey(ue->activate, gpActivate_);
    if (auto* idm = RE::BSInputDeviceManager::GetSingleton(); idm && idm->IsGamepadEnabled()) {
        m_gamepadActive = true;
    }
    spdlog::info("Bindings KB: fwd={:#x} back={:#x} left={:#x} right={:#x} jump={:#x} sneak={:#x} sprint={:#x} run={:#x} activate={:#x} | "
                 "GP: jump={:#x} sneak={:#x} sprint={:#x} activate={:#x}",
                 kFwd_, kBack_, kLeft_, kRight_, kJump_, kSneak_, kSprint_, kRun_, kActivate_,
                 gpJump_, gpSneak_, gpSprint_, gpActivate_);
}

InputSnapshot Input::Take() {
    std::lock_guard l(m_);
    InputSnapshot out{};
    out.stickX = gpStickX_;
    out.stickY = gpStickY_;
    out.kbForward = kbFwd_;
    out.kbBack = kbBack_;
    out.kbLeft = kbLeft_;
    out.kbRight = kbRight_;
    out.forward = kbFwd_ || gpStickY_ > 0.30f;
    out.back = kbBack_ || gpStickY_ < -0.30f;
    out.left = kbLeft_ || gpStickX_ < -0.30f;
    out.right = kbRight_ || gpStickX_ > 0.30f;
    out.up = kbUp_ || gpUp_;
    out.down = kbDown_ || gpDown_;
    out.boost = kbBoost_ || gpBoost_;
    bool physShift = false;
    if (!m_gamepadActive.load()) {
        DWORD fgPid = 0;
        if (HWND fg = ::GetForegroundWindow()) ::GetWindowThreadProcessId(fg, &fgPid);
        if (fgPid == ::GetCurrentProcessId()) {
            physShift = ((::GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0) ||
                        ((::GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0);
        }
    }
    out.walk = kbWalk_ || physShift;
    out.freeLookHeld = msFreeLook_ || kbFreeLook_ || gpFreeLook_;
    out.enemyScanHeld = kbEnemyScan_ || gpEnemyScan_;
    out.enemyScanPressed = eEnemyScan_;
    out.fireballHeld = msPrimary_ || gpPrimary_;
    out.breathHeld = msSecondary_ || gpSecondary_;

    out.activatePressed = eActivate_;
    out.jumpPressed = eJump_;
    out.fireballPressed = ePrimaryDown_;
    out.fireballReleased = ePrimaryUp_;
    out.breathPressed = eSecondaryDown_;
    out.breathReleased = eSecondaryUp_;
    out.targetLockPressed = eTargetLock_;
    out.togglePressed = eToggle_;
    out.povPressed = ePov_;
    out.zoomInPressed = eZoomIn_;
    out.zoomOutPressed = eZoomOut_;
    out.gamepadActive = m_gamepadActive.load();

    eActivate_ = eJump_ = false;
    ePrimaryDown_ = ePrimaryUp_ = false;
    eSecondaryDown_ = eSecondaryUp_ = false;
    eTargetLock_ = eToggle_ = eEnemyScan_ = false;
    ePov_ = eZoomIn_ = eZoomOut_ = false;
    return out;
}

void Input::TakeFallbackLook(float& a_mouseDX, float& a_mouseDY, float& a_rightX, float& a_rightY) {
    std::lock_guard l(m_);
    a_mouseDX = lookMouseDX_;
    a_mouseDY = lookMouseDY_;
    a_rightX = gpRightX_;
    a_rightY = gpRightY_;
    lookMouseDX_ = 0.0f;
    lookMouseDY_ = 0.0f;
}

void Input::ClearAll() {
    std::lock_guard l(m_);
    kbFwd_ = kbBack_ = kbLeft_ = kbRight_ = false;
    kbUp_ = kbDown_ = kbBoost_ = kbWalk_ = kbFreeLook_ = kbEnemyScan_ = false;
    msPrimary_ = msSecondary_ = msFreeLook_ = false;
    gpUp_ = gpDown_ = gpBoost_ = gpFreeLook_ = gpEnemyScan_ = false;
    gpPrimary_ = gpSecondary_ = false;
    gpStickX_ = gpStickY_ = 0.0f;
    gpRightX_ = gpRightY_ = 0.0f;
    lookMouseDX_ = lookMouseDY_ = 0.0f;
    eActivate_ = eJump_ = false;
    ePrimaryDown_ = ePrimaryUp_ = false;
    eSecondaryDown_ = eSecondaryUp_ = false;
    eTargetLock_ = eToggle_ = eEnemyScan_ = false;
    ePov_ = eZoomIn_ = eZoomOut_ = false;
}

RE::BSEventNotifyControl Input::ProcessEvent(RE::InputEvent* const* a_event, RE::BSTEventSource<RE::InputEvent*>*) {
    if (!a_event) return RE::BSEventNotifyControl::kContinue;
    const Config c = CfgSnapshot();
    auto* ui = RE::UI::GetSingleton();
    const bool menuCursor = ui && (ui->GameIsPaused() || ui->IsMenuOpen(RE::CursorMenu::MENU_NAME) || ui->IsMenuOpen(RE::Console::MENU_NAME));
    bool activateAny = false;
    std::lock_guard l(m_);
    for (auto* e = *a_event; e; e = e->next) {
        const auto etype = e->GetEventType();
        if (etype == RE::INPUT_EVENT_TYPE::kMouseMove) {
            if (!menuCursor) {
                auto* mm = static_cast<RE::MouseMoveEvent*>(e);
                if (mm && (mm->mouseInputX != 0 || mm->mouseInputY != 0)) {
                    lookMouseDX_ += static_cast<float>(mm->mouseInputX);
                    lookMouseDY_ += static_cast<float>(mm->mouseInputY);
                    m_gamepadActive = false;
                }
            }
            continue;
        }
        if (etype == RE::INPUT_EVENT_TYPE::kThumbstick) {
            auto* ts = static_cast<RE::ThumbstickEvent*>(e);
            if (!ts) continue;
            if (ts->IsLeft()) {
                gpStickX_ = ApplyDeadzone(ts->xValue);
                gpStickY_ = ApplyDeadzone(ts->yValue);
                if (gpStickX_ != 0.0f || gpStickY_ != 0.0f) m_gamepadActive = true;
            } else if (ts->IsRight()) {
                gpRightX_ = menuCursor ? 0.0f : ApplyDeadzone(ts->xValue);
                gpRightY_ = menuCursor ? 0.0f : ApplyDeadzone(ts->yValue);
                if (gpRightX_ != 0.0f || gpRightY_ != 0.0f) m_gamepadActive = true;
            }
            continue;
        }
        if (etype != RE::INPUT_EVENT_TYPE::kButton) continue;
        auto* b = e->AsButtonEvent();
        if (!b) continue;
        const auto dev = b->GetDevice();
        const auto id = b->GetIDCode();
        const bool pressed = b->IsPressed();
        const bool down = b->IsDown();
        const bool up = b->IsUp();

        if (down) {
            const auto* ue = RE::UserEvents::GetSingleton();
            if (ue && b->QUserEvent() == ue->activate) activateAny = true;

            if (ue && c.firstPersonKey == 0 && b->QUserEvent() == ue->togglePOV &&
                (dev != RE::INPUT_DEVICE::kGamepad || (c.gpFirstPersonButton == 0 && static_cast<int>(id) != c.gpTargetLockButton)))
                ePov_ = true;
            if (ue && b->QUserEvent() == ue->zoomIn) eZoomIn_ = true;
            if (ue && b->QUserEvent() == ue->zoomOut) eZoomOut_ = true;
        }

        if (dev == RE::INPUT_DEVICE::kKeyboard) {
            if (down) m_gamepadActive = false;
            if (id == kFwd_) kbFwd_ = pressed;
            if (id == kBack_) kbBack_ = pressed;
            if (id == kLeft_) kbLeft_ = pressed;
            if (id == kRight_) kbRight_ = pressed;
            if (id == kJump_) {
                kbUp_ = pressed;
                if (down) eJump_ = true;
            }
            if (id == kSneak_) kbDown_ = pressed;
            if (id == kRun_ || id == 0x2A || id == 0x36) kbWalk_ = pressed;
            if ((id == kSprint_ || id == 0x38) && id != 0x2A && id != 0x36) kbBoost_ = pressed;
            if (id == kActivate_ && down) eActivate_ = true;
            if (c.toggleKey > 0 && static_cast<int>(id) == c.toggleKey && down) eToggle_ = true;
            if (c.targetLockKey > 0 && static_cast<int>(id) == c.targetLockKey && down) eTargetLock_ = true;
            if (c.freeLookKey > 0 && static_cast<int>(id) == c.freeLookKey) kbFreeLook_ = pressed;
            if (c.enemyMarkerKey > 0) {
                const bool matchAlt = (c.enemyMarkerKey == 0x38 || c.enemyMarkerKey == 0xB8) && (id == 0x38 || id == 0xB8);
                if (matchAlt || static_cast<int>(id) == c.enemyMarkerKey) {
                    kbEnemyScan_ = pressed;
                    const bool sharedSprint = (id == kSprint_ || id == 0x38 || id == 0xB8);
                    if (sharedSprint) {
                        if (down) kbEnemyScanDownTick_ = ::GetTickCount64();
                        if (up && (::GetTickCount64() - kbEnemyScanDownTick_) < 380) eEnemyScan_ = true;
                    } else {
                        if (down) eEnemyScan_ = true;
                    }
                }
            }
            if (c.firstPersonKey > 0 && static_cast<int>(id) == c.firstPersonKey && down) ePov_ = true;
        } else if (dev == RE::INPUT_DEVICE::kMouse) {
            if (down) m_gamepadActive = false;
            if (down && id < 8) spdlog::debug("Mouse button {} down", id);
            if (static_cast<int>(id) == c.fireballButton) {
                msPrimary_ = pressed;
                if (down) ePrimaryDown_ = true;
                if (up) ePrimaryUp_ = true;
            }
            if (static_cast<int>(id) == c.breathButton) {
                msSecondary_ = pressed;
                if (down) eSecondaryDown_ = true;
                if (up) eSecondaryUp_ = true;
            }
            const bool sharedFreeLookLock = (c.freeLookMouse >= 0 && c.freeLookMouse == c.targetLockMouse);
            if (sharedFreeLookLock && static_cast<int>(id) == c.freeLookMouse) {
                msFreeLook_ = pressed;
                if (down) msFreeLookDownTick_ = ::GetTickCount64();
                if (up && (::GetTickCount64() - msFreeLookDownTick_) < 220) eTargetLock_ = true;
            } else {
                if (c.targetLockMouse >= 0 && static_cast<int>(id) == c.targetLockMouse && down) {
                    eTargetLock_ = true;
                }
                if (c.freeLookMouse >= 0 && static_cast<int>(id) == c.freeLookMouse) {
                    msFreeLook_ = pressed;
                }
            }
        } else if (dev == RE::INPUT_DEVICE::kGamepad) {
            const bool trig = IsTriggerCode(id);
            const bool active = trig ? (b->value >= 0.15f) : pressed;
            if (down || (trig && active)) m_gamepadActive = true;

            if (c.gpPrimaryButton > 0 && static_cast<int>(id) == c.gpPrimaryButton) {
                if (active && !gpPrimary_) ePrimaryDown_ = true;
                if (!active && gpPrimary_) ePrimaryUp_ = true;
                gpPrimary_ = active;
            }
            if (c.gpSecondaryButton > 0 && static_cast<int>(id) == c.gpSecondaryButton) {
                if (active && !gpSecondary_) eSecondaryDown_ = true;
                if (!active && gpSecondary_) eSecondaryUp_ = true;
                gpSecondary_ = active;
            }
            if (id == gpJump_) {
                if (active && !gpUp_) eJump_ = true;
                gpUp_ = active;
            }
            if (id == gpSneak_) {
                gpDown_ = active;
            }
            if (id == gpSprint_) {
                gpBoost_ = active;
            }
            const std::uint32_t landBtn = c.gpLandButton > 0 ? static_cast<std::uint32_t>(c.gpLandButton) : gpActivate_;
            if (id == landBtn && down) {
                eActivate_ = true;
            }
            if (c.gpTargetLockButton > 0 && static_cast<int>(id) == c.gpTargetLockButton && down) {
                eTargetLock_ = true;
            }
            if (c.gpFreeLookButton > 0 && static_cast<int>(id) == c.gpFreeLookButton) {
                gpFreeLook_ = active;
            }
            if (c.gpEnemyMarkerButton >= 0) {
                const std::uint32_t scanBtn = c.gpEnemyMarkerButton > 0 ? static_cast<std::uint32_t>(c.gpEnemyMarkerButton) : gpSprint_;
                if (scanBtn != 0 && id == scanBtn) {
                    const bool wasActive = gpEnemyScan_;
                    gpEnemyScan_ = active;
                    if (scanBtn == gpSprint_) {
                        if (active && !wasActive) gpEnemyScanDownTick_ = ::GetTickCount64();
                        if (!active && wasActive && (::GetTickCount64() - gpEnemyScanDownTick_) < 380) eEnemyScan_ = true;
                    } else {
                        if (active && !wasActive) eEnemyScan_ = true;
                    }
                }
            }
            if (c.gpToggleButton > 0 && static_cast<int>(id) == c.gpToggleButton && down) {
                eToggle_ = true;
            }
            if (c.gpFirstPersonButton > 0 && static_cast<int>(id) == c.gpFirstPersonButton && down) {
                ePov_ = true;
            }
        }
    }
    if (activateAny) Flight::Get().NoteActivatePress();
    return RE::BSEventNotifyControl::kContinue;
}

}
