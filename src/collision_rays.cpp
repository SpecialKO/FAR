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
// NieR:Automata - Faster Collision Rays (part of the FAR plug-in)
//
//   The game casts rays through the world's collision for its entities: line of sight, the ground
//     under a foot, a jump's path (exe+7c2b90 -> exe+1bba60, Steam's 2026 build).  The world is
//       groups of mesh parts (0x90 bytes each, its box at +10h, the minimum then the maximum), some
//         in a tree of boxes.  For each part whose box overlaps the box around the whole ray
//           (exe+2698d0, called from the parts' loop at exe+1b9cc4), the part's test (exe+1b7220)
//             tries every one of its triangles.  A long ray at a slant has a box that holds most of
//               an area: in the City Ruins, each far machine (Em3004) checks its line of sight to 2B
//                 every 8 frames, 315 m from the valley up to the cliff, 270 to 465 us each.
//
//   FAR's box test: the game's, then, for a part whose box overlaps the ray's, whether the segment
//     itself passes through the part's box (made larger by 5 cm and a thousandth of its size; the
//       triangle test lets a hit stray a ten-thousandth of a triangle outside it).  A part the ray
//         misses is skipped: its test can only hit where the ray is, within the part's box.  The
//           result is the game's: the same parts are hit, at the same places, in the same order.
//
//   In the City Ruins (looking out from the cliff, CPU-bound at 4K): half of the parts whose box
//     overlapped a ray's were skipped; the line of sight 194 -> 81 us on average, a 205 m ray each
//       frame 96 -> 53 us, eight 120 m rays a frame 26 -> 9 us each, all of the update's world queries
//         2.55 -> 2.31 ms of CPU a frame, each frame's longest entity call 228 -> 121 us (median, the
//           pass waits for it), 170 -> 172.5 FPS.  Short rays gain nothing: they pass through the boxes
//             of the parts they test, and their cost is those parts' triangles, tried one by one.
//
//   The game's box test returns to the game's place (the call's 4-byte offset changes, in one
//     atomic store); FAR's code is in memory near the game's, never freed, and only for parts whose
//       box overlaps the ray's does it go on to FAR's function.  Only where the parts' loop, its
//         box test and the part's test are what FAR was made for (Steam's and the Store's 2026 code).
//
//   FAR.Debug rays: the parts whose box overlapped the ray's, and how many of them the ray missed;
//     rays check <n>: the next n parts FAR skips are also tried with the game's own test (with no
//       closest hit yet, so any hit counts), and any that would have been hit are counted, logged,
//         and tested by the game after all (none of 1,100,000 in the City Ruins).
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Rays"
#endif

#include "patching.h"

#include <intrin.h>

bool __FAR_FastRays = far_framerate_defaults.fast_rays; // FAR.FastRays

namespace
{
  // The parts' loop for rays: the part (r10), its flags, the filter (rdi), then the box test
  //   (rcx = the part's box, rdx = the ray: rsi), then the part's test (part, hits: r15, filter, ray).
  //     The same loop is there for each kind of query; the ray's is the one that calls test_pattern
  constexpr const char* loop_pattern =
    "49 63 04 9C 4C 8D 14 C0 49 8B 86 88 00 00 00 49 C1 E2 04 4D 03 96 98 00 00 00 49 63 4A 78 48 03 C9 "
    "83 7C C8 08 00 74 36 41 83 7A 34 00 74 2F 41 8B 42 30 85 47 08 74 26 85 47 0C 75 21 49 8D 4A 10 48 8B D6 "
    "E8 ?? ?? ?? ?? 85 C0 74 11 4C 8B CE 4C 8B C7 49 8B D7 49 8B CA E8 ?? ?? ?? ??";

  constexpr ptrdiff_t box_call  = 68; // the E8 of the box test
  constexpr ptrdiff_t test_call = 89; // the E8 of the part's test

  // The part's ray test (exe+1b7220): its start
  constexpr const char* test_pattern =
    "4C 89 4C 24 20 4C 89 44 24 18 55 53 56 57 41 54 41 55 41 56 41 57 48 8B EC 48 83 EC 78 33 F6 "
    "48 8D 7D C8 48 39 72 10 4C 8D 5D B8 4C 8B F9 4C 89 5D D8 8B 49 74 48 0F 44 FE";

  // The box test (exe+2698d0), whole: it reads, and writes only xmm0 and eax
  constexpr const char* box_pattern =
    "F3 0F 10 01 0F 2F 42 10 77 3C F3 0F 10 02 0F 2F 41 10 77 32 F3 0F 10 41 08 0F 2F 42 18 77 27 "
    "F3 0F 10 42 08 0F 2F 41 18 77 1C F3 0F 10 41 04 0F 2F 42 14 77 11 F3 0F 10 42 04 0F 2F 41 14 "
    "77 06 B8 01 00 00 00 C3 33 C0 C3";

  // The ray, as the game's ray query builds it (exe+267ab0) after the box around it:
  //   +0 the minimum, +10h the maximum, +20h the start, +30h the end (x, y, z, then a fourth float)
  struct ray_s
  {
    float min [4];
    float max [4];
    float a   [4];
    float b   [4];
  };

  // The hits so far, as the part's test reads them: where to copy the closest hit's place and
  //   normal (nullptr: nowhere), the closest hit's distance (FLT_MAX: none yet), whether there is one
  struct hits_s
  {
    void*    out;
    void*    at;
    void*    normal;
    float    closest;
    uint32_t hit;
    uint8_t  more [32]; // never read: room
  };

  using part_test_pfn = void (*) (uint8_t* part, hits_s* hits, const uint8_t* filter, const ray_s* ray);

  struct
  {
    bool          searched  = false;
    bool          found     = false;
    bool          installed = false;
    uint8_t*      call      = nullptr; // the box test's E8 in the parts' loop
    int32_t       game_rel  = 0;       // its offset to the game's box test
    int32_t       far_rel   = 0;       // and to FAR's code
    uint8_t*      code      = nullptr;
    part_test_pfn part_test = nullptr;
  } site;

  // Counts by thread (each thread's own slot but for the rare two whose IDs share one): plain adds
  struct alignas (64) counts_s
  {
    uint64_t overlaps;  // parts whose box overlaps the ray's
    uint64_t skipped;   // of those, the ray misses
    uint64_t other;     // rays not of the game's ray query's shape: left to the game
    uint64_t checked;   // skipped parts the check tried
    uint64_t misses;    // ... and would have hit (none, or FAR is wrong)
    uint64_t pad [3];
  };

  counts_s counts [1024] = { };

  counts_s&
  Counts (void)
  {
    return counts [(__readgsdword (0x48) >> 2) & 1023]; // the TEB's thread ID
  }

  std::atomic <int> check_left { 0 };

  // Does the segment from a to b pass through the box (lo, hi), made larger by m?  True for NaNs
  bool
  SegmentInBox (const float* a, const float* b, const float* lo, const float* hi, double m)
  {
    double t0 = 0.0,
           t1 = 1.0;

    for (int i = 0; i < 3; ++i)
    {
      const double l = static_cast <double> (lo [i]) - m;
      const double h = static_cast <double> (hi [i]) + m;
      const double s = a [i];
      const double d = static_cast <double> (b [i]) - s;

      if (d == 0.0)
      {
        if (s < l || s > h)
          return false;

        continue;
      }

      double u0 = (l - s) / d,
             u1 = (h - s) / d;

      if (u0 > u1)
        std::swap (u0, u1);

      if (u0 > t0) t0 = u0;
      if (u1 < t1) t1 = u1;

      if (t0 > t1)
        return false;
    }

    return true;
  }

  // FAR's code calls this for a part whose box overlaps the ray's: 1 to test the part, 0 to skip it
  int
  RayPart (const float* box, const ray_s* ray, const uint8_t* filter, uint8_t* hits)
  {
    UNREFERENCED_PARAMETER (hits);

    counts_s& c = Counts ();

    c.overlaps++;

    // The box around the ray must be the segment's, as the game's ray query makes it (minps, maxps):
    //   else this is a query FAR does not know, and the game tests the part
    for (int i = 0; i < 3; ++i)
    {
      if (! ( ray->min [i] == std::min (ray->a [i], ray->b [i]) &&
              ray->max [i] == std::max (ray->a [i], ray->b [i]) ))
      {
        c.other++;
        return 1;
      }
    }

    const float* lo = box;
    const float* hi = box + 4;

    const double size   = (static_cast <double> (hi [0]) - lo [0]) +
                          (static_cast <double> (hi [1]) - lo [1]) +
                          (static_cast <double> (hi [2]) - lo [2]);
    const double margin = 0.05 + 1e-3 * std::max (size, 0.0);

    if (SegmentInBox (ray->a, ray->b, lo, hi, margin))
      return 1;

    // The check: the game's own test on this part, with no closest hit yet
    if (check_left.load (std::memory_order_relaxed) > 0 && check_left.fetch_sub (1, std::memory_order_relaxed) > 0)
    {
      hits_s none = { nullptr, nullptr, nullptr, FLT_MAX, 0, { } };

      uint8_t* part = reinterpret_cast <uint8_t *> (const_cast <float *> (box)) - 0x10;

      site.part_test (part, &none, filter, ray);

      c.checked++;

      if (none.hit != 0)
      {
        if (c.misses++ < 4)
          SK_LOGi0 ( L"Faster Collision Rays check: part %p (box %.2f %.2f %.2f to %.2f %.2f %.2f) is hit %.3f m "
                     L"along the ray from %.2f %.2f %.2f to %.2f %.2f %.2f, which FAR found misses its box",
                       part, lo [0], lo [1], lo [2], hi [0], hi [1], hi [2], none.closest,
                       ray->a [0], ray->a [1], ray->a [2], ray->b [0], ray->b [1], ray->b [2] );

        return 1;
      }
    }

    c.skipped++;

    return 0;
  }

  uint8_t*
  CallTarget (uint8_t* e8)
  {
    int32_t rel;
    memcpy (&rel, e8 + 1, 4);

    return e8 + 5 + rel;
  }

  bool
  Find (void)
  {
    if (site.searched)
      return site.found;

    site.searched = true;

    if (game_state.is2017 ())
      return false;

    patch_site_s test { "ray part test", test_pattern, 0 };
    patch_site_s box  { "box overlap",   box_pattern,  0 };

    if (! (FindSite (test) && FindSite (box)))
    {
      SK_LOGi0 (L"The rays' part test was not found: no Faster Collision Rays");
      return false;
    }

    // The one parts' loop that calls both
    std::vector <uint8_t> bytes, mask;

    if (! ParsePattern (loop_pattern, bytes, mask))
      return false;

    uint8_t* loop  = nullptr;
    int      loops = 0;

    for ( uint8_t* m = ScanCode (bytes, mask) ; m != nullptr ; m = ScanCode (bytes, mask, m + 1) )
    {
      if (CallTarget (m + box_call) == box.addr && CallTarget (m + test_call) == test.addr)
      {
        loop = m;
        ++loops;
      }
    }

    if (loops != 1)
    {
      SK_LOGi0 (L"The rays' parts loop was found %d times: no Faster Collision Rays", loops);
      return false;
    }

    site.call = loop + box_call;

    memcpy (&site.game_rel, site.call + 1, 4);

    // Its offset must be patchable in one store
    const uintptr_t a = reinterpret_cast <uintptr_t> (site.call + 1);

    if (! ((a & 7) <= 4 || (a & 15) <= 12))
    {
      SK_LOGi0 (L"The rays' box test can not be patched in one store: no Faster Collision Rays");
      return false;
    }

    site.code = AllocNear (reinterpret_cast <uintptr_t> (site.call), 4096);

    if (site.code == nullptr)
      return false;

    site.part_test = reinterpret_cast <part_test_pfn> (test.addr);

    // Pointers first, then the code
    uint8_t* p_box = site.code;
    uint8_t* p_fn  = site.code + 8;

    const void* fn = reinterpret_cast <const void *> (&RayPart);

    memcpy (p_box, &box.addr, 8);
    memcpy (p_fn,  &fn,       8);

    emitter_s e { site.code + 16 };

    uint8_t* entry = e.p;

    e.bytes ({ 0xFF, 0x15 }); e.rip (p_box);            // call [the game's box test]: eax, xmm0
    e.bytes ({ 0x85, 0xC0 });                           // test eax, eax
    uint8_t* done = e.jcc8 (cc_e);                      // jz done (no overlap: 0)

    e.bytes ({ 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53 }); // push rcx, rdx, r8 - r11
    e.bytes ({ 0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00 });                   // sub rsp, 88h (aligned)
    e.bytes ({ 0x0F, 0x29, 0x44, 0x24, 0x20 });          // movaps [rsp+20h], xmm0
    e.bytes ({ 0x0F, 0x29, 0x4C, 0x24, 0x30 });          // movaps [rsp+30h], xmm1
    e.bytes ({ 0x0F, 0x29, 0x54, 0x24, 0x40 });          // movaps [rsp+40h], xmm2
    e.bytes ({ 0x0F, 0x29, 0x5C, 0x24, 0x50 });          // movaps [rsp+50h], xmm3
    e.bytes ({ 0x0F, 0x29, 0x64, 0x24, 0x60 });          // movaps [rsp+60h], xmm4
    e.bytes ({ 0x0F, 0x29, 0x6C, 0x24, 0x70 });          // movaps [rsp+70h], xmm5
    e.bytes ({ 0x4C, 0x8B, 0xC7 });                      // mov r8, rdi  (the filter)
    e.bytes ({ 0x4D, 0x8B, 0xCF });                      // mov r9, r15  (the hits)
    e.bytes ({ 0xFF, 0x15 }); e.rip (p_fn);              // call [RayPart] (rcx: the part's box, rdx: the ray)
    e.bytes ({ 0x0F, 0x28, 0x44, 0x24, 0x20 });          // movaps xmm0, [rsp+20h]
    e.bytes ({ 0x0F, 0x28, 0x4C, 0x24, 0x30 });          // movaps xmm1, [rsp+30h]
    e.bytes ({ 0x0F, 0x28, 0x54, 0x24, 0x40 });          // movaps xmm2, [rsp+40h]
    e.bytes ({ 0x0F, 0x28, 0x5C, 0x24, 0x50 });          // movaps xmm3, [rsp+50h]
    e.bytes ({ 0x0F, 0x28, 0x64, 0x24, 0x60 });          // movaps xmm4, [rsp+60h]
    e.bytes ({ 0x0F, 0x28, 0x6C, 0x24, 0x70 });          // movaps xmm5, [rsp+70h]
    e.bytes ({ 0x48, 0x81, 0xC4, 0x88, 0x00, 0x00, 0x00 });                   // add rsp, 88h
    e.bytes ({ 0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59 }); // pop r11 - r8, rdx, rcx
    e.bind8 (done);
    e.bytes ({ 0xC3 });                                  // ret (to the game's loop)

    SK_ReleaseAssert (e.p < site.code + 4096);

    FlushInstructionCache (GetCurrentProcess (), site.code, 4096);

    site.far_rel = static_cast <int32_t> (reinterpret_cast <intptr_t> (entry) - reinterpret_cast <intptr_t> (site.call + 5));
    site.found   = true;

    SK_LOGi0 (L"Faster Collision Rays: the parts' box test at %p, FAR's code at %p", site.call, entry);

    return true;
  }

  void
  Install (bool on)
  {
    if (on == site.installed)
      return;

    StoreDisp (site.call + 1, on ? site.far_rel : site.game_rel);

    site.installed = on;

    SK_LOGi0 (L"Faster Collision Rays: %ws", on ? L"on" : L"off");
  }

  counts_s
  Sum (void)
  {
    counts_s s = { };

    for (const auto& c : counts)
    {
      s.overlaps += c.overlaps;
      s.skipped  += c.skipped;
      s.other    += c.other;
      s.checked  += c.checked;
      s.misses   += c.misses;
    }

    return s;
  }
}

// The checkbox: the build has the parts' loop FAR's test was made for
bool
SK_FAR_Rays_Found (void)
{
  return Find ();
}

// At the end of each frame, on the render thread
void
SK_FAR_Rays_EndFrame (void)
{
  if (! Find ())
    return;

  Install (__FAR_FastRays);
}

// Before a reload: the game's code back
void
SK_FAR_Rays_Shutdown (void)
{
  if (site.found)
    Install (false);
}

// FAR.Debug rays
std::string
SK_FAR_Rays_Status (void)
{
  if (! Find ())
    return "Faster Collision Rays: the rays' parts loop is not in this build";

  const counts_s s = Sum ();

  return std::format ( "Faster Collision Rays {}: {} parts' boxes overlapped a ray's box, the ray passed through {} "
                       "and missed {} ({:.1f} %): those parts' triangles were not tried; {} rays not of the game's "
                       "shape (left to the game)\n  checked {} skipped parts with the game's own test ({} left): "
                       "{} would have been hit",
                         site.installed ? "on" : "off", s.overlaps, s.overlaps - s.skipped - s.other, s.skipped,
                         s.overlaps != 0 ? 100.0 * static_cast <double> (s.skipped) / static_cast <double> (s.overlaps) : 0.0,
                         s.other, s.checked, std::max (check_left.load (), 0), s.misses );
}

// FAR.Debug rays reset: the counts from now
void
SK_FAR_Rays_Reset (void)
{
  for (auto& c : counts)
    c = { };
}

// FAR.Debug rays check [<n>]: try the next n skipped parts with the game's own test
void
SK_FAR_Rays_Check (int n)
{
  check_left = std::max (n, 0);
}
