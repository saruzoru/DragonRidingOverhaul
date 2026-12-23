// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include "pch.h"

namespace df {
struct Config {
    bool autoForward = true;
    float cruiseSpeed = 1900.0f;
    float boostSpeed = 3600.0f;
    float hoverMoveSpeed = 600.0f;
    float climbSpeed = 1000.0f;
    float diveSpeed = 1400.0f;
    float accelTime = 0.22f;
    float brakeTime = 0.30f;
    float verticalTime = 0.15f;
    float grip = 0.95f;
    float turnRateSlow = 4.0f;
    float turnRateFast = 2.8f;
    float turnStiffness = 11.0f;
    float turnInertia = 0.05f;
    float lookPitchFollow = 1.0f;
    float maxFlightPitchDeg = 70.0f;
    float minClearance = 350.0f;
    float groundPush = 5.0f;
    float lookAhead = 0.7f;
    bool faceCameraWhenIdle = false;
    bool avoidObstacles = true;

    float actorClearance = 260.0f;

    bool solidWorld = true;
    float solidSkin = 60.0f;

    bool hideSkySpawnNPCs = true;

    float bodyPitchScale = 0.8f;
    float maxBodyPitchDeg = 50.0f;
    float bankGravity = 1300.0f;
    float maxBankDeg = 65.0f;
    float strafeBankDeg = 12.0f;
    float bodyTime = 0.14f;
    bool pitchViaAngle = true;
    bool proceduralBank = false;
    float extraBoneBankScale = 0.6f;

    bool neckAim = false;
    float neckLookWeight = 0.85f;
    float neckAttackWeight = 1.0f;
    float neckMaxDeg = 70.0f;
    float neckTime = 0.12f;

    bool tailLag = false;
    float tailYawLag = 0.30f;
    float tailPitchLag = 0.15f;
    float tailMaxDeg = 55.0f;
    float tailStiffness = 28.0f;
    float tailDamping = 6.0f;

    float poseSmoothTime = 0.0f;
    float wingSmoothTime = 0.0f;
    bool slither = false;
    float slitherGain = 2.6f;
    float slitherTime = 0.14f;
    float slitherMaxDeg = 9.0f;
    float slitherIdleDeg = 1.2f;
    float neckRollLead = 0.5f;
    float bodyHeave = 0.0f;
    bool hideTongue = false;

    bool driveGraph = true;
    float graphTurnScale = 0.28f;
    float graphPitchScale = 0.15f;
    float flapTargetScale = 1.35f;
    bool useHoverAnimation = true;
    float hoverEnterSpeed = 380.0f;
    float hoverExitSpeed = 520.0f;
    float featherStopSpeed = 260.0f;
    bool forceCruiseState = true;
    float wingStateMinTime = 1.0f;
    float glideFlapEvery = 6.0f;

    float climbFlapRate = 1.6f;
    float graphSmoothTime = 0.15f;
    float graphSpeedCeiling = 1800.0f;

    bool graphUpdateHook = true;
    bool disableHeadTracking = true;

    bool engineHeadTrack = true;

    bool groundControl = true;
    float groundWalkSpeed = 350.0f;
    float groundRunSpeed = 750.0f;
    float groundTurnRate = 1.6f;
    float groundTurnDeltaScale = 1.0f;

    float descentSpeed = 2500.0f;
    float landHoverHeight = 260.0f;
    float fallProtectSeconds = 6.0f;

    bool manualLanding = true;
    float landApproachHeight = 1000.0f;
    bool landByDive = true;
    bool worldEdgeTurn = true;
    bool worldBorderTurn = true;
    float worldBorderBeyond = 16384.0f;
    float worldEdgeMargin = 8192.0f;
    bool noCityLanding = true;
    float cityMargin = 600.0f;

    bool knockDown = true;
    float knockMinSpeed = 700.0f;
    float knockRadius = 330.0f;
    float knockHeight = 450.0f;
    float knockForce = 9.0f;
    bool knockAllies = false;

    float knockImpactVolume = 0.06f;
    float knockHurtVolume = 0.05f;

    bool waterWake = true;
    float waterRippleStrength = 1.0f;
    float waterRippleSize = 110.0f;
    bool waterRippleAlign = true;

    bool wakeDecals = true;

    float wakeRingAlpha = 0.07f;
    float wakeFoamAlpha = 0.33f;
    float wakeAngleDeg = 8.0f;
    float wakeLife = 2.0f;
    float wakeSpacing = 70.0f;
    float wakeLineOffset = 70.0f;
    float wakeOuterAlpha = 0.03f;
    float wakeOuterAngleDeg = 16.0f;
    float wakeOuterOffset = 120.0f;
    float wakeDecalScale = 10.0f;

    bool treeShake = true;
    float treeShakeStrength = 0.74f;
    float treeShakeRadius = 2140.0f;
    float treeShakeMaxHeight = 2862.0f;
    float treeShakeMaxDeg = 6.4f;
    bool treeShakeBody = true;
    float treeShakeBodyStrength = 0.7f;
    float treeShakeBodyMaxDeg = 10.0f;
    float treeShakeGust = 0.17f;
    float wakeMaxHeight = 1500.0f;
    float waterRippleSpacing = 55.0f;
    float waterTrailScale = 1.0f;
    float waterSprayScale = 1.0f;

    bool breathSmooth = true;
    bool breathInstant = true;
    float breathPulse = 0.15f;
    float primaryBreathHoldSec = 0.20f;
    bool fireballInstant = true;
    float fireballCooldown = 0.3f;
    float breathCooldown = 0.1f;

    float meleeCooldown = 0.35f;
    float meleeHoldSec = 0.18f;
    bool meleeBiteOnPress = true;

    bool grabEnable = true;
    float grabChordSec = 0.15f;
    float grabReach = 650.0f;
    float grabMaxAngleDeg = 50.0f;
    bool grabAnyNpc = false;
    float grabCooldown = 5.0f;
    bool grabSteadyCamera = true;

    bool crimesAsRider = true;
    bool meleeChain = true;
    float meleeAnimSpeed = 1.15f;
    int shoutWordIndex = 2;
    bool aimProjectiles = true;
    float aimMaxDist = 14000.0f;
    float aimAssistDeg = 4.0f;

    float aimMinDist = 3500.0f;
    float groundAimMaxDownDeg = 10.0f;
    float projectileSpeedMult = 6.0f;
    float projectileMinSpeed = 14000.0f;
    bool projectileInheritSpeed = true;
    float breathSpeedMult = 2.5f;
    float breathMinSpeed = 3500.0f;
    bool breathNoGravity = true;
    float downBreathPitchDeg = 55.0f;
    float downBreathSpeed = 2400.0f;

    float dragonDamagePercent = 100.0f;
    bool dragonFullDamage = false;
    float breathDamageMult = 2.5f;
    float fireballDamageMult = 0.4f;
    float fireballScale = 0.6f;
    float fireballImpactScale = 0.85f;
    float meleeDamageMult = 1.25f;
    float meleeReachMult = 1.25f;

    float biteReachMult = 1.43f;
    float wingReachMult = 1.21f;
    float meleeCapsuleMaxScale = 3.0f;
    bool enableCameraShake = true;
    float attackShake = 0.5f;
    bool enableRumble = true;
    float attackRumble = 0.35f;
    float attackRumbleTime = 0.22f;

    bool hitReticle = true;
    bool killReticle = true;
    bool hitCamShake = false;
    float hitShakeDeg = 1.0f;
    bool killCamPunch = true;
    float killPunchDist = 22.0f;
    bool killFovKick = true;
    float killFovKickPct = 2.5f;
    bool killSound = true;
    int killSoundChoice = 2;
    float killSoundVolume = 0.04f;
    bool audioForceXAudio27 = false;
    bool breathSoundLoop = true;

    bool useDragonMana = false;
    float dragonManaMax = 100.0f;
    float fireballManaCost = 12.0f;
    float breathManaPerSec = 15.0f;
    float radarManaCost = 10.0f;
    float dragonManaRegenPerSec = 17.5f;
    float dragonManaRegenDelay = 0.75f;
    float manaBarX = 96.5f;
    float manaBarY = 50.0f;
    float manaBarScale = 100.0f;
    bool manaBarAlwaysShow = false;

    bool showDragonHealth = true;
    float healthBarX = 3.5f;
    float healthBarY = 50.0f;
    bool healthBarAlwaysShow = false;
    int healthBarColor = 0xB3282D;

    float airCeiling = 12000.0f;
    float airSeconds = 12.0f;
    float airDamagePerSec = 12.0f;
    float airHardCeiling = 4000.0f;
    bool airUseOxygenMeter = true;
    bool airBarBlueColor = true;
    bool airShowFallbackBar = false;
    bool airDisableInApocrypha = true;
    bool airVoice = true;
    bool blockFlightRoar = false;
    bool hideColdBreath = true;
    bool hideDragonPuffs = true;
    bool noMeleeExplosions = true;
    bool deathVoiceNear = true;
    float deathVoiceVolume = 0.97f;

    float playerVoiceVolume = 0.07f;
    float playerHurtVolume = 1.73f;
    float breathSoundVolume = 1.26f;
    float roarMinSeconds = 15.0f;
    float landedBreathConeDeg = 30.0f;

    bool breathFollowMouth = true;
    float flightBreathConeDeg = 70.0f;

    bool breathInheritMouth = true;
    bool breathEmitterOnMouth = true;
    float breathEmitForward = 10.0f;
    float breathFadeTime = 0.25f;
    bool breathSteadyHead = true;
    float breathSteadyHeadSec = 0.5f;
    int breathHeadFollowJet = 1;
    float breathHeadFollowMaxDeg = 60.0f;
    bool breathKeepAutoLoop = true;
    bool breathFixStray = true;
    float breathMouthDrop = 0.5f;
    bool breathNoHeadSmoke = true;
    bool breathHideBehindMouth = true;
    bool fireballOpenJaw = true;
    float fireballTrailLife = 1.0f;
    bool noDragonWading = true;
    bool noFastTravelRiding = true;
    bool vanillaInApocrypha = true;

    float hurtVoiceVolume = 0.62f;
    float fireballSoundVolume = 0.45f;
    float dragonMoveVolume = 1.65f;
    float dragonHurtVolume = 1.28f;

    float dragonBreatheVolume = 0.4f;
    float outOfManaVolume = 1.28f;
    float radarRoarVolume = 1.20f;
    float radarPulseVolume = 1.00f;
    float victimSoundDistance = 600.0f;
    bool breathOpenJaw = true;
    bool tongueFloored = true;
    float tongueFloorDeg = 0.0f;
    float breathJawDeg = 45.0f;

    bool firstPerson = true;
    int firstPersonKey = 0;
    int gpFirstPersonButton = 0;
    float fpEyeUp = 0.0f;
    float fpEyeForward = 6.0f;
    float fpEyeRight = 0.0f;
    bool fpLimitLook = true;
    float fpLookMaxDeg = 90.0f;
    bool fpLookStopsTurn = true;

    bool showReticle = true;
    float reticleSize = 16.0f;
    bool showHeadMarker = false;
    bool showHints = true;
    int enemyMarkerMode = 2;
    bool enemyMarkerShowNames = true;
    float enemyMarkerOpacity = 1.0f;
    float enemyRadarFadeStart = 5.0f;
    float enemyRadarFadeEnd = 9.0f;
    float radarOverlayOpacity = 0.50f;
    float radarOverlayRiseSec = 0.30f;
    float radarOverlayDurationSec = 1.50f;
    float radarFxScale = 0.45f;
    float enemyMarkerRange = 8000.0f;

    int enemyMarkerKey = 0x38;
    int gpEnemyMarkerButton = 0;
    int toggleKey = 0x44;
    int gpToggleButton = 0x0200;
    int fireballButton = 0;
    int breathButton = 1;
    int gpPrimaryButton = 0x000A;
    int gpSecondaryButton = 0x0009;
    int gpLandButton = 0;
    int targetLockMouse = 2;
    int targetLockKey = 0;
    int gpTargetLockButton = 0x0080;
    int freeLookMouse = 2;
    int freeLookKey = 0;
    int gpFreeLookButton = 0;
    float targetLockMaxDist = 18000.0f;
    float targetLockConeDeg = 22.0f;
    bool patchApocryphaHelp = true;
    bool blockVanillaInput = true;
    bool freezePlayerSMP = true;
    bool freezeRiderHair = false;

    bool gpuSmpHandOff = true;
    bool worldLockedCamera = true;
    bool update3DAfterMove = false;
    bool earlyPlace = true;
    float seatUp = 0.0f;
    float seatForward = 0.0f;
    bool calmRiderGear = false;
    bool blockIED = false;
    bool noActorCollision = true;

    bool riderLatch = true;
    bool gearCalm = true;

    bool motionFix = true;

    bool camFollow = true;
    bool renderGuard = true;
    int keepPlayer3D = 0;
    int loaderBudgetMs = 8;

    bool skyRider = true;

    float gridLead = 1.0f;
    float gridLeadMax = 6000.0f;

    float leashStart = 6000.0f;
    float leashEnd = 20000.0f;
    float leashSpeed = 1500.0f;

    bool terrainHold = false;
    float unloadedGrace = 4.0f;
    float edgeMargin = 400.0f;
    int charControllerVelocity = 1;

    bool debugLog = false;
    float perfLogSeconds = 30.0f;
    float logInterval = 0.5f;

    bool logGraphEvents = false;

    bool logProbe = false;

    bool watchdogStacks = false;

    bool holdInFrozenWorld = true;

    bool apEnable = false;
    float apMountDelay = 8.0f;
    float apTakeoffDelay = 4.0f;
    float apHeadingDeg = 90.0f;
    bool apBoost = true;
    float apFlySeconds = 40.0f;
    float apAltitude = 3000.0f;
    int apGoHome = 0;
    float apSweepDeg = 0.0f;
    float apSweepPeriod = 6.0f;
    float apAimSweepDeg = 0.0f;
    float apAimSweepPeriod = 2.5f;
    int apEnd = 0;
    int apRun = 0;
    bool apFirstPerson = false;

    int apHold = 0;
    float apAimPitchDeg = 0.0f;
    bool apGround = false;
    bool apCam = false;
    float apCamYawDeg = 90.0f;
    float apCamPitchDeg = 10.0f;
    float apCamZoom = -1.0f;
    bool frameProbe = false;
    int rtDump = 0;
    int frameTrace = 0;
};

struct ParamInfo {
    const char* key;
    const char* section;
    enum class Kind { kFloat, kBool, kInt } kind;
    std::size_t offset;
    float lo, hi;
    const char* help;
};

const std::vector<ParamInfo>& Params();

Config& Cfg();
std::mutex& CfgMutex();
Config CfgSnapshot();

void LoadConfig();

bool ReloadConfigIfChanged();
bool SaveConfig();
std::filesystem::path ConfigPath();

}
