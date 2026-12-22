// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Saruzoru

#include "sound.h"

#include "audio.h"

#include <fstream>
#include <functional>
#include <thread>
#include <unordered_map>

namespace df::sound {
namespace {
struct Choice {
    const char* folder;
    const char* file;
};
constexpr int kFileCount = 2;
constexpr Choice kFiles[kFileCount] = {
    {"sound\\fx\\wpn\\impact\\unarmed\\flesh", "wpn_impact_unarmed_flesh_03.wav"},
    {"sound\\fx\\wpn\\impact\\axe\\flesh", "wpn_impact_axe_flesh_03.wav"},
};

std::mutex g_mutex;
std::vector<std::uint8_t> g_raw[kFileCount];
bool g_tried[kFileCount]{};
std::shared_ptr<const std::vector<std::uint8_t>> g_play;
int g_playChoice = -1;

std::string Lower(std::string s) {
    for (auto& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

bool ReadLoose(const Choice& c, std::vector<std::uint8_t>& out) {
    const std::filesystem::path p = std::filesystem::path("Data") / c.folder / c.file;
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return out.size() > 44;
}

bool ReadFromBsa(const char* a_bsa, const Choice& c, std::vector<std::uint8_t>& out) {
    std::ifstream f(std::filesystem::path("Data") / a_bsa, std::ios::binary);
    if (!f) return false;
    struct Header {
        char magic[4];
        std::uint32_t version, offset, flags, folderCount, fileCount, folderNamesLen, fileNamesLen, fileFlags;
    } h{};
    f.read(reinterpret_cast<char*>(&h), sizeof(h));
    if (!f || std::memcmp(h.magic, "BSA\0", 4) != 0 || h.version != 105 || h.folderCount > 100000 || h.fileCount > 1000000) return false;
    const bool defaultCompressed = (h.flags & 0x4) != 0;
    const bool embedNames = (h.flags & 0x100) != 0;
    struct Folder {
        std::uint64_t hash;
        std::uint32_t count, pad;
        std::uint64_t offset;
    };
    std::vector<Folder> folders(h.folderCount);
    f.seekg(h.offset);
    f.read(reinterpret_cast<char*>(folders.data()), static_cast<std::streamsize>(folders.size() * sizeof(Folder)));
    if (!f) return false;
    struct FileRec {
        std::uint64_t hash;
        std::uint32_t size, offset;
    };
    struct Entry {
        std::string folder;
        FileRec rec;
    };
    std::vector<Entry> entries;
    entries.reserve(h.fileCount);
    for (const auto& fo : folders) {
        f.seekg(static_cast<std::streamoff>(fo.offset - h.fileNamesLen));
        std::uint8_t len = 0;
        f.read(reinterpret_cast<char*>(&len), 1);
        std::string name(len, '\0');
        f.read(name.data(), len);
        if (!name.empty() && name.back() == '\0') name.pop_back();
        for (std::uint32_t i = 0; i < fo.count; ++i) {
            Entry e{name, {}};
            f.read(reinterpret_cast<char*>(&e.rec), sizeof(FileRec));
            entries.push_back(std::move(e));
        }
        if (!f) return false;
    }

    std::string names(h.fileNamesLen, '\0');
    f.read(names.data(), h.fileNamesLen);
    if (!f) return false;
    const std::string wantFolder = Lower(c.folder), wantFile = Lower(c.file);
    std::size_t pos = 0;
    for (const auto& e : entries) {
        const std::size_t end = names.find('\0', pos);
        if (end == std::string::npos) break;
        const std::string fname = names.substr(pos, end - pos);
        pos = end + 1;
        if (Lower(fname) != wantFile || Lower(e.folder) != wantFolder) continue;
        const bool compressed = ((e.rec.size & 0x40000000u) != 0) != defaultCompressed;
        if (compressed) {
            spdlog::warn("Kill sound: {}\\{} is compressed in {} - not supported", c.folder, c.file, a_bsa);
            return false;
        }
        std::uint32_t size = e.rec.size & 0x3FFFFFFFu;
        f.seekg(e.rec.offset);
        if (embedNames) {
            std::uint8_t n = 0;
            f.read(reinterpret_cast<char*>(&n), 1);
            f.seekg(n, std::ios::cur);
            size -= 1u + n;
        }
        out.resize(size);
        f.read(reinterpret_cast<char*>(out.data()), size);
        return static_cast<bool>(f) && size > 44;
    }
    return false;
}

void Load(int a_choice) {
    std::vector<std::uint8_t> data;
    const Choice& c = kFiles[a_choice];
    const char* from = "loose file";
    bool ok = ReadLoose(c, data);
    if (!ok) {
        from = "Skyrim - Sounds.bsa";
        ok = ReadFromBsa("Skyrim - Sounds.bsa", c, data);
    }
    std::lock_guard l(g_mutex);
    g_tried[a_choice] = true;
    if (ok && std::memcmp(data.data(), "RIFF", 4) == 0) {
        g_raw[a_choice] = std::move(data);
        spdlog::info("Kill sound {} read from {} ({} bytes)", c.file, from, g_raw[a_choice].size());
    } else {
        spdlog::warn("Kill sound {} not found (Data\\{}\\ or Skyrim - Sounds.bsa) - no kill sound", c.file, c.folder);
    }
}

struct Pcm {
    std::vector<float> s;
    std::uint32_t rate = 0;
};
bool Decode(const std::vector<std::uint8_t>& raw, Pcm& out) {
    std::size_t p = 12;
    std::uint16_t fmt = 0, ch = 0, bits = 0;
    std::uint32_t rate = 0;
    while (p + 8 <= raw.size()) {
        std::uint32_t len = 0;
        std::memcpy(&len, raw.data() + p + 4, 4);
        if (std::memcmp(raw.data() + p, "fmt ", 4) == 0 && len >= 16 && p + 8 + 16 <= raw.size()) {
            std::memcpy(&fmt, raw.data() + p + 8, 2);
            std::memcpy(&ch, raw.data() + p + 10, 2);
            std::memcpy(&rate, raw.data() + p + 12, 4);
            std::memcpy(&bits, raw.data() + p + 22, 2);
        } else if (std::memcmp(raw.data() + p, "data", 4) == 0) {
            if (fmt != 1 || bits != 16 || ch == 0 || rate == 0) return false;
            const std::size_t n = std::min<std::size_t>(len, raw.size() - (p + 8)) / 2 / ch;
            const auto* src = reinterpret_cast<const std::int16_t*>(raw.data() + p + 8);
            out.rate = rate;
            out.s.resize(n);
            for (std::size_t i = 0; i < n; ++i) {
                float v = 0.0f;
                for (std::uint16_t c = 0; c < ch; ++c) v += src[i * ch + c];
                out.s[i] = v / ch;
            }
            return true;
        }
        p += 8 + len + (len & 1);
    }
    return false;
}

std::vector<float> Resample(const Pcm& a_in, std::uint32_t a_rate) {
    if (a_in.rate == a_rate || a_in.s.empty()) return a_in.s;
    const double step = static_cast<double>(a_in.rate) / a_rate;
    const std::size_t n = static_cast<std::size_t>((a_in.s.size() - 1) / step) + 1;
    std::vector<float> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double x = i * step;
        const std::size_t j = static_cast<std::size_t>(x);
        const float t = static_cast<float>(x - j);
        const float a = a_in.s[j], b = a_in.s[std::min(j + 1, a_in.s.size() - 1)];
        out[i] = a + (b - a) * t;
    }
    return out;
}

void Encode(const std::vector<float>& s, std::uint32_t rate, float vol, std::vector<std::uint8_t>& out) {
    const std::uint32_t dataLen = static_cast<std::uint32_t>(s.size() * 2);
    out.assign(44 + dataLen, 0);
    auto put32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(out.data() + at, &v, 4); };
    auto put16 = [&](std::size_t at, std::uint16_t v) { std::memcpy(out.data() + at, &v, 2); };
    std::memcpy(out.data(), "RIFF", 4);
    put32(4, 36 + dataLen);
    std::memcpy(out.data() + 8, "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1);
    put16(22, 1);
    put32(24, rate);
    put32(28, rate * 2);
    put16(32, 2);
    put16(34, 16);
    std::memcpy(out.data() + 36, "data", 4);
    put32(40, dataLen);
    auto* d = reinterpret_cast<std::int16_t*>(out.data() + 44);
    for (std::size_t i = 0; i < s.size(); ++i) d[i] = static_cast<std::int16_t>(std::lround(clampf(s[i] * vol, -32768.0f, 32767.0f)));
}

bool BuildPlayable(int a_choice, float vol, std::vector<std::uint8_t>& out) {
    std::vector<float> mix;
    std::uint32_t rate = 0;
    for (int f = 0; f < kFileCount; ++f) {
        if (a_choice != 2 && a_choice != f) continue;
        Pcm pcm;
        if (g_raw[f].empty() || !Decode(g_raw[f], pcm)) continue;
        if (rate == 0) rate = std::max<std::uint32_t>(pcm.rate, 44100);
        const std::vector<float> s = Resample(pcm, rate);
        if (s.size() > mix.size()) mix.resize(s.size(), 0.0f);
        for (std::size_t i = 0; i < s.size(); ++i) mix[i] += s[i];
    }
    if (mix.empty()) return false;
    Encode(mix, rate, vol, out);
    return true;
}

void EnsureLoaded(int a_file) {
    {
        std::lock_guard l(g_mutex);
        if (g_tried[a_file]) return;
        g_tried[a_file] = true;
    }
    Load(a_file);
}

}

const char* ChoiceName(int a_choice) {
    const int k = std::clamp(a_choice, 0, kChoices - 1);
    return k == 2 ? "unarmed + axe" : kFiles[k].file;
}

void Preload(int a_choice) {
    const int k = std::clamp(a_choice, 0, kChoices - 1);
    for (int f = 0; f < kFileCount; ++f) {
        if (k != 2 && k != f) continue;
        {
            std::lock_guard l(g_mutex);
            if (g_tried[f]) continue;
            g_tried[f] = true;
        }
        std::thread([f]() { Load(f); }).detach();
    }
}

void PlayKill(int a_choice, float a_volume) {
    const int k = std::clamp(a_choice, 0, kChoices - 1);
    const float vol = clampf(a_volume, 0.0f, 4.0f);
    if (vol <= 0.0f) return;
    for (int f = 0; f < kFileCount; ++f) {
        if (k == 2 || k == f) EnsureLoaded(f);
    }
    std::shared_ptr<const std::vector<std::uint8_t>> buf;
    {
        std::lock_guard l(g_mutex);
        int mask = 0;
        for (int f = 0; f < kFileCount; ++f) mask |= g_raw[f].empty() ? 0 : (1 << f);
        static int s_builtMask = -1;
        if (g_playChoice != k || !g_play || mask != s_builtMask) {
            s_builtMask = mask;
            auto v = std::make_shared<std::vector<std::uint8_t>>();
            if (!BuildPlayable(k, 1.0f, *v)) {
                g_play.reset();
                return;
            }
            g_play = std::move(v);
            g_playChoice = k;
        }
        buf = g_play;
    }

    audio::Play(std::move(buf), vol, false);
}

namespace {
constexpr Choice kRadarPulseWav = {"sound\\voice\\skyrim.esm\\cruniquealduin", "voicepowers_shout03_0010f4f9_1.wav"};
constexpr Choice kRadarPulseFuz = {"sound\\voice\\skyrim.esm\\cruniquealduin", "voicepowers_shout03_0010f4f9_1.fuz"};
std::mutex g_radarPulseMutex;
std::shared_ptr<const std::vector<std::uint8_t>> g_radarPulseData;
bool g_radarPulseTried = false;

void LoadRadarPulse() {
    std::vector<std::uint8_t> data;
    const char* from = "loose wav";
    bool ok = ReadLoose(kRadarPulseWav, data);
    if (!ok) {
        from = "loose fuz";
        ok = ReadLoose(kRadarPulseFuz, data);
    }
    if (!ok) {
        from = "Skyrim - Voices_en0.bsa";
        ok = ReadFromBsa("Skyrim - Voices_en0.bsa", kRadarPulseFuz, data);
    }

    if (ok && data.size() > 16 && std::memcmp(data.data(), "FUZE", 4) == 0) {
        std::uint32_t lipSize = 0;
        std::memcpy(&lipSize, data.data() + 8, 4);
        const std::size_t off = 12u + static_cast<std::size_t>(lipSize);
        if (off + 44 <= data.size()) {
            data.erase(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(off));
        } else {
            ok = false;
        }
    }
    std::lock_guard l(g_radarPulseMutex);
    g_radarPulseTried = true;
    if (ok && data.size() > 44 && std::memcmp(data.data(), "RIFF", 4) == 0) {
        g_radarPulseData = std::make_shared<std::vector<std::uint8_t>>(std::move(data));
        spdlog::info("Dragon Sonar sound voicepowers_shout03_0010f4f9_1 read from {} ({} bytes)", from, g_radarPulseData->size());
    } else {
        spdlog::warn("Dragon Sonar sound voicepowers_shout03_0010f4f9_1 not found (Data\\{}\\ or Skyrim - Voices_en0.bsa)", kRadarPulseFuz.folder);
    }
}
}

void PreloadRadarPulse() {
    {
        std::lock_guard l(g_radarPulseMutex);
        if (g_radarPulseTried) return;
        g_radarPulseTried = true;
    }
    std::thread([]() { LoadRadarPulse(); }).detach();
}

void PlayRadarPulse(float a_volume) {
    const float vol = clampf(a_volume, 0.0f, 4.0f);
    if (vol <= 0.0f) return;
    std::shared_ptr<const std::vector<std::uint8_t>> buf;
    {
        std::lock_guard l(g_radarPulseMutex);
        if (!g_radarPulseTried) {
            g_radarPulseTried = true;
        } else {
            buf = g_radarPulseData;
        }
    }
    if (!buf) {
        LoadRadarPulse();
        std::lock_guard l(g_radarPulseMutex);
        buf = g_radarPulseData;
    }
    if (!buf) return;

    audio::Play(std::move(buf), vol * 0.35f, false);
}

namespace {
constexpr Choice kKnockFiles[3] = {{"sound\\fx\\wpn\\impact\\crgiantclub", "wpn_impact_crgiantclub_flesh_01.wav"},
                                   {"sound\\fx\\wpn\\impact\\crgiantclub", "wpn_impact_crgiantclub_flesh_02.wav"},
                                   {"sound\\fx\\wpn\\impact\\crgiantclub", "wpn_impact_crgiantclub_flesh_03.wav"}};
std::mutex g_knockMutex;
std::shared_ptr<const std::vector<std::uint8_t>> g_knock[3];
bool g_knockTried = false;
int g_knockLast = -1;
unsigned g_knockSeed = 0x2545F491u;

void LoadKnockImpact() {
    std::shared_ptr<const std::vector<std::uint8_t>> got[3];
    for (int i = 0; i < 3; ++i) {
        std::vector<std::uint8_t> data;
        const char* from = "loose file";
        bool ok = ReadLoose(kKnockFiles[i], data);
        if (!ok) {
            from = "Skyrim - Sounds.bsa";
            ok = ReadFromBsa("Skyrim - Sounds.bsa", kKnockFiles[i], data);
        }
        if (ok && data.size() > 44 && std::memcmp(data.data(), "RIFF", 4) == 0) {
            spdlog::info("Knock-down impact {} read from {} ({} bytes)", kKnockFiles[i].file, from, data.size());
            got[i] = std::make_shared<std::vector<std::uint8_t>>(std::move(data));
        } else {
            spdlog::warn("Knock-down impact {} not found (Data\\{}\\ or Skyrim - Sounds.bsa)", kKnockFiles[i].file, kKnockFiles[i].folder);
        }
    }
    std::lock_guard l(g_knockMutex);
    for (int i = 0; i < 3; ++i) g_knock[i] = std::move(got[i]);
}
}

void PreloadKnockImpact() {
    {
        std::lock_guard l(g_knockMutex);
        if (g_knockTried) return;
        g_knockTried = true;
    }
    std::thread([]() { LoadKnockImpact(); }).detach();
}

void PlayKnockImpact(float a_volume) {
    const float vol = clampf(a_volume, 0.0f, 4.0f);
    if (vol <= 0.0f) return;
    bool load = false;
    {
        std::lock_guard l(g_knockMutex);
        if (!g_knockTried) load = g_knockTried = true;
    }
    if (load) LoadKnockImpact();
    std::shared_ptr<const std::vector<std::uint8_t>> buf;
    {
        std::lock_guard l(g_knockMutex);
        int avail[3], n = 0;
        for (int i = 0; i < 3; ++i)
            if (g_knock[i] && (i != g_knockLast || !g_knock[0] + !g_knock[1] + !g_knock[2] == 2)) avail[n++] = i;
        if (n == 0) return;
        g_knockSeed = g_knockSeed * 1664525u + 1013904223u;
        const int pick = avail[(g_knockSeed >> 16) % static_cast<unsigned>(n)];
        g_knockLast = pick;
        buf = g_knock[pick];
    }

    audio::Play(std::move(buf), vol * 0.35f, false);
}

namespace {
struct BsaEntry {
    std::string folder, file;
    std::uint32_t offset = 0, size = 0;
    bool compressed = false;
};

std::string LowerStr(std::string s) {
    for (auto& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

bool ListBsa(const char* a_bsa, const std::function<bool(const std::string&, const std::string&)>& a_want, std::vector<BsaEntry>& a_out,
             bool& a_embedNames) {
    std::ifstream f(std::filesystem::path("Data") / a_bsa, std::ios::binary);
    if (!f) return false;
    struct Header {
        char magic[4];
        std::uint32_t version, offset, flags, folderCount, fileCount, folderNamesLen, fileNamesLen, fileFlags;
    } h{};
    f.read(reinterpret_cast<char*>(&h), sizeof(h));
    if (!f || std::memcmp(h.magic, "BSA\0", 4) != 0 || h.version != 105 || h.folderCount > 100000 || h.fileCount > 2000000) return false;
    const bool defaultCompressed = (h.flags & 0x4) != 0;
    a_embedNames = (h.flags & 0x100) != 0;
    struct Folder {
        std::uint64_t hash;
        std::uint32_t count, pad;
        std::uint64_t offset;
    };
    std::vector<Folder> folders(h.folderCount);
    f.seekg(h.offset);
    f.read(reinterpret_cast<char*>(folders.data()), static_cast<std::streamsize>(folders.size() * sizeof(Folder)));
    if (!f) return false;
    struct FileRec {
        std::uint64_t hash;
        std::uint32_t size, offset;
    };
    std::vector<std::pair<std::string, FileRec>> entries;
    entries.reserve(h.fileCount);
    for (const auto& fo : folders) {
        f.seekg(static_cast<std::streamoff>(fo.offset - h.fileNamesLen));
        std::uint8_t len = 0;
        f.read(reinterpret_cast<char*>(&len), 1);
        std::string name(len, '\0');
        f.read(name.data(), len);
        if (!name.empty() && name.back() == '\0') name.pop_back();
        name = LowerStr(std::move(name));
        for (std::uint32_t i = 0; i < fo.count; ++i) {
            FileRec r{};
            f.read(reinterpret_cast<char*>(&r), sizeof(FileRec));
            entries.emplace_back(name, r);
        }
        if (!f) return false;
    }
    std::string names(h.fileNamesLen, '\0');
    f.read(names.data(), h.fileNamesLen);
    if (!f) return false;
    std::size_t pos = 0;
    for (const auto& [folder, rec] : entries) {
        const std::size_t end = names.find('\0', pos);
        if (end == std::string::npos) break;
        std::string file = LowerStr(names.substr(pos, end - pos));
        pos = end + 1;
        if (!a_want(folder, file)) continue;
        if (((rec.size & 0x40000000u) != 0) != defaultCompressed) continue;
        BsaEntry e;
        e.folder = folder;
        e.file = std::move(file);
        e.offset = rec.offset;
        e.size = rec.size & 0x3FFFFFFFu;
        e.compressed = ((rec.size & 0x40000000u) != 0) != defaultCompressed;
        a_out.push_back(std::move(e));
    }
    return true;
}

bool ReadBsaEntry(const char* a_bsa, const BsaEntry& e, bool a_embedNames, std::vector<std::uint8_t>& out) {
    if (e.compressed) return false;
    std::ifstream f(std::filesystem::path("Data") / a_bsa, std::ios::binary);
    if (!f) return false;
    std::uint32_t size = e.size;
    f.seekg(e.offset);
    if (a_embedNames) {
        std::uint8_t n = 0;
        f.read(reinterpret_cast<char*>(&n), 1);
        f.seekg(n, std::ios::cur);
        if (size < 1u + n) return false;
        size -= 1u + n;
    }
    out.resize(size);
    f.read(reinterpret_cast<char*>(out.data()), size);
    return static_cast<bool>(f) && size > 44;
}

bool UnwrapFuz(std::vector<std::uint8_t>& d) {
    if (d.size() <= 16 || std::memcmp(d.data(), "FUZE", 4) != 0) return true;
    std::uint32_t lip = 0;
    std::memcpy(&lip, d.data() + 8, 4);
    const std::size_t off = 12u + static_cast<std::size_t>(lip);
    if (off + 44 > d.size()) return false;
    d.erase(d.begin(), d.begin() + static_cast<std::ptrdiff_t>(off));
    return true;
}

constexpr const char* kSoundsBsa = "Skyrim - Sounds.bsa";
constexpr const char* kVoicesBsa = "Skyrim - Voices_en0.bsa";
constexpr const char* kVoicePrefix = "sound\\voice\\skyrim.esm\\";
constexpr const char* kGrunts[6] = {"dialoguegeneric__0006f41e_1.fuz", "dialoguegeneric__00042ed2_1.fuz", "dialoguegeneric__00042ed3_1.fuz",
                                    "dialoguegeneric__00042ed4_1.fuz", "dialoguegeneric__00042ed5_1.fuz", "dialoguegeneric__00013ef7_1.fuz"};

struct CryIndex {
    bool ready = false;
    bool soundsEmbed = false, voicesEmbed = false;
    std::unordered_map<std::string, std::vector<BsaEntry>> creature;
    std::unordered_map<std::string, std::vector<BsaEntry>> voice;
    std::unordered_map<std::string, std::shared_ptr<const std::vector<std::uint8_t>>> cache;
};
std::mutex g_cryMutex;
CryIndex g_cry;
bool g_cryTried = false;
std::string g_cryLast;
unsigned g_crySeed = 0x9E3779B9u;

void BuildCryIndex() {
    CryIndex idx;
    std::vector<BsaEntry> list;
    bool embed = false;
    const bool soundsOk = ListBsa(
        kSoundsBsa,
        [](const std::string&, const std::string& file) {
            return file.rfind("npc_", 0) == 0 && file.find("_injured") != std::string::npos && file.size() > 4 &&
                   file.compare(file.size() - 4, 4, ".wav") == 0;
        },
        list, embed);
    idx.soundsEmbed = embed;
    for (auto& e : list) {
        const std::size_t at = e.file.find("_injured");
        idx.creature[e.file.substr(4, at - 4)].push_back(e);
    }
    list.clear();
    const std::string prefix = kVoicePrefix;
    const bool voicesOk = ListBsa(
        kVoicesBsa,
        [&prefix](const std::string& folder, const std::string& file) {
            if (folder.rfind(prefix, 0) != 0) return false;
            for (const char* g : kGrunts)
                if (file == g) return true;
            return false;
        },
        list, embed);
    idx.voicesEmbed = embed;
    for (auto& e : list) idx.voice[e.folder.substr(prefix.size())].push_back(e);
    spdlog::info("Knock-down cries: {} creatures with injured sounds ({}), {} voice types with hurt grunts ({})", idx.creature.size(),
                 soundsOk ? kSoundsBsa : "archive NOT read", idx.voice.size(), voicesOk ? kVoicesBsa : "archive NOT read");
    std::lock_guard l(g_cryMutex);
    idx.ready = true;
    g_cry = std::move(idx);
}

std::shared_ptr<const std::vector<std::uint8_t>> CryData(const BsaEntry& e, const char* a_bsa, bool a_embed) {
    const std::string key = e.folder + "\\" + e.file;
    {
        std::lock_guard l(g_cryMutex);
        if (const auto it = g_cry.cache.find(key); it != g_cry.cache.end()) return it->second;
    }
    std::vector<std::uint8_t> data;
    bool ok = false;
    {
        std::ifstream f(std::filesystem::path("Data") / e.folder / e.file, std::ios::binary);
        if (f) {
            data.assign(std::istreambuf_iterator<char>(f), {});
            ok = data.size() > 44;
        }
    }
    if (!ok) ok = ReadBsaEntry(a_bsa, e, a_embed, data);
    if (ok) ok = UnwrapFuz(data);
    std::shared_ptr<const std::vector<std::uint8_t>> out;
    if (ok && data.size() > 44 && std::memcmp(data.data(), "RIFF", 4) == 0) out = std::make_shared<std::vector<std::uint8_t>>(std::move(data));
    else spdlog::warn("Knock-down cry {} could not be read", key);
    std::lock_guard l(g_cryMutex);
    g_cry.cache[key] = out;
    return out;
}
}

void PreloadKnockCries() {
    {
        std::lock_guard l(g_cryMutex);
        if (g_cryTried) return;
        g_cryTried = true;
    }
    std::thread([]() { BuildCryIndex(); }).detach();
}

bool PlayKnockCry(const std::string& a_voiceFolder, const std::vector<std::string>& a_creatureKeys, float a_volume) {
    const float vol = clampf(a_volume, 0.0f, 4.0f);
    if (vol <= 0.0f) return true;
    BsaEntry pick;
    const char* bsa = kSoundsBsa;
    bool embed = false;
    {
        std::lock_guard l(g_cryMutex);
        if (!g_cry.ready) return false;
        const std::vector<BsaEntry>* pool = nullptr;
        if (!a_voiceFolder.empty()) {
            if (const auto it = g_cry.voice.find(a_voiceFolder); it != g_cry.voice.end()) pool = &it->second;
            bsa = kVoicesBsa;
            embed = g_cry.voicesEmbed;
        } else {
            for (const auto& k : a_creatureKeys) {
                if (const auto it = g_cry.creature.find(k); it != g_cry.creature.end()) {
                    pool = &it->second;
                    break;
                }
            }
            embed = g_cry.soundsEmbed;
        }
        if (!pool || pool->empty()) return false;

        std::vector<const BsaEntry*> readable;
        for (const auto& e : *pool) {
            const auto it = g_cry.cache.find(e.folder + "\\" + e.file);
            if (it == g_cry.cache.end() || it->second) readable.push_back(&e);
        }
        if (readable.empty()) return false;
        std::vector<const BsaEntry*> avail;
        for (const auto* e : readable)
            if (readable.size() == 1 || e->file != g_cryLast) avail.push_back(e);
        if (avail.empty()) avail.push_back(readable.front());
        g_crySeed = g_crySeed * 1664525u + 1013904223u;
        pick = *avail[(g_crySeed >> 16) % static_cast<unsigned>(avail.size())];
        g_cryLast = pick.file;
    }

    std::thread([pick, bsa, embed, vol]() {
        auto buf = CryData(pick, bsa, embed);
        if (!buf) return;

        if (auto* ti = SKSE::GetTaskInterface()) ti->AddTask([buf, vol]() { audio::Play(buf, vol * 0.35f, false); });
    }).detach();
    return true;
}

namespace {
constexpr const char* kBreathFiles[6] = {"breathe_male.wav", "breathe_female.wav", "breathe_male_khajiit.wav",
                                         "breathe_female_khajiit.wav", "breathe_male_orc.wav", "breathe_female_orc.wav"};
std::shared_ptr<const std::vector<std::uint8_t>> g_breath[6];
bool g_breathTried[6]{};

std::shared_ptr<const std::vector<std::uint8_t>> LoadNormalised(const char* a_file) {
    const std::filesystem::path p = std::filesystem::path("Data") / "Sound" / "fx" / a_file;
    std::ifstream f(p, std::ios::binary);
    if (!f) return nullptr;
    auto d = std::make_shared<std::vector<std::uint8_t>>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());

    std::size_t p0 = 12;
    std::uint16_t fmt = 0, bits = 0;
    while (p0 + 8 <= d->size()) {
        std::uint32_t len = 0;
        std::memcpy(&len, d->data() + p0 + 4, 4);
        if (std::memcmp(d->data() + p0, "fmt ", 4) == 0 && len >= 16) {
            std::memcpy(&fmt, d->data() + p0 + 8, 2);
            std::memcpy(&bits, d->data() + p0 + 22, 2);
        } else if (std::memcmp(d->data() + p0, "data", 4) == 0) {
            if (fmt != 1 || bits != 16) return nullptr;
            const std::size_t n = std::min<std::size_t>(len, d->size() - (p0 + 8)) / 2;
            auto* s = reinterpret_cast<std::int16_t*>(d->data() + p0 + 8);
            int peak = 1;
            for (std::size_t i = 0; i < n; ++i) peak = std::max(peak, std::abs(static_cast<int>(s[i])));
            const float gain = std::min(64.0f, 16384.0f / static_cast<float>(peak));
            for (std::size_t i = 0; i < n; ++i) s[i] = static_cast<std::int16_t>(std::lround(clampf(s[i] * gain, -32768.0f, 32767.0f)));
            spdlog::info("Breathing sound {} read (gain x{:.1f})", a_file, gain);
            return d;
        }
        p0 += 8 + len + (len & 1);
    }
    return nullptr;
}
}

int PlayBreathingLoop(int a_variant, float a_volume) {
    const int v = std::clamp(a_variant, 0, 5);
    if (!g_breathTried[v]) {
        g_breathTried[v] = true;
        g_breath[v] = LoadNormalised(kBreathFiles[v]);
        if (!g_breath[v] && v != 0) g_breath[v] = LoadNormalised(kBreathFiles[0]);
        if (!g_breath[v]) spdlog::info("Breathing sound: {} not found (Conditional Expressions not installed?)", kBreathFiles[v]);
    }
    if (!g_breath[v]) return 0;
    return audio::Play(g_breath[v], clampf(a_volume, 0.0f, 4.0f), true);
}

void SetLoudness(RE::BSSoundHandle& a_handle, RE::BGSSoundDescriptorForm* a_desc, float a_volume) {
    const float v = std::clamp(a_volume, 0.0f, 4.0f);
    a_handle.SetVolume(std::min(v, 1.0f));
    if (!a_desc) return;
    auto* def = a_desc->soundDescriptor ? skyrim_cast<RE::BGSStandardSoundDef*>(a_desc->soundDescriptor) : nullptr;
    if (!def) return;
    const int att = static_cast<int>(def->soundCharacteristics.staticAttenuation);

    const int want = v > 1.001f ? std::max(0, att - static_cast<int>(std::lround(2000.0f * std::log10(v)))) : att;
    using SetAtt_t = bool (*)(RE::BSSoundHandle*, std::uint16_t);
    static REL::Relocation<SetAtt_t> setStaticAttenuation{RELOCATION_ID(66368, 67629)};
    setStaticAttenuation(&a_handle, static_cast<std::uint16_t>(want));
}

}
