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
// NieR:Automata - Spread Out Area Loading and Faster Area Sorting (part of the FAR plug-in)
//
//   The world is streamed in hexagonal cells.  Crossing into a new one, the game logic builds the
//     layout of the area's rooms (their *_hap.pak: the objects' YAX data) a step at a time, in a
//       loop it runs once a frame (exe+3b50c0, Steam's 2026 build): steps until max (5 ms - x, 2 ms)
//         has gone by, x the time another of its systems (exe+3efc70) took this frame.  The rest
//           waits for the next frame.  5 ms is 30 % of a 60 FPS frame, but 60 % of a 120 FPS one:
//             in the Amusement Park, crossing an edge, the game logic's frame went 0.3 -> 7.5 ms and
//               the frame 8.3 -> 11.5 ms (FAR.Debug frameprobe).
//
//   Above 60 FPS, FAR shrinks both times by the frame's time over a 60 FPS frame's (at 120 FPS: 2.5
//     and 1 ms), so each second gives the layouts as much time as at 60 FPS: an area is built as soon
//       as at 60 FPS, over more frames.  Loading screens keep the game's times.  The two
//         instructions that read 5.0 and 2.0 (movss xmm6, [rip+x] and maxss xmm6, [rip+y]) read
//           FAR's two floats instead: their offsets change, nothing else, each with one atomic store,
//             so no thread ever runs half of one.  The floats are in memory FAR never frees.
//
//   Only the 2026 code builds layouts this way (Steam and Store).
//
//   Faster Area Sorting (FAR.FastAreaSort): one step of a layout builds a whole group of its objects
//     (exe+3e52e0 -> exe+3d6200), and each object goes into one sorted list of all of them in the
//       world (head exe+FC9858, the next at +60h) by exe+3deb90: from the head, it walks to the first
//         object that sorts after the new one.  The order: the number of ancestors (each object's
//           parent handle at +54h, looked up in a table of 1280 slots of 12 bytes at exe+17A1550; the
//             count is exe+3daed0), then bit 28 of +30h clear before set, then the signed +5Ch, then
//               the name at [+38h]+28h.  At every object of the walk the game counts the ancestors of
//                 both again, each one with a lock cmpxchg on the handle table: crossing into a new
//                   area, the one step that inserts a group took 2.5 ms, outside the layouts' slices.
//
//     FAR's copy walks the same list in the same order to the same place: the new object's
//       ancestors counted once, each object's from its parent's count (kept for the walk), with plain
//         reads (the game's lock cmpxchg writes back what it read: it is a read).  Only where both of
//           the game's functions are byte for byte what FAR's copy was made from, but for addresses.
//             The list held ~560 objects, each insert passed ~260 of them: 28.3 us an insert in the
//               game's, 2.1 us in FAR's, and the crossing frame 10.4 -> 8.3 ms (the 120 FPS cap).
//
//     FAR.Debug arealoading: the inserts' count and time (the game's own while the setting is off);
//       arealoading check <n>: FAR's next n inserts also walk the list with the game's ancestor
//         count, and any that went to another place are counted and logged (none in 328).
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Areas"
#endif

#include "patching.h"

#include <intrin.h>

bool __FAR_SpreadAreaLoading = far_framerate_defaults.spread_area_loading; // FAR.SpreadAreaLoading
bool __FAR_FastAreaSort      = far_framerate_defaults.fast_area_sort;      // FAR.FastAreaSort

void __fastcall SK_FAR_AreaSort_Insert (uint8_t* obj); // exe+3deb90's place

namespace
{
  // movss xmm6, [rip+5.0] | subss xmm6, [rip+x] | movaps [rsp+20h], xmm7 | maxss xmm6, [rip+2.0] |
  //   call (the clock) | mov rcx, [rbx] | mov rdi, rax | call (a step)
  constexpr const char* pattern =
    "F3 0F 10 35 ?? ?? ?? ?? F3 0F 5C 35 ?? ?? ?? ?? 0F 29 7C 24 20 F3 0F 5F 35 ?? ?? ?? ?? "
    "E8 ?? ?? ?? ?? 48 8B 0B 48 8B F8 E8";

  constexpr ptrdiff_t slice_disp = 4;  // movss's offset, the instruction ends at 8
  constexpr ptrdiff_t floor_disp = 25; // maxss's, it ends at 29

  constexpr double frame_60 = 1000.0 / 60.0;

  struct times_s
  {
    volatile float slice; // the game's 5 ms, or FAR's
    volatile float floor; // the game's 2 ms, or FAR's
  };

  struct
  {
    bool     searched  = false;
    uint8_t* at        = nullptr; // the movss
    int32_t  disp [2]  = { };     // the game's offsets
    float    game [2]  = { };     // and the times they lead to
    times_s* times     = nullptr;
    bool     installed = false;
  } site;

  double   frame_ms = frame_60; // the frames' time, averaged
  LONGLONG last_qpc = 0;

  const double qpc_ms = []
  {
    LARGE_INTEGER freq;
    QueryPerformanceFrequency (&freq);

    return 1000.0 / static_cast <double> (freq.QuadPart);
  }();

  // A 4-byte offset in the game's code, in one atomic store (the aligned 8 or 16 bytes around it)
  bool
  StoreDisp (uint8_t* at, int32_t disp)
  {
    const uintptr_t a = reinterpret_cast <uintptr_t> (at);

    DWORD old = 0;

    if (! VirtualProtect (reinterpret_cast <void *> (a & ~uintptr_t { 15 }), 16, PAGE_EXECUTE_READWRITE, &old))
      return false;

    bool done = false;

    if ((a & 7) <= 4)
    {
      volatile LONG64* q = reinterpret_cast <volatile LONG64 *> (a & ~uintptr_t { 7 });

      for (;;)
      {
        LONG64 was = *q, now = was;
        memcpy (reinterpret_cast <uint8_t *> (&now) + (a & 7), &disp, 4);

        if (InterlockedCompareExchange64 (q, now, was) == was)
          break;
      }

      done = true;
    }

    else if ((a & 15) <= 12)
    {
      volatile LONG64* q = reinterpret_cast <volatile LONG64 *> (a & ~uintptr_t { 15 });

      for (;;)
      {
        LONG64 was [2] = { q [0], q [1] };
        LONG64 now [2] = { was [0], was [1] };
        memcpy (reinterpret_cast <uint8_t *> (now) + (a & 15), &disp, 4);

        if (_InterlockedCompareExchange128 (q, now [1], now [0], was) != 0)
          break;
      }

      done = true;
    }

    VirtualProtect (reinterpret_cast <void *> (a & ~uintptr_t { 15 }), 16, old, &old);
    FlushInstructionCache (GetCurrentProcess (), reinterpret_cast <void *> (a & ~uintptr_t { 15 }), 16);

    return done;
  }

  uint8_t* SliceAt (void) { return site.at + slice_disp; }
  uint8_t* FloorAt (void) { return site.at + floor_disp; }

  // What an instruction ending at end with this offset reads
  const float* Target (uint8_t* end, int32_t disp) { return reinterpret_cast <const float *> (end + disp); }

  int32_t
  DispTo (uint8_t* end, const volatile void* target)
  {
    return static_cast <int32_t> (reinterpret_cast <intptr_t> (target) - reinterpret_cast <intptr_t> (end));
  }

  bool
  Find (void)
  {
    if (site.searched)
      return site.times != nullptr;

    site.searched = true;

    if (game_state.is2017 ())
      return false;

    patch_site_s loop { "area layouts' times", pattern, 0 };

    if (! FindSite (loop))
    {
      SK_LOGi0 (L"The area layouts' loop was not found: no Spread Out Area Loading");
      return false;
    }

    site.at = loop.addr;

    memcpy (&site.disp [0], SliceAt (), 4);
    memcpy (&site.disp [1], FloorAt (), 4);

    site.game [0] = *Target (site.at + 8,  site.disp [0]);
    site.game [1] = *Target (site.at + 29, site.disp [1]);

    if (! (site.game [0] > 0.5f && site.game [0] < 50.0f && site.game [1] > 0.1f && site.game [1] <= site.game [0]))
    {
      SK_LOGi0 (L"The area layouts' times are not times (%f, %f): no Spread Out Area Loading", site.game [0], site.game [1]);
      return false;
    }

    // Each offset must be patchable in one store
    for ( uint8_t* at : { SliceAt (), FloorAt () } )
    {
      const uintptr_t a = reinterpret_cast <uintptr_t> (at);

      if (! ((a & 7) <= 4 || (a & 15) <= 12))
      {
        SK_LOGi0 (L"The area layouts' times can not be patched in one store: no Spread Out Area Loading");
        return false;
      }
    }

    site.times = reinterpret_cast <times_s *> (AllocNear (reinterpret_cast <uintptr_t> (site.at), 4096));

    if (site.times == nullptr)
      return false;

    site.times->slice = site.game [0];
    site.times->floor = site.game [1];

    SK_LOGi0 (L"Area layouts: %.2f ms a frame, at least %.2f ms (the game's)", site.game [0], site.game [1]);

    return true;
  }

  void
  Install (bool on)
  {
    if (on == site.installed)
      return;

    if (on)
    {
      StoreDisp (SliceAt (), DispTo (site.at + 8,  &site.times->slice));
      StoreDisp (FloorAt (), DispTo (site.at + 29, &site.times->floor));
    }

    else
    {
      StoreDisp (SliceAt (), site.disp [0]);
      StoreDisp (FloorAt (), site.disp [1]);
    }

    site.installed = on;

    SK_LOGi0 (L"Spread Out Area Loading: %ws", on ? L"on" : L"off");
  }

  // The share of the game's times for frames this long (1 at 60 FPS and below)
  double
  Scale (void)
  {
    return std::clamp (frame_ms / frame_60, 0.05, 1.0);
  }

  // -- Faster Area Sorting ---------------------------------------------------

  // exe+3deb90 and exe+3daed0, whole: rip-relative operands and calls are wildcards
  constexpr const char* insert_pattern =
    "40 56 57 41 56 48 83 EC 20 48 8B 3D ?? ?? ?? ?? 4C 8D 35 ?? ?? ?? ?? 48 8B F1 48 85 FF 0F 84 A9 "
    "01 00 00 48 89 5C 24 40 48 89 6C 24 48 33 ED 4C 89 64 24 50 4C 8D 25 ?? ?? ?? ?? 4C 89 7C 24 58 "
    "49 BF CD CC CC CC CC CC CC CC 66 0F 1F 44 00 00 44 8B 46 54 49 8B C7 49 F7 E0 41 8B C8 48 C1 EA "
    "0A 48 8D 04 92 48 C1 E0 08 48 2B C8 48 8D 04 49 49 8D 14 84 0F 0D 0A 8B 02 0F 1F 80 00 00 00 00 "
    "8B C8 F0 0F B1 0A 75 F8 41 3B C0 48 0F 45 D5 48 85 D2 48 8D 42 04 48 0F 44 C5 48 85 C0 74 12 48 "
    "8B 08 48 85 C9 74 0A E8 ?? ?? ?? ?? 8D 58 01 EB 02 8B DD 44 8B 47 54 49 8B C7 49 F7 E0 41 8B C8 "
    "48 C1 EA 0A 48 8D 04 92 48 C1 E0 08 48 2B C8 48 8D 04 49 49 8D 14 84 0F 0D 0A 8B 02 0F 1F 40 00 "
    "8B C8 F0 0F B1 0A 75 F8 41 3B C0 48 0F 45 D5 48 85 D2 48 8D 4A 04 48 0F 44 CD 48 85 C9 74 11 48 "
    "8B 09 48 85 C9 74 09 E8 ?? ?? ?? ?? FF C0 EB 02 8B C5 3B D8 74 05 0F 9C C0 EB 78 8B 4E 30 8B 47 "
    "30 C1 E9 1C C1 E8 1C F6 D1 F6 D0 80 E1 01 24 01 3A C8 75 5C 8B 46 5C 8B 4F 5C 3B C1 75 D8 48 8B "
    "57 38 48 85 D2 74 06 48 8B 52 28 EB 07 48 8D 15 ?? ?? ?? ?? 48 8B 46 38 48 85 C0 74 06 48 8B 40 "
    "28 EB 07 48 8D 05 ?? ?? ?? ?? 48 2B D0 0F 1F 00 0F B6 08 3A 0C 10 75 0E 48 FF C0 84 C9 75 F1 8B "
    "C5 C1 E8 1F EB 0D 1B C0 83 C8 01 C1 E8 1F EB 03 0F B6 C1 84 C0 75 11 4C 8D 77 60 48 8B 7F 60 48 "
    "85 FF 0F 85 A8 FE FF FF 4C 8B 64 24 50 48 8B 6C 24 48 48 8B 5C 24 40 4C 8B 7C 24 58 48 89 7E 60 "
    "49 89 36 48 83 C4 20 41 5E 5F 5E C3 48 89 79 60 49 89 36 48 83 C4 20 41 5E 5F 5E C3";

  constexpr const char* level_pattern =
    "48 83 EC 28 44 8B 41 54 48 B8 CD CC CC CC CC CC CC CC 49 F7 E0 41 8B C8 48 C1 EA 0A 48 8D 04 92 "
    "48 C1 E0 08 48 2B C8 48 8D 04 49 48 8D 0D ?? ?? ?? ?? 48 8D 0C 81 0F 0D 09 8B 01 0F 1F 44 00 00 "
    "8B D0 F0 0F B1 11 75 F8 33 D2 41 3B C0 48 0F 45 CA 48 85 C9 48 8D 41 04 48 0F 44 C2 48 85 C0 74 "
    "14 48 8B 08 48 85 C9 74 0C E8 ?? ?? ?? ?? FF C0 48 83 C4 28 C3 33 C0 48 83 C4 28 C3";

  using Insert_pfn = void (__fastcall *)(uint8_t* obj);
  Insert_pfn Insert_Original = nullptr;

  struct
  {
    bool           searched = false;
    bool           hooked   = false;
    uint8_t*       fn       = nullptr;
    uint8_t**      head     = nullptr; // the list
    const uint8_t* table    = nullptr; // 1280 slots: u32 handle, then the object (unaligned)
    const char*    no_name  = nullptr; // an object without a name sorts as this

    int (__fastcall* level_fn)(const uint8_t* obj) = nullptr; // exe+3daed0: an object's ancestors
  } sort;

  // FAR.Debug arealoading check: inserts left to check against the game's ancestor counts, and how
  //   many went to another place than the game's walk would have put them
  std::atomic <int>      check_left   { 0 };
  std::atomic <uint64_t> checked      { 0 };
  std::atomic <uint64_t> check_misses { 0 };

  // What FAR's copy did, and the game's while the setting was off (the render thread reads them)
  struct sort_stats_s
  {
    std::atomic <uint64_t> calls { 0 }, ticks { 0 }, max_ticks { 0 }, nodes { 0 }, max_nodes { 0 };
  } sort_far, sort_game;

  // The ancestor counts of one walk, by object (thread_local: the game calls it from one thread)
  struct memo_s
  {
    const uint8_t* obj;
    uint32_t       gen;
    int32_t        level;
  };

  thread_local memo_s   memo [256] = { };
  thread_local uint32_t memo_gen   = 0;

  uint8_t*
  RipTarget (uint8_t* fn, ptrdiff_t disp_at, ptrdiff_t end)
  {
    return fn + end + *reinterpret_cast <const int32_t *> (fn + disp_at);
  }

  bool
  FindSort (void)
  {
    if (sort.searched)
      return sort.hooked;

    sort.searched = true;

    if (game_state.is2017 ())
      return false;

    patch_site_s insert { "area objects' list insert", insert_pattern, 0 };
    patch_site_s level  { "area objects' ancestors",   level_pattern,  0 };

    if (! (FindSite (insert) && FindSite (level)))
    {
      SK_LOGi0 (L"The area objects' list insert was not found: no Faster Area Sorting");
      return false;
    }

    uint8_t* fn = insert.addr;

    // Its operands agree: one list, one table (the ancestor count's too), the ancestor count, one name
    sort.head    = reinterpret_cast <uint8_t **> (RipTarget (fn, 0x0C, 0x10));
    sort.table   = RipTarget (fn, 0x37, 0x3B);
    sort.no_name = reinterpret_cast <const char *> (RipTarget (fn, 0x150, 0x154));

    const bool agree =
      reinterpret_cast <uint8_t *> (sort.head) == RipTarget (fn,          0x13,  0x17)  &&
      sort.table                               == RipTarget (level.addr,  0x2E,  0x32)  &&
      RipTarget (fn,         0xA8,  0xAC)      == level.addr                            &&
      RipTarget (fn,         0x108, 0x10C)     == level.addr                            &&
      RipTarget (level.addr, 0x6A,  0x6E)      == level.addr                            &&
      reinterpret_cast <const uint8_t *> (sort.no_name) == RipTarget (fn, 0x166, 0x16A);

    if (! agree)
    {
      SK_LOGi0 (L"The area objects' list insert does not read what FAR's copy does: no Faster Area Sorting");
      return false;
    }

    sort.level_fn = reinterpret_cast <int (__fastcall *)(const uint8_t *)> (level.addr);

    if ( MH_OK == SK_CreateFuncHook ( L"NieR:Automata Area Objects' List Insert", fn, SK_FAR_AreaSort_Insert,
                                        static_cast_p2p <void> (&Insert_Original) ) &&
         MH_OK == SK_EnableHook (fn) )
    {
      sort.fn     = fn;
      sort.hooked = true;

      SK_LOGi0 (L"Faster Area Sorting: the list @ %p, the handles @ %p", sort.head, sort.table);
    }

    return sort.hooked;
  }

  // exe+3daed0's table lookup: the parent of an object, or none
  const uint8_t*
  ParentOf (const uint8_t* obj)
  {
    const uint32_t h    = *reinterpret_cast <const volatile uint32_t *> (obj + 0x54);
    const uint8_t* slot = sort.table + static_cast <size_t> (h % 1280) * 12;

    if (*reinterpret_cast <const volatile uint32_t *> (slot) != h)
      return nullptr;

    const uint8_t* parent;
    memcpy (&parent, slot + 4, sizeof (parent));

    return parent;
  }

  size_t
  MemoSlot (const uint8_t* obj)
  {
    return static_cast <size_t> ((reinterpret_cast <uintptr_t> (obj) >> 4) * 0x9E3779B97F4A7C15ULL >> 56);
  }

  // The number of ancestors (exe+3daed0 on the parent, plus one), counted once per object per walk
  int
  Level (const uint8_t* obj)
  {
    const uint8_t* chain [256];
    int            n     = 0;
    int            level = -1;

    for ( const uint8_t* o = obj ; ; )
    {
      if (const memo_s& m = memo [MemoSlot (o)]; m.gen == memo_gen && m.obj == o)
      {
        level = m.level;
        break;
      }

      // A loop of parents would never end in the game's count; it never is one
      if (n == static_cast <int> (std::size (chain)))
      {
        level = -1;
        break;
      }

      chain [n++] = o;

      const uint8_t* parent = ParentOf (o);

      if (parent == nullptr)
      {
        level = -1; // o has none: its count is 0
        break;
      }

      o = parent;
    }

    while (n > 0)
    {
      const uint8_t* o = chain [--n];
      memo_s&        m = memo [MemoSlot (o)];

      m = { o, memo_gen, ++level };
    }

    return level;
  }

  // The game's order: does a (with level la) go before b (with level lb)
  bool
  Before (const uint8_t* a, int la, const uint8_t* b, int lb)
  {
    if (la != lb)
      return la < lb;

    const uint32_t fa = (~(*reinterpret_cast <const uint32_t *> (a + 0x30) >> 28)) & 1;
    const uint32_t fb = (~(*reinterpret_cast <const uint32_t *> (b + 0x30) >> 28)) & 1;

    if (fa != fb)
      return fa != 0;

    const int32_t pa = *reinterpret_cast <const int32_t *> (a + 0x5C);
    const int32_t pb = *reinterpret_cast <const int32_t *> (b + 0x5C);

    if (pa != pb)
      return pa < pb;

    auto name = [](const uint8_t* o) -> const char*
    {
      const uint8_t* info = *reinterpret_cast <const uint8_t * const *> (o + 0x38);

      return info != nullptr ? *reinterpret_cast <const char * const *> (info + 0x28) : sort.no_name;
    };

    return strcmp (name (a), name (b)) < 0; // unsigned bytes, as the game's loop
  }

  void
  Count (sort_stats_s& s, uint64_t ticks, uint64_t nodes)
  {
    s.calls.fetch_add (1, std::memory_order_relaxed);
    s.ticks.fetch_add (ticks, std::memory_order_relaxed);
    s.nodes.fetch_add (nodes, std::memory_order_relaxed);

    if (ticks > s.max_ticks.load (std::memory_order_relaxed)) s.max_ticks.store (ticks, std::memory_order_relaxed);
    if (nodes > s.max_nodes.load (std::memory_order_relaxed)) s.max_nodes.store (nodes, std::memory_order_relaxed);
  }

  std::string
  SortStatus (const char* who, const sort_stats_s& s)
  {
    const uint64_t n  = s.calls.load ();
    const double   us = static_cast <double> (s.ticks.load ()) * qpc_ms * 1000.0;

    return std::format ( "{}: {} inserts, {:.2f} ms ({:.1f} us each, longest {:.1f} us), {:.0f} objects passed each "
                         "(at most {})", who, n, us / 1000.0, n != 0 ? us / static_cast <double> (n) : 0.0,
                         static_cast <double> (s.max_ticks.load ()) * qpc_ms * 1000.0,
                         n != 0 ? static_cast <double> (s.nodes.load ()) / static_cast <double> (n) : 0.0,
                         s.max_nodes.load () );
  }
}

// exe+3deb90's place: the same list, the same order, the same place
void
__fastcall
SK_FAR_AreaSort_Insert (uint8_t* obj)
{
  LARGE_INTEGER t0, t1;
  QueryPerformanceCounter (&t0);

  if (! __FAR_FastAreaSort)
  {
    Insert_Original (obj);

    QueryPerformanceCounter (&t1);

    // How far the game's walk went: where obj now is
    uint64_t nodes = 0;
    for ( const uint8_t* o = *sort.head ; o != nullptr && o != obj ; o = *reinterpret_cast <uint8_t * const *> (o + 0x60) )
      ++nodes;

    Count (sort_game, static_cast <uint64_t> (t1.QuadPart - t0.QuadPart), nodes);

    return;
  }

  if (++memo_gen == 0)
  {
    memset (memo, 0, sizeof (memo));
    memo_gen = 1;
  }

  const int level = Level (obj);

  uint8_t** link  = sort.head;
  uint8_t*  node  = *link;
  uint64_t  nodes = 0;

  while (node != nullptr && (! Before (obj, level, node, Level (node))))
  {
    link = reinterpret_cast <uint8_t **> (node + 0x60);
    node = *link;

    ++nodes;
  }

  QueryPerformanceCounter (&t1);

  // The check: the game's walk, with the game's count of each object's ancestors at each step
  if (check_left.load (std::memory_order_relaxed) > 0)
  {
    check_left.fetch_sub (1, std::memory_order_relaxed);

    const int ref_level = sort.level_fn (obj);

    uint8_t** ref = sort.head;
    for ( uint8_t* o = *ref ; o != nullptr && (! Before (obj, ref_level, o, sort.level_fn (o))) ; o = *ref )
      ref = reinterpret_cast <uint8_t **> (o + 0x60);

    checked.fetch_add (1, std::memory_order_relaxed);

    if (ref != link || ref_level != level)
    {
      if (check_misses.fetch_add (1, std::memory_order_relaxed) < 10)
        SK_LOGi0 ( L"Faster Area Sorting check: object %p (%d ancestors, the game counts %d) went after %p, "
                   L"the game's walk puts it after %p", obj, level, ref_level, link, ref );
    }
  }

  *reinterpret_cast <uint8_t **> (obj + 0x60) = node;
  *link                                       = obj;

  Count (sort_far, static_cast <uint64_t> (t1.QuadPart - t0.QuadPart), nodes);
}

// The checkbox: the build has the loop
bool
SK_FAR_AreaLoading_Found (void)
{
  return Find ();
}

// The checkbox: the build has the list insert FAR's copy was made from, and FAR's copy took its place
bool
SK_FAR_AreaSort_Found (void)
{
  return FindSort ();
}

// At the end of each frame, on the render thread, while the game logic waits to be resumed
void
SK_FAR_AreaLoading_EndFrame (void)
{
  FindSort (); // once: FAR's copy of the insert takes the game's place

  if (! Find ())
    return;

  LARGE_INTEGER qpc;
  QueryPerformanceCounter (&qpc);

  if (last_qpc != 0)
  {
    const double ms = static_cast <double> (qpc.QuadPart - last_qpc) * qpc_ms;

    // About the last half second of frames; a pause or a hitch moves it little
    if (ms > 0.0 && ms < 100.0)
      frame_ms += (std::min (ms, 2.0 * frame_ms) - frame_ms) * 0.02;
  }

  last_qpc = qpc.QuadPart;

  const double scale = game_state.isLoading () ? 1.0 : Scale ();

  site.times->slice = static_cast <float> (site.game [0] * scale);
  site.times->floor = static_cast <float> (site.game [1] * scale);

  Install (__FAR_SpreadAreaLoading);
}

// Before a reload: the game's code back
void
SK_FAR_AreaLoading_Shutdown (void)
{
  if (site.times != nullptr)
    Install (false);
}

// The frame probe's summary, FAR.Debug arealoading
std::string
SK_FAR_AreaLoading_Status (void)
{
  if (! Find ())
    return "Spread Out Area Loading: the area layouts' loop is not in this build";

  return std::format ( "Spread Out Area Loading {}: frames of {:.2f} ms, the layouts get {:.2f} ms a frame, at least "
                       "{:.2f} ms (the game's: {:.2f} and {:.2f} ms){}",
                         site.installed ? "on" : "off", frame_ms,
                         site.installed ? static_cast <float> (site.times->slice) : site.game [0],
                         site.installed ? static_cast <float> (site.times->floor) : site.game [1],
                         site.game [0], site.game [1],
                         game_state.isLoading () ? ", loading" : "" ) +
    ( FindSort () ? std::format ( "\nFaster Area Sorting {}; {}\n  {}\n  checked {} against the game's counts "
                                  "({} left): {} in another place", __FAR_FastAreaSort ? "on" : "off",
                                  SortStatus ("FAR's", sort_far), SortStatus ("the game's", sort_game),
                                  checked.load (), check_left.load (), check_misses.load () )
                  : std::string ("\nFaster Area Sorting: the area objects' list insert is not in this build") );
}

// FAR.Debug arealoading check [<n>]: check FAR's next n inserts against the game's counts
void
SK_FAR_AreaLoading_Check (int n)
{
  checked      = 0;
  check_misses = 0;
  check_left   = std::max (n, 0);
}

// FAR.Debug arealoading reset: the counts from now
void
SK_FAR_AreaLoading_Reset (void)
{
  for ( sort_stats_s* s : { &sort_far, &sort_game } )
  {
    s->calls = 0; s->ticks = 0; s->max_ticks = 0; s->nodes = 0; s->max_nodes = 0;
  }
}
