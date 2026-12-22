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

void DrawPanel() {
    auto& f = Flight::Get();
    Text(f.StatusText());

    const bool enabled = f.ControlEnabled();
    if (g.button(enabled ? "Control Mode: Responsive (Click for Vanilla Auto)" : "Control Mode: Vanilla Automated (Click for Responsive)", {0, 0})) {
        f.ToggleControl();
    }
    g.sameLine(0, -1);
    if (g.button("Save to INI", {0, 0})) g_panelStatus = SaveConfig() ? "Saved to DragonFlight.ini." : "Save failed.";
    g.sameLine(0, -1);
    if (g.button("Reload INI", {0, 0})) {
        LoadConfig();
        g_panelStatus = "Reloaded from INI.";
    }
    g.sameLine(0, -1);
    if (g.button("Defaults", {0, 0})) {
        std::lock_guard l(CfgMutex());
        Cfg() = Config{};
        g_panelStatus = "Defaults restored (click Save to INI to keep).";
    }
    if (!g_panelStatus.empty()) Text(g_panelStatus);

    std::lock_guard l(CfgMutex());
    Config& c = Cfg();
    auto* base = reinterpret_cast<std::byte*>(&c);

    const bool hasTabs = g.beginTabBar && g.endTabBar && g.beginTabItem && g.endTabItem;
    if (hasTabs && g.beginTabBar("DFSettingsTabs", 0)) {
        if (g.beginTabItem("Settings", nullptr, 0)) {
            g.sep("Controls & Target Lock");
            DrawBindingCombo("Target Lock (Mouse)", c.targetLockMouse, kMouseChoices, static_cast<int>(std::size(kMouseChoices)),
                             "Mouse button to toggle Target Lock (default Middle Click)");
            DrawBindingCombo("Target Lock (Controller)", c.gpTargetLockButton, kGamepadChoices, static_cast<int>(std::size(kGamepadChoices)),
                             "Gamepad button to toggle Target Lock (default R3)");
            DrawBindingCombo("Nearby Enemy Marker Mode", c.enemyMarkerMode, kEnemyModeChoices, static_cast<int>(std::size(kEnemyModeChoices)),
                             "Dragon Radar: click Alt / Sprint button to perform a dragon roar (unable to attack during the roar) that reveals nearby enemies, fading out afterwards. Or choose Toggle on Click or Hold");
            g.slider("Nearby Enemy Marker Range (units)", &c.enemyMarkerRange, 1000.0f, 25000.0f, "%.0f", 0);
            HelpTooltip("Maximum distance within which nearby hostile targets are highlighted with a small mustard triangle");
            DrawBindingCombo("Nearby Enemies / Radar Key (Keyboard)", c.enemyMarkerKey, kKeyChoices, static_cast<int>(std::size(kKeyChoices)),
                             "Key for Dragon Radar / Toggle (click) or Hold (default Alt; holding Alt still boosts/sprints normally)");
            DrawBindingCombo("Nearby Enemies / Radar Button (Controller)", c.gpEnemyMarkerButton, kEnemyGamepadChoices, static_cast<int>(std::size(kEnemyGamepadChoices)),
                             "Controller button for Dragon Radar / Toggle (click) or Hold (default: your Sprint button, equivalent to Alt)");
            DrawBindingCombo("Vanilla Auto-Flight Toggle (Keyboard)", c.toggleKey, kKeyChoices, static_cast<int>(std::size(kKeyChoices)),
                             "Keyboard key to switch between Responsive Flight and Vanilla Automated dragon riding");
            DrawBindingCombo("Vanilla Auto-Flight Toggle (Controller)", c.gpToggleButton, kGamepadChoices, static_cast<int>(std::size(kGamepadChoices)),
                             "Gamepad button to switch between Responsive Flight and Vanilla Automated dragon riding");

            g.sep("Controller Rumble");
            g.checkbox("Enable Controller Rumble", &c.enableRumble);
            HelpTooltip("Toggle gamepad rumble on dragon attacks");
            if (c.enableRumble) {
                g.slider("Controller Rumble Strength", &c.attackRumble, 0.0f, 1.0f, "%.2f", 0);
            }

            g.sep("Dragon");
            g.slider("Seconds Between Roars (0 = no limit)", &c.roarMinSeconds, 0.0f, 120.0f, "%.0f", 0);
            HelpTooltip("The dragon's own AI roars while flying; at most one roar every this many seconds");
            g.slider("Breath Cone in the Air (deg, 180 = off)", &c.flightBreathConeDeg, 10.0f, 180.0f, "%.0f", 0);
            HelpTooltip("In the air the breath leaves within this angle of where the dragon's snout points");
            g.slider("Breath Cone on the Ground (deg)", &c.landedBreathConeDeg, 5.0f, 180.0f, "%.0f", 0);
            HelpTooltip("On the ground the breath leaves within this angle of where the head points; the dragon turns toward your aim");
            {
                float ms = static_cast<float>(c.loaderBudgetMs);
                if (g.slider("Loading Time per Frame While Flying (ms, 0 = game default)", &ms, 0.0f, 30.0f, "%.0f", 0)) c.loaderBudgetMs = static_cast<int>(std::lround(ms));
                HelpTooltip("More time per frame for the game to finish loading the area ahead: less pops in close by, but frames that load get heavier. The log's Perf line shows how late new areas arrive");
            }
            g.checkbox("Turn Back at the Border of Skyrim", &c.worldBorderTurn);
            HelpTooltip("At the game's own border (where you cannot walk on) the dragon turns back by itself. Off: you can fly on past it into the scenery, until the far edge of the map's terrain");
            if (c.worldBorderTurn) {
                g.slider("How Far Past the Border Before Turning", &c.worldBorderBeyond, 0.0f, 40000.0f, "%.0f", 0);
                HelpTooltip("Units past the border line before the dragon turns back (4096 = one cell). The turn itself carries it a little further");
            }
            g.checkbox("No Fast Travel While Riding", &c.noFastTravelRiding);
            HelpTooltip("Fast travel from the map is refused while you ride a dragon (it can break the game)");
            g.checkbox("Game's Own Dragon Controls in Apocrypha", &c.vanillaInApocrypha);
            HelpTooltip("In Apocrypha the plugin steps back and the dragon is ridden the game's way, so the fight against Miraak works as designed. Only in Apocrypha; the toggle key still switches");

            g.sep("First Person");
            g.slider("Camera Offset Forward / Back", &c.fpEyeForward, -80.0f, 100.0f, "%.1f", 0);
            HelpTooltip("Moves the first-person camera forward (+) or backward (-) relative to the rider's eyes (default 6.0)");
            g.slider("Camera Offset Up / Down", &c.fpEyeUp, -80.0f, 100.0f, "%.1f", 0);
            HelpTooltip("Moves the first-person camera up (+) or down (-) relative to the rider's eyes (default 0.0)");
            g.slider("Camera Offset Right / Left", &c.fpEyeRight, -80.0f, 80.0f, "%.1f", 0);
            g.sameLine(0, -1);
            if (g.button("Reset Offsets##fp_off", {0, 0})) {
                c.fpEyeForward = 6.0f;
                c.fpEyeUp = 0.0f;
                c.fpEyeRight = 0.0f;
            }
            HelpTooltip("Moves the first-person camera right (+) or left (-) relative to the rider's eyes (default 0.0)");
            g.checkbox("Limit Head Turn in First Person", &c.fpLimitLook);
            HelpTooltip("The view turns at most this far to either side of the dragon's heading (90 = a 180 degree field)");
            if (c.fpLimitLook) g.slider("Max Head Turn (deg each side)", &c.fpLookMaxDeg, 30.0f, 180.0f, "%.0f", 0);
            if (c.fpLimitLook) {
                g.checkbox("Dragon Stops Turning at the Limit", &c.fpLookStopsTurn);
                HelpTooltip("The mouse steers the dragon toward your view; on, it follows less past half the limit and not at all at the limit, so your view stays inside it. Off: it keeps turning toward your view (the world keeps turning)");
            }

            g.sep("Dragon Mana (Optional)");
            g.checkbox("Use Dragon Mana for Breath & Fireball Attacks", &c.useDragonMana);
            HelpTooltip("Optional: dragon breath and fireballs consume Dragon Mana shown as a vertical SkyUI Magicka bar on the right side");
            if (c.useDragonMana) {
                g.slider("Breath Mana Drain / sec", &c.breathManaPerSec, 0.0f, 60.0f, "%.1f", 0);
                g.slider("Fireball Mana Cost", &c.fireballManaCost, 0.0f, 60.0f, "%.1f", 0);
                g.slider("Dragon Sonar Mana Cost", &c.radarManaCost, 0.0f, 60.0f, "%.1f", 0);
                HelpTooltip("Dragon Mana spent each time you trigger the Dragon Sonar move (default 10.0)");
                g.slider("Mana Regen / sec", &c.dragonManaRegenPerSec, 1.0f, 100.0f, "%.1f", 0);
                g.slider("Out of Mana Hurt Sound Volume", &c.outOfManaVolume, 0.0f, 4.0f, "%.2f", 0);
                g.sameLine(0, -1);
                if (g.button("Test##oom_main", {0, 0})) Flight::Get().RequestTestSound(Flight::TestSound::kOutOfMana);
                HelpTooltip("Plays a dragon hurt sound when you run out of Dragon Mana (0 = off; anti-spam cooldown prevents rapid repeats)");
            }
            g.endTabItem();
        }

        if (g.beginTabItem("Visual", nullptr, 0)) {
            g.sep("HUD & Bars");
            g.checkbox("Show Aiming Reticle", &c.showReticle);
            if (c.showReticle) {
                g.slider("Reticle Size", &c.reticleSize, 4.0f, 60.0f, "%.0f", 0);
            }
            g.checkbox("Show Control Hints on Takeoff / Landing", &c.showHints);
            g.checkbox("Show Dragon Health Bar (left side)", &c.showDragonHealth);
            HelpTooltip("The ridden dragon's health as a vertical bar on the left side of the screen");
            if (c.showDragonHealth) {
                g.checkbox("Always Show Health Bar While Riding", &c.healthBarAlwaysShow);
                HelpTooltip("Off: the bar shows when the dragon takes damage (or heals) and hides itself after a few seconds");
            }
            if (c.useDragonMana) {
                g.checkbox("Always Show Mana Bar While Riding", &c.manaBarAlwaysShow);
                HelpTooltip("Show the vertical Dragon Mana bar on the right side even when full (100%)");
            }

            g.sep("Enemy Markers & Dragon Sonar Visuals");
            g.checkbox("Show Enemy Names on Markers", &c.enemyMarkerShowNames);
            HelpTooltip("Show the name of each identified enemy under its mustard triangle in slightly smaller text than Target Lock");
            g.slider("Enemy Marker Opacity", &c.enemyMarkerOpacity, 0.05f, 1.0f, "%.2f", 0);
            HelpTooltip("Maximum opacity of the mustard enemy triangles and their name labels");
            if (c.enemyMarkerMode == 2) {
                if (g.slider("Radar Fade Starts After (s)", &c.enemyRadarFadeStart, 0.5f, 30.0f, "%.1f", 0)) {
                    if (c.enemyRadarFadeEnd < c.enemyRadarFadeStart + 0.2f) c.enemyRadarFadeEnd = c.enemyRadarFadeStart + 0.2f;
                }
                HelpTooltip("Seconds after the Dragon Sonar wave reaches a target before its icon starts fading out (default 5.0 s)");
                if (g.slider("Radar Gone After (s)", &c.enemyRadarFadeEnd, 1.0f, 60.0f, "%.1f", 0)) {
                    if (c.enemyRadarFadeEnd < c.enemyRadarFadeStart + 0.2f) c.enemyRadarFadeStart = std::max(0.5f, c.enemyRadarFadeEnd - 0.2f);
                }
                HelpTooltip("Seconds after the Dragon Sonar wave reaches a target when its icon has completely disappeared (default 9.0 s)");
                g.slider("Sonar Clear Skies FX Size (0 = off)", &c.radarFxScale, 0.0f, 10.0f, "%.2f", 0);
                HelpTooltip("Size of the Clear Skies shout visual shockwave played on the dragon during Dragon Sonar (no weather change, no shout sound)");
                g.slider("Sonar Red Overlay Peak Opacity", &c.radarOverlayOpacity, 0.0f, 1.0f, "%.2f", 0);
                HelpTooltip("Peak opacity of the red screen pulse when Dragon Sonar triggers (0.50 = 50%, 0 = off)");
                if (g.slider("Sonar Red Overlay Rise Time (s)", &c.radarOverlayRiseSec, 0.02f, 2.0f, "%.2f", 0)) {
                    if (c.radarOverlayDurationSec < c.radarOverlayRiseSec + 0.05f) c.radarOverlayDurationSec = c.radarOverlayRiseSec + 0.05f;
                }
                HelpTooltip("Seconds for the red screen overlay to ramp from 0 to peak opacity (default 0.30 s)");
                if (g.slider("Sonar Red Overlay Total Duration (s)", &c.radarOverlayDurationSec, 0.2f, 5.0f, "%.2f", 0)) {
                    if (c.radarOverlayDurationSec < c.radarOverlayRiseSec + 0.05f) c.radarOverlayRiseSec = std::max(0.02f, c.radarOverlayDurationSec - 0.05f);
                }
                HelpTooltip("Total duration of the red screen overlay including its exponential decay back to 0 (default 1.50 s)");
            }

            g.sep("Camera & Hit / Kill Visual Feedback");
            g.checkbox("Enable Camera Shake", &c.enableCameraShake);
            HelpTooltip("Toggle attack camera shake on/off (compatible with SmoothCam and camera mods)");
            if (c.enableCameraShake) {
                g.slider("Camera Shake Strength (deg)", &c.attackShake, 0.0f, 2.0f, "%.2f", 0);
            }
            g.checkbox("Reticle Flash on Hit", &c.hitReticle);
            HelpTooltip("Hit: the circle flashes muted orange, grows to 1.2x for 0.1 s and pops four small white diagonal ticks");
            g.checkbox("Reticle Claw X on Kill", &c.killReticle);
            HelpTooltip("Kill: the circle breaks into a crimson claw-slash X (1.5x down to 1.0x, tiny shake) and fades back into the circle over 0.3 s");
            g.checkbox("Camera Kick on Hit", &c.hitCamShake);
            HelpTooltip("Hit: a 0.08 s roll kick with a micro jitter - just enough to feel it, aim stays put");
            if (c.hitCamShake) g.slider("Hit Kick Roll (deg)", &c.hitShakeDeg, 0.0f, 3.0f, "%.2f", 0);
            g.checkbox("Camera Punch on Kill", &c.killCamPunch);
            HelpTooltip("Kill: the camera is pushed back away from the target for 0.15 s and snaps back");
            if (c.killCamPunch) g.slider("Kill Punch Distance", &c.killPunchDist, 0.0f, 80.0f, "%.0f", 0);
            g.checkbox("FOV Kick on Kill", &c.killFovKick);
            HelpTooltip("Kill: the view zooms out slightly, then eases back in");
            if (c.killFovKick) g.slider("Kill FOV Kick (%)", &c.killFovKickPct, 0.0f, 8.0f, "%.1f", 0);

            g.sep("Breath, Fireball & Dragon VFX");
            g.checkbox("Jaw Opens While Breathing", &c.breathOpenJaw);
            if (c.breathOpenJaw) g.slider("Jaw Opening (deg)", &c.breathJawDeg, 0.0f, 45.0f, "%.0f", 0);
            g.checkbox("Dragon Opens Its Jaw for Fireballs", &c.fireballOpenJaw);
            HelpTooltip("The dragon opens its mouth for a moment when it shoots a fireball");
            g.slider("Fireball Trail Length (1 = the game's)", &c.fireballTrailLife, 0.05f, 1.0f, "%.2f", 0);
            HelpTooltip("How long the trail behind your dragon's fireballs lasts; lower values make it fade sooner");
            g.checkbox("Breath Starts at the Mouth in Flight", &c.breathFollowMouth);
            HelpTooltip("Every frame the plugin measures where the dragon's mouth is drawn and starts the breath there, so at high speed it does not come out behind the head");
            g.checkbox("No Breath Bursting Out of the Back of the Head", &c.breathFixStray);
            HelpTooltip("Some frames the game launches part of the breath its own way, backward and down from under the head; those flames are turned onto the stream before they are drawn");
            g.slider("Breath Start in the Mouth (0 = upper lip, 1 = lower jaw)", &c.breathMouthDrop, 0.0f, 1.0f, "%.2f", 0);
            HelpTooltip("Where in the open mouth the breath and the fireballs leave from: 0 = the upper lip, 0.5 = the middle of the opening, 1 = the lower jaw");
            g.checkbox("No Breath Smoke Around the Head", &c.breathNoHeadSmoke);
            HelpTooltip("The fire breath's own smoke (a big bright cloud from Embers XD) starts round the dragon's head and rises above it; this hides it on your dragon's breath");
            g.checkbox("Hide Breath the Dragon Flies Into", &c.breathHideBehindMouth);
            HelpTooltip("The breath's flames slow down while the dragon keeps flying: it overtakes them and they showed round and behind its head. Those are not drawn, so the stream always starts at the mouth");
            g.slider("Breath Fade-Out When Released (s)", &c.breathFadeTime, 0.0f, 1.0f, "%.2f", 0);
            HelpTooltip("The stream thins out over this long when you let go, and its last flames fly on (0 = it stops at once)");
            g.checkbox("Hide Cold-Breath Puffs on Your Dragon", &c.hideColdBreath);
            g.checkbox("No Take-off / Landing Puffs From Other Mods", &c.hideDragonPuffs);
            HelpTooltip("e.g. Better and Realistic Dragon Melee places a dust explosion when the dragon takes off, lands or passes by. Off for your dragon only");
            g.checkbox("No Wing / Tail Explosions From Other Mods", &c.noMeleeExplosions);
            HelpTooltip("e.g. Better and Realistic Dragon Melee places knock-down explosions on the dragon's wing and tail attacks. Off for your dragon only");

            g.sep("Water Wake");
            g.checkbox("No Wading Wave Behind Your Dragon", &c.noDragonWading);
            HelpTooltip("The game draws a wading wave (two very bright lines) behind a dragon low over water; off for your dragon");
            g.slider("Water Wake Size", &c.wakeDecalScale, 0.3f, 10.0f, "%.2f", 0);
            g.slider("Water Wake Duration (s)", &c.wakeLife, 0.5f, 8.0f, "%.1f", 0);
            g.slider("Water Wake Strength (inner lines)", &c.wakeRingAlpha, 0.0f, 1.0f, "%.2f", 0);
            g.slider("Water Wake Strength (outer lines)", &c.wakeOuterAlpha, 0.0f, 1.0f, "%.2f", 0);
            g.slider("Water Wake Strength (centre foam)", &c.wakeFoamAlpha, 0.0f, 1.0f, "%.2f", 0);

            g.sep("Trees in the Downwash");
            g.checkbox("Trees Bend When You Fly Over Them", &c.treeShake);
            HelpTooltip("Trees close under the dragon lean away from it and sway back (nearby trees only; distant LOD trees cannot move)");
            if (c.treeShake) {
                g.slider("Tree Push Strength", &c.treeShakeStrength, 0.0f, 5.0f, "%.2f", 0);
                g.slider("Tree Max Lean (deg)", &c.treeShakeMaxDeg, 0.5f, 20.0f, "%.1f", 0);
                g.slider("Tree Buffeting (fast shaking)", &c.treeShakeGust, 0.0f, 2.0f, "%.2f", 0);
                g.checkbox("Trees Bend When the Body Hits Them", &c.treeShakeBody);
                if (c.treeShakeBody) {
                    g.slider("Body Hit Strength", &c.treeShakeBodyStrength, 0.0f, 3.0f, "%.2f", 0);
                    g.slider("Body Hit Max Lean (deg)", &c.treeShakeBodyMaxDeg, 0.5f, 30.0f, "%.1f", 0);
                }
                HelpTooltip("The downwash pulses: trees are shoved and shake rather than lean smoothly (0 = a smooth lean)");
                g.slider("Tree Reach (units, sideways)", &c.treeShakeRadius, 100.0f, 4000.0f, "%.0f", 0);
                g.slider("Tree Reach (units, height)", &c.treeShakeMaxHeight, 300.0f, 6000.0f, "%.0f", 0);
            }

            g.endTabItem();
        }

        if (g.beginTabItem("Sounds", nullptr, 0)) {
            g.sep("Sound Volumes");
            {
                const auto test = [&](const char* id, Flight::TestSound which) {
                    g.sameLine(0, -1);
                    if (g.button(id, {0, 0})) Flight::Get().RequestTestSound(which);
                };
                g.slider("Breath Attack Sound", &c.breathSoundVolume, 0.0f, 4.0f, "%.2f", 0);
                test("Test##breath", Flight::TestSound::kBreath);
                HelpTooltip("Above 1.00 the sound is played as several copies at once (up to four)");
                g.slider("Fireball Launch Sound", &c.fireballSoundVolume, 0.0f, 4.0f, "%.2f", 0);
                test("Test##fireball", Flight::TestSound::kFireball);
                g.slider("Death Cries of Victims", &c.deathVoiceVolume, 0.0f, 4.0f, "%.2f", 0);
                test("Test##death", Flight::TestSound::kDeathCry);
                HelpTooltip("Test: a wolf's death cry");
                g.slider("Hurt Cries of Victims", &c.hurtVoiceVolume, 0.0f, 4.0f, "%.2f", 0);
                test("Test##hurt", Flight::TestSound::kHurtCry);
                HelpTooltip("What you hit: its own hurt cry, or its race's injured sound (creatures) / a hurt line (people) at most every 1.5 s. Test: a wolf");
                g.slider("Knock-Down Impact", &c.knockImpactVolume, 0.0f, 4.0f, "%.2f", 0);
                test("Test##knockimpact", Flight::TestSound::kKnockImpact);
                HelpTooltip("When a low pass knocks someone down: a heavy impact (a giant's club on flesh) (0 = off)");
                g.slider("Knock-Down Hurt Cry", &c.knockHurtVolume, 0.0f, 4.0f, "%.2f", 0);
                test("Test##knockhurt", Flight::TestSound::kKnockHurt);
                HelpTooltip("When a low pass knocks someone down: their hurt cry, or their race's injured sound / a hurt line (0 = off). Test: a wolf");
                g.slider("Rider's Breathing (Thin Air)", &c.playerVoiceVolume, 0.0f, 4.0f, "%.2f", 0);
                test("Test##riderbreath", Flight::TestSound::kRiderBreath);
                HelpTooltip("Breathing while the air runs out (Conditional Expressions' sound, played by this mod)");
                g.slider("Rider's Hurt Cries (Thin Air)", &c.playerHurtVolume, 0.0f, 4.0f, "%.2f", 0);
                test("Test##riderhurt", Flight::TestSound::kRiderHurt);
                HelpTooltip("The rider's hurt sounds while thin air costs health");
                g.slider("Dragon Movement (Wings, Landing)", &c.dragonMoveVolume, 0.0f, 4.0f, "%.2f", 0);
                test("Test##dragonmove", Flight::TestSound::kDragonMove);
                HelpTooltip("Your dragon's wing beats, take-off, landing and steps. 1.00 = the game's own");
                g.slider("Dragon Taking Damage", &c.dragonHurtVolume, 0.0f, 4.0f, "%.2f", 0);
                test("Test##dragonhurt", Flight::TestSound::kDragonHurt);
                HelpTooltip("Your dragon's own sounds when it is hurt. 1.00 = the game's own");
                g.slider("Dragon Breathing", &c.dragonBreatheVolume, 0.0f, 1.0f, "%.2f", 0);
                test("Test##dragonbreathe", Flight::TestSound::kDragonBreathe);
                HelpTooltip("Your dragon's breathing while you ride it. 1.00 = the game's own; back to that when you get off");
                g.slider("Out of Dragon Mana (Hurt Sound)", &c.outOfManaVolume, 0.0f, 4.0f, "%.2f", 0);
                test("Test##outofmana", Flight::TestSound::kOutOfMana);
                HelpTooltip("Dragon hurt sound played when you run out of Dragon Mana (0 = off)");
                g.slider("Dragon Sonar Roar", &c.radarRoarVolume, 0.0f, 4.0f, "%.2f", 0);
                test("Test##radarroar", Flight::TestSound::kRadarRoar);
                HelpTooltip("Volume of the dragon roar when triggering Dragon Sonar (0 = off)");
                g.slider("Dragon Sonar Pulse (Shout Sound)", &c.radarPulseVolume, 0.0f, 4.0f, "%.2f", 0);
                g.sameLine(0, -1);
                if (g.button("Test##radarpulse", {0, 0})) sound::PlayRadarPulse(c.radarPulseVolume);
                HelpTooltip("Volume of voicepowers_shout03_0010f4f9_1 played on top of the roar during Dragon Sonar (0 = off)");
                g.slider("Kill Hit Sound", &c.killSoundVolume, 0.0f, 1.0f, "%.3f", 0);
                g.sameLine(0, -1);
                if (g.button("Test##killvol", {0, 0})) sound::PlayKill(c.killSoundChoice, c.killSoundVolume);
            }

            g.sep("Victims, Breath, Kill");
            g.slider("Victims' Cries: Distance (units, 0 = at the camera)", &c.victimSoundDistance, 0.0f, 2000.0f, "%.0f", 0);
            HelpTooltip("Death and hurt cries of what you hit are heard from the victim's direction, this far away (closer if the victim is closer): they sound distant instead of in your ear. Raise the volumes above if they get too quiet");
            g.checkbox("Kill Sound", &c.killSound);
            HelpTooltip("Kill: a flesh impact sound (vanilla files from Skyrim - Sounds.bsa)");
            if (c.killSound) {
                static constexpr BindingChoice kSoundChoices[] = {
                    {0, "Unarmed flesh impact (wpn_impact_unarmed_flesh_03)"},
                    {1, "Axe flesh impact (wpn_impact_axe_flesh_03)"},
                    {2, "Both at the same time (axe + unarmed)"},
                };
                if (DrawBindingCombo("Kill Sound File", c.killSoundChoice, kSoundChoices, static_cast<int>(std::size(kSoundChoices)),
                                     "Which sound plays on a kill"))
                    sound::Preload(c.killSoundChoice);
            }

            g.checkbox("Breath Sound Lasts the Whole Breath", &c.breathSoundLoop);
            HelpTooltip("The breath's loop sound keeps playing for as long as the breath is held (played by this mod; off = left to the game)");
            g.checkbox("Hear What You Hit and Kill From the Air", &c.deathVoiceNear);
            HelpTooltip("The hurt and death cries of what you hit are made audible from the dragon (their own cry, else a hurt / death line or their race's sound)");

            g.endTabItem();
        }

        if (g.beginTabItem("Advanced", nullptr, 0)) {
            if (g.collapsing("Advanced Button Bindings", 0)) {
                DrawBindingCombo("Primary Attack (Mouse) - Tap Fireball / Hold Breath", c.fireballButton, kMouseChoices, static_cast<int>(std::size(kMouseChoices)),
                                 "Tap for Fireball, Hold for continuous zero-gravity Aimed Breath (both flying and landed)");
                DrawBindingCombo("Secondary Attack (Mouse) - Down Breath / Landed Melee", c.breathButton, kMouseChoices, static_cast<int>(std::size(kMouseChoices)),
                                 "Flying: Hold for continuous Forward-Down Breath. Landed: click = bite, hold = melee (claws; with A/D held: wing; with S held: tail)");
                DrawBindingCombo("Target Lock (Keyboard)", c.targetLockKey, kKeyChoices, static_cast<int>(std::size(kKeyChoices)),
                                 "Optional keyboard key for Target Lock");
                DrawBindingCombo("Free-Look Hold (Mouse)", c.freeLookMouse, kMouseChoices, static_cast<int>(std::size(kMouseChoices)),
                                 "Hold to look around freely (especially in First Person) without turning or changing aim. Default Middle Click (tap still does Target Lock)");
                DrawBindingCombo("Free-Look Hold (Keyboard)", c.freeLookKey, kKeyChoices, static_cast<int>(std::size(kKeyChoices)),
                                 "Optional keyboard key held for Free-Look");
                DrawBindingCombo("Free-Look Hold (Controller)", c.gpFreeLookButton, kGamepadChoices, static_cast<int>(std::size(kGamepadChoices)),
                                 "Optional controller button held for Free-Look");
                DrawBindingCombo("Primary Attack (Controller)", c.gpPrimaryButton, kGamepadChoices, static_cast<int>(std::size(kGamepadChoices)),
                                 "Default RT: Tap for Fireball, Hold for continuous Aimed Breath");
                DrawBindingCombo("Secondary Attack (Controller)", c.gpSecondaryButton, kGamepadChoices, static_cast<int>(std::size(kGamepadChoices)),
                                 "Default LT: Flying forward-down breath / Landed: tap = bite, hold = melee (stick to a side: wing, down: tail)");
                DrawBindingCombo("Landing Button (Controller)", c.gpLandButton, kGamepadChoices, static_cast<int>(std::size(kGamepadChoices)),
                                 "None / Default uses Skyrim's Gameplay Activate button (usually A)");
            }
            const char* section = "";
            bool open = false;
            for (const auto& p : Params()) {
                if (std::string_view(section) != p.section) {
                    section = p.section;
                    open = g.collapsing(section, 0);
                }
                if (!open) continue;
                DrawParam(p, base);
            }
            g.endTabItem();
        }

        if (g.beginTabItem("Test", nullptr, 0)) {
            DrawTestTools();
            g.endTabItem();
        }

        g.endTabBar();
    } else {
        g.sep("Main Settings");
        g.checkbox("Enable Camera Shake", &c.enableCameraShake);
        g.checkbox("Enable Controller Rumble", &c.enableRumble);
        g.checkbox("Use Dragon Mana for Attacks", &c.useDragonMana);
        g.checkbox("Always Show Mana Bar", &c.manaBarAlwaysShow);
        g.checkbox("Show Aiming Reticle", &c.showReticle);
        g.checkbox("Show Control Hints", &c.showHints);
        g.checkbox("Reticle Flash on Hit", &c.hitReticle);
        g.checkbox("Reticle Claw X on Kill", &c.killReticle);
        g.checkbox("Camera Kick on Hit", &c.hitCamShake);
        g.checkbox("Camera Punch on Kill", &c.killCamPunch);
        g.checkbox("FOV Kick on Kill", &c.killFovKick);
        g.checkbox("Kill Sound", &c.killSound);
        g.checkbox("Limit Head Turn in First Person", &c.fpLimitLook);
        g.sep("Advanced Settings");
        const char* section = "";
        bool open = false;
        for (const auto& p : Params()) {
            if (std::string_view(section) != p.section) {
                section = p.section;
                open = g.collapsing(section, 0);
            }
            if (!open) continue;
            DrawParam(p, base);
        }
        if (g.collapsing("Test", 0)) DrawTestTools();
    }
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
