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
// NieR:Automata - what failed when the game's graphics do not start (part of the FAR plug-in)
//
//   Every failure in the game's graphics start-up (exe+772750, Steam's 2026 build) ends in one
//     message box: "ERROR : Graphic::Startup() FAILED. No Graphic Memory" (exe+77350B: lea rcx,
//       <text> | call exe+26B960, a printf to MessageBoxA).  About 16 checks lead there: the device
//         setup (exe+7738E0: memory pools, then the DXGI factory, the display list, the D3D11
//           device, the swap chain and its back buffer) and, after it, the game's render targets
//             and buffers.  Memory is rarely the cause: on 2026-12-21 a game copy failed with 14 GB
//               of commit and 16 GB of video memory free, as it had made its D3D11 device before
//                 Special K hooked D3D11CreateDevice (a start-up race, see below).
//
//   FAR watches the start-up at three places, and shows what it saw instead of the game's text:
//
//     * the device setup's result: the call to exe+7738E0 goes through FAR's code, which keeps eax
//     * the game's D3D11CreateDevice: its import slot leads to FAR's code, which keeps the
//         function's first 8 bytes (a jump there is a hook, Special K's) and goes on to it.  When
//           it is not hooked yet, FAR waits for the hook, for at most 100 ms: Special K's DXGI
//             start-up on another thread lets the game's factory call through a few ms before it
//               hooks D3D11CreateDevice, and the game's main thread, held with it while NvAPI loads,
//                 got there first in 4 of 5 starts of a game copy on 2026-12-21 (each then waited
//                   15 to 16 ms, and started).  [FAR.Debug] WaitForD3D11Hook=false turns the wait off
//     * the swap chain setup's failure exit (exe+25EAF4), which each failed call there jumps to
//         with its HRESULT in eax (CreateSwapChainForHwnd, SetFullscreenState, ResizeTarget,
//           GetBuffer, ResizeBuffers, the back buffer's views): FAR's code keeps eax
//
//   The message call's offset leads to FAR's code, which leaves the other text that call shows
//     (exe+773502, the shaders') to the game.  Each place changes in one atomic store (a 4-byte
//       offset, the 8-byte import slot, or 5 bytes within one aligned 16-byte block), as the game's
//         main thread may be in its start-up while FAR starts.  A place FAR can not change that way
//           is left alone, and the others still watched.  FAR's code and records are in memory it
//             never frees.
//
//   [FAR.Debug] TestStartupError=true in FAR.ini makes the swap chain setup fail on purpose after
//     its SetFullscreenState (the js there becomes a jns), to see the message.
//
//   FAR also keeps one of these failures from happening: the swap chain setup's ResizeBuffers, right
//     after the swap chain is made, with E_INVALIDARG (a tester's start on 2026-12-25).  Special K
//       makes the game's swap chain with the tearing flag (and with the latency waitable object's,
//         when that is on), the game resizes it with its own flags, and DXGI refuses a resize that
//           adds or removes either.  Special K's ResizeBuffers hook puts them back, but it is enabled
//             only as Special K's start-up ends, and the game was 5 to 13 ms ahead of that.  FAR
//               makes the game's call pass the flags its swap chain has, so it no longer matters
//                 which comes first.  [FAR.Debug] KeepSwapChainFlags=false turns this off
//

#include <SpecialK/stdafx.h>

#include "game.h"
#include "sk_api.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Start "
#endif

#include "patching.h"

#include <string>

namespace
{
  constexpr const char* graphics_text =
    "ERROR : Graphic::Startup() FAILED.\nNo Graphic Memory";

  // What FAR saw, written by its code in the game's start-up
  struct records_s
  {
    // Pointers that FAR's code reads (call/jmp [rip+x])
    void*             setup_original;      // exe+7738E0
    void*             device_original;     // what the game's D3D11CreateDevice import slot held
    void*             device_check;        // DeviceCalled (FAR's C code)

    volatile uint8_t  setup_done;          // the device setup returned ...
    volatile uint8_t  device_called;       // the game called D3D11CreateDevice ...
    volatile uint8_t  swap_chain_failed;   // the swap chain setup failed ...
    volatile uint8_t  test;                // [FAR.Debug] TestStartupError
    volatile int32_t  setup_result;        // ... with this (0: failed)
    volatile int32_t  swap_chain_hr;       // ... with this in eax
    volatile uint8_t  device_hooked;       // ... hooked (by Special K) at that moment
    volatile uint8_t  device_hooked_later; // ... hooked once FAR had waited
    volatile uint16_t device_wait_ms;      // ... how long FAR waited for the hook
    volatile uint64_t device_head;         // ... its first 8 bytes at the call
  };

  // Where FAR's code goes in the block next to the game (AllocNear)
  constexpr size_t setup_code   = 0x100;
  constexpr size_t device_code  = 0x140;
  constexpr size_t swap_code    = 0x180;
  constexpr size_t message_code = 0x1C0;
  constexpr size_t unwind_at    = 0x200; // two UNWIND_INFOs, 0x20 apart
  constexpr size_t function_at  = 0x240; // two RUNTIME_FUNCTIONs

  struct
  {
    uint8_t*   message_call  = nullptr; // call exe+26B960 (E8 rel32), shared by the two texts
    uint8_t*   message_fn    = nullptr; // exe+26B960
    uint8_t*   text          = nullptr; // graphics_text in the exe
    uint8_t*   setup_call    = nullptr; // call exe+7738E0 (E8 rel32)
    void**     device_slot   = nullptr; // the game's import slot of d3d11!D3D11CreateDevice
    uint8_t*   swap_exit     = nullptr; // exe+25EAF4: test rbx,rbx | je short
    uint8_t*   fullscreen_js = nullptr; // js after SetFullscreenState (0F 88 rel32)
    records_s* rec           = nullptr;
    bool       installed     = false;
    bool       wait_for_hook = true;    // [FAR.Debug] WaitForD3D11Hook (default on)
  } site;

  uint8_t*
  RipTarget (uint8_t* instr, ptrdiff_t disp_at, ptrdiff_t end)
  {
    return instr + end + *reinterpret_cast <const int32_t *> (instr + disp_at);
  }

  int32_t
  DispTo (uint8_t* end, const volatile void* target)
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

  // A 4-byte offset StoreDisp can change in one store
  bool
  OneStore (const uint8_t* at)
  {
    const uintptr_t a = reinterpret_cast <uintptr_t> (at);

    return (a & 7) <= 4 || (a & 15) <= 12;
  }

  // Up to 16 bytes within one aligned 16-byte block, in one atomic store
  bool
  StoreBytes (uint8_t* at, const uint8_t* bytes, size_t len)
  {
    const uintptr_t a = reinterpret_cast <uintptr_t> (at);

    if ((a & 15) + len > 16)
      return false;

    DWORD old = 0;

    if (! VirtualProtect (reinterpret_cast <void *> (a & ~uintptr_t { 15 }), 16, PAGE_EXECUTE_READWRITE, &old))
      return false;

    volatile LONG64* q = reinterpret_cast <volatile LONG64 *> (a & ~uintptr_t { 15 });

    for (;;)
    {
      LONG64 was [2] = { q [0], q [1] };
      LONG64 now [2] = { was [0], was [1] };
      memcpy (reinterpret_cast <uint8_t *> (now) + (a & 15), bytes, len);

      if (_InterlockedCompareExchange128 (q, now [1], now [0], was) != 0)
        break;
    }

    VirtualProtect (reinterpret_cast <void *> (a & ~uintptr_t { 15 }), 16, old, &old);
    FlushInstructionCache (GetCurrentProcess (), reinterpret_cast <void *> (a & ~uintptr_t { 15 }), 16);

    return true;
  }

  // D3D11CreateDevice as the game calls it: hooked, or not
  bool
  LooksHooked (const void* fn)
  {
    // The slot led out of d3d11.dll: an import hook
    HMODULE hOwner = nullptr;

    if ( GetModuleHandleExW ( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                static_cast <LPCWSTR> (fn), &hOwner ) &&
         hOwner != GetModuleHandleW (L"d3d11.dll") )
      return true;

    const auto* head = static_cast <const volatile uint8_t *> (fn);

    return head [0] == 0xE9                          || // jmp rel32 (MinHook)
         ( head [0] == 0xFF && head [1] == 0x25 )    || // jmp [rip+x]
         ( head [0] == 0x48 && head [1] == 0xB8 );      // mov rax, imm64 (| jmp rax)
  }

  // From FAR's code before the game's D3D11CreateDevice (its arguments kept), the first call only.
  //   Special K's DXGI start-up on another thread sets the factory imports ~2 to 13 ms before it
  //     hooks D3D11CreateDevice, and a game thread let through in between makes its device
  //       unhooked: then FAR waits for the hook, for at most 100 ms (a Special K without a hook
  //         there costs one wait, once)
  void
  DeviceCalled (void* fn)
  {
    records_s& r = *site.rec;

    if (InterlockedExchange8 (reinterpret_cast <volatile char *> (&r.device_called), 1) != 0)
      return;

    memcpy (const_cast <uint64_t *> (&r.device_head), fn, 8);

    r.device_hooked = LooksHooked (fn) ? 1 : 0;

    if (r.device_hooked || ! site.wait_for_hook)
      return;

    const DWORD start = SK_timeGetTime ();

    while (! LooksHooked (fn) && SK_timeGetTime () - start < 100)
      Sleep (1);

    r.device_wait_ms      = static_cast <uint16_t> (SK_timeGetTime () - start);
    r.device_hooked_later = LooksHooked (fn) ? 1 : 0;
  }

  std::wstring
  DescribeHR (int32_t hr)
  {
    static const struct { uint32_t hr; const wchar_t* name; } known [] = {
      { 0x887A0001, L"DXGI_ERROR_INVALID_CALL"            },
      { 0x887A0002, L"DXGI_ERROR_NOT_FOUND"               },
      { 0x887A0004, L"DXGI_ERROR_UNSUPPORTED"             },
      { 0x887A0005, L"DXGI_ERROR_DEVICE_REMOVED"          },
      { 0x887A0006, L"DXGI_ERROR_DEVICE_HUNG"             },
      { 0x887A0007, L"DXGI_ERROR_DEVICE_RESET"            },
      { 0x887A0020, L"DXGI_ERROR_DRIVER_INTERNAL_ERROR"   },
      { 0x887A0022, L"DXGI_ERROR_NOT_CURRENTLY_AVAILABLE" },
      { 0x887A002B, L"DXGI_ERROR_ACCESS_DENIED"           },
      { 0x80070057, L"E_INVALIDARG"                       },
      { 0x8007000E, L"E_OUTOFMEMORY"                      },
      { 0x80004005, L"E_FAIL"                             },
      { 0x80004001, L"E_NOTIMPL"                          },
      { 0x80004002, L"E_NOINTERFACE"                      },
    };

    if (hr >= 0)
      return L"no error code (a call returned nothing, or an object was missing)";

    for (const auto& k : known)
    {
      if (k.hr == static_cast <uint32_t> (hr))
        return SK_FormatStringW (L"HRESULT 0x%08X, %ws", static_cast <uint32_t> (hr), k.name);
    }

    wchar_t* text = nullptr;

    FormatMessageW ( FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, static_cast <DWORD> (hr), 0, reinterpret_cast <wchar_t *> (&text), 0, nullptr );

    std::wstring desc =
      SK_FormatStringW (L"HRESULT 0x%08X", static_cast <uint32_t> (hr));

    if (text != nullptr)
    {
      std::wstring t (text);
      LocalFree (text);

      while (! t.empty () && (t.back () == L'\n' || t.back () == L'\r' || t.back () == L' ' || t.back () == L'.'))
        t.pop_back ();

      if (! t.empty ())
        desc += L", " + t;
    }

    return desc;
  }

  // What FAR saw, in a few lines (the message box and FAR.log)
  std::wstring
  Describe (const records_s& r, bool& race)
  {
    race = r.device_called && (! r.device_hooked) && (! r.device_hooked_later);

    std::wstring what;

    if (r.swap_chain_failed)
    {
      what =
        SK_FormatStringW ( L"setting up the swap chain (the window's picture buffers), after the "
                           L"Direct3D 11 device was made: %ws.", DescribeHR (r.swap_chain_hr).c_str () );
    }

    else if (r.setup_done && r.setup_result != 0)
    {
      what = L"one of the game's render targets or buffers, made after its graphics device was "
             L"set up (this one can be a lack of video memory).";
    }

    else if (r.setup_done)
    {
      what = r.device_called ? L"setting up the graphics device, after the Direct3D 11 device was made."
                             : L"setting up the graphics device, before the Direct3D 11 device was made "
                               L"(the DXGI factory, the display list or the adapter).";
    }

    else
      what = L"FAR did not see this part of the start-up.";

    return what;
  }

  std::wstring
  DeviceHookText (const records_s& r)
  {
    if (! r.device_called)
      return L"not seen";

    const auto* head = reinterpret_cast <const uint8_t *> (const_cast <const uint64_t *> (&r.device_head));

    std::wstring text =
      SK_FormatStringW ( L"%ws at the call (%p: %02X %02X %02X %02X %02X)",
                           r.device_hooked ? L"hooked" : L"NOT hooked",
                             r.device_original, head [0], head [1], head [2], head [3], head [4] );

    if (! r.device_hooked)
    {
      text += site.wait_for_hook ?
        SK_FormatStringW ( L", FAR waited %u ms: %ws", r.device_wait_ms,
                             r.device_hooked_later ? L"hooked then" : L"still not hooked" ) :
        std::wstring (L", FAR did not wait ([FAR.Debug] WaitForD3D11Hook=false)");
    }

    return text;
  }

  // In place of the game's "No Graphic Memory", on the game's main thread
  void
  __cdecl
  Message (const char* text, uintptr_t, uintptr_t, uintptr_t)
  {
    UNREFERENCED_PARAMETER (text);

    const records_s& r = *site.rec;

    bool race = false;

    const std::wstring what =
      Describe (r, race);

    std::wstring msg =
      L"NieR:Automata could not start its graphics.\n\n"
      L"What failed: " + what + L"\n\n";

    if (race)
    {
      msg += L"Special K had not hooked D3D11CreateDevice yet when the game made its Direct3D 11 "
             L"device: the game and Special K started their graphics at the same moment (a "
             L"start-up race).  Starting the game again normally works.\n\n";
    }

    msg += L"This is not a lack of memory: the game says \"No Graphic Memory\" for any failure in "
           L"its graphics start-up.  Special K's log (logs\\dxgi.log or logs\\SpecialK.log) and "
           L"FAR's (logs\\FAR.log) have more.";

    if (r.test)
      msg += L"\n\n(FAR made this failure on purpose: [FAR.Debug] TestStartupError in FAR.ini.)";

    dll_log->Log ( L"[FAR Start ]  The game's graphics start-up failed (its \"No Graphic Memory\"): %ws",
                     what.c_str () );
    dll_log->Log ( L"[FAR Start ]    device setup: %ws; D3D11CreateDevice: %ws; swap chain: %ws%ws",
                     r.setup_done ? (r.setup_result != 0 ? L"done" : L"failed") : L"not seen",
                       DeviceHookText (r).c_str (),
                         r.swap_chain_failed ? DescribeHR (r.swap_chain_hr).c_str () : L"no failure seen",
                           race ? L"; start-up race" : L"" );

    MessageBoxW ( nullptr, msg.c_str (), L"NieR:Automata - graphics start-up failed (FAR)",
                    MB_OK | MB_ICONERROR | MB_SETFOREGROUND );
  }

  // The places FAR watches (each may be missing; FAR watches the others)
  bool
  Find (void)
  {
    patch_site_s message { "Graphics start-up message",
                           "48 8D 0D ?? ?? ?? ?? EB 07 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 33 C0", 0 };
    patch_site_s setup   { "Graphics device setup",
                           "E8 ?? ?? ?? ?? 85 C0 0F 84 ?? ?? ?? ?? 41 BC 01 00 00 00", 0 };
    patch_site_s device  { "Graphics D3D11CreateDevice",
                           "FF 15 ?? ?? ?? ?? 49 8B 4D 00 48 89 8E ?? ?? ?? ?? 85 C0 0F 89", 0 };
    patch_site_s fs      { "Swap chain SetFullscreenState",
                           "45 33 C0 33 D2 FF 50 50 85 C0 0F 88", 10 };

    // The message is what all of this is for
    if (! FindSite (message))
      return false;

    uint8_t* lea = message.addr + 9; // lea rcx, <graphics_text>

    site.text         = RipTarget (lea, 3, 7);
    site.message_call = message.addr + 16;
    site.message_fn   = RipTarget (site.message_call, 1, 5);

    if ( memcmp (site.text, graphics_text, strlen (graphics_text) + 1) != 0 ||
         ! OneStore (site.message_call + 1) )
    {
      SK_LOGi0 (L"The game's graphics start-up message is not as expected, or can not be changed in one store: it stays");
      return false;
    }

    // The device setup, whose failure shows that text
    if (FindSite (setup) && RipTarget (setup.addr, 9, 13) == lea && OneStore (setup.addr + 1))
      site.setup_call = setup.addr;
    else
      SK_LOGi0 (L"The game's device setup is not watched");

    // D3D11CreateDevice, by the import slot the call reads (one aligned 8-byte pointer)
    void** slot =
      ImportSlot ("d3d11.dll", "D3D11CreateDevice");

    if (FindSite (device) && slot != nullptr && RipTarget (device.addr, 2, 6) == reinterpret_cast <uint8_t *> (slot))
      site.device_slot = slot;
    else
      SK_LOGi0 (L"The game's D3D11CreateDevice is not watched");

    // The swap chain's failure exit: the SetFullscreenState check's js leads there
    static constexpr uint8_t exit_head [] = { 0x48, 0x85, 0xDB, 0x74 }; // test rbx,rbx | je short

    if (FindSite (fs))
    {
      uint8_t* exit = RipTarget (fs.addr, 2, 6);

      if ( memcmp (exit, exit_head, sizeof (exit_head)) == 0 &&
           (reinterpret_cast <uintptr_t> (exit) & 15) + 5 <= 16 )
      {
        site.swap_exit     = exit;
        site.fullscreen_js = fs.addr;
      }
    }

    if (site.swap_exit == nullptr)
      SK_LOGi0 (L"The game's swap chain setup is not watched");

    auto* block =
      AllocNear (reinterpret_cast <uintptr_t> (site.message_call), 4096);

    if (block == nullptr)
      return false;

    site.rec = reinterpret_cast <records_s *> (block);
    site.rec->setup_original  = site.setup_call  != nullptr ? RipTarget (site.setup_call, 1, 5) : nullptr;
    site.rec->device_original = site.device_slot != nullptr ? *site.device_slot                 : nullptr;
    site.rec->device_check    = reinterpret_cast <void *> (&DeviceCalled);

    return true;
  }

  void
  WriteFarCode (uint8_t* block)
  {
    records_s* r = reinterpret_cast <records_s *> (block);

    emitter_s e;

    // The device setup, through FAR: sub rsp,28h | call [setup_original] | keep eax | add rsp,28h | ret
    e.p = block + setup_code;
    e.bytes ({ 0x48, 0x83, 0xEC, 0x28 });
    e.bytes ({ 0xFF, 0x15 });       e.rip (&r->setup_original);
    e.bytes ({ 0x89, 0x05 });       e.rip (&r->setup_result);
    e.bytes ({ 0xC6, 0x05 });       e.rip (&r->setup_done, 1); e.bytes ({ 0x01 });
    e.bytes ({ 0x48, 0x83, 0xC4, 0x28 });
    e.bytes ({ 0xC3 });
    const uint8_t* setup_end = e.p;

    // Before D3D11CreateDevice (the import slot leads here): keep the four argument registers,
    //   DeviceCalled (device_original), then on to the function; the game's stack arguments and
    //     return address stay as they were
    e.p = block + device_code;
    e.bytes ({ 0x51, 0x52, 0x41, 0x50, 0x41, 0x51 });  // push rcx | push rdx | push r8 | push r9
    e.bytes ({ 0x48, 0x83, 0xEC, 0x28 });              // sub  rsp, 28h
    e.bytes ({ 0x48, 0x8B, 0x0D }); e.rip (&r->device_original); // mov rcx, [device_original]
    e.bytes ({ 0xFF, 0x15 });       e.rip (&r->device_check);    // call [device_check]
    e.bytes ({ 0x48, 0x83, 0xC4, 0x28 });              // add  rsp, 28h
    e.bytes ({ 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59 });  // pop r9 | pop r8 | pop rdx | pop rcx
    e.bytes ({ 0xFF, 0x25 });       e.rip (&r->device_original); // jmp [device_original]
    const uint8_t* device_end = e.p;

    // The swap chain's failure exit: keep eax, then its own test rbx,rbx | je short, and back
    if (site.swap_exit != nullptr)
    {
      uint8_t* je_target =
        site.swap_exit + 5 + static_cast <int8_t> (site.swap_exit [4]);

      e.p = block + swap_code;
      e.bytes ({ 0x89, 0x05 });       e.rip (&r->swap_chain_hr);
      e.bytes ({ 0xC6, 0x05 });       e.rip (&r->swap_chain_failed, 1); e.bytes ({ 0x01 });
      e.bytes ({ 0x48, 0x85, 0xDB });
      e.jcc   (cc_e, je_target);
      e.jmp   (site.swap_exit + 5);
    }

    // The message: the graphics text to FAR, anything else to the game's own
    e.p = block + message_code;
    e.bytes ({ 0x48, 0xB8 });
    const uint64_t text_addr = reinterpret_cast <uint64_t> (site.text);
    memcpy (e.p, &text_addr, 8); e.p += 8;
    e.bytes ({ 0x48, 0x39, 0xC1 });                     // cmp rcx, rax
    e.jcc   (cc_ne, site.message_fn);
    e.bytes ({ 0x48, 0xB8 });
    const uint64_t far_addr = reinterpret_cast <uint64_t> (&Message);
    memcpy (e.p, &far_addr, 8);  e.p += 8;
    e.bytes ({ 0xFF, 0xE0 });                           // jmp rax

    // The two frames, so that an exception or a stack walk can unwind through them
    static const uint8_t setup_unwind [] = {
      0x01, 0x04, 0x01, 0x00,       // version 1, prolog 4 bytes, 1 code, no frame register
      0x04, 0x42, 0x00, 0x00        // at 4: UWOP_ALLOC_SMALL (2), (28h - 8) / 8 = 4
    };
    static const uint8_t device_unwind [] = {
      0x01, 0x0A, 0x05, 0x00,       // version 1, prolog 10 bytes, 5 codes, no frame register
      0x0A, 0x42,                   // at 10: UWOP_ALLOC_SMALL, 28h
      0x06, 0x90,                   // at  6: UWOP_PUSH_NONVOL r9
      0x04, 0x80,                   // at  4: UWOP_PUSH_NONVOL r8
      0x02, 0x20,                   // at  2: UWOP_PUSH_NONVOL rdx
      0x01, 0x10,                   // at  1: UWOP_PUSH_NONVOL rcx
      0x00, 0x00                    // (an even count of codes)
    };
    memcpy (block + unwind_at,        setup_unwind,  sizeof (setup_unwind));
    memcpy (block + unwind_at + 0x20, device_unwind, sizeof (device_unwind));

    auto* fn = reinterpret_cast <RUNTIME_FUNCTION *> (block + function_at);
    fn [0].BeginAddress      = static_cast <DWORD> (setup_code);
    fn [0].EndAddress        = static_cast <DWORD> (setup_end - block);
    fn [0].UnwindInfoAddress = static_cast <DWORD> (unwind_at);
    fn [1].BeginAddress      = static_cast <DWORD> (device_code);
    fn [1].EndAddress        = static_cast <DWORD> (device_end - block);
    fn [1].UnwindInfoAddress = static_cast <DWORD> (unwind_at + 0x20);

    RtlAddFunctionTable (fn, 2, reinterpret_cast <DWORD64> (block));

    FlushInstructionCache (GetCurrentProcess (), block, 4096);
  }

  // The flags of the game's ResizeBuffers call, in memory FAR never frees (the game resizes its swap
  //   chain here for as long as it runs, FAR loaded again or not, so this calls nothing in FAR)
  struct resize_s
  {
    volatile uint32_t flags;           // what the last resize passed
    uint8_t           pad      [0x3C];
    uint8_t           code     [0x80]; // at 40h
    uint8_t           unwind   [0x20]; // at C0h
    RUNTIME_FUNCTION  function;        // at E0h
  };

  resize_s* resize = nullptr;

  static_assert (offsetof (DXGI_SWAP_CHAIN_DESC, Flags) == 0x40 && sizeof (DXGI_SWAP_CHAIN_DESC) == 0x48);

  // The game's ResizeBuffers (3, width, height, format, 2) in its swap chain setup:
  //   mov rcx,<swap chain> | mov rax,[rcx] | mov dword [rsp+28h],2 (the flags: mode switches allowed) |
  //     mov [rsp+20h],<format> | mov r9d,<height> | mov r8d,<width> | mov edx,3 | call [rax+68h] |
  //       test eax,eax | js
  //   The mov of the flags: exe+25EB77 in Steam's 2026 build.  The Compat executables keep the size at
  //     [rbp+x], the others at [rsp+x]
  uint8_t*
  FindResizeFlags (void)
  {
    static constexpr const char* patterns [] = {
      "48 8B 01 C7 44 24 28 02 00 00 00 44 89 ?? 24 20 44 8B ?? 24 ?? 44 8B ?? 24 ?? BA 03 00 00 00 FF 50 68 85 C0 0F 88",
      "48 8B 01 C7 44 24 28 02 00 00 00 44 89 ?? 24 20 44 8B ?? ?? ?? ?? ?? 44 8B ?? ?? ?? ?? ?? BA 03 00 00 00 FF 50 68 85 C0 0F 88"
    };

    for (const char* pattern : patterns)
    {
      std::vector <uint8_t> bytes, mask;

      if (! ParsePattern (pattern, bytes, mask))
        continue;

      uint8_t* match = ScanCode (bytes, mask);

      if (match != nullptr && ScanCode (bytes, mask, match + 1) == nullptr)
        return match + 3;
    }

    return nullptr;
  }

  // The game's resize keeps the flags DXGI does not let it change
  void
  KeepSwapChainFlags (void)
  {
    uint8_t* at = FindResizeFlags ();

    if (at == nullptr || (reinterpret_cast <uintptr_t> (at) & 15) + 8 > 16)
    {
      SK_LOGi0 (L"The game's swap chain resize not found: it keeps its own flags");
      return;
    }

    auto* r =
      reinterpret_cast <resize_s *> (AllocNear (reinterpret_cast <uintptr_t> (at), 4096));

    if (r == nullptr)
      return;

    static constexpr uint32_t kept =
      DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    static_assert (kept == 0x840);

    // rcx = the swap chain, rax = its functions, as the game goes on to use them; it sets edx, r8d
    //   and r9d after this.  Called in place of the mov, so its [rsp+28h] is at [rsp+30h] here
    emitter_s e;

    e.p = r->code;
    e.bytes ({ 0x48, 0x83, 0xEC, 0x78 });                         // sub  rsp, 78h
    e.bytes ({ 0x48, 0x89, 0x4C, 0x24, 0x68 });                   // mov  [rsp+68h], rcx
    e.bytes ({ 0x83, 0x64, 0x24, 0x60, 0x00 });                   // and  dword [rsp+60h], 0  (desc.Flags)
    e.bytes ({ 0x48, 0x8D, 0x54, 0x24, 0x20 });                   // lea  rdx, [rsp+20h]      (desc)
    e.bytes ({ 0xFF, 0x50, 0x60 });                               // call [rax+60h]           (GetDesc)
    e.bytes ({ 0x8B, 0x44, 0x24, 0x60 });                         // mov  eax, [rsp+60h]
    e.bytes ({ 0x25 }); e.i32 (kept);                             // and  eax, 840h
    e.bytes ({ 0x83, 0xC8, 0x02 });                               // or   eax, 2
    e.bytes ({ 0x89, 0x84, 0x24, 0xA8, 0x00, 0x00, 0x00 });       // mov  [rsp+0A8h], eax     (the game's [rsp+28h])
    e.bytes ({ 0x89, 0x05 }); e.rip (&r->flags);                  // mov  [flags], eax
    e.bytes ({ 0x48, 0x8B, 0x4C, 0x24, 0x68 });                   // mov  rcx, [rsp+68h]
    e.bytes ({ 0x48, 0x8B, 0x01 });                               // mov  rax, [rcx]
    e.bytes ({ 0x48, 0x83, 0xC4, 0x78 });                         // add  rsp, 78h
    e.bytes ({ 0xC3 });                                           // ret

    static const uint8_t unwind [] = {
      0x01, 0x04, 0x01, 0x00,       // version 1, prolog 4 bytes, 1 code, no frame register
      0x04, 0xE2, 0x00, 0x00        // at 4: UWOP_ALLOC_SMALL (2), (78h - 8) / 8 = 14
    };
    memcpy (r->unwind, unwind, sizeof (unwind));

    r->function.BeginAddress      = static_cast <DWORD> (offsetof (resize_s, code));
    r->function.EndAddress        = static_cast <DWORD> (e.p - reinterpret_cast <uint8_t *> (r));
    r->function.UnwindInfoAddress = static_cast <DWORD> (offsetof (resize_s, unwind));

    RtlAddFunctionTable (&r->function, 1, reinterpret_cast <DWORD64> (r));

    FlushInstructionCache (GetCurrentProcess (), r, 4096);

    // mov dword [rsp+28h],2 -> call FAR's code | nop (8 bytes, one store)
    uint8_t call [8] = { 0xE8, 0, 0, 0, 0, 0x0F, 0x1F, 0x00 };
    const int32_t rel = DispTo (at + 5, r->code);
    memcpy (&call [1], &rel, 4);

    if (! StoreBytes (at, call, sizeof (call)))
      return;

    resize = r;

    SK_LOGi0 (L"The game's swap chain resize keeps the swap chain's flags @ %p", at);
  }

  // The import slot to FAR's code, in one store (the slot is 8-byte aligned)
  bool
  StoreSlot (void** slot, void* value)
  {
    DWORD old = 0;

    if (! VirtualProtect (slot, sizeof (void *), PAGE_READWRITE, &old))
      return false;

    InterlockedExchangePointer (slot, value);

    VirtualProtect (slot, sizeof (void *), old, &old);

    return true;
  }
}

// At FAR's start (not a reload), as early as it can: the game's main thread is starting too
void
SK_FAR_StartupError_Init (void)
{
  if (site.installed)
    return;

  wchar_t wszIni [MAX_PATH + 16] = { };
  wcsncpy_s (wszIni, SK_GetConfigPath (), _TRUNCATE);
  wcscat_s  (wszIni, L"FAR.ini");

  // A fix, so it does not depend on the places FAR watches
  if (GetPrivateProfileIntW (L"FAR.Debug", L"KeepSwapChainFlags", 1, wszIni) != 0)
    KeepSwapChainFlags ();

  if (! Find ())
    return;

  uint8_t* block = reinterpret_cast <uint8_t *> (site.rec);

  site.rec->test =
    GetPrivateProfileIntW (L"FAR.Debug", L"TestStartupError", 0, wszIni) != 0 ? 1 : 0;
  site.wait_for_hook =
    GetPrivateProfileIntW (L"FAR.Debug", L"WaitForD3D11Hook", 1, wszIni) != 0;

  WriteFarCode (block);

  // The swap chain's exit (5 bytes in one store), then D3D11CreateDevice's import slot, then
  //   the calls (their offsets)
  if (site.swap_exit != nullptr)
  {
    uint8_t jump [5] = { 0xE9 };
    const int32_t rel = DispTo (site.swap_exit + 5, block + swap_code);
    memcpy (&jump [1], &rel, 4);

    if (! StoreBytes (site.swap_exit, jump, sizeof (jump)))
      site.swap_exit = nullptr;
  }

  if (site.device_slot != nullptr && ! StoreSlot (site.device_slot, block + device_code))
    site.device_slot = nullptr;

  if (site.setup_call != nullptr)
    StoreDisp (site.setup_call   + 1, DispTo (site.setup_call   + 5, block + setup_code));

  StoreDisp (site.message_call + 1, DispTo (site.message_call + 5, block + message_code));

  if (site.rec->test && site.fullscreen_js != nullptr && site.swap_exit != nullptr)
  {
    WriteByte (site.fullscreen_js + 1, 0x89); // js -> jns: SetFullscreenState's S_OK fails it

    SK_LOGi0 (L"[FAR.Debug] TestStartupError: the swap chain setup will fail on purpose");
  }

  site.installed = true;

  SK_LOGi0 ( L"Graphics start-up watched: message @ %p, device setup @ %p, D3D11CreateDevice slot @ %p "
             L"(waits for Special K's hook: %ws), swap chain exit @ %p",
               site.message_call, site.setup_call, site.device_slot,
                 site.wait_for_hook ? L"yes" : L"no", site.swap_exit );
}

// At the first frame: what the start-up looked like (the race shows here when the game got through)
void
SK_FAR_StartupError_LogStart (void)
{
  if (resize != nullptr && resize->flags != 0)
    SK_LOGi0 (L"Graphics start-up: the swap chain was resized with flags 0x%03X (the game's: 0x002)", resize->flags);

  if (! site.installed)
    return;

  const records_s& r = *site.rec;

  SK_LOGi0 ( L"Graphics start-up: device setup %ws, D3D11CreateDevice %ws",
               r.setup_done ? (r.setup_result != 0 ? L"done" : L"failed") : L"not seen",
                 DeviceHookText (r).c_str () );
}
