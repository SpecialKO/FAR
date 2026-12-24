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
// NieR:Automata - the fight log (part of the FAR plug-in)
//
//   A debugging aid, the boss mode of the scene runner (scene_runner.cpp, boss:): writes down what each
//     enemy of a fight does, and compares it between two frame rates.  Two parts:
//
//   1. What they do.  An enemy's behaviour is a number, its state (+670h), with steps (+674h), and the
//        animation that plays: the blend at [[+860h]+1C0h] (or +1A0h) holds the animations it mixes, a
//          list from +10h on (the next at +28h), each with its name at +38h and its weight at +150h.
//            Each time one of these lasts is a deed: how long by the game's own clock, how far the enemy
//              moved and turned, what it shot, and how often the player was hit.  An attack is an
//                animation, or a few.  With several of each kind from both rates, the middle ones are
//                  compared, and the two runs at the first rate show how much is chance.
//
//   2. What they count.  Every value of the object (4 bytes each; its size is in the heap's header before
//        it) is compared with the frame before.  Most of what moves by the same amount in each frame does
//          so by the length of a frame: half as much at twice the rate.  What moves by the same amount at
//            both rates works per frame, and so does a value that goes the same share of its way in each
//              frame.  This needs no luck with the attacks: it finds the fault in the act.
//
//   The player's hits are counted where the game takes the damage off (exe+434530), which it also does if
//     the health may not go down.  A bullet is an entity of its own (4xxxxh, 31xxxh) from a stock its owner
//       has and uses again and again, with the owner's handle in it: a shot lasts while one moves.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FightLog"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <format>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
  constexpr ptrdiff_t obj_pos    = 0x50,
                      obj_yaw    = 0x94,
                      obj_state  = 0x670,       // ... and its step
                      obj_hp     = 0x858,
                      obj_motion = 0x860;

  constexpr size_t    words_most = 0x40000 / 4,
                      page_words = 0x1000  / 4;

  constexpr size_t    crowd      = 80,          // of a kind: there for the looks, only counted
                      samples    = 6;           // ... of which so many show what they count

  struct vec_s { float x = 0.0f, y = 0.0f, z = 0.0f; };

  float
  Way (const vec_s& a, const vec_s& b)
  {
    return std::sqrt ((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
  }

  enum part_e { part_state, part_step, part_motion, parts };

  // Something an enemy did once
  struct deed_s
  {
    uint32_t    id     = 0;                     // its class (Em3000: 23000h)
    part_e      part   = part_state;
    std::string what;                           // "3f0", "3f0/3", "1500"
    int         run    = 0;
    double      at     = 0.0;                   // seconds into the run
    float       secs   = 0.0f;                  // the game's
    float       path   = 0.0f, away = 0.0f;     // metres, all of them and from the start to the end
    float       turned = 0.0f;                  // degrees
    float       frames = 0.0f;
    int         shots  = 0, hits = 0, damage = 0;
    float       rush   = NAN;                   // seconds from a tenth to 70 % of its way (2 m or more)
    std::string in;                             // the state it began in (steps, animations)
    vec_s       from;
    bool        whole  = false;                 // seen from its start on

    std::vector <std::pair <float, float>> track; // seconds and path, in the frames it moved
  };

  struct shot_s
  {
    uint32_t    id    = 0, owner = 0;           // classes
    int         run   = 0;
    float       secs  = 0.0f, path = 0.0f;
  };

  // A bullet that is there, in flight or not
  struct bullet_s
  {
    shot_s      shot;
    vec_s       pos;
    bool        flies = false;
    bool        ours  = false;                  // the players' (2B's, 9S's, their Pods'): never an enemy's
    float       rests = 0.0f;                   // seconds it has not moved for
    uint64_t    seen  = 0;
  };

  struct fighter_s
  {
    uint32_t               id    = 0;
    uintptr_t              obj   = 0;
    uint64_t               seen  = 0, frames = 0;
    vec_s                  pos;
    float                  yaw   = 0.0f;
    std::array <deed_s, parts> now;

    std::vector <uint32_t> words;               // the object, a frame ago
    std::vector <uint8_t>  pages;               // ... what of it could be read
    std::vector <float>    moved;               // ... and how much each value changed then
    int                    state = -1;
    bool                   traced = false;
  };

  // How a value moves while an enemy is in a state.  The step most frames have is found by a vote: each
  //   frame with the candidate's step counts for it, each other one against it, and at none the next one
  //     is the candidate.
  struct vote_s
  {
    float    value = 0.0f;
    uint32_t count = 0, votes = 0;              // the vote; for this candidate in all

    void
    Cast (float v, float slack)
    {
      if      (count == 0)                     { value = v; count = votes = 1; }
      else if (std::abs (v - value) <= slack)  { ++count; ++votes;             }
      else                                       --count;
    }
  };

  struct trace_s
  {
    uint32_t changes = 0, follows = 0;          // frames it changed in; in the frame before, too
    uint32_t shares  = 0;                       // ... and by how much could be compared
    vote_s   step, share;                       // what is added; what is left of the last step
    bool     whole   = false;                   // an integer
  };

  struct rate_s
  {
    std::unordered_map <uint64_t, trace_s> traces;   // class, state, offset
    uint64_t                               frames = 0;
  };

  struct run_s { int rate = 0; double secs = 0.0; };

  struct fight_s
  {
    std::vector <run_s>                        runs;
    std::map <int, rate_s>                     rates;
    std::vector <deed_s>                       deeds;
    std::vector <shot_s>                       shots;

    // The run that plays
    uint64_t                                   frame = 0;
    double                                     time  = 0.0;
    float                                      step  = 0.0f; // the frame's length, in the game's seconds
    bool                                       quiet = false; // a cutscene, or a hacking game
    uint32_t                                   main  = 0;    // the boss's class
    std::unordered_map <uint32_t, fighter_s>   fighters;
    std::unordered_map <uint32_t, bullet_s>    bullets;
    std::unordered_map <uint32_t, size_t>      owner_at;     // where a bullet of a class has its owner's handle
    std::unordered_map <uint32_t, int>         there, before; // how many of each class, in this frame and the last

    // Since the last spell began
    std::map <std::string, int>                seen;
    double                                     news  = 0.0;

    std::atomic <int>                          hits = 0, damage = 0;
    std::atomic <uintptr_t>                    player = 0;
  } fight;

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

  // The object's size: the game's heap keeps its address and size before it
  size_t
  SizeOf (uintptr_t obj)
  {
    uintptr_t head [3] = { };

    if (Peek (obj - 0x30, head) && head [0] == obj && head [2] > 0x900 && head [2] <= head [1] && head [2] <= words_most * 4)
      return head [2] & ~static_cast <size_t> (3);

    return 0;
  }

  // The animation with the most weight, or ""
  std::string
  Motion (uintptr_t obj)
  {
    uintptr_t motion = 0, blend = 0, child = 0;

    if (! Peek (obj + obj_motion, motion))
      return { };

    if (! (Peek (motion + 0x1C0, blend) && blend != 0) && ! (Peek (motion + 0x1A0, blend) && blend != 0))
      return { };

    std::string best;
    float       most = -1.0f;

    Peek (blend + 0x10, child);

    for ( int n = 0 ; child != 0 && n < 12 ; ++n )
    {
      float weight    = 0.0f;
      char  name [17] = { };

      if (! (Peek (child + 0x150, weight) && PeekBytes (child + 0x38, name, 16)))
        break;

      if (weight > most && weight <= 1.5f && isalnum (static_cast <unsigned char> (name [0])))
      {
        const std::string text = name;

        if (std::all_of (text.begin (), text.end (), [](unsigned char c) { return isalnum (c) || c == '_'; }))
        {
          best = text;
          most = weight;
        }
      }

      uintptr_t next = 0;
      Peek (child + 0x28, next);
      child = next;
    }

    return best;
  }

  std::string
  ClassName (uint32_t id)
  {
    return std::format ("{}{:04x}", (id >> 16) == 2 ? "em" : "", id & 0xFFFF);
  }

  ////////////////////////////////////////////////////////////////////////////
  // The player's hits
  ////////////////////////////////////////////////////////////////////////////
  using Damage_pfn = uint64_t (__fastcall *)(uintptr_t player, int damage, int a3, float a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8);
        Damage_pfn Damage_Original = nullptr;

  // ... and those of whoever else asks
  std::atomic <uintptr_t> asked_player = 0;
  std::atomic <int>       asked_hits   = 0, asked_damage = 0;

  uint64_t
  __fastcall
  Damage_Detour (uintptr_t player, int damage, int a3, float a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8)
  {
    if (player == asked_player.load (std::memory_order_relaxed) && damage > 0)
    {
      asked_hits   ++;
      asked_damage += damage;
    }

    if (player == fight.player.load (std::memory_order_relaxed) && damage > 0)
    {
      fight.hits  ++;
      fight.damage += damage;
    }

    return Damage_Original (player, damage, a3, a4, a5, a6, a7, a8);
  }

  void
  HookDamage (void)
  {
    static bool tried = false;

    if (std::exchange (tried, true))
      return;

    uint8_t* at = SK_FAR_Input_FindPattern ( "Player damage",
      "48 8B C4 57 41 54 41 55 41 56 41 57 48 81 EC A0 00 00 00 48 C7 44 24 38 FE FF FF FF 48 89 58 08 48 89 68 10 48 89 70 18 "
      "0F 29 70 C8 0F 29 78 B8 44 0F 29 40 A8 44 0F 29 48 98 0F 28 F3 41 8B F0 8B FA 48 8B D9 F7 05 ?? ?? ?? ?? 00 40 00 00" );

    const bool hooked = at != nullptr &&
      MH_OK == SK_CreateFuncHook (L"NieR:Automata Player Damage (debug)", at, Damage_Detour, static_cast_p2p <void> (&Damage_Original)) &&
      MH_OK == SK_EnableHook     (at);

    SK_LOGi0 (L"Fight log: the player's hits are %hs", hooked ? "counted" : "not counted: their code was not found");
  }

  ////////////////////////////////////////////////////////////////////////////
  // What they do
  ////////////////////////////////////////////////////////////////////////////
  void
  Close (fighter_s& f, deed_s& d)
  {
    if (d.whole && d.frames > 1.0f && ! d.what.empty ())
    {
      d.away = Way (d.from, f.pos);

      // How long the main part of the way takes: an ease toward a point that goes by the frame
      //   is through it in half the time at twice the rate, however far the point is
      if (d.path >= 2.0f)
      {
        const auto when = [&](float share)
        {
          const float at = share * d.path;
          float       t0 = 0.0f, p0 = 0.0f;

          for ( const auto& [t, p] : d.track )
          {
            if (p >= at)
              return p > p0 ? t0 + (t - t0) * (at - p0) / (p - p0) : t;

            t0 = t;
            p0 = p;
          }

          return d.secs;
        };

        d.rush = when (0.7f) - when (0.1f);
      }

      d.track.clear ();
      d.track.shrink_to_fit ();

      fight.deeds.push_back (d);
    }

    d = { };
  }

  void
  Open (fighter_s& f, part_e part, const std::string& what, bool whole)
  {
    deed_s& d = f.now [part];

    d.id    = f.id;
    d.part  = part;
    d.what  = what;
    d.run   = static_cast <int> (fight.runs.size ());
    d.at    = fight.time;
    d.from  = f.pos;
    d.whole = whole;
    d.in    = part == part_state ? std::string { } : f.now [part_state].what;

    if (part == part_motion && f.id == fight.main && ! what.empty () && ++fight.seen [what] <= 2)
      fight.news = fight.time;
  }

  // The enemy whose handle a bullet has in it
  fighter_s*
  OwnerOf (uintptr_t obj, uint32_t id)
  {
    static std::array <uint32_t, 0x2000 / 4> words;

    const size_t size = std::min (SizeOf (obj) / 4, words.size ());

    if (size == 0 || ! PeekBytes (obj, words.data (), size * 4))
      return nullptr;

    const auto whose = [&](size_t i) -> fighter_s*
    {
      const auto f = words [i] != 0 ? fight.fighters.find (words [i]) : fight.fighters.end ();
      return f != fight.fighters.end () ? &f->second : nullptr;
    };

    if (const auto known = fight.owner_at.find (id); known != fight.owner_at.end ())
      return known->second < size ? whose (known->second) : nullptr;

    for ( size_t i = 0 ; i < size ; ++i )
    {
      if (fighter_s* f = whose (i); f != nullptr)
      {
        SK_LOGi0 (L"Fight log: bullets of %05x have their owner at +%zx", id, i * 4);

        fight.owner_at [id] = i;
        return f;
      }
    }

    return nullptr;
  }

  void
  Lands (bullet_s& b)
  {
    if (b.flies && b.shot.owner != 0 && b.shot.secs > 0.02f)
      fight.shots.push_back (b.shot);

    b.flies = false;
  }

  void
  Bullet (uint32_t handle, uintptr_t obj, uint32_t id, uintptr_t info)
  {
    vec_s pos;

    if (! Peek (obj + obj_pos, pos))
      return;

    auto [it, is_new] = fight.bullets.try_emplace (handle);
    bullet_s& b       = it->second;

    const float way = is_new ? 0.0f : Way (b.pos, pos);

    b.pos  = pos;
    b.seen = fight.frame;

    // The name it was made with: "pl0000" for the players' and their Pods' bullets, which keep the
    //   enemy they aim at (em5100's handle at +da0: they were its shots), "BehaviorWeapon..." for
    //     their weapons', "BehaviorFunnel..." for their Pods' lasers
    if (is_new)
    {
      char name [32] = { };

      if (info != 0 && PeekBytes (info + 0x08, name, sizeof (name) - 1))
        b.ours = strncmp (name, "pl", 2) == 0 || strncmp (name, "BehaviorWeapon", 14) == 0 || strncmp (name, "BehaviorFunnel", 14) == 0;
    }

    if (b.ours)
      return;

    // (Over a hundred metres a second: it was put there)
    if (way > 100.0f * fight.step + 1.0f)
      Lands (b);

    else if (way > 1e-4f)
    {
      fighter_s* f = b.flies ? nullptr : OwnerOf (obj, id);

      // (One that sits where its owner is, is a part of it that goes along: em5100's two Et2000)
      if (vec_s at; f != nullptr && Peek (f->obj + obj_pos, at) && Way (at, pos) < 1e-3f)
        return;

      if (! b.flies)
      {
        b.flies      = true;
        b.shot       = { };
        b.shot.id    = id;
        b.shot.run   = static_cast <int> (fight.runs.size ());

        if (f != nullptr)
        {
          b.shot.owner = f->id;

          for ( auto& d : f->now )
            d.shots++;
        }
      }

      b.shot.path += way;
      b.shot.secs += fight.step;
      b.rests      = 0.0f;
    }

    // (Still for a while: 4 frames at 60 FPS, 8 at 120; in frames, a short stop was a new shot at
    //   the higher rate only)
    else if ((b.rests += fight.step) > 0.06f)
      Lands (b);
  }

  // Everything in the object that is not what it was a frame ago
  void
  Trace (fighter_s& f, int state)
  {
    const size_t words = f.words.empty () ? SizeOf (f.obj) / 4 : f.words.size ();

    if (words == 0)
      return;

    static std::vector <uint32_t> now;
    static std::vector <uint8_t>  pages;

    now  .resize (words);
    pages.resize ((words + page_words - 1) / page_words);

    for ( size_t p = 0 ; p < pages.size () ; ++p )
      pages [p] = PeekBytes (f.obj + p * 0x1000, now.data () + p * page_words, std::min (page_words, words - p * page_words) * 4) ? 1 : 0;

    const bool first = f.words.empty ();

    if (first)
      f.moved.assign (words, 0.0f);

    // (The frame a state begins in is neither's)
    const bool same   = (! first) && state == f.state && ! fight.quiet;
    auto&      traces = fight.rates [fight.runs.back ().rate].traces;

    // (A value that is not huge, tiny or a small integer)
    const auto real = [](uint32_t x) { const uint32_t e = x >> 23 & 0xFF; return (x & 0x7FFFFFFF) == 0 || (e > 0x7F - 24 && e < 0x7F + 20); };

    for ( size_t p = 0 ; p < pages.size () && ! first ; ++p )
    {
      if (! (pages [p] && f.pages [p]))
        continue;

      const size_t end = std::min (words, (p + 1) * page_words);

      for ( size_t i = p * page_words ; i < end ; ++i )
      {
        const uint32_t a = f.words [i], b = now [i];

        if (a == b)
        {
          f.moved [i] = 0.0f;
          continue;
        }

        const float last = f.moved [i];
        float       d    = 0.0f, size = 0.0f;
        bool        whole = false;

        if (real (a) && real (b))
        {
          float x, y;
          memcpy (&x, &a, 4);
          memcpy (&y, &b, 4);

          d    = y - x;
          size = std::max (std::abs (x), std::abs (y));
        }

        else if (a < 0x1000000 && b < 0x1000000)
        {
          d     = static_cast <float> (static_cast <int32_t> (b) - static_cast <int32_t> (a));
          whole = true;
        }

        f.moved [i] = d;

        // (Too small to tell its steps apart)
        if ((! same) || d == 0.0f || (! whole && std::abs (d) < size * 2e-5f))
          continue;

        auto& t = traces [static_cast <uint64_t> (f.id & 0xFFFF) << 48 | static_cast <uint64_t> (state & 0xFFFFFF) << 24 | i * 4];

        t.whole    = whole;
        t.changes += 1;
        t.follows += last != 0.0f ? 1 : 0;

        t.step.Cast (d, whole ? 0.0f : std::max (std::abs (t.step.value) * 0.002f, size * 3e-7f));

        if (last != 0.0f && ! whole && std::abs (d) > size * 2e-4f)
        {
          t.shares++;
          t.share.Cast (d / last, 0.002f);
        }
      }
    }

    f.words.swap (now);
    f.pages.swap (pages);
  }

  ////////////////////////////////////////////////////////////////////////////
  // The comparison
  ////////////////////////////////////////////////////////////////////////////
  struct middle_s { float low = 0.0f, mid = 0.0f, high = 0.0f; size_t n = 0; };

  middle_s
  Middle (std::vector <float> v)
  {
    std::erase_if (v, [](float x) { return std::isnan (x); });

    if (v.empty ())
      return { };

    std::sort (v.begin (), v.end ());

    const auto at = [&](double share) { return v [static_cast <size_t> (std::lround (share * static_cast <double> (v.size () - 1)))]; };

    return { at (0.2), v.size () % 2 == 1 ? v [v.size () / 2] : 0.5f * (v [v.size () / 2 - 1] + v [v.size () / 2]), at (0.8), v.size () };
  }

  struct measure_s
  {
    const char* name;
    const char* unit;
    float       least;                          // a smaller difference is none
    float     (*of)(const deed_s&);
  };

  constexpr measure_s measures [] = {
    { "lasts",       " s",   0.045f, [](const deed_s& d) { return d.secs; } },
    { "moves",       " m",   0.4f,   [](const deed_s& d) { return d.path; } },
    { "gets away",   " m",   0.4f,   [](const deed_s& d) { return d.away; } },
    { "turns",       " deg", 8.0f,   [](const deed_s& d) { return d.turned; } },
    { "goes 10 to 70 % of its way in", " s", 0.03f, [](const deed_s& d) { return d.rush; } },
    { "shoots",      "",     0.9f,   [](const deed_s& d) { return static_cast <float> (d.shots); } },
    { "hits",        "",     0.9f,   [](const deed_s& d) { return static_cast <float> (d.hits); } },
    { "damage",      "",     1.0f,   [](const deed_s& d) { return static_cast <float> (d.damage); } },
  };

  const char*
  PartName (int part)
  {
    return part == part_motion ? "animation" : part == part_step ? "step" : "state";
  }

  // Twice as much, or half: it goes by the frame
  std::string
  Looks (float share, float by)
  {
    if (std::abs (share - by)        < 0.12f * by)  return ", AS MUCH MORE AS THERE ARE FRAMES";
    if (std::abs (share - 1.0f / by) < 0.12f / by)  return ", as much less as there are more frames";

    return { };
  }

  using kind_t = std::tuple <uint32_t, int, std::string>; // class, part, what

  std::map <kind_t, std::map <int, std::vector <const deed_s *>>>
  Kinds (void)
  {
    std::map <kind_t, std::map <int, std::vector <const deed_s *>>> out;

    for ( const auto& d : fight.deeds )
      out [{ d.id, d.part, d.what }][d.run].push_back (&d);

    return out;
  }

  // The runs at a rate (they count from 1)
  std::vector <int>
  RunsAt (int rate)
  {
    std::vector <int> out;

    for ( size_t i = 0 ; i < fight.runs.size () ; ++i )
    {
      if (fight.runs [i].rate == rate)
        out.push_back (static_cast <int> (i + 1));
    }

    return out;
  }

  std::string
  CompareDeeds (int rate_a, int rate_b)
  {
    const auto runs_a = RunsAt (rate_a), runs_b = RunsAt (rate_b);
    const float by    = static_cast <float> (rate_b) / static_cast <float> (rate_a);

    struct odd_s { float more; std::string text; };
    std::vector <odd_s>       odd;
    std::vector <std::string> never;
    int                       compared = 0, few = 0;

    const auto                                       kinds = Kinds ();
    std::map <std::pair <uint32_t, std::string>, int> steps; // of each state

    for ( const auto& [kind, by_run] : kinds )
    {
      const auto& [id, part, what] = kind;

      if (part == part_step)
        steps [{ id, what.substr (0, what.find ('/')) }]++;
    }

    for ( const auto& [kind, by_run] : kinds )
    {
      const auto& [id, part, what] = kind;

      std::vector <const deed_s *> a, b;

      const auto take = [&](const std::vector <int>& runs, std::vector <const deed_s *>& out)
      {
        for ( const int r : runs )
        {
          if (const auto it = by_run.find (r); it != by_run.end ())
            out.insert (out.end (), it->second.begin (), it->second.end ());
        }
      };

      take (runs_a, a);
      take (runs_b, b);

      const std::string name = std::format ("{} {} {}", ClassName (id), PartName (part), what);

      if (a.size () < 3 || b.size () < 3)
      {
        // (Each of the first rate's runs had it twice, the other none)
        const bool always = runs_a.size () > 1 && std::all_of (runs_a.begin (), runs_a.end (), [&](int r)
                                                    { const auto it = by_run.find (r); return it != by_run.end () && it->second.size () >= 2; });

        // (... and so many were to be expected that none is less than a 1 % chance: how a fight goes
        //   depends on the player, so as many as the state it comes in was there for)
        const auto often = [&]
        {
          double expected = static_cast <double> (a.size ()) / static_cast <double> (runs_a.size ()) * static_cast <double> (runs_b.size ());

          std::map <std::string, int> states;

          for ( const auto* d : a )
            states [d->in]++;

          const auto in = std::max_element (states.begin (), states.end (), [](const auto& x, const auto& y) { return x.second < y.second; });

          if (in != states.end () && ! in->first.empty ())
          {
            const auto it = kinds.find ({ id, part_state, in->first });

            const auto count = [&](const std::vector <int>& runs)
            {
              size_t n = 0;

              for ( const int r : runs )
              {
                if (it != kinds.end ())
                  if (const auto list = it->second.find (r); list != it->second.end ())
                    n += list->second.size ();
              }

              return static_cast <double> (n);
            };

            const double state_a = count (runs_a), state_b = count (runs_b);

            expected = state_a > 0.0 ? static_cast <double> (a.size ()) * state_b / state_a : 0.0;
          }

          return expected >= 4.6;
        };

        if (b.empty () && always && part != part_step && often ())
          never.push_back (std::format ("{} ({} times at {} FPS)", name, a.size (), rate_a));

        few++;
        continue;
      }

      compared++;

      // (A state with one step: said once)
      if (part == part_step && steps [{ id, what.substr (0, what.find ('/')) }] < 2)
        continue;

      for ( const auto& m : measures )
      {
        const auto middle = [&](const std::vector <const deed_s *>& list)
        {
          std::vector <float> v;

          for ( const auto* d : list )
            v.push_back (m.of (*d));

          return Middle (std::move (v));
        };

        const middle_s ma = middle (a), mb = middle (b);

        // How far the first rate's runs are from each other by themselves
        float chance = 0.0f, low = 1e30f, high = -1e30f;

        // (Not all of them have it)
        if (ma.n < 3 || mb.n < 3)
          continue;

        int with = 0;

        for ( const int r : runs_a )
        {
          if (const auto it = by_run.find (r); it != by_run.end () && it->second.size () >= 2)
          {
            const middle_s one = middle (it->second);

            if (one.n < 2)
              continue;

            low  = std::min (low,  one.mid);
            high = std::max (high, one.mid);
            with++;
          }
        }

        if (high > low)
          chance = high - low;

        const float apart = std::abs (mb.mid - ma.mid);

        if (apart < m.least || apart < 0.1f * std::max (ma.mid, mb.mid) || apart < 1.25f * chance)
          continue;

        // (Most of each rate's lie outside most of the other's)
        if (! (mb.mid > ma.high && ma.mid < mb.low) && ! (mb.mid < ma.low && ma.mid > mb.high))
          continue;

        const float share = ma.mid > 1e-3f ? mb.mid / ma.mid : 99.0f;

        odd.push_back ({ std::abs (std::log (std::clamp (share, 0.01f, 99.0f))),
                         std::format ( "{} {} {:.2f}{} at {} FPS ({:.2f} to {:.2f}, {} times) and {:.2f}{} at {} ({:.2f} to {:.2f}, {} times){}", name,
                                         m.name, ma.mid, m.unit, rate_a, ma.low, ma.high, ma.n, mb.mid, m.unit, rate_b, mb.low, mb.high, mb.n,
                                           Looks (share, by) + (runs_a.size () > 1 && with < 2 ? std::format (" (only one {} FPS run had it)", rate_a)
                                                                                               : std::string { }) ) });
      }
    }

    std::sort (odd.begin (), odd.end (), [](const odd_s& x, const odd_s& y) { return x.more > y.more; });

    std::string out = std::format ( "  What they do, {} against {} FPS: {} things compared, {} seen too seldom, {} differ\n", rate_a, rate_b, compared, few,
                                      odd.size () );

    for ( size_t i = 0 ; i < odd.size () && i < 40 ; ++i )
      out += "    " + odd [i].text + "\n";

    for ( const auto& n : never )
      out += std::format ("    NEVER at {} FPS: {}\n", rate_b, n);

    return out;
  }

  // The values that move by the frame
  std::string
  CompareTraces (int rate_a, int rate_b)
  {
    const auto& a = fight.rates [rate_a].traces;
    const auto& b = fight.rates [rate_b].traces;

    const float by = static_cast <float> (rate_b) / static_cast <float> (rate_a);

    struct line_s { std::set <uint32_t> states; uint32_t times_a = 0, times_b = 0; float value = 0.0f; };

    std::map <std::tuple <uint32_t, uint32_t, int, int>, line_s> by_frame; // class, offset, kind, value
    int  timed = 0, eased = 0;

    for ( const auto& [key, ta] : a )
    {
      const auto it = b.find (key);

      if (it == b.end ())
        continue;

      const trace_s& tb = it->second;

      const uint32_t id = static_cast <uint32_t> (key >> 48), state = static_cast <uint32_t> (key >> 24) & 0xFFFFFF,
                     at = static_cast <uint32_t> (key & 0xFFFFFF);

      // (A value that rests every other frame at the higher rate already goes by the time)
      // (A short ramp counts: the same step a dozen frames in a row at both rates)
      if (ta.changes < 12 || tb.changes < 12 || ta.whole != tb.whole || ta.follows * 10 < ta.changes * 7 || tb.follows * 10 < tb.changes * 7)
        continue;

      const auto most = [](const vote_s& v, uint32_t of) { return v.votes * 2 >= of && v.votes >= 10; };

      const auto add = [&](int kind, float value, uint32_t na, uint32_t nb)
      {
        auto& l = by_frame [{ id, at, kind, static_cast <int> (std::lround (value * 1000.0f)) }];

        l.states.insert (state);
        l.times_a += na;
        l.times_b += nb;
        l.value    = value;
      };

      if (most (ta.step, ta.changes) && most (tb.step, tb.changes))
      {
        const float sa = ta.step.value, sb = tb.step.value;

        if (std::abs (sa - sb) <= 0.01f * std::abs (sa))
          add (ta.whole ? 2 : 0, sa, ta.step.votes, tb.step.votes);

        else if (std::abs (sa - sb * by) <= 0.03f * std::abs (sa))
          ++timed;

        continue;
      }

      if (most (ta.share, ta.shares) && most (tb.share, tb.shares))
      {
        const float sa = ta.share.value, sb = tb.share.value;

        // (What is left: the same is per frame, its root at twice the rate is right)
        if (sa > 0.2f && sa < 0.995f)
        {
          if      (std::abs (sb - sa)                          <= 0.12f * (1.0f - sa))  add (1, sa, ta.share.votes, tb.share.votes);
          else if (std::abs (sb - std::pow (sa, 1.0f / by))    <= 0.12f * (1.0f - sa))  ++eased;
        }
      }
    }

    std::string counters, out;
    int         found = 0;

    for ( const auto& [key, l] : by_frame )
    {
      const auto& [id, at, kind, rounded] = key;

      if (kind == 2)
      {
        counters += std::format ("{}{}+{:x} ({:+.0f})", counters.empty () ? "" : ", ", ClassName (0x20000 | id), at, l.value);
        continue;
      }

      std::string states;
      int         n = 0;

      for ( const uint32_t s : l.states )
      {
        if (++n <= 6)
          states += std::format ("{}{:x}", n > 1 ? ", " : "", s);
      }

      if (n > 6)
        states += std::format (" and {} more", n - 6);

      if (++found > 60)
        continue;

      out += kind == 0 ? std::format ( "    {}+{:x} goes {:+.5g} in every frame at both rates ({} and {} times, in state {})\n", ClassName (0x20000 | id), at,
                                         l.value, l.times_a, l.times_b, states )
                       : std::format ( "    {}+{:x} goes {:.1f} % of its way in every frame at both rates ({} and {} times, in state {})\n",
                                         ClassName (0x20000 | id), at, (1.0f - l.value) * 100.0f, l.times_a, l.times_b, states );
    }

    return std::format ( "  What they count, {} against {} FPS: {} values go by the frame, {} steps and {} eases go by the time\n", rate_a, rate_b, found,
                           timed, eased ) + out +
           (found > 60 ? std::format ("    and {} more\n", found - 60) : std::string { }) +
           (counters.empty () ? std::string { } : "    Whole numbers that count frames: " + counters + "\n");
  }

  // What was seen, for each run
  std::string
  Table (void)
  {
    struct row_s { double secs = 0.0; std::string text; };
    std::vector <row_s> rows;

    for ( const auto& [kind, by_run] : Kinds () )
    {
      const auto& [id, part, what] = kind;

      if (part == part_step || (id != fight.main && part == part_state))
        continue;

      row_s       row;
      std::string times, secs, path, turned, shots, hits;

      for ( int r = 1 ; r <= static_cast <int> (fight.runs.size ()) ; ++r )
      {
        const auto it = by_run.find (r);

        const auto add = [&](std::string& to, size_t which, int digits)
        {
          std::vector <float> v;

          if (it != by_run.end ())
          {
            for ( const auto* d : it->second )
              v.push_back (measures [which].of (*d));
          }

          to += (to.empty () ? "" : " / ") + (v.empty () ? std::string ("-") : std::format ("{:.{}f}", Middle (v).mid, digits));
        };

        times += std::format ("{}{}", times.empty () ? "" : " / ", it != by_run.end () ? it->second.size () : 0);

        add (secs,   0, 2);
        add (path,   1, 1);
        add (turned, 3, 0);
        add (shots,  5, 0);
        add (hits,   6, 0);

        if (it != by_run.end ())
        {
          for ( const auto* d : it->second )
            row.secs += d->secs;
        }
      }

      row.text = std::format ("    {:<24} {:<14} {:<22} {:<20} {:<18} {:<12} {}\n", std::format ("{} {} {}", ClassName (id), PartName (part), what),
                                times, secs, path, turned, shots, hits);
      rows.push_back (std::move (row));
    }

    if (rows.empty ())
      return "  Nothing was seen of the fight\n";

    std::sort (rows.begin (), rows.end (), [](const row_s& x, const row_s& y) { return x.secs > y.secs; });

    std::string out = std::format ("    {:<24} {:<14} {:<22} {:<20} {:<18} {:<12} {}\n", "(each run's middle one)", "times", "seconds", "metres", "degrees", "bullets", "hits");

    for ( size_t i = 0 ; i < rows.size () && i < 70 ; ++i )
      out += rows [i].text;

    if (rows.size () > 70)
      out += std::format ("    and {} more\n", rows.size () - 70);

    return out;
  }

  // Their bullets
  std::string
  Shots (void)
  {
    std::map <std::pair <uint32_t, uint32_t>, std::map <int, std::pair <std::vector <float>, std::vector <float>>>> by_kind; // owner, class: speed, life

    for ( const auto& s : fight.shots )
    {
      auto& k = by_kind [{ s.owner, s.id }][s.run];

      k.first .push_back (s.path / s.secs);
      k.second.push_back (s.secs);
    }

    std::string out;

    for ( const auto& [kind, by_run] : by_kind )
    {
      std::string times, speed, life;

      for ( int r = 1 ; r <= static_cast <int> (fight.runs.size ()) ; ++r )
      {
        const auto it = by_run.find (r);
        const bool is = it != by_run.end ();

        times += std::format ("{}{}", r > 1 ? " / " : "", is ? it->second.first.size () : 0);
        speed += (r > 1 ? " / " : "") + (is ? std::format ("{:.1f}", Middle (it->second.first) .mid) : std::string ("-"));
        life  += (r > 1 ? " / " : "") + (is ? std::format ("{:.2f}", Middle (it->second.second).mid) : std::string ("-"));
      }

      out += std::format ("    {} of {}: {} of them, {} m/s, for {} s\n", std::format ("{:05x}", kind.second), ClassName (kind.first), times, speed, life);
    }

    return out.empty () ? std::string { } : "  Their bullets\n" + out;
  }
} // namespace

////////////////////////////////////////////////////////////////////////////
// For the scene runner
////////////////////////////////////////////////////////////////////////////
std::string
SK_FAR_FightLog_Motion (uintptr_t obj)
{
  return Motion (obj);
}

void
SK_FAR_FightLog_Damage (uintptr_t player, int& hits, int& damage)
{
  HookDamage ();

  const bool same = asked_player.exchange (player) == player;

  hits   = asked_hits  .exchange (0);
  damage = asked_damage.exchange (0);

  if (! same)
    hits = damage = 0;
}

void
SK_FAR_FightLog_Clear (void)
{
  HookDamage ();

  fight.runs .clear ();
  fight.rates.clear ();
  fight.deeds.clear ();
  fight.shots.clear ();
  fight.fighters.clear ();
  fight.bullets .clear ();
}

void
SK_FAR_FightLog_Run (int rate)
{
  fight.runs.push_back ({ rate });

  fight.frame  = 0;
  fight.time   = 0.0;
  fight.main   = 0;
  fight.hits   = 0;
  fight.damage = 0;

  fight.fighters.clear ();
  fight.bullets .clear ();
  fight.before  .clear ();
  fight.there   .clear ();

  SK_FAR_FightLog_Spell ();
}

void
SK_FAR_FightLog_Spell (void)
{
  fight.seen.clear ();
  fight.news = fight.time;
}

double
SK_FAR_FightLog_News (void)
{
  return fight.news;
}

void
SK_FAR_FightLog_Frame (double time, uint32_t main, uintptr_t player, bool quiet)
{
  if (fight.runs.empty ())
    return;

  float step = 1.0f;
  SK_FAR_DebugTools_TimeStep (step);

  fight.frame++;
  fight.time   = time;
  fight.step   = std::clamp (step, 0.0f, 10.0f) / 60.0f;
  fight.main   = main;
  fight.quiet  = quiet;
  fight.player = player;

  fight.before.swap (fight.there);
  fight.there.clear ();
}

// Each entity that is there, each frame
void
SK_FAR_FightLog_Entity (uint32_t handle, uintptr_t obj, uint32_t id, uintptr_t info)
{
  if (fight.runs.empty ())
    return;

  if ((id >> 16) == 4 || (id >> 12) == 0x31)
    return Bullet (handle, obj, id, info);

  if ((id >> 16) != 2)
    return;

  fight.there [id]++;

  if (const auto b = fight.before.find (id); id != fight.main && b != fight.before.end () && b->second > static_cast <int> (crowd))
    return;

  vec_s pos;
  float yaw   = 0.0f;
  int   state = 0, step = 0;

  if (! (Peek (obj + obj_pos, pos) && Peek (obj + obj_yaw, yaw) && Peek (obj + obj_state, state) && Peek (obj + obj_state + 4, step)))
    return;

  auto [it, is_new] = fight.fighters.try_emplace (handle);
  fighter_s& f      = it->second;

  if (is_new)
  {
    f.id  = id;
    f.obj = obj;
    f.pos = pos;
    f.yaw = yaw;

    f.traced = static_cast <size_t> (std::count_if (fight.fighters.begin (), fight.fighters.end (), [&](const auto& other)
                                       { return other.second.id == id && other.second.traced; })) < samples;
  }

  const float way  = Way (f.pos, pos);
  const float turn = std::abs (std::remainder (yaw - f.yaw, 6.2831853f)) * 57.29578f;

  f.seen = fight.frame;

  // The update that changed the state or the animation also moved the enemy by the new one: the
  //   desert boss's dash after animation 0554 showed up as 0554's last frame, a frame of 1.0 m at
  //     60 FPS and 0.5 m at 120.  So what ends here ends where the enemy was a frame ago, and what
  //       begins here begins there and gets this frame's move.
  const std::string now [parts] = { std::format ("{:x}", state), std::format ("{:x}/{}", state, step), Motion (obj) };

  for ( int p = 0 ; p < parts ; ++p )
  {
    if (now [p] == f.now [p].what && ! is_new)
      continue;

    Close (f, f.now [p]);
    Open  (f, static_cast <part_e> (p), now [p], (! is_new) && ! fight.quiet);
  }

  f.pos = pos;
  f.yaw = yaw;

  for ( auto& d : f.now )
  {
    d.secs   += fight.step;
    d.frames += 1.0f;
    d.path   += way;
    d.turned += turn;
    d.whole  &= ! fight.quiet;

    if (way > 1e-4f)
      d.track.emplace_back (d.secs, d.path);
  }

  if (f.traced && f.frames++ > 2 && f.obj == obj)
    Trace (f, state);

  f.state = state;
}

void
SK_FAR_FightLog_EndFrame (void)
{
  if (fight.runs.empty ())
    return;

  // Hit by the boss, or by the nearest one if there are several
  if (const int hits = fight.hits.exchange (0), damage = fight.damage.exchange (0); hits > 0)
  {
    vec_s      at;
    fighter_s* best = nullptr;
    float      dist = 1e30f;

    Peek (fight.player.load () + obj_pos, at);

    for ( auto& [handle, f] : fight.fighters )
    {
      if (const float d = Way (f.pos, at) + (f.id == fight.main ? 0.0f : 1e6f); d < dist)
      {
        best = &f;
        dist = d;
      }
    }

    if (best != nullptr)
    {
      for ( auto& d : best->now )
      {
        d.hits   += hits;
        d.damage += damage;
      }
    }
  }

  std::erase_if (fight.bullets, [](auto& it)
  {
    if (it.second.seen == fight.frame)
      return false;

    Lands (it.second);
    return true;
  });

  // (What it did last is not over, it was cut off)
  std::erase_if (fight.fighters, [](const auto& it) { return it.second.seen != fight.frame; });

  fight.rates [fight.runs.back ().rate].frames++;
  fight.runs.back ().secs += fight.step;
}

std::string
SK_FAR_FightLog_Report (void)
{
  if (fight.runs.empty ())
    return { };

  std::string out = std::format ("  The fight against {}: ", ClassName (fight.main));

  for ( size_t i = 0 ; i < fight.runs.size () ; ++i )
    out += std::format ("{}{:.0f} s at {} FPS", i > 0 ? ", " : "", fight.runs [i].secs, fight.runs [i].rate);

  out += "\n";

  const int first = fight.runs.front ().rate;

  std::set <int> others;

  for ( const auto& r : fight.runs )
  {
    if (r.rate != first && others.insert (r.rate).second)
    {
      out += CompareTraces (first, r.rate);
      out += CompareDeeds  (first, r.rate);
    }
  }

  return out + Shots () + Table ();
}

// Each deed on a line, for a closer look
bool
SK_FAR_FightLog_Write (const std::wstring& path)
{
  FILE* f = _wfsopen (path.c_str (), L"wb", _SH_DENYWR);

  if (f == nullptr)
    return false;

  fputs ("run\trate\tat\tenemy\tkind\twhat\tsecs\tframes\tpath\taway\tturned\tbullets\thits\tdamage\trush\tin\n", f);

  for ( const auto& d : fight.deeds )
    fputs (std::format ( "{}\t{}\t{:.3f}\t{}\t{}\t{}\t{:.4f}\t{:.0f}\t{:.3f}\t{:.3f}\t{:.1f}\t{}\t{}\t{}\t{}\t{}\n", d.run, fight.runs [d.run - 1].rate, d.at,
                           ClassName (d.id), PartName (d.part), d.what, d.secs, d.frames, d.path, d.away, d.turned, d.shots, d.hits, d.damage,
                             std::isnan (d.rush) ? std::string { } : std::format ("{:.3f}", d.rush), d.in ).c_str (), f);

  fclose (f);

  return true;
}
