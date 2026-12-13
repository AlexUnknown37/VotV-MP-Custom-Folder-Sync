# VotV Folder Sync

A co-op add-on for **Voices of the Void 0.9.0n**, played with the **Multivoid** mod (0.9.292). The host's custom folders (pictures, music, VHS videos, VEmu games) reach every player, and walls, pictures, TVs, radios, shared music and console video stay in sync. True netplay for VEmu's games is a separate mod, **VotV True Netplay** ([VotV-VEmu-True-Netplay](https://github.com/AlexUnknown37/VotV-VEmu-True-Netplay)); Folder Sync works without it.

## VEmu console games: join through the video

With the **VEmu** mod, a console game one player runs is shared with everyone, no extra mod needed:

- **Watch.** Walk up to the TV the console is plugged into: you see and hear the game as a live video stream from the owner's PC. You do not need the ROM.
- **Join and play.** The owner ticks **Let other players join my game as player 2 to 4** in the F8 menu. At that TV, press **F9** to take a controller and play; F9 again gives it back. Seats are handed out in order: the owner is always player 1, the first to take a controller is player 2, the next player 3, then player 4. Keyboard or gamepad. The game runs on the owner's PC only, so you feel the connection's delay.
- **ROM & exact-file sync.** A player who does not have the game gets a notice and can download it from the owner in F8, or just keep watching. When **VotV True Netplay** needs an exact core DLL, BIOS/system file or ROM to avoid desyncs, F8 prompts you before downloading anything (and backs up any replaced file).
- **SmartTV+ (1.1.0).** Console streaming and vanilla TV media sync work on vanilla TVs alongside SmartTV+; SmartTV+'s own phone and projector props are not synced by Multivoid (F8 tells you when a console is plugged into one).

With **VotV True Netplay** also installed, a player who has the same game runs it on their own PC instead and only the button presses travel (no video delay). Players with and without it can share one console.

What the mod does for players, and how to install it: [packaging/standalone/README.md](packaging/standalone/README.md). Changes: [packaging/standalone/CHANGELOG.md](packaging/standalone/CHANGELOG.md). Test results: [packaging/standalone/TESTING.md](packaging/standalone/TESTING.md).

## Default keys

| Key | What it does |
|---|---|
| **F8** | Opens this mod's menu. |
| **F9** | At a TV showing another player's console game: takes a controller (player 2 to 4). F9 again gives it back. |

Both can be changed in F8 > **Keys**, also to combinations such as Ctrl+F8. The choice is kept in `keys.json`. While you hold a controller your character does not walk.

**Playing along at a console.** You play with the controls you set in your own VEmu for that kind of console (VEmu's F9 menu > Controls, saved in VEmu's `keymaps` folder, a game's own layout file too). Rebind them there. F8 > Keys > **Controller when you play along at a console** picks the gamepad: any gamepad, gamepad 1 to 4, or keyboard only. Xbox-type (XInput) gamepads are read; other pads work through Steam Input or a similar program. The keys you gave this mod's menu and seat never reach the game.

When your VEmu has no layout for that console, the mod uses these. Button names are the RetroPad names VEmu shows; the core decides what each does on its console.

| Most consoles | Keyboard | Gamepad |
|---|---|---|
| D-pad | Arrow keys | D-pad, also the left stick |
| B / A / Y / X | Z / X / A / S | bottom / right / left / top face button |
| L / R | Q / W | left / right shoulder |
| L2 / R2 | D / C | left / right trigger |
| Select / Start | Right Shift / Enter | Back / Start |
| L3 / R3 | none | left / right stick click |

| N64 (VEmu 1.1.1's own layout) | Keyboard | Gamepad |
|---|---|---|
| Left stick: the control stick | W A S D | left stick |
| Right stick: the C buttons | none | right stick |
| L2: Z | Left Shift | left trigger |
| R2 | E | right shoulder |
| B / A / Y / X | Z / K / X / I | bottom / right / left / top face button |
| L / R | J / L | none |
| Select / Start | Q / Enter | left shoulder / Start |
| D-pad | Arrow keys | D-pad |

**The console's owner** plays with VEmu's own controls. VEmu resets its game on F8 while its controller is active; this mod keeps F8 from VEmu, so to have that reset back, give `Frontend_Reset` another key in VEmu's `keymaps\_global.ini`. F9 is also VEmu's menu key: at a TV where you may take a controller, and while you hold one, F9 reaches only this mod.

## Layout

- `native/addon`: the mod's DLL (`main.dll`). Hooks, the F8 menu, the network side, console video and sound.
- `native/src`, `native/include/folder_sync`: the sync core (files, wire formats), shared with the tests.
- `native/lua/VotV-BuildSync/Scripts`: the Lua half (`main.lua`). `selftest.lua` is for test runs only and is not shipped.
- `native/tests`: unit and regression tests. No game needed.
- `native/netplay/netplay_api.h`: the only line to the true netplay mod. Its `Version` must match that repo's copy.
- `packaging/standalone`: the mod manager's files (manifest, README, CHANGELOG, LICENSE).

## Build

Windows, Visual Studio 2022 or newer, CMake 3.20 or newer. MinHook, Dear ImGui, Opus and the GameNetworkingSockets headers come from a Multivoid checkout:

```
git clone https://github.com/VOTV-MP/Multivoid work/Multivoid
git -C work/Multivoid checkout a9ae81c
git -C work/Multivoid submodule update --init src/votv-coop/third_party/minhook src/votv-coop/third_party/imgui src/votv-coop/third_party/opus src/votv-coop/third_party/GameNetworkingSockets

cmake -S native/addon -B build/addon -A x64
cmake --build build/addon --config Release          # build/addon/Release/main.dll

cmake -S native -B build/tests -A x64
cmake --build build/tests --config Release
ctest --test-dir build/tests -C Release
```

With Multivoid somewhere else, add `-DMULTIVOID_DEPS=<Multivoid>/src/votv-coop/third_party`.

The mod manager ZIP holds `manifest.json`, `README.md`, `CHANGELOG.md`, `LICENSE` and `icon.png` at the top, and under `mod/`: `dlls/main.dll`, `Scripts/main.lua`, an empty `enabled.txt` and the third-party licences.

Not in this repository: game files, Multivoid's DLLs, ROMs, and Cisco's OpenH264 library (each player downloads it from Cisco; only its headers are here).
