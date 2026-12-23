// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "detour.h"

namespace df {
namespace {
std::size_t PrologueInsnLength(const std::uint8_t* p) {
    const std::uint8_t b0 = p[0];

    if (b0 >= 0x50 && b0 <= 0x57) return 1;

    if ((b0 == 0x40 || b0 == 0x41) && p[1] >= 0x50 && p[1] <= 0x57) return 2;
    const bool rexW = b0 == 0x48 || b0 == 0x4C || b0 == 0x49 || b0 == 0x4D;
    if (rexW) {
        const std::uint8_t op = p[1], modrm = p[2];
        const std::uint8_t mod = modrm >> 6, rm = modrm & 7;

        if (op == 0x89 || op == 0x8B || op == 0x8D) {
            if (mod == 3) return 3;
            if (mod == 0 && rm == 5) return 0;
            std::size_t len = 3;
            if (rm == 4) ++len;
            if (mod == 1) len += 1;
            else if (mod == 2) len += 4;
            else if (mod == 0 && rm == 4 && (p[3] & 7) == 5) return 0;
            return len;
        }

        if (op == 0x83 && modrm == 0xEC) return 4;
        if (op == 0x81 && modrm == 0xEC) return 7;
    }

    if (b0 == 0x0F && p[1] == 0x29 && (p[2] >> 6) == 1 && (p[2] & 7) == 4) return 5;
    if (b0 == 0x44 && p[1] == 0x0F && p[2] == 0x29 && (p[3] >> 6) == 1 && (p[3] & 7) == 4) return 6;
    return 0;
}

bool IsExecutableAddress(std::uintptr_t a_addr) noexcept {
    if (!a_addr) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (::VirtualQuery(reinterpret_cast<const void*>(a_addr), &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
    if (mbi.State != MEM_COMMIT) return false;
    constexpr DWORD kExec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & kExec) != 0 && (mbi.Protect & PAGE_GUARD) == 0;
}

}

std::uintptr_t InstallDetour(std::uintptr_t a_target, const void* a_hook, const char* a_name, std::uintptr_t* a_origOut) {
    const auto* code = reinterpret_cast<const std::uint8_t*>(a_target);
    std::string hex;
    for (int i = 0; i < 16; ++i) hex += std::format("{:02X} ", code[i]);
    const auto rva = a_target - REL::Module::get().base();
    if (code[0] == 0xE9) {
        std::int32_t rel = 0;
        std::memcpy(&rel, code + 1, 4);
        const std::uintptr_t prev = a_target + 5 + static_cast<std::ptrdiff_t>(rel);
        if (!IsExecutableAddress(prev)) {
            spdlog::error("Detour {}: existing E9 hook at {:#x} leads to non-executable {:#x} - hook NOT installed ({})",
                          a_name, rva, prev, hex);
            return 0;
        }

        if (a_origOut) *a_origOut = prev;
        auto& tramp = SKSE::GetTrampoline();
        tramp.write_branch<5>(a_target, reinterpret_cast<std::uintptr_t>(a_hook));
        spdlog::info("Detour {} chained onto existing E9 hook at {:#x} (prev={:#x})", a_name, rva, prev);
        return prev;
    }
    if (code[0] == 0xFF && code[1] == 0x25) {
        std::int32_t disp = 0;
        std::memcpy(&disp, code + 2, 4);
        if (disp == 0) {
            std::uintptr_t prev = 0;
            std::memcpy(&prev, code + 6, 8);
            if (!IsExecutableAddress(prev)) {
                spdlog::error("Detour {}: existing FF25 hook at {:#x} leads to non-executable {:#x} - hook NOT installed ({})",
                              a_name, rva, prev, hex);
                return 0;
            }
            if (a_origOut) *a_origOut = prev;
            REL::safe_write(a_target + 6, reinterpret_cast<std::uintptr_t>(a_hook));
            spdlog::info("Detour {} chained onto existing FF25 hook at {:#x} (prev={:#x})", a_name, rva, prev);
            return prev;
        }
    }
    std::size_t stolen = 0;
    while (stolen < 5) {
        const auto n = PrologueInsnLength(code + stolen);
        if (n == 0) {
            spdlog::error("Detour {}: prologue not on the whitelist at +{} ({}) - hook NOT installed", a_name, stolen, hex);
            return 0;
        }
        stolen += n;
    }
    auto& tramp = SKSE::GetTrampoline();
    auto* gateway = static_cast<std::uint8_t*>(tramp.allocate(stolen + 14));
    std::memcpy(gateway, code, stolen);

    gateway[stolen + 0] = 0xFF;
    gateway[stolen + 1] = 0x25;
    std::memset(gateway + stolen + 2, 0, 4);
    const std::uintptr_t back = a_target + stolen;
    std::memcpy(gateway + stolen + 6, &back, 8);

    if (a_origOut) *a_origOut = reinterpret_cast<std::uintptr_t>(gateway);
    tramp.write_branch<5>(a_target, reinterpret_cast<std::uintptr_t>(a_hook));
    for (std::size_t i = 5; i < stolen; ++i) REL::safe_write(a_target + i, std::uint8_t{0x90});
    spdlog::info("Detour {} installed at {:#x} (stole {} bytes: {})", a_name, a_target - REL::Module::get().base(), stolen, hex);
    return reinterpret_cast<std::uintptr_t>(gateway);
}

namespace {
bool ReadByteSafe(std::uintptr_t a_addr, std::uint8_t& a_out) noexcept {
    __try {
        a_out = *reinterpret_cast<const std::uint8_t*>(a_addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ReadInt32Safe(std::uintptr_t a_addr, std::int32_t& a_out) noexcept {
    __try {
        a_out = *reinterpret_cast<const std::int32_t*>(a_addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallTargetIfE8(std::uintptr_t a_site, std::uintptr_t& a_dest) noexcept {
    std::uint8_t b0 = 0;
    std::int32_t rel = 0;
    if (!ReadByteSafe(a_site, b0) || b0 != 0xE8) return false;
    if (!ReadInt32Safe(a_site + 1, rel)) return false;
    a_dest = a_site + 5 + static_cast<std::ptrdiff_t>(rel);
    return true;
}

bool IsRetZero(std::uintptr_t a_dest) noexcept {
    static const bool s_newer = REL::Module::get().version() >= REL::Version(1, 7, 99, 0);
    std::uint8_t b[3]{};
    if (!s_newer) return false;
    for (int i = 0; i < 3; ++i)
        if (!ReadByteSafe(a_dest + i, b[i])) return false;
    return b[0] == 0xC2 && b[1] == 0 && b[2] == 0;
}

bool IsNullsubOrHooked(std::uintptr_t a_site, bool a_allowForeign = false) noexcept {
    std::uintptr_t dest = 0;
    std::uint8_t d0 = 0;
    std::uint8_t d1 = 0;
    if (!CallTargetIfE8(a_site, dest)) return false;
    if (!ReadByteSafe(dest, d0)) return false;
    if (d0 == 0xC3 || d0 == 0xE9 || IsRetZero(dest)) return true;
    if (d0 == 0xFF && ReadByteSafe(dest + 1, d1) && d1 == 0x25) return true;

    if (!a_allowForeign) return false;
    {
        std::uint8_t b[13]{};
        bool stub = true;
        for (int i = 0; i < 13 && stub; ++i) stub = ReadByteSafe(dest + i, b[i]);
        if (stub && ((b[0] == 0x48 && b[1] == 0xB8 && b[10] == 0xFF && b[11] == 0xE0) ||
                     (b[0] == 0x49 && b[1] == 0xBB && b[10] == 0x41 && b[11] == 0xFF && b[12] == 0xE3)))
            return IsExecutableAddress(dest);
    }
    HMODULE owner = nullptr;
    if (!::GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(dest), &owner) ||
        !owner)
        return false;
    const std::uintptr_t lo = REL::Module::get().base();
    std::uintptr_t hi = lo;
    {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(lo);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(lo + dos->e_lfanew);
        hi = lo + nt->OptionalHeader.SizeOfImage;
    }
    return hi > lo && (dest < lo || dest >= hi) && IsExecutableAddress(dest);
}

}

std::uintptr_t FindCallTo(std::uintptr_t a_funcStart, std::size_t a_maxBytes, std::uintptr_t a_target, std::ptrdiff_t a_hintOffset) {
    if (!a_funcStart || !a_target) return 0;
    if (a_hintOffset >= 0) {
        const std::uintptr_t site = a_funcStart + static_cast<std::size_t>(a_hintOffset);
        std::uintptr_t dest = 0;
        if (CallTargetIfE8(site, dest) && dest == a_target) return site;
    }
    int ccRun = 0;
    for (std::size_t i = 0; i + 5 <= a_maxBytes; ++i) {
        std::uint8_t b0 = 0;
        if (!ReadByteSafe(a_funcStart + i, b0)) break;
        if (b0 == 0xCC) {
            if (++ccRun >= 8) break;
            continue;
        }
        ccRun = 0;
        std::uintptr_t dest = 0;
        if (b0 == 0xE8 && CallTargetIfE8(a_funcStart + i, dest) && dest == a_target) {
            return a_funcStart + i;
        }
    }
    return 0;
}

std::string DescribeCallSite(std::uintptr_t a_site) {
    std::string out = "bytes";
    for (int i = 0; i < 6; ++i) {
        std::uint8_t b = 0;
        if (!ReadByteSafe(a_site + i, b)) {
            out += " ??";
            break;
        }
        out += std::format(" {:02X}", b);
    }
    std::uintptr_t dest = 0;
    if (!CallTargetIfE8(a_site, dest)) return out + " (not a call)";
    out += std::format(" -> {:X}", dest);
    HMODULE mod = nullptr;
    char path[MAX_PATH]{};
    if (::GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             reinterpret_cast<LPCSTR>(dest), &mod) &&
        mod && ::GetModuleFileNameA(mod, path, MAX_PATH)) {
        const char* name = std::strrchr(path, '\\');
        out += std::format(" in {}", name ? name + 1 : path);
    } else {
        out += " (no module: a trampoline or allocated code)";
    }
    out += " starting";
    for (int i = 0; i < 6; ++i) {
        std::uint8_t b = 0;
        if (!ReadByteSafe(dest + i, b)) break;
        out += std::format(" {:02X}", b);
    }
    return out;
}

std::uintptr_t FindNullsubCall(std::uintptr_t a_funcStart, std::size_t a_scanStart, std::size_t a_maxBytes, std::ptrdiff_t a_hintOffset) {
    if (!a_funcStart) return 0;
    if (a_hintOffset >= 0) {
        const std::uintptr_t site = a_funcStart + static_cast<std::size_t>(a_hintOffset);

        if (IsNullsubOrHooked(site, static_cast<std::size_t>(a_hintOffset) >= a_scanStart)) return site;
    }
    std::uintptr_t last = 0;
    int ccRun = 0;
    for (std::size_t i = a_scanStart; i + 5 <= a_maxBytes; ++i) {
        std::uint8_t b0 = 0;
        if (!ReadByteSafe(a_funcStart + i, b0)) break;
        if (b0 == 0xCC) {
            if (++ccRun >= 8) break;
            continue;
        }
        ccRun = 0;
        if (b0 == 0xE8) {
            std::uintptr_t dest = 0;
            std::uint8_t d0 = 0;
            if (CallTargetIfE8(a_funcStart + i, dest) && ReadByteSafe(dest, d0) && (d0 == 0xC3 || IsRetZero(dest))) {
                last = a_funcStart + i;
            }
        }
    }
    return last;
}

}
