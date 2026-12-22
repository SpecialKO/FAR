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
// NieR:Automata - Reserve Less Memory (part of the FAR plug-in)
//
//   The game makes five memory pools as it starts (exe+86b970: WORK, BUFFER, GPURW_BUFFER, FILE and
//     TEXTURE ROOT), 4,404 MB with one HeapAlloc each, and everything it loads comes out of them.
//       Windows counts all of it as in use ("committed") at once: 6.1 GB for the game at the title
//         screen, where 0.6 GB of the pools hold anything.  In 37 scenes across the story 2.55 GB ever
//           did.  It costs next to no RAM (nobody touches the rest), but the PC's RAM and page file
//             together must have room for it: what limits how many games run side by side.
//
//   So FAR gives Windows back the parts of the pools the game has not used yet (decommits them, in
//     steps of 64 KB) and asks for them again (commits them) as the game's pools hand them out.  Used
//       memory is never given back, even once freed: the game reads some of its freed objects as a
//         scene ends (exe+3babe0), and expects their old contents.  Unused memory is all zeros, and
//           comes back as zeros.
//
//     - The pools: a block has a header of 40h bytes (+0 used, +30h size), its memory, and the size
//       again behind it; the next block follows.  A pool's object has its lock at +8 (used if +30h is
//       set), its first block at +48h and its end at +50h.  Pools are in pools: the game's handle of
//       one has the object at +0, its newest child at +10h, the next sibling at +20h.  One lock is
//       held while any pool is made or goes
//     - Two kinds of pool with the same code (exe+260a60 / 2613b0 allocate, exe+260690 / 260ff0 find a
//       free block for it, exe+2605c0 / 260f20 put a free block in the pool's lists), all under the
//       pool's lock.  FAR's hooks: a block that was found gets its memory before the game writes to it;
//       a new pool inside a pool, which the game allocates whole, only its two ends
//     - What the game has not used by the time FAR starts is found by a thread of FAR's: free blocks,
//       4 MB at a time under the locks, each 64 KB that holds nothing but zeros
//     - Safety net: should anything touch memory that was given back, an exception handler brings it
//       in and the code goes on; it finds the zeros it would have found there
//     - If Windows has no memory left when the game needs more, FAR waits up to 3 s (the page file may
//       grow), then the game's allocation fails, which it checks for nearly everywhere
//     - The game makes its pools before FAR loads: it still needs all 4.4 GB for about a second as it starts
//
//   Off by default.  2021+ code (all seven executables: the same code).  FAR.Debug mempool: what is given
//     back and how often it came in.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Memory"
#endif

#include "patching.h"

bool __FAR_ReserveLessMemory = false; // FAR.ReserveLessMemory

namespace
{
  // exe+86b98f: the five pools, one after the other: lea r9, [name] | r8d = kind | edx = size |
  //   lea rcx, [handle] | call exe+2623b0 | test eax, eax | jz.  The sizes are wildcards: mods change them
  constexpr const char* roots_pattern =
    "4C 8D 0D ?? ?? ?? ?? 45 33 C0 BA ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 0F 84 ?? ?? ?? ?? "
    "4C 8D 0D ?? ?? ?? ?? BA ?? ?? ?? ?? 41 B8 ?? 00 00 00 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 0F 84 ?? ?? ?? ?? "
    "4C 8D 0D ?? ?? ?? ?? BA ?? ?? ?? ?? 41 B8 ?? 00 00 00 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 0F 84 ?? ?? ?? ?? "
    "4C 8D 0D ?? ?? ?? ?? BA ?? ?? ?? ?? 41 B8 ?? 00 00 00 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 0F 84 ?? ?? ?? ?? "
    "4C 8D 0D ?? ?? ?? ?? BA ?? ?? ?? ?? 41 B8 ?? 00 00 00 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 0F 84";

  constexpr int       pools       = 5;
  constexpr ptrdiff_t first_size  = 35, next_size  = 38; // each pool's code
  constexpr ptrdiff_t first_lea   = 15, next_lea   = 18; // lea rcx, [handle] in it
  constexpr ptrdiff_t first_call  = 22, next_call  = 25; // call exe+2623b0 in it
  constexpr ptrdiff_t list_lock   = 0x34;                // in exe+2623b0: lea r14, [the lock for all pools]

  // exe+260690 and exe+260ff0
  constexpr const char* find_pattern =
    "48 89 5C 24 10 48 89 6C 24 18 56 41 56 41 57 48 83 EC 20 41 8B F1";

  // exe+260a60 and exe+2613b0
  constexpr const char* alloc_pattern =
    "40 57 41 54 41 55 41 56 41 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 68 48 89 6C 24 70 "
    "48 89 74 24 78 45 8B F1 49 8B F8 4C 8B FA";

  // exe+2605c0 and exe+260f20
  constexpr const char* insert_patterns [2] = { "40 53 48 83 EC 20 33 DB 48 89 4A 08 4D 8D 48 F8",
                                                "40 53 48 83 EC 20 45 33 DB 48 89 4A 08" };

  constexpr size_t chunk        = 0x10000;            // what is given back or brought in at once
  constexpr size_t step_chunks  = 64;                 // the thread's steps: 4 MB under the pools' locks
  constexpr double patience_ms  = 3000.0;             // when Windows has no memory: how long FAR keeps asking
  constexpr DWORD  retry_ms     = 100;                // ... and how often

  constexpr size_t header       = 0x40;               // of a block
  constexpr size_t block_extra  = header + 8;         // ... and the size behind its memory

  template <typename T> T& At (void* p, size_t offset) { return *reinterpret_cast <T *> (static_cast <uint8_t *> (p) + offset); }

  using byte_map = std::unique_ptr <std::atomic <uint8_t> []>;

  // One of the game's five pools; the maps have a byte for each 64 KB
  struct pool_s
  {
    uint8_t* start  = nullptr;
    uint8_t* end    = nullptr;
    size_t   chunks = 0;
    byte_map gone;             // given back to Windows
    byte_map seen;             // the thread looked at it
  } pool [pools];

  using Find_pfn   = uint8_t* (__fastcall *)(uint8_t* heap, size_t size, size_t align, int pool_inside);
  using Insert_pfn = void     (__fastcall *)(uint8_t* heap, uint8_t* block, size_t size);
  using Alloc_pfn  = uint8_t* (__fastcall *)(uint8_t* heap, size_t size, size_t align, int mode);

  Find_pfn   Find_Original   [2] = { };
  Insert_pfn Insert_Original [2] = { };
  Alloc_pfn  Alloc_Original  [2] = { };

  struct
  {
    bool              searched       = false;
    bool              found          = false;
    bool              hooked         = false;
    void*             handles [pools] = { };     // the game's handles of its pools
    CRITICAL_SECTION* list           = nullptr;  // held while any pool is made or goes; in use if +28h is set
    void*             find    [2]    = { };
    void*             insert  [2]    = { };
    void*             alloc   [2]    = { };
  } game;

  bool               on       = false;     // render thread only
  std::atomic <bool> bringing { false };   // the hooks bring in what the game gets
  std::atomic <bool> hurry    { false };   // FAR goes, or the option goes off: no waiting for memory
  HANDLE             thread   = nullptr;
  HANDLE             stop     = nullptr;
  void*              handler  = nullptr;

  thread_local int alloc_mode = 0; // of the allocation this thread is in; 1: at the end of the block, 2: for a new pool

  std::atomic <uint64_t> commits { 0 }, commit_ticks { 0 }, commit_max { 0 }, failures { 0 }, touches { 0 };
  std::atomic <int>      fail_next { 0 }; // FAR.Debug mempool fail

  LONGLONG
  QPC (void)
  {
    LARGE_INTEGER now;
    QueryPerformanceCounter (&now);

    return now.QuadPart;
  }

  const double qpc_ms = []
  {
    LARGE_INTEGER freq;
    QueryPerformanceFrequency (&freq);

    return 1000.0 / static_cast <double> (freq.QuadPart);
  }();

  pool_s*
  PoolOf (const uint8_t* p)
  {
    for (auto& it : pool)
      if (p >= it.start && p < it.end)
        return &it;

    return nullptr; // a pool of FAR's own (detailed_areas.cpp, movies.cpp)
  }

  // The 64 KB steps are the address space's
  size_t   Index (const pool_s& p, const uint8_t* at) { return (reinterpret_cast <uintptr_t> (at) >> 16) - (reinterpret_cast <uintptr_t> (p.start) >> 16); }
  uint8_t* Chunk (const pool_s& p, size_t i)          { return reinterpret_cast <uint8_t *> (((reinterpret_cast <uintptr_t> (p.start) >> 16) + i) << 16); }

  // The first and one past the last whole step inside [a, b)
  void
  Whole (const pool_s& p, uint8_t* a, uint8_t* b, size_t& first, size_t& last)
  {
    first = Index (p, a + chunk - 1);
    last  = std::max (first, b > a ? Index (p, b) : first);
  }

  size_t
  GoneBytes (void)
  {
    size_t n = 0;

    for (auto& it : pool)
      for (size_t i = 0; i < it.chunks; ++i)
        n += it.gone [i].load (std::memory_order_relaxed);

    return n * chunk;
  }

  bool
  CommitRun (uint8_t* from, size_t size)
  {
    const LONGLONG start   = QPC ();
    bool           waiting = false;

    for (;;)
    {
      const LONGLONG t0 = QPC ();

      const bool fail = fail_next.load () > 0 && fail_next.fetch_sub (1) > 0;

      if ((! fail) && VirtualAlloc (from, size, MEM_COMMIT, PAGE_READWRITE) != nullptr)
      {
        const uint64_t took = static_cast <uint64_t> (QPC () - t0);

        commits      += 1;
        commit_ticks += took;

        for (uint64_t most = commit_max; took > most && ! commit_max.compare_exchange_weak (most, took); ) ;

        if (waiting)
          SK_LOGi0 ( L"Windows has memory for %zu KB of the game's again, after %.0f ms", size >> 10,
                       static_cast <double> (QPC () - start) * qpc_ms );

        return true;
      }

      if (hurry)
        return false;

      if (! waiting)
        SK_LOGi0 (L"Windows has no memory for %zu KB of the game's (error %u): waiting", size >> 10, GetLastError ());

      waiting = true;

      if (static_cast <double> (QPC () - start) * qpc_ms >= patience_ms)
        break;

      // Not Sleep: Special K has it return at once on the render and the window thread
      WaitForSingleObject (GetCurrentProcess (), retry_ms);
    }

    ++failures;
    SK_LOGi0 (L"Windows still has no memory: the game's request for %zu KB fails", size >> 10);

    return false;
  }

  // Brings in what of [a, b) was given back
  bool
  Bring (uint8_t* a, uint8_t* b)
  {
    pool_s* p = PoolOf (a);

    if (p == nullptr || b <= a)
      return true;

    const size_t last = Index (*p, std::min (b, p->end) - 1) + 1;

    for (size_t i = Index (*p, a); i < last; ++i)
    {
      size_t n = i;

      while (n < last && p->gone [n])
        ++n;

      if (n == i)
        continue;

      // The pool's own first and last steps are never given back: a whole number of steps
      if (! CommitRun (Chunk (*p, i), (n - i) * chunk))
        return false;

      for (; i < n; ++i)
        p->gone [i] = 0;
    }

    return true;
  }

  // Gives the steps [first, last) back
  void
  Give (pool_s& p, size_t first, size_t last)
  {
    for (size_t i = first; i < last; ++i)
      p.gone [i] = 1;

#pragma warning (suppress: 6250) // the addresses stay the game's
    if (! VirtualFree (Chunk (p, first), (last - first) * chunk, MEM_DECOMMIT))
      for (size_t i = first; i < last; ++i)
        p.gone [i] = 0;
  }

  // Before the game writes to the free block its pool picked: the part it is about to use
  template <int K>
  uint8_t* __fastcall
  Find_Detour (uint8_t* heap, size_t size, size_t align, int pool_inside)
  {
    uint8_t* block =
      Find_Original [K] (heap, size, align, pool_inside);

    if (block == nullptr || ! bringing)
      return block;

    pool_s* p = PoolOf (block);

    if (p == nullptr)
      return block;

    const size_t has  = At <size_t> (block, 0x30);
    uint8_t*     end  = block + block_extra + has;
    uint8_t*     from = block;
    bool         ok   = true;

    // The block's header, its memory where the alignment puts it, the size behind it and the header of
    //   what is left; and 64 KB more, for code that reads a little past its memory
    if (alloc_mode != 1)
      end = std::min (end, block + block_extra + align + size + header + chunk);

    // Memory for a new pool (exe+261de0; whoever else asks this way wants 1E8h bytes at most): what lies
    //   between its ends comes in as the new pool hands it out
    if (alloc_mode == 2 && size > chunk)
    {
      ok   = Bring (block, block + block_extra + align + header + chunk);
      from = block + header + size;
    }

    if (! ok || ! Bring (from, end))
    {
      Insert_Original [K] (heap, block, has + 8); // as it was

      return nullptr;
    }

    return block;
  }

  // As a free block goes into its pool's lists: its header and the size behind it must be there
  template <int K>
  void __fastcall
  Insert_Detour (uint8_t* heap, uint8_t* block, size_t size)
  {
    pool_s* p = bringing ? PoolOf (block) : nullptr;

    if (p != nullptr)
    {
      Bring (block,                     block + header);
      Bring (block + header - 8 + size, block + header + size);
    }

    Insert_Original [K] (heap, block, size);
  }

  template <int K>
  uint8_t* __fastcall
  Alloc_Detour (uint8_t* heap, size_t size, size_t align, int mode)
  {
    const int was = alloc_mode;

    alloc_mode = mode;
    uint8_t* block = Alloc_Original [K] (heap, size, align, mode);
    alloc_mode = was;

    return block;
  }

  // Something touched memory that was given back: bring it in, go on
  LONG CALLBACK
  OnException (EXCEPTION_POINTERS* info)
  {
    const EXCEPTION_RECORD* e = info->ExceptionRecord;

    // Reads (0) and writes (1) only
    if (e->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || e->NumberParameters < 2 || e->ExceptionInformation [0] > 1)
      return EXCEPTION_CONTINUE_SEARCH;

    auto*   at = reinterpret_cast <uint8_t *> (e->ExceptionInformation [1]);
    pool_s* p  = PoolOf (at);

    MEMORY_BASIC_INFORMATION mbi = { };

    if (p == nullptr || VirtualQuery (at, &mbi, sizeof (mbi)) == 0)
      return EXCEPTION_CONTINUE_SEARCH;

    // Another thread brought it in meanwhile
    if (mbi.State == MEM_COMMIT)
      return mbi.Protect == PAGE_READWRITE ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;

    const size_t i = Index (*p, at);

    if (! CommitRun (Chunk (*p, i), chunk))
      return EXCEPTION_CONTINUE_SEARCH;

    p->gone [i] = 0;

    ++touches;

    return EXCEPTION_CONTINUE_EXECUTION;
  }

  struct lock_s
  {
    CRITICAL_SECTION* cs;

    lock_s (CRITICAL_SECTION* it, bool used) : cs (used ? it : nullptr) { if (cs != nullptr) EnterCriticalSection (cs); }
   ~lock_s (void)                                                       { if (cs != nullptr) LeaveCriticalSection (cs); }
  };

  // The thread's step in one pool and the pools inside it (the lock for all pools is held): looks at up
  //   to 'left' steps of 64 KB in free blocks, gives back those that hold only zeros
  void
  GiveUnused (void* handle, size_t& left, std::vector <void *>& done, int depth = 0)
  {
    void* heap = At <void *> (handle, 0x00);

    if (heap == nullptr || depth > 8)
      return;

    if (std::find (done.begin (), done.end (), heap) == done.end ())
    {
      const lock_s lock (&At <CRITICAL_SECTION> (heap, 0x08), At <int> (heap, 0x30) != 0);

      uint8_t* at  = At <uint8_t *> (heap, 0x48);
      uint8_t* end = At <uint8_t *> (heap, 0x50);
      pool_s*  p   = PoolOf (at);

      while (p != nullptr && at < end && left > 0)
      {
        const int    used = At <int>    (at, 0x00);
        const size_t size = At <size_t> (at, 0x30);

        if (used < 0 || used > 1 || size > static_cast <size_t> (end - at))
          break; // not a block: leave this pool alone

        if (used == 0)
        {
          size_t first, last, run = 0; // empty steps in a row, given back together
          Whole (*p, at + header, at + header + size, first, last);

          size_t i = first;

          for (; i < last && left > 0; ++i)
          {
            bool empty = false;

            if (! p->seen [i] && ! p->gone [i])
            {
              const uint8_t* c = Chunk (*p, i);

              empty = *reinterpret_cast <const uint64_t *> (c) == 0 && memcmp (c, c + 8, chunk - 8) == 0;

              p->seen [i] = 1;
              --left;
            }

            if (empty)
              ++run;

            else if (run > 0)
            {
              Give (*p, i - run, i);
              run = 0;
            }
          }

          if (run > 0)
            Give (*p, i - run, i);
        }

        if (left > 0)
          at += block_extra + size;
      }

      if (left == 0)
        return;

      done.push_back (heap);
    }

    for (void* child = At <void *> (handle, 0x10); child != nullptr && left > 0; child = At <void *> (child, 0x20))
      GiveUnused (child, left, done, depth + 1);
  }

  DWORD WINAPI
  Thread (LPVOID)
  {
    SetThreadDescription (GetCurrentThread (), L"[FAR] Reserve Less Memory");

    // Special K may enable the hooks later (a queue, as it starts): each function starts with a jump then
    for (int k = 0; k < 2; ++k)
      for (const void* fn : { game.find [k], game.insert [k], game.alloc [k] })
        while (*static_cast <const volatile uint8_t *> (fn) != 0xE9 && *static_cast <const volatile uint8_t *> (fn) != 0xFF)
          if (WaitForSingleObject (stop, 100) != WAIT_TIMEOUT)
            return 0;

    // An allocation that was already past them is long done by then
    if (WaitForSingleObject (stop, 200) != WAIT_TIMEOUT)
      return 0;

    const LONGLONG t0 = QPC ();

    std::vector <void *> done;
    double               longest = 0.0;

    for (;;)
    {
      size_t         left = step_chunks;
      const LONGLONG t    = QPC ();

      {
        const lock_s lock (game.list, At <int> (game.list, 0x28) != 0);

        for (void* handle : game.handles)
          if (left > 0)
            GiveUnused (handle, left, done);
      }

      longest = std::max (longest, static_cast <double> (QPC () - t) * qpc_ms);

      if (left > 0)
        break;

      if (WaitForSingleObject (stop, 1) != WAIT_TIMEOUT)
        return 0;
    }

    size_t all = 0;

    for (const auto& it : pool)
      all += it.end - it.start;

    SK_LOGi0 ( L"Reserve Less Memory: %zu of the game's %zu MB given back (in %.1f s, at most %.2f ms at once)",
                 GoneBytes () >> 20, all >> 20, static_cast <double> (QPC () - t0) * qpc_ms / 1000.0, longest );

    return 0;
  }

  // The two matches of a pattern
  bool
  FindTwo (const char* name, const char* pattern, void* (&out) [2])
  {
    std::vector <uint8_t> bytes, mask;
    ParsePattern (pattern, bytes, mask);

    uint8_t* a = ScanCode (bytes, mask);
    uint8_t* b = a != nullptr ? ScanCode (bytes, mask, a + 1) : nullptr;

    if (b == nullptr || ScanCode (bytes, mask, b + 1) != nullptr)
    {
      SK_LOGi0 (L"Signature not found twice: %hs", name);
      return false;
    }

    out [0] = a;
    out [1] = b;

    return true;
  }

  uint8_t*
  RipTarget (uint8_t* at) // of the 4 bytes that end an instruction
  {
    int32_t disp;
    memcpy (&disp, at, 4);

    return at + 4 + disp;
  }

  bool
  Find (void)
  {
    if (game.searched)
      return game.found;

    game.searched = true;

    if (game_state.is2017 ())
      return false;

    patch_site_s roots   { "memory pools",            roots_pattern,       0 };
    patch_site_s insert0 { "pools' free blocks",      insert_patterns [0], 0 };
    patch_site_s insert1 { "pools' free blocks (2)",  insert_patterns [1], 0 };

    if (! FindSite (roots)   || ! FindTwo ("pools' search",      find_pattern,  game.find)  ||
        ! FindSite (insert0) || ! FindTwo ("pools' allocations", alloc_pattern, game.alloc) ||
        ! FindSite (insert1))
      return false;

    // The pools' handles; the function that makes them has the lock
    uint8_t* make = nullptr;

    for (int i = 0; i < pools; ++i)
    {
      uint8_t* code = roots.addr + (i == 0 ? 0 : first_size + (i - 1) * next_size);

      game.handles [i] = RipTarget (code + (i == 0 ? first_lea : next_lea) + 3);

      uint8_t* target  = RipTarget (code + (i == 0 ? first_call : next_call) + 1);

      if (make != nullptr && make != target)
        return false;

      make = target;
    }

    constexpr uint8_t lea_r14 [] = { 0x4C, 0x8D, 0x35 };

    if (memcmp (make + list_lock, lea_r14, sizeof (lea_r14)) != 0)
    {
      SK_LOGi0 (L"The memory pools' lock was not found: no Reserve Less Memory");
      return false;
    }

    game.list       = reinterpret_cast <CRITICAL_SECTION *> (RipTarget (make + list_lock + 3));
    game.insert [0] = insert0.addr;
    game.insert [1] = insert1.addr;
    game.found      = true;

    return true;
  }

  bool
  Hook (void)
  {
    if (game.hooked)
      return true;

    if ( MH_OK != SK_CreateFuncHook ( L"NieR:Automata Memory Pool's Search",          game.find   [0], Find_Detour   <0>, static_cast_p2p <void> (&Find_Original   [0]) ) ||
         MH_OK != SK_CreateFuncHook ( L"NieR:Automata Memory Pool's Search (2)",      game.find   [1], Find_Detour   <1>, static_cast_p2p <void> (&Find_Original   [1]) ) ||
         MH_OK != SK_CreateFuncHook ( L"NieR:Automata Memory Pool's Free Block",      game.insert [0], Insert_Detour <0>, static_cast_p2p <void> (&Insert_Original [0]) ) ||
         MH_OK != SK_CreateFuncHook ( L"NieR:Automata Memory Pool's Free Block (2)",  game.insert [1], Insert_Detour <1>, static_cast_p2p <void> (&Insert_Original [1]) ) ||
         MH_OK != SK_CreateFuncHook ( L"NieR:Automata Memory Pool's Allocation",      game.alloc  [0], Alloc_Detour  <0>, static_cast_p2p <void> (&Alloc_Original  [0]) ) ||
         MH_OK != SK_CreateFuncHook ( L"NieR:Automata Memory Pool's Allocation (2)",  game.alloc  [1], Alloc_Detour  <1>, static_cast_p2p <void> (&Alloc_Original  [1]) ) )
    {
      SK_LOGi0 (L"The memory pools' functions could not be hooked: no Reserve Less Memory");
      game.found = false;

      return false;
    }

    for (int k = 0; k < 2; ++k)
      for (void* fn : { game.find [k], game.insert [k], game.alloc [k] })
        if (const auto status = SK_EnableHook (fn) ; status != MH_OK && status != MH_ERROR_ENABLED)
        {
          SK_LOGi0 (L"The memory pools' hooks could not be enabled (%d): no Reserve Less Memory", static_cast <int> (status));
          game.found = false;

          return false;
        }

    game.hooked = true;

    return true;
  }

  void
  Start (void)
  {
    // Not made yet: the next frame
    for (void* handle : game.handles)
      if (At <void *> (handle, 0x00) == nullptr)
        return;

    if (! Hook ())
      return;

    for (int i = 0; i < pools; ++i)
    {
      void* heap = At <void *> (game.handles [i], 0x00);

      pool [i].start  = At <uint8_t *> (heap, 0x48);
      pool [i].end    = At <uint8_t *> (heap, 0x50);
      pool [i].chunks = Index (pool [i], pool [i].end) + 1;

      for (auto* map : { &pool [i].gone, &pool [i].seen })
        if (*map == nullptr)
          *map = std::make_unique <std::atomic <uint8_t> []> (pool [i].chunks + 1);

      // Turned on again: all of it is there, and the thread looks at all of it again
      for (size_t c = 0; c < pool [i].chunks; ++c)
        pool [i].seen [c] = 0;
    }

    handler  = AddVectoredExceptionHandler (1, OnException);
    stop     = CreateEventW (nullptr, TRUE, FALSE, nullptr);
    bringing = true;
    on       = true;

    if (handler != nullptr && stop != nullptr)
      thread = CreateThread (nullptr, 0, Thread, nullptr, 0, nullptr);

    SK_LOGi0 (L"Reserve Less Memory: on");
  }

  // The game gave the pool itself back to Windows (it does as it exits): nothing of it is reserved
  bool
  Released (const pool_s& p)
  {
    MEMORY_BASIC_INFORMATION mbi = { };

    for (size_t i = 0; i < p.chunks; ++i)
      if (p.gone [i])
        return VirtualQuery (Chunk (p, i), &mbi, sizeof (mbi)) != 0 && mbi.State == MEM_FREE;

    return false;
  }

  // Everything back as the game had it.  False if Windows has no memory for it: it stays on
  bool
  Stop (void)
  {
    if (thread != nullptr)
    {
      SetEvent            (stop);
      WaitForSingleObject (thread, INFINITE); // a step takes about a millisecond
      CloseHandle         (thread);
      thread = nullptr;
    }

    const LONGLONG t0 = QPC ();

    // Without waiting if Windows has no memory: the render thread is here
    hurry = true;

    const bool whole =
      std::all_of (std::begin (pool), std::end (pool),
                     [](const pool_s& it) { return Released (it) || Bring (it.start, it.end); });

    hurry = false;

    if (! whole)
      return false;

    bringing = false;
    on       = false;

    if (stop != nullptr)
      CloseHandle (stop);

    if (handler != nullptr)
      RemoveVectoredExceptionHandler (handler);

    stop    = nullptr;
    handler = nullptr;

    SK_LOGi0 (L"Reserve Less Memory: off (all of it back in %.1f ms)", static_cast <double> (QPC () - t0) * qpc_ms);

    return true;
  }
}

// The checkbox: the build has the pools
bool
SK_FAR_MemoryPools_Found (void)
{
  return Find ();
}

// At the end of each frame, on the render thread
void
SK_FAR_MemoryPools_EndFrame (void)
{
  if (__FAR_ReserveLessMemory == on)
    return;

  if (__FAR_ReserveLessMemory)
  {
    if (Find ())
      Start ();
  }

  else if (! Stop ())
  {
    SK_LOGi0 (L"Reserve Less Memory stays on: Windows has no memory for the rest of the game's");

    __FAR_ReserveLessMemory = true;
  }
}

// The control panel: MB given back, and in all
bool
SK_FAR_MemoryPools_Given (size_t& given, size_t& all)
{
  if (! on)
    return false;

  given = GoneBytes () >> 20;
  all   = 0;

  for (const auto& it : pool)
    all += it.end - it.start;

  all >>= 20;

  return true;
}

// Before FAR goes (a reload, the end): the game's memory back
void
SK_FAR_MemoryPools_Shutdown (void)
{
  if (! on || Stop ())
    return;

  // The hooks go with this copy of FAR, but its exception handler must not: it stays loaded
  HMODULE self = nullptr;

  GetModuleHandleExW ( GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                         reinterpret_cast <LPCWSTR> (&OnException), &self );

  SK_LOGi0 (L"Reserve Less Memory: Windows has no memory for the rest of the game's; this copy of FAR stays loaded");
}

// FAR.Debug mempool [touch|fail <n>]
std::string
SK_FAR_MemoryPools_Status (const std::string& what, int n)
{
  if (! Find ())
    return "Reserve Less Memory: the memory pools are not in this build";

  if (! on)
    return "Reserve Less Memory: off";

  if (what == "fail")
  {
    fail_next = std::max (0, n);

    return std::format ("The next {} tries to bring memory in fail", fail_next.load ());
  }

  // Reads and writes memory that was given back: the safety net
  if (what == "touch")
  {
    for (auto& it : pool)
      for (size_t i = 0; i < it.chunks; ++i)
        if (it.gone [i])
        {
          auto* at = reinterpret_cast <volatile uint64_t *> (Chunk (it, i));

          const uint64_t before = *at;

          *at = 1; const uint64_t after = *at;
          *at = 0;

          return std::format ("Touched {:x}: read {}, wrote 1, read {}; touches so far: {}",
                                reinterpret_cast <uintptr_t> (at), before, after, touches.load ());
        }

    return "Nothing is given back";
  }

  std::string text;
  size_t      given = 0, all = 0;

  constexpr const char* names [pools] = { "WORK", "BUFFER", "GPURW_BUFFER", "FILE", "TEXTURE" };

  SK_FAR_MemoryPools_Given (given, all);

  text = std::format ( "Reserve Less Memory: on, {} of {} MB given back; brought in {} times ({:.1f} ms in all, at most "
                       "{:.2f} ms), {} failed; touched while given back: {}",
                         given, all, commits.load (), static_cast <double> (commit_ticks.load ()) * qpc_ms,
                         static_cast <double> (commit_max.load ()) * qpc_ms, failures.load (), touches.load () );

  for (int i = 0; i < pools; ++i)
  {
    size_t gone = 0;

    for (size_t c = 0; c < pool [i].chunks; ++c)
      gone += pool [i].gone [c];

    text += std::format ("; {} {}/{}", names [i], gone * chunk >> 20, (pool [i].end - pool [i].start) >> 20);
  }

  return text;
}
