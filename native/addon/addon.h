#pragma once
#include "folder_sync/runtime.h"
#include <atomic>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

struct ID3D11DeviceContext;
namespace folder_sync::addon {
extern std::atomic<bool> enabled;
Runtime& Service();
void Log(const std::string& message);
void SetAdapterStatus(const std::string& message);
std::string AdapterStatus();
bool NetworkTick();
bool InstallNetworkAdapter();
bool InstallOverlay();
bool GuardVEmu(); // vemu_guard.cpp
void GuestPorts(bool guests); // vemu_guard.cpp, any thread: a guest plays at my console (VEmu then leaves players 2 to 4 alone)
void Menu();
std::string Notice(); // one line to show while the menu is closed, or empty
// The mod's two keys: F8 and F9 unless the player picked others in the menu (overlay.cpp). Each is a Windows
// virtual-key code with Shift, Ctrl and Alt in the bits above it.
namespace keys {
constexpr int Shift = 1 << 8, Ctrl = 2 << 8, Alt = 4 << 8;
extern std::atomic<int> menu, seat; // opens the menu; takes or leaves a seat at a watched console game
extern std::atomic<int> pad;        // the gamepad played with at a console: 0 any, 1 to 4 that one, -1 none (keyboard only)
inline int Key(int combo) { return combo & 0xFF; }
bool Held(int combo, bool now);     // its Shift, Ctrl and Alt are held: now (any thread), or at the window message being handled
std::string Name(int combo);        // "F8", "Ctrl+Shift+M", ...
void Load();                        // once at start
void Draw();                        // the menu's part: both keys, each with a Change button
}
// Network thread only: an emulator message to the peer in this slot (a client only has the host, slot 0).
bool EmuSend(int slot, bool live, std::span<const uint8_t> body, bool reliable);
int EmuPending(int slot); // network thread only: reliable bytes still waiting to be sent to that peer
std::string LinkStatus(); // thread-safe snapshot of GNS send rate and pending bytes per lane
namespace emu {
bool FromLua(const std::string& line); // true: the line was for the addon itself, not for other players
void Receive(int slot, bool live, std::span<const uint8_t> body); // network thread: from the peer in this slot
void Tick(bool host, const std::vector<int>& peers);              // network thread, every pass
void Present(::ID3D11DeviceContext* context);                     // render thread, every game frame
void Menu();                                                      // a section of the F8 menu
std::string Notice();                                             // a line to show while the menu is closed
bool SeatKey();                                                   // any thread: the seat key takes or leaves a seat right now (the game must not get it)
bool PadKey(int key);                                             // a keyboard key that plays the console game (it cannot be one of the mod's keys)
bool Busy();                                                      // a stream runs: the network thread must not nap
bool HasPendingVideo(int slot = -1);                              // network thread: video pieces waiting to enter GNS for that player (-1: anyone)
void ShowLocal(int owner, const uint8_t* bgra, int width, int height);       // any thread: a picture of the watched game, made on this PC
float Volume();                                                   // any thread: how loud the watched game is here, 0..1
int Painted();                                                    // any thread: pictures put on the TV's texture so far
// True netplay: a mod of its own, reached through emu_net.cpp; without it these do nothing. Network thread only,
// but for the two switches, Installed and Line.
namespace net {
bool Installed();                     // any thread: the true netplay mod is there and was loaded
// What a guest must have to run the owner's game itself: the game file, the core, any BIOS/system files present on the owner, and bare ROM filename.
struct Offer {
    std::string rom, core; uint64_t size = 0; std::string coreFile, bios, romName;
    bool operator==(const Offer&) const = default;
    explicit operator bool() const { return !rom.empty(); }
};
extern std::atomic<bool> ownerWanted; // my console's games run ready for netplay (they load through the netplay mod's wrapper core)
extern std::atomic<bool> useLocal;    // with a seat in such a game, this PC runs it itself
extern std::atomic<bool> ignoreChecks; // Advanced User: force join ignoring core/BIOS/ROM hash checks (may desync)
void Init();                                                   // once at start, before VEmu loads a console
void Console(const std::string& rom, const std::string& core); // what my console runs now (empty: nothing)
Offer Mine();                                                  // set while my console runs ready for netplay
void Guest(int slot, bool on);                                 // that player runs my game on their own emulator
void Reset();                                                  // the session ended: nobody does
void Play(int owner, const Offer& offer);                      // run that player's game here (-1: stop). Never under the emulator's lock
bool Live();                                                   // my own emulator has that game loaded
bool Showing();                                                // any thread: ... and shows it (the video is not needed)
bool Busy();
void FromGuest(int slot, std::span<const uint8_t> message);
void FromOwner(std::span<const uint8_t> message);
void Tick(const std::function<bool(int, std::span<const uint8_t>)>& toGuest, const std::function<bool(std::span<const uint8_t>)>& toOwner); // never under the emulator's lock
std::string Line(bool mine);                                   // any thread: a status line for the F8 menu, or empty
void Retry();                                                  // any thread: exact files finished syncing, retry starting
}
}
fs::path StateDirectory();
namespace build {
void Start();
void SetRole(const std::string& role);
std::vector<std::string> TakeLua();
void ToLua(const std::string& line);
void Track(const std::string& line);
const std::map<std::string, int>& Known();
void Reserve(const std::string& key, int cls);
std::vector<std::string> Snapshot();
}
}
