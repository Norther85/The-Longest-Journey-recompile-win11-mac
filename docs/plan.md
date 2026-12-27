# Plan and status

Goal: The Longest Journey (GOG, build 142) as native code, on Windows 11 the way
Dungeon Siege was done (pcrecomp, copied from that project on 2026-12-26), then
on macOS arm64.

## The game

`cd/setup_the_longest_journey_142_lang_update_(24607).exe` and its `-1.bin`,
unpacked with innoextract to `extract/gog/` (never run). GOG game id 1207658794.

| module | size | linked (UTC) | linked base | our base |
|---|---|---|---|---|
| `game.exe` | 434,176 | 2000-02-10 | 0x00400000 | 0x00400000 |
| `DX_Module.dll` (graphics, video) | 684,032 | 2000-02-10 | 0x10000000 | 0x10000000 |
| `w_module.dll` (game world) | 507,904 | 2000-02-10 | 0x10000000 | 0x10400000 |
| `s_module.dll` (sound) | 155,648 | 2000-01-26 | 0x10000000 | 0x10500000 |
| `l_module.dll` (loading) | 57,344 | 2000-02-10 | 0x10000000 | 0x10600000 |

All are Win32 PE (i386), linker 6.0, with relocations and no TLS directory.
Section entropy is 4.2 to 5.7 in the code: not packed.

- Graphics: DirectDraw (`DirectDrawCreate`), with Direct3D reached through COM
  (`D3DRenderLib_t`; `IDirect3D2`, so DirectX 5). The game also has software
  rendering. GOG ships no `ddraw.dll` wrapper, unlike Dungeon Siege.
- Video: Bink and Smacker. Sound: DirectSound, mixed on the game's own thread.
- MFC42, MSVCRT, MSVCP60 and MSVCIRT are DLLs, shipped with the game.
- `preferences.ini` already has `bool_SkipCD=1`, `bool_StartFullscreen=1`.
- Registry: `Software\Paper Sun\Roots\`. `TLJRegFix.exe` repairs it.
- `station_fix/TLJ_PoliceStationFix.exe` ships with the game; not looked at yet.

## Already playable elsewhere

ScummVM's `stark` engine supports this game (rated "Good") and has macOS builds.
`x.xarc` (a0559457126caadab0cadac02d35f26f) and `chapters.ini`
(5b5a1f1dd2297d9ce0d3d12216d5d2c5) here match its "GOG.com" entry. Not tried on
the Mac yet. It is also the reference to compare this port with.

## Pipeline

| stage | result (2026-12-26) |
|---|---|
| rebase | 5 modules, no overlaps |
| catalog | 15,165 functions |
| scored against Ghidra 12.2 | all 9,429 of Ghidra's functions are in it |
| lift | 15,165 functions in 42 files, **0 lift errors**, 0 unimplemented; 24 functions with no terminator |
| build | `tlj-recomp\build\tlj.exe`, 45 MB, MSVC x86, generated C at /Od |
| dry run | all 1,424 imports connected |
| engine DLLs started (`--attach`) | all four `DllMain` return success |
| run (`--run`) | launcher, logo movie, main menu, new game, first prologue scene; by script only, on a hidden desktop |

### Is anything missing?

Checked on 2026-12-26 with `tools/score_ghidra.py`. The catalog covers only 52
to 71% of the code range, so the rest was looked at:

- Most of it is `int3` padding.
- Ghidra had 56 functions we did not (28 in `DX_Module.dll`, 14 in
  `w_module.dll`, 14 in `s_module.dll`). They are now seeds in
  `tools/seeds/`, and brought 36 more entries with them. **Nothing refers to
  them**: the modules have relocations, which list every absolute address, and
  no call, jump, jump table, vtable or data pointer reached from lifted code
  leads there. It is dead code the linker kept. That includes 0x10038BC0, first
  noted here as a function we would miss at run time: it is real, but unused.
- What neither tool has (about 350 places, 25 KB) is unreferenced too, or jump
  tables and exception stubs of that dead code. Not added.
- One entry went away, 0x1003744F in `DX_Module.dll`: a label inside
  0x10037360, not a function. Its code is still lifted there.
- The `unmet` references the script still prints are byte tables of switch
  statements (data), and five `__except` blocks (0x00429D02, 0x1004687C,
  0x1044EA80, 0x1051464C, 0x10605586), which pcrecomp enters as resume points,
  not as functions.

This is static evidence. The first runs still have to be watched for
`ICALL: unresolved VA`.

To repeat it: run Ghidra's `analyzeHeadless` on each file in `work/rebased/`
with `tools/ghidra/DumpFunctions.java`, writing `work/ghidra/<module>.tsv`, then

```powershell
py -3 tools\score_ghidra.py --list
```

## The host (2026-12-26)

`src/runtime/host.c`: Dungeon Siege's host without its game-specific parts (tank
pager, d3dhook), on pcrecomp's `modules32.c` for the five modules.

- `build\tlj.exe` is a dry run: map, bind, then look at every import slot again
  (`check_imports`), not only at the binder's count. 383 imports go to lifted
  functions of another engine module, 3 to engine variables
  (`s_bRenderShadows`, `s_bWantToRenderShadows`, `s_cUII`), 1,022 to native
  DLLs, 16 to shims. The 386 engine links are the number computed from the
  files beforehand.
- Checked by script: 12 dry runs of 12 pass; a copy with one import renamed and
  one with a module missing both fail, as they should.
- `--attach` also runs the DLLs' `DllMain`, the first lifted code of this game to
  run. `game.exe` is not entered and there is no window.
- Each module's address range is reserved before Windows loads anything
  (`native32_hold_range`, one per DLL, starting at its base): `binkw32.dll` and
  `smackw32.dll` are linked at 0x10000000 too and could land on `DX_Module.dll`.
- MFC42, MSVCP60, MSVCIRT, Bink and Smacker load from the game folder; MSVCRT,
  DirectDraw and DirectSound are Windows' own.

## First boot (2026-12-26)

All by script on a hidden desktop (`--headless`), judged from saved frames. Nobody
has played it or listened to it yet.

- Registry: seven values under `HKCU\Software\Paper Sun\Roots` (Root, Sound, Fmv,
  Levels, Program: the game folder; Global, Static: those subfolders), as in GOG's
  `goggame-*.script`. The host writes them to `build\tlj.reg` and serves them from
  there; the real registry is not used.
- GOG also sets `bool_UseHardware=0` in `preferences.ini` (software rendering) and
  installs a compatibility database: `DXPrimaryEmulation -DisableMaxWindowedMode`
  and `IgnoreAltTab`. The first was done by hand in our unpacked copy (original in
  `work\preferences.ini.orig`); the second is not needed in a window.
- Crash in MFC42 `CWinApp::SetCurrentHandles` (0x6C23B1A2, write to 0): it asks
  Windows for the file name of 0x00400000, which Windows' loader does not know.
  The host points MFC42's own import slots for `GetModuleFileNameA` and
  `GetModuleHandleA` at itself (`patch_mfc`).
- 6 frames a second in the logo movie: the runtime logged a line for every nested
  callback, and MFC makes hundreds a second. Found with `--profile`; see the
  toolkit fixes. After it, up to 64 a second behind the "quit?" box and 15 to 19 in
  the menu and the prologue. Whether that is the game's own rate is not known.
- While it was slow, the game measured the computer and switched itself to low
  resolution videos (`bool_HighResVideo=0`). Restore `preferences.ini` after a slow
  or tracing run.
- The menu is a child window (`MainMenuWnd`): test clicks must go to the child
  under the point, not to the frame.

## The window (2026-12-26)

- The game makes a 640x480 frame, child windows of the same size over it
  (`MainMenuWnd`, `FMVWnd`) and dialogs at screen coordinates, so its window cannot
  be scaled in place. Its thread runs on a private desktop (`CreateDesktop`,
  `SetThreadDesktop`), where its windows are at 0,0 and nobody sees them.
  pcrecomp's `runtime/present` shows the picture in a window of ours on the main
  thread: F11 fullscreen, F12 scaling (sharp, smooth, CRT, nearest, integer), F9
  natural or vivid, F10 settings, kept in `tlj_recomp.ini`.
- Keys and mouse are posted to the game's window under the point, from a thread on
  that desktop. Double clicks and Shift are made by the host.
- The launcher's Play! is pressed for the player (dialog with controls 1003 and
  1004; the name field 1001 is inside combo box 1003). Player profiles and the
  launcher's settings therefore have no screen now.
- Message boxes, the game's and MFC's, are shown on the user's desktop.
- `ClipCursor` and `SetCursorPos` do nothing.
- Sound: DirectSound mutes buffers whose window is not in front, and the game's
  never is. All but the primary are made with `DSBCAPS_GLOBALFOCUS`. `--sound` logs
  the level Windows plays. The sound also goes on when the window is in the back.
- Noise at full volume instead of the menu's and the game's sound (reported by the
  user, about one start in four): a bug of the game's own. `s_module`'s mixer keeps
  its place in its buffer at +0x24 of the object at [0x105211F4]. One way of
  starting the sound sets it to 0 (0x10513669); the one used here (0x10513770) and
  the constructor (0x105134B0) do not, so it is what `operator new` left there.
  Unless that is a multiple of 4, every 16-bit stereo sample is written across two.
  The host sets it to 0 when the game creates that buffer (`ds_CreateSoundBuffer`).
  Before: writes off a sample in 8 of 32 starts, levels up to 2.0. After: in 0 of
  26, though 9 had such a leftover; levels up to 0.77. Checked by script, then by the user by ear.
  Not the cause: thread switches inside a loop (a build that switches every 64
  loops was clean), and DirectSound's cursors (always on a whole sample).
- The game plays its low resolution movies, with 22,050 Hz sound, when the computer
  is busy. That is its own choice, not a fault. Esc in the first ten frames of the logo
  has the same effect, by its own arithmetic (0x100232AF); only the Mac host prevents it.
- `--headless` runs are muted for the user. Windows remembers a program's mute, so
  every start sets it, on or off.
- `--classic` is the game's own windows and DirectDraw. Not tried.
- The scene and the logo movie run at a steady 20 frames a second.
- Frame drops (reported by the user; their session: 9-10 for long stretches, down
  to 5). Three causes, all ours; the last one is the main one. Every native call looked its name up by walking
  over a thousand entries (`native32_name`, 24% of a busy thread, all of it under
  the machine lock): now a hash. And the lifted C was built at /Od: now /O2
  (`PCRECOMP_GEN_OPT`, on by default here; the whole build takes 20 s).
  First scene, seconds 20-36: before, 9 to 20; with the hash, 17 to 21. Held to one
  processor core: before 14.0 on average, with /O2 as well 17 to 18.7, lowest 9-10.
  Tried and dropped: a per-thread cache in `dispatch_find` (18.0 without, 17.9 with).
  Those two were not enough: the user's next session still fell to 5-9 on the
  cliff, whenever April walked. Two loader threads (`w_module` 0x104131CB,
  `l_module` 0x10603FBB; both set themselves to priority -1) poll with
  `WaitForSingleObject(h, 0)` in a loop that never rests, and took turns of the
  one machine lock from the drawing thread. The host's `WaitForSingleObject` now
  waits up to 1 ms there for a low-priority thread, except while a location loads
  (`still_loading` said yes in the last 100 ms). The same walk in both builds at
  once: pictures over 80 ms late in 34 and 57 samples before, 0 and 0 after;
  frames per second 6-9 while walking before, 17-20 after. Sound recorded: clean,
  no long waits when loading. Checked by script; not yet by the user.
  The per-second counts of builds before this are of "seconds" about 1.2 s long:
  the counting thread was starved too. The scenes' real rate is 16 to 21 (later 66, below).
  Still costly: each callback from Windows or MFC42 is an exception.
- First save crashed (the user, by hand: "an unnamed file was not found", then a
  fault in sub_004133C0). Before writing a slot the game deletes its old picture
  with `CFile::Remove` (0x00413534), which throws when there is none, and catches
  that (0x0041353B). The throw comes from native MFC42, so Windows looked for a
  handler among the host's frames only and went past the lifted function to MFC's
  own `AfxCallWndProc`. Fixed in the toolkit (below). Checked by script: save in an
  empty slot, load it after a fresh start, save over it. F2 saves, F3 loads, F1 is
  the diary. The user then saved
  by hand in an empty slot (play6.log: the throw was caught, no fault). Loading by
  hand, and loading during a game, are not confirmed; only the prologue is tested.
- Known, not fixed: when another program changes the screen's resolution (the GOG
  version starting fullscreen), the game's surfaces are lost and cannot be
  restored ("created in a different mode", primarysurface.cpp 614): the picture
  stays frozen while the game goes on.
- `--slow` with `--profile` samples only while a picture is over 80 ms late.
  `--headless` runs answer message boxes themselves instead of showing them.
- To reach the first playable scene in a test: Esc four times at 20, 24, 28 and
  32 s, and twice every 2 s from 57 to 65 s (`work/walk.sh`).

Loading: 10.0 s without a new picture before the prologue, now under 0.5 s (three
runs of three). `game.exe` asks "still loading?" in a bare loop (0x0041C6A0, vtable
slot 0x3C, thunk 0x10403297), and took the machine lock from the loader threads.
The host answers that thunk (`still_loading`) and waits 1 ms after each "yes".
Waits over 0.5 s are logged as `[present] no new picture`.

Corrected later, on the Mac: the thunk is S_Module's `VoiceWrapper_t::IsPlaying`.
The loop waits for a voice it has just stopped; a scene also asks it about every
sound, twice a picture, and pays that millisecond each time. Changed here too, see
the next section.

### 19 pictures a second, now 66 (2026-12-27)

The scenes ran at 16 to 21 pictures a second here and at 60 on the Mac. The game was
never slow. It draws a picture every half step of its clock, from `OnIdle`
(0x0040D3A0), and `native32_dd_flush` showed it only when a Windows message came
(`on_message`) or when the last one shown was 50 ms old. With the mouse still no
message comes, so most pictures were drawn and never shown.

- `idle` in host.c stands in for the thunk 0x00401A82: it shows each picture when it
  is complete, and rests 1 ms after a look that drew nothing. MFC42 called it 30,000
  times a second, and each call from native code is a fault caught and answered.
- `still_playing` replaces `still_loading`: only the same voice asked about again at
  once waits. The old one kept the loaders from ever resting in a scene.
- `shim_Sleep`: the loaders hurry while the game sleeps, waiting for them.

Measured by script in the first scene, English: 19 pictures a second before, 66 after;
the processor 267% of a core before, 18% after; a saved game loads in under 2 s, 10
before. April's walk is the same at every moment compared (1, 2 and 4 s after the
click). Tried and wrong: that locks calling back into the game cost the time. A count
of the callbacks showed the idle loop instead.

The user then played the Polish version by hand for about three minutes: smooth.

Tests use `work\game-test` (`tools/test_game.py`): the data linked, its own settings,
no saves, so the player's are never touched.

Test options: `--headless`, `--shot S FILE` (the game's frame and the window),
`--click S X Y`, `--key S SCANCODE`, `--close S`, `--profile S N`, `--sound`,
`--watchdog S`, `--f11 S`, `--wander S SECONDS` (moves the mouse), `--record PREFIX`
(what the game writes to each sound buffer, raw 16-bit stereo).

## Polish version (GOG 1.42, built 2026-12-26)

- `game.exe`, `MFC42.DLL` and `binkw32.dll` are the same files. The four engine DLLs
  were built on 2000-11-24 (English: January and February 2000), so it has its own
  lift and its own program, `build\tlj-pl.exe`: 15,168 functions, 0 lift errors, and
  none of Ghidra's functions missing. The installer unpacks to `extract\gog-pl`,
  linked as `game-pl`.
- The tools take `TLJ_LANG=pl` (`tools/rebase.py`): `work/pl/`, `src/recomp/gen-pl/`,
  `tools/seeds/pl/`. `tools/port_seeds.py` found the 56 hand-added functions again by
  their code. CMake builds `tlj-pl` when its lift is there.
- The host's addresses: `still_loading` 0x10403297 and the mixer 0x105211F4 are the
  same. The mixer's position is at +0x34, not +0x24: a DSBUFFERDESC 16 bytes longer.
  The bug is the same (set at 0x10513659, not at 0x10513760).
- F10, English or Polski: the game exits with code 88 and the first process
  (`launcher` in host.c) starts the other program. It cannot start it itself, being
  in its parent's job. The choice is `[game] language` in `tlj_recomp.ini`; `--lang`
  is for one run. The first try always came back in English under `--headless`,
  which starts the program the command line names.
- The user switched from English to Polish in the window and saved in Polish by hand
  (play7.log, 107 s in Polish, no fault). Voices and loading by hand: not confirmed.
- **Saves do not cross over.** An English save loaded in Polish gives the game's own
  "Type for fixdata and tree does not match". Each folder keeps its own `Save`.
- The game writes `bool_UseHardware=0`, `bool_IsDoubleBuffer=0` and
  `bool_AllowUseWBuffer=0` in GOG's installed copy; set by hand in `game-pl`.
- Tests: `--test` uses `work\game-test` or `work\game-test-pl` (`tools/test_game.py`),
  `--switch S` changes language and later events count from the new start. Run switch
  tests from a copy of the two programs: they write the ini beside them. The hero's
  first speech is longer in Polish: F2 does nothing at 73 s, and works at 90 s.

## build.ps1 (2026-12-26)

From the Dungeon Siege project, with two differences. It handles two languages
(`$Langs`), told apart by the hash of `DX_Module.dll`, and it does not replace the
game's exe: two languages are two folders, and GOG installs one at a time. So
"install" is a shortcut to `build\tlj.exe`, and `-Restore` removes it. After
unpacking an installer it makes the three changes to `preferences.ini` that GOG's
own setup makes.

Started from Explorer, `tlj.exe` has a console of its own: it closes it, plays
without `--run`, writes `build\tlj.log`, and shows a message box when the game
ends with an error (`launcher`, `own_console` in host.c).

## The Mac (2026-12-26)

Built, and as far as the Windows build in what was tested: `docs/mac-port.md` has the
results, what was found on the way and what is left. In short:

- MFC42 is lifted as a sixth module (14,695 of the 29,860 functions). `run_lift.py`
  also lifts blocks that lie more than 0x40000 from their function, which MFC42 has.
  For the five game modules its output did not change. It works on the modules side
  by side now; not run on Windows since.
- `build.command` is the Mac's `build.ps1`. From one language's installer to the
  application: 2.5 minutes, on a network drive. Nothing changed: 4 seconds. Checked by
  script: both languages and Polish alone, from a folder and from an installer; an
  application kept up to date and removed; refusals (the game is running, another
  program has the name, no such game). `--install-missing` was not run.
- Its programs were compared with this build's pictures, sound and logs, on the same
  settings.

## Next

1. Play it by hand, on both systems: voices, a dialogue, save and load, a longer
   session, and everything after the prologue.
2. Load a save made on the Mac in the Windows build.

## Local toolkit fixes

`pcrecomp/` is Dungeon Siege's copy with the changes below. All of them should go to
the other projects and upstream.

For Windows:

- `runtime/native32/native32.c`, `cb_run`: the `[cb]` line is printed for a nested
  callback only with `native32_trace_callbacks`; a suspicious purge still always is.
- the same file, `native32_name` and `add_name`: a hash instead of a walk.
- the same file, `native_bridge`, and `eh32.c`: a C++ exception thrown inside native
  code reaches the guest's own catch, after the native callee's handlers declined it
  (`native_throw_filter`, `eh32_guest_catches`, `eh32_native_throw`). When native code
  further out catches a throw that left a callback, the caller's registers are put
  back.
- the same file, `native32_veh`: `PCRECOMP_FAULTTRACE` is read once, not at every
  callback.

For the Mac, in the tools (all needed by MFC42; the game's modules come out the same):

- `tools/lift/eh32.py`: a frame made by `_EH_prolog`, imported or linked in; a catch
  block followed through its jumps to where it returns. Its self-test has both.
- `tools/disasm/disasm32.py`, `eh_entries`: handler stubs that end in a short jump.
- `runtime/recomp32/recomp_types.h`: `RECOMP_TAIL_CALL` stays a call in a function with
  a landing pad (`_eh_pad`).

For the Mac, in `runtime/win32hle/`:

- `d3d.c`: `IDirect3D2` and `IDirect3DDevice2`; a software device beside the HAL, which
  refuses surfaces in system memory; `TransformVertices`. New: `d3d_selftest.c`.
- `ddraw.c`: the z-buffer's depth from DirectX 5's own field; system memory is noted.
- `user32.c`: which window is active and which has the keyboard; accelerator tables;
  double clicks; input is also read while only a WM_PAINT or a timer waits; a window
  that comes up under a resting mouse is told; one with the game's own procedure is
  painted again until that says it has painted. New: `focus_selftest.c`.
- `gdidc.c`, `module.c`: `DrawTextA`, by GDI's measures; fonts by the names Windows
  gives them; text in the code pages 1252 and 1250.
- `kernel32_ext.c`: the `.ini` functions, as Windows does them. New:
  `kernel32_ext_selftest.c`.
- `kernel32_crt.c`: 16 MB stacks for threads (macOS gives 512 KB); priorities
  remembered; `SuspendThread`; code page 1250.
- `advapi32.c`: version resources, from the file itself (the menu shows the build).
- `bink.c`: the struct of version 0.8, movies stored at half height, `BinkGetSummary`.
- `host_lite.c`: a host can put its own function in the place of a lifted one that is
  called through a pointer (`recomp_lookup_manual`); an exception can leave a callback
  (`hle_mach_unwind`).
- `screen.c`: the vivid color of `runtime/present`; F11 goes by the window itself, which
  a Mac's green button can also put in full screen.
- `dsound.c`: `HLE_DSRECORD`, for comparing with `--record`.
