// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++, C#, and Java: https://pvs-studio.com
//
// Copyright 2026  Special K contributors
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to
// deal in the Software without restriction, including without limitation the
// rights to use, copy, modify, merge, publish, distribute, sub license, and/or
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
// NieR:Automata - Keyboard & Mouse input fixes (part of the FAR plug-in)
//
//  * Dedicated, rebindable Dodge key (and optionally no double-tap dodge)
//  * Rebindable Self-Destruct key (normally L3 + R3 on gamepads only)
//  * Rebindable Taunt key (A2), and optionally no Hold-Light-Attack taunt
//  * Optionally no Pod fire from Left + Right mouse button
//  * Raw-input style mouse camera (no clamp, no deadzone, no smoothing
//      artifacts on fast flicks) with a sensitivity slider
//
// All code patches are installed once at start-up. Every patch branches into
//   a stub that checks a flag, so toggling a setting only changes data, and
//     with every setting off the stubs behave exactly like the original code.
//

#include <SpecialK/stdafx.h>

#include <SpecialK/plugin/plugin_mgr.h>
#include <SpecialK/plugin/nier.h>

extern SK_LazyGlobal <sk::ParameterFactory> far_factory;
extern iSK_INI*                             far_prefs;

#define NIER_INPUT_SECTION L"FAR.Input"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"NieR Input"
#endif

namespace
{

//////////////////////////////////////////////////////////////////////////////
// Tiny x86-64 code emitter for the stubs
//////////////////////////////////////////////////////////////////////////////
struct emitter_s
{
  uint8_t* p = nullptr;

  void bytes (std::initializer_list <uint8_t> list)
  {
    for (auto b : list)
      *p++ = b;
  }

  void i32 (int64_t v)
  {
    SK_ReleaseAssert (v >= INT32_MIN && v <= INT32_MAX);

    const auto v32 =
      static_cast <int32_t> (v);

    memcpy (p, &v32, 4);
            p +=      4;
  }

  // rel32 to an absolute target, measured from the end of this rel32
  void rel32 (const volatile void* target)
  {
    i32 ( reinterpret_cast <intptr_t> (target) -
         (reinterpret_cast <intptr_t> (p) + 4) );
  }

  // RIP-relative disp32; trailing = bytes of immediate following the disp32
  void rip (const volatile void* target, int trailing = 0)
  {
    i32 ( reinterpret_cast <intptr_t> (target) -
         (reinterpret_cast <intptr_t> (p) + 4 + trailing) );
  }

  void jmp  (const void* target)              { bytes ({ 0xE9 });             rel32 (target); }
  void call (const void* target)              { bytes ({ 0xE8 });             rel32 (target); }
  void jcc  (uint8_t cc, const void* target)  { bytes ({ 0x0F, static_cast <uint8_t> (0x80 | cc) }); rel32 (target); }

  // Forward short jump, bound later
  uint8_t* jcc8 (uint8_t cc)
  {
    bytes ({ static_cast <uint8_t> (0x70 | cc), 0x00 });
    return p - 1;
  }

  // Forward near jump, bound later
  uint8_t* jcc32 (uint8_t cc)
  {
    bytes ({ 0x0F, static_cast <uint8_t> (0x80 | cc) });
    i32   (0);
    return p - 4;
  }

  void bind8 (uint8_t* at)
  {
    const intptr_t d = p - (at + 1);
    SK_ReleaseAssert (d >= INT8_MIN && d <= INT8_MAX);
    *at = static_cast <uint8_t> (static_cast <int8_t> (d));
  }

  void bind32 (uint8_t* at)
  {
    const auto d =
      static_cast <int32_t> (p - (at + 4));

    memcpy (at, &d, 4);
  }

  // cmp byte ptr [rip+x], 0
  void cmp_byte0 (const volatile void* x) { bytes ({ 0x80, 0x3D }); rip (x, 1); bytes ({ 0x00 }); }
  // mov byte ptr [rip+x], 0
  void clr_byte  (const volatile void* x) { bytes ({ 0xC6, 0x05 }); rip (x, 1); bytes ({ 0x00 }); }
};

constexpr uint8_t cc_e  = 0x4;
constexpr uint8_t cc_ne = 0x5;
constexpr uint8_t cc_g  = 0xF;

//////////////////////////////////////////////////////////////////////////////
// Shared data, read by the stubs (lives in the near-allocated cave)
//////////////////////////////////////////////////////////////////////////////
struct alignas (16) cave_data_s
{
  float    camera_prev [4];        // desired eye - desired look-at, last frame
  uint32_t sign_mask   [4];        // 0x80000000 x4
  float    mouse_scale;            // 100 * sensitivity
  float    deadzone;               // 200 (the game's camera stick deadzone)
  uint8_t  pad0        [8];

  volatile uint8_t dodge_held;     // Dodge key held
  volatile uint8_t no_double_tap;  // Disable double-tap dodge
  volatile uint8_t sd_held;        // Self-Destruct key held
  volatile uint8_t sd_prev;        // Self-Destruct key held last frame
  volatile uint8_t camera_fix;     // Raw-input mouse camera
  volatile uint8_t mouse_moved;    // Mouse moved this frame (set by input, consumed by camera)
  uint8_t  pad1        [10];       // 64 bytes total
};

static_assert (sizeof (cave_data_s) == 64);

struct patch_site_s
{
  const char* name;
  const char* pattern; // hex bytes, ?? = wildcard
  ptrdiff_t   offset;  // patch address relative to match
  uint8_t*    addr     = nullptr;
};

patch_site_s site_dodge   { "Dodge (double-tap)",        "41 83 7A 14 01 7F 25 41 83 7A 30 01 7F 1E 41 83 7A 4C 01 7F 17 41 83 7A 68 01 7F 10 41 83 BA 84 00 00 00 01 7F 06 8B CD 8B C5 EB 10", 0 };
patch_site_s site_suicide { "Self-Destruct (L3+R3)",     "41 8B 06 25 00 90 00 00 3D 00 90 00 00 75 07 C7 04 8B 01 00 00 00 41 8B 46 04 25 00 90 00 00 3D 00 90 00 00 75 10 48 63 84 2E ?? ?? ?? ?? C7 44 83 44 01 00 00 00", 0 };
patch_site_s site_mouse   { "Mouse to camera stick",     "F3 0F 10 8B E8 00 00 00 F3 0F 59 0D ?? ?? ?? ?? 48 8B 8B C0 00 00 00 F3 0F 10 83 E4 00 00 00 F3 0F 59 05 ?? ?? ?? ?? F3 0F 5D CC F3 0F 5D C4 F3 0F 5F 0D ?? ?? ?? ?? F3 0F 5F 05 ?? ?? ?? ??", 0 };
patch_site_s site_turn    { "Camera turn clamp",         "F3 0F 5D 35 ?? ?? ?? ?? F3 44 0F 5D 0D ?? ?? ?? ?? 48 8D 4B 60 F3 0F 5F F7 F3 44 0F 5F CF", 0 };
patch_site_s site_camera  { "Camera smoothing",          "E8 ?? ?? ?? ?? 48 8D 97 60 01 00 00 4C 8D 87 10 01 00 00 48 8D 4D E7 E8", 0 };
patch_site_s site_pod1    { "Pod fire (held)",           "39 BB 24 07 00 00 74 13 48 8B 83 C0 01 00 00 0F 2F 70 2C", 6 };
patch_site_s site_pod2    { "Pod fire (pressed)",        "39 BB 24 07 00 00 74 11 48 8B 83 C0 01 00 00 39 78 20",    6 };
patch_site_s site_taunt   { "Hold-to-Taunt",             "0F 2F 87 B4 2A 01 00 73 30 8B 87 B8 05 00 00 2D 00 01 01 00 83 F8 01 77 20", 23 };
patch_site_s site_input   { "Player input update",       "48 89 5C 24 20 56 48 83 EC 50 0F 29 74 24 40 48 8B D9 48 8B 09 0F 28 F2 0F 29 7C 24 30 0F 28 FB 48 8B F2", 0 };

//////////////////////////////////////////////////////////////////////////////
// Settings
//////////////////////////////////////////////////////////////////////////////
struct settings_s
{
  bool  no_double_tap_dodge = true;
  bool  no_hold_taunt       = true;
  bool  no_mouse_pod_fire   = true;
  bool  camera_fix          = true;
  float mouse_sensitivity   = 1.0f;

  SK_Keybind dodge_key   { "NieR_DodgeKey",        L"Left Shift" };
  SK_Keybind suicide_key { "NieR_SelfDestructKey", L"X"          };
  SK_Keybind taunt_key   { "NieR_TauntKey",        L"Z"          };

  struct {
    sk::ParameterBool*    no_double_tap_dodge = nullptr;
    sk::ParameterBool*    no_hold_taunt       = nullptr;
    sk::ParameterBool*    no_mouse_pod_fire   = nullptr;
    sk::ParameterBool*    camera_fix          = nullptr;
    sk::ParameterFloat*   mouse_sensitivity   = nullptr;
    sk::ParameterStringW* dodge_key           = nullptr;
    sk::ParameterStringW* suicide_key         = nullptr;
    sk::ParameterStringW* taunt_key           = nullptr;
  } ini;
} settings;

cave_data_s* cave        = nullptr;
bool         initialized = false;
bool         sse41       = false;

// Feature availability (all signatures for a feature were found and patched)
bool has_dodge   = false,
     has_suicide = false,
     has_camera  = false,
     has_pod     = false,
     has_taunt   = false,
     has_input   = false;

//////////////////////////////////////////////////////////////////////////////
// Helpers
//////////////////////////////////////////////////////////////////////////////
bool
ParsePattern ( const char*            szPattern,
               std::vector <uint8_t>& bytes,
               std::vector <uint8_t>& mask )
{
  bytes.clear ();
  mask.clear  ();

  for (const char* p = szPattern; *p != '\0'; )
  {
    if (*p == ' ') { ++p; continue; }

    if (p [0] == '?' && p [1] == '?')
    {
      bytes.push_back (0x00);
      mask.push_back  (0x00);
      p += 2;
      continue;
    }

    char hex [3] = { p [0], p [1], '\0' };
    char* end    = nullptr;

    bytes.push_back (static_cast <uint8_t> (strtoul (hex, &end, 16)));
    mask.push_back  (0xFF);

    if (end != &hex [2])
      return false;

    p += 2;
  }

  return (! bytes.empty ());
}

// Scans only the executable sections of the game's exe, which is all these
//   signatures can match. This runs during Special K's startup, before DXGI
//   is hooked, so it has to be fast: the generic SK_ScanAligned walks every
//   committed page in the process and took ~110 ms per signature, long enough
//   for the game to create its swapchain before Special K's hooks were ready.
uint8_t*
ScanCode ( const std::vector <uint8_t>& bytes,
           const std::vector <uint8_t>& mask,
           uint8_t*                     after = nullptr )
{
  // Patterns are required to start with a fixed byte (checked by caller)
  const uint8_t first = bytes [0];
  const size_t  len   = bytes.size ();

  auto* base =
    reinterpret_cast <uint8_t *> (GetModuleHandleW (nullptr));
  auto* dos  =
    reinterpret_cast <IMAGE_DOS_HEADER *> (base);
  auto* nt   =
    reinterpret_cast <IMAGE_NT_HEADERS *> (base + dos->e_lfanew);

  IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION (nt);

  for ( WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec )
  {
    if ((sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
      continue;

    uint8_t* begin = base + sec->VirtualAddress;
    uint8_t* end   = begin + sec->Misc.VirtualSize;

    if (after != nullptr)
    {
      if (after >= end) continue;
      if (after >  begin) begin = after;
    }

    if (static_cast <size_t> (end - begin) < len)
      continue;

    uint8_t* last = end - len;

    for ( uint8_t* p = begin; p <= last; ++p )
    {
      p = static_cast <uint8_t *> (
        memchr (p, first, static_cast <size_t> (last - p) + 1)
      );

      if (p == nullptr)
        break;

      size_t j = 1;

      for ( ; j < len; ++j )
      {
        if (mask [j] != 0x00 && p [j] != bytes [j])
          break;
      }

      if (j == len)
        return p;
    }
  }

  return nullptr;
}

bool
FindSite (patch_site_s& site)
{
  std::vector <uint8_t> bytes, mask;

  if (! ParsePattern (site.pattern, bytes, mask) || mask [0] == 0x00)
    return false;

  uint8_t* match = ScanCode (bytes, mask);

  if (match == nullptr)
  {
    SK_LOGi0 (L"Signature not found: %hs", site.name);
    return false;
  }

  // Must be unique
  if (ScanCode (bytes, mask, match + 1) != nullptr)
  {
    SK_LOGi0 (L"Signature not unique: %hs", site.name);
    return false;
  }

  site.addr = match + site.offset;

  SK_LOGi0 (L"%-24hs @ %p", site.name, site.addr);

  return true;
}

void
WriteCode (void* dst, const void* src, size_t len)
{
  DWORD dwOld = 0;

  if (VirtualProtect (dst, len, PAGE_EXECUTE_READWRITE, &dwOld))
  {
    memcpy           (dst, src, len);
    VirtualProtect   (dst, len, dwOld, &dwOld);
    FlushInstructionCache (GetCurrentProcess (), dst, len);
  }
}

void
WriteByte (uint8_t* dst, uint8_t value)
{
  if (dst != nullptr && *dst != value)
    WriteCode (dst, &value, 1);
}

// jmp rel32 from 'site' to 'target', NOP-padding the remainder of 'len'
void
WriteJump (uint8_t* site, const void* target, size_t len = 5)
{
  uint8_t code [32] = { };

  SK_ReleaseAssert (len >= 5 && len <= sizeof (code));

  const intptr_t rel =
    reinterpret_cast <intptr_t> (target) -
   (reinterpret_cast <intptr_t> (site) + 5);

  SK_ReleaseAssert (rel >= INT32_MIN && rel <= INT32_MAX);

  const auto rel32 =
    static_cast <int32_t> (rel);

  code [0] = 0xE9;
  memcpy (&code [1], &rel32, 4);

  for (size_t i = 5; i < len; ++i)
    code [i] = 0x90;

  WriteCode (site, code, len);
}

// Allocates RWX memory within +/- 2 GiB of 'near_addr' (for rel32 jumps)
uint8_t*
AllocNear (uintptr_t near_addr, size_t size)
{
  SYSTEM_INFO          si = { };
  GetSystemInfo      (&si);

  const uintptr_t gran   = si.dwAllocationGranularity;
  const uintptr_t span   = 0x7FF00000ULL - (16ULL * 1024 * 1024);
  const uintptr_t lowest = std::max ( reinterpret_cast <uintptr_t> (si.lpMinimumApplicationAddress),
                                      near_addr > span ? near_addr - span : 0 );
  const uintptr_t high   = std::min ( reinterpret_cast <uintptr_t> (si.lpMaximumApplicationAddress),
                                      near_addr + span );

  auto TryAt = [&](uintptr_t addr) -> uint8_t*
  {
    MEMORY_BASIC_INFORMATION mbi = { };

    if (VirtualQuery (reinterpret_cast <void *> (addr), &mbi, sizeof (mbi)) == 0 || mbi.State != MEM_FREE)
      return nullptr;

    return
      static_cast <uint8_t *> (
        VirtualAlloc (reinterpret_cast <void *> (addr), size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)
      );
  };

  // Search downwards first (below the executable image), then upwards
  for (uintptr_t addr = (near_addr & ~(gran - 1)) - gran; addr > lowest; addr -= gran)
  {
    if (auto* p = TryAt (addr))
      return p;
  }

  for (uintptr_t addr = (near_addr & ~(gran - 1)) + gran; addr < high; addr += gran)
  {
    if (auto* p = TryAt (addr))
      return p;
  }

  return nullptr;
}

uint8_t*
DecodeRipTarget (uint8_t* instr, size_t disp_offset, size_t instr_len)
{
  int32_t disp = 0;
  memcpy (&disp, instr + disp_offset, 4);

  return instr + instr_len + disp;
}

bool
IsKeyHeld (const SK_Keybind& kb)
{
  if (kb.vKey == 0)
    return false;

  if ((SK_GetAsyncKeyState (kb.vKey) & 0x8000) == 0)
    return false;

  if (kb.ctrl  && (SK_GetAsyncKeyState (VK_CONTROL) & 0x8000) == 0) return false;
  if (kb.shift && (SK_GetAsyncKeyState (VK_SHIFT)   & 0x8000) == 0) return false;
  if (kb.alt   && (SK_GetAsyncKeyState (VK_MENU)    & 0x8000) == 0) return false;

  return true;
}

bool
CanReadKeys (void)
{
  return
    SK_IsGameWindowActive () && (! SK_ImGui_WantKeyboardCapture ());
}

//////////////////////////////////////////////////////////////////////////////
// Stub builders
//////////////////////////////////////////////////////////////////////////////

// Dodge: replaces the 5x tap-count check with
//   (dodge key held) || (! no_double_tap && original tap-count check)
uint8_t*
BuildDodgeStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub    = e.p;
  uint8_t* dodge   = site + 0x2C; // existing "dodge" path
  uint8_t* nododge = site + 0x26; // existing "no dodge" path

  e.cmp_byte0 (&cave->dodge_held);    e.jcc (cc_ne, dodge);
  e.cmp_byte0 (&cave->no_double_tap); e.jcc (cc_ne, nododge);

  e.bytes ({ 0x41, 0x83, 0x7A, 0x14, 0x01 });             e.jcc (cc_g, dodge); // cmp [r10+14h],1
  e.bytes ({ 0x41, 0x83, 0x7A, 0x30, 0x01 });             e.jcc (cc_g, dodge); // cmp [r10+30h],1
  e.bytes ({ 0x41, 0x83, 0x7A, 0x4C, 0x01 });             e.jcc (cc_g, dodge); // cmp [r10+4Ch],1
  e.bytes ({ 0x41, 0x83, 0x7A, 0x68, 0x01 });             e.jcc (cc_g, dodge); // cmp [r10+68h],1
  e.bytes ({ 0x41, 0x83, 0xBA, 0x84, 0x00, 0x00, 0x00, 0x01 }); e.jcc (cc_g, dodge); // cmp [r10+84h],1
  e.jmp   (nododge);

  return stub;
}

// Self-Destruct: original L3+R3 check, OR'd with the key (held, and pressed on its rising edge)
uint8_t*
BuildSuicideStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  // Held
  e.bytes ({ 0x41, 0x8B, 0x06 });                     // mov eax,[r14]
  e.bytes ({ 0x25, 0x00, 0x90, 0x00, 0x00 });         // and eax,9000h
  e.bytes ({ 0x3D, 0x00, 0x90, 0x00, 0x00 });         // cmp eax,9000h
  auto set_held  = e.jcc8 (cc_e);
  e.cmp_byte0 (&cave->sd_held);
  auto skip_held = e.jcc8 (cc_e);
  e.bind8 (set_held);
  e.bytes ({ 0xC7, 0x04, 0x8B, 0x01, 0x00, 0x00, 0x00 }); // mov [rbx+rcx*4],1
  e.bind8 (skip_held);

  // Pressed (key rising edge)
  e.bytes ({ 0x0F, 0xB6, 0x05 }); e.rip (&cave->sd_held);  // movzx eax, byte [sd_held]
  e.bytes ({ 0x0F, 0xB6, 0x15 }); e.rip (&cave->sd_prev);  // movzx edx, byte [sd_prev]
  e.bytes ({ 0x88, 0x05 });       e.rip (&cave->sd_prev);  // mov [sd_prev], al
  e.bytes ({ 0xF7, 0xD2 });                                 // not edx
  e.bytes ({ 0x21, 0xD0 });                                 // and eax,edx
  e.bytes ({ 0xA8, 0x01 });                                 // test al,1
  auto set_pressed = e.jcc8 (cc_ne);
  e.bytes ({ 0x41, 0x8B, 0x46, 0x04 });                   // mov eax,[r14+4]
  e.bytes ({ 0x25, 0x00, 0x90, 0x00, 0x00 });             // and eax,9000h
  e.bytes ({ 0x3D, 0x00, 0x90, 0x00, 0x00 });             // cmp eax,9000h
  auto skip_pressed = e.jcc8 (cc_ne);
  e.bind8 (set_pressed);
  e.bytes ({ 0xC7, 0x44, 0x8B, 0x44, 0x01, 0x00, 0x00, 0x00 }); // mov [rbx+rcx*4+44h],1
  e.bind8 (skip_pressed);

  e.jmp (site + 0x36);

  return stub;
}

// Mouse -> camera stick: when fixed, (dx, dy) * scale + copysign (deadzone) for non-zero
//   axes, with no +/-1000 clamp.  Otherwise, runs the original code.
uint8_t*
BuildMouseStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  e.cmp_byte0 (&cave->camera_fix);
  auto orig = e.jcc32 (cc_e);

  e.bytes ({ 0x8B, 0x83, 0xE4, 0x00, 0x00, 0x00 });              // mov eax,[rbx+E4h]
  e.bytes ({ 0x0B, 0x83, 0xE8, 0x00, 0x00, 0x00 });              // or  eax,[rbx+E8h]
  e.bytes ({ 0x0F, 0x95, 0x05 }); e.rip (&cave->mouse_moved);    // setne [mouse_moved]

  e.bytes ({ 0xF2, 0x0F, 0x10, 0x83, 0xE4, 0x00, 0x00, 0x00 });  // movsd  xmm0,[rbx+E4h]
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x15 }); e.rip (&cave->mouse_scale); // movss xmm2,[scale]
  e.bytes ({ 0x0F, 0x14, 0xD2 });                                // unpcklps xmm2,xmm2
  e.bytes ({ 0x0F, 0x59, 0xC2 });                                // mulps  xmm0,xmm2
  e.bytes ({ 0x48, 0x8B, 0x8B, 0xC0, 0x00, 0x00, 0x00 });        // mov    rcx,[rbx+C0h]
  e.bytes ({ 0x0F, 0x28, 0xD0 });                                // movaps xmm2,xmm0
  e.bytes ({ 0x0F, 0x54, 0x15 }); e.rip (&cave->sign_mask);      // andps  xmm2,[sign_mask]
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x2D }); e.rip (&cave->deadzone); // movss  xmm5,[deadzone]
  e.bytes ({ 0x0F, 0x14, 0xED });                                // unpcklps xmm5,xmm5
  e.bytes ({ 0x0F, 0x56, 0xD5 });                                // orps   xmm2,xmm5
  e.bytes ({ 0x0F, 0x57, 0xDB });                                // xorps  xmm3,xmm3
  e.bytes ({ 0x0F, 0xC2, 0xD8, 0x04 });                          // cmpneqps xmm3,xmm0
  e.bytes ({ 0x0F, 0x54, 0xD3 });                                // andps  xmm2,xmm3
  e.bytes ({ 0x0F, 0x58, 0xC2 });                                // addps  xmm0,xmm2
  e.bytes ({ 0xF2, 0x0F, 0x11, 0x83, 0x0C, 0x01, 0x00, 0x00 });  // movsd  [rbx+10Ch],xmm0
  e.jmp   (site + 0x57);

  e.bind32 (orig);
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x8B, 0xE8, 0x00, 0x00, 0x00 });  // movss xmm1,[rbx+E8h] (displaced)
  e.jmp   (site + 0x08);

  return stub;
}

// Camera turn: skips the 800 stick clamp when fixed
uint8_t*
BuildTurnStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  uint8_t* clamp = DecodeRipTarget (site, 4, 8);

  e.cmp_byte0 (&cave->camera_fix);
  auto skip = e.jcc32 (cc_ne);
  e.bytes ({ 0xF3, 0x0F, 0x5D, 0x35 });       e.rip (clamp); // minss xmm6,[clamp]
  e.bytes ({ 0xF3, 0x44, 0x0F, 0x5D, 0x0D }); e.rip (clamp); // minss xmm9,[clamp]
  e.bind32 (skip);
  e.jmp    (site + 0x11);

  return stub;
}

// Camera smoothing: after the game's eye smoothing step, applies only this frame's
//   mouse rotation to the eye, keeping the smoothed distance (no chord cutting).
uint8_t*
BuildCameraStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  uint8_t* vec_add = DecodeRipTarget (site, 1, 5);

  e.call  (vec_add);                                                   // original call

  e.bytes ({ 0x0F, 0x10, 0x8F, 0x40, 0x01, 0x00, 0x00 });              // movups xmm1,[rdi+140h]
  e.bytes ({ 0x0F, 0x10, 0x97, 0x50, 0x01, 0x00, 0x00 });              // movups xmm2,[rdi+150h]
  e.bytes ({ 0x0F, 0x5C, 0xCA });                                      // subps  xmm1,xmm2  (D)
  e.bytes ({ 0x0F, 0x28, 0x15 }); e.rip (&cave->camera_prev);          // movaps xmm2,[prev]
  e.bytes ({ 0x0F, 0x29, 0x0D }); e.rip (&cave->camera_prev);          // movaps [prev],xmm1
  e.bytes ({ 0x0F, 0x5C, 0xCA });                                      // subps  xmm1,xmm2  (delta)

  e.cmp_byte0 (&cave->camera_fix);
  auto done0 = e.jcc32 (cc_e);
  e.cmp_byte0 (&cave->mouse_moved);
  e.clr_byte  (&cave->mouse_moved);                                    // (mov keeps flags)
  auto done1 = e.jcc32 (cc_e);

  e.bytes ({ 0x0F, 0x10, 0x87, 0xF0, 0x00, 0x00, 0x00 });              // movups xmm0,[rdi+F0h]  (S)
  e.bytes ({ 0x0F, 0x10, 0xA7, 0x00, 0x01, 0x00, 0x00 });              // movups xmm4,[rdi+100h] (T)
  e.bytes ({ 0x0F, 0x28, 0xD0 });                                      // movaps xmm2,xmm0
  e.bytes ({ 0x0F, 0x5C, 0xD4 });                                      // subps  xmm2,xmm4      (O)
  e.bytes ({ 0x0F, 0x28, 0xDA });                                      // movaps xmm3,xmm2
  e.bytes ({ 0x0F, 0x58, 0xD9 });                                      // addps  xmm3,xmm1      (O')
  e.bytes ({ 0x66, 0x0F, 0x3A, 0x40, 0xD2, 0x7F });                    // dpps   xmm2,xmm2,7Fh  |O|^2
  e.bytes ({ 0x0F, 0x28, 0xEB });                                      // movaps xmm5,xmm3
  e.bytes ({ 0x66, 0x0F, 0x3A, 0x40, 0xED, 0x7F });                    // dpps   xmm5,xmm5,7Fh  |O'|^2
  e.bytes ({ 0x0F, 0x5E, 0xD5 });                                      // divps  xmm2,xmm5
  e.bytes ({ 0x0F, 0x51, 0xD2 });                                      // sqrtps xmm2,xmm2
  e.bytes ({ 0x0F, 0x59, 0xDA });                                      // mulps  xmm3,xmm2
  e.bytes ({ 0x0F, 0x58, 0xDC });                                      // addps  xmm3,xmm4
  e.bytes ({ 0x66, 0x0F, 0x3A, 0x0C, 0xC3, 0x07 });                    // blendps xmm0,xmm3,7 (keep w)
  e.bytes ({ 0x0F, 0x11, 0x87, 0xF0, 0x00, 0x00, 0x00 });              // movups [rdi+F0h],xmm0

  e.bind32 (done0);
  e.bind32 (done1);
  e.jmp    (site + 0x05);

  return stub;
}

//////////////////////////////////////////////////////////////////////////////
// Player input update hook (polls keys once per game frame, triggers Taunt)
//////////////////////////////////////////////////////////////////////////////
using PlayerInputUpdate_pfn = int64_t (__fastcall *)(void* input, void* ctx, float a, float b);
      PlayerInputUpdate_pfn
      PlayerInputUpdate_Original = nullptr;

constexpr ptrdiff_t PlayerFromInput  = 0xCA0;
constexpr ptrdiff_t PlayerState      = 0x670;
constexpr ptrdiff_t PlayerCharacter  = 0x5B8;
constexpr uint32_t  State_Taunt      = 0x14;
constexpr size_t    VTable_SetState  = 0x90 / sizeof (void *);

void
UpdateKeyFlags (bool& taunt_held)
{
  const bool keys = CanReadKeys ();

  cave->dodge_held = (keys && IsKeyHeld (settings.dodge_key))   ? 1 : 0;
  cave->sd_held    = (keys && IsKeyHeld (settings.suicide_key)) ? 1 : 0;
  taunt_held       = (keys && IsKeyHeld (settings.taunt_key));
}

void
TryTaunt (void* input)
{
  __try
  {
    auto* player =
      static_cast <uint8_t *> (input) - PlayerFromInput;

    const uint32_t character = *reinterpret_cast <uint32_t *> (player + PlayerCharacter);
    const uint32_t state     = *reinterpret_cast <uint32_t *> (player + PlayerState);

    // Only A2 has this taunt; only start it from idle or movement
    if ((character - 0x10100) > 1 || state > 2)
      return;

    using SetState_pfn = int64_t (__fastcall *)(void*, uint32_t, uint32_t, uint32_t, uint32_t);

    auto** vtable =
      *reinterpret_cast <void ***> (player);

    reinterpret_cast <SetState_pfn> (vtable [VTable_SetState])
      (player, State_Taunt, 0, 0, 0);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
  }
}

int64_t
__fastcall
PlayerInputUpdate_Detour (void* input, void* ctx, float a, float b)
{
  static bool taunt_prev = false;
         bool taunt_held = false;

  if (cave != nullptr)
    UpdateKeyFlags (taunt_held);

  const int64_t ret =
    PlayerInputUpdate_Original (input, ctx, a, b);

  if (taunt_held && (! taunt_prev) && input != nullptr)
    TryTaunt (input);

  taunt_prev = taunt_held;

  return ret;
}

//////////////////////////////////////////////////////////////////////////////
void
ApplySettings (void)
{
  if (! initialized)
    return;

  if (cave != nullptr)
  {
    cave->no_double_tap = settings.no_double_tap_dodge     ? 1 : 0;
    cave->camera_fix    = (settings.camera_fix && has_camera) ? 1 : 0;
    cave->mouse_scale   = 100.0f * std::clamp (settings.mouse_sensitivity, 0.05f, 10.0f);
  }

  if (has_pod)
  {
    WriteByte (site_pod1.addr, settings.no_mouse_pod_fire ? 0xEB : 0x74);
    WriteByte (site_pod2.addr, settings.no_mouse_pod_fire ? 0xEB : 0x74);
  }

  if (has_taunt)
    WriteByte (site_taunt.addr, settings.no_hold_taunt ? 0xEB : 0x77);
}

void
LoadSettings (void)
{
  auto Bool = [](const wchar_t* key, const wchar_t* desc, bool& value) -> sk::ParameterBool*
  {
    auto* p =
      dynamic_cast <sk::ParameterBool *> (far_factory->create_parameter <bool> (desc));

    p->register_to_ini (far_prefs, NIER_INPUT_SECTION, key);

    if (! p->load (value))
          p->store (value);

    return p;
  };

  auto Float = [](const wchar_t* key, const wchar_t* desc, float& value) -> sk::ParameterFloat*
  {
    auto* p =
      dynamic_cast <sk::ParameterFloat *> (far_factory->create_parameter <float> (desc));

    p->register_to_ini (far_prefs, NIER_INPUT_SECTION, key);

    if (! p->load (value))
          p->store (value);

    return p;
  };

  auto Key = [](const wchar_t* key, SK_Keybind& binding) -> sk::ParameterStringW*
  {
    auto* p =
      dynamic_cast <sk::ParameterStringW *> (far_factory->create_parameter <std::wstring> (L"Keybind"));

    p->register_to_ini (far_prefs, NIER_INPUT_SECTION, key);

    if (! static_cast <sk::iParameter *> (p)->load ())
    {
      binding.parse ();
      p->store (binding.human_readable);
    }

    binding.human_readable = p->get_value ();
    binding.parse ();

    return p;
  };

  settings.ini.no_double_tap_dodge = Bool  (L"DisableDoubleTapDodge",   L"Disable Double-Tap Dodge",   settings.no_double_tap_dodge);
  settings.ini.no_hold_taunt       = Bool  (L"DisableHoldTaunt",        L"Disable Hold-to-Taunt",      settings.no_hold_taunt);
  settings.ini.no_mouse_pod_fire   = Bool  (L"DisableMousePodFire",     L"Disable LMB+RMB Pod Fire",   settings.no_mouse_pod_fire);
  settings.ini.camera_fix          = Bool  (L"FixMouseCamera",          L"Raw-Input Mouse Camera",     settings.camera_fix);
  settings.ini.mouse_sensitivity   = Float (L"MouseSensitivity",        L"Mouse Camera Sensitivity",   settings.mouse_sensitivity);
  settings.ini.dodge_key           = Key   (L"DodgeKey",                settings.dodge_key);
  settings.ini.suicide_key         = Key   (L"SelfDestructKey",         settings.suicide_key);
  settings.ini.taunt_key           = Key   (L"TauntKey",                settings.taunt_key);
}

} // namespace


void
SK_FAR_Input_Init (void)
{
  if (initialized)
    return;

  initialized = true;

  LoadSettings ();

  sse41 =
    IsProcessorFeaturePresent (PF_SSE4_1_INSTRUCTIONS_AVAILABLE);

  const DWORD64 scan_start = SK_QueryPerf ().QuadPart;

  const bool found_dodge   = FindSite (site_dodge);
  const bool found_suicide = FindSite (site_suicide);
  const bool found_mouse   = FindSite (site_mouse);
  const bool found_turn    = FindSite (site_turn);
  const bool found_camera  = FindSite (site_camera);
  const bool found_pod     = FindSite (site_pod1) && FindSite (site_pod2);
  const bool found_taunt   = FindSite (site_taunt);
  const bool found_input   = FindSite (site_input);

  SK_LOGi0 ( L"Signature scan took %.2f ms",
               static_cast <double> (SK_QueryPerf ().QuadPart - scan_start) * 1000.0 /
               static_cast <double> (SK_PerfFreq) );

  uint8_t* anchor =
    site_dodge.addr  != nullptr ? site_dodge.addr  :
    site_mouse.addr  != nullptr ? site_mouse.addr  :
    site_camera.addr != nullptr ? site_camera.addr : nullptr;

  if (anchor != nullptr)
  {
    auto* mem =
      AllocNear (reinterpret_cast <uintptr_t> (anchor), 4096);

    if (mem == nullptr)
      SK_LOGi0 (L"Could not allocate memory near the executable!");

    else
    {
      cave = reinterpret_cast <cave_data_s *> (mem);

      *cave = { };

      for (auto& m : cave->sign_mask) m = 0x80000000;

      cave->deadzone    = 200.0f;
      cave->mouse_scale = 100.0f;

      emitter_s e;
                e.p = mem + 256;

      // Input polling (and Taunt key) needs the player input update hook
      if (found_input)
      {
        has_input =
          MH_OK == SK_CreateFuncHook ( L"NieR:Automata Player Input Update",
                                         site_input.addr,
                                         PlayerInputUpdate_Detour,
                static_cast_p2p <void> (&PlayerInputUpdate_Original) );

        if (has_input)
          MH_QueueEnableHook (site_input.addr);
      }

      if (found_dodge && has_input)
      {
        auto* stub = BuildDodgeStub (e, site_dodge.addr);
        WriteJump (site_dodge.addr, stub);
        has_dodge = true;
      }

      if (found_suicide && has_input)
      {
        auto* stub = BuildSuicideStub (e, site_suicide.addr);
        WriteJump (site_suicide.addr, stub);
        has_suicide = true;
      }

      if (found_mouse && found_turn && found_camera && sse41)
      {
        auto* mouse  = BuildMouseStub  (e, site_mouse.addr);
        auto* turn   = BuildTurnStub   (e, site_turn.addr);
        auto* camera = BuildCameraStub (e, site_camera.addr);

        WriteJump (site_mouse.addr,  mouse,  8);
        WriteJump (site_turn.addr,   turn,  17);
        WriteJump (site_camera.addr, camera, 5);

        has_camera = true;
      }

      SK_ReleaseAssert (e.p < mem + 4096);

      FlushInstructionCache (GetCurrentProcess (), mem, 4096);
    }
  }

  has_pod   = found_pod   && site_pod1.addr  [0] == 0x74 && site_pod2.addr [0] == 0x74;
  has_taunt = found_taunt && site_taunt.addr [0] == 0x77;

  SK_LOGi0 ( L"Dodge: %d, Self-Destruct: %d, Taunt Key: %d, "
             L"Hold-Taunt: %d, Pod Fire: %d, Mouse Camera: %d (SSE4.1: %d)",
               has_dodge, has_suicide, has_input, has_taunt, has_pod, has_camera, sse41 );

  ApplySettings ();
}


bool
SK_FAR_Input_ControlPanel (void)
{
  if (! initialized)
    return false;

  if (! ImGui::CollapsingHeader ("Keyboard & Mouse", ImGuiTreeNodeFlags_DefaultOpen))
    return false;

  bool changed = false;

  auto Keybinding =
  [](SK_Keybind* binding, sk::ParameterStringW* param) -> bool
  {
    std::string label =
      SK_WideCharToUTF8 (binding->human_readable);

    if (label.empty ())
      label = "(none)";

    ImGui::PushID (binding->bind_name);

    if (SK_ImGui_KeybindSelect (binding, label.c_str ()))
      ImGui::OpenPopup (        binding->bind_name);

    std::wstring original_binding =
                            binding->human_readable;

    SK_ImGui_KeybindDialog (binding);

    ImGui::PopID ();

    if (original_binding != binding->human_readable)
    {
      param->store (binding->human_readable);
      return true;
    }

    return false;
  };

  auto Unavailable = [](bool available)
  {
    if (! available)
    {
      ImGui::SameLine     ();
      ImGui::TextDisabled ("(not supported by this game version)");
    }
  };

  ImGui::TreePush ("");

  // Keys
  ImGui::BeginGroup ();
  ImGui::TextUnformatted ("Dodge");
  ImGui::TextUnformatted ("Self-Destruct");
  ImGui::TextUnformatted ("Taunt (A2)");
  ImGui::EndGroup   ();
  ImGui::SameLine   (0.0f, 30.0f);
  ImGui::BeginGroup ();
  ImGui::BeginDisabled (! has_dodge);
  changed |= Keybinding (&settings.dodge_key,   settings.ini.dodge_key);
  ImGui::EndDisabled   ();
  ImGui::BeginDisabled (! has_suicide);
  changed |= Keybinding (&settings.suicide_key, settings.ini.suicide_key);
  ImGui::EndDisabled   ();
  ImGui::BeginDisabled (! has_input);
  changed |= Keybinding (&settings.taunt_key,   settings.ini.taunt_key);
  ImGui::EndDisabled   ();
  ImGui::EndGroup   ();

  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ("Click a key to rebind it.  Self-Destruct is normally L3 + R3 on gamepads only.");

  ImGui::Separator ();

  // Default behaviors
  ImGui::BeginDisabled (! has_dodge);
  if (ImGui::Checkbox ("Disable Double-Tap Dodge", &settings.no_double_tap_dodge))
  {
    changed = true;
    settings.ini.no_double_tap_dodge->store (settings.no_double_tap_dodge);
  }
  ImGui::EndDisabled ();
  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ("Double-tapping a movement key no longer dodges; use the Dodge key instead.");
  Unavailable (has_dodge);

  ImGui::BeginDisabled (! has_taunt);
  if (ImGui::Checkbox ("Disable Hold-Light-Attack Taunt", &settings.no_hold_taunt))
  {
    changed = true;
    settings.ini.no_hold_taunt->store (settings.no_hold_taunt);
  }
  ImGui::EndDisabled ();
  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ("A2 no longer taunts when Light Attack is held; use the Taunt key instead.");
  Unavailable (has_taunt);

  ImGui::BeginDisabled (! has_pod);
  if (ImGui::Checkbox ("Disable Left + Right Mouse Pod Fire", &settings.no_mouse_pod_fire))
  {
    changed = true;
    settings.ini.no_mouse_pod_fire->store (settings.no_mouse_pod_fire);
  }
  ImGui::EndDisabled ();
  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ("Pressing Light and Heavy Attack (mouse) together no longer fires the Pod.");
  Unavailable (has_pod);

  ImGui::Separator ();

  // Mouse camera
  ImGui::BeginDisabled (! has_camera);
  if (ImGui::Checkbox ("Raw-Input Mouse Camera", &settings.camera_fix))
  {
    changed = true;
    settings.ini.camera_fix->store (settings.camera_fix);
  }
  ImGui::EndDisabled ();
  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ( "Removes the mouse camera's speed cap (negative acceleration), its deadzone, "
                        "and the camera diving in on fast flicks.\n\n"
                        "Requires a CPU with SSE4.1." );
  Unavailable (has_camera);

  if (settings.camera_fix && has_camera)
  {
    ImGui::TreePush ("");

    if (ImGui::SliderFloat ("Mouse Sensitivity", &settings.mouse_sensitivity, 0.1f, 5.0f, "%.2fx"))
    {
      changed = true;
      settings.ini.mouse_sensitivity->store (settings.mouse_sensitivity);
    }

    ImGui::TreePop ();
  }

  ImGui::TreePop ();

  if (changed)
    ApplySettings ();

  return changed;
}
