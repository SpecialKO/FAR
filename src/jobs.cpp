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
// NieR:Automata - the game's parallel jobs: Keep Worker Threads Awake, and a probe of them
//
//   The game runs a job on a pool's threads with exe+270c80 (pool, threads; addresses here: Steam's
//     2026 build): it wakes each worker (ReleaseSemaphore on the worker's start semaphore), runs the
//       job's function itself, then waits for each worker's done semaphore in turn.  The pool
//         exe+102A130 has 6 records (the caller and 5 workers).  The workers loop in exe+270d80:
//           wait for start (exe+270dc8), run the job, release done (exe+270db9).  The update thread
//             alone runs about 40 jobs a frame, many of them a few microseconds long, and each one
//               costs about 7 us more in the kernel's wakes and waits.
//
//   Keep Worker Threads Awake (FAR.KeepWorkersAwake, 2021+ code, 12 or more CPU threads for the
//     game): a worker that finished a job spins up to 50 us for the next one before it sleeps in the
//       kernel, and FAR's copy of exe+270c80 hands a job to a spinning worker with a flag instead of a
//         semaphore, then spins on the workers' done flags before it sleeps.  The sewer at 3840x2160,
//           uncapped: update 1.60 -> 1.31 ms a frame, 262 -> 281 FPS, 4.65 -> 5.55 cores of CPU time;
//             the City Ruins at 60 FPS: 1.69 -> 2.15 cores, for nothing.  On by default all the same.
//
//     Each side falls back to the game's semaphores:
//       - waking: a worker's state goes 1 (spinning) -> 2 (handed a job) by the fork's CAS, or
//           1 -> 0 (asleep) by its own at the end of its spin; whoever wins decides, and a worker
//             that is not spinning gets ReleaseSemaphore.  A spinning worker also polls its
//               semaphore every 20 us, for releases from the game's own copy (or anyone else).
//       - done: only for forks FAR's copy runs, each numbered per worker (fork_seq, set before the
//           wake): the worker sets done_seq to the number, then releases the semaphore only if the
//             fork's thread sleeps for that number (jsleep, CAS number -> 0); the fork's thread
//               sets jsleep, then looks at done_seq again (Dekker).  The numbers matter: a worker
//                 paused by Windows between its done_seq and its look at jsleep must not take the
//                   next fork's sleep for its own, or that fork joins before the worker ran its job.
//
//     So any mix of the game's code and FAR's works, in any order of patching and unpatching (a
//       reload puts every byte back at once).  Installed in two steps a couple of frames apart all
//         the same: FAR's copy of exe+270c80 first, then the worker loop's two calls.
//
//     The worker loop's calls become call [rip+x] to FAR's pointers: the same 6 bytes as the game's
//       call [import], so a worker inside FAR's function (spinning, most of the time) returns to the
//         same place whichever bytes are there by then.  A 5-byte call | nop returned to the nop,
//           which the game's bytes turn into the last byte of its call: the workers ran off into
//             their loop's exit and the game hung.  Each patch is one aligned 8-byte store when it
//               fits in one, so no thread runs half of an instruction.
//
//   FAR.Debug jobspin [<us>|setting]: the spin's length in place of the setting's (0: off), or back
//     to the setting; no argument: the hand-off's state and counts.
//
//   FAR.Debug jobprobe [<frames>]: while it runs, FAR's copy of exe+270c80 takes its place: the same
//     steps, timed, and each worker's share wrapped to time when it started and ended.
//       logs\far_jobprobe.txt.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Jobs"
#endif

#include "patching.h"

#include <intrin.h>

namespace
{
  using job_pfn     = void  (*)        (uint64_t, void*);
  using wait_pfn    = DWORD (WINAPI *) (HANDLE, DWORD);
  using release_pfn = BOOL  (WINAPI *) (HANDLE, LONG, LPLONG);

  struct record_s
  {
    void*   pool;
    uint64_t index;
    HANDLE  start;
    HANDLE  done;
    job_pfn fn;
    void*   arg;
  };

  static_assert (sizeof (record_s) == 0x30);

  struct pool_s
  {
    record_s*         records;
    int32_t           count;
    int32_t           flags;
    volatile int32_t  active;
    volatile LONG     busy;
  };

  // exe+270c80: test edx, edx | je | push rbx | sub rsp, 20h | cmp edx, [rcx+8] | ...
  constexpr const char* fork_pattern =
    "85 D2 0F 84 ?? ?? ?? ?? 53 48 83 EC 20 3B 51 08 48 8B D9 8B 41 14 0F 4F 51 08 85 C0 0F 85 ?? ?? ?? ?? "
    "48 89 7C 24 40 BF 01 00 00 00";

  // exe+270d80, the workers' loop: wait for start, run the job, release done (exe+270db9), wait for
  //   start (exe+270dc8); found once in every 2021+ executable
  constexpr const char* worker_pattern =
    "48 89 5C 24 08 57 48 83 EC 20 48 8B 39 48 8B D9 48 8B 49 10 BA FF FF FF FF FF 15 ?? ?? ?? ?? "
    "F6 47 0C 02 75 ?? 48 8B 53 28 33 C9 FF 53 20 48 8B 4B 18 45 33 C0 41 8D 50 01 FF 15 ?? ?? ?? ?? "
    "48 8B 4B 10 BA FF FF FF FF FF 15 ?? ?? ?? ?? F6 47 0C 02 74";

  constexpr ptrdiff_t done_offset = 0x39; // call [ReleaseSemaphore]
  constexpr ptrdiff_t wait_offset = 0x48; // call [WaitForSingleObject]

  constexpr int max_threads = 8;

  // Keep Worker Threads Awake: how long each spin lasts, and the CPU threads the game must have for
  //   it (the pool's 6 spinning, and as many again for the render thread and the rest)
  constexpr int setting_spin_us = 50;
  constexpr int min_cpu_threads = 12;

  //////////////////////////////////////////////////////////////////////////////
  // The probe's records
  //////////////////////////////////////////////////////////////////////////////
  struct share_s
  {
    job_pfn           fn;
    void*             arg;
    volatile uint64_t t_start;
    volatile uint64_t t_end;
  };

  struct fork_s
  {
    uint64_t caller;
    uint64_t fn;
    uint64_t pool;
    uint32_t frame;
    uint32_t tid;
    int32_t  n;
    int32_t  handed;
    uint64_t t0, t1, t2, t3;            // entry, the workers woken, own share done, all joined
    uint64_t rel   [max_threads];       // before each worker's wake
    uint64_t start [max_threads];       // each worker's share: start, end
    uint64_t end   [max_threads];
    uint64_t joined [max_threads];      // each wait returned
  };

  struct probe_s
  {
    int      state       = 0; // 0 idle, 1 asked, 2 recording, 3 draining
    int      asked       = 0;
    int      frames_left = 0;
    int      drain       = 0;

    uint64_t tsc0        = 0;
    LONGLONG qpc0        = 0;

    struct counts_s { uint64_t v [7]; } counts0 = { };

    volatile uint32_t frame = 0;

    std::vector <fork_s>    ring;
    std::atomic <uint64_t>  count { 0 };
  } probe;

  //////////////////////////////////////////////////////////////////////////////
  // The hand-off's state, per worker
  //////////////////////////////////////////////////////////////////////////////
  struct alignas (64) slot_s
  {
    HANDLE            start     = nullptr;
    HANDLE            done      = nullptr;
    std::atomic <int>      wstate   { 0 }; // 0 asleep (or not known), 1 spinning, 2 handed a job
    std::atomic <uint32_t> fork_seq { 0 }; // the number of FAR's fork that woke it (0: not FAR's)
    std::atomic <uint32_t> done_seq { 0 }; // the number of the fork it last finished
    std::atomic <uint32_t> jsleep   { 0 }; // the number the fork's thread sleeps in the kernel for (0: none)
    uint32_t               next_seq = 0;   // the fork's thread's count (one fork at a time per pool)

    // The worker's own counts (only it writes them)
    std::atomic <uint64_t> polls     { 0 }; // it took a semaphore release while spinning
    std::atomic <uint64_t> sleeps    { 0 }; // its spin ended, it slept
    std::atomic <uint64_t> anomalies { 0 }; // handed a job and released by semaphore at once
  };

  constexpr int max_slots = 32;

  slot_s            slots [max_slots];
  std::atomic <int> slots_used { 0 };

  struct pool_entry_s
  {
    pool_s* pool;
    int     first;
    int     count;
  };

  pool_entry_s      pools [8]  = { };
  std::atomic <int> pools_used { 0 };
  SRWLOCK           registry   = SRWLOCK_INIT;

  // The forks' counts, added once per fork
  struct alignas (64) fork_counts_s
  {
    std::atomic <uint64_t> handed       { 0 }; // wakes by flag
    std::atomic <uint64_t> kernel_wakes { 0 }; // wakes by semaphore (the worker was not spinning)
    std::atomic <uint64_t> joins_fast   { 0 }; // done seen while spinning
    std::atomic <uint64_t> joins_kernel { 0 }; // the fork's thread slept in the kernel
  } fork_counts;

  // handed, kernel wakes, fast joins, kernel joins, polls, sleeps, anomalies
  probe_s::counts_s
  TakeCounts (void)
  {
    probe_s::counts_s c = { { fork_counts.handed.load (), fork_counts.kernel_wakes.load (),
                              fork_counts.joins_fast.load (), fork_counts.joins_kernel.load (), 0, 0, 0 } };

    const int n = slots_used.load (std::memory_order_acquire);

    for ( int i = 0 ; i < n ; ++i )
    {
      c.v [4] += slots [i].polls    .load (std::memory_order_relaxed);
      c.v [5] += slots [i].sleeps   .load (std::memory_order_relaxed);
      c.v [6] += slots [i].anomalies.load (std::memory_order_relaxed);
    }

    return c;
  }

  // A count only one thread writes: no locked add
  void
  Bump (std::atomic <uint64_t>& c)
  {
    c.store (c.load (std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  }

  std::atomic <uint64_t> spin_ticks { 0 };     // a spin's length in time stamp ticks (0: off)
  std::atomic <bool>     handoff    { false }; // the worker loop's calls are FAR's and spin is on
  std::atomic <int>      debug_spin { -1 };    // us, from FAR.Debug jobspin (-1: the setting's)
  int                    active_us    = 0;     // the spin the hand-off runs with
  double                 ticks_per_us = 0.0;
  uint64_t               poll_ticks   = 0;
  int                    cpu_threads  = 0;     // the CPU threads the game may run on

  //////////////////////////////////////////////////////////////////////////////
  // Where things are
  //////////////////////////////////////////////////////////////////////////////
  struct sites_s
  {
    bool        searched = false;
    uint8_t*    fork     = nullptr;
    uint8_t*    done     = nullptr;
    uint8_t*    wait     = nullptr;

    uint8_t     saved_fork [5] = { };
    uint8_t     saved_done [6] = { };
    uint8_t     saved_wait [6] = { };

    bool        fork_installed   = false;
    bool        worker_installed = false;

    uint8_t*    thunks   = nullptr; // the fork's jmp [rip] (16 bytes), then FAR's done and wait pointers
  } site;

  wait_pfn    wait_fn    = nullptr; // the game's imports, as its calls go
  release_pfn release_fn = nullptr;

  int stage        = 0; // 0 off, 1 FAR's fork copy only, 2 hand-off on, 3 worker calls back to the game's
  int stage_frames = 0;

  //////////////////////////////////////////////////////////////////////////////
  // The hand-off
  //////////////////////////////////////////////////////////////////////////////
  slot_s*
  FindStart (HANDLE h)
  {
    const int n = slots_used.load (std::memory_order_acquire);

    for ( int i = 0 ; i < n ; ++i )
      if (slots [i].start == h)
        return &slots [i];

    return nullptr;
  }

  slot_s*
  FindDone (HANDLE h)
  {
    const int n = slots_used.load (std::memory_order_acquire);

    for ( int i = 0 ; i < n ; ++i )
      if (slots [i].done == h)
        return &slots [i];

    return nullptr;
  }

  // The slots of a pool's records 1.., registered the first time; nullptr if they no longer match
  slot_s*
  PoolSlots (pool_s* pool)
  {
    auto Match = [&](const pool_entry_s& e) -> slot_s*
    {
      if (e.count != pool->count)
        return nullptr;

      for ( int i = 1 ; i < e.count ; ++i )
        if (slots [e.first + i - 1].start != pool->records [i].start ||
            slots [e.first + i - 1].done  != pool->records [i].done)
          return nullptr;

      return &slots [e.first];
    };

    const int np = pools_used.load (std::memory_order_acquire);

    for ( int i = 0 ; i < np ; ++i )
      if (pools [i].pool == pool)
        return Match (pools [i]);

    AcquireSRWLockExclusive (&registry);

    slot_s* result = nullptr;
    bool    known  = false;

    for ( int i = 0 ; i < pools_used.load () ; ++i )
      if (pools [i].pool == pool) { result = Match (pools [i]); known = true; }

    const int used = slots_used.load ();

    if ((! known) && pools_used.load () < static_cast <int> (std::size (pools)) &&
        pool->count > 1 && pool->count <= max_threads && used + pool->count - 1 <= max_slots)
    {
      for ( int i = 1 ; i < pool->count ; ++i )
      {
        slots [used + i - 1].start = pool->records [i].start;
        slots [used + i - 1].done  = pool->records [i].done;
      }

      slots_used.store (used + pool->count - 1, std::memory_order_release);

      const int np2 = pools_used.load ();

      pools [np2] = { pool, used, pool->count };
      pools_used.store (np2 + 1, std::memory_order_release);

      result = &slots [used];
    }

    ReleaseSRWLockExclusive (&registry);

    return result;
  }

  // The worker loop's wait for start (exe+270dc8)
  DWORD WINAPI
  WorkerWait (HANDLE h, DWORD ms)
  {
    const uint64_t spin = spin_ticks.load (std::memory_order_relaxed);
    slot_s*        s    = (spin != 0 && handoff.load (std::memory_order_acquire)) ? FindStart (h) : nullptr;

    if (s == nullptr)
      return wait_fn (h, ms);

    s->wstate.store (1);

    // A release from before this worker spun (the fork's thread saw it not spinning) is in the
    //   semaphore now: the first poll is at once
    const uint64_t t0   = __rdtsc ();
    uint64_t       poll = t0;

    for (;;)
    {
      if (s->wstate.load (std::memory_order_acquire) == 2)
      {
        s->wstate.store (0, std::memory_order_relaxed);
        return WAIT_OBJECT_0;
      }

      const uint64_t now = __rdtsc ();

      // A release from code that did not see this worker spinning
      if (now >= poll)
      {
        if (wait_fn (h, 0) == WAIT_OBJECT_0)
        {
          int spinning = 1;

          if (! s->wstate.compare_exchange_strong (spinning, 0))
          {
            // Handed a job as well: leave the release for the next wait, as the game would
            s->wstate.store (0);
            release_fn (h, 1, nullptr);

            Bump (s->anomalies);
          }

          Bump (s->polls);

          return WAIT_OBJECT_0;
        }

        poll = __rdtsc () + poll_ticks;
      }

      if (now - t0 >= spin)
      {
        int spinning = 1;

        if (s->wstate.compare_exchange_strong (spinning, 0))
        {
          Bump (s->sleeps);
          return wait_fn (h, ms);
        }

        // Handed a job just now
        s->wstate.store (0, std::memory_order_relaxed);
        return WAIT_OBJECT_0;
      }

      _mm_pause ();
    }
  }

  // The worker loop's release of done (exe+270db9)
  BOOL WINAPI
  WorkerDone (HANDLE h, LONG count, LPLONG previous)
  {
    slot_s*        s   = FindDone (h);
    const uint32_t seq = s != nullptr ? s->fork_seq.load (std::memory_order_acquire) : 0;

    if (seq == 0)
      return release_fn (h, count, previous);

    s->done_seq.store (seq);

    // Only if the fork's thread sleeps for this fork: a later fork's sleep is not this one's
    uint32_t sleeping = seq;

    if (s->jsleep.compare_exchange_strong (sleeping, 0))
      return release_fn (h, count, previous);

    if (previous != nullptr)
      *previous = 0;

    return TRUE;
  }

  // The fork's wait for one worker's done; true if it came while spinning
  bool
  JoinWait (slot_s& s, HANDLE done, uint32_t seq, uint64_t spin)
  {
    const uint64_t t0 = __rdtsc ();

    while (s.done_seq.load (std::memory_order_acquire) != seq)
    {
      if (__rdtsc () - t0 >= spin)
      {
        s.jsleep.store (seq);

        if (s.done_seq.load () == seq)
        {
          // The worker either saw jsleep (and released: take it) or did not (no release)
          uint32_t sleeping = seq;

          if (! s.jsleep.compare_exchange_strong (sleeping, 0))
            wait_fn (done, INFINITE);
        }

        else
          wait_fn (done, INFINITE);

        s.jsleep.store (0, std::memory_order_relaxed);

        return false;
      }

      _mm_pause ();
    }

    return true;
  }

  void
  Share (uint64_t c, void* ctx)
  {
    auto* s = static_cast <share_s *> (ctx);

    s->t_start = __rdtsc ();
    s->fn (c, s->arg);
    s->t_end   = __rdtsc ();
  }

  // FAR's copy of exe+270c80: with the hand-off while it is on, timed while the probe records
  void
  ForkJoin (pool_s* pool, int n)
  {
    const uint64_t caller = reinterpret_cast <uint64_t> (_ReturnAddress ());

    if (n == 0)
      return;

    if (n > pool->count)
      n = pool->count;

    if (pool->busy != 0)
      return;

    for (;;)
    {
      if (InterlockedCompareExchange (&pool->busy, 1, 0) == 0)
        break;

      if (pool->busy != 0)
        return;
    }

    const uint64_t spin = handoff.load (std::memory_order_acquire) ? spin_ticks.load (std::memory_order_relaxed) : 0;
    slot_s*        ws   = spin != 0 ? PoolSlots (pool) : nullptr;

    const bool record = probe.state == 2;
    auto       stamp  = [record](void) -> uint64_t { return record ? __rdtsc () : 0; };

    fork_s   f      = { };
    share_s  shares [max_threads] = { };
    uint32_t seqs   [max_threads] = { };

    int handed = 0, kernel_wakes = 0, joins_fast = 0, joins_kernel = 0;

    f.t0 = stamp ();

    pool->active = n;

    const int wrap = record ? std::min (n, max_threads) : 0;

    for ( int i = 1 ; i < wrap ; ++i )
    {
      record_s& r = pool->records [i];

      shares [i].fn  = r.fn;
      shares [i].arg = r.arg;

      r.fn  = &Share;
      r.arg = &shares [i];
    }

    for ( int i = 1 ; i < pool->active ; ++i )
    {
      if (record && i < max_threads)
        f.rel [i] = __rdtsc ();

      if (ws != nullptr && i < max_threads)
      {
        slot_s& s = ws [i - 1];

        uint32_t seq = ++s.next_seq;

        if (seq == 0)
          seq = ++s.next_seq;

        seqs [i] = seq;

        s.fork_seq.store (seq, std::memory_order_relaxed);

        int spinning = 1;

        if (s.wstate.compare_exchange_strong (spinning, 2))
        {
          handed += 1;
          continue;
        }

        kernel_wakes += 1;
      }

      release_fn (pool->records [i].start, 1, nullptr);
    }

    f.t1 = stamp ();

    pool->records [0].fn (0, pool->records [0].arg);

    f.t2 = stamp ();

    for ( int i = 1 ; i < pool->active ; ++i )
    {
      if (ws != nullptr && i < max_threads)
      {
        if (JoinWait (ws [i - 1], pool->records [i].done, seqs [i], spin))
          joins_fast   += 1;
        else
          joins_kernel += 1;
      }

      else
        wait_fn (pool->records [i].done, INFINITE);

      if (record && i < max_threads)
        f.joined [i] = __rdtsc ();
    }

    f.t3 = stamp ();

    if (ws != nullptr)
    {
      const int active = pool->active;

      for ( int i = 1 ; i < std::min (active, max_threads) ; ++i )
        ws [i - 1].fork_seq.store (0, std::memory_order_relaxed);

      fork_counts.handed      .fetch_add (handed,       std::memory_order_relaxed);
      fork_counts.kernel_wakes.fetch_add (kernel_wakes, std::memory_order_relaxed);
      fork_counts.joins_fast  .fetch_add (joins_fast,   std::memory_order_relaxed);
      fork_counts.joins_kernel.fetch_add (joins_kernel, std::memory_order_relaxed);
    }

    for ( int i = 1 ; i < wrap ; ++i )
    {
      record_s& r = pool->records [i];

      r.fn  = shares [i].fn;
      r.arg = shares [i].arg;

      f.start [i] = shares [i].t_start;
      f.end   [i] = shares [i].t_end;
    }

    pool->active = 0;

    InterlockedExchange (&pool->busy, 0);

    if (record && ! probe.ring.empty ())
    {
      f.caller = caller;
      f.pool   = reinterpret_cast <uint64_t> (pool);
      f.n      = n;
      f.fn     = reinterpret_cast <uint64_t> (pool->records [0].fn);
      f.frame  = probe.frame;
      f.tid    = GetCurrentThreadId ();
      f.handed = handed;

      const uint64_t k = probe.count.fetch_add (1);

      if (k < probe.ring.size ())
        probe.ring [k] = f;
    }
  }

  //////////////////////////////////////////////////////////////////////////////
  // Patching
  //////////////////////////////////////////////////////////////////////////////
  bool
  Find (void)
  {
    if (site.searched)
      return site.fork != nullptr && site.done != nullptr;

    site.searched = true;

    patch_site_s fork   { "jobs: fork",        fork_pattern,   0 };
    patch_site_s worker { "jobs: worker loop", worker_pattern, 0 };

    if (! FindSite (fork) || ! FindSite (worker))
      return false;

    uint8_t* done = worker.addr + done_offset;
    uint8_t* wait = worker.addr + wait_offset;

    if (done [0] != 0xFF || done [1] != 0x15 || wait [0] != 0xFF || wait [1] != 0x15)
      return false;

    release_fn = *reinterpret_cast <release_pfn *> (DecodeRipTarget (done, 2, 6));
    wait_fn    = *reinterpret_cast <wait_pfn    *> (DecodeRipTarget (wait, 2, 6));

    if (release_fn == nullptr || wait_fn == nullptr)
      return false;

    site.thunks = AllocNear (reinterpret_cast <uintptr_t> (fork.addr), 4096);

    if (site.thunks == nullptr)
      return false;

    auto Thunk = [](uint8_t* at, const void* target)
    {
      emitter_s e { at };
      e.bytes ({ 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 });
      memcpy (e.p, &target, 8);
    };

    Thunk (site.thunks, reinterpret_cast <const void *> (&ForkJoin));

    const void* done_ptr = reinterpret_cast <const void *> (&WorkerDone);
    const void* wait_ptr = reinterpret_cast <const void *> (&WorkerWait);

    memcpy (site.thunks + 16, &done_ptr, 8);
    memcpy (site.thunks + 24, &wait_ptr, 8);

    FlushInstructionCache (GetCurrentProcess (), site.thunks, 64);

    memcpy (site.saved_fork, fork.addr, 5);
    memcpy (site.saved_done, done,      6);
    memcpy (site.saved_wait, wait,      6);

    site.fork = fork.addr;
    site.done = done;
    site.wait = wait;

    return true;
  }

  // Code bytes, in one aligned 8-byte store when they fit in one (a thread runs the old bytes or the
  //   new ones, never half of each)
  void
  WriteCodeAtomic (uint8_t* dst, const uint8_t* src, size_t len)
  {
    auto*      q   = reinterpret_cast <uint8_t *> (reinterpret_cast <uintptr_t> (dst) & ~uintptr_t { 7 });
    const auto off = static_cast <size_t> (dst - q);

    if (off + len > 8)
    {
      WriteCode (dst, src, len);
      return;
    }

    DWORD old = 0;

    if (VirtualProtect (q, 8, PAGE_EXECUTE_READWRITE, &old))
    {
      uint8_t bytes [8];
      memcpy (bytes, q, 8);
      memcpy (bytes + off, src, len);

      LONG64 v;
      memcpy (&v, bytes, 8);

      InterlockedExchange64 (reinterpret_cast <volatile LONG64 *> (q), v);

      VirtualProtect        (q, 8, old, &old);
      FlushInstructionCache (GetCurrentProcess (), q, 8);
    }
  }

  void
  InstallFork (void)
  {
    if (site.fork_installed)
      return;

    uint8_t    code [5] = { 0xE9, 0, 0, 0, 0 };
    const auto r32      = static_cast <int32_t> (site.thunks - (site.fork + 5));

    memcpy          (&code [1], &r32, 4);
    WriteCodeAtomic (site.fork, code, 5);

    site.fork_installed = true;
  }

  void
  UninstallFork (void)
  {
    if (! site.fork_installed)
      return;

    WriteCodeAtomic (site.fork, site.saved_fork, 5);
    site.fork_installed = false;
  }

  // call [rip+x] to FAR's pointer, in place of call [import]: the same length, the same return address
  void
  PatchCall (uint8_t* at, uint8_t* pointer)
  {
    uint8_t    code [6] = { 0xFF, 0x15, 0, 0, 0, 0 };
    const auto r32      = static_cast <int32_t> (pointer - (at + 6));

    memcpy          (&code [2], &r32, 4);
    WriteCodeAtomic (at, code, 6);
  }

  void
  InstallWorker (void)
  {
    if (site.worker_installed)
      return;

    PatchCall (site.done, site.thunks + 16);
    PatchCall (site.wait, site.thunks + 24);

    site.worker_installed = true;
  }

  void
  UninstallWorker (void)
  {
    if (! site.worker_installed)
      return;

    WriteCodeAtomic (site.wait, site.saved_wait, 6);
    WriteCodeAtomic (site.done, site.saved_done, 6);

    site.worker_installed = false;
  }

  // FAR's copy of the fork is in place while the probe records or the hand-off is anywhere on
  void
  UpdateInstall (void)
  {
    const bool want = probe.state == 2 || stage != 0;

    if (want)
      InstallFork ();
    else
      UninstallFork ();
  }

  // The time stamp counter's rate, over 20 ms of frames (nothing waits for it)
  bool
  CalibrateStep (void)
  {
    static LONGLONG q0 = 0;
    static uint64_t t0 = 0;

    if (ticks_per_us != 0.0)
      return true;

    LARGE_INTEGER q, freq;
    QueryPerformanceCounter   (&q);
    QueryPerformanceFrequency (&freq);

    const uint64_t t = __rdtsc ();

    if (q0 == 0)
    {
      q0 = q.QuadPart;
      t0 = t;

      return false;
    }

    const double us = static_cast <double> (q.QuadPart - q0) * 1e6 / static_cast <double> (freq.QuadPart);

    if (us < 20000.0)
      return false;

    ticks_per_us = static_cast <double> (t - t0) / us;
    poll_ticks   = static_cast <uint64_t> (20.0 * ticks_per_us);

    return true;
  }

  int
  CountCpuThreads (void)
  {
    DWORD_PTR process = 0,
              system  = 0;

    if (GetProcessAffinityMask (GetCurrentProcess (), &process, &system) && process != 0)
      return static_cast <int> (__popcnt64 (process));

    return static_cast <int> (GetActiveProcessorCount (ALL_PROCESSOR_GROUPS));
  }

  // The spin the hand-off should run with now (0: off)
  int
  WantedSpin (void)
  {
    const int debug = debug_spin.load ();

    if (debug >= 0)
      return debug;

    return (__FAR_KeepWorkersAwake && cpu_threads >= min_cpu_threads) ? setting_spin_us : 0;
  }

  //////////////////////////////////////////////////////////////////////////////
  // The probe's summary
  //////////////////////////////////////////////////////////////////////////////
  struct stat_s { double median, p10, p90, mean; size_t n; };

  stat_s
  Stat (std::vector <double> v)
  {
    if (v.empty ())
      return { };

    std::sort (v.begin (), v.end ());

    auto at = [&](double q) { return v [std::min (v.size () - 1, static_cast <size_t> (q * (v.size () - 1) + 0.5))]; };

    double sum = 0;
    for ( double x : v ) sum += x;

    return { at (0.5), at (0.1), at (0.9), sum / v.size (), v.size () };
  }

  void
  Analyze (void)
  {
    LARGE_INTEGER qpc, freq;
    QueryPerformanceCounter   (&qpc);
    QueryPerformanceFrequency (&freq);

    const uint64_t tsc1     = __rdtsc ();
    const double   us       = static_cast <double> (qpc.QuadPart - probe.qpc0) * 1e6 / static_cast <double> (freq.QuadPart);
    const double   ticks_us = static_cast <double> (tsc1 - probe.tsc0) / us;

    auto to_us = [&](uint64_t a, uint64_t b) { return b > a ? static_cast <double> (b - a) / ticks_us : 0.0; };

    const size_t n_forks = static_cast <size_t> (std::min <uint64_t> (probe.count.load (), probe.ring.size ()));

    std::vector <fork_s> forks (probe.ring.begin (), probe.ring.begin () + n_forks);

    // Frames fully recorded: the first and last may be partial
    uint32_t f_lo = UINT32_MAX, f_hi = 0;

    for ( const auto& f : forks ) { f_lo = std::min (f_lo, f.frame); f_hi = std::max (f_hi, f.frame); }

    std::erase_if (forks, [&](const fork_s& f) { return f.frame == f_lo || f.frame == f_hi; });

    const double frames = f_hi > f_lo + 1 ? static_cast <double> (f_hi - f_lo - 1) : 1.0;

    const uintptr_t base = reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr));

    struct group_s
    {
      uint64_t caller, fn;
      uint32_t tid;
      std::vector <double> release, own, join, total, latency, busy, first_join;
      size_t   forks = 0, threads = 0, idle_workers = 0, workers = 0, all_idle = 0, handed = 0;
    };

    std::map <std::tuple <uint64_t, uint64_t, uint32_t>, group_s> groups;

    std::map <uint32_t, double> per_tid_total, per_tid_release, per_tid_join, per_tid_own;
    std::map <uint32_t, size_t> per_tid_forks;

    std::vector <double> all_latency;

    for ( const auto& f : forks )
    {
      auto& g = groups [{ f.caller, f.fn, f.tid }];

      g.caller = f.caller; g.fn = f.fn; g.tid = f.tid;
      g.forks   += 1;
      g.threads += f.n;
      g.handed  += f.handed;

      g.release.push_back (to_us (f.t0, f.t1));
      g.own    .push_back (to_us (f.t1, f.t2));
      g.join   .push_back (to_us (f.t2, f.t3));
      g.total  .push_back (to_us (f.t0, f.t3));

      per_tid_total   [f.tid] += to_us (f.t0, f.t3);
      per_tid_release [f.tid] += to_us (f.t0, f.t1);
      per_tid_own     [f.tid] += to_us (f.t1, f.t2);
      per_tid_join    [f.tid] += to_us (f.t2, f.t3);
      per_tid_forks   [f.tid] += 1;

      bool all_idle = f.n > 1;

      for ( int i = 1 ; i < std::min (f.n, max_threads) ; ++i )
      {
        if (f.start [i] == 0)
          continue;

        const double lat  = to_us (f.rel [i], f.start [i]);
        const double busy = to_us (f.start [i], f.end [i]);

        g.latency.push_back (lat);
        g.busy   .push_back (busy);
        all_latency.push_back (lat);

        g.workers += 1;

        if (busy < 1.0)
          g.idle_workers += 1;
        else
          all_idle = false;
      }

      if (f.n > 1)
      {
        g.first_join.push_back (to_us (f.t2, f.joined [1]));

        if (all_idle)
          g.all_idle += 1;
      }
    }

    const auto c1 = TakeCounts ();
    auto       d  = [&](int i) { return c1.v [i] - probe.counts0.v [i]; };

    std::string text =
      std::format ( "Job probe: {:.0f} frames, {} forks ({:.1f} per frame), time stamp counter {:.1f} ticks/us\n"
                    "Hand-off: {} (spin {} us); wakes by flag {}, by semaphore {}; joins while spinning {}, in the kernel {}; "
                    "workers' semaphore polls {}, sleeps {}, anomalies {}\n\n",
                    frames, forks.size (), forks.size () / frames, ticks_us,
                    handoff.load () ? "on" : "off", active_us,
                    d (0), d (1), d (2), d (3), d (4), d (5), d (6) );

    text += "Per thread (us per frame): forks, total, waking workers, own share, joining\n";

    for ( const auto& [tid, total] : per_tid_total )
      text += std::format ( "  thread {:>6}: {:6.1f} forks, {:7.1f} total, {:6.1f} waking, {:6.1f} own share, {:6.1f} joining\n",
                            tid, per_tid_forks [tid] / frames, total / frames, per_tid_release [tid] / frames,
                            per_tid_own [tid] / frames, per_tid_join [tid] / frames );

    const auto lat = Stat (all_latency);

    text += std::format ( "\nWorkers' wake latency (us, wake to start of their share): median {:.1f}, p10 {:.1f}, p90 {:.1f}, mean {:.1f}\n\n",
                          lat.median, lat.p10, lat.p90, lat.mean );

    text += "Per caller (us, medians; per frame: forks and total time)\n";

    std::vector <const group_s *> order;
    for ( const auto& [k, g] : groups ) order.push_back (&g);

    std::sort (order.begin (), order.end (), [](const group_s* a, const group_s* b)
      { double sa = 0, sb = 0; for (double x : a->total) sa += x; for (double x : b->total) sb += x; return sa > sb; });

    for ( const group_s* g : order )
    {
      double sum = 0; for ( double x : g->total ) sum += x;

      const auto rel = Stat (g->release), own = Stat (g->own), join = Stat (g->join),
                 tot = Stat (g->total),   l   = Stat (g->latency), b = Stat (g->busy), fj = Stat (g->first_join);

      // Small Jobs on One Thread calls from FAR's code (small_jobs.cpp)
      const bool in_game = g->caller - base < (1u << 30);

      text += std::format ( "  caller {} job exe+{:x} thread {}: {:.2f} forks/frame, {:.1f} us/frame, {:.1f} threads, {:.0f} % woken by flag\n"
                            "      fork {:.1f} (p90 {:.1f}) = waking {:.1f} + own share {:.1f} + joining {:.1f} (p90 {:.1f}; first worker {:.1f})\n"
                            "      workers: latency {:.1f} (p90 {:.1f}), share {:.1f} (p90 {:.1f}); idle {:.0f} %, forks with every worker idle {:.0f} %\n",
                            in_game ? std::format ("exe+{:x}", g->caller - base) : std::string ("FAR"), g->fn - base, g->tid, g->forks / frames, sum / frames,
                            static_cast <double> (g->threads) / std::max <size_t> (1, g->forks),
                            100.0 * g->handed / std::max <size_t> (1, g->threads - g->forks),
                            tot.median, tot.p90, rel.median, own.median, join.median, join.p90, fj.median,
                            l.median, l.p90, b.median, b.p90,
                            100.0 * g->idle_workers / std::max <size_t> (1, g->workers),
                            100.0 * g->all_idle     / std::max <size_t> (1, g->forks) );
    }

    const std::wstring dir = std::wstring (SK_GetConfigPath ()) + LR"(logs\)";

    if (FILE* txt = _wfsopen ((dir + L"far_jobprobe.txt").c_str (), L"w", _SH_DENYWR))
    {
      fputs  (text.c_str (), txt);
      fclose (txt);
    }

    SK_LOGi0 (L"%hs", text.c_str ());
  }
}

// At start-up (2021+ code): finds the game's job functions
void
SK_FAR_InstallJobs (void)
{
  cpu_threads = CountCpuThreads ();

  if (! Find ())
  {
    SK_LOGi0 (L"The game's job functions were not found: no Keep Worker Threads Awake");
    return;
  }

  SK_LOGi0 ( L"Jobs: %d CPU threads for the game (Keep Worker Threads Awake needs %d), the setting %ws",
               cpu_threads, min_cpu_threads, __FAR_KeepWorkersAwake ? L"on" : L"off" );
}

// Keep Worker Threads Awake can be offered: the game's job functions are there and not patched
bool
SK_FAR_Jobs_Found (void)
{
  return site.fork != nullptr && site.done != nullptr;
}

// The CPU threads the game may run on, and the least Keep Worker Threads Awake runs with
int SK_FAR_Jobs_CpuThreads (void) { return cpu_threads;     }
int SK_FAR_Jobs_MinThreads (void) { return min_cpu_threads; }

// FAR.Debug jobprobe [<frames>]
std::string
SK_FAR_StartJobProbe (int frames)
{
  if (game_state.is2017 ())
    return "job probe: 2021+ code only";

  if (probe.state != 0)
    return "job probe: already running";

  if (! Find ())
    return "job probe: the game's job functions were not found (see the log)";

  if (! site.fork_installed && memcmp (site.fork, site.saved_fork, 5) != 0)
    return "job probe: something else has patched the fork function";

  probe.asked = std::clamp (frames, 10, 2000);
  probe.state = 1;

  return std::format ("job probe: the next {} frames, to logs\\far_jobprobe.txt", probe.asked);
}

// FAR.Debug jobspin [<us>|setting]: -1 the state, -2 back to the setting, else the spin in us (0: off)
std::string
SK_FAR_JobSpin (int us)
{
  if (game_state.is2017 ())
    return "job hand-off: 2021+ code only";

  if (us == -1)
  {
    const auto c     = TakeCounts ();
    const int  debug = debug_spin.load ();

    return std::format ( "job hand-off: {} ({} us, {}; stage {}); wakes by flag {}, by semaphore {}; joins while spinning {}, "
                         "in the kernel {}; workers' semaphore polls {}, sleeps {}, anomalies {}",
                         handoff.load () ? "on" : "off", active_us,
                         debug >= 0 ? "FAR.Debug jobspin's" : "the setting's", stage,
                         c.v [0], c.v [1], c.v [2], c.v [3], c.v [4], c.v [5], c.v [6] );
  }

  if (! Find ())
    return "job hand-off: the game's job functions were not found (see the log)";

  if (! site.worker_installed && (memcmp (site.done, site.saved_done, 6) != 0 || memcmp (site.wait, site.saved_wait, 6) != 0))
    return "job hand-off: something else has patched the workers' loop";

  if (us == -2)
  {
    debug_spin.store (-1);

    return std::format ( "job hand-off: as Keep Worker Threads Awake ({}, in a few frames)",
                           WantedSpin () > 0 ? "on" : "off" );
  }

  us = std::clamp (us, 0, 5000);

  debug_spin.store (us);

  return us == 0 ? "job hand-off: off until 'FAR.Debug jobspin setting' (in a few frames)"
                 : std::format ("job hand-off: spins of {} us until 'FAR.Debug jobspin setting' (in a few frames)", us);
}

// At the end of each frame, on the render thread
void
SK_FAR_Jobs_EndFrame (void)
{
  probe.frame = probe.frame + 1;

  if (! SK_FAR_Jobs_Found ())
    return;

  const int  wanted      = WantedSpin ();
  const bool spin_wanted = wanted > 0 && CalibrateStep ();

  switch (stage)
  {
    case 0:
      if (spin_wanted)
      {
        stage        = 1;
        stage_frames = 3;
      }
      break;

    case 1:
      if (! spin_wanted)
        stage = 0;

      else if (--stage_frames <= 0)
      {
        active_us = wanted;
        spin_ticks.store (static_cast <uint64_t> (wanted * ticks_per_us));

        InstallWorker ();
        handoff.store (true, std::memory_order_release);
        stage = 2;

        SK_LOGi0 (L"Keep Worker Threads Awake: on, spins of %d us", wanted);
      }
      break;

    case 2:
      if (! spin_wanted)
      {
        handoff.store (false);
        UninstallWorker ();
        stage        = 3;
        stage_frames = 3;

        SK_LOGi0 (L"Keep Worker Threads Awake: off");
      }

      // A new length takes effect at the next spin
      else if (wanted != active_us)
      {
        active_us = wanted;
        spin_ticks.store (static_cast <uint64_t> (wanted * ticks_per_us));
      }
      break;

    case 3:
      if (--stage_frames <= 0)
        stage = 0;
      break;
  }

  switch (probe.state)
  {
    case 1:
    {
      probe.ring.assign (200000, fork_s { });
      probe.count = 0;

      LARGE_INTEGER qpc;
      QueryPerformanceCounter (&qpc);

      probe.qpc0        = qpc.QuadPart;
      probe.tsc0        = __rdtsc ();
      probe.counts0     = TakeCounts ();
      probe.frames_left = probe.asked;
      probe.state       = 2;
    } break;

    case 2:
      if (--probe.frames_left <= 0)
      {
        probe.state = 3;
        probe.drain = 3;
      }
      break;

    case 3:
      if (--probe.drain <= 0)
      {
        Analyze ();

        probe.ring.clear ();
        probe.ring.shrink_to_fit ();
        probe.state = 0;
      }
      break;
  }

  UpdateInstall ();
}

// Before a reload: the game's code back
void
SK_FAR_Jobs_Shutdown (void)
{
  handoff.store (false);

  if (site.fork != nullptr)
  {
    UninstallWorker ();
    UninstallFork   ();
  }

  probe.state = 0;
  stage       = 0;
}
