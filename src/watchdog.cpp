// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "watchdog.h"

#include "flight.h"
#include "globals.h"

#include <TlHelp32.h>

#include <map>
#include <memory>
#include <thread>

namespace df::watchdog {
namespace {
struct Stack {
    std::array<DWORD64, 48> unwound{};
    int nUnwound = 0;
    std::array<DWORD64, 48> scanned{};
    int nScanned = 0;
    ULONG64 cpu = 0;
};

ULONG64 CpuOf(HANDLE t) {
    FILETIME c, e, k, u;
    if (!::GetThreadTimes(t, &c, &e, &k, &u)) return 0;
    return ((ULONG64)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((ULONG64)u.dwHighDateTime << 32 | u.dwLowDateTime);
}

bool InImage(DWORD64 a, DWORD64 lo, DWORD64 hi) { return a >= lo && a < hi; }

void Walk(const CONTEXT& ctx, Stack& s) {
    __try {
        CONTEXT c = ctx;
        for (int i = 0; i < 48 && c.Rip; ++i) {
            s.unwound[s.nUnwound++] = c.Rip;
            DWORD64 imageBase = 0;
            auto* fe = ::RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
            if (!fe) {
                c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
                c.Rsp += 8;
            } else {
                void* handlerData = nullptr;
                DWORD64 establisher = 0;
                ::RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, fe, &c, &handlerData, &establisher, nullptr);
            }
        }

        MEMORY_BASIC_INFORMATION mbi{};
        if (!::VirtualQuery(reinterpret_cast<void*>(ctx.Rsp), &mbi, sizeof(mbi))) return;
        const DWORD64 end = reinterpret_cast<DWORD64>(mbi.BaseAddress) + mbi.RegionSize;
        const DWORD64 exeLo = reinterpret_cast<DWORD64>(::GetModuleHandleW(nullptr));
        const DWORD64 exeHi = exeLo + 0x4000000;
        for (DWORD64 a = ctx.Rsp; a + 8 <= end && a < ctx.Rsp + 0x4000 && s.nScanned < 48; a += 8) {
            const DWORD64 v = *reinterpret_cast<const DWORD64*>(a);
            if (InImage(v, exeLo, exeHi) || (v > 0x7FF000000000ull && v < 0x7FFFFFFFFFFFull)) s.scanned[s.nScanned++] = v;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool Capture(HANDLE t, Stack& s) {
    s.cpu = CpuOf(t);
    if (::SuspendThread(t) == static_cast<DWORD>(-1)) return false;
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL;
    if (::GetThreadContext(t, &ctx)) Walk(ctx, s);
    ::ResumeThread(t);
    return true;
}

std::string Where(DWORD64 a) {
    HMODULE m = nullptr;
    if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             reinterpret_cast<LPCWSTR>(a), &m) && m) {
        wchar_t buf[MAX_PATH]{};
        ::GetModuleFileNameW(m, buf, MAX_PATH);
        return std::format("{}+{:X}", std::filesystem::path(buf).filename().string(), a - reinterpret_cast<DWORD64>(m));
    }
    return std::format("{:X}", a);
}

void DumpAll() {
    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    const DWORD pid = ::GetCurrentProcessId(), self = ::GetCurrentThreadId();
    std::vector<DWORD> ids;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    if (::Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID == pid && te.th32ThreadID != self) ids.push_back(te.th32ThreadID);
        } while (::Thread32Next(snap, &te));
    }
    ::CloseHandle(snap);
    auto stacks = std::make_unique<std::vector<Stack>>(ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        HANDLE t = ::OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, ids[i]);
        if (!t) continue;
        Capture(t, (*stacks)[i]);
        ::CloseHandle(t);
    }
    struct Group {
        int count = 0;
        DWORD first = 0;
        std::string scan;
    };
    std::map<std::string, Group> groups;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const Stack& st = (*stacks)[i];
        std::string u;
        for (int k = 0; k < st.nUnwound && k < 16; ++k) u += "\n      " + Where(st.unwound[k]);
        if (u.find("SkyrimSE.exe") == std::string::npos && u.find("DragonFlight") == std::string::npos) continue;
        auto& g = groups[u];
        if (g.count++ == 0) {
            g.first = ids[i];
            for (int k = 0; k < st.nScanned && k < 24; ++k) g.scan += " " + Where(st.scanned[k]);
        }
    }
    spdlog::error("WATCHDOG: all {} threads, {} distinct stacks with game code:", ids.size(), groups.size());
    for (const auto& [u, g] : groups)
        spdlog::error("  {} thread(s), first {}:{}\n    scan:{}", g.count, g.first, u, g.count <= 2 ? g.scan : std::string(" (many)"));
}

struct JobSnap {
    struct List {
        std::uintptr_t ptr = 0;
        std::uintptr_t fn[28]{};
        int n = 0;
        std::uint64_t count = 0, next = 0, f98 = 0, fA0 = 0;
    };
    List lists[24]{};
    int nLists = 0;
    std::uint32_t serving68 = 0, serving6c = 0;
    HANDLE ev[3][26]{};
    bool ok = false;
};

void ReadJobs(JobSnap& s) {
    if (REL::Module::get().version() != REL::Version{1, 6, 1170, 0}) return;
    __try {
        const auto base = reinterpret_cast<std::uintptr_t>(::GetModuleHandleW(nullptr));
        const auto rdP = [](std::uintptr_t a) { return *reinterpret_cast<const std::uintptr_t*>(a); };
        const auto inImage = [&](std::uintptr_t a) { return a >= base && a < base + 0x4000000; };
        const auto add = [&](std::uintptr_t list) {
            if (!list || s.nLists >= 24) return;
            auto& L = s.lists[s.nLists++];
            L.ptr = list;
            const std::uintptr_t jobs = rdP(list);
            for (int k = 0; k < 28 && jobs; ++k) {
                const std::uintptr_t fn = rdP(jobs + static_cast<std::uintptr_t>(k) * 16);
                if (!inImage(fn)) break;
                L.fn[L.n++] = fn - base;
            }
            L.count = *reinterpret_cast<const std::uint32_t*>(list + 0x28);
            L.next = *reinterpret_cast<const std::uint64_t*>(list + 0x90);
            L.f98 = *reinterpret_cast<const std::uint64_t*>(list + 0x98);
            L.fA0 = *reinterpret_cast<const std::uint32_t*>(list + 0xA0);
        };
        for (int i = 0; i < 13; ++i) add(rdP(base + 0x3177150 + static_cast<std::uintptr_t>(i) * 8));
        const std::uintptr_t arr = rdP(base + 0x31771B8);
        const std::uint32_t cnt = *reinterpret_cast<const std::uint32_t*>(base + 0x31771C8);
        for (std::uint32_t i = 0; i < cnt && i < 11 && arr; ++i) add(rdP(arr + static_cast<std::uintptr_t>(i) * 8));
        if (const std::uintptr_t srv = rdP(base + 0x31771D0)) {
            s.serving68 = *reinterpret_cast<const std::uint32_t*>(srv + 0x68);
            s.serving6c = *reinterpret_cast<const std::uint32_t*>(srv + 0x6C);
        }
        if (const std::uintptr_t g = rdP(base + 0x31771D8)) {
            const std::uintptr_t tbl = rdP(g + 8);
            for (int c = 0; c < 3 && tbl; ++c) {
                const std::uintptr_t obj = rdP(tbl + static_cast<std::uintptr_t>(c) * 8);
                const std::uintptr_t harr = obj ? rdP(obj) : 0;
                for (int i = 0; i < 26 && harr; ++i) s.ev[c][i] = *reinterpret_cast<const HANDLE*>(harr + static_cast<std::uintptr_t>(i) * 8);
            }
        }
        s.ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void DumpJobs() {
    auto snap = std::make_unique<JobSnap>();
    ReadJobs(*snap);
    spdlog::error("WATCHDOG: job pipeline ({}): serving thread state +68={} +6C={} (1 = the main thread is waiting for it)",
                  snap->ok ? "read" : "read FAILED part-way", snap->serving68, snap->serving6c);
    for (int i = 0; i < snap->nLists; ++i) {
        const auto& L = snap->lists[i];
        std::string fns;
        for (int k = 0; k < L.n; ++k) fns += std::format(" {}{:X}", static_cast<std::uint64_t>(k) + 1 == L.next ? ">" : "", L.fn[k]);
        spdlog::error("  list {:2} at {:X}: count {} next {} (+98={} +A0={}) jobs (> = the one last started):{}", i, L.ptr, L.count, L.next,
                      L.f98, L.fA0, fns);
    }

    using NtQueryEvent_t = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    const auto query = reinterpret_cast<NtQueryEvent_t>(::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtQueryEvent"));
    for (int c = 0; c < 3; ++c) {
        std::string st;
        for (int i = 0; i < 26; ++i) {
            if (!snap->ev[c][i]) continue;
            struct {
                int type;
                LONG state;
            } info{};
            const bool got = query && query(snap->ev[c][i], 0, &info, sizeof(info), nullptr) >= 0;
            st += std::format(" {}:{}", i, got ? (info.state ? "SET" : "-") : "?");
        }
        if (!st.empty()) spdlog::error("  sync events of context {}:{}", c, st);
    }
}

void Run() {
    HANDLE main = ::OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, g_mainThreadId);
    if (!main) {
        spdlog::warn("Watchdog: cannot open the main thread ({})", ::GetLastError());
        return;
    }
    std::uint64_t reportedFor = 0;
    for (;;) {
        ::Sleep(250);
        auto& f = Flight::Get();
        const std::uint64_t last = f.LastStepTick();
        if (!f.IsRidingDragon() || last == 0 || last == reportedFor) continue;
        if (::GetTickCount64() - last < 3000) continue;
        auto* ui = RE::UI::GetSingleton();
        auto* mainObj = RE::Main::GetSingleton();
        static std::uint64_t pausedAt = 0;

        if ((ui && ui->GameIsPaused()) || (mainObj && mainObj->GetRuntimeData().freezeTime)) {
            pausedAt = ::GetTickCount64();
            continue;
        }

        if (::GetTickCount64() - pausedAt < 3000) continue;
        reportedFor = last;

        if (!Cfg().watchdogStacks) {
            spdlog::warn("Watchdog: no flight step for {} ms while riding (a menu that stops the world?); stacks not sampled (watchdogStacks = 0)",
                         ::GetTickCount64() - last);
            continue;
        }

        const DWORD ids[3] = {g_mainThreadId, g_applyThread.load(), g_animThread.load()};
        const char* names[3] = {"main", "dragon update (Apply)", "dragon animation"};
        HANDLE hs[3] = {main, nullptr, nullptr};
        for (int t = 1; t < 3; ++t)
            if (ids[t] && ids[t] != g_mainThreadId && ids[t] != ids[t == 2 ? 1 : 0])
                hs[t] = ::OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, ids[t]);
        std::array<std::array<Stack, 2>, 3> st{};
        int n = 0;
        for (; n < 2; ++n) {
            if (n) ::Sleep(1000);
            if (f.LastStepTick() != last) break;
            for (int t = 0; t < 3; ++t)
                if (hs[t]) Capture(hs[t], st[t][n]);
        }
        spdlog::error("WATCHDOG: no flight step for {} ms while riding - stacks ({} samples):", ::GetTickCount64() - last, n);
        for (int t = 0; t < 3; ++t) {
            if (!hs[t]) continue;
            for (int i = 0; i < n; ++i) {
                std::string u, sc;
                for (int k = 0; k < st[t][i].nUnwound; ++k) u += "\n      " + Where(st[t][i].unwound[k]);
                for (int k = 0; k < st[t][i].nScanned; ++k) sc += " " + Where(st[t][i].scanned[k]);
                spdlog::error("  {} thread {} sample {} cpu {:.0f} ms total, unwound:{}\n    scan:{}", names[t], ids[t], i,
                              st[t][i].cpu / 10000.0, u, sc);
            }
            if (t) ::CloseHandle(hs[t]);
        }
        if (f.LastStepTick() != last) spdlog::error("WATCHDOG: the steps resumed after {} ms", f.LastStepTick() - last);
        else {
            DumpJobs();
            DumpAll();
        }
    }
}

}

void Start() {
    std::thread(Run).detach();
    spdlog::info("Watchdog started (logs if flight steps stop for 3 s while riding; thread stacks only with watchdogStacks = 1)");
}

}
