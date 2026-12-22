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
// NieR:Automata - fixes to the 2021+ code (part of the FAR plug-in)
//
//   Finding the 2021+ code's addresses by pattern, and fixes made to it: save games written
//     by other users, the startup logos and the title screen's idle movie, the title screen's
//       scene, loading the last save at startup, windowed mode over Remote Desktop,
//         the leaderboard's range, the monitor in the options menu and the window's placement,
//           the display list after the displays change, HDR as the game started, the startup
//             window, the default keyboard layout, and the Flooded City boss's missing attack.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#include <dxgi1_6.h>



double
SK_FAR_MillisecondsSince (const LARGE_INTEGER& start)
{
  LARGE_INTEGER now, freq;

  QueryPerformanceCounter   (&now);
  QueryPerformanceFrequency (&freq);

  return 1000.0 * static_cast <double> (now.QuadPart - start.QuadPart) /
                  static_cast <double> (freq.QuadPart);
}

// Save games of other users.
//
//  Each save file holds the ID of the user that wrote it (at +4 in SlotData_#.dat,
//    at +0 in GameData.dat and SystemData.dat). After reading a slot, the game compares it to
//      the current user's and fails the read (error 7) if they differ, so the saves of another
//        user are not shown.  Saving again stamps the current user's ID.
//
//  Steam: the Steam ID, from SteamUser ()->GetSteamID ()
//   call [rax+10h] (GetSteamID) | mov rcx,[rax] | cmp [rdi],rcx | mov rcx,rbx | je ok | mov edx,7
//
//  Microsoft Store: the Xbox user ID (XUID, also the name of the save container folder),
//    from the signed-in user object; the read also succeeds if [rbx+38h] is negative
//   mov rcx,[rax+88h] | cmp [rdi],rcx | mov rdi,[rsp+178h] | je ok | cmp dword [rbx+38h],0 | jl ok
//     | mov edx,7
//
//  The je becomes a jmp, so the read always succeeds.
uint8_t* far_save_owner_je = nullptr;

void
SK_FAR_ApplySaveOwnerPatch (void)
{
  uint8_t* pJcc = far_save_owner_je;

  if (pJcc == nullptr)
    return;

  const uint8_t op =
    __FAR_ForeignSaves ? 0xEB : 0x74; // jmp : je

  if (*pJcc == op)
    return;

  DWORD dwOldProt = 0;

  if (VirtualProtect (pJcc, 1, PAGE_EXECUTE_READWRITE, &dwOldProt))
  {
    *pJcc = op;

    FlushInstructionCache (GetCurrentProcess (), pJcc, 1);
    VirtualProtect        (pJcc, 1, dwOldProt, &dwOldProt);
  }
}

// Play time and the save slots
//
//  The play time is hours (u16) and the frames of the current hour (a float, 1/60 s).  Each
//    update adds the frame step to the frames, and when a whole hour has passed moves it to the
//      hours; if the hours would pass 99 it puts them back to 99 and the frames to 215999.9375,
//        just short of the hour: the play time stops at 99:59:59.  Saves keep the play time as
//          seconds (64 bits, in each slot's header, next to its date), loading turns them back into
//            hours with no limit, and the menus print it as %02d:%02d:%02d.
//
//  The slot list of the Load, Save and Continue screens prints each slot's play time with sprintf_s
//    into a 9-byte buffer: 99:59:59 just fits, and 100 hours or more makes sprintf_s end the game (a
//      fail-fast: no crash report, from Special K or Windows).  The game never writes such a save
//        itself, but an edited save, or one from a game that counted past 99 hours (the setting
//          below, turned off), crashes those screens.  The buffer is a 16-byte stack slot (the
//            function's short strings share rbp-60h to -51h; the next local is at rbp-50h, checked
//              in Steam's 2021 and 2026 builds, their Compat exes and the Store's; the 2017 builds'
//                slot list differs), so FAR always passes 16.
//
//   lea r8,["%02d:%02d:%02d"] | mov eax,[rsi+1Ch] | xor edx,edx | mov r9d,[rsi+14h] |
//     mov [rsp+28h],eax | mov [rbp-60h],rdx | mov [rbp-58h],dl | mov edx,9 (the size)
uint8_t* far_slot_time_size = nullptr; // the slot list's buffer size: 9, FAR's 16

// Every match of a pattern, at 'offset' into it; with jcc, only where a jbe or FAR's jmp is there
static std::vector <uint8_t *>
SK_FAR_FindAllCode (const std::vector <int>& pattern, ptrdiff_t offset, bool jcc)
{
  std::vector <uint8_t> bytes (pattern.size ()),
                        mask  (pattern.size ());

  for ( size_t i = 0; i < pattern.size (); ++i )
  {
    bytes [i] = static_cast <uint8_t> (pattern [i] < 0 ? 0x00 : pattern [i]);
    mask  [i] = static_cast <uint8_t> (pattern [i] < 0 ? 0x00 : 0xFF);
  }

  std::vector <uint8_t *> found;

  for ( uint8_t* p = SK_FAR_ScanCode (bytes.data (), mask.data (), bytes.size (), nullptr, 1);
                 p != nullptr;
                 p = SK_FAR_ScanCode (bytes.data (), mask.data (), bytes.size (), p + 1, 1) )
  {
    // The jbe, or the jmp FAR made of it (a live reload keeps the game's code as it is)
    if ((! jcc) || p [offset] == 0x76 || p [offset] == 0xEB)
      found.push_back (p + offset);
  }

  return found;
}

void
SK_FAR_FixSlotPlayTime (const SK_FAR_CodeScan& scan)
{
  UNREFERENCED_PARAMETER (scan);

  // The size: 9, or FAR's 16 after a live reload
  auto slot =
    SK_FAR_FindAllCode (
      { 0x4C, 0x8D, 0x05,   -1,   -1,   -1,   -1,       // lea   r8,["%02d:%02d:%02d"]
        0x8B, 0x46, 0x1C,                               // mov   eax,[rsi+1Ch]
        0x33, 0xD2,                                     // xor   edx,edx
        0x44, 0x8B, 0x4E, 0x14,                         // mov   r9d,[rsi+14h]
        0x89, 0x44, 0x24, 0x28,                         // mov   [rsp+28h],eax
        0x48, 0x89, 0x55, 0xA0,                         // mov   [rbp-60h],rdx
        0x88, 0x55, 0xA8,                               // mov   [rbp-58h],dl
        0xBA,   -1, 0x00, 0x00, 0x00                    // mov   edx,9
      }, 0, false );

  far_slot_time_size = nullptr;

  if (slot.size () == 1)
  {
    uint8_t*    p   = slot [0];
    const char* fmt = reinterpret_cast <const char *> (p + 7 + *reinterpret_cast <int32_t *> (p + 3));

    if ((p [28] == 9 || p [28] == 16) && strcmp (fmt, "%02d:%02d:%02d") == 0)
      far_slot_time_size = p + 28;
  }

  if (far_slot_time_size != nullptr && *far_slot_time_size != 16)
  {
    DWORD dwOldProt = 0;

    if (VirtualProtect (far_slot_time_size, 1, PAGE_EXECUTE_READWRITE, &dwOldProt))
    {
      *far_slot_time_size = 16;

      FlushInstructionCache (GetCurrentProcess (), far_slot_time_size, 1);
      VirtualProtect        (far_slot_time_size, 1, dwOldProt, &dwOldProt);
    }
  }

  if (far_slot_time_size != nullptr)
    dll_log->Log (L"[ FARSaves ]  Save slots' play time: 16 bytes @ %p (the game's 9 end it at 100 hours)",
                    far_slot_time_size);
  else
    dll_log->Log (L"[ FARSaves ]  Save slots' play time not found (%zu matches)", slot.size ());
}

// Count Play Time Past 99 Hours: built and tested, then turned off (2026-12-19).  Without FAR, the
//   game crashes on its Load, Save and Continue screens with a save of over 99 hours (see above), so
//     a save that counted past them could no longer be used without FAR.
#if 0
//  The limit's jbe (over 99 hours: put them back) becomes a jmp.  The time a save spent held at
//    99:59:59 was not counted anywhere.  Offered only where the slot list's fix was found too.
//
//  Steam (2017, 2021, 2026; the Compat exes too), and one of the Microsoft Store's three play times:
//   add ax,dx | mov [hours],ax | cmp ax,63h | jbe | movss xmm0,[215999.9375] | mov eax,63h
//  The Microsoft Store's other two (updated together, the limit in r8w):
//   cmp ax,r8w | jbe | mov [hours],r8w | mov dword [frames],215999.9375
std::vector <uint8_t *> far_play_time_jbe;

void
SK_FAR_ApplyPlayTimePatch (void)
{
  const uint8_t op =
    __FAR_PlayTimePast99 ? 0xEB : 0x76; // jmp : jbe

  for ( auto* pJcc : far_play_time_jbe )
  {
    if (*pJcc == op)
      continue;

    DWORD dwOldProt = 0;

    if (VirtualProtect (pJcc, 1, PAGE_EXECUTE_READWRITE, &dwOldProt))
    {
      *pJcc = op;

      FlushInstructionCache (GetCurrentProcess (), pJcc, 1);
      VirtualProtect        (pJcc, 1, dwOldProt, &dwOldProt);
    }
  }
}

void
SK_FAR_FindPlayTimeCap (const SK_FAR_CodeScan& scan)
{
  UNREFERENCED_PARAMETER (scan);

  far_play_time_jbe.clear ();

  auto one =
    SK_FAR_FindAllCode (
      { 0x66, 0x83, 0xF8, 0x63,                         // cmp   ax,63h
          -1,   -1,                                     // jbe (or jmp)
        0xF3, 0x0F, 0x10, 0x05,   -1,   -1,   -1,   -1, // movss xmm0,[215999.9375]
        0xB8, 0x63, 0x00, 0x00, 0x00                    // mov   eax,63h
      }, 4, true );

  auto two =
    SK_FAR_FindAllCode (
      { 0x66, 0x41, 0x3B, 0xC0,                         // cmp   ax,r8w
          -1,   -1,                                     // jbe (or jmp)
        0x66, 0x44, 0x89, 0x05,   -1,   -1,   -1,   -1, // mov   [hours],r8w
        0xC7, 0x05,   -1,   -1,   -1,   -1,             // mov   dword [frames],
        0xFC, 0xEF, 0x52, 0x48                          //   215999.9375
      }, 4, true );

  // Steam: one; the Microsoft Store: one and two.  Only where the slot list can show it.
  if (far_slot_time_size != nullptr && one.size () == 1 && (two.empty () || two.size () == 2))
  {
    far_play_time_jbe = one;
    far_play_time_jbe.insert (far_play_time_jbe.end (), two.begin (), two.end ());
  }

  for ( auto* pJcc : far_play_time_jbe )
    dll_log->Log (L"[ FARSaves ]  Play time limit @ %p", pJcc);

  if (far_play_time_jbe.empty ())
    dll_log->Log (L"[ FARSaves ]  Play time limit not found (%zu, %zu matches); it stops at 99:59:59",
                    one.size (), two.size ());
}
#endif // Count Play Time Past 99 Hours

void
SK_FAR_FindSaveOwnerCheck (const SK_FAR_CodeScan& scan)
{
  uint8_t* pMatch =
    scan.find ( { 0xFF, 0x50, 0x10,             // call [rax+10h]
                  0x48, 0x8B, 0x08,             // mov  rcx,[rax]
                  0x48, 0x39, 0x0F,             // cmp  [rdi],rcx
                  0x48, 0x8B, 0xCB,             // mov  rcx,rbx
                  0x74,   -1,                   // je   ok
                  0xBA, 0x07, 0x00, 0x00, 0x00  // mov  edx,7
                }, 1, true );

  far_save_owner_je =
    pMatch != nullptr ? pMatch + 12 : nullptr;

  if (far_save_owner_je == nullptr)
  {
    pMatch =
      scan.find ( { 0x48, 0x8B, 0x88,   -1,   -1, 0x00, 0x00, // mov rcx,[rax+88h]  (XUID)
                    0x48, 0x39, 0x0F,                         // cmp [rdi],rcx
                    0x48, 0x8B, 0xBC, 0x24, -1, -1, -1, -1,   // mov rdi,[rsp+...]
                    0x74,   -1,                               // je  ok
                    0x83, 0x7B,   -1, 0x00,                   // cmp dword [rbx+38h],0
                    0x7C,   -1,                               // jl  ok
                    0xBA, 0x07, 0x00, 0x00, 0x00              // mov edx,7
                  }, 1, true );

    far_save_owner_je =
      pMatch != nullptr ? pMatch + 18 : nullptr;
  }

  if (far_save_owner_je != nullptr)
    dll_log->Log (L"[ FARSaves ]  Save owner check @ %p", far_save_owner_je);
  else
    dll_log->Log (L"[ FARSaves ]  Save owner check not found; saves of other users stay hidden");
}

// The Flooded City boss's missing attack.
//
//  In the flying fight, the boss's core (Em4000Core) goes through a fixed round of attacks, and one
//    of them, a rapid stream of 120 bullets at the player (state 5, exe+5BEA80), was only heard.  Its
//      bullets start on the plane the flight unit flies in: the game turns the place they leave the
//        core from, and the place they go to, into that plane's space, sets the part across the plane
//          to 0, and turns them back.  With the camera to the side, it does so with the transform for
//            places (exe+266190), as the core's other attacks do; but in the angled view and the one
//              from above (the fight has only the angled one) with the one for directions
//                (exe+2660D0), which leaves out where the plane is.  The bullets flew in a plane
//                  through the world's origin: at the Flooded City's height of -24 with the player at
//                    210, where they were gone after 0.28 s.  2017's debug build has the same mistake.
//
//   lea r8,[to the plane]   | lea rdx,[rsp+60h] | lea rcx,[rsp+60h] | call directions |
//   lea r8,[from the plane] | mov [rsp+64h],edi | lea rdx,[rsp+60h] | lea rcx,[rsp+60h] | call directions |
//     and both again for [rsp+50h] (rsp+60h: from, rsp+50h: to; edi is 0)
//
//  The four calls go to the transform for places instead.  The side view's code just before has the
//    same instructions (with [rsp+60h] set to 0) and calls it; the call before the four turns a
//      random offset into the world's space, a direction, and stays as it is.  The two matrices are
//        at rbp+0F0h and +0B0h, or at -10h and -50h in the Compat exes, so the calls' places differ.
static uint8_t* far_stream_calls [4] = { };     // the E8 of each call
static uint8_t* far_stream_directions = nullptr; // where the game's go
static uint8_t* far_stream_places     = nullptr; // and where they should

bool
SK_FAR_BossStreamFound (void)
{
  return far_stream_calls [0] != nullptr;
}

void
SK_FAR_ApplyBossStreamPatch (void)
{
  if (! SK_FAR_BossStreamFound ())
    return;

  for ( auto* pCall : far_stream_calls )
  {
    const int32_t rel =
      static_cast <int32_t> ((__FAR_FixBossStream ? far_stream_places : far_stream_directions) - (pCall + 5));

    SK_FAR_PatchCode (pCall + 1, reinterpret_cast <const uint8_t *> (&rel), sizeof (rel));
  }
}

void
SK_FAR_FindBossStream (const SK_FAR_CodeScan& scan)
{
  auto target = [](const uint8_t* pCall)
  {
    int32_t rel;
    memcpy (&rel, pCall + 1, 4);

    return const_cast <uint8_t *> (pCall) + 5 + rel;
  };

  // The angled view's second call, from its mov [rsp+64h],edi: the only such code
  uint8_t* pAngled =
    scan.find ( { 0x89, 0x7C, 0x24, 0x64,       // mov  [rsp+64h],edi
                  0x48, 0x8D, 0x54, 0x24, 0x60, // lea  rdx,[rsp+60h]
                  0x48, 0x8D, 0x4C, 0x24, 0x60, // lea  rcx,[rsp+60h]
                  0xE8                          // call directions
                }, 1, true );

  std::vector <uint8_t *> calls;
  uint8_t                *pSide   = nullptr,
                         *pOffset = nullptr;

  if (pAngled != nullptr)
  {
    // All four: lea rdx,[rsp+n] | lea rcx,[rsp+n] | call, n = 60h or 50h
    for ( uint8_t* p = pAngled - 0x20; p < pAngled + 0x40; ++p )
    {
      if ( p [0] == 0x48 && p [1] == 0x8D && p [2] == 0x54 && p [3] == 0x24 && (p [4] == 0x60 || p [4] == 0x50) &&
           p [5] == 0x48 && p [6] == 0x8D && p [7] == 0x4C && p [8] == 0x24 &&  p [9] == p [4] && p [10] == 0xE8 )
        calls.push_back (p + 10);
    }

    // The side view's second call, the same but for mov [rsp+60h],edi
    for ( uint8_t* p = pAngled - 0xE0; p < pAngled - 0x60; ++p )
    {
      if (memcmp (p, "\x89\x7C\x24\x60\x48\x8D\x54\x24\x60\x48\x8D\x4C\x24\x60\xE8", 15) == 0)
        pSide = p + 14;
    }

    // The random offset's: lea rdx,[rbp-80h] | lea rcx,[rbp-80h] | call directions
    for ( uint8_t* p = pAngled - 0x60; p < pAngled - 0x30; ++p )
    {
      if (memcmp (p, "\x48\x8D\x55\x80\x48\x8D\x4D\x80\xE8", 9) == 0)
        pOffset = p + 8;
    }
  }

  bool found =
    calls.size () == 4 && pSide != nullptr && pOffset != nullptr && target (pSide) != target (pOffset);

  if (found)
  {
    far_stream_places     = target (pSide);
    far_stream_directions = target (pOffset);

    // FAR's if this is a live reload: the game's code stays as it is
    for ( auto* pCall : calls )
      found = found && (target (pCall) == far_stream_directions || target (pCall) == far_stream_places);
  }

  if (found)
  {
    std::copy (calls.begin (), calls.end (), far_stream_calls);

    dll_log->Log ( L"[ FARFixes ]  The Flooded City boss's rapid stream @ %p (transforms: %p, for places %p)",
                     calls [0], far_stream_directions, far_stream_places );
  }

  else
    dll_log->Log (L"[ FARFixes ]  The Flooded City boss's rapid stream was not found; it stays unseen");
}

// Startup logos and the title screen's idle movie.
//
//  Logos: the startup loop calls updateLogoSequence (a state machine that plays
//    movie_logo/logo_01.usm and logo_02.usm) and moves on once it returns 1:
//
//   mov rcx,rbx | call updateLogoSequence | test eax,eax | je | inc [rbx] | mov [rbx+4],1 |
//     mov rax,[rdi+120h]
//
//  The call becomes mov eax,1, so the loop goes on as if the logos had finished (it still
//    waits for its loading steps).
//
//  Idle movie: while the title screen waits for input it adds the frame's time step (60 per
//    second) to a timer at +954h and, past 1800 (30 s), switches to mode 12, which queues the
//      intro movie (event 1400h / 1402h):
//
//   addss xmm0,[rbx+954h] | comiss xmm0,[1800.0] | movss [rbx+954h],xmm0 | jbe skip |
//     mov eax,[rbx] | mov [rbx+8],eax
//
//  The jbe becomes a jmp, so the timer never switches to the movie.
uint8_t* far_logo_call   = nullptr;
static uint8_t  far_logo_orig [5] = { };
uint8_t* far_idle_jbe    = nullptr;

void
SK_FAR_PatchCode (uint8_t* pAddr, const uint8_t* pBytes, size_t len)
{
  if (pAddr == nullptr || memcmp (pAddr, pBytes, len) == 0)
    return;

  DWORD dwOldProt = 0;

  if (VirtualProtect (pAddr, len, PAGE_EXECUTE_READWRITE, &dwOldProt))
  {
    memcpy (pAddr, pBytes, len);

    FlushInstructionCache (GetCurrentProcess (), pAddr, len);
    VirtualProtect        (pAddr, len, dwOldProt, &dwOldProt);
  }
}

// The title screen's scene.
//
//  The game picks it from the endings in its system data, GameData.dat: GetSystemFlag (n) reads
//    bit n of the flags at +190h of its block (+198h in the file, the highest bit first).  Bits 0-3
//      are Endings A-D; bit 4 is set by the save after the Ending E credits.
//
//  Scene: the title screen's setup (step 0 of its update, also called from the main menu) picks
//    one of three: 0Ch, the starry night with a sword in water, after Ending E; else 0Bh, the field
//      of white flowers at night, after Ending B; else 0Ah, the ruined city in sepia.  Other numbers
//        show only the sky, without the logo:
//
//   mov ecx,4 | call GetSystemFlag | test eax,eax | je | mov ebx,0Ch | jmp set | mov ecx,1 |
//     call GetSystemFlag | xor ebx,ebx | test eax,eax | setne bl | add ebx,0Ah | set: mov ecx,ebx
//
//  The first two instructions (10 bytes) become mov ebx,<scene> | jmp set.  At "Press Any Button"
//    (step 6), setting the step back to 0 runs the setup again: the logo comes in again and the new
//      scene replaces the old one.  The pattern leaves out the bytes FAR changes, so a reload of FAR
//        finds it again.
//
//  Only the scenes the player has unlocked can be picked: the ruined city, the flower field after
//    Ending B, the starry night after Ending E; a pick the player does not have leaves the game's
//      own.  FAR starts before the game reads GameData.dat, so the title screen's update checks the
//        pick again before its setup (step 0), when the endings are known.
using SK_FAR_GetSystemFlag_pfn = int (__fastcall *)(int flag);

static uint8_t*                 far_title_scene_site      = nullptr; // mov ecx,4 | call GetSystemFlag
static uint8_t                  far_title_scene_orig [10] = { };
static SK_FAR_GetSystemFlag_pfn far_get_system_flag       = nullptr;
static int                      far_title_scene_picked    = -1;      // FAR.TitleBackground when last applied
static int                      far_title_scene_applied   = -1;      // The scene in the code now (0: the game's)
static volatile LONG            far_title_rerun           = 0;       // Run the title screen's setup again
static SRWLOCK                  far_title_scene_lock      = SRWLOCK_INIT; // The render thread and the game's both apply

// The scene (1-3: city, flowers, stars) the game picks now, or 0
static int
SK_FAR_GameTitleScene (void)
{
  if (far_get_system_flag == nullptr)
    return 0;

  return far_get_system_flag (4) ? 3 :
         far_get_system_flag (1) ? 2 : 1;
}

// Whether the player has unlocked a scene (1-3): the ending that brings it to the title screen
static bool
SK_FAR_TitleSceneUnlocked (int scene)
{
  if (far_get_system_flag == nullptr)
    return false;

  switch (scene)
  {
    case 1:  return true;                         // The ruined city, from the start
    case 2:  return far_get_system_flag (1) != 0; // The flower field, after Ending B
    case 3:  return far_get_system_flag (4) != 0; // The starry night, after Ending E
    default: return false;
  }
}

// The scene FAR puts in the code: the one picked if the player has it, else the game's own (0)
static int
SK_FAR_TitleSceneInEffect (void)
{
  const int scene = std::clamp (__FAR_TitleBackground, 0, 3);

  return SK_FAR_TitleSceneUnlocked (scene) ? scene : 0;
}

static void
SK_FAR_ApplyTitleChoices (void)
{
  if (far_title_scene_site == nullptr)
    return;

  AcquireSRWLockExclusive (&far_title_scene_lock);

  __FAR_TitleBackground = std::clamp (__FAR_TitleBackground, 0, 3);

  const int scene = SK_FAR_TitleSceneInEffect ();

  uint8_t code [10] = { 0xBB, static_cast <uint8_t> (0x09 + scene), 0x00, 0x00, 0x00, // mov ebx,<scene>
                        0xE9, 0x1F, 0x00, 0x00, 0x00 };                              // jmp set

  SK_FAR_PatchCode (far_title_scene_site, scene == 0 ? far_title_scene_orig : code, 10);

  // On the title screen, the new scene is shown at once if it is another one
  if (far_title_scene_applied != -1)
  {
    const int game   = SK_FAR_GameTitleScene ();
    const int before = far_title_scene_applied != 0 ? far_title_scene_applied : game;
    const int after  = scene                   != 0 ? scene                   : game;

    if (before != after || game == 0)
      InterlockedExchange (&far_title_rerun, 1);
  }

  far_title_scene_picked  = __FAR_TitleBackground;
  far_title_scene_applied = scene;

  ReleaseSRWLockExclusive (&far_title_scene_lock);
}

// Changes made in the console (FAR.TitleBackground): between frames, while the game's threads wait
//   for the render thread
void
SK_FAR_TitleChoices_EndFrame (void)
{
  if (far_title_scene_site == nullptr || __FAR_TitleBackground == far_title_scene_picked)
    return;

  SK_FAR_ApplyTitleChoices ();

  far_title_background->store (__FAR_TitleBackground);
}

// The title screen's update, before the game's: before its setup, the pick follows the endings the
//   player has; at "Press Any Button", the setup runs again for a new scene
static void
SK_FAR_TitleScene_Update (uint8_t* pTitle)
{
  if (far_title_scene_site == nullptr)
    return;

  int step = -1;

  __try
  {
    step = *reinterpret_cast <volatile int *> (pTitle + 4);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return;
  }

  // Step 0: the setup is about to run, with the scene in the code now
  if (step == 0)
  {
    if (SK_FAR_TitleSceneInEffect () != far_title_scene_applied)
      SK_FAR_ApplyTitleChoices ();

    InterlockedExchange (&far_title_rerun, 0);
  }

  // Step 6, after a change: the setup runs again; 1-5: it may have picked the old scene, so again
  //   at step 6
  else if (step == 6 && ReadAcquire (&far_title_rerun) != 0)
  {
    __try
    {
      *reinterpret_cast <volatile int *> (pTitle + 4) = 0;
    }

    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return;
    }

    InterlockedExchange (&far_title_rerun, 0);

    dll_log->Log (L"[FAR Title ]  Title screen set up again for its new scene");
  }
}

void
SK_FAR_ApplyTitlePatches (void)
{
  if (far_logo_call != nullptr)
  {
    static const uint8_t mov_eax_1 [5] = { 0xB8, 0x01, 0x00, 0x00, 0x00 };

    SK_FAR_PatchCode (far_logo_call, __FAR_SkipLogos ? mov_eax_1 : far_logo_orig, 5);
  }

  if (far_idle_jbe != nullptr)
  {
    const uint8_t op = __FAR_NoIdleMovie ? 0xEB : 0x76; // jmp : jbe

    SK_FAR_PatchCode (far_idle_jbe, &op, 1);
  }

  SK_FAR_ApplyTitleChoices ();
}

void
SK_FAR_FindTitlePatches (const SK_FAR_CodeScan& scan)
{
  uint8_t* pLogo =
    scan.find ( { 0x48, 0x8B, 0xCB,                   // mov  rcx,rbx
                  0xE8,   -1,   -1,   -1,   -1,       // call updateLogoSequence
                  0x85, 0xC0,                         // test eax,eax
                  0x74, 0x09,                         // je
                  0xFF, 0x03,                         // inc  dword ptr [rbx]
                  0xC7, 0x43, 0x04, 0x01, 0x00, 0x00, 0x00, // mov dword ptr [rbx+4],1
                  0x48, 0x8B, 0x87, 0x20, 0x01, 0x00, 0x00  // mov  rax,[rdi+120h]
                }, 1, true );

  if (pLogo != nullptr)
  {
    far_logo_call = pLogo + 3;
    memcpy (far_logo_orig, far_logo_call, 5);

    dll_log->Log (L"[FAR Title ]  Startup logo sequence call @ %p", far_logo_call);
  }
  else
    dll_log->Log (L"[FAR Title ]  Startup logo sequence call not found; logos stay");

  uint8_t* pIdle =
    scan.find ( { 0xF3, 0x0F, 0x58, 0x83, 0x54, 0x09, 0x00, 0x00, // addss xmm0,[rbx+954h]
                  0x0F, 0x2F, 0x05,   -1,   -1,   -1,   -1,       // comiss xmm0,[1800.0]
                  0xF3, 0x0F, 0x11, 0x83, 0x54, 0x09, 0x00, 0x00, // movss [rbx+954h],xmm0
                  0x76,   -1,                                     // jbe   skip
                  0x8B, 0x03,                                     // mov   eax,[rbx]
                  0x89, 0x43, 0x08                                // mov   [rbx+8],eax
                }, 1, true );

  far_idle_jbe =
    pIdle != nullptr ? pIdle + 23 : nullptr;

  if (far_idle_jbe != nullptr)
    dll_log->Log (L"[FAR Title ]  Title idle movie timer @ %p", far_idle_jbe);
  else
    dll_log->Log (L"[FAR Title ]  Title idle movie timer not found; the intro still plays when idle");

  // The scene's pick, from the je after the first call on (the 10 bytes before it may be FAR's)
  uint8_t* pScene =
    scan.find ( { 0x85, 0xC0,                         // test eax,eax
                  0x74, 0x07,                         // je
                  0xBB, 0x0C, 0x00, 0x00, 0x00,       // mov  ebx,0Ch
                  0xEB, 0x14,                         // jmp  set
                  0xB9, 0x01, 0x00, 0x00, 0x00,       // mov  ecx,1
                  0xE8,   -1,   -1,   -1,   -1,       // call GetSystemFlag
                  0x33, 0xDB,                         // xor  ebx,ebx
                  0x85, 0xC0,                         // test eax,eax
                  0x0F, 0x95, 0xC3,                   // setne bl
                  0x83, 0xC3, 0x0A,                   // add  ebx,0Ah
                  0x8B, 0xCB                          // set: mov ecx,ebx
                }, 1, true );

  if (pScene != nullptr)
  {
    uint8_t* pSite = pScene - 10;
    uint8_t* pFlag = pScene + 21 + *reinterpret_cast <int32_t *> (pScene + 17);

    // The game's: mov ecx,4 | call GetSystemFlag; or FAR's: mov ebx,<scene> | jmp set
    const bool game =
      pSite [0] == 0xB9 && *reinterpret_cast <uint32_t *> (pSite + 1) == 4 && pSite [5] == 0xE8 &&
      pSite + 10 + *reinterpret_cast <int32_t *> (pSite + 6) == pFlag;

    const bool ours =
      pSite [0] == 0xBB && pSite [1] >= 0x0A && pSite [1] <= 0x0C && pSite [5] == 0xE9 &&
      *reinterpret_cast <int32_t *> (pSite + 6) == 0x1F;

    // GetSystemFlag: mov r8d,ecx | cmp ecx,-1
    static const uint8_t flag_start [6] = { 0x44, 0x8B, 0xC1, 0x83, 0xF9, 0xFF };

    if ((game || ours) && memcmp (pFlag, flag_start, 6) == 0)
    {
      const int32_t call = static_cast <int32_t> (pFlag - (pSite + 10));

      far_title_scene_orig [0] = 0xB9;
      far_title_scene_orig [1] = 0x04;
      far_title_scene_orig [2] = 0x00;
      far_title_scene_orig [3] = 0x00;
      far_title_scene_orig [4] = 0x00;
      far_title_scene_orig [5] = 0xE8;
      memcpy (far_title_scene_orig + 6, &call, 4);

      far_title_scene_site = pSite;
      far_get_system_flag  = reinterpret_cast <SK_FAR_GetSystemFlag_pfn> (pFlag);
    }
  }

  if (far_title_scene_site != nullptr)
    dll_log->Log (L"[FAR Title ]  Title scene choice @ %p", far_title_scene_site);
  else
    dll_log->Log (L"[FAR Title ]  Title scene choice not found; the game picks the title screen's scene");
}

// Loading the last save at startup.
//
//  The title screen's update (this = the title screen, [this+4] its step): at startup it goes
//    from step 0 (setup) to 4, which waits for the title screen to load (the first loading
//      screen), then 5, and 6 plays the main menu's animation and waits for a button.  The system
//        and game data have been read before step 4.  The load starts in step 4, so the main menu
//          never shows.
//
//  The save system's "load and play" (exe+9c6b90, ecx = slot 0-3) is what the game uses to load
//    the save again, for example after a death: it sets the load-and-play flags, slot and mode 4,
//      and the save system then reads SlotData_<slot>.dat into the live save and asks for a
//        phase change to the phase in it, as the title menu's Load does.  It does nothing while
//          the save system is busy, so the mode it sets tells whether the load started; if not,
//            FAR tries again on the next frame, until the title screen takes a button (step 7).
//
//   push rbx | sub rsp,20h | mov eax,[busy] | mov ebx,ecx | test eax,eax | je | js | cmp ebx,4 | jae
//     ... | mov [mode],4 (+44h)
//
//  The slot is the SlotData_<n>.dat written last: the game saves (and autosaves) into the slot
//    that was loaded, so that is the slot last played.  Holding Shift as the title screen comes
//      up stays at the title screen.
using SK_FAR_TitleUpdate_pfn = void (__fastcall *)(uint8_t* pTitle);

static SK_FAR_TitleUpdate_pfn SK_FAR_TitleUpdate_Original = nullptr;
       SK_FAR_LoadAndPlay_pfn SK_FAR_LoadAndPlay          = nullptr;
static bool                   far_auto_load_done          = false; // Once per game start
       int                    far_auto_load_slot          = -1;    // The slot loaded, for the control panel
static volatile int*          far_save_mode               = nullptr; // The save system's mode: 4 while it loads a slot
static volatile LONG          far_patching                = 0;       // FAR's patching still running on other threads

void
SK_FAR_Patching_Begin (void)
{
  InterlockedIncrement (&far_patching);
}

void
SK_FAR_Patching_End (void)
{
  InterlockedDecrement (&far_patching);
}


// The SlotData_<n>.dat written last, or -1 without any
static int
SK_FAR_LastSaveSlot (void)
{
  const std::wstring folder = SK_FAR_DebugTools_SaveFolder ();

  int      slot = -1;
  FILETIME newest { };

  for (int i = 0; i < 3; ++i)
  {
    WIN32_FILE_ATTRIBUTE_DATA attrs { };

    if (! GetFileAttributesExW ((folder + SK_FormatStringW (L"SlotData_%d.dat", i)).c_str (),
                                  GetFileExInfoStandard, &attrs))
      continue;

    if (slot == -1 || CompareFileTime (&attrs.ftLastWriteTime, &newest) > 0)
    {
      slot   = i;
      newest = attrs.ftLastWriteTime;
    }
  }

  return slot;
}

static void
__fastcall
SK_FAR_TitleUpdate_Detour (uint8_t* pTitle)
{
  SK_FAR_TitleScene_Update (pTitle);

  SK_FAR_TitleUpdate_Original (pTitle);

  if (far_auto_load_done || SK_FAR_LoadAndPlay == nullptr)
    return;

  int step = -1;

  __try
  {
    step = *reinterpret_cast <int *> (pTitle + 4);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return;
  }

  if (step > 6)                 // The title screen took a button: the player is at the menu
    far_auto_load_done = true;

  if (step < 4 || step > 6)
    return;

  if (! __FAR_AutoLoad)
  {
    far_auto_load_done = true;
    return;
  }

  if (GetAsyncKeyState (VK_SHIFT) & 0x8000)
  {
    far_auto_load_done = true;
    dll_log->Log (L"[FAR Title ]  Shift held: staying at the title screen");
    return;
  }

  static int slot = -2;

  if (slot == -2)
    slot = SK_FAR_LastSaveSlot ();

  if (slot < 0)
  {
    far_auto_load_done = true;
    dll_log->Log (L"[FAR Title ]  No save to load; staying at the title screen");
    return;
  }

  // Not into a game that FAR is still patching (the frame-rate fixes and input patches go in
  //   on their own thread): again on the next frame
  if (ReadAcquire (&far_patching) > 0)
  {
    static bool logged = false;

    if (! std::exchange (logged, true))
      dll_log->Log (L"[FAR Title ]  Loading the last save once FAR's patches are in");

    return;
  }

  SK_FAR_LoadAndPlay (slot);

  if (*far_save_mode != 4)      // The save system was busy: again on the next frame
    return;

  far_auto_load_done = true;
  far_auto_load_slot = slot;

  dll_log->Log (L"[FAR Title ]  Loading save slot %d (the one written last), title screen step %d", slot, step);
}

void
SK_FAR_FindAutoLoad (const SK_FAR_CodeScan& scan)
{
  uint8_t* pTitle =
    scan.find ( { 0x40, 0x53,                               // push   rbx
                  0x48, 0x83, 0xEC, 0x20,                   // sub    rsp,20h
                  0x48, 0x8B, 0x51, 0x20,                   // mov    rdx,[rcx+20h]
                  0x48, 0x8B, 0xD9,                         // mov    rbx,rcx
                  0x48, 0x85, 0xD2,                         // test   rdx,rdx
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0x48, 0x63, 0x41, 0x04,                   // movsxd rax,[rcx+4]
                  0x48, 0x89, 0x74, 0x24, 0x38,             // mov    [rsp+38h],rsi
                  0x33, 0xF6,                               // xor    esi,esi
                  0x83, 0xF8, 0x08                          // cmp    eax,8
                }, 1, true );

  uint8_t* pLoad =
    scan.find ( { 0x40, 0x53,                               // push   rbx
                  0x48, 0x83, 0xEC, 0x20,                   // sub    rsp,20h
                  0x8B, 0x05,   -1,   -1,   -1,   -1,       // mov    eax,[busy]
                  0x8B, 0xD9,                               // mov    ebx,ecx
                  0x85, 0xC0,                               // test   eax,eax
                  0x74, 0x02,                               // je
                  0x78, 0x4C,                               // js
                  0x83, 0xFB, 0x04,                         // cmp    ebx,4
                  0x73, 0x47                                // jae
                }, 1, true );

  // The title screen's scene choice needs the update (it checks the endings there); loading the
  //   last save needs the save system too
  if (pLoad == nullptr)
    dll_log->Log (L"[FAR Title ]  Save loading not found; no loading the last save");

  // mov dword ptr [mode],4
  else if (pLoad [0x44] != 0xC7 || pLoad [0x45] != 0x05 || *reinterpret_cast <uint32_t *> (pLoad + 0x4A) != 4)
    dll_log->Log (L"[FAR Title ]  Save system mode not found; no loading the last save");

  else
  {
    far_save_mode =
      reinterpret_cast <volatile int *> (pLoad + 0x4E + *reinterpret_cast <int32_t *> (pLoad + 0x46));

    SK_FAR_LoadAndPlay =
      reinterpret_cast <SK_FAR_LoadAndPlay_pfn> (pLoad);
  }

  // A reload of FAR is not a game start: the game is past its title screen, or the player is at it
  far_auto_load_done = SK_FAR_Reloaded;

  if ( pTitle != nullptr &&
       MH_OK ==
         SK_CreateFuncHook ( L"NieR:Automata Title Screen Update", pTitle,
                               SK_FAR_TitleUpdate_Detour,
         static_cast_p2p <void> (&SK_FAR_TitleUpdate_Original) ) &&
       MH_OK == SK_EnableHook (pTitle) )
  {
    dll_log->Log (L"[FAR Title ]  Title screen update @ %p, load and play @ %p", pTitle, SK_FAR_LoadAndPlay);
    return;
  }

  dll_log->Log (L"[FAR Title ]  Title screen update not found; no loading the last save, and the game picks "
                L"the title screen's scene");

  SK_FAR_LoadAndPlay = nullptr;

  // Without the update, FAR could not tell which scenes the player has
  if (far_title_scene_site != nullptr)
  {
    SK_FAR_PatchCode (far_title_scene_site, far_title_scene_orig, 10);

    far_title_scene_site = nullptr;
  }
}

// Windowed mode in a remote desktop session.
//
//  At startup the game asks GetSystemMetrics (SM_REMOTESESSION) and, in a remote session,
//    sets the display mode to 2 (a borderless window at the desktop size) whatever the saved
//      mode is. Its options menu only does that for modes other than 1 (windowed), so a
//        windowed game gets the desktop size only when it starts. Here the startup code
//          passes the saved mode instead, so mode 0 still becomes 2 but windowed stays windowed:
//
//   test eax,eax | je | cmp [mode],ebx | jne x | lea ecx,[rbx+2] | mov [mode],2 | call set | ...
//     x: lea ecx,[rbx+2] | call set | mov [saved],2 | mov ecx,2 | call set
//
//  The last mov ecx,2 becomes mov ecx,[mode] (the slot is [rsp+58h] in the Steam builds and
//    [rbp-10h] in the Microsoft Store one, so it is taken from the cmp).
void
SK_FAR_FixRemoteWindowedMode (const SK_FAR_CodeScan& scan)
{
  uint8_t* pTail =
    scan.find ( { 0x8D, 0x4B, 0x02,                         // lea  ecx,[rbx+2]
                  0xE8,   -1,   -1,   -1,   -1,             // call set display mode
                  0xC7, 0x05,   -1,   -1,   -1,   -1,       // mov  [saved mode],2
                  0x02, 0x00, 0x00, 0x00,
                  0xB9, 0x02, 0x00, 0x00, 0x00,             // mov  ecx,2
                  0xE8                                      // call set display mode
                }, 1, true );

  uint8_t* pMov = nullptr;
  uint8_t  mov [5] = { 0x8B, 0, 0x90, 0x90, 0x90 };         // mov ecx,[mode] | nop...

  // The cmp [mode],ebx that follows the first GetSystemMetrics: test eax,eax | je | cmp
  for (uint8_t* p = pTail; p != nullptr && p > pTail - 0x60; --p)
  {
    if (p [0] == 0x85 && p [1] == 0xC0 && p [2] == 0x74 && p [4] == 0x39)
    {
      const uint8_t modrm = p [5];
      const uint8_t md    = modrm >> 6;
      const uint8_t rm    = modrm & 7;

      if (md != 1 || ((modrm >> 3) & 7) != 3)               // [base+disp8], ebx
        break;

      const size_t len = (rm == 4) ? 3 : 2;                 // modrm (+ SIB) + disp8

      mov [1] = static_cast <uint8_t> ((modrm & 0xC7) | 0x08); // reg = ecx
      memcpy (&mov [2], &p [6], len - 1);

      pMov = pTail + 18;
      break;
    }
  }

  if (pMov == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Remote session display mode check not found; windowed mode stays a desktop-sized window over remote desktop");
    return;
  }

  SK_FAR_PatchCode (pMov, mov, 5);

  dll_log->Log (L"[FAR Window]  Windowed mode kept in remote sessions @ %p", pMov);
}

// Steam leaderboard range off by one (the Ending E crash at about the 21st death).
//
//  The game's network messages (the player messages shown in Ending E, among others) are
//    Steam leaderboard entries. A global read of `count` entries from the 0-based `start`
//      asks Steam for ranks start .. start + count, but Steam's ranks begin at 1 and its
//        range includes both ends, so a full board returns count + 1 entries once start
//          is above 0. The result handler stores every entry into an array allocated for
//            `count` (heap corruption), and the Ending E message reader then copies all of
//              them into a 100-entry stack buffer (stack cookie failure).
//
//   Ending E reads 100 messages at a time and reads again when fewer than 13 are left
//     (5 are used per death). The first read, ranks 0-100, gets 100 (there is no rank 0);
//       the second, ranks 100-200, gets 101 (and repeats rank 100).
//
//   mov ecx,[rbx+44h] | mov eax,1 | mov [rbx+0ACh],ecx | add ecx,[rbx+48h] |
//     mov [rbx+0B0h],ecx | mov dword ptr [rbx+0A8h],0
//
//  The range becomes start + 1 .. start + count (1-100, 101-200, ...):
//   lea edx,[rcx+1] | mov [rbx+0ACh],edx | add ecx,[rbx+48h] | mov [rbx+0B0h],ecx |
//     and dword ptr [rbx+0A8h],0      (edx is free: the function returns right after)
void
SK_FAR_FixLeaderboardRange (const SK_FAR_CodeScan& scan)
{
  uint8_t* pMatch =
    scan.find ( { 0x8B, 0x4B, 0x44,                         // mov ecx,[rbx+44h]
                  0xB8, 0x01, 0x00, 0x00, 0x00,             // mov eax,1
                  0x89, 0x8B, 0xAC, 0x00, 0x00, 0x00,       // mov [rbx+0ACh],ecx
                  0x03, 0x4B, 0x48,                         // add ecx,[rbx+48h]
                  0x89, 0x8B, 0xB0, 0x00, 0x00, 0x00,       // mov [rbx+0B0h],ecx
                  0xC7, 0x83, 0xA8, 0x00, 0x00, 0x00,
                              0x00, 0x00, 0x00, 0x00        // mov dword ptr [rbx+0A8h],0
                }, 1, true );

  if (pMatch == nullptr)
  {
    dll_log->Log (L"[ FAR Net  ]  Leaderboard range not found; not fixed");
    return;
  }

  static constexpr uint8_t fix [] = {
    0x8D, 0x51, 0x01,                         // lea edx,[rcx+1]
    0x89, 0x93, 0xAC, 0x00, 0x00, 0x00,       // mov [rbx+0ACh],edx
    0x03, 0x4B, 0x48,                         // add ecx,[rbx+48h]
    0x89, 0x8B, 0xB0, 0x00, 0x00, 0x00,       // mov [rbx+0B0h],ecx
    0x83, 0xA3, 0xA8, 0x00, 0x00, 0x00, 0x00  // and dword ptr [rbx+0A8h],0
  };

  static_assert (sizeof (fix) == 25, "Must replace exactly the 25 bytes after mov eax,1");

  uint8_t* pPatch = pMatch + 8;
  DWORD    dwOldProt = 0;

  if (VirtualProtect (pPatch, sizeof (fix), PAGE_EXECUTE_READWRITE, &dwOldProt))
  {
    memcpy (pPatch, fix, sizeof (fix));

    FlushInstructionCache (GetCurrentProcess (), pPatch, sizeof (fix));
    VirtualProtect        (pPatch, sizeof (fix), dwOldProt, &dwOldProt);

    dll_log->Log (L"[ FAR Net  ]  Leaderboard range fixed @ %p", pPatch);
  }
}

// Display choice kept in sync between Graphic.ini and SystemData.dat.
//
//  The game stores the display twice. Graphic.ini has the graphics card and monitor by
//    name, and startup uses only that: the device, window and fullscreen go to the
//      display it names (the first one if the name is not found). SystemData.dat has the
//        same choice as a position in the game's list (card << 8 | monitor, at +18h), and
//          only the options menu uses it: a new choice that equals it counts as unchanged
//            and is ignored. Only confirming a change in the menu writes it.
//
//  When monitors are reconnected or the list order changes, Graphic.ini keeps finding
//    the monitor by name while the position in SystemData.dat goes stale. From then on
//      the display at that stale position cannot be chosen in the menu; the only way out
//        was to choose some other display, then the wanted one, and restart.
//
//  Once at startup (first frame: SystemData.dat is loaded and the display is set up), the
//    position is set to the display manager's selected pair (+120h card, +124h monitor),
//      the display in use, which is also what is written back to Graphic.ini on exit.
//
//  After that, whenever the game's window moves to another monitor than the one it was on
//    at the first frame (dragged, snapped or moved by Windows or Special K), the new monitor becomes both the current pair (+118h,
//      what the options menu shows) and the selected pair (+120h, saved by name to
//        Graphic.ini on exit), and the SystemData.dat position follows, to be written with
//          the next SystemData.dat save. The monitor is matched by the desktop rectangle of
//            each output in the game's own list (+A4h), so the numbers are the game's.
//
//   options menu:  shl eax,8 | or eax,[rdi+78h] | cmp [SystemData+18h],eax
//   renderer:      mov rcx,[renderer] | ... | mov rcx,[rcx+displayMgr] | ... | call [rax+190h]
//   list layout:   movsxd rax,[rdi+120h] | imul r8,rax,118h | add r8,[rdi+128h] |
//                    movsxd rax,[rdi+124h] | imul rbx,rax,0B8h | add rbx,[r8+108h]
//                  (Graphic.ini save: cards of 118h at +128h, their monitors of B8h at +108h)
static int*      far_sysdata_display = nullptr;
static uint8_t** far_renderer_ptr    = nullptr;
static int32_t   far_display_mgr_ofs = 0;
static bool      far_display_layout  = false; // the list layout above was found
static bool      far_display_synced  = false; // the first-frame sync has run
static int       far_display_applied = -1;    // SystemData position last set here

void
SK_FAR_FindDisplayIndex (const SK_FAR_CodeScan& scan)
{
  uint8_t* pCmp =
    scan.find ( { 0xC1, 0xE0, 0x08,                         // shl eax,8
                  0x0B, 0x47, 0x78,                         // or  eax,[rdi+78h]
                  0x39, 0x05,   -1,   -1,   -1,   -1        // cmp [SystemData+18h],eax
                }, 1, true );

  uint8_t* pWrap =
    scan.find ( { 0x48, 0x83, 0xEC, 0x28,                   // sub  rsp,28h
                  0x48, 0x8B, 0xD1,                         // mov  rdx,rcx
                  0x48, 0x8B, 0x0D,   -1,   -1,   -1,   -1, // mov  rcx,[renderer]
                  0x48, 0x85, 0xC9,                         // test rcx,rcx
                  0x75,   -1,                               // jne
                  0x33, 0xC0,                               // xor  eax,eax
                  0x48, 0x83, 0xC4, 0x28,                   // add  rsp,28h
                  0xC3,                                     // ret
                  0x48, 0x8B, 0x89,   -1,   -1,   -1,   -1, // mov  rcx,[rcx+displayMgr]
                  0x48, 0x85, 0xC9,                         // test rcx,rcx
                  0x74,   -1,                               // je
                  0x48, 0x8B, 0x01,                         // mov  rax,[rcx]
                  0xFF, 0x90, 0x90, 0x01, 0x00, 0x00        // call [rax+190h] (current pair)
                }, 1, true );

  if (pCmp == nullptr || pWrap == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Display index in SystemData not found; not kept in sync");
    return;
  }

  far_sysdata_display =
    reinterpret_cast <int *> (pCmp + 12 + *reinterpret_cast <int32_t *> (pCmp + 8));
  far_renderer_ptr =
    reinterpret_cast <uint8_t **> (pWrap + 14 + *reinterpret_cast <int32_t *> (pWrap + 10));
  far_display_mgr_ofs =
    *reinterpret_cast <int32_t *> (pWrap + 29);

  far_display_layout =
    nullptr != scan.find ( { 0x48, 0x63, 0x87, 0x20, 0x01, 0x00, 0x00,     // movsxd rax,[rdi+120h]
                             0x4C, 0x69, 0xC0, 0x18, 0x01, 0x00, 0x00,     // imul   r8,rax,118h
                             0x4C, 0x03, 0x87, 0x28, 0x01, 0x00, 0x00,     // add    r8,[rdi+128h]
                             0x48, 0x63, 0x87, 0x24, 0x01, 0x00, 0x00,     // movsxd rax,[rdi+124h]
                             0x48, 0x69, 0xD8, 0xB8, 0x00, 0x00, 0x00,     // imul   rbx,rax,0B8h
                             0x49, 0x03, 0x98, 0x08, 0x01, 0x00, 0x00      // add    rbx,[r8+108h]
                           } );

  if (! far_display_layout)
    dll_log->Log (L"[FAR Window]  Display list layout not found; window moves not followed");

  dll_log->Log ( L"[FAR Window]  Display index in SystemData @ %p kept in sync "
                 L"(renderer %p, display manager +%xh)",
                   far_sysdata_display, far_renderer_ptr, far_display_mgr_ofs );
}

void
SK_FAR_SyncDisplayIndex (void)
{
  if (far_sysdata_display == nullptr)
    return;

  const uint8_t* pRenderer = *far_renderer_ptr;

  if (pRenderer == nullptr)
    return;

  const uint8_t* pDisplayMgr =
    *reinterpret_cast <uint8_t * const *> (pRenderer + far_display_mgr_ofs);

  if (pDisplayMgr == nullptr)
    return;

  const int adapter = *reinterpret_cast <const int *> (pDisplayMgr + 0x120);
  const int output  = *reinterpret_cast <const int *> (pDisplayMgr + 0x124);

  // Not set up yet (-1) or out of the menu's range
  if (adapter < 0 || adapter > 0xFF || output < 0 || output > 0xFF)
    return;

  const int index = (adapter << 8) | output;

  if (*far_sysdata_display != index)
  {
    dll_log->Log ( L"[FAR Window]  SystemData display index %d:%d -> %d:%d (display in use)",
                     *far_sysdata_display >> 8, *far_sysdata_display & 0xFF, adapter, output );

    *far_sysdata_display = index;
  }

  far_display_applied = index;
  far_display_synced  = true;
}

// The options menu keeps its own copy of the display choice while it is open: the Screen page's
//   items are ints at +0Ch + item * 4 (Select Monitor is item 1Bh, +78h) and the card is at
//     +2F0h. They are read from the display manager when the page opens, so a window moved while
//       it is open did not show there; when the follow below changes the display, the copy follows,
//         and the row is drawn again by the game's own row text setup (as after a change in the
//           menu), which names the display from the display manager's current pair.
//
//   Menu: +194h page, +198h selected row, +1A0h first row shown (8 rows are shown),
//     +1F0h and +260h the menu's drawing (both set while it is shown).
//   Pages: an array of pointers to rows of 1Ch bytes, the item id (word) first:
//     lea rdi,[pages] | imul rcx,r10,1Ch | mov rax,[rdi+r9*8]
//   Row text setup (menu, page, first row shown, row, value, 0), as the menu calls it:
//     mov [rsp+28h],esi | mov [rsp+20h],eax | call setup | cmp [rdi+1B8h],esi
//
//   Options menu update (each frame while open, rcx = the menu):
//     mov r11,rsp | push rbx | sub rsp,0A0h | mov rax,[cookie] | xor rax,rsp | mov [rsp+70h],rax |
//       movsxd rax,[rcx+8] | mov rbx,rcx | cmp eax,0Ch
using SK_FAR_OptionsMenuUpdate_pfn = void (__fastcall *)(uint8_t* pMenu);
static SK_FAR_OptionsMenuUpdate_pfn SK_FAR_OptionsMenuUpdate_Original = nullptr;

using SK_FAR_OptionsRowText_pfn = void (__fastcall *)(uint8_t* pMenu, int page, int first, int row, int value, int mode);
static SK_FAR_OptionsRowText_pfn SK_FAR_OptionsRowText = nullptr;
static const uint16_t* const*    far_options_pages     = nullptr;

static std::atomic <uint8_t*>  far_options_menu      = nullptr;
static std::atomic <ULONGLONG> far_options_menu_seen = 0;
static std::atomic <bool>      far_options_redraw    = false;

constexpr int far_options_monitor_item = 0x1B;

// Select Monitor drawn again, if it is one of the rows shown; on the menu's own thread
static void
SK_FAR_OptionsMenuRedraw (uint8_t* pMenu)
{
  if (SK_FAR_OptionsRowText == nullptr || far_options_pages == nullptr)
    return;

  __try
  {
    if ( *reinterpret_cast <void * const *> (pMenu + 0x1F0) == nullptr ||
         *reinterpret_cast <void * const *> (pMenu + 0x260) == nullptr )
      return;

    const int page  = *reinterpret_cast <const int *> (pMenu + 0x194);
    const int first = *reinterpret_cast <const int *> (pMenu + 0x1A0);

    if (page < 0 || page > 0xFF || first < 0 || first > 0xFF)
      return;

    const uint16_t* pRows = far_options_pages [page];

    if (pRows == nullptr)
      return;

    for ( int row = first ; row < first + 8 ; ++row )
    {
      // Rows of 1Ch bytes (0Eh words), the item id first
      if (pRows [row * 0x0E] != far_options_monitor_item)
        continue;

      SK_FAR_OptionsRowText ( pMenu, page, first, row,
        *reinterpret_cast <const int *> (pMenu + 0x0C + far_options_monitor_item * 4), 0 );
      break;
    }
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { }
}

static void
__fastcall
SK_FAR_OptionsMenuUpdate_Detour (uint8_t* pMenu)
{
  far_options_menu      = pMenu;
  far_options_menu_seen = GetTickCount64 ();

  SK_FAR_OptionsMenuUpdate_Original (pMenu);

  if (far_options_redraw.exchange (false))
    SK_FAR_OptionsMenuRedraw (pMenu);
}

void
SK_FAR_FindOptionsMenu (const SK_FAR_CodeScan& scan)
{
  uint8_t* pFunc =
    scan.find ( { 0x4C, 0x8B, 0xDC,                         // mov    r11,rsp
                  0x53,                                     // push   rbx
                  0x48, 0x81, 0xEC, 0xA0, 0x00, 0x00, 0x00, // sub    rsp,0A0h
                  0x48, 0x8B, 0x05,   -1,   -1,   -1,   -1, // mov    rax,[cookie]
                  0x48, 0x33, 0xC4,                         // xor    rax,rsp
                  0x48, 0x89, 0x44, 0x24, 0x70,             // mov    [rsp+70h],rax
                  0x48, 0x63, 0x41, 0x08,                   // movsxd rax,[rcx+8]
                  0x48, 0x8B, 0xD9,                         // mov    rbx,rcx
                  0x83, 0xF8, 0x0C                          // cmp    eax,0Ch
                }, 1, true );

  if (pFunc == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Options menu update not found; its display choice not followed");
    return;
  }

  if ( MH_OK ==
         SK_CreateFuncHook ( L"NieR:Automata Options Menu Update", pFunc,
                               SK_FAR_OptionsMenuUpdate_Detour,
         static_cast_p2p <void> (&SK_FAR_OptionsMenuUpdate_Original) ) &&
       MH_OK == SK_EnableHook (pFunc) )
  {
    dll_log->Log (L"[FAR Window]  Options menu display choice follows the window @ %p", pFunc);
  }

  uint8_t* pCall =
    scan.find ( { 0x89, 0x74, 0x24, 0x28,                   // mov  [rsp+28h],esi
                  0x89, 0x44, 0x24, 0x20,                   // mov  [rsp+20h],eax
                  0xE8,   -1,   -1,   -1,   -1,             // call (row text setup)
                  0x39, 0xB7, 0xB8, 0x01, 0x00, 0x00        // cmp  [rdi+1B8h],esi
                } );
  uint8_t* pPages =
    scan.find ( { 0x48, 0x8D, 0x3D,   -1,   -1,   -1,   -1, // lea  rdi,[pages]
                  0x49, 0x6B, 0xCA, 0x1C,                   // imul rcx,r10,1Ch
                  0x4A, 0x8B, 0x04, 0xCF                    // mov  rax,[rdi+r9*8]
                }, 1, true );

  if (pCall != nullptr && pPages != nullptr)
  {
    SK_FAR_OptionsRowText =
      reinterpret_cast <SK_FAR_OptionsRowText_pfn> (pCall + 13 + *reinterpret_cast <int32_t *> (pCall + 9));
    far_options_pages =
      reinterpret_cast <const uint16_t * const *> (pPages + 7 + *reinterpret_cast <int32_t *> (pPages + 3));

    dll_log->Log ( L"[FAR Window]  Options menu row text setup @ %p, pages @ %p",
                     SK_FAR_OptionsRowText, far_options_pages );
  }
  else
    dll_log->Log (L"[FAR Window]  Options menu row text setup not found; Select Monitor shown on the next visit");
}

// A space between the card and the monitor in the options menu's display name:
//   "NVIDIA GeForce RTX 4090 (PGO27QFS)" instead of "NVIDIA GeForce RTX 4090(PGO27QFS)".
//
//  The name is built in a zeroed buffer of 180h bytes (C0h characters): the card's name, "(",
//    the monitor's name, ")". Card names have at most 128 characters and monitor names 32, so
//      one more character still fits with the terminator.
//
//   mov eax,28h | mov [rsp+rbx+60h],ax | inc rdi      ("(" after the card name; rdi = length)
//     becomes
//   mov eax,00280020h | mov [rsp+rbx+60h],eax | add rdi,2   (" (")
void
SK_FAR_SpaceDisplayName (const SK_FAR_CodeScan& scan)
{
  uint8_t* pCode =
    scan.find ( { 0xB8, 0x28, 0x00, 0x00, 0x00,             // mov  eax,28h
                  0x66, 0x89, 0x44, 0x1C, 0x60,             // mov  [rsp+rbx+60h],ax
                  0x48, 0xFF, 0xC7,                         // inc  rdi
                  0x48, 0x8D, 0x4C, 0x24, 0x38,             // lea  rcx,[rsp+38h]
                  0xE8                                      // call (the monitor's name)
                }, 1, true );

  if (pCode == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Display name in the options menu not found; left as is");
    return;
  }

  static constexpr uint8_t fix [] = {
    0xB8, 0x20, 0x00, 0x28, 0x00,                           // mov  eax,00280020h
    0x89, 0x44, 0x1C, 0x60,                                 // mov  [rsp+rbx+60h],eax
    0x48, 0x83, 0xC7, 0x02                                  // add  rdi,2
  };

  DWORD dwOldProt = 0;

  if (! VirtualProtect (pCode, sizeof (fix), PAGE_EXECUTE_READWRITE, &dwOldProt))
    return;

  memcpy (pCode, fix, sizeof (fix));

  FlushInstructionCache (GetCurrentProcess (), pCode, sizeof (fix));
  VirtualProtect        (pCode, sizeof (fix), dwOldProt, &dwOldProt);

  dll_log->Log (L"[FAR Window]  Space before the monitor in the options menu's display name @ %p", pCode);
}

// The display the open options menu shows, from (old) to (adapter, output); runs on the render
//   thread, as the menu does
static void
SK_FAR_OptionsMenuFollow (int old_adapter, int old_output, int adapter, int output)
{
  uint8_t* pMenu = far_options_menu.load ();

  if (pMenu == nullptr || GetTickCount64 () - far_options_menu_seen.load () > 250)
    return;

  __try
  {
    int* menu_output  = reinterpret_cast <int *> (pMenu + 0x78);
    int* menu_adapter = reinterpret_cast <int *> (pMenu + 0x2F0);

    // Only the copy of the display that was in use; a choice made in the menu but not yet
    //   confirmed stays
    if (*menu_adapter == old_adapter && *menu_output == old_output)
    {
      *menu_adapter = adapter;
      *menu_output  = output;

      far_options_redraw = true;

      dll_log->Log ( L"[FAR Window]  Options menu display %d:%d -> %d:%d",
                       old_adapter, old_output, adapter, output );
    }
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { far_options_menu = nullptr; }
}

// The entry of a monitor in the game's list (its name first), and its card and place there.
//   By the entry's desktop rectangle (+A4h), as the window placement does: the DXGI output kept
//     at +80h is not always this entry's (with two monitors it was the other one's, and each
//       move selected the other display)
static const uint8_t*
SK_FAR_DisplayListEntry (const uint8_t* pDisplayMgr, HMONITOR hMonitor, int& adapter, int& output)
{
  const uint8_t* pCards =
    *reinterpret_cast <uint8_t * const *> (pDisplayMgr + 0x128);
  const int      cards  =
    *reinterpret_cast <const int *>       (pDisplayMgr + 0x130);

  if (hMonitor == nullptr || pCards == nullptr || cards <= 0 || cards > 0xFF)
    return nullptr;

  for ( int card = 0 ; card < cards ; ++card )
  {
    const uint8_t* pOutputs = *reinterpret_cast <uint8_t * const *> (pCards + card * 0x118 + 0x108);
    const int      outputs  = *reinterpret_cast <const int *>       (pCards + card * 0x118 + 0x110);

    if (pOutputs == nullptr || outputs <= 0 || outputs > 0xFF)
      continue;

    for ( int out = 0 ; out < outputs ; ++out )
    {
      const RECT rcOut = *reinterpret_cast <const RECT *> (pOutputs + out * 0xB8 + 0xA4);

      if ( rcOut.right > rcOut.left && rcOut.bottom > rcOut.top &&
           MonitorFromRect (&rcOut, MONITOR_DEFAULTTONULL) == hMonitor )
      {
        adapter = card;
        output  = out;

        return pOutputs + out * 0xB8;
      }
    }
  }

  return nullptr;
}

// Called every frame.  Two cheap checks, and writes only when one of them finds a change:
//
//  * The window's monitor changed: that monitor becomes the game's current and selected
//      display.
//  * SystemData.dat was loaded after the values were set (the game loads it after its first
//      frame, which puts back the saved position): set it again, as long as the selected
//        display is still the one set here (a change in the options menu moves both).
void
SK_FAR_FollowWindowMonitor (void)
{
  static HMONITOR hLastMonitor = nullptr;

  if (! (far_display_synced && far_display_layout))
    return;

  const uint8_t* pRenderer = *far_renderer_ptr;

  if (pRenderer == nullptr)
    return;

  uint8_t* pDisplayMgr =
    *reinterpret_cast <uint8_t * const *> (pRenderer + far_display_mgr_ofs);

  if (pDisplayMgr == nullptr)
    return;

  int* current  = reinterpret_cast <int *> (pDisplayMgr + 0x118);
  int* selected = reinterpret_cast <int *> (pDisplayMgr + 0x120);

  if ( far_display_applied >= 0 && *far_sysdata_display != far_display_applied &&
       ((selected [0] << 8) | selected [1]) == far_display_applied )
  {
    dll_log->Log ( L"[FAR Window]  SystemData display index reloaded as %d:%d; set back to %d:%d",
                     *far_sysdata_display >> 8, *far_sysdata_display & 0xFF,
                       far_display_applied >> 8, far_display_applied & 0xFF );

    *far_sysdata_display = far_display_applied;
  }

  // The window's own monitor: Special K's tracked one can lag behind a move
  const HMONITOR hMonitor =
    IsWindow (game_window.hWnd) ? MonitorFromWindow (game_window.hWnd, MONITOR_DEFAULTTONULL)
                                : SK_GetCurrentRenderBackend ().monitor;

  if (hMonitor == nullptr || hMonitor == hLastMonitor)
    return;


  // The first monitor seen is only a starting point.  At the first frame it can still be
  //   where Windows put the new window (the primary display), before the game centers it
  //     on its selected display; following it would make that the selected display, and
  //       the game's next placement would then move the window there.
  if (std::exchange (hLastMonitor, hMonitor) == nullptr)
    return;

  int adapter = 0,
      output  = 0;

  const uint8_t* pOutput =
    SK_FAR_DisplayListEntry (pDisplayMgr, hMonitor, adapter, output);

  if (pOutput == nullptr)
    return;

  const int index = (adapter << 8) | output;

  if (current  [0] != adapter || current  [1] != output ||
      selected [0] != adapter || selected [1] != output || *far_sysdata_display != index)
  {
    dll_log->Log ( L"[FAR Window]  Window moved to %ws: display %d:%d -> %d:%d "
                   L"(SystemData was %d:%d)",
                     reinterpret_cast <const wchar_t *> (pOutput),
                       selected [0], selected [1], adapter, output,
                         *far_sysdata_display >> 8, *far_sysdata_display & 0xFF );

    SK_FAR_OptionsMenuFollow (selected [0], selected [1], adapter, output);

    current  [0] = adapter; current  [1] = output;
    selected [0] = adapter; selected [1] = output;

    *far_sysdata_display = index;
  }

  far_display_applied = index;
}

// Display list built again after the displays change.
//
//  The game lists the graphics cards, their monitors and each monitor's display modes once, at
//    startup, into the display manager's list (+128h, above) from a DXGI factory it creates then
//      (+50h). Nothing builds the list again: a game started over Remote Desktop kept the
//        session's one monitor and its one mode (2560x1440) after its user was back at the PC,
//          and the options menu offered no other monitor or resolution until a restart. The same
//            for a monitor connected, disconnected or given another mode while the game runs.
//
//  Windows sends WM_DISPLAYCHANGE to every top-level window when the desktop changes (a monitor
//    connected, disconnected or given another mode, a Remote Desktop session ended). FAR watches
//      the messages sent to the game's window (a hook on its thread, which sees them before any
//        window procedure). Half a second after the last of them (a change sends several while
//          the desktop settles), and once after FAR loads (a copy loaded later saw none of the
//            earlier messages), it compares the monitors DXGI lists now (desktop rectangle and
//              number of modes, in the game's order) with the game's list, and when they differ
//                runs the game's own list builder again:
//
//    * on the render thread at the end of a frame, never while the options menu is open (it keeps
//        its own copy of the display choice while open; the list is built once it closes)
//    * only on messages Windows sends: those Special K posts to the window itself (after an HDR
//        change, for one) do not reach a hook of this kind, and change no monitor
//    * with a new factory at +50h while it runs, then the game's own again: the game's device
//        and swap chain came from that one
//    * the old list is left in memory, so nothing that still points into it can read freed memory
//        (a few kilobytes for each change)
//    * the display in use (current +118h, selected +120h, SystemData's position) becomes the
//        monitor the window is on, as when the window is moved to another monitor
//    * the resolution the options menu shows becomes the size the game runs at (see below)
//    * not when DXGI lists no monitor at all: the game keeps the virtual one (display.cpp)
//
//   list builder (display manager, allocator):
//     mov rax,rsp | push rsi,rdi,r12,r14,r15 | sub rsp,190h | ... | mov rcx,[rcx+50h] |
//       mov rax,[rcx] | lea r8,[rsp+30h] | xor edx,edx | call [rax+38h] | cmp eax,887A0002h
//   the allocator it is given (the display manager keeps it), where the mode pick is called:
//     mov rax,[rdi+allocator] | lea r9,[rdi+118h]
//
//  Monitors with no R8G8B8A8 mode, and cards with no monitor, are left out of the game's list, so
//    the comparison leaves them out too.
using SK_FAR_BuildDisplayList_pfn = int (__fastcall *)(uint8_t* pDisplayMgr, void* pAllocator);
static SK_FAR_BuildDisplayList_pfn SK_FAR_BuildDisplayList = nullptr;
static int32_t                     far_display_alloc_ofs   = 0;

// The resolution the options menu shows, after the list is built again.
//
//  The menu shows the resolution saved in SystemData.dat (width, height), looked up in the
//    display's sizes (1600x900 when it is not there, else the last size), not the size the game
//      runs at. The two differ when the saved size was not there as the game started: a game
//        started over Remote Desktop with 3840x2160 saved ran at 2560x1440, the session's only
//          size, and once the list had the 4K display again the menu showed 3840x2160. Choosing
//            3840x2160 there changed nothing (the menu applies only a size that differs from the
//              saved one), and the display manager's requested size (+8h, +0Ch), which a resize
//                takes and the next request is compared with, was still 3840x2160 as well.
//
//  After the list is built again, when the display in use has the size the game runs at, the
//    saved size and the requested size become that size: the menu shows it, and choosing
//      another one applies it. Not while a resize is due (+20h).
//
//   saved size (options menu, a resolution chosen):
//     movsxd rcx,[rdi+item] | mov edx,[r14+rcx*8+sizes] | cmp [width],edx | jne |
//       mov eax,[r14+rcx*8+sizes+4] | cmp [height],eax | je
//   requested size (display manager +8h, +0Ch), a resize due (+20h):
//     mov r8d,[rcx] | cmp [rdx+8],r8d | ... | mov [rdx+0Ch],eax | ... | mov [rdx+20h],r8d
//   the size the game runs at (display manager +110h, +114h), as the device is made:
//     sub edi,[rbp-80h] | sub ebx,[rbp-7Ch] | ... | mov [rsi+110h],edi | mov [rsi+114h],ebx
//   the display in use's modes (+98h, +A0h of them, width, height, refresh: 0Ch each), as the
//     menu takes them: ... | mov rax,[rcx+98h] | mov [rdx],rax | mov eax,[rcx+0A0h] | ...
static int*  far_saved_width   = nullptr;
static int*  far_saved_height  = nullptr;
static bool  far_display_sizes = false; // the display manager's size fields above were found

using SK_FAR_CreateDXGIFactory1_pfn = HRESULT (WINAPI *)(REFIID, void**);

static SK_FAR_CreateDXGIFactory1_pfn
SK_FAR_GetCreateDXGIFactory1 (void)
{
  static auto CreateFactory1 =
    reinterpret_cast <SK_FAR_CreateDXGIFactory1_pfn> (
      GetProcAddress ( LoadLibraryExW (L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32),
                         "CreateDXGIFactory1" ) );

  return CreateFactory1;
}

// Smaller sizes for a display that has only one.
//
//  Remote Desktop's display gives DXGI exactly one mode, the session's own size (2560x1440 at
//    32 Hz here), and the game's sizes are its display's modes: over Remote Desktop the options
//      menu offered that one size and nothing else, so a game copy could not be set to 1280x720.
//        The game runs at sizes its display lacks well enough: windowed at the size chosen, and
//          borderless or fullscreen at the listed size closest to it (exe+25e5f0), scaled to the
//            window by DXGI.
//
//  After the game builds its list (at startup, and when FAR builds it again), a monitor whose
//    modes all have one size gets the usual smaller 16:9 sizes added to its sizes (+98h, 0Ch each:
//      width, height, refresh as a float; +A0h of them), at its refresh rates, in the game's
//        ascending order (the menu drops a size equal to the one before it). Its DXGI modes (+88h,
//          +90h of them) stay as DXGI gave them, so FAR's comparison with DXGI still matches.
//
//  The new sizes come from the game's own allocator, as the old ones did: a monitor's clean-up
//    (exe+254f60) frees them through it. The old sizes are left in memory (a few bytes).
//
//   the sizes allocated (allocator, bytes, 0, 0) in the list builder's monitor part:
//     xor r9d,r9d | xor r8d,r8d | mov rdx,rax | mov rcx,rbx | call alloc | mov [r15+98h],rax
using SK_FAR_GameAlloc_pfn = void* (__fastcall *)(void* pAllocator, size_t bytes, void* pTag, int flags);
static SK_FAR_GameAlloc_pfn        SK_FAR_GameAlloc                 = nullptr;
static SK_FAR_BuildDisplayList_pfn SK_FAR_BuildDisplayList_Original = nullptr;

struct far_display_size_s {
  int   width;
  int   height;
  float refresh;
};

static_assert (sizeof (far_display_size_s) == 0x0C);

// The game's allocator, with any fault caught (no C++ objects here, for __try)
static void*
SK_FAR_CallGameAlloc (void* pAllocator, size_t bytes)
{
  __try
  {
    return SK_FAR_GameAlloc (pAllocator, bytes, nullptr, 0);
  }
  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return nullptr;
  }
}

static void
SK_FAR_AddDisplaySizes (uint8_t* pDisplayMgr, void* pAllocator)
{
  static constexpr SIZE far_sizes [] = {
    { 1280,  720 }, { 1600,  900 }, { 1920, 1080 }, { 2560, 1440 },
    { 3200, 1800 }, { 3840, 2160 }, { 5120, 2880 }
  };

  if (SK_FAR_GameAlloc == nullptr || pDisplayMgr == nullptr || pAllocator == nullptr)
    return;

  uint8_t*  pCards = *reinterpret_cast <uint8_t * const *> (pDisplayMgr + 0x128);
  const int cards  = *reinterpret_cast <const int *>       (pDisplayMgr + 0x130);

  if (pCards == nullptr || cards <= 0 || cards > 0xFF)
    return;

  for ( int card = 0 ; card < cards ; ++card )
  {
    uint8_t*  pOutputs = *reinterpret_cast <uint8_t * const *> (pCards + card * 0x118 + 0x108);
    const int outputs  = *reinterpret_cast <const int *>       (pCards + card * 0x118 + 0x110);

    if (pOutputs == nullptr || outputs <= 0 || outputs > 0xFF)
      continue;

    for ( int out = 0 ; out < outputs ; ++out )
    {
      uint8_t*             pOutput = pOutputs + out * 0xB8;
      far_display_size_s*& pSizes  = *reinterpret_cast <far_display_size_s **> (pOutput + 0x98);
      int&                 count   = *reinterpret_cast <int *>                  (pOutput + 0xA0);

      if (pSizes == nullptr || count <= 0 || count > 0x400)
        continue;

      const int width  = pSizes [0].width;
      const int height = pSizes [0].height;

      bool one_size = true;

      for ( int i = 1 ; i < count && one_size ; ++i )
      {
        one_size = pSizes [i].width == width && pSizes [i].height == height;
      }

      if (! one_size)
        continue;

      std::vector <far_display_size_s> sizes (pSizes, pSizes + count);

      int new_sizes = 0;

      for ( const auto& size : far_sizes )
      {
        if (size.cx > width || size.cy > height || (size.cx == width && size.cy == height))
          continue;

        ++new_sizes;

        for ( int i = 0 ; i < count ; ++i )
        {
          sizes.push_back ({ size.cx, size.cy, pSizes [i].refresh });
        }
      }

      if (new_sizes == 0)
        continue;

      // Ascending by width, then height; the display's own refresh rates keep their order
      std::stable_sort ( sizes.begin (), sizes.end (),
        [](const far_display_size_s& a, const far_display_size_s& b)
        {
          return a.width != b.width ? a.width < b.width : a.height < b.height;
        } );

      auto* pNew =
        static_cast <far_display_size_s *> (
          SK_FAR_CallGameAlloc (pAllocator, sizes.size () * sizeof (far_display_size_s)) );

      if (pNew == nullptr)
      {
        dll_log->Log ( L"[FAR Window]  %ws has one size, %dx%d; no memory for smaller ones",
                         reinterpret_cast <const wchar_t *> (pOutput), width, height );
        continue;
      }

      memcpy (pNew, sizes.data (), sizes.size () * sizeof (far_display_size_s));

      pSizes = pNew;
      count  = static_cast <int> (sizes.size ());

      dll_log->Log ( L"[FAR Window]  %ws has one size, %dx%d (Remote Desktop?); %d smaller sizes "
                     L"added for the options menu", reinterpret_cast <const wchar_t *> (pOutput),
                       width, height, new_sizes );
    }
  }
}

static int
__fastcall
SK_FAR_BuildDisplayList_Detour (uint8_t* pDisplayMgr, void* pAllocator)
{
  const int built =
    SK_FAR_BuildDisplayList_Original (pDisplayMgr, pAllocator);

  if (built == 1)
    SK_FAR_AddDisplaySizes (pDisplayMgr, pAllocator);

  return built;
}

void
SK_FAR_FindDisplayListBuilder (const SK_FAR_CodeScan& scan)
{
  // Needs the display manager and the list layout (SK_FAR_FindDisplayIndex, which runs first)
  if (! far_display_layout)
    return;

  uint8_t* pBuild =
    scan.find ( { 0x48, 0x8B, 0xC4,                         // mov  rax,rsp
                  0x56, 0x57, 0x41, 0x54, 0x41, 0x56,       // push rsi | push rdi | push r12 | push r14
                  0x41, 0x57,                               // push r15
                  0x48, 0x81, 0xEC, 0x90, 0x01, 0x00, 0x00, // sub  rsp,190h
                  0x48, 0xC7, 0x44, 0x24, 0x38,             // mov  qword ptr [rsp+38h],-2
                              0xFE, 0xFF, 0xFF, 0xFF,
                  0x48, 0x89, 0x58, 0x18,                   // mov  [rax+18h],rbx
                  0x48, 0x89, 0x68, 0x20,                   // mov  [rax+20h],rbp
                  0x48, 0x8B, 0x05,   -1,   -1,   -1,   -1, // mov  rax,[cookie]
                  0x48, 0x33, 0xC4,                         // xor  rax,rsp
                  0x48, 0x89, 0x84, 0x24, 0x80, 0x01, 0x00, // mov  [rsp+180h],rax
                              0x00,
                  0x4C, 0x8B, 0xFA,                         // mov  r15,rdx (allocator)
                  0x4C, 0x8B, 0xF1,                         // mov  r14,rcx (display manager)
                  0x48, 0x89, 0x54, 0x24, 0x40,             // mov  [rsp+40h],rdx
                  0x33, 0xED,                               // xor  ebp,ebp
                  0x8B, 0xFD,                               // mov  edi,ebp
                  0x48, 0x8B, 0x49, 0x50,                   // mov  rcx,[rcx+50h] (factory)
                  0x48, 0x8B, 0x01,                         // mov  rax,[rcx]
                  0x4C, 0x8D, 0x44, 0x24, 0x30,             // lea  r8,[rsp+30h]
                  0x33, 0xD2,                               // xor  edx,edx
                  0xFF, 0x50, 0x38,                         // call [rax+38h] (EnumAdapters)
                  0x3D, 0x02, 0x00, 0x7A, 0x88              // cmp  eax,887A0002h (NOT_FOUND)
                }, 1, true );

  uint8_t* pAlloc =
    scan.find ( { 0x48, 0x8B, 0x87,   -1,   -1,   -1,   -1, // mov  rax,[rdi+allocator]
                  0x4C, 0x8D, 0x8F, 0x18, 0x01, 0x00, 0x00  // lea  r9,[rdi+118h]
                }, 1, true );

  const int32_t alloc_ofs =
    pAlloc != nullptr ? *reinterpret_cast <const int32_t *> (pAlloc + 3) : 0;

  if ( pBuild == nullptr || alloc_ofs <= 0x50 || alloc_ofs >= 0x118 || (alloc_ofs & 7) != 0 ||
       SK_FAR_GetCreateDXGIFactory1 () == nullptr )
  {
    dll_log->Log (L"[FAR Window]  Display list builder not found; the list is not built again after display changes");
    return;
  }

  SK_FAR_BuildDisplayList =
    reinterpret_cast <SK_FAR_BuildDisplayList_pfn> (pBuild);
  far_display_alloc_ofs = alloc_ofs;

  dll_log->Log ( L"[FAR Window]  Display list built again after display changes @ %p (allocator +%xh)",
                   pBuild, alloc_ofs );

  // Smaller sizes for a display that has only one (above): after each build, the game's and FAR's
  uint8_t* pSizesAlloc =
    scan.find ( { 0x45, 0x33, 0xC9,                         // xor  r9d,r9d
                  0x45, 0x33, 0xC0,                         // xor  r8d,r8d
                  0x48, 0x8B, 0xD0,                         // mov  rdx,rax
                  0x48, 0x8B, 0xCB,                         // mov  rcx,rbx (allocator)
                  0xE8,   -1,   -1,   -1,   -1,             // call alloc
                  0x49, 0x89, 0x87, 0x98, 0x00, 0x00, 0x00  // mov  [r15+98h],rax (sizes)
                }, 1, true );

  if (pSizesAlloc != nullptr)
  {
    SK_FAR_GameAlloc =
      reinterpret_cast <SK_FAR_GameAlloc_pfn> (
        pSizesAlloc + 17 + *reinterpret_cast <int32_t *> (pSizesAlloc + 13) );
  }

  if ( pSizesAlloc != nullptr &&
       MH_OK ==
         SK_CreateFuncHook ( L"NieR:Automata Display List", pBuild,
                               SK_FAR_BuildDisplayList_Detour,
         static_cast_p2p <void> (&SK_FAR_BuildDisplayList_Original) ) &&
       MH_OK == SK_EnableHook (pBuild) )
  {
    dll_log->Log ( L"[FAR Window]  A display with one size gets smaller ones (allocator @ %p)",
                     SK_FAR_GameAlloc );
  }
  else
  {
    SK_FAR_GameAlloc = nullptr;
    dll_log->Log (L"[FAR Window]  Display sizes not found; a display with one size keeps it");
  }

  uint8_t* pSaved =
    scan.find ( { 0x48, 0x63, 0x4F,   -1,                   // movsxd rcx,[rdi+item]
                  0x41, 0x8B, 0x94, 0xCE, -1, -1, -1, -1,   // mov    edx,[r14+rcx*8+sizes]
                  0x39, 0x15,   -1,   -1,   -1,   -1,       // cmp    [width],edx
                  0x75, 0x14,                               // jne
                  0x41, 0x8B, 0x84, 0xCE, -1, -1, -1, -1,   // mov    eax,[r14+rcx*8+sizes+4]
                  0x39, 0x05,   -1,   -1,   -1,   -1,       // cmp    [height],eax
                  0x0F, 0x84                                // je
                }, 1, true );

  const bool requested =
    nullptr != scan.find ( { 0x44, 0x8B, 0x01,             // mov  r8d,[rcx]
                             0x44, 0x39, 0x42, 0x08,       // cmp  [rdx+8],r8d
                             0x75, 0x0C,                   // jne
                             0x8B, 0x41, 0x04,             // mov  eax,[rcx+4]
                             0x39, 0x42, 0x0C,             // cmp  [rdx+0Ch],eax
                             0x75, 0x04,                   // jne
                             0x32, 0xC0,                   // xor  al,al
                             0xEB, 0x02,                   // jmp
                             0xB0, 0x01,                   // mov  al,1
                             0x44, 0x89, 0x42, 0x08,       // mov  [rdx+8],r8d
                             0x41, 0xB8, 0x01, 0x00, 0x00, 0x00, // mov r8d,1
                             0x88, 0x05,   -1,   -1,   -1,   -1, // mov [size changed],al
                             0x8B, 0x41, 0x04,             // mov  eax,[rcx+4]
                             0x89, 0x42, 0x0C,             // mov  [rdx+0Ch],eax
                             0x8B, 0x41, 0x08,             // mov  eax,[rcx+8]
                             0x89, 0x42, 0x10,             // mov  [rdx+10h],eax
                             0x8B, 0x41, 0x0C,             // mov  eax,[rcx+0Ch]
                             0x89, 0x42, 0x18,             // mov  [rdx+18h],eax
                             0x8B, 0x41, 0x10,             // mov  eax,[rcx+10h]
                             0x89, 0x42, 0x14,             // mov  [rdx+14h],eax
                             0x8B, 0x41, 0x14,             // mov  eax,[rcx+14h]
                             0x89, 0x42, 0x1C,             // mov  [rdx+1Ch],eax
                             0x44, 0x89, 0x42, 0x20        // mov  [rdx+20h],r8d (a resize due)
                           }, 1, true );

  const bool running =
    nullptr != scan.find ( { 0x2B, 0x7D, 0x80,             // sub  edi,[rbp-80h]
                             0x2B, 0x5D, 0x84,             // sub  ebx,[rbp-7Ch]
                             0x44, 0x8B, 0xC7,             // mov  r8d,edi
                             0x44, 0x8B, 0xCB,             // mov  r9d,ebx
                             0xE8,   -1,   -1,   -1,   -1, // call
                             0xB8, 0x01, 0x00, 0x00, 0x00, // mov  eax,1
                             0x89, 0xBE, 0x10, 0x01, 0x00, 0x00, // mov [rsi+110h],edi
                             0x89, 0x9E, 0x14, 0x01, 0x00, 0x00  // mov [rsi+114h],ebx
                           }, 1, true );

  const bool modes =
    nullptr != scan.find ( { 0x48, 0x63, 0x81, 0x18, 0x01, 0x00, 0x00, // movsxd rax,[rcx+118h]
                             0x4C, 0x8B, 0x81, 0x28, 0x01, 0x00, 0x00, // mov    r8,[rcx+128h]
                             0x4C, 0x69, 0xC8, 0x18, 0x01, 0x00, 0x00, // imul   r9,rax,118h
                             0x48, 0x63, 0x81, 0x1C, 0x01, 0x00, 0x00, // movsxd rax,[rcx+11Ch]
                             0x48, 0x69, 0xC8, 0xB8, 0x00, 0x00, 0x00, // imul   rcx,rax,0B8h
                             0x4B, 0x03, 0x8C, 0x01, 0x08, 0x01, 0x00, 0x00, // add rcx,[r9+r8+108h]
                             0x48, 0x8B, 0x81, 0x98, 0x00, 0x00, 0x00, // mov    rax,[rcx+98h]
                             0x48, 0x89, 0x02,                         // mov    [rdx],rax
                             0x8B, 0x81, 0xA0, 0x00, 0x00, 0x00,       // mov    eax,[rcx+0A0h]
                             0x89, 0x42, 0x08,                         // mov    [rdx+8],eax
                             0xC3                                      // ret
                           }, 1, true );

  if (pSaved != nullptr)
  {
    far_saved_width  =
      reinterpret_cast <int *> (pSaved + 18 + *reinterpret_cast <int32_t *> (pSaved + 14));
    far_saved_height =
      reinterpret_cast <int *> (pSaved + 34 + *reinterpret_cast <int32_t *> (pSaved + 30));
  }

  far_display_sizes = requested && running && modes && far_saved_width != nullptr &&
                        far_saved_height == far_saved_width + 1;

  if (far_display_sizes)
    dll_log->Log ( L"[FAR Window]  The options menu's resolution follows the game's after the list is built "
                   L"again (saved size @ %p)", far_saved_width );
  else
    dll_log->Log ( L"[FAR Window]  The saved resolution or the display manager's sizes not found; the options "
                   L"menu's resolution does not follow the game's" );
}

struct far_display_entry_s {
  RECT rc;
  UINT modes;

  bool operator== (const far_display_entry_s& other) const
  {
    return EqualRect (&rc, &other.rc) && modes == other.modes;
  }
};

// The monitors DXGI lists now, as the game's list builder would take them
static void
SK_FAR_DisplaysNow (IDXGIFactory1* pFactory, std::vector <far_display_entry_s>& entries)
{
  SK_ComPtr <IDXGIAdapter1> pAdapter;

  for ( UINT card = 0 ; SUCCEEDED (pFactory->EnumAdapters1 (card, &pAdapter.p)) ;
                      ++card, pAdapter.Release () )
  {
    SK_ComPtr <IDXGIOutput> pOutput;

    for ( UINT out = 0 ; SUCCEEDED (pAdapter->EnumOutputs (out, &pOutput.p)) ;
                       ++out, pOutput.Release () )
    {
      DXGI_OUTPUT_DESC desc  = { };
      UINT             modes = 0;

      if ( SUCCEEDED (pOutput->GetDesc (&desc)) &&
           SUCCEEDED (pOutput->GetDisplayModeList (DXGI_FORMAT_R8G8B8A8_UNORM, 0, &modes, nullptr)) &&
           modes != 0 )
      {
        entries.push_back ({ desc.DesktopCoordinates, modes });
      }
    }
  }
}

// The game's list: each card's monitors (+108h, B8h each, +110h of them), each with its desktop
//   rectangle (+A4h) and the number of modes DXGI gave for it (+90h)
static void
SK_FAR_DisplaysListed (const uint8_t* pDisplayMgr, std::vector <far_display_entry_s>& entries)
{
  const uint8_t* pCards =
    *reinterpret_cast <uint8_t * const *> (pDisplayMgr + 0x128);
  const int      cards  =
    *reinterpret_cast <const int *>       (pDisplayMgr + 0x130);

  if (pCards == nullptr || cards <= 0 || cards > 0xFF)
    return;

  for ( int card = 0 ; card < cards ; ++card )
  {
    const uint8_t* pOutputs = *reinterpret_cast <uint8_t * const *> (pCards + card * 0x118 + 0x108);
    const int      outputs  = *reinterpret_cast <const int *>       (pCards + card * 0x118 + 0x110);

    if (pOutputs == nullptr || outputs <= 0 || outputs > 0xFF)
      continue;

    for ( int out = 0 ; out < outputs ; ++out )
    {
      entries.push_back ( { *reinterpret_cast <const RECT *> (pOutputs + out * 0xB8 + 0xA4),
                            *reinterpret_cast <const UINT *> (pOutputs + out * 0xB8 + 0x90) } );
    }
  }
}

static std::wstring
SK_FAR_DescribeDisplays (const std::vector <far_display_entry_s>& entries)
{
  std::wstring text;

  for ( const auto& entry : entries )
  {
    text += SK_FormatStringW ( L"%ws%dx%d at (%d,%d), %u modes", text.empty () ? L"" : L"; ",
                                 entry.rc.right - entry.rc.left, entry.rc.bottom - entry.rc.top,
                                   entry.rc.left, entry.rc.top, entry.modes );
  }

  return text.empty () ? L"none" : text;
}

// The game's builder, with any fault caught (no C++ objects here, for __try)
static int
SK_FAR_CallDisplayListBuilder (uint8_t* pDisplayMgr, void* pAllocator)
{
  __try
  {
    return SK_FAR_BuildDisplayList (pDisplayMgr, pAllocator);
  }
  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return -1;
  }
}

// The game's list built again with a new factory; false (and the old list kept) if it failed
static bool
SK_FAR_RebuildDisplayList (uint8_t* pDisplayMgr)
{
  IUnknown** ppFactory  = reinterpret_cast <IUnknown **> (pDisplayMgr + 0x50);
  uint8_t**  ppCards    = reinterpret_cast <uint8_t  **> (pDisplayMgr + 0x128);
  int*       pCards     = reinterpret_cast <int       *> (pDisplayMgr + 0x130);
  void*      pAllocator = *reinterpret_cast <void * const *> (pDisplayMgr + far_display_alloc_ofs);

  if (*ppFactory == nullptr || pAllocator == nullptr)
    return false;

  SK_ComPtr <IDXGIFactory1> pFactory;

  if (FAILED (SK_FAR_GetCreateDXGIFactory1 () (IID_PPV_ARGS (&pFactory.p))))
    return false;

  IUnknown* const old_factory = *ppFactory;
  uint8_t*  const old_list    = *ppCards;
  const int       old_cards   = *pCards;

  *ppFactory = pFactory.p;

  const int built =
    SK_FAR_CallDisplayListBuilder (pDisplayMgr, pAllocator);

  *ppFactory = old_factory;

  if (built != 1 || *ppCards == nullptr || *pCards <= 0)
  {
    *ppCards = old_list;
    *pCards  = old_cards;

    dll_log->Log ( L"[FAR Window]  Display list could not be built again (%d); the old one is kept",
                     built );
    return false;
  }

  // The new list's cards and monitors came from this factory: it is kept, as the game keeps its own
  pFactory.p->AddRef ();

  return true;
}

// The hook on the game window's thread: notes when Windows last sent the window WM_DISPLAYCHANGE
static HHOOK                   far_display_hook        = nullptr;
static HWND                    far_display_hook_window = nullptr;
static std::atomic <ULONGLONG> far_display_changed     = 0;

static LRESULT CALLBACK
SK_FAR_DisplayChangeHook (int code, WPARAM wParam, LPARAM lParam)
{
  if (code == HC_ACTION && reinterpret_cast <const CWPSTRUCT *> (lParam)->message == WM_DISPLAYCHANGE)
    far_display_changed = GetTickCount64 ();

  return CallNextHookEx (nullptr, code, wParam, lParam);
}

// Special K keeps the old copy of FAR loaded after a reload; the hook comes off anyway
void
SK_FAR_DisplayList_Shutdown (void)
{
  if (far_display_hook != nullptr)
  {
    UnhookWindowsHookEx (far_display_hook);

    far_display_hook        = nullptr;
    far_display_hook_window = nullptr;
  }
}

// The saved and requested resolution become the size the game runs at, if the display in use
//   has that size (on the render thread, the options menu closed; see above)
static void
SK_FAR_MatchSavedResolution (uint8_t* pDisplayMgr)
{
  if (! far_display_sizes)
    return;

  int*       requested = reinterpret_cast <int *>       (pDisplayMgr + 0x008);
  const int* running   = reinterpret_cast <const int *> (pDisplayMgr + 0x110);
  const int* current   = reinterpret_cast <const int *> (pDisplayMgr + 0x118);
  const int  due       = *reinterpret_cast <const int *> (pDisplayMgr + 0x020);

  const int width  = running [0],
            height = running [1];

  if (width <= 0 || height <= 0 || due != 0)
    return;

  if ( *far_saved_width == width && *far_saved_height == height &&
       requested [0]    == width && requested [1]     == height )
    return;

  // The display in use's modes: width, height and refresh, 0Ch each
  const uint8_t* pCards =
    *reinterpret_cast <uint8_t * const *> (pDisplayMgr + 0x128);
  const int      cards  =
    *reinterpret_cast <const int *>       (pDisplayMgr + 0x130);

  bool listed = false;

  if (pCards != nullptr && current [0] >= 0 && current [0] < cards)
  {
    const uint8_t* pCard    = pCards + current [0] * 0x118;
    const uint8_t* pOutputs = *reinterpret_cast <uint8_t * const *> (pCard + 0x108);
    const int      outputs  = *reinterpret_cast <const int *>       (pCard + 0x110);

    if (pOutputs != nullptr && current [1] >= 0 && current [1] < outputs)
    {
      const uint8_t* pOutput = pOutputs + current [1] * 0xB8;
      const int*     pModes  = *reinterpret_cast <int * const *> (pOutput + 0x98);
      const int      count   = *reinterpret_cast <const int *>   (pOutput + 0xA0);

      for ( int i = 0 ; pModes != nullptr && i < count && ! listed ; ++i )
      {
        listed = pModes [i * 3] == width && pModes [i * 3 + 1] == height;
      }
    }
  }

  if (! listed)
  {
    dll_log->Log ( L"[FAR Window]  The game runs at %dx%d, which the display in use does not list; the "
                   L"options menu's resolution stays as saved (%dx%d)",
                     width, height, *far_saved_width, *far_saved_height );
    return;
  }

  dll_log->Log ( L"[FAR Window]  Options menu resolution %dx%d -> %dx%d (the size the game runs at; "
                 L"it asked for %dx%d)",
                   *far_saved_width, *far_saved_height, width, height, requested [0], requested [1] );

  *far_saved_width  = width;
  *far_saved_height = height;
  requested [0]     = width;
  requested [1]     = height;
}

// Called every frame, after the first one
void
SK_FAR_RefreshDisplayList (void)
{
  static ULONGLONG handled = 0;     // the message last compared after
  static bool      compare = true;  // once after FAR loads, then after each change
  static bool      message = false; // the comparison is for a message (else for FAR's load)

  if (SK_FAR_BuildDisplayList == nullptr || ! (far_display_synced && far_display_layout))
    return;

  // The hook, on the thread of the game's window (again if the game has another window now)
  const HWND hWnd = game_window.hWnd;

  if (hWnd != far_display_hook_window && IsWindow (hWnd))
  {
    SK_FAR_DisplayList_Shutdown ();

    far_display_hook_window = hWnd;
    far_display_hook        =
      SetWindowsHookExW ( WH_CALLWNDPROC, SK_FAR_DisplayChangeHook, nullptr,
                            GetWindowThreadProcessId (hWnd, nullptr) );

    if (far_display_hook == nullptr)
      dll_log->Log ( L"[FAR Window]  Display changes not watched (error %u); the display list is "
                     L"compared once, after FAR loaded", GetLastError () );
  }

  const ULONGLONG now     = GetTickCount64 ();
  const ULONGLONG changed = far_display_changed.load ();

  if (changed != handled && now - changed >= 500)
  {
    handled = changed;
    compare = true;
    message = true;
  }

  // While the options menu is open, it stays to be compared
  if ((! compare) || now - far_options_menu_seen.load () < 1000)
    return;

  compare = false;

  const uint8_t* pRenderer = *far_renderer_ptr;

  if (pRenderer == nullptr)
    return;

  uint8_t* pDisplayMgr =
    *reinterpret_cast <uint8_t * const *> (pRenderer + far_display_mgr_ofs);

  if (pDisplayMgr == nullptr)
    return;

  // A list built before this copy of FAR loaded (a live reload) gets its smaller sizes here
  SK_FAR_AddDisplaySizes ( pDisplayMgr,
    *reinterpret_cast <void * const *> (pDisplayMgr + far_display_alloc_ofs) );

  SK_ComPtr <IDXGIFactory1> pFactory;

  if (FAILED (SK_FAR_GetCreateDXGIFactory1 () (IID_PPV_ARGS (&pFactory.p))))
    return;

  std::vector <far_display_entry_s> now_entries,
                                    listed_entries;

  SK_FAR_DisplaysNow    (pFactory.p,  now_entries);
  SK_FAR_DisplaysListed (pDisplayMgr, listed_entries);

  // No monitor at all (the game keeps its virtual one), or nothing changed for the game
  if (now_entries.empty () || now_entries == listed_entries)
  {
    if (std::exchange (message, false))
      dll_log->Log ( L"[FAR Window]  Displays changed; the game's list still matches them (%ws)",
                       SK_FAR_DescribeDisplays (now_entries).c_str () );
    return;
  }

  message = false;

  dll_log->Log ( L"[FAR Window]  Displays changed; the game's list is built again. It had: %ws",
                   SK_FAR_DescribeDisplays (listed_entries).c_str () );
  dll_log->Log ( L"[FAR Window]  DXGI lists now: %ws",
                   SK_FAR_DescribeDisplays (now_entries).c_str () );

  if (! SK_FAR_RebuildDisplayList (pDisplayMgr))
    return;

  listed_entries.clear ();
  SK_FAR_DisplaysListed (pDisplayMgr, listed_entries);

  dll_log->Log ( L"[FAR Window]  The game's list now has: %ws",
                   SK_FAR_DescribeDisplays (listed_entries).c_str () );

  // The display in use: the window's monitor, else the first in the list
  const HMONITOR hMonitor =
    IsWindow (game_window.hWnd) ? MonitorFromWindow (game_window.hWnd, MONITOR_DEFAULTTONEAREST)
                                : SK_GetCurrentRenderBackend ().monitor;

  int adapter = 0,
      output  = 0;

  SK_FAR_DisplayListEntry (pDisplayMgr, hMonitor, adapter, output);

  int* current  = reinterpret_cast <int *> (pDisplayMgr + 0x118);
  int* selected = reinterpret_cast <int *> (pDisplayMgr + 0x120);

  const int index = (adapter << 8) | output;

  dll_log->Log ( L"[FAR Window]  Display in use %d:%d -> %d:%d (the window's monitor)",
                   selected [0], selected [1], adapter, output );

  current  [0] = adapter; current  [1] = output;
  selected [0] = adapter; selected [1] = output;

  *far_sysdata_display = index;
  far_display_applied  = index;

  SK_FAR_MatchSavedResolution (pDisplayMgr);
}

// HDR switched as the game runs.
//
//  The game asks about HDR each time it resizes its swap chain and follows the answer there:
//    the swap chain's format and colour space, and the renderer's HDR flag that its draws pick
//      their SDR or HDR programs by. Some of its HDR setup runs only as it starts, though, for
//        the mode it started in:
//
//   - the pixel shaders for HDR output are loaded only when it started in HDR (the 2D ones,
//       hwshaderpf_hdr ... hwshaderpg_hdr, and FilterShaderCopyTex(SRGB)withHDR), and either
//         the SDR or the HDR tone map and lookup table (filtershadertonemap(_hdr),
//           tonemaplut_sdr/_hdr)
//   - the two copy programs for HDR output are built only then (empty in SDR), and the tone map
//       and lookup table programs only with the shaders of that mode: in HDR, the SDR tone map
//         wrote no HDR image, and the HDR output showed the same old frame
//   - the two compute shaders of the HDR10 output (hdrlastconvert(skippq2084).cso) too
//   - four 2D programs (hwshaderpft, -yuv, -yuva, -yuvb) and the 2D material's eight output
//       shaders (hwshaderpf ... hwshaderpfv) get the SDR shader or its _hdr variant
//
//  So the game, started in SDR, went black once a resize found its display in HDR: it drew
//    with HDR programs that did not exist. When the HDR flag changes (after a resize), FAR loads
//      what the new mode lacks with the game's own loader and points those programs at the new
//        mode's shaders, as the game's startup would have. A display whose HDR is turned on or
//          off in Windows (WM_DISPLAYCHANGE) gets the game a resize, which asks again.
//
//  Not switched: the colour fill program (hwfillcolor, hwfillcolor01 in HDR) and the 2D effects'
//    screen fill (EffectShaderFillScreen_HDR); they keep the mode the game started in.
//
//   copy programs: (after the last SDR program) mov r8,rbx | call | test | je |
//                    call [HDR flag getter] | test | je | xor r9d,r9d | mov [rsp+20h],r12d |
//                      lea r8,[shader files] | lea rdx,[name] | lea rcx,[shaders] | call [load] | ... (twice) |
//                        lea rdx,[pixel name] | lea rcx,[shaders] | call [find pixel] | lea rdx,[vertex name] |
//                          mov rbx,rax | lea rcx,[shaders] | call [find vertex] | mov rdx,rax |
//                            lea rcx,[program] | mov r8,rbx | call [make program] | ... (twice)
//   HDR10 output:  mov r8,rbx | call | call [HDR flag getter] | test | je | lea rdx,[name] |
//                    lea rcx,[files] | call [size] | lea rdx,[name] | mov rbx,rax | lea rcx,[files] |
//                      call [data] | mov rdx,rax | lea rcx,[slot] | mov r8,rbx | call [make compute] | ... (twice)
//   tone map:      mov ecx,r15d | lea rax,[SDR name] | cmovne ecx,r12d | lea r14,[HDR name] | ... |
//                    call [HDR flag getter] | ... | lea rcx,[SDR table] | lea rsi,[HDR table] | cmove rsi,rcx
//                  then its programs: mov rdx,r14 | lea rcx,[shaders] | call [find pixel] |
//                    lea rdx,[vertex name] | mov rbx,rax | lea rcx,[shaders] | call [find vertex] |
//                      mov rdx,rax | lea rcx,[program] | mov r8,rbx | call [make program] | test | je |
//                        mov rdx,rsi | ... (the table's)
//   2D programs:   lea rdi,[names+8] | mov ebx,r14d | lea r15,[programs] | nop | mov rdx,[rdi-8] | ...
//   2D material:   lea r14,[names+8] | nop | mov rdx,[r14-8] | ... | call [HDR flag getter] | test | je |
//                    mov rdx,[r14+8]   (names: vertex, pixel, pixel for HDR)
//                  mov rbx,rdi | mov [material],rbx | test rbx,rbx | je | mov rdx,rsi | call | test | je
//   solid fill:    call [HDR flag getter] | lea rcx,[shaders] | test | lea rdx,[HDR name] | jne |
//                    lea rdx,[SDR name] | call [find pixel]      (the screen fades' colour fill)
//                  its pixel shader's slot: lea rcx,[slot] | call | mov rax,[rbx+18h] | test | je |
//                    mov [slot],rax
//   effects:       call [HDR flag getter] | test | ... | lea rdx,[SDR table] | ... | lea rcx,[HDR table] |
//                    cmove rcx,rdx   (the effects' shader table: entries of 30h, the name first; the
//                    two differ in the full-screen fill only, EffectShaderFillScreen / _HDR)
//                  their shader list: mov [list],rax | test | je | mov r9,[rdi+18h] | mov r8d,[rdi+38h] |
//                    mov rdx,[rdi+30h] | call   (list: +0 vertex shaders, +8 pixel shaders (of 10h),
//                    +20h the table, +28h its entries)
//                  an entry's pixel shader: mov r8,[rdi] | lea rdx,[size] | lea rcx,[data] | call [find] |
//                    ... | mov rcx,r13 | mov rdx,[data] | call [make pixel]
//   HDR flag getter: mov rax,[renderer] | mov eax,[rax+flag] | ret
using far_shader_load_pfn  = int         (*)(void* shaders, const char* name, void* files, int vertex, int pixel);
using far_shader_find_pfn  = void**      (*)(void* shaders, const char* name);
using far_program_make_pfn = int         (*)(void* program, void** vertex, void** pixel);
using far_file_size_pfn    = uint32_t    (*)(void* files, const char* name);
using far_file_data_pfn    = const void* (*)(void* files, const char* name);
using far_compute_make_pfn = int         (*)(void* slot, const void* data, uint64_t size);
using far_effect_find_pfn  = int         (*)(const void** data, uint64_t* size, const char* name);
using far_pixel_make_pfn   = int         (*)(void* slot, const void* data, uint64_t size);

static constexpr int FAR_HDR_SPRITE_PROGRAMS  = 4; // {vertex, pixel} names, programs of 20h
static constexpr int FAR_HDR_MATERIAL_SHADERS = 8; // {vertex, pixel, HDR pixel} names, entries of 38h
static constexpr int FAR_HDR_EFFECT_SHADERS   = 4; // the effects' pixel shaders that differ by mode

// A game shader's slot: the shader, and whether the slot releases it
struct far_game_shader_slot {
  void*   shader = nullptr;
  uint8_t owned  = 0;
  uint8_t pad [7] = { };
};

struct far_hdr_live_s {
  bool                 ready     = false;
  uint8_t**            renderer  = nullptr;
  int32_t              flag_ofs  = 0;       // the renderer's HDR flag
  uint8_t*             shaders   = nullptr; // the game's shader list
  uint8_t*             files     = nullptr; // and its shader archive
  far_shader_load_pfn  load      = nullptr;
  far_shader_find_pfn  find_ps   = nullptr;
  far_shader_find_pfn  find_vs   = nullptr;
  far_program_make_pfn make      = nullptr;
  far_file_size_pfn    file_size = nullptr;
  far_file_data_pfn    file_data = nullptr;
  far_compute_make_pfn make_cs   = nullptr;

  const char*          copy_ps      [2] = { };
  const char*          copy_vs      [2] = { };
  uint8_t*             copy_program [2] = { };
  const char*          output_cs    [2] = { };
  uint8_t*             output_slot  [2] = { };
  const char*          tonemap      [2] = { }; // SDR, HDR
  const char*          lut          [2] = { };
  const char*          tonemap_vs       = nullptr;
  const char*          lut_vs           = nullptr;
  uint8_t*             tonemap_program  = nullptr;
  uint8_t*             lut_program      = nullptr;
  const char* const*   sprite_names     = nullptr;
  uint8_t*             sprite_programs  = nullptr;
  const char* const*   material_names   = nullptr;
  uint8_t**            material         = nullptr;

  // The two fills each mode picks once (both optional: without them the switch still works)
  const char*          fill_ps      [2] = { };     // SDR, HDR
  far_game_shader_slot* fill_slot       = nullptr;
  uint8_t**            effects          = nullptr; // the effects' shader list
  const uint8_t*       effect_table [2] = { };     // SDR, HDR
  far_effect_find_pfn  effect_find      = nullptr;
  far_pixel_make_pfn   effect_make      = nullptr;

  // The effects' pixel shaders FAR made for each mode, as the list's own (kept for the whole run, as
  //   the list's are: a pixel shader the list no longer holds may still be in use)
  struct {
    uint32_t             index = UINT32_MAX;
    far_game_shader_slot made [2];                 // SDR, HDR
  }                    effect_ps [FAR_HDR_EFFECT_SHADERS];

  int                  built            = -1; // the mode FAR last saw the game in
} static far_hdr_live;

static uint8_t*
SK_FAR_RipTarget (uint8_t* pInsn, int disp)
{
  return pInsn + disp + 4 + *reinterpret_cast <const int32_t *> (pInsn + disp);
}

void
SK_FAR_FindGameHDRSwitch (const SK_FAR_CodeScan& scan)
{
  uint8_t* pCopy =
    scan.find ( { 0x4C, 0x8B, 0xC3,                         // mov  r8,rbx
                  0xE8,   -1,   -1,   -1,   -1,             // call
                  0x85, 0xC0,                               // test eax,eax
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0xE8,   -1,   -1,   -1,   -1,             // call [HDR flag getter]
                  0x85, 0xC0,                               // test eax,eax
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0x45, 0x33, 0xC9,                         // xor  r9d,r9d
                  0x44, 0x89, 0x64, 0x24, 0x20,             // mov  [rsp+20h],r12d
                  0x4C, 0x8D, 0x05,   -1,   -1,   -1,   -1, // lea  r8,[shader files]
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[name]
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0xE8,   -1,   -1,   -1,   -1,             // call [load]
                  0x85, 0xC0,                               // test eax,eax
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0x45, 0x33, 0xC9,                         // xor  r9d,r9d
                  0x44, 0x89, 0x64, 0x24, 0x20,             // mov  [rsp+20h],r12d
                  0x4C, 0x8D, 0x05,   -1,   -1,   -1,   -1, // lea  r8,[shader files]
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[name]
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0xE8,   -1,   -1,   -1,   -1,             // call [load]
                  0x85, 0xC0,                               // test eax,eax
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[pixel name]       (113)
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0xE8,   -1,   -1,   -1,   -1,             // call [find pixel]
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[vertex name]      (132)
                  0x48, 0x8B, 0xD8,                         // mov  rbx,rax
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0xE8,   -1,   -1,   -1,   -1,             // call [find vertex]
                  0x48, 0x8B, 0xD0,                         // mov  rdx,rax
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[program]          (157)
                  0x4C, 0x8B, 0xC3,                         // mov  r8,rbx
                  0xE8,   -1,   -1,   -1,   -1,             // call [make program]
                  0x85, 0xC0,                               // test eax,eax
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[pixel name]       (180)
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0xE8,   -1,   -1,   -1,   -1,             // call [find pixel]
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[vertex name]      (199)
                  0x48, 0x8B, 0xD8,                         // mov  rbx,rax
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0xE8,   -1,   -1,   -1,   -1,             // call [find vertex]
                  0x48, 0x8B, 0xD0,                         // mov  rdx,rax
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[program]          (224)
                  0x4C, 0x8B, 0xC3,                         // mov  r8,rbx
                  0xE8                                      // call [make program]
                }, 1, true );

  uint8_t* pOutput =
    scan.find ( { 0x4C, 0x8B, 0xC3,                         // mov  r8,rbx
                  0xE8,   -1,   -1,   -1,   -1,             // call
                  0xE8,   -1,   -1,   -1,   -1,             // call [HDR flag getter]
                  0x85, 0xC0,                               // test eax,eax
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[name]             (21)
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[files]
                  0xE8,   -1,   -1,   -1,   -1,             // call [size]
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[name]
                  0x48, 0x8B, 0xD8,                         // mov  rbx,rax
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[files]
                  0xE8,   -1,   -1,   -1,   -1,             // call [data]
                  0x48, 0x8B, 0xD0,                         // mov  rdx,rax
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[slot]             (65)
                  0x4C, 0x8B, 0xC3,                         // mov  r8,rbx
                  0xE8,   -1,   -1,   -1,   -1,             // call [make compute shader]
                  0x85, 0xC0,                               // test eax,eax
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[name]             (88)
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[files]
                  0xE8,   -1,   -1,   -1,   -1,             // call [size]
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[name]
                  0x48, 0x8B, 0xD8,                         // mov  rbx,rax
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[files]
                  0xE8,   -1,   -1,   -1,   -1,             // call [data]
                  0x48, 0x8B, 0xD0,                         // mov  rdx,rax
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[slot]             (132)
                  0x4C, 0x8B, 0xC3,                         // mov  r8,rbx
                  0xE8                                      // call [make compute shader]
                }, 1, true );

  uint8_t* pTonemap =
    scan.find ( { 0x44, 0x89, 0x64, 0x24, 0x20,             // mov  [rsp+20h],r12d
                  0x41, 0x8B, 0xCF,                         // mov  ecx,r15d
                  0x48, 0x8D, 0x05,   -1,   -1,   -1,   -1, // lea  rax,[SDR name]
                  0x41, 0x0F, 0x45, 0xCC,                   // cmovne ecx,r12d
                  0x4C, 0x8D, 0x35,   -1,   -1,   -1,   -1, // lea  r14,[HDR name]
                  0x85, 0xC9,                               // test ecx,ecx
                  0x4C, 0x8D, 0x05,   -1,   -1,   -1,   -1, // lea  r8,[files]
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0x4C, 0x0F, 0x44, 0xF0,                   // cmove r14,rax
                  0x45, 0x33, 0xC9,                         // xor  r9d,r9d
                  0x49, 0x8B, 0xD6,                         // mov  rdx,r14
                  0xE8,   -1,   -1,   -1,   -1,             // call [load]
                  0x85, 0xC0,                               // test eax,eax
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0xE8,   -1,   -1,   -1,   -1,             // call [HDR flag getter]
                  0x85, 0xC0,                               // test eax,eax
                  0x44, 0x89, 0x64, 0x24, 0x20,             // mov  [rsp+20h],r12d
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[SDR table name]   (77)
                  0x48, 0x8D, 0x35,   -1,   -1,   -1,   -1, // lea  rsi,[HDR table name]   (84)
                  0x48, 0x0F, 0x44, 0xF1                    // cmove rsi,rcx
                }, 1, true );

  uint8_t* pTonemapPrograms =
    scan.find ( { 0x49, 0x8B, 0xD6,                         // mov  rdx,r14 (the tone map)
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0xE8,   -1,   -1,   -1,   -1,             // call [find pixel]
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[vertex name]      (15)
                  0x48, 0x8B, 0xD8,                         // mov  rbx,rax
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0xE8,   -1,   -1,   -1,   -1,             // call [find vertex]
                  0x48, 0x8B, 0xD0,                         // mov  rdx,rax
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[program]          (40)
                  0x4C, 0x8B, 0xC3,                         // mov  r8,rbx
                  0xE8,   -1,   -1,   -1,   -1,             // call [make program]
                  0x85, 0xC0,                               // test eax,eax
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0x48, 0x8B, 0xD6,                         // mov  rdx,rsi (the lookup table)
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0xE8,   -1,   -1,   -1,   -1,             // call [find pixel]
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[vertex name]      (78)
                  0x48, 0x8B, 0xD8,                         // mov  rbx,rax
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0xE8,   -1,   -1,   -1,   -1,             // call [find vertex]
                  0x48, 0x8B, 0xD0,                         // mov  rdx,rax
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[program]          (103)
                  0x4C, 0x8B, 0xC3,                         // mov  r8,rbx
                  0xE8                                      // call [make program]
                }, 1, true );

  uint8_t* pSprites =
    scan.find ( { 0x48, 0x8D, 0x3D,   -1,   -1,   -1,   -1, // lea  rdi,[names+8]
                  0x41, 0x8B, 0xDE,                         // mov  ebx,r14d
                  0x4C, 0x8D, 0x3D,   -1,   -1,   -1,   -1, // lea  r15,[programs]
                  0x90,                                     // nop
                  0x48, 0x8B, 0x57, 0xF8,                   // mov  rdx,[rdi-8]
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0xE8,   -1,   -1,   -1,   -1,             // call [find vertex]
                  0x48, 0x8B, 0xF0,                         // mov  rsi,rax
                  0xE8,   -1,   -1,   -1,   -1,             // call [HDR flag getter]
                  0x48, 0x8B, 0x17,                         // mov  rdx,[rdi]
                  0x85, 0xC0,                               // test eax,eax
                  0x74, 0x1C,                               // je
                  0x4C, 0x8B, 0xCA,                         // mov  r9,rdx
                  0x4C, 0x8D, 0x05,   -1,   -1,   -1,   -1, // lea  r8,["%s_hdr"]
                  0xBA, 0x40, 0x00, 0x00, 0x00              // mov  edx,40h
                }, 1, true );

  uint8_t* pMaterialNames =
    scan.find ( { 0x4C, 0x8D, 0x35,   -1,   -1,   -1,   -1, // lea  r14,[names+8]
                  0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00,       // nop
                  0x49, 0x8B, 0x56, 0xF8,                   // mov  rdx,[r14-8]
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0xE8,   -1,   -1,   -1,   -1,             // call [find vertex]
                  0x48, 0x8B, 0xE8,                         // mov  rbp,rax
                  0x49, 0x8B, 0x16,                         // mov  rdx,[r14]
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]
                  0xE8,   -1,   -1,   -1,   -1,             // call [find pixel]
                  0x48, 0x8B, 0xF8,                         // mov  rdi,rax
                  0xE8,   -1,   -1,   -1,   -1,             // call [HDR flag getter]
                  0x85, 0xC0,                               // test eax,eax
                  0x74, 0x15,                               // je
                  0x49, 0x8B, 0x56, 0x08                    // mov  rdx,[r14+8]
                }, 1, true );

  uint8_t* pMaterial =
    scan.find ( { 0x48, 0x8B, 0xDF,                         // mov  rbx,rdi
                  0x48, 0x89, 0x1D,   -1,   -1,   -1,   -1, // mov  [material],rbx
                  0x48, 0x85, 0xDB,                         // test rbx,rbx
                  0x74,   -1,                               // je
                  0x48, 0x8B, 0xD6,                         // mov  rdx,rsi
                  0xE8,   -1,   -1,   -1,   -1,             // call
                  0x85, 0xC0,                               // test eax,eax
                  0x74                                      // je
                }, 1, true );

  uint8_t* pFill =
    scan.find ( { 0xE8,   -1,   -1,   -1,   -1,             // call [HDR flag getter]
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[shaders]          (8)
                  0x85, 0xC0,                               // test eax,eax
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[HDR name]         (17)
                  0x75, 0x07,                               // jne
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[SDR name]         (26)
                  0xE8,   -1,   -1,   -1,   -1,             // call [find pixel]           (31)
                  0x48, 0x8B, 0xD8,                         // mov  rbx,rax
                  0x48, 0x85, 0xF6,                         // test rsi,rsi
                  0x74,   -1,                               // je
                  0x48, 0x85, 0xC0,                         // test rax,rax
                  0x74                                      // je
                }, 1, true );

  uint8_t* pFillSlot =
    scan.find ( { 0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[slot]             (3)
                  0xE8,   -1,   -1,   -1,   -1,             // call
                  0x48, 0x8B, 0x43, 0x18,                   // mov  rax,[rbx+18h]
                  0x48, 0x85, 0xC0,                         // test rax,rax
                  0x74, 0x10,                               // je
                  0x48, 0x89, 0x05,   -1,   -1,   -1,   -1, // mov  [slot],rax             (24)
                  0xC6, 0x05,   -1,   -1,   -1,   -1, 0x00  // mov  byte [slot+8],0
                }, 1, true );

  uint8_t* pEffectTables =
    scan.find ( { 0xE8,   -1,   -1,   -1,   -1,             // call [HDR flag getter]
                  0x85, 0xC0,                               // test eax,eax
                  0xC7, 0x45, 0x07,   -1, 0x00, 0x00, 0x00, // mov  [rbp+7],entries
                  0x48, 0x8D, 0x15,   -1,   -1,   -1,   -1, // lea  rdx,[SDR table]        (17)
                  0x48, 0xC7, 0x45, 0x0F, -1,   -1,   -1,   -1,
                  0xB8,   -1,   -1,   -1,   -1,             // mov  eax,...
                  0x48, 0xC7, 0x45, 0x17, -1,   -1,   -1,   -1,
                  0x66, 0x89, 0x45, 0x2B,                   // mov  [rbp+2Bh],ax
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[HDR table]        (49)
                  0x48, 0x0F, 0x44, 0xCA                    // cmove rcx,rdx
                }, 1, true );

  uint8_t* pEffects =
    scan.find ( { 0x48, 0x89, 0x05,   -1,   -1,   -1,   -1, // mov  [list],rax             (3)
                  0x48, 0x85, 0xC0,                         // test rax,rax
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0x4C, 0x8B, 0x4F, 0x18,                   // mov  r9,[rdi+18h]
                  0x44, 0x8B, 0x47, 0x38,                   // mov  r8d,[rdi+38h] (entries)
                  0x48, 0x8B, 0x57, 0x30,                   // mov  rdx,[rdi+30h] (table)
                  0xE8                                      // call
                }, 1, true );

  uint8_t* pEffectPixel =
    scan.find ( { 0x4C, 0x8B, 0x07,                         // mov  r8,[rdi] (the entry's name)
                  0x48, 0x8D, 0x94, 0x24, 0x90, 0x00, 0x00, 0x00, // lea rdx,[rsp+90h] (size)
                  0x48, 0x8D, 0x8C, 0x24, 0xA0, 0x00, 0x00, 0x00, // lea rcx,[rsp+0A0h] (data)
                  0xE8,   -1,   -1,   -1,   -1,             // call [find]                 (20)
                  0x85, 0xC0,                               // test eax,eax
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0x4C, 0x8B, 0x84, 0x24, 0x90, 0x00, 0x00, 0x00, // mov r8,[rsp+90h]
                  0x49, 0x8B, 0xCD,                         // mov  rcx,r13 (its pixel shader)
                  0x48, 0x8B, 0x94, 0x24, 0xA0, 0x00, 0x00, 0x00, // mov rdx,[rsp+0A0h]
                  0xE8                                      // call [make pixel]           (52)
                }, 1, true );

  if ( pCopy    == nullptr || pOutput        == nullptr || pTonemap  == nullptr || pTonemapPrograms == nullptr ||
       pSprites == nullptr || pMaterialNames == nullptr || pMaterial == nullptr )
  {
    dll_log->Log ( L"[FAR Window]  The game's HDR setup not found (%p %p %p %p %p %p %p; none in the "
                   L"Compat executables); the game keeps the HDR it started with",
                     pCopy, pOutput, pTonemap, pTonemapPrograms, pSprites, pMaterialNames, pMaterial );
    return;
  }

  // Each block asks the same getter: mov rax,[renderer] | mov eax,[rax+flag] | ret
  uint8_t* pGetter = SK_FAR_RipTarget (pCopy, 17);

  if ( pGetter != SK_FAR_RipTarget (pOutput,        9) ||
       pGetter != SK_FAR_RipTarget (pTonemap,      66) ||
       pGetter != SK_FAR_RipTarget (pSprites,      38) ||
       pGetter != SK_FAR_RipTarget (pMaterialNames, 51) ||
       SK_FAR_RipTarget (pCopy, 54) != SK_FAR_RipTarget (pTonemapPrograms, 6) ||
       pGetter [0] != 0x48 || pGetter [1] != 0x8B || pGetter [2] != 0x05 ||
       pGetter [7] != 0x8B || pGetter [8] != 0x40 || pGetter [10] != 0xC3 )
  {
    dll_log->Log ( L"[FAR Window]  The game's HDR setup asks something else than expected (%p); "
                   L"the game keeps the HDR it started with", pGetter );
    return;
  }

  auto& h = far_hdr_live;

  h.renderer        = reinterpret_cast <uint8_t **> (SK_FAR_RipTarget (pGetter, 3));
  h.flag_ofs        = pGetter [9];
  h.files           = SK_FAR_RipTarget (pCopy,  40);
  h.shaders         = SK_FAR_RipTarget (pCopy,  54);
  h.load            = reinterpret_cast <far_shader_load_pfn>  (SK_FAR_RipTarget (pCopy,  59));
  h.find_ps         = reinterpret_cast <far_shader_find_pfn>  (SK_FAR_RipTarget (pCopy, 128));
  h.find_vs         = reinterpret_cast <far_shader_find_pfn>  (SK_FAR_RipTarget (pCopy, 150));
  h.make            = reinterpret_cast <far_program_make_pfn> (SK_FAR_RipTarget (pCopy, 168));
  h.copy_ps      [0] = reinterpret_cast <const char *> (SK_FAR_RipTarget (pCopy, 116));
  h.copy_vs      [0] = reinterpret_cast <const char *> (SK_FAR_RipTarget (pCopy, 135));
  h.copy_program [0] =                                  SK_FAR_RipTarget (pCopy, 160);
  h.copy_ps      [1] = reinterpret_cast <const char *> (SK_FAR_RipTarget (pCopy, 183));
  h.copy_vs      [1] = reinterpret_cast <const char *> (SK_FAR_RipTarget (pCopy, 202));
  h.copy_program [1] =                                  SK_FAR_RipTarget (pCopy, 227);

  h.file_size       = reinterpret_cast <far_file_size_pfn>    (SK_FAR_RipTarget (pOutput,  36));
  h.file_data       = reinterpret_cast <far_file_data_pfn>    (SK_FAR_RipTarget (pOutput,  58));
  h.make_cs         = reinterpret_cast <far_compute_make_pfn> (SK_FAR_RipTarget (pOutput,  76));
  h.output_cs   [0] = reinterpret_cast <const char *> (SK_FAR_RipTarget (pOutput,  24));
  h.output_slot [0] =                                  SK_FAR_RipTarget (pOutput,  68);
  h.output_cs   [1] = reinterpret_cast <const char *> (SK_FAR_RipTarget (pOutput,  91));
  h.output_slot [1] =                                  SK_FAR_RipTarget (pOutput, 135);

  h.tonemap [0]     = reinterpret_cast <const char *> (SK_FAR_RipTarget (pTonemap, 11));
  h.tonemap [1]     = reinterpret_cast <const char *> (SK_FAR_RipTarget (pTonemap, 22));
  h.lut     [0]     = reinterpret_cast <const char *> (SK_FAR_RipTarget (pTonemap, 80));
  h.lut     [1]     = reinterpret_cast <const char *> (SK_FAR_RipTarget (pTonemap, 87));
  h.tonemap_vs      = reinterpret_cast <const char *> (SK_FAR_RipTarget (pTonemapPrograms,  18));
  h.tonemap_program =                                  SK_FAR_RipTarget (pTonemapPrograms,  43);
  h.lut_vs          = reinterpret_cast <const char *> (SK_FAR_RipTarget (pTonemapPrograms,  81));
  h.lut_program     =                                  SK_FAR_RipTarget (pTonemapPrograms, 106);

  // Both loops point at their name tables' second column
  h.sprite_names    = reinterpret_cast <const char * const *> (SK_FAR_RipTarget (pSprites,       3) - 8);
  h.sprite_programs =                                          SK_FAR_RipTarget (pSprites,      13);
  h.material_names  = reinterpret_cast <const char * const *> (SK_FAR_RipTarget (pMaterialNames, 3) - 8);
  h.material        = reinterpret_cast <uint8_t **>            (SK_FAR_RipTarget (pMaterial,      6));

  // The solid fill: the same getter, shader list and pixel shader lookup as the rest
  if ( pFill != nullptr && pFillSlot != nullptr &&
       SK_FAR_RipTarget (pFill,     1) == pGetter    &&
       SK_FAR_RipTarget (pFill,     8) == h.shaders  &&
       SK_FAR_RipTarget (pFill,    31) == reinterpret_cast <uint8_t *> (h.find_ps) &&
       SK_FAR_RipTarget (pFillSlot, 3) == SK_FAR_RipTarget (pFillSlot, 24) )
  {
    h.fill_ps [0] = reinterpret_cast <const char *>          (SK_FAR_RipTarget (pFill,    26));
    h.fill_ps [1] = reinterpret_cast <const char *>          (SK_FAR_RipTarget (pFill,    17));
    h.fill_slot   = reinterpret_cast <far_game_shader_slot *> (SK_FAR_RipTarget (pFillSlot, 3));
  }

  else
    dll_log->Log ( L"[FAR Window]  The game's solid fill not found (%p %p); it keeps the HDR the game "
                   L"started with", pFill, pFillSlot );

  // The effects: the same getter
  if ( pEffectTables != nullptr && pEffects != nullptr && pEffectPixel != nullptr &&
       SK_FAR_RipTarget (pEffectTables, 1) == pGetter )
  {
    h.effect_table [0] = SK_FAR_RipTarget (pEffectTables, 17);
    h.effect_table [1] = SK_FAR_RipTarget (pEffectTables, 49);
    h.effects          = reinterpret_cast <uint8_t **>          (SK_FAR_RipTarget (pEffects,      3));
    h.effect_find      = reinterpret_cast <far_effect_find_pfn> (SK_FAR_RipTarget (pEffectPixel, 20));
    h.effect_make      = reinterpret_cast <far_pixel_make_pfn>  (SK_FAR_RipTarget (pEffectPixel, 52));
  }

  else
    dll_log->Log ( L"[FAR Window]  The game's effect shaders not found (%p %p %p); their full-screen fill "
                   L"keeps the HDR the game started with", pEffectTables, pEffects, pEffectPixel );

  h.ready = true;

  dll_log->Log ( L"[FAR Window]  The game switches HDR as it runs (setup @ %p, %p; shaders @ %p, "
                 L"HDR flag at +%Xh of the renderer @ %p)",
                   pCopy, pOutput, h.shaders, h.flag_ofs, h.renderer );
}

// The game's shader of that name, loaded (its pixel shader only, as the startup loads these)
static void**
SK_FAR_GameShader (const char* name, bool pixel, int* loaded = nullptr)
{
  auto& h = far_hdr_live;

  void** shader =
    pixel ? h.find_ps (h.shaders, name)
          : h.find_vs (h.shaders, name);

  if ((shader == nullptr || *shader == nullptr) && pixel && loaded != nullptr)
  {
    if (h.load (h.shaders, name, h.files, 0, 1) != 0)
    {
      shader = h.find_ps (h.shaders, name);
      ++(*loaded);
    }

    else
      dll_log->Log (L"[FAR Window]  The game's shader %hs did not load", name);
  }

  return (shader != nullptr && *shader != nullptr) ? shader : nullptr;
}

// The game's HDR setup, for the mode it now runs in: runs on the render thread, between frames
static void
SK_FAR_BuildGameHDR (bool hdr)
{
  auto& h = far_hdr_live;

  int loaded   = 0,
      programs = 0,
      skipped  = 0;

  // The tone map and lookup table of this mode, and their programs
  const struct { const char* vs; const char* ps; uint8_t* program; } tonemaps [] = {
    { h.tonemap_vs, h.tonemap [hdr], h.tonemap_program },
    { h.lut_vs,     h.lut     [hdr], h.lut_program     }
  };

  for ( const auto& tonemap : tonemaps )
  {
    void** vs = SK_FAR_GameShader (tonemap.vs, false);
    void** ps = SK_FAR_GameShader (tonemap.ps, true, &loaded);

    if ( vs != nullptr && ps != nullptr &&
         *reinterpret_cast <void **> (tonemap.program) == *vs && h.make (tonemap.program, vs, ps) != 0 )
      ++programs;
    else
      ++skipped;
  }

  if (hdr)
  {
    for ( int i = 0; i < FAR_HDR_MATERIAL_SHADERS; ++i )
      SK_FAR_GameShader (h.material_names [i * 3 + 2], true, &loaded);

    // The copy programs and the HDR10 output, made once
    for ( int i = 0; i < 2; ++i )
    {
      if (*reinterpret_cast <void **> (h.copy_program [i]) == nullptr)
      {
        void** vs = SK_FAR_GameShader (h.copy_vs [i], false);
        void** ps = SK_FAR_GameShader (h.copy_ps [i], true, &loaded);

        if (vs != nullptr && ps != nullptr && h.make (h.copy_program [i], vs, ps) != 0)
          ++programs;
        else
          ++skipped;
      }

      if (*reinterpret_cast <void **> (h.output_slot [i]) == nullptr)
      {
        const uint32_t size = h.file_size (h.files, h.output_cs [i]);
        const void*    data = h.file_data (h.files, h.output_cs [i]);

        if (size != 0 && data != nullptr && h.make_cs (h.output_slot [i], data, size) != 0)
          ++loaded;
        else
        {
          ++skipped;
          dll_log->Log (L"[FAR Window]  The game's compute shader %hs did not load", h.output_cs [i]);
        }
      }
    }
  }

  // 2D programs: the vertex shader stays, the pixel shader is this mode's
  for ( int i = 0; i < FAR_HDR_SPRITE_PROGRAMS; ++i )
  {
    char name [64] = { };

    snprintf (name, sizeof (name), hdr ? "%s_hdr" : "%s", h.sprite_names [i * 2 + 1]);

    uint8_t* program = h.sprite_programs + i * 0x20;
    void**   vs      = SK_FAR_GameShader (h.sprite_names [i * 2], false);
    void**   ps      = SK_FAR_GameShader (name, true, &loaded);

    if ( vs != nullptr && ps != nullptr &&
         *reinterpret_cast <void **> (program) == *vs && h.make (program, vs, ps) != 0 )
      ++programs;
    else
      ++skipped;
  }

  // The 2D material's output shaders (its own pixel shaders stay SDR, as the game makes them)
  if (uint8_t* material = *h.material; material != nullptr)
  {
    for ( int i = 0; i < FAR_HDR_MATERIAL_SHADERS; ++i )
    {
      uint8_t* entry = material + 0x30 + i * 0x38;
      void**   vs    = SK_FAR_GameShader (h.material_names [i * 3], false);
      void**   ps    = SK_FAR_GameShader (h.material_names [i * 3 + (hdr ? 2 : 1)], true, &loaded);

      // {vertex shader, owned}, {pixel shader, owned}, {output pixel shader, owned}
      if ( vs != nullptr && ps != nullptr && *reinterpret_cast <void **> (entry) == *vs &&
           entry [0x28] == 0 )
      {
        *reinterpret_cast <void **> (entry + 0x20) = *ps;
        ++programs;
      }
      else
        ++skipped;
    }
  }

  // The solid fill (the screen fades): its slot holds the game's pixel shader, not owned
  if (h.fill_slot != nullptr)
  {
    void** ps    = SK_FAR_GameShader (h.fill_ps [  hdr], true, &loaded);
    void** other = SK_FAR_GameShader (h.fill_ps [! hdr], true);
    void*  now   = h.fill_slot->shader;

    if ( ps != nullptr && h.fill_slot->owned == 0 &&
         ( now == *ps || (other != nullptr && now == *other) ) )
    {
      h.fill_slot->shader = *ps;
      ++programs;
    }
    else
      ++skipped;
  }

  // The effects' pixel shaders whose names differ by mode (the full-screen fill): FAR makes each
  //   mode's once and puts it in the list (the list's own stays made, unused)
  if (uint8_t* list = h.effects != nullptr ? *h.effects : nullptr; list != nullptr)
  {
    const auto* table   = *reinterpret_cast <const uint8_t * const *> (list + 0x20);
    const auto  entries = *reinterpret_cast <const uint32_t        *> (list + 0x28);
    auto*       pixel   = *reinterpret_cast <far_game_shader_slot  **> (list + 0x08);

    // The list was made from one of the two tables
    const bool known =
      table == h.effect_table [0] || table == h.effect_table [1];

    int differ = 0;

    for ( uint32_t i = 0; known && pixel != nullptr && i < entries && i < 0xFF; ++i )
    {
      const char* name [2] = {
        *reinterpret_cast <const char * const *> (h.effect_table [0] + i * 0x30),
        *reinterpret_cast <const char * const *> (h.effect_table [1] + i * 0x30)
      };

      if (name [0] == nullptr || name [1] == nullptr || strcmp (name [0], name [1]) == 0)
        continue;

      if (differ == FAR_HDR_EFFECT_SHADERS)
      {
        ++skipped;
        continue;
      }

      auto& e = h.effect_ps [differ++];

      if (e.index != i)
      {
        e       = { };
        e.index = i;
      }

      if (e.made [hdr].shader == nullptr)
      {
        const void* data = nullptr;
        uint64_t    size = 0;

        if ( h.effect_find (&data, &size, name [hdr]) != 0 &&
             h.effect_make (&e.made [hdr], data, size) != 0 )
          ++loaded;
        else
          dll_log->Log (L"[FAR Window]  The game's effect shader %hs did not load", name [hdr]);
      }

      if (e.made [hdr].shader != nullptr)
      {
        pixel [i].shader = e.made [hdr].shader;
        ++programs;
      }
      else
        ++skipped;
    }

    if (! known)
      ++skipped;
  }

  dll_log->Log ( L"[FAR Window]  The game now runs in %ws: %d shaders loaded, %d programs set for it, "
                 L"%d not", hdr ? L"HDR" : L"SDR", loaded, programs, skipped );
}

// A display's description as it is now, by its name (\\.\DISPLAY1): from a new factory, as an
//   old one keeps the descriptions it was made with, HDR included
static bool
SK_FAR_DisplayDescNow (const wchar_t* wszDevice, DXGI_OUTPUT_DESC1* pDesc)
{
  SK_ComPtr <IDXGIFactory1> pFactory;

  if ( SK_FAR_GetCreateDXGIFactory1 () == nullptr ||
       FAILED (SK_FAR_GetCreateDXGIFactory1 () (IID_PPV_ARGS (&pFactory.p))) )
    return false;

  SK_ComPtr <IDXGIAdapter1> pAdapter;

  for ( UINT a = 0; SUCCEEDED (pFactory->EnumAdapters1 (a, &pAdapter.p)); ++a, pAdapter.Release () )
  {
    SK_ComPtr <IDXGIOutput> pOutput;

    for ( UINT o = 0; SUCCEEDED (pAdapter->EnumOutputs (o, &pOutput.p)); ++o, pOutput.Release () )
    {
      SK_ComQIPtr <IDXGIOutput6> pOutput6 (pOutput);
      DXGI_OUTPUT_DESC1          desc = { };

      if ( pOutput6 != nullptr && SUCCEEDED (pOutput6->GetDesc1 (&desc)) &&
           _wcsicmp (desc.DeviceName, wszDevice) == 0 )
      {
        *pDesc = desc;

        return true;
      }
    }
  }

  return false;
}

// Whether the display the game's window is on shows HDR now
static int
SK_FAR_GameDisplayHDR (void)
{
  MONITORINFOEXW mi = { };
                 mi.cbSize = sizeof (mi);

  DXGI_OUTPUT_DESC1 desc = { };

  if ( ! GetMonitorInfoW (MonitorFromWindow (game_window.hWnd, MONITOR_DEFAULTTONEAREST), &mi) ||
       ! SK_FAR_DisplayDescNow (mi.szDevice, &desc) )
    return -1;

  return desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? 1 : 0;
}

// Called every frame
void
SK_FAR_FollowGameHDR (void)
{
  static ULONGLONG handled = 0; // the display change being compared after
  static ULONGLONG next    = 0; // when to compare next
  static int       checks  = 4; // how many times it was

  auto& h = far_hdr_live;

  if (! h.ready)
    return;

  uint8_t* pRenderer = *h.renderer;

  if (pRenderer == nullptr)
    return;

  const int hdr =
    *reinterpret_cast <const int32_t *> (pRenderer + h.flag_ofs) != 0 ? 1 : 0;

  // The game's startup set it up for the mode it runs in; FAR loaded again sets it up as an
  //   earlier copy may have left it (that copy's switch, or one it did not have)
  if (h.built == -1)
  {
    extern bool SK_FAR_Reloaded;

    h.built = hdr;

    if (SK_FAR_Reloaded)
      SK_FAR_BuildGameHDR (hdr != 0);
  }

  else if (hdr != h.built)
  {
    h.built = hdr;

    SK_FAR_BuildGameHDR (hdr != 0);
  }

  // HDR turned on or off in Windows (WM_DISPLAYCHANGE): the game asks again as it resizes. DXGI
  //   can still report the old state just after the message, so the display is compared a few
  //     times after each change: 0.5, 1.5, 3.5 and 7.5 s after it
  const ULONGLONG now     = GetTickCount64 ();
  const ULONGLONG changed = far_display_changed.load ();

  if (changed != handled)
  {
    handled = changed;
    checks  = 0;
    next    = changed + 500;
  }

  if (checks >= 4 || now < next || far_display_mgr_ofs == 0)
    return;

  next = now + 1000ULL * (1ULL << checks);
  ++checks;

  const int display_hdr = SK_FAR_GameDisplayHDR ();

  dll_log->Log ( L"[FAR Window]  Displays changed: the game's display shows %ws, the game %ws (check %d)",
                   display_hdr == 1 ? L"HDR" : display_hdr == 0 ? L"SDR" : L"(not found)",
                   hdr ? L"HDR" : L"SDR", checks );

  if (display_hdr == -1 || display_hdr == hdr)
    return;

  uint8_t* pDisplayMgr =
    *reinterpret_cast <uint8_t * const *> (pRenderer + far_display_mgr_ofs);

  if (pDisplayMgr == nullptr)
    return;

  checks = 4;

  // +20h: a resize is due (the game resizes to its requested size, +8h)
  dll_log->Log ( L"[FAR Window]  The game's display now shows %ws; the game resizes to switch",
                   display_hdr ? L"HDR" : L"SDR" );

  *reinterpret_cast <int32_t *> (pDisplayMgr + 0x20) = 1;
}

// HDR as the game started.
//
//  The game asks whether its display shows HDR (IDXGIOutput6::GetDesc1: its colour space is
//    HDR10's) as it creates its swap chain, and again each time it resizes it (applying the
//      graphics options does), and gives the swap chain the format and colour space of the answer
//        (R10G10B10A2 and HDR10, else R8G8B8A8 and sRGB). Its rendering is set up for SDR or HDR
//          only as it starts. A game started over Remote Desktop (no HDR) went black once its
//            display list had the HDR display in it and a resolution was applied: the swap chain
//              took HDR10, and the SDR rendering never wrote it. The same for a display whose HDR
//                is turned on or off in Windows while the game runs.
//
//  Once the game's swap chain exists, FAR answers with the colour space the game kept from its
//    last answer whenever the display's HDR differs from it, so the game keeps the output it
//      started with until it restarts, unless FAR found the game's HDR setup (above): then the
//        game gets the display's answer and switches. Not in the Compat executables, which ask
//          about no HDR.
//
//   the question: mov r8,[rcx] | lea rdx,[rbp+desc] | call [r8+0D8h] (GetDesc1) |
//                   mov ecx,[rbp+colour space] | mov [rdi+kept colour space],ecx | cmp ecx,0Ch |
//                     jne | mov dword [rdi+kept HDR],1
//     the call becomes nop | call FAR's thunk (mov r8,rdi: the game's swap chain settings), so it
//       returns to the game's next instruction
//   swap chain made: cmp byte [made],0 | jne | xor r9d,r9d | xor r8d,r8d | mov edx,0C8h
static const uint8_t* far_swapchain_made = nullptr;
static int32_t        far_hdr_kept_cs    = 0; // the game's colour space, in its swap chain settings
static int32_t        far_hdr_kept_on    = 0; // and whether it is HDR10's

static HRESULT
SK_FAR_GameOutputDesc1 (IDXGIOutput6* pOutput, DXGI_OUTPUT_DESC1* pDesc, const uint8_t* pSettings)
{
  const HRESULT hr = pOutput->GetDesc1 (pDesc);

  // The game's output is from the factory it made at its start, which describes the display as
  //   it was then: HDR turned on or off later would not reach it. With the switch, the game gets
  //     the display as it is now
  if (SUCCEEDED (hr) && far_hdr_live.ready)
  {
    DXGI_OUTPUT_DESC1 now = { };

    if (SK_FAR_DisplayDescNow (pDesc->DeviceName, &now))
      *pDesc = now;
  }

  if (SUCCEEDED (hr) && *far_swapchain_made != 0 && pSettings != nullptr)
  {
    const auto kept_cs = static_cast <DXGI_COLOR_SPACE_TYPE> (
      *reinterpret_cast <const int32_t *> (pSettings + far_hdr_kept_cs) );
    const bool kept_on = 0 !=
      *reinterpret_cast <const int32_t *> (pSettings + far_hdr_kept_on);
    const bool hdr_now =
      pDesc->ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;

    // Asked once for each resize
    if (hdr_now != kept_on)
    {
      if (far_hdr_live.ready)
        dll_log->Log ( L"[FAR Window]  %ws's HDR is %ws; the game switches to %ws",
                         pDesc->DeviceName, hdr_now ? L"on" : L"off", hdr_now ? L"HDR" : L"SDR" );

      else
      {
        dll_log->Log ( L"[FAR Window]  %ws's HDR is %ws; the game keeps %ws until it restarts",
                         pDesc->DeviceName, hdr_now ? L"on" : L"off", kept_on ? L"HDR" : L"SDR" );

        pDesc->ColorSpace = kept_cs;
      }
    }
  }

  return hr;
}

void
SK_FAR_KeepGameHDR (const SK_FAR_CodeScan& scan)
{
  uint8_t* pAsk =
    scan.find ( { 0x4C, 0x8B, 0x01,                         // mov  r8,[rcx]
                  0x48, 0x8D, 0x55,   -1,                   // lea  rdx,[rbp+desc]
                  0x41, 0xFF, 0x90, 0xD8, 0x00, 0x00, 0x00, // call [r8+0D8h] (GetDesc1)
                  0x8B, 0x4D,   -1,                         // mov  ecx,[rbp+colour space]
                  0x89, 0x4F,   -1,                         // mov  [rdi+kept colour space],ecx
                  0x83, 0xF9, 0x0C,                         // cmp  ecx,0Ch (HDR10)
                  0x75, 0x09,                               // jne
                  0xC7, 0x47,   -1, 0x01, 0x00, 0x00, 0x00  // mov  dword [rdi+kept HDR],1
                }, 1, true );

  // FAR loaded again (Special K reloads it): the call is the earlier copy's, and becomes this one's
  if (pAsk == nullptr)
    pAsk =
      scan.find ( { 0x4C, 0x8B, 0x01,                         // mov  r8,[rcx]
                    0x48, 0x8D, 0x55,   -1,                   // lea  rdx,[rbp+desc]
                    0x66, 0x90, 0xE8,   -1,   -1,   -1,   -1, // xchg ax,ax | call FAR's thunk
                    0x8B, 0x4D,   -1,                         // mov  ecx,[rbp+colour space]
                    0x89, 0x4F,   -1,                         // mov  [rdi+kept colour space],ecx
                    0x83, 0xF9, 0x0C,                         // cmp  ecx,0Ch (HDR10)
                    0x75, 0x09,                               // jne
                    0xC7, 0x47,   -1, 0x01, 0x00, 0x00, 0x00  // mov  dword [rdi+kept HDR],1
                  }, 1, true );

  uint8_t* pMade =
    scan.find ( { 0x80, 0x3D,   -1,   -1,   -1,   -1, 0x00, // cmp  byte [made],0
                  0x75, 0x37,                               // jne
                  0x45, 0x33, 0xC9,                         // xor  r9d,r9d
                  0x45, 0x33, 0xC0,                         // xor  r8d,r8d
                  0xBA, 0xC8, 0x00, 0x00, 0x00              // mov  edx,0C8h
                }, 1, true );

  if (pAsk == nullptr || pMade == nullptr)
  {
    dll_log->Log ( L"[FAR Window]  The game's HDR question not found (none in the Compat executables); "
                   L"HDR not kept as the game started" );
    return;
  }

  // The disp8 fields are signed bytes
  far_hdr_kept_cs = static_cast <int8_t> (pAsk [19]);
  far_hdr_kept_on = static_cast <int8_t> (pAsk [27]);

  far_swapchain_made =
    pMade + 7 + *reinterpret_cast <const int32_t *> (pMade + 2);

  uint8_t* const pCall  = pAsk + 7;
  uint8_t* const pThunk = SK_FAR_AllocNear (pCall, 4096);

  if (pThunk == nullptr)
    return;

  // mov r8,rdi | jmp qword [rip+0] | dq SK_FAR_GameOutputDesc1
  const void*   target    = reinterpret_cast <const void *> (&SK_FAR_GameOutputDesc1);
  const uint8_t thunk [9] = { 0x49, 0x89, 0xF8, 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 };

  memcpy (pThunk,     thunk,   sizeof (thunk));
  memcpy (pThunk + 9, &target, sizeof (target));

  DWORD dwOldProt = 0;
  VirtualProtect        (pThunk, 4096, PAGE_EXECUTE_READ, &dwOldProt);
  FlushInstructionCache (GetCurrentProcess (), pThunk, 17);

  // xchg ax,ax | call thunk (7 bytes, as the game's call)
  const int64_t rel = pThunk - (pCall + 7);

  if (rel < INT32_MIN || rel > INT32_MAX)
    return;

  const auto rel32    = static_cast <int32_t> (rel);
  uint8_t    call [7] = { 0x66, 0x90, 0xE8 };

  memcpy (&call [3], &rel32, sizeof (rel32));

  SK_FAR_PatchCode (pCall, call, sizeof (call));

  dll_log->Log ( L"[FAR Window]  HDR kept as the game started @ %p (swap chain made @ %p)",
                   pCall, far_swapchain_made );
}

// Window on its display before the swap chain is created.
//
//  The game creates its window at CW_USEDEFAULT (Windows puts it on the primary display),
//    creates the device and the swap chain, and only then centers the window on the display
//      it picked from Graphic.ini. Started on another display than the primary one, the swap
//        chain was created on the primary display and moved a moment later.
//
//  The function that creates the swap chain gets the display manager, the window and the
//    chosen (card, monitor) pair. Before it runs, the window is centered on that monitor
//      (its desktop rectangle from the game's own list), unless it is already there. The
//        game's own placement afterwards then leaves it on the same display.
//
//   mov [rsp+8],rbx | mov [rsp+10h],rbp | mov [rsp+18h],rsi | push rdi,r12,r13,r14,r15 |
//     sub rsp,70h | movsxd rax,[r9] | xor ebx,ebx | mov r10,[rcx+128h] | mov r12,r8 | movss
using SK_FAR_CreateGameSwapChain_pfn = int (__fastcall *)(uint8_t*, void*, HWND, const int*, void*, void*);
static SK_FAR_CreateGameSwapChain_pfn SK_FAR_CreateGameSwapChain_Original = nullptr;

static int
__fastcall
SK_FAR_CreateGameSwapChain_Detour (uint8_t* pDisplayMgr, void* a2, HWND hWnd, const int* pPair, void* a5, void* a6)
{
  if (pDisplayMgr != nullptr && pPair != nullptr && IsWindow (hWnd))
  {
    const int      adapter = pPair [0];
    const int      output  = pPair [1];
    const uint8_t* pCards  = *reinterpret_cast <uint8_t * const *> (pDisplayMgr + 0x128);
    const int      cards   = *reinterpret_cast <const int *>       (pDisplayMgr + 0x130);

    if (pCards != nullptr && adapter >= 0 && adapter < cards)
    {
      const uint8_t* pOutputs = *reinterpret_cast <uint8_t * const *> (pCards + adapter * 0x118 + 0x108);
      const int      outputs  = *reinterpret_cast <const int *>       (pCards + adapter * 0x118 + 0x110);

      if (pOutputs != nullptr && output >= 0 && output < outputs)
      {
        const uint8_t* pOutput = pOutputs + output * 0xB8;
        const RECT     rcOut   = *reinterpret_cast <const RECT *> (pOutput + 0xA4);
        RECT           rcWnd   = { };

        if ( rcOut.right > rcOut.left && rcOut.bottom > rcOut.top &&
             GetWindowRect (hWnd, &rcWnd) &&
             MonitorFromWindow (hWnd, MONITOR_DEFAULTTONEAREST) !=
             MonitorFromRect   (&rcOut, MONITOR_DEFAULTTONEAREST) )
        {
          const int w = rcWnd.right  - rcWnd.left;
          const int h = rcWnd.bottom - rcWnd.top;
          const int x = rcOut.left + std::max (0L, ((rcOut.right  - rcOut.left) - w) / 2);
          const int y = rcOut.top  + std::max (0L, ((rcOut.bottom - rcOut.top)  - h) / 2);

          // The window belongs to this thread at startup; from another one, don't wait on it
          const bool same_thread =
            GetWindowThreadProcessId (hWnd, nullptr) == GetCurrentThreadId ();

          SetWindowPos ( hWnd, nullptr, x, y, 0, 0,
                           SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                             (same_thread ? 0 : SWP_ASYNCWINDOWPOS) );

          dll_log->Log ( L"[FAR Window]  Window placed on %ws (display %d:%d) before the swap chain"
                         L" is created: (%d,%d) -> (%d,%d)%ws",
                           reinterpret_cast <const wchar_t *> (pOutput), adapter, output,
                             rcWnd.left, rcWnd.top, x, y, same_thread ? L"" : L" (async)" );
        }
      }
    }
  }

  return
    SK_FAR_CreateGameSwapChain_Original (pDisplayMgr, a2, hWnd, pPair, a5, a6);
}

void
SK_FAR_PlaceWindowBeforeSwapChain (const SK_FAR_CodeScan& scan)
{
  if (! far_display_layout)
    return;

  uint8_t* pFunc =
    scan.find ( { 0x48, 0x89, 0x5C, 0x24, 0x08,             // mov  [rsp+8],rbx
                  0x48, 0x89, 0x6C, 0x24, 0x10,             // mov  [rsp+10h],rbp
                  0x48, 0x89, 0x74, 0x24, 0x18,             // mov  [rsp+18h],rsi
                  0x57, 0x41, 0x54, 0x41, 0x55,             // push rdi | push r12 | push r13
                  0x41, 0x56, 0x41, 0x57,                   // push r14 | push r15
                  0x48, 0x83, 0xEC, 0x70,                   // sub  rsp,70h
                  0x49, 0x63, 0x01,                         // movsxd rax,[r9]
                  0x33, 0xDB,                               // xor  ebx,ebx
                  0x4C, 0x8B, 0x91, 0x28, 0x01, 0x00, 0x00, // mov  r10,[rcx+128h]
                  0x4D, 0x8B, 0xE0,                         // mov  r12,r8
                  0xF3, 0x0F, 0x10                          // movss
                }, 1, true );

  if (pFunc == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Swap chain setup not found; window not placed before it");
    return;
  }

  if ( MH_OK ==
         SK_CreateFuncHook ( L"NieR:Automata Swap Chain Setup", pFunc,
                               SK_FAR_CreateGameSwapChain_Detour,
         static_cast_p2p <void> (&SK_FAR_CreateGameSwapChain_Original) ) &&
       MH_OK == SK_EnableHook (pFunc) )
  {
    dll_log->Log (L"[FAR Window]  Window placed on its display before the swap chain @ %p", pFunc);
  }
}


// Startup splash window (HW::StartupWindow): never started.
//
//  Early in its init the game starts a thread that looks for a random *.jpg in
//    D:\project\PRJ_028\p2\win32\data\startup (a folder on the developers' machines) and
//      would show it in a centered borderless window until loading is done. On a player's
//        PC the folder is missing and the thread quits; with an image there, the window
//          still fails to be created (its window procedure cuts wParam and lParam to 32 bits)
//            and the game shows an error box. Nothing useful can come of it.
//
//  The start function returns 1 at once without starting the thread (0 would send the
//    game's init down its failure path). Its "started" flag stays 0, so the matching close
//      function does nothing either.
//
//   push rbx | sub rsp,20h | cmp dword ptr [started],0 | mov rbx,rdx | jne |
//     test rcx,rcx | je | test rdx,rdx | je | mov r8,rcx
//
//  becomes  mov eax,1 | ret  (6 bytes, the push and sub)
void
SK_FAR_SkipStartupWindow (const SK_FAR_CodeScan& scan)
{
  uint8_t* pStart =
    scan.find ( { 0x40, 0x53,                               // push rbx
                  0x48, 0x83, 0xEC, 0x20,                   // sub  rsp,20h
                  0x83, 0x3D,   -1,   -1,   -1,   -1, 0x00, // cmp  dword ptr [started],0
                  0x48, 0x8B, 0xDA,                         // mov  rbx,rdx
                  0x75,   -1,                               // jne  done
                  0x48, 0x85, 0xC9,                         // test rcx,rcx
                  0x74,   -1,                               // je   done
                  0x48, 0x85, 0xD2,                         // test rdx,rdx
                  0x74,   -1,                               // je   done
                  0x4C, 0x8B, 0xC1                          // mov  r8,rcx
                }, 1, true );

  if (pStart == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Startup splash window start not found; not skipped");
    return;
  }

  static constexpr uint8_t ret1 [] = { 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3 }; // mov eax,1 | ret

  DWORD dwOldProt = 0;

  if (VirtualProtect (pStart, sizeof (ret1), PAGE_EXECUTE_READWRITE, &dwOldProt))
  {
    memcpy (pStart, ret1, sizeof (ret1));

    FlushInstructionCache (GetCurrentProcess (), pStart, sizeof (ret1));
    VirtualProtect        (pStart, sizeof (ret1), dwOldProt, &dwOldProt);

    dll_log->Log (L"[FAR Window]  Startup splash window skipped @ %p", pStart);
  }
}

// Default keyboard layout from Windows.
//
//  Settings > Language > Keyboard Layout (0 QWERTY, 1 AZERTY, 2 QWERTZ) remaps the game's
//    letter keys. The game never looks at the Windows layout: when it builds fresh settings
//      (no GameData.dat yet) it always writes 0. FAR changes that 0 to the layout that fits the
//        active Windows keyboard layout. Settings loaded from GameData.dat are kept.
//
//  The layout is told by where Windows puts W, Q and Y (scan codes), as SK_Input_InitKeyboard does:
//    QWERTY W 11 Q 10 Y 15, QWERTZ W 11 Q 10 Y 2C, AZERTY W 2C Q 1E.
//
//   mov [rdi+1F0h],eax (voice) | call | lea rcx,[rdi+250h] | mov [rdi+1F4h],eax (text) |
//     xor edx,edx | mov dword ptr [rdi+1F8h],0 (keyboard layout)
void
SK_FAR_DefaultKeyboardLayout (const SK_FAR_CodeScan& scan)
{
  uint8_t* pDefault =
    scan.find ( { 0x89, 0x87, 0xF0, 0x01, 0x00, 0x00,       // mov [rdi+1F0h],eax  (voice)
                  0xE8,   -1,   -1,   -1,   -1,             // call
                  0x48, 0x8D, 0x8F, 0x50, 0x02, 0x00, 0x00, // lea rcx,[rdi+250h]
                  0x89, 0x87, 0xF4, 0x01, 0x00, 0x00,       // mov [rdi+1F4h],eax  (text)
                  0x33, 0xD2,                               // xor edx,edx
                  0xC7, 0x87, 0xF8, 0x01, 0x00, 0x00,       // mov dword ptr [rdi+1F8h],
                  0x00, 0x00, 0x00, 0x00                    //   0  (keyboard layout)
                }, 1, true );

  if (pDefault == nullptr)
  {
    dll_log->Log (L"[FAR Input ]  Default keyboard layout not found; QWERTY stays the default");
    return;
  }

  // SK_Input_GetKeyboardLayout () is still null here: SK_InitCore runs plug-ins before SK_Input_Init
  const HKL hkl = GetKeyboardLayout (0);

  const UINT w = MapVirtualKeyExW ('W', MAPVK_VK_TO_VSC, hkl);
  const UINT q = MapVirtualKeyExW ('Q', MAPVK_VK_TO_VSC, hkl);
  const UINT y = MapVirtualKeyExW ('Y', MAPVK_VK_TO_VSC, hkl);

  int layout = 0; // QWERTY, and anything else

  if      (w == 0x2C && q == 0x1E)              layout = 1; // AZERTY
  else if (w == 0x11 && q == 0x10 && y == 0x2C) layout = 2; // QWERTZ

  static const wchar_t* names [] = { L"QWERTY", L"AZERTY", L"QWERTZ" };

  bool written = true;

  if (layout != 0)
  {
    uint8_t* pImm = pDefault + 32;

    DWORD dwOldProt = 0;

    written =
      VirtualProtect (pImm, sizeof (int), PAGE_EXECUTE_READWRITE, &dwOldProt);

    if (written)
    {
      memcpy (pImm, &layout, sizeof (int));

      FlushInstructionCache (GetCurrentProcess (), pImm, sizeof (int));
      VirtualProtect        (pImm, sizeof (int), dwOldProt, &dwOldProt);
    }
  }

  dll_log->Log ( L"[FAR Input ]  Keyboard layout %p (W=%x, Q=%x, Y=%x): new settings default to %ws%ws @ %p",
                   hkl, w, q, y, written ? names [layout] : L"QWERTY",
                                 written ? L""            : L" (could not patch)", pDefault + 26 );
}


// Before this copy of FAR unloads (a live reload): ends a debug pause and puts the game's
//   time scale back, which the next copy would otherwise find at 0 (game time stopped)
void
SK_FAR_ReleaseTimeScale (void)
{
  extern bool SK_FAR_DebugTools_EndPause (void);

  const bool paused = SK_FAR_DebugTools_EndPause ();

  if (game_state.pTimeScale != nullptr && (paused || game_state.time_scaled))
  {
    *game_state.pTimeScale = 1.0f;

    game_state.time_scaled = false;
  }
}


void far_game_state_s::initFor2021 (void)
{
  b2017          = false;
  b2021      = true;
  __FAR_FastLoads = true;

  uiBaseAddr =
    reinterpret_cast <uintptr_t> (
      SK_Debug_GetImageBaseAddr ()
    );
}

void far_game_state_s::findAddresses2021 (void)
{
  LARGE_INTEGER start;
  QueryPerformanceCounter (&start);

  const SK_FAR_CodeScan scan;

  // The only match of a pattern (-1 bytes are wildcards) in the game's code,
  //   nullptr if there is none or more than one.
  auto findUnique = [&] (const std::vector <int>& pattern) -> uint8_t*
  {
    return scan.find (pattern, 1, true);
  };

  // Data referenced by an instruction: RIP-relative displacement at disp_offset,
  //   relative to the end of the instruction at end_offset.
  //
  //  Returns nullptr unless exactly one match exists in the game's code.
  auto resolveRef = [&] ( const std::vector <int>& pattern,
                          size_t disp_offset, size_t end_offset ) -> uint8_t*
  {
    uint8_t* match =
      findUnique (pattern);

    if (match == nullptr)
      return nullptr;

    int32_t disp = 0;
    memcpy (&disp, match + disp_offset, sizeof (disp));

    return match + end_offset + disp;
  };

  {
    constexpr int X = -1; // Wildcard

    // Object that scales game time, the factor for the main clock is at +68h
    //   mov eax,[flags] | lea rcx,[object] | xor edx,edx | and eax,50000000h | cmp eax,50000000h
    uint8_t* pTimer =
      resolveRef ({ 0x8B, 0x05, X, X, X, X, 0x48, 0x8D, 0x0D, X, X, X, X, 0x33, 0xD2,
                    0x25, 0x00, 0x00, 0x00, 0x50, 0x3D, 0x00, 0x00, 0x00, 0x50 }, 9, 13);

    // The Microsoft Store build orders it differently (verified live, timer at exe+10ADD90):
    //   mov eax,[flags] | lea rcx,[object] | and eax,50000000h | mov edx,edi | cmp eax,50000000h
    if (pTimer == nullptr)
      pTimer =
        resolveRef ({ 0x8B, 0x05, X, X, X, X, 0x48, 0x8D, 0x0D, X, X, X, X,
                      0x25, 0x00, 0x00, 0x00, 0x50, 0x8B, X, 0x3D, 0x00, 0x00, 0x00, 0x50 }, 9, 13);

    // mov [loading],ebx | mov [...],ebx | mov [rbp-30h],rdi | test rcx,rcx | je  ; Load End
    uint8_t* pLoad =
      resolveRef ({ 0x89, 0x1D, X, X, X, X, 0x89, 0x1D, X, X, X, X, 0x48, 0x89, 0x7D, 0xD0,
                    0x48, 0x85, 0xC9, 0x74 }, 2, 6);

    // Cleared when the game starts loading, set again once it runs:
    //   mov [not loading],edi | lea rbp,[...] | mov [...],edi | mov esi,2  ; Load Start
    uint8_t* pNotLoad =
      resolveRef ({ 0x89, 0x3D, X, X, X, X, 0x48, 0x8D, 0x2D, X, X, X, X, 0x89, 0x3D, X, X, X, X,
                    0xBE, 0x02, 0x00, 0x00, 0x00 }, 2, 6);

    // call | mov [shortcuts],eax | mov ecx,[...]
    uint8_t* pShort =
      resolveRef ({ 0xE8, X, X, X, X, 0x89, 0x05, X, X, X, X, 0x8B, 0x0D, X, X, X, X }, 7, 11);

    // mov [cursor visible],ebx | mov eax,[...] | movss xmm8+,...
    uint8_t* pCursor =
      resolveRef ({ 0x89, 0x1D, X, X, X, X, 0x8B, 0x05, X, X, X, X, 0xF3, 0x44, 0x0F, 0x10 }, 2, 6);

    // cmp [world active],0 | movsxd rbx,ecx | jne | mov [rsp+34h],edx | lea rcx,[rsp+20h] | mov rdx,r8
    uint8_t* pWorld =
      resolveRef ({ 0x83, 0x3D, X, X, X, X, 0x00, 0x48, 0x63, 0xD9, 0x75, 0x64, 0x89, 0x54,
                    0x24, 0x34, 0x48, 0x8D, 0x4C, 0x24, 0x20, 0x49, 0x8B, 0xD0 }, 2, 7);

    // lea r8,[camera] | lea rdx,[look] | lea rcx,[rsp+40h] | call | xorps xmm3,xmm3
    uint8_t* pCam =
      resolveRef ({ 0x4C, 0x8D, 0x05, X, X, X, X, 0x48, 0x8D, 0x15, X, X, X, X, 0x48, 0x8D,
                    0x4C, 0x24, 0x40, 0xE8, X, X, X, X, 0x0F, 0x57, 0xDB }, 3, 7);

    // Menu object, its state is at +1E4h (verified by watching it while pausing)
    //   lea rcx,[object] | call | mov edx,[rbx+4] | cmp edx,500h
    uint8_t* pMenuObj =
      resolveRef ({ 0x48, 0x8D, 0x0D, X, X, X, X, 0xE8, X, X, X, X, 0x8B, 0x53, 0x04,
                    0x81, 0xFA, 0x00, 0x05, 0x00, 0x00 }, 3, 7);

    // The same object's per-frame step (+B0h, frame time * 60) is kept between 1.0 and 2.0,
    //   so above 60 FPS anything that uses it (cloth physics, icons above NPCs) runs too fast.
    //   This is the jae that skips over the 1.0 minimum.
    //
    //  divss xmm1,xmm0 | mulss xmm1,[rbx+B8h] | comiss xmm1,[1.0] | movss [rbx+B0h],xmm1
    //  jae +0F | mov [rbx+B0h],3F800000h
    uint8_t* pStepMin =
      findUnique ({ 0xF3, 0x0F, 0x5E, 0xC8, 0xF3, 0x0F, 0x59, 0x8B, 0xB8, 0x00, 0x00, 0x00,
                    0x0F, 0x2F, 0x0D, X, X, X, X, 0xF3, 0x0F, 0x11, 0x8B, 0xB0, 0x00, 0x00, 0x00,
                    0x73, 0x0F, 0xC7, 0x83, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3F });

    pFrameStepMin  = pStepMin != nullptr ? pStepMin + 27 : nullptr;

    // The sun shadow constants divide the blur radius by the atlas size the game keeps (2048):
    //   mov eax,eax | xorps xmm0,xmm0 | cvtsi2ss xmm0,rax | divss xmm11,xmm0
    pShadowBlurDiv =
      findUnique ({ 0x8B, 0xC0, 0x0F, 0x57, 0xC0, 0xF3, 0x48, 0x0F, 0x2A, 0xC0,
                    0xF3, 0x44, 0x0F, 0x5E, 0xD8 });

    // Each sun shadow cascade's size is the distance between two corners of its slice of the
    //   view, the 1st (far) and the 7th (near), copied from the corners at +6A0h + 0A0h * n:
    //   lea rbx,[r14+r14*4] | shl rbx,5 | lea rdx,[rsi+700h] | add rdx,rbx
    uint8_t* pFitDiag =
      findUnique ({ 0x4B, 0x8D, 0x1C, 0xB6, 0x48, 0xC1, 0xE3, 0x05, 0x48, 0x8D, 0x96,
                    0x00, 0x07, 0x00, 0x00, 0x48, 0x03, 0xD3 });

    pShadowFitDiag = pFitDiag != nullptr ? pFitDiag + 11 : nullptr;

    // Then the size, which scales the cascade's square (xmm6):
    //   call (length of the diagonal) | movaps xmm6,xmm0 | movss [rsp+20h],xmm13
    pShadowSizeCall =
      findUnique ({ 0xE8, X, X, X, X, 0x0F, 0x28, 0xF0, 0xF3, 0x44, 0x0F, 0x11, 0x6C, 0x24, 0x20 });

    // How far each sun shadow cascade reaches, from the distances at +14h and +18h:
    //   movss xmm1,[rcx+18h] | movaps xmm0,xmm1 | subss xmm0,xmm2 | mulss xmm0,xmm13 (0.5)
    //   addss xmm0,xmm2 | movss [3rd's far],xmm0 | movss [4th's far],xmm1
    pShadowFarSplit =
      findUnique ({ 0xF3, 0x0F, 0x10, 0x49, 0x18, 0x0F, 0x28, 0xC1, 0xF3, 0x0F, 0x5C, 0xC2,
                    0xF3, 0x41, 0x0F, 0x59, 0xC5, 0xF3, 0x0F, 0x58, 0xC2,
                    0xF3, 0x0F, 0x11, 0x05, X, X, X, X, 0xF3, 0x0F, 0x11, 0x0D, X, X, X, X });

    // The four distances, copied for the frame after every path that sets them (FAR's above
    //   among them): movups xmm1,[1st's far] | movups [rsi+174h],xmm1
    pShadowFarCopy =
      findUnique ({ 0x0F, 0x10, 0x0D, X, X, X, X, 0x0F, 0x11, 0x8E, 0x74, 0x01, 0x00, 0x00 });

    if (pShadowFarCopy != nullptr)
    {
      int32_t disp = 0;
      memcpy (&disp, pShadowFarCopy + 3, sizeof (disp));

      pShadowFars = reinterpret_cast <float *> (pShadowFarCopy + 7 + disp);
    }

    // Sun shadow casters whose object has +80h set (from its material) are skipped:
    //   test eax,eax | je | cmp dword [rsi+80h],0 | jne skip | mov rax,[rbp+8] | test rax,rax
    //   je | cmp dword [rax+0E4h],1
    uint8_t* pNoCast =
      findUnique ({ 0x85, 0xC0, 0x74, X, 0x83, 0xBE, 0x80, 0x00, 0x00, 0x00, 0x00, 0x75, X,
                    0x48, 0x8B, 0x45, 0x08, 0x48, 0x85, 0xC0, 0x74, X,
                    0x83, 0xB8, 0xE4, 0x00, 0x00, 0x00, 0x01 });

    pShadowNoCast = pNoCast != nullptr ? pNoCast + 4 : nullptr;

    // A sun shadow caster is drawn into a cascade only if culling put it there (bits 1-4 of
    //   [obj+60h] for the 1st-4th cascade, cl = cascade + 1):
    //   test byte [rax+310h],1 | je | mov eax,1 | shl eax,cl | and eax,[r14+60h] | je skip
    uint8_t* pCascadeCasters =
      findUnique ({ 0xF6, 0x80, 0x10, 0x03, 0x00, 0x00, 0x01, 0x0F, 0x84, X, X, X, X,
                    0xB8, 0x01, 0x00, 0x00, 0x00, 0xD3, 0xE0, 0x41, 0x23, 0x46, 0x60, 0x0F, 0x84 });

    pShadowCascadeCasters = pCascadeCasters != nullptr ? pCascadeCasters + 13 : nullptr;

    // An object's size on screen, which picks its LOD: divss xmm1,xmm0 (radius / distance)
    //   maxss xmm1,xmm8 | minss xmm1,xmm7 (1.0) | comiss xmm1,xmm7 | jb
    pLODDistance =
      findUnique ({ 0xF3, 0x0F, 0x5E, 0xC8, 0xF3, 0x41, 0x0F, 0x5F, 0xC8, 0xF3, 0x0F, 0x5D, 0xCF,
                    0x0F, 0x2F, 0xCF, 0x72 });

    pMenu          = pMenuObj != nullptr ? reinterpret_cast <DWORD *> (pMenuObj + 0x1E4) : nullptr;
    pTimeScale     = pTimer != nullptr ? reinterpret_cast <float *> (pTimer + 0x68) : nullptr;
    pFrameStep     = pTimer != nullptr ? reinterpret_cast <float *> (pTimer + 0xB0) : nullptr;
    pLoading       = reinterpret_cast <DWORD *> (pLoad);
    pNotLoading    = reinterpret_cast <DWORD *> (pNotLoad);
    pShortcuts     = reinterpret_cast <DWORD *> (pShort);
    pCursorVisible = reinterpret_cast <DWORD *> (pCursor);
    pWorldActive   = reinterpret_cast <DWORD *> (pWorld);

    far_cam.pCamera = reinterpret_cast <vec3_t *> (pCam);
    far_cam.pLook   = pCam != nullptr ? reinterpret_cast <vec3_t *> (pCam + 0x10) : nullptr;
    far_cam.pRoll   = pCam != nullptr ? reinterpret_cast <float  *> (pCam + 0x48) : nullptr;
  }

  auto rva = [&](const void* ptr) -> uintptr_t
  {
    return ptr != nullptr ? reinterpret_cast <uintptr_t> (ptr) - uiBaseAddr : 0;
  };

  dll_log->Log ( L"[ FARState ]  Addresses searched for in %.1f ms (first frame)",
                   SK_FAR_MillisecondsSince (start) );
  dll_log->Log ( L"[ FARState ]  Per-Frame Step Minimum: %08zX, Shadow Blur Divisor: %08zX, Shadow Cascade Size: %08zX (call %08zX), Shadow Distance: %08zX, Shadow Distances Copied: %08zX, Shadow Casters: %08zX, Shadow Cascade Casters: %08zX, LOD Distance: %08zX",
                   rva (pFrameStepMin), rva (pShadowBlurDiv), rva (pShadowFitDiag), rva (pShadowSizeCall), rva (pShadowFarSplit),
                   rva (pShadowFarCopy), rva (pShadowNoCast), rva (pShadowCascadeCasters), rva (pLODDistance) );
  dll_log->Log ( L"[ FARState ]  Time Scale: %08zX, Menu: %08zX, Loading: %08zX, Not Loading: %08zX, Shortcuts: %08zX, Cursor: %08zX, World: %08zX, Camera: %08zX",
                     rva (pTimeScale),     rva (pMenu),    rva (pLoading), rva (pNotLoading), rva (pShortcuts),
                     rva (pCursorVisible), rva (pWorldActive), rva (far_cam.pCamera) );

  SK_FAR_ScanCache_Save (L"first frame");
}

// Startup & Saves: the control panel (in the control panel's order; true when a setting changed)
bool
SK_FAR_Startup_DrawSettings (void)
{
  const bool advanced = SK_FAR_ShowAdvancedSettings ();
  bool       changed  = false;

  UNREFERENCED_PARAMETER (advanced);

  if ((far_logo_call != nullptr || far_idle_jbe != nullptr || SK_FAR_LoadAndPlay != nullptr ||
       far_save_owner_je != nullptr || far_title_scene_site != nullptr
#if 0 // Count Play Time Past 99 Hours: turned off
       || (! far_play_time_jbe.empty ())
#endif
      ) &&
      ImGui::CollapsingHeader ("Startup & Saves"))
  {
    ImGui::TreePush ("");

    if (far_logo_call != nullptr && ImGui::Checkbox ("Skip Startup Logos", &__FAR_SkipLogos))
    {
      changed = true;

      far_skip_logos->store    (__FAR_SkipLogos);
      SK_FAR_ApplyTitlePatches ();
    }

    if (far_logo_call != nullptr && ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("The game starts at the title screen without playing the logo movies.\n"
                         "Takes effect the next time the game starts.");

    if (far_idle_jbe != nullptr && ImGui::Checkbox ("No Intro Movie When Idle", &__FAR_NoIdleMovie))
    {
      changed = true;

      far_no_idle_movie->store (__FAR_NoIdleMovie);
      SK_FAR_ApplyTitlePatches ();
    }

    if (far_idle_jbe != nullptr && ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("The title screen plays the intro movie after 30 seconds without input. "
                         "This keeps it at the title screen instead.");

    // Only the scenes the player has unlocked; with only the first one, there is nothing to pick
    int unlocked [3] = { },
        count        = 0;

    for (int scene = 1; scene <= 3; ++scene)
    {
      if (SK_FAR_TitleSceneUnlocked (scene))
        unlocked [count++] = scene;
    }

    if (far_title_scene_site != nullptr && count > 1)
    {
      static const char* const names [] = { "", "Ruined City", "Flower Field", "Starry Night" };
      static const char* const when  [] = { "", "before Ending B", "after Ending B", "after Ending E" };

      const int         current = SK_FAR_TitleSceneInEffect ();
      const std::string game    = std::format ("The Game's Choice ({})", names [SK_FAR_GameTitleScene ()]);
      const std::string preview = current == 0 ? game : std::format ("{} ({})", names [current], when [current]);

      int pick = -1;

      if (ImGui::BeginCombo ("Title Screen Background", preview.c_str ()))
      {
        if (ImGui::Selectable (game.c_str (), current == 0))
          pick = 0;

        for (int i = 0; i < count; ++i)
        {
          const int scene = unlocked [i];

          if (ImGui::Selectable (std::format ("{} ({})", names [scene], when [scene]).c_str (), current == scene))
            pick = scene;
        }

        ImGui::EndCombo ();
      }

      if (pick != -1 && pick != __FAR_TitleBackground)
      {
        changed = true;

        __FAR_TitleBackground = pick;

        far_title_background->store (__FAR_TitleBackground);
        SK_FAR_ApplyTitlePatches    ();
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_BeginTooltip ();
        ImGui::TextUnformatted ("The game picks the title screen's scene from the endings in your system data "
                                "(GameData.dat):");
        ImGui::BulletText      ("the ruined city at first,");
        ImGui::BulletText      ("the flower field at night after Ending B,");
        ImGui::BulletText      ("the starry night, a sword in water, after Ending E.");
        ImGui::TextUnformatted ("This shows the one picked here instead, out of the ones you have unlocked.  "
                                "Your saves stay as they are.");
        ImGui::Separator       ();
        ImGui::TextUnformatted ("At \"Press Any Button\" the title screen changes at once; elsewhere, the next "
                                "time it comes up.");
        SK_FAR_EndTooltip ();
      }
    }

    if (SK_FAR_LoadAndPlay != nullptr && ImGui::Checkbox ("Load the Last Save at Startup", &__FAR_AutoLoad))
    {
      changed = true;

      far_auto_load->store (__FAR_AutoLoad);
    }

    if (SK_FAR_LoadAndPlay != nullptr && ImGui::IsItemHovered ())
    {
      SK_FAR_BeginTooltip ();
      ImGui::TextUnformatted ("At startup the game loads the save slot written last instead of showing the "
                              "main menu, as if it had been picked in Load.");
      ImGui::BulletText      ("Hold Shift while the game starts to go to the main menu instead.");
      ImGui::BulletText      ("Takes effect the next time the game starts.");
      SK_FAR_EndTooltip ();
    }

    if (SK_FAR_LoadAndPlay != nullptr && far_auto_load_slot >= 0)
    {
      ImGui::SameLine     ();
      ImGui::TextDisabled ("(loaded slot %d this time)", far_auto_load_slot + 1);
    }

    if (far_save_owner_je != nullptr)
    {
      if (ImGui::Checkbox ("Load Other Users' Saves", &__FAR_ForeignSaves))
      {
        changed = true;

        far_foreign_saves->store   (__FAR_ForeignSaves);
        SK_FAR_ApplySaveOwnerPatch ();
      }

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("The game hides save games written by another user, such as saves copied from "
                           "a friend, from another account, or between the Steam and Microsoft Store "
                           "versions.  This shows and loads them anyway.\n\n"
                           "Saving again makes them yours: the game writes your user ID into them.\n"
                           "Takes effect the next time the game reads its saves (e.g. the Load menu).");
    }

    // The game's memory pools (memory_pools.cpp)
    if (SK_FAR_MemoryPools_Found ())
    {
      if (ImGui::Checkbox ("Reserve Less Memory", &__FAR_ReserveLessMemory))
      {
        changed = true;

        far_reserve_less_memory->store (__FAR_ReserveLessMemory);
      }

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("The game reserves 4.4 GB for itself as it starts and never uses about half of "
                           "it.  This gives Windows back what the game has not used yet and asks for it "
                           "again when the game needs it: about 3.5 GB less at the title screen and 2 GB "
                           "less in play.\n\n"
                           "Useful when several games or other large programs run at the same time and "
                           "Windows runs out of memory.  It makes the game no faster, and Task Manager's "
                           "Memory column hardly changes (it shows RAM; see \"Commit size\").\n\n"
                           "The game still needs all of it for a moment as it starts.  If Windows has no "
                           "memory left later, when the game needs more, the game can stop working in the "
                           "middle of play.");

      size_t given = 0, all = 0;

      if (SK_FAR_MemoryPools_Given (given, all))
      {
        ImGui::SameLine     ();
        ImGui::TextDisabled ("(%zu of %zu MB given back)", given, all);
      }
    }

#if 0 // Count Play Time Past 99 Hours: turned off
    if (! far_play_time_jbe.empty ())
    {
      if (ImGui::Checkbox ("Count Play Time Past 99 Hours", &__FAR_PlayTimePast99))
      {
        changed = true;

        far_play_time_past_99->store (__FAR_PlayTimePast99);
        SK_FAR_ApplyPlayTimePatch    ();
      }

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("The game stops counting play time at 99:59:59.  This lets it count on, and the "
                           "menus and save slots show 100 hours and more; saves have room for it.\n\n"
                           "The time a save already spent at 99:59:59 was not counted and stays lost.\n\n"
                           "Without FAR, the game crashes when its Load or Save screen shows a save of over "
                           "99 hours (FAR fixes that whether this is on or not): keep such saves to games "
                           "with FAR.  With this off, a loaded save goes back to 99:59:59 at its next hour.");
    }
#endif

    ImGui::TreePop ();
  }

  return changed;
}
