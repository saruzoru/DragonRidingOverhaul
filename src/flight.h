// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#pragma once

#include "config.h"
#include "input.h"

#include <unordered_map>
#include <unordered_set>

namespace df {
enum class Mode { kOff, kLanded, kTakingOff, kFlying, kDescending, kLanding };
const char* ModeName(Mode m);

enum class BreathMode { kNone, kAimed, kDownward };

inline double FxClock() {
    static const double inv = [] {
        LARGE_INTEGER f;
        ::QueryPerformanceFrequency(&f);
        return 1.0 / static_cast<double>(f.QuadPart);
    }();
    LARGE_INTEGER q;
    ::QueryPerformanceCounter(&q);
    return static_cast<double>(q.QuadPart) * inv;
}

bool PlayerInApocrypha();

struct GraphVarPtrs {
    RE::hkbVariableValue* speed = nullptr;
    RE::hkbVariableValue* targetSpeed = nullptr;
    RE::hkbVariableValue* turnDelta = nullptr;
    RE::hkbVariableValue* pitchDelta = nullptr;
    RE::hkbVariableValue* hasTween = nullptr;
    RE::hkbVariableValue* tweenSpeed = nullptr;
    RE::hkbVariableValue* distToGoal = nullptr;
    RE::hkbVariableValue* direction = nullptr;
    RE::hkbVariableValue* headTracking = nullptr;
    RE::hkbVariableValue* tweenEntryDirection = nullptr;
    bool operator==(const GraphVarPtrs&) const = default;
};

struct Shared {
    RE::FormID dragonID = 0;
    bool steering = false;
    Mode mode = Mode::kOff;
    float bankRad = 0.0f;
    float bodyPitchUpRad = 0.0f;
    float yawRate = 0.0f;
    float pitchRate = 0.0f;
    bool aimValid = false;
    RE::NiPoint3 aimPoint{};
    bool aimLocked = false;
    bool hardLocked = false;
    RE::NiPoint3 lockPoint{};
    std::string lockName;
    struct NearbyEnemyHud {
        RE::NiPoint3 pos{};
        float alpha = 1.0f;
        char name[48]{};
    };
    int nearbyEnemyCount = 0;
    float nearbyEnemyAlpha = 0.0f;
    std::array<NearbyEnemyHud, 48> nearbyEnemies{};
    BreathMode breathMode = BreathMode::kNone;
    RE::NiPoint3 downAimPoint{};
    bool hovering = false;
    bool dismounting = false;
    std::uint64_t dismountTick = 0;
    bool edgeTurn = false;
    bool controlEnabled = true;
    float mana = 100.0f;
    float manaMax = 100.0f;
    bool manaEnabled = false;
    std::uint32_t manaBarColor = 0x9BC7DE;
    std::uint32_t manaFlashColor = 0xDCF0FA;
    bool manaExternal = false;
    float health = 1.0f;
    bool healthShown = false;
    bool healthExternal = false;
    std::uint32_t healthBarColor = 0xB3282D;
    float neckWeight = 0.0f;
    float speed = 0.0f;
    RE::NiPoint3 vel{};
    RE::NiPoint3 setPos{};
    float air = 1.0f;
    bool thinAir = false;
    bool waitingForTerrain = false;

    bool noseValid = false;
    RE::NiPoint3 nosePoint{};
};

class Flight {
public:
    static Flight& Get();

    void Step(RE::Actor* a_dragon);

    void Apply(RE::Actor* a_dragon, const RE::NiTransform* a_savedLocal = nullptr);

    void LockRootAfterAnim(RE::Actor* a_dragon, const RE::NiTransform* a_savedLocal = nullptr);

    void WriteGraph(RE::Actor* a_dragon);

    void OverrideGraph(const GraphVarPtrs& a_vars);
    std::atomic<int> m_graphHookCalls{0};
    std::atomic<float> m_engTurnDelta{0.0f}, m_engPitchDelta{0.0f}, m_engTargetSpeed{0.0f};

    void FallGuard(RE::PlayerCharacter* a_player);

    void LateFrame();

    void MetersTick();
    void ReleaseBreathSound(RE::BSSoundHandle& a_h, bool a_seenPlaying, double a_age, std::uint32_t a_fadeMs);
    void TickBreathReleases();
    void ClearBreathReleases();
    void ClearDragonBreathe();
    void SetLateHooked(bool a_on) { m_lateHooked = a_on; }
    bool LateHooked() const { return m_lateHooked.load(); }

    void AfterPlayerUpdate(RE::PlayerCharacter* a_player, RE::Actor* a_mount);

    void PreRender();

    void PostRender();

    bool OnPlayerSet3D(RE::NiAVObject* a_object);

    std::string PlayerStateText();
    void NoteGameLoaded();

    void TestTick(RE::PlayerCharacter* a_player, RE::Actor* a_mount);

    void SkyCellTick(RE::PlayerCharacter* a_player, RE::Actor* a_mount);

    bool GridPosition(const RE::NiPoint3& a_real, RE::NiPoint3& a_out);

    bool TestCamera(float& a_yaw, float& a_pitch, float& a_zoom) const;

    void ShakeAngles(float& a_yaw, float& a_pitch);
    void NoteFlameLaunch() { m_lastFlameTick = ::GetTickCount64(); }
    void NoteFlameUpdate() { m_lastFlameUpdateTick = ::GetTickCount64(); }
    void Reset(const char* a_why);

    static bool SendEvent(RE::Actor* a, const char* a_event);
    static bool SendingOwnEvent();

    bool AllowGraphEvent(const char* a_event, bool a_ours);
    void NoteGraphEventIn(const char* a_event, bool a_taken, bool a_ours, bool a_blocked);
    void NoteGraphEventOut(const char* a_tag, const char* a_payload);

    float AnimRate() const;

    float MeleeReachExtra() const;

    Shared GetShared();
    void SetNose(bool a_valid, const RE::NiPoint3& a_point);

    void NoteDrift(float a_units);

    bool IsRidingDragon() const { return m_dragonID != 0; }
    RE::FormID RiddenDragonID() const { return m_dragonID.load(); }

    void NoteHit(RE::Actor* a_target);

    void ReportAssault(RE::Actor* a_victim, const char* a_how);
    void NoteAggressor(RE::TESObjectREFR* a_attacker);
    void NoteKill(RE::Actor* a_victim, bool a_byUs);

    float HitFxAge() const { return static_cast<float>(FxClock() - m_hitFxAt.load()); }
    float KillFxAge() const { return static_cast<float>(FxClock() - m_killFxAt.load()); }
    float RadarOverlayAge() const { return static_cast<float>(FxClock() - m_radarOverlayAt.load()); }

    bool HitRecently(RE::FormID a_id, double a_window) const;

    void NoteVictimSound(RE::TESObjectREFR* a_ref, const char* a_sound);

    static std::string PlayCreatureDeathSound(RE::Actor* a_victim, float a_volume, bool a_hurt = false, RE::NiAVObject* a_follow = nullptr);

    enum class TestSound { kBreath, kFireball, kDeathCry, kHurtCry, kRiderBreath, kRiderHurt, kDragonMove, kDragonHurt, kOutOfMana, kRadarRoar, kKnockImpact, kKnockHurt, kDragonBreathe };
    void RequestTestSound(TestSound a_which);

    static float DragonSoundVolume(const char* a_descriptor);
    static bool PlayDragonSound(RE::Actor* a_dragon, const char* a_descriptor, float a_volume);

    void NoteDragonHurt(RE::Actor* a_dragon);

    void NoteActivatePress();

    void NoteMountActivate(RE::Actor* a_actor, const char* a_how);

    void RenderMark(int a_which);

    void NoteCameraUpdate(RE::ThirdPersonState* a_state);

    void NoteFirstPersonLookDelta(float a_dYaw, float a_dPitch, RE::ThirdPersonState* a_state);

    bool AirOnOxygenMeter() const { return m_airExternal; }
    float FlightTime() const { return m_mode == Mode::kFlying ? m_time - m_modeSince : 0.0f; }
    float LandedTime() const { return m_mode == Mode::kLanded ? m_time - m_modeSince : 0.0f; }
    bool GroundEngaged() const { return m_groundEngaged; }

    RE::NiPointer<RE::Actor> CameraDragon() const { return m_enabled && m_dragonID != 0 ? m_dragon.get() : nullptr; }

    bool FirstPerson() const { return m_firstPerson.load(); }
    bool BlockJumpSneak() const;
    bool BlockAttack() const;
    bool BlockActivate() const;
    bool BlockMovement() const;
    bool BlockShout() const;

    void ToggleControl();

    void SetControl(bool a_on, const char* a_note = nullptr);
    bool ControlEnabled() const { return m_enabled.load(); }

    bool PluginBreathLoop() const { return m_pluginBreathLoop.load(); }

    bool IsAttackingNoRoar() const;

    bool IsRadarRoaring() const { return m_time < m_radarRoarUntil.load(); }

    bool ShouldBlockTweener() const {
        const Mode m = m_mode.load();
        return m_dragonID.load() != 0 && m_enabled.load() &&
               (m == Mode::kFlying || m == Mode::kDescending || (m == Mode::kLanded && m_groundEngaged.load()));
    }

    struct AimInfo {
        RE::NiPoint3 point{};
        bool noGravity = false;
        bool downward = false;
    };
    std::optional<AimInfo> AimFor(RE::TESObjectREFR* a_shooter, bool a_isFlame);

    std::string StatusText();

    std::uint64_t LastStepTick() const { return m_lastStepTick; }
    static bool WorldFrozen();
    static bool FreeCamera();
    void ReadAim(const RE::Actor* d);
    RE::NiPoint3 LastSetPos() const { return m_pos; }

private:
    void BeginFlight(RE::Actor* d, const char* why);
    void StopSteering(Mode next, const char* why);
    void FlyStep(RE::Actor* d, float dt, const InputSnapshot& in, const Config& c, bool descend);

    RE::NiPoint3 SweepSolid(RE::Actor* d, const RE::NiPoint3& a_step, const Config& c);
    int m_solidHits = 0;
    float m_solidLost = 0.0f;
    void GroundStep(RE::Actor* d, float dt, const InputSnapshot& in, const Config& c);
    void CastInstant(RE::Actor* d, RE::TESShout* shout, const Config& c, bool quiet = false);
    void UpdateAim(RE::Actor* d, const Config& c);
    void UpdateNearbyEnemies(RE::Actor* d, RE::PlayerCharacter* player, const InputSnapshot& in, const Config& c);
    void ToggleTargetLock(RE::Actor* d, const Config& c);
    void Attacks(RE::Actor* d, float dt, const InputSnapshot& in, const Config& c, bool landed);
    void TriggerMeleeAttack(RE::Actor* d, const Config& c, bool a_bite, bool a_cancel);
    void SendMelee(RE::Actor* d, bool a_first);

    RE::Actor* FindGrabVictim(RE::Actor* d, const Config& c, std::string& a_whyNot);
    bool TryGrab(RE::Actor* d, const Config& c);
    void GrabTick(RE::Actor* d);
    void KeepUpright(RE::Actor* d);
    void ClearGrab(const char* a_why);
    bool GrabActive() const { return m_grabActive.load(); }
    void OnGraphEventOut(const char* a_tag);
    void UpdateMana(float dt, const Config& c);
    bool SpendMana(float amount, const Config& c);
    void CastShout(RE::Actor* d, RE::TESShout* shout, const Config& c, bool breath);
    void ResolveShouts(RE::Actor* d, const Config& c);
    void RequestLand(RE::Actor* d, const Config& c);
    void RequestTakeOff(RE::Actor* d);
    void CleanupMarker();
    void AllowFlying(RE::Actor* d, bool a_allow);

    bool StateFinite() const;
    void Recover(RE::Actor* d, const char* where);
    void PlaceEarly(RE::Actor* d, const Config& c);
    void ThinAir(RE::Actor* d, RE::PlayerCharacter* pl, float dt, float height, const Config& c);
    void GlueRider(RE::Actor* d, RE::PlayerCharacter* pl, const Config& c);
    void AirUI(const Config& c);
    void ManaUI(const Config& c);
    void HealthUI(const Config& c);
    void WaterStep(RE::Actor* d, float dt, const Config& c);

    void KnockStep(RE::Actor* d, const Config& c);
    void PlayKnockSounds(RE::Actor* a_victim);
    void UpdateDragonBreathe();
    RE::FormID m_breatheDragon = 0;
    std::uint32_t m_breatheSoundID = 0;
    float m_breatheApplied = -1.0f;
    double m_breatheNextAt = 0.0;
    std::unordered_map<RE::FormID, float> m_knocked;
    float m_nextKnockScan = 0.0f;
    int m_knockCount = 0;

    bool BeginApproach(RE::Actor* d, const Config& c);
    void LandStep(RE::Actor* d, float dt, const InputSnapshot& in, const Config& c);
    void CancelApproach(RE::Actor* d, const char* a_why);
    void FinishLanding(RE::Actor* d, const char* a_how);
    void VanillaLanding(RE::Actor* d, const char* a_why);

    void DismountTick(RE::Actor* d, RE::PlayerCharacter* pl);
    float m_dismountAskedAt = -1.0f, m_dismountNextTry = 0.0f;
    int m_dismountTries = 0;
    std::atomic<bool> m_dismountPending{false}, m_dismountExit{false};

    std::atomic<int> m_landPhase{0};
    std::atomic<int> m_landEvents{0};
    std::atomic<int> m_landTaken{-1};
    std::atomic<float> m_landRate{1.0f};
    std::atomic<float> m_climbRate{1.0f};
    bool m_smpRestorePending = false;
    std::uint64_t m_smpRestoreBy = 0, m_gearHoldMax = 0;
    float m_gearDevNow = 0.0f;
    RE::NiPoint3 m_landFrom{}, m_landV0{}, m_landSpot{};
    float m_landT = 0.0f, m_landDur = 2.0f, m_landPhaseSince = 0.0f, m_landSendAt = 0.0f, m_nextApproachTry = 0.0f, m_nextLandMsg = 0.0f;
    float m_diveLandT = 0.0f;
    bool m_edgeTurn = false;
    bool m_edgeBorder = false;
    RE::NiPoint2 m_edgeGoal{};
    float m_edgeTurnSince = 0.0f;
    float m_edgeRetryAt = 0.0f;
    bool m_landGlide = false, m_landForced = false;
    float m_capsuleMax = 0.0f;
    bool m_capsuleSeen = false;
    int m_dismountProbe = 0;
    float m_dismountProbeT = 0.0f;
    void ApplyCameraShake(const Config& c);
    void RestoreCameraShake();

    void FirstPersonInput(const InputSnapshot& in, const Config& c);
    bool FirstPersonView(const Config& c, RE::NiAVObject* rroot);
    void FirstPersonRestore();
    std::atomic<bool> m_firstPerson{false};
    float m_lastZoomTarget = 1.0e9f;
    RE::NiPointer<RE::NiAVObject> m_fpHead, m_fpEye;
    RE::NiAVObject* m_fpHeadRoot = nullptr;
    float m_fpHeadScale = 1.0f;
    bool m_fpShrunk = false, m_fpLogged = false;

    bool m_fpYawActive = false;
    float m_fpRelYaw = 0.0f, m_fpWorldYaw = 0.0f, m_fpPitch = 0.0f;
    float m_fpLastRawYaw = 0.0f, m_fpLastHeading = 0.0f;
    float m_fpPendingDYaw = 0.0f, m_fpPendingDPitch = 0.0f;
    bool m_fpSawHandleLook = false;
    bool m_fpCamSaved = false;
    RE::NiTransform m_fpSavedCamLocal{};
    struct SavedCamChild {
        RE::NiAVObject* node = nullptr;
        RE::NiTransform local{};
    };
    std::array<SavedCamChild, 4> m_fpSavedChildren{};
    int m_fpSavedChildCount = 0;
    bool m_fpEyeSmoothValid = false;
    float m_fpEyeHeight = 115.0f;
    RE::NiPoint3 m_fpEyeLocal{};
    bool m_fpSaddleValid = false;
    RE::NiAVObject* m_fpSaddleDragonRoot = nullptr;
    RE::NiPoint3 m_fpSaddleLocal{};
    bool m_fpClampedValid = false;
    RE::NiPoint3 m_fpClampedFwd{0.0f, 1.0f, 0.0f}, m_fpClampedPos{};
    std::atomic<std::uint64_t> m_dragonHurtRevealUntil{0};

    bool m_hoverCamValid = false;
    std::uint64_t m_hoverCamFrame = 0;
    RE::NiPoint3 m_hoverCamAnchor{};

    struct Packet {
        bool valid = false;
        RE::FormID id = 0;
        RE::NiPoint3 pos{}, vel{};
        float yaw = 0, angleX = 0;
        bool setPitch = true;

        float speed = 0, targetSpeed = 0, turnDelta = 0, pitchDelta = 0;
        RE::NiPoint3 moveDir{};
        bool hover = false;
        bool driveGraph = true, update3D = false, forceCruise = true, cruiseNudge = false;
        bool early = false;
        int ccVel = 0;
        int featherEvent = 0;
        int hoverEvent = 0;
        bool ground = false;
        bool landedCombat = false;
        float direction = 0.0f;
        bool headTrackingOff = true;
        bool headTrackingOn = false;
        RE::NiPoint3 headtrackTarget{};
        bool landing = false;
        int landEvent = 0;
    };
    Packet m_packet{};
    void WriteVars(RE::Actor* d, const Packet& p);
    std::atomic<bool> m_loggedApplyThread{false};
    std::atomic<bool> m_weGrounded{false};
    void Trace(RE::Actor* d, const Config& c, bool force);

    std::mutex m_sharedMutex;
    Shared m_shared{};

    std::atomic<RE::FormID> m_dragonID{0};
    std::atomic<Mode> m_mode{Mode::kOff};
    std::atomic<bool> m_enabled{true};
    std::atomic<bool> m_pluginBreathLoop{false};
    bool m_inApoc = false;
    bool m_apocSwitched = false;
    RE::ActorHandle m_dragon;

    RE::NiPoint3 m_pos{}, m_vel{};
    float m_yaw = 0.0f, m_yawRate = 0.0f;
    float m_bodyPitchUp = 0.0f, m_bank = 0.0f, m_pitchRate = 0.0f;
    bool m_featherStop = false;
    bool m_hovering = false;
    std::atomic<bool> m_hoverWalkHeld{false};
    float m_hoverEnteredAt = -100.0f;
    float m_hoverExitedAt = -100.0f;
    bool m_hoverRetrySent = false;

    std::atomic<float> m_graphCruiseAt{-100.0f}, m_graphHoverAt{-100.0f};
    std::atomic<bool> m_hoverStartRefused{false};
    float m_hoverWantFor = 0.0f, m_hoverExitSpeed = 0.0f, m_hoverW = 0.0f;
    float m_hoverRampAt = -100.0f, m_hoverResentAt = -100.0f;
    std::atomic<float> m_hoverAcceptedAt{-100.0f};
    float m_hoverBlockUntil = 0.0f;
    float m_lastCruiseNudge = -100.0f;
    float m_graphMaxSpeed = 0.0f;
    std::atomic<bool> m_groundEngaged{false};
    float m_groundSpeed = 0.0f;
    int m_landRetries = 0;

    RE::NiPoint3 m_prevPos{};
    bool m_prevValid = false;

    RE::NiPoint3 m_camPos{}, m_camFwd{0, 1, 0};
    RE::NiPoint3 m_freeCamOffset{};
    bool m_freeCamAim = false;
    RE::NiPoint3 m_aimPoint{};
    RE::NiPoint3 m_downAimPoint{};
    bool m_aimValid = false;
    RE::ActorHandle m_aimTarget;
    RE::ActorHandle m_lockedTarget;

    struct RadarTarget {
        RE::ActorHandle handle;
        float dist = 0.0f;
    };
    bool m_enemyToggleOn = false;
    bool m_radarActive = false;
    float m_radarStartTime = -100.0f;
    float m_radarRange = 8000.0f;
    std::atomic<float> m_radarRoarUntil{-100.0f};
    float m_radarJawUntil = -100.0f;
    std::atomic<double> m_radarOverlayAt{-1.0e9};
    std::vector<RadarTarget> m_radarTargets;
    RE::NiPointer<RE::BSTempEffectParticle> m_radarFx;
    RE::NiAVObject* m_sonarArtRoot = nullptr;
    RE::NiPointer<RE::NiAVObject> m_hubNode;

    RE::TESShout* m_ballShout = nullptr;
    RE::TESShout* m_breathShout = nullptr;
    float m_nextBall = 0.0f, m_nextBreath = 0.0f, m_nextMelee = 0.0f;
    int m_meleeCycle = 0;
    int m_meleeDirHint = 0;
    const char* m_pendingMelee = nullptr;
    float m_pendingMeleeUntil = 0.0f;
    float m_nextMeleeRetry = 0.0f;
    float m_meleePauseWalkUntil = 0.0f;

    float m_lastPrimaryPressAt = -100.0f, m_lastSecPressAt = -100.0f;
    std::atomic<bool> m_grabActive{false};
    int m_grabPhase = 0;
    bool m_grabSeenRunning = false;
    bool m_grabSyncedBefore = false;
    float m_grabStartAt = 0.0f, m_grabAskAt = 0.0f, m_grabTakenAt = 0.0f, m_nextGrab = 0.0f;
    RE::ActorHandle m_grabVictim;
    std::atomic<std::uint64_t> m_grabEventUntilTick{0};
    std::atomic<bool> m_lateHooked{false};
    std::atomic<std::uint64_t> m_roarStartTick{0};
    struct ReleaseLater {
        RE::BSSoundHandle h;
        double startedAt;
        std::uint32_t fadeMs;
    };
    std::mutex m_releaseMutex;
    std::vector<ReleaseLater> m_releaseLater;
    std::uint32_t m_casterSoundsStopped[64]{};
    int m_casterSoundsStoppedAt = 0;
    std::atomic<std::uint64_t> m_ownShoutUntilTick{0};

    std::mutex m_crimeMutex;
    std::unordered_map<RE::FormID, std::uint64_t> m_crimeReported, m_crimeAggressors;
    float m_lastEquipKick = -10.0f;
    bool m_landedEquipSent = false;
    bool m_landedDismounting = false;
    bool m_breathing = false;
    BreathMode m_breathMode = BreathMode::kNone;
    BreathMode m_lastBreathMode = BreathMode::kNone;
    std::atomic<float> m_noRoarUntil{-100.0f};
    std::atomic<bool> m_breathOrBallActive{false};
    bool m_primaryDown = false;
    float m_primaryDownAt = 0.0f;
    bool m_primaryBreathActive = false;
    bool m_downBreathActive = false;
    bool m_attackLanded = false;
    float m_meleeWantedUntil = 0.0f;

    int m_meleeWant = 0;
    bool m_secDown = false, m_secHold = false, m_secSwitch = false;
    float m_secDownAt = 0.0f;
    bool m_pendingCancel = false, m_pendingIsBite = false, m_meleeIsBite = false;
    std::atomic<bool> m_meleeActive{false};
    std::atomic<int> m_meleeHits{0};
    std::atomic<int> m_meleeKind{0};
    std::atomic<std::uint64_t> m_meleeStartTick{0}, m_meleeHitTick{0};
    bool m_manaDepletedLock = false;

    void NoteOutOfMana(RE::Actor* d, const Config& c);
    float m_mana = 100.0f;
    float m_lastManaSpend = -100.0f;
    double m_nextOutOfManaSoundAt = 0.0;
    bool m_primaryManaRejected = false;
    bool m_downBreathManaRejected = false;
    bool m_manaFlashPending = false;
    std::atomic<bool> m_manaExternal{false};
    RE::GFxMovieView* m_manaMovie = nullptr;
    bool m_manaClipReady = false;
    bool m_manaClipFailed = false;
    float m_manaEmptyFrame = 100.0f;
    float m_manaFullFrame = 1.0f;
    float m_manaUiAlpha = 0.0f;
    std::uint32_t m_manaBarColor = 0x9BC7DE;
    std::uint32_t m_manaFlashColor = 0xDCF0FA;

    float m_waterRippleTimer = 0.0f;
    float m_waterSplashCooldown = 0.0f;
    float m_wakeDist = 0.0f, m_sprayDist = 0.0f, m_nextWaterSound = 0.0f, m_trailDist = 0.0f;
    int m_trailN = 0;
    float m_decalDist = 0.0f;
    int m_sprayN = 0;
    bool m_wasNearWater = false;

    bool m_manualTouchdownSent = false;
    float m_manualTouchdownTimer = 0.0f;

    bool m_camShaken = false;
    RE::NiTransform m_savedCamLocal{};
    float m_nextAirBreathVoice = 0.0f, m_nextAirHurtVoice = 0.0f;
    bool m_airHurtVoicing = false;

    void HideColdBreath(RE::NiAVObject* a_droot);
    std::vector<RE::NiPointer<RE::NiAVObject>> m_breathNodes;
    RE::NiAVObject* m_breathRoot = nullptr;
    std::uint64_t m_breathScanAt = 0;
    bool m_breathLogged = false;
    void ScanDragonEffects(RE::Actor* d, const Config& c);
    std::atomic<float> m_lastRoarAt{-1000.0f};

public:
    enum class CaptureFallback { kNone, kSayDeath, kRaceDeathSound, kSayHit, kRaceHurtSound };

private:
    struct VoiceCapture {
        RE::FormID id = 0;
        float volume = 1.0f;
        double until = 0.0, fallbackAt = 0.0;
        CaptureFallback fallback = CaptureFallback::kNone;
        bool any = false;
        std::uint32_t moved[2]{0, 0};
        double lastMovedAt = -1e9;
        double lastFallbackAt = -1e9;
        double minGap = 0.0;
        int spot = -1;
    };
    std::vector<VoiceCapture> m_voiceCaptures;
    std::mutex m_voiceMutex;
    void UpdateVoiceCaptures();

    int m_breathingAudio = 0;
    bool m_breathingTried = false;
    static int BreathingVariant(RE::PlayerCharacter* pl);

    void OpenJawForBreath(RE::NiAVObject* a_droot, float a_dt, const Config& c);
    void RestoreJaw();

    void SteadyHeadForBreath(RE::NiAVObject* a_droot, float a_dt, const Config& c);
    void RestoreSteadyHead();
    struct SteadyBone {
        RE::NiPointer<RE::NiAVObject> node;
        RE::NiMatrix3 anim{};
        bool moved = false;
    };
    std::array<SteadyBone, 3> m_steady{};
    RE::NiPointer<RE::NiAVObject> m_steadyRoot, m_steadyBody;
    float m_steadyQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float m_steadyHold = 0.0f;
    float m_headAimW = 0.0f;
    RE::NiPoint3 m_headAimDir{};
    bool m_steadyInit = false, m_steadyLogged = false;
    RE::NiPointer<RE::NiAVObject> m_jaw, m_jawHead, m_jawMag;
    RE::NiPointer<RE::NiAVObject> m_jawRoot;
    RE::NiMatrix3 m_jawRest{};
    RE::NiPointer<RE::NiAVObject> m_tongue1, m_tongue2;
    RE::NiMatrix3 m_tongueRest1{}, m_tongueRest2{};
    bool m_tongueMoved = false;

    std::vector<std::pair<RE::BSFixedString, RE::NiPointer<RE::NiAVObject>>> m_mouthBones;
    std::vector<std::pair<RE::NiPointer<RE::NiAVObject>, RE::NiPointer<RE::NiAVObject>>> m_boneCopies;
    std::vector<const void*> m_skinSeen;
    float m_skinScanAt = -100.0f;
    bool m_tongueCopyLogged = false;
    void FindTongueSkinBones(RE::NiAVObject* a_droot);
    void ScanMouthSkins(RE::NiAVObject* a_droot);
    void TongueOnJaw(RE::NiAVObject* a_droot, const Config& c);

    struct LeafTransform {
        RE::NiPointer<RE::NiSkinInstance> skin;
        std::uint32_t index = 0;
        RE::NiPointer<RE::NiAVObject> bone;
        RE::NiTransform saved{};
        bool written = false;
    };
    std::vector<LeafTransform> m_leafTransforms;
    int m_leafLogs = 0;
    void MatchMouthLeafTransforms(RE::NiAVObject* a_droot);
    bool m_jawMoved = false, m_jawLogged = false;
    float m_jawOpen = 0.0f;
    float m_ballJawUntil = -100.0f;

    float m_breathStopAt = -1.0f;
    bool m_breathStopShout = false, m_breathStopInstant = false;
    RE::ActorHandle m_breathStopActor;
    void StopBreathCaster(const char* a_why);

public:

    void CaptureVoice(RE::Actor* a_actor, float a_volume, double a_seconds, CaptureFallback a_fallback, double a_minGap = 0.0);

private:
    std::uint64_t m_effectScanAt = 0;
    std::vector<RE::NiPointer<RE::NiAVObject>> m_hiddenEffects;
    std::unordered_set<std::string> m_effectsSeen;

    std::atomic<float> m_roarProbeUntil{-100.0f};
    std::atomic<bool> m_roarSeenReset{false};
    std::unordered_set<const void*> m_roarSeen;
    double m_breathSoundAt = 0.0;
    int m_breathSoundStartsLogged = 0;

    void BreathSoundTick(RE::Actor* d, const Config& c);
    void BreathSoundStop();

    RE::BGSSoundDescriptorForm* m_testBreathLoop = nullptr;
    RE::BGSSoundDescriptorForm* m_testFireball = nullptr;
    std::vector<RE::BSSoundHandle> m_testHandles;
    double m_testStopAt = 0.0;
    int m_testAudio = 0;
    double m_testAudioStopAt = 0.0;

    RE::BGSSoundDescriptor* m_testCatDesc = nullptr;
    RE::BGSSoundCategory* m_testCatSaved = nullptr;
    double m_testCatRestoreAt = 0.0;
    void RestoreTestCategory();
    void PlayTestSound(TestSound a_which);
    void TickTestSounds();
    RE::BSSoundHandle m_breathSound{};
    RE::BSSoundHandle m_breathSoundExtra[3]{};
    int m_breathSoundCopies = 1;
    bool m_breathSoundSeen = false;
    float m_breathSoundVol = -1.0f;
    RE::BGSSoundDescriptorForm* m_breathSoundForm = nullptr;
    bool m_breathSoundWarned = false, m_breathSoundLogged = false;
    int m_breathSoundStarts = 0;
    std::unordered_map<RE::FormID, double> m_killedAt;

    std::atomic<double> m_hitFxAt{-1.0e9}, m_killFxAt{-1.0e9};
    mutable std::mutex m_fxMutex;
    std::unordered_map<RE::FormID, double> m_recentHits;
    RE::FormID m_lastKillID = 0;
    RE::NiPoint3 m_killFrom{};
    float m_hitRollSign = 1.0f;
    bool m_fovKicked = false;
    RE::NiFrustum m_savedFrustum{};
    bool m_airColorSet = false;

    int m_pending = 0;
    float m_pendingSince = 0.0f, m_castNotBefore = 0.0f;
    int m_pendingTries = 0;
    int m_lastCastKind = 0;
    std::atomic<int> m_castResult{-1};
    float m_breathEnd = 0.0f;
    float m_attackFocusUntil = 0.0f;

    RE::ObjectRefHandle m_marker;
    float m_fallGuard = 0.0f;
    float m_nextGroundWarn = 0.0f;
    float m_nextLandRefuseLog = 0.0f;
    float m_modeSince = 0.0f;

    float m_time = 0.0f;
    float m_lastDt = 0.0f;
    float m_nextTrace = 0.0f;
    std::atomic<float> m_maxDrift{0.0f};
    bool m_loggedThread = false;
    std::atomic<std::uint64_t> m_lastStepTick{0};
    int m_nanCount = 0;
    float m_nextNanLog = 0.0f;
    bool m_earlyPlaced = false;
    std::atomic<int> m_mainCellMoves{0}, m_workerCellSkips{0};

    std::atomic<bool> m_cellMovePending{false};
    std::atomic<int> m_cellMoves{0}, m_cellNotLoaded{0};
    std::atomic<float> m_lastCellMove{-100.0f};
    bool m_edgeLogged = false;
    float m_edgeHold = 0.0f;
    bool m_edgeGuardOff = false;
    std::atomic<bool> m_cellSyncBroken{false};

    enum class Wing { kGlide, kFlap, kFeather };
    Wing m_wing = Wing::kGlide;
    float m_wingSince = 0.0f, m_flapBurstUntil = 0.0f;
    float m_gTurn = 0.0f, m_gPitch = 0.0f;

    float m_air = 1.0f;
    bool m_thinAir = false, m_airWarned = false;
    std::atomic<bool> m_airExternal{false};
    bool m_airShown = false, m_airMenuLogged = false;
    bool m_frozenLogged = false;
    float m_airFlashAt = 0.0f;

    struct Seat {
        RE::NiAVObject* dragonRoot = nullptr;
        RE::NiAVObject* riderRoot = nullptr;
        RE::NiPointer<RE::NiAVObject> saddle, jaw, tongue;

        bool lateValid = false;
        RE::NiPoint3 lateRider{}, lateSaddle{};
        float lateTongue = 0.0f;

        std::vector<std::pair<RE::NiPointer<RE::NiAVObject>, RE::NiTransform>> gear;

        struct Probe {
            RE::NiPointer<RE::NiAVObject> n;
            RE::NiTransform prev{};
            float dPos = 0.0f, dRot = 0.0f;
            int writes = 0;
        };
        std::vector<Probe> probe;
        float probeT = 0.0f;
        bool probeDone = false;
    };
    Seat m_seat{};
    std::atomic<int> m_glued{0};
    std::atomic<float> m_glueMax{0.0f};
    float m_postRider = 0.0f, m_postSaddle = 0.0f, m_postGap = 0.0f, m_postTongue = 0.0f, m_lateTongueMax = 0.0f;
    float m_edgeDist = -1.0f;
    bool m_noCellLogged = false;
    bool m_ccFlagSet = false;
    std::atomic<int> m_skyCellFixes{0};

    struct LateSeat {
        bool valid = false;
        std::uint64_t frame = 0;
        RE::NiAVObject* dragonRoot = nullptr;
        RE::NiAVObject* riderRoot = nullptr;
        RE::NiPointer<RE::NiAVObject> saddle;
        RE::NiTransform S{}, R{};
    };
    LateSeat m_lateSeat{};
    std::uint64_t m_frameNo = 0;

    struct SeatProbe {
        int n = 0, latched = 0;
        float gapMax = 0.0f, gapSum = 0.0f;
        float rotMax = 0.0f;
        float afterPlayerGap = 0.0f;
        float saddleSincePlayer = 0.0f;
        float saddleInDraw = 0.0f, riderInDraw = 0.0f;
        float saddleAfterDraw = 0.0f;
        float lateGap = 0.0f;
    };
    SeatProbe m_probe{};
    bool m_preValid = false, m_afterPlValid = false;
    RE::NiPoint3 m_preS{}, m_preR{}, m_afterPlS{}, m_afterPlR{};
    RE::NiPointer<RE::NiAVObject> m_saddleNode;
    RE::TESFaction* m_wetIgnoreFaction = nullptr;
    RE::ActorHandle m_wetIgnoreDragon;
    RE::NiPointer<RE::NiAVObject> m_saddleRoot;
    RE::NiAVObject* SaddleOf(RE::NiAVObject* a_dragonRoot);

    struct Gear {
        RE::NiPointer<RE::NiAVObject> node;
        std::string name;
        RE::NiTransform rest{}, last{};
        bool haveRest = false, settled = false;
        int stable = 0;
    };
    std::vector<Gear> m_gearNodes;

    struct GearRest {
        RE::NiTransform rest{};
        bool settled = false;
    };
    std::unordered_map<std::string, GearRest> m_gearRest;
    RE::NiAVObject* m_gearRoot = nullptr;
    std::uint64_t m_gearScanTick = 0;
    RE::NiPoint3 m_gearLastPos{};
    int m_gearHeld = 0, m_gearKnown = 0;
    float m_gearDevMax = 0.0f;
    bool m_gearLogged = false;
    void GearTick(RE::PlayerCharacter* pl, RE::NiAVObject* rroot, const Config& c, bool riding, float a_weight = 1.0f);

    struct Drawn {
        RE::NiAVObject* node = nullptr;
        RE::NiTransform world{};
        RE::NiTransform local{};
        RE::NiPoint3 prevT{};
    };
    std::vector<Drawn> m_drawnRider, m_drawnDragon, m_drawnCam;
    RE::NiAVObject* m_drawnRiderRoot = nullptr;
    RE::NiAVObject* m_drawnCamRoot = nullptr;
    std::uint64_t m_drawnFrame = 0;

    struct Mark {
        float saddle = 0.0f, rider = 0.0f;
        int prevChanged = 0, worldChanged = 0, checked = 0;
        float prevWorst = 0.0f;
    };
    Mark m_marks[3]{};
    bool m_scrValid = false, m_preCamValid = false, m_prevW2CValid = false, m_rtFlush = false;
    std::uint64_t m_scrFrame = 0;
    float m_scrX = 0.0f, m_scrY = 0.0f;
    RE::NiPoint3 m_camRel{}, m_preCam{};
    float m_scrStepSum = 0.0f, m_scrStepMax = 0.0f, m_camRelStepSum = 0.0f, m_camRelStepMax = 0.0f, m_camMovedAfterPre = 0.0f;
    int m_scrN = 0;
    struct Cen {
        int n = 0;
        float pos = 0.0f, rot = 0.0f;
    };
    std::unordered_map<std::string, Cen> m_census;
    int m_censusBones = 0;
    int m_rtDumpSeen = -1, m_rtDumpLeft = 0, m_rtDumpRun = 0;
    float m_prevW2C[4][4]{};
    std::string DrawnListing(RE::NiAVObject* rroot, RE::NiAVObject* droot, RE::NiAVObject* saddle);

    RE::NiPoint3 m_camSeenTgt{}, m_camSeenD{}, m_camSeenU{};
    bool m_camSeenEarly = false, m_camSeenValid = false;
    std::uint64_t m_camSeenFrame = 0;
    std::string m_camSeenName;
    RE::NiPointer<RE::NiAVObject> m_camSeenObj;
    RE::NiPointer<RE::NiAVObject> m_camObjRoot;
    float m_camShiftMax = 0.0f, m_camShiftSum = 0.0f, m_lastFrameMs = 0.0f;
    int m_camShiftN = 0;
    bool FollowCamera(const Config& c);

    void SteadyGrabCamera(const Config& c, bool a_fp, bool a_followed, RE::NiAVObject* droot, RE::NiAVObject* rroot);
    RE::NiPoint3 m_grabCamOff{};
    bool m_grabCamOffValid = false;
    const RE::NiAVObject* m_grabCamRoot = nullptr;
    int m_grabCamKind = 0;
    float m_grabCamW = 0.0f;
    float m_grabCamCorrMax = 0.0f;

    struct MountRow {
        float t = 0.0f;
        float devDeg = -1.0f;
        float relPre = -1.0f;
        float relDraw = -1.0f;
        float worldStep = 0.0f;
        int camState = -1, sit = 0, held = 0;
        bool mount = false;
        std::string parent;
    };
    std::vector<MountRow> m_mountRows;
    std::uint64_t m_mountProbeStart = 0;
    RE::NiAVObject* m_mountProbeRoot = nullptr;
    RE::NiPointer<RE::NiAVObject> m_mpMov, m_mpBack, m_mpSpine;
    RE::NiPoint3 m_mpLastPos{};
    float m_mpOnFoot = -1.0f;
    void DumpMountTrace();
    struct TraceRow {
        float ms = 0.0f, dt = 0.0f;
        bool early = false, camEarly = false;
        int camLag = 0, stateId = -1;
        RE::NiPoint3 cam{}, camRoot{}, tgt{}, tpsT{}, U{}, L{}, S{}, D{}, actor{}, player{}, camD{}, camU{}, camTgt{}, shift{};
        float zoom = 0.0f;
    };
    std::vector<TraceRow> m_ftRows;
    int m_ftSeen = -1, m_ftLeft = 0;
    void DumpFrameTrace();
    int m_prevStamped = 0, m_prevOff = 0, m_gearDirtyAfterDraw = 0;
    float m_prevOffMax = 0.0f;
    void StampDrawn(RE::NiAVObject* root, std::vector<Drawn>& store, bool apply);

    RE::TESObjectCELL* m_watchCell = nullptr;
    bool m_watchHad3D = true, m_watchInit = false;
    std::int32_t m_gridX = 0, m_gridY = 0, m_queuedX = 0, m_queuedY = 0;
    std::uint64_t m_queuedTick = 0;
    std::int32_t m_lastLeadCellX = 0x7FFFFFFF, m_lastLeadCellY = 0x7FFFFFFF;
    float m_gridSwitchT = -100.0f;
    std::int32_t m_prevLeadCellX = 0x7FFFFFFF, m_prevLeadCellY = 0x7FFFFFFF;
    float m_gridStraight = 1.0f;
    void WatchPlayer(RE::PlayerCharacter* pl, bool riding);
    int m_savedLoaderBudget = -1;
    void LoaderBudget(bool riding, const Config& c);

    bool m_inSky = false, m_skyInfoLogged = false;
    std::uint64_t m_skySince = 0;
    int m_skyMoves = 0, m_gridLeads = 0;
    RE::NiPoint3 m_gridGiven{}, m_gridEngine{};
    std::atomic<std::uint64_t> m_gearHoldUntil{0};
    float m_outDist = 0.0f;
    float m_frameMsMax = 0.0f;
    std::int64_t m_lastFrameQpc = 0;
    float BeyondLoadedArea(const RE::NiPoint3& p) const;

    bool m_freeLookActive = false;
    float m_freeLookYaw = 0.0f;
    float m_freeLookPitch = 0.0f;
    RE::NiPoint3 m_freeLookAimDir{0.0f, 1.0f, 0.0f};

    struct HiddenFaller {
        RE::ActorHandle handle;
        float since = 0.0f;
    };
    std::vector<HiddenFaller> m_hiddenFallers;
    float m_nextFallerScan = 0.0f;
    int m_fallersHidden = 0, m_fallersShown = 0;
    void UpdateSkyFallers(RE::Actor* d, const Config& c);
    void RestoreSkyFallers();

    std::uint64_t m_loadTick = 0, m_apNextTry = 0;
    int m_apTries = 0;
    float m_mountTime = 0.0f, m_apNextJump = 0.0f, m_apLegStart = 0.0f;
    bool m_apDone = false, m_apNotified = false;
    int m_apRunSeen = 0;
    RE::NiPoint3 m_apHome{};
    void AutoInput(InputSnapshot& in, const Config& c);
    bool m_apPrimPrev = false, m_apSecPrev = false, m_apActPrev = false, m_apJumpPrev = false, m_apTapPrev = false, m_apLockPrev = false;
    int m_apTapFrames = 0, m_apTap2Frames = 0;
    bool m_apTap2Prev = false;
    std::atomic<bool> m_skyLogged{false};
    float m_unloadedT = 0.0f, m_lastFloorZ = -1.0e9f;
    std::atomic<std::uint64_t> m_shakeUntilTick{0}, m_lastFlameTick{0}, m_lastFlameUpdateTick{0};
    std::atomic<float> m_shakeAmp{0.0f};
    float m_nextBreathPulse = 0.0f;
    std::uint64_t m_breathHoldTick = 0;
    int m_breathPulses = 0;
    bool m_instantBreathBroken = false, m_breathHeldPrev = false, m_ballQueued = false;
    float m_rumbleUntil = 0.0f;
    bool m_rumbling = false;
    void AttackFeedback(const Config& c, float shakeMult = 1.0f);

    std::vector<RE::NiAVObject*> m_dragonNodes;
    int m_offLate = 0, m_offStart = 0;
    float m_offLateMax = 0.0f, m_offStartMax = 0.0f;
    bool m_offLogged = false;
    void CountOffBones(RE::Actor* d, int& n, float& worst, bool log, const Config& c);
};

}
