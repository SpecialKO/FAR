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
// NieR:Automata - the scene runner (part of the FAR plug-in)
//
//   A debugging aid for the soft-locks high frame rates cause.  FAR.Debug scenes run <scenes> starts
//     each story scene (the numbers FAR.Debug phase list gives) twice at 60 FPS and once at 120, plays
//       it with a simple robot on the virtual gamepad, records it with the event timeline and compares
//         the runs: a scene the robot gets through at 60 FPS but not at 120 has likely met a soft-lock.
//           What it can not get through at 60 FPS either has not been checked.  The two runs at 60 show
//             what does not depend on the robot: what came equally fast after something else in both,
//               but late or never at 120, points at the fault.
//
//   The robot needs no route: it does what the game's own data says the scene waits for.
//     - The active objective marker: a level script action HapGoalLocationAction with the state below,
//         its place at +70h.  (Level scripts: a list of items, their actions at +30h, the ID of each
//           action at +18h, its state, a name's hash, at +20h.)
//     - At the marker, without one, or with something in the way to it: the zones scripts wait for the
//         player in (HIT: an action with shapes at +90h, a shape's centre at +40h), and the people they
//           wait to be talked to (ON_TALK: a character has the hash of its script name at +66Ch).
//     - It finds its way with the game's own collision rays (exe+7c2b90: the result, start, end, what
//         counts), over the ground a metre at a time, so it gets into the zones on the way as a player
//           does.  Only if nothing opens a way, FAR puts the player a few metres before the marker.
//     - It fights machines that are in battle already (the alert level at +5F40h), never peaceful ones
//         or those that only idle: some scenes go elsewhere if one is hit.
//   The player takes no damage meanwhile, and the partner offers no orders (the same button).
//
//   watch:em0010 records where each enemy of a class is in every frame and compares the runs, for what
//     a script does not notice: the Prologue's big machine that jumps out of the wall.  watch:em0010:12
//       leaves it alone for 12 seconds, watch:em0010:hit goes for it at once.  uneven:<ms> and
//         hitch:<s>:<ms> make frames longer while it is there, fields:5f40,5ec4 writes down what it
//           has at these offsets.
//
//   boss (or boss:em3000, or boss:em3000:120) is for fights: the robot stays near the boss without a blow
//     (without a class, the toughest enemy the game counts as a boss, as Far Enemy Updates does: the
//       machines of a wave are fought as without boss) until it has seen its attacks a few times (90 seconds at most, or as many as it says), takes a
//       quarter of its health, watches again and so on, so each phase is seen.  If nothing hurts the boss,
//         the robot goes for its helpers (the opera boss hides in its dress until they are gone).  It plays
//           the hacking games in between.  The player can be hit, but loses no health.  fight_log.cpp
//             writes down what the enemies do, and compares it.  cut:20 takes nearly all the rest of a
//               quarter itself after 20 seconds of blows, for bosses the robot hardly hits (Eve); a blow
//                 takes the last bit, since a boss whose health is only written to 0 is not beaten.
//                   nohit never hurts it and keeps its health, to see whether a part ends in time;
//                     quarters:1 stops after one quarter of its health and keeps the rest.
//
//   A scene is over once the story goes on and the player can walk again: two steps in different
//     directions, as the game moves the player as well.  Then the runs are compared by
//     - what followed something else equally fast in both runs at 60 FPS, but late or never at 120 (the
//         factory's lift: the zone noticed the priest seconds late)
//     - the game's flags while the same cutscene played, and after it all (the Flooded City's gun: the
//         cutscene's flags went off early, so its black bars never went away).
//
//   Each run begins with a jump to another part of the story, so that the scene's level is loaded anew.
//     There the world's memory (opened doors, finished scripts, flags, quests) is filled again from the
//       newest save, as loading it would do: otherwise the second run finds what the first one changed.
//         Before the first scene the save folder is copied to <profile>\FAR Tests\, at the end FAR puts
//           the files back that the game has written meanwhile.  The report goes to
//             logs\far_scene_runner.txt, each run's events to logs\far_scene_<scene>_<time>_<run>_<rate>.tsv.
//
//   The fixes for two known soft-locks can be turned off for a run (off:routeends, off:sceneends), to
//     see if the runner finds them, and all frame-rate fixes with off:all.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"SceneRun"
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <queue>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// (__target_fps: Special K's frame rate limit, through the plug-in API)

namespace
{
  constexpr uint32_t
  Crc (const char* s)
  {
    uint32_t c = 0xFFFFFFFF;

    for ( ; *s != '\0' ; ++s )
    {
      c ^= static_cast <uint8_t> (*s);

      for ( int i = 0 ; i < 8 ; ++i )
        c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }

    return ~c;
  }

  constexpr uint32_t state_goal   = 0xBBE63B84,  // An objective marker that is shown
                     state_wait   = Crc ("WAIT"),
                     event_hit    = Crc ("HIT"),
                     event_inside = Crc ("INSIDE"),
                     event_talk   = Crc ("ON_TALK");

  constexpr ptrdiff_t obj_pos   = 0x50,
                      obj_id    = 0x5B8,
                      obj_level = 0x594,         // an enemy's level (the enemy sweep's)
                      obj_flags = 0x598,         // 80000h: a peaceful one
                      obj_name  = 0x66C,
                      obj_state = 0x670,         // ... and its step
                      obj_hp    = 0x858,
                      obj_alert = 0x5F40;

  // Where a run comes from: the park (phase 100h), or the factory's priests (200h) if it plays in 100h
  constexpr int       away_first = 48, away_second = 120;

  constexpr uint32_t  pad_a = 0x1000, pad_b = 0x2000, pad_x = 0x4000, pad_rb = 0x0200, pad_lt = 0x10000;
  constexpr uint32_t  pad_up = 0x0001, pad_down = 0x0002, pad_right = 0x0008;

  struct vec_s
  {
    float x = 0.0f, y = 0.0f, z = 0.0f;
  };

  float
  Flat (const vec_s& a, const vec_s& b)
  {
    return std::hypot (a.x - b.x, a.z - b.z);
  }

  std::string
  Text (const vec_s& v)
  {
    return std::format ("({:.1f} {:.1f} {:.1f})", v.x, v.y, v.z);
  }

  // A place to go to, and what to do there
  enum class aim_e { none, goal, person, zone, enemy };

  struct aim_s
  {
    aim_e     kind = aim_e::none;
    uint32_t  id   = 0;
    vec_s     pos;
    uintptr_t obj  = 0;
    int       hp   = 0;
    bool      big  = false;                    // its middle is out of reach (the factory's bucket wheel)
    uint32_t  type = 0;                        // an enemy's class ...
    int       most = 0;                        // ... and all its health
  };

  // An enemy from its first frame on: where it was, and what it did there
  struct watched_s
  {
    struct at_s { double at = 0.0; vec_s pos; int state = 0, step = 0, hp = 0; uint32_t fields [8] = { }; };

    uint32_t            handle = 0;
    double              born   = 0.0;          // seconds into the run
    std::vector <at_s>  path;                  // ... and since then
  };

  struct run_s
  {
    int         rate     = 60;
    bool        started  = false, finished = false;
    bool        walks    = false;             // the player could walk after it
    double      secs     = 0.0;
    double      begun    = 0.0;               // on the timeline's clock
    uint64_t    frames   = 0;
    std::string from, to, why, waits;
    vec_s       where;

    std::vector <SK_FAR_TimelineEvent> events;
    std::vector <std::string>          robot;
    std::vector <uint32_t>             goals;  // The objective markers in their order
    int                                puts = 0; // How often FAR put the player somewhere
    std::vector <watched_s>            watched;
  };

  struct scene_s
  {
    int                 index = 0;
    std::string         label;
    int                 level = 0, foes = 0;    // the player's level in its runs (0: the save's), the enemies' highest
    std::vector <run_s> runs;
  };

  enum class step_e { idle, away, start, load, settle, play, between };

  struct runner_s
  {
    std::mutex                lock;
    std::atomic <step_e>      step = step_e::idle;
    std::atomic <bool>        stop = false;

    std::vector <scene_s>     scenes;
    std::vector <int>         rates;
    std::vector <std::string> off;              // fixes turned off
    size_t                    scene = 0, run = 0;
    int                       parts = 1;        // story parts to get through
    double                    limit = 600.0, quiet = 90.0;
    uint32_t                  watch = 0;        // a kind of enemy to watch ...
    double                    leave = 0.0;      // ... and to leave alone for so long
    bool                      hunt  = false;    // ... or to attack before it is in battle
    int                       uneven = 0;       // while one is there, each frame takes up to this much longer (ms)
    std::vector <std::pair <double, int>> hitches; // ... or single ones do: when, how much (ms)
    std::vector <uint32_t>    fields;           // what else to write down of them, as offsets
    uint32_t                  dice  = 0;

    double                    since = 0.0;      // of the step
    double                    t0    = 0.0;      // the run's, on the timeline's clock
    uint64_t                  moves = 0;
    double                    moved = 0.0;
    std::string               place;
    int                       passed  = 0;
    double                    control = 0.0;    // since when the player has it
    double                    trying  = 0.0;    // since when the robot tries if they really do, from:
    vec_s                     tried_at;
    int                       tries   = 0;      // the steps it has tried
    std::vector <vec_s>       steps;            // ... those that led somewhere
    uint64_t                  ticks    = 0;     // the game's time steps ...
    double                    still_at = 0.0;   // ... since when there were no more
    bool                      window   = false; // a window the game waits for is open (a tutorial)
    int                       windows  = 0;     // ... how many the runs met
    uint32_t                  close    = 0;     // ... the button it is pressed with now: cancel, then confirm

    float                     saved_fps          = 0.0f;
    bool                      saved_invulnerable = false, saved_health = false;
    std::filesystem::path     saves, copy;
    std::wstring              stamp;            // the runs' time, in the recordings' names
    bool                      ending = false;   // the last run ended in a joke ending: the game saves a few seconds into it
    std::string               world, slot;      // as the newest save has it: every run starts with it
    std::string               image;            // ... the whole file: the player's level, chips and weapons
    bool                      is_away = false;  // in another part of the story, to come from there
    std::filesystem::path     report;
    std::string               last;             // the last scene's verdict
  } runner;

  // On foot, or the flight unit's form: its fighter (it fires ahead), or its mobile form (it turns
  //   to the right stick and fires that way)
  enum class form_e { foot, fighter, mobile };

  struct robot_s
  {
    double   scanned = 0.0, pressed = 0.0, near_since = 0.0, blind = 0.0;
    double   stuck_at = 0.0, side_until = 0.0, hold_until = 0.0, fight_at = 0.0;
    double   setup_at = 0.0;               // when the Bunker's settings with 9S began (see Robot)
    double   setup_tl = 0.0, setup_seen = 0.0; // the timeline's clock then, and when it last looked at the signals
    bool     setup_done = false;           // the script's SUICIDE_SETUP_DONE came: only B from then on
    float    stuck_dist = 0.0f;
    int      stuck = 0, fight_hp = 0;

    // An enemy behind a wall: the way around (the path search, as to a marker), not straight at it
    uintptr_t around    = 0;               // the enemy it walks around to
    double    sight_at  = 0.0;             // when it last looked whether a wall is between them
    uintptr_t bumped_by = 0;               // the enemy going straight at got stuck ...
    int       bumped    = 0;               // ... how often
    vec_s    pos, cam, look, hold;
    float    hold_yaw = 0.0f;
    aim_s    aim;
    uint64_t moves = 0;

    form_e   form       = form_e::foot;    // on foot, or the flight unit's form (see Form)
    float    mobile_yaw = 0.0f;            // the mobile form: the camera's turn the game reads both sticks against ...
    float    facing     = 0.0f;            // ... and where the unit faces (a turn as mobile_yaw's) ...
    uintptr_t shot      = 0;               // ... and the enemy it fires at
    int      foes       = 0;               // the highest level of the enemies in battle it saw
    int      raised     = 0;               // the level it had the player raised to
    double   lock_tap   = 0.0;             // when it last pressed LT for a lock-on

    // How well it aimed at the enemy it fights: into its log when it turns to another (see AimedSay)
    struct aimed_s
    {
      uintptr_t obj    = 0;
      vec_s     pos;
      int       frames = 0, on_it = 0, other = 0; // locked on it, on another one
      float     side   = 0.0f, up = 0.0f;  // the camera's angles off without a lock-on, summed up
      bool      unit   = false;            // ... or the flight unit's facing (its mobile form)
    } aimed;

    uint32_t goal    = 0;                  // the marker it was last after
    uint32_t blocked = 0;                  // a marker with something in the way: someone near may open it
    uint32_t put     = 0;                  // ... or nobody: FAR puts the player there

    // Put where there is no floor (the Bunker's marker far below its deck): the player falls into
    //   nothing, the game brings them back, and the robot put them there again and again
    std::pair <aim_e, uint32_t>           put_aim;          // what it was put to last, from where ...
    vec_s                                 put_from;
    double                                put_check = 0.0;  // ... until when a fall counts
    float                                 round     = 1.0f; // which way round a boss it backs off
    std::set <std::pair <aim_e, uint32_t>> fell;            // never put there again
    uint32_t asked   = 0;                  // the last one the robot pressed the button at
    int      bumps   = 0;                  // ran into something on its way
    bool     close   = false;              // as near as it gets
    bool     prompt  = false;              // the action button does something here
    bool     waits   = false;              // leaves the enemy that is watched alone

    std::vector <aim_s>                            goals, people, zones, enemies;
    std::map <std::pair <aim_e, uint32_t>, double> tried;  // led nowhere, until when
    std::map <std::pair <aim_e, uint32_t>, int>    failed; // ... since it did not get there, how many times
    double   talked  = 0.0;                // when it last pressed the button at someone

    uint32_t hacked    = 0;                // what it shoots at in a hacking game
    int      hack_left = 0;                // ... what is left of everything there
    double   hack_at   = 0.0;              // ... since when nothing got less

    struct walk_s { vec_s pos; double at = 0.0, since = 0.0; float along = 0.0f; };
    std::map <uint32_t, walk_s>                    walks;  // who is on their way somewhere
    std::map <uintptr_t, double>                   skip;  // enemies out of reach, until when
    std::map <uint32_t, double>                    used;  // things with a prompt, until when
  } robot;

  // A fight, in spells: watches the boss, then takes a quarter of its health
  struct boss_s
  {
    bool     on    = false;
    uint32_t type  = 0;                    // its class, 0: the boss with the most health (the game's bosses only)
    double   watch = 90.0;                 // a spell's longest
    double   cut   = 0.0;                  // seconds of blows, then FAR takes the rest of the quarter (0: never)
    bool     never = false;                // nohit: no blow at all, the health kept (does a part end in time?)
    int      quarters = 0;                 // quarters:<n>: no blow after this many quarters (0: no end)

    // The run's
    uint32_t id     = 0;                   // its class
    uint32_t handle = 0;
    bool     hurts  = false;               // the robot attacks
    double   spell  = 0.0, last = 0.0;     // the seconds of this spell, with control over the player
    int      target = 0;                   // the health to leave it
    int      hold   = 0;                   // ... and to keep it at meanwhile: the partner fights as well
    double   others = 0.0;                 // nothing hurts it: until when the robot goes for the others
    int      tries  = 0;                   // ... how many times in a row
    double   hurt_at = 0.0;                // when the blows began
    bool     cut_done = false;             // FAR took the rest of this quarter
    int      taken    = 0;                 // quarters taken in this run
  } boss;

  double
  Now (void)
  {
    static const double freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency (&f); return static_cast <double> (f.QuadPart); } ();

    LARGE_INTEGER t;
    QueryPerformanceCounter (&t);

    return static_cast <double> (t.QuadPart) / freq;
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

  // A value of an object that is there, at the end of a frame
  template <typename T>
  void
  Poke (uintptr_t at, const T& value)
  {
    __try   { if (T old; Peek (at, old) && old != value) *reinterpret_cast <volatile T *> (at) = value; }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
  }

  // The class's name from MSVC's RTTI, see event_timeline.cpp
  const std::string&
  ClassOf (uintptr_t obj)
  {
    static std::unordered_map <uintptr_t, std::string> names;
    static const std::string                           none;
    static const uintptr_t exe = reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr));

    uintptr_t vtable = 0, locator = 0;
    uint32_t  head [4] = { };

    if (! Peek (obj, vtable))
      return none;

    if (auto it = names.find (vtable); it != names.end ())
      return it->second;

    if (! (Peek (vtable - 8, locator) && Peek (locator, head) && head [0] == 1))
      return none;

    char raw [96] = { };

    PeekBytes (exe + head [3] + 0x10, raw, sizeof (raw) - 1);

    return names.emplace (vtable, raw).first->second;
  }

  // The level scripts' list: its items' pointers and, after it, their number
  uintptr_t
  LevelScripts (void)
  {
    static uint8_t* const site = SK_FAR_Input_FindPattern ( "Level script actions",
      "48 83 EC 28 48 8B 0D ?? ?? ?? ?? 4C 8B D2 48 8B 05 ?? ?? ?? ?? 4C 8D 0C C1" );

    if (site == nullptr)
      return 0;

    int32_t disp = 0;
    memcpy (&disp, site + 7, 4);

    return reinterpret_cast <uintptr_t> (site + 11 + disp);
  }

  std::vector <std::string>
  Split (const std::string& s, char at)
  {
    std::vector <std::string> out;

    for ( size_t i = 0 ; i <= s.size () ; )
    {
      const size_t e = std::min (s.find (at, i), s.size ());

      if (e > i)
        out.push_back (s.substr (i, e - i));

      i = e + 1;
    }

    return out;
  }

  // A line for the report, about the run that plays
  void
  Say (const std::string& line)
  {
    if (runner.scene >= runner.scenes.size () || runner.run >= runner.scenes [runner.scene].runs.size ())
      return;

    auto& log = runner.scenes [runner.scene].runs [runner.run].robot;

    if (log.size () < 250)
      log.push_back (std::format ("{:7.1f} s  {}", Now () - runner.since, line));
  }

  void
  Write (const std::string& text)
  {
    if (FILE* f = _wfsopen (runner.report.c_str (), L"ab", _SH_DENYWR); f != nullptr)
    {
      fwrite (text.data (), 1, text.size (), f);
      fclose (f);
    }
  }

  void
  LimitTo (float fps)
  {
    SK_GetCommandProcessor ()->ProcessCommandLine (std::format ("TargetFPS {}", fps).c_str ());
  }

  ////////////////////////////////////////////////////////////////////////////
  // The robot
  ////////////////////////////////////////////////////////////////////////////

  // The way to a place: A* over the ground, with the game's collision rays
  struct spot_s
  {
    vec_s pos;
    float cost = 0.0f;
    int   from = -1;
    bool  jump = false, closed = false;
  };

  struct way_s
  {
    enum state_e { none, looking, found } state = none;

    vec_s                                 to;
    bool                                  whole = false;  // all the way, else as near as it gets
    std::vector <spot_s>                  path;
    size_t                                at    = 0;

    std::vector <spot_s>                  spots;
    std::unordered_map <uint64_t, int>    cells;
    std::unordered_set <uint64_t>         bad;            // where the robot got stuck
    std::priority_queue <std::pair <float, int>, std::vector <std::pair <float, int>>, std::greater <>>
                                          open;
    int                                   nearest = 0;
    uint64_t                              rays    = 0;
    double                                secs    = 0.0;
    double                                begun   = 0.0;
    size_t                                most    = 40000; // places to look at
  } way;

  using ray_pfn = uint32_t (*)(float* out, const float* from, const float* to, const uint32_t* filter);

  uint32_t
  CastRay (ray_pfn ray, float* out, const float* from, const float* to, const uint32_t* filter)
  {
    __try                                { return ray (out, from, to, filter); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
  }

  ray_pfn
  RayFunction (void)
  {
    static uint8_t* const site = SK_FAR_Input_FindPattern ( "World ray",
      "48 83 EC 38 4C 89 4C 24 20 4D 8B C8 4C 8B C2 48 8B D1 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 83 C4 38 C3" );

    return reinterpret_cast <ray_pfn> (site);
  }

  // Whether something is between two places; where, and which way its surface looks
  bool
  Ray (const vec_s& a, const vec_s& b, vec_s* hit = nullptr, vec_s* normal = nullptr)
  {
    // (No one to leave out, all groups, the first three kinds, as the game's own helper for "everything")
    static constexpr uint32_t filter [4] = { 0, 0xF, 7, 0 };

    alignas (16) const float from [4] = { a.x, a.y, a.z, 1.0f }, to [4] = { b.x, b.y, b.z, 1.0f };
    alignas (16) float       out  [32] = { };

    way.rays++;

    if (CastRay (RayFunction (), out, from, to, filter) == 0)
      return false;

    if (hit    != nullptr) *hit    = { out [0], out [1], out [2] };
    if (normal != nullptr) *normal = { out [4], out [5], out [6] };

    return true;
  }

  uint64_t
  CellOf (const vec_s& p)
  {
    const auto part = [](float v) { return static_cast <uint64_t> (static_cast <int64_t> (std::floor (v)) + 0x80000) & 0xFFFFF; };

    return (part (p.x) << 40) | (part (p.z) << 20) | part (p.y / 1.5f);
  }

  // A step to a neighbouring place: on foot, down a drop, or up with a jump
  bool
  StepTo (const vec_s& a, float x, float z, spot_s& to)
  {
    const float dx = x - a.x, dz = z - a.z, len = std::hypot (dx, dz);
    const float sx = -dz / len * 0.35f, sz = dx / len * 0.35f;

    // As wide and as tall as the player
    const auto clear = [&](float ya, float yb)
    {
      for ( const float side : { -1.0f, 1.0f } )
        for ( const float up : { 0.55f, 1.4f } )
          if (Ray ({ a.x + sx * side, ya + up, a.z + sz * side }, { x + sx * side, yb + up, z + sz * side }))
            return false;

      return true;
    };

    vec_s hit, normal;

    if ( Ray ({ x, a.y + 1.1f, z }, { x, a.y - 8.0f, z }, &hit, &normal) && normal.y > 0.5f && hit.y - a.y < 0.9f &&
           clear (a.y, std::max (hit.y, a.y - 0.6f)) )
    {
      to.pos  = { x, hit.y, z };
      to.jump = false;
      to.cost = len + std::abs (hit.y - a.y) * 0.5f + (a.y - hit.y > 2.0f ? 6.0f : 0.0f);

      return true;
    }

    if ( Ray ({ x, a.y + 3.2f, z }, { x, a.y + 0.5f, z }, &hit, &normal) && normal.y > 0.7f && hit.y - a.y < 2.4f &&
           ! Ray ({ a.x, a.y + 1.0f, a.z }, { a.x, hit.y + 1.5f, a.z }) && clear (hit.y + 0.2f, hit.y + 0.2f) )
    {
      to.pos  = { x, hit.y, z };
      to.jump = true;
      to.cost = len + 8.0f;

      return true;
    }

    return false;
  }

  void
  StartWay (const vec_s& to)
  {
    auto bad = std::move (way.bad);

    // The last look gave up on the same way: a longer one (the nearest place it knew was a dead end)
    const bool   again = Flat (way.to, to) < 5.0f && way.state != way_s::looking && ! way.whole && way.spots.size () > way.most;
    const size_t most  = again ? std::min <size_t> (way.most * 3, 120000) : Flat (way.to, to) < 5.0f ? way.most : way_s { }.most;

    way       = { };
    way.bad   = std::move (bad);
    way.to    = to;
    way.most  = most;
    way.begun = Now ();

    if (RayFunction () == nullptr)
      return;

    spot_s first;
    first.pos = robot.pos;

    way.spots.push_back (first);
    way.cells.emplace   (CellOf (first.pos), 0);
    way.open.push       ({ Flat (first.pos, to), 0 });
    way.state = way_s::looking;
  }

  float
  Left (const vec_s& p)
  {
    return Flat (p, way.to) + std::max (0.0f, std::abs (p.y - way.to.y) - 2.0f);
  }

  // Goes on with the search for some milliseconds
  void
  LookForWay (double ms)
  {
    const double begin = Now ();
    int          last  = -1;

    for ( int n = 0 ; ; ++n )
    {
      if (n % 8 == 7 && Now () - begin > ms / 1000.0)
      {
        way.secs += Now () - begin;
        return;
      }

      if (way.open.empty () || way.spots.size () > way.most)
        break;

      const int i = way.open.top ().second;
      way.open.pop ();

      if (way.spots [i].closed)
        continue;

      way.spots [i].closed = true;

      const spot_s s = way.spots [i];

      if (Left (s.pos) < Left (way.spots [way.nearest].pos))
        way.nearest = i;

      if (Left (s.pos) < 1.0f)
      {
        last = i;
        break;
      }

      for ( int d = 0 ; d < 8 ; ++d )
      {
        static constexpr float step [8][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 } };

        spot_s to;

        if (! StepTo (s.pos, s.pos.x + step [d][0], s.pos.z + step [d][1], to))
          continue;

        const uint64_t cell = CellOf (to.pos);

        if (way.bad.contains (cell))
          to.cost += 25.0f;

        to.cost += s.cost;
        to.from  = i;

        const auto known = way.cells.find (cell);

        if (known != way.cells.end () && (way.spots [known->second].closed || way.spots [known->second].cost <= to.cost))
          continue;

        way.spots.push_back (to);

        const int k = static_cast <int> (way.spots.size ()) - 1;

        way.cells [cell] = k;
        way.open.push ({ to.cost + Left (to.pos) * 1.3f, k });
      }
    }

    way.secs += Now () - begin;
    way.whole = last >= 0;

    for ( int i = way.whole ? last : way.nearest ; i >= 0 ; i = way.spots [i].from )
      way.path.push_back (way.spots [i]);

    std::reverse (way.path.begin (), way.path.end ());

    way.at    = 0;
    way.state = way_s::found;

    way.cells.clear ();
    way.open = { };
  }

  // The objective markers, and the zones something waits for the player in
  void
  ScanLevelScripts (std::set <uint32_t>& hit)
  {
    struct zone_s  { uint32_t  id; vec_s pos;   };
    struct array_s { uintptr_t data, count;     };
    struct head_s  { uint32_t  id, flags, state; };

    static std::vector <zone_s>    zones;
    static std::vector <uintptr_t> items, acts;

    const uintptr_t list = LevelScripts ();
    array_s         all  = { };

    if (list == 0 || ! Peek (list, all) || all.count == 0)
      return;

    zones.clear  ();
    items.resize (std::min <size_t> (all.count, 4096));

    if (! PeekBytes (all.data, items.data (), items.size () * sizeof (uintptr_t)))
      return;

    for ( const uintptr_t item : items )
    {
      array_s a = { };

      if (! Peek (item + 0x30, a) || a.count == 0 || a.count > 4096)
        continue;

      acts.resize (a.count);

      if (! PeekBytes (a.data, acts.data (), acts.size () * sizeof (uintptr_t)))
        continue;

      for ( const uintptr_t act : acts )
      {
        const std::string& type = ClassOf (act);
        head_s             h    = { };

        if (type.empty () || ! Peek (act + 0x18, h) || h.state == 0)
          continue;

        if (type.starts_with (".?AVHapGoalLocationAction@"))
        {
          vec_s p;

          // (Near the middle of the world: the marker is on something, and this is how far from it)
          if (h.state == state_goal && Peek (act + 0x70, p) && std::isfinite (p.x + p.y + p.z) &&
                (std::abs (p.x) > 5.0f || std::abs (p.z) > 5.0f))
            robot.goals.push_back ({ aim_e::goal, h.id, p });
        }

        else if (type.starts_with (".?AVArea"))
        {
          array_s   shapes = { };
          uintptr_t shape  = 0;
          float     p [4]  = { };

          if (Peek (act + 0x90, shapes) && shapes.count > 0 && shapes.count < 64 && Peek (shapes.data, shape) &&
                Peek (shape + 0x40, p) && p [3] == 1.0f && std::isfinite (p [0] + p [1] + p [2]))
            zones.push_back ({ h.id, { p [0], p [1], p [2] } });
        }

        else if (type.starts_with (".?AVConditionBlock@") && h.state == state_wait)
        {
          struct { uint32_t target, pad, state; } want = { };

          if (Peek (act + 0x80, want) && (want.state == event_hit || want.state == event_inside))
            hit.insert (want.target);
        }
      }
    }

    for ( const auto& z : zones )
    {
      if (hit.contains (z.id))
        robot.zones.push_back ({ aim_e::zone, z.id, z.pos });
    }
  }

  // Someone on their way (those who have been walking for half a minute do nothing else)
  bool
  Walks (uint32_t name, const vec_s& p)
  {
    const double now = Now ();
    auto&        w   = robot.walks [name];

    const float step  = w.at != 0.0 && now - w.at < 1.0 ? Flat (p, w.pos) : 0.0f;
    const bool  walks = step > 0.4f * static_cast <float> (now - w.at);

    if (! walks)
      w.since = now;

    // Whoever comes along with the player is never asked: that ends what they are about to say.  (Pascal,
    //   in the factory's lift)
    if (step < 5.0f && Flat (p, robot.pos) < 10.0f)
      w.along += step;

    w.pos = p;
    w.at  = now;

    return w.along > 20.0f || (walks && now - w.since < 30.0);
  }

  // A hacking game runs (see input.cpp, the pause button's decision)
  bool
  Hacking (void)
  {
    static uint8_t* const site = SK_FAR_Input_FindPattern ("Hacking flag", "F7 05 ?? ?? ?? ?? 00 40 00 00 75 04 A8 02 74 07");

    int32_t  disp = 0;
    uint32_t word = 0;

    return site != nullptr && Peek (reinterpret_cast <uintptr_t> (site) + 2, disp) &&
           Peek (reinterpret_cast <uintptr_t> (site) + 10 + disp, word) && (word & 0x4000) != 0;
  }

  // Everyone who is there: their handle, object and class (Em0010: 20010h), and if asked their entry
  //   in the entity table
  template <typename F>
  void
  Characters (F&& each)
  {
    struct entry_s { uint32_t handle, pad; uintptr_t info; };
    static std::vector <entry_s> entries;

    uintptr_t table_at = 0, slots_at = 0, table = 0;
    uint32_t  slots    = 0;

    if (! (SK_FAR_DebugTools_EntityTable (table_at, slots_at) && Peek (table_at, table) && Peek (slots_at, slots)))
      return;

    entries.resize (std::min (slots, 0x10000u));

    if (entries.empty () || ! PeekBytes (table, entries.data (), entries.size () * sizeof (entry_s)))
      return;

    for ( const auto& e : entries )
    {
      uint8_t   state = 3;  // (Either of the low bits: it is going away)
      uintptr_t obj   = 0;

      if (e.handle == 0 || ! (Peek (e.info + 0x2C, state) && (state & 3) == 0))
        continue;

      if (! (Peek (e.info + 0x60, obj) && obj != 0) && ! (Peek (e.info + 0x48, obj) && obj != 0))
        continue;

      if (uint32_t id = 0; Peek (obj + obj_id, id))
      {
        if constexpr (std::is_invocable_v <F, uint32_t, uintptr_t, uint32_t, uintptr_t>)
          each (e.handle, obj, id, e.info);
        else
          each (e.handle, obj, id);
      }
    }
  }

  // Makes the frame longer (Special K skips most of a Sleep on the render thread)
  void
  Hold (int ms)
  {
    for ( const double until = Now () + ms / 1000.0 ; Now () < until ; )
      YieldProcessor ();
  }

  // The enemies to watch, each frame
  void
  Watch (double since)
  {
    auto& watched = runner.scenes [runner.scene].runs [runner.run].watched;

    robot.waits = false;

    if (runner.watch == 0)
      return;

    Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
    {
      if (id != runner.watch)
        return;

      auto w = std::find_if (watched.begin (), watched.end (), [&](const watched_s& it) { return it.handle == handle; });

      if (w == watched.end ())
        w = watched.insert (watched.end (), { handle, since });

      watched_s::at_s at;
      at.at = since - w->born;

      if (Peek (obj + obj_pos,   at.pos)   && Peek (obj + obj_hp,       at.hp) &&
          Peek (obj + obj_state, at.state) && Peek (obj + obj_state + 4, at.step) && w->path.size () < 100000)
      {
        for ( size_t i = 0 ; i < runner.fields.size () ; ++i )
          Peek (obj + runner.fields [i], at.fields [i]);

        w->path.push_back (at);
      }

      robot.waits |= at.at < runner.leave;
    });

    // An uneven frame rate, as it can be as a level loads
    if (watched.empty () || watched.back ().path.empty ())
      return;

    const double age  = since - watched.back ().born;
    const double last = watched.back ().path.back ().at;

    if (last < age - 1.0 || age > 15.0)
      return;

    if (runner.uneven > 0)
    {
      runner.dice = runner.dice * 1664525 + 1013904223;
      Hold ((runner.dice >> 16) % (runner.uneven + 1));
    }

    const auto& path   = watched.back ().path;
    const double before = path.size () > 1 ? path [path.size () - 2].at : 0.0;

    for ( const auto& [when, ms] : runner.hitches )
    {
      if (before < when && last >= when)
        Hold (ms);
    }
  }

  // The people to talk to, and the enemies in battle
  void
  ScanCharacters (const std::set <uint32_t>& talk)
  {
    Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
    {
      uint32_t name = 0, flags = 0;
      int      hp   = 0, alert = 0;
      vec_s    p;

      if (! (Peek (obj + obj_name, name) && Peek (obj + obj_pos, p)) || ! std::isfinite (p.x + p.y + p.z))
        return;

      // (Not while they walk: a script may wait for where they go, and a talk or a push on the way would
      //   change where they stop.  Those who always walk, after a while)
      if (talk.contains (name) && (p.x != 0.0f || p.z != 0.0f) && ! Walks (name, p))
        robot.people.push_back ({ aim_e::person, name, p, obj });

      if ((id >> 16) == 2 && Peek (obj + obj_flags, flags) && (flags & 0x80000) == 0 && Peek (obj + obj_hp, hp) && hp > 0 &&
            Peek (obj + obj_alert, alert) && (alert == 2 || (runner.hunt && id == runner.watch)))
      {
        int most = 0, level = 0;
        Peek (obj + obj_hp + 4, most);

        if (Peek (obj + obj_level, level) && level > robot.foes && level < 1000)
          robot.foes = level;

        robot.enemies.push_back ({ aim_e::enemy, handle, p, obj, hp, false, id, most });
      }
    });

    if (! (boss.on && boss.id == 0))
      return;

    // (Not the toughest of a wave's machines: watching one of them, the robot would never fight, and
    //   the next would be the boss anew.  Until a boss comes, the robot fights as without boss)
    const aim_s* best = nullptr;

    for ( const auto& e : robot.enemies )
    {
      if ((boss.type == 0 ? SK_FAR_EntityRate_IsBoss (e.type) : boss.type == e.type) && (best == nullptr || e.most > best->most))
        best = &e;
    }

    if (best != nullptr)
    {
      boss.id = best->type;
      Say (std::format ("the boss is em{:04x}, with {} of {} health", boss.id & 0xFFFF, best->hp, best->most));
    }
  }

  // What the scene waits for, from the game's data
  void
  Scan (void)
  {
    robot.goals.clear (); robot.people.clear (); robot.zones.clear (); robot.enemies.clear ();

    static SK_FAR_ScriptTrigger triggers [1024];
    const size_t                n = std::min (SK_FAR_FPSFixes_ScriptTriggers (triggers, std::size (triggers)), std::size (triggers));

    std::set <uint32_t> talk, hit;

    for ( size_t i = 0 ; i < n ; ++i )
    {
      const auto& t = triggers [i];

      if (t.done || t.busy)
        continue;

      if (t.event == event_talk) talk.insert (t.sender);
      if (t.event == event_hit)  hit .insert (t.sender);
    }

    ScanLevelScripts (hit);
    ScanCharacters   (talk);
  }

  // Puts the player somewhere and keeps them there for a moment: far away, the ground loads first
  void
  Put (const vec_s& to, const vec_s& facing, double secs)
  {
    robot.hold       = to;
    robot.hold_yaw   = std::atan2 (facing.x - to.x, facing.z - to.z);
    robot.hold_until = Now () + secs;
    robot.stuck_at   = 0.0;

    const float pos [3] = { to.x, to.y, to.z };
    SK_FAR_DebugTools_PutPlayer (pos, robot.hold_yaw);
  }

  // Fields of the player the robot reads, at the offsets the game's own code uses
  struct player_fields_s
  {
    ptrdiff_t lock    = 0;                 // the lock-on: not 0 while it holds (exe+51b1ea clears it) ...
    ptrdiff_t target  = 0;                 // ... and its enemy's handle
    ptrdiff_t yaw     = 0;                 // the camera's turn the sticks are read against (exe+52817d)
    ptrdiff_t fighter = 0;                 // the flight unit: 0 in its mobile form ... (exe+4f6a00)
    ptrdiff_t view    = 0;                 // ... and its view: 0 on foot; 1, 2 and 7 - 9 aim all around
    ptrdiff_t facing  = 0;                 // the mobile form's facing, a turn as yaw's (exe+52832a)
  };

  const player_fields_s&
  PlayerFields (void)
  {
    static const player_fields_s fields = []
    {
      player_fields_s f;
      int32_t         a = 0, b = 0;

      if (const uint8_t* s = SK_FAR_Input_FindPattern ( "Lock-on clear",
            "48 8D 8F ?? ?? ?? ?? 89 B7 ?? ?? ?? ?? E8 ?? ?? ?? ?? 89 B7 ?? ?? ?? ?? 48 81 C4 58 01 00 00" );
          s != nullptr && Peek (reinterpret_cast <uintptr_t> (s) + 20, a) && Peek (reinterpret_cast <uintptr_t> (s) + 3, b))
      {
        f.lock   = a;
        f.target = b;
      }

      if (const uint8_t* s = SK_FAR_Input_FindPattern ( "Flight unit camera turn",
            "83 BF ?? ?? ?? ?? 00 74 0B F3 44 0F 10 8F ?? ?? ?? ?? EB 04 45 0F 28 C8 48 8B CF E8" );
          s != nullptr && Peek (reinterpret_cast <uintptr_t> (s) + 14, a))
        f.yaw = a;

      if (const uint8_t* s = SK_FAR_Input_FindPattern ( "Flight unit all-round aim",
            "83 B9 ?? ?? ?? ?? 00 75 1D 8B 81 ?? ?? ?? ?? 85 C0 7E 13 83 F8 02 7E 08 83 C0 F9 83 F8 02 77 06 B8 01 00 00 00 C3" );
          s != nullptr && Peek (reinterpret_cast <uintptr_t> (s) + 2, a) && Peek (reinterpret_cast <uintptr_t> (s) + 11, b))
      {
        f.fighter = a;
        f.view    = b;
      }

      if (const uint8_t* s = SK_FAR_Input_FindPattern ( "Flight unit facing",
            "F3 41 0F 59 C5 41 0F 28 DF 0F 28 D0 0F 28 CE F3 0F 10 87 ?? ?? ?? ?? E8 ?? ?? ?? ?? F3 0F 11 87 ?? ?? ?? ?? EB 13" );
          s != nullptr && Peek (reinterpret_cast <uintptr_t> (s) + 19, a))
        f.facing = a;

      return f;
    } ();

    return fields;
  }

  // On foot (the flight unit's view 0), or the unit's form.  Its mobile form is the game's own test
  //   (exe+4f6a00): the right stick's angle, turned by the camera's ('yaw'), is where the unit faces and
  //     fires, as in a hacking game; 'facing' is where it faces now
  form_e
  Form (float& yaw, float& facing)
  {
    const auto& f       = PlayerFields ();
    const auto  player  = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
    int32_t     fighter = 1, view = 0;

    if (player == 0 || f.fighter == 0 || f.yaw == 0 || f.facing == 0 ||
        ! (Peek (player + f.fighter, fighter) && Peek (player + f.view, view)) || view == 0)
      return form_e::foot;

    if (fighter == 0 && (view == 1 || view == 2 || (view >= 7 && view <= 9)) &&
        Peek (player + f.yaw, yaw) && Peek (player + f.facing, facing))
      return form_e::mobile;

    return form_e::fighter;
  }

  // The enemy the player's lock-on holds (its handle), 0 without one
  uint32_t
  LockedOn (void)
  {
    const auto& f      = PlayerFields ();
    const auto  player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
    uint32_t    lock   = 0, target = 0;

    if (player == 0 || f.lock == 0 || ! (Peek (player + f.lock, lock) && Peek (player + f.target, target)) || lock == 0)
      return 0;

    return target;
  }

  // How far the camera looks past an enemy, in radians: sideways (as Steer's x: above 0, the enemy is
  //   to the right) and up or down (above 0: higher).  From the camera, at 0.8 m above the enemy's feet
  void
  AimError (const vec_s& at, float& side, float& up)
  {
    const float fx = robot.look.x - robot.cam.x, fz = robot.look.z - robot.cam.z;
    const float dx = at.x         - robot.cam.x, dz = at.z         - robot.cam.z;

    side = std::atan2 (dz * fx - dx * fz, dx * fx + dz * fz);
    up   = std::atan2 (at.y + 0.8f - robot.cam.y, std::hypot (dx, dz)) -
           std::atan2 (robot.look.y - robot.cam.y, std::hypot (fx, fz));
  }

  // The camera stick for an angle off: past the game's deadzone (200 of 1000) at once, then more the
  //   further off, nothing within a degree.  (Steer's x * 1.5 stayed in the deadzone within about 8
  //     degrees: the camera stopped short of the enemy)
  float
  CameraStick (float off)
  {
    if (std::abs (off) < 0.0175f)
      return 0.0f;

    return std::copysign (std::min (0.22f + 1.2f * std::abs (off), 0.9f), off);
  }

  // How well it aimed at the enemy it fought, into its log
  void
  AimedSay (void)
  {
    auto& a = robot.aimed;

    const int free = a.frames - a.on_it - a.other;

    if (a.frames >= 30 && a.unit)
      Say (std::format ( "fought the enemy at {} for {} frames: the flight unit faced {:.1f} deg off it on average",
                         Text (a.pos), a.frames, a.side / a.frames * 57.29578f ));

    else if (a.frames >= 30)
      Say (std::format ( "fought the enemy at {} for {} frames: locked on it {:.0f} %, on another {:.0f} %; the rest the camera {:.1f} deg off sideways and {:.1f} deg up or down on average",
                         Text (a.pos), a.frames, 100.0 * a.on_it / a.frames, 100.0 * a.other / a.frames,
                         free > 0 ? a.side / free * 57.29578f : 0.0f, free > 0 ? a.up / free * 57.29578f : 0.0f ));

    a = { };
  }

  // The stick for the way to a place, as the camera sees it, and the camera's own turn
  void
  Steer (const vec_s& to, float& x, float& y, float& turn)
  {
    float fx = robot.look.x - robot.cam.x, fz = robot.look.z - robot.cam.z;
    float dx = to.x - robot.pos.x,         dz = to.z - robot.pos.z;

    // (The flight unit's mobile form: the turn the game reads the sticks against; its camera looks down)
    if (robot.form == form_e::mobile)
    {
      fx = std::sin (robot.mobile_yaw);
      fz = std::cos (robot.mobile_yaw);
    }

    const float f = std::hypot (fx, fz), d = std::hypot (dx, dz);

    if (f < 1e-3f || d < 1e-3f)
      return;

    fx /= f; fz /= f; dx /= d; dz /= d;

    y    = dx * fx + dz * fz;
    x    = dz * fx - dx * fz;
    turn = y < 0.0f ? (x < 0.0f ? -0.8f : 0.8f) : std::clamp (x * 1.5f, -0.8f, 0.8f);
  }

  const char*
  KindName (aim_e kind)
  {
    switch (kind)
    {
      case aim_e::goal:   return "the objective marker";
      case aim_e::person: return "someone to talk to";
      case aim_e::zone:   return "a zone";
      case aim_e::enemy:  return "an enemy";
      default:            return "nothing";
    }
  }

  // What to do next
  aim_s
  Choose (double now)
  {
    const auto nearest = [&](const std::vector <aim_s>& list, float reach, auto&& fits) -> const aim_s*
    {
      const aim_s* best = nullptr;
      float        dist = reach;

      for ( const auto& a : list )
      {
        if (const float d = Flat (a.pos, robot.pos); d < dist && fits (a))
        {
          best = &a;
          dist = d;
        }
      }

      return best;
    };

    const auto there = [&](const aim_s& a)
    {
      const auto s = robot.skip.find (a.obj);
      return s == robot.skip.end () || s->second < now;
    };

    const auto fresh = [&](const aim_s& a)
    {
      const auto t = robot.tried.find ({ a.kind, a.id });
      return t == robot.tried.end () || t->second < now;
    };

    // (Not those on another floor.  In the flight unit: further, its guns reach them, but within 40 m
    //   of its height: it fires level, and those 240 m above it in the Flooded City can't be hit)
    const bool flying = robot.form != form_e::foot;

    const auto fights = [&](const aim_s& a)
    {
      const float up = a.pos.y - robot.pos.y;
      return there (a) && (flying ? std::abs (up) < 40.0f : (up > -8.0f && up < 20.0f));
    };

    // (Whoever else is there, and wherever it is)
    if (boss.on && boss.id != 0)
    {
      // Those on the same floor first, then one after the other wherever they sit
      if (now < boss.others)
      {
        const auto helper = [&](const aim_s& a) { return a.type != boss.id && there (a); };
        const auto level  = [&](const aim_s& a) { return helper (a) && std::abs (a.pos.y - robot.pos.y) < 3.0f; };

        const aim_s* h = nearest (robot.enemies, 80.0f, level);

        for ( const auto& a : robot.enemies )
        {
          if (a.id == robot.aim.id && (h == nullptr ? helper (a) : level (a)))
            return a;
        }

        if (h == nullptr)
          h = nearest (robot.enemies, 80.0f, helper);

        if (h != nullptr)
          return *h;
      }

      if (const aim_s* b = nearest (robot.enemies, 1e9f, [&](const aim_s& a) { return a.type == boss.id && there (a); }); b != nullptr)
        return *b;
    }

    // The one the lock-on holds; else the nearest, but the one it fights already while no other is 3 m
    //   nearer.  (The nearest of a few about as near changed every half second, and the camera with it)
    if (const uint32_t locked = LockedOn (); locked != 0)
    {
      for ( const auto& a : robot.enemies )
      {
        if (a.id == locked && fights (a) && Flat (a.pos, robot.pos) < 45.0f)
          return a;
      }
    }

    if (const aim_s* e = nearest (robot.enemies, flying ? 100.0f : 45.0f, fights); e != nullptr)
    {
      for ( const auto& a : robot.enemies )
      {
        if (robot.aim.kind == aim_e::enemy && a.id == robot.aim.id && fights (a) &&
            Flat (a.pos, robot.pos) < Flat (e->pos, robot.pos) + 3.0f)
          return a;
      }

      return *e;
    }

    const aim_s* goal    = nearest (robot.goals, 1e9f, fresh);
    const bool   blocked = goal != nullptr && goal->id == robot.blocked;

    // The marker is on an enemy whose own place is deep below the ground, or high up
    for ( const auto& e : robot.enemies )
    {
      if (goal != nullptr && there (e) && Flat (e.pos, goal->pos) < 15.0f)
      {
        aim_s big = e;
        big.pos.y = goal->pos.y;
        big.big   = true;
        return big;
      }
    }

    if (goal != nullptr && ! blocked)
      return *goal;

    // At the marker and nothing happens, or it can not get there: what else does the scene wait for
    //   around here?
    const float around = blocked ? 35.0f : 80.0f;

    // The one it is after already, wherever they walk
    if (robot.aim.kind == aim_e::person || robot.aim.kind == aim_e::zone)
    {
      const auto same = [&](const aim_s& a) { return a.id == robot.aim.id && fresh (a); };

      if (const aim_s* s = nearest (robot.aim.kind == aim_e::person ? robot.people : robot.zones, around, same); s != nullptr)
        return *s;
    }

    if (const aim_s* z = nearest (robot.zones, around, fresh); z != nullptr)
      return *z;

    if (const aim_s* p = nearest (robot.people, around, fresh); p != nullptr)
      return *p;

    if (! blocked)
      return { };

    // Someone it has not got to yet: they may have to be asked first
    for ( const auto& p : robot.people )
    {
      const auto f = robot.failed.find ({ p.kind, p.id });

      if (f != robot.failed.end () && f->second < 3 && Flat (p.pos, robot.pos) < around)
        return { };
    }

    robot.put     = goal->id;
    robot.blocked = 0;

    return *goal;
  }

  // Looks around, four times a second
  void
  Look (double now)
  {
    robot.scanned = now;

    Scan ();

    const aim_s next = Choose (now);

    if (next.kind != robot.aim.kind || next.id != robot.aim.id)
    {
      robot.stuck    = robot.bumps      = 0;
      robot.stuck_at = robot.near_since = 0.0;
      robot.fight_at = now;
      robot.fight_hp = next.hp;
      robot.close    = false;
      way.state      = way_s::none;

      if (next.kind != aim_e::none && ! (next.kind == aim_e::enemy && robot.aim.kind == aim_e::enemy))
        Say (std::format ( "goes for {} {:08x} at {}, {:.0f} m away", KindName (next.kind), next.id, Text (next.pos),
                             Flat (next.pos, robot.pos) ));

      if (next.kind == aim_e::goal)
      {
        auto& goals = runner.scenes [runner.scene].runs [runner.run].goals;

        if (std::find (goals.begin (), goals.end (), next.id) == goals.end ())
          goals.push_back (next.id);

        if (next.id != robot.goal)
        {
          robot.goal    = next.id;
          robot.blocked = robot.put = 0;
          robot.tried .clear ();
          robot.failed.clear ();
          way  .bad  .clear ();
        }
      }
    }

    // (Their talk has begun, so nothing waits for it now: not the same one again at once)
    if (robot.aim.kind == aim_e::person && next.id != robot.aim.id && robot.asked == robot.aim.id && now - robot.pressed < 4.0)
      robot.tried [{ robot.aim.kind, robot.aim.id }] = now + 60.0;

    robot.aim = next;
  }

  // There is no way on
  void
  Stuck (double now, float dist)
  {
    robot.stuck_at = 0.0;
    way.state      = way_s::none;
    robot.stuck++;

    // As near as it gets (a closed door): waiting there will do
    if (dist < 6.0f)
    {
      robot.close = true;
      return;
    }

    if (robot.aim.kind == aim_e::goal && robot.put != robot.aim.id)
    {
      Say (std::format ("is stuck {:.0f} m away at {}: looks for what opens the way", dist, Text (robot.pos)));

      robot.blocked = robot.aim.id;
      return;
    }

    // (Something else from the next look around on)
    if (robot.aim.kind != aim_e::goal)
    {
      const int failed = ++robot.failed [{ robot.aim.kind, robot.aim.id }];

      robot.tried [{ robot.aim.kind, robot.aim.id }] = now + (failed < 3 ? 10.0 : 60.0);
      robot.aim                                      = { };
      return;
    }

    // Where the first run got there on foot, the next has to as well: something did not open
    auto&        runs  = runner.scenes [runner.scene].runs;
    const run_s& first = runs.front ();

    if (runner.run > 0 && first.finished && runs [runner.run].puts >= first.puts)
    {
      Say (std::format ( "finds no way from {}, {:.0f} m away, where it got through at {} FPS: waits", Text (robot.pos), dist, first.rate ));

      robot.tried [{ robot.aim.kind, robot.aim.id }] = now + 10.0;
      robot.aim                                      = { };
      return;
    }

    if (robot.fell.contains ({ robot.aim.kind, robot.aim.id }))
    {
      Say (std::format ("finds no way from {}, {:.0f} m away, and fell from there before: waits", Text (robot.pos), dist));

      robot.tried [{ robot.aim.kind, robot.aim.id }] = now + 60.0;
      robot.aim                                      = { };
      return;
    }

    runs [runner.run].puts++;

    // A few metres before it, on this side; after that right there
    vec_s to = robot.aim.pos;

    if (robot.stuck % 2 == 1)
    {
      to.x += (robot.pos.x - to.x) / dist * 5.0f;
      to.z += (robot.pos.z - to.z) / dist * 5.0f;
    }

    to.y += 0.3f;

    Say (std::format ("finds no way from {}, {:.0f} m away: put to {}", Text (robot.pos), dist, Text (to)));

    robot.put_from = robot.pos;
    Put (to, robot.aim.pos, dist > 60.0f ? 4.0 : 0.6);

    robot.put_aim   = { robot.aim.kind, robot.aim.id };
    robot.put_check = robot.hold_until + 4.0;
  }

  // Along the way; the stick's direction (false: none yet)
  bool
  Walk (double now, const vec_s& to, float dist, vec_s& next, bool& jump)
  {
    // The target walks too, or the player is off the way (where there was none, another look can wait)
    if (way.state == way_s::none || ((way.whole || now - way.begun > 1.0) && (Flat (way.to, to) > 2.0f ||
          (way.state == way_s::found && way.at < way.path.size () && Flat (way.path [way.at].pos, robot.pos) > 4.0f))))
    {
      StartWay (to);
      robot.stuck_at = 0.0;
    }

    if (way.state == way_s::looking)
    {
      LookForWay (6.0);

      if (way.state != way_s::found)
        return false;

      if (way.whole ? way.path.size () > 30 : Left (way.path.back ().pos) > 6.0f)
        Say (std::format ( "{} to {}: {} steps, {:.0f} m left, {} places and {} rays in {:.0f} ms", way.whole ? "a way" : "no whole way",
                             Text (to), way.path.size (), Left (way.path.back ().pos), way.spots.size (), way.rays, way.secs * 1000.0 ));
    }

    // (No rays in this build of the game: straight on)
    if (way.state != way_s::found || way.path.empty ())
    {
      next = to;
    }

    else
    {
      const size_t before = way.at;

      while (way.at < way.path.size () && Flat (way.path [way.at].pos, robot.pos) < 0.9f && std::abs (way.path [way.at].pos.y - robot.pos.y) < 2.0f)
        way.at++;

      if (way.at != before)
        robot.stuck_at = 0.0;

      if (way.at >= way.path.size ())
      {
        // Where the way ends well short of the place, there is none.  The last bit it tries anyway: rays
        //   do not see a lift's floor.
        if (! way.whole && dist > 6.0f)
        {
          Stuck (now, dist);
          return false;
        }

        next = to;
      }

      else
      {
        // The one after the next, so it does not go in zigzags
        const size_t ahead = std::min (way.at + 1, way.path.size () - 1);

        jump = way.path [way.at].jump;
        next = way.path [jump || way.path [ahead].jump ? way.at : ahead].pos;
      }
    }

    // (Nobody can walk while some talks begin)
    if (robot.stuck_at == 0.0 || now - robot.talked < 5.0)
      robot.stuck_at = now;

    // Something rays do not see: around it, and after that another way
    else if (now - robot.stuck_at > 2.0)
    {
      robot.stuck_at = 0.0;

      if (++robot.bumps % 4 == 0)
        Stuck (now, dist);

      else
      {
        if (way.state == way_s::found && way.at < way.path.size ())
          way.bad.insert (CellOf (way.path [way.at].pos));

        way.state        = way_s::none;
        robot.side_until = now + 0.6;
      }
    }

    return true;
  }

  // Whether the robot attacks the boss now, or watches it
  bool
  Hurts (double now)
  {
    const aim_s& a = robot.aim;

    boss.spell += std::clamp (now - boss.last, 0.0, 0.1);
    boss.last   = now;

    // Another one, or the same in the story's next part
    if (boss.handle != a.id)
    {
      if (boss.handle != 0)
        Say (std::format ("the boss is there anew, with {} of {} health", a.hp, a.most));

      SK_FAR_FightLog_Spell ();

      boss.handle = a.id;
      boss.hold   = a.hp;
      boss.hurts  = false;
      boss.spell  = 0.0;
      boss.tries  = 0;
    }

    // (No less than the robot left it)
    if (! boss.hurts && a.hp < boss.hold)
      Poke (a.obj + obj_hp, boss.hold);

    if (boss.never || (boss.quarters > 0 && boss.taken >= boss.quarters))
      return false;

    if (boss.hurts)
    {
      // Too slow (cut:<s>): nearly all the rest of the quarter at once.  A blow must still take the last
      //   half per cent: a boss whose health is only written to 0 is not beaten (Eve gets all of it back)
      const int last_hp = boss.target + std::max (1, a.most / 200);

      if (boss.cut > 0.0 && ! boss.cut_done && a.hp > last_hp && now - boss.hurt_at >= boss.cut)
      {
        Say (std::format ("takes the boss from {} to {} of {} health itself, after {:.0f} s of blows; a blow takes the rest", a.hp, last_hp, a.most, now - boss.hurt_at));
        Poke (a.obj + obj_hp, last_hp);
        boss.cut_done  = true;
        robot.fight_at = now;
        return true;
      }

      if (a.hp > boss.target && now - robot.fight_at < 15.0)
        return true;

      Say (std::format ( "{} at {} of {} health, {:.0f} s later: {}", a.hp > boss.target ? "nothing hurts the boss" : "the boss is", a.hp, a.most, boss.spell,
                           a.hp > boss.target && robot.enemies.size () > 1 ? "goes for the others" : "watches it" ));
      SK_FAR_FightLog_Spell ();

      // Its helpers then, for longer each time, and no more watching until something hurts it
      boss.tries  = a.hp > boss.target ? boss.tries + 1 : 0;
      boss.taken += a.hp > boss.target ? 0 : 1;
      boss.others = boss.tries > 0 ? now + std::min (30.0 * boss.tries, 90.0) : 0.0;

      boss.hurts = false;
      boss.spell = 0.0;
      boss.hold  = std::max (a.hp, boss.target);
    }

    // Nothing it has not done twice already for a while
    const double news = now - runner.since - SK_FAR_FightLog_News ();

    if (boss.tries == 0 && boss.spell < boss.watch && (boss.spell < 20.0 || news < 25.0))
      return false;

    boss.hurts  = true;
    boss.target = a.most > 0 ? static_cast <int> (a.most * ((a.hp * 4LL - 1) / a.most) / 4) : 0;

    if (boss.tries == 0)
      Say (std::format ("has watched the boss for {:.0f} s{}: from {} to {} of {} health", boss.spell, news < 25.0 ? "" : ", with nothing new",
                          a.hp, boss.target, a.most));
    else
      Say (std::format ("tries the boss again, {} enemies are left", robot.enemies.size ()));

    boss.spell     = 0.0;
    boss.hurt_at   = now;
    boss.cut_done  = false;
    robot.fight_at = now;
    robot.fight_hp = a.hp;

    return true;
  }

  // A hacking game: shoots at what is nearest, the solid blocks (F5xxxh) last, from a few metres away
  void
  Hack (double now, float& x, float& y, float& aim_x, float& aim_y)
  {
    constexpr float from = 2.5f;

    aim_s best;
    float dist = 1e9f;
    int   left = 0;

    Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
    {
      int   hp = 0;
      vec_s p;

      if (ClassOf (obj) != ".?AVHackingEnemy@@" || ! (Peek (obj + obj_hp, hp) && hp > 0 && Peek (obj + obj_pos, p)))
        return;

      const auto  skip  = robot.skip.find (obj);
      const float d     = Flat (p, robot.pos) + ((id >> 12) == 0xF5 ? 1000.0f : 0.0f) + (skip != robot.skip.end () && skip->second > now ? 500.0f : 0.0f);

      left += hp;

      if (d < dist)
      {
        best = { aim_e::enemy, handle, p, obj, hp };
        dist = d;
      }
    });

    if (best.kind == aim_e::none)
      return;

    if (robot.hack_left != left)
    {
      robot.hack_left = left;
      robot.hack_at   = runner.moved = now;
    }

    if (robot.hacked != best.id)
    {
      robot.hacked  = best.id;
      robot.hack_at = now;
    }

    float turn = 0.0f;

    Steer (best.pos, aim_x, aim_y, turn);

    const float away = Flat (best.pos, robot.pos);

    // Nothing gets through for three seconds: from somewhere else, then at something else
    const double idle = now - robot.hack_at;

    if (idle > 6.0)
      robot.skip [best.obj] = now + 8.0;

    if (idle > 3.0)
    {
      x =  aim_y;
      y = -aim_x;
    }

    else if (away > from + 0.5f || away < from - 1.0f)
    {
      x = away > from ? aim_x : -aim_x;
      y = away > from ? aim_y : -aim_y;
    }
  }

  // Each frame: what the gamepad does
  void
  Robot (double now, const SK_FAR_TimelineState& s)
  {
    struct pad_s
    {
      float    x = 0.0f, y = 0.0f, turn = 0.0f, tilt = 0.0f;
      uint32_t buttons = 0;

      // The right stick on an enemy: steering after it leaves it there
      bool     aimed = false;
      float    aim_x = 0.0f, aim_y = 0.0f;

      void aim (float ax, float ay) { aimed = true; aim_x = ax; aim_y = ay; }

     ~pad_s (void) { SK_FAR_DebugTools_RobotPad (buttons, x, y, aimed ? aim_x : turn, aimed ? aim_y : tilt); }
    } pad;

    if (s.loading)
      return;

    // A window the game waits for (a tutorial, a menu): cancel, then confirm, nothing else moves meanwhile
    if (runner.window)
    {
      if (std::fmod (now - runner.still_at - 2.0, 1.5) < 0.1)
        pad.buttons |= runner.close;

      robot.stuck_at = robot.near_since = 0.0;
      return;
    }

    // A tap: down for a tenth of a second
    const auto tap = [&](uint32_t button, double every)
    {
      if (now - robot.pressed >= every)
        robot.pressed = now;

      if (now - robot.pressed < 0.1)
        pad.buttons |= button;
    };

    const bool sees     = SK_FAR_DebugTools_RobotSees (&robot.pos.x, &robot.cam.x, &robot.look.x);
    const bool cutscene = SK_FAR_Game_CutscenePlaying () != 0;

    // The game has the control: a cutscene, a talk.  A window with text may wait for a button.
    if (cutscene || ! sees)
    {
      if (robot.blind == 0.0)
        robot.blind = now;

      // The Bunker's settings with 9S (13_A_bunker_Setup; black at first, "RECORDING"): the story waits
      //   for the player to set them as 9S asks, after half a minute of talk.  Brightness up (right), A,
      //     "How does this look?" (Okay), text, voice volume up, A, "Are we good now?" (Yes), text,
      //       Self-Destruct: On (up from Off), A, text.  When each comes differs, so one round of buttons
      //         that does the right thing on each of them, a button a second, until the player can walk:
      //           right raises a slider and does nothing elsewhere; up and down do nothing on a slider
      //             (tried), pick On from Off, and pick an answer's first line (down, up: A alone does
      //               nothing until the cursor shows); B moves text on, and closes an answer unpicked.
      //   The round can't leave the menus at the end (three B in a row; its A goes back in), so once the
      //     script's signal SUICIDE_SETUP_DONE has come (BRIGHTNESS_SETUP_DONE, VOICE_SETUP_DONE, ... are
      //       the others) it presses only B: the last text, then out of the page and the menu.
      //   (Not in 11_A_bunker_monitorHD before it: its opening plays then.  Tried out by hand on copy 2)
      const bool setup = s.place.find ("bunker_Setup") != std::string::npos;

      //   (Again whenever the game has the control in that phase: the player shows for a moment in between)
      if (setup && now - robot.blind > 3.0)
      {
        static constexpr uint32_t round [] = { pad_right, pad_right, pad_up, pad_a, 0, pad_down, pad_up, pad_a, 0, pad_b, 0 };

        if (robot.setup_at == 0.0)
        {
          robot.setup_at = now;
          robot.setup_tl = SK_FAR_EventTimeline_State ().now - 1.0;
          Say ("the Bunker's settings with 9S: brightness, voice volume, Self-Destruct on");
        }

        if (! robot.setup_done && now - robot.setup_seen > 0.5)
        {
          robot.setup_seen = now;

          for (const auto& e : SK_FAR_EventTimeline_Since (robot.setup_tl))
          {
            if (e.name == "SUICIDE_SETUP_DONE")
            {
              robot.setup_done = true;
              Say ("the settings are done (SUICIDE_SETUP_DONE): only B, out of the menu");
              break;
            }
          }
        }

        const double t = now - robot.setup_at;
        const size_t k = static_cast <size_t> (t);

        if (robot.setup_done)
          tap (pad_b, 1.0);
        else if (t - k < 0.15)
          pad.buttons |= round [k % std::size (round)];

        robot.stuck_at = robot.near_since = 0.0;
        return;
      }

      if (! cutscene && now - robot.blind > 4.0)
        tap (pad_b, 1.5);

      robot.stuck_at = robot.near_since = 0.0;
      return;
    }

    robot.blind = 0.0;

    // The flight unit's mobile form: both sticks read against the game's camera turn (see Steer)
    if (const form_e form = Form (robot.mobile_yaw, robot.facing); form != robot.form)
    {
      robot.form = form;
      Say (form == form_e::mobile  ? "the flight unit's mobile form: aims with the right stick" :
           form == form_e::fighter ? "the flight unit's fighter form" : "on foot");
    }

    // The player's level: 5 or more above the enemies in battle, else raised to 8 above the strongest of
    //   them (up to its highest, 99), as the game's level-up does: a save behind the story lost its fights
    //     before the boss came.  The scene's later runs start at the level the first one raised it to,
    //       the same at 60 and 120 FPS
    if (scene_s& scene = runner.scenes [runner.scene]; true)
    {
      const int level = SK_FAR_DebugTools_PlayerLevel ();

      scene.foes = std::max (scene.foes, robot.foes);

      if (robot.foes > 0 && level > 0 && level < robot.foes + 5)
        scene.level = std::max (scene.level, std::min (robot.foes + 8, 99));

      if (level > 0 && scene.level > level && robot.raised < scene.level)
      {
        robot.raised = scene.level;

        SK_FAR_DebugTools_RaisePlayer (scene.level);
        Say (std::format ("the player raised from level {} to {} (enemies up to level {})", level, scene.level, scene.foes));
      }
    }

    // (It shall come in as it does when nobody disturbs it)
    if (robot.waits)
    {
      runner.moved = now;
      return;
    }

    // The scene is over: can the player walk again?  One step to each side
    if (runner.trying != 0.0)
    {
      const int side = runner.tries % 4;

      pad.x = side == 1 ? 1.0f : side == 3 ? -1.0f : 0.0f;
      pad.y = side == 0 ? 1.0f : side == 2 ? -1.0f : 0.0f;
      return;
    }

    SK_FAR_ActionPrompt prompts [16];
    const int           prompt_count = SK_FAR_Input_ActionPrompts (prompts, 16);

    // (Not for everyone near: see Walks)
    robot.prompt = false;

    for ( int i = 0 ; i < prompt_count ; ++i )
    {
      const vec_s at = { prompts [i].pos [0], prompts [i].pos [1], prompts [i].pos [2] };

      robot.prompt |= prompts [i].kind != 0x3C && prompts [i].kind != 0x3E;

      for ( const auto& p : robot.people )
        robot.prompt |= Flat (at, p.pos) < 2.5f && (robot.aim.kind != aim_e::person || Flat (at, robot.aim.pos) < 2.5f);
    }

    // Something to operate, and not only someone to talk to: that is what it is there for
    for ( int i = 0 ; i < prompt_count && robot.enemies.empty () ; ++i )
    {
      const auto& p = prompts [i];

      if (p.kind == 0x3C || p.kind == 0x3E)
        continue;

      double& until = robot.used [p.owner];

      if (until == 0.0 || now > until + 60.0)
      {
        until = now + 5.0;
        Say (std::format ("uses something (kind {:x}) at {}", p.kind, Text ({ p.pos [0], p.pos [1], p.pos [2] })));
      }

      if (now < until)
      {
        tap (pad_b, 1.2);
        return;
      }
    }

    if (now < robot.hold_until)
    {
      // Again if the ground was not there yet
      if (robot.pos.y < robot.hold.y - 1.5f)
      {
        const float pos [3] = { robot.hold.x, robot.hold.y, robot.hold.z };
        SK_FAR_DebugTools_PutPlayer (pos, robot.hold_yaw);
      }

      return;
    }

    // Let go there, the player falls: no floor (the Bunker: a marker in a room not loaded, over space).
    //   Back to where it was, or the game sets the player down there again and again, falling each time
    if (robot.put_check != 0.0)
    {
      if (robot.pos.y < robot.hold.y - 10.0f)
      {
        robot.fell.insert (robot.put_aim);
        robot.put_check = 0.0;

        Say (std::format ("falls from where it was put ({}): back to {}, never puts it there again", Text (robot.hold), Text (robot.put_from)));
        Put (robot.put_from, { robot.put_from.x, robot.put_from.y, robot.put_from.z + 1.0f }, 1.0);
        return;
      }

      else if (now > robot.put_check)
        robot.put_check = 0.0;
    }

    // A hacking game: a little world of its own, with things to shoot
    if (Hacking ())
    {
      Hack (now, pad.x, pad.y, pad.turn, pad.tilt);

      pad.buttons    = pad_rb;
      robot.stuck_at = 0.0;
      boss.last      = now;
      return;
    }

    if (now - robot.scanned > 0.25)
      Look (now);

    // The flight unit fires all the while: enemies come from everywhere, and it fired only while it
    //   went for one
    if (robot.form != form_e::foot)
      pad.buttons |= pad_rb;

    // Its mobile form turns to the right stick and fires that way, as in a hacking game: at the enemy
    //   within 100 m and 40 m of its height that is nearest, counting a half turn away as 25 m further
    //     (the game turns the unit at its own pace: exe+262910 closes a share of the gap each frame, up
    //       to a step), the one the robot goes for as 10 m and the one it fires at already as 5 m nearer,
    //         where it is in this frame.  (It turned only to the camera's left and right, and without an
    //           enemy to go for, it faced and fired the way it flew: to a marker, away from the enemies)
    if (robot.form == form_e::mobile)
    {
      const auto where = [&](const aim_s& e)
      {
        vec_s p = e.pos;
        Peek (e.obj + obj_pos, p);
        return p;
      };

      const auto away = [&](const vec_s& p) { return std::hypot (p.x - robot.pos.x, p.y - robot.pos.y, p.z - robot.pos.z); };

      const aim_s* best    = nullptr;
      float        closest = 1e9f;

      for ( const auto& e : robot.enemies )
      {
        const vec_s p    = where (e);
        const float dist = away (p);

        if (e.hp <= 0 || dist >= 100.0f || std::abs (p.y - robot.pos.y) >= 40.0f)
          continue;

        const float off  = std::abs (std::remainder (robot.facing - std::atan2 (p.x - robot.pos.x, p.z - robot.pos.z), 6.2831853f));
        const float cost = dist + 25.0f * off / 3.1415927f
                         - (robot.aim.kind == aim_e::enemy && e.obj == robot.aim.obj ? 10.0f : 0.0f)
                         - (e.obj == robot.shot                                       ?  5.0f : 0.0f);

        if (cost < closest)
        {
          best    = &e;
          closest = cost;
        }
      }

      if (best != nullptr)
      {
        const vec_s at = where (*best);

        float ax = 0.0f, ay = 0.0f, turn = 0.0f;

        Steer (at, ax, ay, turn);
        pad.aim (ax, ay);

        robot.shot = best->obj;

        auto& a = robot.aimed;

        if (a.obj != best->obj)
        {
          AimedSay ();
          a.obj  = best->obj;
          a.unit = true;
        }

        // (From where the unit is: a turn as the camera's, std::atan2 (x, z))
        const float off = std::remainder (robot.facing - std::atan2 (at.x - robot.pos.x, at.z - robot.pos.z), 6.2831853f);

        a.pos     = at;
        a.frames += 1;
        a.side   += std::abs (off);
      }

      // No enemy near: the right stick let go, and the unit faces the way it flies.  (It got the
      //   camera's turn, meant for on foot, and faced and fired any way)
      else
        pad.aim (0.0f, 0.0f);
    }

    if (robot.aim.kind == aim_e::none)
      return;

    const bool  enemy = robot.aim.kind == aim_e::enemy;
    const bool  zone  = robot.aim.kind == aim_e::zone;
    const float dist  = Flat (robot.aim.pos, robot.pos);
    const float reach = robot.close ? 6.0f : enemy ? 2.5f : robot.aim.kind == aim_e::person ? 1.8f : 1.2f;

    if (! enemy && ! robot.aimed.unit && robot.aimed.obj != 0)
      AimedSay ();

    Steer (robot.aim.pos, pad.x, pad.y, pad.turn);

    // An enemy: straight at it while nothing is in between; by the path search, as to a marker, when a
    //   wall is (a ray from the eyes to it ends short), or going straight got stuck twice.  No way there:
    //     another one for 20 s.  (It ran into a wall while the Pod shot through a window, as long as the
    //       Pod's hits kept the fight going; and into the arena's walls on its way to a boss it watches.)
    //   True: it walks around
    const auto around = [&](void) -> bool
    {
      const uintptr_t obj = robot.aim.obj;

      if (robot.bumped_by == obj && robot.bumped >= 2)
      {
        if (robot.around != obj)
          Say (std::format ("going straight at the enemy at {} got stuck: walks around", Text (robot.aim.pos)));

        robot.around = obj;
      }

      else if (now - robot.sight_at > 0.5)
      {
        robot.sight_at = now;

        const vec_s eye  { robot.pos.x,     robot.pos.y     + 1.2f, robot.pos.z     };
        const vec_s them { robot.aim.pos.x, robot.aim.pos.y + 0.5f, robot.aim.pos.z };
        const auto  away = [&](const vec_s& p) { return std::hypot (p.x - eye.x, p.y - eye.y, p.z - eye.z); };

        // (Within a metre and a half of it: the enemy itself.  Nothing in between any more: straight again)
        if (vec_s hit; Ray (eye, them, &hit) && away (hit) < away (them) - 1.5f)
        {
          if (robot.around != obj)
            Say (std::format ("a wall between it and the enemy at {} ({:.0f} m): walks around", Text (robot.aim.pos), dist));

          robot.around = obj;
        }

        else if (robot.around == obj)
          robot.around = 0;
      }

      if (robot.around != obj || now < robot.side_until)
        return false;

      const vec_s at   = robot.aim.pos;
      vec_s       next = at;
      bool        jump = false;

      if (! Walk (now, at, dist, next, jump))
      {
        pad.x = pad.y = 0.0f;

        // (The path search found none and let go of it)
        if (robot.aim.kind == aim_e::none)
        {
          robot.skip [obj] = now + 20.0;
          robot.around     = 0;

          Say (std::format ("finds no way to the enemy at {}: another for 20 s", Text (at)));
        }

        return true;
      }

      Steer (next, pad.x, pad.y, pad.turn);

      if (jump)
        tap (pad_a, 0.45);

      return true;
    };

    if (enemy && boss.on && robot.aim.type == boss.id && ! Hurts (now))
    {
      // Close by for eight seconds, then out of its arms' reach
      const bool far_off = static_cast <int> (boss.spell / 8.0) % 2 == 1;

      if (far_off ? dist > 13.0f : dist < 4.0f)
        pad.x = pad.y = 0.0f;

      // Away from it and around it, the camera on it: straight away, it ran into walls.  A wall within
      //   3 m that way (a ray at chest height): only around it, then the other way round, then it stays
      else if (far_off)
      {
        const float ax = (robot.pos.x - robot.aim.pos.x) / std::max (dist, 0.1f),
                    az = (robot.pos.z - robot.aim.pos.z) / std::max (dist, 0.1f);
        const vec_s eye { robot.pos.x, robot.pos.y + 1.2f, robot.pos.z };

        static constexpr float ways [4][3] = { { 0.8f, 0.6f, 1.0f }, { 0.0f, 1.0f, 1.0f }, { 0.8f, 0.6f, -1.0f }, { 0.0f, 1.0f, -1.0f } };

        pad.x = pad.y = 0.0f;

        for ( const auto& w : ways )
        {
          const float side = w [1] * w [2] * robot.round;
          const vec_s to   { eye.x + (ax * w [0] + az * side) * 3.0f, eye.y, eye.z + (az * w [0] - ax * side) * 3.0f };

          if (Ray (eye, to))
            continue;

          float turn = 0.0f;
          Steer (to, pad.x, pad.y, turn);

          robot.round *= w [2];
          break;
        }
      }

      // To it, around a wall in between
      else
        around ();

      robot.stuck_at = 0.0;
      robot.fight_at = runner.moved = now;
      return;
    }

    if (enemy)
    {
      // The Pod fires all the while; the blade within reach
      pad.buttons |= pad_rb;

      if (dist < (robot.aim.big ? 40.0f : 6.0f))
        tap (pad_x, 0.22);

      // The flight unit's mobile form aims above; the fighter form as it was
      if (robot.form == form_e::fighter)
        pad.buttons |= pad_lt;

      else if (robot.form == form_e::foot)
      {
        // The lock-on (LT) takes hold on a press and lets go when its enemy dies or gets out of reach:
        //   held while it holds, else pressed again four times a second.  (Held all the time, it locked
        //     on once in a fight: 1.2 s of 22)  Locked on, the game keeps the camera on its enemy ...
        const uint32_t locked = LockedOn ();

        if (locked == 0 && now - robot.lock_tap >= 0.25)
          robot.lock_tap = now;

        if (locked != 0 || now - robot.lock_tap < 0.1)
          pad.buttons |= pad_lt;

        // ... else the camera turns to it from where it is, sideways and up or down.  (It turned only
        //   sideways, toward where the enemy is from 2B, and stopped some 8 degrees short)
        float side = 0.0f, up = 0.0f;

        AimError (robot.aim.pos, side, up);

        pad.aim (locked != 0 ? 0.0f : CameraStick (side), locked != 0 ? 0.0f : CameraStick (up));

        if (dist < 40.0f)
        {
          auto& a = robot.aimed;

          if (a.obj != robot.aim.obj)
          {
            AimedSay ();
            a.obj = robot.aim.obj;
          }

          a.pos     = robot.aim.pos;
          a.frames += 1;
          a.on_it  += locked != 0 && locked == robot.aim.id ? 1 : 0;
          a.other  += locked != 0 && locked != robot.aim.id ? 1 : 0;
          a.side   += locked == 0 ? std::abs (side) : 0.0f;
          a.up     += locked == 0 ? std::abs (up)   : 0.0f;
        }
      }

      // A helper on a balcony or the like: only the Pod gets there
      if (boss.on && robot.aim.type != boss.id && std::abs (robot.aim.pos.y - robot.pos.y) > 3.0f && dist < 20.0f)
        pad.x = pad.y = robot.stuck_at = 0.0f;

      if (robot.aim.hp < robot.fight_hp)
      {
        robot.fight_hp = robot.aim.hp;
        robot.fight_at = now;
        runner.moved   = now; // (the fight goes on)
      }

      if (now - robot.fight_at > 20.0)
      {
        // (Not for long where the marker is: the scene is likely about this one)
        const bool here = ! robot.goals.empty () && std::any_of (robot.goals.begin (), robot.goals.end (), [&](const aim_s& g)
                                                                 { return Flat (g.pos, robot.aim.pos) < 40.0f; });

        Say (std::format ("leaves an enemy at {} for a while: nothing hurts it", Text (robot.aim.pos)));
        robot.skip [robot.aim.obj] = now + (here && ! (boss.on && robot.aim.type != boss.id) ? 4.0 : 30.0);
        robot.fight_at             = now;
      }
    }

    // (Not while far below it: under a marker in a room that is not loaded)
    if (dist <= reach && (enemy || robot.pos.y > robot.aim.pos.y - 8.0f))
    {
      robot.stuck_at = 0.0;

      pad.x = pad.y = 0.0f;

      if (enemy)
        return;

      if (robot.near_since == 0.0)
        robot.near_since = now;

      // The button to talk, open or take
      const double here = now - robot.near_since;

      if (here > 0.8 && robot.prompt)
      {
        tap (pad_b, 1.2);
        robot.asked  = robot.aim.id;
        robot.talked = now;
        robot.failed.erase ({ robot.aim.kind, robot.aim.id });
      }

      // (Back to a marker soon: the way on may open meanwhile.  Nobody is asked twice on the way to one)
      if (here > (robot.prompt ? 6.0 : zone ? 2.0 : 3.0))
      {
        robot.tried [{ robot.aim.kind, robot.aim.id }] = now + (robot.aim.kind == aim_e::goal ? 12.0 : zone ? 30.0 : 600.0);

        robot.near_since = 0.0;
        robot.close      = false;
      }

      return;
    }

    if (enemy && around ())
      return;

    if (! enemy && now >= robot.side_until)
    {
      vec_s next = robot.aim.pos;
      bool  jump = false;

      if (! Walk (now, robot.aim.pos, dist, next, jump))
      {
        pad.x = pad.y = 0.0f;
        return;
      }

      Steer (next, pad.x, pad.y, pad.turn);

      // Slower close by
      if (dist < 4.0f)
      {
        pad.x *= 0.45f;
        pad.y *= 0.45f;
      }

      // A jump, and another at its top
      if (jump)
        tap (pad_a, 0.45);

      return;
    }

    if (now < robot.side_until)
    {
      // Sideways, once each way, with a jump
      const float x = pad.x, y = pad.y, side = robot.stuck % 2 == 0 ? 1.0f : -1.0f;

      pad.x = (x * 0.4f + y * side);
      pad.y = (y * 0.4f - x * side);

      if (robot.side_until - now > 0.45)
        pad.buttons |= pad_a;

      return;
    }

    if (robot.stuck_at == 0.0 || robot.stuck_dist - dist > 1.0f)
    {
      robot.stuck_at   = now;
      robot.stuck_dist = dist;
    }

    else if (now - robot.stuck_at > 2.5)
    {
      robot.stuck_at   = 0.0;
      robot.side_until = now + 1.0;
      robot.stuck++;

      // (Straight at an enemy: twice, and it walks around)
      if (enemy)
      {
        robot.bumped    = robot.bumped_by == robot.aim.obj ? robot.bumped + 1 : 1;
        robot.bumped_by = robot.aim.obj;
      }
    }
  }

  ////////////////////////////////////////////////////////////////////////////
  // The comparison
  ////////////////////////////////////////////////////////////////////////////
  struct sum_s
  {
    int    count = 0, whole = 0;
    double secs  = 0.0;
    size_t first = 0;
  };

  bool
  InLane (const SK_FAR_TimelineEvent& e, const char* name)
  {
    return strcmp (SK_FAR_EventTimeline_Lane (e.lane), name) == 0;
  }

  // What ran in the story, the cutscenes and the scripts, by name
  std::map <std::string, sum_s>
  Sums (const run_s& run)
  {
    std::map <std::string, sum_s> out;

    for ( size_t i = 0 ; i < run.events.size () ; ++i )
    {
      const auto& e = run.events [i];

      if (e.mark || ! (InLane (e, "Cutscenes") || InLane (e, "Scripts") || InLane (e, "Story")))
        continue;

      sum_s& s = out [std::string (SK_FAR_EventTimeline_Lane (e.lane)) + ": " + e.name];

      if (s.count++ == 0)
        s.first = i;

      if (e.whole && e.ran > 0.0 && e.t1 >= 0.0)
      {
        s.whole++;
        s.secs += e.ran;
      }
    }

    return out;
  }

  std::string
  OneLine (std::string s, size_t max = 220)
  {
    for ( char& c : s )
    {
      if (c == '\n' || c == '\r' || c == '\t')
        c = ' ';
    }

    if (s.size () > max)
      s = s.substr (0, max) + "...";

    return s;
  }

  using lines_t = std::vector <std::pair <size_t, std::string>>; // by where they were in the first run

  std::string
  List (const std::string& title, lines_t& lines)
  {
    if (lines.empty ())
      return { };

    std::sort (lines.begin (), lines.end ());

    std::string out = std::format ("  {} ({}):\n", title, lines.size ());

    for ( size_t i = 0 ; i < lines.size () && i < 25 ; ++i )
      out += std::format ("    {}\n", OneLine (lines [i].second));

    return out;
  }

  std::string
  CompareRuns (const run_s& a, const run_s& b)
  {
    const auto sa = Sums (a), sb = Sums (b);

    lines_t only_a, only_b, counts, times;

    for ( const auto& [name, s] : sa )
    {
      const auto it = sb.find (name);

      if (it == sb.end ())
      {
        only_a.emplace_back (s.first, name);
        continue;
      }

      const sum_s& t = it->second;

      if (s.count != t.count)
        counts.emplace_back (s.first, std::format ("{}: {} times, {} times", name, s.count, t.count));

      if (s.whole > 0 && t.whole > 0)
      {
        const double p = s.secs / s.whole, q = t.secs / t.whole;

        if (std::abs (p - q) > std::max (0.15, 0.06 * p))
          times.emplace_back (s.first, std::format ("{}: {:.2f} s, {:.2f} s ({:+.0f} %)", name, p, q, (q / p - 1.0) * 100.0));
      }
    }

    for ( const auto& [name, t] : sb )
    {
      if (! sa.contains (name))
        only_b.emplace_back (t.first, name);
    }

    return List (std::format ("Only at {} FPS", a.rate), only_a) + List (std::format ("Only at {} FPS", b.rate), only_b) +
           List (std::format ("Not as often, {} FPS and {} FPS", a.rate, b.rate), counts) +
           List (std::format ("Other times, {} FPS and {} FPS (what waits for the player always differs)", a.rate, b.rate), times);
  }

  // When each signal came and each script handler began for the first time
  constexpr const char* after_it = "after the scene"; // (sorted before "while ...")

  struct first_s
  {
    double               t = 0.0, slack = 0.0;
    std::vector <double> all;                   // ... and every other time
  };

  std::map <std::string, first_s>
  Firsts (const run_s& run)
  {
    // What objects say about themselves and nothing in the game's scripts and level data waits for.  As a
    //   level is unloaded, for one, its last two frames are too few for all of it above 60 FPS.
    static const std::set <std::string> nobody_waits = { "ON_DISABLE", "ON_ENABLE", "ON_RESET", "ON_EXECUTE", "LAYOUT_DONE", "LOADING", "LOADED",
                                                         "CREATING", "DEFAULT", "ELSE", "THEN", "ELSE_SENDING", "SENDING", "STARTUP", "CLEANUP" };

    std::map <std::string, first_s> out;

    const auto add = [&](const std::string& what, const SK_FAR_TimelineEvent& e, double slack)
    {
      const auto [it, is_new] = out.try_emplace (what, first_s { e.t0, slack, { } });

      if (! is_new && e.t0 < it->second.t)
      {
        it->second.t     = e.t0;
        it->second.slack = slack;
      }

      it->second.all.push_back (e.t0);
      it->second.all.push_back (std::max (e.t0, e.t1));
    };

    for ( const auto& e : run.events )
    {
      if (e.t0 < run.begun + 0.5)
        continue;

      if (! e.mark && InLane (e, "Scripts"))
        add ("script " + e.name, e, 0.0);

      if (! InLane (e, "Signals"))
        continue;

      const size_t from = e.name.find (" from "), by = e.detail.find ("sent by:");

      if (from == std::string::npos || by == std::string::npos || nobody_waits.contains (e.name.substr (0, from)))
        continue;

      std::string list = e.detail.substr (by + 8);
      std::replace (list.begin (), list.end (), '\n', ' ');

      // (With "x2" after one that sent it twice; one event is those of a second)
      for ( const auto& who : Split (list, ' ') )
      {
        if (who.size () > 1 && ! (who [0] >= '0' && who [0] <= '9') && ! (who [0] == 'x' && who [1] >= '0' && who [1] <= '9'))
          add (e.name.substr (0, from) + " from " + who, e, std::max (0.0, e.t1 - e.t0));
      }
    }

    return out;
  }

  // What followed something else equally fast in both runs at the first rate (so the robot had no part in
  //   it), but came late or never at the other
  std::string
  Late (const run_s& a, const run_s& a2, const run_s& b, std::string& worst)
  {
    const auto fa = Firsts (a), f2 = Firsts (a2), fb = Firsts (b);

    std::vector <std::pair <double, std::string>> order;

    for ( const auto& [what, f] : fa )
    {
      if (f2.contains (what))
        order.emplace_back (f.t, what);
    }

    std::sort (order.begin (), order.end ());

    const double b_end = b.begun + b.secs;

    // The most telling one is the first (what comes after it may follow from it) that never came or took
    //   three times as long.  Only what followed within a second: the rest can be the robot's way there
    //     (what is created by its distance, for one), which is the same each time at one frame rate
    struct late_s { size_t i; std::string what, event, rest; int more; };

    std::vector <late_s> late_ones;

    const auto add = [&](size_t i, double gap, double how_much, const std::string& what, const std::string& rest)
    {
      if (worst.empty () && gap < 1.0 && how_much > 2.0)
        worst = what + rest;

      const std::string event = what.substr (0, what.find (" from "));

      // (The same signal from many at once is one line)
      for ( auto& l : late_ones )
      {
        if (l.event == event && l.rest == rest)
        {
          l.more++;
          return;
        }
      }

      late_ones.push_back ({ i, what, event, rest, 0 });
    };

    // A kind of signal where the game picks who sends it: over a third are others the second time (which
    //   of a wave's flyers takes which way)
    std::map <std::string, std::pair <int, int>> kinds; // all, and those that came only once

    const auto kind_of = [](const std::string& what) { return what.substr (0, what.find (" from ")); };

    for ( const auto& [what, f] : fa )
    {
      auto& k = kinds [kind_of (what)];

      k.first++;
      k.second += f2.contains (what) ? 0 : 1;
    }

    for ( const auto& [what, f] : f2 )
    {
      if (! fa.contains (what))
      {
        auto& k = kinds [kind_of (what)];

        k.first++;
        k.second++;
      }
    }

    const auto by_chance = [&](const std::string& what)
    {
      const auto& k = kinds [kind_of (what)];
      return k.first >= 6 && k.second * 3 > k.first;
    };

    for ( size_t i = 1 ; i < order.size () ; ++i )
    {
      const auto&   what = order [i].second;
      const first_s s1   = fa.at (what), s2 = f2.at (what);

      for ( size_t j = i ; j-- > 0 && order [i].first - order [j].first < 20.0 && i - j < 60 ; )
      {
        const auto&   before = order [j].second;
        const first_s p1     = fa.at (before), p2 = f2.at (before);

        const double gap1 = s1.t - p1.t, gap2 = s2.t - p2.t, slack = std::max ({ s1.slack, s2.slack, p1.slack, p2.slack });

        if (gap1 < 0.005 || gap2 < 0.0 || slack > 0.2 || std::abs (gap1 - gap2) > 0.08 + 0.03 * gap1 + slack || ! fb.contains (before))
          continue;

        const double gap = std::max (gap1, gap2);
        double       at  = fb.at (before).t;

        // (Since the last time it came before: the first one may have been too early for the other runs)
        if (const auto it = fb.find (what); it != fb.end ())
        {
          for ( const double t : fb.at (before).all )
            at = t <= it->second.t ? std::max (at, t) : at;
        }

        if (const auto it = fb.find (what); it == fb.end ())
        {
          // (Unless the run was over)
          if (at + gap * 1.2 + 2.0 < b_end && ! by_chance (what))
            add (i, gap, 1e6, what, std::format (": {:.2f} s after {} at {} FPS, NEVER at {} FPS", gap, before, a.rate, b.rate));
        }

        else if (const double late = it->second.t - at; late > gap * 1.15 + 0.4)
          add (i, gap, (late - gap) / (gap + 0.3), what, std::format (": {:.2f} s after {} at {} FPS, {:.2f} s at {} FPS", gap, before, a.rate, late, b.rate));

        break;
      }
    }

    lines_t lines;

    for ( const auto& l : late_ones )
      lines.emplace_back (l.i, l.what + (l.more > 0 ? std::format (" and {} more", l.more) : std::string { }) + l.rest);

    return List (std::format ("Late or missing at {} FPS (some may depend on the robot's way)", b.rate), lines);
  }

  // Which of the game's flags were on at a time, and which were not
  using flags_t = std::map <std::string, bool>;

  flags_t
  FlagsAt (const run_s& run, double time)
  {
    struct near_s { const SK_FAR_TimelineEvent *before = nullptr, *after = nullptr; };

    std::map <std::string, near_s> near_by;
    flags_t                        out;

    for ( const auto& e : run.events )
    {
      if (! InLane (e, "Flags"))
        continue;

      auto& n = near_by [e.name.substr (0, std::min (e.name.find (" on"), e.name.find (" off")))];

      if (e.t0 <= time && (n.before == nullptr || e.t0 > n.before->t0)) n.before = &e;
      if (e.t0 >  time && (n.after  == nullptr || e.t0 < n.after ->t0)) n.after  = &e;
    }

    for ( const auto& [name, n] : near_by )
    {
      if (n.before != nullptr)
      {
        if (n.before->t1 <= time)
          out [name] = n.before->name.ends_with ("on");
      }

      // (What changes first later was the other way until then)
      else if (n.after->name.find ('/') == std::string::npos)
        out [name] = ! n.after->name.ends_with ("on");
    }

    return out;
  }

  // ... in the middle of each cutscene, and after it all
  std::map <std::string, flags_t>
  SceneFlags (const run_s& run)
  {
    std::map <std::string, flags_t> out;

    for ( const auto& e : run.events )
    {
      if (e.t0 >= run.begun && e.t1 >= 0.0 && e.ran >= 1.0 && InLane (e, "Cutscenes") && ! out.contains ("while " + e.name + " plays"))
        out ["while " + e.name + " plays"] = FlagsAt (run, e.t1 - e.ran * 0.5);
    }

    if (run.finished)
      out [after_it] = FlagsAt (run, run.begun + run.secs);

    return out;
  }

  // The flags that were not as in both runs at the first rate
  std::string
  OtherFlags (const run_s& a, const run_s& a2, const run_s& b, std::string& worst, std::string& left)
  {
    const auto fa = SceneFlags (a), f2 = SceneFlags (a2), fb = SceneFlags (b);

    lines_t lines;

    for ( const auto& [scene, flags] : fa )
    {
      if (! (f2.contains (scene) && fb.contains (scene)))
        continue;

      const auto& also  = f2.at (scene);
      const auto& other = fb.at (scene);
      std::string on, off;

      for ( const auto& [name, is_on] : flags )
      {
        const auto i2 = also.find (name), ib = other.find (name);

        if (i2 == also.end () || ib == other.end () || i2->second != is_on || ib->second == is_on)
          continue;

        auto& list = is_on ? on : off;

        list += (list.empty () ? "" : ", ") + name;
      }

      for ( const auto* list : { &on, &off } )
      {
        if (list->empty ())
          continue;

        lines.emplace_back (lines.size (), std::format ( "{}: {} {} at {} FPS, {} at {} FPS", scene, *list,
                                                           list == &on ? "on" : "off", a.rate, list == &on ? "OFF" : "ON", b.rate ));

        if (scene == after_it)
          left = lines.back ().second;
      }
    }

    if (! lines.empty ())
      worst = lines.front ().second;

    return List (std::format ("Other flags at {} FPS", b.rate), lines);
  }

  // left: a rate's run ended with other flags than those at the first one
  std::string
  Verdict (const scene_s& scene, const std::string& late, const std::string& left)
  {
    const int   rate = scene.runs.front ().rate;
    int         base = 0, through = 0;
    std::string locked, passed, stands;

    const bool walks = std::any_of (scene.runs.begin (), scene.runs.end (), [&](const run_s& r) { return r.rate == rate && r.walks; });

    for ( const run_s& r : scene.runs )
    {
      if (! r.started)
        return std::format ("not checked: a run at {} FPS did not start", r.rate);

      if (r.rate == rate)
      {
        base    += 1;
        through += r.finished ? 1 : 0;
      }

      else
      {
        auto& list = ! r.finished ? locked : walks && ! r.walks ? stands : passed;

        list += std::format ("{}{}", list.empty () ? "" : " and ", r.rate);
      }
    }

    if (through == 0)
      return std::format ("not checked: the robot did not get through at {} FPS", rate);

    const std::string sure = through == base ? std::string { } :
                               std::format (" (not certain: the robot got through in {} of {} runs at {} FPS)", through, base, rate);

    if (! (locked.empty () && stands.empty ()))
    {
      std::string out = "LIKELY SOFT-LOCK";

      if (! locked.empty ())
        out += std::format (" at {} FPS: the scene went on at {} FPS", locked, rate);

      if (! stands.empty ())
        out += std::format ("{} at {} FPS: the player can not walk after the scene, at {} FPS they can", locked.empty () ? "" : ";", stands, rate);

      return out + sure + (late.empty () ? std::string { } : std::format (".  First sign: {}", late));
    }

    // (The Flooded City's gun: the player could walk, but the bars of the cutscene never went)
    if (! left.empty ())
      return std::format ("LIKELY STUCK: the story went on, but the scene left something behind: {}", left) + sure;

    const std::string blind = walks ? std::string { } : ", but the robot could not try if the player can move after it";

    return passed.empty () ? std::format ("gets through at {} FPS", rate) + sure + blind
                           : std::format ("gets through at {} and {} FPS", rate, passed) + sure + blind +
                             (late.empty () ? std::string { } : std::format (", but SOMETHING DIFFERS: {}", late));
  }

  // The enemies that were watched: their way in, next to the first run's
  std::string
  Watched (const scene_s& scene)
  {
    std::string out;

    const auto place = [](const watched_s& w, double at) -> const watched_s::at_s*
    {
      const auto p = std::lower_bound (w.path.begin (), w.path.end (), at, [](const watched_s::at_s& a, double t) { return a.at < t; });
      return p == w.path.end () ? nullptr : &*p;
    };

    for ( const run_s& r : scene.runs )
    {
      for ( size_t i = 0 ; i < r.watched.size () ; ++i )
      {
        const watched_s& w = r.watched [i];

        if (w.path.empty ())
          continue;

        out += std::format ( "  Watched at {} FPS, {:x} {}: from {:.1f} s on for {:.1f} s, {} -> {}\n", r.rate, runner.watch & 0xFFFF, i + 1, w.born,
                               w.path.back ().at, Text (w.path.front ().pos), Text (w.path.back ().pos) );

        int state = -1, step = -1, lines = 0;

        for ( const auto& a : w.path )
        {
          if ((a.state != state || a.step != step) && lines++ < 40)
            out += std::format ("    {:7.3f} s  state {:x} / {} at {}\n", a.at, a.state, a.step, Text (a.pos));

          state = a.state;
          step  = a.step;
        }

        const auto& first = scene.runs.front ().watched;

        if (&r == &scene.runs.front () || i >= first.size ())
          continue;

        // How far from where the first run's was at the same time
        float  most = 0.0f;
        double when = 0.0, apart = -1.0;

        for ( const auto& a : w.path )
        {
          const auto* b = place (first [i], a.at);

          if (b == nullptr)
            break;

          const float d = std::hypot (a.pos.x - b->pos.x, a.pos.y - b->pos.y, a.pos.z - b->pos.z);

          if (d > 0.5f && apart < 0.0)
            apart = a.at;

          if (d > most)
          {
            most = d;
            when = a.at;
          }
        }

        out += std::format ( "    up to {:.2f} m from the first run's (at {:.2f} s){}\n", most, when,
                               apart < 0.0 ? std::string () : std::format (", over half a metre from {:.2f} s on", apart) );
      }
    }

    return out;
  }

  std::string
  Compare (const scene_s& scene)
  {
    std::string out = std::format ("\n==== Scene {}  {}", scene.index, scene.label), late, left;

    for ( const auto& o : runner.off )
      out += std::format ("  (without the fix {})", o);

    out += "\n";

    for ( const run_s& r : scene.runs )
    {
      if (! r.started)
      {
        out += std::format ("{:5d} FPS: did not start{}{}\n", r.rate, r.why.empty () ? "" : ": ", r.why);
        continue;
      }

      out += std::format ( "{:5d} FPS: {} after {:.1f} s ({:.0f} FPS on average), {} -> {}, {} objective markers, {} times put somewhere{}{}\n", r.rate,
                             r.finished ? "finished" : "NOT FINISHED", r.secs, r.secs > 0.0 ? r.frames / r.secs : 0.0, r.from, r.to,
                               r.goals.size (), r.puts, r.why.empty () ? "" : ", ", r.why );

      if (! r.finished)
        out += std::format ( "           the player was at {}; scripts waited for: {}\n", Text (r.where),
                               r.waits.empty () ? "nothing" : r.waits );
    }

    // (The first rate's second run shows what differs by chance)
    const run_s& first = scene.runs.front ();
    const auto   again = std::find_if (scene.runs.begin () + 1, scene.runs.end (), [&](const run_s& r) { return r.rate == first.rate && r.started; });

    for ( size_t k = 1 ; k < scene.runs.size () ; ++k )
    {
      if (! (first.started && scene.runs [k].started) || scene.runs [k].rate == first.rate)
        continue;

      std::string slow, flags, behind;

      if (again != scene.runs.end ())
      {
        out += Late       (first, *again, scene.runs [k], slow);
        out += OtherFlags (first, *again, scene.runs [k], flags, behind);
      }

      if (late.empty ())
        late = flags.empty () ? slow : flags;

      if (left.empty ())
        left = behind;

      out += CompareRuns (first, scene.runs [k]);
    }

    out += Watched (scene);

    // What the timeline itself found odd
    for ( const run_s& r : scene.runs )
    {
      std::map <std::string, int> issues;

      for ( const auto& e : r.events )
      {
        if (InLane (e, "Issues"))
          issues [(e.status == 2 ? "certain: " : e.status == 1 ? "possible: " : "") + OneLine (e.name, 120)] += e.count;
      }

      if (! issues.empty ())
        out += std::format ("  Flagged by the timeline at {} FPS:\n", r.rate);

      for ( const auto& [name, count] : issues )
        out += std::format ("    {}{}\n", name, count > 1 ? std::format (" x{}", count) : std::string ());
    }

    for ( const run_s& r : scene.runs )
    {
      if (! r.robot.empty ())
        out += std::format ("  The robot at {} FPS:\n", r.rate);

      for ( const auto& l : r.robot )
        out += "    " + l + "\n";
    }

    if (boss.on)
      out += SK_FAR_FightLog_Report ();

    const std::string verdict = scene.runs.size () > 1 ? Verdict (scene, late, left) : "one run only";

    runner.last = std::format ("scene {} {}: {}", scene.index, scene.label, verdict);

    return out + "  VERDICT: " + verdict + "\n";
  }

  // Each run's events, for a closer look
  void
  WriteEvents (const scene_s& scene)
  {
    int n = 0;

    if (boss.on)
      SK_FAR_FightLog_Write (runner.report.parent_path () / std::format (L"far_scene_{}_{}_deeds.tsv", scene.index, runner.stamp));

    if (runner.watch != 0)
    {
      const auto path = runner.report.parent_path () / std::format (L"far_scene_{}_{}_watched.tsv", scene.index, runner.stamp);

      if (FILE* f = _wfsopen (path.c_str (), L"wb", _SH_DENYWR); f != nullptr)
      {
        fputs ("run\trate\tenemy\tborn\ttime\tx\ty\tz\tstate\tstep\thp", f);

        for ( const uint32_t field : runner.fields )
          fputs (std::format ("\t+{:x}", field).c_str (), f);

        fputs ("\n", f);

        for ( size_t k = 0 ; k < scene.runs.size () ; ++k )
        {
          const run_s& r = scene.runs [k];

          for ( size_t i = 0 ; i < r.watched.size () ; ++i )
          {
            for ( const auto& a : r.watched [i].path )
            {
              fputs (std::format ( "{}\t{}\t{}\t{:.3f}\t{:.4f}\t{:.3f}\t{:.3f}\t{:.3f}\t{:x}\t{}\t{}", k + 1, r.rate, i + 1, r.watched [i].born,
                                     a.at, a.pos.x, a.pos.y, a.pos.z, a.state, a.step, a.hp ).c_str (), f);

              for ( size_t j = 0 ; j < runner.fields.size () ; ++j )
                fputs (std::format ("\t{:08x}", a.fields [j]).c_str (), f);

              fputs ("\n", f);
            }
          }
        }

        fclose (f);
      }
    }

    for ( const run_s& r : scene.runs )
    {
      ++n;

      if (r.events.empty ())
        continue;

      const double t0   = r.events.front ().t0;
      const auto   path = runner.report.parent_path () / std::format (L"far_scene_{}_{}_{}_{}.tsv", scene.index, runner.stamp, n, r.rate);

      if (FILE* f = _wfsopen (path.c_str (), L"wb", _SH_DENYWR); f != nullptr)
      {
        fputs ("start\tend\tran\tframes\tlane\tname\tdetail\n", f);

        for ( const auto& e : r.events )
          fputs (std::format ( "{:.3f}\t{:.3f}\t{:.3f}\t{}\t{}\t{}\t{}\n", e.t0 - t0, e.t1 < 0.0 ? -1.0 : e.t1 - t0, e.ran, e.frames,
                                 SK_FAR_EventTimeline_Lane (e.lane), OneLine (e.name), OneLine (e.detail, 2000) ).c_str (), f);
        fclose (f);
      }
    }
  }

  ////////////////////////////////////////////////////////////////////////////
  // The saves
  ////////////////////////////////////////////////////////////////////////////
  std::string
  ReadAll (const std::filesystem::path& path)
  {
    std::string data;

    if (FILE* f = _wfsopen (path.c_str (), L"rb", _SH_DENYNO); f != nullptr)
    {
      std::vector <char> buf (65536);

      for ( size_t n = 0 ; (n = fread (buf.data (), 1, buf.size (), f)) > 0 ; )
        data.append (buf.data (), n);

      fclose (f);
    }

    return data;
  }

  // The world's memory in the newest save (text, 7Ch into the file), the same for every run whatever
  //   the game has loaded or done since
  std::string
  NewestWorld (void)
  {
    std::filesystem::path            newest;
    std::filesystem::file_time_type  time { };
    std::error_code                  ec;

    for ( std::filesystem::directory_iterator it (runner.copy, ec), end ; (! ec) && it != end ; it.increment (ec) )
    {
      std::error_code e2;

      // (A copy keeps the file's time)
      const auto t = std::filesystem::last_write_time (it->path (), e2);

      if ((! e2) && it->path ().filename ().wstring ().starts_with (L"SlotData_") && it->path ().extension () == L".dat" &&
           (newest.empty () || t > time))
      {
        newest = it->path ();
        time   = t;
      }
    }

    const std::string data = newest.empty () ? std::string { } : ReadAll (newest);

    if (data.size () < 0x80 || data.compare (0x7C, 7, "version") != 0)
      return { };

    runner.slot  = SK_WideCharToUTF8 (newest.filename ().wstring ());
    runner.image = data;

    return data.substr (0x7C, std::min (data.find ('\0', 0x7C), data.size ()) - 0x7C);
  }

  bool
  CopySaves (std::string& error)
  {
    const std::wstring folder = SK_FAR_DebugTools_SaveFolder ();

    if (folder.empty ())
    {
      error = "the game's save folder was not found";
      return false;
    }

    SYSTEMTIME t;
    GetLocalTime (&t);

    runner.stamp = std::format (L"{:02}{:02}{:02}", t.wHour, t.wMinute, t.wSecond);
    runner.saves = folder;
    runner.copy  = std::filesystem::path (SK_GetConfigPath ()) / L"FAR Tests" /
                     std::format ( L"saves {:04}-{:02}-{:02} {:02}.{:02}.{:02}", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
                                     t.wSecond );

    std::error_code ec;

    std::filesystem::create_directories (runner.copy, ec);

    // (The game's own files: folders in there are someone's backups)
    if (! ec)
      std::filesystem::copy (runner.saves, runner.copy, ec);

    if (ec)
      error = std::format ("the saves could not be copied (error {})", ec.value ());

    else
      runner.world = NewestWorld ();

    return ! ec;
  }

  // The player is the robot while it runs: what the game has saved meanwhile is not the user's
  std::string
  PutSavesBack (void)
  {
    std::string     out, failed;
    std::error_code ec;

    for ( std::filesystem::directory_iterator it (runner.saves, ec), end ; (! ec) && it != end ; it.increment (ec) )
    {
      std::error_code e2;

      if (! it->is_regular_file (e2))
        continue;

      const auto rel = std::filesystem::relative (it->path (), runner.saves, e2);

      if (! std::filesystem::exists (runner.copy / rel, e2))
        failed += std::format ("{}{} (new)", failed.empty () ? "" : ", ", SK_WideCharToUTF8 (rel.wstring ()).c_str ());

      else if (ReadAll (it->path ()) != ReadAll (runner.copy / rel))
      {
        const std::string name = SK_WideCharToUTF8 (rel.wstring ());

        // (Another copy of the game may have saved it: what is replaced stays with the copies)
        std::filesystem::copy_file (it->path (), runner.copy / (name + " (replaced)"), std::filesystem::copy_options::overwrite_existing, e2);

        if (! e2)
          std::filesystem::copy_file (runner.copy / rel, it->path (), std::filesystem::copy_options::overwrite_existing, e2);

        auto& list = e2 ? failed : out;

        list += std::format ("{}{}", list.empty () ? "" : ", ", name);
      }
    }

    if (out.empty () && failed.empty ())
      return "The saves are as they were";

    return std::format ( "The game saved on its own: {}{}{}", out.empty () ? "" : "put back " + out,
                           out.empty () || failed.empty () ? "" : "; ", failed.empty () ? "" : "CHANGED in the save folder: " + failed );
  }

  ////////////////////////////////////////////////////////////////////////////
  // The runs
  ////////////////////////////////////////////////////////////////////////////
  void
  Step (step_e step)
  {
    runner.since = Now ();
    runner.step  = step;
  }

  // The player takes no damage.  A boss shall fight them all the same: there only the health stays up
  void
  Protect (void)
  {
    SK_FAR_DebugTools_Invulnerable (! boss.on);
    SK_FAR_DebugTools_KeepHealth   (  boss.on);
  }

  void
  EndAll (const std::string& why)
  {
    // Everything as it was
    for ( const auto& o : runner.off )
      SK_FAR_FPSFixes_TestOff (o, false);

    SK_FAR_DebugTools_RobotPad     (0, 0.0f, 0.0f, 0.0f);
    SK_FAR_DebugTools_Robot        (false);
    SK_FAR_DebugTools_Invulnerable (runner.saved_invulnerable);
    SK_FAR_DebugTools_KeepHealth   (runner.saved_health);
    SK_FAR_Input_HoldPartnerPrompt (false);
    SK_FAR_EventTimeline_Force     (false);
    LimitTo                        (runner.saved_fps);

    const std::string saves = PutSavesBack ();

    Write (std::format ("\n{}.  {} (copy: {})\n", why, saves, SK_WideCharToUTF8 (runner.copy.wstring ()).c_str ()));

    SK_LOGi0 (L"Scene runner: %hs.  %hs", why.c_str (), saves.c_str ());

    Step (step_e::idle);
  }

  void
  EndRun (bool finished, const std::string& why)
  {
    scene_s& scene = runner.scenes [runner.scene];
    run_s&   run   = scene.runs [runner.run];

    AimedSay ();
    SK_FAR_DebugTools_RobotPad (0, 0.0f, 0.0f, 0.0f);

    run.finished = finished;
    run.why      = why;
    run.secs     = runner.step == step_e::play ? Now () - runner.since : 0.0;
    run.to       = SK_FAR_EventTimeline_State ().place;
    run.waits    = SK_FAR_EventTimeline_Waits ();
    run.where    = robot.pos;
    run.events   = SK_FAR_EventTimeline_Since (runner.t0);

    SK_LOGi0 ( L"Scene runner: scene %d at %d FPS: %hs after %.1f s%hs%hs", scene.index, run.rate,
                 finished ? "finished" : "not finished", run.secs, why.empty () ? "" : ", ", why.c_str () );

    if (++runner.run >= scene.runs.size ())
    {
      Write       (Compare (scene));
      WriteEvents (scene);

      runner.run = 0;
      runner.scene++;
    }

    runner.ending  = run.to.starts_with ("Ending_");
    runner.is_away = false;

    Step (step_e::between);
  }

  // What everyone in it does, each frame
  void
  Fight (double since)
  {
    SK_FAR_FightLog_Frame ( since, boss.id != 0 ? boss.id : boss.type, reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()),
                              SK_FAR_Game_CutscenePlaying () != 0 || Hacking () );

    Characters ([](uint32_t handle, uintptr_t obj, uint32_t id, uintptr_t info) { SK_FAR_FightLog_Entity (handle, obj, id, info); });

    SK_FAR_FightLog_EndFrame ();
  }

  // A frame of the scene
  void
  Play (double now, const SK_FAR_TimelineState& state)
  {
    scene_s& scene = runner.scenes [runner.scene];
    run_s&   run   = scene.runs    [runner.run];

    run.frames++;

    if (boss.on)
      Fight (now - runner.since);

    Watch (now - runner.since);
    Robot (now, state);

    if (state.place != runner.place && ! (state.place.empty () || state.loading))
    {
      Say (std::format ("the story goes on to {}", state.place));

      runner.place = state.place;
      runner.passed++;

      Protect ();

      // The story's own endings are A to E
      if (state.place.starts_with ("Ending_") && state.place.size () > 7 && state.place [7] > 'E')
        return EndRun (false, std::format ("ran into a joke ending ({})", state.place));
    }

    const bool cutscene = SK_FAR_Game_CutscenePlaying () != 0;

    if (state.loading || cutscene || SK_FAR_Game_Player () == nullptr)
      runner.control = runner.trying = 0.0;

    else if (runner.control == 0.0)
      runner.control = now;

    // Through, once the player can walk again.  (The story can go on and leave the player standing there:
    //   at the Flooded City's gun, the next scene lost its flags, and nobody gave the control back.)
    if (runner.passed >= runner.parts && runner.control != 0.0 && now - runner.control > 1.0)
    {
      if (runner.trying == 0.0)
      {
        runner.trying   = now;
        runner.tried_at = robot.pos;
        runner.tries    = 0;
        runner.steps.clear ();
      }

      // A step is over.  Two in different directions were the stick's: the game moves the player as well,
      //   as a cutscene ends for one.
      else if (now - runner.trying > 0.9 * (runner.tries + 1))
      {
        const vec_s step = { robot.pos.x - runner.tried_at.x, 0.0f, robot.pos.z - runner.tried_at.z };
        const float len  = std::hypot (step.x, step.z);

        runner.tried_at = robot.pos;
        runner.tries++;

        if (len > 0.8f && len < 15.0f)
        {
          for ( const auto& other : runner.steps )
          {
            if (step.x * other.x + step.z * other.z < 0.5f * len * std::hypot (other.x, other.z))
            {
              run.walks = true;
              return EndRun (true, "");
            }
          }

          runner.steps.push_back (step);
        }

        if (now - runner.trying > 30.0)
          return EndRun (true, "the player can not walk after it");
      }
    }

    if (state.moves != runner.moves || cutscene || state.loading)
    {
      runner.moves = state.moves;
      runner.moved = now;
    }

    // Another rate's run gets half as much time again as the first one took
    double limit = runner.limit;

    double longest = 0.0;

    for ( size_t i = 0 ; i < runner.run ; ++i )
      longest = std::max (longest, scene.runs [i].finished ? scene.runs [i].secs : 0.0);

    if (longest > 0.0)
      limit = std::min (limit, longest * 1.5 + 45.0);

    if (now - runner.since > limit)
      return EndRun (false, std::format ("out of time ({:.0f} s)", limit));

    // (A fight goes on without a script)
    if (const double quiet = now - runner.moved; quiet > (robot.aim.kind == aim_e::enemy ? 2.0 : 1.0) * runner.quiet)
      return EndRun (false, std::format ("nothing has happened for {:.0f} s", quiet));
  }
} // namespace

// At the end of each frame (SK_FAR_EndFrameEx, on the render thread)
// Running, but not playing a scene: on the way to one, or loading it (FAR.Debug ratefix skips these frames)
bool
SK_FAR_SceneRunner_Between (void)
{
  const step_e step = runner.step;

  return step != step_e::idle && step != step_e::play;
}

void
SK_FAR_SceneRunner_EndFrame (void)
{
  if (runner.step == step_e::idle)
    return;

  std::scoped_lock lock (runner.lock);

  if (runner.step == step_e::idle)
    return;

  const double now   = Now ();
  const double since = now - runner.since;
  const auto   state = SK_FAR_EventTimeline_State ();

  if (runner.stop.exchange (false))
  {
    if (runner.step == step_e::play)
      EndRun (false, "stopped");

    if (runner.scene < runner.scenes.size () && runner.run > 0)
      Write (Compare (runner.scenes [runner.scene]));

    return EndAll ("Stopped");
  }

  // A window the game waits for (a tutorial: the Access Points one in the City Ruins): the world stands
  //   still, and FAR's phase jumps wait with it, until a button closes it.  Confirm does, as a player
  //     would; the cancel button the robot taps at text windows does not.  (Not while the game loads,
  //       plays a movie or a hacking game: its time step may rest then)
  //   A menu stops the world too: an access point's, which the robot's text-window button opens when it
  //     stands at one (on a pad it is also the action button), or the pause menu.  There confirm picks
  //       Quick Save or a menu page, again and again, and no flag tells them from a tutorial (an access
  //         point's menu: menu flag 0, cursor shown; the pause menu: menu flag 1, no cursor).  So cancel
  //           first, which closes a menu and does nothing in a tutorial; confirm only if the world still
  //             stands, twice at most; then cancel only
  if ( const uint64_t ticks = SK_FAR_DebugTools_TimeSteps ();
         ticks != runner.ticks || ticks == 0 || state.loading || SK_FAR_Game_CutscenePlaying () != 0 || Hacking () )
  {
    runner.ticks    = ticks;
    runner.still_at = now;
    runner.window   = false;
  }

  else if (now - runner.still_at > 2.0 && ! runner.window)
  {
    runner.window = true;
    runner.windows++;

    const auto& g    = SK_FAR_Game_Globals ();
    const auto  flag = [](const volatile auto* p) { return p != nullptr ? static_cast <uint32_t> (*p) : 0xFFFFFFFFu; };

    SK_LOGi0 ( L"Scene runner: the game's world has stood still for 2 s outside a load: closes the window it waits for "
               L"(cancel, then confirm; menu flag %x, pause phase %x, cursor %x)",
                 flag (game_state.pMenu), flag (g.pause_phase), flag (game_state.pCursorVisible) );

    if (runner.step == step_e::play)
      Say ("the world stands still: closes the window the game waits for (cancel, then confirm)");
  }

  // (Down for a tenth of a second, every 1.5 s: cancel, confirm, cancel, confirm, then cancel only.
  //   While a scene plays, the robot taps it)
  const double  since_still = now - runner.still_at - 2.0;
  const int     press       = runner.window ? static_cast <int> (since_still / 1.5) : 0;
  const bool    confirm     = runner.window && std::fmod (since_still, 1.5) < 0.1;

  runner.close = (press == 1 || press == 3) ? pad_a : pad_b;

  if (runner.step != step_e::play)
    SK_FAR_DebugTools_RobotPad (confirm ? runner.close : 0, 0.0f, 0.0f, 0.0f, 0.0f);

  switch (runner.step.load ())
  {
    case step_e::between:
      if (runner.scene >= runner.scenes.size () && (since > 12.0 || ! runner.ending))
        return EndAll ("All scenes done");

      if (runner.scene >= runner.scenes.size ())
        break;

      // (The save comes 4 s into the ending)
      if (since > (runner.ending ? 12.0 : 2.0))
      {
        runner.ending = false;
        Step (step_e::away);
      }
      break;

    // A level's scripts write into the world's memory what they have done as they are unloaded, and the
    //   new ones read it before FAR gets a frame in between.  (After one ride with the factory's lift,
    //     the next did without the handler that ends the watch over the priests, who fall out of the
    //       world during the ride: a joke ending.)  So the memory is refilled in another part of the
    //         story, where nothing of the scene's level is loaded.
    case step_e::away:
    {
      if (state.loading || since < 0.5)
        break;

      std::string label;

      const int phase  = SK_FAR_DebugTools_PhaseNumber (runner.scenes [runner.scene].index);
      const int detour = phase != SK_FAR_DebugTools_PhaseNumber (away_first) ? away_first : away_second;

      LimitTo (60.0f);

      if (const std::string error = SK_FAR_DebugTools_StartPhase (detour, label); ! error.empty ())
      {
        EndRun (false, error);
        break;
      }

      runner.is_away = true;
      Step (step_e::load);
    } break;

    case step_e::start:
    {
      scene_s& scene = runner.scenes [runner.scene];

      if (state.loading || since < 0.5)
        break;

      LimitTo (static_cast <float> (scene.runs [runner.run].rate));

      Protect ();

      runner.t0   = state.now;
      robot       = { };
      boss.id     = 0;
      boss.handle = 0;
      boss.others = 0.0;
      boss.tries  = 0;
      boss.hurts  = false;
      boss.spell  = 0.0;
      boss.taken  = 0;

      if (boss.on && runner.run == 0)
        SK_FAR_FightLog_Clear ();

      // (A game started without loading a save from the menu has the player at level 1)
      SK_FAR_DebugTools_QueueSaveImage (runner.image);
      SK_FAR_DebugTools_RefillWorld    (runner.world);

      if (const std::string error = SK_FAR_DebugTools_StartPhase (scene.index, scene.label); ! error.empty ())
        EndRun (false, error);
      else
        Step (step_e::load);
    } break;

    case step_e::load:
      if (state.loading)
        Step (step_e::settle);

      else if (since > 20.0)
        EndRun (false, "the game did not load the scene");
      break;

    case step_e::settle:
    {
      run_s& run = runner.scenes [runner.scene].runs [runner.run];

      if (state.loading)
      {
        if (since > 180.0)
          EndRun (false, "still loading after three minutes");

        break;
      }

      if (runner.is_away)
      {
        runner.is_away = false;
        Step (step_e::start);
        break;
      }

      // (The game resets the flag with a new scene)
      Protect ();

      if (boss.on)
        SK_FAR_FightLog_Run (run.rate);

      run.started    = true;
      run.begun      = state.now;
      run.from       = state.place;
      runner.place   = state.place;
      runner.passed  = 0;
      runner.control = 0.0;
      runner.trying  = 0.0;
      runner.moves   = state.moves;
      runner.moved   = now;

      SK_LOGi0 (L"Scene runner: scene %d (%hs) at %d FPS", runner.scenes [runner.scene].index, state.place.c_str (), run.rate);

      Step (step_e::play);
    } break;

    case step_e::play:
      Play (now, state);
      break;

    default:
      break;
  }
}

// FAR is unloading
void
SK_FAR_SceneRunner_Shutdown (void)
{
  std::scoped_lock lock (runner.lock);

  if (runner.step != step_e::idle)
    EndAll ("FAR was unloaded");
}

namespace
{
  std::string
  Status (void)
  {
    static const char* const steps [] = { "idle", "leaving the last scene", "starting", "waiting for the loading", "loading", "playing", "between runs" };

    const auto state = SK_FAR_EventTimeline_State ();

    std::string out = std::format ( "Scene {} of {}, run {}: {} for {:.0f} s, {}, {} parts passed, quiet for {:.0f} s\n",
                                      runner.scene + 1, runner.scenes.size (), runner.run + 1,
                                        steps [static_cast <int> (runner.step.load ())], Now () - runner.since, state.place, runner.passed,
                                          Now () - runner.moved );

    out += std::format ( "The player at {}, {}, goes for {} at {}\nWaits: {}\n", Text (robot.pos),
                           SK_FAR_Game_Player () != nullptr ? "in control" : "not in control", KindName (robot.aim.kind),
                             Text (robot.aim.pos), SK_FAR_EventTimeline_Waits () );

    if (runner.scene < runner.scenes.size () && runner.run < runner.scenes [runner.scene].runs.size ())
    {
      const auto& log = runner.scenes [runner.scene].runs [runner.run].robot;

      for ( size_t i = log.size () > 8 ? log.size () - 8 : 0 ; i < log.size () ; ++i )
        out += log [i] + "\n";
    }

    if (! runner.last.empty ())
      out += "Last: " + runner.last;

    return out;
  }

  // What the robot would see now
  std::string
  LookAround (void)
  {
    SK_FAR_DebugTools_RobotSees (&robot.pos.x, &robot.cam.x, &robot.look.x);
    Scan ();

    std::string out = std::format ("The player is at {}\n", Text (robot.pos));

    SK_FAR_ActionPrompt prompts [16];

    for ( int i = 0, n = SK_FAR_Input_ActionPrompts (prompts, 16) ; i < n ; ++i )
      out += std::format ("a prompt, kind {:x}, of {:x} at {}\n", prompts [i].kind, prompts [i].owner,
                            Text ({ prompts [i].pos [0], prompts [i].pos [1], prompts [i].pos [2] }));

    for ( const auto* v : { &robot.goals, &robot.people, &robot.zones, &robot.enemies } )
    {
      for ( const auto& a : *v )
        out += std::format ("{} {:08x} at {}, {:.1f} m\n", KindName (a.kind), a.id, Text (a.pos), Flat (a.pos, robot.pos));
    }

    return out;
  }

  // Everything the command line says; false if it makes no sense
  bool
  Parse (const std::vector <std::string>& words)
  {
    runner.scenes.clear ();
    runner.off   .clear ();

    runner.rates = { 60, 60, 120 };
    runner.parts = 1;
    runner.limit = 600.0;
    runner.quiet = 90.0;
    runner.watch = 0;
    runner.leave = 0.0;
    runner.hunt  = false;

    runner.uneven = 0;
    runner.hitches.clear ();
    runner.fields .clear ();

    boss = { };

    for ( size_t i = 1 ; i < words.size () ; ++i )
    {
      const std::string& w = words [i];

      if (w.starts_with ("rates:"))
      {
        runner.rates.clear ();

        for ( const auto& r : Split (w.substr (6), ',') )
        {
          if (const int fps = atoi (r.c_str ()); fps >= 5 && fps <= 1000)
            runner.rates.push_back (fps);
        }
      }

      else if (w.starts_with ("off:"))   runner.off   = Split (w.substr (4), ',');
      else if (w.starts_with ("parts:")) runner.parts = std::max (1,    atoi (w.c_str () + 6));
      else if (w.starts_with ("limit:")) runner.limit = std::max (10.0, atof (w.c_str () + 6));
      else if (w.starts_with ("uneven:"))
        runner.uneven = std::clamp (atoi (w.c_str () + 7), 0, 1000);

      // hitch:3.1:200 (200 ms, 3.1 s after the one to watch came)
      else if (w.starts_with ("hitch:"))
      {
        if (const auto what = Split (w.substr (6), ':'); what.size () == 2)
          runner.hitches.push_back ({ atof (what [0].c_str ()), std::clamp (atoi (what [1].c_str ()), 0, 5000) });
      }

      // fields:5f40,5ec4 (up to 8 values of the ones to watch, at these offsets, as hex in their .tsv)
      else if (w.starts_with ("fields:"))
      {
        for ( const auto& f : Split (w.substr (7), ',') )
        {
          if (const uint32_t at = strtoul (f.c_str (), nullptr, 16); at != 0 && at < 0x40000 && runner.fields.size () < 8)
            runner.fields.push_back (at);
        }
      }

      // watch:em0010:15
      else if (w.starts_with ("watch:em"))
      {
        const auto what = Split (w.substr (8), ':');

        if (! what.empty ())
          runner.watch = 0x20000 | strtoul (what [0].c_str (), nullptr, 16);

        if (what.size () > 1)
        {
          runner.hunt  = what [1] == "hit";
          runner.leave = atof (what [1].c_str ());
        }
      }

      // boss, boss:em3000, boss:120, boss:em3000:120
      else if (w == "boss" || w.starts_with ("boss:"))
      {
        boss.on      = true;
        runner.limit = 1200.0;

        for ( const auto& what : Split (w.substr (std::min <size_t> (5, w.size ())), ':') )
        {
          if (what.starts_with ("em"))
            boss.type  = 0x20000 | strtoul (what.c_str () + 2, nullptr, 16);
          else
            boss.watch = std::clamp (atof (what.c_str ()), 5.0, 1000.0);
        }
      }

      else if (w.starts_with ("quiet:")) runner.quiet = std::max (10.0, atof (w.c_str () + 6));
      else if (w.starts_with ("cut:"))   boss.cut     = std::max (0.0,  atof (w.c_str () + 4));
      else if (w == "nohit")            boss.never   = true;
      else if (w.starts_with ("quarters:")) boss.quarters = std::max (0, atoi (w.c_str () + 9));

      else if (isdigit (static_cast <unsigned char> (w [0])))
      {
        for ( const auto& n : Split (w, ',') )
        {
          scene_s scene;

          scene.index = atoi (n.c_str ());
          runner.scenes.push_back (std::move (scene));
        }
      }

      else
        return false;
    }

    for ( auto& s : runner.scenes )
    {
      for ( const int rate : runner.rates )
      {
        s.runs.emplace_back ();
        s.runs.back ().rate = rate;
      }
    }

    return ! (runner.scenes.empty () || runner.rates.empty ());
  }
} // namespace

// FAR.Debug scenes ...
std::string
SK_FAR_SceneRunner_Command (const std::string& args)
{
  const char* usage = "scenes run <n>[,<n>...] [rates:60,60,120] [off:routeends,sceneends,all] [parts:<n>] [limit:<s>] [quiet:<s>]"
                      " [watch:em<class>[:<s to leave it alone>|:hit] [uneven:<ms>] [hitch:<s>:<ms>] [fields:<offset>,...]]"
                      " [boss[:em<class>][:<s to watch it>] [cut:<s>] [nohit] [quarters:<n>]]"
                      " | scenes stop | scenes status | scenes look | scenes things [<m>] | scenes acts [all] | scenes way <x> <y> <z>"
                      " | scenes ray <x> <y> <z> <x> <y> <z>";

  const auto        words = Split (args, ' ');
  const std::string what  = words.empty () ? "status" : words [0];

  std::scoped_lock lock (runner.lock);

  const bool idle = runner.step == step_e::idle;

  if (what == "stop")
  {
    runner.stop = ! idle;
    return idle ? "No scene is run" : "Stopping";
  }

  // Everyone and everything around the player
  if (what == "things")
  {
    const float reach = words.size () > 1 ? static_cast <float> (atof (words [1].c_str ())) : 50.0f;

    if (idle)
      SK_FAR_DebugTools_RobotSees (&robot.pos.x, &robot.cam.x, &robot.look.x);

    const auto& g     = SK_FAR_Game_Globals ();
    const auto  flag  = [](const volatile auto* p) { return p != nullptr ? static_cast <uint32_t> (*p) : 0xFFFFFFFFu; };

    std::string out = std::format ( "The player is at {}, hacking: {}, time steps: {}; menu {:x}, pause phase {:x} step {:x}, cursor {:x}, "
                                    "world active {:x}, not loading {:x}, loading {:x}, shortcuts {:x}\n",
                                      Text (robot.pos), Hacking () ? "yes" : "no", SK_FAR_DebugTools_TimeSteps (), flag (game_state.pMenu),
                                      flag (g.pause_phase), flag (g.pause_step), flag (game_state.pCursorVisible), flag (game_state.pWorldActive),
                                      flag (game_state.pNotLoading), flag (game_state.pLoading), flag (game_state.pShortcuts) );

    Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
    {
      vec_s p;
      int   v [6] = { };

      Peek (obj + obj_pos, p);

      if (! (Flat (p, robot.pos) < reach))
        return;

      Peek (obj + obj_state,     v [0]);
      Peek (obj + obj_state + 4, v [1]);
      Peek (obj + obj_hp,        v [2]);
      Peek (obj + obj_hp + 4,    v [3]);
      Peek (obj + obj_flags,     v [4]);

      int level = 0;

      if ((id >> 16) == 2)
        Peek (obj + obj_alert, v [5]);

      if ((id >> 16) <= 2)
        Peek (obj + obj_level, level);

      out += std::format ( "{:08x} {:05x} {} at {}, {:.1f} m: state {:x}/{}, health {} of {}, flags {:x}, alert {}, level {}, object {:x}\n", handle, id, ClassOf (obj), Text (p),
                             Flat (p, robot.pos), v [0], v [1], v [2], v [3], static_cast <uint32_t> (v [4]), v [5], level, obj );
    });

    // (Too long for a console)
    const auto path = std::filesystem::path (SK_GetConfigPath ()) / L"logs" / L"far_things.txt";

    if (FILE* f = _wfsopen (path.c_str (), L"wb", _SH_DENYWR); f != nullptr)
    {
      fputs  (out.c_str (), f);
      fclose (f);
    }

    return std::format ("{} things: logs\\far_things.txt", std::count (out.begin (), out.end (), '\n') - 1);
  }

  // Every action of the level scripts that run, by script: what each waits for (a script whose actions
  //   all rest is left out, unless "acts all")
  if (what == "acts")
  {
    struct array_s { uintptr_t data, count;     };
    struct head_s  { uint32_t  id, flags, state; };

    const bool all_items = words.size () > 1 && words [1] == "all";
    const auto name      = [](uint32_t hash) { return hash == 0 ? std::string ("0") : SK_FAR_DebugTools_HashName (hash); };

    const uintptr_t list  = LevelScripts ();
    array_s         items = { };

    if (list == 0 || ! Peek (list, items) || items.count == 0 || items.count > 4096)
      return "No level scripts";

    std::vector <uintptr_t> item (items.count), acts;

    if (! PeekBytes (items.data, item.data (), item.size () * sizeof (uintptr_t)))
      return "The level scripts could not be read";

    std::string out = std::format ("The player is at {}; {} scripts\n", Text (robot.pos), item.size ());
    size_t      shown = 0;

    for ( size_t i = 0 ; i < item.size () ; ++i )
    {
      array_s a = { };

      if (! Peek (item [i] + 0x30, a) || a.count == 0 || a.count > 4096)
        continue;

      acts.resize (a.count);

      if (! PeekBytes (a.data, acts.data (), acts.size () * sizeof (uintptr_t)))
        continue;

      std::string text;
      bool        busy = false;

      for ( const uintptr_t act : acts )
      {
        head_s   h        = { };
        uint32_t raw [8]  = { };

        if (! Peek (act + 0x18, h))
          continue;

        PeekBytes (act + 0x70, raw, sizeof (raw));

        std::string type = ClassOf (act);

        if (type.starts_with (".?AV"))
          type = type.substr (4, type.find ('@') - 4);

        busy |= h.state != 0;
        text += std::format ("    {} {}: state {}, flags {:x}", type, name (h.id), name (h.state), h.flags);

        if (type == "HapGoalLocationAction")
        {
          vec_s p;
          if (Peek (act + 0x70, p))
            text += std::format (", at {} ({:.1f} m)", Text (p), Flat (p, robot.pos));
        }

        else if (type.starts_with ("Area"))
        {
          array_s   shapes = { };
          uintptr_t shape  = 0;
          vec_s     p;

          if (Peek (act + 0x90, shapes) && shapes.count > 0 && shapes.count < 64 && Peek (shapes.data, shape) && Peek (shape + 0x40, p))
            text += std::format (", {} shape(s), the first at {} ({:.1f} m)", shapes.count, Text (p), Flat (p, robot.pos));
        }

        else if (type == "ConditionBlock")
        {
          struct { uint32_t target, pad, event; } want = { };
          if (Peek (act + 0x80, want))
            text += std::format (", waits for {} of {}", name (want.event), name (want.target));
        }

        text += std::format ("  [+70: {:08x} {:08x} {:08x} {:08x} {:08x} {:08x} {:08x} {:08x}]\n",
                               raw [0], raw [1], raw [2], raw [3], raw [4], raw [5], raw [6], raw [7]);
      }

      if (busy || all_items)
      {
        out += std::format ("script {} @ {:x}\n", i, item [i]) + text;
        ++shown;
      }
    }

    // (Too long for a console)
    const auto path = std::filesystem::path (SK_GetConfigPath ()) / L"logs" / L"far_acts.txt";

    if (FILE* f = _wfsopen (path.c_str (), L"wb", _SH_DENYWR); f != nullptr)
    {
      fputs  (out.c_str (), f);
      fclose (f);
    }

    return std::format ("{} of {} scripts: logs\\far_acts.txt", shown, item.size ());
  }

  if (what == "look")
    return idle ? LookAround () : "Scenes are run (scenes status)";

  // What a ray meets, for each kind of thing
  if (what == "ray" && words.size () >= 7)
  {
    alignas (16) float p [8] = { 0, 0, 0, 1, 0, 0, 0, 1 };

    for ( int i = 0 ; i < 6 ; ++i )
      p [i < 3 ? i : i + 1] = static_cast <float> (atof (words [1 + i].c_str ()));

    std::string out;

    for ( uint32_t kind = 0 ; kind < 32 && RayFunction () != nullptr ; ++kind )
    {
      const uint32_t     filter [4] = { 0, 0xFFFFFFFF, 1u << kind, 0 };
      alignas (16) float hit [32]   = { };

      if (CastRay (RayFunction (), hit, p, p + 4, filter) == 0)
        continue;

      uint32_t raw [17] = { };
      memcpy (raw, hit, sizeof (raw));

      uintptr_t owner = 0;
      memcpy (&owner, raw + 10, 8);

      out += std::format ("kind {:x}: {} (surface {:.2f} {:.2f} {:.2f})", 1u << kind, Text ({ hit [0], hit [1], hit [2] }), hit [4], hit [5], hit [6]);

      for ( int i = 8 ; i < 17 ; ++i )
        out += std::format (" {:x}", raw [i]);

      out += " " + ClassOf (owner) + "\n";
    }

    return out.empty () ? "Nothing" : out;
  }

  // The way to a place from here
  if (what == "way" && words.size () >= 4)
  {
    if (! idle)
      return "Scenes are run (scenes status)";

    SK_FAR_DebugTools_RobotSees (&robot.pos.x, &robot.cam.x, &robot.look.x);

    way.bad.clear ();

    StartWay   ({ static_cast <float> (atof (words [1].c_str ())), static_cast <float> (atof (words [2].c_str ())),
                  static_cast <float> (atof (words [3].c_str ())) });
    LookForWay (3000.0);

    std::string out = std::format ( "From {}: {}, {} steps, {:.1f} m left, {} places, {} rays, {:.0f} ms\n", Text (robot.pos),
                                      way.state != way_s::found ? "not finished" : way.whole ? "found" : "not the whole way", way.path.size (),
                                        way.path.empty () ? -1.0f : Left (way.path.back ().pos), way.spots.size (), way.rays, way.secs * 1000.0 );

    for ( size_t i = 0 ; i < way.path.size () ; i += std::max <size_t> (1, way.path.size () / 25) )
      out += Text (way.path [i].pos) + (way.path [i].jump ? "j " : " ");

    return out;
  }

  if (what == "status")
    return ! idle ? Status () : runner.last.empty () ? usage : "No scene is run; last: " + runner.last;

  if (what != "run")
    return usage;

  if (! idle)
    return "Scenes are run already (scenes stop)";

  if (! Parse (words))
    return usage;

  if (LevelScripts () == 0)
    return "The level scripts' list was not found in this build of the game";

  std::string error;

  if (! CopySaves (error))
    return "Nothing is run: " + error;

  const auto fixes = [&](bool off)
  {
    bool all = true;

    for ( const auto& o : runner.off )
      all &= SK_FAR_FPSFixes_TestOff (o, off);

    return all;
  };

  if (! (fixes (true) && SK_FAR_DebugTools_Robot (true)))
  {
    fixes (false);

    return "Nothing is run: a test script is running (test stop), or off: names a fix that can not go off (routeends, sceneends can)";
  }

  runner.saved_fps          = __target_fps;
  runner.saved_invulnerable = SK_FAR_DebugTools_Invulnerable (! boss.on);
  runner.saved_health       = SK_FAR_DebugTools_KeepHealth   (  boss.on);
  runner.report             = std::filesystem::path (SK_GetConfigPath ()) / L"logs" / L"far_scene_runner.txt";
  runner.scene              = 0;
  runner.run                = 0;
  runner.stop               = false;

  runner.last.clear ();

  SK_FAR_Input_HoldPartnerPrompt (true);
  SK_FAR_EventTimeline_Force     (true);

  SYSTEMTIME t;
  GetLocalTime (&t);

  Write (std::format ( "\n######## {:04}-{:02}-{:02} {:02}:{:02}  scenes {}\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, args ));

  Write ( runner.world.empty () ? std::string ("No save was found: a run may find doors open and scripts done from the one before it\n")
                                : std::format ("Every run starts with the world and the player (level, chips, weapons) as {} has them\n", runner.slot) );

  Step (step_e::between);

  return std::format ( "{} scenes, {} runs each; the saves are copied to {}", runner.scenes.size (), runner.rates.size (),
                         SK_WideCharToUTF8 (runner.copy.wstring ()).c_str () );
}
