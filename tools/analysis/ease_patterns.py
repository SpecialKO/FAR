# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""ease_patterns.py <sites> <out.tsv> [--base <build>] [--builds <folder>]

Makes a FAR pattern for each fixed-share ease and counts it in every 2021+ build.

<sites>: a file with a helper call's RVA first on each line (ease_scan.py's TSV works; # starts a
comment) and anything after it kept as a note.  The pattern starts at the instruction that loads the
share (movss xmmN, [rip+...] or movaps xmmN, xmmK), runs past the call until it is unique in the base
build, and starts up to 24 bytes earlier if it still is not.  rate_share entries replace the share
load and the bytes after it up to at least 5.

<out.tsv> columns: call, share load, bytes to replace (len), bytes before the share load (offset),
pattern, matches per build, share load, note.  Every build should say 1; where the Compat exe says
0, make the pattern from it (--base 2026_Steam_hotfix/Compat) and give it to the entry as the other
pattern.  Then check jumps_into.py.
"""
import argparse, re

from capstone.x86 import X86_GRP_JUMP

from nierexe import Exe, builds, find_pattern, rva_arg, vector_helpers, wildcard_tokens


def main ():
    ap = argparse.ArgumentParser (description = __doc__, formatter_class = argparse.RawDescriptionHelpFormatter)
    ap.add_argument ('sites')
    ap.add_argument ('out')
    ap.add_argument ('--base',   default = '2026_Steam_hotfix', help = 'the build the RVAs are from (a name builds() gives)')
    ap.add_argument ('--builds', help = 'the folder of builds (default: NIER_EXECUTABLES)')
    a = ap.parse_args ()

    all_builds = builds (a.builds)
    names = dict (all_builds)
    if a.base not in names:
        raise SystemExit ('No build %s; there are: %s' % (a.base, ', '.join (n for n, p in all_builds)))
    base   = Exe (names [a.base])
    others = [(n, Exe (p)) for n, p in all_builds if n != a.base]
    H      = vector_helpers (base)
    xmm3   = {'0x%x' % H ['lerp'], '0x%x' % H ['madd']}       # the share's register: xmm3 for these, else xmm2

    out = open (a.out, 'w')
    out.write ('call\tsite\tlen\toffset\tpattern\tmatches\tshare load\tnote\n')
    for line in open (a.sites):
        line = line.split ('#', 1) [0].strip ()
        if not line or line.startswith ('call'):
            continue
        fields = line.split ()
        call, note = rva_arg (fields [0]), ' '.join (fields [1:])
        piece = base.piece_of (call)
        if piece is None:
            print ('%X: not in a function' % call); continue
        ins = base.disasm (piece [0], min (piece [1], call + 0x60))
        k = next ((j for j, i in enumerate (ins) if i.address == call), None)
        if k is None:
            print ('%X: not on an instruction' % call); continue
        reg = 'xmm3' if ins [k].op_str in xmm3 else 'xmm2'

        s = None                            # the share load: the last write of the register before the call
        for j in range (k - 1, max (k - 12, -1), -1):
            i = ins [j]
            if i.op_str.startswith (reg + ','):
                s = j; break
            if i.mnemonic in ('call', 'ret', 'jmp') or i.group (X86_GRP_JUMP):
                break
        if s is None:
            print ('%X: no share load' % call); continue
        si = ins [s]
        if not ((si.mnemonic == 'movss' and 'rip' in si.op_str) or (si.mnemonic == 'movaps' and re.match (r'xmm\d+, xmm\d+$', si.op_str))):
            print ('%X: share from %s %s' % (call, si.mnemonic, si.op_str)); continue

        ln, j = 0, s                        # bytes to replace: whole instructions, at least 5, none after the load rip-relative or a branch
        while ln < 5:
            i = ins [j]
            if j > s and ('rip' in i.op_str or i.mnemonic == 'call' or i.group (X86_GRP_JUMP)):
                ln = -1; break
            ln += i.size; j += 1
        if ln < 0:
            print ('%X: too little room after the share load %s' % (call, si.op_str)); continue

        toks, j = [], s
        while j < len (ins):
            toks += wildcard_tokens (ins [j]); j += 1
            if ins [j - 1].address >= call and len (toks) >= 20 and len (find_pattern (base, toks)) <= 1:
                break
        pre, jb = 0, s
        while len (find_pattern (base, toks)) > 1 and jb > 0 and pre < 24:
            jb -= 1
            w = wildcard_tokens (ins [jb])
            toks = w + toks; pre += len (w)

        counts = ['%s=%d' % (a.base, len (find_pattern (base, toks)))] + ['%s=%d' % (n, len (find_pattern (e, toks))) for n, e in others]
        out.write ('%X\t%X\t%d\t%d\t%s\t%s\t%s\t%s\n' % (call, si.address, ln, pre, ' '.join (toks), ' '.join (counts), '%s %s' % (si.mnemonic, si.op_str), note))
        print ('%X site %X len %d offset %d  %s  %s' % (call, si.address, ln, pre, ' '.join (counts), note [:40]))


if __name__ == '__main__':
    main ()
