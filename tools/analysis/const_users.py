# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""const_users.py <exe> <float>... [--in <rva>]

Every instruction that reads one of these float constants rip-relative (movss xmm0, [rip+...] = 0.05),
with the function it is in.  --in keeps those in one function.  Finds the constants in .rdata and
.data first, then the instructions whose displacement points at one.  Needs numpy.
"""
import sys

import numpy as np
from capstone.x86 import X86_OP_MEM, X86_REG_RIP

from nierexe import Exe, rva_arg


def main (args):
    only = None
    if '--in' in args:
        k = args.index ('--in')
        only, args = rva_arg (args [k + 1]), args [:k] + args [k + 2:]
    exe    = Exe (args [0])
    values = [float (x) for x in args [1:]]
    if only is not None:
        only = exe.function_of (only)

    where = {}                                       # RVA -> the value there
    for name, va, vs, raw, rs in exe.sections:
        if name not in ('.rdata', '.data'):
            continue
        f = np.frombuffer (exe.d, dtype = '<f4', count = rs // 4, offset = raw)
        for v in values:
            for i in np.nonzero (np.isclose (f, v, rtol = 1e-6, atol = 1e-12)) [0]:
                where [va + 4 * int (i)] = v

    t, va = exe.text, exe.text_rva
    n     = len (t) - 3
    disp  = np.ndarray (shape = (n,), dtype = '<i4', buffer = t, strides = (1,)).astype (np.int64)
    tgt   = va + np.arange (n, dtype = np.int64) + 4 + disp          # where it points if the instruction ends after it
    for k in np.nonzero (np.isin (tgt, np.array (sorted (where), dtype = np.int64))) [0]:
        k   = int (k)
        ins = exe.instruction_at (va + k)
        if ins is None or ins.address + ins.size != va + k + 4:
            continue
        try:
            if not any (o.type == X86_OP_MEM and o.mem.base == X86_REG_RIP for o in ins.operands):
                continue
        except Exception:               # data inside the function
            continue
        root = exe.function_of (ins.address)
        if only is None or root == only:
            print ('%x %s %s  ; %g, in %s' % (ins.address, ins.mnemonic, ins.op_str, where [int (tgt [k])],
                   '%X' % root if root is not None else 'a leaf function'))


if __name__ == '__main__':
    if len (sys.argv) < 3:
        sys.exit (__doc__)
    main (sys.argv [1:])
