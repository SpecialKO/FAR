# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""jumps_into.py <exe> <patterns.tsv>...

Checks that no branch anywhere in .text lands inside the bytes a fix replaces (past their first
byte): FAR writes a 5-byte jump over them, so such a branch would land in the middle of it.
<patterns.tsv>: ease_patterns.py's output (columns call, site, len).

Branches are read at every byte (E9/E8 rel32, EB/7x rel8, 0F 8x rel32), and each one that lands
inside is decoded again from many starting points before it: only one that comes out as a branch
from most of them is reported.
"""
import struct, sys

from nierexe import Exe


def main (exe_path, tables):
    exe = Exe (exe_path)
    inside = {}
    for f in tables:
        for line in open (f):
            r = line.rstrip ('\n').split ('\t')
            if len (r) < 3 or r [0] == 'call':
                continue
            site, ln = int (r [1], 16), int (r [2])
            for a in range (site + 1, site + ln):
                inside [a] = r [0]

    t, va = exe.text, exe.text_rva
    cand = []
    for k in range (len (t) - 6):
        b = t [k]
        if   b == 0xE9:                         tgt = va + k + 5 + struct.unpack_from ('<i', t, k + 1) [0]
        elif b == 0xEB or 0x70 <= b <= 0x7F:    tgt = va + k + 2 + struct.unpack_from ('<b', t, k + 1) [0]
        elif b == 0x0F and 0x80 <= t [k + 1] <= 0x8F:
                                                tgt = va + k + 6 + struct.unpack_from ('<i', t, k + 2) [0]
        else:
            continue
        if tgt in inside:
            cand.append ((va + k, tgt))

    md, real = exe.disassembler (detail = False), 0
    for a, tgt in cand:
        decoded = 0
        for back in range (1, 48):
            for i in md.disasm (t [a - va - back:a - va + 8], a - back):
                if i.address == a and i.mnemonic.startswith ('j'):
                    decoded += 1
                if i.address >= a:
                    break
        if decoded >= 20:
            print ('branch at %X into %X (the site of %s), decoded from %d of 47 starts' % (a, tgt, inside [tgt], decoded))
            real += 1
    print ('checked %d candidates, %d real' % (len (cand), real))


if __name__ == '__main__':
    if len (sys.argv) < 3:
        sys.exit (__doc__)
    main (sys.argv [1], sys.argv [2:])
