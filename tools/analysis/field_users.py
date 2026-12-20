# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""field_users.py <exe> <offset>... [--in <rva>]

Every instruction whose memory operand has the given displacement ([reg+2C458h] -> 2C458), with the
function it is in: what reads and writes a field of an object.  --in keeps those in one function.
Small offsets are everywhere; this is for the large ones.
"""
import struct, sys

from capstone.x86 import X86_OP_MEM

from nierexe import Exe, rva_arg


def main (args):
    only = None
    if '--in' in args:
        k = args.index ('--in')
        only, args = rva_arg (args [k + 1]), args [:k] + args [k + 2:]
    exe = Exe (args [0])
    t, va = exe.text, exe.text_rva
    if only is not None:
        only = exe.function_of (only)
    for x in args [1:]:
        disp = int (x.lower ().replace ('0x', '').rstrip ('h'), 16)
        needle, seen = struct.pack ('<i', disp), set ()
        i = t.find (needle)
        while i >= 0:
            ins = exe.instruction_at (va + i)       # the instruction these bytes are part of
            i = t.find (needle, i + 1)
            if ins is None or ins.address in seen:
                continue
            try:
                if not any (o.type == X86_OP_MEM and o.mem.disp == disp for o in ins.operands):
                    continue
            except Exception:                   # data inside the function
                continue
            seen.add (ins.address)
            root = exe.function_of (ins.address)
            if only is None or root == only:
                print ('%x %s %s  ; in %s' % (ins.address, ins.mnemonic, ins.op_str, '%X' % root if root is not None else 'a leaf function'))


if __name__ == '__main__':
    if len (sys.argv) < 3:
        sys.exit (__doc__)
    main (sys.argv [1:])
