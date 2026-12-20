# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""Reads a NieR:Automata executable from disk, for the other scripts in this folder.

Addresses are RVAs in hex, as FAR's comments write them (exe+266010 -> 266010).  A function in .pdata
can come in pieces whose unwind info chains back to the piece the function starts with: its root.
Needs capstone (pip install capstone).
"""
import bisect, collections, os, re, struct

from capstone import Cs, CS_ARCH_X86, CS_MODE_64
from capstone.x86 import X86_OP_MEM, X86_REG_RIP, X86_GRP_JUMP, X86_GRP_BRANCH_RELATIVE


def rva_arg (text):
    """An address as given on a command line: exe+266010, 0x266010 or 266010."""
    text = text.strip ().lower ()
    for prefix in ('exe+', '0x'):
        if text.startswith (prefix):
            text = text [len (prefix):]
    return int (text, 16)


class Exe:
    def __init__ (self, path):
        self.path = path
        d = self.d = open (path, 'rb').read ()
        pe  = struct.unpack_from ('<I', d, 0x3C) [0]
        n   = struct.unpack_from ('<H', d, pe + 6) [0]
        opt = struct.unpack_from ('<H', d, pe + 20) [0]
        self.imagebase = struct.unpack_from ('<Q', d, pe + 24 + 24) [0]
        self.sections  = []                 # (name, rva, virtual size, file offset, size in the file)
        for i in range (n):
            o = pe + 24 + opt + i * 40
            vs, va, rs, raw = struct.unpack_from ('<IIII', d, o + 8)
            self.sections.append ((d [o:o + 8].rstrip (b'\0').decode (), va, vs, raw, rs))
        _, self.text_rva, _, raw, rs = self.section ('.text')
        self.text     = d [raw:raw + rs]
        self._pieces  = None
        self._callers = None
        self._owner   = None
        self._md      = {}
        self._decoded = {}

    # -- Sections ---------------------------------------------------------------------------------

    def section (self, name):
        return next (s for s in self.sections if s [0] == name)

    def section_of (self, rva):
        for name, va, vs, raw, rs in self.sections:
            if va <= rva < va + max (vs, rs):
                return name
        return None

    def off (self, rva):
        """The file offset of an RVA, or None outside the sections' data."""
        for name, va, vs, raw, rs in self.sections:
            if va <= rva < va + rs:
                return raw + rva - va
        return None

    def read (self, rva, size):
        o = self.off (rva)
        return None if o is None else self.d [o:o + size]

    def float_at (self, rva):
        b = self.read (rva, 4)
        return struct.unpack ('<f', b) [0] if b and len (b) == 4 else None

    # -- Code -------------------------------------------------------------------------------------

    def disassembler (self, detail = True, skipdata = False):
        key = (detail, skipdata)
        if key not in self._md:
            md = Cs (CS_ARCH_X86, CS_MODE_64)
            md.detail, md.skipdata = detail, skipdata
            self._md [key] = md
        return self._md [key]

    def disasm (self, begin, end, detail = True, skipdata = False):
        o = self.off (begin)
        return list (self.disassembler (detail, skipdata).disasm (self.d [o:o + (end - begin)], begin))

    def instruction_at (self, rva):
        """The instruction that covers an RVA, decoded from the start of its .pdata piece, so not
        thrown off by bytes that happen to decode from a wrong start.  Leaf functions have no .pdata:
        there, the instruction that decoding from most of 47 starts before it agrees on (or None)."""
        p = self.piece_of (rva)
        if p is None:
            o = self.off (rva)
            if o is None:
                return None
            votes, keep = collections.Counter (), {}
            for back in range (1, 48):
                for i in self.disassembler ().disasm (self.d [o - back:o + 16], rva - back):
                    if i.address <= rva < i.address + i.size:
                        votes [i.address] += 1
                        keep  [i.address]  = i
                        break
                    if i.address > rva:
                        break
            if not votes:
                return None
            a, n = votes.most_common (1) [0]
            return keep [a] if n >= 20 else None
        if p not in self._decoded:
            L = self.disasm (p [0], p [1], skipdata = True)
            self._decoded [p] = (L, [i.address for i in L])
        L, addrs = self._decoded [p]
        k = bisect.bisect_right (addrs, rva) - 1
        return L [k] if k >= 0 and L [k].address <= rva < L [k].address + L [k].size else None

    # -- Functions (.pdata) -----------------------------------------------------------------------

    def pieces (self):
        """Every .pdata entry, sorted: (begin, end, unwind info)."""
        if self._pieces is None:
            _, va, vs, raw, rs = self.section ('.pdata')
            p = []
            for k in range (0, rs - 11, 12):
                b, e, u = struct.unpack_from ('<III', self.d, raw + k)
                if b == 0:
                    break
                p.append ((b, e, u))
            p.sort ()
            self._pieces  = p
            self._starts  = [x [0] for x in p]
            self._unwind  = {b: u for b, e, u in p}
            self._of_root = collections.defaultdict (list)
            for b, e, u in p:
                self._of_root [self.root_of (b)].append ((b, e))
        return self._pieces

    def piece_of (self, rva):
        """The .pdata piece (begin, end) that holds an RVA, or None."""
        self.pieces ()
        k = bisect.bisect_right (self._starts, rva) - 1
        if k >= 0 and self._pieces [k][0] <= rva < self._pieces [k][1]:
            return self._pieces [k][:2]
        return None

    def root_of (self, begin, depth = 0):
        """The piece a function starts with, through chained unwind info (UNW_FLAG_CHAININFO)."""
        if self._pieces is None:
            self.pieces ()
        u = self._unwind.get (begin)
        o = self.off (u) if u is not None else None
        if o is None or depth > 8:
            return begin
        if (self.d [o] >> 3) & 4:
            codes  = self.d [o + 2]
            parent = struct.unpack_from ('<I', self.d, o + 4 + 2 * ((codes + 1) & ~1)) [0]
            if parent != begin:
                return self.root_of (parent, depth + 1)
        return begin

    def function_of (self, rva):
        """The root of the function that holds an RVA, or None (a leaf function has no .pdata)."""
        p = self.piece_of (rva)
        return self.root_of (p [0]) if p else None

    def pieces_of (self, root):
        """All pieces (begin, end) of the function that starts at root."""
        self.pieces ()
        return sorted (self._of_root.get (root, []))

    def function_starts (self):
        self.pieces ()
        return set (self._starts)

    # -- Calls and jumps --------------------------------------------------------------------------

    def rel32_branches (self, ops = (0xE8, 0xE9)):
        """Every call (E8) / jmp (E9) rel32 read at each byte of .text: (opcode, from, to).  Some of
        these are bytes inside other instructions; check what they land on."""
        t, va = self.text, self.text_rva
        for m in re.finditer (b'[' + b''.join (re.escape (bytes ([o])) for o in ops) + b']', t):
            k = m.start ()
            if k + 5 <= len (t):
                yield t [k], va + k, va + k + 5 + struct.unpack_from ('<i', t, k + 1) [0]

    def callers (self):
        """Function root -> roots of the functions that call or jump to its start."""
        if self._callers is None:
            starts = self.function_starts ()
            c = collections.defaultdict (set)
            for op, src, dst in self.rel32_branches ():
                if dst in starts:
                    p = self.piece_of (src)
                    if p:
                        c [dst].add (self.root_of (p [0]))
            self._callers = c
        return self._callers

    # -- Classes (RTTI) ---------------------------------------------------------------------------

    def rtti_name (self, col_rva):
        """The class name of a vtable's CompleteObjectLocator, or None."""
        co = self.off (col_rva)
        if co is None or struct.unpack_from ('<I', self.d, co) [0] != 1:
            return None
        to = self.off (struct.unpack_from ('<I', self.d, co + 12) [0] + 16)
        if to is None or self.d [to:to + 4] != b'.?AV':
            return None
        return self.d [to:self.d.index (b'\0', to)].decode (errors = 'replace') [4:-2]

    def vtable_slots (self):
        """Function -> {"Class+slot offset"} for every vtable in .rdata."""
        if self._owner is None:
            own = collections.defaultdict (set)
            _, tva, tvs, _, trs = self.section ('.text')
            for name, va, vs, raw, rs in self.sections:
                if name != '.rdata':
                    continue
                for k in range (0, rs - 16, 8):
                    q = struct.unpack_from ('<Q', self.d, raw + k) [0] - self.imagebase
                    if q < 0 or self.section_of (q) != '.rdata':
                        continue
                    cls = self.rtti_name (q)
                    if cls is None:
                        continue
                    s = 0
                    while raw + k + 16 + s * 8 <= raw + rs:
                        p = struct.unpack_from ('<Q', self.d, raw + k + 8 + s * 8) [0] - self.imagebase
                        if not (tva <= p < tva + trs):
                            break
                        own [p].add ('%s+%X' % (cls, s * 8))
                        s += 1
            self._owner = own
        return self._owner

    def owners (self, root, depth = 4):
        """The vtable slots that reach a function, by calls and jumps up to depth levels up: the
        nearest level that has any, and that level (-1: none)."""
        own, callers = self.vtable_slots (), self.callers ()
        seen, front = {root}, [root]
        for level in range (depth + 1):
            found = sorted (s for g in front for s in own.get (g, ()))
            if found:
                return found, level
            nxt = []
            for g in front:
                for c in callers.get (g, ()):
                    if c not in seen:
                        seen.add (c)
                        nxt.append (c)
            front = nxt
        return [], -1


# -- The game's vector helpers (2021+ builds) ------------------------------------------------------

#   Small functions on 16-byte vectors (rcx = result, rdx and r8 = inputs), each once in .text of
#     every 2021+ build, at a 16-byte boundary.  The 2017 builds inline them.
VECTOR_HELPERS = {
    'add':   '0F 10 02 41 0F 58 00 0F 11 01 C3',                                # rcx = rdx + r8
    'sub':   '0F 10 02 41 0F 5C 00 0F 11 01 C3',                                # rcx = rdx - r8
    'scale': '0F 28 C2 0F C6 C0 00 0F 59 02 0F 11 01 C3',                       # rcx = rdx * xmm2
    'madd':  '0F 28 C3 0F C6 C0 00 41 0F 59 00 0F 58 02 0F 11 01 C3',          # rcx = rdx + r8 * xmm3
    'lerp':  '41 0F 10 10 0F 28 C3 0F 5C 12 0F C6 C0 00 0F 59 D0 0F 58 12 0F 11 11 C3',
}                                                                               # rcx = rdx + (r8 - rdx) * xmm3

def vector_helpers (exe):
    """Name -> RVA of each vector helper; SystemExit if one is missing or not unique."""
    out = {}
    for name, pattern in VECTOR_HELPERS.items ():
        hits = [a for a in find_pattern (exe, pattern) if a % 16 == 0]
        if len (hits) != 1:
            raise SystemExit ('%s: the vector helper "%s" is there %d times, not once' % (exe.path, name, len (hits)))
        out [name] = hits [0]
    return out


# -- FAR's byte patterns ---------------------------------------------------------------------------

def pattern_regex (pattern):
    """A FAR pattern ("F3 0F 10 15 ?? ?? ?? ??", or a list of its tokens) as a regex over bytes."""
    tokens = pattern.split () if isinstance (pattern, str) else pattern
    return re.compile (b''.join (b'.' if t == '??' else re.escape (bytes ([int (t, 16)])) for t in tokens), re.S)

def find_pattern (exe, pattern):
    """RVAs of the matches in .text (as FAR searches: not overlapping)."""
    return [exe.text_rva + m.start () for m in pattern_regex (pattern).finditer (exe.text)]

def wildcard_tokens (insn):
    """An instruction's bytes as pattern tokens, with what moves between builds left open: the
    targets of relative calls, jumps and branches, and rip-relative displacements."""
    b = list (insn.bytes)
    wild = [False] * len (b)
    if insn.mnemonic in ('call', 'jmp') and b [0] in (0xE8, 0xE9):
        wild [1:5] = [True] * 4
    elif insn.group (X86_GRP_JUMP) or insn.group (X86_GRP_BRANCH_RELATIVE):
        n = 4 if len (b) >= 5 and b [0] in (0x0F, 0xE9) else 1
        for k in range (len (b) - n, len (b)):
            wild [k] = True
    for op in insn.operands:
        if op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP:
            for k in range (insn.disp_offset, insn.disp_offset + 4):
                wild [k] = True
    return ['??' if wild [k] else '%02X' % b [k] for k in range (len (b))]


# -- The builds to check patterns against ----------------------------------------------------------

def builds (folder = None, since = 2021):
    """(name, path) of every NieRAutomata.exe and NieRAutomataCompat.exe one folder below `folder`
    (default: the NIER_EXECUTABLES environment variable) whose folder name starts with a year from
    `since` on.  A copy named <exe>.unpacked.exe next to a packed one is read instead.  The name is
    the folder's, with /Compat for NieRAutomataCompat.exe."""
    folder = folder or os.environ.get ('NIER_EXECUTABLES')
    if not folder:
        raise SystemExit ('Give --builds <folder> or set NIER_EXECUTABLES (see README.md)')
    out = []
    for sub in sorted (os.listdir (folder)):
        m = re.match (r'(\d{4})', sub)
        if not m or int (m.group (1)) < since:
            continue
        for exe in ('NieRAutomata.exe', 'NieRAutomataCompat.exe'):
            p = os.path.join (folder, sub, exe)
            if os.path.exists (p + '.unpacked.exe'):
                p += '.unpacked.exe'
            elif not os.path.exists (p):
                continue
            out.append ((sub + ('/Compat' if 'Compat' in exe else ''), p))
    return out
