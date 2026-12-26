#!/usr/bin/env python3
"""Find addresses of the English DLLs in another language's build of them.

Both builds are of the same source, so a function is looked for by its bytes with
every relocated dword and every rel32 of a call or jump left out. Writes
tools/seeds/<lang>/<module>.manual-seeds.json from the English lists; addresses
after `--find MODULE` are only printed.

    TLJ_LANG=pl py -3 tools/port_seeds.py
    TLJ_LANG=pl py -3 tools/port_seeds.py --find s_module.dll 0x10513669
"""
import json
import os
import re
import sys

import capstone
import pefile

from rebase import HERE, MODULES, ROOT, SEEDS, WORK

md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
EN = os.path.join(ROOT, 'work')


def load(work, name):
    pe = pefile.PE(os.path.join(work, 'rebased', name))
    base = pe.OPTIONAL_HEADER.ImageBase
    rel = {base + e.rva for b in getattr(pe, 'DIRECTORY_ENTRY_BASERELOC', []) for e in b.entries if e.type == 3}
    text = [s for s in pe.sections if s.Characteristics & 0x20000000][0]
    return base + text.VirtualAddress, text.get_data()[:text.Misc_VirtualSize], rel


def find(name, va, size=96):
    """The addresses in the other build whose code is like the code at va."""
    lo, code, rel = load(EN, name)
    pat, end = [], va
    for i in md.disasm(code[va - lo:va - lo + size], va):
        b = [re.escape(bytes([c])) for c in i.bytes]
        for r in range(i.address, i.address + i.size):
            if r in rel:
                for k in range(4):
                    b[r - i.address + k] = b'.'
        if i.size >= 5 and (i.bytes[0] in (0xE8, 0xE9) or (i.bytes[0] == 0x0F and i.bytes[1] & 0xF0 == 0x80)):
            b[-4:] = [b'.'] * 4
        pat += b
        end = i.address + i.size
        if i.mnemonic == 'ret' and end - va > 8:
            break
    lo2, code2, _ = load(WORK, name)
    return [lo2 + m.start() for m in re.finditer(b'(?=' + b''.join(pat) + b')', code2, re.S)], end - va


def main():
    if '--find' in sys.argv:
        name, *vas = sys.argv[sys.argv.index('--find') + 1:]
        for va in vas:
            hits, n = find(name, int(va, 16))
            print(va, '->', ' '.join('0x%08X' % h for h in hits) or 'not found', '(%d bytes compared)' % n)
        return
    os.makedirs(SEEDS, exist_ok=True)
    for name in MODULES:
        src = os.path.join(HERE, 'seeds', name + '.manual-seeds.json')
        if not os.path.exists(src):
            continue
        seeds = json.load(open(src))
        out, lost, many = {}, [], 0
        for s in seeds:
            hits, _ = find(name, s['address'])
            many += len(hits) > 1
            if not hits:
                lost.append(s['address_hex'])
            for h in hits if len(hits) <= 4 else ():
                out[h] = {'address': h, 'address_hex': '0x%08X' % h, 'note': 'as the English build\'s ' + s['address_hex']}
        json.dump([out[a] for a in sorted(out)], open(os.path.join(SEEDS, name + '.manual-seeds.json'), 'w'), indent=1)
        print('%-14s %d of %d found, %d written, %d ambiguous; missing: %s'
              % (name, len(seeds) - len(lost), len(seeds), len(out), many, ' '.join(lost)))


if __name__ == '__main__':
    main()
