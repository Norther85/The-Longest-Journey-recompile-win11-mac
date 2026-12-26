# The Longest Journey — static recompilation

The Longest Journey (Funcom, 1999; the GOG release) **statically recompiled to
C**, so it runs as native code on Windows 11 and on Macs with Apple Silicon. One
script checks what the build needs, recompiles the game from your copy, and puts a
shortcut on the desktop, or an application on the Mac. English and Polish, with a
switch between them in the game.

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

The game is GOG build 142 (installer 24607): `game.exe` and four engine DLLs, in
English and in Polish.

| | Windows | Mac |
|---|---|---|
| Recompiled to C | English 15,165 functions, Polish 15,168; **0 lift errors**; every function Ghidra finds is there | the same and Microsoft's MFC42, which a Mac does not have: 29,860 and 29,863; **0 lift errors** |
| Runs | launcher, logo movie, main menu, new game and the first playable scene. The rest of the game is **not tested** | the same, and the scene next to it. The rest is **not tested** |
| Played by hand | for a few minutes: walking, sound and saving in English, the switch to Polish and saving there | for a few minutes in English: sound, settings, saving, loading |
| Checked by script only | loading a save, in both languages | loading a save, also one made on Windows; Polish; the switch between the languages |
| Speed | 16 to 21 frames a second in the first scenes; not yet measured against the original | 60 frames a second there, on an M4 |
| Picture | scaled to the window, fullscreen, shaders and color | the same |

Known problem on Windows: if another program changes the screen's resolution while
the game runs, the picture freezes. Close the game and start it again.

How the Mac version was made, and where it differs: `docs/mac-port.md`.

## What you need

**The game from GOG**, build 142 (installer 24607). English, Polish or both.

On Windows:

- **Windows 10 or 11, 64-bit**, with 5 GB free for both languages.
- **Python 3.10+** with `pefile` and `capstone`.
- **Visual Studio 2022** or its free Build Tools, with *Desktop development with
  C++* (CMake and Ninja come with it).
- **innoextract**, only to unpack an installer.

`.\build.ps1 -CheckOnly` says which of these are there and how to get the rest.
`.\build.ps1 -InstallMissing` gets them with winget and pip.

On a Mac:

- **Apple Silicon** (M1 or later), with 5 GB free for both languages. Tested on one
  Mac so far: an M4 with macOS 26.5.
- **Apple's command line tools**: `xcode-select --install`.
- [**Homebrew**](https://brew.sh), and from it `cmake`, `ninja`, `pkgconf`, `sdl2`,
  `sdl2_ttf` and `ffmpeg`; `innoextract`, only to unpack an installer.
- **Python 3.10+** with `pefile` and `capstone`.

`zsh build.command --check` says which of these are there. `zsh build.command
--install-missing` gets what Homebrew and pip can.

### Where the game goes

Put the installer files in `cd\`, both the `.exe` and the `-1.bin`:

```
cd\setup_the_longest_journey_142_lang_update_(24607).exe               English
cd\setup_the_longest_journey_142_lang_update_(24607)-1.bin
cd\setup_the_longest_journey_142_lang_update_(polish)_(24607).exe      Polish
cd\setup_the_longest_journey_142_lang_update_(polish)_(24607)-1.bin
```

The script unpacks them and never runs them. On Windows a game already installed by
GOG is found by itself, so then `cd\` can stay empty. GOG installs one language at a
time: for both, put the other one's installer in `cd\`. On a Mac you can also give an
installed game's folder, copied from a PC: `--game FOLDER`.

## Build

On Windows, from a PowerShell terminal in this folder (or double-click `build.cmd`):

```powershell
.\build.ps1
```

If PowerShell refuses to run scripts, use `.\build.cmd`, which takes the same
options.

On a Mac, in the Terminal: type `cd`, a space, drag this folder into the window, press
Return, and then

```sh
zsh build.command
```

Both go through these steps:

1. **Checks the requirements** and says how to get anything missing.
2. **Finds the game**, for each language: `-GameDir` or `--game` if given, else what
   the last run used, else `extract\`, else the installer in `cd\`, else (Windows)
   the GOG install.
3. **Recompiles**: rebase → catalog → lift → build. A stage whose inputs have
   not changed is skipped. Each stage's log is in `tlj-recomp\work\logs\`
   (`work-mac` on a Mac).
4. **Checks** that each new program maps its game and binds every import.
5. On Windows, **makes a shortcut**, "The Longest Journey (recompiled)", on the
   desktop and in the Start menu. On a Mac, **makes an application**, "The Longest
   Journey", in Applications.

From the two installers to both programs took 2.5 minutes on the PC this was
made on, about half of that unpacking and building. A second run with nothing
changed takes 2 seconds. On an M4 Mac mini, one installer took 2.5 minutes, and a
second run 4 seconds.

Unlike the other projects, it does not replace the game's exe: the recompiled
game is a program of its own, and your GOG install stays as it is.

**The Mac's application holds the whole game**, 2.8 GB with both languages, so that it
needs nothing else afterwards: not this folder, not Homebrew. It is yours alone. Do not
pass it on.

| Windows | Mac | |
|---|---|---|
| `-CheckOnly` | `--check` | check the requirements, nothing else |
| `-InstallMissing` | `--install-missing` | get what is missing, then go on |
| `-GameDir DIR` | `--game DIR` | a folder with `game.exe`; the language is recognised |
| `-Lang en`, `-Lang pl` | `--lang en`, `--lang pl` | one language only (default: every one found) |
| `-NoInstall` | `--no-app` | build, no shortcuts, no application |
| `-Restore` | `--remove` | remove the shortcuts, or the application; saves stay |
| `-Force` | `--force` | redo every stage |
| `-BuildType` | | `RelWithDebInfo` (default), `Release`, `Debug` |
| | `--out DIR` | where the work goes: `tlj-recomp`, or `~/Library/Caches` when this folder is on a network drive |
| | `--apps DIR` | where the application goes |

On a Mac a double click on `build.command` works too, but not when this folder came as
a ZIP from a browser: macOS refuses scripts that did.

## Play

On Windows use the shortcut, or double-click `tlj-recomp\build\tlj.exe`. On a Mac open
"The Longest Journey" in Applications.

| Key | Does |
|---|---|
| **F10**, on a Mac **Cmd+,** (comma) | settings: English or Polski, scaling, color, fullscreen, mute |
| **F11** or **Alt+Enter** | fullscreen and back |
| **F12** | scaling: sharp, smooth, crt, nearest, integer |
| **F9** | color: natural or vivid |
| **F1**, **F2**, **F3** | the game's own: diary, save, load |
| **Esc** | skips a movie or a line |

On a Mac's keyboard the F keys may need **fn** held down, and Alt+Enter is
Option+Return. F10 works there too, unless macOS keeps it for itself. In a window the
same settings are in the menu bar, under **Game**.

Changing the language starts the game again, so save first. **Each language has
its own saves**: the game cannot load a save made in the other one.

| | Saves | Settings of the keys above |
|---|---|---|
| Windows | `tlj-recomp\game\Save`, `tlj-recomp\game-pl\Save` | `tlj_recomp.ini` beside the program |
| Mac | `~/Library/Application Support/The Longest Journey/en/Save`, `.../pl/Save` | `tlj_recomp.ini` in the same `The Longest Journey` folder |

The first time, the Mac's application starts with the saves in your game's folder. A
save made on Windows loads on the Mac; the other way round is not tried.

## If something goes wrong

- **The build stops**: the message names the stage and its log.
- **The game stops**: `tlj-recomp\build\tlj.log` says why; on a Mac,
  `~/Library/Application Support/The Longest Journey/tlj.log`. It covers the last
  run started from the shortcut or by double-click.
- **To see it live**: `.\tlj-recomp\build\tlj.exe --run` in a terminal, on a Mac
  `tlj-recomp/build-mac/tlj --run`. Without `--run` it is a dry run there, which only
  checks the build. `--help` lists the options for testing.

## Layout

```
build.ps1, build.cmd   Windows: check, build, shortcut, restore
build.command          Mac: check, build, application, remove
cd/                    your GOG installers (gitignored)
extract/               their unpacked copies (gitignored)
pcrecomp/              recompiler toolkit and runtime
tlj-recomp/            this game: tools/, run_lift.py, src/runtime/host.c (Windows),
                       src/posix/ (Mac)
docs/plan.md           findings and status
docs/mac-port.md       the Mac version: how, findings, what is left
```

By hand, from `tlj-recomp\`, with `game` a junction to the game's folder
(`game-pl` and `$env:TLJ_LANG = 'pl'` for Polish):

```powershell
py -3 tools\rebase.py; py -3 tools\catalog.py; py -3 run_lift.py; .\build.cmd
```

The Mac's commands are at the end of `docs/mac-port.md`.

## License

MIT (`LICENSE`). pcrecomp has its own `LICENSE` and `NOTICE`. Not made or
endorsed by Funcom or GOG.
