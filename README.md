# VotV Folder Sync

A co-op add-on for **Voices of the Void 0.9.0n**, played with the **Multivoid** mod (0.9.292). The host's custom folders (pictures, music, VHS videos, VEmu games) reach every player, and walls, pictures, TVs, radios, shared music and console video stay in sync. True netplay for VEmu's games is a separate mod, **VotV True Netplay** ([VotV-VEmu-True-Netplay](https://github.com/AlexUnknown37/VotV-VEmu-True-Netplay)); Folder Sync works without it.

What the mod does for players, and how to install it: [packaging/standalone/README.md](packaging/standalone/README.md). Changes: [packaging/standalone/CHANGELOG.md](packaging/standalone/CHANGELOG.md).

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
