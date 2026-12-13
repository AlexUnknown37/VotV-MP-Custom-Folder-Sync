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
void Draw();                        // the menu's part: menu key (and console seat/gamepad when paired with True Netplay)
}
// Network thread only: an emulator message to the peer in this slot (a client only has the host, slot 0).
bool EmuSend(int slot, bool live, std::span<const uint8_t> body, bool reliable);
int EmuPending(int slot); // network thread only: reliable bytes still waiting to be sent to that peer
std::string LinkStatus(); // thread-safe snapshot of GNS send rate and pending bytes per lane
// Optional paired VotV True Netplay plugin (emu_host.cpp). All no-ops when True Netplay is not installed.
namespace emu {
bool Connected();
bool FromLua(const std::string& line); // true: the line was for the emulator plugin, not for other players
void Receive(int slot, bool live, std::span<const uint8_t> body); // network thread: from the peer in this slot
void Tick(bool host, const std::vector<int>& peers);              // network thread, every pass
void Present(::ID3D11DeviceContext* context);                     // render thread, every game frame
void Menu();                                                      // paired "Game consoles" section of the F8 menu
std::string Notice();                                             // a line to show while the menu is closed
bool SeatKey();                                                   // any thread: the seat key takes or leaves a seat right now
bool PadKey(int key);                                             // a keyboard key that plays the console game
bool Busy();                                                      // a stream runs: the network thread must not nap
bool HasPendingVideo(int slot = -1);                              // network thread: video pieces waiting to enter GNS
void RescanRoms();                                                // any thread: tell True Netplay Lua to rescan VEmu ROMs
void RetryNetplay();                                              // any thread: exact files finished syncing, retry netplay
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
