// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "frame.h"

#include "config.h"
#include "detour.h"
#include "flight.h"
#include "globals.h"

namespace df::frame {
namespace {
std::atomic<int> g_skipRow{0}, g_skipTotal{0};

std::string ModOff(std::uintptr_t a) {
    HMODULE m = nullptr;
    if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             reinterpret_cast<LPCWSTR>(a), &m) && m) {
        wchar_t buf[MAX_PATH]{};
        ::GetModuleFileNameW(m, buf, MAX_PATH);
        return std::format("{}+{:X}", std::filesystem::path(buf).filename().string(), a - reinterpret_cast<std::uintptr_t>(m));
    }
    return std::format("{:X}", a);
}

std::uintptr_t EventManager() {
    static const REL::Relocation<std::uintptr_t*> mgrPtr{RELOCATION_ID(516849, 403108)};
    return *mgrPtr.get();
}

HANDLE SyncEventRaw(std::uintptr_t mgr, int a_ctx, int a_idx) {
    __try {
        if (!mgr) return nullptr;
        const std::uintptr_t tbl = *reinterpret_cast<const std::uintptr_t*>(mgr + 8);
        const std::uint32_t nCtx = *reinterpret_cast<const std::uint32_t*>(mgr + 0x10);
        if (!tbl || static_cast<std::uint32_t>(a_ctx) >= nCtx) return nullptr;
        const std::uintptr_t ctx = *reinterpret_cast<const std::uintptr_t*>(tbl + static_cast<std::uintptr_t>(a_ctx) * 8);
        if (!ctx) return nullptr;
        const std::uintptr_t arr = *reinterpret_cast<const std::uintptr_t*>(ctx);
        const std::uint32_t n = *reinterpret_cast<const std::uint32_t*>(ctx + 8);
        if (!arr || static_cast<std::uint32_t>(a_idx) >= n) return nullptr;
        return *reinterpret_cast<const HANDLE*>(arr + static_cast<std::uintptr_t>(a_idx) * 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

HANDLE SyncEvent(int a_ctx, int a_idx) { return SyncEventRaw(EventManager(), a_ctx, a_idx); }

int EventState(HANDLE h) {
    using NtQueryEvent_t = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    static const auto query = reinterpret_cast<NtQueryEvent_t>(::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtQueryEvent"));
    if (!h || !query) return -1;
    struct {
        int type;
        LONG state;
    } info{};
    return query(h, 0, &info, sizeof(info), nullptr) >= 0 ? (info.state ? 1 : 0) : -1;
}

bool PipelineActive() {
    static const REL::Relocation<std::uintptr_t*> srvPtr{RELOCATION_ID(516848, 403107)};
    const std::uintptr_t srv = *srvPtr.get();
    return srv && *reinterpret_cast<const std::uint32_t*>(srv + 0x6C) == 1;
}

bool FreezeFrameMenu() {
    auto* ui = RE::UI::GetSingleton();
    if (!ui) return false;
    for (const auto& m : ui->menuStack) {
        if (m && m->menuFlags.any(RE::UI_MENU_FLAGS::kFreezeFrameBackground)) return true;
    }
    return false;
}

struct Pre {
    bool active = false, freeze = false, has3D = true;
};
Pre g_pre{};
std::uint64_t g_lastSkipLog = 0;

REL::Relocation<std::uintptr_t (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t)> g_renderOrig;

std::uintptr_t RenderThunk(std::uintptr_t a, std::uintptr_t b, std::uintptr_t c, std::uintptr_t e) {
    auto& f = Flight::Get();
    auto* pl = RE::PlayerCharacter::GetSingleton();
    g_pre.active = PipelineActive();
    g_pre.freeze = FreezeFrameMenu();
    f.PreRender();
    g_pre.has3D = pl && pl->Get3D() != nullptr;

    const std::uintptr_t r = g_renderOrig(a, b, c, e);

    f.PostRender();
    if (!f.LateHooked()) f.MetersTick();
    if (g_pre.active && !g_pre.freeze) {
        const HANDLE e5 = SyncEvent(1, 5);
        const int st = EventState(e5);
        if (st == 0) {
            const int row = ++g_skipRow;
            ++g_skipTotal;
            const bool guard = Cfg().renderGuard;
            const std::uint64_t now = ::GetTickCount64();
            if (row == 1 || now - g_lastSkipLog > 1000) {
                g_lastSkipLog = now;
                spdlog::error("WORLD NOT DRAWN (frame {} in a row, {} in all): player 3D {} before the draw - {} | {}", row,
                              g_skipTotal.load(), g_pre.has3D ? "PRESENT (unexpected: some other reason)" : "MISSING",
                              guard ? "event 5 signalled, the game goes on" : "renderGuard is off: the game freezes here", f.PlayerStateText());
            }
            if (guard && e5) ::SetEvent(e5);
        } else if (st == 1 && g_skipRow.load() != 0) {
            spdlog::info("World drawn again after {} skipped frame(s) | {}", g_skipRow.load(), f.PlayerStateText());
            g_skipRow = 0;
        }
    }
    return r;
}

REL::Relocation<std::uintptr_t (*)(RE::TES*, const RE::NiPoint3*, std::uintptr_t, std::uintptr_t)> g_gridOrig;
std::uintptr_t GridThunk(RE::TES* tes, const RE::NiPoint3* pos, std::uintptr_t flag, std::uintptr_t e) {
    RE::NiPoint3 edge;
    if (pos && Flight::Get().GridPosition(*pos, edge)) return g_gridOrig(tes, &edge, flag, e);
    return g_gridOrig(tes, pos, flag, e);
}

REL::Relocation<void (*)(RE::TESObjectLAND*)> g_landLodOrig;
std::atomic<int> g_landSkips{0};
void LandLodThunk(RE::TESObjectLAND* land) {
    if (land && land->loadedData) {
        for (int i = 0; i < 4; ++i) {
            auto* mesh = land->loadedData->mesh[i];
            if (!mesh) continue;
            const auto& ch = mesh->GetChildren();
            if (ch.size() == 0 || ch.free_idx() == 0 || !ch[0]) {
                const int n = ++g_landSkips;
                if (n <= 10 || n % 200 == 0)
                    spdlog::warn("Terrain texture update: land {:08X} quad {} has no geometry yet - left out; {} so far",
                                 land->GetFormID(), i, n);
                return;
            }
        }
    }
    g_landLodOrig(land);
}

REL::Relocation<void (*)(RE::TESObjectCELL*, std::uint8_t)> g_cellWaterOrig;
std::uintptr_t g_imgLo = 0, g_imgHi = 0;
std::atomic<int> g_cellWaterDrops{0};
bool VtableOf(const void* obj, std::uintptr_t* out) {
    __try {
        *out = *reinterpret_cast<const std::uintptr_t*>(obj);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void CellWaterThunk(RE::TESObjectCELL* cell, std::uint8_t flag) {
    g_cellWaterOrig(cell, flag);
    if (!cell || g_imgLo == 0) return;
    auto* ld = reinterpret_cast<std::uint8_t*>(cell->GetRuntimeData().loadedData);
    if (!ld) return;
    void** slot = reinterpret_cast<void**>(ld + 0x28);
    if (!*slot) return;
    std::uintptr_t vt = 0;
    const bool readable = VtableOf(*slot, &vt);
    if (readable && vt >= g_imgLo && vt < g_imgHi) return;
    const int n = ++g_cellWaterDrops;
    spdlog::warn("Cell detach: cell {:08X} has a water node that is no longer alive (object {:p}, vtable {:#x}{}) - pointer dropped; {} so far",
                 cell->GetFormID(), *slot, vt, readable ? "" : ", not readable", n);
    *slot = nullptr;
}

REL::Relocation<void (*)(RE::PlayerCharacter*, RE::NiAVObject*, bool)> g_set3D;
REL::Relocation<void (*)(RE::PlayerCharacter*)> g_release3D;
REL::Relocation<RE::NiAVObject* (*)(RE::PlayerCharacter*, bool)> g_load3D;
std::atomic<int> g_set3DLogs{0};

void Set3D(RE::PlayerCharacter* pl, RE::NiAVObject* obj, bool queue) {
    auto& f = Flight::Get();
    const bool riding = f.IsRidingDragon();
    if (riding || !obj) {
        if (g_set3DLogs++ < 40) {
            spdlog::warn("Player Set3D({}, queue={}) on thread {}{} | {}\n    stack: {}", obj ? "new 3D" : "NULL", queue, ::GetCurrentThreadId(),
                         ::GetCurrentThreadId() == g_mainThreadId ? " (main)" : "", f.PlayerStateText(), StackText(1, 22));
        }
    }
    if (!f.OnPlayerSet3D(obj)) {
        spdlog::warn("Player Set3D(NULL) REFUSED while riding (keepPlayer3D)");
        return;
    }
    g_set3D(pl, obj, queue);
}

void Release3D(RE::PlayerCharacter* pl) {
    auto& f = Flight::Get();
    if (f.IsRidingDragon() && g_set3DLogs++ < 40)
        spdlog::warn("Player Release3DRelatedData on thread {} | {}\n    stack: {}", ::GetCurrentThreadId(), f.PlayerStateText(), StackText(1, 22));
    g_release3D(pl);
}

RE::NiAVObject* Load3D(RE::PlayerCharacter* pl, bool background) {
    auto& f = Flight::Get();
    const bool log = f.IsRidingDragon() && g_set3DLogs++ < 40;
    if (log) spdlog::warn("Player Load3D(background={}) on thread {} | {}\n    stack: {}", background, ::GetCurrentThreadId(), f.PlayerStateText(), StackText(1, 22));
    auto* r = g_load3D(pl, background);
    if (log) spdlog::warn("Player Load3D -> {}", r ? "3D" : "null");
    return r;
}

}

std::string StackText(int a_skip, int a_max) {
    void* frames[40]{};
    const USHORT n = ::RtlCaptureStackBackTrace(static_cast<ULONG>(a_skip + 1), static_cast<ULONG>(std::min(a_max, 40)), frames, nullptr);
    std::string s;
    for (USHORT i = 0; i < n; ++i) {
        if (i) s += " < ";
        s += ModOff(reinterpret_cast<std::uintptr_t>(frames[i]));
    }
    return s;
}

int SkippedInARow() { return g_skipRow.load(); }
int SkippedTotal() { return g_skipTotal.load(); }

void Install() {
    {
        const REL::Relocation<std::uintptr_t> upd{RELOCATION_ID(35565, 36564)};
        const REL::Relocation<std::uintptr_t> draw{RELOCATION_ID(35556, 36555)};
        const std::uintptr_t site = FindCallTo(upd.address(), 0x1400, draw.address(), REL::Module::IsAE() ? 0xA97 : -1);
        if (site != 0) {
            g_renderOrig = SKSE::GetTrampoline().write_call<5>(site, RenderThunk);
            spdlog::info("Frame hook installed (Main::Update+{:#x}, the call that draws the frame): rider seat, gear hold, world-draw guard",
                         site - upd.address());
        } else {
            spdlog::error("Frame hook NOT installed: call to Main::Draw not found in Main::Update - no rider seat, no gear hold, no guard");
        }
    }
    {
        const REL::Relocation<std::uintptr_t> upd{RELOCATION_ID(35565, 36564)};
        const REL::Relocation<std::uintptr_t> target{RELOCATION_ID(13148, 13288)};
        const std::uintptr_t site = FindCallTo(upd.address(), 0x1400, target.address(), REL::Module::IsAE() ? 0x825 : -1);
        if (site != 0) {
            g_gridOrig = SKSE::GetTrampoline().write_call<5>(site, GridThunk);
            spdlog::info("Loaded-area hook installed (Main::Update+{:#x}): the area follows the dragon cell by cell",
                         site - upd.address());
        } else {
            spdlog::error("Loaded-area hook NOT installed: call to CheckCellGrid not found in Main::Update - gridLead has no effect");
        }
    }
    {
        const REL::Relocation<std::uintptr_t> fn{RELOCATION_ID(13263, 13414)};
        const REL::Relocation<std::uintptr_t> target{RELOCATION_ID(18366, 18789)};
        const std::uintptr_t site = FindCallTo(fn.address(), 0x200, target.address(), REL::Module::IsAE() ? 0x65 : -1);
        if (site != 0) {
            g_landLodOrig = SKSE::GetTrampoline().write_call<5>(site, LandLodThunk);
            spdlog::info("Terrain guard installed (PartialTerrainUpdate+{:#x}): a land without geometry is left out of the terrain texture update",
                         site - fn.address());
        } else {
            spdlog::error("Terrain guard NOT installed: call to UpdateLandLod not found");
        }
    }
    {
        const REL::Relocation<std::uintptr_t> fn{RELOCATION_ID(18655, 19130)};
        const REL::Relocation<std::uintptr_t> target{RELOCATION_ID(18586, 19055)};
        const std::uintptr_t site = FindCallTo(fn.address(), 0xC00, target.address(), REL::Module::IsAE() ? 0x705 : -1);
        if (site != 0) {
            const auto base = REL::Module::get().base();
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
            g_imgLo = base;
            g_imgHi = base + nt->OptionalHeader.SizeOfImage;
            g_cellWaterOrig = SKSE::GetTrampoline().write_call<5>(site, CellWaterThunk);
            spdlog::info("Cell-detach guard installed (TESObjectCELL::Detach+{:#x}): a cell's dead water node is dropped instead of called",
                         site - fn.address());
        } else {
            spdlog::error("Cell-detach guard NOT installed: call to DetachWater not found");
        }
    }
    {
        REL::Relocation<std::uintptr_t> vt{RE::VTABLE_PlayerCharacter[0]};
        g_load3D = vt.write_vfunc(0x6A, Load3D);
        g_release3D = vt.write_vfunc(0x6B, Release3D);
        g_set3D = vt.write_vfunc(0x6C, Set3D);
        spdlog::info("Player 3D hooks installed (Load3D / Release3DRelatedData / Set3D)");
    }
}

}
