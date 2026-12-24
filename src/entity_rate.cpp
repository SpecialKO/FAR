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
// NieR:Automata - Far Enemy Updates (part of the FAR plug-in)
//
//   The game updates every enemy in the area every frame, however far (in the City Ruins, 61 machines
//     30 to 320 m away, most of the update's 5 ms of CPU a frame).  Each enemy has its own timer
//       ([[obj+610h]], a pooled struct: +8 its time group, +0Ch references, +10h and +14h its own scales,
//         which hit-stop changes, +1Ch the step its methods read, in 60 FPS frames; exe+48f9c0 gives it
//           in seconds).  Each frame the game's timer update (exe+14bff0, Steam's 2026 build) sets each time
//             group's step from the frame's (which the game keeps within 1 to 2 frames; FAR lifts the
//               lower clamp) and the time scales, then jumps to the timer walk (exe+14c090), which sets
//                 each timer's step: its own scales x its group's.
//
//   FAR's jump at the end of the timer update goes to FAR's function, which calls the timer walk and
//     then, for each enemy (type 2, its object ID's high half) far from the players and the camera, and
//       out of the camera's view unless farther still, picks whether it runs this frame.  An enemy that
//         waits gets a step of 0 for the frame and keeps the time it did not run; the frame it runs it
//           gets all of it: 60 / the rate's frames (2 at 30 Hz: the game's own largest step), more only
//             when a hitch comes in between.
//             Enemies start their waits at different points, so they do not all run in the same frame.
//               An enemy near again gets the time it kept at once.  A timer two tracked objects share is
//                 left alone.
//
//   The game sets a timer's step anew whenever it changes one of its scales (exe+14ba20), and enemies
//     do so in their own update each frame (exe+6faba0: hit-stop, slow motion): a step changed only here
//       would be back to one frame's before the enemy used it, and a far enemy would run at half its
//         speed at 60 FPS and at 7% at 430.  So the start of that function goes to a stub that looks the
//           timer up in a table of the frame's kept times: step = step x (0 waits, 1 runs) + the time kept.
//             What reads the world's step instead (FAR's frame-rate fixes) gets the kept time from a
//               value of the thread's own, set around each of the enemy's calls (entity_probe.cpp).
//
//   Only ordinary machines (em0000 to em009f, em0100 and em0106: the ones the game's own enemy tool lists
//     for its areas) that nothing but their own idling moves.  One runs every frame
//       - while it has noticed someone or fights (its alert level, [+5F40h]: 0, 1 suspicious, 2 in battle);
//       - if the game made it a peaceful one ([+598h] bit 80000h: EmBase.changeNPC and the like);
//       - for the rest of its life once a script has given it an order: the level scripts' calls
//         (exe+3e8430 and exe+3e8390: a function by the hash of its name, EmBase.setGoPoint, on an
//           object of the level) and the quest scripts' (exe+31e8e0, mruby) go through FAR's hooks.
//   And all of them run every frame while the scene is not plain play:
//       - a boss is there (the game's own list of those with a health bar, exe+8700d0, or the models of
//         the story's characters and bosses), or a cutscene plays: such scenes are scripted, with
//           enemies far away taking part;
//       - a player flies a flight unit, has had no input for half a second (the game took it away), or
//         the camera is elsewhere, more than 40 m from every player.
//   Orders from before FAR was there (it was loaded, or the setting turned on, in the middle of the
//     game) are not known.  (Up to FAR 2.0.13 only bosses, cutscenes and the distance counted; in
//       2.0.12 only the distance.)
//
//   The entity passes (entity_probe.cpp's stubs, at the calls of each job) skip a waiting enemy's
//     [+50h], [+38h] and [+40h], the passes the game itself skips for an entity it has put to rest
//       ([+680h]); [+60h] and [+58h] still run, with the step of 0.  Everything else that reads the
//         enemy's timer (its effects, its animation) sees the same steps: the enemy runs as if at the
//           rate, as the game would at that frame rate.
//
//   With every enemy from 50 m on (the rule up to FAR 2.0.13), in the City Ruins (looking down from the
//     cliff, 4K, 30 a second, 150 m in view): 38 of 62 enemies far, 31 waiting and 7 running each frame,
//       given 1.8 frames on average; the entities' methods 5.0 -> 2.9 ms of CPU a frame (world queries
//         2.2 -> 1.1), the update 2.66 -> 2.35 ms and the next frame's upload flush 1.71 -> 1.35 ms (a
//           waiting enemy uploads nothing), 170 -> ~180 FPS, where the GPU holds it.  Each pass still
//             waits for its longest call.  With today's rule, elsewhere in the City Ruins at 60 FPS: 16 of
//               59 enemies at the rate (33 from 50 m on), world queries 273 -> 234 a frame (193).
//
//   FAR.FarEnemyRate ([FAR.FrameRate] FarEnemyUpdateRate): updates a second, 0 = every frame (the
//     game's), 10 to 60; the control panel's checkbox sets 30 (FAR's default) or 0.
//       FAR.Debug farrate [<hz>|off|reset|all [<near m> [<in view m>]]]: the rate for this session (as
//         FAR.FarEnemyRate), the distances; all: whatever the enemy and the scene, as a test, and back;
//           none: the counts.  farrate list: each enemy and why it runs every frame or not, and the
//             scripts' orders so far, to logs\far_farrate.txt.
//
//   The decisions are made on the thread that runs the timer update, before the update's passes; the
//     passes read them from one of three tables, the newest one published.  The jump's 4-byte offset
//       changes in one atomic store at the end of a frame.  2021+ code only (Steam's and the Store's
//         2026 builds have the timer update).
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Rate"
#endif

#include "patching.h"

#include <intrin.h>

#include <atomic>
#include <format>
#include <unordered_map>

bool SK_FAR_Game_FindCamera (void);                          // debug_tools.cpp
bool SK_FAR_Game_Camera     (float cam [3], float look [3]); // debug_tools.cpp
bool SK_FAR_Game_InputTaken (void);                          // input.cpp

int __FAR_FarEnemyRate = far_framerate_defaults.far_enemy_rate; // FAR.FarEnemyRate

namespace
{
  // The end of the timer update: the last time group's step, then the jump to the timer walk
  constexpr const char* jump_pattern = "F3 0F 59 91 9C 00 00 00 F3 0F 11 91 A4 00 00 00 E9 ?? ?? ?? ??";
  constexpr ptrdiff_t   jump_offset  = 16;

  // The timer walk's start (rcx: the timer manager)
  constexpr const char* walk_pattern = "40 53 48 83 EC 10 4C 8B C1 45 33 D2 0F 1F 40 00 4D 8B 48 40";

  // The function that sets a timer's step anew: mov rdx,[rcx] | test rdx,rdx | je (its end), then
  //   the rest, which keeps the timer in rdx and uses rax, rcx, xmm0 and xmm1 (no calls)
  constexpr const char* anew_pattern = "48 8B 11 48 85 D2 74 4D 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 41 48 63 42 08";

  // Does an enemy (its object ID) get the boss's health bar?  No calls
  constexpr const char* boss_pattern = "33 D2 81 F9 00 52 02 00 0F 87 ?? ?? ?? ?? 0F 84 ?? ?? ?? ?? 81 F9 74 10 02 00";

  // An enemy's "noticed someone" (every enemy class has it at [+330h] of its method table), which ends
  //   with the alert level: mov dword [rbx+5F40h],2
  constexpr const char* alert_pattern = "40 53 48 83 EC 20 83 B9 ?? ?? ?? ?? 00 48 8B D9 75 ?? 83 B9 ?? ?? ?? ?? 00 75 ?? 83 B9 ?? ?? ?? ?? 00 75 ?? 84 D2 74";
  constexpr ptrdiff_t   alert_offset  = 0x56;

  // The level scripts' calls of a function of an object: (call, name's hash, arguments), (call, result,
  //   name's hash, arguments); the object's ID in its level is at [call+8]
  constexpr const char* order_pattern  = "40 53 48 83 EC 50 48 C7 44 24 20 FE FF FF FF 4C 8B C9 C7 44 24 78 FF FF FF FF 48 8B 0D";
  constexpr const char* order2_pattern = "40 53 48 83 EC 50 48 C7 44 24 20 FE FF FF FF 4C 8B DA 4C 8B D1 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 ?? 44 39 41 08";

  // The quest scripts' (mruby): (result, name, type, object, arguments' count, arguments, mruby)
  constexpr const char* ruby_pattern   = "40 53 56 57 48 81 EC 90 03 00 00 48 C7 44 24 60 FE FF FF FF 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 88 03 00 00 49 8B F1 48 8B F9 48 8B 02 33 DB";

  // From an object's ID in its level to the object: one copy of the code per class (27), which all begin
  //   with the same two calls: the level's class by its ID, and its converter to an entity
  constexpr const char* find_pattern   = "40 53 48 83 EC 40 48 8B 01 33 DB 48 89 74 24 50 48 8B F1 48 85 C0 75 04 8B CB EB 0B 48 8B 40 10 48 8B 48 08 8B 49 10 48 89 7C 24 58 E8 ?? ?? ?? ?? 48 85 C0 74 0D 48 8B C8 E8";
  constexpr ptrdiff_t   find_class     = 45; // the calls' offsets
  constexpr ptrdiff_t   find_converter = 58;

  // The entity's offsets (cObj): position, timer holder (the entity's own record, whose first pointer is
  //   the timer), object ID (type in the high half)
  constexpr ptrdiff_t obj_pos    = 0x50;
  constexpr ptrdiff_t obj_timer  = 0x610;
  constexpr ptrdiff_t obj_id     = 0x5B8;

  // The record's: the entity's handle
  constexpr ptrdiff_t rec_handle = 0x30;

  // An enemy's: flags, the alert level
  constexpr ptrdiff_t  obj_flags = 0x598;
  constexpr uint32_t   flag_npc  = 0x80000;
  constexpr ptrdiff_t  obj_alert = 0x5F40;
  constexpr size_t     vt_alert  = 0x330 / 8;

  // A player's: the handle of the flight unit it flies (0: none).  Its class by one of its methods:
  //   mov eax,[rcx+10B64h] | ret
  constexpr ptrdiff_t  player_unit        = 0x15B64;
  constexpr size_t     vt_player          = 0x350 / 8;
  constexpr uint8_t    player_method [7]  = { 0x8B, 0x81, 0x64, 0x0B, 0x01, 0x00, 0xC3 };

  // The timer's
  constexpr ptrdiff_t timer_refs = 0x0C;
  constexpr ptrdiff_t timer_step = 0x1C;

  using walk_pfn = void (*) (void* mgr);
  using boss_pfn = int  (*) (uint32_t objid);

  using order_pfn     = int      (*) (void* call, uint32_t id, void* args);
  using order2_pfn    = int      (*) (void* call, void* result, uint32_t id, void* args);
  using ruby_pfn      = uint64_t (*) (void* result, void* const* name, void* type, void* obj, int argc, void* argv, void* mrb);
  using class_pfn     = void*    (*) (uint32_t id);
  using converter_pfn = void*    (*) (void* cls);

  order_pfn  Order_Original  = nullptr;
  order2_pfn Order2_Original = nullptr;
  ruby_pfn   Ruby_Original   = nullptr;

  struct
  {
    bool     searched  = false;
    bool     found     = false;
    bool     installed = false;
    uint8_t* jump      = nullptr; // the E9 at the end of the timer update
    int32_t  game_rel  = 0;
    int32_t  far_rel   = 0;
    walk_pfn walk      = nullptr;
    uint8_t* code      = nullptr;
    uint8_t* anew      = nullptr; // the function that sets a timer's step anew
    LONG64   anew_game = 0;       // its first 8 bytes: the game's, and FAR's jump
    LONG64   anew_far  = 0;
    void* volatile* kept = nullptr; // the stub's table (kept_s), in its code's page
    boss_pfn boss      = nullptr;
    const void*   noticed   = nullptr; // an enemy's "noticed someone"
    class_pfn     cls       = nullptr;
    converter_pfn converter = nullptr;
    uint8_t*      order     = nullptr;
    uint8_t*      order2    = nullptr;
    uint8_t*      ruby      = nullptr;
    bool          hooked    = false;   // the scripts' calls go through FAR
  } site;

  // Settings (the render thread and the console's thread write, the timer update's reads)
  std::atomic <int>   rate_hz   { 0 };      // 0: off (the setting, as of the last frame's end)
  std::atomic <float> near_m    { 100.0f }; // nearer to a player or the camera: every frame
  std::atomic <float> view_m    { 150.0f }; // in the camera's view and nearer: every frame
  constexpr float     view_cos  = 0.342f;   // the view: within 70 degrees of where the camera looks
  constexpr float     camera_m  = 40.0f;    // the camera farther from every player: not plain play
  std::atomic <bool>  everyone  { false };  // FAR.Debug farrate all: whatever the enemy and the scene (a test)

  // Why an enemy runs every frame
  enum class why_e : uint8_t { capped, is_near, model, alert, npc, ordered, timer, held, count };

  constexpr const char* why_names [] =
    { "capped", "near or in view", "not an ordinary machine", "alert", "peaceful", "ordered by a script", "its timer", "held" };

  static_assert (std::size (why_names) == static_cast <size_t> (why_e::count));

  // Why none waits
  enum class held_e : uint8_t { no, boss, scene, flight, input, camera, blind };

  // The tracked objects: enemies and players (their positions), by the timer update's thread only;
  //   the passes write seen
  struct ent_s
  {
    const uint8_t*    obj    = nullptr;
    uint8_t*          timer  = nullptr;
    uint32_t          objid  = 0;
    volatile uint32_t seen   = 0;     // the decision's number in the table the passes last found it in
    float             acc    = 0.0f;  // the time it has not run yet (60 FPS frames)
    float             world  = 0.0f;  // the same in the world's time, for FAR's frame-rate fixes
    float             extra  = 0.0f;  // the world's time it makes up for this frame
    float             wait   = 0.0f;  // how much to gather before it runs
    bool              player = false;
    bool              slow   = false; // far, at the rate
    bool              skip   = false; // waits this frame
    bool              used   = false;
    bool              enemy  = false; // of the enemies' classes
    bool              flies  = false; // a player in a flight unit
    uint32_t          handle = 0;
    why_e             why    = why_e::held;
  };

  constexpr uint32_t ent_cap = 2048;

  ent_s                                   ents [ent_cap];
  std::unordered_map <const void*, uint32_t> ent_index;

  // Tables the passes look objects up in (open addressing by the object's address)
  struct slot_s
  {
    const void* obj;
    uint16_t    idx;
    uint8_t     skip;
    uint8_t     pad;
    float       extra;  // the world's time its calls make up for, besides the frame's
  };

  constexpr uint32_t slot_cap = 4096;

  struct table_s
  {
    uint32_t seq;
    slot_s   slots [slot_cap];
  };

  table_s                 tables [3];
  uint32_t                table_next = 0;
  std::atomic <table_s *> live       { nullptr };
  uint32_t                seq        = 1;

  uint32_t
  Hash (const void* p)
  {
    const uint64_t x = (reinterpret_cast <uintptr_t> (p) >> 4) * 0x9E3779B97F4A7C15ull;

    return static_cast <uint32_t> (x >> 52); // 12 bits: slot_cap
  }

  // This frame's kept times by timer, for the stub at the function that sets a step anew: open
  //   addressing without a wrap, the last entry always empty.  step = step x runs + extra
  struct kept_s
  {
    const void* timer;
    float       extra;
    float       runs;   // 0: waits
  };

  constexpr uint32_t kept_cap   = 1024; // 10 bits of the hash
  constexpr uint32_t kept_spare = 32;

  static_assert (sizeof (kept_s) == 16);

  kept_s   kept_tables [3][kept_cap + kept_spare + 1];
  uint32_t kept_next = 0;

  // As the stub: imul eax,edx,9E3779B1h | shr eax,22
  uint32_t
  KeptHash (const void* timer)
  {
    return (static_cast <uint32_t> (reinterpret_cast <uintptr_t> (timer)) * 0x9E3779B1u) >> 22;
  }

  // The timer's entry, or a new one; nullptr: full there
  kept_s*
  KeptEntry (kept_s* table, const void* timer)
  {
    for (kept_s *k = table + KeptHash (timer), *end = table + kept_cap + kept_spare; k < end; ++k)
    {
      if (k->timer == nullptr || k->timer == timer)
      {
        *k = { timer, 0.0f, 1.0f };
        return k;
      }
    }

    return nullptr;
  }

  // Which enemies may wait: only the ordinary machines.  While a boss is there no enemy does
  enum class kind_e { regular, special, boss };

  kind_e
  Kind (uint32_t objid)
  {
    const uint32_t model = objid & 0xFFFF;

    // em1000 to em104f and em1080 to em1fff: the story's characters (the soldiers are em1050 to em107f).
    //   em3000 to em3003, em4000 to em6fff and em8000 to em8fff: its bosses and their parts, also those
    //     without the health bar (the Kaiju of the Flooded City, em4010)
    if ( (model >= 0x1000 && model < 0x1050) || (model >= 0x1080 && model < 0x2000) ||
         (model >= 0x3000 && model < 0x3004) || (model >= 0x4000 && model < 0x7000) ||
         (model >= 0x8000 && model < 0x9000) )
      return kind_e::boss;

    if (site.boss != nullptr && site.boss (objid) != 0)
      return kind_e::boss;

    return model < 0x00A0 || model == 0x0100 || model == 0x0106 ? kind_e::regular : kind_e::special;
  }

  // Why no enemy waits, as of the last decision, with a boss's object ID or a cutscene's number
  std::atomic <held_e>   held_why { held_e::no };
  std::atomic <uint32_t> held_id  { 0 };

  std::string
  HeldText (held_e why, uint32_t id)
  {
    switch (why)
    {
      case held_e::boss:   return std::format ("em{:04x} is there", id & 0xFFFF);
      case held_e::scene:  return std::format ("a cutscene plays (ev{:04x})", id & 0xFFFF);
      case held_e::flight: return "a player flies a flight unit";
      case held_e::input:  return "the player has no input";
      case held_e::camera: return "the camera is away from the players";
      case held_e::blind:  return "no player or camera seen";
      default:             return { };
    }
  }

  //////////////////////////////////////////////////////////////////////////////
  // The scripts' orders (the scripts' threads put them in, the timer update's takes them out)
  //////////////////////////////////////////////////////////////////////////////
  struct order_s
  {
    uint32_t    handle = 0;       // the entity's, or
    const void* obj    = nullptr; //   the object itself (the quest scripts')
    uint32_t    id     = 0;       // the name's hash
    uint32_t    until  = 0;       // an object not tracked yet: the decision to give up at
  };

  SRWLOCK                                orders_lock = SRWLOCK_INIT;
  std::unordered_map <uint64_t, order_s> orders_in; // by the handle or the object

  // What the scripts called, for farrate list: by the name's hash, with the quest scripts' names
  struct called_s
  {
    char     name [48] = { };
    uint64_t calls     = 0;
    uint64_t orders    = 0; // of those: on an entity (the quest scripts': on any object), and no question
  };

  std::unordered_map <uint32_t, called_s> called;

  // The timer update's thread only: who has had an order (by handle), and when
  struct had_order_s
  {
    uint32_t id;
    uint32_t seq;
  };

  std::unordered_map <uint32_t, had_order_s> ordered;
  std::vector <order_s>                      orders_kept; // for objects not tracked yet

  // A script's call: an order if it is on something
  void
  PutOrder (const order_s& order, const char* name = nullptr)
  {
    AcquireSRWLockExclusive (&orders_lock);

    const bool is_order = order.handle != 0 || order.obj != nullptr;

    if (is_order && orders_in.size () < 4096)
      orders_in.try_emplace (order.handle != 0 ? order.handle : reinterpret_cast <uintptr_t> (order.obj), order);

    if (called.size () < 2048 || called.contains (order.id))
    {
      called_s& n = called [order.id];

      n.calls  += 1;
      n.orders += is_order ? 1 : 0;

      if (name != nullptr && n.name [0] == '\0')
        strncpy_s (n.name, name, _TRUNCATE);
    }

    ReleaseSRWLockExclusive (&orders_lock);
  }

  // The handle of the entity with this ID in its level (a script's call: level, ID), 0: not an entity.
  //   As the game's own (exe+5db0c0)
  uint32_t
  EntityOf (void* const* puid)
  {
    __try
    {
      uint8_t* level = static_cast <uint8_t *> (puid [0]);

      if (level == nullptr)
        return 0;

      const uint8_t* info = *reinterpret_cast <uint8_t * const *> (level + 0x10);
      const uint8_t* base = *reinterpret_cast <uint8_t * const *> (info  + 0x08);

      void* cls       = site.cls (*reinterpret_cast <const uint32_t *> (base + 0x10));
      void* converter = cls != nullptr ? site.converter (cls) : nullptr;

      if (converter == nullptr)
        return 0;

      using get_pfn = void* (*) (void* self, uint32_t id);
      using to_pfn  = void* (*) (void* self, void* obj);

      void* obj = (*reinterpret_cast <get_pfn **> (level)) [0x38 / 8] (level, *reinterpret_cast <const uint32_t *> (puid + 1));

      if (obj == nullptr)
        return 0;

      const uint8_t* rec = static_cast <const uint8_t *> ((*reinterpret_cast <to_pfn **> (converter)) [0x28 / 8] (converter, obj));

      return rec != nullptr ? *reinterpret_cast <const uint32_t *> (rec + rec_handle) : 0;
    }

    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 0;
    }
  }

  int
  SK_FAR_EntityRate_Order (void* call, uint32_t id, void* args)
  {
    PutOrder ({ EntityOf (static_cast <void * const *> (call) + 1), nullptr, id });

    return Order_Original (call, id, args);
  }

  int
  SK_FAR_EntityRate_Order2 (void* call, void* result, uint32_t id, void* args)
  {
    PutOrder ({ EntityOf (static_cast <void * const *> (call) + 1), nullptr, id });

    return Order2_Original (call, result, id, args);
  }

  // A name of the quest scripts: its hash, and its text
  uint32_t
  RubyName (void* const* name, char (&text) [48])
  {
    __try
    {
      const uint8_t* str = name != nullptr ? static_cast <const uint8_t *> (name [0]) : nullptr;

      if (str == nullptr)
        return 0;

      if (const char* s = *reinterpret_cast <const char * const *> (str + 0x28); s != nullptr)
        strncpy_s (text, s, _TRUNCATE);

      return *reinterpret_cast <const uint32_t *> (str + 0x20);
    }

    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      text [0] = '\0';
      return 0;
    }
  }

  uint64_t
  SK_FAR_EntityRate_Ruby (void* result, void* const* name, void* type, void* obj, int argc, void* argv, void* mrb)
  {
    char           text [48] = { };
    const uint32_t id        = RubyName (name, text);

    // Questions are no orders: get..., is...
    const bool question = (strncmp (text, "get", 3) == 0) || (strncmp (text, "is", 2) == 0);

    PutOrder ({ 0, question ? nullptr : obj, id }, text);

    return Ruby_Original (result, name, type, obj, argc, argv, mrb);
  }

  // The new orders to the entities they are for (the timer update's thread)
  void
  TakeOrders (void)
  {
    static std::unordered_map <uint64_t, order_s> in;
    in.clear ();

    AcquireSRWLockExclusive (&orders_lock);
    in.swap (orders_in);
    ReleaseSRWLockExclusive (&orders_lock);

    for (auto& [key, o] : in)
    {
      o.until = seq + 120;
      orders_kept.push_back (o);
    }

    std::erase_if (orders_kept, [](const order_s& o)
    {
      uint32_t handle = o.handle;

      // The object, once the passes have met it (a quest script's is not always an entity)
      if (handle == 0)
      {
        const auto it = ent_index.find (o.obj);

        if (it == ent_index.end ())
          return static_cast <int32_t> (seq - o.until) > 0;

        handle = ents [it->second].handle;
      }

      if (handle != 0)
        ordered.try_emplace (handle, had_order_s { o.id, seq }).first->second.seq = seq;

      return true;
    });

    // A handle comes back only after a great many objects: the oldest go when there are many
    if (ordered.size () > 8192)
      std::erase_if (ordered, [](const auto& o) { return seq - o.second.seq > 30000; });
  }

  // An object's own fraction in [0, 1): where in the rate's period it first runs
  float
  Frac (const void* p)
  {
    const uint64_t x = (reinterpret_cast <uintptr_t> (p) >> 4) * 0xD6E8FEB86659FD93ull;

    return static_cast <float> (x >> 40) / 16777216.0f;
  }

  // Objects the passes met that no table has (type 1 or 2, from the [+40h] pass)
  constexpr uint32_t                 pend_cap = 1024;
  const uint8_t*                     pend [pend_cap];
  std::atomic <uint32_t>             pend_n { 0 };

  // Counts by thread (each thread's own slot but for the rare two whose IDs share one): plain adds
  struct alignas (64) counts_s
  {
    uint64_t calls40; // [+40h] calls
    uint64_t skipped; // calls skipped
    uint64_t pad [6];
  };

  counts_s counts [1024] = { };

  counts_s&
  Counts (void)
  {
    return counts [(__readgsdword (0x48) >> 2) & 1023]; // the TEB's thread ID
  }

  // The timer update's counts (its thread writes, the console reads)
  struct
  {
    uint64_t decisions = 0;
    uint64_t tracked   = 0; // enemies with a timer, summed over the decisions
    uint64_t slow      = 0;
    uint64_t waiting   = 0;
    uint64_t runs      = 0; // slow enemies' runs
    double   given     = 0.0;
    float    given_max = 0.0f;
    uint64_t shared    = 0; // enemies left alone: a timer shared
    uint64_t dropped   = 0; // objects the passes no longer met
    uint64_t changed   = 0; // objects whose ID or timer changed
    uint64_t players   = 0;
    uint64_t no_camera = 0;
    uint64_t held      = 0; // decisions in a scene where none waits
    uint64_t why [static_cast <size_t> (why_e::count)] = { };
    uint64_t calls40   = 0; // [+40h] calls between decisions, as of the last reset
  } stats;

  std::atomic <bool> failed { false };
  bool               drained = true; // off, and every enemy has had its time back

  // What an object is by its classes' methods (one of the enemies', a player), and its handle
  void
  Identify (ent_s& e, const uint8_t* holder)
  {
    const void* const* vt = *reinterpret_cast <const void* const* const *> (e.obj);

    e.player = (e.objid >> 16) == 1;
    e.enemy  = (e.objid >> 16) == 2 && vt [vt_alert] == site.noticed;
    e.handle = holder != nullptr ? *reinterpret_cast <const uint32_t *> (holder + rec_handle) : 0;
  }

  // Does a player fly a flight unit
  bool
  Flies (const uint8_t* obj)
  {
    const void* const* vt = *reinterpret_cast <const void* const* const *> (obj);

    return memcmp (vt [vt_player], player_method, sizeof (player_method)) == 0 &&
           *reinterpret_cast <const uint32_t *> (obj + player_unit) != 0;
  }

  // Why an enemy runs every frame whatever its distance (capped: it may wait)
  why_e
  Why (const ent_s& e, kind_e kind)
  {
    if (kind != kind_e::regular || ! e.enemy || e.handle == 0)
      return why_e::model;

    if (*reinterpret_cast <const uint32_t *> (e.obj + obj_alert) != 0)
      return why_e::alert;

    if ((*reinterpret_cast <const uint32_t *> (e.obj + obj_flags) & flag_npc) != 0)
      return why_e::npc;

    if (const auto it = ordered.find (e.handle); it != ordered.end ())
    {
      it->second.seq = seq;
      return why_e::ordered;
    }

    return why_e::capped;
  }

  // farrate list: what the last decision saw
  std::atomic <int> list_state { 0 }; // 1: wanted, 2: there
  std::string       list_text;

  void
  List (const float players [8][3], int np_pos, const float cam [3], bool have_cam, bool flies, held_e why, uint32_t id)
  {
    auto distance = [](const float* a, const float* b)
    {
      const float dx = a [0] - b [0], dy = a [1] - b [1], dz = a [2] - b [2];
      return sqrtf (dx * dx + dy * dy + dz * dz);
    };

    float away = -1.0f;

    for (int i = 0; i < np_pos && have_cam; ++i)
      away = i == 0 ? distance (cam, players [i]) : std::min (away, distance (cam, players [i]));

    std::string& out = list_text;

    out = std::format ("Far Enemy Updates: near {:.0f} m, in view {:.0f} m{}\n"
                       "{} players, {}flying, {}, the camera {:.1f} m from the nearest, cutscene {:x}\n\n"
                       "handle    ID     from a player   the camera   at (x, y, z)                   alert  flags      now\n",
                         near_m.load (), view_m.load (), why != held_e::no ? ", held: " + HeldText (why, id) : std::string (),
                         np_pos, flies ? "" : "not ", SK_FAR_Game_InputTaken () ? "no input" : "with input", away,
                         SK_FAR_Game_CutscenePlaying ());

    for (const auto& e : ents)
    {
      if (! e.used || (e.objid >> 16) != 2 || e.timer == nullptr)
        continue;

      const float* p = reinterpret_cast <const float *> (e.obj + obj_pos);
      float        d = 99999.0f;

      for (int i = 0; i < np_pos; ++i)
        d = std::min (d, distance (p, players [i]));

      const auto it = ordered.find (e.handle);

      out += std::format ("{:08x}  {:05x}  {:11.1f} m  {:9.1f} m   {:8.1f} {:8.1f} {:8.1f}    {:5}  {:08x}  {}{}{}\n",
                            e.handle, e.objid, d, have_cam ? distance (p, cam) : -1.0f, p [0], p [1], p [2],
                            e.enemy ? *reinterpret_cast <const uint32_t *> (e.obj + obj_alert) : 0u,
                            e.enemy ? *reinterpret_cast <const uint32_t *> (e.obj + obj_flags) : 0u,
                            why_names [static_cast <size_t> (e.why)], e.skip ? ", waits" : "",
                            it != ordered.end () ? std::format (", order {:08x}", it->second.id) : std::string ());
    }

    out += std::format ("\n{} entities with an order so far.  The scripts' calls by name: times, as orders to an object\n", ordered.size ());

    AcquireSRWLockShared (&orders_lock);

    for (const auto& [hash, n] : called)
      out += std::format ("  {:08x} {}: {}, {}\n", hash, n.name [0] != '\0' ? n.name : "(a level script's)", n.calls, n.orders);

    ReleaseSRWLockShared (&orders_lock);
  }

  //////////////////////////////////////////////////////////////////////////////
  // The decisions (the timer update's thread, before the update's passes)
  //////////////////////////////////////////////////////////////////////////////
  void
  Decide (int hz)
  {
    const table_s* prev     = live.load (std::memory_order_relaxed);
    const uint32_t prev_seq = prev != nullptr ? prev->seq : 0;

    ++seq;

    // New objects
    const uint32_t np = std::min (pend_n.exchange (0), pend_cap);

    for (uint32_t i = 0; i < np; ++i)
    {
      const uint8_t* obj = pend [i];

      if (obj == nullptr || ent_index.contains (obj))
        continue;

      uint32_t k = 0;

      while (k < ent_cap && ents [k].used)
        ++k;

      if (k == ent_cap)
        break;

      const uint32_t id     = *reinterpret_cast <const uint32_t *> (obj + obj_id);
      const uint8_t* holder = *reinterpret_cast <uint8_t * const *> (obj + obj_timer);

      ent_s& e = ents [k];
      e        = { };
      e.obj    = obj;
      e.objid  = id;
      e.timer  = holder != nullptr ? *reinterpret_cast <uint8_t * const *> (holder) : nullptr;
      e.seen   = prev_seq;
      e.used   = true;

      Identify (e, holder);

      ent_index [obj] = k;
    }

    TakeOrders ();

    // The players' places and the camera
    float players [8][3];
    int   np_pos = 0;

    float cam [3], look [3], fwd [3] = { };
    bool  have_cam = SK_FAR_Game_Camera (cam, look);

    if (have_cam)
    {
      const float dx = look [0] - cam [0], dy = look [1] - cam [1], dz = look [2] - cam [2];
      const float l  = sqrtf (dx * dx + dy * dy + dz * dz);

      have_cam = l > 1e-3f;

      if (have_cam)
      {
        fwd [0] = dx / l; fwd [1] = dy / l; fwd [2] = dz / l;
      }
    }

    if (! have_cam)
      ++stats.no_camera;

    // Each tracked object: still met by the passes (last frame), the same object, the same timer
    static std::vector <std::pair <const void*, uint32_t>> timers;
    timers.clear ();

    uint32_t   boss  = 0;
    bool       flies = false;
    const bool all   = everyone.load (std::memory_order_relaxed);

    for (uint32_t k = 0; k < ent_cap; ++k)
    {
      ent_s& e = ents [k];

      if (! e.used)
        continue;

      if (e.seen != prev_seq || prev_seq == 0)
      {
        ent_index.erase (e.obj);
        e.used = false;
        ++stats.dropped;
        continue;
      }

      const uint32_t id     = *reinterpret_cast <const uint32_t *> (e.obj + obj_id);
      const uint8_t* holder = *reinterpret_cast <uint8_t * const *> (e.obj + obj_timer);
      uint8_t*       timer  = holder != nullptr ? *reinterpret_cast <uint8_t * const *> (holder) : nullptr;

      if (id != e.objid || timer != e.timer)
      {
        e.objid  = id;
        e.timer  = timer;
        e.acc    = 0.0f;
        e.world  = 0.0f;
        e.slow   = false;

        Identify (e, holder);

        ++stats.changed;
      }

      e.skip  = false;
      e.extra = 0.0f;

      e.why = why_e::capped;

      if ((id >> 16) == 2 && ! all)
      {
        const kind_e kind = Kind (id);

        e.why = Why (e, kind);

        if (kind == kind_e::boss)
          boss = id;
      }

      if (e.player && np_pos < 8)
      {
        memcpy (players [np_pos++], e.obj + obj_pos, sizeof (float) * 3);
        ++stats.players;

        flies |= Flies (e.obj);
      }

      if (e.timer != nullptr)
        timers.push_back ({ e.timer, k });
    }

    // Timers two tracked objects share: left alone
    std::sort (timers.begin (), timers.end ());

    static std::vector <bool> shared;
    shared.assign (ent_cap, false);

    for (size_t i = 1; i < timers.size (); ++i)
    {
      if (timers [i].first == timers [i - 1].first)
      {
        shared [timers [i].second]     = true;
        shared [timers [i - 1].second] = true;
      }
    }

    // Not plain play: every enemy runs every frame
    held_e   why_held = held_e::no;
    uint32_t why_id   = 0;

    if (! all)
    {
      // How far the camera is from the nearest player
      float away2 = 1e12f;

      for (int i = 0; i < np_pos && have_cam; ++i)
      {
        const float dx = cam [0] - players [i][0], dy = cam [1] - players [i][1], dz = cam [2] - players [i][2];

        away2 = std::min (away2, dx * dx + dy * dy + dz * dz);
      }

      const int scene = SK_FAR_Game_CutscenePlaying ();

      if      (boss  != 0)                    why_held = held_e::boss;
      else if (scene != 0)                    why_held = held_e::scene;
      else if (flies)                         why_held = held_e::flight;
      else if (SK_FAR_Game_InputTaken ())     why_held = held_e::input;
      else if (np_pos == 0 || ! have_cam)     why_held = held_e::blind;
      else if (away2 > camera_m * camera_m)   why_held = held_e::camera;

      why_id = boss != 0 ? boss : static_cast <uint32_t> (scene);
    }

    const bool held = why_held != held_e::no;

    held_id.store  (why_id,   std::memory_order_relaxed);
    held_why.store (why_held, std::memory_order_relaxed);

    if (held)
      ++stats.held;

    const float target = hz > 0 ? 60.0f / static_cast <float> (hz) : 0.0f;
    const float world  = SK_FAR_FPSFixes_WorldStep ();

    kept_s* kept = kept_tables [kept_next];
    kept_next    = (kept_next + 1) % 3;

    memset (kept, 0, sizeof (kept_tables [0]));

    const float nm     = near_m.load (std::memory_order_relaxed);
    const float vm     = view_m.load (std::memory_order_relaxed);

    for (const auto& [t, k] : timers)
    {
      ent_s& e = ents [k];

      if (e.player)
        continue;

      float& step = *reinterpret_cast <float *> (e.timer + timer_step);

      const int32_t refs = *reinterpret_cast <const int32_t *> (e.timer + timer_refs);

      if (shared [k])
        ++stats.shared;

      if (e.why == why_e::capped)
      {
        if      (hz <= 0 || held)                                 e.why = why_e::held;
        else if (refs <= 0 || shared [k] || (e.objid >> 16) != 2) e.why = why_e::timer;
      }

      bool far_away = e.why == why_e::capped;

      if (far_away)
      {
        const float* p = reinterpret_cast <const float *> (e.obj + obj_pos);

        for (int i = 0; i < np_pos && far_away; ++i)
        {
          const float dx = p [0] - players [i][0], dy = p [1] - players [i][1], dz = p [2] - players [i][2];

          far_away = dx * dx + dy * dy + dz * dz >= nm * nm;
        }

        if (far_away && have_cam)
        {
          const float dx = p [0] - cam [0], dy = p [1] - cam [1], dz = p [2] - cam [2];
          const float d2 = dx * dx + dy * dy + dz * dz;

          if (d2 < nm * nm)
            far_away = false;

          else if (d2 < vm * vm)
          {
            const float d = sqrtf (d2);

            // In the view: nearer than view_m, at the rate only out of it
            if ((dx * fwd [0] + dy * fwd [1] + dz * fwd [2]) > view_cos * d)
              far_away = false;
          }
        }

        // No camera: only past view_m from every player
        else if (far_away)
        {
          for (int i = 0; i < np_pos && far_away; ++i)
          {
            const float dx = p [0] - players [i][0], dy = p [1] - players [i][1], dz = p [2] - players [i][2];

            far_away = dx * dx + dy * dy + dz * dz >= vm * vm;
          }
        }

        if (! far_away)
          e.why = why_e::is_near;
      }

      ++stats.tracked;
      ++stats.why [static_cast <size_t> (e.why)];

      kept_s* own = far_away || e.acc > 0.0f ? KeptEntry (kept, t) : nullptr;

      if (! far_away || own == nullptr)
      {
        // Near again (or off): the time it kept, now
        if (e.acc > 0.0f)
        {
          if (own != nullptr)
            own->extra = e.acc;

          step   += e.acc;
          e.extra = e.world;
          e.acc   = 0.0f;
          e.world = 0.0f;
        }

        e.slow = false;
        continue;
      }

      ++stats.slow;

      // Just far: its first run comes at its own point of the period
      if (! e.slow)
      {
        e.slow  = true;
        e.acc   = 0.0f;
        e.world = 0.0f;
        e.wait  = target * Frac (e.obj);
      }

      // The rate may have changed: never more than its step
      e.wait = std::min (e.wait, target);

      const float total = e.acc + step;

      // Runs now if waiting one more frame (of this frame's step) would gather more than it waits for
      if (total + step > e.wait)
      {
        own->extra = e.acc;
        e.extra    = e.world;

        step    = total;
        e.acc   = 0.0f;
        e.world = 0.0f;
        e.wait  = target;

        ++stats.runs;
        stats.given     += total;
        stats.given_max  = std::max (stats.given_max, total);
      }

      else
      {
        own->runs = 0.0f;

        step     = 0.0f;
        e.acc    = total;
        e.world += world;
        e.skip   = true;

        ++stats.waiting;
      }
    }

    // The table the passes read this frame
    table_s& t = tables [table_next];
    table_next = (table_next + 1) % 3;

    memset (t.slots, 0, sizeof (t.slots));
    t.seq = seq;

    for (uint32_t k = 0; k < ent_cap; ++k)
    {
      const ent_s& e = ents [k];

      if (! e.used)
        continue;

      for (uint32_t h = Hash (e.obj), n = 0; n < slot_cap; ++n, h = (h + 1) & (slot_cap - 1))
      {
        if (t.slots [h].obj == nullptr)
        {
          t.slots [h].obj   = e.obj;
          t.slots [h].idx   = static_cast <uint16_t> (k);
          t.slots [h].skip  = e.skip ? 1 : 0;
          t.slots [h].extra = e.extra;
          break;
        }
      }
    }

    live.store (&t, std::memory_order_release);

    InterlockedExchangePointer (site.kept, kept);

    if (list_state.load (std::memory_order_acquire) == 1)
    {
      List (players, np_pos, cam, have_cam, flies, why_held, why_id);
      list_state.store (2, std::memory_order_release);
    }

    ++stats.decisions;

    if (hz <= 0)
      drained = true;
  }

  // FAR's function at the end of the timer update (rcx: the timer manager)
  void
  TimerUpdate (void* mgr)
  {
    // The last frame's times are over
    InterlockedExchangePointer (site.kept, nullptr);

    site.walk (mgr);

    const int hz = rate_hz.load (std::memory_order_relaxed);

    if (hz <= 0 && drained)
      return;

    if (failed.load (std::memory_order_relaxed))
      return;

    __try
    {
      Decide (hz);
    }

    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      failed.store (true);
      live.store   (nullptr);
      InterlockedExchangePointer (site.kept, nullptr);
      drained = true;
    }
  }

  // What tells an idle enemy from one that fights or that a script moves: without it none waits
  bool
  FindScripts (void)
  {
    patch_site_s alert  { "enemy noticed someone",    alert_pattern,  0 };
    patch_site_s order  { "level script's order",     order_pattern,  0 };
    patch_site_s order2 { "level script's order (2)", order2_pattern, 0 };
    patch_site_s ruby   { "quest script's order",     ruby_pattern,   0 };

    if (! (FindSite (alert) && FindSite (order) && FindSite (order2) && FindSite (ruby)))
      return false;

    // mov dword [rbx+5F40h],2
    uint8_t    set [10] = { 0xC7, 0x83, 0, 0, 0, 0, 2, 0, 0, 0 };
    const auto disp     = static_cast <int32_t> (obj_alert);

    memcpy (set + 2, &disp, 4);

    if (memcmp (alert.addr + alert_offset, set, sizeof (set)) != 0)
    {
      SK_LOGi0 (L"The enemies' alert level is elsewhere: no Far Enemy Updates");
      return false;
    }

    // Every class's copy makes the same two calls
    std::vector <uint8_t> bytes, mask;

    if (! ParsePattern (find_pattern, bytes, mask))
      return false;

    auto target = [](uint8_t* at) { int32_t rel; memcpy (&rel, at, 4); return at + 4 + rel; };

    uint8_t* cls    = nullptr;
    uint8_t* to     = nullptr;
    int      copies = 0;

    for (uint8_t* p = ScanCode (bytes, mask); p != nullptr; p = ScanCode (bytes, mask, p + 1))
    {
      if (copies++ == 0)
      {
        cls = target (p + find_class);
        to  = target (p + find_converter);
      }

      else if (cls != target (p + find_class) || to != target (p + find_converter))
      {
        copies = 0;
        break;
      }
    }

    if (copies < 8)
    {
      SK_LOGi0 (L"The level scripts' objects were not found: no Far Enemy Updates");
      return false;
    }

    site.noticed   = alert.addr;
    site.order     = order.addr;
    site.order2    = order2.addr;
    site.ruby      = ruby.addr;
    site.cls       = reinterpret_cast <class_pfn>     (cls);
    site.converter = reinterpret_cast <converter_pfn> (to);

    return true;
  }

  // The scripts' calls, once the setting is on (they stay: orders given while it is off still count)
  bool
  HookScripts (void)
  {
    static bool tried = false;

    if (site.hooked || tried)
      return site.hooked;

    tried = true;

    site.hooked =
      MH_OK == SK_CreateFuncHook ( L"NieR:Automata Level Script's Order",     site.order,  SK_FAR_EntityRate_Order,
                                     static_cast_p2p <void> (&Order_Original)  ) &&
      MH_OK == SK_CreateFuncHook ( L"NieR:Automata Level Script's Order (2)", site.order2, SK_FAR_EntityRate_Order2,
                                     static_cast_p2p <void> (&Order2_Original) ) &&
      MH_OK == SK_CreateFuncHook ( L"NieR:Automata Quest Script's Order",     site.ruby,   SK_FAR_EntityRate_Ruby,
                                     static_cast_p2p <void> (&Ruby_Original)   ) &&
      MH_OK == SK_EnableHook (site.order)  &&
      MH_OK == SK_EnableHook (site.order2) &&
      MH_OK == SK_EnableHook (site.ruby);

    if (! site.hooked)
      SK_LOGi0 (L"The scripts' orders could not be hooked: no Far Enemy Updates");

    return site.hooked;
  }

  bool
  Find (void)
  {
    if (site.searched)
      return site.found;

    site.searched = true;

    if (game_state.is2017 ())
      return false;

    patch_site_s jump { "timer update's end", jump_pattern, jump_offset };
    patch_site_s walk { "timer walk",         walk_pattern, 0 };
    patch_site_s anew { "timer's step anew",  anew_pattern, 0 };
    patch_site_s boss { "boss health bar",    boss_pattern, 0 };

    if (! (FindSite (jump) && FindSite (walk) && FindSite (anew) && FindScripts ()))
      return false;

    if (FindSite (boss))
      site.boss = reinterpret_cast <boss_pfn> (boss.addr);

    // Its first three instructions are replaced in one store
    if ((reinterpret_cast <uintptr_t> (anew.addr) & 7) != 0)
      return false;

    site.jump = jump.addr;
    memcpy (&site.game_rel, site.jump + 1, 4);

    if (site.jump + 5 + site.game_rel != walk.addr)
    {
      SK_LOGi0 (L"The timer update does not end with a jump to the timer walk: no Far Enemy Updates");
      return false;
    }

    const uintptr_t a = reinterpret_cast <uintptr_t> (site.jump + 1);

    if (! ((a & 7) <= 4 || (a & 15) <= 12))
      return false;

    site.code = AllocNear (reinterpret_cast <uintptr_t> (site.jump), 4096);

    if (site.code == nullptr)
      return false;

    site.walk = reinterpret_cast <walk_pfn> (walk.addr);

    // jmp [FAR's function] (the timer update's caller's return address stays on the stack)
    const void* fn = reinterpret_cast <const void *> (&TimerUpdate);

    emitter_s e { site.code };

    e.bytes ({ 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 });
    memcpy (e.p, &fn, 8);
    e.p += 8;

    // The stub at the function that sets a step anew (rcx: the timer's holder; rax, rcx, rdx, xmm0 and
    //   xmm1 are its own): what the function does, then step = step x runs + extra, if the timer has an entry
    site.anew = anew.addr;
    site.kept = reinterpret_cast <void* volatile *> (site.code + 0x800);

    uint8_t* stub = e.p = site.code + 0x40;

    e.bytes ({ 0x48, 0x8B, 0x11 });                               // mov  rdx,[rcx]
    e.bytes ({ 0x48, 0x85, 0xD2 });                               // test rdx,rdx
    auto none  = e.jcc8 (cc_e);
    e.call  (site.anew + 8);                                      // the rest of the function
    e.bytes ({ 0x48, 0x8B, 0x0D }); e.rip (site.kept);            // mov  rcx,[kept]
    e.bytes ({ 0x48, 0x85, 0xC9 });                               // test rcx,rcx
    auto off   = e.jcc8 (cc_e);
    e.bytes ({ 0x69, 0xC2, 0xB1, 0x79, 0x37, 0x9E });             // imul eax,edx,9E3779B1h
    e.bytes ({ 0xC1, 0xE8, 22 });                                 // shr  eax,22
    e.bytes ({ 0xC1, 0xE0, 4 });                                  // shl  eax,4
    e.bytes ({ 0x48, 0x01, 0xC8 });                               // add  rax,rcx
    uint8_t* next = e.p;
    e.bytes ({ 0x48, 0x39, 0x10 });                               // cmp  [rax],rdx
    auto found = e.jcc8 (cc_e);
    e.bytes ({ 0x48, 0x83, 0x38, 0x00 });                         // cmp  qword [rax],0
    auto empty = e.jcc8 (cc_e);
    e.bytes ({ 0x48, 0x83, 0xC0, 0x10 });                         // add  rax,10h
    e.bytes ({ 0xEB, static_cast <uint8_t> (next - (e.p + 2)) }); // jmp  next
    e.bind8 (found);
    e.bytes ({ 0xF3, 0x0F, 0x10, 0x42, timer_step });             // movss xmm0,[rdx+1Ch]
    e.bytes ({ 0xF3, 0x0F, 0x59, 0x40, offsetof (kept_s, runs)  }); // mulss xmm0,[rax+0Ch]
    e.bytes ({ 0xF3, 0x0F, 0x58, 0x40, offsetof (kept_s, extra) }); // addss xmm0,[rax+8]
    e.bytes ({ 0xF3, 0x0F, 0x11, 0x42, timer_step });             // movss [rdx+1Ch],xmm0
    e.bind8 (none);
    e.bind8 (off);
    e.bind8 (empty);
    e.bytes ({ 0xC3 });                                           // ret

    const auto stub_rel = static_cast <int32_t> (reinterpret_cast <intptr_t> (stub) - reinterpret_cast <intptr_t> (site.anew + 5));

    memcpy (&site.anew_game, site.anew, 8);
    site.anew_far = site.anew_game;
    reinterpret_cast <uint8_t *> (&site.anew_far) [0] = 0xE9;     // jmp stub, 3 bytes never run
    memcpy (reinterpret_cast <uint8_t *> (&site.anew_far) + 1, &stub_rel, 4);

    FlushInstructionCache (GetCurrentProcess (), site.code, 4096);

    site.far_rel = static_cast <int32_t> (reinterpret_cast <intptr_t> (site.code) - reinterpret_cast <intptr_t> (site.jump + 5));
    site.found   = true;

    SK_LOGi0 (L"Far Enemy Updates: the timer update's end at %p, FAR's code at %p", site.jump, site.code);

    return true;
  }

  void
  Install (bool on)
  {
    if (on == site.installed)
      return;

    InterlockedExchangePointer (site.kept, nullptr);

    DWORD old = 0;

    if (! VirtualProtect (site.anew, 8, PAGE_EXECUTE_READWRITE, &old))
      return;

    InterlockedExchange64 (reinterpret_cast <volatile LONG64 *> (site.anew), on ? site.anew_far : site.anew_game);

    VirtualProtect        (site.anew, 8, old, &old);
    FlushInstructionCache (GetCurrentProcess (), site.anew, 8);

    StoreDisp (site.jump + 1, on ? site.far_rel : site.game_rel);

    site.installed = on;

    SK_LOGi0 (L"Far Enemy Updates: %ws", on ? L"on" : L"off");
  }
}

// A boss or one of its parts, by its object ID (as Far Enemy Updates tells them from the others: the
//   game's own boss health bar list, and the classes of the story's bosses and characters)
bool
SK_FAR_EntityRate_IsBoss (uint32_t objid)
{
  Find ();

  return Kind (objid) == kind_e::boss;
}

// The player (2021+ code) is in a flight unit
bool
SK_FAR_EntityRate_PlayerFlies (const uint8_t* player)
{
  return Flies (player);
}

// The setting: the build has the timer update and the entity passes' calls
bool
SK_FAR_EntityRate_Found (void)
{
  return Find () && SK_FAR_EntityPasses_Found ();
}

// entity_probe.cpp's stubs, for each entity call while the passes are patched: true to skip it, else
//   extra: the time it makes up for (left as it is: none)
bool
SK_FAR_EntityRate_Skip (const uint8_t* obj, uint32_t slot, float& extra)
{
  const table_s* t = live.load (std::memory_order_acquire);

  if (t == nullptr)
    return false;

  if (slot == 0x40)
    Counts ().calls40++;

  for (uint32_t h = Hash (obj), n = 0; n < slot_cap; ++n, h = (h + 1) & (slot_cap - 1))
  {
    const slot_s& s = t->slots [h];

    if (s.obj == obj)
    {
      ents [s.idx].seen = t->seq;

      // The passes a waiting enemy skips, and one that runs makes up for
      if (slot == 0x50 || slot == 0x38 || slot == 0x40)
      {
        if (s.skip != 0)
        {
          Counts ().skipped++;
          return true;
        }

        extra = s.extra;
      }

      return false;
    }

    if (s.obj == nullptr)
      break;
  }

  // Not tracked yet: players and enemies
  if (slot == 0x40)
  {
    const uint32_t type = *reinterpret_cast <const uint32_t *> (obj + obj_id) >> 16;

    if (type == 1 || type == 2)
    {
      const uint32_t i = pend_n.fetch_add (1, std::memory_order_relaxed);

      if (i < pend_cap)
        pend [i] = obj;
    }
  }

  return false;
}

// entity_probe.cpp: keep the passes patched
bool
SK_FAR_EntityRate_Wants (void)
{
  return site.installed;
}

// At the end of each frame, on the render thread (before entity_probe.cpp's)
void
SK_FAR_EntityRate_EndFrame (void)
{
  const int hz = __FAR_FarEnemyRate > 0 ? std::clamp (__FAR_FarEnemyRate, 10, 60) : 0;

  rate_hz.store (hz);

  // What holds it, once each time (the player's input and the camera come and go too often to log)
  static held_e   last_why = held_e::no;
  static uint32_t last_id  = 0;

  held_e         why = site.installed ? held_why.load () : held_e::no;
  const uint32_t id  = site.installed ? held_id.load  () : 0;

  if (why > held_e::flight)
    why = held_e::no;

  if (why != last_why || (why == held_e::boss && id != last_id))
  {
    last_why = why;
    last_id  = id;

    if (why != held_e::no) SK_LOGi0 (L"Far Enemy Updates: every frame now (%hs)", HeldText (why, id).c_str ());
    else                   SK_LOGi0 (L"Far Enemy Updates: far enemies may wait again");
  }

  if (list_state.load (std::memory_order_acquire) == 2)
  {
    const std::wstring dir = std::wstring (SK_GetConfigPath ()) + LR"(logs\)";

    if (FILE* txt = _wfsopen ((dir + L"far_farrate.txt").c_str (), L"w", _SH_DENYWR))
    {
      fputs  (list_text.c_str (), txt);
      fclose (txt);
    }

    list_state = 0;
  }

  const bool want = hz > 0 && ! failed.load ();

  if (want && ! site.installed)
  {
    if (SK_FAR_EntityRate_Found () && HookScripts ())
    {
      if (! SK_FAR_Game_FindCamera ())
        SK_LOGi0 (L"Far Enemy Updates: no camera, every enemy runs every frame");

      if (! SK_FAR_Game_FindCutscenes ())
        SK_LOGi0 (L"Far Enemy Updates: the cutscenes' slots were not found");

      drained = false;
      Install (true);
    }
  }

  // Off: once every enemy has had its time back
  else if (! want && site.installed && drained)
  {
    Install (false);

    live.store (nullptr);

    for (auto& e : ents)
      e.used = false;

    ent_index.clear ();
  }
}

// Before a reload: the game's code back
void
SK_FAR_EntityRate_Shutdown (void)
{
  if (site.found)
    Install (false);

  live.store (nullptr);
}

// FAR.Debug farrate [<hz>|off|reset|all|list [<near m> [<in view m>]]]
std::string
SK_FAR_EntityRate_Command (const std::string& a, const std::string& b, const std::string& c)
{
  if (! a.empty ())
  {
    if (a == "off")
      __FAR_FarEnemyRate = 0;

    else if (a == "all")
      everyone = ! everyone.load ();

    else if (a == "list")
    {
      if (! site.installed)
        return "Far Enemy Updates: off";

      list_state = 1;

      return "Far Enemy Updates: the enemies, to logs\\far_farrate.txt with the next frame";
    }

    else if (a == "reset")
    {
      stats = { };

      for (auto& k : counts)
        k = { };
    }

    else
    {
      if (! SK_FAR_EntityRate_Found ())
        return "Far Enemy Updates: the timer update or the entity passes were not found in this build";

      // For this session, as FAR.FarEnemyRate (the next frame's end takes it)
      __FAR_FarEnemyRate = std::clamp (atoi (a.c_str ()), 0, 60);

      if (! b.empty ()) near_m = std::max (0.0f, static_cast <float> (atof (b.c_str ())));
      if (! c.empty ()) view_m = std::max (0.0f, static_cast <float> (atof (c.c_str ())));

      stats = { };

      for (auto& k : counts)
        k = { };
    }
  }

  uint64_t calls40 = 0, skipped = 0;

  for (const auto& k : counts)
  {
    calls40 += k.calls40;
    skipped += k.skipped;
  }

  const double d = static_cast <double> (std::max <uint64_t> (1, stats.decisions));

  const held_e      why  = held_why.load ();
  const std::string held = why != held_e::no ? ", held: " + HeldText (why, held_id.load ()) : std::string ();

  std::string reasons;

  for (size_t i = 0; i < std::size (stats.why); ++i)
    reasons += std::format ("{}{:.1f} {}", i != 0 ? ", " : "", static_cast <double> (stats.why [i]) / d, why_names [i]);

  return std::format ( "Far Enemy Updates: {}{}{} (near {:.0f} m, in view {:.0f} m), the jump {}; {} decisions ({} held): per decision {:.1f} enemies "
                       "with a timer, {:.1f} far, {:.1f} waiting, {:.1f} runs (step given {:.2f} frames on average, {:.2f} the most), "
                       "{:.1f} [+40h] calls, {:.1f} calls skipped; {} left alone (shared timer), {} dropped, {} changed, "
                       "players seen {:.2f} per decision, no camera {} times{}; the enemies: {}",
                         __FAR_FarEnemyRate > 0 ? std::format ("{} a second", __FAR_FarEnemyRate) : std::string ("every frame"),
                         failed.load () ? " (stopped: an exception)" : "",
                         everyone.load () ? ", whatever the enemy and the scene (a test)" : site.installed ? held : std::string (),
                         near_m.load (), view_m.load (), site.installed ? "installed" : "not installed",
                         stats.decisions, stats.held, stats.tracked / d, stats.slow / d, stats.waiting / d, stats.runs / d,
                         stats.runs != 0 ? stats.given / static_cast <double> (stats.runs) : 0.0, stats.given_max,
                         calls40 / d, skipped / d, stats.shared, stats.dropped, stats.changed,
                         stats.players / d, stats.no_camera,
                         rate_hz.load () <= 0 && ! drained ? " (enemies still owed time)" : "", reasons );
}
