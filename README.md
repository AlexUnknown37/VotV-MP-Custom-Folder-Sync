# VotV Folder Sync

A co-op add-on for **Voices of the Void 0.9.0n**, played with the **Multivoid** mod (0.9.292). The host's custom folders (pictures, music, VHS videos, and optional VEmu files) reach every player, and walls, posters/rugs/paintings/flags, TVs, radios, and shared music stay in sync.

All VEmu console multiplayer — live H.264/Opus streaming, P2–P4 controls, and True Netplay — lives in the companion mod **VotV True Netplay** ([VotV-VEmu-True-Netplay](https://github.com/AlexUnknown37/VotV-VEmu-True-Netplay)). **Folder Sync 0.6.0** and **True Netplay 0.2.0** each work standalone and **automatically pair** when both are installed, sharing a single Multivoid hook, a single F8 menu, and automatic exact-file sync prompts for VEmu cores, BIOS/system files, and ROMs.

- **Custom assets & building sync:** host Custom folder, wall-builder walls, custom posters/rugs/paintings/flags, TV & internet radio media sync (including SmartTV+ 1.1.0 compatibility on vanilla TVs), and opt-in shared music.
- **Optional VEmu file sync:** tick **Enable Emulation** in F8 to sync emulator cores, browse/download host ROMs, and confirm BIOS/system files (`VEmu\system`).
- **Automatic pairing with VotV True Netplay:** installs one shared Multivoid hook and renders the **Game consoles** section inside Folder Sync's F8 menu, offering one-click ROM/core/BIOS sync prompts (with replacement backups in `FolderSync\backups`) when True Netplay needs exact files.
- **Mixed-install cross-play:** a friend running standalone **VotV True Netplay** without Folder Sync can still join and play VEmu consoles with you while Folder Sync cleanly skips file sync for that peer.

What the mod does for players, and how to install it: [packaging/standalone/README.md](packaging/standalone/README.md). Changes: [packaging/standalone/CHANGELOG.md](packaging/standalone/CHANGELOG.md). Test results: [packaging/standalone/TESTING.md](packaging/standalone/TESTING.md).

## Default keys

| Key | What it does |
|---|---|
| **F8** | Opens this mod's menu. |
| **F9** | When paired with **VotV True Netplay**, at a TV showing another player's console game: takes a controller (player 2 to 4). F9 again gives it back. |

Change keys in F8 > **Keys** (combinations such as Ctrl+F8 work too). Choices are kept in `keys.json`. When paired with **VotV True Netplay**, F8 > **Keys** also lets you pick your console gamepad (`Any gamepad`, `Gamepad 1` to `4`, or `Keyboard only`).

## Layout

- `native/addon`: the mod's DLL (`main.dll`). Hooks, the F8 menu, the Multivoid network adapter, and the `folder_sync_host_connect` pairing host (`emu_host.cpp`).
- `native/src`, `native/include/folder_sync`: the sync core (files, wire formats, shared host/plugin ABI `emu_host_api.h` & `emu_ui.h`), shared with the tests.
- `native/lua/VotV-BuildSync/Scripts`: the Lua half (`main.lua`) for walls, decor, custom pictures, and TV/radio media sync. `selftest.lua` is for test runs only and is not shipped.
- `native/tests`: unit and regression tests. No game needed.
- `packaging/standalone`: the mod manager's files (manifest, README, CHANGELOG, LICENSE).

## Build

Windows, Visual Studio 2022 or newer, CMake 3.20 or newer. MinHook, Dear ImGui, and the GameNetworkingSockets headers come from a Multivoid checkout:

```
git clone https://github.com/VOTV-MP/Multivoid work/Multivoid
git -C work/Multivoid checkout a9ae81c
git -C work/Multivoid submodule update --init src/votv-coop/third_party/minhook src/votv-coop/third_party/imgui src/votv-coop/third_party/GameNetworkingSockets

cmake -S native/addon -B build/addon -A x64
cmake --build build/addon --config Release          # build/addon/Release/main.dll

cmake -S native -B build/tests -A x64
cmake --build build/tests --config Release
ctest --test-dir build/tests -C Release
```

With Multivoid somewhere else, add `-DMULTIVOID_DEPS=<Multivoid>/src/votv-coop/third_party`.

The mod manager ZIP holds `manifest.json`, `README.md`, `CHANGELOG.md`, `LICENSE` and `icon.png` at the top, and under `mod/`: `dlls/main.dll`, `Scripts/main.lua`, an empty `enabled.txt` and the third-party licences.

Not in this repository: game files, Multivoid's DLLs, emulator cores, or ROMs.
