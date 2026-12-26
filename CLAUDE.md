# The Longest Journey: static recompilation

Goal: run The Longest Journey (Funcom, 1999) as native code recompiled from the
user's own GOG copy. Windows 11 first, then macOS on Apple Silicon, which is the
point of the project: it is for a Mac player whose favourite game this is.

**Read `docs/plan.md` first**: findings, current state and next step live there.

## This game

- Five lifted modules: `game.exe`, `DX_Module.dll`, `w_module.dll`,
  `s_module.dll`, `l_module.dll`; on the Mac a sixth, `mfc42.dll`. The four DLLs
  share one linked base, so `tlj-recomp/tools/rebase.py` moves three. Its
  `MODULES` table is the only place for bases, and `g_modules` in
  `src/runtime/host.c` and `g_mod` in `src/posix/modules.c` have to match it.
- The engine DLLs export C++ classes with MFC types (`CString`, `CRect`) in the
  signatures. On Windows, MFC42 and MSVCRT load natively. The Mac has neither:
  MFC42 is lifted, MSVCRT is written by hand (`src/posix/crt.c`).
- Two hosts: `src/runtime/` calls real Windows, `src/posix/` answers for it on the
  Mac, over the toolkit's `win32hle`. `docs/mac-port.md` has the Mac's findings.
- Registry key: `Software\Paper Sun\Roots\`.
- ScummVM's `stark` engine already plays this game, on Mac too. It is GPL and
  this project is MIT: use it to understand formats and to compare behaviour,
  never copy its code here.

## Pipeline

From `tlj-recomp\` (`game` is a junction to `extract\gog`):

```powershell
py -3 tools\rebase.py; py -3 tools\catalog.py; py -3 run_lift.py
```

`catalog.py` skips finished modules; `--force` redoes them. Then `build.cmd`
(run it from PowerShell: the space in the folder's name breaks `cmd /c` from Git
Bash) and `build\tlj.exe` (Polish: `tlj-pl.exe`, from `TLJ_LANG=pl` for the tools), a dry run that must end in `dry run OK`. `--attach`
also starts the engine DLLs, `--run` enters the game.

On the Mac `zsh build.command` does all of it and makes the application; the
single steps are at the end of `docs/mac-port.md`. What it generates has folders of
its own (`work-mac`, `gen-mac`, `build-mac`), in `~/Library/Caches` when the project
is on a network drive.

# Rules for every recompilation project

This part is not about this game. Copy it to the next project as it is.

## Game files

- Never commit or publish game files or anything generated from them: exe, dll,
  data, videos, installers, rebased images, catalogs, lifted C, saves. No links
  to where to get them either.
- Keep the installer in `cd\` untouched. Unpack it with innoextract into
  `extract\`; do not run it.
- Before a push, read `git ls-files` and check that nothing above is in it.

## Working

- Commit, push, open issues or reply to people only when the user asks.
- Say when a test window will open and for how long.
- Measure before guessing: logs, `--profile`, screenshots, a tracing build.
- Mark something as working only with evidence, and say who checked it: a
  script, or the user playing by hand.
- Write findings in `docs/plan.md` as you go, with addresses, including what
  failed and why.
- Explain in code comments why a host shim or patch exists.
- `pcrecomp/` is a copy of the shared toolkit. Start a new project from the
  newest copy (compare them, do not assume). List every local fix in
  `docs/plan.md`, so it can go to the other projects and upstream
  (https://github.com/sp00nznet/pcrecomp).

## Steps for a new game

1. Check what already exists: source ports, ScummVM, other recompilations.
2. Unpack, hash and analyse the exe and its DLLs: 32-bit PE, packed or not,
   linker, bases, relocations, imports, copy protection.
3. Rebase, catalog, lift. Aim for 0 lift errors, then compare the function
   catalog with Ghidra's (REA): lift errors do not show functions never found.
4. Host: bind every import, dry run, then first boot.
5. Menu, gameplay, sound, video, saves; then windowed mode and scaling.
6. `build.ps1` with check, build, install and restore.
7. Mac port.

## Public repository

People read these repositories and https://recomp.fyi lists them, so what they
say has to be true today.

- `README.md` says what works, what does not, which release is needed, how to
  build, and that no game files are included. Credit pcrecomp.
- `.recomp.json` in the root describes the project
  (spec: https://recomp.fyi/spec). Update it in the same commit that changes the
  status, and keep it in step with the README.
- `status`: `exploring` (feasibility), `in-progress` (actively worked on),
  `playable` (start to finish, rough edges), `released` (public build),
  `complete`, `paused`. The user decides it; propose a change, do not make it
  alone. Reaching the menu or one mission is not `playable`.
- Leave out any field that is not known. Never invent one.
