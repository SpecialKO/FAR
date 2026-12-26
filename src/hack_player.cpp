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
// NieR:Automata - the hacking player (part of the FAR plug-in)
//
//   A debugging aid (FAR.Debug hackplay): plays the Arcade's hacking games as a player does, at several
//     frame rates, to compare them.  It aims at the enemies and fires, keeps out of the way of what they
//       fire, goes around the walls, and leaves the core for last.  The ship takes damage as always: three
//         hits and the game is lost, and tried again.
//
//   hackplay <games> [fps:60,120,60] [tries:<n>] [tag:<text>] [rec] | hackplay stop | hackplay status
//
//     games  1-48, or 1,5,20-23
//     fps    each game is played at these rates in turn, until it is won, tries times at most
//     rec    also records every entity's path (logs\far_entity_track_<tag>_<game>_<rate>_<try>.csv)
//
//   It decides 60 times a second at any frame rate, so more frames give it no advantage.  Each decision
//     tries out where the ship could go: 16 directions, for a short, a longer and the whole time, against
//       where the bullets and enemies will be in the next second.  The way comes from a grid of half
//         metres: the nearest place that sees the target.
//
//   What it writes: logs\far_hackplay_<tag>.tsv, a line for each game played (won or lost, how long, the
//     hits and what was nearest at each, what was fired), and far_hackplay_<tag>_enemies.tsv, one for each
//       enemy (when it came and went, how far it moved, how often it fired).
//
//   The scene runner's robot (scene_runner.cpp) also uses it for the story's digital worlds, as the ship or
//     in person: it maps the platforms with rays, reads the nodes, and goes to the zones the scripts wait
//       for and wherever it has not been yet.  Those runs go to logs\far_hackworld.tsv and _enemies.tsv.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"HackPlay"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <deque>
#include <format>
#include <mutex>
#include <queue>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
  constexpr ptrdiff_t obj_pos    = 0x50,
                      obj_yaw    = 0x94,
                      obj_flags  = 0x598,        // 20h: shielded, nothing hurts it
                      obj_step   = 0x674,        // a bullet's: 1 on its way, 2 spent
                      obj_hp     = 0x858,
                      pl_hits    = 0x128EC;      // the player's: hits the ship can still take

  constexpr uint32_t  id_ship    = 0x40010,
                      id_core    = 0x4002A,
                      id_bullet  = 0x40002,
                      id_node    = 0x4002E,      // a digital world's: read with Y held
                      id_cube    = 0x40015,      // the black ones that fill a game's stage: two shots each
                      id_small   = 0xC500A;      // the small stage, 8.5 x 7 m; the others: 17 x 14 m

  constexpr float     ship_speed = 6.0f,         // metres a second
                      shot_speed = 12.0f,
                      ship_size  = 0.30f,        // for the walls
                      cell       = 0.5f;

  constexpr int       cells_x    = 34,
                      cells_z    = 28;

  struct vec_s
  {
    float x = 0.0f, z = 0.0f;

    vec_s operator+ (const vec_s& o) const { return { x + o.x, z + o.z }; }
    vec_s operator- (const vec_s& o) const { return { x - o.x, z - o.z }; }
    vec_s operator* (float f)        const { return { x * f,   z * f   }; }
    float length    (void)           const { return std::hypot (x, z);    }
  };

  // An enemy, one of the walls' blocks, a bullet, or one of the ship's shots
  struct thing_s
  {
    uint32_t handle  = 0, id = 0;
    vec_s    pos, vel, last;                     // last: where it was at the last decision
    float    yaw     = 0.0f;
    int      hp      = 0;
    double   last_at = 0.0;
    uint64_t seen    = 0;                        // the step it was last there
    bool     live    = false;                    // a bullet on its way
    bool     shield  = false;

    // Its story
    vec_s    first;
    int      hp_first = 0, fired = 0;
    float    way      = 0.0f;
    double   born     = 0.0, died = -1.0, hurt = -1.0, woke = -1.0; // woke: its first shot
    double   skip     = 0.0;                     // the robot leaves it alone until then

    bool block (void) const { return (id >> 12) == 0xF5; }
    bool harms (void) const { return id == 0xF5101; }  // a block that hurts the ship that touches it
  };

  enum class step_e { idle, wait, begin, play, after };

  struct hackplay_s
  {
    std::mutex            lock;
    std::atomic <step_e>  step = step_e::idle;
    std::atomic <bool>    stop = false;

    std::vector <int>     games;
    std::vector <float>   rates;
    int                   tries = 3;
    bool                  rec   = false;
    std::string           tag;

    size_t                game = 0, rate = 0;
    int                   attempt = 0, starts = 0;
    double                since = 0.0;            // the step's start
    float                 saved_fps = 0.0f;
    bool                  saved_invulnerable = false;

    FILE*                 out     = nullptr;
    FILE*                 enemies = nullptr;
    std::string           result  = "Nothing played yet";
    int                   won = 0, lost = 0;

    // The game being played
    std::unordered_map <uint32_t, thing_s> things; // by handle
    std::vector <thing_s> gone;
    std::vector <std::string> hits;
    uintptr_t             ship = 0;
    vec_s                 pos, half, dir, aim;     // half: the stage's size from its middle
    float                 heading = 0.0f;         // where the ship faces: its shots go there
    bool                  fire    = false;        // what it faces is worth a shot (see Decide)
    uint64_t              firing  = 0;            // the frames it fired in
    double                begun = 0.0, now = 0.0, decided = 0.0, played = 0.0;
    double                last_kill = 0.0, core_died = -1.0;
    uint64_t              steps = 0, frames = 0;
    uint32_t              target = 0;
    double                target_at = 0.0;         // since when, or since it was last hurt
    int                   left = 3, bullets = 0, shots = 0, killed = 0, blocks = 0;
    bool                  flat = false;                       // it decides for one of the story's flat games
    std::vector <vec_s>   path;

    struct near_s { double at; float bullet, body, block; uint32_t who; };
    std::deque <near_s>   close;                   // what was nearest in the last steps
  } play;

  double
  Now (void)
  {
    return static_cast <double> (SK_QueryPerf ().QuadPart) / static_cast <double> (SK_PerfFreq);
  }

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
  SetHits (int32_t left)
  {
    __try                                { *reinterpret_cast <volatile int32_t *> (reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) + pl_hits) = left; }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
  }

  void
  Limit (float fps)
  {
    SK_GetCommandProcessor ()->ProcessCommandLine (std::format ("FAR.Debug fps {:.0f}", fps).c_str ());
  }

  // Whether the game was won: the flags its end sets (exe+11EA244 bit 23)
  bool
  Won (void)
  {
    static uint8_t* const site = SK_FAR_Input_FindPattern ( "Hacking game end",
      "48 83 EC 38 83 3D ?? ?? ?? ?? 00 0F 85 ?? ?? ?? ?? 83 3D ?? ?? ?? ?? 01 8B 05" );

    int32_t  disp  = 0;
    uint32_t flags = 0;

    return site != nullptr && Peek (reinterpret_cast <uintptr_t> (site) + 26, disp) &&
           Peek (reinterpret_cast <uintptr_t> (site) + 30 + disp, flags) && (flags & 0x800000) != 0;
  }

  void
  Step (step_e step)
  {
    play.step  = step;
    play.since = Now ();
  }

  ////////////////////////////////////////////////////////////////////////////
  // The story's digital worlds (the scene runner's robot): platforms far larger than a hacking game's
  //   stage, with nodes to read (Y held), walls to shoot through and groups of enemies on the way, for
  //     the ship and for a character who walks there in person
  //
  //   What is floor and what is a wall comes from the game's own world rays, a cell of half a metre at a
  //     time from where the ship is, a part of it each frame and all of it again every few seconds: more
  //       of it unfolds as the story goes on.
  ////////////////////////////////////////////////////////////////////////////

  struct world_s
  {
    uint64_t frame = 0, frames = 0; // the game's frame it began at, and how many since (also those the robot fights on foot)
    struct spot_s
    {
      vec_s pos;
      float y      = 0.0f;
      int   to [4] = { -1, -1, -1, -1 };         // +x, -x, +z, -z: where that leads
    };

    struct map_s
    {
      std::vector <spot_s>              spots;
      std::unordered_map <int64_t, int> at;
      size_t                            next = 0;
    };

    struct node_s
    {
      vec_s    pos;
      uint64_t seen  = 0;
      int      tries = 0;
      double   skip  = 0.0;
    };

    enum class goal_e { none, fight, node, zone, look };

    bool                  on = false, person = false, moved = false;
    float                 y  = 0.0f;
    double                since = 0.0, last = 0.0, planned = 0.0, mapped = 0.0;

    map_s                 map, draft;            // the one in use, and the next one
    std::vector <float>   cost;                  // from the ship to each spot of the map
    std::vector <int>     from;
    std::vector <uint8_t> block;                 // 1: a wall to shoot down stands there, 2: one that stays

    std::array <std::unordered_set <int64_t>, 3> been; // what it was near, by how near
    double                rounds = 0.0;          // nothing new since then

    std::unordered_map <uint32_t, node_s> nodes;
    struct zone_s
    {
      double              skip  = 0.0;   // it was there: not again until then
      int                 times = 0;
    };

    std::unordered_map <uint32_t, zone_s> zones;

    goal_e                goal = goal_e::none;
    uint32_t              goal_id = 0;
    vec_s                 goal_at;
    double                there = 0.0, pressed = 0.0;
    uint32_t              held   = 0;     // the node Y was last held at, and when: read once it is gone
    double                held_at = 0.0;

    // A corridor full of cubes, a metre each, with the core at its end (9S's way into the factory: 5 x 21
    //   of them, black and white, and half a minute).  See Tunnel
    struct lane_s
    {
      bool     on    = false, hard = false;      // hard: the white ones stay
      int      x0    = 0, x1 = 0, z0 = 0, z1 = 0;
      vec_s    core;
      uint32_t at    = 0;                        // the cube it shoots at, how much of it is left, since when
      int      hp    = 0;
      double   since = 0.0;
    } lane;

    int                   arena = 0, shields = 0; // a game's stage: how many are there, and with a shield (Arena)

    uint32_t              wall = 0;              // the block it shoots at, how much of it is left, since when
    int                   wall_hp = 0;
    double                wall_at = 0.0;

    // Its story
    int                   read = 0, visits = 0;
    float                 way  = 0.0f;
    vec_s                 was;
  } world;

  constexpr float near_by [3] = { 6.0f, 2.5f, 1.2f };

  int64_t
  CellAt (const vec_s& p);

  ////////////////////////////////////////////////////////////////////////////
  // What is there
  ////////////////////////////////////////////////////////////////////////////

  // A block, a metre wide and turned as it is: whether a place is within it, or closer than so much, t
  //   seconds from now
  bool
  InBlock (const thing_s& block, const vec_s& p, float margin, float t = 0.0f)
  {
    const vec_s d = p - block.pos - block.vel * t;

    if (std::abs (d.x) + std::abs (d.z) > 2.0f * (0.75f + margin))
      return false;

    const float s = std::sin (block.yaw), c = std::cos (block.yaw);

    return std::abs (d.x * c - d.z * s) < 0.5f + margin && std::abs (d.x * s + d.z * c) < 0.5f + margin;
  }

  // Whether the ship can not be there; more: how far it keeps from the blocks that harm it
  bool
  Walled (const vec_s& p, float margin, float more = 0.0f, float t = 0.0f)
  {
    // (The corridor's own floor: the map is a few seconds old, and has none where a cube was)
    if (world.on && world.lane.on)
    {
      const auto& l = world.lane;

      if (p.x < l.x0 - 0.5f + margin || p.x > l.x1 + 0.5f - margin || p.z < l.z0 - 0.5f + margin || p.z > l.z1 + 3.0f)
        return true;

      for (const auto& [handle, b] : play.things)
        if (b.id == id_cube && b.seen == play.steps && InBlock (b, p, margin, t))
          return true;
    }

    else if (world.on)
    {
      const auto floor = [&](float x, float z) { return world.map.at.contains (CellAt ({ p.x + x, p.z + z })); };

      if (! (floor (0.0f, 0.0f) && floor (margin, 0.0f) && floor (-margin, 0.0f) && floor (0.0f, margin) && floor (0.0f, -margin)))
        return true;
    }

    else if (std::abs (p.x) > play.half.x - margin || std::abs (p.z) > play.half.z - margin)
      return true;

    for (const auto& [handle, b] : play.things)
      if (b.block () && InBlock (b, p, margin + (b.harms () ? more : 0.0f), t))
        return true;

    return false;
  }

  // Whether a shot gets from one place to another; the block in its way
  bool
  Sees (const vec_s& from, const vec_s& to, const thing_s** which = nullptr)
  {
    const vec_s d     = to - from;
    const float far_  = d.length ();
    const int   count = static_cast <int> (far_ / 0.2f);

    for (int i = 1; i < count; ++i)
    {
      const vec_s p = from + d * (static_cast <float> (i) / static_cast <float> (count));

      for (const auto& [handle, t] : play.things)
      {
        if (t.block () && InBlock (t, p, 0.12f) && ! InBlock (t, to, 0.05f))
        {
          if (which != nullptr)
            *which = &t;

          return false;
        }
      }
    }

    return true;
  }

  void
  Write (const thing_s& t)
  {
    if (play.enemies == nullptr)
      return;

    fprintf ( play.enemies, "%d\t%.0f\t%d\t%05x\t%.3f\t%.3f\t%d\t%d\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\n", play.games [play.game], play.rates [play.rate], play.attempt,
                t.id, t.born, t.died, t.hp_first, t.fired, t.way, t.first.x, t.first.z, t.pos.x, t.pos.z );
  }

  void
  Look (void)
  {
    const double at    = play.now - play.begun;
    const double since = play.now - play.decided;

    struct user_s { double at; std::vector <uint32_t> fresh; } user = { at, { } };

    play.steps++;

    SK_FAR_SceneRunner_EachEntity ([](const SK_FAR_Entity& e, void* data)
    {
      auto& u = *static_cast <user_s *> (data);

      // (Some are of a class of their own, as Et001a, and the core has its shield until they are gone too)
      const bool enemy  = strcmp (e.type, ".?AVHackingEnemy@@") == 0 || (e.id > id_ship && e.id < 0x40040) || (world.on && (e.id >> 16) == 2);
      const bool bullet = e.id == id_bullet && strncmp (e.name, "Et", 2) == 0;
      const bool shot   = strcmp (e.name, "pl0000") == 0;

      if (e.id == id_ship)
      {
        play.ship = e.obj;
        return;
      }

      if (e.id == id_small && strcmp (e.type, ".?AVBehaviorHackingStage@@") == 0)
        play.half = { 4.25f, 3.5f };

      if (world.on && e.id == id_node)
      {
        float at [3] = { };

        if (PeekBytes (e.obj + obj_pos, at, sizeof (at)))
        {
          auto& n = world.nodes [e.handle];

          n.pos  = { at [0], at [2] };
          n.seen = play.steps;
        }

        return;
      }

      if (! (enemy || bullet || shot))
        return;

      float    p [3] = { }, yaw = 0.0f;
      int      hp = 0, step = 0;
      uint32_t flags = 0;

      if (! (PeekBytes (e.obj + obj_pos, p, sizeof (p)) && Peek (e.obj + obj_yaw, yaw) && Peek (e.obj + obj_step, step)))
        return;

      if (enemy && ! (Peek (e.obj + obj_hp, hp) && hp > 0 && Peek (e.obj + obj_flags, flags)))
        return;

      // (Out of play: 4 km up.  In 9S's own memory two of the black cubes are kept there, right over the gap to the
      //   core: it took that for shut, and shot at them for a minute and a half)
      if (enemy && std::abs (p [1]) > 1000.0f)
        return;

      if (! enemy && step != 1)
        return;

      auto& t = play.things [e.handle];

      if (t.seen == 0 || (! enemy && ! t.live))    // (A spent bullet's place is used again)
      {
        t          = { };
        t.handle   = e.handle;
        t.id       = shot ? 1 : e.id;
        t.born     = u.at;
        t.first    = t.last = t.pos = { p [0], p [2] };
        t.hp_first = hp;
        t.hp       = hp;
        t.last_at  = play.now;

        if (bullet)
          t.vel = vec_s { std::sin (yaw), std::cos (yaw) } * 5.0f;

        if (! enemy)
          u.fresh.push_back (e.handle);
      }

      const vec_s was = t.pos;

      t.pos    = { p [0], p [2] };
      t.yaw    = yaw;
      t.seen   = play.steps;
      t.live   = ! enemy;
      t.shield = (flags & 0x20) != 0;
      t.way   += (t.pos - was).length ();

      if (hp < t.hp)
      {
        t.hurt      = u.at;
        world.moved = true;

        if (e.handle == play.target)
          play.target_at = play.now;
      }

      t.hp = hp;
    }, &user);

    // Who fired what is new: the nearest enemy
    for (const uint32_t handle : user.fresh)
    {
      const auto& b = play.things [handle];

      if (b.id == 1)
      {
        play.shots++;
        continue;
      }

      thing_s* owner = nullptr;
      float    best  = 2.0f;

      play.bullets++;

      for (auto& [other, t] : play.things)
      {
        if (t.live || t.block () || t.seen != play.steps)
          continue;

        if (const float d = (t.pos - b.pos).length (); d < best)
        {
          best  = d;
          owner = &t;
        }
      }

      if (owner != nullptr && owner->fired++ == 0)
        owner->woke = at;
    }

    // What is gone
    for (auto it = play.things.begin (); it != play.things.end (); )
    {
      auto& t = it->second;

      if (t.seen == play.steps)
      {
        ++it;
        continue;
      }

      if (t.live)
      {
        t.live = false;
      }

      else if (t.id != 1 && t.id != id_bullet)
      {
        t.died      = at;
        world.moved = true;

        if (t.block ())
          play.blocks++;

        else
        {
          play.killed++;
          play.last_kill = at;

          if (t.id == id_core)
            play.core_died = at;
        }

        play.gone.push_back (t);
        it = play.things.erase (it);
        continue;
      }

      // (Spent ones stay for a moment: their handle is used again)
      if (play.steps - t.seen > 600)
        it = play.things.erase (it);
      else
        ++it;
    }

    float p [3] = { };

    if (const uintptr_t who = world.person ? reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) : play.ship; who != 0 && PeekBytes (who + obj_pos, p, sizeof (p)))
    {
      play.pos = { p [0], p [2] };
      world.y  = p [1];
      Peek (who + obj_yaw, play.heading);
    }

    // What is nearest
    hackplay_s::near_s near_ = { at, 99.0f, 99.0f, 99.0f, 0 };

    for (const auto& [handle, t] : play.things)
    {
      if (t.id == 1 || (play.steps - t.seen > 1))
        continue;

      const float d = (t.pos - play.pos).length ();

      if      (t.id == id_bullet) near_.bullet = std::min (near_.bullet, d);
      else if (t.block ())        near_.block  = std::min (near_.block,  d);
      else if (d < near_.body)  { near_.body   = d; near_.who = t.id; }
    }

    play.close.push_back (near_);

    while (at - play.close.front ().at > 0.12)
      play.close.pop_front ();

    // (Each game begins with three, whatever was left in the last)
    if (int32_t left = 0; at < 0.1 && ! world.on && Peek (reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) + pl_hits, left) && left > 0 && left < 3)
      SetHits (3);

    // Hit: by what was nearest just before
    if (int left = 0; ! world.person && Peek (reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) + pl_hits, left) && left != play.left)
    {
      // (Set as the game starts)
      if (left < play.left && left >= 0 && at > 0.1)
      {
        float    bullet = 99.0f, body = 99.0f, block = 99.0f;
        uint32_t who    = 0;

        for (const auto& c : play.close)
        {
          bullet = std::min (bullet, c.bullet);
          block  = std::min (block,  c.block);

          if (c.body < body)
          {
            body = c.body;
            who  = c.who;
          }
        }

        play.hits.push_back (std::format ("{:.2f}: {} left, bullet {:.2f}, {:x} {:.2f}, block {:.2f}", at, left, bullet, who, body, block));

        if (world.on)
          SK_FAR_SceneRunner_Say (std::format ("digital world: hit at ({:.1f} {:.1f}), {}", play.pos.x, play.pos.z, play.hits.back ()));
      }

      play.left = left;
    }

    // Speeds, over the time between two decisions
    if (since > 0.0155)
    {
      for (auto& [handle, t] : play.things)
      {
        const double dt = play.now - t.last_at;

        if (t.seen != play.steps || dt < 0.012)
          continue;

        const vec_s v = (t.pos - t.last) * static_cast <float> (1.0 / dt);

        t.vel     = t.live ? v : t.vel * 0.7f + v * 0.3f;
        t.last    = t.pos;
        t.last_at = play.now;
      }
    }
  }

  ////////////////////////////////////////////////////////////////////////////
  // What to do
  ////////////////////////////////////////////////////////////////////////////

  // In a flat hacking game the machines of the real world are still there, 9S's own small one right beside the ship.
  //   (It shot at that one, all through the game's eleven seconds)
  bool
  Outside (const thing_s& t)
  {
    return play.flat && (t.id >> 16) != 4 && ! t.block ();
  }

  // The nearest enemy it can shoot at from where it is, or else the nearest; the core once it is alone
  const thing_s*
  Choose (bool& sees)
  {
    const thing_s* best = nullptr;
    float          cost = 1e9f;

    int others = 0;

    for (const auto& [handle, t] : play.things)
      others += ! (t.live || t.block () || t.id == id_core || t.id == 1 || t.id == id_bullet || t.seen != play.steps || Outside (t) || (world.on && (t.id >> 16) != 4));

    for (const auto& [handle, t] : play.things)
    {
      if (t.seen != play.steps || t.live || t.block () || t.id == 1 || t.id == id_bullet || Outside (t))
        continue;

      float d = (t.pos - play.pos).length ();

      // (In a digital world: those near.  The others wait until it gets there)
      //   (The mark for a shield counts for the core only: at the twelfth gate in the factory's machine the six around it
      //     have it too, but no shield to be seen, and die by one shot.  It left them all alone, for five minutes)
      //   (And the core once it is alone, from further away: its shield is gone then, the mark is not, and the gates
      //     stay shut as long as it lives)
      const bool alone = t.id == id_core && others == 0;

      if (world.on && (d > (alone ? 45.0f : 15.0f) || (t.shield && t.id == id_core && ! alone) || t.skip > play.now))
        continue;

      const bool clear = Sees (play.pos, t.pos);

      if (world.on && ! clear && d > (alone ? 45.0f : 9.0f))
        continue;

      if (! clear)                           d += 6.0f;
      if (t.id == id_core && others > 0)     d += 50.0f;
      if (t.shield)                          d += world.on ? 5.0f : 200.0f;
      if (t.skip > play.now)                 d += 40.0f;
      if (handle == play.target)             d -= 1.0f;

      // (Those there from the start keep the core's shield up, others come as long as it lasts)
      if (t.born < 1.0 && d < 50.0f && ! world.on) d -= 8.0f;

      if (d < cost)
      {
        cost = d;
        best = &t;
        sees = clear;
      }
    }

    return best;
  }

  // The way to the nearest place that sees the target: the next few metres of it
  bool
  FindWay (const thing_s& target)
  {
    static std::array <float, cells_x * cells_z> dist;
    static std::array <int,   cells_x * cells_z> from;
    static std::array <bool,  cells_x * cells_z> shut;

    const auto middle = [](int i) { return vec_s { (i % cells_x - cells_x / 2 + 0.5f) * cell, (i / cells_x - cells_z / 2 + 0.5f) * cell }; };
    const auto index  = [](const vec_s& p)
    {
      return std::clamp (static_cast <int> (std::floor (p.x / cell)) + cells_x / 2, 0, cells_x - 1) +
             std::clamp (static_cast <int> (std::floor (p.z / cell)) + cells_z / 2, 0, cells_z - 1) * cells_x;
    };

    dist.fill (1e9f);
    from.fill (-1);

    for (int i = 0; i < cells_x * cells_z; ++i)
      shut [i] = Walled (middle (i), ship_size * 0.8f, 0.25f);

    std::priority_queue <std::pair <float, int>, std::vector <std::pair <float, int>>, std::greater <>> open;

    const int start = index (play.pos);

    dist [start] = 0.0f;
    open.push ({ 0.0f, start });
    play.path.clear ();

    while (! open.empty ())
    {
      const auto [d, i] = open.top ();
      open.pop ();

      if (d > dist [i])
        continue;

      const vec_s p    = middle (i);
      const float away = (p - target.pos).length ();

      if (i != start && away > 1.6f && Sees (p, target.pos))
      {
        for (int k = i; k != start && k >= 0; k = from [k])
          play.path.push_back (middle (k));

        std::reverse (play.path.begin (), play.path.end ());
        return true;
      }

      for (int k = 0; k < 8; ++k)
      {
        static constexpr int step_x [] = { 1, -1, 0, 0, 1, 1, -1, -1 }, step_z [] = { 0, 0, 1, -1, 1, -1, 1, -1 };

        const int x = i % cells_x + step_x [k], z = i / cells_x + step_z [k];

        if (x < 0 || x >= cells_x || z < 0 || z >= cells_z)
          continue;

        const int n = x + z * cells_x;

        // (No corners are cut)
        if (shut [n] || (k > 3 && (shut [i % cells_x + step_x [k] + i / cells_x * cells_x] || shut [i % cells_x + z * cells_x])))
          continue;

        if (const float to = d + (k > 3 ? 0.707f : 0.5f); to < dist [n])
        {
          dist [n] = to;
          from [n] = i;
          open.push ({ to, n });
        }
      }
    }

    return false;
  }

  // Where to go: what each way would cost in the next second
  vec_s
  Dodge (const thing_s* target, bool sees)
  {
    constexpr int   count = 20;
    constexpr float dt    = 0.05f;

    struct foe_s { vec_s pos, vel; float hurts, near_; };

    static std::vector <foe_s> foes;
    foes.clear ();

    static std::vector <const thing_s *> harmful;
    harmful.clear ();

    for (const auto& [handle, t] : play.things)
    {
      if (t.block () && t.harms ())
        harmful.push_back (&t);

      if (t.id == 1 || t.seen != play.steps || t.block () || (world.lane.on && t.id == id_cube) || Outside (t))
        continue;

      if (t.live) foes.push_back ({ t.pos, t.vel, 0.62f, 1.25f });
      else        foes.push_back ({ t.pos, t.vel, 0.95f, 1.7f });
    }

    vec_s waypoint = play.pos;
    bool  walks    = false;

    if (target != nullptr ? (! sees && ! play.path.empty ()) : (world.on && ! play.path.empty ()))
    {
      waypoint = play.path [std::min <size_t> (play.path.size () - 1, world.on ? 5 : 2)];

      if (world.on && target == nullptr && play.path.size () <= 5 && (world.goal == world_s::goal_e::node || world.goal == world_s::goal_e::zone))
        waypoint = world.goal_at;

      walks    = true;
    }

    // Many games end after 20 s: closer, and with less time spent on keeping clear, the later it is
    const float late  = world.on ? 0.0f : std::clamp (static_cast <float> (play.now - play.begun - 6.0) / 6.0f, 0.0f, 1.0f);
    const float range = 3.0f - late * 0.8f, pull = 0.8f + late * 1.2f;

    float best = 1e9f;
    vec_s way;

    for (int c = 0; c <= 48; ++c)
    {
      const float angle = static_cast <float> (c % 16) * 0.3926991f;
      const vec_s dir   = c == 48 ? vec_s { } : vec_s { std::sin (angle), std::cos (angle) };
      const int   steps = c < 16 ? 3 : (c < 32 ? 8 : count);

      vec_s p    = play.pos;
      float cost = 0.0f;
      bool  hit  = false;

      // (What the last decision set goes on for a moment)
      for (int i = 0; i < count; ++i)
      {
        const vec_s move = i < steps ? dir * (ship_speed * dt) : vec_s { };
        const float t    = (i + 1) * dt;

        if (move.x != 0.0f || move.z != 0.0f)
        {
          if      (! Walled (p + move, ship_size, 0.0f, t))                      p = p + move;
          else if (! Walled (p + vec_s { move.x, 0.0f }, ship_size, 0.0f, t))    p.x += move.x;
          else if (! Walled (p + vec_s { 0.0f, move.z }, ship_size, 0.0f, t))    p.z += move.z;
        }

        for (const auto* b : harmful)
        {
          if (InBlock (*b, p, ship_size + 0.12f, t))
          {
            if (! hit)
              cost += 1000.0f * (1.3f - t);

            hit   = true;
            cost += 10.0f;
          }

          else if (InBlock (*b, p, ship_size + 0.4f, t))
            cost += 1.0f * (1.2f - t);
        }

        for (const auto& f : foes)
        {
          const vec_s d  = p - (f.pos + f.vel * t);
          const float d2 = d.x * d.x + d.z * d.z;

          if (d2 > f.near_ * f.near_)
            continue;

          const float away = std::sqrt (d2);

          if (away < f.hurts)
          {
            if (! hit)
              cost += 1000.0f * (1.3f - t);

            hit   = true;
            cost += 20.0f * (f.hurts - away);
          }

          else
            cost += (f.near_ - away) / (f.near_ - f.hurts) * 1.2f * (1.2f - t);
        }

        if (cost > best)
          break;
      }

      if (walks)
        cost += (p - waypoint).length () * 4.0f;

      else if (target != nullptr)
      {
        const float away = (p - target->pos).length ();

        cost += std::abs (away - range) * pull;

        if (! Sees (p, target->pos))
          cost += 4.0f;
      }

      // Not into a corner, and not back and forth
      if (! world.on)
        cost += std::max (0.0f, std::abs (p.x) - (play.half.x - 1.2f)) * 1.5f + std::max (0.0f, std::abs (p.z) - (play.half.z - 1.2f)) * 1.5f;
      cost += (dir - play.dir).length () * 0.15f;

      if (cost < best)
      {
        best = cost;
        way  = dir;
      }
    }

    return way;
  }

  // Where it will be when a shot gets there
  vec_s
  Lead (const thing_s& t)
  {
    vec_s at = t.pos;

    for (int i = 0; i < 3; ++i)
      at = t.pos + t.vel * std::min ((at - play.pos).length () / shot_speed, 0.8f);

    return at;
  }

  // Whether the screen shows it
  bool
  Shows (const vec_s& p)
  {
    const float at [3] = { p.x, world.y, p.z };
    return SK_FAR_Culling_OnScreen (at, 0.05f);
  }

  // Whether the ship faces something of this size there, or nearly (15 degrees, what it turns in 1/60 s: the
  //   gun is ready by the time it does.  Only at what it would hit, it won game 46, with 50 enemies in quick
  //     waves, 1 time in 10, with the button held 7 in 9).  (In person, the Pod fires where the camera
  //       looks: see Press)
  bool
  LinedUp (const vec_s& at, float size = 0.7f)
  {
    if (world.person && world.on)
      return true;

    const vec_s d    = at - play.pos;
    const float away = d.length ();
    const float off  = std::abs (std::remainder (play.heading - std::atan2 (d.x, d.z), 6.2831853f));

    return away < 0.1f || off < 0.26f || (off < 1.5f && away * std::sin (off) < size);
  }

  // Whether to fire at the target it sees, or at any other enemy that happens to be on the line.  (The
  //   target with a shield too, if nothing else is left: the core of game 14 has one, and shots hurt it)
  bool
  Hits (const thing_s* target, bool sees)
  {
    if (target != nullptr && sees && Shows (target->pos) && LinedUp (Lead (*target)))
      return true;

    if (world.person && world.on)
      return false;

    for (const auto& [handle, t] : play.things)
    {
      if (t.seen != play.steps || t.live || t.block () || t.id == 1 || t.id == id_bullet || t.shield || Outside (t))
        continue;

      // (In a digital world, those near, as in Choose: the machines of the real world are still there)
      if (world.on && ((t.pos - play.pos).length () > 15.0f || t.skip > play.now))
        continue;

      if (LinedUp (Lead (t)) && Shows (t.pos) && Sees (play.pos, t.pos))
        return true;
    }

    return false;
  }

  // What to press now.  It fires only at what the screen shows and it faces.  (It fired all the while,
  //   without an enemy at the middle of the stage)
  void
  Decide (void)
  {
    bool           sees   = false;
    const thing_s* target = Choose (sees);

    if (const uint32_t handle = target != nullptr ? target->handle : 0; handle != play.target)
    {
      play.target    = handle;
      play.target_at = play.now;
    }

    vec_s at; // (without a target: the middle of the stage, where most of them come from)

    play.fire = Hits (target, sees);

    if (target != nullptr)
    {
      at = target->pos;

      if (! sees)
      {
        const thing_s* block = nullptr;
        const bool     way   = FindWay (*target);

        Sees (play.pos, target->pos, &block);

        if (block != nullptr)
        {
          // Nothing sees it: through the walls
          if (! way)
            at = block->pos;

          // (On its way around, only at a wall that shots take away)
          if ((! way || ! block->harms ()) && Shows (target->pos) && LinedUp (at))
            play.fire = true;
        }

        play.target_at = play.now;
      }

      else
      {
        at = Lead (*target);

        // It takes no damage: another one, for a while
        if (play.now - play.target_at > 2.5)
        {
          play.things [target->handle].skip = play.now + 4.0;
          play.target_at = play.now;
        }
      }
    }

    play.dir = Dodge (target, sees);
    play.aim = at - play.pos;
  }

  int64_t
  CellAt (const vec_s& p)
  {
    return (static_cast <int64_t> (std::floor (p.x / cell)) << 32) ^ static_cast <uint32_t> (static_cast <int> (std::floor (p.z / cell)));
  }

  vec_s
  MiddleOf (const vec_s& p)
  {
    return { (std::floor (p.x / cell) + 0.5f) * cell, (std::floor (p.z / cell) + 0.5f) * cell };
  }

  // What a ray hit is a thing (a block, an enemy, the ship), not the world
  bool
  IsThing (const float hit [3])
  {
    const vec_s p = { hit [0], hit [2] };

    if ((p - play.pos).length () < 0.9f)
      return true;

    for (const auto& [handle, t] : play.things)
      if (! t.live && t.id != 1 && (t.block () ? InBlock (t, p, 0.15f) : (t.pos - p).length () < 1.0f))
        return true;

    return false;
  }

  // The next part of the map
  void
  Survey (double ms)
  {
    static constexpr float step_x [] = { cell, -cell, 0.0f, 0.0f }, step_z [] = { 0.0f, 0.0f, cell, -cell };

    auto&        d     = world.draft;
    const double until = Now () + ms / 1000.0;

    if (d.spots.empty ())
    {
      // (Again every few seconds, or at once while there is nothing to do)
      if (! world.map.spots.empty () && play.now - world.mapped < (world.goal == world_s::goal_e::none ? 1.0 : 6.0))
        return;

      d.spots.push_back ({ MiddleOf (play.pos), world.y });
      d.at [CellAt (play.pos)] = 0;
    }

    while (d.next < d.spots.size () && d.spots.size () < 60000)
    {
      if (Now () > until)
        break;

      const size_t i = d.next++;
      const vec_s  p = d.spots [i].pos;
      const float  y = d.spots [i].y;

      for (int k = 0; k < 4; ++k)
      {
        const vec_s q = p + vec_s { step_x [k], step_z [k] };

        if ((q - d.spots [0].pos).length () > 200.0f)
          continue;

        const float a [3] = { p.x, y + 0.5f, p.z }, b    [3] = { q.x, y + 0.5f, q.z },
                    c [3] = { q.x, y + 0.9f, q.z }, down [3] = { q.x, y - 0.9f, q.z };
        float       hit [3] = { }, normal [3] = { };

        if (SK_FAR_SceneRunner_Ray (a, b, hit, normal) && ! IsThing (hit))
          continue;

        if (! SK_FAR_SceneRunner_Ray (c, down, hit, normal))
          continue;

        const bool thing = IsThing (hit) && hit [1] > y + 0.2f;

        if (! thing && normal [1] < 0.5f)
          continue;

        const auto [spot, fresh] = d.at.try_emplace (CellAt (q), static_cast <int> (d.spots.size ()));

        if (fresh)
          d.spots.push_back ({ q, thing ? y : hit [1] });

        d.spots [i].to [k] = spot->second;
      }
    }

    const bool whole = d.next >= d.spots.size () || d.spots.size () >= 60000;

    // (The first one is of use before it is whole)
    if (whole || (world.map.spots.size () < 4000 && d.spots.size () > world.map.spots.size () * 2 && d.spots.size () > 400))
    {
      if (whole && (world.visits < 3 || d.spots.size () > world.map.spots.size () + 200))
      {
        SK_FAR_SceneRunner_Say (std::format ("digital world: {:.0f} square metres of floor within reach", static_cast <float> (d.spots.size ()) * cell * cell));
        world.visits++;
      }

      world.map     = d;
      world.planned = 0.0;
    }

    if (whole)
    {
      world.mapped = Now ();
      d            = { };
    }
  }

  int
  SpotAt (const vec_s& p)
  {
    const auto it = world.map.at.find (CellAt (p));
    return it != world.map.at.end () ? it->second : -1;
  }

  // The way from the ship to every place it can get to
  void
  Paths (void)
  {
    const auto& spots = world.map.spots;

    world.cost .assign (spots.size (), 1e9f);
    world.from .assign (spots.size (), -1);
    world.block.assign (spots.size (), 0);

    int   start = -1;
    float best  = 2.0f;

    for (int i = -4; i <= 4; ++i)
      for (int k = -4; k <= 4; ++k)
        if (const int s = SpotAt (play.pos + vec_s { i * cell, k * cell }); s >= 0)
          if (const float d = (spots [s].pos - play.pos).length (); d < best)
          {
            best  = d;
            start = s;
          }

    if (start < 0)
      return;

    for (const auto& [handle, t] : play.things)
      if (t.block ())
        for (int i = -3; i <= 3; ++i)
          for (int k = -3; k <= 3; ++k)
            if (const int s = SpotAt (t.pos + vec_s { i * cell, k * cell }); s >= 0 && InBlock (t, spots [s].pos, ship_size * 0.8f))
              world.block [s] = std::max <uint8_t> (world.block [s], t.skip > play.now ? 2 : 1);

    std::priority_queue <std::pair <float, int>, std::vector <std::pair <float, int>>, std::greater <>> open;

    world.cost [start] = 0.0f;
    open.push ({ 0.0f, start });

    while (! open.empty ())
    {
      const auto [d, i] = open.top ();
      open.pop ();

      if (d > world.cost [i])
        continue;

      const auto& s = spots [i];

      const auto step = [&](int n, float len)
      {
        if (n < 0 || world.block [n] == 2)
          return;

        const auto& e = spots [n].to;

        // (Not along the edges, and through a wall only where the way around is long)
        const bool  edge = e [0] < 0 || e [1] < 0 || e [2] < 0 || e [3] < 0;
        const float to   = d + len * (edge ? 2.0f : 1.0f) + (world.block [n] != 0 ? 2.5f : 0.0f);

        if (to < world.cost [n])
        {
          world.cost [n] = to;
          world.from [n] = i;
          open.push ({ to, n });
        }
      };

      for (int k = 0; k < 4; ++k)
        step (s.to [k], cell);

      for (int x = 0; x < 2; ++x)
        for (int z = 2; z < 4; ++z)
          if (s.to [x] >= 0 && s.to [z] >= 0 && spots [s.to [x]].to [z] >= 0 && spots [s.to [x]].to [z] == spots [s.to [z]].to [x])
            step (spots [s.to [x]].to [z], cell * 1.414f);
    }
  }

  void
  WayTo (int spot)
  {
    play.path.clear ();

    for (int i = spot; i >= 0; i = world.from [i])
      play.path.push_back (world.map.spots [i].pos);

    std::reverse (play.path.begin (), play.path.end ());
  }

  // The nearest place to stand within so many metres of a place, where it fits
  template <typename F>
  int
  Beside (const vec_s& p, float within, F&& fits)
  {
    int       best  = -1;
    float     cost  = 1e8f;
    const int reach = static_cast <int> (within / cell) + 1;

    for (int i = -reach; i <= reach; ++i)
    {
      for (int k = -reach; k <= reach; ++k)
      {
        const int s = SpotAt (p + vec_s { i * cell, k * cell });

        if (s < 0 || world.cost [s] >= cost || world.block [s] != 0)
          continue;

        if (const vec_s at = world.map.spots [s].pos; (at - p).length () <= within && fits (at))
        {
          best = s;
          cost = world.cost [s];
        }
      }
    }

    return best;
  }

  // A zone it was at.  (Each time it comes back later: the rest of the world first)
  void
  BeenAt (uint32_t id)
  {
    auto& z = world.zones [id];

    z.times++;
    z.skip = play.now + 30.0 * z.times * z.times;
  }

  // Where to go: to a place it can shoot the target from; else to a node, to what the level's scripts
  //   wait for, or to where it has not been yet
  void
  PlanWay (const thing_s* target, bool sees)
  {
    using goal_e = world_s::goal_e;

    world.planned = play.now;

    Paths ();
    play.path.clear ();

    if (target != nullptr)
    {
      world.goal = goal_e::fight;

      if (! sees)
      {
        // (Not the spot it is at: the middle of it may see what the ship does not, a few centimetres off, and
        //   it stood there for good.  And with a little room to the sides, for the same reason)
        const auto sees_it = [&](const vec_s& p)
        {
          return (p - play.pos).length () > 0.4f && Sees (p, target->pos) &&
                 Sees (p + vec_s { 0.15f, 0.0f }, target->pos) && Sees (p - vec_s { 0.15f, 0.0f }, target->pos) &&
                 Sees (p + vec_s { 0.0f, 0.15f }, target->pos) && Sees (p - vec_s { 0.0f, 0.15f }, target->pos);
        };

        const int s = Beside (target->pos, 7.0f, sees_it);

        if (s >= 0)
          WayTo (s);
        else
          play.things [target->handle].skip = play.now + 10.0;
      }

      // (Seen from too far off)
      else if ((target->pos - play.pos).length () > 10.0f)
      {
        if (const int s = Beside (target->pos, 8.0f, [&](const vec_s& p) { return Sees (p, target->pos); }); s >= 0)
          WayTo (s);
      }

      return;
    }

    goal_e   goal = goal_e::none;
    uint32_t id   = 0;
    int      spot = -1;
    vec_s    at;
    float    cost = 1e8f;

    const auto take = [&](goal_e kind, uint32_t which, int s, const vec_s& p, float more = 0.0f)
    {
      if (s < 0 || world.cost [s] + more >= cost)
        return;

      cost = world.cost [s] + more;
      goal = kind;
      id   = which;
      spot = s;
      at   = p;
    };

    for (const auto& [handle, n] : world.nodes)
      if (n.seen == play.steps && n.skip < play.now)
        take (goal_e::node, handle, Beside (n.pos, 0.6f, [](const vec_s&) { return true; }), n.pos);

    struct place_s { uint32_t id; vec_s pos; };

    std::vector <place_s> again;

    if (goal == goal_e::none)
    {
      static std::vector <place_s> places;
      places.clear ();

      SK_FAR_SceneRunner_Zones ([](const float pos [3], uint32_t zone, void*)
      {
        if (std::abs (pos [1] - world.y) < 9.0f)
          places.push_back ({ zone, { pos [0], pos [2] } });
      }, nullptr);

      // (A zone it is in is not listed.  Gone from the list on the way there: it was there, or it was
      //   back at the bridge's start and the zone was listed again, for ever: scene 242)
      if (world.goal == goal_e::zone && std::none_of (places.begin (), places.end (), [](const place_s& p) { return p.id == world.goal_id; }))
        BeenAt (world.goal_id);

      // (Those it was not at yet; the others again once it was everywhere)
      for (const auto& p : places)
        if (! world.zones.contains (p.id))
          take (goal_e::zone, p.id, Beside (p.pos, 2.5f, [](const vec_s&) { return true; }), p.pos);

      again = std::move (places);
    }

    // The nearest place it was not near yet; at first it looks around from further away
    for (int pass = 0; pass < 3 && goal == goal_e::none; ++pass)
    {
      if (pass == 1)
      {
        // (Not on an old map: platforms may have come up since, and it walked all the way back over the
        //   bridge of scene 242.  Nothing to do has it drawn again at once, from here)
        if (world.map.spots.empty () || play.now - world.mapped > 4.0 || (play.pos - world.map.spots.front ().pos).length () > 8.0f)
          break;

        for (const auto& p : again)
          if (const auto was = world.zones.find (p.id); was != world.zones.end () && was->second.skip < play.now)
            take (goal_e::zone, p.id, Beside (p.pos, 2.5f, [](const vec_s&) { return true; }), p.pos);

        if (goal != goal_e::none)
          break;
      }

      for (size_t i = 0; i < world.map.spots.size (); ++i)
        if (world.cost [i] < cost && world.block [i] == 0 && ! world.been [pass].contains (CellAt (world.map.spots [i].pos)))
          take (goal_e::look, pass, static_cast <int> (i), world.map.spots [i].pos);
    }

    if (goal == goal_e::none)
    {
      if (world.rounds == 0.0)
        world.rounds = play.now;

      // Everything seen, and nothing came of it: around once more
      else if (play.now - world.rounds > 15.0)
      {
        for (auto& b : world.been) b.clear ();
        world.rounds = 0.0;
      }
    }

    else
    {
      world.rounds = 0.0;
      WayTo (spot);
    }

    if (goal != world.goal || id != world.goal_id)
    {
      if (goal == goal_e::node || goal == goal_e::zone)
        SK_FAR_SceneRunner_Say (std::format ("digital world: to the {} at ({:.1f} {:.1f}), {:.0f} m of way", goal == goal_e::node ? "node" : "zone", at.x, at.z, cost));

      world.there = world.pressed = 0.0;
    }

    world.goal    = goal;
    world.goal_id = id;
    world.goal_at = at;
  }

  void
  WorldEnd (void)
  {
    if (! std::exchange (world.on, false))
      return;

    const double secs = world.last - world.since;

    // (The last node often ends the world at once)
    if (world.held != 0 && world.last - world.held_at < 1.0)
      world.read++;

    int enemies = 0;

    for (const auto& [handle, t] : play.things)
      if (! (t.id == 1 || t.id == id_bullet))
        play.gone.push_back (t);

    for (const auto& t : play.gone)
      enemies += ! t.block ();

    std::string hits;

    for (const auto& h : play.hits)
      hits += (hits.empty () ? "" : " | ") + h;

    SK_FAR_SceneRunner_Say (std::format ( "digital world: left after {:.1f} s: {} nodes read, {} of {} enemies and {} walls shot, fired {:.0f} % of the time, {} hits taken, {:.0f} m of way{}{}",
      secs, world.read, play.killed, enemies, play.blocks, 100.0 * static_cast <double> (play.firing) / std::max <double> (static_cast <double> (play.frames), 1.0),
      play.hits.size (), world.way, hits.empty () ? "" : "; ", hits ));

    int scene = 0, run = 0;
    float rate = 0.0f;

    SK_FAR_SceneRunner_Run (scene, run, rate);

    const std::wstring path = std::wstring (SK_GetConfigPath ()) + L"logs\\far_hackworld";

    if (FILE* f = _wfsopen ((path + L".tsv").c_str (), L"ab", _SH_DENYWR); f != nullptr)
    {
      fprintf ( f, "%d\t%d\t%.0f\t%.1f\t%s\t%.2f\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%.1f\t%s\n", scene, run, rate, static_cast <double> (world.frames) / std::max (secs, 0.1),
                  world.person ? "person" : "ship", secs, world.read, static_cast <int> (play.hits.size ()), enemies, play.killed, play.blocks, play.bullets, play.shots,
                    world.way, hits.c_str () );
      fclose (f);
    }

    if (FILE* f = _wfsopen ((path + L"_enemies.tsv").c_str (), L"ab", _SH_DENYWR); f != nullptr)
    {
      for (const auto& t : play.gone)
        fprintf ( f, "%d\t%d\t%.0f\t%05x\t%.3f\t%.3f\t%.3f\t%d\t%d\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\n", scene, run, rate, t.id, t.born, t.woke, t.died, t.hp_first, t.fired,
                    t.way, t.first.x, t.first.z, t.pos.x, t.pos.z );
      fclose (f);
    }
  }

  // The wall in its way: the first on its path, within reach
  const thing_s*
  WallAhead (void)
  {
    for (const auto& p : play.path)
    {
      if ((p - play.pos).length () > 9.0f)
        break;

      for (const auto& [handle, t] : play.things)
        if (t.block () && t.seen == play.steps && InBlock (t, p, ship_size))
          return &t;
    }

    return nullptr;
  }

  // Through a corridor full of cubes to the core: the quickest way there, with what it takes to shoot what stands
  //   in it.  (It shot whichever was nearest, 26 of 44, and the time was up)
  //     False: no such place
  bool
  Tunnel (void)
  {
    auto& l = world.lane;

    if (world.person)
      return false;

    std::vector <const thing_s *> cubes;
    const thing_s*                core  = nullptr;
    int                           black = 0;

    for (const auto& [handle, t] : play.things)
    {
      if (t.seen != play.steps || t.live)
        continue;

      if (t.id == id_core)
        core = &t;

      else if (t.id == id_cube || t.block ())
      {
        if (std::abs (t.pos.x - std::round (t.pos.x)) > 0.05f || std::abs (t.pos.z - std::round (t.pos.z)) > 0.05f)
          return false;

        black += t.id == id_cube;
        cubes.push_back (&t);
      }
    }

    if (core == nullptr || (! l.on && (black < 12 || (core->pos - play.pos).length () < 8.0f)))
      return l.on = false;

    const auto cell_of = [](const vec_s& p) { return std::pair { static_cast <int> (std::lround (p.x)), static_cast <int> (std::lround (p.z)) }; };

    if (! l.on)
    {
      l    = { };
      l.on = true;
      l.x0 = l.x1 = cell_of (play.pos).first;
      l.z0 = l.z1 = cell_of (play.pos).second;

      for (const auto* c : cubes)
      {
        const auto [x, z] = cell_of (c->pos);

        l.x0 = std::min (l.x0, x); l.x1 = std::max (l.x1, x);
        l.z0 = std::min (l.z0, z); l.z1 = std::max (l.z1, z);
      }

      SK_FAR_SceneRunner_Say (std::format ( "digital world: {} cubes between it and the core at ({:.1f} {:.1f}): shoots its way through to it",
                                              cubes.size (), core->pos.x, core->pos.z ));
    }

    // Two metres before the core, whichever end that is at
    const auto [cx, cz] = cell_of (core->pos);
    const int  gx = std::clamp (cx, l.x0, l.x1), gz = cz > l.z1 ? std::max (cz - 2, l.z1) : cz < l.z0 ? std::min (cz + 2, l.z0) : cz,
               z0 = std::min (l.z0, gz), wide = l.x1 - l.x0 + 1, high = std::max (l.z1, gz) - z0 + 1;

    if (wide > 40 || high > 80)
      return l.on = false;

    std::vector <const thing_s *>     there (wide * high, nullptr);
    std::vector <std::pair <float, int>> open;
    std::vector <float>               cost  (wide * high, 1e9f);
    std::vector <int>                 from  (wide * high, -1);

    for (const auto* c : cubes)
      if (const auto [x, z] = cell_of (c->pos); x >= l.x0 && x <= l.x1 && z >= z0 && z < z0 + high)
        there [(z - z0) * wide + x - l.x0] = c;

    // The nearest thing a shot from there would meet on its way
    const auto meets = [&](const vec_s& a, const vec_s& b) -> const thing_s*
    {
      const vec_s d     = b - a;
      const int   count = std::max (1, static_cast <int> (d.length () / 0.1f));

      for (int i = 1; i <= count; ++i)
        for (const auto* c : cubes)
          if (InBlock (*c, a + d * (static_cast <float> (i) / static_cast <float> (count)), 0.12f))
            return c;

      return nullptr;
    };

    const auto [px, pz] = cell_of (play.pos);
    const int  start = (std::clamp (pz, z0, z0 + high - 1) - z0) * wide + std::clamp (px, l.x0, l.x1) - l.x0, goal = (gz - z0) * wide + gx - l.x0;
    const auto middle = [&](int i) { return vec_s { static_cast <float> (i % wide + l.x0), static_cast <float> (i / wide + z0) }; };

    cost [start] = 0.0f;
    open.push_back ({ 0.0f, start });

    while (! open.empty ())
    {
      std::pop_heap (open.begin (), open.end (), std::greater <> ());

      const auto [d, i] = open.back ();

      open.pop_back ();

      if (d > cost [i])
        continue;

      for (int k = 0; k < 4; ++k)
      {
        const int x = i % wide + (k == 0) - (k == 1), z = i / wide + (k == 2) - (k == 3), n = z * wide + x;

        if (x < 0 || x >= wide || z < 0 || z >= high)
          continue;

        // (Seconds: a metre of way, a shot, and to turn to it.  A white one takes five)
        float more = 0.17f + (from [i] >= 0 && n - i != i - from [i] ? 0.1f : 0.0f);

        if (const auto* c = there [n]; c != nullptr)
          more += c->block () && (l.hard || c->harms ()) ? 1000.0f : 0.15f + 0.13f * static_cast <float> (c->hp);

        if (d + more < cost [n])
        {
          cost [n] = d + more;
          from [n] = i;
          open.push_back ({ cost [n], n });
          std::push_heap (open.begin (), open.end (), std::greater <> ());
        }
      }
    }

    std::vector <int> steps;

    for (int i = goal; i >= 0 && i != start; i = from [i])
      steps.push_back (i);

    std::reverse (steps.begin (), steps.end ());

    const thing_s* first = nullptr;
    vec_s          to    = middle (start);

    for (size_t i = 0; i < steps.size (); ++i)
    {
      if (first = there [steps [i]]; first != nullptr)
        break;

      // (One step at a time, around each corner)
      if (i == 0 || (to.x == middle (start).x && middle (steps [i]).x == to.x) || (to.z == middle (start).z && middle (steps [i]).z == to.z))
        to = middle (steps [i]);
    }

    // (First to the middle of where it is, as far as the corner of a cube is in the way)
    if (const vec_s off = play.pos - middle (start), way = to - middle (start);
        (std::abs (way.x) > 0.5f && std::abs (off.z) > 0.15f) || (std::abs (way.z) > 0.5f && std::abs (off.x) > 0.15f))
      to = middle (start);

    const thing_s* target = meets (play.pos, core->pos) == nullptr ? core : first;

    play.path = { to };
    play.fire = false;

    if (target == nullptr)
      target = core;

    if (target->handle != l.at || target->hp != l.hp)
    {
      l.at    = target->handle;
      l.hp    = target->hp;
      l.since = play.now;
    }

    // (In front of a white one for two seconds, and it is whole: around them)
    else if (target->block () && target->hp >= target->hp_first && play.now - l.since > 2.0 && ! l.hard)
    {
      l.hard = true;
      SK_FAR_SceneRunner_Say ("digital world: the white cubes stay: around them");
    }

    play.target = target->handle;
    play.aim    = target->pos - play.pos;

    // (What it would meet first, if not the one it is after, is one on the way as well, or it is not in line yet)
    if (const auto* m = target == core ? core : meets (play.pos, target->pos); m == target && Shows (target->pos) && LinedUp (target->pos, 0.45f))
      play.fire = true;

    // Where to: the stick as far as it is off.  Something comes at it: out of its way
    const bool shot_at = std::any_of (play.things.begin (), play.things.end (), [&](const auto& e)
    {
      const auto& t = e.second;
      return t.live && t.id == id_bullet && t.seen == play.steps && (t.pos + t.vel * 0.25f - play.pos).length () < 1.6f;
    });

    if (shot_at)
      play.dir = Dodge (nullptr, false);

    else
    {
      const vec_s d = to - play.pos;
      const float a = d.length ();

      play.dir = a < 0.04f ? vec_s { } : d * (std::min (1.0f, a * 4.0f) / a);
    }

    world.goal    = world_s::goal_e::fight;
    world.goal_id = target->handle;
    world.goal_at = target->pos;
    return true;
  }

  // A hacking game's own stage, 17 x 14 m at the most, with a core: as the Arcade's games.  (It left alone whatever
  //   had a shield, and Engels's game was over before it had fired a shot: there everything has one)
  bool
  Arena (void)
  {
    int  shields = 0, enemies = 0;
    bool core    = false;

    for (const auto& [handle, t] : play.things)
    {
      if (t.seen != play.steps || t.live || t.block () || (t.id >> 12) != 0x40)
        continue;

      core    |= t.id == id_core;
      shields += t.shield;
      enemies++;
    }

    if (world.person || ! core || ! world.nodes.empty () || world.map.spots.empty ())
      return false;

    vec_s half;

    for (const auto& s : world.map.spots)
      half = { std::max (half.x, std::abs (s.pos.x)), std::max (half.z, std::abs (s.pos.z)) };

    if (half.x > 9.0f || half.z > 7.5f)
      return false;

    if (enemies != world.arena || shields != world.shields)
    {
      SK_FAR_SceneRunner_Say (std::format ("digital world: {:.1f} s: {} machines, {} of them with a shield", play.now - play.begun, enemies, shields));

      world.arena   = enemies;
      world.shields = shields;
    }

    play.half = half;

    // (Not a world while it decides: no map, no nodes, and the time is short)
    world.on  = false;
    play.flat = true;
    Decide ();
    play.flat = false;
    world.on  = true;

    world.goal    = world_s::goal_e::fight;
    world.goal_id = play.target;
    return true;
  }

  // What to press now, in a digital world
  void
  DecideWorld (void)
  {
    using goal_e = world_s::goal_e;

    play.fire = false;

    if (Tunnel () || Arena ())
      return;

    if (world.map.spots.empty ())
    {
      play.dir = play.aim = { };
      return;
    }

    bool           sees   = false;
    const thing_s* target = Choose (sees);

    if (const uint32_t handle = target != nullptr ? target->handle : 0; handle != play.target)
    {
      play.target    = handle;
      play.target_at = play.now;
      world.planned  = 0.0;
    }

    if (world.held != 0)
    {
      if (const auto& node = world.nodes [world.held]; node.seen + 5 < play.steps)
      {
        world.read++;
        world.moved = true;
        world.held  = 0;
        world.there = world.pressed = world.planned = 0.0;
        SK_FAR_SceneRunner_Say (std::format ("digital world: the node at ({:.1f} {:.1f}) is read", node.pos.x, node.pos.z));
      }

      else if (play.now - world.held_at > 3.0)
        world.held = 0;
    }

    if (play.now - world.planned > 0.2)
      PlanWay (target, sees);

    vec_s at = play.pos + play.dir;

    // At a node: stands still until the prompt is there, then holds Y until it is read.  (A press that
    //   begins before the prompt does nothing)
    if (world.goal == goal_e::node && target == nullptr && (world.goal_at - play.pos).length () < 0.45f)
    {
      if (world.there == 0.0)
        world.there = play.now;

      auto&        node = world.nodes [world.goal_id];
      const double here = play.now - world.there;

      if (here > 5.0)
      {
        // (Three times, then not again for a while: what it opens may still need something else)
        node.skip   = play.now + (++node.tries < 3 ? 0.0 : 45.0);
        world.there = 0.0;

        if (node.tries == 3)
          SK_FAR_SceneRunner_Say (std::format ("digital world: the node at ({:.1f} {:.1f}) does not take", node.pos.x, node.pos.z));
      }

      play.dir      = { };
      play.aim      = { };
      world.pressed = here > 1.0 && here < 4.7 ? play.now : 0.0;

      if (world.pressed != 0.0)
      {
        world.held    = world.goal_id;
        world.held_at = play.now;
      }

      return;
    }

    world.pressed = 0.0;

    if (world.goal == goal_e::zone && (world.goal_at - play.pos).length () < 0.8f)
      BeenAt (world.goal_id);

    // A zone it can not get nearer to
    else if (world.goal == goal_e::zone && play.path.size () <= 1)
    {
      if (world.there == 0.0)
        world.there = play.now;

      else if (play.now - world.there > 2.0)
        BeenAt (world.goal_id);
    }

    play.fire = Hits (target, sees);

    if (target != nullptr && sees)
    {
      at = Lead (*target);

      if (play.now - play.target_at > 3.0)
      {
        play.things [target->handle].skip = play.now + 10.0;
        play.target_at = play.now;
      }
    }

    else
    {
      // (Not seen for so long: another one first)
      if (target != nullptr && play.now - play.target_at > 8.0)
      {
        play.things [target->handle].skip = play.now + 15.0;
        play.target_at = play.now;
      }

      if (const thing_s* wall = WallAhead (); wall != nullptr)
      {
        if (wall->handle != world.wall || wall->hp != world.wall_hp)
        {
          world.wall    = wall->handle;
          world.wall_hp = wall->hp;
          world.wall_at = play.now;
        }

        // (It stays whatever hits it: around it from now on)
        else if (play.now - world.wall_at > 4.0 && (wall->pos - play.pos).length () < 5.0f)
        {
          play.things [wall->handle].skip = play.now + 60.0;
          world.planned = 0.0;
        }

        at = wall->pos;

        if (Shows (at) && LinedUp (at))
          play.fire = true;
      }
    }

    play.dir = Dodge (target, sees);
    play.aim = at - play.pos;
  }

  void
  WorldBegin (void)
  {
    world       = { };
    world.on    = true;
    world.frame = SK_GetFramesDrawn ();

    play.things.clear ();
    play.gone  .clear ();
    play.hits  .clear ();
    play.path  .clear ();
    play.close .clear ();

    play.dir       = play.aim  = { };
    play.fire      = false;
    play.firing    = 0;
    play.begun     = play.played = world.since = play.now;
    play.decided   = 0.0;
    play.last_kill = 0.0;
    play.core_died = -1.0;
    play.target    = 0;
    play.frames    = 0;
    play.ship      = 0;
    play.left      = -1;
    play.bullets   = play.shots = play.killed = play.blocks = 0;
  }

  void
  Press (uint32_t& buttons, float& x, float& y, float& aim_x, float& aim_y)
  {
    float pos [3] = { }, cam [3] = { }, look [3] = { };

    if (! SK_FAR_DebugTools_RobotSees (pos, cam, look))
      return;

    float fx = look [0] - cam [0], fz = look [2] - cam [2];

    if (const float f = std::hypot (fx, fz); f > 1e-3f) { fx /= f; fz /= f; }
    else                                                { fx = 0.0f; fz = 1.0f; }

    const auto stick = [&](const vec_s& d) { return vec_s { d.z * fx - d.x * fz, d.x * fx + d.z * fz }; };

    const vec_s go = stick (play.dir);
    const float a  = play.aim.length ();
    const vec_s to = a > 0.05f ? stick (play.aim * (1.0f / a)) : vec_s { };

    bool fire = play.fire && a > 0.05f;

    buttons = 0;

    x     = go.x; y     = go.z;
    aim_x = to.x; aim_y = to.z;

    // The ship: the game turns both sticks as the camera is turned, its tilt too, and drops what then points
    //   up or down.  From 65 degrees above, a stick's up and down count for 0.42: pushed 34 degrees to the
    //     side, the ship faced 57, and moved at 113 for 135 (measured).  So that much further up or down.
    //       (It faced past its enemy all the while, and hit it by firing all the while)
    if (const float dx = look [0] - cam [0], dy = look [1] - cam [1], dz = look [2] - cam [2],
                    flat = std::hypot (dx, dz) / std::max (std::hypot (dx, dy, dz), 1e-3f);
        ! (world.on && world.person) && flat > 0.05f)
    {
      const auto tilt = [&](const vec_s& s, float& sx, float& sy)
      {
        const float l = std::hypot (s.x, s.z / flat);

        if (l < 1e-3f)
          return;

        sx = s.x / l        * s.length ();
        sy = s.z / flat / l * s.length ();
      };

      tilt (go, x,     y);
      tilt (to, aim_x, aim_y);
    }

    // The game's usual camera, close behind the player (a digital world looks down from high up, but not
    //   everywhere): the right stick turns it, and the Pod fires where it looks
    const float up = cam [1] - look [1], away = std::hypot (look [0] - cam [0], look [2] - cam [2]);

    if (world.on && world.person && std::hypot (cam [0] - play.pos.x, cam [1] - world.y, cam [2] - play.pos.z) < 9.0f)
    {
      const float pitch = std::atan2 (up, std::max (away, 1e-3f));

      aim_x = a <= 0.05f ? 0.0f : to.z < 0.0f ? (to.x < 0.0f ? -0.8f : 0.8f) : std::clamp (to.x * 1.5f, -0.8f, 0.8f);
      aim_y = std::abs (pitch - 0.2f) < 0.1f ? 0.0f : std::clamp ((pitch - 0.2f) * 1.5f, -0.8f, 0.8f);

      if (a > 0.05f && to.z > 0.9f)
        buttons |= 0x10000; // the left trigger: locks on

      // (Within 20 degrees: the camera keeps what it is locked on a little off its middle)
      fire = fire && to.z > 0.94f;
    }

    if (world.on && world.pressed != 0.0)
      buttons |= XINPUT_GAMEPAD_Y;

    else if (fire)
    {
      buttons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
      play.firing++;
    }
  }

  ////////////////////////////////////////////////////////////////////////////
  // The games, one after another
  ////////////////////////////////////////////////////////////////////////////

  void
  End (const std::string& why)
  {
    SK_FAR_DebugTools_RobotPad (0, 0.0f, 0.0f, 0.0f);

    if (play.rec)
      SK_GetCommandProcessor ()->ProcessCommandLine ("FAR.Debug record off");

    if (play.out     != nullptr) fclose (std::exchange (play.out,     nullptr));
    if (play.enemies != nullptr) fclose (std::exchange (play.enemies, nullptr));

    SK_FAR_DebugTools_Robot        (false);
    SK_FAR_DebugTools_Invulnerable (play.saved_invulnerable);
    Limit                          (play.saved_fps);

    play.result = std::format ("{}: {}, {} won, {} lost", play.tag, why, play.won, play.lost);
    play.step   = step_e::idle;

    SK_LOGi0 (L"Hacking player: %hs", play.result.c_str ());
  }

  void
  Finish (const char* how)
  {
    const double secs = play.now - play.begun;
    const bool   won  = strcmp (how, "won") == 0;

    (won ? play.won : play.lost)++;

    for (auto& [handle, t] : play.things)
      if (! (t.id == 1 || t.id == id_bullet))
        play.gone.push_back (t);

    int enemies = 0;

    for (const auto& t : play.gone)
    {
      enemies += ! t.block ();
      Write (t);
    }

    std::string hits;

    for (const auto& h : play.hits)
      hits += (hits.empty () ? "" : " | ") + h;

    fprintf ( play.out, "%d\t%.0f\t%.1f\t%d\t%s\t%.2f\t%d\t%d\t%d\t%d\t%d\t%d\t%.2f\t%.2f\t%s\t%.2f\n", play.games [play.game], play.rates [play.rate],
                static_cast <double> (play.frames) / std::max (secs, 0.1), play.attempt, how, secs, static_cast <int> (play.hits.size ()), enemies, play.killed,
                  play.blocks, play.bullets, play.shots, play.last_kill, play.core_died, hits.c_str (),
                    static_cast <double> (play.firing) / std::max <double> (static_cast <double> (play.frames), 1.0) );

    fflush (play.out);
    fflush (play.enemies);

    SK_LOGi0 ( L"Hacking game #%02d at %.0f FPS: %hs after %.1f s, %zu hits, %d of %d enemies", play.games [play.game], play.rates [play.rate], how, secs,
                 play.hits.size (), play.killed, enemies );

    SK_FAR_DebugTools_RobotPad (0, 0.0f, 0.0f, 0.0f);

    if (play.rec)
      SK_GetCommandProcessor ()->ProcessCommandLine ("FAR.Debug record off");

    // Lost: again
    if (! won && play.attempt < play.tries)
      play.attempt++;

    else
    {
      play.attempt = 1;

      if (++play.rate >= play.rates.size ())
      {
        play.rate = 0;
        play.game++;
      }
    }

    play.starts = 0;

    Step (step_e::after);
  }

  void
  Begin (void)
  {
    play.things.clear ();
    play.gone.clear   ();
    play.hits.clear   ();
    play.path.clear   ();
    play.close.clear  ();

    play.half      = { 8.5f, 7.0f };
    play.dir       = play.aim = { };
    play.fire      = false;
    play.firing    = 0;
    play.begun     = play.played = play.now;
    play.decided   = 0.0;
    play.last_kill = 0.0;
    play.core_died = -1.0;
    play.target    = 0;
    play.frames    = 0;
    play.ship      = 0;
    play.left      = 3;
    play.bullets   = play.shots = play.killed = play.blocks = 0;

    Limit (play.rates [play.rate]);

    // (The entity tracker's recording, with its filter and watched fields)
    if (play.rec)
    {
      SK_GetCommandProcessor ()->ProcessCommandLine ("FAR.Debug track on");
      SK_GetCommandProcessor ()->ProcessCommandLine (
        std::format ("FAR.Debug record on {}_{:02}_{}_{}", play.tag, play.games [play.game], play.rate + 1, play.attempt).c_str () );
    }

    Step (step_e::play);
  }

  bool
  Numbers (const std::string& text, std::vector <int>& out, int most)
  {
    std::istringstream parts (text);

    for (std::string part; std::getline (parts, part, ','); )
    {
      const int first = atoi (part.c_str ());
      const auto dash = part.find ('-');
      const int last  = dash != std::string::npos ? atoi (part.c_str () + dash + 1) : first;

      if (first < 1 || last < first || last > most)
        return false;

      for (int i = first; i <= last; ++i)
        out.push_back (i);
    }

    return ! out.empty ();
  }

  constexpr const char* usage =
    "hackplay <games: 1-48 or 1,5,20-23> [fps:60,120,60] [tries:<n>] [tag:<text>] [rec] | hackplay stop | hackplay status "
    "(plays the Arcade's hacking games: logs\\far_hackplay_<tag>.tsv)";
}

// On the game's thread as each of its time steps begins (debug_tools.cpp)
void
SK_FAR_HackPlayer_Step (void)
{
  if (play.step == step_e::idle)
    return;

  std::scoped_lock lock (play.lock);

  play.now = Now ();

  const double since   = play.now - play.since;
  const bool   hacking = SK_FAR_SceneRunner_Hacking ();

  if (play.stop.exchange (false))
    return End ("stopped");

  switch (play.step)
  {
    case step_e::wait:
    {
      if (play.game >= play.games.size ())
        return End ("done");

      if (hacking || SK_FAR_Game_Player () == nullptr || since < 0.5)
        break;

      play.since = play.now;

      // Every game loads at 60 FPS
      if (play.starts == 0)
        Limit (60.0f);

      const std::string said = SK_FAR_DebugTools_Hack (play.games [play.game]);

      if (said.starts_with ("Starting"))
        Step (step_e::begin);

      else if (++play.starts > 60)
        return End ("a game does not start: " + said);
    } break;

    case step_e::begin:
      if (hacking)
        Begin ();

      else if (since > 15.0)
      {
        if (++play.starts > 3)
          return End (std::format ("game {} does not start", play.games [play.game]));

        Step (step_e::wait);
      }
      break;

    case step_e::play:
    {
      const bool won = Won ();

      if (won || ! hacking)
      {
        Finish (won ? "won" : (play.left <= 0 ? "lost" : "time"));
        break;
      }

      if (since > 240.0)
      {
        SK_FAR_DebugTools_Hack (0);
        Finish ("too long");
        break;
      }

      play.frames++;
      Look ();

      if (play.now - play.decided > 0.0155)
      {
        play.decided = play.now;
        Decide ();
      }

      uint32_t buttons = 0;
      float    x = 0.0f, y = 0.0f, aim_x = 0.0f, aim_y = 0.0f;

      Press (buttons, x, y, aim_x, aim_y);
      SK_FAR_DebugTools_RobotPad (buttons, x, y, aim_x, aim_y);
    } break;

    // Back in the world, and settled
    case step_e::after:
      if (hacking)
        play.since = play.now;

      else if (since > 4.0)
      {
        Limit (60.0f);
        Step  (step_e::wait);
      }
      break;

    default:
      break;
  }
}

// Each frame of a story scene that plays in a digital world, for the scene runner's robot: what to press,
//   and whether something came of it (an enemy hurt, a node read, somewhere new)
bool
SK_FAR_HackPlayer_World (bool person, uint32_t& buttons, float& x, float& y, float& aim_x, float& aim_y)
{
  if (play.step != step_e::idle)
    return false;

  std::scoped_lock lock (play.lock);

  play.now = Now ();

  // Another world, or the same one again
  if (world.on && (person != world.person || play.now - world.last > 3.0))
    WorldEnd ();

  if (! world.on)
  {
    WorldBegin ();
    world.person = person;
  }

  const vec_s was = play.pos;

  world.moved  = false;
  world.last   = play.now;
  world.frames = SK_GetFramesDrawn () - world.frame;

  play.frames++;
  Look ();

  // Set down elsewhere: a new map
  if (const float went = (play.pos - was).length (); play.frames == 1 || went > 6.0f)
  {
    world.map = world.draft = { };
    play.path.clear ();

    if (play.frames == 1)
      SK_FAR_SceneRunner_Say (std::format ("digital world: {} at ({:.1f} {:.1f} {:.1f})", person ? "in person" : "as the ship", play.pos.x, world.y, play.pos.z));
  }

  else
    world.way += went;

  Survey (2.0);

  if (play.now - play.decided > 0.0155)
  {
    play.decided = play.now;

    // What it is near now
    for (int pass = 0; pass < 3; ++pass)
    {
      const int reach = static_cast <int> (near_by [pass] / cell);

      for (int i = -reach; i <= reach; ++i)
        for (int k = -reach; k <= reach; ++k)
          if (const vec_s d = { i * cell, k * cell }; d.length () <= near_by [pass])
            if (world.been [pass].insert (CellAt (play.pos + d)).second && pass == 0 && world.map.at.contains (CellAt (play.pos + d)))
              world.moved = true;
    }

    DecideWorld ();
  }

  Press (buttons, x, y, aim_x, aim_y);

  return world.moved;
}

// What it is up to (scenes status)
std::string
SK_FAR_HackPlayer_WorldState (void)
{
  std::scoped_lock lock (play.lock);

  if (! world.on)
    return { };

  static const char* goals [] = { "nothing", "an enemy", "a node", "a zone", "a new place" };

  std::string out = std::format ( "Digital world: goes for {} at ({:.1f} {:.1f}), {} steps of way, wants to move ({:.2f} {:.2f}), {} places known\n",
                                    goals [std::clamp (static_cast <int> (world.goal), 0, 4)], world.goal_at.x, world.goal_at.z, play.path.size (),
                                      play.dir.x, play.dir.z, world.map.spots.size () );

  if (const auto t = play.things.find (play.target); t != play.things.end () && play.target != 0)
    out += std::format ("Target: {:x} at ({:.1f} {:.1f}), hp {}\n", t->second.id, t->second.pos.x, t->second.pos.z, t->second.hp);

  for (size_t i = 0; i < play.path.size (); i += 6)
    out += std::format ("({:.1f} {:.1f}) ", play.path [i].x, play.path [i].z);

  return out + "\n";
}

// The scene is over, or no digital world any more: a line for the report
void
SK_FAR_HackPlayer_WorldLeft (void)
{
  std::scoped_lock lock (play.lock);

  WorldEnd ();
}

void
SK_FAR_HackPlayer_Shutdown (void)
{
  std::scoped_lock lock (play.lock);

  if (play.step != step_e::idle)
    End ("FAR was unloaded");
}

std::string
SK_FAR_HackPlayer_Command (const std::string& args)
{
  std::istringstream words (args);
  std::string        word;

  words >> word;

  std::scoped_lock lock (play.lock);

  if (word == "stop")
  {
    play.stop = play.step != step_e::idle;
    return "Stopping";
  }

  if (word == "status")
    return play.step == step_e::idle || play.game >= play.games.size () ? play.result
         : std::format ( "{}: game {} of {} (#{:02}) at {} FPS, try {}; {} won, {} lost so far", play.tag, play.game + 1, play.games.size (),
                           play.games [play.game], play.rates [play.rate], play.attempt, play.won, play.lost );

  if (play.step != step_e::idle)
    return "It plays already";

  std::vector <int> games, rates;

  if (! Numbers (word, games, 48))
    return usage;

  play.tries = 3;
  play.rec   = false;
  play.tag   = "play";

  while (words >> word)
  {
    if      (word.starts_with ("fps:"))   { if (! Numbers (word.substr (4), rates, 1000)) return usage; }
    else if (word.starts_with ("tries:")) play.tries = std::clamp (atoi (word.c_str () + 6), 1, 20);
    else if (word.starts_with ("tag:"))   play.tag   = word.substr (4);
    else if (word == "rec")               play.rec   = true;
    else return usage;
  }

  if (rates.empty ())
    rates = { 60, 120, 60 };

  if (! SK_FAR_DebugTools_Robot (true))
    return "A test script runs already";

  const std::wstring path = std::wstring (SK_GetConfigPath ()) + L"logs\\far_hackplay_" + SK_UTF8ToWideChar (play.tag).c_str ();

  play.out     = _wfopen ((path + L".tsv").c_str (),         L"wb");
  play.enemies = _wfopen ((path + L"_enemies.tsv").c_str (), L"wb");

  if (play.out == nullptr || play.enemies == nullptr)
  {
    if (play.out     != nullptr) fclose (std::exchange (play.out,     nullptr));
    if (play.enemies != nullptr) fclose (std::exchange (play.enemies, nullptr));

    SK_FAR_DebugTools_Robot (false);
    return "Cannot write " + SK_WideCharToUTF8 (path);
  }

  fputs ("game\trate\tfps\ttry\tresult\tsecs\thits\tenemies\tkilled\tblocks\tbullets\tshots\tlast_kill\tcore_died\twhat_hit\tfire\n", play.out);
  fputs ("game\trate\ttry\tid\tborn\tdied\thp\tfired\tway\tx\tz\tlast_x\tlast_z\n", play.enemies);

  play.games = std::move (games);
  play.rates.assign (rates.begin (), rates.end ());

  play.game    = play.rate = 0;
  play.attempt = 1;
  play.starts  = play.won = play.lost = 0;
  play.stop    = false;

  play.saved_fps          = __target_fps;
  play.saved_invulnerable = SK_FAR_DebugTools_Invulnerable (false);

  // (A command within a command does nothing: the frame rate and the tracker are set from the game's step)
  Step (step_e::wait);

  return std::format ("{} hacking games x {} rates, {} tries each", play.games.size (), play.rates.size (), play.tries);
}
