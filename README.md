# DSR Safe Close - Alt+F4 Saves First (Dark Souls Remastered DLL)

![Alt-F4 Quit (with saving): Alt + F4 saves first, then closes](assets/cover.png)

## Description
DSR Safe Close makes Alt+F4 (and the window's close button) safe in Dark Souls Remastered. Instead of killing the game mid-play, it asks the game to save, waits until your save file has really been written, and only then closes the game, the way Elden Ring and Dark Souls II behave. It usually takes about half a second. It runs inside your own game only, changes nothing on disk except your normal save, and nobody else needs it installed.

> **Tested on** the Steam build of Dark Souls Remastered 1.03.1 from October 2022 (SHA-1 `9150CC63C617332ED3C2C66E7566ED67E3292DA0`), with FPS Unlock v3.4.0 and Seamless Co-op v0.0.4, loaded through LazyLoader by Church Guard. **Offline use only.** The DLL finds the game's save function by itself instead of needing one exact exe, so it is meant to work on other builds too, but that one build is the only one I could test. If it cannot find the function it does nothing and Alt+F4 behaves as normal. Not tested online or with other mods. Using mods on FromSoftware's official servers is at your own risk. Back up your saves.

## Installation instructions
0. You need a DLL loader that loads files from a `dllMods` folder. [LazyLoader by Church Guard](https://www.nexusmods.com/darksouls3/mods/677) works: copy its `dinput8.dll`, `lazyLoad.ini` and a `dllMods` folder into the game's folder (next to `DarkSoulsRemastered.exe`). Skip this if you already have one set up.
1. Download `DSR-Safe-Close-1.1.0.zip` from the [latest release](../../releases/latest) or from [Nexus Mods](https://www.nexusmods.com/darksoulsremastered/mods/1615), or take `DSR-SafeClose.dll` from the `dist` folder.
2. Copy `DSR-SafeClose.dll` into the game's `dllMods` folder.
3. Start the game and load your character. Press Alt+F4 to try it.

To check it works, open `DSR-SafeClose.log` next to `DarkSoulsRemastered.exe` after closing the game. You should see `found the game's save function` at startup and, after Alt+F4, lines like `save verified; closing the game`.
To uninstall, delete `DSR-SafeClose.dll` from `dllMods` (and `DSR-SafeClose.log` if you like).

**No loader?** Rename `DSR-SafeClose.dll` to `iphlpapi.dll` and put it next to `DarkSoulsRemastered.exe` instead. The game already loads that Windows library, and the file passes every one of its functions through to the real one, so nothing else changes. It does not use `dinput8.dll`, so it does not conflict with FPS Unlock, ReShade or Seamless Co-op. Use one way or the other, not both.

## Main features
- Alt+F4, the window's close button and the taskbar's Close all save first, then close.
- It asks the game to save with the game's own save function, the same one its Quit Game uses. It does not write your save itself.
- It does not just wait a fixed time. It watches your save files (`.sl2`, and `.co2` for Seamless Co-op) and closes once they have been written and stayed unchanged for 0.4 seconds.
- If the save has not finished after 12 seconds, or the game will not start one, it closes anyway, so Alt+F4 can never get stuck.
- The game's own Quit Game from the title menu is left alone.
- No settings and no ini. One small log file, `DSR-SafeClose.log`.
- Open source (MIT).

## Requirements
- Steam version of Dark Souls Remastered (`DarkSoulsRemastered.exe`). Tested on build 1.03.1 from October 2022 (SHA-1 `9150CC63C617332ED3C2C66E7566ED67E3292DA0`). At startup the DLL searches the running game for the save function's byte signature and uses it only if it finds exactly one match; otherwise it does nothing and writes a note to `DSR-SafeClose.log`.
- [LazyLoader by Church Guard](https://www.nexusmods.com/darksouls3/mods/677) or another DLL loader that loads files from `dllMods`, or the `iphlpapi.dll` way above.

## Compatibility
- **FPS Unlock by zofrea1** ([DS1-FPS-Unlock-PTDE-Remastered](https://github.com/zofrea1/DS1-FPS-Unlock-PTDE-Remastered)): works with it. Tested with FPS Unlock v3.4.0 loaded through LazyLoader's `[CHAINLOAD]`. Put the FPS Unlock DLL (renamed from its `dinput8.dll`) in `dllMods` and name it in `lazyLoad.ini` as `dll=dllMods\DSR-FPS-Unlock.dll`; this mod needs nothing special.
- **Seamless Co-op:** tested, saves the `.co2` file the same way.
- **Other mods that change the window's close handling:** this mod takes over the game window's close request. A mod that does the same can interfere with either one. Turn one of them off.

## Shout outs
Thanks to ChurchGuard for LazyLoader, which makes DLL mods like this one easy to install. Thanks to zofrea1 for the DS1 FPS Unlock, which the loader layout was tested with.

## How it works
When the game window appears, the DLL finds the game's save function by searching the running game's code for its byte signature (addresses and structure offsets that change between builds are wildcards) and finds the `PostMessageW` import through the exe's import table. Then it wraps the window procedure. A close request (Alt+F4 is `SC_CLOSE`) is held back, and the game's own save function (the one boot-flow steps 59 and 74 of its Quit Game call) is called on the game's main thread. A timer then watches the save files' sizes and times. Once they have changed and then settled, it posts the same `WM_CLOSE` message the game itself posts at the end of Quit Game, and the game shuts down normally. The game's own close message is recognized by watching its `PostMessageW` and is let through untouched. Nothing on disk is modified.

## Known limits
- Tested on one build only (1.03.1, October 2022). On another build the DLL should still find the save function, and if it cannot (or the signature matches more than one place) it does nothing, logs a note, and Alt+F4 works as usual. I could not test a second build, so if you try one, keep a backup of your save and check `DSR-SafeClose.log` for `found the game's save function`.
- In the world the game does not report when a save is done, so "done" means your save file was written and stayed unchanged for 0.4 seconds.
- The game's own shutdown takes a few seconds after the save (the audio may linger for about 4 seconds). That is the game, not this mod.
- Offline use only. Using mods on FromSoftware's official servers is at your own risk.

## Changelog
**1.1.0**
- No longer tied to one exact exe: the save function is found by its byte signature and the PostMessageW import by name. If either cannot be found, the DLL does nothing and Alt+F4 behaves as normal. The log now says where the function was found.

**1.0.0**
- First release.

## Build
Needs Visual Studio 2022 with the C++ x64 tools: run `build.bat`. It produces `build\DSR-SafeClose.dll` (and a copy named `iphlpapi.dll`). `src\exports.asm`, `src\iphlpapi.def` and `src\ordinals.inc` are generated from the export list of Windows 11's `iphlpapi.dll` (313 functions); an export a given Windows does not have returns 0 instead of crashing.

## AI disclosure
**Code (AI-Generated):** The mod's C++ source was written almost entirely by AI, with Anthropic's Claude (Claude Code). That covers the DLL, the pass-through stubs, the log output and the build script. The AI also found the game's save function by tracing the game's own Quit Game (logging the call stacks of its save-file writes) and reading its code, then built and packaged the release.

**Human role:** I (the author) decided what the mod should do, tested it in the game myself with and without Seamless Co-op, checked that the game saved and loaded correctly, and approved the final release. The source is public so anyone can review it.

**Media (AI-Generated):** The text of this README and the release notes was drafted by Claude. The mod itself includes no AI-generated art, textures, audio, voices or other assets.

## License
MIT. See `LICENSE`. Not affiliated with FromSoftware or Bandai Namco. Back up your saves.
