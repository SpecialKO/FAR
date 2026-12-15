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
// NieR:Automata - fixes to the 2017 code (part of the FAR plug-in)
//
//   The fixes FAR makes to the 2021+ code (game_fixes.cpp), found in the original 2017 Steam
//     release: the March 2017 release and the April 2017 update with the DLC. The 2017 code was
//       built by an older compiler, and some of its structures grew in 2021, so the patterns are
//         its own; what each fix does is the same, and the code they share stays in
//           game_fixes.cpp.
//
//   Here: the display name's space, the startup window skipped, the title screen's logos and
//     idle movie, auto-load, the leaderboard's range, the frame time's getter (fps_fixes.cpp),
//       the LOD distance, extra shadow casters, the shadow cascade fit (found at the first frame,
//         installed by culling.cpp and shadows.cpp) and the input.cpp sites whose stubs work on
//           the 2017 code (SK_FAR_2017_InputPattern, below, lists them and what is not ported),
//             and a wrapper for a hook whose callers in the 2017 code keep registers across the
//               call (SK_FAR_2017_KeepRegisters).
//
//   Only the game's own code is searched (scan.cpp). In the 2017 exe it is the first section,
//     followed by the game's read-only data and data; the sections after those belong to the
//       exe's copy protection, which FAR leaves alone.
//
//   Not here, because the 2017 code does not have them:
//
//    - Windowed mode over Remote Desktop: the 2017 code never asks whether it runs in a
//        remote session, so the display mode is never changed for one.
//    - The default keyboard layout: the 2017 code keeps the setting (Settings > Language >
//        Keyboard Layout) but never reads it; its AZERTY and QWERTZ tables are in the exe's
//          data, but no code uses them, so letter keys are never remapped.
//
//   Not here yet: the display kept in sync between Graphic.ini and SystemData.dat, the options
//     menu following the window's monitor, and the window placed before the swap chain. The
//       2017 display manager is laid out differently (its monitors are 68h bytes, without the
//         desktop rectangle the 2021+ code uses), and its options menu was not mapped.  Most of
//           the frame-counted animations (fps_fixes.cpp: only the eases and the button press
//             buffers are found), the shadow
//             distance, manual culling, the movies' memory and HDR are 2021+ only too.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#undef  __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR 2017  "

// The exe's time stamps: the March 2017 release and the April 2017 update (DLC). A third 2017
//   build, a debug build Steam shipped briefly before the DLC, has its code laid out differently
//     and is not one of them
static constexpr DWORD FAR_2017_STAMP_MARCH = 0x58C26B5B;
static constexpr DWORD FAR_2017_STAMP_APRIL = 0x58FF1395;

bool
SK_FAR_2017_IsBuild (DWORD dwTimeDateStamp)
{
  return dwTimeDateStamp == FAR_2017_STAMP_MARCH ||
         dwTimeDateStamp == FAR_2017_STAMP_APRIL;
}


// A space between the card and the monitor in the options menu's display name, as in the
//   2021+ code (SK_FAR_SpaceDisplayName): "card (monitor)" instead of "card(monitor)".
//
//  The 2017 code builds the name the same way, in a zeroed buffer of 180h bytes, with the
//    length kept in rsi:
//
//   mov eax,28h | inc rsi | mov [rsp+rbx+50h],ax | test r15,r15      ("(" after the card name)
//     becomes
//   mov eax,00280020h | add rsi,2 | mov [rsp+rbx+50h],eax              (" (")
static void
SK_FAR_2017_SpaceDisplayName (const SK_FAR_CodeScan& scan)
{
  uint8_t* pCode =
    scan.find ( { 0xB8, 0x28, 0x00, 0x00, 0x00,             // mov  eax,28h
                  0x48, 0xFF, 0xC6,                         // inc  rsi
                  0x66, 0x89, 0x44, 0x1C, 0x50,             // mov  [rsp+rbx+50h],ax
                  0x4D, 0x85, 0xFF                          // test r15,r15 (the monitor)
                }, 1, true );

  if (pCode == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Display name in the options menu not found (2017); left as is");
    return;
  }

  static constexpr uint8_t fix [] = {
    0xB8, 0x20, 0x00, 0x28, 0x00,                           // mov  eax,00280020h
    0x48, 0x83, 0xC6, 0x02,                                 // add  rsi,2
    0x89, 0x44, 0x1C, 0x50                                  // mov  [rsp+rbx+50h],eax
  };

  static_assert (sizeof (fix) == 13, "Must replace exactly the mov, inc and mov");

  SK_FAR_PatchCode (pCode, fix, sizeof (fix));

  dll_log->Log (L"[FAR Window]  Space before the monitor in the options menu's display name @ %p (2017)", pCode);
}


// Startup splash window (HW::StartupWindow): never started.
//
//  As in the 2021+ code (SK_FAR_SkipStartupWindow), the game starts a thread early in its init
//    that looks for a random *.jpg in a folder of the developers' machines, to show it in a
//      window until loading is done. The 2017 function takes no arguments; it copies the folder
//        and "*.jpg" into its own buffers, starts the thread, sets its "started" flag and returns
//          1 (0 when the thread could not start, which sends the game's init down its failure
//            path):
//
//   sub rsp,28h | cmp dword ptr [started],0 | jne done | lea r8,[folder] | lea rcx,[path] |
//     mov edx,104h | call copy
//
//  becomes  mov eax,1 | ret  (6 bytes, over the sub and the cmp). The flag stays 0, so the
//    matching close function does nothing either.
static void
SK_FAR_2017_SkipStartupWindow (const SK_FAR_CodeScan& scan)
{
  uint8_t* pStart =
    scan.find ( { 0x48, 0x83, 0xEC, 0x28,                   // sub  rsp,28h
                  0x83, 0x3D,   -1,   -1,   -1,   -1, 0x00, // cmp  dword ptr [started],0
                  0x75,   -1,                               // jne  done
                  0x4C, 0x8D, 0x05,   -1,   -1,   -1,   -1, // lea  r8,[folder]
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea  rcx,[path]
                  0xBA, 0x04, 0x01, 0x00, 0x00,             // mov  edx,104h (MAX_PATH)
                  0xE8                                      // call copy
                }, 1, true );

  if (pStart == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Startup splash window start not found (2017); not skipped");
    return;
  }

  static constexpr uint8_t ret1 [] = { 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3 }; // mov eax,1 | ret

  SK_FAR_PatchCode (pStart, ret1, sizeof (ret1));

  dll_log->Log (L"[FAR Window]  Startup splash window skipped @ %p (2017)", pStart);
}


// Startup logos and the title screen's idle movie.
//
//  The same two patches as in the 2021+ code (SK_FAR_FindTitlePatches), at the 2017 sites:
//
//  Logos: the call to the logo sequence's update in the title screen's setup is replaced by
//    mov eax,1 (the sequence is done):
//
//   mov rcx,rbx | call updateLogoSequence | test eax,eax | je | inc dword ptr [rbx] |
//     mov dword ptr [rbx+4],1
//
//  Idle movie: the idle timer is at +8CCh of the title screen in the March release and +8DCh
//    in the April update (+954h in the 2021+ code); the jbe that skips mode 12 (the intro
//      movie) becomes a jmp:
//
//   addss xmm0,[rbx+8DCh] | comiss xmm0,[1800.0] | movss [rbx+8DCh],xmm0 | jbe skip |
//     mov eax,[rbx] | mov dword ptr [rbx+0Ch],6
static void
SK_FAR_2017_FindTitlePatches (const SK_FAR_CodeScan& scan)
{
  uint8_t* pLogo =
    scan.find ( { 0x48, 0x8B, 0xCB,                         // mov  rcx,rbx
                  0xE8,   -1,   -1,   -1,   -1,             // call updateLogoSequence
                  0x85, 0xC0,                               // test eax,eax
                  0x74, 0x09,                               // je
                  0xFF, 0x03,                               // inc  dword ptr [rbx]
                  0xC7, 0x43, 0x04, 0x01, 0x00, 0x00, 0x00  // mov  dword ptr [rbx+4],1
                }, 1, true );

  uint8_t* pIdle =
    scan.find ( { 0xF3, 0x0F, 0x58, 0x83,   -1, 0x08, 0x00, 0x00, // addss xmm0,[rbx+8xxh]
                  0x0F, 0x2F, 0x05,   -1,   -1,   -1,   -1,       // comiss xmm0,[1800.0]
                  0xF3, 0x0F, 0x11, 0x83,   -1, 0x08, 0x00, 0x00, // movss [rbx+8xxh],xmm0
                  0x76,   -1,                                     // jbe   skip
                  0x8B, 0x03,                                     // mov   eax,[rbx]
                  0xC7, 0x43, 0x0C, 0x06, 0x00, 0x00, 0x00        // mov   dword ptr [rbx+0Ch],6
                }, 1, true );

  uint8_t* pLogoCall = pLogo != nullptr ? pLogo +  3 : nullptr;
  uint8_t* pIdleJbe  = pIdle != nullptr ? pIdle + 23 : nullptr;

  SK_FAR_SetTitlePatchSites (pLogoCall, pIdleJbe);

  if (pLogoCall != nullptr)
    dll_log->Log (L"[FAR Title ]  Startup logo sequence call @ %p (2017)", pLogoCall);
  else
    dll_log->Log (L"[FAR Title ]  Startup logo sequence call not found (2017); logos stay");

  if (pIdleJbe != nullptr)
    dll_log->Log (L"[FAR Title ]  Title idle movie timer @ %p (2017)", pIdleJbe);
  else
    dll_log->Log (L"[FAR Title ]  Title idle movie timer not found (2017); the intro still plays when idle");
}


// Loading the last save at startup.
//
//  The title screen's update has the same steps as in the 2021+ code ([this+4]: 4 waits for the
//    title screen to load, 5, then 6 waits for a button), so the title screen detour and the save
//      it picks are the 2021+ code's (SK_FAR_InstallAutoLoad). Only the two functions are found
//        here.
//
//  The 2017 "load and play" (ecx = slot 0-3) does what the 2021+ one does, with the two calls
//    in it inlined: the busy check and the slot, the two load-and-play flags, the readiness
//      checks the 2021+ code makes in a call, and mode 4, which tells whether the load started:
//
//   mov eax,[busy] | test eax,eax | je | shr eax,1Fh | test eax,eax | jne | cmp ecx,4 | jae |
//     cmp qword ptr [saves],0 | mov [flag],1 | mov [flag],1 | je | ... | mov [mode],4 (+5Bh)
static void
SK_FAR_2017_FindAutoLoad (const SK_FAR_CodeScan& scan)
{
  uint8_t* pTitle =
    scan.find ( { 0x48, 0x89, 0x5C, 0x24, 0x18,             // mov    [rsp+18h],rbx
                  0x57,                                     // push   rdi
                  0x48, 0x83, 0xEC, 0x30,                   // sub    rsp,30h
                  0x48, 0x8B, 0x79, 0x20,                   // mov    rdi,[rcx+20h]
                  0x48, 0x8B, 0xD9,                         // mov    rbx,rcx
                  0x48, 0x85, 0xFF,                         // test   rdi,rdi
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0x48, 0x63, 0x41, 0x04,                   // movsxd rax,[rcx+4]
                  0x48, 0x89, 0x74, 0x24, 0x48,             // mov    [rsp+48h],rsi
                  0x33, 0xF6,                               // xor    esi,esi
                  0x83, 0xF8, 0x08                          // cmp    eax,8
                }, 1, true );

  uint8_t* pLoad =
    scan.find ( { 0x8B, 0x05,   -1,   -1,   -1,   -1,       // mov    eax,[busy]
                  0x85, 0xC0,                               // test   eax,eax
                  0x74, 0x07,                               // je
                  0xC1, 0xE8, 0x1F,                         // shr    eax,1Fh
                  0x85, 0xC0,                               // test   eax,eax
                  0x75,   -1,                               // jne    done
                  0x83, 0xF9, 0x04,                         // cmp    ecx,4
                  0x73,   -1,                               // jae    done
                  0x48, 0x83, 0x3D,   -1,   -1,   -1,   -1, 0x00, // cmp qword ptr [saves],0
                  0xC7, 0x05,   -1,   -1,   -1,   -1,       // mov    dword ptr [flag],1
                  0x01, 0x00, 0x00, 0x00,
                  0xC7, 0x05,   -1,   -1,   -1,   -1,       // mov    dword ptr [flag],1
                  0x01, 0x00, 0x00, 0x00,
                  0x74                                      // je     done
                }, 1, true );

  if (pTitle == nullptr || pLoad == nullptr)
  {
    dll_log->Log (L"[FAR Title ]  Title screen update or save loading not found (2017); no loading the last save");
    return;
  }

  // mov dword ptr [mode],4
  if (pLoad [0x5B] != 0xC7 || pLoad [0x5C] != 0x05 || *reinterpret_cast <uint32_t *> (pLoad + 0x61) != 4)
  {
    dll_log->Log (L"[FAR Title ]  Save system mode not found (2017); no loading the last save");
    return;
  }

  SK_FAR_InstallAutoLoad ( pTitle, pLoad,
    reinterpret_cast <volatile int *> (pLoad + 0x65 + *reinterpret_cast <int32_t *> (pLoad + 0x5D)) );
}


// Steam leaderboard range off by one (the Ending E crash at about the 21st death).
//
//  The same bug as in the 2021+ code (SK_FAR_FixLeaderboardRange, which explains it): a global
//    read of `count` entries from the 0-based `start` asks Steam for ranks start .. start + count,
//      one more than the array the result handler stores them into. The 2017 code orders the
//        stores differently:
//
//   mov ecx,[rbx+44h] | mov [rbx+0A8h],edi (0) | mov dword ptr [rbx+60h],1 |
//     mov [rbx+0ACh],ecx | add ecx,[rbx+48h] | mov eax,1 | mov [rbx+0B0h],ecx
//
//  The range becomes start + 1 .. start + count, in the 27 bytes after the first mov:
//
//   mov [rbx+0A8h],edi | lea edx,[rcx+1] | mov [rbx+0ACh],edx | add ecx,[rbx+48h] |
//     mov eax,1 | mov [rbx+60h],eax | nop       (edx is free: the function returns right after)
static void
SK_FAR_2017_FixLeaderboardRange (const SK_FAR_CodeScan& scan)
{
  uint8_t* pMatch =
    scan.find ( { 0x8B, 0x4B, 0x44,                         // mov ecx,[rbx+44h]
                  0x89, 0xBB, 0xA8, 0x00, 0x00, 0x00,       // mov [rbx+0A8h],edi
                  0xC7, 0x43, 0x60, 0x01, 0x00, 0x00, 0x00, // mov dword ptr [rbx+60h],1
                  0x89, 0x8B, 0xAC, 0x00, 0x00, 0x00,       // mov [rbx+0ACh],ecx
                  0x03, 0x4B, 0x48,                         // add ecx,[rbx+48h]
                  0xB8, 0x01, 0x00, 0x00, 0x00,             // mov eax,1
                  0x89, 0x8B, 0xB0, 0x00, 0x00, 0x00        // mov [rbx+0B0h],ecx
                }, 1, true );

  if (pMatch == nullptr)
  {
    dll_log->Log (L"[ FAR Net  ]  Leaderboard range not found (2017); not fixed");
    return;
  }

  static constexpr uint8_t fix [] = {
    0x89, 0xBB, 0xA8, 0x00, 0x00, 0x00,       // mov [rbx+0A8h],edi
    0x8D, 0x51, 0x01,                         // lea edx,[rcx+1]
    0x89, 0x93, 0xAC, 0x00, 0x00, 0x00,       // mov [rbx+0ACh],edx
    0x03, 0x4B, 0x48,                         // add ecx,[rbx+48h]
    0xB8, 0x01, 0x00, 0x00, 0x00,             // mov eax,1
    0x89, 0x43, 0x60,                         // mov [rbx+60h],eax
    0x90                                      // nop
  };

  static_assert (sizeof (fix) == 27, "Must replace exactly the 27 bytes before mov [rbx+0B0h],ecx");

  SK_FAR_PatchCode (pMatch + 3, fix, sizeof (fix));

  dll_log->Log (L"[ FAR Net  ]  Leaderboard range fixed @ %p (2017)", pMatch + 3);
}


// The world's frame time: the time step in 60 FPS frames (1.0 at 60 FPS, 0.5 at 120), which the
//   frame-rate fixes (fps_fixes.cpp) and the player state timing scale by.
//
//  The 2021+ code calls a getter for it (lea rcx,[timer] | call getter), and FAR takes both
//    from the camera's turn (input.cpp's site_frametime). The 2017 code inlines the getter
//      there and almost everywhere else; the one copy left is the tail of the entity frame
//        time, which takes the entity's own timer (+610h) or else the world's:
//
//   mov rax,[rcx+610h] | lea rcx,[timer] | test rax,rax | cmovne rcx,rax |
//     getter: mov rax,[rcx] | test rax,rax | jne | mov rax,[manager] | test rax,rax | jne |
//       movss xmm0,[1.0] | ret
//
//  From there on it is the 2021+ getter, byte for byte: rcx = the timer in, xmm0 = its step
//    out ([timer]+1Ch, the global step times the timer's scales), and rax is the only other
//      register it changes.
bool
SK_FAR_2017_FindFrameTime (uint8_t** ppTimer, uint8_t** ppGetter)
{
  static uint8_t* pTimer  = nullptr;
  static uint8_t* pGetter = nullptr;
  static bool     searched = false;

  if (! std::exchange (searched, true))
  {
    uint8_t* pMatch =
      SK_FAR_CodeScan { }.find (
                  { 0x48, 0x8B, 0x81, 0x10, 0x06, 0x00, 0x00, // mov    rax,[rcx+610h]
                    0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea    rcx,[timer]
                    0x48, 0x85, 0xC0,                         // test   rax,rax
                    0x48, 0x0F, 0x45, 0xC8,                   // cmovne rcx,rax
                    0x48, 0x8B, 0x01,                         // mov    rax,[rcx]   (the getter)
                    0x48, 0x85, 0xC0,                         // test   rax,rax
                    0x75,   -1,                               // jne
                    0x48, 0x8B, 0x05,   -1,   -1,   -1,   -1, // mov    rax,[manager]
                    0x48, 0x85, 0xC0,                         // test   rax,rax
                    0x75,   -1,                               // jne
                    0xF3, 0x0F, 0x10, 0x05,   -1,   -1,   -1,   -1, // movss xmm0,[1.0]
                    0xC3                                      // ret
                  }, 1, true );

    if (pMatch != nullptr)
    {
      pTimer  = pMatch + 14 + *reinterpret_cast <int32_t *> (pMatch + 10);
      pGetter = pMatch + 0x15;

      dll_log->Log (L"[ FAR Rate ]  Frame time getter @ %p, world timer @ %p (2017)", pGetter, pTimer);
    }
    else
      dll_log->Log (L"[ FAR Rate ]  Frame time getter not found (2017)");
  }

  if (ppTimer  != nullptr) *ppTimer  = pTimer;
  if (ppGetter != nullptr) *ppGetter = pGetter;

  return pGetter != nullptr;
}


// Graphics patches found at the first frame, as the 2021+ code's (findAddresses2021); game.cpp,
//   shadows.cpp and culling.cpp install them, with the differences of the 2017 code noted there.
//
//  LOD distance: an object's size on screen, radius / distance, is clamped with branches instead
//    of maxss and minss, so FAR replaces 8 bytes instead of 9:
//
//   sqrtps xmm0,xmm2 | divss xmm1,xmm0 | comiss xmm1,xmm8 | ja | movaps xmm1,xmm8 | jmp |
//     comiss xmm1,xmm7 | jae
//
//  Extra shadow casters: the same check, with the object in rbp and the model in rsi:
//
//   bt ecx,eax | jb | cmp eax,4 | jl | jmp | cmp dword ptr [rbp+80h],0 | jne skip |
//     mov rax,[r14+8] | test rax,rax | je | cmp dword ptr [rax+0E4h],1
//
//  Shadow cascade fit: the corners are in a global array the code reaches from the image base
//    (r10), so the displacement that picks the near corner is an RVA: 40h less picks the far
//      one, as 700h -> 6C0h does in the 2021+ code. Only its low word changes (checked here):
//
//   lea rdx,[rbx+rbx*4] | shl rdx,5 | lea rax,[r10+corners] | add rax,rdx |
//     movaps xmm4,[rdx+r10+corners+60h] | movaps xmm7,[rax]
//
//  Not yet: the shadow distance (the 2017 code keeps the cascades' splits in globals, with the
//    stores interleaved, so the 2021+ copy of the code cannot work), the shadow blur divisor
//      (it goes with the shadow resolution, which stays off) and manual culling.
void
SK_FAR_2017_FindAddresses (void)
{
  const SK_FAR_CodeScan scan;

  uint8_t* pLOD =
    scan.find ( { 0x0F, 0x51, 0xC2,                         // sqrtps xmm0,xmm2
                  0xF3, 0x0F, 0x5E, 0xC8,                   // divss  xmm1,xmm0
                  0x41, 0x0F, 0x2F, 0xC8,                   // comiss xmm1,xmm8
                  0x77, 0x06,                               // ja     +6
                  0x41, 0x0F, 0x28, 0xC8,                   // movaps xmm1,xmm8
                  0xEB, 0x05,                               // jmp    +5
                  0x0F, 0x2F, 0xCF,                         // comiss xmm1,xmm7
                  0x73                                      // jae
                }, 1, true );

  uint8_t* pNoCast =
    scan.find ( { 0x72,   -1,                               // jb
                  0x83, 0xF8, 0x04,                         // cmp    eax,4
                  0x7C, 0xF4,                               // jl
                  0xEB,   -1,                               // jmp
                  0x83, 0xBD, 0x80, 0x00, 0x00, 0x00, 0x00, // cmp    dword ptr [rbp+80h],0
                  0x75,   -1,                               // jne    skip
                  0x49, 0x8B, 0x46, 0x08,                   // mov    rax,[r14+8]
                  0x48, 0x85, 0xC0,                         // test   rax,rax
                  0x74,   -1,                               // je
                  0x83, 0xB8, 0xE4, 0x00, 0x00, 0x00, 0x01  // cmp    dword ptr [rax+0E4h],1
                }, 1, true );

  uint8_t* pFit =
    scan.find ( { 0x48, 0x8D, 0x14, 0x9B,                   // lea    rdx,[rbx+rbx*4]
                  0x48, 0xC1, 0xE2, 0x05,                   // shl    rdx,5
                  0x49, 0x8D, 0x82,   -1,   -1,   -1,   -1, // lea    rax,[r10+corners]
                  0x48, 0x03, 0xC2,                         // add    rax,rdx
                  0x42, 0x0F, 0x28, 0xA4, 0x12,             // movaps xmm4,[rdx+r10+corners+60h]
                                -1,   -1,   -1,   -1,
                  0x0F, 0x28, 0x38                          // movaps xmm7,[rax]
                }, 1, true );

  game_state.pLODDistance  = pLOD    != nullptr ? pLOD    + 3 : nullptr;
  game_state.pShadowNoCast = pNoCast != nullptr ? pNoCast + 9 : nullptr;

  if (pFit != nullptr)
  {
    const uint32_t corners = *reinterpret_cast <uint32_t *> (pFit + 11);
    const uint32_t nearest = *reinterpret_cast <uint32_t *> (pFit + 23);
    const uint32_t farther = nearest - 0x40;

    // Corner 6 of the same cascade, and corner 2 within the same 64 KiB
    if (nearest == corners + 0x60 && (nearest >> 16) == (farther >> 16))
    {
      game_state.pShadowFitDiag  = pFit + 23;
      game_state.shadow_fit_orig = static_cast <WORD> (nearest & 0xFFFF);
      game_state.shadow_fit_far  = static_cast <WORD> (farther & 0xFFFF);
    }
  }

  auto rva = [&](const void* ptr) -> uintptr_t
  {
    return ptr != nullptr ? reinterpret_cast <uintptr_t> (ptr) - game_state.uiBaseAddr : 0;
  };

  dll_log->Log ( L"[ FARState ]  2017 code: LOD Distance: %08zX, Shadow Casters: %08zX, Shadow Cascade Size: %08zX",
                   rva (game_state.pLODDistance), rva (game_state.pShadowNoCast), rva (game_state.pShadowFitDiag) );

  SK_FAR_ScanCache_Save (L"first frame");
}


// Keyboard and mouse fixes (input.cpp): the 2017 code's own patterns for the sites whose stubs
//   and detours work there as they are, or with the small differences input.cpp handles (the
//     dodge's compares, the pause decision's register, the key icons' lea).  The game's
//       structures are the same: the player's input (+720h keyboard, +724h mouse, +728h gamepad,
//         +73Ch pressed bits, +CA0h the player), the mouse at +1C0h and the key bit arrays.
//
//  input:     the player input update (rsi / rdi saved instead of rbx / rsi)
//  dodge:     the double-tap check, through rcx: cmp [rcx+14h],1 | jg dodge ... (5 times)
//  pod1/2:    Pod fire from the mouse buttons, with [input+724h] kept in ecx: test ecx,ecx | je
//  taunt:     Hold-to-Taunt, rbx and +12AA4h instead of rdi and +12AB4h
//  mmb1/2:    Reset Camera's middle mouse check, without a stack frame (the keyboard check is a
//               global, not a call); FindResetCameraGates below finds its two more copies
//  mmbrun:    middle mouse auto-run, only in the April release
//  podbits:   the player's input bits (Pod program Next / Previous)
//  keyupd:    the per-frame input update, whose prologue differs between the two releases
//  keytbl:    the key table, through r9 / r11 / r10: its three lea are 3 bytes into the 2021+
//               code's match, so the site is 3 bytes before the 2017 match
//  msgfind:   the message lookup, its first instructions reordered
//  pausemenu: the Pause Menu / Pause Screen decision, in a function of its own that returns it
//               in eax: call [rax+350h] | test eax,eax | je | xor eax,eax | ret | mov eax,3 |
//                 ret | mov eax,4 (the site)
//
//  Not yet: the mouse camera (the camera turn inlines its frame time and sensitivity getters,
//    and the stubs need other registers), the hacking and flight unit mouse aim, the Pod's
//      aim in the 2D views, the gamepad's menu key repeat and the software cursor.  Not in the
//        2017 code: the loading screen's typing, the Pod selector's order and HUD, the debug
//          flags' lookup and the render target repair (its sizes are kept another way).
bool
SK_FAR_2017_InputPattern (const char* site, const char*& pattern, ptrdiff_t& offset)
{
  struct site_pattern_s {
    const char* site;
    const char* pattern;
    ptrdiff_t   offset;
  };

  static constexpr site_pattern_s patterns [] = {
    { "input",     "48 89 74 24 18 57 48 83 EC 40 0F 29 74 24 30 48 8B F9 48 8B 09 0F 29 7C 24 20 0F 28 F2 48 8B F2 0F 28 FB", 0 },
    { "dodge",     "83 79 14 01 7F ?? 83 79 30 01 7F ?? 83 79 4C 01 7F ?? 83 79 68 01 7F ?? 83 B9 84 00 00 00 01 7F", 0 },
    { "pod1",      "85 C9 74 13 49 8B 80 C0 01 00 00 0F 2F 40 2C", 2 },
    { "pod2",      "85 C9 74 11 49 8B 80 C0 01 00 00 39 50 20", 2 },
    { "taunt",     "0F 2F ?? ?? 2A 01 00 73 30 8B ?? B8 05 00 00 2D 00 01 01 00 83 F8 01 77 20", 23 },
    { "mmb1",      "83 B9 24 07 00 00 00 74 0D 48 8B 81 C0 01 00 00 83 78 3C 00 75 2B 83 B9 28 07 00 00 00 74 10 48 8B 81 E8 03 00 00 83 B8 54 02 00 00 00 75 12 83 B9 20 07 00 00 00 74 0F", 7 },
    { "mmb2",      "83 B9 24 07 00 00 00 0F 57 C0 74 0D 48 8B 81 C0 01 00 00 0F 2F 40 48 72", 10 },
    { "mmbrun",    "48 8B 87 C0 01 00 00 33 DB 39 58 40 74 11 39 9F 78 06 00 00", 12 },
    { "podbits",   "48 83 EC 58 33 C0 33 D2 4C 8B C1 48 89 81 38 07 00 00", 0 },
    { "keytbl",    "4C 8D 0D ?? ?? ?? ?? 4C 8D 1D ?? ?? ?? ?? 4C 8D 15 ?? ?? ?? ?? 66 90 49 63 11", -3 },
    { "msgfind",   "44 8B 41 20 4C 63 49 24 33 C0 44 8B DA 45 85 C0 74 38", 0 },
    { "pausemenu", "FF 90 50 03 00 00 85 C0 74 11 33 C0 48 83 C4 28 C3 B8 03 00 00 00 48 83 C4 28 C3 B8 04 00 00 00", 0x1B },
    { "keyupd",    "48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 57 41 54 41 55 41 56 41 57 48 81 EC D0 00 00 00 0F 29 70 C8 0F 29 78 B8 44 0F 29 40 A8 "
                   "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 90 00 00 00 E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? F6 05 ?? ?? ?? ?? 26", 0 },
    { "keyupd_march",
                   "48 8B C4 53 55 56 57 41 54 41 55 41 56 41 57 48 81 EC A8 00 00 00 0F 29 70 A8 0F 29 78 98 44 0F 29 40 88 "
                   "E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? F6 05 ?? ?? ?? ?? 26", 0 }
  };

  // The March release's own input update prologue
  static const bool march = []
  {
    auto* base = reinterpret_cast <const uint8_t *> (GetModuleHandleW (nullptr));
    auto* dos  = reinterpret_cast <const IMAGE_DOS_HEADER *> (base);
    auto* nt   = reinterpret_cast <const IMAGE_NT_HEADERS *> (base + dos->e_lfanew);

    return nt->FileHeader.TimeDateStamp == 0x58C26B5B;
  }();

  if (march && strcmp (site, "keyupd") == 0)
    site = "keyupd_march";

  for ( const auto& p : patterns )
  {
    if (strcmp (p.site, site) == 0)
    {
      pattern = p.pattern;
      offset  = p.offset;

      return true;
    }
  }

  return false;
}

// The 2017 code inlines Reset Camera's middle mouse check (input.cpp's site_mmb1) into the Pod
//   program's Next and Previous getters too, which return nothing while Reset Camera is pressed;
//     the 2021+ code calls the check there, so its byte flip covers them.  The je of each other
//       copy:  cmp [rcx+724h],0 | je | mov rax,[rcx+1C0h] | cmp [rax+3Ch],0 | jne pressed
size_t
SK_FAR_2017_FindResetCameraGates (const uint8_t* pMain, uint8_t** ppGates, size_t max)
{
  static constexpr uint8_t bytes [] = { 0x83, 0xB9, 0x24, 0x07, 0x00, 0x00, 0x00, // cmp [rcx+724h],0
                                        0x74, 0x0D,                               // je
                                        0x48, 0x8B, 0x81, 0xC0, 0x01, 0x00, 0x00, // mov rax,[rcx+1C0h]
                                        0x83, 0x78, 0x3C, 0x00,                   // cmp [rax+3Ch],0
                                        0x75, 0x2B };                             // jne pressed
  size_t found = 0;

  for ( uint8_t* match = SK_FAR_ScanCode (bytes, nullptr, sizeof (bytes), nullptr, 1);
                 match != nullptr;
                 match = SK_FAR_ScanCode (bytes, nullptr, sizeof (bytes), match + 1, 1) )
  {
    if (match + 7 == pMain)
      continue;

    // Only as many as expected: more would be code FAR does not know
    if (found == max)
    {
      dll_log->Log (L"[FAR Input]  Reset Camera: more copies of its mouse check than expected (2017); only the first is patched");

      for ( size_t i = 0; i < max; ++i )
        ppGates [i] = nullptr;

      return 0;
    }

    ppGates [found++] = match + 7;
  }

  dll_log->Log (L"[FAR Input]  Reset Camera: %zu more copies of its mouse check (2017: Pod program Next / Previous)", found);

  return found;
}


//////////////////////////////////////////////////////////////////////////////
// Hooks on functions whose callers keep registers across the call
//
//  The 2017 compiler knew which registers a small function leaves alone, and its callers keep
//    values in them across a call to it: Player Input Bits (exe+262B10) reads rcx, rdx and r8
//      again after it calls the button press countdown (exe+262A70), which writes only eax.  A
//        detour is ordinary code, free to change every volatile register, so the game then read
//          the player's input through rcx = 0 (a crash on loading a save, with Fix Frame-Counted
//            Animations on).  The 2021+ code keeps what it needs across every call.
//
//  This writes, at 'code', a stub that calls 'detour' and keeps rcx, rdx, r8 - r11 and xmm0 -
//    xmm5; rax and the flags are not kept, so only for a function that writes rax itself.  The
//      arguments in registers reach the detour unchanged, but one on the stack would not: at
//        most four.  Of the functions FAR hooks in the 2017 code, only that countdown has such
//          a caller (every direct call to each of them checked, in both 2017 builds).
//////////////////////////////////////////////////////////////////////////////
uint8_t*
SK_FAR_2017_KeepRegisters (uint8_t*& code, const void* detour, const wchar_t* name)
{
  uint8_t* stub = code;
  uint8_t* p    = code;

  auto bytes = [&](std::initializer_list <uint8_t> list)
  {
    for (auto b : list)
      *p++ = b;
  };

  bytes ({ 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53 }); // push rcx, rdx, r8 - r11
  bytes ({ 0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00 });                  // sub  rsp,88h (keeps the
                                                                          //   16-byte alignment)
  for (uint8_t i = 0; i < 6; ++i)                                         // movups [rsp+20h+i*10h],xmmI
    bytes ({ 0x0F, 0x11, static_cast <uint8_t> (0x44 | (i << 3)), 0x24, static_cast <uint8_t> (0x20 + i * 0x10) });

  bytes ({ 0x48, 0xB8 });                                                 // mov  rax,detour
  memcpy (p, &detour, sizeof (detour));
          p +=        sizeof (detour);
  bytes ({ 0xFF, 0xD0 });                                                 // call rax

  for (uint8_t i = 0; i < 6; ++i)                                         // movups xmmI,[rsp+20h+i*10h]
    bytes ({ 0x0F, 0x10, static_cast <uint8_t> (0x44 | (i << 3)), 0x24, static_cast <uint8_t> (0x20 + i * 0x10) });

  bytes ({ 0x48, 0x81, 0xC4, 0x88, 0x00, 0x00, 0x00 });                  // add  rsp,88h
  bytes ({ 0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59 }); // pop  r11 - r8, rdx, rcx
  bytes ({ 0xC3 });                                                       // ret

  code = p;

  dll_log->Log (L"[ FAR Hook ]  %ws: the detour keeps the registers its 2017 callers keep (stub @ %p)", name, stub);

  return stub;
}


// Before the game enumerates its display outputs, as the 2021+ code's display fixes
void
SK_FAR_2017_InitDisplay (void)
{
  SK_FAR_2017_SpaceDisplayName (SK_FAR_CodeScan { });
}

// Code the game runs only while it starts (not on a reload of FAR)
void
SK_FAR_2017_InitStartup (void)
{
  SK_FAR_2017_SkipStartupWindow (SK_FAR_CodeScan { });
}

// Before the swap chain exists: the logos start right after it is created
void
SK_FAR_2017_InitTitle (void)
{
  SK_FAR_2017_FindTitlePatches    (SK_FAR_CodeScan { });
  SK_FAR_2017_FindAutoLoad        (SK_FAR_CodeScan { });
  SK_FAR_2017_FixLeaderboardRange (SK_FAR_CodeScan { });
}
