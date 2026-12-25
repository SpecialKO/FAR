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
// NieR:Automata - how the scene runner's robot keeps out of the way of attacks (part of the FAR plug-in)
//
//   The game keeps every attack that can hit right now in a list (exe+1250b60): shots all the time they
//     fly, a blade or an arm only for the part of its swing that hurts.  Each has a shape (a ball, a line,
//       a line with a radius, a box, a part of a ring), whom it can hit, and whose it is.
//
//   Shots are easy: where they will be in the next moment follows from the last two frames.  A blow shows
//     up in the list too late.  So the robot learns: for each enemy's animation, how long after its start
//       the blow comes, how long it lasts and how far it reaches.  It keeps what it learns
//         (logs\far_robot_blows.tsv).
//
//   With an attack on its way, it tries out where to go: sixteen directions, or to stay, and it takes the one
//     that nothing reaches for the longest.  With no time left it dodges (RT).
//
//   Each hit it takes is written down in logs\far_robot_hits.tsv: what hit it, and what it did then.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"RobotDodge"
#endif

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
  constexpr ptrdiff_t obj_pos      = 0x50,
                      obj_state    = 0x670,
                      obj_hp       = 0x858,
                      player_parts = 0x10198;    // what of the player can be hit, and the hits of the last update

  struct vec_s
  {
    float x = 0.0f, y = 0.0f, z = 0.0f;

    vec_s operator+ (const vec_s& b) const { return { x + b.x, y + b.y, z + b.z }; }
    vec_s operator- (const vec_s& b) const { return { x - b.x, y - b.y, z - b.z }; }
    vec_s operator* (float s)        const { return { x * s,   y * s,   z * s   }; }

    float dot    (const vec_s& b) const { return x * b.x + y * b.y + z * b.z; }
    float length (void)           const { return std::sqrt (dot (*this)); }

    vec_s cross  (const vec_s& b) const { return { y * b.z - z * b.y, z * b.x - x * b.z, x * b.y - y * b.x }; }
  };

  // Turned about 'spin' (radians per second) for so many seconds
  vec_s
  Turned (const vec_s& v, const vec_s& spin, float t)
  {
    const float rate = spin.length ();

    if (rate < 1e-4f)
      return v;

    const vec_s k = spin * (1.0f / rate);
    const float c = std::cos (rate * t), s = std::sin (rate * t);

    return v * c + k.cross (v) * s + k * (k.dot (v) * (1.0f - c));
  }

  bool
  PeekBytes (uintptr_t src, void* dst, size_t len)
  {
    __try
    {
      memcpy (dst, reinterpret_cast <const void *> (src), len);
      return true;
    }

    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  template <typename T>
  bool
  Peek (uintptr_t src, T& out)
  {
    return src > 0x10000 && PeekBytes (src, &out, sizeof (T));
  }

  // The large balls the enemies shoot: bright red ones with blue lightning, which a blade or shots destroy,
  //   and dark ones, which nothing does.  The bullet's own object has what it stands: 20 for a bright one,
  //     750 for a dark one.  By pictures of both, with their objects, 2026-12-24
  constexpr uint32_t  bullet_id    = 0x40002;
  constexpr ptrdiff_t bullet_tough = 0xC98;

  // The walking excavator: 80 m high, its own place 70 m below the ground it is fought on
  constexpr uint32_t  engels_id    = 0x21100;

  struct area_s
  {
    uint32_t owner = 0, source = 0, type = 0, shape = 0;
    vec_s    a, b, va, vb;                    // its ends, and how fast they move
    vec_s    spin;                            // how fast it turns: a long arm's far end comes round
    vec_s    raw;                             // as measured from the frame before
    float    r = 0.0f;
    vec_s    turn [3];                        // a box: its axes ...
    vec_s    half;                            // ... and its size along them, from the middle
    bool     shot = false;
    bool     soft = false;                    // a shot that a blow or the guns destroy (see bullet_tough)
    double   born = 0.0, seen = 0.0;
    float    from = 0.0f, until = 1e9f;       // it hurts from then to then only, in seconds from now ...
    bool     beam = false;                    // ... the great laser (see Beams)
    float    nearest = 1e9f;                  // ... and how close the player was to it while it did
  };

  struct foe_s
  {
    uintptr_t   obj = 0;
    uint32_t    id  = 0;
    vec_s       pos, vel;
    std::string motion;
    double      since = 0.0, seen = 0.0;
  };

  struct blow_s
  {
    int   count = 0;
    float start = 1e9f, end = 0.0f, reach = 0.0f, high = 0.0f;

    // A giant's: the room its boxes took, from the giant's own place
    bool  boxed = false;
    vec_s lo { 1e9f, 1e9f, 1e9f }, hi { -1e9f, -1e9f, -1e9f };
  };

  struct
  {
    uintptr_t head  = 0;                      // the list's first and end
    bool      tried = false, loaded = false;

    float     body = 0.4f;                    // how large the player is, from its middle
    float     step = 0.0f;                    // since the frame before
    vec_s     dash_from;
    bool      dash_open = false;
    std::string dash_did;
    uint32_t  pad       = 0;
    std::pair <int, int> state [2];           // the player's, and the one before
    int       away      = 0;                  // dodges that moved the player over 2 m in 0.3 s

    std::unordered_map <uintptr_t, area_s>                  areas;
    std::unordered_map <uint32_t,  std::pair <double, vec_s>> blades;    // each enemy's own last blow: when, and where
    std::unordered_map <uint32_t,  foe_s>                   foes;
    std::unordered_map <uint32_t,  std::pair <uint32_t, vec_s>> others;   // everyone's class and place
    std::unordered_set <uint32_t>                 soft;           // the shots that can be destroyed
    std::vector <std::pair <uint32_t, uintptr_t>> struck;         // squadmates that the great laser is about to hit
    int32_t   beam_most = 0;                  // the most its countdown showed
    int       beams     = 0;                  // how many of them there were
    uintptr_t player    = 0;                  // the player in the frame before ...
    int       health    = 0;                  // ... its health then ...
    double    counted   = -10.0;              // ... and when the game last counted a hit
    std::map <std::pair <uint32_t, std::string>, blow_s>    blows;

    std::vector <area_s> parts;               // the player's, from where the player is
    uint32_t             kinds = 0;           // ... and their kinds, a bit each

    double    last   = 0.0, dashed = -10.0, turned = -10.0, saved = 0.0;
    double    warned = 0.0, calm = 0.0;       // since when it has seen the attack coming, and the last moment without one
    vec_s     pos, way, vel;                  // (vel: how the player really moves: a blow of its own takes it along)
    int       hits   = 0, damage = 0, dashes = 0;
    int       worst    = 0;       // the worst hit of late
    double    worst_at = -1e9;
    double                                        cut = 0.0;      // when it last struck at a shot ...
    int                                           cuts = 0;       // ... and how often
    std::map <std::string, int>                   shots;   // the kinds of shots it met, how often ...
    double                                        shoot = 0.0; // ... and when to take a picture of a new one
    std::vector <std::pair <double, std::string>> trace;   // what it saw and did in the last half second
    std::map <std::string, int> by;           // the hits by what did them
  } eye;

  std::filesystem::path
  Logs (const wchar_t* name)
  {
    return std::filesystem::path (SK_GetConfigPath ()) / L"logs" / name;
  }

  void
  LoadBlows (void)
  {
    if (std::exchange (eye.loaded, true))
      return;

    if (FILE* f = _wfopen (Logs (L"far_robot_blows.tsv").c_str (), L"r") ; f != nullptr)
    {
      char line [256] = { };

      while (fgets (line, sizeof (line), f) != nullptr)
      {
        unsigned int id = 0;
        char         motion [64] = { };
        blow_s       b;

        const int got = sscanf ( line, "%x\t%63[^\t]\t%d\t%f\t%f\t%f\t%f\t%f\t%f\t%f\t%f\t%f\t%f", &id, motion, &b.count, &b.start, &b.end, &b.reach, &b.high,
                                   &b.lo.x, &b.lo.y, &b.lo.z, &b.hi.x, &b.hi.y, &b.hi.z );

        b.boxed = got == 13;

        //   (Of Engels' none over 1.5 s: two beams in one)
        if (got >= 7 && b.end < (id == engels_id ? 20.0f : 6.0f) && (id != engels_id || b.end - b.start < 1.5f) && strcmp (motion, "0000") != 0)
          eye.blows [{ id, motion }] = b;
      }

      fclose (f);
    }
  }

  void
  SaveBlows (void)
  {
    if (eye.blows.empty ())
      return;

    if (FILE* f = _wfopen (Logs (L"far_robot_blows.tsv").c_str (), L"w") ; f != nullptr)
    {
      fputs ("enemy\tanimation\ttimes\tfrom\tto\treach\theight\ta giant's: from\t\t\tto\n", f);

      for ( const auto& [key, b] : eye.blows )
      {
        fprintf (f, "%05x\t%s\t%d\t%.3f\t%.3f\t%.2f\t%.2f", key.first, key.second.c_str (), b.count, b.start, b.end, b.reach, b.high);

        if (b.boxed)
          fprintf (f, "\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f\t%.1f", b.lo.x, b.lo.y, b.lo.z, b.hi.x, b.hi.y, b.hi.z);

        fputs ("\n", f);
      }

      fclose (f);
    }
  }

  // Engels strikes more than once in one animation, seconds apart: each half a second of it by itself
  //   ("1010+5" and "1010+14")
  std::pair <uint32_t, std::string>
  BlowKey (uint32_t id, const std::string& motion, float into)
  {
    return { id, id == engels_id ? std::format ("{}+{}", motion, static_cast <int> (into * 2.0f)) : motion };
  }

  bool
  FindList (void)
  {
    if (std::exchange (eye.tried, true))
      return eye.head != 0;

    const uint8_t* at = SK_FAR_Input_FindPattern ( "Attack list",
      "48 8B 1D ?? ?? ?? ?? 48 8B 3D ?? ?? ?? ?? 48 3B DF 0F 84 ?? ?? ?? ?? 0F 1F 84 00 00 00 00 00 4C 8B 33 41 39 86 44 02 00 00" );

    if (at != nullptr)
    {
      int32_t to = 0;
      memcpy (&to, at + 3, 4);
      eye.head = reinterpret_cast <uintptr_t> (at) + 7 + to;
    }

    SK_LOGi0 (L"The robot's eye for attacks: their list was%hs found", eye.head != 0 ? "" : " not");

    return eye.head != 0;
  }

  // The kinds of an attack (+34h) and those of a part of someone (+268h) that go together, as the game's
  //   own test has it (exe+7cdca0); 'spares': the attack's own flag at +D8h
  bool
  Hurts (int attack, int part, bool spares)
  {
    switch (attack)
    {
      case 0:  return part == 0 || part == 2 || ((part == 3 || part == 4) && ! spares);
      case 1:  return part >= 1 && part <= 4;
      case 2:  return part == 3;
      case 3:  return part == 3 || part == 4;
      case 4:  return (part >= 0 && part <= 2) || ((part == 3 || part == 4) && ! spares);
      case 5:  return part >= 1 && part <= 4 && part != 2;
      default: return false;
    }
  }

  // How far a line's nearest place is from another's
  float
  Between (const vec_s& p1, const vec_s& q1, const vec_s& p2, const vec_s& q2)
  {
    const vec_s d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
    const float a = d1.dot (d1), e = d2.dot (d2), f = d2.dot (r);

    float s = 0.0f, t = 0.0f;

    if (a > 1e-6f && e > 1e-6f)
    {
      const float b = d1.dot (d2), c = d1.dot (r), den = a * e - b * b;

      s = den > 1e-6f ? std::clamp ((b * f - c * e) / den, 0.0f, 1.0f) : 0.0f;
      t = (b * s + f) / e;

      if      (t < 0.0f) { t = 0.0f; s = std::clamp (-c / a,      0.0f, 1.0f); }
      else if (t > 1.0f) { t = 1.0f; s = std::clamp ((b - c) / a, 0.0f, 1.0f); }
    }

    else if (a > 1e-6f) s = std::clamp (-d1.dot (r) / a, 0.0f, 1.0f);
    else if (e > 1e-6f) t = std::clamp (f / e,           0.0f, 1.0f);

    return (p1 + d1 * s - p2 - d2 * t).length ();
  }

  // Where a point of an attack will be so many seconds from now: it moves and turns on as it did (about a
  //   point of its own, or a boss' arm of 20 m that sweeps round was taken for one that goes straight on)
  vec_s
  Later (const area_s& o, const vec_s& p, const vec_s& v, float t)
  {
    const float w2 = o.spin.dot (o.spin);

    if (w2 < 0.04f)
      return p + v * t;

    const vec_s about = o.a + o.spin.cross (o.va) * (1.0f / w2);

    return about + Turned (p - about, o.spin, t) + o.spin * (o.va.dot (o.spin) / w2 * t);
  }

  // How far an attack is from the player standing at 'pos', so many seconds from now
  float
  Gap (const area_s& o, const vec_s& pos, float t)
  {
    // (On foot 0.4 m, the flight unit 1.5 m)
    const float size = eye.body;

    const vec_s low = pos + vec_s { 0.0f, 0.4f, 0.0f }, high = pos + vec_s { 0.0f, 1.5f, 0.0f };

    if (o.shape == 3)
    {
      // (Seen from the box: turned back by what it will have turned)
      const vec_s d = Turned (pos + vec_s { 0.0f, 0.9f, 0.0f } - Later (o, o.a, o.va, t), o.spin, -t);
      const vec_s l { std::max (std::abs (d.dot (o.turn [0])) - o.half.x, 0.0f),
                      std::max (std::abs (d.dot (o.turn [1])) - o.half.y, 0.0f),
                      std::max (std::abs (d.dot (o.turn [2])) - o.half.z, 0.0f) };

      return l.length () - size - 0.3f;
    }

    // (A part of a ring, on the ground: as if it were the whole of it)
    if (o.shape >= 4)
    {
      const vec_s d = pos - (o.a + o.va * t);

      return std::max (std::hypot (d.x, d.z) - o.r, std::abs (d.y) - 2.5f) - size;
    }

    return Between (low, high, Later (o, o.a, o.va, t), Later (o, o.b, o.vb, t)) - o.r - size;
  }

  bool
  ReadArea (uintptr_t at, area_s& o)
  {
    alignas (16) uint8_t raw [0x260];

    if (! PeekBytes (at, raw, sizeof (raw)))
      return false;

    const auto u32 = [&](size_t i) { uint32_t v; memcpy (&v, raw + i, 4);  return v; };
    const auto f32 = [&](size_t i) { float    v; memcpy (&v, raw + i, 4);  return v; };
    const auto vec = [&](size_t i) { vec_s    v; memcpy (&v, raw + i, 12); return v; };

    if (u32 (0) == 0)
      return false;

    bool may = false;

    for ( int k = 0 ; k < 8 ; ++k )
      may |= ((eye.kinds >> k) & 1) != 0 && Hurts (static_cast <int> (u32 (0x34)), k, u32 (0xD8) != 0);

    if (! may)
      return false;

    o.shape  = u32 (0x38);
    o.type   = u32 (0x3C);
    o.source = u32 (0x230);
    o.owner  = u32 (0x240);
    o.a      = vec (0xF0);
    o.b      = o.shape == 1 || o.shape == 2 ? vec (0x100) : o.a;
    o.r      = o.shape == 0 || o.shape == 2 || o.shape >= 4 ? f32 (0x150) : 0.05f;

    if (o.shape >= 3)
      o.a = o.b = vec (0x140);

    if (o.shape == 3)
    {
      // Its size from its six sides, as the game's own test has them (+170h: a normal and a distance each,
      //   first the second axis' two, then the third's, then the first's)
      o.half = { (f32 (0x200) + f32 (0x220)) * 0.5f, (f32 (0x180) + f32 (0x1A0)) * 0.5f, (f32 (0x1C0) + f32 (0x1E0)) * 0.5f };

      if (! (o.half.x > 0.0f && o.half.y > 0.0f && o.half.z > 0.0f && o.half.length () < 2000.0f))
        return false;

      for ( int i = 0 ; i < 3 ; ++i )
      {
        const vec_s row = vec (0x110 + i * 0x10);
        const float len = std::max (row.length (), 1e-4f);

        o.turn [i] = row * (1.0f / len);
      }
    }

    return std::isfinite (o.a.x + o.a.y + o.a.z + o.b.x + o.b.y + o.b.z + o.r) && o.r < 200.0f;
  }

  // The great laser that shoots a squadmate down, in the second flight stage: not in the game's list.  It is
  //   the squadmate's own state 98h (exe+4C4F60).  Step 1: 90 frames of warning.  Step 3: 120 frames of a beam
  //     along z through its flight unit, from 100 m behind, 10 m longer every frame.  Once it is 100 m long, it
  //       takes 40 % of the player's health within 3 m, however high the player is
  void
  Beams (double now)
  {
    constexpr uint32_t  steps    = 0x674;
    constexpr ptrdiff_t length   = 0x1A74, countdown = 0x1A94, unit = 0x15B64;
    constexpr float     frame    = 1.0f / 60.0f;

    for ( const auto& [handle, obj] : eye.struck )
    {
      int32_t  step = 0, left = 0;
      uint32_t flies = 0;
      float    len  = 0.0f;
      vec_s    at;

      if (! (Peek (obj + steps, step) && Peek (obj + countdown, left) && Peek (obj + length, len) && Peek (obj + obj_pos, at)) || step < 1 || step > 3)
        continue;

      if (Peek (obj + unit, flies))
        if (const auto u = eye.others.find (flies); u != eye.others.end ())
          at = u->second.second;

      // (FAR's own frame-rate fix counts it in 1/256 frames)
      eye.beam_most = std::max (eye.beam_most, left);

      const float frames = static_cast <float> (left) / (eye.beam_most > 120 ? 256.0f : 1.0f);

      area_s o;

      o.owner = o.source = handle;
      o.shape = 2;
      o.beam  = true;
      o.r     = 3.6f - eye.body;                         // (Half a metre more than it takes)
      o.a     = { at.x, eye.pos.y + 0.9f, at.z + 100.0f };
      o.b     = { at.x, eye.pos.y + 0.9f, at.z - 1000.0f };
      o.born  = o.seen = now;
      o.from  = step == 3 ? std::max (0.0f, (100.0f - len) * 0.1f * frame) : (step == 1 ? frames + 11.0f : 11.0f) * frame;
      o.until = step == 3 ? frames * frame : o.from + 110.0f * frame;

      if (const auto old = eye.areas.find (obj); old != eye.areas.end () && old->second.beam && now - old->second.seen < 0.1)
      {
        o.born    = old->second.born;
        o.nearest = old->second.nearest;
      }

      else
        eye.beams++;

      if (o.from <= 0.0f)
        o.nearest = std::min (o.nearest, std::hypot (eye.pos.x - at.x, std::max (eye.pos.z - at.z - 100.0f, 0.0f)));

      eye.areas [obj] = o;
    }

    // One that is over: how close the player was
    std::erase_if (eye.areas, [&](const auto& a)
    {
      if (! a.second.beam || a.second.seen == now)
        return false;

      if (FILE* f = _wfsopen (Logs (L"far_robot_dodges.tsv").c_str (), L"a", _SH_DENYNO) ; f != nullptr)
      {
        fprintf (f, "%.2f\tthe great laser at x %.1f, %.2f s in all: the player was %.1f m off at the least\n", now, a.second.a.x, a.second.seen - a.second.born, a.second.nearest);
        fclose  (f);
      }

      return true;
    });
  }

  // The first three of each kind of shot into logs\\far_robot_shots.tsv: whose it is, its entry in the
  //   list and the shot itself, as they are in memory
  void
  NoteShot (double now, uintptr_t at, const area_s& o, uint32_t owner, uint32_t source)
  {
    struct find_s { uint32_t handle; uintptr_t obj; } find = { o.source, 0 };

    SK_FAR_SceneRunner_EachEntity ([](const SK_FAR_Entity& e, void* user)
    {
      if (auto* f = static_cast <find_s *> (user); e.handle == f->handle)
        f->obj = e.obj;
    }, &find);

    uint32_t kind = 0;
    Peek (find.obj + 0xC84, kind);

    const std::string name = std::format ("{:05x} {:05x} type {:x} kind {:x}", owner, source, o.type, kind);
    const int         n    = ++eye.shots [name];

    if (n > 3)
      return;

    if (n == 1 && eye.shoot == 0.0)
      eye.shoot = now + 0.25;

    if (FILE* f = _wfsopen (Logs (L"far_robot_shots.tsv").c_str (), L"a", _SH_DENYNO) ; f != nullptr)
    {
      fprintf (f, "%.2f\t%s\t%d\t(%.1f %.1f %.1f)\t(%.1f %.1f %.1f)\tr %.2f\n", now, name.c_str (), n, o.a.x, o.a.y, o.a.z, eye.pos.x, eye.pos.y, eye.pos.z, o.r);

      const auto dump = [&](const char* what, uintptr_t from, size_t size)
      {
        fprintf (f, "\t%s", what);

        for ( size_t i = 0 ; i < size ; i += 4 )
        {
          uint32_t v = 0;

          if (Peek (from + i, v) && v != 0)
            fprintf (f, " %zx:%x", i, v);
        }

        fprintf (f, "\n");
      };

      dump ("entry", at,       0x260);
      dump ("shot",  find.obj, find.obj != 0 ? 0x1700 : 0);
      fclose (f);
    }
  }

  // When the player is hit first, going that way at that speed: seconds from now, 1: not before.  'within': for
  //   how many of the 0.04 s steps up to then it is in one (right in the middle of a saw, every way is hit at
  //     once, and only some lead out of it)
  float
  Contact (double now, const std::vector <const area_s *>& near_by, vec_s pos, const vec_s& dir, float speed, float begin = 0.0f, int* within = nullptr)
  {
    constexpr float dt = 0.04f;

    float first = 1.0f;

    const auto touched = [&](float t) -> bool
    {
      for ( const auto* o : near_by )
        if (t > o->from - 0.05f && t < o->until + 0.05f && Gap (*o, pos, t) < (o->shot ? 0.25f : 0.1f))
          return true;

      for ( const auto& [handle, f] : eye.foes )
      {
        if (f.seen != eye.last)
          continue;

        for ( auto b = eye.blows.lower_bound ({ f.id, f.motion }) ; b != eye.blows.end () && b->first.first == f.id && b->first.second.starts_with (f.motion) ; ++b )
        {
          // (A boss' arm that reaches 60 m does not hit everything within 60 m: seen as it comes, or not at all)
          //   (Unless all of a giant comes down in a moment, with nothing to see before: Engels.  Then where
          //     it did the last time)
          const bool giant = b->second.boxed && b->second.end - b->second.start < 1.5f;

          if (f.motion.empty () || (b->second.reach > 15.0f && ! giant))
            continue;

          const float into = static_cast <float> (now - f.since) + t;

          if (into < b->second.start - 0.05f || into > b->second.end + 0.05f)
            continue;

          // (It comes along: a small machine that spins its arms runs after the player)
          const vec_s at = f.pos + f.vel * t;

          if (giant)
          {
            const vec_s d = pos - at;

            if (d.x > b->second.lo.x - 0.5f && d.x < b->second.hi.x + 0.5f && d.z > b->second.lo.z - 0.5f && d.z < b->second.hi.z + 0.5f && d.y > b->second.lo.y - 2.0f && d.y < b->second.hi.y + 0.5f)
              return true;

            continue;
          }

          if (std::hypot (pos.x - at.x, pos.z - at.z) < b->second.reach + 0.4f && std::abs (pos.y - at.y) < b->second.high + 2.0f)
            return true;
        }
      }

      return false;
    };

    for ( float t = begin + dt ; t < 1.0f ; t += dt )
    {
      // (It takes a moment to set off)
      if (t > 0.08f)
        pos = pos + dir * (speed * dt);

      if (! touched (t))
        continue;

      if (within == nullptr)
        return t;

      first = std::min (first, t);
      ++*within;
    }

    return first;
  }
}

// Once a frame: the attacks that are there, what the enemies do, and the hits taken
void
SK_FAR_RobotDodge_Frame (double now, const float pos [3], const char* doing)
{
  const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

  if (player == 0 || ! FindList ())
    return;

  LoadBlows ();

  const double before = std::exchange (eye.last, now);
  const float  dt     = static_cast <float> (now - before);

  eye.step = dt;

  const vec_s was = std::exchange (eye.pos, { pos [0], pos [1], pos [2] });

  if (dt > 0.001f && dt < 0.2f && (eye.pos - was).length () < 40.0f * dt)
    eye.vel = eye.vel * 0.5f + (eye.pos - was) * (0.5f / dt);
  else
    eye.vel = { };

  // What of the player can be hit
  uintptr_t parts = 0, count = 0;

  eye.kinds = 0;
  eye.body  = 0.4f;

  if (Peek (player + player_parts + 0x18, parts) && Peek (player + player_parts + 0x20, count))
  {
    for ( uintptr_t i = 0 ; i < std::min <uintptr_t> (count, 32) ; ++i )
    {
      int32_t kind = -1, on = 0;

      if (Peek (parts + i * 0x300 + 0x268, kind) && Peek (parts + i * 0x300 + 0x270, on) && kind >= 0 && kind < 8)
      {
        eye.kinds |= 1U << kind;

        if (float r = 0.0f ; Peek (parts + i * 0x300 + 0x140, r) && r > 0.1f && r < 5.0f)
          eye.body = std::max (eye.body, r);
      }
    }
  }

  // Everyone, and what the enemies do
  eye.others.clear ();
  eye.soft.clear ();
  eye.struck.clear ();

  SK_FAR_SceneRunner_EachEntity ([](const SK_FAR_Entity& e, void* user)
  {
    const double at = *static_cast <const double *> (user);
    vec_s        p;

    if (! Peek (e.obj + obj_pos, p))
      return;

    eye.others [e.handle] = { e.id, p };

    if (int tough = 0 ; e.id == bullet_id && Peek (e.obj + bullet_tough, tough) && tough > 0 && tough <= 100)
      eye.soft.insert (e.handle);

    if (int32_t state = 0 ; (e.id >> 16) == 1 && Peek (e.obj + obj_state, state) && state == 0x98)
      eye.struck.push_back ({ e.handle, e.obj });

    if (int hp = 0; (e.id >> 16) == 2 && (p - eye.pos).length () < (e.id == engels_id ? 300.0f : 80.0f) && Peek (e.obj + obj_hp, hp) && hp > 0)
    {
      auto&             f      = eye.foes [e.handle];
      const std::string motion = SK_FAR_FightLog_Motion (e.obj);

      if (f.obj != e.obj || f.motion != motion)
        f.since = at;

      if (f.obj == e.obj && eye.step > 0.001f && eye.step < 0.2f && (p - f.pos).length () < 30.0f * eye.step)
        f.vel = f.vel * 0.7f + (p - f.pos) * (0.3f / eye.step);
      else
        f.vel = { };

      f.obj    = e.obj;
      f.id     = e.id;
      f.pos    = p;
      f.motion = motion;
      f.seen   = at;
    }
  }, &now);

  std::erase_if (eye.foes, [&](const auto& f) { return now - f.second.seen > 1.0; });

  // What the player did in the last dodge, and the state it was in before a hit
  if (int32_t state = 0, part = 0 ; Peek (player + 0x670, state) && Peek (player + 0x674, part))
  {
    if (state != eye.state [0].first || part != eye.state [0].second)
    {
      eye.state [1] = eye.state [0];
      eye.state [0] = { state, part };

      if (eye.dash_open)
        eye.dash_did += std::format (" {:.2f}:{:x}/{}", now - eye.dashed, state, part);
    }
  }

  // Whether the last dodge got the player away
  if (eye.dash_open && now - eye.dashed > 0.3)
  {
    eye.dash_open = false;
    eye.away     += (eye.pos - eye.dash_from).length () > 2.0f ? 1 : 0;

    if (FILE* f = _wfsopen (Logs (L"far_robot_dodges.tsv").c_str (), L"a", _SH_DENYNO) ; f != nullptr)
    {
      fprintf (f, "%.2f\t%s\t%.1f m\t%s\n", now, doing, (eye.pos - eye.dash_from).length (), eye.dash_did.c_str ());
      fclose  (f);
    }
  }

  if (eye.shoot != 0.0 && now > eye.shoot)
  {
    eye.shoot = 0.0;
    SK_FAR_DebugTools_Screenshot ();
  }

  // The attacks
  uintptr_t node = 0, end = 0;

  Peek (eye.head,     node);
  Peek (eye.head + 8, end);

  for ( int n = 0 ; node != 0 && node != end && n < 2000 ; ++n )
  {
    uintptr_t at = 0;

    if (area_s o; Peek (node, at) && at != 0 && ReadArea (at, o))
    {
      const auto owner = eye.others.find (o.owner), source = eye.others.find (o.source);
      const auto shot  = [&](const auto& e) { return e != eye.others.end () && ((e->second.first >> 16) == 4 || (e->second.first >> 16) == 0x31); };
      const auto ours  = [&](const auto& e) { return e != eye.others.end () && ((e->second.first >> 16) == 1 || (e->second.first >> 16) == 3); };

      if (! ours (owner) && ! ours (source))
      {
        o.shot = shot (owner) || shot (source);
        o.soft = o.shot && eye.soft.contains (o.source);
        o.born = o.seen = now;

        const auto old = eye.areas.find (at);

        if (old != eye.areas.end () && now - old->second.seen < 0.1 && dt > 0.0f && old->second.source == o.source)
        {
          o.born = old->second.born;
          o.va   = (o.a - old->second.a) * (1.0f / dt);
          o.vb   = (o.b - old->second.b) * (1.0f / dt);

          o.raw  = o.va;

          // (Set anew somewhere else, unless it came as fast in the frame before: what the flight unit
          //   passes by comes at over 120 m/s)
          if ((o.va.length () > 120.0f || o.vb.length () > 120.0f) && (o.raw - old->second.raw).length () > o.raw.length () * 0.2f)
            o.va = o.vb = { };

          // (Small angles from a frame to the next)
          else if (o.shape == 3)
          {
            for ( int i = 0 ; i < 3 ; ++i )
              o.spin = o.spin + old->second.turn [i].cross (o.turn [i]) * (0.5f / dt);
          }

          else if (const vec_s d = o.b - o.a; ! o.shot && (o.shape == 1 || o.shape == 2) && d.length () > 0.5f)
            o.spin = d.cross (o.vb - o.va) * (1.0f / d.dot (d));

          if (o.spin.length () > 20.0f)
            o.spin = { };
        }

        // A blow: when in its animation, and how far.  Likewise a shot as it leaves the muzzle: right in front
        //   of it there is no time to see it come
        //   (Not as it stands or walks, animation 0000: that lasts for minutes, and everyone near was a blow)
        if (const auto f = eye.foes.find (eye.foes.contains (o.owner) ? o.owner : o.source); ! o.shot || (o.born == now && f != eye.foes.end () && (o.a - f->second.pos).length () < 4.0f))
        {
          if (f != eye.foes.end () && ! f->second.motion.empty () && f->second.motion != "0000" && now - f->second.since < (f->second.id == engels_id ? 20.0 : 6.0))
          {
            const float into = static_cast <float> (now - f->second.since);
            auto&       b    = eye.blows [BlowKey (f->second.id, f->second.motion, into)];
            const auto  away = [&](const vec_s& p) { return std::hypot (p.x - f->second.pos.x, p.z - f->second.pos.z); };
            const float size = o.shape == 3 ? o.half.length () * 0.7f : o.r;

            if (o.born == now)
              b.count++;

            b.start = std::min (b.start, into);
            b.end   = std::max (b.end,   into);
            b.reach = std::max (b.reach, std::max (away (o.a), away (o.b)) + size + (o.shot ? 1.0f : 0.0f));
            b.high  = std::max (b.high,  std::max (std::abs (o.a.y - f->second.pos.y), std::abs (o.b.y - f->second.pos.y)) + size);

            if (f->second.id == engels_id && o.shape == 3)
            {
              const vec_s mid = (o.a + o.b) * 0.5f - f->second.pos;
              const float h [3] = { o.half.x, o.half.y, o.half.z };
              vec_s       out;

              for ( int i = 0 ; i < 3 ; ++i )
              {
                out.x += std::abs (o.turn [i].x) * h [i];
                out.y += std::abs (o.turn [i].y) * h [i];
                out.z += std::abs (o.turn [i].z) * h [i];
              }

              b.lo    = { std::min (b.lo.x, mid.x - out.x), std::min (b.lo.y, mid.y - out.y), std::min (b.lo.z, mid.z - out.z) };
              b.hi    = { std::max (b.hi.x, mid.x + out.x), std::max (b.hi.y, mid.y + out.y), std::max (b.hi.z, mid.z + out.z) };
              b.boxed = true;
            }
          }
        }

        // Engels' great beam: a shot of its own that is there in one frame.  When in Engels' animation it
        //   came, and about where the player was
        if (o.shot && o.born == now && o.shape >= 4)
        {
          for ( const auto& [handle, e] : eye.foes )
          {
            if (e.id != engels_id || e.seen != now || e.motion.empty () || e.motion == "0000" || now - e.since > 20.0)
              continue;

            const float into = static_cast <float> (now - e.since);
            const vec_s d    = eye.pos - e.pos;
            auto&       b    = eye.blows [BlowKey (e.id, e.motion, into)];

            b.count++;
            b.start = std::min (b.start, into - 0.1f);
            b.end   = std::max (b.end,   into);
            b.reach = std::max (b.reach, o.r);
            b.high  = std::max (b.high,  std::abs (d.y));
            b.lo    = { std::min (b.lo.x, d.x - 30.0f), std::min (b.lo.y, d.y - 30.0f), std::min (b.lo.z, d.z - 30.0f) };
            b.hi    = { std::max (b.hi.x, d.x + 30.0f), std::max (b.hi.y, d.y + 30.0f), std::max (b.hi.z, d.z + 30.0f) };
            b.boxed = true;
          }
        }

        // The first few of each kind of shot, with all the game has about them, and a picture of the first
        if (o.shot && o.born == now)
          NoteShot (now, at, o, owner != eye.others.end () ? owner->second.first : 0, source != eye.others.end () ? source->second.first : 0);

        if (! o.shot)
          eye.blades [o.owner] = { now, (o.a + o.b) * 0.5f };

        eye.areas [at] = o;
      }
    }

    uintptr_t next = 0;

    if (! Peek (node + 0x10, next))
      break;

    node = next;
  }

  Beams (now);

  // The hits taken since the last frame
  int  hits   = 0, damage = 0, hp = 0;
  bool unseen = false;

  SK_FAR_FightLog_Damage (player, hits, damage);

  // (What it took while no robot looked, between two runs, is not this one's: 91 hits once)
  if (dt > 0.5f)
    hits = damage = 0;

  if (hits > 0)
    eye.counted = now;

  // (And what takes health without the game's code for hits: the great laser)
  if (Peek (player + obj_hp, hp))
  {
    if (hits == 0 && eye.player == player && hp < eye.health && dt < 0.2f && now - eye.counted > 0.3)
    {
      hits   = 1;
      damage = eye.health - hp;
      unseen = true;
    }

    eye.health = hp;
  }

  eye.player = player;

  if (hits > 0)
  {
    eye.hits   += hits;
    eye.damage += damage;

    // (One at a time, nearly always)
    if (const int each = damage / hits; each >= eye.worst || now - eye.worst_at > 90.0)
    {
      eye.worst    = each;
      eye.worst_at = now;
    }

    uintptr_t records = 0;
    uint32_t  many    = 0;

    Peek (player + player_parts + 0x48, records);
    Peek (player + player_parts + 0x70, many);

    std::string by = "?", more;

    if (unseen)
    {
      many = 0;
      by   = std::any_of (eye.areas.begin (), eye.areas.end (), [&](const auto& a) { return a.second.beam && a.second.nearest < 6.0f; }) ? "the great laser" : "no hit";
    }

    for ( uint32_t i = 0 ; i < std::min (many, 8U) ; ++i )
    {
      const uintptr_t r  = records + i * 0xC0;
      uint32_t        type = 0, owner = 0, source = 0;
      uintptr_t       at = 0;

      Peek (r + 0x04, type); Peek (r + 0x64, source); Peek (r + 0x68, owner); Peek (r + 0xB0, at);

      const auto a = eye.areas.find (at);
      const auto f = eye.foes.find (a != eye.areas.end () ? a->second.owner : owner);
      const auto o = eye.others.find (a != eye.areas.end () ? a->second.source : source);

      const uint32_t id = f != eye.foes.end () ? f->second.id : o != eye.others.end () ? o->second.first : 0;

      // (Engels' beam: never in the list.  When it came and where the player was then)
      if (a == eye.areas.end () && id == engels_id && ! f->second.motion.empty () && f->second.motion != "0000" && now - f->second.since < 20.0)
      {
        const float into = static_cast <float> (now - f->second.since);
        auto&       b    = eye.blows [BlowKey (id, f->second.motion, into)];
        const vec_s d    = eye.pos - f->second.pos;

        b.count++;
        b.start = std::min (b.start, into - 0.1f);
        b.end   = std::max (b.end,   into);
        b.reach = std::max (b.reach, std::hypot (d.x, d.z));
        b.high  = std::max (b.high,  std::abs (d.y));
        b.lo    = { std::min (b.lo.x, d.x - 8.0f), std::min (b.lo.y, d.y - 1.0f), std::min (b.lo.z, d.z - 8.0f) };
        b.hi    = { std::max (b.hi.x, d.x + 8.0f), std::max (b.hi.y, d.y + 2.0f), std::max (b.hi.z, d.z + 8.0f) };
        b.boxed = true;
      }

      by    = std::format ("{:05x} {}", id, a != eye.areas.end () && a->second.shot ? "shot" : f != eye.foes.end () ? f->second.motion : std::string ("?"));
      if (a != eye.areas.end () && a->second.shape == 3)
        more += std::format ("\tbox ({:.1f} {:.1f} {:.1f}), half {:.1f} {:.1f} {:.1f}, turns {:.1f} per s, {:.1f} m off", a->second.a.x, a->second.a.y, a->second.a.z,
                               a->second.half.x, a->second.half.y, a->second.half.z, a->second.spin.length (), Gap (a->second, eye.pos, 0.0f));

      more += std::format ("\t{} type {:x} {:.2f} s in, {:.1f} m off; area {}, known {:.3f} s, {:.1f} m/s, r {:.2f}", by, type,
                             f != eye.foes.end () ? now - f->second.since : -1.0, f != eye.foes.end () ? (f->second.pos - eye.pos).length () : -1.0f,
                               a != eye.areas.end () ? static_cast <int> (a->second.shape) : -1, a != eye.areas.end () ? now - a->second.born : -1.0,
                                 a != eye.areas.end () ? a->second.va.length () : 0.0f, a != eye.areas.end () ? a->second.r : 0.0f);
    }

    eye.by [by] += hits;

    if (FILE* f = _wfsopen (Logs (L"far_robot_hits.tsv").c_str (), L"a", _SH_DENYNO) ; f != nullptr)
    {
      int32_t state = 0, part = 0;

      Peek (player + 0x670, state);
      Peek (player + 0x674, part);

      more += "\t";

      for ( const auto& [when, what] : eye.trace )
        more += std::format (" [-{:.2f}: {}]", now - when, what);

      fprintf (f, "%.2f\t%d hits\t%d\t%s\tstate %x/%d after %x/%d, seen coming for %.2f s, dodged %.2f s ago\t(%.1f %.1f %.1f) %.1f m/s%s\n", now, hits, damage, doing, state, part, eye.state [state == eye.state [0].first ? 1 : 0].first, eye.state [state == eye.state [0].first ? 1 : 0].second,
                 eye.warned != 0.0 ? now - eye.warned : 0.0, now - eye.dashed, pos [0], pos [1], pos [2], eye.vel.length (), more.c_str ());
      fclose  (f);
    }
  }

  if (now - eye.saved > 20.0)
  {
    eye.saved = now;
    SaveBlows ();

    std::erase_if (eye.areas, [&](const auto& a) { return now - a.second.seen > 5.0; });
  }
}

// Where the last blow of an enemy went, and how many seconds ago (-1: none seen).  A boss' arm stuck in the
//   floor is there
double
SK_FAR_RobotDodge_Blade (uint32_t owner, float pos [3])
{
  const auto b = eye.blades.find (owner);

  if (b == eye.blades.end ())
    return -1.0;

  memcpy (pos, &b->second.second, sizeof (float) * 3);

  return eye.last - b->second.first;
}

// What the gamepad did in this frame, for the notes about a dodge
void
SK_FAR_RobotDodge_Pad (uint32_t buttons, float x, float y)
{
  if (eye.dash_open && buttons != eye.pad)
    eye.dash_did += std::format (" {:.3f}:[{:x} {:.1f} {:.1f}]", eye.last - eye.dashed, buttons, x, y);

  eye.pad = buttons;
}

// Where to go now, if an attack comes: 'plan' is the way the robot would go (its length: how fast, 0-1),
//   as the stick has it: to the 'right' and 'up', two directions in the world
//   'open': whether the ground goes on so far that way.  False: nothing comes, as planned
bool
SK_FAR_RobotDodge_Way (double now, const float right [3], const float up [3], const float plan [2], float speed, bool may_dash, bool (*open) (float dx, float dz, float far_), float way [2], bool& dash, bool& cut)
{
  dash = cut = false;

  if (now != eye.last)
    return false;

  const vec_s r { right [0], right [1], right [2] }, u { up [0], up [1], up [2] };
  const bool  ground = std::abs (r.y) + std::abs (u.y) < 0.01f;

  // (A dodge that has begun, and a turn: seen through)
  if (now - eye.dashed < 0.18 || now - eye.turned < 0.06)
  {
    way [0] = eye.way.dot (r);
    way [1] = eye.way.dot (u);
    dash    = now - eye.dashed < 0.08;

    return true;
  }

  static std::vector <const area_s *> near_by;
  near_by.clear ();

  for ( const auto& [at, o] : eye.areas )
  {
    if (o.seen == eye.last && Gap (o, eye.pos, 0.0f) < std::max (o.va.length (), o.vb.length ()) + (o.shape == 3 ? o.spin.length () * o.half.length () : 0.0f) + speed + 1.0f)
      near_by.push_back (&o);
  }

  const float planned = std::hypot (plan [0], plan [1]);
  const vec_s goes    = planned > 0.1f ? (r * plan [0] + u * plan [1]) * (1.0f / planned) : vec_s { };
  const vec_s moves   { eye.vel.x, ground ? 0.0f : eye.vel.y, eye.vel.z };
  const float real    = moves.length ();
  const vec_s drifts  = real > 1.0f ? moves * (1.0f / real) : vec_s { };

  std::erase_if (eye.trace, [&](const auto& t) { return now - t.first > 0.5; });

  // As planned, and as the player really moves
  float       first   = Contact (now, near_by, eye.pos, goes, speed * std::min (planned, 1.0f));

  if (const float carried = Contact (now, near_by, eye.pos, drifts, real); carried < 0.4f)
    first = std::min (first, carried);

  if (first < 1.0f)
    eye.trace.push_back ({ now, std::format ("in {:.2f}", first) });

  if (first > 0.65f)
  {
    eye.calm = now;

    if (now - eye.warned > 1.0)
      eye.warned = 0.0;

    return false;
  }

  if (eye.warned == 0.0 || eye.calm > eye.warned)
    eye.warned = now;

  if (float nearest = 1e9f ; ! near_by.empty ())
  {
    for ( const auto* o : near_by )
      nearest = std::min (nearest, Gap (*o, eye.pos, 0.0f));

    eye.trace.back ().second += std::format (" {:.1f} m", nearest);
  }

  // Only shots that can be cut down: a blow at the nearest, once it is close, instead of a dodge.  (Not in a
  //   dodge, state 12h: the game does not take the press then, and it ran into the shot it meant to cut)
  if (ground && may_dash && first > 0.1f && now - eye.cut > 0.3 && eye.state [0].first != 0x12)
  {
    static std::vector <const area_s *> hard;
    hard.clear ();

    const area_s* ball = nullptr;

    for ( const auto* o : near_by )
    {
      if (! o->soft)
        hard.push_back (o);

      else if (ball == nullptr || Gap (*o, eye.pos, 0.0f) < Gap (*ball, eye.pos, 0.0f))
        ball = o;
    }

    if ( ball != nullptr && Contact (now, hard, eye.pos, goes,   speed * std::min (planned, 1.0f)) > 0.65f &&
                            Contact (now, hard, eye.pos, drifts, real)                             > 0.65f )
    {
      // (Its blow gets some 3 m far, in a sixth of a second)
      const vec_s to  { ball->a.x - eye.pos.x, 0.0f, ball->a.z - eye.pos.z };
      const float off = std::max (to.length (), 0.01f);

      if (Gap (*ball, eye.pos + moves * 0.17f, 0.17f) < 2.8f && std::abs (ball->a.y - eye.pos.y) < 3.0f)
      {
        eye.trace.back ().second += " cuts";

        eye.cut = now;
        eye.cuts++;
        eye.way = to * (1.0f / off);
      }

      // (Not there yet: on as planned)
      else
        return false;
    }
  }

  // (Towards it only until the blow has begun, state 10h; and out of its way when it does not)
  if (const bool swings = eye.state [0].first == 0x10 ; now - eye.cut < (swings ? 0.2 : 0.12))
  {
    const float push = swings || now - eye.cut < 0.05 ? 1.0f : 0.0f;

    way [0] = eye.way.dot (r) * push;
    way [1] = eye.way.dot (u) * push;
    cut     = now - eye.cut < 0.08;

    return true;
  }

  // On foot or by a dodge: where nothing gets to for the longest
  const bool leaps = may_dash && first < 0.3f && now - eye.dashed > (first < 0.1f ? 0.36 : 0.45);

  // (Not back the way it came from the slow shots of a machine: they fly 5 m a second, the player runs 10,
  //   and on a narrow walkway it ran from them for good.  On, and through them with a dodge)
  const bool shots = std::all_of (near_by.begin (), near_by.end (), [](const area_s* o) { return o->shot; });

  struct pick_s { vec_s dir; float cost; };
  pick_s picks [17];

  for ( int i = 0 ; i < 17 ; ++i )
  {
    const float angle = static_cast <float> (i) * 0.3926991f;
    const vec_s dir   = i == 16 ? vec_s { } : r * std::cos (angle) + u * std::sin (angle);
    int         in    = 0;
    const float when  = leaps ? Contact (now, near_by, eye.pos + dir * (i == 16 ? 0.0f : 5.0f), { }, 0.0f, 0.3f, &in)
                              : Contact (now, near_by, eye.pos, dir, speed, 0.0f, &in);

    picks [i] = { dir, (1.0f - when) * 100.0f + static_cast <float> (in) * 6.0f + (1.0f - (planned > 0.1f ? dir.dot (goes) : 0.0f)) * (planned > 0.1f ? 3.0f : 0.0f) +
                         (leaps && i == 16 ? 50.0f : 0.0f) + (leaps && ground && shots && planned > 0.1f && dir.dot (goes) < -0.2f ? 40.0f : 0.0f) };
  }

  std::sort (std::begin (picks), std::end (picks), [](const pick_s& a, const pick_s& b) { return a.cost < b.cost; });

  for ( const auto& p : picks )
  {
    const bool stays = p.dir.length () < 0.1f;

    if (! stays && ! open (p.dir.x, p.dir.z, leaps ? 5.0f : 1.5f))
      continue;

    if (! leaps && ground && shots && ! near_by.empty () && first > 0.2f && planned > 0.1f && p.dir.dot (goes) < 0.3f)
      return false;

    eye.way = p.dir;

    eye.trace.back ().second += stays ? " stays" : leaps ? " dodges" : " goes";

    if (leaps)
    {
      eye.dashed    = now;
      eye.dash_from = eye.pos;
      eye.dash_open = true;
      eye.dash_did  = std::format ("{:x}/{}", eye.state [0].first, eye.state [0].second);
      eye.dashes++;
      dash       = true;
    }

    else
      eye.turned = now;

    break;
  }

  way [0] = eye.way.dot (r);
  way [1] = eye.way.dot (u);

  return true;
}

// The shots within reach that can be destroyed: whether one of them is where the caller aims
bool
SK_FAR_RobotDodge_Soft (float reach, bool (*aims) (const float at [3], void* user), void* user)
{
  for ( const auto& [at, o] : eye.areas )
  {
    if (o.soft && o.seen == eye.last && (o.a - eye.pos).length () < reach && aims (&o.a.x, user))
      return true;
  }

  return false;
}

// The first of the shots on their way to the player that can be destroyed: where it is, and in how many
//   seconds it gets here
bool
SK_FAR_RobotDodge_Ball (float reach, float at [3], float& in)
{
  in = 1e9f;

  for ( const auto& [obj, o] : eye.areas )
  {
    if (! o.soft || o.seen != eye.last)
      continue;

    const vec_s d     = eye.pos - o.a;
    const float off   = std::max (d.length (), 0.1f), speed = std::max (o.va.length (), 0.1f), closing = o.va.dot (d) / off;

    // (Not one that flies past, by more than 3 m)
    if (off > reach || (off > 4.0f && (closing < 1.0f || off * std::sqrt (std::max (0.0f, 1.0f - closing * closing / (speed * speed))) > 3.0f)))
      continue;

    if (const float when = off / std::max (closing, 1.0f); when < in)
    {
      in     = when;
      at [0] = o.a.x;
      at [1] = o.a.y;
      at [2] = o.a.z;
    }
  }

  return in < 1e9f;
}

// The most that a single hit took in the last minute and a half
int
SK_FAR_RobotDodge_Worst (void)
{
  return eye.last - eye.worst_at < 90.0 ? eye.worst : 0;
}

// The hits since the last question, and what did them
std::string
SK_FAR_RobotDodge_Report (bool anew)
{
  std::string out = std::format ("{} hits, {} damage, {} dodges ({} got away), {} blows at shots, {} great lasers", eye.hits, eye.damage, eye.dashes, eye.away, eye.cuts, eye.beams);

  std::vector <std::pair <int, std::string>> list;

  for ( const auto& [what, n] : eye.by )
    list.push_back ({ n, what });

  std::sort (list.rbegin (), list.rend ());

  for ( size_t i = 0 ; i < std::min <size_t> (list.size (), 6) ; ++i )
    out += std::format ("{}{} by {}", i == 0 ? ": " : ", ", list [i].first, list [i].second);

  if (anew)
  {
    SaveBlows ();

    eye.hits = eye.damage = eye.dashes = eye.away = eye.cuts = eye.beams = 0;
    eye.by.clear ();
  }

  return out;
}

// What is in the list now, for a look
std::string
SK_FAR_RobotDodge_List (void)
{
  std::string out = std::format ("{} attacks near, the player's parts of kinds {:x}, {} known blows; {}\n", eye.areas.size (), eye.kinds, eye.blows.size (), SK_FAR_RobotDodge_Report (false));

  for ( const auto& [at, o] : eye.areas )
  {
    if (eye.last - o.seen > 0.1)
      continue;

    const auto id = [&](uint32_t handle) { const auto e = eye.others.find (handle); return e == eye.others.end () ? 0U : e->second.first; };

    out += std::format ( "{:x}: shape {}, type {:x}, of {:05x} by {:05x}, ({:.1f} {:.1f} {:.1f}) - ({:.1f} {:.1f} {:.1f}), r {:.2f}, {:.1f} m/s, {:.1f} m off, {:.2f} s\n",
                           at, o.shape, o.type, id (o.source), id (o.owner), o.a.x, o.a.y, o.a.z, o.b.x, o.b.y, o.b.z, o.r, o.va.length (), Gap (o, eye.pos, 0.0f), eye.last - o.born );
  }

  return out;
}
