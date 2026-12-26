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
// NieR:Automata - the move test (part of the FAR plug-in)
//
//   A debugging aid (FAR.Debug moves run): plays the same button presses with 2B, 9S or A2 at several
//     frame rates and writes down where each of them takes the player, frame by frame, to compare the
//       moves' lengths, heights and times.  It plays in the game's Debug Room, a flat and empty arena,
//         with a copy of the newest save in the live save image: its character and weapon sets are
//           replaced there, the save file stays as it is.
//
//   The moves come from a text file, <profile>\FAR Tests\<file>.txt, one per line:
//
//     <name> : <t> <what> ; <t> <what> ; ... ; <t> end
//
//       t      the game's seconds since the move's start (steps of 1/60 s fall on a frame at 60, 120,
//                180 and 240 FPS alike)
//       what   stick <right> <ahead>  the left stick, against the way the player faces at the start
//              +<button> / -<button>  down, up (a b x y lb rb lt rt ls rs up down left right)
//              tap <button>           down for 0.1 s
//              pod <n>                asks for a Pod program, whichever the Pods carry (0: lets it go)
//              equip <n>              puts this Pod program on all the Pods (then: the button lb)
//              mortal <0|1>           whether the player can lose health
//              own <1|2>              the story's mark that the player has Pod B, Pod C: in the next test
//              chip <n> [<level>]     has this plug-in chip alone take effect (0: the save's own ones again)
//              poke <hex> <value>     writes a float to the player, pokei a whole number, foei one to the enemy
//              stun <s>, burn <n>     what the hacking chips Stun and Combust do to the enemy
//              control                9S takes the enemy over (remote control): the stick moves it. One repetition only
//
//     Lines from # on are comments.
//
//   Before each move the player goes back to the same place, once at rest there.
//
//   With foe:<m> an enemy stands so far ahead (em:<name>, kind:<n> its variant), on standby and with a million health, back in
//     its place and healed before each move: how often a move hits and what it takes can be compared, too.
//
//   fields:<hex>,... adds floats of the player's to the rows, foefields: the enemy's.  far_objs_<tag>.tsv
//     has every other entity that came or went during a move (Pod programs, bullets' owners, decoys).
//
//   "moves items" uses items in the same way, through the function the item menu calls, and writes down how
//     fast each of the player's effect timers runs against the clock on the wall (watch:<s>: for so long).
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"MoveTest"
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <filesystem>
#include <format>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace
{
  constexpr ptrdiff_t obj_pos   = 0x50,
                      obj_yaw   = 0x94,
                      obj_id    = 0x5B8,
                      obj_state = 0x670,       // ... and its step
                      obj_hp    = 0x858;

  // The weapon sets in a save: 2B's and A2's two (light, heavy), 9S's
  constexpr size_t    save_weapons_2b = 0x386F4,
                      save_weapons_9s = 0x38708;

  // Near the arena's edge, facing its middle (1135.9 458.8 is where the Debug Room starts)
  constexpr float     home_x = -1133.5f, home_z = -476.0f, home_yaw = 0.0f;

  struct event_s
  {
    double   at     = 0.0;                     // seconds
    enum { stick, down, up, pod, chip, poke, pokei, foei, stun, burn, control, equip, mortal, own, end } what = end;
    float    x      = 0.0f, y = 0.0f;
    uint32_t button = 0;
  };

  struct move_s
  {
    std::string            name;
    std::vector <event_s>  events;
  };

  // A hit-stop of the player or the enemy: the actor's time node
  struct stop_s
  {
    float   speed;          // What its time runs at now (+14h)
    int32_t left, delay;    // Frames left of it (+24h), and before it starts (+28h)
  };

  struct row_s
  {
    stop_s   stop, foe_stop;
    int32_t  foe_queue [2]; // The enemy's own wait before its next hit-stop (+6178h), and the length (+6174h)
    float    t, step, x, y, z, yaw, pod [3], foe [3];
    uint32_t state, sub, buttons;
    int32_t  hp, foe_hp, foe_state;
    char     motion [16];
    float    wall;          // Seconds on the clock on the wall
    float    fields [12];
  };

  // An entity that came or went during a move
  struct seen_s
  {
    uint32_t handle, id;
    float    first, last;
    bool     before;        // It was there from the start
    float    pos [3], at [3]; // Where it was first and last seen
  };

  enum class step_e { idle, enter, load, settle, spawn, home, rest, play };

  struct test_s
  {
    std::mutex            lock;
    std::atomic <step_e>  step = step_e::idle;
    std::atomic <bool>    stop = false;

    std::vector <move_s>  moves;
    std::vector <int>     rates;
    int                   reps   = 4;
    float                 foe_at = 0.0f;       // metres ahead; 0: no enemy
    bool                  hold   = false;      // ... kept there during the move
    std::string           who, tag, image, em;
    int                   level  = 0;
    int                   kind   = 0;          // the enemy's variant
    float                 uneven = 0.0f;       // ms that every other frame waits, at all rates but the first
    bool                  waited = false;
    std::wstring          file;
    FILE*                 out    = nullptr;

    size_t                move   = 0, rate = 0;
    int                   rep    = 0;
    double                since  = 0.0;        // game seconds in this step
    double                still  = 0.0;
    double                t      = 0.0,        // ... in the move
                          over   = -1.0;       // ... at its end
    size_t                next   = 0;
    float                 sx     = 0.0f, sy = 0.0f;
    uint32_t              buttons = 0;
    float                 ground = NAN;
    float                 last [3] = { };
    uintptr_t             pod    = 0, foe = 0;
    std::vector <row_s>   rows;
    std::string           result = "not run yet";
    ULONGLONG             begun  = 0;
    float                 saved_fps = 60.0f;
    bool                  saved_invulnerable = false;
    int                   late   = 0;          // moves that did not come to rest
    std::deque <std::string> queue;            // runs that wait for this one's end
    std::atomic <bool>    waits  = false;

    std::vector <ptrdiff_t> fields, foe_fields;
    std::vector <seen_s>  things;
    FILE*                 objs   = nullptr;
    LONGLONG              clock  = 0;          // As the move began

    std::vector <int>     items;               // Uses these in place of the moves
    float                 watch  = 6.0f;       // ... and watches their timers so long
  } test;

  bool
  PeekBytes (uintptr_t src, void* dst, size_t len)
  {
    if (src < 0x10000)
      return false;

    __try
    {
      memcpy (dst, reinterpret_cast <const void *> (src), len);
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
  }

  template <typename T>
  bool
  Peek (uintptr_t src, T& out)
  {
    return PeekBytes (src, &out, sizeof (T));
  }

  void
  PeekStop (uintptr_t actor, stop_s& out)
  {
    uintptr_t holder = 0, node = 0;

    if (Peek (actor + 0x610, holder) && holder != 0 && Peek (holder, node) && node != 0)
    {
      Peek (node + 0x14, out.speed);
      Peek (node + 0x24, out.left);
      Peek (node + 0x28, out.delay);
    }
  }

  bool
  Poke (uintptr_t dst, const void* src, size_t len)
  {
    __try
    {
      memcpy (reinterpret_cast <void *> (dst), src, len);
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
  }

  void
  LimitTo (float fps)
  {
    SK_GetCommandProcessor ()->ProcessCommandLine (std::format ("TargetFPS {}", fps).c_str ());
  }

  // The chips in effect: +0h the first of them, +8h how many; 8 bytes each (which, its level from 1 on)
  constexpr ptrdiff_t obj_chips = 0x16610;

  struct chips_s
  {
    uintptr_t             list = 0;
    std::vector <int32_t> own;                 // The save's
  } chips;

  void
  Chip (int which, int level)
  {
    const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
    uintptr_t  list   = 0;
    int64_t    count  = 0;

    if (player == 0 || ! Peek (player + obj_chips, list) || ! Peek (player + obj_chips + 8, count) || list == 0 || count <= 0 || count > 256)
      return;

    if (chips.list != list || chips.own.size () != static_cast <size_t> (count) * 2)
    {
      chips.own.resize (static_cast <size_t> (count) * 2);

      if (! PeekBytes (list, chips.own.data (), chips.own.size () * 4))
      {
        chips.own.clear ();
        return;
      }

      chips.list = list;
    }

    auto now = chips.own;

    if (which != 0)
    {
      // (Those of the HUD and the system stay)
      const auto effect = [](int32_t chip) { return (chip >= 1 && chip <= 0x26) || (chip >= 0x2C && chip <= 0x2F) || (chip >= 0x3B && chip <= 0x3F); };
      bool       placed = false;

      for (size_t i = 0; i < now.size (); i += 2)
      {
        if (! effect (now [i]))
          continue;

        now [i]     = placed ? 0xFF : which;
        now [i + 1] = placed ? 1    : level;
        placed      = true;
      }

      if (! placed)
      {
        now [now.size () - 2] = which;
        now [now.size () - 1] = level;
      }
    }

    Poke (list, now.data (), now.size () * 4);
  }

  // The program each of the three Pods carries (0 is none; -1: no such Pod)
  void
  Equip (int program)
  {
    static const uint8_t* const at = SK_FAR_Input_FindPattern ("Pod programs carried", "8B 84 83 ?? ?? ?? ?? 39 87 A8 5E 01 00");

    if (at == nullptr)
      return;

    const auto pods = reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr)) + *reinterpret_cast <const int32_t *> (at + 3);

    for (int i = 0; i < 3; ++i)
      if (int32_t now = -1; Peek (pods + i * 4, now) && now >= 0)
        Poke (pods + i * 4, &program, sizeof (program));
  }

  using Hack_pfn = void (__fastcall *)(uintptr_t enemy, float value);

  void
  CallHack (Hack_pfn hack, uintptr_t enemy, float value)
  {
    __try { hack (enemy, value); }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
  }

  void
  Hack (bool stun, float value)
  {
    static uint8_t* const stuns = SK_FAR_Input_FindPattern ("Chip Stun",    "40 53 48 81 EC 50 01 00 00 0F 29 B4 24 40 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 30 01 00 00 48 8B 01 0F 28 F1 48 8B D9 FF 90 E8 00 00 00 85 C0 0F 84 ?? ?? ?? ?? 83 BB 90 D3 00 00 00 0F 84 ?? ?? ?? ?? 8B 83 58 7D 02 00");
    static uint8_t* const burns = SK_FAR_Input_FindPattern ("Chip Combust", "40 53 48 81 EC A0 01 00 00 0F 29 BC 24 80 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 70 01 00 00 48 8B 01 0F 28 F9 48 8B D9 FF 90 E8 00 00 00");

    if (uint8_t* const use = stun ? stuns : burns; use != nullptr && test.foe != 0)
      CallHack (reinterpret_cast <Hack_pfn> (use), test.foe, value);
  }

  using Handle_pfn = void* (__fastcall *)(uintptr_t entity);
  using Take_pfn   = void  (__fastcall *)(uintptr_t player, void* handle, int, int);

  void
  CallTake (Take_pfn take, Handle_pfn handle, uintptr_t player, uintptr_t entity)
  {
    __try { take (player, handle (entity), 1, 0); }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
  }

  // As a won hack with Remote Control chosen (exe+4F75A0)
  void
  Control (uintptr_t player)
  {
    static uint8_t* const take = SK_FAR_Input_FindPattern ("Remote control", "48 89 5C 24 10 55 56 57 41 56 41 57 48 83 EC 30 8B 05 ?? ?? ?? ?? 41 8B F8 48 8B EA 48 8B D9 45 85 C9");

    // Its call for an entity's handle
    if (take == nullptr || player == 0 || test.foe == 0 || take [0x123] != 0xE8)
      return;

    const auto handle = reinterpret_cast <Handle_pfn> (take + 0x128 + *reinterpret_cast <const int32_t *> (take + 0x124));

    if (uintptr_t entity = 0; Peek (test.foe + 0x610, entity) && entity != 0)
      CallTake (reinterpret_cast <Take_pfn> (take), handle, player, entity);
  }

  uint32_t
  Button (const std::string& name)
  {
    static const std::pair <const char*, uint32_t> buttons [] =
    {
      { "a",  XINPUT_GAMEPAD_A }, { "b", XINPUT_GAMEPAD_B }, { "x", XINPUT_GAMEPAD_X }, { "y", XINPUT_GAMEPAD_Y },
      { "lb", XINPUT_GAMEPAD_LEFT_SHOULDER }, { "rb", XINPUT_GAMEPAD_RIGHT_SHOULDER }, { "lt", 0x10000 }, { "rt", 0x20000 },
      { "ls", XINPUT_GAMEPAD_LEFT_THUMB },    { "rs", XINPUT_GAMEPAD_RIGHT_THUMB },
      { "up", XINPUT_GAMEPAD_DPAD_UP },       { "down",  XINPUT_GAMEPAD_DPAD_DOWN },
      { "left", XINPUT_GAMEPAD_DPAD_LEFT },   { "right", XINPUT_GAMEPAD_DPAD_RIGHT }
    };

    for (const auto& [text, bit] : buttons)
      if (name == text)
        return bit;

    return 0;
  }

  std::string
  ReadMoves (const std::wstring& path, std::vector <move_s>& moves)
  {
    FILE* f = _wfopen (path.c_str (), L"rb");

    if (f == nullptr)
      return "cannot open " + SK_WideCharToUTF8 (path);

    std::string text;
    char        buf [4096];

    for (size_t n; (n = fread (buf, 1, sizeof (buf), f)) > 0; )
      text.append (buf, n);

    fclose (f);

    std::istringstream lines (text);

    for (std::string line; std::getline (lines, line); )
    {
      line = line.substr (0, line.find_first_of ("#\r"));

      const size_t colon = line.find (':');

      if (colon == std::string::npos)
        continue;

      move_s m;
      m.name = line.substr (0, colon);
      m.name.erase (0, m.name.find_first_not_of (" \t"));
      m.name.erase (m.name.find_last_not_of (" \t") + 1);

      std::istringstream parts (line.substr (colon + 1));

      for (std::string part; std::getline (parts, part, ';'); )
      {
        std::istringstream words (part);
        std::string        what;
        event_s            e;

        if (! (words >> e.at >> what))
          return "\"" + part + "\" in " + m.name + ": <t> <what>";

        if (what == "stick")
        {
          e.what = event_s::stick;
          words >> e.x >> e.y;
        }

        else if (what == "end")
          e.what = event_s::end;

        else if (what == "pod")
        {
          e.what = event_s::pod;
          words >> e.button;
        }

        else if (what == "equip" || what == "mortal" || what == "own")
        {
          e.what = what == "equip" ? event_s::equip : what == "mortal" ? event_s::mortal : event_s::own;
          words >> e.button;
        }

        else if (what == "chip")
        {
          e.what = event_s::chip;
          e.x    = 9.0f;
          words >> std::hex >> e.button >> std::dec >> e.x;
        }

        else if (what == "poke" || what == "pokei" || what == "foei")
        {
          e.what = what == "poke" ? event_s::poke : what == "pokei" ? event_s::pokei : event_s::foei;
          words >> std::hex >> e.button >> std::dec >> e.x;
        }

        else if (what == "control")
          e.what = event_s::control;

        else if (what == "stun" || what == "burn")
        {
          e.what = what == "stun" ? event_s::stun : event_s::burn;
          words >> e.x;
        }

        else
        {
          const bool tap = what == "tap";

          if (tap)
            words >> what;

          e.button = Button (tap ? what : what.substr (1));
          e.what   = what [0] == '-' && ! tap ? event_s::up : event_s::down;

          if (e.button == 0)
            return "\"" + part + "\" in " + m.name + ": no such button";

          if (tap)
          {
            m.events.push_back (e);
            e.at  += 0.1;
            e.what = event_s::up;
          }
        }

        m.events.push_back (e);
      }

      std::stable_sort (m.events.begin (), m.events.end (), [](const auto& a, const auto& b) { return a.at < b.at; });

      if (m.events.empty () || m.events.back ().what != event_s::end)
        return m.name + " has no end";

      moves.push_back (std::move (m));
    }

    return moves.empty () ? "no moves in " + SK_WideCharToUTF8 (path) : std::string { };
  }

  // The newest save, as another character with other weapons
  std::string
  ReadSave (const std::string& who, const std::vector <int>& weapons)
  {
    std::filesystem::path           newest;
    std::filesystem::file_time_type time { };
    std::error_code                 ec;

    for ( std::filesystem::directory_iterator it (SK_FAR_DebugTools_SaveFolder (), ec), end ; (! ec) && it != end ; it.increment (ec) )
    {
      const auto name = it->path ().filename ().wstring ();
      const auto t    = std::filesystem::last_write_time (it->path (), ec);

      if (name == L"SlotData_0.dat" || (newest.empty () && name.starts_with (L"SlotData_") && it->path ().extension () == L".dat"))
      {
        newest = it->path ();
        time   = t;
      }
    }

    FILE* f = newest.empty () ? nullptr : _wfopen (newest.c_str (), L"rb");

    if (f == nullptr)
      return "no save was found";

    test.image.resize (0x40000);
    test.image.resize (fread (test.image.data (), 1, test.image.size (), f));
    fclose (f);

    const size_t at = test.image.find ("\n PL/");

    if (at == std::string::npos || test.image.size () < save_weapons_9s + 0x20)
      return "the save has no character";

    test.image.replace (at + 5, 2, who);

    const size_t base = who == "9S" ? save_weapons_9s : save_weapons_2b;

    for (size_t i = 0; i < weapons.size () && i < 4; ++i)
      memcpy (test.image.data () + base + i * 4, &weapons [i], 4);

    return { };
  }

  void
  Rest (void)
  {
    test.buttons = 0;
    test.sx = test.sy = 0.0f;

    SK_FAR_DebugTools_RobotPad (0, 0.0f, 0.0f, 0.0f);
  }

  void
  Step (step_e step)
  {
    test.step  = step;
    test.since = 0.0;
    test.still = 0.0;
  }

  void
  End (const std::string& why)
  {
    Rest ();

    if (test.out != nullptr)
      fclose (std::exchange (test.out, nullptr));

    if (test.objs != nullptr)
      fclose (std::exchange (test.objs, nullptr));

    Chip (0, 0);

    SK_FAR_DebugTools_Robot        (false);
    SK_FAR_DebugTools_Invulnerable (test.saved_invulnerable);
    LimitTo                        (test.saved_fps);

    test.result = std::format ( "{}: {} ({} s, {} moves not at rest in time) {}", test.tag, why, (GetTickCount64 () - test.begun) / 1000,
                                  test.late, SK_WideCharToUTF8 (test.file).c_str () );
    if (test.foe_at > 0.0f)
      SK_GetCommandProcessor ()->ProcessCommandLine ("FAR.Debug flag 0x41 off");

    test.step   = step_e::idle;
    test.waits  = ! test.queue.empty ();

    SK_LOGi0 (L"Move test: %hs", test.result.c_str ());
  }

  // The Pod and the nearest enemy
  void
  Find (const float pos [3])
  {
    struct find_s { const float* pos; float best; } find = { pos, 1e9f };

    test.pod = test.foe = 0;

    SK_FAR_SceneRunner_Each ([](uint32_t, uintptr_t obj, uint32_t id, void* user)
    {
      auto& f = *static_cast <find_s *> (user);

      if ((id >> 8) == 0x330 && test.pod == 0)
        test.pod = obj;

      if (float p [3] = { }; (id >> 16) == 2 && PeekBytes (obj + obj_pos, p, sizeof (p)))
      {
        if (const float d = std::hypot (p [0] - f.pos [0], p [2] - f.pos [2]); d < f.best)
        {
          f.best   = d;
          test.foe = obj;
        }
      }
    }, &find);
  }

  // Every entity there is, in a move's rows
  void
  Things (float t, bool start)
  {
    struct things_s { float t; bool start; } user = { t, start };

    SK_FAR_SceneRunner_Each ([](uint32_t handle, uintptr_t obj, uint32_t id, void* data)
    {
      const auto& u = *static_cast <things_s *> (data);

      for (auto& thing : test.things)
      {
        if (thing.handle == handle && thing.id == id)
        {
          thing.last = u.t;
          PeekBytes (obj + obj_pos, thing.at, sizeof (thing.at));
          return;
        }
      }

      seen_s thing = { handle, id, u.t, u.t, u.start, { }, { } };
      PeekBytes (obj + obj_pos, thing.pos, sizeof (thing.pos));
      PeekBytes (obj + obj_pos, thing.at,  sizeof (thing.at));
      test.things.push_back (thing);
    }, &user);
  }

  // The enemy's place (and its health)
  void
  PutFoe (bool heal)
  {
    if (test.foe_at <= 0.0f || test.foe == 0)
      return;

    const float at [3] = { home_x + std::sin (home_yaw) * test.foe_at, test.ground, home_z + std::cos (home_yaw) * test.foe_at };
    const int   hp     = 1000000;

    Poke (test.foe + obj_pos, at, sizeof (at));

    if (heal)
      Poke (test.foe + obj_hp, &hp, sizeof (hp));
  }

  // The player's effect timers, in seconds: how long, what is left of it (+4h)
  constexpr ptrdiff_t obj_timers [] = { 0x16990, 0x170C8, 0x170D0, 0x170D8, 0x170E0, 0x170E8, 0x170F0, 0x170F8, 0x17100, 0x17108, 0x17110, 0x17118, 0x17120 },
                      obj_kinds     = 0x17280, // Those by their kind: +0h the first, +8h how many; 12 bytes each (kind, how long, what is left)
                      obj_waits  [] = { 0x14C0, 0x1726C, 0x17270, 0x178CC, 0x178F4 }; // ... and counts in 1/60 s

  struct timer_s
  {
    std::string name;
    float       length = 0.0f, first = 0.0f, last = 0.0f;
    double      from   = 0.0,  to    = 0.0, ended = -1.0;
  };

  struct item_s
  {
    LONGLONG              begun  = 0;
    uint32_t              frames = 0;
    double                game   = 0.0;
    std::vector <timer_s> timers;
  } item;

  // Calls <use> with each timer that runs
  template <typename F>
  void
  EachTimer (uintptr_t player, F use)
  {
    float t [3] = { };

    for (const auto at : obj_timers)
      if (PeekBytes (player + at, t, 8) && t [0] > 0.0f && t [1] > 0.0f)
        use (std::format ("+{:X}", at), player + at + 4, t [0], t [1]);

    uintptr_t first = 0;
    int64_t   count = 0;

    if (Peek (player + obj_kinds, first) && Peek (player + obj_kinds + 8, count) && first != 0)
      for (int64_t i = 0; i < std::min <int64_t> (count, 64); ++i)
        if (int32_t kind = 0; Peek (first + i * 12, kind) && kind != 0 && PeekBytes (first + i * 12 + 4, t, 8) && t [1] > 0.0f)
          use (std::format ("kind {:X}", kind), first + i * 12 + 8, t [0], t [1]);

    for (const auto at : obj_waits)
      if (Peek (player + at, t [0]) && t [0] > 0.0f && t [0] < 1e5f)
        use (std::format ("wait +{:X}", at), player + at, 0.0f, t [0]);
  }

  using Use_pfn = int64_t (__fastcall *)(void* manager, int id, float scale);

  bool
  CallUse (Use_pfn use, void* manager, int id)
  {
    __try
    {
      use (manager, id, 1.0f);
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
  }

  // As from the item menu: one of it, used by the player
  bool
  UseItem (int id)
  {
    static uint8_t* const caller = SK_FAR_Input_FindPattern ("Item use", "8B 10 85 D2 78 ?? F3 0F 10 15 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? 48 83 C4 28 E9");

    if (caller == nullptr)
      return false;

    const auto target = [](uint8_t* rel) { return rel + 4 + *reinterpret_cast <int32_t *> (rel); };

    return CallUse (reinterpret_cast <Use_pfn> (target (caller + 26)), target (caller + 17), id);
  }

  // Each frame of an item: false once its timers have run out
  bool
  ItemFrame (uintptr_t player, float step)
  {
    const LONGLONG now = SK_QueryPerf ().QuadPart;

    if (item.begun == 0)
    {
      item = { };
      item.begun = now;

      if (! UseItem (test.items [test.move]))
        SK_LOGi0 (L"Move test: item %d could not be used", test.items [test.move]);
    }

    else
    {
      item.frames++;
      item.game += step / 60.0;
    }

    const double t   = static_cast <double> (now - item.begun) / static_cast <double> (SK_PerfFreq);
    size_t       run = 0;

    for (auto& timer : item.timers)
      if (timer.ended < 0.0)
        timer.ended = t;                       // (Unless it is still there below)

    EachTimer (player, [&](const std::string& name, uintptr_t, float length, float left)
    {
      ++run;

      for (auto& timer : item.timers)
      {
        if (timer.name == name)
        {
          timer.last  = left;
          timer.to    = t;
          timer.ended = -1.0;
          return;
        }
      }

      item.timers.push_back ({ name, length, left, left, t, t });
    });

    return run != 0 || t < 1.0;
  }

  void
  WriteItem (void)
  {
    const double t = static_cast <double> (SK_QueryPerf ().QuadPart - item.begun) / static_cast <double> (SK_PerfFreq);

    if (test.out != nullptr)
    {
      for (const auto& timer : item.timers)
      {
        const double ran = timer.to - timer.from;

        fprintf ( test.out, "%d\t%d\t%.1f\t%s\t%.2f\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\n", test.items [test.move], test.rates [test.rate], item.frames / std::max (t, 0.001),
                    timer.name.c_str (), timer.length, timer.first, timer.last, ran > 0.0 ? (timer.first - timer.last) / ran : 0.0, timer.ended, item.game / std::max (t, 0.001) );
      }

      if (item.timers.empty ())
        fprintf (test.out, "%d\t%d\t%.1f\tnone\n", test.items [test.move], test.rates [test.rate], item.frames / std::max (t, 0.001));

      fflush (test.out);
    }

    item.begun = 0;

    // What is left of them ends now, in the game's own way
    if (const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()); player != 0)
    {
      EachTimer (player, [](const std::string& name, uintptr_t at, float, float)
      {
        const float little = 0.001f;

        if (! name.starts_with ("wait"))
          Poke (at, &little, sizeof (little));
      });
    }
  }

  void
  Write (void)
  {
    if (! test.items.empty ())
      return WriteItem ();

    if (test.out == nullptr)
      return;

    const auto& m = test.moves [test.move];

    for (const auto& r : test.rows)
    {
      fprintf ( test.out, "%s\t%d\t%d\t%.5f\t%.4f\t%.4f\t%.4f\t%.4f\t%.4f\t%x/%x\t%.15s\t%x\t%d\t%.3f\t%.3f\t%.3f\t%d\t%d\t%.3f\t%.3f\t%.3f\t%.4f/%d/%d\t%.4f/%d/%d/%d/%d\t%.5f",
                  m.name.c_str (), test.rates [test.rate], test.rep, r.t, r.step, r.x, r.y, r.z, r.yaw, r.state, r.sub, r.motion, r.buttons, r.hp,
                    r.pod [0], r.pod [1], r.pod [2], r.foe_hp, r.foe_state, r.foe [0], r.foe [1], r.foe [2],
                    r.stop.speed, r.stop.left, r.stop.delay, r.foe_stop.speed, r.foe_stop.left, r.foe_stop.delay, r.foe_queue [1], r.foe_queue [0], r.wall );

      for (size_t i = 0; i < std::min (test.fields.size () + test.foe_fields.size (), std::size (r.fields)); ++i)
        fprintf (test.out, "\t%.4f", r.fields [i]);

      fputc ('\n', test.out);
    }

    fflush (test.out);

    if (test.objs != nullptr)
    {
      const float end = test.rows.empty () ? 0.0f : test.rows.back ().t;

      for (const auto& thing : test.things)
        fprintf (test.objs, "%s\t%d\t%d\t%x\t%x\t%.4f\t%.4f\t%s\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\n", m.name.c_str (), test.rates [test.rate], test.rep, thing.id, thing.handle, thing.first, thing.last,
                   thing.last >= end ? (thing.before ? "always" : "stays") : thing.before ? "was there" : "gone", thing.pos [0], thing.pos [1], thing.pos [2], thing.at [0], thing.at [1], thing.at [2]);

      fflush (test.objs);
    }
  }
}

namespace
{
  constexpr const char* usage = "moves run <file> [char:2B|9S|A2] [weapons:<light>,<heavy>[,<light>,<heavy>]] [rates:60,120] [reps:<n>] [foe:<m> [em:<name>] [kind:<n>] [level:<n>] [hold:0]] [uneven:<ms>] [fields:<hex>,...] [foefields:<hex>,...] [tag:<text>] (one after the other) | moves items <id>[,<id>...] [watch:<s>] [char:] [rates:] [reps:] [tag:] | moves stop (all of them) | moves status";

  // The rest of a "run" line
  std::string
  Start (std::istringstream& words)
  {
    std::string name, who = "2B";

    words >> name;

    const bool items = name == "items:";       // (moves items ...)

    if (items)
      words >> name;

    std::vector <int> weapons, rates = { 60, 120 };

    test.reps   = 4;
    test.foe_at = 0.0f;
    test.em     = "em0000";
    test.level  = 50;
    test.kind   = 0;
    test.uneven = 0.0f;
    test.hold   = true;
    test.tag    = "";
    test.watch  = 6.0f;
    test.items.clear ();
    test.fields.clear ();
    test.foe_fields.clear ();

    const auto offsets = [](const std::string& text)
    {
      std::vector <ptrdiff_t> out;
      std::istringstream      list (text);

      for (std::string n; std::getline (list, n, ','); )
        out.push_back (static_cast <ptrdiff_t> (strtoll (n.c_str (), nullptr, 16)));

      return out;
    };

    const auto numbers = [](const std::string& text)
    {
      std::vector <int>  out;
      std::istringstream list (text);

      for (std::string n; std::getline (list, n, ','); )
        out.push_back (atoi (n.c_str ()));

      return out;
    };

    for (std::string word; words >> word; )
    {
      const size_t      colon = word.find (':');
      const std::string key   = word.substr (0, colon), value = colon == std::string::npos ? "" : word.substr (colon + 1);

      if      (key == "char")    who         = value;
      else if (key == "weapons") weapons     = numbers (value);
      else if (key == "rates")   rates       = numbers (value);
      else if (key == "reps")    test.reps   = std::clamp (atoi (value.c_str ()), 1, 100);
      else if (key == "foe")     test.foe_at = static_cast <float> (atof (value.c_str ()));
      else if (key == "em")      test.em     = value;
      else if (key == "kind")    test.kind   = atoi (value.c_str ());
      else if (key == "level")   test.level  = atoi (value.c_str ());
      else if (key == "hold")    test.hold   = value != "0";
      else if (key == "uneven")  test.uneven = std::clamp (static_cast <float> (atof (value.c_str ())), 0.0f, 100.0f);
      else if (key == "tag")     test.tag    = value;
      else if (key == "fields")    test.fields     = offsets (value);
      else if (key == "foefields") test.foe_fields = offsets (value);
      else if (key == "watch")   test.watch  = std::clamp (static_cast <float> (atof (value.c_str ())), 1.0f, 600.0f);
      else
        return usage;
    }

    if ((who != "2B" && who != "9S" && who != "A2") || name.empty () || rates.empty ())
      return usage;

    if (test.tag.empty ())
      test.tag = who;

    std::vector <move_s> moves;

    if (items)
    {
      for (const int id : numbers (name))
      {
        move_s m;
        m.name = std::format ("item {}", id);
        m.events.push_back ({ test.watch, event_s::end });

        moves.push_back      (m);
        test.items.push_back (id);
      }

      if (moves.empty ())
        return usage;
    }

    else if (const auto why = ReadMoves (std::wstring (SK_GetConfigPath ()) + L"FAR Tests\\" + SK_UTF8ToWideChar (name).c_str () + L".txt", moves); ! why.empty ())
      return why;

    if (const auto why = ReadSave (who, weapons); ! why.empty ())
      return why;

    if (! SK_FAR_DebugTools_Robot (true))
      return "A test script runs already";

    test.file = std::wstring (SK_GetConfigPath ()) + L"logs\\far_moves_" + SK_UTF8ToWideChar (test.tag).c_str () + L".tsv";
    test.out  = _wfopen (test.file.c_str (), L"wb");

    if (test.out == nullptr)
    {
      SK_FAR_DebugTools_Robot (false);
      return "Cannot write " + SK_WideCharToUTF8 (test.file);
    }

    item.begun = 0;

    if (items)
      fputs ("item\trate\tfps\ttimer\tlength\tfirst\tlast\tper_second\tended\tgame_speed\n", test.out);
    else
    fputs ( "move\trate\trep\tt\tstep\tx\ty\tz\tyaw\tstate\tmotion\tbuttons\thp\tpod_x\tpod_y\tpod_z\tfoe_hp\tfoe_state\tfoe_x\tfoe_y\tfoe_z\tstop\tfoe_stop\twall", test.out );

    if (! items)
    {
      for (const auto at : test.fields)     fprintf (test.out, "\t+%llx",    static_cast <long long> (at));
      for (const auto at : test.foe_fields) fprintf (test.out, "\tfoe+%llx", static_cast <long long> (at));

      fputc ('\n', test.out);

      test.objs = _wfopen ((std::wstring (SK_GetConfigPath ()) + L"logs\\far_objs_" + SK_UTF8ToWideChar (test.tag).c_str () + L".tsv").c_str (), L"wb");

      if (test.objs != nullptr)
        fputs ("move\trate\trep\tid\thandle\tfirst\tlast\tend\tx\ty\tz\tlast_x\tlast_y\tlast_z\n", test.objs);
    }

    test.moves = std::move (moves);
    test.rates = std::move (rates);
    test.who   = who;
    test.move  = test.rate = 0;
    test.rep   = test.late = 0;
    test.stop  = false;
    test.begun = GetTickCount64 ();
    test.saved_fps = __target_fps;

    Step (step_e::enter);

    return std::format ("{} moves x {} x {} rates with {}: {}", test.moves.size (), test.reps, test.rates.size (), who, SK_WideCharToUTF8 (test.file));
  }
}

bool
SK_FAR_MoveTest_UseItem (int id)
{
  return UseItem (id);
}

// On the game's thread as each of its time steps begins: what the last one did is there to read, and what
//   the gamepad says now is what the next one gets
void
SK_FAR_MoveTest_Step (void)
{
  if (test.step == step_e::idle && ! test.waits)
    return;

  std::scoped_lock lock (test.lock);

  if (test.step == step_e::idle)
  {
    if (! test.queue.empty ())
    {
      std::istringstream words (test.queue.front ());
      test.queue.pop_front ();

      SK_LOGi0 (L"Move test: %hs", Start (words).c_str ());
    }

    test.waits = ! test.queue.empty ();
    return;
  }

  if (test.stop.exchange (false))
    return End ("stopped");

  // Frames that take turns at a long and a short time, as on a busy PC
  if (test.uneven > 0.0f && test.rate > 0 && (test.step == step_e::rest || test.step == step_e::play) && (test.waited = ! test.waited))
  {
    const LONGLONG until = SK_QueryPerf ().QuadPart + static_cast <LONGLONG> (test.uneven * 0.001 * static_cast <double> (SK_PerfFreq));

    while (SK_QueryPerf ().QuadPart < until)
      YieldProcessor ();
  }

  const auto& g    = SK_FAR_Game_Globals ();
  const float step = g.timer != nullptr && g.timer_get != nullptr ? g.timer_get (g.timer) : 1.0f; // in 1/60 s

  test.since += step / 60.0;

  const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

  row_s row = { };

  const bool seen = player != 0 && Peek (player + obj_pos, row.x) && Peek (player + obj_pos + 4, row.y) && Peek (player + obj_pos + 8, row.z) &&
                    Peek (player + obj_yaw, row.yaw) && Peek (player + obj_state, row.state) && Peek (player + obj_state + 4, row.sub);

  const float here [3] = { row.x, row.y, row.z };
  const float speed    = seen && step > 0.0f ? std::hypot (std::hypot (row.x - test.last [0], row.z - test.last [2]), row.y - test.last [1]) * 60.0f / step
                                             : 1e9f;
  memcpy (test.last, here, sizeof (here));

  test.still = seen && row.state == 0 && speed < 0.05f ? test.still + step / 60.0 : 0.0;

  switch (test.step.load ())
  {
    case step_e::enter:
      if (! SK_FAR_DebugTools_DebugRoomWith (test.image))
        return End ("the Debug Room did not start");

      Step (step_e::load);
      break;

    // (The time step rests while the game loads: a long gap, or the player gone)
    case step_e::load:
      if (test.since > 1.0)
        Step (step_e::settle);
      break;

    case step_e::settle:
      if (test.still > 2.0 && test.since > 6.0 && std::hypot (row.x - home_x, row.z - home_z) < 60.0f)
      {
        test.ground = row.y;
        LimitTo (static_cast <float> (test.rates [test.rate]));
        test.saved_invulnerable = SK_FAR_DebugTools_Invulnerable (true);

        if (test.foe_at > 0.0f)
        {
          SK_GetCommandProcessor ()->ProcessCommandLine ("FAR.Debug flag 0x41 on"); // (Enemies always on standby)
          SK_GetCommandProcessor ()->ProcessCommandLine (std::format ("FAR.Debug spawn {} {} {} 1 {}", test.em, test.kind, test.level, test.foe_at).c_str ());
        }

        Step (test.foe_at > 0.0f ? step_e::spawn : step_e::home);
      }

      else if (test.since > 90.0)
        return End ("the player never came to rest in the Debug Room");
      break;

    case step_e::spawn:
      Find (here);

      if (test.foe != 0 && test.since > 3.0)
        Step (step_e::home);

      else if (test.since > 20.0)
        return End ("no enemy came");
      break;

    case step_e::home:
      Rest ();

      if (test.still > 0.2 || test.since > 8.0)
      {
        if (test.still <= 0.2)
          test.late++;

        const float to [3] = { home_x, test.ground + 0.02f, home_z };

        SK_FAR_DebugTools_PutPlayer (to, home_yaw);
        Step (step_e::rest);
      }
      break;

    case step_e::rest:
      // (The rate settles, and the Pod comes along)
      if (test.since > 0.9 && (test.still > 0.4 || test.since > 6.0))
      {
        Find (here);

        test.t    = 0.0;
        test.over = -1.0;
        test.next = 0;
        test.rows.clear ();
        test.rows.reserve (6000);
        test.things.clear ();
        test.clock = SK_QueryPerf ().QuadPart;

        Things (0.0f, true);

        Step (step_e::play);
      }

      PutFoe (test.since < 0.6);

      if (test.step != step_e::play)
        break;

      [[fallthrough]];

    case step_e::play:
    {
      const auto& m = test.moves [test.move];

      if (! test.rows.empty ())
        test.t += step / 60.0;

      while (test.next < m.events.size () && m.events [test.next].at <= test.t + step / 240.0)
      {
        const auto& e = m.events [test.next++];

        switch (e.what)
        {
          case event_s::stick: test.sx = e.x; test.sy = e.y;  break;
          case event_s::down:  test.buttons |=  e.button;     break;
          case event_s::up:    test.buttons &= ~e.button;     break;
          case event_s::pod:   SK_FAR_SceneRunner_PodProgram (static_cast <int> (e.button)); break;
          case event_s::equip: Equip (static_cast <int> (e.button)); break;
          case event_s::mortal: SK_FAR_DebugTools_Invulnerable (e.button == 0); break;
          case event_s::own:    SK_FAR_DebugTools_SetToken (e.button == 2 ? "own_podC" : "own_podB"); break;
          case event_s::chip:  Chip (static_cast <int> (e.button), static_cast <int> (e.x)); break;
          case event_s::poke:  if (player != 0) Poke (player + e.button, &e.x, sizeof (e.x)); break;
          case event_s::pokei: if (const auto n = static_cast <int32_t> (e.x); player != 0) Poke (player + e.button, &n, sizeof (n)); break;
          case event_s::foei:  if (const auto n = static_cast <int32_t> (e.x); test.foe != 0) Poke (test.foe + e.button, &n, sizeof (n)); break;
          case event_s::control: Control (player); break;
          case event_s::stun:  Hack (true,  e.x); break;
          case event_s::burn:  Hack (false, e.x); break;
          case event_s::end:   test.over = test.t;            break;
        }
      }

      if (test.hold)
        PutFoe (false);

      if (! test.items.empty ())
      {
        test.rows.resize (1);                  // (The time goes on)

        if (! ItemFrame (player, step))
          test.over = test.t;

        if (test.over < 0.0)
          break;

        Write ();
      }

      else
      {
      row.t       = static_cast <float> (test.t);
      row.step    = step;
      row.buttons = test.buttons;

      Peek     (player + obj_hp, row.hp);
      PeekStop (player,          row.stop);

      if (test.pod != 0)
        PeekBytes (test.pod + obj_pos, row.pod, sizeof (row.pod));

      if (test.foe != 0)
      {
        PeekBytes (test.foe + obj_pos, row.foe, sizeof (row.foe));
        Peek      (test.foe + obj_hp,    row.foe_hp);
        Peek      (test.foe + obj_state, row.foe_state);
        PeekStop  (test.foe,             row.foe_stop);
        Peek      (test.foe + 0x6178,    row.foe_queue [0]);
        Peek      (test.foe + 0x6174,    row.foe_queue [1]);
      }

      row.wall = static_cast <float> (static_cast <double> (SK_QueryPerf ().QuadPart - test.clock) / static_cast <double> (SK_PerfFreq));

      size_t field = 0;

      for (const auto at : test.fields)
        if (field < std::size (row.fields))
          Peek (player + at, row.fields [field++]);

      for (const auto at : test.foe_fields)
        if (field < std::size (row.fields))
          Peek (test.foe + at, row.fields [field++]);

      Things (row.t, false);

      strncpy_s (row.motion, SK_FAR_FightLog_Motion (player).c_str (), _TRUNCATE);

      if (seen)
        test.rows.push_back (row);

      // The stick, from the way the player faced to the way the camera looks
      float pos [3] = { }, cam [3] = { }, look [3] = { }, x = 0.0f, y = 0.0f;

      if ((test.sx != 0.0f || test.sy != 0.0f) && SK_FAR_DebugTools_RobotSees (pos, cam, look))
      {
        const float ax = std::sin (home_yaw), az = std::cos (home_yaw);      // ahead, and to the right of it as
        const float dx = ax * test.sy - az * test.sx,                        //   the camera sees it from behind
                    dz = az * test.sy + ax * test.sx;
        float       fx = look [0] - cam [0], fz = look [2] - cam [2];

        if (const float f = std::hypot (fx, fz); f > 1e-3f)
        {
          fx /= f; fz /= f;

          y = dx * fx + dz * fz;
          x = dz * fx - dx * fz;
        }
      }

      SK_FAR_DebugTools_RobotPad (test.buttons, x, y, 0.0f);

      // (On until the player stands again)
      if (test.over < 0.0 || (test.still < 0.1 && test.t < test.over + 5.0))
        break;

      Write ();
      }

      Rest  ();
      Step  (step_e::home);

      if (++test.rep >= test.reps)
      {
        test.rep = 0;

        if (++test.move >= test.moves.size ())
        {
          test.move = 0;

          if (++test.rate >= test.rates.size ())
            return End ("done");

          LimitTo (static_cast <float> (test.rates [test.rate]));
        }
      }
    } break;

    default:
      break;
  }
}

void
SK_FAR_MoveTest_Shutdown (void)
{
  std::scoped_lock lock (test.lock);

  if (test.step != step_e::idle)
    End ("FAR was unloaded");
}

std::string
SK_FAR_MoveTest_Command (const std::string& args)
{
  std::istringstream words (args);
  std::string        cmd;

  words >> cmd;

  std::scoped_lock lock (test.lock);

  if (cmd == "stop")
  {
    test.queue.clear ();
    test.waits = false;
    test.stop  = test.step != step_e::idle;
    return "Stopping";
  }

  if (cmd == "status")
    return ( test.step == step_e::idle ? test.result
                                       : std::format ( "{}: {} FPS, move {} of {} ({}), {} of {}, step {} for {:.1f} s, {} not at rest in time", test.tag,
                                                         test.rates [test.rate], test.move + 1, test.moves.size (), test.moves [test.move].name,
                                                           test.rep + 1, test.reps, static_cast <int> (test.step.load ()), test.since, test.late ) ) +
           std::format ("; {} more wait", test.queue.size ());

  if (cmd != "run" && cmd != "items")
    return usage;

  const std::string line = (cmd == "items" ? "items:" : "") + args.substr (args.find (cmd) + cmd.size ());

  if (test.step != step_e::idle || ! test.queue.empty ())
  {
    test.queue.emplace_back (line);
    test.waits = true;
    return std::format ("Number {} in the queue", test.queue.size ());
  }

  std::istringstream rest (line);

  return Start (rest);
}
