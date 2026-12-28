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
//   Five of them are in this file, for the 2021+ code, addresses from Steam's 2026 build:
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
//   ... and by a tilt.  In each frame the ring turns (exe+83BF80), its matrix is taken apart into three
//     angles (exe+263FD0) and put together again.  With the player at the lift to the server room (90
//       degrees round the ring) or the one to the Command Room (-90) the middle angle is at its limit, where
//         the other two say the same, and rounding tilts the ring sideways, by degrees within seconds.  Tilted
//           by five, it carried the player out of the area its manager asks for (EC4CA919), and then it never
//             turned again.  It can only ever roll about its own axis, so FAR's code gives the one angle that
//               counts and the two others as they have to be.
//
//   ... or by anything else: a tester's ring stood still for a reason not known, and a scene waited for ever
//     for someone walking to 9S, who was too far up the side.  So FAR looks after each frame: with the player
//       in the corridor, more than 20 degrees up the side for half a second and the ring not turning, it is
//         made to (FAR's code answers for that area, and the ring thinks the player moved), or started again
//           if it was off or followed someone else, as the level does it (exe+3486D3).  Whatever holds the
//             ring on purpose still does.
//
//   The Command Room's lift riding twice.  It starts when "the player and all companions are on it"
//     (exe+49D3F0) turns from no to yes (+AE0h: the last answer).  A companion a few centimetres past the
//       rim as it arrived, stepping back, was such a turn, and it went back at once.  With FAR's code the
//         answer, once yes, stays yes until the player steps off.
//
//   A lock-on without a target.  With the player locked on by a tap of the button, an enemy can become
//     untargetable: A2 does as she leaps away.  The game then takes the lock-on's target away (exe+50DDB9,
//       +1AE0h) but leaves the lock-on itself (+1AE4h; +16C80h: its state).  9S's hacking takes the nearest enemy
//         only without a lock-on (exe+4FF425), so it found nobody, even right in front of the player, until the
//           button was tapped again.  FAR's code clears all three, as the game does where a target dies or gets
//             too far away (exe+51B727).
//
//   No start without a mouse.  As it starts, the game sets up a DirectInput device for the mouse (exe+277BC3).
//     Windows refuses its data format, which asks for two buttons, while no mouse is connected, or makes no
//       device at all if it knows of no mouse, and the game took either for a failed start and left, without a
//         word.  With FAR it goes on; it copes well with a mouse it can't read.  Without a device it gets a
//           stand-in, which only ever fails to be read.  The game never sets its mouse up again, so once one is
//             connected FAR does, between two frames.  Changed as FAR starts, before the game's own start.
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

#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

bool __FAR_FixNotices     = true; // FAR.FixNotices
bool __FAR_FixHangarLifts = true; // FAR.FixHangarLifts
bool __FAR_FixCommandLift = true; // FAR.FixCommandLift
bool __FAR_FixLockOn      = true; // FAR.FixLockOn
bool __FAR_FixNoMouse     = true; // FAR.FixNoMouse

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

  // The lock-on's target taken away, in two places: cmp dword [rax+10h], 0 (can it be targeted?) | jne |
  //   mov rcx, rdi (the target) | call (clear) | ... | cmp dword [rax+...], 0 | je | mov rcx, rdi | call (clear) |
  //     cmp dword [rbx+670h], 42h
  patch_site_s site_lock { "Lock-on's target taken away",
    "83 78 10 00 75 08 48 8B CF E8 ?? ?? ?? ?? 48 8B D7 48 8D 4C 24 30 E8 ?? ?? ?? ?? 48 8B D0 48 8D 4C 24 38 "
    "E8 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? ?? ?? 48 85 C0 74 11 83 B8 ?? ?? ?? ?? 00 74 08 "
    "48 8B CF E8 ?? ?? ?? ?? 83 BB 70 06 00 00 42", 0 };

  constexpr ptrdiff_t lock_clear [] = { 9, 73 }; // the E8 of each call

  // ... and the whole lock-on: lea rcx, [rdi+...] (the target) | mov [rdi+...], esi (is there one?) | call (clear) |
  //   mov [rdi+...], esi (its state) | cmp [rdi+...], esi | je
  patch_site_s site_unlock { "Lock-on ended",
    "48 8D 8F ?? ?? ?? ?? 89 B7 ?? ?? ?? ?? E8 ?? ?? ?? ?? 89 B7 ?? ?? ?? ?? 39 B7 ?? ?? ?? ?? 0F 84", 0 };

  // The Bunker's ring: its matrix taken apart into angles.  mov r8d, 5 (their order) | lea rdx, (the matrix) |
  //   lea rcx, (the angles) | call.  As it turns under the player, to a room's place, and three more
  patch_site_s site_angles [] = {
    { "Ring's angles, turning",
      "41 B8 05 00 00 00 48 8D 95 B0 00 00 00 48 8D 4D 60 E8 ?? ?? ?? ?? 48 8D 8E 90 00 00 00 48 8D 55 60 "
      "E8 ?? ?? ?? ?? 48 8B 06 48 8B CE FF 50 08", 17 },
    { "Ring's angles, at a room",
      "41 B8 05 00 00 00 48 8D 95 10 01 00 00 48 8D 4D 40 E8 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? 48 8D 55 40 "
      "48 8B 01 FF 90 90 00 00 00", 17 },
    { "Ring's angles, 3",
      "41 B8 05 00 00 00 48 8D 95 90 00 00 00 48 8D 4D A0 E8 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? 48 8D 55 A0 "
      "48 8B 01 FF 90 90 00 00 00", 17 },
    { "Ring's angles, 4",
      "41 B8 05 00 00 00 48 8D 95 90 00 00 00 48 8D 4D 00 E8 ?? ?? ?? ?? 48 8B 07 48 8D 55 00 48 8B CF "
      "FF 90 90 00 00 00", 17 },
    { "Ring's angles, 5",
      "41 B8 05 00 00 00 48 8D 95 C0 00 00 00 48 8D 4D 20 E8 ?? ?? ?? ?? 48 8B 07 48 8D 55 20 48 8B CF "
      "FF 90 90 00 00 00", 17 } };

  // Is the player in the area?  Asked for each of two: lea rcx, [rax+4A0h] | call | test al, al | ...
  patch_site_s site_area [] = {
    { "Ring's area",    "48 8D 88 A0 04 00 00 E8 ?? ?? ?? ?? 84 C0 74 05 45 8B F4 EB ??", 7 },
    { "Ring's area, 2", "48 8D 88 A0 04 00 00 E8 ?? ?? ?? ?? 84 C0 45 0F 45 F4",          7 } };

  // The level starts the ring: call (the player's entity) | ... | call (the player) | xor r8d, r8d |
  //   lea rcx, (all entities) | mov edx, F1200h (the ring) | ... | call (the first of that kind) | ... |
  //     call (its object) | ... | call (the ring's manager) | ... | call [r9+20h] (start)
  patch_site_s site_start { "Ring started",
    "E8 ?? ?? ?? ?? 48 8B C8 48 8B E8 E8 ?? ?? ?? ?? 45 33 C0 48 8D 0D ?? ?? ?? ?? BA 00 12 0F 00 4C 8B F0 "
    "E8 ?? ?? ?? ?? 48 8B C8 48 8B F0 E8 ?? ?? ?? ?? 4C 8B F8 4D 85 F6 0F 84 ?? ?? ?? ?? 48 85 F6 "
    "0F 84 ?? ?? ?? ?? E8 ?? ?? ?? ?? 4D 8B C7 48 8B D5 48 8B C8 4C 8B 08 41 FF 51 20", 0 };

  // ... and sets a script flag for as long as it runs: or dword [flags], 400000h
  patch_site_s site_flag { "Ring's script flag",
    "89 BB E0 00 00 00 81 25 ?? ?? ?? ?? FF FF DF FF 81 0D ?? ?? ?? ?? 00 00 40 00", 16 };

  // The mouse at the start: mov rcx, [DirectInput] | ... | lea r8, [the device] | xor r9d, r9d | lea rdx, [GUID_SysMouse] |
  //   call [rax+18h] (CreateDevice) | test eax, eax | js | mov rcx, [the device] | lea rdx, [its format] | mov rax, [rcx] |
  //     call [rax+58h] (SetDataFormat) | test eax, eax | js (the start failed) | ... | mov rdx, [the window] | mov rax, [rcx] |
  //       call [rax+68h] (SetCooperativeLevel)
  patch_site_s site_mouse { "Mouse at the start",
    "48 8B 0D ?? ?? ?? ?? C7 05 ?? ?? ?? ?? 0A 00 00 00 C7 05 ?? ?? ?? ?? 03 00 00 00 8B 5B 10 "
    "C7 05 ?? ?? ?? ?? 01 00 00 00 48 85 C9 0F 84 ?? ?? ?? ?? 48 8B 01 4C 8D 05 ?? ?? ?? ?? 45 33 C9 "
    "48 8D 15 ?? ?? ?? ?? FF 50 18 85 C0 0F 88 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? 48 8B 01 "
    "FF 50 58 85 C0 0F 88 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? 44 8D 47 0A 48 8B 15 ?? ?? ?? ?? 48 8B 01 FF 50 68", 0 };

  constexpr ptrdiff_t mouse_device = 0x34,
                      mouse_guid   = 0x3E,
                      mouse_none   = 0x4A, // the js, 6 bytes
                      mouse_format = 0x57,
                      mouse_failed = 0x66, // the js, 6 bytes
                      mouse_window = 0x77;

  // ... and as it is read: mov rcx, [the device] | mov rax, [rcx] | call [rax+38h] (Acquire) | test eax, eax | js |
  //   mov dword [acquired], 1 | mov rcx, [the device] | lea r8, (its state) | mov edx, 14h | ... | call [rax+48h]
  patch_site_s site_mouse_read { "Mouse acquired",
    "48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 50 38 85 C0 0F 88 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? 01 00 00 00 "
    "48 8B 0D ?? ?? ?? ?? 4C 8D 45 ?? BA 14 00 00 00 48 8B 01 FF 50 48", 0x15 };

  constexpr uint32_t ring_kind    = 0xF1200;
  constexpr uint32_t flag_ring    = 0x00400000; // The level has the ring running
  constexpr uint32_t flag_resting = 0x40000000; // It rests, for a cutscene

  constexpr uint32_t hangar_lift = 0xF1005; // +5B8h: its kind.  Another object shares its code

  // One change of the game's code
  struct fix_s
  {
    const char* name      = nullptr; // For the log
    bool*       wanted    = nullptr;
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
  fix_s fix_lock [] = {
        { "Lock-on without a target",      &__FAR_FixLockOn      },
        { nullptr,                         &__FAR_FixLockOn      } };
  fix_s fix_mouse   { "No start without a mouse",       &__FAR_FixNoMouse     };
  fix_s fix_nomouse { nullptr,                          &__FAR_FixNoMouse     };

  // The last ones come with fix_hangar's setting
  fix_s fix_angles [_countof (site_angles)];
  fix_s fix_area   [_countof (site_area)];

  sk::ParameterBool* ini_notices = nullptr;
  sk::ParameterBool* ini_hangar  = nullptr;
  sk::ParameterBool* ini_command = nullptr;
  sk::ParameterBool* ini_lock    = nullptr;
  sk::ParameterBool* ini_mouse   = nullptr;

  // The game's own, to set its mouse up again
  struct mouse_s
  {
    IDirectInput8A**          input    = nullptr;
    IDirectInputDevice8A**    device   = nullptr;
    const GUID*               guid     = nullptr;
    const DIDATAFORMAT*       format   = nullptr;
    const HWND*               window   = nullptr;
    volatile uint32_t*        acquired = nullptr;
    ULONGLONG                 since    = 0;       // Not acquired since then, or since FAR last looked
    bool                      waits    = false;   // It said so
  } mouse;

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

  // rcx: the lock-on's target.  Only as it is taken away: the button may be down with no target yet
  void
  EmitLock (emitter_s& e, int32_t locked, int32_t state)
  {
    e.bytes ({ 0x33, 0xC0 });                                         // xor eax, eax
    e.bytes ({ 0x39, 0x01 });                                         // cmp [rcx], eax
    uint8_t* none = e.jcc8 (cc_e);
    e.bytes ({ 0x89, 0x01 });                                         // mov [rcx], eax
    e.bytes ({ 0x89, 0x81 }); e.i32 (locked);                         // mov [rcx+...], eax
    e.bytes ({ 0x89, 0x81 }); e.i32 (state);                          // mov [rcx+...], eax
    e.bind8 (none);
    e.bytes ({ 0xC3 });                                               // ret
  }

  // The ring's angles.  rcx: where they go (x, y, z, 1), rdx: its matrix, the third row its axis
  void
  EmitAngles (emitter_s& e, const uint8_t* game)
  {
    constexpr int32_t half_pi = 0x3FC90FDB, // pi / 2
                      most    = 0x3F666666, // 0.9f
                      one     = 0x3F800000,
                      sign    = INT32_MIN;

    // Not along the world's x axis: some other ring
    e.bytes ({ 0x8B, 0x42, 0x20 });                                   // mov eax, [rdx+20h]
    e.bytes ({ 0x25 }); e.i32 (INT32_MAX);                            // and eax, 7FFFFFFFh
    e.bytes ({ 0x3D }); e.i32 (most);                                 // cmp eax, 0.9f
    e.jcc   (0xC, game);                                              // jl

    // y, the one that counts: atan2 (-m02, |m01|)
    e.bytes ({ 0xD9, 0x42, 0x08, 0xD9, 0xE0 });                       // fld dword [rdx+8] | fchs
    e.bytes ({ 0xD9, 0x42, 0x04, 0xD9, 0xE1 });                       // fld dword [rdx+4] | fabs
    e.bytes ({ 0xD9, 0xF3, 0xD9, 0x59, 0x04 });                       // fpatan | fstp dword [rcx+4]

    // z: a quarter turn, the way m01 says.  x: too, the other way if the axis points down x
    e.bytes ({ 0x8B, 0x42, 0x04 });                                   // mov eax, [rdx+4]
    e.bytes ({ 0x25 }); e.i32 (sign);                                 // and eax, 80000000h
    e.bytes ({ 0x0D }); e.i32 (half_pi);                              // or eax, pi / 2
    e.bytes ({ 0x89, 0x41, 0x08 });                                   // mov [rcx+8], eax
    e.bytes ({ 0x44, 0x8B, 0x42, 0x20 });                             // mov r8d, [rdx+20h]
    e.bytes ({ 0x41, 0x81, 0xE0 }); e.i32 (sign);                     // and r8d, 80000000h
    e.bytes ({ 0x41, 0x33, 0xC0, 0x89, 0x01 });                       // xor eax, r8d | mov [rcx], eax
    e.bytes ({ 0xC7, 0x41, 0x0C }); e.i32 (one);                      // mov dword [rcx+0Ch], 1.0f
    e.bytes ({ 0xC3 });                                               // ret
  }

  // Is the player in the ring's area?  Yes while FAR says so ('go')
  void
  EmitArea (emitter_s& e, const uint8_t* inside, const volatile uint8_t* go)
  {
    e.cmp_byte0 (go);
    e.jcc       (cc_e, inside);
    e.bytes     ({ 0xB0, 0x01, 0xC3 });                               // mov al, 1 | ret
  }

  void
  Align (emitter_s& e)
  {
    while ((reinterpret_cast <uintptr_t> (e.p) & 15) != 0)
      e.bytes ({ 0xCC });
  }

  // The Bunker's ring, looked at after each frame
  struct ring_s
  {
    using entity_pfn  = uint8_t* (*)(void);
    using object_pfn  = uint8_t* (*)(uint8_t* entity);
    using find_pfn    = uint8_t* (*)(void* entities, uint32_t kind, uint8_t* after);
    using start_pfn   = void     (*)(uint8_t* manager, uint8_t* player_entity, uint8_t* ring);
    using stop_pfn    = void     (*)(uint8_t* manager);

    // The game's, all from the place where the level starts it
    entity_pfn         player_entity = nullptr;
    object_pfn         player_object = nullptr;
    void*              entities      = nullptr;
    find_pfn           find          = nullptr;
    object_pfn         ring_object   = nullptr;
    entity_pfn         manager       = nullptr;
    volatile uint32_t* flags         = nullptr;

    volatile uint8_t*  go            = nullptr; // In FAR's code: the player is in its area

    ULONGLONG          since         = 0;       // It stands still, the player up its side
    bool               going         = false;   // ... for long enough: FAR turns it
    bool               restarted     = false;
    bool               told          = false;
  } ring;

  struct ring_look_s
  {
    uint8_t* manager = nullptr;
    uint8_t* entity  = nullptr; // The player's
    uint8_t* player  = nullptr;
    uint8_t* object  = nullptr; // The ring's

    float    along   = 0.0f;    // The player, from the ring's middle: along its axis,
    float    away    = 0.0f;    //   away from the axis,
    float    side    = 0.0f;    //     and how far up the side, in degrees
    float    tilt    = 0.0f;    // The ring's, in degrees

    bool     on      = false;
    bool     follows = false;   // ... the player
    bool     turned  = false;   // ... in this frame
    bool     in_area = false;
    uint32_t held    = 0;       // The last holds: +B0h, +E0h, +E4h, +E5h
  };

  // False if the level has no ring running, or it rests for a cutscene
  bool
  RingLook (ring_look_s& look)
  {
    __try
    {
      if ((*ring.flags & (flag_ring | flag_resting)) != flag_ring)
        return false;

      look.manager = ring.manager       ();
      look.entity  = ring.player_entity ();

      if (look.manager == nullptr || look.entity == nullptr)
        return false;

      look.player = ring.player_object (look.entity);

      uint8_t* entity = ring.find (ring.entities, ring_kind, nullptr);

      if (look.player == nullptr || entity == nullptr)
        return false;

      look.object = ring.ring_object (entity);

      if (look.object == nullptr)
        return false;

      const auto *where  = reinterpret_cast <const float *> (look.player + 0x50),
                 *middle = reinterpret_cast <const float *> (look.object + 0x50),
                 *axis   = reinterpret_cast <const float *> (look.object + 0x30); // Its matrix's third row

      const float x = where [0] - middle [0],
                  y = where [1] - middle [1],
                  z = where [2] - middle [2],
                  a = (x * axis [0] + y * axis [1] + z * axis [2]) * (axis [0] < 0.0f ? -1.0f : 1.0f);

      constexpr float degrees = 57.29578f;

      look.along = a;
      look.away  = sqrtf (std::max (0.0f, x * x + y * y + z * z - a * a));
      look.side  = fabsf (atan2f (z, -y)) * degrees;
      look.tilt  = acosf (std::min (1.0f, fabsf (axis [0]))) * degrees;

      const auto Word =
      [&](ptrdiff_t at) { return *reinterpret_cast <const uint32_t *> (look.manager + at); };

      look.on      =  Word (0x8)   != 0;
      look.follows =  Word (0x10)  == *reinterpret_cast <const uint32_t *> (look.entity + 0x30);
      look.turned  =  Word (0x150) != 0;
      look.in_area =  Word (0xC)   != 0;
      look.held    = (Word (0xB0)  != 0 ? 1 : 0) | (Word (0xE0) != 0 ? 2 : 0) |
                     (look.manager [0xE4] != 0 ? 4 : 0) | (look.manager [0xE5] != 0 ? 8 : 0);

      return true;
    }

    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // As the level does it
  bool
  RingRestart (const ring_look_s& look)
  {
    __try
    {
      const auto* methods = *reinterpret_cast <void* const * const *> (look.manager);

      if (look.on)
        reinterpret_cast <ring_s::stop_pfn> (methods [0x30 / 8]) (look.manager);

      reinterpret_cast <ring_s::start_pfn> (methods [0x20 / 8]) (look.manager, look.entity, look.object);

      return true;
    }

    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  void
  RingWatch (void)
  {
    if (ring.go == nullptr)
      return;

    const auto Rest =
    [](void)
    {
      if (*ring.go != 0)
        *ring.go = 0;

      ring.since     = 0;
      ring.going     = false;
      ring.restarted = false;
      ring.told      = false;
    };

    ring_look_s look;

    if ((! __FAR_FixHangarLifts) || (! RingLook (look)))
      return Rest ();

    // The corridor is 46.4 m from the axis; the rooms and lifts are behind its wall, 7 m along
    const bool corridor =
      look.along > -7.5f && look.along < 1.5f &&
      look.away  > 38.0f && look.away  < 49.0f;

    // Running, the player is up to some 5 degrees ahead of it
    const bool behind =
      corridor && look.side > (ring.going ? 4.0f : 20.0f);

    const ULONGLONG now = GetTickCount64 ();

    if (! behind)
    {
      if (ring.going)
        SK_LOGi0 ( L"The Bunker's corridor is under the player again, after %.1f s",
                     static_cast <double> (now - ring.since) / 1000.0 );

      return Rest ();
    }

    if (ring.since == 0 || (look.turned && (! ring.going)))
      ring.since = now;

    if (now - ring.since < 500)
      return;

    const auto State =
    [&](const wchar_t* what)
    {
      SK_LOGi0 ( L"%ws: %.1f degrees up the side, %.2f m along, %.2f m away; %hs, follows %hs, player %hs its area, "
                 L"%hs, tilt %.2f degrees, held %x",
                   what, look.side, look.along, look.away, look.on ? "on" : "off", look.follows ? "the player" : "someone else",
                         look.in_area ? "in" : "outside", look.turned ? "turning" : "standing", look.tilt, look.held );
    };

    if (! ring.going)
    {
      ring.going = true;
      *ring.go   = 1;

      State (L"The Bunker's corridor stood still with the player up its side, FAR turns it");
    }

    // It turns only in frames in which the player moved: 10 cm since the last
    if (look.on)
      *reinterpret_cast <float *> (look.manager + 0x68) =
      *reinterpret_cast <float *> (look.player  + 0x48) + 0.1f;

    if ((! (look.on && look.follows)) && (! ring.restarted))
    {
      ring.restarted = true;

      SK_LOGi0 (L"The Bunker's corridor %ws", RingRestart (look) ? L"is started again" : L"could not be started again");
    }

    if ((! ring.told) && now - ring.since > 5000)
    {
      ring.told = true;

      State (L"The Bunker's corridor still stands");
    }
  }

  void
  Find (void)
  {
    if (game_state.is2017 ())
      return;

    const bool notices = FindSite (site_notices),
               aboard  = FindSite (site_aboard),
               lock    = FindSite (site_lock) && FindSite (site_unlock),
               hangar  = aboard && FindSite (site_hangar) && FindSite (site_hangar_close) && FindSite (site_hangar_box);

    // The ring's: only with the lifts', which share their setting
    bool angles = hangar,
         watch  = hangar && FindSite (site_start) && FindSite (site_flag);

    for (auto& site : site_angles) angles = angles && FindSite (site);
    for (auto& site : site_area)   watch  = watch  && FindSite (site);

    if (! (notices || aboard || lock))
      return;

    uint8_t* block =
      AllocNear (reinterpret_cast <uintptr_t> (notices ? site_notices.addr : aboard ? site_aboard.addr : site_lock.addr), 4096);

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

    if (lock)
    {
      int32_t target, locked, state;

      memcpy (&target, site_unlock.addr +  3, 4);
      memcpy (&locked, site_unlock.addr +  9, 4);
      memcpy (&state,  site_unlock.addr + 20, 4);

      const uint8_t* entry = e.p;

      EmitLock (e, locked - target, state - target);
      Align    (e);

      for (size_t i = 0; i < _countof (fix_lock); ++i)
        fix_lock [i].Set (site_lock.addr + lock_clear [i], 0xE8, entry, 5);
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
        Align          (e);
      }

      if (angles)
      {
        const uint8_t* entry = e.p;

        EmitAngles (e, CallTarget (site_angles [0].addr));
        Align      (e);

        for (size_t i = 0; i < _countof (site_angles); ++i)
        {
          fix_angles [i].wanted = &__FAR_FixHangarLifts;
          fix_angles [i].Set (site_angles [i].addr, 0xE8, entry, 5);
        }
      }

      if (watch)
      {
        ring.go = block + 4096 - 64;

        const uint8_t* entry = e.p;

        EmitArea (e, CallTarget (site_area [0].addr), ring.go);
        Align    (e);

        for (size_t i = 0; i < _countof (site_area); ++i)
        {
          fix_area [i].wanted = &__FAR_FixHangarLifts;
          fix_area [i].Set (site_area [i].addr, 0xE8, entry, 5);
        }

        uint8_t* start = site_start.addr;

        ring.player_entity = reinterpret_cast <ring_s::entity_pfn> (CallTarget (start));
        ring.player_object = reinterpret_cast <ring_s::object_pfn> (CallTarget (start + 11));
        ring.entities      = DecodeRipTarget (start + 19, 3, 7);
        ring.find          = reinterpret_cast <ring_s::find_pfn>   (CallTarget (start + 34));
        ring.ring_object   = reinterpret_cast <ring_s::object_pfn> (CallTarget (start + 45));
        ring.manager       = reinterpret_cast <ring_s::entity_pfn> (CallTarget (start + 71));
        ring.flags         = reinterpret_cast <volatile uint32_t *> (DecodeRipTarget (site_flag.addr, 2, 10));
      }
    }

    SK_ReleaseAssert (e.p <= block + 4096 - 64);

    FlushInstructionCache (GetCurrentProcess (), block, 4096);
  }

  // Where the game has asked for the mouse's device, the flags say whether it got one.  Without: a stand-in, an object with
  //   IDirectInputDevice8A's 32 methods, which all fail.  Only what the start insists on (SetCooperativeLevel) and what ends
  //     its use (Release) return 0
  void
  EmitNoMouse (emitter_s& e, const void* device, const uint8_t* back)
  {
    constexpr size_t methods   = 32,
                     releases  =  2,
                     cooperate = 13;

    auto* object = reinterpret_cast <const void **> (e.p);
    auto* table  = object + 2;

    e.p = reinterpret_cast <uint8_t *> (table + methods);

    const uint8_t* fails = e.p;
    e.bytes ({ 0xB8 }); e.i32 (E_FAIL);                               // mov eax, E_FAIL
    e.bytes ({ 0xC3 });                                               // ret
    Align (e);

    const uint8_t* works = e.p;
    e.bytes ({ 0x33, 0xC0, 0xC3 });                                   // xor eax, eax | ret
    Align (e);

    object [0] = table;

    for (size_t i = 0; i < methods; ++i)
      table [i] = (i == releases || i == cooperate) ? works : fails;

    fix_nomouse.Set (const_cast <uint8_t *> (back) - 6, 0xE9, e.p, 6);

    e.jcc   (0x9, back);                                              // jns back
    e.bytes ({ 0x48, 0x8D, 0x05 }); e.rip (object);                   // lea rax, [the stand-in]
    e.bytes ({ 0x48, 0x89, 0x05 }); e.rip (device);                   // mov [the device], rax
    e.jmp   (back);
  }

  void
  FindMouse (void)
  {
    if (game_state.is2017 () || ! (FindSite (site_mouse) && FindSite (site_mouse_read)))
      return;

    uint8_t* at = site_mouse.addr;

    mouse.input    = reinterpret_cast <IDirectInput8A **>       (DecodeRipTarget (at,                3, 7));
    mouse.device   = reinterpret_cast <IDirectInputDevice8A **> (DecodeRipTarget (at + mouse_device, 3, 7));
    mouse.guid     = reinterpret_cast <const GUID *>            (DecodeRipTarget (at + mouse_guid,   3, 7));
    mouse.format   = reinterpret_cast <const DIDATAFORMAT *>    (DecodeRipTarget (at + mouse_format, 3, 7));
    mouse.window   = reinterpret_cast <const HWND *>            (DecodeRipTarget (at + mouse_window, 3, 7));
    mouse.acquired = reinterpret_cast <volatile uint32_t *>     (DecodeRipTarget (site_mouse_read.addr, 2, 10));

    // The start goes on, whatever Windows says to the mouse's format
    fix_mouse.length = 6;
    fix_mouse.at     = at + mouse_failed;

    memcpy (fix_mouse.game, fix_mouse.at, 6);
    memset (fix_mouse.ours, 0x90,         6);

    // ... or without a device
    if (uint8_t* block = AllocNear (reinterpret_cast <uintptr_t> (at), 4096))
    {
      emitter_s e { block };

      EmitNoMouse (e, mouse.device, at + mouse_none + 6);

      FlushInstructionCache (GetCurrentProcess (), block, 4096);
    }
  }

  // A mouse connected after the start: the game never gives its device the format again, and one made without a mouse
  //   may not take it even then, nor does the stand-in: a new one in that case
  void
  MouseWatch (void)
  {
    if (mouse.acquired == nullptr || ! __FAR_FixNoMouse)
      return;

    if (*mouse.acquired != 0 || *mouse.input == nullptr || *mouse.device == nullptr)
    {
      mouse.since = 0;
      return;
    }

    const ULONGLONG now = GetTickCount64 ();

    if (mouse.since == 0)
      mouse.since = now;

    if (now - mouse.since < 1000)
      return;

    mouse.since = now;

    if (GetSystemMetrics (SM_CMOUSEBUTTONS) == 0)
    {
      if (! std::exchange (mouse.waits, true))
        SK_LOGi0 (L"No mouse is connected: the game goes on without one");

      return;
    }

    // The format again: taken if the device is fine, and then the game reads it from its next frame on
    if (SUCCEEDED ((*mouse.device)->SetDataFormat (mouse.format)))
    {
      if (std::exchange (mouse.waits, false))
        SK_LOGi0 (L"A mouse is connected now: the game can read it");

      return;
    }

    IDirectInputDevice8A* fresh = nullptr;

    if (FAILED ((*mouse.input)->CreateDevice (*mouse.guid, &fresh, nullptr)) || fresh == nullptr)
      return;

    if (FAILED (fresh->SetDataFormat       (mouse.format)) ||
        FAILED (fresh->SetCooperativeLevel (*mouse.window, DISCL_NONEXCLUSIVE | DISCL_BACKGROUND)))
    {
      fresh->Release ();
      return;
    }

    std::exchange (*mouse.device, fresh)->Release ();

    mouse.waits = false;

    SK_LOGi0 (L"A mouse is connected now: the game's is set up again");
  }

  void
  Install (fix_s& fix)
  {
    if (fix.at == nullptr || fix.installed == *fix.wanted)
      return;

    fix.installed = *fix.wanted;

    WriteCode (fix.at, fix.installed ? fix.ours : fix.game, fix.length);

    if (fix.name != nullptr)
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
  Load (ini_hangar,  __FAR_FixHangarLifts, L"The Bunker's corridor keeps turning under the player",          L"FixBunkerCamera");
  Load (ini_command, __FAR_FixCommandLift, L"The Command Room's lift starts again after the player got off", L"FixCommandRoomLift");
  Load (ini_lock,    __FAR_FixLockOn,      L"A lock-on ends when its target can't be targeted any more",      L"FixLockOnWithoutTarget");
  Load (ini_mouse,   __FAR_FixNoMouse,     L"The game starts without a mouse as well",                       L"FixStartWithoutMouse");

  Find ();

  // Before the game's own start
  FindMouse ();
  Install   (fix_mouse);
  Install   (fix_nomouse);
}

// At the end of each frame, on the render thread: no update runs
void
SK_FAR_BugFixes_EndFrame (void)
{
  Install (fix_notices);
  Install (fix_hangar);
  Install (fix_command);
  Install (fix_mouse);
  Install (fix_nomouse);

  for (auto& fix : fix_lock)   Install (fix);
  for (auto& fix : fix_angles) Install (fix);
  for (auto& fix : fix_area)   Install (fix);

  RingWatch  ();
  MouseWatch ();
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
               "The Bunker's corridor turns under you as you run, but it could stop, and the camera stayed behind: "
               "if your companion got caught in a lift to the hangar as you ran past, or after a ride on the lift to "
               "the server room, which could leave the corridor tilted.\n\n"
               "With the fix a lift stops the corridor only while you are at it yourself, and it no longer tilts. "
               "Should it ever stand still with you far up its side, it is set going again." );

  changed |=
    Checkbox ( "Fix the Command Room Lift Riding Twice", __FAR_FixCommandLift, ini_command, fix_command.at != nullptr,
               "In the Bunker, the lift in the Command Room could go back right after it arrived, if your companion "
               "stepped off and on again.\n\n"
               "With the fix it starts again only once you have stepped off yourself." );

  changed |=
    Checkbox ( "Fix Hacking Finding No Target", __FAR_FixLockOn, ini_lock, fix_lock [0].at != nullptr,
               "If you were locked on to an enemy who then leapt out of reach, as A2 does, the lock-on stayed on "
               "without a target, and 9S could not hack anyone until you tapped the lock-on button again.\n\n"
               "With the fix the lock-on ends, and hacking finds the nearest enemy as usual. Lock on again to "
               "follow the same enemy." );

  changed |=
    Checkbox ( "Fix the Game Not Starting Without a Mouse", __FAR_FixNoMouse, ini_mouse, fix_mouse.at != nullptr,
               "With no mouse connected to the PC the game closed right at its start, without a message.\n\n"
               "With the fix it starts anyway, and a mouse you connect later works as well.\n\n"
               "A change takes effect the next time you start the game." );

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
