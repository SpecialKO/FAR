# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""function_of.py <exe> <rva>... [--owners]

For each address: the .pdata piece that holds it, the function that piece is part of (its root,
through chained unwind info) and all of that function's pieces.  With --owners, also the classes
whose vtables reach the function, by calls and jumps up to 4 levels up (reads every call in the
exe first, so it takes a while).
"""
import sys

from nierexe import Exe, rva_arg


def main (args):
    owners = '--owners' in args
    args   = [x for x in args if x != '--owners']
    exe    = Exe (args [0])
    for x in args [1:]:
        a = rva_arg (x)
        piece = exe.piece_of (a)
        if piece is None:
            print ('%X: not in a function' % a); continue
        root = exe.root_of (piece [0])
        line = '%X: piece %X-%X, function %X, pieces %s' % (a, piece [0], piece [1], root,
               ' '.join ('%X-%X' % p for p in exe.pieces_of (root)))
        if owners:
            found, level = exe.owners (root)
            line += ('; reached from %s (%d up)' % (' '.join (found), level)) if found else '; no vtable within 4 calls'
        print (line)


if __name__ == '__main__':
    if len (sys.argv) < 3:
        sys.exit (__doc__)
    main (sys.argv [1:])
