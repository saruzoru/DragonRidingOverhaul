// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "config.h"
#include "flight.h"
#include "globals.h"
#include "hooks.h"
#include "hud.h"
#include "input.h"
#include "smp.h"
#include "sound.h"
#include "watchdog.h"

#include <ShlObj.h>
#include <stdlib.h>
#include <spdlog/sinks/basic_file_sink.h>

namespace {
void __cdecl PurecallGuard() {
    static std::atomic<int> s_logged{0};
    if (s_logged++ < 20) {
        spdlog::warn("PurecallGuard: caught _purecall on thread {} (main={}) - raising exception to unwind caller cleanly",
                     ::GetCurrentThreadId(), df::g_mainThreadId);
    }
    ::RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
}

void InstallPurecallGuard() {
    ::_set_purecall_handler(&PurecallGuard);
    if (HMODULE vc = ::GetModuleHandleW(L"VCRUNTIME140.dll")) {
        using SetPurecall_t = _purecall_handler(__cdecl*)(_purecall_handler);
        if (auto fn = reinterpret_cast<SetPurecall_t>(::GetProcAddress(vc, "_set_purecall_handler"))) {
            fn(&PurecallGuard);
        }
    }
}

void OnMessage(SKSE::MessagingInterface::Message* m) {
    if (!m) return;
    switch (m->type) {
    case SKSE::MessagingInterface::kPostLoad:
        df::hooks::RegisterSmoothCamListener();
        df::smp::ListenForHdtSmp();
        break;
    case SKSE::MessagingInterface::kPostPostLoad:
        df::hooks::ConnectExternalAPIs();
        break;
    case SKSE::MessagingInterface::kDataLoaded:
        df::hooks::ConnectExternalAPIs();
        df::Input::Get().Register();
        df::hooks::RegisterSinks();
        df::hud::Install();
        df::sound::PreloadRadarPulse();
        df::sound::PreloadKnockImpact();
        df::sound::PreloadKnockCries();
        df::watchdog::Start();
        if (::GetModuleHandleW(L"IntuitiveDragonRideControl.dll")) {
            spdlog::warn("Intuitive Dragon Ride Control is loaded: it steers the same dragon and will fight this mod.");
            RE::DebugMessageBox("Dragon Riding Overhaul: Intuitive Dragon Ride Control is active. Disable one of the two - both steer the dragon.");
        }
        break;
    case SKSE::MessagingInterface::kPreLoadGame:
        df::Flight::Get().Reset("loading a save");
        df::Input::Get().ClearAll();
        df::Flight::Get().ClearBreathReleases();
        df::Flight::Get().ClearDragonBreathe();
        break;
    case SKSE::MessagingInterface::kPostLoadGame:
    case SKSE::MessagingInterface::kNewGame:
        InstallPurecallGuard();
        df::hooks::InstallDescriptionOverride();
        df::Input::Get().ResolveBindings();
        df::smp::UnblockGearAfterLoad();
        df::Flight::Get().NoteGameLoaded();
        break;
    default:
        break;
    }
}

bool InitLog() {
    wchar_t* docs = nullptr;
    if (::SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &docs) != S_OK || !docs) {
        if (docs) ::CoTaskMemFree(docs);
        return false;
    }

    const auto dir = std::filesystem::path(docs) / "My Games" / "Skyrim Special Edition" / "SKSE";
    ::CoTaskMemFree(docs);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    df::g_logDir = dir;
    auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>((dir / "DragonFlight.log").string(), true);
    auto log = std::make_shared<spdlog::logger>("DragonFlight", sink);
    log->set_pattern("%H:%M:%S.%e [%l] %v");
    spdlog::set_default_logger(log);
    spdlog::set_level(spdlog::level::info);
    spdlog::flush_on(spdlog::level::info);
    return true;
}

}

SKSEPluginInfo(
    .Version = { 1, 8, 0, 0 },
    .Name = "DragonFlight",
    .Author = "Saruzoru",
    .StructCompatibility = SKSE::StructCompatibility::Independent,
    .RuntimeCompatibility = SKSE::VersionIndependence::AddressLibrary
)

extern "C" __declspec(dllexport) bool SKSEPlugin_Load(const SKSE::LoadInterface* a_skse) {
    if (!a_skse) return false;
    SKSE::Init(a_skse);
    if (REL::Module::IsVR()) {
        spdlog::error("Dragon Riding Overhaul: Skyrim VR is not supported.");
        return false;
    }
    df::g_pluginHandle = a_skse->GetPluginHandle();
    InitLog();
    df::g_mainThreadId = ::GetCurrentThreadId();
    spdlog::info("Dragon Riding Overhaul 1.8.0 loading (Skyrim {} [{}])",
                 a_skse->RuntimeVersion().string(), REL::Module::IsAE() ? "AE" : "SE");
    InstallPurecallGuard();

    df::LoadConfig();
    if (df::Cfg().debugLog) {
        spdlog::set_level(spdlog::level::debug);
        spdlog::flush_on(spdlog::level::debug);
    } else {
        spdlog::flush_on(spdlog::level::warn);
        spdlog::flush_every(std::chrono::seconds(5));
    }
    SKSE::AllocTrampoline(1024);
    df::hooks::Install();
    if (auto* msg = SKSE::GetMessagingInterface()) msg->RegisterListener(OnMessage);
    spdlog::info("Dragon Riding Overhaul ready");
    return true;
}
