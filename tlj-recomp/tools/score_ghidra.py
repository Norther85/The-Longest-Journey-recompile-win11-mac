#!/usr/bin/env python3
"""Compare what we lifted with Ghidra's functions (tools/ghidra/DumpFunctions.java).

    py -3 tools/score_ghidra.py [--list] [module ...]

Reads work/ghidra/<module>.tsv, work/<module>.entries.json and the lifted C.
Every Ghidra start we cannot dispatch to is one of:
  gap    in bytes no lifted function contains: code we miss altogether
  label  on an instruction boundary inside a lifted body: only an entry is missing
  mid    inside a lifted instruction: one of the two tools is wrong
It then lists the runs of bytes neither has, split at padding: `code?` when they
decode to a terminator.

Last, the references. The modules have relocations, so every absolute address
the program holds is listed in them, and calls and jumps give the relative ones.
A code address that is referred to and that we cannot dispatch to is `unmet`,
unless it is a label inside a lifted body named by a jump table. The functions
missing above are marked `used` or `unused` (no reference at all: dead code the
linker kept) from the same list.
"""
import glob
import json
import os
import re
import sys
from concurrent.futures import ProcessPoolExecutor

import capstone
import pefile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
from rebase import GEN, MODULES, WORK  # noqa: E402

PAD = b'\xCC\x90\0'


def score(name):
    pe = pefile.PE(os.path.join(WORK, 'rebased', name), fast_load=True)
    text = [s for s in pe.sections if s.Characteristics & 0x20000000][0]
    lo = pe.OPTIONAL_HEADER.ImageBase + text.VirtualAddress
    code = text.get_data()[:text.Misc_VirtualSize]
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    entries = set(json.load(open(os.path.join(WORK, name + '.entries.json'))))

    ours, heads = bytearray(len(code)), set()
    for p in glob.glob(os.path.join(GEN, os.path.splitext(name)[0], '*.c')):
        heads |= {int(x, 16) for x in re.findall(r'/\* 0x([0-9A-Fa-f]{8}):', open(p).read())}
    for a in heads | entries:
        ins = next(md.disasm(code[a - lo:a - lo + 16], a), None) if 0 <= a - lo < len(code) else None
        if ins:
            ours[a - lo:a - lo + ins.size] = b'\1' * ins.size

    ghidra, theirs = {}, bytearray(len(code))
    for line in open(os.path.join(WORK, 'ghidra', name + '.tsv')):
        start, ranges, refs = line.rstrip('\n').split('\t')
        a = int(start, 16)
        if not 0 <= a - lo < len(code):
            continue                       # externals
        ghidra[a] = refs
        for r in ranges.split(','):
            s, e = (int(x, 16) - lo for x in r.split('-'))
            theirs[max(s, 0):e] = b'\1' * (min(e, len(code)) - max(s, 0))

    missing = {'gap': [], 'label': [], 'mid': []}
    for a in sorted(set(ghidra) - entries):
        kind = 'gap' if not ours[a - lo] else 'label' if a in heads else 'mid'
        missing[kind].append((a, code[a - lo:a - lo + 8].hex(), ghidra[a]))

    refs = {}                              # code address -> what refers to it
    base = pe.OPTIONAL_HEADER.ImageBase
    pe.parse_data_directories([pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_BASERELOC']])
    for blk in getattr(pe, 'DIRECTORY_ENTRY_BASERELOC', ()):
        for e in blk.entries:
            if e.type != 3:
                continue
            to = pe.get_dword_at_rva(e.rva)
            if to is None or not 0 <= to - lo < len(code):
                continue
            o = base + e.rva - lo
            where = 'data' if not 0 <= o < len(code) else 'insn' if ours[o] else 'text'
            refs.setdefault(to, set()).add('%s@%08X' % (where, base + e.rva))
    for a in heads:
        o = a - lo
        if code[o] in (0xE8, 0xE9):
            to = (a + 5 + int.from_bytes(code[o + 1:o + 5], 'little')) & 0xFFFFFFFF
            if 0 <= to - lo < len(code):
                refs.setdefault(to, set()).add('branch@%08X' % a)
    # insn@ operands of `jmp/mov [r*4 + T]` point at tables, not code: ours is 0 there.
    unmet = sorted((a, 'label' if a in heads else 'gap' if not ours[a - lo] else 'mid', code[a - lo:a - lo + 8].hex(),
                    ' '.join(sorted(r)[:4])) for a, r in refs.items()
                   if a not in entries and any(not x.startswith('text') for x in r))

    neither, k = [], 0
    while k < len(code):
        if ours[k] or theirs[k]:
            k += 1
            continue
        e = k
        while e < len(code) and not ours[e] and not theirs[e]:
            e += 1
        # one run per stretch between paddings (two or more int3/nop, or a
        # function that starts on 16 after any)
        for m in re.finditer(rb'(?:(?![\xCC\x90]{2}|\xCC).|[\x90](?![\xCC\x90]))+', code[k:e], re.S):
            s, f = k + m.start(), k + m.end()
            if not code[s:f].strip(PAD):
                continue
            ends = False
            for i in md.disasm(code[s:f], lo + s):
                if i.mnemonic in ('ret', 'jmp'):
                    ends = True
                    break
            neither.append((lo + s, f - s, 'code?' if ends else 'data?', code[s:s + 8].hex(),
                            'used ' + ' '.join(sorted(refs[lo + s])[:3]) if lo + s in refs else 'unused'))
        k = e
    only_g = sum(1 for o, t, b in zip(ours, theirs, code) if t and not o)
    missing = {k: [(a, b, ('used ' + ' '.join(sorted(refs[a])[:3])) if a in refs else 'unused') for a, b, _ in v]
               for k, v in missing.items()}
    return name, len(entries), len(ghidra), missing, neither, only_g, unmet


def main():
    names = [a for a in sys.argv[1:] if not a.startswith('--')] or list(MODULES)
    full = '--list' in sys.argv
    with ProcessPoolExecutor(len(names)) as ex:
        for name, n, g, missing, neither, only_g, unmet in ex.map(score, names):
            print('%-14s lifted %5d  ghidra %5d  missing: %s  bytes only Ghidra has %d  neither: %d places, %d bytes (%d code?)'
                  % (name, n, g, ' '.join('%s %d' % (k, len(v)) for k, v in missing.items()), only_g,
                     len(neither), sum(x[1] for x in neither), sum(x[2] == 'code?' for x in neither)))
            for kind, rows in missing.items():
                for a, b, refs in rows[:None if full else 6]:
                    print('   %-6s 0x%08X %-16s %s' % (kind, a, b, refs))
            for a, size, what, b, r in sorted(neither, key=lambda x: -x[1])[:None if full else 6]:
                print('   %-6s 0x%08X %-16s %d bytes, %s' % (what, a, b, size, r))
            print('   unmet references: %d' % len(unmet))
            for a, kind, b, r in unmet[:None if full else 12]:
                print('   unmet  0x%08X %-16s %s, from %s' % (a, b, kind, r))


if __name__ == '__main__':
    main()
