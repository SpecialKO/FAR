# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""Translate an SM5 pixel shader disassembly (fxc /dumpbin) into equivalent HLSL, line by line.

Covers the instructions the NieR:Automata water shader uses. Registers become float4 variables;
integer and bitwise instructions reinterpret them with asint/asuint, as the hardware does.
"""
import re, sys

COMP = 'xyzw'

def split_operands(s):
    out, depth, cur = [], 0, ''
    for ch in s:
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth -= 1
        if ch == ',' and depth == 0:
            out.append(cur.strip()); cur = ''
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out

class Operand:
    def __init__(self, text):
        t = text.strip()
        self.neg = t.startswith('-')
        if self.neg: t = t[1:]
        self.abs = t.startswith('|') and t.endswith('|')
        if self.abs: t = t[1:-1]
        self.lit = None
        m = re.fullmatch(r'l\((.*)\)', t)
        if m:
            self.lit = [v.strip() for v in m.group(1).split(',')]
            self.name, self.swz = None, None
            return
        m = re.fullmatch(r'([a-z]+\d*(?:\[\d+\])?)(?:\.([xyzw]+))?', t)
        if not m:
            raise ValueError(f"operand {text!r}")
        self.name, self.swz = m.group(1), m.group(2) or 'xyzw'

    def comps(self, positions):
        """Swizzle for the given destination component positions."""
        return ''.join(self.swz[p] if p < len(self.swz) else self.swz[-1] for p in positions)

def lit_value(v, as_int):
    if as_int:
        return str(int(v, 16)) if v.lower().startswith('0x') else str(int(float(v)))
    f = float.fromhex(v) if v.lower().startswith('0x') else float(v)
    return repr(f) if 'e' not in repr(f) else f"{f:.9e}"

def src(op, positions, kind='f'):
    """HLSL expression for operand op over destination positions; kind f (float), i (int), u (uint)."""
    n = len(positions)
    if op.lit is not None:
        vals = [op.lit[p] if len(op.lit) > 1 else op.lit[0] for p in positions]
        if kind == 'f':
            vals = [lit_value(v, False) for v in vals]
            ty = 'float'
        else:
            vals = [lit_value(v, True) for v in vals]
            ty = 'int' if kind == 'i' else 'uint'
            if kind == 'u':
                vals = [str(int(v) & 0xFFFFFFFF) + 'u' for v in vals]
        e = vals[0] if n == 1 else f"{ty}{n}({', '.join(vals)})"
    else:
        e = f"{op.name}.{op.comps(positions)}"
        if kind == 'i': e = f"asint({e})"
        if kind == 'u': e = f"asuint({e})"
    if op.abs: e = f"abs({e})"
    if op.neg: e = f"(-{e})"
    return e

def dest_positions(op):
    return [COMP.index(c) for c in op.swz]

def fmt_dst(op):
    return f"{op.name}.{op.swz}"

FLOAT_BIN = {'add': '({0} + {1})', 'mul': '({0} * {1})', 'div': '({0} / {1})',
             'min': 'min({0}, {1})', 'max': 'max({0}, {1})'}
FLOAT_UN  = {'mov': '{0}', 'log': 'log2({0})', 'exp': 'exp2({0})', 'sqrt': 'sqrt({0})',
             'rsq': 'rsqrt({0})', 'frc': 'frac({0})', 'round_ni': 'floor({0})'}
FCMP = {'ne': '!=', 'eq': '==', 'lt': '<', 'ge': '>='}
ICMP = {'ine': '!=', 'ieq': '==', 'ilt': '<', 'ige': '>='}

def translate(lines, resources, fix_hook=None):
    out, indent = [], 1
    def emit(s): out.append('  ' * indent + s)
    for raw in lines:
        line = raw.strip()
        if not line or line.startswith('//') or line.startswith('dcl_') or line.startswith('ps_5_0'):
            continue
        if fix_hook:
            replaced = fix_hook(line)
            if replaced is not None:
                for l in replaced: emit(l)
                continue
        m = re.match(r'([a-z_0-9]+)((?:\([^)]*\))*)\s*(.*)', line)
        op, extra, rest = m.group(1), m.group(2), m.group(3)
        sat = op.endswith('_sat')
        if sat: op = op[:-4]
        ops = [Operand(o) for o in split_operands(rest)] if rest else []
        wrap = (lambda e: f"saturate({e})") if sat else (lambda e: e)

        if op == 'ret':
            emit('return o0;'); continue
        if op == 'if_nz':
            emit(f"if (asuint({src(ops[0], [0])}) != 0) {{"); indent += 1; continue
        if op == 'if_z':
            emit(f"if (asuint({src(ops[0], [0])}) == 0) {{"); indent += 1; continue
        if op == 'else':
            indent -= 1; emit('} else {'); indent += 1; continue
        if op == 'endif':
            indent -= 1; emit('}'); continue
        if op == 'loop':
            emit('[loop] while (true) {'); indent += 1; continue
        if op == 'endloop':
            indent -= 1; emit('}'); continue
        if op == 'breakc_nz':
            emit(f"if (asuint({src(ops[0], [0])}) != 0) break;"); continue
        if op == 'continue':
            emit('continue;'); continue
        if op == 'discard_nz':
            emit(f"if (asuint({src(ops[0], [0], 'u')}) != 0) discard;" if ops[0].lit is None else 'discard;'); continue

        d = ops[0]; pos = dest_positions(d)
        if op in FLOAT_BIN:
            emit(f"{fmt_dst(d)} = {wrap(FLOAT_BIN[op].format(src(ops[1], pos), src(ops[2], pos)))};")
        elif op in FLOAT_UN:
            emit(f"{fmt_dst(d)} = {wrap(FLOAT_UN[op].format(src(ops[1], pos)))};")
        elif op == 'mad':
            emit(f"{fmt_dst(d)} = {wrap(f'({src(ops[1], pos)} * {src(ops[2], pos)} + {src(ops[3], pos)})')};")
        elif op in ('dp2', 'dp3', 'dp4'):
            n = int(op[2]); p = list(range(n))
            emit(f"{fmt_dst(d)} = {wrap(f'dot({src(ops[1], p)}, {src(ops[2], p)})')};")
        elif op in FCMP:
            emit(f"{fmt_dst(d)} = asfloat(({src(ops[1], pos)} {FCMP[op]} {src(ops[2], pos)}) ? 0xFFFFFFFFu : 0u);")
        elif op in ICMP:
            emit(f"{fmt_dst(d)} = asfloat(({src(ops[1], pos, 'i')} {ICMP[op]} {src(ops[2], pos, 'i')}) ? 0xFFFFFFFFu : 0u);")
        elif op == 'and':
            emit(f"{fmt_dst(d)} = asfloat({src(ops[1], pos, 'u')} & {src(ops[2], pos, 'u')});")
        elif op == 'iadd':
            emit(f"{fmt_dst(d)} = asfloat({src(ops[1], pos, 'i')} + {src(ops[2], pos, 'i')});")
        elif op == 'imad':
            emit(f"{fmt_dst(d)} = asfloat({src(ops[1], pos, 'i')} * {src(ops[2], pos, 'i')} + {src(ops[3], pos, 'i')});")
        elif op == 'ftou':
            n = len(pos); ty = 'uint' if n == 1 else f"uint{n}"
            emit(f"{fmt_dst(d)} = asfloat(({ty}){src(ops[1], pos)});")
        elif op == 'utof':
            n = len(pos); ty = 'float' if n == 1 else f"float{n}"
            emit(f"{fmt_dst(d)} = ({ty}){src(ops[1], pos, 'u')};")
        elif op == 'movc':
            emit(f"{fmt_dst(d)} = (asuint({src(ops[1], pos)}) != 0) ? {src(ops[2], pos)} : {src(ops[3], pos)};")
        elif op in ('sample_indexable', 'sample_l_indexable'):
            kind = re.match(r'\((\w+)\)', extra).group(1)
            ncoord = {'texture2d': 2, 'texturecube': 3, 'texturecubearray': 4}[kind]
            coord = src(ops[1], list(range(ncoord)))
            tex, smp = ops[2], ops[3]
            call = f"{tex.name}.Sample({smp.name}, {coord})" if op == 'sample_indexable' else \
                   f"{tex.name}.SampleLevel({smp.name}, {coord}, {src(ops[4], [0])})"
            emit(f"{fmt_dst(d)} = {call}.{tex.comps(pos)};")
        elif op == 'ld_structured_indexable':
            idx = f"asuint({src(ops[1], [0])})" if ops[1].lit is None else lit_value(ops[1].lit[0], True)
            off = int(lit_value(ops[2].lit[0], True)) // 4
            res = ops[3]
            for c in d.swz:
                k = COMP.index(res.swz[COMP.index(c)])
                emit(f"{d.name}.{c} = asfloat({res.name}[{idx}].d[{off + k}]);")
        elif op == 'bufinfo_indexable':
            res = ops[1]
            emit(f"{{ uint n_, s_; {res.name}.GetDimensions(n_, s_); {fmt_dst(d)} = asfloat(n_); }}")
        else:
            raise ValueError(f"unhandled: {line}")
    return out

if __name__ == '__main__':
    asm = open(sys.argv[1]).read().splitlines()
    print('\n'.join(translate(asm, None)))
