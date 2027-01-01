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
// NieR:Automata - Difficulty (part of the FAR plug-in)
//
//   A rebalance of Hard and Very Hard, and Iron Mode.  All of it is off by default, and the game's code
//     is as it was while it is.  For the 2021+ code, addresses from Steam's 2026 build.
//
//   What the game does.  The difficulty (0 Easy to 3 Very Hard) is asked for by one function (exe+9CAAB0) in
//     some 40 places.  The player takes (attack / 2 - defence / 4) x the move's share, less what chips take off
//       (exe+473F70): half of it on Easy, four times on Hard, and all of the most health on Very Hard.  From Hard
//         on, enemies attack from off the screen (exe+589B77) and no longer wait for each other: on Normal, 45
//           frames of 1/60 s (some attacks 90 or 120) go by between two attacks of all of them (exe+811170).
//             And the small flying machines take the player's level while the player flies (exe+631738), so
//               one of their bullets is more than the most health of a level 99 player on Hard.
//
//   Rebalance.  Hard: 2.5 times the damage, at most 40 % of the most health a hit in the flight unit, and
//     enemies, bosses too, are at most 15 levels below the player as they appear.  Very
//     Hard: a difficulty of its own instead of death in one hit: 4 times the damage, at most 70 % a hit; one
//       more enemy closes in, they sidestep more often, enemies, bosses too, are at most 5 levels below the
//         player as they appear, and there are 10 s between two healing items.  Both: nobody ordinary attacks from off the
//           screen, and there is a short pause between two attacks (0.35 s and 0.2 s, more for the attacks with more).
//
//   Iron Mode.  Any damage kills, on any difficulty, the flight stages' big laser too, which takes 40 % otherwise.
//     Off-screen attacks stay off, and the pause is 0.5 s at least.
//
//   How.  The calls of that function in question go to FAR's code instead, which answers from a few numbers that FAR
//     sets at the end of each frame, or does a little more on the way.  FAR's code is in memory near the game's,
//       never freed, and needs nothing from FAR's DLL.  The game's code changes between two frames, and is put back
//         before a reload (SK_PlugIn_RevertCodePatches).
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FARDiffclt"
#endif

#include "patching.h"

namespace
{
  enum : int32_t { easy = 0, normal = 1, hard = 2, very_hard = 3 };

  struct settings_s
  {
    bool  rebalance      = false;
    bool  iron           = false;
    bool  lock_on        = false; // ... on Hard and Very Hard as well

    float hard_damage    = 2.5f,  very_damage = 4.0f;
    int   hard_flight    = 40,    very_limit  = 70;   // % of the most health a hit takes at most
    float hard_pause     = 0.35f, very_pause  = 0.2f; // seconds
    int   hard_levels    = 15,    very_levels = 5;    // Enemies at most this far below the player, -1: as in the game
    float very_healing   = 10.0f;                     // seconds between two healing items, 0: as in the game
  } settings;

  constexpr float iron_pause = 0.5f;

  // FAR.Debug difficulty's: the game's own rules through FAR's code, to count the same things, and a difficulty held
  bool    watch = false;
  int32_t held  = -1;

  // What FAR's code reads and counts, next to it
  struct vars_s
  {
    int32_t damage;       // The difficulty, as the damage asks for it
    int32_t offscreen;    // ... as "may it attack from off the screen?" does
    int32_t pause;        // ... the wait between attacks
    int32_t lock;         // ... the lock-on
    int32_t crowd;        // ... an enemy's place in line
    int32_t chips;        // ... what is different on Very Hard only (the Auto-use Item chip)

    float   pause_scale;  // Of the game's waits
    int32_t closer;       // More places forward
    float   sidestep;     // The chance from Hard on: 0.3
    float   scale;        // Of the damage
    float   limit;        // Of the most health, a hit
    float   limit_flight;
    float   laser;        // Of the most health: 0.4
    int32_t levels;       // Enemies at most this far below the player, -1: as in the game
    int32_t known_level;  // The player's, for when there is none to ask
    int32_t no_healing;   // 1: refuse

    int32_t only_count;   // A hit takes 1 health, whatever it is counted as (FAR.Debug)

    // For FAR
    volatile int32_t hits, last_game, last, worst, total; // Hits taken, the last one before and after, the worst, all
    volatile int32_t held, allowed;                // Asked off the screen: not allowed, allowed
    volatile int32_t attacks;                      // Waits begun: attacks started
    volatile int32_t raised;                       // Enemies brought up to the least level
    volatile int32_t healed, refused;
  };

  vars_s* vars = nullptr;

  const volatile int32_t* difficulty = nullptr; // The game's

  // Each once in every 2021+ executable

  // The damage: call (the difficulty) | sub eax, 1 | je | sub eax, 1 | je | cmp eax, 1 | je
  patch_site_s site_damage [] = {
    { "Difficulty: damage",      "E8 ?? ?? ?? ?? 83 E8 01 0F 84 88 00 00 00 83 E8 01 0F 84 DA 00 00 00 83 F8 01 74 6A", 0 },
    { "Difficulty: one hit",     "85 FF 7E 18 E8 ?? ?? ?? ?? 83 F8 03 75 0E 48 8B 06 48 8B CE FF 90 F0 00 00 00",       4 },
    { "Difficulty: halved",      "74 13 E8 ?? ?? ?? ?? 83 F8 03 74 09 8B C7 99 2B C2 D1 F8",                            2 } };

  // ... and what it is taken off with: movaps xmm2, xmm6 | mov edx, edi | mov rcx, rbx (the player) | call | mov r12d, eax
  patch_site_s site_hit   { "Damage taken",          "0F 28 D6 8B D7 48 8B CB E8 ?? ?? ?? ?? 44 8B E0 89 44 24 30 8D 55 12", 8 };

  // The player flies: cmp dword [rsi+...], 0 | jne | cmp dword [rsi+...], 0 | jne | and [flags], ~1000h
  patch_site_s site_fly   { "Player flies",          "83 BE ?? ?? 01 00 00 75 15 83 BE ?? ?? 01 00 00 75 0C 81 25 ?? ?? ?? ?? FF EF FF FF", 0 };

  // The lock-on: cmove ebx, eax | call | mov edx, [rdi+670h] | cmp eax, 2 | mov eax, esi | mov ecx, esi | cmovge ebx, esi
  patch_site_s site_lock  { "Difficulty: lock-on",   "0F 44 D8 E8 ?? ?? ?? ?? 8B 97 70 06 00 00 83 F8 02 8B C6 8B CE 0F 4D DE", 3 };

  // Off the screen: mov esi, r14d | call | cmp eax, 2 | xorps xmm6, xmm6 | cmovge esi, r14d
  patch_site_s site_off   { "Difficulty: off-screen", "41 8B F6 E8 ?? ?? ?? ?? 83 F8 02 0F 57 F6 41 0F 4D F6", 3 };

  // The sidestep: call | movss xmm0, [0.3] | cmp eax, 2 | jl | movaps xmm6, xmm0
  patch_site_s site_step  { "Difficulty: sidestep",  "E8 ?? ?? ?? ?? F3 0F 10 05 ?? ?? ?? ?? 83 F8 02 7C 03 0F 28 F0 83 BB", 5 };

  // The place in line: call | cmp eax, 2 | jl | add dword [rdi+...], -2
  patch_site_s site_crowd { "Difficulty: crowding",  "E8 ?? ?? ?? ?? 83 F8 02 7C 16 83 87 ?? ?? 00 00 FE", 0 };

  // The waits between attacks: mov dword [rdi+12Ch], 90.0 | call | cmp eax, 2 | jl
  patch_site_s site_wait  { "Difficulty: wait",      "C7 87 2C 01 00 00 00 00 B4 42 E8 ?? ?? ?? ?? 83 F8 02 7C 06", 10 };
  // ... movss [rdi+124h], xmm0 | call | cmp eax, 2 | jl | mov [rdi+124h], rsi
  patch_site_s site_waits { "Difficulty: waits",     "F3 0F 11 87 24 01 00 00 E8 ?? ?? ?? ?? 83 F8 02 7C 07 48 89 B7 24 01 00 00", 8 };

  // An enemy's level set: mov ebp, 1 | mov [rcx+...], edx | mov rdi, rcx | cmp edx, ebp | jge
  patch_site_s site_level { "Enemy level",           "BD 01 00 00 00 89 91 ?? ?? ?? 00 48 8B F9 3B D5 7D 08", 5 };

  // ... and as it appears: mov edx, [r13] (its level) | lea rcx, [rsi+...] (its level table) | call (that level's line) |
  //   mov r15, rax | lea rcx, [rsi+F80h]
  patch_site_s site_born  { "Enemy level at first",  "41 8B 55 00 48 8D 8E ?? ?? 00 00 E8 ?? ?? ?? ?? 4C 8B F8 48 8D 8E 80 0F 00 00", 11 };

  // ... with a small flying machine's just before: call (the player) | test rax, rax | je | mov rdx, [rax] | mov rcx, rax |
  //   call [rdx+2B0h] (the level) | mov [r13], eax | mov edx, [r13]
  patch_site_s site_same  { "Player asked for",      "E8 ?? ?? ?? ?? 48 85 C0 74 10 48 8B 10 48 8B C8 FF 92 B0 02 00 00 41 89 45 00 41 8B 55 00", 0 };

  // ... and the health a script gives it: mov edx, [rdi+...] | mov eax, 100 | test edx, edx | mov rcx, rdi | cmovle edx, ebx
  patch_site_s site_fixed { "Enemy's own health",    "8B 97 ?? ?? ?? 00 B8 64 00 00 00 85 D2 48 8B CF 0F 4E D3", 2 };

  // The flight stages' laser: cvtdq2ps xmm0, xmm0 | mulss xmm0, [0.4] | cvttss2si edx, xmm0 | call | cmp [rbx+10668h], esi
  patch_site_s site_laser { "Flight stage laser",    "0F 5B C0 F3 0F 59 05 ?? ?? ?? ?? F3 0F 2C D0 E8 ?? ?? ?? ?? 39 B3 68 06 01 00", 3 };

  // A healing item used: mulss xmm6, [rsp+30h] | mov r8d, ebx | mov rcx, rdi | movaps xmm1, xmm6 | call (heal) | jmp
  patch_site_s site_heal  { "Healing item used",     "F3 0F 59 74 24 30 44 8B C3 48 8B CF 0F 28 CE E8 ?? ?? ?? ?? E9", 0 };
  // ... and where nothing was used, at the xor: mov eax, 2 | cmp [...], al | cmovne ecx, eax | mov [...], cl | jmp |
  //   xor eax, eax | jmp (the function's end)
  patch_site_s site_none  { "Item not used",         "B8 02 00 00 00 38 05 ?? ?? ?? ?? 0F 45 C8 88 0D ?? ?? ?? ?? E9 ?? ?? ?? ?? 33 C0 E9", 25 };

  struct change_s
  {
    uint8_t* at        = nullptr;
    size_t   length    = 0;
    uint8_t  game [16] = { };
    uint8_t  ours [16] = { };
  };

  std::vector <change_s> changes;
  bool                   installed = false;
  bool                   found     = false;

  struct inis_s
  {
    sk::ParameterBool  *rebalance   = nullptr, *iron       = nullptr, *lock_on    = nullptr;
    sk::ParameterFloat *hard_damage = nullptr, *very_damage = nullptr, *hard_pause = nullptr, *very_pause = nullptr, *very_healing = nullptr;
    sk::ParameterInt   *hard_flight = nullptr, *very_limit  = nullptr, *hard_levels = nullptr, *very_levels = nullptr;
  } ini;

  // The healing items' clock runs while the player has control
  struct healing_s
  {
    double   left    = 0.0;
    LONGLONG last    = 0;
    int32_t  healed  = 0, refused = 0;
    double   shown   = 0.0; // seconds the note still shows
  } healing;

  uint8_t*
  CallTarget (const uint8_t* call)
  {
    int32_t rel;
    memcpy (&rel, call + 1, 4);

    return const_cast <uint8_t *> (call) + 5 + rel;
  }

  void
  Change (uint8_t* at, const uint8_t* ours, size_t length)
  {
    change_s c { at, length };

    memcpy (c.game, at,   length);
    memcpy (c.ours, ours, length);

    changes.push_back (c);
  }

  // A call (or jump, E9h) to FAR's code over 'length' bytes
  void
  Lead (uint8_t* at, uint8_t op, const uint8_t* target, size_t length = 5)
  {
    uint8_t    code [16] = { };
    const auto rel       = static_cast <int32_t> (target - (at + 5));

    memset (code, 0x90, sizeof (code));

    code [0] = op;
    memcpy (&code [1], &rel, 4);

    Change (at, code, length);
  }

  // Another number for an instruction that reads one of the game's: its disp32
  void
  Number (uint8_t* disp, const void* number)
  {
    const auto rel = static_cast <int32_t> (static_cast <const uint8_t *> (number) - (disp + 4));

    Change (disp, reinterpret_cast <const uint8_t *> (&rel), 4);
  }

  // lock inc dword [x]
  void
  Count (emitter_s& e, volatile int32_t* x)
  {
    e.bytes ({ 0xF0, 0xFF, 0x05 }); e.rip (x);
  }

  // mov eax, [answer] | ret
  void
  Answer (emitter_s& e, const int32_t* answer)
  {
    e.bytes ({ 0x8B, 0x05 }); e.rip (answer);
    e.bytes ({ 0xC3 });
  }

  // cmp dword [reg+disp32], imm8.  The register: 1 rcx, 3 rbx, 7 rdi
  void
  Compare (emitter_s& e, uint8_t reg, int32_t disp, uint8_t imm)
  {
    e.bytes ({ 0x83, static_cast <uint8_t> (0xB8 | reg) }); e.i32 (disp); e.bytes ({ imm });
  }

  // Around the damage: rbx is the player.  As a call, everything volatile is free
  void
  EmitHit (emitter_s& e, const uint8_t* damage, int32_t flies, int32_t flies_too)
  {
    e.bytes ({ 0x48, 0x83, 0xEC, 0x28 });                             // sub rsp, 28h
    e.call  (damage);
    e.bytes ({ 0x85, 0xC0 });                                         // test eax, eax
    uint8_t* none = e.jcc32 (cc_le);

    Count   (e, &vars->hits);
    e.bytes ({ 0x89, 0x05 }); e.rip (&vars->last_game);               // mov [last_game], eax
    e.bytes ({ 0xF3, 0x0F, 0x2A, 0xC0 });                             // cvtsi2ss xmm0, eax
    e.bytes ({ 0xF3, 0x0F, 0x59, 0x05 }); e.rip (&vars->scale);       // mulss xmm0, [scale]
    e.bytes ({ 0xF3, 0x0F, 0x11, 0x44, 0x24, 0x20 });                 // movss [rsp+20h], xmm0

    e.bytes ({ 0x48, 0x8B, 0xCB, 0x48, 0x8B, 0x03 });                 // mov rcx, rbx | mov rax, [rbx]
    e.bytes ({ 0xFF, 0x90 }); e.i32 (0xF0);                           // call [rax+F0h] (the most health)
    e.bytes ({ 0xF3, 0x0F, 0x2A, 0xC8 });                             // cvtsi2ss xmm1, eax

    e.bytes ({ 0xF3, 0x0F, 0x10, 0x15 }); e.rip (&vars->limit_flight); // movss xmm2, [limit_flight]
    Compare (e, 3, flies, 0);
    uint8_t* flying = e.jcc8 (cc_ne);
    Compare (e, 3, flies_too, 0);
    uint8_t* flying_too = e.jcc8 (cc_ne);
    e.bytes ({ 0xF3, 0x0F, 0x10, 0x15 }); e.rip (&vars->limit);       // movss xmm2, [limit]
    e.bind8 (flying);
    e.bind8 (flying_too);

    e.bytes ({ 0xF3, 0x0F, 0x59, 0xCA });                             // mulss xmm1, xmm2
    e.bytes ({ 0xF3, 0x0F, 0x10, 0x44, 0x24, 0x20 });                 // movss xmm0, [rsp+20h]
    e.bytes ({ 0xF3, 0x0F, 0x5D, 0xC1 });                             // minss xmm0, xmm1
    e.bytes ({ 0xF3, 0x0F, 0x2C, 0xC0 });                             // cvttss2si eax, xmm0
    e.bytes ({ 0x85, 0xC0 });                                         // test eax, eax
    uint8_t* some = e.jcc8 (cc_g);
    e.bytes ({ 0xB8 }); e.i32 (1);                                    // mov eax, 1
    e.bind8 (some);
    e.bytes ({ 0x89, 0x05 }); e.rip (&vars->last);                    // mov [last], eax
    e.bytes ({ 0x3B, 0x05 }); e.rip (&vars->worst);                   // cmp eax, [worst]
    uint8_t* less = e.jcc8 (cc_le);
    e.bytes ({ 0x89, 0x05 }); e.rip (&vars->worst);                   // mov [worst], eax
    e.bind8  (less);
    e.bytes ({ 0x01, 0x05 }); e.rip (&vars->total);                   // add [total], eax
    e.bytes ({ 0x83, 0x3D }); e.rip (&vars->only_count, 1); e.bytes ({ 0x00 }); // cmp dword [only_count], 0
    uint8_t* counts = e.jcc8 (cc_e);
    e.bytes ({ 0xB8 }); e.i32 (1);                                    // mov eax, 1
    e.bind8  (counts);
    e.bind32 (none);
    e.bytes ({ 0x48, 0x83, 0xC4, 0x28, 0xC3 });                       // add rsp, 28h | ret
  }

  // "May it attack from off the screen?"  rbx is the enemy, +A68h: it is on the screen
  void
  EmitOffScreen (emitter_s& e)
  {
    Compare (e, 3, 0xA68, 0);
    uint8_t* seen = e.jcc8 (cc_ne);
    e.bytes ({ 0x83, 0x3D }); e.rip (&vars->offscreen, 1); e.bytes ({ 0x02 }); // cmp dword [offscreen], 2
    uint8_t* may = e.jcc8 (0xD);                                      // jge
    Count   (e, &vars->held);
    e.bind8 (seen);
    Answer  (e, &vars->offscreen);
    e.bind8 (may);
    Count   (e, &vars->allowed);
    Answer  (e, &vars->offscreen);
  }

  // A wait of 'field' begun: scaled.  rdi is the enemies' manager
  void
  EmitWait (emitter_s& e, int32_t field)
  {
    e.bytes ({ 0xF3, 0x0F, 0x10, 0x05 }); e.rip (&vars->pause_scale); // movss xmm0, [pause_scale]
    e.bytes ({ 0xF3, 0x0F, 0x59, 0x87 }); e.i32 (field);              // mulss xmm0, [rdi+field]
    e.bytes ({ 0xF3, 0x0F, 0x11, 0x87 }); e.i32 (field);              // movss [rdi+field], xmm0
  }

  // The common wait, or the smallest machines' own (+128h) if the function's fifth argument says so
  void
  EmitWaits (emitter_s& e)
  {
    Count   (e, &vars->attacks);
    e.bytes ({ 0x83, 0xBC, 0x24 }); e.i32 (0x98); e.bytes ({ 0x00 }); // cmp dword [rsp+98h], 0
    uint8_t* own = e.jcc8 (cc_ne);
    EmitWait (e, 0x124);
    Answer   (e, &vars->pause);
    e.bind8 (own);
    EmitWait (e, 0x128);
    Answer   (e, &vars->pause);
  }

  // rdi is the enemy; the game takes 2 off after this, down to 0
  void
  EmitCrowd (emitter_s& e, int32_t place)
  {
    e.bytes ({ 0x8B, 0x05 }); e.rip (&vars->closer);                  // mov eax, [closer]
    e.bytes ({ 0x29, 0x87 }); e.i32 (place);                          // sub [rdi+place], eax
    Answer  (e, &vars->crowd);
  }

  // edx is the enemy's level; the enemy: 1 rcx, 6 rsi.  The player's level is asked for as the game does for the
  //   small flying machines, for FAR does not know it during a load, when most enemies are made.  Of what a call
  //     may change only rcx and edx are in use there.  room: what keeps the stack aligned for one
  void
  EmitLevel (emitter_s& e, uint8_t enemy, uint8_t room, int32_t level, int32_t fixed, const uint8_t* player, const uint8_t* next)
  {
    e.bytes ({ 0x83, 0x3D }); e.rip (&vars->levels, 1); e.bytes ({ 0x00 }); // cmp dword [levels], 0
    uint8_t* off = e.jcc32 (0xC);                                     // jl
    e.bytes ({ 0x48, 0x83, 0xEC, room });                             // sub rsp, room
    e.bytes ({ 0x48, 0x89, 0x4C, 0x24, 0x20 });                       // mov [rsp+20h], rcx
    e.bytes ({ 0x89, 0x54, 0x24, 0x28 });                             // mov [rsp+28h], edx
    e.call  (player);
    e.bytes ({ 0x48, 0x85, 0xC0 });                                   // test rax, rax
    uint8_t* nobody = e.jcc8 (cc_e);
    e.bytes ({ 0x48, 0x8B, 0xC8, 0x48, 0x8B, 0x10 });                 // mov rcx, rax | mov rdx, [rax]
    e.bytes ({ 0xFF, 0x92 }); e.i32 (0x2B0);                          // call [rdx+2B0h] (the level)
    e.bytes ({ 0x89, 0x05 }); e.rip (&vars->known_level);             // mov [known_level], eax
    e.bind8 (nobody);
    e.bytes ({ 0x8B, 0x05 }); e.rip (&vars->known_level);             // mov eax, [known_level]
    e.bytes ({ 0x48, 0x8B, 0x4C, 0x24, 0x20 });                       // mov rcx, [rsp+20h]
    e.bytes ({ 0x8B, 0x54, 0x24, 0x28 });                             // mov edx, [rsp+28h]
    e.bytes ({ 0x48, 0x83, 0xC4, room });                             // add rsp, room
    e.bytes ({ 0x2B, 0x05 }); e.rip (&vars->levels);                  // sub eax, [levels]
    e.bytes ({ 0x3B, 0xD0 });                                         // cmp edx, eax
    uint8_t* enough = e.jcc8 (0xD);                                   // jge
    e.bytes ({ 0x44, 0x8B, static_cast <uint8_t> (0x80 | enemy) }); e.i32 (0x5B8); // mov r8d, [enemy+5B8h] (its class)
    e.bytes ({ 0x41, 0x81, 0xE8 }); e.i32 (0x20000);                  // sub r8d, 20000h
    e.bytes ({ 0x41, 0x81, 0xF8 }); e.i32 (0xB000);                   // cmp r8d, B000h: machines, large ones and bosses too
    uint8_t* other = e.jcc8 (0x3);                                    // jae
    Compare (e, enemy, fixed, 0);
    uint8_t* scripted = e.jcc8 (cc_g);
    e.bytes ({ 0x8B, 0xD0 });                                         // mov edx, eax
    Count   (e, &vars->raised);
    e.bind8  (enough);
    e.bind8  (other);
    e.bind8  (scripted);
    e.bind32 (off);
    e.bytes ({ 0x89, static_cast <uint8_t> (0x90 | enemy) }); e.i32 (level); // mov [enemy+level], edx
    e.jmp   (next);
  }

  // In place of the first instruction (6 bytes) of a healing item's use
  void
  EmitHeal (emitter_s& e, const uint8_t* back, const uint8_t* none)
  {
    e.bytes ({ 0x83, 0x3D }); e.rip (&vars->no_healing, 1); e.bytes ({ 0x00 }); // cmp dword [no_healing], 0
    uint8_t* refuse = e.jcc8 (cc_ne);
    Count   (e, &vars->healed);
    e.bytes ({ 0xF3, 0x0F, 0x59, 0x74, 0x24, 0x30 });                 // mulss xmm6, [rsp+30h]
    e.jmp   (back);
    e.bind8 (refuse);
    Count   (e, &vars->refused);
    e.bytes ({ 0x48, 0x8B, 0xB4, 0x24 }); e.i32 (0x98);               // mov rsi, [rsp+98h]
    e.jmp   (none);
  }

  void
  Find (void)
  {
    bool all = true;

    for (auto& site : site_damage)
      all = FindSite (site) && all;

    for (auto* site : { &site_hit, &site_fly, &site_lock, &site_off, &site_step, &site_crowd, &site_wait, &site_waits, &site_level, &site_born, &site_same, &site_fixed,
                        &site_laser, &site_heal, &site_none })
      all = FindSite (*site) && all;

    if (! all)
      return;

    uint8_t* const ask = CallTarget (site_damage [0].addr);

    // mov eax, [the difficulty] | ret
    if (ask [0] != 0x8B || ask [1] != 0x05 || ask [6] != 0xC3)
    {
      SK_LOGi0 (L"The difficulty is not where it should be");
      return;
    }

    for (auto* call : { site_damage [1].addr, site_damage [2].addr, site_lock.addr, site_off.addr, site_step.addr - 5, site_crowd.addr,
                        site_wait.addr, site_waits.addr })
    {
      if (CallTarget (call) != ask)
      {
        SK_LOGi0 (L"Not the difficulty that is asked for @ %p", call);
        return;
      }
    }

    uint8_t* block = AllocNear (reinterpret_cast <uintptr_t> (ask), 4096);

    if (block == nullptr)
      return;

    difficulty = reinterpret_cast <const volatile int32_t *> (DecodeRipTarget (ask, 2, 6));
    vars       = new (block) vars_s { };

    int32_t flies, flies_too, place, level, fixed;

    memcpy (&flies,     site_fly.addr   +  2, 4);
    memcpy (&flies_too, site_fly.addr   + 11, 4);
    memcpy (&place,     site_crowd.addr + 12, 4);
    memcpy (&level,     site_level.addr +  2, 4);
    memcpy (&fixed,     site_fixed.addr,      4);

    emitter_s e { block + 0x100 };

    const auto Begin = [&](void) { e.p = reinterpret_cast <uint8_t *> ((reinterpret_cast <uintptr_t> (e.p) + 15) & ~uintptr_t { 15 }); return e.p; };

    uint8_t* code = Begin ();
    Answer (e, &vars->damage);
    for (const auto& site : site_damage)
      Lead (site.addr, 0xE8, code);

    code = Begin ();
    EmitHit (e, CallTarget (site_hit.addr), flies, flies_too);
    Lead (site_hit.addr, 0xE8, code);

    code = Begin ();
    Answer (e, &vars->lock);
    Lead (site_lock.addr, 0xE8, code);

    code = Begin ();
    EmitOffScreen (e);
    Lead (site_off.addr, 0xE8, code);

    code = Begin ();
    EmitWait (e, 0x12C);
    Answer   (e, &vars->pause);
    Lead (site_wait.addr, 0xE8, code);

    code = Begin ();
    EmitWaits (e);
    Lead (site_waits.addr, 0xE8, code);

    code = Begin ();
    EmitCrowd (e, place);
    Lead (site_crowd.addr, 0xE8, code);

    code = Begin ();
    EmitLevel (e, 1, 0x30, level, fixed, CallTarget (site_same.addr), site_level.addr + 6);
    Lead (site_level.addr, 0xE9, code, 6);

    code = Begin ();
    EmitLevel (e, 6, 0x38, level, fixed, CallTarget (site_same.addr), CallTarget (site_born.addr));
    Lead (site_born.addr, 0xE8, code);

    code = Begin ();
    EmitHeal (e, site_heal.addr + 6, site_none.addr);
    Lead (site_heal.addr, 0xE9, code, 6);

    Number (site_step.addr  + 4, &vars->sidestep);
    Number (site_laser.addr + 4, &vars->laser);

    // Whatever else compares the difficulty with Very Hard: call | cmp eax, 3
    code = Begin ();
    Answer (e, &vars->chips);

    std::vector <uint8_t> bytes, mask;
    int                   others = 0;

    if (ParsePattern ("E8 ?? ?? ?? ?? 83 F8 03", bytes, mask))
    {
      for (uint8_t* at = ScanCode (bytes, mask); at != nullptr; at = ScanCode (bytes, mask, at + 1))
      {
        if (CallTarget (at) != ask || at == site_damage [1].addr || at == site_damage [2].addr)
          continue;

        Lead (at, 0xE8, code);
        ++others;
      }
    }

    SK_ReleaseAssert (e.p < block + 4096);
    FlushInstructionCache (GetCurrentProcess (), block, 4096);

    found = true;

    SK_LOGi0 (L"The difficulty is asked for @ %p; %zu places, %d of them for Very Hard only", ask, changes.size (), others);
  }

  bool
  Active (void)
  {
    return found && (settings.rebalance || settings.iron || watch);
  }

  // The numbers for FAR's code
  void
  Update (void)
  {
    const int32_t now    = *difficulty;
    const bool    better = settings.rebalance && now == hard,
                  worse  = settings.rebalance && now == very_hard;

    vars->damage    = settings.iron ? very_hard : worse ? hard : now;
    vars->offscreen = (better || worse || settings.iron) ? std::min <int32_t> (now, normal) : now;
    vars->lock      = settings.lock_on && settings.rebalance ? std::min <int32_t> (now, normal) : now;
    vars->crowd     = now;
    vars->closer    = worse ? 1 : 0;
    vars->sidestep  = worse ? 0.4f : 0.3f;

    // Easy has rules of its own for the automatic chips, asked for in the same places
    vars->chips     = settings.iron && now != easy ? very_hard : worse && ! settings.iron ? hard : now;

    // Of the game's 45 frames
    float pause = better ? settings.hard_pause : worse ? settings.very_pause : 0.0f;

    if (settings.iron)
      pause = std::max (pause, iron_pause);

    const bool waits = now >= hard && pause > 0.0f;

    vars->pause       = waits ? static_cast <int32_t> (normal) : now;
    vars->pause_scale = waits ? pause * 60.0f / 45.0f : 1.0f;

    // The game's own is four times by then
    constexpr float no_limit = 1.0e6f;

    vars->scale        = settings.iron ? 1.0f : better ? settings.hard_damage / 4.0f : worse ? settings.very_damage / 4.0f : 1.0f;
    vars->limit        = ! settings.iron && worse ? settings.very_limit / 100.0f : no_limit;
    vars->limit_flight = ! settings.iron && worse ? settings.very_limit / 100.0f : ! settings.iron && better ? settings.hard_flight / 100.0f : no_limit;
    vars->laser        = settings.iron ? 1.0f : 0.4f;

    vars->levels = better ? settings.hard_levels : worse ? settings.very_levels : -1;

    if (const int level = SK_FAR_DebugTools_PlayerLevel (); level > 0)
      vars->known_level = level;

    // Healing
    const LONGLONG at   = SK_QueryPerf ().QuadPart;
    const double   step = healing.last != 0 ? static_cast <double> (at - healing.last) / static_cast <double> (SK_PerfFreq) : 0.0;

    healing.last = at;

    if (healing.left > 0.0 && SK_FAR_Game_Player () != nullptr)
      healing.left -= step;

    healing.shown = std::max (0.0, healing.shown - step);

    const bool limited = worse && settings.very_healing > 0.0f;

    if (std::exchange (healing.healed, vars->healed) != vars->healed && limited)
      healing.left = settings.very_healing;

    if (std::exchange (healing.refused, vars->refused) != vars->refused)
      healing.shown = 2.0;

    if (! limited)
      healing.left = 0.0;

    vars->no_healing = healing.left > 0.0 ? 1 : 0;
  }

  void
  Install (void)
  {
    if (! found || installed == Active ())
      return;

    installed = Active ();

    for (const auto& c : changes)
      WriteCode (c.at, installed ? c.ours : c.game, c.length);

    SK_LOGi0 (L"Difficulty: %ws", installed ? L"FAR's rules" : L"as in the game");
  }

  template <typename P, typename T>
  void
  Load (P*& parameter, T& value, const wchar_t* description, const wchar_t* key)
  {
    parameter =
      dynamic_cast <P *> (far_factory->create_parameter <T> (description));

    parameter->register_to_ini (far_prefs, L"FAR.Difficulty", key);

    if (! parameter->load (value))
      parameter->store (value);
  }

  template <typename P, typename T>
  bool
  Checkbox (const char* label, T& value, P* parameter, const char* tooltip)
  {
    const bool changed = ImGui::Checkbox (label, &value);

    if (changed)
      parameter->store (value);

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("%s", tooltip);

    return changed;
  }

  bool
  Slider (const char* label, float& value, sk::ParameterFloat* parameter, float least, float most, const char* format, const char* tooltip)
  {
    if (ImGui::SliderFloat (label, &value, least, most, format))
      value = std::clamp (value, least, most);

    const bool changed = ImGui::IsItemDeactivatedAfterEdit ();

    if (changed)
      parameter->store (value);

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("%s", tooltip);

    return changed;
  }

  bool
  Slider (const char* label, int& value, sk::ParameterInt* parameter, int least, int most, const char* format, const char* tooltip)
  {
    if (ImGui::SliderInt (label, &value, least, most, format))
      value = std::clamp (value, least, most);

    const bool changed = ImGui::IsItemDeactivatedAfterEdit ();

    if (changed)
      parameter->store (value);

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("%s", tooltip);

    return changed;
  }

  void
  Clamp (void)
  {
    settings.hard_damage  = std::clamp (settings.hard_damage,  1.0f, 4.0f);
    settings.very_damage  = std::clamp (settings.very_damage,  1.0f, 8.0f);
    settings.hard_flight  = std::clamp (settings.hard_flight,  10,   100);
    settings.very_limit   = std::clamp (settings.very_limit,   10,   100);
    settings.hard_pause   = std::clamp (settings.hard_pause,   0.0f, 0.75f);
    settings.very_pause   = std::clamp (settings.very_pause,   0.0f, 0.75f);
    settings.hard_levels  = std::clamp (settings.hard_levels,  -1,   98);
    settings.very_levels  = std::clamp (settings.very_levels,  -1,   98);
    settings.very_healing = std::clamp (settings.very_healing, 0.0f, 60.0f);
  }
}

// At FAR's start: the settings, and the places in the game's code
void
SK_FAR_Difficulty_Init (void)
{
  Load (ini.rebalance,    settings.rebalance,    L"Hard and Very Hard follow FAR's rules",                                   L"Rebalance");
  Load (ini.iron,         settings.iron,         L"Any damage kills, on any difficulty",                                     L"IronMode");
  Load (ini.lock_on,      settings.lock_on,      L"Lock-on works on Hard and Very Hard too (Rebalance)",                     L"AllowLockOn");
  Load (ini.hard_damage,  settings.hard_damage,  L"Hard: damage taken, times Normal's (the game: 4)",                        L"HardDamage");
  Load (ini.hard_flight,  settings.hard_flight,  L"Hard: the most a hit takes in the flight unit, % of the most health",     L"HardFlightHitLimit");
  Load (ini.hard_pause,   settings.hard_pause,   L"Hard: seconds between two enemies' attacks (the game: 0)",                L"HardAttackPause");
  Load (ini.hard_levels,  settings.hard_levels,  L"Hard: enemies at most this many levels below the player, -1: off",      L"HardLevelsBelow");
  Load (ini.very_damage,  settings.very_damage,  L"Very Hard: damage taken, times Normal's",                                 L"VeryHardDamage");
  Load (ini.very_limit,   settings.very_limit,   L"Very Hard: the most a hit takes, % of the most health",                   L"VeryHardHitLimit");
  Load (ini.very_pause,   settings.very_pause,   L"Very Hard: seconds between two enemies' attacks (the game: 0)",           L"VeryHardAttackPause");
  Load (ini.very_levels,  settings.very_levels,  L"Very Hard: enemies at most this many levels below the player, -1: off", L"VeryHardLevelsBelow");
  Load (ini.very_healing, settings.very_healing, L"Very Hard: seconds between two healing items, 0: off",                    L"VeryHardHealingPause");

  Clamp ();
  Find  ();
}

// At the end of each frame, on the render thread: no update runs
void
SK_FAR_Difficulty_EndFrame (void)
{
  if (! found)
    return;

  if (held >= 0)
    *const_cast <volatile int32_t *> (difficulty) = held;

  if (Active ())
    Update ();

  Install ();
}

// Over the game, whether or not the control panel is open
void
SK_FAR_Difficulty_DrawNote (void)
{
  if (! installed || healing.shown <= 0.0 || healing.left <= 0.0)
    return;

  const std::string text = std::format ("Healing items: ready in {:.0f} s", std::ceil (healing.left));
  const ImVec2      room = ImGui::GetIO ().DisplaySize,
                    size = ImGui::CalcTextSize (text.c_str ());
  const ImVec2      at   { (room.x - size.x) * 0.5f, room.y * 0.8f };
  auto*             list = ImGui::GetForegroundDrawList ();

  list->AddRectFilled ({ at.x - 12.0f, at.y - 6.0f }, { at.x + size.x + 12.0f, at.y + size.y + 6.0f }, IM_COL32 (20, 20, 18, 190));
  list->AddText       (at, IM_COL32 (218, 212, 187, 255), text.c_str ());
}

// The Difficulty section of FAR's control panel; true if a setting changed
bool
SK_FAR_Difficulty_DrawSettings (void)
{
  if (! ImGui::CollapsingHeader ("Difficulty"))
    return false;

  bool changed = false;

  ImGui::TreePush ("Difficulty");

  if (! found)
    ImGui::TextDisabled ("Not supported by this game version.");

  ImGui::BeginDisabled (! found);

  changed |=
    Checkbox ( "Rebalance Hard and Very Hard", settings.rebalance, ini.rebalance,
               "Hard: less damage, no ordinary enemy attacks from off the screen, there is a short pause between attacks, "
               "and enemies don't fall too far behind your level.\n\n"
               "Very Hard: no longer death in one hit, but enemies that keep up with your level, press harder and "
               "dodge more, and a wait between healing items.\n\n"
               "Easy and Normal stay as they are. Enemies already there keep their level." );

  changed |=
    Checkbox ( "Iron Mode", settings.iron, ini.iron,
               "Any damage kills you, on every difficulty.\n\n"
               "Ordinary enemies don't attack from off the screen, and there is at least half a second between attacks." );

  if (settings.rebalance)
  {
    changed |=
      Checkbox ( "Allow Lock-On", settings.lock_on, ini.lock_on,
                 "The game has no lock-on on Hard and Very Hard. This brings it back." );

    if (ImGui::TreeNode ("Fine-Tuning"))
    {
      ImGui::TextUnformatted ("Hard");

      changed |= Slider ( "Damage Taken##Hard", settings.hard_damage, ini.hard_damage, 1.0f, 4.0f, "x%.1f",
                          "Compared to Normal. The game's own is x4." );
      changed |= Slider ( "Most per Hit While Flying##Hard", settings.hard_flight, ini.hard_flight, 10, 100, "%d %%",
                          "The most of your full health that one hit can take in the flight unit." );
      changed |= Slider ( "Pause Between Attacks##Hard", settings.hard_pause, ini.hard_pause, 0.0f, 0.75f, "%.2f s",
                          "The time between two enemies starting to attack. The game has none on Hard, and 0.75 s on Normal." );
      changed |= Slider ( "Enemies' Levels Below Yours##Hard", settings.hard_levels, ini.hard_levels, -1, 98,
                          settings.hard_levels < 0 ? "As in the Game" : "%d at Most",
                          "Enemies are raised to at least this many levels below you as they appear, bosses included. "
                          "Those whose health the story sets keep their own level." );

      ImGui::Spacing         ();
      ImGui::TextUnformatted ("Very Hard");

      changed |= Slider ( "Damage Taken##VeryHard", settings.very_damage, ini.very_damage, 1.0f, 8.0f, "x%.1f", "Compared to Normal." );
      changed |= Slider ( "Most per Hit##VeryHard", settings.very_limit, ini.very_limit, 10, 100, "%d %%",
                          "The most of your full health that one hit can take. Below 100 % you survive any hit from full health." );
      changed |= Slider ( "Pause Between Attacks##VeryHard", settings.very_pause, ini.very_pause, 0.0f, 0.75f, "%.2f s",
                          "The time between two enemies starting to attack. The game has none on Very Hard, and 0.75 s on Normal." );
      changed |= Slider ( "Enemies' Levels Below Yours##VeryHard", settings.very_levels, ini.very_levels, -1, 98,
                          settings.very_levels < 0 ? "As in the Game" : "%d at Most",
                          "Enemies are raised to at least this many levels below you as they appear, bosses included. "
                          "Those whose health the story sets keep their own level." );
      changed |= Slider ( "Time Between Healing Items##VeryHard", settings.very_healing, ini.very_healing, 0.0f, 60.0f,
                          settings.very_healing <= 0.0f ? "Off" : "%.0f s",
                          "After a healing item, the next one works only after this time. It does not run in menus." );

      ImGui::TreePop ();
    }
  }

  ImGui::EndDisabled ();
  ImGui::TreePop     ();

  return changed;
}

// FAR.Debug difficulty [0-3 (held) | free | rebalance on|off | iron on|off | lockon on|off | watch on|off | safe on|off | reset]: not saved
std::string
SK_FAR_Difficulty_Debug (const std::string& what, const std::string& value)
{
  if (! found)
    return "Difficulty: not supported by this game version";

  const bool on = value == "on";

  if      (what == "rebalance") settings.rebalance = on;
  else if (what == "iron")      settings.iron      = on;
  else if (what == "lockon")    settings.lock_on   = on;
  else if (what == "watch")     watch              = on;
  else if (what == "safe")      vars->only_count   = on ? 1 : 0;
  else if (what == "free")      held               = -1;
  else if (what == "heal")      vars->healed = vars->healed + 1; // As if one had been used
  else if (what == "reset")
    vars->hits = vars->last_game = vars->last = vars->worst = vars->total = vars->held = vars->allowed = vars->attacks = vars->raised = 0;
  else if (what.size () == 1 && what [0] >= '0' && what [0] <= '3')
    *const_cast <volatile int32_t *> (difficulty) = held = what [0] - '0';

  return
    std::format ( "Difficulty: the game's {} (0 Easy .. 3 Very Hard), rebalance {}, Iron Mode {}, FAR's code {}\n"
                  "  asked: damage {}, off-screen {}, pause {} x{:.3f}, lock-on {}, chips {}; damage x{:.3f}, limit {:.2f} / flying {:.2f}, "
                  "sidestep {:.2f}, closer {}, levels below {} of {}, laser {:.2f}\n"
                  "  hits {}, last {} -> {}, worst {}, {} in all{}; off-screen held {} allowed {}, attacks {}, raised {}, healed {}, refused {}, next in {:.1f} s",
                    static_cast <int> (*difficulty), settings.rebalance, settings.iron, installed ? "in" : "out",
                    vars->damage, vars->offscreen, vars->pause, vars->pause_scale, vars->lock, vars->chips, vars->scale, vars->limit, vars->limit_flight,
                    vars->sidestep, vars->closer, vars->levels, vars->known_level, vars->laser,
                    static_cast <int> (vars->hits), static_cast <int> (vars->last_game), static_cast <int> (vars->last), static_cast <int> (vars->worst), static_cast <int> (vars->total),
                    vars->only_count != 0 ? " (1 taken a hit)" : "",
                    static_cast <int> (vars->held), static_cast <int> (vars->allowed), static_cast <int> (vars->attacks), static_cast <int> (vars->raised),
                    static_cast <int> (vars->healed), static_cast <int> (vars->refused), std::max (0.0, healing.left) );
}
