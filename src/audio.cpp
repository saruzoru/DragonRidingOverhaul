// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "audio.h"

#include <objbase.h>

#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#include <xaudio2.h>

#include "config.h"

#pragma comment(lib, "ole32.lib")

namespace df::audio {
namespace {
struct DECLSPEC_NOVTABLE IXAudio2Legacy27 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetDeviceCount(UINT32* a_count) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceDetails(UINT32 a_index, void* a_details) = 0;
    virtual HRESULT STDMETHODCALLTYPE Initialize(UINT32 a_flags, XAUDIO2_PROCESSOR a_processor) = 0;
    virtual HRESULT STDMETHODCALLTYPE RegisterForCallbacks(void* a_callback) = 0;
    virtual void STDMETHODCALLTYPE UnregisterForCallbacks(void* a_callback) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateSourceVoice(IXAudio2SourceVoice** a_voice, const WAVEFORMATEX* a_format, UINT32 a_flags,
                                                        float a_maxFrequencyRatio, IXAudio2VoiceCallback* a_callback,
                                                        const XAUDIO2_VOICE_SENDS* a_sends, const XAUDIO2_EFFECT_CHAIN* a_effects) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateSubmixVoice(void** a_voice, UINT32 a_channels, UINT32 a_rate, UINT32 a_flags, UINT32 a_stage,
                                                        const XAUDIO2_VOICE_SENDS* a_sends, const XAUDIO2_EFFECT_CHAIN* a_effects) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateMasteringVoice(IXAudio2MasteringVoice** a_voice, UINT32 a_channels, UINT32 a_rate, UINT32 a_flags,
                                                           UINT32 a_deviceIndex, const XAUDIO2_EFFECT_CHAIN* a_effects) = 0;
    virtual HRESULT STDMETHODCALLTYPE StartEngine() = 0;
    virtual void STDMETHODCALLTYPE StopEngine() = 0;
    virtual HRESULT STDMETHODCALLTYPE CommitChanges(UINT32 a_operationSet) = 0;
    virtual void STDMETHODCALLTYPE GetPerformanceData(void* a_data) = 0;
    virtual void STDMETHODCALLTYPE SetDebugConfiguration(const void* a_config, void* a_reserved) = 0;
};
constexpr CLSID kClsidXAudio27 = {0x5a508685, 0xa254, 0x4fba, {0x9b, 0x82, 0x9a, 0x24, 0xb0, 0x03, 0x06, 0xaf}};
constexpr IID kIidXAudio27 = {0x8bcf1f58, 0x9fe7, 0x4583, {0x8a, 0xc6, 0xe2, 0xad, 0xc4, 0x65, 0xc8, 0xbb}};

struct Voice {
    int id = 0;
    IXAudio2SourceVoice* src = nullptr;
    std::shared_ptr<const std::vector<std::uint8_t>> data;
    bool loop = false;
};

std::mutex g_mutex;
IXAudio2* g_xa = nullptr;
IXAudio2Legacy27* g_xa27 = nullptr;
IXAudio2MasteringVoice* g_master = nullptr;
bool g_failed = false;
int g_nextId = 1;
std::vector<Voice> g_voices;

bool Init29() {
    using Create_t = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);
    Create_t create = nullptr;
    for (const wchar_t* name : {L"XAudio2_9.dll", L"XAudio2_9redist.dll"}) {
        HMODULE mod = ::LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
        if (!mod) mod = ::LoadLibraryW(name);
        if (!mod) continue;
        create = reinterpret_cast<Create_t>(::GetProcAddress(mod, "XAudio2Create"));
        if (create) break;
    }
    if (!create) {
        spdlog::info("Audio: XAudio2 2.9 is not on this system (XAudio2_9.dll)");
        return false;
    }
    HRESULT hr = create(&g_xa, 0, XAUDIO2_DEFAULT_PROCESSOR);
    if (FAILED(hr) || !g_xa) {
        g_xa = nullptr;
        spdlog::warn("Audio: XAudio2 2.9 XAudio2Create failed ({:08X})", static_cast<std::uint32_t>(hr));
        return false;
    }
    hr = g_xa->CreateMasteringVoice(&g_master);
    if (FAILED(hr) || !g_master) {
        g_master = nullptr;
        g_xa->Release();
        g_xa = nullptr;
        spdlog::warn("Audio: XAudio2 2.9 has no mastering voice ({:08X})", static_cast<std::uint32_t>(hr));
        return false;
    }
    spdlog::info("Audio: own XAudio2 2.9 output ready");
    return true;
}

bool Init27() {
    HRESULT hr = ::CoCreateInstance(kClsidXAudio27, nullptr, CLSCTX_INPROC_SERVER, kIidXAudio27, reinterpret_cast<void**>(&g_xa27));
    if (FAILED(hr) || !g_xa27) {
        g_xa27 = nullptr;
        spdlog::warn("Audio: XAudio2 2.7 is not registered either ({:08X})", static_cast<std::uint32_t>(hr));
        return false;
    }
    hr = g_xa27->Initialize(0, XAUDIO2_DEFAULT_PROCESSOR);
    if (SUCCEEDED(hr)) hr = g_xa27->CreateMasteringVoice(&g_master, 0, 0, 0, 0, nullptr);
    if (FAILED(hr) || !g_master) {
        g_master = nullptr;
        g_xa27->Release();
        g_xa27 = nullptr;
        spdlog::warn("Audio: XAudio2 2.7 could not start ({:08X})", static_cast<std::uint32_t>(hr));
        return false;
    }
    spdlog::info("Audio: own XAudio2 2.7 output ready (the game's own audio engine; 2.9 {})",
                 Cfg().audioForceXAudio27 ? "skipped by audioForceXAudio27" : "missing");
    return true;
}

bool Init() {
    if (g_xa || g_xa27) return true;
    if (g_failed) return false;
    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if ((!Cfg().audioForceXAudio27 && Init29()) || Init27()) return true;
    g_failed = true;
    spdlog::warn("Audio: no XAudio2 output - the plugin's own sounds are off");
    return false;
}

HRESULT CreateSource(IXAudio2SourceVoice** a_voice, const WAVEFORMATEX* a_format) {
    if (g_xa) return g_xa->CreateSourceVoice(a_voice, a_format);
    if (g_xa27) return g_xa27->CreateSourceVoice(a_voice, a_format, 0, XAUDIO2_DEFAULT_FREQ_RATIO, nullptr, nullptr, nullptr);
    return E_FAIL;
}

bool Parse(const std::vector<std::uint8_t>& d, WAVEFORMATEX& wfx, const std::uint8_t*& samples, std::uint32_t& bytes,
           const std::uint32_t*& dpds, std::uint32_t& dpdsCount) {
    dpds = nullptr;
    dpdsCount = 0;
    if (d.size() < 44 || std::memcmp(d.data(), "RIFF", 4) != 0) return false;
    const bool isWave = std::memcmp(d.data() + 8, "WAVE", 4) == 0;
    const bool isXwma = std::memcmp(d.data() + 8, "XWMA", 4) == 0;
    if (!isWave && !isXwma) return false;
    bool haveFmt = false, haveData = false;
    std::size_t p = 12;
    while (p + 8 <= d.size()) {
        std::uint32_t len = 0;
        std::memcpy(&len, d.data() + p + 4, 4);
        if (std::memcmp(d.data() + p, "fmt ", 4) == 0 && len >= 16 && p + 8 + 16 <= d.size()) {
            std::memset(&wfx, 0, sizeof(wfx));
            std::memcpy(&wfx, d.data() + p + 8, 16);
            wfx.cbSize = 0;
            if (isWave) {
                haveFmt = wfx.wFormatTag == WAVE_FORMAT_PCM && wfx.wBitsPerSample == 16 && wfx.nChannels >= 1 && wfx.nSamplesPerSec > 0;
            } else {
                haveFmt = (wfx.wFormatTag == 0x0161 || wfx.wFormatTag == 0x0162) && wfx.nChannels >= 1 && wfx.nSamplesPerSec > 0 && wfx.nBlockAlign > 0;
            }
        } else if (isXwma && std::memcmp(d.data() + p, "dpds", 4) == 0 && p + 8 + len <= d.size() && len >= 4) {
            dpds = reinterpret_cast<const std::uint32_t*>(d.data() + p + 8);
            dpdsCount = len / 4;
        } else if (std::memcmp(d.data() + p, "data", 4) == 0) {
            samples = d.data() + p + 8;
            bytes = static_cast<std::uint32_t>(std::min<std::size_t>(len, d.size() - (p + 8)));
            haveData = bytes > 0;
        }
        p += 8 + len + (len & 1);
    }
    if (!haveFmt || !haveData) return false;
    if (isWave) {
        bytes -= bytes % wfx.nBlockAlign;
        return bytes > 0;
    }
    return dpds != nullptr && dpdsCount > 0;
}

void Release(Voice& v) {
    if (v.src) {
        v.src->Stop(0);
        v.src->DestroyVoice();
        v.src = nullptr;
    }
}

}

int Play(std::shared_ptr<const std::vector<std::uint8_t>> a_wav, float a_volume, bool a_loop) {
    if (!a_wav) return 0;
    std::lock_guard l(g_mutex);
    if (!Init()) return 0;
    WAVEFORMATEX wfx{};
    const std::uint8_t* samples = nullptr;
    std::uint32_t bytes = 0;
    const std::uint32_t* dpds = nullptr;
    std::uint32_t dpdsCount = 0;
    if (!Parse(*a_wav, wfx, samples, bytes, dpds, dpdsCount)) {
        spdlog::warn("Audio: not a supported 16-bit PCM WAV or XWMA - not played");
        return 0;
    }
    IXAudio2SourceVoice* src = nullptr;
    if (FAILED(CreateSource(&src, &wfx)) || !src) return 0;
    XAUDIO2_BUFFER buf{};
    buf.AudioBytes = bytes;
    buf.pAudioData = samples;
    buf.Flags = XAUDIO2_END_OF_STREAM;
    if (a_loop) buf.LoopCount = XAUDIO2_LOOP_INFINITE;
    XAUDIO2_BUFFER_WMA wmaBuf{};
    wmaBuf.pDecodedPacketCumulativeBytes = dpds;
    wmaBuf.PacketCount = dpdsCount;
    if (FAILED(src->SubmitSourceBuffer(&buf, dpds ? &wmaBuf : nullptr))) {
        src->DestroyVoice();
        return 0;
    }
    src->SetVolume(clampf(a_volume, 0.0f, 16.0f));
    src->Start(0);
    Voice v;
    v.id = g_nextId++;
    v.src = src;
    v.data = std::move(a_wav);
    v.loop = a_loop;
    g_voices.push_back(std::move(v));
    if (g_voices.size() > 32) {
        Release(g_voices.front());
        g_voices.erase(g_voices.begin());
    }
    return g_voices.back().id;
}

void SetVolume(int a_id, float a_volume) {
    std::lock_guard l(g_mutex);
    for (auto& v : g_voices) {
        if (v.id == a_id && v.src) v.src->SetVolume(clampf(a_volume, 0.0f, 16.0f));
    }
}

void Stop(int a_id) {
    std::lock_guard l(g_mutex);
    for (auto it = g_voices.begin(); it != g_voices.end(); ++it) {
        if (it->id == a_id) {
            Release(*it);
            g_voices.erase(it);
            return;
        }
    }
}

bool IsPlaying(int a_id) {
    std::lock_guard l(g_mutex);
    for (auto& v : g_voices) {
        if (v.id != a_id || !v.src) continue;
        if (v.loop) return true;
        XAUDIO2_VOICE_STATE st{};
        v.src->GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        return st.BuffersQueued > 0;
    }
    return false;
}

void Tick() {
    std::lock_guard l(g_mutex);
    for (auto it = g_voices.begin(); it != g_voices.end();) {
        bool done = !it->src;
        if (!done && !it->loop) {
            XAUDIO2_VOICE_STATE st{};
            it->src->GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
            done = st.BuffersQueued == 0;
        }
        if (done) {
            Release(*it);
            it = g_voices.erase(it);
        } else {
            ++it;
        }
    }
}

}
