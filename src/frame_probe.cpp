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
// NieR:Automata - frame probe, a debug tool (part of the FAR plug-in)
//
//   FAR.Debug frameprobe [<frames>]: where the CPU's time of each frame goes, in the 2021+ code
//     (addresses here: Steam's 2026 build).  The render thread's loop (exe+75ee10, entered once)
//       does, each frame:
//
//       - the buffer uploads queued since the last frame (exe+24a070: Map, copy, Unmap for each)
//       - jobs A and B, and waits for both.  Job A (on the render thread) resumes the game logic,
//           a coroutine on its own thread (exe+75e970, each frame exe+763170), and waits for it to
//             yield.  The game logic resumes the update, a coroutine on a third thread (exe+75fc50),
//               waits for it, then runs more systems of its own.  Job B draws on a worker.
//       - the render jobs at the end, and Present
//
//     So the game logic, the update and the render thread run one after another, not side by side.
//
//   The probe times each of those calls with the CPU's time stamp counter: a stub of its own takes
//     each call (the game's call or the job's address goes to the stub), times the call to the
//       game's function and writes the two times and the thread to a ring.  The stubs are in memory
//         FAR never frees, so a thread still inside one when FAR reloads returns through it as
//           before.  The flush's call for each upload goes to FAR's function, which counts the
//             uploads, their sizes, the versions the game keeps of each buffer, and the ones that
//               send the same bytes as the buffer's last upload.  With Skip Repeated Uploads
//                 (repeat_uploads.cpp) the call is FAR's already: the probe calls FAR's function and
//                   counts the uploads it skipped too.
//
//   The calls are found by their bytes (each must be found once), and checked against each other:
//     the two resumes call one function, job A holds the game logic's resume, the flush's function
//       is the flush's.  Found in every 2021+ executable (Steam 2021, Store and Steam 2026, the
//         Compat ones too).  logs\far_frameprobe.csv (a row per frame) and logs\far_frameprobe.txt
//           (the summary).
//
//   While it records, FAR's hooks also time the game's buffer, texture and view creations
//     (d3d11_events.cpp) and its entity registrations, the outermost of each thread (debug_tools.cpp),
//       on any thread: per frame and by thread (the game logic, the update, the render thread, others)
//         in the CSV, each call in logs\far_frameprobe_calls.csv, and the costliest in the summary.
//
//   In the 2026 code the probe also times how the game logic builds the areas it streams in: the
//     layouts' loop (a slice of each frame, see area_loading.cpp) and each of its steps, a layout's
//       first step when it is queued, a layout built at once, and the rooms' loader.  Optional: a
//         build without them is probed without them.
//
//   The performance overlay (perf_overlay.cpp) keeps the stubs in while it is on (not the upload
//     call's, which only the recording needs), and reads each frame's new entries at its end: the
//       render thread's frame by phase, to the overlay.  A recording started meanwhile shares them.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Probe"
#endif

#include "patching.h"
#include "perf_overlay.h"

#include <intrin.h>

// repeat_uploads.cpp: Skip Repeated Uploads holds the flush's upload call when it is installed
uint8_t*  SK_FAR_RepeatUploads_Site       (void);
bool      SK_FAR_RepeatUploads_SiteIntact (void);
uintptr_t SK_FAR_RepeatUploads_Upload     (uint8_t* item, void* device, const uint8_t* data, uint64_t size, bool* skipped);

namespace
{
  constexpr uint32_t ring = 65536; // entries per stub (a power of two): 8000 frames at 8 a frame

  struct entry_s
  {
    uint64_t t0;
    uint64_t t1;
    uint32_t tid;
    uint32_t pad;
    uint64_t pad2;
  };

  static_assert (sizeof (entry_s) == 32);

  struct stub_data_s
  {
    uint64_t target; // the game's function
    uint64_t count;  // entries written (lock xadd)
    uint64_t pad [6];
    entry_s  entries [ring];
  };

  // The flush starts each frame: the frames are its calls
  enum site_id { s_flush, s_jobs, s_job_a, s_job_b, s_logic, s_update, s_yield, s_endjobs,
                 s_layout, s_step0, s_step, s_queued, s_at_once, s_rooms, s_count };

  // The render thread's frame from the flush (exe+75eeca) to the wait for jobs A and B (exe+75ef51);
  //   the Store's build passes the job group in another register
  constexpr const char* frame_pattern =
    "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? "
    "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? F7 05 ?? ?? ?? ?? 00 00 00 02 75 0A E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? "
    "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 45 33 C9 48 8D 15 ?? ?? ?? ?? 45 33 C0 48 8B ?? E8 ?? ?? ?? ?? "
    "41 B9 01 00 00 00 48 8D 15 ?? ?? ?? ?? 45 33 C0 48 8B ?? E8 ?? ?? ?? ?? BA 02 00 00 00 48 8B ?? E8";

  // call rel32 (lea false), or lea rdx, [rip+rel32] of a job's function (lea true): the first
  //   pattern found once (the second is another build's), and the call's offset in it; an optional
  //     site the build does not have is not timed
  struct site_s
  {
    const char* name;
    const char* patterns [2];
    ptrdiff_t   offset;
    bool        lea;
    bool        optional = false;
  };

  const site_s sites [s_count] = {
    { "flush",   { frame_pattern }, 7,   false }, // buffer uploads queued since the last frame (exe+75eed1)
    { "jobs",    { frame_pattern }, 135, false }, // runs jobs A and B, waits for both (exe+75ef51)
    { "job A",   { frame_pattern }, 85,  true  }, // (exe+75ef1f -> exe+75fb40)
    { "job B",   { frame_pattern }, 109, true  }, // (exe+75ef37 -> exe+75edb0)

    // job A: resumes the game logic, waits for its yield (exe+75fb94 -> exe+26fe70)
    { "logic",   { "83 3D ?? ?? ?? ?? 00 75 3E 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 3D ?? ?? ?? ?? 00" }, 16, false },

    // the game logic: resumes the update, waits for its yield (exe+7632e6 -> exe+26fe70)
    { "update",  { "48 8D 8B B0 00 00 00 E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? E8" },             7,  false },

    // the update: yields, waits to be resumed (exe+76004c -> exe+26fba0)
    { "yield",   { "B9 01 00 00 00 74 0A E8 ?? ?? ?? ?? E9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 85" },             7,  false },

    // the render jobs at the end (exe+75effc -> exe+846620); the Store's build tests its flags with cmp [], edi
    { "endjobs", { "0F 84 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 3D ?? ?? ?? ?? 00 74",
                   "0F 84 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 39 3D ?? ?? ?? ?? 74" }, 18, false },

    // The game logic's building of the areas it streams in (2026 code only):
    //   the layouts' loop, steps until the frame's time for it is up (exe+3b88d0 -> exe+3b50c0)
    { "layout",   { "48 8B F1 48 83 C1 38 E8 ?? ?? ?? ?? 48 8B 5E 30" },               7,  false, true },

    //   its first step (exe+3b5109) and the others (exe+3b514a -> exe+3b5650)
    { "step 0",   { "48 8B 0B 48 8B F8 E8 ?? ?? ?? ?? 84 C0 74" },                     6,  false, true },
    { "step",     { "48 8B 0B E8 ?? ?? ?? ?? 84 C0 75 CD" },                           3,  false, true },

    //   a layout queued: its first step, outside the loop (exe+3b4ea3 -> exe+3b5190)
    { "queued",   { "48 8B 07 FF 50 10 48 8B 4C 24 40 E8 ?? ?? ?? ?? 48 8B 44 24 40" }, 11, false, true },

    //   a layout built at once, all its steps (exe+398f33 -> exe+3b5000)
    { "at once",  { "48 8B D0 4C 8B C3 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? E9" },      13, false, true },

    //   the rooms' loader (exe+7632fa -> exe+82f680)
    { "rooms",    { "E8 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? "
                    "E8 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B 93 0C 01 00 00" }, 0, false, true }
  };

  // The flush's call for each upload (exe+24a12c): mov rax, [rbx] | add r8, [rbx+28h] | call [rax+8]
  constexpr const char* upload_pattern       = "4C 0F AF C0 48 8B 03 4C 03 43 28 FF 50 08 85 C0";
  constexpr ptrdiff_t   upload_offset        = 4;
  constexpr uint8_t     upload_original [10] = { 0x48, 0x8B, 0x03, 0x4C, 0x03, 0x43, 0x28, 0xFF, 0x50, 0x08 };

  // Where each call is, and the game's function it calls (found once per load)
  struct found_s
  {
    bool        searched = false;
    std::string failed;               // why not, if not
    uint8_t*    addr   [s_count] = { };
    uint8_t*    target [s_count] = { };
    uint8_t*    upload           = nullptr;
    bool        upload_far       = false;   // Skip Repeated Uploads' call (FAR's function)
  } found;

  // Code first (stubs, and the jump to UploadItem), then each stub's data; never freed
  constexpr size_t code_bytes  = 4096;
  constexpr size_t block_bytes = code_bytes + sizeof (stub_data_s) * s_count;

  uint8_t*     block        = nullptr;
  stub_data_s* stub_data    = nullptr;
  uint8_t*     stubs [s_count] = { };
  uint8_t*     upload_thunk = nullptr;

  // The uploads of one flush (a run of them with no gap over 100 us)
  struct upload_group_s
  {
    uint64_t t_first   = 0;
    uint64_t t_last    = 0;
    uint32_t count     = 0;
    uint64_t bytes     = 0;
    uint32_t repeated  = 0;
    uint64_t rep_bytes = 0;
    uint32_t skipped   = 0; // by Skip Repeated Uploads
    uint64_t in_calls  = 0; // time stamp ticks inside the game's upload (or FAR's, which may skip it)
    uint64_t rep_calls = 0; //   of it in the repeated uploads' calls
    uint64_t skip_calls = 0; //   of it in the calls FAR skipped
    uint64_t probe     = 0; // ticks of the probe's own counting
  };

  struct item_s
  {
    uint64_t hash  = 0;
    uint64_t size  = 0;
    uint32_t seen  = 0;
  };

  struct probe_s
  {
    int      state        = 0; // 0 idle, 1 asked, 2 recording, 3 draining
    int      asked        = 0;
    int      frames_left  = 0;
    int      drain        = 0;

    uint64_t tsc0         = 0;
    LONGLONG qpc0         = 0;

    uint8_t  saved [s_count][7] = { };
    uint8_t  saved_upload [10]  = { };

    std::vector <upload_group_s>             groups;
    std::unordered_map <const void*, item_s> items;
    uint64_t size_hist [8]    = { }; // <=64, <=256, <=1K, <=4K, <=16K, <=64K, <=256K, more
    uint64_t ver_hist  [5]    = { }; // versions kept: <=1, 2, 3, 4, more
    uint64_t uploads_seen     = 0;

    uint64_t end_count [s_count] = { }; // each stub's entries when the recording ended
  } probe;

  // The call sites go to the stubs (the recording's, or the overlay's), and the upload call to
  //   UploadItem (the recording's only)
  bool sites_in  = false;
  bool upload_in = false;

  // The performance overlay: the render thread's frame, from each frame's new entries
  struct live_frame_s
  {
    uint64_t frame   = 0;
    uint64_t t0      = 0; // its flush's start
    uint64_t flush   = 0, jobs = 0, job_a = 0, job_b = 0, logic = 0, update = 0, endjobs = 0, area = 0;
    uint64_t wait    = 0; // the render thread slept, other than for the jobs
    bool     valid   = false;
  };

  struct live_s
  {
    bool         want    = false; // asked for (applied at the end of a frame)
    bool         on      = false;
    std::string  failed;           // why it could not go in
    uint64_t     cursor [s_count] = { }; // entries read
    live_frame_s cur;              // the frame since the last flush
  } live;

  // The calls FAR's hooks time while recording (any thread: a slot each, taken with one add)
  struct call_entry_s
  {
    uint64_t t0, t1, bytes;
    uint32_t tid, kind, usage, bind, width, height, format, init;
    char     name [32];
    uint64_t hash;
    uint32_t reused;
  };

  constexpr size_t       call_cap = 131072; // 12 MB, taken the first time and kept
  call_entry_s*          calls    = nullptr;
  std::atomic <uint64_t> calls_count { 0 };
  std::atomic <bool>     recording   { false };
  bool                   hashing     = false; // FAR.Debug frameprobe <n> hash

  uint64_t
  Hash (const uint8_t* p, uint64_t n)
  {
    uint64_t h = 0x9E3779B97F4A7C15ULL ^ n;
    uint64_t i = 0;

    for ( ; i + 8 <= n ; i += 8 )
    {
      uint64_t v;
      memcpy (&v, p + i, 8);

      h ^= v;
      h *= 0xFF51AFD7ED558CCDULL;
      h ^= h >> 32;
    }

    for ( ; i < n ; ++i )
    {
      h ^= p [i];
      h *= 0x100000001B3ULL;
    }

    return h;
  }

  // The flush's call for one upload (rcx the item, rdx the device's object, r8 the data, r9 its size)
  uintptr_t
  UploadItem (uint8_t* item, void* dev, const uint8_t* data, uint64_t size)
  {
    using upload_pfn = uintptr_t (*)(uint8_t*, void*, const uint8_t*, uint64_t);

    const upload_pfn fn = (*reinterpret_cast <upload_pfn **> (item)) [1];

    bool skipped = false;

    const uint64_t  t0 = __rdtsc ();
    const uintptr_t r  = found.upload_far ? SK_FAR_RepeatUploads_Upload (item, dev, data, size, &skipped)
                                          : fn                          (item, dev, data, size);
    const uint64_t  t1 = __rdtsc ();

    if (probe.state != 2)
      return r;

    // One flush: uploads with no gap over ~100 us (at the time stamp counter's rate, about 3 GHz)
    if (probe.groups.empty () || t0 - probe.groups.back ().t_last > 300000)
      probe.groups.push_back ({ t0 });

    auto& group = probe.groups.back ();

    group.t_last    = t1;
    group.count    += 1;
    group.bytes    += size;
    group.in_calls += t1 - t0;
    group.skipped  += skipped ? 1 : 0;

    if (skipped)
      group.skip_calls += t1 - t0;

    const uint64_t h    = (data != nullptr && size != 0 && size <= 64 * 1024 * 1024) ? Hash (data, size) : 0;
    auto&          seen = probe.items [item];

    if (seen.seen != 0 && seen.hash == h && seen.size == size)
    {
      group.repeated  += 1;
      group.rep_bytes += size;
      group.rep_calls += t1 - t0;
    }

    seen.hash  = h;
    seen.size  = size;
    seen.seen += 1;

    const int bucket = size <= 64         ? 0 : size <= 256        ? 1 : size <= 1024       ? 2 :
                       size <= 4096       ? 3 : size <= 16384      ? 4 : size <= 65536      ? 5 :
                       size <= 262144     ? 6 : 7;

    probe.size_hist [bucket] += 1;

    const int versions = *reinterpret_cast <const int32_t *> (item + 0x48);

    probe.ver_hist [versions <= 1 ? 0 : versions >= 5 ? 4 : versions - 1] += 1;
    probe.uploads_seen += 1;

    group.probe += __rdtsc () - t1;

    return r;
  }

  // A stub: times the call to its stub_data_s::target, writes { t0, t1, thread } to the ring
  void
  EmitStub (emitter_s& e, stub_data_s* d)
  {
    e.bytes ({ 0x48, 0x83, 0xEC, 0x48 });                   // sub  rsp, 48h
    e.bytes ({ 0x48, 0x89, 0x4C, 0x24, 0x20 });             // mov  [rsp+20h], rcx
    e.bytes ({ 0x48, 0x89, 0x54, 0x24, 0x28 });             // mov  [rsp+28h], rdx
    e.bytes ({ 0x0F, 0x31 });                               // rdtsc
    e.bytes ({ 0x48, 0xC1, 0xE2, 0x20 });                   // shl  rdx, 20h
    e.bytes ({ 0x48, 0x09, 0xD0 });                         // or   rax, rdx
    e.bytes ({ 0x48, 0x89, 0x44, 0x24, 0x30 });             // mov  [rsp+30h], rax       (t0)
    e.bytes ({ 0x48, 0x8B, 0x4C, 0x24, 0x20 });             // mov  rcx, [rsp+20h]
    e.bytes ({ 0x48, 0x8B, 0x54, 0x24, 0x28 });             // mov  rdx, [rsp+28h]
    e.bytes ({ 0xFF, 0x15 }); e.rip (&d->target);           // call [target]
    e.bytes ({ 0x48, 0x89, 0x44, 0x24, 0x38 });             // mov  [rsp+38h], rax       (its result)
    e.bytes ({ 0x0F, 0x31 });                               // rdtsc
    e.bytes ({ 0x48, 0xC1, 0xE2, 0x20 });                   // shl  rdx, 20h
    e.bytes ({ 0x48, 0x09, 0xD0 });                         // or   rax, rdx
    e.bytes ({ 0x49, 0x89, 0xC0 });                         // mov  r8, rax              (t1)
    e.bytes ({ 0xB8, 0x01, 0x00, 0x00, 0x00 });             // mov  eax, 1
    e.bytes ({ 0xF0, 0x48, 0x0F, 0xC1, 0x05 });             // lock xadd [count], rax
    e.rip   (&d->count);
    e.bytes ({ 0x25 }); e.i32 (ring - 1);                   // and  eax, ring - 1
    e.bytes ({ 0x48, 0xC1, 0xE0, 0x05 });                   // shl  rax, 5
    e.bytes ({ 0x48, 0x8D, 0x0D }); e.rip (&d->entries [0]); // lea  rcx, [entries]
    e.bytes ({ 0x48, 0x01, 0xC1 });                         // add  rcx, rax
    e.bytes ({ 0x48, 0x8B, 0x54, 0x24, 0x30 });             // mov  rdx, [rsp+30h]
    e.bytes ({ 0x48, 0x89, 0x11 });                         // mov  [rcx], rdx
    e.bytes ({ 0x4C, 0x89, 0x41, 0x08 });                   // mov  [rcx+8], r8
    e.bytes ({ 0x65, 0x8B, 0x14, 0x25, 0x48, 0x00, 0x00, 0x00 }); // mov edx, gs:[48h] (thread id)
    e.bytes ({ 0x89, 0x51, 0x10 });                         // mov  [rcx+10h], edx
    e.bytes ({ 0x48, 0x8B, 0x44, 0x24, 0x38 });             // mov  rax, [rsp+38h]
    e.bytes ({ 0x48, 0x83, 0xC4, 0x48 });                   // add  rsp, 48h
    e.bytes ({ 0xC3 });                                     // ret
  }

  uint8_t*
  ExeBase (void)
  {
    return reinterpret_cast <uint8_t *> (GetModuleHandleW (nullptr));
  }

  size_t SiteBytes (int i) { return sites [i].lea ? 7 : 5; }

  // The function a call (or lea rdx) at p goes to
  uint8_t*
  TargetOf (uint8_t* p, size_t len)
  {
    return p + len + *reinterpret_cast <int32_t *> (p + len - 4);
  }

  bool
  FindSites (void)
  {
    if (found.searched)
      return found.failed.empty ();

    found.searched = true;

    for ( int i = 0 ; i < s_count ; ++i )
    {
      for ( const char* pattern : sites [i].patterns )
      {
        if (pattern == nullptr)
          continue;

        const std::string name = std::format ("frame probe: {}", sites [i].name);
        patch_site_s      site { name.c_str (), pattern, sites [i].offset };

        if (FindSite (site))
        {
          found.addr [i] = site.addr;
          break;
        }
      }

      uint8_t* p = found.addr [i];

      if (p == nullptr || (sites [i].lea ? (p [0] != 0x48 || p [1] != 0x8D || p [2] != 0x15) : p [0] != 0xE8))
      {
        if (sites [i].optional)
        {
          found.addr [i] = nullptr;
          continue;
        }

        found.failed = std::format ("the {} call was not found", sites [i].name);
        return false;
      }

      found.target [i] = TargetOf (p, SiteBytes (i));
    }

    // Skip Repeated Uploads has the call (its bytes are no longer the game's)
    if (uint8_t* far_site = SK_FAR_RepeatUploads_Site (); far_site != nullptr)
    {
      found.upload     = far_site;
      found.upload_far = true;
    }

    else
    {
      patch_site_s upload { "frame probe: upload", upload_pattern, upload_offset };

      if (! FindSite (upload))
      {
        found.failed = "the flush's upload call was not found";
        return false;
      }

      found.upload = upload.addr;
    }

    // The calls agree with each other
    const uint8_t* resume = found.target [s_logic];
    const uint8_t* flush  = found.target [s_flush];

    if (found.target [s_update] != resume || found.target [s_yield] == resume)
      found.failed = "the coroutine calls do not agree";

    else if (! (found.addr [s_logic] > found.target [s_job_a] && found.addr [s_logic] - found.target [s_job_a] < 0x100))
      found.failed = "job A does not hold the game logic's resume";

    else if (! (flush [0] == 0x48 && flush [1] == 0x8B && flush [2] == 0xD1 && flush [3] == 0xE9))
      found.failed = "the flush's function is not the flush's";

    return found.failed.empty ();
  }

  // Nothing else has patched the calls since they were found (the ones in go to the stubs)
  bool
  SitesIntact (void)
  {
    for ( int i = 0 ; i < s_count ; ++i )
      if ( found.addr [i] != nullptr &&
           TargetOf (found.addr [i], SiteBytes (i)) != (sites_in ? stubs [i] : found.target [i]) )
        return false;

    if (upload_in)
      return true;

    return found.upload_far ? SK_FAR_RepeatUploads_SiteIntact ()
                            : memcmp (found.upload, upload_original, sizeof (upload_original)) == 0;
  }

  // The block's last 16 bytes of code space: who made it, for a reload of FAR to find it
  constexpr char block_magic [8] = { 'F', 'A', 'R', 'P', 'R', 'O', 'B', '1' };

  bool
  MakeStubs (void)
  {
    if (block != nullptr)
      return true;

    // The block an earlier load of FAR made (FAR reloaded), used again instead of 29 MB more: its
    //   code is written again the same (a thread still in a stub returns through the same bytes),
    //     the jump to UploadItem to this load's
    wchar_t env [32] = { };

    if (GetEnvironmentVariableW (L"FAR_FRAMEPROBE_BLOCK", env, static_cast <DWORD> (std::size (env))) > 0)
    {
      uint8_t*                 old  = reinterpret_cast <uint8_t *> (wcstoull (env, nullptr, 16));
      MEMORY_BASIC_INFORMATION info = { };

      if ( old != nullptr && VirtualQuery (old, &info, sizeof (info)) == sizeof (info) &&
           info.State == MEM_COMMIT && info.AllocationBase == old &&
           memcmp (old + code_bytes - 16, block_magic, sizeof (block_magic)) == 0 &&
           *reinterpret_cast <const uint64_t *> (old + code_bytes - 8) == block_bytes )
      {
        block = old;

        SK_LOGi0 (L"Frame probe: the stubs an earlier load of FAR made are used again (%p)", block);
      }
    }

    if (block == nullptr)
    {
      block = AllocNear (reinterpret_cast <uintptr_t> (ExeBase ()), block_bytes);

      if (block == nullptr)
        return false;

      SetEnvironmentVariableW (L"FAR_FRAMEPROBE_BLOCK", std::format (L"{:x}", reinterpret_cast <uintptr_t> (block)).c_str ());
    }

    stub_data = reinterpret_cast <stub_data_s *> (block + code_bytes);

    emitter_s e { block };

    for ( int i = 0 ; i < s_count ; ++i )
    {
      stub_data [i].target = reinterpret_cast <uint64_t> (found.target [i]);
      stubs     [i]        = e.p;

      EmitStub (e, &stub_data [i]);

      while ((reinterpret_cast <uintptr_t> (e.p) & 15) != 0)
        e.bytes ({ 0xCC });
    }

    // jmp qword [rip+0] | dq UploadItem
    upload_thunk = e.p;

    const void* target = reinterpret_cast <const void *> (&UploadItem);

    e.bytes ({ 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 });
    memcpy  (e.p, &target, 8);
    e.p += 8;

    const uint64_t size = block_bytes;

    memcpy (block + code_bytes - 16, block_magic, sizeof (block_magic));
    memcpy (block + code_bytes - 8,  &size,       sizeof (size));

    FlushInstructionCache (GetCurrentProcess (), block, code_bytes);

    return true;
  }

  // On the render thread at the end of a frame, while the game logic and the update wait to be
  //   resumed and no job runs
  void
  InstallSites (void)
  {
    if (sites_in)
      return;

    for ( int i = 0 ; i < s_count ; ++i )
    {
      uint8_t* p   = found.addr [i];
      size_t   len = SiteBytes (i);

      if (p == nullptr)
        continue;

      memcpy (probe.saved [i], p, len);

      uint8_t code [7];
      memcpy (code, p, len);

      const auto r32 = static_cast <int32_t> (stubs [i] - (p + len));

      memcpy (&code [len - 4], &r32, 4);

      WriteCode (p, code, len);
    }

    sites_in = true;
  }

  void
  InstallUpload (void)
  {
    if (upload_in)
      return;

    // add r8, [rbx+28h] | nop | call upload_thunk (what was there goes back after); the call ends
    //   where the game's does
    uint8_t*   p   = found.upload;
    const auto r32 = static_cast <int32_t> (upload_thunk - (p + 10));

    memcpy (probe.saved_upload, p, sizeof (probe.saved_upload));

    uint8_t code [10] = { 0x4C, 0x03, 0x43, 0x28, 0x90, 0xE8, 0, 0, 0, 0 };
    memcpy (&code [6], &r32, 4);

    WriteCode (p, code, sizeof (code));

    upload_in = true;
  }

  void
  UninstallSites (void)
  {
    if (! sites_in)
      return;

    for ( int i = 0 ; i < s_count ; ++i )
      if (found.addr [i] != nullptr)
        WriteCode (found.addr [i], probe.saved [i], SiteBytes (i));

    sites_in = false;
  }

  void
  UninstallUpload (void)
  {
    if (! upload_in)
      return;

    WriteCode (found.upload, probe.saved_upload, sizeof (probe.saved_upload));

    upload_in = false;
  }

  struct frame_row_s
  {
    uint64_t t0           = 0;
    double   period       = 0, flush       = 0, jobs      = 0,
             job_a        = 0, job_b       = 0, logic     = 0, update    = 0,
             update_own   = 0, endjobs     = 0, in_uploads = 0, probe_time = 0,
             in_repeated  = 0, in_skipped  = 0;
    uint32_t job_a_tid    = 0, job_b_tid   = 0;
    uint32_t uploads      = 0, repeated    = 0, skipped = 0;
    uint64_t upload_bytes = 0, rep_bytes   = 0;

    // The calls FAR's hooks timed (far_probe_call_e), and by thread
    uint32_t calls_n     [far_call_kinds] = { };
    double   calls_us    [far_call_kinds] = { };
    uint64_t calls_bytes [far_call_kinds] = { };
    double   create_logic = 0, create_update = 0, create_render = 0, create_other = 0; // buffers, textures, views
    double   spawn_logic  = 0, spawn_update  = 0, spawn_other   = 0;

    // The game logic's building of areas (2026 code)
    double   layout       = 0, step_max      = 0, queued        = 0, at_once = 0, rooms = 0;
    uint32_t steps        = 0;

    double logic_own (void) const { return logic - update;                    } // the game logic's own systems
    double job_a_own (void) const { return job_a - logic;                     } // job A's own calls
    double rest      (void) const { return period - flush - jobs - endjobs;   } // Present, and the frame's other work
  };

  std::vector <entry_s>
  Entries (int site)
  {
    const auto&    d = stub_data [site];
    const uint64_t n = std::min <uint64_t> (probe.end_count [site], ring);

    std::vector <entry_s> list (d.entries, d.entries + n);

    std::sort (list.begin (), list.end (), [](const entry_s& a, const entry_s& b) { return a.t0 < b.t0; });

    return list;
  }

  struct stat_s { double median, p10, p90, mean; };

  stat_s
  Stat (std::vector <double> v)
  {
    if (v.empty ())
      return { };

    std::sort (v.begin (), v.end ());

    auto at = [&](double q) { return v [std::min (v.size () - 1, static_cast <size_t> (q * (v.size () - 1) + 0.5))]; };

    double sum = 0;
    for ( double x : v ) sum += x;

    return { at (0.5), at (0.1), at (0.9), sum / v.size () };
  }

  void
  Analyze (void)
  {
    LARGE_INTEGER qpc, freq;
    QueryPerformanceCounter   (&qpc);
    QueryPerformanceFrequency (&freq);

    const uint64_t tsc1 = __rdtsc ();

    const double us        = static_cast <double> (qpc.QuadPart - probe.qpc0) * 1e6 / static_cast <double> (freq.QuadPart);
    const double ticks_us  = static_cast <double> (tsc1 - probe.tsc0) / us;

    auto to_us = [&](uint64_t ticks) { return static_cast <double> (ticks) / ticks_us; };

    const auto frames = Entries (s_flush);

    if (frames.size () < 4)
    {
      SK_LOGi0 (L"Frame probe: %zu frames recorded, nothing to show", frames.size ());
      return;
    }

    std::vector <frame_row_s> rows (frames.size () - 1);

    for ( size_t i = 0 ; i + 1 < frames.size () ; ++i )
    {
      rows [i].t0     = frames [i].t0;
      rows [i].period = to_us (frames [i + 1].t0 - frames [i].t0);
    }

    const uint32_t render_tid = frames [0].tid;

    // The frame whose time an entry starts in, or -1
    auto frame_of = [&](uint64_t t) -> ptrdiff_t
    {
      auto it = std::upper_bound ( rows.begin (), rows.end (), t,
                                   [](uint64_t v, const frame_row_s& r) { return v < r.t0; } );

      if (it == rows.begin ())
        return -1;

      const ptrdiff_t k = (it - rows.begin ()) - 1;

      return t < frames [k + 1].t0 ? k : -1;
    };

    auto add = [&](int site, double frame_row_s::* field, uint32_t frame_row_s::* tid = nullptr)
    {
      for ( const auto& e : Entries (site) )
      {
        const ptrdiff_t k = frame_of (e.t0);

        if (k < 0)
          continue;

        rows [k].*field += to_us (e.t1 - e.t0);

        if (tid != nullptr)
          rows [k].*tid = e.tid;
      }
    };

    add (s_flush,   &frame_row_s::flush);
    add (s_jobs,    &frame_row_s::jobs);
    add (s_job_a,   &frame_row_s::job_a, &frame_row_s::job_a_tid);
    add (s_job_b,   &frame_row_s::job_b, &frame_row_s::job_b_tid);
    add (s_logic,   &frame_row_s::logic);
    add (s_update,  &frame_row_s::update);
    add (s_endjobs, &frame_row_s::endjobs);
    add (s_layout,  &frame_row_s::layout);
    add (s_queued,  &frame_row_s::queued);
    add (s_at_once, &frame_row_s::at_once);
    add (s_rooms,   &frame_row_s::rooms);

    // The layouts' steps: how many a frame, and the longest
    std::vector <double> step_us;

    for ( int site : { s_step0, s_step } )
    {
      for ( const auto& e : Entries (site) )
      {
        const ptrdiff_t k = frame_of (e.t0);

        if (k < 0)
          continue;

        const double t = to_us (e.t1 - e.t0);

        rows [k].steps   += 1;
        rows [k].step_max = std::max (rows [k].step_max, t);

        step_us.push_back (t);
      }
    }

    // The update's own time: from being resumed (the last yield's end) to its next yield
    {
      const auto yields = Entries (s_yield);

      for ( size_t i = 1 ; i < yields.size () ; ++i )
      {
        const ptrdiff_t k = frame_of (yields [i].t0);

        if (k >= 0 && yields [i].t0 > yields [i - 1].t1)
          rows [k].update_own += to_us (yields [i].t0 - yields [i - 1].t1);
      }
    }

    for ( const auto& g : probe.groups )
    {
      const ptrdiff_t k = frame_of (g.t_first);

      if (k < 0)
        continue;

      rows [k].uploads      += g.count;
      rows [k].upload_bytes += g.bytes;
      rows [k].repeated     += g.repeated;
      rows [k].rep_bytes    += g.rep_bytes;
      rows [k].skipped      += g.skipped;
      rows [k].in_uploads   += to_us (g.in_calls);
      rows [k].in_repeated  += to_us (g.rep_calls);
      rows [k].in_skipped   += to_us (g.skip_calls);
      rows [k].probe_time   += to_us (g.probe);
    }

    // The calls FAR's hooks timed: by frame, kind and thread
    auto main_tid = [&](int site) -> uint32_t
    {
      std::unordered_map <uint32_t, size_t> n;

      for ( const auto& e : Entries (site) )
        ++n [e.tid];

      uint32_t tid  = 0;
      size_t   most = 0;

      for ( const auto& [t, c] : n )
        if (c > most) { most = c; tid = t; }

      return tid;
    };

    const uint32_t logic_tid  = main_tid (s_update); // the game logic resumes the update
    const uint32_t update_tid = main_tid (s_yield);  // the update yields

    auto thread_of = [&](uint32_t tid) -> const char*
    {
      return tid == logic_tid  ? "logic"  : tid == update_tid ? "update" :
             tid == render_tid ? "render" : "other";
    };

    const char* kind_names [far_call_kinds] = { "buffer", "texture", "view", "spawn" };

    const size_t n_calls =
      calls != nullptr ? static_cast <size_t> (std::min <uint64_t> (calls_count.load (), call_cap)) : 0;

    for ( size_t i = 0 ; i < n_calls ; ++i )
    {
      const auto&     c = calls [i];
      const ptrdiff_t k = frame_of (c.t0);

      if (k < 0 || c.kind >= far_call_kinds)
        continue;

      const double t = to_us (c.t1 - c.t0);
      auto&        r = rows [k];

      r.calls_n     [c.kind] += 1;
      r.calls_us    [c.kind] += t;
      r.calls_bytes [c.kind] += c.bytes;

      if (c.kind == far_call_spawn)
        *(c.tid == logic_tid  ? &r.spawn_logic  : c.tid == update_tid ? &r.spawn_update  : &r.spawn_other)  += t;
      else
        *(c.tid == logic_tid  ? &r.create_logic : c.tid == update_tid ? &r.create_update :
          c.tid == render_tid ? &r.create_render : &r.create_other) += t;
    }

    // The first and last frames can be partial
    std::vector <frame_row_s> used (rows.begin () + 1, rows.end () - 1);

    const std::wstring dir = std::wstring (SK_GetConfigPath ()) + LR"(logs\)";

    if (FILE* csv = _wfsopen ((dir + L"far_frameprobe.csv").c_str (), L"w", _SH_DENYWR))
    {
      fputs ( "frame,period_us,flush_us,uploads,upload_kb,repeated,repeated_kb,skipped,in_upload_calls_us,probe_us,"
              "jobs_us,job_a_us,job_a_thread,logic_us,update_us,update_own_us,logic_own_us,job_a_own_us,"
              "job_b_us,job_b_thread,endjobs_us,rest_us,"
              "spawns,spawn_us,spawn_logic_us,spawn_update_us,buffers,buffer_us,buffer_kb,textures,texture_us,texture_kb,"
              "views,view_us,create_logic_us,create_update_us,create_render_us,create_other_us,"
              "layout_us,layout_steps,layout_step_max_us,layout_queued_us,layout_at_once_us,rooms_us\n", csv );

      for ( size_t i = 0 ; i < used.size () ; ++i )
      {
        const auto& r = used [i];

        fprintf ( csv, "%zu,%.1f,%.1f,%u,%.1f,%u,%.1f,%u,%.1f,%.1f,%.1f,%.1f,%s,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%s,%.1f,%.1f,",
                    i, r.period, r.flush, r.uploads, r.upload_bytes / 1024.0, r.repeated, r.rep_bytes / 1024.0, r.skipped,
                    r.in_uploads, r.probe_time, r.jobs, r.job_a,
                    r.job_a_tid == 0 ? "" : r.job_a_tid == render_tid ? "render" : "worker",
                    r.logic, r.update, r.update_own, r.logic_own (), r.job_a_own (), r.job_b,
                    r.job_b_tid == 0 ? "" : r.job_b_tid == render_tid ? "render" : "worker",
                    r.endjobs, r.rest () );

        fprintf ( csv, "%u,%.1f,%.1f,%.1f,%u,%.1f,%.1f,%u,%.1f,%.1f,%u,%.1f,%.1f,%.1f,%.1f,%.1f,",
                    r.calls_n [far_call_spawn],   r.calls_us [far_call_spawn],   r.spawn_logic, r.spawn_update,
                    r.calls_n [far_call_buffer],  r.calls_us [far_call_buffer],  r.calls_bytes [far_call_buffer]  / 1024.0,
                    r.calls_n [far_call_texture], r.calls_us [far_call_texture], r.calls_bytes [far_call_texture] / 1024.0,
                    r.calls_n [far_call_view],    r.calls_us [far_call_view],
                    r.create_logic, r.create_update, r.create_render, r.create_other );

        fprintf ( csv, "%.1f,%u,%.1f,%.1f,%.1f,%.1f\n",
                    r.layout, r.steps, r.step_max, r.queued, r.at_once, r.rooms );
      }

      fclose (csv);
    }

    // Each timed call of the recorded frames
    if (FILE* csv = _wfsopen ((dir + L"far_frameprobe_calls.csv").c_str (), L"w", _SH_DENYWR))
    {
      fputs ("frame,at_us,kind,us,thread,thread_id,kb,usage,bind,width,height,format,init,name,hash,reused\n", csv);

      for ( size_t i = 0 ; i < n_calls ; ++i )
      {
        const auto&     c = calls [i];
        const ptrdiff_t k = frame_of (c.t0);

        if (k < 1 || k + 1 >= static_cast <ptrdiff_t> (rows.size ()) || c.kind >= far_call_kinds)
          continue;

        fprintf ( csv, "%td,%.1f,%s,%.1f,%s,%u,%.1f,%u,0x%x,%u,%u,%u,%u,%s,%s,%u\n",
                    k - 1, to_us (c.t0 - rows [k].t0), kind_names [c.kind], to_us (c.t1 - c.t0),
                    thread_of (c.tid), c.tid, c.bytes / 1024.0, c.usage, c.bind, c.width, c.height,
                    c.format, c.init, c.name, c.hash != 0 ? std::format ("{:016x}", c.hash).c_str () : "", c.reused );
      }

      fclose (csv);
    }

    auto column = [&](auto get) { std::vector <double> v; for ( const auto& r : used ) v.push_back (get (r)); return Stat (v); };

    struct { const char* name; stat_s s; } stats [] = {
      { "frame period",                  column ([](const frame_row_s& r) { return r.period;              }) },
      { "upload flush",                  column ([](const frame_row_s& r) { return r.flush;               }) },
      { "  in the uploads' calls",       column ([](const frame_row_s& r) { return r.in_uploads;          }) },
      { "    the repeated ones'",        column ([](const frame_row_s& r) { return r.in_repeated;         }) },
      { "    the skipped ones'",         column ([](const frame_row_s& r) { return r.in_skipped;          }) },
      { "  the probe's counting",        column ([](const frame_row_s& r) { return r.probe_time;          }) },
      { "jobs A + B (wait)",             column ([](const frame_row_s& r) { return r.jobs;                }) },
      { "  job A",                       column ([](const frame_row_s& r) { return r.job_a;               }) },
      { "    game logic (resumed)",      column ([](const frame_row_s& r) { return r.logic;               }) },
      { "      update (resumed)",        column ([](const frame_row_s& r) { return r.update;              }) },
      { "        update's own time",     column ([](const frame_row_s& r) { return r.update_own;          }) },
      { "      game logic's own time",   column ([](const frame_row_s& r) { return r.logic_own ();        }) },
      { "    job A's own calls",         column ([](const frame_row_s& r) { return r.job_a_own ();        }) },
      { "  job B (a worker)",            column ([](const frame_row_s& r) { return r.job_b;               }) },
      { "render jobs at the end",        column ([](const frame_row_s& r) { return r.endjobs;             }) },
      { "rest (Present...)",             column ([](const frame_row_s& r) { return r.rest ();             }) },
      { "uploads per frame",             column ([](const frame_row_s& r) { return (double)r.uploads;     }) },
      { "upload KB per frame",           column ([](const frame_row_s& r) { return r.upload_bytes / 1024.0; }) },
      { "repeated per frame",            column ([](const frame_row_s& r) { return (double)r.repeated;    }) },
      { "repeated KB per frame",         column ([](const frame_row_s& r) { return r.rep_bytes / 1024.0;  }) },
      { "skipped per frame",             column ([](const frame_row_s& r) { return (double)r.skipped;     }) },
      { "spawns (outermost)",            column ([](const frame_row_s& r) { return r.calls_us [far_call_spawn]; }) },
      { "creations (buffers, tex, views)", column ([](const frame_row_s& r) { return r.calls_us [far_call_buffer] +
                                                                                     r.calls_us [far_call_texture] +
                                                                                     r.calls_us [far_call_view]; }) },
      { "area layouts' loop",            column ([](const frame_row_s& r) { return r.layout;              }) },
      { "  its steps per frame",         column ([](const frame_row_s& r) { return (double)r.steps;       }) },
      { "layouts queued (first step)",   column ([](const frame_row_s& r) { return r.queued;              }) },
      { "layouts built at once",         column ([](const frame_row_s& r) { return r.at_once;             }) },
      { "rooms' loader",                 column ([](const frame_row_s& r) { return r.rooms;               }) }
    };

    std::string text =
      std::format ( "Frame probe: {} frames (time stamp counter {:.1f} ticks/us), render thread {}\n\n"
                    "{:<30} {:>9} {:>9} {:>9} {:>9}\n", used.size (), ticks_us, render_tid,
                    "us (or count)", "median", "p10", "p90", "mean" );

    for ( const auto& s : stats )
      text += std::format ("{:<30} {:>9.1f} {:>9.1f} {:>9.1f} {:>9.1f}\n", s.name, s.s.median, s.s.p10, s.s.p90, s.s.mean);

    // The layouts' loop: its steps, and the frames it took the most of
    if (! step_us.empty ())
    {
      const stat_s s    = Stat (step_us);
      const double most = *std::max_element (step_us.begin (), step_us.end ());

      size_t over [3] = { };
      double peak     = 0;

      for ( const auto& r : used )
      {
        over [0] += r.layout > 1000.0;
        over [1] += r.layout > 2500.0;
        over [2] += r.layout > 5000.0;
        peak      = std::max (peak, r.layout);
      }

      text += std::format ( "\narea layouts: {} steps, median {:.1f} us, p90 {:.1f}, mean {:.1f}, longest {:.1f}; "
                            "the loop over 1 ms in {} frames, over 2.5 ms in {}, over 5 ms in {}, at most {:.1f} us\n",
                            step_us.size (), s.median, s.p90, s.mean, most, over [0], over [1], over [2], peak );
    }

    text += SK_FAR_AreaLoading_Status () + "\n";

    size_t on_render_a = 0, on_render_b = 0;
    for ( const auto& r : used ) { on_render_a += r.job_a_tid == render_tid; on_render_b += r.job_b_tid == render_tid; }

    text += std::format ("\njob A on the render thread in {} of {} frames, job B in {}\n", on_render_a, used.size (), on_render_b);

    const uint64_t n = std::max <uint64_t> (1, probe.uploads_seen);

    text += std::format ( "\n{} uploads seen, {} buffers\n"
                          "size:     <=64 {:.1f} %, <=256 {:.1f} %, <=1K {:.1f} %, <=4K {:.1f} %, <=16K {:.1f} %, "
                          "<=64K {:.1f} %, <=256K {:.1f} %, more {:.1f} %\n"
                          "versions: 1 {:.1f} %, 2 {:.1f} %, 3 {:.1f} %, 4 {:.1f} %, more {:.1f} %\n",
                          probe.uploads_seen, probe.items.size (),
                          100.0 * probe.size_hist [0] / n, 100.0 * probe.size_hist [1] / n,
                          100.0 * probe.size_hist [2] / n, 100.0 * probe.size_hist [3] / n,
                          100.0 * probe.size_hist [4] / n, 100.0 * probe.size_hist [5] / n,
                          100.0 * probe.size_hist [6] / n, 100.0 * probe.size_hist [7] / n,
                          100.0 * probe.ver_hist  [0] / n, 100.0 * probe.ver_hist  [1] / n,
                          100.0 * probe.ver_hist  [2] / n, 100.0 * probe.ver_hist  [3] / n,
                          100.0 * probe.ver_hist  [4] / n );

    // The timed calls: by kind, the costliest spawns by name, the costliest creations by description
    if (n_calls > 0)
    {
      struct sum_s { uint64_t n = 0; double us = 0, max = 0; uint64_t bytes = 0; };

      sum_s                         kinds [far_call_kinds];
      std::map <std::string, sum_s> spawns, creations;

      for ( size_t i = 0 ; i < n_calls ; ++i )
      {
        const auto& c = calls [i];

        if (c.kind >= far_call_kinds || frame_of (c.t0) < 0)
          continue;

        const double t = to_us (c.t1 - c.t0);

        auto add_to = [&](sum_s& s) { s.n += 1; s.us += t; s.max = std::max (s.max, t); s.bytes += c.bytes; };

        add_to (kinds [c.kind]);

        if (c.kind == far_call_spawn)
          add_to (spawns [std::format ("{} ({})", c.name, thread_of (c.tid))]);

        else if (c.kind == far_call_buffer)
          add_to (creations [std::format ("buffer usage {} bind 0x{:x}{} ({})", c.usage, c.bind,
                                             c.init ? " with data" : "", thread_of (c.tid))]);

        else if (c.kind == far_call_texture)
          add_to (creations [std::format ("texture {}x{} format {} usage {} bind 0x{:x}{} ({})", c.width, c.height,
                                             c.format, c.usage, c.bind, c.init ? " with data" : "", thread_of (c.tid))]);

        else
          add_to (creations [std::format ("view format {} ({})", c.format, thread_of (c.tid))]);
      }

      text += std::format ( "\nTimed calls ({} of {} kept), game logic thread {}, update thread {}\n"
                            "{:<10} {:>8} {:>10} {:>9} {:>9} {:>10}\n",
                            n_calls, calls_count.load (), logic_tid, update_tid,
                            "kind", "count", "total ms", "mean us", "max us", "MB" );

      for ( int k = 0 ; k < far_call_kinds ; ++k )
        text += std::format ( "{:<10} {:>8} {:>10.2f} {:>9.1f} {:>9.1f} {:>10.2f}\n", kind_names [k], kinds [k].n,
                                kinds [k].us / 1000.0, kinds [k].n ? kinds [k].us / kinds [k].n : 0.0, kinds [k].max,
                                kinds [k].bytes / 1048576.0 );

      auto top = [&](const char* title, const std::map <std::string, sum_s>& m, size_t count)
      {
        std::vector <std::pair <std::string, sum_s>> v (m.begin (), m.end ());

        std::sort (v.begin (), v.end (), [](const auto& a, const auto& b) { return a.second.us > b.second.us; });

        text += std::format ("\n{} (the {} costliest)\n{:>8} {:>10} {:>9} {:>9}  what\n", title, count,
                               "count", "total ms", "mean us", "max us");

        for ( size_t i = 0 ; i < std::min (count, v.size ()) ; ++i )
          text += std::format ( "{:>8} {:>10.2f} {:>9.1f} {:>9.1f}  {}\n", v [i].second.n, v [i].second.us / 1000.0,
                                  v [i].second.us / v [i].second.n, v [i].second.max, v [i].first );
      };

      {
        sum_s reused;

        for ( size_t i = 0 ; i < n_calls ; ++i )
        {
          const auto& c = calls [i];

          if (c.kind == far_call_buffer && c.reused != 0 && frame_of (c.t0) >= 0)
          {
            reused.n += 1; reused.us += to_us (c.t1 - c.t0); reused.bytes += c.bytes; reused.max = std::max (reused.max, to_us (c.t1 - c.t0));
          }
        }

        text += std::format ( "\nbuffers given a kept one (Reuse Identical Buffers): {} ({:.1f} MB), {:.2f} ms (max {:.1f} us)\n",
                                reused.n, reused.bytes / 1048576.0, reused.us / 1000.0, reused.max );
      }

      top ("Spawns by name and thread", spawns,    25);
      top ("Creations",                 creations, 25);

      // The hashed creations (256 KB or more, with data): how many repeat data created before
      struct seen_s { uint64_t n = 0; };

      std::unordered_map <uint64_t, seen_s> seen;
      sum_s                                 hashed [far_call_kinds], repeats [far_call_kinds];

      for ( size_t i = 0 ; i < n_calls ; ++i )
      {
        const auto& c = calls [i];

        if (c.hash == 0 || c.kind >= far_call_kinds || frame_of (c.t0) < 0)
          continue;

        const double t = to_us (c.t1 - c.t0);

        hashed [c.kind].n += 1; hashed [c.kind].us += t; hashed [c.kind].bytes += c.bytes;

        // The kind and size are part of what must match
        const uint64_t key = c.hash ^ (static_cast <uint64_t> (c.kind) << 56) ^ (c.bytes * 0x9E3779B97F4A7C15ULL);

        if (seen [key].n++ > 0)
        {
          repeats [c.kind].n += 1; repeats [c.kind].us += t; repeats [c.kind].bytes += c.bytes;
        }
      }

      text += std::format ("\nHashed creations (256 KB or more, with data): the same data created again\n"
                           "{:<10} {:>8} {:>10} {:>10} {:>9} {:>11} {:>10}\n",
                           "kind", "hashed", "MB", "ms", "repeats", "repeat MB", "repeat ms");

      for ( int k : { far_call_buffer, far_call_texture } )
        text += std::format ( "{:<10} {:>8} {:>10.1f} {:>10.2f} {:>9} {:>11.1f} {:>10.2f}\n", kind_names [k],
                                hashed [k].n, hashed [k].bytes / 1048576.0, hashed [k].us / 1000.0,
                                repeats [k].n, repeats [k].bytes / 1048576.0, repeats [k].us / 1000.0 );
    }

    if (FILE* txt = _wfsopen ((dir + L"far_frameprobe.txt").c_str (), L"w", _SH_DENYWR))
    {
      fputs  (text.c_str (), txt);
      fclose (txt);
    }

    SK_LOGi0 (L"%hs", text.c_str ());
  }
}

// FAR.Debug frameprobe [<frames>]
std::string
SK_FAR_StartFrameProbe (int frames, bool hash)
{
  if (game_state.is2017 ())
    return "frame probe: 2021+ code only";

  if (probe.state != 0)
    return "frame probe: already running";

  if (! FindSites ())
    return "frame probe: " + found.failed + " (see the log)";

  if (! SitesIntact ())
    return "frame probe: something else has patched the calls since they were found";

  if (! MakeStubs ())
    return "frame probe: no memory near the game's code";

  if (calls == nullptr)
    calls = new (std::nothrow) call_entry_s [call_cap];

  probe.asked = std::clamp (frames, 10, 8000);
  probe.state = 1;
  hashing     = hash;

  return std::format ( "frame probe: the next {} frames{}, to logs\\far_frameprobe.csv and logs\\far_frameprobe.txt",
                         probe.asked, hashing ? " (hashing large creations)" : "" );
}

// At the end of each frame, on the render thread (SK_FAR_EndFrameEx)
void
SK_FAR_FrameProbe_EndFrame (void)
{
  // The overlay's stubs go in or out (while recording, they stay in for the recording)
  if (live.want != live.on)
  {
    if (live.want)
    {
      live.failed.clear ();

      if      (! FindSites   ()) live.failed = found.failed;
      else if (! SitesIntact ()) live.failed = "something else has patched the calls since they were found";
      else if (! MakeStubs   ()) live.failed = "no memory near the game's code";

      if (live.failed.empty ())
      {
        InstallSites ();

        for ( int i = 0 ; i < s_count ; ++i )
          live.cursor [i] = stub_data [i].count;

        live.cur = { };
        live.on  = true;
      }

      else
      {
        SK_LOGi0 (L"Performance overlay: the CPU's phases are not timed: %hs", live.failed.c_str ());
        live.want = false;
      }
    }

    else
    {
      live.on = false;

      if (probe.state != 2)
        UninstallSites ();
    }
  }

  switch (probe.state)
  {
    case 1:
    {
      probe.groups.clear ();
      probe.items.clear  ();
      memset (probe.size_hist, 0, sizeof (probe.size_hist));
      memset (probe.ver_hist,  0, sizeof (probe.ver_hist));
      probe.uploads_seen = 0;

      LARGE_INTEGER qpc;
      QueryPerformanceCounter (&qpc);

      probe.qpc0        = qpc.QuadPart;
      probe.tsc0        = __rdtsc ();
      probe.frames_left = probe.asked;
      probe.state       = 2;

      // From 0, the overlay's reading too
      for ( int i = 0 ; i < s_count ; ++i )
      {
        stub_data [i].count = 0;
        live.cursor [i]     = 0;
      }

      InstallSites  ();
      InstallUpload ();

      calls_count = 0;
      recording   = true;
    } break;

    case 2:
      if (--probe.frames_left <= 0)
      {
        recording = false;

        for ( int i = 0 ; i < s_count ; ++i )
          probe.end_count [i] = stub_data [i].count;

        UninstallUpload ();

        if (! live.on)
          UninstallSites ();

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
}

// Unloading: the game's code goes back (the stubs stay, for any thread still in one)
void
SK_FAR_FrameProbe_Shutdown (void)
{
  recording = false;

  UninstallUpload ();
  UninstallSites  ();

  probe.state = 0;
  live.on     = false;
  live.want   = false;
}

// The performance overlay: the stubs in while it is on (2021+ code); false and why if they cannot be
bool
SK_FAR_FrameProbe_SetLive (bool on, std::string* why)
{
  if (on && game_state.is2017 ())
  {
    if (why != nullptr) *why = "2021+ code only";
    return false;
  }

  if (on && ! FindSites ())
  {
    if (why != nullptr) *why = found.failed;
    return false;
  }

  live.want = on;

  return true;
}

// Are the stubs in for the overlay; else why not, if they could not go in
bool
SK_FAR_FrameProbe_Live (std::string* why)
{
  if (why != nullptr)
    *why = live.failed;

  return live.on;
}

// At the end of each frame, on the render thread (perf_overlay.cpp): the new entries go to the
//   frame since the last flush; a new flush ends the frame before it, which goes to the overlay
//     with the present's time (present_ticks, of the frame that ends).  asleep_ticks: how long the
//       render thread did not run since the last call
void
SK_FAR_FrameProbe_LiveFrame (uint64_t frame, uint64_t present_ticks, uint64_t asleep_ticks, double ticks_per_us)
{
  if (! live.on)
    return;

  // Each stub's entries since the last read (all written: the threads that write them wait now)
  auto take = [&](int site, auto&& fn)
  {
    if (found.addr [site] == nullptr)
      return;

    const auto&    d     = stub_data [site];
    const uint64_t count = *reinterpret_cast <const volatile uint64_t *> (&d.count);
    uint64_t&      cur   = live.cursor [site];

    if (count < cur)
      cur = 0;

    if (count - cur > ring)
      cur = count - ring;

    for ( ; cur < count ; ++cur )
      fn (d.entries [cur & (ring - 1)]);
  };

  uint64_t start  = 0,
           flush  = 0;
  int      starts = 0;

  take (s_flush, [&](const entry_s& e) { start = e.t0; flush = e.t1 - e.t0; ++starts; });

  auto& cur = live.cur;

  if (starts > 0)
  {
    // One new frame: the one before it is done
    if (starts == 1 && cur.valid && start > cur.t0 && ticks_per_us > 0.0)
    {
      const double to_ms = 1.0 / (ticks_per_us * 1000.0);

      auto ms = [&](uint64_t ticks) { return static_cast <float> (static_cast <double> (ticks) * to_ms); };

      far_perf_cpu_s r;

      r.frame  = cur.frame;
      r.period = ms (start - cur.t0);
      r.probed = true;

      r.phase [far_cpu_uploads]     = ms (cur.flush);
      r.phase [far_cpu_logic]       = cur.job_a > cur.update ? ms (cur.job_a - cur.update) : 0.0f;
      r.phase [far_cpu_update]      = ms (cur.update);
      r.phase [far_cpu_draw_wait]   = cur.jobs  > cur.job_a  ? ms (cur.jobs  - cur.job_a)  : 0.0f;
      r.phase [far_cpu_render_jobs] = ms (cur.endjobs);

      float rest = r.period;

      for ( int i = 0 ; i < far_cpu_present ; ++i )
        rest -= r.phase [i];

      r.phase [far_cpu_present] = std::clamp (ms (present_ticks), 0.0f, std::max (rest, 0.0f));
      r.phase [far_cpu_other]   = std::max (rest - r.phase [far_cpu_present], 0.0f);

      r.draws = ms (cur.job_b);
      r.area  = ms (cur.area);
      r.wait  = ms (cur.wait);

      SK_FAR_PerfOverlay_AddCPU (r);
    }

    cur       = { };
    cur.frame = frame;
    cur.t0    = start;
    cur.flush = flush;
    cur.valid = true;
  }

  auto add = [&](int site, uint64_t& field)
  {
    take (site, [&](const entry_s& e) { if (cur.valid && e.t0 >= cur.t0) field += e.t1 - e.t0; });
  };

  add (s_jobs,    cur.jobs);
  add (s_job_a,   cur.job_a);
  add (s_job_b,   cur.job_b);
  add (s_logic,   cur.logic);
  add (s_update,  cur.update);
  add (s_endjobs, cur.endjobs);
  add (s_layout,  cur.area);
  add (s_queued,  cur.area);
  add (s_at_once, cur.area);
  add (s_rooms,   cur.area);

  // The render thread sleeps while the game logic and the draw calls run (cur.jobs); the rest of its
  //   sleep is a wait for the GPU, V-Sync or a limit (and short ones: locks, the render jobs' ends)
  if (starts > 0)
    cur.wait = asleep_ticks > cur.jobs ? asleep_ticks - cur.jobs : 0;
  else
    cur.wait += asleep_ticks;
}

// FAR's hooks: is the probe recording (any thread)
bool
SK_FAR_FrameProbe_Recording (void)
{
  return recording.load (std::memory_order_relaxed);
}

// FAR's hooks: does it hash the data of large creations
bool
SK_FAR_FrameProbe_Hashing (void)
{
  return hashing && recording.load (std::memory_order_relaxed);
}

// FAR's hooks: one timed call (any thread)
void
SK_FAR_FrameProbe_Call (const far_probe_call_s& call)
{
  if (calls == nullptr || ! recording.load (std::memory_order_relaxed))
    return;

  const uint64_t i = calls_count.fetch_add (1, std::memory_order_relaxed);

  if (i >= call_cap)
    return;

  auto& c = calls [i];

  c.t0     = call.t0;
  c.t1     = call.t1;
  c.bytes  = call.bytes;
  c.tid    = GetCurrentThreadId ();
  c.kind   = call.kind;
  c.usage  = call.usage;
  c.bind   = call.bind;
  c.width  = call.width;
  c.height = call.height;
  c.format = call.format;
  c.init   = call.init;

  strncpy_s (c.name, call.name != nullptr ? call.name : "", _TRUNCATE);

  c.hash   = call.hash;
  c.reused = call.reused;
}
