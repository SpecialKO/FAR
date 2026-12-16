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
//     by other users, the startup logos and the title screen's idle movie, loading the last
//       save at startup, windowed mode over Remote Desktop, the leaderboard's range, the
//         monitor in the options menu and the window's placement, the startup window, and
//           the default keyboard layout.
//

#include <SpecialK/stdafx.h>

#include "game.h"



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
  SK_FAR_TitleUpdate_Original (pTitle);

  if (far_auto_load_done)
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

  if (pTitle == nullptr || pLoad == nullptr)
  {
    dll_log->Log (L"[FAR Title ]  Title screen update or save loading not found; no loading the last save");
    return;
  }

  // mov dword ptr [mode],4
  if (pLoad [0x44] != 0xC7 || pLoad [0x45] != 0x05 || *reinterpret_cast <uint32_t *> (pLoad + 0x4A) != 4)
  {
    dll_log->Log (L"[FAR Title ]  Save system mode not found; no loading the last save");
    return;
  }

  far_save_mode =
    reinterpret_cast <volatile int *> (pLoad + 0x4E + *reinterpret_cast <int32_t *> (pLoad + 0x46));

  SK_FAR_LoadAndPlay =
    reinterpret_cast <SK_FAR_LoadAndPlay_pfn> (pLoad);

  // A reload of FAR is not a game start: the game is past its title screen, or the player is at it
  far_auto_load_done = SK_FAR_Reloaded;

  if ( MH_OK ==
         SK_CreateFuncHook ( L"NieR:Automata Title Screen Update", pTitle,
                               SK_FAR_TitleUpdate_Detour,
         static_cast_p2p <void> (&SK_FAR_TitleUpdate_Original) ) &&
       MH_OK == SK_EnableHook (pTitle) )
  {
    dll_log->Log (L"[FAR Title ]  Title screen update @ %p, load and play @ %p", pTitle, pLoad);
  }

  else
    SK_FAR_LoadAndPlay = nullptr;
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

  const uint8_t* pCards =
    *reinterpret_cast <uint8_t * const *> (pDisplayMgr + 0x128);
  const int      cards  =
    *reinterpret_cast <const int *>       (pDisplayMgr + 0x130);

  if (pCards == nullptr || cards <= 0 || cards > 0xFF)
    return;

  for ( int adapter = 0 ; adapter < cards ; ++adapter )
  {
    const uint8_t* pCard     = pCards + adapter * 0x118;
    const uint8_t* pOutputs  = *reinterpret_cast <uint8_t * const *> (pCard + 0x108);
    const int      outputs   = *reinterpret_cast <const int *>       (pCard + 0x110);

    if (pOutputs == nullptr || outputs <= 0 || outputs > 0xFF)
      continue;

    for ( int output = 0 ; output < outputs ; ++output )
    {
      // By the entry's desktop rectangle (+A4h), as the window placement does: the DXGI output
      //   kept at +80h is not always this entry's (with two monitors it was the other one's, and
      //     each move selected the other display)
      const RECT rcOut = *reinterpret_cast <const RECT *> (pOutputs + output * 0xB8 + 0xA4);

      if ( rcOut.right <= rcOut.left || rcOut.bottom <= rcOut.top ||
           MonitorFromRect (&rcOut, MONITOR_DEFAULTTONULL) != hMonitor )
        continue;

      const int index = (adapter << 8) | output;

      if (current  [0] != adapter || current  [1] != output ||
          selected [0] != adapter || selected [1] != output || *far_sysdata_display != index)
      {
        dll_log->Log ( L"[FAR Window]  Window moved to %ws: display %d:%d -> %d:%d "
                       L"(SystemData was %d:%d)",
                         reinterpret_cast <const wchar_t *> (pOutputs + output * 0xB8),
                           selected [0], selected [1], adapter, output,
                             *far_sysdata_display >> 8, *far_sysdata_display & 0xFF );

        SK_FAR_OptionsMenuFollow (selected [0], selected [1], adapter, output);

        current  [0] = adapter; current  [1] = output;
        selected [0] = adapter; selected [1] = output;

        *far_sysdata_display = index;
      }

      far_display_applied = index;

      return;
    }
  }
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
       far_save_owner_je != nullptr) && ImGui::CollapsingHeader ("Startup & Saves"))
  {
    ImGui::TreePush ("");

    if (far_logo_call != nullptr && ImGui::Checkbox ("Skip Startup Logos", &__FAR_SkipLogos))
    {
      changed = true;

      far_skip_logos->store    (__FAR_SkipLogos);
      SK_FAR_ApplyTitlePatches ();
    }

    if (far_logo_call != nullptr && ImGui::IsItemHovered ())
      ImGui::SetTooltip ("The game starts at the title screen without playing the logo movies.\n"
                         "Takes effect the next time the game starts.");

    if (far_idle_jbe != nullptr && ImGui::Checkbox ("No Intro Movie When Idle", &__FAR_NoIdleMovie))
    {
      changed = true;

      far_no_idle_movie->store (__FAR_NoIdleMovie);
      SK_FAR_ApplyTitlePatches ();
    }

    if (far_idle_jbe != nullptr && ImGui::IsItemHovered ())
      ImGui::SetTooltip ("The title screen plays the intro movie after 30 seconds without input.\n"
                         "This keeps it at the title screen instead.");

    if (SK_FAR_LoadAndPlay != nullptr && ImGui::Checkbox ("Load the Last Save at Startup", &__FAR_AutoLoad))
    {
      changed = true;

      far_auto_load->store (__FAR_AutoLoad);
    }

    if (SK_FAR_LoadAndPlay != nullptr && ImGui::IsItemHovered ())
    {
      ImGui::BeginTooltip ();
      ImGui::TextUnformatted ("At startup the game loads the save slot written last instead of showing the "
                              "main menu, as if it had been picked in Load.");
      ImGui::BulletText      ("Hold Shift while the game starts to go to the main menu instead.");
      ImGui::BulletText      ("Takes effect the next time the game starts.");
      ImGui::EndTooltip      ();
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
        ImGui::SetTooltip ("The game hides save games written by another user, such as saves copied from\n"
                           "a friend, from another account, or between the Steam and Microsoft Store\n"
                           "versions.  This shows and loads them anyway.\n\n"
                           "Saving again makes them yours: the game writes your user ID into them.\n"
                           "Takes effect the next time the game reads its saves (e.g. the Load menu).");
    }

    ImGui::TreePop ();
  }

  return changed;
}
