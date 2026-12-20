# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""disasm.py <exe> <from> [<to>]

The instructions from one RVA up to another, int3 and nop padding left out; with one address, the
whole .pdata piece around it.  A rip-relative operand that points at a float shows its value.
"""
import sys

from capstone.x86 import X86_OP_MEM, X86_REG_RIP

from nierexe import Exe, rva_arg


def main (args):
    exe = Exe (args [0])
    a   = rva_arg (args [1])
    if len (args) > 2:
        b = rva_arg (args [2])
    else:
        piece = exe.piece_of (a)
        if piece is None:
            raise SystemExit ('%X is not in a function' % a)
        a, b = piece
    for i in exe.disasm (a, b, skipdata = True):
        if i.mnemonic in ('int3', 'nop'):
            continue
        note = ''
        try:
            for op in i.operands:
                if op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP:
                    t = i.address + i.size + op.mem.disp
                    if exe.section_of (t) == '.rdata' and 'xmm' in i.op_str:
                        note = '  ; [%X] = %g' % (t, exe.float_at (t))
        except Exception:               # data that skipdata passed over has no operands
            pass
        print ('%x %s %s%s' % (i.address, i.mnemonic, i.op_str, note))


if __name__ == '__main__':
    if len (sys.argv) < 3:
        sys.exit (__doc__)
    main (sys.argv [1:])
