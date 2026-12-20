# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""callers.py <exe> <rva>...

Every call and jmp (rel32) to each address, with the function each one is in.  They are read at
every byte, so now and then one is really part of another instruction: disassemble around it.
"""
import collections, sys

from nierexe import Exe, rva_arg


def main (args):
    exe     = Exe (args [0])
    targets = [rva_arg (x) for x in args [1:]]
    wanted  = set (targets)
    found   = collections.defaultdict (list)
    for op, src, dst in exe.rel32_branches ():
        if dst in wanted:
            found [dst].append ((op, src))
    for t in targets:
        print ('%X: %d' % (t, len (found [t])))
        for op, src in found [t]:
            piece = exe.piece_of (src)
            where = 'in %X' % exe.root_of (piece [0]) if piece else 'outside any function'
            print ('  %s %X  %s' % ('call' if op == 0xE8 else 'jmp ', src, where))


if __name__ == '__main__':
    if len (sys.argv) < 3:
        sys.exit (__doc__)
    main (sys.argv [1:])
