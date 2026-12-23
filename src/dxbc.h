//
// Copyright 2026  Aemony
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to
// deal in the Software without restriction, including without limitation the
// rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
// sell copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
// THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
// FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
// DEALINGS IN THE SOFTWARE.
//

#pragma once

// Compiled shaders (DXBC containers): their hash as Special K names them, the container's
//   checksum (Direct3D refuses a shader whose checksum is wrong), and edits to the shader
//     model 5 program inside, for a game's shader FAR corrects. Header only, with no
//       Direct3D, so the edits can be tested on their own.

#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <iterator>
#include <vector>

// CRC32C (Castagnoli), seed 0: the hash Special K and FAR name shaders by
inline uint32_t
SK_FAR_Crc32c (const uint8_t* data, size_t size)
{
  static const auto table = []
  {
    struct { uint32_t v [256]; } t = { };

    for ( uint32_t i = 0 ; i < 256 ; ++i )
    {
      uint32_t c = i;

      for ( int k = 0 ; k < 8 ; ++k )
        c = (c & 1) ? (c >> 1) ^ 0x82F63B78 : (c >> 1);

      t.v [i] = c;
    }

    return t;
  } ();

  uint32_t c = 0xFFFFFFFF;

  for ( size_t i = 0 ; i < size ; ++i )
    c = table.v [(c ^ data [i]) & 0xFF] ^ (c >> 8);

  return c ^ 0xFFFFFFFF;
}

// MD5's compression of one 64-byte block
inline void
SK_FAR_MD5_Compress (uint32_t s [4], const uint8_t block [64])
{
  static const auto K = []
  {
    struct { uint32_t v [64]; } k = { };

    for ( int i = 0 ; i < 64 ; ++i )
      k.v [i] = static_cast <uint32_t> (std::fabs (std::sin (i + 1.0)) * 4294967296.0);

    return k;
  } ();

  static constexpr int R [64] = { 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                                  5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
                                  4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                  6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21 };
  uint32_t M [16];
  memcpy (M, block, sizeof (M));

  uint32_t a = s [0], b = s [1], c = s [2], d = s [3];

  for ( int i = 0 ; i < 64 ; ++i )
  {
    uint32_t f;
    int      g;

    if      (i < 16) { f = (b & c) | (~b & d); g =  i;               }
    else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
    else if (i < 48) { f =  b ^ c ^ d;         g = (3 * i + 5) & 15; }
    else             { f =  c ^ (b | ~d);      g = (7 * i)     & 15; }

    f += a + K.v [i] + M [g];
    a  = d;
    d  = c;
    c  = b;
    b += _rotl (f, R [i]);
  }

  s [0] += a; s [1] += b; s [2] += c; s [3] += d;
}

// The container's checksum (bytes 4-19): MD5's compression over everything past it, with its
//   own last block, the size in bits first in it and (bits >> 2) | 1 last
inline void
SK_FAR_DXBC_Checksum (const uint8_t* blob, size_t size, uint8_t out [16])
{
  const uint8_t* data  = blob + 20;
  const uint32_t n     = static_cast <uint32_t> (size - 20);
  const uint32_t bits  = n * 8;
  const uint32_t bits2 = (bits >> 2) | 1;
  const uint32_t left  = n % 64;
  const uint32_t full  = n - left;

  uint32_t s [4] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476 };

  for ( uint32_t i = 0 ; i < full ; i += 64 )
    SK_FAR_MD5_Compress (s, data + i);

  uint8_t last [64] = { };

  if (left >= 56)
  {
    memcpy (last, data + full, left);
    last [left] = 0x80;
    SK_FAR_MD5_Compress (s, last);

    memset (last,      0,     sizeof (last));
    memcpy (last,      &bits,  4);
    memcpy (last + 60, &bits2, 4);
    SK_FAR_MD5_Compress (s, last);
  }

  else
  {
    memcpy (last,            &bits,  4);
    memcpy (last + 4,        data + full, left);
    last [4 + left] = 0x80;
    memcpy (last + 60,       &bits2, 4);
    SK_FAR_MD5_Compress (s, last);
  }

  memcpy (out, s, 16);
}

// One edit of the shader model 5 program (the SHEX chunk's dwords, from its version token):
//   at dword 'at', the dwords 'old_' (checked) become 'new_'
struct SK_FAR_ShaderEdit
{
  size_t          at;
  const uint32_t* old_; size_t old_len;
  const uint32_t* new_; size_t new_len;
};

// Applies edits (in order of 'at', apart) to a container's program; the chunks after it move,
//   and the sizes, the statistics (instructions added, temp registers) and the checksum
//     follow. False, with blob unchanged, if the container or an edit's old dwords differ.
inline bool
SK_FAR_DXBC_EditProgram ( std::vector <uint8_t>&   blob,
                          const SK_FAR_ShaderEdit* edits,
                          size_t                   count,
                          uint32_t                 instructions_added,
                          uint32_t                 temps )
{
  auto u32 = [&](size_t off) { uint32_t v; memcpy (&v, blob.data () + off, 4); return v; };

  if (blob.size () < 32 || memcmp (blob.data (), "DXBC", 4) != 0 || u32 (24) != blob.size ())
    return false;

  const uint32_t chunks = u32 (28);

  if (chunks > 64 || 32 + 4 * chunks > blob.size ())
    return false;

  size_t shex = 0, stat = 0;

  for ( uint32_t i = 0 ; i < chunks ; ++i )
  {
    const size_t off = u32 (32 + 4 * i);

    if (off + 8 > blob.size () || off + 8 + u32 (off + 4) > blob.size ())
      return false;

    if (memcmp (blob.data () + off, "SHEX", 4) == 0) shex = off;
    if (memcmp (blob.data () + off, "STAT", 4) == 0) stat = off;
  }

  if (shex == 0)
    return false;

  const size_t size = u32 (shex + 4);

  std::vector <uint32_t> prog (size / 4);
  memcpy (prog.data (), blob.data () + shex + 8, prog.size () * 4);

  if (prog.size () < 2 || prog [1] != prog.size ())
    return false;

  std::vector <uint32_t> out;
  out.reserve (prog.size () + 256);

  size_t from = 0;

  for ( size_t e = 0 ; e < count ; ++e )
  {
    const SK_FAR_ShaderEdit& edit = edits [e];

    if ( edit.at < from || edit.at + edit.old_len > prog.size () ||
         memcmp (prog.data () + edit.at, edit.old_, edit.old_len * 4) != 0 )
      return false;

    out.insert (out.end (), prog.begin () + from, prog.begin () + edit.at);
    out.insert (out.end (), edit.new_, edit.new_ + edit.new_len);

    from = edit.at + edit.old_len;
  }

  out.insert (out.end (), prog.begin () + from, prog.end ());
  out [1] = static_cast <uint32_t> (out.size ());

  const uint32_t added = static_cast <uint32_t> ((out.size () - prog.size ()) * 4);

  std::vector <uint8_t> result (blob.begin (), blob.begin () + shex + 8);

  result.insert (result.end (), reinterpret_cast <const uint8_t *> (out.data ()),
                                reinterpret_cast <const uint8_t *> (out.data () + out.size ()));
  result.insert (result.end (), blob.begin () + shex + 8 + size, blob.end ());

  auto put = [&](size_t off, uint32_t v) { memcpy (result.data () + off, &v, 4); };

  put (shex + 4, static_cast <uint32_t> (size) + added);
  put (24,       static_cast <uint32_t> (result.size ()));

  for ( uint32_t i = 0 ; i < chunks ; ++i )
  {
    if (u32 (32 + 4 * i) > shex)
      put (32 + 4 * i, u32 (32 + 4 * i) + added);
  }

  // Statistics: instruction count, then temp registers
  if (stat != 0)
  {
    const size_t at = (stat > shex) ? stat + added : stat;

    uint32_t n;
    memcpy (&n, result.data () + at + 8, 4);
    put (at + 8, n + instructions_added);

    if (temps != 0)
      put (at + 12, temps);
  }

  SK_FAR_DXBC_Checksum (result.data (), result.size (), result.data () + 4);

  blob.swap (result);

  return true;
}

// -- FAR's edits of the game's shaders ---------------------------------------------------

// PS 70db2da2 (2021+ code), the spot lights' shafts: for each of up to four spot lights, a march
//   through its cone along the pixel's view ray, with steps that lengthen with distance
//     (Num_Far_Step2.z at the camera). Its exit, ge t,end | breakc_nz, is never taken for a NaN,
//       and a step that is not positive never reaches the end (the step is the shortest, z,
//         from inside the cone, where the march starts at 0): the GPU stays in the loop until
//           Windows resets it. FAR's copy exits on lt t,end | breakc_z (a NaN too), also on a
//             step that is not above 0, and after 1024 steps; anything else stays the game's.
//
//   The lights themselves are a loop too, up to the number in the buffer (Num_Far_Step2.x). FAR's
//     copy takes four at most, all that the buffer has room for (effects.cpp, FAR_ShaftLimits).
static constexpr uint32_t FAR_SPOT_SHAFT_PS_CRC  = 0x70db2da2;
static constexpr size_t   FAR_SPOT_SHAFT_PS_SIZE = 7728;

inline bool
SK_FAR_PatchSpotShaftShader (std::vector <uint8_t>& blob)
{
  static constexpr uint32_t old_temps [] = { 10 };                     // dcl_temps 10
  static constexpr uint32_t new_temps [] = { 11 };                     // dcl_temps 11 (r10: steps)

  static constexpr uint32_t new_count [] = {                           // (after ftou r0.x, cb8[16].x)
    0x07000054, 0x00100012, 0, 0x0010000A, 0, 0x00004001, 4 };         // umin r0.x, r0.x, l(4)

  static constexpr uint32_t old_loop  [] = { 0x01000030 };             // loop
  static constexpr uint32_t new_loop  [] = { 0x05000036, 0x00100012, 10, 0x00004001, 0,
                                                                       // mov  r10.x, l(0)
                                             0x01000030 };             // loop

  static constexpr uint32_t old_exit  [] = {
    0x0700001D, 0x00100042, 7, 0x0010003A, 6, 0x0010002A, 2,           // ge   r7.z, r6.w, r2.z
    0x03040003, 0x0010002A, 7 };                                       // breakc_nz r7.z

  static constexpr uint32_t new_exit  [] = {
    0x07000031, 0x00100042, 7, 0x0010003A, 6, 0x0010002A, 2,           // lt   r7.z, r6.w, r2.z
    0x03000003, 0x0010002A, 7,                                         // breakc_z  r7.z
    0x07000031, 0x00100042, 7, 0x00004001, 0, 0x0010002A, 8,           // lt   r7.z, l(0.0), r8.z
    0x03000003, 0x0010002A, 7,                                         // breakc_z  r7.z
    0x07000050, 0x00100042, 7, 0x0010000A, 10, 0x00004001, 1024,       // uge  r7.z, r10.x, l(1024)
    0x03040003, 0x0010002A, 7,                                         // breakc_nz r7.z
    0x0700001E, 0x00100012, 10, 0x0010000A, 10, 0x00004001, 1 };       // iadd r10.x, r10.x, l(1)

  static constexpr SK_FAR_ShaderEdit edits [] = {
    {  44, old_temps, std::size (old_temps), new_temps, std::size (new_temps) },
    {  55, old_temps, 0,                     new_count, std::size (new_count) },
    { 983, old_loop,  std::size (old_loop),  new_loop,  std::size (new_loop)  },
    { 984, old_exit,  std::size (old_exit),  new_exit,  std::size (new_exit)  } };

  if ( blob.size () != FAR_SPOT_SHAFT_PS_SIZE ||
       SK_FAR_Crc32c (blob.data (), blob.size ()) != FAR_SPOT_SHAFT_PS_CRC )
    return false;

  return SK_FAR_DXBC_EditProgram (blob, edits, std::size (edits), 7, 11);
}

// The tone mappers' vignette (2021+ code), which all four compute the same way:
//
//     pow (saturate ((1 - length (uv - 0.5)) / g_VignettoParam.x), g_VignettoParam.y)
//
//   In FAR's copies the last step of that pow gives 1 (none); all else is the game's.
inline bool
SK_FAR_PatchVignetteShader (std::vector <uint8_t>& blob)
{
  static constexpr uint32_t old_exp [] = { 0x08000038, 0x00100012, 0, 0x0010000A, 0, 0x0020801A, 1, 2,
                                                                       // mul r0.x, r0.x, cb1[2].y
                                           0x05000019, 0x00100012, 0, 0x0010000A, 0 };
                                                                       // exp r0.x, r0.x
  static constexpr uint32_t new_exp [] = { 0x08000038, 0x00100012, 0, 0x0010000A, 0, 0x0020801A, 1, 2,
                                           0x05000036, 0x00100012, 0, 0x00004001, 0x3F800000 };
                                                                       // mov r0.x, l(1.0)

  auto u32 = [&](size_t off) { uint32_t v; memcpy (&v, blob.data () + off, 4); return v; };

  if (blob.size () < 32 || memcmp (blob.data (), "DXBC", 4) != 0 || u32 (24) != blob.size ())
    return false;

  const uint32_t chunks = u32 (28);

  if (chunks > 64 || 32 + 4 * chunks > blob.size ())
    return false;

  size_t at = 0;

  for ( uint32_t i = 0 ; i < chunks ; ++i )
  {
    const size_t off = u32 (32 + 4 * i);

    if (off + 8 > blob.size () || off + 8 + u32 (off + 4) > blob.size ())
      return false;

    if (memcmp (blob.data () + off, "SHEX", 4) != 0)
      continue;

    const size_t size = u32 (off + 4);

    for ( size_t pos = 0 ; pos + sizeof (old_exp) <= size ; pos += 4 )
    {
      if (memcmp (blob.data () + off + 8 + pos, old_exp, sizeof (old_exp)) != 0)
        continue;

      if (at != 0)
        return false; // Not the one vignette

      at = pos / 4;
    }
  }

  if (at == 0)
    return false;

  const SK_FAR_ShaderEdit edit =
    { at, old_exp, std::size (old_exp), new_exp, std::size (new_exp) };

  return SK_FAR_DXBC_EditProgram (blob, &edit, 1, 0, 0);
}

// The game's UI in HDR (2021+ code): its pixel shaders' "_hdr" versions write their colour twice,
//   as it is for the SDR image (o0), and for the HDR image (o1) made linear from sRGB:
//
//     c <= 0.03928 ? c * (1 / 12.92) : pow ((c + 0.055) * (1 / 1.055), 2.4)
//
//   FAR's copies read the two factors from a constant buffer (in a slot none of the game's pixel
//     shaders uses): with k / 12.92 in [0].x and pow (k, 1 / 2.4) / 1.055 in [0].y, o1 is k times
//       as bright.  o0 is multiplied by [1], for the SDR image.  All else is the game's.
static constexpr uint32_t FAR_HDR_UI_CB_SLOT = 11;

inline bool
SK_FAR_PatchHDRUIShader (std::vector <uint8_t>& blob)
{
  auto u32 = [&](size_t off) { uint32_t v; memcpy (&v, blob.data () + off, 4); return v; };

  if (blob.size () < 32 || memcmp (blob.data (), "DXBC", 4) != 0 || u32 (24) != blob.size ())
    return false;

  const uint32_t chunks = u32 (28);

  if (chunks > 64 || 32 + 4 * chunks > blob.size ())
    return false;

  std::vector <uint32_t> prog;

  for ( uint32_t i = 0 ; i < chunks ; ++i )
  {
    const size_t off = u32 (32 + 4 * i);

    if (off + 8 > blob.size () || off + 8 + u32 (off + 4) > blob.size ())
      return false;

    if (memcmp (blob.data () + off, "SHEX", 4) == 0)
    {
      prog.resize (u32 (off + 4) / 4);
      memcpy (prog.data (), blob.data () + off + 8, prog.size () * 4);
    }
  }

  if (prog.size () < 2 || prog [1] != prog.size ())
    return false;

  // l(f, f, f, 0) in any order: a factor of three components
  auto is_factor = [&](size_t at, float f)
  {
    int n = 0;

    for ( int c = 0 ; c < 4 ; ++c )
    {
      float v;
      memcpy (&v, &prog [at + c], 4);

      if      (std::fabs (v - f) < 0.00001f) ++n;
      else if (v != 0.0f)                    return false;
    }

    return n == 3;
  };

  static constexpr uint32_t dcl_cb [] = { 0x04000059, 0x00208E46, FAR_HDR_UI_CB_SLOT, 2 }; // dcl_constantbuffer cb11[2]

  // The program's instructions that change, in its order (the order differs between the shaders)
  struct change_s { size_t at, len; uint32_t code [8]; } changes [3] = { };

  size_t count  = 0,
         dcl_at = 0;
  bool   done [3] = { };

  for ( size_t i = 2 ; i < prog.size () ; )
  {
    const uint32_t op  = prog [i] & 0x7FF;
    const size_t   len = (op == 0x35) ? (i + 1 < prog.size () ? prog [i + 1] : 0) // custom data
                                      : ((prog [i] >> 24) & 0x7F);

    if (len == 0 || i + len > prog.size ())
      return false;

    // The declaration goes after dcl_globalFlags
    if (op == 0x6A && dcl_at == 0)
      dcl_at = i + len;

    if (op == 0x59 && prog [i + 2] == FAR_HDR_UI_CB_SLOT)
      return false;

    // mul rN, rN, l(...)
    if (op == 0x38 && len == 10 && prog [i + 5] == 0x00004002)
    {
      const int which = is_factor (i + 6, 1.0f / 12.92f) ? 0 :
                        is_factor (i + 6, 1.0f / 1.055f) ? 1 : -1;

      if (which != -1)
      {
        if (done [which])
          return false; // Not the one conversion

        done [which] = true;

        auto& change = changes [count++];

        change = { i, len, { (prog [i] & 0x80FFFFFF) | (8 << 24), prog [i + 1], prog [i + 2], prog [i + 3], prog [i + 4],
                             which == 0 ? 0x00208006u : 0x00208556u, FAR_HDR_UI_CB_SLOT, 0 } }; // cb11[0].xxxx, .yyyy
      }
    }

    // mov o0.xyz(w), rN: becomes mul o0.xyz(w), rN, cb11[1].xyzw
    if ( op == 0x36 && len == 5 && (prog [i + 1] == 0x001020F2 || prog [i + 1] == 0x00102072) && prog [i + 2] == 0 )
    {
      if (done [2])
        return false;

      done [2] = true;

      auto& change = changes [count++];

      change = { i, len, { 0x08000038, prog [i + 1], prog [i + 2], prog [i + 3], prog [i + 4],
                           0x00208E46, FAR_HDR_UI_CB_SLOT, 1 } };
    }

    i += len;
  }

  if (dcl_at == 0 || count != 3 || changes [0].at < dcl_at)
    return false;

  const SK_FAR_ShaderEdit edits [] = {
    { dcl_at,         prog.data (),                  0,              dcl_cb,           std::size (dcl_cb) },
    { changes [0].at, prog.data () + changes [0].at, changes [0].len, changes [0].code, 8 },
    { changes [1].at, prog.data () + changes [1].at, changes [1].len, changes [1].code, 8 },
    { changes [2].at, prog.data () + changes [2].at, changes [2].len, changes [2].code, 8 } };

  return SK_FAR_DXBC_EditProgram (blob, edits, std::size (edits), 0, 0);
}
