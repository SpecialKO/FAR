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
// NieR:Automata - Game Bug Fixes (part of the FAR plug-in)
//
//   Mistakes of the game itself, there at 60 FPS as well.  What belongs here: something that is plainly
//     not what the game meant to do.  Anything that only goes wrong at other frame rates is a frame-rate
//       fix (fps_fixes.cpp), and anything that is a matter of taste a tweak (input.cpp).
//
//   Three of them are in this file, for the 2021+ code, addresses from Steam's 2026 build:
//
//   Notices shown twice.  Quest updates, items picked up and the like are lines of one list, each shown
//     for 240 frames of 1/60 s (+C4h; +C0h: it has been on the screen).  A conversation hides the list, and
//       a menu or a shop closes it; when it comes back (exe+8CCCC0) every line gets its 240 frames again, so
//         one that had been read already was shown a second time in full.  FAR's code in place of that loop
//           gives them only to lines not shown yet.  The others go on with what they have left, and one
//             with less than a second left, which would only flash up, is taken out of the list.
//
//   The camera stuck in the Bunker.  Its corridor is a ring that turns under the player, so the camera
//     only ever looks at the bottom of it.  The two lifts to the hangar (Ba1005) stop the ring in each frame
//       in which they are open (exe+45620B), and stay open while the player, a companion or anyone else is
//         near.  A companion who ran into the lift after the player and got caught there stopped the ring
//           for good, with the player running up its side out of the picture.  FAR's code answers in place
//             of the call for the ring's manager: while the player is not at the lift (the same box the
//               lift itself uses) and nobody rides it, with one whose "stop" does nothing.
//
//   The Command Room's lift riding twice.  It starts when "the player and all companions are on it"
//     (exe+49D3F0) turns from no to yes (+AE0h: the last answer).  A companion a few centimetres past the
//       rim as it arrived, stepping back, was such a turn, and it went back at once.  With FAR's code the
//         answer, once yes, stays yes until the player steps off.
//
//   FAR's code is in memory near the game's, never freed, and needs nothing from FAR's DLL.  The game's
//     code changes between two frames, and is put back before a reload (SK_PlugIn_RevertCodePatches).
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FARBugFix"
#endif

#include "patching.h"

bool __FAR_FixNotices     = true; // FAR.FixNotices
bool __FAR_FixHangarLifts = true; // FAR.FixHangarLifts
bool __FAR_FixCommandLift = true; // FAR.FixCommandLift

namespace
{
  // Each once in every 2021+ executable

  // The list comes back: movss xmm0, [240.0] | add rdx, C4h | the loop: comiss xmm0, [rdx] | jbe |
  //   mov dword [rdx], 240.0 | ... | mov [rbx+4Ch], esi | mov dword [rbx+54h], 1
  patch_site_s site_notices { "Notices shown again",
    "F3 0F 10 05 ?? ?? ?? ?? 48 81 C2 C4 00 00 00 0F 1F 44 00 00 0F 2F 02 76 06 C7 02 00 00 70 43 "
    "48 69 4B 18 D0 00 00 00 48 81 C2 D0 00 00 00 48 03 4B 10 48 8D 82 3C FF FF FF 48 3B C1 75 D6 "
    "89 73 4C C7 43 54 01 00 00 00", 0 };

  constexpr ptrdiff_t notices_length = 62; // up to mov [rbx+4Ch], esi

  // A hangar lift, open: call (the ring's manager) | mov rcx, rax | mov rdx, [rax] | call [rdx+40h] (stop) |
  //   mov rax, [rdi] | mov rcx, rdi | call [rax+...] | test eax, eax | je | mov eax, [rdi+670h] | cmp eax, (state)
  patch_site_s site_hangar { "Hangar lift stops the ring",
    "E8 ?? ?? ?? ?? 48 8B C8 48 8B 10 FF 52 40 48 8B 07 48 8B CF FF 90 ?? ?? 00 00 85 C0 74 ?? "
    "8B 87 70 06 00 00 3D F2 F3 D0 4B", 0 };

  // ... and in the same function, whether it may close: cmp dword [rdi+CBCh], -1 (nobody rides) | jne |
  //   cmp [rdi+CF0h], r14d (it closes by itself) | je | mov rax, [rdi] | mov rcx, rdi | call (is anyone near?)
  patch_site_s site_hangar_close { "Hangar lift closes",
    "83 BF BC 0C 00 00 FF 75 ?? 44 39 B7 F0 0C 00 00 74 ?? 48 8B 07 48 8B CF FF 90 ?? ?? 00 00 85 C0 75 ?? "
    "8B 87 70 06 00 00 3D F2 F3 D0 4B", 0 };

  // Is anyone near?  The box: lea rbp, [r14+970h] | mov rax, [r14]
  patch_site_s site_hangar_box { "Hangar lift's box",
    "49 8D AE 70 09 00 00 49 8B 06", 0 };

  // The Command Room's lift: are the player and all companions on it?  mov [rsp+20h], rsi | push rdi |
  //   sub rsp, 20h | mov rsi, rcx | call (the player) | ... | add rsi, AF0h (its box) | ... | mov rcx, rsi |
  //     lea rdx, [rax+50h] (where the player is) | call (inside?) | mov ebx, eax | and ebx, 1
  patch_site_s site_aboard { "Command Room lift boarded",
    "48 89 74 24 20 57 48 83 EC 20 48 8B F1 E8 ?? ?? ?? ?? 48 8B F8 48 85 C0 0F 84 ?? ?? ?? ?? "
    "48 81 C6 F0 0A 00 00 48 89 5C 24 30 48 8B CE 48 8D 50 50 E8 ?? ?? ?? ?? 8B D8 83 E3 01", 0 };

  constexpr ptrdiff_t aboard_player = 13; // the E8 of each call
  constexpr ptrdiff_t aboard_inside = 49;

  constexpr uint32_t hangar_lift = 0xF1005; // +5B8h: its kind.  Another object shares its code

  // One change of the game's code
  struct fix_s
  {
    const char* name;
    bool*       wanted;
    uint8_t*    at        = nullptr;
    size_t      length    = 0;
    uint8_t     game [8]  = { };
    uint8_t     ours [8]  = { };
    bool        installed = false;

    // A jump (or call) to FAR's code over 'len' bytes
    void
    Set (uint8_t* where, uint8_t op, const uint8_t* target, size_t len)
    {
      const auto rel = static_cast <int32_t> (target - (where + 5));

      memcpy (game, where, len);
      memset (ours, 0x90,  len);

      ours [0] = op;
      memcpy (&ours [1], &rel, 4);

      length = len;
      at     = where;
    }
  };

  fix_s fix_notices { "Notices shown twice",            &__FAR_FixNotices     };
  fix_s fix_hangar  { "Camera stuck in the Bunker",     &__FAR_FixHangarLifts };
  fix_s fix_command { "Command Room lift riding twice", &__FAR_FixCommandLift };

  sk::ParameterBool* ini_notices = nullptr;
  sk::ParameterBool* ini_hangar  = nullptr;
  sk::ParameterBool* ini_command = nullptr;

  uint8_t*
  CallTarget (const uint8_t* call)
  {
    int32_t rel;
    memcpy (&rel, call + 1, 4);

    return const_cast <uint8_t *> (call) + 5 + rel;
  }

  // rbx: the list, rdx: its first line; there is one at least.  Everything else is free
  void
  EmitNotices (emitter_s& e, const uint8_t* back)
  {
    constexpr int32_t full  = 0x43700000, // 240.0f: 4 s
                      least = 0x42700000; //  60.0f: 1 s

    e.bytes ({ 0x4C, 0x8B, 0x43, 0x18 });                             // mov r8, [rbx+18h] (the lines)
    e.bytes ({ 0x4C, 0x8B, 0xCA });                                   // mov r9, rdx       (where the next goes)
    e.bytes ({ 0x45, 0x33, 0xD2 });                                   // xor r10d, r10d    (the lines kept)

    const uint8_t* next = e.p;
    e.bytes ({ 0x83, 0xBA }); e.i32 (0xC0); e.bytes ({ 0x00 });       // cmp dword [rdx+C0h], 0
    uint8_t* seen = e.jcc8 (cc_ne);

    // Not shown yet: as the game does
    e.bytes ({ 0x81, 0xBA }); e.i32 (0xC4); e.i32 (full);             // cmp dword [rdx+C4h], 240.0f
    uint8_t* longer = e.jcc8 (0xD);                                   // jge (a positive float's bits compare as it does)
    e.bytes ({ 0xC7, 0x82 }); e.i32 (0xC4); e.i32 (full);             // mov dword [rdx+C4h], 240.0f
    e.bytes ({ 0xEB, 0x00 });                                         // jmp keep
    uint8_t* fresh = e.p - 1;

    e.bind8 (seen);
    e.bytes ({ 0x81, 0xBA }); e.i32 (0xC4); e.i32 (least);            // cmp dword [rdx+C4h], 60.0f
    uint8_t* drop = e.jcc8 (0xC);                                     // jl

    // Kept: moved up over the ones left out, as the game does
    e.bind8 (longer);
    e.bind8 (fresh);
    e.bytes ({ 0x49, 0x3B, 0xD1 });                                   // cmp rdx, r9
    uint8_t* there = e.jcc8 (cc_e);
    e.bytes ({ 0xB9 }); e.i32 (0xC0);                                 // mov ecx, C0h
    const uint8_t* copy = e.p;
    e.bytes ({ 0x0F, 0x10, 0x04, 0x0A });                             // movups xmm0, [rdx+rcx]
    e.bytes ({ 0x41, 0x0F, 0x11, 0x04, 0x09 });                       // movups [r9+rcx], xmm0
    e.bytes ({ 0x83, 0xE9, 0x10 });                                   // sub ecx, 10h
    e.jcc   (0x9, copy);                                              // jns copy
    e.bind8 (there);
    e.bytes ({ 0x49, 0x81, 0xC1 }); e.i32 (0xD0);                     // add r9, D0h
    e.bytes ({ 0x49, 0xFF, 0xC2 });                                   // inc r10

    e.bind8 (drop);
    e.bytes ({ 0x48, 0x81, 0xC2 }); e.i32 (0xD0);                     // add rdx, D0h
    e.bytes ({ 0x49, 0xFF, 0xC8 });                                   // dec r8
    e.jcc   (cc_ne, next);

    e.bytes ({ 0x4C, 0x89, 0x53, 0x18 });                             // mov [rbx+18h], r10
    e.jmp   (back);
  }

  // rdi: the lift.  Returns the ring's manager, or 'nobody'
  void
  EmitHangar (emitter_s& e, const uint8_t* manager, const uint8_t* player, const uint8_t* inside, const uint8_t* nobody)
  {
    e.bytes ({ 0x81, 0xBF }); e.i32 (0x5B8); e.i32 (hangar_lift);     // cmp dword [rdi+5B8h], F1005h
    uint8_t* other = e.jcc8 (cc_ne);
    e.bytes ({ 0x83, 0xBF }); e.i32 (0xCBC); e.bytes ({ 0xFF });      // cmp dword [rdi+CBCh], -1
    uint8_t* riding = e.jcc8 (cc_ne);
    e.bytes ({ 0x83, 0xBF }); e.i32 (0xCF0); e.bytes ({ 0x00 });      // cmp dword [rdi+CF0h], 0
    uint8_t* stays = e.jcc8 (cc_e);

    e.bytes ({ 0x48, 0x83, 0xEC, 0x28 });                             // sub rsp, 28h
    e.call  (player);
    e.bytes ({ 0x48, 0x85, 0xC0 });                                   // test rax, rax
    uint8_t* none = e.jcc8 (cc_e);
    e.bytes ({ 0x48, 0x8D, 0x50, 0x50 });                             // lea rdx, [rax+50h]
    e.bytes ({ 0x48, 0x8D, 0x8F }); e.i32 (0x970);                    // lea rcx, [rdi+970h]
    e.call  (inside);
    e.bytes ({ 0x85, 0xC0 });                                         // test eax, eax
    uint8_t* near_it = e.jcc8 (cc_ne);

    e.bytes ({ 0x48, 0x8D, 0x05 }); e.rip (nobody);                   // lea rax, [nobody]
    e.bytes ({ 0x48, 0x83, 0xC4, 0x28, 0xC3 });                       // add rsp, 28h | ret

    e.bind8 (none);
    e.bind8 (near_it);
    e.bytes ({ 0x48, 0x83, 0xC4, 0x28 });                             // add rsp, 28h
    e.bind8 (other);
    e.bind8 (riding);
    e.bind8 (stays);
    e.jmp   (manager);
  }

  // rcx: the lift.  Returns 1 if all are on it, or were and the player still is
  const uint8_t*
  EmitCommand (emitter_s& e, const uint8_t* game, const uint8_t* player, const uint8_t* inside)
  {
    const uint8_t* original = e.p;
    e.bytes ({ 0x48, 0x89, 0x74, 0x24, 0x20 });                       // mov [rsp+20h], rsi (the game's first)
    e.jmp   (game + 5);

    const uint8_t* entry = e.p;
    e.bytes ({ 0x83, 0xB9 }); e.i32 (0xAE0); e.bytes ({ 0x00 });      // cmp dword [rcx+AE0h], 0
    e.jcc   (cc_e, original);

    e.bytes ({ 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9 });     // push rbx | sub rsp, 20h | mov rbx, rcx
    e.call  (original);
    e.bytes ({ 0x85, 0xC0 });                                         // test eax, eax
    uint8_t* all = e.jcc8 (cc_ne);
    e.call  (player);
    e.bytes ({ 0x48, 0x85, 0xC0 });                                   // test rax, rax
    uint8_t* none = e.jcc8 (cc_e);
    e.bytes ({ 0x48, 0x8D, 0x50, 0x50 });                             // lea rdx, [rax+50h]
    e.bytes ({ 0x48, 0x8D, 0x8B }); e.i32 (0xAF0);                    // lea rcx, [rbx+AF0h]
    e.call  (inside);
    e.bytes ({ 0x85, 0xC0, 0x0F, 0x95, 0xC0, 0x0F, 0xB6, 0xC0 });     // test eax, eax | setne al | movzx eax, al
    e.bind8 (all);
    e.bind8 (none);
    e.bytes ({ 0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3 });                 // add rsp, 20h | pop rbx | ret

    return entry;
  }

  void
  Align (emitter_s& e)
  {
    while ((reinterpret_cast <uintptr_t> (e.p) & 15) != 0)
      e.bytes ({ 0xCC });
  }

  void
  Find (void)
  {
    if (game_state.is2017 ())
      return;

    const bool notices = FindSite (site_notices),
               aboard  = FindSite (site_aboard),
               hangar  = aboard && FindSite (site_hangar) && FindSite (site_hangar_close) && FindSite (site_hangar_box);

    if (! (notices || aboard))
      return;

    uint8_t* block =
      AllocNear (reinterpret_cast <uintptr_t> (notices ? site_notices.addr : site_aboard.addr), 4096);

    if (block == nullptr)
      return;

    emitter_s e { block };

    if (notices)
    {
      const uint8_t* entry = e.p;

      EmitNotices     (e, site_notices.addr + notices_length);
      fix_notices.Set (site_notices.addr, 0xE9, entry, 8);
      Align           (e);
    }

    if (aboard)
    {
      const uint8_t *player = CallTarget (site_aboard.addr + aboard_player),
                    *inside = CallTarget (site_aboard.addr + aboard_inside);

      fix_command.Set (site_aboard.addr, 0xE9, EmitCommand (e, site_aboard.addr, player, inside), 5);
      Align           (e);

      if (hangar)
      {
        // An object whose method at +40h only returns
        uint8_t* nobody  = e.p;
        void*    methods = e.p + 16;
        void*    returns = e.p + 16 + 0x48;

        memcpy  (nobody,                                      &methods, 8);
        memcpy  (static_cast <uint8_t *> (methods) + 0x40,    &returns, 8);

        e.p = static_cast <uint8_t *> (returns);
        e.bytes ({ 0xC3 });
        Align   (e);

        const uint8_t* entry = e.p;

        EmitHangar     (e, CallTarget (site_hangar.addr), player, inside, nobody);
        fix_hangar.Set (site_hangar.addr, 0xE8, entry, 5);
      }
    }

    SK_ReleaseAssert (e.p <= block + 4096);

    FlushInstructionCache (GetCurrentProcess (), block, 4096);
  }

  void
  Install (fix_s& fix)
  {
    if (fix.at == nullptr || fix.installed == *fix.wanted)
      return;

    fix.installed = *fix.wanted;

    WriteCode (fix.at, fix.installed ? fix.ours : fix.game, fix.length);

    SK_LOGi0 (L"%hs: %ws", fix.name, fix.installed ? L"fixed" : L"as in the game");
  }

  void
  Load (sk::ParameterBool*& ini, bool& value, const wchar_t* description, const wchar_t* key)
  {
    ini =
      dynamic_cast <sk::ParameterBool *> (far_factory->create_parameter <bool> (description));

    ini->register_to_ini (far_prefs, L"FAR.Gameplay", key);

    if (! ini->load (value))
      ini->store (value);
  }

  // One fix's checkbox; true if it changed
  bool
  Checkbox (const char* label, bool& value, sk::ParameterBool* ini, bool available, const char* tooltip)
  {
    bool changed = false;

    ImGui::BeginDisabled (! available);
    if (ImGui::Checkbox (label, &value))
    {
      changed = true;
      ini->store (value);
    }
    ImGui::EndDisabled ();

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("%s", tooltip);

    if (! available)
    {
      ImGui::SameLine     ();
      ImGui::TextDisabled ("(not supported by this game version)");
    }

    return changed;
  }
}

// At FAR's start: the settings, and the places in the game's code
void
SK_FAR_BugFixes_Init (void)
{
  Load (ini_notices, __FAR_FixNotices,     L"Notices seen already are not shown again in full",              L"FixRepeatedNotices");
  Load (ini_hangar,  __FAR_FixHangarLifts, L"The Bunker's hangar lifts stop the ring only for the player",   L"FixBunkerCamera");
  Load (ini_command, __FAR_FixCommandLift, L"The Command Room's lift starts again after the player got off", L"FixCommandRoomLift");

  Find ();
}

// At the end of each frame, on the render thread: no update runs
void
SK_FAR_BugFixes_EndFrame (void)
{
  Install (fix_notices);
  Install (fix_hangar);
  Install (fix_command);
}

// The Game Bug Fixes section, under Debug Tools (debug_tools.cpp); true if a setting changed
bool
SK_FAR_BugFixes_ControlPanel (void)
{
  const bool open = SK_FAR_SubHeader ("Game Bug Fixes");

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Mistakes of the original game, which happen at any frame rate.");

  if (! open)
    return false;

  bool changed = false;

  ImGui::TreePush ("");

  changed |=
    Checkbox ( "Fix Notices Shown Twice", __FAR_FixNotices, ini_notices, fix_notices.at != nullptr,
               "Quest updates, items picked up and other notices started over after a conversation, a menu or a "
               "shop, even those you had already read.\n\n"
               "With the fix they go on with the time they had left. One with less than a second left does "
               "not come back." );

  changed |=
    Checkbox ( "Fix the Camera Stuck in the Bunker", __FAR_FixHangarLifts, ini_hangar, fix_hangar.at != nullptr,
               "The Bunker's corridor turns under you as you run, and the lifts to the hangar stop it while they "
               "are open. If your companion got caught in one as you ran past, the camera stayed behind.\n\n"
               "With the fix a lift stops the corridor only while you are at it yourself." );

  changed |=
    Checkbox ( "Fix the Command Room Lift Riding Twice", __FAR_FixCommandLift, ini_command, fix_command.at != nullptr,
               "In the Bunker, the lift in the Command Room could go back right after it arrived, if your companion "
               "stepped off and on again.\n\n"
               "With the fix it starts again only once you have stepped off yourself." );

  // game_fixes.cpp's
  if (Checkbox ( "Fix the Flooded City Boss's Missing Attack", __FAR_FixBossStream, far_fix_boss_stream, SK_FAR_BossStreamFound (),
                 "In the flying fight, the core's rapid stream of bullets was heard but never seen: a "
                 "mistake in the game made the bullets appear far below, at the height of the sea.\n\n"
                 "With the fix they come out of the core at you, so the fight is a little harder." ))
  {
    changed = true;
    SK_FAR_ApplyBossStreamPatch ();
  }

  changed |= SK_FAR_Input_CursorFixCheckbox ();

  ImGui::TreePop ();

  return changed;
}
