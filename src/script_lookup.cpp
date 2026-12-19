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
// NieR:Automata - Faster Script Lookups (part of the FAR plug-in)
//
//   The game's level scripts ("hap" in its code: quest areas, enemy spawners, travel points, blocks
//     of conditions and commands) run on one thread in each update (exe+3efc70, Steam's 2026 build).
//       A condition names the function it asks by the CRC-32 of its name ("SceneStateSystem.has",
//         "QuestState.mounted"), and to call it the game looks for it from the start of a linked list
//           of all of them (exe+3d4b30; 869 in the 2026 build, in the order their static constructors
//             ran, last first).  At the Resistance Camp 43 conditions were asked a frame, 40 of them
//               SceneStateSystem.has, the 810th in the list: 35,000 entries read a frame.
//
//   FAR's lookup: a hash table of the same entries (the ids are hashes already).  The load of the
//     list's head becomes a jump to FAR's code, which loads the entry itself instead, so the game's
//       loop finds it at its first try; an id that is not in the table gets the head, and the game
//         looks for it itself.  The list is built before the game's main function and nothing in the
//           game takes entries out; if its head ever changes, FAR builds the table again.
//
//   At the Resistance Camp (4K, CPU-bound): the update 1.84 -> 1.73 ms a frame.
//
//   The jump replaces one 7-byte instruction in one aligned 8-byte store, and comes back to the
//     instruction after it: the same places whichever bytes are there.  FAR's code and table are in
//       memory near the game's, never freed, and need nothing from FAR's DLL.
//
//   FAR.Debug scripts: the table; every id in the list, and 100,000 others, looked up with FAR's code
//     and from the list's start: the two must find the same entry.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Scripts"
#endif

#include "patching.h"

#include <intrin.h>

bool __FAR_FastScripts = far_framerate_defaults.fast_scripts; // FAR.FastScripts

namespace
{
  // mov eax, [rdi+18h] (the id) | mov rbx, [the list's head] | test rbx, rbx | jz | cmp [rbx+8], eax |
  //   je | mov rbx, [rbx+10h] | test rbx, rbx | jnz | xor al, al.  Once in every 2021+ executable
  constexpr const char* lookup_pattern =
    "8B 47 18 48 8B 1D ?? ?? ?? ?? 48 85 DB 0F 84 ?? ?? ?? ?? 39 43 08 74 10 48 8B 5B 10 48 85 DB 75 F2 32 C0";

  constexpr ptrdiff_t load_offset = 3; // the head's load
  constexpr size_t    load_length = 7;

  struct entry_s
  {
    void*    vtable;
    uint32_t id;
    uint32_t pad;
    entry_s* next;
  };

  constexpr uint32_t slots     = 4096; // a power of two
  constexpr uint32_t most_used = 2048;

  // FAR's memory near the game's: the table, then the code
  constexpr size_t code_offset = slots * sizeof (entry_s *);
  constexpr size_t block_size  = code_offset + 4096;

  using lookup_pfn = entry_s* (*) (uint32_t id);

  struct
  {
    bool       searched  = false;
    bool       found     = false;
    bool       installed = false;
    bool       refused   = false;   // the list is not what FAR knows
    uint8_t*   load      = nullptr; // the head's load in the game
    entry_s**  head      = nullptr;
    uint8_t    game_code [load_length] = { };
    uint8_t    far_code  [load_length] = { };
    entry_s**  table     = nullptr;
    lookup_pfn lookup    = nullptr; // FAR's code as a function
    entry_s*   built_for = nullptr; // the head the table was built from
    uint32_t   entries   = 0;
    uint32_t   longest   = 0;       // the most slots a lookup reads
  } site;

  bool
  InImage (const void* p, size_t len)
  {
    static const auto base = reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr));
    static const auto size = reinterpret_cast <const IMAGE_NT_HEADERS *> (
      base + reinterpret_cast <const IMAGE_DOS_HEADER *> (base)->e_lfanew)->OptionalHeader.SizeOfImage;

    const auto a = reinterpret_cast <uintptr_t> (p);

    return a >= base && a + len <= base + size;
  }

  // The lookup: the id in eax, the entry (or the list's head) to rbx; every other register is kept
  void
  EmitLookup (emitter_s& e)
  {
    e.bytes ({ 0x51, 0x52 });                              // push rcx | push rdx
    e.bytes ({ 0x48, 0x8D, 0x0D }); e.rip (site.table);    // lea rcx, [table]
    e.bytes ({ 0x8B, 0xD0 });                              // mov edx, eax
    e.bytes ({ 0x81, 0xE2 }); e.i32 (slots - 1);           // and edx, slots - 1
    uint8_t* again = e.p;
    e.bytes ({ 0x48, 0x8B, 0x1C, 0xD1 });                  // mov rbx, [rcx+rdx*8]
    e.bytes ({ 0x48, 0x85, 0xDB });                        // test rbx, rbx
    uint8_t* miss = e.jcc8 (cc_e);                         // jz miss
    e.bytes ({ 0x39, 0x43, 0x08 });                        // cmp [rbx+8], eax
    uint8_t* done = e.jcc8 (cc_e);                         // je done
    e.bytes ({ 0xFF, 0xC2 });                              // inc edx
    e.bytes ({ 0x81, 0xE2 }); e.i32 (slots - 1);           // and edx, slots - 1
    e.jmp   (again);
    e.bind8 (miss);
    e.bytes ({ 0x48, 0x8B, 0x1D }); e.rip (site.head);     // mov rbx, [the list's head]
    e.bind8 (done);
    e.bytes ({ 0x5A, 0x59 });                              // pop rdx | pop rcx
  }

  bool
  Find (void)
  {
    if (site.searched)
      return site.found;

    site.searched = true;

    if (game_state.is2017 ())
      return false;

    patch_site_s lookup { "script lookup", lookup_pattern, load_offset };

    if (! FindSite (lookup))
      return false;

    // The jump must be one store
    if ((reinterpret_cast <uintptr_t> (lookup.addr) & 7) > 8 - load_length)
    {
      SK_LOGi0 (L"The script lookup can not be patched in one store: no Faster Script Lookups");
      return false;
    }

    uint8_t* block = AllocNear (reinterpret_cast <uintptr_t> (lookup.addr), block_size);

    if (block == nullptr)
      return false;

    site.load  = lookup.addr;
    site.head  = reinterpret_cast <entry_s **> (DecodeRipTarget (site.load, 3, load_length));
    site.table = reinterpret_cast <entry_s **> (block);

    memcpy (site.game_code, site.load, load_length);

    emitter_s e { block + code_offset };

    // The game's: back to the instruction after the load
    uint8_t* entry = e.p;

    EmitLookup (e);
    e.jmp      (site.load + load_length);

    // The same as a function, for FAR.Debug scripts
    while ((reinterpret_cast <uintptr_t> (e.p) & 15) != 0)
      e.bytes ({ 0xCC });

    site.lookup = reinterpret_cast <lookup_pfn> (e.p);

    e.bytes    ({ 0x53, 0x8B, 0xC1 });                     // push rbx | mov eax, ecx
    EmitLookup (e);
    e.bytes    ({ 0x48, 0x8B, 0xC3, 0x5B, 0xC3 });         // mov rax, rbx | pop rbx | ret

    SK_ReleaseAssert (e.p <= block + block_size);

    FlushInstructionCache (GetCurrentProcess (), block + code_offset, block_size - code_offset);

    const auto rel = static_cast <int32_t> (entry - (site.load + 5));

    site.far_code [0] = 0xE9;                              // jmp FAR's code | nop | nop
    memcpy (&site.far_code [1], &rel, 4);
    site.far_code [5] = 0x90;
    site.far_code [6] = 0x90;

    site.found = true;

    return true;
  }

  // The table of the list as it is now; only while the game does not jump to FAR's code
  bool
  Build (void)
  {
    memset (site.table, 0, slots * sizeof (entry_s *));

    site.entries = 0;
    site.longest = 0;

    entry_s* const head = *site.head;

    for (entry_s* e = head; e != nullptr; e = e->next)
    {
      // The game's own entries are in its image, never freed
      if ((! InImage (e, sizeof (entry_s))) || site.entries >= most_used)
      {
        SK_LOGi0 ( L"The scripts' functions are not the list FAR knows (entry %u at %p): no Faster Script Lookups",
                     site.entries, e );
        return false;
      }

      uint32_t at   = e->id & (slots - 1),
               read = 1;

      // The first entry with an id is the one the game finds
      while (site.table [at] != nullptr && site.table [at]->id != e->id)
      {
        at = (at + 1) & (slots - 1);
        ++read;
      }

      if (site.table [at] == nullptr)
        site.table [at] = e;

      site.entries += 1;
      site.longest  = std::max (site.longest, read);
    }

    site.built_for = head;

    return head != nullptr;
  }

  void
  Install (bool on)
  {
    if (on == site.installed)
      return;

    auto* const q   = reinterpret_cast <uint8_t *> (reinterpret_cast <uintptr_t> (site.load) & ~uintptr_t { 7 });
    const auto  off = site.load - q;

    DWORD old = 0;

    if (! VirtualProtect (q, 8, PAGE_EXECUTE_READWRITE, &old))
      return;

    LONG64  now;
    uint8_t bytes [8];

    memcpy (bytes, q, 8);
    memcpy (bytes + off, on ? site.far_code : site.game_code, load_length);
    memcpy (&now, bytes, 8);

    InterlockedExchange64 (reinterpret_cast <volatile LONG64 *> (q), now);

    VirtualProtect        (q, 8, old, &old);
    FlushInstructionCache (GetCurrentProcess (), q, 8);

    site.installed = on;

    if (on)
      SK_LOGi0 (L"Faster Script Lookups: on, %u functions, at most %u tries", site.entries, site.longest);
    else
      SK_LOGi0 (L"Faster Script Lookups: off");
  }
}

// The checkbox: the build has the lookup
bool
SK_FAR_Scripts_Found (void)
{
  return Find () && (! site.refused);
}

// At the end of each frame, on the render thread: no update runs
void
SK_FAR_Scripts_EndFrame (void)
{
  if (! SK_FAR_Scripts_Found ())
    return;

  // The list changed (nothing in the game does that after its start): a new table, in place of one
  //   that no thread reads by then
  if (site.installed && *site.head != site.built_for)
  {
    Install (false);
    return;
  }

  if (__FAR_FastScripts && (! site.installed))
  {
    if (site.built_for != *site.head && ! Build ())
    {
      // Too early (no functions yet), or not FAR's to touch
      site.refused = *site.head != nullptr;
      return;
    }
  }

  Install (__FAR_FastScripts);
}

// Before a reload: the game's code back
void
SK_FAR_Scripts_Shutdown (void)
{
  if (site.found)
    Install (false);
}

// FAR.Debug scripts
std::string
SK_FAR_Scripts_Status (void)
{
  if (! SK_FAR_Scripts_Found ())
    return "Faster Script Lookups: the lookup is not in this build";

  if (site.built_for == nullptr)
    return "Faster Script Lookups: off, no table yet";

  // As the game goes on from what FAR's code gives it, against the game's own way
  auto walk = [](entry_s* e, uint32_t id) -> entry_s*
  {
    while (e != nullptr && e->id != id)
      e = e->next;

    return e;
  };

  uint32_t wrong = 0, listed = 0, firsts = 0, random = 0x6D2B79F5;

  auto check = [&](uint32_t id)
  {
    entry_s* const got = site.lookup (id);

    if (walk (got, id) != walk (*site.head, id))
      ++wrong;

    if (got != nullptr && got->id == id)
      ++firsts;
  };

  for (const entry_s* e = *site.head; e != nullptr; e = e->next)
  {
    check (e->id);
    ++listed;
  }

  const uint32_t first_tries = firsts;

  check (0);
  check (UINT32_MAX);

  for (int i = 0; i < 100000; ++i)
  {
    random ^= random << 13; random ^= random >> 17; random ^= random << 5; // xorshift32
    check (random);
  }

  return std::format ( "Faster Script Lookups {}: {} functions, at most {} tries; {} ids of the list looked up "
                       "({} found at the first entry the game tries) and 100,002 others: {} found another entry than the game",
                         site.installed ? "on" : "off", site.entries, site.longest, listed, first_tries, wrong );
}
