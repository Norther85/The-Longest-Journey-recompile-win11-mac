#!/bin/zsh
# The Longest Journey - static recompilation, start to finish, on a Mac with
# Apple Silicon. build.ps1 is the same for Windows.
#
#   1. Checks what the build needs and says how to get anything missing
#      (--install-missing gets it with Homebrew and pip).
#   2. Finds your game, English, Polish or both: --game, else what an earlier
#      run used, else an unpacked copy in extract/, else the GOG installer in
#      cd/ (unpacked with innoextract, never run).
#   3. Recompiles game.exe, its four engine DLLs and MFC42.DLL to C and builds
#      the program, once per language: rebase -> catalog -> lift -> build. A
#      stage whose inputs have not changed is skipped (--force redoes all).
#   4. Checks the new programs: each maps its game and binds every import.
#   5. Makes the application "The Longest Journey", complete with the game's
#      data. Your game folder is only read.
#
# Nothing of the game is downloaded or uploaded: the C is made from your copy
# and stays on this machine.

emulate -R zsh
setopt no_unset pipe_fail null_glob

usage() {
  cat <<'EOF'
usage: ./build.command [options]            (or: zsh build.command [options])

  --check             the requirements, nothing else
  --install-missing   get what is missing: programs and libraries with Homebrew,
                      two Python modules with pip, into a folder of this build
  --game FOLDER       a folder with game.exe; its language is recognised
  --lang en|pl|en,pl  only these languages; otherwise every one that is found
  --no-app            build the programs, make no application
  --remove            remove the application (saved games stay)
  --force             redo every stage
  --out FOLDER        where the work goes: tlj-recomp, or a folder in
                      ~/Library/Caches when the project is on a network drive
  --apps FOLDER       where the application goes: /Applications, or
                      ~/Applications when that one is not yours to change
EOF
}

ROOT=${0:A:h}
PROJ=$ROOT/tlj-recomp
NAME='The Longest Journey'
IDENTIFIER='tlj-recomp.the-longest-journey'         # as in tools/mac_app.py
DATA="$HOME/Library/Application Support/$NAME"

# One entry per release: GOG build 142 (24607). The DLLs tell them apart, the
# game.exe is the same file. The folders are the ones tools/rebase.py uses.
GAME_SHA=7a431e0a1eee1247d04bc1547682af72e92147c59bb97658ab1120b19559a4b1
LANGS=(en pl)
typeset -A TITLE=(en English  pl Polish)
typeset -A LINK=(en game  pl game-pl)
typeset -A UNPACK=(en gog  pl gog-pl)
typeset -A WORK=(en work-mac  pl work-mac/pl)
typeset -A GEN=(en gen-mac  pl gen-mac-pl)
typeset -A PROGRAM=(en tlj  pl tlj-pl)
typeset -A DX_SHA=(en 2a627f8018beecf2fb64488d4adb57b5db4e2064fc504f07e67ec189210b8340
                   pl 5777f1f4b2bce0571979b9116954e9cee0c3e58f8418d313ca446d257f02c1b1)
MODULES=(game.exe DX_Module.dll w_module.dll s_module.dll l_module.dll mfc42.dll)

# ---------------------------------------------------------------- output ----
if [[ -t 1 ]]; then
  CYAN=$'\e[36m' GREEN=$'\e[32m' YELLOW=$'\e[33m' RED=$'\e[31m' GRAY=$'\e[90m' PLAIN=$'\e[0m'
else
  CYAN='' GREEN='' YELLOW='' RED='' GRAY='' PLAIN=''
fi
step() { print -r -- ""; print -r -- "$CYAN== $1$PLAIN" }
ok()   { print -r -- "  ${GREEN}[ ok ]$PLAIN $1" }
warn() { print -r -- "  ${YELLOW}[warn]$PLAIN $1" }
info() { print -r -- "         $GRAY$1$PLAIN" }
die()  { print -r -- ""; print -r -- "${RED}error: $1$PLAIN"; exit 1 }

# --------------------------------------------------------------- options ----
CHECK=0 INSTALL=0 NO_APP=0 REMOVE=0 FORCE=0 OUT='' APPS=''
typeset -a GIVEN ASKED
while (( $# )); do
  case $1 in
    --game|--lang|--out|--apps) [[ -n ${2:-} ]] || die "$1 needs a value" ;;
  esac
  case $1 in
    --check)            CHECK=1 ;;
    --install-missing)  INSTALL=1 ;;
    --game)             GIVEN+=("${2:A}"); shift ;;
    --lang)             ASKED=(${(s:,:)2}); shift ;;
    --no-app)           NO_APP=1 ;;
    --remove)           REMOVE=1 ;;
    --force)            FORCE=1 ;;
    --out)              OUT=${2:A}; shift ;;
    --apps)             APPS=${2:A}; shift ;;
    -h|--help)          usage; exit 0 ;;
    *)                  usage; die "no such option: $1" ;;
  esac
  shift
done
for l in $ASKED; do (( ${LANGS[(Ie)$l]} )) || die "--lang: en or pl, not $l"; done

# df -l knows local disks only. On a network drive the build's thousands of
# small reads and writes would take many times as long.
if [[ -z $OUT ]]; then
  if [[ -n $(df -l "$ROOT" 2>/dev/null) ]]; then OUT=$PROJ; else OUT="$HOME/Library/Caches/$NAME recomp"; fi
fi
if [[ $OUT == $PROJ ]]; then EXTRACT=$ROOT/extract; else EXTRACT=$OUT/extract; fi
if [[ -z $APPS ]]; then
  if [[ -e "$HOME/Applications/$NAME.app" || ! -w /Applications ]]; then APPS=$HOME/Applications; else APPS=/Applications; fi
fi
APP="$APPS/$NAME.app"
BUILD=$OUT/build-mac
LOGS=$OUT/work-mac/logs
# Started from the Finder there may be no profile that knows Homebrew.
for d in /opt/homebrew/bin /usr/local/bin; do [[ -d $d ]] && (( ! ${path[(Ie)$d]} )) && path+=($d); done

# ------------------------------------------------------ the game folders ----
sha() { shasum -a 256 -- "$1" 2>/dev/null | cut -c1-64 }

# Prints en or pl for a folder that holds a known release.
game_lang() {
  local folder=$1 l dx
  [[ -f $folder/game.exe && -f $folder/DX_Module.dll && -f $folder/x.xarc ]] || return 1
  [[ $(sha "$folder/game.exe") == $GAME_SHA ]] || return 1
  dx=$(sha "$folder/DX_Module.dll")
  for l in $LANGS; do [[ $dx == ${DX_SHA[$l]} ]] && { print $l; return 0 }; done
  return 1
}

# What each language is built from: FOLDER[en], or else INSTALLER[en].
typeset -A FOLDER INSTALLER
find_games() {
  local l d f
  for d in $GIVEN; do
    [[ -d $d ]] || die "$d does not exist"
    l=$(game_lang "$d") || die "$d is not the GOG release this project knows (build 142, English or Polish)"
    FOLDER[$l]=$d
  done
  for l in $LANGS; do
    (( $#ASKED && ! ${ASKED[(Ie)$l]} )) && { unset "FOLDER[$l]"; continue }
    [[ -n ${FOLDER[$l]:-} ]] && continue
    for d in "$OUT/${LINK[$l]}" "$PROJ/${LINK[$l]}" "$EXTRACT/${UNPACK[$l]}" "$ROOT/extract/${UNPACK[$l]}" \
             "$APP/Contents/Resources/$l/game"; do
      [[ $(game_lang "$d") == $l ]] && { FOLDER[$l]=${d:A}; break }
    done
    [[ -n ${FOLDER[$l]:-} ]] && continue
    for f in "$ROOT"/cd/setup_the_longest_journey_*.exe; do      # the Polish one says so in its name
      if [[ $l == pl ]]; then [[ $f == *polish* ]] || continue
      else [[ ${f:t} == *\((polish|french|german|russian|spanish|italian)\)* ]] && continue; fi
      INSTALLER[$l]=$f
      break
    done
  done
}

unpack() {
  local l=$1 installer=$2 folder=$EXTRACT/${UNPACK[$1]} log=$EXTRACT/innoextract-$1.log
  step "Unpacking ${installer:t}"
  mkdir -p "$folder" || die "cannot make $folder"
  innoextract -s --gog -d "$folder" "$installer" > "$log" 2>&1 || die "innoextract failed; see $log"
  [[ $(game_lang "$folder") == $l ]] || die "$folder is not the ${TITLE[$l]} GOG build 142 this project knows"
  # What GOG's own setup changes after unpacking: the game draws with its
  # software renderer, into one buffer. In bytes: the file is not UTF-8.
  LC_ALL=C perl -0pi -e 's/^bool_UseHardware=1/bool_UseHardware=0/m; s/^bool_IsDoubleBuffer=1/bool_IsDoubleBuffer=0/m;
    s/^(bool_ForceSingleBuffer=\d)(\r?\n)/$1$2bool_AllowUseWBuffer=0$2/m unless /bool_AllowUseWBuffer/' "$folder/preferences.ini" ||
    die "cannot change $folder/preferences.ini"
  FOLDER[$l]=$folder
  ok "unpacked to $folder"
}

# The program looks for the game beside its own folder (../game, ../game-pl).
link_game() {
  local link=$OUT/${LINK[$1]} folder=$2
  [[ ${link:A} == ${folder:A} ]] && return
  [[ -e $link && ! -L $link ]] && die "$link is a real folder, not a link; move it away first"
  ln -sfn "$folder" "$link" || die "cannot make the link $link"
}

# ---------------------------------------------------------- requirements ----
typeset -a MISSING TO_GET                            # what, and how to get it: brew:NAME, or pip
PYTHON=''
need() {
  print -r -- "  ${RED}[MISS]$PLAIN $1"
  info "fix: $2"
  MISSING+=("$1")
  [[ -n ${3:-} ]] && TO_GET+=("$3")
  return 0
}
has_apple_tools() { local d; d=$(xcode-select -p 2>/dev/null) && [[ -d $d ]] && xcrun --find clang >/dev/null 2>&1 }

# A Python 3.10 or later, best one that has the two modules: 0 found, 1 found
# without them, 2 none.
find_python() {
  local c first=''
  for c in ${TLJ_PYTHON:-} "$OUT/work-mac/venv/bin/python" python3 python3.{14,13,12,11,10}; do
    c=$(whence -p -- $c) || continue
    "$c" -c 'import sys; sys.exit(sys.version_info < (3, 10))' 2>/dev/null || continue
    [[ -n $first ]] || first=$c
    "$c" -c 'import pefile, capstone' 2>/dev/null && { PYTHON=$c; return 0 }
  done
  PYTHON=$first
  [[ -n $first ]] && return 1 || return 2
}

requirements() {
  local t l d want free unpacking=0
  step 'Requirements'
  MISSING=() TO_GET=()

  if [[ $(sysctl -in hw.optional.arm64) == 1 ]]; then ok "macOS $(sw_vers -productVersion), $(sysctl -n machdep.cpu.brand_string)"
  else need 'a Mac with Apple Silicon' 'none: the program was made for those, and never tried on an Intel Mac'; fi

  if has_apple_tools; then ok "Apple's command line tools (clang $(clang --version | sed -n '1s/.*version \([0-9.]*\).*/\1/p'))"
  else need "Apple's command line tools" 'xcode-select --install     (macOS opens a window; when it is done, start this again)'; fi

  if whence -p brew >/dev/null; then ok "$(brew --version | head -1)"
  else need 'Homebrew' 'the one line on https://brew.sh, in the Terminal; then start this again'; fi
  for t in cmake ninja pkg-config; do
    if whence -p $t >/dev/null; then ok $t
    else need $t "brew install ${t/pkg-config/pkgconf}" "brew:${t/pkg-config/pkgconf}"; fi
  done
  if whence -p pkg-config >/dev/null; then
    for t l in SDL2 sdl2 SDL2_ttf SDL2_ttf FFmpeg 'libavformat libavcodec libavutil libswresample'; do
      if pkg-config --exists ${=l}; then ok "$t $(pkg-config --modversion ${l%% *})"
      else d=${${(L)t}}; need $t "brew install $d" "brew:$d"; fi
    done
  fi

  if has_apple_tools; then                           # without them /usr/bin/python3 only opens a window
    find_python
    case $? in
      0) ok "Python $("$PYTHON" -c 'import platform; print(platform.python_version())') with pefile and capstone ($PYTHON)" ;;
      1) need 'the Python modules pefile and capstone' "./build.command --install-missing     (into a Python environment of this build's own)" pip ;;
      2) need 'Python 3.10 or later' 'brew install python' brew:python ;;
    esac
  fi

  # the game, in one language at least
  for l in $LANGS; do
    if [[ -n ${FOLDER[$l]:-} ]]; then ok "${TITLE[$l]} game, GOG build 142 (${FOLDER[$l]})"
    elif [[ -n ${INSTALLER[$l]:-} ]]; then unpacking=$((unpacking + 1)); ok "${TITLE[$l]} GOG installer (${INSTALLER[$l]:t}), will be unpacked"
    elif (( ${ASKED[(Ie)$l]} )); then need "the ${TITLE[$l]} game" "put its GOG installer in cd/ (both files), or give --game FOLDER"
    else info "${TITLE[$l]} game: not found, left out"; fi
  done
  (( $#FOLDER + $#INSTALLER || $#ASKED )) ||
    need 'the game: nothing in cd/ or extract/' 'put setup_the_longest_journey_*.exe and its -1.bin in cd/, or give --game FOLDER'
  if (( unpacking )); then
    if whence -p innoextract >/dev/null; then ok innoextract
    else need 'innoextract, to unpack the GOG installer' 'brew install innoextract' brew:innoextract; fi
  fi

  # the disk: 1 GB for the build, 2 GB for each installer to unpack
  want=$((1 + 2 * unpacking)) d=$OUT
  while [[ ! -d $d ]]; do d=${d:h}; done
  free=$(($(df -k "$d" | awk 'NR == 2 { print $4 }') / 1000000.0))
  if (( free >= want )); then ok "$(printf '%.1f' $free) GB free for the build in $OUT ($want GB needed)"
  else need "$want GB free on the disk of $OUT (there are $(printf '%.1f' $free))" 'free some space, or give --out FOLDER on another disk'; fi

  print
  if (( $#MISSING )); then print -r -- "  $RED$#MISSING missing.$PLAIN"; return 1; fi
  print -r -- "  ${GREEN}everything needed is here.$PLAIN"
}

install_missing() {
  local -a formulas=(${(u)${(M)TO_GET:#brew:*}#brew:})
  step 'Installing what is missing'
  if (( $#formulas )); then
    info "brew install $formulas"
    brew install $formulas || return 1
  fi
  if (( ${TO_GET[(Ie)pip]} )); then
    info "pip install pefile capstone, into $OUT/work-mac/venv"
    mkdir -p "$OUT/work-mac"
    "$PYTHON" -m venv "$OUT/work-mac/venv" && "$OUT/work-mac/venv/bin/python" -m pip install --disable-pip-version-check pefile capstone || return 1
  fi
}

# ------------------------------------------------------------ the stages ----
# A stage is skipped when a stamp file holds the same key as now: the hashes
# of its inputs. The keys chain (each stage's key includes the one before),
# so a new game or a new toolkit redoes everything after it.
tree_key() {
  local p
  for p in "$@"; do
    if [[ -d $p ]]; then find "$p" -type f \( -name '*.py' -o -name '*.json' \) ! -path '*/__pycache__/*' -print0
    else print -rN -- "$p"; fi
  done | sort -z | xargs -0 shasum -a 256 | cut -c1-64 | shasum -a 256 | cut -c1-64
}

stage() {                                            # NAME STAMP KEY OUTPUT... -- COMMAND...     KEY -: never skipped
  local name=$1 stamp=$2 key=$3 log="$LOGS/${1// /-}.log" from=$SECONDS o have=1
  local -a outputs
  shift 3
  while [[ $1 != -- ]]; do outputs+=("$1"); shift; done
  shift
  for o in $outputs; do [[ -e $o ]] || have=0; done
  if (( have && ! FORCE )) && [[ $key != - && -f $stamp && $(<"$stamp") == $key ]]; then ok "$name: up to date, skipped"; return; fi
  info "$name ... (log: $log)"
  rm -f "$stamp"
  if ! "$@" > "$log" 2>&1; then
    tail -25 "$log" | while IFS= read -r o; do info "$o"; done
    die "$name failed; the whole log is $log"
  fi
  for o in $outputs; do [[ -e $o ]] || die "$name made no $o; see $log"; done
  print -r -- $key > "$stamp"
  ok "$name: done in $((SECONDS - from)) s"
}

compile() {
  rm -f "$BUILD/CMakeCache.txt"                      # Homebrew may have moved a library since the last time
  cmake -S "$PROJ/src/posix" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release -DRECOMP="$OUT/src/recomp" -DPCRECOMP="$ROOT/pcrecomp" &&
    ninja -C "$BUILD"
}

recompile() {
  local l work toolkit seeds rebased catalogued lifted
  local -a programs
  step 'Recompiling'
  mkdir -p "$LOGS" || die "cannot make $LOGS"
  export PCRECOMP=$ROOT/pcrecomp TLJ_OUT=$OUT PYTHONPYCACHEPREFIX=$OUT/work-mac/pycache TLJ_LANG TLJ_GAME
  cd "$PROJ" || die "cannot enter $PROJ"
  toolkit=$(tree_key "$PCRECOMP/tools") || die "cannot read all of $PCRECOMP/tools"
  for l in "$@"; do
    TLJ_LANG=$l TLJ_GAME=${FOLDER[$l]} work=$OUT/${WORK[$l]} programs+=(${PROGRAM[$l]})
    mkdir -p "$work"
    seeds=$PROJ/tools/seeds; [[ $l == en ]] || seeds+=/$l
    rebased=$(tree_key "$TLJ_GAME"/${^MODULES} tools/rebase.py) &&
      catalogued=$toolkit$rebased$(tree_key tools/catalog.py "$seeds"/*.json) &&
      lifted=$catalogued$(tree_key run_lift.py) || die "cannot read the game's programs or this project's tools"
    stage "$l rebase"  "$work/rebase.stamp"  "$rebased"    "$work"/rebased/${^MODULES} -- "$PYTHON" tools/rebase.py
    stage "$l catalog" "$work/catalog.stamp" "$catalogued" "$work"/${^MODULES}.functions.json -- "$PYTHON" tools/catalog.py --force
    stage "$l lift"    "$work/lift.stamp"    "$lifted"     "$OUT/src/recomp/${GEN[$l]}/recomp_dispatch.c" -- "$PYTHON" run_lift.py
    info "${TITLE[$l]}: $("$PYTHON" -c 'import json, sys; s = json.load(open(sys.argv[1])).values()
print(sum(m["lifted"] for m in s), "functions,", sum(m["errors"] for m in s), "lift errors")' "$work/lift_stats.json")"
  done
  stage build "$OUT/work-mac/build.stamp" - "$BUILD"/${^programs} -- compile      # Ninja knows itself what has changed
}

check_programs() {
  local l out
  step 'Checking the new programs'
  for l in "$@"; do
    out=$("$BUILD/${PROGRAM[$l]}" --dry-run 2>&1)
    if [[ $? != 0 || $out != *'dry run OK'* ]]; then
      print -r -- "$out" | tail -25
      die "${PROGRAM[$l]} did not map and bind the game (see above)"
    fi
    ok "${PROGRAM[$l]} maps the ${TITLE[$l]} game and binds every import"
  done
}

# ------------------------------------------------------- the application ----
is_ours()    { [[ $(/usr/libexec/PlistBuddy -c 'Print CFBundleIdentifier' "$APP/Contents/Info.plist" 2>/dev/null) == $IDENTIFIER ]] }
is_running() { local p; for p in "$APP/Contents/MacOS/tlj" "$BUILD/tlj"; do pgrep -f "^$p" >/dev/null && return 0; done; return 1 }

make_app() {
  local l key stamp=$OUT/work-mac/app.stamp
  local -a games
  step 'The application'
  key="$APP $* $(tree_key $BUILD/tlj*(.) "$PROJ/tools/mac_app.py")"
  if (( ! FORCE )) && is_ours && [[ -f $stamp && $(<"$stamp") == $key ]]; then ok "$APP: up to date"
  else
    for l in "$@"; do games+=("$l=${FOLDER[$l]}"); done
    mkdir -p "$APPS"
    "$PYTHON" "$PROJ/tools/mac_app.py" --out "$OUT" --apps "$APPS" $games || exit 1
    print -r -- $key > "$stamp"
  fi
  info "play: open \"$NAME\" in $APPS"
  info "saved games and settings: $DATA"
  info 'your game folder is not changed; ./build.command --remove removes the application'
}

remove_app() {
  step 'Removing the application'
  if [[ ! -e $APP ]]; then ok 'nothing to remove'
  else
    is_ours || die "$APP is not this project's: left alone"
    is_running && die 'the game is running; quit it first'
    rm -rf "$APP" || die "cannot remove $APP"
    ok "removed $APP"
  fi
  info "saved games and settings stay in $DATA"
}

# ------------------------------------------------------------------ main ----
print -r -- "$NAME - static recompilation for the Mac"
if (( REMOVE )); then remove_app; exit 0; fi

find_games
for try in 1 2 3; do                                 # the modules can only be got once Python is there
  requirements && break
  (( CHECK && ! INSTALL )) && exit 1
  if (( ! INSTALL && $#TO_GET )) && [[ -t 0 && -t 1 ]]; then
    read -q "?  Get what is missing now, with Homebrew and pip? [y/N] " && INSTALL=1
    print
  fi
  (( INSTALL && try < 3 && $#TO_GET )) || die 'requirements missing (above). --install-missing gets what Homebrew and pip can.'
  install_missing || die 'not everything could be installed (above)'
done
(( CHECK )) && exit 0
is_running && die 'the recompiled game is running; quit it first'

which=()
for l in $LANGS; do [[ -n ${FOLDER[$l]:-}${INSTALLER[$l]:-} ]] && which+=($l); done
mkdir -p "$OUT" || die "cannot make $OUT"
for l in $which; do
  [[ -n ${FOLDER[$l]:-} ]] || unpack $l "${INSTALLER[$l]}"
  link_game $l "${FOLDER[$l]}"
done
recompile $which
check_programs $which
if (( NO_APP )); then
  print
  ok "built in $BUILD (no application: --no-app)"
  info "play: \"$BUILD/${PROGRAM[${which[1]}]}\" --run"
else
  make_app $which
fi
