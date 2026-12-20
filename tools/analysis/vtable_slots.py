# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""vtable_slots.py <exe> <rva>...

The vtables that hold each function, with the slot and the class (from RTTI): which object method
a function is.  For one that is only called, function_of.py --owners looks further up.
"""
import struct, sys

from nierexe import Exe, rva_arg


def main (args):
    exe = Exe (args [0])
    _, rva, vs, raw, rs = exe.section ('.rdata')
    _, tva, _, _, trs   = exe.section ('.text')
    for x in args [1:]:
        f = rva_arg (x)
        want = struct.pack ('<Q', exe.imagebase + f)
        p, hits = exe.d.find (want, raw, raw + rs), 0
        while p != -1:
            k = p                       # back to the first slot: the pointer before it is the COL
            while True:
                q = struct.unpack_from ('<Q', exe.d, k - 8) [0] - exe.imagebase
                if not (tva <= q < tva + trs):
                    break
                k -= 8
            cls = exe.rtti_name (struct.unpack_from ('<Q', exe.d, k - 8) [0] - exe.imagebase) or '?'
            print ('%X: slot +%X of %s (vtable at %X)' % (f, p - k, cls, rva + k - raw))
            hits += 1
            p = exe.d.find (want, p + 8, raw + rs)
        if not hits:
            print ('%X: in no vtable' % f)


if __name__ == '__main__':
    if len (sys.argv) < 3:
        sys.exit (__doc__)
    main (sys.argv [1:])
