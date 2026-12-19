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
// NieR:Automata - Faster Sun Shadows (part of the FAR plug-in)
//
//   The sun's shadow map has four parts, one per cascade, each a square on the ground as the sun sees
//     it: 10-20 m wide around the view for the 1st, over a kilometre for the last.  The game draws an
//       object into the cascades its distance from the camera falls in, and with Shadow Cascades at
//         Sharpest into every nearer one too, whether or not any of it lies in the square.  Outside of
//           it nothing is drawn, but each of these draws still takes 0.4 us of the thread that draws,
//             which has the most to do in the City Ruins (more than half of 3,400 draws there).
//
//   FAR looks where the object is and skips the draws whose square it does not touch, so the shadow map
//     stays the same to the last texel:
//
//     - When the game queues an object's shadows (exe+84834a calls exe+8487b0; Steam's 2026 build), at
//         the end of a frame, FAR notes the box around it, in the world (Note).  For the map's own models,
//           which do not move, the box of the part the game draws, and a metre more for plants in the
//             wind.  For all others the model's, half as large again and 2 m: their parts move on
//               their own.
//     - The next frame draws them, with the cascades the game has set up by then.  The queue calls a
//         function for each object and cascade (exe+845f00, and exe+845fc0 for the depth that water
//           reads); FAR's is called in its place, and passes the call on if the box touches the square.
//
//   The notes are in a ring: the object's record in the queue has 4 unused bytes (+1Ch), which hold the
//     note's number, and the note has the record's address.  One that does not match is not used.
//
//   The game's code changes by three 4-byte offsets, each in one atomic store, to FAR's code in memory
//     near the game's, which stays (the queue may hold its address across a reload) and goes on to the
//       game's own functions without FAR.
//
//   FAR.Debug sunshadows: how many draws were skipped.  FAR.Debug sunshadows check <frames>: does the
//     ones it would skip after all, and has the GPU count what they draw (it should be nothing).
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Shadows"
#endif

#include "patching.h"

#include <deque>
#include <map>
#include <mutex>

bool __FAR_FastSunShadows = far_framerate_defaults.fast_sun_shadows; // FAR.FastSunShadows

namespace
{
  // The end of an object's part in the queue: the sun shadows' call, exe+8487b0 (the queue, the record,
  //   the model, the draw's data)
  constexpr const char* cast_pattern =
    "4D 8B CE 4C 8B C7 48 8B D3 48 8B CE E8 ?? ?? ?? ?? 4C 8B 74 24 40";

  // In it, for each cascade: lea r9, [exe+845f00] | ... | call (queue it)
  constexpr const char* depth_pattern =
    "4C 8D 0D ?? ?? ?? ?? 8B 94 24 80 00 00 00 48 8D 0D ?? ?? ?? ?? 40 88 7C 24 28 45 8B C4 48 89 6C "
    "24 20 74 02 FF C2 E8";

  // ... then the pass of the other one by the first's: 2Fh, 35h, 3Bh, 41h for the cascades
  constexpr const char* passes_pattern =
    "BA 31 00 00 00 83 F8 2F 74 20 83 F8 35 74 16 83 F8 3B 74 0A 83 F8 41 75 11";

  // ... and mov r8d, [rsi+0Ch] | lea r9, [exe+845fc0] | ...
  constexpr const char* water_pattern =
    "44 8B 46 0C 4C 8D 0D ?? ?? ?? ?? 40 88 7C 24 28 48 8D 0D";

  // The frame: the cascades' setup, lea rcx, [the shadows' object] | call exe+797930
  constexpr const char* setup_pattern =
    "85 C0 75 05 E8 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? E8";

  constexpr int first_pass    = 0x2F;
  constexpr int passes_each   = 6;
  constexpr int cascades      = 4;
  constexpr int proj_offset   = 0x1B0; // of the shadows' object: the cascades' projections, then
  constexpr int view_offset   = 0x2B0; //   their light views, 4x4 each

  using cast_pfn = void (*) (void* queue, uint8_t* record, uint8_t* model, uint8_t* data);
  using draw_pfn = void (*) (void* ctx, const uint8_t* key, uint8_t** data, void* r9);

  // The page near the game's code: what FAR's code there jumps to
  struct page_s
  {
    cast_pfn cast;
    draw_pfn depth;
    draw_pfn water;
  };

  struct
  {
    bool          searched  = false;
    bool          found     = false;
    bool          installed = false;
    page_s*       page      = nullptr;
    const float*  matrices  = nullptr; // the shadows' object

    uint8_t*      at    [3] = { };     // the offsets: the call's, the two lea's
    int32_t       game  [3] = { };
    int32_t       far_  [3] = { };

    cast_pfn      cast      = nullptr; // the game's
    draw_pfn      depth     = nullptr;
    draw_pfn      water     = nullptr;
  } site;

  struct alignas (32) note_s
  {
    float          centre [3];
    float          half   [3];
    const uint8_t* record;     // nullptr: not known
  };

  static_assert (sizeof (note_s) == 32);

  constexpr LONG notes_count = 32768; // some 38 frames' worth in the City Ruins (850 each)

  alignas (64) note_s        notes [notes_count];
  alignas (64) volatile LONG notes_next = 0;

  // Only the thread that draws writes these
  struct counts_s
  {
    uint32_t draws   [cascades] = { };
    uint32_t skipped [cascades] = { };
    uint32_t unknown            = 0;
    uint32_t frames             = 0;
  } counts;

  struct type_s
  {
    uint32_t draws = 0, skipped = 0, wrong = 0;
  };

  volatile LONG                  check_left = 0;       // frames
  ID3D11DeviceContext* volatile  check_ctx  = nullptr; // not held
  std::mutex                     check_lock;           // the results: the console reads them
  std::map <uint32_t, type_s>    types;                // while checking

  struct checked_s
  {
    SK_ComPtr <ID3D11Query> samples;
    SK_ComPtr <ID3D11Query> primitives;
    note_s                  note;
    uint32_t                type;
    int                     cascade;
  };

  std::deque  <checked_s> checking;
  std::vector <checked_s> check_spare;
  uint32_t                check_done  = 0;
  uint32_t                check_wrong = 0;
  std::string             check_text;

  uint32_t
  ModelType (const uint8_t* record)
  {
    const uint8_t* instances = *reinterpret_cast <uint8_t * const *> (record    + 8);
    const uint8_t* model     = *reinterpret_cast <uint8_t * const *> (instances + 0x188);
    const uint8_t* files     = *reinterpret_cast <uint8_t * const *> (model     + 0x20);

    return *reinterpret_cast <const uint32_t *> (files + 0x5B8);
  }

  // The box around what a record draws, in the world.  On the threads that fill the queue, while
  //   nothing moves
  void
  Note (uint8_t* record)
  {
    const uint8_t* instances = *reinterpret_cast <uint8_t * const *> (record + 8);

    const LONG number = InterlockedIncrement (&notes_next);
    note_s&    n      = notes [number & (notes_count - 1)];

    *reinterpret_cast <LONG *> (record + 0x1C) = number;

    // The game has no box for the model: not skipped
    if ((*reinterpret_cast <const uint32_t *> (instances + 0x190) & 0x20000000) == 0)
    {
      n.record = nullptr;
      return;
    }

    n.record = record;

    const int      part  = *reinterpret_cast <const int32_t  *> (record    + 0x4C); // -1: several
    const uint8_t* first = *reinterpret_cast <uint8_t * const *> (instances + 0x180);

    // One part of a map model (9xxxxh) that is in one place: the part's box, in the model's space (70h
    //   each, centre at +20h, half at +30h), put there
    if ( part >= 0 && part < *reinterpret_cast <const int32_t *> (instances + 0x18) &&
         first != nullptr && *reinterpret_cast <uint8_t * const *> (first + 0x18) == nullptr &&
         (ModelType (record) >> 16) == 9 )
    {
      const uint8_t* instance = *reinterpret_cast <uint8_t * const *> (first    + 8);
      const float*   m        = *reinterpret_cast <float   * const *> (instance + 0x20);
      const float*   box      =  reinterpret_cast <const float *> (
                                *reinterpret_cast <uint8_t * const *> (instances + 0x10) + part * 0x70 + 0x20);

      if (m != nullptr)
      {
        for (int i = 0; i < 3; ++i)
        {
          n.centre [i] = box [0] * m [i] + box [1] * m [4 + i] + box [2] * m [8 + i] + m [12 + i];
          n.half   [i] = box [4] * fabsf (m [    i]) +
                         box [5] * fabsf (m [4 + i]) +
                         box [6] * fabsf (m [8 + i]) + 1.0f;
        }

        return;
      }
    }

    // The model's, around all its places this frame
    const float* centre = reinterpret_cast <const float *> (instances + 0xB0);
    const float* half   = reinterpret_cast <const float *> (instances + 0xC0);

    for (int i = 0; i < 3; ++i)
    {
      n.centre [i] = centre [i];
      n.half   [i] = half   [i] * 1.5f + 2.0f;
    }
  }

  void
  Cast (void* queue, uint8_t* record, uint8_t* model, uint8_t* data)
  {
    Note (record);

    site.cast (queue, record, model, data);
  }

  // Whether the box lies outside the cascade's square, as the sun sees both
  bool
  Outside (const note_s& n, int cascade)
  {
    const float* p = site.matrices + proj_offset / 4 + cascade * 16;
    const float* v = site.matrices + view_offset / 4 + cascade * 16;

    if (p [15] != 1.0f) // not a parallel projection
      return false;

    auto beyond = [&](int i)
    {
      const float at   = n.centre [0] * v [i] + n.centre [1] * v [4 + i] + n.centre [2] * v [8 + i] + v [12 + i];
      const float half = n.half [0] * fabsf (v [i]) + n.half [1] * fabsf (v [4 + i]) + n.half [2] * fabsf (v [8 + i]);

      return fabsf (at * p [i * 5] + p [12 + i]) - half * fabsf (p [i * 5]) > 1.0f;
    };

    return beyond (0) || beyond (1);
  }

  void
  Checked (draw_pfn game, void* ctx, const uint8_t* key, uint8_t** data, void* r9, const note_s& n, int cascade)
  {
    ID3D11DeviceContext* dev_ctx = check_ctx;

    checked_s c;

    if (! check_spare.empty ())
    {
      c = check_spare.back ();
          check_spare.pop_back ();
    }

    else if (checking.size () < 100000)
    {
      SK_ComPtr <ID3D11Device> pDev;
      dev_ctx->GetDevice (&pDev.p);

      D3D11_QUERY_DESC desc = { D3D11_QUERY_OCCLUSION, 0 };
      pDev->CreateQuery (&desc, &c.samples.p);

      desc.Query = D3D11_QUERY_PIPELINE_STATISTICS;
      pDev->CreateQuery (&desc, &c.primitives.p);
    }

    if (c.samples.p == nullptr || c.primitives.p == nullptr)
      return game (ctx, key, data, r9);

    c.note    = n;
    c.type    = ModelType (*data);
    c.cascade = cascade;

    dev_ctx->Begin (c.samples.p);
    dev_ctx->Begin (c.primitives.p);

    game (ctx, key, data, r9);

    dev_ctx->End   (c.primitives.p);
    dev_ctx->End   (c.samples.p);

    checking.push_back (c);
  }

  void
  Draw (draw_pfn game, void* ctx, const uint8_t* key, uint8_t** data, void* r9)
  {
    const unsigned pass = key [1] - first_pass;

    if (pass >= static_cast <unsigned> (passes_each * cascades))
      return game (ctx, key, data, r9);

    const int      cascade = static_cast <int> (pass / passes_each);
    const uint8_t* record  = *data;
    const note_s&  n       = notes [*reinterpret_cast <const LONG *> (record + 0x1C) & (notes_count - 1)];

    const bool known = n.record == record;
    const bool skip  = known && Outside (n, cascade);

    counts.draws   [cascade] += 1;
    counts.skipped [cascade] += skip  ? 1 : 0;
    counts.unknown           += known ? 0 : 1;

    if (check_left > 0)
    {
      {
        std::scoped_lock _ (check_lock);

        auto& t = types [ModelType (record)];

        t.draws   += 1;
        t.skipped += skip ? 1 : 0;
      }

      if (skip && check_ctx != nullptr)
        return Checked (game, ctx, key, data, r9, n, cascade);
    }

    if (! skip)
      game (ctx, key, data, r9);
  }

  void Depth (void* ctx, const uint8_t* key, uint8_t** data, void* r9) { Draw (site.depth, ctx, key, data, r9); }
  void Water (void* ctx, const uint8_t* key, uint8_t** data, void* r9) { Draw (site.water, ctx, key, data, r9); }

  bool
  Find (void)
  {
    if (site.searched)
      return site.found;

    site.searched = true;

    if (game_state.is2017 ())
      return false;

    patch_site_s cast   { "sun shadows' call",      cast_pattern,   13 },
                 depth  { "sun shadows' draw",      depth_pattern,   3 },
                 passes { "sun shadows' passes",    passes_pattern,  0 },
                 water  { "water's shadows' draw",  water_pattern,   7 },
                 setup  { "sun shadows' cascades",  setup_pattern,   9 };

    if (! (FindSite (cast) && FindSite (depth) && FindSite (passes) && FindSite (water) && FindSite (setup)))
      return false;

    // Both lea's belong to the function the call goes to
    const uint8_t* fn = cast.addr + 4 + *reinterpret_cast <const int32_t *> (cast.addr);

    if (depth.addr < fn || depth.addr > fn + 0x200 || water.addr < fn || water.addr > fn + 0x240)
    {
      SK_LOGi0 (L"The sun shadows' draws are not where their call goes: no Faster Sun Shadows");
      return false;
    }

    site.matrices = reinterpret_cast <const float *> (DecodeRipTarget (setup.addr, 3, 7));

    site.at [0] = cast.addr;
    site.at [1] = depth.addr;
    site.at [2] = water.addr;

    // Each offset must be patchable in one store
    for (const uint8_t* at : site.at)
    {
      const uintptr_t a = reinterpret_cast <uintptr_t> (at);

      if (! ((a & 7) <= 4 || (a & 15) <= 12))
      {
        SK_LOGi0 (L"The sun shadows' code can not be patched in one store: no Faster Sun Shadows");
        return false;
      }
    }

    uint8_t* code = AllocNear (reinterpret_cast <uintptr_t> (cast.addr), 4096);

    if (code == nullptr)
      return false;

    for (int i = 0; i < 3; ++i)
      memcpy (&site.game [i], site.at [i], 4);

    site.cast  = reinterpret_cast <cast_pfn> (site.at [0] + 4 + site.game [0]);
    site.depth = reinterpret_cast <draw_pfn> (site.at [1] + 4 + site.game [1]);
    site.water = reinterpret_cast <draw_pfn> (site.at [2] + 4 + site.game [2]);

    site.page  = reinterpret_cast <page_s *> (code);

    *site.page = { Cast, Depth, Water };

    const void* const targets [3] = { &site.page->cast, &site.page->depth, &site.page->water };

    emitter_s e { code + 64 };

    for (int i = 0; i < 3; ++i)
    {
      site.far_ [i] = static_cast <int32_t> (e.p - (site.at [i] + 4));

      e.bytes ({ 0xFF, 0x25 }); e.rip (targets [i]); // jmp [FAR's function, or the game's]
      e.bytes ({ 0xCC, 0xCC });
    }

    FlushInstructionCache (GetCurrentProcess (), code, 4096);

    site.found = true;

    return true;
  }

  void
  Install (bool on)
  {
    if (on == site.installed)
      return;

    for (int i = 0; i < 3; ++i)
      StoreDisp (site.at [i], on ? site.far_ [i] : site.game [i]);

    site.installed = on;

    SK_LOGi0 (L"Faster Sun Shadows: %ws", on ? L"on" : L"off");
  }

  void
  ReadChecks (void)
  {
    ID3D11DeviceContext* dev_ctx = check_ctx;

    if (dev_ctx == nullptr)
      return;

    std::scoped_lock _ (check_lock);

    while (! checking.empty ())
    {
      checked_s& c = checking.front ();

      UINT64                               samples = 0;
      D3D11_QUERY_DATA_PIPELINE_STATISTICS stats = { };

      if (dev_ctx->GetData (c.samples.p,    &samples, sizeof (samples), 0) != S_OK ||
          dev_ctx->GetData (c.primitives.p, &stats,   sizeof (stats),   0) != S_OK)
        break;

      ++check_done;

      if (samples > 0 || stats.CPrimitives > 0)
      {
        ++check_wrong;
        ++types [c.type].wrong;

        if (check_text.size () < 4000)
          check_text += std::format ( "  type {:x}, cascade {}: {} samples, {} of {} triangles; box {:.1f} {:.1f} {:.1f} "
                                      "+- {:.1f} {:.1f} {:.1f}\n", c.type, c.cascade + 1, samples,
                                        stats.CPrimitives, stats.CInvocations,
                                        c.note.centre [0], c.note.centre [1], c.note.centre [2],
                                        c.note.half   [0], c.note.half   [1], c.note.half   [2] );
      }

      check_spare.push_back (c);
      checking.pop_front ();
    }
  }
}

// The checkbox: the build has the sun shadows' queue
bool
SK_FAR_SunShadows_Found (void)
{
  return Find ();
}

// At the end of each frame, on the render thread: nothing is queued or drawn then
void
SK_FAR_SunShadows_EndFrame (void)
{
  if (! Find ())
    return;

  Install (__FAR_FastSunShadows);

  if (site.installed)
    ++counts.frames;

  if (check_left > 0)
    InterlockedDecrement (&check_left);

  if (! checking.empty ())
    ReadChecks ();
}

// Special K's event for the viewports: the context, for the check
void
SK_FAR_SunShadows_Context (ID3D11DeviceContext* pDevCtx)
{
  if (check_left > 0)
    check_ctx = pDevCtx;
}

// Before a reload: the game's code back, and what the queue still holds goes to the game's functions
void
SK_FAR_SunShadows_Shutdown (void)
{
  if (! site.found)
    return;

  Install (false);

  *site.page = { site.cast, site.depth, site.water };

  checking.clear    ();
  check_spare.clear ();
}

// FAR.Debug sunshadows [check <frames>]
std::string
SK_FAR_SunShadows_Status (int check_frames)
{
  if (! Find ())
    return "Faster Sun Shadows: the sun shadows' queue is not in this build";

  std::scoped_lock _ (check_lock);

  if (check_frames > 0)
  {
    types.clear      ();
    check_text.clear ();

    check_done = check_wrong = 0;
    check_ctx  = nullptr;

    InterlockedExchange (&check_left, check_frames);

    return std::format ("Faster Sun Shadows: checking {} frames, FAR.Debug sunshadows shows the result", check_frames);
  }

  std::string text = std::format ("Faster Sun Shadows: {}\n", site.installed ? "on" : "off");

  const float frames = static_cast <float> (std::max (1U, counts.frames));

  for (int i = 0; i < cascades; ++i)
    text += std::format ( "  cascade {}: {:.1f} draws a frame, {:.1f} skipped\n", i + 1,
                            counts.draws [i] / frames, counts.skipped [i] / frames );

  text += std::format ("  {:.1f} draws a frame without a box, over {} frames\n", counts.unknown / frames, counts.frames);

  counts = { };

  if (check_done > 0 || check_left > 0 || (! checking.empty ()))
  {
    text += std::format ( "check: {} skipped draws done after all, {} drew something ({} frames left, {} draws waiting)\n{}",
                            check_done, check_wrong, static_cast <long> (check_left), checking.size (), check_text );

    uint32_t checked_draws = 0, checked_skipped = 0;

    for (const auto& [type, t] : types)
    {
      checked_draws   += t.draws;
      checked_skipped += t.skipped;
    }

    text += std::format ("  {} of {} draws skipped, {} kinds of model\n", checked_skipped, checked_draws, types.size ());

    for (const auto& [type, t] : types) if (t.wrong > 0)
      text += std::format ("  type {:x}: {} draws, {} skipped, {} wrong\n", type, t.draws, t.skipped, t.wrong);
  }

  return text;
}
