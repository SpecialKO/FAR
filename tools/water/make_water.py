# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""Generate src\\water.inl: HLSL for NieR:Automata's water pixel shader 57fa1827, with FAR's fix.

  make_water.py <57fa1827.asm> [orig|fixed]      (default: fixed)

The water refracts the scene behind it, splitting colour: it reads red, green and blue from the
scene copy at screen UV + offset * (1 + k), * 1 and * (1 - k), k up to 0.1. Objects drawn see-through
by leaving out pixels in a 2x2 pattern (the fishing chair) put white next to the riverbed at every
other pixel, so the three reads land on different parts of the pattern: pink, red, blue and green
speckles that move with the waves.

FAR's version averages each channel over the 2x2 texels around its UV (one Gather each), so all
three see the same; and it depth-tests red's and blue's UVs as the game does green's, so they do not
read objects in front of the water.

Getting the disassembly, from a game running with Special K:
  python find_dxbc.py <pid> 57fa1827 <folder>          (writes 57fa1827.cso)
  fxc /nologo /dumpbin /Fc 57fa1827.asm 57fa1827.cso   (Windows SDK)
orig generates the game's shader unchanged, to check the translation against the game's output.
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from asm2hlsl import translate

HEADER = r'''
cbuffer CB0  : register (b0)  { float4 cb0  [2];  }
cbuffer CB1  : register (b1)  { float4 cb1  [14]; }
cbuffer CB2  : register (b2)  { float4 cb2  [8];  }
cbuffer CB3  : register (b3)  { float4 cb3  [6];  }
cbuffer CB4  : register (b4)  { float4 cb4  [1];  }
cbuffer CB6  : register (b6)  { float4 cb6  [4];  }
cbuffer CB8  : register (b8)  { float4 cb8  [1];  }
cbuffer CB12 : register (b12) { float4 cb12 [1];  }
cbuffer CB13 : register (b13) { float4 cb13 [2];  }

SamplerState s0  : register (s0);   SamplerState s1  : register (s1);
SamplerState s3  : register (s3);   SamplerState s4  : register (s4);
SamplerState s5  : register (s5);   SamplerState s6  : register (s6);
SamplerState s7  : register (s7);   SamplerState s8  : register (s8);
SamplerState s9  : register (s9);   SamplerState s10 : register (s10);
SamplerState s12 : register (s12);  SamplerState s13 : register (s13);

Texture2D <float4>        t0  : register (t0);
Texture2D <float4>        t1  : register (t1);
Texture2D <float4>        t3  : register (t3);
Texture2D <float4>        t4  : register (t4);
Texture2D <float4>        t5  : register (t5);
Texture2D <float4>        t6  : register (t6);
TextureCube <float4>      t8  : register (t8);
Texture2D <float4>        t9  : register (t9);
Texture2D <float4>        t10 : register (t10);
TextureCube <float4>      t12 : register (t12);
Texture2D <float4>        t13 : register (t13);
TextureCubeArray <float4> t18 : register (t18);
TextureCube <float4>      t19 : register (t19);

struct S48 { uint d [12]; };   // sPointLight
struct S4  { uint d [1];  };   // light index
struct S32 { uint d [8];  };   // sCubeParamOutput

StructuredBuffer <S48> t20 : register (t20);
StructuredBuffer <S4>  t21 : register (t21);
StructuredBuffer <S32> t25 : register (t25);

struct PS_IN
{
  sample float4 v0 : SV_POSITION;
  sample float4 v1 : COLOR0;
  sample float4 v2 : TEXCOORD0;
  sample float4 v3 : TEXCOORD1;
  sample float4 v4 : TEXCOORD2;
  sample float4 v5 : TEXCOORD3;
  sample float4 v6 : TEXCOORD4;
  sample float4 v7 : TEXCOORD5;
  sample float4 v8 : TEXCOORD6;
};

float4 main (PS_IN IN) : SV_Target
{
  float4 v0 = IN.v0, v1 = IN.v1, v2 = IN.v2, v3 = IN.v3, v4 = IN.v4,
         v5 = IN.v5, v6 = IN.v6, v7 = IN.v7, v8 = IN.v8;
  float4 o0 = 0;
  float4 r0 = 0, r1 = 0, r2 = 0, r3 = 0, r4 = 0, r5 = 0, r6 = 0, r7 = 0, r8 = 0,
         r9 = 0, r10 = 0, r11 = 0, r12 = 0, r13 = 0, r14 = 0, r15 = 0, r16 = 0, r17 = 0;
'''

R_AT = 'sample_indexable(texture2d)(float,float,float,float) r2.y, r2.yzyy, t13.wxyz, s13'
G_AT = 'sample_indexable(texture2d)(float,float,float,float) r2.z, r6.xyxx, t13.wxyz, s13'
B_AT = 'sample_indexable(texture2d)(float,float,float,float) r2.w, r1.xyxx, t13.wxyz, s13'

# At R_AT:  r0.xy screen UV,  r1.xy refraction offset (zeroed where green's UV failed the depth
#   test),  r2.x = k,  r2.yz red's UV.  At B_AT: r1.xy blue's UV.  t9: depth, linearized by cb13[0].
FIX_R = [
  '// FAR: depth-test red and blue as the game does green; a channel that fails reads at green\'s UV',
  'float2 far_uv_g = r0.xy + r1.xy;',
  'float2 far_uv_r = r2.yz;',
  'float2 far_uv_b = r1.xy * (1.0 - r2.x) + r0.xy;',
  'if (abs (v8.z) - (t9.Sample (s9, far_uv_r).x * cb13[0].y + cb13[0].x) > 0.0) far_uv_r = far_uv_g;',
  'if (abs (v8.z) - (t9.Sample (s9, far_uv_b).x * cb13[0].y + cb13[0].x) > 0.0) far_uv_b = far_uv_g;',
  '// FAR: each channel averaged over the 2x2 texels around its UV',
  'r2.y = dot (t13.GatherRed (s13, far_uv_r), 0.25);',
]
FIX_G = ['r2.z = dot (t13.GatherGreen (s13, r6.xy), 0.25);']
FIX_B = ['r1.xy = far_uv_b;', 'r2.w = dot (t13.GatherBlue (s13, far_uv_b), 0.25);']

def main ():
    asm     = sys.argv [1]
    variant = sys.argv [2] if len (sys.argv) > 2 else 'fixed'
    lines   = open (asm).read ().splitlines ()
    hooks   = { R_AT: FIX_R, G_AT: FIX_G, B_AT: FIX_B } if variant == 'fixed' else {}
    seen    = set ()

    def hook (line):
        if line in hooks:
            seen.add (line)
            return hooks [line]
        return None

    hlsl = HEADER + '\n'.join (translate (lines, None, hook)) + '\n}\n'
    assert seen == set (hooks), 'the disassembly does not have the expected refraction samples'

    out = os.path.join (os.path.dirname (os.path.abspath (__file__)), '..', '..', 'src', 'water.inl')
    if variant != 'fixed':
        out = f'water_{variant}.hlsl'
        open (out, 'w').write (hlsl)
        print ('wrote', out); return

    # MSVC takes at most ~16 KiB per string literal: split it at line ends
    pieces, cur = [], ''
    for line in hlsl.splitlines (keepends=True):
        if len (cur) + len (line) > 12000:
            pieces.append (cur); cur = ''
        cur += line
    pieces.append (cur)

    with open (out, 'w', newline='\r\n') as f:
        f.write ('// Generated by tools\\water\\make_water.py from the game\'s pixel shader 57fa1827: do not edit\n')
        f.write ('//   (see that script for what FAR changes)\n')
        for p in pieces:
            f.write ('R"FAR_HLSL(' + p + ')FAR_HLSL"\n')
    print ('wrote', os.path.normpath (out), len (pieces), 'pieces')

main ()
