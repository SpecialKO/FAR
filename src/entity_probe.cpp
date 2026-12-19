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
// NieR:Automata - entity probe, a debug tool (part of the FAR plug-in)
//
//   FAR.Debug entityprobe [<frames>]: what the update's entity passes spend their time on, in the
//     2021+ code (addresses here: Steam's 2026 build).  The update runs its entities in passes
//       (exe+48a450, exe+48a540): for each priority level a list of entities, then a job on the
//         pool's threads that pops them one at a time (lock cmpxchg) and calls one method of each:
//           exe+4a0180 [+60h], exe+4a0200 [+58h], exe+4a0280 [+50h], exe+4a0310 [+38h], and
//             exe+4a04d0 [+40h] (or [+0D0h]).
//
//   Each of those calls and the jump back to the job's loop become a jump to a stub, which calls
//     FAR's function and jumps back to the loop.  FAR's function times the method with the time
//       stamp counter and notes the entity's class (the game keeps its classes' names: the table of
//         methods points at them), its object ID (+5B8h) and the world queries it made.  The world
//           queries are the two functions that pass the game's world (exe+1250c38) to exe+1bba60
//             and exe+1bbbe0 (exe+7c2b90 and exe+7c2d80, the costliest part of the passes in a
//               sampled profile).  Their call goes to a stub that times the call and counts it in the
//                 thread's entry of a table (by thread ID), which FAR's function reads before and after
//                   a method.  Each call also notes where the entity is, for its distance from the player.
//
//   Far Enemy Updates (entity_rate.cpp) uses the same stubs: while it is on they stay in, and FAR's
//     function first asks it whether to skip the call (the probe then records the calls that run).
//
//   The update runs inside job A, which ends before Present, so the jobs' code is patched and put
//     back at the end of a frame, when no thread runs it.  The world queries' calls keep their
//       return address (only the call's target changes, in one atomic store).  The stubs are in
//         memory FAR never frees.  logs\far_entityprobe.txt.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Entities"
#endif

#include "patching.h"

#include <intrin.h>

#include <array>
#include <atomic>
#include <format>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace
{
  struct job_site_s
  {
    const char* name;
    const char* pattern;
    ptrdiff_t   offset;   // of the call [rax+x] in the pattern
    uint32_t    slot;     // the method's offset in the table
    const char* job;      // the job, for the summary

    uint8_t*    addr  = nullptr; // the call
    uint8_t*    back  = nullptr; // the loop's head: the jump after the call goes there
    size_t      len   = 0;       // the call and the jump
    uint8_t     saved [16] = { };
  };

  constexpr const char* pass_d0_40 =
    "83 BB 80 06 00 00 00 48 8B CB 48 8B 03 74 0B FF 90 D0 00 00 00 E9 ?? ?? ?? ?? FF 50 40 E9 ?? ?? ?? ??";

  job_site_s job_sites [] =
  {
    { "entities: pass [+60h]", "F6 87 C0 05 00 00 04 75 ?? 48 8B 07 48 8B CF FF 50 60 EB ??",                         15, 0x60, "exe+4a0180" },
    { "entities: pass [+58h]", "F6 87 C0 05 00 00 04 75 ?? 48 8B 07 48 8B CF FF 50 58 EB ??",                         15, 0x58, "exe+4a0200" },
    { "entities: pass [+50h]", "83 BF 80 06 00 00 00 75 ?? 48 8B 07 48 8B CF FF 50 50 EB ??",                         15, 0x50, "exe+4a0280" },
    { "entities: pass [+38h]", "83 BF 80 06 00 00 00 0F 85 ?? ?? ?? ?? 48 8B 07 48 8B CF FF 50 38 E9 ?? ?? ?? ??",   19, 0x38, "exe+4a0310" },
    { "entities: pass [+D0h]", pass_d0_40,                                                                            15, 0xD0, "exe+4a04d0" },
    { "entities: pass [+40h]", pass_d0_40,                                                                            26, 0x40, "exe+4a04d0" },
  };

  constexpr size_t job_count = std::size (job_sites);

  uint8_t* job_stubs [job_count] = { };

  struct query_site_s
  {
    const char* name;
    const char* pattern;
    ptrdiff_t   offset;   // of the call (E8 rel32)

    uint8_t*    addr   = nullptr;
    uint8_t*    target = nullptr; // the game's function it calls
    int32_t     saved  = 0;       // its rel32
    uint8_t*    stub   = nullptr; // jmp [FAR's function]
  };

  query_site_s query_sites [] =
  {
    { "entities: world query 1", "48 83 EC 38 4C 89 4C 24 20 4D 8B C8 4C 8B C2 48 8B D1 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 83 C4 38 C3", 25 },
    { "entities: world query 2", "48 83 EC 38 4C 8B C2 4C 89 4C 24 20 48 8B D1 0F 28 DA 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 83 C4 38 C3", 25 },
  };

  struct
  {
    bool     searched  = false;
    bool     found     = false;
    bool     queries   = false; // the world queries can be timed (sites and TLS slots)
    bool     jobs_in   = false; // the entity calls go to the stubs (while the probe records, or the rate is on)
    bool     queries_in = false; // the world queries go to FAR's functions (while the probe records)
    uint8_t* stubs     = nullptr;
  } site;

  // Far enemies' rate (entity_rate.cpp) wants the entity calls: its skips come first
  bool rate_on = false;

  // Each thread's world queries (count, time stamp counter ticks), by thread ID: entry
  //   (ID / 4) & 0xFFFF (Windows' thread IDs are multiples of 4).  Never freed
  uint64_t* q_table = nullptr;

  uint64_t*
  QueryEntry (uint32_t tid)
  {
    return q_table + 2 * ((tid >> 2) & 0xFFFF);
  }

  struct rec_s
  {
    const void* vt;
    const void* obj;
    uint32_t    ticks;
    uint32_t    qticks;
    uint32_t    queries;
    uint32_t    objid;
    uint32_t    frame;
    uint32_t    tid;
    float       pos [3];
    uint16_t    site;
    uint8_t     tgroup;   // its timer's time group (exe+14ba20: 0-3 follow the manager's group steps)
    uint8_t     hflags;   // [[+610h]+2Ch]: the pass [+40h] skips the entity while bits 0-1 are set
    const void* timer;    // its timer ([[+610h]]; the time step its methods read is the timer's +1Ch)
    float       tstep;    // the timer's step this frame (60 FPS frames)
    float       tscale;   // the timer's own scales (+10h x +14h)
    uint16_t    tref;     // the timer's references
    uint16_t    pad [3];
  };

  static_assert (sizeof (rec_s) == 80);

  constexpr uint32_t rec_cap = 1000000;

  rec_s*                 recs     = nullptr;
  std::atomic <uint32_t> rec_n    { 0 };
  std::atomic <bool>     recording { false };
  volatile uint32_t      frame_no = 0;

  struct
  {
    int      state       = 0; // 1: asked, 2: recording, 3: draining
    int      asked       = 0;
    int      frames_left = 0;
    int      drain       = 0;
    uint32_t frame0      = 0;
    LONGLONG qpc0        = 0;
    uint64_t tsc0        = 0;
    LONGLONG qpc1        = 0;
    uint64_t tsc1        = 0;
  } probe;

  // Each world query while the probe records: who made it, what it asked, what it got
  struct qrec_s
  {
    const void* obj;      // the entity whose method made it (nullptr: outside the passes)
    const void* vt;       // its class
    const void* caller;   // the code that called the query's wrapper
    const void* out;      // where its result goes
    uint64_t    in_hash;  // the points, the radius, the filter
    uint64_t    out_hash; // the result and the return value
    float       in [8];   // ray: start, end (x, y, z); sphere: center (x, y, z), radius
    uint32_t    frame;
    uint32_t    ticks;
    uint16_t    seq;      // its number among the queries of this method call
    uint8_t     kind;     // 0: ray, 1: sphere
    uint8_t     pass;     // the entity pass (0xFF: outside the passes)
    uint32_t    pad;
  };

  static_assert (sizeof (qrec_s) == 96);

  constexpr uint32_t qrec_cap = 400000;

  qrec_s*                qrecs = nullptr;
  std::atomic <uint32_t> qrec_n { 0 };

  // The entity method this thread is in (TimedMethod sets it)
  thread_local const void* cur_obj  = nullptr;
  thread_local const void* cur_vt   = nullptr;
  thread_local uint16_t    cur_seq  = 0;
  thread_local uint8_t     cur_pass = 0xFF;

  // The size of the result both queries write in full before they search (exe+1bba60, exe+1bbbe0),
  //   and of the filter they test each shape against (ID to skip, two masks)
  constexpr size_t query_out_size    = 0x44;
  constexpr size_t query_filter_size = 12;

  uint64_t
  Fnv (uint64_t h, const void* p, size_t n)
  {
    const auto* b = static_cast <const uint8_t *> (p);

    for (size_t i = 0; i < n; ++i)
      h = (h ^ b [i]) * 0x100000001B3ull;

    return h;
  }

  void
  NoteQuery ( uint8_t kind, const void* caller, const uint8_t* out, const float* a, const float* b,
              float radius, const uint8_t* filter, uint64_t ret, uint64_t ticks )
  {
    const uint32_t tid = __readgsdword (0x48);
    uint64_t*      qe  = QueryEntry (tid);

    qe [0] += 1;
    qe [1] += ticks;

    if (! recording.load (std::memory_order_relaxed) || qrecs == nullptr)
      return;

    const uint32_t i = qrec_n.fetch_add (1, std::memory_order_relaxed);

    if (i >= qrec_cap)
      return;

    qrec_s& q = qrecs [i];
    q.obj     = cur_obj;
    q.vt      = cur_vt;
    q.caller  = caller;
    q.out     = out;
    q.frame   = frame_no;
    q.ticks   = static_cast <uint32_t> (std::min <uint64_t> (ticks, UINT32_MAX));
    q.seq     = cur_seq++;
    q.kind    = kind;
    q.pass    = cur_pass;

    memcpy (q.in, a, 12);

    if (kind == 0) memcpy (&q.in [3], b, 12);
    else           q.in [3] = radius;

    uint64_t h = 0xCBF29CE484222325ull;
    h = Fnv (h, &kind,  1);
    h = Fnv (h, a,      12);
    h = Fnv (h, kind == 0 ? static_cast <const void *> (b) : &radius, kind == 0 ? 12 : 4);
    h = Fnv (h, filter, query_filter_size);
    q.in_hash = h;

    uint64_t o = 0xCBF29CE484222325ull;
    o = Fnv (o, out,  query_out_size);
    o = Fnv (o, &ret, 4);
    q.out_hash = o;
  }

  // The wrappers' call goes here (through a jmp): the same arguments as the game's functions, the
  //   world first.  The wrapper's caller is above the wrapper's frame (sub rsp, 38h)
  using ray_pfn    = uint64_t (*) (void* world, uint8_t* out, const float* start,  const float* end, const uint8_t* filter);
  using sphere_pfn = uint64_t (*) (void* world, uint8_t* out, const float* center, float radius,     const uint8_t* filter);

  const void*
  WrapperCaller (void* ret_slot)
  {
    return *reinterpret_cast <void* const *> (static_cast <uint8_t *> (ret_slot) + 0x40);
  }

  uint64_t
  RayQuery (void* world, uint8_t* out, const float* start, const float* end, const uint8_t* filter)
  {
    const void*    caller = WrapperCaller (_AddressOfReturnAddress ());
    const uint64_t t0     = __rdtsc ();
    const uint64_t r      = reinterpret_cast <ray_pfn> (query_sites [0].target) (world, out, start, end, filter);
    const uint64_t t1     = __rdtsc ();

    NoteQuery (0, caller, out, start, end, 0.0f, filter, r, t1 - t0);

    return r;
  }

  uint64_t
  SphereQuery (void* world, uint8_t* out, const float* center, float radius, const uint8_t* filter)
  {
    const void*    caller = WrapperCaller (_AddressOfReturnAddress ());
    const uint64_t t0     = __rdtsc ();
    const uint64_t r      = reinterpret_cast <sphere_pfn> (query_sites [1].target) (world, out, center, radius, filter);
    const uint64_t t1     = __rdtsc ();

    NoteQuery (1, caller, out, center, nullptr, radius, filter, r, t1 - t0);

    return r;
  }

  // FAR's function for each entity call: the stub passes the entity, the method's offset and the site
  void
  TimedMethod (uint8_t* obj, uint32_t slot, uint32_t which)
  {
    using method_pfn = void (*) (void*);

    const uint8_t*   vt = *reinterpret_cast <uint8_t* const *>  (obj);
    const method_pfn fn = *reinterpret_cast <const method_pfn *> (vt + slot);

    float extra = 0.0f; // time a far enemy has not run yet, which FAR's frame-rate fixes make up for

    if (rate_on && SK_FAR_EntityRate_Skip (obj, slot, extra))
      return;

    struct extra_s
    {
      bool on;

       extra_s (float frames) : on (frames > 0.0f) { if (on) SK_FAR_FPSFixes_SetExtraStep (frames); }
      ~extra_s (void)                              { if (on) SK_FAR_FPSFixes_SetExtraStep (0.0f);   }
    } made_up (extra);

    if (! recording.load (std::memory_order_relaxed))
    {
      fn (obj);
      return;
    }

    cur_obj  = obj;
    cur_vt   = vt;
    cur_seq  = 0;
    cur_pass = static_cast <uint8_t> (which);

    struct leave_s { ~leave_s () { cur_obj = nullptr; cur_vt = nullptr; cur_pass = 0xFF; } } leave;

    const uint32_t tid = __readgsdword (0x48); // the TEB's thread ID
    uint64_t       none [2] = { };
    uint64_t*      qe  = site.queries ? QueryEntry (tid) : none;
    const uint64_t q0  = qe [0];
    const uint64_t qt0 = qe [1];
    const uint64_t t0  = __rdtsc ();

    fn (obj);

    const uint64_t t1  = __rdtsc ();
    const uint64_t q1  = qe [0];
    const uint64_t qt1 = qe [1];

    const uint32_t i = rec_n.fetch_add (1, std::memory_order_relaxed);

    if (i >= rec_cap)
      return;

    rec_s& r  = recs [i];
    r.vt      = vt;
    r.obj     = obj;
    r.ticks   = static_cast <uint32_t> (std::min <uint64_t> (t1 - t0,  UINT32_MAX));
    r.qticks  = static_cast <uint32_t> (std::min <uint64_t> (qt1 - qt0, UINT32_MAX));
    r.queries = static_cast <uint32_t> (q1 - q0);
    r.objid   = *reinterpret_cast <const uint32_t *> (obj + 0x5B8);
    r.frame   = frame_no;
    r.tid     = tid;
    r.site    = static_cast <uint16_t> (which);
    r.timer   = nullptr;
    r.tgroup  = 0xFF;
    r.hflags  = 0;
    r.tstep   = 0.0f;
    r.tscale  = 0.0f;
    r.tref    = 0;

    memcpy (r.pos, obj + 0x50, sizeof (r.pos));

    // The entity's timer: [+610h] holds it (exe+48f9c0 reads the step through it)
    if (const uint8_t* holder = *reinterpret_cast <uint8_t * const *> (obj + 0x610); holder != nullptr)
    {
      r.hflags = holder [0x2C];

      if (const uint8_t* t = *reinterpret_cast <uint8_t * const *> (holder); t != nullptr)
      {
        r.timer  = t;
        r.tgroup = static_cast <uint8_t>  (*reinterpret_cast <const int32_t *> (t + 0x08));
        r.tref   = static_cast <uint16_t> (*reinterpret_cast <const int32_t *> (t + 0x0C));
        r.tscale = *reinterpret_cast <const float *> (t + 0x10) * *reinterpret_cast <const float *> (t + 0x14);
        r.tstep  = *reinterpret_cast <const float *> (t + 0x1C);
      }
    }
  }

  //////////////////////////////////////////////////////////////////////////////
  // Patching
  //////////////////////////////////////////////////////////////////////////////
  bool
  InImage (const void* p, size_t n)
  {
    static uintptr_t base = 0, end = 0;

    if (base == 0)
    {
      base = reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr));

      const auto* dos = reinterpret_cast <const IMAGE_DOS_HEADER   *> (base);
      const auto* nt  = reinterpret_cast <const IMAGE_NT_HEADERS64 *> (base + dos->e_lfanew);

      end = base + nt->OptionalHeader.SizeOfImage;
    }

    const auto a = reinterpret_cast <uintptr_t> (p);

    return a >= base && a + n <= end;
  }

  // A job's call [rax+x] and the jump back to its loop
  bool
  DecodeJob (job_site_s& j)
  {
    uint8_t* p    = j.addr;
    size_t   clen = 0;
    uint32_t slot = 0;

    if      (p [0] == 0xFF && p [1] == 0x50) { clen = 3; slot = p [2]; }
    else if (p [0] == 0xFF && p [1] == 0x90) { clen = 6; memcpy (&slot, p + 2, 4); }
    else
      return false;

    if (slot != j.slot)
      return false;

    uint8_t* jmp = p + clen;

    if (jmp [0] == 0xEB)
    {
      j.back = jmp + 2 + static_cast <int8_t> (jmp [1]);
      j.len  = clen + 2;
    }

    else if (jmp [0] == 0xE9)
    {
      int32_t rel = 0;
      memcpy (&rel, jmp + 1, 4);

      j.back = jmp + 5 + rel;
      j.len  = clen + 5;
    }

    else
      return false;

    // The loop's head is before the call, in the same job
    if (j.back >= j.addr || j.addr - j.back > 0x400 || j.len < 5 || j.len > sizeof (j.saved))
      return false;

    memcpy (j.saved, j.addr, j.len);

    return true;
  }

  bool
  Find (void)
  {
    if (site.searched)
      return site.found;

    site.searched = true;

    for (auto& j : job_sites)
    {
      patch_site_s s { j.name, j.pattern, j.offset };

      if (! FindSite (s))
        return false;

      j.addr = s.addr;

      if (! DecodeJob (j))
      {
        SK_LOGi0 (L"Entity probe: %hs is not a call and a jump back to the loop", j.name);
        return false;
      }
    }

    site.stubs = AllocNear (reinterpret_cast <uintptr_t> (job_sites [0].addr), 4096);

    if (site.stubs == nullptr)
      return false;

    // The entity calls: mov edx, slot | mov r8d, site | call [rip+FAR's function] | jmp the loop
    uint8_t* fn_ptr = site.stubs + 4096 - 8;
    void*    fn     = reinterpret_cast <void *> (&TimedMethod);

    memcpy (fn_ptr, &fn, 8);

    emitter_s e { site.stubs };

    for (size_t i = 0; i < job_count; ++i)
    {
      auto& j = job_sites [i];

      job_stubs [i] = e.p;

      e.bytes ({ 0xBA });               e.i32 (j.slot);                    // mov edx, slot
      e.bytes ({ 0x41, 0xB8 });         e.i32 (static_cast <int64_t> (i)); // mov r8d, site
      e.bytes ({ 0xFF, 0x15 });         e.rip (fn_ptr);                    // call [FAR's function]
      e.jmp   (j.back);                                                     // jmp the loop's head

      while ((reinterpret_cast <uintptr_t> (e.p) & 15) != 0)
        e.bytes ({ 0xCC });
    }

    // The world queries: FAR's functions time each one, count it in the thread's entry of the table,
    //   and note what it asked and got
    q_table = static_cast <uint64_t *> (
      VirtualAlloc (nullptr, 65536 * 16, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) );

    bool queries = q_table != nullptr;

    for (auto& q : query_sites)
    {
      if (! queries)
        break;

      patch_site_s s { q.name, q.pattern, q.offset };

      if (! FindSite (s) || s.addr [0] != 0xE8)
      {
        queries = false;
        break;
      }

      q.addr = s.addr;
      memcpy (&q.saved, q.addr + 1, 4);
      q.target = q.addr + 5 + q.saved;

      if (! InImage (q.target, 1))
      {
        queries = false;
        break;
      }

      // jmp [FAR's function] (the wrapper's call keeps its return address, FAR's function returns there)
      const void* fn = (&q == &query_sites [0]) ? reinterpret_cast <const void *> (&RayQuery)
                                                 : reinterpret_cast <const void *> (&SphereQuery);
      q.stub = e.p;

      e.bytes ({ 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 });
      memcpy (e.p, &fn, 8);
      e.p += 8;

      while ((reinterpret_cast <uintptr_t> (e.p) & 15) != 0)
        e.bytes ({ 0xCC });
    }

    SK_ReleaseAssert (e.p < site.stubs + 4096 - 8);

    FlushInstructionCache (GetCurrentProcess (), site.stubs, 4096);

    site.queries = queries;
    site.found   = true;

    SK_LOGi0 (L"Entity probe: %zu entity calls found, world queries %ws", job_count, queries ? L"timed" : L"not timed");

    return true;
  }

  bool
  SitesIntact (void)
  {
    if (! site.jobs_in)
    {
      for (const auto& j : job_sites)
        if (memcmp (j.addr, j.saved, j.len) != 0)
          return false;
    }

    if (site.queries && ! site.queries_in)
    {
      for (const auto& q : query_sites)
      {
        int32_t rel = 0;
        memcpy (&rel, q.addr + 1, 4);

        if (q.addr [0] != 0xE8 || rel != q.saved)
          return false;
      }
    }

    return true;
  }

  // At the end of a frame (no thread runs the jobs then)
  void
  InstallJobs (bool on)
  {
    if (on == site.jobs_in || ! site.found)
      return;

    if (on)
    {
      // Only over the game's own bytes
      for (const auto& j : job_sites)
        if (memcmp (j.addr, j.saved, j.len) != 0)
          return;

      for (size_t i = 0; i < job_count; ++i)
        WriteJump (job_sites [i].addr, job_stubs [i], job_sites [i].len);
    }

    else
    {
      for (auto& j : job_sites)
        WriteCode (j.addr, j.saved, j.len);
    }

    site.jobs_in = on;
  }

  void
  InstallQueries (bool on)
  {
    if (on == site.queries_in || ! site.queries)
      return;

    for (auto& q : query_sites)
    {
      const auto rel = on ? static_cast <int32_t> (q.stub - (q.addr + 5)) : q.saved;

      if (! StoreDisp (q.addr + 1, rel))
        WriteCode (q.addr + 1, &rel, 4);
    }

    site.queries_in = on;
  }

  //////////////////////////////////////////////////////////////////////////////
  // The summary
  //////////////////////////////////////////////////////////////////////////////

  // The class's name, from the game's type information: the method table's entry -1 is the class's
  //   locator, whose type descriptor holds a name like ".?AVEm1000@@" (nested: ".?AVB@A@@" = A::B)
  std::string
  ClassName (const void* vt)
  {
    const auto* v = static_cast <const uint8_t *> (vt);

    if (! InImage (v - 8, 8))
      return "?";

    const auto* col = *reinterpret_cast <const uint8_t * const *> (v - 8);

    if (! InImage (col, 24) || *reinterpret_cast <const uint32_t *> (col) != 1)
      return "?";

    const auto  base = reinterpret_cast <const uint8_t *> (GetModuleHandleW (nullptr));
    const auto* td   = base + *reinterpret_cast <const uint32_t *> (col + 12);

    if (! InImage (td + 16, 4))
      return "?";

    const char* name = reinterpret_cast <const char *> (td + 16);

    if (strncmp (name, ".?AV", 4) != 0 && strncmp (name, ".?AU", 4) != 0)
      return "?";

    std::string raw;

    for (const char* p = name + 4; InImage (p, 1) && *p != '\0' && raw.size () < 120; ++p)
      raw += *p;

    while (raw.ends_with ("@"))
      raw.pop_back ();

    std::vector <std::string> parts;
    size_t                    at = 0;

    for (size_t k; (k = raw.find ('@', at)) != std::string::npos; at = k + 1)
      parts.push_back (raw.substr (at, k - at));

    parts.push_back (raw.substr (at));

    std::string out;

    for (auto it = parts.rbegin (); it != parts.rend (); ++it)
      out += (out.empty () ? "" : "::") + *it;

    return out;
  }

  double
  Percentile (std::vector <double>& v, double q)
  {
    if (v.empty ())
      return 0.0;

    std::sort (v.begin (), v.end ());

    return v [std::min (v.size () - 1, static_cast <size_t> (q * (v.size () - 1) + 0.5))];
  }

  void
  Analyze (void)
  {
    const auto base = reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr));

    LARGE_INTEGER freq;
    QueryPerformanceFrequency (&freq);

    const double us_total = static_cast <double> (probe.qpc1 - probe.qpc0) * 1e6 / static_cast <double> (freq.QuadPart);
    const double tpu      = us_total > 0.0 ? static_cast <double> (probe.tsc1 - probe.tsc0) / us_total : 1.0;
    const double frames   = std::max (1, probe.asked);
    const uint32_t n      = std::min (rec_n.load (), rec_cap);

    auto us = [&](uint64_t ticks) { return static_cast <double> (ticks) / tpu; };

    std::string text =
      std::format ( "Entity probe: {} frames, {} entity calls ({:.1f} per frame{}), time stamp counter {:.1f} ticks/us; world queries {}\n"
                    "  (the probe adds about 0.1 us to each call; times are each method's own, on whichever thread ran it)\n\n",
                    probe.asked, n, n / frames, rec_n.load () > rec_cap ? ", the rest not kept" : "", tpu,
                    site.queries ? "timed" : "not timed" );

    // Per pass
    struct pass_s { uint64_t calls = 0, ticks = 0, queries = 0, qticks = 0; std::vector <double> frame_max; };
    std::vector <pass_s> passes (job_count);

    // Each frame's longest call in each pass (one call longer than the rest keeps the pass waiting)
    std::unordered_map <uint64_t, uint32_t> longest;

    // Per class
    struct cls_s
    {
      const void* vt = nullptr;
      uint64_t calls = 0, ticks = 0, queries = 0, qticks = 0, max = 0;
      uint64_t site_calls [job_count] = { };
      std::unordered_set <const void*> objs;
      std::map <uint32_t, uint32_t>    ids;
    };

    std::unordered_map <const void*, cls_s> classes;

    // Per thread
    std::map <uint32_t, uint64_t> threads;

    // The player's position in each frame (its own calls), for each object's distance from it
    const void* player = SK_FAR_Game_Player ();

    // Outside its input update FAR has no player: the object of class Pl0000 (2B, 9S or A2)
    if (player == nullptr)
    {
      std::unordered_map <const void*, bool> is_player;

      for (uint32_t i = 0; i < n && player == nullptr; ++i)
      {
        auto [it, added] = is_player.try_emplace (recs [i].vt, false);

        if (added)
          it->second = ClassName (recs [i].vt) == "Pl0000";

        if (it->second)
          player = recs [i].obj;
      }
    }

    std::unordered_map <uint32_t, std::array <float, 3>> player_at;

    for (uint32_t i = 0; i < n; ++i)
      if (recs [i].obj == player)
        player_at [recs [i].frame] = { recs [i].pos [0], recs [i].pos [1], recs [i].pos [2] };

    // Each object's distances (m)
    std::unordered_map <const void*, std::vector <double>> obj_dist;

    for (uint32_t i = 0; i < n; ++i)
    {
      const rec_s& r = recs [i];

      if (r.site >= job_count)
        continue;

      auto& p = passes [r.site];
      p.calls   += 1;
      p.ticks   += r.ticks;
      p.queries += r.queries;
      p.qticks  += r.qticks;

      uint32_t& l = longest [(static_cast <uint64_t> (r.frame) << 8) | r.site];
      l = std::max (l, r.ticks);

      auto& c = classes [r.vt];
      c.vt       = r.vt;
      c.calls   += 1;
      c.ticks   += r.ticks;
      c.queries += r.queries;
      c.qticks  += r.qticks;
      c.max      = std::max <uint64_t> (c.max, r.ticks);
      c.site_calls [r.site] += 1;
      c.objs.insert (r.obj);
      c.ids [r.objid] += 1;

      if (auto pa = player_at.find (r.frame); pa != player_at.end () && r.site == 2)
      {
        const double dx = r.pos [0] - pa->second [0],
                     dy = r.pos [1] - pa->second [1],
                     dz = r.pos [2] - pa->second [2];

        obj_dist [r.obj].push_back (sqrt (dx * dx + dy * dy + dz * dz));
      }

      threads [r.tid] += r.ticks;
    }

    for (const auto& [key, ticks] : longest)
      passes [key & 0xFF].frame_max.push_back (us (ticks));

    uint64_t all_ticks = 0, all_q = 0, all_qt = 0;

    text += "Per pass (per frame: calls, the methods' time, world queries and their time; each frame's longest call: median, p90)\n";

    for (size_t i = 0; i < job_count; ++i)
    {
      auto& p = passes [i];

      all_ticks += p.ticks;
      all_q     += p.queries;
      all_qt    += p.qticks;

      auto fm = p.frame_max;

      text += std::format ( "  {} [{:+X}h] (call at exe+{:x}): {:7.1f} calls, {:8.1f} us, {:7.1f} queries, {:7.1f} us; longest {:.1f}, {:.1f} us\n",
                              job_sites [i].job, job_sites [i].slot, reinterpret_cast <uintptr_t> (job_sites [i].addr) - base,
                              p.calls / frames, us (p.ticks) / frames, p.queries / frames, us (p.qticks) / frames,
                              Percentile (fm, 0.5), Percentile (fm, 0.9) );
    }

    text += std::format ( "  all: {:.1f} us of methods a frame, {:.1f} world queries taking {:.1f} us ({:.0f} %)\n\n",
                            us (all_ticks) / frames, all_q / frames, us (all_qt) / frames,
                            all_ticks != 0 ? 100.0 * all_qt / all_ticks : 0.0 );

    // Classes by time
    std::vector <cls_s*> order;

    for (auto& [vt, c] : classes)
      order.push_back (&c);

    std::sort (order.begin (), order.end (), [](const cls_s* a, const cls_s* b) { return a->ticks > b->ticks; });

    text += std::format ( "Classes by time ({} classes; per frame: calls, the methods' time, its share, per call, the longest call, world queries, their time; "
                          "objects seen and their distance from the player, nearest / median / farthest; passes){}\n",
                            order.size (), player_at.empty () ? " (no player seen: no distances)" : "" );

    for (size_t k = 0; k < order.size () && k < 60; ++k)
    {
      const cls_s& c = *order [k];

      std::string where;

      for (size_t i = 0; i < job_count; ++i)
        if (c.site_calls [i] != 0)
          where += std::format ("{}[{:+X}h] {:.1f}", where.empty () ? "" : ", ", job_sites [i].slot, c.site_calls [i] / frames);

      std::string ids;
      size_t      shown = 0;

      for (const auto& [id, cnt] : c.ids)
      {
        if (shown++ == 6) { ids += std::format (" +{}", c.ids.size () - 6); break; }
        ids += std::format ("{}{:x}", ids.empty () ? "" : " ", id);
      }

      // The objects' distances from the player (each object's median): nearest, median, farthest
      std::vector <double> dists;

      for (const void* o : c.objs)
        if (auto od = obj_dist.find (o); od != obj_dist.end () && ! od->second.empty ())
          dists.push_back (Percentile (od->second, 0.5));

      std::string dist = "distance ?";

      if (! dists.empty ())
      {
        std::sort (dists.begin (), dists.end ());
        dist = std::format ("{:.0f} / {:.0f} / {:.0f} m", dists.front (), dists [dists.size () / 2], dists.back ());
      }

      text += std::format ( "  {:<28} {:7.1f} calls {:8.1f} us {:5.1f} % {:6.2f} us/call, max {:7.1f} us; {:7.1f} queries {:7.1f} us; {} objects at {} (IDs {}); {}  [vt exe+{:x}]\n",
                              ClassName (c.vt), c.calls / frames, us (c.ticks) / frames,
                              all_ticks != 0 ? 100.0 * c.ticks / all_ticks : 0.0,
                              us (c.ticks) / std::max <uint64_t> (1, c.calls), us (c.max),
                              c.queries / frames, us (c.qticks) / frames, c.objs.size (), dist, ids, where,
                              reinterpret_cast <uintptr_t> (c.vt) - base );
    }

    // The entities' timers: which entities share one (a timer's step is what all of them read)
    {
      struct tobj_s { const void* vt = nullptr; const void* timer = nullptr; uint8_t group = 0xFF, hflags = 0; uint16_t ref = 0; float scale = 0.0f; bool any = false; };

      std::unordered_map <const void*, tobj_s> tobjs;

      for (uint32_t i = 0; i < n; ++i)
      {
        const rec_s& r = recs [i];
        auto&        t = tobjs [r.obj];

        t.vt      = r.vt;
        t.hflags |= r.hflags;

        if (r.timer != nullptr)
        {
          t.timer = r.timer;
          t.group = r.tgroup;
          t.ref   = std::max (t.ref, r.tref);
          t.scale = r.tscale;
          t.any   = true;
        }
      }

      std::unordered_map <const void*, std::vector <const void*>> by_timer;
      size_t without = 0;

      for (const auto& [o, t] : tobjs)
      {
        if (t.timer != nullptr) by_timer [t.timer].push_back (o);
        else                    ++without;
      }

      size_t shared_objs = 0, shared_timers = 0, largest = 0;

      for (const auto& [tm, objs] : by_timer)
      {
        largest = std::max (largest, objs.size ());

        if (objs.size () > 1) { ++shared_timers; shared_objs += objs.size (); }
      }

      text += std::format ( "\nTimers ([[+610h]], step at +1Ch): {} objects, {} with a timer, {} without; {} timers, {} shared by {} objects (the most on one: {})\n",
                              tobjs.size (), tobjs.size () - without, without, by_timer.size (), shared_timers, shared_objs, largest );

      // Each group's step per frame (the step / the timer's own scales, median over the records)
      std::map <int, std::vector <double>> group_step;

      for (uint32_t i = 0; i < n; ++i)
        if (recs [i].timer != nullptr && recs [i].tscale > 0.0f)
          group_step [recs [i].tgroup].push_back (recs [i].tstep / recs [i].tscale);

      for (auto& [g, v] : group_step)
        text += std::format ("  group {}: {} records, step / own scale median {:.4f}, p10 {:.4f}, p90 {:.4f}\n",
                               g, v.size (), Percentile (v, 0.5), Percentile (v, 0.1), Percentile (v, 0.9));

      // Per class (the first 40 by time): objects, distinct timers, objects on a shared timer, groups, scales, flags
      text += "  per class: objects, timers, objects sharing one, groups, own scale min / max, references max, [+610h]+2Ch flags seen\n";

      for (size_t k = 0; k < order.size () && k < 40; ++k)
      {
        const cls_s& c = *order [k];

        std::unordered_set <const void*> timers;
        std::set <int>                   groups;
        size_t                           sharing = 0;
        float                            smin = FLT_MAX, smax = 0.0f;
        uint16_t                         refs = 0;
        uint8_t                          flags = 0;

        for (const void* o : c.objs)
        {
          const auto& t = tobjs [o];

          flags |= t.hflags;

          if (t.timer == nullptr)
            continue;

          timers.insert (t.timer);
          groups.insert (t.group);
          smin = std::min (smin, t.scale);
          smax = std::max (smax, t.scale);
          refs = std::max (refs, t.ref);

          if (by_timer [t.timer].size () > 1)
            ++sharing;
        }

        std::string gs;

        for (int g : groups)
          gs += std::format ("{}{}", gs.empty () ? "" : ",", g);

        text += std::format ( "    {:<28} {:4} objects, {:4} timers, {:4} sharing, groups {:<5} scale {:.3f} / {:.3f}, refs {:3}, flags {:02x}\n",
                                ClassName (c.vt), c.objs.size (), timers.size (), sharing, gs.empty () ? "-" : gs,
                                timers.empty () ? 0.0f : smin, smax, refs, flags );
      }

      // The shared timers with the most objects, and the classes on each
      std::vector <std::pair <const void*, size_t>> shared;

      for (const auto& [tm, objs] : by_timer)
        if (objs.size () > 1)
          shared.push_back ({ tm, objs.size () });

      std::sort (shared.begin (), shared.end (), [](const auto& a, const auto& b) { return a.second > b.second; });

      text += "  shared timers (objects; the classes on it)\n";

      for (size_t k = 0; k < shared.size () && k < 20; ++k)
      {
        std::map <std::string, int> names;

        for (const void* o : by_timer [shared [k].first])
          names [ClassName (tobjs [o].vt)] += 1;

        std::string list;

        for (const auto& [nm, cnt] : names)
          list += std::format ("{}{} x{}", list.empty () ? "" : ", ", nm, cnt);

        const auto& t0 = tobjs [by_timer [shared [k].first].front ()];

        text += std::format ("    {} (group {}, refs {}): {} objects: {}\n", shared [k].first, t0.group, t0.ref, shared [k].second, list);
      }
    }

    // The longest single calls
    std::vector <uint32_t> top;

    for (uint32_t i = 0; i < n; ++i)
    {
      top.push_back (i);

      if (top.size () > 400)
      {
        std::nth_element (top.begin (), top.begin () + 30, top.end (), [&](uint32_t a, uint32_t b) { return recs [a].ticks > recs [b].ticks; });
        top.resize (30);
      }
    }

    std::sort (top.begin (), top.end (), [&](uint32_t a, uint32_t b) { return recs [a].ticks > recs [b].ticks; });

    if (top.size () > 30)
      top.resize (30);

    text += "\nThe longest calls (frame, pass, class, object ID, us, world queries and their us, thread)\n";

    for (uint32_t i : top)
    {
      const rec_s& r = recs [i];

      text += std::format ( "  {:5} [{:+X}h] {:<28} {:6x} {:8.1f} us {:5} queries {:7.1f} us  thread {}\n",
                              r.frame - probe.frame0, job_sites [r.site].slot, ClassName (r.vt), r.objid,
                              us (r.ticks), r.queries, us (r.qticks), r.tid );
    }

    text += "\nPer thread (the methods' time per frame)\n";

    for (const auto& [tid, ticks] : threads)
      text += std::format ("  thread {:6}: {:8.1f} us\n", tid, us (ticks) / frames);

    // World queries asked again: the same query (the same entity, pass, and number among the
    //   method's queries, from the same code; outside the passes, the same code and result address)
    //   in the next frame.  Same inputs: the points, the radius and the filter, bit for bit
    const uint32_t qn = std::min (qrec_n.load (), qrec_cap);

    struct key_s
    {
      const void* who;
      const void* caller;
      uint32_t    seq_pass;

      bool operator== (const key_s&) const = default;
    };

    struct key_hash
    {
      size_t operator() (const key_s& k) const
      {
        return std::hash <const void*> { } (k.who) ^
              (std::hash <const void*> { } (k.caller) * 31) ^
              (static_cast <size_t> (k.seq_pass) * 0x9E3779B97F4A7C15ull);
      }
    };

    std::unordered_map <key_s, std::vector <uint32_t>, key_hash> by_key;

    for (uint32_t i = 0; i < qn; ++i)
    {
      const qrec_s& q = qrecs [i];

      const key_s k { q.obj != nullptr ? q.obj : q.out, q.caller,
                      q.obj != nullptr ? (static_cast <uint32_t> (q.seq) << 8) | q.pass : 0xFFFFFFFFu };

      by_key [k].push_back (i);
    }

    struct rep_s
    {
      uint64_t n = 0, ticks = 0, pairs = 0, pair_ticks = 0;
      uint64_t same_in = 0, same_in_ticks = 0, same_both = 0, same_both_ticks = 0, diff_out = 0;
      uint64_t near_mm = 0, near_cm = 0;
      uint8_t  kinds = 0;
    };

    rep_s rep_all;
    std::map           <const void*, rep_s> by_caller;
    std::unordered_map <const void*, rep_s> by_class;

    for (auto& [k, v] : by_key)
    {
      std::sort (v.begin (), v.end (), [&](uint32_t a, uint32_t b) { return qrecs [a].frame < qrecs [b].frame; });

      for (size_t j = 0; j < v.size (); ++j)
      {
        const qrec_s& q = qrecs [v [j]];

        rep_s* rs [3] = { &rep_all, &by_caller [q.caller], &by_class [q.vt] };

        for (auto* r : rs)
        {
          r->n     += 1;
          r->ticks += q.ticks;
          r->kinds |= static_cast <uint8_t> (1u << q.kind);
        }

        if (j == 0)
          continue;

        const qrec_s& p = qrecs [v [j - 1]];

        if (q.frame != p.frame + 1 || q.kind != p.kind)
          continue;

        float d = 0.0f;

        for (int c = 0; c < (q.kind == 0 ? 6 : 4); ++c)
          d = std::max (d, std::abs (q.in [c] - p.in [c]));

        const bool same_in  = q.in_hash  == p.in_hash;
        const bool same_out = q.out_hash == p.out_hash;

        for (auto* r : rs)
        {
          r->pairs      += 1;
          r->pair_ticks += q.ticks;

          if (same_in)
          {
            r->same_in       += 1;
            r->same_in_ticks += q.ticks;

            if (same_out) { r->same_both += 1; r->same_both_ticks += q.ticks; }
            else            r->diff_out  += 1;
          }

          if (d <= 0.001f) r->near_mm += 1;
          if (d <= 0.01f)  r->near_cm += 1;
        }
      }
    }

    auto Row = [&](const std::string& name, const rep_s& r)
    {
      const double pairs = static_cast <double> (std::max <uint64_t> (1, r.pairs));

      return std::format ( "  {:<30} {:6.1f} queries {:7.1f} us ({:5.1f} us each) | asked the frame before {:3.0f} % | same inputs {:3.0f} % ({:6.1f} us), "
                           "same result too {:3.0f} % ({:6.1f} us), another result {:5.1f} | within 1 mm {:3.0f} %, 1 cm {:3.0f} %\n",
                             name, r.n / frames, us (r.ticks) / frames, us (r.ticks) / std::max <uint64_t> (1, r.n),
                             100.0 * r.pairs / std::max <uint64_t> (1, r.n),
                             100.0 * r.same_in / pairs, us (r.same_in_ticks) / frames,
                             100.0 * r.same_both / pairs, us (r.same_both_ticks) / frames, r.diff_out / frames,
                             100.0 * r.near_mm / pairs, 100.0 * r.near_cm / pairs );
    };

    text += std::format ( "\nWorld queries asked again in the next frame ({} recorded{}; per frame: queries, their time; of those asked the frame before: "
                          "the same inputs bit for bit, the same result too, a different result for the same inputs; inputs within 1 mm / 1 cm)\n",
                            qn, qrec_n.load () > qrec_cap ? ", the rest not kept" : "" );

    text += Row ("all", rep_all);

    std::vector <std::pair <const void*, rep_s*>> callers;

    for (auto& [c, r] : by_caller)
      callers.emplace_back (c, &r);

    std::sort (callers.begin (), callers.end (), [](const auto& a, const auto& b) { return a.second->ticks > b.second->ticks; });

    text += "By the calling code\n";

    for (const auto& [c, r] : callers)
      text += Row ( std::format ("exe+{:x} ({})", reinterpret_cast <uintptr_t> (c) - base,
                                   r->kinds == 1 ? "ray" : r->kinds == 2 ? "sphere" : "both"), *r );

    std::vector <std::pair <const void*, rep_s*>> qclasses;

    for (auto& [vt, r] : by_class)
      qclasses.emplace_back (vt, &r);

    std::sort (qclasses.begin (), qclasses.end (), [](const auto& a, const auto& b) { return a.second->ticks > b.second->ticks; });

    text += "By class\n";

    for (size_t k = 0; k < qclasses.size () && k < 20; ++k)
      text += Row (qclasses [k].first != nullptr ? ClassName (qclasses [k].first) : "(outside the passes)", *qclasses [k].second);

    // The longest queries, with what they asked
    std::vector <uint32_t> qorder (qn);

    for (uint32_t i = 0; i < qn; ++i)
      qorder [i] = i;

    const size_t qtop = std::min <size_t> (40, qn);

    std::partial_sort (qorder.begin (), qorder.begin () + qtop, qorder.end (),
                       [&](uint32_t a, uint32_t b) { return qrecs [a].ticks > qrecs [b].ticks; });

    text += "\nLongest world queries (us, frame, the calling code, class, pass, number in the call; ray: start -> end, length; sphere: center, radius)\n";

    for (size_t k = 0; k < qtop; ++k)
    {
      const qrec_s& q = qrecs [qorder [k]];
      const float*  v = q.in;

      const std::string what = q.kind == 0
        ? std::format ("ray ({:.1f}, {:.1f}, {:.1f}) -> ({:.1f}, {:.1f}, {:.1f}), {:.1f} m", v [0], v [1], v [2], v [3], v [4], v [5],
                         std::sqrt ((v [3] - v [0]) * (v [3] - v [0]) + (v [4] - v [1]) * (v [4] - v [1]) + (v [5] - v [2]) * (v [5] - v [2])))
        : std::format ("sphere ({:.1f}, {:.1f}, {:.1f}), {:.2f} m", v [0], v [1], v [2], v [3]);

      text += std::format ( "  {:7.1f} us  frame {:3}  exe+{:x}  {:<10} pass {:3} #{:<2}  {}\n",
                              us (q.ticks), q.frame - probe.frame0,
                              reinterpret_cast <uintptr_t> (q.caller) - base,
                              q.vt != nullptr ? ClassName (q.vt) : "-", q.pass, q.seq, what );
    }

    // Ray lengths by the calling code: how the time per query follows the length
    std::map <const void*, std::pair <double, uint64_t>> lengths;

    for (uint32_t i = 0; i < qn; ++i)
    {
      const qrec_s& q = qrecs [i];

      if (q.kind != 0)
        continue;

      const float* v = q.in;
      auto&        l = lengths [q.caller];

      l.first  += std::sqrt ((v [3] - v [0]) * (v [3] - v [0]) + (v [4] - v [1]) * (v [4] - v [1]) + (v [5] - v [2]) * (v [5] - v [2]));
      l.second += 1;
    }

    text += "\nRay length by the calling code (mean)\n";

    for (const auto& [c, r] : callers)
      if (auto it = lengths.find (c); it != lengths.end ())
        text += std::format ("  exe+{:x}: {:.2f} m, {:.1f} us each\n", reinterpret_cast <uintptr_t> (c) - base,
                               it->second.first / it->second.second, us (r->ticks) / std::max <uint64_t> (1, r->n));

    const std::wstring dir = std::wstring (SK_GetConfigPath ()) + LR"(logs\)";

    if (FILE* txt = _wfsopen ((dir + L"far_entityprobe.txt").c_str (), L"w", _SH_DENYWR))
    {
      fputs  (text.c_str (), txt);
      fclose (txt);
    }

    SK_LOGi0 (L"Entity probe: %u calls over %d frames, see logs\\far_entityprobe.txt", n, probe.asked);
  }
}

// The entity passes' calls were found (Far Enemy Updates needs them)
bool
SK_FAR_EntityPasses_Found (void)
{
  return (! game_state.is2017 ()) && Find ();
}

// FAR.Debug entityprobe [<frames>]
std::string
SK_FAR_StartEntityProbe (int frames)
{
  if (game_state.is2017 ())
    return "entity probe: 2021+ code only";

  if (probe.state != 0)
    return "entity probe: already running";

  if (! Find ())
    return "entity probe: the entity passes' calls were not found (see the log)";

  if (! SitesIntact ())
    return "entity probe: something else has patched the entity passes' calls";

  if (recs == nullptr)
    recs = new (std::nothrow) rec_s [rec_cap];

  if (qrecs == nullptr)
    qrecs = new (std::nothrow) qrec_s [qrec_cap];

  if (recs == nullptr || qrecs == nullptr)
    return "entity probe: no memory for the records";

  probe.asked = std::clamp (frames, 10, 2000);
  probe.state = 1;

  return std::format ( "entity probe: the next {} frames, to logs\\far_entityprobe.txt (world queries {})",
                         probe.asked, site.queries ? "timed" : "not timed" );
}

// At the end of each frame, on the render thread (SK_FAR_EndFrameEx): the update is not running
void
SK_FAR_EntityProbe_EndFrame (void)
{
  frame_no = frame_no + 1;

  switch (probe.state)
  {
    case 1:
    {
      LARGE_INTEGER qpc;
      QueryPerformanceCounter (&qpc);

      probe.qpc0        = qpc.QuadPart;
      probe.tsc0        = __rdtsc ();
      probe.frame0      = frame_no;
      probe.frames_left = probe.asked;

      rec_n.store  (0);
      qrec_n.store (0);
      InstallJobs    (true);
      InstallQueries (true);

      recording.store (true);
      probe.state = 2;
    } break;

    case 2:
      if (--probe.frames_left <= 0)
      {
        recording.store (false);

        LARGE_INTEGER qpc;
        QueryPerformanceCounter (&qpc);

        probe.qpc1 = qpc.QuadPart;
        probe.tsc1 = __rdtsc ();

        InstallQueries (false);

        probe.drain = 3;
        probe.state = 3;
      }
      break;

    case 3:
      if (--probe.drain <= 0)
      {
        Analyze ();
        probe.state = 0;
      }
      break;
  }

  // The entity calls: patched while the probe records or far enemies' rate is on
  rate_on = SK_FAR_EntityRate_Wants () && Find ();

  InstallJobs (rate_on || probe.state == 2);
}

// Unloading: the game's code goes back (the stubs stay, for any thread still in one)
void
SK_FAR_EntityProbe_Shutdown (void)
{
  recording.store (false);

  rate_on = false;

  InstallQueries (false);
  InstallJobs    (false);

  probe.state = 0;
}
