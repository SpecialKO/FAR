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
// Code patching helpers shared by input.cpp and fps_fixes.cpp: a tiny x86-64 code
//   emitter for the stubs, signature scanning, and writing or allocating code.
//
//   Everything is in an anonymous namespace, so each file gets its own copy (and its own
//     __SK_SUBSYSTEM__ in the log); define that before including this.
//

#pragma once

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

// Scans only the executable sections of the game's exe, which is all these
//   signatures can match. This runs during Special K's startup, before DXGI
//   is hooked, so it has to be fast: the generic SK_ScanAligned walks every
//   committed page in the process and took ~110 ms per signature, long enough
//   for the game to create its swapchain before Special K's hooks were ready.
uint8_t*
ScanCode ( const std::vector <uint8_t>& bytes,
           const std::vector <uint8_t>& mask,
           uint8_t*                     after     = nullptr,
           bool                         code_only = true )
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
    if (code_only && (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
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
