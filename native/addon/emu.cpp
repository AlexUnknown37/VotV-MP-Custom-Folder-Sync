// Emulator features (VEmu consoles). The game-side Lua mod reports the console running here and the TV another
// player's game should show on; this file does the rest: ROM offers (core runtime), the picture and sound of a
// running game sent to the players standing at its TV, and their buttons sent back when they join as player 2-4.
//
// Threads: FromLua, Receive and Tick run on the addon's network thread, Present on the game's render thread, and
// one worker thread owns every encoder, decoder and the sound output. One mutex guards what they share.
// A client only talks to the host, so the host passes messages on between clients and stamps who sent them.
#include "addon.h"
#include "media.h"
#include "folder_sync/keymap.h"
#include <windows.h>
#include <d3d11.h>
#include <xinput.h>
#include <nlohmann/json.hpp>
#include "imgui.h"
#include <algorithm>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <mutex>
#include <thread>

namespace folder_sync::addon::emu {
namespace {
using json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

// Live message: [type][stream owner's slot][sender's slot, stamped by the host][flags], then
//   Video:   [number u16][width u16][height u16] + one H.264 picture (or slice); flags bit 0 = key, bit 1 = more slices,
//            bit 2 = continuation, bits 3-7 = which slice of the picture (so a slice lost on a relay is noticed)
//   Sound:   [number u16] + one 20 ms Opus packet
// Pictures are sent reliably and in order in <= 2 KiB slices, paced on the network thread so GNS pending bytes
// stay below Multivoid's 8 KiB SendRateControl idle threshold; the owner makes no new picture while more than
// 16 KiB still waits to be sent. Sound and buttons may be lost.
//   Buttons: [mask u16], libretro joypad bits (B Y Select Start Up Down Left Right A X L R)
//   Net:     true netplay (emu_net.cpp). Here the fourth byte is the slot it is for, then one session message.
//            Between a console's owner and a player running that game on their own PC; never lost, kept in order.
constexpr uint8_t Video = 1, Sound = 2, Buttons = 3, Net = 4;
constexpr uint8_t FlagKey = 1, FlagMore = 2, FlagCont = 4;
constexpr size_t maxVideoSlice = 2048;
// VotV 0.9.0n. The texture lookups below read this build's memory layout; any other build gets no picture.
constexpr char votvBuild[] = "ad478218ec5513cc4c1682937db3214cbf2694d1dcd0583eb423447c049dd3ae";

struct Stream {
    bool on = false, join = false; std::string tv; int seats[3]{-1, -1, -1}; net::Offer net; // seats: the slot playing port 1..3
    std::string system, game; // the kind of console (VEmu's name: "n64", "snes"...) and the game's file name without its extension
};
struct Picture { std::vector<uint8_t> bgra; int w = 0, h = 0; };
struct Out { std::vector<uint8_t> body; bool reliable; };
struct Pad { uint16_t mask = 0; Clock::time_point at{}; int16_t axes[4]{}; bool Held() const { return mask || axes[0] || axes[1] || axes[2] || axes[3]; } };

std::mutex m;
std::condition_variable wake;
// what this game's Lua reports
std::string rom;
uintptr_t myTex = 0;                 // my console's finished picture (a UTexture2D)
int watch = -1; uintptr_t viewTex = 0; float volume = 0; int missingTv = 0; // the stream to show here, its render target, how loud, missing TVs bitmask
// the session
bool host = true;
int self = 0;                        // my slot; a client learns it from the host (-1 until then)
Stream mine, streams[4];             // my console; the other players' consoles by slot
uint8_t subs[4]{};                   // host: per stream owner, a bit for each slot watching it
uint8_t locals[4]{};                 // host: ... and of those, the slots that run the game themselves (no video needed)
int toldW = 0, toldH = 0;            // the picture size Lua was last told for the watched game
std::atomic<bool> localPlay{false};  // the watched game runs on this PC: the video of it is not shown
std::atomic<int> painted{0};         // pictures of the watched game put on the TV's texture, for the log
int subscribed = -1;                 // the stream I asked for
bool need = false;                   // somebody watches my stream
bool wantKey = false, askKey = false, announce = false, blocksStale = false;
std::atomic<bool> seatKey{false};    // the seat key (F9) is ours now: a watched game can be joined or left
int seatAsk = 0;                     // the local player asked to take (+1) or leave (-1) a seat
Clock::time_point watchSince{};
std::deque<Out> out;                 // made by the worker, sent by the network thread
std::deque<std::vector<uint8_t>> in; // live messages of the stream I watch, for the worker
Picture captured, shown; bool hasCaptured = false, hasShown = false;
Pad pads[3];                         // my console's ports 1..3 as the guests last sent them
uint8_t* inputBlock = nullptr;       // VEmu's input block: u64 change counter, then one u32 mask per port
int sentKbit = 0, sentPictures = 0, gotPictures = 0;
int labMask = -1;                    // lab tests: buttons to send instead of the keyboard's, or -1
int16_t labSticks[4]{};              // ... and sticks with them
std::atomic<int> layout{0};          // 1: the build the texture lookups were made for, -1: another one
std::atomic<bool> busy{false};
std::atomic<bool> behind{false};     // the connection to someone watching my game is behind: make no new picture
std::atomic<bool> noCodec{false};    // the last try to start a video encoder or decoder failed
// Cisco's OpenH264 library as Cisco hands it out (https://ciscobinary.openh264.org/openh264-2.7.0-win64.dll.bz2,
// unpacked). The player puts it in the Folder Sync folder; only this exact file is loaded.
// shortcut: one pinned version, a newer Cisco file is refused until its name and hash are added here.
constexpr char openH264File[] = "openh264-2.7.0-win64.dll";
constexpr char openH264Hash[] = "0ef5e7f3b38753b15c13afa0418d4d7805fa228e6adfd3e425bbf758cff1c288";
std::vector<int> peersNow;           // network thread only
bool started = false;                // network thread only
struct VideoPiece { std::vector<uint8_t> body; uint8_t mask; };
std::deque<VideoPiece> videoQueue;   // network thread only: reliable video slices waiting for GNS headroom
size_t videoQueueBytes = 0;          // network thread only
std::deque<std::pair<int, std::string>> controlQueue; // network thread only: JSON control waiting for headroom
std::deque<std::pair<int, std::vector<uint8_t>>> netQueue; // network thread only, host: netplay messages to pass on
size_t netQueueBytes[4]{};           // ... and their bytes for each slot
int npAt = -1;                       // network thread only: the owner whose game I told the host I run myself

// ---------------------------------------------------------------- helpers
const char* Who(int slot) {
    static const char* names[] = {"The host", "Guest 1", "Guest 2", "Guest 3"};
    return names[slot & 3];
}
int PortOf(const Stream& stream, int slot) { // 1..3, or 0 when that player has no seat
    for (int i = 0; i < 3; ++i) if (stream.seats[i] == slot) return i + 1;
    return 0;
}
std::string Con(int owner, const Stream& s) {
    json con{{"op", "con"}, {"owner", owner}, {"on", s.on}, {"join", s.join}, {"tv", s.tv}, {"seats", {s.seats[0], s.seats[1], s.seats[2]}}};
    if (s.net) {
        con["net"] = {s.net.rom, s.net.size, s.net.core, s.net.coreFile};
        if (!s.net.bios.empty()) con["bios"] = s.net.bios;
        if (!s.net.romName.empty()) con["romName"] = s.net.romName;
    }
    if (!s.system.empty()) con["sys"] = s.system;
    if (!s.game.empty()) con["game"] = s.game;
    return con.dump(-1, ' ', false, json::error_handler_t::replace); // tv comes from another player
}
bool SendText(int slot, const std::string& text) {
    // In order per player; one player's busy connection never holds up the messages for another.
    const bool waiting = std::any_of(controlQueue.begin(), controlQueue.end(), [&](const auto& entry) { return entry.first == slot; });
    if (!waiting && EmuSend(slot, false, {reinterpret_cast<const uint8_t*>(text.data()), text.size()}, true)) return true;
    if (controlQueue.size() < 64) { controlQueue.emplace_back(slot, text); return true; }
    Log(std::string("emu: too many messages are waiting; one for ") + Who(slot) + " was dropped");
    return false;
}
void TellLua(int owner, const Stream& s) {
    build::ToLua(json{{"t", "emuCon"}, {"owner", owner}, {"on", s.on}, {"tv", s.tv}}.dump(-1, ' ', false, json::error_handler_t::replace));
}
// VEmu's input block (0.9.9 and 1.1.1): u64 change counter, u32 buttons per port at +0x08, then i16 stick axes at
// +0x18 + 2 * (4 * port + 2 * stick + axis), which its emulator hands the core as libretro's analog sticks.
void WriteMask(int port, const Pad& pad = {}) { // lock held
    if (!inputBlock) return;
    *reinterpret_cast<volatile uint32_t*>(inputBlock + 8 + 4 * port) = pad.mask;
    for (int axis = 0; axis < 4; ++axis) *reinterpret_cast<volatile int16_t*>(inputBlock + 0x18 + 2 * (4 * port + axis)) = pad.axes[axis];
    InterlockedIncrement64(reinterpret_cast<volatile LONG64*>(inputBlock));
}
void Press(int from, uint16_t mask, const int16_t (&axes)[4]) { // lock held: buttons and sticks from the player in this slot
    const int port = PortOf(mine, from);
    if (!port) return;
    pads[port - 1] = {mask, Clock::now()};
    std::copy(axes, axes + 4, pads[port - 1].axes);
    WriteMask(port, pads[port - 1]);
}
void Seat(int from, bool want) { // lock held: a player asks for, or gives up, a seat at my console
    if (from < 0 || from > 3 || from == self) return;
    const int port = PortOf(mine, from);
    if (want == (port != 0)) return;
    if (!want) mine.seats[port - 1] = -1;
    else if (mine.on && mine.join) { for (int& seat : mine.seats) if (seat < 0) { seat = from; break; } }
    const int now = PortOf(mine, from);
    if (now != port) Log(std::string("emu: ") + Who(from) + (now ? " joined my game as player " + std::to_string(now + 1) : " stopped playing in my game"));
    announce = true;
}
// Host: does anybody still need that console's pictures? (A player running the game itself does not.)
void HostNeed(int owner, bool key) { // lock held
    const bool on = (subs[owner] & ~locals[owner]) != 0;
    if (owner == 0) { need = on; wantKey |= key && on; }
    else SendText(owner, json{{"op", "need"}, {"on", on}}.dump());
}
// Host: a player starts or stops watching a stream.
void HostSub(int slot, int owner, bool on) { // lock held
    if (owner < 0 || owner > 3 || owner == slot || !(owner == 0 ? mine.on : streams[owner].on)) return;
    const uint8_t bit = static_cast<uint8_t>(1 << slot);
    if (on == ((subs[owner] & bit) != 0)) return;
    subs[owner] = static_cast<uint8_t>(on ? subs[owner] | bit : subs[owner] & ~bit);
    if (!on && (locals[owner] & bit)) { // gone from the TV: its own emulator stops too
        locals[owner] = static_cast<uint8_t>(locals[owner] & ~bit);
        if (owner == 0) net::Guest(slot, false); else SendText(owner, json{{"op", "np"}, {"from", slot}, {"want", false}}.dump());
    }
    HostNeed(owner, on);
    if (on) return;
    if (owner == 0) Seat(slot, false); else SendText(owner, json{{"op", "seat"}, {"from", slot}, {"want", false}}.dump());
}
// Host: a player at a console starts or stops running that game on their own emulator.
void HostNp(int slot, int owner, bool want) { // lock held
    if (owner < 0 || owner > 3 || owner == slot) return;
    const Stream& stream = owner == 0 ? mine : streams[owner];
    if (want && (!(subs[owner] >> slot & 1) || !stream.net || !PortOf(stream, slot))) return; // only a seated player, at a console that offers it
    const uint8_t bit = static_cast<uint8_t>(1 << slot);
    if (want == ((locals[owner] & bit) != 0)) return;
    locals[owner] = static_cast<uint8_t>(want ? locals[owner] | bit : locals[owner] & ~bit);
    HostNeed(owner, !want); // back on the video way: start it with a key picture
    if (owner == 0) net::Guest(slot, want); else SendText(owner, json{{"op", "np"}, {"from", slot}, {"want", want}}.dump());
}
void Forget(int owner) { // lock held: that player's console is off or the player left
    const bool was = streams[owner].on;
    streams[owner] = {};
    subs[owner] = locals[owner] = 0;
    if (subscribed == owner) subscribed = -1;
    if (was) TellLua(owner, streams[owner]);
}

// UTexture -> render-thread FTextureResource (+0xA0) -> FRHITexture (+0x10) -> GetNativeResource() (vtable slot 7)
void* NativeResource(uintptr_t texture) {
    __try {
        const auto resource = *reinterpret_cast<uintptr_t*>(texture + 0xA0);
        if (!resource) return nullptr;
        const auto rhi = *reinterpret_cast<uintptr_t*>(resource + 0x10);
        if (!rhi) return nullptr;
        using Getter = void* (*)(void*);
        return (*reinterpret_cast<Getter**>(rhi))[7](reinterpret_cast<void*>(rhi));
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
bool Describe(void* native, ID3D11Texture2D** texture, D3D11_TEXTURE2D_DESC* desc) {
    __try {
        if (FAILED(static_cast<IUnknown*>(native)->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(texture)))) return false;
        (*texture)->GetDesc(desc);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// A game texture we may read or paint: plain BGRA, 16..1024 a side.
ID3D11Texture2D* Texture(uintptr_t object, D3D11_TEXTURE2D_DESC& d) {
    ID3D11Texture2D* texture = nullptr;
    void* native = object ? NativeResource(object) : nullptr;
    if (!native || !Describe(native, &texture, &d)) return nullptr;
    const bool bgra = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    if (bgra && d.SampleDesc.Count == 1 && d.Width >= 16 && d.Width <= 1024 && d.Height >= 16 && d.Height <= 1024) return texture;
    texture->Release();
    return nullptr;
}

// ---------------------------------------------------------------- worker: VEmu's shared memory
struct Blocks {
    uint8_t* audio = nullptr; uint64_t capacity = 0, at = 0, seen = 0;
    Clock::time_point moved{}, tried{};
    void Close() {
        std::lock_guard lock(m);
        if (inputBlock) { for (int port = 1; port <= 3; ++port) WriteMask(port); UnmapViewOfFile(inputBlock); inputBlock = nullptr; }
        if (audio) { UnmapViewOfFile(audio); audio = nullptr; }
        capacity = at = 0;
    }
    static uint8_t* Map(const std::wstring& name, DWORD access, size_t atLeast) {
        HANDLE handle = OpenFileMappingW(access, FALSE, name.c_str());
        if (!handle) return nullptr;
        auto* view = static_cast<uint8_t*>(MapViewOfFile(handle, access, 0, 0, 0));
        CloseHandle(handle);
        MEMORY_BASIC_INFORMATION info{};
        if (view && (!VirtualQuery(view, &info, sizeof(info)) || info.RegionSize < atLeast)) { UnmapViewOfFile(view); view = nullptr; }
        return view;
    }
    // VEmu names its blocks Local\lcpp_<game pid>_<n>_<part>, with a new n for every cartridge start.
    // shortcut: looks at n up to 512, a game that started more cartridges than that in one run gets no sound or
    // guest buttons until it restarts; raise the limit if that is ever hit.
    void Open() {
        Close();
        tried = moved = Clock::now();
        const std::wstring base = L"Local\\lcpp_" + std::to_wstring(GetCurrentProcessId()) + L"_";
        int newest = 0;
        for (int n = 1; n <= 512; ++n) {
            HANDLE handle = OpenFileMappingW(FILE_MAP_READ, FALSE, (base + std::to_wstring(n) + L"_input").c_str());
            if (handle) { newest = n; CloseHandle(handle); }
        }
        if (!newest) return;
        auto* input = Map(base + std::to_wstring(newest) + L"_input", FILE_MAP_READ | FILE_MAP_WRITE, 0x18 + 2 * 4 * 4); // up to the 4th port's sticks
        auto* sound = Map(base + std::to_wstring(newest) + L"_audio", FILE_MAP_READ, 0xC0);
        if (sound) {
            MEMORY_BASIC_INFORMATION info{}; VirtualQuery(sound, &info, sizeof(info));
            const uint64_t size = *reinterpret_cast<uint64_t*>(sound + 0x98);
            if (std::memcmp(sound + 0xA8, "CLPP_RNG", 8) == 0 && size >= 16384 && size % 4 == 0 && info.RegionSize >= 0xC0 && size <= info.RegionSize - 0xC0) capacity = size;
            else { UnmapViewOfFile(sound); sound = nullptr; }
        }
        audio = sound;
        std::lock_guard lock(m);
        inputBlock = input;
    }
    // The next 20 ms of the game's sound, if VEmu has written that much.
    bool Read(int16_t* pcm) {
        if (!audio) return false;
        const uint64_t write = *reinterpret_cast<volatile uint64_t*>(audio) & ~3ull;
        const uint64_t frame = media::audioFrame * 4;
        if (write != seen) { seen = write; moved = Clock::now(); }
        if (!at || write < at || write - at > 48000 * 4 / 5) at = write; // start at the live edge; skip ahead when 200 ms behind
        if (write - at < frame) return false;
        const uint64_t offset = at % capacity, first = std::min(frame, capacity - offset);
        std::memcpy(pcm, audio + 0xC0 + offset, first);
        std::memcpy(reinterpret_cast<uint8_t*>(pcm) + first, audio + 0xC0, frame - first);
        at += frame;
        return true;
    }
};

// ---------------------------------------------------------------- worker: this player's buttons
// libretro's buttons (bit = its id: B Y Select Start Up Down Left Right A X L R L2 R2 L3 R3) and the analog sticks
// (left x, left y, right x, right y; y down is positive, as in libretro), from the layout this player set in VEmu for
// that kind of console (keymap.h). The N64 needs both: Z is L2, the control stick the left stick.
keymap::Layout controls;            // worker only
std::string controlsFor = "\n";     // worker only: the "<system>|<game>" it was read for (none yet)
std::string controlsFrom;           // lock m: where the layout came from, for the menu
int padInUse = -1;                  // lock m: the XInput slot read last (0..3), or -1
void LoadControls(const std::string& system, const std::string& game) { // worker
    const fs::path folder = Path(Service().Snapshot().settings.emulation) / "keymaps";
    std::map<std::string, std::string> lines;
    const auto read = [&](const std::string& name) {
        std::error_code failed;
        if (system.empty() || !fs::is_regular_file(folder / Path(name), failed)) return false;
        std::ifstream input(folder / Path(name), std::ios::binary);
        if (!input) return false;
        keymap::Lines(std::string(std::istreambuf_iterator<char>(input), {}), lines);
        return true;
    };
    const bool own = read(system + ".ini") && !lines.empty();
    if (!own) { lines.clear(); keymap::Lines(keymap::Defaults(system), lines); }
    std::string from = own ? "VEmu's " + system + ".ini" : "the usual keys (VEmu has no layout for " + (system.empty() ? std::string("this console") : system) + " here)";
    if (!game.empty() && read(system + "." + game + ".ini")) from += ", with " + system + "." + game + ".ini";
    controls = keymap::Build(lines);
    Log("emu: my controls at this console: " + from + " (" + std::to_string(controls.binds.size()) + " bindings)");
    std::lock_guard lock(m);
    controlsFrom = from;
}
float Thumb(const XINPUT_STATE& state, int axis) { // -1..1 past a 20 % dead zone (VEmu's default), y up as XInput gives it
    const SHORT raw[4] = {state.Gamepad.sThumbLX, state.Gamepad.sThumbLY, state.Gamepad.sThumbRX, state.Gamepad.sThumbRY};
    const float value = std::max<int>(raw[axis], -0x7fff) / 32767.0f;
    return std::abs(value) < 0.2f ? 0.0f : (value - std::copysign(0.2f, value)) / 0.8f;
}
bool ReadPad(XINPUT_STATE& state) { // worker: the chosen gamepad (keys::pad)
    static Clock::time_point look{};
    static int slot = -1;
    const int choice = keys::pad.load();
    if (slot >= 0 && choice >= 0 && (choice == 0 || choice == slot + 1) && XInputGetState(slot, &state) == ERROR_SUCCESS) return true;
    slot = -1;
    if (choice >= 0 && Clock::now() >= look) { // asking for a controller that is not there is slow, so only every 2 s
        look = Clock::now() + std::chrono::seconds(2);
        for (int i = choice ? choice - 1 : 0; i < (choice ? choice : 4) && slot < 0; ++i) if (XInputGetState(i, &state) == ERROR_SUCCESS) slot = i;
    }
    std::lock_guard lock(m);
    padInUse = slot;
    return slot >= 0;
}
uint16_t ReadButtons(int16_t axes[4]) {
    using keymap::From;
    uint16_t mask = 0;
    float sticks[4]{};
    XINPUT_STATE state{};
    const bool pad = ReadPad(state);
    const int menuVk = keys::Key(keys::menu.load()), seatVk = keys::Key(keys::seat.load());
    for (const auto& bind : controls.binds) {
        float value = 0;
        switch (bind.from) {
        case From::Key: if (bind.code == menuVk || bind.code == seatVk) continue; value = GetAsyncKeyState(bind.code) & 0x8000 ? 1.0f : 0.0f; break;
        case From::Button: value = pad && (state.Gamepad.wButtons & bind.code) ? 1.0f : 0.0f; break;
        case From::LeftTrigger: value = pad ? state.Gamepad.bLeftTrigger / 255.0f : 0; break;
        case From::RightTrigger: value = pad ? state.Gamepad.bRightTrigger / 255.0f : 0; break;
        case From::Axis: value = pad ? Thumb(state, bind.code) : 0; break;
        case From::AxisDir: value = pad ? std::max(0.0f, Thumb(state, bind.code) * static_cast<float>(bind.sign)) : 0; break;
        }
        const bool trigger = bind.from == From::LeftTrigger || bind.from == From::RightTrigger;
        if (bind.button >= 0) { if (value > (trigger ? XINPUT_GAMEPAD_TRIGGER_THRESHOLD / 255.0f : 0.5f)) mask |= static_cast<uint16_t>(1 << bind.button); }
        else if (bind.stick >= 0) sticks[bind.stick] += (bind.from == From::Axis && bind.code % 2 ? -value : value) * bind.scale; // a pad's y up is libretro's y down
    }
    if (pad && !controls.stickBound) { // a layout without the left stick (SNES and the like): it works the D-pad
        if (Thumb(state, 1) > 0.5f) mask |= 1 << 4;
        if (Thumb(state, 1) < -0.5f) mask |= 1 << 5;
        if (Thumb(state, 0) < -0.5f) mask |= 1 << 6;
        if (Thumb(state, 0) > 0.5f) mask |= 1 << 7;
    }
    for (int axis = 0; axis < 4; ++axis) axes[axis] = static_cast<int16_t>(std::clamp(sticks[axis], -1.0f, 1.0f) * 0x7fff);
    return mask;
}
bool GameInFront() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// ---------------------------------------------------------------- worker
uint16_t Number(const std::vector<uint8_t>& packet) { return static_cast<uint16_t>(packet[4] | packet[5] << 8); }
void Push(std::vector<uint8_t> body, bool reliable) {
    std::lock_guard lock(m);
    if (out.size() < 400) out.push_back({std::move(body), reliable}); // the network thread is not sending: drop
}
// The next picture of the watched game, from the video (worker) or from the game run on this PC (its runner).
void Show(Picture& picture, int owner) {
    std::lock_guard lock(m);
    if (picture.w != toldW || picture.h != toldH) { // Lua makes the texture the TV shows, in this size
        toldW = picture.w; toldH = picture.h;
        build::ToLua(json{{"t", "emuSize"}, {"owner", owner}, {"w", toldW}, {"h", toldH}}.dump());
    }
    shown.bgra.swap(picture.bgra); shown.w = picture.w; shown.h = picture.h; hasShown = true;
}
// Network thread: a netplay message for the player in `target`, about `owner`'s game. A client's goes by the host.
bool SendNet(int owner, int target, std::span<const uint8_t> message) {
    std::vector<uint8_t> body{Net, static_cast<uint8_t>(owner), static_cast<uint8_t>(self & 3), static_cast<uint8_t>(target)};
    body.insert(body.end(), message.begin(), message.end());
    return EmuSend(host ? target : 0, true, body, true);
}
// Network thread, host: pass a netplay message on. None may be lost or overtaken, so what the connection does not
// take now waits here. A player far too slow loses the lot: its game notices the hole and asks for a fresh state.
void Relay(int target, std::vector<uint8_t> body) {
    if (!netQueueBytes[target] && EmuSend(target, true, body, true)) return;
    if (netQueueBytes[target] + body.size() > 2 * 1024 * 1024) {
        std::erase_if(netQueue, [&](const auto& entry) { return entry.first == target; });
        netQueueBytes[target] = 0;
        Log(std::string("emu: netplay messages for ") + Who(target) + " piled up and were dropped");
        return;
    }
    netQueueBytes[target] += body.size();
    netQueue.emplace_back(target, std::move(body));
}
bool IsHash(const std::string& text) {
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
// A core's plain file name in VEmu's cores folder, from another player: no folder, no "..", nothing but a core.
bool IsCoreFile(const std::string& text) {
    return text.size() > 13 && text.size() <= 64 && text.ends_with("_libretro.dll")
        && std::all_of(text.begin(), text.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.'; })
        && text.find("..") == std::string::npos;
}
void Complain(const std::string& what, const std::string& error) { // at most one log line every 10 s
    static Clock::time_point next{};
    if (Clock::now() < next) return;
    next = Clock::now() + std::chrono::seconds(10);
    Log("emu: " + what + (error.empty() ? "" : ": " + error));
}

// Worker: hands the OpenH264 library to the video code once the player has put it in the Folder Sync folder.
bool NameCodec() { // true on the call that finds it
    static bool named = false, refused = false;
    if (named) return false;
    try {
        const auto file = StateDirectory() / openH264File;
        std::error_code failed;
        if (!fs::is_regular_file(file, failed)) return false;
        if (Hash(file) == openH264Hash) { media::SetOpenH264(file.wstring()); named = true; Log(std::string("emu: found ") + openH264File); return true; }
        if (!refused) { refused = true; Log(std::string("emu: ") + openH264File + " in the Folder Sync folder is not Cisco's file and is not used"); }
    } catch (const std::exception&) {}
    return false;
}

void Work() {
    {
        wchar_t path[32768]{};
        std::string hash;
        try { if (GetModuleFileNameW(nullptr, path, 32768)) hash = HashProgram(path); } catch (const std::exception&) {}
        layout.store(hash == votvBuild ? 1 : -1);
        if (layout.load() < 0) Log("emu: this game build is not VotV 0.9.0n, so game pictures cannot be sent or shown");
        NameCodec();
        wchar_t choice[16]{}; // lab tests: "windows" or "openh264" instead of choosing by what this computer has
        if (GetEnvironmentVariableW(L"VOTV_FOLDER_SYNC_H264", choice, 16)) {
            const int forced = !wcscmp(choice, L"openh264") ? 2 : !wcscmp(choice, L"windows") ? 1 : 0;
            media::ForceVideoCodec(forced, forced);
            if (forced) Log(forced == 2 ? "emu: lab switch, video through OpenH264 only" : "emu: lab switch, video through Windows only");
        }
    }
    std::unique_ptr<media::VideoEncoder> encoder;
    std::unique_ptr<media::AudioEncoder> voice;
    std::unique_ptr<media::VideoDecoder> decoder;
    std::unique_ptr<media::AudioDecoder> ear;
    std::unique_ptr<media::AudioPlayer> player;
    Blocks blocks;
    const auto begun = Clock::now();
    Clock::time_point lastKey{}, lastAsk{}, lastButtons{}, second = begun;
    Clock::time_point encoderRetry{}, decoderRetry{}; // after a failed start, the next try (not once per picture)
    auto askEvery = std::chrono::seconds(1);
    int encW = 0, encH = 0, decodingFor = -1, toldPort = 0, unseen = 0;
    int barren = 0;        // pictures given to this encoder since it last gave one back
    bool pictured = false; // this decoder has shown a picture
    int bytes = 0, pictures = 0, received = 0, heard = 0, seconds = 0;
    uint16_t videoNumber = 0, soundNumber = 0, next = 0, soundNext = 0, lastMask = 0;
    int16_t lastAxes[4]{};
    bool forceKey = false, waitKey = true, soundStarted = false, f9 = false;
    float playing = -1;
    std::vector<uint8_t> decoded, videoPart;
    for (;;) {
        Picture frame; bool got = false, sending = false, key = false, stale = false, joinable = false, seated = false;
        int watching = -1, slot = -1, port = 0, lab = -1; float loud = 0; int16_t labAxes[4]{};
        std::string system, game; // of the console watched
        std::deque<std::vector<uint8_t>> packets;
        {
            std::unique_lock lock(m);
            wake.wait_for(lock, milliseconds(4), [] { return hasCaptured || !in.empty(); });
            sending = need && mine.on; slot = self; watching = subscribed; loud = volume; lab = labMask; std::copy(std::begin(labSticks), std::end(labSticks), labAxes);
            if (hasCaptured) { frame.bgra.swap(captured.bgra); frame.w = captured.w; frame.h = captured.h; hasCaptured = false; got = true; }
            for (int seat : mine.seats) seated |= seat >= 0 && mine.on; // a guest plays: its buttons need VEmu's input block
            if (sending || seated) { stale = blocksStale; blocksStale = false; }
            if (sending && got) { key = wantKey; wantKey = false; } // only with a picture to encode, or the request is lost
            packets.swap(in);
            if (watching >= 0) { port = PortOf(streams[watching], slot); joinable = streams[watching].join; system = streams[watching].system; game = streams[watching].game; }
            for (int i = 0; i < 3; ++i) { // a guest left, or its buttons stopped coming: let go of everything
                if (pads[i].Held() && (mine.seats[i] < 0 || Clock::now() - pads[i].at > milliseconds(500))) { pads[i] = {}; WriteMask(i + 1); }
                // ... and of a button the owner's own gamepad left down on a free port: VEmu cannot do it itself now (GuestPorts)
                else if (seated && mine.seats[i] < 0 && inputBlock && (*reinterpret_cast<volatile uint32_t*>(inputBlock + 8 + 4 * (i + 1))
                    || *reinterpret_cast<volatile uint64_t*>(inputBlock + 0x18 + 8 * (i + 1)))) WriteMask(i + 1); // its 4 sticks in one read
            }
        }
        GuestPorts(seated);
        seatKey.store(watching >= 0 && (port || joinable));
        const auto now = Clock::now();

        // ---- my console, sent to the players watching it
        if (sending && slot >= 0) {
            if (got) {
                if ((!encoder || encW != frame.w || encH != frame.h) && now >= encoderRetry) {
                    std::string error;
                    NameCodec();
                    encoder = media::VideoEncoder::Create(frame.w, frame.h, 30, 450000, &error);
                    encW = frame.w; encH = frame.h; forceKey = true; barren = 0;
                    if (!encoder) { noCodec.store(true); Complain("cannot start the video encoder", error); encoderRetry = now + std::chrono::seconds(5); }
                }
                key |= forceKey;
                if (key && !forceKey && now - lastKey < milliseconds(500)) key = false; // one was just sent
                std::vector<media::VideoPacket> made;
                if (encoder && !encoder->Encode(frame.bgra.data(), std::chrono::duration_cast<std::chrono::microseconds>(now - begun).count(), key, made)) {
                    Complain("the video encoder failed and is started again", {});
                    encoder.reset(); encoderRetry = now + std::chrono::seconds(1);
                } else if (encoder && made.empty() && ++barren > 45) { // Proton: a Windows encoder that starts and never gives a picture
                    Complain("the video encoder gives no pictures", {});
                    encoder.reset(); noCodec.store(true); encoderRetry = now + std::chrono::seconds(5);
                } else if (encoder) {
                    if (key) { lastKey = now; forceKey = false; }
                    if (!made.empty()) { barren = 0; noCodec.store(false); }
                    for (auto& picture : made) {
                        // shortcut: a picture over 32000 bytes is skipped (key pictures measured 8-16 KB); raise this
                        // limit if larger pictures are ever sent.
                        if (picture.bytes.size() > 32000) { forceKey = true; continue; }
                        for (size_t off = 0; off < picture.bytes.size();) {
                            const size_t take = std::min(maxVideoSlice, picture.bytes.size() - off);
                            const uint8_t flags = static_cast<uint8_t>((picture.key ? FlagKey : 0)
                                | (off + take < picture.bytes.size() ? FlagMore : 0) | (off > 0 ? FlagCont : 0) | (off / maxVideoSlice) << 3);
                            std::vector<uint8_t> body{Video, static_cast<uint8_t>(slot), 0, flags,
                                static_cast<uint8_t>(videoNumber), static_cast<uint8_t>(videoNumber >> 8), static_cast<uint8_t>(frame.w), static_cast<uint8_t>(frame.w >> 8),
                                static_cast<uint8_t>(frame.h), static_cast<uint8_t>(frame.h >> 8)};
                            body.insert(body.end(), picture.bytes.begin() + static_cast<ptrdiff_t>(off), picture.bytes.begin() + static_cast<ptrdiff_t>(off + take));
                            bytes += static_cast<int>(body.size());
                            Push(std::move(body), true);
                            off += take;
                        }
                        ++pictures; ++videoNumber;
                    }
                }
            }
            if (!voice) { std::string error; voice = media::AudioEncoder::Create(64000, &error); if (!voice) Complain("cannot start the sound encoder", error); }
            int16_t pcm[media::audioFrame * media::audioChannels];
            std::vector<uint8_t> packet;
            for (int i = 0; voice && i < 8 && blocks.Read(pcm); ++i) {
                packet.clear();
                if (!voice->Encode(pcm, packet)) break;
                std::vector<uint8_t> body{Sound, static_cast<uint8_t>(slot), 0, 0, static_cast<uint8_t>(soundNumber), static_cast<uint8_t>(soundNumber >> 8)};
                body.insert(body.end(), packet.begin(), packet.end());
                bytes += static_cast<int>(body.size()); ++soundNumber;
                Push(std::move(body), false);
            }
        } else if (encoder || voice) {
            encoder.reset(); voice.reset();
        }
        if ((sending || seated) && slot >= 0) {
            // VEmu makes new blocks when a cartridge starts: look again when told so, or when the sound stands still
            if (stale || ((!blocks.audio || now - blocks.moved > std::chrono::seconds(2)) && now - blocks.tried > std::chrono::seconds(2))) blocks.Open();
            int16_t unused[media::audioFrame * media::audioChannels];
            if (!sending) while (blocks.Read(unused)) {} // nobody watches (the guests run the game themselves): only follow the sound, to see the blocks are alive
        } else if (blocks.audio || inputBlock) blocks.Close();

        // ---- another player's console, shown here
        if (watching != decodingFor) {
            decodingFor = watching;
            decoder.reset(); ear.reset(); player.reset();
            videoPart.clear();
            waitKey = true; soundStarted = false; playing = -1; unseen = 0;
            std::lock_guard lock(m); toldW = toldH = 0;
        }
        if (watching >= 0) {
            auto show = [&](std::vector<uint8_t>& packet) {
                next = static_cast<uint16_t>(Number(packet) + 1); waitKey = false;
                if (!decoder) {
                    if (now < decoderRetry) return;
                    std::string error;
                    NameCodec();
                    decoder = media::VideoDecoder::Create(&error);
                    pictured = false;
                    if (!decoder) { noCodec.store(true); Complain("cannot start the video decoder", error); decoderRetry = now + std::chrono::seconds(5); return; }
                    if (!(packet[3] & 1)) { waitKey = true; return; } // made late, in the middle of the stream: it needs a key picture first
                }
                int w = 0, h = 0;
                if (!decoder->Decode(packet.data() + 10, packet.size() - 10, decoded, w, h)) {
                    if (++unseen > 45) {
                        unseen = 0; waitKey = true;
                        if (!pictured) { // Proton: a Windows decoder that starts and never gives a picture
                            Complain("the video decoder gives no pictures", {});
                            decoder.reset(); noCodec.store(true); decoderRetry = now + std::chrono::seconds(5);
                        }
                    }
                    return;
                }
                if (!pictured) { pictured = true; noCodec.store(false); }
                unseen = 0; ++received; askEvery = std::chrono::seconds(1);
                Picture picture;
                picture.w = std::min(w, packet[6] | packet[7] << 8); picture.h = std::min(h, packet[8] | packet[9] << 8); // the encoder may have padded it
                if (picture.w < 16 || picture.h < 16) return;
                if (picture.w == w) { decoded.resize(size_t(w) * 4 * picture.h); picture.bgra.swap(decoded); }
                else {
                    picture.bgra.resize(size_t(picture.w) * 4 * picture.h);
                    for (int y = 0; y < picture.h; ++y) std::memcpy(picture.bgra.data() + size_t(y) * picture.w * 4, decoded.data() + size_t(y) * w * 4, size_t(picture.w) * 4);
                }
                Show(picture, watching);
            };
            const bool local = localPlay.load(); // the game runs on this PC: what still arrives of the video is not shown
            if (local) { packets.clear(); videoPart.clear(); waitKey = true; soundStarted = false; } // the sound numbers run on meanwhile
            for (auto& packet : packets) {
                if (packet[0] == Video && packet.size() > 10) {
                    const uint8_t flags = packet[3];
                    std::vector<uint8_t>* ready = nullptr;
                    if (flags & FlagCont) {
                        // every slice before the last is full, so the bytes held say which slice must come next
                        if (!videoPart.empty() && Number(videoPart) == Number(packet) && (videoPart.size() - 10) % maxVideoSlice == 0
                            && (videoPart.size() - 10) / maxVideoSlice == size_t(flags >> 3) && videoPart.size() + packet.size() - 10 <= 64000) {
                            videoPart.insert(videoPart.end(), packet.begin() + 10, packet.end());
                            if (!(flags & FlagMore)) ready = &videoPart;
                        } else { videoPart.clear(); waitKey = true; }
                    } else if (flags & FlagMore) {
                        videoPart = std::move(packet);
                    } else {
                        videoPart.clear();
                        ready = &packet;
                    }
                    if (ready) {
                        if ((*ready)[3] & FlagKey) show(*ready);                      // a key picture: start (again) from here
                        else if (!waitKey && Number(*ready) == next) show(*ready);
                        else waitKey = true;                                          // one was dropped on the way: wait for a key picture
                        if (ready == &videoPart) videoPart.clear();
                    }
                } else if (packet[0] == Sound && packet.size() > 6) {
                    std::string error;
                    if (!ear) ear = media::AudioDecoder::Create(&error);
                    if (!player) player = media::AudioPlayer::Create(&error);
                    if (!ear || !player) { Complain("cannot play the game's sound", error); continue; }
                    const uint16_t number = Number(packet);
                    const int16_t gap = soundStarted ? static_cast<int16_t>(number - soundNext) : 0;
                    if (gap < 0) continue;
                    int16_t pcm[media::audioFrame * media::audioChannels];
                    for (int i = 0; i < std::min<int>(gap, 3); ++i) if (ear->Decode(nullptr, 0, pcm)) player->Push(pcm); // cover what was lost
                    if (ear->Decode(packet.data() + 6, packet.size() - 6, pcm)) { player->Push(pcm); ++heard; }
                    soundNext = static_cast<uint16_t>(number + 1); soundStarted = true;
                }
            }
            // Ask for a key picture, less and less often while none comes (each one costs the owner bandwidth).
            if (waitKey && !local && now - lastAsk > askEvery) {
                lastAsk = now; askEvery = std::min(askEvery * 2, std::chrono::seconds(8));
                std::lock_guard lock(m); askKey = true;
            }
            if (player && loud != playing) { playing = loud; player->SetVolume(loud, loud); }

            // ---- playing along: the seat key (F9 unless changed) takes or leaves a seat, and my buttons go to the console's owner
            const bool front = GameInFront();
            const int combo = keys::seat.load();
            const bool down = front && (GetAsyncKeyState(keys::Key(combo)) & 0x8000) && keys::Held(combo, true);
            if (down && !f9 && (port || joinable)) { std::lock_guard lock(m); seatAsk = port ? -1 : 1; }
            f9 = down;
            if (port) {
                // read again with each seat taken (the player may have changed it in VEmu since) and when the game changes
                if (!toldPort || system + "|" + game != controlsFor) { controlsFor = system + "|" + game; LoadControls(system, game); }
                int16_t axes[4]{};
                const uint16_t mask = lab >= 0 ? static_cast<uint16_t>(lab) : front ? ReadButtons(axes) : 0;
                if (lab >= 0) std::copy(std::begin(labAxes), std::end(labAxes), axes);
                bool moved = false; // in the steps true netplay keeps (1/256), and at most every 16 ms
                for (int axis = 0; axis < 4; ++axis) moved |= axes[axis] >> 8 != lastAxes[axis] >> 8;
                if (mask != lastMask || (moved && now - lastButtons >= milliseconds(16)) || now - lastButtons >= milliseconds(50)) {
                    lastMask = mask; lastButtons = now; std::copy(axes, axes + 4, lastAxes);
                    std::vector<uint8_t> packet{Buttons, static_cast<uint8_t>(watching), 0, 0, static_cast<uint8_t>(mask), static_cast<uint8_t>(mask >> 8)};
                    for (const int16_t axis : axes) { packet.push_back(static_cast<uint8_t>(axis)); packet.push_back(static_cast<uint8_t>(axis >> 8)); }
                    Push(std::move(packet), false); // the sticks after the buttons: a build from before them reads the buttons only
                }
            }
        }
        if (port != toldPort) { // Lua takes the walking controls away while this player holds a seat
            toldPort = port;
            build::ToLua(json{{"t", "emuPlay"}, {"on", port != 0}}.dump());
        }
        if (now - second >= std::chrono::seconds(1)) {
            second = now;
            if (noCodec.load() && NameCodec()) { noCodec.store(false); encoderRetry = decoderRetry = {}; } // the player just put the file there
            if (++seconds % 10 == 0 && (pictures || received || heard)) { // a line every 10 s while a game is sent or watched
                const auto link = LinkStatus();
                Log("emu: last second: sent " + std::to_string(pictures) + " pictures, " + std::to_string(bytes * 8 / 1000) + " kbit; shown "
                    + std::to_string(received) + " pictures, " + std::to_string(heard) + " sound packets, " + std::to_string(player ? player->QueuedMs() : 0)
                    + " ms of sound waiting, " + std::to_string(player ? player->Gaps() : 0) + " sound gaps so far"
                    + (link.empty() ? "" : "; " + link));
            }
            heard = 0;
            std::lock_guard lock(m);
            sentKbit = bytes * 8 / 1000; sentPictures = pictures; gotPictures = received;
            bytes = pictures = received = 0;
        }
    }
}

}

void ShowLocal(int owner, const uint8_t* bgra, int width, int height) {
    { std::lock_guard lock(m); if (owner < 0 || owner != subscribed) return; } // this player walked on to another TV
    Picture picture; picture.w = width; picture.h = height;
    picture.bgra.assign(bgra, bgra + size_t(width) * 4 * height);
    Show(picture, owner);
}
float Volume() { std::lock_guard lock(m); return volume; }
int Painted() { return painted.load(); }

// ---------------------------------------------------------------- network thread
bool FromLua(const std::string& line) {
    auto message = json::parse(line, nullptr, false);
    if (!message.is_object() || !message["t"].is_string()) return false;
    const auto type = message["t"].get<std::string>();
    if (type.rfind("emu", 0) != 0) return false;
    try {
        if (!started) { started = true; std::thread(Work).detach(); }
        if (type == "emu") { // the console running a game here, or none
            const auto next = message.value("rom", std::string());
            if (next != rom) { rom = next; Service().PlayingRom(rom); Log(rom.empty() ? "emu: no game running here" : "emu: this game runs " + rom); }
            net::Console(message.value("k", std::string()).empty() ? std::string() : next, message.value("core", std::string()));
            std::lock_guard lock(m);
            mine.on = !message.value("k", std::string()).empty();
            mine.tv = message.value("tv", std::string()).substr(0, 64);
            // what a guest needs to pick its controls for this console (see keymap.h)
            const fs::path romPath = Path(rom);
            mine.system = rom.empty() ? std::string() : keymap::SystemOf(romPath.wstring());
            mine.game = Utf8(romPath.stem());
            if (!keymap::SafeGame(mine.game)) mine.game.clear();
            myTex = message.value("tex", uintptr_t(0));
            if (!mine.on) for (int& seat : mine.seats) seat = -1;
            announce = blocksStale = true;
        } else if (type == "emuView") { // the stream this player stands at, or -1
            std::lock_guard lock(m);
            const int owner = message.value("owner", -1);
            watch = owner >= 0 && owner <= 3 ? owner : -1;
            viewTex = message.value("tex", uintptr_t(0));
            volume = std::clamp(message.value("vol", 0.0f), 0.0f, 1.0f);
            missingTv = message.value("miss", 0);
        } else if (type == "emuAnswer" && message["hash"].is_string()) { // the local player's answer to a ROM offer (lab tests use this)
            Service().AnswerRom(message["hash"].get<std::string>(), message.value("download", false));
        } else if (type == "emuSeat") { // lab tests: what F9 does
            std::lock_guard lock(m);
            seatAsk = message.value("want", false) ? 1 : -1;
        } else if (type == "emuPress") { // lab tests: hold these buttons (the test game's window is never in front)
            std::lock_guard lock(m);
            labMask = message.value("mask", -1);
            const json stick = message.value("stick", json::array()); // optional: left x, left y, right x, right y
            for (int axis = 0; axis < 4; ++axis)
                labSticks[axis] = static_cast<int16_t>(stick.is_array() && axis < static_cast<int>(stick.size()) && stick[axis].is_number_integer()
                    ? std::clamp(stick[axis].get<int>(), -0x7fff, 0x7fff) : 0);
        } else if (type == "emuNetOwner") { // lab tests: the "true netplay" box of my console
            net::ownerWanted.store(message.value("on", false));
        } else if (type == "emuNetUse") { // lab tests: the "play on my own emulator" box
            net::useLocal.store(message.value("on", false));
        } else if (type == "emuJoin") { // lab tests: the "let other players join" box
            std::lock_guard lock(m);
            mine.join = message.value("on", false);
            if (!mine.join) for (int& seat : mine.seats) seat = -1;
            announce = true;
        }
    } catch (const std::exception& ex) { Log(std::string("emu: bad line from the game script: ") + ex.what()); }
    return true; // ours: never forwarded to other players as a building line
}

void Receive(int slot, bool live, std::span<const uint8_t> body) {
    try { // whatever another player sends, it must never end the addon thread
        std::unique_lock lock(m);
        if (live && !body.empty() && body[0] == Net) {
            if (body.size() < 5 || body.size() > 4096 || body[1] > 3 || body[3] > 3 || (host ? slot < 1 || slot > 3 : slot != 0)) return;
            const int owner = body[1], target = body[3], from = host ? slot : body[2];
            if (from > 3) return;
            const bool down = from == owner; // from the owner to a player running its game; else the other way
            if (!down && target != owner) return;
            if (host && !(locals[owner] >> (down ? target : from) & 1)) return; // only between an owner and a player the host knows runs its game
            if (target != self) { // host: for another player
                if (!host) return;
                std::vector<uint8_t> packet(body.begin(), body.end());
                packet[2] = static_cast<uint8_t>(slot);
                lock.unlock();
                Relay(target, std::move(packet));
                return;
            }
            lock.unlock();
            if (!down) net::FromGuest(from, body.subspan(4));
            else if (npAt == owner) net::FromOwner(body.subspan(4));
            return;
        }
        if (live) {
            if (body.size() < 6 || body[1] > 3 || (host ? slot < 1 || slot > 3 : slot != 0)) return;
            std::vector<uint8_t> packet(body.begin(), body.end());
            const uint8_t type = packet[0];
            const uint16_t mask = static_cast<uint16_t>(packet[4] | packet[5] << 8);
            if (type == Buttons) {
                int16_t axes[4]{}; // sticks follow the buttons; a guest on an older build sends none
                if (packet.size() >= 14) for (int axis = 0; axis < 4; ++axis) axes[axis] = static_cast<int16_t>(packet[6 + 2 * axis] | packet[7 + 2 * axis] << 8);
                if (!host) { Press(packet[2], mask, axes); return; }
                packet[2] = static_cast<uint8_t>(slot);
                const int owner = packet[1];
                if (owner == 0) { Press(slot, mask, axes); return; }
                lock.unlock();
                if (owner != slot) EmuSend(owner, true, packet, false);
                return;
            }
            if (type != Video && type != Sound) return;
            uint8_t to = 0;
            if (host) { packet[1] = packet[2] = static_cast<uint8_t>(slot); to = static_cast<uint8_t>(subs[slot] & ~locals[slot]); } // a client only sends its own console
            if (packet[1] == subscribed) {
                if (in.size() > 600) { in.clear(); askKey = true; } // the worker fell far behind
                in.push_back(packet);
                wake.notify_one();
            }
            lock.unlock();
            // shortcut: a picture that cannot be passed on to a slow third player is dropped there (that player then
            // asks for a key picture); give each viewer its own pace if three-player watching shows trouble.
            for (int i = 1; i < 4; ++i) if ((to >> i & 1) && i != slot) EmuSend(i, true, packet, type == Video);
            return;
        }
        const auto message = json::parse(body.begin(), body.end());
        const auto op = message.at("op").get<std::string>();
        if (op == "you" && !host && slot == 0) {
            const int mineNow = message.at("slot").get<int>();
            if (mineNow >= 1 && mineNow <= 3) { self = mineNow; announce = true; }
        } else if (op == "con" && (host || slot == 0)) {
            const int owner = host ? slot : message.at("owner").get<int>();
            if (owner < 0 || owner > 3 || owner == self) return;
            Stream next;
            next.on = message.value("on", false); next.join = message.value("join", false);
            next.tv = message.value("tv", std::string()).substr(0, 64);
            if (const auto it = message.find("sys"); it != message.end() && it->is_string() && keymap::SafeSystem(it->get<std::string>())) next.system = it->get<std::string>();
            if (const auto it = message.find("game"); it != message.end() && it->is_string() && keymap::SafeGame(it->get<std::string>())) next.game = it->get<std::string>();
            const auto seats = message.value("seats", std::vector<int>());
            for (size_t i = 0; i < 3 && i < seats.size(); ++i) if (seats[i] >= 0 && seats[i] <= 3 && seats[i] != owner) next.seats[i] = seats[i];
            if (const auto offer = message.find("net"); offer != message.end() && offer->is_array() && offer->size() == 4
                && (*offer)[0].is_string() && (*offer)[1].is_number_unsigned() && (*offer)[2].is_string() && (*offer)[3].is_string()) {
                std::string bios;
                bool biosOk = true;
                if (const auto b = message.find("bios"); b != message.end()) {
                    if (!b->is_string() || b->get_ref<const std::string&>().size() >= 2048) biosOk = false;
                    else {
                        bios = b->get<std::string>();
                        size_t count = 0;
                        for (size_t at = 0; at < bios.size() && biosOk;) {
                            const size_t end = std::min(bios.find('\n', at), bios.size());
                            const auto line = bios.substr(at, end - at);
                            at = end + 1;
                            const size_t eq = line.rfind('=');
                            const std::string rel = eq == std::string::npos ? std::string() : line.substr(0, eq);
                            const std::string h = eq == std::string::npos ? std::string() : line.substr(eq + 1);
                            biosOk = ++count <= 32 && !rel.empty() && rel.size() <= 128 && rel.front() != '/' && rel.back() != '/'
                                && rel.find("..") == std::string::npos && rel.find('\\') == std::string::npos
                                && rel.find_first_of("<>:\"|?*") == std::string::npos && IsHash(h);
                            for (unsigned char c : rel) if (c < 32) biosOk = false;
                        }
                    }
                }
                std::string romName;
                if (const auto rn = message.find("romName"); rn != message.end() && rn->is_string()) {
                    const auto& s = rn->get_ref<const std::string&>();
                    bool ok = !s.empty() && s.size() < 128 && s.find("..") == std::string::npos
                        && s.find_first_of("/\\<>:\"|?*") == std::string::npos;
                    for (unsigned char c : s) if (c < 32) ok = false;
                    if (ok) romName = s;
                }
                next.net = {(*offer)[0].get<std::string>(), (*offer)[2].get<std::string>(), (*offer)[1].get<uint64_t>(), (*offer)[3].get<std::string>(), bios, romName};
                if (!biosOk || !IsHash(next.net.rom) || !IsHash(next.net.core) || !IsCoreFile(next.net.coreFile) || !next.net.size || next.net.size > 64ull * 1024 * 1024) next.net = {};
            }
            if (!next.on) Forget(owner);
            else { streams[owner] = next; TellLua(owner, next); }
            if (host && next.on) for (int s = 1; s < 4; ++s) if (!next.net || !PortOf(next, s)) HostNp(s, owner, false); // seat or offer gone
            if (host) for (int peer : peersNow) if (peer != slot) SendText(peer, Con(owner, streams[owner]));
        } else if (op == "sub" && host) {
            HostSub(slot, message.at("owner").get<int>(), message.value("on", false));
        } else if (op == "np") { // a player starts or stops running a console's game on their own emulator
            const bool want = message.value("want", false);
            if (host) HostNp(slot, message.at("owner").get<int>(), want);
            else if (slot == 0) { const int from = message.at("from").get<int>(); if (from != self) net::Guest(from, want && PortOf(mine, from)); }
        } else if (op == "need" && !host && slot == 0) {
            need = message.value("on", false);
            wantKey |= need;
        } else if (op == "key") {
            const int owner = host ? message.at("owner").get<int>() : self;
            if (owner == self) wantKey = true;
            else if (host && owner >= 1 && owner <= 3 && owner != slot) SendText(owner, R"({"op":"key"})");
        } else if (op == "seat") {
            const bool want = message.value("want", false);
            if (!host) { if (slot == 0) Seat(message.at("from").get<int>(), want); return; }
            const int owner = message.at("owner").get<int>();
            if (owner < 0 || owner > 3 || owner == slot || !(subs[owner] >> slot & 1)) return; // only someone watching may play
            if (owner == 0) Seat(slot, want);
            else
                SendText(owner, json{{"op", "seat"}, {"from", slot}, {"want", want}}.dump());
        }
    } catch (const std::exception&) {}
}

void Tick(bool isHost, const std::vector<int>& peers) {
    {   // True netplay: with a seat in a game its owner runs ready for it, this PC runs the game itself. Decided
        // under the lock, done without it (stopping waits for the runner's thread, which takes the lock).
        int at = -1; net::Offer offer;
        {
            std::lock_guard lock(m);
            if (subscribed >= 0 && self >= 0 && net::useLocal.load() && PortOf(streams[subscribed], self)) { at = subscribed; offer = streams[subscribed].net; }
        }
        net::Play(offer ? at : -1, offer);
    }
    std::unique_lock lock(m);
    if (isHost != host || (peers.empty() && !peersNow.empty())) { // another session, or it ended: forget the other players
        host = isHost; self = isHost ? 0 : -1;
        net::Reset(); npAt = -1; netQueue.clear(); for (auto& bytes : netQueueBytes) bytes = 0;
        for (int i = 0; i < 4; ++i) Forget(i);
        for (int& seat : mine.seats) seat = -1;
        need = false; subscribed = -1; missingTv = 0; announce = true;
        out.clear(); in.clear();
        videoQueue.clear(); videoQueueBytes = 0; controlQueue.clear();
    }
    if (host) {
        for (int slot : peers) if (std::find(peersNow.begin(), peersNow.end(), slot) == peersNow.end()) { // a new player
            SendText(slot, json{{"op", "you"}, {"slot", slot}}.dump());
            if (mine.on) SendText(slot, Con(0, mine));
            for (int i = 1; i < 4; ++i) if (streams[i].on && i != slot) SendText(slot, Con(i, streams[i]));
        }
        for (int slot : peersNow) if (std::find(peers.begin(), peers.end(), slot) == peers.end()) { // a player left
            for (int owner = 0; owner < 4; ++owner) HostSub(slot, owner, false);
            if (streams[slot].on) { Forget(slot); for (int peer : peers) SendText(peer, Con(slot, streams[slot])); }
            else Forget(slot);
        }
    }
    peersNow = peers;
    if (const auto offer = mine.on ? net::Mine() : net::Offer{}; !(offer == mine.net)) { mine.net = offer; announce = true; }
    for (int slot = 0; slot < 4; ++slot) if (!mine.net || !PortOf(mine, slot)) { // a seat taken away ends that player's own emulator, asked or not
        if (host) HostNp(slot, 0, false); else net::Guest(slot, false);
    }
    if (announce && self >= 0) {
        announce = false;
        const auto text = Con(self, mine);
        if (!mine.on) { subs[0] = locals[0] = 0; need = false; }
        if (host) for (int slot : peers) SendText(slot, text); else SendText(0, text);
    }
    const int want = watch >= 0 && watch != self && streams[watch].on ? watch : -1;
    if (want != subscribed && self >= 0) {
        for (const auto& [owner, on] : {std::pair{subscribed, false}, std::pair{want, true}}) {
            if (owner < 0) continue;
            if (host) HostSub(0, owner, on); else SendText(0, json{{"op", "sub"}, {"owner", owner}, {"on", on}}.dump());
        }
        subscribed = want; watchSince = Clock::now();
        in.clear(); hasShown = false;
    }
    // Tell the host (and through it the owner) when my own emulator takes the game over, and when it lets go.
    const int liveAt = net::Live() && subscribed >= 0 && PortOf(streams[subscribed], self) ? subscribed : -1;
    if (liveAt != npAt && self >= 0) {
        for (const auto& [owner, on] : {std::pair{npAt, false}, std::pair{liveAt, true}}) {
            if (owner < 0) continue;
            if (host) HostNp(0, owner, on); else SendText(0, json{{"op", "np"}, {"owner", owner}, {"want", on}}.dump());
        }
        npAt = liveAt;
    }
    localPlay.store(liveAt >= 0 && net::Showing());
    std::deque<Out> sending; sending.swap(out);
    const bool key = askKey; askKey = false;
    const int seat = seatAsk; seatAsk = 0;
    const uint8_t to = static_cast<uint8_t>(subs[0] & ~locals[0]); // who gets my console's pictures and sound
    const int stream = subscribed;
    const bool sendingNow = need && mine.on;
    busy.store(need || subscribed >= 0 || subs[1] || subs[2] || subs[3] || net::Busy() || !netQueue.empty());
    const int me = self, mineAt = npAt;
    lock.unlock();
    net::Tick([&](int slot, std::span<const uint8_t> message) { return me >= 0 && SendNet(me, slot, message); },
        [&](std::span<const uint8_t> message) { return mineAt >= 0 && SendNet(mineAt, mineAt, message); });
    bool stuck[4]{}; // that player's connection took no more netplay messages this pass
    for (auto it = netQueue.begin(); it != netQueue.end();) {
        const int slot = it->first;
        const bool here = std::find(peers.begin(), peers.end(), slot) != peers.end();
        if (here && (stuck[slot] || !EmuSend(slot, true, it->second, true))) { stuck[slot] = true; ++it; continue; }
        netQueueBytes[slot] -= it->second.size(); // sent, or that player left
        it = netQueue.erase(it);
    }
    if (!sendingNow) { videoQueue.clear(); videoQueueBytes = 0; }
    for (auto& message : sending) {
        if (message.reliable) {
            const uint8_t mask = !host ? (sendingNow && !peers.empty() ? uint8_t{1} : uint8_t{0}) : to;
            if (mask) { videoQueueBytes += message.body.size(); videoQueue.push_back({std::move(message.body), mask}); }
        } else if (message.body[0] == Buttons) {
            if (stream >= 0) EmuSend(host ? stream : 0, true, message.body, false);
        } else if (!host) {
            EmuSend(0, true, message.body, false);
        } else {
            for (int i = 1; i < 4; ++i) if (to >> i & 1) EmuSend(i, true, message.body, false);
        }
    }
    bool full[4]{}; // that player's connection took no more this pass
    for (auto it = controlQueue.begin(); it != controlQueue.end();) {
        const auto& [slot, text] = *it;
        const bool here = std::find(peers.begin(), peers.end(), slot) != peers.end();
        if (here && (full[slot & 3] || !EmuSend(slot, false, {reinterpret_cast<const uint8_t*>(text.data()), text.size()}, true))) {
            full[slot & 3] = true; ++it;
        } else it = controlQueue.erase(it); // sent, or that player left
    }
    while (!videoQueue.empty()) {
        auto& item = videoQueue.front();
        if (!host) {
            if (peers.empty()) item.mask = 0;
            else if ((item.mask & 1) && EmuSend(0, true, item.body, true)) item.mask = 0;
        } else {
            for (int i = 1; i < 4; ++i) {
                if (!(item.mask >> i & 1)) continue;
                if (!(to >> i & 1) || EmuSend(i, true, item.body, true)) item.mask &= static_cast<uint8_t>(~(1u << i));
            }
        }
        if (item.mask != 0) break;
        videoQueueBytes -= item.body.size();
        videoQueue.pop_front();
    }
    int waiting = 0; // bytes not yet sent to the slowest player watching my game
    if (!host) waiting = EmuPending(0);
    else for (int i = 1; i < 4; ++i) if (to >> i & 1) waiting = std::max(waiting, EmuPending(i));
    behind.store(videoQueueBytes + static_cast<size_t>(waiting) > 16 * 1024);
    if (stream < 0) return;
    if (key) SendText(host ? stream : 0, json{{"op", "key"}, {"owner", stream}}.dump());
    if (seat) SendText(host ? stream : 0, json{{"op", "seat"}, {"owner", stream}, {"from", 0}, {"want", seat > 0}}.dump());
}

bool Busy() { return busy.load(); }
bool SeatKey() { return seatKey.load(); }
bool HasPendingVideo(int slot) {
    return std::any_of(videoQueue.begin(), videoQueue.end(), [&](const VideoPiece& piece) { return slot < 0 || (piece.mask >> slot & 1); });
}

// ---------------------------------------------------------------- render thread
void Present(ID3D11DeviceContext* context) {
    if (layout.load() != 1) return;
    static ID3D11Texture2D* staging[2]{};
    static D3D11_TEXTURE2D_DESC have{};
    static unsigned copied[2]{}, copies = 0; // the copy each one holds (0: none); two, so a slow read never holds up the next copy
    static Clock::time_point last{};
    const auto drop = [] { for (int i = 0; i < 2; ++i) { if (staging[i]) staging[i]->Release(); staging[i] = nullptr; copied[i] = 0; } };
    uintptr_t source = 0, target = 0;
    Picture picture;
    {
        std::lock_guard lock(m);
        if (need && mine.on) source = myTex;
        if (subscribed >= 0 && viewTex && hasShown) { target = viewTex; picture.bgra.swap(shown.bgra); picture.w = shown.w; picture.h = shown.h; hasShown = false; }
    }
    D3D11_TEXTURE2D_DESC d{};
    // My console's picture: copied to a CPU-readable texture now and read on a later frame, so the GPU is never
    // waited for. At most one copy every 25 ms (30-40 pictures a second).
    if (auto* texture = Texture(source, d)) {
        if (!staging[0] || !staging[1] || have.Width != d.Width || have.Height != d.Height || have.Format != d.Format) {
            drop(); have = d;
            D3D11_TEXTURE2D_DESC s = d; s.MipLevels = 1; s.ArraySize = 1; s.Usage = D3D11_USAGE_STAGING; s.BindFlags = 0; s.MiscFlags = 0;
            s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ID3D11Device* device = nullptr; context->GetDevice(&device);
            for (auto*& made : staging) if (FAILED(device->CreateTexture2D(&s, nullptr, &made))) made = nullptr;
            device->Release();
        }
        if (staging[0] && staging[1]) {
            const int older = copied[0] && (!copied[1] || copied[0] < copied[1]) ? 0 : 1;
            for (int i : {older, older ^ 1}) { // copies made on an earlier frame, oldest first
                D3D11_MAPPED_SUBRESOURCE map{};
                if (!copied[i] || FAILED(context->Map(staging[i], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map))) continue;
                Picture frame; frame.w = static_cast<int>(d.Width); frame.h = static_cast<int>(d.Height);
                const size_t row = size_t(d.Width) * 4;
                frame.bgra.resize(row * d.Height);
                for (unsigned y = 0; y < d.Height; ++y) std::memcpy(frame.bgra.data() + y * row, static_cast<const uint8_t*>(map.pData) + y * map.RowPitch, row);
                context->Unmap(staging[i], 0);
                copied[i] = 0;
                std::lock_guard lock(m);
                captured.bgra.swap(frame.bgra); captured.w = frame.w; captured.h = frame.h; hasCaptured = true;
                wake.notify_one();
            }
            const int spare = !copied[0] ? 0 : !copied[1] ? 1 : -1;
            if (spare >= 0 && !behind.load() && Clock::now() - last >= milliseconds(25)) {
                context->CopySubresourceRegion(staging[spare], 0, 0, 0, 0, texture, 0, nullptr);
                copied[spare] = ++copies; last = Clock::now();
            }
        }
        texture->Release();
    } else if (!source) drop();
    // Another player's picture, painted into the texture Lua put on the TV.
    if (auto* texture = Texture(target, d)) {
        if (d.Usage == D3D11_USAGE_DEFAULT && static_cast<int>(d.Width) == picture.w && static_cast<int>(d.Height) == picture.h)
        {
            context->UpdateSubresource(texture, 0, nullptr, picture.bgra.data(), d.Width * 4, 0);
            painted.fetch_add(1);
        }
        texture->Release();
    }
}

// ---------------------------------------------------------------- F8 menu
void Menu() {
    std::lock_guard lock(m);
    bool any = mine.on;
    for (const auto& stream : streams) any |= stream.on;
    if (!any) return;
    ImGui::SeparatorText("Game consoles");
    if (layout.load() < 0) ImGui::TextWrapped("This game build is not VotV 0.9.0n, so game pictures cannot be sent or shown.");
    if (noCodec.load()) ImGui::TextWrapped("This computer cannot make or show game pictures yet: its Windows has no video codec "
        "(a Steam Deck, Linux and Windows N are like that). Get openh264-2.7.0-win64.dll from Cisco (ciscobinary.openh264.org) "
        "and put it in the Folder Sync folder, next to settings.json.");
    if (media::UsedOpenH264()) ImGui::TextUnformatted("OpenH264 Video Codec provided by Cisco Systems, Inc.");
    if (mine.on) {
        if (need) ImGui::TextWrapped("Your console is on. Other players are watching it (%d pictures/s, %d kbit/s).", sentPictures, sentKbit);
        else ImGui::TextUnformatted("Your console is on. Nobody is watching it right now.");
        if (ImGui::Checkbox("Let other players join my game as player 2 to 4", &mine.join)) {
            if (!mine.join) for (int& seat : mine.seats) seat = -1;
            announce = true;
        }
        if (!net::Installed()) ImGui::TextDisabled("True netplay (each player's PC runs the game itself) needs the VotV True Netplay mod.");
        else {
            bool wanted = net::ownerWanted.load();
            if (ImGui::Checkbox("True netplay: a player who has this game runs it on their own PC (reloads my game once; it goes on where it was)", &wanted)) net::ownerWanted.store(wanted);
            if (const auto line = net::Line(true); !line.empty()) ImGui::TextWrapped("%s", line.c_str());
        }
        for (int i = 0; i < 3; ++i) if (mine.seats[i] >= 0) ImGui::Text("Player %d in the game: %s", i + 2, Who(mine.seats[i]));
    }
    for (int i = 0; i < 4; ++i) {
        if (!streams[i].on) continue;
        ImGui::PushID(i);
        if (subscribed != i) {
            if (streams[i].tv.empty()) ImGui::Text("%s has a console on (no TV connected).", Who(i));
            else if (missingTv & (1 << i)) ImGui::TextWrapped("%s has a console on, but its TV is not in your world (for example, a SmartTV+ phone or projector that Multivoid does not sync).", Who(i));
            else ImGui::Text("%s has a console on. Walk up to its TV to watch.", Who(i));
        }
        else {
            ImGui::Text("%s has a console on. You are watching it (%d pictures/s).", Who(i), gotPictures);
            const int port = PortOf(streams[i], self);
            if (port) {
                ImGui::Text("You play as player %d.", port + 1);
                if (ImGui::Button(("Stop playing (" + keys::Name(keys::seat.load()) + ")###seat").c_str())) seatAsk = -1;
            } else if (streams[i].join) {
                if (ImGui::Button(("Join as a player (" + keys::Name(keys::seat.load()) + ")###seat").c_str())) seatAsk = 1;
            } else ImGui::TextUnformatted("Its owner has not opened it for other players.");
            if (port && !controlsFrom.empty())
                ImGui::TextWrapped("Your controls: %s; %s. Change them in the Keys part of this menu (gamepad) and in VEmu (buttons).", controlsFrom.c_str(),
                    keys::pad.load() < 0 ? "keyboard only" : padInUse >= 0 ? ("gamepad " + std::to_string(padInUse + 1)).c_str() : "no gamepad found, keyboard");
            else if (streams[i].join)
                ImGui::TextWrapped("You play with the controls you set in VEmu for %s (else the usual keys: arrows, Z X A S, Q W, Enter, Right Shift); a gamepad works too.",
                    streams[i].system.empty() ? "this console" : streams[i].system.c_str());
            if (streams[i].net && !net::Installed()) ImGui::TextDisabled("Its owner offers true netplay; with the VotV True Netplay mod your PC would run the game itself.");
            else if (streams[i].net) {
                bool local = net::useLocal.load();
                if (ImGui::Checkbox("Run the game on my own PC when I play along (true netplay; needs the same game file)", &local)) net::useLocal.store(local);
                if (local) {
                    bool force = net::ignoreChecks.load();
                    if (ImGui::Checkbox("Force join: ignore file checks (Advanced User - may desync)", &force)) {
                        net::ignoreChecks.store(force);
                        if (force) { Service().ClearNetplayNeeds(); net::Retry(); }
                    }
                    if (force) ImGui::TextDisabled("Skips core, BIOS, and ROM hash checks (matches ROM by filename/stem if needed).");
                }
                if (const auto line = net::Line(false); !line.empty()) ImGui::TextWrapped("%s", line.c_str());
            }
        }
        ImGui::PopID();
    }
}

bool PadKey(int key) { // a key of the built-in layouts (a player's own VEmu layout skips the mod's keys instead, ReadButtons)
    static const auto used = [] {
        std::vector<int> found;
        for (const char* system : {"n64", ""}) {
            std::map<std::string, std::string> lines;
            keymap::Lines(keymap::Defaults(system), lines);
            for (const auto& bind : keymap::Build(lines).binds) if (bind.from == keymap::From::Key) found.push_back(bind.code);
        }
        return found;
    }();
    return std::find(used.begin(), used.end(), key) != used.end();
}

std::string Notice() {
    std::lock_guard lock(m);
    if (subscribed < 0) return {};
    const int port = PortOf(streams[subscribed], self);
    const std::string key = keys::Name(keys::seat.load());
    if (port) return "You play as player " + std::to_string(port + 1) + ". Press " + key + " to stop.";
    if (streams[subscribed].join && Clock::now() - watchSince < std::chrono::seconds(10)) return "Press " + key + " to join this game as a player.";
    return {};
}
}
