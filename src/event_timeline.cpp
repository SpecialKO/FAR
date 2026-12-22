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
// NieR:Automata - the event timeline (part of the FAR plug-in)
//
//   Show Event Timeline ([FAR.OSD] EventTimeline, FAR.EventTimeline): a strip over the bottom of
//     the screen with what the game did over the last seconds or minutes, in lanes on one time
//       axis, to find out why something went wrong (a cutscene that did not play, a script that
//         waits forever).  What lasts is a bar from its start to its end, what does not is a mark:
//           often the clue is a bar that does not end, or a cutscene that is ready and never plays.
//
//   At each frame's end (SK_FAR_EndFrameEx) FAR looks at the game's own lists.  Nothing is hooked
//     for it (the names of the signals come from debug_tools.cpp's hook of the name hash):
//
//     Game       the pause menu, loading, stopped and slow time, long frames, the player's death
//     Story      the current story phase (a number) and its part (a name)
//     Cutscenes  the 8 slots every event goes through (60h bytes each: +0 flags, +8 the event's
//                  number, +14 its state, +20 its files, +28 its player), and the 3 movie slots
//                    (368h bytes each: +10 state, +C0 the last picture shown or -1, +298 the file)
//     Scripts    the level scripts' event handlers (fps_fixes.cpp's list of their triggers): when
//                  each one runs, and scripts that come and go
//     Signals    the signals scripts are sent (each can be read for one frame), and their senders
//     Flags      the script flags and the debug flag groups behind them
//     Enemies    from the entity table: groups of a class that came together, their health, deaths
//     Issues     what FAR finds suspicious by itself, above all what the frame rate can do, see below
//     FAR        FAR's own doings that matter here: a live reload, a signal kept for a busy script
//
//   10 minutes are kept, also over a live reload of FAR and after the game exits, in
//     logs\far_event_timeline.tsv (text, one event a line).
//
//   The issues.  The game was made for 60 FPS, and a signal, for one, is there for one frame: for
//     1/60 s there, for half of that at 120 FPS.
//
//     * A signal that a script did not see, but would have within 1/60 s.  FAR's fixes catch those
//         (fps_fixes.cpp): they show as such, and as missed only while the fixes are off.
//     * A script that waits for a signal that came just before it began to wait, and that no script
//         took: it may wait forever.
//     * A flag that was on for less than 1/60 s.
//     * What takes another time than at 60 FPS: each script handler, cutscene and movie is timed, in
//         seconds and in frames, and the last runs at 60 FPS and at other rates are kept in
//           FAR_Timings.tsv.  As many frames but not as many seconds: something in it counts frames.
//             What takes a different time each time (the player's doing, mostly) tells nothing, and
//               neither does what was never seen at 60 FPS.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"EventTime"
#endif

#include <algorithm>
#include <atomic>
#include <bit>
#include <cfloat>
#include <cmath>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

bool __FAR_EventTimeline       = false; // the setting
bool __FAR_EventTimelineAlways = true;  // shown while playing too, else only with the control panel

extern bool SK_FAR_Reloaded;

namespace
{
  constexpr double kept_seconds = 600.0;
  constexpr size_t kept_items   = 12000;
  constexpr int    max_rows     = 8;
  constexpr size_t kept_runs    = 8;             // of each script and cutscene, at 60 FPS and at others
  constexpr double frame_60     = 1.0 / 60.0;

  enum lane_e : int { lane_game, lane_story, lane_cutscene, lane_script, lane_signal, lane_flag, lane_enemy, lane_issue, lane_far, lane_count };

  struct lane_s
  {
    const char* name;
    int         rows;   // at most
    ImU32       color;
    const char* tip;
  };

  // The colours tell neighbouring lanes apart (checked for colour blindness too); the names beside the
  //   lanes say what they are
  const lane_s lanes [lane_count] = {
    { "Game",      2, IM_COL32 (0x9c, 0x9c, 0x9c, 255),
      "The pause menu, loading, stopped and slow time, frames longer than 50 ms, the player's death." },
    { "Story",     1, IM_COL32 (0x98, 0x87, 0xef, 255),
      "The story's current phase and its part, as the game's scripts number and name them." },
    { "Cutscenes", 3, IM_COL32 (0xe7, 0x66, 0x24, 255),
      "Cutscenes (ev...) and movies (.usm).  Hollow: loading, or ready and waiting for its start.  "
      "Filled: playing.  One that stays hollow was never started." },
    { "Scripts",   6, IM_COL32 (0x33, 0x8c, 0xed, 255),
      "The level scripts' event handlers while they run, and handlers coming (+) and going (-)." },
    { "Signals",   4, IM_COL32 (0xd2, 0x8e, 0x05, 255),
      "Signals the scripts can react to: what happened, and who sent it.  Repeats within a second are one bar "
      "(x count).  #12345678: a name FAR does not know.  The game uses most of them only while it loads a save, "
      "so they are known after the next load." },
    { "Flags",     2, IM_COL32 (0x9c, 0x9c, 0x9c, 255),
      "The game's script flags (and its debug flags) turning on and off." },
    { "Enemies",   6, IM_COL32 (0x00, 0xa8, 0x88, 255),
      "Enemies (and other characters of the game's Em classes), one bar for those of a class that came "
      "together.  The fill is their health, the red lines are deaths." },
    { "Issues",    3, IM_COL32 (0x98, 0x87, 0xef, 255),
      "What may have gone wrong, above all because the game does not run at 60 FPS.\n\n"
      "Red (!): goes wrong.  Amber (!): may go wrong, or only looks like it.  Without a mark: FAR's fixes took "
      "care of it.\n\n"
      "FAR looks for signals that scripts missed, scripts that wait for what has already happened, flags that "
      "were on for less than 1/60 s, and scripts and cutscenes that take another time than they do at 60 FPS.  "
      "For the last it must have seen them at 60 FPS first, with the timeline on." },
    { "FAR",       1, IM_COL32 (0xef, 0xef, 0xef, 255),
      "What FAR did: a live reload, a signal it kept for a busy script." }
  };

  constexpr ImU32 color_text     = IM_COL32 (0xef, 0xef, 0xef, 255),
                  color_dim      = IM_COL32 (0x9c, 0x9c, 0x9c, 255),
                  color_grid     = IM_COL32 (255, 255, 255,  22),
                  color_critical = IM_COL32 (0xff, 0x5a, 0x5b, 255),
                  color_warning  = IM_COL32 (0xfb, 0xb3, 0x15, 255),
                  color_surface  = IM_COL32 (0x19, 0x19, 0x19, 216);

  enum status_e : uint8_t { status_none, status_warning, status_critical };

  struct sample_s { double t; float level; };

  struct item_s
  {
    double      t0     = 0.0;    // seconds, as Clock ()
    double      t1     = -1.0;   // -1: not over yet
    double      mid    = -1.0;   // since when it plays (cutscenes), -1: it has not
    uint64_t    key    = 0;      // which thing this is, while it is open
    uint32_t    count  = 1;      // repeats
    uint32_t    event  = 0;      // signals: the name's hash
    int         state  = -1;     // cutscenes: the last one in its details
    std::vector <std::pair <uint32_t, uint32_t>> senders; // signals: who sent them, how often each
    uint32_t    seen   = 0;      // the last tick that found it
    uint8_t     lane   = 0;
    uint8_t     row    = 0;
    uint8_t     status = status_none;
    bool        mark   = false;  // a moment, not a bar
    bool        early  = false;  // it was there before the recording began
    bool        waits  = false;  // hollow until mid
    std::string name;
    std::string detail;

    std::vector <sample_s> level;   // enemies: their health, 0 to 1
    std::vector <double>   deaths;

    // What is timed (scripts, cutscenes, movies)
    std::string what;               // its name in the list of times, "": it is not
    double      ran    = 0.0;       // seconds, without pauses
    uint32_t    frames = 0;
    bool        whole  = true;      // seen from its start to its end
    bool        late   = false;     // said to run for too long
  };

  using item_ptr = std::shared_ptr <item_s>;

  struct enemy_s
  {
    uint32_t  handle = 0;
    uintptr_t info   = 0;
    uintptr_t obj    = 0;
    int       hp     = 0, hp_max = 0;
    bool      dead   = false;
    bool      player = false;
    item_ptr  group;
  };

  struct group_s
  {
    item_ptr    item;
    std::string type;
    int         members = 0, alive = 0, killed = 0;
    int         there   = 0;   // of its members, in the entity table this tick
    int64_t     hp      = 0;
    int64_t     hp_max  = 0;   // of all that were in it
  };

  struct entity_s               // a slot of the game's entity table
  {
    uint32_t  handle, pad;
    uintptr_t info;
  };

  struct slot_s
  {
    uint32_t handle  = 0;
    int16_t  tries   = 0;      // looks since it came, until it is known
    bool     settled = true;
  };

  struct script_s
  {
    uintptr_t manager = 0;
    uint64_t  fiber   = 0;
    uint32_t  run     = 0;     // how many times it ran, for the key
    uint32_t  seen    = 0;
    bool      busy    = false;
    char      name [64] = { };
  };

  struct signal_in_s
  {
    uint32_t hash  = 0;
    uint64_t value = 0;
    double   t     = 0.0;
  };

  // A script looked for a signal
  struct wait_in_s
  {
    uintptr_t         cond   = 0;
    uint32_t          event  = 0, sender = 0;
    double            t      = 0.0;
    float             since  = 0.0f;
    bool              first  = false;
    SK_FAR_WaitResult result = SK_FAR_WaitResult::Waiting;
  };

  // A signal from a sender: when it last came (its frame's end), and when a script last took it
  struct said_s
  {
    double first = -1.0, last = -1.0;  // (it can be there for many frames)
    double taken = -1.0;
  };

  // A script that waits for a signal
  struct wait_s
  {
    uint32_t event  = 0, sender = 0;
    double   began  = 0.0, last = 0.0;
    double   before = -1.0;            // the signal came then, just before it began to wait
    double   waited = 0.0;
    double   frame  = 0.0;             // a frame's length when it began to wait
    bool     looked = false;           // in this tick
    item_ptr issue;
  };

  struct run_s { float secs, frames; };

  struct times_s { std::vector <run_s> at60, other; };

  struct
  {
    std::mutex lock;             // everything below

    std::atomic <bool> applied = false; // the recording runs
    bool     searched = false;
    bool     first    = false;   // the first tick: what is there came before the recording
    uint32_t tick     = 0;
    double   now      = 0.0;     // the last tick
    double   began    = 0.0;
    double   cost_us  = 0.0;     // a tick, averaged
    double   pruned   = 0.0;

    bool     forced   = false;   // the scene runner needs it
    uint64_t moves    = 0;       // the story's, the cutscenes' and the scripts' beginnings and ends

    std::vector        <item_ptr>              items;   // by start
    std::unordered_map <uint64_t, item_ptr>    open;
    std::unordered_map <uint64_t, item_ptr>    bursts;  // the last of each signal
    std::unordered_map <std::string, uint8_t>  rows;    // the row a name had last, by lane and name
    std::vector        <item_ptr>              in_row [lane_count][max_rows]; // what keeps a row from being free

    // The game's lists
    uintptr_t phase        = 0;
    uintptr_t event_slots  = 0;
    uintptr_t movie_slots  = 0;  // holds a pointer
    uintptr_t entity_table = 0;  // holds a pointer
    uintptr_t entity_count = 0;  // holds the number of slots

    // What they held last time
    std::vector        <entity_s>              table;
    std::vector        <slot_s>                slots;
    uint32_t                                   slots_used = 0;
    double                                     looked     = 0.0;   // through them
    uint32_t                                   looks      = 0;
    std::unordered_map <uint32_t, enemy_s>     enemies;
    std::vector        <group_s>               groups;
    std::unordered_map <uintptr_t, script_s>   scripts;
    int      handlers = 0, running = 0;
    uint32_t flags [0x38] = { };
    bool     flags_ok = false;
    int      speed = 0, speed_new = 0, speed_hold = 0;
    double   last_tick = 0.0;
    int      enemies_alive = 0;

    // The issues
    double   game_secs = 0.0, real_secs = 0.0;   // this frame's, 0 while the game is paused or loads
    float    step      = 1.0f;                   // ... in 60 FPS frames
    bool     loading   = false;
    uint32_t issues    = 0;
    std::string                                place;   // the story's part
    std::unordered_map <uint64_t,  said_s>     said;    // by event and sender
    std::unordered_map <uintptr_t, wait_s>     waits;   // by the script's condition object
    uint64_t wait_looks = 0;                            // of scripts for a signal, since it was turned on
    double   flag_on   [0x38][32] = { };                // since when, 0: it was on before
    uint8_t  flag_told [0x38][32] = { };
    std::unordered_map <std::string, times_s>  times;   // by place and name
    bool     times_read = false, times_new = false;

    // The view
    float    window   = 30.0f;   // seconds
    bool     paused   = false;   // stays where it is until Live
    bool     hovering = false;
    bool     dragged  = false;
    double   view_end = 0.0;     // the right edge
    item_ptr pinned;
    int      lane_rows [lane_count] = { };
    double   lane_low  [lane_count] = { };   // since when the lane needs fewer rows
    bool     off       [lane_count] = { };   // folded to a line
    std::string saved;
    double   saved_at = -1.0;
  } tl;

  // Signals come from the game's script thread, with its signal store locked
  struct
  {
    std::mutex                lock;
    std::vector <signal_in_s> queue;
    std::vector <wait_in_s>   waits;
  } signals_in;

  // The same clock in every copy of FAR
  double
  Clock (void)
  {
    static const double period = [] {
      LARGE_INTEGER f;
      QueryPerformanceFrequency (&f);
      return 1.0 / static_cast <double> (f.QuadPart);
    } ();

    LARGE_INTEGER t;
    QueryPerformanceCounter (&t);

    return static_cast <double> (t.QuadPart) * period;
  }

  // The time of day as FAR.log and SpecialK.log write it (UTC)
  std::string
  TimeOfDay (double t)
  {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime (&ft);

    ULARGE_INTEGER u;
    u.LowPart  = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;

    u.QuadPart -= static_cast <ULONGLONG> (std::max (Clock () - t, 0.0) * 1e7);

    ft.dwLowDateTime  = u.LowPart;
    ft.dwHighDateTime = u.HighPart;

    SYSTEMTIME st = { };
    FileTimeToSystemTime (&ft, &st);

    return std::format ("{:02}:{:02}:{:02}.{:03}", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
  }

  std::string
  Seconds (double s)
  {
    return s <  0.1 ? std::format ("{:.0f} ms", s * 1000.0) :
           s < 10.0 ? std::format ("{:.2f} s", s) :
           s < 60.0 ? std::format ("{:.1f} s", s) :
                      std::format ("{}:{:02} min", static_cast <int> (s) / 60, static_cast <int> (s) % 60);
  }

  // The game frees things on its own threads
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
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  template <typename T>
  bool
  Peek (uintptr_t src, T& out)
  {
    return PeekBytes (src, &out, sizeof (T));
  }

  void
  PeekText (uintptr_t src, char* dst, size_t len)
  {
    if (! PeekBytes (src, dst, len - 1))
      dst [0] = '\0';

    dst [len - 1] = '\0';

    for ( size_t i = 0 ; i < len && dst [i] != '\0' ; ++i )
    {
      if (dst [i] < 0x20 || dst [i] > 0x7E)
        dst [i] = '\0';
    }
  }

  // The class's name from MSVC's RTTI (vtable [-1]: the object locator, with the type's RVA at +0Ch),
  //   "" if there is none yet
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

    char raw [64] = { };
    PeekText (exe + head [3] + 0x10, raw, sizeof (raw));

    std::string name = raw;

    if (name.starts_with (".?AV")) name.erase  (0, 4);
    if (name.ends_with   ("@@"))   name.resize (name.size () - 2);

    return names.emplace (vtable, std::move (name)).first->second;
  }

  constexpr uint64_t
  Key (int lane, uint64_t what)
  {
    return (static_cast <uint64_t> (lane + 1) << 56) | (what & 0x00FFFFFFFFFFFFFFull);
  }

  // FNV-1a: the same in every copy of FAR
  uint64_t
  TextKey (const std::string& s)
  {
    uint64_t h = 0xcbf29ce484222325ull;

    for ( unsigned char c : s )
      h = (h ^ c) * 0x100000001b3ull;

    return h ^ (h >> 40);
  }

  ////////////////////////////////////////////////////////////////////////////
  // The history
  ////////////////////////////////////////////////////////////////////////////

  // The row an item goes to: the one its name had last if that is free, else the first that is
  //   (not free: something in it is open, or began so recently that the names would run into each other)
  uint8_t
  PickRow (int lane, const std::string& name, double t)
  {
    const int rows = lanes [lane].rows;

    if (rows <= 1)
      return 0;

    double busy [max_rows] = { };

    for ( int r = 0 ; r < rows ; ++r )
    {
      std::erase_if (tl.in_row [lane][r], [&](const item_ptr& i)
      {
        const double until = i->t1 < 0.0 ? DBL_MAX : std::max (i->t1, i->t0 + 3.0);

        busy [r] = std::max (busy [r], until);

        return until <= t;
      });
    }

    const std::string known = std::format ("{}|{}", lane, name);

    if (auto it = tl.rows.find (known); it != tl.rows.end () && busy [it->second] <= t)
      return it->second;

    int best = 0;

    for ( int r = 0 ; r < rows ; ++r )
    {
      if (busy [r] <= t)
      {
        best = r;
        break;
      }

      if (busy [r] < busy [best])
        best = r;
    }

    if (tl.rows.size () > 4096)
      tl.rows.clear ();

    tl.rows [known] = static_cast <uint8_t> (best);

    return static_cast <uint8_t> (best);
  }

  item_ptr
  Add (int lane, std::string name, std::string detail, double t, bool mark, uint8_t status = status_none)
  {
    auto item = std::make_shared <item_s> ();

    item->lane   = static_cast <uint8_t> (lane);
    item->row    = PickRow (lane, name, t);
    item->t0     = t;
    item->t1     = mark ? t : -1.0;
    item->mark   = mark;
    item->status = status;
    item->name   = std::move (name);
    item->detail = std::move (detail);
    item->seen   = tl.tick;

    if (lanes [lane].rows > 1)
      tl.in_row [lane][item->row].push_back (item);

    tl.items.push_back (item);

    if (lane == lane_story || lane == lane_cutscene || lane == lane_script)
      ++tl.moves;

    return item;
  }

  item_ptr
  Mark (int lane, std::string name, std::string detail = { }, uint8_t status = status_none)
  {
    return Add (lane, std::move (name), std::move (detail), tl.now, true, status);
  }

  // Cutscenes: what it is, then a line for each change of its state
  void
  Describe (item_s& item, const std::string& what, int state, const char* text)
  {
    const size_t first = item.detail.find ('\n');

    item.detail = what + (first != std::string::npos ? item.detail.substr (first) : std::string ());

    if (state != item.state && item.detail.size () < 2000)
      item.detail += std::format ("\n{}  {}", TimeOfDay (tl.now), text);

    item.state = state;
  }

  // Something that is there in this frame: its bar goes on as long as each tick says so
  item_s&
  Span (int lane, uint64_t what, const std::string& name, bool* fresh = nullptr)
  {
    const uint64_t key = Key (lane, what);

    auto& open = tl.open [key];

    if (fresh != nullptr)
      *fresh = (open == nullptr);

    if (open == nullptr)
    {
      open        = Add (lane, name, { }, tl.now, false);
      open->key   = key;
      open->early = tl.first;
    }

    open->seen = tl.tick;

    return *open;
  }

  // A signal, or a flag: those that repeat within a second are one item
  item_s&
  Burst (int lane, uint64_t what, const std::string& name, double t)
  {
    auto& last = tl.bursts [Key (lane, what)];

    if (last != nullptr && t - last->t1 < 1.0)
    {
      last->t1   = std::max (last->t1, t);
      last->mark = false;
      last->count++;
    }

    else
      last = Add (lane, name, { }, t, true);

    return *last;
  }

  // What may have gone wrong; the same again within a second is one item
  item_ptr
  Issue (const std::string& name, std::string detail, SK_FAR_IssueLevel level, double t)
  {
    item_s& i = Burst (lane_issue, TextKey (name), name, t);

    i.detail = std::move (detail);
    i.status = level == SK_FAR_IssueLevel::Certain  ? status_critical :
               level == SK_FAR_IssueLevel::Possible ? status_warning  : status_none;

    if (i.count == 1 && i.status != status_none)
      ++tl.issues;

    return tl.bursts [Key (lane_issue, TextKey (name))];
  }

  ////////////////////////////////////////////////////////////////////////////
  // How long things take, against 60 FPS
  ////////////////////////////////////////////////////////////////////////////
  struct typical_s
  {
    size_t runs   = 0;
    float  secs   = 0.0f, frames = 0.0f;  // the middle one's
    bool   steady = false;                // two or more, and (nearly) all the same
  };

  typical_s
  Typical (std::vector <run_s> runs)
  {
    typical_s t;

    t.runs = runs.size ();

    if (runs.empty ())
      return t;

    std::sort (runs.begin (), runs.end (), [](const run_s& a, const run_s& b) { return a.secs < b.secs; });

    const run_s& mid  = runs [(runs.size () - 1) / 2];
    const auto   near_ = std::count_if (runs.begin (), runs.end (), [&](const run_s& r)
                         { return std::abs (r.secs - mid.secs) <= std::max (0.045f, mid.secs * 0.03f); });

    t.secs   = mid.secs;
    t.frames = mid.frames;
    t.steady = runs.size () >= 2 && static_cast <size_t> (near_) * 3 >= runs.size () * 2;

    return t;
  }

  // 1: at 60 FPS, 2: at another rate, 0: too close to 60 to tell them apart
  int
  RateOf (const run_s& r)
  {
    const float fps = r.secs > 0.0f ? r.frames / r.secs : 0.0f;

    return fps >= 54.0f && fps <= 66.0f ? 1 : fps >= 75.0f || (fps > 0.0f && fps <= 48.0f) ? 2 : 0;
  }

  // A run at another rate next to those at 60 FPS.  False: as it should be, or nothing can be said.
  bool
  Differs (const typical_s& base, const run_s& x, std::string& how, std::string& why)
  {
    if (base.runs == 0 || base.secs < 0.4f || (base.runs > 1 && ! base.steady))
      return false;

    const float off = x.secs - base.secs;

    if (std::abs (off) <= std::max (0.05f, base.secs * 0.05f))
      return false;

    const float fps     = x.frames / x.secs;
    const float counted = base.frames / fps;    // how long it takes if all of it counts frames
    const bool  frames  = std::abs (x.frames - base.frames) <= std::max (2.0f, base.frames * 0.02f);

    why = std::format ( "{} at {:.0f} FPS, {} at 60 FPS\n{:.0f} frames and {:.0f} frames\n\n", Seconds (x.secs), fps, Seconds (base.secs),
                          x.frames, base.frames );

    if (frames)
    {
      how  = base.steady ? "counts frames" : "may count frames";
      why += base.steady
           ? std::format ("As many frames, but not as long: something in it counts frames instead of time.  (It took the same time "
                          "in {} runs at 60 FPS.)", base.runs)
           : std::string ("As many frames, but not as long: something in it may count frames instead of time.  It can be chance: it "
                          "was seen only once at 60 FPS.  Another run there tells.");
      return true;
    }

    // With one run there nobody knows if it always takes the same time
    if (! base.steady)
      return false;

    const float share = off / (counted - base.secs);

    if (share > 0.0f && share < 1.0f)
    {
      how  = std::format ("{:.0f} % {} than at 60 FPS", std::abs (off) / base.secs * 100.0f, off < 0.0f ? "shorter" : "longer");
      why += std::format ("It took the same time in {} runs at 60 FPS.  This fits something in it that counts frames instead of time, "
                          "for about {:.0f} % of it.", base.runs, share * 100.0f);
      return true;
    }

    if (base.runs < 3)
      return false;

    how  = std::format ("{:.0f} % {} than at 60 FPS", std::abs (off) / base.secs * 100.0f, off < 0.0f ? "shorter" : "longer");
    why += std::format ("It took the same time in {} runs at 60 FPS.  Counting frames does not explain the difference.", base.runs);

    return true;
  }

  // Something that is timed goes on in this frame
  void
  Time (item_s& i, const std::string& what, double secs)
  {
    if (i.what.empty ())
      i.what = what;

    if (secs <= 0.0)
      return;

    i.ran += secs;
    i.frames++;

    // Far longer than it ever took at 60 FPS: it may wait for what does not come
    if (i.late || (! i.whole) || i.early || i.ran < 5.0 || (i.frames % 30) != 0)
      return;

    auto it = tl.times.find (i.what);

    if (it == tl.times.end ())
      return;

    const typical_s base = Typical (it->second.at60);

    if (base.steady && i.ran > base.secs * 2.0 + 5.0)
    {
      i.late   = true;
      i.status = status_warning;

      Issue ( i.name + " does not end", std::format ( "It runs for {} already, and took {} in {} runs at 60 FPS: it may wait for "
                                                      "something that does not come.", Seconds (i.ran), Seconds (base.secs), base.runs ),
              SK_FAR_IssueLevel::Possible, tl.now );
    }
  }

  // ... and ended
  void
  TimeEnd (item_s& i)
  {
    if (i.what.empty () || i.frames == 0 || i.ran <= 0.0)
      return;

    const run_s run = { static_cast <float> (i.ran), static_cast <float> (i.frames) };

    i.detail += std::format ("\nIt ran for {} ({} frames, {:.0f} FPS)", Seconds (i.ran), i.frames, run.frames / run.secs);

    if ((! i.whole) || i.early || run.secs < 0.4f)
      return;

    const int rate = RateOf (run);

    if (rate == 0)
      return;

    times_s& t = tl.times [i.what];

    auto& runs = rate == 1 ? t.at60 : t.other;

    runs.push_back (run);

    if (runs.size () > kept_runs)
      runs.erase (runs.begin ());

    tl.times_new = true;

    std::string how, why;

    const typical_s base = Typical (t.at60);

    if (rate == 2)
    {
      if (Differs (base, run, how, why))
      {
        i.status  = std::max <uint8_t> (i.status, status_warning);
        i.detail += "\n" + i.name + " " + how;

        Issue (i.name + " " + how, why, SK_FAR_IssueLevel::Possible, tl.now);
      }
    }

    // Seen at another rate before 60 FPS: the comparison comes now, once
    else if (t.at60.size () <= 2 && ! t.other.empty () && Differs (base, t.other.back (), how, why))
      Issue (i.name + " " + how, why + "\n\nThis run at 60 FPS is only what FAR compared the earlier one with.", SK_FAR_IssueLevel::Possible, tl.now);
  }

  std::wstring
  TimesFileName (void)
  {
    return std::wstring (SK_GetConfigPath ()) + L"FAR_Timings.tsv";
  }

  bool
  SaveTimes (void)
  {
    if (! std::exchange (tl.times_new, false))
      return true;

    std::string out = "# FAR: how long the game's scripts and cutscenes take, for the event timeline (seconds:frames of the last runs)\r\n"
                      "# what\tat 60 FPS\tat other frame rates\r\n";

    auto list = [&](const std::vector <run_s>& runs)
    {
      for ( size_t i = 0 ; i < runs.size () ; ++i )
        out += std::format ("{}{:.3f}:{:.0f}", i == 0 ? "" : " ", runs [i].secs, runs [i].frames);
    };

    for ( const auto& [what, t] : tl.times )
    {
      out += what + "\t";  list (t.at60);
      out += "\t";         list (t.other);
      out += "\r\n";
    }

    FILE* f = _wfsopen (TimesFileName ().c_str (), L"wb", _SH_DENYWR);

    if (f == nullptr)
      return false;

    const bool ok = fwrite (out.data (), 1, out.size (), f) == out.size ();

    fclose (f);

    return ok;
  }

  void
  ReadTimes (void)
  {
    if (std::exchange (tl.times_read, true))
      return;

    FILE* f = _wfsopen (TimesFileName ().c_str (), L"rb", _SH_DENYNO);

    if (f == nullptr)
      return;

    char line [1024];

    while (fgets (line, sizeof (line), f) != nullptr && tl.times.size () < 20000)
    {
      if (line [0] == '#')
        continue;

      char* at60  = strchr (line, '\t');
      char* other = at60 != nullptr ? strchr (at60 + 1, '\t') : nullptr;

      if (other == nullptr || at60 == line)
        continue;

      *at60++  = '\0';
      *other++ = '\0';

      auto read = [](const char* p, std::vector <run_s>& runs)
      {
        run_s r    = { };
        int   used = 0;

        while (runs.size () < kept_runs && sscanf_s (p, " %f:%f%n", &r.secs, &r.frames, &used) == 2)
        {
          if (r.secs > 0.0f && r.frames > 0.0f)
            runs.push_back (r);

          p += used;
        }
      };

      times_s& t = tl.times [line];

      read (at60,  t.at60);
      read (other, t.other);
    }

    fclose (f);
  }

  // Bars the last tick did not find are over; old items go
  void
  CloseAndPrune (void)
  {
    std::erase_if (tl.open, [](const auto& o)
    {
      if (o.second == nullptr)
        return true;

      if (o.second->seen == tl.tick)
        return false;

      o.second->t1 = tl.now;

      if (o.second->lane == lane_story || o.second->lane == lane_cutscene || o.second->lane == lane_script)
        ++tl.moves;

      TimeEnd (*o.second);
      return true;
    });

    // (While it loads nobody sees the file being written)
    if (tl.loading && tl.times_new)
      SaveTimes ();

    if (tl.now - tl.pruned < 1.0 && tl.items.size () <= kept_items)
      return;

    tl.pruned = tl.now;

    const double oldest = tl.now - kept_seconds;
    size_t       extra  = tl.items.size () > kept_items ? tl.items.size () - kept_items + kept_items / 10 : 0;

    std::erase_if (tl.items, [&](const item_ptr& i)
    {
      if (i->t1 < 0.0)
        return false;

      if (i->t1 < oldest)
        return true;

      if (extra == 0)
        return false;

      --extra;
      return true;
    });

    std::erase_if (tl.bursts, [](const auto& b) { return b.second == nullptr || tl.now - b.second->t1 > 2.0; });
    std::erase_if (tl.said,   [](const auto& s) { return tl.now - std::max (s.second.last, s.second.taken) > 10.0; });
    std::erase_if (tl.waits,  [](const auto& w) { return tl.now - w.second.last > 60.0; });
  }

  // The cutscenes' slots
  struct event_s
  {
    uint32_t flags;                      // 1 in use, 2 wanted, 4 asked to start, 80000000h being replaced
    int32_t  folder, number, sub;
    int32_t  param, state, step, delay;
    uint64_t files, player;
    uint8_t  rest [0x60 - 0x30];
  };

  static_assert (sizeof (event_s) == 0x60);

  uintptr_t
  FindEventSlots (void)
  {
    // Their update: ... | lea r15,[slots] | mov eax,r14d | mov rcx,r15 | test byte [rcx],1
    static uint8_t* const events = SK_FAR_Input_FindPattern ( "Event slots",
      "41 56 41 57 48 83 EC 28 45 33 F6 4C 8D 3D ?? ?? ?? ?? 41 8B C6 49 8B CF F6 01 01" );

    if (events == nullptr)
      return 0;

    int32_t disp = 0;
    memcpy (&disp, events + 14, 4);

    return reinterpret_cast <uintptr_t> (events + 18 + disp);
  }

  std::atomic <uintptr_t> cutscene_slots { 0 };

  ////////////////////////////////////////////////////////////////////////////
  // Each tick: what the game's lists hold
  ////////////////////////////////////////////////////////////////////////////
  void
  FindLists (void)
  {
    if (std::exchange (tl.searched, true))
      return;

    auto rel = [](uint8_t* at, int disp_at, int next) -> uintptr_t
    {
      int32_t disp = 0;
      memcpy (&disp, at + disp_at, 4);

      return reinterpret_cast <uintptr_t> (at + next + disp);
    };

    // lea rcx,[phase manager] | call get | mov rbx,[rsp+30h] | cmp eax,0FA0h
    uint8_t* phase = SK_FAR_Input_FindPattern ( "Current phase",
      "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 5C 24 30 3D A0 0F 00 00 ?? 1C" );

    // sub rsp,28h | movsxd r8,[count] | mov rax,[slots] | test r8,r8 | jle | mov r9d,[...] | add rax,48h |
    //   cmp dword [rax-38h],0
    uint8_t* movies = SK_FAR_Input_FindPattern ( "Movie slots",
      "48 83 EC 28 4C 63 05 ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ?? 4D 85 C0 7E 41 44 8B 0D ?? ?? ?? ?? 48 83 C0 48 83 78 C8 00" );

    if (phase  != nullptr) tl.phase       = rel (phase,       3, 7);
    tl.event_slots = FindEventSlots ();
    if (movies != nullptr) tl.movie_slots = rel (movies + 11, 3, 7);

    SK_FAR_DebugTools_EntityTable (tl.entity_table, tl.entity_count);

    SK_LOGi0 ( L"Event timeline: story phase %ls, event slots %ls, movie slots %ls, entities %ls",
                 tl.phase       != 0 ? L"found" : L"missing", tl.event_slots  != 0 ? L"found" : L"missing",
                 tl.movie_slots != 0 ? L"found" : L"missing", tl.entity_table != 0 ? L"found" : L"missing" );
  }

  void
  TickGame (void)
  {
    const auto&  g  = SK_FAR_Game_Globals ();
    const double dt = tl.last_tick > 0.0 ? tl.now - tl.last_tick : 0.0;

    tl.game_secs = 0.0;
    tl.real_secs = 0.0;

    if (! g.ready)
      return;

    uint32_t phase = 1, not_loading = 1;

    if (g.pause_phase != nullptr) Peek (reinterpret_cast <uintptr_t> (g.pause_phase), phase);
    if (g.not_loading != nullptr) Peek (reinterpret_cast <uintptr_t> (g.not_loading), not_loading);

    const bool loading = not_loading == 0;

    tl.loading = loading;

    if (loading)
      Span (lane_game, 1, "Loading");

    if (phase > 1)
      Span ( lane_game, 2ull + phase, phase == 2 ? std::string ("Pause menu")   :
                                      phase == 4 ? std::string ("Pause screen") : std::format ("Pause ({})", phase) );

    // A frame the player sees as a hitch; loading screens have their own
    if (dt > 0.050 && ! loading)
      Mark (lane_game, std::format ("Long frame {:.0f} ms", dt * 1000.0), { }, status_warning);

    // The game's time against the clock's, once it is so for 3 frames (a hitch is not)
    float step = 0.0f;

    if (dt > 0.0 && SK_FAR_DebugTools_TimeStep (step))
    {
      const float scale = static_cast <float> (step / (dt * 60.0));
      const int   speed = step <= 0.0f ? 1 : scale < 0.8f ? 2 : 0;

      if (step > 0.0f)
        tl.step = step;

      if (phase <= 1 && ! loading)
      {
        tl.real_secs = dt;
        tl.game_secs = std::max (step, 0.0f) * frame_60;
      }

      if (speed != tl.speed)
      {
        if (speed != std::exchange (tl.speed_new, speed))
          tl.speed_hold = 0;

        if (++tl.speed_hold >= 3)
          tl.speed = speed;
      }

      else
        tl.speed_hold = 0;

      if (tl.speed != 0 && phase <= 1 && ! loading)
      {
        item_s& item = Span (lane_game, 0x100ull + tl.speed, tl.speed == 1 ? "Time stopped" : "Slow time");

        if (tl.speed == 2 && speed == 2 && item.detail.empty ())
          item.detail = std::format ("The game's time runs at {:.0f} % of the clock's", scale * 100.0f);
      }
    }

    // Script flags (and the debug flag groups behind them): which changed
    if (g.flags != nullptr)
    {
      uint32_t flags [0x38] = { };

      if (PeekBytes (reinterpret_cast <uintptr_t> (g.flags) - 0x80, flags, sizeof (flags)))
      {
        for ( int i = 0 ; i < 0x38 && tl.flags_ok ; ++i )
        {
          uint32_t diff = flags [i] ^ tl.flags [i];

          for ( uint32_t mask = 0x80000000 ; diff != 0 && mask != 0 ; mask >>= 1 )
          {
            if ((diff & mask) == 0)
              continue;

            diff &= ~mask;

            // "script #310 (+24 00000200)": the place is only for the tooltip
            const std::string full = SK_FAR_DebugTools_FlagName (i, mask),
                              name = full.substr (0, full.find (" (")),
                              now  = (flags [i] & mask) != 0 ? "on" : "off";

            item_s& item = Burst (lane_flag, (static_cast <uint64_t> (i + 1) << 32) + mask, name, tl.now);

            item.name   = name + (item.count > 1 ? " on/off, now " : " ") + now;
            item.detail = std::format ("Flag {}\n{}: {}", full, TimeOfDay (tl.now), now) +
                            (item.detail.empty () ? "" : item.detail.substr (std::min (item.detail.find ('\n'), item.detail.size ())).substr (0, 600));

            // On for less than a frame at 60 FPS (said 3 times for each flag).  Not as a menu opens or the
            //   game loads: some are on for one frame then, and nothing of the game's own runs.
            const int    bit   = std::countr_zero (mask);
            const bool   on    = (flags [i] & mask) != 0;
            const double since = std::exchange (tl.flag_on [i][bit], on ? tl.now : 0.0);

            if ((! on) && since > 0.0 && tl.now - since < frame_60 * 0.9 && tl.step < 0.9f && tl.real_secs > 0.0 && tl.flag_told [i][bit] < 3)
            {
              tl.flag_told [i][bit]++;

              Issue ( std::format ("{} on for {} only", name, Seconds (tl.now - since)),
                      std::format ("Flag {}\n\nAt 60 FPS it is on for at least 1/60 s (17 ms).  What looks at it every frame sees it anyway; "
                                   "what looks less often may not.", full), SK_FAR_IssueLevel::Possible, tl.now );
            }
          }
        }

        memcpy (tl.flags, flags, sizeof (flags));
        tl.flags_ok = true;
      }
    }
  }

  void
  TickStory (void)
  {
    uint32_t phase = 0;

    if (tl.phase == 0 || ! Peek (tl.phase, phase))
      return;

    char part [32] = { };
    PeekText (tl.phase + 8, part, sizeof (part));

    const std::string name =
      part [0] != '\0' ? std::format ("{:04X}  {}", phase, part) : std::format ("{:04X}", phase);

    tl.place = part [0] != '\0' ? std::string (part) : name;

    Span (lane_story, TextKey (name), name);
  }

  void
  TickCutscenes (void)
  {
    // The events' slots
    event_s events [8] = { };

    if (tl.event_slots != 0 && PeekBytes (tl.event_slots, events, sizeof (events)))
    {
      static const char* const states [] = { "free", "loading its files", "ready, waiting for its start", "playing",
                                             "ending", "freeing its files", "failed" };

      for ( int i = 0 ; i < 8 ; ++i )
      {
        const event_s& e = events [i];

        if ((e.flags & 1) == 0)
          continue;

        bool        fresh = false;
        std::string name  = std::format ("ev{:04x}", e.number & 0xFFFF);

        if (e.sub > 0)
          name += std::format ("-{}", e.sub);

        item_s& item = Span ( lane_cutscene, (static_cast <uint64_t> (i + 1) << 32) | static_cast <uint32_t> (e.number),
                              name, &fresh );

        if (fresh)
          item.waits = true;

        const char* state =
          e.state >= 0 && e.state < static_cast <int> (std::size (states)) ? states [e.state] : "?";

        if ((e.state == 3 || e.state == 4) && item.mid < 0.0)
          item.mid = tl.now;

        if (e.state == 3)
          Time (item, "cutscene|" + name, tl.real_secs);

        if (e.state == 6 && item.status != status_critical)
        {
          item.status = status_critical;
          item.name  += "  FAILED";

          Issue ( name + " failed", "The game gave this cutscene up (its state is 6).  That is not necessarily the frame rate's doing.",
                  SK_FAR_IssueLevel::Certain, tl.now );
        }

        Describe ( item, std::format ("Cutscene, slot {}, state {}, flags {:X}", i, e.state, e.flags), e.state | ((e.flags & 4) << 8),
                   std::format ("{}{}", state, e.state <= 2 && (e.flags & 4) != 0 ? ", asked to start" : "").c_str () );
      }
    }

    // The movies' slots
    uintptr_t movies = 0;

    if (tl.movie_slots == 0 || ! Peek (tl.movie_slots, movies) || movies == 0)
      return;

    for ( int i = 0 ; i < 3 ; ++i )
    {
      const uintptr_t m = movies + static_cast <uintptr_t> (i) * 0x368;

      uint32_t state = 0;
      int32_t  shown = -1;

      if (! (Peek (m + 0x10, state) && Peek (m + 0xC0, shown)) || state == 0)
        continue;

      char file [64] = { };
      PeekText (m + 0x298, file, sizeof (file));

      const char*       slash = strrchr (file, '/');
      const std::string name  = slash != nullptr ? slash + 1 : file [0] != '\0' ? file : "movie";

      bool    fresh = false;
      item_s& item  = Span ( lane_cutscene, (static_cast <uint64_t> (i + 0x10) << 48) | (TextKey (name) & 0xFFFFFFFFFFFFull),
                             name, &fresh );

      if (fresh)
        item.waits = true;

      if (shown >= 0 && item.mid < 0.0)
        item.mid = tl.now;

      if (shown >= 0)
        Time (item, "movie|" + name, tl.real_secs);

      Describe ( item, shown >= 0 ? std::format ("Movie, slot {}, state {}, picture {}", i, state, shown)
                                  : std::format ("Movie, slot {}, state {}, no picture shown yet", i, state),
                 static_cast <int> (state) | (shown >= 0 ? 0x100 : 0),
                 std::format ("state {}{}", state, shown >= 0 ? ", shows its pictures" : "").c_str () );
    }
  }

  constexpr uint64_t
  SignalKey (uint32_t event, uint32_t sender)
  {
    return (static_cast <uint64_t> (event) << 32) | sender;
  }

  std::string
  SignalName (uint32_t event, uint32_t sender)
  {
    return SK_FAR_DebugTools_HashName (event) + (sender != 0 ? " from " + SK_FAR_DebugTools_HashName (sender) : std::string ());
  }

  void
  NameSignal (item_s& item)
  {
    item.name   = SK_FAR_DebugTools_HashName (item.event);
    item.detail = "A signal for the scripts, sent by:";

    if (item.senders.size () > 1)
      item.name += std::format (" from {}", item.senders.size ());

    else if (item.senders [0].first != 0)
      item.name += " from " + SK_FAR_DebugTools_HashName (item.senders [0].first);

    for ( size_t i = 0 ; i < item.senders.size () && i < 24 ; ++i )
    {
      const auto& [sender, count] = item.senders [i];

      item.detail += "\n" + (sender != 0 ? SK_FAR_DebugTools_HashName (sender) : std::string ("(nobody)"));

      if (count > 1)
        item.detail += std::format (" x{}", count);
    }

    if (item.senders.size () > 24)
      item.detail += std::format ("\nand {} more", item.senders.size () - 24);
  }

  void
  TickScripts (void)
  {
    static SK_FAR_ScriptTrigger list [4096];

    const size_t n = SK_FAR_FPSFixes_ScriptTriggers (list, std::size (list));

    // Handlers that came and went, by script
    struct change_s { uintptr_t manager; int count; std::string names; std::string first; };

    std::vector <change_s>                      came, went;
    std::vector <std::pair <uintptr_t, item_ptr>> cut;        // handlers that went while they ran, by script
    bool                                        learned = false;

    auto note = [](std::vector <change_s>& to, uintptr_t manager, const char* name)
    {
      auto it = std::find_if (to.begin (), to.end (), [&](const change_s& c) { return c.manager == manager; });

      if (it == to.end ())
        it = to.insert (to.end (), { manager, 0, { }, name });

      if (it->count++ < 24)
        it->names += (it->names.empty () ? "" : "\n") + std::string (name);
    };

    tl.handlers = static_cast <int> (n);
    tl.running  = 0;

    for ( size_t i = 0 ; i < n ; ++i )
    {
      const auto& t = list [i];

      auto [it, added] = tl.scripts.try_emplace (t.trigger);
      auto& s          = it->second;

      // The same address, another handler
      if (! added && (s.manager != t.script || strncmp (s.name, t.name, sizeof (s.name)) != 0))
      {
        note (went, s.manager, s.name);

        s     = { };
        added = true;
      }

      if (added)
      {
        s.manager = t.script;
        strncpy_s (s.name, t.name, _TRUNCATE);

        if (! tl.first)
          note (came, t.script, t.name);

        // area_talk1_HIT waits for HIT: from area_talk1, then
        const std::string event = "_" + SK_FAR_DebugTools_HashName (t.event);
        const std::string name  = t.name;

        if (const size_t at = name.rfind (event); at != std::string::npos && at > 0)
          learned |= SK_FAR_DebugTools_AddName (t.sender, name.substr (0, at).c_str ());
      }

      if (t.busy)
      {
        // Another fiber: it ended and started again between two ticks
        if (s.busy && t.fiber != s.fiber)
          ++s.run;

        ++tl.running;

        item_s& item = Span (lane_script, t.trigger * 16 + (s.run & 15), t.name);

        if (item.detail.empty ())
        {
          item.detail = std::format ( "A script's event handler, while it runs\nStarted by: {}{}", SK_FAR_DebugTools_HashName (t.event),
                                        t.sender != 0 ? " from " + SK_FAR_DebugTools_HashName (t.sender) : std::string () );

          tl.said [SignalKey (t.event, t.sender)].taken = tl.now;
        }

        Time (item, item.what.empty () ? tl.place + "|" + t.name : item.what, tl.game_secs);
      }

      s.busy  = t.busy;
      s.fiber = t.fiber;
      s.seen  = tl.tick;
    }

    std::erase_if (tl.scripts, [&](const auto& s)
    {
      if (s.second.seen == tl.tick)
        return false;

      note (went, s.second.manager, s.second.name);

      if (s.second.busy)
      {
        if (auto o = tl.open.find (Key (lane_script, s.first * 16 + (s.second.run & 15))); o != tl.open.end ())
          cut.emplace_back (s.second.manager, o->second);
      }

      return true;
    });

    // One that is for one time goes as it ends.  With the whole script it did not end, it was stopped.
    for ( const auto& [manager, item] : cut )
    {
      const bool there = std::any_of (tl.scripts.begin (), tl.scripts.end (), [&](const auto& s) { return s.second.manager == manager; });
      const auto same  = std::find_if (went.begin (), went.end (), [&](const change_s& c) { return c.manager == manager; });

      if (! there && same != went.end () && same->count > 1 && item != nullptr)
        item->whole = false;
    }

    auto tell = [](const std::vector <change_s>& changes, bool plus)
    {
      for ( const auto& c : changes )
      {
        Mark ( lane_script, c.count == 1 ? std::format ("{}{}", plus ? "+" : "-", c.first)
                                         : std::format ("{}{} handlers ({}...)", plus ? "+" : "-", c.count, c.first),
               std::format ( "{} of a script, {}:\n{}{}", c.count == 1 ? "An event handler" : "Event handlers",
                             plus ? "waiting for their events from here on" : "gone (done, or the script ended)", c.names,
                             c.count > 24 ? "\n..." : "" ) );
      }
    };

    tell (went, false);
    tell (came, true);

    // Signals from before the handler came have their sender's name now too
    if (learned)
    {
      for ( auto& i : tl.items )
        if (i->lane == lane_signal && ! i->senders.empty ())
          NameSignal (*i);
    }
  }

  void
  TickSignals (void)
  {
    std::vector <signal_in_s> queue;

    {
      std::scoped_lock lock (signals_in.lock);
      queue.swap (signals_in.queue);
    }

    std::vector <item_s *> changed;

    for ( const auto& s : queue )
    {
      const std::string event  = SK_FAR_DebugTools_HashName (s.hash);
      const uint32_t    sender = static_cast <uint32_t> (s.value); // (the upper half holds whatever was there)

      item_s& item = Burst (lane_signal, s.hash, event, s.t);

      auto it = std::find_if (item.senders.begin (), item.senders.end (), [&](const auto& o) { return o.first == sender; });

      if (it != item.senders.end ())
        it->second++;

      else if (item.senders.size () < 256)
        item.senders.emplace_back (sender, 1);

      item.event = s.hash;

      changed.push_back (&item);

      said_s& said = tl.said [SignalKey (s.hash, sender)];

      if (s.t - said.last > 0.1)
        said.first = s.t;

      said.last = s.t;
    }

    std::sort (changed.begin (), changed.end ());
    changed.erase (std::unique (changed.begin (), changed.end ()), changed.end ());

    for ( item_s* item : changed )
      NameSignal (*item);
  }

  // Scripts that wait for a signal (wait_signal and the like look for it every frame)
  void
  TickWaits (void)
  {
    std::vector <wait_in_s> queue;

    {
      std::scoped_lock lock (signals_in.lock);
      queue.swap (signals_in.waits);
    }

    const bool fast = tl.step < 0.9f;   // above 60 FPS

    tl.wait_looks += queue.size ();

    for ( const auto& in : queue )
    {
      wait_s&        w    = tl.waits [in.cond];
      const uint64_t what = SignalKey (in.event, in.sender);

      // (The game uses the memory again)
      if (in.first || w.event != in.event || w.sender != in.sender)
      {
        w        = { };
        w.event  = in.event;
        w.sender = in.sender;
        w.began  = in.first ? in.t - in.since : in.t;
        w.frame  = tl.step * frame_60;

        // It came just before, and no script took it
        if (auto s = tl.said.find (what); in.first && s != tl.said.end ())
        {
          const said_s& said = s->second;

          if (said.last > 0.0 && said.last <= w.began && w.began - said.last < 2.0 && said.taken < said.first - 0.1)
            w.before = said.last;
        }
      }

      w.last   = in.t;
      w.looked = true;

      if (in.result == SK_FAR_WaitResult::Waiting)
        continue;

      const std::string name = SignalName (in.event, in.sender);

      if (in.result != SK_FAR_WaitResult::Got)
      {
        const bool        caught = in.result == SK_FAR_WaitResult::Caught;
        const std::string text   =
          std::format ("A script waits for this signal, and did not look for {:.0f} ms, in which it came and went.  ", in.since * 1000.0f);

        // At 60 FPS the signal is there for longer than that
        if (in.since < frame_60 && fast)
          Issue ( std::format ("{} {} by a script", name, caught ? "nearly missed" : "missed"),
                  text + "At 60 FPS the signal would still have been there." +
                  (caught ? "\n\nFAR looked back and gave it to the script, so nothing is lost."
                          : "\n\nFAR's fix for this is off (Fix Frame-Counted Animations)."),
                  caught ? SK_FAR_IssueLevel::Handled : SK_FAR_IssueLevel::Certain, in.t );

        else
          Mark ( lane_far, std::format ("{}: {}", caught ? "Signal caught" : "Signal lost", name),
                 text + "Not the frame rate's doing: the game alone loses it at 60 FPS too." );
      }

      if (w.issue != nullptr)
        w.issue->detail += std::format ("\n\n{}: the signal came (again) after {}, and the script goes on.", TimeOfDay (in.t), Seconds (in.t - w.began));

      if (in.result == SK_FAR_WaitResult::Missed)
        continue;

      tl.said [what].taken = in.t;
      tl.waits.erase (in.cond);
    }

    // Those that wait for what was there just before, and still do
    for ( auto& [cond, w] : tl.waits )
    {
      if (! std::exchange (w.looked, false))
        continue;

      w.waited += tl.real_secs;

      if (w.before < 0.0 || w.issue != nullptr)
        continue;

      // At 60 FPS it is there for 1/60 s: would the script have been in time?
      const double late = w.began - w.before;
      const bool   rate = late + w.frame < frame_60 && w.frame < frame_60 * 0.9;

      if (w.waited < (rate ? 2.0 : 5.0))
        continue;

      std::string text = std::format ( "A script has waited for this signal since {}.  It came {} before that, and no script took it: "
                                       "unless it comes again, the script waits forever.\n\n", TimeOfDay (w.began), Seconds (late) );

      text += rate                        ? "At 60 FPS the signal would still have been there: this is the frame rate's doing." :
              w.frame < frame_60 * 0.9    ? "At 60 FPS the signal would have been gone too, if both came at the same times there.  Whether "
                                            "they do is what to look for: what comes before each of them, and does it count frames?" :
                                            "The game ran at 60 FPS or less, so a high frame rate is not the cause.";

      w.issue = Issue ( std::format ("Waits for {}, {} too late", SignalName (w.event, w.sender), Seconds (late)), text,
                        rate ? SK_FAR_IssueLevel::Certain : SK_FAR_IssueLevel::Possible, tl.now );
    }
  }

  // Copies the table's slots until n that are in use were among them; returns how many it copied
  uint32_t
  CopyEntities (uintptr_t table, entity_s* to, uint32_t slots, uint32_t n)
  {
    const auto* from = reinterpret_cast <const entity_s *> (table);
    uint32_t    i    = 0;

    __try
    {
      for ( uint32_t used = 0 ; i < slots && used < n ; ++i )
      {
        to [i] = from [i];
        used  += to [i].handle != 0 ? 1 : 0;
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }

    return i;
  }

  // Entities that came since the last time: which are enemies (known one time later: the game may still be
  //   making one, and its class is then its base's).  60 times a second is enough: the table can hold
  //     thousands.
  void
  FindEnemies (void)
  {
    if (tl.now - tl.looked < frame_60 * 0.9)
      return;

    tl.looked = tl.now;
    tl.looks++;

    uintptr_t table = 0;
    uint32_t  count [2] = { };  // slots, and how many are in use

    if (! (tl.entity_table != 0 && Peek (tl.entity_table, table) && Peek (tl.entity_count, count)) || table == 0)
      return;

    const uint32_t slots = std::min (count [0], 0x10000u);

    tl.table.resize (slots);
    tl.slots.resize (slots);

    // The first of them hold all there are, mostly; behind those only now and then
    const uint32_t found = slots == 0 ? 0 : CopyEntities (table, tl.table.data (), slots, (tl.looks % 64) == 0 ? slots : count [1]);

    for ( uint32_t i = found ; i < slots && i < tl.slots_used ; ++i )
      tl.slots [i] = { };

    tl.slots_used = found;

    for ( uint32_t i = 0 ; i < found ; ++i )
    {
      const entity_s& entry = tl.table [i];
      slot_s&        s     = tl.slots [i];

      if (entry.handle == 0 || entry.info == 0)
      {
        s = { };
        continue;
      }

      if (s.handle != entry.handle)
        s = { entry.handle, 0, false };

      else if (s.settled)
        continue;

      if (++s.tries < 2)
        continue;

      // Its record: the name at +08h, the flags at +2Ch (either of the low bits: going away), the object
      //   at +60h or +48h
      uint8_t info [0x68] = { };

      if (! Peek (entry.info, info))
        continue;

      uintptr_t obj = 0, obj48 = 0;

      memcpy (&obj,   info + 0x60, 8);
      memcpy (&obj48, info + 0x48, 8);

      if (obj == 0)
        obj = obj48;

      const std::string type = obj != 0 && (info [0x2C] & 3) == 0 ? ClassOf (obj) : std::string ();

      if (type.empty ())
      {
        s.settled = s.tries > 300;
        continue;
      }

      s.settled = true;

      const bool player = memcmp (info + 0x08, "Player", 7) == 0 && type.starts_with ("Pl");

      // Em and four digits: Em0000, Em1100...
      if (! (player || (type.starts_with ("Em") && type.size () == 6 && isxdigit (static_cast <unsigned char> (type [2])))))
        continue;

      enemy_s e;

      e.handle = s.handle;
      e.info   = entry.info;
      e.obj    = obj;
      e.player = player;

      int hp [2] = { };

      if (PeekBytes (obj + 0x858, hp, sizeof (hp)) && hp [1] > 0 && hp [0] <= hp [1])
      {
        e.hp     = hp [0];
        e.hp_max = hp [1];
      }

      if (! player)
      {
        auto g = std::find_if (tl.groups.begin (), tl.groups.end (), [&](const group_s& o)
                               { return o.type == type && tl.now - o.item->t0 < 0.5; });

        if (g == tl.groups.end ())
        {
          group_s made;

          made.type        = type;
          made.item        = Add (lane_enemy, type, { }, tl.now, false);
          made.item->early = tl.now - tl.began < 0.5;

          g = tl.groups.insert (tl.groups.end (), std::move (made));
        }

        g->members++;
        g->alive++;
        g->hp_max += e.hp_max;

        e.group = g->item;
      }

      tl.enemies.insert_or_assign (e.handle, std::move (e));
    }
  }

  std::string
  DeathTimes (const item_s& i)
  {
    std::string text;

    for ( size_t k = 0 ; k < i.deaths.size () && k < 24 ; ++k )
      text += (k == 0 ? "\nDied at " : ", ") + TimeOfDay (i.deaths [k]);

    return text;
  }

  void
  TickEnemies (void)
  {
    FindEnemies ();

    tl.enemies_alive = 0;

    for ( auto& g : tl.groups )
    {
      g.hp    = 0;
      g.there = 0;
    }

    // Those that are known: gone, dead, their health
    for ( auto it = tl.enemies.begin () ; it != tl.enemies.end () ; )
    {
      enemy_s& e = it->second;

      uint32_t handle = 0;
      uint8_t  state  = 3;

      auto g = std::find_if (tl.groups.begin (), tl.groups.end (), [&](const group_s& o) { return o.item == e.group; });

      // The entity's own record: its handle at +30h; with either of the low bits at +2Ch it is going away
      const bool same  = Peek (e.info + 0x30, handle) && handle == e.handle;
      const bool there = same && Peek (e.info + 0x2C, state) && (state & 3) == 0;

      // Some go in the same frame they die in
      if (same && ! there && ! e.dead)
      {
        int hp = 1;

        if (Peek (e.obj + 0x858, hp) && hp <= 0 && e.hp > 0 && g != tl.groups.end ())
        {
          e.dead = true;

          g->alive--;
          g->killed++;
          g->item->deaths.push_back (tl.now);
        }
      }

      if (! there)
      {
        // Taken away alive: what is left is the others' health
        if (g != tl.groups.end () && ! e.dead)
        {
          g->alive--;
          g->hp_max -= e.hp_max;
        }

        it = tl.enemies.erase (it);
        continue;
      }

      int hp [2] = { };

      if (PeekBytes (e.obj + 0x858, hp, sizeof (hp)) && hp [1] > 0)
      {
        const bool dies = hp [0] <= 0 && e.hp > 0 && ! e.dead;

        e.hp_max = hp [1];
        e.hp     = std::max (hp [0], 0);

        if (e.player && e.hp > 0)
          e.dead = false;

        if (dies)
        {
          e.dead = true;

          if (e.player)
            Mark (lane_game, "The player died", { }, status_critical);

          else if (g != tl.groups.end ())
          {
            g->alive--;
            g->killed++;
            g->item->deaths.push_back (tl.now);
          }
        }
      }

      if (g != tl.groups.end ())
      {
        g->hp += e.hp;
        g->there++;
      }

      if (! (e.player || e.dead))
        ++tl.enemies_alive;

      ++it;
    }

    std::erase_if (tl.groups, [](group_s& g)
    {
      item_s& i = *g.item;

      // The last ones went in this frame: what it said of them stays, but for their number
      if (g.there == 0)
      {
        i.detail = std::format ("{} dead, {} taken away alive", g.killed, g.members - g.killed) + DeathTimes (i);
        i.t1     = tl.now;

        return true;
      }

      const std::string known = SK_FAR_DebugTools_EnemyName (g.type.c_str ());

      i.name = known.empty () ? g.type : g.type + " " + known;

      if (g.members > 1)
        i.name += std::format (" x{}", g.members);

      if (g.killed > 0)
        i.name += g.members == 1 ? std::string ("  dead") : std::format ("  {} dead", g.killed);

      const float level =
        g.hp_max > 0 ? std::clamp (static_cast <float> (static_cast <double> (g.hp) / static_cast <double> (g.hp_max)), 0.0f, 1.0f) : 1.0f;

      const bool sample =
        i.level.empty () || (std::abs (i.level.back ().level - level) >= 0.01f && tl.now - i.level.back ().t >= 0.1) ||
        (level <= 0.0f && i.level.back ().level > 0.0f);

      if (sample && i.level.size () < 4000)
        i.level.push_back ({ tl.now, level });

      i.detail = std::format ( "{} alive, {} dead, {} taken away alive{}", g.alive, g.killed, g.members - g.alive - g.killed,
                               g.hp_max > 0 ? std::format ("\nHealth: {} of {} ({:.0f} %)", g.hp, g.hp_max, level * 100.0f) : std::string () ) +
                 DeathTimes (i);

      return false;
    });
  }

  ////////////////////////////////////////////////////////////////////////////
  // The file: kept over a reload, and to look at or share
  ////////////////////////////////////////////////////////////////////////////
  std::wstring
  FileName (void)
  {
    return std::wstring (SK_GetConfigPath ()) + LR"(logs\far_event_timeline.tsv)";
  }

  std::string
  OneLine (std::string s)
  {
    for ( char& c : s )
    {
      if (c == '\t') c = ' ';
      if (c == '\n') c = '|';
    }

    return s;
  }

  bool
  Save (void)
  {
    FILE* f = _wfsopen (FileName ().c_str (), L"wb", _SH_DENYWR);

    if (f == nullptr)
      return false;

    std::string out;
    out.reserve (tl.items.size () * 160);

    out += std::format ("# FAR event timeline\tprocess {}\tsaved {} UTC\r\n", GetCurrentProcessId (), TimeOfDay (Clock ()));
    out += "# time (UTC)\tlane\twhat\tlasted (s)\tplayed after (s)\tcount\tdetails\tfor FAR: start\tend\tplayed\tkey\tflags\trow\r\n";

    for ( const auto& p : tl.items )
    {
      const item_s& i   = *p;
      const double  end = i.t1 < 0.0 ? tl.now : i.t1;

      out += std::format ( "{}\t{}\t{}\t{}\t{}\t{}\t{}\t{:.6f}\t{:.6f}\t{:.6f}\t{:X}\t{}\t{}\r\n",
                             TimeOfDay (i.t0), lanes [i.lane].name, OneLine (i.name),
                             i.mark       ? std::string () : std::format ("{:.3f}{}", end - i.t0, i.t1 < 0.0 ? "+" : ""),
                             i.mid >= 0.0 ? std::format ("{:.3f}", i.mid - i.t0) : i.waits ? std::string ("never") : std::string (),
                             i.count, OneLine (i.detail), i.t0, i.t1, i.mid, i.key,
                             (i.mark ? 1 : 0) | (i.early ? 2 : 0) | (i.waits ? 4 : 0) | (i.status << 4), i.row );
    }

    const bool ok = fwrite (out.data (), 1, out.size (), f) == out.size ();

    fclose (f);

    return ok;
  }

  // The copy of FAR before this one left its history (the same process: the same clock)
  void
  Restore (void)
  {
    FILE* f = _wfsopen (FileName ().c_str (), L"rb", _SH_DENYNO);

    if (f == nullptr)
      return;

    std::string in;
    char        buf [4096];

    for ( size_t n ; (n = fread (buf, 1, sizeof (buf), f)) > 0 ; )
      in.append (buf, n);

    fclose (f);

    if (in.find (std::format ("\tprocess {}\t", GetCurrentProcessId ())) == std::string::npos)
      return;

    const double now    = Clock ();
    size_t       loaded = 0;

    for ( size_t at = 0 ; at < in.size () ; )
    {
      const size_t end = std::min (in.find ('\n', at), in.size ());

      std::string line = in.substr (at, end - at);
      at = end + 1;

      if (! line.empty () && line.back () == '\r')
        line.pop_back ();

      if (line.empty () || line [0] == '#')
        continue;

      std::vector <std::string> col;

      for ( size_t b = 0 ; b != std::string::npos ; )
      {
        const size_t e = line.find ('\t', b);

        col.push_back (line.substr (b, e == std::string::npos ? e : e - b));

        b = e == std::string::npos ? e : e + 1;
      }

      if (col.size () < 13)
        continue;

      int lane = 0;

      while (lane < lane_count && col [1] != lanes [lane].name)
        ++lane;

      if (lane == lane_count)
        continue;

      auto item = std::make_shared <item_s> ();

      const int flags = atoi (col [11].c_str ());

      item->lane   = static_cast <uint8_t> (lane);
      item->name   = col [2];
      item->count  = static_cast <uint32_t> (std::max (atoi (col [5].c_str ()), 1));
      item->detail = col [6];
      item->t0     = atof (col [7].c_str ());
      item->t1     = atof (col [8].c_str ());
      item->mid    = atof (col [9].c_str ());
      item->key    = strtoull (col [10].c_str (), nullptr, 16);
      item->mark   = (flags & 1) != 0;
      item->early  = (flags & 2) != 0;
      item->waits  = (flags & 4) != 0;
      item->status = static_cast <uint8_t> (std::min ((flags >> 4) & 3, 2));
      item->row    = static_cast <uint8_t> (std::clamp (atoi (col [12].c_str ()), 0, lanes [lane].rows - 1));
      item->whole  = false;

      std::replace (item->detail.begin (), item->detail.end (), '|', '\n');

      if (item->t0 <= 0.0 || item->t0 > now)
        continue;

      // What was still there goes on if the first tick finds it again (the enemies' bars start anew)
      if (item->t1 < 0.0)
      {
        if (item->key != 0 && lane != lane_enemy)
        {
          tl.open [item->key] = item;
          tl.in_row [lane][item->row].push_back (item);
        }

        else
          item->t1 = now;
      }

      tl.items.push_back (std::move (item));
      ++loaded;
    }

    SK_LOGi0 (L"Event timeline: %zu events from before the reload", loaded);
  }

  void
  Start (void)
  {
    tl.items.clear ();
    tl.open.clear ();
    tl.bursts.clear ();
    tl.rows.clear ();
    tl.slots.clear ();
    tl.enemies.clear ();
    tl.groups.clear ();
    tl.scripts.clear ();

    for ( auto& lane : tl.in_row )
      for ( auto& row : lane )
        row.clear ();

    tl.slots_used = 0;

    tl.said.clear  ();
    tl.waits.clear ();
    memset (tl.flag_on,   0, sizeof (tl.flag_on));
    memset (tl.flag_told, 0, sizeof (tl.flag_told));

    {
      std::scoped_lock lock (signals_in.lock);

      signals_in.queue.clear ();
      signals_in.waits.clear ();
    }

    ReadTimes ();

    tl.issues     = 0;
    tl.wait_looks = 0;
    tl.flags_ok   = false;
    tl.speed      = 0;
    tl.last_tick = 0.0;
    tl.tick      = 0;
    tl.first     = true;
    tl.paused    = false;
    tl.pinned    = nullptr;
    tl.cost_us   = 0.0;
    tl.began     = Clock ();
    tl.now       = tl.began;

    FindLists ();

    // Now, so that the hitch it can make is not in the middle of what is looked for
    SK_FAR_DebugTools_WantEnemyNames ();
    SK_FAR_DebugTools_HashName       (0);

    static bool restored = false;

    if ((! std::exchange (restored, true)) && SK_FAR_Reloaded)
    {
      Restore ();

      if (! tl.items.empty ())
        Mark (lane_far, "FAR reloaded", "A live reload of FAR: for a moment the game ran without its fixes", status_warning);
    }
  }

  ////////////////////////////////////////////////////////////////////////////
  // Drawing
  ////////////////////////////////////////////////////////////////////////////
  constexpr ImU32
  Fade (ImU32 color, int alpha)
  {
    return (color & ~IM_COL32_A_MASK) | (static_cast <ImU32> (alpha) << IM_COL32_A_SHIFT);
  }

  ImU32
  ItemColor (const item_s& i)
  {
    return i.status == status_critical ? color_critical :
           i.status == status_warning  ? color_warning  : lanes [i.lane].color;
  }

  std::string
  ItemLabel (const item_s& i)
  {
    std::string label = i.status != status_none ? "! " + i.name : i.name;

    if (i.count > 1)
      label += std::format (" x{}", i.count);

    return label;
  }

  std::string
  ItemText (const item_s& i)
  {
    const double end = i.t1 < 0.0 ? tl.now : i.t1;

    std::string text = std::format ("{}: {}\n\n", lanes [i.lane].name, ItemLabel (i));

    text += std::format ( "{} {}, {} ago", i.early ? "Already there at" : i.mark ? "At" : "From", TimeOfDay (i.t0),
                          Seconds (tl.now - i.t0) );

    if (! i.mark)
      text += i.t1 < 0.0 ? std::format ("\nGoing on: {} so far", Seconds (end - i.t0))
                         : std::format ("\nUntil {}: {} long", TimeOfDay (i.t1), Seconds (end - i.t0));

    if (i.waits)
      text += i.mid >= 0.0 ? std::format ("\nPlays from {}, {} after it came", TimeOfDay (i.mid), Seconds (i.mid - i.t0))
            : i.t1  <  0.0 ? std::string ("\nHas not played yet") : std::string ("\nNever played");

    if (! i.detail.empty ())
      text += "\n\n" + i.detail;

    // What is known of the time it takes
    if (auto it = tl.times.find (i.what); ! i.what.empty () && it != tl.times.end ())
    {
      const typical_s base = Typical (it->second.at60);

      if (base.runs == 1)
        text += std::format ("\nAt 60 FPS it took {} (one run)", Seconds (base.secs));

      else if (base.runs > 1)
        text += base.steady ? std::format ("\nAt 60 FPS it takes {} ({} runs)", Seconds (base.secs), base.runs)
                            : std::format ("\nAt 60 FPS it takes a different time each time ({} runs)", base.runs);
    }

    return text;
  }

  // One line of what is going on now
  std::string
  StateLine (void)
  {
    std::string cutscene, story = "?", game = "Gameplay";

    for ( const auto& [key, i] : tl.open )
    {
      if (i->lane == lane_story)
        story = i->name;

      if (i->lane == lane_game)
        game = i->name;

      if (i->lane == lane_cutscene)
        cutscene += std::format ( "{}{} {} {}", cutscene.empty () ? "" : ", ", i->name, i->mid >= 0.0 ? "plays for" : "waits for",
                                    Seconds (tl.now - (i->mid >= 0.0 ? i->mid : i->t0)) );
    }

    return std::format ( "{}   |   {}   |   Cutscene: {}   |   Scripts: {} of {} handlers running   |   Enemies: {}   |   Issues: {}",
                           story, game, cutscene.empty () ? "none" : cutscene, tl.running, tl.handlers, tl.enemies_alive,
                           tl.issues == 0 ? "none" : std::to_string (tl.issues) );
  }

  float
  RowHeight (void)
  {
    return std::floor (ImGui::GetFontSize () * 1.2f);
  }

  float
  LaneHeight (int l)
  {
    return (tl.off [l] ? RowHeight () * 0.6f : RowHeight () * static_cast <float> (std::max (tl.lane_rows [l], 1))) +
             ImGui::GetFontSize () * 0.25f;
  }

  float
  GutterWidth (void)
  {
    return ImGui::GetFontSize () * 5.5f;
  }

  void
  DrawLanes (ImVec2 at, ImVec2 size, bool inputs, double view_end)
  {
    ImDrawList* list = ImGui::GetWindowDrawList ();

    const float  fs     = ImGui::GetFontSize ();
    const float  row_h  = RowHeight ();
    const float  x0     = at.x + GutterWidth (),
                 x1     = at.x + size.x - fs * 0.5f;
    const double t_left = view_end - tl.window;
    const float  per_s  = (x1 - x0) / tl.window;
    const ImVec2 mouse  = ImGui::GetIO ().MousePos;
    const bool   over   = inputs && tl.hovering;

    // (Far out of the view: no closer than the floats can hold)
    auto X = [&](double t) { return x0 + static_cast <float> (std::clamp ((t - t_left) * per_s, -1e5, 1e5)); };

    // Where the lanes are
    float top [lane_count + 1] = { };

    top [0] = at.y;

    for ( int l = 0 ; l < lane_count ; ++l )
      top [l + 1] = top [l] + LaneHeight (l);

    const float bottom = top [lane_count];

    // The time axis: seconds before the newest, at even distances
    {
      static const double steps [] = { 0.5, 1, 2, 5, 10, 15, 30, 60, 120 };

      double step = steps [std::size (steps) - 1];

      for ( double s : steps )
      {
        if (s * per_s >= fs * 5.0f)
        {
          step = s;
          break;
        }
      }

      for ( double ago = std::max (std::ceil ((tl.now - view_end) / step) * step, 0.0) ; tl.now - ago >= t_left ; ago += step )
      {
        const float x = X (tl.now - ago);

        list->AddLine (ImVec2 (x, at.y), ImVec2 (x, bottom), color_grid);

        char text [32];

        if      (ago  == 0.0)  snprintf (text, sizeof (text), "now");
        else if (step >= 60.0) snprintf (text, sizeof (text), "-%.0f min", ago / 60.0);
        else if (step >= 1.0)  snprintf (text, sizeof (text), "-%.0f s",   ago);
        else                   snprintf (text, sizeof (text), "-%.1f s",   ago);

        const float w = ImGui::CalcTextSize (text).x;

        list->AddText (ImVec2 (std::clamp (x - w * 0.5f, x0, x1 - w), bottom + fs * 0.1f), color_dim, text);
      }
    }

    for ( int l = 0 ; l < lane_count ; ++l )
    {
      if (l > 0)
        list->AddLine (ImVec2 (at.x, top [l] - fs * 0.125f), ImVec2 (x1, top [l] - fs * 0.125f), color_grid);

      list->AddRectFilled ( ImVec2 (at.x + fs * 0.3f, top [l] + fs * 0.15f),
                            ImVec2 (at.x + fs * 0.5f, top [l + 1] - fs * 0.4f), lanes [l].color );

      if (! tl.off [l])
        list->AddText (ImVec2 (at.x + fs * 0.8f, top [l] + (row_h - fs) * 0.5f), color_text, lanes [l].name);
    }

    // The items, oldest first: each one's name may run on until the next one in its row
    struct pending_s { std::string text; float x = 0.0f; ImU32 color = color_text; };

    pending_s pending [lane_count][max_rows];
    int       needed  [lane_count] = { };

    auto flush = [&](int l, int r, float until)
    {
      pending_s& p = pending [l][r];

      if (! p.text.empty () && until - p.x > fs)
      {
        const float  y = top [l] + row_h * static_cast <float> (r) + (row_h - fs) * 0.5f;
        const ImVec4 clip (p.x, y - 2.0f, until - fs * 0.2f, y + row_h);

        list->AddText (ImGui::GetFont (), fs, ImVec2 (p.x, y), p.color, p.text.c_str (), nullptr, 0.0f, &clip);
      }

      p.text.clear ();
    };

    item_ptr hit;

    list->PushClipRect (ImVec2 (x0, at.y), ImVec2 (x1 + fs * 0.4f, bottom), true);

    // A reload of FAR cuts through every lane
    for ( const auto& p : tl.items )
    {
      if (p->lane == lane_far && p->status == status_warning && p->t0 >= t_left && p->t0 <= view_end)
      {
        const float x = X (p->t0);

        for ( float y = at.y ; y < bottom ; y += fs * 0.6f )
          list->AddLine (ImVec2 (x, y), ImVec2 (x, y + fs * 0.3f), Fade (color_warning, 160), 2.0f);
      }
    }

    for ( const auto& p : tl.items )
    {
      const item_s& i   = *p;
      const double  end = i.t1 < 0.0 ? view_end : i.t1;

      if (end < t_left || i.t0 > view_end)
        continue;

      needed [i.lane] = std::max (needed [i.lane], i.row + 1);

      const bool  off   = tl.off [i.lane];
      const int   row   = off ? 0 : i.row;
      const float y0    = top [i.lane] + row_h * static_cast <float> (row) + 1.0f,
                  y1    = off ? top [i.lane + 1] - fs * 0.3f : y0 + row_h - 2.0f;
      const float a     = X (i.t0),
                  b     = std::max (X (end), a + 2.0f);
      const ImU32 color = ItemColor (i);

      if (! off)
        flush (i.lane, row, std::max (a, x0));

      float label = 0.0f;

      if (i.mark)
      {
        const float m = (y0 + y1) * 0.5f,
                    r = std::min (fs * 0.28f, (y1 - y0) * 0.5f);

        list->AddQuadFilled (ImVec2 (a, m - r), ImVec2 (a + r, m), ImVec2 (a, m + r), ImVec2 (a - r, m), color);

        label = a + r + fs * 0.25f;
      }

      else
      {
        const float l = std::max (a, x0 - 4.0f),
                    r = std::min (b, x1 + 4.0f);

        // Hollow until it plays; else tinted, with the names on top
        if (i.waits)
        {
          list->AddRect (ImVec2 (l, y0), ImVec2 (r, y1), Fade (color, 200), 3.0f);

          if (i.mid >= 0.0 && X (i.mid) < r)
            list->AddRectFilled (ImVec2 (std::max (X (i.mid), l), y0), ImVec2 (r, y1), Fade (color, 130), 3.0f);
        }

        else
          list->AddRectFilled (ImVec2 (l, y0), ImVec2 (r, y1), Fade (color, i.level.empty () ? 100 : 45), 3.0f);

        // The health, from the bar's bottom
        for ( size_t k = 0 ; k < i.level.size () ; ++k )
        {
          const float la = std::max (X (i.level [k].t), l),
                      lb = std::min (k + 1 < i.level.size () ? X (i.level [k + 1].t) : r, r);

          if (lb > la)
            list->AddRectFilled (ImVec2 (la, y1 - (y1 - y0) * i.level [k].level), ImVec2 (lb, y1), Fade (color, 90));
        }

        for ( double t : i.deaths )
          list->AddLine (ImVec2 (X (t), y0), ImVec2 (X (t), y1), color_critical, 2.0f);

        // Its start, if that is when it came
        if (! i.early && a >= x0)
          list->AddLine (ImVec2 (a, y0), ImVec2 (a, y1), color, 2.0f);

        label = std::max (a, x0) + fs * 0.3f;
      }

      if (! off)
        pending [i.lane][row] = { ItemLabel (i), label, i.status != status_none ? color : color_text };

      if (tl.pinned == p)
        list->AddRect (ImVec2 (std::max (a, x0) - 2.0f, y0 - 1.0f), ImVec2 (std::min (b, x1) + 2.0f, y1 + 1.0f), color_text, 3.0f, 0, 2.0f);

      // Under the mouse: the one drawn last, with a few pixels around marks and short bars
      const float slack = i.mark || b - a < fs * 0.5f ? fs * 0.35f : 0.0f;

      if (over && mouse.y >= y0 - 1.0f && mouse.y < y1 + 1.0f && mouse.x >= a - slack && mouse.x <= b + slack)
        hit = p;
    }

    for ( int l = 0 ; l < lane_count ; ++l )
      for ( int r = 0 ; r < max_rows ; ++r )
        flush (l, r, x1);

    // The pinned item's start and end through all lanes
    if (tl.pinned != nullptr)
    {
      for ( double t : { tl.pinned->t0, tl.pinned->t1 } )
        if (t >= t_left && t <= view_end)
          list->AddLine (ImVec2 (X (t), at.y), ImVec2 (X (t), bottom), Fade (color_text, 110));
    }

    if (over && mouse.x >= x0 && mouse.x <= x1)
      list->AddLine (ImVec2 (mouse.x, at.y), ImVec2 (mouse.x, bottom), Fade (color_text, 70));

    list->PopClipRect ();

    // More rows at once, fewer only after a while
    for ( int l = 0 ; l < lane_count ; ++l )
    {
      const double t = Clock ();

      if (needed [l] >= tl.lane_rows [l])
      {
        tl.lane_rows [l] = needed [l];
        tl.lane_low  [l] = t;
      }

      else if (tl.hovering)
        tl.lane_low [l] = t;

      else if (t - tl.lane_low [l] > 3.0)
        tl.lane_rows [l] = needed [l];
    }

    if (! over)
      return;

    const bool clicked = ImGui::IsMouseReleased (ImGuiMouseButton_Left) && ! tl.dragged;

    if (mouse.x < x0)
    {
      for ( int l = 0 ; l < lane_count ; ++l )
      {
        if (mouse.y < top [l] || mouse.y >= top [l + 1])
          continue;

        SK_FAR_SetTooltip ("%s\n\n%s\n\nA click %s.", lanes [l].name, lanes [l].tip, tl.off [l] ? "opens the lane" : "folds the lane to a line");

        if (clicked)
          tl.off [l] = ! tl.off [l];
      }

      return;
    }

    if (hit != nullptr)
      SK_FAR_SetTooltip ("%s", ItemText (*hit).c_str ());

    else if (mouse.y < bottom)
    {
      const double t = t_left + static_cast <double> (mouse.x - x0) / per_s;

      SK_FAR_SetTooltip ("%s, %s ago", TimeOfDay (t).c_str (), Seconds (std::max (tl.now - t, 0.0)).c_str ());
    }

    if (clicked)
      tl.pinned = (hit == tl.pinned) ? nullptr : hit;
  }

  // One step out (+1) or in (-1), around the time t if the view stands still
  void
  Zoom (int by, double t, double& view_end, bool still)
  {
    static constexpr float zooms [] = { 5.0f, 10.0f, 15.0f, 30.0f, 60.0f, 120.0f, 300.0f, 600.0f };
    static constexpr int   last     = static_cast <int> (std::size (zooms)) - 1;

    int at = 0;

    for ( int i = 1 ; i <= last ; ++i )
    {
      if (std::abs (zooms [i] - tl.window) < std::abs (zooms [at] - tl.window))
        at = i;
    }

    const float to = zooms [std::clamp (at + by, 0, last)];

    if (still)
      view_end = t + (view_end - t) * static_cast <double> (to / tl.window);

    tl.window = to;
  }
} // namespace

// The cutscenes' slots, for others (entity_rate.cpp)
bool
SK_FAR_Game_FindCutscenes (void)
{
  cutscene_slots = FindEventSlots ();

  return cutscene_slots != 0;
}

int
SK_FAR_Game_CutscenePlaying (void)
{
  const auto* slots = reinterpret_cast <const volatile event_s *> (cutscene_slots.load (std::memory_order_relaxed));

  for (int i = 0; slots != nullptr && i < 8; ++i)
  {
    if ((slots [i].flags & 1) != 0 && (slots [i].state == 3 || slots [i].state == 4))
      return slots [i].number != 0 ? slots [i].number : -1;
  }

  return 0;
}

// The settings (game.cpp loads and stores them)
void
SK_FAR_EventTimeline_Set (bool on, bool always)
{
  __FAR_EventTimeline       = on;
  __FAR_EventTimelineAlways = always;
}

bool
SK_FAR_EventTimeline_Recording (void)
{
  return tl.applied.load (std::memory_order_relaxed);
}

// A signal the scripts can read in this frame (the script thread)
void
SK_FAR_EventTimeline_Signal (uint32_t hash, uint64_t value)
{
  if (! SK_FAR_EventTimeline_Recording ())
    return;

  std::scoped_lock lock (signals_in.lock);

  if (signals_in.queue.size () < 4096)
    signals_in.queue.push_back ({ hash, value, Clock () });
}

// Something FAR did (any thread)
void
SK_FAR_EventTimeline_Note (const char* name, const char* detail)
{
  if (! SK_FAR_EventTimeline_Recording ())
    return;

  std::scoped_lock lock (tl.lock);

  Add (lane_far, name, detail, Clock (), true);
}

// More on the last of those with that name
void
SK_FAR_EventTimeline_NoteMore (const char* name, const char* more)
{
  if (! SK_FAR_EventTimeline_Recording ())
    return;

  std::scoped_lock lock (tl.lock);

  for ( size_t k = tl.items.size (), n = 0 ; k > 0 && n < 4000 ; --k, ++n )
  {
    item_s& i = *tl.items [k - 1];

    if (i.lane == lane_far && i.name == name)
    {
      i.detail += std::string ("\n\n") + more;
      break;
    }
  }
}

// Something that may have gone wrong (any thread)
void
SK_FAR_EventTimeline_Issue (const char* name, const char* detail, SK_FAR_IssueLevel level)
{
  if (! SK_FAR_EventTimeline_Recording ())
    return;

  std::scoped_lock lock (tl.lock);

  Issue (name, detail, level, Clock ());
}

// A script looked for the signal it waits for (the script thread)
void
SK_FAR_EventTimeline_Wait (uintptr_t cond, uint32_t event, uint32_t sender, bool first, float since, SK_FAR_WaitResult result)
{
  if (! SK_FAR_EventTimeline_Recording ())
    return;

  std::scoped_lock lock (signals_in.lock);

  if (signals_in.waits.size () < 4096)
    signals_in.waits.push_back ({ cond, event, sender, Clock (), since, first, result });
}

// At the end of each frame (SK_FAR_EndFrameEx, on the render thread)
void
SK_FAR_EventTimeline_EndFrame (void)
{
  // (Set by the control panel and the console)
  if (! (__FAR_EventTimeline || tl.forced || tl.applied))
    return;

  std::scoped_lock lock (tl.lock);

  if (const bool wanted = __FAR_EventTimeline || tl.forced; wanted != tl.applied)
  {
    if (wanted)
      Start ();

    tl.applied = wanted;

    if (! tl.applied)
      return;
  }

  const double begin = Clock ();

  tl.now = begin;
  tl.tick++;

  TickGame      ();
  TickStory     ();
  TickCutscenes ();
  TickScripts   ();
  TickSignals   ();
  TickWaits     ();
  TickEnemies   ();
  CloseAndPrune ();

  tl.last_tick = tl.now;
  tl.first     = false;

  const double us = (Clock () - begin) * 1e6;

  tl.cost_us = tl.tick < 10 ? us : tl.cost_us + (us - tl.cost_us) * 0.02;
}

////////////////////////////////////////////////////////////////////////////
// For the scene runner (the render thread)
////////////////////////////////////////////////////////////////////////////
void
SK_FAR_EventTimeline_Force (bool on)
{
  tl.forced = on;
}

const char*
SK_FAR_EventTimeline_Lane (int lane)
{
  return lane >= 0 && lane < lane_count ? lanes [lane].name : "";
}

SK_FAR_TimelineState
SK_FAR_EventTimeline_State (void)
{
  std::scoped_lock lock (tl.lock);

  SK_FAR_TimelineState s;

  s.now     = tl.now;
  s.place   = tl.place;
  s.loading = tl.loading;
  s.running = tl.running;
  s.moves   = tl.moves;

  if (tl.phase != 0)
    Peek (tl.phase, s.phase);

  return s;
}

std::vector <SK_FAR_TimelineEvent>
SK_FAR_EventTimeline_Since (double t0)
{
  std::scoped_lock lock (tl.lock);

  std::vector <SK_FAR_TimelineEvent> out;

  for ( const auto& p : tl.items )
  {
    const item_s& i = *p;

    if (i.t0 < t0)
      continue;

    SK_FAR_TimelineEvent e;

    e.lane   = i.lane;
    e.name   = i.name;
    e.detail = i.detail;
    e.t0     = i.t0;
    e.t1     = i.t1;
    e.ran    = i.ran;
    e.frames = i.frames;
    e.count  = i.count;
    e.status = i.status;
    e.mark   = i.mark;
    e.played = i.mid >= 0.0;
    e.whole  = i.whole && ! i.early;

    out.push_back (std::move (e));
  }

  return out;
}

std::string
SK_FAR_EventTimeline_Waits (void)
{
  std::scoped_lock lock (tl.lock);

  std::string out;

  for ( const auto& [cond, w] : tl.waits )
    if (tl.now - w.last < 1.0)
      out += std::format ("{}{} for {}", out.empty () ? "" : ", ", SignalName (w.event, w.sender), Seconds (tl.now - w.began));

  return out;
}

// The level scripts' event handlers there now, by name (area_goal_HIT, ev0211_DONE, this_p100_16_start)
std::vector <std::string>
SK_FAR_EventTimeline_Handlers (void)
{
  std::scoped_lock lock (tl.lock);

  std::vector <std::string> out;

  for ( const auto& [key, s] : tl.scripts )
    out.emplace_back (s.name);

  return out;
}

// FAR is unloading (the game exits, or a reload)
void
SK_FAR_EventTimeline_Shutdown (void)
{
  std::scoped_lock lock (tl.lock);

  if (tl.applied.exchange (false))
    Save ();

  SaveTimes ();
}

// FAR.Debug timeline ...
std::string
SK_FAR_EventTimeline_Command (const std::string& what, const std::string& arg)
{
  std::scoped_lock lock (tl.lock);

  if (what == "save")
    return Save () && SaveTimes () ? "Saved to logs\\far_event_timeline.tsv and FAR_Timings.tsv" : "The file could not be written";

  // What the lane Issues holds, with the details
  if (what == "issues")
  {
    std::string out;

    for ( const auto& i : tl.items )
    {
      if (i->lane == lane_issue && out.size () < 24000)
        out += std::format ("{} {}\n    {}\n", TimeOfDay (i->t0), ItemLabel (*i), OneLine (i->detail));
    }

    return out.empty () ? "No issues" : out;
  }

  // The signals scripts wait for now
  if (what == "waits")
  {
    std::string out;

    for ( const auto& [cond, w] : tl.waits )
    {
      if (tl.now - w.last < 1.0)
        out += std::format ("{}  for {}{}\n", SignalName (w.event, w.sender), Seconds (tl.now - w.began),
                              w.before >= 0.0 ? std::format (" (it came {} before)", Seconds (w.began - w.before)) : std::string ());
    }

    return out + std::format ( "{}Scripts looked for signals they wait for {} times since the timeline was turned on",
                                 out.empty () ? "No script waits for a signal now.  " : "", tl.wait_looks );
  }

  // How long scripts and cutscenes take (those with a text in their names)
  if (what == "times")
  {
    std::string out;
    size_t      known = 0, both = 0;

    for ( const auto& [name, t] : tl.times )
    {
      known += t.at60.empty ()                        ? 0 : 1;
      both  += t.at60.empty () || t.other.empty ()    ? 0 : 1;

      if (name.find (arg) == std::string::npos || out.size () > 24000)
        continue;

      out += name;

      for ( const auto* runs : { &t.at60, &t.other } )
      {
        out += runs == &t.at60 ? "\n    60 FPS:" : "\n    others:";

        for ( const run_s& r : *runs )
          out += std::format (" {:.2f} s/{:.0f}", r.secs, r.frames);
      }

      out += "\n";
    }

    return std::format ("{} scripts and cutscenes: {} seen at 60 FPS, {} also at others\n{}", tl.times.size (), known, both, out);
  }

  if (what == "forget")
  {
    tl.times.clear ();
    tl.times_new = true;

    return SaveTimes () ? "The times are forgotten" : "FAR_Timings.tsv could not be written";
  }

  if (what == "clear")
  {
    std::erase_if (tl.items, [](const item_ptr& i) { return i->t1 >= 0.0; });

    tl.pinned = nullptr;

    return "Cleared";
  }

  if (what == "list")
  {
    const size_t n = arg.empty () ? 30 : static_cast <size_t> (std::clamp (atoi (arg.c_str ()), 1, 400));

    std::string out;

    for ( size_t k = tl.items.size () > n ? tl.items.size () - n : 0 ; k < tl.items.size () ; ++k )
    {
      const item_s& i = *tl.items [k];

      out += std::format ( "{} {:<9} {}{}{}\n", TimeOfDay (i.t0), lanes [i.lane].name, ItemLabel (i),
                             i.mark     ? std::string () :
                             i.t1 < 0.0 ? std::format ("  [{} so far]", Seconds (tl.now - i.t0)) : std::format ("  [{}]", Seconds (i.t1 - i.t0)),
                             ! i.waits    ? std::string () :
                             i.mid >= 0.0 ? std::format ("  played after {}", Seconds (i.mid - i.t0)) : std::string ("  not played") );
    }

    return out.empty () ? "Nothing yet" : out;
  }

  if (! what.empty ())
  {
    const double s = atof (what.c_str ());

    if (s < 5.0 || s > kept_seconds)
      return "timeline [on|off|save|clear|list [<n>]|issues|waits|times [<text>]|forget|<seconds shown>]";

    tl.window = static_cast <float> (s);
  }

  return std::format ( "Event timeline {}: {} events, {} going on, {:.1f} us a frame, {:.0f} s shown{}; {}",
                         tl.applied ? "on" : "off", tl.items.size (), tl.open.size () + tl.groups.size (), tl.cost_us, tl.window,
                         tl.paused ? " (paused)" : "", tl.applied ? StateLine () : std::string ("not recording") );
}

// Every frame, in Special K's ImGui frame
void
SK_FAR_EventTimeline_Draw (bool control_panel_open)
{
  if (! (__FAR_EventTimeline && tl.applied))
    return;

  if (! (control_panel_open || __FAR_EventTimelineAlways))
    return;

  std::scoped_lock lock (tl.lock);

  const float  fs     = ImGui::GetFontSize ();
  const ImVec2 screen = ImGui::GetIO ().DisplaySize;
  const bool   inputs = control_panel_open;
  const float  head   = ImGui::GetFrameHeight () + fs * 0.4f;

  float height = head + fs * 1.4f;

  for ( int l = 0 ; l < lane_count ; ++l )
    height += LaneHeight (l);

  ImGui::SetNextWindowPos  (ImVec2 (0.0f, screen.y - height), ImGuiCond_Always);
  ImGui::SetNextWindowSize (ImVec2 (screen.x, height),        ImGuiCond_Always);

  ImGui::PushStyleVar   (ImGuiStyleVar_WindowPadding,    ImVec2 (fs * 0.3f, fs * 0.2f));
  ImGui::PushStyleVar   (ImGuiStyleVar_WindowRounding,   0.0f);
  ImGui::PushStyleVar   (ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleColor (ImGuiCol_WindowBg, color_surface);

  const ImGuiWindowFlags flags =
    ImGuiWindowFlags_NoDecoration       | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings   |
    ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav  | ImGuiWindowFlags_NoScrollWithMouse |
    (inputs ? ImGuiWindowFlags_None : ImGuiWindowFlags_NoInputs);

  bool open = true;

  if (ImGui::Begin ("FAR Event Timeline###FAR_EventTimeline", nullptr, flags))
  {
    ImGui::PopStyleVar (3); // (the window's own; tooltips keep theirs)

    if (! inputs)
      tl.hovering = false;

    double view_end = tl.paused || tl.hovering ? tl.view_end : tl.now;

    // (On the left: Special K's control panel may be over the right)
    if (inputs)
    {
      open = ! ImGui::Button ("X##FAR_ET_Close", ImVec2 (ImGui::GetFrameHeight (), 0.0f));

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("Turns the timeline off: it no longer records.");

      ImGui::SameLine      ();
      ImGui::BeginDisabled (! tl.paused);

      if (ImGui::Button ("Live"))
      {
        tl.paused = false;
        view_end  = tl.now;
      }

      ImGui::EndDisabled ();

      if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
        SK_FAR_SetTooltip ( "Follows the newest events again.\n\n"
                            "Drag the timeline to look further back (up to 10 minutes), turn the mouse wheel over it to "
                            "show more or less time.  It stands still while the mouse is on it.  A click on an event "
                            "pins it: lines mark its start and end in every lane." );

      ImGui::SameLine ();

      if (ImGui::Button ("-##FAR_ET_Out"))
        Zoom (+1, 0.0, view_end, false);

      ImGui::SameLine ();
      ImGui::Text     ("%s", tl.window < 60.0f ? std::format ("{:.0f} s",   tl.window).c_str ()
                                               : std::format ("{:.0f} min", tl.window / 60.0f).c_str ());
      ImGui::SameLine ();

      if (ImGui::Button ("+##FAR_ET_In"))
        Zoom (-1, 0.0, view_end, false);

      ImGui::SameLine ();

      if (ImGui::Checkbox ("Show While Playing", &__FAR_EventTimelineAlways))
      {
        far_event_timeline_always->store (__FAR_EventTimelineAlways);
        far_prefs->write                 (far_prefs_file);
      }

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("Off: the timeline shows only while the control panel is open.  It records either way.");

      ImGui::SameLine ();

      if (ImGui::Button (tl.now - tl.saved_at < 3.0 && ! tl.saved.empty () ? tl.saved.c_str () : "Save###FAR_ET_Save"))
      {
        tl.saved    = Save () ? "Saved###FAR_ET_Save" : "Failed###FAR_ET_Save";
        tl.saved_at = tl.now;
      }

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ( "Writes everything kept (up to 10 minutes) to logs\\far_event_timeline.tsv in the game's Special K "
                            "profile folder, a text file that a spreadsheet opens.  It is also written when the game exits." );

      ImGui::SameLine (0.0f, fs * 1.5f);
    }

    ImGui::AlignTextToFramePadding ();
    ImGui::TextUnformatted         (StateLine ().c_str ());

    const ImVec2 at   = ImVec2 (ImGui::GetWindowPos ().x, ImGui::GetWindowPos ().y + head);
    const ImVec2 size = ImVec2 (screen.x, height - head);

    if (inputs)
    {
      const float per_s = (size.x - GutterWidth () - fs * 0.5f) / tl.window;

      ImGui::SetCursorScreenPos (at);
      ImGui::InvisibleButton    ("##FAR_ET_Lanes", ImVec2 (size.x - 1.0f, size.y - fs * 0.25f));

      const bool active = ImGui::IsItemActive  (),
                 over   = ImGui::IsItemHovered () || active;

      if (ImGui::IsItemActivated ())
        tl.dragged = false;

      if (active && ImGui::IsMouseDragging (ImGuiMouseButton_Left, 4.0f))
      {
        view_end -= ImGui::GetIO ().MouseDelta.x / per_s;

        tl.dragged = true;
        tl.paused  = true;
      }

      if (over && ImGui::GetIO ().MouseWheel != 0.0f)
      {
        const double t = view_end - tl.window + static_cast <double> (ImGui::GetIO ().MousePos.x - at.x - GutterWidth ()) / per_s;

        Zoom (ImGui::GetIO ().MouseWheel > 0.0f ? -1 : +1, t, view_end, true);
      }

      // Dragged back to the newest: it follows again
      if (tl.paused && view_end >= tl.now && ! active)
        tl.paused = false;

      tl.hovering = over;
    }

    view_end    = std::clamp (view_end, tl.now - kept_seconds, tl.now);
    tl.view_end = view_end;

    DrawLanes (at, size, inputs, view_end);
  }

  else
    ImGui::PopStyleVar (3);

  ImGui::End           ();
  ImGui::PopStyleColor ();

  // Closed with its X: saved, as the control panel's checkbox does
  if (! open)
  {
    __FAR_EventTimeline = false;

    far_event_timeline->store (false);
    far_prefs->write          (far_prefs_file);
  }
}
