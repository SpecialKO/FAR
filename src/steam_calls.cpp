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
// NieR:Automata - Ask Steam in the Background (part of the FAR plug-in)
//
//   Once or twice a frame the render thread asks the Steam client for the time on Steam's servers
//     (exe+273130, Steam's 2026 build: SteamInternal_ContextInit ()->SteamUtils ()->GetServerRealTime (),
//       kept at exe+177FD78) and, while the game watches the login, whether the user is logged on
//         (SteamUser ()->BLoggedOn ()).  Each call goes through the Steam client's pipe and takes its
//           lock; every 6 s the lock is held elsewhere (by no thread of the game's: the Steam client's
//             side) and the render thread waits 3 to 11 ms: at 190 FPS frames of 9 to 17 ms.  In the
//               other frames the calls took 1 to 2 % of the render thread's time.
//
//   The game needs neither each frame.  The time stamps its online events in rings of 8
//     (exe+27250f, exe+272c38), and it only ever subtracts two of them: 5-minute cooldowns
//       (now - then >= 300, exe+2754ee and exe+2766dc) and a timer (exe+273637).  The login check only
//         sets the game's network error flag (exe+7a5ee0 -> exe+13FD7B4), as its online requests do
//           themselves when Steam fails them.  And the Steam client counts its own server time from
//             the PC's clock, with an offset it gets at login.
//
//   So FAR asks Steam once, on a thread of its own, then counts the seconds itself from the PC's
//     clock (published at each second), and asks again once an hour; at a new answer the time
//       never steps back a second or two (the game's subtractions are unsigned).  The render thread
//         never asks: at those two places the call [rip+x] to SteamInternal_ContextInit reads a
//           pointer of FAR's instead, to code that returns a context of FAR's whose SteamUtils and
//             SteamUser are two functions that return FAR's answers.  Each place changes by its
//               4-byte offset, in one atomic store, and FAR's code and context are in memory FAR
//                 never frees: a reload never leaves the game in code that is gone.
//
//   The game shuts Steam down only when it quits (exe+75e700: start, the main loop, then exe+75eb00
//     shuts everything down): the destructor of its Steam API object (exe+26ced0) calls
//       SteamAPI_Shutdown.  FAR's hook on it stops FAR's thread first and gives the game its own
//         calls back.  The login check the game makes once at start (exe+27318e) stays the game's.
//
//   Only Steam's 2026 builds ask this way (2017 and 2021 ask differently; the Store build has no
//     Steam).  FAR.Debug steam: FAR's asks, how long Steam took, the time FAR counts and the game's.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Steam"
#endif

#include "patching.h"

bool __FAR_SteamInBackground = far_framerate_defaults.steam_in_background; // FAR.SteamInBackground

namespace
{
  // exe+273130 to +A2, whole: rip-relative operands and calls are wildcards
  constexpr const char* tick_pattern =
    "48 83 EC 28 48 83 3D ?? ?? ?? ?? 00 0F 84 5B 01 00 00 48 89 5C 24 30 48 8D 0D ?? ?? ?? ?? 48 89 "
    "74 24 38 FF 15 ?? ?? ?? ?? 48 8B 48 18 48 8B 01 FF 50 18 48 8B 1D ?? ?? ?? ?? 48 8B CB 89 05 ?? "
    "?? ?? ?? E8 ?? ?? ?? ?? 8B 4B 44 83 E9 01 74 07 83 F9 01 74 32 EB 5C 48 8D 0D ?? ?? ?? ?? FF 15 "
    "?? ?? ?? ?? 48 8B 48 08 48 8B 01 FF 50 08 84 C0 75 0E E8 ?? ?? ?? ?? C7 43 44 03 00 00 00 EB 33 "
    "C7 43 44 02 00 00 00 48 8D 0D ?? ?? ?? ?? FF 15 ?? ?? ?? ?? 48 8B 48 08 48 8B 01 FF 50 08 84 C0 "
    "75 11";

  // exe+26ced0: the destructor of the game's Steam API object, which calls SteamAPI_Shutdown (+1F)
  constexpr const char* dtor_pattern =
    "48 89 5C 24 08 57 48 83 EC 20 83 79 28 00 48 8D 05 ?? ?? ?? ?? 48 89 01 8B FA 48 8B D9 74 06 FF 15";

  // In exe+273130.  call [rip+x] is FF 15 x: x at +2, the call ends at +6
  constexpr ptrdiff_t object_at  = 0x04; // cmp qword [the game's Steam object], 0: x at +3, ends at +8
  constexpr ptrdiff_t init_at    = 0x17; // lea rcx, [the context's init data]: x at +3, ends at +7
  constexpr ptrdiff_t time_call  = 0x23; // -> mov rcx, [rax+18h] | mov rax, [rcx] | call [rax+18h]
  constexpr ptrdiff_t start_call = 0x5E; // -> [rax+8], [rax+8] (once, at start: the game's)
  constexpr ptrdiff_t logon_call = 0x8E; // -> [rax+8], [rax+8] (each frame while logged on)
  constexpr ptrdiff_t dtor_call  = 0x1F; // in exe+26ced0: call [SteamAPI_Shutdown]

  // FAR's code and context, near the game's code (rip-relative), never freed
  struct fake_s
  {
    uint8_t           code [48];          // FAR's ContextInit, GetServerRealTime, BLoggedOn
    void*             context_init;       // what the game's two calls read: FAR's ContextInit
    void*             utils_vtable [4];   // [3]: GetServerRealTime
    void*             user_vtable  [2];   // [1]: BLoggedOn
    void*             utils;              // the objects: their vtable, nothing else
    void*             user;
    void*             context      [4];   // [1]: SteamUser, [3]: SteamUtils
    volatile uint32_t server_time;        // FAR's latest answers
    volatile uint32_t logged_on;
  };

  struct
  {
    bool      searched  = false;
    uint8_t*  tick      = nullptr;  // exe+273130
    uint8_t*  dtor      = nullptr;  // exe+26ced0
    void**    object    = nullptr;  // the game's Steam object (null: none)
    void*     init      = nullptr;  // SteamInternal_ContextInit's argument
    void**    import    = nullptr;  // SteamInternal_ContextInit's import
    int32_t   disp [2]  = { };      // the game's offsets at time_call and logon_call
    fake_s*   fake      = nullptr;
    bool      installed = false;
  } site;

  using ContextInit_pfn = uint8_t* (__cdecl *)(void* init);
  using Dtor_pfn        = void*    (__fastcall *)(void* self, unsigned int flags);

  Dtor_pfn Dtor_Original = nullptr;

  HANDLE        thread     = nullptr;
  HANDLE        stop       = nullptr;
  std::mutex    asking;               // held while FAR is in Steam
  volatile bool steam_gone = false;   // the game shut Steam down: it is quitting

  constexpr LONGLONG resync_s = 60 * 60; // how often FAR asks Steam again
  constexpr LONGLONG retry_s  = 10;      // after Steam did not answer

  // Steam's time at a moment of the PC's clock; FAR's thread only
  uint32_t                anchor_time = 0;
  LONGLONG                anchor_qpc  = 0;
  std::atomic <LONGLONG>  next_ask    { 0 };     // QPC; 0: now (FAR.Debug steam ask)
  std::atomic <bool>      answered    { false }; // Steam answered once: the game can read FAR's
  std::atomic <int32_t>   last_drift  { 0 };     // Steam's time less FAR's count at the last ask (s)

  // How long Steam takes to answer (FAR.Debug steam), in QPC ticks
  std::atomic <uint64_t> asks { 0 }, ask_ticks { 0 }, ask_max { 0 };

  const double qpc_ms = []
  {
    LARGE_INTEGER freq;
    QueryPerformanceFrequency (&freq);

    return 1000.0 / static_cast <double> (freq.QuadPart);
  }();

  uint8_t*
  RipTarget (uint8_t* instr, ptrdiff_t disp_at, ptrdiff_t end)
  {
    return instr + end + *reinterpret_cast <const int32_t *> (instr + disp_at);
  }

  int32_t
  DispTo (uint8_t* end, const void* target)
  {
    return static_cast <int32_t> (reinterpret_cast <intptr_t> (target) - reinterpret_cast <intptr_t> (end));
  }

  // The import slot the game's code calls through for dll!fn
  void**
  ImportSlot (const char* dll, const char* fn)
  {
    auto* base = reinterpret_cast <uint8_t *> (GetModuleHandleW (nullptr));
    auto* dos  = reinterpret_cast <IMAGE_DOS_HEADER *>   (base);
    auto* nt   = reinterpret_cast <IMAGE_NT_HEADERS64 *> (base + dos->e_lfanew);

    const IMAGE_DATA_DIRECTORY& dir =
      nt->OptionalHeader.DataDirectory [IMAGE_DIRECTORY_ENTRY_IMPORT];

    if (dir.VirtualAddress == 0)
      return nullptr;

    for ( auto* imp = reinterpret_cast <IMAGE_IMPORT_DESCRIPTOR *> (base + dir.VirtualAddress) ;
                imp->Name != 0 ; ++imp )
    {
      if (_stricmp (reinterpret_cast <const char *> (base + imp->Name), dll) != 0 || imp->OriginalFirstThunk == 0)
        continue;

      auto* names = reinterpret_cast <IMAGE_THUNK_DATA64 *> (base + imp->OriginalFirstThunk);
      auto* slots = reinterpret_cast <void **>              (base + imp->FirstThunk);

      for ( size_t i = 0 ; names [i].u1.AddressOfData != 0 ; ++i )
      {
        if (IMAGE_SNAP_BY_ORDINAL64 (names [i].u1.Ordinal))
          continue;

        auto* by_name = reinterpret_cast <IMAGE_IMPORT_BY_NAME *> (base + names [i].u1.AddressOfData);

        if (strcmp (reinterpret_cast <const char *> (by_name->Name), fn) == 0)
          return &slots [i];
      }
    }

    return nullptr;
  }

  // FAR's three functions, each a rip-relative load and a ret
  void
  WriteFakeCode (fake_s* f)
  {
    uint8_t* p = f->code;

    auto rip_op = [&](std::initializer_list <uint8_t> op, const void* target)
    {
      uint8_t* start = p;

      for (uint8_t b : op)
        *p++ = b;

      const int32_t disp = DispTo (p + 4, target);
      memcpy (p, &disp, 4); p += 4;
      *p++ = 0xC3; // ret

      return start;
    };

    // lea rax, [context] | mov eax, [server_time] | movzx eax, byte [logged_on]
    f->context_init      = rip_op ({ 0x48, 0x8D, 0x05 }, f->context);
    f->utils_vtable [3]  = rip_op ({ 0x8B, 0x05 },       const_cast <uint32_t *> (&f->server_time));
    f->user_vtable  [1]  = rip_op ({ 0x0F, 0xB6, 0x05 }, const_cast <uint32_t *> (&f->logged_on));

    f->utils       = f->utils_vtable;
    f->user        = f->user_vtable;
    f->context [1] = &f->user;  // +08h: SteamUser
    f->context [3] = &f->utils; // +18h: SteamUtils

    FlushInstructionCache (GetCurrentProcess (), f->code, sizeof (f->code));
  }

  LONGLONG
  QPC (void)
  {
    LARGE_INTEGER now;
    QueryPerformanceCounter (&now);

    return now.QuadPart;
  }

  const LONGLONG qpc_freq = []
  {
    LARGE_INTEGER freq;
    QueryPerformanceFrequency (&freq);

    return freq.QuadPart;
  }();

  // Steam's time as FAR counts it: the last answer, plus the whole seconds since
  uint32_t
  Count (LONGLONG now)
  {
    return anchor_time + static_cast <uint32_t> ((now - anchor_qpc) / qpc_freq);
  }

  // Asks Steam (FAR's thread only): true if it answered
  bool
  Ask (void)
  {
    std::scoped_lock <std::mutex> lock (asking);

    if (steam_gone || *site.object == nullptr)
      return false;

    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter (&t0);

    const uint8_t* context =
      reinterpret_cast <ContextInit_pfn> (*site.import) (site.init);

    if (context == nullptr)
      return false;

    void* user  = *reinterpret_cast <void * const *> (context + 0x08);
    void* utils = *reinterpret_cast <void * const *> (context + 0x18);

    if (user == nullptr || utils == nullptr)
      return false;

    void* const* user_vt  = *reinterpret_cast <void * const * const *> (user);
    void* const* utils_vt = *reinterpret_cast <void * const * const *> (utils);

    const uint32_t time = reinterpret_cast <uint32_t (__fastcall *)(void *)> (utils_vt [3]) (utils);
    const bool     on   = reinterpret_cast <bool     (__fastcall *)(void *)> (user_vt  [1]) (user);

    QueryPerformanceCounter (&t1);

    if (answered)
      last_drift = static_cast <int32_t> (time - Count (t1.QuadPart));

    anchor_time = time;
    anchor_qpc  = t1.QuadPart;

    site.fake->logged_on = on ? 1 : 0;

    const uint64_t ticks = static_cast <uint64_t> (t1.QuadPart - t0.QuadPart);

    asks.fetch_add      (1,     std::memory_order_relaxed);
    ask_ticks.fetch_add (ticks, std::memory_order_relaxed);

    if (ticks > ask_max.load (std::memory_order_relaxed))
      ask_max.store (ticks, std::memory_order_relaxed);

    return true;
  }

  // Publishes the time FAR counts (never back); the ms to the next whole second
  DWORD
  Publish (void)
  {
    const LONGLONG now  = QPC ();
    const uint32_t time = Count (now);

    // Steam's own time a second or two behind FAR's count: FAR's holds until it catches up (the
    //   game's subtractions are unsigned).  Further back (the PC's clock set back): Steam's
    const int32_t ahead = static_cast <int32_t> (time - site.fake->server_time);

    if (ahead > 0 || ahead < -2 || (! answered))
      site.fake->server_time = time;

    const LONGLONG into = (now - anchor_qpc) % qpc_freq;

    return static_cast <DWORD> ((qpc_freq - into) * 1000 / qpc_freq) + 1;
  }

  // Asks Steam at start and once an hour; between, counts its seconds
  DWORD
  WINAPI
  AskThread (LPVOID)
  {
    for (;;)
    {
      if (QPC () >= next_ask)
      {
        const bool ok = Ask ();

        next_ask = QPC () + qpc_freq * (ok ? resync_s : retry_s);

        if (ok && (! answered))
        {
          Publish ();
          answered = true;
        }
      }

      const DWORD wait = answered ? Publish () : static_cast <DWORD> (retry_s * 1000);

      if (WaitForSingleObject (stop, wait) != WAIT_TIMEOUT)
        break;
    }

    return 0;
  }

  void
  StopThread (void)
  {
    if (thread == nullptr)
      return;

    SetEvent            (stop);
    WaitForSingleObject (thread, 5000);
    CloseHandle         (thread);
    ResetEvent          (stop);

    thread = nullptr;
  }

  // The game's calls back (the render thread, or the destructor's)
  void
  Uninstall (void)
  {
    if (! site.installed)
      return;

    StoreDisp (site.tick + time_call  + 2, site.disp [0]);
    StoreDisp (site.tick + logon_call + 2, site.disp [1]);

    site.installed = false;

    SK_LOGi0 (L"Ask Steam in the Background: off");
  }

  // The game is quitting: FAR stops asking before Steam shuts down
  void*
  __fastcall
  Dtor_Detour (void* self, unsigned int flags)
  {
    {
      std::scoped_lock <std::mutex> lock (asking);

      steam_gone = true;
    }

    Uninstall  ();
    StopThread ();

    SK_LOGi0 (L"The game shuts Steam down: FAR no longer asks it");

    return Dtor_Original (self, flags);
  }

  bool
  Find (void)
  {
    if (site.searched)
      return site.fake != nullptr;

    site.searched = true;

    if (game_state.is2017 ())
      return false;

    patch_site_s tick { "Steam each frame",      tick_pattern, 0 };
    patch_site_s dtor { "Steam API destructor",  dtor_pattern, 0 };

    if (! (FindSite (tick) && FindSite (dtor)))
    {
      SK_LOGi0 (L"The game's Steam calls were not found: no Ask Steam in the Background");
      return false;
    }

    void** init_import     = ImportSlot ("steam_api64.dll", "SteamInternal_ContextInit");
    void** shutdown_import = ImportSlot ("steam_api64.dll", "SteamAPI_Shutdown");

    uint8_t* t = tick.addr;

    // The calls are the imports', all three the same; the destructor calls SteamAPI_Shutdown
    const bool agree =
      init_import     != nullptr                                                   &&
      shutdown_import != nullptr                                                   &&
      RipTarget (t + time_call,  2, 6) == reinterpret_cast <uint8_t *> (init_import) &&
      RipTarget (t + start_call, 2, 6) == reinterpret_cast <uint8_t *> (init_import) &&
      RipTarget (t + logon_call, 2, 6) == reinterpret_cast <uint8_t *> (init_import) &&
      RipTarget (dtor.addr + dtor_call, 2, 6) == reinterpret_cast <uint8_t *> (shutdown_import);

    if (! agree)
    {
      SK_LOGi0 (L"The game's Steam calls are not SteamAPI's: no Ask Steam in the Background");
      return false;
    }

    site.tick   = t;
    site.dtor   = dtor.addr;
    site.object = reinterpret_cast <void **> (RipTarget (t + object_at, 3, 8));
    site.init   = RipTarget (t + init_at, 3, 7);
    site.import = init_import;

    memcpy (&site.disp [0], t + time_call  + 2, 4);
    memcpy (&site.disp [1], t + logon_call + 2, 4);

    // Both offsets change in one store each
    for ( ptrdiff_t at : { time_call, logon_call } )
    {
      const uintptr_t a = reinterpret_cast <uintptr_t> (t + at + 2);

      if (! ((a & 7) <= 4 || (a & 15) <= 12))
      {
        SK_LOGi0 (L"The game's Steam calls can not be changed in one store: no Ask Steam in the Background");
        return false;
      }
    }

    auto* fake = reinterpret_cast <fake_s *> (AllocNear (reinterpret_cast <uintptr_t> (t), 4096));

    if (fake == nullptr)
      return false;

    WriteFakeCode (fake);

    stop = CreateEventW (nullptr, TRUE, FALSE, nullptr);

    if ( MH_OK != SK_CreateFuncHook ( L"NieR:Automata Steam API Destructor", dtor.addr, Dtor_Detour,
                                        static_cast_p2p <void> (&Dtor_Original) ) ||
         MH_OK != SK_EnableHook (dtor.addr) )
    {
      SK_LOGi0 (L"The game's Steam API destructor could not be hooked: no Ask Steam in the Background");
      return false;
    }

    site.fake = fake;

    SK_LOGi0 ( L"Steam: the game's object @ %p, context init data @ %p, FAR's answers @ %p",
                 site.object, site.init, &fake->server_time );

    return true;
  }
}

// The checkbox: the build asks Steam this way
bool
SK_FAR_SteamCalls_Found (void)
{
  return Find ();
}

// At the end of each frame, on the render thread: the game's frame (and its Steam calls) are done
void
SK_FAR_SteamCalls_EndFrame (void)
{
  if (! Find () || steam_gone)
    return;

  if (__FAR_SteamInBackground == site.installed)
    return;

  if (__FAR_SteamInBackground)
  {
    // FAR's thread asks Steam; once it has answered, the game reads FAR's answers
    if (thread == nullptr)
      thread = SK_Thread_CreateEx (AskThread, L"[FAR] Ask Steam");

    if (thread == nullptr || (! answered))
      return;

    StoreDisp (site.tick + time_call  + 2, DispTo (site.tick + time_call  + 6, &site.fake->context_init));
    StoreDisp (site.tick + logon_call + 2, DispTo (site.tick + logon_call + 6, &site.fake->context_init));

    site.installed = true;

    SK_LOGi0 (L"Ask Steam in the Background: on");
  }

  else
  {
    Uninstall  ();
    StopThread ();
  }
}

// Before a reload: the game's calls back, FAR's thread gone (FAR's code stays: a frame may be in it)
void
SK_FAR_SteamCalls_Shutdown (void)
{
  if (site.fake == nullptr)
    return;

  Uninstall  ();
  StopThread ();
}

// FAR.Debug steam [reset|ask]: reset the counts, or ask Steam again within a second
std::string
SK_FAR_SteamCalls_Status (const std::string& what)
{
  if (! Find ())
    return "Ask Steam in the Background: the game's Steam calls are not in this build";

  if (what == "ask")
    next_ask = 0;

  const uint64_t n       = asks.load ();
  const double   ms      = static_cast <double> (ask_ticks.load ()) * qpc_ms;
  const double   next_in = static_cast <double> (next_ask.load () - QPC ()) / static_cast <double> (qpc_freq);

  std::string status =
    std::format ( "Ask Steam in the Background {}{}: Steam asked {} time(s), {:.3f} ms each, longest {:.2f} ms; "
                  "next in {:.0f} s; at the last ask Steam's time was {} s from FAR's count; "
                  "the time {} (the game's {}), logged on {}",
                    site.installed ? "on" : "off", steam_gone ? " (Steam shut down)" : "",
                    n, n != 0 ? ms / static_cast <double> (n) : 0.0,
                    static_cast <double> (ask_max.load ()) * qpc_ms,
                    std::max (next_in, 0.0), last_drift.load (),
                    static_cast <uint32_t> (site.fake->server_time),
                    *reinterpret_cast <const uint32_t *> (site.tick + 0x3D + 6 +
                      *reinterpret_cast <const int32_t *> (site.tick + 0x3D + 2)),
                    site.fake->logged_on != 0 ? "yes" : "no" );

  if (what == "reset")
  {
    asks = 0; ask_ticks = 0; ask_max = 0;
  }

  return status;
}
