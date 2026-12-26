# Mac port plan (Apple Silicon)

Goal: the recompiled game as a native arm64 app. No Wine, no Rosetta. It should
play as the Windows build does: picture, sound, movies, saves, both languages.

Written 2026-12-26 against commit `a64112b`. Nothing here is built yet. "Measured"
means tried on that day; everything else is a plan.

## What was measured

| Question | Answer |
|---|---|
| Does our generated C compile for a 64-bit machine? | Yes: 42 files of the English lift and its dispatch, 0 failures (gcc on x86-64, `RECOMP_MEM_BASE=0x100000000000`). Compiled only, not linked or run |
| Can MFC42 be recompiled like the game? | It lifts: 14,688 functions, 0 errors, 3 unimplemented instructions (`insb` twice, `daa`). So do `msvcp60.dll` (4,305) and `msvcirt.dll` (702). All three have relocations and do not overlap our modules. Not run |
| Which Windows calls do the game's modules make? | 34 kernel32, 47 user32, 15 gdi32, 11 advapi32, 5 winmm, 4 wsock32, 3 version, 2 ddraw, 1 dsound |
| How many does the toolkit's portable layer have? | All but 9: `DrawFocusRect`, `GetDoubleClickTime`, `SystemParametersInfoA`, `SetDIBits`, `RegFlushKey`, `auxGetDevCapsA`, `auxGetNumDevs`, `auxGetVolume`, `auxSetVolume`. By name only: having one does not mean it does what this game expects |
| And for MFC42 itself? | Not in the layer: 9 of 121 kernel32, 60 of 195 user32, 69 of 112 gdi32. Most is printing, metafiles, scroll bars and OLE menus, which a game should not reach |
| C runtime (MSVCRT) | Absent from the layer. 75 functions for the game, 133 with MFC42, 185 with the two C++ libraries too |
| Movies | 123 Bink (`.bbb`) and 440 Smacker (`.sss`) files. ffmpeg opens all 563; 14 were decoded (up to 20 s each) without an error |
| 3D | The game loads `D3DIM.DLL` even with `bool_UseHardware=0`, so it does need Direct3D. Which interface version it asks for: not measured |

## What replaces what

| On Windows | On the Mac |
|---|---|
| `native32` (calls real Windows, 32-bit) | `win32hle` in pcrecomp: Windows calls written in C on POSIX and SDL2. Its readme lists four titles that run on it |
| 32-bit addresses | the game's 4 GB at one fixed place (`RECOMP_MEM_BASE`), already in the lifter's header |
| MFC42, native | MFC42 lifted from the player's own game folder, as a sixth module |
| MSVCP60, MSVCIRT | 14 and 3 functions: written by hand. Lifting them would need 52 more C runtime functions |
| MSVCRT | written by hand on the Mac's C library, with everything the game sees in its own memory |
| C++ exceptions | `eh32.c`, which reads the game's own tables. `win32hle` has none: `RaiseException` ends the run |
| Bink | `win32hle/bink.c` (ffmpeg) |
| Smacker | new, 13 functions, modelled on `bink.c` |
| Direct3D | `win32hle/d3d.c`: offers only `IDirect3D3` and one "HAL" device. This game may ask for the older interfaces or the RGB device |
| DirectSound | `win32hle/dsound.c` |
| Window, F9 to F12 | `win32hle/screen.c`: has F11, F12 and a popup menu. F9 color and the language entry are to be added |
| `host.c` | a second, smaller host in `src/posix/` |

Fixes in `host.c` that are the game's, and must come along: the mixer's start
position (0x105211F4), `still_loading` (0x10403297), the resting loader threads
(`shim_WaitForSingleObject`), the registry paths, `ClipCursor`/`SetCursorPos`, and
the language switch by exit code 88.

## Order of work

Each step has one new risk and a check. Steps 1 to 4 need no Mac.

1. **MFC42 lifted, still on Windows.** Add it as a module of the present build.
   Everything around it is known to work, so a fault is MFC's lift.
   *Done when* menu, first scene, save and load pass as they do now.
2. **The same on Linux (WSL2, Ubuntu is on this PC), no window.** The toolkit's
   own selftests first. Then the new host, the C runtime, and `eh32` joined to
   `win32hle`.
   *Done when* the five modules' constructors run and the game reaches its first
   window.
3. **Picture.** DirectDraw, then Direct3D. First log on Windows which interfaces,
   device and formats the game asks for.
   *Done when* the menu and April on the cliff match the Windows screenshots.
4. **Sound, movies, input, saves, both languages**, on Linux.
   *Done when* `--test` runs do what they do on Windows, and a Windows save loads.
5. **The Mac.** Clang and arm64: threads (ARM orders memory differently from x86),
   floating point, Retina mouse coordinates.
   *Done when* it plays by hand on the Mac at the Windows build's speed or better.
6. **`build.command`**, the Mac's `build.ps1`: checks Xcode's tools and Homebrew
   packages, takes the GOG installers from `cd/`, recompiles, and makes
   "The Longest Journey.app". Built on the same Mac it runs on, it needs no
   Apple developer account.

## Risks, largest first

1. **MFC42 inside `win32hle`.** It makes the game's windows, hooks and message
   loop, so the layer must behave like Windows in places no game on it needed.
   If this fails: write the 334 MFC functions the game uses by hand, which is
   far more work. Step 1 and 2 find out early.
2. **C++ exceptions.** The save bug showed MFC throws in normal play. `eh32.c` was
   written with other hosts in mind (`EH32_STANDALONE`), but not tried on
   `win32hle` here.
3. **Direct3D**: older interfaces than the layer has.
4. **Threads**: the loaders depend on Windows' timing (see the frame drops in
   `plan.md`).

## Needed from the player's side

- Access to the Mac for steps 5 and 6, its model and macOS version, about 10 GB
  free (an estimate). The recompiled code comes from the game, so it cannot be
  built on a public build service.
- The GOG installers, copied to that Mac.
