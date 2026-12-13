// True netplay (every player's PC runs the console game itself, only the buttons travel) is a mod of its own:
// native/netplay/mod.cpp, installed as another mod folder. This file looks for that mod beside ours, loads its DLL
// and passes the calls on. Without it every call here does nothing and players share a console as video.
// netplay_api.h is all the two mods share; only plain C types cross it.
//
// What stays here is what the netplay mod borrows from Folder Sync: the connection, the TV's picture, the game
// script, and the sound output below.
#include "addon.h"
#include "media.h"
#include "netplay_api.h"
#include <windows.h>
#include <algorithm>
#include <cmath>

namespace folder_sync::addon::emu::net {
std::atomic<bool> ownerWanted{false}, useLocal{true}, ignoreChecks{false};
namespace {
netplay_api::Mod mod{};
std::atomic<bool> installed{false}, retryWanted{false};
// set for the length of Tick, network thread
const std::function<bool(int, std::span<const uint8_t>)>* toGuest = nullptr;
const std::function<bool(std::span<const uint8_t>)>* toOwner = nullptr;

// ---- the sound of a game the netplay mod runs here, on that mod's emulator thread. The core's rate (32 kHz) is
// brought to the output's 48 kHz, straight lines between samples, and played in 20 ms pieces.
// shortcut: the emulator's clock and the sound card's are not tied together; when they drift 80 ms apart the
// player drops or pads once (a click every few minutes at worst). Steer the emulator's pace by the queue if heard.
// never destroyed: at exit a static's destructor would call waveOut* and join a thread under the loader lock
std::unique_ptr<media::AudioPlayer>& player = *new std::unique_ptr<media::AudioPlayer>;
std::vector<int16_t> pcm;
double at = 0; int16_t last[2]{}; float loud = -1; bool noSound = false;
std::atomic<int> soundWaiting{0}, soundGaps{0}; // for the log: ms of sound queued, and how often the output ran dry or overflowed
void Sound(const int16_t* in, size_t frames, double rate) {
    if (!in || !frames || noSound) return;
    if (!player) {
        std::string error;
        player = media::AudioPlayer::Create(&error);
        if (!player) { noSound = true; Log("netplay: cannot play the game's sound: " + error); return; }
        loud = -1;
    }
    if (const float now = Volume(); now != loud) { loud = now; player->SetVolume(now, now); }
    const double step = rate / media::audioRate;
    for (;; at += step) { // `at` counts input samples; -1 is the last one of the call before
        const auto i = static_cast<ptrdiff_t>(std::floor(at));
        if (i + 1 >= static_cast<ptrdiff_t>(frames)) break;
        const double part = at - static_cast<double>(i);
        for (int c = 0; c < 2; ++c) {
            const double a = i < 0 ? last[c] : in[i * 2 + c], b = in[(i + 1) * 2 + c];
            pcm.push_back(static_cast<int16_t>(a + (b - a) * part));
        }
    }
    at -= static_cast<double>(frames);
    last[0] = in[(frames - 1) * 2]; last[1] = in[(frames - 1) * 2 + 1];
    const size_t piece = size_t(media::audioFrame) * media::audioChannels;
    size_t done = 0;
    for (; pcm.size() - done >= piece; done += piece) player->Push(pcm.data() + done);
    soundWaiting.store(player->QueuedMs()); soundGaps.store(player->Gaps());
    pcm.erase(pcm.begin(), pcm.begin() + static_cast<ptrdiff_t>(done));
}

// ---- Folder Sync's part of the line. None of these may throw: the caller is another DLL with its own runtime.
const netplay_api::Host host{
    [](const char* text) { try { Log(text ? text : ""); } catch (...) {} },
    [](wchar_t* out, size_t count) -> size_t {
        try {
            const std::wstring text = Path(Service().Snapshot().settings.emulation).wstring();
            if (!out || text.size() >= count) return 0;
            wmemcpy(out, text.c_str(), text.size() + 1);
            return text.size();
        } catch (...) { return 0; }
    },
    [](const wchar_t* file, char* out) {
        try {
            const std::string hash = Hash(fs::path(file));
            if (hash.size() != 64) return false;
            memcpy(out, hash.c_str(), 65);
            return true;
        } catch (...) { return false; }
    },
    [] { return ownerWanted.load(); },
    [](const char* json) { try { build::ToLua(json); } catch (...) {} },
    [](int owner, const uint8_t* bgra, int width, int height) { try { ShowLocal(owner, bgra, width, height); } catch (...) {} },
    [] { return Painted(); },
    [](const int16_t* stereo, size_t frames, double rate) { try { Sound(stereo, frames, rate); } catch (...) {} },
    [] { try { player.reset(); pcm.clear(); } catch (...) {} at = 0; last[0] = last[1] = 0; noSound = false; },
    [](int* waitingMs, int* gaps) { *waitingMs = soundWaiting.load(); *gaps = soundGaps.load(); },
    [](int slot, const uint8_t* message, size_t size) { try { return toGuest && (*toGuest)(slot, {message, size}); } catch (...) { return false; } },
    [](const uint8_t* message, size_t size) { try { return toOwner && (*toOwner)({message, size}); } catch (...) { return false; } },
    [](int owner, const char* kind, const char* path, const char* hash, uint64_t size) {
        try { Service().RequestNetplaySync(owner, kind ? kind : "", path ? path : "", hash ? hash : "", size); } catch (...) {}
    },
    [] { try { Service().ClearNetplayNeeds(); } catch (...) {} },
    [] { return ignoreChecks.load(); },
};
netplay_api::Offer Plain(const Offer& offer) {
    netplay_api::Offer plain{};
    strncpy_s(plain.rom, offer.rom.c_str(), _TRUNCATE); strncpy_s(plain.core, offer.core.c_str(), _TRUNCATE); plain.size = offer.size;
    strncpy_s(plain.coreFile, offer.coreFile.c_str(), _TRUNCATE);
    strncpy_s(plain.bios, offer.bios.c_str(), _TRUNCATE);
    strncpy_s(plain.romName, offer.romName.c_str(), _TRUNCATE);
    return plain;
}
}

void Init() {
    try {
        static wchar_t path[32768]; HMODULE own{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Init), &own) || !GetModuleFileNameW(own, path, 32768)) return;
        // We are <mods>\<our folder>\dlls\main.dll. The netplay mod is another folder in <mods>, under whatever
        // name the mod manager gave it, and is known by the file it holds.
        const fs::path mods = fs::path(path).parent_path().parent_path().parent_path();
        std::vector<fs::path> found;
        std::error_code failed;
        for (fs::directory_iterator it(mods, fs::directory_options::skip_permission_denied, failed), end; !failed && it != end; it.increment(failed)) {
            const fs::path file = it->path() / "netplay" / netplay_api::ModFile;
            if (std::error_code missing; fs::is_regular_file(file, missing)) found.push_back(file);
        }
        if (found.empty()) { Log("True netplay mod not installed: console games are shared as video"); return; }
        std::sort(found.begin(), found.end());
        const std::string folder = Utf8(found.front().parent_path().parent_path().filename());
        if (found.size() > 1) Log("More than one true netplay mod is installed; using the one in " + folder);
        const HMODULE dll = LoadLibraryExW(found.front().c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        const auto connect = dll ? reinterpret_cast<netplay_api::Connect>(GetProcAddress(dll, "netplay_connect")) : nullptr;
        if (!connect) {
            Log("True netplay mod in " + folder + " cannot be loaded (Windows error " + std::to_string(GetLastError()) + ")");
            if (dll) FreeLibrary(dll);
            return;
        }
        if (const int theirs = connect(netplay_api::Version, &host, &mod); theirs != netplay_api::Version) {
            mod = {}; FreeLibrary(dll); // it checks the version before it starts anything
            Log("True netplay mod in " + folder + " is made for another Folder Sync (its line version " + std::to_string(theirs) + ", ours "
                + std::to_string(netplay_api::Version) + "): update both mods. Console games are shared as video");
            return;
        }
        installed.store(true);
        Log("True netplay mod loaded from " + folder);
    } catch (const std::exception& ex) { Log(std::string("True netplay mod: cannot look for it: ") + ex.what()); }
}

bool Installed() { return installed.load(); }
void Console(const std::string& rom, const std::string& core) { if (Installed()) mod.console(rom.c_str(), core.c_str()); }
Offer Mine() {
    netplay_api::Offer plain{};
    if (!Installed() || !mod.mine(&plain)) return {};
    return {std::string(plain.rom, strnlen(plain.rom, 64)), std::string(plain.core, strnlen(plain.core, 64)), plain.size,
            std::string(plain.coreFile, strnlen(plain.coreFile, 64)),
            std::string(plain.bios, strnlen(plain.bios, sizeof(plain.bios) - 1)),
            std::string(plain.romName, strnlen(plain.romName, sizeof(plain.romName) - 1))};
}
void Guest(int slot, bool on) { if (Installed()) mod.guest(slot, on); }
void Reset() { if (Installed()) mod.reset(); }
void Play(int owner, const Offer& offer) { if (Installed()) { const auto plain = Plain(offer); mod.play(owner, &plain); } }
bool Live() { return Installed() && mod.live(); }
bool Showing() { return Installed() && mod.showing(); }
bool Busy() { return Installed() && mod.busy(); }
void FromGuest(int slot, std::span<const uint8_t> message) { if (Installed()) mod.fromGuest(slot, message.data(), message.size()); }
void FromOwner(std::span<const uint8_t> message) { if (Installed()) mod.fromOwner(message.data(), message.size()); }
void Tick(const std::function<bool(int, std::span<const uint8_t>)>& guests, const std::function<bool(std::span<const uint8_t>)>& owner) {
    if (!Installed()) return;
    if (retryWanted.exchange(false) && mod.retry) mod.retry();
    toGuest = &guests; toOwner = &owner;
    mod.tick();
    toGuest = nullptr; toOwner = nullptr;
}
std::string Line(bool mine) {
    char text[768];
    return Installed() ? std::string(text, mod.line(mine, text, sizeof text)) : std::string();
}
void Retry() { retryWanted.store(true); }
}
