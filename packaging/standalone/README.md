# VotV Folder Sync 0.5.0 test 4 (beta)

A co-op add-on for **Voices of the Void 0.9.0n** with the **Multivoid** mod. It keeps everyone's game matching:

- **Custom files:** the host's custom pictures, music and VHS videos reach every player.
- **Building:** walls made with the wall builder show up for everyone.
- **Pictures, TVs and radios:** custom posters, rugs, paintings and flags look the same for everyone, and TVs and internet radios play the same thing.
- **Console games (with the VEmu mod):** watch a friend's console game live on the TV and play along as player 2 to 4.

Every player should install this mod (this same version) and use the same Multivoid build.

## You need

- Voices of the Void **0.9.0n**, running in **DirectX 11**.
- **Multivoid** b292 (b208 also works) with **unreal-shimloader**. Keep Multivoid as it is; this mod does not replace it.
- For console games: **VEmu 1.1.1** (it needs the ReFusion mod; a mod manager adds it). In VEmu's settings set **RHI Mode** to 0 (D3D11).

## Install

Close the game first.

- **Gale or r2modman:** import this ZIP as a local mod. Keep unreal-shimloader and Multivoid turned on.
- **By hand:** make a folder named `VotV-FolderSync` in your shimloader mod folder (in Gale: `shimloader/mod`) and copy everything from this ZIP's `mod` folder into it. You should end up with `VotV-FolderSync/dlls/main.dll`, `VotV-FolderSync/Scripts/main.lua` and `VotV-FolderSync/enabled.txt`. If an older test left a `netplay` folder in there, delete it.

Start the game and press **F8**: the Folder Sync menu opens. Host or join through Multivoid as usual.

## Keys

| Key | What it does |
|---|---|
| **F8** | Opens and closes this mod's menu. |
| **F9** | At a TV showing a friend's console game: take a controller. Press again to give it back. |

Change either one in **F8 > Keys** (combinations such as Ctrl+F8 work too). To go back to F8 and F9, delete `keys.json` in `%LOCALAPPDATA%\VotV\FolderSync`.

## Sharing files

- The host's Custom folder (`%LOCALAPPDATA%\VotV\Assets` unless you changed it) is copied to the other players when they join. **Sync now** in F8 checks again.
- **Music:** only songs you tick under **Share my music** in F8 are shared. Songs you receive never overwrite yours.
- Very large or unusual files wait in F8 until you click **Allow** or **Skip**.
- Players can offer their own files to the host with **Check my contributions** and **Push** in F8; the host approves each one.
- If a host's file replaces one of yours, your old one is kept in `%LOCALAPPDATA%\VotV\FolderSync\backups`.
- **VEmu games:** tick **Enable Emulation** in F8 to receive the host's emulator cores. Cores are programs, so only do this with hosts you trust. Games (ROMs) and BIOS/system files (`VEmu\system`) are never downloaded by themselves: pick ROMs in F8 or confirm when True Netplay asks to sync exact core, BIOS or ROM files to stay in sync.

## Console games (VEmu)

Tested with SNES, NES and N64 games; other VEmu consoles should work the same way.

- **Watch:** walk up to the TV a friend's VEmu console is plugged into. You see and hear their game. You don't need to have the game.
- **Play along:** the owner ticks **Let other players join my game as player 2 to 4** in F8. At the TV press **F9** to take a controller. Seats go in order: player 2, then 3, then 4. You can't walk while you hold a controller.
- **Your controls** are the ones you set in your own VEmu for that console (VEmu's F9 menu > Controls). Pick your gamepad in **F8 > Keys** (any gamepad, gamepad 1 to 4, or keyboard only). Xbox-style gamepads work directly; PlayStation and Switch pads work through Steam Input. If your VEmu has no layout for that console, the mod uses:
  - arrows = D-pad, Z X A S = B A Y X, Q W = L R, D C = L2 R2, Enter = Start, Right Shift = Select;
  - N64: arrows = D-pad, W A S D = control stick, Left Shift = Z, Enter = Start.
- **Don't have the game?** You get a notice and can download it from the owner in F8, or just watch.
- **The owner** plays with VEmu's own controls as usual. While this mod is on, F8 no longer resets a VEmu game.
- The game runs on the owner's PC, so other players feel the connection's delay. The separate **VotV True Netplay** mod lets a player who has the same game run it on their own PC instead.

## Steam Deck and Linux

- **No video on the TV, only sound:** the Deck has no video codec the mod can use. Download `openh264-2.7.0-win64.dll.bz2` from ciscobinary.openh264.org, unpack it, and put `openh264-2.7.0-win64.dll` in `%LOCALAPPDATA%\VotV\FolderSync` inside the game's Proton prefix. F8 tells you when it is needed. Windows N needs it too. It is not in this ZIP because Cisco's licence only covers copies each player downloads from Cisco. *OpenH264 Video Codec provided by Cisco Systems, Inc.*
- **Black screen for minutes at start, or long freezes when a world loads:** usually a sound output that doesn't answer, often a virtual one made by another program. Close that program, or start the game with `WINEDLLOVERRIDES="dwmapi=n,b;winepulse.drv=d"`.

## If something goes wrong

- The log is `%LOCALAPPDATA%\VotV\FolderSync\addon.log` (building: `build-sync.log` in the same folder).
- **F8 does nothing:** check that your mod manager loaded Folder Sync, then look at the log.
- **Nothing syncs:** make sure every player has this same ZIP and the same Multivoid build, then leave and join again.
- **A console shows as a red ERROR model:** that player is missing VEmu's props (VEmu needs the ReFusion mod). The TV picture still works.

## Known limits

- Not synced: the wall builder's preview, nails, crack marks, a radio's position inside a song, and the local radio.
- **SmartTV+ (1.1.0):** console streaming and vanilla TV media sync work on vanilla TVs. SmartTV+'s own phone and projector props are not synced by Multivoid, so other players cannot watch a console plugged into them (F8 tells you when this happens). Streams started from SmartTV+'s own panel stay local. Legacy SmartTV (0.9.6) is not supported.
- This is a test build. Real players with real gamepads, and three or more players, have had little testing.
- On a slow or patchy connection Multivoid can slow everything down for the rest of the session.

## Uninstall

Close the game and turn off or remove Folder Sync in your mod manager (or delete its folder). Files you received and the backups stay.

What changed in each version: `CHANGELOG.md`.

## Credits

Built with AI assistance (OpenAI Codex and Anthropic Claude). Uses Dear ImGui, MinHook, nlohmann/json and Opus, the public GameNetworkingSockets interface headers, and the OpenH264 interface headers (the OpenH264 library itself is not included). Multivoid and unreal-shimloader provide the existing game/network and loader environment. See LICENSE and licenses/ for notices. No game files, emulator cores, ROMs or replacement Multivoid DLL are included.
