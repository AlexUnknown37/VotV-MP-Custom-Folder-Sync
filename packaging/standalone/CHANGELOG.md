# Changes

## 0.6.0 — test 1

- **Modular split — VEmu console multiplayer moved to standalone/pairable mods:**
  - All VEmu console runtime code (H.264/OpenH264 video streaming, Opus audio, P2–P4 controls, VEmu memory guards, and VEmu Lua) moved out of Folder Sync into **VotV True Netplay (`0.2.0`)** and the lightweight **VEmu MP Video Streaming (`0.1.0`)**.
  - **Folder Sync (`0.6.0`)** stays slim and focused on Custom assets, wall/decor sync, custom posters/rugs/paintings/flags, TV & internet radio media sync (with SmartTV+ 1.1.0 support), shared music, and optional VEmu file sync (**Enable Emulation** for cores, client-chosen ROMs, and confirmed BIOS/system files).
  - **Automatic pairing (`folder_sync_host_connect`, ABI version 1):** when either **VotV True Netplay 0.2.0+** or **VEmu MP Video Streaming 0.1.0+** is installed alongside Folder Sync, it automatically pairs regardless of mod load order — sharing Folder Sync's single Multivoid hook, single 8 KiB bandwidth budget, single F8 menu, and exact-file sync prompts.
  - **Mixed-install cross-play:** a peer running standalone True Netplay or VEmu MP Video Streaming sends `{"op":"caps","sync":false}` so Folder Sync cleanly skips file/building sync for that peer while consoles still cross-play.
  - Verified with **115/115** native unit checks, **52/52** regression checks, paired two-game lab testing (3,001 frames, 50/50 state checks equal, 0 repairs, exact-ROM sync prompt triggered across ABI), mixed paired-host ↔ standalone-client cross-play (2,844 frames, 47/47 state checks equal, 0 repairs), and duplicate-mod guard verification.

## 0.5.0 — test 4

- **Exact file-safety and "ask to sync" prompts for True Netplay (interface version 3 — update VotV True Netplay to 0.1.0 test 3 together):**
  - **BIOS / system files (`VEmu\system`).** When **Enable Emulation** is on, Folder Sync now catalogs BIOS and coprocessor firmware files under `System/` (skipping `REQUIRED_BIOS.txt` and refusing DLLs / `MZ` executables). They are never downloaded automatically on join; they sync only when you confirm.
  - **Ask to sync missing or mismatched files.** When True Netplay needs an exact core DLL, BIOS/system file or ROM to prevent desyncs, Folder Sync shows an on-screen notice and a dedicated prompt in F8 (**Sync exact file** / **Sync all needed files** / **Skip**). Replacing a different local copy backs up yours into `FolderSync\backups` first, and True Netplay retries automatically once the download finishes.
  - **Force join: ignore file checks (Advanced User).** Added an optional session-only toggle under True Netplay in F8 for players who know their files differ (e.g. translated/patched ROMs or a different local core/BIOS build); skips hash checks and falls back to matching the ROM by filename or stem.
  - Verified with 115 native unit checks, 52 regression checks, 11 `netplay-test connect` checks, and a two-game live lab run under interface version 3.

## 0.5.0 — test 3

- **SmartTV+ (`Moddy-SmartTV_Beta` 1.1.0) compatibility:**
  - **Console video stream on a TV playing a SmartTV+ channel.** Watching another player's console now tags that TV `VEmu.AVInput` while you watch and removes the tag when you walk away (only if this mod added it), so SmartTV+ yields the screen cleanly instead of re-applying its channel texture every two seconds, and restores its channel when you leave.
  - **Vanilla TV media sync with SmartTV+.** SmartTV+ routes TV playback through `smarttv_host.exe`, leaving `GetUrl()` empty and formatting the menu clock as `M:SS / M:SS`. The mod now watches `prop_tv2_C:openLink` (clearing its record if a player switches to a SmartTV+-only panel stream) and parses both `M:SS / M:SS` and `H:MM:SS / H:MM:SS` clocks, so synced VHS/custom videos open once instead of restarting every second and keep play/pause and seek positions in sync.
  - **SmartTV+ phone and projector props.** Those props spawn without a save Key, so Multivoid skips replicating them to clients. `byKey` now ignores empty/`None` keys, and F8 shows a clear notice when a peer's console is plugged into a TV that does not exist in your world.
  - Tested in the two-game lab with SmartTV+ 1.1.0, VEmu 1.1.1 and ReFusion 1.0.1: console stream + restore on a SmartTV+ channel TV, host-to-client TV playback/pause/resume/seek sync, missing-TV detection on a SmartTV+ projector, and 17/17 checks in the True Netplay lab run (80 comparisons equal, 0 repairs, 0 sound gaps). Legacy SmartTV 0.9.6 is not supported (it depends on Fusion rather than ReFusion, and VEmu 1.x only recognizes SmartTV+).

## 0.5.0 — test 2

Everything in test 1 (never released), plus:

- **Fixed after a code review.** None of these was seen in play:
  - A host could send a client any line the client's game script takes from this mod, for example one that names the core file VEmu loads. A client now takes from a host only what a host sends (walls, pictures, flags, TV and radio state, the host's rules), each written out again on one line. The building-sync lab test passed again with it, 23 of 23.
  - A client that knew a file's exact fingerprint could fetch a file the host had not shared: a radio song the host never ticked, or a ROM with emulation off. The host now sends only what its catalog would list for that player (a new regression check).
  - Resizing the game or switching it to full screen could hang it: the menu's lock was held while DirectX asked the window to resize.
  - Closing the menu with its X, or turning the mod off, counted the mouse cursor on the wrong thread, so the cursor could stay visible in the game.
  - Quitting the game while a guest's own emulator played sound could hang on exit.
  - Smaller: a damaged size in VEmu's sound memory, a music file name without a folder, two file removals that could stop every transfer when an antivirus held a file, and a refused netplay mod that stayed loaded. An unused function was removed.

- **A guest's analog sticks and four more buttons.** Playing along now sends a guest's two analog sticks (a gamepad's, or keys bound to them, see the next entry), the L2 and R2 triggers and the two stick clicks, besides the twelve buttons before. N64 games need them: the control stick is the left stick, Z is L2 and the C buttons are the right stick. They reach the owner's game through the video, and VotV True Netplay puts them into its frames. A guest on an older build still sends its buttons, without the sticks. Tested in the two-game lab with Super Mario 64 by test presses (no real gamepad): Start, Z and the left stick reached the owner's VEmu as player 2 through the video, and the owner's true netplay frames.

- **A guest plays with their own VEmu controls, and picks the controller.** Playing along used fixed keys. Now a guest's buttons and sticks come from the layout they set in VEmu for that kind of console (`keymaps\<system>.ini` in their VEmu folder, plus VEmu's per-game file for that game), so rebinding happens in VEmu's own Controls menu. Without such a file the mod uses the usual keys, and for the N64 VEmu's own default layout (W A S D = control stick, Left Shift = Z). The console's owner now tells the others which kind of console and game it is, so each guest reads the right file. F8 > Keys has a new choice, **Controller when you play along at a console**: any gamepad, gamepad 1 to 4, or keyboard only (kept in `keys.json`); while you hold a controller F8 shows which layout and gamepad are in use. Xbox-type (XInput) gamepads only; other pads through Steam Input or a similar program. The names the owner sends only pick a file in the guest's own keymaps folder and are checked first. The file reader has 7 checks in the unit tests. Not yet tested with real hands or a real gamepad.

- **The console offer names the core.** The offer a console's owner sends now carries the core's file name (for example `fceumm_libretro.dll`) besides its fingerprint, so VotV True Netplay can run games on cores other than the SNES one. The two mods talk in version 2 of their line now: a True Netplay build from before this change is refused and everyone plays through the video. Run in the lab with an NES game on `fceumm`: the video and playing along through it worked as with the SNES, and so did true netplay (see that mod's change list).

- **Both keys can be changed, also to combinations.** The menu key (F8) and the seat key (F9) each have a **Change** button in the menu under **Keys**; press the new key, with Shift, Ctrl or Alt held for a combination such as Ctrl+F8, or Esc to keep the old one. A combination works only with its Shift, Ctrl or Alt held; the key alone then goes to the game. The choice is kept in `keys.json` beside `settings.json` and works at once. The keys that play a console game, Esc, the Windows key and Shift, Ctrl or Alt on their own are refused with a reason, and the two may not share a key. Every line of the mod that names a key shows the one picked. No other mod is needed (a shared mod-settings menu such as ModUtils would need a Blueprint pak, which this mod does not have). Tested in a lab game with keys sent straight to its window: keys read from `keys.json` at start (F7 and F6), F8 then left alone, F7 opening the menu, **Change** taking F5 and saving it, Z refused, F5 closing the menu and F7 no longer doing anything. The seat key was not pressed in that test.

- **True netplay is now a mod of its own: VotV True Netplay.** This mod keeps folder sync, walls, pictures, TVs and radios, and for consoles the live video, playing along through it, the ROM offer and the VEmu fixes. Everything about each player's PC running the game itself moved to the other mod, with its core file; this ZIP no longer has a `netplay` folder. Folder Sync looks for that mod among the other mod folders when the game starts and loads it. Without it nothing else changes, and F8 says where true netplay would appear. Players with and without it can play together: the one without it watches and plays through the video. The entries about true netplay below describe that mod now. Tested after the split in the two-game lab: this mod alone passes the 23-check building-sync test and the guest was still running 75 seconds after the host quit; a console game shown as video and played through it by a guest passes with and without the other mod on the owner's side.
- **Fixed: the ZIP's layout for mod managers.** Every earlier ZIP, 0.4.0 included, had `dlls/main.dll` and `Scripts/main.lua` at its top. Gale (read from its source; r2modman works alike) keeps sub-folders only for what lies under a top-level `mod/` folder and puts everything else into the mod's folder by file name alone, so an imported ZIP ended as `main.dll` and `main.lua` side by side and the mod never started. The mod's files are now under `mod/`. Extracting by hand worked before and still does, from that `mod` folder. Not yet tried with a real import.

- **Updated for VEmu 1.1.1** (with its ReFusion mod). VEmu 0.9.9 was not tested again. Three things in VEmu 1.x needed work, all done inside this mod and in memory only:
  - **A guest's buttons were let go again and again.** VEmu 1.x has its own gamepads for players 2 to 4 and clears those players' buttons whenever the owner is not holding the controller. While a guest holds a controller, VEmu now writes player 1 only; the owner's own extra gamepads are off for that time.
  - **F9 opened VEmu's menu too.** F9 is VEmu 1.x's menu key. At a TV where you can take a controller, and while you hold one, F9 now reaches only this mod.
  - **True netplay fell out of step.** VEmu 1.x saves the game after every frame for its rewind, and each save shifts the SNES core's timing a little. With only the owner's PC saving that often, the two games differed 3 times in two minutes in the lab. In a netplay game the real core is now saved only where every PC saves it; VEmu's own saves get the newest of those copies. So with another player in true netplay, rewind goes back in steps of one second and a quick save can be a second old.
  - The fault behind the crash after a host quits is still in VEmu 1.1.1, and the fix below still works on it.
  - Tested on VEmu 1.1.1 in the two-game lab: true netplay with 80 comparisons equal, no repairs and no sound gaps; the guest's buttons arrived while nobody held the owner's controller; 40 forced cases of the fault on each game gave none and the guest was still running a minute after the host quit. The same between a PC (owner) and a Steam Deck, both on VEmu 1.1.1: 89 comparisons equal with no repairs, the Deck's button arrived in the PC's game, 40 forced cases on the Deck gave no fault, and the Deck's game was still running 70 seconds after the PC quit. Not tested: rewind while another player is in the game, F9 pressed by hand, the owner's extra gamepads, VEmu's PlayStation console.

- **Fixed: the game crashing about five seconds after the host quits (Windows), or stopping (Steam Deck), when someone has a VEmu console.** The fault is inside VEmu and shows with Multivoid: when another mod removes an actor at one particular moment of a frame, VEmu stops noticing destroyed consoles for the rest of the session and later uses one that is gone. The mod now prevents that while the game runs, in memory only; VEmu's files are not changed. It finds VEmu by its mod folder, so keep "VEmu" in that folder's name. Forced with a test script on a PC and a Deck: before, it failed at once; after, 40 forced cases on each of three games gave no failure and both guests outlived the host.
- **Fixed: F8 reset the console owner's game.** VEmu resets the running game on F8 while its controller is active, and F8 opens this mod's menu. F8 no longer reaches the game. To have VEmu's reset back, give it another key: `Frontend_Reset` in VEmu's `keymaps\_global.ini`.
- **Fixed: with true netplay on, the console forgot its cartridge.** Loading the game again through the netplay core left the console without its cartridge on record. A VotV save made after that stored an empty console, so the game did not come back on load (VEmu 1.x's resume), and the cartridge could not be taken out by hand. The console is now told its cartridge again after the reload, with the cartridge's own core, so a save never names a file of this mod. A game that has just started is also left alone for ten seconds before the reload, so VEmu's resume goes in first. Tested on VEmu 1.1.1 in the lab: save and load with the cartridge in, on the plain core and with true netplay on, brought the game back where it was each time; then the two-game test passed 13 of 13, with a new check that a guest's button reaches the owner's VEmu on the video way.
- **Three players tested** (a PC host, a second PC game and a Steam Deck): seats as player 2 and 3 through the video; in true netplay all three stay in step, with player 3 watching on its own emulator (its buttons are not used: two players only). Turning true netplay on restarts the owner's game, so guests press F9 again; turning it off puts them back on the video.
- **One hour of true netplay** between the PC and the Deck: 3194 comparisons equal, no repairs, no sound gaps.
- **Fixed: the mod did nothing on a Steam Deck or Linux (Proton).** In every earlier build, 0.4.0 included, it stopped at start with "Junctions and symlinks are not shared", because Proton reports the drive the game and the mods sit on as a link. Found on a real Deck; the mod now starts there.
- **Tested on two real machines** (a Windows PC and a Steam Deck over a home network): joining, folder sync, video of a console game in both directions (the Deck needs the OpenH264 file, as described under test 1), and true netplay in both directions, with either machine hosting. The Deck first looked far too slow (8 minutes to load, joins timing out); the cause was a sound output on that Deck that did not answer, not the graphics. The README's Steam Deck note says how to get around it.
- **True netplay for SNES games (new, optional).** With it, a player who plays along runs the game on their own PC and only the button presses travel, instead of watching a video of the owner's game. The picture is sharp and smooth (60 pictures a second instead of about 25) and it needs a few KB/s instead of 450 kbit/s.
  - The console's owner ticks **True netplay** in F8. The owner's game is loaded again once (about 8 seconds; players holding a controller press F9 again) and goes on where it was: the mod has VEmu save a state into a free state slot (9 down to 3) before the reload, load it after and delete it. Your own states are never overwritten; if those seven slots all hold a state of yours for this game, it starts from the beginning. Tested on the PC with slots 7 to 9 taken: slot 6 was used and removed, the others stayed byte for byte. From then on the owner's games are ready for it.
  - A player who takes a controller with F9 and has **the same game file** and **VEmu's SNES core** on their PC switches to their own emulator by itself; joining copies the owner's running game over (0.4 MB, a few seconds, during which the TV stands still). Everyone else keeps the video. Leaving the controller returns to the video.
  - Both ways stay: untick **Run the game on my own PC when I play along** in F8 to keep playing through the video.
  - The two games are compared once a second. If they ever differ, the owner's game is copied over again; after three differences that player goes back to the video. The same happens when nothing arrives from the owner's game for 30 seconds.
  - Limits: player 1 and 2 only. The owner's presses are instant; a guest's press shows after one trip to the owner and back, on both screens at the same moment. The two F8 switches are not remembered after a restart. VEmu remembers which core file a cartridge was started with, so if you remove this mod, eject and insert the cartridge once.
  - How: the mod brings its own small core file (`netplay\bsnes2014_balanced_libretro.dll`). It is not an emulator; VEmu loads it in place of the SNES core and it passes everything on to your real core, noting each frame's buttons. Nothing in VEmu's or Multivoid's folders is changed.
  - Tested in the two-game lab: 80 comparisons in a row equal, the guest's buttons arrived, 55 pictures a second on the guest's TV, sound without gaps, back to video on leaving, and a guest without the game file stays on video. Not yet tested: two real PCs, real hands, a third player watching meanwhile.

## 0.5.0 — test 1

For players who also have the VEmu mod (SNES games, core `bsnes2014_balanced`). Without VEmu nothing changes.

- **Watch a friend's console game on your TV.** When a player runs a game on a VEmu console plugged into a TV, the other players who walk up to that TV see and hear it as a live video (about 25–30 pictures a second, 450 kbit/s). Nobody needs the ROM to watch.
- **Play along.** The console's owner can tick **Let other players join my game as player 2 to 4** in F8. A watcher then presses **F9** at the TV to take a controller (keyboard or gamepad) and F9 again to give it back. The game runs only on the owner's PC; the others play through the video, so they feel the connection's delay.
- **ROM offer.** When a player starts a game the others do not have, they get a notice and can download that ROM in F8, or just watch. ROMs are still never downloaded without being picked.
- **Steam Deck, Linux (Proton) and Windows N.** These have no usable Windows video codec. Put Cisco's `openh264-2.7.0-win64.dll` (from ciscobinary.openh264.org, unpacked) next to `settings.json` in the Folder Sync folder and the mod uses it; F8 tells you when it is needed. The file is not in this ZIP because Cisco's patent licence covers only copies each player downloads from Cisco. Windows players with Media Foundation need nothing. Tested on Windows with both codecs and mixed; **not yet tested on a real Steam Deck.**
- **Files no longer slow the connection down.** Multivoid cuts a connection to 32 KB/s when more than 8 KB of traffic it did not queue itself is waiting, and one large file or picture was enough. The mod now sends in small pieces and keeps less than 8 KB waiting. In the lab a 2.7 MB ROM went from client to host in 30 seconds while both games streamed video, with no sound gaps. File speed is capped near 1 MB/s.
- Known limits: on a slow or lossy connection the cut to 32 KB/s can still happen once and then stays for the session (files and video get slow; `addon.log` shows `rate=32768`). A player who is still receiving the world from the host may see "Catalog timed out" once; the sync then completes by itself.
- Works only on VotV 0.9.0n (the mod checks the game file and switches the video off on any other build).
- Fixed (present since 0.4.0): when a client dragged a TV's slider, the host sometimes kept the old position and the client jumped back a few seconds later. The client now waits two seconds for its seek to land before telling the host where it is, so a client's resume reaches the others about two seconds later than before.
- Fixed during review: a second viewer's TV could stay black for up to 10 seconds because requests for a full picture were often lost.
- Tested in a two-game lab on one PC with stock Multivoid b292. Not yet tested: two real PCs, three or more players, F9 and the keys with real hands.

## 0.4.0 — test 1

- **TV and internet radio sync.** Everyone sees the same video and hears the same song, playing or paused; TV time stays within about 3 seconds. Any player can pick, pause, resume or seek; the host applies it and everyone follows.
- **Custom pictures show for everyone.** Custom posters, rugs, paintings and flags are repainted when their picture arrives, including mid-game. Wall posters and floor rugs placed or taken down by a client sync through the host.
- **Shared music** is opt-in per song, never overwrites a file, and can be deleted per song or per session.
- **Safer transfers.** Files are checked by content before they replace anything; unusual or very large files wait for Allow or Skip; `online.txt` comes from the host only. The F8 menu shows per-file progress.
- **No more lag from the mod.** Its once-a-second object searches blocked the game for 300–500 ms; both lab games went from 21–26 fps to 59–60.
- Fixed: the mod switched the host's Custom Content rule off whenever the host applied a client's song pick or showed a flag picture.
- Fixed: a host's painting or rug sometimes reached a client without its picture (about 1 lab run in 9); the host now sends each picture name.
- Fixed: the host dropped a client's file-list request that came within 10 seconds of the last one, leaving that client waiting 30 seconds.
- Tested in a two-game lab on stock Multivoid b292. Real two-PC sessions remain unverified.

## 0.3.0 — test 1

- **Building sync.** Walls made with the vanilla wall builder (frames, finished walls, wet-concrete and rad walls) now appear for every player, with the same identity on every machine. The host is authoritative: a client's new frame and its bricks are sent to the host, which builds the wall with the game's own `buildWall`. Wall damage reported by a client is applied by the host. Players joining later get the host's walls from the save plus a snapshot.
- The host validates everything a client sends: a fixed list of wall classes, Key format, finite positions, scale limits, a field whitelist, a rate limit and a total cap. A client cannot create finished walls or remove walls.
- Supports stock Multivoid **b292** as well as b208.
- The package now includes `Scripts/main.lua`; UE4SS runs it beside the DLL from the same folder.
- Tested end-to-end in a two-game lab on both stock Multivoid b292 and b208 (wall-builder tool + bricks, late join, host/client damage, wet-concrete drying, and game-thread-only Lua polling). Real two-PC/manual player sessions remain unverified.

## 0.2.1 — test 1

- Clear old catalogs, requests and queued sends when sessions or host generations change.
- Send large catalogs incrementally; blocked peers no longer hold up other peers.
- Recover from invalid or incomplete catalogs, reject inactive peers, and isolate upload failures.
- Validate folder separation and file limits before saving settings or replacing files; bound received catalog totals and prune stale hash-cache entries.
- Clean up failed DX11 overlay initialization and serialize resize handling; distinguish ROM rows with identical hashes.
- Stop addon sync explicitly on receive-queue overflow while leaving gameplay connected.
- Packaging accepts a selected addon DLL and no longer requires the experimental Multivoid build.
- Still supports only the fingerprinted stock b208 DLL. This build has automated coverage; fresh in-game acceptance remains pending.

## 0.2.0 — test 1

- Separate Folder Sync DLL beside unmodified Multivoid b208.
- Independent F8 settings menu and adapter using exported GNS interface versions.
- Addon handshake and dedicated envelope on the existing connection; ordinary game traffic is forwarded.
- Automatic Custom sync, optional core sync, client-selected ROMs and approved contributions.
- Hash verification, staging, replacement backups and periodic checks.
- Early test release; menu appearance, asset refresh and wider multiplayer compatibility require player testing.
