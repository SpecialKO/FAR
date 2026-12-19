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
// NieR:Automata - Small Jobs on One Thread (part of the FAR plug-in)
//
//   Each update handles its entities in passes, and four of them go through eight priority levels
//     (exe+48a450, Steam's 2026 build): for each level, a job on the 6 threads of the game's pool
//       (exe+270c80; the threads take entities from one list until it is empty), then the next level.
//         Waking 5 threads and waiting for them takes about 8 us however little there is to do, and
//           many levels hold only a few idle objects.  With many objects that need next to nothing, the
//             threads also spend most of their time taking turns at the list.
//
//   FAR runs such a job on the update's thread alone, as the game does itself where it has one thread
//     for it (the same call with 1 thread: that thread empties the list).  Which jobs is measured,
//       for each pass and level: how long the job takes on the game's threads (on average), then how
//         long alone.  It stays alone while that is faster.  Every 1,000 jobs or so the game's
//           threads get it again for a few, so the comparison follows the game, the CPU and Keep
//             Worker Threads Awake (with it, waking costs little, and fewer jobs run alone).
//
//   At the Resistance Camp (4K, CPU-bound): 20 of the 32 jobs a frame alone, most of them in 0.1 to 5 us
//     instead of 7 to 13, one of 25 us in 12; the update 1.73 -> 1.61 ms a frame.
//
//   The call's 4-byte offset changes, in one atomic store, to FAR's code in memory near the game's
//     (never freed), so it returns to the same place.  FAR calls the game's exe+270c80 (which
//       jobs.cpp may have taken over for the hand-off or the job probe).
//
//   FAR.Debug smalljobs: for each pass and level, the job's time on the game's threads and alone.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Jobs"
#endif

#include "patching.h"

#include <intrin.h>

bool __FAR_SmallJobs = far_framerate_defaults.small_jobs; // FAR.SmallJobs

namespace
{
  // The levels' loop: r8d = edx = the level (ebx), rcx = the entities' lists (rdi) | call: this level's
  //   list, 0 if it is empty | test | jz | edx = the threads (esi), rcx = the pool | call exe+270c80 |
  //     inc ebx | cmp ebx, ebp | jle.  Once in every 2021+ executable
  constexpr const char* loop_pattern =
    "44 8B C3 8B D3 48 8B CF E8 ?? ?? ?? ?? 85 C0 74 0E 8B D6 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? "
    "FF C3 3B DD 7E DB";

  constexpr ptrdiff_t call_offset = 26; // the E8 of exe+270c80

  // The game's pool and its threads' records, as in jobs.cpp
  struct record_s
  {
    void*    pool;
    uint64_t index;
    HANDLE   start;
    HANDLE   done;
    void*    fn;
    void*    arg;
  };

  struct pool_s
  {
    record_s* records;
    int32_t   count;
  };

  using fork_pfn = void (*) (pool_s* pool, int threads);

  struct
  {
    bool     searched  = false;
    bool     found     = false;
    bool     installed = false;
    uint8_t* call      = nullptr;
    int32_t  game_rel  = 0;
    int32_t  far_rel   = 0;
    fork_pfn fork      = nullptr; // the game's exe+270c80
  } site;

  constexpr int max_jobs   = 8;
  constexpr int max_levels = 18; // the lists' structure has room for as many

  constexpr int stay_alone = 1024; // jobs alone before the game's threads get it again
  constexpr int stay_game  = 8;    // jobs on the game's threads then
  constexpr int stay_slow  = 256;  // ... and when alone was slower

  // One pass's job at one level.  Only the update's thread writes these
  struct level_s
  {
    float    game    = 0.0f; // ticks on the game's threads, smoothed (0: not known)
    float    alone   = 0.0f; // ticks alone, smoothed
    int      left    = stay_game;
    bool     single  = false;
    uint32_t runs    = 0;
    uint32_t singles = 0;
  };

  struct job_s
  {
    void*   fn = nullptr;
    level_s levels [max_levels];
  };

  job_s jobs [max_jobs];

  // The least any job takes on the game's threads: the cost of waking them and waiting
  float
  LeastGame (void)
  {
    float least = FLT_MAX;

    for (const auto& j : jobs)
      for (const auto& l : j.levels)
        if (l.game > 0.0f)
          least = std::min (least, l.game);

    return least;
  }

  // In place of the game's call of exe+270c80 for one level of a pass
  void
  RunLevel (pool_s* pool, int threads, int level)
  {
    level_s* l = nullptr;

    if (threads > 1 && pool->count > 1 && level >= 0 && level < max_levels)
    {
      void* const fn = pool->records [0].fn;

      for (auto& j : jobs)
      {
        if (j.fn == nullptr)
          j.fn = fn;

        if (j.fn == fn)
        {
          l = &j.levels [level];
          break;
        }
      }
    }

    if (l == nullptr)
      return site.fork (pool, threads);

    const bool     single = l->single;
    const uint64_t t0     = __rdtsc ();

    site.fork (pool, single ? 1 : threads);

    const float ticks = static_cast <float> (__rdtsc () - t0);

    l->runs += 1;
    l->left -= 1;

    if (single)
    {
      l->singles += 1;
      l->alone    = l->alone == 0.0f ? ticks : l->alone + (ticks - l->alone) * 0.125f;

      // Slower alone, or more to do than before
      if (l->alone > l->game)
      {
        l->single = false;
        l->left   = stay_slow;
      }

      else if (l->left <= 0)
      {
        l->single = false;
        l->left   = stay_game;
      }
    }

    else
    {
      l->game = l->game == 0.0f ? ticks : l->game + (ticks - l->game) * 0.125f;

      // Try it alone, unless the threads clearly have work to share (taking turns at the list, they
      //   need several times as long for the same work as one thread)
      if (l->left <= 0)
      {
        l->single = l->game < LeastGame () * 4.0f;
        l->left   = l->single ? stay_alone : stay_slow;

        if (l->single)
          l->alone = 0.0f;
      }
    }
  }

  bool
  Find (void)
  {
    if (site.searched)
      return site.found;

    site.searched = true;

    if (game_state.is2017 ())
      return false;

    patch_site_s loop { "entity levels' job", loop_pattern, call_offset };

    if (! FindSite (loop))
      return false;

    // Its offset must be patchable in one store
    const uintptr_t a = reinterpret_cast <uintptr_t> (loop.addr + 1);

    if (! ((a & 7) <= 4 || (a & 15) <= 12))
    {
      SK_LOGi0 (L"The entity levels' job can not be patched in one store: no Small Jobs on One Thread");
      return false;
    }

    uint8_t* code = AllocNear (a, 4096);

    if (code == nullptr)
      return false;

    site.call = loop.addr;

    memcpy (&site.game_rel, site.call + 1, 4);

    site.fork = reinterpret_cast <fork_pfn> (site.call + 5 + site.game_rel);

    // The pointer first, then the code
    const void* fn = reinterpret_cast <const void *> (&RunLevel);
    memcpy (code, &fn, 8);

    emitter_s e { code + 16 };

    uint8_t* entry = e.p;

    e.bytes ({ 0x44, 0x8B, 0xC3 });              // mov r8d, ebx (the level)
    e.bytes ({ 0xFF, 0x25 }); e.rip (code);      // jmp [RunLevel]: returns to the game's loop

    FlushInstructionCache (GetCurrentProcess (), code, 4096);

    site.far_rel = static_cast <int32_t> (entry - (site.call + 5));
    site.found   = true;

    return true;
  }

  void
  Install (bool on)
  {
    if (on == site.installed)
      return;

    StoreDisp (site.call + 1, on ? site.far_rel : site.game_rel);

    site.installed = on;

    SK_LOGi0 (L"Small Jobs on One Thread: %ws", on ? L"on" : L"off");
  }
}

// The checkbox: the build has the levels' loop
bool
SK_FAR_SmallJobs_Found (void)
{
  return Find ();
}

// At the end of each frame, on the render thread: no update runs
void
SK_FAR_SmallJobs_EndFrame (void)
{
  if (Find ())
    Install (__FAR_SmallJobs);
}

// Before a reload: the game's code back
void
SK_FAR_SmallJobs_Shutdown (void)
{
  if (site.found)
    Install (false);
}

// FAR.Debug smalljobs [reset]
std::string
SK_FAR_SmallJobs_Status (bool reset)
{
  if (! Find ())
    return "Small Jobs on One Thread: the entity levels' loop is not in this build";

  // The time stamp counter's rate, over 5 ms
  LARGE_INTEGER q0, q1, freq;
  QueryPerformanceFrequency (&freq);
  QueryPerformanceCounter   (&q0);

  const uint64_t t0 = __rdtsc ();

  do { QueryPerformanceCounter (&q1); } while ((q1.QuadPart - q0.QuadPart) * 200 < freq.QuadPart);

  const double per_us = static_cast <double> (__rdtsc () - t0) * static_cast <double> (freq.QuadPart) /
                        (static_cast <double> (q1.QuadPart - q0.QuadPart) * 1e6);

  const auto base = reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr));

  std::string text = std::format ("Small Jobs on One Thread: {}\n", site.installed ? "on" : "off");

  for (auto& j : jobs)
  {
    if (j.fn == nullptr)
      continue;

    text += std::format ("  job exe+{:x}\n", reinterpret_cast <uintptr_t> (j.fn) - base);

    for (int i = 0; i < max_levels; ++i)
    {
      const level_s& l = j.levels [i];

      if (l.runs == 0)
        continue;

      text += std::format ( "    level {}: {} of {} alone ({}), {:.1f} us on the game's threads, {}\n",
                              i, l.singles, l.runs, l.single ? "now alone" : "now the game's threads",
                              l.game / per_us,
                              l.alone > 0.0f ? std::format ("{:.1f} us alone", l.alone / per_us) : "not tried alone" );
    }

    if (reset)
      for (auto& l : j.levels)
        l.runs = l.singles = 0;
  }

  return text;
}
