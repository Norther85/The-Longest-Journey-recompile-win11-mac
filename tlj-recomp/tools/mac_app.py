#!/usr/bin/env python3
"""Make "The Longest Journey.app" from what build.command has built.

    python3 tools/mac_app.py --out OUT --apps /Applications en=GAMEDIR pl=GAMEDIR

OUT holds build-mac/ and work-mac/. The application is complete in itself, so
that OUT, the game's folder and Homebrew can go away afterwards:

    Contents/MacOS/tlj, tlj-pl          the programs (host.c switches between them)
    Contents/Frameworks/                the libraries they load, from Homebrew
    Contents/Resources/<lang>/images/   the rebased modules
    Contents/Resources/<lang>/game/     the game's data, without GOG's own files

What the game writes goes to ~/Library/Application Support/The Longest Journey/.
It holds the game: it is for the Mac it was made on, never to be passed on.
"""
import argparse
import concurrent.futures
import ctypes
import filecmp
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

NAME = 'The Longest Journey'
IDENTIFIER = 'tlj-recomp.the-longest-journey'       # build.command --remove looks for it too
PROGRAMS = {'en': 'tlj', 'pl': 'tlj-pl'}
LANGUAGES = {'en': 'English', 'pl': 'Polish'}
# In the game's folder but not the game's: saves, and what GOG's setup brings.
# GOG's icon stays: the next application's icon is made of it, if it is all there is.
LEAVE_OUT = re.compile(r'(save|__redist|__support|app|commonappdata|tmp|station_fix|tljregfix\..*|goggame(?!-\d+\.ico$).*|unins.*'
                       r'|launch the longest journey\.lnk|thumbs\.db|\._.*|\.ds_store)$', re.I)

libc = ctypes.CDLL(None, use_errno=True)


def ok(text):
    print('  \033[32m[ ok ]\033[0m ' + text if sys.stdout.isatty() else '  [ ok ] ' + text, flush=True)


def info(text):
    print('         ' + text, flush=True)


def die(text):
    sys.exit('\nerror: ' + text)


def run(*command):
    done = subprocess.run(command, capture_output=True, text=True)
    if done.returncode:
        die('%s\n%s%s' % (' '.join(command), done.stdout, done.stderr))
    return done.stdout


# ---- the game's data --------------------------------------------------------
def listing(folder):
    """{path in the folder: size} of what the application needs of a game's folder."""
    def look(at):
        files, folders = {}, []
        with os.scandir(os.path.join(folder, at)) as entries:
            for e in entries:
                if LEAVE_OUT.match(e.name) and (not at or e.name.startswith('.')):
                    continue
                path = os.path.join(at, e.name)
                if e.is_dir():
                    folders.append(path)
                else:
                    files[path] = e.stat().st_size
        return files, folders
    found = {}
    with concurrent.futures.ThreadPoolExecutor(16) as pool:     # on a network drive every size is a question of its own
        jobs = {pool.submit(look, '')}
        while jobs:
            done, jobs = concurrent.futures.wait(jobs, return_when=concurrent.futures.FIRST_COMPLETED)
            for job in done:
                files, folders = job.result()
                found.update(files)
                jobs |= {pool.submit(look, f) for f in folders}
    return found


def clone(source, target):
    """A copy that shares the disk's blocks with its original where the disk can do that (APFS)."""
    if libc.clonefile(os.fsencode(source), os.fsencode(target), 0):
        shutil.copyfile(source, target)
    os.chmod(target, 0o644)


def same_disk(a, b):
    return os.stat(a).st_dev == os.stat(b).st_dev


def copy_game(source, files, target, twin=None, twin_files={}):
    """The game's files to target. twin is the other language's folder, there
    already: a file that is the same in both is on the disk once, under two
    names. That is over half of each. Returns the bytes this saved."""
    def bring(f):
        there = os.path.join(target, f)
        clone(os.path.join(source, f), there)
        if twin_files.get(f) == files[f] and filecmp.cmp(os.path.join(twin, f), there, shallow=False):
            os.unlink(there)
            os.link(os.path.join(twin, f), there)
            return files[f]
        return 0
    for folder in sorted({os.path.dirname(f) for f in files}):
        os.makedirs(os.path.join(target, folder), exist_ok=True)
    total, done, saved, said = sum(files.values()), 0, 0, time.time()
    with concurrent.futures.ThreadPoolExecutor(8) as pool:      # many small files: a network's wait is not added up
        jobs = {pool.submit(bring, f): f for f in files}
        for job in concurrent.futures.as_completed(jobs):
            saved += job.result()
            done += files[jobs[job]]
            if time.time() - said > 10:
                said = time.time()
                info('%d of %d MB' % (done >> 20, total >> 20))
    return saved


def bring_saves(source, lang):
    """The saved games in the game's folder, copied once: for an application that has none yet."""
    there = os.path.expanduser('~/Library/Application Support/%s/%s/Save' % (NAME, lang))
    here = next((os.path.join(source, d) for d in os.listdir(source) if d.lower() == 'save'), None)
    if not here or os.path.exists(there):
        return
    count = sum(f.lower().endswith('.tlj') for _, _, files in os.walk(here) for f in files)
    if count:
        shutil.copytree(here, there, copy_function=shutil.copyfile)
        ok('%s: %d saved game%s copied from %s' % (LANGUAGES[lang], count, '' if count == 1 else 's', here))


# ---- the libraries ----------------------------------------------------------
def loads(file):
    """The libraries a program or library asks for by name, those macOS brings left out."""
    names = [line.split(' (')[0].strip() for line in run('otool', '-L', file).splitlines()[1:]]
    return [n for n in names if not n.startswith(('/usr/lib/', '/System/')) and os.path.basename(n) != os.path.basename(file)]


def resolve(name, asker):
    beside = os.path.dirname(os.path.realpath(asker))
    if name.startswith('@'):
        rpaths = re.findall(r'cmd LC_RPATH\n.*\n\s+path (.*) \(offset', run('otool', '-l', asker))
        folders = [beside] if name.startswith('@loader_path/') else [r.replace('@loader_path', beside) for r in rpaths] + [beside]
        tries = [os.path.join(f, name.split('/', 1)[1]) for f in folders]
    else:
        tries = [name]
    for path in tries:
        if os.path.exists(path):
            return os.path.realpath(path)
    die('%s asks for %s, which is not there' % (asker, name))


def bundle_libraries(programs, frameworks):
    """Copy every library the programs load, and have them loaded from there."""
    names, asked, todo = {}, {}, list(programs)                 # names: real path -> name in Frameworks
    while todo:
        file = todo.pop()
        if file in asked:
            continue
        asked[file] = {n: resolve(n, file) for n in loads(file)}
        for name, path in asked[file].items():
            names.setdefault(path, os.path.basename(name))
            todo.append(path)
        # Homebrew's SDL2 is a layer over SDL3, which it opens by itself at
        # start: the first place it looks is beside itself, under this name.
        if b'@loader_path/libSDL3.dylib' in open(file, 'rb').read():
            homebrew = file.split('/Cellar/')[0]
            sdl3 = next((p for p in (homebrew + '/opt/sdl3/lib/libSDL3.0.dylib', homebrew + '/lib/libSDL3.0.dylib') if os.path.exists(p)), None)
            if not sdl3:
                die('no libSDL3.0.dylib beside %s (brew install sdl3)' % file)
            names[os.path.realpath(sdl3)] = 'libSDL3.dylib'
            todo.append(os.path.realpath(sdl3))
    if len(set(names.values())) != len(names):
        die('two different libraries have one name: %s' % sorted(names.items()))
    os.makedirs(frameworks)
    for file, wants in asked.items():
        if file in programs:
            target, place = file, '@executable_path/../Frameworks/'
        else:
            target, place = os.path.join(frameworks, names[file]), '@loader_path/'
            shutil.copyfile(file, target)
        change = [x for name, path in wants.items() for x in ('-change', name, place + names[path])]
        if file not in programs:
            change += ['-id', '@executable_path/../Frameworks/' + names[file]]
        if change:
            run('install_name_tool', *change, target)
        if file not in programs:
            run('codesign', '--force', '--sign', '-', target)
    return len(names)


def needs_macos(files):
    """The newest macOS any of the files was built for."""
    found = [tuple(map(int, v.split('.'))) for f in files for v in re.findall(r'\n\s+minos ([\d.]+)', run('otool', '-l', f))]
    return '.'.join(map(str, max(found))) if found else '11.0'


# ---- the rest ---------------------------------------------------------------
def make_icon(game, target):
    """The picture in GOG's icon file, if the game's folder has it."""
    ico = next((os.path.join(game, f) for f in sorted(os.listdir(game)) if re.match(r'goggame-\d+\.ico$', f)), None)
    if not ico:
        return False
    data = open(ico, 'rb').read()
    entries = [struct.unpack_from('<BBBBHHII', data, 6 + 16 * i) for i in range(struct.unpack_from('<H', data, 4)[0])]
    pictures = [data[e[7]:e[7] + e[6]] for e in entries if data[e[7]:e[7] + 4] == b'\x89PNG']
    if not pictures:
        return False
    with tempfile.TemporaryDirectory() as temp:
        png, icons = os.path.join(temp, 'icon.png'), os.path.join(temp, 'icon.iconset')
        with open(png, 'wb') as f:
            f.write(max(pictures, key=len))
        os.mkdir(icons)
        for name, size in (('16x16', 16), ('16x16@2x', 32), ('32x32', 32), ('32x32@2x', 64),
                           ('128x128', 128), ('128x128@2x', 256), ('256x256', 256)):
            run('sips', '-z', str(size), str(size), png, '--out', os.path.join(icons, 'icon_%s.png' % name))
        run('iconutil', '-c', 'icns', icons, '-o', target)
    return True


def is_ours(app):
    try:
        with open(os.path.join(app, 'Contents', 'Info.plist'), 'rb') as f:
            return plistlib.load(f).get('CFBundleIdentifier') == IDENTIFIER
    except (OSError, plistlib.InvalidFileException):
        return False


def check(app, lang):
    """The new application's program maps the game, and loads nothing from outside but macOS's own."""
    program = os.path.join(app, 'Contents', 'MacOS', PROGRAMS[lang])
    done = subprocess.run([program, '--dry-run'], capture_output=True, text=True, stdin=subprocess.DEVNULL,
                          env={**os.environ, 'DYLD_PRINT_LIBRARIES': '1'})
    text = done.stdout + done.stderr
    if done.returncode or 'dry run OK' not in text:
        die('the new %s does not map and bind the game:\n%s' % (PROGRAMS[lang], text[-2000:]))
    loaded = re.findall(r'^dyld\[\d+\]: <[^>]*> (/.*)$', text, re.M)
    inside = os.path.realpath(app)
    stray = [p for p in loaded if not p.startswith(('/usr/lib/', '/System/')) and not os.path.realpath(p).startswith(inside)]
    if stray:
        die('the new %s loads libraries from outside the application:\n%s' % (PROGRAMS[lang], '\n'.join(stray)))


def main():
    parser = argparse.ArgumentParser(description='Make "%s.app"' % NAME)
    parser.add_argument('--out', required=True, help='the folder with build-mac and work-mac')
    parser.add_argument('--apps', required=True, help='the folder to put the application in')
    parser.add_argument('games', nargs='+', metavar='LANG=FOLDER', help="en= or pl= and the game's folder")
    args = parser.parse_args()
    games = dict(g.split('=', 1) for g in args.games)
    if not set(games) <= set(PROGRAMS):
        parser.error('a game is en=FOLDER or pl=FOLDER')

    app = os.path.join(args.apps, NAME + '.app')
    new = os.path.join(args.apps, '.%s.new.app' % NAME)
    if os.path.lexists(app) and not is_ours(app):
        die('%s is another application: move it away, or choose another folder with --apps' % app)
    if subprocess.run(['pgrep', '-f', re.escape(app) + '/Contents/MacOS/'], capture_output=True).returncode == 0:
        die('%s is running; quit it first' % NAME)
    if os.path.exists(new):
        shutil.rmtree(new)                                      # an earlier run's, stopped half way

    # Where each language's data comes from: the application this one replaces
    # has it already, on the right disk, if the game's folder is still the same.
    sources, room, first_files = {}, 300 << 20, {}
    for lang, folder in games.items():
        files = listing(folder)
        before = os.path.join(app, 'Contents', 'Resources', lang, 'game')
        if os.path.isdir(before) and listing(before) == files:
            folder = before
        sources[lang] = folder, files
        if not same_disk(folder, args.apps):
            room += sum(size for f, size in files.items() if first_files.get(f) != size)
        first_files = first_files or files
    free = shutil.disk_usage(args.apps).free
    if free < room:
        die('%s needs %.1f GB free on its disk and there are %.1f' % (app, room / 1e9, free / 1e9))

    macos, resources = os.path.join(new, 'Contents', 'MacOS'), os.path.join(new, 'Contents', 'Resources')
    try:
        os.makedirs(macos)
        os.makedirs(resources)
        twin = ()
        for lang, (folder, files) in sources.items():
            here = os.path.join(resources, lang)
            work = os.path.join(args.out, 'work-mac', *([] if lang == 'en' else [lang]), 'rebased')
            shutil.copy2(os.path.join(args.out, 'build-mac', PROGRAMS[lang]), macos)
            shutil.copytree(work, os.path.join(here, 'images'), copy_function=clone)
            if not same_disk(folder, args.apps):
                info('%s game: copying %d MB' % (LANGUAGES[lang], sum(files.values()) >> 20))
            saved = copy_game(folder, files, os.path.join(here, 'game'), *twin)
            twin = os.path.join(here, 'game'), files
            ok('%s game: %d files, %d MB%s' % (LANGUAGES[lang], len(files), sum(files.values()) >> 20,
                                               ', %d of them shared with the other language' % (saved >> 20) if saved else ''))

        programs = [os.path.join(macos, PROGRAMS[lang]) for lang in sources]
        count = bundle_libraries(programs, os.path.join(new, 'Contents', 'Frameworks'))
        ok('%d libraries' % count)
        has_icon = any(make_icon(folder, os.path.join(resources, 'AppIcon.icns')) for folder in games.values())
        first = PROGRAMS['en' if 'en' in sources else 'pl']     # tlj starts the language used last
        files = programs + [e.path for e in os.scandir(os.path.join(new, 'Contents', 'Frameworks'))]
        with open(os.path.join(new, 'Contents', 'Info.plist'), 'wb') as f:
            plistlib.dump({
                'CFBundleIdentifier': IDENTIFIER, 'CFBundleName': NAME, 'CFBundleDisplayName': NAME,
                'CFBundleExecutable': first, 'CFBundlePackageType': 'APPL', 'CFBundleInfoDictionaryVersion': '6.0',
                'CFBundleShortVersionString': '1.42', 'CFBundleVersion': '142',      # the game's, as GOG counts
                **({'CFBundleIconFile': 'AppIcon'} if has_icon else {}),
                'LSMinimumSystemVersion': needs_macos(files), 'NSHighResolutionCapable': True,
                'LSApplicationCategoryType': 'public.app-category.adventure-games', 'NSPrincipalClass': 'NSApplication',
            }, f)
        run('xattr', '-cr', new)
        for program in programs:
            if os.path.basename(program) != first:
                run('codesign', '--force', '--sign', '-', program)
        run('codesign', '--force', '--sign', '-', new)          # an ad hoc seal: macOS runs nothing without one
        for lang in sources:
            check(new, lang)
        ok('sealed, and checked: it loads nothing from outside')

        old = os.path.join(args.apps, '.%s.old.app' % NAME)
        shutil.rmtree(old, ignore_errors=True)
        if os.path.exists(app):
            os.rename(app, old)
        os.rename(new, app)
        shutil.rmtree(old, ignore_errors=True)
    except BaseException:
        shutil.rmtree(new, ignore_errors=True)
        raise
    os.utime(app)                                               # the Finder and the Dock look again
    for lang, folder in games.items():
        bring_saves(folder, lang)
    ok(app)


if __name__ == '__main__':
    main()
