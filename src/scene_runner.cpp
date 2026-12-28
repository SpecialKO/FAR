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
#include <memory_resource>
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

  constexpr uint32_t state_goal    = 0xBBE63B84,  // An objective marker that is shown
                     state_mark    = Crc ("ICON_VISIBLE"), // ... a side quest's, or a shop's
                     state_wait    = Crc ("WAIT"),
                     state_outside = Crc ("OUTSIDE"),
                     event_hit     = Crc ("HIT"),
                     event_inside  = Crc ("INSIDE"),
                     event_mate    = Crc ("TB_HACKING_SUCCEED"),   // 9S has hacked 2B, who is with him
                     event_out     = Crc ("HITOUT"),
                     event_hacked  = Crc ("HACKED"),
                     event_check   = Crc ("ON_CHECK"),
                     event_talk    = Crc ("ON_TALK"),
                     event_opening = Crc ("R_OPENING");

  constexpr ptrdiff_t obj_pos   = 0x50,
                      obj_turn  = 0x60,          // how it is turned: a quaternion (x y z w)
                      obj_id    = 0x5B8,
                      obj_level = 0x594,         // the level an enemy was placed with, 0 for those a quest brings (see EnemyLevel)
                      obj_flags = 0x598,         // 80000h: a peaceful one
                      obj_name  = 0x66C,
                      obj_state = 0x670,         // ... and its step
                      obj_hp    = 0x858,
                      obj_alert = 0x5F40;

  // Where a run comes from: the park (phase 100h), or the factory's priests (200h) if it plays in 100h
  constexpr int       away_first = 48, away_second = 120;

  constexpr uint32_t  access_id = 0xF1000;         // an access point (Ba1000) ...
  constexpr uint32_t  guide_at  = 0xACCE5700;      // a place of a side quest the map does not show (Elsewhere)
  constexpr uint32_t  mail_at   = 0xACCE5600;      //   ... to read its mail there (Elsewhere)
  constexpr uint32_t  leave_at  = 0xACCE5800;      //   ... to leave the Bunker there (LeaveBunker)
  constexpr uint32_t  access_at = 0xACCE5500;      //   and the numbers of the places to use one from (AccessPoint)
  constexpr uint32_t  body_id   = 0x21080;         // an android's body that lies there
  constexpr uint32_t  unit_id   = 0x10010;         // a flight unit that stands there ...
  constexpr uint32_t  unit_at   = 0xF1147500;      //   and the numbers of the places to get into one from (FlightUnit)
  constexpr uint32_t  weak_id   = 0xCA101;         // something 9S hacks from where he stands ...
  constexpr uint32_t  lock_id   = 0xF0305;         //   ... a door that opens that way (Ba0305)
  constexpr uint32_t  weak_at   = 0xF1147400;      //   and the numbers of those (WeakPoint)
  constexpr uint32_t  chest_id  = 0xF0410;         // a chest (Ba0410); what is in it lies there as an item of its own
  constexpr uint32_t  ringed_id = 0x22002;         // the boss at the top of the tower in the Amusement Park, amid its arms
  constexpr uint32_t  core_id   = 0x31701;         // a part of the core of the Flooded City's giant (31700h): see ScanCharacters
  constexpr uint32_t  bridge_id = 0xF0100;         // a footbridge that hangs over its gap until it is shot down
  constexpr uintptr_t bridge_hp = 0xC6C;           //   its health
  constexpr uint32_t  train_id = 0xF0011;          // the Amusement Park's roller coaster
  constexpr uint32_t  pad_a = 0x1000, pad_b = 0x2000, pad_x = 0x4000, pad_rb = 0x0200, pad_lt = 0x10000, pad_rt = 0x20000;
  constexpr uint32_t  pad_up = 0x0001, pad_down = 0x0002, pad_left = 0x0004, pad_right = 0x0008, pad_start = 0x0010;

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
  enum class aim_e { none, goal, person, zone, enemy, quest };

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
    bool      ringed = false;                  // on the Bunker's ring: pos turns with it ...
    vec_s     local;                           // ... from this place of its own (ring_s)
    float     tall = 0.0f;                     // a zone: how far it reaches up and down from pos ...
    float     wide = 0.0f, deep = 0.0f;        // ... to the sides (a large one, else 0)
    bool      story = false;                   // ... and in the script of a marker that is shown
    bool      next  = false;                   // ... or the story goes on from it, without a marker
    float     inner = 0.0f;                    // ... and how far from pos one is in it whichever side it is on
    bool      hack  = false;                   // an enemy the story waits to see hacked, not dead
  };

  // A side quest's marker on the map (HapMultiMarkLocationAction)
  struct errand_s
  {
    enum what_e { offered = 3, objective = 4, report = 5 };

    // (Not a quest, but a trader it wants something from: see Traders)
    static constexpr uint32_t items = 0xF01, weapons = 0xF02, storage = 0xF03;

    uint32_t  id     = 0;
    uint32_t  quest  = 0;                      // its number as the game writes it: 120h is q120
    int       what   = 0;
    uint32_t  name   = 0;                      // who offers it, or waits for the report
    vec_s     pos;
    float     radius = 0.0f;                   // ... or how large the objective's circle is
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
    bool        skipped  = false;             // not run: none at the first rate got through
    std::string acts;                         // not finished: the scripts with a marker shown, at the end
    bool        walks    = false;             // the player could walk after it
    double      secs     = 0.0;
    double      begun    = 0.0;               // on the timeline's clock
    uint64_t    frames   = 0;
    std::string from, to, why, waits;
    vec_s       where;

    std::vector <SK_FAR_TimelineEvent> events;
    std::vector <std::string>          robot;
    std::vector <uint32_t>             goals;  // The objective markers in their order
    int                                puts = 0; // How often FAR put the player somewhere ...
    int                                marker_puts = 0; // ... by a marker (zones and the Bunker's corridor: as the robot's way goes)
    int                                lost = 0; // unaided: how often the robot found no way
    int                                taken = 0, done = 0, saved = 0; // side quests taken on and finished, and how often it saved the game
    int                                died = 0, points = 0; // how often the player died and the game brought them back, access points used
    std::set <uint32_t>                put_to;          // ... and to which markers
    std::vector <watched_s>            watched;
  };

  struct scene_s
  {
    int                 index = 0;
    std::string         label;
    int                 level = 0, foes = 0;    // the player's level in its runs (0: the save's), the enemies' highest
    std::vector <run_s> runs;

    // Which of the robot's saves each of its runs begins with (empty: none).  A run that goes on from a later one, or
    //   back to an earlier one, does so as a scene of its own: the next frame rate starts where the first did
    std::string         from, slot, image, world;

    // ... which of the first scene's runs it belongs to, how often that had died by then, and where not to go back to
    int                 branch = -1;
    int                 hard   = 0;
    std::unordered_set <std::string> poor;

    // Side quests to do, one after another, from a chapter the game's own Chapter Select begins (see Menus)
    struct
    {
      std::vector <uint32_t>             ids;             // as the game writes them: 120h is q120
      int                                chapter = -1;    // the entry's number in the game's list
      int                                who     = 0;     // 0 2B, 1 9S, 2 A2
      int                                level   = 0;     // the player's (0: as in the save)
      int                                money   = -1;
      std::vector <std::pair <int, int>> goods;           // what else is in the bag: item, how many
      bool                               story   = false; // on with the story while the map has nothing of them
    } quests;
  };

  enum class step_e { idle, away, start, load, settle, play, between, menus };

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
    int                       hides = 0;        // how many hides its weapons still lack for their next level
    int                       saved = 0;        // the part of the story its save is of (GoOnFrom)
    int                       uneven = 0;       // while one is there, each frame takes up to this much longer (ms)
    int                       save   = 0;       // the save slot the runs start with, 1-3 (0: the newest save)
    double                    still  = 0.0;     // the robot does nothing for so long at the start of each run (s)
    bool                      unaided = false;  // FAR never puts the player anywhere: the robot gets there itself, or not
    bool                      dodges  = true;   // ... and keeps out of the way of attacks (robot_dodge.cpp)
    bool                      fair    = false;  // ... from level 1, losing health, using what it finds to heal; dead is dead
    bool                      finale  = false;  // on into ending E, which deletes the saves (the runner puts them back)
    bool                      last_part = false; // ... it is there
    int                       errands = 0;      // ... and takes on so many side quests on its way
    bool                      keeps   = false;  // ... and saves the game in each part of the story, where that is possible
    std::string               from;             // the run goes on from a save the robot made (logs\\robot_saves): its name, "last"
    std::string               base;             // side quests from Chapter Select: the one they begin with, by a part of its name
    int                       bares  = 0;       // how often it died with nothing left to heal with
    std::unordered_set <std::string> poor;     // ... and in which parts of the story: none of their saves then
    std::map <int, std::unordered_set <std::string>> own; // the saves each of the first scene's runs made
    int                       hard   = 0;       // it went back to its last save to prepare better: how often it had died
    std::vector <std::pair <double, uint32_t>> presses; // ... but press a button then (s), as at a prompt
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
    std::string               stepped;          // ... and each one's length and height change, for the report
    bool                      pictured = false; // a picture was taken after 30 s of it
    uint64_t                  ticks    = 0;     // the game's time steps ...
    double                    still_at = 0.0;   // ... since when there were no more
    double                                  leveled = 0.0;     // when it last put a side quest's level back
    double                    dead_at  = 0.0;   // the player died then, and is not back yet
    vec_s                     fell;             // ... where: the body lies there, with the chips it wore
    bool                      lost     = false; // ... and is still to be fetched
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

  // How far the robot's decision got in the last frame, and what the pad did (in the trail: it stood still for 70 s
  //   on the way to the Copied City, and nothing in the log said why)
  int      came_to = 0, went_to = 0;
  float    pad_was [2] = { };
  uint32_t pad_with    = 0;

  // The spheres of the desert's boss: what each is at, and since when.  In state 8 it shoots two beams out of its
  //   sides, 2.0 s in and every 5.1 s from then on (65 hits in five fights): not beside it then
  std::map <uint32_t, std::pair <int, double>> spheres;

  bool
  BeamsNext (double now, uint32_t id)
  {
    const auto s = spheres.find (id);

    return s != spheres.end () && s->second.first == 8 && std::fmod (now - s->second.second + 3.8, 5.1) < 1.4;
  }

  struct robot_s
  {
    // Pushing a crate out of the way (BehaviorMovableBlock: the action button held, the stick at it)
    struct
    {
      uint32_t id    = 0;                  // the crate, 0: none
      double   since = 0.0, moved = 0.0;   // since when, and when it last moved
      vec_s    from, last, dir;            // where it stood, where it is, which way it is pushed
      bool     pull  = false;              // ... or pulled: the player walks backwards
    } push;

    std::vector <aim_s>         blocks;    // the crates there are ...
    std::map <uint32_t, double> crates;    // ... and those it has pushed: not again until then

    double   scanned = 0.0, pressed = 0.0, near_since = 0.0, blind = 0.0;
    double   blind_said = 0.0;             // the blind time it said it presses B in
    uint32_t text       = 0;               // a text over the whole screen: its state, 0 before the first one ...
    uint32_t text_was   = 0;               // ... and as last seen
    vec_s    halted;                       // unaided: where something was in its way ...
    double   halted_at  = 0.0;             // ... when last, and how often within 5 m of there
    int      halted_times = 0;
    double   forgave    = 0.0;             // unaided: when it forgot the leaps it had missed last
    double   lost_at    = 0.0;             // unaided: when it took a picture of where it finds no way last
    double   stuck_at = 0.0, side_until = 0.0, hold_until = 0.0, fight_at = 0.0;
    double   below    = 0.0;               // when its next place was last no higher than it can jump
    double   fight_since = 0.0;            // when it went for the enemy it aims at
    double   tried_at    = 0.0;            // when it last was after one, and how long it has been after each in all, from which health on
    std::unordered_map <uintptr_t, std::pair <double, int64_t>> spent;
    double   setup_at = 0.0;               // when the Bunker's settings with 9S began (see Robot)
    double   setup_tl = 0.0, setup_seen = 0.0; // the timeline's clock then, and when it last looked at the signals
    bool     setup_done = false;           // the script's SUICIDE_SETUP_DONE came: only B from then on

    // Side quests from Chapter Select: the map has had something of them, how often each came to nothing, and why it gave up
    bool        offered = false;
    int         left    = 0;
    std::string gave_up;

    std::map <uint32_t, std::vector <std::string>> states;  // ... the story's states with their names

    vec_s  found_to;                                        // where a search has found a whole way to
    double found_until = 0.0;                               //   and until when it goes on with that one
    vec_s  near_to;                                         // a goal close by that no way it knows leads to
    double near_until = 0.0;                                //   and until when that is so

    struct
    {
      vec_s     at;                                         // Emil's van in the City Ruins, for his side quest
      double    moved = 0.0, seen = 0.0;                    //   since when it stands there, and when it was seen last
    } van;

    struct
    {
      double since = 0.0;                                   // when the map had nothing of them any more
      double read  = 0.0;                                   // when it last read its mail there
      double there = 0.0;                                   // since when it is at a place of the guide
      vec_s  there_at;                                      // ... which one
      bool   on    = false;                                 // on its way to an access point, this one
      vec_s  mid;
      std::vector <std::pair <vec_s, double>> been;         // where it was already, and when
      std::unordered_map <uint32_t, double> stood; // ... and where it stood for which step of a quest, the guide's "first" places
      uint32_t guarded = 0;                                 // the guide's place it is at, since when, and when someone to fight was there
      double   since_  = 0.0, foes = 0.0;
      double   chests_at = 0.0;                             // when it last looked which chests are open, and those
      std::vector <vec_s> chests;
      bool   leaves  = false;                               // in the Bunker, on its way to the transport
      bool   mailed  = false;                               // there was a mail to read
      int    nth     = 0;                                   //   ... which one on the list it opens next
    } elsewhere;

    // On its way to another level of the Bunker, by one of its lifts (see Lift)
    struct
    {
      int    id     = -1;                  // the lift, -1: none
      double since  = 0.0;                 // when it set out for it ...
      double aboard = 0.0;                 // ... stood in it ...
      double moved  = 0.0;                 // ... and last went up or down in it
      double back   = 0.0;                 // out of it again until then: it did not go
      double not_before = 0.0;             // no lift until then
      float  out    = 0.0f;                // how far from the ring's middle it was
      bool   goes   = false;               // it has begun to go
      double leaves = 0.0;                 // there: when it began to walk out of it ...
      int    left   = 0;                   // ... and which it was
    } lift;

    float    stuck_dist = 0.0f;
    int      stuck = 0, fight_hp = 0;

    // An enemy behind a wall: the way around (the path search, as to a marker), not straight at it
    uintptr_t around    = 0;               // the enemy it walks around to
    double    sight_at  = 0.0;             // when it last looked whether a wall is between them
    uintptr_t bumped_by = 0;               // the enemy going straight at got stuck ...
    int       bumped    = 0;               // ... how often
    vec_s    pos, cam, look, hold;
    float    hold_yaw = 0.0f;
    bool     hold_far = false;             // put far off: held until the ground there is loaded ...
    double   hold_stood = 0.0;             // ... since when the player stands there
    aim_s    aim;
    uint64_t moves = 0;

    form_e   form       = form_e::foot;    // on foot, or the flight unit's form (see Form)
    float    mobile_yaw = 0.0f;            // the mobile form: the camera's turn the game reads both sticks against ...
    float    facing     = 0.0f;            // ... and where the unit faces, in both forms (a turn as mobile_yaw's) ...
    uintptr_t shot      = 0;               // ... and the enemy it aims at
    int32_t  view       = 0;               // the flight unit's view of the game (see FlightFires)
    int      foes       = 0;               // the highest level of the enemies in battle it saw
    int      raised     = 0;               // the level it had the player raised to
    double   lock_wrong  = 0.0, lock_free = -9.0; // holds someone it does not fight since, let go of them at
    double   lock_tap   = 0.0;             // when it last pressed LT for a lock-on

    // A leap on its way (see Leaps): from where to where, since when
    struct leap_s
    {
      vec_s  from, to;
      double begun = 0.0, still = 0.0;     // 0: none; since when its height stays the same: landed
      float  y     = 0.0f;
      vec_s  ladder;                       // down this ladder, by its top (its height 0: none) ...
      vec_s  back;                         // ... which did not take hold of it: a run at it from here ...
      double backs = 0.0, runs = 0.0;      // ... since when it goes back there, and since when it runs
      bool   steep = false;                // straight up first
      bool   dash  = false;                // higher than a leap goes: a dodge in the air at its top, over the edge ...
      double dashed = 0.0;                 // ... since when
      float  off   = 0.0f;                 // ... and how far towards the place it goes straight up
      bool   over  = false;                // over someone in its way: where it ends says nothing about the ground
      bool   hurl  = false;                // further than a leap goes: the Pod throws the player on at its top (see HurlHeight) ...
      double hurled = 0.0, off_hand = 0.0; // ... since when it holds on to the Pod, and since when no longer
      double waits  = 0.0;                 // since when it waits to come down first; -1: it did
    } leap;

    // A ladder it climbs: walks at it until the game has the player on it, then up to its end
    struct climb_s
    {
      vec_s  low, head;                    // the ladder's foot, and the floor past its top
      double begun = 0.0, on = 0.0, off = 0.0; // 0: none; since when on it; when off it again
      bool   down  = false;                // the other way: 'head' is where it wants to below
    } climb;

    // The ladders it was just up or down (their feet), and those it leaves alone until then
    std::vector <std::pair <vec_s, double>> ladders_used, ladders_off, ladders_shut; // ... and that did not take it from above

    std::map <uint32_t, double> circles_off;        // a side quest's circles it was all over, and until when it goes to its others

    std::vector <std::pair <vec_s, double>> legs;   // where it looked for a long way of which it found the first part

    vec_s               fooled = { };      // the machine 9S is to hack for q250, whose friends stand beside it
    std::vector <aim_s> grates;            // doors to open by hand that are shut (BehaviorDoor)
    std::vector <vec_s> hung;              // the footbridges that hang over their gaps
    std::vector <vec_s> rungs;             // pieces of ladders (see AddRungs)

    // The Amusement Park's roller coaster (see RideTrain)
    struct train_s
    {
      uintptr_t obj    = 0;
      vec_s     was;                       // where it was a moment ago, and how fast it goes
      double    was_at = 0.0;
      float     speed  = 0.0f;
      double    stood  = 0.0;              // it stands still since then
      vec_s     stands;                    // the player then, and how fast they go
      float     carried = 0.0f;
      bool      on     = false;            // the player is on it
      double    begun  = 0.0, leapt = 0.0, not_before = 0.0; // on the way to it, on to it
    } train;

    std::vector <std::pair <vec_s, double>> ends;  // where a way that was not the whole one ended, when: it looked anew from there
    vec_s  leg_to;                         // the far place it goes to leg by leg (see StartWay) ...
    float  leg_left = 0.0f;                // ... how far it was off when it last got a good deal nearer ...
    int    leg_bad  = 0;                   // ... and how many legs since then

    bool     gently = false;               // half the stick: the next place is where it leaps from
    bool     riding = false;               // in the flight unit in the open, its camera behind it, as on foot (Engels)
    float    swerve = 1.0f;                // which way it moves aside from a boss it does not walk to ...
    double   swerved = 0.0;                // ... since when

    // How well it aimed at the enemy it fights: into its log when it turns to another (see AimedSay)
    struct aimed_s
    {
      uintptr_t obj    = 0;
      vec_s     pos;
      int       frames = 0, on_it = 0, other = 0; // locked on it, on another one ...
      int       fixed  = 0;                // ... on none, in a 2D view (the camera doesn't turn to it)
      float     side   = 0.0f, up = 0.0f;  // the camera's angles off without a lock-on, summed up
      bool      unit   = false;            // ... or the flight unit's facing (its mobile form)
    } aimed;

    struct fired_s { int frames = 0, seen = 0, fired = 0; } flight, foot; // frames in the flight unit, and in a fight on foot: all, with an enemy on the screen, firing

    uint32_t goal    = 0;                  // the marker it was last after
    uint32_t blocked = 0;                  // a marker with something in the way: someone near may open it
    double   blocked_at = 0.0;             // ... since
    int      blocks_seen = 0;              // ... how often so far
    double   zoned      = 0.0;             // when it last got into a zone it went for
    double   fought     = 0.0;             // when it last went for an enemy
    uint32_t best_id    = 0;               // The marker it gets nearer to ...
    float    best_dist  = 0.0f;            // ... and the nearest it got
    float    best_near  = 0.0f;            // The nearest it got since it went for what it aims at ...
    double   rail_at    = 0.0;             // looked for another way along a rail
    double   ahead_at   = 0.0;             // looked whether the next steps of its way are still there ...
    double   anew_at    = 0.0;             // ... and they were not
    std::string gone;                      // which of them

    struct leapt_s { vec_s from, to; double at = 0.0; };
    std::vector <leapt_s> leapt;           // leaps it did in the last minute and a half
    int      dead_step  = -1;              // which press on the screens after a death
    double   landed     = 0.0;             // its last leap ended
    double   out_at     = 0.0;             // out of a hole: a jump that way
    vec_s    off_to;                       // off a ladder it walked into, once it is down: there
    bool     off_walk   = false;           // ... on foot
    std::vector <double> downs;            // when it was down one, lately
    double   into_at    = 0.0;             //   the last one of these
    std::map <uint32_t, int> no_ways;      // side quests it found no way for: how often
    vec_s    out_to;
    int      outs       = 0;
    double   core_at    = 0.0;             // in the mobile form in front of the giant's core last
    vec_s    cabin;                        // a lift it called and went into (0: none) ...
    float    cabin_y    = 0.0f;            // ... how high it was at the last look
    double   cabin_at   = 0.0;             // ... and when that changed last
    double   hall_at    = 0.0;             // when it was at that other lift's door last

    // A press over a conveyor belt (class f0104): how high its plate is, and how long it stays up and down
    struct press_s
    {
      vec_s  pos;                          // on the belt, under its middle
      float  y      = 0.0f, top  = 0.0f, low = 0.0f;
      double at     = 0.0,  fell = 0.0, rose = 0.0; // (it began to)
      double seen   = 0.0;                 // since when
      float  open   = 0.0f;                // seconds from when it begins to rise to when it comes down again
      int    goes   = 0;                   // -1 down, 1 up
    };

    std::map <uint32_t, press_s> presses;

    // Where the player stood in a line's zone and was not held to it: which line's, and there
    struct unheld_s { uintptr_t curve; vec_s at; float wide; };
    std::vector <unheld_s> unheld;

    // By the story's zones instead of a marker far above: when it was held to a line, and how near it has been to each
    double                         held_at = -99.0;
    std::pair <vec_s, double>      dived   = { { }, -99.0 };   // the last leap far down: where to, and when
    struct by_zone_s { float least, first; vec_s pos; float tall; };
    std::map <uint32_t, by_zone_s> by_zone;
    double                       press_said = 0.0;

    // Something came along a belt and it jumps over it: till when it holds the button, how often lately, and where
    double   belt_off = 0.0, belt_at = 0.0, belt_from = 0.0; // up a belt: not before, when it last did, and got nearer
    vec_s    belt_to;
    float    belt_best = 0.0f;
    double   belt_seen = -99.0;            // when it was on one last
    double   over_until = 0.0, over_first = 0.0;
    int      overs      = 0;
    vec_s    hall, hall_in;                // a lift's door without a cabin: where it is, which way in ...
    double   hall_since = 0.0;             // ... and since when it is there
    double   called_at = 0.0, called_from = 0.0; // stands at a lift's button and presses it: last, and since when
    std::set <uint32_t>         answered;  // who a talk opened with after the button ...
    std::map <uint32_t, std::set <uint64_t>> waits_for; // ... and what the scripts have waited for from each so far
    std::map <uint32_t, double> more;      // someone it has talked to who has more to say for the story: since when
    uint32_t chose_by = 0;                 // who asked it to choose between two last (and took the first answer) ...
    double   chose_when = -99.0;           // ... and when
    std::set <uint32_t> second;            // ... those whose first answer led back to the question: the second one, then
    std::map <uint32_t, int>    silent;    // ... and how often none did
    std::vector <double>        beyond;    // when it found no way to an enemy it wanted to fight
    std::map <uint32_t, double> rides;     // lifts it went to for a floor its way does not get to: not again until when
    std::vector <vec_s> no_lifts;          // ... those that never came

    // The credits (Credits): since when, and when the game had written the save it offers after them
    // The bucket of oil for its brother, as the small machine 9S's story begins with
    struct pail_s { double since = 0.0, at = 0.0, still = 0.0; int stage = -1; size_t leg = 0; } pail;

    double abed = 0.0;                     // 9S lies on a bed since when (SelfHack)
    double mate_at = -9.0;                 // when the story last waited for him to hack 2B beside him (MateHacks)

    // The flight unit's way through a place with walls (see AirWay)
    struct air_s
    {
      std::vector <vec_s> path;
      vec_s  goal, was;                     // looked for one to there; where it was at `moved`
      size_t at    = 0;
      double moved = 0.0, not_before = 0.0, held = 0.0;
      bool   on    = false, end = false;    // as near as it gets
      int    fails = 0;
    } air;

    struct credits_s { double at = 0.0, saved = 0.0; std::filesystem::file_time_type before = { }; bool done = false, over = false; } credits;
    double   up_at      = 0.0;             // up a ladder last ...
    vec_s    up_low, up_top;               // ... and its ends
    double   down_at    = 0.0;             // down a ladder last ...
    vec_s    down_to;                      // ... and where its foot was
    double   best_at    = 0.0;             // ... when it got a metre nearer last
    double   nearer_at  = 0.0;             // ... the same, whatever its way does
    double   goal_at    = 0.0;             // when it was last on its way to a marker
    size_t   way_at     = 0;               // ... how far along its way it was at the last look
    uint32_t put     = 0;                  // ... or nobody: FAR puts the player there

    // Put where there is no floor (the Bunker's marker far below its deck): the player falls into
    //   nothing, the game brings them back, and the robot put them there again and again
    std::pair <aim_e, uint32_t>           put_aim;          // what it was put to last, from where ...
    vec_s                                 put_from;
    double                                put_check = 0.0;  // ... until when a fall counts
    float                                 round     = 1.0f; // which way round a boss it backs off
    std::set <std::pair <aim_e, uint32_t>> fell;            // never put there again
    std::map <std::pair <aim_e, uint32_t>, int> pushed;     // times the game took the player back from a put
    uint32_t asked   = 0;                  // the last one the robot pressed the button at
    int      bumps   = 0;                  // ran into something on its way
    int      searches = 0;                 // ways looked for anew in a row, none of them whole
    bool     close   = false;              // as near as it gets
    bool     prompt  = false;              // the action button does something here
    bool     waits   = false;              // leaves the enemy that is watched alone

    std::vector <aim_s>                            goals, people, zones, enemies;
    std::vector <aim_s>                            items;                // to pick up (a fair run), the one it goes for, since when, and those done with
    uint32_t                                       item    = 0;
    double                                         item_at = 0.0;
    std::unordered_map <uint32_t, int>             item_times;              // how often it came back to one
    std::unordered_set <uint32_t>                  items_again;             // ... and what it tries once more, in the middle of a quest's place
    std::unordered_set <uint32_t>                  items_done;
    std::vector <vec_s>                            doors;   // that open by themselves
    std::vector <vec_s>                            heaps;   // broken machines and boxes that lie about: a blow clears them away
    int32_t                                        machine [3] = { };    // the one 9S walks about in: state, step, health
    vec_s                                          heap;    // the one in its way, struck at until then
    double                                         heap_until = 0.0;
    std::set <uint32_t>                            beds;    // "Do you want to take a break?", and on to the title screen

    uintptr_t                                      kaiju = 0; // the Flooded City's giant, for the rail cannon

    struct mover_s { vec_s pos; double at = 0.0, moved = 0.0; };

    std::unordered_map <uint32_t, mover_s>         movers;  // the side quests' places: where they were, and when they last moved
    vec_s                                          escort;  // who it looks after, and when it last saw them
    double                                         escort_at = -1e9;
    double                                         rides_at  = -1e9; // when it last wanted the transport to the Resistance Camp
    double ride_there   = 0.0;                 // since when it stands before that access point, and where its button may show
    vec_s  ride_spot;
    bool                                           ride_up   = false;      // ... and whether that is the way up to the Bunker
    double ride_fresh   = -1e9;                // when that was last looked up: in the Bunker the ring turns under the player
    vec_s                                          racer;                 // the one it runs a race against: where he was ...
    double                                         racer_at  = 0.0;       // ... when
    double                                         racer_on  = 0.0;       // ... and since when it is after it
    double                                         salved    = 0.0;       // took something to run faster
    float                                          raced     = 0.0f;      // ... and how far he has run
    double                                         race_at   = -1e9;  // in a race of a side quest then: past everything
    std::unordered_map <uint32_t, int>             escorts;                   // how often, by quest

    struct final_s { vec_s pos; float half [3][3] = { }; bool turn = false, round = false; }; // turn: the player is only turned round there

    std::vector <final_s>                          cage;    // ... where it ends once the player leaves all of these
    std::vector <final_s>                          finals;  // where the story ends for good: a joke ending's zones, boxes

    struct entered_s { double first = 0.0, last = 0.0; };

    std::unordered_map <uint32_t, entered_s>       entered; // the scripts' zones the player is in or was, since when and until when
    vec_s    hop_to;                       // over what is in the way
    aim_s    look_at;                      // no way found: a place it can get to, to look from there ...
    vec_s    beside, against;              // ... and the crate it is to push there, and does now
    std::pair <uint32_t, int> beside_side; // ... which, and which of its sides
    std::unordered_map <uint32_t, int> no_push; // ... those from which it can't, a bit each
    std::unordered_map <uint32_t, int> no_pull; // ... the same, to pull it towards itself ...
    std::unordered_map <uint32_t, int> pulls;   // ... and how often it did
    bool     beside_pull = false;
    bool     dashes      = false;          // next to nowhere to go: looks for leaps with a dash at their top too ...
    double   penned      = 0.0;            // ... since when
    bool     hurls       = false;          // no way to where the story goes: looks for leaps the Pod throws it on in, too ...
    double   hurls_at    = -1e9;           // ... since when
    double   dash_at     = -1e9;           // goes to the very place such a leap begins at since then ...
    double   dash_on     = 0.0;            // ... and stands there since then
    double   look_until = 0.0;
    bool     look_up    = false;           // ... a lift of the kind that only goes up
    double   healed     = 0.0;             // when it last used something to heal ...
    double   healed_seen = 0.0;            // ... when it last looked at its health, how much of it it had, and what it has to heal with
    float    share      = 1.0f;
    int      medicine   = 0;
    int      heals      = 0;               // ... how often, and the least health it had
    float    leap_low   = 0.0f;            // how deep the leap got ...
    vec_s    leap_deep;                    // ... and where that was
    float    leap_top   = 0.0f;            // ... and how high, and how often one never left the ground
    int      grounded   = 0;
    double   huge_said  = 0.0, arm_since = 0.0;
    vec_s    arm_at;                       // a huge boss' arm: where, and since when it has stood there
    float    least      = 1.0f;
    int      halts      = 0;               // how often something was in its way since it last got 5 m nearer to the marker ...
    float    halt_dist  = 1e9f;            // ... and how near it was then
    int      looks      = 0;
    std::vector <vec_s> been;              // ... and those it has been to for that
    aim_s    fallen;                       // a partner who lies there and waits for the player
    aim_s    body;                         // the player's own from before the last death
    double   body_at = 0.0;                // when it last pressed the button for that one
    int      body_tries = 0;
    struct transport_s { double first = 0.0, last = 0.0, read = 0.0; int times = 0; };
    std::map <uint32_t, transport_s> transports;   // markers on an access point: since when, and how often it took the transport there
    bool     lies = false;                 // ... on Engels, who has not moved yet
    std::map <std::pair <aim_e, uint32_t>, double> tried;  // led nowhere, until when
    std::set <uint32_t>                            reached; // markers it stood at, and nothing happened
    std::map <uint32_t, int>                       visits;  // ... and how often in this part of the story
    std::map <uint32_t, vec_s>                     carried; // markers on someone who walks, and where they were
    struct { vec_s at; double when = 0.0; int times = 0; } skips;   // where it went on to a later place of its way without getting on
    std::map <uint32_t, std::pair <double, float>> hangs;   // markers, when it looked at the ground below them, and how high to go for
    struct { uint32_t id = 0; float dist = 0.0f; int times = 0; double at = 0.0; } fruitless; // searches without a whole way to one, from how far
    struct { uint32_t id = 0; double at = -999.0; } whole_way;                                // the marker it last found a whole way to
    std::map <uint32_t, double>                    seen;    // when each marker was first shown
    std::map <std::pair <aim_e, uint32_t>, int>    failed; // ... since it did not get there, how many times
    double   talked  = 0.0;                // when it last pressed the button at someone
    double   talk_wait = 0.0;              // since when a talk's line waits for a button (TalkWaits)
    double   talk_whole = 0.0;             // since when its window shows one whole line
    double   lift_talk = -99.0;            // when someone beside a lift last talked to it
    bool     talk_told = false;            // ... said once a run

    // Side quests (see Errand): their markers that show, where everyone with a name is, and those it has
    //   taken on, finished, or left for a while, until when
    std::vector <errand_s>         errands;
    std::map <uint32_t, vec_s>     names;
    std::set <uint32_t>            taken, finished;
    std::map <uint32_t, double>    aside;

    struct
    {
      uint32_t quest  = 0;                 // the one it is at, 0: the story
      double   since  = 0.0, moved = 0.0;  // ... since when, and when it last got on
      uint32_t marks  = 0;                 // its markers then
      vec_s    mid;                        // its objective's circle: the enemies there are to be fought, battle or not,
      float    radius = 0.0f;              //   and what they drop is to be picked up (0: none)
      int      spot   = 0;                 // which place of the circle it goes to, or from which side to the one who offers it
      uint32_t mark   = 0;                 // the mark on the map it goes for
      int      lost   = 0;                 // how often it found no way ...
      int      talks  = 0;                 // ... or a talk changed nothing
      double   talked = 0.0;               // ... and when the last one ended
      bool     person = false;             // it goes to someone, not to an objective
      float    wide   = 0.0f;              // how long the way is that it knows to it, metres
    } errand;

    // Traders, by their marks on the map (0: items, 1: weapons, 2: Pod and chips), and what it does with its
    //   money (robot_gear.cpp)
    struct trader_s { uint32_t id = 0; int what = 0; vec_s pos; uint32_t name = 0; };
    std::vector <trader_s>         traders;

    struct
    {
      double      next  = 0.0;             // when it looks at what it has again
      double      since = 0.0;             // a shop opens, since when
      uint32_t    at    = 0;               // ... whose, by the mark
      int         had   = 0;               // ... and its money then
      int         items = -1;              // ... and its recovery items, at a trader of those
      bool        shop  = false;           // in it now
      std::map <uint32_t, double> closed;  // marks: not again, until when
      std::map <uint32_t, int>    shuts;   // ... how often the way there was shut
      uint32_t    whom  = 0;               // the trader it asked last ...
      double      stood = 0.0;             // ... since when it stood before them ...
      int         vain  = 0;               // ... and how often, without a shop that opened
    } gear;

    // Saving the game (see SaveGame)
    struct
    {
      int         step = 0;
      double      at   = 0.0, not_before = 0.0;
      int         tries = 0;
      double      no_point = 0.0;          // no access point can be used, until when (AccessPoint)
      double      meant    = 0.0;          // when it was last on its way to one
      bool        keep    = false;         // what it saved is to be kept
      bool        pointed = false;         // it saves at one ...
      vec_s       refused;                 // ... whose menu did not open last time
      int         shut = 0;                // how often in a row it did not
      vec_s       mid;                     // ... or goes to
      vec_s       point;                   // the one it is at ...
      std::vector <vec_s> points;          // ... and those it has used, or could not
      std::string place;                   // the part of the story it saved in last
      std::filesystem::file_time_type before;
    } save;

    vec_s    talk_at;                      // where it stood as it last pressed the button at someone
    std::map <uint32_t, int> walked;       // how often it was in a zone
    bool     calls      = false;           // the button would talk to the one it goes to
    bool     next_to    = false;           // the button would talk to the one beside them
    vec_s    other      = { };             //   who stands there

    bool     chooses    = false;           // a talk asks the player to choose
    int      questions  = 0;               // ... how often, in this talk
    int      choices    = 0;               // ... and between how many answers, the last time
    uint32_t answers    = 0;               // ... and the button it presses for that
    vec_s    stuck_pos;                    // where it was at stuck_at
    bool     held       = false;           // someone else began the talk it stands still for
    double   listens    = 0.0;             // it stands still for a talk it began, since when
    std::string heard_in;                  // ... in which part of the story
    uint32_t    again    = 0;              // the marker with a talk that changed nothing: back to it once this is over
    double      again_at = 0.0;
    double      text_at  = -1000.0;        // a text over the whole screen, the last time there was one
    std::set <uint32_t> read;              // the screens it has read
    double   talks_at   = 0.0;             // ... when its window was last there

    bool     digital    = false;           // on the platforms of a digital world
    double   digital_at = 0.0;             // when hack_player.cpp last played there

    struct walk_s { vec_s pos; double at = 0.0, since = 0.0; float along = 0.0f; };
    std::map <uint32_t, walk_s>                    walks;  // who is on their way somewhere
    std::map <uintptr_t, double>                   skip;  // enemies out of reach, until when
    std::map <uint32_t, std::pair <errand_s, double>> kept; // the marks on who gives a side quest, and when each was last on the map
    std::map <uintptr_t, std::pair <uint32_t, uint32_t>> owners;  // who is at that address: handle and type
    std::map <uintptr_t, int32_t>                  whole; // those nothing hurt: the health they had then
    std::map <uint32_t, double>                    used;  // things with a prompt, until when

    // Enemies it turned to again and again (Look): how often since when, and the nearest it got
    struct chase_s { int times = 0; double since = 0.0; float nearest = 1e9f; };
    std::map <uint32_t, chase_s>                   chases;

    // A place where new ones keep coming (Look): since when it fights there, how many it has met, and until
    //   when it goes on past them
    struct field_s { vec_s at; double since = 0.0, pass = 0.0; int items = 0; std::unordered_set <uint32_t> met; } field;

    std::unordered_map <uint32_t, double>          heeds; // when each enemy last had its eye on the player
    std::map <uint32_t, double>                    hacks; // the names of those the story waits to see hacked, when it last did
    std::set <uint32_t>                            checks; // the names of things the story waits to see used

    struct open_s { uint32_t name, id; vec_s pos; };
    std::vector <open_s>                           opens;  // ... and to see opened, each with the place its script names next
    std::vector <aim_s>                            gates;            // the machines' tower: plain doors that are shut, each with a place behind it (local)
    uint32_t                                       gate       = 0;   // ... the one it goes for ...
    aim_s                                          through;          // ... and the place behind it, once it is open
    double                                         through_until = 0.0;
    uint32_t                                       buried     = 0;   // the marker that lies under the ground
    std::vector <aim_s>                            books;            // the Tower's library: what A2 is to read there
    std::vector <aim_s>                            wrecks;           // its places to press B, ready for that (.local), and where to stand
    std::map <uint32_t, double>                    unlocks;          // doors a script waits to see opened (name -> last seen waiting)
    vec_s                                          last_one;         // ... and the last of its androids: the story goes on beside it
    bool                                           last_there = false;
    bool                                           resting  = false; // stands still till its health is back (Auto-Heal)
    double                                         spares   = -100.0; // the last time the scene wanted its enemies left alive
    double                                         rest_at  = 0.0, no_rest = 0.0, back_until = 0.0;
    float                                          rest_from = 0.0f;
    vec_s                                          back_to;
    int                                            backs    = 0;
    std::map <uint32_t, vec_s>                     in_air;           // markers in the air, and the ground below each
    double                                         seek_until = 0.0; // goes for the enemies that have not seen it too, until then
    vec_s                                          fight_for;        // ... for a side quest: those near there
    double                                         fight_till = 0.0;
    float                                          fight_tall = 12.0f; // ... as high or low as this
    std::map <uint32_t, std::pair <vec_s, bool>>   aloft;            // markers, and whether each hangs in the air
    std::vector <std::pair <vec_s, vec_s>>         panels;           // the tower's spikes, open to a hack: each, and where from
    std::vector <std::pair <vec_s, vec_s>>         keyed;            // ... and those that take a key first
    bool                                           unit = false;     // on a floor of one of the machines' units: its lift opens when the last enemy is gone
    double                                         cleared   = 0.0;  // when it last began to clear the place of one
    uint32_t                                       stand_for = 0;    // where it shoots at one that flies from: which one, ...
    double                                         stand_at  = 0.0;  // ... since when, ...
    bool                                           stands    = false; // ... whether there is a place, ...
    vec_s                                          stand;            // ... and where
    std::vector <vec_s>                            no_stands;        // where it could not hit it from
    uintptr_t                                      perch     = 0;    // the enemy on a ledge it shoots at from below
    double                                         stood     = 0.0;  // when it was not there yet, last
    double                                         known_bad = -1e9; // when it last could not walk a way it knew
    std::map <uint32_t, int>                       asks;             // how often it talked about each side quest ...
    std::map <uint32_t, double>                    asked_from;       // ... and since when
    std::map <uint32_t, std::vector <std::string>> asked_in;         // ... and what the story had of it (the quests it was asked to do)
    double                                         fit_at   = 0.0;   // it waited for a fit to pass (see Ill), last ...
    double                                         fit_from = 0.0;   // ... and since when
    bool                                           lame     = false; // ... in vain: no more leaps
    double                                         fit_now  = -100.0; // when the last one began, the first without a pause ...
    double                                         fit_1st  = -100.0;
    float                                          fit_was  = 0.0f;  // ... and what is left of it
    double                                         ladder_up = -100.0; // when it last got to the top of a ladder
    bool                                           slows_on  = false;      // in a race: the program's button is down, since when, or when it let go
    bool                                           slows_off = false;      // ... lets go of it
    double                                         slows_at  = 0.0;
    double                                         race_lost = 0.0;        // ... knows no way over places it has been at since
    int                                            scans_was = -1;         // what its Pod carried before the scanner
    double                                         scans_at  = 0.0;
    double                                         program_at = 0.0;   // when it last pressed the button of the Pod's program
  } robot;

  // The Bunker's ring (Bunker, f1200h), a wheel with its corridor's floor 46 m from its middle: as the
  //   player walks the corridor, the game turns the ring about its middle and she stays at its bottom.
  //     The level scripts' places there are the ring's own (the marker at (13.0 -44.5 -3.4), a place of
  //       the world 186 m below her, was 37 m round the ring)
  struct ring_s
  {
    uintptr_t obj  = 0;
    vec_s     mid;                                         // its middle, in the world
    float     q [4] = { 0.0f, 0.0f, 0.0f, 1.0f };          // its turn (x y z w)
    bool      on   = false;

    std::vector <float> shut, leads;                       // where doors across the corridor are locked, and where the story waits for
    bool                barred = false;                    //   the player in it (angles); no way round is free
  } ring;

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

  // 2B with the virus in her, on the way out of the Flooded City (third playthrough): she gets slower the longer it
  //   takes, and has to reach the place without others in the City Ruins.  There is no other body for her any more
  bool
  Ill (void)
  {
    return runner.unaided && (runner.place.starts_with ("50_CD_Submerge") || runner.place.starts_with ("50_10_CD"));
  }

  // Inside the machines' tower.  Its lower section lies at the same coordinates as the crater outside
  bool
  Tower (void)
  {
    return runner.unaided && runner.place.find ("_CD_Tower_") != std::string::npos;
  }

  // Inside that tower's lift shaft, between its doors and the lift's round floor
  bool
  InShaft (void)
  {
    return Tower () && std::hypot (robot.pos.x - 168.6f, robot.pos.z - 352.0f) < 6.0f && robot.pos.y > -72.0f && robot.pos.y < -50.0f;
  }

  // Since the Bunker's fall there is no other body for anyone: GAME OVER.  (A2 at the desert's boss)
  bool
  LastBody (void)
  {
    return runner.unaided && runner.place.find ("_CD") != std::string::npos && atoi (runner.place.c_str ()) >= 50;
  }

  // The seconds left of the fit she has then, 20 of every 30: she staggers on, and does not jump
  float
  Fit (void)
  {
    float      left   = 0.0f;
    const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

    return Ill () && player != 0 && Peek (player + 0x16EDC, left) ? std::max (left, 0.0f) : 0.0f;
  }

  // Stands still for it to pass, before a jump.  (She walked off the end of the pipe above the City Ruins' crater
  //   instead, 41 m down)
  bool
  WaitsOut (double now)
  {
    // (One begins every 30 s: not right before the next either.  It came in the middle of a leap)
    if (robot.lame || ! Ill () || (Fit () <= 0.0f && ! (now - robot.fit_now > 26.0 && now - robot.fit_now < 31.5)))
      return false;

    if (now - robot.fit_at > 1.0)
      robot.fit_from = now;

    robot.fit_at = now;

    if (now - robot.fit_from > 45.0)
    {
      robot.lame = true;
      return false;
    }

    robot.gently   = true;
    robot.stuck_at = 0.0;
    robot.best_at  = runner.moved = now;

    return true;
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

    if (log.size () < (runner.unaided ? 4000u : 250u))
      log.push_back (std::format ("{:7.1f} s  {}", Now () - runner.since, line));

    // (A run through many scenes is long: as it goes)
    if (runner.unaided)
      SK_LOGi0 (L"Robot: %hs", line.c_str ());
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
    bool  leap = false;                    // with a double jump and a glide (see Leaps)
    int   climb = -1;                      // up a ladder: which (way.ladders)
  };

  // A ladder of the level scripts (LadderPointAction): the game takes the player on it when they walk at it,
  //   in the air too, and the stick goes up and down it (exe+47eb20, exe+4dc990)
  struct ladder_s
  {
    vec_s low, top;
    float reach = 0.0f;                    // how near the player has to be (+114h)
  };

  // One end of a ladder: a place on something, or in the world (exe+388f10)
  bool
  LadderEnd (uintptr_t node, float* out)
  {
    using on_pfn    = uintptr_t (*)(uintptr_t, uint32_t);
    using place_pfn = bool      (*)(uintptr_t, float*, uint32_t, uintptr_t);

    __try
    {
      const auto* p    = reinterpret_cast <const float*>     (node);
      const auto  owns = *reinterpret_cast <const uintptr_t*> (node + 0x20),
                  has  = *reinterpret_cast <const uintptr_t*> (node + 0x28);

      out [0] = p [0]; out [1] = p [1]; out [2] = p [2];

      if (has == 0)
        return true;

      const uintptr_t on = (*reinterpret_cast <on_pfn* const*> (has)) [7] (has, *reinterpret_cast <const uint32_t*> (node + 0x30));

      if (on == 0 || owns == 0)
        return true;

      alignas (16) float t [16] = { };

      if ((*reinterpret_cast <place_pfn* const*> (owns)) [5] (owns, t, *reinterpret_cast <const uint32_t*> (node + 0x38), on))
      {
        for ( int i = 0 ; i < 3 ; ++i )
          out [i] = p [0] * t [i] + p [1] * t [4 + i] + p [2] * t [8 + i] + t [12 + i];
      }

      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
  }

  std::vector <ladder_s> ladders;            // the ones there now (see ScanLevelScripts, AddRungs)

  // Invisible walls, 6 m of one at a time: where the robot ran against it, which way, how often.  By 8 m of
  //   the map, each in the squares around it too
  struct wall_s  { vec_s at; float x = 0.0f, z = 0.0f; int n = 1; float wide = 3.5f, off = 0.5f; };
  using  walls_s = std::unordered_map <uint64_t, std::vector <wall_s>>;

  // A line the game holds the player to in the view of a camera on a path, and the zone it does so in
  using box_s = robot_s::final_s;

  struct lane_s
  {
    uint32_t            id    = 0;
    uintptr_t           curve = 0;
    std::vector <vec_s> points;
    std::vector <box_s> boxes;
    std::vector <box_s> loose;             // Where that camera holds nobody, within those
  };

  // What the searches know is hundreds of thousands of small pieces.  On the heap the game uses, with another thread
  //   busy on it, to let go of them took up to 77 s, and the game stood still for as long
  std::pmr::synchronized_pool_resource& search_pool = *new std::pmr::synchronized_pool_resource;

  struct way_s
  {
    enum state_e { none, looking, found } state = none;

    vec_s                                 to;
    bool                                  whole = false;  // all the way, else as near as it gets
    std::vector <spot_s>                  path;
    size_t                                at    = 0;

    std::vector <spot_s>                  spots;
    std::pmr::unordered_map
      <uint64_t, int>                     cells { &search_pool };
    std::unordered_map <uint64_t, int>    bad;            // where the robot got stuck, and how often
    walls_s                               walls;          // ... and where along a whole wall that rays do not see
    std::vector <std::pair <vec_s, vec_s>> missed;        // leaps it missed, from where to where
    std::priority_queue <std::pair <float, int>, std::vector <std::pair <float, int>>, std::greater <>>
                                          open;
    std::vector <ladder_s>                ladders;
    int                                   nearest = 0;
    uint64_t                              rays    = 0;
    double                                secs    = 0.0;
    double                                begun   = 0.0;
    size_t                                most    = 40000; // places to look at
    bool                                  grounded = false; // no leaps: from one crate to the other over the Resistance Camp's store room it got in where it did not get out
    bool                                  leg     = false; // a long way: only its first part, a good deal nearer ...
    size_t                                leg_from = 12000; // ... after looking at this many places
    float                                 drop    = 30.0f; // how deep it leaps down
    float                                 far_off = 0.0f;  // how far it was at the start
    bool                                  someone = false; // to someone who stands there
    bool                                  exact   = false; // to a place it has stood at, not to a mark that may hang in the air
    float                                 wide = 0.0f, deep_ = 0.0f, tall = 0.0f, mid = 0.0f; // into a large zone (aim_s)

    std::vector <spot_s>                  rest;           // back to a way known already: what comes after ...
    vec_s                                 goal;           // ... and where that goes
    bool                                  back    = false;
    bool                                  rest_leg = false; // ... and whether that is only the first part of a long way
    int                                   kind    = 0;     // to what (aim_e)

    // Seen from the side: the player hardly gets nearer to the camera or away from it, only where the game's
    //   own path turns.  (The prologue factory's second area: against the next flight of stairs, behind the
    //     one it was on)
    bool                                  side    = false;
    float                                 deep [2] = { };  // which way the camera looks
    float                                 line [2] = { };  // which way the line goes that the player is held to
    std::vector <vec_s>                   rail;            // ... and all of it
    std::vector <std::vector <vec_s>>     rails;           // ... and the others it knows
    std::pmr::unordered_map
      <uint64_t, float>                   rail_off { &search_pool }; // ... and how far beside it places are
    std::vector <lane_s>                  lanes;           // instead of those three: the scripts' own, and where each counts
    std::pmr::unordered_map
      <uint64_t, std::pair <int, float>>  lane_at { &search_pool };  // ... which holds the player at places, and how far beside it they are
  };

  // (This and the ground below are never freed: Windows takes them back at once as the game closes.  One by one it took 80 s
  //   after hours of play, with the window gone)
  way_s& way = *new way_s;

  // The way it was on to a marker, set aside for an enemy or something on the ground
  struct kept_way_s
  {
    vec_s                  to;
    std::vector <spot_s>   path;
    std::vector <ladder_s> ladders;
    bool                   whole = false, leg = false;
    double                 at    = 0.0;
  } kept_way;

  std::atomic <double> side_at = 0.0;      // when the game last said so
  std::atomic <float>  rail_x  = 0.0f, rail_z = 0.0f; // ... and which way the player can go

  // Unaided: what the way searches found out about the ground, for the next one.  (Each looks at the whole of
  //   the prologue's factory, 20 s of rays, and began anew after every fight on the way.)  On a grid that
  //     stays, moved by a third of a metre after a search that found no way
  struct ground_s
  {
    struct step_s { vec_s pos; float cost = 0.0f; uint8_t state = 0; bool jump = false; };  // state: 0 no, 1 yes, 2 not looked at closely
    struct land_s { vec_s pos; float d = 0.0f, h = 0.0f; int8_t clear = -1; bool steep = false, dash = false, hurl = false; }; // clear: -1 not looked at
    struct leap_s { std::pmr::vector <land_s> lands { &search_pool }; float seen = 0.0f; };

    std::pmr::unordered_map <uint64_t, step_s> steps { &search_pool };
    std::pmr::unordered_map <uint64_t, leap_s> leaps { &search_pool };
    double                                begun = 0.0;
    int                                   shift = 0;
    float                                 drop  = 30.0f;  // how deep it looked for places to leap down to
    float                                 abyss = -1e9f; // a floor below which the player fell and came back hurt

    double                                fresh = 0.0;    // when it last looked anew at what was none

    void clear (double now) { steps.clear (); leaps.clear (); begun = fresh = now; }

    // What was no step or no leap may be one by now (the game loads the world as the player goes, doors open).  What
    //   was one mostly still is: Changed () looks again at those it walks.  (It all went every three minutes, and
    //     across the City Ruins each search began anew: 15 s on the spot)
    void
    refresh (double now)
    {
      std::erase_if (steps, [](const auto& s) { return s.second.state == 0; });
      std::erase_if (leaps, [](const auto& l) { return l.second.lands.empty (); });

      for ( auto& l : leaps )
        for ( auto& a : l.second.lands )
          if (a.clear == 0)
            a.clear = -1;

      fresh = now;
    }

    // What it knew of the places so near to one
    void
    forget (const vec_s& p, float within)
    {
      const auto close = [&](uint64_t k)
      {
        const float off = static_cast <float> (k & 3) * 0.33f;
        const float x   = static_cast <float> (static_cast <int64_t> ((k >> 41) & 0xFFFFF) - 0x80000) + off;
        const float z   = static_cast <float> (static_cast <int64_t> ((k >> 21) & 0xFFFFF) - 0x80000) + off;

        return std::hypot (x - p.x, z - p.z) < within;
      };

      std::erase_if (steps, [&](const auto& s) { return close (s.first); });
      std::erase_if (leaps, [&](const auto& l) { return close (l.first); });
    }

    float grid (float v) const
    {
      const float off = static_cast <float> (shift) * 0.33f;

      return std::floor (v - off) + off + 0.5f;
    }

    uint64_t key (const vec_s& p, int dir) const
    {
      const float off  = static_cast <float> (shift) * 0.33f;
      const auto  part = [](float v, uint64_t mask) { return static_cast <uint64_t> (static_cast <int64_t> (std::floor (v)) + 0x80000) & mask; };

      return (part (p.x - off, 0xFFFFF) << 41) | (part (p.z - off, 0xFFFFF) << 21) | (part (p.y * 10.0f + 0.5f, 0x7FFF) << 6) |
              (static_cast <uint64_t> (dir) << 2) | static_cast <uint64_t> (shift);
    }
  };

  ground_s& ground = *new ground_s;

  // What a ray stops at: 1: what stops the player, 2: enemies (a wall of theirs keeps them out of the
  //   prologue factory's lift), 4: shots
  uint32_t ray_kinds = 7;
  uint32_t ray_surface = 0;                // what the last one met is made of: low byte 3: a wall no one sees
  bool     ray_air     = false;            // a jump's

  // Where the partner is: the player walks past 9S, no wall to a way.  (On the deck of Pascal's village, between
  //   9S, two machines and a hut: no way out, for minutes)
  struct partner_s { vec_s at; double seen = -9.0; } partner;

  // ... and the enemies about, asleep or not: they do not stay there.  (In a corridor below the abandoned factory one
  //   sleeps, the player held to a line: the robot took it for the end of the way)
  std::vector <vec_s> bodies;

  // ... and pieces of conveyor belts: what lies on one moves on, and is jumped over (Walk)
  struct belt_s { vec_s at, v; };          // (v: how fast it goes)
  std::vector <belt_s> belts;

  bool OnBelt (vec_s& v);

  const std::vector <uint32_t>& Sole (void);
  aim_s QuestHack (double now, const vec_s& place, float circle);
  aim_s GuideIn (double now, uint32_t quest, const vec_s& middle, float circle, bool stops = false);
  bool  InStore (bool inside);
  bool  Asked (uint32_t quest);
  bool  FindCrate (double now);
  bool  FindGate  (double now);
  bool  KnownPlace (const vec_s& p);
  bool GuideDone (double now, uint32_t quest, const vec_s& middle, float circle);

  // One of the quests asked for has nothing in the story yet, and where it begins is known
  bool GuideStarts (void);
  bool                belt_loads = false;  // seen all the same, for that
  vec_s    leap_hit;                       // what was in the way of the last one that is not clear (LeapClear)

  // A wall no one sees that holds only who walks (200h): along an edge, a jump goes through it.  (The Forest
  //   Castle's broken bridge has one at each end, the only way to the king's chamber)
  bool
  EdgeGuard (uint32_t surface)
  {
    return (surface & 0xFF) == 3 && (surface & 0x200) != 0;
  }

  bool
  UnseenWall (uint32_t surface)
  {
    return (surface & 0xFF) == 3;
  }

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
    const uint32_t filter [4] = { 0, 0xF, ray_kinds, 0 };

    alignas (16) float       from [4] = { a.x, a.y, a.z, 1.0f };
    alignas (16) const float to   [4] = { b.x, b.y, b.z, 1.0f };
    alignas (16) float       out  [32] = { };

    for ( int n = 0 ; ; ++n )
    {
      way.rays++;

      if (CastRay (RayFunction (), out, from, to, filter) == 0)
        return false;

      uint32_t body = 0;

      memcpy (&body, out + 14, 4);

      // (The plate of a press at work: a moment later it is up.  The way over the belt ended under it)
      if (n < 4 && runner.unaided && std::any_of (robot.presses.begin (), robot.presses.end (), [&](const auto& e)
            {
              const auto& p = e.second;
              return (p.fell != 0.0 || p.rose != 0.0) && Now () - p.at < 3.0 && std::abs (out [0] - p.pos.x) < 2.6f && std::abs (out [2] - p.pos.z) < 2.6f && out [1] > p.pos.y + 0.3f && out [1] < p.top + 1.5f;
            }))
      {
        const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z, len = std::sqrt (dx * dx + dy * dy + dz * dz);
        const float done = std::hypot (out [0] - a.x, out [1] - a.y, out [2] - a.z) + 0.03f;

        if (done >= len)
          return false;

        from [0] = a.x + dx / len * done;
        from [1] = a.y + dy / len * done;
        from [2] = a.z + dz / len * done;
        continue;
      }

      // (What a belt carries: not there any more when the player is)
      if (n < 4 && runner.unaided && body == 0x300003F && ! belt_loads && std::any_of (belts.begin (), belts.end (), [&](const belt_s& l)
            { return std::abs (out [0] - l.at.x) < 8.0f && std::abs (out [2] - l.at.z) < 8.0f && out [1] > l.at.y + 0.15f && out [1] < l.at.y + 1.6f; }))
      {
        const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z, len = std::sqrt (dx * dx + dy * dy + dz * dz);
        const float done = std::hypot (out [0] - a.x, out [1] - a.y, out [2] - a.z) + 0.03f;

        if (done >= len)
          return false;

        from [0] = a.x + dx / len * done;
        from [1] = a.y + dy / len * done;
        from [2] = a.z + dz / len * done;
        continue;
      }

      if (n < 4 && body == 0x100003F)
      {
        // (Someone's, or grass and soil, as in Pascal's village: those under the feet stay)
        const auto of = [&](const vec_s& at, float wide, float high)
                        { return std::hypot (out [0] - at.x, out [2] - at.z) < wide && out [1] > at.y - 0.4f && out [1] < at.y + high && (out [1] - at.y > 0.3f || std::abs (out [5]) < 0.5f); };

        if ((Now () - partner.seen < 1.0 && of (partner.at, 0.8f, 2.2f)) ||
            (runner.unaided && std::any_of (bodies.begin (), bodies.end (), [&](const vec_s& at) { return of (at, 1.2f, 3.5f); })))
        {
          const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z, len = std::sqrt (dx * dx + dy * dy + dz * dz);
          const float done = std::hypot (out [0] - a.x, out [1] - a.y, out [2] - a.z) + 0.03f;

          if (done >= len)
            return false;

          from [0] = a.x + dx / len * done;
          from [1] = a.y + dy / len * done;
          from [2] = a.z + dz / len * done;
          continue;
        }
      }

      if (ray_kinds != 1)
        break;

      // (A wall no one sees, surface 3, stops the player only from the side it looks to: on the bridge
      //   before Engels the way goes on through one, and not back)
      const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z, len = std::sqrt (dx * dx + dy * dy + dz * dz);
      uint32_t    surface = 0;

      memcpy (&surface, out + 14, 4);

      if (! UnseenWall (surface) || n == 4 || (! (ray_air && EdgeGuard (surface)) && dx * out [4] + dy * out [5] + dz * out [6] <= 0.05f * len))
        break;

      const float done = std::hypot (out [0] - a.x, out [1] - a.y, out [2] - a.z) + 0.03f;

      if (done >= len)
        return false;

      from [0] = a.x + dx / len * done;
      from [1] = a.y + dy / len * done;
      from [2] = a.z + dz / len * done;
    }

    if (hit    != nullptr) *hit    = { out [0], out [1], out [2] };
    if (normal != nullptr) *normal = { out [4], out [5], out [6] };

    memcpy (&ray_surface, out + 14, 4);

    // (A floor that is stored upside down is one all the same, seen from above: half of the pieces of the broken
    //   stairs round the silo below the abandoned factory, those at the gap to jump over among them.  The bottom of
    //     something solid looks the same from within: then the inside of its top is right above)
    if (normal != nullptr && runner.unaided && normal->y < -0.6f && a.y - b.y > 4.0f * Flat (a, b) && ! UnseenWall (ray_surface))
    {
      alignas (16) const float low [4] = { out [0], out [1] + 0.05f, out [2], 1.0f }, high [4] = { out [0], out [1] + 12.0f, out [2], 1.0f };
      alignas (16) float       up [32] = { };

      way.rays++;

      if (CastRay (RayFunction (), up, low, high, filter) == 0 || up [5] < 0.1f)
        *normal = { -normal->x, -normal->y, -normal->z };
    }

    return true;
  }

  // The level an enemy has, as the game shows it over its health.  (Its own answer to that, slot 2B0h of its class,
  //   exe+426080: one read, at +28030h.  The level it was placed with is 0 for those a side quest brings: at the
  //     City Ruins' parade the robot did not know that they were 17 levels above it)
  int
  EnemyLevel (uintptr_t obj)
  {
    uintptr_t table = 0, get = 0;
    uint8_t   code [7] = { };
    int32_t   level = 0, at = 0;

    if (Peek (obj, table) && Peek (table + 0x2B0, get) && Peek (get, code) && code [0] == 0x8B && code [1] == 0x81 && code [6] == 0xC3)
    {
      memcpy (&at, code + 2, sizeof (at));

      if (Peek (obj + at, level) && level > 0 && level < 200)
        return level;
    }

    return Peek (obj + obj_level, level) && level > 0 && level < 200 ? level : 0;
  }

  // Whether a place is right behind a wall no one sees, and not on the way out through it: on a railing, no
  //   room for the player.  (The prologue factory's first yard: the way led along one, the robot beside it)
  bool
  Behind (const vec_s& p, float ux, float uz)
  {
    for ( const auto [sx, sz] : { std::pair { 0.45f, 0.0f }, { -0.45f, 0.0f }, { 0.0f, 0.45f }, { 0.0f, -0.45f } } )
    {
      vec_s normal;

      if (Ray ({ p.x + sx, p.y + 0.9f, p.z + sz }, { p.x, p.y + 0.9f, p.z }, nullptr, &normal) && UnseenWall (ray_surface) && normal.x * ux + normal.z * uz < 0.7f)
        return true;
    }

    return false;
  }

  // Walls it saw, wherever it stood: the game has no gates and walls of the areas it has not loaded, and which
  //   those are does not go by how far they are.  (The Amusement Park's gate: seen shut from 105 m off, open
  //     from 75 m, and the robot went to and fro between the two places for ten minutes)
  struct seen_wall_s { vec_s at, out; };

  std::unordered_map <uint64_t, std::vector <seen_wall_s>> seen_walls;

  uint64_t
  SeenCell (float x, float z)
  {
    return static_cast <uint64_t> (static_cast <uint32_t> (static_cast <int> (std::floor (x)))) << 32 | static_cast <uint32_t> (static_cast <int> (std::floor (z)));
  }

  void
  SeeWall (const vec_s& at, const vec_s& out)
  {
    if (std::abs (out.y) > 0.5f || EdgeGuard (ray_surface))
      return;

    auto& all = seen_walls [SeenCell (at.x, at.z)];

    if (all.size () < 24 && std::none_of (all.begin (), all.end (), [&](const seen_wall_s& w)
        { return Flat (w.at, at) < 0.4f && std::abs (w.at.y - at.y) < 0.7f && w.out.x * out.x + w.out.z * out.z > 0.7f; }))
      all.push_back ({ at, out });
  }

  // Steps of a way that were none any more once it was near them (Changed): not planned again from far off
  std::vector <std::pair <vec_s, vec_s>> gone_steps;

  bool
  GoneStep (const vec_s& a, const vec_s& b)
  {
    if (gone_steps.empty () || Flat (a, robot.pos) < 25.0f)
      return false;

    const float dx = b.x - a.x, dz = b.z - a.z, d = std::hypot (dx, dz);

    return d > 0.1f && std::any_of (gone_steps.begin (), gone_steps.end (), [&](const auto& g)
    {
      const float gx = g.second.x - g.first.x, gz = g.second.z - g.first.z, gd = std::hypot (gx, gz);

      return Flat (g.first, a) < 1.6f && std::abs (g.first.y - a.y) < 1.5f && std::abs (g.second.y - b.y) < 1.5f && (gx * dx + gz * dz) > 0.6f * gd * d;
    });
  }

  // Whether one of them is on the way from one place to another, that far above it.  (Near the player what is
  //   there now counts: gates open)
  bool
  SeenWall (const vec_s& a, const vec_s& b, float low, float high)
  {
    if (GoneStep (a, b))
      return true;

    if (seen_walls.empty () || Flat (a, robot.pos) < 40.0f)
      return false;

    const float dx  = b.x - a.x, dz = b.z - a.z, d = std::hypot (dx, dz);
    const int   n   = static_cast <int> (d) + 1;
    uint64_t    was = 0;

    if (d < 0.1f)
      return false;

    for ( int i = 0 ; i <= n * 2 ; ++i )
    {
      const float    t    = static_cast <float> (i) / static_cast <float> (n * 2);
      const uint64_t cell = SeenCell (a.x + dx * t, a.z + dz * t);

      if (cell == was)
        continue;

      was = cell;

      const auto all = seen_walls.find (cell);

      if (all == seen_walls.end ())
        continue;

      for ( const auto& w : all->second )
      {
        const float along = dx * w.out.x + dz * w.out.z, from = (a.x - w.at.x) * w.out.x + (a.z - w.at.z) * w.out.z;

        // (Against the side it was seen from)
        if (along > -0.3f * d || from < 0.0f || from + along > 0.0f)
          continue;

        const float at = -from / along, y = a.y + (b.y - a.y) * at;

        if (std::hypot (a.x + dx * at - w.at.x, a.z + dz * at - w.at.z) < 0.6f && w.at.y - y > low && w.at.y - y < high)
          return true;
      }
    }

    return false;
  }

  // As Ray, but a door that opens by itself is none: closed until the player is near
  bool
  Blocked (const vec_s& a, const vec_s& b)
  {
    vec_s hit, out;

    if (! Ray (a, b, &hit, &out))
      return false;

    for ( const auto& d : robot.doors )
    {
      if (std::hypot (hit.x - d.x, hit.z - d.z) < (runner.unaided ? 2.6f : 1.8f) && std::abs (hit.y - d.y) < 4.0f)
        return false;
    }

    if (runner.unaided && ray_kinds == 1)
      SeeWall (hit, out);

    return true;
  }

  uint64_t
  CellOf (const vec_s& p)
  {
    const auto part = [](float v) { return static_cast <uint64_t> (static_cast <int64_t> (std::floor (v)) + 0x80000) & 0xFFFFF; };

    return (part (p.x) << 40) | (part (p.z) << 20) | part (p.y / 1.5f);
  }

  // The sea by the Flooded City: the game puts who gets below -82.0 back on the highway.  (Learned by the depth of what
  //   it leapt at, the slabs at -80 that lead over to the town counted as too deep in the end)
  bool
  AtSea (const vec_s& p)
  {
    return p.x > 330.0f && p.x < 640.0f && p.z > 700.0f && p.y < -60.0f;
  }

  // Whether a place is too deep in that sea for the way it looks for.  Over the wrecks to the town, and along the
  //   highway.  Not from the wrecks back to the highway: too high to leap back up to, into the sea is the way there
  bool
  TooDeep (const vec_s& p)
  {
    return p.y < -81.75f && AtSea (p) &&
             (robot.pos.x > 505.0f || ! AtSea (robot.pos) || (AtSea (way.to) && way.to.x < 505.0f));
  }

  // Whether the way search knows a way to a place already that is as short
  bool
  Known (const vec_s& p, float cost)
  {
    if (runner.unaided && TooDeep (p))
      return true;

    const auto known = way.cells.find (CellOf (p));

    return known != way.cells.end () && (way.spots [known->second].closed || way.spots [known->second].cost <= cost);
  }

  // Whether there is room for two feet: not the top of a railing.  (The stairs of the prologue factory's
  //   first yard: the robot leapt at the railing between two flights of them, for minutes)
  bool
  Stands (const vec_s& p)
  {
    int on = 0;

    for ( const auto& [ax, az] : { std::pair { 0.2f, 0.0f }, std::pair { -0.2f, 0.0f }, std::pair { 0.0f, 0.2f }, std::pair { 0.0f, -0.2f } } )
      on += Ray ({ p.x + ax, p.y + 0.6f, p.z + az }, { p.x + ax, p.y - 0.6f, p.z + az }) ? 1 : 0;

    return on >= 3;
  }

  // The zones a joke ending came from: what the robot walked into right before one, kept from run to run
  //   (logs\far_robot_endings.tsv).  Nothing in such a zone tells: the way out of the Resistance Camp while machines attack
  //     it (170_10_A, ending L) only switches another script on
  std::unordered_set <uint32_t> endings;

  std::filesystem::path
  EndingsFile (void)
  {
    return std::filesystem::path (SK_GetConfigPath ()) / L"logs" / L"far_robot_endings.tsv";
  }

  void
  ReadEndings (void)
  {
    if (static bool read = false; std::exchange (read, true))
      return;

    endings.insert (0x5AC02CCD);
    endings.insert (0x36FAC2F5);   // round the City Ruins' middle at the start of the third playthrough: ending O
    endings.insert (0x9375167D);   // on the way to Pascal's village, with 2B's end waiting for 9S: ending Q

    if (FILE* f = _wfopen (EndingsFile ().c_str (), L"r") ; f != nullptr)
    {
      char     line [160] = { };
      uint32_t id         = 0;

      while (fgets (line, sizeof (line), f) != nullptr)
        if (sscanf (line, "%x", &id) == 1)
          endings.insert (id);

      fclose (f);
    }
  }

  void
  LearnEnding (double now, const std::string& place)
  {
    // (The one it walked into last.  At the camp's exit the one before it only gives a warning)
    uint32_t id    = 0;
    double   first = now - 25.0;

    for ( const auto& [zone, e] : robot.entered )
    {
      if (now - e.last < 15.0 && e.first > first)
      {
        first = e.first;
        id    = zone;
      }
    }

    if (id == 0 || ! endings.insert (id).second)
      return;

    Say (std::format ("walked into the zone {:08x} {:.0f} s before {}: keeps out of it from now on", id, now - first, place));

    if (FILE* f = _wfopen (EndingsFile ().c_str (), L"a") ; f != nullptr)
    {
      fprintf (f, "%08x\t%s\n", id, place.c_str ());
      fclose  (f);
    }
  }

  // Whether the story ends for good there: a joke ending's zone, or right before it.  (The road from Pascal's
  //   village to the tree houses while the two Goliaths are in the City Ruins, ending H)
  float
  EndsDeep (const robot_s::final_s& e, const vec_s& p)
  {
    const float d [3] = { p.x - e.pos.x, p.y + 0.8f - e.pos.y, p.z - e.pos.z };
    const float more  = e.turn ? 0.4f : 2.0f;
    float       deep  = 1e9f;                    // how far in it, below 0: outside
    float       away [3], len [3];

    for ( int i = 0 ; i < 3 ; ++i )
    {
      const auto& h = e.half [i];

      len  [i] = std::max (std::sqrt (h [0] * h [0] + h [1] * h [1] + h [2] * h [2]), 0.01f);
      away [i] = std::abs (d [0] * h [0] + d [1] * h [1] + d [2] * h [2]) / len [i];
      deep     = std::min (deep, len [i] + more - away [i]);
    }

    // (A cylinder: taken for a box, the one round Pascal's village in 190_AB had the robot 22 m inside it as the story ended)
    if (e.round)
      deep = std::min (deep, std::min (len [0], len [2]) + more - std::hypot (away [0], away [2]));

    return deep;
  }

  bool
  Ends (const vec_s& p)
  {
    return std::any_of (robot.finals.begin (), robot.finals.end (), [&](const auto& e) { return ! e.turn && EndsDeep (e, p) > 0.0f; });
  }

  // ... or once the player has left an area: in front of the Resistance Camp, with the tank still there (180_AB, ending L
  //   again: it had nothing to heal with, and was on its way to a trader 750 m off).  How deep in it, below 0: outside
  float
  Caged (const vec_s& p)
  {
    float deep = robot.cage.empty () ? 1e9f : -1e9f;

    for ( const auto& e : robot.cage )
      deep = std::max (deep, EndsDeep (e, p) - 4.0f);

    return deep;
  }

  // ... or on the way from one place to another, a leap's as well: some of the zones are thin as a curtain
  bool
  EndsBetween (const vec_s& a, const vec_s& b)
  {
    //   ... or into an area where the story turns the player round ("u_turn_area", "Alert: Exiting the planned operational
    //     area"): no ray sees it.  (Behind the abandoned factory's exit it ran against one for minutes, on its way to a
    //       trader.)  Out of one from inside, not further in
    //   (The same for a joke ending's: at the Resistance Camp's exit the inner of two is only switched on by the outer
    //     one, and the robot stood at its edge by then, and went on into it)
    if (! robot.cage.empty ())
      if (const float deep = Caged (b); deep < 0.0f && deep < Caged (a) - 0.05f)
        return true;

    // (The Resistance Camp's back area, seen from the side: it ends in front at a line no ray sees.  The robot looked for its
    //   way out there, and never took the scaffold)
    const auto front = [](const vec_s& p) { return (p.x - 343.8f) * 0.655f + (p.z - 678.4f) * 0.756f; };

    if (runner.unaided && b.y > 8.0f && b.y < 13.5f && Flat (b, { 335.0f, 9.5f, 690.0f }) < 60.0f && front (b) > 0.9f && front (b) > front (a) + 0.05f)
      return true;

    // (Here for a side quest: not into the Alien Ship below the City Ruins.  9S dropped down there after an enemy, and was in the
    //   story's next fight)
    constexpr vec_s ship = { 479.6f, -99.6f, 349.0f };

    if (! Sole ().empty () && b.y < -85.0f && Flat (b, ship) < 16.0f && Flat (b, ship) < Flat (a, ship) - 0.05f)
      return true;

    if (robot.finals.empty ())
      return false;

    const int n = static_cast <int> (Flat (a, b)) + 1;

    for ( int i = 1 ; i <= n ; ++i )
    {
      const float t = static_cast <float> (i) / static_cast <float> (n);
      const vec_s p { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t };

      const auto deep = [](const robot_s::final_s& e, const vec_s& q) { return e.turn ? EndsDeep (e, q) : std::max (EndsDeep (e, q), EndsDeep (e, { q.x, q.y + 3.0f, q.z })); };

      for ( const auto& e : robot.finals )
        if (deep (e, p) > std::max (0.0f, deep (e, a) + 0.05f))
          return true;
    }

    return false;
  }

  // Whether something hit is a door that opens by itself
  const vec_s*
  AtDoor (const vec_s& hit)
  {
    for ( const auto& d : robot.doors )
    {
      if (std::hypot (hit.x - d.x, hit.z - d.z) < 2.6f && std::abs (hit.y - d.y) < 4.0f)
        return &d;
    }

    return nullptr;
  }

  // How near the walls around a place are, up to half a metre: 0.5 without one.  (Seen from inside one a wall
  //   is none: on the way to the Amusement Park a place 6 cm before a slanted one led to one behind it)
  float
  Room (const vec_s& p)
  {
    const vec_s chest { p.x, p.y + 0.9f, p.z };
    float       room = 0.5f;

    for ( const auto& [ax, az] : { std::pair { 0.5f, 0.0f }, std::pair { -0.5f, 0.0f }, std::pair { 0.0f, 0.5f }, std::pair { 0.0f, -0.5f } } )
    {
      if (vec_s hit ; Ray (chest, { chest.x + ax, chest.y, chest.z + az }, &hit) && AtDoor (hit) == nullptr)
        room = std::min (room, Flat (hit, chest) * 0.99f);
    }

    return room;
  }

  // A step to a neighbouring place: on foot, down a drop, or up with a jump.  Of a way search, 'so_far' long:
  //   nothing more to look at (to.from = -2) where it was already
  std::string* step_why = nullptr;         // what a step was refused for (scenes steps)

  bool
  StepTo (const vec_s& a, float x, float z, spot_s& to, float so_far = -1.0f)
  {
    const auto no = [&](const char* what)
    {
      if (step_why != nullptr)
        *step_why += what;

      return false;
    };

    const float dx = x - a.x, dz = z - a.z, len = std::hypot (dx, dz);
    const float sx = -dz / len * 0.35f, sz = dx / len * 0.35f;

    // (Unaided: with room to stand at its end, or the next step begins on the far side of a thin wall.
    //   A stair's railing, and the robot walked against it for good)
    const float ex = runner.unaided ? dx / len * 0.3f : 0.0f, ez = runner.unaided ? dz / len * 0.3f : 0.0f;

    // As wide and as tall as the player
    const auto clear = [&](float ya, float yb)
    {
      for ( const float side : { -1.0f, 1.0f } )
        for ( const float up : { 0.55f, 1.4f } )
          if (Blocked ({ a.x + sx * side, ya + up, a.z + sz * side }, { x + ex + sx * side, yb + up, z + ez + sz * side }))
            return no (side < 0.0f ? up < 1.0f ? " wall-low-left" : " wall-high-left" : up < 1.0f ? " wall-low-right" : " wall-high-right");

      // (And in the middle: a railing's post is thinner than the player)
      return ! runner.unaided || (! Blocked ({ a.x, ya + 0.8f, a.z }, { x + ex, yb + 0.8f, z + ez }) && ! Blocked ({ a.x, ya + 1.2f, a.z }, { x + ex, yb + 1.2f, z + ez }));
    };

    vec_s hit, normal;
    bool  ground = Ray ({ x, a.y + 1.1f, z }, { x, a.y - 8.0f, z }, &hit, &normal);

    // (In a door that opens by itself: the ground below its shut wings.  On its way out of the Alien Ship the
    //   robot found the ground of a place 20 cm from the door's middle up in it, and no way through)
    if (const vec_s* door = runner.unaided && ground ? AtDoor (hit) : nullptr; door != nullptr && hit.y - door->y > 0.2f && std::abs (door->y - a.y) < 1.0f)
    {
      if (! Ray ({ x, door->y + 0.2f, z }, { x, door->y - 1.0f, z }, &hit, &normal) || normal.y < 0.5f)
      {
        hit    = { x, door->y, z };
        normal = { 0.0f, 1.0f, 0.0f };
      }
    }

    if (ground && normal.y > 0.5f && hit.y - a.y < 0.9f)
    {
      to.pos  = { x, hit.y, z };
      to.jump = false;
      to.cost = len + std::abs (hit.y - a.y) * 0.5f + (a.y - hit.y > 2.0f ? 6.0f : 0.0f);

      // (Rather around a heap of rubble than over it: the prologue factory's first yard, where it slid down
      //   and got caught again and again)
      if (runner.unaided)
      {
        if (normal.y < 0.62f || (UnseenWall (ray_surface) && normal.y < 0.9f))
          return no (" steep");

        //   (Stairs: 0.82)
        to.cost += normal.y < 0.8f ? 4.0f : normal.y < 0.87f ? 1.0f : 0.0f;

        // (Half a metre off the walls where there is room)
        if (const float room = Room (to.pos) ; room < 0.25f)
          return no (" no-room");
        else if (room < 0.5f)
          to.cost += 5.0f;

        if (Behind (to.pos, dx / len, dz / len))
          return no (" behind-a-wall");
      }

      if (so_far >= 0.0f && Known (to.pos, so_far + to.cost))
      {
        to.from = -2;
        return true;
      }

      if (clear (a.y, std::max (hit.y, a.y - 0.6f)) && (! runner.unaided || Stands (to.pos) || AtDoor (to.pos) != nullptr || no (" does-not-stand")))
        return true;

      no (" (level)");
    }

    if (! robot.lame && Ray ({ x, a.y + 3.2f, z }, { x, a.y + 0.5f, z }, &hit, &normal) && normal.y > 0.7f && hit.y - a.y < 2.4f)
    {
      to.pos  = { x, hit.y, z };
      to.jump = true;
      to.cost = len + (runner.unaided ? 14.0f : 8.0f) + (Ill () ? 20.0f : 0.0f);

      if (so_far >= 0.0f && Known (to.pos, so_far + to.cost))
      {
        to.from = -2;
        return true;
      }

      if (! Ray ({ a.x, a.y + 1.0f, a.z }, { a.x, hit.y + 1.5f, a.z }) && clear (hit.y + 0.2f, hit.y + 0.2f) &&
            ! (runner.unaided && (Behind (to.pos, dx / len, dz / len) || ! Stands (to.pos))))
        return true;
    }

    return false;
  }

  // How high the player's feet get in a leap after so many metres: a double jump, the button pressed again
  //   after 0.4 s, 4.1 m up, then a glide while it is held (measured at 120 FPS)
  float
  LeapHeight (float d)
  {
    //   (Up to 4.4 m close by, with the button held for each jump and the feet not over the edge.  The lowest
    //     step of the broken stairs in the Forest Castle's hall, the only way on, is 4.2 to 4.3 m over the gallery)
    static constexpr float at [][2] = { { 0.0f, 4.6f }, { 3.6f, 4.6f }, { 4.2f, 3.95f }, {  5.0f, 3.95f }, {  6.0f, 3.5f }, {  7.0f, 3.1f }, {  8.0f, 2.8f }, { 9.0f, 2.4f },
                                       { 10.0f, 1.9f }, { 11.0f, 1.4f  }, { 12.0f, 0.8f }, { 13.0f, 0.2f }, { 23.0f, -6.3f } };

    for ( size_t i = 1 ; i < std::size (at) ; ++i )
    {
      if (d <= at [i][0])
        return at [i - 1][1] + (at [i][1] - at [i - 1][1]) * (d - at [i - 1][0]) / (at [i][0] - at [i - 1][0]);
    }

    return at [std::size (at) - 1][1];
  }

  // ... and with the Pod: the fire button and the jump together at the top of a double jump.  The player holds on to
  //   it for a second, on the spot, and is thrown 8 m on without a loss of height; then a dodge in the air, and the
  //   glide (measured at 120 FPS: 4.0 m up after 16 m, 2.9 after 19.3, 2.1 after 21)
  float
  HurlHeight (float d)
  {
    static constexpr float at [][2] = { { 0.0f, 3.95f }, { 16.0f, 3.8f }, { 17.0f, 3.5f }, { 18.0f, 3.1f }, { 19.0f, 2.7f }, { 20.0f, 2.3f }, { 21.0f, 1.8f }, { 22.0f, 1.3f }, { 23.0f, 0.7f }, { 25.0f, -0.5f } };

    for ( size_t i = 1 ; i < std::size (at) ; ++i )
    {
      if (d <= at [i][0])
        return at [i - 1][1] + (at [i][1] - at [i - 1][1]) * (d - at [i - 1][0]) / (at [i][0] - at [i - 1][0]);
    }

    return at [std::size (at) - 1][1];
  }

  constexpr float hurl_from = 12.5f, hurl_to = 24.0f; // (Thrown, it is at least 12 m on)

  // Whether nothing is in the way of a leap: up, over, and straight down on the place, as LeapOn flies it.  (top: how
  //   high up it goes; hurl: thrown on by the Pod)
  bool
  LeapClear (const vec_s& a, const vec_s& to, float d, float top = 3.95f, bool hurl = false)
  {
    const float ux = (to.x - a.x) / d, uz = (to.z - a.z) / d, h = to.y - a.y;

    struct air_s { bool was = std::exchange (ray_air, true); ~air_s (void) { ray_air = was; } } air;

    // (Close by and high up: straight up along the wall first)
    float at [6][2] = { };
    int   n         = 1;

    const auto add = [&](float along, float up) { at [n][0] = along; at [n++][1] = up; };

    if (hurl)
    {
      add (1.9f, 2.0f);
      add (4.3f, 4.05f);
      add (std::min (d, 16.0f), 4.0f);

      if (d > 16.0f)
        add (d, std::max (HurlHeight (d), h + 0.1f));
    }

    else if (d <= 2.5f && h > 1.4f)
    {
      add (0.0f, std::min (h + 0.5f, 3.95f));
      add (d,    std::min (h + 0.5f, 3.95f));
    }

    else
    {
      add (std::min (d * 0.4f, 1.9f), 2.0f);

      if (d > 2.5f)
        add (std::min (d * 0.9f, 4.3f), top);

      if (d > 5.0f)
        add (d, std::max (std::min (LeapHeight (d), top), h + 0.1f));
      else
        add (d, std::max (2.0f, h + 0.1f));
    }

    add (d, h + 0.1f);

    for ( int i = 1 ; i < n ; ++i )
    {
      for ( const float side : { -0.3f, 0.0f, 0.3f } )
        for ( const float up : { 0.45f, 1.5f } )
        {
          const vec_s p { a.x + ux * at [i - 1][0] - uz * side, a.y + at [i - 1][1] + up, a.z + uz * at [i - 1][0] + ux * side };
          const vec_s q { a.x + ux * at [i    ][0] - uz * side, a.y + at [i    ][1] + up, a.z + uz * at [i    ][0] + ux * side };

          if (vec_s hit, out; Ray (p, q, &hit, &out))
          {
            leap_hit = hit;

            // (Something over it: the head goes against it, and down it comes a little sooner and shorter.  In the
            //   tower of the abandoned factory a leap was thrown away for 10 cm, and with it the only way up)
            if (const float under = hit.y - 1.6f - a.y ; runner.unaided && ! hurl && up > 1.0f && i > 1 && d > 2.5f && under > 2.2f && under > h + 0.4f &&
                  under < top - 0.02f && h < LeapHeight (d + 2.0f * (3.95f - under)) - 0.2f)
              return LeapClear (a, to, d, under);

            if (runner.unaided && ray_kinds == 1)
              SeeWall (hit, out);

            return false;
          }
        }
    }

    return true;
  }

  // ... and of one with a dash at its top: straight up beside the edge, and over it.  (4.05 m a double jump goes up
  //   on the spot.  The dodge in the air after it is 18 m/s fast and slides up an edge up to 0.85 m higher)
  //   (off: how far towards the place that is.  From beside a gap in the ceiling with the first jump to below it, and
  //     straight up through it with the second)
  bool
  DashClear (const vec_s& a, const vec_s& to, float d, float& off)
  {
    const float ux = (to.x - a.x) / d, uz = (to.z - a.z) / d;

    struct air_s { bool was = std::exchange (ray_air, true); ~air_s (void) { ray_air = was; } } air;

    // (Floor all round where it takes off: on a crate's very edge the player slides off)
    for ( const auto& o : { std::pair { 0.35f, 0.0f }, { -0.35f, 0.0f }, { 0.0f, 0.35f }, { 0.0f, -0.35f } } )
      if (! Ray ({ a.x + o.first, a.y + 0.6f, a.z + o.second }, { a.x + o.first, a.y - 0.4f, a.z + o.second }, nullptr))
      {
        leap_hit = a;
        return false;
      }

    const auto clear = [&](float along)
    {
      // (The first jump takes it 2.1 m on, the second up to as far again)
      const float half = std::min (along, 2.1f), from = along > 0.0f ? 2.1f : 0.0f;
      const vec_s m = { a.x + ux * half, a.y, a.z + uz * half }, n = { a.x + ux * along, a.y, a.z + uz * along };

      if (along > 0.0f)
        for ( const float side : { -0.3f, 0.3f } )
          for ( const float up : { 0.45f, 1.5f } )
            if (Ray ({ a.x - uz * side, a.y + up, a.z + ux * side }, { m.x - uz * side, m.y + from + up, m.z + ux * side }, &leap_hit))
              return false;

      for ( const auto& o : { std::pair { 0.0f, 0.0f }, { 0.35f, 0.0f }, { -0.35f, 0.0f }, { 0.0f, 0.35f }, { 0.0f, -0.35f } } )
        if (Ray ({ m.x + o.first, a.y + from + 0.45f, m.z + o.second }, { n.x + o.first, a.y + 4.5f, n.z + o.second }, &leap_hit) ||
            Ray ({ m.x + o.first, a.y + from + 1.55f, m.z + o.second }, { n.x + o.first, to.y + 1.6f, n.z + o.second }, &leap_hit))
          return false;

      for ( const float side : { -0.3f, 0.0f, 0.3f } )
        for ( const float up : { 0.3f, 1.5f } )
          if (Ray ({ n.x - uz * side, to.y + up, n.z + ux * side }, { to.x - uz * side, to.y + up, to.z + ux * side }, &leap_hit))
            return false;

      return true;
    };

    for ( const float along : { 0.0f, 1.0f, 1.6f, 2.1f, 2.7f, 3.3f, 3.9f, 4.3f } )
    {
      if (d - along < 1.2f || d - along > 3.4f || ! clear (along))
        continue;

      off = along;
      return true;
    }

    return false;
  }

  float Left (const vec_s& p);

  // Seen from the side: how far a step goes away from the camera or towards it, within 40 m of the player
  float
  Deep (const vec_s& a, const vec_s& b)
  {
    return Flat (a, way.spots [0].pos) > 40.0f ? 0.0f : std::abs ((b.x - a.x) * way.deep [0] + (b.z - a.z) * way.deep [1]);
  }

  uint64_t
  WallCell (const vec_s& p, int dx = 0, int dz = 0)
  {
    return static_cast <uint64_t> (static_cast <uint32_t> (static_cast <int> (std::floor (p.x / 8.0f)) + dx)) << 32 |
           static_cast <uint32_t> (static_cast <int> (std::floor (p.z / 8.0f)) + dz);
  }

  void
  AddWall (const wall_s& w)
  {
    for ( int i = 0 ; i < 9 ; ++i )
    {
      auto&      all  = way.walls [WallCell (w.at, i % 3 - 1, i / 3 - 1)];
      const auto same = std::find_if (all.begin (), all.end (), [&](const wall_s& o)
                        { return Flat (o.at, w.at) < 1.5f && std::abs (o.at.y - w.at.y) < 1.5f && o.x * w.x + o.z * w.z > 0.8f; });

      if (same == all.end ())
        all.push_back (w);

      else
        same->n = std::min (same->n + w.n, std::max ({ 6, same->n, w.n }));
    }
  }

  float LineOff (const std::vector <vec_s>& points, const vec_s& p, vec_s* on = nullptr, bool* past = nullptr);

  // How far beside a line a place is, and the nearest place on it.  (Its last one is up to 1.5 m before its end)
  float
  LaneOff (const lane_s& lane, const vec_s& p, vec_s* on = nullptr, float* angle = nullptr)
  {
    float best = 1e9f;

    for ( size_t i = 0 ; i + 1 < lane.points.size () ; ++i )
    {
      const auto& a = lane.points [i];
      const auto& b = lane.points [i + 1];

      const float dx = b.x - a.x, dz = b.z - a.z, len = std::max (std::hypot (dx, dz), 0.01f);
      const float t  = ((p.x - a.x) * dx + (p.z - a.z) * dz) / (len * len), at = std::clamp (t, i == 0 ? -1.5f / len : 0.0f, i + 2 == lane.points.size () ? 1.0f + 1.5f / len : 1.0f);

      if (const float d = std::hypot (p.x - a.x - dx * at, p.z - a.z - dz * at); d < best)
      {
        best = d;

        if (on    != nullptr) *on    = { a.x + dx * at, p.y, a.z + dz * at };
        if (angle != nullptr) *angle = std::atan2 (dz, dx);
      }
    }

    return best;
  }

  // The line the game holds the player to there: only within the zone of its camera.  (The Forest Castle's
  //   library: up its stairs along one, and at the top the way goes on to the side of it.  Without the
  //     zones there was none, unless it looked for one while standing still)
  bool
  InBox (const box_s& e, const vec_s& p)
  {
    const float d [3] = { p.x - e.pos.x, p.y + 0.1f - e.pos.y, p.z - e.pos.z };

    for ( const auto& h : e.half )
    {
      const float len = std::max (std::sqrt (h [0] * h [0] + h [1] * h [1] + h [2] * h [2]), 0.01f);

      if (std::abs (d [0] * h [0] + d [1] * h [1] + d [2] * h [2]) / len > len)
        return false;
    }

    return true;
  }

  bool
  LaneZone (const lane_s& lane, const vec_s& p)
  {
    const auto in = [&](const box_s& e) { return InBox (e, p); };

    return std::any_of (lane.boxes.begin (), lane.boxes.end (), in) && std::none_of (lane.loose.begin (), lane.loose.end (), in) &&
             std::none_of (robot.unheld.begin (), robot.unheld.end (), [&](const auto& u) { return u.curve == lane.curve && std::abs (u.at.y - p.y) < 4.0f && Flat (u.at, p) < u.wide; });
  }

  const lane_s*
  LaneAt (const vec_s& p, float* off = nullptr)
  {
    const uint64_t key = static_cast <uint64_t> (std::lround (p.x * 4.0f) & 0x1FFFFF) << 43 | static_cast <uint64_t> (std::lround (p.z * 4.0f) & 0x1FFFFF) << 22 |
                         static_cast <uint64_t> (std::lround (p.y * 2.0f) & 0x3FFFFF);

    const auto [at, fresh] = way.lane_at.try_emplace (key, std::pair { -1, 1e9f });

    if (fresh)
    {
      // (Where one of them lets the player go, none of the others in reach holds them: the landings of the
      //   abandoned factory's stairs, where the next flight begins beside the last)
      const auto  in    = [&](const box_s& e) { return InBox (e, p); };
      const bool  freed = std::any_of (way.lanes.begin (), way.lanes.end (), [&](const lane_s& l)
                          { return std::any_of (l.loose.begin (), l.loose.end (), in) && std::any_of (l.boxes.begin (), l.boxes.end (), in); });

      for ( size_t i = 0 ; i < way.lanes.size () && ! freed ; ++i )
      {
        if (! LaneZone (way.lanes [i], p))
          continue;

        if (const float d = LaneOff (way.lanes [i], p); d < at->second.second)
          at->second = { static_cast <int> (i), d };
      }
    }

    if (off != nullptr)
      *off = at->second.second;

    return at->second.first < 0 ? nullptr : &way.lanes [at->second.first];
  }

  // So many metres along the line from beside a place, the way that angle goes.  (Straight on past its end)
  void
  LaneAhead (const lane_s& lane, const vec_s& p, float angle, float metres, float& x, float& z)
  {
    const auto& line = lane.points;

    float  best = 1e9f, t = 0.0f;
    size_t at   = 0;

    for ( size_t i = 0 ; i + 1 < line.size () ; ++i )
    {
      const float dx = line [i + 1].x - line [i].x, dz = line [i + 1].z - line [i].z, len = std::max (std::hypot (dx, dz), 0.01f);
      const float s  = std::clamp (((p.x - line [i].x) * dx + (p.z - line [i].z) * dz) / (len * len), 0.0f, 1.0f);

      if (const float d = std::hypot (p.x - line [i].x - dx * s, p.z - line [i].z - dz * s); d < best)
      {
        best = d;
        at   = i;
        t    = s;
      }
    }

    const float ax = line [at + 1].x - line [at].x, az = line [at + 1].z - line [at].z;
    const bool  on = ax * std::cos (angle) + az * std::sin (angle) > 0.0f;

    x = line [at].x + ax * t;
    z = line [at].z + az * t;

    float ux = std::cos (angle), uz = std::sin (angle);

    for ( int i = static_cast <int> (on ? at + 1 : at) ; metres > 0.0f && i >= 0 && i < static_cast <int> (line.size ()) ; i += on ? 1 : -1 )
    {
      const float dx = line [i].x - x, dz = line [i].z - z, len = std::hypot (dx, dz);

      if (len < 0.01f)
        continue;

      ux = dx / len;
      uz = dz / len;

      const float go = std::min (len, metres);

      x      += ux * go;
      z      += uz * go;
      metres -= go;
    }

    x += ux * std::max (metres, 0.0f);
    z += uz * std::max (metres, 0.0f);
  }

  // Which way the line the player is held to goes there; false: not on one
  bool
  RailTurn (const vec_s& p, float& angle)
  {
    if (! way.lanes.empty ())
    {
      float      off  = 0.0f;
      const auto lane = LaneAt (p, &off);

      return lane != nullptr && off < 0.9f && LaneOff (*lane, p, nullptr, &angle) < 0.9f;
    }

    if (way.rail.empty ())
      return false;

    float best = 0.9f;

    const auto look = [&](const std::vector <vec_s>& points)
    {
      if (points.size () < 2 || std::abs (points [points.size () / 2].y - p.y) > 12.0f)
        return;

      for ( size_t i = 0 ; i + 1 < points.size () ; ++i )
      {
        const float dx = points [i + 1].x - points [i].x, dz = points [i + 1].z - points [i].z, len = std::max (std::hypot (dx, dz), 0.01f);
        const float t  = std::clamp (((p.x - points [i].x) * dx + (p.z - points [i].z) * dz) / (len * len), 0.0f, 1.0f);

        if (const float d = std::hypot (p.x - points [i].x - dx * t, p.z - points [i].z - dz * t); d < best)
        {
          best  = d;
          angle = std::atan2 (dz, dx);
        }
      }
    };

    look (way.rail);

    for ( const auto& line : way.rails )
      look (line);

    return best < 0.9f;
  }

  // How far beside the line the player is held to; with the lines' zones known, below 0 where it is held to none
  float
  RailOff (const vec_s& p)
  {
    if (! way.lanes.empty ())
    {
      float off = 0.0f;

      return LaneAt (p, &off) != nullptr ? off : -1.0f;
    }

    const uint64_t key = static_cast <uint64_t> (std::lround (p.x * 4.0f) & 0x1FFFFF) << 43 | static_cast <uint64_t> (std::lround (p.z * 4.0f) & 0x1FFFFF) << 22 |
                         static_cast <uint64_t> (std::lround (p.y * 0.25f) & 0x3FFFFF);

    const auto [at, fresh] = way.rail_off.try_emplace (key, 0.0f);

    if (fresh)
    {
      bool  past = false;
      float off  = LineOff (way.rail, p, nullptr, &past);

      // (Past its end: the next one, if it has been there.  The Forest Castle's hall has one every 34 m or so)
      if (past)
      {
        float best = 1e9f;

        for ( const auto& line : way.rails )
        {
          const float d = LineOff (line, p, nullptr, &past);

          if (! past && d < 8.0f && std::abs (line [line.size () / 2].y - p.y) < 12.0f)
            best = std::min (best, d);
        }

        off = best < 1e8f ? best : 0.0f;
      }

      at->second = off;
    }

    return at->second;
  }

  // Whether a step or a leap takes it off that line, near enough for the line to count: there is no such step
  bool
  OffRail (const vec_s& a, const vec_s& b)
  {
    // (All the way: into such a zone anywhere, from there on only nearer to its line, or along it)
    if (! way.lanes.empty ())
    {
      const float d    = Flat (a, b);
      const int   n    = static_cast <int> (d) + 1;
      float       last = 0.0f;
      auto        lane = LaneAt (a, &last);

      // (From one place on it to another it goes round with the line, however far beside the straight way that is)
      if (float off = 0.0f; d > 3.0f && lane != nullptr && last < 1.0f && LaneAt (b, &off) == lane && off < 1.0f)
        return false;

      for ( int i = 1 ; i <= n ; ++i )
      {
        const float t = static_cast <float> (i) / static_cast <float> (n);
        const vec_s p { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t };

        // (The player is on the line, beside p: out of the zone only where the line leaves it.  Many are not
        //   much wider than the line)
        if (lane != nullptr)
        {
          vec_s       on;
          const float s = LaneOff (*lane, p, &on);

          if (LaneZone (*lane, on))
          {
            if (s > (LaneZone (*lane, p) ? 1.0f : 0.7f) && s > last - 0.2f * d / static_cast <float> (n))
              return true;

            last = s;
            continue;
          }
        }

        lane = LaneAt (p, &last);
      }

      return false;
    }

    if (way.rail.empty () || way.spots.empty () || Flat (b, way.spots [0].pos) > 150.0f || std::abs (b.y - way.spots [0].pos.y) > 25.0f)
      return false;

    const float s = RailOff (b);

    return s > 1.0f && s > RailOff (a);
  }

  // What it costs to go through those on the way from one place to another.  (They begin half a metre from
  //   where it stood, the sides of a rail a little further out)
  float
  Walled (const vec_s& a, const vec_s& b)
  {
    float cost = 0.0f;

    if (! way.lanes.empty ())
    {
      if (const float s = RailOff (b), was = RailOff (a); s > 0.62f && s > was)
        cost += was < 0.0f ? 4.0f * s : 300.0f;
    }

    // (Held to a line where it stands: not to its left or right, close by.  Going back up to the tree houses
    //   from Pascal's village it wanted to leap from beside the line, now here, now there, for ten minutes)
    else if (! way.rail.empty () && ! way.spots.empty ())
    {
      if (Flat (b, way.spots [0].pos) < 60.0f && std::abs (b.y - way.spots [0].pos.y) < 25.0f)
      {
        if (const float s = RailOff (b); s > 0.62f && s > RailOff (a))
          cost += 300.0f;
      }
    }

    else if ((way.line [0] != 0.0f || way.line [1] != 0.0f) && ! way.spots.empty ())
    {
      const vec_s& o    = way.spots [0].pos;
      const auto   side = [&](const vec_s& p) { return std::abs ((p.x - o.x) * way.line [1] - (p.z - o.z) * way.line [0]); };

      if (const float d = Flat (b, o), s = side (b); d < 10.0f && s > 0.9f + 0.1f * d && s > side (a))
        cost += 300.0f;
    }

    if (way.walls.empty ())
      return cost;

    const auto near_ = way.walls.find (WallCell (a));

    if (near_ == way.walls.end ())
      return cost;

    for ( const auto& w : near_->second )
    {
      // (The sides of a line, learned before it knew where that counts)
      if (! way.lanes.empty () && w.n >= 14 && w.wide == 2.5f)
        continue;

      const float from = (a.x - w.at.x) * w.x + (a.z - w.at.z) * w.z, to = (b.x - w.at.x) * w.x + (b.z - w.at.z) * w.z;

      if (from > w.off || to <= w.off || std::abs (a.y - w.at.y) > 2.5f)
        continue;

      const float t = (w.off - from) / (to - from), x = a.x + (b.x - a.x) * t - w.at.x, z = a.z + (b.z - a.z) * t - w.at.z;

      if (std::abs (x * w.z - z * w.x) < w.wide)
        cost += 50.0f * static_cast <float> (w.n);
    }

    return cost;
  }

  bool SeenFromSide (void);

  // Whether 9S walks about as a small machine he took over
  bool
  AsMachine (void)
  {
    int32_t state = 0;

    return Peek (reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) + obj_state, state) && state == 0x44;
  }

  // The walkways round the tree in Pascal's village, and the platform with the hut up there, have a railing no ray meets: down
  //   from them only by the ladders.  (A2 leapt and stepped off their edge, and fell back on them, sixty times)
  bool
  Railed (const vec_s& p)
  {
    return ! Sole ().empty () && p.x > 455.0f && p.x < 500.0f && p.z > -65.0f && p.z < -20.0f && p.y > 13.5f && p.y < 30.0f;
  }

  // The places a leap gets to from the edge of the ground or the foot of a wall, in sixteen directions:
  //   over a gap, up on something, far down
  void
  Leaps (int from)
  {
    if (way.grounded)
      return;

    const spot_s s = way.spots [from];

    // (Not beside a ladder: the button takes hold of it)
    const bool railed = Railed (s.pos);

    if (! Sole ().empty ())
    {
      for ( const auto& l : way.ladders )
        if ((Flat (l.low, s.pos) < 1.2f && std::abs (l.low.y - s.pos.y) < 1.5f) || (Flat (l.top, s.pos) < 1.2f && std::abs (l.top.y - s.pos.y) < 1.5f))
          return;
    }

    // Jumps it does not find on its own: over the gap in the balcony of the Forest Castle's library, to a chest, and back
    static constexpr std::pair <vec_s, vec_s> jumps [] =
    {
      { { 1111.0f, 3.5f, -439.9f }, { 1116.7f, 3.5f, -430.0f } },
      { { 1116.9f, 3.5f, -429.9f }, { 1111.0f, 3.5f, -440.4f } },

      // (Under the long walkway, with the Pod: over the shaft at its end, then over the gap in the middle, to another chest)
      { { 1024.1f, 3.6f, -391.3f }, { 1038.0f, 3.5f, -399.3f } },
      { { 1056.5f, 3.5f, -409.2f }, { 1071.8f, 3.4f, -418.0f } },
    };

    for ( const auto& [edge, land] : jumps )
    {
      if (! Asked (0x440) || Flat (s.pos, edge) > 0.9f || std::abs (s.pos.y - edge.y) > 1.0f)
        continue;

      spot_s to;

      to.pos  = land;
      to.leap = true;
      to.from = from;
      to.cost = s.cost + 45.0f;

      const uint64_t cell = CellOf (land);

      if (const auto known = way.cells.find (cell); known != way.cells.end () && (way.spots [known->second].closed || way.spots [known->second].cost <= to.cost))
        continue;

      way.spots.push_back (to);

      const int k = static_cast <int> (way.spots.size ()) - 1;

      way.cells [cell] = k;
      way.open.push ({ to.cost + Left (to.pos) * 1.3f, k });
    }

    // (Held to a line: along it too.  The Forest Castle's broken bridge lies 7 degrees off the nearest of the
    //   sixteen, and ten metres over the gap that is beside it)
    float     along = 0.0f;
    const int dirs  = runner.unaided && RailTurn (s.pos, along) ? 18 : 16;

    // (And round with it.  The stairs round the silo below the abandoned factory have broken off: 14 m along and 17 m
    //   down to the next piece, which is 3 m beside where a straight leap from their end goes)
    const lane_s* lane = dirs == 18 && ! way.lanes.empty () ? LaneAt (s.pos) : nullptr;

    const bool machine = runner.unaided && AsMachine ();
    //   (Someone walks ahead of it: at once.  The parade in the City Ruins goes on where 16 m of the street have fallen in,
    //     and it was half a minute behind, with fifteen machines around the parade)
    const bool hurls   = (robot.hurls || Now () - robot.escort_at < 10.0) && ! machine && dirs == 16;

    for ( int dir = 0 ; dir < dirs ; ++dir )
    {
      const float angle = dir < 16 ? static_cast <float> (dir) * 0.3926991f : along + static_cast <float> (dir - 16) * 3.1415927f;

      // (Known from an earlier search as far as that one looked.  The first place is off the grid)
      ground_s::leap_s  here;
      ground_s::leap_s& known_ = from == 0 || dir >= 16 ? here : ground.leaps [ground.key (s.pos, dir)];

      int landed = 0;

      //   (Along a line all of it: under the gap in that bridge there are ledges, three of them nearer)
      for ( size_t n = 0 ; landed < (dir < 16 ? 3 : 14) ; ++n )
      {
        while (n >= known_.lands.size () && known_.seen < (dir >= 16 && lane != nullptr ? 18.0f : hurls ? hurl_to : 13.0f))
        {
          known_.seen += 1.0f;

          float to_x = s.pos.x + std::cos (angle) * known_.seen, to_z = s.pos.z + std::sin (angle) * known_.seen;

          if (dir >= 16 && lane != nullptr)
            LaneAhead (*lane, s.pos, angle, known_.seen, to_x, to_z);

          const float x = ground.grid (to_x), z = ground.grid (to_z);
          const float d = std::hypot (x - s.pos.x, z - s.pos.z), high = LeapHeight (d + (dir < 16 ? 1.0f : 0.3f)); // (a metre spared: it takes off up to that far before the edge)
          const float top = hurls && d >= hurl_from ? HurlHeight (d + 1.0f) : high;

          vec_s hit, normal;

          //   (Nor a slope no one sees: the player slides off it.  Over the crates by the Amusement Park's roller
          //     coaster there is one, and the robot leapt on it for four minutes)
          const bool near_by = robot.dashes && d >= 1.4f && d <= 7.4f;

          if (d < 0.7f || ! Ray ({ x, s.pos.y + (near_by ? std::max (top, 4.85f) : top) + 0.4f, z }, { x, s.pos.y - way.drop, z }, &hit, &normal) || normal.y < (runner.unaided ? 0.64f : 0.7f) || (runner.unaided && UnseenWall (ray_surface) && normal.y < 0.9f))
            continue;

          const float h = hit.y - s.pos.y;

          //   (As high as it gets: from 2 m away.  From right below she comes up under it)
          const bool dash = near_by && h > (d < 1.7f ? 3.75f : top - 0.2f) && h <= 4.8f;

          if (! dash && (h > top - 0.2f || (d < 1.5f && std::abs (h) < 0.9f) || (h > 3.75f && d < 1.7f)))
            continue;

          //   (On a slope of 50 degrees at most, if there is no other way: the end of the slab that leans on the
          //     next floor in the Forest Castle's hall)
          known_.lands.push_back ({ { x, hit.y, z }, d, h });
          known_.lands.back ().steep = normal.y < 0.7f;
          known_.lands.back ().dash  = dash;
          known_.lands.back ().hurl  = h > high - 0.2f && ! dash && d >= hurl_from;
        }

        if (n >= known_.lands.size ())
          break;

        auto&       land = known_.lands [n];
        const float d    = land.d, h = land.h, ux = (land.pos.x - s.pos.x) / d, uz = (land.pos.z - s.pos.z) / d;

        if (railed && std::abs (h) > 2.0f)
          continue;

        // (A machine's leaps end sooner: of 11 and 12 m, both after 7)
        if (machine && d > 7.5f + std::max (-h, 0.0f) * 0.25f)
          continue;

        if (robot.lame && (h > -0.5f || d > 3.0f))
          continue;

        spot_s to;

        to.pos  = land.pos;
        to.leap = true;
        to.from = from;
        //   (A narrow, steep flight of stairs costs 10 a metre: walked up all the same, not leapt)
        to.cost = s.cost + d + 30.0f + std::abs (h) * 0.5f + (way.side ? Deep (s.pos, land.pos) * (runner.unaided && way.rail.empty () ? 2.0f : 20.0f) : 0.0f);

        // (On a rail nothing gets it to the side: on the rope bridge to Pascal's village the way led in a leap
        //   to beside it, again and again.  Without a rail it moves freely, only the view is from the side: the
        //     Forest Castle's hall, where the slab up to the next floor is a metre further back)
        if (! way.lanes.empty () ? OffRail (s.pos, land.pos) || RailOff (land.pos) > 1.0f : runner.unaided && way.side && (way.rail.empty () ? Flat (s.pos, way.spots [0].pos) < 15.0f && Deep (s.pos, land.pos) > 2.5f
                                                             : Flat (s.pos, way.spots [0].pos) < 150.0f && std::abs (s.pos.y - way.spots [0].pos.y) < 25.0f && RailOff (land.pos) > 0.7f))
          continue;

        if (EndsBetween (s.pos, land.pos))
          continue;

        // (Not over a wall it saw that is as high as a leap)
        if (runner.unaided && SeenWall (s.pos, land.pos, 3.0f, 6.0f))
          continue;

        to.cost += Walled (s.pos, land.pos) + (land.steep ? 25.0f : 0.0f) + (Ill () ? 20.0f : 0.0f);

        const uint64_t cell = CellOf (to.pos);

        if (const auto bad = way.bad.find (cell); bad != way.bad.end ())
          to.cost += 40.0f * bad->second;

        const auto known = way.cells.find (cell);

        if (known != way.cells.end () && (way.spots [known->second].closed || way.spots [known->second].cost <= to.cost))
          continue;

        // (Missed twice: not again.  Once, or nearly as high as it gets: another way, if it is not far)
        const auto missed = std::count_if (way.missed.begin (), way.missed.end (), [&](const auto& l)
                                           { return std::abs (l.first .y - s .pos.y) < 2.0f && Flat (l.first,  s .pos) < 3.0f &&
                                                    std::abs (l.second.y - to.pos.y) < 2.0f && Flat (l.second, to.pos) < 2.5f; });

        if (missed >= 2)
          continue;

        to.cost += static_cast <float> (missed) * 20.0f + (h > 3.8f ? 40.0f : h > 3.0f ? 10.0f : 0.0f) + (land.dash ? 40.0f : land.hurl ? 30.0f : 0.0f);

        float off = 0.0f;

        if (land.clear < 0)
          land.clear = Stands (to.pos) && Room (to.pos) > 0.25f && (land.dash ? DashClear (s.pos, to.pos, d, off) : LeapClear (s.pos, to.pos, d, 3.95f, land.hurl)) && ! Behind (to.pos, ux, uz) ? 1 : 0;

        if (land.clear == 0 || (AtSea (to.pos) ? TooDeep (to.pos) : to.pos.y < ground.abyss))
          continue;

        landed++;
        way.spots.push_back (to);

        const int k = static_cast <int> (way.spots.size ()) - 1;

        way.cells [cell] = k;
        way.open.push ({ to.cost + Left (to.pos) * 1.3f, k });
      }
    }
  }

  // Whether it leaves this ladder alone for now (by its foot)
  bool
  LadderOff (const vec_s& low, double now)
  {
    return std::any_of (robot.ladders_off.begin (), robot.ladders_off.end (), [&](const auto& o) { return o.second > now && Flat (o.first, low) < 1.5f && std::abs (o.first.y - low.y) < 2.0f; });
  }

  // Up a ladder from its foot: to the floor past its top, on whichever sides there is one
  void
  Climbs (int from)
  {
    const spot_s s   = way.spots [from];
    const double now = Now ();

    for ( int n = 0 ; n < static_cast <int> (way.ladders.size ()) ; ++n )
    {
      const auto& l = way.ladders [n];

      if (Flat (s.pos, l.low) > 1.6f || s.pos.y > l.low.y + 1.5f || s.pos.y < l.low.y - 2.5f || LadderOff (l.low, now))
        continue;

      for ( int dir = 0 ; dir < 8 ; ++dir )
      {
        const float angle = static_cast <float> (dir) * 0.7853982f, x = l.top.x + std::cos (angle) * 1.4f, z = l.top.z + std::sin (angle) * 1.4f;

        vec_s hit, normal;

        if (! Ray ({ x, l.top.y + 3.0f, z }, { x, l.top.y - 1.6f, z }, &hit, &normal) || normal.y < 0.7f)
          continue;

        spot_s to;

        to.pos   = { x, hit.y, z };
        to.climb = n;
        to.from  = from;
        to.cost  = s.cost + 10.0f + (l.top.y - l.low.y);

        const uint64_t cell = CellOf (to.pos);

        if (const auto bad = way.bad.find (cell); bad != way.bad.end ())
          to.cost += 60.0f * bad->second;

        if (Known (to.pos, to.cost))
          continue;

        way.spots.push_back (to);

        const int k = static_cast <int> (way.spots.size ()) - 1;

        way.cells [cell] = k;
        way.open.push ({ to.cost + Left (to.pos) * 1.3f, k });
      }
    }
  }

  // Down a ladder from the floor at its top: a leap past it, the player takes hold of it on the way or lands
  //   at its foot.  (The only way back from the castle wall by Pascal's village into the Amusement Park; its
  //     balcony has a railing but for the gap at the ladder)
  void
  Descends (int from)
  {
    const spot_s s   = way.spots [from];
    const double now = Now ();

    for ( const auto& l : way.ladders )
    {
      const float d = Flat (s.pos, l.top);

      if (d > 2.4f || d < 0.3f || std::abs (s.pos.y - l.top.y) > 2.0f || s.pos.y - l.low.y < 3.0f || LadderOff (l.low, now))
        continue;

      const float ux = (l.top.x - s.pos.x) / d, uz = (l.top.z - s.pos.z) / d;
      bool        shut = false;

      for ( const float side : { -0.25f, 0.25f } )
        for ( const float up : { 0.45f, 1.5f } )
        {
          const float x = s.pos.x - uz * side, z = s.pos.z + ux * side;

          // (Not what is right at the ladder: the walkways of Pascal's village have a wall no one sees along
          //   their edge.  The player gets hold of the ladder through it, walking against it)
          if (vec_s hit ; Ray ({ x, s.pos.y + up, z }, { x + ux * (d + 0.4f), s.pos.y + up, z + uz * (d + 0.4f) }, &hit) && Flat (hit, l.top) > 0.65f)
            shut = true;
        }

      if (shut)
        continue;

      for ( const float past : { 0.9f, 1.6f } )
      {
        const float x = l.low.x + ux * past, z = l.low.z + uz * past;

        vec_s hit, normal;

        if (! Ray ({ x, l.low.y + 3.0f, z }, { x, l.low.y - 2.0f, z }, &hit, &normal) || normal.y < 0.7f)
          continue;

        spot_s to;

        to.pos   = { x, hit.y, z };
        to.leap  = true;
        to.climb = -2;
        to.from  = from;
        to.cost  = s.cost + 20.0f + (s.pos.y - hit.y) * 0.5f;

        if (std::count_if (way.missed.begin (), way.missed.end (), [&](const auto& o) { return Flat (o.first, s.pos) < 0.5f && Flat (o.second, to.pos) < 0.5f; }) >= 2)
          continue;

        if (Known (to.pos, to.cost))
          continue;

        way.spots.push_back (to);

        const int k = static_cast <int> (way.spots.size ()) - 1;

        way.cells [CellOf (to.pos)] = k;
        way.open.push ({ to.cost + Left (to.pos) * 1.3f, k });
        break;
      }
    }
  }

  // Unaided, no way found: the ground it looked at (logs\far_scene_ground_<scene>_<number>.tsv)
  void
  GroundDump (void)
  {
    static double run = 0.0;
    static int    count = 0;

    if (run != runner.since)
    {
      run   = runner.since;
      count = 0;
    }

    if (count >= 12 || way.spots.size () < 100)
      return;

    const auto path = std::filesystem::path (SK_GetConfigPath ()) / L"logs" /
                        std::format (L"far_scene_ground_{}_{}.tsv", runner.scenes [runner.scene].index, count++);

    if (FILE* f = nullptr; _wfopen_s (&f, path.c_str (), L"w") == 0 && f != nullptr)
    {
      fprintf (f, "to\t%.2f\t%.2f\t%.2f\t%d\n", way.to.x, way.to.y, way.to.z, way.nearest);

      for ( const auto& p : way.spots )
        fprintf (f, "%.1f\t%.2f\t%.1f\t%d\t%d\n", p.pos.x, p.pos.y, p.pos.z, p.leap ? 2 : p.jump ? 1 : 0, p.from);

      fclose (f);
    }
  }

  // Where it got stuck and which leaps it missed, from one run to the next (logs\far_robot_learned.tsv): each
  //   run through the prologue factory lost a minute to the same ones.  Only for a run played like a player's
  std::filesystem::path
  LearnedFile (void)
  {
    return std::filesystem::path (SK_GetConfigPath ()) / L"logs" / L"far_robot_learned.tsv";
  }

  void
  Learn (const std::string& line)
  {
    if (! runner.fair)
      return;

    if (FILE* f = _wfsopen (LearnedFile ().c_str (), L"a", _SH_DENYNO) ; f != nullptr)
    {
      fputs  ((line + "\n").c_str (), f);
      fclose (f);
    }
  }

  bool InStorm (void);

  void
  LearnBad (const vec_s& p)
  {
    // (The wind held it, and nothing that will be there the next time)
    if (InStorm ())
      return;

    way.bad [CellOf (p)]++;

    Learn (std::format ("stuck\t{:.2f}\t{:.2f}\t{:.2f}", p.x, p.y, p.z));
  }

  // It ran against something it does not see, on its way to there.  In a view from the side, towards the
  //   camera or away from it, or twice a few metres apart in the same direction: a wall.  (The pit of the
  //     first boss: five minutes on its ledges, a metre further along each time)
  void
  LearnWall (const vec_s& to)
  {
    static std::vector <wall_s> last;           // the last few times

    const float d = Flat (to, robot.pos);

    if (d < 0.7f || InStorm ())
      return;

    wall_s w { robot.pos, (to.x - robot.pos.x) / d, (to.z - robot.pos.z) / d };

    const bool deep = way.side && std::abs (w.x * way.deep [0] + w.z * way.deep [1]) > 0.7f;
    const bool more = std::any_of (last.begin (), last.end (), [&](const wall_s& o)
                      { return Flat (o.at, w.at) > 1.0f && Flat (o.at, w.at) < 7.0f && std::abs (o.at.y - w.at.y) < 1.5f && o.x * w.x + o.z * w.z > 0.8f &&
                               std::abs ((o.at.x - w.at.x) * w.x + (o.at.z - w.at.z) * w.z) < 1.0f; });

    last.push_back (w);

    if (last.size () > 6)
      last.erase (last.begin ());

    if (! deep && ! more)
      return;

    // (Along the edge of the pit's ledges, 20 m, to where it goes on)
    w.n = deep ? 2 : 1;

    AddWall (w);
    Say     (std::format ("takes that for a wall across ({:.2f} {:.2f}) at {}", w.x, w.z, Text (w.at)));
    Learn   (std::format ("wall\t{:.2f}\t{:.2f}\t{:.2f}\t{:.3f}\t{:.3f}\t{}", w.at.x, w.at.y, w.at.z, w.x, w.z, w.n));
  }

  // The line itself, a point every metre and a half: the game says each frame which it is (exe+4f0b90), and has
  //   a function for the place on it nearest to another (exe+388200)
  struct held_line_s
  {
    std::mutex          lock;
    std::vector <vec_s> points;
    uintptr_t           curve = 0;
    double              at    = 0.0;

    // All it has been held to, from earlier runs too
    std::vector <std::vector <vec_s>> all;
    size_t                            kept = 0;    // of those, on disk
  } held_line;

  // (With the lock)
  void
  KeepLine (const std::vector <vec_s>& points)
  {
    if (points.size () < 3 || held_line.all.size () >= 400)
      return;

    const auto near_ = [](const vec_s& a, const vec_s& b) { return Flat (a, b) < 2.5f && std::abs (a.y - b.y) < 3.0f; };

    for ( const auto& o : held_line.all )
    {
      if ((near_ (o.front (), points.front ()) && near_ (o.back (), points.back ())) || (near_ (o.front (), points.back ()) && near_ (o.back (), points.front ())))
        return;
    }

    held_line.all.push_back (points);
  }

  using hold_line_pfn = void     (*)(uintptr_t player, uintptr_t curve);
  using line_near_pfn = uint64_t (*)(uintptr_t curve, float* out, const float* in);

  hold_line_pfn HoldLine_Original = nullptr;
  line_near_pfn line_near         = nullptr;

  bool
  LineNear (uintptr_t curve, const vec_s& from, vec_s& to)
  {
    __try
    {
      alignas (16) float in [4] = { from.x, from.y, from.z, 1.0f }, out [4] = { };

      line_near (curve, out, in);
      to = { out [0], out [1], out [2] };

      return std::isfinite (out [0] + out [1] + out [2]);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
  }

  std::vector <vec_s>
  LinePlaces (uintptr_t curve, const vec_s& p)
  {
    std::vector <vec_s> points;
    vec_s               mid;

    if (LineNear (curve, p, mid))
    {
      // Which way it goes there
      vec_s way_ { };
      float most = 0.3f;

      for ( const vec_s& d : { vec_s { 1.5f, 0.0f, 0.0f }, vec_s { 0.0f, 0.0f, 1.5f }, vec_s { -1.5f, 0.0f, 0.0f }, vec_s { 0.0f, 0.0f, -1.5f } } )
        if (vec_s to; LineNear (curve, { mid.x + d.x, mid.y, mid.z + d.z }, to) && Flat (to, mid) > most)
        {
          most = Flat (to, mid);
          way_ = { (to.x - mid.x) / most, 0.0f, (to.z - mid.z) / most };
        }

      points.push_back (mid);

      for ( const float side : { 1.0f, -1.0f } )
      {
        vec_s c = mid, d = { way_.x * side, 0.0f, way_.z * side };

        // (600 m each way.  The rope bridge's to Pascal's village begins at the Amusement Park's roller coaster, 200 m
        //   before it: read from there it ended in the middle of the bridge, and so did the way)
        for ( int i = 0 ; i < 400 && way_.x != way_.z ; ++i )
        {
          vec_s to;

          if (! LineNear (curve, { c.x + d.x * 1.5f, c.y, c.z + d.z * 1.5f }, to))
            break;

          const float len = Flat (to, c);

          if (len < 0.4f || (i > 5 && Flat (to, mid) < 1.0f))
            break;

          d = { (to.x - c.x) / len, 0.0f, (to.z - c.z) / len };
          c = to;

          points.push_back (c);
        }

        std::reverse (points.begin (), points.end ());
      }

      if (points.size () < 3)
        points.clear ();
    }

    return points;
  }

  // The lines of all the cameras on paths in the scripts, a few at each look: it need not have been there.
  //   (Those that hold nobody are left out)
  struct path_curve_s { uint32_t id = 0; uintptr_t act = 0; bool on = false; };

  std::vector <path_curve_s> path_curves;
  std::vector <lane_s>       lanes;        // ... of those whose zone counts now

  void
  ReadLines (void)
  {
    static std::map <std::pair <uint32_t, uintptr_t>, std::vector <vec_s>> known;

    if (! runner.unaided || line_near == nullptr || robot.zones.empty ())
      return;

    int left = 4;

    lanes.clear ();

    for ( const auto& c : path_curves )
    {
      auto at = known.find ({ c.id, c.act });

      if (at == known.end ())
      {
        if (--left < 0)
          continue;

        at = known.emplace (std::pair { c.id, c.act }, LinePlaces (c.act + 0xE8, robot.pos)).first;

        std::scoped_lock hold (held_line.lock);
        KeepLine (at->second);
      }

      if (! c.on || at->second.size () < 3)
        continue;

      // (The zone's shapes, as an AreaAction's)
      struct { uintptr_t data = 0, count = 0; } shapes;

      if (! Peek (c.act + 0x4C8, shapes) || shapes.count == 0 || shapes.count > 64)
        continue;

      lane_s lane { c.id, c.act + 0xE8, at->second, { }, { } };

      const auto read = [&](std::vector <box_s>& to)
      {
        for ( uintptr_t i = 0 ; i < shapes.count ; ++i )
        {
          uintptr_t shape    = 0;
          float     box [16] = { };

          if (! Peek (shapes.data + i * 8, shape) || ! Peek (shape + 0x10, box) || ! std::isfinite (box [12] + box [13] + box [14]))
            continue;

          box_s e;

          for ( int k = 0 ; k < 9 ; ++k )
            e.half [k / 3][k % 3] = box [k / 3 * 4 + k % 3];

          e.round = ClassOf (shape).starts_with (".?AVCylinderArea@");

          e.pos = { box [12], box [13], box [14] };
          to.push_back (e);
        }
      };

      read (lane.boxes);

      // (And a second group of shapes, at +2A0h as the first at +4A0h: in there the view is from above and nobody
      //   is held, exe+3a294d.  Pascal's village is one such zone, down to the grass below it: no way over that)
      if (Peek (c.act + 0x2C8, shapes) && shapes.count <= 64)
        read (lane.loose);

      if (! lane.boxes.empty ())
        lanes.push_back (std::move (lane));
    }
  }

  void
  HoldLine_Detour (uintptr_t player, uintptr_t curve)
  {
    HoldLine_Original (player, curve);

    vec_s        p;
    const double now = Now ();

    if (! runner.unaided || curve == 0 || ! Peek (player + obj_pos, p))
      return;

    {
      std::scoped_lock hold (held_line.lock);

      if (held_line.curve == curve && now - held_line.at < (held_line.points.empty () ? 2.0 : 60.0) &&
            (held_line.points.empty () || std::any_of (held_line.points.begin (), held_line.points.end (), [&](const vec_s& o) { return Flat (o, p) < 2.5f; })))
        return;
    }

    auto points = LinePlaces (curve, p);

    std::scoped_lock hold (held_line.lock);

    held_line.curve  = curve;
    held_line.at     = now;
    held_line.points = std::move (points);

    KeepLine (held_line.points);
  }

  // How far a place is to the left or right of that line.  (Nothing past its ends)
  float
  LineOff (const std::vector <vec_s>& points, const vec_s& p, vec_s* on, bool* past)
  {
    float best = 1e9f, off = 0.0f;

    if (past != nullptr)
      *past = true;

    for ( size_t i = 0 ; i + 1 < points.size () ; ++i )
    {
      const auto& a = points [i];
      const auto& b = points [i + 1];

      const float dx = b.x - a.x, dz = b.z - a.z, len = std::max (std::hypot (dx, dz), 0.01f);
      const float t  = ((p.x - a.x) * dx + (p.z - a.z) * dz) / (len * len), at = std::clamp (t, 0.0f, 1.0f);
      const float d  = std::hypot (p.x - a.x - dx * at, p.z - a.z - dz * at);

      if (d < best)
      {
        best = d;
        off  = (i == 0 && t < 0.0f) || (i + 2 == points.size () && t > 1.0f) ? 0.0f : d;

        if (past != nullptr)
          *past = (i == 0 && t < 0.0f) || (i + 2 == points.size () && t > 1.0f);

        if (on != nullptr)
          *on = off == 0.0f ? p : vec_s { a.x + dx * at, p.y, a.z + dz * at };
      }
    }

    return off;
  }

  // Whether the game keeps the player on a line now: exe+4f0b90 says so each frame, for 0.2 s, and which.  (Not
  //   in every view from the side: in Pascal's village the player goes where they want, and the robot took
  //     it for a line there.  Walls in front of every ladder, and no way out of the village)
  bool
  Held (void)
  {
    float left = 0.0f;

    return Peek (reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) + 0x16F30, left) && left > 0.0f && left < 1.0f;
  }

  // ... and which way that goes, of length 1.  (The line itself tells; not every such view says so: in the Forest
  //   Castle's hall nothing did, and the robot looked for ways to its left and right for half an hour)
  bool
  RailWay (float& x, float& z)
  {
    x = z = 0.0f;

    if (! Held ())
      return false;

    {
      std::scoped_lock hold (held_line.lock);

      float best = 2.5f;

      for ( size_t i = 0 ; i + 1 < held_line.points.size () ; ++i )
      {
        const auto& a = held_line.points [i];
        const auto& b = held_line.points [i + 1];

        if (const float d = std::min (Flat (a, robot.pos), Flat (b, robot.pos)), len = Flat (a, b); d < best && len > 0.1f)
        {
          best = d;
          x    = (b.x - a.x) / len;
          z    = (b.z - a.z) / len;
        }
      }
    }

    if (x == 0.0f && z == 0.0f && Now () - side_at < 0.2)
    {
      const float rx = rail_x, rz = rail_z, len = std::hypot (rx, rz);

      if (len > 0.5f)
      {
        x = rx / len;
        z = rz / len;
      }
    }

    return x != 0.0f || z != 0.0f;
  }

  // In a view from the side the game can keep the player on a line, a rail, and says each frame which way that
  //   goes: to its left and right there are walls, every three metres of it.  (Whether it wants off it)
  bool
  OnRail (const vec_s& next)
  {
    static vec_s last;
    static bool  fresh = false;            // more of it than the last look for a way knew

    float           x = 0.0f, z = 0.0f;
    constexpr float d = 1.0f;

    if (! RailWay (x, z))
      return false;

    // (The line itself is known: another way only if this one was looked for without it)
    {
      std::scoped_lock hold (held_line.lock);

      if (! held_line.points.empty ())
        return way.lanes.empty () && way.rail.empty () && LineOff (held_line.points, next) > 1.0f;
    }

    if (Flat (last, robot.pos) > 3.0f || std::abs (last.y - robot.pos.y) > 1.5f)
    {
      last  = robot.pos;
      fresh = true;

      for ( const float side : { 1.0f, -1.0f } )
      {
        const wall_s w { robot.pos, side * z / d, side * -x / d, 14, 2.5f, 1.3f };

        AddWall (w);
        Learn   (std::format ("wall\t{:.2f}\t{:.2f}\t{:.2f}\t{:.3f}\t{:.3f}\t{}\t{:.1f}\t{:.1f}", w.at.x, w.at.y, w.at.z, w.x, w.z, w.n, w.wide, w.off));
      }
    }

    const float dx = next.x - robot.pos.x, dz = next.z - robot.pos.z;

    return std::abs (dx * z - dz * x) / d > 1.3f && std::abs (dx * x + dz * z) / d < 1.0f && std::exchange (fresh, false);
  }

  // Whether the next few steps of its way are none any more: what it knew of the ground is from before.
  //   (The Amusement Park's gate, there only once she is near: the way led through it, for two minutes)
  //   (A rope bridge swings, and each look finds it elsewhere: after three such looks at about the same
  //     place it goes on as it is for a while)
  bool
  Changed (void)
  {
    static std::vector <std::pair <double, vec_s>> looks;

    const double now = Now ();

    std::erase_if (looks, [&](const auto& l) { return now - l.first > 40.0; });

    if (std::count_if (looks.begin (), looks.end (), [&](const auto& l) { return Flat (l.second, robot.pos) < 12.0f; }) >= 3)
      return false;

    // (As the search for a way sees it: with the others, walls no one sees count from both sides)
    struct kinds_s { uint32_t was = std::exchange (ray_kinds, 1U); ~kinds_s (void) { ray_kinds = was; } } kinds;

    for ( size_t i = std::max <size_t> (way.at, 1) ; i < std::min (way.at + 7, way.path.size ()) ; ++i )
    {
      const auto& a = way.path [i - 1];
      const auto& b = way.path [i];
      const float d = Flat (a.pos, b.pos);

      spot_s to;

      if (b.climb != -1 || d < 0.1f)
        continue;

      if (b.leap ? d > 0.7f && ! LeapClear (a.pos, b.pos, d) : d < 1.6f && ! StepTo (a.pos, b.pos.x, b.pos.z, to))
      {
        // (Something low right where it lands: the crates on the landing below the silo's ring, in the abandoned
        //   factory.  The only way back from there was given up for them)
        if (b.leap && runner.unaided && d > 4.0f && Flat (leap_hit, b.pos) < 1.5f && std::abs (leap_hit.y - b.pos.y) < 1.2f)
          continue;

        looks.push_back ({ now, robot.pos });

        if (gone_steps.size () < 200)
          gone_steps.push_back ({ a.pos, b.pos });

        robot.gone = std::format ("{} from {} to {}", b.leap ? "leap" : "step", Text (a.pos), Text (b.pos));
        return true;
      }
    }

    return false;
  }

  // The level of the enemies a side quest brought, where that was too much for the player's: by quest
  std::unordered_map <uint32_t, int> quest_level;

  void
  LearnMissed (const vec_s& from, const vec_s& to)
  {
    way.missed.push_back ({ from, to });

    if (Ill ())
      return;

    Learn (std::format ("leap\t{:.2f}\t{:.2f}\t{:.2f}\t{:.2f}\t{:.2f}\t{:.2f}", from.x, from.y, from.z, to.x, to.y, to.z));
  }

  // (Each place no more than three times, each leap once: a second miss now, and it is not tried again)
  void
  Recall (void)
  {
    static bool done = false;

    if (! runner.fair || std::exchange (done, true))
      return;

    if (FILE* f = _wfopen (LearnedFile ().c_str (), L"r") ; f != nullptr)
    {
      char line [160] = { };

      while (fgets (line, sizeof (line), f) != nullptr)
      {
        vec_s  a, b;
        wall_s w;

        if (sscanf (line, "wall\t%f\t%f\t%f\t%f\t%f\t%d\t%f\t%f", &w.at.x, &w.at.y, &w.at.z, &w.x, &w.z, &w.n, &w.wide, &w.off) >= 5)
        {
          if (w.wide == 6.0f)              // (The sides of a rail, from before: 6 m past its end was too much)
          {
            w.wide = 2.5f;
            w.n    = 14;
          }

          AddWall (w);
        }

        else if (int n = 0; sscanf (line, "line\t%d\t%f\t%f\t%f", &n, &a.x, &a.y, &a.z) == 4)
        {
          std::scoped_lock hold (held_line.lock);

          if (n == 0)
            held_line.all.emplace_back ();

          if (! held_line.all.empty ())
            held_line.all.back ().push_back (a);

          held_line.kept = held_line.all.size ();
        }

        else if (unsigned quest = 0, level = 0; sscanf (line, "quest\t%x\t%u", &quest, &level) == 2)
          quest_level [quest] = static_cast <int> (level);

        else if (sscanf (line, "stuck\t%f\t%f\t%f", &a.x, &a.y, &a.z) == 3)
        {
          if (int& n = way.bad [CellOf (a)]; n < 3)
            n++;
        }

        else if (sscanf (line, "leap\t%f\t%f\t%f\t%f\t%f\t%f", &a.x, &a.y, &a.z, &b.x, &b.y, &b.z) == 6 &&
                 std::none_of (way.missed.begin (), way.missed.end (), [&](const auto& l)
                 { return std::abs (l.first .y - a.y) < 2.0f && Flat (l.first,  a) < 3.0f && std::abs (l.second.y - b.y) < 2.0f && Flat (l.second, b) < 2.5f; }))
        {
          way.missed.push_back ({ a, b });
        }
      }

      fclose (f);
    }

    Say (std::format ("knows {} places it got stuck at and {} leaps it missed from earlier runs", way.bad.size (), way.missed.size ()));
  }

  // In a large zone, anywhere
  bool
  InZone (const aim_s& a, const vec_s& p)
  {
    return a.kind == aim_e::zone && a.wide > 0.0f && std::abs (p.x - a.pos.x) < a.wide && std::abs (p.z - a.pos.z) < a.deep && std::abs (p.y - a.pos.y) < a.tall;
  }

  float
  Left (const vec_s& p)
  {
    // (Into a large zone, the nearest of it: over the City Ruins' rooftop one spans 80 m, its middle in the
    //   air, and the robot looked for a way to that for 20 s, and went elsewhere)
    if (way.wide > 0.0f)
      return std::hypot (std::max (0.0f, std::abs (p.x - way.to.x) - way.wide), std::max (0.0f, std::abs (p.z - way.to.z) - way.deep_)) +
             std::max (0.0f, std::abs (p.y - way.mid) - way.tall) * 1.5f;

    // (Unaided: a floor higher or lower is further than it looks.  In the Forest Castle the marker is 43 m above
    //   the ground floor and the way to it 500 m long, by the ladders at the far end, and the robot stood
    //     right below it and looked for a way from there, again and again)
    //   (A marker can hang a bit higher.  In the City Ruins' crater one is 2.4 m over the ground: the search had
    //     its place in no time, took it for none and went on for two minutes)
    return Flat (p, way.to) + std::max (0.0f, std::abs (p.y - way.to.y) - (way.exact ? 1.0f : runner.unaided && p.y < way.to.y ? 3.2f : 2.0f)) * (runner.unaided ? 2.0f : 1.0f);
  }

  // Back on the way it had to there before something else came up: the place of it to go to first.  (In the
  //   crater in the City Ruins each search took 12 to 46 s, and one began after each thing it picked up)
  bool
  KeptWay (const vec_s& to, kept_way_s& kept, size_t& at)
  {
    if (! runner.unaided || kept_way.path.empty () || Flat (kept_way.to, to) > 5.0f)
      return false;

    kept = std::exchange (kept_way, { });

    if (Now () - kept.at > 240.0 || kept.ladders.size () != ladders.size ())
      return false;

    for ( size_t i = 0 ; i < ladders.size () ; ++i )
    {
      if (Flat (ladders [i].low, kept.ladders [i].low) > 0.5f)
        return false;
    }

    float least = 30.0f;

    for ( size_t i = 0 ; i + 20 < kept.path.size () && i < 200 ; ++i )
    {
      const auto& p = kept.path [i];
      const auto& q = kept.path [i + 1];

      if (p.leap || p.climb >= 0 || q.leap || q.climb >= 0 || way.bad.contains (CellOf (p.pos)))
        continue;

      if (const float d = Flat (p.pos, robot.pos) + 3.0f * std::abs (p.pos.y - robot.pos.y); d < least)
      {
        least = d;
        at    = i;
      }
    }

    return least < 30.0f;
  }

  bool Walkable (const vec_s& p);

  bool Racing  (void);
  bool RaceWay (void);

  void
  StartWay (const vec_s& to)
  {
    Recall ();

    if (runner.unaided && ! way.back && (way.kind == static_cast <int> (aim_e::goal) || way.kind == static_cast <int> (aim_e::quest)) &&
          (way.whole || way.leg || way.at + 80 < way.path.size ()) && way.at + 40 < way.path.size () && Flat (way.to, to) > 5.0f)
      kept_way = { way.to, { way.path.begin () + way.at, way.path.end () }, way.ladders, way.whole, way.leg, Now () };

    kept_way_s kept;
    size_t     kept_at = 0;
    const bool resumes = KeptWay (to, kept, kept_at);

    auto bad = std::move (way.bad); auto missed = std::move (way.missed); auto walls = std::move (way.walls);

    // The last look gave up on the same way: a longer one (the nearest place it knew was a dead end)
    const bool   again = Flat (way.to, to) < 5.0f && way.state != way_s::looking && ! way.whole && way.spots.size () > way.most;
    const size_t most  = again ? std::min <size_t> (way.most * 3, 120000) : Flat (way.to, to) < 5.0f ? way.most : runner.unaided ? 120000 : way_s { }.most;

    way       = { };
    way.bad   = std::move (bad);
    way.missed = std::move (missed);
    way.walls = std::move (walls);
    way.to    = to;
    way.most  = robot.item != 0 && robot.item == robot.aim.id ? (robot.errand.radius > 0.0f ? 8000 : 1500) : most;
    way.begun = Now ();
    way.kind  = static_cast <int> (robot.aim.kind);

    way.grounded = InStore (true);

    if (RaceWay ())
    {
      robot.race_lost = 0.0;
      return;
    }

    // (In a race no other search at once: up on a step it knew no place about, and the search led it into a corner for 6 s)
    if (Racing ())
    {
      if (robot.race_lost == 0.0)
        robot.race_lost = Now ();

      if (Now () - robot.race_lost < 1.5)
        return;
    }

    // (Close to a marker in the air: there may be no way to it)
    if (const auto a = robot.aloft.find (robot.aim.id); runner.unaided && robot.aim.kind == aim_e::goal && a != robot.aloft.end () && a->second.second && Flat (to, robot.pos) < 45.0f)
      way.most = std::min <size_t> (way.most, 20000);

    // (Far from here, and it knows a way that is shut for the moment: no search through half of the city, that ends where the
    //   ground is not loaded)
    if (runner.unaided && Now () - robot.known_bad < 45.0 && Flat (to, robot.pos) > 150.0f)
      way.most = std::min <size_t> (way.most, 12000);

    // The lines of the cameras, each where it counts.  (And the one it is held to now, if it is none of them)
    if (runner.unaided)
    {
      way.lanes = lanes;

      if (! lanes.empty () && Held ())
      {
        std::scoped_lock hold (held_line.lock);

        if (held_line.points.size () >= 3 && LineOff (held_line.points, robot.pos) < 2.0f &&
              std::none_of (lanes.begin (), lanes.end (), [](const lane_s& l) { return l.curve == held_line.curve; }))
          way.lanes.push_back ({ 0, held_line.curve, held_line.points, { { robot.pos, { { 40.0f, 0.0f, 0.0f }, { 0.0f, 12.0f, 0.0f }, { 0.0f, 0.0f, 40.0f } } } } });
      }
    }

    // (To the bottom of a hole.  A fall takes no health, however deep)
    if (runner.unaided && robot.pos.y - to.y > 25.0f)
    {
      way.drop = std::clamp (robot.pos.y - to.y + 8.0f, 30.0f, 90.0f);

      if (way.drop > ground.drop + 5.0f)
      {
        ground.drop = way.drop;
        ground.leaps.clear ();
      }
    }

    if (const float dx = robot.look.x - robot.cam.x, dz = robot.look.z - robot.cam.z, d = std::hypot (dx, dz); runner.unaided && d > 0.01f && SeenFromSide ())
    {
      way.side     = true;
      way.deep [0] = dx / d;
      way.deep [1] = dz / d;

      if (float x = 0.0f, z = 0.0f; ! way.lanes.empty ())
        ;

      else if (RailWay (x, z))
      {
        way.line [0] = x;
        way.line [1] = z;

        std::scoped_lock hold (held_line.lock);

        if (LineOff (held_line.points, robot.pos) < 2.0f)
        {
          way.rail  = held_line.points;
          way.rails = held_line.all;
        }
      }
    }

    if (runner.unaided)
    {
      way.ladders = ladders;

      if (way.begun - ground.begun > 900.0 || ground.steps.size () > 1500000)
        ground.clear (way.begun);

      else if (way.begun - ground.fresh > 180.0)
        ground.refresh (way.begun);
    }

    if (runner.unaided && robot.aim.kind == aim_e::zone && Flat (robot.aim.pos, to) < 0.5f)
    {
      way.wide  = robot.aim.wide;
      way.deep_ = robot.aim.deep;
      way.tall  = std::max (0.5f, robot.aim.tall - 1.0f);
      way.mid   = robot.aim.pos.y;           // (Its place to go to is on the ground, not in its middle)

      // (Over one already, or beside: that one waits for a fall, there may be no way.  The City Ruins'
      //   rooftop: 20 s of looking, 55,000 places)
      if (way.wide > 0.0f && std::abs (robot.pos.x - to.x) < way.wide + 15.0f && std::abs (robot.pos.z - to.z) < way.deep_ + 15.0f && robot.pos.y - way.mid > way.tall + 4.0f)
        way.most = std::min <size_t> (way.most, 8000);
    }

    way.far_off = Left (robot.pos);

    // (A few metres off: if there is a way at all, it is not a long one.  In the Bunker's Command Room, 4 m from the
    //   transport, it looked at 120,000 places for most of a minute)
    if (runner.unaided && ! again && way.far_off < 12.0f)
      way.most = std::min <size_t> (way.most, 15000);

    // (Legs that brought it no nearer: a dead end, so it looks further before the next.  Round the Amusement
    //   Park's shut gate: from it to the roof beside it, which is nearer, and down again, over and over)
    if (runner.unaided && way.far_off > 110.0f)
    {
      if (Flat (robot.leg_to, to) > 5.0f || way.far_off < robot.leg_left - 50.0f)
      {
        robot.leg_to   = to;
        robot.leg_left = way.far_off;
        robot.leg_bad  = 0;
      }

      way.leg_from = robot.leg_bad == 0 ? 12000 : robot.leg_bad == 1 ? 40000 : 110000;
    }

    // (Nor in a tall house, where all that is far is how high up it is: the first part ended below the marker)
    if (runner.unaided && Flat (robot.pos, to) < 110.0f)
      way.leg_from = 1000000;

    // (And someone in a village, who only has something to say: not the whole of it for that.  Up on a platform with a
    //   big machine, the place where that one stands is no place to stand on: 80 s for each look)
    if (runner.unaided && robot.aim.kind == aim_e::person && ! again)
      way.most = std::min <size_t> (way.most, 20000);

    // (The zone inside the machines' tower, behind its shut door: it hacks that from outside.  120,000 places, and it stood
    //   there for four minutes at 120 FPS, for eleven at 60.  By its place: its name isn't always the same)
    if (runner.unaided && robot.aim.kind == aim_e::zone && std::hypot (to.x - 164.9f, to.y + 66.4f, to.z - 351.6f) < 3.0f)
      way.most = std::min <size_t> (way.most, 4000);

    // (In the City Ruins it stood one floor below such a place, jumped at the ceiling, and took that for the way)
    way.exact   = runner.unaided && KnownPlace (to);
    way.someone = runner.unaided && (robot.aim.kind == aim_e::goal || robot.aim.kind == aim_e::quest || robot.aim.kind == aim_e::person) &&
                    std::any_of (robot.names.begin (), robot.names.end (), [&](const auto& n) { return Flat (n.second, to) < 0.6f && std::abs (n.second.y - to.y) < 1.0f; });

    if (RayFunction () == nullptr)
      return;

    if (resumes)
    {
      const vec_s on = kept.path [kept_at].pos;

      if (Flat (on, robot.pos) < 3.0f && std::abs (on.y - robot.pos.y) < 1.0f && Walkable (on))
      {
        way.path.assign (kept.path.begin () + kept_at, kept.path.end ());

        way.whole = kept.whole;
        way.leg   = kept.leg;
        way.state = way_s::found;

        return;
      }

      way.rest.assign (kept.path.begin () + kept_at + 1, kept.path.end ());

      way.to       = on;
      way.goal     = to;
      way.back     = true;
      way.rest_leg = ! kept.whole;
      way.most     = 6000;
    }

    spot_s first;
    first.pos = robot.pos;

    way.spots.push_back (first);
    way.cells.emplace   (CellOf (first.pos), 0);
    way.open.push       ({ Flat (first.pos, to), 0 });
    way.state = way_s::looking;
  }

  // Unaided, stuck on a way that goes all the way: around that place and back to it, a few metres on.  (All
  //   anew took 10 s in the prologue factory, for each bump)
  bool
  BackToWay (void)
  {
    // (Or a good deal of it: in the Forest Castle 500 steps, and 40 s of standing still for each piece of rubble)
    if (! runner.unaided || way.state != way_s::found || (! way.whole && way.at + 60 > way.path.size ()))
      return false;

    const bool whole = way.whole;

    for ( size_t i = way.at + 4 ; i + 1 < way.path.size () && i < way.at + 40 ; ++i )
    {
      const auto& p = way.path [i];

      if (way.path [i + 1].leap || p.leap || way.path [i + 1].climb >= 0 || p.climb >= 0 || Flat (p.pos, robot.pos) < 4.0f || way.bad.contains (CellOf (p.pos)))
        continue;

      std::vector <spot_s> rest (way.path.begin () + i + 1, way.path.end ());
      const vec_s          goal = way.to, on = p.pos;

      way.to = on;                        // (The same place: no more places than told)
      StartWay (on);

      way.most = 6000;
      way.rest = std::move (rest);
      way.goal = goal;
      way.back = true;

      way.rest_leg = ! whole;

      return true;
    }

    return false;
  }

  // Goes on with the search for some milliseconds
  void
  LookForWay (double ms)
  {
    const double begin = Now ();
    int          last  = -1;

    struct kinds_s { uint32_t was = std::exchange (ray_kinds, runner.unaided ? 1U : 7U); ~kinds_s (void) { ray_kinds = was; } } kinds;

    for ( int n = 0 ; ; ++n )
    {
      if (n % 8 == 7 && Now () - begin > ms / 1000.0)
      {
        way.secs += Now () - begin;
        return;
      }

      if (way.open.empty () || way.spots.size () > way.most)
        break;

      // (A long way in the open: once there is a place a good deal nearer, to there first.  From the City
      //   Ruins' rooftop to the Resistance Camp, 390 m, it stood still three times for 45 s, looking at
      //     120,000 places each time)
      if (runner.unaided && ! way.back && way.far_off > 110.0f && way.spots.size () > way.leg_from &&
            Left (way.spots [way.nearest].pos) < way.far_off - std::min (70.0f, way.far_off - 40.0f) &&
            //   (Not one that is near but for a few floors.  Far off and further down, the bottom of the City Ruins' crater:
            //     to its edge first)
            (std::abs (way.spots [way.nearest].pos.y - way.to.y) * 2.0f < Left (way.spots [way.nearest].pos) * 0.4f + 10.0f ||
              (way.to.y < robot.pos.y - 20.0f && Flat (way.spots [way.nearest].pos, way.to) > 90.0f)))
      {
        way.leg = true;
        robot.leg_bad++;
        break;
      }

      const int i = way.open.top ().second;
      way.open.pop ();

      // (Its turn to be leapt from)
      if (i < 0)
      {
        Leaps (~i);
        continue;
      }

      if (way.spots [i].closed)
        continue;

      way.spots [i].closed = true;

      const spot_s s = way.spots [i];

      if (Left (s.pos) < Left (way.spots [way.nearest].pos))
        way.nearest = i;

      // (To someone, over a counter too: as near as they are talked to, from any side.  The Resistance
      //   Camp's supply trader: the way behind his stall goes over the camp's boxes, 65 m for 15)
      //   (No wall in between: a counter has nothing at the height of a head.  On a roof in the City Ruins it stood outside the
      //     wall of the room where the client of q640 is, 1.9 m from them, the door on the other side)
      if (Left (s.pos) < 1.0f || (way.someone && Flat (s.pos, way.to) < 2.3f && std::abs (s.pos.y - way.to.y) < 1.0f &&
                                    ! (runner.unaided && Ray ({ s.pos.x, s.pos.y + 1.6f, s.pos.z }, { way.to.x, way.to.y + 1.6f, way.to.z }))))
      {
        last = i;
        break;
      }

      bool edge = false;

      // (Unaided: on the grid, and what an earlier search found out)
      const auto step_to = [&](int d, float dx, float dz, spot_s& to) -> bool
      {
        if (! runner.unaided)
          return StepTo (s.pos, s.pos.x + dx, s.pos.z + dz, to, s.cost);

        const float x = ground.grid (s.pos.x) + dx, z = ground.grid (s.pos.z) + dz;

        if (std::hypot (x - s.pos.x, z - s.pos.z) < 0.1f)
          return false;

        if (i == 0)
          return StepTo (s.pos, x, z, to, s.cost);

        auto& k = ground.steps [ground.key (s.pos, d)];

        if (k.pos.x == x && k.pos.z == z && (k.state != 2 || Known (k.pos, s.cost + k.cost)))
        {
          to.pos  = k.pos;
          to.cost = k.cost;
          to.jump = k.jump;
          to.from = k.state == 2 ? -2 : to.from;

          return k.state != 0;
        }

        const bool ok = StepTo (s.pos, x, z, to, s.cost);

        k = { { x, to.pos.y, z }, to.cost, static_cast <uint8_t> (! ok ? 0 : to.from == -2 ? 2 : 1), to.jump };

        return ok;
      };

      for ( int d = 0 ; d < (i == 0 && runner.unaided ? 9 : 8) ; ++d )
      {
        static constexpr float step [9][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 }, { 0, 0 } };

        spot_s to;

        if (! step_to (d, step [d][0], step [d][1], to) || (runner.unaided && SeenWall (s.pos, to.pos, 0.3f, 1.6f)) || EndsBetween (s.pos, to.pos))
        {
          edge = true;
          continue;
        }

        edge = edge || to.pos.y < s.pos.y - 2.0f;

        if (to.from == -2 || (to.pos.y < s.pos.y - 2.0f && Railed (s.pos)))
          continue;

        //   (Not across a flight of stairs: from its top landing it cut the corner to the next flight, past
        //     the post between the two, and slid back down the first)
        if (way.side)
          to.cost += Deep (s.pos, to.pos) * (to.jump ? 20.0f : std::abs (to.pos.y - s.pos.y) > 0.12f ? 30.0f : 6.0f) *
                       (runner.unaided && way.rail.empty () ? 0.1f : 1.0f); // (Free to: the Forest Castle's hall is 20 m deep)

        if (OffRail (s.pos, to.pos))
          continue;

        to.cost += Walled (s.pos, to.pos);

        const uint64_t cell = CellOf (to.pos);

        if (const auto bad = way.bad.find (cell); bad != way.bad.end ())
          to.cost += 25.0f * bad->second;

        // (Not past the top of a ladder: it takes the player.  On Engels it came up one, walked over its top,
        //   hung on it again and climbed it 30 times)
        for ( const auto& l : way.ladders )
        {
          if (const float d_ = Flat (to.pos, l.top) ; d_ < 1.5f && d_ < Flat (s.pos, l.top) && std::abs (to.pos.y - l.top.y) < 1.5f)
            to.cost += 40.0f;

          // (Nor right past its foot, where it takes the player as well)
          else if (const float f_ = Flat (to.pos, l.low) ; runner.unaided && f_ < 1.1f && f_ < Flat (s.pos, l.low) && std::abs (to.pos.y - l.low.y) < 1.5f)
            to.cost += 20.0f;
        }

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

      if (! way.ladders.empty ())
      {
        Climbs (i);

        if (runner.unaided)
          Descends (i);
      }

      // (Leaps only where the way around is over 25 m longer, or there is none)
      if (edge && runner.unaided)
        way.open.push ({ s.cost + Left (s.pos) * 1.3f + 25.0f, ~i });
    }

    way.secs += Now () - begin;
    way.whole = last >= 0;

    // (Back to the way it was on: none, so all anew)
    if (way.back && ! way.whole)
    {
      const vec_s goal = way.goal;

      way.most = 120000;
      StartWay (goal);
      return;
    }

    // (None with what it knew from before: things may have changed.  The next one looks at other places)
    if (runner.unaided && ! way.whole && ! way.leg && way.most > 1500)
    {
      ground.shift = (ground.shift + 1) % 3;

      if (way.begun - ground.begun > 30.0)
      {
        const vec_s to = way.to;

        ground.clear (Now ());
        StartWay     (to);
        return;
      }

      GroundDump ();
    }

    for ( int i = way.whole ? last : way.nearest ; i >= 0 ; i = way.spots [i].from )
      way.path.push_back (way.spots [i]);

    std::reverse (way.path.begin (), way.path.end ());

    if (way.back)
    {
      way.path.insert (way.path.end (), way.rest.begin (), way.rest.end ());
      way.to   = way.goal;
      way.back = false;
      way.rest.clear ();

      if (std::exchange (way.rest_leg, false))
      {
        way.whole = false;
        way.leg   = true;
      }
    }

    // (Its places are on a grid, the player on the line)
    if (! way.lanes.empty ())
    {
      for ( size_t i = 1 ; i < way.path.size () ; ++i )
      {
        auto& p   = way.path [i];
        float off = 0.0f;

        if (const auto lane = p.climb == -1 ? LaneAt (p.pos, &off) : nullptr; lane != nullptr && off < 1.0f)
        {
          vec_s on;

          LaneOff (*lane, p.pos, &on);
          p.pos = on;
        }
      }
    }

    else if (! way.rail.empty ())
    {
      for ( size_t i = 1 ; i < way.path.size () ; ++i )
      {
        auto& p = way.path [i];

        if (vec_s on; p.climb == -1 && Flat (p.pos, way.path [0].pos) < 60.0f && LineOff (way.rail, p.pos, &on) < 1.0f)
          p.pos = on;
      }
    }

    way.at    = 0;
    way.state = way_s::found;

    way.cells.clear ();
    way.open = { };
  }

  // Marks in the flight units' hangar, and where its door is on the Bunker's ring
  constexpr uint32_t hangar_marks [] = { 0xE681A18D, 0x1BC5FAF0, 0x7F5C50E9 };
  constexpr vec_s    hangar_far      = { -33.65f, 0.0f, -42.9f };

  // A turn by the ring's, or back
  vec_s
  RingTurn (const vec_s& v, bool back)
  {
    const float x = ring.q [0], y = ring.q [1], z = ring.q [2], w = ring.q [3];
    const float m [3][3] = { { 1.0f - 2.0f * (y * y + z * z), 2.0f * (x * y - z * w),        2.0f * (x * z + y * w)        },
                             { 2.0f * (x * y + z * w),        1.0f - 2.0f * (x * x + z * z), 2.0f * (y * z - x * w)        },
                             { 2.0f * (x * z - y * w),        2.0f * (y * z + x * w),        1.0f - 2.0f * (x * x + y * y) } };

    const auto at = [&](int r, int c) { return back ? m [c][r] : m [r][c]; };

    return { at (0, 0) * v.x + at (0, 1) * v.y + at (0, 2) * v.z,
             at (1, 0) * v.x + at (1, 1) * v.y + at (1, 2) * v.z,
             at (2, 0) * v.x + at (2, 1) * v.y + at (2, 2) * v.z };
  }

  // Where a place of the ring is in the world now ...
  vec_s
  RingToWorld (const vec_s& local)
  {
    const vec_s t = RingTurn (local, false);

    return { ring.mid.x + t.x, ring.mid.y + t.y, ring.mid.z + t.z };
  }

  // ... and where a place of the world is on the ring
  vec_s
  RingLocal (const vec_s& p)
  {
    return RingTurn ({ p.x - ring.mid.x, p.y - ring.mid.y, p.z - ring.mid.z }, true);
  }

  // Where the ring is and how far it is turned, each frame
  void
  RingRead (void)
  {
    vec_s    mid;
    float    q [4] = { };
    uint32_t id    = 0;

    ring.on = ring.obj != 0 && Peek (ring.obj + obj_id, id) && id == 0xF1200 && Peek (ring.obj + obj_pos, mid) &&
              Peek (ring.obj + obj_turn, q) && std::isfinite (mid.x + mid.y + mid.z + q [0] + q [1] + q [2] + q [3]) &&
              std::abs (q [0] * q [0] + q [1] * q [1] + q [2] * q [2] + q [3] * q [3] - 1.0f) < 0.01f;

    if (ring.on)
    {
      ring.mid = mid;
      std::copy (std::begin (q), std::end (q), ring.q);
    }
  }

  // A place on the ring, from the level scripts' (the ring's own) or a character's (the world's)
  aim_s
  Ringed (aim_s a, bool scripts)
  {
    if (ring.on)
    {
      a.ringed = true;
      a.local  = scripts ? a.pos : RingLocal (a.pos);
      a.pos    = RingToWorld (a.local);
    }

    return a;
  }

  // The way round the ring to what the robot goes for, where that is more than 3 m round: out of a
  //   room to the corridor first, by the path search (a way along the ring's axis does not turn it),
  //     then along the corridor 10 m on at a time; the distance round as dist.  At the place round it,
  //       the path search again: the rooms and passages off the corridor go along the axis.  (The ring
  //         turns under the player as she walks, and the places of the world on the way never came
  //           nearer: the path search found some 300 places around her, and the robot gave up)
  enum class ring_e { none, along, out };

  int RingLevel (const vec_s& local);

  //   via: a place on the ring to go to instead
  ring_e
  RingWay (vec_s& next, float& dist, const vec_s* via = nullptr)
  {
    // The middle of the corridor along the axis (the ring's own z): the doors across the corridor are
    //   there, the rooms' doors 3.5 m aside (9S's room: -6.8, the passage below: -7)
    constexpr float corridor = -3.3f;

    if (! ring.on)
      return ring_e::none;

    const vec_s me = RingLocal (robot.pos),
                it = via != nullptr ? *via : robot.aim.ringed ? robot.aim.local : RingLocal (robot.aim.pos);
    const float r  = std::hypot (me.x, me.y);

    // On the corridor's floor, 46.4 m out, or a room's beside it (9S's: 44.7); else in another part of
    //   the ring, 20 to 70 m out and within 80 m along its axis (the command room: 55 m out, 47 m along;
    //     the hangar's deck: 33.7 m out), or not in it at all
    const bool on_floor = std::abs (r - 46.4f) <= 2.5f;

    if (! on_floor && (r < 20.0f || r > 70.0f || std::abs (me.z) > 80.0f))
      return ring_e::none;

    const float from = std::atan2 (me.y, me.x);
    float       turn = std::remainder (std::atan2 (it.y, it.x) - from, 6.2831853f);

    // (A locked door on the shorter way: the other way round.  One on each: to where the story waits for the player before them,
    //   and it opens the next, or up to the nearer one.  In the attack on the Bunker the hangar's lift is 90 degrees from the
    //     command room's, and the robot stood before the locked door on that side.  The way there is the other 270)
    ring.barred = false;

    if (on_floor && ! ring.shut.empty ())
    {
      constexpr float whole = 6.2831853f;

      const auto door = [&](float way)
      {
        float next_one = 2.0f * whole;

        for ( const float a : ring.shut )
        {
          const float d = std::remainder (a - from, whole) * std::copysign (1.0f, way);
          next_one      = std::min (next_one, d < 0.0f ? d + whole : d);
        }

        return next_one;
      };

      const auto open  = [&](float way) { return std::abs (way) < door (way); };
      const auto other = [&](float way) { return way - std::copysign (whole, way); };

      if (! open (turn))
      {
        if (open (other (turn)))
          turn = other (turn);

        else
        {
          float to = 0.0f;

          for ( const float a : ring.leads )
            for ( const float way : { std::remainder (a - from, whole), other (std::remainder (a - from, whole)) } )
              if (open (way) && (to == 0.0f || std::abs (way) < std::abs (to)))
                to = way;

          if (to == 0.0f)
            to = door (-1.0f) < door (1.0f) ? -std::max (door (-1.0f) - 2.0f / r, 0.001f) : std::max (door (1.0f) - 2.0f / r, 0.001f);

          turn        = to;
          ring.barred = true;
        }
      }
    }

    const float arc = std::abs (turn) * r;

    // (What it goes for in the same part, as far out and near along the axis: the path search)
    //   (And from the passage at the command room's lift down to its operators, 5 m aside)
    //   (And all through the command room, 45 m long: from its lift's far side to the Commander)
    if ((arc < 3.0f && ! ring.barred) || (RingLevel (me) == 1 && RingLevel (it) == 1) || (! on_floor && std::abs (std::hypot (it.x, it.y) - r) < 4.0f && std::abs (it.z - me.z) < 20.0f) ||
          (on_floor && me.z < -12.0f && it.z < -12.0f && arc < 20.0f && std::abs (std::hypot (it.x, it.y) - r) < 6.0f && std::abs (it.z - me.z) < 20.0f))
      return ring_e::none;

    dist = std::hypot (arc, it.z - me.z);

    if (! on_floor)
    {
      next = RingToWorld ({ 46.4f * std::cos (from), 46.4f * std::sin (from), corridor });
      return ring_e::out;
    }

    if (std::abs (me.z - corridor) > 3.0f)
    {
      next = RingToWorld ({ me.x, me.y, corridor });
      return ring_e::out;
    }

    const float step = std::copysign (std::clamp (arc, 1.0f, 10.0f) / r, turn);

    next = RingToWorld ({ r * std::cos (from + step), r * std::sin (from + step), me.z });

    return ring_e::along;
  }

  // The Bunker's levels: 0 the corridor with its rooms, and the passage to the command room's lift; 1 the
  //   command room, 8 m further out; 2 a hangar's deck, 13 m further in.  -1: none of them
  int
  RingLevel (const vec_s& local)
  {
    const float r = std::hypot (local.x, local.y);

    if (std::abs (r - 46.4f) <= 2.5f)
      return 0;

    // (Its operators sit 5 m over its floor, and there is only a ramp down to them, from the passage.  9S stood below 21O and
    //   found no way up)
    if (r > 49.0f && r < 62.0f && local.z < -12.0f && std::abs (std::remainder (std::atan2 (local.y, local.x) + 1.5707963f, 6.2831853f)) < 0.6f)
      return r < 52.5f && local.z > -40.0f ? 0 : 1;

    return r > 27.0f && r < 43.0f && local.z < -5.0f ? 2 : -1;
  }

  // To what it goes for on another level of the Bunker: into the lift, which goes by itself once everyone
  //   is in it, and stand still.  (The path search sees the doors to it shut, and found no way.)  From the
  //     corridor straight at it: its doors open for who comes near
  //   0: nothing of the kind.  1: 'to' is where to go, straight.  2: 'to' is where to go, by the path
  //     search.  3: stand still.  4: 'to' is the next place round the ring
  int
  Lift (double now, vec_s& to, float& dist)
  {
    constexpr float corridor = -3.3f;

    static constexpr struct { float turn, z, up, down, wide; int level; } lifts [] =
    {
      { -1.5707963f, -23.8f, 46.5f, 54.8f, 0.8f, 1 },        // the command room's (Ba1004)
      {  3.1415927f,  -7.4f, 46.4f, 33.8f, 0.5f, 2 },        // the hangars' (Ba1005)
      {  1.5707963f,  -7.4f, 46.4f, 33.8f, 0.5f, 2 },
    };

    auto& l = robot.lift;

    if (! ring.on || robot.aim.kind == aim_e::none || now < l.not_before)
    {
      l.id = -1;
      return 0;
    }

    const vec_s me   = RingLocal (robot.pos), it = robot.aim.ringed ? robot.aim.local : RingLocal (robot.aim.pos);
    const float r    = std::hypot (me.x, me.y);
    const int   from = RingLevel (me), goes = RingLevel (it);
    const auto  away = [&](float turn) { return std::remainder (turn - std::atan2 (me.y, me.x), 6.2831853f); };

    // In it: it goes, or not
    if (l.id >= 0 && l.aboard != 0.0)
    {
      if (std::abs (r - l.out) > 0.02f)
      {
        l.out   = r;
        l.moved = now;

        if (now - l.aboard > 0.5 && ! std::exchange (l.goes, true))
          Say ("the lift goes");
      }

      runner.moved = robot.best_at = now;

      if (l.goes ? now - l.moved < 0.8 : now - l.aboard < 8.0)
        return 3;

      if (l.goes)
      {
        Say (std::format ("is up or down the lift after {:.1f} s, at {}", now - l.aboard, Text (robot.pos)));

        way.state = way_s::none;
        l         = { .leaves = now, .left = l.id };
      }

      else
      {
        // (It waits for everyone: out of it, and in again)
        Say ("the lift does not go: out of it, and in again");

        l.aboard = 0.0;
        l.back   = now + 1.5;
      }
    }

    // Straight out of it: its door still opens, and the path search saw only the inside of it
    if (l.leaves != 0.0)
    {
      const auto& b    = lifts [l.left];
      const bool  high = std::abs (r - b.up) < 2.5f;

      if (now - l.leaves < 6.0 && std::abs (me.z - b.z) < 3.0f)
      {
        to   = RingToWorld ({ r * std::cos (b.turn), r * std::sin (b.turn), l.left == 0 ? (high ? -12.0f : -28.0f) : (high ? corridor : -12.0f) });
        dist = 9.0f - std::abs (me.z - b.z);

        runner.moved = now;
        return 1;
      }

      l.leaves  = 0.0;
      way.state = way_s::none;
    }

    if (from < 0 || goes < 0)
    {
      l.id = -1;
      return 0;
    }

    // Out of the passage from the command room's lift, to what is round the ring: straight through its doors
    const auto passage = [&]
    {
      if (from != 0 || me.z > -6.0f || std::abs (away (lifts [0].turn)) * r > 6.0f || r > 49.0f)
        return false;

      const bool in_line = std::abs (away (lifts [0].turn)) * r < 1.0f;

      to   = RingToWorld ({ 0.0f, -r, in_line ? corridor : me.z });
      dist = std::abs (me.z - corridor) + 6.0f;

      return true;
    };

    // (From one hangar to the other: up to the corridor first, too)
    const bool other = from == 2 && goes == 2 && std::abs (std::remainder (std::atan2 (me.y, me.x) - std::atan2 (it.y, it.x), 6.2831853f)) > 0.8f;

    // Down where the command room's operators sit, and what it goes for is not there: up the ramp beside the lift first.
    //   (The floor below the passage ends nearer to it, and 2B stood there after she had picked something up)
    if (from == 0 && r > 49.0f && ! (goes == 0 && std::hypot (it.x, it.y) > 49.0f))
    {
      l.id = -1;
      to   = RingToWorld ({ 46.4f * std::cos (lifts [0].turn), 46.4f * std::sin (lifts [0].turn), lifts [0].z + 2.8f });
      dist = std::hypot (away (lifts [0].turn) * r, me.z - lifts [0].z) + 20.0f;

      return 2;
    }

    if (from == goes && ! other)
    {
      l.id = -1;

      return it.z > -8.5f || std::abs (std::remainder (std::atan2 (it.y, it.x) - lifts [0].turn, 6.2831853f)) * r > 10.0f ? (passage () ? 1 : 0) : 0;
    }

    // Which: the command room has one, a hangar its own
    int id = 0;

    if (from != 1 && goes != 1)
    {
      const float where = from == 2 ? std::atan2 (me.y, me.x) : std::atan2 (it.y, it.x);

      id = std::abs (std::remainder (where - lifts [1].turn, 6.2831853f)) < 0.8f ? 1 : 2;
    }

    // (From a hangar to the command room: up to the corridor first)
    else if (from == 2)
      id = std::abs (away (lifts [1].turn)) < 0.8f ? 1 : 2;

    const auto& a = lifts [id];

    if (l.id != id)
    {
      l       = { };
      l.id    = id;
      l.since = now;

      Say (std::format ("what it goes for is on another level of the Bunker: to the lift {}", id == 0 ? "to the command room" : "of the hangar"));
    }

    // (Not for ever)
    if (now - l.since > 90.0)
    {
      Say (std::format ("did not get on the lift in 90 s, at {}", Text (robot.pos)));

      l            = { };
      l.not_before = now + 30.0;

      return 0;
    }

    if (id != 0 && passage ())
      return 1;

    const float out   = from == 0 ? a.up : a.down, aside = away (a.turn) * r;
    const auto  place = [&](float z) { return RingToWorld ({ out * std::cos (a.turn), out * std::sin (a.turn), z }); };

    dist = std::hypot (aside, me.z - a.z) + 3.0f;

    if (now < l.back)
    {
      to = place (from == 1 ? a.z - 4.0f : from == 0 ? a.z + 4.0f : a.z - 3.0f);
      return 1;
    }

    // In
    if (std::abs (aside) < a.wide && std::abs (me.z - a.z) < a.wide)
    {
      l.aboard = l.moved = now;
      l.out    = r;
      l.goes   = false;

      return 3;
    }

    if (from == 0 && me.z > -6.5f)
    {
      const vec_s before { a.up * std::cos (a.turn), a.up * std::sin (a.turn), corridor };

      if (float d = 0.0f ; std::abs (aside) > 3.0f)
      {
        const ring_e way_ = RingWay (to, d, &before);

        // (The fights on the way there take longer than that)
        if (! ring.shut.empty ())
          l.since = now;

        return way_ == ring_e::along ? 4 : 2;
      }

      // In front of its door first
      to = place (std::abs (aside) > 0.4f ? corridor : a.z);
      return 1;
    }

    // In a room, to the corridor first
    if (from == 0 && std::abs (aside) > 6.0f)
    {
      to = RingToWorld ({ me.x, me.y, corridor });
      return 2;
    }

    to = place (a.z);

    return from == 0 || std::hypot (aside, me.z - a.z) < 3.0f ? 1 : 2;
  }

  // The story waits to see someone hacked (not the kill)
  bool
  HacksLeft (void)
  {
    const double now = Now ();
    return std::any_of (robot.hacks.begin (), robot.hacks.end (), [&](const auto& e) { return now - e.second < 5.0; });
  }

  // The objective markers, and the zones something waits for the player in
  void
  ScanLevelScripts (std::set <uint32_t>& hit)
  {
    struct zone_s  { uint32_t  id; vec_s pos; float tall; bool story; float wide, deep, inner; };
    struct array_s { uintptr_t data, count;     };
    struct head_s  { uint32_t  id, flags, state; };

    static std::vector <zone_s>    zones;
    static std::vector <uintptr_t> items, acts;

    const uintptr_t list = LevelScripts ();
    array_s         all  = { };

    if (list == 0 || ! Peek (list, all) || all.count == 0)
      return;

    std::vector <uint32_t> jumps;

    // Areas the player is in, and those of them the story waits for the player to leave
    std::vector <std::pair <uint32_t, std::vector <robot_s::final_s>>> insides;
    std::set    <uint32_t>                                             leaves;

    zones.clear  ();
    ring.leads.clear ();
    ladders.clear ();
    path_curves.clear ();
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

      std::vector <uint32_t> outs;
      bool                   leads = false;    // on with the story: to a marker, or the next part

      // Areas that run, and those of them something is done about once the player has left them
      std::vector <std::pair <uint32_t, std::vector <robot_s::final_s>>> rings;
      std::vector <uint32_t>                                             lefts;

      const size_t first = zones.size ();
      uint32_t     before_jump = 0, before_goal = 0, before_open = 0;
      vec_s        opened;                     // Where something was opened, and the fights that brings are
      bool         story = false;
      size_t       sends = 0;                  // A bit for each of its zones: an AreaCommand the player is not in yet

      for ( const uintptr_t act : acts )
      {
        const std::string& type = ClassOf (act);
        head_s             h    = { };

        if (type.empty () || ! Peek (act + 0x18, h))
          continue;

        // (The Red Girls: after 80 of them "Do not destroy the enemy".  How far A2 gets with them goes up while enough are alive,
        //   and these bring the ones for that)
        if ((h.id == 0xCFE0529C || h.id == 0x292C211D || h.id == 0x70D15D86 || h.id == 0x6D4E1112 || h.id == 0xF81CCC0D) && runner.unaided && (h.flags & 0x600000) == 0x200000 &&
              type.starts_with (".?AVEnemyGenerator@"))
        {
          if (Now () - std::exchange (robot.spares, Now ()) > 5.0)
            Say ("the scene wants its enemies left alive: only keeps out of their way");
        }

        // (Its line, and whether it holds nobody to it)
        if (type.starts_with (".?AVPathCameraArea@") || type.starts_with (".?AVPathCameraAction@"))
        {
          if (uint8_t none = 1; line_near != nullptr && Peek (act + 0x43C, none) && none == 0)
            //   (400000h: started, but not running now, exe+3ee5da.  In the Alien Ship's round hall a second line
            //     lies around the first, for the fight only, and with it there was no way up the stairs)
            path_curves.push_back ({ h.id, act, (h.flags & 0x600000) == 0x200000 && type.starts_with (".?AVPathCameraArea@") });
        }

        // (Its state is always 0)
        if (type.starts_with (".?AVLadderPointAction@"))
        {
          ladder_s l;
          float    a [3] = { }, b [3] = { };

          if (LadderEnd (act + 0x70, a) && LadderEnd (act + 0xD0, b) && std::isfinite (a [0] + a [1] + a [2] + b [0] + b [1] + b [2]) &&
                Peek (act + 0x114, l.reach))
          {
            l.low = { a [0], a [1], a [2] };
            l.top = { b [0], b [1], b [2] };

            if (l.low.y > l.top.y)
              std::swap (l.low, l.top);

            ladders.push_back (l);
          }
        }

        // (A zone whose script jumps on to the next part of the story once the player is in it, see below)
        if (type.starts_with (".?AVArea"))
          before_jump = h.state == state_outside && type.starts_with (".?AVAreaAction@") && (h.flags & 0x800000) == 0 ? h.id : 0;

        else if (before_jump != 0 && h.state == 0 && type.starts_with (".?AVPhaseJumpAction@"))
          jumps.push_back (before_jump);

        // (... or shows a marker then: out of the Alien Ship, half way through the tunnel)
        else if (before_goal != 0 && h.state == 0 && type.starts_with (".?AVHapGoalLocationAction@"))
          jumps.push_back (std::exchange (before_goal, 0));

        if (type.starts_with (".?AVAreaAction@") && h.state == state_outside && (h.flags & (runner.unaided ? 0xE00008 : 0xA00008)) == 0x200008)
          before_goal = h.id;

        leads |= type.starts_with (".?AVHapGoalLocationAction@") || type.starts_with (".?AVPhaseJumpAction@");

        // (Opened by now)
        if (struct { uint32_t target, pad, state; } want = { }; h.state == 0x26B80D1F && type.starts_with (".?AVConditionBlock@") && Peek (act + 0x80, want) && want.state == 0x4BD0F3F2)
          before_open = 0xFFFFFFFF;

        // (The fight it brings: back there.  9S fell to the floor below, and stood there for good)
        if (opened.x != 0.0f && h.state == 0xE361D0B2 && (h.flags & 0xE00000) == 0x200000 && type.starts_with (".?AVEnemySetArea@"))
          robot.opens.push_back ({ 0, h.id, opened });

        // (Further up in the same tower the fight begins once the player is in an area)
        if (runner.unaided && runner.place.starts_with ("240_") && (h.flags & 0x800000) != 0 && type.starts_with (".?AVAreaAction@"))
          before_open = 0xFFFFFFFF;

        // (The place its script names next, once something was opened)
        if (before_open != 0 && (h.state == 0 || before_open == 0xFFFFFFFF) && type.starts_with (".?AVAreaAction@"))
        {
          array_s   shapes = { };
          uintptr_t shape  = 0;
          float     p [4]  = { };

          if (Peek (act + 0x90, shapes) && shapes.count > 0 && shapes.count < 64 && Peek (shapes.data, shape) &&
                Peek (shape + 0x40, p) && p [3] == 1.0f && std::isfinite (p [0] + p [1] + p [2]))
          {
            if (const uint32_t name = std::exchange (before_open, 0); name == 0xFFFFFFFF)
              opened = { p [0], p [1], p [2] };

            else
              robot.opens.push_back ({ name, h.id, { p [0], p [1], p [2] } });
          }
        }

        if (h.state == 0)
          continue;

        story |= type.starts_with (".?AVHapGoalLocationAction@") && h.state == state_goal;

        if (type.starts_with (".?AVHapGoalLocationAction@"))
        {
          vec_s p;

          // (Shown all the time while 9S fights his way up the tower in the Amusement Park, near the Resistance Camp, 570 m away.
          //   Between two groups of enemies the robot was off to it)
          if (runner.unaided && h.id == 0x6467B90F && runner.place.starts_with ("240_"))
            continue;

          // (The Bunker's hangar, still shown inside the machines' tower, 190 m up in the air: by several of them, for 9S and for A2)
          if (Tower () && Peek (act + 0x70, p) && Flat (p, { -67.9f, 0.0f, 0.3f }) < 1.0f)
            continue;

          // (On that tower's moving lift the one at the top, kilometres above: it looked for a way up there for four seconds
          //   at a time, and leapt off after places that had gone by)
          if (runner.unaided && runner.place.starts_with ("300_") && Peek (act + 0x70, p) && p.y - robot.pos.y > 40.0f)
            continue;

          // (At the top of that tower those of the floors far below: between two looks at the boss it ran about above them)
          if (runner.unaided && runner.place.starts_with ("240_30_") && Peek (act + 0x70, p) && std::abs (p.y - robot.pos.y) > 40.0f)
            continue;

          // (Near the middle of the world: the marker is on something, and this is how far from it.  Near
          //   the ring's middle across, likewise: its places are round it)
          if (h.state == state_goal && Peek (act + 0x70, p) && std::isfinite (p.x + p.y + p.z) &&
                (ring.on ? std::hypot (p.x, p.y) > 5.0f : (std::abs (p.x) > 5.0f || std::abs (p.z) > 5.0f)))
          {
            // (On someone: where they are now.  The guide to Pascal's village flies ahead and waits, and the
            //   place in here is where it began)
            uint32_t on = 0;

            if (const auto who = Peek (act + 0xC0, on) && on != 0 ? robot.names.find (on) : robot.names.end (); runner.unaided && who != robot.names.end ())
            {
              // (In the Bunker round the ring, as the scripts' own places)
              p = ring.on ? RingLocal (who->second) : who->second;

              if (const auto [was, first] = robot.carried.try_emplace (h.id, p); ! first && Flat (was->second, p) > 3.0f)
              {
                was->second = p;
                robot.reached.erase (h.id);
                robot.visits .erase (h.id);
                robot.tried  .erase ({ aim_e::goal, h.id });
              }
            }

            // (The one to be hacked there is somewhere around it.  On the City Ruins' roofs the marker hung between two of them,
            //   over a third, and it stood on that for ten minutes)
            else if (const auto h_ = std::find_if (robot.hacks.begin (), robot.hacks.end (), [&](const auto& e)
                       {
                         const auto at = Now () - e.second < 5.0 ? robot.names.find (e.first) : robot.names.end ();
                         return at != robot.names.end () && Flat (at->second, p) < 60.0f && std::abs (at->second.y - p.y) < 12.0f;
                       }); runner.unaided && ! ring.on && h_ != robot.hacks.end ())
            {
              p = robot.names [h_->first];

              // (It walks about on its roof.  Until the player is up there, where it was: at the foot of a tower the robot
              //   looked for the way anew each time, and never took a step)
              if (const auto was = robot.carried.find (h.id); was != robot.carried.end () && Flat (was->second, p) < 40.0f && std::abs (was->second.y - p.y) < 5.0f &&
                    (Flat (robot.pos, p) > 25.0f || std::abs (robot.pos.y - p.y) > 5.0f))
                p = was->second;

              if (const auto [was, first] = robot.carried.try_emplace (h.id, p); first || Flat (was->second, p) > 3.0f)
              {
                if (first)
                  Say (std::format ("the marker {:08x}: the one to be hacked there is at {}", h.id, Text (p)));

                was->second = p;
                robot.reached.erase (h.id);
                robot.visits .erase (h.id);

                if (first)
                  robot.tried.erase ({ aim_e::goal, h.id });
              }
            }

            // (In the air over a deep hole: its bottom.  The crater in the City Ruins, the way to the Alien
            //   Ship: the marker is 41 m above the water, and no way led nearer to it than the edge, 14 m)
            else if (runner.unaided && ! ring.on && robot.form == form_e::foot && Flat (p, robot.pos) < 90.0f)
            {
              auto& [looked, low] = robot.hangs [h.id];

              if (const double now = Now (); looked == 0.0 || now - looked > 5.0)
              {
                vec_s hit;

                looked = now;
                low    = Ray ({ p.x, p.y + 1.0f, p.z }, { p.x, p.y - 80.0f, p.z }, &hit) && p.y - hit.y > 20.0f ? hit.y : p.y;

                // (Under the ground: on it.  The one for Devola and Popola before the tower in the crater lies 5 m down, and
                //   A2 stood over it for eight minutes, three metres from them)
                if (low == p.y && robot.pos.y > p.y + 3.0f && ! Ray ({ p.x, p.y + 1.0f, p.z }, { p.x, p.y - 4.0f, p.z }) &&
                      Ray ({ p.x, p.y + 8.0f, p.z }, { p.x, p.y + 1.0f, p.z }, &hit))
                {
                  low          = hit.y;
                  robot.buried = h.id;
                }
              }

              p.y = low;
            }

            robot.goals.push_back (Ringed ({ aim_e::goal, h.id, p }, true));
          }
        }

        // (A shop's, or someone's to talk to, has no quest: FFFFFFFFh)
        else if (type.starts_with (".?AVHapMultiMarkLocationAction@"))
        {
          errand_s e;
          e.id = h.id;

          // (Being ended: the mark on who gave the side quest stays until the player has left the place, and the robot
          //   talked to them again and again for ten minutes)
          if (! Sole ().empty () && (h.flags & 0xE00000) != 0x200000)
            continue;

          if (robot_s::trader_s t { h.id }; h.state == state_mark && Peek (act + 0xC8, e.quest) && e.quest == 0xFFFFFFFF && Peek (act + 0xC0, t.what) && Peek (act + 0x70, t.pos) && Peek (act + 0xB4, t.name))
            robot.traders.push_back (t);

          if (h.state == state_mark && Peek (act + 0xC8, e.quest) && e.quest != 0 && e.quest != 0xFFFFFFFF &&
                Peek (act + 0xC0, e.what) && e.what >= errand_s::offered && e.what <= errand_s::report &&
                Peek (act + 0x70, e.pos)  && std::isfinite (e.pos.x + e.pos.y + e.pos.z) && Peek (act + 0xB4, e.name) && Peek (act + 0xD0, e.radius))
          {
            // (Where they are now)
            if (const auto who = robot.names.find (e.name); e.what != errand_s::objective && who != robot.names.end ())
              e.pos = who->second;

            // (The Commander's: up in the Bunker, by its own coordinates.  Down here that is a place in the ruins)
            if (e.quest == 0x160 && e.what == errand_s::offered && ! ring.on)
              continue;

            // (Emil's last side quest: the map shows a circle in the desert, and he waits in the middle of it to be spoken to)
            if (e.quest == 0x900 && e.what == errand_s::objective && (SK_FAR_DebugTools_HasToken ("q900/RUN_1") == 1 || SK_FAR_DebugTools_HasToken ("q900/RUN_2") == 1))
            {
              e.what   = errand_s::report;
              e.pos    = { -791.9f, -19.5f, -1056.9f };
              e.radius = 0.0f;
            }

            robot.errands.push_back (e);

            // (A place that walks: someone to look after.  The machine from the City Ruins' manhole: the robot ran
            //   after enemies 40 m off, now there, now back with it, and the machine was lost each time)
            auto&        w   = robot.movers [h.id];
            const double now = Now ();

            if (now - w.at > 1.0)
            {
              const float v = Flat (e.pos, w.pos) / static_cast <float> (now - w.at);

              if (now - w.at < 4.0 && v > 0.4f && v < 9.0f)
                w.moved = now;

              w.pos = e.pos;
              w.at  = now;
            }

            //   (Also while they stand: the parade stops for a fight, and after 15 s the robot was off after those
            //     that had come, 60 m away, and the parade was lost)
            //   (Not one it runs a race against)
            if (w.moved != 0.0 && now - w.moved < 120.0 && e.quest != 0x300 && e.quest == robot.errand.quest && robot.taken.contains (e.quest) && Flat (e.pos, robot.pos) < 120.0f &&
                  (now - robot.escort_at > 1.0 || now - w.moved < 5.0 || Flat (e.pos, robot.escort) < 5.0f))
            {
              if (now - robot.escort_at > 30.0)
                Say (std::format ("looks after someone who walks, at {}, for the {}. time: leaves enemies more than 28 m from them alone", Text (e.pos), ++robot.escorts [e.quest]));

              robot.escort    = e.pos;
              robot.escort_at = now;
            }
          }
        }

        // (Where the player is turned round)
        else if (type.starts_with (".?AVPlayerTurnOffAction@"))
        {
          array_s   shapes = { };
          uintptr_t shape  = 0;

          if (runner.unaided && (h.flags & 0xE00000) == 0x200000 && Peek (act + 0x90, shapes) && shapes.count > 0 && shapes.count < 64)
          {
            for ( uintptr_t i = 0 ; i < shapes.count ; ++i )
            {
              robot_s::final_s e;
              float           box [16] = { };

              if (Peek (shapes.data + i * 8, shape) && Peek (shape + 0x10, box) && std::isfinite (box [12] + box [13] + box [14]))
              {
                for ( int k = 0 ; k < 9 ; ++k )
                  e.half [k / 3][k % 3] = box [k / 3 * 4 + k % 3];

                e.round = ClassOf (shape).starts_with (".?AVCylinderArea@");

                e.pos  = { box [12], box [13], box [14] };
                e.turn = true;
                robot.finals.push_back (e);
              }
            }
          }
        }

        // (The story's next part, once the player is in its area: in front of the abandoned factory's door, before the fight
        //   for Pascal.  No other script names it, the marker is inside, and A2 went round among the children in there)
        else if (runner.unaided && type.starts_with (".?AVSubPhaseAction@") && h.state == state_wait && (h.flags & 0xE00000) == 0x200000)
        {
          array_s   shapes  = { };
          uintptr_t shape   = 0;
          float     m [16]  = { };

          if (Peek (act + 0x90, shapes) && shapes.count > 0 && shapes.count < 64 && Peek (shapes.data, shape) && Peek (shape + 0x10, m) &&
                m [15] == 1.0f && std::isfinite (m [12] + m [13] + m [14]))
          {
            const float tall = std::abs (m [1]) + std::abs (m [5]) + std::abs (m [9]);

            // (A thin one: to past it.  It stopped 0.3 m in front of the one at the factory's door, twice)
            for ( const int k : { 0, 8 } )
            {
              const float half = std::hypot (m [k], m [k + 2]);

              if (half < 0.05f || half > 1.0f)
                continue;

              const float x    = m [k] / half, z = m [k + 2] / half,
                          side = (robot.pos.x - m [12]) * x + (robot.pos.z - m [14]) * z > 0.0f ? -1.0f : 1.0f;

              m [12] += x * side * (half + 1.0f);
              m [14] += z * side * (half + 1.0f);
              break;
            }

            zones.push_back ({ h.id, { m [12], m [13], m [14] }, std::isfinite (tall) ? std::min (tall, 50.0f) : 0.0f, true, 0.0f, 0.0f,
                                std::min (std::hypot (m [0], m [2]), std::hypot (m [8], m [10])) });
            hit.insert (h.id);

            if (static uint32_t said = 0; std::exchange (said, h.id) != h.id)
              Say (std::format ("the story's next part begins at {} (#{:08X})", Text (zones.back ().pos), h.id));
          }
        }

        else if (type.starts_with (".?AVArea"))
        {
          array_s   shapes = { };
          uintptr_t shape  = 0;
          float     p [4]  = { },
                    m [12] = { };                // (Its turn and size, before its place: a row each way)

          // (Not one that is done with, flag 800000h, as every action DONE has: the Amusement Park's stage
          //   zone, OUTSIDE but done, and the robot was put in it and back to the marker again and again)
          //   (Nor one that is paused, 400000h: below the abandoned factory the zones it had come through, on
          //     the belt with the presses, and it went back to them from 50 m further up)
          if ((h.flags & (runner.unaided ? 0xC00000 : 0x800000)) == 0 &&
                Peek (act + 0x90, shapes) && shapes.count > 0 && shapes.count < 64 && Peek (shapes.data, shape) &&
                Peek (shape + 0x40, p) && p [3] == 1.0f && std::isfinite (p [0] + p [1] + p [2]))
          {
            const float tall = Peek (shape + 0x10, m) ? std::abs (m [1]) + std::abs (m [5]) + std::abs (m [9]) : 0.0f;

            // (A turned one: half of what it spans, to be in it for sure)
            const bool  turned = std::abs (m [2]) > 0.1f || std::abs (m [8]) > 0.1f;
            const float wide   = (std::abs (m [0]) + std::abs (m [4]) + std::abs (m [8]))  * (turned ? 0.5f : 1.0f) - 1.0f,
                        deep   = (std::abs (m [2]) + std::abs (m [6]) + std::abs (m [10])) * (turned ? 0.5f : 1.0f) - 1.0f;
            const bool  large  = wide > 10.0f && deep > 10.0f && wide < 500.0f && deep < 500.0f;

            // (One known to lead to a joke ending counts as soon as its script runs, before it is switched on itself)
            const bool ends_it = runner.unaided && endings.contains (h.id) && std::any_of (acts.begin (), acts.end (), [](uintptr_t other)
            {
              head_s o = { };
              return Peek (other + 0x18, o) && (o.flags & 0x200000) != 0;
            });

            if (ends_it || (runner.unaided && (h.flags & 0x200000) != 0))
            {
              std::vector <robot_s::final_s> boxes;

              for ( uintptr_t i = 0 ; i < shapes.count ; ++i )
              {
                robot_s::final_s e;
                float           box [16] = { };

                if (Peek (shapes.data + i * 8, shape) && Peek (shape + 0x10, box) && std::isfinite (box [12] + box [13] + box [14]))
                {
                  for ( int k = 0 ; k < 9 ; ++k )
                    e.half [k / 3][k % 3] = box [k / 3 * 4 + k % 3];

                  e.round = ClassOf (shape).starts_with (".?AVCylinderArea@");

                  e.pos = { box [12], box [13], box [14] };
                  boxes.push_back (e);
                }
              }

              // (EndsDeep counts 2 m round a box as in it)
              if (std::any_of (boxes.begin (), boxes.end (), [&](const auto& e) { return EndsDeep (e, robot.pos) > 1.5f; }))
              {
                const double now = Now ();
                auto&        e   = robot.entered [h.id];

                if (now - e.last > 5.0)
                  e.first = now;

                e.last = now;
              }

              if (! boxes.empty () && (h.flags & 0xE00000) == 0x200000 && type.starts_with (".?AVAreaAction@"))
                rings.emplace_back (h.id, boxes);

              // (A joke ending's)
              if (ends_it || SK_FAR_DebugTools_HashName (h.id).find ("badend") != std::string::npos)
              {
                robot.finals.insert (robot.finals.end (), boxes.begin (), boxes.end ());
                continue;
              }

              if (h.state == event_inside && (h.flags & 0xE00000) == 0x200000 && ! boxes.empty ())
                insides.emplace_back (h.id, boxes);
            }

            zones.push_back ({ h.id, { p [0], p [1], p [2] }, std::isfinite (tall) ? std::min (tall, 50.0f) : 0.0f, false, large ? wide : 0.0f, large ? deep : 0.0f,
                                std::min (std::hypot (m [0], m [2]), std::hypot (m [8], m [10])) });

            // (An AreaCommand the player is not in yet: it does something once the player is.  An AreaAction
            //   the same: its script's own code may wait for the player in it, no condition does.  The way to
            //     the Amusement Park had five, 450 to 600 m from the marker, and a ScriptAction running)
            if ((type.starts_with (".?AVAreaCommand@") || type.starts_with (".?AVAreaAction@")) && h.state == state_outside &&
                  zones.size () - 1 - first < 63)
              sends |= size_t { 1 } << (zones.size () - 1 - first);

            // (It gets no further: one near whose script goes on once the player is in it, flag 8.  On the
            //   roller coaster's platform one brings the train, and no marker or condition names it)
            if (ring.on && type.starts_with (".?AVAreaAction@") && h.state == state_outside && (h.flags & 0xE00008) == 0x200008 &&
                  std::abs (std::hypot (p [0], p [1]) - 46.4f) < 5.0f && std::abs (p [2] + 3.3f) < 3.0f)
              ring.leads.push_back (std::atan2 (p [1], p [0]));

            if (runner.unaided && robot.blocked != 0 && type.starts_with (".?AVAreaAction@") && h.state == state_outside && (h.flags & 0x200008) == 0x200008 &&
                  Flat ({ p [0], p [1], p [2] }, robot.pos) < 60.0f && std::abs (p [1] - robot.pos.y) < 20.0f)
              hit.insert (h.id);

            // (And in the machines' tower without that: the next enemies come once 9S is at the end of a hall 106 m long, and
            //   no marker leads there)
            if (runner.unaided && Tower () && type.starts_with (".?AVAreaAction@") && h.state == state_outside && (h.flags & 0xE00008) == 0x200008 &&
                  Flat ({ p [0], p [1], p [2] }, robot.pos) < 250.0f && std::abs (p [1] - robot.pos.y) < 20.0f)
              hit.insert (h.id);
          }
        }

        if (runner.unaided && ! rings.empty () && type.starts_with (".?AVConditionCommands@"))
        {
          array_s                                 list = { };
          struct { uint32_t target, pad, state; } want = { };

          if (Peek (act + 0x78, list) && list.count == 1 && Peek (list.data + 0x10, want) && want.state == event_out)
            lefts.push_back (want.target);
        }

        if (type.starts_with (".?AVConditionBlock@") && h.state == state_wait)
        {
          struct { uint32_t target, pad, state; } want = { };

          if (Peek (act + 0x80, want) && (want.state == event_hit || want.state == event_inside))
            hit.insert (want.target);

          // (The anti-air system in the City Ruins: another takes the place of each it destroys.  It destroyed ten)
          else if (want.state == event_hacked && (h.flags & 0xE00000) == 0x200000)
            robot.hacks [want.target] = Now ();

          else if (want.state == event_check && (h.flags & 0xE00000) == 0x200000)
            robot.checks.insert (want.target);

          else if (want.state == 0x4BD0F3F2 && (h.flags & 0xE00000) == 0x200000)
            before_open = want.target;

          else if (want.state == event_mate && want.target == 0 && (h.flags & 0xE00000) == 0x200000)
            robot.mate_at = Now ();

          else if (want.state == state_outside && (h.flags & 0xE00000) == 0x200000)
          {
            outs.push_back (want.target);

            // (The outer one of two may be waited for here: ending O, in the third playthrough's battle in the City Ruins)
            if (runner.unaided && ! rings.empty ())
              lefts.push_back (want.target);
          }
        }

        // A list of such conditions, 48h bytes each laid out as the one a ConditionBlock holds at +70h.
        //   (The prologue's factory, 00_80: the next part waits in one for the player to touch a zone
        //     on the way, ConditionCommands #179FC0B8, "HIT" of AreaAction #F2FA4A45, and the robot,
        //       put by the marker past it, stood there)
        else if ((type.starts_with (".?AVConditionCommands@") || type.starts_with (".?AVMultiConditionBlock@")) &&
                   h.state == state_wait)
        {
          array_s list = { };

          if (! Peek (act + 0x78, list) || list.count == 0 || list.count > 16)
            continue;

          for ( uintptr_t i = 0 ; i < list.count ; ++i )
          {
            struct { uint32_t target, pad, state; } want = { };

            if (Peek (list.data + i * 0x48 + 0x10, want) && (want.state == event_hit || want.state == event_inside))
              hit.insert (want.target);

            else if (want.state == event_hacked && (h.flags & 0xE00000) == 0x200000)
              robot.hacks [want.target] = Now ();

            else if (want.state == event_check && (h.flags & 0xE00000) == 0x200000)
              robot.checks.insert (want.target);

            else if (want.state == event_opening && (h.flags & 0xE00000) == 0x200000)
              robot.unlocks [want.target] = Now ();
          }
        }
      }

      // (The marker's own script waits for the player there: the story's way.  So do its AreaCommands and
      //   AreaActions the player is not in yet, whether or not a condition waits for them)
      for ( size_t i = first ; story && i < zones.size () ; ++i )
      {
        zones [i].story = true;

        if (i - first < 63 && (sends >> (i - first)) & 1)
          hit.insert (zones [i].id);
      }

      if (leads)
        leaves.insert (outs.begin (), outs.end ());

      // (Two such areas, one round the other: out of the inner one there is a warning, out of the outer one the story ends for
      //   good, ending L.  In front of the Resistance Camp, 180_AB, and at Pascal's village after it, 190_AB: the robot
      //     went off there after a side quest)
      for ( auto& [id, boxes] : rings )
      {
        const auto left = [&](uint32_t which) { return std::find (lefts.begin (), lefts.end (), which) != lefts.end (); };
        const auto size = [](const robot_s::final_s& e, int k) { return std::hypot (e.half [k][0], e.half [k][1], e.half [k][2]); };

        const bool outer = left (id) && std::any_of (rings.begin (), rings.end (), [&](const auto& r)
        {
          const auto& a = boxes.front ();
          const auto& b = r.second.front ();

          return r.first != id && left (r.first) && r.second.size () == boxes.size () && Flat (a.pos, b.pos) < 3.0f && size (a, 0) > size (b, 0) + 1.0f && size (a, 2) > size (b, 2) + 1.0f;
        });

        if (! outer || std::none_of (boxes.begin (), boxes.end (), [&](const auto& e) { return EndsDeep (e, robot.pos) > 2.0f; }))
          continue;

        for ( auto& e : boxes )
          e.turn = true;

        robot.cage = boxes;
        leaves.erase (id);

        if (static uint32_t said = 0; std::exchange (said, id) != id)
          Say (std::format ("the story ends for good once it has left #{:08X}: stays within {:.0f} m of {}", id, size (boxes.front (), 0), Text (boxes.front ().pos)));
      }
    }

    // No marker, and the story goes on once the player has left where they are: out by the next door, in the Bunker to
    //   the corridor.  (140_90_B: the marker for the Commander comes once 9S is out of the room with the terminal)
    if (runner.unaided && robot.goals.empty () && robot.form == form_e::foot)
    {
      for ( const auto& [id, boxes] : insides )
      {
        if (! leaves.contains (id))
          continue;

        const auto out = [&](const vec_s& p) { return std::none_of (boxes.begin (), boxes.end (), [&](const auto& e) { return EndsDeep (e, p) > 0.0f; }); };

        vec_s to;
        float least = 40.0f;

        if (ring.on)
        {
          const vec_s me   = RingLocal (robot.pos);
          const float turn = std::atan2 (me.y, me.x);

          to = { 46.0f * std::cos (turn), 46.0f * std::sin (turn), -3.3f };

          if (out (to))
            least = 0.0f;
        }

        else
        {
          for ( const auto& d : robot.doors )
          {
            const float l = std::max (Flat (d, robot.pos), 0.1f);
            const vec_s p = { d.x + (d.x - robot.pos.x) / l * 4.0f, d.y, d.z + (d.z - robot.pos.z) / l * 4.0f };

            if (l < least && std::abs (d.y - robot.pos.y) < 4.0f && out (p))
            {
              least = l;
              to    = p;
            }
          }
        }

        if (least > 39.0f)
          continue;

        aim_s a = Ringed ({ aim_e::zone, 0xE5000000u | (id & 0xFFFFFF), to }, true);

        a.story = true;
        robot.zones.push_back (a);

        if (static double said = -99.0; Now () - said > 60.0)
        {
          said = Now ();
          Say (std::format ("the story goes on once it has left #{:08X}: out, to {}", id, Text (a.pos)));
        }
      }
    }

    // No marker, but a zone the story jumps on from.  (The Alien Ship after its fight: #853B9555, at the door
    //   it came in by, and a PhaseJumpAction after it)
    if (runner.unaided && robot.goals.empty ())
    {
      for ( auto& z : zones )
      {
        if (std::find (jumps.begin (), jumps.end (), z.id) != jumps.end ())
        {
          z.story = true;
          hit.insert (z.id);
        }
      }
    }

    // No marker shown at all: a zone a script's own code waits for (its handler <zone>_HIT or <zone>_INSIDE)
    //   is the story's way.  (30_AB_Ruined_City_ForcedLanding, scene 33: ev0210 ready and waiting to start,
    //     handlers area_goal_HIT and area_arrive_INSIDE, no marker, no condition; the robot stood still)
    //   Also while it is blocked on the way to a marker: such a zone may open the way.  (The Copied City,
    //     110_00: area_02, handler area_02_HIT, in no marker's script; at 60 FPS the robot's way went
    //       through it and the next part loaded, at 144 the way ended 35 m short of it, and no search found
    //         one on before the quiet time ran out)
    std::set <uint32_t> handled;

    if (robot.goals.empty () || robot.blocked != 0)
    {
      std::set <std::string> handlers;

      for ( auto& h : SK_FAR_EventTimeline_Handlers () )
        handlers.insert (std::move (h));

      for ( const auto& z : zones )
      {
        if (const std::string name = SK_FAR_DebugTools_HashName (z.id); ! name.starts_with ("#") &&
              (handlers.contains (name + "_HIT") || handlers.contains (name + "_INSIDE")))
          handled.insert (z.id);
      }
    }

    for ( const auto& z : zones )
    {
      // (Not where the story ends for good: "area_badend" at the edge of the City Ruins, joke ending H.  With no
      //   way past the crate the robot looked there for one)
      if (runner.unaided && ((! robot.finals.empty () && Ends (z.pos)) || Caged (z.pos) < 0.0f))
        continue;

      // (Nor a large one the player is in already: its middle is nothing to go for.  In the City Ruins of the third
      //   playthrough the robot ran for a minute to the middle of one 240 m wide, 90 m off)
      if (runner.unaided && z.wide > 15.0f && z.deep > 15.0f && std::any_of (insides.begin (), insides.end (), [&](const auto& in) { return in.first == z.id; }))
        continue;

      // (The roller coaster's: nothing of the toy parts that lie around it)
      if (z.id == 0x4FFF175C && Asked (0x221))
        continue;

      if (hit.contains (z.id) || handled.contains (z.id))
      {
        aim_s a = Ringed ({ aim_e::zone, z.id, z.pos }, true);

        a.tall  = a.ringed ? 0.0f : z.tall;
        a.wide  = a.ringed ? 0.0f : z.wide;
        a.deep  = a.ringed ? 0.0f : z.deep;
        a.inner = std::isfinite (z.inner) ? z.inner : 0.0f;
        a.story = z.story || handled.contains (z.id);
        a.next  = runner.unaided && robot.goals.empty () && std::find (jumps.begin (), jumps.end (), z.id) != jumps.end ();
        robot.zones.push_back (a);
      }
    }
  }

  // Ladders put together from pieces of 4.4 m (BehaviorLadder), without a LadderPointAction: those of the
  //   sewers, the only way from the City Ruins to the Amusement Park.  Their foot is where the ground is, and
  //     that is looked at once more from nearby: from further off the ground there may not be loaded yet
  void
  AddRungs (void)
  {
    struct known_s { ladder_s ladder; bool nearby; };

    static std::map <std::pair <long, long>, known_s> known;

    std::map <std::pair <long, long>, ladder_s> piles;

    for ( const auto& r : robot.rungs )
    {
      auto& l = piles.try_emplace ({ std::lround (r.x * 2.0f), std::lround (r.z * 2.0f) }, ladder_s { r, r, 1.5f }).first->second;

      l.low.y = std::min (l.low.y, r.y);
      l.top.y = std::max (l.top.y, r.y);
    }

    for ( auto& [at, l] : piles )
    {
      l.top.y += 4.4f;

      if (std::any_of (ladders.begin (), ladders.end (), [&](const ladder_s& o) { return Flat (o.top, l.top) < 2.0f && std::abs (o.top.y - l.top.y) < 6.0f; }))
        continue;

      const bool nearby = Flat (l.low, robot.pos) < 25.0f;
      const auto k      = known.find (at);

      if (k != known.end () && std::abs (k->second.ladder.top.y - l.top.y) < 0.5f && (k->second.nearby || ! nearby))
      {
        ladders.push_back (k->second.ladder);
        continue;
      }

      if (Flat (l.low, robot.pos) > 150.0f)
        continue;

      const float from  = std::min (l.low.y + 6.5f, l.top.y - 1.0f);
      float       floor = 1e9f;

      for ( int dir = 0 ; dir < 8 ; ++dir )
      {
        const float angle = static_cast <float> (dir) * 0.7853982f, x = l.low.x + std::cos (angle) * 0.9f, z = l.low.z + std::sin (angle) * 0.9f;

        if (vec_s hit, normal; Ray ({ x, from, z }, { x, l.low.y - 1.0f, z }, &hit, &normal) && normal.y > 0.7f)
          floor = std::min (floor, hit.y);
      }

      if (floor > 1e8f)
        continue;

      if (k != known.end () && std::abs (k->second.ladder.low.y - floor) > 0.5f)
        Say (std::format ("the ladder at {} stands on the ground at {:.1f}, not {:.1f}", Text (l.top), floor, k->second.ladder.low.y));

      l.low.y    = floor;
      known [at] = { l, nearby };
      ladders.push_back (l);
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

  // The talk window (people's and the radio's lines) shows a whole line and waits for a button.  Once
  //   the player pressed one during a talk (the first press shows the line at once), its later lines
  //     wait for one too, until the talk ends (+349; +348 is the line's own); else a line moves on when
  //       its voice ends.  UI object exe+1414640 in the 2026 Steam build, the talk window at +8: its
  //         state +170h is 4 while the line types, 2 once it is whole, 0 when closed
  uintptr_t
  TalkWindow (void)
  {
    // The pause button's decision (exe+839390, see input.cpp) tests the talk window's state: bt ecx,17h |
    //   jb | cmp dword ptr [state],0 | jne.  (window_busy?'s lea rcx,[ui] is shared by five natives)
    static uint8_t* const site = SK_FAR_Input_FindPattern ( "Talk window state",
      "0F BA E1 17 0F 82 ?? ?? ?? ?? 83 3D ?? ?? ?? ?? 00 0F 85" );

    int32_t disp = 0;

    if (site == nullptr || ! Peek (reinterpret_cast <uintptr_t> (site) + 12, disp))
      return 0;

    return reinterpret_cast <uintptr_t> (site) + 17 + disp - 0x170;
  }

  bool
  TalkWaits (void)
  {
    const uintptr_t talk  = TalkWindow ();
    uint32_t        state = 0;
    uint16_t        flags = 0;

    return talk != 0 && Peek (talk + 0x170, state) && state == 2 && Peek (talk + 0x348, flags) && flags != 0;
  }

  // The window shows a whole line, waiting for a button or for its voice to end
  bool
  TalkWhole (void)
  {
    const uintptr_t talk  = TalkWindow ();
    uint32_t        state = 0;

    return talk != 0 && Peek (talk + 0x170, state) && state == 2;
  }

  bool
  TalkOpen (void)
  {
    const uintptr_t talk  = TalkWindow ();
    uint32_t        state = 0;

    return talk != 0 && Peek (talk + 0x170, state) && state != 0;
  }

  // A text over the whole screen (what the opera singer was, in 9S's story): its own window, E68h behind the talks' one,
  //   of kind 4 (+138h).  Its state: 4 types a line, 7 waits for a button, 0 none
  uint32_t
  NovelText (void)
  {
    const uintptr_t talk = TalkWindow ();
    uint32_t        kind = 0, state = 0;

    return talk != 0 && Peek (talk + 0xE68 + 0x138, kind) && kind == 4 && Peek (talk + 0xE68 + 0x170, state) ? state : 0;
  }

  // Its question ("Do you wish to open this data now?"): the window is there, with no line to read.  Only confirm answers it
  bool
  NovelAsks (void)
  {
    const uintptr_t talk = TalkWindow ();
    uint32_t        kind = 0, state = 0;

    return talk != 0 && Peek (talk + 0xE68 + 0x138, kind) && kind == 4 && Peek (talk + 0xE68 + 0x170, state) && state == 0;
  }

  // ... or it asks to choose ("I'll go with you." / "I'll stay.", 9S after his fight with A2): as the talks' window below
  bool
  NovelChoice (int& answers, int& at)
  {
    const uintptr_t talk  = TalkWindow ();
    uint32_t        kind  = 0, state = 0;
    int32_t         first = 0;

    if (talk == 0 || ! (Peek (talk + 0xE68 + 0x138, kind) && kind == 4 && Peek (talk + 0xE68 + 0x170, state) && state == 5 && Peek (talk + 0xE68 + 0x160, answers) &&
                        Peek (talk + 0xE68 + 0x164, first) && Peek (talk + 0xE68 + 0x168, at)))
      return false;

    at -= first;

    return answers > 0 && answers < 16;
  }

  // It asks the player to choose ("Help him out." / "Leave him to his own devices."): state 5, the number
  //   of answers at +160h, the first one's at +164h, the one the cursor is on at +168h (as window_select?
  //     reads them, exe+33B400).  Before up or down is pressed the cursor is on none, -1, and confirm does
  //       nothing.  at: from 0
  bool
  TalkAsks (int& answers, int& at)
  {
    const uintptr_t talk  = TalkWindow ();
    uint32_t        state = 0;
    int32_t         first = 0;

    if (talk == 0 || ! (Peek (talk + 0x170, state) && state == 5 && Peek (talk + 0x160, answers) && Peek (talk + 0x164, first) && Peek (talk + 0x168, at)))
      return false;

    at -= first;

    return answers > 0 && answers < 16;
  }

  // One of the game's own windows is open, over all else, as "Connect to the network?" (exe+2f4a30 opens it; no script asks there)
  bool
  SystemAsks (void)
  {
    static uint8_t* const site = SK_FAR_Input_FindPattern ( "System window",
      "57 48 83 EC 40 48 83 3D ?? ?? ?? ?? 00 49 8B D9 41 8B F8 8B F2 48 8B E9 75 ?? 48 83 3D ?? ?? ?? ?? 00 75" );

    const uintptr_t at   = reinterpret_cast <uintptr_t> (site);
    int32_t         disp = 0;
    uintptr_t       open = 0;

    return site != nullptr && Peek (at + 29, disp) && Peek (at + 34 + disp, open) && open != 0;
  }

  // ... or one of a menu's: "Load this save file?", "Begin [Alien Ship]?", "Return to the title screen?" (the window before it there)
  bool
  MenuAsks (void)
  {
    static uint8_t* const site = SK_FAR_Input_FindPattern ( "System window",
      "57 48 83 EC 40 48 83 3D ?? ?? ?? ?? 00 49 8B D9 41 8B F8 8B F2 48 8B E9 75 ?? 48 83 3D ?? ?? ?? ?? 00 75" );

    const uintptr_t at   = reinterpret_cast <uintptr_t> (site);
    int32_t         disp = 0;
    uintptr_t       open = 0;

    return site != nullptr && Peek (at + 8, disp) && Peek (at + 13 + disp, open) && open != 0;
  }

  // The side quests this run is for (quest:...), and nothing else: not the story, not the others that are offered
  const std::vector <uint32_t>&
  Sole (void)
  {
    static const std::vector <uint32_t> none;

    return runner.scene < runner.scenes.size () ? runner.scenes [runner.scene].quests.ids : none;
  }

  bool
  Asked (uint32_t quest)
  {
    return std::find (Sole ().begin (), Sole ().end (), quest) != Sole ().end ();
  }

  // In the Resistance Camp's store room for one of the two quests with its crates, or (inside: false) at that step of one of them
  bool
  InStore (bool inside)
  {
    const auto on = [](uint32_t quest, const char* state) { return Asked (quest) && SK_FAR_DebugTools_HasToken (state) == 1; };

    return (! inside || Flat (robot.pos, { 324.3f, 9.6f, 652.2f }) < 27.0f) && (on (0x650, "q650/RUN_1") || on (0x651, "q651/RUN_1"));
  }

  bool
  AskGame (uintptr_t function)
  {
    __try
    {
      return reinterpret_cast <int (*)(void)> (function) () != 0;
    }

    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // "Saving Possible" shows: the game's own two tests for it, as the sign asks them (exe+93312a: lea rcx,
  //   [object] | call, which compares the object's state at +8 to one value; then a second call, exe+9CA540,
  //     which says no during a talk or a tutorial, for one: "You can't save now.")
  bool
  CanSave (void)
  {
    static uint8_t* const site = SK_FAR_Input_FindPattern ( "Saving possible",
      "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 84 C0 74 ?? E8 ?? ?? ?? ?? 85 C0 74 ?? 41 8B DE 83 F3 01" );

    const uintptr_t at     = reinterpret_cast <uintptr_t> (site);
    int32_t         object = 0, call = 0, second = 0;
    uint32_t        state  = 0, wanted = 0;
    uint8_t         code [3] = { };

    return site != nullptr && Peek (at + 3, object) && Peek (at + 8, call) && Peek (at + 12 + call, code) &&
           code [0] == 0x81 && code [1] == 0x79 && code [2] == 0x08 && Peek (at + 12 + call + 3, wanted) &&
           Peek (at + 7 + object + 8, state) && state == wanted && Peek (at + 17, second) && AskGame (at + 21 + second);
  }

  std::filesystem::path
  SavesKept (void)
  {
    return std::filesystem::path (SK_GetConfigPath ()) / L"logs" / L"robot_saves";
  }

  // When a save slot was last written
  std::filesystem::file_time_type
  SavedAt (void)
  {
    std::filesystem::file_time_type last = { };
    std::error_code                 ec;

    for ( int i = 0 ; i < 3 ; ++i )
    {
      if (const auto t = std::filesystem::last_write_time (runner.saves / std::format (L"SlotData_{}.dat", i), ec); ! ec && t > last)
        last = t;
    }

    return last;
  }

  // Which of the first scene's runs this is, or goes on from
  int
  Branch (void)
  {
    return runner.scene < runner.scenes.size () && runner.scenes [runner.scene].branch >= 0 ? runner.scenes [runner.scene].branch : static_cast <int> (runner.run);
  }

  // What the robot has saved stays with it (logs\\robot_saves), and "from:" goes on from there: the save
  //   folder itself is put back when the runs end
  std::string ReadAll (const std::filesystem::path& path);

  void
  KeepSave (void)
  {
    std::filesystem::path           newest;
    std::filesystem::file_time_type last = { };
    std::error_code                 ec;

    for ( int i = 0 ; i < 3 ; ++i )
    {
      const auto path = runner.saves / std::format (L"SlotData_{}.dat", i);

      if (const auto t = std::filesystem::last_write_time (path, ec); ! ec && t > last)
      {
        last   = t;
        newest = path;
      }
    }

    SYSTEMTIME t;
    GetLocalTime (&t);

    const auto folder = SavesKept ();
    const auto name   = std::format ("{:02}{:02}_{:02}{:02}{:02}_{}.dat", t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, runner.place);

    std::filesystem::create_directories (folder, ec);

    const std::string data = ReadAll (newest);
    FILE*             f    = data.size () > 0x80 && data.compare (0x7C, 7, "version") == 0 ? _wfopen ((folder / name).c_str (), L"wb") : nullptr;

    if (f != nullptr)
    {
      fwrite (data.data (), 1, data.size (), f);
      fclose (f);

      runner.own [Branch ()].insert (name);
    }

    Say (f == nullptr ? std::format ("could not keep its save ({} bytes)", data.size ()) : "keeps its save as " + name);
  }

  // Whether the game offers something to press a button for there
  bool
  Prompts (const vec_s& at, float reach)
  {
    SK_FAR_ActionPrompt prompts [16];

    for ( int i = 0, n = SK_FAR_Input_ActionPrompts (prompts, 16) ; i < n ; ++i )
    {
      const vec_s p { prompts [i].pos [0], prompts [i].pos [1], prompts [i].pos [2] };

      if (Flat (p, at) < reach && std::abs (p.y - at.y) < 4.0f)
        return true;
    }

    return false;
  }

  // The credits of one of the story's endings: skips them, turns the pages behind them, and has the game save when it
  //   asks (yes, the first slot, yes).  From that save the next playthrough begins, as 9S after ending A.  True till
  //     that is done.  (Its questions start on No, left of which is Yes; the pages don't mind)
  bool
  Credits (double now, uint32_t& buttons)
  {
    auto& c = robot.credits;

    //   ("BackTitle_A" once they are over)
    if (! runner.fair || ! runner.keeps || c.done || ! (runner.place.starts_with ("EndRoll_") || runner.place.starts_with ("BackTitle_")))
      return false;

    if (c.at == 0.0)
    {
      c.at     = now;
      c.before = SavedAt ();

      Say ("the credits: skips them, and saves the game when it asks");
    }

    //   (Not skipped, they take five minutes: the pages behind them have their own time)
    if (! c.over && runner.place.starts_with ("BackTitle_") && c.at > 0.0)
    {
      c.over = true;
      c.at   = now - 24.0;
    }

    const double t = now - c.at;

    if (t > (c.over ? 300.0 : 900.0))
      return false;

    runner.moved = now;

    if (c.saved != 0.0)
    {
      if (now - c.saved > 3.0)
      {
        KeepSave ();
        c.done = true;
      }

      return true;
    }

    if (SavedAt () > c.before)
    {
      c.saved = now;
      return true;
    }

    //   (Begun behind them already: B would be No.  Long presses, until they are over: held for five seconds only, it had let
    //     go before they began, and all of them went by.  So did they after one of twenty)
    if (runner.place.starts_with ("EndRoll_"))
    {
      if (std::fmod (t, 26.0) > 4.0)
        buttons |= pad_b;

      return true;
    }

    const double beat = std::fmod (t, 3.5);

    if (beat > 1.0 && beat < 1.1)
      buttons |= 0x0004u;  // left on the pad

    if (beat > 1.8 && beat < 1.9)
      buttons |= pad_a;

    return true;
  }

  // Saves the game as a player does where "Saving Possible" shows: the pause menu, its Map page, Quick Save,
  //   and out again.  Or at an access point (step 7), whose menu has Quick Save first.  The runner copied the
  //     save folder before its first run, and puts it back after the last.  True while it is at it
  bool
  SaveGame (double now, uint32_t& buttons)
  {
    auto&        s     = robot.save;
    const auto&  g     = SK_FAR_Game_Globals ();
    const bool   menu  = g.pause_phase != nullptr && *g.pause_phase == 2;
    const double t     = now - s.at;

    const auto next = [&](int step) { s.step = step; s.at = now; };
    auto&      run  = runner.scenes [runner.scene].runs [runner.run];

    if (s.step == 0)
      return false;

    runner.moved   = now;
    robot.stuck_at = robot.near_since = 0.0;

    switch (s.step)
    {
      // Into the menu
      case 1:
        if (t < 0.1)
          buttons |= pad_start;

        if (menu)
          next (2);

        else if (t > 3.0)
        {
          Say (std::format ("the pause menu did not open (pause phase {}): saves later", g.pause_phase != nullptr ? *g.pause_phase : 0u));
          s.not_before = now + 30.0;
          next (g.pause_phase != nullptr && *g.pause_phase == 4 ? 6 : 0);
        }
        break;

      // (The pause screen: Start again)
      case 6:
        if (t < 0.1)
          buttons |= pad_start;

        if (t > 1.0)
          next (0);
        break;

      // The Map page is the first: confirm goes into it, and its first line is Quick Save
      case 2:
      case 3:
        if (t > 1.2 && t < 1.3)
          buttons |= pad_a;

        if (t > 1.3)
          next (s.step + 1);
        break;

      case 4:
        if (SavedAt () > s.before)
        {
          Say (std::format ("saved the game at {} ({:.1f} s after Quick Save)", Text (robot.pos), t + 0.1));

          run.saved++;
          s.place = runner.place;
          s.tries = 0;

          if (s.pointed)
          {
            run.points++;
            s.points.push_back (s.point);
          }

          s.keep = true;
          next (5);
        }

        // (The menu's opening swallows a press now and then: again)
        else if (t < 6.0)
        {
          if (t > 2.0 && std::fmod (t, 2.0) < 0.1)
            buttons |= pad_a;
        }

        else
        {
          SK::SteamAPI::TakeScreenshot (SK_ScreenshotStage::BeforeOSD, false);

          Say ("no save slot was written 6 s after Quick Save (a picture is in Special K's Screenshots folder)");

          if (++s.tries >= 3)
            s.place = runner.place;

          if (s.pointed)
            s.points.push_back (s.point);

          next (5);
        }
        break;

      // An access point
      //   (Pressed as it came to a stop, the button did nothing: again, and from another side)
      case 7:
        if (std::fmod (t, 1.5) < 0.1 && t < 3.5)
          buttons |= pad_b;

        if (menu)
        {
          s.shut = 0;
          next (8);
        }

        // (No prompt there at all, from two sides: the game has it off.  The Resistance Camp's while the story asks for
        //   the way to the Flooded City: two to three minutes went into it each time)
        else if (t > 4.5 && s.shut > 0 && ! Prompts (s.point, 4.0f))
        {
          s.shut = 0;
          s.points.push_back (s.point);
          Say (std::format ("the access point at {} shows no prompt: not this one", Text (s.point)));
          next (0);
        }

        else if (t > 4.5 && ++s.shut < 4)
        {
          robot.tried [{ robot.aim.kind, robot.aim.id }] = now + 60.0;
          robot.aim                                      = { };

          s.not_before = now + 0.5;
          next (0);
        }

        else if (t > 4.5)
        {
          s.shut = 0;
          Say (std::format ("the access point's menu did not open (pause phase {}): saves later", g.pause_phase != nullptr ? *g.pause_phase : 0u));
          s.not_before = now + 60.0;

          // (Twice: not this one)
          if (std::exchange (s.refused, s.point).x == s.point.x)
            s.points.push_back (s.point);

          next (0);
        }
        break;

      case 8:
        if (t > 1.5 && t < 1.6)
          buttons |= pad_a;

        if (t > 1.6)
          next (4);
        break;

      // Out of it
      case 5:
        if (t > 1.0 && std::fmod (t, 1.0) < 0.1 && menu)
          buttons |= pad_b;

        if ((! menu && t > 1.5) || t > 20.0)
        {
          // (The game still has the file open as its time changes)
          if (std::exchange (s.keep, false))
            KeepSave ();

          s.not_before = now + 30.0;
          next (0);
        }
        break;
    }

    return true;
  }

  // At an access point, whose prompt shows
  void
  SaveThere (double now, const vec_s& point)
  {
    auto& s = robot.save;

    Say (std::format ("saves the game at the access point at {}", Text (point)));

    s.before  = SavedAt ();
    s.step    = 7;
    s.at      = now;
    s.pointed = true;
    s.point   = point;
  }

  // Nobody about who fights.  (Those in battle 300 m off count as enemies too: in the Resistance Camp three of
  //   the City Ruins', and it stood on the supply trader's goods without taking them, and did not save)
  bool
  Peaceful (void)
  {
    return std::none_of (robot.enemies.begin (), robot.enemies.end (), [](const aim_s& e)
      { return ! runner.unaided || Flat (e.pos, robot.pos) < (SK_FAR_EntityRate_IsBoss (e.type) ? 150.0f : 30.0f); });
  }

  // A good moment for a menu: nobody near who fights, and it stands on its feet.  (Not right after a
  //   cutscene: Start brings up the pause screen instead)
  bool
  Calm (double now)
  {
    const auto& g = SK_FAR_Game_Globals ();

    return runner.control != 0.0 && now - runner.control > 5.0 && now - runner.since > 8.0 && runner.trying == 0.0 &&
             robot.form == form_e::foot && ! robot.riding && ! robot.digital && Peaceful () && robot.leap.begun == 0.0 && robot.climb.begun == 0.0 && ! robot.prompt &&
               g.pause_phase != nullptr && *g.pause_phase == 1 && ! TalkOpen () && ! Hacking ();
  }

  // Now is a good moment to: once in each part of the story
  void
  SaveSoon (double now)
  {
    auto& s = robot.save;

    if (! runner.keeps || s.step != 0 || s.place == runner.place || now < s.not_before || SK_FAR_RobotGear_Busy () || ! Calm (now) || ! CanSave ())
      return;

    Say (std::format ("saves the game at {}", Text (robot.pos)));

    s.before  = SavedAt ();
    s.step    = 1;
    s.at      = now;
    s.pointed = false;
  }

  // Better weapons, new chips, and a trader's shop that has opened: through the menus as a player does it
  //   (robot_gear.cpp).  True while it is at it
  bool
  Gear (double now, uint32_t& buttons)
  {
    auto&       r = robot.gear;
    std::string say;

    if (! SK_FAR_RobotGear_Busy ())
    {
      if (const std::string shop = SK_FAR_RobotGear_Shop (); ! shop.empty ())
      {
        // (Its menu is there once the world stands still.  Nothing else is pressed: cancel would close it)
        if (r.since == 0.0)
          r.since = now;

        r.vain = 0;

        if (now - runner.still_at > 1.2)
        {
          r.at    = 0;
          r.had   = SK_FAR_RobotGear_Money ();
          r.items = shop.find ("Grocery") != std::string::npos ? SK_FAR_DebugTools_ItemCount (0) + SK_FAR_DebugTools_ItemCount (1) : -1;

          for ( const auto& t : robot.traders )
            if (Flat (t.pos, robot.pos) < 5.0f)
              r.at = t.id;

          // (The name stays till the shop is closed: the game tells the trader's script by it that it was)
          SK_FAR_RobotGear_Trade (shop, say);
          Say                    (say);

          r.since = 0.0;
          r.shop  = true;
          r.next  = now + 20.0;
        }

        else if (now - r.since > 10.0)
        {
          SK_FAR_RobotGear_ShopDone ();
          r.since = 0.0;
        }
      }

      else if (runner.fair && now > r.next && robot.save.step == 0)
      {
        r.next = now + 5.0;

        if (Calm (now) && now - robot.race_at > 1.0 && SK_FAR_RobotGear_Change (say))
        {
          Say (say);
          r.next = now + 20.0;
        }
      }

      if (r.since == 0.0 && ! SK_FAR_RobotGear_Busy ())
        return false;
    }

    say.clear ();
    SK_FAR_RobotGear_Press (now, buttons, say);

    if (say.starts_with ("has its chips back"))
      runner.lost = false;

    if (! say.empty ())
      Say (say);

    if (r.shop && ! SK_FAR_RobotGear_Busy ())
    {
      r.shop = false;
      SK_FAR_RobotGear_ShopDone ();
    }

    // (One it left with as much money as before sells something else)
    if (r.at != 0 && ! SK_FAR_RobotGear_Busy ())
    {
      // (Items it does not have more of: that trader sells others)
      const bool sold = SK_FAR_RobotGear_Money () > r.had,
                 none = SK_FAR_RobotGear_Money () == r.had || (r.items >= 0 && SK_FAR_DebugTools_ItemCount (0) + SK_FAR_DebugTools_ItemCount (1) <= r.items);

      // (It sold something first, and buys with that as soon as it asks again)
      if (sold)
        r.at = 0;
      else
        r.closed [std::exchange (r.at, 0)] = now + (none ? 3600.0 : 120.0);
    }

    runner.moved   = now;
    robot.stuck_at = robot.near_since = 0.0;

    return true;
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

  // An enemy near that had its eye on the player a moment ago.  (One at 15 m lost it and found it again a few
  //   times a second, and the robot turned round each time, to the enemy and to where it was going)
  bool
  Heeds (uint32_t handle, const vec_s& p)
  {
    const auto at = robot.heeds.find (handle);
    return runner.unaided && at != robot.heeds.end () && Now () - at->second < 3.0 && Flat (p, robot.pos) < 25.0f;
  }

  // An enemy of a place that the story wants cleared (see ClearsPlace)
  bool
  Clears (const vec_s& p)
  {
    return runner.unaided && ! boss.on && robot.fight_tall > 20.0f && Now () < robot.fight_till && Flat (p, robot.fight_for) < 45.0f && std::abs (p.y - robot.fight_for.y) < robot.fight_tall;
  }

  // A marker that hangs in the air, with enemies about, stands for the place: the story goes on once the last of them is
  //   down.  (In Pascal's attacked village it hangs 16 m over the middle of three decks.  Two of the machines were
  //     left on the deck below and one flew around, and the robot looked for a way up to the marker for ten minutes)
  void
  ClearsPlace (double now)
  {
    if (! runner.unaided || boss.on || robot.form != form_e::foot || RayFunction () == nullptr)
      return;

    for ( const auto& g : robot.goals )
    {
      if (g.ringed || Flat (g.pos, robot.pos) > 60.0f || std::abs (g.pos.y - robot.pos.y) > 30.0f)
        continue;

      // (Where a script waits for a fight to be won, the same)
      const bool fight = std::any_of (robot.opens.begin (), robot.opens.end (), [&](const auto& o) { return o.name == 0 && o.id == g.id; });

      auto& a = robot.aloft [g.id];

      if (Flat (a.first, g.pos) > 1.0f || std::abs (a.first.y - g.pos.y) > 1.0f)
      {
        struct kinds_s { uint32_t was = std::exchange (ray_kinds, 1U); ~kinds_s (void) { ray_kinds = was; } } kinds;

        a.first  = g.pos;
        a.second = ! Ray ({ g.pos.x, g.pos.y + 0.5f, g.pos.z }, { g.pos.x, g.pos.y - 5.0f, g.pos.z });
      }

      if (! a.second && ! fight)
        continue;

      const auto left = std::count_if (bodies.begin (), bodies.end (), [&](const vec_s& p) { return Flat (p, g.pos) < 45.0f && std::abs (p.y - g.pos.y) < 25.0f; });

      if (left == 0)
        continue;

      // (Those left alone before count again: they could not be hurt until the talk before it was over, or stood on
      //   another deck.  And once a minute from then on)
      if (now > robot.fight_till || now - robot.cleared > 60.0)
      {
        robot.skip  .clear ();
        robot.whole .clear ();
        robot.spent .clear ();
        robot.chases.clear ();

        if (now - robot.cleared > 300.0)
          robot.no_stands.clear ();

        robot.cleared = now;

        Say (std::format ("{} at {}{}: goes for the {} enemies about", fight ? "the fight" : "the marker", Text (g.pos), fight ? "" : " hangs in the air", left));
      }

      robot.fight_for  = g.pos;

      //   (Its area reaches below the floor)
      if (fight)
        robot.fight_for.y += 2.5f;

      robot.fight_tall = 25.0f;
      robot.fight_till = now + 5.0;
      return;
    }
  }

  // The people to talk to, and the enemies in battle
  void
  ScanCharacters (const std::set <uint32_t>& talk)
  {
    uintptr_t bunker = 0;

    std::vector <vec_s> locked;

    robot.grates.clear ();
    robot.hung.clear  ();
    robot.rungs.clear ();
    bodies     .clear ();
    belts      .clear ();
    robot.gates.clear ();
    robot.books.clear ();
    robot.wrecks.clear ();
    robot.last_there = false;
    robot.train.obj = 0;

    // (Through the door: done.  After something it picked up 30 m further on, the robot walked back to the place behind it.  Not on
    //   the lift's floor, where it is to stay)
    if (robot.through_until != 0.0 && ! InShaft () && robot.buried == 0 && Flat (robot.through.pos, robot.pos) < 2.0f && std::abs (robot.through.pos.y - robot.pos.y) < 3.0f)
      robot.through_until = 0.0;
    robot.unit      = false;

    Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
    {
      uint32_t name = 0, flags = 0;
      int      hp   = 0, alert = 0;
      vec_s    p;

      if (id == 0xF1200)
        bunker = obj;

      if (id == 0xF0210 && Peek (obj + obj_pos, p) && std::abs (p.y - robot.pos.y) < 6.0f && Flat (p, robot.pos) < 90.0f)
        robot.unit = true;

      // (Of the doors across its corridor those that are locked: in the attack on the Bunker.  They stand open else)
      if (uint32_t state = 0; id == 0xF1002 && Peek (obj + obj_state, state) && state == 0x0C541C38 && Peek (obj + obj_pos, p))
        locked.push_back (p);

      // (Plain doors of the machines' tower, two metres and more wide: B opens one from half a metre before it, and nothing marks
      //   them.  With its last enemy dead the robot stood before the first of them for a minute and a half)
      //   (And a door some script waits to see opened: the one up the stairs behind Devola and Popola)
      const auto unlock = [&](void) { const auto u = runner.unaided && (id >> 16) == 0xF && Peek (obj + obj_name, name) && name != 0 ? robot.unlocks.find (name) : robot.unlocks.end (); return u != robot.unlocks.end () && Now () - u->second < 5.0; };

      if (float turn = 0.0f; ((id == 0xF5502 && Tower ()) || ((id == 0xF5500 || id == 0xF5501 || id == 0xF5503) && Tower () && Peek (obj + obj_pos, p) && std::abs (p.y - robot.pos.y) < 4.0f) || (id == 0xF0601 && Tower ()) || (id == 0xF6004 && runner.unaided && (InShaft () || robot.buried != 0) && Peek (obj + obj_pos, p) && p.y - robot.pos.y > -4.0f && p.y - robot.pos.y < (InShaft () ? 6.0f : 4.0f)) || unlock ()) && Peek (obj + obj_state, flags) && Peek (obj + 0x94, turn) && Peek (obj + obj_pos, p) && Flat (p, robot.pos) < 130.0f && std::abs (p.y - robot.pos.y) < 40.0f)
      {
        const float nx    = std::sin (turn), nz = std::cos (turn);
        const float side  = (robot.pos.x - p.x) * nx + (robot.pos.z - p.z) * nz < 0.0f ? -1.0f : 1.0f;
        const auto  place = [&](float off) { return vec_s { p.x + nx * off * side, p.y, p.z + nz * off * side }; };
        const uint32_t gate = 0xE6000000u | (handle >> 8 & 0xFFFFF);

        if (flags == 0xE241994D)
        {
          robot.gates.push_back ({ aim_e::zone, gate, place (0.65f), obj });
          robot.gates.back ().big   = id == 0xF0601;
          robot.gates.back ().local = place (id == 0xF6004 || id == 0xF0601 ? -3.0f : -9.0f); // (behind the inner door is a lift's round floor, behind the library the tower's own)
        }

        else if (gate == robot.gate && flags == 0x4BD0F3F2)
        {
          Say (std::format ("the door at {} is open: through it", Text (p)));
          robot.gate          = 0;
          robot.through.id    = gate | 0x01000000u;
          robot.through_until = Now () + 20.0;

          // (It shuts again behind the robot: not back through it)
          robot.tried [{ aim_e::zone, gate }] = Now () + 120.0;
        }
      }

      // Someone new where another one was: what the robot noted about that one is not about this one.  (It had left an
      //   enemy alone for a quarter of an hour, the game then put A2 in the same place in memory, and in her fight on
      //     the castle's bridge the robot ran past her to the marker, to and fro)
      if ((id >> 16) == 2)
      {
        if (auto& owner = robot.owners [obj]; owner != std::pair (handle, id))
        {
          if (owner.first != 0)
          {
            if (const auto s = robot.skip.find (obj); s != robot.skip.end () && s->second > Now ())
              Say (std::format ("em{:04x} is where em{:04x} was that it left alone: that does not count for it", id & 0xFFFF, owner.second & 0xFFFF));

            robot.skip .erase (obj);
            robot.whole.erase (obj);
            robot.spent.erase (obj);
          }

          owner = { handle, id };
        }
      }

      if (vec_s r; runner.unaided && (id == 0xC0007 || id == 0xC0008) && Peek (obj + obj_pos, r) && std::isfinite (r.x + r.y + r.z))
        robot.rungs.push_back (r);

      if (id == train_id)
        robot.train.obj = obj;

      if (id == 0xC510E || id == 0xC510F)
        robot.digital = true;

      //   (F0030: the Alien Ship's)
      if (vec_s d; (id == 0xF0000 || (runner.unaided && ((id & 0xFFF00) == 0xF0000 || id == 0xF1003 /* the Bunker's rooms */))) && Peek (obj + obj_pos, d) && ClassOf (obj).find ("AutoDoor") != std::string::npos)
        robot.doors.push_back (d);

      if (id == 0xC0640)
        robot.beds.insert (handle);

      if (vec_s d; runner.unaided && (id & 0xFFF00) == 0xC2000 && Peek (obj + obj_pos, d) && ClassOf (obj).find ("MovableBlock") != std::string::npos)
        robot.blocks.push_back ({ aim_e::zone, handle, d, obj, 0, false, id });

      // (9S up on Engels, between his second phase and his third: state C4h)
      //   (Engels still lies as he fell, state 3EDh: on to the marker first, he moves when the player is near)
      if (id == 0x24010)
        robot.kaiju = obj;

      // The core of the Flooded City's giant the flight unit is held to (the player's +16B20h, +16B28h): four
      //   lamps round it with their own health (+C9Ch, 2D0h apart) first, then itself (+2D28h, once +C88h is 1:
      //     exe+6b84e0).  Where they are: its hit shapes, 300h bytes each.  (The robot hung in front of it for
      //       two minutes and did nothing: it is no enemy the game knows about)
      if (int32_t held = 0; runner.unaided && id == 0x31700 && robot.form != form_e::foot)
      {
        const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

        uint32_t  whose  = 0;
        uintptr_t shapes = 0;
        int32_t   bare   = 0;

        if (Peek (player + 0x16B28, held) && held != 0 && Peek (player + 0x16B20, whose) && whose == handle &&
            Peek (obj + 0x2C68, shapes) && shapes != 0 && Peek (obj + 0xC88, bare))
        {
          static int64_t was = 0;
          int64_t        all = 0;

          for ( int i = 0 ; i < 5 ; ++i )
          {
            int32_t         left = 0;
            const uintptr_t at   = shapes + i * 0x300 + 0xE0;

            Peek (obj + (i == 0 ? 0x2D28 : 0xC9C + (i - 1) * 0x2D0), left);
            all += left;

            if ((i == 0) == (bare == 1) && Peek (obj + (i == 0 ? 0x2D28 : 0xC9C + (i - 1) * 0x2D0), left) && left > 0 && Peek (at, p) && std::isfinite (p.x + p.y + p.z))
              robot.enemies.push_back ({ aim_e::enemy, handle | (i + 1), p, at - obj_pos, left, i == 0, core_id, left });
          }

          // (It gets on: no script says so for minutes)
          if (std::exchange (was, all) != all)
            runner.moved = Now ();
        }

        return;
      }

      if (int32_t state = 0; id == 0x21100 && Peek (obj + obj_state, state) && state == 0x3ED)
        robot.lies = true;

      if (id == 0x10200 && Peek (obj + obj_pos, partner.at))
        partner.seen = Now ();

      if (vec_s at; runner.unaided && (id == 0xF0109 || id == 0xF010A) && Peek (obj + obj_pos, at) && std::isfinite (at.x + at.y + at.z) && Flat (at, robot.pos) < 150.0f)
      {
        static std::map <uint32_t, std::pair <double, belt_s>> known;

        auto&        k   = known [handle];
        const double now = Now (), t = now - k.first;

        // (Its pieces jump back to the start at the end)
        if (t > 0.15)
        {
          const vec_s v { static_cast <float> ((at.x - k.second.at.x) / t), 0.0f, static_cast <float> ((at.z - k.second.at.z) / t) };

          if (std::hypot (v.x, v.z) < 6.0f)
            k.second.v = t < 3.0 ? v : vec_s { };

          k.second.at = at;
          k.first     = now;
        }

        belts.push_back ({ at, k.second.v });
      }

      // (Someone who walks along: Pascal below the abandoned factory stood in the way on a narrow belt)
      if (vec_s at; runner.unaided && id == 0x11000 && Peek (obj + obj_pos, at) && std::isfinite (at.x + at.y + at.z))
      {
        static std::map <uint32_t, vec_s> first;

        const auto [it, fresh] = first.try_emplace (handle, at);

        if (! fresh && Flat (it->second, at) > 8.0f && Flat (at, robot.pos) < 30.0f)
          bodies.push_back (at);
      }

      if (int32_t state = 0; id == 0x10200 && Peek (obj + obj_state, state) && state == 0xC4 && Peek (obj + obj_pos, robot.fallen.pos))
      {
        robot.fallen.kind = aim_e::person;
        robot.fallen.id   = handle;
        robot.fallen.obj  = obj;
      }

      if (! (Peek (obj + obj_name, name) && Peek (obj + obj_pos, p)) || ! std::isfinite (p.x + p.y + p.z))
        return;

      // An android's body, the player's own or another player's (Em1080): no enemy.  (After the opera house's
      //   boss the robot beat its own for minutes)
      if (runner.unaided && id == body_id)
      {
        if (runner.lost && (robot.body.kind == aim_e::none || Flat (p, runner.fell) < Flat (robot.body.pos, runner.fell)) && Flat (p, runner.fell) < 12.0f && std::abs (p.y - runner.fell.y) < 6.0f)
          robot.body = { aim_e::zone, handle, p, obj };

        return;
      }

      // (Machines too: the guide to Pascal's village is one)
      if (name != 0 && ((id >> 16) == 1 || (runner.unaided && (id >> 16) == 2)))
        robot.names [name] = p;

      // A door the player opens by hand, shut: the gate up on the Resistance Camp's scaffold falls shut again once the camp was
      //   left, after the side quest that opened it
      if (int32_t state = 0; id == 0xF1600 && Peek (obj + obj_state, state) && state == static_cast <int32_t> (0xE241994D))
        robot.grates.push_back ({ aim_e::zone, 0xE4800000u | (handle >> 8 & 0xFFFF), p, obj });

      // A footbridge hung up over a gap (BehaviorScaffolding, exe+438410): it has 500 health of its own
      //   (+C6Ch), can be hit once the player is within 40 m, and comes down when that is used up
      if (int32_t state = 0, left = 0; runner.unaided && id == bridge_id && Peek (obj + obj_state, state) && state == 0x2617BFAC && Peek (obj + bridge_hp, left) && left > 0)
      {
        robot.hung.push_back (p);

        if (Flat (p, robot.pos) > 38.0f || std::abs (p.y - robot.pos.y) > 25.0f)
          return;

        robot.enemies.push_back ({ aim_e::enemy, handle, p, obj, left, false, id, 500 });
        return;
      }

      // Something to pick up: laid out (BehaviorSetItem), or an enemy dropped it
      if (runner.fair && (id == 0x70000 || id == 0x70001))
        robot.items.push_back ({ aim_e::zone, handle, p, obj, 0, false, id });

      // (9S as a small machine in the abandoned factory: stuck for good between two broken ones on a gangway)
      if (runner.unaided && (id & 0xFFFF0) == 0xF0410 && Flat (p, robot.pos) < 6.0f && ClassOf (obj).find ("Ba0410") != std::string::npos)
        robot.heaps.push_back (p);

      // A chest that is still shut.  (A locked one gives no prompt: it is left alone after 8 s)
      if (int32_t state = 0; runner.fair && id == chest_id && Peek (obj + obj_state, state) && state == 0)
        robot.items.push_back ({ aim_e::zone, handle, p, obj, 0, false, id });

      // (Not while they walk: a script may wait for where they go, and a talk or a push on the way would
      //   change where they stop.  Those who always walk, after a while)
      if (talk.contains (name) && (p.x != 0.0f || p.z != 0.0f) && ! Walks (name, p))
        robot.people.push_back ({ aim_e::person, name, p, obj });

      // A moose or a boar on its way, as long as its weapons wait for hides (item 510).  (At level 22 it still had the
      //   two weapons of the start as they were, 52,000 G, and struck three times for each small machine)
      if (int most = 0; runner.hides > 0 && (id >> 12) == 0x2A && Caged (p) > 0.0f && Flat (p, robot.pos) < 40.0f && std::abs (p.y - robot.pos.y) < 8.0f && Peek (obj + obj_hp, hp) && hp > 0 &&
                          Peek (obj + obj_hp + 4, most) && most < 6000 && EnemyLevel (obj) <= SK_FAR_DebugTools_PlayerLevel () + 3)
      {
        if (static double told = 0.0; Now () - told > 60.0)
        {
          told = Now ();
          Say (std::format ("sees an animal at {}, {:.0f} m away, and lacks {} hides for its weapons: after it", Text (p), Flat (p, robot.pos), runner.hides));
        }

        robot.enemies.push_back ({ aim_e::enemy, handle, p, obj, hp, false, id, most });
        return;
      }

      // (Nor the animals, 2Axxx: the robot ran at a moose by the City Ruins' trader)
      if (int most = 0; runner.unaided && (id >> 12) != 0x2A && (id >> 16) == 2 && Flat (p, robot.pos) < 90.0f && Peek (obj + obj_flags, flags) && (flags & 0x80000) == 0 &&
                          Peek (obj + obj_hp, hp) && hp > 0 && Peek (obj + obj_hp + 4, most) && most < 20000)
        bodies.push_back (p);

      // (The machine 9S walks about in is none.  A new one, after the last was lost: he struck at it, 0 m away)
      if (runner.unaided && id == 0x20050 && Flat (p, robot.pos) < 0.2f && std::abs (p.y - robot.pos.y) < 0.2f && AsMachine ())
      {
        Peek (obj + obj_state,     robot.machine [0]);
        Peek (obj + obj_state + 4, robot.machine [1]);
        Peek (obj + obj_hp,        robot.machine [2]);
        return;
      }

      const auto asked = robot.hacks.find (name);
      const bool hack  = runner.unaided && name != 0 && asked != robot.hacks.end () && Now () - asked->second < 5.0;

      // (Hacked: it lies there and nothing hurts it.  It struck at the first one for 14 s)
      if (runner.unaided && name != 0 && asked != robot.hacks.end () && ! hack && HacksLeft ())
        return;

      if (float turn = 0.0f; id == 0xCA102 && runner.unaided && Tower () && Flat (p, robot.pos) < 90.0f && Peek (obj + obj_state, flags) && flags == 0x27F149D4 && Peek (obj + 0x94, turn))
      {
        robot.wrecks.push_back ({ aim_e::zone, 0xE8000000u | (handle >> 8 & 0xFFFFF), { p.x + std::sin (turn) * 1.2f, robot.pos.y, p.z + std::cos (turn) * 1.2f }, obj });
        robot.wrecks.back ().local = p;
        return;
      }

      // (Three of them in the Tower's library, one in the hall and two up on the gallery, and no marker leads there)
      if (id == 0x70003 && runner.unaided && Tower () && Flat (p, robot.pos) < 90.0f)
      {
        vec_s hit = p;

        if (! Ray ({ p.x, p.y + 0.2f, p.z }, { p.x, p.y - 5.0f, p.z }, &hit))
          hit = { p.x, p.y - 1.3f, p.z };

        robot.books.push_back ({ aim_e::zone, 0xE8000000u | (handle >> 8 & 0xFFFFF), hit, obj });
        return;
      }

      // (What the story gives a place on someone has none of its own in the data: at 0 0 0.  With the last of the 2Bs dead
      //   9S went to and fro between two doors, and the area the story waits for him in was round that one's body)
      if (struct { uint32_t state, step; } is = { }; id == 0x21020 && Tower () && Peek (obj + obj_state, is) && is.state == 0xAC && is.step == 5 && Peek (obj + obj_hp, hp) && hp <= 0)
      {
        robot.last_one   = p;
        robot.last_there = true;
        return;
      }

      // (9S hacks one of the androids there, and it is flung 20 to 30 m at 45 m/s: over the edge of the platform, and it falls
      //   for good.  The story does not need it)
      if ((id >> 16) == 2 && Tower () && p.y < robot.pos.y - 25.0f && Peek (obj + obj_state, flags) && flags == 0x90)
        return;

      // (Emil's van drives round and round in the City Ruins.  Whoever wants something of him shoots at it, and it stops)
      if (id == 0x11010 && runner.unaided && Asked (0x330) && SK_FAR_DebugTools_HasToken ("q330/REQ") != 1 && SK_FAR_DebugTools_Tokens ("q330/").empty ())
      {
        const double now = Now ();

        if (Flat (robot.van.at, p) > 0.4f || now - robot.van.seen > 3.0)
        {
          robot.van.at    = p;
          robot.van.moved = now;
        }

        robot.van.seen = now;

        if (now - robot.van.moved < 1.0 && Flat (p, robot.pos) < 70.0f && std::abs (p.y - robot.pos.y) < 20.0f)
          robot.enemies.push_back ({ aim_e::enemy, handle, p, obj, 1, false, id, 500 });

        return;
      }

      if ((id >> 16) == 2 && Peek (obj + obj_flags, flags) && (flags & 0x80000) == 0 && Peek (obj + obj_hp, hp) && hp > 0 &&
            Peek (obj + obj_alert, alert) && (alert == 2 || (runner.unaided && id == 0x28801 /* a sphere: anything */) || (hack && Flat (p, robot.pos) < 45.0f && std::abs (p.y - robot.pos.y) < 12.0f) || Heeds (handle, p) || (runner.hunt && id == runner.watch) ||
                                              (Tower () /* no marker: they stand where the story goes on */ && Flat (p, robot.pos) < 130.0f && std::abs (p.y - robot.pos.y) < 40.0f) ||
                                              (Now () < robot.seek_until && Flat (p, robot.pos) < 90.0f && std::abs (p.y - robot.pos.y) < 15.0f) ||
                                              (Now () < robot.fight_till && (id >> 12) != 0x2A && Flat (p, robot.fight_for) < 45.0f && std::abs (p.y - robot.fight_for.y) < robot.fight_tall) ||
                                              (robot.errand.radius > 0.0f && Flat (p, robot.errand.mid) < robot.errand.radius + 10.0f)))
      {
        int most = 0, level = 0, state = 0;

        // (Engels lies there to be climbed, nothing hurts him: state 3EEh.  Before it, in 3EDh, a wall no
        //   one sees keeps the player from him until he has been shot at for a while)
        if (runner.unaided && id == 0x21100 && Peek (obj + obj_state, state) && state >= 0x3E8 && state < 0x3F8 && state != 0x3ED)
          return;

        Peek (obj + obj_hp + 4, most);

        // (The Amusement Park's rabbit statue: 790,340 health, and it does nothing)
        if (runner.unaided && id == 0x2B001 && most > 100000)
          return;

        if (level = EnemyLevel (obj); level > robot.foes)
          robot.foes = level;

        if (alert == 2)
          robot.heeds [handle] = Now ();

        robot.enemies.push_back ({ aim_e::enemy, handle, p, obj, hp, false, id, most });
        robot.enemies.back ().hack = hack;
      }
    });

    if (Now () - robot.spares < 2.0)
      robot.enemies.clear ();

    // (Someone beaten, in the wreck of a flight unit, with a place to press B right before them: nothing hurts them any more, the
    //   story goes on with that.  9S struck at them for three minutes)
    for ( const auto& s : robot.wrecks )
    {
      const auto by = [&](const aim_s& e) { return Flat (e.pos, s.local) < 1.5f && std::abs (e.pos.y - s.local.y) < 3.0f; };

      if (std::none_of (robot.enemies.begin (), robot.enemies.end (), by))
        continue;

      std::erase_if (robot.enemies, by);
      robot.books.push_back (s);
    }

    // The Bunker's ring, and who stands on it
    ring.obj = bunker;
    RingRead ();
    ring.shut.clear ();

    for ( size_t i = 0 ; ring.on && i < locked.size () ; ++i )
      if (const vec_s l = RingLocal (locked [i]); std::abs (std::hypot (l.x, l.y) - 46.4f) < 4.0f)
        ring.shut.push_back (std::atan2 (l.y, l.x));

    for ( auto& a : robot.people )
      a = Ringed (a, false);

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

  // A terminal in one of the Bunker's inner rooms: used by the story, unlike those along the ring, whose menu begins with
  //   Quick Save.  (The ring turns about the game's x axis, and what is on it is within 12 m of its middle there)
  bool
  InnerTerminal (uintptr_t obj)
  {
    vec_s p;
    return ring.on && Peek (obj + obj_pos, p) && std::abs (p.x - ring.mid.x) > 20.0f && ClassOf (obj).find ("BaAccess") != std::string::npos;
  }

  bool Player9S (void);

  // The small machines that blow up as they are struck: that takes half its health, or most of it
  bool
  Bursts (uint32_t type)
  {
    return type == 0x2005D || type == 0x20071 || type == 0x20075;
  }

  void
  NoteRacer (const vec_s& p, bool over, double now);

  // What the scene waits for, from the game's data
  void
  Scan (void)
  {
    // (No hunting this near to the story's marker: under the forest castle's throne it went after one boar after the other)
    const bool there = std::any_of (robot.goals.begin (), robot.goals.end (), [&](const aim_s& g) { return Flat (g.pos, robot.pos) < 60.0f; });

    const auto goals = robot.goals;
    const auto names = robot.names;

    robot.goals.clear (); robot.people.clear (); robot.zones.clear (); robot.enemies.clear (); robot.doors.clear (); robot.heaps.clear (); robot.items.clear (); robot.finals.clear (); robot.cage.clear ();
    robot.errands.clear (); robot.names.clear (); robot.beds.clear (); robot.blocks.clear (); robot.traders.clear ();
    robot.fallen = { };
    robot.body   = { };
    robot.lies   = false;

    if (static double looked = 0.0; std::abs (Now () - looked) > 2.0)
    {
      looked       = Now ();
      runner.hides = runner.fair && ! boss.on && ! there && looked > robot.fight_till ? SK_FAR_RobotGear_Lacks (510) : 0;
    }
    robot.digital = false;

    static SK_FAR_ScriptTrigger triggers [1024];
    const size_t                n = std::min (SK_FAR_FPSFixes_ScriptTriggers (triggers, std::size (triggers)), std::size (triggers));

    std::set <uint32_t> talk, hit;

    // Side quests asked for: who has something to say for them now.  (Each talk in the scripts names the story's states it counts
    //   in.  In the Amusement Park it went round the machines that stand about there, for ten minutes, and past those with a stamp)
    std::set <uintptr_t> theirs;

    if (! Sole ().empty () && ! runner.scenes [runner.scene].quests.story)
    {
      for ( size_t i = 0 ; i < n ; ++i )
        for ( const uint32_t quest : Sole () )
          if (strstr (triggers [i].when, std::format ("q{:03x}", quest).c_str ()) != nullptr)
            theirs.insert (triggers [i].script);
    }

    const auto counts = [](const SK_FAR_ScriptTrigger& t)
    {
      static std::map <std::string, std::pair <double, bool>> known;

      if (t.when [0] == '\0')
        return true;

      for ( std::string_view left = t.when ; ! left.empty () ; )
      {
        const size_t      end  = left.find (' ');
        const std::string word = std::string (left.substr (0, end));
        const bool        none = word [0] == '!';

        left = end == std::string_view::npos ? std::string_view { } : left.substr (end + 1);

        auto& [at, has] = known [none ? word.substr (1) : word];

        if (std::abs (Now () - at) > 0.4)
        {
          at  = Now ();
          has = SK_FAR_DebugTools_HasToken ((none ? word.substr (1) : word).c_str ()) == 1;
        }

        if (has != none)
          return true;
      }

      return false;
    };

    // (Which scripts have someone it is in a talk with, and until when their places to go to wait.  Pascal asks A2 to
    //   delete their memories, and the robot walked out by the door behind them: that leaves them there, for good)
    static std::map <uintptr_t, double> in_talk;

    for ( size_t i = 0 ; i < n ; ++i )
    {
      const auto& t = triggers [i];

      if (t.busy && ! t.done && t.event == event_talk && robot.answered.contains (t.sender))
        in_talk [t.script] = std::max (in_talk [t.script], Now () + 3.0);

      if (t.done || t.busy)
        continue;

      if (t.event == event_talk)
      {
        if (! theirs.empty () && ! (theirs.contains (t.script) && counts (t)))
          continue;

        talk.insert (t.sender);

        // (Someone it has talked to waits for another talk now, beside the story's marker or with none about: at once, not in
        //   ten minutes.  Pascal among the dead machine children, who asks A2 for something only when talked to a second time)
        const double now  = Now ();
        const auto   who  = names.find (t.sender);
        bool         next = robot.waits_for [t.sender].insert (t.trigger << 16 ^ t.state).second;

        // (Back at its question of two answers: the first was "not now".  Pascal's)
        if (robot.chose_by == t.sender && now - robot.chose_when > 1.5)
        {
          if (now - robot.chose_when < 12.0 && ! next)
            next = robot.second.insert (t.sender).second;

          robot.chose_by = 0;
        }

        if (next && runner.unaided && robot.answered.contains (t.sender) && who != names.end () && Flat (who->second, robot.pos) < 15.0f &&
              (std::any_of  (goals.begin (), goals.end (), [&](const aim_s& g) { return Flat (g.pos, who->second) <   8.0f; }) ||
               std::none_of (goals.begin (), goals.end (), [&](const aim_s& g) { return Flat (g.pos, robot.pos)   < 400.0f; })))
        {
          Say (std::format ("{:08x} has more to say", t.sender));

          robot.more [t.sender] = now;
          in_talk    [t.script] = now + 40.0;
        }

        // (Until it has pressed the button at them)
        if (const auto it = robot.more.find (t.sender); it != robot.more.end () && (now - it->second > 60.0 || (robot.asked == t.sender && robot.talked > it->second + 0.5)))
          robot.more.erase (it);
      }
    }

    for ( size_t i = 0 ; i < n ; ++i )
    {
      const auto& t = triggers [i];

      if (t.event != event_hit || t.done || t.busy)
        continue;

      if (const auto it = in_talk.find (t.script); it == in_talk.end () || it->second < Now () || it->second > Now () + 60.0)
        hit.insert (t.sender);
    }

    // (Held in one place for a while, by a play in a theatre, a talk or a cutscene: who it did not get to meanwhile it can get to
    //   now.  In the Amusement Park's theatre it gave up on the usher with the stamp, and they came to it after the play)
    if (static vec_s stood; ! Sole ().empty () && Flat (stood, robot.pos) > 0.5f)
    {
      static double since = 0.0;

      if (const double now = Now (); std::exchange (since, now) < now - 8.0 && since != 0.0)
      {
        std::erase_if (robot.tried,  [&](const auto& t) { return t.first.first == aim_e::person && ! robot.answered.contains (t.first.second); });
        std::erase_if (robot.failed, [&](const auto& t) { return t.first.first == aim_e::person && ! robot.answered.contains (t.first.second); });
      }

      stood = robot.pos;
    }

    // (The characters first: the Bunker's ring is one, and the scripts' places there are its own)
    ScanCharacters   (talk);

    // (The one at the top of the tower in the Amusement Park first: nothing hurts 21074 beside it before that one is down)
    if (runner.unaided && std::any_of (robot.enemies.begin (), robot.enemies.end (), [](const aim_s& e) { return e.type == ringed_id && e.hp > 0; }))
      std::erase_if (robot.enemies, [](const aim_s& e) { return e.type == 0x21074; });

    // (The three spikes around the machines' tower in the City Ruins' crater: open to a hack while +980h is set, and from
    //   one place at their feet only.  The markers hang 10 m up, 7 to 19 m from them)
    robot.panels.clear ();

    if (runner.unaided && Player9S ())
      Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
      {
        if (vec_s p, from; id >= 0xC6001 && id <= 0xC6003 && Peek (obj + obj_pos, p) && Peek (obj + 0xAC0, from) && Flat (p, from) < 12.0f)
          if (int open = 0; Peek (obj + 0x980, open) && open == 1)
            robot.panels.emplace_back (p, from);
      });

    robot.checks.clear ();
    robot.opens .clear ();
    ScanLevelScripts (hit);

    // (The mark on who gives a side quest goes out as the player comes near: still there, until it is taken on.  2B turned
    //   round 50 m from the machine that looks for its sister, q110, went off until the mark was back, and turned round again)
    if (! Sole ().empty ())
    {
      const double now = Now ();

      // (A mark that hangs on someone who is not there reads as the middle of the map.  The lost girl was back with her sister,
      //   and the robot walked off from the village to the middle of the City Ruins)
      std::erase_if (robot.errands, [](const errand_s& e) { return std::hypot (e.pos.x, e.pos.z) < 3.0f && std::abs (e.pos.y) < 4.0f; });

      // (A mail to read, and the mark on the Resistance Camp's access point: any of them does, see MailOf)
      std::erase_if (robot.errands, [](const errand_s& e)
      {
        return ((e.quest == 0x170 && SK_FAR_DebugTools_HasToken ("q170/RUN_1") == 1) || (e.quest == 0x181 && (SK_FAR_DebugTools_HasToken ("q181/RUN_1") == 1 || SK_FAR_DebugTools_HasToken ("q181/DONE") == 1))) &&
                 Flat (e.pos, { 243.3f, 9.5f, 671.6f }) < 3.0f;
      });

      // (Behind the Manager's gate in the Resistance Camp, which opens once his own quest is done)
      if (Asked (0x121) && SK_FAR_DebugTools_HasToken ("q121/DONE") != 1)
        std::erase_if (robot.errands, [](const errand_s& e) { return e.quest == 0x140 || e.quest == 0x650; });

      // (Into the store room there only by asking its client, and again after leaving it.  Its mark is on what is in there)
      if (InStore (false) && Flat (robot.pos, { 324.3f, 9.6f, 652.2f }) > 27.0f)
        for ( auto& e : robot.errands )
          if (e.quest == 0x650 || e.quest == 0x651)
          {
            e.pos    = { 338.5f, 9.5f, 679.3f };
            e.what   = errand_s::report;
            e.radius = 0.0f;
          }

      // (Each Lunar Tear is marked three times, the others 36 m beside it, out over the sea in the Flooded City.  There the
      //   flower grows in the side of a step, and 2B stood above it: only from the slab below does it show its button)
      std::set <uint32_t> tears;

      for ( const auto& e : robot.errands )
        if (e.quest == 0x330)
          tears.insert (e.id);

      std::erase_if (robot.errands, [&](const errand_s& e)
      {
        return e.quest == 0x330 && (tears.contains (e.id - 1) || tears.contains (e.id - 2));
      });

      for ( auto& e : robot.errands )
        if (e.id == 0x68426703)
        {
          e.pos    = { 425.5f, -80.7f, 891.5f };
          e.radius = 0.0f;
        }

        // (In a hollow in the desert's rocks, open only from above.  The way there: through the caves to their northern end, round
        //   and up into the grotto with the chests, from its slope over the rocks to an item, and from there twice over a gap with
        //     the Pod.  The ground goes on under the rocks, whose undersides no ray sees: a floor there is no way)
        else if (e.id == 0x322E8D98)
        {
          static constexpr vec_s over [] = { { -314.5f, -25.7f, -125.0f }, { -302.0f, -25.5f, -30.0f }, { -290.0f, -10.5f, 15.0f }, { -296.0f, 3.0f, -12.0f }, { -304.0f, 15.6f, -40.0f }, { -310.0f, 20.5f, -32.0f }, { -318.5f, 27.6f, -25.5f },
                                             { -333.0f, 34.3f, -19.5f }, { -359.0f, 36.0f, -18.0f }, { -376.0f, 25.0f, -26.0f }, { -390.0f, 27.0f, -33.0f }, { -413.0f, 30.2f, -25.0f }, { -438.0f, 21.2f, -10.0f }, { -438.0f, 17.5f, 18.0f }, { -455.0f, 16.4f, 16.0f } };
          static constexpr size_t gaps   = 12; // (from here on they are reached in leaps of 15 to 22 m)
          static size_t           next   = 0;

          const bool inside = robot.pos.x > -494.0f && robot.pos.x < -459.0f && robot.pos.z > 0.5f && robot.pos.z < 34.0f && robot.pos.y > 6.5f && robot.pos.y < 18.0f;

          for ( size_t i = std::size (over) ; i > next ; --i )
            if (Flat (robot.pos, over [i - 1]) < 2.5f && std::abs (robot.pos.y - over [i - 1].y) < 1.6f)
            {
              Say (std::format ("is at place {} of {} on the way over the rocks", i, std::size (over)));
              next = i;
            }

          // (Fallen off: to the nearest of them again, or all the way round)
          if (int32_t state = 0 ; next > 0 && next < std::size (over) && robot.pos.y < std::min (over [next - 1].y, over [next].y) - 5.0f && Peek (reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) + obj_state, state) && state >= 0 && state <= 3)
          {
            Say (std::format ("fell off the way over the rocks, at {}", Text (robot.pos)));

            size_t to = 0;

            for ( size_t i = 0 ; i < next ; ++i )
              if (Flat (robot.pos, over [i]) < 25.0f && std::abs (robot.pos.y - over [i].y) < 8.0f)
                to = i;

            next = to;
          }

          if (next >= gaps && next < std::size (over) && ! robot.hurls)
          {
            robot.hurls    = true;
            robot.hurls_at = now;
            ground.leaps.clear ();
          }

          if (inside)
            next = std::size (over);
          else if (next == std::size (over) && robot.pos.y < 6.5f)
            next = 0;

          if (next < std::size (over))
            e.pos = over [next];

          e.radius = 0.0f;
        }

      // (Its mark is only on the mall, and it looked for a way to all its corners)
      std::erase_if (robot.errands, [](const errand_s& e) { return e.quest == 0x071 && SK_FAR_DebugTools_HasToken ("q071/RUN_1") == 1; });

      // (The client of "11B's Memento" is in the flight units' hangar, behind the far door of the one that has no shop.  Her mark is
      //   where that is once the ring has turned there, and from anywhere else it lies behind the shop's back wall)
      if (ring.on)
      {
        for ( auto& e : robot.errands )
          if (std::any_of (std::begin (hangar_marks), std::end (hangar_marks), [&](uint32_t m) { return e.id == m; }))
          {
            e.pos    = RingToWorld (hangar_far);
            e.radius = 0.0f;
          }
      }

      // (Up in the Bunker, and there is another down here.  9S could report to Pascal, and walked about under the Bunker's place)
      if (! ring.on && robot.pos.y < 100.0f)
      {
        std::set <uint32_t> below;

        for ( const auto& e : robot.errands )
          if (e.pos.y < 100.0f)
            below.insert (e.quest);

        std::erase_if (robot.errands, [&](const errand_s& e) { return e.pos.y > 120.0f && std::hypot (e.pos.x, e.pos.z) < 140.0f && below.contains (e.quest); });
      }

      for ( const auto& e : robot.errands )
        if (e.what == errand_s::offered && Asked (e.quest))
          robot.kept [e.id] = { e, now };

      std::erase_if (robot.kept, [&](const auto& k)
      {
        const auto& [e, seen] = k.second;

        if (now - seen > 150.0 || Flat (e.pos, robot.pos) > 110.0f || SK_FAR_DebugTools_HasToken (std::format ("q{:03x}/REQ", e.quest).c_str ()) != 1)
          return true;

        if (std::none_of (robot.errands.begin (), robot.errands.end (), [&](const errand_s& o) { return o.id == k.first; }))
          robot.errands.push_back (e);

        return false;
      });

      // (A race: to where it ends, and past everything.  The marks on the map are on the one it runs against, and it would have
      //   looked after him)
      static constexpr struct { const char* state; vec_s end; } races [] =
      {
        { "q300/RUN_1", {  17.0f,  -0.3f, 286.0f } },
        { "q300/RUN_3", {  26.0f,  24.6f, 445.5f } },
        { "q300/RUN_5", { 230.0f, -11.0f, 336.0f } },
      };

      for ( const auto& race : races )
      {
        if (Asked (0x300) && SK_FAR_DebugTools_HasToken (race.state) == 1)
        {
          const bool over = SK_FAR_DebugTools_HasToken ("lace_winer") == 1 || SK_FAR_DebugTools_HasToken ("lace_failure") == 1;

          // (Where he runs is the way.  The one it knew went round half the City Ruins, and it was 170 m behind at the end: the
          //   next time it runs after him)
          if (const auto him = std::find_if (robot.errands.begin (), robot.errands.end (), [](const errand_s& o) { return o.quest == 0x300; }); him != robot.errands.end ())
            NoteRacer (him->pos, over, now);

          // (Over, or not begun: he stands there, and has something to say, or another race to offer.  The map shows where)
          if (over || (robot.racer_at != 0.0 && Flat (robot.racer, race.end) < 8.0f && Flat (robot.pos, race.end) < 15.0f))
            continue;

          std::erase_if (robot.errands, [](const errand_s& o) { return o.quest == 0x300; });
          robot.errands.push_back ({ .id = 0x300A000 + static_cast <uint32_t> (&race - races), .quest = 0x300, .what = errand_s::objective, .pos = race.end });

          robot.race_at   = now;
          robot.escort_at = -1e9;
        }
      }

      // (And from in there it never was on the map)
      if (Asked (0x110) && Flat (robot.pos, { 446.1f, -0.7f, -47.4f }) < 110.0f && SK_FAR_DebugTools_HasToken ("q110/REQ") == 1 &&
            std::none_of (robot.errands.begin (), robot.errands.end (), [](const errand_s& o) { return o.quest == 0x110; }))
        robot.errands.push_back ({ .id = 0x9B606C0F, .quest = 0x110, .what = errand_s::offered, .pos = { 446.1f, -0.7f, -47.4f } });

      if (Asked (0x110) && SK_FAR_DebugTools_HasToken ("q110/CLR") == 1 && SK_FAR_DebugTools_HasToken ("q110/DONE") != 1 &&
            std::none_of (robot.errands.begin (), robot.errands.end (), [](const errand_s& o) { return o.quest == 0x110; }))
        robot.errands.push_back ({ .id = 0xF5BFE119, .quest = 0x110, .what = errand_s::report, .pos = { 446.1f, -0.7f, -47.4f } });
    }

    // (On top of the machines' unit in the forest a broken machine asks to be killed, by the button, which shows only right
    //   beside it.  Then the story goes on; its marker is 50 m below, outside, and the robot looked for a way to that)
    if (runner.unaided && ! robot.checks.empty ())
      Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
      {
        uint32_t name = 0;
        vec_s    p;

        if (! (Peek (obj + obj_name, name) && robot.checks.contains (name) && Peek (obj + obj_pos, p) && std::abs (p.y - robot.pos.y) < 2.5f))
          return;

        if (const float d = Flat (p, robot.pos); d < (robot.goals.empty () || robot.blocked != 0 ? 150.0f : 40.0f))
        {
          aim_s a = { aim_e::zone, handle, p, obj, 0, false, id };

          robot.items.push_back (a);

          a.story = true;
          robot.zones.push_back (a);
        }
      });

    for ( auto& g : robot.goals )
      for ( const auto& p : robot.panels )
        if (Flat (g.pos, p.first) < 20.0f)
          g.pos = p.second;

    // (Back at the tower with the three keys: the only marker is at the tower itself, which answers that its sub-units are locked.
    //   Each spike takes a key first, by the button, at the red circle in front of it, and is hacked then.  9S stood at the tower
    //   and hacked it in vain until the run was over)
    robot.keyed.clear ();

    if (runner.unaided && Player9S ())
    {
      std::vector <aim_s> spikes;

      Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
      {
        uint32_t state [2] = { };
        int      open      = 0;
        float    heading   = 0.0f;
        vec_s    p, from;

        if (id < 0xC6001 || id > 0xC6003 || ! Peek (obj + obj_pos, p) || ! Peek (obj + 0xAC0, from) || ! Peek (obj + 0x980, open) || ! Peek (obj + 0x94, heading) ||
            ! Peek (obj + obj_state, state [0]) || ! Peek (obj + obj_state + 4, state [1]))
          return;

        if (std::none_of (robot.goals.begin (), robot.goals.end (), [&](const auto& g) { return Flat (g.pos, p) < 70.0f; }))
          return;

        if (open == 1 && Flat (p, from) < 12.0f)
          spikes.push_back ({ aim_e::goal, handle, from });

        // (It waits for a key, and there is one)
        else if (state [0] == 0x537BEE1A && state [1] == 2)
        {
          spikes.push_back ({ aim_e::goal, handle, { p.x + 4.2f * std::sin (heading), p.y, p.z + 4.2f * std::cos (heading) } });
          robot.keyed.emplace_back (p, spikes.back ().pos);
        }
      });

      if (! spikes.empty () && std::none_of (robot.goals.begin (), robot.goals.end (), [&](const auto& g) { return std::any_of (robot.panels.begin (), robot.panels.end (), [&](const auto& p) { return Flat (g.pos, p.second) < 0.1f; }); }))
        robot.goals = spikes;
    }

    // (Devola and Popola hold the machines off while 9S hacks the tower, for three minutes: past them, to where it is hacked from.
    //   Right at its door he is moved back, and the hack is off)
    if (runner.unaided && Player9S () && runner.place.starts_with ("260_00_CD"))
      for ( auto& g : robot.goals )
        if (g.id == 0x38769FC0)
        {
          g.pos.x         -= 4.7f;
          robot.field.pass = std::max (robot.field.pass, Now () + 3.0);
          robot.fight_till = 0.0;
          robot.aloft [g.id] = { g.pos, false };
          robot.tried.erase ({ aim_e::goal, g.id });
        }

    // (The boxes in the machines' unit in the Flooded City: only the first has a marker.  The next marker is at the lift, whose
    //   button is crossed out until the others are hacked too, and it pressed that for five minutes)
    if (runner.unaided && Player9S () && HacksLeft ())
    {
      std::vector <aim_s> boxes;

      Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
      {
        uint32_t name = 0, state = 0;
        vec_s    p;

        if (id != 0xF2016 || ! Peek (obj + obj_name, name) || ! Peek (obj + obj_state, state) || state == 0x4BD0F3F2 || ! Peek (obj + obj_pos, p) || Flat (p, robot.pos) > 120.0f)
          return;

        if (const auto h = robot.hacks.find (name); h != robot.hacks.end () && Now () - h->second < 5.0)
          boxes.push_back ({ aim_e::goal, handle, p });
      });

      if (! boxes.empty ())
      {
        robot.goals = boxes;

        for ( const auto& b : boxes )
          robot.panels.emplace_back (b.pos, b.pos);
      }
    }

    // (Something is to be opened, and the only marker is far from it: in the tower in the Amusement Park a box to hack, 18 m above
    //   the floor 9S begins on.  The marker was near the Resistance Camp, 570 m away, and the robot went and stood there)
    if (runner.unaided && Player9S () && ! robot.opens.empty ())
    {
      std::vector <aim_s> open;
      std::vector <vec_s> doors, cabins;

      Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
      {
        if (vec_s p; (id == 0xF0202 || id == 0xF0200) && Peek (obj + obj_pos, p))
          (id == 0xF0202 ? doors : cabins).push_back (p);
      });

      for ( const auto& o : robot.opens )
      {
        aim_s a    = { aim_e::goal, o.id, o.pos };
        bool  done = false;

        Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
        {
          uint32_t name = 0, state = 0;
          vec_s    p;

          if (o.name == 0 || ! Peek (obj + obj_name, name) || name != o.name || ! Peek (obj + obj_state, state) || ! Peek (obj + obj_pos, p))
            return;

          done  = state == 0x4BD0F3F2;
          a.id  = handle;
          a.pos = p;

          if (id == 0xF2016 && ! done)
            robot.panels.emplace_back (p, p);
        });

        if (done || Flat (a.pos, robot.pos) > 250.0f)
          continue;

        // (By the lift to its floor: into the cabin first.  From the park the search for a way ended 74 m from it, outside)
        for ( const auto& up : doors )
          for ( const auto& low : doors )
            if (low.y < up.y - 8.0f && Flat (low, up) < 1.5f && Flat (up, a.pos) < 40.0f && std::abs (a.pos.y - up.y) + 8.0f < a.pos.y - robot.pos.y)
              for ( const auto& c : cabins )
                if (Flat (c, low) < 4.0f)
                {
                  a.id  = o.id + 1;
                  a.pos = { c.x, low.y, c.z };
                }

        open.push_back (a);
      }

      const auto away = [&](const aim_s& g) { return std::none_of (open.begin (), open.end (), [&](const aim_s& o) { return Flat (o.pos, g.pos) < 150.0f; }); };

      if (! open.empty () && std::all_of (robot.goals.begin (), robot.goals.end (), away))
      {
        robot.goals = open;

        if (static uint32_t said = 0; std::exchange (said, open.front ().id) != open.front ().id)
          Say (std::format ("the story waits for {} near {}", robot.opens.front ().name == 0 ? "a fight to be won" : "something to be opened", Text (open.front ().pos)));
      }
    }

    // (A marker in the lift it came up with, which stays for good, and another one: it is past that.  In the machines' unit in
    //   the forest it went back down to it from every floor)
    if (runner.unaided && robot.goals.size () > 1)
    {
      std::vector <vec_s> cabins;

      Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
      {
        if (vec_s p; id == 0xF0200 && Peek (obj + obj_pos, p) && p.y < robot.pos.y - 8.0f)
          cabins.push_back (p);
      });

      const auto past = [&](const aim_s& g)
      {
        return std::any_of (cabins.begin (), cabins.end (), [&](const vec_s& p) { return Flat (p, g.pos) < 2.5f && std::abs (p.y - g.pos.y) < 4.0f; });
      };

      if (std::any_of (robot.goals.begin (), robot.goals.end (), [&](const aim_s& g) { return ! past (g); }))
        std::erase_if (robot.goals, past);
    }

    // (An area on someone: around them, see ScanCharacters)
    if (Tower ())
    {
      const auto none = [](const aim_s& a) { return Flat (a.pos, { }) < 0.5f && std::abs (a.pos.y) < 1.0f; };

      if (robot.last_there)
      {
        for ( auto& z : robot.zones )
          if (none (z))
            z.pos = robot.last_one;
      }

      else
        std::erase_if (robot.zones, none);
    }

    ClearsPlace      (Now ());

    // At the story's marker, and nothing happens: a battle may wait for machines that have not seen the
    //   player.  (The attack on the Resistance Camp: four stood 30 to 70 m off, and the robot at the marker till the end)
    if (const double now = Now (); runner.unaided && robot.aim.kind != aim_e::person && now > robot.seek_until && now - runner.moved > 12.0 &&
          std::any_of (robot.goals.begin (), robot.goals.end (), [&](const aim_s& g) { return Flat (g.pos, robot.pos) < 6.0f && std::abs (g.pos.y - robot.pos.y) < 5.0f; }) &&
          std::none_of (robot.enemies.begin (), robot.enemies.end (), [&](const aim_s& e)
            { const auto s = robot.skip.find (e.obj); return Flat (e.pos, robot.pos) < 60.0f && (s == robot.skip.end () || s->second < now); })) // (four far out in the City Ruins were in battle)
    {
      if (! bodies.empty ())
        Say (std::format ("is at the story's marker and nothing happens: goes for the {} enemies about that have not seen it", bodies.size ()));

      //   (And those it had left alone: the last two there, which it had not hurt in 20 s, stood 3 m from it for five minutes)
      robot.skip .clear ();
      robot.whole.clear ();
      robot.spent.clear ();

      robot.seek_until = now + 45.0;
    }

    if (! robot.rungs.empty ())
      AddRungs ();

    // The story's marker in a room of the Bunker, behind a terminal there: that is what it waits for.  (The machine room,
    //   as 9S: the marker is 15 m on, inside the machines, and the robot ran to and fro before the terminal)
    if (runner.unaided && ring.on && ! robot.goals.empty ())
    {
      Characters ([&](uint32_t, uintptr_t obj, uint32_t)
      {
        vec_s p;

        if (! (InnerTerminal (obj) && Peek (obj + obj_pos, p) && std::abs (p.y - robot.pos.y) < 4.0f && Flat (p, robot.pos) < 40.0f))
          return;

        for ( auto& g : robot.goals )
        {
          if (Flat (g.pos, p) < 20.0f && std::abs (g.pos.y - p.y) < 4.0f)
          {
            g.pos   = { p.x, p.y - 1.3f, p.z };
            g.local = RingLocal (g.pos);
          }
        }
      });
    }

    // (Here for a side quest: the story's markers only as long as the map has nothing of it yet)
    if (! Sole ().empty ())
    {
      if (std::any_of (robot.errands.begin (), robot.errands.end (), [](const errand_s& e) { return Asked (e.quest); }))
      {
        robot.offered         = true;
        robot.elsewhere.since = 0.0;
      }

      else if (robot.elsewhere.since == 0.0)
        robot.elsewhere.since = Now ();

      //   (Offered as well once the story has anything of it: some begin with a call or a mail, and the map has nothing)
      robot.offered |= std::any_of (robot.states.begin (), robot.states.end (), [](const auto& s) { return ! s.second.empty (); });

      //   (Or a player has to come by by chance: Emil's flower in the mall.  2B went off to the boss in the Flooded City)
      robot.offered |= GuideStarts ();

      //   (Or, asked to, whenever the map has nothing of it: the Commander's is given in the Bunker, before the flight down)
      const bool story = runner.scenes [runner.scene].quests.story && robot.elsewhere.since != 0.0 && Now () - robot.elsewhere.since > 15.0;

      if ((robot.offered && ! story) || Now () - runner.since < 40.0)
        robot.goals.clear ();
    }
  }

  // Puts the player somewhere and keeps them there for a moment: far away, the ground loads first
  void
  Put (const vec_s& to, const vec_s& facing, double secs)
  {
    robot.hold       = to;
    robot.hold_yaw   = std::atan2 (facing.x - to.x, facing.z - to.z);
    robot.hold_until = Now () + secs;
    robot.hold_far   = secs > 10.0;
    robot.hold_stood = 0.0;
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
    ptrdiff_t asked   = 0;                 // a Pod program is asked for (its button is down) ... (exe+529209)
    ptrdiff_t program = 0;                 // ... and its number, 1 to 24 (exe+6e6650)
    ptrdiff_t wind    = 0;                 // a sandstorm's push on it, metres in 1/60 s (exe+4e2f83)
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

      if (const uint8_t* s = SK_FAR_Input_FindPattern ( "Pod program asked for",
            "44 39 AF ?? ?? ?? ?? 74 ?? 49 63 87 ?? ?? ?? ?? 8B 84 83 ?? ?? ?? ?? 39 87 ?? ?? ?? ?? 0F 85" );
          s != nullptr && Peek (reinterpret_cast <uintptr_t> (s) + 3, a) && Peek (reinterpret_cast <uintptr_t> (s) + 25, b))
      {
        f.asked   = a;
        f.program = b;
      }

      if (const uint8_t* s = SK_FAR_Input_FindPattern ( "Sandstorm push",
            "4C 8D B1 ?? ?? ?? ?? 48 8B F1 49 8B CE E8 ?? ?? ?? ?? 85 C0 74 ?? 48 8D 8E ?? ?? ?? ?? E8" );
          s != nullptr && Peek (reinterpret_cast <uintptr_t> (s) + 3, a))
        f.wind = a;

      return f;
    } ();

    return fields;
  }

  // Every Pod program in turn, whichever the Pods carry (scenes pods): the robot never uses one, and each has
  //   moves of its own that FAR's frame-rate fixes change.  Asked for as the game's button does: held for
  //     a moment, every second round long enough to charge it
  struct pods_s
  {
    bool     on    = false;
    int      only  = 0;                    // one program, 0: all of them
    int      count = 0;                    // asked for so far
    bool     down  = false;
    double   at    = 0.0;                  // when the last one was asked for
  } pods;

  // One of them, as if its button were pressed.  (Whether the Pod carries it is not asked)
  constexpr int scanner = 24;

  void
  PodPrograms (double now)
  {
    constexpr int    programs = 24;
    constexpr double every    = 7.0;

    const auto& f      = PlayerFields ();
    const auto  player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

    if (player == 0 || f.asked == 0 || f.program == 0)
    {
      pods.down = false;
      return;
    }

    if (pods.down)
    {
      if (now - pods.at > (((pods.count - 1) / programs) % 2 == 1 ? 2.0 : 0.25))
      {
        Poke (player + f.asked,   0);
        Poke (player + f.program, 0);

        pods.down = false;
      }

      return;
    }

    if (int32_t asked = 1; (! pods.on) || now - pods.at < every || ! Peek (player + f.asked, asked) || asked != 0)
      return;

    Poke (player + f.program, pods.only != 0 ? pods.only : 1 + pods.count % programs);
    Poke (player + f.asked,   1);

    pods.count++;
    pods.down = true;
    pods.at   = now;
  }

  // On foot (the flight unit's view 0), or the unit's form.  Its mobile form is the game's own test
  //   (exe+4f6a00): the right stick's angle, turned by the camera's ('yaw'), is where the unit faces and
  //     fires, as in a hacking game; 'facing' is where it faces now, in either form
  form_e
  Form (float& yaw, float& facing, int32_t& view)
  {
    const auto& f       = PlayerFields ();
    const auto  player  = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
    int32_t     fighter = 1;

    view = 0;

    if (player == 0 || f.fighter == 0 || f.yaw == 0 || f.facing == 0 ||
        ! (Peek (player + f.fighter, fighter) && Peek (player + f.view, view) && Peek (player + f.facing, facing)) || view == 0)
      return form_e::foot;

    if (fighter == 0 && (view == 1 || view == 2 || (view >= 7 && view <= 9)) && Peek (player + f.yaw, yaw))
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

  // A lock-on whose enemy is gone, let go with another tap.  (Pressed for less than 0.2 s, the game keeps it until the
  //   next tap, also when its enemy has died, and 9S hacks nothing but what is locked on: in front of the factory's
  //     first defense nothing happened with the button held)
  bool
  LockDrops (double now, uint32_t& buttons)
  {
    const auto& f      = PlayerFields ();
    const auto  player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
    uint32_t    lock   = 0, target = 0;

    if (player == 0 || f.lock == 0 || ! (Peek (player + f.lock, lock) && Peek (player + f.target, target)) || lock == 0 || target != 0)
      return false;

    if (now - robot.lock_tap >= 0.6)
      robot.lock_tap = now;

    if (now - robot.lock_tap < 0.1)
      buttons |= pad_lt;

    return true;
  }

  // How far the camera looks past a place, in radians: sideways (as Steer's x: above 0, it is to the
  //   right) and up or down (above 0: higher)
  void
  AimError (const vec_s& at, float& side, float& up)
  {
    const float fx = robot.look.x - robot.cam.x, fz = robot.look.z - robot.cam.z;
    const float dx = at.x         - robot.cam.x, dz = at.z         - robot.cam.z;

    side = std::atan2 (dz * fx - dx * fz, dx * fx + dz * fz);
    up   = std::atan2 (at.y - robot.cam.y, std::hypot (dx, dz)) -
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

  // The mouth of the Flooded City's giant: how far it is open, and its middle.  The rail cannon's shell takes
  //   the same two places (exe+511347: 165 units in front of the bones 11h and 10h), and hits if they are
  //     more than 10 apart and it flies in between
  float
  KaijuMouth (vec_s& middle)
  {
    static_assert (sizeof (vec_s) == 12);

    const uintptr_t obj = robot.kaiju;

    uintptr_t table = 0, bones = 0;
    int32_t   count = 0;

    if (obj == 0 || ! Peek (obj + 0x558, table) || ! Peek (obj + 0x560, bones) || ! Peek (obj + 0x568, count) || table == 0 || bones == 0)
      return 0.0f;

    const auto place = [&](int bone, vec_s& at)
    {
      uint16_t i = 0;
      vec_s    out;

      if (! Peek (table + ((bone >> 8) & 15) * 2, i) || i == 0xFFFF || ! Peek (table + (((bone >> 4) & 15) + i) * 2, i) || i == 0xFFFF ||
          ! Peek (table + ((bone & 15) + i) * 2, i)  || i >= count)
        return false;

      if (! Peek (bones + i * 0xB0 + 0x20, out) || ! Peek (bones + i * 0xB0 + 0x30, at))
        return false;

      at.x += out.x * 165.0f; at.y += out.y * 165.0f; at.z += out.z * 165.0f;
      return true;
    };

    vec_s low, high;

    if (! place (0x11, low) || ! place (0x10, high))
      return 0.0f;

    middle = { (low.x + high.x) / 2.0f, (low.y + high.y) / 2.0f, (low.z + high.z) / 2.0f };
    return std::abs (low.y - high.y);
  }

  // Where the Pod shoots on foot: at what the camera looks at, or, where the camera looks on from above
  //   or from the side, where the right stick points on the screen, level or in the camera's plane (and
  //     where 2B faces without it).  The test is the one the shots take (exe+48af53)
  enum class pod_e { camera, above, side };

  using seen_above_pfn = int (*)(const void* camera);

  int
  SeenAbove (seen_above_pfn fn, const void* camera)
  {
    __try                                { return fn (camera); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
  }

  pod_e
  PodAims (void)
  {
    static const uint8_t* const site = SK_FAR_Input_FindPattern ( "Pod shots in the 2D views",
      "39 35 ?? ?? ?? ?? F3 0F 10 3D ?? ?? ?? ?? 0F 85 ?? ?? ?? ?? 39 B7 ?? ?? ?? ?? 0F 85 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 0F 85 ?? ?? ?? ?? 8B 05 ?? ?? ?? ?? 0B 05 ?? ?? ?? ?? 0F 85 ?? ?? ?? ?? 39 35" );

    const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

    if (site == nullptr || player == 0)
      return pod_e::camera;

    // (A field of the camera or the function, from the instruction with its distance at +at, of length len)
    const auto there = [&](size_t start, size_t at, size_t len) { int32_t d = 0; memcpy (&d, site + start + at, 4); return reinterpret_cast <uintptr_t> (site) + start + len + d; };
    const auto set   = [ ](uintptr_t at)                        { int32_t v = 0; return Peek (at, v) && v != 0; };

    int32_t own = 0;
    memcpy (&own, site + 22, 4);

    if (set (there (0, 2, 6)) || set (player + own))
      return pod_e::side;

    if ( SeenAbove (reinterpret_cast <seen_above_pfn> (there (39, 1, 5)), reinterpret_cast <const void *> (there (32, 3, 7))) != 0 ||
         set (there (52, 2, 6)) || set (there (58, 2, 6)) || set (there (70, 2, 6)) )
      return pod_e::above;

    return pod_e::camera;
  }

  bool
  SeenFromSide (void)
  {
    return Now () - side_at < 0.5 || PodAims () == pod_e::side;
  }

  // A camera on a path marks its view, from above or from the side, anew in each frame, and the camera's
  //   update wipes the mark: at the frame's end, where the robot thinks, it is never there.  So the
  //     functions that set it (exe+73fb40 and 73fb90) tell.  Hooked by the first run of scenes
  using path_above_pfn = void* (*)(void* camera, const void* a);
  using path_side_pfn  = void* (*)(void* camera, const void* a, const void* b, int32_t flag);

  path_above_pfn       PathAbove_Original = nullptr;
  path_side_pfn        PathSide_Original  = nullptr;
  std::atomic <pod_e>  path_view          = pod_e::camera; // in this frame ...
  pod_e                pod_view           = pod_e::camera; // ... and what the robot goes by

  void*
  PathAbove_Detour (void* camera, const void* a)
  {
    path_view = pod_e::above;
    return PathAbove_Original (camera, a);
  }

  void*
  PathSide_Detour (void* camera, const void* a, const void* b, int32_t flag)
  {
    path_view = pod_e::side;
    side_at   = Now ();

    if (vec_s along; Peek (reinterpret_cast <uintptr_t> (b), along))
    {
      rail_x = along.x;
      rail_z = along.z;
    }

    return PathSide_Original (camera, a, b, flag);
  }

  // Others mark it too (the walkway over the lava in the prologue's factory: the robot took the view from
  //   above there for a camera it could turn).  The game asks in each frame, for the circle around 2B, while
  //     the marks are there: this asks with it
  seen_above_pfn SeenAbove_Original = nullptr;

  int
  SeenAbove_Detour (const void* camera)
  {
    const int above = SeenAbove_Original (camera);

    if (const auto at = reinterpret_cast <uintptr_t> (camera) ; at != 0)
    {
      int32_t path = 0, set = 0, fixed = 0;

      Peek (at + 0x4C8, path);
      Peek (at + 0x4D4, set);
      Peek (at + 0x740, fixed);

      if ((above | path | set | fixed) != 0 && path_view != pod_e::side)
        path_view = pod_e::above;
    }

    return above;
  }

  void
  HookPathViews (void)
  {
    static std::atomic <bool> done = false;

    if (done.exchange (true))
      return;

    uint8_t* above = SK_FAR_Input_FindPattern ( "Path camera from above",
      "48 C7 81 ?? ?? ?? ?? 01 00 00 00 48 81 C1 ?? ?? ?? ?? E9" );
    uint8_t* side  = SK_FAR_Input_FindPattern ( "Path camera from the side",
      "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 C7 81 ?? ?? ?? ?? 01 00 00 00 C7 81 ?? ?? ?? ?? 01 00 00 00 49 8B F8 44 89 89" );

    if (above != nullptr && MH_OK == SK_CreateFuncHook ( L"NieR:Automata Path Camera From Above (debug)", above, PathAbove_Detour,
                                                           static_cast_p2p <void> (&PathAbove_Original) ))
      MH_QueueEnableHook (above);

    if (side != nullptr && MH_OK == SK_CreateFuncHook ( L"NieR:Automata Path Camera From The Side (debug)", side, PathSide_Detour,
                                                          static_cast_p2p <void> (&PathSide_Original) ))
      MH_QueueEnableHook (side);

    uint8_t* holds = SK_FAR_Input_FindPattern ( "Player held to a line",
      "C7 81 ?? ?? ?? ?? CD CC 4C 3E 48 89 91 ?? ?? ?? ?? C3" );
    line_near      = reinterpret_cast <line_near_pfn> (SK_FAR_Input_FindPattern ( "Nearest place on a line",
      "48 89 5C 24 20 55 56 57 48 83 EC 70 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 60 8B 69 40 48 8B D9 48 8B 49 30" ));

    if (holds != nullptr && line_near != nullptr && MH_OK == SK_CreateFuncHook ( L"NieR:Automata Player Held To A Line (debug)", holds, HoldLine_Detour,
                                                                                   static_cast_p2p <void> (&HoldLine_Original) ))
      MH_QueueEnableHook (holds);

    uint8_t* asks  = SK_FAR_Input_FindPattern ( "Camera seen from above",
      "83 B9 ?? ?? ?? ?? 00 75 26 83 B9 ?? ?? ?? ?? 00 75 1D 83 B9 ?? ?? ?? ?? 00 74 11 F3 0F 10 05" );

    if (asks != nullptr && MH_OK == SK_CreateFuncHook ( L"NieR:Automata Camera Seen From Above (debug)", asks, SeenAbove_Detour,
                                                          static_cast_p2p <void> (&SeenAbove_Original) ))
      MH_QueueEnableHook (asks);

    SK_ApplyQueuedHooks ();
  }

  // Where to aim at an enemy: the place on its body the game's lock-on takes (exe+51b6c3), else 0.8 m
  //   above its feet.  (Some hang, float or are 10 m tall: their feet are not where they can be hit)
  using aim_part_pfn  = const void*  (*)(uintptr_t obj);
  using aim_place_pfn = const float* (*)(const void* part, float place [4]);

  bool
  AimPart (aim_part_pfn part_of, aim_place_pfn place_of, uintptr_t obj, float place [4])
  {
    __try
    {
      const void* part = part_of (obj);

      if (part == nullptr)
        return false;

      place_of (part, place);
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
  }

  vec_s
  AimPoint (const aim_s& e)
  {
    static const uint8_t* const site = SK_FAR_Input_FindPattern ( "Lock-on aim point",
      "48 8D 53 50 48 8D 4C 24 60 E8 ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? 48 85 C0 74 19 48 8D 55 ?? 48 8B C8 E8" );

    vec_s at = e.pos;
    Peek (e.obj + obj_pos, at);

    if (e.type == core_id)
      return at;

    if (site != nullptr)
    {
      const auto target = [&](size_t call) { int32_t d = 0; memcpy (&d, site + call + 1, 4); return reinterpret_cast <uintptr_t> (site) + call + 5 + d; };

      alignas (16) float place [4] = { };

      if ( AimPart (reinterpret_cast <aim_part_pfn> (target (17)), reinterpret_cast <aim_place_pfn> (target (34)), e.obj, place) &&
           std::hypot (place [0] - at.x, place [1] - at.y, place [2] - at.z) < (SK_FAR_EntityRate_IsBoss (e.type) ? 150.0f : 40.0f) )
        return { place [0], place [1], place [2] };
    }

    at.y += 0.8f;
    return at;
  }

  // Whether the flight unit fires: the screen shows an enemy, and it is on the line of its guns.  They
  //   shoot where the unit faces, in both forms (measured: 0.0 degrees off, 180 m/s).  Up and down, the
  //     mobile form finds the height of what it shoots at by itself (up to 45 degrees); the fighter shoots
  //       level where its camera looks from the side or from above, else as steep as the camera looks
  bool
  FlightFires (void)
  {
    const bool  mobile = robot.form == form_e::mobile;
    const bool  level  = robot.view == 1 || robot.view == 2 || (robot.view >= 7 && robot.view <= 9);
    const float pitch  = level ? 0.0f : std::atan2 (robot.look.y - robot.cam.y, std::hypot (robot.look.x - robot.cam.x, robot.look.z - robot.cam.z));

    // (Up the machines' tower the fighter stands on its tail: from "above" is from the side there, and its guns shoot straight up.
    //   It took the two bosses for 86 degrees off, and did not fire at them)
    const float lx = robot.look.x - robot.cam.x, ly = robot.look.y - robot.cam.y, lz = robot.look.z - robot.cam.z;
    const bool  climbs = ! mobile && runner.place.starts_with ("310_") && std::abs (ly) < 0.85f * std::sqrt (lx * lx + ly * ly + lz * lz);

    bool seen = false, fires = false;

    for ( const auto& e : robot.enemies )
    {
      vec_s p  = e.pos;
      int   hp = e.hp;

      Peek (e.obj + obj_pos, p);

      if (e.type != core_id)
        Peek (e.obj + (e.type == bridge_id ? bridge_hp : obj_hp), hp);

      const float flat = Flat (p, robot.pos), up = p.y - robot.pos.y;

      if (hp <= 0 || flat > 150.0f || ! SK_FAR_Culling_OnScreen (&p.x, 0.05f))
        continue;

      seen = true;

      // (Held to the giant's core, the right stick turns the unit as the camera sees it: its own turn, as this
      //   reads it, is another then.  Once it is about as high as the lamp)
      if (e.type == core_id)
      {
        //   (Its height only as in the mobile form elsewhere: at the second core the lamps are up to 45 m below
        //     as low as the unit gets, and its shots went down to them)
        fires = fires || std::abs (up) < std::max (flat * 1.2f, 14.0f);
        continue;
      }

      // (8 degrees, or what a large or near one makes of it)
      const float size = e.big || SK_FAR_EntityRate_IsBoss (e.type) ? 15.0f : 4.0f;
      const auto  on   = [&](float off) { return std::abs (off) < 0.14f || (std::abs (off) < 1.2f && std::hypot (flat, up) * std::sin (std::abs (off)) < size); };

      if (climbs)
      {
        fires = fires || (up > 0.0f && on (std::atan2 (flat, up)));
        continue;
      }

      fires = fires || ( on (std::remainder (robot.facing - std::atan2 (p.x - robot.pos.x, p.z - robot.pos.z), 6.2831853f)) &&
                        (mobile ? std::abs (up) < 40.0f || std::abs (up) < flat : on (std::atan2 (up, std::max (flat, 0.1f)) - pitch)) );
    }

    // ... or a shot on its way here that can be destroyed (3 degrees more than its size)
    struct aim_at_s { float pitch; bool mobile, climbs; } aim { pitch, mobile, climbs };

    fires = fires || SK_FAR_RobotDodge_Soft (60.0f, [](const float at [3], void* user)
    {
      const auto& a = *static_cast <const aim_at_s *> (user);
      const vec_s p   { at [0], at [1], at [2] };
      const float flat = Flat (p, robot.pos), up = p.y - robot.pos.y, size = std::atan2 (1.25f, std::max (flat, 0.1f)) + 0.05f;

      if (a.climbs)
        return SK_FAR_Culling_OnScreen (&p.x, 0.05f) && up > 0.0f && flat < 1.25f + 0.05f * up;

      return SK_FAR_Culling_OnScreen (&p.x, 0.05f) &&
               std::abs (std::remainder (robot.facing - std::atan2 (p.x - robot.pos.x, p.z - robot.pos.z), 6.2831853f)) < size &&
               (a.mobile ? std::abs (up) < std::max (flat, 5.0f) : std::abs (std::atan2 (up, std::max (flat, 0.1f)) - a.pitch) < size);
    }, &aim);

    robot.flight.frames += 1;
    robot.flight.seen   += seen  ? 1 : 0;
    robot.flight.fired  += fires ? 1 : 0;

    return fires;
  }

  // How well it aimed at the enemy it fought, into its log
  void
  AimedSay (void)
  {
    auto& a = robot.aimed;

    const int free = a.frames - a.on_it - a.other - a.fixed;

    if (a.frames >= 30 && a.unit)
      Say (std::format ( "fought the enemy at {} for {} frames: the flight unit faced {:.1f} deg off it on average",
                         Text (a.pos), a.frames, a.side / a.frames * 57.29578f ));

    else if (a.frames >= 30)
      Say (std::format ( "fought the enemy at {} for {} frames: locked on it {:.0f} %, on another {:.0f} %, aimed with the stick in a view from above or the side {:.0f} %; the rest the camera {:.1f} deg off sideways and {:.1f} deg up or down on average",
                         Text (a.pos), a.frames, 100.0 * a.on_it / a.frames, 100.0 * a.other / a.frames, 100.0 * a.fixed / a.frames,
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

  // The flight unit in the open, with walls about: a way to there at the height it flies at, over a net of places
  //   5 m apart, each step free for something 5 m wide.  (9S's way to the factory's defenses winds through a tunnel:
  //     it flew straight at the marker 156 m off, and against the wall until the quiet time ran out)
  //       False once it is as near as it gets
  bool
  AirWay (double now, const vec_s& goal, vec_s& next)
  {
    auto& a = robot.air;

    const float height = robot.pos.y;

    const auto open = [&](const vec_s& p, const vec_s& q, float wide)
    {
      const float dx = q.x - p.x, dz = q.z - p.z, d = std::hypot (dx, dz);

      if (d < 0.1f)
        return true;

      const float sx = -dz / d * wide, sz = dx / d * wide;

      return ! Ray ({ p.x, height, p.z }, { q.x, height, q.z }) && ! Ray ({ p.x + sx, height, p.z + sz }, { q.x + sx, height, q.z + sz }) &&
             ! Ray ({ p.x - sx, height, p.z - sz }, { q.x - sx, height, q.z - sz });
    };

    if (Flat (goal, a.goal) > 5.0f)
      a = { .goal = goal, .was = robot.pos, .moved = now };

    // Nothing in between
    if (! a.end && open (robot.pos, goal, 2.0f))
    {
      a.on = false;
      next = goal;
      return true;
    }

    if (Flat (robot.pos, a.was) > 4.0f)
    {
      a.was   = robot.pos;
      a.moved = now;
    }

    if (a.end)
    {
      if (now - a.moved < 60.0 && Flat (robot.pos, goal) < 40.0f)
        return false;

      a = { .goal = goal, .was = robot.pos, .moved = now };
    }

    if (a.on && now - a.moved > 5.0)
    {
      a.on         = false;
      a.moved      = now;
      a.not_before = now + 1.0;
      a.fails++;
    }

    if (! a.on && now >= a.not_before)
    {
      constexpr float net = 5.0f;

      struct spot_s { vec_s at; int from; float cost; bool done; };

      std::vector <spot_s>                 spots { { { robot.pos.x, height, robot.pos.z }, -1, 0.0f, false } };
      std::unordered_map <uint64_t, int>   known;
      std::vector <std::pair <float, int>> heap;

      const auto key = [&](const vec_s& p)
      {
        return static_cast <uint64_t> (static_cast <uint32_t> (std::lround ((p.x - robot.pos.x) / net))) << 32 |
                                       static_cast <uint32_t> (std::lround ((p.z - robot.pos.z) / net));
      };

      const auto later = [](const std::pair <float, int>& x, const std::pair <float, int>& y) { return x.first > y.first; };
      const int  rays  = way.rays;

      known [key (robot.pos)] = 0;
      heap.push_back ({ Flat (robot.pos, goal), 0 });

      int   best = 0;
      float left = Flat (robot.pos, goal);

      while (! heap.empty () && spots.size () < 15000 && left > 6.0f)
      {
        std::pop_heap (heap.begin (), heap.end (), later);

        const int n = heap.back ().second;

        heap.pop_back ();

        if (std::exchange (spots [n].done, true))
          continue;

        if (const float d = Flat (spots [n].at, goal); d < left)
        {
          left = d;
          best = n;
        }

        for ( int k = 0 ; k < 8 ; ++k )
        {
          static constexpr int dir [8][2] = { { 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 }, { 1, 1 }, { -1, 1 }, { -1, -1 }, { 1, -1 } };

          const vec_s from = spots [n].at, to = { from.x + net * dir [k][0], height, from.z + net * dir [k][1] };
          const float cost = spots [n].cost + net * (k < 4 ? 1.0f : 1.4142f);
          const auto  old  = known.find (key (to));

          if ((old != known.end () && (spots [old->second].done || spots [old->second].cost <= cost)) || ! open (from, to, 2.5f))
            continue;

          if (old != known.end ())
          {
            spots [old->second].cost = cost;
            spots [old->second].from = n;
            heap.push_back ({ cost + Flat (to, goal), old->second });
          }

          else
          {
            known [key (to)] = static_cast <int> (spots.size ());
            heap.push_back ({ cost + Flat (to, goal), static_cast <int> (spots.size ()) });
            spots.push_back ({ to, n, cost, false });
          }

          std::push_heap (heap.begin (), heap.end (), later);
        }
      }

      a.path.clear ();

      for ( int n = best ; n >= 0 ; n = spots [n].from )
        a.path.push_back (spots [n].at);

      std::reverse (a.path.begin (), a.path.end ());

      a.on    = true;
      a.at    = 0;
      a.moved = now;
      a.was   = robot.pos;

      Say (std::format ("flies a way of {} m to {}, {:.0f} m from {}: {} places, {} rays", static_cast <int> (spots [best].cost), Text (a.path.back ()), left, Text (goal), spots.size (), way.rays - rays));
    }

    if (! a.on || a.path.empty ())
    {
      next = goal;
      return true;
    }

    // The furthest of the next places nothing is in the way to
    for ( size_t n = std::min (a.at + 12, a.path.size () - 1) ; n > a.at ; --n )
    {
      if (open (robot.pos, a.path [n], 2.0f))
      {
        a.at = n;
        break;
      }
    }

    if (a.at + 1 >= a.path.size () && Flat (a.path [a.at], robot.pos) < 3.0f)
    {
      a.end   = true;
      a.on    = false;
      a.moved = now;
      Say (std::format ("flies no nearer to {}, {:.0f} m off", Text (goal), Flat (robot.pos, goal)));
      return false;
    }

    next = a.path [a.at];
    return true;
  }

  // Back in the Bunker after Adam's death 9S wakes up on his bed, and the story waits for him to hack himself: the
  //   button for hacking held for as long as with an enemy, nothing else moves him.  (It pushed the stick there for
  //     minutes, and found no way out of the bed)  True while it is about that
  bool
  SelfHack (double now, uint32_t& buttons)
  {
    const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
    int        id     = 0, state = 0;

    if (player == 0 || robot.form != form_e::foot || ! Peek (player + obj_id, id) || ! Peek (player + obj_state, state) || id != 0x10200 || (state != 0x6C && state != 0xB1))
    {
      robot.abed = 0.0;
      return false;
    }

    if (robot.abed == 0.0)
      robot.abed = now;

    const double secs = now - robot.abed;

    if (secs < 2.0 || secs > 90.0)
      return false;

    const double part = std::fmod (secs - 2.0, 7.0);

    if (secs < 9.0 && part < 0.02)
      Say (state == 0x6C ? "lies on his bed: hacks himself" : "his legs do not carry him: hacks himself");

    if (part < 5.0)
      buttons |= 0x8000u;

    robot.aim      = { };
    robot.stuck_at = robot.near_since = 0.0;
    runner.moved   = now;
    return true;
  }

  // 9S's story begins with a small machine and its brother: it fetches a bucket, holds it under a stream of oil and
  //   carries it to its brother.  No marker and no enemy, a walk of 2 m/s, a hop for a jump; only the bucket has a
  //     prompt, and once it stands by the stream with the bucket on its head the game does the rest.  (It walked to the
  //       bucket and back without it.)  True while it is about that
  bool
  Pail (double now, float& x, float& y, float& turn, uint32_t& buttons)
  {
    auto& p = robot.pail;

    if (! runner.place.starts_with ("00_00_B_RobotM_Pro") || robot.form != form_e::foot)
      return false;

    // The machine the player is in, what it carries, and whether that is full
    const auto player  = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
    int        inside  = 0, carries = 0, full = 0;
    uintptr_t  machine = 0;

    if (player == 0 || ! Peek (player + 0x12A68, inside) || inside == 0)
      return false;

    Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
    {
      if (vec_s at; id == 0x20000 && Peek (obj + obj_pos, at) && Flat (at, robot.pos) < 1.0f)
        machine = obj;
    });

    if (machine == 0 || ! Peek (machine + 0x2BE98, carries) || ! Peek (machine + 0x2C194, full))
      return false;

    vec_s bucket { };
    float away = 14.0f;

    Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
    {
      if (vec_s at; id == 0xF0113 && Peek (obj + obj_pos, at) && Flat (at, robot.pos) < away)
      {
        away   = Flat (at, robot.pos);
        bucket = at;
      }
    });

    const int stage = carries != 0 ? (full != 0 ? 2 : 1) : away < 14.0f ? 0 : -1;

    if (stage < 0)
      return false;

    if (p.since == 0.0)
      p.since = now;

    // (Something is wrong with it: as anywhere else)
    if (now - p.since > 600.0)
      return false;

    // From the bucket round the stream to its west side: on the other one a crate keeps it from it.  And past the pipes
    //   to its brother
    static const std::vector <vec_s> to_oil     = { { -516.0f, 0.0f, 399.8f }, { -531.0f, 0.0f, 399.5f }, { -541.5f, 0.0f, 400.6f }, { -537.2f, 0.0f, 402.4f } };
    static const std::vector <vec_s> to_brother = { { -540.0f, 0.0f, 404.0f }, { -543.0f, 0.0f, 404.3f }, { -547.0f, 0.0f, 405.2f }, { -554.0f, 0.0f, 408.6f },
                                                    { -555.6f, 0.0f, 415.0f }, { -557.2f, 0.0f, 426.0f }, { -557.2f, 0.0f, 433.0f } };

    const auto& legs = stage == 2 ? to_brother : to_oil;

    if (p.stage != stage)
    {
      p.stage = stage;
      p.at    = now;
      p.still = 0.0;
      p.leg   = 0;

      for ( size_t i = 1 ; i < legs.size () ; ++i )
        if (Flat (legs [i], robot.pos) < Flat (legs [p.leg], robot.pos))
          p.leg = i;

      Say (stage == 0 ? std::format ("the small machine: goes to pick up the bucket at {}", Text (bucket)) :
           stage == 1 ? std::string { "the small machine has the bucket: to the oil" } : std::format ("the bucket is full after {:.0f} s: to its brother", now - p.since));
    }

    robot.stuck_at = robot.near_since = 0.0;

    if (stage == 0)
    {
      if (away > 1.1f)
        Steer (bucket, x, y, turn);

      if (away < 1.7f && std::fmod (now - p.at, 1.2) < 0.1)
        buttons |= pad_b;

      return true;
    }

    if (p.leg + 1 < legs.size () && Flat (legs [p.leg], robot.pos) < 1.0f)
      p.leg++;

    // By the stream: lets go of the stick.  (Not filled after a quarter of a minute: a few steps back, and once more)
    if (stage == 1 && p.leg + 1 == legs.size () && (p.still != 0.0 || Flat (legs [p.leg], robot.pos) < 0.6f))
    {
      if (p.still == 0.0)
        p.still = now;

      if (now - p.still < 25.0)
        return true;

      Say (std::format ("the bucket does not fill at {}: once more", Text (robot.pos)));

      p.still = 0.0;
      p.leg   = 2;
    }

    if (Flat (legs [p.leg], robot.pos) > 0.3f)
      Steer (legs [p.leg], x, y, turn);

    return true;
  }

  // Whether the Pod could shoot at an enemy: alive, within 60 m, on the screen, no wall before it; where
  //   to aim then
  bool
  PodReaches (const aim_s& e, pod_e view, bool big, vec_s& at)
  {
    //   (A footbridge has something else where an enemy has its health, now and then below 0: the Pod
    //     did not fire at it, and the robot was stuck before the gap)
    int hp = e.hp;
    Peek (e.obj + (e.type == bridge_id ? bridge_hp : obj_hp), hp);

    at = AimPoint (e);

    // (Engels stands 70 m below the player, his head 100 m above his feet)
    const bool giant = std::abs (at.y - e.pos.y) > 20.0f;

    if (hp <= 0 || std::hypot (at.x - robot.pos.x, at.y - robot.pos.y, at.z - robot.pos.z) > (giant ? 150.0f : 60.0f) || ! SK_FAR_Culling_OnScreen (&at.x, 0.05f))
      return false;

    // (What stops the ray within 2 m of it: the enemy itself, or what it stands behind.  From the player
    //   in the 2D views: a room seen from the side has its fourth wall between the camera and all in it)
    const vec_s eye = view == pod_e::camera ? robot.cam : vec_s { robot.pos.x, robot.pos.y + 1.3f, robot.pos.z };

    vec_s hit;
    //   (A footbridge to shoot down is 12 m of iron itself)
    return ! Ray (eye, at, &hit) || std::hypot (hit.x - at.x, hit.y - at.y, hit.z - at.z) < (giant ? 40.0f : big || e.type == bridge_id ? 12.0f : 2.0f);
  }

  bool
  PodBig (const aim_s& e)
  {
    return e.big || SK_FAR_EntityRate_IsBoss (e.type);
  }

  // The right stick in the 2D views: the shots go where it points on the screen, level (seen from above) or
  //   in the plane that faces the camera (from the side).  At the enemy the robot goes for, else at the
  //     nearest, but only at those the shots pass close by: not one on a balcony, or in front of or behind
  //       the plane.  False: there is none
  bool
  PodStick (pod_e view, float& x, float& y)
  {
    float fx = robot.look.x - robot.cam.x, fz = robot.look.z - robot.cam.z;

    const float f = std::max (std::hypot (fx, fz), 1e-3f);

    fx /= f;
    fz /= f;

    float best = 1e9f;

    for ( const auto& e : robot.enemies )
    {
      const bool big = PodBig (e);
      vec_s      at;

      if (! PodReaches (e, view, big, at))
        continue;

      const float dx = at.x - robot.pos.x, dy = at.y - robot.pos.y - 1.3f, dz = at.z - robot.pos.z;

      // (Along the view, up, and across it: as Steer's x, the screen's right)
      float ahead = dx * fx + dz * fz, across = 0.0f, turn = 0.0f, sx = 0.0f, sy = 0.0f;

      Steer (at, sx, sy, turn);

      across = sx * std::hypot (dx, dz);

      const float px = across, py = view == pod_e::side ? dy : ahead, past = std::abs (view == pod_e::side ? ahead : dy);
      const float len = std::hypot (px, py), cost = len - (e.id == robot.aim.id ? 5.0f : 0.0f);

      if (len < 0.3f || cost >= best || past > std::max (big ? 6.0f : view == pod_e::side ? 1.2f : 2.0f, len * 0.15f))
        continue;

      best = cost;
      x    = px / len;
      y    = py / len;
    }

    return best < 1e9f;
  }

  // Whether the Pod fires on foot, as a player would: at an enemy the screen shows and no wall hides,
  //   that it is locked on to or roughly aims at (15 degrees, or what a large or near one makes of it)
  bool
  PodFires (pod_e view, uint32_t locked, bool stick)
  {
    const vec_s look { robot.look.x - robot.cam.x, robot.look.y - robot.cam.y, robot.look.z - robot.cam.z };

    bool seen = false, fires = false;

    for ( const auto& e : robot.enemies )
    {
      const bool big = PodBig (e);
      vec_s      at;

      // (Locked on to the last one of a place, that flies around: between the huts of Pascal's village the ray from the
      //   player ends at one or the other nearly all the time, and it stood there without a shot)
      if (locked != 0 && locked == e.id && Clears (e.pos))
      {
        at = AimPoint (e);

        if (std::hypot (at.x - robot.pos.x, at.y - robot.pos.y, at.z - robot.pos.z) < 50.0f && SK_FAR_Culling_OnScreen (&at.x, 0.0f))
        {
          seen = fires = true;
          continue;
        }
      }

      if (! PodReaches (e, view, big, at))
        continue;

      seen = true;

      if (locked != 0 && locked == e.id)
        fires = true;

      else if (view == pod_e::camera)
      {
        const vec_s to { at.x - robot.cam.x, at.y - robot.cam.y, at.z - robot.cam.z };
        const float away = std::hypot (to.x, to.y, to.z),
                    off  = std::acos (std::clamp ((to.x * look.x + to.y * look.y + to.z * look.z) / std::max (away * std::hypot (look.x, look.y, look.z), 1e-3f), -1.0f, 1.0f));

        fires = fires || off < 0.26f || (off < 1.2f && away * std::sin (off) < (big ? 5.0f : 1.0f));
      }
    }

    fires = fires || (locked == 0 && stick);

    robot.foot.frames += 1;
    robot.foot.seen   += seen  ? 1 : 0;
    robot.foot.fired  += fires ? 1 : 0;

    return fires;
  }

  // On a belt that carries it back, on past the enemies: the Pod at them all the same.  (On the second one below
  //   the abandoned factory it ran into two machines with whirling arms, neither of them shot at once)
  void
  PodInPassing (double now, bool& aimed, float& x, float& y, uint32_t& buttons)
  {
    if (aimed || robot.enemies.empty () || robot.aim.kind == aim_e::enemy || now - robot.belt_seen > 3.0)
      return;

    const uint32_t locked = LockedOn ();

    if (locked == 0 && now - robot.lock_tap >= 0.25)
      robot.lock_tap = now;

    if (locked != 0 || now - robot.lock_tap < 0.1)
      buttons |= pad_lt;

    float      sx    = 0.0f, sy = 0.0f;
    const bool stick = locked == 0 && pod_view != pod_e::camera && PodStick (pod_view, sx, sy);

    if (stick)
    {
      aimed = true;
      x     = sx;
      y     = sy;
    }

    if (PodFires (pod_view, locked, stick))
      buttons |= pad_rb;
  }

  // On foot, whatever it does otherwise: the Pod at the first of the shots on their way here that it can
  //   destroy, as a player does.  (It only fired at one that happened to be in line with an enemy: on the
  //     walkway over the lava, seen from above, it dodged and swung at them for minutes)
  void
  PodAtShots (bool& aimed, float& x, float& y, uint32_t& buttons)
  {
    float at [3] = { }, in = 0.0f;

    if (! SK_FAR_RobotDodge_Ball (25.0f, at, in) || ! SK_FAR_Culling_OnScreen (at, 0.05f))
      return;

    const vec_s p { at [0], at [1], at [2] };

    if (pod_view != pod_e::camera)
    {
      if (in > 2.5f && aimed)
        return;

      float sx = 0.0f, sy = 0.0f, turn = 0.0f;
      Steer (p, sx, sy, turn);

      const float flat = Flat (p, robot.pos), px = sx * flat, py = pod_view == pod_e::side ? p.y - robot.pos.y - 1.0f : sy * flat;
      const float len  = std::max (std::hypot (px, py), 0.1f);

      aimed    = true;
      x        = px / len;
      y        = py / len;
      buttons |= pad_rb;

      return;
    }

    // (Locked on, the shots go to the enemy, and to what flies in between)
    if (LockedOn () != 0)
      return;

    float side = 0.0f, up = 0.0f;
    AimError (p, side, up);

    const float size = std::atan2 (0.8f, std::hypot (p.x - robot.cam.x, p.y - robot.cam.y, p.z - robot.cam.z)) + 0.05f;

    if (std::abs (side) < size && std::abs (up) < size)
      buttons |= pad_rb;

    if (in < 2.5f)
    {
      aimed = true;
      x     = CameraStick (side);
      y     = CameraStick (up);
    }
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
      case aim_e::quest:  return "a side quest's place";
      default:            return "nothing";
    }
  }

  std::string
  QuestName (uint32_t quest)
  {
    if (quest == errand_s::items || quest == errand_s::weapons || quest == errand_s::storage)
      return quest == errand_s::items ? "(a trader with recovery items)" : quest == errand_s::weapons ? "(a trader who makes weapons better)" : "(a trader with room for more plug-in chips)";

    return std::format ("q{:03x}", quest);
  }

  // The story counts that one as done.  (The twins' second one goes on after DONE: someone in the camp has a word on them, and
  //   without that the third is not offered)
  bool
  Over (uint32_t quest)
  {
    return SK_FAR_DebugTools_HasToken ((QuestName (quest) + "/FIN").c_str ()) == 1 || (quest != 0x561 && quest != 0x181 && SK_FAR_DebugTools_HasToken ((QuestName (quest) + "/DONE").c_str ()) == 1);
  }

  // Something is done: the story's markers may have more to say now
  void
  AskAnew (void)
  {
    robot.reached.clear ();
    std::erase_if (robot.tried, [](const auto& t) { return t.first.first == aim_e::goal; });
  }

  // Side quests, next to the story: it takes them on (as many as errands: says) where it comes by, does
  //   what they ask for, reports, and the story waits meanwhile.  In the order a player would: someone near
  //     who offers one, then the nearest objective or report within 400 m.  One where nothing gets on for
  //       five minutes is left for as long, and the story has its turn
  aim_s
  Errand (double now)
  {
    auto& r = robot.errand;

    // (The two traders' in the Resistance Camp: the story waits for both, whatever it is told about side quests.  As 9S it
    //   talked to everybody there for ten minutes)
    const bool camp    = runner.unaided && runner.place.starts_with ("40_AB_");
    const auto awaited = [camp](uint32_t quest) { return camp && (quest == 0x120 || quest == 0x770); };

    // (No way out of the machines' tower any more, and no trader in there)
    if ((runner.errands <= 0 && ! runner.fair && ! camp) || robot.form != form_e::foot || robot.riding || robot.digital || (runner.unaided && Tower ()))
    {
      r.radius = 0.0f;
      return { };
    }

    auto& run = runner.scenes [runner.scene].runs [runner.run];

    const auto marks = [&](uint32_t quest)
    {
      uint32_t sum = 0;

      for ( const auto& e : robot.errands )
        sum += e.quest == quest ? e.id + static_cast <uint32_t> (e.what) : 0;

      return sum;
    };

    const auto again = [&](void) { std::erase_if (robot.tried, [](const auto& t) { return t.first.first == aim_e::quest; }); };

    const bool sole = ! Sole ().empty ();

    const auto leave = [&](const std::string& why, double secs)
    {
      // (Here for it alone: soon again, six times)
      if (sole && r.quest < errand_s::items)
      {
        secs = std::min (secs, 30.0);

        if (++robot.left >= 6)
          robot.gave_up = std::format ("gave up on side quest {}: {}", QuestName (r.quest), why);
      }

      Say (std::format ("sets side quest {} aside for {:.0f} s: {}", QuestName (r.quest), secs, why));

      robot.aside [r.quest] = now + secs;
      r                     = { };
      again ();
    };

    // Traders it wants something from
    std::erase_if (robot.errands, [&](const errand_s& e) { return e.quest >= errand_s::items || (sole ? ! Asked (e.quest) : runner.errands <= 0 && ! awaited (e.quest)); });

    // (Up in the Bunker the map still has the marks of the City Ruins, 120 m below it by its own measure)
    const auto below = [](const vec_s& p) { return std::abs (p.y - robot.pos.y) > 70.0f; };

    // (Nearly out of recovery items: to one a good deal further off as well.  At the parade it had to guard in the
    //   City Ruins it fought on for ten minutes with a third of its health, the camp's trader 390 m away)
    //   (Or with few of them and a full purse: 55,000 G and six of them, as it left for the attacked camp)
    //   (And before the last fight with Eve: both 9S were short of a few, with a tenth of Eve's health left)
    //   (And before the battle beside the other YoRHa in the City Ruins, third playthrough: some fifty machines of level
    //     45 to 50 for a 2B of 39, no way out of it to a trader, and 71 recovery items were not enough)
    const bool siege = runner.fair && (runner.place.starts_with ("20_CD_Ruined") || runner.place.starts_with ("21_CD_Ruined") || runner.place.starts_with ("22_CD_Ruined") ||
                                       (runner.place.starts_with ("25_CD_Ruined") && robot.cage.empty ()) ||
                                       (runner.place.starts_with ("27_CD_Ruined") && robot.pos.y > -30.0f) || // the infected in the crater, of level 48 to 50
                                       (runner.place.starts_with ("80_CD_1") && robot.pos.x > -400.0f) ||     // the desert's boss, with 103,842 health
                                       (runner.place.starts_with ("230_CD") && Flat (robot.pos, { 250.0f, 9.0f, 650.0f }) < 120.0f)); // the tower in the Amusement Park: five floors, three bosses, no way back
    const bool last = runner.fair && ((runner.place.starts_with ("195_AB") && SK_FAR_RobotGear_Healing () < 30) || (siege && SK_FAR_RobotGear_Healing () < 120)) && SK_FAR_RobotGear_Purse () >= 8000,
               bare = runner.fair && (last || SK_FAR_RobotGear_Healing () < 2 || (SK_FAR_RobotGear_Healing () < 14 && SK_FAR_RobotGear_Purse () >= 20000));

    // (Out of the abandoned factory: the last trader before the attack on the camp, two bosses and Eve)
    if (siege || (runner.fair && (runner.place.starts_with ("160_A") || runner.place.starts_with ("195_AB"))))
      SK_FAR_RobotGear_Prepare (8);

    // (From the attack on the camp to Eve's end a heap of iron shuts the way into Pascal's village)
    //   (Nor is there anybody left in it in the third playthrough, once it was attacked: 110_CD_2.  It went 395 m back from the camp)
    const bool shut = runner.place.starts_with ("190_AB_Pascal") || runner.place.starts_with ("195_AB_Pascal") || runner.place.starts_with ("200_") ||
                      (runner.place.find ("_CD") != std::string::npos && runner.place.size () > 3 && isdigit (static_cast <unsigned char> (runner.place [2])) && runner.place >= "110");

    // (A2, until she is through with the desert: an invisible wall keeps her from the village, and the Resistance Camp's
    //   people talk to her, and sell her nothing.  It stood before that wall, and looked for a way around for minutes)
    const bool alone = runner.unaided && runner.place.find ("_CD_1_") != std::string::npos && (runner.place [0] == '7' || runner.place [0] == '8'),
               shy   = runner.unaided && runner.place.starts_with ("90_CD_2_"); // (Still so in the camp, until its leader has spoken for her)

    for ( const auto& t : robot.traders )
    {
      const bool weapons = t.what == 1;

      if ((alone || shy) && ((t.pos.x > 380.0f && std::abs (t.pos.z) < 130.0f) || (t.pos.x > 200.0f && t.pos.z > 600.0f)))
        continue;

      // (Three 2Bs turned off for the camp's traders, 200 m away and 70 m up, with the virus in them.  And 9S, whom
      //   the story waits for where she ends, for Pascal's: joke ending Q)
      if (Ill () || runner.place.starts_with ("50_20_CD"))
        continue;

      if (shut && t.pos.x > 380.0f && std::abs (t.pos.z) < 130.0f)
        continue;

      // (On its way to one: a good deal further off before it lets go of it.  300 m off it turned round every second)
      const float kept = r.quest == (weapons ? errand_s::weapons : errand_s::items) ? 150.0f : 0.0f;

      // (Nobody there: two marks of the Resistance Camp stay on the map between the traders, of someone who
      //   is not there yet, and it stood in front of a screen for them)
      //   (And not in two minutes either: 26 m off it went there, 25 m off to the next trader, to and fro, while
      //     machines attacked the camp and nobody was at their place)
      //   (Nobody the second time either: not for a quarter of an hour.  Pascal's village is empty in the end, and it
      //     went back there from 240 m away)
      if (Flat (t.pos, robot.pos) < 25.0f && ! robot.names.contains (t.name))
      {
        if (double& until = robot.gear.closed [t.id]; until < now)
          until = now + (runner.unaided && robot.gear.shuts [t.id]++ > 0 ? 900.0 : 120.0);

        continue;
      }

      // (The Amusement Park's has ores and seeds only; Devola and Popola's two marks in the Resistance Camp swords,
      //   salves and chips.  It went to them three times in a row for something to heal with)
      if (t.id == 0xB29E4B3F || t.id == 0xA28F0114 || t.id == 0x796307C0)
        continue;

      // (Nor to one behind the line where the story ends.  With 9 items left it went 187 m to the one in the middle of
      //   the City Ruins, and that was desertion, as the camp's is just as far)
      if (runner.unaided && (Ends (t.pos) || (siege && runner.place [0] == '2' && t.id == 0x90D3023F)))
        continue;

      // (Room for more plug-in chips: the Resistance Camp's alone, on the way past)
      if (runner.fair && Sole ().empty () && t.what == 2 && Flat (t.pos, robot.pos) < 100.0f && ! below (t.pos) && robot.gear.closed [t.id] < now && SK_FAR_RobotGear_WantsStorage ())
        robot.errands.push_back ({ .id = t.id, .quest = errand_s::storage, .what = errand_s::report, .pos = t.pos });

      //   (Weapons after a new start from where it stands: only on the way.  It had been there minutes before, each time)
      //   (Here for a side quest: only with nothing left to heal with.  The parade waited to be asked again, and it went off to
      //     have its swords made better)
      if (runner.fair && (Sole ().empty () || (bare && t.what == 0)) && (t.what == 0 || weapons) && Flat (t.pos, robot.pos) < (weapons ? (runner.from == "here" ? 60.0f : 300.0f) : bare ? 900.0f : 300.0f) + kept && ! below (t.pos) && robot.gear.closed [t.id] < now && SK_FAR_RobotGear_Wants (weapons, last || Flat (t.pos, robot.pos) < (r.quest == (weapons ? errand_s::weapons : errand_s::items) ? 150.0f : 60.0f)))
        robot.errands.push_back ({ .id = t.id, .quest = weapons ? errand_s::weapons : errand_s::items, .what = errand_s::report, .pos = t.pos });
    }

    if (! robot.cage.empty ())
      std::erase_if (robot.errands, [](const errand_s& e) { return Caged (e.pos) < 0.0f; });

    // What became of them
    for ( const auto& e : robot.errands )
    {
      if (e.what != errand_s::offered && e.quest < errand_s::items && ! robot.finished.contains (e.quest) && robot.taken.insert (e.quest).second)
      {
        run.taken++;
        robot.aside.erase (e.quest);
        Say (std::format ("has taken on side quest {}, {:.0f} s into the run", QuestName (e.quest), now - runner.since));
      }
    }

    // (Some go on from DONE to FIN: the weapon trader's, q770)
    for ( const uint32_t quest : robot.taken )
    {
      if (robot.finished.contains (quest) || marks (quest) != 0 || ! Over (quest))
        continue;

      robot.finished.insert (quest);
      run.done++;

      Say (std::format ("has finished side quest {}, {:.0f} s into the run", QuestName (quest), now - runner.since));
      AskAnew ();

      if (r.quest == quest)
        r = { };
    }

    // (Too strong for it there: not before its level is near theirs.  At level 15 it guarded the City Ruins' parade
    //   from enemies of level 32 to 35, seventeen times)
    const int own = SK_FAR_DebugTools_PlayerLevel ();

    // (And away from such, unless there is no getting away: those of the parade came after it for minutes)
    if (static vec_s stood; runner.fair && own > 0 && ! boss.on)
    {
      static double stood_at = 0.0;

      if (Flat (stood, robot.pos) > 15.0f)
      {
        stood    = robot.pos;
        stood_at = now;
      }

      if (now - stood_at < 40.0)
      {
        for ( const auto& e : robot.enemies )
        {
          if (EnemyLevel (e.obj) <= own + 14 || SK_FAR_EntityRate_IsBoss (e.type) || e.hack)
            continue;

          if (auto& skip = robot.skip [e.obj]; skip < now + 3.0)
          {
            if (static double said = 0.0; now - said > 60.0)
            {
              said = now;
              Say (std::format ("gets away from enemies of level {}, the player is of level {}", EnemyLevel (e.obj), own));
            }

            skip = now + 5.0;
          }
        }
      }
    }

    if (runner.fair && own > 0 && r.quest != 0 && r.quest < errand_s::items && robot.taken.contains (r.quest))
    {
      static double   since = 0.0;
      static uint32_t whose = 0;
      int             foes  = 0;

      const bool there = now - robot.escort_at < 5.0 || std::any_of (robot.errands.begin (), robot.errands.end (), [&](const errand_s& e) { return e.quest == r.quest && Flat (e.pos, robot.pos) < 50.0f; });

      for ( const auto& e : robot.enemies )
        if (there && Flat (e.pos, robot.pos) < 40.0f)
          foes = std::max (foes, EnemyLevel (e.obj));

      if (foes <= own + 10 || std::exchange (whose, r.quest) != r.quest)
        since = now;

      else if (now - since > 3.0)
      {
        since = now;

        quest_level [r.quest] = foes;

        Learn (std::format ("quest\t{:x}\t{}", r.quest, foes));

        if (sole)
          Say (std::format ("the enemies of side quest {} are of level {}, the player of level {}", QuestName (r.quest), foes, own));
        else
          leave (std::format ("its enemies are of level {}, the player of level {}: not before level {}", foes, own, foes - 8), 60.0);
      }
    }

    if (r.quest != 0)
    {
      if (const uint32_t m = marks (r.quest); m != r.marks)
      {
        r.marks = m;
        r.moved = now;
        r.lost  = r.talks = 0;
        again ();
      }

      //   (Longer while it is still on its way: after a fall into the City Ruins' crater it was 20 m from the
      //     machine at the manhole as the five minutes were over)
      const bool on_its_way = std::none_of (robot.errands.begin (), robot.errands.end (), [&](const errand_s& e) { return e.quest == r.quest && Flat (e.pos, robot.pos) < 40.0f; });

      //   (And a while more once it gets there: after 500 m and six minutes of fights it let go of the trader from 26 m off)
      static bool was_far = false;

      if (std::exchange (was_far, on_its_way) && ! on_its_way && now - r.moved > 120.0 && (now - r.since < 900.0 || ! Sole ().empty ()))
        r.moved = now - 120.0;

      if (now - r.moved > (on_its_way ? 900.0 : 300.0))
        leave (std::format ("nothing got on for {:.0f} minutes", (now - r.moved) / 60.0).c_str (), 300.0 * std::pow (3.0, std::min (robot.no_ways [r.quest]++, 3)));

      // (To one it has not taken on: not for long.  Up in the tree houses by Pascal's village it tried five
      //   places beside the boy who has one, 45 s each, from 14 m below him)
      //   (Once is enough then: each search up there took 17 s)
      //   (And one it has: longer each time.  With the two Goliaths in the City Ruins the sewer to the Amusement
      //     Park is shut, and each search for a way to its stamps took 14 s)
      //   (And a trader, with nothing left to heal with: again in a minute.  From the ground of the City Ruins' crater
      //     A2 found no way to one 320 m off, and went for the desert's boss without a single item)
      else if (bare && r.quest == errand_s::items && r.lost >= 1)
        leave ("no way there", 60.0);

      else if (r.lost >= (robot.taken.contains (r.quest) ? 4 : 1) || (r.quest < errand_s::items && ! robot.taken.contains (r.quest) && now - r.since > (sole ? 900.0 : 90.0)))
        leave ("no way there", robot.taken.contains (r.quest) ? 180.0 * std::pow (3.0, std::min (robot.no_ways [r.quest]++, 3)) : 3600.0);

      // (Only a very long way there, and the story has a place to go to: when it comes by.  With machines about the camp the
      //   manhole to the Amusement Park is shut, and for a stamp there, 500 m off, it was on its way for 3 km, back and forth)
      else if (r.wide > 1200.0f && r.quest < errand_s::items && ! awaited (r.quest) && ! robot.goals.empty ())
        leave (std::format ("only a way of {:.0f} m there", r.wide), 180.0 * std::pow (3.0, std::min (robot.no_ways [r.quest]++, 3)));

      // (Those it looked after did not get there, again and again: when it is stronger)
      else if (robot.escorts [r.quest] >= 4 && now - robot.escort_at > 10.0)
      {
        robot.escorts [r.quest] = 1;
        leave ("those it looked after were lost each time", 3600.0);
      }

      else if (r.talks >= 3 && r.quest != 0x240 && now - robot.talks_at > 5.0)
        leave ("three talks changed nothing", 180.0);

      // (One that starts over each time it fails)
      //   (Seven machines within 30 s, for Jackass: at level 22, with the weapons of the start, two of them at the most.  Three
      //     levels more, or better weapons, and it tries again)
      //   (Or five times, ten minutes of it: the parade in the City Ruins takes 2.5 minutes each time, and 25 minutes were
      //     gone before it gave up)
      //   (A race is won by practice, not by a level)
      else if (const int times = robot.asks [r.quest]; r.quest != 0x300 && (times >= 10 || (times >= 5 && now - robot.asked_from [r.quest] > 600.0)) && now - robot.talks_at > 5.0)
      {
        robot.asks [r.quest] = 0;

        if (own > 0)
        {
          quest_level [r.quest] = own + 11;
          Learn (std::format ("quest\t{:x}\t{}", r.quest, own + 11));
        }

        leave (std::format ("{} times it began anew: not before level {}", times, own + 3), 600.0);
      }
    }

    const errand_s* best = nullptr;
    float           least = 1e9f;

    // (While leaving would end the story, nowhere far: during the attack on the Resistance Camp it looked for a way
    //   out, to a trader 750 m off, for half a minute after each death)
    const bool closed_in = std::any_of (robot.finals.begin (), robot.finals.end (), [&](const auto& e) { return ! e.turn && Flat (e.pos, robot.pos) < 80.0f; });

    for ( const auto& e : robot.errands )
    {
      if (closed_in && Flat (e.pos, robot.pos) > 120.0f)
        continue;

      const float dist  = Flat (e.pos, robot.pos);
      const auto  aside = robot.aside.find (e.quest);

      if ((aside != robot.aside.end () && now < aside->second) || robot.finished.contains (e.quest) || (below (e.pos) && ! (sole && e.quest < errand_s::items)))
        continue;

      if (const auto hard = quest_level.find (e.quest); hard != quest_level.end () && own > 0 && hard->second > own + 8 && ! sole)
        continue;

      // (The machine up in the tree by Pascal's village, q240: no way there, however long it looked)
      if (e.id == 0xD6C28B02 && e.what == errand_s::offered && ! sole)
        continue;

      // (The one it is at, a good deal further: 400 m off to the step, the robot turned round at every step)
      //   (And one the story waits for: with the first trader's goods in its bag it stood 303 m from the second one's place)
      if (sole && e.quest < errand_s::items)
        ;

      else if (e.what == errand_s::offered && ! robot.taken.contains (e.quest) ? dist > 60.0f || (static_cast <int> (robot.taken.size ()) >= runner.errands && ! awaited (e.quest)) : dist > (bare && e.quest == errand_s::items ? 1000.0f : e.quest == r.quest || awaited (e.quest) ? 500.0f : 300.0f))
        continue;

      // (Given up on before: only when it comes by.  The stamps in the Amusement Park, q660: from the camp back there, 280 m
      //   and a sewer, each time its rest was over, while the story waited in the camp)
      if (const auto n = robot.no_ways.find (e.quest); n != robot.no_ways.end () && ! sole && e.quest != r.quest && e.quest < errand_s::items && ! awaited (e.quest) && dist > 80.0f)
        continue;

      if (const auto o = robot.circles_off.find (e.id); e.what == errand_s::objective && o != robot.circles_off.end () && o->second > now)
        continue;

      // (Of a quest's own places the one it is at: on the stage of the Amusement Park two circles are about as
      //   near, one of them a floor below, and it turned round every second)
      const float up   = std::max (0.0f, std::abs (e.pos.y - robot.pos.y) - 8.0f);
      const float cost = dist + up * 2.0f + (e.what == errand_s::offered || e.quest >= errand_s::items ? 0.0f : 200.0f) - (e.quest == r.quest ? 50.0f : 0.0f) - (e.id == r.mark ? 25.0f : 0.0f) -
                           (bare && e.quest == errand_s::items && now - robot.escort_at > 10.0 ? 700.0f : 0.0f) -
                           (e.id == r.mark && e.quest >= errand_s::items ? 150.0f : 0.0f) -
                           //   (Nothing got on for a while, and someone waits to be talked to: Jackass in the City Ruins, q150, once her
                           //     30 seconds of fighting are over.  The circle where it was stays on the map, and it stayed in it)
                           (e.quest == r.quest && e.what != errand_s::objective && now - r.moved > 45.0 ? 300.0f : 0.0f) +
                           //   (Three circles to look in, and it was where one of them means: on to the next.  The deserters of q540)
                           (sole && e.what == errand_s::objective && e.radius > 5.0f && GuideDone (now, e.quest, e.pos, e.radius) ? 1000.0f : 0.0f) +
                           //   (Where the story goes on something begins as it comes there: the camp's traders were gone, attacked by machines)
                           (e.quest == errand_s::items && dist > 80.0f && std::any_of (robot.goals.begin (), robot.goals.end (), [&](const auto& g) { return Flat (g.pos, e.pos) < 80.0f; }) ? 350.0f : 0.0f);

      if (cost < least)
      {
        best  = &e;
        least = cost;
      }
    }

    r.radius = 0.0f;

    if (best == nullptr)
    {
      // (Too far off by now: as any other from then on.  At 500 m it turned round every second, for 40 s)
      if (r.quest != 0 && std::any_of (robot.errands.begin (), robot.errands.end (), [&](const errand_s& e) { return e.quest == r.quest && Flat (e.pos, robot.pos) > 450.0f; }))
        r = { };

      return { };
    }

    const uint32_t m = marks (best->quest);

    if (best->quest != r.quest)
    {
      r = { .quest = best->quest, .since = now, .moved = now, .marks = m };
      again ();

      Say (std::format ( "puts the story aside for side quest {}, {} {:.0f} m away{}", QuestName (best->quest),
                           best->quest >= errand_s::items ? "who is" : best->what == errand_s::offered ? "offered" : best->what == errand_s::objective ? "its objective" : "its report", Flat (best->pos, robot.pos),
                             robot.goals.empty () ? "" : std::format (" (the story's marker is {:.0f} m away)", Flat (robot.goals.front ().pos, robot.pos)) ));
    }

    // (Another place: its middle first.  It had just been to the north of the one before, and went to the north of this one)
    if (std::exchange (r.mark, best->id) != best->id)
      r.spot = 0;

    // (The run ends when nothing happens for a while)
    runner.moved = now;

    r.person = best->what != errand_s::objective;
    r.mid    = best->pos;

    const float circle = best->radius > 5.0f && best->radius < 200.0f ? best->radius : 15.0f;

    if (! r.person && Flat (best->pos, robot.pos) < circle + 30.0f)
      r.radius = circle;

    const auto fresh = [&](aim_e kind, uint32_t id)
    {
      const auto t = robot.tried.find ({ kind, id });
      return t == robot.tried.end () || t->second < now;
    };

    // The crates around the man on the roof first
    if (best->quest == 0x652 && Flat (robot.pos, { -78.0f, 16.5f, 288.0f }) < 16.0f && std::abs (robot.pos.y - 16.5f) < 3.0f && (now >= robot.look_until || robot.look_at.kind == aim_e::none) && FindCrate (now))
      return robot.look_at;

    // Stops on the way there, unless it is there already.  (Or the place itself, where the map's marker is wrong)
    if (Flat (best->pos, robot.pos) > 45.0f || std::abs (best->pos.y - robot.pos.y) > 25.0f || best->quest == 0x031 || best->quest == 0x032 || best->quest == 0x410 || best->quest == 0x440 || best->quest == 0x221 ||
             ((best->quest == 0x651 || best->quest == 0x652) && (robot.pos.x < 316.0f || (robot.pos.y > 12.0f && robot.pos.x < 329.0f))))
    {
      if (const aim_s g = GuideIn (now, best->quest, best->pos, best->radius, true); g.kind != aim_e::none)
        return g;
    }

    // The place itself, where the circle is only where to look
    if (! r.person && Flat (best->pos, robot.pos) < best->radius + 60.0f)
    {
      if (const aim_s g = GuideIn (now, best->quest, best->pos, best->radius); g.kind != aim_e::none)
        return g;
    }

    // Something to hack there
    if (Flat (best->pos, robot.pos) < circle + 15.0f)
    {
      if (const aim_s h = QuestHack (now, best->pos, r.person ? 6.0f : circle); h.kind != aim_e::none)
        return h;
    }

    // In the circle: what there is to use or to walk into first
    //   (On the way to one of them it may leave the circle for a while: it turned back at the edge every second)
    const bool in_there = (robot.aim.kind == aim_e::person || robot.aim.kind == aim_e::zone) && Flat (robot.aim.pos, best->pos) < circle + 5.0f;

    if (r.radius > 0.0f && ! InStore (true) && Flat (best->pos, robot.pos) < circle + (in_there ? 40.0f : 5.0f))
    {
      const aim_s* z = nullptr;

      if (in_there && fresh (robot.aim.kind, robot.aim.id))
      {
        const auto& list = robot.aim.kind == aim_e::person ? robot.people : robot.zones;

        if (const auto same = std::find_if (list.begin (), list.end (), [&](const aim_s& a) { return a.id == robot.aim.id; }); same != list.end ())
          return *same;
      }

      for ( const auto& a : robot.zones )
      {
        if (Flat (a.pos, best->pos) < circle + 5.0f && std::abs (a.pos.y - best->pos.y) < 12.0f && fresh (a.kind, a.id) &&
              (z == nullptr || Flat (a.pos, robot.pos) < Flat (z->pos, robot.pos)))
          z = &a;
      }

      // (Then whoever waits there to be talked to: the machines with a stamp each in the Amusement Park, q660)
      if (z == nullptr)
      {
        for ( const auto& a : robot.people )
        {
          if (Flat (a.pos, best->pos) < circle + 5.0f && std::abs (a.pos.y - best->pos.y) < 12.0f && fresh (a.kind, a.id) &&
                (z == nullptr || Flat (a.pos, robot.pos) < Flat (z->pos, robot.pos)))
            z = &a;
        }
      }

      if (z != nullptr)
      {
        // (Someone on the far side of it, whom the way leads round to: it keeps to that for a while.  At the edge of the circle
        //   in the City Ruins 2B turned round every two seconds, a wall between her and the woman the quest is about)
        if (z->kind == aim_e::person && Flat (z->pos, robot.pos) > 40.0f && now >= robot.look_until)
        {
          robot.look_at    = *z;
          robot.look_until = now + 90.0;
        }

        return *z;
      }
    }

    // The objective: its middle, then six places round it.  Someone: straight to them, then from eight sides
    //   (the prompt shows a step in front of them, and there may be a counter)
    const int places = r.person ? 9 : 7;

    if (! fresh (aim_e::quest, best->id + r.spot))
    {
      r.spot = 0;

      while (r.spot < places && ! fresh (aim_e::quest, best->id + r.spot))
        r.spot++;

      // (All round it once: what it left lying there it goes for again)
      if (r.spot == places)
      {
        r.spot = 0;
        again ();

        // (One of several, and nothing in it helped: the next one first.  The stamps in the Amusement Park:
        //   it stayed at the gate for five minutes, and ten circles were open)
        if (! r.person && std::count_if (robot.errands.begin (), robot.errands.end (), [&](const auto& e) { return e.quest == best->quest && e.what == errand_s::objective; }) > 1)
        {
          Say (std::format ("was all over the circle {:08x} at {}: to another one first", best->id, Text (best->pos)));

          robot.circles_off [best->id] = now + 900.0;
          return { };
        }

        for ( const auto& i : robot.items )
        {
          if (! r.person && Flat (i.pos, best->pos) < circle + 15.0f)
            robot.items_done.erase (i.id);
        }
      }
    }

    aim_s a;
    a.kind = aim_e::quest;
    a.id   = best->id + static_cast <uint32_t> (r.spot);
    a.pos  = best->pos;

    if (r.spot > 0)
    {
      const float turn = static_cast <float> (r.spot - 1) * 6.2831853f / static_cast <float> (places - 1), out = r.person ? 1.15f : circle * 0.6f;

      a.pos.x += out * std::sin (turn);
      a.pos.z += out * std::cos (turn);
    }

    return a;
  }

  // Where the game can't be saved from the pause menu yet: an access point near, to save there as a player
  //   does.  (The City Ruins' are off at first, and the Resistance Camp's was never used.)  Its prompt shows
  //     in front of it only, and there may be a crate: from its front, then further and further round
  //     And each one it comes by for the first time: used once, it is on, and the game brings the player
  //       back there when they die
  bool
  PointUsed (const vec_s& p)
  {
    return std::any_of (robot.save.points.begin (), robot.save.points.end (), [&](const vec_s& u) { return Flat (u, p) < 3.0f; });
  }

  // Steps of side quests the map shows nothing of, and where they go on: what a player finds by looking around, or in a guide
  //   (From the quests' own files.  While the story has that state)
  struct guide_s
  {
    const char* state;
    vec_s       at;
    float       wide;
    bool        first = false;     // on the way to it, from wherever it is.  In this order
  };

  static constexpr guide_s guide [] =
  {
    { "q520/RUN_1",     {    69.8f,  10.7f,   239.5f },  2.5f },  // a locked chest in the City Ruins
    { "q520/RUN_2",     {    69.8f,  10.7f,   239.5f },  2.5f },
    { "q520/RUN_3",     {    69.8f,  10.7f,   239.5f },  2.5f },
    { "q130/RUN_5",     {  -314.5f, -25.7f,  -125.0f },  6.0f },  // the bottom of the shaft the mark hangs in
    { "q130/RUN_3",     {   305.9f,  14.2f,   674.9f },  2.5f },  // whom to ask in the Resistance Camp, upstairs
    { "q162/REQ",       {   -43.0f,   0.0f,   507.0f },  4.0f },  // a call in the City Ruins
    { "q162/REQ",       {   118.0f,   0.0f,   102.0f },  4.0f },
    { "q170/REQ",       {   -43.0f,   0.0f,   507.0f },  4.0f },
    { "q170/REQ",       {   118.0f,   0.0f,   102.0f },  4.0f },
    { "q171/REQ",       {   250.0f,   9.0f,   655.0f },  8.0f },  // a call in the Resistance Camp
    { "q181/REQ",       {   250.0f,   9.0f,   655.0f },  8.0f },
    { "q160/REQ",       {   243.2f,  10.1f,   671.2f },  2.0f },        // up to the Commander: with the transport in the camp (CampRide)
    { "q180/CLR",       {  -451.0f,  13.0f,   515.0f },  3.0f },  // out of the factory again
    { "q071/RUN_1",     {   143.7f,   1.6f,  -178.7f },  1.0f },        // the book in the abandoned mall
    { "q150/RUN_19",    {  -158.0f,  12.0f,    13.0f },  2.0f },        // Jackass, once her mail was read
    //   (Where the others begin.  The map has some of them only close by: the one with the store room in the Resistance Camp)
    { "q020/REQ",       {   484.0f,   15.0f,    -1.0f },  4.0f },
    { "q031/REQ",       {    49.0f,    8.0f,   537.0f },  4.0f },
    { "q032/REQ",       {    49.0f,    8.0f,   537.0f },  4.0f },
    { "q040/REQ",       {   384.0f,    2.0f,   -51.0f },  4.0f },
    { "q100/REQ",       {   -78.0f,   20.0f,   214.0f },  4.0f },
    { "q101/REQ",       {   -78.0f,   20.0f,   214.0f },  4.0f },
    { "q102/REQ",       {   -78.0f,   20.0f,   214.0f },  4.0f },
    { "q103/REQ",       {   -78.0f,   20.0f,   214.0f },  4.0f },
    { "q104/REQ",       {   -78.0f,   20.0f,   214.0f },  4.0f },
    { "q110/REQ",       {   446.0f,   -1.0f,   -47.0f },  4.0f },
    { "q121/REQ",       {   327.0f,   14.0f,   687.0f },  4.0f },
    { "q122/REQ",       {   278.0f,   10.0f,   653.0f },  4.0f },
    { "q123/REQ",       {   278.0f,   10.0f,   653.0f },  4.0f },
    { "q130/REQ",       {    -5.0f,   16.0f,   675.0f },  4.0f },
    { "q140/REQ",       {   265.0f,   10.0f,   677.0f },  4.0f },
    { "q140/RUN_3",     {  -338.0f,    2.0f,    28.0f },  6.0f },  // the machines in the west (their mark is there only once that area is)
    { "q221/REQ",       {   469.0f,   15.0f,   -30.0f },  4.0f },
    { "q222/REQ",       {   467.0f,   16.0f,   -45.0f },  4.0f },
    { "q240/REQ",       {   443.0f,   29.0f,    88.0f },  4.0f },
    { "q250/REQ",       {   467.0f,   16.0f,   -45.0f },  4.0f },
    { "q290/REQ",       {   836.0f,    3.0f,   301.0f },  4.0f },
    { "q291/REQ",       {   836.0f,    3.0f,   301.0f },  4.0f },
    { "q292/REQ",       {   836.0f,    3.0f,   301.0f },  4.0f },
    { "q300/REQ",       {    53.0f,   22.0f,   568.0f },  4.0f },
    { "q330/REQ",       {   164.0f,    1.0f,  -180.0f },  4.0f },
    { "q340/REQ",       {   254.0f,   10.0f,   649.0f },  4.0f },
    { "q440/REQ",       {   580.0f,  -40.0f,  -125.0f },  4.0f },
    { "q500/REQ",       {   462.0f,   -1.0f,   -64.0f },  4.0f },
    { "q520/REQ",       {   467.0f,   16.0f,   -45.0f },  4.0f },
    { "q532/REQ",       {    95.0f,    7.0f,  -297.0f },  4.0f },
    { "q550/REQ",       {  1129.0f,   12.0f,  -449.0f },  4.0f },
    { "q560/REQ",       {   269.0f,    9.0f,   666.0f },  4.0f },
    { "q561/REQ",       {   269.0f,    9.0f,   666.0f },  4.0f },
    { "q562/REQ",       {   269.0f,    9.0f,   666.0f },  4.0f },
    { "q590/REQ",       { -1260.0f,  -19.0f,  -634.0f },  4.0f },
    { "q640/REQ",       {   -21.0f,   13.0f,   451.0f },  4.0f },
    { "q650/REQ",       {   339.0f,    9.0f,   679.0f },  4.0f },
    { "q651/REQ",       {   339.0f,    9.0f,   679.0f },  4.0f },
    { "q652/REQ",       {   340.0f,   10.0f,   677.0f },  4.0f },
    { "q660/CLR",       {   434.5f,   -0.2f,   298.2f },  2.5f },  // on the map only above the ground, the last stamp may be below the theatre
    { "q660/REQ",       {   434.0f,    0.0f,   298.0f },  4.0f },
    { "q680/REQ",       {   307.0f,    0.0f,   259.0f },  4.0f },
    { "q720/REQ",       {   256.0f,   11.0f,   664.0f },  4.0f },
    { "q800/REQ",       {   482.0f,   21.0f,   -30.0f },  4.0f },
    { "q801/REQ",       {   482.0f,   21.0f,   -30.0f },  4.0f },
    { "q802/REQ",       {   482.0f,   21.0f,   -30.0f },  4.0f },
    { "q900/REQ",       {   126.0f,    1.0f,  -156.0f },  4.0f },
    { "q070/REQ",       {   423.0f, -23.0f,  -584.0f },  4.0f },        // the animals' hut in the forest
    { "q071/REQ",       {   417.0f, -23.0f,  -591.0f },  4.0f },
    { "q072/REQ",       {   416.0f, -23.0f,  -590.0f },  4.0f },
    { "q072/RUN_1",     {   601.0f, -40.4f,  -189.0f },  3.0f, true },  // the herd's hollow is open to the east only
    { "q031/CLR",       {    49.0f,   8.0f,   537.0f },  4.0f, true },  // the giant that asks: the map's marker is on its body, one talks to it from the rubble 50 m in front
    { "q032/CLR",       {    49.0f,   8.0f,   537.0f },  4.0f, true },
    { "q410/RUN_1",     {  -654.1f,   0.0f,   472.9f },  1.0f, true },  // 11B: where the Prologue began (the map only marks the factory)
    { "q651/REQ",       {   327.6f,  14.5f,   687.2f },  1.2f, true },  // the gate behind the Resistance Camp's upper floor, to be opened
    { "q652/REQ",       {   327.6f,  14.5f,   687.2f },  1.2f, true },
    { "q440/RUN_1",     {  1009.4f, -17.6f,  -382.2f },  2.5f, true },  // three chests in the Forest Castle, each with a part of a key
    { "q440/RUN_1",     {  1084.4f,   3.3f,  -427.0f },  2.5f, true },  //   (the map marks two halls below them)
    { "q440/RUN_1",     {  1116.4f,   3.4f,  -426.8f },  2.5f, true },
    { "q440/RUN_2",     {  1009.4f, -17.6f,  -382.2f },  2.5f, true },
    { "q440/RUN_2",     {  1084.4f,   3.3f,  -427.0f },  2.5f, true },
    { "q440/RUN_2",     {  1116.4f,   3.4f,  -426.8f },  2.5f, true },
    { "q440/RUN_3",     {  1009.4f, -17.6f,  -382.2f },  2.5f, true },
    { "q440/RUN_3",     {  1084.4f,   3.3f,  -427.0f },  2.5f, true },
    { "q440/RUN_3",     {  1116.4f,   3.4f,  -426.8f },  2.5f, true },
    { "q210/REQ",       {   400.0f, -48.4f,  -242.0f },  4.0f, true },  // where the forest's river drops into the canyon, and the ledge below
    { "q210/REQ",       {   405.0f, -141.0f, -223.0f },  4.0f, true },  //   (from the canyon's other end a block closes the way to the one who asks)
    { "q181/RUN_2",     {  -164.0f, -83.0f,  -775.0f },  3.0f },  // out of the houses in the desert
    { "q221_2_2/RUN_1", {   661.9f,  15.2f,   405.0f },  1.0f, true },  // toy material, Amusement Park
    { "q221_2_3/RUN_1", {   672.4f,  14.4f,   407.2f },  1.0f, true },
    { "q221_2_1/RUN_1", {   683.6f,  20.6f,   426.9f },  1.0f, true },
    { "q221_2_5/RUN_1", {   717.0f,  13.3f,   436.5f },  1.5f, true },
    { "q221_2_4/RUN_1", {   753.8f,  27.5f,   416.5f },  1.5f, true },
    { "q540/REQ",       {    33.0f,   0.0f,   262.0f }, 10.0f },  // a mail in the City Ruins
    { "q540/REQ",       {  -109.0f,   0.0f,   358.0f }, 10.0f },
    { "q540/REQ",       {   221.0f,   0.0f,   231.0f }, 10.0f },
    { "q540/RUN_1",     {   115.0f,  39.0f,   514.0f },  9.0f },  // where the deserters are, inside the map's circles
    { "q540/RUN_1",     {  -136.0f,  49.0f,   670.0f },  9.0f },
    { "q540/RUN_1",     {  -271.0f, -20.0f,   474.0f },  9.0f },
    { "q540/RUN_2",     {  -137.0f,  49.0f,   671.0f },  9.0f },  // ... and where their leader is then.  (A little off those above:
    { "q540/RUN_2",     {  -270.0f, -20.0f,   475.0f },  9.0f },  //   where it was at one of them does not count for these)
    { "q540/RUN_3",     {   116.0f,  39.0f,   515.0f },  9.0f },
    { "q540/RUN_3",     {  -270.0f, -20.0f,   475.0f },  9.0f },
    { "q540/RUN_4",     {   116.0f,  39.0f,   515.0f },  9.0f },
    { "q540/RUN_4",     {  -137.0f,  49.0f,   671.0f },  9.0f },
    { "q590_1_1/RUN_1", { -1072.5f, -25.9f,  -636.9f },  1.0f },  // the finds, Desert Zone
    { "q590_1_2/RUN_1", {  -814.1f, -36.4f,  -677.8f },  1.0f },
    { "q590_1_3/RUN_1", {  -614.3f, -13.2f,  -936.3f },  1.0f },
    { "q590/RUN_3",     { -1247.6f, -32.5f,  -504.6f },  1.0f },
    { "!q330/REQ",      {   -78.0f,   2.8f,   172.0f },  6.0f },  // where Emil's van comes by: he is to be spoken to first
    { "q330/REQ",       {   164.0f,   1.0f,  -180.0f },  1.0f },  // a flower in the abandoned mall
    { "q330/RUN_1",     {   425.8f, -81.0f,   892.3f },  1.0f },  // the one in the flooded city: from the slab below it
    { "q330/RUN_2",     {   425.8f, -81.0f,   892.3f },  1.0f },
    { "q330/RUN_3",     {   425.8f, -81.0f,   892.3f },  1.0f },
    { "q330/RUN_4",     {   425.8f, -81.0f,   892.3f },  1.0f },
    { "q162/CLR",       {   204.5f, -105.6f,  343.1f },  1.0f },  // the access point below the City Ruins, once it is free: on again
  };

  // Some come only after another one, whatever the story has of them
  struct after_s
  {
    uint32_t    quest;
    const char* state;
  };

  static constexpr after_s afters [] =
  {
    { 0x032, "q031_DONE" }, { 0x122, "q121_FIN" }, { 0x140, "q121_FIN" }, { 0x170, "q162_DONE" }, { 0x171, "q170_FIN"  }, { 0x181, "q180_FIN" },
    { 0x291, "q290_FIN"  }, { 0x292, "q291_FIN" }, { 0x532, "q122_DONE" }, { 0x650, "q121_FIN" }, { 0x651, "q650_DONE" }, { 0x900, "q330_DONE" },
  };

  // That step is what the quest is at.  (With a "!": it has not begun)
  bool
  GuideOn (const guide_s& g, uint32_t quest)
  {
    const bool             none  = g.state [0] == '!';
    const std::string      name  = QuestName (quest) + "/";
    const std::string_view state = g.state + (none ? 1 : 0);

    // (Or a part of it, as q221_2_1/RUN_1)
    if (! state.starts_with (name) && ! state.starts_with (QuestName (quest) + "_"))
      return false;

    if (std::any_of (std::begin (afters), std::end (afters), [&](const after_s& a) { return a.quest == quest && SK_FAR_DebugTools_HasToken (a.state) != 1; }))
      return false;

    // (The last toy part's state stays on once all five are in)
    if (quest == 0x221 && state.starts_with ("q221_2") && SK_FAR_DebugTools_HasToken ("q221/RUN_2") != 1)
      return false;

    // (Three chests in any order: not the open ones again)
    if (quest == 0x440)
    {
      auto& e = robot.elsewhere;

      if (const double now = Now (); now - e.chests_at > 1.0)
      {
        e.chests_at = now;
        e.chests.clear ();

        Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
        {
          uint32_t state = 0;

          if (vec_s p; (id == 0xF2014 || id == 0xF2015) && Peek (obj + obj_state, state) && state == 0x4BD0F3F2 && Peek (obj + obj_pos, p))
            e.chests.push_back (p);
        });
      }

      if (std::any_of (e.chests.begin (), e.chests.end (), [&](const vec_s& p) { return Flat (p, g.at) < 2.0f && std::abs (p.y - g.at.y) < 2.0f; }))
        return false;
    }

    return none ? SK_FAR_DebugTools_Tokens (name.c_str ()).empty () : SK_FAR_DebugTools_HasToken (g.state) == 1;
  }

  bool
  GuideStarts (void)
  {
    return std::any_of (std::begin (guide), std::end (guide), [](const guide_s& g)
      { return g.state [0] == '!' && std::any_of (Sole ().begin (), Sole ().end (), [&](uint32_t q) { return GuideOn (g, q); }); });
  }

  // Something laid out here that gives no prompt: buried, a Pod's scanner shows it.  (The desert's finds for a side quest)
  bool
  Buried (const vec_s& p, float within)
  {
    return ! Sole ().empty () && ! robot.prompt && std::any_of (robot.items.begin (), robot.items.end (), [&](const aim_s& a)
      { return a.type == 0x70000 && Flat (a.pos, p) < within && std::abs (a.pos.y - p.y) < 3.0f; });
  }

  // It was at that place, and the quest has not gone on
  bool
  GuideDone (double now, uint32_t quest, const vec_s& middle, float circle)
  {
    bool done = false;

    for ( const guide_s& g : guide )
    {
      if (Sole ().empty () || g.first || Flat (g.at, middle) > circle + 25.0f || ! GuideOn (g, quest))
        continue;

      if (std::none_of (robot.elsewhere.been.begin (), robot.elsewhere.been.end (), [&](const auto& b) { return now - b.second < 600.0 && Flat (b.first, g.at) < 0.5f; }))
        return false;

      done = true;
    }

    return done;
  }

  // The place a quest's circle on the map is about, if it is known: there first
  aim_s
  GuideIn (double now, uint32_t quest, const vec_s& middle, float circle, bool stops)
  {
    auto&         e    = robot.elsewhere;
    const guide_s* best = nullptr;

    for ( const guide_s& g : guide )
    {
      const uint32_t id = guide_at + static_cast <uint32_t> (&g - guide);

      if (Sole ().empty () || g.first != stops || (! stops && Flat (g.at, middle) > circle + 25.0f) || ! GuideOn (g, quest))
        continue;

      // (The first ones by the step they are for: q031 and q032 are from the same wreck.  It had just been there for the one, and
      //   went for the map's marker 50 m beside it for the other)
      if (const auto s = e.stood.find (id); stops ? s != e.stood.end () && now - s->second < 600.0 :
            std::any_of (e.been.begin (), e.been.end (), [&](const auto& b) { return now - b.second < 600.0 && Flat (b.first, g.at) < 0.5f; }))
        continue;

      const auto     t  = robot.tried.find ({ aim_e::quest, id });

      if (Flat (g.at, robot.pos) < g.wide && std::abs (g.at.y - robot.pos.y) < (quest == 0x440 || (quest == 0x900 && g.at.y > 0.0f) ? 2.5f : 9.0f))
      {
        // (Not while there is someone to fight, and not in the seconds in between: the deserters' leader comes once the two
        //   with him have fallen.  2B had left both alone before, as out of reach from below, and turned round at the top)
        if (e.guarded != id)
        {
          e.guarded = id;
          e.since_  = now;
          e.foes    = 0.0;
        }

        for ( const auto& a : robot.enemies )
        {
          if (now - e.since_ < 90.0 && quest != 0x440 && Flat (a.pos, g.at) < 28.0f && std::abs (a.pos.y - g.at.y) < 10.0f)
          {
            robot.skip.erase (a.obj);
            e.foes = now;
          }
        }

        //   (At 11B's body the talk only begins after some seconds, and her sword can be taken up once it is over: it had gone on by then)
        if (now - e.since_ < (quest == 0x410 ? 60.0 : 3.0) || now - e.foes < 10.0 || (now - e.since_ < 25.0 && (Buried (g.at, 2.5f) || robot.prompt)))
        {
          best = &g;
          break;
        }

        Say (std::format ("was at {}, where {} may go on", Text (g.at), g.state));
        e.been.push_back ({ g.at, now });
        e.stood [id] = now;
        continue;
      }

      if ((t == robot.tried.end () || t->second < now) && (best == nullptr || (! stops && Flat (g.at, robot.pos) < Flat (best->at, robot.pos))))
        best = &g;
    }

    if (best == nullptr)
      return { };

    aim_s a;
    a.kind = aim_e::quest;
    a.id   = guide_at + static_cast <uint32_t> (best - guide);
    a.pos  = best->at;
    return a;
  }

  // A mail one of the side quests it is here for waits for, or ""
  std::string
  MailOf (void)
  {
    for ( const uint32_t quest : Sole () )
    {
      const std::string mail = QuestName (quest) + "Mail";

      if (SK_FAR_DebugTools_HasToken ((mail + "/CLOSE").c_str ()) == 1 && SK_FAR_DebugTools_HasToken ((mail + "/OPEN").c_str ()) != 1)
        return mail;

      // (Jackass's Research ends with one, and the story has no state for whether it was read)
      //   (Two others go on with one, too)
      if ((quest == 0x150 && SK_FAR_DebugTools_HasToken ("q150/RUN_18") == 1) || (quest == 0x170 && SK_FAR_DebugTools_HasToken ("q170/RUN_1") == 1) ||
          (quest == 0x181 && (SK_FAR_DebugTools_HasToken ("q181/RUN_1") == 1 || SK_FAR_DebugTools_HasToken ("q181/DONE") == 1)))
        return mail;

      //   (And before the call that begins this one, the one from before it is to be read)
      if (quest == 0x171 && SK_FAR_DebugTools_HasToken ("q170/DONE") == 1 && SK_FAR_DebugTools_HasToken ("q170_FIN") != 1)
        return mail;

      if (quest == 0x181 && SK_FAR_DebugTools_HasToken ("q181/REQ") == 1 && SK_FAR_DebugTools_HasToken ("q180/DONE") == 1 && SK_FAR_DebugTools_HasToken ("q180_FIN") != 1)
        return mail;

      // (YoRHa Betrayers begins with one that comes in the City Ruins, and the story has no state for it)
      if (quest == 0x540 && SK_FAR_DebugTools_HasToken ("q540/REQ") == 1 && std::any_of (robot.elsewhere.been.begin (), robot.elsewhere.been.end (), [](const auto& b)
            { return std::any_of (std::begin (guide), std::end (guide), [&](const guide_s& g) { return std::string_view (g.state) == "q540/REQ" && Flat (g.at, b.first) < 0.5f; }); }))
        return mail;
    }

    return { };
  }

  // The nearest access point on the Bunker's corridor, to take its transport
  aim_s
  LeaveBunker (void)
  {
    const double now   = Now ();
    const vec_s  me    = RingLocal (robot.pos);
    float        least = 1e9f;
    aim_s        a;
    vec_s        at;

    Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
    {
      vec_s p;

      if (id != access_id || ! Peek (obj + obj_pos, p))
        return;

      const vec_s it   = RingLocal (p);
      const float turn = std::atan2 (it.y, it.x), arc = std::abs (std::remainder (turn - std::atan2 (me.y, me.x), 6.2831853f));

      // (On the corridor)
      if (std::abs (std::hypot (it.x, it.y) - 46.4f) > 4.0f || it.z < -12.0f || arc > least)
        return;

      least    = arc;
      a.kind   = aim_e::goal;
      a.id     = leave_at;
      a.ringed = true;
      // (It stands 1.1 m short of it, and its button shows 2 m off at the most)
      a.local  = { 46.4f * std::cos (turn), 46.4f * std::sin (turn), it.z + (it.z < -3.3f ? 0.7f : -0.7f) };
      a.pos    = RingToWorld (a.local);
      at       = it;
    });

    // (There, and no button: a little to either side.  Their screens are beside them)
    if (a.kind != aim_e::none && Flat (a.pos, robot.pos) < 3.5f && std::abs (a.pos.y - robot.pos.y) < 3.0f)
    {
      static constexpr float aside [] = { 0.0f, 0.8f, -0.8f, 1.4f, -1.4f };

      if (robot.ride_there == 0.0)
        robot.ride_there = now;

      const float turn = std::atan2 (at.y, at.x) + aside [static_cast <size_t> ((now - robot.ride_there) / 2.5) % std::size (aside)] / 46.4f;

      robot.ride_spot  = RingToWorld ({ 46.4f * std::cos (turn), 46.4f * std::sin (turn), at.z + (at.z < -3.3f ? 1.6f : -1.6f) });
      robot.ride_fresh = now;
    }

    else
      robot.ride_there = 0.0;

    return a;
  }

  // Back to the Resistance Camp from far off, where most of the side quests are reported: with the transport at an access point,
  //   if there is one much nearer.  (From the Bunker's second visit on, and it is the first place on their list.  Out of the
  //     Desert Housing 9S dropped into a hollow of the crater, and found no way on)
  aim_s
  CampRide (double now, const vec_s& to)
  {
    static constexpr vec_s camp = { 250.0f, 9.5f, 660.0f };

    // (Or up to the Bunker, for the one quest that is reported there: from anywhere down here it is the first place on the list)
    const bool  first = Asked (0x160) && SK_FAR_DebugTools_HasToken ("q160/REQ") == 1 && Flat (robot.pos, camp) < 60.0f;  // (long before the others)
    const bool  up    = first || (Asked (0x410) && SK_FAR_DebugTools_HasToken ("q410/CLR") == 1);
    const float whole = up ? 1200.0f : Flat (to, robot.pos);
    // (And out of the Desert Housing to wherever: the crater before it has no way out that it can walk)
    const bool  out   = robot.pos.y < -40.0f && Flat (robot.pos, { -60.0f, 0.0f, -720.0f }) < 330.0f && to.y > -40.0f;
    const auto  state = SK_FAR_EventTimeline_State ();

    if (Sole ().empty () || ring.on || robot.form != form_e::foot || robot.digital || robot.riding || (! up && ! out && (Flat (to, camp) > 90.0f || to.y > 40.0f)) || whole < 450.0f ||
          now - robot.escort_at < 60.0 || (! first && (state.phase < 0x200 || (state.phase == 0x200 && std::atoi (state.place.c_str ()) < 20))))
      return { };

    if (const auto t = robot.tried.find ({ aim_e::goal, leave_at }); t != robot.tried.end () && t->second > now)
      return { };

    auto& ride = robot.transports [leave_at];

    if (ride.last != 0.0 && now - ride.last > 300.0)
      ride = { };

    if (ride.times >= 3)
      return { };

    float     least = std::min (400.0f, whole * 0.5f - 60.0f);
    uintptr_t point = 0;

    Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
    {
      // (Not the one in the factory's hangar: it is near the tower where Anemone's data lies, and nothing leads there)
      if (vec_s p; (id == access_id || id == 0xF1100) && Peek (obj + obj_pos, p) && Flat (p, robot.pos) < least && ! (Flat (p, { -441.8f, 0.0f, 621.1f }) < 10.0f && robot.pos.y > -15.0f))
      {
        least = Flat (p, robot.pos);
        point = obj;
      }
    });

    float q [4] = { };
    vec_s mid;

    if (point == 0 || ! Peek (point + obj_turn, q) || ! Peek (point + obj_pos, mid))
      return { };

    const float front = std::atan2 (2.0f * (q [0] * q [2] + q [3] * q [1]), 1.0f - 2.0f * (q [0] * q [0] + q [1] * q [1]));

    // (Its button may show from a little to the side only: in the castle its screen is at its right end)
    static constexpr float turns [] = { 0.0f, 0.3f, -0.3f, 0.6f, -0.6f };

    if (Flat (mid, robot.pos) > 6.0f)
      robot.ride_there = 0.0;

    else if (robot.ride_there == 0.0 && Flat (mid, robot.pos) < 3.2f)
      robot.ride_there = now;

    const float side = robot.ride_there == 0.0 ? 0.0f : turns [static_cast <size_t> ((now - robot.ride_there) / 2.5) % std::size (turns)];

    aim_s a;
    a.kind = aim_e::goal;
    a.id   = leave_at;
    a.pos  = { mid.x + 2.0f * std::sin (front + side), mid.y, mid.z + 2.0f * std::cos (front + side) };

    robot.ride_spot  = a.pos;
    robot.ride_up    = up;
    robot.ride_fresh = now;

    if (std::exchange (robot.rides_at, now) < now - 30.0)
      Say (up ? std::format ("wants to go up to the Bunker: with the transport at {}, {:.0f} m away", Text (mid), least) :
                std::format ("wants to go to the Resistance Camp, {:.0f} m away: with the transport at {}, {:.0f} m away", whole, Text (mid), least));

    return a;
  }

  // Here for a side quest, and the map has nothing of it (any more): somewhere else.  Its next step often comes only once the
  //   player has left where the last one was, or has read a mail.  So to one access point after another, the nearest first
  aim_s
  Elsewhere (double now)
  {
    auto& e = robot.elsewhere;

    // (In the Bunker: down again, with the transport at an access point)
    if (ring.on && e.since != 0.0 && now - e.since > 12.0 && runner.control != 0.0 && robot.form == form_e::foot && ! TalkOpen ())
    {
      const aim_s a = LeaveBunker ();

      if (a.kind != aim_e::none && ! std::exchange (e.leaves, true))
        Say (std::format ("has nothing more to do for the side quest in the Bunker: to the access point at {}", Text (a.pos)));

      return a;
    }

    e.leaves &= ring.on;

    if (e.since == 0.0 || now - e.since < 12.0 || runner.control == 0.0 || robot.form != form_e::foot || robot.riding || robot.digital || ring.on || Hacking () || TalkOpen ())
      return { };

    const bool mail = ! MailOf ().empty ();

    // (To read one, also an access point it was at before there was a mail)
    if (std::exchange (e.mailed, mail) != mail && mail)
    {
      std::erase_if (e.been, [](const auto& b) { return std::none_of (std::begin (guide), std::end (guide), [&](const guide_s& g) { return Flat (g.at, b.first) < 0.5f; }); });
      e.nth = 0;
    }

    std::erase_if (e.been, [&](const auto& b) { return now - b.second > 600.0; });

    // (Emil's van has stopped: to him)
    if (! mail && now - robot.van.seen < 2.0 && now - robot.van.moved > 1.5 && Flat (robot.van.at, robot.pos) < 120.0f)
    {
      aim_s a;
      a.kind = aim_e::quest;
      a.id   = guide_at + 0xFF;
      a.pos  = robot.van.at;
      return a;
    }

    // The places it knows of first, the nearest one
    if (! mail)
    {
      const guide_s* best = nullptr;

      for ( const guide_s& g : guide )
      {
        if (std::none_of (Sole ().begin (), Sole ().end (), [&](uint32_t q) { return GuideOn (g, q); }) ||
              std::any_of (e.been.begin (), e.been.end (), [&](const auto& b) { return Flat (b.first, g.at) < 0.5f; }))
          continue;

        const aim_s a { .kind = aim_e::quest, .id = guide_at + static_cast <uint32_t> (&g - guide), .pos = g.at };
        const auto  t = robot.tried.find ({ a.kind, a.id });

        if (Flat (g.at, robot.pos) < 10.0f && std::abs (g.at.y - robot.pos.y) < 4.0f)
        {
          if (const aim_s h = QuestHack (now, g.at, 4.0f); h.kind != aim_e::none)
            return h;
        }

        // (A small one: something to pick up lies there, that takes a moment)
        //   (On the same floor: it stood on the scaffold in the Resistance Camp's back area, right above the one it was to talk to)
        if (Flat (g.at, robot.pos) < std::max (g.wide, 1.5f) && std::abs (g.at.y - robot.pos.y) < (g.wide > 5.0f ? 12.0f : 3.0f))
        {
          if (e.there == 0.0 || Flat (e.there_at, g.at) > 0.5f)
          {
            e.there    = now;
            e.there_at = g.at;
          }

          if ((g.wide > 1.0f && ! (Asked (0x330) && g.state [0] == '!' && now - e.there < 420.0)) || now - e.there > (Asked (0x330) && g.state [0] == '!' ? 420.0 : Buried (g.at, 2.5f) || robot.prompt || std::string_view (g.state) == "q162/CLR" ? 25.0 : 6.0))
          {
            Say (std::format ("was at {}, where {} goes on", Text (g.at), g.state));

            e.there = 0.0;
            e.been.push_back ({ g.at, now });
            continue;
          }
        }

        if ((t == robot.tried.end () || t->second < now) && (best == nullptr || Flat (g.at, robot.pos) < Flat (best->at, robot.pos)))
          best = &g;
      }

      if (best != nullptr)
      {
        if (e.on || Flat (e.mid, best->at) > 0.5f)
          Say (std::format ("the map has nothing of the side quest: {} goes on at {}, {:.0f} m away", best->state, Text (best->at), Flat (best->at, robot.pos)));

        e.on  = false;
        e.mid = best->at;

        aim_s a;
        a.kind = aim_e::quest;
        a.id   = guide_at + static_cast <uint32_t> (best - guide);
        a.pos  = best->at;
        return a;
      }
    }

    // (No mail and no place: the story may be busy with it.  9S's client goes back to her place for 40 s after his hack,
    //   and it set off for the other end of the City Ruins)
    if (! mail && ! e.on && now - e.since < 75.0)
      return { };

    if (e.on && Flat (e.mid, robot.pos) < (mail ? 1.0f : 5.0f) && std::abs (e.mid.y - robot.pos.y) < 4.0f)
    {
      if (! mail)
      {
        Say (std::format ("was at the access point at {}, the map has nothing of the side quest: on to the next one", Text (e.mid)));

        e.been.push_back ({ e.mid, now });
        e.on = false;
      }
    }

    uintptr_t point = 0;
    float     least = 1e9f;

    Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
    {
      vec_s p;

      if ((id != access_id && id != 0xF1100) || ! Peek (obj + obj_pos, p) || std::any_of (e.been.begin (), e.been.end (), [&](const auto& b) { return Flat (b.first, p) < 3.0f; }))
        return;

      const float d = Flat (p, robot.pos) - (e.on && Flat (p, e.mid) < 1.0f ? 60.0f : 0.0f);

      if (d < least && (mail || e.on || Flat (p, robot.pos) > 25.0f))
      {
        point = obj;
        least = d;
      }
    });

    float q [4] = { };
    vec_s mid;

    if (point == 0 || ! Peek (point + obj_turn, q) || ! Peek (point + obj_pos, mid))
    {
      // (Round again)
      e.on = false;
      e.been.clear ();
      return { };
    }

    if (! e.on || Flat (e.mid, mid) > 1.0f)
      Say (std::format ("the map has nothing of the side quest: to the access point at {}, {:.0f} m away{}", Text (mid), Flat (mid, robot.pos), mail ? ", to read its mail" : ""));

    e.on  = true;
    e.mid = mid;

    static constexpr float turns [] = { 0.0f, 0.45f, -0.45f, 0.9f, -0.9f, 1.4f, -1.4f };

    const float front = std::atan2 (2.0f * (q [0] * q [2] + q [3] * q [1]), 1.0f - 2.0f * (q [0] * q [0] + q [1] * q [1]));

    for ( uint32_t i = 0 ; i < std::size (turns) ; ++i )
    {
      aim_s a;
      a.kind = aim_e::quest;
      a.id   = mail_at + i;
      a.pos  = { mid.x + 2.0f * std::sin (front + turns [i]), mid.y, mid.z + 2.0f * std::cos (front + turns [i]) };

      if (const auto t = robot.tried.find ({ a.kind, a.id }); t == robot.tried.end () || t->second < now)
        return a;
    }

    Say (std::format ("does not get to the access point at {}: on to the next one", Text (mid)));

    e.been.push_back ({ mid, now });
    e.on = false;

    std::erase_if (robot.tried, [](const auto& t) { return t.first.first == aim_e::quest && (t.first.second & 0xFFFFFF00) == mail_at; });

    return { };
  }

  aim_s
  AccessPoint (double now)
  {
    auto& s = robot.save;

    // (Pascal can't use one: it went out of the abandoned factory to it first)
    if (uint32_t id = 0; Peek (reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) + obj_id, id) && id >= 0x11000)
      return { };

    if (! runner.keeps || s.step != 0 || now < s.no_point || now < s.not_before || runner.control == 0.0 || now - runner.control < 5.0 ||
          robot.form != form_e::foot || robot.riding || robot.digital || ring.on || Hacking ())
      return { };

    // (The game lets it save here: the one near is on already, as after coming back to its own save.  Used, then:
    //   13 m from the City Ruins' it turned round every half a second, in and out of where it can save)
    if (CanSave ())
    {
      Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
      {
        if (vec_s p; (id == access_id || id == 0xF1100) && Peek (obj + obj_pos, p) && std::abs (p.y - robot.pos.y) < 6.0f && Flat (p, robot.pos) < 45.0f && ! PointUsed (p))
          s.points.push_back (p);
      });

      //   (And not back to it with the next step out of there, while machines keep it from saving: to and fro for two minutes)
      s.no_point = std::max (s.no_point, now + 20.0);

      return { };
    }

    // (It has no prompt while machines are after the player: with ten round it, it went to it from one side after the other)
    //   (And not to it again right away: whom it heeds depends on where it goes, and it turned round every half a second)
    if (std::count_if (robot.enemies.begin (), robot.enemies.end (), [](const aim_s& e) { return Heeds (e.id, e.pos); }) >= 2)
    {
      if (now - s.meant < 3.0)
        s.no_point = now + 15.0;

      return { };
    }

    // (On its way to one: a good deal further off before it lets go of it, and then for a minute.  By the abandoned
    //   factory's belts it turned round every half a second, 44 m and 46 m off, between it and a trader)
    const bool saves = s.place != runner.place, meant = now - s.meant < 1.5;
    uintptr_t  point = 0;
    vec_s      mid;

    // (Further off as well once it has not saved for long: with the desert's boss beaten after two hours, A2 went back to
    //   the Resistance Camp past one 100 m off, and nothing to heal with)
    const bool long_ago = saves && runner.unaided && now - std::max (s.at, runner.since) > 480.0;
    float      least    = (long_ago ? 170.0f : saves ? 45.0f : 60.0f) + (meant ? 25.0f : 0.0f);

    Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
    {
      // (The other kind too, with the same menu: the only one below the abandoned factory, 8 minutes in)
      if (vec_s p; (id == access_id || id == 0xF1100) && Peek (obj + obj_pos, p) && std::abs (p.y - robot.pos.y) < (long_ago ? 35.0f : 6.0f) && Flat (p, robot.pos) < least && (saves || ! PointUsed (p)))
      {
        point = obj;
        mid   = p;
        least = Flat (p, robot.pos);
      }
    });

    if (float q [4] = { }; point != 0 && Peek (point + obj_turn, q))
    {
      static constexpr float turns [] = { 0.0f, 0.45f, -0.45f, 0.9f, -0.9f, 1.4f, -1.4f };

      const float front = std::atan2 (2.0f * (q [0] * q [2] + q [3] * q [1]), 1.0f - 2.0f * (q [0] * q [0] + q [1] * q [1]));

      s.mid = mid;

      for ( uint32_t i = 0 ; i < std::size (turns) ; ++i )
      {
        aim_s a;
        a.kind = aim_e::quest;
        a.id   = access_at + i;
        a.pos  = { mid.x + 2.0f * std::sin (front + turns [i]), mid.y, mid.z + 2.0f * std::cos (front + turns [i]) };

        if (const auto t = robot.tried.find ({ a.kind, a.id }); t == robot.tried.end () || t->second < now)
        {
          s.meant = now;
          return a;
        }
      }

      Say (std::format ("the access point at {} can't be used yet: saves later", Text (mid)));

      s.no_point = now + (saves ? 180.0 : 5.0);

      if (! saves)
        s.points.push_back (mid);

      std::erase_if (robot.tried, [](const auto& t) { return t.first.first == aim_e::quest && (t.first.second & 0xFFFFFF00) == access_at; });
    }

    else if (meant)
      s.no_point = now + 60.0;

    return { };
  }

  // Unaided: a flight unit that stands by the story's marker, to get into.  (On the City Ruins' roofs the
  //   marker is between the two, and their prompt shows 2 m in front of either)
  aim_s
  FlightUnit (double now, const aim_s& goal)
  {
    if (! runner.unaided || robot.form != form_e::foot || robot.riding || Flat (goal.pos, robot.pos) > 25.0f || std::abs (goal.pos.y - robot.pos.y) > 6.0f)
      return { };

    aim_s    best;
    uint32_t n = 0;

    Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
    {
      vec_s p;
      float q [4] = { };

      if (id != unit_id || n >= 4 || ! Peek (obj + obj_pos, p) || ! Peek (obj + obj_turn, q) || Flat (p, goal.pos) > 12.0f || std::abs (p.y - goal.pos.y) > 6.0f)
        return;

      static constexpr float turns [] = { 0.0f, 0.8f, -0.8f, 1.6f, -1.6f };

      const float front = std::atan2 (2.0f * (q [0] * q [2] + q [3] * q [1]), 1.0f - 2.0f * (q [0] * q [0] + q [1] * q [1]));

      for ( uint32_t i = 0 ; i < std::size (turns) ; ++i )
      {
        aim_s a;
        a.kind = aim_e::quest;
        a.id   = unit_at + n * 16 + i;
        a.pos  = { p.x + 1.9f * std::sin (front + turns [i]), p.y, p.z + 1.9f * std::cos (front + turns [i]) };

        if (const auto t = robot.tried.find ({ a.kind, a.id }); t != robot.tried.end () && t->second > now)
          continue;

        if (best.kind == aim_e::none || a.id == robot.aim.id || (best.id != robot.aim.id && Flat (a.pos, robot.pos) < Flat (best.pos, robot.pos)))
          best = a;
      }

      n++;
    });

    return best;
  }

  bool
  Player9S (void)
  {
    const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
    uint32_t   id     = 0;

    return player != 0 && Peek (player + obj_id, id) && id == 0x10200;
  }

  // Inside a small machine 9S hacks others all the same, with the button held for a second.  (It has 480 health, and a
  //   flying one over the belt takes 172 of that with each shot: hacked, that one is gone)
  void
  MachineHacks (double now, uint32_t& buttons)
  {
    static double from = 0.0, off = 0.0, last = 0.0;
    static float  most = 0.0f;
    static bool   told = false;

    static std::unordered_map <uint32_t, std::pair <int, double>> games;   // each one's hacking games, and when it is left alone until

    // (Back from a hacking game: a lost one takes a third of 9S's own health)
    if (now - std::exchange (last, now) > 0.5)
      from = 0.0;

    const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

    if (player == 0 || robot.form != form_e::foot || now < off || ! AsMachine ())
    {
      from = 0.0;
      return;
    }

    const aim_s* best = nullptr;

    for ( const auto& e : robot.enemies )
    {
      if (const auto g = games.find (e.id); g != games.end () && g->second.second > now)
        continue;

      if (Flat (e.pos, robot.pos) < 14.0f && Flat (e.pos, robot.pos) > 0.3f && std::abs (e.pos.y - robot.pos.y) < 7.0f && (best == nullptr || Flat (e.pos, robot.pos) < Flat (best->pos, robot.pos)))
        best = &e;
    }

    if (best == nullptr)
    {
      from = 0.0;
      return;
    }

    if (from == 0.0 || now < from)
    {
      from = now;
      most = 0.0f;
      told = false;
    }

    uint32_t target = 0;
    float    fill   = 0.0f;

    Peek (player + 0x16D80, target);
    Peek (player + 0x16D84, fill);

    if (fill > most)
      most = fill;

    if (! told && target != 0)
    {
      told = true;
      auto& g = games [target];

      Say (std::format ("hacks {:x} from inside the machine, {:.1f} m away, time {}", target, Flat (best->pos, robot.pos), ++g.first));

      if (g.first % 3 == 0)
        g.second = now + 40.0;
    }

    if (now - from > 3.0)
    {
      Say (std::format ("held the button to hack {:x} for 3 s, {:.1f} m away and {:.1f} m up: target {:x}, {:.2f} of the ring", best->id, Flat (best->pos, robot.pos), best->pos.y - robot.pos.y, target, most));
      off = now + 1.0;
      return;
    }

    buttons = (buttons & ~(pad_a | pad_x | pad_b | pad_rt)) | 0x8000u;
  }

  // Unaided: what 9S hacks with the marker out of reach.  (On top of the prologue's giant the marker is on its
  //   middle, 45 m below, and the weak point behind a railing.  His Pod could hack it from 6 m off)
  aim_s
  WeakPoint (double now, const aim_s& goal)
  {
    if (! runner.unaided || ring.on || robot.form != form_e::foot || robot.riding || (std::abs (goal.pos.y - robot.pos.y) < 20.0f && robot.blocked != goal.id))
      return { };

    // (Not with a way to the marker: on the belt below the abandoned factory there is one to hack 8 m up, and it went for
    //   that and for the marker in turns.  Nor while 9S walks about as a machine: what he hacks then is at the marker)
    if (robot.whole_way.id == goal.id && now - robot.whole_way.at < 90.0)
      return { };

    if (int32_t state = 0; Peek (reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) + obj_state, state) && state == 0x44)
      return { };

    aim_s    best;
    uint32_t n = 0;

    Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
    {
      vec_s p;
      int   done = 0;

      if (id != weak_id || n >= 16 || ! Peek (obj + obj_pos, p) || ! Peek (obj + obj_hp, done))
        return;

      aim_s a;
      a.kind = aim_e::quest;
      a.id   = weak_at + n++;
      a.pos  = p;

      if (done != 0 || Flat (p, robot.pos) > 45.0f || std::abs (p.y - robot.pos.y) > 8.0f)
        return;

      if (const auto t = robot.tried.find ({ a.kind, a.id }); t != robot.tried.end () && t->second > now)
        return;

      if (best.kind == aim_e::none || Flat (a.pos, robot.pos) < Flat (best.pos, robot.pos))
        best = a;
    });

    return best;
  }

  // Something to hack at a side quest's place, by 9S: his client's Pod (q130, in front of her), a door (q800)
  aim_s
  QuestHack (double now, const vec_s& place, float circle)
  {
    if (! runner.unaided || Sole ().empty () || ! Player9S () || robot.form != form_e::foot || robot.riding)
      return { };

    aim_s    best;
    uint32_t n = 0;

    // (A machine in Pascal's village, whom his friends think a fool: "do something about him")
    const bool fool = Asked (0x250) && SK_FAR_DebugTools_HasToken ("q250/RUN_1") == 1;

    // (The door in Pascal's village: not before the mother has asked for it.  Opened too early for her second quest, the game had
    //   neither her nor the child there any more, and nobody to talk to)
    const bool door = (Asked (0x800) && SK_FAR_DebugTools_HasToken ("q800/RUN_1") == 1) || (Asked (0x801) && SK_FAR_DebugTools_HasToken ("q801/RUN_1") == 1) ||
                      (Asked (0x802) && SK_FAR_DebugTools_HasToken ("q802/RUN_1") == 1) || (! Asked (0x800) && ! Asked (0x801) && ! Asked (0x802));

    // (A locked chest)
    const bool chest = Asked (0x520) && SK_FAR_DebugTools_HasToken ("q520/CLR") != 1;

    Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
    {
      vec_s p;
      int   done = 0;

      if (uint32_t state = 0; id == 0xF2016 && chest && Peek (obj + obj_state, state) && state == 0x4BD0F3F2)
        return;

      if ((id != weak_id && ! (door && id == lock_id) && ! (fool && id == 0x2B006) && ! (chest && id == 0xF2016)) || n >= 64 || ! Peek (obj + obj_pos, p) || ! Peek (obj + obj_hp, done))
        return;

      aim_s a;
      a.kind = aim_e::quest;
      a.id   = weak_at + n++;
      a.type = id;
      a.pos  = p;

      if ((id == weak_id && done != 0) || Flat (p, place) > std::max (circle, 6.0f) || std::abs (p.y - place.y) > 6.0f)
        return;

      if (const auto t = robot.tried.find ({ a.kind, a.id }); t != robot.tried.end () && t->second > now)
        return;

      // (From the side away from his friends: the game takes the nearest machine, and he hacked a friend over and over)
      if (id == 0x2B006)
      {
        robot.fooled = p;
        a.pos        = { p.x + 0.4f, p.y, p.z + 1.8f };
      }

      if (best.kind == aim_e::none || Flat (a.pos, robot.pos) < Flat (best.pos, robot.pos))
        best = a;
    });

    return best;
  }

  // What to do next
  // Unaided: whom it does not fight where it is
  void
  Passes (double now)
  {
    // (9S as a small machine: it has no more health than each of those it meets, and nothing heals it.  Below the abandoned
    //   factory's broken stairs it died twice to the three there, and began again at the belt's far end.  Past them to the
    //     marker; where it gets no further, it fights for a while)
    if (runner.unaided && ! boss.on && ! robot.goals.empty () && AsMachine ())
    {
      static vec_s  at;
      static double moved = 0.0, fights = 0.0, said = -99.0;

      if (Flat (at, robot.pos) > 2.0f || now < fights)
      {
        at    = robot.pos;
        moved = now;
      }

      if (now - moved > 5.0)
        fights = now + 8.0;

      if (now >= fights)
      {
        if (now - std::exchange (said, now) > 20.0 && ! robot.enemies.empty ())
          Say ("is a small machine now: past the others, without a fight");

        for ( const auto& e : robot.enemies )
          robot.skip [e.obj] = std::max (robot.skip [e.obj], now + 1.0);
      }
    }

    // (No fights between presses at work: on the belt below the abandoned factory a blow took it under the last of
    //   the six, after half a minute of flying machines.  A minute and a half of that at most)
    if (runner.unaided && ! boss.on)
    {
      static double begun = 0.0, last = -9.0;

      const bool there = std::any_of (robot.presses.begin (), robot.presses.end (), [&](const auto& e)
        {
          const auto& p = e.second;
          return (p.fell != 0.0 || p.rose != 0.0) && now - p.at < 1.0 && Flat (p.pos, robot.pos) < 18.0f && std::abs (p.pos.y - robot.pos.y) < 3.0f;
        });

      // (Nor on a belt that runs with one a good way off, or behind it: it stood and shot, and went back with the belt)
      //   (And for a while after it: 5 m past the end of one it went back for a machine that stood on it, and died)
      static double belt = -99.0;

      vec_s v;

      if (OnBelt (v))
        belt = robot.belt_seen = now;

      if (! there && now - belt < 8.0)
      {
        const float n = std::hypot (v.x, v.z);

        // (Against it: at most four seconds since it last ran up it, see UpBelt.  Only who stands in its way there:
        //   each of the flying ones beside it cost it 10 m, and more came, for two minutes.  The Pod shoots at them)
        const auto behind = [&](const vec_s& p)
        {
          if (n < 0.5f || now - robot.belt_at > 4.0)
            return false;

          const float x = p.x - robot.pos.x, z = p.z - robot.pos.z, ahead = -(x * v.x + z * v.z) / n;

          return ahead < 0.0f || ahead > 3.5f || std::abs (x * v.z - z * v.x) / n > 1.3f || std::abs (p.y - robot.pos.y) > 1.8f;
        };

        for ( const auto& e : robot.enemies )
          if (Flat (e.pos, robot.pos) > (e.obj == robot.aim.obj ? 5.0f : 3.5f) || behind (e.pos))
            robot.skip [e.obj] = std::max (robot.skip [e.obj], now + 1.0);
      }

      if (there)
      {
        if (now - std::exchange (last, now) > 20.0)
        {
          begun = now;
          Say ("is among presses at work: on, without a fight");
        }

        if (now - begun < 90.0)
        {
          for ( const auto& e : robot.enemies )
            robot.skip [e.obj] = std::max (robot.skip [e.obj], now + 1.0);
        }
      }
    }
  }

  bool RestPlace (vec_s& to);

  // With the chip that heals by itself, and next to nothing else to heal with: out of the fight when it is low,
  //   to somewhere it has been before, and there it waits till its health is back.  (In the attack on the Resistance
  //     Camp it died again and again, three machines of level 27 to its 23, and nobody there sells anything)
  aim_s
  Rests (double now)
  {
    int hp = 0, most = 0;

    const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

    if (! runner.fair || boss.on || ring.on || robot.form != form_e::foot || robot.digital || Hacking () || robot.riding || now < robot.no_rest || player == 0 ||
          ! Peek (player + obj_hp, hp) || ! Peek (player + obj_hp + 4, most) || hp <= 0 || most <= 0 || now - robot.escort_at < 5.0)
    {
      robot.resting = false;
      return { };
    }

    const float share = static_cast <float> (hp) / static_cast <float> (most);

    float near_one = 1e9f;
    bool  big      = false;

    for ( const auto& e : robot.enemies )
    {
      near_one = std::min (near_one, Flat (e.pos, robot.pos));
      big      = big || SK_FAR_EntityRate_IsBoss (e.type);
    }

    if (robot.resting)
    {
      // (No better after a quarter of a minute: the chip does nothing here)
      const bool idle = now - robot.rest_at > 15.0 && share < robot.rest_from + 0.03f;
      const bool shot = share < robot.rest_from - 0.02f;

      if (share > 0.95f || near_one < 22.0f || idle || shot || now - robot.rest_at > 120.0)
      {
        robot.resting = false;

        if (idle || shot)
          robot.no_rest = now + (idle ? 300.0 : 10.0);

        Say (std::format ("has rested for {:.0f} s: {} of {} health{}", now - robot.rest_at, hp, most, shot ? ", and is shot at" : idle ? ", no better" : ""));
      }

      return { };
    }

    if (big || share > (robot.back_until > now ? 0.8f : SK_FAR_RobotGear_Healing () >= 3 ? 0.3f : 0.5f) || ! SK_FAR_RobotGear_HealsItself ())
    {
      robot.back_until = 0.0;
      return { };
    }

    if (near_one > 30.0f)
    {
      robot.resting    = true;
      robot.rest_at    = now;
      robot.rest_from  = share;
      robot.back_until = 0.0;

      Say (std::format ("has {} of {} health, and nobody is near: waits here till it is better", hp, most));
      return { };
    }

    if (now > robot.back_until)
    {
      //   (Three times, then it fights on)
      if (robot.back_until != 0.0 || robot.backs >= 3)
      {
        robot.backs      = robot.backs >= 3 ? 0 : robot.backs;
        robot.no_rest    = now + 25.0;
        robot.back_until = 0.0;
        return { };
      }

      if (! RestPlace (robot.back_to))
      {
        robot.no_rest = now + 25.0;
        return { };
      }

      robot.backs++;
      robot.back_until = now + 20.0;

      Say (std::format ("has {} of {} health and next to nothing to heal with: back to {}, {:.0f} m away, to rest", hp, most, Text (robot.back_to), Flat (robot.back_to, robot.pos)));
    }

    aim_s a;
    a.kind = aim_e::zone;
    a.id   = 0xE4000000u + static_cast <uint32_t> (robot.backs);
    a.pos  = robot.back_to;

    return Flat (a.pos, robot.pos) > 2.5f ? a : aim_s { };
  }

  int chose_at = 0;                        // Which of them it was (scenes status)

  aim_s
  Choose (double now)
  {
    Passes (now);

    const bool guards  = ! Sole ().empty () && now - robot.escort_at < 5.0;
    const auto nearest = [&](const std::vector <aim_s>& list, float reach, auto&& fits) -> const aim_s*
    {
      const aim_s* best = nullptr;
      float        dist = reach;

      for ( const auto& a : list )
      {
        // (Someone to look after: the one nearest to them first)
        const float d = Flat (a.pos, robot.pos), cost = guards && &list == &robot.enemies ? d * 0.3f + Flat (a.pos, robot.escort) * 0.7f : d;

        if (d < reach && cost < dist && fits (a))
        {
          best = &a;
          dist = cost;
        }
      }

      return best;
    };

    const auto there = [&](const aim_s& a)
    {
      const auto s = robot.skip.find (a.obj);

      if (s == robot.skip.end () || s->second < now)
        return true;

      // (Something hurts it now: the abandoned factory's boss has a shield till 9S cuts the power)
      if (const auto w = robot.whole.find (a.obj); w != robot.whole.end () && a.hp < w->second - w->second / 200)
      {
        Say (std::format ("something hurts the enemy at {} now: {} of {} health", Text (a.pos), a.hp, a.most));

        robot.skip.erase  (s);
        robot.whole.erase (w);
        return true;
      }

      return false;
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

      //   (One to be hacked: once it is near.  Until then the way to its marker, which knows ladders and leaps better: from
      //     the next roof, 44 m off, the robot looked for a way straight at it, and gave it up)
      if (a.hack && ! robot.goals.empty () && (Flat (a.pos, robot.pos) > 16.0f || std::abs (up) > 8.0f))
        return false;

      //   (The ordinary ones of level 27 have up to 6,900 health)
      //   (2B with the virus: past all of them once she is out of the Flooded City.  Where she lands there she can still
      //     fight, and running on, with seven of them behind her, was her end)
      if (((now < robot.field.pass && ! Clears (a.pos)) || (Ill () && robot.pos.z < 620.0f && runner.place.starts_with ("50_CD"))) && ! SK_FAR_EntityRate_IsBoss (a.type) && a.most < 12000 && ! a.hack)
        return false;

      //   (On the wrecks in the Flooded City's sea: past those that are not right beside it.  It turned round for the ones
      //     over the water, and went into it six times)
      if (runner.unaided && ! flying && AtSea (robot.pos) && robot.pos.x > 412.0f && robot.pos.x < 505.0f && Flat (a.pos, robot.pos) > 6.0f)
        return false;

      if (now - robot.race_at < 1.0)
        return false;

      if (now - robot.escort_at < 2.0 && Flat (a.pos, robot.escort) > 28.0f && (Flat (a.pos, robot.pos) > 8.0f || Flat (robot.pos, robot.escort) > 35.0f))
        return false;

      //   (Here for a side quest, and far from its places: past those that are not in the way.  9S took eight minutes for the
      //     300 m to the one who gives it, and 2B used nine recovery items on the way to its second part)
      //   (Nor the giants that walk about there, with 214,000 health: 40 s took 5 % of it, and it came back for more.
      //     They are nobody's but the one's whose place is right there)
      if (! Sole ().empty () && ! flying && ! boss.on && ! a.hack && a.most > 60000 && ! SK_FAR_EntityRate_IsBoss (a.type) &&
            std::none_of (robot.errands.begin (), robot.errands.end (), [&](const errand_s& e) { return Asked (e.quest) && Flat (e.pos, a.pos) < 40.0f + e.radius; }))
        return false;

      if (! Sole ().empty () && ! flying && ! boss.on && ! a.hack && Flat (a.pos, robot.pos) > (a.id == robot.aim.id ? 18.0f : 12.0f) &&
            std::none_of (robot.errands.begin (), robot.errands.end (), [](const errand_s& e) { return Asked (e.quest) && Flat (e.pos, robot.pos) < 50.0f; }))
        return false;

      if (runner.unaided && ! flying && Clears (a.pos))
        return there (a);

      if (! there (a) || ! (flying ? std::abs (up) < 40.0f : (up > -8.0f && up < 20.0f)))
        return false;

      // (Well above and floors in between: not to be shot at from here.  Below the abandoned factory each leap
      //   brought one 23 m up within those 20 m, and the robot turned round for it every second)
      //   (Here for a side quest: not from a good deal lower either.  On the way up the City Ruins' tower 9S turned round for one
      //     on the next floor whenever it was less than 8 m, and fell off the slope)
      return flying || ! runner.unaided || up < (! Sole ().empty () && a.id != robot.aim.id ? 5.0f : 8.0f) || ! Ray ({ robot.pos.x, robot.pos.y + 1.3f, robot.pos.z }, { a.pos.x, a.pos.y + 0.8f, a.pos.z });
    };

    // (In a race: to its end and nowhere else.  18 m short of it, 3 s ahead, it began to look round there)
    if (robot.raced > 0.5f && now - robot.race_at < 1.0 && now - robot.racer_at < 1.0)
    {
      for ( const auto& e : robot.errands )
        if ((e.id & 0xFFFFFF00) == 0x300A000)
          return chose_at = 46, aim_s { .kind = aim_e::quest, .id = e.id, .pos = e.pos };
    }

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
            return chose_at = 1, a;
        }

        if (h == nullptr)
          h = nearest (robot.enemies, 80.0f, helper);

        if (h != nullptr)
          return chose_at = 2, *h;
      }

      if (const aim_s* b = nearest (robot.enemies, 1e9f, [&](const aim_s& a) { return a.type == boss.id && there (a); }); b != nullptr)
        return chose_at = 3, *b;
    }

    // Back to its own body: the chips it wore are there, and it heals.  In a fight when it could do with that
    if (runner.fair && robot.body.kind != aim_e::none && robot.form == form_e::foot && fresh (robot.body))
    {
      int hp = 1, most = 1;

      if (const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()); player != 0 && Peek (player + obj_hp, hp) && Peek (player + obj_hp + 4, most) &&
            (robot.enemies.empty () || hp * 2 < most || robot.aim.id == robot.body.id) && Flat (robot.body.pos, robot.pos) < 80.0f &&
            // (On the bridge 52 m above the castle's gate, 976 m of way: from its foot it tried the leap up to it for ten minutes)
            std::abs (robot.body.pos.y - robot.pos.y) < 20.0f)
        return chose_at = 4, robot.body;
    }

    if (const aim_s back = Ill () ? aim_s { } : Rests (now); back.kind != aim_e::none)
      return chose_at = 29, back;

    // It died with nothing left to heal with, and has the money: to a trader first, past whoever is there.  (Out of
    //   the attacked Resistance Camp stands a machine with 23,525 health, 20 of whose blows it can't take: it went back
    //     to it each time with an empty bag, and 60,000 G)
    //   (Or with little, and a boss in sight that has not begun: Eve stood 60 m below the City Ruins, and it had nine of them
    //     and 55,000 G)
    const bool died  = runner.bares > 0 && SK_FAR_RobotGear_Healing () < 2 && SK_FAR_RobotGear_Money () >= 3000,
               waits = SK_FAR_RobotGear_Healing () < 14 && SK_FAR_RobotGear_Money () >= 20000 && ! robot.enemies.empty () &&
                         std::all_of (robot.enemies.begin (), robot.enemies.end (), [](const auto& e) { return SK_FAR_EntityRate_IsBoss (e.type) && Flat (e.pos, robot.pos) > 45.0f; });

    if (runner.fair && ! boss.on && robot.form == form_e::foot && (died || waits))
    {
      if (const aim_s errand = Errand (now); errand.kind != aim_e::none && robot.errand.quest == errand_s::items)
      {
        robot.field.pass = std::max (robot.field.pass, now + 2.0);
        return chose_at = 30, errand;
      }
    }

    // Unaided: to a partner who waits for the player, past the boss.  (Not past the small ones around
    //   the player: up on Engels, the walkway stays closed until they are gone)
    if (runner.unaided && robot.fallen.kind != aim_e::none && ! robot.lies && fresh (robot.fallen))
    {
      if (const aim_s* e = nearest (robot.enemies, 25.0f, [&](const aim_s& a) { return fights (a) && ! SK_FAR_EntityRate_IsBoss (a.type); }); e != nullptr)
        return chose_at = 5, *e;

      return chose_at = 6, robot.fallen;
    }

    // The desert's boss, nine spheres on a string: 30 m up only the Pod gets at them, for a thousand health a minute of
    //   a hundred thousand.  Down on the ground, the blade takes 8000 in 20 seconds: at the nearest low one that has any
    //     left, as nothing gets through the shield of an empty one
    if (runner.unaided && ! flying)
    {
      const aim_s* low  = nullptr;
      float        most = 1e9f;

      for ( const auto& a : robot.enemies )
      {
        if (int state = 0; a.type == 0x28801 && Peek (a.obj + obj_state, state))
        {
          if (auto& s = spheres [a.id]; s.first != state || now < s.second)
            s = { state, now };
        }

        if (a.type != 0x28801 || a.hp < 2 || a.pos.y - robot.pos.y > 7.0f || Flat (a.pos, robot.pos) > 60.0f)
          continue;

        const float cost = Flat (a.pos, robot.pos) + std::max (0.0f, a.pos.y - robot.pos.y - 3.0f) * 3.0f - (robot.aim.kind == aim_e::enemy && robot.aim.id == a.id ? 10.0f : 0.0f);

        if (cost < most)
        {
          low  = &a;
          most = cost;
        }
      }

      if (low != nullptr)
        return chose_at = 33, *low;
    }

    // One to be hacked, before those around it
    if (runner.unaided && ! flying)
    {
      if (const aim_s* e = nearest (robot.enemies, 30.0f, [&](const aim_s& a) { return a.hack && fights (a); }); e != nullptr)
        return chose_at = 32, *e;
    }

    // The tank outside the abandoned factory, before those around it: more of them come as long as it is there.  (Three times it
    //   fought those for six minutes, until it had nothing left to heal with, and the tank had lost 700 of its 17,000)
    if (runner.unaided && ! flying)
    {
      if (const aim_s* e = nearest (robot.enemies, 60.0f, [&](const aim_s& a) { return a.type == 0x20110 && fights (a); }); e != nullptr)
        return chose_at = 35, *e;
    }

    // The one the lock-on holds; else the nearest, but the one it fights already while no other is 3 m
    //   nearer.  (The nearest of a few about as near changed every half second, and the camera with it)
    if (const uint32_t locked = LockedOn (); locked != 0)
    {
      for ( const auto& a : robot.enemies )
      {
        if (a.id == locked && fights (a) && Flat (a.pos, robot.pos) < 45.0f)
          return chose_at = 7, a;
      }
    }

    //   On foot, one over 3 m higher or lower counts as 20 m further: only the Pod gets there, and from
    //     above it shoots level.  (In the opera boss's fight, the robot went for the androids up on the
    //       balconies, one after the other, and left the boss and those on the floor alone)
    {
      const auto cost = [&](const aim_s& a) { return Flat (a.pos, robot.pos) + (flying || std::abs (a.pos.y - robot.pos.y) < 3.0f ? 0.0f : 20.0f); };
      const auto near_enough = [&](const aim_s& a) { return fights (a) && Flat (a.pos, robot.pos) < (flying ? 100.0f : now < robot.seek_until || Clears (a.pos) ? 90.0f : 45.0f); };

      const aim_s* best = nullptr;

      for ( const auto& a : robot.enemies )
      {
        if (near_enough (a) && (best == nullptr || cost (a) < cost (*best)))
          best = &a;
      }

      for ( const auto& a : robot.enemies )
      {
        if (best != nullptr && robot.aim.kind == aim_e::enemy && a.id == robot.aim.id && near_enough (a) && cost (a) < cost (*best) + 3.0f)
          return chose_at = 8, a;
      }

      if (best != nullptr)
        return chose_at = 9, *best;
    }

    // A boss in battle, wherever it sits: the story waits for it, not for a marker.  (The prologue's
    //   boss, phase 3: em1100's own place 68 m down and 71 m off; the robot went for the marker outside
    //     the fight's ring instead and was put there 507 times.  In boss mode it fought it, and through)
    //   Unaided: of two arms, the one that is down (the factory's second boss: one saws, the other hangs
    //     42 m up)
    if (runner.unaided && ! boss.on && robot.form == form_e::foot)
    {
      const aim_s* best = nullptr;
      float        most = 1e9f;

      for ( const auto& a : robot.enemies )
      {
        if (! there (a) || ! SK_FAR_EntityRate_IsBoss (a.type) || Flat (a.pos, robot.pos) > 150.0f)
          continue;

        // (Eve, 60 m down in the City Ruins' hole: the marker shows the way there.  It stood at the edge for two minutes)
        //   (25401 when 9S fights Eve)
        if ((a.type | 1) == 0x25401 && ! robot.goals.empty () && Flat (a.pos, robot.pos) > 45.0f)
          continue;

        const vec_s at   = AimPoint (a);
        const float cost = Flat (at, robot.pos) + std::abs (at.y - robot.pos.y) * 2.0f - (robot.aim.kind == aim_e::enemy && robot.aim.id == a.id ? 15.0f : 0.0f);

        if (cost < most)
        {
          best = &a;
          most = cost;
        }
      }

      if (best != nullptr)
        return chose_at = 10, *best;
    }

    if (! boss.on)
    {
      if (const aim_s* b = nearest (robot.enemies, 150.0f, [&](const aim_s& a) { return there (a) && SK_FAR_EntityRate_IsBoss (a.type) && ! (runner.unaided && (a.type | 1) == 0x25401 && ! robot.goals.empty () && Flat (a.pos, robot.pos) > 45.0f); });
            b != nullptr)
        return chose_at = 11, *b;
    }

    // What lies within a few steps of the way, for its health: gone when it has it, or 8 s are up
    //   (Not with someone to look after)
    if (runner.fair && robot.form == form_e::foot && ! boss.on && ! Ill () && now - robot.escort_at > 5.0 && now - robot.race_at > 1.0)
    {
      // (In the middle of an asked quest's place: what lies there, whatever kept it from it before.  The music box in the
      //   Amusement Park's closed alley: from outside it had given it up, and then it stood 3 m from it)
      if (! Sole ().empty () && robot.errand.quest != 0 && ! robot.errand.person && robot.errand.mark != 0 && Flat (robot.pos, robot.errand.mid) < 4.0f && std::abs (robot.pos.y - robot.errand.mid.y) < 2.0f)
      {
        for ( const auto& a : robot.items )
        {
          if (a.type == 0x70000 && Flat (a.pos, robot.errand.mid) < 9.0f && std::abs (a.pos.y - robot.pos.y) < 1.5f && robot.items_again.insert (a.id).second)
          {
            robot.items_done.erase (a.id);
            robot.item_times.erase (a.id);
          }
        }
      }

      if (robot.item != 0)
      {
        const bool on = robot.aim.id == robot.item;

        // (Three times at the most.  Above the City Ruins' hole it went for Eve and for one it did not get in turns, for minutes)
        if (! on)
        {
          robot.item_at = now;

          if (++robot.item_times [robot.item] > 3)
            robot.items_done.insert (robot.item);
        }

        // (A fight led it away from one: not done with, only later)
        bool later = false;

        for ( const auto& a : robot.items )
        {
          later |= a.id == robot.item && ! on;

          // (An item can fall through the ground)
          if (a.id == robot.item && ! robot.items_done.contains (a.id) && now - robot.item_at < (robot.errand.radius > 0.0f ? 30.0 : 8.0) && Flat (a.pos, robot.pos) < (robot.errand.radius > 0.0f ? 45.0f : 20.0f) && std::abs (a.pos.y - robot.pos.y) < 6.0f &&
                ! (on && way.state == way_s::found && (! way.whole || way.path.size () > (robot.errand.radius > 0.0f ? 100 : 30))))
            return chose_at = 12, a;
        }

        if (! later)
          robot.items_done.insert (robot.item);

        robot.item = 0;
      }

      // (What enemies drop, a dozen pieces a fight, only when it runs out of things to heal with)
      const int  heals = SK_FAR_DebugTools_ItemCount (0) + SK_FAR_DebugTools_ItemCount (1) + SK_FAR_DebugTools_ItemCount (2) + SK_FAR_DebugTools_ItemCount (3);
      const auto wants = [&](const aim_s& a)
      {
        // (Or a side quest asks for it)
        const bool asked = robot.errand.radius > 0.0f && Flat (a.pos, robot.errand.mid) < robot.errand.radius + 15.0f;

        if (std::abs (a.pos.y - robot.pos.y) >= (asked ? 5.0f : 2.5f) || robot.items_done.contains (a.id) || (heals >= 6 && a.type == 0x70001 && ! asked))
          return false;

        // (Not what lies in a shut chest, before it was at that)
        return a.type == chest_id || std::none_of (robot.items.begin (), robot.items.end (), [&](const aim_s& c)
          { return c.type == chest_id && ! robot.items_done.contains (c.id) && Flat (c.pos, a.pos) < 1.0f && std::abs (c.pos.y - a.pos.y) < 1.5f; });
      };

      if (const aim_s* i = nearest (robot.items, robot.errand.radius > 0.0f ? 40.0f : 15.0f, wants); i != nullptr)
      {
        robot.item    = i->id;
        robot.item_at = now;
        return chose_at = 13, *i;
      }
    }

    // (Up a floor with the lift it was at: past that.  In the machines' unit in the forest it leapt back down to it, and went up
    //   once more, three times)
    if ((robot.look_at.id & 0xFF000000) == 0xE3000000 && robot.look_up && robot.pos.y > robot.look_at.pos.y + 10.0f)
      robot.look_until = 0.0;

    // Unaided, no way found: somewhere else first
    if (now < robot.look_until && robot.look_at.kind != aim_e::none)
    {
      // (Beside a crate: against it, until its button shows)
      if ((robot.look_at.id & 0xFF000000) == 0xE2000000)
      {
        //   (Nearer than 1.2 m it does not go to a zone.  Behind the crate in the City Ruins it stood 1.18 m off)
        if (robot.beside.y != 0.0f && Flat (robot.look_at.pos, robot.pos) < 1.4f && std::abs (robot.look_at.pos.y - robot.pos.y) < 1.0f)
        {
          robot.against    = std::exchange (robot.beside, { });
          robot.look_until = now + 5.0;
        }

        return chose_at = 14, robot.look_at;
      }

      // (At a lift: until it goes, or its time is up)
      if ((robot.look_at.id & 0xFF000000) == 0xE3000000)
        return chose_at = 14, robot.look_at;

      if (fresh (robot.look_at) && Flat (robot.look_at.pos, robot.pos) > 1.5f)
        return chose_at = 15, robot.look_at;

      robot.look_until = 0.0;
    }

    if (const aim_s point = AccessPoint (now); point.kind != aim_e::none)
      return chose_at = 16, point;

    if (now >= robot.look_until && FindGate (now))
      return chose_at = 14, robot.look_at;

    if (const aim_s errand = Errand (now); errand.kind != aim_e::none)
    {
      // (Someone who is being attacked does not talk.  In the Flooded City's ruins a machine with 214,000 health stood next to
      //   the couple, and 2B pressed the button in front of them for five minutes)
      if (! Sole ().empty () && robot.errand.person && Asked (robot.errand.quest) && Flat (robot.errand.mid, robot.pos) < 30.0f)
      {
        // (Also one it had left alone for long, somewhere else: it has come after it to them since)
        for ( const aim_s& e : robot.enemies )
        {
          if (Flat (e.pos, robot.errand.mid) < 15.0f && std::abs (e.pos.y - robot.errand.mid.y) < 6.0f)
          {
            if (const auto s = robot.skip.find (e.obj); s != robot.skip.end () && s->second > now + 100.0)
              robot.skip.erase (s);
          }
        }

        if (const aim_s* e = nearest (robot.enemies, 40.0f, [&](const aim_s& a) { return Flat (a.pos, robot.errand.mid) < 15.0f && std::abs (a.pos.y - robot.errand.mid.y) < 6.0f && there (a); }); e != nullptr)
          return chose_at = 47, *e;
      }

      if (const aim_s ride = CampRide (now, errand.pos); ride.kind != aim_e::none)
        return chose_at = 48, ride;

      return chose_at = 17, errand;
    }

    // (Here for a side quest, and none of its places to go to now)
    if (! Sole ().empty () && robot.goals.empty ())
    {
      if (const aim_s other = Elsewhere (now); other.kind != aim_e::none)
      {
        if (const aim_s ride = CampRide (now, other.pos); ride.kind != aim_e::none)
          return chose_at = 48, ride;

        return chose_at = 45, other;
      }

      return chose_at = 44, aim_s { };
    }

    // The newest marker first (shown within 5 s of each other: the nearest of them), the story's latest
    //   step.  (Over the City Ruins' rooftops three at once: put on the newest, the robot went back to
    //     the oldest, nearer, then was put up and down between them until the quiet time ran out)
    for ( const auto& g : robot.goals )
      robot.seen.try_emplace (g.id, now);

    // (Two shown at once, one floor up and one floor down, and the way to each leads past the other: to and fro between
    //   them.  On to the one it chose, until it is there or finds no way)
    static uint32_t last_goal = 0;

    const auto newest = [&](auto&& fits) -> const aim_s*
    {
      const aim_s* best = nullptr;
      double       when = 0.0;
      float        dist = 0.0f;

      for ( const auto& g : robot.goals )
      {
        if (! fits (g))
          continue;

        const double s = robot.seen [g.id];
        const float  d = Flat (g.pos, robot.pos) - (g.id == last_goal ? (runner.unaided ? 1000.0f : 12.0f) : 0.0f);

        if (best == nullptr || s > when + 5.0 || (s >= when - 5.0 && d < dist))
        {
          best = &g;
          when = std::max (when, s);
          dist = d;
        }
      }

      return best;
    };

    // (A marker it stood at with nothing happening after one it has not been to: two at once on the way
    //   to Pascal's village, and the robot went back to the one where it began)
    if (runner.unaided && robot.again != 0)
    {
      if (const auto t = robot.tried.find ({ aim_e::goal, robot.again }); t == robot.tried.end () || t->second < now)
      {
        robot.reached.erase (robot.again);
        robot.again = 0;
      }
    }

    // (Someone with more to say first: the marker is somewhere else by then)
    if (! robot.more.empty ())
      if (const aim_s* p = nearest (robot.people, 15.0f, [&](const aim_s& a) { const auto it = robot.more.find (a.id); return it != robot.more.end () && now - it->second > 0.5; }); p != nullptr)
        return chose_at = 34, *p;

    const aim_s* goal    = newest ([&](const aim_s& a) { return fresh (a) && ! robot.reached.contains (a.id); });

    // (Several to be hacked, in any order: on to the one it is on its way to.  Between two of them in the City Ruins, neither
    //   with a whole way to it, it went to and fro)
    if (goal != nullptr && runner.unaided && robot.goals.size () > 1 && HacksLeft ())
    {
      static uint32_t kept = 0;

      if (const auto g = std::find_if (robot.goals.begin (), robot.goals.end (), [&](const aim_s& a) { return a.id == kept && fresh (a) && ! robot.reached.contains (a.id); }); g != robot.goals.end ())
        goal = &*g;

      kept = goal->id;
    }

    // (Unaided, one of two it stood at twice already, the other out of reach for now: what the scene waits
    //   for around here, not back there again.  From the Amusement Park's theatre to its gate)
    if (goal == nullptr)
      goal = newest ([&](const aim_s& a) { return fresh (a) && ! (runner.unaided && robot.goals.size () > 1 && robot.visits.contains (a.id) && robot.visits [a.id] > 1); });

    // (Held to a line, the marker far above: by what the story waits for next, not by that.  Below the abandoned
    //   factory it hangs 260 m up; from the upper belt the way that got it nearest led back down over the presses)
    const bool climbs = runner.unaided && goal != nullptr && goal->pos.y - robot.pos.y > 60.0f && robot.form == form_e::foot && now - robot.held_at < 20.0;

    // (One it has left behind, or been in: it stays OUTSIDE for the script after that.  Or one right where the part
    //   began, further from the marker than it stands)
    const auto behind = [&](const aim_s& a)
    {
      const auto left = [&](const vec_s& p) { return Flat (p, goal->pos) + 2.0f * std::abs (goal->pos.y - p.y); };

      const auto l = robot.by_zone.find (a.id);

      //   (In it by its size)
      return climbs && l != robot.by_zone.end () && (l->second.least < std::clamp (a.inner + 0.3f, 1.5f, 4.0f) || Flat (a.pos, robot.pos) > l->second.least + 40.0f ||
               (l->second.first < 45.0f && left (a.pos) > left (robot.pos) + 5.0f));
    };

    if (climbs)
    {
      const auto next = [&](const aim_s& a) { return a.story && fresh (a) && ! behind (a) && std::abs (a.pos.y - robot.pos.y) < 45.0f; };

      if (const aim_s* z = nearest (robot.zones, 200.0f, next); z != nullptr)
        return chose_at = 18, *z;
    }

    // (For three minutes: what it could not get past then may be open by now, or it stands somewhere else)
    if (runner.unaided && robot.blocked != 0 && now - robot.blocked_at > 180.0 && now - robot.fought > 3.0)
    {
      Say ("tries the way to the marker once more, after three minutes");
      robot.blocked = 0;
    }

    const bool   blocked = goal != nullptr && goal->id == robot.blocked;

    // (Whichever marker is the newest: the one by the units, as long as it stands near it)
    for ( const auto& g : robot.goals )
    {
      if (const aim_s unit = FlightUnit (now, g); unit.kind != aim_e::none)
        return chose_at = 19, unit;
    }

    if (goal != nullptr)
    {
      if (const aim_s weak = WeakPoint (now, *goal); weak.kind != aim_e::none)
        return chose_at = 31, weak;
    }

    // The marker is on an enemy whose own place is deep below the ground, or high up
    for ( const auto& e : robot.enemies )
    {
      // (Not one to be hacked while it is far off: its marker's way leads there)
      if (goal != nullptr && there (e) && Flat (e.pos, goal->pos) < 15.0f && ! (goal->id == 0x38769FC0 && now < robot.field.pass) && ! (e.hack && (Flat (e.pos, robot.pos) > 16.0f || std::abs (e.pos.y - robot.pos.y) > 8.0f)))
      {
        aim_s big = e;
        big.pos.y = goal->pos.y;
        big.big   = true;
        return chose_at = 20, big;
      }
    }

    // A zone or someone it went for after the marker, where nothing happened: on to them until it gets there
    //   or is put there, not back to the marker once its 12 s are up.  (The Amusement Park's stage zone,
    //     38 m above the marker: back and forth every 18 s until the quiet time ran out.  The Bunker's
    //       commander, whose talk takes the story on: three tries at 60 FPS, none at 120)
    if (goal != nullptr && ! blocked && (robot.aim.kind == aim_e::zone || robot.aim.kind == aim_e::person) &&
          robot.reached.contains (goal->id))
    {
      const auto& list = robot.aim.kind == aim_e::zone ? robot.zones : robot.people;

      if (const aim_s* z = nearest (list, 1000.0f, [&](const aim_s& a) { return a.id == robot.aim.id && fresh (a); }); z != nullptr)
        return chose_at = 21, *z;
    }

    // (Such a marker, or right beside it: those lying there are asked.  A2 stood by Devola and Popola)
    if (goal != nullptr && goal->id == robot.buried && Flat (goal->pos, robot.pos) < 40.0f)
    {
      // (The door behind them opened: through it before it shuts, not back down to them)
      //   (To the middle: it is a lift, which waits for that)
      if (now < robot.through_until && fresh (robot.through) && Flat (robot.through.pos, robot.pos) > 0.5f)
        return chose_at = 38, robot.through;

      if (const aim_s* p = nearest (robot.people, 45.0f, [&](const aim_s& a) { return fresh (a) && Flat (a.pos, goal->pos) < 10.0f && std::abs (a.pos.y - goal->pos.y) < 5.0f; }); p != nullptr)
        return chose_at = 40, *p;

      if (const aim_s* g = nearest (robot.gates, 45.0f, fresh); g != nullptr)
      {
        robot.gate         = g->id;
        robot.through      = { aim_e::zone, 0, g->local };
        return chose_at = 37, *g;
      }
    }

    // (A shut door beside its way through the machines' tower: no way leads through it as long as it is shut, and the robot went
    //   back and around, over and over)
    if (goal != nullptr && Tower () && goal->id != robot.buried && Flat (goal->pos, robot.pos) > 10.0f)
    {
      if (now < robot.through_until && fresh (robot.through) && Flat (robot.through.pos, robot.pos) > 2.0f)
        return chose_at = 38, robot.through;

      if (const aim_s* g = nearest (robot.gates, 14.0f, [&](const aim_s& a) { return fresh (a) && std::abs (a.pos.y - robot.pos.y) < 3.0f; }); g != nullptr)
      {
        robot.gate         = g->id;
        robot.through      = { aim_e::zone, 0, g->local };
        return chose_at = 37, *g;
      }
    }

    if (goal != nullptr && ! blocked)
    {
      last_goal = goal->id;
      return chose_at = 22, *goal;
    }

    // At the marker and nothing happens, or it can not get there: what else does the scene wait for
    //   around here?  (Blocked: 50 m.  In the Desert temple at 120 FPS the robot stood 36 m from the
    //     resident whose talk opens the way, at 60 FPS 28 m, and was put past them at 35 m)
    //   (Unaided 170 m: stuck at the Amusement Park's gate, what opens the way is by the roller coaster)
    const float around = blocked ? (runner.unaided ? 170.0f : 50.0f) : 80.0f;

    // (Blocked for 40 s: no one more to talk to first.  The Bunker's command room has some 15 operators
    //   with talk of their own, and the robot went round them until nothing had happened for 90 s)
    const bool  asked  = blocked && now - robot.blocked_at > 40.0;

    // (In the tower's lift shaft: out by its doors, or up with the lift from below.  The robot had gone back in through the
    //   upper one, fell down the shaft, and looked for a way up from between the lower doors for twenty minutes.  The lift
    //     stops 4.5 m below the upper door, with steps up to it)
    if (InShaft ())
    {
      if (now < robot.through_until && fresh (robot.through) && Flat (robot.through.pos, robot.pos) > 0.5f)
        return chose_at = 38, robot.through;

      if (const aim_s* g = nearest (robot.gates, 14.0f, fresh); g != nullptr)
      {
        robot.gate         = g->id;
        robot.through      = { aim_e::zone, 0, g->local };
        return chose_at = 37, *g;
      }
    }

    // The one it is after already, wherever they walk
    if (robot.aim.kind == aim_e::person || robot.aim.kind == aim_e::zone)
    {
      const auto same = [&](const aim_s& a) { return a.id == robot.aim.id && fresh (a); };

      //   (Unless one the story waits for has come up a good deal nearer.  After the attack on the Resistance Camp
      //     it was on its way to one 680 m off, and the one that counted lay 380 m the other way)
      if (const aim_s* s = robot.aim.kind == aim_e::person ? (asked ? nullptr : nearest (robot.people, around, same))
                                                            : nearest (robot.zones, robot.aim.story && ! blocked ? 1000.0f : around, same); s != nullptr)
      {
        const float left = Flat (s->pos, robot.pos);

        if (! runner.unaided || blocked || robot.aim.kind != aim_e::zone || ! s->story || left < 150.0f ||
              nearest (robot.zones, left - 100.0f, [&](const aim_s& a) { return (a.next || a.story) && fresh (a); }) == nullptr)
          return chose_at = 23, *s;
      }
    }

    // No marker shows the way in the machines' tower: the enemies the story waits for stand further on
    if (goal == nullptr && Tower ())
    {
      if (const aim_s* e = nearest (robot.enemies, 130.0f, [&](const aim_s& a) { return there (a) && std::abs (a.pos.y - robot.pos.y) < 40.0f; }); e != nullptr)
        return chose_at = 36, *e;

      if (robot.last_there)
      {
        if (const aim_s* z = nearest (robot.zones, 200.0f, [&](const aim_s& a) { return Flat (a.pos, robot.last_one) < 0.5f && fresh (a); }); z != nullptr)
          return chose_at = 39, *z;
      }

      if (now < robot.through_until && fresh (robot.through) && Flat (robot.through.pos, robot.pos) > 2.0f)
        return chose_at = 38, robot.through;

      if (const aim_s* b = nearest (robot.books, 90.0f, fresh); b != nullptr)
        return chose_at = 41, *b;

      // (The tower's own elevator before any other)
      const aim_s* lift = nearest (robot.gates, 130.0f, [&](const aim_s& a) { return a.big && fresh (a); });

      if (const aim_s* g = lift != nullptr ? lift : nearest (robot.gates, 130.0f, fresh); g != nullptr)
      {
        robot.gate         = g->id;
        robot.through      = { aim_e::zone, 0, g->local };
        return chose_at = 37, *g;
      }

      // (Its halls are long: the next place 9S is to walk to, once he can walk again, was 106 m off)
      if (const aim_s* z = nearest (robot.zones, 250.0f, [&](const aim_s& a) { return fresh (a) && std::abs (a.pos.y - robot.pos.y) < 20.0f; }); z != nullptr)
        return chose_at = 42, *z;
    }

    // At the marker and nothing happens: a zone the marker's own script waits for the player in is on
    //   the way the story takes, and the robot may have been put past it (the prologue factory's was 89 m
    //     back from the marker, and 45 m down); others nearby.  (Not on the way there: zones of the same
    //       script 55 to 120 m off, each put to, kept it from the marker that took the story on)
    if (const aim_s* z = blocked ? nullptr : nearest (robot.zones, 1000.0f, [&](const aim_s& a) { return a.next && fresh (a); }); z != nullptr)
      return chose_at = 24, *z;

    if (const aim_s* z = blocked ? nullptr : nearest (robot.zones, 1000.0f, [&](const aim_s& a) { return a.story && fresh (a); }); z != nullptr)
      return chose_at = 25, *z;

    // (Nearby: on its own floor as well.  In the Bunker, a zone 29 m off by the map was 84 m up, round
    //   the ring, and the quiet time ran out before the robot gave up on it)
    const auto level = [&](const aim_s& a) { return fresh (a) && ! behind (a) && std::abs (a.pos.y - robot.pos.y) < 15.0f; };

    if (const aim_s* z = nearest (robot.zones, around, level); z != nullptr)
      return chose_at = 26, *z;

    if (const aim_s* p = asked ? nullptr : nearest (robot.people, around, level); p != nullptr)
      return chose_at = 27, *p;

    if (! blocked)
      return { };

    // Someone it has not got to yet: they may have to be asked first
    for ( const auto& p : robot.people )
    {
      const auto f = robot.failed.find ({ p.kind, p.id });

      if (! asked && f != robot.failed.end () && f->second < 3 && Flat (p.pos, robot.pos) < around && std::abs (p.pos.y - robot.pos.y) < 15.0f)
        return { };
    }

    // (Not right after a zone or a fight: what it starts comes first, and the next wave.  The prologue's
    //   third area: its zone sends the enemies the next marker waits for, wave after wave up to 5 s apart,
    //     and the robot was put 350 m past them half a second after it got in, then after the first)
    if (now - robot.zoned < 8.0 || now - robot.fought < 8.0)
      return { };

    robot.put     = goal->id;
    robot.blocked = 0;

    return chose_at = 28, *goal;
  }

  // Unaided: the ways it has walked, from one run to the next (logs\far_robot_ways.tsv).  A player knows the
  //   way back; the way search sees only the ground that is loaded around it: from the castle by Pascal's
  //     village the sewer to the City Ruins was 250 m off, and it went back up the wall
  struct step_s
  {
    enum kind_e { one_way, both, ladder, ride };

    int   to   = -1;
    float cost = 0.0f;
    int   kind = one_way;
  };

  struct crumb_s { vec_s pos; std::vector <step_s> next; };

  struct crumbs_s
  {
    std::vector <crumb_s>                    all;
    std::unordered_map <uint64_t, int>       cells;
    std::map <std::pair <int, int>, double>  shut;       // what it could not walk again, until when

    bool   read     = false;
    bool   tower    = false;                             // the ways inside the machines' tower

    // Where it is
    int    last     = -1;
    double last_at  = 0.0;
    vec_s  was;
    bool   climbed  = false, rode = false;

    // The way it is on
    bool               on       = false;
    vec_s              goal;
    std::vector <int>  path;
    size_t             at       = 0, leg = 0;
    vec_s              asked;                            // looked for one to there ...
    std::unordered_map <int, double>        gone;        // places without any ground now, until when
    std::map <std::pair <int, int>, double> detours;     // much longer than the straight way, to there: since when
    double             asked_at = 0.0, part_at = 0.0, off_until = 0.0, fail_at = 0.0;
    int                fails    = 0;
    vec_s              ended;                            // such a way ended well short of there: closer the next time ...
    double             ended_until = 0.0;                //   and until when
  };

  // (Never freed, like the ground: 240,000 places, and the game took a minute longer to close)
  crumbs_s& crumbs = *new crumbs_s;

  // A place it has been to before, 25 to 90 m off and 35 m from every enemy
  bool
  RestPlace (vec_s& to)
  {
    float gain = 0.0f;

    for ( const auto& c : crumbs.all )
    {
      const float d = Flat (c.pos, robot.pos);

      if (d < 25.0f || d > 90.0f || std::abs (c.pos.y - robot.pos.y) > 6.0f)
        continue;

      float off = 60.0f;

      for ( const auto& e : robot.enemies )
        off = std::min (off, Flat (e.pos, c.pos));

      if (off > 35.0f && off - d * 0.5f > gain)
      {
        gain = off - d * 0.5f;
        to   = c.pos;
      }
    }

    return gain > 0.0f;
  }

  // Where to shoot from at one that flies around a place: somewhere it has been, a little lower than the marker, that sees much of the
  //   circle it flies.  (Under the upper deck of Pascal's village it saw next to nothing of it)
  bool
  StandPlace (vec_s& to)
  {
    float best = 1e9f;

    for ( const auto& c : crumbs.all )
    {
      const float off = Flat (c.pos, robot.fight_for);

      if (off > 38.0f || c.pos.y > robot.fight_for.y || c.pos.y < robot.fight_for.y - 11.0f ||
            std::any_of (robot.no_stands.begin (), robot.no_stands.end (), [&](const vec_s& p) { return Flat (p, c.pos) < 7.0f && std::abs (p.y - c.pos.y) < 3.0f; }))
        continue;

      int hidden = 0;

      for ( int i = 0 ; i < 8 ; ++i )
      {
        const float a = static_cast <float> (i) * 0.7854f;
        hidden += Ray ({ c.pos.x, c.pos.y + 1.6f, c.pos.z }, { robot.fight_for.x + std::sin (a) * 22.0f, robot.fight_for.y, robot.fight_for.z + std::cos (a) * 22.0f }) ? 1 : 0;
      }

      if (const float cost = off * 0.3f + Flat (c.pos, robot.pos) * 0.2f + std::abs (c.pos.y - robot.pos.y) * 0.5f + static_cast <float> (hidden) * 6.0f; cost < best)
      {
        best = cost;
        to   = c.pos;
      }
    }

    return best < 1e9f;
  }

  // Where to shoot from at one on a ledge nobody gets up to: a place it has walked past, below, with nothing in between
  bool
  PerchPlace (const vec_s& at, vec_s& to, float body = 1.5f)
  {
    float best = 1e9f;

    for ( const auto& c : crumbs.all )
    {
      const float off  = Flat (c.pos, at),
                  cost = std::abs (off - 14.0f) + Flat (c.pos, robot.pos) * 0.7f;

      if (off < 8.0f || off > 26.0f || cost >= best || std::abs (c.pos.y - robot.pos.y) > 3.0f ||
            std::any_of (robot.no_stands.begin (), robot.no_stands.end (), [&](const vec_s& p) { return Flat (p, c.pos) < 7.0f && std::abs (p.y - c.pos.y) < 3.0f; }))
        continue;

      const vec_s eye { c.pos.x, c.pos.y + 1.6f, c.pos.z }, them { at.x, at.y + 0.8f, at.z };

      if (vec_s hit; ! Ray (eye, them, &hit) || std::hypot (hit.x - them.x, hit.y - them.y, hit.z - them.z) < body)
      {
        best = cost;
        to   = c.pos;
      }
    }

    return best < 1e9f;
  }

  std::filesystem::path
  WaysFile (void)
  {
    return std::filesystem::path (SK_GetConfigPath ()) / L"logs" / (crumbs.tower ? L"far_robot_ways_tower.tsv" : L"far_robot_ways.tsv");
  }

  int
  CrumbAt (const vec_s& p)
  {
    const auto part = [](float v) { return static_cast <uint64_t> (static_cast <int64_t> (std::floor (v * 0.5f)) + 0x80000) & 0xFFFFF; };

    const auto [it, anew] = crumbs.cells.try_emplace ((part (p.x) << 40) | (part (p.z) << 20) | part (p.y), static_cast <int> (crumbs.all.size ()));

    if (anew)
      crumbs.all.push_back ({ p, { } });

    return it->second;
  }

  // Whether that is one of the places of its known ways
  bool
  KnownPlace (const vec_s& p)
  {
    const auto part = [](float v) { return static_cast <uint64_t> (static_cast <int64_t> (std::floor (v * 0.5f)) + 0x80000) & 0xFFFFF; };
    const auto it   = crumbs.cells.find ((part (p.x) << 40) | (part (p.z) << 20) | part (p.y));

    return it != crumbs.cells.end () && Flat (crumbs.all [it->second].pos, p) < 0.05f && std::abs (crumbs.all [it->second].pos.y - p.y) < 0.05f;
  }

  // From one place to the next; whether that is new
  bool
  AddCrumb (int a, int b, int kind)
  {
    const auto add = [&](int from, int to)
    {
      auto&       next = crumbs.all [from].next;
      const auto& p    = crumbs.all [from].pos;
      const auto& q    = crumbs.all [to].pos;

      for ( auto& s : next )
      {
        if (s.to == to)
        {
          if (s.kind != step_s::one_way || kind == step_s::one_way)
            return false;

          s.kind = kind;
          return true;
        }
      }

      next.push_back ({ to, std::hypot (p.x - q.x, p.y - q.y, p.z - q.z) + (kind == step_s::one_way ? 8.0f : kind == step_s::ride ? 100.0f : 0.0f), kind });
      return true;
    };

    bool anew = a != b && add (a, b);

    if (a != b && (kind == step_s::both || kind == step_s::ladder))
      anew |= add (b, a);

    return anew;
  }

  void
  NoteCrumb (int from, int to, int kind);

  bool Racing (void);

  // Runs as fast as it can in a race: the evade button held down, the stick all the way, nothing to leap off or up just ahead
  //   and no bend.  (Its 5 m/s against 7.7: it lost each by 60 to 170 m)
  bool
  Racing (void)
  {
    return runner.unaided && robot.aim.kind == aim_e::quest && (robot.aim.id & 0xFFFFFF00) == 0x300A000 && robot.form == form_e::foot;
  }

  // ... the quickest way over places it has been at, its leaps and all, at a sprint.  (Not where the other one runs: that one
  //   goes through the air for a third of the first race.  And no search on the way, two seconds each)
  void ReadCrumbs (void);

  bool
  RaceWay (void)
  {
    auto& c = crumbs;

    if (! Racing ())
      return false;

    ReadCrumbs ();

    // (In the air: from where it comes down)
    const vec_s start = robot.leap.begun != 0.0 ? robot.leap.to : robot.pos;

    constexpr float runs = 9.5f; // metres a second

    std::vector <float>   secs (c.all.size (), 1e9f);
    std::vector <int>     from (c.all.size (), -1);
    std::vector <uint8_t> leapt (c.all.size (), 0);

    std::priority_queue <std::pair <float, int>, std::vector <std::pair <float, int>>, std::greater <>> open;

    for ( int i = 0 ; i < static_cast <int> (c.all.size ()) ; ++i )
    {
      const vec_s& p = c.all [i].pos;

      if (const float d = Flat (p, start); d < 6.0f && p.y < start.y + 1.5f && p.y > start.y - 4.0f &&
            (d < 0.5f || ! Ray ({ start.x, start.y + 1.0f, start.z }, { p.x, p.y + 1.0f, p.z })))
      {
        secs [i] = d / runs;
        open.push ({ secs [i], i });
      }
    }

    int best = -1;

    while (! open.empty () && best < 0)
    {
      const auto [so_far, i] = open.top ();
      open.pop ();

      if (so_far > secs [i])
        continue;

      const vec_s& p = c.all [i].pos;

      if (Flat (p, way.to) < 2.5f && std::abs (p.y - way.to.y) < 2.5f)
        best = i;

      for ( const auto& s : c.all [i].next )
      {
        const vec_s& q = c.all [s.to].pos;
        const float  d = Flat (p, q), h = q.y - p.y;

        if (s.kind != step_s::both && s.kind != step_s::one_way)
          continue;

        if (const auto shut = c.shut.find ({ i, s.to }); shut != c.shut.end () && shut->second > Now ())
          continue;

        const bool leap = s.kind == step_s::one_way && (d > 2.6f || h > 1.0f || h < -2.0f);

        if (leap && (d < 0.7f || h > std::max (LeapHeight (d), d < hurl_from ? 0.0f : HurlHeight (d))))
          continue;

        // (A leap that only just gets there fails every other time, and is five seconds then)
        const float risk = leap && h > LeapHeight (d) - 0.5f && d < hurl_from ? 1.5f : 0.0f;

        if (const float t = so_far + (leap ? 0.6f + std::max (d / (d > hurl_from ? 4.6f : 7.0f), std::abs (h) * 0.25f) + risk : std::hypot (d, h) / runs); t < secs [s.to])
        {
          secs  [s.to] = t;
          from  [s.to] = i;
          leapt [s.to] = leap;
          open.push ({ t, s.to });
        }
      }
    }

    if (best < 0)
      return false;

    std::vector <spot_s> path;

    for ( int i = best ; i >= 0 ; i = from [i] )
      path.push_back ({ .pos = c.all [i].pos, .leap = leapt [i] != 0 });

    std::reverse (path.begin (), path.end ());

    // (Places it has been at lie to the left and right of the straight line)
    const auto had  = path;
    int        leaps = 0;

    for ( size_t i = 1 ; i + 1 < path.size () ; ++i )
    {
      leaps += path [i].leap;

      if (had [i].leap || had [i + 1].leap)
        continue;

      size_t a = i, b = i;

      while (a > 0               && i - a < 3 && ! had [a].leap)     --a;
      while (b + 1 < had.size () && b - i < 3 && ! had [b + 1].leap) ++b;

      const size_t w = std::min (i - a, b - i);
      vec_s        m = { };

      // (On a slope and at a step the straight line leads beside what it can walk on)
      if (std::any_of (had.begin () + (i - w), had.begin () + (i + w + 1), [&](const spot_s& p) { return std::abs (p.pos.y - had [i].pos.y) > 0.7f; }))
        continue;

      for ( size_t k = i - w ; k <= i + w ; ++k )
      {
        m.x += had [k].pos.x / static_cast <float> (2 * w + 1);
        m.z += had [k].pos.z / static_cast <float> (2 * w + 1);
      }

      if (vec_s hit; Ray ({ m.x, had [i].pos.y + 1.2f, m.z }, { m.x, had [i].pos.y - 1.2f, m.z }, &hit))
        path [i].pos = { m.x, hit.y, m.z };
    }

    path.insert (path.begin (), { .pos = start });

    way.path  = std::move (path);
    way.whole = true;
    way.at    = 0;
    way.state = way_s::found;

    Say (std::format ("runs over {} places it knows, with {} leaps, to {}: {:.1f} s", way.path.size (), leaps, Text (way.to), secs [best]));
    return true;
  }

  // In one of the Desert's sandstorms, which blow the player back: up to 9.6 m/s, and the player sprints at 8.9.  (It ran, took
  //   the wind for a wall every few metres, and was a minute at one place on its way to the third photo)
  bool
  InStorm (void)
  {
    static double     felt   = -1e9;
    const auto&       f      = PlayerFields ();
    const auto        player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
    std::array <float, 3> wind = { };

    if (f.wind != 0 && player != 0 && Peek (player + f.wind, wind) && std::isfinite (wind [0]) && std::isfinite (wind [2]) && std::hypot (wind [0], wind [2]) > 0.01f)
      felt = Now ();

    return Now () - felt < 1.5 && Now () >= felt;
  }

  // Through it as players do: at a sprint, with one dodge after another
  bool
  StormDodges (float x, float y)
  {
    static double since = 0.0, was = -1e9;
    const double  now   = Now ();

    if (! runner.unaided || robot.leap.begun != 0.0 || robot.climb.begun != 0.0 || std::hypot (x, y) < 0.6f || ! InStorm ())
      return false;

    if (now - was > 5.0)
    {
      since = now;
      Say (std::format ("is in a sandstorm at {}: sprints and dodges against the wind", Text (robot.pos)));
    }

    was = now;

    return std::fmod (now - since, 0.55) < 0.43;
  }

  bool
  Sprints (float x, float y)
  {
    if (! Racing () || robot.leap.begun != 0.0 || robot.climb.begun != 0.0 || robot.gently || way.state != way_s::found || way.path.empty () || std::hypot (x, y) < 0.9f)
      return false;

    const size_t begins = std::min (way.at, way.path.size () - 1);
    float        gone   = 0.0f;
    vec_s        was    = robot.pos, first = robot.pos;

    for ( size_t i = begins ; i < way.path.size () && gone < 6.0f ; ++i )
    {
      const auto& p = way.path [i];

      if (p.leap || p.jump || p.climb >= 0)
        return false;

      gone += Flat (p.pos, was);
      was   = p.pos;

      if (gone > 2.0f && Flat (first, robot.pos) < 0.1f)
        first = p.pos;
    }

    const float ax = first.x - robot.pos.x, az = first.z - robot.pos.z, bx = was.x - first.x, bz = was.z - first.z,
                a  = std::hypot (ax, az),   b  = std::hypot (bx, bz);

    return a < 0.5f || b < 0.5f || (ax * bx + az * bz) / (a * b) > 0.6f;
  }

  // While a Pod's program is being charged, everything but the player is slowed down.  Let go with a shot, the program is not
  //   used up, and it can be charged again at once: the way players win the second race
  void
  RaceSlows (uint32_t& buttons)
  {
    const double now = Now ();

    const auto& f      = PlayerFields ();
    const auto  player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
    const bool  races  = Racing () && robot.raced > 0.5f && now - robot.racer_at < 1.0;
    int32_t     asked  = 0;

    if (player == 0 || f.asked == 0 || ! Peek (player + f.asked, asked) || ! (races || robot.slows_on || robot.slows_off))
      return;

    // (No jump while it is held: she stood below the last roof for 12 s.  So not on the last metres before one)
    bool leaps = robot.leap.begun != 0.0 || robot.climb.begun != 0.0;

    if (float gone = 0.0f; way.state == way_s::found)
    {
      vec_s was = robot.pos;

      for ( size_t i = way.at ; i < way.path.size () && gone < 4.0f && ! leaps ; ++i )
      {
        leaps = way.path [i].leap || way.path [i].jump || way.path [i].climb >= 0;
        gone += Flat (way.path [i].pos, was);
        was   = way.path [i].pos;
      }
    }

    // (Pressed while the program still cools down, nothing begins: again)
    if (robot.slows_on && asked == 0 && now - robot.slows_at > 0.25)
    {
      robot.slows_on = false;
      robot.slows_at = now;
    }

    if (robot.slows_on && (leaps || ! races || now - robot.slows_at > 2.9))
    {
      robot.slows_on  = false;
      robot.slows_off = true;
      robot.slows_at  = now;
    }

    // (The shot first, with the program's button still down, until the game has dropped it.  Let go before that it is fired,
    //   and can't be charged again for 11 s)
    if (robot.slows_off)
    {
      if ((asked != 0 || now - robot.slows_at < 0.1) && now - robot.slows_at < 0.7)
      {
        buttons = (buttons & ~pad_a) | 0x0100u | pad_rb;

        if (robot.leap.begun != 0.0)
          robot.leap.begun = robot.leap.still = now;

        return;
      }

      robot.slows_off = false;
      robot.slows_at  = now;
    }

    // (A jump right after the shot is a grab at the Pod, and she hangs on to it for 1.5 s)
    if (! robot.slows_on && now - robot.slows_at < 0.15)
    {
      buttons &= ~(pad_a | pad_rb);

      if (robot.leap.begun != 0.0 && now - robot.leap.begun < 0.2)
        robot.leap.begun = robot.leap.still = now;

      return;
    }

    if (leaps || ! races)
      return;

    if (! std::exchange (robot.slows_on, true))
      robot.slows_at = now;

    buttons |= 0x0100u;
  }

  // The one it runs a race against, as a way to go
  void
  NoteRacer (const vec_s& p, bool over, double now)
  {
    const float d = Flat (p, robot.racer);

    if (! over && robot.racer_at != 0.0 && now - robot.racer_at < 2.0 && d < 10.0f)
    {
      if (d > 1.5f)
      {
        robot.raced += d;
        robot.racer  = p;
      }

      // (Something to run faster, as the race begins: it is 1.5 s behind without)
      if (robot.raced > 0.5f && robot.raced < 60.0f && now - robot.salved > 40.0)
      {
        if (const int id = SK_FAR_DebugTools_ItemCount (162) > 0 ? 162 : 160; SK_FAR_DebugTools_ItemCount (id) > 0)
        {
          robot.salved = now;
          Say (std::format ("{} a speed salve ({})", SK_FAR_MoveTest_UseItem (id) ? "takes" : "can not take", id));
        }
      }

      robot.racer_at = now;
    }

    else if (! over)
    {
      robot.racer    = p;
      robot.racer_at = robot.racer_on = now;
      robot.raced    = 0.0f;

      Say (std::format ("side quest q300: the one it runs against is at {}, {:.0f} m away", Text (p), Flat (p, robot.pos)));
    }

    else if (std::exchange (robot.racer_at, 0.0) != 0.0 && robot.raced > 20.0f)
    {
      Say (std::format ("side quest q300: the one it runs against took {:.0f} m to {}, and it is {:.0f} m from there", robot.raced, Text (robot.racer), Flat (robot.racer, robot.pos)));
    }
  }

  // ... and for the runs after this one
  void
  NoteCrumb (int from, int to, int kind)
  {
    if (! AddCrumb (from, to, kind))
      return;

    if (FILE* f = _wfsopen (WaysFile ().c_str (), L"a", _SH_DENYNO) ; f != nullptr)
    {
      const auto& a = crumbs.all [from].pos;
      const auto& b = crumbs.all [to].pos;

      fprintf (f, "%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%d\n", a.x, a.y, a.z, b.x, b.y, b.z, kind);
      fclose  (f);
    }
  }

  void
  ReadCrumbs (void)
  {
    ReadEndings ();

    // (Not the crater's ways in the tower that stands on it, nor the other way round: it tried one after the other of them, two
    //   seconds each, with no ground there)
    if (const bool tower = Tower (); tower != crumbs.tower)
    {
      crumbs       = crumbs_s { };
      crumbs.tower = tower;
    }

    if (std::exchange (crumbs.read, true))
      return;

    if (FILE* f = _wfopen (WaysFile ().c_str (), L"r") ; f != nullptr)
    {
      char line [160] = { };

      while (fgets (line, sizeof (line), f) != nullptr)
      {
        vec_s a, b;
        int   kind = 0;

        if (sscanf (line, "%f\t%f\t%f\t%f\t%f\t%f\t%d", &a.x, &a.y, &a.z, &b.x, &b.y, &b.z, &kind) == 7)
        {
          // (Higher than any jump: two in a row, noted as one, or thrown up by something.  It pushed against that wall, and
          //   off the edge beside it)
          if (kind == step_s::one_way && b.y - a.y > 5.0f)
            continue;

          const int from = CrumbAt (a);
          AddCrumb (from, CrumbAt (b), kind);
        }
      }

      fclose (f);
    }

    Say (std::format ("knows {} places it has walked past before", crumbs.all.size ()));
  }

  // Where it is now, four times a second
  void
  LeaveCrumb (double now)
  {
    auto& c = crumbs;

    if (! runner.unaided || ring.on || robot.form != form_e::foot || robot.digital || robot.riding || runner.dead_at != 0.0)
    {
      c.last = -1;
      return;
    }

    ReadCrumbs ();

    if (robot.train.on)
    {
      c.rode    = true;
      c.last_at = now;
      return;
    }

    if (int32_t state = 0 ; Peek (reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) + obj_state, state) && state == 0x3B)
    {
      c.climbed = true;
      c.last_at = now;
      return;
    }

    const auto& p = robot.pos;

    // (In the air: till it lands)
    if (robot.leap.begun != 0.0 || ! Ray ({ p.x, p.y + 0.4f, p.z }, { p.x, p.y - 0.7f, p.z }))
      return;

    const auto  secs = static_cast <float> (now - c.last_at);
    const float went = std::hypot (p.x - c.was.x, p.y - c.was.y, p.z - c.was.z);

    // (Put somewhere else by the story, or by FAR.  A cutscene that leaves it where it was, no: the park's gate)
    if (! c.rode && (secs > 8.0f ? went > 8.0f && ! c.climbed : went > 8.0f + 25.0f * secs))
      c.last = -1;

    const int here = CrumbAt (p);

    if (c.last >= 0 && here != c.last)
    {
      const int kind = c.rode ? step_s::ride : c.climbed ? step_s::ladder : (secs < 1.2f || secs > 8.0f) && std::abs (p.y - c.was.y) < 1.2f && went < 8.0f ? step_s::both : step_s::one_way;

      NoteCrumb (c.last, here, kind);
    }

    c.last    = here;
    c.last_at = now;
    c.was     = p;
    c.climbed = c.rode = false;
  }

  float
  CrumbLeft (const vec_s& p, const vec_s& to)
  {
    // (On the floor below is not there: in the Forest Castle it went back to below a zone it had just found the
    //   way up to)
    return Flat (p, to) + std::max (0.0f, std::abs (p.y - to.y) - 2.0f) * 3.0f;
  }

  // Along places it knows: to within 40 m of there, or where there is none a good deal nearer than that.  (25 m
  //   was too near: in the Flooded City the last it knew was 34 m from the marker, a leap short of it)
  bool CrumbBare (const vec_s& p);

  bool
  CrumbWay (const vec_s& to, float than, float within = 40.0f)
  {
    auto&        c   = crumbs;
    const double now = Now ();

    std::vector <float> cost;
    std::vector <int>   from;

    int   best = -1;
    float left = 1e9f;

    // (The chests in the Forest Castle's library: there itself, not the floor below)
    const float weight = Asked (0x440) ? 80.0f : 3.0f;

    // (From the places right here, and where those lead nowhere, from some further off.  A leap or a drop is
    //   remembered one way only: on a hut in the Resistance Camp it knew the way there and none back, and went
    //     up and down the same ladder)
    //   (And with none like that: where it leapt up it can drop down.  9S walks back through the abandoned factory, from the
    //     hall 2B came up to, and the search for a way never got round to the door on the far side from the marker)
    std::vector <std::vector <int>> drops;

    for ( const auto& [around, back] : { std::pair { 4.0f, false }, { 15.0f, false }, { 30.0f, false }, { 60.0f, false }, { 4.0f, true }, { 15.0f, true } } )
    {
      // (As a small machine at once: the other way leads past ones that break his)
      if (! back && AsMachine ())
        continue;

      if (back && drops.empty ())
      {
        drops.resize (c.all.size ());

        for ( int i = 0 ; i < static_cast <int> (c.all.size ()) ; ++i )
        {
          for ( const auto& s : c.all [i].next )
          {
            const auto& p = c.all [i].pos;
            const auto& q = c.all [s.to].pos;

            if (s.kind == step_s::one_way && q.y - p.y > 0.5f && q.y - p.y < 12.0f && Flat (p, q) < 8.5f)
              drops [s.to].push_back (i);
          }
        }
      }

      cost.assign (c.all.size (), 1e9f);
      from.assign (c.all.size (), -1);

      std::priority_queue <std::pair <float, int>, std::vector <std::pair <float, int>>, std::greater <>> open;

      for ( int i = 0 ; i < static_cast <int> (c.all.size ()) ; ++i )
      {
        //   (Down is easier than up.  On a ledge in the desert's crater, 8.1 m over the way it had come, it searched for ten minutes)
        if (const float d = Flat (c.all [i].pos, robot.pos), up = c.all [i].pos.y - robot.pos.y ; d < around && up < (around > 20.0f ? 8.0f : 2.5f) && up > (around > 20.0f ? -14.0f : -2.5f))
        {
          cost [i] = d * 2.0f;
          open.push ({ cost [i], i });
        }
      }

      float least = 1e9f;

      best = -1;
      left = 1e9f;

      while (! open.empty ())
      {
        const auto [so_far, i] = open.top ();
        open.pop ();

        if (so_far > cost [i])
          continue;

        if (const float l = CrumbLeft (c.all [i].pos, to) ; l < within ? so_far + l * weight < least : least == 1e9f && l < left && l < than - 30.0f)
        {
          best = i;
          left = l;

          if (l < within)
            least = so_far + l * weight;
        }

        for ( const auto& s : c.all [i].next )
        {
          if (const auto shut = c.shut.find ({ i, s.to }); shut != c.shut.end () && shut->second > now)
            continue;

          if (const auto gone = c.gone.find (s.to); gone != c.gone.end () && gone->second > now)
            continue;

          if (EndsBetween (c.all [i].pos, c.all [s.to].pos))
            continue;

          if (so_far + s.cost < cost [s.to])
          {
            cost [s.to] = so_far + s.cost;
            from [s.to] = i;
            open.push ({ cost [s.to], s.to });
          }
        }

        if (! back)
          continue;

        for ( const int down : drops [i] )
        {
          if (const auto shut = c.shut.find ({ i, down }); (shut != c.shut.end () && shut->second > now) || EndsBetween (c.all [i].pos, c.all [down].pos))
            continue;

          if (const float to_ = so_far + Flat (c.all [i].pos, c.all [down].pos) + 20.0f; to_ < cost [down])
          {
            cost [down] = to_;
            from [down] = i;
            open.push ({ to_, down });
          }
        }
      }

      // (All the way, or the best there is from anywhere near)
      if (least < 1e9f && from [best] >= 0)
        break;
    }

    if (best < 0 || from [best] < 0)
      return false;

    // (Another way than it has just come: 1,976 m back through the City Ruins to Pascal's village, 195 m
    //   ahead.  It looks for a way ahead first, for a minute and a half)
    if (const float straight = Flat (robot.pos, to); cost [best] > straight * 4.0f + 300.0f && ! Asked (0x440))
    {
      double& since = c.detours [{ static_cast <int> (to.x / 20.0f), static_cast <int> (to.z / 20.0f) }];

      if (since == 0.0 || now - since > 900.0)
      {
        since = now;
        Say (std::format ("knows a way of {:.0f} m only to {}, {:.0f} m away: looks for a shorter one first", cost [best], Text (to), straight));
      }

      if (now - since < 90.0)
        return false;
    }

    if (robot.aim.kind == aim_e::quest && robot.aim.id == robot.errand.mark)
      robot.errand.wide = cost [best];

    c.path.clear ();

    for ( int i = best ; i >= 0 ; i = from [i] )
      c.path.push_back (i);

    std::reverse (c.path.begin (), c.path.end ());

    // (No ground any more where it leads, but behind it: a street from before it fell in.  The parade in the City Ruins
    //   went on past the hole, and the robot stood before it, though it knew the leap over it as well)
    if (static int again = 0; ! Sole ().empty () && again < 3 && RayFunction () != nullptr)
    {
      struct kinds_s { uint32_t was = std::exchange (ray_kinds, 1U); ~kinds_s (void) { ray_kinds = was; } } kinds;

      float with = 0.0f, without = 1e9f;

      for ( size_t i = 1 ; i < c.path.size () ; ++i )
      {
        const vec_s& p = c.all [c.path [i]].pos;
        const float  d = Flat (p, robot.pos);

        if (d > 70.0f)
          break;

        if (! CrumbBare (p))
          with = std::max (with, d);

        else if (std::all_of (c.all [c.path [i]].next.begin (), c.all [c.path [i]].next.end (), [](const step_s& s) { return s.kind == step_s::both || s.kind == step_s::one_way; }))
          without = std::min (without, d);
      }

      if (without < with)
      {
        int n = 0;

        for ( int i = 0 ; i < static_cast <int> (c.all.size ()) ; ++i )
        {
          const vec_s& p = c.all [i].pos;

          if (Flat (p, robot.pos) < with && std::abs (p.y - robot.pos.y) < 12.0f && CrumbBare (p) &&
                std::all_of (c.all [i].next.begin (), c.all [i].next.end (), [](const step_s& s) { return s.kind == step_s::both || s.kind == step_s::one_way; }))
          {
            c.gone [i] = now + 300.0;
            n++;
          }
        }

        Say (std::format ("the way it knew to {} leads over {} places without any ground now, {:.0f} m away: leaves them out", Text (to), n, without));

        // (And over what is gone there, with the Pod)
        if (! Sole ().empty () && Now () - robot.hurls_at > 60.0)
        {
          robot.hurls    = true;
          robot.hurls_at = Now ();
          ground.leaps.clear ();
        }

        ++again;
        const bool other = CrumbWay (to, than);
        --again;

        return other;
      }
    }

    c.on   = true;
    c.goal = to;
    c.at   = c.leg = 0;

    Say (std::format ("knows a way it has walked before: {} places, {:.0f} m, to {}, {:.0f} m from {}", c.path.size (), cost [best], Text (c.all [best].pos), left, Text (to)));
    return true;
  }

  // Whether there is no ground (yet) where it once walked
  bool
  CrumbBare (const vec_s& p)
  {
    // (A rail no ray sees, half way up to the gallery of the Forest Castle's library)
    if (Flat (p, { 1103.6f, 8.9f, -437.2f }) < 0.6f && std::abs (p.y - 8.9f) < 0.5f)
      return false;

    return ! Ray ({ p.x, p.y + 1.5f, p.z }, { p.x, p.y - 3.0f, p.z });
  }

  // The next part of it, some 60 m, no further than past the next leap or ladder; none: on without
  bool
  CrumbLeg (double now, vec_s& leg)
  {
    auto& c = crumbs;

    for ( size_t i = c.path.size () ; i-- > c.at ; )
    {
      if (const auto& p = c.all [c.path [i]].pos ; Flat (p, robot.pos) < 2.5f && std::abs (p.y - robot.pos.y) < 2.0f)
      {
        c.at = i;
        break;
      }
    }

    if (c.at + 1 >= c.path.size ())
    {
      Say (std::format ("is at the end of the way it knew, at {}", Text (robot.pos)));

      // (After a talk with Anemone the story waits for A2 to be 26 m away from her.  The way to the next zone ended 31 m
      //   short of it, 1 m within that, and she went to and fro between the two for ten minutes)
      if (robot.aim.kind == aim_e::zone && CrumbLeft (robot.pos, robot.aim.pos) > 12.0f)
      {
        c.ended       = robot.aim.pos;
        c.ended_until = now + 300.0;
      }

      // (One of the places round a side quest's middle, no more than a few steps away: that will do, to the next one.  In the
      //   desert's houses one was within a wall, 3 m from there, and it knew the way to there again every ten seconds)
      if (robot.aim.kind == aim_e::quest && ! robot.errand.person && robot.errand.spot > 0 && robot.aim.id == robot.errand.mark + static_cast <uint32_t> (robot.errand.spot) && Flat (robot.pos, robot.aim.pos) < 6.0f)
        robot.tried [{ robot.aim.kind, robot.aim.id }] = now + 120.0;

      c.on       = false;
      c.asked_at = now;
      return false;
    }

    if (c.leg <= c.at)
    {
      float sum = 0.0f;

      for ( c.leg = c.at ; c.leg + 1 < c.path.size () && sum < 60.0f ; )
      {
        const auto& next = c.all [c.path [c.leg]].next;
        const auto  s    = std::find_if (next.begin (), next.end (), [&](const step_s& o) { return o.to == c.path [c.leg + 1]; });

        // (The train takes over)
        if (s != next.end () && s->kind == step_s::ride)
          break;

        // (Not among them: down where it once leapt up)
        const int kind = s != next.end () ? s->kind : step_s::one_way;

        sum += s != next.end () ? s->cost : Flat (c.all [c.path [c.leg]].pos, c.all [c.path [c.leg + 1]].pos) + 8.0f;
        c.leg++;

        if ((kind == step_s::one_way || kind == step_s::ladder) && sum > 12.0f)
          break;
      }

      if (c.leg == c.at)
      {
        c.on        = false;
        c.off_until = now + 60.0;
        return false;
      }

      // (A leap with the Pod on that part: up to it first, and over it then.  Without the Pod the search found a way back down
      //   from the Resistance Camp's roofs and out of the camp, four times)
      for ( size_t i = c.at ; ! Sole ().empty () && i < c.leg ; ++i )
      {
        const vec_s& p = c.all [c.path [i]].pos;
        const vec_s& q = c.all [c.path [i + 1]].pos;

        if (const float d = Flat (p, q); d > hurl_from && q.y - p.y > LeapHeight (d))
        {
          if (i > c.at)
            c.leg = i;

          else if (! robot.hurls && now - robot.hurls_at > 95.0)
          {
            Say (std::format ("the way it knew goes on with a leap with the Pod, from {} to {}", Text (p), Text (q)));

            robot.hurls    = true;
            robot.hurls_at = now;
            ground.leaps.clear ();
          }

          break;
        }
      }

      // (No further than the ground is there: the game brings it in as the player gets nearer, and a search ends at its edge)
      if (RayFunction () != nullptr)
      {
        size_t i = c.leg;

        while (i > c.at && CrumbBare (c.all [c.path [i]].pos))
          --i;

        if (i > c.at + 3 && i < c.leg)
          c.leg = i;
      }
    }

    leg = c.all [c.path [c.leg]].pos;
    return true;
  }

  // That part's end can not be got to: as far along it as the search came, and on from there.  (At the Resistance
  //   Camp's gate something stands where another of the copies had walked, and it stayed in the camp for good)
  bool
  CutCrumbs (void)
  {
    auto& c = crumbs;

    for ( size_t i = std::min (c.leg, c.path.size ()) ; i-- > c.at + 1 ; )
    {
      const vec_s& p = c.all [c.path [i]].pos;

      if (Flat (p, robot.pos) > 3.0f && std::any_of (way.spots.begin (), way.spots.end (), [&](const spot_s& s) { return Flat (s.pos, p) < 1.0f && std::abs (s.pos.y - p.y) < 1.5f; }))
      {
        c.leg = i;
        return true;
      }
    }

    return false;
  }

  // The way it knew goes on with a leap up, and the search does not come upon it: the leap as it was done before.  (Two
  //   ledges on the tree in Pascal's village, half a metre of room on each: five minutes below them)
  bool
  LeapCrumb (double now)
  {
    static std::map <std::pair <int, int>, std::pair <double, int>> done;

    auto& c = crumbs;

    if (Sole ().empty () || ! c.on)
      return false;

    for ( size_t i = c.at ; i < c.leg && i + 1 < c.path.size () ; ++i )
    {
      const vec_s& p = c.all [c.path [i]].pos;
      const vec_s& q = c.all [c.path [i + 1]].pos;

      if (const float d = Flat (p, q); q.y - p.y < 1.2f || d > 10.0f || q.y - p.y > LeapHeight (d + 1.0f) - 0.2f)
        continue;

      auto& t = done [{ c.path [i], c.path [i + 1] }];

      if (now - t.first > 120.0)
        t.second = 0;

      if (t.second >= 3)
        return false;

      if (Flat (p, robot.pos) < 2.5f && std::abs (p.y - robot.pos.y) < 1.2f)
      {
        t = { now, t.second + 1 };

        Say (std::format ("the search finds no way on from here: leaps as it did before, from {} to {}", Text (robot.pos), Text (q)));

        way.path.clear ();
        way.path.push_back ({ .pos = robot.pos });
        way.path.push_back ({ .pos = q, .leap = true });

        way.to    = q;
        way.whole = true;
        way.leg   = false;
        way.back  = false;
        way.at    = 0;
        way.state = way_s::found;
        c.leg     = i + 1;
        return true;
      }

      // (Up to it first)
      if (i > c.at && std::any_of (way.spots.begin (), way.spots.end (), [&](const spot_s& s) { return Flat (s.pos, p) < 1.0f && std::abs (s.pos.y - p.y) < 1.0f; }))
      {
        c.leg     = i;
        way.state = way_s::none;
        return true;
      }

      return false;
    }

    return false;
  }

  // It got no further than there on that part: not that way for a while
  void
  ShutCrumbs (const vec_s& end, bool all = false)
  {
    auto&  c     = crumbs;
    size_t near_ = c.at;

    // (The first time in ten minutes just for half a minute: a new part of the world may still have been on its way in.
    //   A2 stood before the open road north, and looked for another way to the abandoned factory for five minutes)
    static std::map <std::pair <int, int>, double> before;

    const vec_s& stop = c.all [c.path [std::min (c.leg, c.path.size () - 1)]].pos;
    double&      was  = before [{ static_cast <int> (std::floor (stop.x / 6.0f)), static_cast <int> (std::floor (stop.z / 6.0f)) }];
    const bool   once = was == 0.0 || Now () - was > 600.0;

    was             = Now ();
    robot.known_bad = was;

    // (A leap with the Pod on it, and those are not looked for as a rule: with them, then.  On to the water tank by the
    //   second race's goal, 15 m, it found no way for ten minutes)
    if (! Sole ().empty () && ! robot.hurls && was - robot.hurls_at > 95.0)
    {
      for ( size_t i = c.at ; i <= c.leg + 1 && i + 1 < c.path.size () ; ++i )
      {
        const vec_s& p = c.all [c.path [i]].pos;
        const vec_s& q = c.all [c.path [i + 1]].pos;

        if (const float d = Flat (p, q); d > hurl_from && q.y - p.y > LeapHeight (d))
        {
          Say (std::format ("the way it knew has a leap with the Pod, from {} to {}", Text (p), Text (q)));

          robot.hurls    = true;
          robot.hurls_at = was;
          c.on           = false;
          c.asked_at     = 0.0;
          way.state      = way_s::none;
          ground.leaps.clear ();
          return;
        }
      }
    }

    // (There is no way to the end of that part from here: none of it for ten minutes, nor what runs beside it.
    //   In the City Ruins a crate fills the gap it had walked through later in the story, and it tried the
    //     street behind it at four places, one after the other)
    if (all)
    {
      const auto in = [&](int k)
      {
        const vec_s& p = c.all [k].pos;

        for ( size_t i = c.at + 1 ; i <= c.leg && i < c.path.size () ; ++i )
        {
          const vec_s& q = c.all [c.path [i]].pos;

          if (Flat (p, q) < 5.0f && std::abs (p.y - q.y) < 2.5f)
            return Flat (p, robot.pos) > 4.0f;
        }

        return false;
      };

      for ( int k = 0 ; k < static_cast <int> (c.all.size ()) ; ++k )
      {
        if (! in (k))
          continue;

        for ( const auto& s : c.all [k].next )
          c.shut [{ k, s.to }] = Now () + (once ? 30.0 : 600.0);
      }
    }

    for ( size_t i = c.at ; i <= c.leg && i < c.path.size () ; ++i )
    {
      if (CrumbLeft (c.all [c.path [i]].pos, end) < CrumbLeft (c.all [c.path [near_]].pos, end))
        near_ = i;
    }

    for ( size_t i = near_ ; i < c.leg && i + 1 < c.path.size () ; ++i )
      c.shut [{ c.path [i], c.path [i + 1] }] = Now () + (once ? 30.0 : 240.0);

    // (At the end of the part already: from there on)
    if (near_ == c.leg && c.leg + 1 < c.path.size ())
      c.shut [{ c.path [c.leg], c.path [c.leg + 1] }] = Now () + (once ? 30.0 : 240.0);

    Say (std::format ( "can not walk the way it knew past {}, to {}{}: {} places in {:.0f} ms{}", Text (c.all [c.path [near_]].pos), Text (stop), CrumbBare (stop) ? " (no ground there)" : "",
                         way.spots.size (), way.secs * 1000.0, once ? "; again in half a minute" : "" ));

    // (To a trader: another one then.  A heap of iron shuts the way into Pascal's village before the fight with Eve, and it
    //   went to and fro for three minutes)
    if (robot.aim.kind == aim_e::quest && robot.errand.quest >= errand_s::items && ++robot.gear.shuts [robot.aim.id] >= 2)
    {
      Say ("finds no way to that trader: leaves them out for a quarter of an hour");

      robot.gear.closed [robot.aim.id] = Now () + 900.0;
      robot.gear.shuts  [robot.aim.id] = 0;
      robot.errand                        = { };
    }

    c.on       = false;
    c.asked_at = 0.0;

    // (Four in a row, not over the whole way through the city: with the fourth in twenty minutes it stood still for
    //   90 s and looked for a way to a place 217 m off and 100 m further down)
    if (const double now = Now (); now - std::exchange (c.fail_at, now) > 120.0)
      c.fails = 0;

    if (++c.fails >= 4)
    {
      c.fails     = 0;
      c.off_until = Now () + 90.0;
    }
  }

  // It goes for a side quest's place close by, and has not found yet that no way it knows leads there
  bool
  NearQuest (double now, const vec_s& to)
  {
    return runner.unaided && ! Sole ().empty () && robot.aim.kind == aim_e::quest && robot.form == form_e::foot && ! Racing () && ! ring.on && ! robot.digital && ! robot.riding &&
             ! crumbs.on && now >= crumbs.off_until && CrumbLeft (robot.pos, to) < 45.0f && ! (now < robot.near_until && Flat (robot.near_to, to) < 5.0f);
  }

  // On its way to somewhere far: the next part of a way it knows
  bool
  KnownWay (double now, const vec_s& to, vec_s& leg)
  {
    if (Racing ())
    {
      crumbs.on = false;
      return false;
    }

    auto& c = crumbs;

    if (! runner.unaided || ring.on || robot.digital || robot.riding || robot.form != form_e::foot || robot.aim.kind == aim_e::enemy || now < c.off_until || InStore (true))
      return false;

    const vec_s part = ! Sole ().empty () && c.on && c.leg > c.at && c.leg < c.path.size () ? c.all [c.path [c.leg]].pos : vec_s { };

    if (c.on && Flat (c.goal, to) > 8.0f)
    {
      // (Something close by first, a thing to pick up: that way again after it)
      if (CrumbLeft (robot.pos, to) < 45.0f)
        return false;

      c.on = false;
    }

    if (! c.on)
    {
      // (It has just found a whole way there: on with that.  Into the store room in the Resistance Camp the way goes round, away
      //   from it at first, and it turned back each time to where it knew the way to, before the wall)
      if (now < robot.found_until && Flat (robot.found_to, to) < 8.0f)
        return false;

      if (CrumbLeft (robot.pos, to) < 45.0f || (Flat (c.asked, to) < 8.0f && now - c.asked_at < 20.0))
        return false;

      ReadCrumbs ();

      c.asked    = to;
      c.asked_at = now;

      // (All the way this time, if it knows one)
      if (now < c.ended_until && Flat (c.ended, to) < 5.0f && CrumbWay (to, 0.0f, 9.0f))
        return CrumbLeg (now, leg);

      // (Far off, and nothing it knows ends right there: most of the way then.  To the marker in the Flooded City, 610 m off, what
      //   it knew ended 64 m short of it, and it searched for 50 s at a time instead)
      if (const float left = CrumbLeft (robot.pos, to); ! CrumbWay (to, 0.0f) && (left < 300.0f || ! CrumbWay (to, left * 0.25f)))
        return false;

      // (Who it goes for walks on: the same part of the way first, if it still leads there.  A search takes 5 s, and
      //   began anew every 4 s)
      for ( size_t i = 1 ; part.x != 0.0f && Flat (part, robot.pos) > 6.0f && i < c.path.size () ; ++i )
      {
        if (Flat (c.all [c.path [i]].pos, part) < 0.5f && std::abs (c.all [c.path [i]].pos.y - part.y) < 1.0f)
        {
          c.leg = i;
          break;
        }
      }
    }

    return CrumbLeg (now, leg);
  }

  // Unaided: where it went, four times a second (logs\far_scene_trail_<scene>.tsv, the last run's)
  void
  Trail (double now)
  {
    static double run = 0.0;

    if (! runner.unaided)
      return;

    LeaveCrumb (now);

    const auto path = std::filesystem::path (SK_GetConfigPath ()) / L"logs" /
                        std::format (L"far_scene_trail_{}.tsv", runner.scenes [runner.scene].index);

    // (Closed in between, to be read while it runs)
    const bool anew = std::exchange (run, runner.since) != runner.since;
    FILE*      file = _wfopen (path.c_str (), anew ? L"w" : L"a");

    if (file == nullptr)
      return;

    if (anew)
      fputs ("secs\tx\ty\tz\taim\tid\tax\tay\taz\tfoes\tway\twhy\tdid\tstick\tbuttons\n", file);

    fprintf ( file, "%.2f\t%.2f\t%.2f\t%.2f\t%s\t%08x\t%.1f\t%.1f\t%.1f\t%zu\t%zu/%zu%s\t%d\t%d\t%.1f %.1f\t%x\t%x/%d %d\n", now - runner.since, robot.pos.x, robot.pos.y, robot.pos.z,
                KindName (robot.aim.kind), robot.aim.id, robot.aim.pos.x, robot.aim.pos.y, robot.aim.pos.z, robot.enemies.size (),
                  way.at, way.path.size (), way.state == way_s::found ? (way.whole ? " whole" : " part") : "", chose_at, went_to, pad_was [0], pad_was [1], pad_with, robot.machine [0], robot.machine [1], robot.machine [2] );
    fclose (file);
  }

  // Looks around, four times a second
  void
  Look (double now)
  {
    robot.scanned = now;

    if (Held ())
      robot.held_at = now;

    Scan  ();
    Trail (now);

    // How near it has been to each zone, whatever it was after.  While the player is in one it is not among
    //   them: it is no longer OUTSIDE.  (Below the abandoned factory the robot turned back to one it had been in
    //     from 2.5 m past it, every half second)
    if (runner.unaided)
    {
      for ( auto& [id, z] : robot.by_zone )
      {
        if (Flat (z.pos, robot.pos) < 4.0f && std::abs (z.pos.y - robot.pos.y) < std::max (z.tall, 3.0f) &&
              std::none_of (robot.zones.begin (), robot.zones.end (), [&](const aim_s& a) { return a.id == id; }))
          z.least = 0.0f;
      }

      for ( const auto& z : robot.zones )
      {
        const float d = Flat (z.pos, robot.pos);

        auto [it, anew] = robot.by_zone.try_emplace (z.id, robot_s::by_zone_s { d, d, z.pos, z.tall });

        // (A thin one it runs through may be reached between two looks)
        if (std::abs (z.pos.y - robot.pos.y) < std::max (z.tall, 3.0f))
          it->second.least = std::min (it->second.least, d);
      }
    }

    // Put back by the game out of the water, or a hole: never that deep again.  (Under the Flooded City's
    //   highway it landed on the sea's floor, was put back 48 m away, and leapt down there three more times)
    {
      static vec_s  last;
      static double seen = 0.0;
      static float  fell = 0.0f;

      // (How far down it went since the look before: it was that much deeper as it was put back, at the most.  Not
      //   more: with 2.5 m added each time, the slabs in the sea on the way back to the highway counted as too deep)
      //   (Off a wreck in the Flooded City it meant to land on the sea's floor, 22 m below, four times over: each
      //     time a little less far down)
      float deep = last.y + std::clamp (fell, 0.4f, 2.5f);

      if (now - robot.dived.second < 8.0)
        deep = std::max (deep, robot.dived.first.y + 3.0f);

      if (runner.unaided && now - seen < 0.6 && now - runner.dead_at > 60.0 && Flat (last, robot.pos) + std::abs (last.y - robot.pos.y) > 14.0f &&
            robot.pos.y > last.y + 8.0f && robot.form == form_e::foot && ! robot.riding && (robot.aim.kind == aim_e::none || last.y + 2.5f < robot.aim.pos.y - 1.0f))
      {
        if (AtSea (last))
          deep = ground.abyss;

        if (deep > ground.abyss)
          Say (std::format ("was put back from {} to {}: not below {:.1f} any more", Text (last), Text (robot.pos), deep));

        ground.abyss = std::max (ground.abyss, deep);
        way.state    = way_s::none;
      }

      fell = last.y - robot.pos.y;
      last = robot.pos;
      seen = now;
    }

    ReadLines ();

    // The lines the game held it to, for the next runs
    if (runner.fair)
    {
      std::vector <vec_s> fresh;

      {
        std::scoped_lock hold (held_line.lock);

        if (held_line.kept < held_line.all.size ())
          fresh = held_line.all [held_line.kept++];
      }

      std::string text;

      for ( size_t i = 0, n = 0 ; i < fresh.size () ; ++i )
      {
        if (i % 3 == 0 || i + 1 == fresh.size ())
          text += std::format ("{}line\t{}\t{:.2f}\t{:.2f}\t{:.2f}", n == 0 ? "" : "\n", n, fresh [i].x, fresh [i].y, fresh [i].z), ++n;
      }

      if (! text.empty ())
      {
        Learn (text);
        Say   (std::format ("is held to a line from {} to {}: {} such lines known", Text (fresh.front ()), Text (fresh.back ()), held_line.kept));
      }
    }

    // In the flight unit in the open: it is where the player is, and the player in one of its states
    {
      const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
      int32_t    state  = 0;
      bool       unit   = false;

      if (player != 0 && Peek (player + obj_state, state) && state >= 0x70 && state <= 0x7F)
        Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
        {
          if (vec_s p; id == 0x10010 && Peek (obj + obj_pos, p) && Flat (p, robot.pos) < 3.0f && std::abs (p.y - robot.pos.y) < 4.0f)
            unit = true;
        });

      if (unit != robot.riding)
      {
        robot.riding = unit;
        Say (unit ? "in the flight unit in the open: its guns shoot where the camera looks" : "out of the flight unit");
      }
    }

    // The zone it went for is done with: the game saw the player in it.  (The prologue's third area: hit,
    //   it was gone from the scripts within 2 s, before the robot counted it reached)
    if (robot.aim.kind == aim_e::zone && robot.aim.obj == 0 &&
          std::none_of (robot.zones.begin (), robot.zones.end (), [](const aim_s& z) { return z.id == robot.aim.id; }))
      robot.zoned = now;

    chose_at = 0;

    const aim_s next = Choose (now);

    if (next.kind != robot.aim.kind || next.id != robot.aim.id)
    {
      robot.stuck    = robot.bumps      = robot.searches = 0;
      robot.stuck_at = robot.near_since = 0.0;
      robot.fight_at = robot.fight_since = robot.best_at = now;
      robot.best_near = 1e9f;
      robot.fight_hp = next.hp;
      robot.close    = false;
      way.state      = way_s::none;

      if (next.kind != aim_e::none && ! (next.kind == aim_e::enemy && robot.aim.kind == aim_e::enemy))
        Say (std::format ( "goes for {} {:08x} at {}, {:.0f} m away", (next.id & 0xFFFFFF00) == access_at ? "an access point, to save there," : (next.id & 0xFFFFFF00) == mail_at ? "an access point" : (next.id & 0xFFFFFF00) == guide_at ? "a place from the guide" : (next.id & 0xFFFFFF00) == unit_at ? "a flight unit" : (next.id & 0xFFFFFF00) == weak_at ? "something to hack" : KindName (next.kind), next.id, Text (next.pos),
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

          // (Not the markers it was at: with two at once, the one it had just left was new again, and the
          //   robot went back and forth between them every 3 s.  Going to Pascal's village)
          std::erase_if (robot.tried, [](const auto& t) { return t.first.first != aim_e::goal; });
          robot.failed.clear ();
          way  .bad  .clear ();
        }
      }
    }

    // (Their talk has begun, so nothing waits for it now: not the same one again at once)
    if (robot.aim.kind == aim_e::person && next.id != robot.aim.id && robot.asked == robot.aim.id && now - robot.pressed < 4.0)
      robot.tried [{ robot.aim.kind, robot.aim.id }] = now + 60.0;

    // An enemy it turns to again and again and never gets near: left alone for a minute.  (The Forest
    //   Castle's throne room at 144 FPS: one 8.6 m below the walkway, at the edge of the floors the robot
    //     fights on, came and went as it walked over uneven ground, every 3 s for 90 s; each time held the
    //       put to the marker back 8 s (robot.fought), and the quiet time ran out.  At 60 FPS it was put)
    if (next.kind == aim_e::enemy)
    {
      auto& c = robot.chases [next.id];

      if (now - c.since > 60.0)
        c = { 0, now, 1e9f };

      c.nearest = std::min (c.nearest, Flat (next.pos, robot.pos));

      if (robot.aim.kind != aim_e::enemy || robot.aim.id != next.id)
        ++c.times;

      // (Unaided: not one that came four times in 3 s because the others around it fell, nor a boss, whose
      //   own place may be far below the floor)
      if (c.times >= 4 && c.nearest > 6.0f && next.obj != 0 && ! Clears (next.pos) && (! runner.unaided || (now - c.since > 15.0 && ! SK_FAR_EntityRate_IsBoss (next.type) && next.type != ringed_id)))
      {
        Say (std::format ( "leaves an enemy at {} for a minute: went for it {} times in {:.0f} s, never within {:.0f} m",
                             Text (next.pos), c.times, now - c.since, c.nearest ));

        robot.skip [next.obj] = now + 60.0;
        c = { 0, now, 1e9f };
      }
    }

    robot.aim = next;

    if (next.kind == aim_e::enemy)
      robot.fought = now;

    // Ordinary enemies that keep coming: on past them after three minutes.  (On the plain by the City Ruins'
    //   crater, 31 of them in 13 minutes, level 14 to its 10, until it had nothing left to heal with)
    if (auto& f = robot.field; runner.unaided && ! ring.on && robot.form == form_e::foot)
    {
      if (f.since == 0.0 || Flat (f.at, robot.pos) > 60.0f)
      {
        f.at    = robot.pos;
        f.since = now;
        f.items = runner.fair ? SK_FAR_RobotGear_Healing () : 0;
        f.met.clear ();
      }

      // (Four recovery items gone here: they cost it more than they are worth.  On the way to the attacked camp 16
      //   machines took 20 of its 27, and more came)
      const bool costly = runner.fair && f.items - SK_FAR_RobotGear_Healing () >= 4;

      if (next.kind == aim_e::enemy)
        f.met.insert (next.id);

      //   (Not where the story goes on: the attack on the Resistance Camp ends with the last of them)
      //   (Nor in the machines' units: two 9S stood at the fifth floor's lift, which stays shut until then, and let themselves be hit)
      //   (Nor among the Red Girls: the last two of 130 are what the scene ends with)
      if ((now - f.since > 180.0 || costly) && ! robot.unit && ! runner.place.starts_with ("298_") && f.met.size () >= (costly ? 4u : 8u) && now > f.pass && ! robot.goals.empty () && now > robot.seek_until + 60.0 && now > robot.fight_till + 60.0 &&
            std::none_of (robot.goals.begin (), robot.goals.end (), [&](const aim_s& g) { return Flat (g.pos, robot.pos) < 60.0f; }) &&
            std::none_of (robot.enemies.begin (), robot.enemies.end (), [&](const aim_s& a) { return SK_FAR_EntityRate_IsBoss (a.type) || a.most >= (costly ? 12000 : 5000); }))
      {
        Say (std::format ("has fought {} enemies here in {:.0f} s{}, and more come: on past them for a minute", f.met.size (), now - f.since, costly ? std::format (" and used {} recovery items", f.items - SK_FAR_RobotGear_Healing ()) : ""));

        f.pass  = now + 60.0;
        f.since = now;
        f.items = runner.fair ? SK_FAR_RobotGear_Healing () : 0;
        f.met.clear ();
      }
    }
  }

  // A shut gate across the way it knows, near enough: up to it, and it is opened with the button like anything else to use
  bool
  FindGate (double now)
  {
    auto& c = crumbs;

    if (Sole ().empty () || ! c.on)
      return false;

    for ( const aim_s& g : robot.grates )
    {
      if (Flat (g.pos, robot.pos) > 9.0f || std::abs (g.pos.y - robot.pos.y) > 3.0f)
        continue;

      if (const auto t = robot.tried.find ({ g.kind, g.id }); t != robot.tried.end () && t->second > now)
        continue;

      for ( size_t i = c.at ; i + 1 < c.path.size () && i < c.at + 20 ; ++i )
      {
        const vec_s& p = c.all [c.path [i]].pos;
        const vec_s& q = c.all [c.path [i + 1]].pos;

        const float dx = q.x - p.x, dz = q.z - p.z, l = std::max (dx * dx + dz * dz, 0.01f);
        const float t_ = std::clamp (((g.pos.x - p.x) * dx + (g.pos.z - p.z) * dz) / l, 0.0f, 1.0f);

        if (Flat (g.pos, { p.x + dx * t_, 0.0f, p.z + dz * t_ }) > 1.2f || std::abs (p.y + (q.y - p.y) * t_ - g.pos.y) > 2.0f)
          continue;

        Say (std::format ("a shut gate across its way, at {}: opens it", Text (g.pos)));

        robot.look_at    = g;
        robot.look_until = now + 12.0;
        return true;
      }
    }

    return false;
  }

  // A crate it can push out of the way: to one of its sides the search for a way got to, with room behind the
  //   crate.  (In the scrap wall across the City Ruins' street one fills the only gap, and slides along inside
  //     of the wall)
  bool
  FindCrate (double now)
  {
    const spot_s* beside = nullptr;
    vec_s         crate;
    int           side = 0;
    uint32_t      id   = 0;
    bool          pull = false;

    // (A puzzle with them: in the order that solves it, and none of the others.  In the Resistance Camp's store room the one
    //   at the left goes all the way to the back, and through the gap it leaves behind the next one to the side)
    //   (At least that far, in metres: a crate it had let go of half way goes on from where it stands)
    struct plan_s { const char* when; vec_s crate, from; float least = 1.0f; };

    static constexpr plan_s plans [] = {
      { "q650/RUN_1", { 325.3f, 9.5f, 666.3f }, { 326.6f, 9.5f, 667.8f } },
      { "q650/RUN_1", { 328.1f, 9.5f, 656.7f }, { 326.5f, 9.5f, 658.0f } },

      // (The second time: the front one of the two in the middle to the side, the one behind it to the back, and the first one to the
      //   front again: that is the way to the chest at the right.  Then the one at the back, and the last one all the way to the front)
      { "q651/RUN_1", { 333.8f, 9.5f, 663.0f }, { 332.3f, 9.5f, 664.3f }, 2.3f },
      { "q651/RUN_1", { 332.0f, 9.5f, 660.9f }, { 333.3f, 9.5f, 662.4f }, 7.5f },
      { "q651/RUN_1", { 335.9f, 9.5f, 661.3f }, { 334.6f, 9.5f, 659.8f }, 2.3f },
      { "q651/RUN_1", { 322.4f, 9.5f, 658.1f }, { 323.7f, 9.5f, 659.6f }, 2.0f },
      { "q651/RUN_1", { 321.7f, 9.5f, 665.9f }, { 320.4f, 9.5f, 664.4f }, 7.5f },

      // (The third time, on a roof: the man's way out, which is the way in to where the other one is pushed from, then the way to him)
      { "q652/RUN_1", { -83.5f, 16.5f, 285.2f }, { -81.65f, 16.5f, 285.2f }, 2.3f },
      { "q652/RUN_1", { -78.0f, 16.5f, 293.5f }, { -78.0f, 16.5f, 291.7f }, 2.3f },
    };

    for ( const auto& p : plans )
    {
      if (Sole ().empty () || Flat (robot.pos, p.crate) > 60.0f || SK_FAR_DebugTools_HasToken (p.when) != 1)
        continue;

      for ( const auto& b : robot.blocks )
      {
        const float len   = std::max (Flat (p.crate, p.from), 0.1f);
        const vec_s dir   = { (p.crate.x - p.from.x) / len, 0.0f, (p.crate.z - p.from.z) / len };
        const float along = (b.pos.x - p.crate.x) * dir.x + (b.pos.z - p.crate.z) * dir.z;

        if (along < -1.0f || along > p.least || Flat (b.pos, { p.crate.x + dir.x * along, p.crate.y, p.crate.z + dir.z * along }) > 0.8f)
          continue;

        if (robot.crates [b.id] > now)
          return false;

        const vec_s from = { p.from.x + dir.x * along, p.from.y, p.from.z + dir.z * along };

        Say (std::format ("goes to push the crate at {}, the next one that is to be moved, to {}", Text (b.pos), Text (from)));

        robot.look_at      = { };
        robot.look_at.kind = aim_e::zone;
        robot.look_at.id   = 0xE2000000u + static_cast <uint32_t> (robot.looks++);
        robot.look_at.pos  = from;
        robot.beside       = b.pos;
        robot.beside_side  = { b.id, -1 };
        robot.beside_pull  = false;
        robot.look_until   = now + 150.0; // (from the edge of the roof the search for the way round to the first one took longer than 45 s)

        return true;
      }
    }

    if (! Sole ().empty () && std::any_of (std::begin (plans), std::end (plans), [](const plan_s& p) { return Flat (robot.pos, p.crate) < 60.0f && SK_FAR_DebugTools_HasToken (p.when) == 1; }))
      return false;

    // (Or towards itself, if there is no side to push it from and next to nowhere else to go.  In the Forest Castle's
    //   cellar one stands at the wall, 3 m beside the hole in the ceiling that is the only way out)
    for ( int pass = 0 ; pass < (runner.unaided && way.spots.size () < 300 ? 2 : 1) && beside == nullptr ; ++pass )
    for ( const auto& b : robot.blocks )
    {
      float q [4] = { };

      if (robot.crates [b.id] > now || Flat (b.pos, robot.pos) > 80.0f || ! Peek (b.obj + obj_turn, q))
        continue;

      // (Not one far below: out of that cellar at last, it jumped back down to push it)
      if (runner.unaided && b.pos.y < robot.pos.y - 3.0f)
        continue;

      if (pass == 1 && robot.pulls [b.id] >= 8)
        continue;

      const float front = std::atan2 (2.0f * (q [0] * q [2] + q [3] * q [1]), 1.0f - 2.0f * (q [0] * q [0] + q [1] * q [1]));

      for ( int i = 0 ; i < 4 ; ++i )
      {
        const float x = std::sin (front + 1.5707963f * static_cast <float> (i)), z = std::cos (front + 1.5707963f * static_cast <float> (i));

        // (It can be pushed from some sides only)
        if (((pass == 0 ? robot.no_push : robot.no_pull) [b.id] >> i) & 1)
          continue;

        // (Half of it is 1.1 m or so)
        if (pass == 0 ? Ray ({ b.pos.x + x * 1.4f, b.pos.y + 1.0f, b.pos.z + z * 1.4f }, { b.pos.x + x * 2.4f, b.pos.y + 1.0f, b.pos.z + z * 2.4f }, nullptr)
                      : Ray ({ b.pos.x - x * 1.4f, b.pos.y + 1.0f, b.pos.z - z * 1.4f }, { b.pos.x - x * 4.8f, b.pos.y + 1.0f, b.pos.z - z * 4.8f }, nullptr))
          continue;

        for ( const auto& s : way.spots )
        {
          const float d = Flat (b.pos, s.pos);

          if (d < 2.6f && d > 1.0f && std::abs (b.pos.y - s.pos.y) < 1.5f && ((b.pos.x - s.pos.x) * x + (b.pos.z - s.pos.z) * z) / d > 0.85f && (beside == nullptr || s.cost < beside->cost))
          {
            beside = &s;
            crate  = b.pos;
            side   = i;
            id     = b.id;
            pull   = pass == 1;
          }
        }
      }
    }

    if (beside == nullptr)
      return false;

    Say (std::format ("goes to {} a crate, to {}", pull ? "pull" : "push", Text (beside->pos)));

    robot.look_at      = { };
    robot.look_at.kind = aim_e::zone;
    robot.look_at.id   = 0xE2000000u + static_cast <uint32_t> (robot.looks++);
    robot.look_at.pos  = beside->pos;
    robot.beside       = crate;
    robot.beside_side  = { id, side };
    robot.beside_pull  = pull;
    robot.look_until   = now + 45.0;

    return true;
  }

  // A lift that goes to about the height of where it wants to: its doors stand one above the other.  To the one
  //   the search for a way got to.  (Up from below the abandoned factory: a door at the end of the hall there, another
  //     181 m above it, and no marker)
  bool
  FindLift (double now, vec_s to)
  {
    struct door_s { uint32_t handle; vec_s pos; bool up; };

    std::vector <door_s> doors;

    // (Below the theatre in the Amusement Park, and there is no other way out: up, however high the place it wants is)
    const auto cellar = [](const vec_s& p) { return p.x > 828.0f && p.x < 965.0f && p.z > 275.0f && p.z < 345.0f && p.y > -9.0f && p.y < 7.0f; };

    if (cellar (robot.pos) && ! cellar (to))
      to.y = 13.3f;

    if (ring.on || robot.form != form_e::foot || std::abs (to.y - robot.pos.y) < 4.0f)
      return false;

    // (The story waits on this floor: the way goes on here.  Out of the abandoned factory the marker is 80 m below
    //   the walkways that lead there, and it took the lift back down to where the boss was)
    bool waits = false;

    for ( const auto& z : robot.zones )
    {
      // (Down: one it has been to counts too.  With that behind it, it took the lift down for a trader)
      //   (Nor on its way to a side quest's place: that is not the story's)
      if (const auto b = robot.by_zone.find (z.id); robot.aim.kind != aim_e::quest && (to.y < robot.pos.y || b == robot.by_zone.end () || b->second.least > 4.0f) &&
            std::abs (z.pos.y - robot.pos.y) < 3.0f && Flat (z.pos, robot.pos) < 150.0f && Flat (z.pos, robot.pos) > 4.0f)
        waits = true;
    }

    Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
    {
      // (F0210h: the lifts in the machines' units, each from its door to the next floor and no further, with no door there)
      if (vec_s p; (id == 0xF0202 || id == 0xF0203 || id == 0xF0210) && Peek (obj + obj_pos, p) && Flat (p, robot.pos) < 120.0f)
        doors.push_back ({ handle, p, id == 0xF0210 });
    });

    // (Those that are only there once it stands before them: below the theatre in the Amusement Park.  And the abandoned mall's, for
    //   the room below it and nothing else: that is 11 m down, once the last of the Lunar Tears was found)
    static constexpr struct { vec_s at; float other, wide; const char* when; } known [] = { { { 836.2f, 13.3f, 305.5f },  1.3f,  0.0f, nullptr },
                                                                                             { { 115.6f,  7.2f, -190.0f }, -4.8f, 60.0f, "ShoppingMall_ElevatorUnlock" } };

    for ( const auto& k : known )
    {
      //   (Or out of that room again, wherever to)
      const bool out = k.wide > 0.0f && Flat (k.at, robot.pos) < k.wide && std::abs (robot.pos.y - k.other) < 3.0f && to.y > k.other + 3.0f;

      if (Flat (k.at, robot.pos) > 120.0f || (k.wide > 0.0f && ! out && (Flat (k.at, to) > k.wide || std::abs (to.y - k.other) > 3.0f)) || (k.when != nullptr && SK_FAR_DebugTools_HasToken (k.when) != 1))
        continue;

      if (out)
        to.y = std::max (to.y, k.at.y + 5.0f);

      const uint32_t n = 2 * static_cast <uint32_t> (&k - known);

      //   (Often only the one on its own floor is)
      for ( const door_s& d : { door_s { 0xE3FF0000u + n, k.at, false }, door_s { 0xE3FF0001u + n, { k.at.x, k.other, k.at.z }, false } } )
      {
        std::erase_if (doors, [&](const door_s& o) { return Flat (o.pos, d.pos) < 2.0f && std::abs (o.pos.y - d.pos.y) < 3.0f; });
        doors.push_back (d);
      }
    }

    // (The units' lifts are shut until their floor is done with.  And from the fifth floor of the one in the forest the last goes
    //   up 56 m, with the marker outside, 7 m up)
    //   (The theatre's goes 12 m down, and who sits there does so 1.6 m above its lower end)
    if (waits || std::abs (to.y - robot.pos.y) < 12.0f)
      std::erase_if (doors, [&](const door_s& d) { return ! d.up && (waits || d.handle < 0xE3FF0000u); });

    if (std::any_of (robot.enemies.begin (), robot.enemies.end (), [](const aim_s& e) { return std::abs (e.pos.y - robot.pos.y) < 8.0f; }))
      std::erase_if (doors, [](const door_s& d) { return d.up; });

    const spot_s* best = nullptr;
    const door_s* door = nullptr;

    for ( const auto& a : doors )
    {
      // (Not one that is further from it than here: up on the round tower under the abandoned factory it went for
      //   one 90 m below, back down all it had climbed)
      if (std::abs (to.y - a.pos.y) > std::abs (to.y - robot.pos.y) + 12.0f)
        continue;

      if (robot.rides [a.handle] > now || std::any_of (robot.no_lifts.begin (), robot.no_lifts.end (), [&](const vec_s& p) { return Flat (p, a.pos) < 2.0f && std::abs (p.y - a.pos.y) < 3.0f; }))
        continue;

      if (a.up ? to.y < a.pos.y + 4.0f || std::abs (a.pos.y - robot.pos.y) > 3.0f : std::none_of (doors.begin (), doors.end (), [&](const door_s& b)
            { return ! b.up && Flat (a.pos, b.pos) < 1.5f && std::abs (a.pos.y - b.pos.y) > 8.0f && std::abs (to.y - b.pos.y) + 8.0f < std::abs (to.y - a.pos.y); }))
        continue;

      for ( const auto& s : way.spots )
      {
        if (Flat (s.pos, a.pos) < (a.up ? 4.5f : 3.0f) && std::abs (s.pos.y - a.pos.y) < 1.5f && (best == nullptr || s.cost < best->cost))
        {
          best = &s;
          door = &a;
        }
      }
    }

    if (best == nullptr)
      return false;

    Say (std::format ("goes for the lift at {}, to get to {}", Text (door->pos), Text (to)));

    robot.rides [door->handle] = now + 180.0;

    robot.look_at      = { };
    robot.look_at.kind = aim_e::zone;
    robot.look_at.id   = 0xE3000000u + static_cast <uint32_t> (robot.looks++);
    robot.look_at.pos  = best->pos;
    robot.look_until   = now + 100.0;
    robot.look_up      = door->up;

    return true;
  }

  // There is no way on
  void
  Stuck (double now, float dist)
  {
    robot.stuck_at    = 0.0;
    robot.found_until = 0.0;
    way.state         = way_s::none;
    robot.stuck++;

    if (crumbs.on)
      ShutCrumbs (robot.pos);

    // (Next to nowhere to go: once more, with the leaps that need a dash at their top)
    if (runner.unaided && robot.form == form_e::foot && way.spots.size () < 300 && dist > 3.0f && ! robot.dashes && ! ring.on && robot.climb.begun == 0.0 && robot.leap.begun == 0.0)
    {
      robot.dashes = true;
      robot.penned = now;
      ground.clear (0.0);
      AskAnew ();

      Say (std::format ("only {} places to go to from here: looks for leaps with a dash too", way.spots.size ()));
      return;
    }

    // (In a hole, or caught between rubble no ray sees: next to no ground to go on.  Out of it with a jump,
    //   each time another way.  In the Forest Castle, below the broken balcony)
    if (runner.fair && robot.form == form_e::foot && way.spots.size () < 100 && dist > 3.0f && robot.climb.begun == 0.0 && ! InStore (true))
    {
      static constexpr float turns [6] = { 0.0f, 3.14159f, 0.7f, -0.7f, 2.4f, -2.4f };

      const float angle = std::atan2 (robot.aim.pos.z - robot.pos.z, robot.aim.pos.x - robot.pos.x) + turns [robot.outs++ % 6];

      robot.out_at = now;
      robot.out_to = { robot.pos.x + 12.0f * std::cos (angle), robot.pos.y, robot.pos.z + 12.0f * std::sin (angle) };

      Say (std::format ("only {} places to go to from here: jumps towards {}", way.spots.size (), Text (robot.out_to)));
    }

    // (Something to pick up: not again.  Below the same balcony it looked for a way to one four times a second)
    if (robot.item != 0 && robot.aim.id == robot.item)
    {
      robot.items_done.insert (robot.item);
      robot.item = 0;
    }

    // Unaided: the same again a little later, from another place perhaps.  A picture of where it is
    const auto gives_up = [&](void)
    {
      if (now - robot.lost_at > 20.0)
      {
        robot.lost_at = now;
        SK::SteamAPI::TakeScreenshot (SK_ScreenshotStage::BeforeOSD, false);
      }

      Say (std::format ( "finds no way from {} to {} {:08x} at {}, {:.0f} m away; the nearest it found is {}, {:.1f} m left", Text (robot.pos),
                           KindName (robot.aim.kind), robot.aim.id, Text (robot.aim.pos), dist,
                             way.path.empty () ? "none" : Text (way.path.back ().pos), way.path.empty () ? -1.0f : Left (way.path.back ().pos) ));

      runner.scenes [runner.scene].runs [runner.run].lost++;

      // (The leaps it missed: all of them once more, every four minutes at the most.  In the abandoned factory
      //   the only one up the broken stairs was off the list after a blow had struck it down twice)
      //   (Not while it falls: next to no ground there)
      if (runner.unaided && ! way.missed.empty () && way.spots.size () >= 100 && now - robot.forgave > 240.0)
      {
        robot.forgave = now;

        Say (std::format ("tries the {} leaps it missed once more", way.missed.size ()));
        way.missed.clear ();

        // (And the ways it knows that it could not walk: one of them was right.  In the City Ruins it missed the climb to the
        //   abandoned factory twice, walked on along the street, and stood at that one's dead end for ten minutes)
        crumbs.shut.clear ();
        crumbs.off_until = crumbs.part_at = crumbs.asked_at = 0.0;
      }

      // (A zone it finds no way to a second time: not again for three minutes.  In the Resistance Camp one
      //   11 m below the floor took it 8 s of looking for a way, every 20 s)
      const auto failed = robot.failed.find ({ robot.aim.kind, robot.aim.id });

      robot.tried [{ robot.aim.kind, robot.aim.id }] = now + (robot.aim.kind != aim_e::goal && failed != robot.failed.end () && failed->second >= 2 ? 180.0 : 8.0);

      // (Several to be hacked, in any order: the others first.  One of the six in the City Ruins is on a roof 19 m from the next)
      if (robot.aim.kind == aim_e::goal && robot.goals.size () > 1 && HacksLeft ())
        robot.tried [{ robot.aim.kind, robot.aim.id }] = now + 600.0;

      const vec_s wanted                             = robot.aim.pos;
      robot.aim                                      = { };

      robot.halts     = 0;
      robot.halt_dist = 1e9f;

      // A zone the story waits for the player in, near enough: there first, until it is there
      const aim_s* zone = nullptr;

      for ( const auto& z : robot.zones )
      {
        const auto t = robot.tried.find ({ z.kind, z.id });

        if ((t == robot.tried.end () || t->second < now) && Flat (z.pos, robot.pos) < 80.0f && std::abs (z.pos.y - robot.pos.y) < 15.0f &&
              (zone == nullptr || Flat (z.pos, robot.pos) < Flat (zone->pos, robot.pos)))
          zone = &z;
      }

      // A footbridge that hangs, 100 m off at most: where the search got nearest to it, to shoot it down
      const spot_s* from = nullptr;

      for ( const auto& b : robot.hung )
        for ( const auto& s : way.spots )
          if (Flat (b, robot.pos) < 100.0f && Flat (b, s.pos) < 36.0f && std::abs (b.y - s.pos.y) < 20.0f && (from == nullptr || s.cost < from->cost))
            from = &s;

      if (from == nullptr && ((runner.unaided && FindLift (now, wanted)) || FindCrate (now)))
        return;

      if (from != nullptr)
      {
        Say (std::format ("goes to shoot down a footbridge, to {}", Text (from->pos)));

        robot.look_at      = { };
        robot.look_at.kind = aim_e::zone;
        robot.look_at.id   = 0xE1000000u + static_cast <uint32_t> (robot.looks++);
        robot.look_at.pos  = from->pos;
        robot.look_until   = now + 45.0;
      }

      else if (zone != nullptr)
      {
        robot.look_at    = *zone;
        robot.look_until = now + 45.0;
      }

      // Something may open or begin somewhere else (Engels gets up once the player is at the side of the
      //   bridge): to the place furthest from those it has been to, of 300 of those the search got to
      else if (way.spots.size () > 30 && robot.form == form_e::foot)
      {
        const aim_s* best = nullptr;
        aim_s        place;
        float        most = 2.0f;

        robot.been.push_back (robot.pos);

        for ( size_t i = 0 ; i < 300 ; ++i )
        {
          const spot_s& s = way.spots [(i * 7919 + 13 * robot.looks) % way.spots.size ()];

          if (s.leap || s.cost > 80.0f)
            continue;

          float far_off = 25.0f;

          for ( const auto& b : robot.been )
            far_off = std::min (far_off, std::hypot (s.pos.x - b.x, s.pos.y - b.y, s.pos.z - b.z));

          if (const float worth = far_off - 0.1f * s.cost - 0.05f * Left (s.pos); worth > most || best == nullptr)
          {
            most      = worth;
            place.pos = s.pos;
            best      = &place;
          }
        }

        if (best != nullptr)
        {
          place.kind       = aim_e::zone;
          place.id         = 0xE0000000u + static_cast <uint32_t> (robot.looks++);
          robot.look_at    = place;
          robot.look_until = now + 20.0;

          if (robot.been.size () > 60)
            robot.been.erase (robot.been.begin (), robot.been.begin () + 20);
        }
      }
    };

    // To an access point: from another side
    if (robot.aim.kind == aim_e::quest && ((robot.aim.id & 0xFFFFFF00) == access_at || (robot.aim.id & 0xFFFFFF00) == guide_at || (robot.aim.id & 0xFFFFFF00) == mail_at || (robot.aim.id & 0xFFFFFF00) == unit_at || (robot.aim.id & 0xFFFFFF00) == weak_at))
    {
      robot.tried [{ robot.aim.kind, robot.aim.id }] = now + 60.0;
      robot.aim                                      = { };
      return;
    }

    // For a side quest: from another side, or to another place of its circle
    if (robot.aim.kind == aim_e::quest)
    {
      Say (std::format ( "finds no way from {} to {} for side quest {}, {:.0f} m away", Text (robot.pos), Text (robot.aim.pos), QuestName (robot.errand.quest), dist ));

      // (A crate first: the canyon machine's quest begins behind one that closes the way on)
      //   (And a lift: the machine that makes games sits below the theatre in the Amusement Park)
      if (const vec_s to = robot.aim.pos; runner.unaided && (FindLift (now, to) || FindCrate (now)))
        return;

      robot.errand.lost++;
      robot.tried [{ robot.aim.kind, robot.aim.id }] = now + 60.0;
      robot.aim                                      = { };
      return;
    }

    // As near as it gets (a closed door): waiting there will do.  (Not 8 m or more above it, on the
    //   Amusement Park's stage 38 m over its marker: "2 m away" to it, it waited there 90 s.  Nor a floor
    //     or more below it: the City Ruins' rooftop marker 53 m up, and the robot waited under it 100 s;
    //       Pascal's upper floor, 4.4 m up, the same)
    if (dist < 6.0f && std::abs (robot.pos.y - robot.aim.pos.y) < 3.0f)
    {
      robot.close = true;
      return;
    }

    // In a room off the Bunker's ring, and what it goes for is round the ring: put out on the corridor
    //   at its own place round, to go round from there.  (The command room is 9 m below the corridor and
    //     44 m along the axis; the path search found no way up, and the hangar's deck is 90 deg round)
    if (vec_s out = robot.aim.pos; robot.aim.ringed)
    {
      float d = 0.0f;

      if (RingWay (out, d) == ring_e::out)
      {
        if (runner.unaided)
          return gives_up ();

        out.y += 0.3f;

        Say (std::format ("finds no way out to the ring's corridor from {}: put to {}", Text (robot.pos), Text (out)));

        runner.scenes [runner.scene].runs [runner.run].puts++;
        robot.put_from = robot.pos;
        Put (out, robot.aim.pos, 1.0);

        runner.moved = now;               // (Somewhere new: the scene gets its time again)
        return;
      }
    }

    // (Another marker is shown: that one first, as when no way is found)
    if (runner.unaided && robot.aim.kind == aim_e::goal && robot.form == form_e::foot && ! ring.on)
    {
      const auto other = std::find_if (robot.goals.begin (), robot.goals.end (), [&](const aim_s& g)
      {
        const auto t = robot.tried.find ({ aim_e::goal, g.id });

        // (Not one beside it with both far off: the way there is the same.  With three markers at the crater's tower, 280 m away, it was
        //   to another one each time something stood in its way, down a ladder for one and up again for the next)
        return g.id != robot.aim.id && Flat (g.pos, robot.aim.pos) > (dist > 120.0f ? 0.4f * dist : 5.0f) && ! (robot.visits.contains (g.id) && robot.visits [g.id] > 1) &&
                 (t == robot.tried.end () || t->second < now);
      });

      if (other != robot.goals.end ())
      {
        Say (std::format ("is stuck {:.0f} m from the marker at {}: to the other one at {} first", dist, Text (robot.aim.pos), Text (other->pos)));

        const bool panel = std::any_of (robot.panels.begin (), robot.panels.end (), [&](const auto& p) { return Flat (p.second, robot.aim.pos) < 1.0f; });

        AskAnew ();
        robot.tried [{ aim_e::goal, robot.aim.id }] = now + (panel ? 30.0 : HacksLeft () ? 600.0 : 60.0);
        runner.moved = now;
        return;
      }
    }

    if (robot.aim.kind == aim_e::goal && robot.put != robot.aim.id)
    {
      Say (std::format ("is stuck {:.0f} m away at {}: looks for what opens the way", dist, Text (robot.pos)));

      robot.blocked    = robot.aim.id;
      robot.blocked_at = now;

      // (A crate first: it may be what fills the gap)
      if (runner.unaided && FindCrate (now))
        return;

      // (Every second time: a gate may have opened, but the walls it saw are most likely still there)
      if (++robot.blocks_seen % 2 == 0)
      {
        seen_walls.clear ();
        gone_steps.clear ();
      }

      // (The scene gets its time again: looking around and the put after it take a minute and more.  The
      //   Flooded City, 80_20: stuck at 49 s, and the run ended at 90 s while the robot tried a zone)
      runner.moved = now;
      return;
    }

    // (Something else from the next look around on.  A zone the story waits for, at the second time, or
    //   the first for its marker's own: put there, as by a marker; the prologue factory's had no way the
    //     path search found, 45 m down from the marker)
    if (robot.aim.kind != aim_e::goal)
    {
      const int failed = ++robot.failed [{ robot.aim.kind, robot.aim.id }];

      if (robot.aim.kind != aim_e::zone || failed != (robot.aim.story ? 1 : 2))
      {
        robot.tried [{ robot.aim.kind, robot.aim.id }] = now + (failed < 3 ? 10.0 : 60.0);
        robot.aim                                      = { };
        return;
      }
    }

    if (runner.unaided)
      return gives_up ();

    // Where the first run got there on foot, the next has to as well: something did not open
    auto&        runs  = runner.scenes [runner.scene].runs;
    const run_s& first = runs.front ();

    //   (Not where the first run was put as well.  The Forest Castle's throne, 60_20: at 60 FPS put to
    //     the last marker, 475 m off, as its second; at 144 it had been put to another marker, which at
    //       60 it reached on foot, and waited 115 s at the last one's 438 m)
    if (runner.run > 0 && first.finished && robot.aim.kind == aim_e::goal && ! first.put_to.contains (robot.aim.id) &&
          runs [runner.run].marker_puts >= first.marker_puts)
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

    if (robot.aim.kind == aim_e::goal)
    {
      runs [runner.run].marker_puts++;
      runs [runner.run].put_to.insert (robot.aim.id);
    }

    // A few metres before it, on this side; after that right there.  (A zone: right there, it has to be in
    //   it.  The Amusement Park's stage zone, from right below it: put 5 m to one side, nothing happened)
    vec_s to = robot.aim.pos;

    if (robot.stuck % 2 == 1 && robot.aim.kind != aim_e::zone && dist > 1.0f)
    {
      to.x += (robot.pos.x - to.x) / dist * 5.0f;
      to.z += (robot.pos.z - to.z) / dist * 5.0f;
    }

    // A zone's middle may be under the floor (the prologue factory's gate, 20 m tall, 2 m below it: put
    //   there, the player fell and the game took her back): on the floor in it nearest its middle, of
    //     the first four down from its top (a roof may be above the one walked on)
    if (robot.aim.kind == aim_e::zone && robot.aim.tall > 0.5f)
    {
      const float mid   = to.y, low = mid - robot.aim.tall - 2.0f;
      float       from  = mid + robot.aim.tall,
                  ground = std::numeric_limits <float>::quiet_NaN ();

      for ( int i = 0 ; i < 4 && from > low ; ++i )
      {
        vec_s hit, normal;

        if (! Ray ({ to.x, from, to.z }, { to.x, low, to.z }, &hit, &normal))
          break;

        if (normal.y > 0.5f && (std::isnan (ground) || std::abs (hit.y - mid) < std::abs (ground - mid)))
          ground = hit.y;

        from = hit.y - 0.2f;
      }

      if (! std::isnan (ground))
        to.y = ground;
    }

    to.y += 0.3f;

    Say (std::format ("finds no way from {}, {:.0f} m away: put to {}", Text (robot.pos), dist, Text (to)));

    // (Not from under the same place, where the last put fell through: back there would be the fall
    //   again.  Route C's Amusement Park: put 565 m off, the player fell through ground not loaded yet,
    //     was put again from 9 m under it, then fell for good and was "put back" to there)
    const bool again = robot.put_aim == std::pair { robot.aim.kind, robot.aim.id } &&
                       Flat (robot.pos, to) < 3.0f && robot.pos.y < to.y - 1.5f;

    if (! again)
      robot.put_from = robot.pos;

    // Far off, the ground there loads after the put: held up to 12 s, until the player stands there
    //   (the Forest Castle 438 m off and the Amusement Park 565 m off, with five games running, fell
    //     through after the 4 s hold)
    Put (to, robot.aim.pos, dist > 200.0f ? 12.0 : dist > 60.0f ? 4.0 : 0.6);

    runner.moved = now;                   // (Somewhere new: the scene gets its time again)

    robot.put_aim   = { robot.aim.kind, robot.aim.id };
    robot.put_check = robot.hold_until + 4.0;
  }

  // Takes hold of a crate, to push it straight away from the player
  bool
  Push (double now, const aim_s& block)
  {
    auto& p = robot.push;

    p       = { };
    p.id    = block.id;
    p.since = p.moved = now;
    p.from  = p.last  = block.pos;

    // (It slides along one of its sides: the one that faces the player most)
    float dx = block.pos.x - robot.pos.x, dz = block.pos.z - robot.pos.z;
    int   side = -1;

    if (float q [4] = { }; Peek (block.obj + obj_turn, q))
    {
      const float front = std::atan2 (2.0f * (q [0] * q [2] + q [3] * q [1]), 1.0f - 2.0f * (q [0] * q [0] + q [1] * q [1]));
      float       most  = -1.0f;
      const float ox = dx, oz = dz;

      for ( int i = 0 ; i < 4 ; ++i )
      {
        const float x = std::sin (front + 1.5707963f * static_cast <float> (i)), z = std::cos (front + 1.5707963f * static_cast <float> (i));

        if (const float along = x * ox + z * oz; along > most)
        {
          most = along;
          dx   = x;
          dz   = z;
          side = i;
        }
      }
    }

    p.pull = std::exchange (robot.beside_pull, false) && robot.beside_side.first == block.id;

    if (side >= 0 && (((p.pull ? robot.no_pull : robot.no_push) [block.id] >> side) & 1))
    {
      p = { };
      return false;
    }

    const float len = std::max (std::hypot (dx, dz), 0.01f) * (p.pull ? -1.0f : 1.0f);

    p.dir = { dx / len, 0.0f, dz / len };

    if (p.pull)
      ++robot.pulls [block.id];

    Say (std::format ("{} a crate at {} from {}, towards {:.2f} {:.2f}", p.pull ? "pulls" : "pushes", Text (block.pos), Text (robot.pos), p.dir.x, p.dir.z));
    return true;
  }

  // Whether an enemy near enough to matter is in sight
  bool
  FoeNear (void)
  {
    return std::any_of (robot.enemies.begin (), robot.enemies.end (), [](const aim_s& e)
      { return Flat (e.pos, robot.pos) < 10.0f && std::abs (e.pos.y - robot.pos.y) < 5.0f &&
                 ! Ray ({ robot.pos.x, robot.pos.y + 1.2f, robot.pos.z }, { e.pos.x, e.pos.y + 1.2f, e.pos.z }, nullptr); });
  }

  // ... for as long as it moves, 20 s at most.  True while it is at it
  bool
  PushOn (double now, float& x, float& y, float& turn, uint32_t& buttons)
  {
    auto& p = robot.push;

    if (p.id == 0)
      return false;

    const auto  b    = std::find_if (robot.blocks.begin (), robot.blocks.end (), [&](const aim_s& a) { return a.id == p.id; });
    const bool  gone = b == robot.blocks.end ();
    vec_s       at   = p.last;

    if (! gone)
      Peek (b->obj + obj_pos, at);

    if (Flat (at, p.last) > 0.05f)
    {
      p.last  = at;
      p.moved = now;
    }

    // (Pulled a little way, or with next to nowhere to go: looks whether it is of use there)
    //   (Not one of a puzzle's: that one goes all the way)
    const bool planned = robot.beside_side.first == p.id && robot.beside_side.second < 0;
    const bool enough  = ! planned && (p.pull || robot.dashes) && Flat (at, p.from) > 1.9f;

    if (enough || gone || at.y < p.from.y - 1.0f || now - p.moved > (p.moved == p.since ? 4.0 : 2.5) || now - p.since > (planned ? 45.0 : 20.0) || FoeNear ())
    {
      Say (std::format ("lets go of the crate after {:.1f} s: {}, {:.1f} m from where it stood", now - p.since, gone ? "it is gone" : at.y < p.from.y - 1.0f ? "it fell" : "it stands", Flat (at, p.from)));

      const bool moved = gone || Flat (at, p.from) > 0.5f;

      robot.crates [p.id] = now + (enough || (p.pull && moved) ? 1.0 : moved ? 30.0 : 120.0);

      // (From where it stands now each side is worth a try again)
      if (moved)
      {
        robot.no_push.erase (p.id);
        robot.no_pull.erase (p.id);
      }

      // (Not that way again: another side of it, if it gets there)
      if (float q [4] = { }; ! planned && ! moved && ! gone && now - p.moved > 2.5 && Peek (b->obj + obj_turn, q))
      {
        const float front = std::atan2 (2.0f * (q [0] * q [2] + q [3] * q [1]), 1.0f - 2.0f * (q [0] * q [0] + q [1] * q [1]));

        for ( int i = 0 ; i < 4 ; ++i )
        {
          if ((std::sin (front + 1.5707963f * static_cast <float> (i)) * p.dir.x + std::cos (front + 1.5707963f * static_cast <float> (i)) * p.dir.z) * (p.pull ? -1.0f : 1.0f) > 0.9f)
            (p.pull ? robot.no_pull : robot.no_push) [p.id] |= 1 << i;
        }

        robot.crates [p.id] = now + 5.0;
      }

      robot.look_until    = 0.0;
      robot.blocked       = 0;
      robot.stuck_at      = 0.0;
      p                   = { };

      if (moved)
      {
        ground.clear (0.0);
        way.state = way_s::none;
        AskAnew ();

        if (planned)
          robot.errand.moved = now;
      }

      return false;
    }

    runner.moved = now;

    // (Still at letting go of the one before, it does not take hold: once more, then)
    const bool again = p.moved == p.since && now - p.since > 1.8 && now - p.since < 2.1;

    if (! again)
      buttons |= pad_b;

    if (now - p.since > 0.6 && ! (p.moved == p.since && now - p.since > 1.8 && now - p.since < 2.7))
      Steer ({ robot.pos.x + p.dir.x * 5.0f, robot.pos.y, robot.pos.z + p.dir.z * 5.0f }, x, y, turn);

    return true;
  }

  // The Amusement Park's roller coaster: the train waits at the station, goes round once and comes back.
  //   On to it, there it stays and fights what comes on to it; the game throws the player off at the opera
  //     house.  True while it is at it
  bool
  RideTrain (double now, float& x, float& y, float& turn, uint32_t& buttons)
  {
    auto& t = robot.train;
    vec_s p;

    // (Here for a side quest: none begins at its end.  For a stamp 2B went round with it, and stood in it at the station from then on)
    if (! runner.unaided || ! Sole ().empty () || t.obj == 0 || robot.form != form_e::foot || ! Peek (t.obj + obj_pos, p) || ! std::isfinite (p.x + p.y + p.z))
    {
      t.on = false;
      return false;
    }

    const auto apart = [](const vec_s& a, const vec_s& b) { return std::hypot (a.x - b.x, a.y - b.y, a.z - b.z); };

    if (now - t.was_at > 0.2)
    {
      const auto secs = static_cast <float> (now - t.was_at);

      t.speed   = secs < 1.0f ? apart (p,         t.was)    / secs : 0.0f;
      t.carried = secs < 1.0f ? apart (robot.pos, t.stands) / secs : 0.0f;
      t.stood   = t.speed > 0.3f ? 0.0 : t.stood == 0.0 ? now : t.stood;
      t.was     = p;
      t.stands  = robot.pos;
      t.was_at  = now;
    }

    // (Its place is the front car's, 26 m of cars behind it)
    const bool was = std::exchange (t.on, t.speed > 1.0f ? (t.on || t.carried > 7.0f) && apart (p, robot.pos) < 32.0f
                                                         : robot.pos.y > p.y + 0.7f && robot.pos.y < p.y + 6.0f && Flat (p, robot.pos) < 28.0f && (t.leapt != 0.0 || t.on));

    if (t.on)
    {
      if (! was)
        Say (std::format ("is on the train at {}", Text (robot.pos)));

      t.begun        = t.leapt = 0.0;
      runner.moved   = robot.best_at = now;
      robot.stuck_at = 0.0;
      way.state      = way_s::none;

      // (Nothing to walk to: only against someone next to it)
      const aim_s* foe = nullptr;

      for ( const auto& e : robot.enemies )
      {
        if (Flat (e.pos, robot.pos) < 4.5f && std::abs (e.pos.y - robot.pos.y) < 3.0f && (foe == nullptr || Flat (e.pos, robot.pos) < Flat (foe->pos, robot.pos)))
          foe = &e;
      }

      x = y = turn = 0.0f;

      if (foe != nullptr)
      {
        if (Flat (foe->pos, robot.pos) > 1.5f)
        {
          Steer (foe->pos, x, y, turn);
          x *= 0.4f;
          y *= 0.4f;
        }

        if (std::fmod (now, 0.24) < 0.1)
          buttons |= pad_x;
      }

      return true;
    }

    if (was)
    {
      Say (std::format ("is off the train at {}, the train at {}", Text (robot.pos), Text (p)));
      t.not_before = now + 5.0;
    }

    if (t.stood == 0.0 || now - t.stood < 0.5 || now < t.not_before || robot.leap.begun != 0.0 || robot.climb.begun != 0.0 ||
          Flat (p, robot.pos) > 45.0f || std::abs (robot.pos.y - p.y) > 3.0f)
    {
      t.begun = t.leapt = 0.0;
      return false;
    }

    // One of its cars: the nearest place on them
    vec_s best;
    float left = 1e9f;

    for ( int i = 0 ; i < 32 ; ++i )
    {
      const float angle = static_cast <float> (i % 8) * 0.7853982f, out = 3.0f + 5.0f * static_cast <float> (i / 8);
      const vec_s a     = { p.x + std::cos (angle) * out, p.y + 5.0f, p.z + std::sin (angle) * out };

      if (vec_s hit; Ray (a, { a.x, p.y + 0.7f, a.z }, &hit) && hit.y < p.y + 2.5f && Flat (hit, robot.pos) < left)
      {
        best = hit;
        left = Flat (hit, robot.pos);
      }
    }

    if (left > 1e8f)
      return false;

    if (t.begun == 0.0)
    {
      Say (std::format ("goes for the train at {}, {:.0f} m away: on to it at {}", Text (p), Flat (p, robot.pos), Text (best)));
      t.begun = now;
    }

    if (now - t.begun > 25.0)
    {
      Say (std::format ("does not get on the train from {}", Text (robot.pos)));

      t.begun      = t.leapt = 0.0;
      t.not_before = now + 30.0;
      return false;
    }

    runner.moved   = robot.best_at = now;
    robot.stuck_at = 0.0;
    way.state      = way_s::none;

    if (left < 3.5f && (t.leapt == 0.0 || now - t.leapt > 2.5))
      t.leapt = now;

    const double s = t.leapt == 0.0 ? 1e9 : now - t.leapt;

    if (s < 0.1 || (s > 0.4 && s < 0.5))
      buttons |= pad_a;

    if (left > 0.3f)
      Steer (best, x, y, turn);

    return true;
  }

  // Unaided: whether nothing is between the player and a place of the way (as wide as the player)
  bool
  Straight (const vec_s& p)
  {
    const float dx = p.x - robot.pos.x, dz = p.z - robot.pos.z, len = std::max (std::hypot (dx, dz), 0.01f);
    const float sx = -dz / len * 0.25f, sz = dx / len * 0.25f;

    const uint32_t kinds = std::exchange (ray_kinds, 1U);
    bool           free  = true;

    for ( const float side : { -1.0f, 1.0f } )
      free = free && ! Blocked ({ robot.pos.x + sx * side, robot.pos.y + 0.8f, robot.pos.z + sz * side },
                                { p.x         + sx * side, p.y         + 0.8f, p.z         + sz * side });

    ray_kinds = kinds;

    return free;
  }

  // ... and whether it is walked to in a straight line: floor all along, no ledge higher than a step.  (On a
  //   staircase of two flights side by side the next flight's first steps are straight ahead from the top of
  //     the one it comes up on, half a metre higher: it pressed against them and slid back down)
  bool
  Walkable (const vec_s& p)
  {
    const int steps = std::max (1, static_cast <int> (std::ceil (Flat (p, robot.pos) / 0.5f)));
    vec_s     foot  = robot.pos;

    if (way.side && ! way.spots.empty () && Deep (robot.pos, p) > 0.4f && std::abs (p.y - robot.pos.y) > 0.2f)
      return false;

    for ( int i = 1 ; i <= steps ; ++i )
    {
      const float t = static_cast <float> (i) / static_cast <float> (steps);
      spot_s      on;

      if (! StepTo (foot, robot.pos.x + (p.x - robot.pos.x) * t, robot.pos.z + (p.z - robot.pos.z) * t, on) || on.jump || on.pos.y < foot.y - 1.2f || on.pos.y > foot.y + 0.5f || (! robot.finals.empty () && Ends (on.pos)))
        return false;

      foot = on.pos;
    }

    return std::abs (foot.y - p.y) < 0.8f;
  }

  // Whether something low comes towards it along a belt; right before it does, a jump (over_until)
  bool
  Over (double now, float dx, float dz)
  {
    const auto to_ = [&](float up, float metres) { return vec_s { robot.pos.x + dx * metres, robot.pos.y + up, robot.pos.z + dz * metres }; };

    struct loads_s { loads_s (void) { belt_loads = true; } ~loads_s (void) { belt_loads = false; } } loads;

    vec_s hit;

    if (! Ray (to_ (0.45f, 0.0f), to_ (0.45f, 9.0f), &hit) || ray_surface != 0x300003F || Ray (to_ (2.3f, 0.0f), to_ (2.3f, 9.0f)))
      return false;

    if (now - robot.over_first > 15.0)
    {
      robot.over_first = now;
      robot.overs      = 0;
    }

    if (Flat (hit, robot.pos) < 2.6f && now > robot.over_until + 0.8 && robot.overs < 12)
    {
      robot.over_until = now + 0.1;

      if (robot.overs++ == 0)
        Say (std::format ("jumps over what comes along at {}", Text (hit)));
    }

    return true;
  }

  // A small machine on such a belt: hops, for in the air it makes 6.6 m/s against it, on foot 2.5.  Whether to leap now, and
  //   which way in the air (1 on, 0 down, -1 back), by the shots that are about: it has 480 health, each takes 172 and
  //     seven seconds of standing still
  bool
  Hops (double now, float ux, float uz, float& way_)
  {
    constexpr int   steps = 24;
    constexpr float step  = 0.05f, up = 14.5f, falls = 24.2f, crouch = 0.12f;

    static vec_s  was;
    static double at    = 0.0;
    static float  rises = 0.0f, ground_y = 0.0f;

    if (const auto t = static_cast <float> (now - at); t > 0.004f)
    {
      rises = t < 0.2f ? (robot.pos.y - was.y) / t : 0.0f;
      was   = robot.pos;
      at    = now;
    }

    vec_s      hit;
    const bool stands = Ray ({ robot.pos.x, robot.pos.y + 0.4f, robot.pos.z }, { robot.pos.x, robot.pos.y - 0.25f, robot.pos.z }, &hit) && std::abs (rises) < 2.0f;

    if (stands)
      ground_y = robot.pos.y;

    // Leaps after so long (or is up already), and goes that way in the air
    const auto meets = [&](float after, float goes)
    {
      float path [steps][3];
      float x = 0.0f, y = robot.pos.y, v = rises;
      bool  air = ! stands;

      for ( int i = 0 ; i < steps ; ++i )
      {
        path [i][0] = robot.pos.x + ux * x;
        path [i][1] = y;
        path [i][2] = robot.pos.z + uz * x;

        if (! air && static_cast <float> (i) * step >= after + crouch && after < 5.0f)
        {
          air   = true;
          v     = up;
          after = 9.0f;
        }

        if (air)
        {
          x += (goes > 0.5f ? 6.6f : goes < -0.5f ? -6.0f : 0.0f) * step;
          y += v * step - 0.5f * falls * step * step;
          v -= falls * step;

          if (v < 0.0f && y <= ground_y)
          {
            y   = ground_y;
            air = false;
          }
        }

        else
          x += 2.5f * step;
      }

      return SK_FAR_RobotDodge_Meets (path, steps, step, 0.45f);
    };

    way_ = 1.0f;

    if (! stands)
    {
      float best = -1.0f;

      for ( const float goes : { 1.0f, 0.0f, -1.0f } )
      {
        if (const float t = meets (9.0f, goes); t > best + 0.02f)
        {
          best = t;
          way_ = goes;
        }
      }

      return false;
    }

    float best = -1.0f, when = 0.0f;

    for ( const float after : { 0.0f, 0.1f, 0.2f, 0.35f, 0.5f, 9.0f } )
    {
      if (const float t = meets (after, 1.0f); t > best + 0.02f)
      {
        best = t;
        when = after;
      }
    }

    if (static double said = 0.0; when != 0.0f && now - said > 3.0)
    {
      said = now;
      Say (std::format ("lets a shot pass before it leaps, for {:.1f} s", when));
    }

    return when == 0.0f;
  }

  // On a belt that runs against it, what it goes for further along the same belt: straight on, no way looked for.
  //   (Below the abandoned factory each look for one, 10 m short of the place, ended back at the belt's start)
  bool
  UpBelt (double now, const vec_s& goal, vec_s& next, bool& jump)
  {
    vec_s v;

    const float dx = goal.x - robot.pos.x, dz = goal.z - robot.pos.z, d = std::hypot (dx, dz);

    if (! runner.unaided || robot.form != form_e::foot || now < robot.belt_off || d < 0.8f || d > 120.0f || std::abs (goal.y - robot.pos.y) > 12.0f || (now - robot.held_at > 15.0 && ! AsMachine ()) || ! OnBelt (v))
      return false;

    // (As long as there is more of the belt that way)
    const auto more = [&](const belt_s& l)
    {
      const float on = ((l.at.x - robot.pos.x) * dx + (l.at.z - robot.pos.z) * dz) / d;
      return on > 3.0f && on < 18.0f && Flat (l.at, { robot.pos.x + dx / d * on, 0.0f, robot.pos.z + dz / d * on }) < 3.0f && l.at.y - robot.pos.y < 1.2f && l.at.y - robot.pos.y > -4.5f;
    };

    if (dx * v.x + dz * v.z > -0.8f * d * std::hypot (v.x, v.z) || std::none_of (belts.begin (), belts.end (), more))
      return false;

    // (No nearer for 20 s: a way after all, for a minute)
    if (now - robot.belt_at > 3.0 || Flat (goal, robot.belt_to) > 2.0f)
    {
      robot.belt_to   = goal;
      robot.belt_best = d;
      robot.belt_from = now;

      Say (std::format ("runs up the belt to {}, {:.0f} m", Text (goal), d));
    }

    else if (d < robot.belt_best - 1.0f)
    {
      robot.belt_best = d;
      robot.belt_from = now;
    }

    robot.belt_at = now;

    // (Hit by a flying one's shots a small machine is carried back a good way: again all the same)
    if (now - robot.belt_from > (AsMachine () ? 60.0 : 20.0))
    {
      robot.belt_off = now + (AsMachine () ? 10.0 : 60.0);
      return false;
    }

    float on = 1.0f;

    // (Under presses it waits and runs instead: see Presses.  It hopped against one, and lay under it)
    const bool presses = std::any_of (robot.presses.begin (), robot.presses.end (), [&](const auto& e)
      {
        return Flat (e.second.pos, robot.pos) < 25.0f && std::abs (e.second.pos.y - robot.pos.y) < 6.0f;
      });

    if (AsMachine () && ! presses)
    {
      if (Hops (now, dx / d, dz / d, on) && now > robot.over_until + 0.3)
        robot.over_until = now + 0.1;

      if (on == 0.0f)
      {
        next           = robot.pos;
        jump           = now < robot.over_until;
        way.state      = way_s::none;
        robot.stuck_at = 0.0;
        return true;
      }
    }

    else
      Over (now, dx / d, dz / d);

    next           = { robot.pos.x + dx / d * 4.0f * on, robot.pos.y, robot.pos.z + dz / d * 4.0f * on };
    jump           = now < robot.over_until;
    way.state      = way_s::none;
    robot.stuck_at = 0.0;
    robot.gently   = false;
    return true;
  }

  // As a small machine, on a belt that runs against the way: where the way leaves it.  (The boxes that come along are in the
  //   way of each look for one.  In the abandoned factory 9S leapt up beside the belt's end and onto it again, and was
  //     carried back)
  bool
  EndOfBelt (double now, vec_s& end)
  {
    static vec_s    to;
    static double   at   = 0.0, seen = 0.0;
    static uint32_t whom = 0;

    vec_s v;

    if (! AsMachine () || ! OnBelt (v))
      return at != 0.0 && now - seen < 1.0 && AsMachine () && robot.aim.id == whom ? (end = to, true) : false;

    seen = now;

    if (at != 0.0 && now - at < 600.0 && robot.aim.id == whom && Flat (to, robot.pos) > 1.2f && Flat (to, robot.pos) < 130.0f && std::abs (to.y - robot.pos.y) < 6.0f)
    {
      end = to;
      return true;
    }

    at = 0.0;

    const float s = std::hypot (v.x, v.z);

    if (way.state != way_s::found || s < 0.5f)
      return false;

    float most = 0.0f;

    for ( size_t i = way.at ; i < way.path.size () ; ++i )
    {
      const auto& p  = way.path [i].pos;
      const float dx = p.x - robot.pos.x, dz = p.z - robot.pos.z, along = -(dx * v.x + dz * v.z) / s;

      // (To begin with it may lead round what comes along)
      if (std::abs (dx * v.z - dz * v.x) / s > 1.5f || std::abs (p.y - robot.pos.y) > 3.5f || along < most - 1.0f)
      {
        if (most > 6.0f)
          break;

        if (i > way.at + 12)
          return false;

        continue;
      }

      if (along > most)
      {
        most = along;
        to   = p;
      }
    }

    if (most < 8.0f)
      return false;

    at   = now;
    whom = robot.aim.id;
    end  = to;

    return true;
  }

  // A marker that hangs in the air, no higher than the player: the ground below it.  (Over the hole in the City Ruins'
  //   crater where Eve waits, 16 m up: every search looked at 120,000 places, a minute and a half each, and the way it
  //     had walked before ended too far below it)
  //   (Not in the machines' units: the marker at a lift hangs in its shaft)
  vec_s
  OnGround (const vec_s& to)
  {
    if (! runner.unaided || robot.unit || robot.aim.kind != aim_e::goal || Flat (robot.aim.pos, to) > 1.0f || RayFunction () == nullptr ||
          std::any_of (robot.opens.begin (), robot.opens.end (), [&](const auto& o) { return o.id == robot.aim.id || o.id + 1 == robot.aim.id; }))
      return to;

    if (const auto known = robot.in_air.find (robot.aim.id); known != robot.in_air.end () && Flat (known->second, to) < 1.0f)
      return known->second;

    struct kinds_s { uint32_t was = std::exchange (ray_kinds, 1U); ~kinds_s (void) { ray_kinds = was; } } kinds;

    vec_s hit;

    if (to.y > robot.pos.y + 4.0f || ! Ray ({ to.x, to.y + 0.5f, to.z }, { to.x, to.y - 40.0f, to.z }, &hit) || to.y - hit.y < 4.0f)
      return to;

    Say (std::format ("the marker at {} hangs {:.0f} m above the ground: to below it", Text (to), to.y - hit.y));

    return robot.in_air [robot.aim.id] = { to.x, hit.y, to.z };
  }

  // Along the way; the stick's direction (false: none yet)
  bool
  Walk (double now, const vec_s& target, float dist, vec_s& next, bool& jump)
  {
    if (const float left = Fit (), was = std::exchange (robot.fit_was, left); was + 2.0f < left)
    {
      robot.fit_now = now;

      if (was <= 0.0f)
        robot.fit_1st = now;
    }

    // (On a ladder she has none.  One that was due comes as soon as she is up, and she slid off the edge there, limping)
    if (Fit () > 0.0f && now - robot.ladder_up < 25.0)
    {
      robot.gently   = true;
      robot.stuck_at = 0.0;
      robot.best_at  = runner.moved = now;
      next           = robot.pos;
      return true;
    }

    const vec_s goal = OnGround (target);

    if (UpBelt (now, goal, next, jump))
      return true;

    if (vec_s end; EndOfBelt (now, end) && UpBelt (now, end, next, jump))
      return true;

    vec_s      to    = goal;
    const bool known = KnownWay (now, goal, to);

    // Off the way: on the flight of stairs below too, where a dodge or a blow took it, for half a second
    const auto off_way = [&]
    {
      if (way.state != way_s::found || way.at >= way.path.size ())
        return false;

      const auto& p = way.path [way.at];

      // (In a race: on with it, as long as it leads on from near here)
      if (Racing () && std::any_of (way.path.begin () + way.at, way.path.begin () + std::min (way.at + 5, way.path.size ()), [](const spot_s& s) { return Flat (s.pos, robot.pos) < 6.0f && std::abs (s.pos.y - robot.pos.y) < 3.0f; }))
        return false;

      if (Flat (p.pos, robot.pos) > 4.0f)
        return true;

      if (! runner.unaided || p.leap || p.climb >= 0 || p.pos.y - robot.pos.y < 2.6f)
        robot.below = now;

      return now - robot.below > 0.5;
    };

    // (Someone far off who walks about: the way to where they were will do for now.  The racer in the City Ruins, 170 m away,
    //   went 2 m further before the search was done, and it began anew each time)
    //   (And a search goes on till it is done: after 80,000 places the racer was 17 m from where it had begun)
    const float roams = Sole ().empty () ? 2.0f : std::max (2.0f, Flat (to, robot.pos) * (way.state == way_s::looking ? 0.35f : 0.1f));

    // The target walks too, or the player is off the way (where there was none, another look can wait)
    if (way.state == way_s::none || ((way.whole || now - way.begun > 1.0) && (Flat (way.back ? way.goal : way.to, to) > roams || off_way ())))
    {
      // (Looked for anew again and again, never a whole way: no way.  Round the Bunker's ring, the hangar
      //   moved with its turn, a new search began every 0.4 s, each from the start, for 90 s.  Searches of
      //     over 2 s, three times: on the way to the Forest Castle each took 11 to 15 s, and the robot
      //       stood still for each)
      if (way.state == way_s::found && ! way.whole && ! way.leg && ++robot.searches >= (way.secs > 2.0 ? 3 : 12))
      {
        robot.searches = 0;
        Stuck (now, dist);
        return false;
      }

      StartWay (to);
      robot.stuck_at = 0.0;

      if (known)
        way.most = std::min <size_t> (way.most, 30000);

      // (A side quest's place close by: a short look, then the ways it knows, before a long one.  A giant machine that
      //   asks for something is open on its far side only: 14 m off, and twice 50 s of looking found no way round, though it had
      //     been there)
      else if (NearQuest (now, to))
        way.most = std::min <size_t> (way.most, 15000);
    }

    robot.gently = false;

    if (way.state == way_s::looking)
    {
      // (Some 60 m it has walked before, and 5 s of looking: something stands there now.  The machines' tower throws
      //   blocks into the City Ruins' streets, each ray at one takes 20 times as long, and it stood there for a minute)
      if (known && runner.unaided && way.secs > 5.0 && way.spots.size () > 1)
        way.most = std::min (way.most, way.spots.size () - 1);

      LookForWay (runner.unaided ? (way.secs > 1.0 && Peaceful () ? 20.0 : 10.0) : 6.0);

      // (No time lost: it stands still for the search)
      if (runner.unaided)
        robot.best_at = runner.moved = now;

      if (way.state != way_s::found)
        return false;

      if (known && ! way.whole && ! way.leg)
      {
        if (LeapCrumb (now))
          return false;

        if (! CutCrumbs ())
          ShutCrumbs (way.path.empty () ? robot.pos : way.path.back ().pos, true);

        way.state = way_s::none;
        return false;
      }

      // (An ordinary enemy that nobody gets to from here, behind a railing or on another floor: not that one, and after
      //   the third of them none for a while.  On the way out of the abandoned factory 13 machines sit in niches round a
      //     shaft; each look for a way took it 3 s, and it ran against the railing in between, for minutes)
      if (runner.unaided && robot.aim.kind == aim_e::enemy && ! boss.on && ! way.whole && ! way.path.empty () && Left (way.path.back ().pos) > 5.0f && robot.aim.most < 5000 &&
            ! SK_FAR_EntityRate_IsBoss (robot.aim.type))
      {
        const bool must = Clears (robot.aim.pos) || robot.aim.type == ringed_id;

        robot.skip [robot.aim.obj] = now + (must ? 20.0 : 60.0);

        std::erase_if (robot.beyond, [&](double at) { return now - at > 45.0; });

        if (! must)
          robot.beyond.push_back (now);

        if (robot.beyond.size () >= 3)
        {
          Say (std::format ("finds no way to {} enemies one after the other, at {}: on without a fight for a minute", robot.beyond.size (), Text (robot.pos)));

          robot.field.pass = std::max (robot.field.pass, now + 60.0);
          robot.beyond.clear ();
        }

        robot.around = 0;
        robot.aim    = { };
        way.state    = way_s::none;
        return false;
      }

      // (The first part of a long way for the third time from about here: it gets nowhere)
      bool again = false;

      if (runner.fair && way.leg && ! known && robot.aim.kind != aim_e::enemy)
      {
        std::erase_if (robot.legs, [&](const auto& l) { return now - l.second > 150.0; });
        robot.legs.push_back ({ robot.pos, now });

        again = std::count_if (robot.legs.begin (), robot.legs.end (), [](const auto& l) { return Flat (l.first, robot.pos) < 15.0f; }) >= 3;
      }

      if (way.whole && ! known && ! way.leg && robot.aim.kind != aim_e::enemy)
      {
        robot.found_to    = goal;
        robot.found_until = now + 60.0;
      }

      if (! known && ! way.whole && ! way.leg && NearQuest (now, goal))
      {
        crumbs.part_at = now;

        // (All the way there, not to the near side of a wall: the giant's body is round, with openings under its rim on six sides)
        if (CrumbWay (goal, 0.0f, 6.0f) && ! crumbs.path.empty () && Left (crumbs.all [crumbs.path.back ()].pos) < 6.0f)
          Say (std::format ("knows a way there, {} places, to {}", crumbs.path.size (), Text (crumbs.all [crumbs.path.back ()].pos)));

        else
        {
          crumbs.on        = false;
          robot.near_to    = goal;
          robot.near_until = now + 180.0;
        }

        way.state = way_s::none;
        return false;
      }

      // (No whole way, but one it knows gets it a good deal nearer)
      if (! known && ! way.whole && (! way.leg || again) && runner.unaided && robot.aim.kind != aim_e::enemy && ! crumbs.on && now >= crumbs.off_until && ! ring.on && ! robot.digital &&
            now - crumbs.part_at > 30.0 && Left (way.path.back ().pos) > 40.0f)
      {
        crumbs.part_at = now;

        if (CrumbWay (goal, Left (way.path.back ().pos)))
        {
          way.state = way_s::none;
          return false;
        }
      }

      // (The third time from about as far: there is none for now)
      if (runner.unaided && robot.aim.kind == aim_e::goal)
      {
        auto& f = robot.fruitless;

        if (way.whole || way.leg || f.id != robot.aim.id || dist < f.dist - 30.0f)
          f = { robot.aim.id, dist, 0, f.at };

        const bool counts = ! way.whole && ! way.leg && Left (way.path.back ().pos) > 15.0f && now - f.at > 15.0;

        if (counts)
          f.at = now;

        // (Held to a line, and it gets no nearer: at once.  There the way goes on where the story's next zone is,
        //   along the lines, and not nearer to a marker 300 m above)
        if (counts && ++f.times > (Held () && Left (way.path.back ().pos) > Left (robot.pos) - 10.0f ? 0 : 2))
        {
          f.times = 0;
          Stuck (now, dist);
          return false;
        }
      }

      if (way.whole || way.leg)
        robot.searches = 0;

      else if (runner.unaided && robot.aim.kind != aim_e::enemy && robot.aim.kind != aim_e::none && FindLift (now, robot.aim.pos))
      {
        robot.aim = { };
        way.state = way_s::none;
        return false;
      }

      // It looked around for what opens the way and is to be put on the marker if it finds none: a way
      //   that again ends well short of it is none.  (Unaided, nobody puts it there: as far as the way goes,
      //     if that is a good deal nearer)
      else if (robot.aim.kind == aim_e::goal && robot.put == robot.aim.id && Left (way.path.back ().pos) > 6.0f && ! (runner.unaided && Left (way.path.back ().pos) < Left (robot.pos) - 15.0f))
      {
        Stuck (now, dist);
        return false;
      }

      // A zone the story waits in, over 300 m off, and no way within 50 m of it: put there now.  (On the
      //   way to the Amusement Park, zones 450 m off: some 80 s of walking each before the put.  Not one
      //     nearer: the Forest Castle's, 218 m off, has to be walked to, past a zone that turns the camera
      //       on the way; put in it, the story did not go on)
      else if (robot.aim.kind == aim_e::zone && robot.aim.story && dist > 300.0f && Left (way.path.back ().pos) > 50.0f)
      {
        Stuck (now, dist);
        return false;
      }

      if (way.whole && robot.aim.kind == aim_e::goal)
        robot.whole_way = { robot.aim.id, now };

      if (way.whole ? way.path.size () > 30 : Left (way.path.back ().pos) > 6.0f)
        Say (std::format ( "{} to {}: {} steps, {:.0f} m left, {} places and {} rays in {:.0f} ms", way.whole ? "a way" : way.leg ? "the first part of a long way" : "no whole way",
                             Text (to), way.path.size (), Left (way.path.back ().pos), way.spots.size (), way.rays, way.secs * 1000.0 ));

      // (A side quest's place, and all the ground there is gives no way to it: the second time it is left for a
      //   while.  The Amusement Park's stamps with the sewer shut: 9S went to and fro in the City Ruins for ten minutes)
      if (runner.unaided && robot.aim.kind == aim_e::quest && robot.errand.quest < errand_s::items && ! way.whole && ! way.leg && Left (way.path.back ().pos) > 50.0f)
        robot.errand.lost += 2;

      // (Its steps, to look at: logs\far_scene_way.tsv)
      if (way.path.size () > 30)
      {
        if (FILE* f = _wfopen ((std::filesystem::path (SK_GetConfigPath ()) / L"logs" / L"far_scene_way.tsv").c_str (), L"w") ; f != nullptr)
        {
          fprintf (f, "to\t%.1f\t%.1f\t%.1f\t%s\n", to.x, to.y, to.z, way.whole ? "whole" : way.leg ? "part" : "none");

          for ( const auto& p : way.path )
            fprintf (f, "%.1f\t%.1f\t%.1f\t%s\n", p.pos.x, p.pos.y, p.pos.z, p.leap ? "leap" : p.jump ? "jump" : p.climb >= 0 ? "ladder" : "");

          fclose (f);
        }
      }

      // Looked for one shorter than the long way it knows, and there is none: that one, now
      if (runner.fair && ! way.whole && ! way.leg && Left (way.path.back ().pos) > 50.0f)
      {
        if (const auto d = crumbs.detours.find ({ static_cast <int> (goal.x / 20.0f), static_cast <int> (goal.z / 20.0f) }); d != crumbs.detours.end () && now - d->second < 900.0)
        {
          d->second        = std::min (d->second, now - 91.0);
          crumbs.asked_at  = 0.0;
          crumbs.off_until = 0.0;
        }
      }

      // No way, and no crowd of enemies is what it wants: once more, with the leaps the Pod throws it on in.  (In the City
      //   Ruins, a machine to be hacked on a roof 19 m from the next.  And for a side quest, over the street that caved in
      //     before the parade: always with those, a search in the Resistance Camp took half a minute)
      if (runner.fair && robot.form == form_e::foot && (robot.aim.kind == aim_e::goal || (robot.aim.kind == aim_e::quest && ! Sole ().empty ())) && ! way.whole && ! way.leg && ! robot.hurls && ! ring.on && ! AsMachine () &&
            now - robot.hurls_at > 500.0 && Left (way.path.back ().pos) > 6.0f && Left (robot.pos) < 150.0f)
      {
        Say (std::format ("no way to {}: looks for leaps with the Pod too", Text (to)));

        robot.hurls    = true;
        robot.hurls_at = now;
        way.state      = way_s::none;
        ground.leaps.clear ();
        return false;
      }

      // No way to the newest marker, but there is another: to that one first.  (After the Amusement Park's
      //   boss: the way out is shut until the androids on the stage were looked at, the older marker)
      if (runner.unaided && robot.aim.kind == aim_e::goal && ! way.whole && ! way.leg && Left (way.path.back ().pos) > 15.0f && Left (way.path.back ().pos) > Left (robot.pos) - 28.0f)
      {
        const auto other = std::find_if (robot.goals.begin (), robot.goals.end (), [&](const aim_s& g)
          { return g.id != robot.aim.id && Flat (g.pos, robot.aim.pos) > 5.0f && ! (robot.visits.contains (g.id) && robot.visits [g.id] > 1) && (! robot.tried.contains ({ aim_e::goal, g.id }) || robot.tried [{ aim_e::goal, g.id }] < now); });

        if (other != robot.goals.end ())
        {
          Say (std::format ("no way to the marker at {}: to the other one at {} first", Text (robot.aim.pos), Text (other->pos)));

          // (A box to be hacked in the machines' unit: looked for from the moving lift, there is no way to any of them.  The last
          //   one was left out for ten minutes for that)
          const bool panel = std::any_of (robot.panels.begin (), robot.panels.end (), [&](const auto& p) { return Flat (p.second, robot.aim.pos) < 1.0f; });

          AskAnew ();
          robot.tried [{ aim_e::goal, robot.aim.id }] = now + (panel ? 30.0 : HacksLeft () ? 600.0 : 60.0);
          return false;
        }
      }
    }

    // (No rays in this build of the game: straight on)
    if (way.state != way_s::found || way.path.empty ())
    {
      next = to;
    }

    else
    {
      const size_t before = way.at;

      // (Nearer to where it leaps from, and slower)
      const auto leaps_next = [](size_t i) { return i + 1 < way.path.size () && (way.path [i + 1].leap || way.path [i + 1].climb >= 0); };

      // (Not to be got to so exactly: something a metre off holds it.  From there then)
      const bool held = robot.stuck_at != 0.0 && now - robot.stuck_at > 1.2;

      // (Past a place already, or a post before it: on to one of the next that it gets to straight.  On the
      //   stairs round the prologue factory's big tank it went back to each it had passed, against the railing)
      //   (Twice from the same place: something is in the way, see below.  Against a dead Goliath's body, which
      //     no ray sees: on to a place 4 m on, too far off then, a new search, over and over)
      if (now - robot.skips.when > 10.0 || Flat (robot.skips.at, robot.pos) > 1.0f)
        robot.skips.times = 0;

      if (runner.unaided && robot.stuck_at != 0.0 && now - robot.stuck_at > 0.4 && way.at < way.path.size () && robot.skips.times < 2)
      {
        size_t last = way.at;

        while (last + 1 < way.path.size () && last < way.at + 4 && ! way.path [last + 1].leap && ! way.path [last + 1].jump && way.path [last + 1].climb < 0)
          last++;

        for ( size_t k = last ; k > way.at && ! way.path [way.at].leap && way.path [way.at].climb < 0 ; --k )
        {
          const auto& p = way.path [k].pos;

          if (std::abs (p.y - robot.pos.y) < 1.5f && Flat (p, robot.pos) < 3.3f && ((Straight (p) && Walkable (p)) || (held && k == way.at + 1 && Flat (way.path [way.at].pos, robot.pos) < 2.0f)))
          {
            if (robot.skips.times++ == 0)
              robot.skips.at = robot.pos;

            robot.skips.when = now;

            way.at = k;
            break;
          }
        }
      }

      // (In a race: off from where it is, a step or two beside the place)
      if (Racing () && robot.leap.begun == 0.0 && leaps_next (way.at) && ! way.path [way.at].leap && Flat (way.path [way.at].pos, robot.pos) < 2.2f && std::abs (way.path [way.at].pos.y - robot.pos.y) < 2.5f)
      {
        const vec_s& on = way.path [way.at + 1].pos;

        if (const float d = Flat (on, robot.pos); d > 0.7f && on.y - robot.pos.y < LeapHeight (d) && LeapClear (robot.pos, on, d))
          way.at++;
      }

      while ( way.at < way.path.size () && ! (way.at > 0 && (way.path [way.at].leap || way.path [way.at].climb >= 0)) && Flat (way.path [way.at].pos, robot.pos) < (leaps_next (way.at) ? (held ? 1.0f : 0.5f) : 0.9f) &&
              std::abs (way.path [way.at].pos.y - robot.pos.y) < (leaps_next (way.at) ? (held ? 1.0f : 0.6f) : 2.0f) )
      {
        // (Around the end of a wall: up to the place itself before it turns to the next)
        if (runner.unaided && way.at + 1 < way.path.size () && ! way.path [way.at + 1].leap && ! way.path [way.at + 1].jump &&
              Flat (way.path [way.at].pos, robot.pos) > 0.3f && now - robot.stuck_at < 0.8 && ! (Straight (way.path [way.at + 1].pos) && Walkable (way.path [way.at + 1].pos)))
          break;

        way.at++;
      }

      // At the edge: off (see LeapOn)
      if (way.at > 0 && way.at < way.path.size () && way.path [way.at].leap)
      {
        const auto& to_ = way.path [way.at].pos;

        // (On a rail, and there is beside it: not to be got to)
        if (float rx = 0.0f, rz = 0.0f; runner.unaided && way.path [way.at].climb == -1 && RailWay (rx, rz) &&
              (! way.lanes.empty () ? OffRail (robot.pos, to_) : way.rail.empty () ? std::abs ((to_.x - robot.pos.x) * rz - (to_.z - robot.pos.z) * rx) > 0.7f && Flat (to_, robot.pos) > 3.0f : RailOff (to_) > 1.0f))
        {
          Say (std::format ("not the leap to {}: beside the line it is held to", Text (to_)));

          way.missed.push_back ({ robot.pos, to_ });
          way.missed.push_back ({ robot.pos, to_ });
          way.state = way_s::none;
          StartWay (to);
          return false;
        }

        if (WaitsOut (now))
        {
          next = robot.pos;
          return true;
        }

        if (robot.lame && to_.y > robot.pos.y - 0.5f)
        {
          Say ("does not get to its feet for a leap any more: a way without");

          way.state = way_s::none;
          StartWay (to);
          return false;
        }

        // (A leap with a dash goes straight up through a gap: from the very place)
        const bool dash = robot.dashes && to_.y - robot.pos.y > LeapHeight (Flat (to_, robot.pos) + 1.0f) - 0.25f && to_.y - robot.pos.y > 2.6f && Flat (to_, robot.pos) < 7.9f;

        if (dash)
        {
          const auto& from_ = way.path [way.at - 1].pos;

          if (now - robot.dash_at > 5.0)
            robot.dash_at = now;

          if (now - robot.dash_at < 3.0 && std::abs (from_.y - robot.pos.y) < 1.5f)
          {
            const float off = Flat (from_, robot.pos);

            if ((off > 0.2f && off < 1.5f) || std::abs (from_.y - robot.pos.y) > 0.15f)
              robot.dash_on = 0.0;
            else if (robot.dash_on == 0.0)
              robot.dash_on = now;

            // (... and once it stands)
            if (robot.dash_on == 0.0 || now - robot.dash_on < 0.25)
            {
              robot.gently   = true;
              robot.stuck_at = 0.0;
              next           = robot.dash_on == 0.0 ? from_ : robot.pos;
              return true;
            }
          }

          robot.dash_at = robot.dash_on = 0.0;

          // (It does not stand there: a partner on the same crate, or off its edge again)
          if (Flat (from_, robot.pos) > 0.6f || std::abs (from_.y - robot.pos.y) > 0.3f)
          {
            Say (std::format ("does not get to where that leap begins, {}", Text (from_)));

            LearnMissed (from_, to_);
            way.state = way_s::none;
            StartWay (to);
            return false;
          }
        }

        Say (std::format ("leaps from {} to {}: {:.0f} m, {:+.1f} m up", Text (robot.pos), Text (to_), Flat (to_, robot.pos), to_.y - robot.pos.y));

        robot.leap                 = { robot.pos, to_, now, now, robot.pos.y };

        if (to_.y < robot.pos.y - 8.0f)
          robot.dived = { to_, now };

        // (Up onto something close by: straight up first, then over, if nothing is above.  By Pascal's village
        //   it bumped its head from below against the ledge it wanted onto)
        robot.leap.dash  = dash;
        robot.leap.hurl  = runner.fair && ! dash && Flat (to_, robot.pos) > hurl_from - 1.0f && to_.y - robot.pos.y > LeapHeight (Flat (to_, robot.pos) + 1.0f) + (Racing () ? 0.8f : -0.25f);

        if (robot.leap.hurl)
          Say ("... thrown on by the Pod");

        if (float off = 0.0f; dash && DashClear (robot.pos, to_, std::max (Flat (to_, robot.pos), 0.1f), off))
          robot.leap.off = off;

        if (dash)
          Say (std::format ("... with a dash at its top, straight up {:.1f} m on", robot.leap.off));

        robot.leap.steep = runner.unaided && to_.y - robot.pos.y > 1.2f && Flat (to_, robot.pos) < 3.5f &&
                             ! Ray ({ robot.pos.x, robot.pos.y + 1.0f, robot.pos.z }, { robot.pos.x, to_.y + 1.7f, robot.pos.z }, nullptr);

        // (Down a ladder: walks against it first, that is enough to get hold of it)
        if (way.path [way.at].climb == -2)
        {
          for ( const auto& l : way.ladders )
            if (Flat (l.top, robot.pos) < 3.0f && std::abs (l.top.y - robot.pos.y) < 2.5f)
              robot.leap.ladder = l.top;
        }

        robot.leap_top             = robot.pos.y;
        robot.leap_low             = robot.pos.y;
        robot.leap_deep            = robot.pos;
        way.path [way.at].leap     = false;
        robot.stuck_at             = 0.0;

        next = to_;
        return true;
      }

      // At a ladder's foot
      if (way.at > 0 && way.at < way.path.size () && way.path [way.at].climb >= 0)
      {
        const auto& l = way.ladders [way.path [way.at].climb];

        Say (std::format ("climbs the ladder at {}, up to {}", Text (l.low), Text (l.top)));

        robot.climb                = { l.low, way.path [way.at].pos, now };
        way.path [way.at].climb    = -1;
        robot.stuck_at             = 0.0;

        next = l.low;
        return true;
      }

      robot.gently = way.at < way.path.size () && leaps_next (way.at) && Flat (way.path [way.at].pos, robot.pos) < 3.0f;

      if (way.at != before)
      {
        robot.stuck_at = 0.0;

        // (On its way there: also where that leads away from it for a while)
        if (runner.unaided && (way.whole || way.leg))
          robot.best_at = runner.moved = now;
      }

      if (way.at >= way.path.size ())
      {
        // The next part of a long one
        if (way.leg)
        {
          way.state = way_s::none;
          StartWay (to);
          return false;
        }

        // Where the way ends well short of the place, there is none.  The last bit it tries anyway: rays
        //   do not see a lift's floor.
        if (! way.whole && (dist > 6.0f || robot.pos.y - to.y > 8.0f))
        {
          // (A good way from where it looked: the ground ahead has loaded meanwhile.  From the Amusement
          //   Park's theatre the search saw no ground 70 m off, where the street to the gate is)
          std::erase_if (robot.ends, [&](const auto& e) { return now - e.second > 120.0; });

          if (runner.unaided && way.path.size () > 25 && std::none_of (robot.ends.begin (), robot.ends.end (), [&](const auto& e) { return Flat (e.first, robot.pos) < 10.0f; }))
          {
            robot.ends.push_back ({ robot.pos, now });
            Say (std::format ("at the end of that way, at {}: looks anew from here", Text (robot.pos)));

            way.state = way_s::none;
            StartWay (to);
            return false;
          }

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

        if (jump && WaitsOut (now))
        {
          jump = false;
          next = robot.pos;
          return true;
        }

        next = way.path [jump || way.path [ahead].jump || way.path [ahead].leap || leaps_next (way.at) ||
                          (runner.unaided && ! (Straight (way.path [ahead].pos) && Walkable (way.path [ahead].pos))) ? way.at : ahead].pos;
      }
    }

    // (Against a belt, held to its line: straight on first, as far as its way goes against it.  By the abandoned factory's
    //   upper belt 9S, as a machine, gets off it only 2 m past where he turned: carried back each time, for four minutes)
    if (vec_s v; runner.unaided && ! jump && way.state == way_s::found && way.at < way.path.size () && Held () && OnBelt (v))
    {
      const float n    = std::hypot (v.x, v.z);
      float       most = 0.0f;

      for ( size_t i = way.at ; i < std::min (way.at + 8, way.path.size ()) && ! way.path [i].leap && way.path [i].climb < 0 ; ++i )
        most = std::max (most, -((way.path [i].pos.x - robot.pos.x) * v.x + (way.path [i].pos.z - robot.pos.z) * v.z) / n);

      if (most > 0.5f)
        next = { robot.pos.x - v.x / n * (most + 3.0f), robot.pos.y, robot.pos.z - v.z / n * (most + 3.0f) };
    }

    // (Off its side: at full speed, also with a leap next, and so much further against it as it carries it along meanwhile)
    if (vec_s v; runner.unaided && ! jump && way.state == way_s::found && way.at < way.path.size () && ! way.path [way.at].leap && OnBelt (v))
    {
      const float  n     = std::hypot (v.x, v.z), d = Flat (next, robot.pos);
      const auto   nearest = std::min_element (belts.begin (), belts.end (), [&](const auto& a, const auto& b) { return Flat (a.at, robot.pos) < Flat (b.at, robot.pos); });
      const auto   side  = [&](const vec_s& p) { return std::abs ((p.x - nearest->at.x) * v.z - (p.z - nearest->at.z) * v.x) / n; };

      if (n < 3.5f && side (robot.pos) < 2.8f && side (next) > 2.4f)
      {
        robot.gently = false;
        next         = { next.x - v.x * d / 5.0f, next.y, next.z - v.z * d / 5.0f };
      }
    }

    // (Off the rail it can't: another way at once, now that its sides are known)
    if (runner.unaided && OnRail (next) && ! jump && way.state == way_s::found && way.at < way.path.size () && now - robot.rail_at > 1.0)
    {
      robot.rail_at = now;
      way.state     = way_s::none;
      StartWay (to);
      return false;
    }

    // (As a small machine it fights nobody, see Passes: over whoever stands in its way, on along it)
    if (runner.unaided && ! jump && way.state == way_s::found && way.at < way.path.size () && now - robot.landed > 0.2 && AsMachine ())
    {
      size_t to_ = way.at;
      bool   who = false;

      for ( size_t i = way.at ; i < way.path.size () && ! way.path [i].leap && way.path [i].climb < 0 ; ++i )
      {
        const auto& p = way.path [i].pos;
        const float d = Flat (p, robot.pos);

        if (d > 7.0f || std::abs (p.y - robot.pos.y) > 1.5f)
          break;

        to_ = i;
        who = who || (d < 3.6f && std::any_of (robot.enemies.begin (), robot.enemies.end (), [&](const aim_s& e)
          { return Flat (e.pos, p) < 1.3f && Flat (e.pos, robot.pos) > 1.0f && std::abs (e.pos.y - p.y) < 1.5f; }));
      }

      if (who && Flat (way.path [to_].pos, robot.pos) > 4.5f)
      {
        way.at                = to_;
        robot.leap            = { robot.pos, way.path [to_].pos, now, now, robot.pos.y };
        robot.leap.over       = true;
        robot.leap_top        = robot.leap_low = robot.pos.y;
        robot.leap_deep       = robot.pos;

        Say (std::format ("leaps over who stands in its way, from {} to {}", Text (robot.pos), Text (way.path [to_].pos)));

        next = way.path [to_].pos;
        jump = true;
        return true;
      }
    }

    // Something comes along a belt: over it, and on.  (Machines' heads below the abandoned factory, one each 12 m, on
    //   a belt that runs towards the player: each look for another way ended at the next of them, for three minutes)
    if (runner.unaided && ! jump && way.state == way_s::found && way.at + 1 < way.path.size () && Held ())
    {
      const size_t last = std::min (way.at + 4, way.path.size () - 1);
      bool         even = true;

      for ( size_t i = way.at ; i <= last ; ++i )
        even = even && ! way.path [i].leap && way.path [i].climb == -1 && std::abs (way.path [i].pos.y - robot.pos.y) < 1.0f;

      const float dx = way.path [last].pos.x - robot.pos.x, dz = way.path [last].pos.z - robot.pos.z, len = std::hypot (dx, dz);

      if (even && len > 1.5f)
      {
        if (Over (now, dx / len, dz / len))
          robot.ahead_at = now;            // (No other way because of it)

        if (now < robot.over_until)
          jump = true;
      }
    }

    // (Something that was not there when it looked: another way at once)
    //   (Not in a race: it runs over places it has been at.  A slope in the second one, which it had run up before, was no way
    //     by that look, and the way from there led it into a corner for 5 s)
    if (runner.unaided && ! jump && way.state == way_s::found && way.at < way.path.size () && now - robot.ahead_at > 0.3 && now - robot.anew_at > 3.0 &&
          ! (Racing () && now - robot.racer_at < 1.0))
    {
      robot.ahead_at = now;

      // (A zone that ends the story, switched on since it looked)
      const auto ends = [&](void)
      {
        for ( size_t i = way.at ; i < way.path.size () && i < way.at + 6 ; ++i )
        {
          if (EndsBetween (i == way.at ? robot.pos : way.path [i - 1].pos, way.path [i].pos))
          {
            robot.gone = "the story ends there";
            return true;
          }
        }

        return false;
      };

      if (Changed () || ends ())
      {
        Say (std::format ("the next steps of its way are none any more, at {} ({}): looks again", Text (robot.pos), robot.gone));

        robot.anew_at = now;
        way.state     = way_s::none;
        ground.forget (robot.pos, 25.0f);
        StartWay      (to);
        return false;
      }
    }

    // (Nobody can walk while some talks begin)
    if (robot.stuck_at == 0.0 || now - robot.talked < 5.0)
    {
      robot.stuck_at  = now;
      robot.stuck_pos = robot.pos;
    }

    // Someone it passes talks to it, and it cannot walk till that is over: it listens.  (The Resistance
    //   Camp's guide does; it took her for a wall, and jumped at it for a minute)
    else if (now - robot.stuck_at > 1.0 && runner.unaided && TalkOpen () && Flat (robot.pos, robot.stuck_pos) < 0.2f)
    {
      Say (std::format ("is talked to at {}: listens", Text (robot.pos)));

      robot.stuck_at = 0.0;
      robot.held     = true;
      robot.talked   = now;
      robot.talk_at  = robot.pos;
      return false;
    }

    // (In a fit she does not get up a step of 0.8 m, which she does right after: at the end of the pipe above the crater)
    else if (now - robot.stuck_at > 1.0 && Fit () > 0.0f && now - robot.fit_1st < 32.0)
    {
      // (Standing: at the top of the crater's ladder she slid off a slope she pushed against, 27 m down)
      robot.stuck_at = now - 1.0;
      robot.best_at  = runner.moved = now;
      robot.gently   = true;
      next           = robot.pos;
      return true;
    }

    // Something rays do not see: around it, and after that another way
    else if (now - robot.stuck_at > 2.0)
    {
      robot.stuck_at = 0.0;

      const bool on = way.state == way_s::found && way.at < way.path.size ();

      // (A broken machine or a box beside it: struck out of the way first)
      if (runner.unaided && robot.form == form_e::foot && now > robot.heap_until + 1.0)
      {
        float least = 2.2f;

        for ( const auto& p : robot.heaps )
        {
          if (const float d = Flat (p, robot.pos); d < least && std::abs (p.y - robot.pos.y) < 1.5f)
          {
            least            = d;
            robot.heap       = p;
            robot.heap_until = now + 1.5;
          }
        }

        if (robot.heap_until > now)
        {
          Say (std::format ("strikes at what lies in its way at {}", Text (robot.heap)));
          return false;
        }
      }

      if (runner.unaided)
      {
        // (And what it could press the button for there)
        SK_FAR_ActionPrompt prompts [16];
        std::string         offers;

        for ( int i = 0, n = SK_FAR_Input_ActionPrompts (prompts, 16) ; i < n ; ++i )
          offers += std::format ("; prompt {:x} at {}", prompts [i].kind, Text ({ prompts [i].pos [0], prompts [i].pos [1], prompts [i].pos [2] }));

        Say (std::format ("something is in the way at {}, to {}{}", Text (robot.pos), Text (on ? way.path [way.at].pos : to), offers));

        // (Which steps lead there, and how)
        if (on)
        {
          std::string steps;

          for ( size_t i = way.at > 4 ? way.at - 4 : 0 ; i < std::min (way.at + 3, way.path.size ()) ; ++i )
            steps += std::format ("{}{}{}", i == way.at ? " >" : " ", Text (way.path [i].pos), way.path [i].jump ? "j" : way.path [i].leap ? "l" : "");

          Say (std::format ("its way there{}:{}", way.side ? ", in a view from the side" : "", steps));
        }

        if (now - robot.lost_at > 10.0)
        {
          robot.lost_at = now;
          SK::SteamAPI::TakeScreenshot (SK_ScreenshotStage::BeforeOSD, false);
        }
      }

      // (Unaided, on the way to a marker: the fifth time without getting 5 m nearer, something else first)
      if (runner.unaided && robot.aim.kind == aim_e::goal)
      {
        const float left = std::hypot (robot.aim.pos.x - robot.pos.x, robot.aim.pos.y - robot.pos.y, robot.aim.pos.z - robot.pos.z);

        if (left < robot.halt_dist - 5.0f)
        {
          robot.halts     = 0;
          robot.halt_dist = left;
        }

        robot.halts++;
      }

      if (++robot.bumps % (runner.unaided ? 12 : 4) == 0 || robot.halts >= 5)
        Stuck (now, dist);

      else
      {
        if (on)
        {
          LearnBad (way.path [way.at].pos);

          if (runner.unaided)
            LearnWall (way.path [way.at].pos);

          // (Below a way it knew: it ran against the wall under it for 20 s, in the abandoned factory's tower)
          if (runner.unaided && crumbs.on && ! way.path [way.at].leap && way.path [way.at].climb == -1 && way.path [way.at].pos.y - robot.pos.y > 2.0f)
            ShutCrumbs (robot.pos);
        }

        // (The third time within a minute at about the same place: all around it.  A barred window by the
        //   Resistance Camp, 4 m wide: eleven tries, each half a metre further along)
        if (Flat (robot.pos, robot.halted) > 5.0f || now - robot.halted_at > 60.0)
        {
          robot.halted       = robot.pos;
          robot.halted_times = 0;
        }

        robot.halted_at = now;

        if (runner.unaided && on && ++robot.halted_times % 3 == 0)
        {
          const vec_s p = way.path [way.at].pos;

          for ( int i = 0 ; i < 75 ; ++i )
            way.bad [CellOf ({ p.x + static_cast <float> (i % 5 - 2), p.y + static_cast <float> (i / 25 - 1) * 1.5f, p.z + static_cast <float> (i / 5 % 5 - 2) })]++;
        }

        robot.hop_to     = on ? way.path [way.at].pos : to;

        if (! BackToWay ())
          way.state      = way_s::none;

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

  // Unaided: a line's zone where nobody is held to it.  (A line goes round a hall below the abandoned factory, 37 m up,
  //   and its zone reaches down to the hall's floor: there another camera counts and the player goes where they want.
  //     The robot stood before an open door beside that line and found no way through it)
  void
  Frees (double now)
  {
    static double since = 0.0, last = 0.0;

    const bool held = Held ();

    if (held || now - std::exchange (last, now) > 0.3)
      since = now;

    if (held)
    {
      std::scoped_lock hold (held_line.lock);
      std::erase_if (robot.unheld, [&](const auto& u) { return u.curve == held_line.curve && std::abs (u.at.y - robot.pos.y) < 4.0f && Flat (u.at, robot.pos) < u.wide; });
      return;
    }

    if (now - since < 1.0)
      return;

    for ( const auto& l : lanes )
    {
      if (! LaneZone (l, robot.pos))
        continue;

      Say (std::format ("is not held to the line #{:08X} here, at {}", l.id, Text (robot.pos)));

      // (All over that floor where the line runs well above or below it, else right here only)
      const auto next = std::min_element (l.points.begin (), l.points.end (), [&](const vec_s& a, const vec_s& b) { return Flat (a, robot.pos) < Flat (b, robot.pos); });

      robot.unheld.push_back ({ l.curve, robot.pos, next != l.points.end () && std::abs (next->y - robot.pos.y) < 5.0f ? 4.0f : 60.0f });

      // (Another look for a way, unless it is on one)
      if (way.state == way_s::found && way.at < way.path.size () && (robot.stuck_at == 0.0 || now - robot.stuck_at < 1.0))
        continue;

      ground.leaps.clear ();
      way.state = way_s::none;
    }
  }

  // Whether it stands on a belt that runs, and how fast that goes
  bool
  OnBelt (vec_s& v)
  {
    float best = 8.5f;
    bool  on   = false;

    for ( const auto& l : belts )
    {
      // (Also on a jump over something)
      if (const float d = Flat (l.at, robot.pos); d < best && l.at.y - robot.pos.y < 1.2f && l.at.y - robot.pos.y > -4.5f && std::hypot (l.v.x, l.v.z) > 0.3f)
      {
        best = d;
        v    = l.v;
        on   = true;
      }
    }

    return on;
  }

  // Infected YoRHa around them, and his weapons don't harm those: 9S has to hack 2B first, who fights beside him.  Up to
  //   her, no lock-on (only what is locked on is hacked then), and the button held.  (He hit at ten of them for nothing)
  //     True while it is about that
  bool
  MateHacks (double now, float& x, float& y, uint32_t& buttons)
  {
    static double held = 0.0, said = -99.0, beside = 0.0;

    const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

    if (now - robot.mate_at > 2.5 || player == 0 || ! Player9S () || AsMachine ())
    {
      held = 0.0;
      return false;
    }

    uint32_t mate = 0;
    vec_s    at;

    Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
    {
      if (vec_s p; id == 0x10000 && obj != player && Peek (obj + obj_pos, p) && std::isfinite (p.x + p.y + p.z) && (mate == 0 || Flat (p, robot.pos) < Flat (at, robot.pos)))
      {
        mate = handle;
        at   = p;
      }
    });

    if (mate == 0)
      return false;

    uint32_t target = 0;
    float    fill   = 0.0f;

    Peek (player + 0x16D80, target);
    Peek (player + 0x16D84, fill);

    const float off = Flat (at, robot.pos);

    if (now - said > 3.0)
    {
      said = now;
      Say (std::format ("the story waits for 9S to hack 2B at {}, {:.1f} m away: his target is {:08x} (she is {:08x}), {:.2f} of the ring, locked on {:08x}", Text (at), off, target, mate, fill, LockedOn ()));
    }

    runner.moved = now;
    buttons     &= ~(pad_x | pad_b | pad_a | pad_rb | pad_lt | 0x0100u | 0x8000u);

    if (LockedOn () != 0)
    {
      if (now - robot.lock_tap >= 0.6)
        robot.lock_tap = now;

      if (now - robot.lock_tap < 0.1)
        buttons |= pad_lt;
    }

    // (A dodge first)
    if ((buttons & pad_rt) != 0)
    {
      held = 0.0;
      return true;
    }

    // (The infected can be hacked as well, one at a time, and there are ten: beside 2B he took whoever was in front of him.
    //   Past her and back, until it is her)
    if (off > 2.5f)
      beside = now;

    if (target != mate && now - beside < 8.0)
    {
      float turn = 0.0f;

      if (off > 1.2f || std::fmod (now, 2.0) < 1.2)
        Steer (at, x, y, turn);

      held = 0.0;
      return true;
    }

    x = y = 0.0f;

    if (held == 0.0 || now - held > 5.0)
      held = now;

    if (now - held > 0.3)
      buttons |= 0x8000u;

    return true;
  }

  // Devola and Popola hold off the machines around the tower in the crater, and 9S has 180 seconds to hack it.  The game
  //   offers it to him only within 5 m of its door, inside its ring, and while no machine he could hit stands within 7 m of
  //     him; once begun, the hack stays on it.  So in front of the door, and the button held as soon as it is offered; until
  //       then a machine nearby is hacked, the time stands still meanwhile.  (With the button held 4.7 m off the marker it was one
  //         machine after the other, thirteen of them, until the time was up)
  //         True while it is about that
  bool
  TowerHacks (double now, float& x, float& y, uint32_t& buttons)
  {
    static double held = 0.0, rose = 0.0, said = -99.0, last = 0.0, picked = -9.0, at_since = 0.0, shut_at [2] = { -99.0, -99.0 };
    static float  to   = 3.14f, at_was = 0.0f, filled = 0.0f;

    const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

    if (! runner.place.starts_with ("260_00_CD") || player == 0 || ! Player9S () || AsMachine ())
      return false;

    uint32_t  tower = 0, open = 0, state [2] = { };
    uintptr_t body  = 0;
    vec_s     mid;

    Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
    {
      if (id == 0xC6000)
      {
        tower = handle;
        body  = obj;
      }
    });

    if (tower == 0 || ! Peek (body + obj_pos, mid) || ! Peek (body + obj_state, state) || ! Peek (body + 0x980, open) || state [0] != 0x956634CF || open == 0)
      return false;

    // (Its door: where it is hacked)
    mid = { mid.x - 14.215f, mid.y + 1.154f, mid.z - 0.418f };

    const float round_ = 4.0f, off = Flat (robot.pos, mid);

    if (off > 30.0f)
      return false;

    // (Back from a hacking game)
    if (now - std::exchange (last, now) > 0.5)
      held = 0.0;

    uint32_t target = 0, next = 0;
    float    fill   = 0.0f, secs = 0.0f;

    Peek (player + 0x16D80, target);
    Peek (player + 0x16D84, fill);
    Peek (player + 0x10A0C, next);
    Peek (body   + 0xAF8,   secs);

    std::vector <vec_s> foes;

    Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
    {
      int32_t hp = 0;
      vec_s   p;

      if ((id >> 16) == 2 && Peek (obj + obj_hp, hp) && hp > 0 && Peek (obj + obj_pos, p) && std::isfinite (p.x + p.y + p.z) && Flat (p, mid) < 70.0f)
        foes.push_back (p);
    });

    const auto place = [&](float a) { return vec_s { mid.x + round_ * std::cos (a), robot.pos.y, mid.z + round_ * std::sin (a) }; };
    const auto clear = [&](const vec_s& p) { float d = 99.0f; for ( const auto& f : foes ) d = std::min (d, std::hypot (f.x - p.x, f.y - robot.pos.y, f.z - p.z)); return d; };
    const float at   = std::atan2 (robot.pos.z - mid.z, robot.pos.x - mid.x);

    runner.moved = now;
    buttons     &= ~(pad_x | pad_b | pad_a | pad_lt | 0x0100u | 0x8000u);

    if (LockedOn () != 0)
    {
      if (now - robot.lock_tap >= 0.6)
        robot.lock_tap = now;

      if (now - robot.lock_tap < 0.1)
        buttons |= pad_lt;
    }

    const bool its_turn = next == tower || (target == tower && fill > 0.0f), any = off < round_ + 1.5f && clear (robot.pos) < 8.5f && next != tower;

    if (now - said > 1.5)
    {
      said = now;
      Say (std::format ("the tower's hack: {:.0f} s gone, at {:.0f} deg of its door, {:.1f} m from it, the nearest machine {:.1f} m away, his target is {} ({:.2f}), going to {:.0f} deg", secs, at * 57.3f, off, clear (robot.pos),
                        its_turn ? "the tower" : next == 0 ? "nothing" : std::format ("{:08x}", next), fill, to * 57.3f));
    }

    if (its_turn || (any && next != 0))
    {
      x = y = 0.0f;
      buttons &= ~(pad_rt | pad_rb);

      if (held == 0.0)
      {
        held = now;
        rose = now;
      }

      if (fill > filled + 0.001f)
        rose = now;

      filled = fill;

      // (The tower's ring takes some 40 s, and fills only while the button stays down: anew only when it does not fill.  Let
      //   go of after 5 s, it stood still)
      if (now - rose < 3.0)
        buttons |= 0x8000u;
      else if (now - rose > 3.2)
        held = 0.0;

      return true;
    }

    held   = 0.0;
    filled = 0.0f;

    // (A dodge first)
    if ((buttons & pad_rt) != 0)
      return true;

    // Where to: far enough from all of them, and not far to go
    if (now - picked > 0.4)
    {
      float best = -1.0e9f;

      picked = now;

      for ( int i = -10 ; i <= 10 ; ++i )
      {
        const float a = at + 0.1745f * static_cast <float> (i);

        // (The tower's side of the door)
        if (std::cos (a) > -0.6f || (i > 0 && now - shut_at [1] < 6.0) || (i < 0 && now - shut_at [0] < 6.0))
          continue;

        const float d = std::min (clear (place (a)), 13.0f) - 0.12f * round_ * 0.1745f * static_cast <float> (std::abs (i)) + (std::abs (a - to) < 0.2f ? 1.5f : 0.0f);

        if (d > best)
        {
          best = d;
          to   = a;
        }
      }

      if (std::abs (at - at_was) > 0.04f || at_since == 0.0)
      {
        at_was   = at;
        at_since = now;
      }
    }

    const float way_ = to - at;

    // (Something in the way: a jump, then the other way round)
    if (std::abs (way_) > 0.12f && std::abs (off - round_) < 2.0f && at_since != 0.0 && now - at_since > 0.8)
    {
      if (now - at_since < 0.95)
        buttons |= pad_a;

      else if (now - at_since > 1.8)
      {
        shut_at [way_ > 0.0f ? 1 : 0] = now;
        at_since                      = now;
        picked                        = -9.0;
      }
    }

    if (float turn = 0.0f; std::abs (way_) > 0.12f || std::abs (off - round_) > 0.4f)
      Steer (off > round_ + 2.0f ? place (to) : place (at + std::clamp (way_, -0.2f, 0.2f)), x, y, turn);
    else
      x = y = 0.0f;

    return true;
  }

  // As 9S himself: an enemy that lasts is hacked now and then, with the button held.  (Eve, in the middle of the fight with him:
  //   his 33,121 health fills up again every two minutes, and both copies hit at him for ten)
  void
  BossHacks (double now, float& x, float& y, uint32_t& buttons)
  {
    static uint32_t whom = 0;
    static double   since = 0.0, seen = 0.0, from = 0.0, off = 0.0, last = 0.0;
    static int      times = 0, vain = 0;
    static float    most  = 0.0f;                          // how full the ring got ...
    static double   rose  = 0.0, left_at = 0.0;            // ... when, and when it last stepped back for it
    static vec_s    back;

    // (Back from a hacking game)
    if (now - std::exchange (last, now) > 0.5)
    {
      if (from != 0.0)
        off = now + 4.0;

      from = 0.0;
      vain = 0;
    }

    const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

    // (Or one on a ledge nobody gets up to.  The Pod took 5 a second of its 2,358, over the edge)
    const bool perched = robot.perch != 0 && robot.perch == robot.aim.obj && (robot.aim.type == ringed_id || robot.aim.pos.y - robot.pos.y > 4.0f);

    // (And the ordinary ones of the third playthrough: in the tower in the Amusement Park a blow of theirs takes 2,677 of his 3,494,
    //   and nothing hurts him in there)
    const bool plain = ! perched && ! robot.aim.hack && robot.aim.most >= 1500 && robot.aim.most < 8000 && runner.fair && ! Bursts (robot.aim.type) && SK_FAR_DebugTools_PlayerLevel () >= 40;

    if (player == 0 || robot.aim.kind != aim_e::enemy || (robot.aim.most < 8000 && ! robot.aim.hack && ! perched && ! plain) || AsMachine () || ! Player9S ())
    {
      from = 0.0;
      return;
    }

    // (To be hacked: no blow, no shot, no Pod program)
    if (robot.aim.hack)
      buttons &= ~(pad_rb | pad_x | 0x0100u | 0x8000u);

    if (whom != robot.aim.id || now - seen > 30.0)
    {
      whom  = robot.aim.id;
      since = now;
      times = 0;
      vain  = 0;
    }

    seen = now;

    uint32_t target = 0;
    float    fill   = 0.0f;

    Peek (player + 0x16D80, target);
    Peek (player + 0x16D84, fill);

    // Hurt, he limps: no dodge, no blow, and no faster than a walk (the story has it so for the end of the fight with Eve).
    //   Up to him then, and the button held.  (It stood there, pressing for a dodge that never came, and took 40 hits)
    uint32_t hurt [2] = { };
    float    shock    = 0.0f;

    Peek (player + 0x16ED4, hurt [0]);
    Peek (player + 0x16ED8, hurt [1]);
    Peek (player + 0x16EDC, shock);

    if (hurt [0] != 0 || hurt [1] != 0 || shock > 0.0f)
    {
      static double held = 0.0, rises = 0.0, said = 0.0;
      static float  full = 0.0f;

      if (now - said > 60.0)
      {
        said = now;
        Say (std::format ("limps: goes to the enemy at {}, {:.0f} m away, to hack it", Text (robot.aim.pos), Flat (robot.aim.pos, robot.pos)));
      }

      buttons &= ~(pad_rt | pad_a | pad_x | pad_b | 0x8000u);
      from     = 0.0;

      if (Flat (robot.aim.pos, robot.pos) > 9.0f)
      {
        float turn = 0.0f;
        Steer (robot.aim.pos, x, y, turn);
      }

      else
        x = y = 0.0f;

      if (target != robot.aim.id)
      {
        held = 0.0;
        return;
      }

      if (held == 0.0 || fill > full + 0.002f || fill < full - 0.1f)
      {
        rises = now;
        full  = fill;
      }

      if (held == 0.0)
        held = now;

      // (Nothing comes of it: let go for a moment, and again)
      if (now - rises > 2.5)
      {
        if (now - rises > 2.7)
          held = 0.0;

        return;
      }

      buttons |= 0x8000u;
      return;
    }

    // (A dodge first, and then some blows: with the button held again at once it stood in front of the tank most of the time, and used up
    //   20 recovery items in half a minute)
    if (from != 0.0 && (buttons & pad_rt) != 0)
      off = now + 1.0 + 0.5 * std::min (++vain, 6);

    //   (Close by, or four times in vain: the blade)
    if (plain && from == 0.0 && ((times >= 4 && robot.aim.most < 4000) || Flat (robot.aim.pos, robot.pos) < 3.0f))
      return;

    if ((now - since < (plain ? 0.5 : 15.0) && ! robot.aim.hack && ! perched) || now < off || (buttons & pad_rt) != 0 || target != robot.aim.id ||
          Flat (robot.aim.pos, robot.pos) > (perched ? 22.0f : 14.0f) || std::abs (robot.aim.pos.y - robot.pos.y) > (perched ? 14.0f : 9.0f))
    {
      from = 0.0;
      return;
    }

    // (From a few steps off, 2B in front: beside him, Eve hit him three times before the ring was full)
    if (from == 0.0 && Flat (robot.aim.pos, robot.pos) < 6.5f && ! plain)
    {
      if (now - left_at > 12.0)
      {
        float least = 1e9f;

        for ( int i = 0 ; i < 16 ; ++i )
        {
          const float angle = i * 0.3927f;
          const vec_s p     = { robot.aim.pos.x + 9.0f * std::cos (angle), robot.pos.y, robot.aim.pos.z + 9.0f * std::sin (angle) };

          if (Flat (p, robot.pos) < least && Walkable (p) && Straight (p))
          {
            least = Flat (p, robot.pos);
            back  = p;
          }
        }

        if (least < 1e9f)
          left_at = now;
      }

      if (now - left_at < 2.5 && Flat (back, robot.pos) > 1.0f)
      {
        float turn = 0.0f;

        Steer (back, x, y, turn);
        buttons &= ~(pad_a | pad_x | pad_b);
        return;
      }
    }

    if (from == 0.0)
    {
      from = now;
      rose = now;
      most = 0.0f;

      if ((++times <= 3 && ! plain) || times % 10 == 0)
        Say (std::format ("hacks the enemy at {}, {:.1f} m away, time {}: {} of {} health", Text (robot.aim.pos), Flat (robot.aim.pos, robot.pos), times, robot.aim.hp, robot.aim.most));
    }

    // (Eve's ring takes longer: it was half full after 3.5 s)
    if (fill > most + 0.002f)
    {
      most = fill;
      rose = now;
    }

    if (now - from > 3.5 && (now - rose > 1.5 || now - from > 12.0))
    {
      if (times <= 3 || times % 10 == 0)
        Say (std::format ("held the button to hack it for {:.1f} s: {:.2f} of the ring", now - from, most));

      // (The ring is full, and nothing: it lets only machines in.  One of the City Ruins' six, and five are enough: the
      //   others first)
      if (robot.aim.hack && most > 0.97f && times >= 2 && robot.goals.size () > 1)
      {
        Say (std::format ("the enemy at {} can not be hacked like that: leaves it for later", Text (robot.aim.pos)));

        robot.skip [robot.aim.obj] = now + 1800.0;

        if (const auto on = std::min_element (robot.goals.begin (), robot.goals.end (), [&](const aim_s& a, const aim_s& b) { return Flat (a.pos, robot.aim.pos) < Flat (b.pos, robot.aim.pos); }); Flat (on->pos, robot.aim.pos) < 60.0f)
          robot.tried [{ aim_e::goal, on->id }] = now + 1800.0;

        robot.aim = { };
        way.state = way_s::none;
      }

      off  = now + 3.0;
      from = 0.0;
      return;
    }

    buttons = (buttons & ~(pad_a | pad_x | pad_b)) | 0x8000u;
  }

  // Unaided: keeps its place on such a belt while it stands and thinks.  (Below the abandoned factory one took it
  //   back to where it began during each look for a way)
  void
  Stay (double now, float& x, float& y)
  {
    static vec_s  place;
    static bool   stays = false;
    static double last  = 0.0;

    vec_s v;

    if (now - std::exchange (last, now) > 0.5)
      stays = false;

    if (std::hypot (x, y) > 0.15f || ! OnBelt (v))
    {
      stays = false;
      return;
    }

    if (! std::exchange (stays, true))
      place = robot.pos;

    const float dx = place.x - robot.pos.x, dz = place.z - robot.pos.z, d = std::hypot (dx, dz);

    float fx = robot.look.x - robot.cam.x, fz = robot.look.z - robot.cam.z;

    if (const float f = std::hypot (fx, fz); d > 0.25f && d < 6.0f && f > 1e-3f && dx * v.x + dz * v.z < 0.0f)
    {
      fx /= f; fz /= f;

      const float s = std::min (1.0f, 0.45f + d * 0.4f);

      x = (dz * fx - dx * fz) / d * s;
      y = (dx * fx + dz * fz) / d * s;
    }
  }

  // Unaided: not under a press that comes down.  (The conveyor belts below the abandoned factory, six of them in a
  //   row: one took all of 5,479 health at once.  It waits right before each, and is through while it is up)
  void
  Presses (double now, float& x, float& y, uint32_t& buttons)
  {
    constexpr uint32_t press_id = 0xF0104;
    constexpr float    half     = 2.0f;

    Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
    {
      if (id != press_id)
        return;

      // (Its second bone is the plate)
      uintptr_t bones = 0;
      vec_s     p, plate;
      int       n = 0;

      if (! (Peek (obj + obj_pos, p) && Flat (p, robot.pos) < 45.0f && std::abs (p.y - robot.pos.y) < 6.0f && Peek (obj + 0x568, n) && n >= 2 && Peek (obj + 0x560, bones) && Peek (bones + 0xE0, plate)))
        return;

      auto& w = robot.presses [handle];

      if (w.at == 0.0 || now - w.at > 1.0)
      {
        w      = { p, plate.y, plate.y };
        w.seen = now;
      }

      // (By how far it has gone: it trembles while it is up)
      if (w.at != 0.0 && w.goes != -1 && plate.y < w.top - 0.25f && plate.y < w.y)
      {
        w.goes = -1;
        w.low  = plate.y;

        // (It shakes when it hits the belt.  Taken for up and down again it was "up for 0.00 s", and the robot waited
        //   before it all through the next time it was up, again and again)
        if (w.rose == 0.0 || now - w.rose > 1.0)
        {
          w.fell = now;

          if (w.rose != 0.0)
            w.open = static_cast <float> (now - w.rose);
        }
      }

      else if (w.goes == -1 && plate.y > w.low + 0.25f)
      {
        if (w.fell != 0.0 && now - robot.press_said > 20.0)
        {
          robot.press_said = now;
          Say (std::format ("a press at {}: down for {:.2f} s, then up for {:.2f} s, {:.1f} m high", Text (w.pos), now - w.fell, w.open, w.top - w.pos.y));
        }

        w.goes = 1;
        w.rose = now;
      }

      w.y   = plate.y;
      w.low = std::min (w.low, plate.y);
      w.top = std::max (w.top, plate.y);
      w.at  = now;
    });

    if (robot.presses.empty ())
      return;

    float fx = robot.look.x - robot.cam.x, fz = robot.look.z - robot.cam.z;

    const float f = std::hypot (fx, fz);

    if (f < 1e-3f)
      return;

    fx /= f; fz /= f;

    // Where it wants to go (Steer, the other way round), and the stick for somewhere
    const float wx = fx * y - fz * x, wz = fz * y + fx * x, w = std::hypot (wx, wz);
    const auto  to = [&](float dx, float dz) { x = dz * fx - dx * fz; y = dx * fx + dz * fz; };

    // (Against the belt it makes 1.7 m/s, not 5.5: 9S goes back past them as a small machine.  The belt stands from
    //   0.6 s before they fall to 0.4 s after they rise)
    static vec_s  runs;
    static double ran = 0.0;

    if (vec_s v; OnBelt (v) && std::hypot (v.x, v.z) > 0.5f)
    {
      runs = v;
      ran  = now;
    }

    const float pace = w > 0.2f && now - ran < 12.0 ? std::clamp (5.5f + (runs.x * wx + runs.z * wz) / w, 1.2f, 5.5f) : 5.5f;
    const bool  slow = pace < 4.0f;

    // How far it gets in that time
    const auto gets = [&](float rest) { return slow ? std::min (std::max (rest, 0.0f), 0.4f) * 5.5f + std::max (rest - 0.4f, 0.0f) * pace : rest * 5.5f; };

    for ( auto& [ handle, p ] : robot.presses )
    {
      if (now - p.at > 0.3 || std::abs (robot.pos.y - p.pos.y) > 3.0f)
        continue;

      // (Never seen to move, for longer than one takes: it is off.  Up: for as long as it was last time)
      if (p.fell == 0.0 && p.rose == 0.0 && now - p.seen > 5.5)
        continue;

      const float dx = robot.pos.x - p.pos.x, dz = robot.pos.z - p.pos.z;

      if (std::abs (dx) > half + 6.0f || std::abs (dz) > half + 6.0f)
        continue;

      const float rest = p.goes == 1 ? p.open - static_cast <float> (now - p.rose) : -1.0f;

      // Under it: out the way it goes, or back if that is nearer
      if (std::abs (dx) < half + 0.5f && std::abs (dz) < half + 0.5f)
      {
        const bool  along_x = std::abs (wx) > std::abs (wz);
        const float in      = along_x ? dx : dz, go = (along_x ? wx : wz) < 0.0f ? -1.0f : 1.0f;
        const float on      = half + 0.5f - in * go;

        float s = go;

        if (w < 0.2f || (gets (rest - 0.1f) < on && in * go < 0.0f))
          s = in < 0.0f ? -1.0f : 1.0f;

        to (along_x ? s : 0.0f, along_x ? 0.0f : s);

        buttons &= ~(pad_x | pad_b | pad_a);
        break;
      }

      // Before it: through only if there is time for all of it
      const float d = std::max (std::abs (dx), std::abs (dz)) - half - 0.5f;

      if (d > (slow ? 1.2f : 4.0f))
        continue;

      const bool  by_x    = std::abs (dx) > std::abs (dz);
      const float away    = (by_x ? dx : dz) < 0.0f ? -1.0f : 1.0f;
      const bool  towards = w > 0.2f && (by_x ? wx : wz) * away < -0.3f * w;

      if (gets (rest - 0.15f) > d + 2.0f * half + 1.0f)
        continue;

      if (towards || d < (slow ? 0.6f : 1.5f))
      {
        // (A dodge, a jump or a blow would take it under)
        buttons &= ~(pad_rt | pad_a | pad_x | 0x8000u /* Y */);

        if (d < (slow ? 0.6f : 1.5f))
          to (by_x ? away : 0.0f, by_x ? 0.0f : away);
        else
          x = y = 0.0f;

        // (No way searches meanwhile, nor taken for stuck)
        robot.stuck_at = now;
        break;
      }
    }
  }

  // Each frame: what the gamepad does
  // Unaided: out of the way of an attack that comes, whatever it does otherwise
  void
  Evade (double now, float& x, float& y, uint32_t& buttons)
  {
    // The stick's directions on the ground (as Steer has them)
    float fx = robot.look.x - robot.cam.x, fz = robot.look.z - robot.cam.z;

    // (Held to the giant's core the stick moves the mobile form up and down, not to and fro.  It dodged as if along
    //   the ground, stayed in a lamp's beam for four seconds, and was hit by it once a second)
    const bool upright = robot.form == form_e::mobile && now - robot.core_at < 0.3;

    if (robot.form == form_e::mobile && ! upright)
    {
      fx = std::sin (robot.mobile_yaw);
      fz = std::cos (robot.mobile_yaw);
    }

    const float f = std::hypot (fx, fz);

    if (f < 1e-3f)
      return;

    fx /= f; fz /= f;

    // The fighter form flies across the screen: from behind, up is up.  Everything else goes along the ground
    float right [3] = { -fz, 0.0f, fx }, up [3] = { fx, 0.0f, fz };

    if (upright)
    {
      up [0] = up [2] = 0.0f;
      up [1] = 1.0f;
    }

    if (robot.form == form_e::fighter)
    {
      const float lx = robot.look.x - robot.cam.x, ly = robot.look.y - robot.cam.y, lz = robot.look.z - robot.cam.z;
      const float l2 = lx * lx + ly * ly + lz * lz;

      vec_s u { -lx * ly / l2, 1.0f - ly * ly / l2, -lz * ly / l2 };

      if (const float n = std::sqrt (u.x * u.x + u.y * u.y + u.z * u.z); n > 0.05f)
      {
        up [0] = u.x / n;
        up [1] = u.y / n;
        up [2] = u.z / n;
      }
    }

    const float plan [2] = { x, y };
    float       to   [2] = { };
    bool        dash     = false, cut = false;

    const auto open = [](float dx, float dz, float far_) -> bool
    {
      if (robot.form != form_e::foot)
        return true;

      const uint32_t kinds = std::exchange (ray_kinds, 1U);
      vec_s          at    = robot.pos;
      bool           goes  = true;

      for ( float d = 0.0f ; goes && d < far_ ; d += 1.25f )
      {
        spot_s next;

        goes = StepTo (at, at.x + dx * 1.25f, at.z + dz * 1.25f, next) && ! next.jump && next.pos.y > at.y - 1.2f;
        at   = next.pos;
      }

      ray_kinds = kinds;

      return goes;
    };

    // (A small machine within reach of the blade: a blow takes a fifth of a second, and most of them die of one or two.
    //   Seven of them round it in the City Ruins, one of them always about to strike, and it got out of the way for half
    //     a minute without a blow of its own)
    //   (Or none of its blows has got through for a while: two that swung their arms without end, and it kept 5 m off)
    const bool tires   = runner.fair && now - robot.fight_at > 6.0 && now - robot.fight_since > 6.0;
    const bool strikes = robot.form == form_e::foot && ! boss.on && robot.aim.kind == aim_e::enemy && ! robot.aim.big && robot.aim.hp > 0 && robot.aim.hp < 5000 &&
                           ! Bursts (robot.aim.type) && Flat (robot.aim.pos, robot.pos) < (tires ? 9.0f : 4.0f) && std::abs (robot.aim.pos.y - robot.pos.y) < 2.5f;

    //   (And with a crowd around it, healthy and with enough to heal with: at them)
    const bool brave   = strikes && runner.fair && robot.aim.most < 4000 && robot.share > 0.5f && robot.medicine >= 8 && now - robot.healed_seen < 0.5 &&
                           (now < robot.fight_till || tires || std::count_if (robot.enemies.begin (), robot.enemies.end (), [](const auto& e) { return ! e.big && Flat (e.pos, robot.pos) < 8.0f; }) >= 4);

    if (! SK_FAR_RobotDodge_Way (now, right, up, plan, robot.form == form_e::foot ? 7.0f : 18.0f, true, brave ? 2 : strikes ? 1 : 0, open, to, dash, cut))
      return;

    x = to [0];
    y = to [1];

    // (No blow of its own meanwhile: it would not move)
    if (robot.form == form_e::foot)
      buttons &= ~(pad_x | pad_b | 0x8000u);

    // (At a shot that a blow destroys)
    if (cut)
      buttons |= pad_x;

    if (dash)
    {
      buttons |=  pad_rt;
      buttons &= ~pad_a;
    }
  }

  void
  Robot (double now, const SK_FAR_TimelineState& s)
  {
    // Which view the Pod's shots go by in this frame
    if (const pod_e path = path_view.exchange (pod_e::camera); true)
      pod_view = path != pod_e::camera ? path : PodAims ();

    struct pad_s
    {
      float    x = 0.0f, y = 0.0f, turn = 0.0f, tilt = 0.0f;
      uint32_t buttons = 0;

      // The right stick on an enemy: steering after it leaves it there
      bool     aimed = false;
      float    aim_x = 0.0f, aim_y = 0.0f;

      void aim (float ax, float ay) { aimed = true; aim_x = ax; aim_y = ay; }

      // ... and the left one, for the flight unit's guns
      bool     lined = false;
      float    line_x = 0.0f, line_y = 0.0f;

      void line (float lx, float ly) { lined = true; line_x = lx; line_y = ly; }

      // When the robot may keep out of the way of attacks: not in a talk or on a leap
      double   evades = 0.0;

     ~pad_s (void)
      {
        float to_x = lined ? line_x : x, to_y = lined ? line_y : y;

        if (evades != 0.0 && robot.form == form_e::foot && evades - robot.spares > 2.0)
          PodAtShots (aimed, aim_x, aim_y, buttons);

        if (evades != 0.0 && robot.form == form_e::foot && runner.unaided)
          PodInPassing (evades, aimed, aim_x, aim_y, buttons);

        if (evades != 0.0 && ! (runner.unaided && evades - robot.belt_at < 0.5 && AsMachine ()))
          Evade (evades, to_x, to_y, buttons);

        if (evades != 0.0 && robot.form == form_e::foot && runner.unaided)
          Frees (evades);

        if (evades != 0.0 && robot.form == form_e::foot)
          Presses (evades, to_x, to_y, buttons);

        if (evades != 0.0 && robot.form == form_e::foot && runner.unaided)
          Stay (evades, to_x, to_y);

        if (runner.unaided)
          SK_FAR_RobotDodge_Pad (buttons, to_x, to_y);

        // (In a small machine's body each blow and each shot makes it stand still, states 83h and 9Fh: none in passing.
        //   It fought a flying one over the belt, and was carried back)
        if (evades != 0.0 && runner.unaided && robot.form == form_e::foot && AsMachine ())
        {
          // (At the marker the button to hack stays: the lift's door at the factory's end is opened that way)
          const bool there = robot.near_since != 0.0 && (robot.aim.kind == aim_e::goal || robot.aim.kind == aim_e::quest);

          buttons &= robot.aim.kind == aim_e::enemy || evades < robot.heap_until ? ~pad_rb : ~(pad_rb | pad_x | pad_rt | pad_lt | (there ? 0u : 0x8000u));
          MachineHacks (evades, buttons);
        }

        else if (evades != 0.0 && runner.unaided && robot.form == form_e::foot && ! TowerHacks (evades, to_x, to_y, buttons) && ! MateHacks (evades, to_x, to_y, buttons))
          BossHacks (evades, to_x, to_y, buttons);

        pad_was [0] = to_x;
        pad_was [1] = to_y;
        pad_with    = buttons;

        if (evades != 0.0 && Sprints (to_x, to_y))
          buttons |= pad_rt;

        if (evades != 0.0 && robot.form == form_e::foot && StormDodges (to_x, to_y))
          buttons |= pad_rt;

        RaceSlows (buttons);

        SK_FAR_DebugTools_RobotPad (buttons, to_x, to_y, aimed ? aim_x : turn, aimed ? aim_y : tilt);
      }
    } pad;

    went_to = std::exchange (came_to, 0);

    if (Credits (now, pad.buttons))
      return;

    if (s.loading)
      return;

    //   (Not among the names of ending E's credits: it tried to sort its chips there)
    if (s.phase != 0xF31 && (SaveGame (now, pad.buttons) || Gear (now, pad.buttons)))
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
    const bool finale = runner.finale && runner.last_part && s.phase == 0xF31;
    const bool outro  = runner.finale && runner.last_part && (s.place == "BackTitle_True" || s.place == "BackTitle_FIN");

    if (cutscene || ! sees || finale || outro)
    {
      if (robot.blind == 0.0)
        robot.blind = now;

      // The Pods among themselves, whom to support and whom to watch.  The cursor is on none of the two at first: "back"
      //   moves it to the last, up to the first, A2, and then it confirms
      if (runner.unaided && ! cutscene && (runner.place.starts_with ("60_CD_POD") || runner.place.find ("_Pod_Talk") != std::string::npos || runner.place.find ("_Branch_A2_9S") != std::string::npos))
      {
        if (static double said = -100.0; now - said > 30.0)
          Say ("the Pods talk among themselves: confirms"), said = now;

        if (static int step = 0; now - robot.blind > 2.0)
        {
          if (now - robot.pressed >= 0.7)
            ++step;

          tap (step % 3 == 0 ? pad_b : step % 3 == 1 ? 0x0001u : pad_a, 0.7);
        }

        robot.stuck_at = robot.near_since = 0.0;
        return;
      }

      // On top of the machines' tower, before A2 and 9S fight: whom to play, asked while the game has the control still.
      //   A2 first, and 9S once it has seen her ending.  (The game's own name for that is D, 340_D_Tower_A2win: players know
      //     it as C)
      //     (Then "Are you sure?", yes and no: every second question is that one)
      int answers = 0, at = 0;

      if (const bool asks = runner.unaided && (TalkAsks (answers, at) || NovelChoice (answers, at)); ! asks)
        robot.chooses = false;

      else
      {
        static double last_at = -100.0;
        static int    asked   = 0;

        if (now - last_at > 20.0)
          asked = 0;

        last_at = now;

        if (! robot.chooses)
          ++asked;

        const int want = runner.place.starts_with ("330_") && answers == 2 && asked % 2 == 1 && ! SK_FAR_DebugTools_HasToken ("ending_D") ? 1 : 0;

        if (! std::exchange (robot.chooses, true))
        {
          robot.pressed = now;
          Say (std::format ("is asked to choose with the game in control, {} answers: picks number {}", answers, want + 1));
        }

        if (now - robot.pressed > 0.7)
        {
          robot.pressed = now;
          robot.answers = at < want ? pad_down : at > want ? pad_up : pad_a;
        }

        if (now - robot.pressed < 0.1)
          pad.buttons |= robot.answers;

        robot.stuck_at = robot.near_since = 0.0;
        runner.moved   = now;
        return;
      }

      // A text over the whole screen: reads on, line by line.  (Hundreds of lines about the opera singer: the run took it
      //   for standing still, and then for the screens after a death)
      if (const uint32_t text = NovelText (); runner.unaided && (text == 4 || text == 7))
      {
        if (std::exchange (robot.text, text) == 0)
          Say ("a text over the whole screen: reads it");

        if (std::exchange (robot.text_was, text) != text)
          runner.moved = now;

        robot.text_at = now;

        tap (pad_b, 0.6);

        robot.stuck_at = robot.near_since = 0.0;
        return;
      }

      // Ending E: shoots its way through the names of those who made the game
      //   (After five deaths: "Connect to the network?", for what others offer to help with.  Yes, the first, only reads)
      if (finale && s.place == "shooting" && SystemAsks ())
      {
        if (static double said = -100.0; now - said > 30.0)
          Say ("the credits: the game asks whether to connect to the network: yes"), said = now;

        tap (pad_a, 1.5);

        runner.moved   = now;
        robot.stuck_at = robot.near_since = 0.0;
        return;
      }

      if (finale && s.place == "shooting")
      {
        float aim [2] = { };

        if (SK_FAR_HackPlayer_Credits (pad.buttons, pad.x, pad.y, aim [0], aim [1]))
        {
          pad.turn = aim [0];
          pad.tilt = aim [1];
        }

        //   (The Pods' lines go on by themselves, "RESCUE OFFER RECEIVED FROM ..." does not: it waited there for four minutes)
        static double line_at = 0.0;

        if (! TalkWhole ())
          line_at = now;

        else if (now - line_at > 3.0)
          tap (pad_b, 1.5);

        runner.moved   = now;
        robot.stuck_at = robot.near_since = 0.0;
        return;
      }

      // After ending E: a few words to other players ("I did my best." "One thing is certain:" "I'm rooting for you.", each of which
      //   opens a list to choose from, and "Finish"), which FAR keeps from being sent, then the Pods' questions, answered above.
      //     Out of a list, one further, confirm: comes to "Finish" from wherever the cursor is, and changes no word
      if (outro && ! cutscene)
      {
        static double shut_at = 0.0, whole_at = 0.0;

        if (TalkOpen ())
          shut_at = now;

        if (! TalkWhole ())
          whole_at = now;

        if (SystemAsks ())
          tap (pad_a, 3.0);

        else if (TalkOpen ())
        {
          if (now - whole_at > 3.0)
            tap (pad_b, 1.5);
        }

        else if (const double t = now - shut_at - 3.0; t > 0.0)
        {
          static constexpr uint32_t round [] = { pad_b, pad_down, pad_a, 0, 0, 0 };

          const size_t k = static_cast <size_t> (t);

          if (static double said = -100.0; k == 0 && now - std::exchange (said, now) > 5.0)
            Say ("ending E: words to other players, which stay on this PC: \"Finish\"");

          if (t - k < 0.12)
            pad.buttons |= round [k % std::size (round)];
        }

        runner.moved   = now;
        robot.stuck_at = robot.near_since = 0.0;
        return;
      }

      // Dead: "Body Report" (Change Message, Continue; the cursor is on the first, and confirm would open
      //   the words to choose from), the first time what the Reliquary is (closes with confirm), and it is back
      //   (Begun from here, and it never had the control: dead already)
      if (runner.unaided && ! runner.last_part && runner.dead_at == 0.0 && runner.from == "here" && runner.control == 0.0 && runner.passed == 0 && ! cutscene && now - runner.since > 30.0 && now - robot.blind > 30.0 && now - robot.text_at > 30.0 &&
            s.place.find ("bunker_Setup") == std::string::npos)
      {
        Say ("never had the control: takes this for the screens after a death");
        runner.dead_at = now - 6.0;
      }

      if (runner.dead_at != 0.0)
      {
        // (GAME OVER, with "Load Game" and "Return to Title Screen": the runner loads its save instead)
        if (const double t = now - runner.dead_at - 6.0 ; t > 0.0 && ! LastBody ())
        {
          const int k = static_cast <int> (t / 1.5);

          //   (Still not through after a while: in the words to choose from, perhaps.  Every other round it cancels)
          if (k >= 15 && k / 3 % 2 == 1)
            pad.buttons |= t - k * 1.5 < 0.1 ? pad_b : 0;

          else if (k % 3 == 2)
            pad.buttons |= t - k * 1.5 < 0.1 ? pad_a : 0;

          else if (std::exchange (robot.dead_step, k) != k)
            SK_FAR_DebugTools_Click (811.0f, 590.0f);
        }

        robot.stuck_at = robot.near_since = 0.0;
        return;
      }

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

      // The story's save points (save_p100_10, as the flight unit leaves the Bunker): "Save your current
      //   progress?", the cursor on No, and only confirm answers it.  (B left it open for 90 s, at 60 and
      //     at 120 FPS.)  Confirm on No goes on without a save
      if (s.place.starts_with ("save_") && ! cutscene && now - robot.blind > 2.0)
        tap (pad_a, 1.5);

      else if (! cutscene && now - robot.blind > 4.0)
      {
        if (robot.blind_said != robot.blind)
        {
          robot.blind_said = robot.blind;
          Say ("the game has had the control for 4 s, no cutscene: presses B every 1.5 s");
        }

        // (A document in a memory, as the "YoRHa Body Storage Records" in 9S's own, closes with confirm only)
        //   (And so does a question about a text over the whole screen: "back" moves the cursor to the last answer)
        if ((Hacking () || (runner.unaided && NovelAsks ())) && now - robot.blind > 6.0 && static_cast <int> ((now - robot.blind) / 3.0) % 2 == 0)
          tap (pad_a, 1.5);
        else
          tap (pad_b, 1.5);
      }

      // "Items Obtained" closes with confirm only, and counts as part of the cutscene before it (the Ocean
      //   Access Key at the end of scene 211).  Confirm does nothing to a cutscene
      //   (Not in a talk whose lines end with their voices: a press while a line is typed makes all later ones wait for a button.
      //     The one before the last choice on the Tower took 117 s instead of 78)
      if (cutscene && now - robot.blind > 40.0)
      {
        static double seen = 0.0, whole_at = 0.0;

        if (! TalkWhole () || now - seen > 1.0)
          whole_at = now;

        seen = now;

        if (! TalkOpen ())
          tap (pad_a, 5.0);
        else if (TalkWaits () || now - whole_at > 12.0)
          tap (pad_a, 1.5);
      }

      robot.stuck_at = robot.near_since = 0.0;
      return;
    }

    if (robot.blind != 0.0 && robot.blind_said == robot.blind)
      Say (std::format ("the player has the control again, after {:.1f} s", now - robot.blind));

    robot.blind = 0.0;
    robot.text  = 0;

    // The flight unit's mobile form: both sticks read against the game's camera turn (see Steer)
    if (const form_e form = Form (robot.mobile_yaw, robot.facing, robot.view); form != robot.form)
    {
      robot.form = form;
      Say (form == form_e::mobile  ? "the flight unit's mobile form: aims with the right stick" :
           form == form_e::fighter ? "the flight unit's fighter form" : "on foot");
    }

    // The player's level: 5 or more above the enemies in battle, else raised to 8 above the strongest of
    //   them (up to its highest, 99), as the game's level-up does: a save behind the story lost its fights
    //     before the boss came.  The scene's later runs start at the level the first one raised it to,
    //       the same at 60 and 120 FPS
    if (scene_s& scene = runner.scenes [runner.scene]; ! runner.fair)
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

    // (The game empties the bag as 10_A_bunker_Robot_Battle begins (exe+860a50), as after a death: down to
    //   the City Ruins there is only what was picked up in the Bunker)
    // For its health: a recovery item under half of it, 4 s apart; the smallest that does, or below a quarter
    //   the biggest (0-3: small, medium, large, full).  Also when the next blow like the worst of late would be
    //     the last: Engels' take 650 of the 800 at level 1
    if (runner.fair)
    {
      const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
      int        hp     = 0, most = 0;

      if (player != 0 && Peek (player + obj_hp, hp) && Peek (player + obj_hp + 4, most) && most > 0)
      {
        const float share = static_cast <float> (hp) / static_cast <float> (most);

        robot.least = std::min (robot.least, share);

        // (With a good many left, a quarter more than that: the next one took 1,255 where the worst had taken
        //   1,218, and it had 1,255)
        int items = 0;

        for ( int i = 0 ; i < 4 ; ++i )
          items += SK_FAR_DebugTools_ItemCount (i);

        robot.healed_seen = now;
        robot.share       = share;
        robot.medicine    = items;

        // (Nothing to heal with: past the ordinary ones, if the story goes on somewhere else.  In the City Ruins 13 of
        //   them, and the camp with its traders 300 m further on: it died in one crowd or the next five times.  Not
        //     past those the story waits for, nor past a boss.  Eve had 4,300 of 33,121 left)
        const bool away = runner.unaided && ! boss.on && ! robot.unit && ! Hacking () && ! robot.goals.empty () && now > robot.seek_until + 60.0 && now > robot.fight_till + 60.0 &&
                            std::none_of (robot.enemies.begin (), robot.enemies.end (), [&](const auto& e) { return e.most >= 8000 && Flat (e.pos, robot.pos) < 60.0f; }) &&
                            std::none_of (robot.goals.begin (), robot.goals.end (), [&](const auto& g) { return Flat (g.pos, robot.pos) < 40.0f; });

        if (runner.fair && items == 0 && away && now + 5.0 > robot.field.pass &&
              std::count_if (robot.enemies.begin (), robot.enemies.end (), [&](const auto& e) { return Flat (e.pos, robot.pos) < 40.0f; }) >= 4)
        {
          if (now > robot.field.pass)
            Say (std::format ("has nothing to heal with, and {} enemies are about: on, without a fight", robot.enemies.size ()));

          robot.field.pass = now + 15.0;
        }

        //   (... and that much longer.  In the tower in the Amusement Park one took the 2,677 it had left, six minutes after the
        //     last one, with 35 in its bag)
        //     (Ten were many before: in the machines' tower, with no trader anywhere, it used one every ten seconds at 78 % of its
        //       health, for one such blow minutes before)
        const bool  many  = runner.unaided && items >= 18;
        const float next  = static_cast <float> (SK_FAR_RobotDodge_Worst (many ? 600.0 : 90.0)) * (many ? 1.25f : 1.0f);
        const bool  grave = share < 0.9f && (static_cast <float> (hp) <= next ||
                                               // (Plenty of them, and blows that take most of it about: never far from whole)
                                               (runner.unaided && items >= 20 && share < 0.85f && next > 0.6f * static_cast <float> (most)));

        //   (Where the next one kills, one after the other: a player opens the quick menu for that, and nothing moves meanwhile.
        //     On the machines' tower's elevator each shot takes 3,262 of A2's 3,793)
        if (hp > 0 && (share < 0.5f || grave) && now - robot.healed > (grave && runner.unaided && static_cast <float> (hp) <= next ? 0.6 : grave ? 1.5 : 4.0))
        {
          int id = -1;

          for ( int i = 0 ; i < 4 ; ++i )
            if (const int n = share < 0.25f ? 3 - i : i; id < 0 && SK_FAR_DebugTools_ItemCount (n) > 0)
              id = n;

          robot.healed = now;

          if (id >= 0)
          {
            robot.heals++;

            // (The game takes it out of the bag as it is used)
            const int  had  = SK_FAR_DebugTools_ItemCount (id);
            const bool used = SK_FAR_MoveTest_UseItem     (id);

            Say (std::format ("{} a recovery item ({}) at {} of {} health, had {}, has {}", used ? "uses" : "can not use", id, hp, most, had, SK_FAR_DebugTools_ItemCount (id)));
          }

          else
          {
            if (away)
              robot.field.pass = std::max (robot.field.pass, now + 15.0);

            if (static double told = 0.0; now - told > 20.0)
            {
              told = now;
              Say (std::format ("has {} of {} health and nothing to heal with{}", hp, most, away ? ": on, without a fight" : ""));
            }
          }
        }
      }
    }

    // (It shall come in as it does when nobody disturbs it.  Or the scene's start, with still:)
    came_to = 1;

    // (Whether it has rested enough: nothing further down is asked meanwhile.  It stood on through its death and at the
    //   access point it was brought back to)
    if (robot.resting)
      Rests (now);

    if (robot.waits || robot.resting || (runner.still > 0.0 && now - runner.since < runner.still))
    {
      for ( const auto& [at, bits] : runner.presses )
      {
        if (const double t = now - runner.since - at; t >= 0.0 && t < 5.0 && std::fmod (t, 1.2) < 0.1)
          pad.buttons |= bits;
      }

      runner.moved = now;
      return;
    }

    if (Pail (now, pad.x, pad.y, pad.turn, pad.buttons) || SelfHack (now, pad.buttons))
      return;

    // Asked to choose: the first answer, which takes the job or goes on with the story.  Asked for the third
    //   time in one talk, the last, which ends it.  (The Resistance Camp's guide: a list of things to ask)
    if (TalkOpen () && now - robot.talks_at > 10.0)
      robot.questions = 0;

    //   (Offered a side quest: a few more.  The machine by the manhole in the City Ruins asks four times
    //     whether to go on, and was told no at the third, five times over)
    if (int answers = 0, at = 0; TalkAsks (answers, at))
    {
      //   (Back at the list of a screen's old stories after one of them: enough.  Each takes longer than the 10 s above,
      //     and copy after copy read them all over again)
      const bool enough = runner.unaided && now - robot.text_at < 15.0;
      const int  most   = enough ? 0 : robot.aim.kind == aim_e::quest ? 8 : 3;

      if (enough)
        robot.text_at = now - 5.0;

      if (! std::exchange (robot.chooses, true))
      {
        // (By someone it did not begin to talk to)
        if (now - robot.talked > 120.0 || Flat (robot.pos, robot.talk_at) > 2.0f)
          robot.held = true;

        robot.pressed = now;
        robot.talked  = now;
        robot.talk_at = robot.pos;

        // (One answer less than before: what it asked is gone from the list, and it gets on.  Pascal has three
        //   things to tell about the forest castle's king: left with one of them open, the talk began anew)
        if (robot.questions == 0 || answers != robot.choices - 1)
          robot.questions++;

        robot.choices = answers;

        if (runner.unaided && answers == 2 && robot.questions < most)
        {
          // (Another race: yes, each time)
          if (robot.second.contains (robot.asked) && robot.errand.quest != 0x300)
            robot.questions = most;

          else
          {
            robot.chose_by   = robot.asked;
            robot.chose_when = now;
          }
        }

        Say (std::format ("is asked to choose, {} answers: picks the {}", answers, robot.questions < most ? "first" : "last"));
      }

      // (The inventor in the tree: 10 G to 20,000 G, "Don't invest."  He needs 180,000)
      //   (And out of the camp's store room by mistake: to stay.  Outside, all its crates are back where they were)
      const int want = Asked (0x240) && answers == 9 ? 7 : InStore (true) ? answers - 1 : robot.questions < most ? 0 : answers - 1;

      if (robot.chose_by != 0)
        robot.chose_when = now;

      robot.talks_at = now;

      if (now - robot.pressed > 0.7)
      {
        robot.pressed = now;
        robot.answers = at < want ? pad_down : at > want ? pad_up : pad_a;
      }

      if (now - robot.pressed < 0.1)
        pad.buttons |= robot.answers;

      robot.stuck_at = robot.near_since = 0.0;
      runner.moved   = now;
      return;
    }

    robot.chooses = false;
    robot.answers = 0;

    // A talk's line shown whole waits for a button: the robot pressed one during the talk, at something
    //   to use, and the talk's later lines wait as well.  B, as a player would, every 1.5 s, whatever
    //     else it does.  (The Bunker's radio talk at the start of 16_AB_bunker_Order stopped for good at
    //       120 FPS after such a press; at 60 FPS a jump of the robot's happened to move it on)
    if (TalkWaits ())
    {
      if (robot.talk_wait == 0.0)
        robot.talk_wait = now;

      if (! robot.talk_told)
      {
        robot.talk_told = true;
        Say ("a talk's line waits for a button (a press during the talk): presses B every 1.5 s while one does");
      }

      if (std::fmod (now - robot.talk_wait, 1.5) < 0.1)
        pad.buttons |= pad_b;
    }

    else
      robot.talk_wait = 0.0;

    // (Or a line that has no voice, in a talk it does not know it began: the trader's in the City Ruins stood
    //   there for minutes, begun by a press at something else, and it tried one side of him after the other)
    if (! runner.unaided || ! TalkWhole ())
      robot.talk_whole = 0.0;

    else if (robot.talk_whole == 0.0)
      robot.talk_whole = now;

    else if (now - robot.talk_whole > 10.0 && std::fmod (now - robot.talk_whole, 1.5) < 0.1)
      pad.buttons |= pad_b;

    // A talk it began: it stays there till it is over.  (The window shuts between two lines now and then)
    if (TalkOpen ())
    {
      robot.talks_at = now;

      if (now - robot.talked < 3.0)
        robot.answered.insert (robot.asked);
    }

    //   At a marker, where the story may go on now, a while longer
    //   (Not where those who stand about go on talking, and one of them is to be hacked)
    if (runner.trying == 0.0 && now - robot.talked < 120.0 && Flat (robot.pos, robot.talk_at) < 2.0f &&
          now - robot.talks_at < (robot.aim.kind == aim_e::goal ? 4.0 : 1.5) &&
            ! (robot.listens != 0.0 && now - robot.listens > 8.0 && QuestHack (now, robot.errand.mid, 6.0f).kind != aim_e::none))
    {
      if (robot.listens == 0.0)
      {
        robot.listens  = now;
        robot.heard_in = runner.place;
      }

      // (Its lines wait for a button too, without the flag TalkWaits asks for)
      if (std::fmod (now - robot.listens, 1.2) < 0.1 && now - robot.listens > 1.0 && ! TalkWaits () && TalkOpen ())
        pad.buttons |= pad_b;

      robot.stuck_at = robot.near_since = 0.0;
      robot.best_at  = runner.moved     = now;
      return;
    }

    if (robot.listens != 0.0)
    {
      const bool own = ! std::exchange (robot.held, false);

      // (Someone near, with nothing more to say: a clown in the Amusement Park said the same line for good)
      if (own && now - robot.listens > 2.0 && robot.aim.kind == aim_e::person)
        robot.tried [{ robot.aim.kind, robot.aim.id }] = now + 600.0;

      // (One talk goes on after a question or the trader's shop, its window gone for a few seconds)
      if (own && now - robot.listens > 3.0 && robot.aim.kind == aim_e::quest)
      {
        // (Each counted once.  Counted only 15 s after the last one, those of 4 s, one after the other, never were)
        if (now - robot.errand.talked > 15.0)
        {
          robot.errand.talks++;
          robot.errand.talked = now;
        }

        // (And whoever is about there may be what the talk was about, whether they have seen it or not: Jackass wants the
        //   three machines fought that stand 20 m from her in the City Ruins, q150.  "Come on! Do it already!")
        const vec_s at = robot.errand.mid;

        if (robot.errand.quest != 0 && robot.errand.quest < errand_s::items && robot.taken.contains (robot.errand.quest))
        {
          // (From the start again as the quest gets on: the lost girl's talks on her way home were five, and those of
          //   Jean-Paul's admirers eight, each about something else)
          if (auto& was = robot.asked_in [robot.errand.quest]; Asked (robot.errand.quest) && was != robot.states [robot.errand.quest])
          {
            was = robot.states [robot.errand.quest];
            robot.asks [robot.errand.quest] = 0;
          }

          if (robot.asks [robot.errand.quest]++ == 0)
            robot.asked_from [robot.errand.quest] = now;

          if (const auto n = std::count_if (bodies.begin (), bodies.end (), [&](const vec_s& p) { return Flat (p, at) < 45.0f && std::abs (p.y - at.y) < 12.0f; }); n > 0)
          {
            if (now > robot.fight_till)
              Say (std::format ("goes for the {} enemies near who it talked to", n));

            robot.fight_for  = at;
            robot.fight_tall = 12.0f;
            robot.fight_till = now + 60.0;
            robot.field      = { };        // (what it fought before does not count: nor is it on past these)
            robot.spent.clear ();          // (nor how long it was after those of the round before: the same places in memory)
          }
        }
      }

      // (At a marker still shown: the talk changed nothing, another one first.  The camp's leader sends
      //   them to the traders and the guide, and says so again and again)
      if (own && now - robot.listens > 6.0 && robot.aim.kind == aim_e::goal && robot.heard_in == runner.place && Flat (robot.aim.pos, robot.pos) < 15.0f &&
            std::any_of (robot.goals.begin (), robot.goals.end (), [&](const aim_s& g) { return g.id == robot.aim.id; }))
      {
        if (robot.goals.size () > 1)
          Say ("the talk at the marker changed nothing: to another one first");

        AskAnew ();
        robot.reached.insert (robot.aim.id);
        robot.tried [{ aim_e::goal, robot.aim.id }] = now + (robot.goals.size () > 1 || ! runner.unaided ? 90.0 : 30.0);

        // (And then back to it, whatever else it is after.  The camp's leader has more to say the second time she is asked
        //   about the fuel filter, and A2 ran at a wall for four minutes, to an area behind it)
        robot.again    = robot.aim.id;
        robot.again_at = now + 90.0;
      }

      robot.listens = 0.0;
    }

    // The scene is over: can the player walk again?  One step to each side
    if (runner.trying != 0.0)
    {
      const int side = runner.tries % 4;

      pad.x = side == 1 ? 1.0f : side == 3 ? -1.0f : 0.0f;
      pad.y = side == 0 ? 1.0f : side == 2 ? -1.0f : 0.0f;
      return;
    }

    came_to = 2;

    if (robot.dashes && now - robot.penned > 180.0)
      robot.dashes = false;

    if (robot.hurls && now - robot.hurls_at > (Sole ().empty () ? 480.0 : 90.0))
      robot.hurls = false;

    if (now < robot.heap_until && std::any_of (robot.heaps.begin (), robot.heaps.end (), [&](const vec_s& p) { return Flat (p, robot.heap) < 0.5f; }))
    {
      Steer (robot.heap, pad.x, pad.y, pad.turn);

      pad.x *= 0.5f;
      pad.y *= 0.5f;
      tap (pad_x, 0.4);
      return;
    }

    if (PushOn (now, pad.x, pad.y, pad.turn, pad.buttons))
      return;

    SK_FAR_ActionPrompt prompts [16];
    const int           prompt_count = SK_FAR_Input_ActionPrompts (prompts, 16);

    // Beside a crate: walks against it, until its button shows
    if (robot.against.y != 0.0f)
    {
      if (const bool foe = FoeNear (); now > robot.look_until || (robot.aim.id & 0xFF000000) != 0xE2000000 || foe)
      {
        // (No button from this side)
        if (! foe)
        {
          Say (std::format ("can not {} the crate at {} from {}", robot.beside_pull ? "pull" : "push", Text (robot.against), Text (robot.pos)));

          if (robot.beside_side.second >= 0)
            (robot.beside_pull ? robot.no_pull : robot.no_push) [robot.beside_side.first] |= 1 << robot.beside_side.second;
        }

        robot.against = { };
      }

      else
      {
        for ( int i = 0 ; i < prompt_count ; ++i )
          if (const auto b = std::find_if (robot.blocks.begin (), robot.blocks.end (), [&](const aim_s& a) { return a.id == prompts [i].owner; }); b != robot.blocks.end ())
          {
            robot.against = { };

            if (Push (now, *b))
              return;

            break;
          }

        Steer (robot.against, pad.x, pad.y, pad.turn);
        return;
      }
    }

    // (Not for everyone near: see Walks)
    robot.prompt = robot.calls = robot.next_to = false;

    for ( int i = 0 ; i < prompt_count ; ++i )
    {
      const vec_s at = { prompts [i].pos [0], prompts [i].pos [1], prompts [i].pos [2] };

      // (A bed: a break, a save, and to the question whether to continue the third answer was No)
      if (runner.unaided && robot.beds.contains (prompts [i].owner))
        continue;

      robot.prompt |= prompts [i].kind != 0x3C && prompts [i].kind != 0x3E;
      // (Over a counter: the Resistance Camp's supply trader is talked to from 1.5 m off, no nearer)
      //   (Not whoever it was there for before: it stood by the couple in the Flooded City's ruins, on its way to an access point 140 m off)
      if (robot.aim.kind == aim_e::quest && robot.errand.person && Flat (at, robot.errand.mid) < 1.5f && Flat (at, robot.aim.pos) < 5.0f)
      {
        // (Nor the one beside them.  Devola has something to be done, Popola next to her sells things, and 9S stood
        //   nearer to Popola: her shop, over and over)
        bool other = false;

        if (! Sole ().empty () && Flat (at, robot.errand.mid) > 0.5f)
        {
          Characters ([&](uint32_t handle, uintptr_t obj, uint32_t)
          {
            if (vec_s p; ! other && handle != prompts [i].owner && Peek (obj + obj_pos, p) && Flat (p, robot.errand.mid) < 0.3f && std::abs (p.y - robot.errand.mid.y) < 1.0f)
              other = ClassOf (obj).find ("NPC") != std::string::npos;
          });
        }

        // (Both are in the list then, and the game takes the nearer one)
        if (other)
        {
          robot.next_to = true;
          robot.other   = at;
        }

        else
          robot.prompt = robot.calls = true;
      }

      // (Emil in his van)
      if (robot.aim.kind == aim_e::quest && robot.aim.id == guide_at + 0xFF && Flat (at, robot.aim.pos) < 2.0f)
        robot.prompt = robot.calls = true;

      // (And someone who can be talked to from here is near enough, too.  2.3 m from a big machine up in Pascal's village it
      //   went on looking for a way to where that one stands, 80 s for each search, walked round it and fell)
      if ((robot.aim.kind == aim_e::goal || (robot.aim.kind == aim_e::person && runner.unaided)) &&
          Flat (at, robot.aim.pos) < 1.0f && Flat (robot.pos, robot.aim.pos) < 3.0f && std::abs (robot.pos.y - robot.aim.pos.y) < 2.0f &&
          //   (With nobody else nearer: beside Pascal three others stand, and the button went to one of them)
          std::none_of (prompts, prompts + prompt_count, [&](const auto& o)
          {
            const vec_s p = { o.pos [0], o.pos [1], o.pos [2] };

            return runner.unaided && (o.kind == 0x3C || o.kind == 0x3E) && Flat (p, at) > 0.8f && std::abs (p.y - robot.pos.y) < 2.0f && Flat (p, robot.pos) < Flat (at, robot.pos) + 0.3f;
          }))
        robot.prompt = robot.calls = true;

      for ( const auto& p : robot.people )
        robot.prompt |= Flat (at, p.pos) < 2.5f && (robot.aim.kind != aim_e::person || Flat (at, robot.aim.pos) < 2.5f);
    }

    // (It goes to their other side, until the button is for them)
    if (robot.next_to && Flat (robot.other, robot.pos) < Flat (robot.errand.mid, robot.pos) + 0.25f)
      robot.prompt = robot.calls = false;

    else
      robot.next_to = false;

    // Something to operate, and not only someone to talk to: that is what it is there for
    for ( int i = 0 ; i < prompt_count && Peaceful () ; ++i )
    {
      const auto& p = prompts [i];

      if (p.kind == 0x3C || p.kind == 0x3E || (runner.unaided && robot.beds.contains (p.owner)))
        continue;

      // (An item it took stays in the list, wherever the player is: the button for 5 s, 150 m from it)
      //   (Nor a lift's button on the floor below)
      if (Flat ({ p.pos [0], p.pos [1], p.pos [2] }, robot.pos) > 8.0f || (runner.unaided && std::abs (p.pos [1] - robot.pos.y) > 6.0f))
        continue;

      // (A crate: only when it finds no way past it)
      if (const auto b = std::find_if (robot.blocks.begin (), robot.blocks.end (), [&](const aim_s& a) { return a.id == p.owner; }); b != robot.blocks.end ())
      {
        // (In the Resistance Camp's store room only the one that is next)
        if ((Asked (0x650) || Asked (0x651)) && Flat (b->pos, { 326.0f, 9.5f, 660.0f }) < 25.0f && (robot.beside_side.first != b->id || robot.beside_side.second >= 0))
          continue;

        if (robot.crates [b->id] < now && ((robot.aim.id & 0xFF000000) == 0xE2000000 || (way.state == way_s::found && ! way.whole)) && Push (now, *b))
          return;

        continue;
      }

      // (Here for a side quest, at an access point: only for the mail it waits for.  Its menu begins with Quick Save)
      if (! Sole ().empty ())
      {
        bool point = false;

        Characters ([&](uint32_t handle, uintptr_t, uint32_t id) { point |= handle == p.owner && (id == access_id || id == 0xF1100); });

        // (Or the one that is to be switched on again)
        if (point && ! (robot.aim.kind == aim_e::goal && robot.aim.id == leave_at) && ! (Asked (0x162) && SK_FAR_DebugTools_HasToken ("q162/CLR") == 1))
        {
          if (const std::string mail = MailOf (); ! mail.empty () && robot.aim.kind == aim_e::quest && (robot.aim.id & 0xFFFFFF00) == mail_at &&
                Flat (robot.aim.pos, robot.pos) < 1.2f && now - robot.elsewhere.read > 25.0 && ! SK_FAR_RobotGear_Busy ())
          {
            robot.elsewhere.read = now;

            Say (std::format ("reads its mail at {}", Text ({ p.pos [0], p.pos [1], p.pos [2] })));

            // (From the Bunker's second visit on there is Transport as well, above it)
            const auto  state = SK_FAR_EventTimeline_State ();
            const bool  later = state.phase > 0x200 || (state.phase == 0x200 && std::atoi (state.place.c_str ()) >= 20);

            SK_FAR_RobotGear_Inbox (mail, ! later, robot.elsewhere.nth++ % 4, Player9S () ? 1 : 0);
            return;
          }

          continue;
        }
      }

      // (The story's marker is on an access point, and its menu once open and shut again changed nothing: the way
      //   on is its transport.  From below the City Ruins' crater up to the Bunker, after the Alien Ship)
      //   (Out of the Bunker: any of the three beside each other, the game takes the one the player looks at)
      if (const bool leaves = robot.aim.id == leave_at; runner.unaided && robot.aim.kind == aim_e::goal && Flat ({ p.pos [0], p.pos [1], p.pos [2] }, robot.aim.pos) < (leaves ? 6.0f : 3.0f))
      {
        bool device = false;

        Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
        {
          if (handle == p.owner)
            device = id == access_id || id == 0xF1100 || id == 0xF1610 || (ClassOf (obj).find ("BaAccess") != std::string::npos && ! InnerTerminal (obj));
        });

        auto& t = robot.transports [robot.aim.id];

        // (Or the story's mail, to be read there: after the fight with Adam the Commander sends one, and the story
        //   goes on once it was read.  The robot took the transport to the Bunker instead)
        if (device && SK_FAR_DebugTools_HasToken ("scenarioMail/CLOSE") == 1 && SK_FAR_DebugTools_HasToken ("scenarioMail/OPEN") != 1)
        {
          if (now - t.read > 20.0 && ! SK_FAR_RobotGear_Busy ())
          {
            t.read = now;

            Say (std::format ("reads its mail at {}", Text ({ p.pos [0], p.pos [1], p.pos [2] })));
            SK_FAR_RobotGear_Inbox ();
          }

          return;
        }

        if (device && t.first == 0.0)
          t.first = now;

        else if (device && now - t.first > (leaves ? 1.0 : 8.0) && t.times < (leaves ? 6 : 3) && now - t.last > 40.0 && ! SK_FAR_RobotGear_Busy ())
        {
          t.times++;
          t.last = now;

          // (Down here the Bunker heads the list, also once it is lost and can not be chosen: the Resistance Camp is the second.
          //   It went there by way of the Bunker, and was three minutes at the access point up there)
          const int skip = leaves && ! ring.on && ! robot.ride_up ? 1 : 0;

          Say (std::format ("takes the transport at {}, to the {} place on its list", Text ({ p.pos [0], p.pos [1], p.pos [2] }), skip != 0 ? "second" : "first"));
          SK_FAR_RobotGear_Transport (skip);
          return;
        }
      }

      // (The Bunker's terminals and access points: only their menu, with Quick Save first.  And the command
      //   room's lift is called by its button only when the robot wants it)
      //   (Nor the Resistance Camp's benches, class c0610: it sat down on them and got up again, for a minute)
      if (bool skip = false, point = false; ring.on || runner.keeps || runner.unaided)
      {
        Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
        {
          if (handle == p.owner)
          {
            point = id == access_id;
            skip  = (point && (ring.on || runner.keeps)) || id == 0xC0610 || (ring.on && ((id == 0xF1004 && robot.lift.id != 0) || (ClassOf (obj).find ("BaAccess") != std::string::npos &&
                       ! (runner.unaided && robot.aim.kind == aim_e::goal && InnerTerminal (obj)))));
          }
        });

        // (The one it came to save at, once)
        if (point && robot.aim.kind == aim_e::quest && (robot.aim.id & 0xFFFFFF00) == access_at &&
              (robot.save.place != runner.place || ! PointUsed ({ p.pos [0], p.pos [1], p.pos [2] })) && now >= robot.save.not_before)
        {
          SaveThere (now, { p.pos [0], p.pos [1], p.pos [2] });
          return;
        }

        if (skip)
          continue;
      }

      double& until = robot.used [p.owner];

      // (The old stories on a screen in the Resistance Camp, once: two minutes each time it came past)
      if (runner.unaided && (robot.read.contains (p.owner) || now - robot.text_at < 8.0))
      {
        bool screen = false;
        Characters ([&](uint32_t handle, uintptr_t, uint32_t id) { screen |= handle == p.owner && id == 0xCA102; });

        if (screen)
        {
          robot.read.insert (p.owner);
          continue;
        }
      }

      if (until == 0.0 || now > until + 60.0)
      {
        until = now + 5.0;

        // (The weapon trader is talked to by his stall, class ca102)
        for ( const auto& who : robot.names )
        {
          if (Flat (who.second, { p.pos [0], p.pos [1], p.pos [2] }) < 2.0f)
          {
            if (now - robot.talks_at > 1.5)
              robot.questions = 0;

            robot.held    = false;
            robot.talked  = now;
            robot.talk_at = robot.pos;
          }
        }

        // (Whose: the Copied City's kind 28 at 70000h are items to take, BehaviorSetItem)
        uint32_t cls = 0;
        Characters ([&](uint32_t handle, uintptr_t, uint32_t id) { if (handle == p.owner) cls = id; });

        Say (std::format ("uses something (kind {:x}, class {:x}) at {}", p.kind, cls, Text ({ p.pos [0], p.pos [1], p.pos [2] })));
      }

      if (now < until)
      {
        tap (pad_b, 1.2);
        return;
      }
    }

    // (The access point below the City Ruins, to switch it on again: its button shows only to who looks at it)
    if (robot.aim.kind == aim_e::quest && (robot.aim.id & 0xFFFFFF00) == guide_at && Flat (robot.aim.pos, { 204.5f, 0.0f, 343.1f }) < 0.5f &&
          Flat (robot.aim.pos, robot.pos) < 1.6f && std::abs (robot.aim.pos.y - robot.pos.y) < 2.0f && ! TalkOpen () && SK_FAR_DebugTools_HasToken ("q162/CLR") == 1)
    {
      const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
      float      turn   = 0.0f;

      constexpr vec_s to = { 202.5f, -105.6f, 343.4f };

      if (player != 0 && Peek (player + 0x94, turn) && std::abs (std::remainder (turn - std::atan2 (to.x - robot.pos.x, to.z - robot.pos.z), 6.2831853f)) > 0.35f)
        Steer (to, pad.x, pad.y, pad.turn);
      else
        tap (pad_b, 1.2);

      return;
    }

    // (Before an access point whose transport it wants: the same)
    if (robot.aim.kind == aim_e::goal && robot.aim.id == leave_at && robot.ride_there != 0.0 && now - robot.ride_there > (ring.on ? 5.0 : 0.0) && now - robot.ride_fresh < 0.4 && Flat (robot.ride_spot, robot.pos) < 3.2f &&
          std::abs (robot.ride_spot.y - robot.pos.y) < 2.0f && ! TalkOpen ())
    {
      const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
      float      turn   = 0.0f;
      vec_s      to;

      Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
      {
        if (vec_s p; (id == access_id || id == 0xF1100) && Peek (obj + obj_pos, p) && Flat (p, robot.ride_spot) < 2.2f)
          to = p;
      });

      // (There, then turned to it, for a second at each place.  Its button shows: no more of that)
      const bool shows = now - robot.transports [leave_at].first < 6.0;

      if (! shows && std::fmod (now - robot.ride_there, 2.5) < 1.3 && Flat (robot.ride_spot, robot.pos) > 0.3f)
        Steer (robot.ride_spot, pad.x, pad.y, pad.turn);

      else if (to.x != 0.0f && player != 0 && Peek (player + 0x94, turn) && std::abs (std::remainder (turn - std::atan2 (to.x - robot.pos.x, to.z - robot.pos.z), 6.2831853f)) > 0.35f)
        Steer (to, pad.x, pad.y, pad.turn);

      return;
    }

    // (Before the pilot in the wreck of the flight unit: B does something once 9S looks at them)
    if (robot.aim.kind == aim_e::zone && (robot.aim.id >> 24) == 0xE8 && robot.aim.local.x != 0.0f && Flat (robot.aim.pos, robot.pos) < 0.9f && ! TalkOpen ())
    {
      const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
      float      turn   = 0.0f;

      const vec_s to = robot.aim.local;

      if (player != 0 && Peek (player + 0x94, turn) && std::abs (std::remainder (turn - std::atan2 (to.x - robot.pos.x, to.z - robot.pos.z), 6.2831853f)) > 0.35f)
        Steer (to, pad.x, pad.y, pad.turn);
      else
        tap (pad_b, 1.2);

      return;
    }

    // (The door up the stairs behind Devola and Popola is not in that list either)
    if (robot.aim.kind == aim_e::zone && (robot.aim.id >> 24) == 0xE6 && Flat (robot.aim.pos, robot.pos) < 0.9f && std::abs (robot.aim.pos.y - robot.pos.y) < 2.0f && ! TalkOpen ())
    {
      static uint32_t at    = 0;
      static double   since = 0.0;

      if (std::exchange (at, robot.aim.id) != robot.aim.id || now - since > 20.0)
        since = now;

      // (Open: it had the door before it, and went on pressing)
      const bool shut = std::any_of (robot.gates.begin (), robot.gates.end (), [&](const aim_s& g) { return g.id == robot.aim.id; });

      if (shut && now - since < 5.0)
      {
        tap (pad_b, 1.2);
        return;
      }

      if (shut)
        robot.tried [{ robot.aim.kind, robot.aim.id }] = now + 20.0;

      robot.aim = { };
    }

    // A lift with a call button beside its door, which the game's list of prompts does not have (in the caves under
    //   the City Ruins, down to the Copied City, with the story's marker on the button): calls it, goes in once the
    //     door is open, and stands there while it goes
    came_to = 3;

    if (robot.cabin.x != 0.0f)
    {
      if (std::abs (robot.pos.y - robot.cabin_y) > 0.02f)
      {
        robot.cabin_y  = robot.pos.y;
        robot.cabin_at = now;
      }

      // (The theatre's stands still for a while on its way, where there is no door)
      double longest = 6.0;

      if (! Sole ().empty ())
      {
        longest = 20.0;

        Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
        {
          if (vec_s p; (id == 0xF0202 || id == 0xF0203 || id == 0xF0210) && Peek (obj + obj_pos, p) && Flat (p, robot.pos) < 8.0f && std::abs (p.y - robot.pos.y) < 2.5f)
            longest = 6.0;
        });
      }

      if (Flat (robot.cabin, robot.pos) < 2.4f && now - robot.cabin_at < longest)
      {
        if (Flat (robot.cabin, robot.pos) > 0.6f)
          Steer (robot.cabin, pad.x, pad.y, pad.turn);

        robot.stuck_at = robot.near_since = 0.0;
        robot.best_at  = runner.moved     = now;
        return;
      }

      robot.cabin = { };
      way.state   = way_s::none;

      // (The door was shut while it rode)
      ground.forget (robot.pos, 25.0f);
    }

    if (runner.unaided && robot.form == form_e::foot && (robot.aim.kind == aim_e::goal || (robot.aim.id & 0xFF000000) == 0xE3000000) &&
          //   (The marker behind the abandoned factory's boss hangs 5.4 m above the floor)
          Flat (robot.aim.pos, robot.pos) < 7.0f && std::abs (robot.aim.pos.y - robot.pos.y) < 7.0f &&
          //   (Something to be hacked near its door: not the lift's button)
          std::none_of (robot.panels.begin (), robot.panels.end (), [&](const auto& p) { return Flat (p.second, robot.aim.pos) < 1.0f; }))
    {
      constexpr uint32_t door_id = 0xF0202, other_id = 0xF0203, up_id = 0xF0210, cabin_id = 0xF0200, open_ = 0x4BD0F3F2;

      vec_s    door, cabin, button = robot.aim.pos;
      uint32_t state = 0;
      float    q [4] = { };
      bool     other = false;

      Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
      {
        if (vec_s p; (id == door_id || id == other_id || id == up_id || id == cabin_id) && Peek (obj + obj_pos, p) && Flat (p, robot.pos) < 8.0f)
        {
          if (id == cabin_id)
            cabin = p;

          else if (std::abs (p.y - robot.pos.y) < 2.0f && Peek (obj + obj_state, state) && Peek (obj + obj_turn, q))
          {
            door  = p;
            other = id != door_id;
          }
        }
      });

      // (Not in a fight.  But in that hall more and more of them come, and the door is the way out)
      if (! other && ! Peaceful ())
        door = { };

      // (One without a cabin of its own: in the hall of the abandoned factory's cult, with the marker on the door.  Its
      //   button is to the left of it, as at the others: 2.2 m from its middle)
      if (door.x != 0.0f && other)
      {
        if (now - std::exchange (robot.hall_at, now) > 10.0)
          robot.hall_since = now;

        if (Flat (robot.hall, door) > 0.5f)
        {
          vec_s in { 2.0f * (q [0] * q [2] + q [3] * q [1]), 0.0f, 1.0f - 2.0f * (q [0] * q [0] + q [1] * q [1]) };

          if (in.x * (door.x - robot.pos.x) + in.z * (door.z - robot.pos.z) < 0.0f)
            in = { -in.x, 0.0f, -in.z };

          robot.hall       = door;
          robot.hall_in    = in;
          robot.hall_since = now;
        }

        const vec_s& in = robot.hall_in;

        cabin  = { door.x + in.x * 2.8f, door.y, door.z + in.z * 2.8f };
        button = { door.x - in.x * 1.2f + in.z * 2.2f, robot.pos.y, door.z - in.z * 1.2f - in.x * 2.2f };

        // (Not one that can't be called)
        if (state != open_ && now - robot.hall_since > 60.0)
          door = { };
      }

      if (door.x != 0.0f && cabin.x != 0.0f)
      {
        robot.stuck_at = robot.near_since = 0.0;

        // (Someone beside it answers the button instead: the priest in the abandoned factory, who comes along to open
        //   it.  The robot asked again as soon as they were done, for 90 s, and the door stayed shut.  So it hears them
        //     out, waits, and goes to the door's own button if that is no use)
        if (! other && TalkOpen ())
        {
          if (now - std::exchange (robot.lift_talk, now) > 30.0)
            Say (std::format ("is talked to at the lift at {}: hears them out", Text (door)));

          tap (pad_b, 1.5);
          return;
        }

        // (Its own button, where the story's marker is not on it: behind the abandoned factory's boss it pressed in vain
        //   in front of the door's middle.  Nor where it is in the cabin: at the machines' unit in the forest it stood against
        //     the shut door.  Nor where it is behind the door's wall: at the one in the Amusement Park it walked against that)
        const bool in_wall = (robot.aim.pos.x - door.x) * (cabin.x - door.x) + (robot.aim.pos.z - door.z) * (cabin.z - door.z) > 0.5f * Flat (cabin, door);

        const bool own = ! other && (in_wall || now - robot.lift_talk < 60.0 || (robot.aim.id & 0xFF000000) == 0xE3000000 || robot.aim.pos.y - robot.pos.y > 2.5f || Flat (robot.aim.pos, cabin) < 1.5f);

        if (state != open_ && own)
        {
          if (now - robot.lift_talk < 12.0)
            return;

          const float dx = cabin.x - door.x, dz = cabin.z - door.z, d = std::max (std::hypot (dx, dz), 0.1f);
          button = { door.x - dx / d * 0.9f + dz / d * 2.0f, robot.pos.y, door.z - dz / d * 0.9f - dx / d * 2.0f };
        }

        if (state != open_)
        {
          // (Its own: offered from half a metre around that place only, to someone who faces it)
          //   (Come to it less than a metre from it, it pressed right there, in vain)
          static double off_it = 0.0, at_it = 0.0;

          const float by_it = Flat (button, robot.pos);

          if (by_it > 1.0f || off_it > now || std::abs (now - std::exchange (at_it, now)) > 2.0)
            off_it = now;

          if (by_it < (own ? 0.35f : other ? 0.6f : 1.6f) || (own && now - off_it > 4.0))
          {
            if (own && std::fmod (now, 1.5) < 0.2)
            {
              Steer ({ button.x + (cabin.x - door.x), button.y, button.z + (cabin.z - door.z) }, pad.x, pad.y, pad.turn);
              pad.x *= 0.4f;
              pad.y *= 0.4f;
            }

            if (static double told = 0.0; now - told > 20.0)
            {
              told = now;
              Say (std::format ("calls the lift at {}", Text (door)));
            }

            // (One with a red light, which only comes from below: in the Flooded City, and the way down was the tunnel)
            if (now - std::exchange (robot.called_at, now) > 3.0)
              robot.called_from = now;

            if ((robot.look_at.id & 0xFF000000) == 0xE3000000 && now - robot.called_from > 25.0)
            {
              Say (std::format ("the lift at {} does not come: another way", Text (door)));

              // (By its place: it is another object once the area has been loaded again)
              robot.no_lifts.push_back (door);

              // (It looks round only while it goes for nothing here)
              robot.look_until = 0.0;
              robot.look_at    = { };
              robot.aim        = { };
              return;
            }

            tap (pad_b, 1.5);
          }

          else
            Steer (button, pad.x, pad.y, pad.turn);

          return;
        }

        // (To the middle of the door first, then through it.  As far from the door as it is: in the abandoned factory
        //   the priest stands beside it, and the robot ran against him)
        const float dx = cabin.x - door.x, dz = cabin.z - door.z, d = std::max (std::hypot (dx, dz), 0.1f);
        const float on = ((robot.pos.x - door.x) * dx + (robot.pos.z - door.z) * dz) / d;
        const float by = std::abs ((robot.pos.x - door.x) * dz - (robot.pos.z - door.z) * dx) / d;

        const float back = std::clamp (-on, 1.6f, 4.0f);

        cabin.y = robot.pos.y;

        if (on > 0.3f && Flat (cabin, robot.pos) < 2.4f)
        {
          Say (std::format ("is in the lift at {}", Text (robot.pos)));

          robot.cabin    = cabin;
          robot.cabin_y  = robot.pos.y;
          robot.cabin_at = now + 6.0;

          // (The story's marker in it, and another one elsewhere: that one from here on.  In the machines' unit in the forest
          //   it climbed 60 m up inside, found no way for a moment, and went back down to the lift)
          if (robot.aim.kind == aim_e::goal && robot.goals.size () > 1 && Flat (robot.aim.pos, cabin) < 2.5f)
          {
            robot.visits [robot.aim.id]                    = 2;
            robot.tried  [{ aim_e::goal, robot.aim.id }] = now + 900.0;
          }

          // (Not back into it once it is out, for a marker that is far below again: on foot from there.  It stood in the
          //   lift behind the abandoned factory's boss for good)
          Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
          {
            if (vec_s p; (id == door_id || id == other_id || id == up_id) && Peek (obj + obj_pos, p) && Flat (p, door) < 2.0f)
              robot.rides [handle] = now + 300.0;
          });

          if ((robot.look_at.id & 0xFF000000) == 0xE3000000)
            robot.look_until = 0.0;
        }

        Steer (on < 0.3f && by > 0.6f ? vec_s { door.x - dx / d * back, robot.pos.y, door.z - dz / d * back } : cabin, pad.x, pad.y, pad.turn);
        return;
      }
    }

    came_to = 4;

    if (now < robot.hold_until)
    {
      // Again if the ground was not there yet
      if (robot.pos.y < robot.hold.y - 1.5f)
      {
        const float pos [3] = { robot.hold.x, robot.hold.y, robot.hold.z };
        SK_FAR_DebugTools_PutPlayer (pos, robot.hold_yaw);

        robot.hold_stood = 0.0;
      }

      // Put far off: done once the player has stood there for 1.5 s (falling, they drop 1.5 m within
      //   0.6 s and are put again)
      else if (robot.hold_far)
      {
        if (robot.hold_stood == 0.0)
          robot.hold_stood = now;

        else if (now - robot.hold_stood > 1.5)
        {
          robot.hold_until = now;
          robot.hold_far   = false;
        }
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

      // Taken back from there, on its own floor: past where the game lets the player go.  (The prologue's
      //   boss, phase 3: its marker 15 m outside the fight's ring, and the robot put the player there
      //     every 0.6 s, 507 times, until its time ran out)
      else if (Flat (robot.pos, robot.hold) > 8.0f)
      {
        robot.put_check = 0.0;

        if (++robot.pushed [robot.put_aim] >= 3)
        {
          robot.fell.insert (robot.put_aim);
          Say (std::format ("is taken back from where it was put ({}) a third time, to {}: never puts it there again", Text (robot.hold), Text (robot.pos)));
        }
      }

      else if (now > robot.put_check)
        robot.put_check = 0.0;
    }

    // As the ship: a hacking game, a little world of its own with things to shoot, or the platforms of a
    //   digital world (hack_player.cpp plays both)
    const auto digital = [&](bool person)
    {
      float aim [2] = { };

      if (SK_FAR_HackPlayer_World (person, pad.buttons, pad.x, pad.y, aim [0], aim [1]))
        runner.moved = now;

      pad.aim (aim [0], aim [1]);

      robot.stuck_at   = 0.0;
      robot.digital_at = now;
    };

    if (Hacking ())
    {
      if (now - robot.scanned > 0.5)
      {
        robot.scanned = now;
        Scan ();

        // (The Game Dev Machine's: what is wrong with them has to be found)
        if (Asked (0x290) || Asked (0x291))
          SK_FAR_HackPlayer_Visit (SK_FAR_DebugTools_HasToken ("q290_FIN") != 1 ? std::vector <float> { 7.6f, -7.6f, 8.0f, 0.0f, 13.5f, 0.0f } :
                                   SK_FAR_DebugTools_HasToken ("q291_FIN") != 1 ? std::vector <float> { 0.0f, -7.0f, 2.45f, -5.8f, 2.45f, -3.0f, 0.0f, -2.7f, 0.0f, -0.2f, 2.45f, 0.0f, 2.45f, 4.2f } :
                                                                                  std::vector <float> { });
      }

      digital (false);
      boss.last = now;
      return;
    }

    if (now - robot.scanned > 0.25 && now - robot.spares < 2.0)
    {
      robot.scanned = now;
      Scan ();
    }

    else if (now - robot.scanned > 0.25)
    {
      Look     (now);
      SaveSoon (now);
    }

    // (Round and round the middle, past them: standing still it is hit by everyone at once)
    if (now - robot.spares < 2.0 && robot.form == form_e::foot)
    {
      const float a = std::atan2 (robot.pos.x, robot.pos.z) + 0.7f;

      Steer ({ 9.0f * std::sin (a), robot.pos.y, 9.0f * std::cos (a) }, pad.x, pad.y, pad.turn);

      came_to    = 1;
      pad.evades = now;
      robot.aim  = { };

      robot.stuck_at = robot.near_since = 0.0;
      runner.moved   = boss.last = now;
      return;
    }

    // (The ring turns in every frame the player walks)
    if (ring.obj != 0)
    {
      RingRead ();

      if (ring.on && robot.aim.kind == aim_e::quest && std::any_of (std::begin (hangar_marks), std::end (hangar_marks), [](uint32_t m) { return robot.aim.id - m < 9; }))
      {
        robot.aim.ringed = true;
        robot.aim.local  = hangar_far;
      }

      if (ring.on && robot.aim.ringed)
        robot.aim.pos = RingToWorld (robot.aim.local);
    }

    // The flight unit fires at whatever enemy it has in front of its guns, not only at the one it goes for
    //   (they come from everywhere).  (It fired all the while, at nothing too)
    if (robot.form != form_e::foot && FlightFires ())
      pad.buttons |= pad_rb;

    // (Where an enemy is in this frame)
    const auto where = [&](const aim_s& e)
    {
      vec_s p = e.pos;
      Peek (e.obj + obj_pos, p);
      return p;
    };

    // Its mobile form turns to the right stick and fires that way, as in a hacking game: at the enemy
    //   within 100 m and 40 m of its height that is nearest, counting a half turn away as 25 m further
    //     (the game turns the unit at its own pace: exe+262910 closes a share of the gap each frame, up
    //       to a step), the one the robot goes for as 10 m and the one it fires at already as 5 m nearer,
    //         where it is in this frame.  (It turned only to the camera's left and right, and without an
    //           enemy to go for, it faced and fired the way it flew: to a marker, away from the enemies)
    //   One off the screen counts as 60 m further: it does not fire at those
    if (robot.form == form_e::mobile)
    {
      const auto away = [&](const vec_s& p) { return std::hypot (p.x - robot.pos.x, p.y - robot.pos.y, p.z - robot.pos.z); };

      const aim_s* best    = nullptr;
      float        closest = 1e9f;

      for ( const auto& e : robot.enemies )
      {
        const vec_s p    = where (e);
        const float dist = away (p);

        if (e.hp <= 0 || dist >= (e.type == core_id ? 200.0f : 100.0f) || std::abs (p.y - robot.pos.y) >= (e.type == core_id ? 120.0f : 40.0f))
          continue;

        const float off  = std::abs (std::remainder (robot.facing - std::atan2 (p.x - robot.pos.x, p.z - robot.pos.z), 6.2831853f));
        const float cost = dist + 25.0f * off / 3.1415927f + (SK_FAR_Culling_OnScreen (&p.x, 0.05f) ? 0.0f : 60.0f)
                         - (robot.aim.kind == aim_e::enemy && e.obj == robot.aim.obj ? 10.0f : 0.0f)
                         - (e.obj == robot.shot                                       ?  e.type == core_id ? 40.0f : 5.0f : 0.0f);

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

        // (Held to the giant's core: the shots fly level from 0.9 m below the unit's middle and the stick moves it up
        //   and sideways in front of the core.  So to the height of the lamp, or of the core)
        //   (The right stick then turns it as the camera sees it, not as the turn the mobile form goes by otherwise:
        //     it shot away from the core)
        //   (A lamp's beam is 2 m thick, comes from its middle and is there in one frame, and the lamp can be hit
        //     4 m around that: so 3.1 m above it)
        if (best->type == core_id)
        {
          robot.core_at = now;

          const float fx = robot.look.x - robot.cam.x, fz = robot.look.z - robot.cam.z, d = std::max (std::hypot (fx, fz), 0.1f);
          const float dx = at.x - robot.pos.x, dz = at.z - robot.pos.z, to = std::max (std::hypot (dx, dz), 0.1f);

          ax = (dz * fx - dx * fz) / d / to;
          ay = (dx * fx + dz * fz) / d / to;
          pad.aim (ax, ay);

          pad.line (std::clamp ((dz * fx - dx * fz) / d / 4.0f, -1.0f, 1.0f), std::clamp ((at.y + (best->big ? 0.9f : 4.0f) - robot.pos.y) / 2.5f, -1.0f, 1.0f));
        }

        if (static double told = 0.0; best->type == core_id && now - told > 15.0)
        {
          told = now;
          Say (std::format ("core: at {}, lamp {}, camera {} looks at {}, right stick {:.2f} {:.2f}, faces {:.2f}, view {}, form {}", Text (robot.pos), Text (at), Text (robot.cam), Text (robot.look), ax, ay, robot.facing, robot.view, static_cast <int> (robot.form)));
        }

        if (best->obj != robot.shot && best->type == core_id)
          Say (std::format ("shoots at the {} of the giant's core at {}, health {}", best->big ? "middle" : "lamp", Text (at), best->hp));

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

    // The fighter form seen from the side, in front of the giant's core: some 45 m off, it strikes at whatever comes
    //   close ("blocking close-range attacks with EMP blasts": three hits of half its health, and none of them in
    //     the list of attacks before).  The lamps fire a beam 2 m thick straight at it from their middle and can be
    //       hit 4 m around it, so 3.4 m above that.  (Not below: at the lower ones the unit gets 2 m under it at most)
    if (robot.form == form_e::fighter && robot.view != 1)
    {
      const float fx = robot.look.x - robot.cam.x, fz = robot.look.z - robot.cam.z, d = std::max (std::hypot (fx, fz), 0.1f);

      const aim_s* best = nullptr;
      float        most = 1e9f;

      for ( const auto& e : robot.enemies )
      {
        if (e.type != core_id || e.hp <= 0)
          continue;

        const vec_s p = where (e);

        // (The four go round, and it took each new one that came past: none was shot down for a minute.  A weakened
        //   one first)
        if (const float cost = std::abs (p.y - robot.pos.y) + (e.obj == robot.shot ? 0.0f : 15.0f) + (e.big ? 5.0f : 40.0f * std::min (e.hp / 3573.0f, 1.0f)); Flat (p, robot.pos) < 200.0f && cost < most)
        {
          best = &e;
          most = cost;
        }
      }

      if (best != nullptr)
      {
        const vec_s at    = where (*best);
        const float ahead = (at.z - robot.pos.z) * fx / d - (at.x - robot.pos.x) * fz / d;           // to the screen's right
        const float keeps = (std::abs (ahead) - 45.0f) * (ahead < 0.0f ? -1.0f : 1.0f);
        const float up    = at.y + (best->big ? 0.0f : 3.4f) - robot.pos.y;

        pad.line (std::abs (keeps) < 5.0f ? 0.0f : std::clamp (keeps / 12.0f, -1.0f, 1.0f), std::abs (up) < 0.3f ? 0.0f : std::clamp (up / 3.0f, -1.0f, 1.0f));

        if (static double told = 0.0; now - told > 10.0 || best->obj != robot.shot)
        {
          told = now;
          Say (std::format ("core, from the side: at {}, {} {} with {} health, {:.0f} m ahead, {:.1f} m up", Text (robot.pos), best->big ? "its middle" : "lamp", Text (at), best->hp, ahead, up));
        }

        robot.shot = best->obj;
      }
    }

    // The fighter form seen from behind (view 1, the Prologue): its guns shoot straight ahead and don't
    //   turn, so it flies to where an enemy on the screen is in front of them, the nearest sideways, and
    //     stays 10 m or more behind it.  (It flew at the enemies instead, past them, and had none in front
    //       of its guns: it fired all the while, and hit what happened to be there)
    if (robot.form == form_e::fighter && robot.view == 1)
    {
      const float fx = std::sin (robot.facing), fz = std::cos (robot.facing);

      const aim_s* best   = nullptr;
      float        lowest = 1e9f, side = 0.0f, ahead = 0.0f;

      for ( const auto& e : robot.enemies )
      {
        const vec_s p  = where (e);
        const float dx = p.x - robot.pos.x, dz = p.z - robot.pos.z;
        const float s_ = dz * fx - dx * fz, a_ = dx * fx + dz * fz; // to its right, ahead

        if (e.hp <= 0 || a_ < 0.0f || a_ > 100.0f || ! SK_FAR_Culling_OnScreen (&p.x, 0.05f))
          continue;

        const float cost = std::abs (s_) + 0.15f * a_ + (a_ < 5.0f ? 10.0f : 0.0f) - (e.obj == robot.shot ? 4.0f : 0.0f);

        if (cost < lowest)
        {
          best   = &e;
          lowest = cost;
          side   = s_;
          ahead  = a_;
        }
      }

      if (best != nullptr)
      {
        robot.shot = best->obj;
        pad.line (std::clamp (side / 3.0f, -1.0f, 1.0f), ahead < 10.0f ? -0.7f : ahead > 40.0f ? 0.7f : 0.0f);
      }
    }

    // In a digital world, on foot: along its platforms, to the markers and zones too.  (Walked to from
    //   here, the marker at the start took A2 back to it each time she got to the bridge: scene 242)
    if (robot.digital && robot.form == form_e::foot && robot.aim.kind != aim_e::enemy && robot.aim.kind != aim_e::person)
      return digital (true);

    // In the Flooded City's rail cannon (state AEh, step 3: aiming): fires, once it is still.  (It points at the
    //   machine by itself, and B would get out again)
    if (int32_t at [2] = { }; runner.unaided && Peek (reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) + obj_state, at) && at [0] == 0xAE)
    {
      static double shot = 0.0, open = 0.0, told = 0.0;

      vec_s       mouth;
      const float gap = KaijuMouth (mouth);

      float side = 0.0f, up = 0.0f;

      if (gap > 0.0f)
        AimError (mouth, side, up);

      if (gap < 25.0f)
        open = 0.0;
      else if (open == 0.0)
        open = now;

      if (now - told > (gap > 10.0f ? 0.25 : 2.0))
      {
        Say (std::format ("the giant's mouth: {:.1f} open at {}, {:.2f} deg off sideways, {:.2f} up; step {}", gap, Text (mouth), side * 57.29578f, up * 57.29578f, at [1]));
        told = now;
      }

      // (The first shot has nothing to wait for: the talk after it opens the mouth)
      if (at [1] == 3 && now - shot > 4.0 && (open != 0.0 || now - shot > 60.0))
      {
        Say ("sits in the rail cannon: fires");
        shot = now;
      }

      if (at [1] == 3 && gap > 0.0f)
        pad.aim (CameraStick (side), CameraStick (up));

      if (now - shot < 0.15)
        pad.buttons |= pad_rb;

      robot.stuck_at = robot.near_since = 0.0;
      robot.best_at  = runner.moved     = now;
      return;
    }

    came_to = 5;

    if (RideTrain (now, pad.x, pad.y, pad.turn, pad.buttons))
      return;

    // On a ladder it did not mean to take: a leap ended there.  Up it then.  (On Engels it hung on one for
    //   half a minute, and looked for ways from there)
    if (int32_t state = 0 ; runner.unaided && robot.climb.begun == 0.0 && Peek (reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) + obj_state, state) && state == 0x3B)
    {
      vec_s head = robot.pos;
      float near_ = 4.0f;

      for ( const auto& l : way.ladders )
      {
        if (const float d = Flat (l.low, robot.pos) ; d < near_ + Flat (l.low, l.top) && robot.pos.y > l.low.y - 2.0f && robot.pos.y < l.top.y + 1.0f)
        {
          near_ = std::min (near_, d);
          head  = l.top;
        }
      }

      // (Or down it, where the leap was to go: the manhole on the way to the Amusement Park.  It went up again,
      //   and leapt into it again)
      //   (Down it just now, and it has hold of it again at its foot: off it)
      //     (A minute: the search for the way on from there took 5 s of the 6 it had, and up it went)
      const bool again = robot.leap.begun == 0.0 && now - robot.down_at < 60.0 && Flat (robot.down_to, robot.pos) < 3.0f && std::abs (robot.down_to.y - robot.pos.y) < 2.0f;

      // (Walked into it at its foot: off it, and round it.  In the crater one stood between the access point and
      //   the transport device, 4 m apart: 27 m up, down, and back on it every 1.2 s)
      const auto foot  = std::find_if (way.ladders.begin (), way.ladders.end (), [&](const ladder_s& l) { return Flat (l.low, robot.pos) < 1.5f && std::abs (l.low.y - robot.pos.y) < 1.5f; });

      // (Up it a moment ago, and the way goes on from below: down it and off.  On a hut in the Resistance Camp it
      //   leapt from the top to the foot, got hold of it there and climbed up again, for minutes)
      const bool came  = now - robot.up_at < 30.0 && Flat (robot.up_low, robot.pos) < 3.5f && robot.pos.y > robot.up_low.y - 2.0f && robot.pos.y < robot.up_top.y + 1.0f;

      const bool into  = foot != way.ladders.end () && (came || (robot.leap.begun == 0.0 && now - robot.landed > 3.0));

      if (into)
      {
        for ( int i = 0 ; i < 4 ; ++i )
          AddWall ({ foot->low, i == 0 ? 1.0f : i == 1 ? -1.0f : 0.0f, i == 2 ? 1.0f : i == 3 ? -1.0f : 0.0f, 6, 0.9f, 0.0f });

        // (Into it once more: with a jump past it then, to the next place of its way that is not beside it.
        //   In Pascal's village it was down and back on it for a minute and a half)
        if (now - std::exchange (robot.into_at, now) < 20.0 && way.state == way_s::found)
        {
          for ( size_t i = way.at ; i < std::min (way.at + 12, way.path.size ()) ; ++i )
          {
            if (const vec_s& p = way.path [i].pos; Flat (p, foot->low) > 1.8f)
            {
              if (std::abs (p.y - robot.pos.y) < 1.5f)
                robot.off_to = p;

              break;
            }
          }
        }
      }

      const bool down  = again || into || came || (robot.leap.begun != 0.0 && robot.leap.to.y < robot.pos.y - 4.0f);

      if (down)
        head = into ? foot->low : again ? robot.down_to : came ? robot.up_low : robot.leap.to;

      Say (std::format ("is on a ladder at {}: {} it, to {}", Text (robot.pos), down ? "down" : "up", Text (head)));

      // (Taken by its top end: another way from there, next time)
      if (! down && std::abs (robot.pos.y - head.y) < 1.5f)
        LearnBad (way.state == way_s::found && way.at < way.path.size () ? way.path [way.at].pos : robot.pos);

      robot.climb      = { robot.pos, head, now, now, 0.0, down };
      robot.leap.begun = 0.0;
      robot.stuck_at   = 0.0;
      way.state        = way_s::none;
    }

    came_to = 6;

    if (const double t = now - robot.out_at; robot.out_at != 0.0)
    {
      if (t < 1.6)
      {
        // (At a ladder's foot on foot: the button takes hold of it again)
        if (! robot.off_walk && (t < 0.1 || (t >= 0.45 && t < 1.2)))
          pad.buttons |= pad_a;

        if (! robot.off_walk || Flat (robot.out_to, robot.pos) > 0.4f)
          Steer (robot.out_to, pad.x, pad.y, pad.turn);
        return;
      }

      robot.off_walk = false;
      robot.out_at   = 0.0;
      robot.landed   = now;
      robot.stuck_at = 0.0;
      way.state      = way_s::none;
    }

    // On a leap: the button, again after 0.4 s and held to glide until the player is above the place, the
    //   stick on it.  Landed: the height stays the same
    if (robot.leap.begun != 0.0)
    {
      auto&        l    = robot.leap;

      if (l.ladder.y != 0.0f)
      {
        // (One of the ladders in Pascal's village takes the player only at a run.  Pushing against its railing from right there
        //   does nothing: back along the walkway first, and past the ladder from there)
        if (l.runs != 0.0 && now - l.runs < 1.6)
        {
          const float d = std::max (Flat (l.ladder, l.back), 0.1f);

          Steer ({ l.ladder.x + (l.ladder.x - l.back.x) / d * 3.0f, l.ladder.y, l.ladder.z + (l.ladder.z - l.back.z) / d * 3.0f }, pad.x, pad.y, pad.turn);
          return;
        }

        if (l.backs != 0.0 && l.runs == 0.0)
        {
          if (Flat (l.back, robot.pos) > 0.5f && now - l.backs < 2.5)
            Steer (l.back, pad.x, pad.y, pad.turn);

          else
            l.runs = now;

          return;
        }

        if (now - l.begun >= 1.4 && l.backs == 0.0 && ! Sole ().empty () && std::abs (robot.pos.y - l.ladder.y) < 1.0f)
        {
          for ( int i = 0 ; i < 72 && l.backs == 0.0 ; ++i )
          {
            const float a = 0.2618f * static_cast <float> (i % 24), r = i < 24 ? 3.8f : i < 48 ? 3.0f : 2.2f;
            const vec_s p = { l.ladder.x + std::sin (a) * r, robot.pos.y, l.ladder.z + std::cos (a) * r };
            const vec_s m = { (p.x + robot.pos.x) * 0.5f, p.y, (p.z + robot.pos.z) * 0.5f };

            const auto floor_at = [&](const vec_s& q) { return Ray ({ q.x, q.y + 0.8f, q.z }, { q.x, q.y - 0.6f, q.z }); };
            const auto free_at  = [&](float up) { return ! Ray ({ robot.pos.x, robot.pos.y + up, robot.pos.z }, { p.x, p.y + up, p.z }); };

            if (floor_at (p) && floor_at (m) && free_at (0.6f) && free_at (1.4f))
            {
              Say (std::format ("the ladder at {} does not take it: runs at it from {}", Text (l.ladder), Text (p)));

              l.back  = p;
              l.backs = now;
            }
          }

          if (l.backs != 0.0)
            return;
        }

        if (now - l.begun < 1.4)
        {
          const float d = std::max (Flat (l.ladder, l.from), 0.1f);

          Steer ({ l.ladder.x + (l.ladder.x - l.from.x) / d, l.ladder.y, l.ladder.z + (l.ladder.z - l.from.z) / d }, pad.x, pad.y, pad.turn);
          return;
        }

        l.ladder.y = 0.0f;
        l.begun    = now;
        l.still    = now;
      }

      // (Still in the air from the leap before: down first.  In the air the button's first press is the second jump already, and
      //   the leap only 1.4 m high.  By the roof with the robot dojo it fell short of the other side twice)
      if (runner.unaided && l.waits >= 0.0)
      {
        int32_t in_air = 0;

        if (l.waits == 0.0)
          l.waits = now;

        if (now - l.waits < 0.8 && Peek (reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) + obj_state, in_air) && (in_air == 5 || in_air == 6 || in_air == 8))
        {
          l.begun = now;
          l.still = now;

          if (Racing ())
            Steer (l.to, pad.x, pad.y, pad.turn);

          return;
        }

        l.waits = -1.0;
      }

      const double t    = now - l.begun;
      const float  left = Flat (l.to, robot.pos);

      if (std::abs (robot.pos.y - l.y) > 0.01f || t < 0.5)
        l.still = now;

      // (In the Pod's hand, and in the dodge after it, it stays as high as it is: that is no landing)
      int32_t air = 0;

      if (l.hurl && Peek (reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()) + obj_state, air) && (air == 0x25 || air == 0x12))
        l.still = now;

      if (l.hurl && air == 0x25 && l.hurled == 0.0)
        l.hurled = now;

      if (l.hurl && air != 0x25 && l.hurled != 0.0 && l.off_hand == 0.0)
        l.off_hand = now;

      l.y            = robot.pos.y;
      robot.leap_top = std::max (robot.leap_top, l.y);

      if (l.y < robot.leap_low)
      {
        robot.leap_low  = l.y;
        robot.leap_deep = robot.pos;
      }

      // (There is there: on a flight of stairs the height went on changing, for 7 s)
      if (now - l.still > 0.15 || t > 9.0 || (t > 1.2 && left < 1.0f && std::abs (robot.pos.y - l.to.y) < 0.8f))
      {
        const bool there = left < 2.5f && std::abs (robot.pos.y - l.to.y) < 1.5f;

        Say (std::format ("{} the leap at {} after {:.1f} s, {:.1f} m from where it meant to, {:.2f} m up at the most", there ? "lands" : "misses", Text (robot.pos), t, left, robot.leap_top - l.from.y));

        // (It never left the ground: the game does not let the player jump right now, as at the start of the
        //   prologue factory's first area.  Again then, up to five times)
        const bool jumped = robot.leap_top > l.from.y + 0.3f;

        if (! there && ((! jumped && ++robot.grounded < 5) || l.over))
          way.state = way_s::none;

        else if (! there)
        {
          // (Down a hole, where the game takes a fifth of the health and puts the player back up: never
          //   that deep again.  Not where it only came down on something in between: on the prologue factory's
          //     last stairs, the marker below them was then too deep, and it ran up and down for minutes.
          //     Nor where it never got off the edge, held by a railing.  Nor where it
          //       came down well short of the place)
          if (l.to.y < l.from.y - 6.0f && robot.leap_low < l.from.y - 5.0f && robot.pos.y > l.from.y - 3.0f && Flat (robot.leap_deep, l.to) < 3.5f && ! AtSea (l.to))
            ground.abyss = std::max (ground.abyss, l.to.y + 3.0f);

          // (Down a ladder that does not take the player from above, for the third time: by another one.  One of those in Pascal's
          //   village stands 0.9 m outside the railing no ray meets)
          if (! Sole ().empty ())
          {
            const auto o = std::find_if (way.ladders.begin (), way.ladders.end (), [&](const ladder_s& a)
              { return Flat (a.top, l.from) < 3.0f && std::abs (a.top.y - l.from.y) < 2.5f && Flat (a.low, l.to) < 2.5f && std::abs (a.low.y - l.to.y) < 2.5f; });

            if (o != way.ladders.end () && Flat (l.from, robot.pos) < 2.0f && std::abs (l.from.y - robot.pos.y) < 1.0f)
            {
              const auto same = [&](const auto& a) { return Flat (a.first, o->low) < 1.5f && std::abs (a.first.y - o->low.y) < 2.0f; };

              std::erase_if (robot.ladders_shut, [&](const auto& a) { return now - a.second > 120.0; });
              robot.ladders_shut.push_back ({ o->low, now });

              if (std::count_if (robot.ladders_shut.begin (), robot.ladders_shut.end (), same) >= 3)
              {
                Say (std::format ("the ladder at {} does not take it from above: by another one", Text (o->top)));

                std::erase_if (robot.ladders_shut, same);
                robot.ladders_off.push_back ({ o->low, now + 600.0 });
              }
            }
          }

          robot.grounded = 0;
          LearnBad    (l.to);
          LearnMissed (l.from, l.to);
          way.state = way_s::none;
        }

        else
        {
          robot.grounded = 0;

          // (The same one for the third time in a minute and a half: it goes in circles.  On the rope bridge
          //   to Pascal's village: north along it and back over it in a leap, again and again)
          if (runner.unaided && ! robot.dashes && ! l.over)
          {
            const auto same = [&](const auto& o) { return Flat (o.from, l.from) < 2.0f && Flat (o.to, l.to) < 2.0f; };

            std::erase_if (robot.leapt, [&](const auto& o) { return now - o.at > 90.0; });
            robot.leapt.push_back ({ l.from, l.to, now });

            if (std::count_if (robot.leapt.begin (), robot.leapt.end (), same) >= 3)
            {
              Say ("the third time over there: another way");

              way.missed.push_back ({ l.from, l.to });
              way.missed.push_back ({ l.from, l.to });
              std::erase_if (robot.leapt, same);
            }
          }
        }

        l.begun        = 0.0;
        robot.landed   = now;
        robot.stuck_at = 0.0;
      }

      else
      {
        // (As a leap up to its top.  Then the fire button and the jump together, a dodge once the Pod has let go, and
        //   the glide)
        if (l.hurl)
        {
          Steer (l.to, pad.x, pad.y, pad.turn);

          if (l.hurled == 0.0)
            pad.buttons |= t < 0.1 || (t >= 0.4 && t < 0.72) ? pad_a : t >= 0.78 && t < 0.95 ? pad_a | pad_rb : t >= 1.05 && (left > 0.8f || robot.pos.y < l.to.y) ? pad_a : 0u;

          else if (l.off_hand != 0.0 && now - l.off_hand < 0.1 && left > 4.0f)
            pad.buttons |= pad_rt;

          else if (l.off_hand != 0.0 && now - l.off_hand > 0.28 && (left > 0.8f || robot.pos.y < l.to.y))
            pad.buttons |= pad_a;

          if (left < 1.5f)
          {
            pad.x *= 0.5f;
            pad.y *= 0.5f;
          }

          return;
        }

        // (On the spot up as high as it gets, then the dodge towards the place)
        if (l.dash)
        {
          if (l.dashed == 0.0 && ((t > 0.8 && robot.pos.y < robot.leap_top - 0.01f) || t > 1.25))
            l.dashed = now;

          if (l.dashed == 0.0 && (t < 0.5 || t >= 0.56))
            pad.buttons |= pad_a;

          const float d = std::max (Flat (l.to, l.from), 0.1f);

          if (l.dashed == 0.0 && l.off > 0.0f && ((robot.pos.x - l.from.x) * (l.to.x - l.from.x) + (robot.pos.z - l.from.z) * (l.to.z - l.from.z)) / d < l.off - 0.2f)
            Steer (l.to, pad.x, pad.y, pad.turn);

          if (l.dashed != 0.0)
          {

            if (now - l.dashed < 0.5 || left > 1.0f)
              Steer ({ l.to.x + (l.to.x - l.from.x) / d * 3.0f, l.to.y, l.to.z + (l.to.z - l.from.z) / d * 3.0f }, pad.x, pad.y, pad.turn);

            if (now - l.dashed < 0.1)
              pad.buttons |= pad_rt;
          }

          return;
        }

        const bool high = l.to.y - l.from.y > 1.2f || Flat (l.to, l.from) > 3.0f, highest = l.to.y - l.from.y > 3.6f;

        // (As high as it gets: held the first time too, and up beside the place before it goes over it)
        //   (A few centimetres below the place's height it has landed.  The button once more was another jump then: in the race
        //     0.7 s, and the throw by the Pod after it began in the air and fell short)
        if (t < (highest ? 0.45 : 0.1) || (high && t >= (highest ? 0.5 : 0.4) && (t < 0.5 || left > 0.8f || robot.pos.y < l.to.y - (Racing () && t > 0.7 ? 0.35f : 0.0f))))
          pad.buttons |= pad_a;

        if (left > 0.25f && ! (l.steep && ! highest && t < 1.3 && robot.pos.y < l.to.y - 0.1f) && ! (highest && t < 0.45))
          Steer (l.to, pad.x, pad.y, pad.turn);

        const float push = highest ? (t < 1.15 ? 0.42f : 1.0f) : left > 1.2f ? 1.0f : 0.5f;

        pad.x *= push;
        pad.y *= push;

        runner.moved = runner.unaided ? runner.moved : now;
        return;
      }
    }

    // On a ladder, or on its way there: at it, with a jump after a while, then up
    if (robot.climb.begun != 0.0)
    {
      auto&     c     = robot.climb;
      int32_t   state = 0;
      const auto me   = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
      const bool on   = me != 0 && Peek (me + obj_state, state) && state == 0x3B;

      if (on && c.on == 0.0)
        c.on = now;

      if (on)
        c.off = 0.0;
      else if (c.on != 0.0 && c.off == 0.0)
        c.off = now;

      if (c.on == 0.0 ? now - c.begun > 6.0 : (c.off != 0.0 && now - c.off > 0.3) || now - c.on > (c.down ? 90.0 : 40.0))
      {
        const bool there = c.on != 0.0 && std::abs (robot.pos.y - c.head.y) < 2.5f;

        Say (std::format ("{} at {} after {:.1f} s", there ? (c.down ? "is down the ladder" : "is up the ladder") : c.on == 0.0 ? "does not get on the ladder" : "came off the ladder", Text (robot.pos), now - c.begun));

        if (there && ! c.down)
          robot.ladder_up = now;

        if (! there)
        {
          if (! Ill ())
            LearnBad (c.head);

          // (Not once on it, for the third time in two minutes: without it for a while.  One in the abandoned factory
          //   is behind a fence, half a metre from where it stood, and each way from there began with it)
          if (c.on == 0.0 && ! c.down)
          {
            const auto l = std::find_if (way.ladders.begin (), way.ladders.end (), [&](const ladder_s& o)
              { return Flat (o.low, robot.pos) < 2.5f && std::abs (robot.pos.y - o.low.y) < 3.5f; });

            if (l != way.ladders.end ())
            {
              const auto same = [&](const auto& o) { return Flat (o.first, l->low) < 0.5f && std::abs (o.first.y - l->low.y) < 1.0f; };

              std::erase_if (robot.ladders_shut, [&](const auto& a) { return now - a.second > 120.0; });
              robot.ladders_shut.push_back ({ l->low, now });

              if (std::count_if (robot.ladders_shut.begin (), robot.ladders_shut.end (), same) >= 3)
              {
                Say (std::format ("leaves the ladder at {} alone for ten minutes: it did not get on it three times", Text (l->low)));

                std::erase_if (robot.ladders_shut, same);
                robot.ladders_off.push_back ({ l->low, now + 600.0 });
              }
            }
          }

          way.state = way_s::none;
        }

        // (Up: past the step that was the ladder.  Looked at as one on foot there was none, and it looked for
        //   a way anew, from the top, where another led down again.  Pascal's village, for four minutes)
        else if (! c.down && way.state == way_s::found && way.at + 1 < way.path.size () && Flat (way.path [way.at].pos, c.head) < 0.5f)
          way.at++;

        // (The same one for the fifth time in two and a half minutes: without it for a while.  In Pascal's
        //   village each way it found from the top began with the ladder down, and each from below with it up)
        if (there && runner.unaided)
        {
          const auto l = std::find_if (way.ladders.begin (), way.ladders.end (), [&](const ladder_s& o)
            { return std::min (Flat (o.low, robot.pos), Flat (o.top, robot.pos)) < 2.5f && robot.pos.y > o.low.y - 2.0f && robot.pos.y < o.top.y + 2.0f; });

          std::erase_if (robot.ladders_used, [&](const auto& o) { return now - o.second > 150.0; });

          if (l != way.ladders.end ())
          {
            robot.ladders_used.push_back ({ l->low, now });

            if (! c.down)
            {
              robot.up_at  = now;
              robot.up_low = l->low;
              robot.up_top = l->top;
            }

            const auto same = [&](const auto& o) { return Flat (o.first, l->low) < 1.5f && std::abs (o.first.y - l->low.y) < 2.0f; };

            if (std::count_if (robot.ladders_used.begin (), robot.ladders_used.end (), same) >= 5)
            {
              Say (std::format ("up and down the ladder at {} five times: without it for a while", Text (l->low)));

              std::erase_if (robot.ladders_used, same);
              robot.ladders_off.push_back ({ l->low, now + 240.0 });
              way.state = way_s::none;
            }
          }
        }

        if (there && c.down)
        {
          robot.down_at = now;
          robot.down_to = c.head;

          // (A way looked for on the ladder began at its top: up again)
          way.state     = way_s::none;

          // (Off it and on it again, for the third time in half a minute: the way on leads right past its foot.  Four
          //   metres away from it then, with a jump.  At the same ladder in Pascal's village it was 40 times on it)
          if (runner.unaided && robot.off_to.x == 0.0f)
          {
            std::erase_if (robot.downs, [&](double at) { return now - at > 30.0; });
            robot.downs.push_back (now);

            if (robot.downs.size () >= 3)
            {
              const vec_s& foot = c.head;
              const float  d    = Flat (foot, robot.pos), from = d > 0.2f ? std::atan2 (robot.pos.x - foot.x, robot.pos.z - foot.z) : 0.0f;

              //   (Less where the ground is no wider: the platform under the hut in that village)
              for ( int i = 0 ; i < 24 ; ++i )
              {
                const float a = from + 0.785f * static_cast <float> ((i % 8 + 1) / 2) * (i % 2 == 1 ? 1.0f : -1.0f), r = i < 8 ? 4.0f : i < 16 ? 3.0f : 2.2f;
                const vec_s p = { robot.pos.x + std::sin (a) * r, robot.pos.y, robot.pos.z + std::cos (a) * r };

                //   (By the ground alone: what it learned there, "walls" on all four sides of the foot, shuts every way out.  Not
                //     past the foot again)
                const float dx = (p.x - robot.pos.x) / r, dz = (p.z - robot.pos.z) / r, t = std::clamp ((foot.x - robot.pos.x) * dx + (foot.z - robot.pos.z) * dz, 0.0f, r);
                const bool  clear = ! Ray ({ robot.pos.x, robot.pos.y + 0.8f, robot.pos.z }, { p.x + dx * 0.3f, p.y + 0.8f, p.z + dz * 0.3f }) &&
                                    ! Ray ({ robot.pos.x, robot.pos.y + 1.6f, robot.pos.z }, { p.x + dx * 0.3f, p.y + 1.6f, p.z + dz * 0.3f }) &&
                                      Ray ({ p.x, p.y + 0.8f, p.z }, { p.x, p.y - 0.8f, p.z }) && Ray ({ (p.x + robot.pos.x) * 0.5f, p.y + 0.8f, (p.z + robot.pos.z) * 0.5f }, { (p.x + robot.pos.x) * 0.5f, p.y - 0.8f, (p.z + robot.pos.z) * 0.5f }) &&
                                        (t < 0.05f || std::hypot (robot.pos.x + dx * t - foot.x, robot.pos.z + dz * t - foot.z) > 0.7f);

                if (clear)
                {
                  Say (std::format ("gets away from the ladder at {}, to {}", Text (foot), Text (p)));

                  robot.off_to   = p;
                  robot.off_walk = true;
                  robot.downs.clear ();
                  break;
                }
              }
            }
          }

          if (robot.off_to.x != 0.0f)
          {
            robot.out_at = now;
            robot.out_to = std::exchange (robot.off_to, vec_s { });
          }
        }

        c.begun        = 0.0;
        robot.stuck_at = 0.0;
        runner.moved   = now;
      }

      else
      {
        pad.x = pad.y = pad.turn = 0.0f;

        if (c.on == 0.0)
        {
          Steer (c.low, pad.x, pad.y, pad.turn);

          if (now - c.begun > 1.5)
            tap (pad_a, 1.2);
        }

        // (Not once it climbs over the top, step 9: pushed on, it got right back on the ladder, down and up
        //   again, for 40 s each time on Engels)
        else if (int32_t step = 0 ; on && Peek (me + obj_state + 4, step) && step != 9)
          pad.y = c.down ? -1.0f : 1.0f;

        robot.best_at = now;
        return;
      }
    }

    came_to = 7;

    if (runner.unaided && runner.dodges)
      pad.evades = now;

    if (robot.aim.kind == aim_e::none)
      return;

    // (Slowly on against the wind, nothing is in the way.  Not for ever: it may be the wrong way)
    if (static double blown = 0.0 ; ! InStorm ())
      blown = 0.0;

    else
    {
      if (blown == 0.0)
        blown = now;

      if (now - blown < 90.0)
      {
        robot.stuck_at = 0.0;
        robot.best_at  = runner.moved = now;
      }
    }

    // (Before the start of a race the game holds it for 20 s: something in the way, it took that for)
    if (Racing () && now - robot.racer_at < 1.0 && robot.raced < 1.0f && now - robot.racer_on < 40.0)
    {
      robot.stuck_at = 0.0;
      robot.best_at  = runner.moved = now;
      return;
    }

    const bool  enemy = robot.aim.kind == aim_e::enemy;
    const bool  zone  = robot.aim.kind == aim_e::zone;
    float       dist  = InZone (robot.aim, robot.pos) && runner.unaided ? 0.0f : Flat (robot.aim.pos, robot.pos);
    const bool  quest = robot.aim.kind == aim_e::quest;
    const bool  weak  = quest && (robot.aim.id & 0xFFFFFF00) == weak_at;
    const float reach = weak ? (robot.aim.type == 0xF2016 ? 2.2f : robot.aim.type == 0x2B006 ? 0.6f : 6.5f) : quest && ((robot.aim.id & 0xFFFFFF00) == access_at || (robot.aim.id & 0xFFFFFF00) == mail_at || (robot.aim.id & 0xFFFFFF00) == unit_at || ((robot.aim.id & 0xFFFFFF00) == guide_at && Asked (0x410))) ? 0.7f : robot.aim.kind == aim_e::goal && robot.aim.id == leave_at && ! ring.on ? 0.7f : (robot.item != 0 && robot.aim.id == robot.item && robot.aim.type != chest_id) || (robot.aim.kind == aim_e::zone && ((robot.aim.id >> 24) == 0xE6 || (robot.aim.id >> 24) == 0xE7)) ? 0.5f : robot.close ? 6.0f : enemy ? 2.5f : robot.aim.kind == aim_e::person ? 1.8f : quest && robot.errand.person && robot.errand.spot > 0 ? 0.4f : 1.2f;

    // (To the far side of the machine that is to be hacked for q250: straight there, over the last metres)
    const bool fooled = weak && robot.aim.type == 0x2B006;

    if (fooled && dist > reach && dist < 5.0f && std::abs (robot.pos.y - robot.aim.pos.y) < 1.5f)
    {
      robot.stuck_at   = 0.0;
      robot.near_since = 0.0;
      came_to          = 8;

      Steer (robot.aim.pos, pad.x, pad.y, pad.turn);
      return;
    }

    // 15 m nearer to the marker than ever: something happens.  (A marker 450 m off in the housing complex:
    //   the quiet time ended the run while the robot still got nearer, 66 m from it)
    if (robot.aim.kind == aim_e::goal)
    {
      const float d = std::hypot (robot.aim.pos.x - robot.pos.x, robot.aim.pos.y - robot.pos.y, robot.aim.pos.z - robot.pos.z);

      // (A cutscene, a talk or a menu in between: that time does not count.  In the forest castle a scene of 85 s with
      //   9S passed while it was on its way, it called itself stuck in its first moment back in control, and went from
      //     one zone below to the next for ten minutes instead)
      if (const double gone = now - robot.goal_at; robot.goal_at > 0.0 && gone > 2.0)
      {
        robot.best_at   = std::min (now, robot.best_at   + gone);
        robot.nearer_at = std::min (now, robot.nearer_at + gone);
      }

      robot.goal_at = now;

      if (robot.best_id != robot.aim.id)
      {
        robot.best_id   = robot.aim.id;
        robot.best_dist = d;
      }

      else if (d < robot.best_dist - 15.0f)
      {
        robot.best_dist = d;
        runner.moved    = now;
      }

      // No metre nearer in 40 s, and not there: stuck, whatever the way says.  (Under Pascal's upper
      //   floor, 4.4 m below the marker and 2.2 m off, each search found a whole way up, the climb failed
      //     and another search began; on its way each time, the robot never counted as stuck, for 94 s)
      if (d < robot.best_near - 1.0f)
      {
        robot.best_near = d;
        robot.best_at   = now;
        robot.nearer_at = now;
      }

      // (Unaided, step by step along its way counts too: from the rope bridge to Pascal's village the way
      //   back leads away from the marker for 100 m first.  Not for longer than two minutes and a half)
      else if (runner.unaided && way.state == way_s::found && way.at > robot.way_at && now - robot.nearer_at < 150.0)
        robot.best_at = now;

      if (way.state == way_s::found)
        robot.way_at = way.at;

      //   (Once it has looked for what opens the way and is to be put there, 10 s: Pascal's upper floor
      //     again, back for the marker 18 s before the quiet time ran out)
      if (const double wait = robot.put == robot.aim.id && ! runner.unaided ? 10.0 : 40.0;
                 now - robot.best_at > wait && ! (dist <= reach && std::abs (robot.pos.y - robot.aim.pos.y) < 3.0f))
      {
        robot.best_at = robot.nearer_at = now;

        Say (std::format ("got no nearer to the marker in {:.0f} s, {:.1f} m from it", wait, d));
        Stuck (now, dist);
        return;
      }
    }

    // Round the Bunker's ring (the other side of it is above the player: "there" by the world's places),
    //   and by its lifts to another level
    vec_s     toward  = robot.aim.pos;
    const int lift    = enemy ? 0 : Lift (now, toward, dist);
    ring_e    ringway = enemy || lift != 0 ? ring_e::none : RingWay (toward, dist);

    if (lift == 3)
    {
      robot.stuck_at = 0.0;
      return;
    }

    if (lift != 0)
    {
      robot.best_at = now;
      ringway       = lift == 2 ? ring_e::out : ring_e::along;
    }

    came_to = 8;

    if (! enemy && ! robot.aimed.unit && robot.aimed.obj != 0)
      AimedSay ();

    Steer (toward, pad.x, pad.y, pad.turn);

    // An enemy: straight at it while nothing is in between; by the path search, as to a marker, when a
    //   wall is (a ray from the eyes to it ends short), or going straight got stuck twice.  No way there:
    //     another one for 20 s.  (It ran into a wall while the Pod shot through a window, as long as the
    //       Pod's hits kept the fight going; and into the arena's walls on its way to a boss it watches.)
    //   True: it walks around
    const auto around = [&](void) -> bool
    {
      const uintptr_t obj = robot.aim.obj;

      // (On the machines' tower's moving lift there is nothing to walk around, and the places of a way are far below a second
      //   later: it leapt at them, and landed 70 m from where it meant to)
      if (runner.unaided && runner.place.starts_with ("300_"))
        return false;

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

      const aim_s fought = robot.aim;
      const vec_s at     = robot.aim.pos;
      vec_s       next   = at;
      bool        jump   = false;

      if (! Walk (now, at, dist, next, jump))
      {
        pad.x = pad.y = 0.0f;

        // (The one at the top of the tower in the Amusement Park, amid the arms it turns: from as far as the Pod and the hacking reach)
        if (vec_s from; robot.aim.kind == aim_e::none && runner.unaided && robot.form == form_e::foot && fought.obj == obj && fought.type == ringed_id && PerchPlace (at, from, 13.0f))
        {
          robot.skip.erase (obj);
          robot.perch     = obj;
          robot.stand_for = 0;
          robot.aim       = fought;
          robot.around    = 0;
          robot.bumped    = 0;
          robot.sight_at  = now + 4.0;
        }

        // (Not one that is after the player, and strong: A2 in the king's chamber stood where nobody walks for
        //   a moment, and for 20 s the robot turned its back on her.  On where it is, and in sight, for a while)
        else if ( robot.aim.kind == aim_e::none && runner.unaided && fought.most > 5000 && fought.obj == obj && Flat (at, robot.pos) < 30.0f &&
             std::abs (at.y - robot.pos.y) < 6.0f )
        {
          robot.aim      = fought;
          robot.around   = 0;
          robot.bumped   = 0;                // (Else it looks for a way again at once: 14 times a second, 41 ms each,
          robot.sight_at = now + 4.0;        //   with the opera's boss behind the edge of its stage)
        }

        // (On a ledge above: the Pod from below, from where it sees it.  In the tower in the Amusement Park four stood 8 m up)
        else if (vec_s from; robot.aim.kind == aim_e::none && runner.unaided && robot.form == form_e::foot && fought.obj == obj && robot.perch != obj && ! fought.hack &&
                               at.y - robot.pos.y > 4.0f && at.y - robot.pos.y < 16.0f && PerchPlace (at, from))
        {
          robot.skip.erase (obj);
          robot.perch     = obj;
          robot.stand_for = 0;
          robot.aim       = fought;
          robot.around    = 0;
          robot.bumped    = 0;
        }

        // (The path search found none and let go of it)
        else if (robot.aim.kind == aim_e::none)
        {
          robot.skip [obj] = now + 20.0;
          robot.around     = 0;

          Say (std::format ("finds no way to the enemy at {}: another for 20 s", Text (at)));

          if (fought.hack && robot.goals.size () > 1)
          {
            robot.skip [obj] = now + 600.0;

            for ( const auto& g : robot.goals )
              if (Flat (g.pos, at) < 20.0f)
                robot.tried [{ aim_e::goal, g.id }] = now + 600.0;

            Say (std::format ("leaves the one to be hacked at {} for later: there are {} more markers", Text (at), robot.goals.size () - 1));
          }
        }

        return true;
      }

      Steer (next, pad.x, pad.y, pad.turn);

      if (robot.gently)
      {
        pad.x *= 0.5f;
        pad.y *= 0.5f;
      }

      if (jump)
        tap (pad_a, 0.45);

      return true;
    };

    // Away from the enemy and around it, the camera on it: straight away, it ran into walls.  A wall within
    //   3 m that way (a ray at chest height): only around it, then the other way round, then it stays
    const auto back_off = [&](void)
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
    };

    if (enemy && boss.on && robot.aim.type == boss.id && ! Hurts (now))
    {
      // Close by for eight seconds, then out of its arms' reach
      const bool far_off = static_cast <int> (boss.spell / 8.0) % 2 == 1;

      if (far_off ? dist > 13.0f : dist < 4.0f)
        pad.x = pad.y = 0.0f;

      else if (far_off)
        back_off ();

      // To it, around a wall in between
      else
        around ();

      robot.stuck_at = 0.0;
      robot.fight_at = runner.moved = now;
      return;
    }

    bool stays = false, waits = false;

    // Where the story wants all of them down: to one on the deck below by the way there, as to a marker; and one that
    //   flies around is shot at from somewhere about as high
    const bool perched = enemy && robot.perch == robot.aim.obj && (robot.aim.type == ringed_id || robot.aim.pos.y - robot.pos.y > 4.0f);

    if (enemy && runner.unaided && robot.form == form_e::foot && (perched || Clears (robot.aim.pos)))
    {
      const float down = robot.pos.y - robot.aim.pos.y;
      const bool  air  = perched || ! Ray ({ robot.aim.pos.x, robot.aim.pos.y + 0.5f, robot.aim.pos.z }, { robot.aim.pos.x, robot.aim.pos.y - 3.0f, robot.aim.pos.z });

      if (! air && down > 5.0f)
      {
        robot.around   = robot.aim.obj;
        robot.bumped   = 0;
        robot.sight_at = robot.fight_at = robot.fight_since = now;

        if (around ())
          return;
      }

      if (air && (robot.stand_for != robot.aim.id || now - robot.stand_at > 60.0))
      {
        robot.stand_for = robot.aim.id;
        robot.stand_at  = now;
        robot.stands    = perched ? PerchPlace (robot.aim.pos, robot.stand, robot.aim.type == ringed_id ? 13.0f : 1.5f) : StandPlace (robot.stand);     // (its arms are walls to a ray)

        if (robot.stands)
          Say (std::format ("the enemy at {} {}: shoots at it from {}, {:.0f} m from here", Text (robot.aim.pos), ! perched ? "flies around" : robot.aim.type == ringed_id ? "has its arms around it" : "is on a ledge",
                              Text (robot.stand), Flat (robot.stand, robot.pos)));

        else if (perched)
          robot.perch = 0;
      }

      if (air && robot.stands)
      {
        waits = Flat (robot.stand, robot.pos) < 2.5f && std::abs (robot.stand.y - robot.pos.y) < 3.0f;

        if (! waits)
          robot.stood = now;

        // (One round it flies takes some 25 s.  In a view from the side the Pod hits it in passing only)
        else if (now - std::max (robot.fight_at, robot.stood) > 18.0)
        {
          Say (std::format ("does not hit it from {}: from somewhere else", Text (robot.stand)));

          robot.no_stands.push_back (robot.stand);
          robot.stand_for = 0;
          robot.fight_at  = now;
          waits           = false;
        }

        // (Does not get there: 3 m short of one it walked against something for three minutes, on the third floor of the tower in the
        //   Amusement Park, and the run was over)
        if (! waits && robot.stand_for != 0 && now - robot.stand_at > 15.0 + 0.3 * Flat (robot.stand, robot.pos) && Flat (robot.stand, robot.pos) < 40.0f)
        {
          Say (std::format ("does not get to {}, {:.0f} m from here: shoots at it from somewhere else", Text (robot.stand), Flat (robot.stand, robot.pos)));

          robot.no_stands.push_back (robot.stand);
          robot.stand_for = 0;
        }

        if (! waits && robot.stand_for != 0 && now >= robot.side_until)
        {
          vec_s next = robot.stand;
          bool  jump = false;

          if (Walk (now, robot.stand, Flat (robot.stand, robot.pos), next, jump))
          {
            robot.sight_at = robot.fight_at = robot.fight_since = now;

            Steer (next, pad.x, pad.y, pad.turn);

            if (robot.gently)
            {
              pad.x *= 0.5f;
              pad.y *= 0.5f;
            }

            if (jump)
              tap (pad_a, 0.45);

            return;
          }

          pad.x = pad.y = 0.0f;

          // (It let go of the enemy: no way there.  From somewhere else then)
          if (robot.aim.kind != aim_e::enemy)
          {
            robot.no_stands.push_back (robot.stand);
            robot.stand_for = 0;
          }

          return;
        }
      }
    }

    if (enemy)
    {
      // One that hangs, floats or stands high above: only the Pod gets there, from 8 to 20 m off, and
      //   the blade doesn't.  (The robot went right under it, where the Pod has a balcony in its way)
      const vec_s at   = AimPoint (robot.aim);
      //   (Nor at the small machines that blow up as they are struck.  The Pod, from away)
      const bool  ball = runner.unaided && robot.aim.type == 0x28801; // (4 m thick)
      const bool  beams = ball && dist < 11.0f && robot.form == form_e::foot && BeamsNext (now, robot.aim.id);
      const bool  high = robot.form == form_e::foot && ((at.y - robot.pos.y > 4.0f && std::abs (robot.aim.pos.y - robot.pos.y) > (ball ? 8.0f : 3.0f) && ! robot.aim.big) || (runner.unaided && Bursts (robot.aim.type)));

      // A boss whose own place is far below or above, or one fought in the flight unit in the open: no one
      //   walks there.  From where it is, moving aside, while the Pod or the unit's guns shoot
      vec_s own = robot.aim.pos;
      Peek (robot.aim.obj + obj_pos, own);

      const float off    = Flat (at, robot.pos);
      const bool  bridge = robot.aim.type == bridge_id;
      const bool  huge   = runner.unaided && robot.form == form_e::foot && ! robot.riding && SK_FAR_EntityRate_IsBoss (robot.aim.type) && std::abs (own.y - robot.pos.y) > 10.0f &&
                             off < 60.0f; // (From further off it may just be further down: at the camp's exit it stood still 108 m from one)
      //   ... but at its arm, when that is down where the blade gets at it (Marx' saw, stuck in the floor:
      //     where it struck last, and it has not moved for half a second)
      vec_s       struck = at;
      const float moved  = std::hypot (at.x - robot.arm_at.x, at.y - robot.arm_at.y, at.z - robot.arm_at.z);

      if (moved > 0.5f)
      {
        robot.arm_at    = at;
        robot.arm_since = now;
      }

      const double struck_ago = huge ? SK_FAR_RobotDodge_Blade (robot.aim.id, &struck.x) : -1.0;

      if (struck_ago < 0.0 || struck_ago > 15.0 || Flat (struck, at) > 25.0f || struck.y - robot.pos.y > 9.0f)
        struck = at;

      const bool  arm    = huge && now - robot.arm_since > 0.5 && struck_ago > 0.1 && Flat (struck, robot.pos) < 60.0f && (Flat (struck, at) > 0.1f || at.y - robot.pos.y < 5.0f);
      const bool  aloof  = robot.riding || bridge || (huge && ! arm);

      if (huge && now - robot.huge_said > 3.0)
      {
        robot.huge_said = now;
        Say (std::format ("a huge one: to be hit at {}, {:.0f} m away, {:.1f} m up; struck at {} {:.1f} s ago{}; health {}", Text (at), off, at.y - robot.pos.y, Text (struck), struck_ago, arm ? ", stands still: to it" : "", robot.aim.hp));
      }

      // In the flight unit at Engels: up to him, and at him with the blade (in his last quarters with his own
      //   arm, that 9S gives the player: the guns alone took ten minutes)
      const bool  reaps  = runner.unaided && robot.riding && SK_FAR_EntityRate_IsBoss (robot.aim.type);

      if (reaps && now - robot.huge_said > 3.0)
      {
        robot.huge_said = now;
        Say (std::format ("at it in the flight unit: {:.0f} m off, {:.0f} m up, its health {}", off, at.y - robot.pos.y, robot.aim.hp));
      }

      // The blade within reach
      //   (No nearer than some 52 m to Engels' middle: the game stops the flight unit there)
      if (reaps ? off < 64.0f : arm ? Flat (struck, robot.pos) < 9.0f : aloof ? off < 12.0f || (! robot.riding && std::fmod (now, 6.0) < 1.5) : dist < (robot.aim.big ? 40.0f : ball ? 9.0f : 6.0f) && ! high && ! beams)
        //   (Above it: down on it with the heavy blow.  The blow after a dodge takes 2B 4 m up, and up there it swung at nothing
        //     until it was down again)
        tap (runner.unaided && robot.form == form_e::foot && ! robot.aim.big && ! robot.riding && robot.pos.y - robot.aim.pos.y > 2.0f ? 0x8000u : pad_x, 0.22);

      // The flight unit's mobile form aims above; the fighter form as it was
      if (robot.form == form_e::fighter)
        pad.buttons |= pad_lt;

      else if (robot.form == form_e::foot)
      {
        // The lock-on (LT) takes hold on a press and lets go when its enemy dies or gets out of reach:
        //   held while it holds, else pressed again four times a second.  (Held all the time, it locked
        //     on once in a fight: 1.2 s of 22)  Locked on, the game keeps the camera on its enemy ...
        uint32_t locked = LockedOn ();

        // (On someone else, whom it does not fight: let go, and once more with the camera on the right one.  In the City
        //   Ruins it had hold of the child it was to bring home, for a minute, while seven machines beat that)
        if (locked == 0 || locked == robot.aim.id || Sole ().empty ())
          robot.lock_wrong = 0.0;
        else if (robot.lock_wrong == 0.0)
          robot.lock_wrong = now;
        else if (now - robot.lock_wrong > 0.8)
        {
          robot.lock_free  = now;
          robot.lock_wrong = 0.0;
        }

        bool lets_go = now - robot.lock_free < 0.3;

        if (! lets_go && now - robot.lock_free < 1.6 && locked == 0)
        {
          float side = 0.0f, up = 0.0f;
          AimError (at, side, up);
          lets_go = std::abs (side) > 0.2f;
        }

        if (lets_go)
          locked = 0;

        if (locked == 0 && ! lets_go && now - robot.lock_tap >= 0.25)
          robot.lock_tap = now;

        if (! lets_go && (locked != 0 || now - robot.lock_tap < 0.1))
          pad.buttons |= pad_lt;

        // ... else the camera turns to it from where it is, sideways and up or down.  (It turned only
        //   sideways, toward where the enemy is from 2B, and stopped some 8 degrees short)
        const pod_e view = pod_view;

        float side = 0.0f, up = 0.0f, stick_x = 0.0f, stick_y = 0.0f;

        AimError (at, side, up);

        if (locked == 0 && view == pod_e::camera)
        {
          stick_x = CameraStick (side);
          stick_y = CameraStick (up);
        }

        // In the 2D views the right stick points the Pod at it instead.  (The robot still turned the camera
        //   there: in the opera boss's fight, seen from above, and in the Forest Castle's throne room, seen
        //     from the side, most shots went 60 to 90 degrees past the enemies, and it only hit those that
        //       it stood in front of)
        const bool stick = locked == 0 && view != pod_e::camera && PodStick (view, stick_x, stick_y);

        pad.aim (stick_x, stick_y);

        // The Pod fires at whatever enemy it has in front of it, not only at the one the robot goes for.
        //   (It fired all the while, at nothing too)
        if (PodFires (view, locked, stick))
        {
          pad.buttons |= pad_rb;

          // (The Pod's program too, at what is tough: the game leaves the button alone while the Pod gets ready again)
          if (runner.unaided && locked != 0 && robot.aim.hp > 3000 && dist < 40.0f && ! AsMachine ())
          {
            if (now - robot.program_at > 3.0)
              robot.program_at = now;

            if (now - robot.program_at < 0.12)
              pad.buttons |= 0x0100u;
          }
        }

        if (dist < 40.0f)
        {
          auto& a = robot.aimed;

          if (a.obj != robot.aim.obj)
          {
            AimedSay ();
            a.obj = robot.aim.obj;
          }

          a.pos     = at;
          a.frames += 1;
          a.on_it  += locked != 0 && locked == robot.aim.id ? 1 : 0;
          a.other  += locked != 0 && locked != robot.aim.id ? 1 : 0;
          a.fixed  += locked == 0 && view != pod_e::camera ? 1 : 0;
          a.side   += locked == 0 && view == pod_e::camera ? std::abs (side) : 0.0f;
          a.up     += locked == 0 && view == pod_e::camera ? std::abs (up)   : 0.0f;
        }
      }

      // The flight unit's mobile form shoots all around: 21 to 31 m off, circling.  (It flew up to 2.5 m
      //   from each enemy, and their shots hit it as they left the muzzle.  From 14 m the fast ones of the
      //     third stage's last machine, 30 m a second, took half of its health each)
      if (runner.unaided && robot.form == form_e::mobile)
      {
        const float in = off > 31.0f ? 1.0f : off < 21.0f ? -1.0f : 0.0f, side = in == 0.0f ? 0.8f : 0.5f;

        if (now - robot.swerved > 2.5)
        {
          robot.swerve  = -robot.swerve;
          robot.swerved = now;
        }

        float sx = 0.0f, sy = 0.0f, turn = 0.0f;
        Steer (at, sx, sy, turn);

        pad.x = sx * in + sy * side * robot.swerve;
        pad.y = sy * in - sx * side * robot.swerve;

        robot.stuck_at = 0.0;
        stays          = true;
      }

      else if (arm)
      {
        Steer (struck, pad.x, pad.y, pad.turn);

        if (Flat (struck, robot.pos) < 1.5f)
          pad.x = pad.y = 0.0f;

        robot.stuck_at = 0.0;
        stays          = true;
      }

      // (Hit by one, it is thrown along it, and hit again every 0.6 s, four times in a row)
      else if (beams)
      {
        back_off ();

        robot.stuck_at = 0.0;
        stays          = true;
      }

      else if (aloof)
      {
        // (On foot only where the ground goes on)
        const auto open = [&](float way_)
        {
          const float dx = (at.x - robot.pos.x) / std::max (off, 0.1f), dz = (at.z - robot.pos.z) / std::max (off, 0.1f);

          spot_s to;
          return robot.riding || (StepTo (robot.pos, robot.pos.x - dz * way_ * 2.0f, robot.pos.z + dx * way_ * 2.0f, to) && to.pos.y > robot.pos.y - 1.5f && ! to.jump);
        };

        if (now - robot.swerved > 3.0 || ! open (robot.swerve))
        {
          if (open (-robot.swerve))
            robot.swerve = -robot.swerve;

          robot.swerved = now;
        }

        pad.x = open (robot.swerve) ? robot.swerve : 0.0f;
        pad.y = ! robot.riding ? 0.0f : reaps ? (off > 24.0f ? 1.0f : off < 14.0f ? -0.7f : 0.0f) : off > 45.0f ? 0.7f : off < 25.0f ? -0.7f : 0.0f;

        // (Round him no faster than it gets to him)
        if (reaps && off > 30.0f)
          pad.x *= 0.3f;

        // (Away from a boss' arm that comes down, as long as there is room behind: from 10 m, the saw is
        //   on it before a dodge gets it out from under)
        //   And to where the Pod still gets at it: its shots end some 45 m off
        //   (Nor is a footbridge hit from more than 40 m)
        const bool closer = bridge ? std::hypot (off, at.y - robot.pos.y) > 36.0f : off > 40.0f;

        if ((bridge && closer) || (huge && ((at.y - robot.pos.y < 18.0f && off < 24.0f) || closer)))
        {
          const float in = closer ? -1.0f : 1.0f;
          const float dx = (robot.pos.x - at.x) / std::max (off, 0.1f) * in, dz = (robot.pos.z - at.z) / std::max (off, 0.1f) * in;

          spot_s to;

          if (StepTo (robot.pos, robot.pos.x + dx * 2.0f, robot.pos.z + dz * 2.0f, to) && to.pos.y > robot.pos.y - 1.5f && ! to.jump)
          {
            float sx = 0.0f, sy = 0.0f, turn = 0.0f;
            Steer ({ robot.pos.x + dx * 5.0f, robot.pos.y, robot.pos.z + dz * 5.0f }, sx, sy, turn);

            pad.x = pad.x * 0.4f + sx * 0.9f;
            pad.y = sy * 0.9f;
          }
        }

        // (From where the robot saw it, no nearer: the Pod gets at it from there)
        if (bridge)
          pad.x = 0.0f;

        robot.stuck_at = 0.0;
        stays          = true;
      }

      else if (waits)
      {
        pad.x = pad.y = 0.0f;

        robot.stuck_at = 0.0;
        stays          = true;
      }

      // (Nearer all the same when the Pod has not hurt it for 6 s)
      else if (high && dist < 20.0f && now - robot.fight_at < 6.0)
      {
        robot.stuck_at = 0.0;

        if (dist < 8.0f)
          back_off ();
        else
          pad.x = pad.y = 0.0f;

        stays = true;
      }

      if (robot.aim.hp < robot.fight_hp)
      {
        robot.fight_hp = robot.aim.hp;
        robot.fight_at = now;
        runner.moved   = now; // (the fight goes on)
      }

      // (The giant's core holds the player until its lamps are gone: nowhere else to go)
      //   (Nor from one to be hacked, which it does not hurt)
      //   (Nor on the way to one further on in the machines' tower: it gave the operator up 90 m before it was there)
      if (robot.aim.type == core_id || robot.aim.hack || (Tower () && Flat (robot.aim.pos, robot.pos) > 25.0f))
        robot.fight_at = robot.fight_since = std::max (robot.fight_at, now - 10.0);

      if (now - robot.fight_at > 20.0)
      {
        // (Not for long where the marker is: the scene is likely about this one)
        const bool here = ! robot.goals.empty () && std::any_of (robot.goals.begin (), robot.goals.end (), [&](const aim_s& g)
                                                                 { return Flat (g.pos, robot.aim.pos) < 40.0f; });

        Say (std::format ("leaves an enemy at {} for a while: nothing hurts it", Text (robot.aim.pos)));
        //   (Unaided and as whole as it was: it is not to be fought yet, as Engels while he gets up)
        const bool whole = runner.unaided && robot.aim.hp >= robot.aim.most && ! here;

        //   (Nor while there is one beside it that can be hurt: 21074 at the top of that tower, until 22002 is down)
        const bool later = runner.unaided && robot.aim.hp >= robot.aim.most && std::any_of (robot.enemies.begin (), robot.enemies.end (), [&](const aim_s& e)
                                                                                 { return e.obj != robot.aim.obj && e.hp > 0 && e.hp < e.most && Flat (e.pos, robot.pos) < 40.0f; });

        //   (The factory's one shuts the player in with it: a look again soon)
        robot.skip  [robot.aim.obj] = now + (whole ? (robot.aim.type == 0x28000 ? 12.0 : 90.0) : later ? 60.0 : here && ! (boss.on && robot.aim.type != boss.id) ? 4.0 : 30.0);
        robot.whole [robot.aim.obj] = static_cast <int32_t> (robot.aim.hp);
        robot.fight_at              = now;
      }

      // (The one the marker is on, or that stands at it: the story waits for its end.  It left a tank outside the camp
      //   after a minute, at half its health, and stood around under its fire)
      //   (And the guard under the castle, behind its shield: a third of its health a minute, and left alone it gets it back)
      const bool story = robot.aim.hack || Tower () || Clears (robot.aim.pos) || (robot.aim.type == 0x2B014 && Asked (0x440)) || std::any_of (robot.goals.begin (), robot.goals.end (), [&](const aim_s& g) { return Flat (g.pos, robot.aim.pos) < 8.0f; });

      // One it goes for again and again, a few seconds at a time, and does not hurt: a flying one outside the castle's
      //   staircase, for three minutes
      if (runner.unaided && ! boss.on && ! story && ! SK_FAR_EntityRate_IsBoss (robot.aim.type))
      {
        auto& t = robot.spent [robot.aim.obj];

        if (t.first == 0.0 || robot.aim.hp > t.second)
          t.second = robot.aim.hp;

        t.first       += std::clamp (now - robot.tried_at, 0.0, 0.1);
        robot.tried_at = now;

        if (t.first > 40.0)
        {
          if (robot.aim.hp > t.second * 9 / 10)
          {
            Say (std::format ("leaves an enemy at {} alone: {:.0f} s after it in all, and it has {} of {} health", Text (robot.aim.pos), t.first, robot.aim.hp, robot.aim.most));
            robot.skip [robot.aim.obj] = now + 900.0;
            robot.fight_at             = robot.fight_since = now;
          }

          t = { 0.0, robot.aim.hp };
        }
      }

      // An ordinary enemy still up after a minute: its health went down now and then, never to the end
      //   (the Amusement Park's way in: 426 s at one 6 m away, never locked on, the marker 380 m on)
      //   (Nine tenths of its health left: for good.  And after 20 s, if it lost less than a fiftieth: the
      //     rabbit statue in the Amusement Park, which counts as an enemy and does nothing)
      //   (Nearly down: longer.  It left one with 10 of 3,160 health)
      //   (Not one that is upon those a side quest is about: nobody talks while it is.  By the couple in the Flooded City's ruins
      //     it left one with 183,000 health, and waited for a word from them)
      const bool upon = ! Sole ().empty () && std::any_of (robot.errands.begin (), robot.errands.end (), [](const errand_s& e) { return Asked (e.quest) && Flat (e.pos, robot.aim.pos) < 15.0f; });

      if (! boss.on && ! story && ! upon && now - robot.fight_at < 20.0 && ! SK_FAR_EntityRate_IsBoss (robot.aim.type) &&
                 (now - robot.fight_since > (runner.unaided && robot.aim.hp < robot.aim.most / 4 ? 150.0 : 60.0) || (runner.unaided && now - robot.fight_since > 20.0 && robot.aim.hp > robot.aim.most * 49LL / 50)))
      {
        const bool barely = robot.aim.hp > robot.aim.most * 9LL / 10;

        Say (std::format ( "leaves an enemy at {} for {}: {:.0f} s on it, and it has {} of {} health", Text (robot.aim.pos), barely ? "good" : "two minutes",
                             now - robot.fight_since, robot.aim.hp, robot.aim.most ));
        robot.skip [robot.aim.obj] = now + (barely ? 7200.0 : 120.0);
        robot.fight_at             = robot.fight_since = now;
      }
    }

    if (stays)
      return;

    // (Not while far below it: under a marker in a room that is not loaded; nor far above it)
    came_to = 9;

    // (Nor above a box to be hacked: the last one in the Flooded City's unit is on a walkway 6.5 m below the one it came along)
    const bool box = robot.aim.kind == aim_e::goal && std::any_of (robot.panels.begin (), robot.panels.end (), [&](const auto& p) { return Flat (p.second, robot.aim.pos) < 1.0f; });

    if (((dist <= reach && (dist > 0.0f || ! enemy)) || (robot.calls && ! fooled)) && (enemy || std::abs (robot.pos.y - robot.aim.pos.y) < (box || (quest && ! Sole ().empty () && (robot.errand.person || Asked (0x440) || (Asked (0x900) && robot.aim.pos.y > 0.0f))) ? 2.5f : 8.0f)))
    {
      robot.stuck_at = 0.0;

      pad.x = pad.y = 0.0f;

      if (enemy)
        return;

      if (robot.near_since == 0.0)
        robot.near_since = now;

      // The button to talk, open or take
      const double here = now - robot.near_since;

      // (To hack it: facing it, with the button held until the ring around it is full)
      if (weak)
      {
        const bool fool = robot.aim.type == 0x2B006;

        Steer (fool ? robot.fooled : robot.aim.pos, pad.x, pad.y, pad.turn);

        pad.x = fool && here < 0.4 ? pad.x * 0.3f : 0.0f;
        pad.y = fool && here < 0.4 ? pad.y * 0.3f : 0.0f;

        if (LockDrops (now, pad.buttons))
          robot.near_since = now;

        else if (here > 0.5 && here < 6.0)
          pad.buttons |= 0x8000u;

        else if (here > 7.0)
        {
          robot.tried [{ robot.aim.kind, robot.aim.id }] = now + 20.0;
          robot.aim                                      = { };
          robot.near_since                               = 0.0;
        }

        return;
      }

      // (Facing them)
      const bool someone = runner.unaided && (robot.aim.kind == aim_e::person || (robot.aim.kind == aim_e::goal && way.someone));

      if (quest && robot.next_to)
      {
        const vec_s& who = robot.errand.mid;
        const float  apart = std::max (Flat (who, robot.other), 0.1f);

        Steer ({ who.x + (who.x - robot.other.x) / apart * 1.1f, who.y, who.z + (who.z - robot.other.z) / apart * 1.1f }, pad.x, pad.y, pad.turn);
        pad.x *= 0.4f;
        pad.y *= 0.4f;
      }

      else if (const vec_s& who = someone ? robot.aim.pos : robot.errand.mid; (someone || (quest && robot.errand.person)) && here < 0.4 && Flat (who, robot.pos) > 0.5f)
      {
        Steer (who, pad.x, pad.y, pad.turn);
        pad.x *= 0.3f;
        pad.y *= 0.3f;
      }

      // (Nobody hears from there: a step closer.  By the couple in the Flooded City's ruins it stood 2.6 m off, eight minutes long)
      else if (quest && robot.errand.person && ! robot.prompt && here > 1.4 && here < 5.0 && Flat (robot.errand.mid, robot.pos) > 1.0f && Flat (robot.errand.mid, robot.pos) < 5.0f)
      {
        Steer (robot.errand.mid, pad.x, pad.y, pad.turn);
        pad.x *= 0.35f;
        pad.y *= 0.35f;
      }

      const bool buried = (zone || quest) && Buried (robot.pos, 2.5f);

      // (Its button held: it scans for as long as that)
      if (buried && here > 0.3)
      {
        if (robot.scans_was < 0)
        {
          robot.scans_was = std::max (SK_FAR_DebugTools_PodProgram (scanner), 0);
          Say (std::format ("something is buried at {}: scans for it", Text (robot.pos)));
        }

        robot.scans_at = now;

        if (std::fmod (here, 5.0) < 4.5)
          pad.buttons |= 0x0100u;
      }

      // (Its own body: the button, "Retrieve" and "Yes", see SK_FAR_RobotGear_Body)
      if (zone && robot.aim.id == robot.body.id && runner.lost)
      {
        if (now - robot.body_at > 2.0 && ! SK_FAR_RobotGear_Busy ())
        {
          robot.body_at = now;

          if (++robot.body_tries > 4)
          {
            Say ("leaves its old body there: it can't be opened");
            runner.lost = false;
          }

          else
          {
            Say (std::format ("fetches what its old body has, at {}", Text (robot.body.pos)));
            SK_FAR_RobotGear_Body ();
          }
        }

        return;
      }

      // (An access point: its menu, and to save there.  Pressed here only, the menu was closed again as a
      //   window the game waits for, three times in a row)
      if ((quest && (robot.aim.id & 0xFFFFFF00) == mail_at) || (! quest && robot.aim.id == leave_at))
        ;

      else if (quest && (robot.aim.id & 0xFFFFFF00) == access_at)
      {
        if (here > 0.8 && robot.prompt && now >= robot.save.not_before)
          SaveThere (now, robot.save.mid);
      }

      // (A flight unit's prompt is not in the game's list)
      else if (quest && (robot.aim.id & 0xFFFFFF00) == unit_at)
      {
        if (here > 0.3)
          tap (pad_b, 1.2);
      }

      // (In front of whoever a side quest is about: also without the game's list saying so.  At the Amusement
      //   Park's reception the prompt was on the screen, and the list had one of the Resistance Camp's only)
      else if (const vec_s& who = quest ? robot.errand.mid : robot.aim.pos;
                 here > 0.8 && (robot.prompt || (here > 1.2 && runner.unaided && ! robot.next_to && (quest ? robot.errand.person && robot.errand.quest < errand_s::items : robot.aim.kind == aim_e::person) &&
                   Flat (who, robot.pos) < 1.7f && std::abs (who.y - robot.pos.y) < 1.5f)))
      {
        tap (pad_b, 1.2);

        // (A trader who only talks, again and again: later.  "You should talk to our leader Anemone first", the
        //   Resistance Camp's workshop told 9S, for minutes)
        if (auto& g = robot.gear; quest && robot.errand.quest >= errand_s::items && (g.whom != robot.aim.id || g.stood != robot.near_since))
        {
          g.vain  = g.whom == robot.aim.id ? g.vain + 1 : 1;
          g.whom  = robot.aim.id;
          g.stood = robot.near_since;

          if (g.vain > 3)
          {
            Say ("that trader opens no shop: leaves them out for five minutes");

            g.closed [robot.aim.id] = now + 300.0;
            g.vain                  = 0;
            robot.errand            = { };
            robot.aim               = { };
            robot.near_since        = 0.0;
            return;
          }
        }

        // (With somebody else, the next talk's questions count anew: from the trader to the camp's leader it
        //   is a few steps, and she was told "Don't help her")
        if (now - robot.talks_at > 1.5)
          robot.questions = 0;

        robot.asked   = robot.aim.id;
        robot.held    = false;
        robot.talked  = now;
        robot.talk_at = robot.pos;
        robot.failed.erase ({ robot.aim.kind, robot.aim.id });
      }

      // (At a marker with nothing to use: 9S hacks what is there, with the button held.  2B, who lies in her room in
      //   the Bunker)
      const bool hacks = runner.unaided && robot.aim.kind == aim_e::goal && ! robot.prompt && Player9S ();

      if (hacks && LockDrops (now, pad.buttons))
        robot.near_since = now;

      // (A spike that takes a key: the button shows from 4.5 m only, and it stood a metre short of that)
      else if (const auto spike = std::find_if (robot.keyed.begin (), robot.keyed.end (), [&](const auto& p) { return Flat (p.second, robot.aim.pos) < 0.5f; });
                 hacks && spike != robot.keyed.end ())
      {
        Steer (spike->first, pad.x, pad.y, pad.turn);
        pad.x *= 0.5f;
        pad.y *= 0.5f;
      }

      else if (hacks && here > 1.0 && here < 5.5)
      {
        if (const auto panel = std::find_if (robot.panels.begin (), robot.panels.end (), [&](const auto& p) { return Flat (p.second, robot.aim.pos) < 1.0f; }); panel != robot.panels.end ())
        {
          Steer (panel->first, pad.x, pad.y, pad.turn);
          pad.x = pad.y = 0.0f;
        }

        pad.buttons |= 0x8000u;
      }

      // (Back to a marker soon: the way on may open meanwhile.  Nobody is asked twice on the way to one)
      if (here > (buried ? 14.0 : robot.prompt || hacks ? 6.0 : quest && robot.errand.person ? 5.0 : zone || quest ? 2.0 : 3.0))
      {
        // (A zone while it looks for what opens the way: two minutes.  Two zones by the Amusement Park's
        //   roller coaster, 25 s each, took turns until the scene's quiet time ran out)
        robot.tried [{ robot.aim.kind, robot.aim.id }] = now + (robot.aim.kind == aim_e::goal ? 12.0 : zone ? (robot.blocked != 0 ? 120.0 : 30.0) : quest ? 60.0 : 600.0);

        // (Nobody answered: not in a fight.  A flying machine was about by the Flooded City's beach, the robot
        //   pressed the button in vain, and the one the story waits to be talked to was left alone for ten minutes)
        if (runner.unaided && robot.aim.kind == aim_e::person && ! robot.answered.contains (robot.aim.id) && robot.silent [robot.aim.id]++ < 5)
          robot.tried [{ robot.aim.kind, robot.aim.id }] = now + (Peaceful () ? 60.0 : 15.0);

        // (Unaided, the same zone again: each time later.  Two of them in the Resistance Camp, 30 s each,
        //   and it never came to talk to anyone there)
        if (zone && runner.unaided)
          robot.tried [{ robot.aim.kind, robot.aim.id }] += std::min (600.0, 60.0 * robot.walked [robot.aim.id]++);

        if (robot.aim.kind == aim_e::goal)
        {
          robot.reached.insert (robot.aim.id);
          robot.visits [robot.aim.id]++;
        }

        if (zone)
          robot.zoned = now;

        robot.near_since = 0.0;
        robot.close      = false;
      }

      return;
    }

    // (No one walks around walls in the flight unit)
    if (enemy && runner.unaided && robot.form != form_e::foot)
    {
      robot.stuck_at = 0.0;
      return;
    }

    if (enemy && around ())
      return;

    // Round the ring: along its corridor (the stick as steered above), and aside where it gets no
    //   further round
    if (ringway == ring_e::along && now >= robot.side_until)
    {
      // (Into the lift: slower)
      if (lift == 1 && dist < 5.0f)
      {
        pad.x *= 0.45f;
        pad.y *= 0.45f;
      }

      if (robot.stuck_at == 0.0 || robot.stuck_dist - dist > 1.0f)
      {
        robot.stuck_at   = now;
        robot.stuck_dist = dist;
      }

      else if (now - robot.stuck_at > 2.5)
      {
        robot.stuck_at   = 0.0;
        robot.side_until = now + 0.6;
        robot.stuck++;
      }

      way.state = way_s::none;
      return;
    }

    if (! enemy && robot.riding && runner.unaided)
    {
      came_to = 11;

      // (As near as it gets: at it, and 9S hacks what is there.  The factory's defenses have their panel on one side:
      //   in front of that, with the button held until the ring around it is full)
      vec_s goal = robot.aim.pos, next;
      bool  tank = false;

      Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
      {
        if (vec_s p, t; id == 0xC4010 && Peek (obj + obj_pos, p) && Flat (p, robot.aim.pos) < 4.0f && Peek (obj + obj_turn + 0x30, t))
        {
          goal = { p.x - 10.5f * std::sin (t.y), robot.aim.pos.y, p.z - 10.5f * std::cos (t.y) };
          tank = true;
        }
      });

      if (tank && Flat (robot.pos, goal) < 2.0f)
      {
        Steer (robot.aim.pos, pad.x, pad.y, pad.turn);
        pad.x = pad.y = 0.0f;

        if (LockDrops (now, pad.buttons) || robot.air.held == 0.0 || now - robot.air.held > 6.0)
          robot.air.held = now;

        if (now - robot.air.held > 0.7 && now - robot.air.held < 5.5)
          pad.buttons |= 0x8000u;
      }

      else if (AirWay (now, goal, next))
        Steer (next, pad.x, pad.y, pad.turn);

      else
      {
        Steer (robot.aim.pos, pad.x, pad.y, pad.turn);
        pad.x = pad.y = 0.0f;
        tap (0x8000u, 1.5);
      }

      return;
    }

    if (! enemy && (robot.riding || (runner.unaided && robot.form != form_e::foot)))
      return;

    came_to = 10;

    if (! enemy && now >= robot.side_until)
    {
      // (Out of a room to the ring's corridor first)
      const bool  out  = ringway == ring_e::out;
      const vec_s to   = out ? toward : robot.aim.pos;
      vec_s       next = to;
      bool        jump = false;

      if (! Walk (now, to, out ? Flat (to, robot.pos) : dist, next, jump))
      {
        pad.x = pad.y = 0.0f;
        return;
      }

      Steer (next, pad.x, pad.y, pad.turn);

      // Slower close by
      if (dist < 4.0f || robot.gently)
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
      // Unaided: at the first of three over it, to where the way goes, then to either side
      if (runner.unaided && ! enemy)
      {
        Steer (robot.hop_to, pad.x, pad.y, pad.turn);

        if (robot.bumps % 3 == 1)
        {
          if (robot.side_until - now > 0.45)
            pad.buttons |= pad_a;

          return;
        }
      }

      // Sideways, once each way, with a jump
      const float x = pad.x, y = pad.y, side = (runner.unaided ? robot.bumps % 3 : robot.stuck % 2) == 0 ? 1.0f : -1.0f;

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
    double at    = 0.0;                     // seconds into the run, the first time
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
      {
        s.first = i;
        s.at    = e.t0 - run.begun;
      }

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
        only_a.emplace_back (s.first, std::format ("{}  (at {:.1f} s)", name, s.at));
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
        only_b.emplace_back (t.first, std::format ("{}  (at {:.1f} s)", name, t.at));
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
      if (r.skipped)
        continue;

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

    // (How far each run got: the same place at every rate, or another at one, which is worth a look)
    if (through == 0)
    {
      const run_s& first = scene.runs.front ();
      std::string  where;

      for ( const run_s& r : scene.runs )
      {
        if (r.started && (r.to != first.to || r.goals.size () != first.goals.size ()))
          where += std::format ("{}{} FPS: {} ({} markers)", where.empty () ? "" : ", ", r.rate, r.to, r.goals.size ());
      }

      return std::format ("not checked: the robot did not get through at {} FPS", rate) +
               (where.empty () ? std::format ("; every run got as far as {} ({} markers)", first.to, first.goals.size ())
                               : std::format ("; the runs got to different places: {} FPS: {} ({} markers), {}", first.rate, first.to,
                                                first.goals.size (), where));
    }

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
        out += r.skipped ? std::format ("{:5d} FPS: {}\n", r.rate, r.why)
                         : std::format ("{:5d} FPS: did not start{}{}\n", r.rate, r.why.empty () ? "" : ": ", r.why);
        continue;
      }

      out += std::format ( "{:5d} FPS: {} after {:.1f} s ({:.0f} FPS on average), {} -> {}, {} objective markers, {}{}{}\n", r.rate,
                             r.finished ? "finished" : "NOT FINISHED", r.secs, r.secs > 0.0 ? r.frames / r.secs : 0.0, r.from, r.to,
                               r.goals.size (), r.lost > 0 ? std::format ("{} times without a way on", r.lost) : std::format ("{} times put somewhere", r.puts),
                                 r.why.empty () ? "" : ", ", r.why );

      if (runner.errands > 0 || runner.keeps)
        out += std::format ( "           side quests taken on: {}, finished: {}; saved the game {} times, used {} access points, died {} times\n",
                               r.taken, r.done, r.saved, r.points, r.died );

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

    // What the scripts with a marker waited for where the first run got stuck
    if (const run_s& r = scene.runs.front (); ! r.acts.empty ())
    {
      out += std::format ("  The scripts with a marker shown when the run at {} FPS ended:\n", r.rate);

      for ( const auto& l : Split (r.acts, '\n') )
      {
        if (! l.empty ())
          out += "    " + l + "\n";
      }
    }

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

  // The world's memory in the newest save, or the one asked for (text, 7Ch into the file), the same for
  //   every run whatever the game has loaded or done since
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
           (runner.save == 0 ? newest.empty () || t > time : it->path ().stem ().wstring () == std::format (L"SlotData_{}", runner.save - 1)))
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

  // How many recovery items a save has in its bag (small, medium, large): -1 for one of another playthrough, or of a
  //   later part of the story than this
  int
  Supplies (const std::filesystem::path& save)
  {
    struct { int id; int flags; int count; } bag [256] = { };

    const std::string data = ReadAll (save);

    if (data.size () < 0x30570 + sizeof (bag))
      return -1;

    for ( const char* route : { "Route/A", "Route/B", "Route/C" } )
      if ((data.find (route) != std::string::npos) != (runner.world.find (route) != std::string::npos))
        return -1;

    if (SK_FAR_DebugTools_SavedScene (data) > SK_FAR_DebugTools_SceneNamed (runner.place))
      return -1;

    memcpy (bag, data.data () + 0x30570, sizeof (bag));

    int count = 0;

    for ( const auto& item : bag )
      if (item.id >= 0 && item.id <= 2 && item.count > 0 && item.count < 100)
        count += item.count;

    return count;
  }

  // One of the robot's own saves instead: its world, its player, and the place they were at
  //   (from:here: neither, but from where the player stands in the game that is on, as after a new build of
  //     FAR came in the middle of a run)
  bool
  GoOnFrom (std::string& error, bool later = false)
  {
    if (runner.from == "here")
    {
      runner.slot = "the game that is on";
      return true;                     // (Which part of the story that is, is known a frame after the start)
    }

    std::filesystem::path            newest;
    std::filesystem::file_time_type  time { };
    std::error_code                  ec;

    for ( std::filesystem::directory_iterator it (SavesKept (), ec), end ; (! ec) && it != end ; it.increment (ec) )
    {
      std::error_code e2;
      const auto      t = std::filesystem::last_write_time (it->path (), e2);

      // (To buy more: from before the part of the story where nobody sells anything.  In the attack on the Resistance
      //   Camp it had saved four times, and each of those led back into it)
      //   (And at more than one frame rate only what this one has saved, or began with.  At 120 FPS it died at the opera
      //     boss, and went on from the save the run at 60 FPS had made after winning)
      if (later && runner.rates.size () > 1)
      {
        const std::string name = SK_WideCharToUTF8 (it->path ().filename ().wstring ());

        if (! runner.own [Branch ()].contains (name) && ! runner.scenes.empty () && name != runner.scenes.front ().slot)
          continue;
      }

      const auto poor = [&](void)
      {
        const std::string name = SK_WideCharToUTF8 (it->path ().stem ().wstring ());

        return std::any_of (runner.poor.begin (), runner.poor.end (), [&](const auto& p) { return name.ends_with (p); });
      };

      if ((! e2) && it->path ().extension () == L".dat" && (newest.empty () || t > time) &&
            (runner.from == "last" || (runner.from == "before" && ! poor ()) || (runner.from == "stocked" && Supplies (it->path ()) >= 12) || SK_WideCharToUTF8 (it->path ().filename ().wstring ()).starts_with (runner.from)))
      {
        newest = it->path ();
        time   = t;
      }
    }

    const std::string data  = newest.empty () ? std::string { } : ReadAll (newest);
    int               scene = SK_FAR_DebugTools_SavedScene (data);

    // (Saved after the credits: from there the title screen begins the next playthrough, as 9S after ending A, and the
    //   third after ending B: with the hangar, 2B's room before it comes ahead of those credits already (the game's own
    //     list, exe+969B96).  Not at the place it says: that is the last access point's.  After either of the last two the
    //       game begins with the prologue again, exe+969C73, and a player goes to the top of the tower by Chapter Select.  Here
    //         right behind the choice, as the one not seen yet: begun before it, A2 hangs in the air for good)
    const char* other = data.find ("ending_D") != std::string::npos ? "335_CD_Tower_sele9S" : "335_CD_Tower_seleA2";

    for ( const auto& [done, next] : { std::pair { "BackTitle_A",  "00_00_B_RobotM_Pro_RobotBrother" }, std::pair { "BackTitle_B", "00_10_CD_Bunker_Hangar_2B" },
                                       std::pair { "BackTitle_CD", other } } )
      if (scene >= 0 && scene == SK_FAR_DebugTools_SceneNamed (done))
        scene = SK_FAR_DebugTools_SceneNamed (next);

    if (scene < 0 || data.compare (0x7C, 7, "version") != 0)
    {
      error = newest.empty () ? "the robot has made no such save (logs\\robot_saves)" : "its save is not of a known part of the story";
      return false;
    }

    runner.slot  = SK_WideCharToUTF8 (newest.filename ().wstring ());
    runner.image = data;
    runner.world = data.substr (0x7C, std::min (data.find ('\0', 0x7C), data.size ()) - 0x7C);

    runner.saved = scene;

    if (later)
      return true;

    for ( auto& s : runner.scenes )
    {
      s.index = scene;
      s.from  = runner.from;
      s.slot  = runner.slot;
      s.image = runner.image;
      s.world = runner.world;
    }

    return true;
  }

  // Is there a copy of every save the game has?  (Before the robot lets it delete them)
  bool
  SavesCopied (void)
  {
    std::error_code ec;
    size_t          count = 0;

    for ( std::filesystem::directory_iterator it (runner.saves, ec), end ; (! ec) && it != end ; it.increment (ec) )
    {
      std::error_code e2;

      if (! it->is_regular_file (e2))
        continue;

      // (The game has saved since, so only that it is there and whole)
      const auto size = std::filesystem::file_size (it->path (), e2);
      const auto kept = std::filesystem::file_size (runner.copy / it->path ().filename (), e2);

      if (e2 || kept != size || size == 0)
        return false;

      ++count;
    }

    return ! ec && count != 0;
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

    // And what isn't there any more: ending E deletes every save
    for ( std::filesystem::directory_iterator it (runner.copy, ec), end ; (! ec) && it != end ; it.increment (ec) )
    {
      std::error_code   e2;
      const std::string name = SK_WideCharToUTF8 (it->path ().filename ().wstring ());

      if (! it->is_regular_file (e2) || name.ends_with (" (replaced)") || std::filesystem::exists (runner.saves / it->path ().filename (), e2))
        continue;

      std::filesystem::copy_file (it->path (), runner.saves / it->path ().filename (), e2);

      auto& list = e2 ? failed : out;

      list += std::format ("{}{} (was deleted)", list.empty () ? "" : ", ", name);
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
    //   Unaided likewise: the robot keeps out of the way of the attacks, and what hits it all the same is
    //     written down
    SK_FAR_DebugTools_Invulnerable (! boss.on && ! runner.unaided);
    SK_FAR_DebugTools_KeepHealth   (  boss.on || ( runner.unaided && ! runner.fair));
  }

  // On a death the game sends what is left behind, the body with the player's name and a message, to the others
  //   who play it, through Steam's leaderboards (cRankingWriteWork, exe+275b2f), and after ending E a message to
  //     them, some with a file that goes to the Steam Cloud and is shared from there (exe+275be0, the state at +1F4h).
  //       Not the robot's: both count as done there, before Steam is asked
  bool
  HoldUploads (bool hold)
  {
    static constexpr size_t length = 22;

    static bool     looked = false, held = false;
    static uint8_t* at     = nullptr;
    static uint8_t  was  [length] = { };

    if (! std::exchange (looked, true))
    {
      at = SK_FAR_CodeScan { }.find ({ 0x41, 0xFF, 0x92, 0xF8, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xF0, 0x48, 0x85, 0xC0, 0x74 }, 1, true);

      //   (mov [rbx+1F0h], 2 at +52h; mov rcx, rbx; call the file's part at +63h; cmp [rbx+1F4h], 6 at +83h)
      if (at != nullptr && ! (at [0x4D] == 0xE8 && at [0x52] == 0xC7 && at [0x53] == 0x83 && *reinterpret_cast <uint32_t *> (at + 0x54) == 0x1F0 &&
                              at [0x63] == 0x48 && at [0x64] == 0x8B && at [0x65] == 0xCB && at [0x66] == 0xE8 && at [0x83] == 0x83 && at [0x84] == 0xBB &&
                              *reinterpret_cast <uint32_t *> (at + 0x85) == 0x1F4 && at [0x89] == 6))
        at = nullptr;

      if (at != nullptr)
        memcpy (was, at, length);
    }

    if (at == nullptr)
      return false;

    if (hold == std::exchange (held, hold))
      return true;

    if (DWORD old = 0 ; VirtualProtect (at, length, PAGE_EXECUTE_READWRITE, &old))
    {
      static constexpr uint8_t done [length] = { 0xC7, 0x83, 0xF0, 0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,   // mov [rbx+1F0h], 2: the entry is there
                                                 0xC7, 0x83, 0xF4, 0x01, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,   // mov [rbx+1F4h], 6: and its file
                                                 0xEB, 0x4D };                                                 // jmp to +63h

      memcpy                (at, hold ? done : was, length);
      FlushInstructionCache (GetCurrentProcess (), at, length);
      VirtualProtect        (at, length, old, &old);
      return true;
    }

    return false;
  }

  void
  EndAll (const std::string& why)
  {
    // (The robot's character can still die a moment after the end of a run: 2B did in the fight with Emil, and the game asked for
    //   the message to send.  Held back until the game is closed, then)
    if (! runner.unaided)
      HoldUploads (false);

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

  // The level scripts' acts: those of scripts with something going on (all: every one), or only of
  //   those with an objective marker shown.  (What a scene waits for where the robot got stuck)
  std::string
  ActsText (bool all_items, bool marked, size_t& shown, size_t& count)
  {
    struct array_s { uintptr_t data, count;     };
    struct head_s  { uint32_t  id, flags, state; };

    const auto name = [](uint32_t hash) { return hash == 0 ? std::string ("0") : SK_FAR_DebugTools_HashName (hash); };

    const uintptr_t list  = LevelScripts ();
    array_s         items = { };

    shown = count = 0;

    if (list == 0 || ! Peek (list, items) || items.count == 0 || items.count > 4096)
      return { };

    std::vector <uintptr_t> item (items.count), acts;

    if (! PeekBytes (items.data, item.data (), item.size () * sizeof (uintptr_t)))
      return { };

    count = item.size ();

    std::string out = std::format ("The player is at {}; {} scripts\n", Text (robot.pos), item.size ());

    // Every action's line by its id, and the scripts shown with what they wait for: an action in another
    //   script is shown after them.  (The Emil quest's marker script waited for DONE of #AEC4696B, which
    //     was nowhere in it)
    struct line_s { size_t script; std::string text; };
    struct pick_s { size_t script; std::vector <uint32_t> waits; std::set <uint32_t> own; };

    std::unordered_map <uint32_t, line_s> by_id;
    std::vector <pick_s>                  picks;

    for ( size_t i = 0 ; i < item.size () ; ++i )
    {
      array_s a = { };

      if (! Peek (item [i] + 0x30, a) || a.count == 0 || a.count > 4096)
        continue;

      acts.resize (a.count);

      if (! PeekBytes (a.data, acts.data (), acts.size () * sizeof (uintptr_t)))
        continue;

      std::string text;
      bool        busy = false, marker = false;
      pick_s      pick { i };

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

        std::string line = std::format ("    {} {}: state {}, flags {:x}", type, name (h.id), name (h.state), h.flags);

        if (type == "HapGoalLocationAction")
        {
          marker |= h.state == state_goal;

          vec_s p;
          if (Peek (act + 0x70, p))
            line += std::format (", at {} ({:.1f} m)", Text (p), Flat (p, robot.pos));
        }

        else if (type.starts_with ("Area") || type.starts_with ("PlayerTurnOff"))
        {
          array_s   shapes = { };
          uintptr_t shape  = 0;
          vec_s     p;

          if (Peek (act + 0x90, shapes) && shapes.count > 0 && shapes.count < 64 && Peek (shapes.data, shape) && Peek (shape + 0x40, p))
          {
            line += std::format (", {} shape(s), the first at {} ({:.1f} m)", shapes.count, Text (p), Flat (p, robot.pos));

            for ( uintptr_t i = 0 ; i < shapes.count ; ++i )
            {
              float m [12] = { };

              if (Peek (shapes.data + i * 8, shape) && Peek (shape + 0x40, p) && Peek (shape + 0x10, m))
                line += std::format (" {}{:.1f} {:.1f} {:.1f} +- {:.1f} {:.1f} {:.1f}", i == 0 ? "= " : "| ", p.x, p.y, p.z, std::abs (m [0]) + std::abs (m [4]) + std::abs (m [8]),
                                       std::abs (m [1]) + std::abs (m [5]) + std::abs (m [9]), std::abs (m [2]) + std::abs (m [6]) + std::abs (m [10]));
            }
          }
        }

        else if (type == "ConditionBlock")
        {
          struct { uint32_t target, pad, event; } want = { };
          if (Peek (act + 0x80, want))
          {
            line += std::format (", waits for {} of {}", name (want.event), name (want.target));

            if (h.state == state_wait)
              pick.waits.push_back (want.target);
          }
        }

        // (A list of conditions, each laid out as a ConditionBlock's one: what of what, and of which kind)
        else if (type == "ConditionCommands" || type == "MultiConditionBlock")
        {
          array_s conds = { };

          if (Peek (act + 0x78, conds) && conds.count > 0 && conds.count <= 16)
          {
            for ( uintptr_t k = 0 ; k < conds.count ; ++k )
            {
              struct { uint32_t target, pad, event; } want = { };
              uintptr_t kind = 0;

              if (Peek (conds.data + k * 0x48 + 0x8, kind) && Peek (conds.data + k * 0x48 + 0x10, want))
              {
                std::string of = kind != 0 ? ClassOf (kind) : std::string ();

                if (of.starts_with (".?AV"))
                  of = of.substr (4, of.find ("@@") - 4);

                line += std::format ("{} {} of {}{}{}", k == 0 ? ", waits for" : ",", name (want.event), name (want.target),
                                       of.empty () ? "" : " (", of.empty () ? "" : of + ")");

                if (h.state == state_wait)
                  pick.waits.push_back (want.target);
              }
            }
          }
        }

        line += std::format ("  [+70: {:08x} {:08x} {:08x} {:08x} {:08x} {:08x} {:08x} {:08x}]\n",
                               raw [0], raw [1], raw [2], raw [3], raw [4], raw [5], raw [6], raw [7]);

        text += line;
        pick.own.insert (h.id);
        by_id.try_emplace (h.id, line_s { i, std::move (line) });
      }

      if (marked ? marker : busy || all_items)
      {
        out += std::format ("script {} @ {:x}\n", i, item [i]) + text;
        ++shown;

        if (marked)
          picks.push_back (std::move (pick));
      }
    }

    // What the scripts shown wait for in others (once each)
    std::set <uint32_t> told;

    for ( const auto& pick : picks )
    {
      for ( const uint32_t want : pick.waits )
      {
        if (pick.own.contains (want) || ! told.insert (want).second)
          continue;

        if (const auto f = by_id.find (want); f != by_id.end ())
          out += std::format ("  script {} waits for {}, in script {}:\n", pick.script, name (want), f->second.script) + f->second.text;
        else
          out += std::format ("  script {} waits for {}, in no script\n", pick.script, name (want));
      }
    }

    return out;
  }

  void
  EndRun (bool finished, const std::string& why)
  {
    SK_FAR_HackPlayer_WorldLeft ();

    scene_s& scene = runner.scenes [runner.scene];
    run_s&   run   = scene.runs [runner.run];

    AimedSay ();
    SK_FAR_DebugTools_RobotPad (0, 0.0f, 0.0f, 0.0f);

    if (const auto& f = robot.flight; f.frames > 60)
      Say (std::format ("in the flight unit for {} frames: an enemy on the screen in {:.0f} %, fired in {:.0f} %", f.frames, 100.0 * f.seen / f.frames, 100.0 * f.fired / f.frames));

    if (runner.unaided)
      Say (std::format ("was hit: {}", SK_FAR_RobotDodge_Report (true)));

    if (runner.fair)
      Say (std::format ("level {}, healed {} times, its health was down to {:.0f} % at the least", SK_FAR_DebugTools_PlayerLevel (), robot.heals, 100.0f * robot.least));

    if (const auto& f = robot.foot; f.frames > 60)
      Say (std::format ("fought on foot for {} frames: an enemy to be seen in {:.0f} %, fired in {:.0f} %", f.frames, 100.0 * f.seen / f.frames, 100.0 * f.fired / f.frames));

    run.finished = finished;
    run.why      = why;
    run.secs     = runner.step == step_e::play ? Now () - runner.since : 0.0;
    run.to       = SK_FAR_EventTimeline_State ().place;
    run.waits    = SK_FAR_EventTimeline_Waits ();
    run.where    = robot.pos;
    run.events   = SK_FAR_EventTimeline_Since (runner.t0);

    if (size_t shown = 0, count = 0; ! finished && runner.step == step_e::play)
    {
      run.acts = ActsText (false, true, shown, count);

      if (shown == 0)
        run.acts.clear ();
    }

    SK_LOGi0 ( L"Scene runner: scene %d at %d FPS: %hs after %.1f s%hs%hs", scene.index, run.rate,
                 finished ? "finished" : "not finished", run.secs, why.empty () ? "" : ", ", why.c_str () );

    // (A run at another rate tells nothing while none at the first rate got through: the robot can not
    //   do the scene, and would only fail again, at the cost of minutes.  Not for a boss or a watched
    //     enemy: their deeds are compared however far the robot gets)
    const auto through = [&]
    {
      return std::any_of ( scene.runs.begin (), scene.runs.begin () + runner.run,
                             [&](const run_s& r) { return r.rate == scene.runs.front ().rate && r.finished; } );
    };

    while (++runner.run < scene.runs.size () && scene.runs [runner.run].rate != scene.runs.front ().rate &&
             ! (boss.on || runner.watch != 0 || through ()))
    {
      scene.runs [runner.run].skipped = true;
      scene.runs [runner.run].why     = std::format ("skipped: the robot did not get through at {} FPS", scene.runs.front ().rate);
    }

    if (runner.run >= scene.runs.size ())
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

  // Side quests begin as they do for a player who goes back for them: with a save in which the story is through, in the
  //   game's own Chapter Select.  (FAR's chapter command and its phases leave out what that screen does before it: of the
  //     story's 631 states seven were left, and what is offered, open and done follows from them.)  The way there is the
  //       pause menu, the title screen, Continue and the start menu.  Its save lies in all three slots while the runner is
  //         on, so that it does not matter where the list's cursor is; the runner puts the user's own back at the end
  struct
  {
    int         at     = 0;                          // how far (see Menus) ...
    double      since  = 0.0, titled = 0.0;          // ... since when, and since when the title screen is up
    int         tries  = 0, presses = 0;
    double      press  = 0.0;
    std::string save;                                // what is loaded
    std::vector <std::pair <uint32_t, double>> keys; // the buttons to press, and how long to wait after each
    size_t      key    = 0;
    double      key_at = 0.0;
  } menus;

  // The save a side quest begins with: the robot's newest of that name, at level 1 (it is raised once it is in the world)
  std::string
  QuestSave (const scene_s& scene)
  {
    std::filesystem::path           newest;
    std::filesystem::file_time_type time { };
    std::error_code                 ec;

    for ( std::filesystem::directory_iterator it (SavesKept (), ec), end ; (! ec) && it != end ; it.increment (ec) )
    {
      std::error_code e2;
      const auto      t = std::filesystem::last_write_time (it->path (), e2);

      if (! e2 && it->path ().extension () == L".dat" && (newest.empty () || t > time) &&
            SK_WideCharToUTF8 (it->path ().filename ().wstring ()).find (runner.base) != std::string::npos)
      {
        newest = it->path ();
        time   = t;
      }
    }

    std::string data = newest.empty () ? std::string { } : ReadAll (newest);

    if (data.size () < 0x3974C || data.compare (0x7C, 7, "version") != 0)
      return "";

    const auto put = [&](size_t at, int32_t value) { memcpy (data.data () + at, &value, sizeof (value)); };
    const auto get = [&](size_t at) { int32_t value = 0; memcpy (&value, data.data () + at, sizeof (value)); return value; };

    if (scene.quests.level > 0)
      put (0x3871C, 0);

    if (scene.quests.money >= 0)
      put (0x3056C, scene.quests.money);

    // (Its Pod came out of the robot's own new game without a program: the laser every new game begins with)
    if (get (0x38734) <= 0)
      put (0x38734, 1);

    for ( const auto& [item, count] : scene.quests.goods )
    {
      size_t slot = 256;

      for ( size_t i = 0 ; i < 256 && (slot == 256 || get (0x30570 + 12 * slot) != item) ; ++i )
        if (const int id = get (0x30570 + 12 * i); id == item || (id == -1 && slot == 256))
          slot = i;

      if (slot == 256)
        return "";

      if (get (0x30570 + 12 * slot) != item)
      {
        put (0x30570 + 12 * slot,     item);
        put (0x30574 + 12 * slot, 0x70000);
      }

      put (0x30578 + 12 * slot, count);
    }

    runner.slot = SK_WideCharToUTF8 (newest.filename ().wstring ());

    return data;
  }

  void
  Menus (double now, const SK_FAR_TimelineState& state)
  {
    auto&       m     = menus;
    scene_s&    scene = runner.scenes [runner.scene];
    const auto& quest = scene.quests;
    const auto& g     = SK_FAR_Game_Globals ();
    const bool  menu  = g.pause_phase != nullptr && *g.pause_phase == 2,
                title = state.phase == 0xF00 || state.place == "START" || state.place == "SIGNIN";

    enum { begins, pauses, returns, agrees, titled, continues, loads, chooses, starts, raises, backs, leaves };

    const auto next = [&](int at, std::vector <std::pair <uint32_t, double>> keys = { })
    {
      m.at      = at;
      m.since   = now;
      m.keys    = std::move (keys);
      m.key     = 0;
      m.key_at  = now;
      m.presses = 0;
      m.press   = now;
    };

    const auto fail = [&](const std::string& why)
    {
      SK_LOGi0 (L"Scene runner: Chapter Select: %hs", why.c_str ());
      EndRun   (false, why);
    };

    const auto again = [&](int at, const std::string& why)
    {
      SK_LOGi0 (L"Scene runner: Chapter Select, once more: %hs", why.c_str ());

      if (++m.tries >= 4)
        return fail (why);

      next (at);
    };

    uint32_t buttons = 0;

    // The buttons of this step first, one after another
    if (m.key < m.keys.size ())
    {
      const auto& [button, wait] = m.keys [m.key];

      if (now - m.key_at < 0.1)
        buttons = button;

      else if (now - m.key_at > wait + 0.1)
      {
        m.key++;
        m.key_at = now;
      }

      return SK_FAR_DebugTools_RobotPad (buttons, 0.0f, 0.0f, 0.0f, 0.0f);
    }

    const double t = now - m.since;

    // (Every so often one)
    const auto tap = [&](double every, uint32_t button)
    {
      if (now - m.press > every)
      {
        m.press = now;
        m.presses++;
      }

      if (now - m.press < 0.1 && m.presses > 0)
        buttons |= button;
    };

    int         chapter = 0, row = 0, tab = 0;
    std::string label;

    if (! SK_FAR_DebugTools_Chapter (quest.chapter, quest.who, chapter, row, tab, label))
      return fail ("there is no such chapter, or not as that character");

    switch (m.at)
    {
      case begins:
      {
        if (state.loading)
          break;

        LimitTo (60.0f);
        Protect ();

        m.tries = 0;
        m.save  = QuestSave (scene);

        if (m.save.empty ())
          return fail (std::format ("the robot has no save with {} in its name (logs\\robot_saves)", runner.base));

        if (! SavesCopied ())
          return fail ("one of the saves has no copy: nothing is loaded");

        for ( int i = 0 ; i < 3 ; ++i )
        {
          FILE*      file = _wfopen ((runner.saves / std::format (L"SlotData_{}.dat", i)).c_str (), L"wb");
          const bool ok   = file != nullptr && fwrite (m.save.data (), 1, m.save.size (), file) == m.save.size ();

          if ((file != nullptr && fclose (file) != 0) || ! ok)
            return fail ("the save could not be written");
        }

        // (Out of what is open there first.  Stopped in Chapter Select, the next run's presses led into the Debug Room, and that has
        //   no pause menu)
        m.titled = 0.0;
        next (title ? leaves : pauses);
      } break;

      // The pause menu, and in its last page the title screen
      case pauses:
        if (title)
          next (titled);

        else if (menu)
          next (returns, { { 0, 1.5 }, { pad_left, 1.0 }, { pad_a, 0.6 }, { pad_down, 0.4 }, { pad_down, 0.4 }, { pad_down, 0.4 }, { pad_down, 0.4 },
                           { pad_down, 0.4 }, { pad_a, 1.5 } });

        else if (t > 240.0)
          fail ("the pause menu did not open for four minutes");

        else if (! state.loading && SK_FAR_Game_CutscenePlaying () == 0)
          tap (2.0, m.presses % 3 == 2 ? pad_b : pad_start);
        break;

      case returns:
        if (MenuAsks ())
          next (agrees, { { pad_left, 0.6 }, { pad_a, 0.5 } });
        else
          again (backs, "the pause menu did not ask whether to go to the title screen");
        break;

      case agrees:
        //   (It asks still: the first left was not taken, and the 90 s for the title screen were waited in vain)
        if (MenuAsks () && t < 2.5)
          break;

        if (MenuAsks () && m.tries < 3)
        {
          m.tries++;
          next (agrees, { { pad_left, 0.6 }, { pad_a, 0.5 } });
          break;
        }

        m.titled = 0.0;
        next (titled);
        break;

      case titled:
        if (! title || state.loading)
          m.titled = 0.0;

        else if (m.titled == 0.0)
          m.titled = now;

        if (m.titled != 0.0 && now - m.titled > 9.0)
          next (continues);

        else if (t > 90.0)
          again (pauses, "the title screen did not come");
        break;

      // Any button, Continue, a slot: until it asks
      case continues:
        if (MenuAsks () && now - m.press > 1.0)
          next (loads, { { pad_left, 0.6 }, { pad_a, 0.5 } });

        else if (m.presses > 7)
          again (leaves, "the title screen did not ask whether to load the save");

        else if (! MenuAsks ())
          tap (3.0, pad_a);
        break;

      case loads:
      {
        const uint8_t* live = SK_FAR_DebugTools_LiveSave ();

        if (t > 3.5 && live != nullptr && ! MenuAsks () && memcmp (live + 0x3056C, m.save.data () + 0x3056C, 0xC04) == 0)
        {
          std::vector <std::pair <uint32_t, double>> keys = { { 0, 0.5 }, { pad_down, 1.0 }, { pad_a, 3.0 } };

          for ( int i = 1 ; i < chapter ; ++i )
            keys.push_back ({ pad_down, 0.35 });

          keys.push_back ({ pad_a, 1.0 });

          for ( int i = 0 ; i <= row ; ++i )
            keys.push_back ({ pad_down, 0.35 });

          keys.push_back ({ pad_a, 1.0 });

          for ( int i = 0 ; i < tab ; ++i )
            keys.push_back ({ pad_down, 0.4 });

          // (A chapter with only one character shows that one to choose, too.  Without this press it stood before "Begin?")
          keys.push_back ({ pad_a, 1.0 });

          next (chooses, std::move (keys));
        }

        else if (t > 30.0)
          again (leaves, "the game did not load the save");
      } break;

      // (This screen has a question of its own: whether it was the right one shows by where the game begins)
      case chooses:
        next (starts, { { pad_left, 0.6 }, { pad_a, 0.5 } });
        break;

      case starts:
        if (title && t > 20.0)
          again (leaves, "Chapter Select did not begin anything");

        else if (t > 3.0 && state.place == label && ! state.loading && SK_FAR_Game_Player () != nullptr && SK_FAR_DebugTools_PlayerLevel () > 0)
        {
          static constexpr const char* characters [] = { "PL/2B", "PL/9S", "PL/A2" };

          if (SK_FAR_DebugTools_HasToken (characters [std::clamp (quest.who, 0, 2)]) == 0)
            again (pauses, "it began as someone else");
          else
            next (raises);
        }

        else if (t > 120.0)
          again (pauses, std::format ("it did not begin {} but {}", label, state.place));
        break;

      case raises:
        if (quest.level > 0 && SK_FAR_DebugTools_PlayerLevel () < quest.level && t < 10.0)
        {
          if (now - m.press > 0.5)
          {
            m.press = now;
            SK_FAR_DebugTools_RaisePlayer (quest.level);
          }

          break;
        }

        scene.index = SK_FAR_DebugTools_SceneNamed (state.place);
        scene.label = std::format ("{} for {}{} as {}, level {}", state.place, scene.quests.ids.size () > 1 ? "side quests" : "side quest",
                                     [&] { std::string all; for ( const uint32_t id : quest.ids ) all += std::format (" q{:03x}", id); return all; } (),
                                       quest.who == 0 ? "2B" : quest.who == 1 ? "9S" : "A2", SK_FAR_DebugTools_PlayerLevel ());

        LimitTo (static_cast <float> (scene.runs [runner.run].rate));

        SK_LOGi0 (L"Scene runner: Chapter Select began %hs", scene.label.c_str ());

        runner.t0      = state.now;
        runner.dead_at = 0.0;
        runner.lost    = false;
        runner.bares   = runner.hard = 0;
        robot          = { };
        SK_FAR_RobotGear_Reset (0);

        Step (step_e::settle);
        break;

      // Out of the pause menu
      case backs:
        if (! menu && t > 1.0)
          next (pauses);
        else if (t > 20.0)
          again (pauses, "the pause menu did not close");
        else
          tap (1.2, pad_b);
        break;

      // Out of the title screen's menus: the last one asks as well
      case leaves:
        if (! title)
          next (pauses);
        else if (MenuAsks () && now - m.press > 0.8)
          next (agrees, { { pad_left, 0.6 }, { pad_a, 0.5 } });
        else if (t > 20.0)
          next (titled);
        else if (! MenuAsks ())
          tap (1.5, pad_b);
        break;
    }

    if (runner.step == step_e::menus)
      SK_FAR_DebugTools_RobotPad (buttons, 0.0f, 0.0f, 0.0f, 0.0f);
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

    if (runner.unaided)
      SK_FAR_RobotDodge_Frame (now, &robot.pos.x, std::format ("scene {} {} {}", runner.scenes [runner.scene].index, KindName (robot.aim.kind),
                                 robot.leap.begun != 0.0 ? "leaping" : robot.climb.begun != 0.0 ? "climbing" : robot.form == form_e::foot ? "" :
                                   std::format ("{} view {}", robot.form == form_e::mobile ? "mobile" : "fighter", robot.view)).c_str ());

    Robot (now, state);

    // The side quests it came for: done, and nothing more of them on the map
    if (! Sole ().empty ())
    {
      static double looked = 0.0;

      if (std::abs (now - looked) > 1.0)
      {
        looked = now;

        for ( const uint32_t quest : Sole () )
        {
          if (auto has = SK_FAR_DebugTools_Tokens (QuestName (quest).c_str ()); has != robot.states [quest])
          {
            std::string all;

            for ( const auto& h : has )
              all += (all.empty () ? "" : ", ") + h;

            Say (std::format ("side quest {}: the story has {} now, {:.0f} s into the run", QuestName (quest), all.empty () ? "nothing of it" : all, now - runner.since));

            robot.states [quest] = std::move (has);
          }

          if (robot.finished.contains (quest) || std::any_of (robot.errands.begin (), robot.errands.end (), [&](const auto& e) { return e.quest == quest; }) || ! Over (quest))
            continue;

          robot.taken   .insert (quest);
          robot.finished.insert (quest);
          run.done++;

          Say (std::format ("has finished side quest {}, {:.0f} s into the run", QuestName (quest), now - runner.since));
        }
      }

      if (std::all_of (Sole ().begin (), Sole ().end (), [](uint32_t quest) { return robot.finished.contains (quest); }))
        return EndRun (true, "");

      if (! robot.gave_up.empty ())
        return EndRun (false, robot.gave_up);
    }

    // On from its last save, as a player does who has got into a dead end: three times at most
    const auto from_save = [&](const char* which = "last")
    {
      if (! runner.fair || ! runner.keeps || ! Sole ().empty () || runner.scenes.size () >= (LastBody () ? 12U : 4U))
        return false;

      std::string error;

      runner.from = which;

      if (! GoOnFrom (error, true))
        return false;

      scene_s again;

      again.index = runner.saved;
      again.from  = runner.from;
      again.slot  = runner.slot;
      again.image = runner.image;
      again.world  = runner.world;
      again.branch = Branch ();
      again.hard   = runner.hard;
      again.poor   = runner.poor;
      again.runs.push_back ({ run.rate });
      runner.scenes.push_back (again);

      Say (std::format ("goes on from its last save, {}", runner.slot));

      return true;
    };

    // Through the story: on with the next playthrough
    if (std::exchange (robot.credits.done, false))
    {
      robot.credits.at = -10000.0;

      Say (std::format ("has seen an ending of the story ({})", runner.place));
      from_save ();

      return EndRun (true, "");
    }

    // (No other body to wake up in since the Bunker is gone: GAME OVER)
    if (runner.dead_at != 0.0 && LastBody () && now - runner.dead_at > 14.0)
    {
      from_save ();

      return EndRun (false, "died, and there is no other body any more: goes on from its last save");
    }

    // A side quest's level, once more after a death: the game brings the player back from the save that Chapter Select
    //   began with, and that has no experience.  2B was back at level 1, and lost the child she was to bring home
    if (const auto& quests = runner.scenes [runner.scene].quests; quests.level > 0 && ! state.loading && runner.control != 0.0 && now - runner.leveled > 2.0 && SK_FAR_Game_Player () != nullptr)
    {
      if (const int level = SK_FAR_DebugTools_PlayerLevel (); level > 0 && level < quests.level)
      {
        runner.leveled = now;

        Say (std::format ("is at level {} again: back to {}", level, quests.level));
        SK_FAR_DebugTools_RaisePlayer (quests.level);
      }
    }

    // Dead: over.  (Not at a scene's first moments: the health is not there yet)  Once it has saved, the
    //   game brings the player back at the last access point, and it goes on from there, up to ten times
    if (int hp = 1; runner.unaided && now - runner.since > 5.0 && ! state.loading)
    {
      const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

      if (player != 0 && Peek (player + obj_hp, hp))
      {
        if (hp > 0 && runner.dead_at != 0.0 && runner.control != 0.0)
        {
          Say (std::format ("is back at {} after {:.1f} s", Text (robot.pos), now - runner.dead_at));

          SK_FAR_DebugTools_Click (-1.0f, 0.0f);

          runner.dead_at = 0.0;
          runner.moved   = now;
          robot.aside.clear ();

          // (The places it had been to count again.  Killed on the round tower below the abandoned factory and put
          //   back to the corridor's start, it took them all for behind it, and ran up and down the first belt)
          robot.by_zone.clear ();

          AskAnew ();

          // Again and again with nothing to heal with, and no trader where it is brought back: on the Flooded City's
          //   giant a death leads back to the rail cannon, at sea.  It buys more this time
          //   (With money for more: a time sooner)
          if (runner.bares >= (SK_FAR_RobotGear_Money () >= 20000 ? 2 : 3) && std::exchange (runner.bares, 0) > 0)
          {
            const int died = run.died;

            // (Neither from here nor from where it has saved last)
            runner.poor.insert (runner.place);

            if (std::string error; runner.from = "last", GoOnFrom (error, true) && runner.slot.size () > 16)
              runner.poor.insert (runner.slot.substr (12, runner.slot.size () - 16));

            // (One with something in its bag, before any other.  At the top of the forest castle it had saved twice with an
            //   empty one, and the only way to a trader led over the bridge where A2 waits)
            if (from_save ("stocked") || from_save ("before") || from_save ())
            {
              runner.scenes.back ().hard = died;
              return EndRun (false, std::format ("died {} times, and had nothing left to heal with: goes back to buy more", died));
            }
          }
        }

        // (Nor with a player that is not set up yet: no level, no health at all, in the middle of the world.  After the fight
        //   of the two giants the next scene begins like that, and the robot went back to its save, in Pascal's village)
        else if (int most = 0; hp <= 0 && runner.dead_at == 0.0 && Peek (player + obj_hp + 4, most) && most > 0 && SK_FAR_DebugTools_PlayerLevel () > 0)
        {
          const auto        foe  = std::max_element (robot.enemies.begin (), robot.enemies.end (), [](const aim_s& a, const aim_s& b) { return a.most < b.most; });
          const std::string died = std::format ("died at {}, level {}{}", Text (robot.pos), SK_FAR_DebugTools_PlayerLevel (),
                                                  foe != robot.enemies.end () ? std::format (", the toughest enemy {:05x} with {} of {} health", foe->type, foe->hp, foe->most) : "");

          if (++run.died > 10 || (run.saved == 0 && runner.from.empty () && Sole ().empty ()))
          {
            EndRun (false, "the player " + died);
            return;
          }

          Say (std::format ("{}: hit by {}", died, SK_FAR_RobotDodge_Report (false)));

          runner.dead_at = now;
          SK_FAR_RobotGear_Died ();
          runner.bares   = SK_FAR_RobotGear_Healing () < 2 ? runner.bares + 1 : 0;
          runner.moved   = now;
          runner.fell    = robot.pos;
          runner.lost    = true;
          robot.body_tries = 0;
        }
      }
    }

    if (robot.digital_at != 0.0 && now - robot.digital_at > 2.0)
    {
      robot.digital_at = 0.0;
      SK_FAR_HackPlayer_WorldLeft ();
    }

    if (state.place != runner.place && ! (state.place.empty () || state.loading))
    {
      Say (std::format ("the story goes on to {}", state.place));
      ground.clear (0.0);
      seen_walls.clear ();
      gone_steps.clear ();
      ground.abyss = -1e9f;

      runner.place = state.place;
      runner.passed++;

      robot.visits.clear ();
      robot.by_zone.clear ();

      Protect ();

      // (Nothing to press there: the robot was at "New Game" already, among the saves)
      //   (The credits after the second of the endings C and D are called START too, phase F20h)
      if (runner.finale && runner.last_part && state.phase == 0xF00)
        return EndRun (true, "has played ending E, and is back at the title screen");

      if (runner.unaided && (state.place == "START" || state.place == "SIGNIN") && state.phase != 0xF20)
      {
        from_save ();
        return EndRun (false, "is back at the title screen");
      }

      // The story's own endings are A to E
      if (state.place.starts_with ("Ending_") && state.place.size () > 7 && state.place [7] > 'E')
      {
        if (runner.unaided)
          LearnEnding (now, state.place);

        from_save ();

        return EndRun (false, std::format ("ran into a joke ending ({})", state.place));
      }
    }

    // Not into ending E unless told to (ending:e): it asks for a few words to other players and sends them, and offers to
    //   delete every save.  What it sends is held back (HoldUploads), and the saves are copied: without a copy of each it stops
    //     here too.  (Phase F20h: the credits after the second of the endings C and D, in which the two Pods ask)
    if (state.phase == 0xF20 || state.phase == 0xF31 || state.place.starts_with ("350_CD_TrueEnd") || state.place.starts_with ("360_CD_TrueEnd") ||
        state.place == "BackTitle_True" || state.place == "BackTitle_FIN")
    {
      if (! runner.finale)
        return EndRun (true, std::format ("ending E begins ({}, phase {:x}): the robot does not play it", state.place, state.phase));

      if (! std::exchange (runner.last_part, true))
      {
        if (! (HoldUploads (true) && SavesCopied ()))
          return EndRun (false, "ending E begins, and either a save has no copy or what it sends can't be held back: stops here");

        Say (std::format ("ending E begins ({}, phase {:x}): every save has a copy, and nothing is sent", state.place, state.phase));
      }
    }

    const bool cutscene = SK_FAR_Game_CutscenePlaying () != 0;

    if (state.loading || cutscene || SK_FAR_Game_Player () == nullptr)
      runner.control = runner.trying = 0.0;

    else if (runner.control == 0.0)
      runner.control = now;

    // Through, once the player can walk again.  (The story can go on and leave the player standing there:
    //   at the Flooded City's gun, the next scene lost its flags, and nobody gave the control back.)
    //   (Here for a side quest: that is what counts.  On the way to who offers it, 2B walked into the story's next part)
    if (runner.passed >= runner.parts && Sole ().empty () && runner.control != 0.0 && now - runner.control > 1.0)
    {
      if (runner.trying == 0.0)
      {
        runner.trying   = now;
        runner.tried_at = robot.pos;
        runner.tries    = 0;
        runner.steps.clear ();
        runner.stepped.clear ();
        runner.pictured = false;
      }

      // A step is over.  Two in different directions were the stick's: the game moves the player as well,
      //   as a cutscene ends for one.
      else if (now - runner.trying > 0.9 * (runner.tries + 1))
      {
        const vec_s step = { robot.pos.x - runner.tried_at.x, 0.0f, robot.pos.z - runner.tried_at.z };
        const float len  = std::hypot (step.x, step.z);

        if (runner.tries < 66)
          runner.stepped += std::format ("{}{:.1f}{:+.1f}", runner.stepped.empty () ? "" : ", ", len, robot.pos.y - runner.tried_at.y);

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

        // Half a minute without a step: a picture of it, and what the game says about the player.  Then as long
        //   again: a talk that holds the player can go on for that long (30.2 s in scene 218, on a busy PC)
        if (now - runner.trying > 30.0 && ! runner.pictured)
        {
          const auto& f       = PlayerFields ();
          const auto  player  = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
          int32_t     fighter = -1, view = -1;

          if (player != 0 && f.fighter != 0)
          {
            Peek (player + f.fighter, fighter);
            Peek (player + f.view,    view);
          }

          runner.pictured = true;
          SK::SteamAPI::TakeScreenshot (SK_ScreenshotStage::BeforeOSD, false);

          Say (std::format ("the player has not walked for 30 s at {} (view {}, fighter {}): a picture of it is in Special K's Screenshots folder",
                              Text (robot.pos), view, fighter));
        }

        if (now - runner.trying > 60.0)
          return EndRun (true, std::format ("the player can not walk after it (steps of 0.9 s and more, m flat and up: {})", runner.stepped));
      }
    }

    if (state.moves != runner.moves || cutscene || state.loading)
    {
      runner.moves = state.moves;
      runner.moved = now;
    }

    // Another rate's run gets half as much time again as the first one took, and at least two minutes
    //   more, past the scene's limit if need be.  (The Copied City, Adam: 379 s at 60 FPS; at 144 the
    //     robot got to the fight 62 s later, and the 400 s ran out in it: called a soft-lock)
    double limit = runner.limit;

    double longest = 0.0;

    for ( size_t i = 0 ; i < runner.run ; ++i )
      longest = std::max (longest, scene.runs [i].finished ? scene.runs [i].secs : 0.0);

    if (longest > 0.0)
      limit = std::min (std::max (limit, longest + 120.0), longest * 1.5 + 45.0);

    // (Two minutes more once the story has gone on, for the cutscene and the player walking again: the
    //   Desert's run at 144 FPS went on 1.6 s before its 400 s were up, and was called a soft-lock)
    if (now - runner.since > limit + (runner.passed >= runner.parts ? 120.0 : 0.0))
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
  if (runner.step == step_e::idle && ! (pods.on || pods.down))
    return;

  std::scoped_lock lock (runner.lock);

  if (pods.on || pods.down)
    PodPrograms (Now ());

    // (Done with the scanner)
    if (robot.scans_was >= 0 && Now () - robot.scans_at > 1.5)
      SK_FAR_DebugTools_PodProgram (std::exchange (robot.scans_was, -1));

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
         ticks != runner.ticks || ticks == 0 || state.loading || SK_FAR_Game_CutscenePlaying () != 0 || Hacking () || robot.save.step != 0 || runner.step == step_e::menus || SK_FAR_RobotGear_Busy () )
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

  if (runner.step != step_e::play && runner.step != step_e::menus)
    SK_FAR_DebugTools_RobotPad (confirm ? runner.close : 0, 0.0f, 0.0f, 0.0f, 0.0f);

  switch (runner.step.load ())
  {
    case step_e::menus:
      Menus (now, state);
      break;

    case step_e::between:
      if (runner.scene < runner.scenes.size () && runner.scenes [runner.scene].quests.chapter >= 0)
      {
        if (since < 2.0)
          break;

        menus         = { };
        menus.since   = now;
        runner.ending = false;

        Step (step_e::menus);
        break;
      }

      if (runner.from == "here" && runner.scene < runner.scenes.size ())
      {
        scene_s& scene = runner.scenes [runner.scene];

        if (state.loading || state.place.empty ())
        {
          if (since > 20.0)
            EndAll ("The game is in no part of the story");

          break;
        }

        if (scene.index = SK_FAR_DebugTools_SceneNamed (state.place); scene.index < 0)
          return EndAll ("The game is in no known part of the story");

        scene.label = state.place;

        LimitTo (static_cast <float> (runner.scenes [runner.scene].runs [runner.run].rate));

        runner.t0      = state.now;
        runner.dead_at = 0.0;
        runner.lost    = false;
        robot          = { };
        SK_FAR_RobotGear_Reset (runner.hard);

        Step (step_e::settle);
        break;
      }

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

      if (! scene.image.empty ())
      {
        runner.from  = scene.from;
        runner.slot  = scene.slot;
        runner.image = scene.image;
        runner.world = scene.world;
      }

      runner.bares = 0;
      runner.hard  = scene.hard;
      runner.poor  = scene.poor;

      LimitTo (static_cast <float> (scene.runs [runner.run].rate));

      Protect ();

      runner.t0      = state.now;
      runner.dead_at = 0.0;
      runner.lost    = false;
      robot          = { };
      SK_FAR_RobotGear_Reset (runner.hard);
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
      //   Fair: as a new game begins.  But with the save's settings (its part from 3974Ch on: the
      //     difficulty, the sound, the camera, what each button does): all of them 0, the game is on Easy
      //       and the jump and the dodge are on no button
      std::string image = runner.image;

      if (runner.fair && runner.from.empty ())
      {
        constexpr size_t first = 0x3974C, last = 0x39904;

        if (image = SK_FAR_DebugTools_NewGameImage (); image.size () != runner.image.size ())
          image.assign (runner.image.size (), '\0');

        if (runner.image.size () >= last)
          image.replace (first, last - first, runner.image, first, last - first);
      }

      SK_FAR_DebugTools_QueueSaveImage (image, ! (runner.from.empty () || runner.slot.find ("BackTitle_") != std::string::npos));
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
      runner.last_part = false;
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

void
SK_FAR_SceneRunner_PodProgram (int program)
{
  const auto& f      = PlayerFields ();
  const auto  player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

  if (player == 0 || f.asked == 0 || f.program == 0)
    return;

  Poke (player + f.program, program);
  Poke (player + f.asked,   program != 0 ? 1 : 0);
}

// Every entity there is, for the move test
void
SK_FAR_SceneRunner_Each (void (*each) (uint32_t handle, uintptr_t obj, uint32_t id, void* user), void* user)
{
  Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id) { each (handle, obj, id, user); });
}

// ... with its name and class, for the hacking player
void
SK_FAR_SceneRunner_EachEntity (void (*each) (const SK_FAR_Entity& e, void* user), void* user)
{
  Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id, uintptr_t info)
  {
    SK_FAR_Entity e = { handle, id, obj, ClassOf (obj).c_str (), { } };

    PeekBytes (info + 8, e.name, sizeof (e.name) - 1);

    each (e, user);
  });
}

bool
SK_FAR_SceneRunner_Hacking (void)
{
  return Hacking ();
}

// For the robot in a digital world: the first thing in the way from one place to another, and whether it is a wall no one sees
bool
SK_FAR_SceneRunner_Ray (const float from [3], const float to [3], float hit [3], float normal [3], bool* wall)
{
  vec_s h, n;

  if (RayFunction () == nullptr || ! Ray ({ from [0], from [1], from [2] }, { to [0], to [1], to [2] }, &h, &n))
    return false;

  hit    [0] = h.x; hit    [1] = h.y; hit    [2] = h.z;
  normal [0] = n.x; normal [1] = n.y; normal [2] = n.z;

  if (wall != nullptr)
    *wall = (ray_surface & 0xFF) == 3 || ray_surface == 0x1600007F;

  return true;
}

// ... whether a wall of its stage is between two places, whatever else stands there.  (The black cubes count as a wall no one sees)
bool
SK_FAR_SceneRunner_StageWall (const float from [3], const float to [3])
{
  if (RayFunction () == nullptr)
    return false;

  vec_s       at  = { from [0], from [1], from [2] }, h, n;
  const vec_s b   = { to   [0], to   [1], to   [2] };
  const float all = std::hypot (b.x - at.x, b.z - at.z), dx = (b.x - at.x) / std::max (all, 0.01f), dz = (b.z - at.z) / std::max (all, 0.01f);

  for (int i = 0; i < 24 && Ray (at, b, &h, &n); ++i)
  {
    if (ray_surface == 0x1600007F)
      return true;

    at = { h.x + dx * 0.05f, at.y, h.z + dz * 0.05f };

    if ((b.x - at.x) * dx + (b.z - at.z) * dz <= 0.0f)
      break;
  }

  return false;
}

// ... the markers and the zones the story waits for
void
SK_FAR_SceneRunner_Zones (void (*each) (const float pos [3], uint32_t id, void* user), void* user)
{
  for ( const auto* list : { &robot.zones, &robot.goals } )
  {
    for ( const auto& a : *list )
    {
      const float pos [3] = { a.pos.x, a.pos.y, a.pos.z };
      each (pos, a.id, user);
    }
  }
}

// ... a line for the report
void
SK_FAR_SceneRunner_Say (const std::string& line)
{
  Say (line);
}

// ... which run this is
void
SK_FAR_SceneRunner_Run (int& scene, int& run, float& rate)
{
  if (runner.scene >= runner.scenes.size () || runner.run >= runner.scenes [runner.scene].runs.size ())
    return;

  const auto& s = runner.scenes [runner.scene];

  scene = s.index;
  run   = static_cast <int> (runner.run) + 1;
  rate  = static_cast <float> (s.runs [runner.run].rate);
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
    static const char* const steps [] = { "idle", "leaving the last scene", "starting", "waiting for the loading", "loading", "playing", "between runs", "in the menus" };

    const auto state = SK_FAR_EventTimeline_State ();

    std::string out = std::format ( "Scene {} of {}, run {}: {} for {:.0f} s, {}, {} parts passed, quiet for {:.0f} s\n",
                                      runner.scene + 1, runner.scenes.size (), runner.run + 1,
                                        steps [static_cast <int> (runner.step.load ())], Now () - runner.since, state.place, runner.passed,
                                          Now () - runner.moved );

    out += std::format ( "The player at {}, {}, goes for {} at {}\nWaits: {}\n", Text (robot.pos),
                           SK_FAR_Game_Player () != nullptr ? "in control" : "not in control", KindName (robot.aim.kind),
                             Text (robot.aim.pos), SK_FAR_EventTimeline_Waits () );

    out += std::format ( "Its way: {}, {} steps, at {}, {} places, {} rays, {:.0f} ms, {:.0f} s old, {} open, to {}; {} lines count, stuck for {:.1f} s\n",
                           way.state == way_s::none ? "none" : way.state == way_s::looking ? "looking" : "found", way.path.size (), way.at, way.spots.size (), way.rays, way.secs * 1000.0,
                             way.begun == 0.0 ? 0.0 : Now () - way.begun, way.open.size (), Text (way.to), way.lanes.size (), robot.stuck_at == 0.0 ? 0.0 : Now () - robot.stuck_at );

    out += std::format ("Chosen by {}, held to a line {:.0f} s ago", chose_at, Now () - robot.held_at);

    for ( const auto& z : robot.zones )
    {
      const auto l = robot.by_zone.find (z.id);

      out += std::format ( "; zone {:08x}, {:.1f} m away, {:.1f} m at the least, in it {:.1f} m, {:.1f} m at first", z.id, Flat (z.pos, robot.pos),
                             l != robot.by_zone.end () ? l->second.least : -1.0f, z.inner, l != robot.by_zone.end () ? l->second.first : -1.0f );
    }

    for ( const auto& e : robot.errands )
      out += std::format ("\nside quest {}: mark {:08x}, kind {}, at {}, {:.0f} m away, {:.1f} m wide", QuestName (e.quest), e.id, e.what, Text (e.pos), Flat (e.pos, robot.pos), e.radius);

    for ( const auto& [quest, has] : robot.states )
    {
      out += "\n" + QuestName (quest) + ":";

      for ( const auto& h : has )
        out += " " + h;
    }

    out += "\n" + SK_FAR_HackPlayer_WorldState ();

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

    for ( const auto& e : robot.errands )
      out += std::format ( "side quest {}, {} {:08x} at {}, {:.1f} m, radius {:.0f}\n", QuestName (e.quest),
                             e.what == errand_s::offered ? "offered" : e.what == errand_s::objective ? "objective" : "report", e.id, Text (e.pos), Flat (e.pos, robot.pos), e.radius );

    for ( const auto& t : robot.traders )
      out += std::format ("a mark {:x} on the map, {:08x} at {}, {:.1f} m, of {:08x}{}\n", t.what, t.id, Text (t.pos), Flat (t.pos, robot.pos), t.name, robot.names.contains (t.name) ? "" : " (not there)");

    out += SK_FAR_RobotGear_Status () + "\n";

    int answers = 0, at = 0;

    if (TalkAsks (answers, at))
      out += std::format ("a talk asks to choose: {} answers, the cursor on {}\n", answers, at);

    out += std::format ("saving is {}possible here\n", CanSave () ? "" : "not ");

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
    runner.still  = 0.0;
    runner.save   = 0;
    runner.unaided = false;
    runner.dodges  = true;
    runner.fair    = false;
    runner.finale  = false;
    runner.errands = 0;
    runner.keeps   = false;
    runner.bares   = runner.hard = 0;
    runner.poor.clear ();
    runner.own .clear ();
    runner.from.clear ();
    runner.base = "BackTitle_CD";
    runner.presses.clear ();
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
      // slot:1 (the first save slot's world, player and buttons: each slot has its own gamepad layout)
      else if (w.starts_with ("slot:"))  runner.save  = std::clamp (atoi (w.c_str () + 5), 0, 3);
      // still:120 (the robot stands and presses nothing for the first 120 s of each run: what the scene
      //   does on its own, as when a player waits.  The Bunker's radio talk at 120 FPS)
      else if (w.starts_with ("still:")) runner.still = std::clamp (atof (w.c_str () + 6), 0.0, 3600.0);

      // press:22.0:b (while still: B 22 s after the start, as the robot taps at a prompt: every 1.2 s
      //   for 5 s.  What the robot did, one thing at a time)
      else if (w.starts_with ("press:"))
      {
        if (const auto what = Split (w.substr (6), ':'); what.size () == 2)
        {
          const uint32_t bits = what [1] == "a" ? pad_a : what [1] == "b" ? pad_b : what [1] == "x" ? pad_x : 0;

          if (bits != 0)
            runner.presses.push_back ({ atof (what [0].c_str ()), bits });
        }
      }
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

      // unaided: never put anywhere, it finds its own way or gets stuck
      else if (w == "unaided")          runner.unaided = true;
      else if (w == "nododge")          runner.dodges  = false;
      else if (w == "fair")             runner.fair    = runner.unaided = true;

      // errands, errands:2 (takes on side quests on its way); save (saves the game in each part)
      else if (w == "errands" || w.starts_with ("errands:"))
        runner.errands = w.size () > 8 ? std::clamp (atoi (w.c_str () + 8), 0, 50) : 1;

      else if (w == "save")             runner.keeps   = true;

      // ending:e (on into it, to the end: it deletes every save, and the runner puts them back)
      else if (w == "ending:e")         runner.finale  = true;

      // quest:640:24:2b[:<level>[:<money>[:<item>x<how many>,...]]] (side quests, with + between them, from an entry of the
      //   game's Chapter Select: see Menus), base:1227_1203 (the robot's save they begin with, by a part of its name)
      else if (w.starts_with ("base:") && w.size () > 5)
        runner.base = w.substr (5);

      else if (w.starts_with ("quest:"))
      {
        const auto what = Split (w.substr (6), ':');

        if (what.size () < 3)
          return false;

        scene_s scene;

        for ( const auto& id : Split (what [0], '+') )
          scene.quests.ids.push_back (strtoul (id.c_str () + (id.starts_with ("q") ? 1 : 0), nullptr, 16));

        // (Or quest:130:here:9s, on with one from where the player stands in the game that is on, as after a new build of FAR)
        if (what [1] == "here")
          runner.from = "here";

        scene.quests.chapter = what [1] == "here" ? -1 : atoi (what [1].c_str ());
        scene.quests.who     = what [2] == "9s" ? 1 : what [2] == "a2" ? 2 : 0;

        if (what.size () > 3)
          scene.quests.level = std::clamp (atoi (what [3].c_str ()), 0, 99);

        if (what.size () > 4 && ! what [4].empty () && what [4] != "-")
          scene.quests.money = std::clamp (atoi (what [4].c_str ()), 0, 9999999);

        if (what.size () > 5)
        {
          for ( const auto& item : Split (what [5], ',') )
            if (int id = 0, count = 0; sscanf (item.c_str (), "%dx%d", &id, &count) == 2 && id >= 0 && count > 0)
              scene.quests.goods.push_back ({ id, std::min (count, 99) });
        }

        if (runner.scenes.empty ())
        {
          runner.rates = { 60 };
          runner.limit = 2400.0;
          runner.quiet = 240.0;
        }

        runner.fair    = runner.unaided = true;
        runner.errands = std::max (runner.errands, static_cast <int> (scene.quests.ids.size ()));
        runner.scenes.push_back (std::move (scene));
      }

      // story (after a quest:... on with the story while the map has nothing of it)
      else if (w == "story" && ! runner.scenes.empty ())
        runner.scenes.back ().quests.story = true;

      // from:last, from:1225_1256 (goes on from a save the robot made, by how its name begins), from:here
      else if (w.starts_with ("from:") && w.size () > 5)
      {
        runner.from = w.substr (5);
        runner.scenes.emplace_back ();
      }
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
  const char* usage = "scenes run <n>[,<n>...] [rates:60,60,120] [off:routeends,sceneends,all] [parts:<n>] [limit:<s>] [quiet:<s>] [slot:<1-3>]"
                      " [unaided (finds its own way, never put anywhere) | fair (unaided, level 1, can die)] [nododge]"
                      " [errands[:<n>] (takes on side quests)] [save (saves the game in each part and at new access points, put back at the end)]"
                      " [quest:<id>[+<id>...]:<chapter>:<2b|9s|a2>[:<level>[:<money>[:<item>x<n>,...]]] (side quests from Chapter Select) [base:<save>]]"
                      " [from:last|<name>|here (instead of <n>: goes on from a save the robot made, logs\\robot_saves, or from where the player is)]"
                      " [watch:em<class>[:<s to leave it alone>|:hit] [uneven:<ms>] [hitch:<s>:<ms>] [fields:<offset>,...]]"
                      " [boss[:em<class>][:<s to watch it>] [cut:<s>] [nohit] [quarters:<n>]]"
                      " | scenes stop | scenes status | scenes look | scenes things [<m>] | scenes acts [all] | scenes way <x> <y> <z>"
                      " | scenes ray <x> <y> <z> <x> <y> <z> | scenes floors <x> <y> <z> <x> <y> <z> | scenes ladders | scenes attacks"
                      " | scenes pods on|off|<program>";

  const auto        words = Split (args, ' ');
  const std::string what  = words.empty () ? "status" : words [0];

  std::scoped_lock lock (runner.lock);

  const bool idle = runner.step == step_e::idle;

  if (what == "stop")
  {
    runner.stop = ! idle;
    return idle ? "No scene is run" : "Stopping";
  }

  // The lines of the scripts' cameras, and where each counts
  if (what == "lines")
  {
    std::string out = std::format ("{} lines, {} count\n", path_curves.size (), lanes.size ());

    for ( const auto& l : lanes )
    {
      out += std::format ("{} {}: {} places, {} to {};", ClassOf (l.curve - 0xE8), SK_FAR_DebugTools_HashName (l.id), l.points.size (), Text (l.points.front ()), Text (l.points.back ()));

      float round_ = 0.0f;
      Peek (l.curve - 0xE8 + 0x264, round_);

      out += std::format (" at {:x}, {:.1f} m,", l.curve - 0xE8, round_);

      for ( const auto& b : l.loose )
        out += std::format (" nobody held at {} +- {:.1f} {:.1f} {:.1f};", Text (b.pos), std::hypot (b.half [0][0], b.half [0][1], b.half [0][2]),
                              std::hypot (b.half [1][0], b.half [1][1], b.half [1][2]), std::hypot (b.half [2][0], b.half [2][1], b.half [2][2]));

      for ( const auto& b : l.boxes )
      {
        const auto len = [&](int k) { return std::sqrt (b.half [k][0] * b.half [k][0] + b.half [k][1] * b.half [k][1] + b.half [k][2] * b.half [k][2]); };

        out += std::format (" zone {} +- {:.1f} {:.1f} {:.1f} along {:.2f} {:.2f};", Text (b.pos), len (0), len (1), len (2), b.half [0][0] / std::max (len (0), 0.01f), b.half [0][2] / std::max (len (0), 0.01f));
      }

      out += "\n";
    }

    // (All of them, those left out too)
    for ( const auto& c : path_curves )
    {
      struct { uintptr_t data = 0, count = 0; } shapes;
      vec_s                                     p, near_;

      Peek     (c.act + 0x4C8, shapes);
      LineNear (c.act + 0xE8, robot.pos, near_);

      const auto points = LinePlaces (c.act + 0xE8, robot.pos);

      if (uintptr_t shape = 0; shapes.count != 0 && shapes.count <= 64 && Peek (shapes.data, shape))
        Peek (shape + 0x40, p);

      out += std::format ("  {} {} at {:x}: {}, {} places now, nearest {}, {} shapes, the first at {}\n", ClassOf (c.act), SK_FAR_DebugTools_HashName (c.id), c.act,
                            c.on ? "on" : "off", points.size (), Text (near_), shapes.count, Text (p));
    }

    const auto path = std::filesystem::path (SK_GetConfigPath ()) / L"logs" / L"far_lines.txt";

    if (FILE* f = _wfopen (path.c_str (), L"wb"); f != nullptr)
    {
      fwrite (out.data (), 1, out.size (), f);
      fclose (f);
    }

    return out.substr (0, out.find ('\n')) + ": logs\\far_lines.txt";
  }

  // The line the game holds the player to
  if (what == "line")
  {
    std::string said = Held () ? "Held" : "Not held";

    if (float x = 0.0f, z = 0.0f; RailWay (x, z))
      said += std::format (", it goes {:.2f} {:.2f}", x, z);

    std::scoped_lock hold (held_line.lock);

    said += std::format (" ({} lines in the scripts, {} known)", path_curves.size (), held_line.all.size ());

    if (held_line.points.empty ())
      return said + ", the line is not known";

    return said + std::format ("; {} places from {} to {}, the player is {:.1f} m from it; the way was looked for with {} of them", held_line.points.size (),
                                 Text (held_line.points.front ()), Text (held_line.points.back ()), LineOff (held_line.points, robot.pos), way.rail.size ());
  }

  // Pod programs, one after another
  if (what == "pods")
  {
    const auto& f = PlayerFields ();

    if (f.asked == 0 || f.program == 0)
      return "Not found in this version of the game";

    if (words.size () > 1)
    {
      pods.only = std::clamp (atoi (words [1].c_str ()), 0, 24);
      pods.on   = pods.only != 0 || words [1] == "on";
    }

    return std::format ("Pod programs: {}, {} asked for", ! pods.on ? "off" : pods.only != 0 ? std::format ("number {}", pods.only) : "all in turn", pods.count);
  }

  // The attacks the robot sees (unaided)
  if (what == "attacks")
    return SK_FAR_RobotDodge_List ();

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
        level = (id >> 16) == 2 ? EnemyLevel (obj) : 0;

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
    size_t            shown = 0, count = 0;
    const std::string out   = ActsText (words.size () > 1 && words [1] == "all", false, shown, count);

    if (count == 0)
      return "No level scripts";

    // (Too long for a console)
    const auto path = std::filesystem::path (SK_GetConfigPath ()) / L"logs" / L"far_acts.txt";

    if (FILE* f = _wfsopen (path.c_str (), L"wb", _SH_DENYWR); f != nullptr)
    {
      fputs  (out.c_str (), f);
      fclose (f);
    }

    return std::format ("{} of {} scripts: logs\\far_acts.txt", shown, count);
  }

  if (what == "look")
    return idle ? LookAround () : "Scenes are run (scenes status)";

  if (what == "ladders")
  {
    std::set <uint32_t> none;
    std::string         out;

    ScanLevelScripts (none);

    if (! robot.rungs.empty ())
      AddRungs ();

    for ( const auto& l : ladders )
      out += std::format ("from {} to {}, within {:.2f} m\n", Text (l.low), Text (l.top), l.reach);

    return out.empty () ? "None" : out;
  }

  // Every floor and wall the player meets in a box: down a column each metre, eight floors at most, and
  //   from each to its next four places at chest height (logs\far_floors.tsv)
  if (what == "floors" && words.size () >= 7)
  {
    float p [6] = { };

    for ( int i = 0 ; i < 6 ; ++i )
      p [i] = static_cast <float> (atof (words [1 + i].c_str ()));

    if (RayFunction () == nullptr || (p [3] - p [0]) * (p [5] - p [2]) > 20000.0f)
      return "Too large";

    FILE* f = _wfopen ((std::filesystem::path (SK_GetConfigPath ()) / L"logs" / L"far_floors.tsv").c_str (), L"w");

    if (f == nullptr)
      return "No file";

    const uint32_t kinds = std::exchange (ray_kinds, 1U);
    int            count = 0;

    fputs ("x\ty\tz\tnormal y\twalls +x -x +z -z\n", f);

    for ( float x = p [0] ; x <= p [3] ; x += 1.0f )
      for ( float z = p [2] ; z <= p [5] ; z += 1.0f )
      {
        float y = p [4];

        for ( int n = 0 ; n < 8 && y > p [1] ; ++n )
        {
          vec_s hit, normal;

          if (! Ray ({ x, y, z }, { x, p [1], z }, &hit, &normal))
            break;

          y = hit.y - 0.3f;

          if (normal.y < 0.3f)
            continue;

          const vec_s chest { x, hit.y + 0.9f, z };

          fprintf ( f, "%.1f\t%.2f\t%.1f\t%.2f\t%d%d%d%d\n", x, hit.y, z, normal.y, Ray (chest, { x + 1.0f, chest.y, z }), Ray (chest, { x - 1.0f, chest.y, z }),
                       Ray (chest, { x, chest.y, z + 1.0f }), Ray (chest, { x, chest.y, z - 1.0f }) );
          count++;
        }
      }

    ray_kinds = kinds;
    fclose (f);

    return std::format ("{} floors: logs\\far_floors.tsv", count);
  }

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

  // Why the robot does not leap from one place to another
  if (what == "leap" && words.size () >= 7)
  {
    float v [6] = { };

    for ( int i = 0 ; i < 6 ; ++i )
      v [i] = static_cast <float> (atof (words [1 + i].c_str ()));

    // (As the search for a way sees it)
    struct kinds_s { uint32_t was = std::exchange (ray_kinds, 1U); ~kinds_s (void) { ray_kinds = was; } } kinds;

    const vec_s a { v [0], v [1], v [2] }, b { v [3], v [4], v [5] };
    vec_s       hit, normal;
    const float d   = Flat (a, b), top = LeapHeight (d + 1.0f), ux = (b.x - a.x) / std::max (d, 0.01f), uz = (b.z - a.z) / std::max (d, 0.01f);

    if (! Ray ({ b.x, a.y + std::max (top, d >= hurl_from ? HurlHeight (d + 1.0f) : top) + 0.4f, b.z }, { b.x, a.y - 30.0f, b.z }, &hit, &normal))
      return "No ground there";

    const uint32_t surface = ray_surface;
    const bool     hurl   = d >= hurl_from && hit.y - a.y > top - 0.2f;
    const bool     stands = Stands (hit), clear = LeapClear (a, hit, std::max (d, 0.01f), 3.95f, hurl), behind = Behind (hit, ux, uz), seen = SeenWall (a, hit, 3.0f, 6.0f);

    float along = 0.0f;
    const bool rail = RailTurn (a, along);

    return std::format ( "{}Lands at {}, {:.1f} m up (at most {:.1f}), slope {:.2f}, surface {:x}: {}, room {:.2f}, the air is {}, {}a wall no one sees, {}a wall seen before; {}, {:.1f} and {:.1f} m beside it, walls {:.0f}",
                           hurl ? "Thrown by the Pod.  " : "", Text (hit), hit.y - a.y, (d >= hurl_from ? std::max (top, HurlHeight (d + 1.0f)) : top) - 0.2f, normal.y, surface, stands ? "stands" : "does not stand", Room (hit), clear ? "clear" : "not clear at " + Text (leap_hit),
                             behind ? "behind " : "not behind ", seen ? "over " : "not over ", rail ? std::format ("on a line that goes {:.2f} {:.2f}", std::cos (along), std::sin (along)) : "on no line",
                               way.rail.empty () ? 0.0f : RailOff (a), way.rail.empty () ? 0.0f : RailOff (hit), Walled (a, hit) );
  }

  // The way to a place from here
  // The steps from a place, or from where the player stands, to the eight around it, and why not
  if (what == "steps")
  {
    vec_s a, cam, look;

    SK_FAR_DebugTools_RobotSees (&a.x, &cam.x, &look.x);

    if (words.size () >= 4)
      a = { static_cast <float> (atof (words [1].c_str ())), static_cast <float> (atof (words [2].c_str ())), static_cast <float> (atof (words [3].c_str ())) };

    const bool  was = std::exchange (runner.unaided, true);
    std::string out = "From " + Text (a) + "\n";

    if (idle)
      ground.clear (0.0);

    float off = 0.0f;

    if (const lane_s* lane = way.lanes.empty () ? nullptr : LaneAt (a, &off); lane != nullptr)
      out += std::format ("held to the line #{:08X}, {:.1f} m beside it\n", lane->id, off);

    for ( int i = 0 ; i < 8 ; ++i )
    {
      const float angle = static_cast <float> (i) * 0.7853982f, x = a.x + std::cos (angle), z = a.z + std::sin (angle);

      std::string why;
      spot_s      to;

      step_why      = &why;
      const bool ok = StepTo (a, x, z, to);
      step_why      = nullptr;

      if (OffRail (a, to.pos))
        why += way.lanes.empty () ? " off-the-rail" : " off-the-line";

      if (const lane_s* lane = way.lanes.empty () ? nullptr : LaneAt (to.pos, &off); lane != nullptr)
        why += std::format (" #{:08X} {:.1f} m", lane->id, off);

      if (SeenWall (a, to.pos, 0.3f, 1.6f))
        why += " wall-seen-before";

      if (EndsBetween (a, to.pos))
        why += " an-ending";

      if (const float w = Walled (a, to.pos); w > 0.0f)
        why += std::format (" walls {:.0f}", w);

      out += std::format ("({:.1f} {:.1f}): {} at {:.2f}, room {:.2f}{}\n", x, z, ok ? to.jump ? "with a jump" : "goes" : "no", to.pos.y, Room (to.pos), why);
    }

    runner.unaided = was;
    return out;
  }

  // flood <x y z> <to x y z>: every place the path search gets to from there, leaps and all, whatever the player can reach now;
  //   flood on: goes on with it.  8 s at a time, the game stands still for them
  if (what == "flood" && words.size () >= 2)
  {
    static bool looks = false;

    if (! idle)
      return "Scenes are run (scenes status)";

    const bool was = std::exchange (runner.unaided, true);

    if (words.size () >= 7)
    {
      SK_FAR_DebugTools_RobotSees (&robot.pos.x, &robot.cam.x, &robot.look.x);

      for ( int i = 0 ; i < 3 ; ++i )
        (&robot.pos.x) [i] = static_cast <float> (atof (words [1 + i].c_str ()));

      ground.clear (Now ());
      ground.abyss = -1e9f;
      way.bad.clear ();
      way.missed.clear ();
      lanes.clear ();

      robot.aim      = { };
      robot.aim.kind = aim_e::goal;

      StartWay ({ static_cast <float> (atof (words [4].c_str ())), static_cast <float> (atof (words [5].c_str ())), static_cast <float> (atof (words [6].c_str ())) });

      way.leg_from = 100000000;
      way.most     = 600000;
      way.drop     = 60.0f;
      ground.begun = Now () + 1e6;
      looks        = true;
    }

    if (looks && way.state == way_s::looking)
      LookForWay (8000.0);

    runner.unaided = was;

    float nearest = 1e9f;
    vec_s at;

    for ( const auto& s : way.spots )
      if (const float d = Left (s.pos); d < nearest)
      {
        nearest = d;
        at      = s.pos;
      }

    if (FILE* f = _wfopen ((std::filesystem::path (SK_GetConfigPath ()) / L"logs" / L"far_flood.tsv").c_str (), L"w"); f != nullptr)
    {
      fputs ("x\ty\tz\tfrom\tcost\tleap\n", f);

      for ( const auto& s : way.spots )
        fprintf (f, "%.2f\t%.2f\t%.2f\t%d\t%.0f\t%d\n", s.pos.x, s.pos.y, s.pos.z, s.from, s.cost, s.leap ? 1 : 0);

      fclose (f);
    }

    return std::format ( "{}: {} places, {} open, {:.1f} s; nearest {}, {:.1f} m left; logs\\far_flood.tsv",
                           way.state == way_s::looking ? "goes on" : way.whole ? "found" : "none", way.spots.size (), way.open.size (), way.secs, Text (at), nearest );
  }

  if (what == "way" && words.size () >= 4)
  {
    if (! idle)
      return "Scenes are run (scenes status)";

    SK_FAR_DebugTools_RobotSees (&robot.pos.x, &robot.cam.x, &robot.look.x);

    ground.clear (0.0);
    ground.abyss = -1e9f;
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

  if (! CopySaves (error) || ! (runner.from.empty () || GoOnFrom (error)))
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
  runner.saved_invulnerable = SK_FAR_DebugTools_Invulnerable (! boss.on && ! runner.unaided);
  runner.saved_health       = SK_FAR_DebugTools_KeepHealth   (  boss.on || ( runner.unaided && ! runner.fair));
  runner.report             = std::filesystem::path (SK_GetConfigPath ()) / L"logs" / L"far_scene_runner.txt";
  runner.scene              = 0;
  runner.run                = 0;
  runner.stop               = false;

  runner.last.clear ();

  if (! HoldUploads (true))
    Write ("The game's uploads could not be held back in this build: a death goes out to other players\n");

  SK_FAR_Input_HoldPartnerPrompt (true);
  SK_FAR_EventTimeline_Force     (true);

  SYSTEMTIME t;
  GetLocalTime (&t);

  Write (std::format ( "\n######## {:04}-{:02}-{:02} {:02}:{:02}  scenes {}\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, args ));

  Write ( runner.world.empty () ? std::string ("No save was found: a run may find doors open and scripts done from the one before it\n")
                                : std::format ("Every run starts with the world and the player (level, chips, weapons) as {} has them\n", runner.slot) );

  HookPathViews ();
  Step (step_e::between);

  return std::format ( "{} scenes, {} runs each; the saves are copied to {}", runner.scenes.size (), runner.rates.size (),
                         SK_WideCharToUTF8 (runner.copy.wstring ()).c_str () );
}
