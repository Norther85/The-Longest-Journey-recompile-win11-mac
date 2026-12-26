# The Longest Journey — static recompilation

The Longest Journey (Funcom, 1999; the GOG release) **statically recompiled to
C**, so it runs as native code on Windows 11. One script checks what the build
needs, recompiles the game from your copy, and puts a shortcut on the desktop.
English and Polish, with a switch between them in the game. The Mac port comes
next.

It is built the way the Desperados, Jagged Alliance 2 and Dungeon Siege
recompilations were, with the same toolkit
([sp00nznet/pcrecomp](https://github.com/sp00nznet/pcrecomp), MIT, kept in
`pcrecomp/`).

> **No game files are included, and none are downloaded for you.** You need
> your own copy. The recompiled C is generated on your machine from your copy
> and stays there: it is gitignored, like the game itself.

To simply play the game today, on a Mac or a PC,
[ScummVM](https://www.scummvm.org) supports it. This project is not finished:
only the beginning has been tested.

| Main menu | First playable scene |
|---|---|
| ![The main menu](docs/screenshots/menu.png) | ![April on the cliff in the prologue](docs/screenshots/ingame.png) |

Both pictures are from the recompiled game.

## Status

| | Status |
|---|---|
| Game identified | GOG build 142 (installer 24607), `game.exe` and four engine DLLs, English and Polish |
| Recompiled to C | English 15,165 functions, Polish 15,168; **0 lift errors**; every function Ghidra finds is there |
| Runs | launcher, logo movie, main menu, new game and the first playable scene. The rest of the game is **not tested** |
| Played by hand | for a few minutes: walking, sound and saving in English, the switch to Polish and saving there |
| Checked by script only | loading a save, in both languages |
| Speed | 16 to 21 frames a second in the first scenes; not yet measured against the original |
| Picture | scaled to the window, fullscreen, shaders and color |
| Mac port | planned, not started: `docs/mac-port.md` |

Known problem: if another program changes the screen's resolution while the
game runs, the picture freezes. Close the game and start it again.

## What you need

- **Windows 10 or 11, 64-bit**, with 5 GB free for both languages.
- **The game from GOG**, build 142 (installer 24607). English, Polish or both.
- **Python 3.10+** with `pefile` and `capstone`.
- **Visual Studio 2022** or its free Build Tools, with *Desktop development with
  C++* (CMake and Ninja come with it).
- **innoextract**, only to unpack an installer.

`.\build.ps1 -CheckOnly` says which of these are there and how to get the rest.
`.\build.ps1 -InstallMissing` gets them with winget and pip.

### Where the game goes

Put the installer files in `cd\`, both the `.exe` and the `-1.bin`:

```
cd\setup_the_longest_journey_142_lang_update_(24607).exe               English
cd\setup_the_longest_journey_142_lang_update_(24607)-1.bin
cd\setup_the_longest_journey_142_lang_update_(polish)_(24607).exe      Polish
cd\setup_the_longest_journey_142_lang_update_(polish)_(24607)-1.bin
```

The script unpacks them and never runs them. A game already installed by GOG is
found by itself, so then `cd\` can stay empty. GOG installs one language at a
time: for both, put the other one's installer in `cd\`.

## Build

From a PowerShell terminal in this folder (or double-click `build.cmd`):

```powershell
.\build.ps1
```

If PowerShell refuses to run scripts, use `.\build.cmd`, which takes the same
options.

It goes through these steps:

1. **Checks the requirements** and says how to get anything missing.
2. **Finds the game**, for each language: `-GameDir` if given, else what the
   last run used, else `extract\`, else the installer in `cd\`, else the GOG
   install.
3. **Recompiles**: rebase → catalog → lift → build. A stage whose inputs have
   not changed is skipped. Each stage's log is in `tlj-recomp\work\logs\`.
4. **Checks** that each new program maps its game and binds every import.
5. **Makes a shortcut**, "The Longest Journey (recompiled)", on the desktop and
   in the Start menu.

From the two installers to both programs took 2.5 minutes on the PC this was
made on, about half of that unpacking and building. A second run with nothing
changed takes 2 seconds.

Unlike the other projects, it does not replace the game's exe: the recompiled
game is a program of its own, and your GOG install stays as it is.

| Option | |
|---|---|
| `-CheckOnly` | check the requirements, nothing else |
| `-InstallMissing` | get what is missing with winget and pip, then go on |
| `-GameDir DIR` | a folder with `game.exe`; the language is recognised |
| `-Lang en`, `-Lang pl` | one language only (default: every one found) |
| `-NoInstall` | build, no shortcuts |
| `-Restore` | remove the shortcuts |
| `-Force` | redo every stage |
| `-BuildType` | `RelWithDebInfo` (default), `Release`, `Debug` |

## Play

Use the shortcut, or double-click `tlj-recomp\build\tlj.exe`.

| Key | Does |
|---|---|
| **F10** | settings: English or Polski, scaling, color, fullscreen, mute |
| **F11** or **Alt+Enter** | fullscreen and back |
| **F12** | scaling: sharp, smooth, crt, nearest, integer |
| **F9** | color: natural or vivid |
| **F1**, **F2**, **F3** | the game's own: diary, save, load |
| **Esc** | skips a movie or a line |

Changing the language starts the game again, so save first. **Each language has
its own saves**: the game cannot load a save made in the other one. They are in
`tlj-recomp\game\Save` and `tlj-recomp\game-pl\Save`.

The settings are kept in `tlj_recomp.ini` beside the program.

## If something goes wrong

- **The build stops**: the message names the stage and its log in
  `tlj-recomp\work\logs\`.
- **The game stops**: `tlj-recomp\build\tlj.log` says why. It covers the last
  run started from the shortcut or by double-click.
- **To see it live**: `.\tlj-recomp\build\tlj.exe --run` in a terminal. Without
  `--run` it is a dry run there, which only checks the build. `--help` lists the
  options for testing.

## Layout

```
build.ps1, build.cmd   check, build, shortcut, restore
cd/                    your GOG installers (gitignored)
extract/               their unpacked copies (gitignored)
pcrecomp/              recompiler toolkit and runtime
tlj-recomp/            this game: tools/, run_lift.py, src/runtime/host.c
docs/plan.md           findings and status
docs/mac-port.md       plan for the Mac version
```

By hand, from `tlj-recomp\`, with `game` a junction to the game's folder
(`game-pl` and `$env:TLJ_LANG = 'pl'` for Polish):

```powershell
py -3 tools\rebase.py; py -3 tools\catalog.py; py -3 run_lift.py; .\build.cmd
```

## License

MIT (`LICENSE`). pcrecomp has its own `LICENSE` and `NOTICE`. Not made or
endorsed by Funcom or GOG.
