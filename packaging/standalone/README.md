# VotV Folder Sync — 0.5.0 test 2

A separate in-game mod for **VotV 0.9.0n**, **stock Multivoid b292 or b208** and **DirectX 11**. Between Multivoid players it syncs your **Custom assets folder**, **walls built with the vanilla wall builder**, **custom posters, rugs, paintings and flags**, and what **TVs and internet radios** play. With the **VEmu** mod it also shows a friend's **console game on your TV** and lets you play along. Press **F8** for folder-sync settings. There is no companion app or browser page.

**Keys.** The mod has two keys: **F8** opens its menu and **F9** takes or gives back a controller at a friend's console. Both can be changed in the menu under **Keys**: click **Change** and press the new key, holding Shift, Ctrl or Alt with it for a combination such as Ctrl+F8 (Esc keeps the old one). A combination works only with its Shift, Ctrl or Alt held, and the key alone then goes to the game as usual; a key without them works whatever else is held. The choice is kept in `%LOCALAPPDATA%\VotV\FolderSync\keys.json`; delete that file to go back to F8 and F9. The keys that play a console game, Esc, the Windows key, and Shift, Ctrl or Alt on their own cannot be picked, and the two may not share a key (F8 and Ctrl+F8, say). The menu key never reaches the game, so pick one the game does not use (VotV saves with F5 and F6). No other mod is needed for this. Everywhere below, F8 and F9 mean the keys you picked.

This is an early test build. The adapter accepts two fingerprinted stock Multivoid DLLs (b208 and b292). An unknown Multivoid build leaves automatic sync disabled and reports that an adapter update is needed. Do not replace Multivoid's main.dll. This ZIP contains Folder Sync only; keep your normal Multivoid installation enabled. Everyone in the lobby needs the same Multivoid build and this same ZIP.

## Building sync

- Walls, wall frames, wet-concrete and rad walls built with the vanilla wall builder appear for every player with the same identity.
- The host owns walls. When a client places a frame and fills it with bricks, the host builds the wall and sends it to everyone. Damage a client deals to a wall is applied by the host.
- A player who joins later receives the host's walls from the save, then a snapshot of anything built since.
- The game-side half is `Scripts/main.lua`, which UE4SS runs from this same folder; it needs UE4SS Lua support, which shimloader provides. Its log is `%LOCALAPPDATA%\VotV\FolderSync\build-sync.log`.
- Not synced yet: the wall builder's placement preview, nails and the nail gun, crack decals. Wet-concrete drying runs on each machine and can briefly differ.

## Custom pictures, TVs and radios

- **Custom pictures.** Custom posters, rugs, paintings and flags show the same picture for everyone. When a picture file arrives mid-game the mod reloads the game's custom lists and repaints placed items; no restart or manual refresh is needed. Wall posters and floor rugs can be placed and taken down by clients too.
- **TVs.** Everyone sees the same video on a TV channel, playing or paused, at the same time (within about 3 seconds). Anyone can pick a video, pause, resume or drag the slider; the change goes to the host and then to everyone.
- **Internet radios.** Everyone hears the same song or stream, playing or paused. A radio's position inside a song is not synced, so songs start together but are not seek-synced.
- **Custom Content rule.** While in the host's world a client uses the host's Custom Content game rule and gets its own back on leaving.
- **Shared music.** Songs in `Custom/radio` are shared only if you tick them under **Share my music** in F8. Received songs never overwrite your files and are listed under **Received music**, where you can delete them per song or per session.
- Files are checked before they are accepted (type by content, no executables outside cores, http(s) links only in `online.txt`). Very large or unusual files wait in F8 for **Allow** or **Skip**.
- Not synced: the local radio, video playlists' random/shuffle order (the host's choice wins).
- Plugging a VEmu console into a TV pauses that TV channel's video for everyone, and unplugging resumes it.

## Game consoles (with the VEmu mod)

Tested in the game with SNES games on the `bsnes2014_balanced` core and an NES game on `fceumm`; other VEmu systems may work and were not tried in the game. Only on VotV 0.9.0n. Made for **VEmu 1.1.1** (which needs the ReFusion mod; a mod manager installs it with VEmu). VEmu 0.9.9 worked with earlier builds of this test and was not tested again. Set VEmu's **RHI Mode** to 0 (D3D11): VEmu recommends D3D12, but this mod needs DirectX 11.

- **Watching.** When a player runs a game on a VEmu console plugged into a TV, walk up to that TV: you see and hear the game as a live video. You do not need the ROM. F8 shows who has a console on under **Game consoles**.
- **Playing along.** The console's owner ticks **Let other players join my game as player 2 to 4** in F8. At the TV, press **F9** to take a controller and F9 again to give it back. Seats go in order: the owner is player 1, the first to take a controller is player 2, the next player 3, then player 4; a seat given back goes to the next one who asks. **Your controls are the ones you set in VEmu** for that kind of console (VEmu's F9 menu > Controls, kept in VEmu's `keymaps` folder, a game's own layout file too). Rebind them there. When VEmu has no layout for that console on your PC, the mod uses the usual keys: arrows, Z X A S = B A Y X, Q W = L R, D C = L2 R2, Enter = Start, Right Shift = Select, and for the N64 VEmu's own layout (W A S D = control stick, Left Shift = Z, Enter = Start). Xbox-type gamepads work, with their sticks and triggers; in a layout that does not use the left stick (SNES and the like) it works the D-pad. **Which controller:** F8 > Keys > "Controller when you play along at a console": any gamepad, gamepad 1 to 4, or keyboard only. While you hold a controller, F8 says where your controls came from. A PlayStation or Switch pad works only through a program that makes it look like an Xbox pad (Steam Input does). The keys you set for this mod's menu and seat are never sent to the game. While you hold a controller your character does not walk. The game runs on the owner's PC only, so you feel the connection's delay.
- **True netplay is a separate mod.** With **VotV True Netplay** installed beside this mod, a player who plays along and has the same game file runs the game on their own PC and only the button presses travel. This ZIP does not contain it. Without it everything above works as described; F8 says where true netplay would appear. A player without that mod can still watch and play along through the video in a game whose owner has it.
- **ROM offer.** When someone starts a game you do not have, you get a notice. Open F8 to download that ROM, or just watch.
- **Steam Deck, Linux (Proton) and Windows N** have no usable Windows video codec. Download `openh264-2.7.0-win64.dll.bz2` from ciscobinary.openh264.org, unpack it, and put `openh264-2.7.0-win64.dll` in `%LOCALAPPDATA%\VotV\FolderSync` next to `settings.json` (on a Deck that folder is inside the game's Proton prefix). The mod checks that it is Cisco's file and then uses it; F8 tells you when the file is needed. To stop using it, delete the file. It is not in this ZIP: Cisco's patent licence covers only copies each player downloads from Cisco. *OpenH264 Video Codec provided by Cisco Systems, Inc.*
- **Steam Deck or Linux: the game sits on a black window for minutes, or freezes for about two minutes when a world loads.** On our test Deck the cause was a sound output that did not answer (a virtual one made by another program). The game lists the sound devices when it starts and at every world load, and under Proton each listing then hung: about a minute at start and two minutes per load, long enough for a Multivoid join to time out. The game does this listing itself, with or without this mod. Close the program that owns that output, or add `winepulse.drv=d` to `WINEDLLOVERRIDES` when starting the game (with a mod loader that becomes `WINEDLLOVERRIDES="dwmapi=n,b;winepulse.drv=d"`). The test Deck then went from start to standing in the world in 42 seconds instead of about 8 minutes, joined a PC in 58 seconds, and ran at about 40 pictures a second; lower graphics settings made no measurable difference.
- **Two VEmu problems the mod works around.** VEmu resets the running console game when F8 is pressed while its controller is active, and F8 is this mod's menu key; the mod now keeps F8 from the game. To have VEmu's reset back, give it another key: `Frontend_Reset` in VEmu's `keymaps\_global.ini`, or move this mod's menu to another key (F8 then reaches VEmu again). And together with Multivoid, VEmu (1.1.1 too) could lose track of destroyed consoles: a Windows guest then crashed about five seconds after the host quit, and on a Steam Deck the game could stop. The mod now prevents that fault while the game runs (in memory only; VEmu's files are not changed). It finds VEmu by its mod folder, so keep "VEmu" in that folder's name. Tested with one console in the world; with two or more it has not been tried.
- **With VEmu 1.x, two more things.**
  - **F9** also opens VEmu's own menu. At a TV where you watch another player's game and may take a controller, and while you hold one, F9 is this mod's key and VEmu's menu stays shut. Everywhere else F9 opens VEmu's menu as before. If you move the seat key to another key, F9 always opens VEmu's menu.
  - **The owner's extra gamepads.** VEmu 1.x lets the owner plug in gamepads for players 2 to 4. While a guest holds a controller those are switched off (the owner stays player 1); they work again when the last guest gives the controller back. Without this, VEmu 1.x lets go of a guest's buttons again and again. Done in memory only; VEmu's files are not changed.
- **The console's owner** plays with VEmu's own controls: hold R on the controller to pick it up, left click to make it active, left click again to walk around.
- Known limits: a player whose game lacks VEmu's props (VEmu needs the ReFusion mod for them; Fusion with VEmu 0.9.9) sees the console as the game's red ERROR model (the TV picture is fine). Three players were tested once (a PC host, a second PC game and a Steam Deck); the Deck in Game Mode and its own controls have not been tested. On a slow or lossy connection Multivoid can cut the connection to 32 KB/s for the rest of the session; video and file transfers then get slow (`addon.log` shows `rate=32768`).

## Evidence

The true netplay runs below were made while it was still part of this mod; it is now the separate VotV True Netplay mod, and what was run again after the split is in that mod's change list.

0.5.0 test 2, unattended round on a PC and a Steam Deck: one hour of true netplay between them with 3194 once-a-second comparisons equal, no repairs and no sound gaps; the owner's and a guest's controls driven with real key presses on the PC; three players at once (seats as player 2 and 3 through the video, all three in step in true netplay). The crash after the host quits was forced on purpose with a test script: without the fix VEmu's clean-up stopped within 14 ms on the PC and the Deck logged the errors of its earlier exit; with the fix, 40 forced cases on each of three games gave none, and both guests were still running a minute after the host quit. Not tested: the Deck's own buttons, sound by ear, Game Mode.

0.5.0 test 2 (true netplay): two real stock-b292 games on one PC. The host's game restarted through the mod's core file in 8 seconds; the client took a controller and its own emulator took the game over; 80 once-a-second comparisons of the two games were equal over 80 seconds; the client's button reached the host's game and changed the client's own screen; 55 pictures a second on the client's TV and sound without gaps; leaving the controller returned to the video; a client without the game file stayed on the video. Without the game, the same rules ran 10,000 frames of two games through a late join, a forced fault, a loaded save and a reset. Not tested: real hands, three players.

0.5.0 test 2 on two real machines (a Windows PC and a Steam Deck on SteamOS 3.8 with Proton Experimental, the Deck hosting, home network): the PC joined and the mod synced; the Deck's console game showed on the PC at 31 pictures a second with sound once Cisco's OpenH264 file was on the Deck (sound only without it), and the PC's on the Deck at 30; true netplay ran in both directions, each for 70 once-a-second comparisons, all equal, with the guest's held button seen in 600 of 600 of the owner's frames. The Deck ran in Desktop Mode, started by script, with low graphics settings; nobody looked at the screens or pressed real keys.

Second round on the same two machines, the PC hosting and owning the console, the Deck's sound path switched as described above and its graphics settings left alone: the Deck joined in 58 seconds, showed the PC's console game at 22–27 pictures a second with sound, then took a controller and ran the game on its own emulator for 70 once-a-second comparisons, all equal, with no sound gaps, while its own game ran at 38 pictures a second. The `WINEDLLOVERRIDES` change was made in the test start script, not through Steam's launch options.

0.5.0: two real stock-b292 games on one PC. Each game showed the other's console game on its TV at 23–30 pictures a second with sound, in both directions at once and with either video codec; a seat was taken and given back and test button presses reached the owner's game as player 2; a ROM offered by either side arrived with the same SHA-256, and a 2.7 MB ROM uploaded while both games streamed took 30 seconds with no sound gaps. The 32-check test from 0.4.0 passes on this build. F9 and the keys were not pressed by hand, and nothing was run on a Steam Deck.

0.4.0: two real stock-b292 games on one PC ran a 32-check test (walls, late join, custom pictures arriving before and after placement, wall posters and floor rugs from both sides, TV video with pause, resume and seeks from both sides, radio songs, flags, shared music). Both games held 59–60 fps with the mod running. Real two-PC play has not been tested.

0.3.0: two real stock-b208 games on one PC. The host's saved wall kept the same Key on the client, host-spawned walls and a health change reached the client, a client's frame was adopted by the host, and filling it made the host build the wall, which then appeared on the client.

Earlier 0.2.0 evidence: two real stock-b208 game processes joined successfully and synchronized Custom/core fixtures, including a 252 KB multi-chunk Custom file with matching hashes. The ROM fixture was not downloaded automatically. A stock-only client also completed joining the addon host. The overlay initialized, but screenshot capture failed. Overlay appearance/input, ROM selection through the actual menu, VEmu hot reload and remote-PC/NAT sessions remain unverified.

## Install

Close VotV first. Both the host and every player who wants folder sync must install this same test ZIP. Stock Multivoid still handles joining and gameplay.

**Gale:** in your Voices of the Void profile, use the local mod/ZIP import option and select this ZIP. Keep unreal-shimloader and the normal Multivoid package enabled. The archive has `manifest.json` at the top and the mod's files under `mod/`, as the mod managers expect.

**Manual:** create `VotV-FolderSync` inside the mod folder your shimloader profile uses. Extract this ZIP somewhere else and copy what is inside its `mod` folder into `VotV-FolderSync`, so the result is `VotV-FolderSync/dlls/main.dll`, `VotV-FolderSync/Scripts/main.lua` and `VotV-FolderSync/enabled.txt`. If an earlier test left a `VotV-FolderSync/netplay` folder, delete it: true netplay is now the separate VotV True Netplay mod. In a Gale profile the parent folder is `shimloader/mod`. Do not extract it into Multivoid's folder and do not install duplicate Folder Sync copies.

Launch normally in DirectX 11. Press F8 to open or close the Folder Sync menu. Use Multivoid's usual menu to host or join. If F8 does not open, check the addon log below and confirm your mod manager loaded Folder Sync. Do not use the earlier modified Multivoid/protocol-50001 experiment with this package.

## Test

1. Put a small new image in the host's Custom assets folder. Use a test copy of your folders for the first run; changing folders and clicking **Save settings** is available in F8.
2. Host/join through stock Multivoid. The client automatically receives missing or changed Custom assets. **Sync now** and periodic checks repeat the comparison.
3. Enable **Emulation** on both peers, then save settings. The VEmu data root defaults to `%LOCALAPPDATA%\VEmu`. Cores live in its `cores` folder and ROMs in its `roms` folder. A VEmu `settings.ini` data-root override is detected when available.
4. Core DLLs are executable plugins supplied by the host. Enable Emulation only when you accept that host's cores. Matching libretro cores and core metadata are automatically synchronized.
5. On the client, select ROMs in the host library and click **Download selected ROMs**. ROMs are never downloaded just because you join. Share only content you intend the group to receive.
6. For client contributions, use **Check my contributions** and **Push**. The host must approve each offer before its contents upload.

Default Custom path: `%LOCALAPPDATA%\VotV\Assets`. The host is authoritative for shared paths. Client-only files remain. There is no mirror deletion or personal-save sync. Conflicting host files replace client files with backups; keep your own edits backed up before testing.

## Backups and troubleshooting

Settings and the addon log: `%LOCALAPPDATA%\VotV\FolderSync\settings.json` and `addon.log`. Transfer status and recent activity also appear in F8. Replace/corruption failures appear there; a failed file does not silently overwrite its destination.

Replaced originals are under `%LOCALAPPDATA%\VotV\FolderSync\backups`. Each replacement includes an `original` file and a `restore.json` recording the destination and original hash. To restore, close the game, retain any newer version you want, then copy that `original` back to the destination recorded in its `restore.json`.

If the host's Folder Sync does not respond, confirm both peers use this package and the supported stock Multivoid build, then leave and rejoin. Rejoin also resets addon sync after a receive-queue overflow. An incomplete catalog times out after 30 seconds without progress, allowing another check. The addon must be enabled before the session connects. A stock-only client joining an addon host passed the earlier local test; peers without Folder Sync do not transfer content. Larger mixed groups and the addon-client/stock-only-host direction still need testing.

VEmu may need a rescan or game restart for a new core; a locked core file will be refused.

To disable/uninstall: close VotV, disable Folder Sync in your manager or remove only its mod folder, then restart. In-process loader reload is not a supported way to remove its hooks. Accepted content and backups remain after uninstalling the mod.

## Credits

Built with AI assistance (OpenAI Codex and Anthropic Claude). Uses Dear ImGui, MinHook, nlohmann/json and Opus, the public GameNetworkingSockets interface headers, and the OpenH264 interface headers (the OpenH264 library itself is not included). Multivoid and unreal-shimloader provide the existing game/network and loader environment. See LICENSE and licenses/ for notices. No game files, emulator cores, ROMs or replacement Multivoid DLL are included.
