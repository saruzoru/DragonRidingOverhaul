// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "hud.h"

#include "config.h"
#include "flight.h"
#include "input.h"
#include "sound.h"
#include "testtools.h"

#include <array>
#include <vector>

namespace df::hud {
namespace {
struct ImVec2 {
    float x, y;
};
struct ImDrawList;
using ImU32 = std::uint32_t;

using FnRegisterHud = std::int64_t (*)(void (*)());
using FnAddSectionItem = void (*)(const char*, void (*)());
using FnFgDrawList = ImDrawList* (*)();
using FnGetIO = void* (*)();
using FnAddCircle = void (*)(ImDrawList*, const ImVec2, float, ImU32, int, float);
using FnAddCircleFilled = void (*)(ImDrawList*, const ImVec2, float, ImU32, int);
using FnAddLine = void (*)(ImDrawList*, const ImVec2, const ImVec2, ImU32, float);
using FnAddRect = void (*)(ImDrawList*, const ImVec2, const ImVec2, ImU32, float, int, float);
using FnAddRectFilled = void (*)(ImDrawList*, const ImVec2, const ImVec2, ImU32, float, int);
using FnAddText = void (*)(ImDrawList*, const ImVec2, ImU32, const char*, const char*);
using FnAddTextFont = void (*)(ImDrawList*, const void*, float, const ImVec2, ImU32, const char*, const char*, float, const void*);
using FnGetFont = void* (*)();
using FnGetFontSize = float (*)();
using FnSliderFloat = bool (*)(const char*, float*, float, float, const char*, int);
using FnCheckbox = bool (*)(const char*, bool*);
using FnButton = bool (*)(const char*, ImVec2);
using FnText = void (*)(const char*, const char*);
using FnSeparatorText = void (*)(const char*);
using FnCollapsing = bool (*)(const char*, int);
using FnSameLine = void (*)(float, float);
using FnBeginTabBar = bool (*)(const char*, int);
using FnEndTabBar = void (*)();
using FnBeginTabItem = bool (*)(const char*, bool*, int);
using FnEndTabItem = void (*)();
using FnComboArr = bool (*)(const char*, int*, const char* const*, int, int);
using FnIsItemHovered = bool (*)(int);
using FnBeginTooltip = bool (*)();
using FnEndTooltip = void (*)();

struct Api {
    FnFgDrawList fg = nullptr;
    FnGetIO io = nullptr;
    FnAddCircle circle = nullptr;
    FnAddCircleFilled disc = nullptr;
    FnAddLine line = nullptr;
    FnAddRect rect = nullptr;
    FnAddRectFilled rectFilled = nullptr;
    FnAddText addText = nullptr;
    FnAddTextFont addTextFont = nullptr;
    FnGetFont getFont = nullptr;
    FnGetFontSize getFontSize = nullptr;
    FnSliderFloat slider = nullptr;
    FnCheckbox checkbox = nullptr;
    FnButton button = nullptr;
    FnText text = nullptr;
    FnSeparatorText sep = nullptr;
    FnCollapsing collapsing = nullptr;
    FnSameLine sameLine = nullptr;
    FnBeginTabBar beginTabBar = nullptr;
    FnEndTabBar endTabBar = nullptr;
    FnBeginTabItem beginTabItem = nullptr;
    FnEndTabItem endTabItem = nullptr;
    FnComboArr combo = nullptr;
    FnIsItemHovered hovered = nullptr;
    FnBeginTooltip beginTooltip = nullptr;
    FnEndTooltip endTooltip = nullptr;
} g;

std::string g_panelStatus;

ImVec2 DisplaySize() {
    auto* io = static_cast<std::uint8_t*>(g.io());
    return *reinterpret_cast<ImVec2*>(io + 8);
}

bool Project(const RE::NiPoint3& p, ImVec2& out) {
    auto* cam = RE::Main::WorldRootCamera();
    if (!cam) return false;
    float x = 0, y = 0, z = 0;
    RE::NiCamera::WorldPtToScreenPt3(cam->GetRuntimeData().worldToCam, cam->GetRuntimeData2().port, p, x, y, z, 1e-5f);
    if (z < 0.0f) return false;
    const ImVec2 ds = DisplaySize();
    out = {x * ds.x, (1.0f - y) * ds.y};
    return true;
}

void DrawTargetLockMarker(ImDrawList* dl, const ImVec2& p, const std::string& name) {
    const float sz = 22.0f;
    const float br = 8.0f;
    const ImU32 shadow = 0xB0000000;
    const ImU32 gold = 0xF0FFFFFF;

    const ImVec2 top{p.x, p.y - sz}, bot{p.x, p.y + sz}, lft{p.x - sz, p.y}, rgt{p.x + sz, p.y};
    g.line(dl, top, rgt, shadow, 4.0f);
    g.line(dl, rgt, bot, shadow, 4.0f);
    g.line(dl, bot, lft, shadow, 4.0f);
    g.line(dl, lft, top, shadow, 4.0f);
    g.line(dl, top, rgt, gold, 2.0f);
    g.line(dl, rgt, bot, gold, 2.0f);
    g.line(dl, bot, lft, gold, 2.0f);
    g.line(dl, lft, top, gold, 2.0f);

    g.line(dl, {p.x - sz - 4, p.y - br}, {p.x - sz - 4, p.y + br}, gold, 2.0f);
    g.line(dl, {p.x + sz + 4, p.y - br}, {p.x + sz + 4, p.y + br}, gold, 2.0f);
    g.disc(dl, p, 3.0f, gold, 12);
    if (!name.empty()) {
        const float tx = p.x - static_cast<float>(name.size()) * 3.5f;
        g.addText(dl, {tx + 1.0f, p.y + sz + 7.0f}, shadow, name.c_str(), nullptr);
        g.addText(dl, {tx, p.y + sz + 6.0f}, gold, name.c_str(), nullptr);
    }
}

ImU32 WithAlpha(ImU32 col, float k);

void DrawNearbyEnemyMarker(ImDrawList* dl, const ImVec2& p, const char* name, float alpha, bool showName) {
    if (alpha <= 0.005f) return;
    const float sz = 9.0f;
    const ImU32 shadow = WithAlpha(0xB0000000, alpha);
    const ImU32 mustard = WithAlpha(0xF021ADE1, alpha);
    const ImVec2 tl{p.x - sz, p.y - sz * 0.75f};
    const ImVec2 tr{p.x + sz, p.y - sz * 0.75f};
    const ImVec2 bt{p.x, p.y + sz};
    g.line(dl, tl, tr, shadow, 3.8f);
    g.line(dl, tr, bt, shadow, 3.8f);
    g.line(dl, bt, tl, shadow, 3.8f);
    g.line(dl, tl, tr, mustard, 2.0f);
    g.line(dl, tr, bt, mustard, 2.0f);
    g.line(dl, bt, tl, mustard, 2.0f);
    if (showName && name && name[0] != '\0') {
        const ImU32 textCol = WithAlpha(0xF08CE0F8, alpha);
        const float fontScale = 0.78f;
        const float fontSize = (g.addTextFont && g.getFont && g.getFontSize) ? (g.getFontSize() * fontScale) : 0.0f;
        const float usedScale = fontSize > 1.0f ? fontScale : 1.0f;
        const float tx = p.x - static_cast<float>(std::strlen(name)) * 3.5f * usedScale;
        const float ty = p.y + sz + 3.0f;
        if (fontSize > 1.0f) {
            void* font = g.getFont();
            g.addTextFont(dl, font, fontSize, {tx + 1.0f, ty + 1.0f}, shadow, name, nullptr, 0.0f, nullptr);
            g.addTextFont(dl, font, fontSize, {tx, ty}, textCol, name, nullptr, 0.0f, nullptr);
        } else {
            g.addText(dl, {tx + 1.0f, ty + 1.0f}, shadow, name, nullptr);
            g.addText(dl, {tx, ty}, textCol, name, nullptr);
        }
    }
}

void DrawUprightBar(ImDrawList* dl, const ImVec2& ds, float xPct, float yPct, float scalePct, float frac, std::uint32_t rgb, bool lowFlash) {
    const float sc = clampf(scalePct * 0.01f, 0.3f, 2.0f);
    const float barW = 14.0f * sc;
    const float barH = 210.0f * 0.60f * sc;
    const float cx = ds.x * clampf(xPct * 0.01f, 0.01f, 0.99f);
    const float cy = ds.y * clampf(yPct * 0.01f, 0.05f, 0.95f);
    const float x0 = cx - barW * 0.5f, x1 = cx + barW * 0.5f;
    const float y0 = cy - barH * 0.5f, y1 = cy + barH * 0.5f;
    const float fillTop = y1 - barH * frac;
    const ImU32 borderCol = lowFlash ? 0xF06060FF : 0xE0C8D0D8;

    const std::uint32_t rC = (rgb >> 16) & 0xFF, gC = (rgb >> 8) & 0xFF, bC = rgb & 0xFF;
    const ImU32 fillCol = 0xF0000000u | (bC << 16) | (gC << 8) | rC;
    const ImU32 hiCol = 0x50FFFFFFu;

    if (g.rectFilled && g.rect) {
        g.rectFilled(dl, {x0 - 3.0f, y0 - 3.0f}, {x1 + 3.0f, y1 + 3.0f}, 0xC8080A10, 2.0f, 0);
        g.rectFilled(dl, {x0, y0}, {x1, y1}, 0xD8121622, 1.0f, 0);
        if (frac > 0.005f) {
            g.rectFilled(dl, {x0, fillTop}, {x1, y1}, fillCol, 1.0f, 0);
            g.rectFilled(dl, {x0 + 1.0f, fillTop}, {x0 + barW * 0.38f, y1}, hiCol, 1.0f, 0);
        }

        g.rect(dl, {x0 - 3.0f, y0 - 3.0f}, {x1 + 3.0f, y1 + 3.0f}, borderCol, 2.0f, 0, 1.5f);
        const float cap = 7.0f * sc;
        g.line(dl, {cx, y0 - 3.0f - cap}, {x1 + 4.0f, y0 - 3.0f}, borderCol, 2.0f);
        g.line(dl, {cx, y0 - 3.0f - cap}, {x0 - 4.0f, y0 - 3.0f}, borderCol, 2.0f);
        g.line(dl, {cx, y1 + 3.0f + cap}, {x1 + 4.0f, y1 + 3.0f}, borderCol, 2.0f);
        g.line(dl, {cx, y1 + 3.0f + cap}, {x0 - 4.0f, y1 + 3.0f}, borderCol, 2.0f);
    } else {
        g.line(dl, {cx, y0 - 3.0f}, {cx, y1 + 3.0f}, borderCol, barW + 6.0f);
        g.line(dl, {cx, y0}, {cx, y1}, 0xD8101420, barW + 2.0f);
        if (frac > 0.005f) {
            g.line(dl, {cx, fillTop}, {cx, y1}, fillCol, barW);
            g.line(dl, {cx - barW * 0.2f, fillTop}, {cx - barW * 0.2f, y1}, hiCol, barW * 0.3f);
        }
    }
}

void DrawDragonManaBar(ImDrawList* dl, const ImVec2& ds, const Shared& s, const Config& c) {
    static bool lastEnabled = false;
    static float lastFrac = 1.0f;
    static std::uint64_t revealUntil = 0;

    if (s.manaExternal) return;
    const std::uint64_t now = ::GetTickCount64();
    if (!s.manaEnabled || !s.controlEnabled) {
        lastEnabled = false;
        return;
    }
    const float frac = clampf(s.mana / std::max(1.0f, s.manaMax), 0.0f, 1.0f);
    if (!lastEnabled || std::abs(frac - lastFrac) > 0.002f) {
        revealUntil = now + 3000;
        lastEnabled = true;
    }
    lastFrac = frac;
    if (!c.manaBarAlwaysShow && frac >= 0.995f && now > revealUntil) return;
    DrawUprightBar(dl, ds, c.manaBarX, c.manaBarY, c.manaBarScale, frac, s.manaBarColor ? s.manaBarColor : 0x9BC7DE,
                   frac < 0.15f && ((now / 220) % 2 == 0));
}

void DrawDragonHealthBar(ImDrawList* dl, const ImVec2& ds, const Shared& s, const Config& c) {
    if (s.healthExternal || !s.healthShown) return;
    DrawUprightBar(dl, ds, c.healthBarX, c.healthBarY, c.manaBarScale, clampf(s.health, 0.0f, 1.0f), s.healthBarColor,
                   s.health < 0.25f && ((::GetTickCount64() / 220) % 2 == 0));
}

ImU32 WithAlpha(ImU32 col, float k) {
    const auto al = static_cast<std::uint32_t>(std::lround(static_cast<float>(col >> 24) * clampf(k, 0.0f, 1.0f)));
    return (col & 0x00FFFFFFu) | (al << 24);
}

ImU32 Lerp(ImU32 a, ImU32 b, float t) {
    t = clampf(t, 0.0f, 1.0f);
    ImU32 out = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        const float x = static_cast<float>((a >> sh) & 0xFF), y = static_cast<float>((b >> sh) & 0xFF);
        out |= static_cast<ImU32>(std::lround(x + (y - x) * t)) << sh;
    }
    return out;
}

void DrawReticle(ImDrawList* dl, const ImVec2& a, float r, ImU32 col, float hitAge, float killAge) {
    constexpr float kHit = 0.10f, kHitColour = 0.26f, kHitHold = 0.12f;
    constexpr float kFold = 0.05f, kSlam = 0.08f, kHold = 0.06f, kUnfold = 0.30f;
    constexpr ImU32 kOrange = 0xF03A8CE6;
    constexpr ImU32 kCrimson = 0xF8301CC8;
    constexpr ImU32 kShadow = 0x80000000;
    constexpr float d = 0.70710678f;
    constexpr float kCut = 0.30f;
    if (killAge >= 0.0f && killAge < kSlam + kHold + kUnfold) {
        float m = 1.0f;
        if (killAge < kFold) {
            const float u = killAge / kFold;
            m = 1.0f - (1.0f - u) * (1.0f - u);
        } else if (killAge > kSlam + kHold) {
            const float u = (killAge - kSlam - kHold) / kUnfold;
            m = 1.0f - u * u * (3.0f - 2.0f * u);
        }
        float sc = 1.0f;
        if (killAge < kSlam) {
            const float u = killAge / kSlam;
            sc = 1.5f - 0.5f * (1.0f - (1.0f - u) * (1.0f - u));
        }
        ImVec2 p = a;
        if (killAge < kSlam + 0.06f) {
            const float k = 1.0f - killAge / (kSlam + 0.06f);
            p.x += 2.0f * k * std::sin(killAge * 2.0f * kPi * 38.0f);
            p.y += 2.0f * k * std::sin(killAge * 2.0f * kPi * 47.0f + 0.7f);
        }
        const ImU32 lineCol = Lerp(col, kCrimson, m);
        const float width = 2.0f + 0.5f * m;
        const float rr = r * (1.0f + (sc - 1.0f) * m);
        const float half = r * 1.1f * sc;
        constexpr int kSeg = 12;
        for (int pass = 0; pass < 2; ++pass) {
            for (int q = 0; q < 4; ++q) {
                const float phi = kPi * 0.25f + kPi * 0.5f * q;
                const ImVec2 dir{std::cos(phi), std::sin(phi)};
                ImVec2 prev{};
                for (int i = 0; i <= kSeg; ++i) {
                    const float s = static_cast<float>(i) / kSeg;
                    const float th = phi - kPi * 0.25f + kPi * 0.5f * s;
                    const ImVec2 onRing{p.x + std::cos(th) * rr, p.y + std::sin(th) * rr};

                    const float along = half * (kCut + (1.0f - kCut) * (1.0f - std::fabs(2.0f * s - 1.0f)));
                    const ImVec2 onArm{p.x + dir.x * along, p.y + dir.y * along};
                    const ImVec2 pt{onRing.x + (onArm.x - onRing.x) * m, onRing.y + (onArm.y - onRing.y) * m};
                    if (i > 0) {
                        if (pass == 0) g.line(dl, {prev.x + 1.0f, prev.y + 1.0f}, {pt.x + 1.0f, pt.y + 1.0f}, kShadow, width + 2.0f);
                        else g.line(dl, prev, pt, lineCol, width);
                    }
                    prev = pt;
                }
            }
        }
        if (m < 0.98f) g.disc(dl, p, 2.5f, WithAlpha(col, 1.0f - m), 12);
        return;
    }
    float sc = 1.0f;
    ImU32 ring = col;
    float width = 2.0f;
    const bool hit = hitAge >= 0.0f && hitAge < kHit;
    const float u = hit ? hitAge / kHit : 1.0f;
    if (hit) sc = 1.0f + 0.2f * (1.0f - u * u);
    if (hitAge >= 0.0f && hitAge < kHitColour) {
        const float back = hitAge < kHitHold ? 0.0f : (hitAge - kHitHold) / (kHitColour - kHitHold);
        ring = Lerp(kOrange, col, back);
        width = 3.0f - back;
    }
    const float rr = r * sc;
    g.circle(dl, a, rr, kShadow, 32, width + 2.0f);
    g.circle(dl, a, rr, ring, 32, width);
    g.disc(dl, a, 2.5f, ring, 12);
    if (hit) {
        const ImU32 tick = WithAlpha(0xF0FFFFFF, 1.0f - u);
        const float r0 = rr + 3.0f + 4.0f * u, r1 = r0 + 6.0f;
        for (int i = 0; i < 4; ++i) {
            const float dx = (i & 1) ? d : -d, dy = (i & 2) ? d : -d;
            g.line(dl, {a.x + dx * r0, a.y + dy * r0}, {a.x + dx * r1, a.y + dy * r1}, WithAlpha(kShadow, 1.0f - u), 4.0f);
            g.line(dl, {a.x + dx * r0, a.y + dy * r0}, {a.x + dx * r1, a.y + dy * r1}, tick, 2.0f);
        }
    }
}

void DrawHud() {
    const Config& c = Cfg();
    auto* ui = RE::UI::GetSingleton();
    if (!ui || ui->GameIsPaused()) return;
    auto& f = Flight::Get();
    if (!f.IsRidingDragon()) return;
    {
        static std::uint64_t warnedFor = 0;
        const std::uint64_t last = f.LastStepTick();
        if (last != 0 && ::GetTickCount64() - last > 2000 && warnedFor != last) {
            warnedFor = last;
            auto* pl = RE::PlayerCharacter::GetSingleton();
            const RE::NiPoint3 pp = pl ? pl->GetPosition() : RE::NiPoint3{};
            const RE::NiPoint3 sp = f.LastSetPos();
            spdlog::error("No flight step for {} ms while riding (the player's update stopped?) player ({},{},{}) dragon set to ({},{},{})",
                          ::GetTickCount64() - last, pp.x, pp.y, pp.z, sp.x, sp.y, sp.z);
        }
    }
    if (Flight::FreeCamera()) return;
    const Shared s = f.GetShared();
    auto* dl = g.fg();
    if (!dl) return;
    const ImVec2 ds = DisplaySize();

    if (c.radarOverlayOpacity > 0.005f && g.rectFilled) {
        const float age = f.RadarOverlayAge();
        const float rise = clampf(c.radarOverlayRiseSec, 0.01f, 3.0f);
        const float total = std::max(rise + 0.05f, c.radarOverlayDurationSec);
        if (age >= 0.0f && age < total) {
            float k = 0.0f;
            if (age < rise) {
                k = age / rise;
            } else {
                const float u = clampf((age - rise) / (total - rise), 0.0f, 1.0f);
                constexpr float kExp = 4.5f;
                const float eMin = std::exp(-kExp);
                k = (std::exp(-kExp * u) - eMin) / (1.0f - eMin);
            }
            const float a = clampf(c.radarOverlayOpacity * k, 0.0f, 1.0f);
            if (a > 0.002f) {
                const auto al = static_cast<std::uint32_t>(std::lround(a * 255.0f));
                const ImU32 redCol = (al << 24) | 0x001212B8u;
                g.rectFilled(dl, {0.0f, 0.0f}, ds, redCol, 0.0f, 0);
            }
        }
    }

    if (c.airShowFallbackBar && (s.thinAir || s.air < 0.995f)) {
        const float w = 260.0f, x0 = ds.x * 0.5f - w * 0.5f, y = ds.y * 0.62f;
        const float a = clampf(s.air, 0.0f, 1.0f);
        const bool flash = a <= 0.0f && (::GetTickCount64() / 250) % 2 == 0;
        const ImU32 col = a > 0.35f ? 0xF0FFA03A : (flash ? 0xF0FFFFFF : 0xF04040FF);
        g.line(dl, {x0 - 2.0f, y}, {x0 + w + 2.0f, y}, 0xA0000000, 12.0f);
        if (a > 0.0f) g.line(dl, {x0, y}, {x0 + w * a, y}, col, 8.0f);
        g.addText(dl, {x0, y - 26.0f}, col, a > 0.0f ? "THIN AIR - dive" : "NO AIR - dive!", nullptr);
    }

    DrawDragonManaBar(dl, ds, s, c);
    DrawDragonHealthBar(dl, ds, s, c);

    if (!s.controlEnabled) return;
    if (!c.showReticle) return;

    const bool gp = Input::Get().UsingGamepad();

    if (s.mode == Mode::kLanding) {
        g.addText(dl, {ds.x * 0.5f - 85.0f, ds.y * 0.78f}, 0xC8FFFFFF, "Landing...  (Jump: cancel)", nullptr);
        return;
    }
    if (s.mode == Mode::kFlying && s.edgeTurn) {
        g.addText(dl, {ds.x * 0.5f - 150.0f, ds.y * 0.78f}, 0xC8FFFFFF, "The edge of the world - the dragon is turning back", nullptr);
    }

    if (s.mode == Mode::kLanded && s.dismounting && ::GetTickCount64() - s.dismountTick < 400) {
        g.addText(dl, {ds.x * 0.5f - 60.0f, ds.y * 0.78f}, 0xC8FFFFFF, "Getting off...", nullptr);
        return;
    }
    if (s.mode == Mode::kDescending) {
        g.addText(dl, {ds.x * 0.5f - 90.0f, ds.y * 0.78f}, 0xC8FFFFFF, "Landing...  (Jump: keep flying)", nullptr);
        return;
    }

    const bool canAim = s.steering || s.mode == Mode::kLanded;
    if (!canAim) return;

    const float r = c.reticleSize;
    const ImVec2 a{ds.x * 0.5f, ds.y * 0.5f};
    {
        const ImU32 col = s.hardLocked ? 0xF0FFFFFF : (s.aimLocked ? 0xF03C3CFF : 0xE6FFFFFF);
        DrawReticle(dl, a, r, col, c.hitReticle ? f.HitFxAge() : 1.0e9f, c.killReticle ? f.KillFxAge() : 1.0e9f);
    }

    if (s.nearbyEnemyCount > 0 && s.nearbyEnemyAlpha > 0.005f) {
        const float baseAlpha = clampf(c.enemyMarkerOpacity * s.nearbyEnemyAlpha, 0.0f, 1.0f);
        if (baseAlpha > 0.005f) {
            const int nEnemies = std::min(s.nearbyEnemyCount, static_cast<int>(s.nearbyEnemies.size()));
            for (int i = 0; i < nEnemies; ++i) {
                const float alpha = clampf(baseAlpha * s.nearbyEnemies[i].alpha, 0.0f, 1.0f);
                if (alpha <= 0.005f) continue;
                ImVec2 ep{};
                if (Project(s.nearbyEnemies[i].pos, ep)) {
                    DrawNearbyEnemyMarker(dl, ep, s.nearbyEnemies[i].name, alpha, c.enemyMarkerShowNames);
                }
            }
        }
    }

    if (s.hardLocked) {
        ImVec2 lp{};
        if (Project(s.lockPoint, lp)) {
            DrawTargetLockMarker(dl, lp, s.lockName);
        }
    }

    if (s.mode == Mode::kLanded) {
        if (c.showHints && f.LandedTime() < 10.0f) {
            const std::string hint = gp
                ? std::format("L-Stick walk  |  {} tap: fireball / hold: breath  |  {} tap: bite / hold: melee (stick side: wing, down: tail)  |{}  {} lock  |  Jump take off",
                              GamepadButtonName(c.gpPrimaryButton), GamepadButtonName(c.gpSecondaryButton),
                              c.grabEnable ? "  both: grab  |" : "", GamepadButtonName(c.gpTargetLockButton))
                : std::format("W/S walk  A/D turn  |  {} tap: fireball / hold: breath  |  {} tap: bite / hold: melee (A/D: wing, S: tail)  |{}  {} lock  |  Space take off",
                              MouseButtonName(c.fireballButton), MouseButtonName(c.breathButton), c.grabEnable ? "  both: grab  |" : "",
                              c.targetLockMouse >= 0 ? MouseButtonName(c.targetLockMouse) : KeyName(c.targetLockKey));
            g.addText(dl, {ds.x * 0.5f - 300.0f, ds.y * 0.78f}, 0xC8FFFFFF, hint.c_str(), nullptr);
        }
        return;
    }

    if (c.showHints && s.mode == Mode::kFlying && f.FlightTime() < 10.0f) {
        const std::string hint = gp
            ? std::format("R-Stick steer  |  L-Stick boost/hover  |  {} tap: fireball / hold: breath  |  {} breath below  |  {} lock  |  {} land  |  {} vanilla",
                          GamepadButtonName(c.gpPrimaryButton), GamepadButtonName(c.gpSecondaryButton),
                          GamepadButtonName(c.gpTargetLockButton),
                          c.gpLandButton > 0 ? GamepadButtonName(c.gpLandButton) : "Activate",
                          GamepadButtonName(c.gpToggleButton))
            : std::format("Mouse steer  |  W/Alt boost  S hover  Shift+WASD hover-move  |  {} tap: fireball / hold: breath  |  {} breath below  |  {} lock  |  E land  |  {} vanilla",
                          MouseButtonName(c.fireballButton), MouseButtonName(c.breathButton),
                          c.targetLockMouse >= 0 ? MouseButtonName(c.targetLockMouse) : KeyName(c.targetLockKey),
                          KeyName(c.toggleKey));
        g.addText(dl, {ds.x * 0.5f - 340.0f, ds.y * 0.80f}, 0xC8FFFFFF, hint.c_str(), nullptr);
    }
    if (s.waitingForTerrain)
        g.addText(dl, {ds.x * 0.5f - 105.0f, ds.y * 0.5f + r + 14.0f}, 0xC8FFFFFF, "terrain ahead is still loading", nullptr);
    ImVec2 n{};
    if (c.showHeadMarker && s.noseValid && Project(s.nosePoint, n)) {
        const float h = r * 0.45f;
        const ImU32 col = 0xD040C0FF;
        g.line(dl, {n.x - h, n.y}, {n.x + h, n.y}, col, 2.0f);
        g.line(dl, {n.x, n.y - h}, {n.x, n.y + h}, col, 2.0f);
    }
}

void Text(const std::string& s) { g.text(s.c_str(), nullptr); }

void HelpTooltip(const char* help) {
    if (!help || !*help || !g.hovered || !g.beginTooltip || !g.endTooltip) return;
    if (g.hovered(0)) {
        if (g.beginTooltip()) {
            g.text(help, nullptr);
            g.endTooltip();
        }
    }
}

struct BindingChoice {
    int code;
    const char* label;
};

bool DrawBindingCombo(const char* label, int& value, const BindingChoice* choices, int count, const char* help) {
    if (!g.combo) {
        float tmp = static_cast<float>(value);
        const bool ch = g.slider(label, &tmp, -1.0f, 65535.0f, "%.0f", 0);
        if (ch) value = static_cast<int>(std::lround(tmp));
        HelpTooltip(help);
        return ch;
    }
    int cur = 0;
    const char* names[32]{};
    const int n = std::min(count, 32);
    for (int i = 0; i < n; ++i) {
        names[i] = choices[i].label;
        if (choices[i].code == value) cur = i;
    }
    const bool changed = g.combo(label, &cur, names, n, -1);
    if (changed && cur >= 0 && cur < n) value = choices[cur].code;
    HelpTooltip(help);
    return changed;
}

constexpr BindingChoice kMouseChoices[] = {
    {-1, "None / Disabled"},
    {0, "Left Click (LMB)"},
    {1, "Right Click (RMB)"},
    {2, "Middle Click (MMB)"},
    {3, "Mouse 4 (Back)"},
    {4, "Mouse 5 (Forward)"},
    {5, "Mouse 6"},
    {6, "Mouse 7"},
};

constexpr BindingChoice kKeyChoices[] = {
    {0, "None / Disabled"},
    {0x38, "Left / Right Alt"},
    {0x2A, "Left Shift"},
    {0x1D, "Left Ctrl"},
    {0x44, "F10"},
    {0x43, "F9"},
    {0x42, "F8"},
    {0x41, "F7"},
    {0x40, "F6"},
    {0x3F, "F5"},
    {0x57, "F11"},
    {0x58, "F12"},
    {0x10, "Q"},
    {0x13, "R"},
    {0x14, "T"},
    {0x21, "F"},
    {0x22, "G"},
    {0x23, "H"},
    {0x2C, "Z"},
    {0x2D, "X"},
    {0x2E, "C"},
    {0x2F, "V"},
    {0x30, "B"},
    {0x0F, "Tab"},
};

constexpr BindingChoice kEnemyModeChoices[] = {
    {2, "Dragon Radar (Click: Roar & Fade)"},
    {1, "Toggle on Click"},
    {0, "Hold"},
};

constexpr BindingChoice kEnemyGamepadChoices[] = {
    {-1, "None / Disabled"},
    {0, "Default (Sprint Button)"},
    {0x0100, "Left Bumper (LB)"},
    {0x0200, "Right Bumper (RB)"},
    {0x0040, "Left Stick Click (L3)"},
    {0x0080, "Right Stick Click (R3)"},
    {0x2000, "B"},
    {0x4000, "X"},
    {0x8000, "Y"},
    {0x1000, "A"},
    {0x0001, "D-Pad Up"},
    {0x0002, "D-Pad Down"},
    {0x0004, "D-Pad Left"},
    {0x0008, "D-Pad Right"},
    {0x0020, "Back / Select"},
};

constexpr BindingChoice kGamepadChoices[] = {
    {0, "None / Default"},
    {0x000A, "Right Trigger (RT)"},
    {0x0009, "Left Trigger (LT)"},
    {0x0200, "Right Bumper (RB)"},
    {0x0100, "Left Bumper (LB)"},
    {0x0080, "Right Stick Click (R3)"},
    {0x0040, "Left Stick Click (L3)"},
    {0x1000, "A"},
    {0x2000, "B"},
    {0x4000, "X"},
    {0x8000, "Y"},
    {0x0001, "D-Pad Up"},
    {0x0002, "D-Pad Down"},
    {0x0004, "D-Pad Left"},
    {0x0008, "D-Pad Right"},
    {0x0020, "Back / Select"},
};

void DrawParam(const ParamInfo& p, std::byte* base) {
    switch (p.kind) {
    case ParamInfo::Kind::kFloat:
        g.slider(p.key, reinterpret_cast<float*>(base + p.offset), p.lo, p.hi, "%.2f", 0);
        break;
    case ParamInfo::Kind::kBool:
        g.checkbox(p.key, reinterpret_cast<bool*>(base + p.offset));
        break;
    case ParamInfo::Kind::kInt: {
        int* v = reinterpret_cast<int*>(base + p.offset);
        float tmp = static_cast<float>(*v);
        if (g.slider(p.key, &tmp, p.lo, p.hi, "%.0f", 0)) *v = static_cast<int>(std::lround(tmp));
        break;
    }
    }
    HelpTooltip(p.help);
}

void DrawSectionParams(const char* sectionName, std::byte* base) {
    for (const auto& p : Params()) {
        if (std::string_view(p.section) == sectionName) DrawParam(p, base);
    }
}

void DrawTestTools() {
    static int tier = 0;
    static std::vector<BindingChoice> tiers;
    if (tiers.empty())
        for (int i = 0; i < testtools::TierCount(); ++i) tiers.push_back({i, testtools::TierName(i)});

    g.sep("Spawn a Tamed Dragon");
    Text("Spawned on the ground in front of you, already under Bend Will: walk up and activate it to ride.");
    DrawBindingCombo("Dragon", tier, tiers.data(), static_cast<int>(tiers.size()),
                     "Which vanilla dragon. Each comes with its own breath, fireball / ice storm and strength");
    if (g.button("Spawn Fire Dragon", {0, 0})) testtools::RequestSpawnDragon(testtools::Breath::kFire, tier);
    HelpTooltip("Fire Breath + fireballs");
    g.sameLine(0, -1);
    if (g.button("Spawn Frost Dragon", {0, 0})) testtools::RequestSpawnDragon(testtools::Breath::kFrost, tier);
    HelpTooltip("Frost Breath + ice storm");
    Text("Fire and frost are the standard dragon breaths.");
    Text("A new test dragon replaces the last one (the game keeps only one tamed dragon).");
    Text("Outdoors only. As with Bend Will, an hour of game time after you first get on it the dragon flies off the next time you are not riding it.");

    g.sep("Shouts");
    if (g.button("Learn Bend Will (all three words)", {0, 0})) testtools::RequestLearnBendWill();
    HelpTooltip("Adds the Bend Will shout and teaches and unlocks GOL, HAH and DOV (no dragon souls spent)");

    if (const std::string s = testtools::Status(); !s.empty()) Text(s);
}

void Slide(const char* label, float& v, float lo, float hi, const char* fmt, const char* help = nullptr) {
    g.slider(label, &v, lo, hi, fmt, 0);
    HelpTooltip(help);
}

void SlideInt(const char* label, int& v, float lo, float hi, const char* help = nullptr) {
    float tmp = static_cast<float>(v);
    if (g.slider(label, &tmp, lo, hi, "%.0f", 0)) v = static_cast<int>(std::lround(tmp));
    HelpTooltip(help);
}

void Check(const char* label, bool& v, const char* help = nullptr) {
    g.checkbox(label, &v);
    HelpTooltip(help);
}

template <std::size_t N>
void Pick(const char* label, int& v, const BindingChoice (&choices)[N], const char* help = nullptr) {
    DrawBindingCombo(label, v, choices, static_cast<int>(N), help);
}

void PageFlying(Config& c) {
    g.sep("Speed");
    Slide("Flying speed", c.cruiseSpeed, 300, 6000, "%.0f");
    Slide("Boost speed", c.boostSpeed, 300, 9000, "%.0f", "With W or Sprint held");
    Slide("Climb speed", c.climbSpeed, 0, 4000, "%.0f", "With Jump held");
    Slide("Dive speed", c.diveSpeed, 0, 5000, "%.0f", "With Sneak held");
    Slide("Walking speed on the ground", c.groundWalkSpeed, 50, 1500, "%.0f");
    Slide("Running speed on the ground", c.groundRunSpeed, 50, 3000, "%.0f");

    g.sep("Steering");
    Check("Always fly forward", c.autoForward, "On: the dragon keeps flying toward the crosshair, W boosts and S brakes.\nOff: it only moves while you hold a key.");
    Slide("Turning speed", c.turnRateFast, 0.2f, 6, "%.2f", "At flying speed");
    Slide("Turning speed when slow", c.turnRateSlow, 0.2f, 6, "%.2f");
    if (g.collapsing("More steering options", 0)) {
        Slide("Time to speed up (seconds)", c.accelTime, 0.05f, 3, "%.2f");
        Slide("Time to brake (seconds)", c.brakeTime, 0.05f, 4, "%.2f");
        Slide("Strafe and backward speed", c.hoverMoveSpeed, 0, 2000, "%.0f");
        Slide("Steepest climb or dive (degrees)", c.maxFlightPitchDeg, 0, 85, "%.0f");
        Slide("Most tilt in a turn (degrees)", c.maxBankDeg, 0, 85, "%.0f");
        Slide("Lowest height above the ground", c.minClearance, 50, 3000, "%.0f");
        Check("Climb over rocks and buildings ahead", c.avoidObstacles);
        Check("Rocks and buildings stop the dragon", c.solidWorld, "Off: it flies through them");
    }

    g.sep("Landing");
    Check("Land where you are", c.manualLanding, "Off: the dragon picks its own landing spot, as in the base game");
    Check("Brake and dive near the ground to land", c.landByDive);
    Check("No landing inside walled cities", c.noCityLanding);
    Slide("No fall damage after getting off (seconds)", c.fallProtectSeconds, 0, 30, "%.0f");

    g.sep("People in the way");
    Check("Knock people down when flying low over them", c.knockDown);
    if (c.knockDown) {
        Check("Followers too", c.knockAllies);
        Slide("Knock-down force", c.knockForce, 1, 40, "%.0f");
    }

    g.sep("Map");
    Check("Turn back at the border of Skyrim", c.worldBorderTurn, "Off: you can fly past the border until the land ends");
    if (c.worldBorderTurn) Slide("How far past the border", c.worldBorderBeyond, 0, 40000, "%.0f", "4096 is one map cell");
    Check("No fast travel while riding", c.noFastTravelRiding, "Fast travel on a dragon can break the game");
    Check("Base game controls in Apocrypha", c.vanillaInApocrypha, "For the Miraak fight. You can still switch with the toggle key.");

    g.sep("Thin air");
    Slide("Air gets thin above this height (0 = off)", c.airCeiling, 0, 100000, "%.0f");
    if (c.airCeiling > 0.0f) {
        Slide("Seconds of air", c.airSeconds, 1, 120, "%.0f");
        Slide("Health lost per second without air (%)", c.airDamagePerSec, 0, 100, "%.0f");
        Check("No thin air in Apocrypha", c.airDisableInApocrypha);
    }
}

void PageCombat(Config& c) {
    g.sep("Dragon damage");
    Slide("Dragon damage", c.dragonDamagePercent, 10, 500, "%.0f%%", "All damage your dragon does while you ride it. 100% is normal.");
    Check("Ignore difficulty", c.dragonFullDamage,
          "Expert, Master and Legendary cut the damage you and your dragon do.\nOn: your dragon does its full damage on those too. Your own damage stays the same.");
    if (g.collapsing("Damage per attack", 0)) {
        Text("These multiply with the dragon damage above.");
        Slide("Breath damage", c.breathDamageMult, 0.5f, 5, "x %.2f");
        Slide("Fireball damage", c.fireballDamageMult, 0.1f, 5, "x %.2f");
        Slide("Bite, claw, wing and tail damage", c.meleeDamageMult, 0.5f, 5, "x %.2f");
    }

    g.sep("Attacks");
    Slide("Time between fireballs (seconds)", c.fireballCooldown, 0, 10, "%.1f");
    Slide("Time between breaths (seconds)", c.breathCooldown, 0, 10, "%.1f");
    Slide("Time between ground attacks (seconds)", c.meleeCooldown, 0.15f, 4, "%.2f");
    Check("Grab people on the ground", c.grabEnable, "Both attack buttons together: the dragon grabs who is in front of its mouth");
    if (c.grabEnable) {
        Check("Grab anyone, not only enemies", c.grabAnyNpc, "Followers, children and essential people are never grabbed");
        Slide("Time between grabs (seconds)", c.grabCooldown, 1, 30, "%.0f");
    }
    Check("Your dragon's attacks count as your crimes", c.crimesAsRider);
    if (g.collapsing("More attack options", 0)) {
        Slide("Hold this long for breath instead of fireball (seconds)", c.primaryBreathHoldSec, 0.08f, 0.8f, "%.2f");
        Slide("Breath angle in the air (degrees)", c.flightBreathConeDeg, 10, 180, "%.0f", "How far to the side the dragon can breathe. 180 is anywhere.");
        Slide("Breath angle on the ground (degrees)", c.landedBreathConeDeg, 5, 180, "%.0f");
        Slide("Aim help (degrees)", c.aimAssistDeg, 0, 20, "%.0f", "Shots go for a target this close to the crosshair. 0 is off.");
        Slide("Ground attack reach", c.meleeReachMult, 0.5f, 3, "x %.2f");
        Slide("Bite reach", c.biteReachMult, 0.5f, 3, "x %.2f");
        Slide("Wing reach", c.wingReachMult, 0.5f, 3, "x %.2f");
        Slide("Fireball size", c.fireballScale, 0.2f, 2, "x %.2f");
        Slide("Fireball explosion size", c.fireballImpactScale, 0.2f, 2, "x %.2f");
    }

    g.sep("Target lock");
    Slide("Longest lock distance", c.targetLockMaxDist, 2000, 40000, "%.0f");
    Slide("How close to the crosshair (degrees)", c.targetLockConeDeg, 5, 60, "%.0f");

    g.sep("Dragon mana");
    Check("Breath and fireballs use dragon mana", c.useDragonMana, "Shown as a bar on the right side");
    if (c.useDragonMana) {
        Slide("Most mana", c.dragonManaMax, 20, 500, "%.0f");
        Slide("Fireball cost", c.fireballManaCost, 0, 60, "%.0f");
        Slide("Breath cost per second", c.breathManaPerSec, 0, 60, "%.0f");
        Slide("Sonar cost", c.radarManaCost, 0, 60, "%.0f");
        Slide("Mana back per second", c.dragonManaRegenPerSec, 1, 100, "%.0f");
    }
}

void PageControls(Config& c) {
    g.sep("Mouse and keyboard");
    Pick("Fireball / breath", c.fireballButton, kMouseChoices, "Tap: fireball. Hold: breath.");
    Pick("Breath below / ground attacks", c.breathButton, kMouseChoices,
         "In the air, hold: breath forward and down.\nOn the ground, click: bite. Hold: claws, with A or D: wing, with S: tail.");
    Pick("Target lock", c.targetLockMouse, kMouseChoices);
    Pick("Target lock (second key)", c.targetLockKey, kKeyChoices);
    Pick("Look around (hold)", c.freeLookMouse, kMouseChoices, "Look around without steering. A short click is still target lock.");
    Pick("Look around (second key)", c.freeLookKey, kKeyChoices);
    Pick("Find enemies", c.enemyMarkerKey, kKeyChoices);
    Pick("Switch to the base game's dragon controls", c.toggleKey, kKeyChoices);

    g.sep("Controller");
    Pick("Fireball / breath##gp", c.gpPrimaryButton, kGamepadChoices, "Tap: fireball. Hold: breath.");
    Pick("Breath below / ground attacks##gp", c.gpSecondaryButton, kGamepadChoices,
         "In the air, hold: breath forward and down.\nOn the ground, tap: bite. Hold: claws, stick to a side: wing, stick down: tail.");
    Pick("Target lock##gp", c.gpTargetLockButton, kGamepadChoices);
    Pick("Look around (hold)##gp", c.gpFreeLookButton, kGamepadChoices);
    Pick("Find enemies##gp", c.gpEnemyMarkerButton, kEnemyGamepadChoices);
    Pick("Land##gp", c.gpLandButton, kGamepadChoices, "None uses your Activate button");
    Pick("Switch to the base game's dragon controls##gp", c.gpToggleButton, kGamepadChoices);
    Check("Rumble", c.enableRumble);
    if (c.enableRumble) Slide("Rumble strength", c.attackRumble, 0, 1, "%.2f");

    g.sep("Finding enemies");
    Pick("What the button does", c.enemyMarkerMode, kEnemyModeChoices, "Dragon Radar: the dragon roars and nearby enemies are marked for a few seconds");
    Slide("Range", c.enemyMarkerRange, 1000, 25000, "%.0f");
}

void PageCamera(Config& c) {
    g.sep("First person");
    Check("First person on the dragon", c.firstPerson, "Your Toggle POV key, or zoom all the way in");
    if (c.firstPerson) {
        Slide("Forward / back", c.fpEyeForward, -80, 100, "%.1f");
        Slide("Up / down", c.fpEyeUp, -80, 100, "%.1f");
        Slide("Right / left", c.fpEyeRight, -80, 80, "%.1f");
        if (g.button("Reset position##fp_off", {0, 0})) {
            c.fpEyeForward = 6.0f;
            c.fpEyeUp = 0.0f;
            c.fpEyeRight = 0.0f;
        }
        Check("Limit how far you can look to the side", c.fpLimitLook);
        if (c.fpLimitLook) {
            Slide("Farthest to each side (degrees)", c.fpLookMaxDeg, 30, 180, "%.0f");
            Check("Dragon stops turning at the limit", c.fpLookStopsTurn, "Off: it keeps turning toward where you look");
        }
    }

    g.sep("Camera shake");
    Check("Shake when attacking", c.enableCameraShake);
    if (c.enableCameraShake) Slide("Attack shake strength", c.attackShake, 0, 2, "%.2f");
    Check("Shake when you hit something", c.hitCamShake);
    if (c.hitCamShake) Slide("Hit shake strength", c.hitShakeDeg, 0, 3, "%.2f");
    Check("Camera jumps back on a kill", c.killCamPunch);
    if (c.killCamPunch) Slide("How far back", c.killPunchDist, 0, 80, "%.0f");
    Check("Short zoom out on a kill", c.killFovKick);
    if (c.killFovKick) Slide("Zoom strength (%)", c.killFovKickPct, 0, 8, "%.1f");

    g.sep("Rider");
    Slide("Seat up / down", c.seatUp, -150, 150, "%.0f");
    Slide("Seat forward / back", c.seatForward, -300, 300, "%.0f");
    Check("Hold armor and clothes physics still", c.freezePlayerSMP, "SMP armor and capes flap wildly at dragon speed");
    if (c.freezePlayerSMP) Check("Hold hair physics still too", c.freezeRiderHair);
    Check("Hold GPU SMP armor and hair still", c.gpuSmpHandOff, "Only with GPU SMP Physics NG");
    Check("Hold sheathed weapons still", c.gearCalm);
}

void PageScreen(Config& c) {
    g.sep("Crosshair");
    Check("Show the crosshair", c.showReticle);
    if (c.showReticle) {
        Slide("Crosshair size", c.reticleSize, 4, 60, "%.0f");
        Check("Flash on a hit", c.hitReticle);
        Check("Red claw mark on a kill", c.killReticle);
    }
    Check("Show the controls when taking off and landing", c.showHints);

    g.sep("Bars");
    Check("Dragon health bar", c.showDragonHealth);
    if (c.showDragonHealth) Check("Always show the health bar", c.healthBarAlwaysShow, "Off: only when the dragon's health changes");
    if (c.useDragonMana) Check("Always show the mana bar", c.manaBarAlwaysShow, "Off: only when it is not full");
    if (g.collapsing("Bar positions", 0)) {
        Slide("Health bar left / right (%)", c.healthBarX, 1, 95, "%.0f");
        Slide("Health bar up / down (%)", c.healthBarY, 10, 90, "%.0f");
        Slide("Mana bar left / right (%)", c.manaBarX, 5, 99, "%.0f");
        Slide("Mana bar up / down (%)", c.manaBarY, 10, 90, "%.0f");
        Slide("Bar size (%)", c.manaBarScale, 30, 200, "%.0f");
    }

    g.sep("Enemy markers");
    Check("Show enemy names", c.enemyMarkerShowNames);
    Slide("Marker visibility", c.enemyMarkerOpacity, 0.05f, 1, "%.2f");
    if (c.enemyMarkerMode == 2) {
        if (g.slider("Markers start to fade after (seconds)", &c.enemyRadarFadeStart, 0.5f, 30.0f, "%.1f", 0)) {
            if (c.enemyRadarFadeEnd < c.enemyRadarFadeStart + 0.2f) c.enemyRadarFadeEnd = c.enemyRadarFadeStart + 0.2f;
        }
        if (g.slider("Markers are gone after (seconds)", &c.enemyRadarFadeEnd, 1.0f, 60.0f, "%.1f", 0)) {
            if (c.enemyRadarFadeEnd < c.enemyRadarFadeStart + 0.2f) c.enemyRadarFadeStart = std::max(0.5f, c.enemyRadarFadeEnd - 0.2f);
        }
        Slide("Shockwave size (0 = off)", c.radarFxScale, 0, 10, "%.2f");
        Slide("Red screen strength (0 = off)", c.radarOverlayOpacity, 0, 1, "%.2f");
        if (g.slider("Red screen fade in (seconds)", &c.radarOverlayRiseSec, 0.02f, 2.0f, "%.2f", 0)) {
            if (c.radarOverlayDurationSec < c.radarOverlayRiseSec + 0.05f) c.radarOverlayDurationSec = c.radarOverlayRiseSec + 0.05f;
        }
        if (g.slider("Red screen length (seconds)", &c.radarOverlayDurationSec, 0.2f, 5.0f, "%.2f", 0)) {
            if (c.radarOverlayDurationSec < c.radarOverlayRiseSec + 0.05f) c.radarOverlayRiseSec = std::max(0.02f, c.radarOverlayDurationSec - 0.05f);
        }
    }
}

void PageEffects(Config& c) {
    g.sep("Trees");
    Check("Trees bend when you fly over them", c.treeShake, "Only trees close to you, not the distant ones");
    if (c.treeShake) {
        Slide("Wind strength", c.treeShakeStrength, 0, 5, "%.2f");
        Slide("Farthest a tree bends (degrees)", c.treeShakeMaxDeg, 0.5f, 20, "%.1f");
        Slide("Shaking", c.treeShakeGust, 0, 2, "%.2f", "0 is a smooth bend");
        Check("Trees bend when the dragon hits them", c.treeShakeBody);
        if (c.treeShakeBody) {
            Slide("Hit strength", c.treeShakeBodyStrength, 0, 3, "%.2f");
            Slide("Farthest a tree bends when hit (degrees)", c.treeShakeBodyMaxDeg, 0.5f, 30, "%.1f");
        }
        Slide("Reach to the sides", c.treeShakeRadius, 100, 4000, "%.0f");
        Slide("Reach below the dragon", c.treeShakeMaxHeight, 300, 6000, "%.0f");
    }

    g.sep("Water");
    Slide("Wake size", c.wakeDecalScale, 0.3f, 10, "%.1f");
    Slide("Wake stays for (seconds)", c.wakeLife, 0.5f, 8, "%.1f");
    Slide("Inner lines", c.wakeRingAlpha, 0, 1, "%.2f");
    Slide("Outer lines", c.wakeOuterAlpha, 0, 1, "%.2f");
    Slide("Foam", c.wakeFoamAlpha, 0, 1, "%.2f");
    Check("Hide the base game's bright water lines", c.noDragonWading);

    g.sep("Breath and fireballs");
    Slide("Fireball trail length", c.fireballTrailLife, 0.05f, 1, "%.2f", "1 is the base game's");
    Slide("Breath fades out over (seconds)", c.breathFadeTime, 0, 1, "%.2f");
    Check("Open mouth for breath", c.breathOpenJaw);
    if (c.breathOpenJaw) Slide("How wide (degrees)", c.breathJawDeg, 0, 45, "%.0f");
    Check("Open mouth for fireballs", c.fireballOpenJaw);
    if (g.collapsing("Breath fixes", 0)) {
        Text("Leave these on unless the breath looks wrong.");
        Check("Breath starts at the mouth in the air", c.breathFollowMouth);
        Check("No flames out of the back of the head", c.breathFixStray);
        Check("Hide flames the dragon flies into", c.breathHideBehindMouth);
        Check("No smoke around the head", c.breathNoHeadSmoke, "The big bright cloud from Embers XD");
        Slide("Where in the mouth it starts", c.breathMouthDrop, 0, 1, "%.2f", "0 is the upper lip, 1 the lower jaw");
    }

    g.sep("Effects from other mods");
    Check("Hide cold breath on your dragon", c.hideColdBreath, "Wet and Cold");
    Check("No dust when taking off and landing", c.hideDragonPuffs, "Better and Realistic Dragon Melee and others");
    Check("No explosions on wing and tail attacks", c.noMeleeExplosions, "Better and Realistic Dragon Melee and others");
}

void PageSounds(Config& c) {
    const auto vol = [](const char* label, float& v, const char* id, Flight::TestSound which, const char* help = nullptr) {
        g.slider(label, &v, 0.0f, 4.0f, "%.2f", 0);
        HelpTooltip(help);
        g.sameLine(0, -1);
        if (g.button(id, {0, 0})) Flight::Get().RequestTestSound(which);
    };
    g.sep("Attacks");
    vol("Breath", c.breathSoundVolume, "Test##breath", Flight::TestSound::kBreath);
    vol("Fireball", c.fireballSoundVolume, "Test##fireball", Flight::TestSound::kFireball);
    vol("Out of mana", c.outOfManaVolume, "Test##outofmana", Flight::TestSound::kOutOfMana);
    Check("Breath sound lasts the whole breath", c.breathSoundLoop);

    g.sep("Your dragon");
    vol("Wings and steps", c.dragonMoveVolume, "Test##dragonmove", Flight::TestSound::kDragonMove);
    vol("Dragon is hurt", c.dragonHurtVolume, "Test##dragonhurt", Flight::TestSound::kDragonHurt);
    g.slider("Dragon breathing", &c.dragonBreatheVolume, 0.0f, 1.0f, "%.2f", 0);
    g.sameLine(0, -1);
    if (g.button("Test##dragonbreathe", {0, 0})) Flight::Get().RequestTestSound(Flight::TestSound::kDragonBreathe);
    Slide("Least time between roars (seconds, 0 = no limit)", c.roarMinSeconds, 0, 120, "%.0f");

    g.sep("Finding enemies");
    vol("Roar", c.radarRoarVolume, "Test##radarroar", Flight::TestSound::kRadarRoar);
    g.slider("Pulse", &c.radarPulseVolume, 0.0f, 4.0f, "%.2f", 0);
    g.sameLine(0, -1);
    if (g.button("Test##radarpulse", {0, 0})) sound::PlayRadarPulse(c.radarPulseVolume);

    g.sep("Hits and kills");
    Check("Hear the cries of what you hit from the air", c.deathVoiceNear);
    vol("Hurt cries", c.hurtVoiceVolume, "Test##hurt", Flight::TestSound::kHurtCry);
    vol("Death cries", c.deathVoiceVolume, "Test##death", Flight::TestSound::kDeathCry);
    Slide("How far away the cries sound", c.victimSoundDistance, 0, 2000, "%.0f");
    Check("Kill sound", c.killSound);
    if (c.killSound) {
        static constexpr BindingChoice kSoundChoices[] = {{0, "Punch"}, {1, "Axe"}, {2, "Both"}};
        if (DrawBindingCombo("Which kill sound", c.killSoundChoice, kSoundChoices, static_cast<int>(std::size(kSoundChoices)), nullptr)) sound::Preload(c.killSoundChoice);
        g.slider("Kill sound volume", &c.killSoundVolume, 0.0f, 1.0f, "%.3f", 0);
        g.sameLine(0, -1);
        if (g.button("Test##killvol", {0, 0})) sound::PlayKill(c.killSoundChoice, c.killSoundVolume);
    }

    g.sep("Knocking people down");
    vol("Impact", c.knockImpactVolume, "Test##knockimpact", Flight::TestSound::kKnockImpact);
    vol("Their cry", c.knockHurtVolume, "Test##knockhurt", Flight::TestSound::kKnockHurt);

    g.sep("Rider in thin air");
    vol("Out of breath", c.playerVoiceVolume, "Test##riderbreath", Flight::TestSound::kRiderBreath);
    vol("Hurt", c.playerHurtVolume, "Test##riderhurt", Flight::TestSound::kRiderHurt);
}

void PageAll(Config& c) {
    Text("Every setting, named as in DragonFlight.ini. Hover over one to see what it does.");
    SlideInt("Loading time per frame while flying (ms, 0 = base game)", c.loaderBudgetMs, 0, 30,
             "Higher: the land ahead loads sooner, but frames that load get heavier");
    auto* base = reinterpret_cast<std::byte*>(&c);
    std::vector<std::string_view> done;
    for (const auto& p : Params()) {
        const std::string_view section(p.section);
        if (std::find(done.begin(), done.end(), section) != done.end()) continue;
        done.push_back(section);
        if (g.collapsing(p.section, 0)) DrawSectionParams(p.section, base);
    }
}

void DrawPanel() {
    auto& f = Flight::Get();
    Text(f.StatusText());

    if (g.button("Save", {0, 0})) g_panelStatus = SaveConfig() ? "Saved." : "Could not write DragonFlight.ini.";
    HelpTooltip("Keeps your changes for the next time you play");
    g.sameLine(0, -1);
    if (g.button("Undo changes", {0, 0})) {
        LoadConfig();
        g_panelStatus = "Back to the last saved settings.";
    }
    g.sameLine(0, -1);
    if (g.button("Reset everything", {0, 0})) {
        std::lock_guard l(CfgMutex());
        Cfg() = Config{};
        g_panelStatus = "Everything is back to default. Click Save to keep it, Undo changes to go back.";
    }
    g.sameLine(0, -1);
    const bool enabled = f.ControlEnabled();
    if (g.button(enabled ? "Use the base game's dragon controls" : "Use this mod's dragon controls", {0, 0})) f.ToggleControl();
    if (!g_panelStatus.empty()) Text(g_panelStatus);

    std::lock_guard l(CfgMutex());
    Config& c = Cfg();

    const bool tabs = g.beginTabBar && g.endTabBar && g.beginTabItem && g.endTabItem && g.beginTabBar("DFSettingsTabs", 0);
    const auto page = [&](const char* name, auto&& draw) {
        if (tabs) {
            if (g.beginTabItem(name, nullptr, 0)) {
                draw();
                g.endTabItem();
            }
        } else if (g.collapsing(name, 0)) {
            draw();
        }
    };
    page("Flying", [&] { PageFlying(c); });
    page("Combat", [&] { PageCombat(c); });
    page("Controls", [&] { PageControls(c); });
    page("Camera and rider", [&] { PageCamera(c); });
    page("Screen", [&] { PageScreen(c); });
    page("Effects", [&] { PageEffects(c); });
    page("Sounds", [&] { PageSounds(c); });
    page("All settings", [&] { PageAll(c); });
    page("Test", [&] { DrawTestTools(); });
    if (tabs) g.endTabBar();
}

template <class T>
bool Resolve(HMODULE m, const char* name, T& out, bool required = true) {
    out = reinterpret_cast<T>(::GetProcAddress(m, name));
    if (!out && required) spdlog::warn("SKSE Menu Framework: missing export {}", name);
    return out != nullptr;
}

}

void Install() {
    HMODULE m = ::GetModuleHandleW(L"SKSEMenuFramework.dll");
    if (!m) {
        spdlog::warn("SKSE Menu Framework not loaded - no reticle, no settings menu (flight still works)");
        return;
    }
    FnRegisterHud reg = nullptr;
    FnAddSectionItem addSection = nullptr;
    bool ok = Resolve(m, "RegisterHudElement", reg) && Resolve(m, "AddSectionItem", addSection) &&
              Resolve(m, "igGetForegroundDrawList_Nil", g.fg) && Resolve(m, "igGetIO", g.io) &&
              Resolve(m, "ImDrawList_AddCircle", g.circle) && Resolve(m, "ImDrawList_AddCircleFilled", g.disc) &&
              Resolve(m, "ImDrawList_AddLine", g.line) && Resolve(m, "ImDrawList_AddText_Vec2", g.addText) &&
              Resolve(m, "igSliderFloat", g.slider) && Resolve(m, "igCheckbox", g.checkbox) &&
              Resolve(m, "igButton", g.button) && Resolve(m, "igTextUnformatted", g.text) &&
              Resolve(m, "igSeparatorText", g.sep) && Resolve(m, "igCollapsingHeader_TreeNodeFlags", g.collapsing) &&
              Resolve(m, "igSameLine", g.sameLine);
    if (!ok) return;

    Resolve(m, "ImDrawList_AddRect", g.rect, false);
    Resolve(m, "ImDrawList_AddRectFilled", g.rectFilled, false);
    Resolve(m, "ImDrawList_AddText_FontPtr", g.addTextFont, false);
    Resolve(m, "igGetFont", g.getFont, false);
    Resolve(m, "igGetFontSize", g.getFontSize, false);
    Resolve(m, "igBeginTabBar", g.beginTabBar, false);
    Resolve(m, "igEndTabBar", g.endTabBar, false);
    Resolve(m, "igBeginTabItem", g.beginTabItem, false);
    Resolve(m, "igEndTabItem", g.endTabItem, false);
    Resolve(m, "igCombo_Str_arr", g.combo, false);
    Resolve(m, "igIsItemHovered", g.hovered, false);
    Resolve(m, "igBeginTooltip", g.beginTooltip, false);
    Resolve(m, "igEndTooltip", g.endTooltip, false);

    reg(&DrawHud);
    addSection("Dragon Riding Overhaul/Settings", &DrawPanel);
    spdlog::info("Reticle, target lock HUD, and tabbed Settings menu registered with SKSE Menu Framework");
}

}
