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

//
// NieR:Automata - reflection cubes, shown (part of the FAR plug-in)
//
//   2021+ code: the game lights surfaces with reflection cubes, pictures of the surroundings in
//     a cube map array (g_CubeTexArray), each made for a box-shaped volume of the level.  Every
//       frame a compute shader (CS ce0981aa, what FAR's Global Illumination Quality trims) picks
//         the cubes for each pixel: for every pixel nearer than 2000 m it tests every slot of the
//           volume list (g_CubeInput: 128 slots, the empty ones skipped), keeps the two volumes the
//             pixel is in or nearest to, and writes them with a blend for each (g_CubeOutput: a
//               slot number and a weight, both 1/2 inside two volumes, more for the nearer one
//                 outside).  Pixels further away read slot 0.  The materials' pixel shaders read
//                   their pixel's pair (as g_CubePixelBuffer) for reflections, by roughness, and
//                     for the ambient light (a blurred mip), blended by the weights.  At 3840x2160
//                       that is 8.3 million pixels times 128 slots: ~0.62 ms of the GPU per frame in
//                         the Amusement Park (~0.31 ms of it writing 32 bytes per pixel, the rest the loop).
//
//   Faster Reflection Cubes (FAR.FastReflectionCubes): FAR runs its own pass in the game's place,
//     with the same result.  Per tile of 32 x 18 pixels (the game's thread group) it bounds the
//       tile's near pixels with a box and each volume's weight over that box (at least, at most);
//         a volume that cannot be picked anywhere in the tile (its least weight is past the game's
//           limit of 10000, or two other volumes weigh less than it everywhere) is left out, and the
//             pixels run the game's loop and math over the volumes left, in the game's order.  Empty
//               slots are never tested.
//
//   Debug (FAR.ReflectionCubeOverlay, "Show Reflection Cubes"): right after the game's pass, FAR
//     runs its own with the same resources bound, which colours each pixel by the cube it reads
//       (mixed where two blend, darker outside every volume, white lines where the cube changes)
//         and counts the pixels of each cube.  It also copies the volume list; a few frames later
//           FAR reads both back for the legend.  The 12 cubes that light the most of the screen get
//             a colour each, kept while they stay among them; the others are grey.
//               FAR.ReflectionCubeSolo <slot> has every pixel read that one cube instead (-1: the
//                 game's choice), to see what the choice changes.  While the overlay shows, both the
//                   game's pass and FAR's run and FAR compares them pixel by pixel; FAR.ReflectionCubeView
//                     1 colours each tile by the volumes FAR's pass tests there instead.
//

#include <SpecialK/stdafx.h>

#include "game.h"

bool __FAR_FastReflectionCubes   = far_framerate_defaults.fast_reflection_cubes; // FAR's tiled pass picks the cubes, in the game's place
bool __FAR_ReflectionCubeOverlay = false; // Debug: the reflection cube each pixel reads, as colours
int  __FAR_ReflectionCubeSolo    = -1;    // Debug: every pixel reads this cube (-1: the game's choice)
int  __FAR_ReflectionCubeView    = 0;     // Debug: 0 the cube each pixel reads, 1 the volumes each tile tests
int  __FAR_ReflectionCubeSlots   = 0;     // Debug: the pass sees only this many slots, as Global Illumination
                                          //   Quality's view of the list has (0: as the game has it)

namespace
{
  constexpr uint32_t picker_crc = 0xce0981aa; // The game's picker (CS)

  constexpr UINT slots           = 128;           // Slots in the game's volume list
  constexpr UINT bin_beyond      = 2 * slots;     // Pixels at 2000 m or further (sky too)
  constexpr UINT bin_outside     = 2 * slots + 1; // Pixels outside every volume
  constexpr UINT bin_differ      = 2 * slots + 2; // Pixels where the game's pass and FAR's differ
  constexpr UINT bin_differ_cube = 2 * slots + 3; //   in the cubes read
  constexpr UINT bin_compared    = 2 * slots + 4; // Pixels compared
  constexpr UINT bin_tests       = 2 * slots + 5; // Volumes FAR's pass tests, summed over the near pixels
  constexpr UINT bin_cands       = 2 * slots + 6; //   that are not past the game's limit
  constexpr UINT bin_hist        = 2 * slots + 7; // Near pixels by the volumes tested: 0..15, 16 or more
  constexpr UINT hist_bins       = 17;
  constexpr UINT bins            = bin_hist + hist_bins;
  constexpr UINT readback_slots  = 4;

  constexpr UINT tile_w          = 32; // FAR's tiled pass: the game's thread group
  constexpr UINT tile_h          = 18;

  // FAR's tiled pass, in the game's place: the game's picker bound as it is (cb0 scene, cb2 its
  //   size, cb13 the camera, t0 depth, t1 the volume list, u0 the result); FAR_TILE_STATS adds u4,
  //     each tile's counts (for the debug pass)
  constexpr char cull_hlsl [] = R"(
cbuffer SceneBuffer : register (b0)
{
  float4 g_View [4];
  float4 g_Proj [4];
};

cbuffer TexSize : register (b2)
{
  uint4 g_TexSizeParam; // The game's: width, height, pixels
};

cbuffer CamParam_HPixel_Buffer : register (b13)
{
  float4 g_CameraParam; // Depth = raw * y + x
};

struct sCubeParamInput
{
  float4 worldPos;      // w 0: an empty slot
  float4 toVolume [4];  // Rows: from the camera's view to the volume's box
  float4 halfExtents;
};

struct sCubeParamOutput
{
  float4 useNo;
  float4 blendRate;
};

Texture2D <float4>                    g_ZTexture   : register (t0);
StructuredBuffer   <sCubeParamInput>  g_CubeInput  : register (t1);
RWStructuredBuffer <sCubeParamOutput> g_CubeOutput : register (u0);

#ifdef FAR_TILE_STATS
RWByteAddressBuffer                   g_Tiles      : register (u4);
#endif

#define SLOTS  128
#define WORDS  (SLOTS / 32)
#define TILE_W 32
#define TILE_H 18
#define LIMIT  10000.0 // The game starts both weights here: a volume weighing more is never picked
#define MARGIN 1e-5    // Bounds widened by this much (float rounding)

groupshared uint  gs_bounds [6];     // The near pixels' points: min xyz, max xyz (floats as ordered uints)
groupshared float gs_lower  [SLOTS]; // Each volume's weight, at least and at most, over the tile
groupshared float gs_upper  [SLOTS];
groupshared uint  gs_cand   [WORDS]; // Volumes that may be picked at all
groupshared uint  gs_keep   [WORDS]; // Of them, those without two others surely lighter
groupshared uint  gs_near;

uint Ordered (float f)
{
  const uint u = asuint (f);

  return (u & 0x80000000) ? ~u : (u | 0x80000000);
}

float Unordered (uint u)
{
  return asfloat ((u & 0x80000000) ? (u & 0x7FFFFFFF) : ~u);
}

[numthreads (TILE_W, TILE_H, 1)]
void main (uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
  if (gi < 3)
  {
    gs_bounds [gi]     = 0xFFFFFFFF;
    gs_bounds [gi + 3] = 0;
  }

  if (gi < WORDS)
  {
    gs_cand [gi] = 0;
    gs_keep [gi] = 0;
  }

  if (gi == 0)
    gs_near = 0;

  GroupMemoryBarrierWithGroupSync ();

  // The pixel's index chosen by a test, not y * width + x as it stands: on NVIDIA (driver 621.35,
  //   RTX 4090) a pass that stores to an index taken straight from the thread's position runs up to
  //     3x slower in runs of frames that come and go (the game's pass too, +450 us at 4K); this form
  //       never slowed
  const uint px    = (id.x < g_TexSizeParam.x) ? id.y * g_TexSizeParam.x + id.x : 0xFFFFFFFF;
  const bool valid = px < g_TexSizeParam.z;

  // As the game's pass: depth in metres, and the point in the camera's view
  float depth = 2000.0;

  if (valid)
    depth = g_ZTexture.Load (int3 (id.xy, 0)).x * g_CameraParam.y + g_CameraParam.x;

  const bool near = valid && depth < 2000.0;

  float4 view = float4 (0.0, 0.0, 0.0, 1.0);

  if (near)
  {
    // In the game's order of operations, for the same rounding
    const float2 half = float2 (g_TexSizeParam.xy) * 0.5;
    const float2 ndc  = float2 (mad ((float) id.x,  1.0 / half.x, -1.0),
                                mad ((float) id.y, -1.0 / half.y,  1.0));
    const float2 proj = float2 (1.0 / g_Proj [0].x, 1.0 / g_Proj [1].y);

    view = float4 (proj * (depth * ndc), -depth, 1.0);

    InterlockedMin (gs_bounds [0], Ordered (view.x));
    InterlockedMin (gs_bounds [1], Ordered (view.y));
    InterlockedMin (gs_bounds [2], Ordered (view.z));
    InterlockedMax (gs_bounds [3], Ordered (view.x));
    InterlockedMax (gs_bounds [4], Ordered (view.y));
    InterlockedMax (gs_bounds [5], Ordered (view.z));
    InterlockedAdd (gs_near, 1);
  }

  GroupMemoryBarrierWithGroupSync ();

  uint slots, stride;
  g_CubeInput.GetDimensions (slots, stride);

  slots = min (slots, SLOTS);

  // One thread per volume: its weight's bounds over the box around the tile's near points
  if (gs_near != 0 && gi < slots)
  {
    const sCubeParamInput c = g_CubeInput [gi];

    if (c.worldPos.w != 0.0)
    {
      const float3 lo     = float3 (Unordered (gs_bounds [0]), Unordered (gs_bounds [1]), Unordered (gs_bounds [2]));
      const float3 hi     = float3 (Unordered (gs_bounds [3]), Unordered (gs_bounds [4]), Unordered (gs_bounds [5]));
      const float3 centre = (lo + hi) * 0.5;
      const float3 extent = (hi - lo) * 0.5;

      float3 v_lo, v_hi;

      [unroll]
      for (uint k = 0; k < 3; ++k)
      {
        const float4 row    = c.toVolume [k];
        const float  mid    = dot (row.xyz, centre) + row.w;
        const float  reach  = dot (abs (row.xyz), extent);
        const float  size   = abs (row.w) + dot (abs (row.xyz), abs (centre) + extent);
        const float  margin = size * MARGIN + 1e-6;

        v_lo [k] = mid - reach - margin;
        v_hi [k] = mid + reach + margin;
      }

      // Per axis the game's distance is max (0, a - v, v - b): 0 within [a, b]
      const float3 h = c.halfExtents.xyz;
      const float3 a = min (-h, h);
      const float3 b = h;

      const float3 least = max (0.0, max (a - v_hi, v_lo - b));
      const float3 most  = max (0.0, max (a - v_lo, v_hi - b));

      const float lower = (dot (least, least) + 1.0) * (1.0 - MARGIN);
      const float upper = (dot (most,  most)  + 1.0) * (1.0 + MARGIN);

      if (lower < LIMIT)
      {
        gs_lower [gi] = lower;
        gs_upper [gi] = upper;

        InterlockedOr (gs_cand [gi >> 5], 1u << (gi & 31));
      }
    }
  }

  GroupMemoryBarrierWithGroupSync ();

  // A volume two others are surely lighter than everywhere in the tile is never one of the two
  if (gi < slots && (gs_cand [gi >> 5] & (1u << (gi & 31))) != 0)
  {
    const float lower  = gs_lower [gi];
          uint  lighter = 0;

    for (uint w = 0; w < WORDS; ++w)
    {
      uint bits = gs_cand [w];

      while (bits != 0 && lighter < 2)
      {
        const uint u = w * 32 + firstbitlow (bits);

        bits &= bits - 1;

        if (u != gi && gs_upper [u] < lower)
          ++lighter;
      }
    }

    if (lighter < 2)
      InterlockedOr (gs_keep [gi >> 5], 1u << (gi & 31));
  }

  GroupMemoryBarrierWithGroupSync ();

  // The game's loop, over the volumes kept (in its order)
  float w0 = LIMIT, w1 = LIMIT;
  int   i0 = -1,    i1 = -1;

  if (near)
  {
    [loop]
    for (uint w = 0; w < WORDS; ++w)
    {
      uint bits = gs_keep [w];

      [loop]
      while (bits != 0)
      {
        const uint s = w * 32 + firstbitlow (bits);

        bits &= bits - 1;

        const float3 v = float3 (dot (view, g_CubeInput [s].toVolume [0]),
                                 dot (view, g_CubeInput [s].toVolume [1]),
                                 dot (view, g_CubeInput [s].toVolume [2]));
        const float3 h = g_CubeInput [s].halfExtents.xyz;
        const float3 d = clamp (v, -h, h) - v;

        const float weight = dot (d, d) + 1.0;

        if (weight < w1)
        {
          if (weight < w0)
          {
            w1 = w0; i1 = i0;
            w0 = weight; i0 = (int) s;
          }

          else
          {
            w1 = weight; i1 = (int) s;
          }
        }
      }
    }
  }

  if (valid)
  {
    sCubeParamOutput o;

    o.useNo     = float4 (0.0, 0.0, 0.0, 0.0);
    o.blendRate = float4 (1.0, 0.0, 0.0, 0.0);

    if (i0 >= 0)
      o.useNo.x = (float) i0;

    if (i1 >= 0)
    {
      const float sum = max (w0 + w1, 0.01);

      o.blendRate.x = 1.0 - w0 / sum;
      o.useNo.y     = (float) i1;
      o.blendRate.y = 1.0 - w1 / sum;
    }

    g_CubeOutput [px] = o;
  }

#ifdef FAR_TILE_STATS
  // Volumes kept, volumes that may be picked at all, near pixels
  if (gi == 0)
  {
    const uint kept  = countbits (gs_keep [0]) + countbits (gs_keep [1]) + countbits (gs_keep [2]) + countbits (gs_keep [3]);
    const uint cands = countbits (gs_cand [0]) + countbits (gs_cand [1]) + countbits (gs_cand [2]) + countbits (gs_cand [3]);

    g_Tiles.Store ((gid.y * ((g_TexSizeParam.x + TILE_W - 1) / TILE_W) + gid.x) * 4,
                   min (kept, 255) | (min (cands, 255) << 8) | (gs_near << 16));
  }
#endif
}
)";

  // FAR's debug pass, after the picking: the same bindings, plus cb1, u1 (the colours), u2 (the
  //   counts), u3 (the other pass's result, to compare) and u4 (the tiles' counts)
  constexpr char picker_hlsl [] = R"(
cbuffer SceneBuffer : register (b0)
{
  float4 g_View [4];
  float4 g_Proj [4];
};

cbuffer FAR_Cubes : register (b1)
{
  uint4  g_Mode;             // x: 1 colours and counts, 2 one cube for every pixel, 4 compared (u3) and tiles
                             //   counted (u4), 8 coloured by the volumes each tile tests; y: that cube; zw: colours' size
  float4 g_CubeColors [128]; // Each slot's colour, as the legend has it
  float4 g_TestColors [9];   // By the volumes a tile tests: 0, 1, 2, 3, 4, 5, 6-7, 8-11, 12 or more
};

cbuffer TexSize : register (b2)
{
  uint4 g_TexSizeParam; // The game's: width, height, pixels
};

cbuffer CamParam_HPixel_Buffer : register (b13)
{
  float4 g_CameraParam; // Depth = raw * y + x
};

struct sCubeParamInput
{
  float4 worldPos;      // w 0: an empty slot
  float4 toVolume [4];  // Rows: from the camera's view to the volume's box
  float4 halfExtents;
};

struct sCubeParamOutput
{
  float4 useNo;         // x 1st cube, y 2nd
  float4 blendRate;     // Their weights (y 0: one cube)
};

Texture2D <float4>                    g_ZTexture   : register (t0);
StructuredBuffer   <sCubeParamInput>  g_CubeInput  : register (t1);
RWStructuredBuffer <sCubeParamOutput> g_CubeOutput : register (u0);
RWTexture2D <unorm float4>            g_Colors     : register (u1);
RWByteAddressBuffer                   g_Count      : register (u2);
RWStructuredBuffer <sCubeParamOutput> g_Other      : register (u3); // The other pass's result
RWByteAddressBuffer                   g_Tiles      : register (u4); // Kept | may be picked << 8 | near pixels << 16

#define SLOTS       128
#define BEYOND      (2 * SLOTS)
#define OUTSIDE     (2 * SLOTS + 1)
#define DIFFER      (2 * SLOTS + 2)
#define DIFFER_CUBE (2 * SLOTS + 3)
#define COMPARED    (2 * SLOTS + 4)
#define TESTS       (2 * SLOTS + 5)
#define CANDS       (2 * SLOTS + 6)
#define HIST        (2 * SLOTS + 7)
#define BINS        (HIST + 17)

groupshared uint gs_bins [BINS];

float3 CubeColor (uint slot)
{
  return g_CubeColors [slot].rgb;
}

uint Bucket (uint tests)
{
  return tests <= 5 ? tests : tests <= 7 ? 6 : tests <= 11 ? 7 : 8;
}

// As the game: depth in metres, and the point in the camera's view (no half-pixel offset)
float Depth (uint2 px)
{
  return g_ZTexture.Load (int3 (px, 0)).x * g_CameraParam.y + g_CameraParam.x;
}

float4 ViewPos (uint2 px, float depth)
{
  const float2 ndc = float2 (px.x / (g_TexSizeParam.x * 0.5) - 1.0,
                             1.0 - px.y / (g_TexSizeParam.y * 0.5));

  return float4 (depth * ndc.x / g_Proj [0].x, depth * ndc.y / g_Proj [1].y, -depth, 1.0);
}

// How far outside a volume's box a point is, squared (in the volume's units, 0 inside)
float Outside (uint slot, float4 view)
{
  const sCubeParamInput c = g_CubeInput [slot];

  const float3 v = float3 (dot (view, c.toVolume [0]), dot (view, c.toVolume [1]),
                           dot (view, c.toVolume [2]));
  const float3 d = clamp (v, -c.halfExtents.xyz, c.halfExtents.xyz) - v;

  return dot (d, d);
}

[numthreads (16, 16, 1)]
void main (uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex)
{
  for (uint b = gi; b < BINS; b += 256)
    gs_bins [b] = 0;

  GroupMemoryBarrierWithGroupSync ();

  const uint px = id.y * g_TexSizeParam.x + id.x;

  if (id.x < g_TexSizeParam.x && px < g_TexSizeParam.z)
  {
    const float depth = Depth (id.xy);
    const bool  near  = depth < 2000.0;

    sCubeParamOutput o = g_CubeOutput [px];

    // The game's pass and FAR's compared, before anything changes; the tile's counts
    bool differ = false;
    uint tile   = 0;

    if (g_Mode.x & 4)
    {
      const sCubeParamOutput x = g_Other [px];

      const bool same_cube = all (asuint (o.useNo)     == asuint (x.useNo));
      const bool same      = all (asuint (o.blendRate) == asuint (x.blendRate)) && same_cube;

      differ = ! same;

      InterlockedAdd (gs_bins [COMPARED], 1);

      if (! same)
        InterlockedAdd (gs_bins [DIFFER], 1);

      if (! same_cube)
        InterlockedAdd (gs_bins [DIFFER_CUBE], 1);

      tile = g_Tiles.Load (((id.y / 18) * ((g_TexSizeParam.x + 31) / 32) + id.x / 32) * 4);

      if (near)
      {
        InterlockedAdd (gs_bins [TESTS],                   tile & 0xFF);
        InterlockedAdd (gs_bins [CANDS],           (tile >> 8) & 0xFF);
        InterlockedAdd (gs_bins [HIST + min (tile & 0xFF, 16)], 1);
      }
    }

    // One cube for every pixel
    if (g_Mode.x & 2)
    {
      o.useNo     = float4 (g_Mode.y, 0.0, 0.0, 0.0);
      o.blendRate = float4 (1.0,      0.0, 0.0, 0.0);

      g_CubeOutput [px] = o;
    }

    if (g_Mode.x & 1)
    {
      const uint  i0 = min ((uint) o.useNo.x, SLOTS - 1);
      const uint  i1 = min ((uint) o.useNo.y, SLOTS - 1);
      const float b1 = o.blendRate.y;

      float4 color = float4 (0.0, 0.0, 0.0, 0.0); // Beyond 2000 m: clear

      if (near)
      {
        const float out_d = Outside (i0, ViewPos (id.xy, depth));

        color.rgb = CubeColor (i0) * o.blendRate.x;

        if (b1 > 0.0)
          color.rgb += CubeColor (i1) * b1;

        // Outside every volume (the nearest one read)
        if (out_d > 0.0)
          color.rgb *= 0.45;

        color.a = 1.0;

        // By the volumes the tile tests, with the tiles' edges darker; white where the passes differ
        if (g_Mode.x & 8)
        {
          color.rgb = g_TestColors [Bucket (tile & 0xFF)].rgb;

          if ((id.x % 32) == 0 || (id.y % 18) == 0)
            color.rgb *= 0.55;

          if (differ)
            color.rgb = float3 (1.0, 1.0, 1.0);
        }

        // A line where the 1st cube changes (not between other pixels' writes of one cube)
        else if (! (g_Mode.x & 2))
        {
          bool edge = false;

          if (id.x + 1 < g_TexSizeParam.x && Depth (id.xy + uint2 (1, 0)) < 2000.0)
            edge = edge || (uint) g_CubeOutput [px + 1].useNo.x != (uint) o.useNo.x;

          if (px + g_TexSizeParam.x < g_TexSizeParam.z && Depth (id.xy + uint2 (0, 1)) < 2000.0)
            edge = edge || (uint) g_CubeOutput [px + g_TexSizeParam.x].useNo.x != (uint) o.useNo.x;

          if (edge)
            color = float4 (1.0, 1.0, 1.0, 1.0);
        }

        InterlockedAdd (gs_bins [i0], 1);

        if (b1 > 0.0)
          InterlockedAdd (gs_bins [SLOTS + i1], 1);

        if (out_d > 0.0)
          InterlockedAdd (gs_bins [OUTSIDE], 1);
      }

      else
        InterlockedAdd (gs_bins [BEYOND], 1);

      if (all (id.xy < g_Mode.zw))
        g_Colors [id.xy] = color;
    }
  }

  GroupMemoryBarrierWithGroupSync ();

  for (uint k = gi; k < BINS; k += 256)
  {
    if (gs_bins [k] != 0)
      g_Count.InterlockedAdd (k * 4, gs_bins [k]);
  }
}
)";

  // A volume of the list, as the legend shows it
  struct cube_s
  {
    bool  used          = false; // Holds a volume
    bool  camera_inside = false;
    float size     [3]  = { };   // The box, in metres
    float distance      = 0.0f;  // From the camera to its centre, metres
  };

  // What the legend shows: the counts and the list of a few frames ago
  struct result_s
  {
    ULONG64  frame          = 0;
    UINT     width          = 0;
    UINT     height         = 0;
    UINT     tested         = 0; // Slots the game's pass tests for each pixel
    UINT     in_use         = 0; // Of them, holding a volume
    int      last_used      = -1; // The last slot holding a volume
    bool     compared       = false; // Both passes ran (the counts below hold)
    bool     tiled          = false; // The game read FAR's tiled pass
    uint32_t counts [bins]  = { };
    cube_s   cubes  [slots] = { };
    ImU32    swatch [slots] = { }; // Each slot's colour
  };

  // Colours for the cubes that light the most of the screen, as different as they can be
  constexpr UINT colored = 12;

  constexpr uint8_t palette [colored][3] = {
    {  40, 110, 255 }, { 255, 140,  30 }, {  50, 205,  70 }, { 235,  50, 235 },
    { 250, 230,  40 }, {  40, 225, 230 }, { 235,  45,  45 }, { 150,  90, 255 },
    { 175, 245,  60 }, { 255, 140, 190 }, {  20, 150, 130 }, { 165, 105,  45 }
  };

  constexpr uint8_t grey [3] = { 150, 150, 150 };

  // By the volumes a tile tests (the shader's Bucket)
  constexpr UINT ramp_steps = 9;

  constexpr uint8_t ramp [ramp_steps][3] = {
    {  90,  90,  90 }, {  40, 110, 255 }, {  40, 225, 230 }, {  50, 205,  70 }, { 175, 245,  60 },
    { 250, 230,  40 }, { 255, 140,  30 }, { 235,  45,  45 }, { 235,  50, 235 }
  };

  constexpr const char* ramp_label [ramp_steps] = { "0", "1", "2", "3", "4", "5", "6-7", "8-11", "12+" };

  constexpr UINT
  Bucket (UINT tests)
  {
    return tests <= 5 ? tests : tests <= 7 ? 6 : tests <= 11 ? 7 : 8;
  }

  // FAR's constant buffer (cb1)
  struct mode_cb_s
  {
    UINT  mode        [4];
    float colors      [slots][4];
    float test_colors [ramp_steps][4];
  };

  struct picker_s
  {
    SK_ComPtr <ID3D11ComputeShader>       game_cs; // The game's picker, once seen

    // FAR's tiled pass, and with each tile's counts
    SK_ComPtr <ID3D11ComputeShader>       cull_cs;
    SK_ComPtr <ID3D11ComputeShader>       cull_stats_cs;
    ID3D11Device*                         cull_dev    = nullptr; // Not held
    bool                                  cull_failed = false;

    // Debug: the other pass's result, each tile's counts
    SK_ComPtr <ID3D11Buffer>              other;
    SK_ComPtr <ID3D11UnorderedAccessView> other_uav;
    UINT                                  other_bytes = 0;
    SK_ComPtr <ID3D11Buffer>              tiles;
    SK_ComPtr <ID3D11UnorderedAccessView> tiles_uav;
    UINT                                  tiles_count = 0;

    SK_ComPtr <ID3D11ComputeShader>       cs;      // The debug pass

    // Debug: a view of the volume list that shows only its first slots (FAR.ReflectionCubeSlots)
    SK_ComPtr <ID3D11ShaderResourceView>  short_srv;
    ID3D11Resource*                       short_of    = nullptr; // Not held
    UINT                                  short_slots = 0;
    bool                                  list_logged = false;
    SK_ComPtr <ID3D11Buffer>              mode;    // cb1
    UINT                                  mode_now [4] = { ~0u, ~0u, ~0u, ~0u };
    int                                   color_of [slots]; // A palette entry, kept while in the top 12 (-1: none)
    bool                                  shown    [slots] = { }; // Among the top 12 now
    bool                                  colors_dirty = true;
    SK_ComPtr <ID3D11Buffer>              counts;
    SK_ComPtr <ID3D11UnorderedAccessView> counts_uav;
    SK_ComPtr <ID3D11Texture2D>           colors;
    SK_ComPtr <ID3D11UnorderedAccessView> colors_uav;
    SK_ComPtr <ID3D11ShaderResourceView>  colors_srv;
    UINT                                  colors_size [2] = { };
    ID3D11Device*                         dev    = nullptr; // Not held
    bool                                  failed = false;

    // Copies on their way back: the counts, the volume list, and what was true when they were made
    SK_ComPtr <ID3D11Buffer>              counts_read [readback_slots];
    SK_ComPtr <ID3D11Buffer>              list_read   [readback_slots];
    UINT                                  list_bytes  [readback_slots] = { };
    UINT                                  tested      [readback_slots] = { };
    bool                                  compared    [readback_slots] = { };
    bool                                  tiled       [readback_slots] = { };
    ULONG64                               copied      [readback_slots] = { }; // Frame, 0: free

    ULONG64                               colors_frame = 0; // Coloured in
    SRWLOCK                               lock         = SRWLOCK_INIT;
    result_s                              result;
  } static picker;

  bool
  CreateResources (ID3D11Device* pDev)
  {
    auto& p = picker;

    p.cs          = nullptr;
    p.short_srv   = nullptr;
    p.short_of    = nullptr;
    p.short_slots = 0;
    p.other       = nullptr;
    p.other_uav   = nullptr;
    p.other_bytes = 0;
    p.tiles       = nullptr;
    p.tiles_uav   = nullptr;
    p.tiles_count = 0;
    p.mode       = nullptr;
    p.counts     = nullptr;
    p.counts_uav = nullptr;
    p.colors     = nullptr;
    p.colors_uav = nullptr;
    p.colors_srv = nullptr;
    p.dev        = pDev;

    memset (p.mode_now,    0xFF, sizeof (p.mode_now));
    memset (p.colors_size, 0,    sizeof (p.colors_size));
    memset (p.color_of,    0xFF, sizeof (p.color_of));
    memset (p.shown,       0,    sizeof (p.shown));

    p.colors_dirty = true;

    for ( UINT i = 0 ; i < readback_slots ; ++i )
    {
      p.counts_read [i] = nullptr;
      p.list_read   [i] = nullptr;
      p.list_bytes  [i] = 0;
      p.copied      [i] = 0;
    }

    SK_ComPtr <ID3DBlob> code, errors;

    if (FAILED (SK_D3D_Compile (picker_hlsl, sizeof (picker_hlsl) - 1, "FAR_ReflectionCubes",
                                  nullptr, nullptr,
                                  "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)))
    {
      SK_LOG0 ( ( L"Reflection cubes: could not compile the shader: %hs",
                    errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                        : "no compiler" ), L"FAR PlugIn" );
      return false;
    }

    D3D11_BUFFER_DESC mode_desc = { };
    mode_desc.ByteWidth = sizeof (mode_cb_s);
    mode_desc.Usage     = D3D11_USAGE_DEFAULT;
    mode_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

    D3D11_BUFFER_DESC count_desc = { };
    count_desc.ByteWidth = bins * 4;
    count_desc.Usage     = D3D11_USAGE_DEFAULT;
    count_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    count_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;

    D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = { };
    uav_desc.Format             = DXGI_FORMAT_R32_TYPELESS;
    uav_desc.ViewDimension      = D3D11_UAV_DIMENSION_BUFFER;
    uav_desc.Buffer.NumElements = bins;
    uav_desc.Buffer.Flags       = D3D11_BUFFER_UAV_FLAG_RAW;

    D3D11_BUFFER_DESC read_desc = { };
    read_desc.ByteWidth      = bins * 4;
    read_desc.Usage          = D3D11_USAGE_STAGING;
    read_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    bool ok =
      SUCCEEDED (pDev->CreateComputeShader       (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &p.cs.p)) &&
      SUCCEEDED (pDev->CreateBuffer              (&mode_desc,  nullptr,   &p.mode.p))       &&
      SUCCEEDED (pDev->CreateBuffer              (&count_desc, nullptr,   &p.counts.p))     &&
      SUCCEEDED (pDev->CreateUnorderedAccessView (p.counts.p,  &uav_desc, &p.counts_uav.p));

    for ( UINT i = 0 ; ok && i < readback_slots ; ++i )
      ok = SUCCEEDED (pDev->CreateBuffer (&read_desc, nullptr, &p.counts_read [i].p));

    if (! ok)
      SK_LOG0 ( ( L"Reflection cubes: could not create the shader's resources" ), L"FAR PlugIn" );

    return ok;
  }

  // FAR's tiled pass, compiled once for the device
  bool
  MakeCulling (ID3D11Device* pDev)
  {
    auto& p = picker;

    if (p.cull_dev == pDev)
      return ! p.cull_failed;

    p.cull_dev      = pDev;
    p.cull_failed   = true;
    p.cull_cs       = nullptr;
    p.cull_stats_cs = nullptr;

    static const D3D_SHADER_MACRO stats [] = { { "FAR_TILE_STATS", "1" }, { nullptr, nullptr } };

    for ( int variant = 0 ; variant < 2 ; ++variant )
    {
      SK_ComPtr <ID3DBlob> code, errors;

      // The default optimization, as the offline compiler checked: the game's math, op for op
      if (FAILED (SK_D3D_Compile (cull_hlsl, sizeof (cull_hlsl) - 1, "FAR_ReflectionCubesTiled",
                                    variant == 1 ? stats : nullptr, nullptr,
                                    "main", "cs_5_0", 0, 0, &code.p, &errors.p)))
      {
        SK_LOG0 ( ( L"Reflection cubes: could not compile the tiled pass: %hs",
                      errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                          : "no compiler" ), L"FAR PlugIn" );
        return false;
      }

      auto& cs = variant == 1 ? p.cull_stats_cs : p.cull_cs;

      if (FAILED (pDev->CreateComputeShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &cs.p)))
      {
        SK_LOG0 ( ( L"Reflection cubes: could not create the tiled pass" ), L"FAR PlugIn" );
        return false;
      }
    }

    p.cull_failed = false;

    return true;
  }

  // Debug: a result buffer like the game's (for the other pass), and the tiles' counts
  bool
  MakeCompare (ID3D11Device* pDev, ID3D11UnorderedAccessView* pOut, UINT tiles)
  {
    auto& p = picker;

    if (pOut == nullptr)
      return false;

    SK_ComPtr <ID3D11Resource> pRes;
    pOut->GetResource (&pRes.p);

    SK_ComQIPtr <ID3D11Buffer> pBuf (pRes.p);

    if (pBuf.p == nullptr)
      return false;

    D3D11_BUFFER_DESC out_desc = { };
    pBuf->GetDesc (&out_desc);

    if (p.other.p == nullptr || p.other_bytes != out_desc.ByteWidth)
    {
      p.other_uav   = nullptr;
      p.other       = nullptr;
      p.other_bytes = 0;

      D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = { };
      pOut->GetDesc (&uav_desc);

      D3D11_BUFFER_DESC desc = out_desc;
      desc.Usage          = D3D11_USAGE_DEFAULT;
      desc.BindFlags      = D3D11_BIND_UNORDERED_ACCESS;
      desc.CPUAccessFlags = 0;

      if ( FAILED (pDev->CreateBuffer              (&desc,     nullptr,   &p.other.p)) ||
           FAILED (pDev->CreateUnorderedAccessView (p.other.p, &uav_desc, &p.other_uav.p)) )
      {
        p.other_uav = nullptr;
        p.other     = nullptr;

        return false;
      }

      p.other_bytes = out_desc.ByteWidth;
    }

    if (p.tiles.p == nullptr || p.tiles_count < tiles)
    {
      p.tiles_uav   = nullptr;
      p.tiles       = nullptr;
      p.tiles_count = 0;

      D3D11_BUFFER_DESC desc = { };
      desc.ByteWidth = tiles * 4;
      desc.Usage     = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;

      D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = { };
      uav_desc.Format             = DXGI_FORMAT_R32_TYPELESS;
      uav_desc.ViewDimension      = D3D11_UAV_DIMENSION_BUFFER;
      uav_desc.Buffer.NumElements = tiles;
      uav_desc.Buffer.Flags       = D3D11_BUFFER_UAV_FLAG_RAW;

      if ( FAILED (pDev->CreateBuffer              (&desc,     nullptr,   &p.tiles.p)) ||
           FAILED (pDev->CreateUnorderedAccessView (p.tiles.p, &uav_desc, &p.tiles_uav.p)) )
      {
        p.tiles_uav = nullptr;
        p.tiles     = nullptr;

        return false;
      }

      p.tiles_count = tiles;
    }

    return true;
  }

  // The colours, as large as the game's depth
  bool
  MakeColors (ID3D11Device* pDev, UINT width, UINT height)
  {
    auto& p = picker;

    if (p.colors.p != nullptr && p.colors_size [0] == width && p.colors_size [1] == height)
      return true;

    p.colors_srv = nullptr;
    p.colors_uav = nullptr;
    p.colors     = nullptr;

    D3D11_TEXTURE2D_DESC desc = { };
    desc.Width            = width;
    desc.Height           = height;
    desc.MipLevels        = 1;
    desc.ArraySize        = 1;
    desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage            = D3D11_USAGE_DEFAULT;
    desc.BindFlags        = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;

    if ( FAILED (pDev->CreateTexture2D           (&desc,      nullptr, &p.colors.p))     ||
         FAILED (pDev->CreateUnorderedAccessView (p.colors.p, nullptr, &p.colors_uav.p)) ||
         FAILED (pDev->CreateShaderResourceView  (p.colors.p, nullptr, &p.colors_srv.p)) )
    {
      p.colors_srv = nullptr;
      p.colors_uav = nullptr;
      p.colors     = nullptr;

      return false;
    }

    p.colors_size [0] = width;
    p.colors_size [1] = height;

    return true;
  }

  // A copy of the volume list read back: each volume's box in metres and where the camera is
  //   (the rows take a point in the camera's view to the box, which is -halfExtents..halfExtents)
  void
  ReadList (result_s& r, const uint8_t* pList, UINT bytes, UINT tested)
  {
    r.tested    = tested;
    r.in_use    = 0;
    r.last_used = -1;

    for ( UINT i = 0 ; i < slots ; ++i )
    {
      auto& cube = r.cubes [i];

      cube = cube_s { };

      if ((i + 1) * 96 > bytes)
        continue;

      const float* f = reinterpret_cast <const float *> (pList + i * 96);

      const float* pos  = f;      // worldPos
      const float* rows = f + 4;  // toVolume, 4 rows of 4
      const float* half = f + 20; // halfExtents

      if (pos [3] == 0.0f)
        continue;

      cube.used = true;

      if (i < tested)
      {
        ++r.in_use;
        r.last_used = static_cast <int> (i);
      }

      bool  inside   = true;
      float distance = 0.0f;

      for ( int k = 0 ; k < 3 ; ++k )
      {
        const float* row   = rows + k * 4;
        const float  scale = sqrtf (row [0] * row [0] + row [1] * row [1] + row [2] * row [2]);
        const float  cam   = row [3]; // The camera, at the view's origin

        cube.size [k] = scale > 0.0f ? 2.0f * fabsf (half [k]) / scale : 0.0f;

        if (fabsf (cam) > fabsf (half [k]))
          inside = false;

        if (scale > 0.0f)
          distance += (cam / scale) * (cam / scale);
      }

      cube.camera_inside = inside;
      cube.distance      = sqrtf (distance);
    }
  }

  // A slot's colour: its palette entry while among the top 12, else grey
  const uint8_t*
  SlotColor (UINT slot)
  {
    const auto& p = picker;

    return (p.shown [slot] && p.color_of [slot] >= 0) ? palette [p.color_of [slot]] : grey;
  }

  // The 12 cubes that light the most of the screen (as the 1st or blended in) get a colour each:
  //   the one they had, unless a cube above them has it, else one no other of them has
  void
  AssignColors (const uint32_t* counts)
  {
    auto& p = picker;

    UINT order [slots] = { };
    UINT n             = 0;

    for ( UINT i = 0 ; i < slots ; ++i )
    {
      if (counts [i] != 0 || counts [slots + i] != 0)
        order [n++] = i;
    }

    std::sort (order, order + n, [&](UINT a, UINT b)
    {
      return counts [a] + counts [slots + a] > counts [b] + counts [slots + b];
    });

    const UINT top = std::min (n, colored);

    bool taken [colored] = { };
    bool shown [slots]   = { };

    for ( UINT k = 0 ; k < top ; ++k )
    {
      const UINT i = order [k];
      const int  c = p.color_of [i];

      shown [i] = true;

      if (c >= 0 && ! taken [c])
        taken [c] = true;
      else
        p.color_of [i] = -1;
    }

    for ( UINT k = 0 ; k < top ; ++k )
    {
      const UINT i = order [k];

      if (p.color_of [i] >= 0)
        continue;

      for ( UINT c = 0 ; c < colored ; ++c )
      {
        if (! taken [c])
        {
          taken [c]      = true;
          p.color_of [i] = static_cast <int> (c);
          break;
        }
      }

      p.colors_dirty = true;
    }

    if (memcmp (shown, p.shown, sizeof (shown)) != 0)
    {
      memcpy (p.shown, shown, sizeof (shown));
      p.colors_dirty = true;
    }
  }

  // The copies the GPU is done with, the oldest first; the newest read wins
  void
  ReadBack (ID3D11DeviceContext* pDevCtx)
  {
    auto& p = picker;

    for ( UINT pass = 0 ; pass < readback_slots ; ++pass )
    {
      int     oldest   = -1;
      ULONG64 oldest_f = 0;

      for ( UINT i = 0 ; i < readback_slots ; ++i )
      {
        if (p.copied [i] != 0 && (oldest == -1 || p.copied [i] < oldest_f))
        {
          oldest   = static_cast <int> (i);
          oldest_f = p.copied [i];
        }
      }

      if (oldest == -1)
        break;

      D3D11_MAPPED_SUBRESOURCE counts = { },
                               list   = { };

      const HRESULT hr =
        pDevCtx->Map (p.counts_read [oldest].p, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &counts);

      if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
        break;

      if (SUCCEEDED (hr))
      {
        const bool has_list =
          p.list_read [oldest].p != nullptr &&
            SUCCEEDED (pDevCtx->Map (p.list_read [oldest].p, 0, D3D11_MAP_READ, 0, &list));

        AcquireSRWLockExclusive (&p.lock);

        auto& r = p.result;

        memcpy (r.counts, counts.pData, sizeof (r.counts));

        AssignColors (r.counts);

        for ( UINT i = 0 ; i < slots ; ++i )
        {
          const uint8_t* c = SlotColor (i);

          r.swatch [i] = IM_COL32 (c [0], c [1], c [2], 255);
        }

        r.frame    = oldest_f;
        r.width    = p.colors_size [0];
        r.height   = p.colors_size [1];
        r.compared = p.compared [oldest];
        r.tiled    = p.tiled    [oldest];

        if (has_list)
          ReadList (r, static_cast <const uint8_t *> (list.pData), p.list_bytes [oldest], p.tested [oldest]);

        ReleaseSRWLockExclusive (&p.lock);

        if (has_list)
          pDevCtx->Unmap (p.list_read [oldest].p, 0);

        pDevCtx->Unmap (p.counts_read [oldest].p, 0);
      }

      p.copied [oldest] = 0;
    }
  }

}

// FAR's tiled pass picks in the game's place (Faster Reflection Cubes on, 2021+ code, the pass
//   made): Global Illumination Quality and Minimum Light Extent are left out then, since Ultra
//     costs about what Off does and both would only drop cubes
bool
SK_FAR_ReflectionCubes_Tiled (void)
{
  return __FAR_FastReflectionCubes && (! game_state.is2017 ()) && ! picker.cull_failed;
}

// In place of a dispatch on the immediate context: if it is the game's picker, FAR's tiled pass
//   picks instead (Faster Reflection Cubes), and the debug pass runs after it.  False: not the
//     picker, or nothing to do; the game's dispatch runs as it is.
bool
SK_FAR_ReflectionCubes_Dispatch ( ID3D11DeviceContext* pDevCtx, ID3D11ComputeShader* pCS,
                                  UINT                 groups_x, UINT                 groups_y,
                                  UINT                 groups_z )
{
  auto& p = picker;

  const bool fast    = __FAR_FastReflectionCubes;
  const bool overlay = __FAR_ReflectionCubeOverlay;
  const int  solo    = __FAR_ReflectionCubeSolo;

  const int  cut     = __FAR_ReflectionCubeSlots;

  if ((! fast) && (! overlay) && solo < 0 && cut <= 0)
    return false;

  if (pCS == nullptr)
    return false;

  if (p.game_cs.p == nullptr)
  {
    uint32_t crc  = 0;
    UINT     size = sizeof (crc);

    if ( FAILED (pCS->GetPrivateData (SKID_D3D11KnownShaderCrc32c, &size, &crc)) ||
         size != sizeof (crc) || crc != picker_crc )
      return false;

    p.game_cs = pCS;
  }

  else if (pCS != p.game_cs.p)
    return false;

  if (pDevCtx->GetType () != D3D11_DEVICE_CONTEXT_IMMEDIATE)
    return false;

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  if (pDev.p == nullptr)
    return false;

  // The game's depth and volume list, as its pass has them
  SK_ComPtr <ID3D11ShaderResourceView> srvs [2];
  pDevCtx->CSGetShaderResources (0, 2, &srvs [0].p);

  if (srvs [0].p == nullptr || srvs [1].p == nullptr)
    return false;

  // Slots the game's pass tests: the view's elements; FAR's pass holds up to 128
  D3D11_SHADER_RESOURCE_VIEW_DESC list_view = { };
  srvs [1]->GetDesc (&list_view);

  const UINT full_slots =
    list_view.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX ? list_view.BufferEx.NumElements
                                                            : list_view.Buffer.NumElements;

  // Once: what kind of buffer the game keeps the list in, and how the game fills it
  if (! p.list_logged)
  {
    p.list_logged = true;

    SK_ComPtr <ID3D11Resource> pRes;
    srvs [1]->GetResource (&pRes.p);

    SK_ComQIPtr <ID3D11Buffer> pBuf (pRes.p);

    if (pBuf.p != nullptr)
    {
      D3D11_BUFFER_DESC desc = { };
      pBuf->GetDesc (&desc);

      SK_LOG0 ( ( L"Reflection cubes: the volume list is a %u-byte buffer (usage %u, CPU access %x, bind %x, "
                  L"misc %x, stride %u); the pass's view of it has %u slots",
                    desc.ByteWidth, desc.Usage, desc.CPUAccessFlags, desc.BindFlags, desc.MiscFlags,
                      desc.StructureByteStride, full_slots ), L"FAR PlugIn" );
    }
  }

  // Debug: the list cut short, as Global Illumination Quality cuts the pass's view of it
  SK_ComPtr <ID3D11ShaderResourceView> short_srv;

  if (cut > 0 && static_cast <UINT> (cut) < full_slots)
  {
    SK_ComPtr <ID3D11Resource> pRes;
    srvs [1]->GetResource (&pRes.p);

    if (p.short_srv.p == nullptr || p.short_of != pRes.p || p.short_slots != static_cast <UINT> (cut))
    {
      p.short_srv   = nullptr;
      p.short_of    = pRes.p;
      p.short_slots = static_cast <UINT> (cut);

      D3D11_SHADER_RESOURCE_VIEW_DESC desc = list_view;

      if (desc.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX)
        desc.BufferEx.NumElements = static_cast <UINT> (cut);
      else
        desc.Buffer.NumElements   = static_cast <UINT> (cut);

      if (FAILED (pDev->CreateShaderResourceView (pRes.p, &desc, &p.short_srv.p)))
        p.short_srv = nullptr;
    }

    short_srv = p.short_srv;
  }

  const UINT tested   = short_srv.p != nullptr ? static_cast <UINT> (cut) : full_slots;
  const bool can_tile = full_slots <= slots && MakeCulling (pDev.p);
  const bool tiled    = fast && can_tile;
  const bool debug    = overlay || solo >= 0;

  // Only the pass the game's materials read: FAR's tiled one, or the game's on a shorter list
  if (! debug)
  {
    if ((! tiled) && short_srv.p == nullptr)
      return false;

    if (short_srv.p != nullptr)
      pDevCtx->CSSetShaderResources (1, 1, &short_srv.p);

    if (tiled)
      pDevCtx->CSSetShader (p.cull_cs.p, nullptr, 0);

    _D3D11_Dispatch_Original (pDevCtx, groups_x, groups_y, groups_z);

    if (tiled)
      pDevCtx->CSSetShader (pCS, nullptr, 0);

    if (short_srv.p != nullptr)
      pDevCtx->CSSetShaderResources (1, 1, &srvs [1].p);

    return true;
  }

  if (p.dev != pDev.p || p.cs.p == nullptr)
  {
    if (! (p.failed && p.dev == pDev.p))
      p.failed = ! CreateResources (pDev.p);

    if (p.failed)
      return false;
  }

  if (overlay)
    ReadBack (pDevCtx);

  SK_ComPtr <ID3D11Resource> pDepth, pList;
  srvs [0]->GetResource (&pDepth.p);
  srvs [1]->GetResource (&pList.p);

  D3D11_TEXTURE2D_DESC depth_desc = { };

  if (! SK_FAR_GetTex2DDesc (pDepth.p, &depth_desc))
    return false;

  const UINT width  = depth_desc.Width,
             height = depth_desc.Height;

  if (overlay && ! MakeColors (pDev.p, width, height))
    return false;

  // The compute stage's state FAR changes, kept
  SK_ComPtr <ID3D11Buffer>              old_cb;
  SK_ComPtr <ID3D11UnorderedAccessView> old_uav [5];

  pDevCtx->CSGetConstantBuffers      (1, 1, &old_cb.p);
  pDevCtx->CSGetUnorderedAccessViews (0, 5, &old_uav [0].p);

  // While the overlay shows, both passes run: the other one into a buffer of FAR's, compared
  const UINT tiles =
    std::max ( groups_x * groups_y, ((width + tile_w - 1) / tile_w) * ((height + tile_h - 1) / tile_h) );

  const bool compare =
    overlay && can_tile && MakeCompare (pDev.p, old_uav [0].p, tiles);

  const UINT mode [4] = {
    (overlay ? 1u : 0u) | (solo >= 0 ? 2u : 0u) | (compare ? 4u : 0u) |
      (compare && __FAR_ReflectionCubeView == 1 ? 8u : 0u),
    static_cast <UINT> (std::max (solo, 0)),
    width, height
  };

  if (memcmp (mode, p.mode_now, sizeof (mode)) != 0 || p.colors_dirty)
  {
    static mode_cb_s cb = { };

    memcpy (cb.mode, mode, sizeof (mode));

    for ( UINT i = 0 ; i < slots ; ++i )
    {
      const uint8_t* c = SlotColor (i);

      cb.colors [i][0] = c [0] / 255.0f;
      cb.colors [i][1] = c [1] / 255.0f;
      cb.colors [i][2] = c [2] / 255.0f;
      cb.colors [i][3] = 1.0f;
    }

    for ( UINT i = 0 ; i < ramp_steps ; ++i )
    {
      cb.test_colors [i][0] = ramp [i][0] / 255.0f;
      cb.test_colors [i][1] = ramp [i][1] / 255.0f;
      cb.test_colors [i][2] = ramp [i][2] / 255.0f;
      cb.test_colors [i][3] = 1.0f;
    }

    pDevCtx->UpdateSubresource (p.mode.p, 0, nullptr, &cb, 0, 0);
    memcpy (p.mode_now, mode, sizeof (mode));

    p.colors_dirty = false;
  }

  // A free copy slot (all still in use: the GPU is a few frames behind, count again later)
  int free_slot = -1;

  for ( UINT i = 0 ; overlay && i < readback_slots ; ++i )
  {
    if (p.copied [i] == 0)
    {
      free_slot = static_cast <int> (i);
      break;
    }
  }

  // The result the game's materials read (on the list cut short, if so)
  if (short_srv.p != nullptr)
    pDevCtx->CSSetShaderResources (1, 1, &short_srv.p);

  if (tiled)
  {
    if (compare)
      pDevCtx->CSSetUnorderedAccessViews (4, 1, &p.tiles_uav.p, nullptr);

    pDevCtx->CSSetShader (compare ? p.cull_stats_cs.p : p.cull_cs.p, nullptr, 0);
  }

  _D3D11_Dispatch_Original (pDevCtx, groups_x, groups_y, groups_z);

  if (short_srv.p != nullptr)
    pDevCtx->CSSetShaderResources (1, 1, &srvs [1].p);

  // The other pass, into FAR's buffer (on the whole list)
  if (compare)
  {
    pDevCtx->CSSetUnorderedAccessViews (0, 1, &p.other_uav.p, nullptr);

    if (tiled)
      pDevCtx->CSSetShader (pCS, nullptr, 0);

    else
    {
      pDevCtx->CSSetUnorderedAccessViews (4, 1, &p.tiles_uav.p, nullptr);
      pDevCtx->CSSetShader               (p.cull_stats_cs.p,  nullptr, 0);
    }

    _D3D11_Dispatch_Original (pDevCtx, groups_x, groups_y, groups_z);
  }

  // FAR's debug pass
  static constexpr UINT clear [4] = { 0, 0, 0, 0 };

  if (overlay)
    pDevCtx->ClearUnorderedAccessViewUint (p.counts_uav.p, clear);

  ID3D11UnorderedAccessView* uavs [5] = {
    old_uav [0].p, p.colors_uav.p, p.counts_uav.p,
    compare ? p.other_uav.p : nullptr,
    compare ? p.tiles_uav.p : nullptr
  };

  pDevCtx->CSSetShader               (p.cs.p, nullptr, 0);
  pDevCtx->CSSetConstantBuffers      (1, 1, &p.mode.p);
  pDevCtx->CSSetUnorderedAccessViews (0, 5, uavs, nullptr);

  _D3D11_Dispatch_Original (pDevCtx, (width + 15) / 16, (height + 15) / 16, 1);

  ID3D11UnorderedAccessView* keep_uav [5] = {
    old_uav [0].p, old_uav [1].p, old_uav [2].p, old_uav [3].p, old_uav [4].p
  };

  pDevCtx->CSSetShader               (pCS,      nullptr, 0);
  pDevCtx->CSSetConstantBuffers      (1, 1, &old_cb.p);
  pDevCtx->CSSetUnorderedAccessViews (0, 5, keep_uav, nullptr);

  if (! overlay)
    return true;

  p.colors_frame = SK_GetFramesDrawn ();

  if (free_slot == -1)
    return true;

  // The volume list as the pass read it, copied into a buffer of the same kind
  SK_ComPtr <ID3D11Buffer> pListBuf;

  if (pList.p != nullptr)
    pList->QueryInterface <ID3D11Buffer> (&pListBuf.p);

  if (pListBuf.p != nullptr)
  {
    D3D11_BUFFER_DESC list_desc = { };
    pListBuf->GetDesc (&list_desc);

    if (p.list_read [free_slot].p == nullptr || p.list_bytes [free_slot] != list_desc.ByteWidth)
    {
      D3D11_BUFFER_DESC read_desc = list_desc;

      read_desc.Usage          = D3D11_USAGE_STAGING;
      read_desc.BindFlags      = 0;
      read_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

      p.list_read  [free_slot] = nullptr;
      p.list_bytes [free_slot] = 0;

      if (SUCCEEDED (pDev->CreateBuffer (&read_desc, nullptr, &p.list_read [free_slot].p)))
        p.list_bytes [free_slot] = list_desc.ByteWidth;
    }

    if (p.list_read [free_slot].p != nullptr)
      pDevCtx->CopyResource (p.list_read [free_slot].p, pListBuf.p);
  }

  pDevCtx->CopyResource (p.counts_read [free_slot].p, p.counts.p);

  p.tested   [free_slot] = tested;
  p.compared [free_slot] = compare;
  p.tiled    [free_slot] = tiled;
  p.copied   [free_slot] = SK_GetFramesDrawn ();

  return true;
}

// Every frame (SK's plug-in window hook): the colours over the screen, and the legend
void
SK_FAR_DrawReflectionCubeOverlayImGui (void)
{
  auto& p = picker;

  if ((! __FAR_ReflectionCubeOverlay) || p.colors_srv.p == nullptr)
    return;

  // Coloured this frame or the last (not while the game does not pick, e.g. in menus)
  if (SK_GetFramesDrawn () > p.colors_frame + 1)
    return;

  auto& rb = SK_GetCurrentRenderBackend ();

  if (rb.api != SK_RenderAPI::D3D11)
    return;

  SK_ComQIPtr <ID3D11Device> pDev (rb.device);

  if (pDev.p != p.dev)
    return;

  const ImVec2 size = ImGui::GetIO ().DisplaySize;
  ImDrawList*  draw = ImGui::GetBackgroundDrawList ();

  draw->AddImage ( (ImTextureID)p.colors_srv.p, ImVec2 (0.0f, 0.0f), size,
                     ImVec2 (0.0f, 0.0f), ImVec2 (1.0f, 1.0f), IM_COL32 (255, 255, 255, 140) );

  result_s r;

  AcquireSRWLockShared (&p.lock);
  r = p.result;
  ReleaseSRWLockShared (&p.lock);

  const float  line = ImGui::GetTextLineHeightWithSpacing ();
  const ImVec2 at (size.x * 0.02f, size.y * 0.50f);

  char text [256] = { };

  auto Text = [&](ImVec2 pos, ImU32 color, const char* str)
  {
    draw->AddText (ImVec2 (pos.x + 1.0f, pos.y + 1.0f), IM_COL32 (0, 0, 0, 220), str);
    draw->AddText (pos,                                 color,                   str);
  };

  float y = at.y;

  const bool tile_view = __FAR_ReflectionCubeView == 1 && r.compared;

  Text ( ImVec2 (at.x, y), IM_COL32_WHITE,
           tile_view ? "Reflection cubes: the volumes FAR's tiled pass tests in each tile"
                     : "Reflection cubes: the one each pixel reads" );
  y += line;

  if (r.frame == 0 || r.width == 0 || r.height == 0)
    return;

  const double pixels = static_cast <double> (r.width) * r.height;

  snprintf ( text, sizeof (text),
               "The game's pass tests %u slots for each of %.1f million pixels; %u of them hold a volume, the last at slot %d",
                 r.tested, pixels / 1e6, r.in_use, r.last_used );
  Text (ImVec2 (at.x, y), IM_COL32 (210, 210, 210, 255), text);
  y += line;

  // FAR's tiled pass: what it tests, and whether it gives the game's result
  if (r.compared)
  {
    const double near_px = std::max (1.0, pixels - r.counts [bin_beyond]);

    snprintf ( text, sizeof (text),
                 "FAR's tiled pass tests %.2f volumes for each pixel nearer than 2000 m (the game's own limit "
                 "alone leaves %.2f)", r.counts [bin_tests] / near_px, r.counts [bin_cands] / near_px );
    Text (ImVec2 (at.x, y), IM_COL32 (210, 210, 210, 255), text);
    y += line;

    const uint32_t compared = std::max (1u, r.counts [bin_compared]);

    snprintf ( text, sizeof (text),
                 "%s: the game reads %s pass; the same as %s at %.4f %% of the pixels (%u differ, %u in the cubes read)",
                   r.tiled ? "Faster Reflection Cubes on" : "Faster Reflection Cubes off",
                   r.tiled ? "FAR's"                      : "its own",
                   r.tiled ? "the game's pass"            : "FAR's tiled pass",
                     100.0 * (compared - r.counts [bin_differ]) / compared,
                       r.counts [bin_differ], r.counts [bin_differ_cube] );
    Text ( ImVec2 (at.x, y), r.counts [bin_differ] == 0 ? IM_COL32 (120, 235, 120, 255)
                                                        : IM_COL32 (255, 150,  60, 255), text );
    y += line;
  }

  if (__FAR_ReflectionCubeSlots > 0)
  {
    snprintf ( text, sizeof (text), "The pass the game reads sees only the first %d slots, as Global Illumination "
                                    "Quality would (FAR.ReflectionCubeSlots; 0: all)", __FAR_ReflectionCubeSlots );
    Text (ImVec2 (at.x, y), IM_COL32 (255, 200, 80, 255), text);
    y += line;
  }

  if (__FAR_ReflectionCubeSolo >= 0)
  {
    snprintf ( text, sizeof (text), "Every pixel reads cube %d (FAR.ReflectionCubeSolo; -1: the game's choice)",
                 __FAR_ReflectionCubeSolo );
    Text (ImVec2 (at.x, y), IM_COL32 (255, 200, 80, 255), text);
    y += line;
  }

  // The colours of the tile view, and the share of the near pixels each has
  if (tile_view)
  {
    const double near_px = std::max (1.0, pixels - r.counts [bin_beyond]);

    double share [ramp_steps] = { };

    for ( UINT k = 0 ; k < hist_bins ; ++k )
      share [Bucket (k)] += r.counts [bin_hist + k] / near_px;

    Text (ImVec2 (at.x, y), IM_COL32 (210, 210, 210, 255), "Volumes tested (share of the near pixels):");
    y += line;

    float x = at.x;

    for ( UINT i = 0 ; i < ramp_steps ; ++i )
    {
      draw->AddRectFilled ( ImVec2 (x, y + 2.0f), ImVec2 (x + line - 4.0f, y + line - 2.0f),
                              IM_COL32 (ramp [i][0], ramp [i][1], ramp [i][2], 255) );

      snprintf (text, sizeof (text), "%s: %.1f %%", ramp_label [i], 100.0 * share [i]);
      Text (ImVec2 (x + line, y), IM_COL32_WHITE, text);

      x += line + ImGui::CalcTextSize (text).x + line;
    }

    y += line;

    Text ( ImVec2 (at.x, y), IM_COL32 (210, 210, 210, 255),
             "0: no volume near enough for the game to pick (cube 0 read).  Darker lines: the 32 x 18 pixel tiles." );
    y += line;

    Text ( ImVec2 (at.x, y), IM_COL32 (210, 210, 210, 255),
             "White: a pixel where the two passes differ.  Clear: 2000 m or further, the sky too (not tested)." );

    return;
  }

  // The cubes in use, the most pixels first
  UINT order [slots] = { };
  UINT shown         = 0;

  for ( UINT i = 0 ; i < slots ; ++i )
  {
    if (r.counts [i] != 0 || r.counts [slots + i] != 0)
      order [shown++] = i;
  }

  std::sort (order, order + shown, [&](UINT a, UINT b)
  {
    return r.counts [a] + r.counts [slots + a] > r.counts [b] + r.counts [slots + b];
  });

  constexpr UINT max_lines = colored;

  for ( UINT n = 0 ; n < std::min (shown, max_lines) ; ++n )
  {
    const UINT    i    = order [n];
    const cube_s& cube = r.cubes [i];

    draw->AddRectFilled (ImVec2 (at.x, y + 2.0f), ImVec2 (at.x + line - 4.0f, y + line - 2.0f), r.swatch [i]);

    int len =
      snprintf ( text, sizeof (text), "Cube %u: %.1f %% of the screen", i, 100.0 * r.counts [i] / pixels );

    if (r.counts [slots + i] != 0 && len > 0 && len < (int)sizeof (text))
      len += snprintf ( text + len, sizeof (text) - len, " (and blended into %.1f %% more)",
                          100.0 * r.counts [slots + i] / pixels );

    if (cube.used && len > 0 && len < (int)sizeof (text))
      len += snprintf ( text + len, sizeof (text) - len, "; a %.0f x %.0f x %.0f m box %s",
                          cube.size [0], cube.size [1], cube.size [2],
                          cube.camera_inside ? "the camera is in" : "" );

    if (cube.used && (! cube.camera_inside) && len > 0 && len < (int)sizeof (text))
      snprintf ( text + len, sizeof (text) - len, "%.0f m from the camera", cube.distance );

    if ((! cube.used) && len > 0 && len < (int)sizeof (text))
      snprintf ( text + len, sizeof (text) - len, i == 0 ? "; the default (no volume)" : "; no volume" );

    Text (ImVec2 (at.x + line + 2.0f, y), IM_COL32_WHITE, text);
    y += line;
  }

  if (shown > max_lines)
  {
    snprintf (text, sizeof (text), "... and %u more cubes (grey)", shown - max_lines);
    Text (ImVec2 (at.x, y), IM_COL32 (210, 210, 210, 255), text);
    y += line;
  }

  snprintf ( text, sizeof (text),
               "Mixed colours: two cubes blended.  Darker: outside every volume (%.1f %%; the nearest one is read).",
                 100.0 * r.counts [bin_outside] / pixels );
  Text (ImVec2 (at.x, y), IM_COL32 (210, 210, 210, 255), text);
  y += line;

  snprintf ( text, sizeof (text),
               "White lines: where the cube changes.  Clear: 2000 m or further, the sky too (%.1f %%; cube 0).",
                 100.0 * r.counts [bin_beyond] / pixels );
  Text (ImVec2 (at.x, y), IM_COL32 (210, 210, 210, 255), text);
}
