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
// Code patching helpers shared by input.cpp and fps_fixes.cpp: a tiny x86-64 code
//   emitter for the stubs, signature scanning (through scan.cpp), and writing or allocating code.
//
//   Everything is in an anonymous namespace, so each file gets its own copy (and its own
//     __SK_SUBSYSTEM__ in the log); define that before including this.
//

#pragma once

#include <intrin.h>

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

  // Forward near jmp, bound later with bind32
  uint8_t* jmp32 (void)
  {
    bytes ({ 0xE9 });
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

constexpr uint8_t cc_b  = 0x2;
constexpr uint8_t cc_e  = 0x4;
constexpr uint8_t cc_ne = 0x5;
constexpr uint8_t cc_be = 0x6;
constexpr uint8_t cc_le = 0xE;
constexpr uint8_t cc_g  = 0xF;

struct patch_site_s
{
  const char* name;
  const char* pattern; // hex bytes, ?? = wildcard
  ptrdiff_t   offset;  // patch address relative to match
  uint8_t*    addr     = nullptr;
};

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

// The first match at or after 'after' in the game's code, or with code_only false in all of its
//   exe's sections (scan.cpp, which keeps the matches between starts)
uint8_t*
ScanCode ( const std::vector <uint8_t>& bytes,
           const std::vector <uint8_t>& mask,
           uint8_t*                     after     = nullptr,
           bool                         code_only = true )
{
  return
    SK_FAR_ScanCode (bytes.data (), mask.data (), bytes.size (), after, 1, code_only);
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
  if (SK_PlugIn_PatchCode (dst, src, len))
    return;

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
  uint8_t code [64] = { };

  SK_ReleaseAssert (len >= 5 && len <= sizeof (code));

  // The assert only logs: never write past the buffer
  if (len < 5 || len > sizeof (code))
    return;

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

// A 4-byte offset in the game's code (a rip-relative operand), in one atomic store: the aligned 8
//   or 16 bytes around it, so no thread ever runs an instruction with half of it.  False if the
//     4 bytes straddle a 16-byte boundary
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

// A unique, null-terminated string anywhere in the executable's image
uint8_t*
FindString (const char* str)
{
  const size_t len = strlen (str) + 1;

  std::vector <uint8_t> bytes (str, str + len),
                        mask  (len, 0xFF);

  uint8_t* match = ScanCode (bytes, mask, nullptr, false);

  if (match == nullptr || ScanCode (bytes, mask, match + 1, false) != nullptr)
  {
    SK_LOGi0 (L"String not found or not unique: %hs", str);
    return nullptr;
  }

  return match;
}

// Allocates RW memory above 'base', within 4 GiB of it (for 32-bit offsets from 'base')
uint8_t*
AllocAbove (uintptr_t base, size_t size)
{
  SYSTEM_INFO          si = { };
  GetSystemInfo      (&si);

  const uintptr_t gran = si.dwAllocationGranularity;
  const uintptr_t high = std::min ( reinterpret_cast <uintptr_t> (si.lpMaximumApplicationAddress),
                                    base + 0xF0000000ULL );

  for (uintptr_t addr = (base & ~(gran - 1)) + gran; addr + size < high; addr += gran)
  {
    MEMORY_BASIC_INFORMATION mbi = { };

    if (VirtualQuery (reinterpret_cast <void *> (addr), &mbi, sizeof (mbi)) == 0)
      break;

    if (mbi.State != MEM_FREE)
    {
      // Skip the whole region
      addr = ((reinterpret_cast <uintptr_t> (mbi.BaseAddress) + mbi.RegionSize + gran - 1) & ~(gran - 1)) - gran;
      continue;
    }

    if (auto* p = VirtualAlloc (reinterpret_cast <void *> (addr), size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
      return static_cast <uint8_t *> (p);
  }

  return nullptr;
}

} // namespace
