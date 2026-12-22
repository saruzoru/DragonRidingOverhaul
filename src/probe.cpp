// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "probe.h"

#include "config.h"
#include "detour.h"
#include "flight.h"
#include "globals.h"

#include <d3d11.h>
#include <fstream>

namespace df::probe {
namespace {
using Fn4 = std::uintptr_t (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t);
REL::Relocation<Fn4> g_setOrig;

template <int N>
std::uintptr_t MarkThunk(std::uintptr_t a, std::uintptr_t b, std::uintptr_t c, std::uintptr_t d) {
    Flight::Get().RenderMark(N);
    return g_setOrig(a, b, c, d);
}

bool HookMark(std::uint64_t a_id, std::ptrdiff_t a_off, Fn4 a_thunk, const char* a_what) {
    const REL::Relocation<std::uintptr_t> fn{REL::ID(a_id)};
    const REL::Relocation<std::uintptr_t> set{REL::ID(69514)};
    const std::uintptr_t site = FindCallTo(fn.address(), 0x1000, set.address(), a_off);
    if (site == 0) {
        spdlog::error("Probe: no event signal at {}+{:#x} ({}) - not hooked", a_id, a_off, a_what);
        return false;
    }
    g_setOrig = SKSE::GetTrampoline().write_call<5>(site, a_thunk);
    return true;
}

constexpr int kTargets = 4;
const char* const kNames[kTargets] = {"motion", "colour", "normal", "depth"};

struct Shot {
    ID3D11Texture2D* tex[kTargets]{};
    D3D11_TEXTURE2D_DESC desc[kTargets]{};
    D3D11_VIEWPORT vp{};
    std::string note;
};
std::vector<Shot> g_shots;

bool DescOf(ID3D11Texture2D* t, D3D11_TEXTURE2D_DESC* d) noexcept {
    __try {
        t->GetDesc(d);
        return d->Width > 0 && d->Width <= 16384 && d->Height > 0 && d->Height <= 16384;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}

void Install() {
    if (!REL::Module::IsAE()) return;
    const bool a = HookMark(107132, 0x144, MarkThunk<0>, "event 5, shadow culling done");
    const bool b = HookMark(36559, 0x8A7, MarkThunk<1>, "event 6");
    const bool c = HookMark(36559, 0x9CC, MarkThunk<2>, "event 7, world drawn");
    const bool c2 = HookMark(36559, 0xA1E, MarkThunk<2>, "event 7, world drawn (second path)");
    const bool c3 = HookMark(36559, 0x2A2, MarkThunk<2>, "event 7, world drawn (third path)");
    spdlog::warn("TEST PROBE on (frameProbe): render marks hooked: shadow-cull end {}, event 6 {}, world-draw end {} / {} / {}", a, b, c, c2, c3);
}

bool Capture(const std::string& a_note) {
    auto* r = RE::BSGraphics::Renderer::GetSingleton();
    if (!r || g_shots.size() >= 8) return false;
    const auto& rd = r->GetRuntimeData();
    const auto& dsd = r->GetDepthStencilData();
    auto* dev = reinterpret_cast<ID3D11Device*>(rd.forwarder);
    auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(rd.context);
    if (!dev || !ctx) return false;
    ID3D11Texture2D* src[kTargets] = {
        reinterpret_cast<ID3D11Texture2D*>(rd.renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR].texture),
        reinterpret_cast<ID3D11Texture2D*>(rd.renderTargets[RE::RENDER_TARGETS::kMAIN].texture),
        reinterpret_cast<ID3D11Texture2D*>(rd.renderTargets[RE::RENDER_TARGETS::kNORMAL_TAAMASK_SSRMASK].texture),
        reinterpret_cast<ID3D11Texture2D*>(dsd.depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].texture),
    };
    Shot s;
    s.note = a_note;
    UINT n = 1;
    ctx->RSGetViewports(&n, &s.vp);
    for (int k = 0; k < kTargets; ++k) {
        if (!src[k] || !DescOf(src[k], &s.desc[k]) || s.desc[k].SampleDesc.Count != 1) {
            s.desc[k] = {};
            continue;
        }
        D3D11_TEXTURE2D_DESC d = s.desc[k];
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        d.MiscFlags = 0;
        d.MipLevels = 1;
        d.ArraySize = 1;
        if (FAILED(dev->CreateTexture2D(&d, nullptr, &s.tex[k])) || !s.tex[k]) {
            s.tex[k] = nullptr;
            continue;
        }
        ctx->CopySubresourceRegion(s.tex[k], 0, 0, 0, 0, src[k], 0, nullptr);
    }
    g_shots.push_back(std::move(s));
    return true;
}

void Flush(int a_run) {
    auto* r = RE::BSGraphics::Renderer::GetSingleton();
    auto* ctx = r ? reinterpret_cast<ID3D11DeviceContext*>(r->GetRuntimeData().context) : nullptr;
    const auto dir = g_logDir / "DragonFlightDump";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    std::ofstream txt(dir / std::format("rt{}.txt", a_run), std::ios::binary);
    int frame = 0;
    for (auto& s : g_shots) {
        txt << "### shot " << frame << " viewport " << s.vp.TopLeftX << ' ' << s.vp.TopLeftY << ' ' << s.vp.Width << ' ' << s.vp.Height << "\n";
        for (int k = 0; k < kTargets; ++k) {
            auto* t = s.tex[k];
            if (!t || !ctx) {
                txt << "target " << kNames[k] << " none\n";
                continue;
            }
            const auto& d = s.desc[k];
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(ctx->Map(t, 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
                const std::uint32_t bpp = m.RowPitch / d.Width;
                std::uint32_t cols = d.Width, rows = d.Height;
                if (s.vp.Width >= 16.0f && s.vp.Height >= 16.0f) {
                    cols = std::min<std::uint32_t>(d.Width, static_cast<std::uint32_t>(s.vp.TopLeftX + s.vp.Width) + 4);
                    rows = std::min<std::uint32_t>(d.Height, static_cast<std::uint32_t>(s.vp.TopLeftY + s.vp.Height) + 4);
                }
                const auto file = dir / std::format("rt{}_{}_{}.bin", a_run, frame, kNames[k]);
                std::ofstream f(file, std::ios::binary);
                for (std::uint32_t y = 0; y < rows; ++y)
                    f.write(static_cast<const char*>(m.pData) + static_cast<std::size_t>(y) * m.RowPitch, static_cast<std::streamsize>(cols) * bpp);
                ctx->Unmap(t, 0);
                txt << "target " << kNames[k] << " file " << file.filename().string() << " format " << static_cast<int>(d.Format) << " full " << d.Width << ' '
                    << d.Height << " written " << cols << ' ' << rows << " bytesPerPixel " << bpp << "\n";
            } else {
                txt << "target " << kNames[k] << " map failed (format " << static_cast<int>(d.Format) << ")\n";
            }
            t->Release();
            s.tex[k] = nullptr;
        }
        txt << s.note << "\n";
        ++frame;
    }
    spdlog::warn("RT dump {}: {} frame(s) written to {}", a_run, g_shots.size(), dir.string());
    g_shots.clear();
}

}
