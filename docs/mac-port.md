# The Mac version (Apple Silicon)

The recompiled game as a native arm64 program: no Wine, no Rosetta. It runs the
same lifted code as the Windows program, over a second host, `src/posix/`. The
player's own Mac builds it from the player's own game, with `build.command`.

Planned and built on 2026-12-26; the plan is this file's history in Git. Measured
on an M4 Mac mini, macOS 26.5.1. "Script" below means a test run judged from saved
pictures, sound and logs; "by hand" means the user.

## Where it stands

| | Result | Checked by |
|---|---|---|
| Recompiled to C | English 29,860 functions, Polish 29,863 (the game's five modules and MFC42), **0 lift errors** | script |
| Main menu, English | not one pixel differs from the Windows build's (640x480) | script |
| April on the cliff | 0.4% of the pixels differ: her shadow, see below | script |
| Played through | logo movie, menu, new game, the prologue up to the first scene; the scene next to it. **Nothing after the prologue** | script |
| Sound | menu music, movies, voices and effects as loud as on Windows with the same settings | script; heard by the user |
| Movies | Bink in both resolutions, Smacker | script |
| Saves | save, load after a fresh start, load a save made on Windows, in both languages | script |
| Mac saves on Windows | not tried | |
| Window | F9, F11, F12, the menu (Cmd+comma, F10, the menu bar), full screen, mouse | script; by hand |
| Yes/no boxes (load, overwrite, quit) | the pointer is in them, both buttons work, in both languages | script; by hand |
| Language switch | English to Polish and back, each with its own saves | script |
| Speed | 60 pictures a second in the first scene (Windows build: 16 to 21), 12% of one core, 125 MB | script |
| Loading a save | 1.0 s | script |

## How it is made

| On Windows | On the Mac |
|---|---|
| `native32` (calls real Windows, 32-bit) | `win32hle` in pcrecomp: Windows calls written in C on POSIX and SDL2. What this game needed of it and it lacked is listed in `plan.md`, "Local toolkit fixes" |
| 32-bit addresses | the game's 4 GB is one block of a 64-bit process, at `0x100000000000` (`RECOMP_MEM_BASE`) |
| MFC42, native | lifted from the player's own `mfc42.dll` as a sixth module, at its linked base 0x6C230000 (`tools/rebase.py`) |
| MSVCRT | `crt.c`: written by hand on the Mac's C library, with everything the game sees in its own memory, and Windows' text mode |
| MSVCP60, MSVCIRT | `cxxrt.c`: the few functions the modules use |
| C++ exceptions | `eh.c`, a port of `eh32.c`: the guest's own tables say who catches |
| The rest of USER32, GDI32, KERNEL32 that MFC calls | `winmore.c` |
| Bink | `win32hle/bink.c` (FFmpeg), with the layout of version 0.8 |
| Smacker | `smack.c` (FFmpeg) |
| `host.c`, `modules32.c` | `host.c`, `modules.c` |
| a private desktop and a window over it | the toolkit's own `screen.c`; the game's windows exist only in its memory |
| the entries in the title bar's menu | `macmenu.m`: the same in the Mac's menu bar, under Game |

Everything generated for the Mac has a folder of its own (`work-mac/`,
`src/recomp/gen-mac/`, `gen-mac-pl/`, `build-mac/`), so one checkout can serve
both systems. `TLJ_OUT` puts all of it somewhere else: over a network drive the
build would take many times as long.

An import nobody answers is bound to a stub that stops the run and names it. There
are 50 of those (printing, metafiles, OLE menus in MFC); no test has reached one.

### The application

`tools/mac_app.py` makes "The Longest Journey.app": the programs, the rebased
images, the game's files, and the 34 libraries of Homebrew's they need, so that it
goes on working when Homebrew updates or removes them. It is signed ad hoc, which
is enough on the Mac it was built on. **It holds the whole game: it must not be
passed on.**

It never writes into itself. What the game writes goes to `~/Library/Application
Support/The Longest Journey/en` or `/pl`, through the toolkit's overlay
(`hle_path.c`): a file is looked for there first, then in the application. The
first time, the saves in the player's game folder are copied there.

Files are cloned, not copied, when the game is on the same disk (APFS), and the 972
MB the two languages have in common are stored once. Both languages: 2.8 GB.

## Found on the way

In the order they came up. Addresses are ours (rebased).

- **Exceptions in MFC42.** Its functions install their handlers with an imported
  `_EH_prolog`, its handler stubs end in a short jump, and its blocks are sorted by
  use, across the whole image. The lifter knew none of the three. Its catch blocks
  0x6C24BF64, 0x6C24C188 and 0x6C281178 are seeds (`tools/seeds/mfc42.dll.*`).
- **Clang's `musttail`** may not leave a function whose frame a landing pad is in
  (`_eh_pad` in `recomp_types.h`).
- **Direct3D.** The game asks for `IDirect3D2` (DirectX 5; the GUID at 0x10064C20),
  which the toolkit did not have. It tries the HAL device (0x10014597), then the
  software ones, MMX and RGB (0x10042550). GOG sets `bool_UseHardware=0`, so its
  surfaces are in system memory, a HAL device has to refuse those, and the game goes
  on to a software one.
- **Characters drawn in stripes.** The game asks `TransformVertices` for the
  rectangle a character covers and clears the depth buffer there (0x100151C0,
  0x10015290, 0x10043360). The toolkit answered "ok" and wrote nothing, so nothing
  was ever cleared. Answers of this kind were the most common fault; the others
  were `DrawTextA`, `TranslateAcceleratorA` and `SetActiveWindow`.
- **No key did anything.** The game makes two hidden dialogs and gives the keyboard
  back with `SetActiveWindow`; an edit box nobody sees had it.
- **Texts in other places than on Windows.** `DrawTextA` lays a line out by GDI's
  own measures, which come from the font's VDMX table. With them, the menu is the
  same picture.
- **Low resolution movies for no reason.** The game judges the computer by
  `BinkGetSummary`, which was missing: it writes `bool_HighResVideo=0` when a tenth
  of the logo movie's frames were skipped (0x100232AF). 61 of the 123 Bink movies are
  the low resolution ones, stored at half their height. Later the same again, after Esc
  in the first 0.7 s: a tenth of fewer than ten frames is 0, and 0 were skipped. That is
  the game's own arithmetic; `h_BinkGetSummary` in `host.c` answers ten frames at least.
- **A saved game took 8 to 10 s to load, now 1.0 s.** The game waits for its loader
  threads in steps of 2 ms (`W_ArchiveLoader_t::GetRootPtr` 0x10413D40, `Sleep` at
  0x1041451E and 0x10603A42). The host lets those threads rest a millisecond at each
  look, or they take the machine from the thread that draws (`plan.md`, frame
  drops). While the game waits, they no longer rest.
- **40 pictures a second instead of 60.** Thunk 0x10403297 is not "still loading?",
  as noted for Windows, but S_Module's `VoiceWrapper_t::IsPlaying`. game.exe asks
  it in a bare loop only after it has stopped a voice (0x0041C6A0); a scene asks it
  about each of its sounds twice a picture (0x10444BC0, 0x1043B320). The
  millisecond after every "yes" cost a third of the pictures. Now only the same
  voice asked about again at once waits.
- **A whole core busy with nothing.** `OnIdle` (0x0040D3A0) and `BinkWait` (350,000
  questions a second) are asked again and again until it is time for the next
  picture. Each now rests half a millisecond when there was nothing to do: 12% of a
  core instead of 80%.
- **Speed does not change the game.** April needs the same time for the same way at
  9, 41 and 58 pictures a second.
- **No pointer in the yes/no boxes.** Found by the user. The box (0x0041D5F0) is an MFC
  dialog that draws itself and the pointer at every WM_PAINT (0x0041E2B0) and never says
  that it has painted, so Windows sends the next one at once: that is what moves the
  pointer. The toolkit took any dialog for painted after the first (`painted` in
  `user32.c`). Three things in `host.c` belong to it: a rest of 8 ms after each paint,
  or a core is busy; the pointer is put into the box when it opens, which `ClipCursor`
  does on Windows; and the Mac's own arrow shows beyond the box's right and lower edge,
  where nothing is left of the game's.
- **F10 does something else.** Found by the user. macOS can keep that key for itself
  ("Application windows", among the keyboard's shortcuts), and then no program sees it.
  Cmd and the comma, the Mac's keys for settings, open the same menu, and its entries
  are in the menu bar (`macmenu.m`), which macOS shows in a window but not in full
  screen. While macOS runs a menu or a question of its own, the game stands still but
  its sound threads must not (`mac_away`), or its last second plays again and again.

**For the Windows host**: a save takes 10 to 15 s to load there, and its scenes run
at 16 to 21 pictures a second. It has the same three places, so the changes for
loading, voices and idle work (`h_Sleep`, `still_playing` and `idle` in
`src/posix/host.c`) may help it as much. Not tried there.

## Different from the Windows build

- **April's shadow is half transparent; the Windows build shows it solid black.**
  The game draws it in half-transparent black (`7F000000`) with blending on.
  Windows' software renderer does not blend it, ours does. Kept: it is what the game
  asks for.
- Pages of the diary show the mouse pointer in the corner until the mouse moves.
- The game's launcher is passed over, as on Windows, and so are its settings.

Not a fault, though it looks like one: the bar under the picture is black after a
page of the diary was open. Windows does the same.

## Still to do

1. **Play it.** Everything after the prologue, by hand.
2. A display with two pixels to the point (Retina): the arithmetic is there, the
   Mac it was tested on has none.
3. Load a save made on the Mac in the Windows build.
4. macOS versions other than 26.5, and Macs other than the M4: not tried. The
   application asks for the version Homebrew's libraries were made for.
5. When the game was started in full screen, F11 leaves a window as large as the desktop,
   not one of 1280x960. SDL makes it so; `hle_screen_open` could set the size.

## Building and testing by hand

`build.command` does all of this; `--help` lists its options. By hand, from
`tlj-recomp/`, with `game` a link to the game's folder:

```sh
python3 tools/rebase.py && python3 tools/catalog.py && python3 run_lift.py
cmake -S src/posix -B build-mac -G Ninja && ninja -C build-mac
build-mac/tlj                                             # dry run
build-mac/tlj --run                                       # play
build-mac/tlj --run --headless --key 3 1 --shot 8 menu.bmp --close 9
```

`TLJ_LANG=pl` is for the Polish game (`game-pl`, `tlj-pl`). The test options are the
Windows program's, without `--profile`, `--sound` and `--record`. Folders given with
`--game` and `--rebased` are those of the language it is started in; after a change of
the language the other one's own folders count. A `--headless` run has no window and no
sound. To have its sound in a file, raw 16-bit stereo at 44,100
Hz: `SDL_AUDIODRIVER=disk SDL_AUDIO_DRIVER=disk SDL_AUDIO_DISK_OUTPUT_FILE=FILE`
(Homebrew's SDL2 is a layer over SDL3, which reads the last two names).

What a run says about itself is chosen with variables. The toolkit's: `HLE_D3DTRACE`
(2: every primitive), `HLE_DDTRACE`, `HLE_MSGTRACE`, `HLE_FILETRACE`, `HLE_REGTRACE`,
`HLE_PRESENTTRACE` (pictures a second), and `HLE_DSRECORD=PREFIX` (what the game writes
to each sound buffer, as `--record` on Windows). Ours: `TLJ_TRACE_EH` (every C++
throw and where it lands) and `TLJ_TRACE` (every call to Windows; enormous).

To reach the first scene in a test: `--key 3 1` (Esc, the logo movie), `--click 5 205
230` (new game), then Esc every 2 s from 12 s; April has control at about 65 s. F2
(save) does nothing before that, F3 (load) always works. With a save in the first
slot, `--key 5 61 --click 7 125 107` is there after 8 s.

The toolkit's self-tests (`pcrecomp/runtime/win32hle/*_selftest.c`) pass, all 17, with
the game's memory at a fixed place and at a floating one.
