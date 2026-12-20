# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""far_sites_in.py <exe> <rva>... [--src <folder>]

The addresses FAR's source names (exe+XXXXXX, in src\\*.cpp and *.h) that lie in each function, all
its pieces: whether FAR already changes code there.  Only addresses written in the comments are
seen, so a fix found by a pattern alone can be missed; a group that suddenly finds 0 matches for a
pattern that was there may have hit a spot another fix already patched (its bytes start with E9).
"""
import glob, os, re, sys

from nierexe import Exe, rva_arg


def main (args):
    src = os.path.join (os.path.dirname (os.path.abspath (__file__)), '..', '..', 'src')
    if '--src' in args:
        k = args.index ('--src')
        src, args = args [k + 1], args [:k] + args [k + 2:]
    far = {}
    for f in sorted (glob.glob (os.path.join (src, '*.cpp')) + glob.glob (os.path.join (src, '*.h'))):
        for n, line in enumerate (open (f, encoding = 'utf-8', errors = 'replace'), 1):
            for m in re.finditer (r'exe\+([0-9A-Fa-f]{5,7})\b', line):
                far.setdefault (int (m.group (1), 16), '%s:%d' % (os.path.basename (f), n))
    exe = Exe (args [0])
    for x in args [1:]:
        a = rva_arg (x)
        p = exe.piece_of (a)
        if p is None:
            print ('%X: not in a function' % a); continue
        root = exe.root_of (p [0])
        pieces = exe.pieces_of (root)
        hits = sorted (s for s in far if any (b <= s < e for b, e in pieces))
        print ('%X: function %X (%d pieces): %s' % (a, root, len (pieces), ', '.join ('%X (%s)' % (s, far [s]) for s in hits) or 'none'))


if __name__ == '__main__':
    if len (sys.argv) < 3:
        sys.exit (__doc__)
    main (sys.argv [1:])
