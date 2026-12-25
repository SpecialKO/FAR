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

  constexpr uint32_t state_goal    = 0xBBE63B84,  // An objective marker that is shown
                     state_mark    = Crc ("ICON_VISIBLE"), // ... a side quest's, or a shop's
                     state_wait    = Crc ("WAIT"),
                     state_outside = Crc ("OUTSIDE"),
                     event_hit     = Crc ("HIT"),
                     event_inside  = Crc ("INSIDE"),
                     event_talk    = Crc ("ON_TALK");

  constexpr ptrdiff_t obj_pos   = 0x50,
                      obj_turn  = 0x60,          // how it is turned: a quaternion (x y z w)
                      obj_id    = 0x5B8,
                      obj_level = 0x594,         // an enemy's level (the enemy sweep's)
                      obj_flags = 0x598,         // 80000h: a peaceful one
                      obj_name  = 0x66C,
                      obj_state = 0x670,         // ... and its step
                      obj_hp    = 0x858,
                      obj_alert = 0x5F40;

  // Where a run comes from: the park (phase 100h), or the factory's priests (200h) if it plays in 100h
  constexpr int       away_first = 48, away_second = 120;

  constexpr uint32_t  access_id = 0xF1000;         // an access point (Ba1000) ...
  constexpr uint32_t  access_at = 0xACCE5500;      //   and the numbers of the places to use one from (AccessPoint)
  constexpr uint32_t  chest_id  = 0xF0410;         // a chest (Ba0410); what is in it lies there as an item of its own
  constexpr uint32_t  bridge_id = 0xF0100;         // a footbridge that hangs over its gap until it is shot down
  constexpr uintptr_t bridge_hp = 0xC6C;           //   its health
  constexpr uint32_t  pad_a = 0x1000, pad_b = 0x2000, pad_x = 0x4000, pad_rb = 0x0200, pad_lt = 0x10000, pad_rt = 0x20000;
  constexpr uint32_t  pad_up = 0x0001, pad_down = 0x0002, pad_right = 0x0008, pad_start = 0x0010;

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
  };

  // A side quest's marker on the map (HapMultiMarkLocationAction)
  struct errand_s
  {
    enum what_e { offered = 3, objective = 4, report = 5 };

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
    std::set <uint32_t>                put_to;          // ... and to which markers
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
    int                       save   = 0;       // the save slot the runs start with, 1-3 (0: the newest save)
    double                    still  = 0.0;     // the robot does nothing for so long at the start of each run (s)
    bool                      unaided = false;  // FAR never puts the player anywhere: the robot gets there itself, or not
    bool                      dodges  = true;   // ... and keeps out of the way of attacks (robot_dodge.cpp)
    bool                      fair    = false;  // ... from level 1, losing health, using what it finds to heal; dead is dead
    int                       errands = 0;      // ... and takes on so many side quests on its way
    bool                      keeps   = false;  // ... and saves the game in each part of the story, where that is possible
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
    double   blind_said = 0.0;             // the blind time it said it presses B in
    vec_s    halted;                       // unaided: where something was in its way ...
    double   halted_at  = 0.0;             // ... when last, and how often within 5 m of there
    int      halted_times = 0;
    double   lost_at    = 0.0;             // unaided: when it took a picture of where it finds no way last
    double   stuck_at = 0.0, side_until = 0.0, hold_until = 0.0, fight_at = 0.0;
    double   below    = 0.0;               // when its next place was last no higher than it can jump
    double   fight_since = 0.0;            // when it went for the enemy it aims at
    double   setup_at = 0.0;               // when the Bunker's settings with 9S began (see Robot)
    double   setup_tl = 0.0, setup_seen = 0.0; // the timeline's clock then, and when it last looked at the signals
    bool     setup_done = false;           // the script's SUICIDE_SETUP_DONE came: only B from then on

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
    double   lock_tap   = 0.0;             // when it last pressed LT for a lock-on

    // A leap on its way (see Leaps): from where to where, since when
    struct leap_s
    {
      vec_s  from, to;
      double begun = 0.0, still = 0.0;     // 0: none; since when its height stays the same: landed
      float  y     = 0.0f;
    } leap;

    // A ladder it climbs: walks at it until the game has the player on it, then up to its end
    struct climb_s
    {
      vec_s  low, head;                    // the ladder's foot, and the floor past its top
      double begun = 0.0, on = 0.0, off = 0.0; // 0: none; since when on it; when off it again
    } climb;

    std::vector <vec_s> hung;              // the footbridges that hang over their gaps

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
    double   zoned      = 0.0;             // when it last got into a zone it went for
    double   fought     = 0.0;             // when it last went for an enemy
    uint32_t best_id    = 0;               // The marker it gets nearer to ...
    float    best_dist  = 0.0f;            // ... and the nearest it got
    float    best_near  = 0.0f;            // The nearest it got since it went for what it aims at ...
    double   best_at    = 0.0;             // ... when it got a metre nearer last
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
    std::unordered_set <uint32_t>                  items_done;
    std::vector <vec_s>                            doors;   // that open by themselves
    vec_s    hop_to;                       // over what is in the way
    aim_s    look_at;                      // no way found: a place it can get to, to look from there ...
    double   look_until = 0.0;
    double   healed     = 0.0;             // when it last used something to heal ...
    int      heals      = 0;               // ... how often, and the least health it had
    float    leap_low   = 0.0f;            // how deep the leap got ...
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
    bool     lies = false;                 // ... on Engels, who has not moved yet
    std::map <std::pair <aim_e, uint32_t>, double> tried;  // led nowhere, until when
    std::set <uint32_t>                            reached; // markers it stood at, and nothing happened
    std::map <uint32_t, double>                    seen;    // when each marker was first shown
    std::map <std::pair <aim_e, uint32_t>, int>    failed; // ... since it did not get there, how many times
    double   talked  = 0.0;                // when it last pressed the button at someone
    double   talk_wait = 0.0;              // since when a talk's line waits for a button (TalkWaits)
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
      int      lost   = 0;                 // how often it found no way ...
      int      talks  = 0;                 // ... or a talk changed nothing
      double   talked = 0.0;               // ... and when the last one ended
      bool     person = false;             // it goes to someone, not to an objective
    } errand;

    // Saving the game (see SaveGame)
    struct
    {
      int         step = 0;
      double      at   = 0.0, not_before = 0.0;
      int         tries = 0;
      double      no_point = 0.0;          // no access point can be used, until when (AccessPoint)
      std::string place;                   // the part of the story it saved in last
      std::filesystem::file_time_type before;
    } save;

    vec_s    talk_at;                      // where it stood as it last pressed the button at someone
    std::map <uint32_t, int> walked;       // how often it was in a zone
    bool     calls      = false;           // the button would talk to the one it goes to

    bool     chooses    = false;           // a talk asks the player to choose
    int      questions  = 0;               // ... how often, in this talk
    uint32_t answers    = 0;               // ... and the button it presses for that
    vec_s    stuck_pos;                    // where it was at stuck_at
    bool     held       = false;           // someone else began the talk it stands still for
    double   listens    = 0.0;             // it stands still for a talk it began, since when
    std::string heard_in;                  // ... in which part of the story
    double   talks_at   = 0.0;             // ... when its window was last there

    bool     digital    = false;           // on the platforms of a digital world
    double   digital_at = 0.0;             // when hack_player.cpp last played there

    struct walk_s { vec_s pos; double at = 0.0, since = 0.0; float along = 0.0f; };
    std::map <uint32_t, walk_s>                    walks;  // who is on their way somewhere
    std::map <uintptr_t, double>                   skip;  // enemies out of reach, until when
    std::map <uint32_t, double>                    used;  // things with a prompt, until when

    // Enemies it turned to again and again (Look): how often since when, and the nearest it got
    struct chase_s { int times = 0; double since = 0.0; float nearest = 1e9f; };
    std::map <uint32_t, chase_s>                   chases;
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

  std::vector <ladder_s> ladders;            // the ones there now (see ScanLevelScripts)

  struct way_s
  {
    enum state_e { none, looking, found } state = none;

    vec_s                                 to;
    bool                                  whole = false;  // all the way, else as near as it gets
    std::vector <spot_s>                  path;
    size_t                                at    = 0;

    std::vector <spot_s>                  spots;
    std::unordered_map <uint64_t, int>    cells;
    std::unordered_map <uint64_t, int>    bad;            // where the robot got stuck, and how often
    std::vector <std::pair <vec_s, vec_s>> missed;        // leaps it missed, from where to where
    std::priority_queue <std::pair <float, int>, std::vector <std::pair <float, int>>, std::greater <>>
                                          open;
    std::vector <ladder_s>                ladders;
    int                                   nearest = 0;
    uint64_t                              rays    = 0;
    double                                secs    = 0.0;
    double                                begun   = 0.0;
    size_t                                most    = 40000; // places to look at
    bool                                  leg     = false; // a long way: only its first part, a good deal nearer
    float                                 far_off = 0.0f;  // how far it was at the start
    bool                                  someone = false; // to someone who stands there
    float                                 wide = 0.0f, deep_ = 0.0f, tall = 0.0f, mid = 0.0f; // into a large zone (aim_s)

    std::vector <spot_s>                  rest;           // back to a way known already: what comes after ...
    vec_s                                 goal;           // ... and where that goes
    bool                                  back    = false;

    // Seen from the side: the player hardly gets nearer to the camera or away from it, only where the game's
    //   own path turns.  (The prologue factory's second area: against the next flight of stairs, behind the
    //     one it was on)
    bool                                  side    = false;
    float                                 deep [2] = { };  // which way the camera looks
  } way;

  std::atomic <double> side_at = 0.0;      // when the game last said so

  // Unaided: what the way searches found out about the ground, for the next one.  (Each looks at the whole of
  //   the prologue's factory, 20 s of rays, and began anew after every fight on the way.)  On a grid that
  //     stays, moved by a third of a metre after a search that found no way
  struct ground_s
  {
    struct step_s { vec_s pos; float cost = 0.0f; uint8_t state = 0; bool jump = false; };  // state: 0 no, 1 yes, 2 not looked at closely
    struct land_s { vec_s pos; float d = 0.0f, h = 0.0f; int8_t clear = -1; };              // clear: -1 not looked at
    struct leap_s { std::vector <land_s> lands; float seen = 0.0f; };

    std::unordered_map <uint64_t, step_s> steps;
    std::unordered_map <uint64_t, leap_s> leaps;
    double                                begun = 0.0;
    int                                   shift = 0;
    float                                 abyss = -1e9f; // a floor below which the player fell and came back hurt

    void clear (double now) { steps.clear (); leaps.clear (); begun = now; }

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
  } ground;

  // What a ray stops at: 1: what stops the player, 2: enemies (a wall of theirs keeps them out of the
  //   prologue factory's lift), 4: shots
  uint32_t ray_kinds = 7;
  uint32_t ray_surface = 0;                // what the last one met is made of: 3: a wall no one sees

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

      if (ray_kinds != 1)
        break;

      // (A wall no one sees, surface 3, stops the player only from the side it looks to: on the bridge
      //   before Engels the way goes on through one, and not back)
      const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z, len = std::sqrt (dx * dx + dy * dy + dz * dz);
      uint32_t    surface = 0;

      memcpy (&surface, out + 14, 4);

      if (surface != 3 || dx * out [4] + dy * out [5] + dz * out [6] <= 0.05f * len || n == 4)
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

    return true;
  }

  // Whether a place is right behind a wall no one sees, and not on the way out through it: on a railing, no
  //   room for the player.  (The prologue factory's first yard: the way led along one, the robot beside it)
  bool
  Behind (const vec_s& p, float ux, float uz)
  {
    for ( const auto [sx, sz] : { std::pair { 0.45f, 0.0f }, { -0.45f, 0.0f }, { 0.0f, 0.45f }, { 0.0f, -0.45f } } )
    {
      vec_s normal;

      if (Ray ({ p.x + sx, p.y + 0.9f, p.z + sz }, { p.x, p.y + 0.9f, p.z }, nullptr, &normal) && ray_surface == 3 && normal.x * ux + normal.z * uz < 0.7f)
        return true;
    }

    return false;
  }

  // As Ray, but a door that opens by itself is none: closed until the player is near
  bool
  Blocked (const vec_s& a, const vec_s& b)
  {
    vec_s hit;

    if (! Ray (a, b, &hit))
      return false;

    for ( const auto& d : robot.doors )
    {
      if (std::hypot (hit.x - d.x, hit.z - d.z) < 1.8f && std::abs (hit.y - d.y) < 4.0f)
        return false;
    }

    return true;
  }

  uint64_t
  CellOf (const vec_s& p)
  {
    const auto part = [](float v) { return static_cast <uint64_t> (static_cast <int64_t> (std::floor (v)) + 0x80000) & 0xFFFFF; };

    return (part (p.x) << 40) | (part (p.z) << 20) | part (p.y / 1.5f);
  }

  // Whether the way search knows a way to a place already that is as short
  bool
  Known (const vec_s& p, float cost)
  {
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

  // A step to a neighbouring place: on foot, down a drop, or up with a jump.  Of a way search, 'so_far' long:
  //   nothing more to look at (to.from = -2) where it was already
  bool
  StepTo (const vec_s& a, float x, float z, spot_s& to, float so_far = -1.0f)
  {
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
            return false;

      // (And in the middle: a railing's post is thinner than the player)
      return ! runner.unaided || (! Blocked ({ a.x, ya + 0.8f, a.z }, { x + ex, yb + 0.8f, z + ez }) && ! Blocked ({ a.x, ya + 1.2f, a.z }, { x + ex, yb + 1.2f, z + ez }));
    };

    vec_s hit, normal;

    if (Ray ({ x, a.y + 1.1f, z }, { x, a.y - 8.0f, z }, &hit, &normal) && normal.y > 0.5f && hit.y - a.y < 0.9f)
    {
      to.pos  = { x, hit.y, z };
      to.jump = false;
      to.cost = len + std::abs (hit.y - a.y) * 0.5f + (a.y - hit.y > 2.0f ? 6.0f : 0.0f);

      // (Rather around a heap of rubble than over it: the prologue factory's first yard, where it slid down
      //   and got caught again and again)
      if (runner.unaided)
      {
        if (normal.y < 0.62f)
          return false;

        //   (Stairs: 0.82)
        to.cost += normal.y < 0.8f ? 4.0f : normal.y < 0.87f ? 1.0f : 0.0f;

        // (Half a metre off the walls where there is room)
        const vec_s chest { x, hit.y + 0.9f, z };

        if (Ray (chest, { x + 0.5f, chest.y, z }) || Ray (chest, { x - 0.5f, chest.y, z }) ||
            Ray (chest, { x, chest.y, z + 0.5f }) || Ray (chest, { x, chest.y, z - 0.5f }))
          to.cost += 5.0f;

        if (Behind (to.pos, dx / len, dz / len))
          return false;
      }

      if (so_far >= 0.0f && Known (to.pos, so_far + to.cost))
      {
        to.from = -2;
        return true;
      }

      if (clear (a.y, std::max (hit.y, a.y - 0.6f)) && (! runner.unaided || Stands (to.pos)))
        return true;
    }

    if (Ray ({ x, a.y + 3.2f, z }, { x, a.y + 0.5f, z }, &hit, &normal) && normal.y > 0.7f && hit.y - a.y < 2.4f)
    {
      to.pos  = { x, hit.y, z };
      to.jump = true;
      to.cost = len + (runner.unaided ? 14.0f : 8.0f);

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
    static constexpr float at [][2] = { { 0.0f, 3.95f }, {  5.0f, 3.95f }, {  6.0f, 3.5f }, {  7.0f, 3.1f }, {  8.0f, 2.8f }, { 9.0f, 2.4f },
                                       { 10.0f, 1.9f }, { 11.0f, 1.4f  }, { 12.0f, 0.8f }, { 13.0f, 0.2f }, { 23.0f, -6.3f } };

    for ( size_t i = 1 ; i < std::size (at) ; ++i )
    {
      if (d <= at [i][0])
        return at [i - 1][1] + (at [i][1] - at [i - 1][1]) * (d - at [i - 1][0]) / (at [i][0] - at [i - 1][0]);
    }

    return at [std::size (at) - 1][1];
  }

  // Whether nothing is in the way of a leap: up, over, and straight down on the place, as LeapOn flies it
  bool
  LeapClear (const vec_s& a, const vec_s& to, float d)
  {
    const float ux = (to.x - a.x) / d, uz = (to.z - a.z) / d, h = to.y - a.y;

    // (Close by and high up: straight up along the wall first)
    float at [6][2] = { };
    int   n         = 1;

    const auto add = [&](float along, float up) { at [n][0] = along; at [n++][1] = up; };

    if (d <= 2.5f && h > 1.4f)
    {
      add (0.0f, std::min (h + 0.5f, 3.95f));
      add (d,    std::min (h + 0.5f, 3.95f));
    }

    else
    {
      add (std::min (d * 0.4f, 1.9f), 2.0f);

      if (d > 2.5f)
        add (std::min (d * 0.9f, 4.3f), 3.95f);

      if (d > 5.0f)
        add (d, std::max (LeapHeight (d), h + 0.1f));
      else
        add (d, std::max (2.0f, h + 0.1f));
    }

    add (d, h + 0.1f);

    for ( int i = 1 ; i < n ; ++i )
    {
      for ( const float side : { -0.3f, 0.3f } )
        for ( const float up : { 0.45f, 1.5f } )
        {
          const vec_s p { a.x + ux * at [i - 1][0] - uz * side, a.y + at [i - 1][1] + up, a.z + uz * at [i - 1][0] + ux * side };
          const vec_s q { a.x + ux * at [i    ][0] - uz * side, a.y + at [i    ][1] + up, a.z + uz * at [i    ][0] + ux * side };

          if (Ray (p, q))
            return false;
        }
    }

    return true;
  }

  float Left (const vec_s& p);

  // Seen from the side: how far a step goes away from the camera or towards it, within 40 m of the player
  float
  Deep (const vec_s& a, const vec_s& b)
  {
    return Flat (a, way.spots [0].pos) > 40.0f ? 0.0f : std::abs ((b.x - a.x) * way.deep [0] + (b.z - a.z) * way.deep [1]);
  }

  bool SeenFromSide (void);

  // The places a leap gets to from the edge of the ground or the foot of a wall, in sixteen directions:
  //   over a gap, up on something, far down
  void
  Leaps (int from)
  {
    const spot_s s = way.spots [from];

    for ( int dir = 0 ; dir < 16 ; ++dir )
    {
      const float angle = static_cast <float> (dir) * 0.3926991f;

      // (Known from an earlier search as far as that one looked.  The first place is off the grid)
      ground_s::leap_s  here;
      ground_s::leap_s& known_ = from == 0 ? here : ground.leaps [ground.key (s.pos, dir)];

      int landed = 0;

      for ( size_t n = 0 ; landed < 3 ; ++n )
      {
        while (n >= known_.lands.size () && known_.seen < 13.0f)
        {
          known_.seen += 1.0f;

          const float x = ground.grid (s.pos.x + std::cos (angle) * known_.seen), z = ground.grid (s.pos.z + std::sin (angle) * known_.seen);
          const float d = std::hypot (x - s.pos.x, z - s.pos.z), top = LeapHeight (d + 1.0f); // (a metre spared: it takes off up to that far before the edge)

          vec_s hit, normal;

          if (d < 0.7f || ! Ray ({ x, s.pos.y + top + 0.4f, z }, { x, s.pos.y - 30.0f, z }, &hit, &normal) || normal.y < 0.7f)
            continue;

          const float h = hit.y - s.pos.y;

          if (h > top - 0.2f || (d < 1.5f && std::abs (h) < 0.9f))
            continue;

          known_.lands.push_back ({ { x, hit.y, z }, d, h });
        }

        if (n >= known_.lands.size ())
          break;

        auto&       land = known_.lands [n];
        const float d    = land.d, h = land.h, ux = (land.pos.x - s.pos.x) / d, uz = (land.pos.z - s.pos.z) / d;

        spot_s to;

        to.pos  = land.pos;
        to.leap = true;
        to.from = from;
        //   (A narrow, steep flight of stairs costs 10 a metre: walked up all the same, not leapt)
        to.cost = s.cost + d + 30.0f + std::abs (h) * 0.5f + (way.side ? Deep (s.pos, land.pos) * 20.0f : 0.0f);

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

        to.cost += static_cast <float> (missed) * 20.0f + (h > 3.0f ? 10.0f : 0.0f);

        if (land.clear < 0)
          land.clear = Stands (to.pos) && LeapClear (s.pos, to.pos, d) && ! Behind (to.pos, ux, uz) ? 1 : 0;

        if (land.clear == 0 || to.pos.y < ground.abyss)
          continue;

        landed++;
        way.spots.push_back (to);

        const int k = static_cast <int> (way.spots.size ()) - 1;

        way.cells [cell] = k;
        way.open.push ({ to.cost + Left (to.pos) * 1.3f, k });
      }
    }
  }

  // Up a ladder from its foot: to the floor past its top, on whichever sides there is one
  void
  Climbs (int from)
  {
    const spot_s s = way.spots [from];

    for ( int n = 0 ; n < static_cast <int> (way.ladders.size ()) ; ++n )
    {
      const auto& l = way.ladders [n];

      if (Flat (s.pos, l.low) > 1.6f || s.pos.y > l.low.y + 1.5f || s.pos.y < l.low.y - 2.5f)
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

  void
  LearnBad (const vec_s& p)
  {
    way.bad [CellOf (p)]++;

    Learn (std::format ("stuck\t{:.2f}\t{:.2f}\t{:.2f}", p.x, p.y, p.z));
  }

  void
  LearnMissed (const vec_s& from, const vec_s& to)
  {
    way.missed.push_back ({ from, to });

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
        vec_s a, b;

        if (sscanf (line, "stuck\t%f\t%f\t%f", &a.x, &a.y, &a.z) == 3)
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

    return Flat (p, way.to) + std::max (0.0f, std::abs (p.y - way.to.y) - 2.0f);
  }

  void
  StartWay (const vec_s& to)
  {
    Recall ();

    auto bad = std::move (way.bad); auto missed = std::move (way.missed);

    // The last look gave up on the same way: a longer one (the nearest place it knew was a dead end)
    const bool   again = Flat (way.to, to) < 5.0f && way.state != way_s::looking && ! way.whole && way.spots.size () > way.most;
    const size_t most  = again ? std::min <size_t> (way.most * 3, 120000) : Flat (way.to, to) < 5.0f ? way.most : runner.unaided ? 120000 : way_s { }.most;

    way       = { };
    way.bad   = std::move (bad);
    way.missed = std::move (missed);
    way.to    = to;
    way.most  = robot.item != 0 && robot.item == robot.aim.id ? (robot.errand.radius > 0.0f ? 8000 : 1500) : most;
    way.begun = Now ();

    if (const float dx = robot.look.x - robot.cam.x, dz = robot.look.z - robot.cam.z, d = std::hypot (dx, dz); runner.unaided && d > 0.01f && SeenFromSide ())
    {
      way.side     = true;
      way.deep [0] = dx / d;
      way.deep [1] = dz / d;
    }

    if (runner.unaided)
    {
      way.ladders = ladders;

      if (way.begun - ground.begun > 180.0 || ground.steps.size () > 1500000)
        ground.clear (way.begun);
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
    way.someone = runner.unaided && (robot.aim.kind == aim_e::goal || robot.aim.kind == aim_e::quest) &&
                    std::any_of (robot.names.begin (), robot.names.end (), [&](const auto& n) { return Flat (n.second, to) < 0.6f && std::abs (n.second.y - to.y) < 1.0f; });

    if (RayFunction () == nullptr)
      return;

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
    if (! runner.unaided || ! way.whole || way.state != way_s::found)
      return false;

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
      if (runner.unaided && ! way.back && way.far_off > 110.0f && way.spots.size () > 12000 &&
            Left (way.spots [way.nearest].pos) < way.far_off - std::min (70.0f, way.far_off - 40.0f))
      {
        way.leg = true;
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
      if (Left (s.pos) < 1.0f || (way.someone && Flat (s.pos, way.to) < 2.3f && std::abs (s.pos.y - way.to.y) < 1.0f))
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

        if (! step_to (d, step [d][0], step [d][1], to))
        {
          edge = true;
          continue;
        }

        edge = edge || to.pos.y < s.pos.y - 2.0f;

        if (to.from == -2)
          continue;

        //   (Not across a flight of stairs: from its top landing it cut the corner to the next flight, past
        //     the post between the two, and slid back down the first)
        if (way.side)
          to.cost += Deep (s.pos, to.pos) * (to.jump ? 20.0f : std::abs (to.pos.y - s.pos.y) > 0.12f ? 30.0f : 6.0f);

        const uint64_t cell = CellOf (to.pos);

        if (const auto bad = way.bad.find (cell); bad != way.bad.end ())
          to.cost += 25.0f * bad->second;

        // (Not past the top of a ladder: it takes the player.  On Engels it came up one, walked over its top,
        //   hung on it again and climbed it 30 times)
        for ( const auto& l : way.ladders )
        {
          if (const float d_ = Flat (to.pos, l.top) ; d_ < 1.5f && d_ < Flat (s.pos, l.top) && std::abs (to.pos.y - l.top.y) < 1.5f)
            to.cost += 40.0f;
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
        Climbs (i);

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
    }

    way.at    = 0;
    way.state = way_s::found;

    way.cells.clear ();
    way.open = { };
  }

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

    const float from = std::atan2 (me.y, me.x),
                turn = std::remainder (std::atan2 (it.y, it.x) - from, 6.2831853f),
                arc  = std::abs (turn) * r;

    // (What it goes for in the same part, as far out and near along the axis: the path search)
    if (arc < 3.0f || (! on_floor && std::abs (std::hypot (it.x, it.y) - r) < 4.0f && std::abs (it.z - me.z) < 20.0f))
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

    const float step = std::copysign (std::min (arc, 10.0f) / r, turn);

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

    if (r > 49.0f && r < 62.0f && local.z < -12.0f && std::abs (std::remainder (std::atan2 (local.y, local.x) + 1.5707963f, 6.2831853f)) < 0.6f)
      return 1;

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
      if (from != 0 || me.z > -6.0f || std::abs (away (lifts [0].turn)) * r > 6.0f)
        return false;

      const bool in_line = std::abs (away (lifts [0].turn)) * r < 1.0f;

      to   = RingToWorld ({ 0.0f, -r, in_line ? corridor : me.z });
      dist = std::abs (me.z - corridor) + 6.0f;

      return true;
    };

    if (from == goes)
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
        return RingWay (to, d, &before) == ring_e::along ? 4 : 2;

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

  // The objective markers, and the zones something waits for the player in
  void
  ScanLevelScripts (std::set <uint32_t>& hit)
  {
    struct zone_s  { uint32_t  id; vec_s pos; float tall; bool story; float wide, deep; };
    struct array_s { uintptr_t data, count;     };
    struct head_s  { uint32_t  id, flags, state; };

    static std::vector <zone_s>    zones;
    static std::vector <uintptr_t> items, acts;

    const uintptr_t list = LevelScripts ();
    array_s         all  = { };

    if (list == 0 || ! Peek (list, all) || all.count == 0)
      return;

    zones.clear  ();
    ladders.clear ();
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

      const size_t first = zones.size ();
      bool         story = false;
      size_t       sends = 0;                  // A bit for each of its zones: an AreaCommand the player is not in yet

      for ( const uintptr_t act : acts )
      {
        const std::string& type = ClassOf (act);
        head_s             h    = { };

        if (type.empty () || ! Peek (act + 0x18, h))
          continue;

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

        if (h.state == 0)
          continue;

        story |= type.starts_with (".?AVHapGoalLocationAction@") && h.state == state_goal;

        if (type.starts_with (".?AVHapGoalLocationAction@"))
        {
          vec_s p;

          // (Near the middle of the world: the marker is on something, and this is how far from it.  Near
          //   the ring's middle across, likewise: its places are round it)
          if (h.state == state_goal && Peek (act + 0x70, p) && std::isfinite (p.x + p.y + p.z) &&
                (ring.on ? std::hypot (p.x, p.y) > 5.0f : (std::abs (p.x) > 5.0f || std::abs (p.z) > 5.0f)))
            robot.goals.push_back (Ringed ({ aim_e::goal, h.id, p }, true));
        }

        // (A shop's, or someone's to talk to, has no quest: FFFFFFFFh)
        else if (type.starts_with (".?AVHapMultiMarkLocationAction@"))
        {
          errand_s e;
          e.id = h.id;

          if (h.state == state_mark && Peek (act + 0xC8, e.quest) && e.quest != 0 && e.quest != 0xFFFFFFFF &&
                Peek (act + 0xC0, e.what) && e.what >= errand_s::offered && e.what <= errand_s::report &&
                Peek (act + 0x70, e.pos)  && std::isfinite (e.pos.x + e.pos.y + e.pos.z) && Peek (act + 0xB4, e.name) && Peek (act + 0xD0, e.radius))
          {
            // (Where they are now)
            if (const auto who = robot.names.find (e.name); e.what != errand_s::objective && who != robot.names.end ())
              e.pos = who->second;

            robot.errands.push_back (e);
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
          if ((h.flags & 0x800000) == 0 &&
                Peek (act + 0x90, shapes) && shapes.count > 0 && shapes.count < 64 && Peek (shapes.data, shape) &&
                Peek (shape + 0x40, p) && p [3] == 1.0f && std::isfinite (p [0] + p [1] + p [2]))
          {
            const float tall = Peek (shape + 0x10, m) ? std::abs (m [1]) + std::abs (m [5]) + std::abs (m [9]) : 0.0f;

            // (A turned one: half of what it spans, to be in it for sure)
            const bool  turned = std::abs (m [2]) > 0.1f || std::abs (m [8]) > 0.1f;
            const float wide   = (std::abs (m [0]) + std::abs (m [4]) + std::abs (m [8]))  * (turned ? 0.5f : 1.0f) - 1.0f,
                        deep   = (std::abs (m [2]) + std::abs (m [6]) + std::abs (m [10])) * (turned ? 0.5f : 1.0f) - 1.0f;
            const bool  large  = wide > 10.0f && deep > 10.0f && wide < 500.0f && deep < 500.0f;

            zones.push_back ({ h.id, { p [0], p [1], p [2] }, std::isfinite (tall) ? std::min (tall, 50.0f) : 0.0f, false, large ? wide : 0.0f, large ? deep : 0.0f });

            // (An AreaCommand the player is not in yet: it does something once the player is.  An AreaAction
            //   the same: its script's own code may wait for the player in it, no condition does.  The way to
            //     the Amusement Park had five, 450 to 600 m from the marker, and a ScriptAction running)
            if ((type.starts_with (".?AVAreaCommand@") || type.starts_with (".?AVAreaAction@")) && h.state == state_outside &&
                  zones.size () - 1 - first < 63)
              sends |= size_t { 1 } << (zones.size () - 1 - first);
          }
        }

        else if (type.starts_with (".?AVConditionBlock@") && h.state == state_wait)
        {
          struct { uint32_t target, pad, state; } want = { };

          if (Peek (act + 0x80, want) && (want.state == event_hit || want.state == event_inside))
            hit.insert (want.target);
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
      if (hit.contains (z.id) || handled.contains (z.id))
      {
        aim_s a = Ringed ({ aim_e::zone, z.id, z.pos }, true);

        a.tall  = a.ringed ? 0.0f : z.tall;
        a.wide  = a.ringed ? 0.0f : z.wide;
        a.deep  = a.ringed ? 0.0f : z.deep;
        a.story = z.story || handled.contains (z.id);
        robot.zones.push_back (a);
      }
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

  bool
  TalkOpen (void)
  {
    const uintptr_t talk  = TalkWindow ();
    uint32_t        state = 0;

    return talk != 0 && Peek (talk + 0x170, state) && state != 0;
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

          next (5);
        }
        break;

      // An access point
      case 7:
        if (t < 0.1)
          buttons |= pad_b;

        if (menu)
          next (8);

        else if (t > 4.0)
        {
          Say (std::format ("the access point's menu did not open (pause phase {}): saves later", g.pause_phase != nullptr ? *g.pause_phase : 0u));
          s.not_before = now + 60.0;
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
          s.not_before = now + 30.0;
          next (0);
        }
        break;
    }

    return true;
  }

  // Now is a good moment to: once in each part of the story, nobody near who fights
  void
  SaveSoon (double now)
  {
    auto&       s = robot.save;
    const auto& g = SK_FAR_Game_Globals ();

    // (Not right after a cutscene: Start brings up the pause screen instead)
    if (runner.control == 0.0 || now - runner.control < 5.0)
      return;

    if (! runner.keeps || s.step != 0 || s.place == runner.place || now < s.not_before || now - runner.since < 8.0 || robot.form != form_e::foot || robot.riding || robot.digital ||
          ! robot.enemies.empty () || robot.leap.begun != 0.0 || robot.climb.begun != 0.0 || robot.prompt || runner.trying != 0.0 ||
          g.pause_phase == nullptr || *g.pause_phase != 1 || TalkOpen () || Hacking () || ! CanSave ())
      return;

    Say (std::format ("saves the game at {}", Text (robot.pos)));

    s.before = SavedAt ();
    s.step   = 1;
    s.at     = now;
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
    uintptr_t bunker = 0;

    robot.hung.clear ();

    Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
    {
      uint32_t name = 0, flags = 0;
      int      hp   = 0, alert = 0;
      vec_s    p;

      if (id == 0xF1200)
        bunker = obj;

      if (id == 0xC510E || id == 0xC510F)
        robot.digital = true;

      if (vec_s d; id == 0xF0000 && Peek (obj + obj_pos, d) && ClassOf (obj).find ("AutoDoor") != std::string::npos)
        robot.doors.push_back (d);

      // (9S up on Engels, between his second phase and his third: state C4h)
      //   (Engels still lies as he fell, state 3EDh: on to the marker first, he moves when the player is near)
      if (int32_t state = 0; id == 0x21100 && Peek (obj + obj_state, state) && state == 0x3ED)
        robot.lies = true;

      if (int32_t state = 0; id == 0x10200 && Peek (obj + obj_state, state) && state == 0xC4 && Peek (obj + obj_pos, robot.fallen.pos))
      {
        robot.fallen.kind = aim_e::person;
        robot.fallen.id   = handle;
        robot.fallen.obj  = obj;
      }

      if (! (Peek (obj + obj_name, name) && Peek (obj + obj_pos, p)) || ! std::isfinite (p.x + p.y + p.z))
        return;

      if (name != 0 && (id >> 16) == 1)
        robot.names [name] = p;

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

      // A chest that is still shut.  (A locked one gives no prompt: it is left alone after 8 s)
      if (int32_t state = 0; runner.fair && id == chest_id && Peek (obj + obj_state, state) && state == 0)
        robot.items.push_back ({ aim_e::zone, handle, p, obj, 0, false, id });

      // (Not while they walk: a script may wait for where they go, and a talk or a push on the way would
      //   change where they stop.  Those who always walk, after a while)
      if (talk.contains (name) && (p.x != 0.0f || p.z != 0.0f) && ! Walks (name, p))
        robot.people.push_back ({ aim_e::person, name, p, obj });

      if ((id >> 16) == 2 && Peek (obj + obj_flags, flags) && (flags & 0x80000) == 0 && Peek (obj + obj_hp, hp) && hp > 0 &&
            Peek (obj + obj_alert, alert) && (alert == 2 || (runner.hunt && id == runner.watch) ||
                                              (robot.errand.radius > 0.0f && Flat (p, robot.errand.mid) < robot.errand.radius + 10.0f)))
      {
        int most = 0, level = 0, state = 0;

        // (Engels lies there to be climbed, nothing hurts him: state 3EEh.  Before it, in 3EDh, a wall no
        //   one sees keeps the player from him until he has been shot at for a while)
        if (runner.unaided && id == 0x21100 && Peek (obj + obj_state, state) && state >= 0x3E8 && state < 0x3F8 && state != 0x3ED)
          return;

        Peek (obj + obj_hp + 4, most);

        if (Peek (obj + obj_level, level) && level > robot.foes && level < 1000)
          robot.foes = level;

        robot.enemies.push_back ({ aim_e::enemy, handle, p, obj, hp, false, id, most });
      }
    });

    // The Bunker's ring, and who stands on it
    ring.obj = bunker;
    RingRead ();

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

  // What the scene waits for, from the game's data
  void
  Scan (void)
  {
    robot.goals.clear (); robot.people.clear (); robot.zones.clear (); robot.enemies.clear (); robot.doors.clear (); robot.items.clear ();
    robot.errands.clear (); robot.names.clear ();
    robot.fallen = { };
    robot.lies   = false;
    robot.digital = false;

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

    // (The characters first: the Bunker's ring is one, and the scripts' places there are its own)
    ScanCharacters   (talk);
    ScanLevelScripts (hit);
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

    bool seen = false, fires = false;

    for ( const auto& e : robot.enemies )
    {
      vec_s p  = e.pos;
      int   hp = e.hp;

      Peek (e.obj + obj_pos, p);
      Peek (e.obj + (e.type == bridge_id ? bridge_hp : obj_hp), hp);

      const float flat = Flat (p, robot.pos), up = p.y - robot.pos.y;

      if (hp <= 0 || flat > 150.0f || ! SK_FAR_Culling_OnScreen (&p.x, 0.05f))
        continue;

      seen = true;

      // (8 degrees, or what a large or near one makes of it)
      const float size = e.big || SK_FAR_EntityRate_IsBoss (e.type) ? 15.0f : 4.0f;
      const auto  on   = [&](float off) { return std::abs (off) < 0.14f || (std::abs (off) < 1.2f && std::hypot (flat, up) * std::sin (std::abs (off)) < size); };

      fires = fires || ( on (std::remainder (robot.facing - std::atan2 (p.x - robot.pos.x, p.z - robot.pos.z), 6.2831853f)) &&
                        (mobile ? std::abs (up) < 40.0f || std::abs (up) < flat : on (std::atan2 (up, std::max (flat, 0.1f)) - pitch)) );
    }

    // ... or a shot on its way here that can be destroyed (3 degrees more than its size)
    struct aim_at_s { float pitch; bool mobile; } aim { pitch, mobile };

    fires = fires || SK_FAR_RobotDodge_Soft (60.0f, [](const float at [3], void* user)
    {
      const auto& a = *static_cast <const aim_at_s *> (user);
      const vec_s p   { at [0], at [1], at [2] };
      const float flat = Flat (p, robot.pos), up = p.y - robot.pos.y, size = std::atan2 (1.25f, std::max (flat, 0.1f)) + 0.05f;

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
    return std::format ("q{:03x}", quest);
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

    if (runner.errands <= 0 || robot.form != form_e::foot || robot.riding || robot.digital)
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

    const auto leave = [&](const std::string& why, double secs)
    {
      Say (std::format ("sets side quest {} aside for {:.0f} s: {}", QuestName (r.quest), secs, why));

      robot.aside [r.quest] = now + secs;
      r                     = { };
      again ();
    };

    // What became of them
    for ( const auto& e : robot.errands )
    {
      if (e.what != errand_s::offered && ! robot.finished.contains (e.quest) && robot.taken.insert (e.quest).second)
      {
        run.taken++;
        robot.aside.erase (e.quest);
        Say (std::format ("has taken on side quest {}, {:.0f} s into the run", QuestName (e.quest), now - runner.since));
      }
    }

    // (Some go on from DONE to FIN: the weapon trader's, q770)
    for ( const uint32_t quest : robot.taken )
    {
      if (robot.finished.contains (quest) || marks (quest) != 0 ||
            (SK_FAR_DebugTools_HasToken ((QuestName (quest) + "/DONE").c_str ()) != 1 && SK_FAR_DebugTools_HasToken ((QuestName (quest) + "/FIN").c_str ()) != 1))
        continue;

      robot.finished.insert (quest);
      run.done++;

      Say (std::format ("has finished side quest {}, {:.0f} s into the run", QuestName (quest), now - runner.since));
      AskAnew ();

      if (r.quest == quest)
        r = { };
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

      if (now - r.moved > 300.0)
        leave ("nothing got on for five minutes", 300.0);

      else if (r.lost >= 6)
        leave ("no way there", 180.0);

      else if (r.talks >= 3 && now - robot.talks_at > 5.0)
        leave ("three talks changed nothing", 180.0);
    }

    const errand_s* best = nullptr;
    float           least = 1e9f;

    for ( const auto& e : robot.errands )
    {
      const float dist  = Flat (e.pos, robot.pos);
      const auto  aside = robot.aside.find (e.quest);

      if ((aside != robot.aside.end () && now < aside->second) || robot.finished.contains (e.quest))
        continue;

      if (e.what == errand_s::offered ? dist > 60.0f || static_cast <int> (robot.taken.size ()) >= runner.errands : dist > 400.0f)
        continue;

      const float cost = dist + (e.what == errand_s::offered ? 0.0f : 200.0f) - (e.quest == r.quest ? 50.0f : 0.0f);

      if (cost < least)
      {
        best  = &e;
        least = cost;
      }
    }

    r.radius = 0.0f;

    if (best == nullptr)
      return { };

    const uint32_t m = marks (best->quest);

    if (best->quest != r.quest)
    {
      r = { .quest = best->quest, .since = now, .moved = now, .marks = m };
      again ();

      Say (std::format ( "puts the story aside for side quest {}, {} {:.0f} m away{}", QuestName (best->quest),
                           best->what == errand_s::offered ? "offered" : best->what == errand_s::objective ? "its objective" : "its report", Flat (best->pos, robot.pos),
                             robot.goals.empty () ? "" : std::format (" (the story's marker is {:.0f} m away)", Flat (robot.goals.front ().pos, robot.pos)) ));
    }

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

    // In the circle: what there is to use or to walk into first
    if (r.radius > 0.0f && Flat (best->pos, robot.pos) < circle + 5.0f)
    {
      const aim_s* z = nullptr;

      for ( const auto& a : robot.zones )
      {
        if (Flat (a.pos, best->pos) < circle + 5.0f && std::abs (a.pos.y - best->pos.y) < 12.0f && fresh (a.kind, a.id) &&
              (z == nullptr || Flat (a.pos, robot.pos) < Flat (z->pos, robot.pos)))
          z = &a;
      }

      if (z != nullptr)
        return *z;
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
  aim_s
  AccessPoint (double now)
  {
    auto& s = robot.save;

    if (! runner.keeps || s.step != 0 || s.place == runner.place || now < s.no_point || now < s.not_before || runner.control == 0.0 || now - runner.control < 5.0 ||
          robot.form != form_e::foot || robot.riding || robot.digital || ring.on || Hacking () || CanSave ())
      return { };

    uintptr_t point = 0;
    vec_s     mid;
    float     least = 45.0f;

    Characters ([&](uint32_t, uintptr_t obj, uint32_t id)
    {
      if (vec_s p; id == access_id && Peek (obj + obj_pos, p) && std::abs (p.y - robot.pos.y) < 6.0f && Flat (p, robot.pos) < least)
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

      for ( uint32_t i = 0 ; i < std::size (turns) ; ++i )
      {
        aim_s a;
        a.kind = aim_e::quest;
        a.id   = access_at + i;
        a.pos  = { mid.x + 2.0f * std::sin (front + turns [i]), mid.y, mid.z + 2.0f * std::cos (front + turns [i]) };

        if (const auto t = robot.tried.find ({ a.kind, a.id }); t == robot.tried.end () || t->second < now)
          return a;
      }

      Say (std::format ("the access point at {} can't be used yet: saves later", Text (mid)));

      s.no_point = now + 180.0;
      std::erase_if (robot.tried, [](const auto& t) { return t.first.first == aim_e::quest && (t.first.second & 0xFFFFFF00) == access_at; });
    }

    return { };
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

    // Unaided: to a partner who waits for the player, past the boss.  (Not past the small ones around
    //   the player: up on Engels, the walkway stays closed until they are gone)
    if (runner.unaided && robot.fallen.kind != aim_e::none && ! robot.lies && fresh (robot.fallen))
    {
      if (const aim_s* e = nearest (robot.enemies, 25.0f, [&](const aim_s& a) { return fights (a) && ! SK_FAR_EntityRate_IsBoss (a.type); }); e != nullptr)
        return *e;

      return robot.fallen;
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

    //   On foot, one over 3 m higher or lower counts as 20 m further: only the Pod gets there, and from
    //     above it shoots level.  (In the opera boss's fight, the robot went for the androids up on the
    //       balconies, one after the other, and left the boss and those on the floor alone)
    {
      const auto cost = [&](const aim_s& a) { return Flat (a.pos, robot.pos) + (flying || std::abs (a.pos.y - robot.pos.y) < 3.0f ? 0.0f : 20.0f); };
      const auto near_enough = [&](const aim_s& a) { return fights (a) && Flat (a.pos, robot.pos) < (flying ? 100.0f : 45.0f); };

      const aim_s* best = nullptr;

      for ( const auto& a : robot.enemies )
      {
        if (near_enough (a) && (best == nullptr || cost (a) < cost (*best)))
          best = &a;
      }

      for ( const auto& a : robot.enemies )
      {
        if (best != nullptr && robot.aim.kind == aim_e::enemy && a.id == robot.aim.id && near_enough (a) && cost (a) < cost (*best) + 3.0f)
          return a;
      }

      if (best != nullptr)
        return *best;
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

        const vec_s at   = AimPoint (a);
        const float cost = Flat (at, robot.pos) + std::abs (at.y - robot.pos.y) * 2.0f - (robot.aim.kind == aim_e::enemy && robot.aim.id == a.id ? 15.0f : 0.0f);

        if (cost < most)
        {
          best = &a;
          most = cost;
        }
      }

      if (best != nullptr)
        return *best;
    }

    if (! boss.on)
    {
      if (const aim_s* b = nearest (robot.enemies, 150.0f, [&](const aim_s& a) { return there (a) && SK_FAR_EntityRate_IsBoss (a.type); });
            b != nullptr)
        return *b;
    }

    // What lies within a few steps of the way, for its health: gone when it has it, or 8 s are up
    if (runner.fair && robot.form == form_e::foot && ! boss.on)
    {
      if (robot.item != 0)
      {
        const bool on = robot.aim.id == robot.item;

        if (! on)
          robot.item_at = now;

        // (A fight led it away from one: not done with, only later)
        bool later = false;

        for ( const auto& a : robot.items )
        {
          later |= a.id == robot.item && ! on;

          // (An item can fall through the ground)
          if (a.id == robot.item && now - robot.item_at < (robot.errand.radius > 0.0f ? 30.0 : 8.0) && Flat (a.pos, robot.pos) < (robot.errand.radius > 0.0f ? 45.0f : 20.0f) && std::abs (a.pos.y - robot.pos.y) < 6.0f &&
                ! (on && way.state == way_s::found && (! way.whole || way.path.size () > (robot.errand.radius > 0.0f ? 100 : 30))))
            return a;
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
        return *i;
      }
    }

    // Unaided, no way found: somewhere else first
    if (now < robot.look_until && robot.look_at.kind != aim_e::none)
    {
      if (fresh (robot.look_at) && Flat (robot.look_at.pos, robot.pos) > 1.5f)
        return robot.look_at;

      robot.look_until = 0.0;
    }

    if (const aim_s point = AccessPoint (now); point.kind != aim_e::none)
      return point;

    if (const aim_s errand = Errand (now); errand.kind != aim_e::none)
      return errand;

    // The newest marker first (shown within 5 s of each other: the nearest of them), the story's latest
    //   step.  (Over the City Ruins' rooftops three at once: put on the newest, the robot went back to
    //     the oldest, nearer, then was put up and down between them until the quiet time ran out)
    for ( const auto& g : robot.goals )
      robot.seen.try_emplace (g.id, now);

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
        const float  d = Flat (g.pos, robot.pos);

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
    const aim_s* goal    = newest ([&](const aim_s& a) { return fresh (a) && ! robot.reached.contains (a.id); });

    if (goal == nullptr)
      goal = newest (fresh);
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

    // A zone or someone it went for after the marker, where nothing happened: on to them until it gets there
    //   or is put there, not back to the marker once its 12 s are up.  (The Amusement Park's stage zone,
    //     38 m above the marker: back and forth every 18 s until the quiet time ran out.  The Bunker's
    //       commander, whose talk takes the story on: three tries at 60 FPS, none at 120)
    if (goal != nullptr && ! blocked && (robot.aim.kind == aim_e::zone || robot.aim.kind == aim_e::person) &&
          robot.reached.contains (goal->id))
    {
      const auto& list = robot.aim.kind == aim_e::zone ? robot.zones : robot.people;

      if (const aim_s* z = nearest (list, 1000.0f, [&](const aim_s& a) { return a.id == robot.aim.id && fresh (a); }); z != nullptr)
        return *z;
    }

    if (goal != nullptr && ! blocked)
      return *goal;

    // At the marker and nothing happens, or it can not get there: what else does the scene wait for
    //   around here?  (Blocked: 50 m.  In the Desert temple at 120 FPS the robot stood 36 m from the
    //     resident whose talk opens the way, at 60 FPS 28 m, and was put past them at 35 m)
    const float around = blocked ? 50.0f : 80.0f;

    // (Blocked for 40 s: no one more to talk to first.  The Bunker's command room has some 15 operators
    //   with talk of their own, and the robot went round them until nothing had happened for 90 s)
    const bool  asked  = blocked && now - robot.blocked_at > 40.0;

    // The one it is after already, wherever they walk
    if (robot.aim.kind == aim_e::person || robot.aim.kind == aim_e::zone)
    {
      const auto same = [&](const aim_s& a) { return a.id == robot.aim.id && fresh (a); };

      if (const aim_s* s = robot.aim.kind == aim_e::person ? (asked ? nullptr : nearest (robot.people, around, same))
                                                            : nearest (robot.zones, robot.aim.story && ! blocked ? 1000.0f : around, same); s != nullptr)
        return *s;
    }

    // At the marker and nothing happens: a zone the marker's own script waits for the player in is on
    //   the way the story takes, and the robot may have been put past it (the prologue factory's was 89 m
    //     back from the marker, and 45 m down); others nearby.  (Not on the way there: zones of the same
    //       script 55 to 120 m off, each put to, kept it from the marker that took the story on)
    if (const aim_s* z = blocked ? nullptr : nearest (robot.zones, 1000.0f, [&](const aim_s& a) { return a.story && fresh (a); }); z != nullptr)
      return *z;

    // (Nearby: on its own floor as well.  In the Bunker, a zone 29 m off by the map was 84 m up, round
    //   the ring, and the quiet time ran out before the robot gave up on it)
    const auto level = [&](const aim_s& a) { return fresh (a) && std::abs (a.pos.y - robot.pos.y) < 15.0f; };

    if (const aim_s* z = nearest (robot.zones, around, level); z != nullptr)
      return *z;

    if (const aim_s* p = asked ? nullptr : nearest (robot.people, around, level); p != nullptr)
      return *p;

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

    return *goal;
  }

  // Unaided: where it went, four times a second (logs\far_scene_trail_<scene>.tsv, the last run's)
  void
  Trail (double now)
  {
    static double run = 0.0;

    if (! runner.unaided)
      return;

    const auto path = std::filesystem::path (SK_GetConfigPath ()) / L"logs" /
                        std::format (L"far_scene_trail_{}.tsv", runner.scenes [runner.scene].index);

    // (Closed in between, to be read while it runs)
    const bool anew = std::exchange (run, runner.since) != runner.since;
    FILE*      file = _wfopen (path.c_str (), anew ? L"w" : L"a");

    if (file == nullptr)
      return;

    if (anew)
      fputs ("secs\tx\ty\tz\taim\tid\tax\tay\taz\tfoes\tway\n", file);

    fprintf ( file, "%.2f\t%.2f\t%.2f\t%.2f\t%s\t%08x\t%.1f\t%.1f\t%.1f\t%zu\t%zu/%zu%s\n", now - runner.since, robot.pos.x, robot.pos.y, robot.pos.z,
                KindName (robot.aim.kind), robot.aim.id, robot.aim.pos.x, robot.aim.pos.y, robot.aim.pos.z, robot.enemies.size (),
                  way.at, way.path.size (), way.state == way_s::found ? (way.whole ? " whole" : " part") : "" );
    fclose (file);
  }

  // Looks around, four times a second
  void
  Look (double now)
  {
    robot.scanned = now;

    Scan  ();
    Trail (now);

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
        Say (std::format ( "goes for {} {:08x} at {}, {:.0f} m away", (next.id & 0xFFFFFF00) == access_at ? "an access point, to save there," : KindName (next.kind), next.id, Text (next.pos),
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
      if (c.times >= 4 && c.nearest > 6.0f && next.obj != 0 && (! runner.unaided || (now - c.since > 15.0 && ! SK_FAR_EntityRate_IsBoss (next.type))))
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
  }

  // There is no way on
  void
  Stuck (double now, float dist)
  {
    robot.stuck_at = 0.0;
    way.state      = way_s::none;
    robot.stuck++;

    // Unaided: the same again a little later, from another place perhaps.  A picture of where it is
    const auto gives_up = [&](void)
    {
      if (now - robot.lost_at > 20.0)
      {
        robot.lost_at = now;
        SK::SteamAPI::TakeScreenshot (SK_ScreenshotStage::BeforeOSD, false);
      }

      Say (std::format ( "finds no way from {} to the {} {:08x} at {}, {:.0f} m away; the nearest it found is {}, {:.1f} m left", Text (robot.pos),
                           KindName (robot.aim.kind), robot.aim.id, Text (robot.aim.pos), dist,
                             way.path.empty () ? "none" : Text (way.path.back ().pos), way.path.empty () ? -1.0f : Left (way.path.back ().pos) ));

      runner.scenes [runner.scene].runs [runner.run].lost++;

      // (A zone it finds no way to a second time: not again for three minutes.  In the Resistance Camp one
      //   11 m below the floor took it 8 s of looking for a way, every 20 s)
      const auto failed = robot.failed.find ({ robot.aim.kind, robot.aim.id });

      robot.tried [{ robot.aim.kind, robot.aim.id }] = now + (robot.aim.kind != aim_e::goal && failed != robot.failed.end () && failed->second >= 2 ? 180.0 : 8.0);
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
    if (robot.aim.kind == aim_e::quest && (robot.aim.id & 0xFFFFFF00) == access_at)
    {
      robot.tried [{ robot.aim.kind, robot.aim.id }] = now + 60.0;
      robot.aim                                      = { };
      return;
    }

    // For a side quest: from another side, or to another place of its circle
    if (robot.aim.kind == aim_e::quest)
    {
      Say (std::format ( "finds no way from {} to {} for side quest {}, {:.0f} m away", Text (robot.pos), Text (robot.aim.pos), QuestName (robot.errand.quest), dist ));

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

    if (robot.aim.kind == aim_e::goal && robot.put != robot.aim.id)
    {
      Say (std::format ("is stuck {:.0f} m away at {}: looks for what opens the way", dist, Text (robot.pos)));

      robot.blocked    = robot.aim.id;
      robot.blocked_at = now;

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

      if (! StepTo (foot, robot.pos.x + (p.x - robot.pos.x) * t, robot.pos.z + (p.z - robot.pos.z) * t, on) || on.jump || on.pos.y < foot.y - 1.2f || on.pos.y > foot.y + 0.5f)
        return false;

      foot = on.pos;
    }

    return std::abs (foot.y - p.y) < 0.8f;
  }

  // Along the way; the stick's direction (false: none yet)
  bool
  Walk (double now, const vec_s& to, float dist, vec_s& next, bool& jump)
  {
    // Off the way: on the flight of stairs below too, where a dodge or a blow took it, for half a second
    const auto off_way = [&]
    {
      if (way.state != way_s::found || way.at >= way.path.size ())
        return false;

      const auto& p = way.path [way.at];

      if (Flat (p.pos, robot.pos) > 4.0f)
        return true;

      if (! runner.unaided || p.leap || p.climb >= 0 || p.pos.y - robot.pos.y < 2.6f)
        robot.below = now;

      return now - robot.below > 0.5;
    };

    // The target walks too, or the player is off the way (where there was none, another look can wait)
    if (way.state == way_s::none || ((way.whole || now - way.begun > 1.0) && (Flat (way.back ? way.goal : way.to, to) > 2.0f || off_way ())))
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
    }

    robot.gently = false;

    if (way.state == way_s::looking)
    {
      LookForWay (runner.unaided ? (way.secs > 1.0 && robot.enemies.empty () ? 20.0 : 10.0) : 6.0);

      // (No time lost: it stands still for the search)
      if (runner.unaided)
        robot.best_at = runner.moved = now;

      if (way.state != way_s::found)
        return false;

      if (way.whole || way.leg)
        robot.searches = 0;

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

      if (way.whole ? way.path.size () > 30 : Left (way.path.back ().pos) > 6.0f)
        Say (std::format ( "{} to {}: {} steps, {:.0f} m left, {} places and {} rays in {:.0f} ms", way.whole ? "a way" : way.leg ? "the first part of a long way" : "no whole way",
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

      // (Nearer to where it leaps from, and slower)
      const auto leaps_next = [](size_t i) { return i + 1 < way.path.size () && (way.path [i + 1].leap || way.path [i + 1].climb >= 0); };

      // (Not to be got to so exactly: something a metre off holds it.  From there then)
      const bool held = robot.stuck_at != 0.0 && now - robot.stuck_at > 1.2;

      // (Past a place already, or a post before it: on to one of the next that it gets to straight.  On the
      //   stairs round the prologue factory's big tank it went back to each it had passed, against the railing)
      if (runner.unaided && robot.stuck_at != 0.0 && now - robot.stuck_at > 0.4 && way.at < way.path.size ())
      {
        size_t last = way.at;

        while (last + 1 < way.path.size () && last < way.at + 4 && ! way.path [last + 1].leap && ! way.path [last + 1].jump && way.path [last + 1].climb < 0)
          last++;

        for ( size_t k = last ; k > way.at && ! way.path [way.at].leap && way.path [way.at].climb < 0 ; --k )
        {
          const auto& p = way.path [k].pos;

          if (std::abs (p.y - robot.pos.y) < 1.5f && Flat (p, robot.pos) < 4.0f && ((Straight (p) && Walkable (p)) || (held && k == way.at + 1 && Flat (way.path [way.at].pos, robot.pos) < 2.0f)))
          {
            way.at = k;
            break;
          }
        }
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

        Say (std::format ("leaps from {} to {}: {:.0f} m, {:+.1f} m up", Text (robot.pos), Text (to_), Flat (to_, robot.pos), to_.y - robot.pos.y));

        robot.leap                 = { robot.pos, to_, now, now, robot.pos.y };
        robot.leap_top             = robot.pos.y;
        robot.leap_low             = robot.pos.y;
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
        next = way.path [jump || way.path [ahead].jump || way.path [ahead].leap || leaps_next (way.at) ||
                          (runner.unaided && ! (Straight (way.path [ahead].pos) && Walkable (way.path [ahead].pos))) ? way.at : ahead].pos;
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

    // Something rays do not see: around it, and after that another way
    else if (now - robot.stuck_at > 2.0)
    {
      robot.stuck_at = 0.0;

      const bool on = way.state == way_s::found && way.at < way.path.size ();

      if (runner.unaided)
      {
        Say (std::format ("something is in the way at {}, to {}", Text (robot.pos), Text (on ? way.path [way.at].pos : to)));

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
          LearnBad (way.path [way.at].pos);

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

  // Each frame: what the gamepad does
  // Unaided: out of the way of an attack that comes, whatever it does otherwise
  void
  Evade (double now, float& x, float& y, uint32_t& buttons)
  {
    // The stick's directions on the ground (as Steer has them)
    float fx = robot.look.x - robot.cam.x, fz = robot.look.z - robot.cam.z;

    if (robot.form == form_e::mobile)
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

    if (! SK_FAR_RobotDodge_Way (now, right, up, plan, robot.form == form_e::foot ? 7.0f : 18.0f, true, open, to, dash, cut))
      return;

    x = to [0];
    y = to [1];

    // (No blow of its own meanwhile: it would not move)
    if (robot.form == form_e::foot)
      buttons &= ~(pad_x | pad_b);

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

        if (evades != 0.0 && robot.form == form_e::foot)
          PodAtShots (aimed, aim_x, aim_y, buttons);

        if (evades != 0.0)
          Evade (evades, to_x, to_y, buttons);

        if (runner.unaided)
          SK_FAR_RobotDodge_Pad (buttons, to_x, to_y);

        SK_FAR_DebugTools_RobotPad (buttons, to_x, to_y, aimed ? aim_x : turn, aimed ? aim_y : tilt);
      }
    } pad;

    if (s.loading)
      return;

    if (SaveGame (now, pad.buttons))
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

        tap (pad_b, 1.5);
      }

      // "Items Obtained" closes with confirm only, and counts as part of the cutscene before it (the Ocean
      //   Access Key at the end of scene 211).  Confirm does nothing to a cutscene
      if (cutscene && now - robot.blind > 40.0)
        tap (pad_a, 5.0);

      robot.stuck_at = robot.near_since = 0.0;
      return;
    }

    if (robot.blind != 0.0 && robot.blind_said == robot.blind)
      Say (std::format ("the player has the control again, after {:.1f} s", now - robot.blind));

    robot.blind = 0.0;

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

        const bool grave = hp <= SK_FAR_RobotDodge_Worst () && share < 0.9f;

        if (hp > 0 && (share < 0.5f || grave) && now - robot.healed > (grave ? 1.5 : 4.0))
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
            Say (std::format ("has {} of {} health and nothing to heal with", hp, most));
        }
      }
    }

    // (It shall come in as it does when nobody disturbs it.  Or the scene's start, with still:)
    if (robot.waits || (runner.still > 0.0 && now - runner.since < runner.still))
    {
      for ( const auto& [at, bits] : runner.presses )
      {
        if (const double t = now - runner.since - at; t >= 0.0 && t < 5.0 && std::fmod (t, 1.2) < 0.1)
          pad.buttons |= bits;
      }

      runner.moved = now;
      return;
    }

    // Asked to choose: the first answer, which takes the job or goes on with the story.  Asked for the third
    //   time in one talk, the last, which ends it.  (The Resistance Camp's guide: a list of things to ask)
    if (TalkOpen () && now - robot.talks_at > 10.0)
      robot.questions = 0;

    if (int answers = 0, at = 0; TalkAsks (answers, at))
    {
      if (! std::exchange (robot.chooses, true))
      {
        // (By someone it did not begin to talk to)
        if (now - robot.talked > 120.0 || Flat (robot.pos, robot.talk_at) > 2.0f)
          robot.held = true;

        robot.pressed = now;
        robot.talked  = now;
        robot.talk_at = robot.pos;
        robot.questions++;
        Say (std::format ("is asked to choose, {} answers: picks the {}", answers, robot.questions < 3 ? "first" : "last"));
      }

      const int want = robot.questions < 3 ? 0 : answers - 1;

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

    // A talk it began: it stays there till it is over.  (The window shuts between two lines now and then)
    if (TalkOpen ())
      robot.talks_at = now;

    //   At a marker, where the story may go on now, a while longer
    if (runner.trying == 0.0 && now - robot.talked < 120.0 && Flat (robot.pos, robot.talk_at) < 2.0f &&
          now - robot.talks_at < (robot.aim.kind == aim_e::goal ? 4.0 : 1.5))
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

      // (One talk goes on after a question or the trader's shop, its window gone for a few seconds)
      if (own && now - robot.listens > 3.0 && robot.aim.kind == aim_e::quest)
      {
        if (now - robot.errand.talked > 15.0)
          robot.errand.talks++;

        robot.errand.talked = now;
      }

      // (At a marker still shown: the talk changed nothing, another one first.  The camp's leader sends
      //   them to the traders and the guide, and says so again and again)
      if (own && now - robot.listens > 6.0 && robot.aim.kind == aim_e::goal && robot.heard_in == runner.place &&
            std::any_of (robot.goals.begin (), robot.goals.end (), [&](const aim_s& g) { return g.id == robot.aim.id; }))
      {
        if (robot.goals.size () > 1)
          Say ("the talk at the marker changed nothing: to another one first");

        AskAnew ();
        robot.reached.insert (robot.aim.id);
        robot.tried [{ aim_e::goal, robot.aim.id }] = now + 90.0;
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

    SK_FAR_ActionPrompt prompts [16];
    const int           prompt_count = SK_FAR_Input_ActionPrompts (prompts, 16);

    // (Not for everyone near: see Walks)
    robot.prompt = robot.calls = false;

    for ( int i = 0 ; i < prompt_count ; ++i )
    {
      const vec_s at = { prompts [i].pos [0], prompts [i].pos [1], prompts [i].pos [2] };

      robot.prompt |= prompts [i].kind != 0x3C && prompts [i].kind != 0x3E;
      // (Over a counter: the Resistance Camp's supply trader is talked to from 1.5 m off, no nearer)
      if (robot.aim.kind == aim_e::quest && robot.errand.person && Flat (at, robot.errand.mid) < 1.5f)
        robot.prompt = robot.calls = true;

      if (robot.aim.kind == aim_e::goal && Flat (at, robot.aim.pos) < 1.0f && Flat (robot.pos, robot.aim.pos) < 3.0f && std::abs (robot.pos.y - robot.aim.pos.y) < 2.0f)
        robot.prompt = robot.calls = true;

      for ( const auto& p : robot.people )
        robot.prompt |= Flat (at, p.pos) < 2.5f && (robot.aim.kind != aim_e::person || Flat (at, robot.aim.pos) < 2.5f);
    }

    // Something to operate, and not only someone to talk to: that is what it is there for
    for ( int i = 0 ; i < prompt_count && robot.enemies.empty () ; ++i )
    {
      const auto& p = prompts [i];

      if (p.kind == 0x3C || p.kind == 0x3E)
        continue;

      // (An item it took stays in the list, wherever the player is: the button for 5 s, 150 m from it)
      if (Flat ({ p.pos [0], p.pos [1], p.pos [2] }, robot.pos) > 8.0f)
        continue;

      // (The Bunker's terminals and access points: only their menu, with Quick Save first.  And the command
      //   room's lift is called by its button only when the robot wants it)
      if (bool skip = false, point = false; ring.on || runner.keeps)
      {
        Characters ([&](uint32_t handle, uintptr_t obj, uint32_t id)
        {
          if (handle == p.owner)
          {
            point = id == access_id;
            skip  = point || (ring.on && ((id == 0xF1004 && robot.lift.id != 0) || ClassOf (obj).find ("BaAccess") != std::string::npos));
          }
        });

        // (The one it came to save at, once)
        if (point && robot.aim.kind == aim_e::quest && (robot.aim.id & 0xFFFFFF00) == access_at &&
              robot.save.place != runner.place && now >= robot.save.not_before)
        {
          Say (std::format ("saves the game at the access point at {}", Text ({ p.pos [0], p.pos [1], p.pos [2] })));

          robot.save.before = SavedAt ();
          robot.save.step   = 7;
          robot.save.at     = now;
          return;
        }

        if (skip)
          continue;
      }

      double& until = robot.used [p.owner];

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
      }

      digital (false);
      boss.last = now;
      return;
    }

    if (now - robot.scanned > 0.25)
    {
      Look     (now);
      SaveSoon (now);
    }

    // (The ring turns in every frame the player walks)
    if (ring.obj != 0)
    {
      RingRead ();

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

        if (e.hp <= 0 || dist >= 100.0f || std::abs (p.y - robot.pos.y) >= 40.0f)
          continue;

        const float off  = std::abs (std::remainder (robot.facing - std::atan2 (p.x - robot.pos.x, p.z - robot.pos.z), 6.2831853f));
        const float cost = dist + 25.0f * off / 3.1415927f + (SK_FAR_Culling_OnScreen (&p.x, 0.05f) ? 0.0f : 60.0f)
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

      Say (std::format ("is on a ladder at {}: up it, to {}", Text (robot.pos), Text (head)));

      // (Taken by its top end: another way from there, next time)
      if (std::abs (robot.pos.y - head.y) < 1.5f)
        LearnBad (way.state == way_s::found && way.at < way.path.size () ? way.path [way.at].pos : robot.pos);

      robot.climb      = { robot.pos, head, now, now };
      robot.leap.begun = 0.0;
      robot.stuck_at   = 0.0;
      way.state        = way_s::none;
    }

    // On a leap: the button, again after 0.4 s and held to glide until the player is above the place, the
    //   stick on it.  Landed: the height stays the same
    if (robot.leap.begun != 0.0)
    {
      auto&        l    = robot.leap;
      const double t    = now - l.begun;
      const float  left = Flat (l.to, robot.pos);

      if (std::abs (robot.pos.y - l.y) > 0.01f || t < 0.5)
        l.still = now;

      l.y            = robot.pos.y;
      robot.leap_top = std::max (robot.leap_top, l.y);
      robot.leap_low = std::min (robot.leap_low, l.y);

      // (There is there: on a flight of stairs the height went on changing, for 7 s)
      if (now - l.still > 0.15 || t > 9.0 || (t > 1.2 && left < 1.0f && std::abs (robot.pos.y - l.to.y) < 0.8f))
      {
        const bool there = left < 2.5f && std::abs (robot.pos.y - l.to.y) < 1.5f;

        Say (std::format ("{} the leap at {} after {:.1f} s, {:.1f} m from where it meant to", there ? "lands" : "misses", Text (robot.pos), t, left));

        // (It never left the ground: the game does not let the player jump right now, as at the start of the
        //   prologue factory's first area.  Again then, up to five times)
        const bool jumped = robot.leap_top > l.from.y + 0.3f;

        if (! there && ! jumped && ++robot.grounded < 5)
          way.state = way_s::none;

        else if (! there)
        {
          // (Down a hole, where the game takes a fifth of the health and puts the player back up: never
          //   that deep again.  Not where it only came down on something in between: on the prologue factory's
          //     last stairs, the marker below them was then too deep, and it ran up and down for minutes.
          //     Nor where it never got off the edge, held by a railing)
          if (l.to.y < l.from.y - 6.0f && robot.leap_low < l.from.y - 5.0f && robot.pos.y > l.from.y - 3.0f)
            ground.abyss = std::max (ground.abyss, l.to.y + 3.0f);

          robot.grounded = 0;
          LearnBad    (l.to);
          LearnMissed (l.from, l.to);
          way.state = way_s::none;
        }

        else
          robot.grounded = 0;

        l.begun        = 0.0;
        robot.stuck_at = 0.0;
      }

      else
      {
        const bool high = l.to.y - l.from.y > 1.2f || Flat (l.to, l.from) > 3.0f;

        if (t < 0.1 || (high && t >= 0.4 && (t < 0.5 || left > 0.8f || robot.pos.y < l.to.y)))
          pad.buttons |= pad_a;

        if (left > 0.25f)
          Steer (l.to, pad.x, pad.y, pad.turn);

        const float push = left > 1.2f ? 1.0f : 0.5f;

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

      if (c.on == 0.0 ? now - c.begun > 6.0 : (c.off != 0.0 && now - c.off > 0.3) || now - c.on > 40.0)
      {
        const bool there = c.on != 0.0 && std::abs (robot.pos.y - c.head.y) < 2.5f;

        Say (std::format ("{} at {} after {:.1f} s", there ? "is up the ladder" : c.on == 0.0 ? "does not get on the ladder" : "came off the ladder", Text (robot.pos), now - c.begun));

        if (! there)
        {
          LearnBad (c.head);
          way.state = way_s::none;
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
          pad.y = 1.0f;

        robot.best_at = now;
        return;
      }
    }

    if (runner.unaided && runner.dodges)
      pad.evades = now;

    if (robot.aim.kind == aim_e::none)
      return;

    const bool  enemy = robot.aim.kind == aim_e::enemy;
    const bool  zone  = robot.aim.kind == aim_e::zone;
    float       dist  = InZone (robot.aim, robot.pos) && runner.unaided ? 0.0f : Flat (robot.aim.pos, robot.pos);
    const bool  quest = robot.aim.kind == aim_e::quest;
    const float reach = quest && (robot.aim.id & 0xFFFFFF00) == access_at ? 0.7f : robot.close ? 6.0f : enemy ? 2.5f : robot.aim.kind == aim_e::person ? 1.8f : quest && robot.errand.person && robot.errand.spot > 0 ? 0.4f : 1.2f;

    // 15 m nearer to the marker than ever: something happens.  (A marker 450 m off in the housing complex:
    //   the quiet time ended the run while the robot still got nearer, 66 m from it)
    if (robot.aim.kind == aim_e::goal)
    {
      const float d = std::hypot (robot.aim.pos.x - robot.pos.x, robot.aim.pos.y - robot.pos.y, robot.aim.pos.z - robot.pos.z);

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
      }

      //   (Once it has looked for what opens the way and is to be put there, 10 s: Pascal's upper floor
      //     again, back for the marker 18 s before the quiet time ran out)
      else if (const double wait = robot.put == robot.aim.id ? 10.0 : 40.0;
                 now - robot.best_at > wait && ! (dist <= reach && std::abs (robot.pos.y - robot.aim.pos.y) < 3.0f))
      {
        robot.best_at = now;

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

    bool stays = false;

    if (enemy)
    {
      // One that hangs, floats or stands high above: only the Pod gets there, from 8 to 20 m off, and
      //   the blade doesn't.  (The robot went right under it, where the Pod has a balcony in its way)
      const vec_s at   = AimPoint (robot.aim);
      const bool  high = robot.form == form_e::foot && at.y - robot.pos.y > 4.0f && std::abs (robot.aim.pos.y - robot.pos.y) > 3.0f && ! robot.aim.big;

      // A boss whose own place is far below or above, or one fought in the flight unit in the open: no one
      //   walks there.  From where it is, moving aside, while the Pod or the unit's guns shoot
      vec_s own = robot.aim.pos;
      Peek (robot.aim.obj + obj_pos, own);

      const float off    = Flat (at, robot.pos);
      const bool  bridge = robot.aim.type == bridge_id;
      const bool  huge   = runner.unaided && robot.form == form_e::foot && ! robot.riding && SK_FAR_EntityRate_IsBoss (robot.aim.type) && std::abs (own.y - robot.pos.y) > 10.0f;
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
      if (reaps ? off < 64.0f : arm ? Flat (struck, robot.pos) < 9.0f : aloof ? off < 12.0f || (! robot.riding && std::fmod (now, 6.0) < 1.5) : dist < (robot.aim.big ? 40.0f : 6.0f) && ! high)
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
          pad.buttons |= pad_rb;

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

      if (now - robot.fight_at > 20.0)
      {
        // (Not for long where the marker is: the scene is likely about this one)
        const bool here = ! robot.goals.empty () && std::any_of (robot.goals.begin (), robot.goals.end (), [&](const aim_s& g)
                                                                 { return Flat (g.pos, robot.aim.pos) < 40.0f; });

        Say (std::format ("leaves an enemy at {} for a while: nothing hurts it", Text (robot.aim.pos)));
        //   (Unaided and as whole as it was: it is not to be fought yet, as Engels while he gets up)
        const bool whole = runner.unaided && robot.aim.hp >= robot.aim.most && ! here;

        robot.skip [robot.aim.obj] = now + (whole ? 90.0 : here && ! (boss.on && robot.aim.type != boss.id) ? 4.0 : 30.0);
        robot.fight_at             = now;
      }

      // An ordinary enemy still up after a minute: its health went down now and then, never to the end
      //   (the Amusement Park's way in: 426 s at one 6 m away, never locked on, the marker 380 m on)
      else if (! boss.on && ! SK_FAR_EntityRate_IsBoss (robot.aim.type) && now - robot.fight_since > 60.0)
      {
        Say (std::format ("leaves an enemy at {} for two minutes: a minute on it, and it is still up", Text (robot.aim.pos)));
        robot.skip [robot.aim.obj] = now + 120.0;
        robot.fight_at             = robot.fight_since = now;
      }
    }

    if (stays)
      return;

    // (Not while far below it: under a marker in a room that is not loaded; nor far above it)
    if (((dist <= reach && (dist > 0.0f || ! enemy)) || robot.calls) && (enemy || std::abs (robot.pos.y - robot.aim.pos.y) < 8.0f))
    {
      robot.stuck_at = 0.0;

      pad.x = pad.y = 0.0f;

      if (enemy)
        return;

      if (robot.near_since == 0.0)
        robot.near_since = now;

      // The button to talk, open or take
      const double here = now - robot.near_since;

      // (Facing them)
      if (quest && robot.errand.person && here < 0.4 && Flat (robot.errand.mid, robot.pos) > 0.5f)
      {
        Steer (robot.errand.mid, pad.x, pad.y, pad.turn);
        pad.x *= 0.3f;
        pad.y *= 0.3f;
      }

      if (here > 0.8 && robot.prompt)
      {
        tap (pad_b, 1.2);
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

      // (Back to a marker soon: the way on may open meanwhile.  Nobody is asked twice on the way to one)
      if (here > (robot.prompt ? 6.0 : zone || quest ? 2.0 : 3.0))
      {
        // (A zone while it looks for what opens the way: two minutes.  Two zones by the Amusement Park's
        //   roller coaster, 25 s each, took turns until the scene's quiet time ran out)
        robot.tried [{ robot.aim.kind, robot.aim.id }] = now + (robot.aim.kind == aim_e::goal ? 12.0 : zone ? (robot.blocked != 0 ? 120.0 : 30.0) : quest ? 60.0 : 600.0);

        // (Unaided, the same zone again: each time later.  Two of them in the Resistance Camp, 30 s each,
        //   and it never came to talk to anyone there)
        if (zone && runner.unaided)
          robot.tried [{ robot.aim.kind, robot.aim.id }] += std::min (600.0, 60.0 * robot.walked [robot.aim.id]++);

        if (robot.aim.kind == aim_e::goal)
          robot.reached.insert (robot.aim.id);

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

    if (! enemy && (robot.riding || (runner.unaided && robot.form != form_e::foot)))
      return;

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
        out += std::format ("           side quests taken on: {}, finished: {}; saved the game {} times\n", r.taken, r.done, r.saved);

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
    //   Unaided likewise: the robot keeps out of the way of the attacks, and what hits it all the same is
    //     written down
    SK_FAR_DebugTools_Invulnerable (! boss.on && ! runner.unaided);
    SK_FAR_DebugTools_KeepHealth   (  boss.on || ( runner.unaided && ! runner.fair));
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

        else if (type.starts_with ("Area"))
        {
          array_s   shapes = { };
          uintptr_t shape  = 0;
          vec_s     p;

          if (Peek (act + 0x90, shapes) && shapes.count > 0 && shapes.count < 64 && Peek (shapes.data, shape) && Peek (shape + 0x40, p))
            line += std::format (", {} shape(s), the first at {} ({:.1f} m)", shapes.count, Text (p), Flat (p, robot.pos));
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

    // Dead: over.  (Not at a scene's first moments: the health is not there yet)
    if (int hp = 1; runner.fair && now - runner.since > 5.0 && ! state.loading)
    {
      const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

      if (player != 0 && Peek (player + obj_hp, hp) && hp <= 0)
      {
        EndRun (false, std::format ("the player died at {}, level {}", Text (robot.pos), SK_FAR_DebugTools_PlayerLevel ()));
        return;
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
      ground.abyss = -1e9f;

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
         ticks != runner.ticks || ticks == 0 || state.loading || SK_FAR_Game_CutscenePlaying () != 0 || Hacking () || robot.save.step != 0 )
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
      //   Fair: as a new game begins.  But with the save's settings (its part from 3974Ch on: the
      //     difficulty, the sound, the camera, what each button does): all of them 0, the game is on Easy
      //       and the jump and the dodge are on no button
      std::string image = runner.image;

      if (runner.fair)
      {
        constexpr size_t first = 0x3974C, last = 0x39904;

        if (image = SK_FAR_DebugTools_NewGameImage (); image.size () != runner.image.size ())
          image.assign (runner.image.size (), '\0');

        if (runner.image.size () >= last)
          image.replace (first, last - first, runner.image, first, last - first);
      }

      SK_FAR_DebugTools_QueueSaveImage (image);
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

// For the robot in a digital world: the first thing in the way from one place to another
bool
SK_FAR_SceneRunner_Ray (const float from [3], const float to [3], float hit [3], float normal [3])
{
  vec_s h, n;

  if (RayFunction () == nullptr || ! Ray ({ from [0], from [1], from [2] }, { to [0], to [1], to [2] }, &h, &n))
    return false;

  hit    [0] = h.x; hit    [1] = h.y; hit    [2] = h.z;
  normal [0] = n.x; normal [1] = n.y; normal [2] = n.z;

  return true;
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
    static const char* const steps [] = { "idle", "leaving the last scene", "starting", "waiting for the loading", "loading", "playing", "between runs" };

    const auto state = SK_FAR_EventTimeline_State ();

    std::string out = std::format ( "Scene {} of {}, run {}: {} for {:.0f} s, {}, {} parts passed, quiet for {:.0f} s\n",
                                      runner.scene + 1, runner.scenes.size (), runner.run + 1,
                                        steps [static_cast <int> (runner.step.load ())], Now () - runner.since, state.place, runner.passed,
                                          Now () - runner.moved );

    out += std::format ( "The player at {}, {}, goes for {} at {}\nWaits: {}\n", Text (robot.pos),
                           SK_FAR_Game_Player () != nullptr ? "in control" : "not in control", KindName (robot.aim.kind),
                             Text (robot.aim.pos), SK_FAR_EventTimeline_Waits () );

    out += SK_FAR_HackPlayer_WorldState ();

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
    runner.errands = 0;
    runner.keeps   = false;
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
                      " [errands[:<n>] (takes on side quests)] [save (saves the game in each part, put back at the end)]"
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

  // The way to a place from here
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
  runner.saved_invulnerable = SK_FAR_DebugTools_Invulnerable (! boss.on && ! runner.unaided);
  runner.saved_health       = SK_FAR_DebugTools_KeepHealth   (  boss.on || ( runner.unaided && ! runner.fair));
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

  HookPathViews ();
  Step (step_e::between);

  return std::format ( "{} scenes, {} runs each; the saves are copied to {}", runner.scenes.size (), runner.rates.size (),
                         SK_WideCharToUTF8 (runner.copy.wstring ()).c_str () );
}
