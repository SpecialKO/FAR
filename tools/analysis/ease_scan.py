# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""ease_scan.py <exe> <out.tsv>

Finds the eases that move a point a fixed share of the way each time they run: per frame in most of
the game's code, so above 60 FPS they move faster.  FAR's rate_share fix (fps_fixes.cpp) makes that
share 1 - (1 - share)^step.  It looks at every call of the game's vector helpers (nierexe.py) in
these forms, rcx being where the result goes:

  lerp            lerp (rcx = rdx + (r8 - rdx) * xmm3) with rcx == rdx (or rcx == r8: share 1 - t)
  sub-scale-add   sub (rcx = rdx - r8) -> scale (* xmm2) -> add, the add's rcx == rdx == the sub's r8;
                    also when the scale jumps to an add that another path shares
  sub-madd        sub -> madd (rcx = rdx + r8 * xmm3) with rcx == rdx == the sub's r8

<out.tsv>: the eases whose share is one constant (followed back through register moves in the
function), with the classes whose vtables reach the function (up to 4 calls up).
<out>_computed.tsv: the others, with every value that can reach the share (walking back along
jumps): X: marks one that is not a constant.  A choice of constants (say 0.02 or 1) is fixed the same
way; a share read from a field or worked out each frame needs a closer look, since some are per
second already.

Run on the Steam hotfix exe this takes a few minutes; patterns for the hits: ease_patterns.py.
"""
import collections, struct, sys

from capstone.x86 import X86_OP_MEM, X86_OP_REG, X86_REG_RIP

from nierexe import Exe, vector_helpers

VOLATILE = {'rax', 'rcx', 'rdx', 'r8', 'r9', 'r10', 'r11'}


def main (exe_path, out_path):
    exe = Exe (exe_path)
    H   = vector_helpers (exe)
    md  = exe.disassembler ()
    call_of = {a: '0x%x' % a for a in H.values ()}            # how capstone writes a call to it

    sites = collections.defaultdict (list)
    for op, src, dst in exe.rel32_branches ((0xE8,)):
        if dst in call_of:
            sites [dst].append (src)

    cache = {}
    def insns (piece):
        if piece not in cache:
            b, e = piece
            r = exe.root_of (b)
            if 0 < b - r < 0x4000:          # a piece: from where its function starts
                b = r
            cache [piece] = exe.disasm (b, e)
        return cache [piece]

    def reg_name (r):
        return md.reg_name (r)

    def writes (ins, r):
        if not ins.operands:
            return False
        o = ins.operands [0]
        return o.type == X86_OP_REG and reg_name (o.reg) == r and ins.mnemonic not in ('cmp', 'test', 'comiss', 'ucomiss', 'push')

    def src_of (L, idx, r, depth = 0):
        """Where register r got its value before L[idx]: ('const', value), ('computed', instruction),
        ('addr', operand), ('reg', register), ('clobbered' / 'none' / 'other', ...)."""
        xmm = r.startswith ('xmm')
        kept = (xmm and int (r [3:]) >= 6) or r in ('rbx', 'rsi', 'rdi', 'rbp', 'r12', 'r13', 'r14', 'r15')
        for j in range (idx - 1, -1 if kept else max (idx - 120, -1), -1):
            ins = L [j]
            if ins.mnemonic == 'call':
                if (xmm and int (r [3:]) < 6) or (not xmm and r in VOLATILE):
                    return ('clobbered', None)
                continue
            if writes (ins, r):
                if len (ins.operands) < 2:
                    return ('?' + ins.mnemonic, None)
                s = ins.operands [1]
                if xmm:
                    if ins.mnemonic in ('movss', 'movaps', 'movups') and s.type == X86_OP_MEM and s.mem.base == X86_REG_RIP:
                        return ('const', exe.float_at (ins.address + ins.size + s.mem.disp))
                    if ins.mnemonic in ('movss', 'movaps') and s.type == X86_OP_REG and depth < 6:
                        return src_of (L, j, reg_name (s.reg), depth + 1)
                    if ins.mnemonic == 'xorps' and s.type == X86_OP_REG and reg_name (s.reg) == r:
                        return ('const', 0.0)
                    return ('computed', '%s %s' % (ins.mnemonic, ins.op_str))
                if ins.mnemonic == 'lea':
                    return ('addr', ins.op_str.split (', ', 1) [1])
                if ins.mnemonic == 'mov' and s.type == X86_OP_REG and depth < 6:
                    rr = reg_name (s.reg)
                    k = src_of (L, j, rr, depth + 1)
                    return k if k [0] == 'addr' else ('reg', rr)
                return ('other', ins.op_str)
        return ('none', None)

    def idx_of (L, a):
        for i, ins in enumerate (L):
            if ins.address == a:
                return i
        return None

    def share_ok (k):
        return k [0] == 'const' and k [1] is not None and 0.0 < k [1] < 1.0

    def call_near (L, a, b, helper):
        return next ((j for j in range (a, b, 1 if b > a else -1) if 0 <= j < len (L) and
                      L [j].mnemonic == 'call' and L [j].op_str == call_of [H [helper]]), None)

    rows, comp, jumped, computed = [], [], [], 0

    for s in sites [H ['lerp']]:
        f = exe.piece_of (s)
        if not f:
            continue
        L = insns (f); i = idx_of (L, s)
        if i is None:
            continue
        t = src_of (L, i, 'xmm3')
        rc, rd, r8 = src_of (L, i, 'rcx'), src_of (L, i, 'rdx'), src_of (L, i, 'r8')
        if rc [0] in ('none', 'clobbered', 'other'):
            continue
        if   rc == rd: form = 'lerp'
        elif rc == r8: form = 'lerp (1-t)'
        else:          continue
        if not share_ok (t):
            comp.append ((s, form, 'xmm3', f, rc [1]))
        if t [0] == 'computed':
            computed += 1
        elif share_ok (t):
            rows.append ((s, form, t [1] if form == 'lerp' else 1 - t [1], f [0], rc [1]))

    for s in sites [H ['scale']]:
        f = exe.piece_of (s)
        if not f:
            continue
        L = insns (f); i = idx_of (L, s)
        if i is None:
            continue
        k = src_of (L, i, 'xmm2')
        tmp_in, tmp_out = src_of (L, i, 'rdx'), src_of (L, i, 'rcx')
        sub = call_near (L, i - 1, max (i - 12, -1), 'sub')
        if sub is None:
            continue
        a_sub, s_out = src_of (L, sub, 'r8'), src_of (L, sub, 'rcx')

        def tail_ok (L2, i2):
            add = call_near (L2, i2 + 1, min (i2 + 12, len (L2)), 'add')
            if add is None:
                return None
            ad, asrc, ar8 = src_of (L2, add, 'rcx'), src_of (L2, add, 'rdx'), src_of (L2, add, 'r8')
            return ad if (ad == asrc == a_sub and s_out == tmp_in and ar8 == tmp_out) else None

        ad = tail_ok (L, i)
        if ad is None:      # the add shared with another path: an unconditional jmp right after the scale
            jj = next ((j for j in range (i + 1, min (i + 5, len (L))) if L [j].mnemonic == 'jmp'), None)
            if jj is not None and L [jj].op_str.startswith ('0x'):
                tj = idx_of (L, int (L [jj].op_str, 16))
                if tj is not None and tj > jj:
                    ad = tail_ok (L [:jj] + L [tj:], i)
                    if ad is not None:
                        jumped.append (s)
        if ad is None:
            continue
        if not share_ok (k):
            comp.append ((s, 'sub-scale-add', 'xmm2', f, ad [1]))
        if k [0] == 'computed':
            computed += 1
        elif share_ok (k):
            rows.append ((s, 'sub-scale-add', k [1], f [0], ad [1]))

    for s in sites [H ['madd']]:
        f = exe.piece_of (s)
        if not f:
            continue
        L = insns (f); i = idx_of (L, s)
        if i is None:
            continue
        k = src_of (L, i, 'xmm3')
        rc, rd, r8 = src_of (L, i, 'rcx'), src_of (L, i, 'rdx'), src_of (L, i, 'r8')
        sub = call_near (L, i - 1, max (i - 14, -1), 'sub')
        if sub is None or rc != rd or src_of (L, sub, 'r8') != rc or src_of (L, sub, 'rcx') != r8:
            continue
        if not share_ok (k):
            comp.append ((s, 'sub-madd', 'xmm3', f, rc [1]))
        if k [0] == 'computed':
            computed += 1
        elif share_ok (k):
            rows.append ((s, 'sub-madd', k [1], f [0], rc [1]))

    with open (out_path, 'w') as o:
        o.write ('call\tform\tshare\tfunction\teased\tdepth\towners\n')
        for s, form, k, f, what in sorted (rows):
            r = exe.root_of (f)
            ow, lvl = exe.owners (r)
            o.write ('%X\t%s\t%.4g\t%X\t%s\t%d\t%s\n' % (s, form, k, r, what, lvl, ' '.join (ow [:6]) + (' ...' if len (ow) > 6 else '')))

    # Shares that are not one constant: the values that reach the use, walking back along jumps
    def reach (L, i0, r0):
        idx = {ins.address: k for k, ins in enumerate (L)}
        landing = collections.defaultdict (list)
        for k, ins in enumerate (L):
            if ins.mnemonic.startswith ('j') and ins.op_str.startswith ('0x'):
                t = int (ins.op_str, 16)
                if t in idx:
                    landing [idx [t]].append (k)
        out, seen, stack = set (), set (), [(i0 - 1, r0, 0)]
        while stack:
            k, r, dep = stack.pop ()
            while k >= 0:
                if (k, r) in seen:
                    break
                seen.add ((k, r))
                ins = L [k]
                for j in landing.get (k + 1, []):         # jumps that land right after this instruction
                    stack.append ((j, r, dep))
                if ins.mnemonic == 'call' and int (r [3:]) < 6:
                    out.add ('X:call')
                    break
                if writes (ins, r):
                    src = ins.operands [1] if len (ins.operands) > 1 else None
                    if ins.mnemonic in ('movss', 'movaps', 'movups') and src is not None and src.type == X86_OP_MEM and src.mem.base == X86_REG_RIP:
                        v = exe.float_at (ins.address + ins.size + src.mem.disp)
                        out.add ('%.4g' % v if v is not None else 'X:rip')
                    elif ins.mnemonic in ('movss', 'movaps') and src is not None and src.type == X86_OP_REG and dep < 6:
                        stack.append ((k - 1, reg_name (src.reg), dep + 1))
                    elif ins.mnemonic == 'xorps' and src is not None and src.type == X86_OP_REG and reg_name (src.reg) == r:
                        out.add ('0')
                    else:
                        out.add ('X:%s %s' % (ins.mnemonic, ins.op_str.replace (' ', '')))
                    break
                if k - 1 >= 0 and L [k - 1].mnemonic in ('jmp', 'ret'):   # nothing falls through into k
                    break
                k -= 1
            else:
                out.add ('X:start')
        return out

    with open (out_path.replace ('.tsv', '') + '_computed.tsv', 'w') as o:
        o.write ('call\tform\tshare set at\tshare set by\tshare values\teased\towners\n')
        for s, form, reg, f, what in sorted (comp):
            L = insns (f); i = idx_of (L, s)
            j = next ((j for j in range (i - 1, max (i - 12, -1), -1) if writes (L [j], reg)), None)
            site = L [j] if j is not None else None
            vals = reach (L, i, reg)
            ow, lvl = exe.owners (exe.root_of (f [0]))
            o.write ('%X\t%s\t%X\t%s\t%s\t%s\t%s\n' % (s, form, site.address if site else 0,
                     ('%s %s' % (site.mnemonic, site.op_str)) if site else '-', ' '.join (sorted (vals)), what, ' '.join (ow [:4])))

    print ('helpers: ' + ', '.join ('%s %X' % kv for kv in H.items ()))
    print ('found past a jmp: ' + (' '.join ('%X' % x for x in jumped) or '-'))
    print ('helper calls: lerp %d, scale %d, madd %d; fixed-share eases %d, computed shares %d' % (
           len (sites [H ['lerp']]), len (sites [H ['scale']]), len (sites [H ['madd']]), len (rows), computed))


if __name__ == '__main__':
    if len (sys.argv) != 3:
        sys.exit (__doc__)
    main (sys.argv [1], sys.argv [2])
