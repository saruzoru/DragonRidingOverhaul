// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "config.h"

#include <cstddef>
#include <fstream>
#include <sstream>

namespace df {
namespace {
Config g_cfg;
std::mutex g_cfgMutex;
std::filesystem::file_time_type g_cfgStamp{};
std::uint64_t g_cfgCheckTick = 0;

using K = ParamInfo::Kind;
#define F(name, sec, lo, hi, help) ParamInfo{ #name, sec, K::kFloat, offsetof(Config, name), lo, hi, help }
#define B(name, sec, help) ParamInfo{ #name, sec, K::kBool, offsetof(Config, name), 0, 1, help }
#define I(name, sec, lo, hi, help) ParamInfo{ #name, sec, K::kInt, offsetof(Config, name), lo, hi, help }

const std::vector<ParamInfo> g_params = {
    B(autoForward, "Movement", "Century style: always fly toward the crosshair, W/Sprint boost, S brake (off = swim style)"),
    F(cruiseSpeed, "Movement", 300, 6000, "Flying speed (swim style: with Forward held)"),
    F(boostSpeed, "Movement", 300, 9000, "Boost speed: W or Sprint (swim style: Forward + Sprint)"),
    F(hoverMoveSpeed, "Movement", 0, 2000, "Strafe / back-up speed"),
    F(climbSpeed, "Movement", 0, 4000, "Climb speed with Jump held"),
    F(diveSpeed, "Movement", 0, 5000, "Dive speed with Sneak held"),
    F(accelTime, "Movement", 0.05f, 3, "Seconds to reach most of a higher speed"),
    F(brakeTime, "Movement", 0.05f, 4, "Seconds to shed most of the speed"),
    F(verticalTime, "Movement", 0.05f, 2, "Seconds to reach climb/dive speed"),
    F(grip, "Movement", 0, 1, "How much the velocity turns with the body (1 = on rails)"),
    F(turnRateSlow, "Movement", 0.2f, 6, "Max turn rate while hovering (rad/s)"),
    F(turnRateFast, "Movement", 0.2f, 6, "Max turn rate at cruise speed (rad/s)"),
    F(turnStiffness, "Movement", 0.5f, 20, "How hard the heading chases the camera"),
    F(turnInertia, "Movement", 0.01f, 1, "Angular inertia: seconds for the turn rate to build up"),
    F(lookPitchFollow, "Movement", 0, 1, "How much looking up/down steers Forward flight up/down"),
    F(maxFlightPitchDeg, "Movement", 0, 85, "Steepest climb/dive from looking (degrees)"),
    F(minClearance, "Movement", 50, 3000, "Minimum height above terrain and water"),
    F(groundPush, "Movement", 0.5f, 20, "Strength of the terrain push-up"),
    F(lookAhead, "Movement", 0, 3, "Seconds ahead the terrain is sampled"),
    B(faceCameraWhenIdle, "Movement", "Turn to the camera even with no keys held"),
    B(avoidObstacles, "Movement", "Raycast ahead and climb over rocks/buildings"),
    F(actorClearance, "Movement", 0, 1500, "Stay this far above creatures and people below (0 = off)"),
    B(solidWorld, "Movement", "Rock, terrain and buildings stop the dragon (off = it can fly through them)"),
    F(solidSkin, "Movement", 5, 400, "The dragon stops this far short of a solid surface"),
    B(hideSkySpawnNPCs, "Movement", "Hide creatures and people hanging in the air (ground not loaded yet) until they stand on loaded ground"),

    F(bodyPitchScale, "Body", 0, 1.5f, "Body pitch per flight-path pitch"),
    F(maxBodyPitchDeg, "Body", 0, 80, "Maximum body pitch (degrees)"),
    F(bankGravity, "Body", 200, 6000, "Gravity used for the bank angle (lower = more bank)"),
    F(maxBankDeg, "Body", 0, 85, "Maximum bank (degrees)"),
    F(strafeBankDeg, "Body", 0, 40, "Bank while strafing (degrees)"),
    F(bodyTime, "Body", 0.01f, 1, "Smoothing of body pitch/roll (seconds)"),
    B(pitchViaAngle, "Body", "Pitch the whole dragon (actor angle X)"),
    B(proceduralBank, "Body", "Roll the body bone into turns"),
    F(extraBoneBankScale, "Body", 0, 1.5f, "Fraction of the bank applied on the body bone"),

    B(neckAim, "Neck", "Neck and head turn toward the reticle"),
    F(neckLookWeight, "Neck", 0, 1, "Head follow while cruising"),
    F(neckAttackWeight, "Neck", 0, 1, "Head follow while attacking"),
    F(neckMaxDeg, "Neck", 0, 120, "Max neck turn (degrees)"),
    F(neckTime, "Neck", 0.01f, 1, "Smoothing of the neck aim (seconds)"),

    B(tailLag, "Tail", "Tail lags and swings through turns"),
    F(tailYawLag, "Tail", 0, 1, "Seconds of turn the tail lags"),
    F(tailPitchLag, "Tail", 0, 1, "Seconds of pitch the tail lags"),
    F(tailMaxDeg, "Tail", 0, 90, "Max tail swing (degrees)"),
    F(tailStiffness, "Tail", 1, 200, "Tail spring stiffness"),
    F(tailDamping, "Tail", 0, 40, "Tail spring damping"),

    F(poseSmoothTime, "Smoothing", 0, 0.3f, "Seconds the body bones take to follow the animation (0 = off)"),
    F(wingSmoothTime, "Smoothing", 0, 0.4f, "Seconds the wing bones take to follow the animation (0 = off)"),
    B(slither, "Smoothing", "Spine and neck bend along the flight path, the bend travels down the body"),
    F(slitherGain, "Smoothing", 0, 5, "Strength of the bend"),
    F(slitherTime, "Smoothing", 0.01f, 0.6f, "Seconds the bend takes to travel from the neck to the hips"),
    F(slitherMaxDeg, "Smoothing", 0, 20, "Maximum bend per bone (degrees)"),
    F(slitherIdleDeg, "Smoothing", 0, 4, "Slow travelling wave while flying, per bone (degrees, 0 = none)"),
    F(neckRollLead, "Smoothing", 0, 1.5f, "The neck rolls into a turn ahead of the body (0 = off)"),
    F(bodyHeave, "Smoothing", 0, 0.3f, "The body rises on the wings' down-stroke (0 = off)"),
    B(hideTongue, "Smoothing", "Shrink the tongue away while steering"),

    B(driveGraph, "Graph", "Drive the dragon's flap/glide/bank/climb blend variables"),
    F(graphTurnScale, "Graph", -5, 5, "Bank clips: TurnDelta degrees per deg/s of turn (negative flips the side)"),
    F(graphPitchScale, "Graph", -5, 5, "Spine pitch: PitchDelta degrees per deg/s of pitch (negative flips)"),
    F(flapTargetScale, "Graph", 1, 2.5f, "Wing beats: target speed x this while Forward/Jump is held (1 = glide at speed)"),
    B(useHoverAnimation, "Graph", "Play the vanilla dragon hover animation when braking/idle and hover-exit when accelerating"),
    F(hoverEnterSpeed, "Graph", 50, 1200, "Below this speed the dragon enters the hover idle animation"),
    F(hoverExitSpeed, "Graph", 100, 1800, "Above this speed the dragon plays its hover-to-cruise animation"),
    F(featherStopSpeed, "Graph", 0, 1500, "Legacy feather-stop speed (only used when useHoverAnimation is off)"),
    B(forceCruiseState, "Graph", "Keep the engine's fly state on Cruising while steering"),
    F(wingStateMinTime, "Graph", 0, 5, "Seconds a wing state (flap/glide/brake) is held before it may change"),
    F(glideFlapEvery, "Graph", 0, 30, "Seconds of gliding before a short burst of wing beats (0 = never)"),
    F(graphSmoothTime, "Graph", 0, 1, "Smoothing of the turn/pitch amounts fed to the bank and climb clips (seconds)"),
    F(graphSpeedCeiling, "Graph", 500, 7000, "Boost speed is scaled to this graph Speed"),
    B(graphUpdateHook, "Graph", "Write the graph inputs inside the graph's own update (the engine overwrote them)"),
    B(engineHeadTrack, "Graph", "The dragon's own head tracking looks at the reticle (the breath follows the head)"),
    B(disableHeadTracking, "Graph", "Stop the dragon's look-at (it turned its head back toward the rider)"),

    B(groundControl, "Ground", "Walk the landed dragon: W/S walk, A/D turn, Sprint runs"),
    F(groundWalkSpeed, "Ground", 50, 1500, "Walking speed (units/s)"),
    F(groundRunSpeed, "Ground", 50, 3000, "Running speed with Sprint/Run held"),
    F(groundTurnRate, "Ground", 0.2f, 5, "Turn rate on the ground (rad/s)"),
    F(groundTurnDeltaScale, "Ground", -5, 5, "Turn clips: TurnDelta degrees per deg/s of turn (negative flips)"),

    F(descentSpeed, "Landing", 200, 6000, "Speed straight down while landing (slows near the ground)"),
    F(landHoverHeight, "Landing", 80, 1500, "Height above ground where the engine's landing takes over"),
    B(manualLanding, "Landing", "Activate lands the dragon where it is: its own final approach and touch-down (off = the dragon's AI picks a spot)"),
    F(climbFlapRate, "Graph", 1, 2.2f, "Climbing with Jump held: the wing beats run this much faster (1 = as the clip is)"),
    F(landApproachHeight, "Landing", 300, 2000, "The final approach starts at or below this height above the surface"),
    B(worldEdgeTurn, "Landing", "At the edge of the map the dragon turns back by itself (the player cannot override it)"),
    B(worldBorderTurn, "Landing", "The dragon turns back at the game's own border of the map (off = only at the far edge of the map's terrain)"),
    F(worldBorderBeyond, "Landing", 0, 40000, "The dragon turns back once this far past the game's border (4096 = one cell)"),
    F(worldEdgeMargin, "Landing", 0, 40000, "The dragon turns back this far inside the worldspace's own edge"),
    B(noCityLanding, "Landing", "No landing inside the walled cities (seen from outside they are a shell without collision)"),
    F(cityMargin, "Landing", 0, 4096, "The walled cities' walkable footprint is grown by this much (for the walls around it)"),
    B(landByDive, "Landing", "Braking (Back) + dive (Sneak) held just above the ground lands as well"),
    B(knockDown, "Movement", "People and creatures the dragon sweeps over at speed are knocked down"),
    F(knockMinSpeed, "Movement", 200, 4000, "Knock-down only at or above this flight speed"),
    F(knockRadius, "Movement", 100, 900, "Knock-down: sideways reach from the body line"),
    F(knockHeight, "Movement", 100, 900, "Knock-down: the dragon is at most this far above their feet"),
    F(knockForce, "Movement", 1, 40, "Knock-down push strength at cruise speed"),
    B(knockAllies, "Movement", "Knock down followers and other teammates too"),
    F(knockImpactVolume, "Movement", 0, 4, "Knock-down: impact sound volume (a giant's club on flesh; 0 = off)"),
    F(knockHurtVolume, "Movement", 0, 4, "Knock-down: the victim's hurt cry volume (its own, else its race's injured sound / a hurt line; 0 = off)"),
    B(waterWake, "Movement", "Ripple wake and skim splashes over water"),
    F(waterRippleStrength, "Movement", 0, 5, "Water ripple depth multiplier"),
    F(waterRippleSize, "Movement", 5, 400, "Width of the wake stamped into the water under the body, units (the wing lines are 0.6 x this)"),
    B(wakeDecals, "Movement", "Wake as decals: two ring lines opening into a V and a soft foam wash (off = the game's water stamps and tail rings)"),
    F(wakeRingAlpha, "Movement", 0, 1, "Wake decals: peak opacity of the V-line rings"),
    F(wakeFoamAlpha, "Movement", 0, 1, "Wake decals: peak opacity of the centre foam"),
    F(wakeAngleDeg, "Movement", 0, 30, "Wake decals: half-angle of the V (degrees)"),
    F(wakeLife, "Movement", 0.5f, 8, "Wake decals: seconds each one lasts (the foam 0.75 x)"),
    F(wakeSpacing, "Movement", 20, 400, "Wake decals: units flown between them (at least speed x 0.045 s)"),
    F(wakeLineOffset, "Movement", 0, 400, "Wake decals: the inner lines start this far either side of the track"),
    F(wakeOuterAlpha, "Movement", 0, 1, "Wake decals: peak opacity of the outer V lines (0 = off)"),
    F(wakeOuterAngleDeg, "Movement", 0, 40, "Wake decals: half-angle of the outer V (degrees)"),
    F(wakeOuterOffset, "Movement", 0, 600, "Wake decals: the outer lines start this far either side of the track"),
    F(wakeDecalScale, "Movement", 0.3f, 10, "Wake decals: size"),
    B(treeShake, "Movement", "Trees bend in the dragon's downwash when it flies close over them"),
    F(treeShakeStrength, "Movement", 0, 5, "Trees: how hard the downwash pushes (1 = up to the full lean)"),
    F(treeShakeRadius, "Movement", 100, 4000, "Trees: pushed when this close to the dragon, horizontally (units)"),
    F(treeShakeMaxHeight, "Movement", 300, 6000, "Trees: pushed while the dragon is no higher than this above their base (units)"),
    F(treeShakeMaxDeg, "Movement", 0.5f, 20, "Trees: the most a tree leans (degrees)"),
    B(treeShakeBody, "Movement", "Trees the dragon's body runs into (head, neck, body, tail, legs) are shoved and bounce back, in the air and on the ground"),
    F(treeShakeBodyStrength, "Movement", 0, 3, "Trees: how hard the dragon's body shoves the trees it hits"),
    F(treeShakeBodyMaxDeg, "Movement", 0.5f, 30, "Trees: the most a tree hit by the body leans (degrees)"),
    F(treeShakeGust, "Movement", 0, 2, "Trees: how hard the downwash buffets them - fast shaking on top of the push (0 = a smooth lean)"),
    F(wakeMaxHeight, "Movement", 320, 5000, "Wake decals: laid up to this height above the water (full strength up to 600, 70 % at this height)"),
    B(waterRippleAlign, "Movement", "Lay each wake stamp as a row of smaller ones across the flight direction (one stamp is a square on the map's axes and looks turned at other headings)"),
    F(waterTrailScale, "Movement", 0, 4, "Size of the rings left on the water behind the tail (0 = none; uses Splashes of Skyrim's waterNoSplash.nif)"),
    F(waterRippleSpacing, "Movement", 20, 300, "A water ripple every this many units flown (smaller = a more solid trail)"),
    F(waterSprayScale, "Movement", 0, 3, "Size multiplier of the skim splashes (0 = ripples only)"),
    F(fallProtectSeconds, "Landing", 0, 30, "No fall damage for this long after leaving a dragon"),

    B(breathInstant, "Attacks", "Breath starts at once and lasts while held (off = the shout with its inhale)"),
    F(breathPulse, "Attacks", 0.05f, 1, "Seconds between the casts of a held breath"),
    F(primaryBreathHoldSec, "Attacks", 0.08f, 0.8f, "Seconds to hold primary attack before starting aimed breath (shorter tap fires fireball)"),
    B(fireballInstant, "Attacks", "Fireball fires at once (no inhale animation); off = shout animation"),
    F(fireballCooldown, "Attacks", 0, 10, "Seconds between fireballs"),
    F(breathCooldown, "Attacks", 0, 10, "Seconds between breaths"),
    F(meleeCooldown, "Attacks", 0.15f, 4, "Least seconds between the starts of two landed melee attacks"),
    F(meleeHoldSec, "Attacks", 0.08f, 0.6f, "Landed: hold the secondary attack this long for the melee attack (a shorter click is the bite)"),
    B(meleeBiteOnPress, "Attacks", "Landed: the bite starts the moment the button goes down (off = when it is released)"),
    B(grabEnable, "Attacks", "Landed: both attack buttons together = grab an NPC in front of the jaws, shake and throw it (the game's own dragon kill move - the victim dies)"),
    F(grabChordSec, "Attacks", 0.05f, 0.6f, "Landed grab: seconds within which the two presses count as together (kept below the bite/breath hold times)"),
    F(grabReach, "Attacks", 200, 1200, "Landed grab: how far in front of the dragon's head the victim may stand"),
    F(grabMaxAngleDeg, "Attacks", 10, 90, "Landed grab: how far off the dragon's heading the victim may stand (degrees)"),
    B(grabAnyNpc, "Attacks", "Landed grab: any NPC (off = only NPCs hostile to you). Followers, children and essential or protected NPCs are never grabbed"),
    F(grabCooldown, "Attacks", 1, 30, "Landed grab: least seconds between two grabs"),
    B(grabSteadyCamera, "Attacks", "Landed grab: the camera stays where the rider usually sits while the kill move swings the dragon's neck (off = it rides the neck down)"),
    B(crimesAsRider, "Attacks", "Your dragon's attacks on people who are not fighting you count as if you attacked them yourself (the game's own assault crime: bounty if seen, guards; settle it as usual)"),
    B(meleeChain, "Attacks", "Landed: a new click cuts the rest of a running attack short once its first hit has landed"),
    F(meleeAnimSpeed, "Attacks", 1, 1.15f, "Landed melee attacks play this much faster (1 = as animated)"),
    I(shoutWordIndex, "Attacks", 0, 2, "Shout word used (0-2)"),
    B(aimProjectiles, "Attacks", "Re-aim the dragon's projectiles at the reticle / locked target"),
    F(aimMaxDist, "Attacks", 1000, 40000, "Max aim distance"),
    F(aimAssistDeg, "Attacks", 0, 20, "Actors within this cone of the reticle become the soft aim target"),
    F(aimMinDist, "Attacks", 500, 12000, "Shots converge on the reticle no nearer than this beyond the dragon (nearer = they dive at its feet)"),
    F(groundAimMaxDownDeg, "Attacks", 0, 60, "Landed: breath and fireball never leave steeper down than this (degrees)"),

    F(projectileSpeedMult, "Attacks", 0.2f, 20, "Fireball speed multiplier"),
    F(projectileMinSpeed, "Attacks", 0, 30000, "Fireballs never fly slower than this (units/s)"),
    B(projectileInheritSpeed, "Attacks", "Fireballs and breath inherit the dragon's speed toward the target"),
    F(breathSpeedMult, "Attacks", 0.5f, 10, "Aimed breath speed multiplier"),
    F(breathMinSpeed, "Attacks", 500, 15000, "Aimed breath minimum speed (units/s)"),
    B(breathNoGravity, "Attacks", "Disable gravity on aimed breath so it flies straight where you aim"),
    F(downBreathPitchDeg, "Attacks", 15, 89, "Downward pitch angle for secondary breath below (degrees down; 55 = forward-down, 90 = straight down)"),
    F(downBreathSpeed, "Attacks", 500, 10000, "Speed for forward-down breath projectiles (units/s)"),
    F(dragonDamagePercent, "Attacks", 10, 500, "All damage your dragon does while you ride it, in percent (100 = normal)"),
    B(dragonFullDamage, "Attacks", "The game's difficulty does not cut your dragon's damage while you ride it (on Expert, Master and Legendary it otherwise does)"),
    F(breathDamageMult, "Attacks", 0.5f, 5.0f, "Breath attack damage multiplier while riding a dragon (never affects wild dragons)"),
    F(fireballDamageMult, "Attacks", 0.1f, 5.0f, "Fireball attack damage multiplier while riding a dragon (never affects wild dragons)"),
    F(fireballScale, "Attacks", 0.2f, 2.0f, "Fireball/Ice Storm projectile visual size multiplier while riding a dragon"),
    F(fireballImpactScale, "Attacks", 0.2f, 2.0f, "Fireball/Ice Storm impact explosion size & radius multiplier while riding a dragon"),
    F(meleeDamageMult, "Attacks", 0.5f, 5.0f, "Grounded melee damage multiplier while riding a dragon (never affects wild dragons)"),
    F(meleeReachMult, "Attacks", 0.5f, 3.0f, "Grounded melee hitbox reach & arc multiplier while riding a dragon"),
    B(breathSmooth, "Attacks", "Spread each frame's breath particles along the stream, so a held breath is one stream instead of puffs"),
    F(biteReachMult, "Attacks", 0.5f, 3.0f, "Bite attacks: hit box multiplier (ridden dragon only; scales Precision's capsules when Precision is installed)"),
    F(meleeCapsuleMaxScale, "Attacks", 1.0f, 6.0f, "Melee: a hit capsule is never enlarged past this scale in all (the wing claws already come at 3)"),
    F(wingReachMult, "Attacks", 0.5f, 3.0f, "Wing attacks: hit box multiplier (ridden dragon only)"),
    B(enableCameraShake, "Attacks", "Enable camera shake on dragon attacks"),
    F(attackShake, "Attacks", 0, 2, "Camera shake strength when attacking (degrees)"),
    B(enableRumble, "Attacks", "Enable gamepad rumble on dragon attacks"),
    F(attackRumble, "Attacks", 0, 1, "Gamepad rumble strength when attacking (0..1)"),
    F(attackRumbleTime, "Attacks", 0.05f, 1.5f, "Seconds the shake and rumble last"),

    B(hitReticle, "Feedback", "Hit: the reticle flashes muted orange, grows to 1.2x for 0.1 s and pops four small white diagonal ticks"),
    B(killReticle, "Feedback", "Kill: the reticle breaks into a crimson claw-slash X (1.5x down to 1.0x, tiny shake) that fades back into the circle in 0.3 s"),
    B(hitCamShake, "Feedback", "Hit: a 0.08 s camera roll kick with a micro jitter"),
    F(hitShakeDeg, "Feedback", 0, 3, "Hit: roll of that kick (degrees)"),
    B(killCamPunch, "Feedback", "Kill: the camera is pushed back away from the victim for 0.15 s and snaps back"),
    F(killPunchDist, "Feedback", 0, 80, "Kill: how far the camera is pushed back (units)"),
    B(killFovKick, "Feedback", "Kill: the field of view widens a little and eases back"),
    F(killFovKickPct, "Feedback", 0, 8, "Kill: field of view kick (percent)"),
    B(killSound, "Feedback", "Kill: play a flesh impact sound"),
    I(killSoundChoice, "Feedback", 0, 2, "Kill sound: 0 = wpn_impact_unarmed_flesh_03.wav, 1 = wpn_impact_axe_flesh_03.wav, 2 = both at the same time"),
    F(killSoundVolume, "Feedback", 0, 1, "Kill sound volume (0..1 of the file's own loudness)"),
    B(audioForceXAudio27, "Feedback", "Test: play the plugin's own sounds through XAudio2 2.7 (the fallback for systems without 2.9); read at the first sound"),
    B(breathSoundLoop, "Feedback", "The breath's loop sound plays for as long as the breath is held (the plugin plays it; off = left to the game)"),

    B(useDragonMana, "Mana", "Optional: dragon fireball and breath attacks consume Dragon Mana"),
    F(dragonManaMax, "Mana", 20, 500, "Maximum Dragon Mana pool"),
    F(fireballManaCost, "Mana", 0, 100, "Dragon Mana cost per fireball"),
    F(breathManaPerSec, "Mana", 0, 100, "Dragon Mana drained per second while breathing"),
    F(radarManaCost, "Mana", 0, 100, "Dragon Mana cost per Dragon Sonar ping"),
    F(dragonManaRegenPerSec, "Mana", 1, 200, "Dragon Mana regenerated per second"),
    F(dragonManaRegenDelay, "Mana", 0, 5, "Seconds after spending mana before regeneration starts"),
    F(manaBarX, "Mana", 5, 99, "Vertical SkyUI mana bar X position (% of screen width)"),
    F(manaBarY, "Mana", 10, 90, "Vertical SkyUI mana bar Y position (% of screen height)"),
    F(manaBarScale, "Mana", 30, 200, "Vertical SkyUI mana bar scale (%)"),
    B(manaBarAlwaysShow, "Mana", "Keep the Dragon Mana bar visible while riding even when full"),

    B(showDragonHealth, "Health", "Dragon health bar on the left side of the screen while riding"),
    F(healthBarX, "Health", 1, 95, "Dragon health bar X position (% of screen width)"),
    F(healthBarY, "Health", 10, 90, "Dragon health bar Y position (% of screen height)"),
    B(healthBarAlwaysShow, "Health", "Keep the dragon health bar visible while riding even at full health"),
    I(healthBarColor, "Health", 0, 16777215, "Dragon health bar colour (RGB, 0xRRGGBB)"),

    F(airCeiling, "Air", 0, 100000, "Height above ground where the air gets thin (0 = off)"),
    F(airSeconds, "Air", 1, 120, "Seconds of air above that height"),
    F(airDamagePerSec, "Air", 0, 100, "Percent of maximum health lost per second once the air is gone"),
    F(airHardCeiling, "Air", 0, 50000, "This far above the thin-air height the dragon cannot climb any more"),
    B(airUseOxygenMeter, "Air", "Show the air on OxygenMeter2's meter if that mod is installed"),
    B(airBarBlueColor, "Air", "Set OxygenMeter2's bar color to blue while showing thin air"),
    B(airShowFallbackBar, "Air", "Plain air bar when OxygenMeter2 is not installed (off = no air meter without OxygenMeter2)"),
    B(airDisableInApocrypha, "Air", "Disable high-altitude thin air while in Apocrypha"),
    B(blockFlightRoar, "Attacks", "The dragon's AI does not roar at all while you fly it"),
    B(hideColdBreath, "Attacks", "Hide Wet and Cold's cold-breath puffs on the dragon you ride"),
    B(hideDragonPuffs, "Attacks", "No take-off / landing / fly-by puffs from other mods' scripts on the dragon you ride (e.g. Better and Realistic Dragon Melee)"),
    B(noMeleeExplosions, "Attacks", "No explosions from other mods' scripts on your dragon's wing and tail attacks (e.g. Better and Realistic Dragon Melee)"),
    B(deathVoiceNear, "Feedback", "Kill: the victim's death cry is replayed at the rider, so it is heard from the air"),
    F(deathVoiceVolume, "Feedback", 0, 4, "Kill: volume of the victim's death cry, moved to the camera (0..4)"),
    F(hurtVoiceVolume, "Feedback", 0, 4, "Hit: volume of the hurt cries of what you hit, moved to the camera (0 = left alone)"),
    F(playerVoiceVolume, "Feedback", 0, 4, "Volume of the rider's breathing in thin air (0..4)"),
    F(playerHurtVolume, "Feedback", 0, 4, "Volume of the rider's hurt cries in thin air, moved to the camera (0..4)"),
    F(dragonMoveVolume, "Feedback", 0, 4, "Volume of your dragon's movement sounds: wing beats, take-off, landing, steps (0..4; 1 = the game's own)"),
    F(dragonHurtVolume, "Feedback", 0, 4, "Volume of your dragon's sounds when it is hurt (0..4; 1 = the game's own)"),
    F(dragonBreatheVolume, "Feedback", 0, 1, "Volume of your dragon's breathing (0..1; 1 = the game's own)"),
    F(outOfManaVolume, "Feedback", 0, 4, "Volume of the dragon hurt sound played when out of Dragon Mana (0 = off, 0..4)"),
    F(radarRoarVolume, "Feedback", 0, 4, "Volume of the Dragon Sonar roar sound (0 = off, 0..4)"),
    F(radarPulseVolume, "Feedback", 0, 4, "Volume of the Dragon Sonar pulse sound (voicepowers_shout03_0010f4f9_1, 0 = off, 0..4)"),
    F(victimSoundDistance, "Feedback", 0, 2000, "Victims' hurt / death cries are heard from the victim's direction this far from the camera (closer victims: where they are; 0 = on the camera)"),
    F(breathSoundVolume, "Feedback", 0, 4, "Volume of the breath attack's sound, on the camera (0..4; above 1 as stacked copies)"),
    F(fireballSoundVolume, "Feedback", 0, 4, "Volume of the fireball's launch sound, on the camera (0 = only the game's own)"),
    B(breathOpenJaw, "Attacks", "The dragon's jaw opens while it breathes"),
    B(tongueFloored, "Attacks", "While the jaw is open for an attack the tongue lies flat on the lower jaw"),
    F(tongueFloorDeg, "Attacks", -30, 30, "Tilt of the tongue from where it lies on the lower jaw (degrees, + = further down)"),
    F(breathJawDeg, "Attacks", 0, 45, "How far the jaw opens while breathing (degrees)"),
    F(roarMinSeconds, "Attacks", 0, 120, "At most one flight roar of the dragon every this many seconds (0 = as often as its AI likes)"),
    F(landedBreathConeDeg, "Attacks", 5, 180, "On the ground the breath leaves within this angle of where the head points (the dragon turns toward the aim)"),
    B(breathFollowMouth, "Attacks", "In the air the breath starts where the mouth is drawn (measured every frame), not where the head was earlier in the frame"),
    F(flightBreathConeDeg, "Attacks", 10, 180, "In the air the breath leaves within this angle of where the dragon's snout points (180 = anywhere)"),
    B(breathInheritMouth, "Attacks", "New breath particles move with the dragon's mouth (the stream no longer drifts behind the head in turns)"),
    B(breathEmitterOnMouth, "Attacks", "The breath's jet starts at the dragon's mouth whatever the aim"),
    F(breathEmitForward, "Attacks", 0, 100, "How far ahead of the upper lip the breath's jet starts (units, along the stream)"),
    F(breathFadeTime, "Attacks", 0, 1, "When you let go, the breath tapers off over this long, seconds (0 = it stops at once)"),
    B(breathSteadyHead, "Attacks", "While breathing, the wing flaps no longer nod the neck and head (the mouth and the stream stay steady)"),
    F(breathSteadyHeadSec, "Attacks", 0.1f, 2, "Seconds the neck and head are smoothed over while breathing (longer = steadier, slower to follow the aim)"),
    I(breathHeadFollowJet, "Attacks", 0, 2, "The head turns toward the breath's jet: 0 = off, 1 = the down breath only, 2 = every breath"),
    F(breathHeadFollowMaxDeg, "Attacks", 0, 90, "The most the head is turned toward the jet (degrees)"),
    B(breathKeepAutoLoop, "Attacks", "A held breath keeps emitting past 1.5 s with the vanilla fire breath (its end sequence gets the jet's channels)"),
    B(breathFixStray, "Attacks", "Breath particles the game launches its own way (backward and down from under the head) are turned onto the stream"),
    F(breathMouthDrop, "Attacks", 0, 1, "Where in the open mouth the breath and fireballs start: 0 = at the upper lip, 0.5 = the middle of the opening, 1 = at the lower jaw"),
    B(breathHideBehindMouth, "Attacks", "Breath flames the dragon flies into - behind its mouth, round its head - are not drawn (the stream always starts at the mouth)"),
    B(fireballOpenJaw, "Attacks", "The dragon opens its jaw for a fireball"),
    F(fireballTrailLife, "Attacks", 0.05f, 1, "How long your dragon's fireball trails last, x the game's (1 = the game's; lower = the trail fades sooner)"),
    B(breathNoHeadSmoke, "Attacks", "The breath's addon smoke (with Embers XD a big bright smoke round the start of the fire breath) is not drawn - it rose round and above the dragon's head"),
    B(noFastTravelRiding, "Control", "No fast travel while riding a dragon (the map's confirmation is refused with a message)"),
    B(vanillaInApocrypha, "Control", "In Apocrypha the dragon is ridden with the game's own controls, so the fight against Miraak works as designed (the toggle key still switches)"),
    B(noDragonWading, "Movement", "Your dragon makes no wading wave in water (the two very bright lines behind it when it flies low over water)"),
    B(airVoice, "Air", "The rider's own voice in thin air: out of breath while the air runs down, hurt grunts while it costs health"),

    B(firstPerson, "FirstPerson", "First person on the dragon: Toggle POV key, or zoom in past the closest third-person distance"),
    I(firstPersonKey, "FirstPerson", 0, 255, "DirectInput key for first person (0 = the game's own Toggle POV key)"),
    I(gpFirstPersonButton, "FirstPerson", 0, 65535, "Gamepad button for first person (0 = off)"),
    F(fpEyeUp, "FirstPerson", -80, 100, "First-person camera above (+) or below (-) the rider's eyes (units)"),
    F(fpEyeForward, "FirstPerson", -80, 100, "First-person camera forward (+) or backward (-) from the rider's eyes (units)"),
    F(fpEyeRight, "FirstPerson", -80, 80, "First-person camera right (+) or left (-) from the rider's eyes (units)"),
    B(fpLimitLook, "FirstPerson", "Limit how far the view turns from the dragon's heading in first person"),
    F(fpLookMaxDeg, "FirstPerson", 30, 180, "First person: degrees the view may turn to either side (90 = 180 degree field)"),
    B(fpLookStopsTurn, "FirstPerson", "First person: the dragon follows your view fully up to half the head-turn limit and stops turning at the limit, so the view cannot spin round (off: it keeps turning toward your view)"),

    B(showReticle, "HUD", "Draw the reticle and target lock indicator (needs SKSE Menu Framework)"),
    F(reticleSize, "HUD", 4, 60, "Reticle radius (pixels)"),
    B(showHeadMarker, "HUD", "Small cross where the dragon's snout points"),
    B(showHints, "HUD", "Control hints for the first seconds of each flight"),
    I(enemyMarkerMode, "HUD", 0, 2, "Nearby enemy marker mode: 0 = Hold, 1 = Toggle on click, 2 = Dragon Radar on click (roar + fade)"),
    B(enemyMarkerShowNames, "HUD", "Show enemy names in smaller text under nearby enemy mustard markers"),
    F(enemyMarkerOpacity, "HUD", 0.05f, 1.0f, "Opacity of nearby enemy mustard markers and their name labels (0.05..1.0)"),
    F(enemyRadarFadeStart, "HUD", 0.5f, 30.0f, "Dragon Radar: seconds before identified target markers start fading"),
    F(enemyRadarFadeEnd, "HUD", 1.0f, 60.0f, "Dragon Radar: seconds when identified target markers completely disappear"),
    F(radarOverlayOpacity, "HUD", 0.0f, 1.0f, "Dragon Sonar: peak opacity of the red screen overlay (0.50 = 50%, 0 = off)"),
    F(radarOverlayRiseSec, "HUD", 0.02f, 2.0f, "Dragon Sonar: seconds for the red overlay to rise from 0 to peak opacity (default 0.30)"),
    F(radarOverlayDurationSec, "HUD", 0.2f, 5.0f, "Dragon Sonar: total duration of the red overlay including exponential decay back to 0 (default 1.50)"),
    F(radarFxScale, "HUD", 0.0f, 10.0f, "Dragon Sonar: size of the Clear Skies visual effect played on the dragon (0 = off)"),
    F(enemyMarkerRange, "HUD", 1000, 25000, "Max distance (units) for nearby enemy mustard triangles"),

    I(enemyMarkerKey, "Control", 0, 255, "DirectInput key for nearby enemy markers / Dragon Radar (0x38 = Alt, 0 = off)"),
    I(gpEnemyMarkerButton, "Control", -1, 65535, "Gamepad button for nearby enemy markers / Dragon Radar (0 = Sprint button, -1 = off)"),

    I(toggleKey, "Control", 0, 255, "DirectInput key that toggles automated vanilla vs responsive control (0x44 = F10)"),
    I(gpToggleButton, "Control", 0, 65535, "Gamepad button that toggles automated vanilla vs responsive control (0x0200 = RB, 0 = off)"),
    I(fireballButton, "Control", 0, 7, "Mouse button for primary attack: tap fireball / hold aimed breath (0 = left)"),
    I(breathButton, "Control", 0, 7, "Mouse button for secondary attack: forward-down breath / landed melee (1 = right)"),
    I(gpPrimaryButton, "Control", 0, 65535, "Gamepad button for primary attack: tap fireball / hold aimed breath (0x000A = RT)"),
    I(gpSecondaryButton, "Control", 0, 65535, "Gamepad button for secondary attack: forward-down breath / landed melee (0x0009 = LT)"),
    I(gpLandButton, "Control", 0, 65535, "Gamepad button for landing (0 = use Skyrim's Gameplay Activate binding)"),
    I(targetLockMouse, "Control", -1, 7, "Mouse button for Target Lock (2 = middle mouse, -1 = off)"),
    I(targetLockKey, "Control", 0, 255, "Optional keyboard DirectInput key for Target Lock (0 = off)"),
    I(gpTargetLockButton, "Control", 0, 65535, "Gamepad button for Target Lock (0x0080 = R3, 0 = off)"),
    I(freeLookMouse, "Control", -1, 7, "Mouse button held for Free-Look without steering or changing aim (2 = hold middle mouse, -1 = off)"),
    I(freeLookKey, "Control", 0, 255, "Optional keyboard DirectInput key held for Free-Look (0 = off)"),
    I(gpFreeLookButton, "Control", 0, 65535, "Optional gamepad button held for Free-Look (0 = off)"),
    F(targetLockMaxDist, "Control", 2000, 40000, "Max Target Lock range"),
    F(targetLockConeDeg, "Control", 5, 60, "Cone around crosshair searched when engaging Target Lock (degrees)"),
    B(patchApocryphaHelp, "Control", "Update Apocrypha dragon riding instructions to match Dragon Riding Overhaul controls"),
    B(blockVanillaInput, "Control", "Stop vanilla jump/sneak/attack/activate while flying"),
    B(freezePlayerSMP, "Control", "Freeze the rider's SMP armour/clothing physics while on a dragon"),
    B(freezeRiderHair, "Control", "Also freeze the rider's SMP hair"),
    B(gpuSmpHandOff, "Control", "GPU SMP Physics NG: hold the rider's SMP armour and hair still while riding (it draws them off the body in turns)"),
    B(worldLockedCamera, "Control", "Camera stays where you point it instead of turning with the dragon"),
    B(earlyPlace, "Control", "Move the dragon before the rider's update so the rider stays in the saddle at speed"),
    F(seatUp, "Control", -150, 150, "Move the rider up (+) or down (-) on the dragon"),
    F(seatForward, "Control", -300, 300, "Move the rider toward the head (+) or the tail (-)"),
    B(calmRiderGear, "Control", "Put the rider's weapon nodes back each frame (fights IED's physics: blur)"),
    B(blockIED, "Control", "Take the rider out of Immersive Equipment Displays while riding (did not stop the physics)"),
    B(noActorCollision, "Control", "The steered dragon's collision body ignores other creatures and people"),
    B(riderLatch, "Control", "Put the rider on the saddle bone at the last moment before each frame is drawn"),
    B(gearCalm, "Control", "Hold the rider's sheathed weapons still while on a dragon (IED's physics is not shown)"),
    B(motionFix, "Control", "Correct motion vectors for rider and dragon (no ghost images or flashing gear with upscaling / frame generation)"),
    B(camFollow, "Control", "The camera moves along when the rider is put on the saddle for the picture (no shaking rider, no flashing gear)"),
    B(renderGuard, "Control", "If the world is not drawn (black screen), keep the game running instead of freezing"),
    I(keepPlayer3D, "Control", 0, 1, "Experiment: refuse the engine's release of the player's 3D while riding"),
    I(loaderBudgetMs, "Control", 0, 50, "Engine's per-frame loading budget in ms while flying (0 = leave it alone)"),
    B(skyRider, "Control", "Over terrain that is not loaded yet the rider is kept in the sky cell (no black screen)"),
    F(gridLead, "Control", 0, 4, "Seconds ahead of the dragon the game loads terrain for (0 = at the dragon, no lead)"),
    F(gridLeadMax, "Control", 0, 12000, "Never load further ahead than this many units"),
    F(leashStart, "Control", 0, 60000, "Distance beyond the loaded area up to which the dragon keeps full speed"),
    F(leashEnd, "Control", 1000, 120000, "Distance beyond the loaded area from which the speed is leashSpeed"),
    F(leashSpeed, "Control", 300, 9000, "Speed far beyond the loaded area (the loading catches up at this pace)"),
    B(terrainHold, "Control", "Stop short of terrain that is not loaded (off = fly on over the distant terrain)"),
    F(unloadedGrace, "Control", 0, 60, "Seconds over unloaded terrain before the dragon is slowed so loading catches up"),
    F(edgeMargin, "Control", 500, 6000, "Stay this far from terrain that is not loaded yet (the black screen)"),
    B(update3DAfterMove, "Control", "Force a 3D position update after moving the dragon"),
    I(charControllerVelocity, "Control", 0, 2, "Physics velocity after moving: 0 leave, 1 zero, 2 ours"),
    B(holdInFrozenWorld, "Control", "Hold the dragon while a menu freezes time without pausing the game (SKSE Menu Framework's FreezeTimeOnMenu, PhotoMode)"),

    B(debugLog, "Debug", "Detailed log for testing: every event and the flight trace, written line by line (off = a short log: start-up, warnings, a performance line)"),
    F(perfLogSeconds, "Debug", 0, 600, "One performance line in the log every this many seconds while riding: fps, 1% low, worst frame, what the mod costs per frame (0 = off)"),
    F(logInterval, "Debug", 0.05f, 5, "Seconds between trace lines"),
    B(logGraphEvents, "Debug", "Log every event into and out of the ridden dragon's behaviour graph"),
    B(logProbe, "Debug", "TEST: breath and water probes in the trace"),
    B(watchdogStacks, "Debug", "TEST: if flight steps stop for 3 s while riding, sample every game thread (each is suspended for a moment) and log the stacks. Off = one log line"),

    B(apEnable, "Test", "TEST AUTOPILOT: mount the nearest dragon after a load and fly by itself (leave off for play)"),
    F(apMountDelay, "Test", 0, 120, "Seconds after a load before mounting"),
    F(apTakeoffDelay, "Test", 0, 60, "Seconds on the dragon before take-off"),
    F(apHeadingDeg, "Test", -360, 360, "Compass heading flown (0 = north, 90 = east)"),
    B(apBoost, "Test", "Fly at boost speed"),
    F(apFlySeconds, "Test", 1, 900, "Seconds of flight before hovering"),
    F(apAltitude, "Test", 300, 20000, "Height above ground held"),
    F(apSweepDeg, "Test", 0, 180, "The heading swings this far left and right"),
    I(apGoHome, "Test", 0, 1, "Autopilot: 1 = fly toward the place where the dragon was mounted (instead of apHeadingDeg)"),
    F(apSweepPeriod, "Test", 0.2f, 60, "Seconds per heading swing"),
    F(apAimSweepDeg, "Test", 0, 120, "The aim (head and neck) swings this far left and right"),
    F(apAimSweepPeriod, "Test", 0.2f, 60, "Seconds per aim swing"),
    I(apEnd, "Test", 0, 1, "After the flight: 0 hover, 1 land"),
    I(apRun, "Test", 0, 100000, "Change this number while the game runs to fly another leg with the settings above"),
    B(apFirstPerson, "Test", "The autopilot rides in first person"),
    I(apHold, "Test", 0, 65535, "Keys the autopilot holds: 1 fwd 2 back 4 left 8 right 16 up 32 down 64 sprint 128 primary 256 secondary 512 activate 1024 jump 2048 primary click 4096 lock 8192 secondary click"),
    F(apAimPitchDeg, "Test", -89, 89, "Autopilot aim above (+) or below (-) the horizon (degrees)"),
    B(apGround, "Test", "The autopilot stays on the ground after mounting"),
    B(apCam, "Test", "The autopilot also places the camera"),
    F(apCamYawDeg, "Test", -180, 180, "Camera direction relative to the dragon's heading (0 = from behind)"),
    F(apCamPitchDeg, "Test", -89, 89, "Camera pitch (+ = looking down)"),
    F(apCamZoom, "Test", -1, 20, "Camera distance setting (-1 = leave)"),
    B(frameProbe, "Test", "TEST: instruments inside the render (leave off for play; read at start-up)"),
    I(rtDump, "Test", 0, 100000, "TEST, with frameProbe: change this number while riding to write three frames' motion vectors to disk"),
    I(frameTrace, "Test", 0, 100000, "TEST, with frameProbe: change this number while riding to log 90 frames of camera / rider / dragon positions"),
};
#undef F
#undef B
#undef I

std::string trim(std::string s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    const auto e = s.find_last_not_of(" \t\r\n");
    return b == std::string::npos ? std::string{} : s.substr(b, e - b + 1);
}

void setValue(Config& c, const ParamInfo& p, const std::string& v) {
    auto* base = reinterpret_cast<std::byte*>(&c) + p.offset;
    try {
        switch (p.kind) {
        case K::kFloat:
            *reinterpret_cast<float*>(base) = std::stof(v);
            break;
        case K::kBool:
            *reinterpret_cast<bool*>(base) = (v == "1" || v == "true" || v == "True" || v == "TRUE");
            break;
        case K::kInt:
            *reinterpret_cast<int*>(base) = static_cast<int>(std::stol(v, nullptr, 0));
            break;
        }
    } catch (...) {
        spdlog::warn("INI: bad value '{}' for {}", v, p.key);
    }
}

std::string getValue(const Config& c, const ParamInfo& p) {
    const auto* base = reinterpret_cast<const std::byte*>(&c) + p.offset;
    switch (p.kind) {
    case K::kFloat:
        return std::format("{:g}", *reinterpret_cast<const float*>(base));
    case K::kBool:
        return *reinterpret_cast<const bool*>(base) ? "1" : "0";
    case K::kInt: {
        const int v = *reinterpret_cast<const int*>(base);
        const std::string_view k(p.key);
        const bool hex = v >= 0 && (k == "toggleKey" || k == "targetLockKey" || k == "freeLookKey" || k == "firstPersonKey" ||
                                    k == "enemyMarkerKey" || k == "healthBarColor" || k.rfind("gp", 0) == 0);
        return hex ? std::format("0x{:X}", v) : std::to_string(v);
    }
    }
    return {};
}
}

const std::vector<ParamInfo>& Params() { return g_params; }
Config& Cfg() { return g_cfg; }
std::mutex& CfgMutex() { return g_cfgMutex; }
Config CfgSnapshot() {
    std::lock_guard l(g_cfgMutex);
    return g_cfg;
}

std::filesystem::path ConfigPath() { return std::filesystem::path("Data/SKSE/Plugins/DragonFlight.ini"); }

bool ReloadConfigIfChanged() {
    const std::uint64_t now = ::GetTickCount64();
    if (now - g_cfgCheckTick < 1000) return false;
    g_cfgCheckTick = now;
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(ConfigPath(), ec);
    if (ec || stamp == g_cfgStamp) return false;
    LoadConfig();
    return true;
}

void LoadConfig() {
    {
        std::error_code ec;
        g_cfgStamp = std::filesystem::last_write_time(ConfigPath(), ec);
    }
    std::ifstream in(ConfigPath());
    if (!in) {
        spdlog::warn("No {} - using defaults", ConfigPath().string());
        return;
    }
    Config c{};
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto key = trim(line.substr(0, eq));
        auto val = trim(line.substr(eq + 1));
        if (const auto sc = val.find(';'); sc != std::string::npos) val = trim(val.substr(0, sc));
        bool found = false;
        for (const auto& p : g_params) {
            if (_stricmp(p.key, key.c_str()) == 0) {
                setValue(c, p, val);
                found = true;
                ++n;
                break;
            }
        }
        if (!found) spdlog::warn("INI: unknown key '{}'", key);
    }
    std::lock_guard l(g_cfgMutex);
    g_cfg = c;
    spdlog::info("Loaded {} settings from {}", n, ConfigPath().string());
}

bool SaveConfig() {
    const Config c = CfgSnapshot();
    std::ostringstream out;
    out << "; Dragon Riding Overhaul - written by the in-game panel. Every key is optional; missing keys use defaults.\n";
    const char* section = "";
    for (const auto& p : g_params) {
        if (std::string_view(section) != p.section) {
            section = p.section;
            out << "\n[" << section << "]\n";
        }
        out << "; " << p.help << "\n" << p.key << " = " << getValue(c, p) << "\n";
    }
    std::ofstream f(ConfigPath(), std::ios::trunc);
    if (!f) return false;
    f << out.str();
    spdlog::info("Saved settings to {}", ConfigPath().string());
    return true;
}

}
