# VotV Folder Sync 0.6.0 test 1 (beta)

A co-op add-on for **Voices of the Void 0.9.0n** with the **Multivoid** mod. It keeps everyone's game matching:

- **Custom files:** the host's custom pictures, music and VHS videos reach every player.
- **Building:** walls made with the wall builder show up for everyone.
- **Pictures, TVs and radios:** custom posters, rugs, paintings and flags look the same for everyone, and TVs and internet radios play the same thing (including SmartTV+ 1.1.0 compatibility on vanilla TVs).
- **Optional VEmu file sync:** syncs emulator cores, client-chosen ROMs, and confirmed BIOS/system files.

## Companion VEmu Console Mods

VEmu console multiplayer now lives in its own standalone/pairable mods that automatically plug into Folder Sync's F8 menu and Multivoid connection when installed together:

- **[VotV True Netplay](https://github.com/AlexUnknown37/VotV-VEmu-True-Netplay) (recommended for VEmu):** live H.264/Opus console streaming, P2–P4 controls, AND 60 fps local True Netplay execution. Pairs with Folder Sync for one-click exact ROM, core, and BIOS/system sync prompts in F8.
- **[VEmu MP Video Streaming](https://github.com/AlexUnknown37/VotV-VEmu-MP-Video-Streaming):** lightweight standalone video-streaming-only mod (extracted from VotV True Netplay) for players who only want live console video + P2–P4 play without local ROM/core matching. (Do not install alongside True Netplay — True Netplay already includes video streaming.)

Every player using Folder Sync should install this same version and use the same Multivoid build. (A friend running standalone **VotV True Netplay** or **VEmu MP Video Streaming** without Folder Sync can still cross-play VEmu consoles with you while Folder Sync cleanly skips file sync for that peer.)

## You need

- Voices of the Void **0.9.0n**, running in **DirectX 11**.
- **Multivoid** b292 (b208 also works) with **unreal-shimloader**. Keep Multivoid as it is; this mod does not replace it.
- For watching and playing VEmu consoles together: install **[VotV True Netplay](https://github.com/AlexUnknown37/VotV-VEmu-True-Netplay) 0.2.0+** (or **[VEmu MP Video Streaming](https://github.com/AlexUnknown37/VotV-VEmu-MP-Video-Streaming) 0.1.0+**) alongside this mod, plus **VEmu 1.1.1** (with ReFusion; set VEmu's **RHI Mode** to 0 / D3D11).

## Install

Close the game first.

- **Gale or r2modman:** import this ZIP as a local mod. Keep unreal-shimloader and Multivoid turned on.
- **By hand:** make a folder named `VotV-FolderSync` in your shimloader mod folder (in Gale: `shimloader/mod`) and copy everything from this ZIP's `mod` folder into it. You should end up with `VotV-FolderSync/dlls/main.dll`, `VotV-FolderSync/Scripts/main.lua` and `VotV-FolderSync/enabled.txt`. If an older test left a `netplay` folder in there, delete it.

Start the game and press **F8**: the Folder Sync menu opens. Host or join through Multivoid as usual.

## Default keys

| Key | What it does |
|---|---|
| **F8** | Opens and closes this mod's menu. |
| **F9** | When paired with VotV True Netplay or VEmu MP Video Streaming, at a TV showing a friend's console game: take a controller. Press again to give it back. |

Change keys in **F8 > Keys** (combinations such as Ctrl+F8 work too). To go back to F8 and F9, delete `keys.json` in `%LOCALAPPDATA%\VotV\FolderSync`.

## Sharing files

- The host's Custom folder (`%LOCALAPPDATA%\VotV\Assets` unless you changed it) is copied to the other players when they join. **Sync now** in F8 checks again.
- **Music:** only songs you tick under **Share my music** in F8 are shared. Songs you receive never overwrite yours.
- Very large or unusual files wait in F8 until you click **Allow** or **Skip**.
- Players can offer their own files to the host with **Check my contributions** and **Push** in F8; the host approves each one.
- If a host's file replaces one of yours, your old one is kept in `%LOCALAPPDATA%\VotV\FolderSync\backups`.
- **VEmu files:** tick **Enable Emulation** in F8 to receive the host's emulator cores and browse the host's ROM library. Cores are programs, so only do this with hosts you trust. Games (ROMs) and BIOS/system files (`VEmu\system`) are never downloaded automatically: pick ROMs in F8 or confirm when **VotV True Netplay** asks to sync exact core, BIOS or ROM files to stay in sync.

## Steam Deck and Linux

- **Black screen for minutes at start, or long freezes when a world loads:** usually a sound output that doesn't answer, often a virtual one made by another program. Close that program, or start the game with `WINEDLLOVERRIDES="dwmapi=n,b;winepulse.drv=d"`.
- For VEmu console video on Steam Deck/Linux (OpenH264), see the **VotV True Netplay** or **VEmu MP Video Streaming** README.

## If something goes wrong

- The log is `%LOCALAPPDATA%\VotV\FolderSync\addon.log` (building: `build-sync.log` in the same folder).
- **F8 does nothing:** check that your mod manager loaded Folder Sync, then look at the log.
- **Nothing syncs:** make sure every player has this same ZIP and the same Multivoid build, then leave and join again.

## Known limits

- Not synced: the wall builder's preview, nails, crack marks, a radio's position inside a song, and the local radio.
- **SmartTV+ (1.1.0):** vanilla TV media sync works on vanilla TVs. SmartTV+'s own phone and projector props are not synced by Multivoid. Streams started from SmartTV+'s own panel stay local. Legacy SmartTV (0.9.6) is not supported.
- This is a test build. On a slow or patchy connection Multivoid can slow everything down for the rest of the session.

## Uninstall

Close the game and turn off or remove Folder Sync in your mod manager (or delete its folder). Files you received and the backups stay.

What changed in each version: `CHANGELOG.md`.

## Credits

Built with AI assistance (OpenAI Codex, Anthropic Claude, and Google Gemini). Uses Dear ImGui, MinHook, nlohmann/json, and the public GameNetworkingSockets interface headers. Multivoid and unreal-shimloader provide the existing game/network and loader environment. See LICENSE and licenses/ for notices. No game files, emulator cores, ROMs or replacement Multivoid DLL are included.
