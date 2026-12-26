#!/usr/bin/env python3
"""Put every lifted module of The Longest Journey at its own fixed VA, in work/rebased/.

The game (Funcom, 1999; GOG build 142, installer 24607) is game.exe plus four
engine DLLs, all MSVC 6, linked January-February 2000, all with relocations.
The four DLLs are all linked at 0x10000000, so three of them have to move.
The rest (MFC42, MSVCRT, MSVCP60, MSVCIRT, binkw32, smackw32 and Windows' own)
are loaded natively by the 32-bit host. Byte patches go here too.

    py -3 tools/rebase.py            # game/ -> work/rebased/

TLJ_LANG=pl does the Polish release, here and in every other tool: game-pl/ ->
work/pl/ -> src/recomp/gen-pl/. Its engine DLLs are another build (2000-11-24)
of the same source, so they have their own catalog and their own lift.
"""
import hashlib
import os
import sys
import pefile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
LANG = os.environ.get('TLJ_LANG', 'en')
if LANG not in ('en', 'pl'):
    sys.exit('TLJ_LANG: en or pl, not ' + LANG)
# The Mac's build has one more module (below), so everything generated for it goes
# beside the Windows build's, not over it: both can use one folder. TLJ_OUT puts
# it all somewhere else, on a faster disk for one.
MAC = os.name != 'nt'
OUT = os.environ.get('TLJ_OUT') or ROOT
WORK = os.path.join(OUT, 'work-mac' if MAC else 'work', *([] if LANG == 'en' else [LANG]))
GEN = os.path.join(OUT, 'src', 'recomp', 'gen' + ('-mac' if MAC else '') + ('' if LANG == 'en' else '-' + LANG))
GAME = os.path.join(ROOT, 'game' if LANG == 'en' else 'game-' + LANG)
SEEDS = os.path.join(HERE, 'seeds') if LANG == 'en' else os.path.join(HERE, 'seeds', LANG)

# module -> base. Keep in step with g_modules in src/runtime/host.c. Import tables spell the
# DLLs W_Module.dll, S_Module.dll, L_Module.dll: compare names without case.
MODULES = {
    'game.exe':      0x00400000,   # linked base: unchanged
    'DX_Module.dll': 0x10000000,   # linked base: unchanged (0x3B5000 long)
    'w_module.dll':  0x10400000,
    's_module.dll':  0x10500000,
    'l_module.dll':  0x10600000,
}
# The GOG release (game id 1207658794, build 142, installer 24607).
KNOWN = {
    'game.exe':      '7a431e0a1eee1247d04bc1547682af72e92147c59bb97658ab1120b19559a4b1',
    'DX_Module.dll': '2a627f8018beecf2fb64488d4adb57b5db4e2064fc504f07e67ec189210b8340',
    'w_module.dll':  '9ae2b4a816879798ca854f43dbe9d7b5b6846c013829be4cb222e0873fb394c5',
    's_module.dll':  '602bea534d1e37266bc6b1e48968d51b8af96bca7b54c2e976638f99e36c4c52',
    'l_module.dll':  '00c09cf25a70c9723236f066c69ace711092c2622fa6199883ba0cb4a5c15746',
}
if LANG == 'pl':     # the GOG release with "(polish)" in the installer's name, 142 (24607)
    KNOWN = {
        'game.exe':      KNOWN['game.exe'],
        'DX_Module.dll': '5777f1f4b2bce0571979b9116954e9cee0c3e58f8418d313ca446d257f02c1b1',
        'w_module.dll':  '4245e0d6df1ec02ddcd374190b8c89302af1dfffdafefc6ba8271699f7361106',
        's_module.dll':  '583152c94ca3810d1c4db732ca0dc1312ae9f5a6e59217726c77bf9412c02f7f',
        'l_module.dll':  '291b8ab98bdfbde0a2914378f45c24afa1a582771fa6089df03f3d19b3017a51',
    }
# Windows has an MFC42 of its own to load; elsewhere the game's copy is lifted with
# the rest, at its linked base. Both languages ship the same file.
if MAC:
    MODULES['mfc42.dll'] = 0x6C230000
    KNOWN['mfc42.dll'] = '42869d1f8e2da2ba9de236028ec80a4bfa20dbd886eacd1bb3531e49840b5b50'
# Byte patches applied to the images, before lifting: (module, VA, the
# original bytes, the new ones). Each is checked against the original.
PATCHES = []


def rebase(raw, base):
    """The file's bytes with every HIGHLOW fixup applied for `base`."""
    pe = pefile.PE(data=raw)
    data = bytearray(pe.__data__)
    delta = (base - pe.OPTIONAL_HEADER.ImageBase) & 0xFFFFFFFF
    if delta:
        if not hasattr(pe, 'DIRECTORY_ENTRY_BASERELOC'):
            sys.exit('no relocations, cannot move to 0x%08X' % base)
        for blk in pe.DIRECTORY_ENTRY_BASERELOC:
            for e in blk.entries:
                if e.type == 3:                         # IMAGE_REL_BASED_HIGHLOW
                    off = pe.get_offset_from_rva(e.rva)
                    v = int.from_bytes(data[off:off + 4], 'little')
                    data[off:off + 4] = ((v + delta) & 0xFFFFFFFF).to_bytes(4, 'little')
                elif e.type != 0:
                    sys.exit('relocation type %d not handled' % e.type)
        off = pe.OPTIONAL_HEADER.get_file_offset() + 28  # ImageBase
        data[off:off + 4] = base.to_bytes(4, 'little')
    return bytes(data)


def find(game, name):
    for f in os.listdir(game):
        if f.lower() == name.lower():
            return os.path.join(game, f)
    sys.exit('%s not found in %s' % (name, game))


def main():
    game = os.environ.get('TLJ_GAME') or GAME
    out = os.path.join(WORK, 'rebased')
    os.makedirs(out, exist_ok=True)
    spans = []
    for name, base in MODULES.items():
        src = find(game, name)
        # An installed recomp: the original exe is kept beside it (build.ps1).
        orig = os.path.join(game, os.path.splitext(name)[0] + '.original' + os.path.splitext(name)[1])
        if os.path.exists(orig):
            src = orig
        raw = open(src, 'rb').read()
        digest = hashlib.sha256(raw).hexdigest()
        if KNOWN.get(name) and digest != KNOWN[name]:
            print('warning: %s is not the known GOG file (sha256 %s); addresses may differ' % (name, digest))
        img = bytearray(rebase(raw, base))
        pe = pefile.PE(data=bytes(img))
        for mod, va, old, new in PATCHES:
            if mod != name:
                continue
            off = pe.get_offset_from_rva(va - base)
            if img[off:off + len(old)] != old:
                sys.exit('%s 0x%08X: expected %s, found %s' % (mod, va, old.hex(), img[off:off + len(old)].hex()))
            img[off:off + len(new)] = new
        open(os.path.join(out, name), 'wb').write(img)
        size = pefile.PE(data=bytes(img)).OPTIONAL_HEADER.SizeOfImage
        spans.append((base, base + size, name))
        print('%-14s 0x%08X-0x%08X' % (name, base, base + size))
    spans.sort()
    for (_, end, a), (start, _, b) in zip(spans, spans[1:]):
        if end > start:
            sys.exit('%s overlaps %s' % (a, b))


if __name__ == '__main__':
    main()
