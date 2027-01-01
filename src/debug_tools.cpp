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
// NieR: Automata debug tools: the actor tracker, FAR.Debug commands and windows.
//
//  Every entity the game creates (player, partners, enemies, behaviors, map
//    instances, ...) goes through one registration function, which puts
//      { handle, info* } into a global table; the game resolves handles through
//        it (handle = (generation << 16 | slot) << 8).  The tracker reads that
//          table once per frame and keeps its own list:
//
//    * spawns and despawns, with the frame and time (an actor that lives for
//        less than one frame is missed)
//    * per actor: name, class (RTTI), object, vtable, position, yaw,
//        speed (per frame, real time) and its peak, age
//    * watch fields: offsets into the object of the actors matching a filter;
//        integer fields log every change (states), all are shown and recorded
//    * fast moves: speeds above a threshold are logged
//    * recording: every frame, one CSV row per matching actor
//
//  Events go to logs\far_actors.log, recordings to logs\far_actor_track.csv.
//
//  Info layout (2026 Steam exe; the code using it is the same in all builds):
//    +08 name (char [32], often empty)  +2C flags (& 3 = dead)  +30 handle
//    +48 object  +60 object (preferred); the class name comes from its RTTI
//  Object: +50 position (x y z), +94 yaw (radians)
//

#include <SpecialK/stdafx.h>

#include "game.h"

#include <imgui/imgui.h>

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"NieR Entities"
#endif

#include <tlhelp32.h>
#include <deque>
#include <map>
#include <unordered_map>
#include <unordered_set>

// (__target_fps: Special K's frame rate limit, through the plug-in API)

bool SK_FAR_Game_Camera (float cam [3], float look [3]); // below

namespace
{

// Handle lookup: cmp ecx,[capacity] ... add rcx,[table]
constexpr const char* actor_table_pattern =
  "8B 11 85 D2 74 ?? 8B C2 C1 F8 08 0F B7 C8 3B 0D ?? ?? ?? ?? 73 ?? 48 C1 E1 04 48 03 0D ?? ?? ?? ?? 8B 01 33 C2 A9 00 FF FF FF";

// Actor registration (every spawn): rcx = info, rdx = creation parameters ([[rdx+10]] = name)
constexpr const char* actor_register_pattern =
  "48 89 54 24 10 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 68 48 C7 44 24 40 FE FF FF FF 48 8B EA 48 8B F9 4C 8B 72 10 4D 8B 6E 10 45 8B 66 08";

// The game's string hash: CRC32 (rcx = string, rdx = length), used for signal names
constexpr const char* name_hash_pattern =
  "40 57 48 8D 3D ?? ?? ?? ?? 4C 8B DA 4C 8B D1 B8 FF FF FF FF 48 83 FA 08 0F 82";

constexpr int      source_depth  = 12;   // stack frames kept per spawn
constexpr float    jump_distance = 25.0f; // units in one frame: a teleport (warp, respawn, wrap), not a move

constexpr size_t   info_size     = 0x68;
constexpr uint32_t max_slots     = 0x10000;

enum class field_type_e { u8, i32, u32, f32, ptr };

struct watch_field_s
{
  uint32_t     offset = 0;
  field_type_e type   = field_type_e::i32;
  uint32_t     via    = UINT32_MAX; // "860>1A0": read through the pointer at +860
};

// "+670" or "+860>1A0"
std::string
FieldName (const watch_field_s& field)
{
  return field.via == UINT32_MAX ? std::format ("+{:X}",        field.offset)
                                 : std::format ("+{:X}>{:X}", field.via, field.offset);
}

struct actor_s
{
  uint32_t  handle     = 0;
  uint32_t  slot       = 0;
  uintptr_t info       = 0;
  uintptr_t obj        = 0;
  uintptr_t vtable     = 0;
  uint32_t  flags      = 0;
  char      name [32]  = { };
  char      type [48]  = { };   // class (RTTI)

  float     pos  [3]   = { };
  float     yaw        = 0.0f;
  float     speed      = 0.0f;
  float     peak       = 0.0f;
  double    peak_time  = 0.0;
  double    last_fast  = -1.0;
  bool      has_pos    = false;

  double    spawn_time  = 0.0;
  uint64_t  spawn_frame = 0;
  bool      seen        = false;
  bool      matches     = false;

  std::vector <uint64_t> watch;      // raw bits of the watch fields
  std::vector <double>   watch_since; // when each took its value (frame-rate comparison)
  bool                   watch_ok = false;

  std::string            source;      // the code that spawned it (top frame), if the hook saw it
  std::string            stack;       // ... and the whole call stack, one frame per line
};

// What the registration hook saw, until the tracker finds the actor in the table
struct spawn_source_s
{
  uintptr_t info    = 0;
  uintptr_t vtable  = 0;              // the object's, right after registration
  uint32_t  handle  = 0;
  DWORD     thread  = 0;
  uint64_t  frame   = 0;              // tracker frame when it registered
  USHORT    depth   = 0;
  void*     stack [source_depth] = { };
  char      name  [32]           = { };
};

struct source_count_s
{
  std::string key;                    // class + top frame
  std::string stack;
  uint64_t    count     = 0;
  double      last_time = 0.0;
};

namespace event_kind_e
{
  enum : int { spawn, despawn, state, fast, game, script, other, count };
}

struct event_s
{
  double      time  = 0.0;
  uint64_t    frame = 0;
  int         kind  = event_kind_e::other;
  std::string text;
  std::string context;               // game state at the time (pause, loading, slow motion...)
};

// Frame-rate comparison: what each class did during one capture
struct state_stat_s
{
  uint64_t count = 0;                // completed stays in a state
  double   time  = 0.0;
};

struct class_stat_s
{
  double   alive_time  = 0.0;        // actor-seconds
  double   moving_time = 0.0;
  double   distance    = 0.0;
  float    peak        = 0.0f;
  uint64_t jumps       = 0;          // teleports
  uint64_t spawns      = 0;
  uint64_t despawns    = 0;
  double   lifetime    = 0.0;        // of the despawned ones

  std::map <std::string, state_stat_s> states;   // "+670 = 5" -> stays
};

struct capture_s
{
  bool     active   = false;
  bool     done     = false;
  double   start    = 0.0;
  double   time     = 0.0;
  double   duration = 0.0;           // stops on its own after this long (0 = by hand)
  uint64_t frames   = 0;
  std::string cause;                 // what started it
  std::string end;                   // what stopped it

  int         stop_kind = -1;        // stops on its own when this happens (trigger_kind_e, -1 = no)
  std::string stop_text;

  std::map <std::string, class_stat_s> classes;
};

// Game state (pause, loading, flags, time step)
struct game_state_s
{
  bool     have        = false;
  uint32_t phase       = 0;
  uint32_t step        = 0;
  bool     loading     = false;
  float    time_step   = 0.0f;       // 60 FPS frames
  float    time_scale  = 1.0f;       // time step / real frame time
  int      speed       = 0;          // 0 normal, 1 stopped, 2 slow, 3 fast
  int      speed_new   = 0;
  int      speed_hold  = 0;
  uint32_t flags [0x38] = { };       // script flags (0x80 before group 0) .. end of the debug groups
  uint32_t flag_changes [0x38] = { };
  double   flag_muted  [0x38] = { };
  bool     flags_ok    = false;
  std::string context;
};

// Script engine view
struct trigger_view_s
{
  SK_FAR_ScriptTrigger t;
  double   started  = 0.0;           // handler started (0 = not running)
  double   last_run = 0.0;           // last run's length
  uint64_t runs     = 0;
  uint64_t seen     = 0;             // tracker frame
};

struct signal_s
{
  uint64_t    frame  = 0;
  uint64_t    value  = 0;            // entry +8
  uint32_t    hash   = 0;            // CRC32 of the name
  char        name [48] = { };
};

struct signal_count_s
{
  uint64_t count     = 0;
  double   last_time = 0.0;
  std::string last_target;
};

// Timeline: the matching actors of each recent frame that game time moved in
struct history_actor_s
{
  uint32_t               handle = 0;
  float                  pos [3] = { };
  float                  yaw    = 0.0f;
  float                  speed  = 0.0f;
  std::vector <uint64_t> watch;
};

struct history_frame_s
{
  uint64_t                       frame = 0;
  double                         time  = 0.0;
  float                          step  = 0.0f;   // game time step (60 FPS frames)
  std::vector <history_actor_s>  actors;
};

struct tracker_s
{
  std::mutex  lock;

  std::deque <history_frame_s>               history;
  size_t                                     history_max = 1800;   // frames
  std::unordered_map <uint32_t, std::string> history_labels;       // handle -> "name <class>"

  uint32_t*   capacity  = nullptr;   // &game's slot count
  uintptr_t*  table     = nullptr;   // &game's table pointer
  uintptr_t   exe_base  = 0;
  bool        found     = false;

  bool        enabled   = false;
  bool        recording = false;
  bool        only_matching = false;
  float       fast_speed    = 0.0f;  // log moves faster than this (units / s), 0 = off
  char        filter [128]  = { };   // substring of name / type, or vtable RVA (hex)
  char        fields [256]  = "670:i32 674:i32 94:f32";

  std::vector <watch_field_s>             watch_fields;
  std::unordered_map <uint32_t, actor_s>  actors;   // by handle
  std::deque <event_s>                    events;

  uint64_t    frame     = 0;
  double      time      = 0.0;
  double      last_time = 0.0;

  iSK_Logger* log       = nullptr;
  FILE*       csv       = nullptr;
  std::string csv_tag;               // logs\far_entity_track_<tag>.csv, "": without

  bool        hooked    = false;     // registration hook installed

  std::unordered_map <std::string, source_count_s> source_counts;

  capture_s   captures [2];          // frame-rate comparison A, B
  int         capturing = -1;

  // Starts a capture in game, on the frame something happens
  struct capture_trigger_s
  {
    int         capture  = -1;       // -1 = not armed
    int         kind     = 0;        // trigger_kind_e
    std::string text;                // substring of the script / signal / actor name
    double      duration = 0.0;

    int         stop_kind = -1;      // ... and stops when this happens (-1 = no)
    std::string stop_text;
  } trigger;

  game_state_s game;
  bool         log_game = true;

  std::unordered_map <uintptr_t, trigger_view_s>   scripts;   // by trigger
  std::map           <std::string, signal_count_s> signal_counts;
  std::deque         <signal_s>                    signal_log;
  bool         log_scripts = true;
  bool         log_signals = true;
  bool         signal_hook = false;
} tracker;

namespace trigger_kind_e
{
  enum : int { now, script, signal, spawn, loaded, count };
}

const char* trigger_kind_names [trigger_kind_e::count] =
  { "now", "script", "signal", "spawn", "loaded" };

// Filled by the signal sink on the script thread
struct signal_queue_s
{
  std::mutex              lock;
  std::vector <signal_s>  queue;
} signal_queue;

// Filled by the registration hook on the game's threads
struct sources_s
{
  std::mutex                                     lock;
  std::unordered_map <uint32_t, spawn_source_s>  pending;   // by handle
} sources;

using ActorRegister_pfn = uintptr_t (__fastcall *)(uintptr_t info, uintptr_t params);
      ActorRegister_pfn ActorRegister_Original = nullptr;

// Debug pause / frame step. Game time is held through the game's time scale (game.cpp calls
//   SK_FAR_DebugTools_TimeScale once per frame); scripts are held by skipping their per-frame tick.
//   Code that moves things by a fixed amount per frame keeps running while paused.
struct time_control_s
{
  std::atomic <bool>     paused         { false };
  std::atomic <int>      steps          { 0 };     // frames still to let through
  std::atomic <bool>     freeze_scripts { true };
  std::atomic <bool>     scripts_run    { true };  // scripts tick this frame
  std::atomic <uint64_t> stepped        { 0 };     // frames let through since the pause began
  std::atomic <bool>     available      { false }; // the game's time scale is known
  std::atomic <bool>     held           { false }; // game time held this frame (not a step)
  bool                   hooked         = false;   // script tick hook installed
} timectl;

// A script's per-frame tick (virtual): resumes its main fiber, then runs its event handlers.
//   Returns false once the script is done (the caller then destroys it).
//   mov [rsp+8],rbx | push rdi | sub rsp,70h | mov rax,[rcx] | mov rdi,rcx | call [rax+8] | test al,al
//   je | mov rax,[rdi+8] | xor bl,bl | mov qword [rax+28h],0 | cmp dword [rdi+18h],0
constexpr const char* script_tick_pattern =
  "48 89 5C 24 08 57 48 83 EC 70 48 8B 01 48 8B F9 FF 50 08 84 C0 0F 84 ?? ?? ?? ?? 48 8B 47 08 32 DB 48 C7 40 28 00 00 00 00 83 7F 18 00";

using ScriptTick_pfn = bool (__fastcall *)(void* script);
      ScriptTick_pfn ScriptTick_Original = nullptr;

bool
__fastcall
ScriptTick_Detour (void* script)
{
  // Held: report it as still running, it ticks again once the pause ends
  if (! timectl.scripts_run.load ())
    return true;

  return ScriptTick_Original (script);
}

double
Now (void)
{
  static LARGE_INTEGER freq = { };
  static LARGE_INTEGER base = { };

  if (freq.QuadPart == 0)
  {
    QueryPerformanceFrequency (&freq);
    QueryPerformanceCounter   (&base);
  }

  LARGE_INTEGER now;
  QueryPerformanceCounter (&now);

  return static_cast <double> (now.QuadPart - base.QuadPart) /
         static_cast <double> (freq.QuadPart);
}

// The game frees actors on its own threads: every read of its memory can fault
bool
SafeRead (uintptr_t src, void* dst, size_t len)
{
  if (src < 0x10000)
    return false;

  __try {
    memcpy (dst, reinterpret_cast <const void *> (src), len);
    return true;
  }
  __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

template <typename T>
bool
Read (uintptr_t src, T& out)
{
  return SafeRead (src, &out, sizeof (T));
}

void
ReadString (uintptr_t src, char* dst, size_t len)
{
  dst [0] = '\0';

  if (SafeRead (src, dst, len - 1))
    dst [len - 1] = '\0';
  else
    dst [0] = '\0';

  for (size_t i = 0; i < len && dst [i] != '\0'; ++i)
  {
    if (static_cast <unsigned char> (dst [i]) < 0x20 ||
        static_cast <unsigned char> (dst [i]) > 0x7E)
    {
      dst [i] = '\0';
      break;
    }
  }
}

size_t
FieldSize (field_type_e type)
{
  switch (type)
  {
    case field_type_e::u8:  return 1;
    case field_type_e::ptr: return 8;
    default:                return 4;
  }
}

std::string
FormatField (field_type_e type, uint64_t bits)
{
  char buf [64] = { };

  switch (type)
  {
    case field_type_e::u8:
      snprintf (buf, sizeof (buf), "%u",   static_cast <unsigned> (bits & 0xFF));   break;
    case field_type_e::i32:
      snprintf (buf, sizeof (buf), "%d",   static_cast <int32_t>  (bits));          break;
    case field_type_e::u32:
      snprintf (buf, sizeof (buf), "0x%X", static_cast <uint32_t> (bits));          break;
    case field_type_e::f32:
    {
      float f;
      uint32_t u = static_cast <uint32_t> (bits);
      memcpy (&f, &u, 4);
      snprintf (buf, sizeof (buf), "%.3f", f);
    } break;
    case field_type_e::ptr:
      snprintf (buf, sizeof (buf), "%llX", static_cast <unsigned long long> (bits)); break;
  }

  return buf;
}

const char*
FieldTypeName (field_type_e type)
{
  switch (type)
  {
    case field_type_e::u8:  return "u8";
    case field_type_e::i32: return "i32";
    case field_type_e::u32: return "u32";
    case field_type_e::f32: return "f32";
    case field_type_e::ptr: return "ptr";
  }

  return "?";
}

// "670:i32 674 94:f32" (offsets in hex, type defaults to i32); "860>1A0:f32" reads through the
//   pointer at +860; ranges "50-200:f32" and "860>0-400:f32" expand to every field in them
std::vector <watch_field_s>
ParseFields (const char* text)
{
  std::vector <watch_field_s> out;

  const char* p = text;

  while (*p != '\0')
  {
    while (*p == ' ' || *p == ',' || *p == ';') ++p;

    if (*p == '\0')
      break;

    char* end = nullptr;

    const unsigned long offset =
      strtoul (p, &end, 16);

    if (end == p)
    {
      while (*p != '\0' && *p != ' ' && *p != ',' && *p != ';') ++p;
      continue;
    }

    watch_field_s field;
    field.offset = static_cast <uint32_t> (offset);

    p = end;

    // Through a pointer: via>offset
    if (*p == '>')
    {
      const unsigned long inner = strtoul (p + 1, &end, 16);

      if (end == p + 1)
        continue;

      field.via    = field.offset;
      field.offset = static_cast <uint32_t> (inner);
      p            = end;
    }

    const unsigned long first = field.offset;

    // A range, start-end (end excluded): every field of the type in it, for finding a field
    unsigned long last = first;

    if (*p == '-')
    {
      last = strtoul (p + 1, &end, 16);
      p    = end;
    }

    if (*p == ':')
    {
      ++p;

      if      (_strnicmp (p, "u8",  2) == 0) field.type = field_type_e::u8;
      else if (_strnicmp (p, "i32", 3) == 0) field.type = field_type_e::i32;
      else if (_strnicmp (p, "u32", 3) == 0) field.type = field_type_e::u32;
      else if (_strnicmp (p, "f32", 3) == 0) field.type = field_type_e::f32;
      else if (_strnicmp (p, "ptr", 3) == 0) field.type = field_type_e::ptr;

      while (*p != '\0' && *p != ' ' && *p != ',' && *p != ';') ++p;
    }

    if (last > first)
    {
      const uint32_t step = field.type == field_type_e::u8  ? 1 :
                            field.type == field_type_e::ptr ? 8 : 4;

      for (unsigned long at = first; at < last && at < 0x100000 && out.size () < 0x8000; at += step)
      {
        field.offset = static_cast <uint32_t> (at);
        out.push_back (field);
      }
    }

    else if (field.offset < 0x100000)
      out.push_back (field);
  }

  return out;
}

const char*
SK_FAR_StrStrI (const char* haystack, const char* needle)
{
  const size_t len = strlen (needle);

  for (const char* p = haystack; *p != '\0'; ++p)
  {
    if (_strnicmp (p, needle, len) == 0)
      return p;
  }

  return nullptr;
}

bool
MatchesOne (const actor_s& actor, const char* filter);

// The filter: one or more alternatives separated by |, e.g. Pl0000|Ba0011
bool
Matches (const actor_s& actor)
{
  const char* filter = tracker.filter;

  if (filter [0] == '\0')
    return true;

  if (strchr (filter, '|') == nullptr)
    return MatchesOne (actor, filter);

  char one [sizeof (tracker.filter)];

  for (const char* p = filter; *p != '\0'; )
  {
    const char*  bar = strchr (p, '|');
    const size_t len = bar != nullptr ? static_cast <size_t> (bar - p) : strlen (p);

    if (len > 0 && len < sizeof (one))
    {
      memcpy (one, p, len);
      one [len] = '\0';

      if (MatchesOne (actor, one))
        return true;
    }

    p += len + (bar != nullptr ? 1 : 0);
  }

  return false;
}

bool
MatchesOne (const actor_s& actor, const char* filter)
{

  if (SK_FAR_StrStrI (actor.name, filter) != nullptr ||
      SK_FAR_StrStrI (actor.type, filter) != nullptr)
    return true;

  // A class: the vtable's RVA, e.g. c61628
  char* end = nullptr;

  const unsigned long long rva =
    strtoull (filter, &end, 16);

  return (end != filter && *end == '\0' && actor.vtable != 0 &&
          actor.vtable - tracker.exe_base == rva);
}

// The class's name from MSVC's RTTI: vtable [-1] -> complete object locator
//   { signature 1, offset, cd offset, type descriptor RVA, ... } -> ".?AVPl0000@@"
void
ClassName (uintptr_t vtable, char* dst, size_t len)
{
  static std::unordered_map <uintptr_t, std::string> names;

  dst [0] = '\0';

  if (vtable == 0)
    return;

  auto cached = names.find (vtable);

  if (cached == names.end ())
  {
    std::string name;

    uintptr_t locator   = 0;
    uint32_t  header [4] = { };

    if (Read (vtable - 8, locator) && SafeRead (locator, header, sizeof (header)) && header [0] == 1)
    {
      char raw [64];
      ReadString (tracker.exe_base + header [3] + 0x10, raw, sizeof (raw));

      name = raw;

      if (name.starts_with (".?AV") || name.starts_with (".?AU")) name.erase (0, 4);
      if (name.ends_with   ("@@"))                                name.resize (name.size () - 2);
    }

    cached = names.emplace (vtable, std::move (name)).first;
  }

  strncpy_s (dst, len, cached->second.c_str (), _TRUNCATE);
}

const char*
Label (const actor_s& actor)
{
  return actor.name [0] != '\0' ? actor.name :
         actor.type [0] != '\0' ? actor.type : "(unnamed)";
}

std::string
Describe (const actor_s& actor)
{
  char buf [256];

  snprintf ( buf, sizeof (buf), "%-24s %-28s slot %4u handle %08X obj %llX vtable exe+%llX",
               actor.name [0] != '\0' ? actor.name : "(unnamed)", actor.type, actor.slot, actor.handle,
                 static_cast <unsigned long long> (actor.obj),
                 static_cast <unsigned long long> (actor.vtable != 0 ? actor.vtable - tracker.exe_base : 0) );

  return buf;
}

void
AddEvent (std::string text)
{
  const std::string& context = tracker.game.context;

  if (tracker.log != nullptr)
    tracker.log->Log (L"[f %8llu  %9.3f s%hs%hs] %hs", tracker.frame, tracker.time,
                        context.empty () ? "" : "  ", context.c_str (), text.c_str ());

  const int kind =
    text.starts_with ("SPAWN")   ? event_kind_e::spawn   :
    text.starts_with ("DESPAWN") ? event_kind_e::despawn :
    text.starts_with ("STATE")   ? event_kind_e::state   :
    text.starts_with ("FAST")    ? event_kind_e::fast    :
    text.starts_with ("GAME")    ? event_kind_e::game    :
    text.starts_with ("FLAG")    ? event_kind_e::game    :
    text.starts_with ("TIME")    ? event_kind_e::game    :
    text.starts_with ("SCRIPT")  ? event_kind_e::script  :
    text.starts_with ("SIGNAL")  ? event_kind_e::script  : event_kind_e::other;

  tracker.events.push_back ({ tracker.time, tracker.frame, kind, std::move (text), context });

  while (tracker.events.size () > 2000)
    tracker.events.pop_front ();
}

void
OpenLog (void)
{
  if (tracker.log == nullptr)
    tracker.log = SK_CreateLog (LR"(logs\far_entities.log)");
}

void
StartRecording (void)
{
  if (tracker.csv != nullptr)
    return;

  // The name comes from the console, and goes into a file name
  std::string tag;

  for (const char c : tracker.csv_tag)
    if (isalnum (static_cast <unsigned char> (c)) || c == '_' || c == '-')
      tag += c;

  const std::string  name = "far_entity_track" + (tag.empty () ? tag : "_" + tag) + ".csv";
  const std::wstring path =
    std::wstring (SK_GetConfigPath ()) + LR"(logs\)" + std::wstring (name.begin (), name.end ());

  tracker.csv = _wfsopen (path.c_str (), L"w", _SH_DENYWR);

  if (tracker.csv != nullptr)
  {
    fputs ("frame,time,handle,name,class,vtable,x,y,z,yaw,speed", tracker.csv);

    for (const auto& field : tracker.watch_fields)
      fprintf (tracker.csv, ",%s:%s", FieldName (field).c_str (), FieldTypeName (field.type));

    fputs ("\n", tracker.csv);

    AddEvent ("Recording to logs\\" + name);
  }
}

void
StopRecording (void)
{
  if (tracker.csv != nullptr)
  {
    fclose (tracker.csv);
    tracker.csv = nullptr;

    AddEvent ("Recording stopped");
  }
}

// Reads one actor's info and object; false if the entry is gone or dead
bool
ReadActor (uint32_t slot, uint32_t handle, uintptr_t info, actor_s& actor)
{
  uint8_t raw [info_size];

  if (! SafeRead (info, raw, sizeof (raw)))
    return false;

  uintptr_t obj48, obj60;
  uint8_t   flags = raw [0x2C];

  memcpy (&obj48, raw + 0x48, 8);
  memcpy (&obj60, raw + 0x60, 8);

  if ((flags & 3) != 0)
    return false;

  actor.slot   = slot;
  actor.handle = handle;
  actor.info   = info;
  actor.flags  = flags;
  actor.obj    = obj60 != 0 ? obj60 : obj48;

  if (actor.name [0] == '\0')
    ReadString (info + 0x08, actor.name, sizeof (actor.name));

  const uintptr_t vtable = actor.vtable;

  actor.vtable = 0;

  if (actor.obj != 0)
    Read (actor.obj, actor.vtable);

  if (actor.vtable != vtable || actor.type [0] == '\0')
    ClassName (actor.vtable, actor.type, sizeof (actor.type));

  return true;
}

// The class's stats in the running frame-rate capture, or nullptr
class_stat_s*
CaptureStats (const actor_s& actor)
{
  if (tracker.capturing < 0)
    return nullptr;

  return &tracker.captures [tracker.capturing].classes [actor.type [0] != '\0' ? actor.type : Label (actor)];
}

void
UpdateMotion (actor_s& actor, double dt)
{
  float pos [4] = { };

  if (actor.obj == 0 || (! SafeRead (actor.obj + 0x50, pos, sizeof (pos))))
  {
    actor.has_pos = false;
    return;
  }

  Read (actor.obj + 0x94, actor.yaw);

  if (actor.has_pos && dt > 0.0)
  {
    const float dx = pos [0] - actor.pos [0],
                dy = pos [1] - actor.pos [1],
                dz = pos [2] - actor.pos [2];

    const float dist = sqrtf (dx * dx + dy * dy + dz * dz);

    // Teleports (respawn, warps, wrap-arounds) are not moves.  By distance, not speed:
    //   a one-frame jump at a higher frame rate is a higher speed.
    const bool jump = dist > jump_distance;

    actor.speed =
      jump ? 0.0f : static_cast <float> (dist / dt);

    if (jump)
    {
      if (class_stat_s* stats = CaptureStats (actor); stats != nullptr)
        stats->jumps++;
    }

    else if (class_stat_s* stats = CaptureStats (actor); stats != nullptr)
    {
      stats->distance += dist;
      stats->peak      = std::max (stats->peak, actor.speed);

      if (actor.speed > 0.5f)
        stats->moving_time += dt;
    }

    if (actor.speed > actor.peak)
    {
      actor.peak      = actor.speed;
      actor.peak_time = tracker.time;
    }

    if ( tracker.fast_speed > 0.0f && actor.speed > tracker.fast_speed &&
         (! tracker.only_matching || actor.matches) &&
         tracker.time - actor.last_fast > 0.25 )
    {
      char buf [192];

      snprintf ( buf, sizeof (buf), "FAST    %-24s %-24s handle %08X %7.1f u/s  (%.2f %.2f %.2f) -> (%.2f %.2f %.2f)",
                   actor.name [0] != '\0' ? actor.name : "(unnamed)", actor.type, actor.handle, actor.speed,
                     actor.pos [0], actor.pos [1], actor.pos [2], pos [0], pos [1], pos [2] );

      AddEvent (buf);

      actor.last_fast = tracker.time;
    }
  }

  memcpy (actor.pos, pos, sizeof (actor.pos));

  actor.has_pos = true;
}

void
UpdateWatch (actor_s& actor)
{
  const auto& fields = tracker.watch_fields;

  if (actor.watch.size () != fields.size ())
  {
    actor.watch.assign       (fields.size (), 0);
    actor.watch_since.assign (fields.size (), tracker.time);
    actor.watch_ok = false;
  }

  if (actor.obj == 0 || fields.empty ())
    return;

  std::string changes;

  for (size_t i = 0; i < fields.size (); ++i)
  {
    uint64_t bits = 0;

    uintptr_t base = actor.obj;

    if (fields [i].via != UINT32_MAX && ((! SafeRead (actor.obj + fields [i].via, &base, sizeof (base))) || base < 0x10000))
      continue;

    if (! SafeRead (base + fields [i].offset, &bits, FieldSize (fields [i].type)))
      continue;

    const bool integer =
      fields [i].type == field_type_e::u8  ||
      fields [i].type == field_type_e::i32 ||
      fields [i].type == field_type_e::u32;

    if (integer && actor.watch_ok && bits != actor.watch [i])
    {
      changes += "  " + FieldName (fields [i]) + " " +
        FormatField (fields [i].type, actor.watch [i]) + " -> " + FormatField (fields [i].type, bits);

      // How long it stayed in the old value (the first one's start is unknown)
      if (class_stat_s* stats = CaptureStats (actor); stats != nullptr && actor.watch_since [i] > tracker.captures [tracker.capturing].start)
      {
        auto& state =
          stats->states [std::format ("{} = {}", FieldName (fields [i]), FormatField (fields [i].type, actor.watch [i]))];

        state.count++;
        state.time += tracker.time - actor.watch_since [i];
      }

      actor.watch_since [i] = tracker.time;
    }

    actor.watch [i] = bits;
  }

  if (! changes.empty ())
    AddEvent ("STATE   " + std::string (Label (actor)) + " <" + actor.type + "> " + std::format ("{:08X}", actor.handle) + changes);

  actor.watch_ok = true;
}

void
RecordRow (const actor_s& actor)
{
  if (tracker.csv == nullptr)
    return;

  fprintf ( tracker.csv, "%llu,%.5f,%08X,%s,%s,%llX,%.4f,%.4f,%.4f,%.4f,%.2f",
              tracker.frame, tracker.time, actor.handle, actor.name, actor.type,
                static_cast <unsigned long long> (actor.vtable != 0 ? actor.vtable - tracker.exe_base : 0),
                  actor.pos [0], actor.pos [1], actor.pos [2], actor.yaw, actor.speed );

  for (size_t i = 0; i < tracker.watch_fields.size () && i < actor.watch.size (); ++i)
    fprintf (tracker.csv, ",%s", FormatField (tracker.watch_fields [i].type, actor.watch [i]).c_str ());

  fputs ("\n", tracker.csv);
}

void AttachSource     (actor_s& actor);
void ReportShortLived (void);
void StartCapture     (int i);
void StopCapture      (void);

void AutoplayTrigger (int kind, const char* name);

// An armed capture starts when this happens (kind trigger_kind_e, name of what did)
void
FireTrigger (int kind, const char* name)
{
  AutoplayTrigger (kind, name);

  auto matches = [&](const std::string& text)
  {
    return text.empty () || SK_FAR_StrStrI (name, text.c_str ()) != nullptr;
  };

  const std::string what =
    name [0] != '\0' ? std::format ("{} {}", trigger_kind_names [kind], name)
                     : std::string (trigger_kind_names [kind]);

  // Stop: a running capture's own condition (not on the frame it started, so
  //   "on loaded until loaded" means the next load)
  if (tracker.capturing >= 0)
  {
    auto& capture = tracker.captures [tracker.capturing];

    if ( capture.stop_kind == kind && capture.frames > 0 && matches (capture.stop_text) )
    {
      capture.end = what;

      StopCapture ();
    }
  }

  // Start
  auto& trigger = tracker.trigger;

  if (trigger.capture < 0 || trigger.kind != kind || ! matches (trigger.text))
    return;

  const int i = std::exchange (trigger.capture, -1);

  StartCapture (i);

  auto& capture = tracker.captures [i];

  capture.duration  = trigger.duration;
  capture.stop_kind = trigger.stop_kind;
  capture.stop_text = trigger.stop_text;
  capture.cause     = what;

  AddEvent (std::format ("Frame-rate capture {} triggered by {}{}{}", i == 0 ? "A" : "B", capture.cause,
                           capture.stop_kind >= 0 ? std::format (", stops on {}{}{}", trigger_kind_names [capture.stop_kind],
                                                                   capture.stop_text.empty () ? "" : " ", capture.stop_text) : "",
                           capture.duration > 0.0 ? std::format (", stops after {:.1f} s at most", capture.duration) : ""));
}

const char*
PhaseName (uint32_t phase)
{
  switch (phase)
  {
    case 1:  return "gameplay";
    case 2:  return "pause menu";
    case 3:  return "pause (3)";
    case 4:  return "pause screen";
    default: return "?";
  }
}

const char*
SpeedName (int speed)
{
  static const char* names [] = { "normal", "stopped", "slow", "fast" };

  return names [std::clamp (speed, 0, 3)];
}

// Script flags (one scheme from 0x80 before group 0) and the debug flag groups
std::string
FlagName (uint32_t dword, uint32_t mask)
{
  const uint32_t byte = dword * 4;   // from the start of the script flags
  unsigned long  bit  = 0;

  _BitScanReverse (&bit, mask);

  const uint32_t n = (31 - bit);

  struct group_s { uint32_t start, end; const char* name; } static const groups [] =
  {
    { 0x30, 0x38, "player restrict"  }, // group 8
    { 0x80, 0xA0, "DBG"              }, // group 0
    { 0xA0, 0xBC, "DBDISP"           }, // group 2
    { 0xBC, 0xCC, "DBSTP"            },
    { 0xCC, 0xE0, "DBGRAPHIC"        }, // group 3
  };

  for (const auto& g : groups)
  {
    if (byte >= g.start && byte < g.end)
      return std::format ("{} #{} (+{:X} {:08X})", g.name, (byte - g.start) * 8 + n, byte, mask);
  }

  return std::format ("script #{} (+{:X} {:08X})", byte * 8 + n, byte, mask);
}

// The game's time step (60 FPS frames), 0 if it cannot be read
float
TimeStep (const SK_FAR_GameGlobals& g)
{
  if (g.timer_get == nullptr)
    return 0.0f;

  __try
  {
    return g.timer_get (g.timer);
  }
  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return 0.0f;
  }
}

// Pause / menu phase, loading, flags and the game's time step; sets the event context
void
UpdateGame (double dt)
{
  const auto& g    = SK_FAR_Game_Globals ();
  auto&       game = tracker.game;

  if (! g.ready)
    return;

  uint32_t phase = 0, step = 0, not_loading = 1;

  if (g.pause_phase != nullptr) Read (reinterpret_cast <uintptr_t> (g.pause_phase), phase);
  if (g.pause_step  != nullptr) Read (reinterpret_cast <uintptr_t> (g.pause_step),  step);
  if (g.not_loading != nullptr) Read (reinterpret_cast <uintptr_t> (g.not_loading), not_loading);

  const bool loading = (not_loading == 0);

  const float time_step = TimeStep (g);

  const float scale =
    dt > 0.0 ? static_cast <float> (time_step / (dt * 60.0)) : 1.0f;

  const int speed =
    time_step <= 0.0f ? 1 :
    scale      < 0.8f ? 2 :
    scale      > 1.25f ? 3 : 0;

  if (game.have && tracker.log_game)
  {
    if (phase != game.phase)
      AddEvent (std::format ("GAME    phase {} ({}) -> {} ({})", game.phase, PhaseName (game.phase), phase, PhaseName (phase)));

    if (loading != game.loading)
      AddEvent (loading ? "GAME    loading started" : "GAME    loading finished");
  }

  if (game.have && game.loading && ! loading)
    FireTrigger (trigger_kind_e::loaded, "");

  // Time step: report a change once it holds for 3 frames (one-frame hitches are not)
  if (speed != game.speed)
  {
    if (speed != game.speed_new)
    {
      game.speed_new  = speed;
      game.speed_hold = 0;
    }

    if (++game.speed_hold >= 3)
    {
      // Loading screens and menus run their own timing: only gameplay changes are news
      if (game.have && tracker.log_game && ! loading && phase == 1)
        AddEvent (std::format ("TIME    {} -> {} (step {:.3f} frames, x{:.2f})", SpeedName (game.speed), SpeedName (speed), time_step, scale));

      game.speed = speed;
    }
  }

  else
    game.speed_hold = 0;

  game.phase      = phase;
  game.step       = step;
  game.loading    = loading;
  game.time_step  = time_step;
  game.time_scale = scale;

  // Flags: script flags from 0x80 before debug group 0, to the end of the debug groups
  if (g.flags != nullptr)
  {
    uint32_t flags [0x38] = { };

    if (SafeRead (reinterpret_cast <uintptr_t> (g.flags) - 0x80, flags, sizeof (flags)))
    {
      for (int i = 0; i < 0x38; ++i)
      {
        const uint32_t diff = flags [i] ^ game.flags [i];

        if (diff == 0 || ! game.flags_ok)
          continue;

        // Words that change all the time get muted for 10 s
        if (++game.flag_changes [i] > 20)
        {
          if (game.flag_muted [i] < tracker.time)
            AddEvent (std::format ("FLAG    +{:X} changes too often, muted for 10 s", i * 4));

          game.flag_muted   [i] = tracker.time + 10.0;
          game.flag_changes [i] = 0;
        }

        if (game.flag_muted [i] > tracker.time || ! tracker.log_game)
          continue;

        for (uint32_t mask = 0x80000000; mask != 0; mask >>= 1)
        {
          if (diff & mask)
            AddEvent (std::format ("FLAG    {} {}", FlagName (i, mask), (flags [i] & mask) ? "on" : "off"));
        }
      }

      memcpy (game.flags, flags, sizeof (flags));
      game.flags_ok = true;

      // Change counters decay once a second
      static double last_decay = 0.0;

      if (tracker.time - last_decay > 1.0)
      {
        memset (game.flag_changes, 0, sizeof (game.flag_changes));
        last_decay = tracker.time;
      }
    }
  }

  game.have = true;

  // Event context: what is unusual right now
  std::string context;

  if (loading)                    context += "loading ";
  if (phase != 1 && phase != 0)   context += std::string (PhaseName (phase)) + " ";
  if (game.speed != 0)            context += std::format ("time {} x{:.2f} ", SpeedName (game.speed), scale);

  if (! context.empty ())
    context.pop_back ();

  game.context = std::move (context);
}

// Script event triggers: handler starts and ends
void
UpdateScripts (void)
{
  static SK_FAR_ScriptTrigger list [2048];

  const size_t n =
    SK_FAR_FPSFixes_ScriptTriggers (list, std::size (list));

  if (n == 0 && tracker.scripts.empty ())
    return;

  const bool first = tracker.scripts.empty ();

  for (size_t i = 0; i < n; ++i)
  {
    const auto& t = list [i];

    auto [it, added] = tracker.scripts.try_emplace (t.trigger);
    auto& view       = it->second;

    if (added)
    {
      view.t = t;

      if (t.busy)
        view.started = tracker.time;

      if (! first && tracker.log_scripts)
        AddEvent (std::format ("SCRIPT  + {:<40} manager {} kind {}", t.name, t.manager, t.kind));
    }

    else
    {
      // A handler starts in a new fiber; the old one stays in the slot after it returns
      const bool new_fiber = t.fiber != 0 && t.fiber != view.t.fiber;

      if (view.t.busy && (! t.busy || new_fiber))
      {
        view.last_run = tracker.time - view.started;
        view.started  = 0.0;

        if (tracker.log_scripts)
          AddEvent (std::format ("SCRIPT  end   {:<36} manager {} (ran {:.2f} s){}", t.name, t.manager, view.last_run, t.done ? ", done" : ""));
      }

      if (t.busy && (! view.t.busy || new_fiber))
      {
        view.started = tracker.time;
        view.runs++;

        if (tracker.log_scripts)
          AddEvent (std::format ("SCRIPT  start {:<36} manager {}", t.name, t.manager));

        FireTrigger (trigger_kind_e::script, t.name);
      }

      view.t = t;
    }

    view.seen = tracker.frame;
  }

  for (auto it = tracker.scripts.begin (); it != tracker.scripts.end (); )
  {
    if (it->second.seen != tracker.frame)
    {
      if (tracker.log_scripts && n != 0)
        AddEvent (std::format ("SCRIPT  - {:<40} manager {}", it->second.t.name, it->second.t.manager));

      it = tracker.scripts.erase (it);
    }

    else
      ++it;
  }
}

// Script thread, signal store locked: copy the list that was readable last frame
void
SignalSink (const uint8_t* list)
{
  const bool timeline = SK_FAR_EventTimeline_Recording ();

  if (! (tracker.enabled || timeline))
    return;

  const uintptr_t l = reinterpret_cast <uintptr_t> (list);

  uintptr_t data  = 0;
  uint64_t  count = 0;

  if (! (Read (l + 0x08, data) && Read (l + 0x10, count)) || data == 0 || count == 0)
    return;

  std::scoped_lock lock (signal_queue.lock);

  for (uint64_t i = 0; i < std::min <uint64_t> (count, 256) && signal_queue.queue.size () < 4096; ++i)
  {
    // Entry (28h): key vtable, value (+8), CRC32 of the name (+10), two unused qwords
    const uintptr_t e = data + i * 0x28;

    signal_s sig;

    Read (e + 0x08, sig.value);
    Read (e + 0x10, sig.hash);

    if (timeline)
      SK_FAR_EventTimeline_Signal (sig.hash, sig.value);

    if (tracker.enabled)
      signal_queue.queue.push_back (sig);
  }
}

// Names the game hashed (CRC32), learned by the hash function hook
struct name_table_s
{
  // Power of two.  Loading a save hashes every step of every quest (q071_95_DONE): tens of thousands.
  static constexpr size_t size   = 131072;
  static constexpr int    probes = 16;

  struct entry_s
  {
    volatile uint32_t hash = 0;
    char              name [44] = { };
  };

  SRWLOCK  lock  = SRWLOCK_INIT;
  entry_s  table [size];
  size_t   count = 0;
} names;

using NameHash_pfn = uint32_t (*)(const char* str, size_t len);
      NameHash_pfn NameHash_Original = nullptr;

// A new name; false if the hash has one, or there is no room
bool
LearnName (uint32_t hash, const char* str, size_t len)
{
  bool added = false;

  AcquireSRWLockExclusive (&names.lock);

  size_t slot = hash & (name_table_s::size - 1);

  for (int probe = 0; probe < name_table_s::probes; ++probe, slot = (slot + 1) & (name_table_s::size - 1))
  {
    auto& entry = names.table [slot];

    if (entry.hash == hash)
      break;

    if (entry.hash == 0)
    {
      memcpy (entry.name, str, len);
      entry.name [len] = '\0';
      entry.hash       = hash; // last: readers check the hash first
      names.count++;
      added = true;
      break;
    }
  }

  ReleaseSRWLockExclusive (&names.lock);

  return added;
}

// Game threads, often: remember a printable name the first time it is hashed
uint32_t
NameHash_Detour (const char* str, size_t len)
{
  const uint32_t hash =
    NameHash_Original (str, len);

  if ((! (tracker.enabled || SK_FAR_EventTimeline_Recording ())) || str == nullptr || len == 0 || len >= sizeof (name_table_s::entry_s::name) || hash == 0)
    return hash;

  size_t slot = hash & (name_table_s::size - 1);

  // Known (racy read, fine: a miss only costs a locked look)
  for (int probe = 0; probe < name_table_s::probes; ++probe, slot = (slot + 1) & (name_table_s::size - 1))
  {
    const uint32_t h = names.table [slot].hash;

    if (h == hash) return hash;
    if (h == 0)    break;
  }

  for (size_t i = 0; i < len; ++i)
  {
    if (str [i] < 0x20 || str [i] > 0x7E)
      return hash;
  }

  LearnName (hash, str, len);

  return hash;
}

uint32_t
NameCRC (const char* str, size_t len)
{
  static const auto table = []
  {
    std::array <uint32_t, 256> t = { };

    for (uint32_t i = 0; i < 256; ++i)
    {
      uint32_t c = i;

      for (int bit = 0; bit < 8; ++bit)
        c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;

      t [i] = c;
    }

    return t;
  } ();

  uint32_t crc = ~0u;

  for (size_t i = 0; i < len; ++i)
    crc = table [(crc ^ static_cast <uint8_t> (str [i])) & 0xFF] ^ (crc >> 8);

  return ~crc;
}

// Names the hook did not see: the texts in the game's program that look like one (the hashes of @SAVE or
//   SUBPHASE_START are constants in its code), and the events its scripts wait for.  Sorted by hash, made
//   once (some 20 ms).
const std::vector <std::pair <uint32_t, const char*>>&
ProgramNames (void)
{
  static const auto list = []
  {
    static const char* const events [] = {
      "ACTIVE", "AREA_WAIT", "BATTLE", "CLEANUP", "CREATED", "CREATING", "DEFAULT", "DELAY", "DISABLED", "DONE", "ELSE",
      "ELSE_SENDING", "ENABLED", "END", "FAILURE", "FIND_PL", "HIT", "HITOUT", "INACTIVE", "INSIDE", "LAYOUT_DONE", "LEAVE",
      "LOADED", "LOADING", "MEET_CONDITION", "MEMORY_SAVE", "ON_BATTLE", "ON_CHECK", "ON_DISABLE", "ON_ENABLE", "ON_EXECUTE",
      "ON_GROUND", "ON_HACKING_CLEAR", "ON_HACKING_FAILED", "ON_RESET", "ON_TALK", "OUTSIDE", "PLAY", "PLAYING", "READY",
      "REQUESTED", "ROUTE_MOVE", "ROUTE_REACH", "RUN", "SENDING", "STARTUP", "STATE", "STOP", "THEN", "TICK", "WAIT",
      "WAIT_PLAY" };

    std::vector <std::pair <uint32_t, const char*>> out;

    for (const char* name : events)
      out.emplace_back (NameCRC (name, strlen (name)), name);

    const auto  base = reinterpret_cast <const uint8_t *> (GetModuleHandleW (nullptr));
    const auto* nt   = reinterpret_cast <const IMAGE_NT_HEADERS64 *> (base + reinterpret_cast <const IMAGE_DOS_HEADER *> (base)->e_lfanew);
    const auto* sec  = IMAGE_FIRST_SECTION (nt);

    auto letter = [](uint8_t c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '@'; };

    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i)
    {
      if (memcmp (sec [i].Name, ".rdata", 7) != 0)
        continue;

      const uint8_t* at  = base + sec [i].VirtualAddress;
      const uint8_t* end = at   + sec [i].Misc.VirtualSize;

      while (at < end)
      {
        const uint8_t* from = at;

        while (at < end && letter (*at))
          ++at;

        if (at < end && *at == 0 && at - from >= 3 && at - from < 44 && (from [0] == '@' || from [0] > '9'))
          out.emplace_back (NameCRC (reinterpret_cast <const char *> (from), at - from), reinterpret_cast <const char *> (from));

        // To the next text: they begin after a zero
        while (at < end && *at != 0)
          ++at;

        ++at;
      }
    }

    std::stable_sort (out.begin (), out.end (), [](const auto& a, const auto& b) { return a.first < b.first; });

    SK_LOGi0 (L"Names: %zu in the game's program", out.size ());

    return out;
  } ();

  return list;
}

// The name behind a hash, or #hash
std::string
HashName (uint32_t hash)
{
  size_t slot = hash & (name_table_s::size - 1);

  AcquireSRWLockShared (&names.lock);

  std::string name;

  for (int probe = 0; probe < name_table_s::probes; ++probe, slot = (slot + 1) & (name_table_s::size - 1))
  {
    const auto& entry = names.table [slot];

    if (entry.hash == hash) { name = entry.name; break; }
    if (entry.hash == 0)      break;
  }

  ReleaseSRWLockShared (&names.lock);

  if (name.empty ())
  {
    const auto& list = ProgramNames ();

    auto it = std::lower_bound (list.begin (), list.end (), hash, [](const auto& a, uint32_t h) { return a.first < h; });

    if (it != list.end () && it->first == hash)
      name = it->second;
  }

  return name.empty () ? std::format ("#{:08X}", hash) : name;
}

void
UpdateSignals (void)
{
  std::vector <signal_s> queue;

  {
    std::scoped_lock lock (signal_queue.lock);
    queue.swap (signal_queue.queue);
  }

  for (auto& sig : queue)
  {
    sig.frame = tracker.frame;

    const std::string name  = HashName (sig.hash);
    const std::string value = std::format ("{:X}", sig.value);

    strncpy_s (sig.name, name.c_str (), _TRUNCATE);

    auto& count = tracker.signal_counts [name];

    count.count++;
    count.last_time   = tracker.time;
    count.last_target = value;

    if (tracker.log_signals)
      AddEvent (std::format ("SIGNAL  {:<32} value {}", name, value));

    tracker.signal_log.push_back (sig);

    FireTrigger (trigger_kind_e::signal, name.c_str ());
  }

  while (tracker.signal_log.size () > 1000)
    tracker.signal_log.pop_front ();
}

// Timeline: the matching actors of this frame
void
RecordHistory (void)
{
  history_frame_s hf;

  hf.frame = tracker.frame;
  hf.time  = tracker.time;
  hf.step  = tracker.game.time_step;

  hf.actors.reserve (tracker.actors.size ());

  for (const auto& [handle, actor] : tracker.actors)
  {
    if (! (actor.matches && actor.has_pos))
      continue;

    history_actor_s ha;

    ha.handle = handle;
    ha.yaw    = actor.yaw;
    ha.speed  = actor.speed;
    ha.watch  = actor.watch;

    memcpy (ha.pos, actor.pos, sizeof (ha.pos));

    if (! tracker.history_labels.contains (handle))
      tracker.history_labels [handle] = std::format ("{} <{}>", Label (actor), actor.type);

    hf.actors.push_back (std::move (ha));
  }

  tracker.history.push_back (std::move (hf));

  while (tracker.history.size () > tracker.history_max)
    tracker.history.pop_front ();

  // Labels of actors long gone: drop them all now and then (the live ones are added back)
  if (tracker.history_labels.size () > 50000)
    tracker.history_labels.clear ();
}

void UpdateWriteWatch (void);                // after the console command
void StopWriteWatch   (const char* why);
void UpdateObjLog     (void);
void ObjLogOnSpawn    (uint32_t handle, const char* type);
void UpdateArcadeSweep (void);

void
Tick (void)
{
  uint32_t  capacity = 0;
  uintptr_t table    = 0;

  if ((! Read (reinterpret_cast <uintptr_t> (tracker.capacity), capacity)) ||
      (! Read (reinterpret_cast <uintptr_t> (tracker.table),    table)) || table == 0)
    return;

  capacity = std::min (capacity, max_slots);

  const double now = Now ();
  const double dt  = tracker.last_time > 0.0 ? now - tracker.last_time : 0.0;

  tracker.last_time = now;
  tracker.time      = now;
  tracker.frame++;

  UpdateGame    (dt);
  UpdateScripts ();
  UpdateSignals ();
  UpdateWriteWatch ();
  UpdateObjLog     ();
  UpdateArcadeSweep ();

  if (tracker.capturing >= 0)
  {
    auto& capture = tracker.captures [tracker.capturing];

    if (capture.duration > 0.0 && capture.time >= capture.duration)
    {
      capture.end = "time limit";

      StopCapture ();
    }

    else
    {
      capture.frames++;
      capture.time += dt;
    }
  }

  for (auto& [handle, actor] : tracker.actors)
    actor.seen = false;

  for (uint32_t slot = 0; slot < capacity; ++slot)
  {
    struct { uint32_t handle; uint32_t pad; uintptr_t info; } entry;

    if (! Read (table + static_cast <uintptr_t> (slot) * 16, entry))
      break;

    if (entry.handle == 0 || entry.info == 0)
      continue;

    auto it  = tracker.actors.find (entry.handle);
    bool new_actor = (it == tracker.actors.end ());

    actor_s scratch;
    actor_s& actor = new_actor ? scratch : it->second;

    if (! ReadActor (slot, entry.handle, entry.info, actor))
      continue;

    if (new_actor)
    {
      actor.spawn_time  = now;
      actor.spawn_frame = tracker.frame;

      it = tracker.actors.emplace (entry.handle, std::move (scratch)).first;

      AttachSource (it->second);

      AddEvent ( "SPAWN   " + Describe (it->second) +
                   (it->second.source.empty () ? std::string () : "  from " + it->second.source) );

      FireTrigger (trigger_kind_e::spawn, (std::string (it->second.name) + " " + it->second.type).c_str ());

      ObjLogOnSpawn (it->first, it->second.type);

      if (class_stat_s* stats = CaptureStats (it->second); stats != nullptr)
        stats->spawns++;
    }

    actor_s& live = it->second;

    live.seen    = true;
    live.matches = Matches (live);

    UpdateMotion (live, dt);

    if (class_stat_s* stats = CaptureStats (live); stats != nullptr)
      stats->alive_time += dt;

    if (live.matches)
    {
      UpdateWatch (live);

      if (tracker.csv != nullptr)
        RecordRow (live);
    }
  }

  for (auto it = tracker.actors.begin (); it != tracker.actors.end (); )
  {
    if (! it->second.seen)
    {
      char buf [64];
      snprintf (buf, sizeof (buf), "  (lived %.2f s, %llu frames)",
                  now - it->second.spawn_time, tracker.frame - it->second.spawn_frame);

      AddEvent ("DESPAWN " + Describe (it->second) + buf);

      if (class_stat_s* stats = CaptureStats (it->second); stats != nullptr)
      {
        stats->despawns++;

        // Only lifetimes that started within the capture
        if (it->second.spawn_time >= tracker.captures [tracker.capturing].start)
          stats->lifetime += now - it->second.spawn_time;
        else
          stats->despawns--;
      }

      it = tracker.actors.erase (it);
    }

    else
      ++it;
  }

  if (tracker.hooked)
    ReportShortLived ();

  // Where the camera is and looks: yaw as the entities', speed is how far up in radians
  if (float cam [3], look [3]; tracker.csv != nullptr && SK_FAR_Game_Camera (cam, look))
  {
    const float x = look [0] - cam [0], y = look [1] - cam [1], z = look [2] - cam [2];

    fprintf ( tracker.csv, "%llu,%.5f,0,Camera,Camera,0,%.4f,%.4f,%.4f,%.4f,%.4f", tracker.frame, tracker.time,
                cam [0], cam [1], cam [2], std::atan2 (x, z), std::atan2 (y, std::hypot (x, z)) );

    for (size_t i = 0; i < tracker.watch_fields.size (); ++i)
      fputs (",", tracker.csv);

    fputs ("\n", tracker.csv);
  }

  // Timeline: frames that game time moved in (all of them if the game state is unknown)
  if ((! tracker.game.have) || tracker.game.time_step > 0.0f)
    RecordHistory ();

  if (tracker.csv != nullptr)
    fflush (tracker.csv);
}

void
DumpSnapshot (void)
{
  AddEvent ("SNAPSHOT " + std::to_string (tracker.actors.size ()) + " entities");

  std::vector <const actor_s *> sorted;

  for (const auto& [handle, actor] : tracker.actors)
    sorted.push_back (&actor);

  std::sort (sorted.begin (), sorted.end (),
    [](const actor_s* a, const actor_s* b) { return a->slot < b->slot; });

  for (const auto* actor : sorted)
  {
    char buf [160];

    snprintf ( buf, sizeof (buf), "  pos (%.2f %.2f %.2f) yaw %.3f speed %.1f peak %.1f age %.1f s",
                 actor->pos [0], actor->pos [1], actor->pos [2], actor->yaw, actor->speed,
                   actor->peak, tracker.time - actor->spawn_time );

    std::string line = "  " + Describe (*actor) + buf;

    if (actor->matches)
    {
      for (size_t i = 0; i < tracker.watch_fields.size () && i < actor->watch.size (); ++i)
        line += " " + FieldName (tracker.watch_fields [i]) + "=" +
                FormatField (tracker.watch_fields [i].type, actor->watch [i]);
    }

    AddEvent (line);
  }
}

// Every actor registration (any thread): remember who called, for the next Tick
uintptr_t
__fastcall
ActorRegister_Detour (uintptr_t info, uintptr_t params)
{
  // The frame probe times the outermost registrations (frame_probe.cpp)
  static thread_local int depth = 0;

  const bool     timed = depth == 0 && SK_FAR_FrameProbe_Recording ();
  const uint64_t t0    = timed ? __rdtsc () : 0;

  ++depth;

  const uintptr_t ret =
    ActorRegister_Original (info, params);

  --depth;

  if (timed)
  {
    far_probe_call_s call;
    char             name [32];

    call.t1   = __rdtsc ();
    call.t0   = t0;
    call.kind = far_call_spawn;

    ReadString (info + 0x08, name, sizeof (name));

    call.name = name;

    SK_FAR_FrameProbe_Call (call);
  }

  if (! tracker.enabled)
    return ret;

  spawn_source_s source;

  source.info   = info;
  source.thread = GetCurrentThreadId ();
  source.frame  = tracker.frame;
  source.depth  = RtlCaptureStackBackTrace (1, source_depth, source.stack, nullptr);

  if (! Read (info + 0x30, source.handle) || source.handle == 0)
    return ret;

  ReadString (info + 0x08, source.name, sizeof (source.name));

  uintptr_t obj = 0;

  if ((Read (info + 0x60, obj) && obj != 0) || (Read (info + 0x48, obj) && obj != 0))
    Read (obj, source.vtable);

  std::scoped_lock lock (sources.lock);

  if (sources.pending.size () < 8192)
    sources.pending [source.handle] = source;

  return ret;
}

// exe+RVA, or module+offset for code outside the game
std::string
FormatFrame (void* addr)
{
  const uintptr_t a = reinterpret_cast <uintptr_t> (addr);

  HMODULE module = nullptr;

  if (! GetModuleHandleExW ( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast <LPCWSTR> (addr), &module ))
    return std::format ("{:X}", a);

  const uintptr_t base = reinterpret_cast <uintptr_t> (module);

  if (base == tracker.exe_base)
    return std::format ("exe+{:X}", a - base);

  static std::unordered_map <uintptr_t, std::string> module_names;

  auto name = module_names.find (base);

  if (name == module_names.end ())
  {
    wchar_t path [MAX_PATH] = { };
    GetModuleFileNameW (module, path, MAX_PATH);

    const wchar_t* file = wcsrchr (path, L'\\');

    // c_str (): SK_WideCharToUTF8's result is padded with NULs, which would hide the "+offset"
    name = module_names.emplace (base, SK_WideCharToUTF8 (file != nullptr ? file + 1 : path).c_str ()).first;
  }

  return std::format ("{}+{:X}", name->second, a - base);
}

// Short: the first few frames; full: one frame per line
void
FormatSource (const spawn_source_s& source, std::string& brief, std::string& full)
{
  brief.clear ();
  full = std::format ("Thread {}\n", source.thread);

  for (USHORT i = 0; i < source.depth; ++i)
  {
    const std::string frame = FormatFrame (source.stack [i]);

    if (i < 4)
      brief += (i == 0 ? "" : " <- ") + frame;

    full += frame + "\n";
  }
}

void
CountSource (const char* type, const std::string& brief, const std::string& full)
{
  const std::string key = std::string (type) + "|" + brief;

  auto& count = tracker.source_counts [key];

  if (count.count++ == 0)
  {
    count.key   = key;
    count.stack = full;
  }

  count.last_time = tracker.time;
}

// SPAWN: attach what the hook saw
void
AttachSource (actor_s& actor)
{
  spawn_source_s source;

  {
    std::scoped_lock lock (sources.lock);

    auto it = sources.pending.find (actor.handle);

    if (it == sources.pending.end ())
      return;

    source = it->second;
    sources.pending.erase (it);
  }

  std::string brief;

  FormatSource (source, brief, actor.stack);

  actor.source = brief;

  CountSource (actor.type, brief, actor.stack);
}

// Registered, but gone (or dead) before a Tick saw it in the table
void
ReportShortLived (void)
{
  std::vector <spawn_source_s> gone;

  {
    std::scoped_lock lock (sources.lock);

    for (auto it = sources.pending.begin (); it != sources.pending.end (); )
    {
      if (it->second.frame + 1 < tracker.frame)
      {
        gone.push_back (it->second);
        it = sources.pending.erase (it);
      }

      else
        ++it;
    }
  }

  for (const auto& source : gone)
  {
    char type [48] = { };

    if (source.vtable != 0)
      ClassName (source.vtable, type, sizeof (type));

    std::string brief, full;

    FormatSource (source, brief, full);
    CountSource  (type, brief, full);

    AddEvent ( std::format ( "SPAWN   {:<24} {:<28} handle {:08X} never seen in the table (died within a frame)  from {}",
                               source.name [0] != '\0' ? source.name : "(unnamed)", type, source.handle, brief ) );
  }
}

void InitChapters (void); // Chapter jump, with the menu bar below
} // namespace


//////////////////////////////////////////////////////////////////////////////
// Menu debugging: the menus' mouse hit boxes, and mouse input from the console
//
//  * Every menu control tests the mouse with one function (exe+870410 in the
//      2026 Steam exe).  Its rect: +08 left, +0C bottom, +10 top, +14 right, in
//        UI units (the UI's render size, [exe+177f600] / [exe+177f604]); the
//          cursor is a fraction of the window.  The overlay draws the rects tested
//            in the last frame, green when the cursor is inside, labelled with the
//              code that asked (and two callers up in the dump).
//  * Once per frame the game copies the mouse into a block (exe+278470) that the
//      menus read: +00 held, +04 pressed, +08 released, +0C repeat (1 left,
//        2 right, 4 middle), +10 x, +14 y (window pixels), +18 wheel, +1C dx,
//          +20 dy.  The menus only hover on frames with movement.  FAR.Debug mouse
//            and click write into the block after the game has filled it.
//////////////////////////////////////////////////////////////////////////////
namespace
{

constexpr const char* hit_test_pattern =
  "40 53 48 83 EC 70 48 C7 44 24 20 FE FF FF FF 0F 29 74 24 60 0F 29 7C 24 50 44 0F 29 44 24 40 "
  "48 8B D9 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 44 0F 28 C0 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 0F 28 F0 F7 05";

constexpr const char* mouse_block_pattern =
  "8B 05 ?? ?? ?? ?? 89 41 24 8B 05 ?? ?? ?? ?? 89 41 28 F3 0F 10 05 ?? ?? ?? ?? F3 0F 11 41 1C";

// mov r14d,[cursor shown] next to the game's only ShowCursor call (as input.cpp's site_cursorshow)
constexpr const char* cursor_shown_pattern =
  "44 8B 35 ?? ?? ?? ?? 41 3B DE 74 ?? 8B CB FF 15 ?? ?? ?? ?? 89 1D";

struct menu_rect_s
{
  uint8_t pad [8];
  float   left, bottom, top, right;
};

struct mouse_block_s
{
  uint32_t held, pressed, released, repeat;
  float    x, y;     // window pixels
  int32_t  wheel;
  float    dx, dy;
};

using HitTest_pfn   = int   (__fastcall *)(menu_rect_s   *);
using MouseFill_pfn = void  (__fastcall *)(mouse_block_s *);
using UICursor_pfn  = float (__fastcall *)(void *);
using UISize_pfn    = float (*)(void);

HitTest_pfn   HitTest_Original   = nullptr;
MouseFill_pfn MouseFill_Original = nullptr;

struct menu_hit_s
{
  float     left, top, right, bottom; // UI units
  uintptr_t callers [3];              // return addresses, innermost first
  int       result;
};

struct menu_debug_s
{
  bool hooked_hits  = false;
  bool hooked_mouse = false;

  uint8_t*      ui_input = nullptr; // the UI's input struct; +5C / +60 window size
  UICursor_pfn  cursor_x = nullptr; // the cursor, as fractions of the window
  UICursor_pfn  cursor_y = nullptr;
  UISize_pfn    ui_w     = nullptr; // the UI's size in UI units
  UISize_pfn    ui_h     = nullptr;
  const float*  ui_scale = nullptr; // a constant (1.0)

  // The game's cursor visibility (1 in menus, 0 in gameplay); the last boxes are only kept
  //   while it shows, or they would stay on screen after leaving a menu
  const volatile uint32_t* game_cursor = nullptr;

  std::atomic <bool> overlay = false; // draw the hit boxes
  std::atomic <bool> logging = false; // record them without drawing (FAR.Debug hits on)

  std::mutex                lock;     // everything below
  std::vector <menu_hit_s>  current;  // this frame's hit tests
  std::vector <menu_hit_s>  last;     // the last whole frame that had any (menus test on mouse movement)
  uint64_t                  frame      = 0;
  uint64_t                  last_frame = 0;
  double                    last_time  = 0.0;

  // Mouse input from the console
  struct inject_s
  {
    bool     active = false; // hold the cursor at x, y
    float    x      = 0.0f,  y      = 0.0f;  // window pixels
    float    real_x = 0.0f,  real_y = 0.0f;  // the real cursor, last frame
    float    dx     = 0.0f,  dy     = 0.0f;  // movement to report
    int      move   = 0;     // frames left to report it
    uint32_t button = 0;     // 1 left, 2 right, 4 middle
    int      delay  = 0;     // frames before the press (after a move, so the menu hovers first)
    int      phase  = 0;     // 0 idle, 1 press, 2-3 held, 4 release
    int      clicks = 0;     // clicks finished

    // A drag at a steady speed, as whole counts in 'reports' a second, whatever the frame rate
    uint32_t drag    = 0;    // the button (0: none)
    bool     pressed = false;
    double   since   = 0.0,  seconds = 0.0,  reports = 0.0;
    double   per_x   = 0.0,  per_y   = 0.0;  // counts a second
    double   sent_x  = 0.0,  sent_y  = 0.0;  // counts so far
    int      wheel   = 0;    // notches to report in the next frame
  } inject;
} menu_dbg;

bool
MenuRecording (void)
{
  return menu_dbg.overlay.load (std::memory_order_relaxed) ||
         menu_dbg.logging.load (std::memory_order_relaxed);
}

int
__fastcall
HitTest_Detour (menu_rect_s* rect)
{
  const int result = HitTest_Original (rect);

  if (rect != nullptr && MenuRecording ())
  {
    menu_hit_s hit { rect->left, rect->top, rect->right, rect->bottom, { }, result };

    void*        frames [3] = { };
    const USHORT count      = RtlCaptureStackBackTrace (1, 3, frames, nullptr);

    for (USHORT i = 0; i < count; ++i)
      hit.callers [i] = reinterpret_cast <uintptr_t> (frames [i]);

    std::scoped_lock lock (menu_dbg.lock);

    if (menu_dbg.current.size () < 1024)
      menu_dbg.current.push_back (hit);
  }

  return result;
}

// Once per frame, before the menus run
void
__fastcall
MouseFill_Detour (mouse_block_s* block)
{
  MouseFill_Original (block);

  std::scoped_lock lock (menu_dbg.lock);

  if (! menu_dbg.current.empty ())
  {
    menu_dbg.last.swap (menu_dbg.current);
    menu_dbg.current.clear ();

    menu_dbg.last_frame = menu_dbg.frame;
    menu_dbg.last_time  = Now ();
  }

  // Out of the menus (the game hides its cursor) nothing is hit-tested any more: the last
  //   menu's boxes are dropped instead of staying on screen in gameplay
  else if (menu_dbg.game_cursor != nullptr && *menu_dbg.game_cursor == 0)
    menu_dbg.last.clear ();

  menu_dbg.frame++;

  auto& inj = menu_dbg.inject;

  inj.real_x = block->x;
  inj.real_y = block->y;

  const bool busy = inj.move > 0 || inj.delay > 0 || inj.phase > 0;

  // The real mouse moved: it takes over again
  if (inj.active && ! busy && (block->dx != 0.0f || block->dy != 0.0f))
    inj.active = false;

  if (inj.active)
  {
    block->x = inj.x;
    block->y = inj.y;

    if (inj.move > 0)
    {
      block->dx = inj.dx;
      block->dy = inj.dy;

      inj.dx    = 0.0f;
      inj.dy    = 0.0f;
      inj.move--;
    }

    else
    {
      block->dx = 0.0f;
      block->dy = 0.0f;
    }
  }

  if (inj.delay > 0)
    inj.delay--;

  else if (inj.phase > 0)
  {
    const uint32_t button = inj.button;

    switch (inj.phase)
    {
      case 1: block->held |= button; block->pressed |= button; block->repeat |= button; break;
      case 2:
      case 3: block->held |= button;                                                    break;
      case 4: block->released |= button;                                                break;
    }

    if (++inj.phase > 4)
    {
      inj.phase = 0;
      inj.clicks++;
    }
  }

  if (inj.drag != 0)
  {
    const double t    = std::min (Now () - inj.since, inj.seconds),
                 at   = std::floor (t * inj.reports) / inj.reports,
                 x    = std::round (at * inj.per_x),
                 y    = std::round (at * inj.per_y);

    if (! inj.pressed)
    {
      block->pressed |= inj.drag;
      block->repeat  |= inj.drag;
      inj.pressed     = true;
    }

    block->dx  = static_cast <float> (x - inj.sent_x);
    block->dy  = static_cast <float> (y - inj.sent_y);
    inj.sent_x = x;
    inj.sent_y = y;

    if (t < inj.seconds)
      block->held |= inj.drag;

    else
    {
      block->released |= inj.drag;
      inj.drag         = 0;
    }
  }

  if (inj.wheel != 0)
  {
    block->wheel = inj.wheel * 120;
    inj.wheel    = 0;
  }
}

bool
MenuUnits (float& per_ui_x, float& per_ui_y) // UI units -> fractions of the window
{
  if (menu_dbg.ui_w == nullptr || menu_dbg.ui_h == nullptr || menu_dbg.ui_scale == nullptr)
    return false;

  const float w = menu_dbg.ui_w (),
              h = menu_dbg.ui_h ();

  if (! (w > 0.0f && h > 0.0f))
    return false;

  per_ui_x = *menu_dbg.ui_scale / w;
  per_ui_y = *menu_dbg.ui_scale / h;

  return true;
}

bool
WindowSize (float& w, float& h) // the window size the UI divides the cursor by
{
  if (menu_dbg.ui_input == nullptr)
    return false;

  w = static_cast <float> (*reinterpret_cast <const int32_t *> (menu_dbg.ui_input + 0x5C));
  h = static_cast <float> (*reinterpret_cast <const int32_t *> (menu_dbg.ui_input + 0x60));

  return w > 0.0f && h > 0.0f;
}

std::string
CodeAddress (uintptr_t address)
{
  if (address == 0)
    return "?";

  if (address >= tracker.exe_base && address - tracker.exe_base < 0x10000000)
    return std::format ("exe+{:X}", address - tracker.exe_base);

  return std::format ("{:X}", address);
}

// The UI's cursor, in UI units
bool
MenuCursor (float& x, float& y)
{
  float fx = 0.0f, fy = 0.0f;

  if (! (MenuUnits (fx, fy) && menu_dbg.cursor_x != nullptr && menu_dbg.cursor_y != nullptr))
    return false;

  x = menu_dbg.cursor_x (menu_dbg.ui_input) / fx;
  y = menu_dbg.cursor_y (menu_dbg.ui_input) / fy;

  return true;
}

void
InitMenuDebug (void)
{
  uint8_t* hit   = SK_FAR_Input_FindPattern ("Menu hit test",    hit_test_pattern);
  uint8_t* mouse = SK_FAR_Input_FindPattern ("Menu mouse block", mouse_block_pattern);
  uint8_t* shown = SK_FAR_Input_FindPattern ("Menu cursor shown", cursor_shown_pattern);

  auto rip = [](uint8_t* p, int disp_at, int length) -> uint8_t *
  {
    int32_t disp = 0;
    memcpy (&disp, p + disp_at, sizeof (disp));
    return p + length + disp;
  };

  if (shown != nullptr)
    menu_dbg.game_cursor = reinterpret_cast <const volatile uint32_t *> (rip (shown, 3, 7));

  if (hit != nullptr)
  {
    menu_dbg.ui_input = rip (hit + 0x22, 3, 7);                                       // lea rcx,[ui input]
    menu_dbg.cursor_x = reinterpret_cast <UICursor_pfn> (rip (hit + 0x29, 1, 5));    // call cursor x
    menu_dbg.cursor_y = reinterpret_cast <UICursor_pfn> (rip (hit + 0x39, 1, 5));    // call cursor y

    // After the pattern: call UI width (+68h), movss xmm7,[scale] (+6Dh), call UI height (+9Eh)
    static constexpr uint8_t movss_xmm7 [] = { 0xF3, 0x0F, 0x10, 0x3D };

    if ( hit [0x68] == 0xE8 && hit [0x9E] == 0xE8 &&
         memcmp (hit + 0x6D, movss_xmm7, sizeof (movss_xmm7)) == 0 )
    {
      menu_dbg.ui_w     = reinterpret_cast <UISize_pfn>    (rip (hit + 0x68, 1, 5));
      menu_dbg.ui_h     = reinterpret_cast <UISize_pfn>    (rip (hit + 0x9E, 1, 5));
      menu_dbg.ui_scale = reinterpret_cast <const float *> (rip (hit + 0x6D, 4, 8));
    }

    if ( MH_OK == SK_CreateFuncHook ( L"NieR:Automata Menu Hit Test", hit, HitTest_Detour,
                                        static_cast_p2p <void> (&HitTest_Original) ) )
    {
      MH_QueueEnableHook (hit);

      menu_dbg.hooked_hits = true;
    }
  }

  if ( mouse != nullptr &&
       MH_OK == SK_CreateFuncHook ( L"NieR:Automata Menu Mouse", mouse, MouseFill_Detour,
                                      static_cast_p2p <void> (&MouseFill_Original) ) )
  {
    MH_QueueEnableHook (mouse);

    menu_dbg.hooked_mouse = true;
  }

  SK_LOGi0 ( L"Menu debug: hit test hook %d, mouse hook %d, UI input @ %p, UI size %hs",
               menu_dbg.hooked_hits, menu_dbg.hooked_mouse, menu_dbg.ui_input,
               menu_dbg.ui_w != nullptr ? "found" : "not found" );
}

// The hit boxes of the last frame, over the game (any time, control panel or not)
void
DrawMenuOverlay (void)
{
  if (! (menu_dbg.overlay && menu_dbg.hooked_hits))
    return;

  // Nothing to show in gameplay (the game hides its cursor there), unless a cursor is injected
  if ( menu_dbg.game_cursor != nullptr && *menu_dbg.game_cursor == 0 &&
       ! menu_dbg.inject.active )
    return;

  float fx = 0.0f, fy = 0.0f;

  if (! MenuUnits (fx, fy))
    return;

  std::vector <menu_hit_s> hits;
  bool                     injected = false;
  double                   age      = 0.0;
  {
    std::scoped_lock lock (menu_dbg.lock);

    hits     = menu_dbg.last;
    injected = menu_dbg.inject.active;
    age      = Now () - menu_dbg.last_time;
  }

  ImDrawList*  draw = ImGui::GetForegroundDrawList ();
  const ImVec2 size = ImGui::GetIO ().DisplaySize;

  const float sx = fx * size.x,
              sy = fy * size.y;

  // Boxes not tested again for a while (the mouse rests) are drawn fainter
  const int   alpha         = age < 0.5 ? 255 : 110;
  const ImU32 inside_color  = IM_COL32 ( 64, 255,  96, alpha);
  const ImU32 outside_color = IM_COL32 (255,  80,  64, alpha * 2 / 3);

  // The same box, asked for more than once in a frame (often by several functions), is drawn
  //   once, labelled with the first function that asked and how many others did
  struct box_s { const menu_hit_s* hit; std::vector <uintptr_t> callers; };
  std::vector <box_s> shown;
  int inside = 0;

  for (const auto& hit : hits)
  {
    auto it =
      std::find_if (shown.begin (), shown.end (), [&](const box_s& s)
      {
        return s.hit->left  == hit.left  && s.hit->top    == hit.top &&
               s.hit->right == hit.right && s.hit->bottom == hit.bottom;
      });

    if (it == shown.end ())
      shown.push_back ({ &hit, { hit.callers [0] } });

    else if (std::find (it->callers.begin (), it->callers.end (), hit.callers [0]) == it->callers.end ())
      it->callers.push_back (hit.callers [0]);
  }

  for (const auto& [hit, callers] : shown)
  {
    const ImU32  color = hit->result != 0 ? inside_color : outside_color;
    const ImVec2 a (hit->left  * sx, hit->top    * sy);
    const ImVec2 b (hit->right * sx, hit->bottom * sy);

    const std::string label =
      callers.size () > 1 ? std::format ("{} +{}", CodeAddress (callers [0]), callers.size () - 1)
                          : CodeAddress (callers [0]);

    draw->AddRect (a, b, color, 0.0f, 0, hit->result != 0 ? 2.5f : 1.0f);
    draw->AddText (ImVec2 (a.x + 3.0f, a.y - ImGui::GetTextLineHeight ()), color, label.c_str ());

    inside += hit->result != 0;
  }

  // The cursor as the menus see it
  float cx = 0.0f, cy = 0.0f;

  std::string info =
    hits.empty () ? std::string ("Menu hit tests: none yet (menus test when the mouse moves)")
                  : std::format ("Menu hit tests: {} boxes, {} under the cursor, {:.1f} s ago", shown.size (), inside, age);

  if (MenuCursor (cx, cy))
  {
    const ImVec2 c (cx * sx, cy * sy);
    const ImU32  color = IM_COL32 (255, 255, 0, 255);

    draw->AddLine (ImVec2 (c.x - 12.0f, c.y), ImVec2 (c.x + 12.0f, c.y), color, 1.5f);
    draw->AddLine (ImVec2 (c.x, c.y - 12.0f), ImVec2 (c.x, c.y + 12.0f), color, 1.5f);

    info += std::format ("  |  cursor {:.0f}, {:.0f} (UI units){}", cx, cy, injected ? ", injected" : "");
  }

  const ImVec2 at (8.0f, size.y - ImGui::GetTextLineHeight () - 8.0f);

  draw->AddRectFilled (ImVec2 (at.x - 4.0f, at.y - 2.0f),
                       ImVec2 (at.x + ImGui::CalcTextSize (info.c_str ()).x + 4.0f, at.y + ImGui::GetTextLineHeight () + 2.0f),
                       IM_COL32 (0, 0, 0, 160));
  draw->AddText (at, IM_COL32 (255, 255, 255, 255), info.c_str ());
}

// FAR.Debug hits: the last frame's hit tests as text
std::string
DumpMenuHits (void)
{
  if (! menu_dbg.hooked_hits)
    return "The menu hit test was not found in this build";

  if (! MenuRecording ())
  {
    menu_dbg.logging = true;
    return "Recording menu hit tests from the next frame: run 'hits' again (hits off stops)";
  }

  std::vector <menu_hit_s> hits;
  bool                     injected = false;
  uint64_t                 frames   = 0;
  double                   age      = 0.0;
  {
    std::scoped_lock lock (menu_dbg.lock);

    hits     = menu_dbg.last;
    injected = menu_dbg.inject.active;
    frames   = menu_dbg.frame - menu_dbg.last_frame;
    age      = Now () - menu_dbg.last_time;
  }

  std::string out;
  float cx = 0.0f, cy = 0.0f;

  if (MenuCursor (cx, cy))
    out = std::format ("Cursor {:.1f}, {:.1f} UI units{}\n", cx, cy, injected ? " (injected)" : "");

  // Group the same box from the same code
  struct line_s { const menu_hit_s* hit; int count; };
  std::vector <line_s> lines;

  for (const auto& hit : hits)
  {
    auto it =
      std::find_if (lines.begin (), lines.end (), [&](const line_s& l)
      {
        return std::equal (std::begin (l.hit->callers), std::end (l.hit->callers), std::begin (hit.callers))
            && l.hit->left == hit.left && l.hit->top == hit.top && l.hit->right == hit.right && l.hit->bottom == hit.bottom;
      });

    if (it != lines.end ()) it->count++;
    else                    lines.push_back ({ &hit, 1 });
  }

  if (hits.empty ())
    return out + "No hit tests yet (menus test when the mouse moves: try 'mouse <x> <y>')";

  out += std::format ( "{} hit tests ({} boxes) in the last frame that had any, {} frames ({:.1f} s) ago:\n",
                         hits.size (), lines.size (), frames, age );

  for (const auto& [hit, count] : lines)
  {
    out += std::format ( "  {} {:7.1f},{:7.1f} - {:7.1f},{:7.1f}  {} < {} < {}{}\n",
                           hit->result != 0 ? "INSIDE " : "outside",
                           hit->left, hit->top, hit->right, hit->bottom,
                           CodeAddress (hit->callers [0]), CodeAddress (hit->callers [1]),
                           CodeAddress (hit->callers [2]), count > 1 ? std::format ("  x{}", count) : std::string () );
  }

  return out;
}

// FAR.Debug mouse [<x> <y> | off]: in UI units
std::string
MenuMouse (const std::string& a, const std::string& b)
{
  if (! menu_dbg.hooked_mouse)
    return "The menu mouse block was not found in this build";

  float fx = 0.0f, fy = 0.0f, ww = 0.0f, wh = 0.0f;

  if (! (MenuUnits (fx, fy) && WindowSize (ww, wh)))
    return "The UI's size is not known in this build";

  std::scoped_lock lock (menu_dbg.lock);

  auto& inj = menu_dbg.inject;

  if (a == "off")
  {
    inj.active = false;
    return "The real mouse moves the cursor again";
  }

  if (! a.empty ())
  {
    char* end_x = nullptr;
    char* end_y = nullptr;

    const float x = strtof (a.c_str (), &end_x);
    const float y = strtof (b.c_str (), &end_y);

    if (end_x == a.c_str () || end_y == b.c_str ())
      return "mouse <x> <y> (UI units) | mouse off";

    const float from_x = inj.active ? inj.x : inj.real_x;
    const float from_y = inj.active ? inj.y : inj.real_y;

    inj.x      = x * fx * ww;
    inj.y      = y * fy * wh;
    inj.dx     = inj.x - from_x;
    inj.dy     = inj.y - from_y;
    inj.move   = 1;
    inj.active = true;

    if (inj.dx == 0.0f && inj.dy == 0.0f)
      inj.dx = 1.0f; // still a movement, for the hover

    return std::format ("Cursor held at {:.1f}, {:.1f} UI units (window {:.0f}, {:.0f}) until 'mouse off' or the mouse moves",
                          x, y, inj.x, inj.y);
  }

  return std::format ( "Cursor {}: window {:.0f}, {:.0f} (real {:.0f}, {:.0f}); UI units {:.1f}, {:.1f}; {} clicks done",
                         inj.active ? "injected" : "real",
                         inj.active ? inj.x : inj.real_x, inj.active ? inj.y : inj.real_y, inj.real_x, inj.real_y,
                         (inj.active ? inj.x : inj.real_x) / (fx * ww), (inj.active ? inj.y : inj.real_y) / (fy * wh),
                         inj.clicks );
}

// FAR.Debug click [left|right|middle] [<x> <y>]
std::string
MenuClick (std::vector <std::string> args)
{
  if (! menu_dbg.hooked_mouse)
    return "The menu mouse block was not found in this build";

  uint32_t button = 1;

  if (! args.empty ())
  {
    if      (args [0] == "left")   { button = 1; args.erase (args.begin ()); }
    else if (args [0] == "right")  { button = 2; args.erase (args.begin ()); }
    else if (args [0] == "middle") { button = 4; args.erase (args.begin ()); }
  }

  std::string moved;

  if (args.size () >= 2)
  {
    moved = MenuMouse (args [0], args [1]);

    if (! moved.starts_with ("Cursor held"))
      return moved;
  }

  else if (! args.empty ())
    return "click [left|right|middle] [<x> <y>]";

  std::scoped_lock lock (menu_dbg.lock);

  auto& inj = menu_dbg.inject;

  if (inj.phase > 0 || inj.delay > 0)
    return "A click is still in progress";

  inj.button = button;
  inj.delay  = moved.empty () ? 0 : 3; // let the menu hover the new spot first
  inj.phase  = 1;

  return std::format ("{} click{}", button == 1 ? "Left" : button == 2 ? "Right" : "Middle",
                        moved.empty () ? " at the cursor" : " after: " + moved);
}

// FAR.Debug drag left|right|middle <x> <y> <seconds> [<reports>] | wheel <notches>
std::string
MenuDrag (const std::vector <std::string>& args)
{
  if (! menu_dbg.hooked_mouse)
    return "The menu mouse block was not found in this build";

  const uint32_t button = args.empty ()       ? 0 :
                          args [0] == "left"  ? 1 :
                          args [0] == "right" ? 2 : args [0] == "middle" ? 4 : 0;

  if (button == 0 || args.size () < 4)
    return "drag left|right|middle <x> <y> <seconds> [<reports>] (x, y: counts a second; reports a second, 1000)";

  std::scoped_lock lock (menu_dbg.lock);

  auto& inj = menu_dbg.inject;

  inj.per_x   = atof (args [1].c_str ());
  inj.per_y   = atof (args [2].c_str ());
  inj.seconds = std::clamp (atof (args [3].c_str ()), 0.0, 60.0);
  inj.reports = args.size () > 4 ? std::clamp (atof (args [4].c_str ()), 1.0, 8000.0) : 1000.0;
  inj.sent_x  = inj.sent_y = 0.0;
  inj.pressed = false;
  inj.since   = Now ();
  inj.drag    = button;

  return std::format ("Dragging {}, {} counts a second for {} s, {} reports a second", inj.per_x, inj.per_y, inj.seconds, inj.reports);
}

// FAR.Debug screenshot [clean] | screenshot last
//
//   Special K's own capture (as its screenshot key): the game's swap chain is read, so it works
//     while the desktop cannot be captured (locked, a disconnected remote session, the game in
//     the background). The default stage keeps Special K's overlay (the hit boxes, debug
//     windows); "clean" captures before it. Captures finish a few frames later, so the file is
//     asked for with "screenshot last".
struct screenshot_req_s {
  std::filesystem::file_time_type requested = { };
  bool                            pending   = false;
} far_shot;

std::string
LastScreenshot (void)
{
  const wchar_t* base =
    SK_GetCurrentRenderBackend ().screenshot_mgr->getBasePath ();

  std::error_code ec;

  if (base == nullptr || ! std::filesystem::exists (base, ec))
    return "No screenshot folder yet";

  std::filesystem::path           newest,      clip;
  std::filesystem::file_time_type newest_time, clip_time;

  for ( const auto& entry :
          std::filesystem::recursive_directory_iterator (base, std::filesystem::directory_options::skip_permission_denied, ec) )
  {
    if (! entry.is_regular_file (ec))
      continue;

    const auto time = entry.last_write_time (ec);

    if (ec)
      continue;

    // Special K's clipboard copies (hdr10_clipboard.png, .avif) are not screenshots
    if (entry.path ().filename ().wstring ().starts_with (L"hdr10_clipboard"))
    {
      if (clip.empty () || time > clip_time)
      {
        clip      = entry.path ();
        clip_time = time;
      }

      continue;
    }

    if (newest.empty () || time > newest_time)
    {
      newest      = entry.path ();
      newest_time = time;
    }
  }

  if (newest.empty ())
    return std::format ("No screenshots in {}", SK_WideCharToUTF8 (base).c_str ());

  // Every file written for the last request (an HDR capture writes .jxr and .png)
  std::string out;
  bool        fresh = far_shot.pending && newest_time >= far_shot.requested;

  for ( const auto& entry :
          std::filesystem::directory_iterator (newest.parent_path ().parent_path (), ec) )
  {
    if (! entry.is_directory (ec))
      continue;

    for (const auto& file : std::filesystem::directory_iterator (entry.path (), ec))
    {
      const auto time = file.last_write_time (ec);

      if ((! ec) && file.is_regular_file (ec) && file.path ().stem () == newest.stem () &&
           time >= newest_time - std::chrono::seconds (10))
        out += std::format ("{}\n", SK_WideCharToUTF8 (file.path ().wstring ()).c_str ());
    }
  }

  if (out.empty ())
    out = std::format ("{}\n", SK_WideCharToUTF8 (newest.wstring ()).c_str ());

  // HDR captures are saved as .jxr only; the clipboard copy (CopyToClipboard) is a PNG that
  //   ordinary image viewers open (HDR10, so it looks flat without HDR)
  if ((! clip.empty ()) && clip_time >= newest_time - std::chrono::seconds (10))
    out += std::format ("{} (clipboard copy, HDR10)\n", SK_WideCharToUTF8 (clip.wstring ()).c_str ());

  if (far_shot.pending && ! fresh)
    return "The requested screenshot is not written yet (try again); the newest is:\n" + out;

  far_shot.pending = false;

  return out;
}

std::string
Screenshot (const std::string& what)
{
  if (what == "last")
    return LastScreenshot ();

  const bool clean = what == "clean";

  if (! what.empty () && ! clean)
    return "screenshot [clean] | screenshot last";

  far_shot.requested = std::filesystem::file_time_type::clock::now () - std::chrono::seconds (1);
  far_shot.pending   = true;

  if (! SK::SteamAPI::TakeScreenshot (clean ? SK_ScreenshotStage::BeforeOSD
                                            : SK_ScreenshotStage::EndOfFrame, false))
  {
    far_shot.pending = false;
    return "Special K could not start a screenshot";
  }

  return std::format ( "Screenshot requested ({}); 'screenshot last' gives the file once written",
                         clean ? "without Special K's overlay" : "with Special K's overlay" );
}

} // namespace


namespace {

// -- Mount log ---------------------------------------------------------------
//
// Why a ride on a moose or boar ended, in FAR's log, for testers: a mount
//   that ends at once (the animal rears up and throws the rider) is the moose's
//   per-frame check finding its rider link broken (+2BE0 set, rider handle at +2C80
//   no longer a live player), or a player state that drops the ride.  Each line
//   has the time since the mount, the game's step and who called.

const char* mount_start_pattern =   // The player mounts what it interacts with (rdx)
  "48 85 D2 0F 84 ?? ?? ?? ?? 55 56 57 48 8D 6C 24 B9 48 81 EC C0 00 00 00 48 8B 01 48 8B F2 48 8B F9 FF 90 E8 00 00 00";
const char* mount_player_end_pattern = // The player leaves its mount (does nothing unless riding: +12AEC)
  "48 8B C4 55 57 41 55 48 8D 6C 24 90 48 81 EC 70 01 00 00 83 B9 EC 2A 01 00 00 44 8B EA 48 8B F9 0F 84";
const char* mount_animal_end_pattern = // The animal drops its rider (does nothing unless it has one: +2BE0)
  "40 53 48 83 EC 50 83 B9 E0 2B 00 00 00 48 8B D9 0F 84 ?? ?? ?? ?? 48 89 7C 24 60 48 81 C1 80 2C 00 00";

using MountStart_pfn     = void (__fastcall *)(uint8_t* player, uint8_t* target);
using MountPlayerEnd_pfn = void (__fastcall *)(uint8_t* player, int how);
using MountAnimalEnd_pfn = void (__fastcall *)(uint8_t* animal);

MountStart_pfn     MountStart_Original     = nullptr;
MountPlayerEnd_pfn MountPlayerEnd_Original = nullptr;
MountAnimalEnd_pfn MountAnimalEnd_Original = nullptr;

struct mount_log_s {
  std::atomic <double> started = -1.0; // Now () at the last mount
  std::atomic <int>    lines   = 0;    // Capped, in case something calls these every frame
} mount_log;

constexpr int mount_log_max = 200;

float
MountGameStep (void)
{
  const auto& g = SK_FAR_Game_Globals ();

  return (g.ready && g.timer != nullptr && g.timer_get != nullptr) ? g.timer_get (g.timer) : 0.0f;
}

std::string
MountCallers (void)
{
  void*        stack [8] = { };
  const USHORT depth     = RtlCaptureStackBackTrace (2, 6, stack, nullptr); // Past this and the detour

  std::string out;

  for (USHORT i = 0; i < depth; ++i)
  {
    const uintptr_t at = reinterpret_cast <uintptr_t> (stack [i]);

    out += i == 0 ? "" : " <- ";
    out += (at >= tracker.exe_base && at < tracker.exe_base + 0x4000000)
             ? std::format ("exe+{:X}", at - tracker.exe_base)
             : std::format ("{:X}",     at);
  }

  return out;
}

std::string
MountPlayerState (void)
{
  uint32_t state = 0, sub = 0;

  if (auto* player = static_cast <uint8_t *> (SK_FAR_Game_Player ()); player != nullptr)
  {
    Read (reinterpret_cast <uintptr_t> (player + 0x670), state);
    Read (reinterpret_cast <uintptr_t> (player + 0x674), sub);
  }

  return std::format ("player state {}/{}", state, sub);
}

std::string
MountSince (void)
{
  const double started = mount_log.started.load ();

  return started < 0.0 ? std::string ("no mount seen")
                       : std::format ("{:.3f} s after mounting", Now () - started);
}

bool
MountLogLine (void)
{
  return mount_log.lines.fetch_add (1) < mount_log_max;
}

void
__fastcall
MountStart_Detour (uint8_t* player, uint8_t* target)
{
  uint32_t before = 0;
  Read (reinterpret_cast <uintptr_t> (player + 0x12AEC), before);

  MountStart_Original (player, target);

  uint32_t after = 0;
  Read (reinterpret_cast <uintptr_t> (player + 0x12AEC), after);

  if (before == 0 && after != 0)
  {
    mount_log.started = Now ();

    if (MountLogLine ())
      SK_LOGi0 (L"[Mount] Mounted: %hs, game step %.3f",
                MountPlayerState ().c_str (), MountGameStep ());
  }
}

void
__fastcall
MountPlayerEnd_Detour (uint8_t* player, int how)
{
  uint32_t riding = 0;
  Read (reinterpret_cast <uintptr_t> (player + 0x12AEC), riding);

  if (riding != 0 && MountLogLine ())
    SK_LOGi0 (L"[Mount] Player leaves the mount (%d): %hs, %hs, game step %.3f, called from %hs",
              how, MountSince ().c_str (), MountPlayerState ().c_str (), MountGameStep (),
              MountCallers ().c_str ());

  MountPlayerEnd_Original (player, how);
}

void
__fastcall
MountAnimalEnd_Detour (uint8_t* animal)
{
  uint32_t rider = 0, state = 0, sub = 0, handle = 0;
  Read (reinterpret_cast <uintptr_t> (animal + 0x2BE0), rider);

  if (rider != 0 && MountLogLine ())
  {
    Read (reinterpret_cast <uintptr_t> (animal + 0x670),  state);
    Read (reinterpret_cast <uintptr_t> (animal + 0x674),  sub);
    Read (reinterpret_cast <uintptr_t> (animal + 0x2C80), handle);

    SK_LOGi0 (L"[Mount] Animal drops its rider: %hs, animal state %u/%u, rider handle %08X, %hs, game step %.3f, called from %hs",
              MountSince ().c_str (), state, sub, handle, MountPlayerState ().c_str (), MountGameStep (),
              MountCallers ().c_str ());
  }

  MountAnimalEnd_Original (animal);
}

void
InitMountLog (void)
{
  struct hook_s { const wchar_t* name; const char* what; const char* pattern; void* detour; void** original; };

  const hook_s hooks [] = {
    { L"NieR:Automata Mount (log)",            "Mount start",       mount_start_pattern,
      reinterpret_cast <void *> (&MountStart_Detour),     reinterpret_cast <void **> (&MountStart_Original)     },
    { L"NieR:Automata Dismount (log)",         "Mount player end",  mount_player_end_pattern,
      reinterpret_cast <void *> (&MountPlayerEnd_Detour), reinterpret_cast <void **> (&MountPlayerEnd_Original) },
    { L"NieR:Automata Animal Drops Rider (log)", "Mount animal end", mount_animal_end_pattern,
      reinterpret_cast <void *> (&MountAnimalEnd_Detour), reinterpret_cast <void **> (&MountAnimalEnd_Original) },
  };

  int installed = 0;

  for (const auto& h : hooks)
  {
    uint8_t* at = SK_FAR_Input_FindPattern (h.what, h.pattern);

    if (at != nullptr && MH_OK == SK_CreateFuncHook (h.name, at, h.detour, h.original))
    {
      MH_QueueEnableHook (at);
      ++installed;
    }
  }

  SK_LOGi0 (L"[Mount] Mount log: %d of 3 hooks", installed);
}

} // namespace

void
SK_FAR_DebugTools_Init (void)
{
  tracker.exe_base =
    reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr));

  uint8_t* lookup =
    SK_FAR_Input_FindPattern ("Entity handle lookup", actor_table_pattern);

  if (lookup == nullptr)
    return;

  int32_t cap_disp = 0,
          tab_disp = 0;

  memcpy (&cap_disp, lookup + 0x10, 4);   // cmp ecx,[rip+disp]  (6 bytes at +0x0E)
  memcpy (&tab_disp, lookup + 0x1D, 4);   // add rcx,[rip+disp]  (7 bytes at +0x1A)

  tracker.capacity = reinterpret_cast <uint32_t  *> (lookup + 0x14 + cap_disp);
  tracker.table    = reinterpret_cast <uintptr_t *> (lookup + 0x21 + tab_disp);
  tracker.found    = true;

  tracker.watch_fields = ParseFields (tracker.fields);

  SK_LOGi0 ( L"Entity table @ %p (slots @ %p)", tracker.table, tracker.capacity );

  // Signals come from FAR's script signal patch (installed by the input patches' thread)
  SK_FAR_FPSFixes_SetSignalSink (SignalSink);

  SK_FAR_DebugTools_RegisterCommands ();

  // Who spawns what (optional: the tracker works without it)
  uint8_t* reg =
    SK_FAR_Input_FindPattern ("Entity registration", actor_register_pattern);

  if ( reg != nullptr &&
       MH_OK == SK_CreateFuncHook ( L"NieR:Automata Entity Registration", reg, ActorRegister_Detour,
                                      static_cast_p2p <void> (&ActorRegister_Original) ) )
  {
    MH_QueueEnableHook (reg);

    tracker.hooked = true;
  }

  // Signal and script names: the game's string hash (CRC32 of a string and length)
  uint8_t* hash =
    SK_FAR_Input_FindPattern ("Name hash", name_hash_pattern);

  if ( hash != nullptr &&
       MH_OK == SK_CreateFuncHook ( L"NieR:Automata Name Hash", hash, NameHash_Detour,
                                      static_cast_p2p <void> (&NameHash_Original) ) )
  {
    MH_QueueEnableHook (hash);
  }

  // Script tick: held while the debug pause freezes scripts
  uint8_t* tick =
    SK_FAR_Input_FindPattern ("Script tick", script_tick_pattern);

  if ( tick != nullptr &&
       MH_OK == SK_CreateFuncHook ( L"NieR:Automata Script Tick", tick, ScriptTick_Detour,
                                      static_cast_p2p <void> (&ScriptTick_Original) ) )
  {
    MH_QueueEnableHook (tick);

    timectl.hooked = true;
  }

  // Chapter jump: Chapter Select's entries, started from the frame thread
  InitChapters ();

  // Menu hit boxes and mouse input from the console
  InitMenuDebug ();

  // Why a ride on an animal ended, in FAR's log
  InitMountLog ();
}

bool
SK_FAR_DebugTools_TimeScale (float& scale)
{
  timectl.available = true;

  // The game's own step is frame time x 60 (2021+ code), the scale multiplies it
  static double last = 0.0;
  const  double now  = Now ();
  const  double dt   = last > 0.0 ? now - last : 1.0 / 60.0;

  last = now;

  if (! timectl.paused.load ())
  {
    timectl.scripts_run = true;
    timectl.held        = false;
    return false;
  }

  if (timectl.steps.load () > 0)
  {
    timectl.steps--;
    timectl.stepped++;

    timectl.held        = false;

    // One 60 FPS frame of game time, whatever this frame took
    scale               = static_cast <float> (std::clamp (1.0 / (60.0 * dt), 0.1, 10.0));
    timectl.scripts_run = true;
  }

  else
  {
    scale               = 0.0f;
    timectl.held        = true;
    timectl.scripts_run = ! timectl.freeze_scripts.load ();
  }

  return true;
}

// Before this copy of FAR unloads (a live reload): the next copy does not know about
//   this pause and could not end it, so it ends here. True if it was paused.
bool
SK_FAR_DebugTools_EndPause (void)
{
  const bool was = timectl.paused.exchange (false);

  timectl.steps       = 0;
  timectl.scripts_run = true;
  timectl.held        = false;

  return was;
}

// Game time is held by the debug pause this frame (not stepping): clocks of FAR's own that
//   follow game time (the material clock, fps_fixes.cpp) hold too
bool
SK_FAR_DebugTools_TimeHeld (void)
{
  return timectl.held.load ();
}

// For the event timeline (event_timeline.cpp): the game's table of entities ({ handle, info } slots of
//   10h bytes) and its number of slots, both behind a pointer or a static; false in a release without it
bool
SK_FAR_DebugTools_EntityTable (uintptr_t& table, uintptr_t& slots)
{
  if (! tracker.found)
    return false;

  table = reinterpret_cast <uintptr_t> (tracker.table);
  slots = reinterpret_cast <uintptr_t> (tracker.capacity);

  return true;
}

std::string
SK_FAR_DebugTools_HashName (uint32_t hash)
{
  return HashName (hash);
}

bool
SK_FAR_DebugTools_AddName (uint32_t hash, const char* name)
{
  const size_t len = strlen (name);

  return hash != 0 && len > 0 && len < sizeof (name_table_s::entry_s::name) && LearnName (hash, name, len);
}

// A bit of the 38h words of flags from 80h before debug group 0
std::string
SK_FAR_DebugTools_FlagName (int word, uint32_t mask)
{
  return FlagName (word, mask);
}

// The game's time step, in 60 FPS frames
bool
SK_FAR_DebugTools_TimeStep (float& step)
{
  const auto& g = SK_FAR_Game_Globals ();

  if (g.timer_get == nullptr)
    return false;

  step = TimeStep (g);

  return true;
}

// Once per frame, from the end of the frame
void
SK_FAR_DebugTools_Tick (void)
{
  if (! (tracker.found && tracker.enabled))
    return;

  std::scoped_lock lock (tracker.lock);

  Tick ();
}

namespace
{

// The debug tools' panels: each a window of its own, opened from the menus of the bar
//   across the top of the screen (DrawTopBar).
enum panel_e : int
{
  panel_settings, panel_actors, panel_events, panel_sources, panel_enemies,
  panel_scripts,  panel_timeline, panel_compare, panel_save_data, panel_debug_flags,
  panel_culling,  panel_count
};

struct ui_s
{
  bool tools        = false;  // the debug tools' top bar and their windows
  bool windows [panel_count] = { };          // each panel's window is open
  bool keep_visible = false;  // ... while the control panel is closed (no input)
  bool movie_player = false;  // Tools > Movie Player, its own window (movie_player.cpp)

  bool show_kind [event_kind_e::count] = { true, true, true, true, true, true, true };
  char event_filter [128] = { };
  bool follow       = true;

  bool     timeline_follow = true;   // stay on the newest frame
  int      timeline_index  = 0;
  uint32_t timeline_sel    = 0;      // highlighted actor
  int      timeline_trail  = 120;    // frames of trail on the map
  int      step_count      = 10;
} ui;

// Actions shared by the windows and the FAR.Debug console command (tracker locked)
void
StopCapture (void)
{
  if (tracker.capturing < 0)
    return;

  auto&       capture = tracker.captures [tracker.capturing];
  const char* label   = tracker.capturing == 0 ? "A" : "B";

  capture.active    = false;
  capture.done      = true;
  tracker.capturing = -1;

  if (capture.end.empty ())
    capture.end = "by hand";

  AddEvent (std::format ("Frame-rate capture {} stopped ({}): {:.1f} s, {} frames ({:.1f} FPS)",
                           label, capture.end, capture.time, capture.frames, capture.time > 0.0 ? capture.frames / capture.time : 0.0));
}

void
StartCapture (int i)
{
  StopCapture ();

  auto& capture = tracker.captures [i];

  capture           = { };
  capture.active    = true;
  capture.start     = tracker.time;
  tracker.capturing = i;

  // State durations count from the next change on
  for (auto& [handle, actor] : tracker.actors)
    actor.watch_since.assign (actor.watch_since.size (), tracker.time);

  AddEvent (std::format ("Frame-rate capture {} started", i == 0 ? "A" : "B"));
}

void
SetTracking (bool enable)
{
  if (enable == tracker.enabled)
    return;

  tracker.enabled = enable;

  if (enable)
  {
    OpenLog  ();
    AddEvent ("Tracking started");
    return;
  }

  StopCapture   ();
  StopRecording  ();
  StopWriteWatch ("tracking stopped");
  tracker.trigger.capture = -1;
  AddEvent ("Tracking stopped");
  tracker.recording = false;
  tracker.actors.clear ();
  tracker.history.clear ();
  tracker.history_labels.clear ();
  tracker.scripts.clear ();
  tracker.last_time = 0.0;
  tracker.game      = { };

  std::scoped_lock lock (sources.lock);
  sources.pending.clear ();
}

void
SetRecording (bool enable)
{
  tracker.recording = enable && tracker.enabled;

  if (tracker.recording) StartRecording ();
  else                   StopRecording  ();
}

void
SetWatchFields (const char* fields)
{
  strncpy_s (tracker.fields, fields, _TRUNCATE);

  tracker.watch_fields = ParseFields (tracker.fields);

  if (tracker.recording)
  {
    StopRecording  ();
    StartRecording ();
  }
}

void
DumpSources (void)
{
  AddEvent ("SOURCES " + std::to_string (tracker.source_counts.size ()));

  for (const auto& [key, count] : tracker.source_counts)
  {
    AddEvent (std::format ("  {:6} {}", count.count, key));

    // The whole stack of its first spawn, on one line (the first line names the thread)
    std::string frames;
    size_t      line = count.stack.find ('\n');

    while (line != std::string::npos && line + 1 < count.stack.size ())
    {
      const size_t next = count.stack.find ('\n', line + 1);

      frames += (frames.empty () ? "" : " <- ") +
        count.stack.substr (line + 1, (next == std::string::npos ? count.stack.size () : next) - line - 1);

      line = next;
    }

    AddEvent ("         stack " + frames);
  }
}

void DumpCompare (void); // after CompareCaptures

std::string
TriggerText (void)
{
  const auto& t = tracker.trigger;

  if (t.capture < 0)
    return "not armed";

  return std::format ( "capture {} on {}{}{}{}{}", t.capture == 0 ? "A" : "B", trigger_kind_names [t.kind],
                         t.text.empty () ? "" : " ", t.text,
                         t.stop_kind >= 0 ? std::format (" until {}{}{}", trigger_kind_names [t.stop_kind],
                                                           t.stop_text.empty () ? "" : " ", t.stop_text) : "",
                         t.duration > 0.0 ? std::format (" for {:.1f} s", t.duration) : "" );
}

// Capture i: now, or armed to start when 'kind' happens (name containing 'text');
//   stops when 'stop_kind' happens (-1: no) or after 'duration' s (0: no)
void
ArmCapture (int i, int kind, const std::string& text, double duration,
            int stop_kind = -1, const std::string& stop_text = { })
{
  if (stop_kind == trigger_kind_e::now)
    stop_kind = -1;

  if (kind == trigger_kind_e::now)
  {
    tracker.trigger.capture = -1;

    StartCapture (i);

    auto& capture = tracker.captures [i];

    capture.duration  = duration;
    capture.stop_kind = stop_kind;
    capture.stop_text = stop_text;
    capture.cause     = "by hand";
    return;
  }

  tracker.trigger = { i, kind, text, duration, stop_kind, stop_text };

  AddEvent ("Frame-rate " + TriggerText () + " armed");
}

// Track Entities: the Settings window's checkbox and the one on the top bar
constexpr const char* track_entities_tip =
  "Reads the game's entity table every frame: spawns, despawns, states and fast moves "
  "go to logs\\far_entities.log.";

void
DrawSettings (void)
{
  bool enabled = tracker.enabled;

  if (ImGui::Checkbox ("Track Entities", &enabled))
    SetTracking (enabled);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("%s", track_entities_tip);

  ImGui::SameLine ();

  if (tracker.enabled)
    ImGui::Text ("%zu entities, frame %llu", tracker.actors.size (), tracker.frame);
  else
    ImGui::TextDisabled ("Off");

  ImGui::SetNextItemWidth (250.0f);
  ImGui::InputTextWithHint ("Filter", "name, class or vtable RVA", tracker.filter, sizeof (tracker.filter));

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Matching entities get their watch fields read (and recorded).");

  ImGui::SameLine ();
  ImGui::Checkbox ("Only Matching", &tracker.only_matching);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("List (and log fast moves for) only the entities matching the filter.");

  ImGui::SetNextItemWidth (250.0f);

  if (ImGui::InputTextWithHint ("Watch Fields", "670:i32 94:f32 (hex offset:type)", tracker.fields, sizeof (tracker.fields)))
    SetWatchFields (tracker.fields);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Offsets (hex) into the object of each matching entity; types u8 i32 u32 f32 ptr.\n"
                       "Integer fields log every change (e.g. states).");

  ImGui::SetNextItemWidth (250.0f);
  ImGui::InputFloat ("Log Moves Faster Than (units / s)", &tracker.fast_speed, 10.0f, 100.0f, "%.0f");
  tracker.fast_speed = std::max (0.0f, tracker.fast_speed);

  ImGui::BeginDisabled (! tracker.enabled);

  if (bool recording = tracker.recording; ImGui::Checkbox ("Record Matching Entities (CSV)", &recording))
    SetRecording (recording);

  if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
    SK_FAR_SetTooltip ("Every frame, one row per matching entity: logs\\far_entity_track.csv.");

  ImGui::SameLine ();

  if (ImGui::Button ("Dump to Log"))
    DumpSnapshot ();

  ImGui::SameLine ();

  if (ImGui::Button ("Reset Peaks"))
  {
    for (auto& [handle, actor] : tracker.actors)
      actor.peak = 0.0f;
  }

  ImGui::EndDisabled ();

  // Game state
  ImGui::Separator ();

  if (tracker.enabled && tracker.game.have)
  {
    const auto& game = tracker.game;

    ImGui::Text ( "Game: %s%s, time step %.3f frames (x%.2f, %s)",
                    PhaseName (game.phase), game.loading ? ", loading" : "",
                      game.time_step, game.time_scale, SpeedName (game.speed) );
  }
  else
    ImGui::TextDisabled ("Game state: %s", tracker.enabled ? "not found yet" : "tracking is off");

  ImGui::Checkbox ("Log Game State", &tracker.log_game);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("GAME (pause / menu phase, loading), TIME (game time stopped, slowed or sped up for 3+ frames) "
                       "and FLAG (script and debug flag bits) events.  Every event also notes the state it happened in.");

  ImGui::SameLine ();
  ImGui::Checkbox ("Log Script Handlers", &tracker.log_scripts);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("SCRIPT events: script event handlers starting and ending, triggers added and removed.");

  ImGui::SameLine ();
  ImGui::Checkbox ("Log Signals", &tracker.log_signals);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("SIGNAL events: every script signal, with the entity it was sent to.\n"
                       "Needs FAR's script signal fix to be installed (Frame-Rate fixes).");

  ImGui::Separator ();

  ImGui::TextDisabled ("Pick a panel from the list on the left; right-click one to give it a window of its own.");
}

void
DrawActorTable (void)
{
  if (! tracker.enabled)
  {
    ImGui::TextDisabled ("Tracking is off: turn on Tracking > Track Entities.");
    return;
  }

  std::vector <actor_s *> sorted;

  for (auto& [handle, actor] : tracker.actors)
  {
    if ((! tracker.only_matching) || actor.matches)
      sorted.push_back (&actor);
  }

  std::sort (sorted.begin (), sorted.end (),
    [](const actor_s* a, const actor_s* b) { return a->slot < b->slot; });

  ImGui::Text ("%zu entities shown", sorted.size ());

  const int columns =
    std::min (11 + static_cast <int> (tracker.watch_fields.size ()), 64);

  constexpr ImGuiTableFlags table_flags =
    ImGuiTableFlags_Borders   | ImGuiTableFlags_RowBg    | ImGuiTableFlags_ScrollY |
    ImGuiTableFlags_ScrollX   | ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_SizingFixedFit;

  if (! ImGui::BeginTable ("##FAR_Actors", columns, table_flags, ImVec2 (0.0f, 0.0f)))
    return;

  ImGui::TableSetupScrollFreeze (3, 1);
  ImGui::TableSetupColumn ("Slot");
  ImGui::TableSetupColumn ("Name");
  ImGui::TableSetupColumn ("Class");
  ImGui::TableSetupColumn ("VTable");
  ImGui::TableSetupColumn ("Object");
  ImGui::TableSetupColumn ("Position");
  ImGui::TableSetupColumn ("Yaw");
  ImGui::TableSetupColumn ("Speed");
  ImGui::TableSetupColumn ("Peak");
  ImGui::TableSetupColumn ("Age");
  ImGui::TableSetupColumn ("Spawned From");

  for (int i = 11; i < columns; ++i)
    ImGui::TableSetupColumn (FieldName (tracker.watch_fields [i - 11]).c_str ());

  ImGui::TableHeadersRow ();

  ImGuiListClipper clipper;
  clipper.Begin (static_cast <int> (sorted.size ()));

  while (clipper.Step ())
  {
    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
    {
      const actor_s* actor = sorted [row];

      ImGui::TableNextRow ();

      ImGui::TableNextColumn (); ImGui::Text ("%u", actor->slot);
      ImGui::TableNextColumn ();

      ImGui::PushID (static_cast <int> (actor->handle));

      if (ImGui::Selectable (actor->name [0] != '\0' ? actor->name : "(unnamed)", actor->matches && tracker.filter [0] != '\0'))
        ImGui::SetClipboardText (std::format ("{:X}", actor->obj).c_str ());

      ImGui::PopID ();

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("Click: copy the object's address\nHandle %08X  info %llX",
                             actor->handle, static_cast <unsigned long long> (actor->info));

      ImGui::TableNextColumn (); ImGui::TextUnformatted (actor->type);
      ImGui::TableNextColumn (); ImGui::Text ("%llX", static_cast <unsigned long long> (actor->vtable != 0 ? actor->vtable - tracker.exe_base : 0));
      ImGui::TableNextColumn (); ImGui::Text ("%llX", static_cast <unsigned long long> (actor->obj));
      ImGui::TableNextColumn (); ImGui::Text ("%8.2f %8.2f %8.2f", actor->pos [0], actor->pos [1], actor->pos [2]);
      ImGui::TableNextColumn (); ImGui::Text ("%6.3f", actor->yaw);
      ImGui::TableNextColumn (); ImGui::Text ("%7.1f", actor->speed);
      ImGui::TableNextColumn (); ImGui::Text ("%7.1f", actor->peak);
      ImGui::TableNextColumn (); ImGui::Text ("%6.1f s", tracker.time - actor->spawn_time);
      ImGui::TableNextColumn ();

      if (! actor->source.empty ())
      {
        ImGui::TextUnformatted (actor->source.c_str ());

        if (ImGui::IsItemHovered ())
          SK_FAR_SetTooltip ("%s", actor->stack.c_str ());
      }

      for (int i = 11; i < columns; ++i)
      {
        ImGui::TableNextColumn ();

        const size_t field = static_cast <size_t> (i - 11);

        if (actor->matches && field < actor->watch.size ())
          ImGui::TextUnformatted (FormatField (tracker.watch_fields [field].type, actor->watch [field]).c_str ());
      }
    }
  }

  ImGui::EndTable ();
}

void
DrawEvents (void)
{
  static const char* kind_names [event_kind_e::count] =
    { "Spawn", "Despawn", "State", "Fast", "Game", "Script", "Other" };

  for (int kind = 0; kind < event_kind_e::count; ++kind)
  {
    if (kind > 0)
      ImGui::SameLine ();

    ImGui::Checkbox (kind_names [kind], &ui.show_kind [kind]);
  }

  ImGui::SameLine ();
  ImGui::SetNextItemWidth (200.0f);
  ImGui::InputTextWithHint ("##EventFilter", "text filter", ui.event_filter, sizeof (ui.event_filter));

  ImGui::SameLine ();
  ImGui::Checkbox ("Follow", &ui.follow);

  ImGui::SameLine ();

  if (ImGui::Button ("Clear"))
    tracker.events.clear ();

  std::vector <const event_s *> shown;

  for (const auto& event : tracker.events)
  {
    if (! ui.show_kind [event.kind])
      continue;

    if (ui.event_filter [0] != '\0' && SK_FAR_StrStrI (event.text.c_str (), ui.event_filter) == nullptr)
      continue;

    shown.push_back (&event);
  }

  if (ImGui::BeginChild ("##FAR_ActorEventList", ImVec2 (0.0f, 0.0f), true, ImGuiWindowFlags_HorizontalScrollbar))
  {
    ImGuiListClipper clipper;
    clipper.Begin (static_cast <int> (shown.size ()));

    while (clipper.Step ())
    {
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
      {
        const auto* event = shown [i];

        if (event->context.empty ())
          ImGui::Text ("[f %llu  %.3f s] %s", event->frame, event->time, event->text.c_str ());
        else
          ImGui::Text ("[f %llu  %.3f s  %s] %s", event->frame, event->time, event->context.c_str (), event->text.c_str ());
      }
    }

    if (ui.follow)
      ImGui::SetScrollHereY (1.0f);
  }

  ImGui::EndChild ();
}

// Debug pause / frame step (UI, menu and console command; tracker locked)
void
SetPaused (bool on)
{
  if (on == timectl.paused.load ())
    return;

  if (on)
  {
    timectl.steps   = 0;
    timectl.stepped = 0;
  }

  timectl.paused = on;

  AddEvent (on ? std::string ("Debug pause: game time held") + (timectl.freeze_scripts ? ", scripts held" : "")
               : std::format ("Debug pause off ({} frames stepped)", timectl.stepped.load ()));
}

void
StepFrames (int frames)
{
  SetPaused (true);

  timectl.steps += std::max (1, frames);
}

std::string
PauseStatus (void)
{
  if (! timectl.available)
    return "pause unavailable (no game time scale)";

  if (! timectl.paused)
    return "running";

  return std::format ("paused, {} frames stepped{}{}", timectl.stepped.load (),
                        timectl.steps > 0 ? std::format (", {} to go", timectl.steps.load ()) : "",
                        timectl.freeze_scripts ? (timectl.hooked ? ", scripts held" : ", scripts NOT held (hook missing)") : "");
}

void
DrawPauseControls (void)
{
  ImGui::BeginDisabled (! timectl.available);

  if (ImGui::Button (timectl.paused ? "Resume" : "Pause"))
    SetPaused (! timectl.paused);

  ImGui::SameLine ();

  if (ImGui::Button ("Step"))
    StepFrames (1);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Let one 60 FPS frame of game time through, then hold again.");

  ImGui::SameLine ();
  ImGui::SetNextItemWidth (ImGui::GetFontSize () * 5.0f);
  ImGui::InputInt ("##StepCount", &ui.step_count);
  ui.step_count = std::clamp (ui.step_count, 1, 6000);

  ImGui::SameLine ();

  if (ImGui::Button ("Step N"))
    StepFrames (ui.step_count);

  ImGui::SameLine ();

  if (bool freeze = timectl.freeze_scripts; ImGui::Checkbox ("Hold Scripts", &freeze))
    timectl.freeze_scripts = freeze;

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("While paused, skip the scripts' per-frame tick too (their handlers and main fibers), "
                       "so nothing that polls every frame runs.  Stepping runs them for that frame.");

  ImGui::EndDisabled ();

  ImGui::SameLine ();
  ImGui::TextDisabled ("%s", PauseStatus ().c_str ());

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Pause holds the game's time scale at 0.  Code that moves things a fixed amount per frame "
                       "keeps going while paused: whatever still moves is frame-rate dependent.");
}

void
DrawTimeline (void)
{
  auto& history = tracker.history;

  if (! tracker.enabled)
  {
    ImGui::TextDisabled ("Tracking is off (Tracking > Track Entities).");
    return;
  }

  if (history.empty ())
  {
    ImGui::TextDisabled ("No frames recorded yet.");
    return;
  }

  const int last = static_cast <int> (history.size ()) - 1;

  if (ui.timeline_follow)
    ui.timeline_index = last;

  ui.timeline_index = std::clamp (ui.timeline_index, 0, last);

  if (ImGui::ArrowButton ("##Back", ImGuiDir_Left) && ui.timeline_index > 0)
  {
    ui.timeline_index--;
    ui.timeline_follow = false;
  }

  ImGui::SameLine ();

  if (ImGui::ArrowButton ("##Forward", ImGuiDir_Right) && ui.timeline_index < last)
    ui.timeline_index++;

  ImGui::SameLine ();
  ImGui::SetNextItemWidth (ImGui::GetContentRegionAvail ().x - ImGui::GetFontSize () * 14.0f);

  if (ImGui::SliderInt ("##Frame", &ui.timeline_index, 0, last, std::format ("{} frames back", last - ui.timeline_index).c_str ()))
    ui.timeline_follow = (ui.timeline_index == last);

  ImGui::SameLine ();
  ImGui::Checkbox ("Live", &ui.timeline_follow);

  ImGui::SameLine ();
  ImGui::SetNextItemWidth (ImGui::GetFontSize () * 5.0f);
  ImGui::InputInt ("Trail", &ui.timeline_trail, 10, 60);
  ui.timeline_trail = std::clamp (ui.timeline_trail, 0, static_cast <int> (tracker.history_max));

  const history_frame_s& hf   = history [ui.timeline_index];
  const history_frame_s* prev = ui.timeline_index > 0 ? &history [ui.timeline_index - 1] : nullptr;

  ImGui::Text ("Frame %llu, %.2f s ago, game step %.3f, %zu entities   (%zu frames kept: only frames game time moved in)",
                 hf.frame, tracker.time - hf.time, hf.step, hf.actors.size (), history.size ());

  // Where each actor was a recorded frame earlier: its step
  std::unordered_map <uint32_t, const history_actor_s *> before;

  if (prev != nullptr)
  {
    for (const auto& a : prev->actors)
      before [a.handle] = &a;
  }

  auto label = [&](uint32_t handle) -> const char*
  {
    auto it = tracker.history_labels.find (handle);
    return it != tracker.history_labels.end () ? it->second.c_str () : "?";
  };

  const float map_size = std::min (ImGui::GetContentRegionAvail ().y, ImGui::GetFontSize () * 22.0f);

  // Actors of the frame
  if (ImGui::BeginChild ("##TimelineTable", ImVec2 (ImGui::GetContentRegionAvail ().x - map_size - ImGui::GetStyle ().ItemSpacing.x, 0.0f)))
  {
    const int fields  = static_cast <int> (tracker.watch_fields.size ());
    const int columns = 8 + fields;

    if (ImGui::BeginTable ("##TimelineActors", columns, ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX | ImGuiTableFlags_RowBg |
                                                         ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_SizingFixedFit))
    {
      ImGui::TableSetupScrollFreeze (0, 1);
      ImGui::TableSetupColumn ("Handle");
      ImGui::TableSetupColumn ("Entity");
      ImGui::TableSetupColumn ("X");
      ImGui::TableSetupColumn ("Y");
      ImGui::TableSetupColumn ("Z");
      ImGui::TableSetupColumn ("Step");
      ImGui::TableSetupColumn ("Speed");
      ImGui::TableSetupColumn ("Yaw");

      for (const auto& field : tracker.watch_fields)
        ImGui::TableSetupColumn (FieldName (field).c_str ());

      ImGui::TableHeadersRow ();

      ImGuiListClipper clipper;
      clipper.Begin (static_cast <int> (hf.actors.size ()));

      while (clipper.Step ())
      {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
        {
          const history_actor_s& a = hf.actors [row];

          ImGui::TableNextRow ();
          ImGui::TableNextColumn ();

          ImGui::PushID (static_cast <int> (a.handle));

          if (ImGui::Selectable (std::format ("{:08X}", a.handle).c_str (), ui.timeline_sel == a.handle,
                                   ImGuiSelectableFlags_SpanAllColumns))
            ui.timeline_sel = (ui.timeline_sel == a.handle) ? 0 : a.handle;

          ImGui::PopID ();

          ImGui::TableNextColumn (); ImGui::TextUnformatted (label (a.handle));
          ImGui::TableNextColumn (); ImGui::Text ("%8.2f", a.pos [0]);
          ImGui::TableNextColumn (); ImGui::Text ("%8.2f", a.pos [1]);
          ImGui::TableNextColumn (); ImGui::Text ("%8.2f", a.pos [2]);
          ImGui::TableNextColumn ();

          if (auto it = before.find (a.handle); it != before.end ())
          {
            const float dx = a.pos [0] - it->second->pos [0],
                        dy = a.pos [1] - it->second->pos [1],
                        dz = a.pos [2] - it->second->pos [2];

            ImGui::Text ("%.3f", sqrtf (dx * dx + dy * dy + dz * dz));
          }
          else
            ImGui::TextDisabled ("-");

          ImGui::TableNextColumn (); ImGui::Text ("%.1f", a.speed);
          ImGui::TableNextColumn (); ImGui::Text ("%.3f", a.yaw);

          for (int i = 0; i < fields; ++i)
          {
            ImGui::TableNextColumn ();

            if (i < static_cast <int> (a.watch.size ()))
              ImGui::TextUnformatted (FormatField (tracker.watch_fields [i].type, a.watch [i]).c_str ());
          }
        }
      }

      ImGui::EndTable ();
    }
  }

  ImGui::EndChild ();

  ImGui::SameLine ();

  // Top-down map (X right, Z down) of the frame, with the selected actor's trail up to it
  if (ImGui::BeginChild ("##TimelineMap", ImVec2 (map_size, map_size), true))
  {
    ImDrawList*  draw   = ImGui::GetWindowDrawList ();
    const ImVec2 origin = ImGui::GetCursorScreenPos ();
    const ImVec2 size   = ImGui::GetContentRegionAvail ();

    float min_x =  FLT_MAX, max_x = -FLT_MAX,
          min_z =  FLT_MAX, max_z = -FLT_MAX;

    for (const auto& a : hf.actors)
    {
      min_x = std::min (min_x, a.pos [0]); max_x = std::max (max_x, a.pos [0]);
      min_z = std::min (min_z, a.pos [2]); max_z = std::max (max_z, a.pos [2]);
    }

    const float span  = std::max ({ max_x - min_x, max_z - min_z, 10.0f }) * 1.1f;
    const float mid_x = (min_x + max_x) * 0.5f,
                mid_z = (min_z + max_z) * 0.5f;
    const float scale = std::min (size.x, size.y) / span;

    auto to_screen = [&](const float* p)
    {
      return ImVec2 (origin.x + size.x * 0.5f + (p [0] - mid_x) * scale,
                     origin.y + size.y * 0.5f + (p [2] - mid_z) * scale);
    };

    const ImU32 dot      = ImGui::GetColorU32 (ImGuiCol_TextDisabled);
    const ImU32 selected = IM_COL32 (255, 200, 60, 255);

    for (const auto& a : hf.actors)
      draw->AddCircleFilled (to_screen (a.pos), a.handle == ui.timeline_sel ? 4.0f : 2.0f,
                               a.handle == ui.timeline_sel ? selected : dot);

    if (ui.timeline_sel != 0)
    {
      ImVec2 last_point;
      bool   have_last = false;

      for (int i = std::max (0, ui.timeline_index - ui.timeline_trail); i <= ui.timeline_index; ++i)
      {
        for (const auto& a : history [i].actors)
        {
          if (a.handle != ui.timeline_sel)
            continue;

          const ImVec2 point = to_screen (a.pos);

          if (have_last)
            draw->AddLine (last_point, point, selected, 1.5f);

          last_point = point;
          have_last  = true;
          break;
        }
      }
    }

    draw->AddText (ImVec2 (origin.x + 4.0f, origin.y + 2.0f), dot, std::format ("{:.0f} units across, X right, Z down", span).c_str ());
  }

  ImGui::EndChild ();
}

void
DrawSources (void)
{
  static char filter [128] = { };

  ImGui::SetNextItemWidth (250.0f);
  ImGui::InputTextWithHint ("##SourceFilter", "class or address", filter, sizeof (filter));

  ImGui::SameLine ();

  if (ImGui::Button ("Clear"))
    tracker.source_counts.clear ();

  ImGui::SameLine ();

  if (ImGui::Button ("Dump to Log"))
    DumpSources ();

  std::vector <const source_count_s *> sorted;

  for (const auto& [key, count] : tracker.source_counts)
  {
    if (filter [0] == '\0' || SK_FAR_StrStrI (key.c_str (), filter) != nullptr)
      sorted.push_back (&count);
  }

  std::sort (sorted.begin (), sorted.end (),
    [](const source_count_s* a, const source_count_s* b) { return a->count > b->count; });

  constexpr ImGuiTableFlags table_flags =
    ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg     | ImGuiTableFlags_ScrollY |
    ImGuiTableFlags_ScrollX | ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_SizingFixedFit;

  if (! ImGui::BeginTable ("##FAR_SpawnSources", 4, table_flags))
    return;

  ImGui::TableSetupScrollFreeze (0, 1);
  ImGui::TableSetupColumn ("Count");
  ImGui::TableSetupColumn ("Class");
  ImGui::TableSetupColumn ("Last");
  ImGui::TableSetupColumn ("Spawned From");
  ImGui::TableHeadersRow ();

  ImGuiListClipper clipper;
  clipper.Begin (static_cast <int> (sorted.size ()));

  while (clipper.Step ())
  {
    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
    {
      const auto*  count = sorted [row];
      const size_t bar   = count->key.find ('|');

      ImGui::TableNextRow ();
      ImGui::TableNextColumn (); ImGui::Text ("%llu", count->count);
      ImGui::TableNextColumn (); ImGui::TextUnformatted (count->key.substr (0, bar).c_str ());
      ImGui::TableNextColumn (); ImGui::Text ("%.1f s ago", tracker.time - count->last_time);
      ImGui::TableNextColumn ();

      ImGui::PushID (row);

      if (ImGui::Selectable (count->key.substr (bar + 1).c_str ()))
        ImGui::SetClipboardText (count->stack.c_str ());

      ImGui::PopID ();

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("Click: copy the call stack\n%s", count->stack.c_str ());
    }
  }

  ImGui::EndTable ();
}

void
DrawScripts (void)
{
  if (! tracker.enabled)
  {
    ImGui::TextDisabled ("Tracking is off: turn on Tracking > Track Entities.");
    return;
  }

  static char filter [128] = { };
  static bool running_only = false;

  ImGui::SetNextItemWidth (250.0f);
  ImGui::InputTextWithHint ("##ScriptFilter", "script or signal name", filter, sizeof (filter));
  ImGui::SameLine ();
  ImGui::Checkbox ("Running Only", &running_only);

  if (ImGui::BeginTabBar ("##FAR_ScriptTabs"))
  {
    if (ImGui::BeginTabItem ("Event Handlers"))
    {
      std::vector <const trigger_view_s *> sorted;

      for (const auto& [trigger, view] : tracker.scripts)
      {
        if (running_only && ! view.t.busy)
          continue;

        if (filter [0] != '\0' && SK_FAR_StrStrI (view.t.name, filter) == nullptr)
          continue;

        sorted.push_back (&view);
      }

      std::sort (sorted.begin (), sorted.end (), [](const trigger_view_s* a, const trigger_view_s* b)
      {
        if (a->t.busy != b->t.busy) return a->t.busy;
        if (a->t.manager != b->t.manager) return a->t.manager < b->t.manager;
        return strcmp (a->t.name, b->t.name) < 0;
      });

      ImGui::Text ("%zu triggers shown (%zu in all)", sorted.size (), tracker.scripts.size ());

      constexpr ImGuiTableFlags table_flags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg     | ImGuiTableFlags_ScrollY |
        ImGuiTableFlags_ScrollX | ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_SizingFixedFit;

      if (ImGui::BeginTable ("##FAR_ScriptTriggers", 7, table_flags))
      {
        ImGui::TableSetupScrollFreeze (0, 1);
        ImGui::TableSetupColumn ("Mgr");
        ImGui::TableSetupColumn ("Script");
        ImGui::TableSetupColumn ("Kind");
        ImGui::TableSetupColumn ("Handler");
        ImGui::TableSetupColumn ("Runs");
        ImGui::TableSetupColumn ("Last Run");
        ImGui::TableSetupColumn ("Trigger");
        ImGui::TableHeadersRow ();

        ImGuiListClipper clipper;
        clipper.Begin (static_cast <int> (sorted.size ()));

        while (clipper.Step ())
        {
          for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
          {
            const auto* view = sorted [row];

            ImGui::TableNextRow ();
            ImGui::TableNextColumn (); ImGui::Text ("%d", view->t.manager);
            ImGui::TableNextColumn (); ImGui::TextUnformatted (view->t.name);
            ImGui::TableNextColumn (); ImGui::Text ("%u", view->t.kind);
            ImGui::TableNextColumn ();

            if (view->t.busy)
              ImGui::TextColored (ImVec4 (0.4f, 1.0f, 0.4f, 1.0f), "running %.1f s", tracker.time - view->started);
            else if (view->t.done)
              ImGui::TextDisabled ("done");
            else
              ImGui::TextDisabled ("idle");

            ImGui::TableNextColumn (); ImGui::Text ("%llu", view->runs);
            ImGui::TableNextColumn ();

            if (view->last_run > 0.0)
              ImGui::Text ("%.2f s", view->last_run);

            ImGui::TableNextColumn (); ImGui::Text ("%llX", static_cast <unsigned long long> (view->t.trigger));
          }
        }

        ImGui::EndTable ();
      }

      ImGui::EndTabItem ();
    }

    if (ImGui::BeginTabItem ("Signals"))
    {
      if (tracker.signal_counts.empty ())
        ImGui::TextDisabled ("No signals yet (they need FAR's script signal fix: Frame-Rate fixes).");

      if (ImGui::Button ("Clear"))
      {
        tracker.signal_counts.clear ();
        tracker.signal_log.clear    ();
      }

      constexpr ImGuiTableFlags table_flags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg     | ImGuiTableFlags_ScrollY |
        ImGuiTableFlags_ScrollX | ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_SizingFixedFit;

      if (ImGui::BeginTable ("##FAR_Signals", 4, table_flags))
      {
        ImGui::TableSetupScrollFreeze (0, 1);
        ImGui::TableSetupColumn ("Signal");
        ImGui::TableSetupColumn ("Count");
        ImGui::TableSetupColumn ("Last");
        ImGui::TableSetupColumn ("Last Value");
        ImGui::TableHeadersRow ();

        for (const auto& [name, count] : tracker.signal_counts)
        {
          if (filter [0] != '\0' && SK_FAR_StrStrI (name.c_str (), filter) == nullptr)
            continue;

          if (running_only && tracker.time - count.last_time > 5.0)
            continue;

          ImGui::TableNextRow ();
          ImGui::TableNextColumn (); ImGui::TextUnformatted (name.c_str ());
          ImGui::TableNextColumn (); ImGui::Text ("%llu", count.count);
          ImGui::TableNextColumn (); ImGui::Text ("%.1f s ago", tracker.time - count.last_time);
          ImGui::TableNextColumn (); ImGui::TextUnformatted (count.last_target.c_str ());
        }

        ImGui::EndTable ();
      }

      ImGui::EndTabItem ();
    }

    ImGui::EndTabBar ();
  }
}

// Frame-rate comparison
struct compare_row_s
{
  std::string type;
  std::string metric;
  double      a     = 0.0;
  double      b     = 0.0;
  double      ratio = 1.0;
  bool        flag  = false;
};

std::vector <compare_row_s>
CompareCaptures (void)
{
  std::vector <compare_row_s> rows;

  const auto& A = tracker.captures [0];
  const auto& B = tracker.captures [1];

  if (A.time <= 0.0 || B.time <= 0.0)
    return rows;

  auto add = [&](const std::string& type, const std::string& metric, double a, double b)
  {
    if (a <= 0.0 && b <= 0.0)
      return;

    compare_row_s row { type, metric, a, b };

    row.ratio = a > 0.0 ? b / a : 99.0;
    row.flag  = row.ratio < 0.8 || row.ratio > 1.25;

    rows.push_back (row);
  };

  for (const auto& [type, a] : A.classes)
  {
    auto it = B.classes.find (type);

    if (it == B.classes.end ())
      continue;

    const auto& b = it->second;

    // Movement: speed while moving, and how much of its life it spends moving
    if (a.moving_time >= 2.0 && b.moving_time >= 2.0)
    {
      add (type, "speed while moving (u/s)", a.distance / a.moving_time, b.distance / b.moving_time);

      if (a.alive_time > 0.0 && b.alive_time > 0.0)
        add (type, "time spent moving (share)", a.moving_time / a.alive_time, b.moving_time / b.alive_time);
    }

    // Counts: enough of them, and a difference bigger than chance (a few either way)
    auto counted = [](uint64_t x, uint64_t y)
    {
      return std::min (x, y) >= 10 && (x > y ? x - y : y - x) >= 4;
    };

    if (counted (a.spawns, b.spawns))
      add (type, "spawns per minute", a.spawns / A.time * 60.0, b.spawns / B.time * 60.0);

    if (counted (a.jumps, b.jumps))
      add (type, "teleports per minute", a.jumps / A.time * 60.0, b.jumps / B.time * 60.0);

    if (a.despawns >= 5 && b.despawns >= 5)
      add (type, "lifetime (s)", a.lifetime / a.despawns, b.lifetime / b.despawns);

    for (const auto& [state, sa] : a.states)
    {
      auto sb = b.states.find (state);

      if (sb == b.states.end () || sa.count < 5 || sb->second.count < 5)
        continue;

      add (type, "time in state " + state + " (s)", sa.time / sa.count, sb->second.time / sb->second.count);
    }
  }

  std::sort (rows.begin (), rows.end (), [](const compare_row_s& x, const compare_row_s& y)
  {
    if (x.flag != y.flag) return x.flag;
    return fabs (log (std::max (x.ratio, 1e-6))) > fabs (log (std::max (y.ratio, 1e-6)));
  });

  return rows;
}

void
DumpCompare (void)
{
  const auto rows = CompareCaptures ();

  if (rows.empty ())
  {
    AddEvent ("COMPARE needs both captures");
    return;
  }

  AddEvent ( std::format ( "COMPARE A {:.1f} FPS vs B {:.1f} FPS",
                             tracker.captures [0].frames / tracker.captures [0].time,
                             tracker.captures [1].frames / tracker.captures [1].time ) );

  for (const auto& row : rows)
    AddEvent (std::format ("  {} {:<28} {:<36} A {:10.3f}  B {:10.3f}  x{:.2f}", row.flag ? "!!" : "  ",
                             row.type, row.metric, row.a, row.b, row.ratio));
}

void
DrawCompare (void)
{
  if (! tracker.enabled)
  {
    ImGui::TextDisabled ("Tracking is off: turn on Tracking > Track Entities.");
    return;
  }

  ImGui::TextWrapped ( "Play the same scene twice, once per capture, at two frame rates (e.g. 60 FPS, then 120 FPS). "
                       "Classes whose movement, lifetimes or state durations change with the frame rate are listed first. "
                       "State durations use the watch fields of matching entities (filter + watch fields in Settings)." );

  for (int i = 0; i < 2; ++i)
  {
    auto& capture = tracker.captures [i];

    ImGui::PushID (i);

    const char* label = i == 0 ? "A" : "B";

    if (capture.active)
    {
      if (ImGui::Button (std::format ("Stop Capture {}", label).c_str ()))
        StopCapture ();
    }

    else
    {
      ImGui::BeginDisabled (tracker.capturing >= 0);

      if (ImGui::Button (std::format ("Start Capture {}", label).c_str ()))
        StartCapture (i);

      ImGui::EndDisabled ();
    }

    ImGui::SameLine ();

    if (capture.time > 0.0)
      ImGui::Text ( "%s%.1f s, %llu frames, %.1f FPS, %zu classes", capture.active ? "recording: " : "",
                      capture.time, capture.frames, capture.frames / capture.time, capture.classes.size () );
    else
      ImGui::TextDisabled ("empty");

    if (! capture.cause.empty ())
    {
      ImGui::SameLine ();
      ImGui::TextDisabled ("(%s)", capture.cause.c_str ());
    }

    ImGui::PopID ();
  }

  // Start on the frame something happens, so both runs line up
  {
    static int   which    = 0;
    static int   kind     = trigger_kind_e::script;
    static char  text [64] = { };
    static int   stop     = 0;        // 0 = no stop event, else trigger_kind_e
    static char  stop_text [64] = { };
    static float duration = 20.0f;

    ImGui::SetNextItemWidth (60.0f);
    ImGui::Combo ("##TriggerCapture", &which, "A\0B\0");
    ImGui::SameLine ();
    ImGui::TextUnformatted ("on");
    ImGui::SameLine ();
    ImGui::SetNextItemWidth (90.0f);
    ImGui::Combo ("##TriggerKind", &kind, "now\0script\0signal\0spawn\0loaded\0");
    ImGui::SameLine ();
    ImGui::SetNextItemWidth (180.0f);
    ImGui::BeginDisabled (kind == trigger_kind_e::now || kind == trigger_kind_e::loaded);
    ImGui::InputTextWithHint ("##TriggerText", "name contains", text, sizeof (text));
    ImGui::EndDisabled ();
    ImGui::SameLine ();
    ImGui::TextUnformatted ("until");
    ImGui::SameLine ();
    ImGui::SetNextItemWidth (90.0f);
    ImGui::Combo ("##TriggerStop", &stop, "-\0script\0signal\0spawn\0loaded\0");
    ImGui::SameLine ();
    ImGui::SetNextItemWidth (180.0f);
    ImGui::BeginDisabled (stop == 0 || stop == trigger_kind_e::loaded);
    ImGui::InputTextWithHint ("##TriggerStopText", "name contains", stop_text, sizeof (stop_text));
    ImGui::EndDisabled ();
    ImGui::SameLine ();
    ImGui::TextUnformatted ("max");
    ImGui::SameLine ();
    ImGui::SetNextItemWidth (90.0f);
    ImGui::InputFloat ("s##TriggerFor", &duration, 0.0f, 0.0f, "%.1f");
    duration = std::max (0.0f, duration);
    ImGui::SameLine ();

    if (ImGui::Button (kind == trigger_kind_e::now ? "Start" : "Arm"))
      ArmCapture (which, kind, text, duration, stop == 0 ? -1 : stop, stop_text);

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("Starts the capture on the frame a script handler starts, a signal is sent, an entity spawns "
                         "or loading ends (name: part of the script / signal / entity name or class).  Stops on the "
                         "'until' event, or after the given seconds at most (0 = no limit), or by hand.\n"
                         "Console: FAR.Debug capture A on loaded until script <name> for 600");

    if (tracker.trigger.capture >= 0)
    {
      ImGui::SameLine ();

      if (ImGui::Button ("Disarm"))
        tracker.trigger.capture = -1;

      ImGui::TextColored (ImVec4 (1.0f, 0.8f, 0.3f, 1.0f), "Armed: %s", TriggerText ().c_str ());
    }
  }

  const auto rows = CompareCaptures ();

  if (rows.empty ())
  {
    ImGui::TextDisabled ("Record both captures to compare them.");
    return;
  }

  if (ImGui::Button ("Dump Comparison to Log"))
    DumpCompare ();

  ImGui::SameLine ();
  ImGui::Text ("%zu rows, %zu differ by more than 25%%", rows.size (),
                 static_cast <size_t> (std::count_if (rows.begin (), rows.end (), [](const auto& r) { return r.flag; })));

  constexpr ImGuiTableFlags table_flags =
    ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg     | ImGuiTableFlags_ScrollY |
    ImGuiTableFlags_ScrollX | ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_SizingFixedFit;

  if (! ImGui::BeginTable ("##FAR_Compare", 5, table_flags))
    return;

  ImGui::TableSetupScrollFreeze (0, 1);
  ImGui::TableSetupColumn ("Class");
  ImGui::TableSetupColumn ("Measure");
  ImGui::TableSetupColumn ("A");
  ImGui::TableSetupColumn ("B");
  ImGui::TableSetupColumn ("B / A");
  ImGui::TableHeadersRow ();

  ImGuiListClipper clipper;
  clipper.Begin (static_cast <int> (rows.size ()));

  while (clipper.Step ())
  {
    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
    {
      const auto& row = rows [i];

      ImGui::TableNextRow ();
      ImGui::TableNextColumn (); ImGui::TextUnformatted (row.type.c_str ());
      ImGui::TableNextColumn (); ImGui::TextUnformatted (row.metric.c_str ());
      ImGui::TableNextColumn (); ImGui::Text ("%.3f", row.a);
      ImGui::TableNextColumn (); ImGui::Text ("%.3f", row.b);
      ImGui::TableNextColumn ();

      if (row.flag)
        ImGui::TextColored (ImVec4 (1.0f, 0.45f, 0.3f, 1.0f), "x%.2f", row.ratio);
      else
        ImGui::Text ("x%.2f", row.ratio);
    }
  }

  ImGui::EndTable ();
}

std::string WriteWatchStatus (void);
void        StopWriteWatch   (const char* why);

// Chapter jump: starts any Chapter Select entry on the fly, the way the title menu's Chapter
//   Select does.  The entries are ChapterData.cha ("SCH": entries at +[+8], 0x50 bytes each,
//   count u16 at +10), read through [exe+11EABC8] (Steam build).  An entry:
//     +0 index, +1 chapter (1-17), +2 section, +3 part, +4 route token (0 A, 1 B, 2 the character's,
//     3 C), +8 playable characters (bit 0 2B, 1 9S, 2 A2), +C phase (i16), +E start point.
//   The menu's confirm handler (exe+95d210; this = the menu, [this+28] its layout) takes the
//     selected entry from the layout (0x54-byte copies at +3518, count +3520, index +6020 plus
//     scroll +602C, character tab +6040), sets the PL/ and Route/ tokens, resets some state and
//     calls exe+9c6340 (phase, start point, index + 1), which rebuilds the save state for the
//     chapter and asks for the phase change.  FAR calls that handler with a stand-in menu and
//     layout holding the one entry, on the game's frame thread (the time step, exe+14bff0).
constexpr const char* chapter_table_pattern   = // the entry lookup (exe+7dd310)
  "48 8B 15 ?? ?? ?? ?? 0F B7 42 10 3B C8 7C 03 33 C0 C3 48 63 C1 48 8D 0C 80 8B 42 08 48 C1 E1 04";
constexpr const char* chapter_confirm_pattern =
  "40 55 57 41 56 48 8B EC 48 83 EC 30 48 C7 45 F0 FE FF FF FF 48 89 5C 24 58 48 89 74 24 60 48 8B F1 83 79 68 00 0F 85 ?? ?? ?? ?? 48 8B 49 28 33 FF 48 39 B9 20 35 00 00";
constexpr const char* time_step_pattern       =
  "F3 0F 10 91 B0 00 00 00 F3 0F 10 41 68 F3 0F 11 41 70 F3 0F 59 D0 0F 28 CA F3 0F 59 49 6C";

constexpr size_t chapter_entry_size = 0x50;
constexpr const char* chapter_characters [3] = { "2B", "9S", "A2" };

using ChapterConfirm_pfn = void (__fastcall *)(void* menu);
using TimeStep_pfn       = void (__fastcall *)(void* time);

struct chapters_s
{
  uint8_t**            table     = nullptr; // [table] = ChapterData.cha
  ChapterConfirm_pfn   confirm   = nullptr;
  bool                 hooked    = false;   // time step hook installed
  std::atomic <int>    pending   { -1 };    // entry to start on the next frame
  std::atomic <int>    tab       { 0 };     // its character tab (0 or 1)
  std::atomic <int>    started   { -1 };    // the last one started
  std::atomic <bool>   failed    { false }; // the handler raised an exception
} chapters;

TimeStep_pfn TimeStep_Original = nullptr;

// The game's time steps so far: none while a window it waits for (a tutorial) holds the world
std::atomic <uint64_t> time_steps { 0 };

struct chapter_info_s
{
  int         index      = -1;
  int         chapter    = 0,
              section    = 0,
              part       = 0,
              token      = 0;
  uint32_t    characters = 0;
  int         phase      = 0;
  std::string label;
};

int
ChapterCount (void)
{
  const uint8_t* table = chapters.table != nullptr ? *chapters.table : nullptr;

  uint16_t count = 0;

  if (table == nullptr || ! SafeRead (reinterpret_cast <uintptr_t> (table) + 0x10, &count, sizeof (count)))
    return 0;

  return count;
}

bool
ReadChapter (int index, chapter_info_s& info)
{
  const uint8_t* table = chapters.table != nullptr ? *chapters.table : nullptr;

  if (table == nullptr || index < 0 || index >= ChapterCount ())
    return false;

  uint32_t first = 0;
  uint8_t  entry [chapter_entry_size] = { };

  if (! SafeRead (reinterpret_cast <uintptr_t> (table) + 8, &first, sizeof (first)) ||
      ! SafeRead (reinterpret_cast <uintptr_t> (table) + first + index * chapter_entry_size, entry, sizeof (entry)))
    return false;

  int16_t phase = 0;
  memcpy (&phase,           entry + 0x0C, sizeof (phase));
  memcpy (&info.characters, entry + 0x08, sizeof (info.characters));

  info.index   = index;
  info.chapter = entry [1];
  info.section = entry [2];
  info.part    = entry [3];
  info.token   = static_cast <int8_t> (entry [4]);
  info.phase   = phase;
  info.label.assign (reinterpret_cast <const char *> (entry + 0x0E),
                     strnlen (reinterpret_cast <const char *> (entry + 0x0E), chapter_entry_size - 0x0E));

  return true;
}

// The character tabs of an entry, as the game lists them (exe+8a2f80): the first two of
//   2B, 9S, A2 that it allows.  Route 17 chapters 9 and 11 force 9S and A2.
std::vector <int>
ChapterCharacters (const chapter_info_s& info)
{
  if (info.chapter == 17 && info.section == 9)  return { 1 };
  if (info.chapter == 17 && info.section == 11) return { 2 };

  std::vector <int> list;

  for (int c = 0; c < 3 && list.size () < 2; ++c)
    if (info.characters & (1u << c))
      list.push_back (c);

  return list;
}

std::string
ChapterName (const chapter_info_s& info)
{
  std::string chars;

  for (int c : ChapterCharacters (info))
    chars += std::string (chars.empty () ? "" : "/") + chapter_characters [c];

  const std::string section = info.part != 0 ? std::format ("{}.{}", info.section, info.part)
                                             : std::format ("{}",    info.section);

  return std::format ("{:2}: chapter {:2}-{:<4} phase {:03X}  {}  [{}]",
                        info.index, info.chapter, section, info.phase, info.label, chars);
}

// Queues an entry; character -1 = the first one it allows.  Returns an error, or nothing.
std::string
RequestChapter (int index, int character)
{
  if (chapters.confirm == nullptr || chapters.table == nullptr || ! chapters.hooked)
    return "Chapter jump is not available in this build (pattern not found)";

  chapter_info_s info;

  if (! ReadChapter (index, info))
    return std::format ("No chapter {} (the game has {})", index, ChapterCount ());

  const std::vector <int> list = ChapterCharacters (info);

  int tab = 0;

  if (character >= 0)
  {
    auto it = std::find (list.begin (), list.end (), character);

    if (it == list.end ())
      return std::format ("Chapter {} cannot be played as {}", index, chapter_characters [character]);

    tab = static_cast <int> (it - list.begin ());
  }

  int expected = -1;

  chapters.tab = tab;

  if (! chapters.pending.compare_exchange_strong (expected, index))
    return "A chapter jump is already waiting for the next frame";

  SK_LOGi0 (L"Chapter jump requested: %hs as %hs", ChapterName (info).c_str (),
              list.empty () ? "?" : chapter_characters [list [tab]]);

  return { };
}

// On the game's frame thread: the stand-in menu and layout for the confirm handler
bool
StartChapter (int index, int tab)
{
  static uint8_t layout [0x6048];
  static uint8_t menu   [0x70];
  static uint8_t entry  [0x54];

  const uint8_t* table = *chapters.table;

  if (table == nullptr)
    return false;

  uint32_t first = 0;
  memcpy (&first, table + 8, sizeof (first));

  memset (layout, 0, sizeof (layout));
  memset (menu,   0, sizeof (menu));
  memset (entry,  0, sizeof (entry));
  memcpy (entry, table + first + index * chapter_entry_size, chapter_entry_size);

  const uintptr_t list  = reinterpret_cast <uintptr_t> (entry);
  const uint64_t  count = 1;
  const int32_t   pick  = tab;
  const uintptr_t owner = reinterpret_cast <uintptr_t> (layout);

  memcpy (layout + 0x3518, &list,  sizeof (list));
  memcpy (layout + 0x3520, &count, sizeof (count));
  memcpy (layout + 0x6040, &pick,  sizeof (pick));
  memcpy (menu   + 0x28,   &owner, sizeof (owner));

  __try
  {
    chapters.confirm (menu);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return false;
  }

  return true;
}

// The Start Menu's "Debug Room" (exe+9B4380, shown when the game's flag 5 is set) keeps the save's
//   route and character tokens and asks for phase 0xFA0 at "START" ({1, 0x78, 0}). FAR makes the
//   same request on the frame thread: FAR.Debug debugroom.
constexpr const char* debug_room_pattern =
  "48 C7 45 EF 78 00 00 00 48 C7 45 E7 01 00 00 00 48 89 5D F7 4C 8D 4D E7 4C 8D 05 ?? ?? ?? ?? "
  "BA A0 0F 00 00 48 8D 0D ?? ?? ?? ?? E8";

using PhaseRequest_pfn = void (__fastcall *)(void* mgr, uint32_t phase, const char* label, void* params);

struct debug_room_s
{
  bool               searched = false;
  PhaseRequest_pfn   request  = nullptr;
  void*              mgr      = nullptr;
  const char*        label    = nullptr;
  std::atomic <bool> pending  = false;

  // debugroom <1-3>: a save slot copied into the live save image first (the frame thread)
  std::mutex             lock;
  std::vector <uint8_t>  slot_data;
  int                    slot     = -1;

  // ... or the scene runner's save, before its next phase starts (SK_FAR_DebugTools_QueueSaveImage)
  std::atomic <bool>     image_pending = false;
  bool                   go_on         = false; // ... with the place it was saved at
} debug_room;

// Every sub-phase (start point) of the phases that have data in the retail game, from the
//   game's own lists: core/coreph.dat :: PhaseInfo.bxm names them all (85 phases, most of them
//     the developers' test phases without data), and each phase's ph*/p*.dat :: p*_sub.bxm
//       has the ones it can start at. The debug build's Phase Jump menu (dbPhaseJump) read the
//         same lists. A request keeps the save's route and character tokens, like the Debug Room.
struct phase_entry_s
{
  uint16_t    phase;
  const char* label;   // Sub-phase name, passed to the game as is (case matters)
  const char* room;
  bool        restart; // Restart point (the game can continue from it)
  bool        unused;  // The developers' comment says it is unused
};

constexpr phase_entry_s phase_entries [] =
{
#include "phases.inl"
};

std::atomic <int> phase_pending = -1; // Index into phase_entries, for the next frame

// SlotData_#.dat is the live save image byte for byte (header included): the image starts 0x30570
//   before inventory slot 0 (exe+145C2C4 in the Steam 2026 exe; slot 0 at exe+148C834), 0x399CC
//     bytes. Checked against the save files: the phase at file +0x395F0 is the one the load path
//       reads at exe+14958B4, and the item list starts at file +0x30570.
//   The playable character and route are not taken from the image but from the hap tokens
//     (exe+FC2680) the game loads from the save's text block ("PL/A2", "Route/C"): FAR sets the
//       two the same way the Chapter Select confirm (exe+95D210) does.
constexpr size_t save_file_size  = 0x399CC;
constexpr size_t save_items_base = 0x30570;

uint8_t* LiveSaveImage (void);

// The game's save folder (with the trailing separator) from its own path function, which the
//   save file code calls before formatting "%sSlotData_%d.dat" (Steam builds; exe+7A5B40 in
//     Steam 2026). Documents\My Games\NieR_Automata\ when the function is not found.
using SavePath_pfn = BOOL (__fastcall *)(char* buf, int size);

bool
CallSavePath (SavePath_pfn path, char* buf)
{
  __try
  {
    return path (buf, 0x104) && buf [0] != '\0';
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return false;
  }
}

std::wstring
SaveFolder (void)
{
  static SavePath_pfn path     = nullptr;
  static bool         searched = false;

  if (! searched)
  {
    searched = true;

    if (uint8_t* site = SK_FAR_Input_FindPattern ("Save folder",
          "BA 04 01 00 00 48 8D 4C 24 30 E8 ?? ?? ?? ?? 85 C0 74 ?? 8B 47 38"); site != nullptr)
      path = reinterpret_cast <SavePath_pfn> (site + 15 + *reinterpret_cast <int32_t *> (site + 11));
  }

  char buf [MAX_PATH + 4] = { };

  if (path != nullptr && CallSavePath (path, buf))
  {
    std::wstring folder = SK_UTF8ToWideChar (buf);
    folder.resize (wcslen (folder.c_str ()));   // the conversion can leave NUL padding
    return folder;
  }

  return SK_GetDocumentsDir () + LR"(\My Games\NieR_Automata\)";
}

// One token-setting block of the Chapter Select confirm (3 alike, PL/9S, PL/2B, PL/A2):
//   mov edx,len | lea rcx,[str] | call hash | mov r9d,len | lea r8,[str] | mov edx,eax |
//   lea rcx,[pool] | call intern | mov [rbp+20h],rax | lea rdx,[rbp+20h] | lea rcx,[store] |
//   call set | nop | lea rcx,[rbp+20h] | call release
struct hap_tokens_s
{
  using Hash_pfn    = uint32_t (__fastcall *)(const char* s, int len);
  using Intern_pfn  = void*    (__fastcall *)(void* pool, uint32_t hash, const char* s, int len);
  using Set_pfn     = void     (__fastcall *)(void* store, void** token);
  using Release_pfn = void     (__fastcall *)(void** token);

  bool        searched = false;
  Hash_pfn    hash     = nullptr;
  Intern_pfn  intern   = nullptr;
  Set_pfn     set      = nullptr;
  Release_pfn release  = nullptr;
  void*       pool     = nullptr;
  void*       store    = nullptr;
} hap_tokens;

bool
FindHapTokens (void)
{
  if (! hap_tokens.searched)
  {
    hap_tokens.searched = true;

    // The PL/A2 block (followed by cmp ebx,2 | cmove ebx,edi), unique in every 2021+ exe
    uint8_t* at = SK_FAR_Input_FindPattern ("Hap token set",
      "BA 05 00 00 00 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 41 B9 05 00 00 00 4C 8D 05 ?? ?? ?? ?? "
      "8B D0 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 89 45 20 48 8D 55 20 48 8D 0D ?? ?? ?? ?? "
      "E8 ?? ?? ?? ?? 90 48 8D 4D 20 E8 ?? ?? ?? ?? 90 83 FB 02 0F 44 DF");

    if (at != nullptr)
    {
      auto     rel = [at](int disp, int next) { return at + next + *reinterpret_cast <int32_t *> (at + disp); };

      hap_tokens.hash    = reinterpret_cast <hap_tokens_s::Hash_pfn>    (rel (13, 17));
      hap_tokens.pool    =                                                rel (35, 39);
      hap_tokens.intern  = reinterpret_cast <hap_tokens_s::Intern_pfn>  (rel (40, 44));
      hap_tokens.store   =                                                rel (55, 59);
      hap_tokens.set     = reinterpret_cast <hap_tokens_s::Set_pfn>     (rel (60, 64));
      hap_tokens.release = reinterpret_cast <hap_tokens_s::Release_pfn> (rel (70, 74));
    }
  }

  return hap_tokens.set != nullptr;
}

bool
SetHapToken (const char* name)
{
  if (! FindHapTokens ())
    return false;

  const int len = static_cast <int> (strlen (name));

  __try
  {
    void* token = hap_tokens.intern (hap_tokens.pool, hap_tokens.hash (name, len), name, len);
    hap_tokens.set     (hap_tokens.store, &token);
    hap_tokens.release (&token);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return false;
  }

  return true;
}

// The tokens the game has: a list sorted by hash, of 20h-byte entries with the token at +10h and its
//   hash at token+20h; the list is at store+98h and its length at +A0h, as the set function reads them
//     (lea rcx,[rbx+90h] | call find | mov rcx,[rbx+0A0h] | shl rcx,5 | add rcx,[rbx+98h], at +28h in
//       every 2021+ exe).  Not read when the set function is not that one.
bool
HapTokenListKnown (void)
{
  static const bool known = []
  {
    if (! FindHapTokens ())
      return false;

    static constexpr uint8_t find  [] = { 0x48, 0x8D, 0x8B, 0x90, 0x00, 0x00, 0x00 };
    static constexpr uint8_t count [] = { 0x48, 0x8B, 0x8B, 0xA0, 0x00, 0x00, 0x00 };
    static constexpr uint8_t list  [] = { 0x48, 0x03, 0x8B, 0x98, 0x00, 0x00, 0x00 };

    const auto* set = reinterpret_cast <const uint8_t *> (hap_tokens.set);

    return memcmp (set + 0x28, find,  sizeof (find))  == 0 &&
           memcmp (set + 0x34, count, sizeof (count)) == 0 &&
           memcmp (set + 0x3F, list,  sizeof (list))  == 0;
  } ();

  return known;
}

// 1 if the game has a token with one of the hashes, 0 if it has none, -1 if the list could not be read
int
FindHapTokenHash (const uint32_t* hashes, size_t count)
{
  __try
  {
    const auto*   store   = static_cast <const uint8_t *> (hap_tokens.store);
    const auto*   entries = *reinterpret_cast <const uint8_t * const *> (store + 0x98);
    const int64_t size    = *reinterpret_cast <const int64_t *>         (store + 0xA0);

    for (int64_t i = 0; i < size; ++i)
    {
      const auto* token = *reinterpret_cast <const uint8_t * const *> (entries + i * 0x20 + 0x10);

      if (token == nullptr)
        continue;

      const uint32_t hash = *reinterpret_cast <const uint32_t *> (token + 0x20);

      for (size_t h = 0; h < count; ++h)
        if (hash == hashes [h])
          return 1;
    }
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return -1;
  }

  return 0;
}

// FAR.Debug token <name>: a script state (q031/CLR ...) set on the frame thread, as the scripts set them
struct hap_token_queue_s
{
  std::mutex                lock;
  std::vector <std::string> names;
} hap_token_queue;

std::string
HapTokenCommand (const std::string& name)
{
  if (name.empty ())
    return "token <name>  (sets one of the scripts' states, such as q031/CLR; token <name>? asks for it)";

  if (name.back () == '?')
  {
    const std::string asked = name.substr (0, name.size () - 1);
    const int         has   = SK_FAR_DebugTools_HasToken (asked.c_str ());

    return asked + (has == 1 ? " is set" : has == 0 ? " is not set" : ": cannot be told");
  }

  std::scoped_lock lock (hap_token_queue.lock);

  hap_token_queue.names.push_back (name);

  return "Set with the next frame: " + name;
}

void
SetQueuedHapTokens (void)
{
  std::vector <std::string> names;
  {
    std::scoped_lock lock (hap_token_queue.lock);
    names.swap (hap_token_queue.names);
  }

  for (const auto& name : names)
    SK_LOGi0 (L"Script state %hs: %ws", name.c_str (), SetHapToken (name.c_str ()) ? L"set" : L"could not be set");
}

bool
CallHapTokenHash (const char* name, uint32_t& hash)
{
  __try
  {
    hash = hap_tokens.hash (name, static_cast <int> (strlen (name)));
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return false;
  }

  return true;
}

// 1 if the game has one of the tokens, 0 if it has none of them, -1 if that cannot be told
int
HasHapToken (std::initializer_list <const char*> names)
{
  if (! HapTokenListKnown ())
    return -1;

  uint32_t hashes [8] = { };
  size_t   count      = 0;

  for (const char* name : names)
    if (count == std::size (hashes) || ! CallHapTokenHash (name, hashes [count++]))
      return -1;

  return FindHapTokenHash (hashes, count);
}

// "\n PL/A2\n" in the save's text block (a save file, or the text alone) -> "PL/A2"
template <class Text>
std::string
SaveToken (const Text& data, const char* prefix)
{
  const std::string key = std::string ("\n ") + prefix;
  const auto        end = data.begin () + std::min (data.size (), static_cast <size_t> (0x7C + 0x30000));
  const auto        at  = std::search (data.begin (), end, key.begin (), key.end ());

  if (at == end)
    return { };

  std::string token;

  for (auto c = at + 2; c != end && *c != '\n' && token.size () < 32; ++c)
    token += static_cast <char> (*c);

  return token;
}

void
LoadSlotIntoImage (void)
{
  std::scoped_lock lock (debug_room.lock);

  if (debug_room.slot_data.empty ())
    return;

  if (uint8_t* image = LiveSaveImage (); image != nullptr)
  {
    const uint8_t* data = debug_room.slot_data.data ();
    const size_t   size = debug_room.slot_data.size ();

    // Where the save goes on from: its phase ("160_A_Ruined_City_2B" at +395F4h), room (+39614h), the
    //   player's place (+3963Ch) and facing.  With it in the image the game puts the player there
    //     whatever phase starts next (the scene runner's runs all began in the City Ruins), and it
    //       stays after that.  So the scene runner's copy leaves it empty, as in a game where no save
    //         was loaded: only the player (level, chips, weapons) and the rest come from the save
    constexpr size_t go_on_from = 0x395E0, go_on_end = 0x39680;

    if (debug_room.slot < 0 && ! debug_room.go_on && size > go_on_end)
    {
      memcpy (image,              data,             go_on_from);
      memset (image + go_on_from, 0,                go_on_end - go_on_from);
      memcpy (image + go_on_end,  data + go_on_end, size - go_on_end);
    }

    else
      memcpy (image, data, size);

    const std::string pl    = SaveToken (debug_room.slot_data, "PL/");
    const std::string route = SaveToken (debug_room.slot_data, "Route/");

    const bool pl_ok    = ! pl.empty    () && SetHapToken (pl.c_str    ());
    const bool route_ok = ! route.empty () && SetHapToken (route.c_str ());

    // (The scene runner's has no slot number; it copies it before each run)
    if (debug_room.slot >= 0)
      SK_LOGi0 (L"Save slot %d copied into the live save image @ %p; tokens %hs (%hs), %hs (%hs)",
                debug_room.slot + 1, image, pl.c_str (), pl_ok ? "set" : "not set",
                                            route.c_str (), route_ok ? "set" : "not set");
    else
      SK_LOGi0 (L"The scene runner's save copied into the live save image @ %p (the player's level, chips and weapons)", image);
  }

  debug_room.slot_data.clear ();
}

void
StartDebugRoom (void)
{
  LoadSlotIntoImage ();

  uint64_t params [3] = { 1, 0x78, 0 };

  __try
  {
    debug_room.request (debug_room.mgr, 0xFA0, debug_room.label, params);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    SK_LOGi0 (L"Debug Room request failed (exception)");
    return;
  }

  SK_LOGi0 (L"Debug Room requested (phase FA0 START)");
}

// A phase started before the game loaded a save or a chapter from its menu (the title screen of a game
//   just started) has no character and no route, and every part of a level kept for a route is left
//     out (see world_memory_s).  FAR then takes the missing one(s) from the newest save, as the scene
//       runner does; what the game has stays as it is.
void
FillMissingPlayTokens (void)
{
  const int pl    = HasHapToken ({ "PL/2B", "PL/9S", "PL/A2" });
  const int route = HasHapToken ({ "Route/A", "Route/B", "Route/C", "Route/D" });

  if (pl < 0 || route < 0)
    SK_LOGi0 (L"Phase start: the game's character and route tokens could not be read; left as they are");

  if (pl != 0 && route != 0)
    return;

  std::filesystem::path           newest;
  std::filesystem::file_time_type time { };
  std::error_code                 ec;

  for ( std::filesystem::directory_iterator it (SaveFolder (), ec), end ; (! ec) && it != end ; it.increment (ec) )
  {
    std::error_code e2;
    const auto      t = std::filesystem::last_write_time (it->path (), e2);

    if ((! e2) && it->path ().filename ().wstring ().starts_with (L"SlotData_") && it->path ().extension () == L".dat" &&
         (newest.empty () || t > time))
    {
      newest = it->path ();
      time   = t;
    }
  }

  std::vector <uint8_t> data;

  if (FILE* f = newest.empty () ? nullptr : _wfopen (newest.c_str (), L"rb"); f != nullptr)
  {
    data.resize (save_file_size);
    data.resize (fread (data.data (), 1, data.size (), f));
    fclose (f);
  }

  const std::string from = newest.empty () ? std::string ("no save") : SK_WideCharToUTF8 (newest.filename ().wstring ());

  for (const auto& [missing, prefix] : { std::pair { pl == 0, "PL/" }, std::pair { route == 0, "Route/" } })
  {
    if (! missing)
      continue;

    const std::string token = SaveToken (data, prefix);
    const bool        set   = ! token.empty () && SetHapToken (token.c_str ());

    SK_LOGi0 (L"Phase start: the game had no %hs token; %hs from %hs: %hs", prefix,
              token.empty () ? "none" : token.c_str (), from.c_str (), set ? "set" : "not set");
  }
}

void
StartPhase (int index)
{
  const phase_entry_s& entry = phase_entries [index];

  FillMissingPlayTokens ();

  uint64_t params [3] = { 1, 0x78, 0 };

  __try
  {
    debug_room.request (debug_room.mgr, entry.phase, entry.label, params);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    SK_LOGi0 (L"Phase request failed (exception): p%03x %hs", entry.phase, entry.label);
    return;
  }

  SK_LOGi0 (L"Phase requested: p%03x %hs (room %hs)", entry.phase, entry.label, entry.room);
}

// What the world remembers: the doors opened, the scripts that are done, the story's flags, the quests.
//   A save has it as text ("version v0.0.2", "Scene", "Flags" ...), 7Ch into the save image.  Loading a
//     save forgets the opened doors, then empties the memory and fills it again from that text (and
//       writes it back into the image).  FAR does the same before a test starts a phase again: a jump
//         alone keeps what the last try did, and the factory's lift door, for one, is then created
//           open, with its invisible walls still up.  It has to be while another phase is loaded: the
//             scripts write their state into the memory as they go.
//   The text does not set the character and route being played (PL/2B, Route/A): the game sets them
//     as hap tokens when a save is loaded from its menu or a chapter is picked.  A game that never did
//       has neither, and every part of a level kept for a route is then left out (Eve's fight in the
//         City Ruins, 200_10 / 200_20, never moves on: 9S never starts hacking her).  FAR sets both
//           from the text, as the Debug Room's save slot does; the game replaces the old value of each.
//   The scripts' variables ("Flags" and "Values" in the text) are apart from it: the game puts them all back
//     to what they start as, then to the save's, as a save is loaded (exe+342cf0).  Without that they stayed
//       as the last try had left them: Pascal's three questions in 30_AB_Pascal_Village counted as asked,
//         and the story waits for the third.
//
//   So are the story's states ("SceneState"), which the game loads the same way (exe+342ba0).  Without that they
//     were what the scene itself sets after a start of the game: that A2's second part was done was lost, and
//       the story went back to her first one after 180_30_CD_2_Pod_Talk.
//
//   And the loading writes down what is set right now first, and adds to the save whatever the save does not have.
//     In the game nothing is set by then; here it was all of the scene the player just died in: "Wev_lock_AP" kept
//       the lift of the tower in the Amusement Park shut for good.  So the list is emptied before.
struct world_memory_s
{
  using Load_pfn   = bool (__fastcall *)(char* text);
  using Forget_pfn = void (__fastcall *)(void);
  using Values_pfn = void (__fastcall *)(void* memory);
  using States_pfn = void (__fastcall *)(void* store, void* memory);
  using Clear_pfn  = void (__fastcall *)(void* list);

  bool               searched = false;
  Load_pfn           load     = nullptr;
  Forget_pfn         forget   = nullptr;
  Values_pfn         values   = nullptr;
  States_pfn         states   = nullptr;
  Clear_pfn          clear    = nullptr;                   // (the list of the states, store + 90h)
  void*              memory   = nullptr;
  char*              text     = nullptr;

  std::mutex         lock;
  std::string        next;
  std::atomic <bool> pending  = false;
} world_memory;

constexpr size_t world_text_size = 0x30000;

bool
FindWorldMemory (void)
{
  if (! world_memory.searched)
  {
    world_memory.searched = true;

    auto rel = [](uint8_t* at, int disp, int next) { return at + next + *reinterpret_cast <int32_t *> (at + disp); };

    // The end of the save loading, and where the Load menu asks for it
    uint8_t* load = SK_FAR_Input_FindPattern ("World memory load",
      "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B 15 ?? ?? ?? ?? 44 8D 4E 01 4C 8D 05 ?? ?? ?? ?? 89 74 24 20 48 8D 0D ?? ?? ?? ?? E8");
    uint8_t* ask  = SK_FAR_Input_FindPattern ("Opened doors forgotten",
      "85 C0 74 ?? E8 ?? ?? ?? ?? 33 C0 C7 05 ?? ?? ?? ?? 04 00 00 00 89 05");

    if (load != nullptr && ask != nullptr)
    {
      world_memory.text   = reinterpret_cast <char *>                     (rel (load, 3, 7));
      world_memory.load   = reinterpret_cast <world_memory_s::Load_pfn>   (rel (load, 8, 12));
      world_memory.forget = reinterpret_cast <world_memory_s::Forget_pfn> (rel (ask,  5, 9));

      // (The memory itself: lea rsi, in the loading)
      uint8_t* values = SK_FAR_Input_FindPattern ("Script variables load",
        "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 40 48 89 74 24 50 48 8B F1 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? E8");
      uint8_t* inside = reinterpret_cast <uint8_t *> (world_memory.load) + 0x4E;

      if (values != nullptr && inside [0] == 0x48 && inside [1] == 0x8D && inside [2] == 0x35)
      {
        world_memory.memory = rel (inside, 3, 7);
        world_memory.values = reinterpret_cast <world_memory_s::Values_pfn> (values);
        world_memory.states = reinterpret_cast <world_memory_s::States_pfn> (SK_FAR_Input_FindPattern ("Story states load",
          "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 48 48 89 74 24 50 48 8B DA 48 8B F1 48 81 C1 90 00 00 00 E8 ?? ?? ?? ?? B2 01 48 8B CE E8"));

        if (world_memory.states != nullptr)
          world_memory.clear = reinterpret_cast <world_memory_s::Clear_pfn> (rel (reinterpret_cast <uint8_t *> (world_memory.states) + 0x26, 1, 5));
      }
    }
  }

  return world_memory.load != nullptr;
}

bool
CallWorldLoad (const char* text, size_t len)
{
  __try
  {
    world_memory.forget ();

    if (world_memory.clear != nullptr && FindHapTokens ())
      world_memory.clear (static_cast <uint8_t *> (hap_tokens.store) + 0x90);

    memcpy (world_memory.text,       text, len);
    memset (world_memory.text + len, 0,    world_text_size - len);

    const bool ok = world_memory.load (world_memory.text);

    if (ok && world_memory.states != nullptr && FindHapTokens ())
      world_memory.states (hap_tokens.store, world_memory.memory);

    if (ok && world_memory.values != nullptr)
      world_memory.values (world_memory.memory);

    return ok;
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return false;
  }
}

// On the frame thread
void
RefillWorld (void)
{
  std::scoped_lock lock (world_memory.lock);

  const bool ok = CallWorldLoad (world_memory.next.data (), world_memory.next.size ());

  const std::string pl    = SaveToken (world_memory.next, "PL/");
  const std::string route = SaveToken (world_memory.next, "Route/");

  const bool pl_ok    = ok && ! pl.empty    () && SetHapToken (pl.c_str    ());
  const bool route_ok = ok && ! route.empty () && SetHapToken (route.c_str ());

  SK_LOGi0 (L"World memory refilled from %zu characters of a save: %hs; tokens %hs (%hs), %hs (%hs); the story's states %hs, the scripts' variables %hs",
            world_memory.next.size (), ok ? "done" : "FAILED", pl.c_str (), pl_ok ? "set" : "not set",
                                                               route.c_str (), route_ok ? "set" : "not set",
                                                               ok && world_memory.states != nullptr ? "set anew" : "left as they were",
                                                               ok && world_memory.values != nullptr ? "set anew" : "left as they were");
}

// The phase request is taken from the Start Menu's Debug Room code
bool
FindPhaseRequest (void)
{
  if (! debug_room.searched)
  {
    debug_room.searched = true;

    uint8_t* site = SK_FAR_Input_FindPattern ("Debug Room start", debug_room_pattern);

    if (site != nullptr)
    {
      auto rel = [](uint8_t* at, int disp, int next) { return at + next + *reinterpret_cast <int32_t *> (at + disp); };

      debug_room.label   = reinterpret_cast <const char *>     (rel (site, 27, 31));
      debug_room.mgr     =                                      rel (site, 39, 43);
      debug_room.request = reinterpret_cast <PhaseRequest_pfn> (rel (site, 44, 48));
    }
  }

  return debug_room.request != nullptr && chapters.hooked;
}

std::string
RequestPhase (int index)
{
  if (! FindPhaseRequest ())
    return "The phase request was not found in this build";

  if (index < 0 || index >= static_cast <int> (std::size (phase_entries)))
    return std::format ("No phase entry {} (0-{})", index, std::size (phase_entries) - 1);

  phase_pending = index;

  return std::format ( "Phase p{:03x} {} (room {}) requested for the next frame",
                         phase_entries [index].phase, phase_entries [index].label, phase_entries [index].room );
}

const char*
PhaseLabel (int index)
{
  return index >= 0 && index < static_cast <int> (std::size (phase_entries)) ? phase_entries [index].label : nullptr;
}

std::string
DebugRoomCommand (const std::string& arg)
{
  if (! FindPhaseRequest ())
    return "The Debug Room start was not found in this build";

  std::string from;

  if (! arg.empty ())
  {
    const int slot = atoi (arg.c_str ());

    if (slot < 1 || slot > 3)
      return "debugroom [1-3]  (a save slot, as numbered in the game's Load menu)";

    if (LiveSaveImage () == nullptr)
      return "The live save image was not found in this build";

    const std::wstring file = SaveFolder () + std::format (L"SlotData_{}.dat", slot - 1);

    FILE* f = _wfopen (file.c_str (), L"rb");

    if (f == nullptr)
      return "Cannot open " + SK_WideCharToUTF8 (file);

    std::vector <uint8_t> data (save_file_size + 1);
    const size_t read = fread (data.data (), 1, data.size (), f);
    fclose (f);

    if (read != save_file_size)
      return std::format ("{}: {} bytes, expected {}", SK_WideCharToUTF8 (file), read, save_file_size);

    data.resize (save_file_size);

    std::scoped_lock lock (debug_room.lock);
    debug_room.slot_data = std::move (data);
    debug_room.slot      = slot - 1;

    from = " with save slot " + arg + " (" + SK_WideCharToUTF8 (file) + ")";
  }

  debug_room.pending = true;

  return std::format ("Debug Room requested (phase FA0 {}){} for the next frame", debug_room.label, from);
}

// Save data editor: the debug build's dbSaveData tool (2017-03-22 debug exe, Item module) did its
//   edits through the game's own item functions; FAR calls the same ones in the 2021+ code.
//
//   slot   exe+9CAAD0  item_slot_s* (int index): 0x1C8 inventory slots, 0-255 at save+0x30570
//                        (12 bytes: id, -1, count), 256-455 in a second table. nullptr past the end.
//   add    exe+7CA0B0  (void* unused, int id, int delta): finds or makes the item's slot in its
//                        category, as picking an item up does (exe+800748). The first argument is
//                        overwritten before use, the game passes the item manager exe+F56120.
//   money  the int32 just before slot 0 (exe+148C830 Steam 2026, exe+1510440 MS Store 2026;
//            10 references to it in each).
//
//   The live save image starts at exe+145C2C4 (Steam 2026): SlotData_#.dat as it will be written,
//     player name at +0x34. Changes are made on the frame thread and saved by the game's next save.
//     Not in the 2017 builds (other code; the patterns are not found there).
constexpr const char* save_slot_pattern =
  "81 F9 C7 01 00 00 77 ?? 81 F9 00 01 00 00 7D ?? 48 63 C1 48 8D 15 ?? ?? ?? ?? 48 8D 04 40 48 8D 80 ?? ?? ?? ?? 48 8D 04 82 C3";
constexpr const char* save_add_pattern =    // function + 0x28
  "45 8B F0 8B DA 83 FA FF 0F 84 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 4C 8D 2D ?? ?? ?? ?? 45 33 FF 83 F8 07";

struct item_slot_s
{
  int32_t id;     // -1: empty
  int32_t status;
  int32_t count;
};

using ItemSlot_pfn = item_slot_s* (__fastcall *)(int index);
using ItemAdd_pfn  = int64_t      (__fastcall *)(void* unused, int id, int delta);

constexpr int item_slot_count = 0x1C8;

struct save_edit_s
{
  bool          searched = false;
  ItemSlot_pfn  slot     = nullptr;
  ItemAdd_pfn   add      = nullptr;
  int32_t*      money    = nullptr;

  struct op_s { int id; int value; bool set; };

  std::mutex          lock;    // the queue below
  std::vector <op_s>  items;
  int64_t             money_set = -1;

  // UI
  int  ui_money = -1;
} save_edit;

bool
FindSaveEditor (void)
{
  if (save_edit.searched)
    return save_edit.slot != nullptr && save_edit.add != nullptr && chapters.hooked;

  save_edit.searched = true;

  uint8_t* slot = SK_FAR_Input_FindPattern ("Item slot",  save_slot_pattern);
  uint8_t* add  = SK_FAR_Input_FindPattern ("Item add",   save_add_pattern);

  if (slot == nullptr || add == nullptr)
    return false;

  add -= 0x28;

  if (memcmp (add, "\x48\x8B\xC4\x57", 4) != 0)
  {
    SK_LOGi0 (L"Item add @ %p does not start as expected; save editor off", add);
    return false;
  }

  save_edit.slot = reinterpret_cast <ItemSlot_pfn> (slot);
  save_edit.add  = reinterpret_cast <ItemAdd_pfn>  (add);

  __try
  {
    if (item_slot_s* first = save_edit.slot (0); first != nullptr)
      save_edit.money = reinterpret_cast <int32_t *> (first) - 1;
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    save_edit.slot = nullptr;
  }

  SK_LOGi0 (L"Save editor: item slot @ %p, item add @ %p, money @ %p", slot, add, save_edit.money);

  return save_edit.slot != nullptr && save_edit.money != nullptr && chapters.hooked;
}

uint8_t*
LiveSaveImage (void)
{
  if (! FindSaveEditor ())
    return nullptr;

  __try
  {
    if (auto* first = save_edit.slot (0); first != nullptr)
      return reinterpret_cast <uint8_t *> (first) - save_items_base;
  }

  __except (EXCEPTION_EXECUTE_HANDLER) { }

  return nullptr;
}

int
ItemCount (int id)
{
  int count = 0;

  for (int i = 0; i < item_slot_count; ++i)
  {
    const item_slot_s* s = save_edit.slot (i);

    if (s != nullptr && s->id == id)
      count += s->count;
  }

  return count;
}

bool
ApplySaveEdit (const save_edit_s::op_s* op, int64_t money)
{
  __try
  {
    if (money >= 0 && save_edit.money != nullptr)
      *save_edit.money = static_cast <int32_t> (money);

    if (op != nullptr)
    {
      const int delta = op->set ? op->value - ItemCount (op->id) : op->value;

      if (delta != 0)
        save_edit.add (nullptr, op->id, delta);

      SK_LOGi0 (L"Save editor: item %d %+d -> %d", op->id, delta, ItemCount (op->id));
    }
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    SK_LOGi0 (L"Save editor: exception while applying changes");
    return false;
  }

  return true;
}

// Frame thread
void
ApplySaveEdits (void)
{
  std::vector <save_edit_s::op_s> ops;
  int64_t                         money = -1;

  {
    std::scoped_lock lock (save_edit.lock);

    if (save_edit.items.empty () && save_edit.money_set < 0)
      return;

    ops.swap (save_edit.items);
    std::swap (money, save_edit.money_set);
  }

  if (money >= 0)
    ApplySaveEdit (nullptr, money);

  for (const auto& op : ops)
    ApplySaveEdit (&op, -1);
}

std::string
QueueItem (int id, int value, bool set)
{
  if (! FindSaveEditor ())
    return "The save editor's item functions were not found in this build";

  if (id < 0 || (set && value < 0))
    return "item ids and counts are >= 0";

  std::scoped_lock lock (save_edit.lock);
  save_edit.items.push_back ({ id, value, set });

  return set ? std::format ("Item {}: count set to {} on the next frame (now {})", id, value, ItemCount (id))
             : std::format ("Item {}: {:+} on the next frame (now {})",            id, value, ItemCount (id));
}

std::string
QueueMoney (int64_t value)
{
  if (! FindSaveEditor ())
    return "The save editor's item functions were not found in this build";

  if (value < 0 || value > 99999999)
    return "money: 0-99999999";

  std::scoped_lock lock (save_edit.lock);
  save_edit.money_set = value;

  return std::format ("Money set to {} on the next frame (now {})", value, *save_edit.money);
}

void        BuildItemCatalog (void);   // below
std::string ItemName         (int id);

std::string
ListItems (void)
{
  if (! FindSaveEditor ())
    return "The save editor's item functions were not found in this build";

  BuildItemCatalog ();

  std::string out = std::format ("Money {}\n", *save_edit.money);

  for (int i = 0; i < item_slot_count; ++i)
  {
    const item_slot_s* s = save_edit.slot (i);

    if (s != nullptr && s->id >= 0)
      out += std::format ("slot {:3}  id {:5}  count {:3}  {}\n", i, s->id, s->count, ItemName (s->id));
  }

  return out;
}

// Item catalogue and names
//
//   Inventory: item_slot_count slots of { id, status, count } in the live save image (see above).
//     Ids are sparse; the category comes from the id (exe+7EDE20): 0-999 items, 1000-1999
//     weapons, 2000s skills, 3000s chips, 4000-4015 capacity, 4016-5999 achievements, 7000s
//     pictures, 8000+ fish and 1000000+ archives.  Only items (0-999) use the slots.
//
//   Item manager exe+133B890 (Steam 2026): one table per category, sorted by id, binary-searched
//     by exe+7B9260; the name lookup exe+7E39E0 (mgr, id) picks the table by category and returns
//     entry +0x10.  Table: +8 entries, +0x10 count (int); entries 0x1A0 bytes, id at +0, internal
//     name (item_feed_S ...) inline at +0x10.  Category 0's table is at mgr+0x1B0 in every 2021+ build.
//
//   Display names: text label CORE_ITEM_NAME_%03d (items), CORE_WP_NAME_%04d (weapons; 1875 and 1876
//     use CORE_WP_NAME_00f0 / 00f1), CORE_FISH_%02d (8000 + n); label -> exe+7E9530.  The label's
//     hash is crc32 (lowercase label) & 0x7FFFFFFF (exe+14C5B0).  The texts are in banks of the
//     group "core": a static list of 0x58-byte slots { group record, bank, ... } (38 in Steam 2026,
//     exe+1420B50, about half loaded); the group record ("core", then "core_2") is in the exe's
//     data.  The item names are in one bank of 1728 texts.  Bank: +8 entries, +0x10 count; entries
//     0x28 bytes sorted by hash: +0 hash, +0x18 length (characters, with the NUL), +0x20 wchar_t*
//     text, in the game's language.
constexpr const char* item_mgr_pattern =      // mov esi,[..] | lea rcx,[mgr] | mov edx,edi | call name
  "8B 35 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? 8B D7 E8";
constexpr const char* item_name_pattern =     // exe+7E39E0: category switch, then entry + 0x10
  "48 89 5C 24 08 57 48 83 EC 20 8B FA 48 8B D9 E8 ?? ?? ?? ?? 83 F8 07 0F 87 ?? ?? ?? ?? "
  "48 8D 0D ?? ?? ?? ?? 48 98 44 8B 84 81 ?? ?? ?? ?? 4C 03 C1 41 FF E0 48 8D 93 ?? ?? ?? ?? "
  "44 8B C7 48 8B CB E8 ?? ?? ?? ?? 48 83 C0 10";

constexpr uint8_t core_text_record [] = {     // "core" record, then "core_2"'s id
  0x00, 0x00, 0x00, 0x00, 'c',  'o',  'r',  'e',  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 'c',  'o',  'r',  'e',  '_',  '2',  0x00 };

struct item_info_s
{
  int         id = 0;
  std::string internal;   // item_feed_S
  std::string name;       // Animal Bait (UTF-8), empty if the text was not found
};

struct item_catalog_s
{
  bool       searched  = false;
  uintptr_t  mgr       = 0;
  uint32_t   items_off = 0;      // category 0's table in the manager
  std::vector <uintptr_t> core_slots; // { group record*, bank* }: every data qword pointing to "core"

  std::vector <item_info_s>            items;
  std::unordered_map <int, size_t>     by_id;
  uintptr_t                            built_text = 0;  // text entries the names came from
  bool                                 built      = false;

  // UI
  char filter [64] = { };
  int  give        = 10;
} item_catalog;

uint32_t
LabelHash (const char* label)
{
  static uint32_t table [256] = { };

  if (table [1] == 0)
  {
    for (uint32_t i = 0; i < 256; ++i)
    {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k)
        c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      table [i] = c;
    }
  }

  uint32_t crc = 0xFFFFFFFFu;

  for (const char* p = label; *p != '\0'; ++p)
    crc = table [(crc ^ static_cast <uint8_t> (tolower (static_cast <uint8_t> (*p)))) & 0xFF] ^ (crc >> 8);

  return (crc ^ 0xFFFFFFFFu) & 0x7FFFFFFFu;
}

// The exe's image sections: [begin, end) of each, writable ones only if asked
template <typename Fn>
void
ForEachSection (bool writable_only, Fn fn)
{
  auto* base = reinterpret_cast <uint8_t *> (tracker.exe_base);
  auto* dos  = reinterpret_cast <IMAGE_DOS_HEADER *> (base);
  auto* nt   = reinterpret_cast <IMAGE_NT_HEADERS *> (base + dos->e_lfanew);

  IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION (nt);

  for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
  {
    if (writable_only && (sec->Characteristics & IMAGE_SCN_MEM_WRITE) == 0)
      continue;

    fn (base + sec->VirtualAddress, base + sec->VirtualAddress + sec->Misc.VirtualSize);
  }
}

bool
FindItemCatalog (void)
{
  auto& c = item_catalog;

  if (c.searched)
    return c.mgr != 0;

  c.searched = true;

  if (tracker.exe_base == 0)
    return false;

  uint8_t* mgr  = SK_FAR_Input_FindPattern ("Item manager",     item_mgr_pattern);
  uint8_t* name = SK_FAR_Input_FindPattern ("Item name lookup", item_name_pattern);

  if (mgr != nullptr && name != nullptr)
  {
    int32_t  disp = 0;
    uint32_t off  = 0;

    memcpy (&disp, mgr  + 9,    4);
    memcpy (&off,  name + 0x37, 4);

    if (off >= 0x100 && off < 0x1000)
    {
      c.mgr       = reinterpret_cast <uintptr_t> (mgr + 13 + disp);
      c.items_off = off;
    }
  }

  // The "core" text bank's slot: the one data qword that points to its name record
  uintptr_t record = 0;

  ForEachSection (false, [&](uint8_t* begin, uint8_t* end)
  {
    for (uint8_t* p = begin; record == 0 && p + sizeof (core_text_record) <= end; p += 4)
    {
      if (*p == 0 && memcmp (p, core_text_record, sizeof (core_text_record)) == 0)
        record = reinterpret_cast <uintptr_t> (p);
    }
  });

  if (record != 0)
  {
    ForEachSection (true, [&](uint8_t* begin, uint8_t* end)
    {
      for (uint8_t* p = begin; c.core_slots.size () < 256 && p + 16 <= end; p += 8)
      {
        if (*reinterpret_cast <uintptr_t *> (p) == record)
          c.core_slots.push_back (reinterpret_cast <uintptr_t> (p));
      }
    });
  }

  SK_LOGi0 ( L"Item catalogue: manager @ %p (items +%X), %zu text bank slots from %p",
               reinterpret_cast <void *> (c.mgr), c.items_off, c.core_slots.size (),
               reinterpret_cast <void *> (c.core_slots.empty () ? 0 : c.core_slots [0]) );

  return c.mgr != 0;
}

// A text bank's entries and count, if loaded
bool
TextBank (uintptr_t slot, uintptr_t& entries, uint64_t& count)
{
  uintptr_t bank = 0;

  return Read (slot + 8, bank)                   && bank != 0     &&
         Read (bank + 0x08, entries)             && entries != 0  &&
         Read (bank + 0x10, count)               && count > 0 && count < 200000;
}

// A text in the game's language, UTF-8; empty if not found
std::string
GameText (const char* label)
{
  const uint32_t hash = LabelHash (label);

  for (uintptr_t slot : item_catalog.core_slots)
  {
    uintptr_t entries = 0;
    uint64_t  count   = 0;

    if (! TextBank (slot, entries, count))
      continue;

    uint64_t lo = 0,
             hi = count;

    while (lo < hi)
    {
      const uint64_t  mid   = (lo + hi) / 2;
      const uintptr_t entry = entries + mid * 0x28;
      uint32_t        h     = 0;

      if (! Read (entry, h))
        break;

      if (h < hash) { lo = mid + 1; continue; }
      if (h > hash) { hi = mid;     continue; }

      uint64_t  len  = 0;
      uintptr_t text = 0;

      if ((! Read (entry + 0x18, len)) || (! Read (entry + 0x20, text)) || len == 0 || len > 4096)
        break;

      std::wstring wide (static_cast <size_t> (len), L'\0');

      if (! SafeRead (text, wide.data (), wide.size () * sizeof (wchar_t)))
        break;

      wide.resize (wcsnlen (wide.c_str (), wide.size ()));

      // One text can hold line breaks (descriptions); names do not
      std::string utf8 (wide.size () * 4, '\0');
      utf8.resize (WideCharToMultiByte (CP_UTF8, 0, wide.c_str (), static_cast <int> (wide.size ()),
                                        utf8.data (), static_cast <int> (utf8.size ()), nullptr, nullptr));
      return utf8;
    }
  }

  return { };
}

// Which banks are loaded (they come and go with the game's state): for rebuilding the names
uintptr_t
TextBanksKey (void)
{
  uintptr_t key = 0;

  for (uintptr_t slot : item_catalog.core_slots)
  {
    uintptr_t entries = 0;
    uint64_t  count   = 0;

    if (TextBank (slot, entries, count))
      key = key * 31 + entries + count;
  }

  return key;
}

std::string
ItemTextLabel (int id)
{
  if (id >= 0    && id < 1000) return std::format ("CORE_ITEM_NAME_{:03}", id);
  if (id == 1875)              return "CORE_WP_NAME_00f0";
  if (id == 1876)              return "CORE_WP_NAME_00f1";
  if (id >= 1000 && id < 2000) return std::format ("CORE_WP_NAME_{:04}", id);
  if (id >= 8000 && id < 9000) return std::format ("CORE_FISH_{:02}", id - 8000);
  return { };
}

// Category 0 (items) with names; again when the game's texts change (language, reload)
void
BuildItemCatalog (void)
{
  auto& c = item_catalog;

  if (! FindItemCatalog ())
    return;

  const uintptr_t text = TextBanksKey ();

  if (c.built && text == c.built_text)
    return;

  uintptr_t entries = 0;
  int32_t   count   = 0;

  if ((! Read (c.mgr + c.items_off + 0x08, entries)) ||
      (! Read (c.mgr + c.items_off + 0x10, count))   || entries == 0 || count <= 0 || count > 4096)
    return;

  c.items.clear ();
  c.by_id.clear ();

  for (int32_t i = 0; i < count; ++i)
  {
    const uintptr_t entry = entries + static_cast <uintptr_t> (i) * 0x1A0;

    item_info_s info;
    char        internal [48] = { };

    if ((! Read (entry, info.id)) || (! SafeRead (entry + 0x10, internal, sizeof (internal) - 1)))
      break;

    info.internal = internal;
    info.name     = GameText (ItemTextLabel (info.id).c_str ());

    c.by_id [info.id] = c.items.size ();
    c.items.push_back (std::move (info));
  }

  c.built      = ! c.items.empty ();
  c.built_text = text;
}

// "Animal Bait" (or the internal name, or "?")
std::string
ItemName (int id)
{
  auto& c = item_catalog;

  if (auto it = c.by_id.find (id); it != c.by_id.end ())
  {
    const auto& info = c.items [it->second];
    return ! info.name.empty () ? info.name : info.internal;
  }

  if (std::string name = GameText (ItemTextLabel (id).c_str ()); ! name.empty ())
    return name;

  return "?";
}

bool
ContainsNoCase (const std::string& text, const std::string& part)
{
  return std::search ( text.begin (), text.end (), part.begin (), part.end (),
                       [](char a, char b) { return tolower (static_cast <uint8_t> (a)) ==
                                                   tolower (static_cast <uint8_t> (b)); } ) != text.end ();
}

// save find <text>: items whose name, internal name or id contains the text
std::string
FindItems (const std::string& text)
{
  BuildItemCatalog ();

  if (item_catalog.items.empty ())
    return "The item tables were not found in this build";

  std::string out;
  int         shown = 0;

  for (const auto& info : item_catalog.items)
  {
    if (! text.empty () && ! ContainsNoCase (info.name, text) && ! ContainsNoCase (info.internal, text) &&
        std::to_string (info.id).find (text) == std::string::npos)
      continue;

    out += std::format ("id {:4}  {:30}  {:22}  have {}\n", info.id, info.name, info.internal,
                        save_edit.slot != nullptr ? ItemCount (info.id) : 0);
    shown++;
  }

  return shown > 0 ? out : "No item matches '" + text + "'";
}

void
DrawSaveData (void)
{
  if (! FindSaveEditor ())
  {
    ImGui::TextDisabled ("The save editor's item functions were not found in this build.");
    return;
  }

  BuildItemCatalog ();

  ImGui::TextDisabled ("Edits the live save data, as the debug build's Save Data tool did.");
  ImGui::TextDisabled ("The game writes it to the save file at its next save.");
  ImGui::Separator ();

  if (save_edit.ui_money < 0)
    save_edit.ui_money = *save_edit.money;

  ImGui::Text ("Money: %d", *save_edit.money);
  ImGui::SameLine ();
  ImGui::SetNextItemWidth (120.0f);
  ImGui::InputInt ("##Money", &save_edit.ui_money, 1000, 10000);
  ImGui::SameLine ();
  if (ImGui::Button ("Set##Money"))
    QueueMoney (std::clamp (save_edit.ui_money, 0, 99999999));

  ImGui::Separator ();

  // Inventory: what the slots hold
  int used = 0;

  for (int i = 0; i < item_slot_count; ++i)
    if (const item_slot_s* s = save_edit.slot (i); s != nullptr && s->id >= 0)
      used++;

  if (ImGui::CollapsingHeader (std::format ("Inventory ({} of {} slots)###FAR_Inventory", used, item_slot_count).c_str (),
                               ImGuiTreeNodeFlags_DefaultOpen))
  {
    if (ImGui::BeginTable ("##FAR_Items", 5, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                             ImGuiTableFlags_Resizable, ImVec2 (0.0f, ImGui::GetTextLineHeightWithSpacing () * 12.0f)))
    {
      ImGui::TableSetupScrollFreeze (0, 1);
      ImGui::TableSetupColumn ("Slot",  ImGuiTableColumnFlags_WidthFixed);
      ImGui::TableSetupColumn ("Id",    ImGuiTableColumnFlags_WidthFixed);
      ImGui::TableSetupColumn ("Item",  ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn ("Count", ImGuiTableColumnFlags_WidthFixed);
      ImGui::TableSetupColumn ("",      ImGuiTableColumnFlags_WidthFixed);
      ImGui::TableHeadersRow ();

      for (int i = 0; i < item_slot_count; ++i)
      {
        const item_slot_s* s = save_edit.slot (i);

        if (s == nullptr || s->id < 0)
          continue;

        ImGui::TableNextRow ();
        ImGui::TableNextColumn (); ImGui::Text ("%d", i);
        ImGui::TableNextColumn (); ImGui::Text ("%d", s->id);
        ImGui::TableNextColumn (); ImGui::TextUnformatted (ItemName (s->id).c_str ());
        ImGui::TableNextColumn (); ImGui::Text ("%d", s->count);
        ImGui::TableNextColumn ();

        ImGui::PushID (i);
        if (ImGui::SmallButton ("-"))      QueueItem (s->id, -1, false);
        ImGui::SameLine ();
        if (ImGui::SmallButton ("+"))      QueueItem (s->id,  1, false);
        ImGui::SameLine ();
        if (ImGui::SmallButton ("+10"))    QueueItem (s->id, 10, false);
        ImGui::SameLine ();
        if (ImGui::SmallButton ("Remove")) QueueItem (s->id,  0, true);
        ImGui::PopID ();
      }

      ImGui::EndTable ();
    }
  }

  // Catalogue: every item the game knows, to give any of them
  auto& c = item_catalog;

  if (ImGui::CollapsingHeader (std::format ("All items ({})###FAR_ItemCatalog", c.items.size ()).c_str (),
                               ImGuiTreeNodeFlags_DefaultOpen))
  {
    if (c.items.empty ())
    {
      ImGui::TextDisabled ("The item tables were not found in this build.");
      return;
    }

    ImGui::SetNextItemWidth (220.0f);
    ImGui::InputTextWithHint ("##FAR_ItemFilter", "Search: name, internal name or id", c.filter, sizeof (c.filter));
    ImGui::SameLine ();
    ImGui::SetNextItemWidth (100.0f);
    ImGui::InputInt ("Count to give", &c.give);
    c.give = std::clamp (c.give, -999, 999);

    if (ImGui::BeginTable ("##FAR_ItemCatalogTable", 5, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                                        ImGuiTableFlags_Resizable))
    {
      ImGui::TableSetupScrollFreeze (0, 1);
      ImGui::TableSetupColumn ("Id",       ImGuiTableColumnFlags_WidthFixed);
      ImGui::TableSetupColumn ("Item",     ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn ("Internal", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn ("Have",     ImGuiTableColumnFlags_WidthFixed);
      ImGui::TableSetupColumn ("",         ImGuiTableColumnFlags_WidthFixed);
      ImGui::TableHeadersRow ();

      const std::string filter = c.filter;

      for (const auto& info : c.items)
      {
        if (! filter.empty () && ! ContainsNoCase (info.name, filter) && ! ContainsNoCase (info.internal, filter) &&
            std::to_string (info.id).find (filter) == std::string::npos)
          continue;

        ImGui::TableNextRow ();
        ImGui::TableNextColumn (); ImGui::Text ("%d", info.id);
        ImGui::TableNextColumn (); ImGui::TextUnformatted (info.name.empty () ? "?" : info.name.c_str ());
        ImGui::TableNextColumn (); ImGui::TextDisabled ("%s", info.internal.c_str ());
        ImGui::TableNextColumn (); ImGui::Text ("%d", ItemCount (info.id));
        ImGui::TableNextColumn ();

        ImGui::PushID (info.id);
        if (ImGui::SmallButton ("Give"))
          QueueItem (info.id, c.give, false);
        ImGui::PopID ();
      }

      ImGui::EndTable ();
    }
  }
}

// The Debug Menu's second tool, "SIMPLE MODEL SETTING TOOLS (LIMIT 20)" (enemy spawner, exe+87D090),
//   is only kept in the list in the Debug Room (phase 0xFA0).  Three changes let it work anywhere:
//
//   filter  The item filter (exe+92ADC0) removes item 2 unless phase == 0xFA0: je -> jmp.
//   list    The list's up/down input (exe+8BB4B0) is skipped outside 0xFA0: jne -> nops.
//   base    "SET" places the enemy at the Debug Room's fixed point (-1132.9, -46.4, -456) plus a
//           random +-15 m; the base becomes the camera's look target (the player), the vec3 whose
//           Y the game already uses for "SET" (exe+1020BD0).  The spawn runs when the menu closes
//           (exe+82B190, FreeEnemy actors, 20 at most).
constexpr const char* spawner_filter_pattern =
  "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 5C 24 30 3D A0 0F 00 00 ?? 1C";
constexpr const char* spawner_list_pattern =
  "FF C9 3B 4F 38 7D 03 89 4F 38 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 3D A0 0F 00 00 ?? ?? ?? ?? ?? ?? 48 63";
constexpr const char* spawner_base_pattern =
  "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 F8 14 0F 8D ?? ?? ?? ?? F3 0F 10 1D ?? ?? ?? ?? 48 8D 4D B0 "
  "F3 0F 10 15 ?? ?? ?? ?? F3 0F 10 0D ?? ?? ?? ?? F3 44 0F 11 44 24 20 E8 ?? ?? ?? ?? 85 F6 75 0D F3 0F 10 05";

struct spawner_s
{
  bool               searched = false;
  bool               found    = false;
  bool               applied  = false;
  std::atomic <bool> want     = false;

  uint8_t*           filter   = nullptr;   // je (74) at +22
  uint8_t*           list     = nullptr;   // jne rel32 (0F 85) at +27
  uint8_t*           base     = nullptr;   // movss z/y/x displacements at +25/+37/+45

  uint8_t            list_orig [6] = { };
  int32_t            base_orig [3] = { };
  int32_t            base_new  [3] = { };
} spawner;

void
SpawnerWrite (void* dst, const void* src, size_t len)
{
  DWORD dwOld = 0;

  if (VirtualProtect (dst, len, PAGE_EXECUTE_READWRITE, &dwOld))
  {
    memcpy                (dst, src, len);
    VirtualProtect        (dst, len, dwOld, &dwOld);
    FlushInstructionCache (GetCurrentProcess (), dst, len);
  }
}

// Game thread (input update): the menu code never runs while these change
void
SpawnerApply (void)
{
  const bool on = spawner.want.load ();

  if (on == spawner.applied)
    return;

  static constexpr uint8_t nops [6] = { 0x66, 0x90, 0x66, 0x90, 0x66, 0x90 };

  const uint8_t je = on ? 0xEB : 0x74;

  SpawnerWrite (spawner.filter + 22, &je, 1);
  SpawnerWrite (spawner.list   + 27, on ? nops : spawner.list_orig, 6);

  static constexpr int disp_at [3] = { 25, 37, 45 };

  for (int i = 0; i < 3; ++i)
    SpawnerWrite (spawner.base + disp_at [i], on ? &spawner.base_new [i] : &spawner.base_orig [i], 4);

  spawner.applied = on;

  SK_LOGi0 (L"Debug Menu enemy spawner %ls", on ? L"unlocked" : L"restored");
}

std::string
SpawnerCommand (const std::string& arg)
{
  if (! spawner.searched)
  {
    spawner.searched = true;

    spawner.filter = SK_FAR_Input_FindPattern ("Debug Menu item filter", spawner_filter_pattern);
    spawner.list   = SK_FAR_Input_FindPattern ("Debug Menu list input",  spawner_list_pattern);
    spawner.base   = SK_FAR_Input_FindPattern ("Model tool spawn base",  spawner_base_pattern);

    if ( spawner.filter != nullptr && spawner.list != nullptr && spawner.base != nullptr &&
         spawner.filter [22] == 0x74 && spawner.list [27] == 0x0F && spawner.list [28] == 0x85 )
    {
      memcpy (spawner.list_orig, spawner.list + 27, 6);

      auto rel = [](uint8_t* at, int disp, int next) { return at + next + *reinterpret_cast <int32_t *> (at + disp); };

      // movss xmm3,[z] (+21, 8 bytes), xmm2,[y] (+33), xmm1,[x] (+41); the "SET" floor Y (+65)
      uint8_t* look_y = rel (spawner.base, 69, 73);
      uint8_t* look [3] = { look_y + 4, look_y, look_y - 4 };

      static constexpr int disp_at [3] = { 25, 37, 45 };

      spawner.found = true;

      for (int i = 0; i < 3; ++i)
      {
        memcpy (&spawner.base_orig [i], spawner.base + disp_at [i], 4);

        const intptr_t d = look [i] - (spawner.base + disp_at [i] + 4);

        if (d != static_cast <int32_t> (d))
          spawner.found = false;

        spawner.base_new [i] = static_cast <int32_t> (d);
      }
    }
  }

  if (! spawner.found)
    return "The Debug Menu's enemy spawner was not found in this build";

  bool on = ! spawner.want.load ();

  if      (arg == "on")  on = true;
  else if (arg == "off") on = false;

  spawner.want = on;

  if (! SK_FAR_Input_RunOnGameThread (SpawnerApply))
    return "The game's input update is not hooked";

  return on ? "Enemy spawner unlocked: Debug Menu > SIMPLE MODEL SETTING TOOLS, SET spawns near the player when the menu closes"
            : "Enemy spawner restored (Debug Room only)";
}

//////////////////////////////////////////////////////////////////////////////
// Enemy spawner without the Debug Menu (FAR.Debug spawn, the FAR Debug Enemies panel)
//
//  The model tool's SET (exe+8BA6F0, Steam 2026) does three things:
//    1. exe+7E02F0 (spawner exe+13E5E80) counts the records in use: SET only below 20 ("LIMIT 20").
//    2. exe+806BE0 (spawner, 0x20000 | ID, vec4* pos, float angle, int variant, int flag, int level)
//         fills a free 0xB0-byte record (+A0 object id, +F0 position, +104 angle, +120 variant,
//           +124 level, +12C flag) and sets spawner+E64. While +E64 is set the next call does nothing.
//    3. The spawn step (exe+82B190, spawner) loads the model (em*.dat), spawns a FreeEnemy actor
//         from the record and clears +E64; it also frees the records of enemies that are gone.  Only
//           the Debug Room runs it every frame: its phase system (made for phase 0xFA0 alone, from the
//             phase table at exe+F64C00) calls it from exe+856EF0.  The Debug Menu's model tool calls it
//               when the menu closes.  Everywhere else FAR calls it each frame while the spawner has
//                 something to do; without it a SET stays "loading" for good and blocks the next.
//  The tool's list is AcdbEnemySet.bxm (exe+26AE30 on the archive exe+1029F38): a root with one node
//    per enemy, each with child nodes ID (hex), MesId (hex; name text DBG_EM_%04x), setType (hex;
//      variant n is text DBG_SET_%05x with setType + n) and setFlag (decimal; bit n = variant n).
//        The tool refuses variant 1 for ID 0x42.
//  Every other enemy model the game has (em*.dat in the data\*.cpk tables of contents) can be
//    spawned the same way with variant 0: FAR lists them too, marked as not in the tool's list.
constexpr const char* enemy_list_pattern =   // xor r8d,r8d | lea rdx,["AcdbEnemySet.bxm"] | lea rcx,[archive] | call find ...
  "45 33 C0 48 8D 15 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 85 C0 74 ?? 48 8B D0 48 8B CB E8 "
  "?? ?? ?? ?? 90 48 8B C3 48 8B 5C 24 48";
constexpr const char* enemy_count_pattern =  // lea rcx,[spawner] | call count | cmp eax,14h | jge
  "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 F8 14 0F 8D";
constexpr const char* enemy_set_pattern =    // lea rcx,[spawner] | level, flag, variant to the stack | call set
  "48 8D 0D ?? ?? ?? ?? 8B 47 1C 89 44 24 30 8B 47 20 89 44 24 28 8B 47 18 89 44 24 20 E8";
constexpr const char* enemy_step_pattern =   // the spawn step's prologue (rbp = records + 0x120, r13 = + 0x140)
  "48 89 5C 24 18 48 89 6C 24 20 48 89 4C 24 08 56 57 41 54 41 55 41 57 48 83 EC 20 48 8B F1 4C 89 74 24 58 "
  "45 33 E4 48 8D A9 20 01 00 00 4C 8B F9 4C 8D A9 40 01 00 00";
//  Despawn: each record's actor handle is at +0x140 (spawner + 0x140 + i * 0xB0). The spawner's own
//    clear-all (exe+7D0FF0) gets the actor with exe+745F20 (&handle) and deletes it with exe+746690;
//      FAR does only that, and the per-frame job then frees the record and the model as it does
//        for an enemy that was killed.
constexpr const char* enemy_delete_pattern = // mov rcx,rbx | call actor | test rax,rax | je | mov rcx,rax | call delete
  "48 8B CB E8 ?? ?? ?? ?? 48 85 C0 74 08 48 8B C8 E8 ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? 48 89 7B 04";

using EnemyArchiveFind_pfn = const uint8_t* (__fastcall *)(void* archive, const char* name, void* unused);
using EnemyCount_pfn       = int            (__fastcall *)(void* spawner);
using EnemySet_pfn         = int            (__fastcall *)(void* spawner, uint32_t object, const float* pos, float angle,
                                                           int variant, int flag, int level);
using EnemyActor_pfn       = void*          (__fastcall *)(const void* handle);
using EnemyDelete_pfn      = void           (__fastcall *)(void* actor);
using EnemyRelease_pfn     = void           (__fastcall *)(void* loader, int object, int variant);
using EnemyStep_pfn        = void           (__fastcall *)(void* spawner);
using EnemyPhase_pfn       = int            (__fastcall *)(void* mgr);

// The spawn job's release of a record's model (exe+82B32A in the Steam 2026 hotfix):
//   lea rcx,[model loader] | call release | mov eax,1 | mov qword ptr [r15],-1 (the record's load slot)
constexpr const char* enemy_release_pattern =
  "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? B8 01 00 00 00 49 C7 07 FF FF FF FF";

constexpr int enemy_record_limit = 20;

struct enemy_variant_s
{
  int         n = 0;
  std::string name;   // DBG_SET_ text, empty if not found
};

struct enemy_entry_s
{
  int         id      = 0;      // em<id>
  int         mes     = 0;
  int         base    = 0;      // setType
  uint32_t    flags   = 0;      // setFlag
  bool        listed  = true;   // in AcdbEnemySet.bxm (false: a model file only)
  std::string name;
  std::vector <enemy_variant_s> variants;
};

struct enemy_request_s
{
  int   id      = 0;
  int   variant = 0;
  int   level   = 1;
  float dist    = 6.0f;
  float side    = 0.0f;   // metres to the right of the line ahead
};

struct enemy_spawn_s
{
  bool                 searched = false;
  bool                 found    = false;
  uint8_t*             spawner  = nullptr;
  EnemyCount_pfn       count    = nullptr;
  EnemySet_pfn         set      = nullptr;
  void*                archive  = nullptr;
  const char*          list_file= nullptr;
  EnemyArchiveFind_pfn find     = nullptr;
  EnemyActor_pfn       actor    = nullptr;
  EnemyDelete_pfn      remove   = nullptr;
  void*                loader   = nullptr;
  EnemyRelease_pfn     release  = nullptr;
  EnemyStep_pfn        step     = nullptr;  // The spawn step (FAR runs it outside the Debug Room)
  EnemyPhase_pfn       phase    = nullptr;  // The current phase (0xFA0: the Debug Room runs the step itself)
  void*                phase_mgr= nullptr;

  std::atomic <bool>   list_wanted = false;
  std::atomic <bool>   names_wanted = false; // the same, once the game has the list's file (the event timeline)
  std::atomic <bool>   despawn     = false;
  std::atomic <bool>   list_built  = false;

  std::mutex                     lock;     // list, queue, last
  std::vector <enemy_entry_s>    list;
  std::deque  <enemy_request_s>  queue;
  std::string                    last;
  int                            spawned  = 0;
  int                            in_use   = 0;
  int                            wait     = 0;  // frames the current SET has been loading
  bool                           busy     = false;

  // UI
  char  filter [64] = { };
  int   level       = 1;
  int   copies      = 1;
  float dist        = 6.0f;
  bool  show_models = true;
} enemy_spawn;

bool
FindEnemySpawner (void)
{
  auto& s = enemy_spawn;

  if (s.searched)
    return s.found;

  s.searched = true;

  uint8_t* list  = SK_FAR_Input_FindPattern ("Enemy list (AcdbEnemySet)", enemy_list_pattern);
  uint8_t* count = SK_FAR_Input_FindPattern ("Enemy spawner count",       enemy_count_pattern);
  uint8_t* set   = SK_FAR_Input_FindPattern ("Enemy spawner set",         enemy_set_pattern);
  uint8_t* del   = SK_FAR_Input_FindPattern ("Enemy spawner delete",      enemy_delete_pattern);
  uint8_t* rls   = SK_FAR_Input_FindPattern ("Enemy model release",       enemy_release_pattern);
  uint8_t* step  = SK_FAR_Input_FindPattern ("Enemy spawn step",          enemy_step_pattern);
  uint8_t* phase = SK_FAR_Input_FindPattern ("Current phase",             spawner_filter_pattern);

  if (list == nullptr || count == nullptr || set == nullptr)
    return false;

  auto rel = [](uint8_t* at, int disp_at, int next) -> uint8_t*
  {
    int32_t disp = 0;
    memcpy (&disp, at + disp_at, 4);
    return at + next + disp;
  };

  s.list_file = reinterpret_cast <const char *>       (rel (list,  6, 10));
  s.archive   =                                        rel (list, 13, 17);
  s.find      = reinterpret_cast <EnemyArchiveFind_pfn> (rel (list, 18, 22));
  s.spawner   =                                        rel (count, 3, 7);
  s.count     = reinterpret_cast <EnemyCount_pfn>       (rel (count, 8, 12));
  s.set       = reinterpret_cast <EnemySet_pfn>         (rel (set,  29, 33));

  if (del != nullptr)
  {
    s.actor  = reinterpret_cast <EnemyActor_pfn>  (rel (del,  4,  8));
    s.remove = reinterpret_cast <EnemyDelete_pfn> (rel (del, 17, 21));
  }

  if (rls != nullptr)
  {
    s.loader  =                                     rel (rls, 3, 7);
    s.release = reinterpret_cast <EnemyRelease_pfn> (rel (rls, 8, 12));
  }

  // lea rcx,[mgr] | call get | ... | cmp eax,0FA0h (the Debug Menu's item filter)
  if (step != nullptr && phase != nullptr)
  {
    s.step      = reinterpret_cast <EnemyStep_pfn>  (step);
    s.phase_mgr =                                     rel (phase, 3, 7);
    s.phase     = reinterpret_cast <EnemyPhase_pfn> (rel (phase, 8, 12));
  }

  char name [16] = { };

  s.found = rel (set, 3, 7) == s.spawner &&
            SafeRead (reinterpret_cast <uintptr_t> (s.list_file), name, 12) &&
            strncmp (name, "AcdbEnemySet", 12) == 0;

  SK_LOGi0 ( L"Enemy spawner: %hs (spawner %p, list %hs)%ls", s.found ? "found" : "patterns disagree",
               s.spawner, s.found ? s.list_file : "?",
               s.step != nullptr ? L"" : L"; spawn step not found: enemies spawn in the Debug Room only" );

  return s.found;
}

// BXM (big-endian): +8 node count, +0xA data count, +0xC string bytes; nodes { children, first child,
//   attributes, data } at +0x10, then data { name, value } string offsets (4 bytes each while the
//     strings are under 64 KB, else 8), then the strings
struct bxm_s
{
  const uint8_t* base    = nullptr;
  uint16_t       nodes   = 0;
  uint16_t       datas   = 0;
  uint32_t       strings = 0;

  static uint16_t be16 (const uint8_t* p) { return static_cast <uint16_t> (p [0] << 8 | p [1]); }
  static uint32_t be32 (const uint8_t* p) { return static_cast <uint32_t> (p [0] << 24 | p [1] << 16 | p [2] << 8 | p [3]); }

  bool open (const uint8_t* p)
  {
    if (p == nullptr || ! (memcmp (p, "BXM", 4) == 0 || memcmp (p, "XML", 4) == 0))
      return false;

    nodes   = be16 (p + 8);
    datas   = be16 (p + 0xA);
    strings = be32 (p + 0xC);

    if (strings >= 0xFFFF) // 8-byte data entries: not needed for this list
      return false;

    base = p;
    return true;
  }

  const uint8_t* node (int i) const { return base + 0x10 + i * 8; }
  int children (int i) const { return be16 (node (i));     }
  int first    (int i) const { return be16 (node (i) + 2); }
  int data     (int i) const { return be16 (node (i) + 6); }

  const char* text (int d, int which) const
  {
    if (d < 0 || d >= datas)
      return "";

    const uint8_t* entry = base + 0x10 + nodes * 8 + d * 4;
    const uint16_t off   = be16 (entry + which * 2);

    return off == 0xFFFF || off >= strings ? "" : reinterpret_cast <const char *> (base + 0x10 + nodes * 8 + datas * 4 + off);
  }

  const char* name  (int i) const { return text (data (i), 0); }
  const char* value (int i) const { return text (data (i), 1); }

  // A child node's value by name
  const char* child (int i, const char* what) const
  {
    for (int c = 0; c < children (i) && first (i) + c < nodes; ++c)
      if (strcmp (name (first (i) + c), what) == 0)
        return value (first (i) + c);

    return nullptr;
  }
};

const uint8_t*
EnemyListFile (void)
{
  __try
  {
    return enemy_spawn.find (enemy_spawn.archive, enemy_spawn.list_file, nullptr);
  }
  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return nullptr;
  }
}

// em<id>.dat in the tables of contents of data\*.cpk (CRI "TOC " chunk at 0x800, size at +8)
std::vector <int>
EnemyModelFiles (void)
{
  std::vector <int> ids;

  wchar_t exe [MAX_PATH] = { };
  GetModuleFileNameW (nullptr, exe, MAX_PATH);

  std::filesystem::path dir = std::filesystem::path (exe).parent_path () / L"data";
  std::error_code       ec;

  for (const auto& file : std::filesystem::directory_iterator (dir, ec))
  {
    if (file.path ().extension () != L".cpk")
      continue;

    FILE* f = _wfopen (file.path ().c_str (), L"rb");

    if (f == nullptr)
      continue;

    uint8_t  head [16] = { };
    uint64_t size      = 0;

    if (_fseeki64 (f, 0x800, SEEK_SET) == 0 && fread (head, 1, 16, f) == 16 && memcmp (head, "TOC ", 4) == 0)
    {
      memcpy (&size, head + 8, 8);

      if (size > 0 && size < 16 * 1024 * 1024)
      {
        std::vector <char> toc (static_cast <size_t> (size));

        if (fread (toc.data (), 1, toc.size (), f) == toc.size ())
        {
          // "em1000.dat": a name of its own (not part of a longer one)
          for (size_t i = 0; i + 10 <= toc.size (); ++i)
          {
            if (toc [i] != 'e' || toc [i + 1] != 'm' || memcmp (&toc [i + 6], ".dat", 4) != 0 ||
                (i > 0 && (isalnum (static_cast <uint8_t> (toc [i - 1])) || toc [i - 1] == '_')))
              continue;

            int id = 0;
            bool hex = true;

            for (int k = 2; k < 6 && hex; ++k)
            {
              const char ch = toc [i + k];
              hex = isdigit (static_cast <uint8_t> (ch)) || (ch >= 'a' && ch <= 'f');
              id  = id * 16 + (isdigit (static_cast <uint8_t> (ch)) ? ch - '0' : ch - 'a' + 10);
            }

            if (hex)
              ids.push_back (id);
          }
        }
      }
    }

    fclose (f);
  }

  std::sort (ids.begin (), ids.end ());
  ids.erase (std::unique (ids.begin (), ids.end ()), ids.end ());

  return ids;
}


// The Debug Menu's own texts (enemy and variant names): not in the "core" text banks but in the
//   UI part "dbg": ui\ui_dbg<suffix>.dat in data\*.cpk (CRILAYLA-compressed), file messdbg.mcd.
//     MCD: header { messages, count, symbols, count, glyphs, count, fonts, count, events, count };
//       event 0x28 { label hash, message index, char name [32] }; message 0x10 { paragraphs, count,
//         .. }; paragraph 0x14 { lines, count, .. }; line 0x18 { letters (file offset), 0, u16 count,
//           .. }; letters u16 pairs { symbol index, kerning }, 0x8001 = space (+ width), 0x8000 = end;
//             symbol 8 bytes { font, UTF-16 character, glyph }.
//   The suffix is the game's language: exe+86F440 (language id exe+F7314C): "" (Japanese), _us,
//     _gb, _de, _fr, _es, ... There is no _gb file: English uses _us.
constexpr const char* game_language_pattern =  // mov ecx,[language] | call suffix | lea r9,[rdi-50h] | mov [rsp+20h],rax
  "8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 4C 8D 4F B0 48 89 44 24 20";

using LanguageSuffix_pfn = const char* (__fastcall *)(int language);

const char*
CallLanguageSuffix (LanguageSuffix_pfn suffix, const int* language)
{
  __try
  {
    return suffix (*language);
  }
  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return nullptr;
  }
}

std::string
GameLanguageSuffix (void)
{
  uint8_t* at = SK_FAR_Input_FindPattern ("Game language suffix", game_language_pattern);

  if (at == nullptr)
    return "_us";

  int32_t d1 = 0, d2 = 0;
  memcpy (&d1, at + 2, 4);
  memcpy (&d2, at + 7, 4);

  const int* language = reinterpret_cast <const int *>       (at + 6  + d1);
  auto       suffix   = reinterpret_cast <LanguageSuffix_pfn> (at + 11 + d2);

  const char* s = CallLanguageSuffix (suffix, language);

  if (s == nullptr)
    return "_us";

  std::string out (s, strnlen (s, 4));

  return out == "_gb" ? "_us" : out;
}

// CRI @UTF table (big-endian): the rows' numbers and strings by column name
struct cri_value_s
{
  uint64_t    n = 0;
  std::string s;
};

using cri_row_t = std::unordered_map <std::string, cri_value_s>;

bool
ReadCriUtf (const uint8_t* b, size_t len, std::vector <cri_row_t>& rows)
{
  auto be16 = [](const uint8_t* p) { return static_cast <uint32_t> (p [0] << 8 | p [1]); };
  auto be32 = [](const uint8_t* p) { return static_cast <uint32_t> (p [0]) << 24 | static_cast <uint32_t> (p [1]) << 16 |
                                            static_cast <uint32_t> (p [2]) << 8  | p [3]; };

  if (len < 0x20 || memcmp (b, "@UTF", 4) != 0)
    return false;

  const uint32_t size = be32 (b + 4);

  if (size + 8 > len)
    return false;

  const uint8_t* t = b + 8;

  const uint32_t rows_at = be32 (t + 0), str_at = be32 (t + 4);
  const uint32_t cols    = be16 (t + 0x10), row_len = be16 (t + 0x12), count = be32 (t + 0x14);

  if (str_at >= size || rows_at >= size)
    return false;

  auto str = [&](uint32_t off) -> std::string
  {
    if (str_at + off >= size)
      return { };

    const char* s = reinterpret_cast <const char *> (t + str_at + off);
    return std::string (s, strnlen (s, size - str_at - off));
  };

  // A value: number or string, and the bytes it takes
  auto value = [&](const uint8_t* p, int type, cri_value_s& v) -> int
  {
    switch (type)
    {
      case 0: case 1: v.n = p [0];                                       return 1;
      case 2: case 3: v.n = be16 (p);                                    return 2;
      case 4: case 5: case 8: v.n = be32 (p);                            return 4;
      case 6: case 7: v.n = static_cast <uint64_t> (be32 (p)) << 32 | be32 (p + 4); return 8;
      case 0xA:       v.s = str (be32 (p));                              return 4;
      case 0xB:                                                          return 8;
      default:                                                           return -1;
    }
  };

  struct column_s { std::string name; int type; int storage; cri_value_s constant; };
  std::vector <column_s> columns;

  const uint8_t* p = t + 0x18;

  for (uint32_t i = 0; i < cols; ++i)
  {
    if (p + 5 > t + size)
      return false;

    column_s c;
    c.type    = p [0] & 0x0F;
    c.storage = p [0] & 0xF0;
    c.name    = str (be32 (p + 1));
    p += 5;

    if (c.storage == 0x30)
    {
      const int n = value (p, c.type, c.constant);
      if (n < 0) return false;
      p += n;
    }

    columns.push_back (std::move (c));
  }

  for (uint32_t r = 0; r < count; ++r)
  {
    const uint8_t* q = t + rows_at + static_cast <size_t> (r) * row_len;

    if (q + row_len > t + size)
      return false;

    cri_row_t row;

    for (const auto& c : columns)
    {
      cri_value_s v;

      if (c.storage == 0x50)
      {
        const int n = value (q, c.type, v);
        if (n < 0) return false;
        q += n;
      }
      else if (c.storage == 0x30)
        v = c.constant;

      row [c.name] = std::move (v);
    }

    rows.push_back (std::move (row));
  }

  return true;
}

// CRILAYLA: compressed backwards from the end, the first 0x100 bytes stored as is after the data
bool
DecompressCrilayla (const std::vector <uint8_t>& src, std::vector <uint8_t>& out)
{
  if (src.size () < 0x110 || memcmp (src.data (), "CRILAYLA", 8) != 0)
    return false;

  uint32_t size = 0, head = 0;
  memcpy (&size, &src [8],  4);
  memcpy (&head, &src [12], 4);

  if (size > 64 * 1024 * 1024 || 0x10ull + head + 0x100 > src.size ())
    return false;

  out.assign (0x100 + static_cast <size_t> (size), 0);
  memcpy (out.data (), &src [0x10 + head], 0x100);

  intptr_t in   = static_cast <intptr_t> (src.size ()) - 0x100 - 1;
  uint32_t pool = 0;
  int      left = 0;
  bool     bad  = false;

  auto bits = [&](int n) -> uint32_t
  {
    uint32_t v = 0;

    while (n > 0)
    {
      if (left == 0)
      {
        if (in < 0) { bad = true; return 0; }
        pool = src [static_cast <size_t> (in--)];
        left = 8;
      }

      const int take = std::min (left, n);
      v     = v << take | ((pool >> (left - take)) & ((1u << take) - 1));
      left -= take;
      n    -= take;
    }

    return v;
  };

  intptr_t       o   = 0x100 + static_cast <intptr_t> (size) - 1;
  const intptr_t end = 0x100;
  constexpr int  lens [] = { 2, 3, 5, 8 };

  while (o >= end && ! bad)
  {
    if (bits (1))
    {
      intptr_t back = o + 3 + bits (13);
      uint32_t n    = 3;
      bool     more = true;

      for (int l : lens)
      {
        const uint32_t v = bits (l);
        n += v;
        if (v != (1u << l) - 1) { more = false; break; }
      }

      while (more && ! bad)
      {
        const uint32_t v = bits (8);
        n += v;
        more = v == 255;
      }

      for (uint32_t i = 0; i < n && o >= end; ++i)
      {
        if (back >= static_cast <intptr_t> (out.size ())) { bad = true; break; }
        out [static_cast <size_t> (o--)] = out [static_cast <size_t> (back--)];
      }
    }
    else
      out [static_cast <size_t> (o--)] = static_cast <uint8_t> (bits (8));
  }

  return ! bad;
}

// A file from data\*.cpk (the last archive that has it: patches come later), decompressed
bool
ReadCpkFile (const char* dir, const char* name, std::vector <uint8_t>& out)
{
  wchar_t exe [MAX_PATH] = { };
  GetModuleFileNameW (nullptr, exe, MAX_PATH);

  std::vector <std::filesystem::path> cpks;
  std::error_code                     ec;

  for (const auto& file : std::filesystem::directory_iterator (std::filesystem::path (exe).parent_path () / L"data", ec))
    if (file.path ().extension () == L".cpk")
      cpks.push_back (file.path ());

  std::sort (cpks.begin (), cpks.end ());

  bool found = false;

  for (const auto& path : cpks)
  {
    FILE* f = _wfopen (path.c_str (), L"rb");

    if (f == nullptr)
      continue;

    std::vector <uint8_t>   head (0x800);
    std::vector <cri_row_t> rows;

    if (fread (head.data (), 1, head.size (), f) == head.size () &&
        memcmp (head.data (), "CPK ", 4) == 0 && ReadCriUtf (head.data () + 0x10, head.size () - 0x10, rows) && ! rows.empty ())
    {
      const uint64_t toc_at   = rows [0]["TocOffset"].n;
      const uint64_t toc_size = rows [0]["TocSize"].n;

      std::vector <uint8_t> toc (static_cast <size_t> (std::min <uint64_t> (toc_size, 16 * 1024 * 1024)));
      std::vector <cri_row_t> files;

      if (toc_at != 0 && ! toc.empty () && _fseeki64 (f, static_cast <int64_t> (toc_at), SEEK_SET) == 0 &&
          fread (toc.data (), 1, toc.size (), f) == toc.size () && memcmp (toc.data (), "TOC ", 4) == 0 &&
          ReadCriUtf (toc.data () + 0x10, toc.size () - 0x10, files))
      {
        for (auto& file : files)
        {
          if (file ["FileName"].s != name || file ["DirName"].s != dir)
            continue;

          const uint64_t at   = toc_at + file ["FileOffset"].n;
          const uint64_t size = file ["FileSize"].n;

          std::vector <uint8_t> data (static_cast <size_t> (std::min <uint64_t> (size, 64 * 1024 * 1024)));

          if (! data.empty () && _fseeki64 (f, static_cast <int64_t> (at), SEEK_SET) == 0 &&
              fread (data.data (), 1, data.size (), f) == data.size ())
          {
            if (memcmp (data.data (), "CRILAYLA", 8) == 0)
            {
              std::vector <uint8_t> plain;

              if (DecompressCrilayla (data, plain))
              {
                out   = std::move (plain);
                found = true;
              }
            }
            else
            {
              out   = std::move (data);
              found = true;
            }
          }
        }
      }
    }

    fclose (f);
  }

  return found;
}

// A file inside a DAT archive: { "DAT", count, offsets, extensions, names, sizes }, names { length, ... }
bool
DatFile (const std::vector <uint8_t>& dat, const char* name, std::vector <uint8_t>& out)
{
  if (dat.size () < 0x18 || memcmp (dat.data (), "DAT", 4) != 0)
    return false;

  uint32_t h [5] = { };
  memcpy (h, &dat [4], sizeof (h));

  const uint32_t count = h [0], offsets = h [1], name_at = h [3], sizes = h [4];
  uint32_t       name_len = 0;

  if (name_at + 4 > dat.size ())
    return false;

  memcpy (&name_len, &dat [name_at], 4);

  for (uint32_t i = 0; i < count && name_len > 0 && name_len < 256; ++i)
  {
    const size_t n_at = name_at + 4 + static_cast <size_t> (i) * name_len;

    if (n_at + name_len > dat.size () || offsets + i * 4 + 4 > dat.size () || sizes + i * 4 + 4 > dat.size ())
      return false;

    if (strncmp (reinterpret_cast <const char *> (&dat [n_at]), name, name_len) != 0)
      continue;

    uint32_t at = 0, size = 0;
    memcpy (&at,   &dat [offsets + i * 4], 4);
    memcpy (&size, &dat [sizes   + i * 4], 4);

    if (static_cast <size_t> (at) + size > dat.size ())
      return false;

    out.assign (dat.begin () + at, dat.begin () + at + size);
    return true;
  }

  return false;
}

// MCD: every event's text (label -> UTF-8)
void
ReadMcd (const std::vector <uint8_t>& d, std::unordered_map <std::string, std::string>& texts)
{
  auto u32 = [&](size_t at) -> uint32_t { uint32_t v = 0; if (at + 4 <= d.size ()) memcpy (&v, &d [at], 4); return v; };
  auto u16 = [&](size_t at) -> uint16_t { uint16_t v = 0; if (at + 2 <= d.size ()) memcpy (&v, &d [at], 2); return v; };

  if (d.size () < 0x28)
    return;

  const uint32_t msgs = u32 (0x00), msg_count = u32 (0x04), syms = u32 (0x08), sym_count = u32 (0x0C);
  const uint32_t evts = u32 (0x20), evt_count = u32 (0x24);

  auto text = [&](uint32_t index) -> std::string
  {
    std::string out;

    if (index >= msg_count)
      return out;

    const uint32_t paras = u32 (msgs + index * 16), para_count = u32 (msgs + index * 16 + 4);

    for (uint32_t p = 0; p < para_count && p < 64; ++p)
    {
      const uint32_t lines = u32 (paras + p * 0x14), line_count = u32 (paras + p * 0x14 + 4);

      for (uint32_t l = 0; l < line_count && l < 64; ++l)
      {
        const uint32_t letters = u32 (lines + l * 0x18), n = u32 (lines + l * 0x18 + 8);

        if (! out.empty ())
          out += ' ';

        for (uint32_t k = 0; k < n && k < 4096; )
        {
          const uint16_t c = u16 (letters + k * 2);

          if (c == 0x8000) break;
          if (c == 0x8001) { out += ' '; k += 2; continue; }
          if (c >  0x8000) { k += 1; continue; }

          const uint16_t ch = c < sym_count ? u16 (syms + c * 8 + 2) : '?';

          // UTF-16 code unit (BMP) to UTF-8
          if      (ch < 0x80)  out += static_cast <char> (ch);
          else if (ch < 0x800) { out += static_cast <char> (0xC0 | ch >> 6);  out += static_cast <char> (0x80 | (ch & 0x3F)); }
          else                 { out += static_cast <char> (0xE0 | ch >> 12); out += static_cast <char> (0x80 | (ch >> 6 & 0x3F));
                                 out += static_cast <char> (0x80 | (ch & 0x3F)); }
          k += 2;
        }
      }
    }

    return out;
  };

  for (uint32_t i = 0; i < evt_count; ++i)
  {
    const size_t at = evts + static_cast <size_t> (i) * 0x28;

    if (at + 0x28 > d.size ())
      break;

    const std::string label (reinterpret_cast <const char *> (&d [at + 8]), strnlen (reinterpret_cast <const char *> (&d [at + 8]), 32));

    texts [label] = text (u32 (at + 4));
  }
}

// The Debug Menu's texts in the game's language (English if that file is missing)
std::unordered_map <std::string, std::string>
LoadDebugMenuTexts (std::string& source)
{
  std::unordered_map <std::string, std::string> texts;

  const std::string suffix = GameLanguageSuffix ();

  for (const std::string& file : { "ui_dbg" + suffix + ".dat", std::string ("ui_dbg_us.dat") })
  {
    std::vector <uint8_t> dat, mcd;

    if (ReadCpkFile ("ui", file.c_str (), dat) && DatFile (dat, "messdbg.mcd", mcd))
    {
      ReadMcd (mcd, texts);
      source = file;
      break;
    }
  }

  return texts;
}

// Game thread: the tool's list, its texts, then the other model files
void
BuildEnemyList (void)
{
  auto& s = enemy_spawn;

  std::string text_file;
  const auto  texts = LoadDebugMenuTexts (text_file);

  // The Debug Menu's text, else the game's text banks
  auto name_of = [&](const std::string& label) -> std::string
  {
    if (auto it = texts.find (label); it != texts.end ())
      return it->second;

    return GameText (label.c_str ());
  };

  std::vector <enemy_entry_s> list;
  std::vector <uint8_t>       file;
  bxm_s                       bxm;

  // A copy of the file: its size from the header
  if (const uint8_t* p = EnemyListFile (); p != nullptr)
  {
    uint8_t head [16] = { };

    if (SafeRead (reinterpret_cast <uintptr_t> (p), head, sizeof (head)))
    {
      const size_t size = 0x10 + bxm_s::be16 (head + 8) * 8u + bxm_s::be16 (head + 0xA) * 4u + bxm_s::be32 (head + 0xC);

      file.resize (size);

      if (size > 0x10 && size < 4 * 1024 * 1024 && SafeRead (reinterpret_cast <uintptr_t> (p), file.data (), size))
        bxm.open (file.data ());
    }
  }

  if (bxm.base != nullptr)
  {
    FindItemCatalog (); // the "core" text banks, for GameText

    const int count = bxm.children (0);

    for (int i = 0; i < count; ++i)
    {
      const int node = bxm.first (0) + i;

      if (node >= bxm.nodes)
        break;

      const char* id    = bxm.child (node, "ID");
      const char* mes   = bxm.child (node, "MesId");
      const char* type  = bxm.child (node, "setType");
      const char* flag  = bxm.child (node, "setFlag");

      if (id == nullptr)
        continue;

      enemy_entry_s e;

      e.id    = static_cast <int>      (strtol (id, nullptr, 16));
      e.mes   = mes  != nullptr ? static_cast <int> (strtol (mes,  nullptr, 16)) : e.id;
      e.base  = type != nullptr ? static_cast <int> (strtol (type, nullptr, 16)) : 0;
      e.flags = flag != nullptr ? static_cast <uint32_t> (atoi (flag)) : 1;
      e.name  = name_of (std::format ("DBG_EM_{:04x}", e.mes));

      for (int n = 0; n < 32; ++n)
      {
        if ((e.flags & (1u << n)) == 0 || (e.id == 0x42 && n == 1))
          continue;

        e.variants.push_back ({ n, name_of (std::format ("DBG_SET_{:05x}", e.base + n)) });
      }

      if (e.variants.empty ())
        e.variants.push_back ({ 0, "" });

      list.push_back (std::move (e));
    }
  }

  const size_t listed = list.size ();

  for (int id : EnemyModelFiles ())
  {
    if (std::any_of (list.begin (), list.end (), [&](const auto& e) { return e.id == id; }))
      continue;

    enemy_entry_s e;

    e.id     = id;
    e.mes    = id;
    e.listed = false;
    e.name   = name_of (std::format ("DBG_EM_{:04x}", id)); // a few have one (em0065, em1000, em2000, ...)
    e.variants.push_back ({ 0, "" });

    list.push_back (std::move (e));
  }

  std::stable_sort (list.begin (), list.end (), [](const auto& a, const auto& b) { return a.id < b.id; });

  SK_LOGi0 ( L"Enemy list: %zu from %hs, %zu more model files; %zu Debug Menu texts from %hs", listed, s.list_file,
               list.size () - listed, texts.size (), text_file.empty () ? "nowhere (not found)" : text_file.c_str () );

  std::scoped_lock lock (s.lock);

  s.list = std::move (list);
  s.list_built = true;
}

int
EnemyCountInUse (void)
{
  __try
  {
    return enemy_spawn.count (enemy_spawn.spawner);
  }
  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return enemy_record_limit;
  }
}

bool
EnemySet (uint32_t object, const float* pos, float angle, int variant, int level)
{
  __try
  {
    enemy_spawn.set (enemy_spawn.spawner, object, pos, angle, variant, 0, level);
    return true;
  }
  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return false;
  }
}

// Game thread: delete the actors of all 20 records; returns how many
int
EnemyDespawnAll (void)
{
  auto& s = enemy_spawn;
  int   n = 0;

  if (s.actor == nullptr || s.remove == nullptr)
    return -1;

  for (int i = 0; i < enemy_record_limit; ++i)
  {
    __try
    {
      if (void* actor = s.actor (s.spawner + 0x140 + i * 0xB0); actor != nullptr)
      {
        s.remove (actor);
        n++;
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
  }

  return n;
}

// Game thread: give up on models the game can't spawn (some model files outside the tool's list). The spawn
//   job (exe+82B190) takes the record's load slot, then asks for the model; when that request fails, it never
//     asks again (the slot is taken) and the busy flag (spawner+E64) is only cleared on success, so every
//       later spawn waits too. Free the slot and the record and clear busy (verified live: em0116 stuck,
//         em0117 then spawned). A record whose load was asked but never finishes is released as the job does
//           when an actor is gone (exe+850FB0; untested). Returns how many.
//   Records: spawner + i * 0xB0 { +A0 object (-1 = free), +120 variant, +144 spawned, +148 load asked };
//     load slots: spawner + i * 8 { object, variant }.
int
EnemyCancelStuck (void)
{
  auto& s = enemy_spawn;
  int   n = 0;


  for (int i = 0; i < enemy_record_limit; ++i)
  {
    uint8_t* rec  = s.spawner + i * 0xB0;
    auto*    slot = reinterpret_cast <int *> (s.spawner + i * 8);

    __try
    {
      auto& object  = *reinterpret_cast <int *> (rec + 0xA0);
      auto& spawned = *reinterpret_cast <int *> (rec + 0x144);
      auto& asked   = *reinterpret_cast <int *> (rec + 0x148);

      if (object == -1 || spawned != 0)
        continue;

      if (asked == 0)
      {
        // A free slot: the job is still to come to it. Taken (by this model or, after a cancel, the one
        //   before: the record can be reused while the slot is not) with no load asked: the request failed
        if (slot [0] == -1)
          continue;
      }

      else
      {
        if (s.release == nullptr || s.loader == nullptr)
          continue;

        if (slot [0] != -1)
          s.release (s.loader, slot [0], slot [1]);
      }

      slot [0] = slot [1] = -1;
      object   = -1;
      asked    = 0;
      n++;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
  }

  if (n > 0)
    *reinterpret_cast <volatile int *> (s.spawner + 0xE64) = 0;

  return n;
}

// Game thread, every frame: one SET at a time, the next once the game has spawned the last one
// Outside the Debug Room nothing runs the game's spawn step: FAR runs it while a SET is loading or
//   a record is in use (it also frees the records of enemies that are gone).  Game thread (time step).
void
EnemyRunStep (void)
{
  auto& s = enemy_spawn;

  if (s.step == nullptr || s.phase == nullptr)
    return;

  __try
  {
    if (s.phase (s.phase_mgr) == 0xFA0)
      return; // The Debug Room's own phase system runs it

    const bool loading = *reinterpret_cast <const volatile int *> (s.spawner + 0xE64) != 0;

    if (loading || s.count (s.spawner) > 0)
      s.step (s.spawner);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
  }
}

void
EnemySpawnFrame (void)
{
  auto& s = enemy_spawn;

  if (s.list_wanted.exchange (false))
    BuildEnemyList ();

  if (s.names_wanted && s.found && (s.list_built || EnemyListFile () != nullptr))
  {
    s.names_wanted = false;

    if (! s.list_built)
      BuildEnemyList ();
  }

  if (! s.found)
    return;

  if (s.despawn.exchange (false))
  {
    const int n = EnemyDespawnAll ();

    std::scoped_lock lock (s.lock);

    s.queue.clear ();
    s.last = n < 0 ? "despawn: not found in this build" : std::format ("despawned {} enemies", n);

    SK_LOGi0 (L"Enemy spawn: %hs", s.last.c_str ());
  }

  EnemyRunStep ();

  int busy = 0;
  Read (reinterpret_cast <uintptr_t> (s.spawner + 0xE64), busy);

  std::scoped_lock lock (s.lock);

  s.busy   = busy != 0;
  s.in_use = EnemyCountInUse ();

  if (s.busy)
  {
    s.wait++;
    return;
  }

  s.wait = 0;

  if (s.queue.empty ())
    return;

  auto* player = static_cast <uint8_t *> (SK_FAR_Game_Player ());
  float p [4]  = { };
  float yaw    = 0.0f;

  if (player == nullptr || ! SafeRead (reinterpret_cast <uintptr_t> (player) + 0x50, p, sizeof (p)) ||
                           ! Read     (reinterpret_cast <uintptr_t> (player) + 0x94, yaw))
    return; // no player yet (loading): try again next frame

  const enemy_request_s r = s.queue.front ();
  s.queue.pop_front ();

  if (s.in_use >= enemy_record_limit)
  {
    s.last = std::format ("em{:04x}: the spawner is full ({} of {}); the game frees a record when its enemy is gone",
                            r.id, s.in_use, enemy_record_limit);
    s.queue.clear ();
    return;
  }

  // Ahead of the player (heading +0x94: forward = sin, cos), facing the player
  const float fx = sinf (yaw), fz = cosf (yaw);

  const float pos [4] = { p [0] + fx * r.dist + fz * r.side, p [1] + 1.0f,
                          p [2] + fz * r.dist - fx * r.side, 1.0f };

  // Facing the player
  const float ox = pos [0] - p [0], oz = pos [2] - p [2];

  float face = (ox != 0.0f || oz != 0.0f) ? atan2f (-ox, -oz) : yaw + 3.14159265f;
  if (face > 3.14159265f) face -= 6.28318531f;

  const bool ok = EnemySet (0x20000u | static_cast <uint32_t> (r.id), pos, face, r.variant, r.level);

  if (ok)
    s.spawned++;

  s.last = std::format ("em{:04x} variant {} level {} at ({:.1f} {:.1f} {:.1f}){}", r.id, r.variant, r.level,
                          pos [0], pos [1], pos [2], ok ? "" : ": failed (exception)");

  SK_LOGi0 (L"Enemy spawn: %hs", s.last.c_str ());
}

const enemy_entry_s*
FindEnemyEntry (int id)   // s.lock held
{
  for (const auto& e : enemy_spawn.list)
    if (e.id == id)
      return &e;

  return nullptr;
}

} // namespace

// The enemy list, with their names: made on the game's thread, once the game has its file.  It reads the
//   game's archives: up to half a second if Windows has not read them lately.
void
SK_FAR_DebugTools_WantEnemyNames (void)
{
  if (FindEnemySpawner () && ! enemy_spawn.list_built)
    enemy_spawn.names_wanted = true;
}

// What the game's debug texts call a class (Em1100), "" before the enemy list is made
std::string
SK_FAR_DebugTools_EnemyName (const char* type)
{
  auto& s = enemy_spawn;

  if ((! s.list_built) || strncmp (type, "Em", 2) != 0)
    return { };

  std::scoped_lock lock (s.lock);

  const enemy_entry_s* e = FindEnemyEntry (static_cast <int> (strtol (type + 2, nullptr, 16)));

  return e != nullptr ? e->name : std::string ();
}

namespace
{

std::string
EnemyLabel (const enemy_entry_s& e)
{
  return std::format ("em{:04x}{}{}{}", e.id, e.name.empty () ? "" : " ", e.name, e.listed ? "" : " (model file, not in the tool's list)");
}

std::string
QueueEnemy (int id, int variant, int level, int copies, float dist)
{
  auto& s = enemy_spawn;

  std::scoped_lock lock (s.lock);

  const enemy_entry_s* e = FindEnemyEntry (id);

  if (e == nullptr)
    return std::format ("em{:04x} is not an enemy model of this game", id);

  if (std::none_of (e->variants.begin (), e->variants.end (), [&](const auto& v) { return v.n == variant; }))
    return std::format ("em{:04x} has no variant {}", id, variant);

  copies = std::clamp (copies, 1, enemy_record_limit);

  for (int i = 0; i < copies; ++i)
  {
    // Copies side by side, 2.5 m apart, centred on the line ahead
    const float side = (static_cast <float> (i) - static_cast <float> (copies - 1) * 0.5f) * 2.5f;

    s.queue.push_back ({ id, variant, std::clamp (level, 1, 99), dist, side });
  }

  return std::format ("Queued {} x {} variant {} level {}", copies, EnemyLabel (*e), variant, level);
}

// Copies in a ring around the player, facing her; copy i at levels [i / per_level % levels]
std::string
QueueEnemyRing (int id, int variant, const std::vector <int>& levels, int per_level, int copies, float radius)
{
  auto& s = enemy_spawn;

  std::scoped_lock lock (s.lock);

  const enemy_entry_s* e = FindEnemyEntry (id);

  if (e == nullptr)
    return std::format ("em{:04x} is not an enemy model of this game", id);

  if (std::none_of (e->variants.begin (), e->variants.end (), [&](const auto& v) { return v.n == variant; }))
    return std::format ("em{:04x} has no variant {}", id, variant);

  copies    = std::clamp (copies, 1, enemy_record_limit);
  per_level = std::max  (per_level, 1);

  for (int i = 0; i < copies; ++i)
  {
    const float a     = 6.28318531f * static_cast <float> (i) / static_cast <float> (copies);
    const int   level = levels.empty () ? 1 : levels [static_cast <size_t> (i / per_level) % levels.size ()];

    s.queue.push_back ({ id, variant, std::clamp (level, 1, 99), radius * cosf (a), radius * sinf (a) });
  }

  return std::format ("Queued {} x {} variant {} in a ring of {:.0f} m", copies, EnemyLabel (*e), variant, radius);
}

bool
EnemyListReady (std::string& why)
{
  if (! FindEnemySpawner ())
  {
    why = "The enemy spawner was not found in this build";
    return false;
  }

  if (! enemy_spawn.list_built)
  {
    enemy_spawn.list_wanted = true;
    why = "Reading the enemy list on the next frame (the game must be running); try again";
    return false;
  }

  return true;
}

// spawn list [text] | spawn <em id|text> [variant] [level] [count] [distance] | spawn status | spawn clear | spawn despawn
std::string
SpawnCommand (const std::vector <std::string>& words)
{
  auto& s = enemy_spawn;

  std::string why;

  if (! EnemyListReady (why))
    return why;

  const std::string what = words.empty () ? "status" : words [0];

  if (what == "status")
  {
    std::scoped_lock lock (s.lock);

    return std::format ("{} enemies ({} in the tool's list), {} of {} spawner records in use, {} queued, {}{} spawned; last: {}",
                          s.list.size (), std::count_if (s.list.begin (), s.list.end (), [](const auto& e) { return e.listed; }),
                          s.in_use, enemy_record_limit, s.queue.size (),
                          s.busy ? std::format ("loading for {} frames, ", s.wait) : "", s.spawned,
                          s.last.empty () ? "none" : s.last.c_str ());
  }

  if (what == "clear")
  {
    std::scoped_lock lock (s.lock);
    s.queue.clear ();
    return "Spawn queue cleared";
  }

  if (what == "despawn")
  {
    s.despawn = true;
    return "Despawning every enemy the spawner made, on the next frame (spawn status shows the count)";
  }

  if (what == "list")
  {
    const std::string filter = words.size () > 1 ? words [1] : "";

    std::scoped_lock lock (s.lock);
    std::string      out;

    for (const auto& e : s.list)
    {
      const std::string label = EnemyLabel (e);

      if (! filter.empty () && ! ContainsNoCase (label, filter))
        continue;

      out += label;

      for (const auto& v : e.variants)
        out += std::format (" | {}{}{}", v.n, v.name.empty () ? "" : " ", v.name);

      out += "\n";
    }

    return out.empty () ? "No enemy matches" : out;
  }

  // An id (em1000, 1000) or a part of a name
  std::string key = what;

  if (key.size () > 2 && (key [0] == 'e' || key [0] == 'E') && (key [1] == 'm' || key [1] == 'M'))
    key = key.substr (2);

  int id = -1;

  if (key.size () == 4 && key.find_first_not_of ("0123456789abcdefABCDEF") == std::string::npos)
    id = static_cast <int> (strtol (key.c_str (), nullptr, 16));
  else
  {
    std::scoped_lock lock (s.lock);

    for (const auto& e : s.list)
      if (ContainsNoCase (e.name, what)) { id = e.id; break; }
  }

  if (id < 0)
    return std::format ("No enemy '{}': spawn list [text] shows them", what);

  auto num = [&](size_t i, int def) { return words.size () > i ? atoi (words [i].c_str ()) : def; };

  const float dist = words.size () > 5 ? static_cast <float> (atof (words [5].c_str ())) : 6.0f;

  return QueueEnemy (id, num (1, 0), num (2, 1), num (3, 1), std::clamp (dist, 1.0f, 50.0f));
}

void
DrawEnemies (void)
{
  auto& s = enemy_spawn;

  std::string why;

  if (! EnemyListReady (why))
  {
    ImGui::TextDisabled ("%s", why.c_str ());
    return;
  }

  std::scoped_lock lock (s.lock);

  ImGui::TextDisabled ("Spawns as the Debug Menu's SIMPLE MODEL SETTING TOOLS do, in front of the player, facing them.");
  ImGui::Text ("Spawner: %d of %d records in use, %zu queued%s", s.in_use, enemy_record_limit, s.queue.size (),
                 s.busy ? ", loading" : "");
  ImGui::SameLine ();
  if (ImGui::SmallButton ("Despawn all"))
    s.despawn = true;
  if (! s.last.empty ())
    ImGui::TextDisabled ("Last: %s", s.last.c_str ());

  ImGui::SetNextItemWidth (200.0f);
  ImGui::InputTextWithHint ("##FAR_EnemyFilter", "Search: name or id", s.filter, sizeof (s.filter));
  ImGui::SameLine ();
  ImGui::SetNextItemWidth (90.0f);
  ImGui::InputInt ("Level", &s.level);
  s.level = std::clamp (s.level, 1, 99);
  ImGui::SameLine ();
  ImGui::SetNextItemWidth (90.0f);
  ImGui::InputInt ("Count", &s.copies);
  s.copies = std::clamp (s.copies, 1, enemy_record_limit);
  ImGui::SameLine ();
  ImGui::SetNextItemWidth (90.0f);
  ImGui::SliderFloat ("Distance", &s.dist, 2.0f, 30.0f, "%.0f m");
  ImGui::SameLine ();
  ImGui::Checkbox ("Model files", &s.show_models);
  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Also list the em*.dat models that are not in the tool's list (bosses, parts, test models). "
                       "They spawn without the setup their story scenes give them: some may not move or may crash the game.");

  if (ImGui::BeginTable ("##FAR_EnemyTable", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                                ImGuiTableFlags_Resizable))
  {
    ImGui::TableSetupScrollFreeze (0, 1);
    ImGui::TableSetupColumn ("Id",       ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn ("Enemy",    ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn ("Variants", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow ();

    const std::string filter = s.filter;

    for (const auto& e : s.list)
    {
      if (! e.listed && ! s.show_models)
        continue;

      const std::string id = std::format ("em{:04x}", e.id);

      if (! filter.empty () && ! ContainsNoCase (e.name, filter) && ! ContainsNoCase (id, filter))
        continue;

      ImGui::TableNextRow ();
      ImGui::TableNextColumn ();
      ImGui::TextUnformatted (id.c_str ());
      ImGui::TableNextColumn ();
      if (e.listed)
        ImGui::TextUnformatted (e.name.c_str ());
      else
        ImGui::TextDisabled ("(model file)");
      ImGui::TableNextColumn ();

      ImGui::PushID (e.id);
      for (size_t i = 0; i < e.variants.size (); ++i)
      {
        const auto& v = e.variants [i];

        if (i > 0)
          ImGui::SameLine ();

        ImGui::PushID (v.n);
        if (ImGui::SmallButton (v.name.empty () ? std::format ("{}", v.n).c_str () : std::format ("{}: {}", v.n, v.name).c_str ()))
        {
          for (int c = 0; c < s.copies; ++c)
            s.queue.push_back ({ e.id, v.n, s.level, s.dist,
                                 (static_cast <float> (c) - static_cast <float> (s.copies - 1) * 0.5f) * 2.5f });
        }
        ImGui::PopID ();
      }
      ImGui::PopID ();
    }

    ImGui::EndTable ();
  }
}

//////////////////////////////////////////////////////////////////////////////
// Test scripts (FAR.Debug test run <file>)
//
//  The debug build's dbTest::AutoPlay (2017-03-22 debug exe) played a phase from a BXM list of
//    points (Pos, Rot, SubPhase), each with actions: Move, Pad, Wait, WaitPlKey, Flag, WaitFlag,
//      PhaseJump, SubPhase, WaitSubPhase, Event, WaitMovie, FileRead, ActionLoop, and logged each
//        round to logs/unit_test/autoPlay. Retail has none of that code or data, so FAR reads a
//          text script instead, one command per line, run on a thread of its own:
//
//   # comment
//   wait <seconds> | wait frames <n> | wait phase <pXXX>
//   wait loaded (the next load finishes) | wait gameplay (not loading, no menu or pause)
//   wait event <script|signal|spawn|loaded> [<text>]          (any wait: ... timeout <seconds>;
//                                                                 events need tracking: track on)
//   hold <key> [<key> ...] for <seconds> | press <key> [<key> ...] | release   (the game's key arrays:
//                                                                 menus and the Debug Menu, not 2B)
//   pad <button> [<button> ...] [for <seconds>]                 (a b x y lb rb lt rt back start ls rs
//                                                                 up down left right; default 0.1 s)
//   stick <x> <y> [for <seconds>] | rstick <x> <y> [for <seconds>]  (-1..1, y up; kept without 'for')
//   moveto <x> <z> [<radius>] [timeout <seconds>]               (runs there with the left stick)
//   expect money|item <id>|phase|gameplay|loading <op> <value>  (op: == != < <= > >=)
//   expect near <x> <z> <radius> | log <text> | stop
//   record [<file>]          (ends the script and records the player's input; the lines before it
//                             become the recording's setup. Pause, Scroll Lock or "test record stop"
//                             saves it)
//   replay ... end <seconds> (a recording: plays its @ lines back by time, see below)
//   anything else is a FAR.Debug command (phase, chapter, save, screenshot, capture, key, ...)
//
//  Keys: a-z 0-9 space enter esc lmb rmb mmb, or the game's key index (ASCII, 145 Esc, 182-184 mouse).
//  Gameplay reads the keyboard through DirectInput, so the player is driven with a virtual gamepad:
//    XInput slot 0 through Special K's SK_XInput_VirtualPad, connected while a script runs.
//  The script file is looked up as given, then under <profile>\FAR Tests\ (.txt added if missing).
//
//  Input recording: what the game reads is captured where Special K hands it over: GetKeyboardState
//    (k: virtual keys held), DirectInput keyboards (d: scan codes), the DirectInput mouse (m: summed
//      counts x y z and buttons) and XInput slot 0 (p: buttons lt rt lx ly rx ry), each time it
//        changes, by seconds from the start; plus the player's position twice a second (pos).
//  A replay gives the game the recorded state for the current time, whatever the frame rate (mouse
//    counts as the change in the summed counts since the last read), replacing the real input,
//      and compares the position with each recorded one: <script>-replay-<time>.csv, and the
//        largest drift in the log.  The pad is only connected if the recording used it.
//////////////////////////////////////////////////////////////////////////////
using PhaseGet_pfn = int (__fastcall *)(void* mgr);

struct autoplay_s
{
  std::mutex              lock;          // the strings and lists below
  std::wstring            file;
  std::string             current;       // the line being run
  std::vector <std::string> log;         // results, newest last
  int                     line    = 0;
  int                     passed  = 0;
  int                     failed  = 0;

  std::atomic <bool>      running = false;
  std::atomic <bool>      stop    = false;
  std::atomic <uint64_t>  frames  = 0;   // game frames (time step calls)

  // Waiting on a FireTrigger event
  std::atomic <int>       wait_kind = -1;
  std::string             wait_text;
  std::atomic <bool>      wait_hit  = false;

  // Story phase, read on the frame thread while a script runs
  bool                    searched   = false;
  PhaseGet_pfn            phase_get  = nullptr;
  void*                   phase_mgr  = nullptr;
  std::atomic <int>       phase      = -1;

  const float*            camera     = nullptr; // camera position (x, y, z), its look target 16 bytes on

  // Virtual gamepad (XInput slot 0) while a script runs
  std::atomic <bool>      pad_on     = false;
  std::atomic <uint32_t>  buttons    = 0;       // XINPUT_GAMEPAD_*, LT 0x10000, RT 0x20000
  std::atomic <int32_t>   lx = 0, ly = 0, rx = 0, ry = 0;
} autoplay;

// One recorded input state (or position)
struct input_event_s
{
  double                 t    = 0.0;
  char                   kind = 0;     // k (virtual keys), d (DirectInput keys), m (mouse), p (pad), c (position)
  std::vector <uint8_t>  codes;        // k, d: the keys held
  double                 v [7] = { };  // m: x y z buttons | p: buttons lt rt lx ly rx ry | c: x y z
};

using input_clock = std::chrono::steady_clock;

double
InputSeconds (input_clock::time_point t0)
{
  return std::chrono::duration <double> (input_clock::now () - t0).count ();
}

struct recorder_s
{
  std::mutex                  lock;        // events, setup, path
  std::atomic <bool>          on       = false;
  std::atomic <bool>          stopping = false;
  std::wstring                path;
  std::vector <std::string>   setup;       // script lines before "record"
  std::vector <input_event_s> events;
  input_clock::time_point     t0;

  // Last states (each written by its own input thread)
  std::array <uint8_t, 256>   vk   = { }, dik = { };
  bool                        have_vk  = false, have_dik = false;
  double                      mouse [3] = { };
  uint32_t                    mbuttons = 0;
  XINPUT_GAMEPAD              pad      = { };
  bool                        have_pad = false;
  double                      next_pos = 0.0;

  float                       start [3] = { };
  bool                        have_start = false;

  std::atomic <uint64_t>      polls [4] = { };  // GetKeyboardState, DirectInput keyboard, mouse, XInput
} recorder;

struct replay_s
{
  std::atomic <bool>          on      = false;
  std::vector <input_event_s> events;            // unchanged while on
  input_clock::time_point     t0;
  bool                        use_pad = false;
  size_t                      scan [4] = { };    // per source (k d m p), owned by its input thread
  ptrdiff_t                   last [4] = { -1, -1, -1, -1 };
  double                      given [3] = { };   // mouse counts handed out so far
  std::atomic <uint64_t>      polls [4] = { };

  // What the replay currently holds, for FAR's own key reads (SK_FAR_DebugTools_ReplayKeyHeld)
  volatile uint8_t            dik [256] = { };
  volatile uint32_t           mouse_buttons = 0;

  // One row per frame while on: <script>-frames-<time>.csv
  struct frame_s
  {
    double   t;
    float    step;
    float    pos [3], cam [3], look [3];
    uint32_t state, sub;
  };

  SRWLOCK                     frames_lock = SRWLOCK_INIT;
  std::vector <frame_s>       frames;
} replay;

bool
ReplayActive (void)
{
  return replay.on.load ();
}

// Virtual key -> DirectInput scan code(s) (0 = none)
void
VKeyToDIK (int vKey, uint8_t (&dik) [2])
{
  dik [0] = dik [1] = 0;

  switch (vKey)
  {
    case VK_SHIFT:    dik [0] = 0x2A; dik [1] = 0x36; return;
    case VK_LSHIFT:   dik [0] = 0x2A;                 return;
    case VK_RSHIFT:   dik [0] = 0x36;                 return;
    case VK_CONTROL:  dik [0] = 0x1D; dik [1] = 0x9D; return;
    case VK_LCONTROL: dik [0] = 0x1D;                 return;
    case VK_RCONTROL: dik [0] = 0x9D;                 return;
    case VK_MENU:     dik [0] = 0x38; dik [1] = 0xB8; return;
    case VK_LMENU:    dik [0] = 0x38;                 return;
    case VK_RMENU:    dik [0] = 0xB8;                 return;
  }

  const UINT sc = MapVirtualKeyW (static_cast <UINT> (vKey), MAPVK_VK_TO_VSC);

  // Keys whose scan codes are extended (E0 prefix): DIK = scan code | 80h
  static constexpr int extended [] = { VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN, VK_INSERT, VK_DELETE, VK_HOME, VK_END,
                                       VK_PRIOR, VK_NEXT, VK_DIVIDE, VK_LWIN, VK_RWIN, VK_APPS, VK_NUMLOCK };

  const bool ext = std::find (std::begin (extended), std::end (extended), vKey) != std::end (extended);

  dik [0] = static_cast <uint8_t> ((sc & 0x7F) | (ext ? 0x80 : 0x00));
}

bool
ReplayKeyHeld (int vKey)
{
  switch (vKey)
  {
    case VK_LBUTTON:  return (replay.mouse_buttons & 0x01) != 0;
    case VK_RBUTTON:  return (replay.mouse_buttons & 0x02) != 0;
    case VK_MBUTTON:  return (replay.mouse_buttons & 0x04) != 0;
    case VK_XBUTTON1: return (replay.mouse_buttons & 0x08) != 0;
    case VK_XBUTTON2: return (replay.mouse_buttons & 0x10) != 0;
  }

  uint8_t dik [2];
  VKeyToDIK (vKey, dik);

  return (dik [0] != 0 && replay.dik [dik [0]] != 0) ||
         (dik [1] != 0 && replay.dik [dik [1]] != 0);
}

// The latest event of a kind at or before now, for one input source.  Events carry the time of the
//   read that saw them, and a replay's reads fall anywhere within a frame of those times: looking
//     half a frame (at 60 FPS) ahead gives each event the nearest read, not the next one.
constexpr double replay_lookahead = 0.5 / 60.0;

const input_event_s*
ReplayLatest (char kind, int source)
{
  const double now    = InputSeconds (replay.t0) + replay_lookahead;
  auto&        events = replay.events;
  size_t&      scan   = replay.scan [source];
  ptrdiff_t&   last   = replay.last [source];

  for (; scan < events.size () && events [scan].t <= now; ++scan)
    if (events [scan].kind == kind)
      last = static_cast <ptrdiff_t> (scan);

  return last >= 0 ? &events [last] : nullptr;
}

void
RecorderAdd (input_event_s&& e)
{
  std::scoped_lock lock (recorder.lock);
  recorder.events.push_back (std::move (e));
}

void RecorderStopAsync (void);

void
InputKeyboardFilter (BYTE* keys, bool dinput)
{
  const int source = dinput ? 1 : 0;

  if (replay.on.load ())
  {
    replay.polls [source]++;

    const input_event_s* e = ReplayLatest (dinput ? 'd' : 'k', source);

    // Toggle states (Caps Lock ...) stay, nothing else of the real keyboard does
    for (int i = 0; i < 256; ++i)
      keys [i] &= dinput ? 0x00 : 0x01;

    if (e != nullptr)
      for (const uint8_t code : e->codes)
        keys [code] |= 0x80;

    if (dinput)
      for (int i = 0; i < 256; ++i)
        replay.dik [i] = keys [i] & 0x80;

    return;
  }

  if (! recorder.on.load ())
    return;

  recorder.polls [source]++;

  const int pause  = dinput ? 0xC5 /* DIK_PAUSE  */ : VK_PAUSE;
  const int scroll = dinput ? 0x46 /* DIK_SCROLL */ : VK_SCROLL;

  // Pause or Scroll Lock ends the recording (and isn't recorded; Pause doesn't arrive over RDP)
  if ((keys [pause] & 0x80) || (keys [scroll] & 0x80))
  {
    RecorderStopAsync ();
    return;
  }

  std::array <uint8_t, 256> held;

  for (int i = 0; i < 256; ++i)
    held [i] = (keys [i] & 0x80) ? 1 : 0;

  auto& last = dinput ? recorder.dik      : recorder.vk;
  bool& have = dinput ? recorder.have_dik : recorder.have_vk;

  if (have && held == last)
    return;

  last = held;
  have = true;

  input_event_s e;
  e.t    = InputSeconds (recorder.t0);
  e.kind = dinput ? 'd' : 'k';

  for (int i = 0; i < 256; ++i)
    if (held [i])
      e.codes.push_back (static_cast <uint8_t> (i));

  RecorderAdd (std::move (e));
}

// DIMOUSESTATE / DIMOUSESTATE2: lX lY lZ, then 4 or 8 buttons
bool
InputMouseFilter (DWORD cbData, void* data)
{
  auto*     m       = static_cast <DIMOUSESTATE2 *> (data);
  const int buttons = cbData == sizeof (DIMOUSESTATE2) ? 8 : 4;

  if (replay.on.load ())
  {
    replay.polls [2]++;

    const input_event_s* e = ReplayLatest ('m', 2);

    LONG* axes [3] = { &m->lX, &m->lY, &m->lZ };

    for (int i = 0; i < 3; ++i)
    {
      const double target = e != nullptr ? e->v [i] : 0.0;

      *axes [i]        = static_cast <LONG> (target - replay.given [i]);
      replay.given [i] = target;
    }

    const uint32_t b = e != nullptr ? static_cast <uint32_t> (e->v [3]) : 0;

    replay.mouse_buttons = b;

    for (int i = 0; i < buttons; ++i)
      m->rgbButtons [i] = (b >> i & 1) ? 0x80 : 0x00;

    return true;
  }

  if (! recorder.on.load ())
    return false;

  recorder.polls [2]++;

  uint32_t b = 0;

  for (int i = 0; i < buttons; ++i)
    if (m->rgbButtons [i] & 0x80)
      b |= 1u << i;

  if (m->lX == 0 && m->lY == 0 && m->lZ == 0 && b == recorder.mbuttons)
    return false;

  recorder.mouse [0] += m->lX;
  recorder.mouse [1] += m->lY;
  recorder.mouse [2] += m->lZ;
  recorder.mbuttons   = b;

  input_event_s e;
  e.t    = InputSeconds (recorder.t0);
  e.kind = 'm';
  e.v [0] = recorder.mouse [0]; e.v [1] = recorder.mouse [1]; e.v [2] = recorder.mouse [2]; e.v [3] = b;

  RecorderAdd (std::move (e));

  return false;
}

bool
AutoplayPad (XINPUT_STATE* state)
{
  if (replay.on.load ())
  {
    if (! replay.use_pad)
      return false;

    replay.polls [3]++;

    const input_event_s* e = ReplayLatest ('p', 3);
    XINPUT_GAMEPAD       g = { };

    if (e != nullptr)
    {
      g.wButtons      = static_cast <WORD>  (e->v [0]);
      g.bLeftTrigger  = static_cast <BYTE>  (e->v [1]);
      g.bRightTrigger = static_cast <BYTE>  (e->v [2]);
      g.sThumbLX      = static_cast <SHORT> (e->v [3]);
      g.sThumbLY      = static_cast <SHORT> (e->v [4]);
      g.sThumbRX      = static_cast <SHORT> (e->v [5]);
      g.sThumbRY      = static_cast <SHORT> (e->v [6]);
    }

    state->Gamepad = g;

    return true;
  }

  // A test script's virtual pad
  const bool ours = autoplay.pad_on.load ();

  if (ours)
  {
    const uint32_t b = autoplay.buttons.load ();

    state->Gamepad.wButtons      = static_cast <WORD>  (b & 0xFFFF);
    state->Gamepad.bLeftTrigger  = (b & 0x10000) ? 255 : 0;
    state->Gamepad.bRightTrigger = (b & 0x20000) ? 255 : 0;
    state->Gamepad.sThumbLX      = static_cast <SHORT> (autoplay.lx.load ());
    state->Gamepad.sThumbLY      = static_cast <SHORT> (autoplay.ly.load ());
    state->Gamepad.sThumbRX      = static_cast <SHORT> (autoplay.rx.load ());
    state->Gamepad.sThumbRY      = static_cast <SHORT> (autoplay.ry.load ());
  }

  // What the game gets
  if (recorder.on.load ())
  {
    recorder.polls [3]++;

    const XINPUT_GAMEPAD& g = state->Gamepad;

    if ((! recorder.have_pad) || memcmp (&g, &recorder.pad, sizeof (g)) != 0)
    {
      recorder.pad      = g;
      recorder.have_pad = true;

      input_event_s e;
      e.t    = InputSeconds (recorder.t0);
      e.kind = 'p';
      e.v [0] = g.wButtons; e.v [1] = g.bLeftTrigger; e.v [2] = g.bRightTrigger;
      e.v [3] = g.sThumbLX; e.v [4] = g.sThumbLY;     e.v [5] = g.sThumbRX; e.v [6] = g.sThumbRY;

      RecorderAdd (std::move (e));
    }
  }

  return ours;
}

int32_t
AutoplayAxis (double v)
{
  return static_cast <int32_t> (std::clamp (v, -1.0, 1.0) * 32767.0);
}

uint32_t
AutoplayButton (const std::string& name)
{
  static const std::pair <const char*, uint32_t> buttons [] =
  {
    { "a",  XINPUT_GAMEPAD_A },  { "b",  XINPUT_GAMEPAD_B },  { "x", XINPUT_GAMEPAD_X }, { "y", XINPUT_GAMEPAD_Y },
    { "lb", XINPUT_GAMEPAD_LEFT_SHOULDER }, { "rb", XINPUT_GAMEPAD_RIGHT_SHOULDER },
    { "lt", 0x10000 }, { "rt", 0x20000 },
    { "back", XINPUT_GAMEPAD_BACK }, { "start", XINPUT_GAMEPAD_START },
    { "ls", XINPUT_GAMEPAD_LEFT_THUMB }, { "rs", XINPUT_GAMEPAD_RIGHT_THUMB },
    { "up", XINPUT_GAMEPAD_DPAD_UP }, { "down", XINPUT_GAMEPAD_DPAD_DOWN },
    { "left", XINPUT_GAMEPAD_DPAD_LEFT }, { "right", XINPUT_GAMEPAD_DPAD_RIGHT }
  };

  for (const auto& [n, bit] : buttons)
    if (_stricmp (name.c_str (), n) == 0)
      return bit;

  return 0;
}

void
AutoplayFind (void)
{
  if (autoplay.searched)
    return;

  autoplay.searched = true;

  auto rel = [](uint8_t* at, int disp, int next) { return at + next + *reinterpret_cast <int32_t *> (at + disp); };

  // lea rcx,[mgr] | call get | ... | cmp eax,0FA0h (the Debug Menu's item filter)
  if (uint8_t* filter = SK_FAR_Input_FindPattern ("Current phase", spawner_filter_pattern); filter != nullptr)
  {
    autoplay.phase_mgr =                                rel (filter, 3, 7);
    autoplay.phase_get = reinterpret_cast <PhaseGet_pfn> (rel (filter, 8, 12));
  }

  // The camera's look target Y (the model tool's "SET" floor height), x at -4, the camera at -0x14
  if (uint8_t* base = SK_FAR_Input_FindPattern ("Camera look target", spawner_base_pattern); base != nullptr)
    autoplay.camera = reinterpret_cast <const float *> (rel (base, 69, 73) - 0x14);

  SK_LOGi0 (L"Test scripts: phase getter @ %p (manager %p), camera @ %p", autoplay.phase_get, autoplay.phase_mgr, autoplay.camera);
}

struct autoplay_game_s;
autoplay_game_s AutoplayGame (void);
bool            AutoplayLoading (void);

bool AutoplayPlayerPos (float& x, float& y, float& z);

// The player's position twice a second while recording
void
RecorderFrame (void)
{
  {
    const double t = InputSeconds (recorder.t0);
    float        x, y, z;

    if (t >= recorder.next_pos && AutoplayPlayerPos (x, y, z))
    {
      recorder.next_pos = t + 0.5;

      input_event_s e;
      e.t    = t;
      e.kind = 'c';
      e.v [0] = x; e.v [1] = y; e.v [2] = z;

      RecorderAdd (std::move (e));
    }
  }
}

// Frame thread
bool AutoplayCamera (float cam [3], float look [3]);

void
ReplayFrame (void)
{
  replay_s::frame_s f = { };

  f.t = InputSeconds (replay.t0);

  const auto& g = SK_FAR_Game_Globals ();

  if (g.ready && g.timer != nullptr && g.timer_get != nullptr)
    f.step = g.timer_get (g.timer);

  AutoplayPlayerPos (f.pos [0], f.pos [1], f.pos [2]);
  AutoplayCamera    (f.cam, f.look);

  if (auto* player = static_cast <uint8_t *> (SK_FAR_Game_Player ()); player != nullptr)
  {
    SafeRead (reinterpret_cast <uintptr_t> (player + 0x670), &f.state, 4);
    SafeRead (reinterpret_cast <uintptr_t> (player + 0x674), &f.sub,   4);
  }

  AcquireSRWLockExclusive (&replay.frames_lock);

  if (replay.on.load () && replay.frames.size () < 1000000)
    replay.frames.push_back (f);

  ReleaseSRWLockExclusive (&replay.frames_lock);
}

void
AutoplayFrame (void)
{
  autoplay.frames++;

  if (recorder.on.load ())
    RecorderFrame ();

  if (replay.on.load ())
    ReplayFrame ();

  if (! autoplay.running.load ())
    return;

  // A load finishing, for "wait loaded" (the tracker's own event needs tracking on). The game's
  //   time step doesn't run while a phase loads, so a gap of over 0.5 s between frames or a player
  //   whose input hasn't updated for 0.5 s counts as loading too.
  static bool      was_loading = false;
  static ULONGLONG last_frame  = 0;

  const ULONGLONG now     = GetTickCount64 ();
  const bool      gap     = last_frame != 0 && now - last_frame > 500;
  const bool      loading = gap || AutoplayLoading () || SK_FAR_Game_Player () == nullptr;

  last_frame = now;

  if (gap)
    was_loading = true;

  if (was_loading && ! loading && autoplay.wait_kind.load () == trigger_kind_e::loaded)
    autoplay.wait_hit = true;

  was_loading = loading;

  if (autoplay.phase_get == nullptr)
    return;

  __try
  {
    autoplay.phase = autoplay.phase_get (autoplay.phase_mgr);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    autoplay.phase = -1;
  }
}

// From FireTrigger (tracker locked)
void
AutoplayTrigger (int kind, const char* name)
{
  if (autoplay.wait_kind.load () != kind)
    return;

  std::scoped_lock lock (autoplay.lock);

  if (autoplay.wait_text.empty () || SK_FAR_StrStrI (name, autoplay.wait_text.c_str ()) != nullptr)
    autoplay.wait_hit = true;
}

void
AutoplayLog (const std::string& text)
{
  SK_LOGi0 (L"[Test] %hs", text.c_str ());

  std::scoped_lock lock (autoplay.lock);

  autoplay.log.push_back (text);

  if (autoplay.log.size () > 200)
    autoplay.log.erase (autoplay.log.begin ());
}

int
AutoplayKey (const std::string& name)
{
  if (name.size () == 1 && isalnum (static_cast <unsigned char> (name [0])))
    return toupper (static_cast <unsigned char> (name [0]));

  if (name == "space")                   return ' ';
  if (name == "enter")                   return 10;
  if (name == "esc" || name == "escape") return 145;
  if (name == "lmb")                     return 182;
  if (name == "rmb")                     return 183;
  if (name == "mmb")                     return 184;

  if (! name.empty () && isdigit (static_cast <unsigned char> (name [0])))
  {
    const int index = atoi (name.c_str ());
    return index < 192 ? index : -1;
  }

  return -1;
}

void
AutoplayHold (const std::vector <int>& keys)
{
  uint32_t mask [6] = { };

  for (int k : keys)
    if (k >= 0 && k < 192)
      mask [k >> 5] |= 0x80000000U >> (k & 31);

  SK_FAR_Input_HoldKeys (keys.empty () ? nullptr : mask);
}

// Sleeps up to 'seconds' in small steps; false if the script was stopped
bool
AutoplaySleep (double seconds)
{
  const ULONGLONG end = GetTickCount64 () + static_cast <ULONGLONG> (seconds * 1000.0);

  while (GetTickCount64 () < end)
  {
    if (autoplay.stop.load ())
      return false;

    SK_Sleep (5);
  }

  return true;
}

// Waits until 'done' is true; false on timeout or stop
template <typename F>
bool
AutoplayWait (double timeout, F done)
{
  const ULONGLONG end = GetTickCount64 () + static_cast <ULONGLONG> (timeout * 1000.0);

  while (! done ())
  {
    if (autoplay.stop.load () || GetTickCount64 () >= end)
      return false;

    SK_Sleep (5);
  }

  return true;
}

struct autoplay_game_s
{
  bool  ok       = false;
  bool  loading  = false;
  bool  gameplay = false;  // pause phase 1, not loading
};

autoplay_game_s
AutoplayGame (void)
{
  autoplay_game_s out;

  const auto& g = SK_FAR_Game_Globals ();

  if (! g.ready)
    return out;

  uint32_t phase = 0, not_loading = 1;

  if (g.pause_phase != nullptr) Read (reinterpret_cast <uintptr_t> (g.pause_phase), phase);
  if (g.not_loading != nullptr) Read (reinterpret_cast <uintptr_t> (g.not_loading), not_loading);

  out.ok       = true;
  out.loading  = (not_loading == 0);
  out.gameplay = (! out.loading) && phase == 1;

  return out;
}

bool
AutoplayLoading (void)
{
  return AutoplayGame ().loading;
}

// The player's position, or the camera's look target outside the player's input updates
bool
AutoplayPlayerPos (float& x, float& y, float& z)
{
  float pos [3] = { };

  if (void* player = SK_FAR_Game_Player (); player != nullptr &&
        SafeRead (reinterpret_cast <uintptr_t> (player) + 0x50, pos, sizeof (pos)))
  {
    x = pos [0]; y = pos [1]; z = pos [2];
    return true;
  }

  return false;
}

bool
AutoplayCamera (float cam [3], float look [3])
{
  return autoplay.camera != nullptr &&
         SafeRead (reinterpret_cast <uintptr_t> (autoplay.camera),        cam,  sizeof (float) * 3) &&
         SafeRead (reinterpret_cast <uintptr_t> (autoplay.camera + 4),    look, sizeof (float) * 3);
}

bool
AutoplayCompare (double a, const std::string& op, double b)
{
  if (op == "==") return a == b;
  if (op == "!=") return a != b;
  if (op == "<")  return a <  b;
  if (op == "<=") return a <= b;
  if (op == ">")  return a >  b;
  if (op == ">=") return a >= b;
  return false;
}

std::string
RunDebugCommand (const std::string& line)
{
  return SK_GetCommandProcessor ()->ProcessCommandLine (("FAR.Debug " + line).c_str ()).getResult ();
}

// One script line; false ends the script
bool
AutoplayLine (const std::string& raw)
{
  std::vector <std::string> w;

  {
    std::string word;

    for (char c : raw)
    {
      if (c == ' ' || c == '\t') { if (! word.empty ()) w.push_back (std::exchange (word, { })); }
      else                         word += c;
    }

    if (! word.empty ())
      w.push_back (word);
  }

  if (w.empty () || w [0][0] == '#')
    return true;

  std::string cmd = w [0];

  for (char& c : cmd)
    c = static_cast <char> (tolower (static_cast <unsigned char> (c)));

  // "... timeout <s>" at the end of a wait or moveto
  double timeout = 60.0;

  if (w.size () >= 3 && _stricmp (w [w.size () - 2].c_str (), "timeout") == 0)
  {
    timeout = atof (w.back ().c_str ());
    w.resize (w.size () - 2);
  }

  auto result = [&](bool ok, const std::string& what)
  {
    ok ? autoplay.passed++ : autoplay.failed++;
    AutoplayLog (std::format ("{} line {}: {}", ok ? "PASS" : "FAIL", autoplay.line, what));
    return true;
  };

  auto arg = [&](size_t i) -> std::string { return i < w.size () ? w [i] : std::string (); };

  if (cmd == "stop")
    return false;

  if (cmd == "log")
  {
    AutoplayLog (raw.substr (raw.find ("log") + 3));
    return true;
  }

  if (cmd == "wait")
  {
    const std::string what = arg (1);

    if (! what.empty () && (isdigit (static_cast <unsigned char> (what [0])) || what [0] == '.'))
      return AutoplaySleep (atof (what.c_str ()));

    bool ok = false;

    if (what == "frames")
    {
      const uint64_t until = autoplay.frames.load () + std::max (0, atoi (arg (2).c_str ()));
      ok = AutoplayWait (timeout, [&] { return autoplay.frames.load () >= until; });
    }

    // The next load to finish (a phase or chapter request only starts loading a few frames later)
    //   A load: the loading flag, or no player input for 1.5 s (the frame step stops while a phase
    //     loads; the request's own hitch is shorter), then the player back for a whole second
    else if (what == "loaded")
    {
      bool      seen       = false;
      ULONGLONG null_since = 0,
                ok_since   = 0;

      ok = AutoplayWait (timeout, [&]
      {
        const ULONGLONG now     = GetTickCount64 ();
        const bool      loading = AutoplayLoading ();
        const bool      player  = SK_FAR_Game_Player () != nullptr;

        null_since = player ? 0 : (null_since != 0 ? null_since : now);

        if (loading || (null_since != 0 && now - null_since >= 1500))
          seen = true;

        ok_since = (seen && player && ! loading) ? (ok_since != 0 ? ok_since : now) : 0;

        return ok_since != 0 && now - ok_since >= 1000;
      });
    }

    else if (what == "gameplay")
      ok = AutoplayWait (timeout, [] { return AutoplayGame ().gameplay; });

    else if (what == "phase")
    {
      const int phase = static_cast <int> (strtol (arg (2).c_str () + (arg (2).empty () ? 0 : 1), nullptr, 16));
      ok = AutoplayWait (timeout, [&] { return autoplay.phase.load () == phase; });
    }

    else if (what == "event")
    {
      const std::string kind = arg (2);
      int k = -1;

      for (int i = 0; i < static_cast <int> (std::size (trigger_kind_names)); ++i)
        if (kind == trigger_kind_names [i])
          k = i;

      if (k < 0)
        return result (false, "wait event <script|signal|spawn|loaded> [<text>]");

      std::string text;

      for (size_t i = 3; i < w.size (); ++i)
        text += (text.empty () ? "" : " ") + w [i];

      {
        std::scoped_lock lock (autoplay.lock);
        autoplay.wait_text = text;
      }

      autoplay.wait_hit  = false;
      autoplay.wait_kind = k;

      ok = AutoplayWait (timeout, [] { return autoplay.wait_hit.load (); });

      autoplay.wait_kind = -1;
    }

    else
      return result (false, "wait <seconds> | frames <n> | loaded | gameplay | phase <pXXX> | event <kind> [<text>]");

    // A wait that times out ends the script: what follows assumes it happened (a replay in the
    //   wrong place, or in a menu, would only do harm)
    if (! ok && ! autoplay.stop.load ())
    {
      result (false, std::format ("timed out ({} s), script ended: {}", timeout, raw));
      return false;
    }

    return ! autoplay.stop.load ();
  }

  if (cmd == "hold" || cmd == "press")
  {
    std::vector <int> keys;
    double seconds = 0.1;

    for (size_t i = 1; i < w.size (); ++i)
    {
      if (w [i] == "for" && i + 1 < w.size ())
      {
        seconds = atof (w [i + 1].c_str ());
        break;
      }

      const int k = AutoplayKey (w [i]);

      if (k < 0)
        return result (false, "unknown key: " + w [i]);

      keys.push_back (k);
    }

    AutoplayHold (keys);
    const bool ok = AutoplaySleep (seconds);
    AutoplayHold ({ });

    // A key-up frame before the next press
    AutoplayWait (1.0, [f = autoplay.frames.load ()] { return autoplay.frames.load () >= f + 2; });

    return ok;
  }

  if (cmd == "release")
  {
    AutoplayHold ({ });
    autoplay.buttons = 0;
    autoplay.lx = autoplay.ly = autoplay.rx = autoplay.ry = 0;
    return true;
  }

  // "... for <seconds>" at the end, removed from w; fallback without it
  auto for_seconds = [&](double fallback) -> double
  {
    for (size_t i = 1; i + 1 < w.size (); ++i)
      if (w [i] == "for")
      {
        const double v = atof (w [i + 1].c_str ());
        w.resize (i);
        return v;
      }

    return fallback;
  };

  if (cmd == "pad")
  {
    const double seconds = for_seconds (0.1);
    uint32_t     bits    = 0;

    for (size_t i = 1; i < w.size (); ++i)
    {
      const uint32_t bit = AutoplayButton (w [i]);

      if (bit == 0)
        return result (false, "unknown button: " + w [i]);

      bits |= bit;
    }

    autoplay.buttons |= bits;
    const bool ok = AutoplaySleep (seconds);
    autoplay.buttons &= ~bits;

    AutoplayWait (1.0, [f = autoplay.frames.load ()] { return autoplay.frames.load () >= f + 2; });

    return ok;
  }

  if (cmd == "stick" || cmd == "rstick")
  {
    const double seconds = for_seconds (-1.0);
    auto& x = cmd == "stick" ? autoplay.lx : autoplay.rx;
    auto& y = cmd == "stick" ? autoplay.ly : autoplay.ry;

    x = AutoplayAxis (atof (arg (1).c_str ()));
    y = AutoplayAxis (atof (arg (2).c_str ()));

    if (seconds < 0.0)
      return true;

    const bool ok = AutoplaySleep (seconds);
    x = 0; y = 0;
    return ok;
  }

  if (cmd == "moveto")
  {
    const float tx     = static_cast <float> (atof (arg (1).c_str ()));
    const float tz     = static_cast <float> (atof (arg (2).c_str ()));
    const float radius = w.size () > 3 ? static_cast <float> (atof (arg (3).c_str ())) : 1.5f;

    if (autoplay.camera == nullptr)
      return result (false, "moveto: the camera was not found in this build");

    float dist   = -1.0f;
    bool  ok     = AutoplayWait (timeout, [&]
    {
      float px, py, pz, cam [3], look [3];

      if (! AutoplayPlayerPos (px, py, pz) || ! AutoplayCamera (cam, look))
      {
        autoplay.lx = 0; autoplay.ly = 0;
        return false;
      }

      const float dx = tx - px, dz = tz - pz;
      dist = sqrtf (dx * dx + dz * dz);

      if (dist <= radius)
        return true;

      // Camera forward on the ground; right is forward turned a quarter clockwise seen from above
      float fx = look [0] - cam [0], fz = look [2] - cam [2];
      const float fl = sqrtf (fx * fx + fz * fz);

      if (fl < 1e-4f)
        return false;

      fx /= fl; fz /= fl;

      const float along = (dx * fx + dz * fz)  / dist;
      // Stick right moves along (-fz, fx) (measured in p100)
      const float side  = (dz * fx - dx * fz)  / dist;

      // Full stick, easing off over the last 3 m so it stops near the point
      const double push = std::clamp (dist / 3.0, 0.4, 1.0);

      autoplay.lx = AutoplayAxis (side  * push);
      autoplay.ly = AutoplayAxis (along * push);

      if (static ULONGLONG next = 0; GetTickCount64 () >= next)
      {
        next = GetTickCount64 () + 2000;
        AutoplayLog (std::format ("  moveto: at ({:.1f}, {:.1f}) {:.1f} m, camera fwd ({:.2f}, {:.2f}), stick ({:.2f}, {:.2f})",
                                    px, pz, dist, fx, fz, side * push, along * push));
      }

      return false;
    });

    autoplay.lx = 0; autoplay.ly = 0;

    if (autoplay.stop.load ())
      return false;

    return result (ok, std::format ("moveto {} {} (radius {}): {}", tx, tz, radius,
                                      ok ? "reached" : std::format ("{:.1f} m away after {} s", dist, timeout)));
  }

  if (cmd == "expect")
  {
    const std::string what = arg (1);
    double            have = 0.0;
    size_t            at   = 2;
    bool              ok   = false;

    if (what == "near")
    {
      float px, py, pz;
      const float x = static_cast <float> (atof (arg (2).c_str ()));
      const float z = static_cast <float> (atof (arg (3).c_str ()));
      const float r = static_cast <float> (atof (arg (4).c_str ()));

      if (! AutoplayPlayerPos (px, py, pz))
        return result (false, "expect near: no player");

      const float d = sqrtf ((x - px) * (x - px) + (z - pz) * (z - pz));

      return result (d <= r, std::format ("player {:.1f} m from ({}, {}), limit {}", d, x, z, r));
    }

    if      (what == "money"   && FindSaveEditor ()) have = *save_edit.money;
    else if (what == "item"    && FindSaveEditor ()) { have = ItemCount (atoi (arg (2).c_str ())); at = 3; }
    else if (what == "phase")    have = autoplay.phase.load ();
    else if (what == "gameplay") have = AutoplayGame ().gameplay ? 1 : 0;
    else if (what == "loading")  have = AutoplayGame ().loading  ? 1 : 0;
    else
      return result (false, "expect money|item <id>|phase|gameplay|loading <op> <value> | expect near <x> <z> <r>");

    std::string value = arg (at + 1);
    const double want = (what == "phase" && ! value.empty () && (value [0] == 'p' || value [0] == 'P'))
                      ? static_cast <double> (strtol (value.c_str () + 1, nullptr, 16))
                      : atof (value.c_str ());

    ok = AutoplayCompare (have, arg (at), want);

    return result (ok, std::format ("{}{} = {} (expected {} {})", what, at == 3 ? " " + arg (2) : std::string (),
                                      have, arg (at), value));
  }

  // Anything else: a FAR.Debug command
  AutoplayLog (std::format ("line {}: {} -> {}", autoplay.line, raw, RunDebugCommand (raw).substr (0, 200)));

  return true;
}

// The game's DirectInput keyboard and mouse: Special K's device hooks don't see them, so FAR hooks
//   IDirectInputDevice8 GetDeviceState itself (slot 9 of the A and W device vtables, found on a
//     mouse device of its own)
using DI8GetDeviceState_pfn = HRESULT (STDMETHODCALLTYPE *)(void* This, DWORD cbData, LPVOID data);
DI8GetDeviceState_pfn DI8GetDeviceState_Original [3] = { };   // dinput8 W, A, the game's keyboard device
bool                  di8_hooked                     = false;

template <int N>
HRESULT
STDMETHODCALLTYPE
DI8GetDeviceState_Detour (void* This, DWORD cbData, LPVOID data)
{
  HRESULT hr = DI8GetDeviceState_Original [N] (This, cbData, data);

  if (data == nullptr || ! (replay.on.load () || (recorder.on.load () && SUCCEEDED (hr))))
    return hr;

  if (cbData == sizeof (DIMOUSESTATE) || cbData == sizeof (DIMOUSESTATE2))
  {
    if (InputMouseFilter (cbData, data))
      hr = DI_OK;
  }

  else if (cbData == 256)
  {
    InputKeyboardFilter (static_cast <BYTE *> (data), true);

    if (replay.on.load ())
      hr = DI_OK;
  }

  return hr;
}

// Buffered keyboard input (the game's keyboard): key down / up events by DIK scan code
using DI8GetDeviceData_pfn = HRESULT (STDMETHODCALLTYPE *)(void* This, DWORD cbObjectData, LPDIDEVICEOBJECTDATA rgdod, LPDWORD pdwInOut, DWORD dwFlags);
DI8GetDeviceData_pfn DI8GetDeviceData_Original = nullptr;

std::array <uint8_t, 256> di_keys_now   = { };  // recording: what the game's events add up to
std::array <uint8_t, 256> di_keys_given = { };  // replay: what the events handed out add up to
DWORD                     di_sequence   = 0;

bool
IsKeyboardDevice (void* dev)
{
  static void* known    [16] = { };
  static bool  keyboard [16] = { };
  static int   count         = 0;

  for (int i = 0; i < count; ++i)
    if (known [i] == dev)
      return keyboard [i];

  // A or W device (same slot, same dwDevType offset; the size tells them apart)
  DIDEVICEINSTANCEW inst = { };
  inst.dwSize = sizeof (DIDEVICEINSTANCEW);

  bool ok = SUCCEEDED (static_cast <IDirectInputDevice8W *> (dev)->GetDeviceInfo (&inst));

  if (! ok)
  {
    inst        = { };
    inst.dwSize = sizeof (DIDEVICEINSTANCEA);
    ok = SUCCEEDED (static_cast <IDirectInputDevice8W *> (dev)->GetDeviceInfo (&inst));
  }

  const bool k = ok && GET_DIDEVICE_TYPE (inst.dwDevType) == DI8DEVTYPE_KEYBOARD;

  SK_LOGi0 (L"Input recorder: DirectInput device %p: type %08x (%hs)", dev, ok ? inst.dwDevType : 0, k ? "keyboard" : "not the keyboard");

  if (count < 16)
  {
    known    [count] = dev;
    keyboard [count] = k;
    count++;
  }

  return k;
}

HRESULT
STDMETHODCALLTYPE
DI8GetDeviceData_Detour (void* This, DWORD cbObjectData, LPDIDEVICEOBJECTDATA rgdod, LPDWORD pdwInOut, DWORD dwFlags)
{
  const DWORD capacity = pdwInOut != nullptr ? *pdwInOut : 0;

  HRESULT hr = DI8GetDeviceData_Original (This, cbObjectData, rgdod, pdwInOut, dwFlags);

  // After a replay: key ups for what it still held
  static std::atomic <bool> releasing = false;

  const bool replaying = replay.on.load ();

  if (replaying)
    releasing = true;

  if (rgdod == nullptr || pdwInOut == nullptr || cbObjectData < sizeof (DIDEVICEOBJECTDATA_DX3) ||
      (dwFlags & DIGDD_PEEK) != 0 || ! (replaying || releasing.load () || recorder.on.load ()) || ! IsKeyboardDevice (This))
    return hr;

  auto event = [&](DWORD i) { return reinterpret_cast <DIDEVICEOBJECTDATA *> (reinterpret_cast <uint8_t *> (rgdod) + static_cast <size_t> (i) * cbObjectData); };

  if (replaying || releasing.load ())
  {
    replay.polls [1]++;

    const input_event_s* e = replaying ? ReplayLatest ('d', 1) : nullptr;

    if (! replaying)
      releasing = false;

    std::array <uint8_t, 256> want = { };

    if (e != nullptr)
      for (const uint8_t code : e->codes)
        want [code] = 1;

    DWORD n = 0;

    for (int code = 0; code < 256 && n < capacity; ++code)
    {
      if (want [code] == di_keys_given [code])
        continue;

      DIDEVICEOBJECTDATA* out = event (n++);
      memset (out, 0, cbObjectData);

      out->dwOfs       = static_cast <DWORD> (code);
      out->dwData      = want [code] ? 0x80 : 0x00;
      out->dwTimeStamp = GetTickCount ();
      out->dwSequence  = ++di_sequence;

      di_keys_given [code] = want [code];
    }

    for (int i = 0; i < 256; ++i)
      replay.dik [i] = want [i];

    *pdwInOut = n;

    return DI_OK;
  }

  if (FAILED (hr))
    return hr;

  for (DWORD i = 0; i < *pdwInOut; ++i)
  {
    const DIDEVICEOBJECTDATA* in = event (i);

    if (in->dwOfs < 256)
      di_keys_now [in->dwOfs] = (in->dwData & 0x80) ? 0x80 : 0x00;
  }

  // The state as GetDeviceState would give it: recorded on changes, Pause stops
  std::array <uint8_t, 256> keys = di_keys_now;
  InputKeyboardFilter (keys.data (), true);

  return hr;
}

bool
InstallDirectInputHook (void)
{
  static int state = 0;   // 1 hooked, -1 failed

  if (state != 0)
    return state > 0;

  state = -1;

  using DirectInput8Create_pfn = HRESULT (WINAPI *)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);

  HMODULE hMod = GetModuleHandleW (L"dinput8.dll");
  auto    create = hMod != nullptr ? reinterpret_cast <DirectInput8Create_pfn> (GetProcAddress (hMod, "DirectInput8Create")) : nullptr;

  if (create == nullptr)
  {
    SK_LOGi0 (L"Input recorder: dinput8.dll is not loaded");
    return false;
  }

  static const GUID SysMouse = { 0x6F1D2B60, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };

  void* fns [2] = { };
  void* data    = nullptr;   // GetDeviceData (W)

  IDirectInput8W* diw = nullptr;

  if (SUCCEEDED (create (GetModuleHandleW (nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W, reinterpret_cast <void **> (&diw), nullptr)) && diw != nullptr)
  {
    IDirectInputDevice8W* dev = nullptr;

    if (SUCCEEDED (diw->CreateDevice (SysMouse, &dev, nullptr)) && dev != nullptr)
    {
      fns [0] = (*reinterpret_cast <void ***> (dev)) [9];
      data    = (*reinterpret_cast <void ***> (dev)) [10];
      dev->Release ();
    }

    diw->Release ();
  }

  IDirectInput8A* dia = nullptr;

  if (SUCCEEDED (create (GetModuleHandleW (nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8A, reinterpret_cast <void **> (&dia), nullptr)) && dia != nullptr)
  {
    IDirectInputDevice8A* dev = nullptr;

    if (SUCCEEDED (dia->CreateDevice (SysMouse, &dev, nullptr)) && dev != nullptr)
    {
      fns [1] = (*reinterpret_cast <void ***> (dev)) [9];
      dev->Release ();
    }

    dia->Release ();
  }

  if (fns [1] == fns [0])
    fns [1] = nullptr;

  void* detours [2] = { reinterpret_cast <void *> (&DI8GetDeviceState_Detour <0>),
                        reinterpret_cast <void *> (&DI8GetDeviceState_Detour <1>) };
  int   hooked      = 0;

  for (int i = 0; i < 2; ++i)
  {
    if (fns [i] == nullptr)
      continue;

    if (MH_OK == SK_CreateFuncHook (i == 0 ? L"FAR DirectInput8 GetDeviceState (W)" : L"FAR DirectInput8 GetDeviceState (A)",
                                      fns [i], detours [i], reinterpret_cast <void **> (&DI8GetDeviceState_Original [i])) &&
        MH_OK == MH_QueueEnableHook (fns [i]))
      hooked++;
  }

  // The game's keyboard device can be another DLL's wrapper (the Steam overlay's): its own
  //   GetDeviceState, found through the game's keyboard read:
  //     mov rcx,[keyboard] | lea r8,[rsp+50h] | mov edx,100h | mov rax,[rcx] | call [rax+48h]
  bool keyboard_hooked = false;

  if (uint8_t* read = SK_FAR_Input_FindPattern ("Keyboard read", "48 8B 0D ?? ?? ?? ?? 4C 8D 44 24 ?? BA 00 01 00 00 48 8B 01 FF 50 48"); read != nullptr)
  {
    void** device = reinterpret_cast <void **> (read + 7 + *reinterpret_cast <int32_t *> (read + 3));
    void*  fn     = nullptr;

    if (void* dev = nullptr; SafeRead (reinterpret_cast <uintptr_t> (device), &dev, sizeof (dev)) && dev != nullptr)
    {
      void** vtable = nullptr;

      if (SafeRead (reinterpret_cast <uintptr_t> (dev), &vtable, sizeof (vtable)) && vtable != nullptr)
        SafeRead (reinterpret_cast <uintptr_t> (vtable + 9), &fn, sizeof (fn));
    }

    if (fn != nullptr && fn != fns [0] && fn != fns [1])
    {
      keyboard_hooked =
        MH_OK == SK_CreateFuncHook (L"FAR Keyboard GetDeviceState", fn, reinterpret_cast <void *> (&DI8GetDeviceState_Detour <2>),
                                      reinterpret_cast <void **> (&DI8GetDeviceState_Original [2])) &&
        MH_OK == MH_QueueEnableHook (fn);

      if (keyboard_hooked)
        hooked++;
    }

    SK_LOGi0 (L"Input recorder: the game's keyboard device @ %p, GetDeviceState %p (%hs)", device, fn,
                keyboard_hooked ? "hooked" : fn == nullptr ? "no device" : "dinput8's own");
  }

  const bool data_hooked =
    data != nullptr &&
    MH_OK == SK_CreateFuncHook (L"FAR DirectInput8 GetDeviceData", data, DI8GetDeviceData_Detour,
                                  reinterpret_cast <void **> (&DI8GetDeviceData_Original)) &&
    MH_OK == MH_QueueEnableHook (data);

  if (hooked > 0 || data_hooked)
    SK_ApplyQueuedHooks ();

  SK_LOGi0 (L"Input recorder: DirectInput8 GetDeviceState W @ %p, A @ %p, %d hooked; GetDeviceData @ %p, %hs",
              fns [0], fns [1], hooked, data, data_hooked ? "hooked" : "not hooked");

  state      = hooked > 0 ? 1 : -1;
  di8_hooked = hooked > 0;

  return di8_hooked;
}

void
InstallInputFilters (void)
{
  InstallDirectInputHook ();

  SK_Input_KeyboardFilter = InputKeyboardFilter;
  SK_Input_DI8MouseFilter = di8_hooked ? nullptr : InputMouseFilter;  // not twice per read
  SK_XInput_VirtualPad    = AutoplayPad;
}

// A file name under <profile>\FAR Tests\ unless it has a folder; .txt added without an extension
std::wstring
AutoplayPath (const std::string& name)
{
  std::wstring path = SK_UTF8ToWideChar (name);

  path.resize (wcslen (path.c_str ()));   // the conversion pads with NULs

  if (path.find_first_of (L"\\/:") == std::wstring::npos)
  {
    const std::wstring folder = std::wstring (SK_GetConfigPath ()) + L"FAR Tests\\";
    CreateDirectoryW (folder.c_str (), nullptr);
    path = folder + path;
  }

  if (path.find (L'.', path.find_last_of (L"\\/") + 1) == std::wstring::npos)
    path += L".txt";

  return path;
}

std::string
RecorderStart (std::string name, std::vector <std::string> setup)
{
  if (recorder.on.load ())
    return "Already recording (Pause, Scroll Lock or test record stop saves it)";

  if (replay.on.load ())
    return "A replay is running";

  if (name.empty ())
  {
    SYSTEMTIME st;
    GetLocalTime (&st);
    name = std::format ("recording-{:04}{:02}{:02}-{:02}{:02}{:02}", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  }

  AutoplayFind ();

  {
    std::scoped_lock lock (recorder.lock);

    recorder.path  = AutoplayPath (name);
    recorder.setup = std::move (setup);
    recorder.events.clear ();
    recorder.events.reserve (65536);
  }

  recorder.have_vk  = recorder.have_dik = recorder.have_pad = false;
  di_keys_now.fill (0);
  recorder.mouse [0] = recorder.mouse [1] = recorder.mouse [2] = 0.0;
  recorder.mbuttons = 0;
  recorder.next_pos = 0.0;

  for (auto& n : recorder.polls)
    n = 0;

  recorder.have_start = AutoplayPlayerPos (recorder.start [0], recorder.start [1], recorder.start [2]);
  recorder.t0         = input_clock::now ();
  recorder.stopping   = false;

  InstallInputFilters ();

  recorder.on = true;

  return std::format ("Recording input to {}: press Pause or Scroll Lock (or test record stop) to save it",
                        SK_WideCharToUTF8 (recorder.path).c_str ());
}

std::string
RecorderStop (void)
{
  if (! recorder.on.exchange (false))
    return "Not recording";

  const double duration = InputSeconds (recorder.t0);

  std::vector <input_event_s> events;
  std::vector <std::string>   setup;
  std::wstring                path;

  {
    std::scoped_lock lock (recorder.lock);

    events = std::move (recorder.events);
    setup  = std::move (recorder.setup);
    path   = recorder.path;
  }

  float end [3] = { };
  const bool have_end = AutoplayPlayerPos (end [0], end [1], end [2]);

  size_t count [5] = { };  // k d m p c

  for (const auto& e : events)
    count [std::string_view ("kdmpc").find (e.kind)]++;

  SYSTEMTIME st;
  GetLocalTime (&st);

  std::string out;

  out += std::format ("# FAR input recording {:04}-{:02}-{:02} {:02}:{:02}:{:02}, {:.1f} s\n",
                        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, duration);
  out += std::format ("# changes: keys {}, DirectInput keys {}, mouse {}, pad {}; positions {}\n",
                        count [0], count [1], count [2], count [3], count [4]);
  out += std::format ("# reads: GetKeyboardState {}, DirectInput keyboard {}, DirectInput mouse {}, XInput {}\n",
                        recorder.polls [0].load (), recorder.polls [1].load (), recorder.polls [2].load (), recorder.polls [3].load ());

  for (const auto& line : setup)
    out += line + "\n";

  if (recorder.have_start)
  {
    if (setup.empty ())
      out += std::format ("# recorded from ({:.2f}, {:.2f}, {:.2f}): start the replay there\n",
                            recorder.start [0], recorder.start [1], recorder.start [2]);

    out += std::format ("expect near {:.2f} {:.2f} 2\n", recorder.start [0], recorder.start [2]);
  }

  out += "replay\n";

  for (const auto& e : events)
  {
    out += std::format ("@{:.4f} ", e.t);

    switch (e.kind)
    {
      case 'k':
      case 'd':
        out += e.kind;
        for (const uint8_t c : e.codes)
          out += std::format (" {:02X}", c);
        break;

      case 'm':
        out += std::format ("m {:.0f} {:.0f} {:.0f} {:X}", e.v [0], e.v [1], e.v [2], static_cast <uint32_t> (e.v [3]));
        break;

      case 'p':
        out += std::format ("p {:04X} {:.0f} {:.0f} {:.0f} {:.0f} {:.0f} {:.0f}",
                              static_cast <uint32_t> (e.v [0]), e.v [1], e.v [2], e.v [3], e.v [4], e.v [5], e.v [6]);
        break;

      case 'c':
        out += std::format ("pos {:.3f} {:.3f} {:.3f}", e.v [0], e.v [1], e.v [2]);
        break;
    }

    out += "\n";
  }

  out += std::format ("end {:.3f}\n", duration);

  if (have_end)
    out += std::format ("expect near {:.2f} {:.2f} 3\n", end [0], end [2]);

  FILE* f = _wfopen (path.c_str (), L"wb");

  if (f == nullptr)
    return std::format ("Recording stopped, but {} could not be written", SK_WideCharToUTF8 (path).c_str ());

  fwrite (out.data (), 1, out.size (), f);
  fclose (f);

  return std::format ("Recording saved: {} ({:.1f} s; keys {}, DirectInput keys {}, mouse {}, pad {}, positions {})",
                        SK_WideCharToUTF8 (path).c_str (), duration, count [0], count [1], count [2], count [3], count [4]);
}

// From an input thread (the Pause key): save on a thread of its own
void
RecorderStopAsync (void)
{
  if (recorder.stopping.exchange (true))
    return;

  std::thread ([]
  {
    SetCurrentThreadDescription (L"[FAR] Input Recorder");
    AutoplayLog (RecorderStop ());
  }).detach ();
}

bool
ParseInputEvent (const std::string& line, input_event_s& e)
{
  std::vector <std::string> w;
  std::string               word;

  for (char c : line)
  {
    if (c == ' ' || c == '\t') { if (! word.empty ()) w.push_back (std::exchange (word, { })); }
    else                         word += c;
  }

  if (! word.empty ())
    w.push_back (word);

  if (w.size () < 2 || w [0][0] != '@')
    return false;

  e.t = atof (w [0].c_str () + 1);

  auto num = [&](size_t i, int base = 10) -> double
  {
    return i < w.size () ? (base == 16 ? static_cast <double> (strtoul (w [i].c_str (), nullptr, 16)) : atof (w [i].c_str ())) : 0.0;
  };

  if (w [1] == "k" || w [1] == "d")
  {
    e.kind = w [1][0];

    for (size_t i = 2; i < w.size (); ++i)
      e.codes.push_back (static_cast <uint8_t> (strtoul (w [i].c_str (), nullptr, 16)));
  }

  else if (w [1] == "m")
  {
    e.kind = 'm';
    e.v [0] = num (2); e.v [1] = num (3); e.v [2] = num (4); e.v [3] = num (5, 16);
  }

  else if (w [1] == "p")
  {
    e.kind = 'p';
    e.v [0] = num (2, 16);

    for (int i = 1; i < 7; ++i)
      e.v [i] = num (2 + i);
  }

  else if (w [1] == "pos")
  {
    e.kind = 'c';
    e.v [0] = num (2); e.v [1] = num (3); e.v [2] = num (4);
  }

  else
    return false;

  return true;
}

// "replay" at lines [i]: plays the @ lines up to "end <seconds>" back; i ends on the "end" line
void
AutoplayReplay (const std::vector <std::string>& lines, size_t& i)
{
  std::vector <input_event_s> events;
  double                      end_t = 0.0;

  for (++i; i < lines.size (); ++i)
  {
    const std::string& line = lines [i];
    const size_t       at   = line.find_first_not_of (" \t");

    if (at == std::string::npos || line [at] == '#')
      continue;

    if (line.compare (at, 3, "end") == 0)
    {
      end_t = atof (line.c_str () + at + 3);
      break;
    }

    if (input_event_s e; ParseInputEvent (line.substr (at), e))
      events.push_back (std::move (e));
  }

  std::stable_sort (events.begin (), events.end (), [](const auto& a, const auto& b) { return a.t < b.t; });

  if (! events.empty ())
    end_t = std::max (end_t, events.back ().t);

  bool use_pad = false;

  for (const auto& e : events)
    if (e.kind == 'p' && (e.v [0] != 0 || e.v [1] > 30 || e.v [2] > 30 ||
                          fabs (e.v [3]) > 8000 || fabs (e.v [4]) > 8000 || fabs (e.v [5]) > 8000 || fabs (e.v [6]) > 8000))
      use_pad = true;

  // Positions to compare, and a CSV beside the script
  std::vector <const input_event_s *> checks;

  for (const auto& e : events)
    if (e.kind == 'c')
      checks.push_back (&e);

  SYSTEMTIME st;
  GetLocalTime (&st);

  std::wstring csv_path;

  {
    std::scoped_lock lock (autoplay.lock);
    csv_path = autoplay.file;
  }

  if (const size_t dot = csv_path.rfind (L'.'); dot != std::wstring::npos && dot > csv_path.find_last_of (L"\\/") + 0)
    csv_path.resize (dot);

  csv_path += std::format (L"-replay-{:02}{:02}{:02}.csv", st.wHour, st.wMinute, st.wSecond);

  FILE* csv = _wfopen (csv_path.c_str (), L"wb");

  if (csv != nullptr)
    fputs ("t,rec_x,rec_y,rec_z,x,y,z,drift\r\n", csv);

  replay.on = false;
  replay.events  = std::move (events);
  replay.use_pad = use_pad;

  for (int s = 0; s < 4; ++s)
  {
    replay.scan  [s] = 0;
    replay.last  [s] = -1;
    replay.polls [s] = 0;
  }

  replay.given [0] = replay.given [1] = replay.given [2] = 0.0;
  di_keys_given.fill (0);

  for (auto& k : replay.dik)
    k = 0;

  replay.mouse_buttons = 0;

  AcquireSRWLockExclusive (&replay.frames_lock);
  replay.frames.clear ();
  replay.frames.reserve (static_cast <size_t> (end_t * 300.0) + 1000);
  ReleaseSRWLockExclusive (&replay.frames_lock);

  InstallInputFilters ();

  autoplay.pad_on = false;

  AutoplayLog (std::format ("REPLAY {} events over {:.1f} s{}", replay.events.size (), end_t, use_pad ? " (pad connected)" : ""));

  replay.t0 = input_clock::now ();
  replay.on = true;

  double max_drift = 0.0, max_at = 0.0, last_drift = 0.0;
  int    shown     = 0;   // 0.5, 1, 2, 5 m thresholds logged

  for (const input_event_s* c : checks)
  {
    if (! AutoplayWait (end_t + 60.0, [&] { return InputSeconds (replay.t0) >= c->t; }))
      break;

    float x, y, z;

    if (! AutoplayPlayerPos (x, y, z))
      continue;

    const double dx    = x - c->v [0];
    const double dz    = z - c->v [2];
    const double drift = sqrt (dx * dx + dz * dz);

    last_drift = drift;

    if (drift > max_drift)
    {
      max_drift = drift;
      max_at    = c->t;
    }

    static constexpr double thresholds [] = { 0.5, 1.0, 2.0, 5.0 };

    if (shown < 4 && drift >= thresholds [shown])
    {
      AutoplayLog (std::format ("  replay: drift {:.2f} m at {:.1f} s (recorded {:.1f} {:.1f}, now {:.1f} {:.1f})",
                                  drift, c->t, c->v [0], c->v [2], x, z));

      while (shown < 4 && drift >= thresholds [shown])
        shown++;
    }

    if (csv != nullptr)
      fprintf (csv, "%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\r\n", c->t, c->v [0], c->v [1], c->v [2], x, y, z, drift);
  }

  AutoplayWait (end_t + 60.0, [&] { return InputSeconds (replay.t0) >= end_t; });

  replay.on = false;

  if (csv != nullptr)
    fclose (csv);

  // Every frame: time, game step, player, camera, player state
  std::wstring frames_path = csv_path;

  if (const size_t at = frames_path.rfind (L"-replay-"); at != std::wstring::npos)
    frames_path.replace (at, 8, L"-frames-");

  AcquireSRWLockExclusive (&replay.frames_lock);
  std::vector <replay_s::frame_s> frames = std::move (replay.frames);
  replay.frames = { };
  ReleaseSRWLockExclusive (&replay.frames_lock);

  if (FILE* fcsv = _wfopen (frames_path.c_str (), L"wb"); fcsv != nullptr)
  {
    fputs ("t,step,x,y,z,cam_x,cam_y,cam_z,look_x,look_y,look_z,state,sub\r\n", fcsv);

    for (const auto& f : frames)
      fprintf (fcsv, "%.5f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%u,%u\r\n",
               f.t, f.step, f.pos [0], f.pos [1], f.pos [2], f.cam [0], f.cam [1], f.cam [2],
               f.look [0], f.look [1], f.look [2], f.state, f.sub);

    fclose (fcsv);
  }

  AutoplayLog (std::format ("REPLAY end: largest drift {:.2f} m at {:.1f} s, last {:.2f} m; reads: keys {}, DirectInput keys {}, mouse {}, pad {}; {}",
                              max_drift, max_at, last_drift,
                              replay.polls [0].load (), replay.polls [1].load (), replay.polls [2].load (), replay.polls [3].load (),
                              SK_WideCharToUTF8 (csv_path).c_str ()));
}

void
AutoplayThread (std::vector <std::string> lines)
{
  SetCurrentThreadDescription (L"[FAR] Test Script");

  AutoplayLog ("START");

  for (size_t i = 0; i < lines.size () && ! autoplay.stop.load (); ++i)
  {
    {
      std::scoped_lock lock (autoplay.lock);
      autoplay.line    = static_cast <int> (i + 1);
      autoplay.current = lines [i];
    }

    // replay ... end, and record (ends the script; the lines so far are the recording's setup)
    std::string first;

    if (const size_t a = lines [i].find_first_not_of (" \t"); a != std::string::npos)
      first = lines [i].substr (a, lines [i].find_first_of (" \t", a) - a);

    if (first == "replay")
    {
      AutoplayReplay (lines, i);
      continue;
    }

    if (first == "record")
    {
      std::string name = lines [i].substr (lines [i].find ("record") + 6);

      name.erase (0, name.find_first_not_of (" \t"));
      name.erase (name.find_last_not_of (" \t") + 1);

      autoplay.pad_on = false;

      AutoplayLog (RecorderStart (name, std::vector <std::string> (lines.begin (), lines.begin () + i)));
      break;
    }

    if (! AutoplayLine (lines [i]))
      break;
  }

  AutoplayHold ({ });

  autoplay.pad_on = false;
  replay.on       = false;

  AutoplayLog (std::format ("END{}: {} passed, {} failed", autoplay.stop.load () ? " (stopped)" : "", autoplay.passed, autoplay.failed));

  autoplay.running = false;
}

std::string
AutoplayRun (const std::string& name)
{
  if (autoplay.running.load ())
    return "A test script is running (test stop)";

  AutoplayFind ();

  std::wstring path = SK_UTF8ToWideChar (name);

  path.resize (wcslen (path.c_str ()));   // the conversion pads with NULs

  if (GetFileAttributesW (path.c_str ()) == INVALID_FILE_ATTRIBUTES)
  {
    path = std::wstring (SK_GetConfigPath ()) + L"FAR Tests\\" + path;

    if (GetFileAttributesW (path.c_str ()) == INVALID_FILE_ATTRIBUTES && path.find (L'.', path.rfind (L'\\')) == std::wstring::npos)
      path += L".txt";
  }

  FILE* f = _wfopen (path.c_str (), L"rb");

  if (f == nullptr)
    return std::string ("Test script not found: ") + SK_WideCharToUTF8 (path).c_str ();

  std::vector <std::string> lines;
  std::string               line;

  for (int c; (c = fgetc (f)) != EOF; )
  {
    if (c == '\n') { lines.push_back (std::exchange (line, { })); continue; }
    if (c != '\r') line += static_cast <char> (c);
  }

  if (! line.empty ())
    lines.push_back (line);

  fclose (f);

  {
    std::scoped_lock lock (autoplay.lock);

    autoplay.file   = path;
    autoplay.line   = 0;
    autoplay.passed = 0;
    autoplay.failed = 0;
    autoplay.log.clear ();
  }

  autoplay.stop    = false;
  autoplay.running = true;

  autoplay.buttons = 0;
  autoplay.lx = autoplay.ly = autoplay.rx = autoplay.ry = 0;

  SK_XInput_VirtualPad = AutoplayPad;
  autoplay.pad_on      = true;

  const size_t count = lines.size ();

  std::thread (AutoplayThread, std::move (lines)).detach ();

  return std::format ("Test script started: {} ({} lines)", SK_WideCharToUTF8 (path).c_str (), count);
}

std::string
AutoplayStatus (void)
{
  std::scoped_lock lock (autoplay.lock);

  std::string out =
    std::format ( "{} {}: line {} ({}), {} passed, {} failed\n",
                    autoplay.running.load () ? "Running" : "Last", SK_WideCharToUTF8 (autoplay.file).c_str (),
                      autoplay.line, autoplay.current, autoplay.passed, autoplay.failed );

  const size_t from = autoplay.log.size () > 30 ? autoplay.log.size () - 30 : 0;

  for (size_t i = from; i < autoplay.log.size (); ++i)
    out += autoplay.log [i] + "\n";

  return out;
}

void EnemySweepFrame (void);
void DebugFlagsFrame (void);

// The player's level (the scene runner's robot keeps it above its enemies').  exe+436640, the player's
//   (Pl0000) vtable +340, nobody calls it directly: it sets the level (+14BC), the experience that level
//     starts at (the save image's, exe+14949E0), the most health and full health, from the player's level
//       table (+2078); it does nothing above the player's highest level (+2B6C, 99).  The experience lives
//         in the live save image only, as all else the runs change, until the game saves
constexpr const char* player_level_pattern =
  "48 89 5C 24 08 57 48 83 EC 20 8B FA 48 8B D9 3B 91 ?? ?? ?? ?? 7F ?? 48 81 C1 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B CB 44 8B 00 "
  "44 89 05 ?? ?? ?? ?? 8B 40 04 89 83 ?? ?? ?? ?? 48 8B 03 FF 90 ?? ?? ?? ?? 89 83 ?? ?? ?? ?? 89 83 ?? ?? ?? ?? B0 01 89 BB";

using SetPlayerLevel_pfn = bool (__fastcall *)(void* player, int level);

struct player_level_s
{
  std::once_flag     found;
  SetPlayerLevel_pfn set     = nullptr;
  int32_t            highest = 0;              // the player's fields: the highest level ...
  int32_t            level   = 0;              // ... and the level
  std::atomic <int>  wish    = 0;              // to raise it to, on the next time step
} player_level;

bool
FindPlayerLevel (void)
{
  std::call_once (player_level.found, []
  {
    if (uint8_t* s = SK_FAR_Input_FindPattern ("Player level", player_level_pattern); s != nullptr)
    {
      memcpy (&player_level.highest, s + 17, sizeof (int32_t));
      memcpy (&player_level.level,   s + 82, sizeof (int32_t));

      player_level.set = reinterpret_cast <SetPlayerLevel_pfn> (s);
    }
  });

  return player_level.set != nullptr;
}

bool
CallSetPlayerLevel (void* player, int level)
{
  __try
  {
    return player_level.set (player, level);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return false;
  }
}

// Game thread
void
PlayerLevelFrame (void)
{
  const int wish = player_level.wish.exchange (0);

  if (wish <= 0 || ! FindPlayerLevel ())
    return;

  const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());
  int32_t    before = 0, highest = 0;

  if (player == 0 || ! (Read (player + player_level.level, before) && Read (player + player_level.highest, highest)) ||
        highest < 1 || highest > 999 || before < 1 || before > highest)
    return;

  if (const int level = std::min (wish, static_cast <int> (highest)); level > before)
  {
    const bool ok = CallSetPlayerLevel (reinterpret_cast <void *> (player), level);

    SK_LOGi0 (L"Player level %d -> %d: %hs", before, level, ok ? "set" : "failed");
  }
}

void
__fastcall
TimeStep_Detour (void* time)
{
  time_steps.fetch_add (1, std::memory_order_relaxed);

  AutoplayFrame ();
  SK_FAR_MoveTest_Step ();
  SK_FAR_HackPlayer_Step ();

  if (debug_room.pending.exchange (false))
    StartDebugRoom ();

  EnemySpawnFrame ();
  EnemySweepFrame ();
  DebugFlagsFrame ();
  SetQueuedHapTokens ();

  // (Before the world's memory and the phase: the player is made from the image as the phase starts)
  if (debug_room.image_pending.exchange (false))
    LoadSlotIntoImage ();

  if (world_memory.pending.exchange (false))
    RefillWorld ();

  if (const int index = phase_pending.exchange (-1); index >= 0)
    StartPhase (index);

  if (save_edit.slot != nullptr)
    ApplySaveEdits ();

  PlayerLevelFrame ();

  if (const int index = chapters.pending.exchange (-1); index >= 0)
  {
    const bool ok = StartChapter (index, chapters.tab.load ());

    chapters.started = index;
    chapters.failed  = ! ok;

    SK_LOGi0 (L"Chapter jump to entry %d: %hs", index, ok ? "started" : "failed (exception)");
  }

  TimeStep_Original (time);
}

void
InitChapters (void)
{
  uint8_t* lookup  = SK_FAR_Input_FindPattern ("Chapter table",           chapter_table_pattern);
  uint8_t* confirm = SK_FAR_Input_FindPattern ("Chapter Select confirm",  chapter_confirm_pattern);
  uint8_t* step    = SK_FAR_Input_FindPattern ("Time step",               time_step_pattern);

  if (lookup == nullptr || confirm == nullptr || step == nullptr)
    return;

  int32_t disp = 0;
  memcpy (&disp, lookup + 3, sizeof (disp));                       // mov rdx,[rip+disp]

  chapters.table   = reinterpret_cast <uint8_t **>       (lookup + 7 + disp);
  chapters.confirm = reinterpret_cast <ChapterConfirm_pfn> (confirm);

  if ( MH_OK == SK_CreateFuncHook ( L"NieR:Automata Time Step", step, TimeStep_Detour,
                                      static_cast_p2p <void> (&TimeStep_Original) ) )
  {
    MH_QueueEnableHook (step);

    chapters.hooked = true;
  }

  SK_LOGi0 (L"Chapter table pointer @ %p, Chapter Select confirm @ %p", chapters.table, confirm);
}

// Game > Chapters: one item per entry (a submenu per character where it has two)
void
DrawChapterMenu (void)
{
  const bool available = chapters.confirm != nullptr && chapters.hooked && ChapterCount () > 0;

  if (! ImGui::BeginMenu ("Chapters", available))
  {
    if (! available && ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
      SK_FAR_SetTooltip (chapters.confirm == nullptr ? "Chapter Select was not found in this build."
                                                     : "The chapter list is not loaded yet.");
    return;
  }

  ImGui::TextDisabled ("Starts the chapter as Chapter Select does: story progress is set to it.");
  ImGui::Separator ();

  int chapter = -1;
  bool open = false;

  for (int i = 0, count = ChapterCount (); i < count; ++i)
  {
    chapter_info_s info;

    if (! ReadChapter (i, info))
      break;

    if (info.chapter != chapter)
    {
      if (open)
        ImGui::EndMenu ();

      chapter = info.chapter;
      open    = ImGui::BeginMenu (std::format ("Chapter {}", chapter).c_str ());
    }

    if (! open)
      continue;

    const std::string       name = ChapterName (info);
    const std::vector <int> list = ChapterCharacters (info);

    if (list.size () > 1)
    {
      if (ImGui::BeginMenu (name.c_str ()))
      {
        for (int c : list)
        {
          if (ImGui::MenuItem (chapter_characters [c]))
            RequestChapter (i, c);
        }

        ImGui::EndMenu ();
      }
    }

    else if (ImGui::MenuItem (name.c_str ()))
      RequestChapter (i, -1);
  }

  if (open)
    ImGui::EndMenu ();

  ImGui::EndMenu ();
}

// Game > Phases: a submenu per phase, one item per sub-phase (start point)
void
DrawPhaseMenu (void)
{
  const bool available = FindPhaseRequest ();

  if (! ImGui::BeginMenu ("Phases", available))
  {
    if (! available && ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
      SK_FAR_SetTooltip ("The phase request was not found in this build.");
    return;
  }

  ImGui::TextDisabled ("Starts a phase at one of its start points, as the debug build's Phase Jump did.");
  ImGui::TextDisabled ("Story progress, route and character stay as they are: start points of another");
  ImGui::TextDisabled ("route or character may not work. Before a save is loaded (the title screen),");
  ImGui::TextDisabled ("the route and character are taken from the newest save. Restart points are marked with *.");
  ImGui::Separator ();

  int  phase = -1;
  bool open  = false;

  for (int i = 0; i < static_cast <int> (std::size (phase_entries)); ++i)
  {
    const phase_entry_s& entry = phase_entries [i];

    if (entry.phase != phase)
    {
      if (open)
        ImGui::EndMenu ();

      phase = entry.phase;
      open  = ImGui::BeginMenu (std::format ("p{:03x}", phase).c_str ());
    }

    if (! open)
      continue;

    const std::string name =
      std::format ("{}{}{}##{}", entry.label, entry.restart ? " *" : "", entry.unused ? " (unused)" : "", i);

    if (ImGui::MenuItem (name.c_str (), entry.room))
      RequestPhase (i);
  }

  if (open)
    ImGui::EndMenu ();

  ImGui::EndMenu ();
}

// Debug Flags: the Debug Menu's FLAG TOOLS, without the Debug Menu
//
//  FLAG TOOLS reads a table of { name, description, group, bit, slot } (FAR's copy of it, with the
//    hidden flags added, once input.cpp installs it):
//      lookup by slot:  lea rax,[table+18h] | lea r9,[table end] | lea r15,[image] | cmp [rax],esi
//  Each flag is a bit in one of the game's flag groups (DBG, DBSTP, DBDISP, DBGRAPHIC, ...):
//    { char* name, uint32_t* words, int64 bits } at 18h each; bit 0 is the top bit of word 0.
//      flag display:    lea rax,[table+34h] | lea r11,[groups] | nop | mov ecx,[rax-20h] | movsxd rdx,[rax-24h]
//
//  What the menu does when a flag is picked (exe+8BAE3E in the Steam build), done here the same way:
//    * the bit is flipped; when it goes off, the same bit is cleared at [cleared + group * 10h]
//        lea rax,[cleared] | add rcx,rax | mov eax,r10d | not eax | and [r11+rcx],eax
//    * DBG bits F0h-F7h are the music switches: each sends its state's On or Off to the sound
//        engine; Pitch Shift Plus (F2h) and Minus (F3h) turn each other off first
//        xor edx,edx | lea rcx,["BGM_Sp_PitchShift_Off"] | call set_state | mov edx,[...] | sub edx,0F0h
//    * a "flags changed" bit is set:  or [changed],8000000h | mov [rsp+30h],r12 | mov edx,0Dh
//  The game's code reads the bits each frame, as with the menu.
constexpr const char* debug_flag_lookup_pattern =
  "48 8D 05 ?? ?? ?? ?? 4C 8D 0D ?? ?? ?? ?? 4C 8D 3D ?? ?? ?? ?? 39 30 74 0D FF C1 48 83 C0 20 49 3B C1 7C";
constexpr const char* debug_flag_groups_pattern =
  "48 8D 05 ?? ?? ?? ?? 4C 8D 1D ?? ?? ?? ?? 0F 1F 80 00 00 00 00 8B 48 E0 48 63 50 DC";
constexpr const char* debug_flag_cleared_pattern =
  "48 8D 05 ?? ?? ?? ?? 48 03 C8 41 8B C2 F7 D0 41 21 04 0B";
constexpr const char* debug_flag_music_pattern =
  "33 D2 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 42 8B 94 3F ?? ?? ?? ?? 81 EA F0 00 00 00";
constexpr const char* debug_flag_changed_pattern =
  "81 0D ?? ?? ?? ?? 00 00 00 08 4C 89 64 24 30 BA 0D 00 00 00";

using SoundSetState_pfn = void (__fastcall *)(const char* state, int unused);

struct debug_flag_group_s
{
  const char* name;
  uint32_t*   words;
  int64_t     bits;
};

struct debug_flag_entry_s
{
  const char* name;
  const char* desc;
  int32_t     group;
  int32_t     bit;
  int32_t     slot;
  int32_t     pad;
};

struct debug_flags_s
{
  bool                       tried   = false,
                             found   = false;
  uint8_t*                   lookup  = nullptr; // its lea operands follow FAR's copy of the table
  debug_flag_group_s*        groups  = nullptr;
  uint8_t*                   cleared = nullptr;
  volatile LONG*             changed = nullptr;
  SoundSetState_pfn          set_state = nullptr;

  struct flag_s
  {
    int         group, bit, slot;
    std::string name, help, group_name;
  };

  std::vector <flag_s>       flags;     // as listed, without the duplicate that pads FAR's copy
  size_t                     listed  = 0;
  std::string                text_file;
  std::string                filter;

  std::mutex                 lock;
  std::vector <int>          toggles;   // flags to flip on the game thread
} debug_flags;

// The music switches, DBG bits F0h-F7h: { On, Off }
constexpr const char* debug_flag_music [8][2] = {
  { "BGM_Sp_Holy_On",        "BGM_Sp_Holy_Off"        },
  { "BGM_Sp_Chorus_On",      "BGM_Sp_Chorus_Off"      },
  { "BGM_Sp_PitchShift_Plus", "BGM_Sp_PitchShift_Off" },
  { "BGM_Sp_PitchShift_Minus","BGM_Sp_PitchShift_Off" },
  { "BGM_Sp_TimeStretch_On", "BGM_Sp_TimeStretch_Off" },
  { "BGM_Sp_8bit_On",        "BGM_Sp_8bit_Off"        },
  { "BGM_Sp_Record_On",      "BGM_Sp_Record_Off"      },
  { "BGM_Sp_Vocal_On",       "BGM_Sp_Vocal_Off"       },
};

bool
InitDebugFlags (void)
{
  auto& d = debug_flags;

  if (std::exchange (d.tried, true))
    return d.found;

  uint8_t* lookup  = SK_FAR_Input_FindPattern ("Debug flag lookup",  debug_flag_lookup_pattern);
  uint8_t* groups  = SK_FAR_Input_FindPattern ("Debug flag groups",  debug_flag_groups_pattern);
  uint8_t* cleared = SK_FAR_Input_FindPattern ("Debug flag cleared", debug_flag_cleared_pattern);
  uint8_t* music   = SK_FAR_Input_FindPattern ("Debug flag music",   debug_flag_music_pattern);
  uint8_t* changed = SK_FAR_Input_FindPattern ("Debug flag changed", debug_flag_changed_pattern);

  if (lookup == nullptr || groups == nullptr || cleared == nullptr || music == nullptr || changed == nullptr)
  {
    SK_LOGi0 (L"Debug flags: FLAG TOOLS code not found");
    return false;
  }

  auto rel = [](uint8_t* at, int disp, int end) -> uint8_t*
  {
    int32_t d32 = 0;
    memcpy (&d32, at + disp, 4);
    return at + end + d32;
  };

  d.lookup    = lookup;
  d.groups    = reinterpret_cast <debug_flag_group_s *> (rel (groups, 10, 14));
  d.cleared   = rel (cleared, 3, 7);
  d.set_state = reinterpret_cast <SoundSetState_pfn> (rel (music, 10, 14));
  d.changed   = reinterpret_cast <volatile LONG *> (rel (changed, 2, 10)); // or [m32],imm32: disp ends 4 bytes before the end
  d.found     = true;

  SK_LOGi0 ( L"Debug flags: groups @ %p, cleared @ %p, sound state @ %p, changed @ %p",
               d.groups, d.cleared, d.set_state, d.changed );

  return true;
}

// The flag list: read from the table in use (FAR's copy, once input.cpp has installed it), names
//   and help lines in the game's language from the Debug Menu's own texts
void
ListDebugFlags (void)
{
  auto& d = debug_flags;

  auto rel = [](uint8_t* at, int disp, int end) -> uint8_t*
  {
    int32_t d32 = 0;
    memcpy (&d32, at + disp, 4);
    return at + end + d32;
  };

  auto* first = reinterpret_cast <const debug_flag_entry_s *> (rel (d.lookup, 3, 7)  - 0x18);
  auto* end   = reinterpret_cast <const debug_flag_entry_s *> (rel (d.lookup, 10, 14) - 0x18);

  const size_t count = static_cast <size_t> (end - first);

  if (count == d.listed || count == 0 || count > 256)
    return;

  const auto texts = LoadDebugMenuTexts (d.text_file);

  auto* image     = reinterpret_cast <const uint8_t *> (GetModuleHandleW (nullptr));
  auto  in_image  = [&](const void* p) { return p >= image && p < image + 0x4000000; };

  std::vector <debug_flags_s::flag_s> flags;

  for (size_t i = 0; i < count; ++i)
  {
    const auto& e = first [i];

    // Nine groups in the Steam build; anything else is not a flag
    if ( e.group < 0 || e.group > 15 || d.groups [e.group].words == nullptr ||
         d.groups [e.group].bits <= 0 || d.groups [e.group].bits > 1024 ||
         e.bit < 0 || e.bit >= d.groups [e.group].bits )
      continue;

    // FAR's copy ends with copies of the first entry, as padding
    if (std::any_of (flags.begin (), flags.end (), [&](const auto& f) { return f.group == e.group && f.bit == e.bit; }))
      continue;

    debug_flags_s::flag_s f;

    f.group      = e.group;
    f.bit        = e.bit;
    f.slot       = e.slot;
    f.group_name = d.groups [e.group].name != nullptr ? d.groups [e.group].name : std::format ("Group {}", e.group);

    const std::string name_label = std::format ("DBG_FLAG_0x{:02x}",      e.slot);
    const std::string help_label = std::format ("DBG_FLAG_HELP_0x{:02x}", e.slot);

    // The game's own entries name themselves in code; FAR's added ones (outside the image) in English
    if (auto it = texts.find (name_label); it != texts.end () && ! it->second.empty ())
      f.name = it->second;
    else if (e.name != nullptr)
      f.name = e.name;

    if (auto it = texts.find (help_label); it != texts.end () && ! it->second.empty ())
      f.help = it->second;
    else if (e.desc != nullptr && ! in_image (e.desc))
      f.help = e.desc;

    if (f.name.empty ())
      f.name = std::format ("{} bit {}", f.group_name, f.bit);

    flags.push_back (std::move (f));
  }

  d.flags  = std::move (flags);
  d.listed = count;

  SK_LOGi0 (L"Debug flags: %zu listed (%zu table entries), texts from %hs", d.flags.size (), count, d.text_file.c_str ());
}

bool
DebugFlagOn (const debug_flags_s::flag_s& f)
{
  __try
  {
    const uint32_t* words = debug_flags.groups [f.group].words;
    return (words [f.bit >> 5] & (0x80000000u >> (f.bit & 31))) != 0;
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Game thread: flip one flag as FLAG TOOLS does
void
ToggleDebugFlag (int group, int bit)
{
  auto& d = debug_flags;

  __try
  {
    uint32_t*      words = d.groups [group].words;
    const uint32_t mask  = 0x80000000u >> (bit & 31);
    const int      word  = bit >> 5;

    words [word] ^= mask;

    const bool on = (words [word] & mask) != 0;

    if (! on)
      *reinterpret_cast <uint32_t *> (d.cleared + group * 0x10 + word * 4) &= ~mask;

    if (group == 0 && bit >= 0xF0 && bit <= 0xF7)
    {
      const int music = bit - 0xF0;

      // Pitch Shift Plus and Minus: only one of them
      if ((words [7] & 0x3000) == 0x3000 && (bit == 0xF2 || bit == 0xF3))
      {
        words [7] &= ~(bit == 0xF2 ? 0x1000u : 0x2000u);

        d.set_state ("BGM_Sp_PitchShift_Off", 0);
      }

      d.set_state (debug_flag_music [music][on ? 0 : 1], 0);
    }

    InterlockedOr (d.changed, 0x08000000);

    SK_LOGi0 (L"Debug flag %hs bit %d %hs", d.groups [group].name, bit, on ? "on" : "off");
  }
  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    SK_LOGi0 (L"Debug flag %d:%d: exception while toggling", group, bit);
  }
}

void
QueueDebugFlag (int index)
{
  std::scoped_lock lock (debug_flags.lock);
  debug_flags.toggles.push_back (index);
}

void
DebugFlagsFrame (void)
{
  auto& d = debug_flags;

  std::vector <int> toggles;

  {
    std::scoped_lock lock (d.lock);
    toggles.swap (d.toggles);
  }

  for (const int packed : toggles)
    ToggleDebugFlag (packed >> 16, packed & 0xFFFF);
}

void
DrawDebugFlags (void)
{
  auto& d = debug_flags;

  if (! InitDebugFlags ())
  {
    ImGui::TextDisabled ("The Debug Menu's FLAG TOOLS were not found in this build.");
    return;
  }

  ListDebugFlags ();

  ImGui::TextWrapped ( "The Debug Menu's FLAG TOOLS, without opening the Debug Menu: each box flips its flag as "
                       "FLAG TOOLS does (on the game thread, at the next frame), including the music switches." );

  // (Each change sets a bit that the game's own test for saving asks.  The title screen clears it, and all flags with it)
  ImGui::TextWrapped ( "Once a flag has been changed, the game can't save until you return to the title screen, "
                       "which also turns all flags off." );

  if (! chapters.hooked)
    ImGui::TextColored (ImVec4 (1.0f, 0.6f, 0.3f, 1.0f), "The game's time step is not hooked: flags flip from this window instead.");

  ImGui::SetNextItemWidth (220.0f);
  char filter [64] = { };
  strncpy_s (filter, d.filter.c_str (), _TRUNCATE);

  if (ImGui::InputTextWithHint ("##FAR_FlagFilter", "Filter", filter, sizeof (filter)))
    d.filter = filter;

  ImGui::SameLine ();

  int on_count = 0;

  for (const auto& f : d.flags)
    on_count += DebugFlagOn (f) ? 1 : 0;

  ImGui::BeginDisabled (on_count == 0);

  if (ImGui::Button (std::format ("Turn All Off ({} on)", on_count).c_str ()))
  {
    for (int i = 0; i < static_cast <int> (d.flags.size ()); ++i)
    {
      if (DebugFlagOn (d.flags [i]))
      {
        const int packed = (d.flags [i].group << 16) | d.flags [i].bit;

        if (chapters.hooked) QueueDebugFlag (packed);
        else                 ToggleDebugFlag (d.flags [i].group, d.flags [i].bit);
      }
    }
  }

  ImGui::EndDisabled ();

  auto matches = [&](const debug_flags_s::flag_s& f)
  {
    if (d.filter.empty ())
      return true;

    auto has = [&](const std::string& text)
    {
      return std::search ( text.begin (), text.end (), d.filter.begin (), d.filter.end (),
                             [](char a, char b) { return std::tolower ((unsigned char) a) == std::tolower ((unsigned char) b); } )
             != text.end ();
    };

    return has (f.name) || has (f.help) || has (f.group_name);
  };

  if (! ImGui::BeginTable ("##FAR_DebugFlags", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                                   ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp))
    return;

  ImGui::TableSetupScrollFreeze (0, 1);
  ImGui::TableSetupColumn ("On",    ImGuiTableColumnFlags_WidthFixed, 28.0f);
  ImGui::TableSetupColumn ("Flag",  ImGuiTableColumnFlags_WidthStretch, 1.0f);
  ImGui::TableSetupColumn ("What it does", ImGuiTableColumnFlags_WidthStretch, 1.6f);
  ImGui::TableSetupColumn ("Group", ImGuiTableColumnFlags_WidthFixed, 110.0f);
  ImGui::TableHeadersRow ();

  for (int i = 0; i < static_cast <int> (d.flags.size ()); ++i)
  {
    const auto& f = d.flags [i];

    if (! matches (f))
      continue;

    ImGui::PushID (i);
    ImGui::TableNextRow ();

    ImGui::TableNextColumn ();

    if (bool on = DebugFlagOn (f); ImGui::Checkbox ("##on", &on))
    {
      if (chapters.hooked) QueueDebugFlag ((f.group << 16) | f.bit);
      else                 ToggleDebugFlag (f.group, f.bit);
    }

    ImGui::TableNextColumn ();
    ImGui::TextUnformatted (f.name.c_str ());

    ImGui::TableNextColumn ();
    ImGui::TextWrapped ("%s", f.help.c_str ());

    ImGui::TableNextColumn ();
    ImGui::TextDisabled ("%s %d", f.group_name.c_str (), f.bit);

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("FLAG TOOLS cell 0x%02X (row %d, column %d)", f.slot, f.slot / 16, f.slot % 16);

    ImGui::PopID ();
  }

  ImGui::EndTable ();
}

// FAR.Debug flag list [text] / flag <name|cell> [on|off]
std::string
DebugFlagCommand (const std::string& what, const std::string& state)
{
  auto& d = debug_flags;

  if (! InitDebugFlags ())
    return "The Debug Menu's FLAG TOOLS were not found in this build";

  ListDebugFlags ();

  auto lower = [](std::string text)
  {
    std::transform (text.begin (), text.end (), text.begin (), [](unsigned char c) { return (char) std::tolower (c); });
    return text;
  };

  if (what.empty () || what == "list")
  {
    const std::string needle = lower (state);
    std::string       out;

    for (const auto& f : d.flags)
    {
      if (! needle.empty () && lower (f.name + " " + f.help).find (needle) == std::string::npos)
        continue;

      out += std::format ("{} 0x{:02X} {:<28} {} ({} {})\n", DebugFlagOn (f) ? "[x]" : "[ ]", f.slot, f.name, f.help, f.group_name, f.bit);
    }

    return out.empty () ? "No flag matches" : out;
  }

  const debug_flags_s::flag_s* flag = nullptr;

  for (const auto& f : d.flags)
  {
    if (lower (f.name) == lower (what) || std::format ("0x{:02x}", f.slot) == lower (what))
    {
      flag = &f;
      break;
    }
  }

  if (flag == nullptr)
    return "No such flag: " + what + " (FAR.Debug flag list)";

  const bool on   = DebugFlagOn (*flag);
  const bool want = state == "on" ? true : state == "off" ? false : ! on;

  if (want == on)
    return std::format ("{} is already {}", flag->name, on ? "on" : "off");

  if (chapters.hooked) QueueDebugFlag ((flag->group << 16) | flag->bit);
  else                 ToggleDebugFlag (flag->group, flag->bit);

  return std::format ("{} turned {}", flag->name, want ? "on" : "off");
}

// The panels, each a window of its own, opened from the top bar's menu of its group
bool PanelAlways  (void) { return true;           }
bool PanelSources (void) { return tracker.hooked; }

struct panel_s
{
  const char* name;     // menu entry and console name
  const char* console;  // FAR.Debug panel <console>
  const char* group;    // the top bar's menu, from the first panel of a group on
  void      (*draw)      (void);
  bool      (*available) (void);
  const char* unavailable;
  ImVec2      size;     // its window, first use
  const char* title;    // its window's title, if not the name
} const panels [panel_count] =
{
  { "Settings",           "settings",  "Tracking", DrawSettings,              PanelAlways,              nullptr,                                                             { 520.0f, 300.0f }, "Tracking Settings" },
  { "Entities",           "entities",  nullptr,    DrawActorTable,            PanelAlways,              nullptr,                                                             { 900.0f, 420.0f } },
  { "Event Log",          "events",    nullptr,    DrawEvents,                PanelAlways,              nullptr,                                                             { 900.0f, 300.0f } },
  { "Spawn Sources",      "sources",   nullptr,    DrawSources,               PanelSources,             "The entity registration hook is not installed (pattern not found).", { 700.0f, 320.0f } },
  { "Enemies",            "enemies",   "World",    DrawEnemies,               PanelAlways,              nullptr,                                                             { 720.0f, 520.0f } },
  { "Scripts",            "scripts",   nullptr,    DrawScripts,               PanelAlways,              nullptr,                                                             { 800.0f, 420.0f } },
  { "Timeline",           "timeline",  "Timing",   DrawTimeline,              PanelAlways,              nullptr,                                                             { 1000.f, 460.0f } },
  { "Frame-Rate Compare", "compare",   nullptr,    DrawCompare,               PanelAlways,              nullptr,                                                             { 800.0f, 420.0f } },
  { "Save Data",          "save",      "Game",     DrawSaveData,              PanelAlways,              nullptr,                                                             { 520.0f, 460.0f } },
  { "Debug Flags",        "flags",     nullptr,    DrawDebugFlags,            PanelAlways,              nullptr,                                                             { 760.0f, 560.0f } },
  { "Manual Culling",     "culling",   nullptr,    SK_FAR_Culling_DrawWindow, SK_FAR_Culling_Available, "Manual culling was not found in this build.",                       { 620.0f, 480.0f } },
};

std::string
PanelWindowName (int panel)
{
  return std::format ( "FAR {}###FAR_Panel_{}", panels [panel].title != nullptr ? panels [panel].title : panels [panel].name,
                         panels [panel].console );
}

// Opens a panel's window, in front
void
ShowPanel (int panel)
{
  ui.tools = true;

  if (std::exchange (ui.windows [panel], true))
    ImGui::SetWindowFocus (PanelWindowName (panel).c_str ());
}

// The panels of one group, as entries that open and close their windows; false if it has none
void
DrawPanelItems (const char* group)
{
  bool in_group = false;

  for (int i = 0; i < panel_count; ++i)
  {
    const panel_s& panel = panels [i];

    if (panel.group != nullptr)
      in_group = (strcmp (panel.group, group) == 0);

    if (! in_group)
      continue;

    if (bool open = ui.windows [i]; ImGui::MenuItem (panel.name, nullptr, &open, panel.available ()))
    {
      if (open)
        ShowPanel (i);
      else
        ui.windows [i] = false;
    }

    if (panel.unavailable != nullptr && ! panel.available () && ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
      SK_FAR_SetTooltip ("%s", panel.unavailable);
  }
}

// What the tracker does, for the right end of the top bar
std::string
TrackerStatus (void)
{
  if (! tracker.enabled)
    return "tracking off";

  std::string status = std::format ("{} entities", tracker.actors.size ());

  if (tracker.game.have)
    status += std::format ("  |  {}{}", PhaseName (tracker.game.phase), tracker.game.loading ? ", loading" : "");

  if (tracker.recording)
    status += "  |  recording";

  if (tracker.capturing >= 0)
    status += std::format ("  |  capture {} {:.0f} s", tracker.capturing == 0 ? "A" : "B",
                             tracker.captures [tracker.capturing].time);
  else if (tracker.trigger.capture >= 0)
    status += std::format ("  |  capture {} armed", tracker.trigger.capture == 0 ? "A" : "B");

  if (! WriteWatchStatus ().empty ())
    status += "  |  write watch";

  return status;
}

// The debug tools' bar across the top of the screen, as a Mac's: the menus (FAR Debug, then one for each
//   group of panels and Tools), and on the right the pause controls and what the tracker does
void
DrawTopBar (ImGuiWindowFlags flags)
{
  const bool shown =
    ImGui::BeginViewportSideBar ( "##FAR_DebugBar", ImGui::GetMainViewport (), ImGuiDir_Up, ImGui::GetFrameHeight (),
                                    flags | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
                                            ImGuiWindowFlags_MenuBar );

  if (! (shown && ImGui::BeginMenuBar ()))
  {
    ImGui::End ();
    return;
  }

  if (ImGui::BeginMenu ("FAR Debug"))
  {
    if (bool on = menu_dbg.overlay; ImGui::MenuItem ("Menu Hit Boxes", nullptr, &on, menu_dbg.hooked_hits))
      menu_dbg.overlay = on;

    if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
      SK_FAR_SetTooltip ( menu_dbg.hooked_hits
        ? "Draws every box the menus tested the mouse against in the last frame (green: under the cursor), "
          "labelled with the code that asked, and the cursor as the menus see it.  Stays on with the control panel closed.\n"
          "Console: FAR.Debug hitboxes on|off, FAR.Debug hits (as text), FAR.Debug mouse / click."
        : "The menu hit test was not found in this build." );

    ImGui::Separator ();
    ImGui::MenuItem ("Keep Visible With the Control Panel Closed", nullptr, &ui.keep_visible);

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("The bar and the debug windows stay over the game but take no input until the control panel opens again.");

    ImGui::Separator ();

    bool any = ui.movie_player;

    for (const bool open : ui.windows)
      any |= open;

    if (ImGui::MenuItem ("Close All Windows", nullptr, false, any))
    {
      std::ranges::fill (ui.windows, false);
      ui.movie_player = false;
    }

    if (ImGui::MenuItem ("Close Debug Tools"))
      ui.tools = false;

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("Hides the bar and its windows; they open as they were again from the control panel's Debug Tools button.");

    ImGui::EndMenu ();
  }

  if (ImGui::BeginMenu ("Tracking"))
  {
    DrawPanelItems ("Tracking");

    ImGui::Separator ();

    if (bool on = tracker.enabled; ImGui::MenuItem ("Track Entities", nullptr, &on))
      SetTracking (on);

    ImGui::BeginDisabled (! tracker.enabled);

    if (bool on = tracker.recording; ImGui::MenuItem ("Record Matching Entities (CSV)", nullptr, &on))
      SetRecording (on);

    ImGui::Separator ();
    ImGui::MenuItem ("Log Game State",      nullptr, &tracker.log_game);
    ImGui::MenuItem ("Log Script Handlers", nullptr, &tracker.log_scripts);
    ImGui::MenuItem ("Log Signals",         nullptr, &tracker.log_signals);

    ImGui::Separator ();

    if (ImGui::MenuItem ("Stop Frame-Rate Capture", nullptr, false, tracker.capturing >= 0))
      StopCapture ();

    if (ImGui::MenuItem ("Disarm Capture Trigger", nullptr, false, tracker.trigger.capture >= 0))
    {
      tracker.trigger.capture = -1;
      AddEvent ("Frame-rate capture trigger disarmed");
    }

    if (ImGui::MenuItem ("Stop Write Watch", nullptr, false, ! WriteWatchStatus ().empty ()))
      StopWriteWatch ("by hand");

    ImGui::Separator ();

    if (ImGui::BeginMenu ("Dump to Log"))
    {
      if (ImGui::MenuItem ("Entities"))           DumpSnapshot ();
      if (ImGui::MenuItem ("Spawn Sources"))      DumpSources  ();
      if (ImGui::MenuItem ("Frame-Rate Compare")) DumpCompare  ();

      ImGui::EndMenu ();
    }

    if (ImGui::BeginMenu ("Clear"))
    {
      if (ImGui::MenuItem ("Events"))        tracker.events.clear ();
      if (ImGui::MenuItem ("Spawn Sources")) tracker.source_counts.clear ();
      if (ImGui::MenuItem ("Signals"))     { tracker.signal_counts.clear (); tracker.signal_log.clear (); }
      if (ImGui::MenuItem ("Peak Speeds"))
      {
        for (auto& [handle, actor] : tracker.actors)
          actor.peak = 0.0f;
      }

      ImGui::EndMenu ();
    }

    ImGui::EndDisabled ();
    ImGui::EndMenu     ();
  }

  if (ImGui::BeginMenu ("World"))
  {
    DrawPanelItems ("World");
    ImGui::EndMenu ();
  }

  if (ImGui::BeginMenu ("Timing"))
  {
    DrawPanelItems ("Timing");
    ImGui::EndMenu ();
  }

  if (ImGui::BeginMenu ("Game"))
  {
    DrawPanelItems ("Game");

    ImGui::Separator ();
    DrawChapterMenu  ();
    DrawPhaseMenu    ();

    ImGui::EndMenu ();
  }

  if (ImGui::BeginMenu ("Tools"))
  {
    ImGui::MenuItem ("Movie Player", nullptr, &ui.movie_player, SK_FAR_MoviePlayer_Available ());

    if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
      SK_FAR_SetTooltip ( SK_FAR_MoviePlayer_Available ()
        ? "Plays any of the game's pre-rendered movies from the title screen or the main menu, in a window of its own."
        : "Not in this version of the game (2021 and later only)." );

    ImGui::EndMenu ();
  }

  // On the right: Pause | Step | 10 - + Step N | Hold Scripts  running | Track Entities  what the tracker does,
  //   right-aligned by the width they took the frame before (the texts change length)
  static float right_width = 0.0f;

  ImGui::SameLine ();

  if (const float avail = ImGui::GetContentRegionAvail ().x; avail > right_width)
    ImGui::SetCursorPosX (ImGui::GetCursorPosX () + avail - right_width);

  const float right_x = ImGui::GetCursorScreenPos ().x;

  DrawPauseControls ();
  ImGui::Separator  ();

  if (bool on = tracker.enabled; ImGui::Checkbox ("Track Entities", &on))
    SetTracking (on);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("%s", track_entities_tip);

  ImGui::SameLine     ();
  ImGui::TextDisabled ("%s", TrackerStatus ().c_str ());

  right_width = ImGui::GetItemRectMax ().x - right_x + ImGui::GetStyle ().ItemSpacing.x * 2.0f;

  ImGui::EndMenuBar ();
  ImGui::End        ();
}

//////////////////////////////////////////////////////////////////////////////
// Motion log (debug): the animation blend's root motion sum (Steam 2026 exe+1AA5C0) for one blend
//   object, with each layer's frame, previous frame and weight, to logs\far_motion.csv.
//     Blend = [[player+860]+1C0], or [[player+860]+1A0] when that is 0.
//////////////////////////////////////////////////////////////////////////////
using BlendMotion_pfn = int (__fastcall *)(uintptr_t blend, float* out, void* arg);
      BlendMotion_pfn BlendMotion_Original = nullptr;

struct motion_log_s
{
  SRWLOCK                 lock   = SRWLOCK_INIT;
  FILE*                   csv    = nullptr;
  std::atomic <uintptr_t> blend  = 0;
  input_clock::time_point t0;
  double                  until  = 0.0;
  bool                    hooked = false;
} motion_log;

int
__fastcall
BlendMotion_Detour (uintptr_t blend, float* out, void* arg)
{
  const int ret = BlendMotion_Original (blend, out, arg);

  if (blend != motion_log.blend.load ())
    return ret;

  AcquireSRWLockExclusive (&motion_log.lock);

  if (motion_log.csv != nullptr)
  {
    const double t = InputSeconds (motion_log.t0);

    if (t > motion_log.until)
    {
      fclose (motion_log.csv);
      motion_log.csv   = nullptr;
      motion_log.blend = 0;
    }

    else
    {
      fprintf (motion_log.csv, "%.5f,%llu,%d,%.5f,%.5f,%.5f,%.4f", t,
               static_cast <unsigned long long> (SK_GetFramesDrawn ()), ret, out [0], out [1], out [2], out [12]);

      uintptr_t child = 0;
      SafeRead (blend + 0x10, &child, sizeof (child));

      for (int n = 0; child > 0x10000 && n < 6; ++n)
      {
        uintptr_t vtable = 0, motion = 0;
        float     weight = 0, frame = 0, prev = 0, length = 0;
        uint32_t  flags  = 0;

        SafeRead (child,         &vtable, sizeof (vtable));
        SafeRead (child + 0x150, &weight, sizeof (weight));
        SafeRead (child + 0x158, &flags,  sizeof (flags));
        SafeRead (child + 0x160, &frame,  sizeof (frame));
        SafeRead (child + 0x164, &prev,   sizeof (prev));
        SafeRead (child + 0x174, &length, sizeof (length));
        SafeRead (child + 0x118, &motion, sizeof (motion));

        float blend_in [4] = { };                                // blend-in weight, elapsed, -, step
        SafeRead (child + 0x184, blend_in, sizeof (blend_in));

        char name [17] = { };                                    // the animation, e.g. 0554
        SafeRead (child + 0x38, name, 16);

        for (char& c : name)
          if (c != '\0' && ! isalnum (static_cast <unsigned char> (c)) && c != '_') c = '?';

        fprintf (motion_log.csv, ",%llX,%llX,%s,%.4f,%X,%.4f,%.4f,%.3f,%.4f,%.4f,%.5f",
                 static_cast <unsigned long long> (child  & 0xFFFFFF),
                 static_cast <unsigned long long> (vtable - tracker.exe_base), name,
                 weight, flags, frame, prev, length, blend_in [0], blend_in [1], blend_in [3]);

        (void)motion;

        uintptr_t next = 0;
        SafeRead (child + 0x28, &next, sizeof (next));
        child = next;
      }

      fputc ('\n', motion_log.csv);
    }
  }

  ReleaseSRWLockExclusive (&motion_log.lock);

  return ret;
}

std::string
StartMotionLog (uintptr_t blend, double seconds)
{
  static const uint8_t head [] = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10,
                                   0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x70 };

  auto* fn = reinterpret_cast <uint8_t *> (tracker.exe_base + 0x1AA5C0);

  if (! motion_log.hooked)
  {
    if (tracker.exe_base == 0 || memcmp (fn, head, sizeof (head)) != 0)
      return "motion log: the blend function is not at exe+1AA5C0 (Steam 2026 only)";

    if (MH_OK != SK_CreateFuncHook ( L"NieR:Automata Blend Motion (debug)", fn, BlendMotion_Detour,
                                       static_cast_p2p <void> (&BlendMotion_Original) ))
      return "motion log: hook failed";

    MH_QueueEnableHook (fn);
    SK_ApplyQueuedHooks ();

    motion_log.hooked = true;
  }

  AcquireSRWLockExclusive (&motion_log.lock);

  if (motion_log.csv != nullptr)
    fclose (motion_log.csv);

  const std::wstring path =
    std::wstring (SK_GetConfigPath ()) + LR"(logs\far_motion.csv)";

  motion_log.csv   = _wfsopen (path.c_str (), L"w", _SH_DENYWR);
  motion_log.t0    = input_clock::now ();
  motion_log.until = seconds;
  motion_log.blend = blend;

  if (motion_log.csv != nullptr)
    fputs ("t,frame,ret,dx,dy,dz,wsum,layers (child,vtable,name,weight,flags,frame,prev,length,blend-in weight,elapsed,step)...\n", motion_log.csv);

  ReleaseSRWLockExclusive (&motion_log.lock);

  return motion_log.csv != nullptr ? std::format ("motion log: blend {:X} for {:.0f} s to logs\\far_motion.csv", blend, seconds)
                                   : "motion log: could not open logs\\far_motion.csv";
}

} // namespace

// For FAR's other files: find the camera (once, not while another thread reads it), then read it
bool
SK_FAR_Game_FindCamera (void)
{
  AutoplayFind ();

  return autoplay.camera != nullptr;
}

bool
SK_FAR_Game_Camera (float cam [3], float look [3])
{
  return AutoplayCamera (cam, look);
}

std::wstring
SK_FAR_DebugTools_SaveFolder (void)
{
  return SaveFolder ();
}

bool SK_FAR_DebugTools_ReplayActive  (void)     { return ReplayActive  ();     }
bool SK_FAR_DebugTools_ReplayKeyHeld (int vKey) { return ReplayKeyHeld (vKey); }


// The Debug Tools section: the overlays, the tools themselves where the game version has them, and the
//   sections of settings few need to change (Frame Rate: game.cpp, Game Bug Fixes: bug_fixes.cpp,
//     Gameplay Tweaks: input.cpp, LOD Culling: culling.cpp); true if one changed
bool
SK_FAR_DebugTools_ControlPanel (void)
{
  if (! SK_FAR_AdvancedHeader ("Debug Tools"))
    return false;

  bool changed = false;

  ImGui::TreePush ("");

  if (game_state.patchable)
  {
    // What each frame's CPU and GPU time goes to, live (perf_overlay.cpp)
    if (ImGui::Checkbox ("Show Performance Overlay", &__FAR_PerfOverlay))
    {
      changed = true;

      far_perf_overlay->store (__FAR_PerfOverlay);
    }

    if (ImGui::IsItemHovered ())
    {
      SK_FAR_SetTooltip ( "A window with what each frame's time goes to, live: the CPU's (the render thread's "
                          "frame by phase: the game logic, the update, the draw calls, the present) and the "
                          "GPU's (by group: shadows, the scene, volumetric lighting...), with the "
                          "costliest GPU passes and a history of the last frames.  With the control panel "
                          "open, the mouse on a frame in the history shows it and a click holds it; the "
                          "worst frame of the last 5 seconds is marked.\n\n"
                          "While it is shown every frame is timed, which costs about 0.1 ms a frame (2-3 %% "
                          "of 210 FPS at 3840x2160)." );
    }
  }

  if (tracker.found)
  {
    // What the game did when (event_timeline.cpp)
    if (ImGui::Checkbox ("Show Event Timeline", &__FAR_EventTimeline))
    {
      changed = true;

      far_event_timeline->store (__FAR_EventTimeline);
    }

    if (ImGui::IsItemHovered ())
    {
      SK_FAR_SetTooltip ( "A strip over the bottom of the screen with what the game did when: story phases, "
                          "cutscenes and movies, scripts, signals, enemies and their deaths, menus, loading, "
                          "slow time and long frames.  It helps to find out why something went wrong, such as a "
                          "cutscene that did not play or a script that waits forever.\n\n"
                          "It also points out what may have gone wrong because of the frame rate: signals a script "
                          "missed, and scripts and cutscenes that take another time than at 60 FPS (once it has seen "
                          "them at 60 FPS too).\n\n"
                          "It records from when it is turned on and keeps the last 10 minutes.  With the control "
                          "panel open, drag it to look back, turn the mouse wheel over it to zoom, and click an "
                          "event to mark its start and end in every lane." );
    }
  }

  // What each pixel reads, as colours over the screen (shadows.cpp, reflections.cpp); not saved
  if (! game_state.is2017 ())
  {
    ImGui::Checkbox ("Show Shadow Cascades", &__FAR_ShadowCascadeOverlay);

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("Colours the screen by the shadow cascade each pixel reads: red, green, blue "
                         "and yellow for the 1st to the 4th (the nearest to the farthest), mixed where one fades "
                         "into the next, darker in shadow, as Sun Shadow Cascades picks them. Not saved.");

    ImGui::Checkbox ("Show Reflection Cubes", &__FAR_ReflectionCubeOverlay);

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("Colours the screen by the reflection cube each pixel reads, the cube the game "
                         "picks for each pixel from the level's box-shaped volumes (what Global Illumination "
                         "Quality trims): mixed where two blend, darker outside every volume, white lines "
                         "where the cube changes. The legend lists the cubes and how much of the screen each "
                         "lights. Not saved.");

    if (__FAR_ReflectionCubeOverlay || __FAR_ReflectionCubeSolo >= 0)
    {
      ImGui::TreePush ("");

      if (__FAR_ReflectionCubeOverlay)
      {
        ImGui::RadioButton ("Cube Each Pixel Reads",   &__FAR_ReflectionCubeView, 0);
        ImGui::SameLine    ();
        ImGui::RadioButton ("Volumes Each Tile Tests", &__FAR_ReflectionCubeView, 1);

        if (ImGui::IsItemHovered ())
          SK_FAR_SetTooltip ("Colours each 32 x 18 pixel tile by the volumes FAR's tiled pass (Faster "
                             "Reflection Cubes) tests there; the game's pass tests every slot. White marks a pixel "
                             "where the game's pass and FAR's differ (FAR.ReflectionCubeView). Not saved.");
      }

      ImGui::SliderInt ( "Every Pixel Reads Cube", &__FAR_ReflectionCubeSolo, -1, 127,
                           __FAR_ReflectionCubeSolo < 0 ? "The game's choice" : "%d" );

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("Every pixel reads this one cube instead of the ones the game picks for it, "
                           "to see what the choice changes on screen (FAR.ReflectionCubeSolo). Not saved.");

      ImGui::TreePop ();
    }
  }

  if (tracker.found)
  {
    if (ImGui::Button (ui.tools ? "Close Debug Tools" : "Open Debug Tools"))
      ui.tools = ! ui.tools;

    ImGui::SameLine ();

    {
      std::scoped_lock lock (tracker.lock);

      if (tracker.enabled)
        ImGui::Text ("Tracking %zu entities", tracker.actors.size ());
      else
        ImGui::TextDisabled ("Entity tracking is off");
    }
  }

  changed |= SK_FAR_FrameRate_DrawSettings ();
  changed |= SK_FAR_BugFixes_ControlPanel ();
  changed |= SK_FAR_Input_TweaksControlPanel ();
  changed |= SK_FAR_Culling_DrawSettings ();

  ImGui::TreePop ();

  return changed;
}

// Every frame (SK's plug-in window hook), whether or not the control panel is open
void
SK_FAR_DebugTools_DrawWindows (bool control_panel_open)
{
  // An overlay, not a window: drawn whether or not the debug tools are open
  DrawMenuOverlay ();

  if (! (tracker.found && ui.tools))
    return;

  if (! (control_panel_open || ui.keep_visible))
    return;

  const ImGuiWindowFlags flags =
    control_panel_open ? ImGuiWindowFlags_None
                       : ImGuiWindowFlags_NoInputs;

  std::scoped_lock lock (tracker.lock);

  // The bar across the top: menus, pause controls, the tracker's status
  DrawTopBar (flags);

  if (! ui.tools) // closed from the bar
    return;

  // Each open panel in its window; the first time, stepped down from the top left, below the bar
  const ImGuiViewport* viewport = ImGui::GetMainViewport ();
  const float          step     = ImGui::GetFrameHeightWithSpacing () * 1.5f;

  for (int i = 0; i < panel_count; ++i)
  {
    if (! (ui.windows [i] && panels [i].available ()))
      continue;

    ImGui::SetNextWindowPos  ( ImVec2 (viewport->WorkPos.x + step * static_cast <float> (1 + i),
                                       viewport->WorkPos.y + step * static_cast <float> (1 + i)), ImGuiCond_FirstUseEver );
    ImGui::SetNextWindowSize (panels [i].size, ImGuiCond_FirstUseEver);

    bool open = true;

    if (ImGui::Begin (PanelWindowName (i).c_str (), &open, flags))
      panels [i].draw ();

    ImGui::End ();

    if (! open)
      ui.windows [i] = false;
  }

  // Tools
  if (ui.movie_player)
    SK_FAR_MoviePlayer_Window (&ui.movie_player, flags);
}


//////////////////////////////////////////////////////////////////////////////
// FAR.Debug console command: the debug tools without the UI (for automation,
//   e.g. through Special K's console or the sk-devtools sk_run tool)
//////////////////////////////////////////////////////////////////////////////
namespace
{

bool
ParseOnOff (const std::string& arg, bool current)
{
  if (arg == "on"  || arg == "1" || arg == "true")  return true;
  if (arg == "off" || arg == "0" || arg == "false") return false;

  return ! current; // toggle
}

std::string WriteWatchStatus (void); // with the write watch, below

std::string
Status (void)
{
  std::string out =
    std::format ( "tracking {}, {} entities, frame {}, filter '{}' (only matching {}), watch '{}', fast {:.0f} u/s, recording {}, spawn hook {}",
                    tracker.enabled ? "on" : "off", tracker.actors.size (), tracker.frame,
                    tracker.filter, tracker.only_matching ? "on" : "off", tracker.fields,
                    tracker.fast_speed, tracker.recording ? "on" : "off", tracker.hooked ? "on" : "off" );

  const auto& game = tracker.game;

  if (game.have)
    out += std::format ( "; game {}{}, time step {:.3f} (x{:.2f} {})", PhaseName (game.phase),
                           game.loading ? " loading" : "", game.time_step, game.time_scale, SpeedName (game.speed) );

  out += std::format ( "; logs game {} scripts {} signals {}; {} script triggers ({} running), {} signal names",
                         tracker.log_game ? "on" : "off", tracker.log_scripts ? "on" : "off", tracker.log_signals ? "on" : "off",
                         tracker.scripts.size (),
                         std::count_if (tracker.scripts.begin (), tracker.scripts.end (), [](const auto& kv) { return kv.second.t.busy; }),
                         tracker.signal_counts.size () );

  for (int i = 0; i < 2; ++i)
  {
    const auto& c = tracker.captures [i];

    out += std::format ( "; capture {} {}{:.1f} s {} frames{}{}", i == 0 ? "A" : "B", c.active ? "recording " : "",
                           c.time, c.frames, c.time > 0.0 ? std::format (" {:.1f} FPS", c.frames / c.time) : "",
                           c.cause.empty () ? "" : " (" + c.cause + ")" );

    if (c.active && c.stop_kind >= 0)
      out += std::format (" until {}{}{}", trigger_kind_names [c.stop_kind], c.stop_text.empty () ? "" : " ", c.stop_text);

    if (c.done && ! c.end.empty ())
      out += " stopped by " + c.end;
  }

  out += "; trigger " + TriggerText ();

  out += WriteWatchStatus ();
  out += "; " + PauseStatus ();

  return out;
}

// ---------------------------------------------------------------------------
// Write watch: a hardware data breakpoint (DR0, 4 bytes, writes) on one field
// of one actor, set on every thread of the game. A vectored handler counts
// the writes per instruction and caller (the frame after the writing one),
// the largest change each made and the stack of its first hit. Threads created
// later are not covered.
// ---------------------------------------------------------------------------

struct write_hit_s
{
  std::atomic <uintptr_t> rip      { 0 };
  std::atomic <uintptr_t> caller   { 0 };
  std::atomic <LONG>      count    { 0 };
  std::atomic <float>     max_step { 0.0f };
  std::atomic <uint64_t>  first    { 0 };
  std::atomic <uint64_t>  last     { 0 };
  void*                   stack [12] = { };
  std::atomic <USHORT>    frames   { 0 };
};

struct write_watch_s
{
  std::atomic <uintptr_t> addr    { 0 };
  std::atomic <float>     prev    { 0.0f };
  std::atomic <uint64_t>  frame   { 0 };
  PVOID                   veh     = nullptr;
  uint32_t                handle  = 0;
  uint32_t                offset  = 0;
  double                  until   = 0.0;
  int                     threads = 0;
  bool                    reads   = false;  // trap reads as well (RW = 11), not only writes
  std::string             label;
  write_hit_s             hits [64];
} write_watch;

LONG
WINAPI
WriteWatch_Handler (EXCEPTION_POINTERS* ep)
{
  if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP)
    return EXCEPTION_CONTINUE_SEARCH;

  CONTEXT* ctx = ep->ContextRecord;

  if ((ctx->Dr6 & 1) == 0)
    return EXCEPTION_CONTINUE_SEARCH;

  ctx->Dr6 = 0;

  const uintptr_t addr = write_watch.addr.load ();

  // An access watch traps this handler's own reads of the address (and of anything that touches it):
  //   those nested traps are ours, not the game's
  static thread_local bool inside = false;

  if (addr == 0 || inside)
    return EXCEPTION_CONTINUE_EXECUTION;

  struct inside_s { inside_s () { inside = true; } ~inside_s () { inside = false; } } guard;

  // Data breakpoints trap after the write: ExceptionAddress is the next instruction
  const uintptr_t rip   = reinterpret_cast <uintptr_t> (ep->ExceptionRecord->ExceptionAddress);
  float           value = 0.0f;

  if (! write_watch.reads)
    SafeRead (addr, &value, sizeof (value));

  const float step  = write_watch.reads ? 0.0f : fabsf (value - write_watch.prev.exchange (value));
  const auto  frame = write_watch.frame.load ();

  // The caller: the frame after the writing instruction's own frame in this stack
  void*      stack [12] = { };
  const auto depth      = RtlCaptureStackBackTrace (0, 12, stack, nullptr);
  uintptr_t  caller     = 0;

  for (USHORT i = 0; i + 1 < depth; ++i)
  {
    if (reinterpret_cast <uintptr_t> (stack [i]) == rip)
    {
      caller = reinterpret_cast <uintptr_t> (stack [i + 1]);
      break;
    }
  }

  // Each slot is claimed once (rip, then caller); a slot being claimed by another thread is skipped
  for (auto& hit : write_watch.hits)
  {
    uintptr_t expected = 0;

    if (hit.rip.load () == 0 && hit.rip.compare_exchange_strong (expected, rip))
      hit.caller = caller;

    else if (hit.rip.load () != rip || hit.caller.load () != caller)
      continue;

    if (hit.count.fetch_add (1) == 0)
    {
      hit.first  = frame;
      hit.frames = depth;
      memcpy (hit.stack, stack, sizeof (stack));
    }

    hit.last = frame;

    for (float old = hit.max_step.load (); step > old && ! hit.max_step.compare_exchange_weak (old, step); )
      ;

    break;
  }

  return EXCEPTION_CONTINUE_EXECUTION;
}

struct dr_request_s { uintptr_t addr; int threads; bool reads; };

// Runs on its own thread, so that every game thread (the caller's too) can be suspended
DWORD
WINAPI
WriteWatch_SetThreads (LPVOID param)
{
  auto* req = static_cast <dr_request_s *> (param);

  HANDLE snap = CreateToolhelp32Snapshot (TH32CS_SNAPTHREAD, 0);

  if (snap == INVALID_HANDLE_VALUE)
    return 0;

  THREADENTRY32 te = { sizeof (te) };

  const DWORD pid  = GetCurrentProcessId (),
              self = GetCurrentThreadId  ();

  for (BOOL ok = Thread32First (snap, &te); ok; ok = Thread32Next (snap, &te))
  {
    if (te.th32OwnerProcessID != pid || te.th32ThreadID == self)
      continue;

    HANDLE thread = OpenThread (THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);

    if (thread == nullptr)
      continue;

    if (SuspendThread (thread) != static_cast <DWORD> (-1))
    {
      CONTEXT ctx      = { };
      ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;

      if (GetThreadContext (thread, &ctx))
      {
        // DR0 only: L0 (bit 0), RW0 = 01 write or 11 read/write (bits 16-17), LEN0 = 11 four bytes (bits 18-19)
        ctx.Dr7 &= ~static_cast <DWORD64> (0xF0003);

        if (req->addr != 0)
        {
          ctx.Dr0  = req->addr;
          ctx.Dr7 |= 1 | ((req->reads ? 3 : 1) << 16) | (3 << 18);
        }
        else
          ctx.Dr0 = 0;

        ctx.Dr6 = 0;

        if (SetThreadContext (thread, &ctx))
          req->threads++;
      }

      ResumeThread (thread);
    }

    CloseHandle (thread);
  }

  CloseHandle (snap);

  return 0;
}

int
WriteWatch_Apply (uintptr_t addr)
{
  dr_request_s req = { addr, 0, write_watch.reads };

  HANDLE worker = CreateThread (nullptr, 0, WriteWatch_SetThreads, &req, 0, nullptr);

  if (worker != nullptr)
  {
    WaitForSingleObject (worker, 5000);
    CloseHandle (worker);
  }

  return req.threads;
}

void
DumpWriteWatch (void)
{
  std::vector <const write_hit_s *> hits;

  for (const auto& hit : write_watch.hits)
  {
    if (hit.rip.load () != 0)
      hits.push_back (&hit);
  }

  std::sort (hits.begin (), hits.end (), [](auto* a, auto* b) { return a->count.load () > b->count.load (); });

  AddEvent (std::format ("{}  {} ({} {})", write_watch.reads ? "ACCESSES" : "WRITES", write_watch.label,
                           hits.size (), write_watch.reads ? "instructions, reads and writes" : "writers"));

  for (const auto* hit : hits)
  {
    std::string stack;

    // Skip this handler and the exception dispatcher: start at the first frame in the game
    for (USHORT i = 0, shown = 0; i < hit->frames && shown < 6; ++i)
    {
      const std::string frame = FormatFrame (hit->stack [i]);

      if (shown == 0 && frame.rfind ("exe+", 0) != 0)
        continue;

      stack += (shown++ == 0 ? "" : " <- ") + frame;
    }

    AddEvent (std::format ("  after {:<12} {:7} hits, frames {}-{}, max change {:.3f}   stack {}",
                             FormatFrame (reinterpret_cast <void *> (hit->rip.load ())), hit->count.load (),
                             hit->first.load (), hit->last.load (), hit->max_step.load (), stack));
  }
}

void
StopWriteWatch (const char* why)
{
  if (write_watch.addr.load () == 0)
    return;

  WriteWatch_Apply (0);
  write_watch.addr = 0;

  AddEvent (std::format ("Write watch stopped ({})", why));
  DumpWriteWatch ();
}

std::string
StartWriteWatch (uint32_t handle, uint32_t offset, double seconds, bool reads = false, bool in_exe = false)
{
  auto it = tracker.actors.find (handle);

  if ((! in_exe) && (it == tracker.actors.end () || it->second.obj == 0))
    return std::format ("No tracked entity with handle {:08X}", handle);

  StopWriteWatch ("replaced");

  if (write_watch.veh == nullptr)
    write_watch.veh = AddVectoredExceptionHandler (1, WriteWatch_Handler);

  for (auto& hit : write_watch.hits)
  {
    hit.rip = 0; hit.caller = 0; hit.count = 0; hit.max_step = 0.0f; hit.first = 0; hit.last = 0; hit.frames = 0;
  }

  // in_exe: a static in the game's image (exe+offset), for globals such as the random seed
  const uintptr_t addr = in_exe ? reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr)) + offset
                                : it->second.obj + offset;
  float           value = 0.0f;

  SafeRead (addr, &value, sizeof (value));

  write_watch.prev   = value;
  write_watch.frame  = tracker.frame;
  write_watch.handle = handle;
  write_watch.offset = offset;
  write_watch.until  = tracker.time + (seconds > 0.0 ? seconds : 30.0);
  write_watch.label  = in_exe ? std::format ("exe+{:X}", offset)
                              : std::format ("{} <{}> {:08X} +{:X}", Label (it->second), it->second.type, handle, offset);
  write_watch.addr   = addr;
  write_watch.reads  = reads;

  write_watch.threads = WriteWatch_Apply (addr);

  AddEvent (std::format ("{} watch on {} ({} threads, {:.0f} s)", reads ? "Access" : "Write", write_watch.label,
                           write_watch.threads, write_watch.until - tracker.time));

  return { };
}

std::string
WriteWatchStatus (void)
{
  if (write_watch.addr.load () == 0)
    return { };

  return std::format ("; write watch {} ({} threads, {:.0f} s left)", write_watch.label, write_watch.threads,
                        write_watch.until - tracker.time);
}

void
UpdateWriteWatch (void)
{
  if (write_watch.addr.load () == 0)
    return;

  write_watch.frame = tracker.frame;

  if (tracker.time > write_watch.until)
    StopWriteWatch ("time limit");

  else if (write_watch.handle != 0 && ! tracker.actors.contains (write_watch.handle))
    StopWriteWatch ("entity gone");
}

// FAR.Debug objlog <handle> [<size hex, default 30000>] [for <s>] [resets] [all] | objlog stop
//
//   Every frame, compares one actor's object with the frame before and writes each 4-byte value that
//     changed between two small integers (-65536 .. 65536: states, motion and sequence numbers, frame
//       counters; floats and pointers left out) to logs\far_objlog.csv: time,frame,offset,old,new.
//         With "resets", instead every value that changed to or from 0 (timers restarting, as floats:
//           old and new are then the raw bits). With "all", every value that changed (floats too,
//             as raw bits). Run it at 60 and at 120 FPS over the same part of a fight to see which
//               steps differ.
//
// FAR.Debug objlog type <class> [<size hex>] [for <s>] [resets] [all]
//
//   The same, started on the next spawn of an actor of that class (its type, e.g.
//     BehaviorFlightUnit), so it covers the actor from its first frame.
struct obj_log_s
{
  uint32_t               handle = 0;
  uintptr_t              obj    = 0;
  uint32_t               size   = 0;
  double                 start  = 0.0;
  double                 until  = 0.0;
  uint64_t               lines  = 0;
  bool                   resets = false;
  bool                   all    = false;
  FILE*                  csv    = nullptr;

  struct {
    std::string          type;     // empty: not armed
    uint32_t             size     = 0x30000;
    double               seconds  = 30.0;
    bool                 resets   = false;
    bool                 all      = false;
  } armed;
  std::vector <int32_t>  prev;
  std::vector <int32_t>  now;
} obj_log;

void
StopObjLog (const char* why)
{
  if (obj_log.csv == nullptr)
    return;

  fclose (obj_log.csv);
  obj_log.csv = nullptr;

  AddEvent (std::format ("Object log stopped ({}): {} changes in logs\\far_objlog.csv", why, obj_log.lines));
}

bool
ReadObjLog (std::vector <int32_t>& into)
{
  // Page by page: the end of a big read can run past the object's allocation
  bool any = false;

  for (uint32_t at = 0; at < obj_log.size; at += 0x1000)
  {
    const uint32_t len = std::min (0x1000u, obj_log.size - at);

    if (SafeRead (obj_log.obj + at, reinterpret_cast <uint8_t *> (into.data ()) + at, len))
      any = true;
    else
      memset (reinterpret_cast <uint8_t *> (into.data ()) + at, 0, len);
  }

  return any;
}

std::string
StartObjLog (uint32_t handle, uint32_t size, double seconds, bool resets, bool all)
{
  auto it = tracker.actors.find (handle);

  if (it == tracker.actors.end () || it->second.obj == 0)
    return std::format ("No tracked entity with handle {:08X}", handle);

  StopObjLog ("replaced");

  const std::wstring path = std::wstring (SK_GetConfigPath ()) + LR"(logs\far_objlog.csv)";

  obj_log.csv = _wfsopen (path.c_str (), L"w", _SH_DENYWR);

  if (obj_log.csv == nullptr)
    return "Could not open logs\\far_objlog.csv";

  obj_log.handle = handle;
  obj_log.obj    = it->second.obj;
  obj_log.size   = (std::max (0x100u, std::min (size, 0x80000u)) + 3) & ~3u;
  obj_log.start  = tracker.time;
  obj_log.until  = tracker.time + (seconds > 0.0 ? seconds : 30.0);
  obj_log.lines  = 0;
  obj_log.resets = resets;
  obj_log.all    = all;
  obj_log.prev.assign (obj_log.size / 4, 0);
  obj_log.now .assign (obj_log.size / 4, 0);

  ReadObjLog (obj_log.prev);

  fputs ("time,frame,offset,old,new\n", obj_log.csv);

  AddEvent (std::format ("Object log on {} <{}> {:08X}, {:X} bytes, {:.0f} s", Label (it->second), it->second.type,
                           handle, obj_log.size, obj_log.until - tracker.time));

  return { };
}

void
ObjLogOnSpawn (uint32_t handle, const char* type)
{
  if (obj_log.armed.type.empty () || _stricmp (obj_log.armed.type.c_str (), type) != 0)
    return;

  const auto armed = obj_log.armed;
  obj_log.armed.type.clear ();

  const std::string error = StartObjLog (handle, armed.size, armed.seconds, armed.resets, armed.all);

  if (! error.empty ())
    AddEvent ("Object log on spawn of " + armed.type + ": " + error);
}

void
UpdateObjLog (void)
{
  if (obj_log.csv == nullptr)
    return;

  if (tracker.time > obj_log.until)
    return StopObjLog ("time limit");

  if (! tracker.actors.contains (obj_log.handle))
    return StopObjLog ("entity gone");

  if (! ReadObjLog (obj_log.now))
    return;

  const double t = tracker.time - obj_log.start;

  for (size_t i = 0; i < obj_log.now.size (); ++i)
  {
    const int32_t a = obj_log.prev [i],
                  b = obj_log.now  [i];

    const bool wanted = obj_log.all    ? true                   :
                        obj_log.resets ? (a == 0 || b == 0)
                                       : (a >= -65536 && a <= 65536 && b >= -65536 && b <= 65536);

    if (a != b && wanted)
    {
      fprintf (obj_log.csv, "%.4f,%llu,%zX,%d,%d\n", t, tracker.frame, i * 4, a, b);
      obj_log.lines++;
    }
  }

  obj_log.prev.swap (obj_log.now);
}

// FAR.Debug arcade sweep <first> <last> [seconds] | arcade stop | arcade status
//
//   Plays each Arcade (Training) hacking game twice, at 60 then 120 FPS, with capture A / B armed
//     on the stage's spawn, and logs the comparison. Starts from the Training list (opened by
//     hand), with the player invulnerable during the capture, then not, so the game ends.
//     Steps: S (down) / W (up) to the game, Enter, click "Yes"; the game is over when its
//     HackingCelestialSphere actor is gone (every game has one; the stage class varies).
const char* arcade_list_pattern =
  "48 83 EC 38 48 C7 44 24 20 FE FF FF FF 48 8D 05 ?? ?? ?? ?? 48 89 05 ?? ?? ?? ?? "
  "48 8D 05 ?? ?? ?? ?? 48 89 05 ?? ?? ?? ?? 48 8D 0D";

struct arcade_sweep_s
{
  enum step_e { off, settle, select, confirm, yes, running, ending };

  int      step     = off;
  int      game     = 0;   // list index (game number - 1)
  int      last     = 0;
  int      run      = 0;   // 0: 60 FPS (A), 1: 120 FPS (B)
  int      assumed  = 0;   // selection when the list is not found
  double   seconds  = 15.0;
  double   wait     = 0.0; // next step not before
  double   deadline = 0.0;
  bool     searched = false;
  const volatile int32_t* list = nullptr; // +0x20 top, +0x24 count, +0x28 selection
  int      done     = 0;
  int      retries  = 0;   // missed Enter / "Yes" clicks for this run
} arcade;

bool
StageAlive (void)
{
  for (const auto& [handle, actor] : tracker.actors)
    if (strstr (actor.type, "BehaviorHackingCelestialSphere") != nullptr)
      return true;

  return false;
}

void
SetInvulnerable (bool on)
{
  const auto& g = SK_FAR_Game_Globals ();

  if (g.flags == nullptr)
    return;

  auto* word = const_cast <volatile uint32_t *> (g.flags + 1); // DBG #49: player ignores damage

  if (on) *word |=  0x4000;
  else    *word &= ~0x4000U;
}

void
SetTargetFPS (int fps)
{
  // (What FAR puts back after a load, else 60 again as soon as a hacking game starts)
  config.render.framerate.target_fps = static_cast <float> (fps);

  SK_GetCommandProcessor ()->ProcessCommandLine (std::format ("TargetFPS {}", fps).c_str ());
}

//////////////////////////////////////////////////////////////////////////////
// Enemy frame-rate sweep (debug): every enemy variant of the Debug Menu's list, spawned 20 at a time in a
//   ring around the player (10 for the Goliaths and the Multi-tier), while the frame limit switches between
//     60 and 120 FPS every few seconds.
//       On a fixed 20 Hz real-time grid, every 4-byte field of every actor that appeared with them (the enemies,
//         their weapons, bullets, effects) is compared with its last sample: the summed change per second, per
//           class and offset, at each rate. A field that changes about twice as fast at 120 FPS (or half as fast)
//             in every block of the run (up to 4, each with time at both rates) is counted per frame.
//               Results: logs\far_enemy_sweep.log.
//   The copies come in groups: HP (5, 25, 50, 75, 100 % of their maximum, set once they have spawned) and level
//     (1 and 99), and every frame each copy's state (+670) and sub-state (+674) count towards its group, per rate:
//       which states low health or a high level brings, and whether an enemy spends its time differently at 120.
//   The player is held in place (unless "free"): invulnerable, she still takes the hits' knockback, and the
//     enemies would push her into the arena wall. She moves between a few spots around the start point, and at
//       each one both rates run, in turns, so that the moments right after a move fall to both rates alike.
//////////////////////////////////////////////////////////////////////////////

// The run is split into blocks (a spot each when the player moves; at most 4), each with time at both rates:
//   a field counts only if the difference between the rates shows in every block
constexpr int sweep_blocks = 4;

struct sweep_class_s
{
  size_t                words = 0;
  std::vector <double>  fsum [2][sweep_blocks];   // [rate][block]: summed |change| as float
  std::vector <double>  isum [2][sweep_blocks];   // ... as integer
  std::vector <uint16_t> changes [2][sweep_blocks]; // samples that changed
  double                time [2][sweep_blocks] = { };
  uint32_t              actors      = 0;
  std::vector <uint32_t> last;         // last sample seen (for the value column)
};

struct sweep_actor_s
{
  uintptr_t              obj    = 0;
  std::string            cls;
  std::vector <uint32_t> data;
  std::vector <uint8_t>  page_ok;
  double                 time   = 0.0;
  int                    bucket = -1;
  bool                   seen   = false;
};

struct sweep_job_s
{
  int id      = 0;
  int variant = 0;
};

// One spawned enemy and its group, for the state counts
struct sweep_tag_s
{
  uint32_t    handle = 0;
  uintptr_t   obj    = 0;
  std::string cls;
  int         hp     = 100;   // percent
  int         level  = 0;
  uint32_t    pair   = 0xFFFFFFFF;  // state << 16 | sub-state, last frame
  bool        dead   = false;
};

struct sweep_state_s
{
  double   time    [2] = { };   // seconds in this state, per rate
  uint32_t entries [2] = { };   // times it was entered
};

struct enemy_sweep_s
{
  enum step_e { off, despawn, spawn, settle, measure };

  std::atomic <bool> start_wanted = false;
  std::atomic <bool> stop_wanted  = false;

  step_e   step      = off;
  std::vector <sweep_job_s> jobs;
  size_t   job       = 0;

  // Settings
  double   period    = 4.0;     // seconds per rate
  int      periods   = 8;       // rate switches per variant (even)
  int      copies    = 20;      // in a ring around the player (the big ones: at most 10)
  float    dist      = 8.0f;    // the ring's radius (the big ones: at least 12 m)
  bool     models    = false;   // also the model files outside the tool's list
  bool     models_only = false; // ... and only those
  int      from_id   = -1;
  int      only_id   = -1;
  bool     pin       = true;    // hold the player in place (hits push her into a wall)
  int      spots     = 4;       // places the player moves between, per variant (1: she stays at the start point)
  float    spot_dist = 5.0f;    // ... metres from the start point
  std::vector <int> hp_groups = { 5, 25, 50, 75, 100 }; // the enemies' HP, in percent of their maximum
  std::vector <int> levels    = { 1, 99 };

  // Running
  float    home_pos [3] = { };  // the start point
  float    pin_pos [3] = { };
  float    pin_yaw   = 0.0f;
  bool     pinned    = false;
  int      spot      = 0;
  int      start_rate = 0;
  int      job_copies = 0;      // this variant's
  float    job_radius = 0.0f;
  std::vector <sweep_tag_s> tags;
  std::map <std::tuple <std::string, int, int>, std::map <uint32_t, sweep_state_s>> states; // (class, hp, level)
  std::map <std::tuple <std::string, int, int>, int> group_copies;
  double   wait      = 0.0;
  double   deadline  = 0.0;
  double   next_sample = 0.0;
  double   period_end  = 0.0;
  double   settle_until = 0.0;
  int      period_n  = 0;
  int      rate      = 0;       // 0 = 60, 1 = 120
  int      spawned_before = 0;
  bool     after_cancel   = false;  // the last variant's stuck load was cancelled
  uint64_t frames    [2] = { };
  double   frame_time [2] = { };
  double   last_frame = 0.0;

  std::unordered_set <uint32_t>                 baseline;
  std::unordered_map <uint32_t, sweep_actor_s>  actors;
  std::map           <std::string, sweep_class_s> classes;
  std::map           <std::string, int>         totals;    // "class +offset kind" -> variants flagged
  std::map           <std::string, std::string> examples;  // ... first variant

  float    saved_fps = 0.0f;
  bool     saved_invulnerable = false;
  double   started   = 0.0;
  int      flagged_variants = 0;
  std::string last;

  FILE*    log = nullptr;
} enemy_sweep;

void
SweepLog (const std::string& line)
{
  auto& w = enemy_sweep;

  if (w.log != nullptr)
  {
    fputs (line.c_str (), w.log);
    fputc ('\n', w.log);
    fflush (w.log);
  }
}

// The actors' memory: page by page (an object's end can run into memory that isn't mapped)
void
SweepRead (uintptr_t obj, size_t bytes, std::vector <uint32_t>& data, std::vector <uint8_t>& ok)
{
  constexpr size_t page = 0x1000;

  data.resize (bytes / 4);
  ok.resize   (bytes / page);

  for (size_t p = 0; p < ok.size (); ++p)
    ok [p] = SafeRead (obj + p * page, data.data () + p * page / 4, page) ? 1 : 0;
}

void
SweepAccumulate (sweep_class_s& c, const sweep_actor_s& a, const std::vector <uint32_t>& now_data,
                 const std::vector <uint8_t>& now_ok, int rate, int block, double dt)
{
  const size_t words = std::min ({ c.words, a.data.size (), now_data.size () });

  auto& fs = c.fsum    [rate][block];
  auto& is = c.isum    [rate][block];
  auto& ch = c.changes [rate][block];

  for (size_t i = 0; i < words; ++i)
  {
    const size_t p = i / 1024;

    if (! (a.page_ok [p] && now_ok [p]))
    {
      i = (p + 1) * 1024 - 1;
      continue;
    }

    const uint32_t x = a.data [i], y = now_data [i];

    if (x == y)
      continue;

    if (ch [i] < 0xFFFF)
      ch [i]++;

    const uint32_t ex = x >> 23 & 0xFF, ey = y >> 23 & 0xFF;

    // A float: normal or zero, not huge
    const bool fx = (ex != 0 || (x & 0x7FFFFFFF) == 0) && ex < 0x7F + 20;
    const bool fy = (ey != 0 || (y & 0x7FFFFFFF) == 0) && ey < 0x7F + 20;

    if (fx && fy)
    {
      float a1, b1;
      memcpy (&a1, &x, 4);
      memcpy (&b1, &y, 4);
      fs [i] += fabs (static_cast <double> (b1) - a1);
    }

    else
    {
      const int32_t xi = static_cast <int32_t> (x), yi = static_cast <int32_t> (y);
      const int64_t d  = static_cast <int64_t> (yi) - xi;

      // Not the low half of a pointer (a buffer flip looks like a small step)
      if (d > -65536 && d < 65536 && std::abs (static_cast <int64_t> (xi)) < 0x1000000)
        is [i] += static_cast <double> (d < 0 ? -d : d);
    }
  }

  c.time [rate][block] += dt;
}

int
SweepBlocks (void)
{
  return std::clamp (enemy_sweep.periods / 2, 1, sweep_blocks);
}

int
SweepBlock (void)
{
  const auto& w = enemy_sweep;
  return std::min (w.period_n * SweepBlocks () / std::max (1, w.periods), SweepBlocks () - 1);
}

// Game thread, every 50 ms of measuring: every actor that appeared with the enemies
void
SweepSample (double now, bool count)
{
  auto& w = enemy_sweep;

  uint32_t  capacity = 0;
  uintptr_t table    = 0;

  if ((! Read (reinterpret_cast <uintptr_t> (tracker.capacity), capacity)) ||
      (! Read (reinterpret_cast <uintptr_t> (tracker.table),    table)) || table == 0)
    return;

  capacity = std::min (capacity, max_slots);

  for (auto& [handle, a] : w.actors)
    a.seen = false;

  const int block = SweepBlock ();

  std::vector <uint32_t> data;
  std::vector <uint8_t>  ok;

  for (uint32_t slot = 0; slot < capacity; ++slot)
  {
    struct { uint32_t handle; uint32_t pad; uintptr_t info; } entry;

    if (! Read (table + static_cast <uintptr_t> (slot) * 16, entry))
      break;

    if (entry.handle == 0 || entry.info == 0 || w.baseline.contains (entry.handle))
      continue;

    uint8_t   flags = 0;
    uintptr_t obj48 = 0, obj60 = 0, vtable = 0;

    if (! (Read (entry.info + 0x2C, flags) && Read (entry.info + 0x48, obj48) && Read (entry.info + 0x60, obj60)) || (flags & 3) != 0)
      continue;

    const uintptr_t obj = obj60 != 0 ? obj60 : obj48;

    if (obj == 0 || ! Read (obj, vtable))
      continue;

    auto it = w.actors.find (entry.handle);

    if (it == w.actors.end () || it->second.obj != obj)
    {
      char type [64];
      ClassName (vtable, type, sizeof (type));

      sweep_actor_s a;
      a.obj = obj;
      a.cls = type [0] != '\0' ? std::string (type) : std::format ("vtable exe+{:X}", vtable - tracker.exe_base);

      it = w.actors.insert_or_assign (entry.handle, std::move (a)).first;

      auto& c = w.classes [it->second.cls];

      if (c.words == 0)
      {
        c.words = (it->second.cls.starts_with ("Em") ? 0x30000 : 0x8000) / 4;

        for (int r = 0; r < 2; ++r)
          for (int h = 0; h < sweep_blocks; ++h)
          {
            c.fsum    [r][h].assign (c.words, 0.0);
            c.isum    [r][h].assign (c.words, 0.0);
            c.changes [r][h].assign (c.words, 0);
          }
      }

      c.actors++;
    }

    auto& a = it->second;
    auto& c = w.classes [a.cls];

    a.seen = true;

    SweepRead (obj, c.words * 4, data, ok);

    const double dt = now - a.time;

    if (count && a.bucket == w.rate && dt > 0.0 && dt < 0.12 && ! a.data.empty ())
      SweepAccumulate (c, a, data, ok, w.rate, block, dt);

    a.data.swap    (data);
    a.page_ok.swap (ok);
    a.time   = now;
    a.bucket = count ? w.rate : -1;

    c.last = a.data;
  }

  std::erase_if (w.actors, [](const auto& kv) { return ! kv.second.seen; });

  // An enemy that is gone (killed or despawned) no longer counts: its memory may hold another object
  for (auto& t : w.tags)
    if (auto a = w.actors.find (t.handle); a == w.actors.end () || a->second.obj != t.obj)
      t.dead = true;
}

// A write into the game's memory that may fault (no C++ objects here: __try)
bool
SweepWrite (uintptr_t addr, const void* src, size_t bytes)
{
  __try
  {
    memcpy (reinterpret_cast <void *> (addr), src, bytes);
    return true;
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Game thread, every frame: the player back where the sweep started.  Invulnerable, she still takes
//   the hits' knockback, and the enemies' attacks push her into the arena wall within a minute or two.
//     The enemies then crowd against the wall too, and move differently from one period to the next.
void
SweepPin (void)
{
  auto& w = enemy_sweep;

  if (! w.pinned)
    return;

  if (auto* player = static_cast <uint8_t *> (SK_FAR_Game_Player ()); player != nullptr)
  {
    const auto obj = reinterpret_cast <uintptr_t> (player);

    SweepWrite (obj + 0x50, w.pin_pos,  sizeof (w.pin_pos));
    SweepWrite (obj + 0x94, &w.pin_yaw, sizeof (w.pin_yaw));
  }
}

// Game thread, once the enemies have spawned: each enemy (Em*, not their parts) into a group of HP and level.
//   The level is the one it spawned with (+594); within a level, the HP groups go round in turn, and the HP
//     (+858) is set to that share of its maximum (+85C).  Returns a summary for the log.
std::string
SweepTagEnemies (void)
{
  auto& w = enemy_sweep;

  w.tags.clear ();

  uint32_t  capacity = 0;
  uintptr_t table    = 0;

  if ((! Read (reinterpret_cast <uintptr_t> (tracker.capacity), capacity)) ||
      (! Read (reinterpret_cast <uintptr_t> (tracker.table),    table)) || table == 0)
    return "no entity table";

  capacity = std::min (capacity, max_slots);

  std::map <int, std::vector <sweep_tag_s>> by_level;

  for (uint32_t slot = 0; slot < capacity; ++slot)
  {
    struct { uint32_t handle; uint32_t pad; uintptr_t info; } entry;

    if (! Read (table + static_cast <uintptr_t> (slot) * 16, entry))
      break;

    if (entry.handle == 0 || entry.info == 0 || w.baseline.contains (entry.handle))
      continue;

    uint8_t   flags = 0;
    uintptr_t obj48 = 0, obj60 = 0, vtable = 0;

    if (! (Read (entry.info + 0x2C, flags) && Read (entry.info + 0x48, obj48) && Read (entry.info + 0x60, obj60)) || (flags & 3) != 0)
      continue;

    const uintptr_t obj = obj60 != 0 ? obj60 : obj48;

    if (obj == 0 || ! Read (obj, vtable))
      continue;

    char type [64];
    ClassName (vtable, type, sizeof (type));

    if (strncmp (type, "Em", 2) != 0 || strstr (type, "Parts") != nullptr)
      continue;

    int32_t hp = 0, hp_max = 0, level = 0;

    if (! (Read (obj + 0x858, hp) && Read (obj + 0x85C, hp_max) && Read (obj + 0x594, level)) || hp_max <= 0 || hp_max > 100000000)
      continue;

    sweep_tag_s t;
    t.handle = entry.handle;
    t.obj    = obj;
    t.cls    = type;
    t.level  = level;

    by_level [level].push_back (std::move (t));
  }

  const auto& groups = w.hp_groups.empty () ? std::vector <int> { 100 } : w.hp_groups;

  std::map <int, int> per_hp;
  std::string         levels;

  for (auto& [level, list] : by_level)
  {
    std::sort (list.begin (), list.end (), [](const auto& x, const auto& y) { return x.handle < y.handle; });

    for (size_t i = 0; i < list.size (); ++i)
    {
      auto& t = list [i];

      t.hp = groups [i % groups.size ()];

      int32_t hp_max = 0;

      if (t.hp < 100 && Read (t.obj + 0x85C, hp_max))
      {
        const int32_t target = std::max (1, static_cast <int32_t> (static_cast <int64_t> (hp_max) * t.hp / 100));
        SweepWrite (t.obj + 0x858, &target, sizeof (target));
      }

      per_hp [t.hp]++;
      w.group_copies [{ t.cls, t.hp, t.level }]++;
      w.tags.push_back (t);
    }

    levels += std::format ("{}{} x{}", levels.empty () ? "" : ", ", level, list.size ());
  }

  std::string hps;

  for (const auto& [hp, n] : per_hp)
    hps += std::format ("{}{}% x{}", hps.empty () ? "" : ", ", hp, n);

  return std::format ("{} enemies: HP {}; level {}", w.tags.size (), hps.empty () ? "-" : hps, levels.empty () ? "-" : levels);
}

// Game thread, every counted frame: each tagged enemy's state and sub-state, for its group
void
SweepTrackStates (double dt)
{
  auto& w = enemy_sweep;

  for (auto& t : w.tags)
  {
    if (t.dead)
      continue;

    int32_t st [2] = { };

    if (! SafeRead (t.obj + 0x670, st, sizeof (st)))
    {
      t.dead = true;
      continue;
    }

    const uint32_t pair = static_cast <uint32_t> (st [0]) << 16 | (static_cast <uint32_t> (st [1]) & 0xFFFF);

    auto& s = w.states [{ t.cls, t.hp, t.level }] [pair];

    if (pair != t.pair)
    {
      if (t.pair != 0xFFFFFFFF)
        s.entries [w.rate]++;

      t.pair = pair;
    }

    s.time [w.rate] += dt;
  }
}

// One variant's state counts: per group, the share of time in each state at 60 / 120 FPS and how often it was
//   entered (state.sub-state, hexadecimal)
void
SweepStatesReport (void)
{
  auto& w = enemy_sweep;

  for (const auto& [key, map] : w.states)
  {
    const auto& [cls, hp, level] = key;

    double total [2] = { };

    for (const auto& [pair, s] : map)
      for (int r = 0; r < 2; ++r)
        total [r] += s.time [r];

    if (total [0] <= 0.0 || total [1] <= 0.0)
      continue;

    std::string line = std::format ("   states {} hp {}% lv {} ({}):", cls, hp, level, w.group_copies [key]);

    for (const auto& [pair, s] : map)
      line += std::format (" {:X}.{:X} {:.0f}/{:.0f}% {}/{}", pair >> 16, pair & 0xFFFF,
                             100.0 * s.time [0] / total [0], 100.0 * s.time [1] / total [1], s.entries [0], s.entries [1]);

    SweepLog (line);
  }
}

// The player's spot: 0 is the start point, the others around it
void
SweepMoveTo (int spot)
{
  auto& w = enemy_sweep;

  w.spot = spot;

  const float a = spot == 0 ? 0.0f : w.pin_yaw + 6.28318531f * static_cast <float> (spot - 1) / static_cast <float> (std::max (1, w.spots - 1));
  const float d = spot == 0 ? 0.0f : w.spot_dist;

  w.pin_pos [0] = w.home_pos [0] + d * sinf (a);
  w.pin_pos [1] = w.home_pos [1];
  w.pin_pos [2] = w.home_pos [2] + d * cosf (a);
}

// One variant's results
void
SweepReport (const sweep_job_s& job)
{
  auto& w = enemy_sweep;

  const double fps60  = w.frame_time [0] > 0.0 ? w.frames [0] / w.frame_time [0] : 0.0;
  const double fps120 = w.frame_time [1] > 0.0 ? w.frames [1] / w.frame_time [1] : 0.0;
  const double k      = fps60 > 0.0 ? fps120 / fps60 : 2.0;

  // Per frame: the change rate follows the frame rate (k), at least 60 % of the way
  const double hi = 1.0 + 0.6 * (k - 1.0), hi_half = 1.0 + 0.4 * (k - 1.0);

  std::string name;
  {
    std::scoped_lock lock (enemy_spawn.lock);

    if (const enemy_entry_s* e = FindEnemyEntry (job.id); e != nullptr)
    {
      name = EnemyLabel (*e);

      for (const auto& v : e->variants)
        if (v.n == job.variant && ! v.name.empty ())
          name += " / " + v.name;
    }
  }

  SweepLog (std::format ("== em{:04x} variant {}  {}  ({:.1f} vs {:.1f} FPS, ratio {:.2f}; {} classes)",
                           job.id, job.variant, name, fps60, fps120, k, w.classes.size ()));

  int flagged = 0;

  const int blocks = SweepBlocks ();

  for (auto& [cls, c] : w.classes)
  {
    double t [2] = { }, shortest = 1e9;

    for (int r = 0; r < 2; ++r)
      for (int b = 0; b < blocks; ++b)
      {
        t [r]   += c.time [r][b];
        shortest = std::min (shortest, c.time [r][b]);
      }

    if (shortest < 0.8)
    {
      if (t [0] + t [1] > 0.0)
        SweepLog (std::format ("   {:<34} {} entities, too short ({:.1f} s at 60, {:.1f} s at 120)", cls, c.actors, t [0], t [1]));
      continue;
    }

    int class_flags = 0;

    for (int kind = 0; kind < 2; ++kind)
    {
      for (size_t i = 0; i < c.words; ++i)
      {
        const auto& s = kind == 0 ? c.fsum : c.isum;

        double sum [2] = { };

        for (int r = 0; r < 2; ++r)
          for (int bl = 0; bl < blocks; ++bl)
            sum [r] += s [r][bl][i];

        const double a = sum [0] / t [0];
        const double b = sum [1] / t [1];

        const double floor = kind == 0 ? 1e-3 : 0.5;

        if (std::max (a, b) < floor)
          continue;

        // Enough changes at both rates, in every block (one-off events say nothing about the rate)
        const auto& n = c.changes;

        int  total [2] = { };
        bool few       = false;

        for (int r = 0; r < 2; ++r)
          for (int bl = 0; bl < blocks; ++bl)
          {
            total [r] += n [r][bl][i];
            few      |= n [r][bl][i] < (blocks > 2 ? 2 : 3);
          }

        if (few || total [0] < 8 || total [1] < 8)
          continue;

        auto ratio = [](double x, double y) { return x > 0.0 ? y / x : 1e9; };

        const double r = ratio (a, b);

        double rb [sweep_blocks] = { };
        bool   faster = r >= hi, slower = r <= 1.0 / hi;

        for (int bl = 0; bl < blocks; ++bl)
        {
          rb [bl]  = ratio (s [0][bl][i] / c.time [0][bl], s [1][bl][i] / c.time [1][bl]);
          faster  &= rb [bl] >= hi_half;
          slower  &= rb [bl] <= 1.0 / hi_half;
        }

        if (! (faster || slower))
          continue;

        uint32_t raw = i < c.last.size () ? c.last [i] : 0;
        float    f;
        memcpy (&f, &raw, 4);

        const std::string value = kind == 0 ? std::format ("{:.4g}", f) : std::format ("{}", static_cast <int32_t> (raw));

        if (++class_flags <= 40)
        {
          std::string per_block;

          for (int bl = 0; bl < blocks; ++bl)
            per_block += std::format ("{}{:.2f}", bl == 0 ? "" : " ", rb [bl] > 1e8 ? 99.0 : rb [bl]);

          SweepLog (std::format ("   {:<34} +{:05X} {}  60: {:<10.4g} 120: {:<10.4g} x{:<5.2f} (blocks {})  now {}",
                                   cls, i * 4, kind == 0 ? "f" : "i", a, b, r > 1e8 ? 99.0 : r, per_block, value));
        }

        const std::string key = std::format ("{} +{:05X} {} {}", cls, i * 4, kind == 0 ? "f" : "i", faster ? "faster" : "slower");

        if (w.totals [key]++ == 0)
          w.examples [key] = std::format ("em{:04x} v{}", job.id, job.variant);
      }
    }

    if (class_flags > 40)
      SweepLog (std::format ("   {:<34} ... {} flagged fields in all", cls, class_flags));

    flagged += class_flags;
  }

  if (flagged > 0)
    w.flagged_variants++;

  w.last = std::format ("em{:04x} v{}: {} fields flagged ({:.0f}/{:.0f} FPS)", job.id, job.variant, flagged, fps60, fps120);

  SweepLog (std::format ("   {} fields flagged", flagged));
  SK_LOGi0 (L"Enemy sweep: %hs", w.last.c_str ());
}

std::string
SweepOptions (void)
{
  auto& w = enemy_sweep;

  auto list = [](const std::vector <int>& v)
  {
    std::string out;
    for (int x : v) out += std::format ("{}{}", out.empty () ? "" : ",", x);
    return out;
  };

  return std::format ("{}secs {} periods {} copies {} hp {} levels {} spots {}{}", w.models_only ? "models only " : w.models ? "models " : "",
                        w.period, w.periods, w.copies, list (w.hp_groups), list (w.levels), w.spots, w.pin ? "" : " free");
}

void
StopEnemySweep (const std::string& why)
{
  auto& w = enemy_sweep;

  if (w.step == enemy_sweep_s::off)
    return;

  w.step   = enemy_sweep_s::off;
  w.pinned = false;
  enemy_spawn.despawn = true;

  SetTargetFPS     (static_cast <int> (w.saved_fps));
  SetInvulnerable  (w.saved_invulnerable);

  SweepLog (std::format ("\n== Stopped: {} ({} of {} variants, {:.0f} min); {} variants had flagged fields", why,
                           w.job, w.jobs.size (), (Now () - w.started) / 60.0, w.flagged_variants));

  // Fields flagged most often over all variants
  std::vector <std::pair <int, std::string>> top;

  for (const auto& [key, n] : w.totals)
    top.emplace_back (n, key);

  std::sort (top.begin (), top.end (), [](const auto& x, const auto& y) { return x.first > y.first; });

  SweepLog ("== Fields flagged, by how many variants (first seen in):");

  for (const auto& [n, key] : top)
    SweepLog (std::format ("   {:4}  {:<60} {}", n, key, w.examples [key]));

  if (w.log != nullptr)
  {
    fclose (w.log);
    w.log = nullptr;
  }

  w.actors.clear  ();
  w.classes.clear ();
  w.tags.clear    ();
  w.states.clear  ();
  w.group_copies.clear ();

  w.last = "stopped: " + why;
  SK_LOGi0 (L"Enemy sweep %hs", w.last.c_str ());
}

void
StartEnemySweep (void)
{
  auto& w = enemy_sweep;

  w.jobs.clear ();
  {
    std::scoped_lock lock (enemy_spawn.lock);

    bool started = w.from_id < 0;

    for (const auto& e : enemy_spawn.list)
    {
      if (e.id == w.from_id)
        started = true;

      if (! started || (w.only_id >= 0 && e.id != w.only_id) || (! e.listed && ! w.models) || (e.listed && w.models_only))
        continue;

      for (const auto& v : e.variants)
        w.jobs.push_back ({ e.id, v.n });
    }
  }

  if (w.jobs.empty ())
  {
    w.last = "nothing to test";
    return;
  }

  const std::wstring path = std::wstring (SK_GetConfigPath ()) + LR"(logs\far_enemy_sweep.log)";

  w.log = _wfopen (path.c_str (), L"a");

  w.saved_fps          = __target_fps;
  w.saved_invulnerable = false;

  if (const auto& g = SK_FAR_Game_Globals (); g.flags != nullptr)
    w.saved_invulnerable = (g.flags [1] & 0x4000) != 0;

  SetInvulnerable (true);

  w.pinned = false;

  if (auto* player = static_cast <uint8_t *> (SK_FAR_Game_Player ()); w.pin && player != nullptr)
  {
    const auto obj = reinterpret_cast <uintptr_t> (player);

    w.pinned = SafeRead (obj + 0x50, w.home_pos, sizeof (w.home_pos)) && Read (obj + 0x94, w.pin_yaw);

    SweepMoveTo (0);
  }

  w.job      = 0;
  w.after_cancel = false;
  w.started  = Now ();
  w.flagged_variants = 0;
  w.totals.clear   ();
  w.examples.clear ();

  SweepLog (std::format ("\n==== Enemy sweep: {} variants, {} x {:.1f} s per variant, {} copies in a ring of {:.0f} m; {}; options: {}",
                           w.jobs.size (), w.periods, w.period, w.copies, w.dist,
                           w.pinned ? std::format ("player held at ({:.2f} {:.2f} {:.2f}), {} spots {:.0f} m apart", w.home_pos [0], w.home_pos [1],
                                                     w.home_pos [2], w.spots, w.spot_dist)
                                    : std::string ("player free to move"), SweepOptions ()));

  w.step     = enemy_sweep_s::despawn;
  w.wait     = 0.0;
  w.deadline = Now () + 15.0;

  enemy_spawn.despawn = true;
}

// Game thread, every frame
void
EnemySweepFrame (void)
{
  auto& w = enemy_sweep;

  if (w.stop_wanted.exchange (false))
    StopEnemySweep ("stopped by command");

  if (w.start_wanted.exchange (false) && w.step == enemy_sweep_s::off)
    StartEnemySweep ();

  if (w.step == enemy_sweep_s::off)
    return;

  const double now = Now ();

  if (SK_FAR_Game_Player () == nullptr)
  {
    StopEnemySweep ("no player (left the Debug Room or loading)");
    return;
  }

  SweepPin ();

  if (now < w.wait)
    return;

  const sweep_job_s& job = w.jobs [w.job];

  switch (w.step)
  {
    case enemy_sweep_s::despawn:
    {
      int in_use = 0;
      bool busy  = true;
      {
        std::scoped_lock lock (enemy_spawn.lock);
        in_use = enemy_spawn.in_use;
        busy   = enemy_spawn.busy;
      }

      // A despawn still to come would also clear the queue
      if (in_use > 0 || busy || enemy_spawn.despawn)
      {
        if (now > w.deadline)
        {
          StopEnemySweep (std::format ("{} enemies would not go away", in_use));
          return;
        }

        if (static_cast <int> (now * 2.0) % 6 == 0) // ask again every 3 s
          enemy_spawn.despawn = true;

        w.wait = now + 0.5;
        return;
      }

      // Everything there now is not part of the test
      w.baseline.clear ();
      w.actors.clear   ();
      w.classes.clear  ();

      uint32_t  capacity = 0;
      uintptr_t table    = 0;

      if (Read (reinterpret_cast <uintptr_t> (tracker.capacity), capacity) &&
          Read (reinterpret_cast <uintptr_t> (tracker.table),    table) && table != 0)
      {
        capacity = std::min (capacity, max_slots);

        for (uint32_t slot = 0; slot < capacity; ++slot)
        {
          struct { uint32_t handle; uint32_t pad; uintptr_t info; } entry;

          if (! Read (table + static_cast <uintptr_t> (slot) * 16, entry))
            break;

          if (entry.handle != 0)
            w.baseline.insert (entry.handle);
        }
      }

      {
        std::scoped_lock lock (enemy_spawn.lock);
        w.spawned_before = enemy_spawn.spawned;
      }

      SetTargetFPS (60);

      // The big ones: fewer, further out
      bool big = false;
      {
        std::scoped_lock lock (enemy_spawn.lock);

        if (const enemy_entry_s* e = FindEnemyEntry (job.id); e != nullptr)
          big = e->name.find ("GOLIATH") != std::string::npos || e->name.find ("MULTI-TIER") != std::string::npos;
      }

      w.job_copies = big ? std::min (w.copies, 10)  : w.copies;
      w.job_radius = big ? std::max (w.dist, 12.0f) : w.dist;

      // The player back at the start point, the ring around her
      if (w.pinned)
      {
        SweepMoveTo (0);
        SweepPin    ();
      }

      // Before the spawn: if the game crashes on this one, the log says which it was
      SweepLog (std::format ("-- em{:04x} variant {}: spawning {} ({} of {})", job.id, job.variant, w.job_copies, w.job + 1, w.jobs.size ()));

      const int per_level = std::max (1, static_cast <int> (w.hp_groups.size ()));

      const std::string queued = QueueEnemyRing (job.id, job.variant, w.levels, per_level, w.job_copies, w.job_radius);

      SK_LOGi0 (L"Enemy sweep %zu/%zu: %hs", w.job + 1, w.jobs.size (), queued.c_str ());

      w.step     = enemy_sweep_s::spawn;
      w.deadline = now + 30.0;
      w.wait     = now + 0.5;
      break;
    }

    case enemy_sweep_s::spawn:
    {
      int  spawned = 0, in_use = 0;
      bool idle    = false;
      {
        std::scoped_lock lock (enemy_spawn.lock);
        spawned = enemy_spawn.spawned - w.spawned_before;
        in_use  = enemy_spawn.in_use;
        idle    = enemy_spawn.queue.empty () && ! enemy_spawn.busy;
      }

      if (! (idle && spawned >= w.job_copies && in_use >= w.job_copies))
      {
        if (now > w.deadline)
        {
          SweepLog (std::format ("== em{:04x} variant {}: did not spawn ({} set, {} in use)", job.id, job.variant, spawned, in_use));

          // Cancel the stuck spawn and go on; stop when there was nothing to cancel
          if (w.job + 1 < w.jobs.size ())
          {
            // The copies still queued would only get stuck the same way
            {
              std::scoped_lock lock (enemy_spawn.lock);
              enemy_spawn.queue.clear ();
            }

            const int cancelled = EnemyCancelStuck ();

            SweepLog (std::format ("   cancelled {} stuck model loads", cancelled));

            if (cancelled > 0)
            {
              w.after_cancel = true;
              w.step         = enemy_sweep_s::measure;   // on to the next one through the report path
              w.period_n     = w.periods;
              w.classes.clear ();
              w.wait         = 0.0;
              return;
            }
          }

          // The game's model loader waits for this model for good, and nothing spawns after it
          //   (clearing the spawner's busy flag doesn't help): only a restart frees it
          const std::string next =
            w.job + 1 < w.jobs.size () ? std::format ("; restart the game, then resume with: enemysweep start {} from em{:04x}",
                                                        SweepOptions (), w.jobs [w.job + 1].id)
                                       : "; it was the last one";

          StopEnemySweep (std::format ("em{:04x} did not spawn and the spawner stays stuck{}", job.id, next));
          return;
        }

        w.wait = now + 0.25;
        return;
      }

      if (w.after_cancel)
        SweepLog ("   spawned after a cancelled load: cancelling works");

      w.after_cancel = false;

      w.step = enemy_sweep_s::settle;
      w.wait = now + 2.5;  // the model loads and the enemy wakes up
      break;
    }

    case enemy_sweep_s::settle:
      w.states.clear       ();
      w.group_copies.clear ();

      SweepLog ("   " + SweepTagEnemies ());

      w.start_rate   = static_cast <int> (w.job % 2);  // alternate which rate goes first
      w.rate         = w.start_rate;
      w.period_n     = 0;
      w.period_end   = now + w.period;
      w.settle_until = now + 0.6;
      w.next_sample  = now;
      w.last_frame   = now;
      w.frames [0]   = w.frames [1] = 0;
      w.frame_time [0] = w.frame_time [1] = 0.0;

      SetTargetFPS (w.rate == 0 ? 60 : 120);

      w.step = enemy_sweep_s::measure;
      break;

    case enemy_sweep_s::measure:
    {
      if (w.period_n < w.periods)
      {
        const bool count = now >= w.settle_until;

        if (count)
        {
          w.frames     [w.rate]++;
          w.frame_time [w.rate] += now - w.last_frame;

          SweepTrackStates (now - w.last_frame);
        }

        w.last_frame = now;

        if (now >= w.next_sample)
        {
          SweepSample (now, count);
          // 40-60 ms apart at random: a fixed step is a whole number of frames at both rates,
          //   and fields that flip every frame would look different at each rate
          w.next_sample = std::max (w.next_sample + 0.04 + 0.02 * (rand () / static_cast <double> (RAND_MAX)), now - 0.05);
        }

        if (now >= w.period_end)
        {
          w.period_n++;

          // A few periods at each spot, the rates in turns; each spot starts with the other rate than the last
          //   one did, so that the moments right after a move fall to both rates alike
          const int per_spot = std::max (1, w.periods / std::max (1, w.spots));
          const int spot     = std::min (w.period_n / per_spot, std::max (1, w.spots) - 1);

          w.rate         = (w.start_rate + w.period_n % per_spot + spot) & 1;
          w.period_end   = now + w.period;
          w.settle_until = now + 0.6;

          if (w.pinned && spot != w.spot && w.period_n < w.periods)
            SweepMoveTo (spot);

          SetTargetFPS (w.rate == 0 ? 60 : 120);
        }

        return;
      }

      if (! w.classes.empty ())
      {
        SweepReport       (job);
        SweepStatesReport ();
      }

      w.classes.clear ();
      w.actors.clear  ();
      w.tags.clear    ();

      if (++w.job >= w.jobs.size ())
      {
        StopEnemySweep ("done");
        return;
      }

      enemy_spawn.despawn = true;

      w.step     = enemy_sweep_s::despawn;
      w.deadline = now + 15.0;
      w.wait     = now + 1.0;
      break;
    }

    default:
      break;
  }
}

std::string
EnemySweepCommand (const std::vector <std::string>& words)
{
  auto& w = enemy_sweep;

  const std::string what = words.empty () ? "status" : words [0];

  if (what == "stop")
  {
    w.stop_wanted = true;
    return "Stopping the enemy sweep on the next frame";
  }

  if (what == "status")
  {
    if (w.step == enemy_sweep_s::off)
      return "Enemy sweep: off" + (w.last.empty () ? std::string () : "; last: " + w.last);

    const double per = w.periods * w.period + 10.0;
    const sweep_job_s& job = w.jobs [w.job];

    return std::format ("Enemy sweep: {} of {} (em{:04x} variant {}), step {}, period {}/{}, {:.0f} min left; last: {}",
                          w.job + 1, w.jobs.size (), job.id, job.variant, static_cast <int> (w.step), w.period_n, w.periods,
                          (w.jobs.size () - w.job) * per / 60.0, w.last);
  }

  if (what != "start")
    return "enemysweep start [from <emXXXX>] [only <emXXXX>] [secs <s>] [periods <n>] [copies <n>] [radius <m>] [models [only]] [hp <percents>] [levels <levels>] [spots <n>] [free] | stop | status";

  if (w.step != enemy_sweep_s::off)
    return "The enemy sweep is already running";

  std::string why;

  if (! EnemyListReady (why))
    return why;

  auto id_of = [](const std::string& s) { return static_cast <int> (strtol (s.c_str () + (s.starts_with ("em") ? 2 : 0), nullptr, 16)); };

  // Every start begins from the defaults: a short test run's settings must not carry over
  w.from_id = w.only_id = -1;
  w.models  = w.models_only = false;
  w.pin     = true;
  w.period  = 4.0;
  w.periods = 8;
  w.copies  = 20;
  w.dist    = 8.0f;
  w.spots   = 4;
  w.hp_groups = { 5, 25, 50, 75, 100 };
  w.levels    = { 1, 99 };

  // "5,25,50" or "5 25 50": numbers up to the next option
  auto numbers = [&](size_t& i, int lo, int hi)
  {
    std::vector <int> out;

    while (i + 1 < words.size ())
    {
      const std::string& v = words [i + 1];

      if (v.empty () || ! isdigit (static_cast <unsigned char> (v [0])))
        break;

      for (size_t at = 0; at < v.size (); )
      {
        out.push_back (std::clamp (atoi (v.c_str () + at), lo, hi));

        at = v.find (',', at);
        at = at == std::string::npos ? v.size () : at + 1;
      }

      ++i;
    }

    std::sort (out.begin (), out.end ());
    out.erase (std::unique (out.begin (), out.end ()), out.end ());

    return out;
  };

  for (size_t i = 1; i < words.size (); ++i)
  {
    const std::string& k = words [i];
    const std::string  v = i + 1 < words.size () ? words [i + 1] : std::string ();

    if      (k == "from")    { w.from_id = id_of (v); ++i; }
    else if (k == "only")    { w.only_id = id_of (v); ++i; }
    else if (k == "secs")    { w.period  = std::clamp (atof (v.c_str ()), 1.0, 30.0); ++i; }
    else if (k == "periods") { w.periods = std::clamp (atoi (v.c_str ()) & ~1, 2, 40); ++i; }
    else if (k == "copies")  { w.copies  = std::clamp (atoi (v.c_str ()), 1, enemy_record_limit); ++i; }
    else if (k == "radius")  { w.dist    = static_cast <float> (std::clamp (atof (v.c_str ()), 2.0, 20.0)); ++i; }
    else if (k == "spots")   { w.spots   = std::clamp (atoi (v.c_str ()), 1, 8); ++i; }
    else if (k == "models")  { w.models  = true; if (v == "only") { w.models_only = true; ++i; } }
    else if (k == "free")    { w.pin     = false; }
    else if (k == "hp")      { if (auto n = numbers (i, 1, 100); ! n.empty ()) w.hp_groups = n; }
    else if (k == "levels" || k == "level") { if (auto n = numbers (i, 1, 99); ! n.empty ()) w.levels = n; }
    else return "Unknown option: " + k;
  }

  w.start_wanted = true;

  return std::format ("Enemy sweep starts on the next frame ({}; {}); results in logs\\far_enemy_sweep.log",
                        SweepOptions (), w.pin ? std::format ("player held in place, {} spots", w.spots) : std::string ("player free to move"));
}

void
StopArcadeSweep (const std::string& why)
{
  if (arcade.step == arcade_sweep_s::off)
    return;

  arcade.step = arcade_sweep_s::off;

  SetInvulnerable (false);
  MenuMouse       ("off", "");

  AddEvent ("ARCADE sweep stopped: " + why);
}

int
ArcadeSelection (void)
{
  return arcade.list != nullptr ? arcade.list [0x28 / 4] : arcade.assumed;
}

void
UpdateArcadeSweep (void)
{
  auto& a = arcade;

  if (a.step == arcade_sweep_s::off || tracker.time < a.wait)
    return;

  const double now = tracker.time;

  if (a.deadline > 0.0 && now > a.deadline)
  {
    StopArcadeSweep (std::format ("game #{:02} ({} FPS) timed out in step {}", a.game + 1, a.run == 0 ? 60 : 120, a.step));
    return;
  }

  switch (a.step)
  {
    case arcade_sweep_s::settle:
      if (StageAlive ())
        return;

      SetTargetFPS (a.run == 0 ? 60 : 120);

      a.step     = arcade_sweep_s::select;
      a.wait     = now + 1.5;
      a.deadline = now + 30.0;
      break;

    case arcade_sweep_s::select:
    {
      const int sel = ArcadeSelection ();

      if (sel != a.game)
      {
        const bool down = sel < a.game;

        SK_FAR_Input_InjectKey (down ? 'S' : 'W', 2);

        if (a.list == nullptr)
          a.assumed += down ? 1 : -1;

        a.wait = now + 0.25;
        return;
      }

      SK_FAR_Input_InjectKey (10, 2); // Enter: "Commence training?"

      a.step = arcade_sweep_s::confirm;
      a.wait = now + 1.2;
      break;
    }

    case arcade_sweep_s::confirm:
      SetInvulnerable (true);
      ArmCapture      (a.run, trigger_kind_e::spawn, "BehaviorHackingCelestialSphere", a.seconds);
      MenuClick       ({ "left", "630", "551" }); // "Yes"

      a.step     = arcade_sweep_s::yes;
      a.wait     = now + 1.0;
      a.deadline = now + 15.0;
      break;

    case arcade_sweep_s::yes:
      MenuMouse ("off", "");

      if (! StageAlive ())
      {
        // A missed key press or click: Enter again (closes a dialog left open on "No", or opens it)
        if (now > a.deadline - 11.0 && a.retries < 4)
        {
          a.retries++;
          tracker.trigger.capture = -1;

          SetInvulnerable (false);
          AddEvent (std::format ("ARCADE list entry {}: no stage yet, retry {}", a.game + 1, a.retries));

          a.step     = arcade_sweep_s::select;
          a.wait     = now + 1.0;
          a.deadline = now + 30.0;
        }

        return;
      }

      a.retries = 0;

      a.step     = arcade_sweep_s::running;
      a.deadline = now + a.seconds + 20.0;
      break;

    case arcade_sweep_s::running:
      if (tracker.capturing >= 0 || tracker.trigger.capture >= 0)
        return;

      SetInvulnerable (false); // the enemies end the game

      a.step     = arcade_sweep_s::ending;
      a.deadline = now + 180.0;
      break;

    case arcade_sweep_s::ending:
      if (StageAlive ())
        return;

      if (a.run == 0)
        a.run = 1;

      else
      {
        const uint32_t id = a.list != nullptr ? static_cast <uint32_t> (a.list [0x68 / 4 + a.game]) : 0;

        AddEvent (id >= 0xA00 && id < 0xA60
                ? std::format ("ARCADE game #{:02} (list entry {}, stage {:X})", (id - 0xA00) / 0x20 * 16 + (id & 0x1F) + 1, a.game + 1, id)
                : std::format ("ARCADE list entry {}", a.game + 1));
        DumpCompare ();

        a.run = 0;
        a.done++;

        if (++a.game > a.last)
        {
          a.step = arcade_sweep_s::off;
          SetTargetFPS (60);
          AddEvent (std::format ("ARCADE sweep done: {} games", a.done));
          return;
        }
      }

      a.step     = arcade_sweep_s::settle;
      a.wait     = now + 2.5;
      a.deadline = now + 60.0;
      break;
  }
}

std::string
ArcadeCommand (const std::string& what, const std::string& x, const std::string& y, const std::string& z)
{
  auto& a = arcade;

  if (what == "stop")
  {
    StopArcadeSweep ("by hand");
    return "Arcade sweep stopped";
  }

  if (! a.searched)
  {
    a.searched = true;

    uint8_t* site = SK_FAR_Input_FindPattern ("Arcade list", arcade_list_pattern);

    if (site != nullptr)
      a.list = reinterpret_cast <const volatile int32_t *> (site + 41 + *reinterpret_cast <int32_t *> (site + 37)); // mov [list],rax
  }

  if (what == "status" || what.empty ())
    return std::format ("Arcade sweep: step {}, game #{:02} of #{:02}, {} FPS run, {} compared; list {}, selection {}",
                          a.step, a.game + 1, a.last + 1, a.run == 0 ? 60 : 120, a.done,
                          a.list != nullptr ? "found" : "not found", ArcadeSelection () + 1);

  if (what == "sweep")
  {
    if (! tracker.enabled)
      return "Turn tracking on first";

    const int first = x.empty () ? 1  : atoi (x.c_str ());
    const int last  = y.empty () ? 47 : atoi (y.c_str ());

    if (first < 1 || last < first)
      return "arcade sweep <first> <last> [seconds]";

    a          = { .searched = a.searched, .list = a.list };
    a.game     = first - 1;
    a.last     = last  - 1;
    a.seconds  = z.empty () ? 15.0 : std::max (2.0, atof (z.c_str ()));
    a.assumed  = std::max (0, a.game); // without the list: the selection is assumed on the first game
    a.step     = arcade_sweep_s::settle;
    a.wait     = tracker.time;
    a.deadline = tracker.time + 60.0;

    return std::format ("Sweeping Arcade games #{:02}-#{:02}, {:.0f} s each at 60 then 120 FPS (list {})",
                          first, last, a.seconds, a.list != nullptr ? "found" : "not found: select the first game by hand");
  }

  return "arcade sweep <first> <last> [seconds] | arcade stop | arcade status";
}

// FAR.Debug hack <n> [arcade] | hack stop
//
//   Starts Arcade hacking game n (1-48) in gameplay, without an access point: the Arcade's own
//     start call (exe+807C40) with the game's stage id. "arcade" also sets the flag the Arcade
//     sets first (exe+1029B04 0x2000), which may send the game back to the Arcade list at its end.
const char* hack_start_pattern =
  "48 89 5C 24 10 48 89 6C 24 18 56 41 56 41 57 48 83 EC 40 8B 05 ?? ?? ?? ?? "
  "41 8B E9 45 8B F0 44 8B FA 8B F1 85 C0 74 ?? 83 F8 0A";

// Ends the hacking game (exe+8069B0), here as lost
const char* hack_end_pattern =
  "48 83 EC 38 83 3D ?? ?? ?? ?? 00 0F 85 ?? ?? ?? ?? 83 3D ?? ?? ?? ?? 01 8B 05";

using HackStart_pfn = void (__fastcall *)(uint32_t id, uint32_t a, uint32_t b, uint32_t c, uint32_t d, float e);
using HackEnd_pfn   = void (__fastcall *)(uint32_t won, uint32_t normal, uint32_t c, uint32_t d);

struct hack_start_s
{
  bool                   searched = false;
  HackStart_pfn          start    = nullptr;
  HackEnd_pfn            end      = nullptr;
  const volatile uint32_t* mode   = nullptr; // exe+11EA248: 0 or 10 to start
  std::atomic <uint32_t> id       = 0;
  std::atomic <bool>     arcade   = false;
} hack;

// Hacking game n (1-48) = stage 0xA00 + 0x20 * block + entry, three blocks of 16. The Arcade's
//   list (stage ids at +0x68) only has the games the save has unlocked, so its positions can
//   skip numbers.
uint32_t
HackStageId (int n)
{
  return 0xA00 + 0x20 * ((n - 1) / 16) + (n - 1) % 16;
}

void
HackStartOnGameThread (void)
{
  const auto& g = SK_FAR_Game_Globals ();

  if (g.flags != nullptr)
  {
    auto* flags = const_cast <volatile uint32_t *> (g.flags);

    if (hack.arcade)
      flags [-31] |= 0x2000;            // exe+1029B04

    flags [-32] &= 0x7FFFFFFF;          // exe+1029B00
  }

  // (The third: the game's end waits for the Arcade's result page)
  hack.start (hack.id, 1, hack.arcade ? 1 : 0, 1, 1, 0.0f);
}

void
HackEndOnGameThread (void)
{
  if (StageAlive ())
    hack.end (0, 1, 0, 0);
}

std::string
HackCommand (const std::string& which, const std::string& option)
{
  if (! hack.searched)
  {
    hack.searched = true;

    uint8_t* site = SK_FAR_Input_FindPattern ("Hacking game start", hack_start_pattern);

    if (site != nullptr)
    {
      hack.start = reinterpret_cast <HackStart_pfn> (site);
      hack.mode  = reinterpret_cast <const volatile uint32_t *> (site + 25 + *reinterpret_cast <int32_t *> (site + 21));
    }

    hack.end = reinterpret_cast <HackEnd_pfn> (SK_FAR_Input_FindPattern ("Hacking game end", hack_end_pattern));
  }

  if (which == "stop")
  {
    if (hack.end == nullptr)
      return "The hacking game's end was not found in this build";

    return SK_FAR_Input_RunOnGameThread (HackEndOnGameThread) ? "Ending the hacking game, as lost" : "The game's input update is not hooked";
  }

  if (! arcade.searched)
    ArcadeCommand ("status", "", "", "");

  const int n = atoi (which.c_str ());

  if (n < 1 || n > 48)
    return "hack <1-48> [arcade] | hack stop";

  if (hack.start == nullptr)
    return "The hacking game start was not found in this build";

  if (*hack.mode != 0 && *hack.mode != 10)
    return std::format ("Not now: mode {} (starts in 0 or 10)", static_cast <uint32_t> (*hack.mode));

  hack.id     = HackStageId (n);
  hack.arcade = option == "arcade";

  if (! SK_FAR_Input_RunOnGameThread (HackStartOnGameThread))
    return "The game's input update is not hooked";

  return std::format ("Starting hacking game #{:02} (stage {:X}){}", n, hack.id.load (), hack.arcade ? " as the Arcade does" : "");
}

// hwbreak <address hex> [<size 1|2|4|8>] [rw] | hwbreak <handle> +<offset> [<size>] [rw] | hwbreak off:
//   hardware breakpoints (DR0-DR3, one more per command, up to four) on every thread of the
//   game; each access is logged to logs\far_hwbreak.csv (time as the entity recording's, which
//   breakpoint, the code after the access, the return address at rsp, the value after it).
//   Writes only, or reads too with rw (then no value: reading it in the handler would raise the
//   breakpoint again).  Threads made later do not have them.  A debugging aid: finds the code
//   that uses a field when searching the code for its offset does not.  off clears them all.
struct hw_break_s
{
  static constexpr int    slots   = 4;
  std::atomic <uintptr_t> address [slots] { };
  std::atomic <uintptr_t> retired [slots] { };   // what off took away: hits a thread still raises for it
  uint32_t                size    [slots] { 4, 4, 4, 4 };
  bool                    reads   [slots] { };   // rw: reads too (DR7 R/W 11)
  PVOID                   handler = nullptr;
  FILE*                   log     = nullptr;
  std::mutex              lock;
  std::atomic <uint64_t>  hits    { 0 };
  uintptr_t               exe     = 0;
  size_t                  exe_len = 0;
} hw_break;

LONG CALLBACK
HwBreakHandler (EXCEPTION_POINTERS* info)
{
  if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP)
    return EXCEPTION_CONTINUE_SEARCH;

  CONTEXT* ctx = info->ContextRecord;

  int slot = -1;

  for (int i = 0; i < hw_break_s::slots; ++i)
  {
    if ((ctx->Dr6 & (1ull << i)) != 0 && hw_break.address [i].load () != 0)
    {
      slot = i;
      break;
    }
  }

  if (slot < 0)
  {
    // A breakpoint off took away that this thread still has: off clears the threads one by one,
    //   and a thread inside this handler at the time gets its registers back from the exception's
    //   context when it goes on.  Its own registers still name the old address: turned off here,
    //   for this thread.  Passed on, nothing would take it and the game would end
    if ((ctx->ContextFlags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS)
    {
      const DWORD64 dr [hw_break_s::slots] = { ctx->Dr0, ctx->Dr1, ctx->Dr2, ctx->Dr3 };
      DWORD64       old_bits               = 0;

      for (int i = 0; i < hw_break_s::slots; ++i)
      {
        const uintptr_t old = hw_break.retired [i].load ();

        if ((ctx->Dr6 & (1ull << i)) != 0 && old != 0 && dr [i] == old)
          old_bits |= (3ull << (2 * i)) | (0xFull << (16 + 4 * i));  // its enables, R/W and length
      }

      if (old_bits != 0)
      {
        ctx->Dr7 &= ~old_bits;
        ctx->Dr6  = 0;

        return EXCEPTION_CONTINUE_EXECUTION;
      }
    }

    return EXCEPTION_CONTINUE_SEARCH;
  }

  ctx->Dr6 = 0;

  const uintptr_t rip   = reinterpret_cast <uintptr_t> (info->ExceptionRecord->ExceptionAddress);
  uint64_t        value = 0;

  // Not with reads on: reading the address here would raise the breakpoint again, in here
  if (! hw_break.reads [slot])
  {
    __try { memcpy (&value, reinterpret_cast <void *> (hw_break.address [slot].load ()), hw_break.size [slot]); }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
  }

  hw_break.hits++;

  // The caller: the return address the stack holds at rsp (right for an access in a leaf
  //   function or just after a call; a hint otherwise)
  uintptr_t ret = 0;
  __try { ret = *reinterpret_cast <uintptr_t *> (ctx->Rsp); }
  __except (EXCEPTION_EXECUTE_HANDLER) { }

  auto rva = [](uintptr_t a) -> long long
  {
    return a >= hw_break.exe && a < hw_break.exe + hw_break.exe_len ? static_cast <long long> (a - hw_break.exe) : -1;
  };

  // The callers: unwinds a copy of the context with the exe's unwind data, up to eight frames
  char stack [8 * 20] = { };
  __try
  {
    CONTEXT walk = *ctx;
    char*   out  = stack;

    for (int frame = 0; frame < 8; ++frame)
    {
      DWORD64 image = 0;
      auto*   entry = RtlLookupFunctionEntry (walk.Rip, &image, nullptr);

      if (entry == nullptr)
        break;

      PVOID   data  = nullptr;
      DWORD64 frame_ = 0;
      RtlVirtualUnwind (UNW_FLAG_NHANDLER, image, walk.Rip, entry, &walk, &data, &frame_, nullptr);

      if (walk.Rip == 0)
        break;

      out += sprintf_s (out, stack + sizeof (stack) - out, "%s%llX", frame == 0 ? "" : " ", rva (walk.Rip));
    }
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { }

  if (hw_break.lock.try_lock ())
  {
    if (hw_break.log != nullptr)
      fprintf ( hw_break.log, "%.5f,%u,%d,%llX,%llX,%llu,%s\n", Now (), GetCurrentThreadId (), slot,
                  rva (rip), rva (ret), value, stack );

    hw_break.lock.unlock ();
  }

  return EXCEPTION_CONTINUE_EXECUTION;
}

// DRn = address n, DR7: local enable 2n, R/W at 16+4n (01 write, 11 read or write), length at
//   18+4n (00 1, 01 2, 11 4, 10 8)
int
HwBreakSetAll (void)
{
  DWORD64 dr [hw_break_s::slots] = { };
  DWORD64 dr7 = 0;

  for (int i = 0; i < hw_break_s::slots; ++i)
  {
    dr [i] = hw_break.address [i].load ();

    if (dr [i] == 0)
      continue;

    const uint32_t size = hw_break.size [i];
    const DWORD64  len  = size == 1 ? 0 : size == 2 ? 1 : size == 8 ? 2 : 3;
    const DWORD64  rw   = hw_break.reads [i] ? 3 : 1;

    dr7 |= (1ull << (2 * i)) | (rw << (16 + 4 * i)) | (len << (18 + 4 * i));
  }

  const DWORD self = GetCurrentThreadId ();
  int         done = 0;

  HANDLE snap = CreateToolhelp32Snapshot (TH32CS_SNAPTHREAD, 0);

  if (snap == INVALID_HANDLE_VALUE)
    return 0;

  THREADENTRY32 te = { sizeof (te) };

  for (BOOL ok = Thread32First (snap, &te); ok; ok = Thread32Next (snap, &te))
  {
    if (te.th32OwnerProcessID != GetCurrentProcessId () || te.th32ThreadID == self)
      continue;

    HANDLE thread = OpenThread (THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);

    if (thread == nullptr)
      continue;

    if (SuspendThread (thread) != static_cast <DWORD> (-1))
    {
      CONTEXT ctx = { };
      ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;

      if (GetThreadContext (thread, &ctx))
      {
        ctx.Dr0  = dr [0];
        ctx.Dr1  = dr [1];
        ctx.Dr2  = dr [2];
        ctx.Dr3  = dr [3];
        ctx.Dr7 &= ~0xFFFF00FFull;  // the four breakpoints' enables and conditions
        ctx.Dr7 |= dr7;
        ctx.Dr6  = 0;

        if (SetThreadContext (thread, &ctx))
          ++done;
      }

      ResumeThread (thread);
    }

    CloseHandle (thread);
  }

  CloseHandle (snap);

  return done;
}

std::string
HwBreakCommand (const std::string& a, const std::string& b, const std::string& c, const std::string& d)
{
  if (a.empty ())
  {
    std::string list;

    for (int i = 0; i < hw_break_s::slots; ++i)
    {
      if (hw_break.address [i].load () != 0)
        list += std::format (" {}:{:X}/{}{}", i, hw_break.address [i].load (), hw_break.size [i], hw_break.reads [i] ? "rw" : "");
    }

    return std::format ("hwbreak <address> [<size>] [rw] | hwbreak <handle> +<offset> [<size>] [rw] | hwbreak off; now{}, {} hits",
                          list.empty () ? std::string (" none") : list, hw_break.hits.load ());
  }

  if (a == "off")
  {
    // Kept before the address goes, for the hits that come while the threads are cleared
    for (int i = 0; i < hw_break_s::slots; ++i)
    {
      if (const uintptr_t address = hw_break.address [i].load (); address != 0)
        hw_break.retired [i] = address;

      hw_break.address [i] = 0;
    }

    const int threads = HwBreakSetAll ();

    std::scoped_lock lock (hw_break.lock);

    if (hw_break.log != nullptr)
    {
      fclose (hw_break.log);
      hw_break.log = nullptr;
    }

    return std::format ("Breakpoints off ({} threads), {} hits logged", threads, hw_break.hits.load ());
  }

  uintptr_t address = static_cast <uintptr_t> (strtoull (a.c_str (), nullptr, 16));
  std::string size_text = b;

  // <handle> +<offset>: the entity's object
  if (! b.empty () && b [0] == '+')
  {
    const uint32_t handle = static_cast <uint32_t> (address);
    address = 0;

    // (console commands run with the tracker locked)
    for (auto& [h, actor] : tracker.actors)
    {
      if (h == handle && actor.obj != 0)
        address = actor.obj + static_cast <uintptr_t> (strtoull (b.c_str () + 1, nullptr, 16));
    }

    if (address == 0)
      return std::format ("hwbreak: no tracked entity {:08X} (tracking on?)", handle);

    size_text = c;
  }

  const bool reads = (_stricmp (c.c_str (), "rw") == 0 || _stricmp (d.c_str (), "rw") == 0);

  if (_stricmp (size_text.c_str (), "rw") == 0)
    size_text.clear ();

  uint32_t size = size_text.empty () ? 4 : static_cast <uint32_t> (atoi (size_text.c_str ()));

  if (size != 1 && size != 2 && size != 4 && size != 8)
    size = 4;

  if (address == 0 || (address & (size - 1)) != 0)
    return "hwbreak: the address must be aligned to the size";

  int slot = -1;

  for (int i = 0; i < hw_break_s::slots && slot < 0; ++i)
  {
    if (hw_break.address [i].load () == 0)
      slot = i;
  }

  if (slot < 0)
    return "hwbreak: all four breakpoints are in use (hwbreak off clears them)";

  if (hw_break.exe == 0)
  {
    auto* base = reinterpret_cast <uint8_t *> (GetModuleHandleW (nullptr));
    auto* nt   = reinterpret_cast <IMAGE_NT_HEADERS *> (base + reinterpret_cast <IMAGE_DOS_HEADER *> (base)->e_lfanew);
    hw_break.exe     = reinterpret_cast <uintptr_t> (base);
    hw_break.exe_len = nt->OptionalHeader.SizeOfImage;
  }

  {
    std::scoped_lock lock (hw_break.lock);

    if (hw_break.log == nullptr)
    {
      const std::wstring path = std::wstring (SK_GetConfigPath ()) + LR"(logs\far_hwbreak.csv)";

      hw_break.log  = _wfsopen (path.c_str (), L"w", _SH_DENYWR);
      hw_break.hits = 0;

      if (hw_break.log != nullptr)
        fputs ("time,thread,slot,code_after_access,return_address,value,callers\n", hw_break.log);
    }
  }

  if (hw_break.handler == nullptr)
    hw_break.handler = AddVectoredExceptionHandler (1, HwBreakHandler);

  hw_break.size  [slot] = size;
  hw_break.reads [slot] = reads;
  hw_break.address [slot] = address;

  const int threads = HwBreakSetAll ();

  return std::format ("{} breakpoint {} on {:X} ({} bytes) in {} threads, logging to logs\\far_hwbreak.csv",
                        reads ? "Read/write" : "Write", slot, address, size, threads);
}

// home set | home: a test start point.  Puts the player, or the animal the player rides (class
//   Baa*, within 3 m: the rider follows it), back at the saved position and heading.
struct home_s
{
  bool        set      = false;
  float       pos [3]  = { };
  float       yaw      = 0.0f;
  std::string what;
} home;

uintptr_t
HomeTarget (std::string& what)
{
  auto* player = static_cast <uint8_t *> (SK_FAR_Game_Player ());
  float p [4]  = { };

  if (player == nullptr || ! SafeRead (reinterpret_cast <uintptr_t> (player) + 0x50, p, sizeof (p)))
    return 0;

  uint32_t  capacity = 0;
  uintptr_t table    = 0;

  if (tracker.found &&
      Read (reinterpret_cast <uintptr_t> (tracker.capacity), capacity) &&
      Read (reinterpret_cast <uintptr_t> (tracker.table),    table) && table != 0)
  {
    capacity = std::min (capacity, max_slots);

    for (uint32_t slot = 0; slot < capacity; ++slot)
    {
      struct { uint32_t handle; uint32_t pad; uintptr_t info; } entry;

      if (! Read (table + static_cast <uintptr_t> (slot) * 16, entry))
        break;

      actor_s actor;

      if (entry.handle == 0 || entry.info == 0 || ! ReadActor (slot, entry.handle, entry.info, actor) ||
          actor.obj == 0 || strncmp (actor.type, "Baa", 3) != 0)
        continue;

      float q [4] = { };

      if (SafeRead (actor.obj + 0x50, q, sizeof (q)) &&
          (q [0] - p [0]) * (q [0] - p [0]) + (q [2] - p [2]) * (q [2] - p [2]) < 9.0f)
      {
        what = actor.type;
        return actor.obj;
      }
    }
  }

  what = "player";
  return reinterpret_cast <uintptr_t> (player);
}

void
HomeWrite (uintptr_t obj)
{
  __try
  {
    memcpy (reinterpret_cast <void *> (obj + 0x50), home.pos, sizeof (home.pos));
    memcpy (reinterpret_cast <void *> (obj + 0x94), &home.yaw, sizeof (home.yaw));
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { }
}

// Game thread
void
HomeApply (void)
{
  std::string what;
  uintptr_t   obj = HomeTarget (what);

  if (obj != 0 && home.set)
    HomeWrite (obj);
}

std::string
HomeCommand (const std::string& what)
{
  // home set <x> <y> <z> <heading>: a home given outright (one from before a reload)
  if (what.starts_with ("set "))
  {
    float p [4] = { };

    if (sscanf (what.c_str () + 4, "%f %f %f %f", &p [0], &p [1], &p [2], &p [3]) != 4)
      return "home set <x> <y> <z> <heading>";

    std::string target;
    HomeTarget (target);

    home.pos [0] = p [0]; home.pos [1] = p [1]; home.pos [2] = p [2];
    home.yaw     = p [3];
    home.set     = true;
    home.what    = target;

    return std::format ("Home: ({:.2f} {:.2f} {:.2f}), heading {:.3f}", home.pos [0], home.pos [1], home.pos [2], home.yaw);
  }

  if (what == "set")
  {
    std::string target;
    uintptr_t   obj = HomeTarget (target);

    if (obj == 0 || ! SafeRead (obj + 0x50, home.pos, sizeof (home.pos)) || ! Read (obj + 0x94, home.yaw))
      return "home set: no player";

    home.set  = true;
    home.what = target;

    return std::format ("Home: {} at ({:.2f} {:.2f} {:.2f}), heading {:.3f}", target, home.pos [0], home.pos [1], home.pos [2], home.yaw);
  }

  if (! what.empty () && what != "warp")
    return "home set [<x> <y> <z> <heading>] | home [warp]";

  if (! home.set)
    return "No home yet: home set";

  // home warp: through walls too, with the partner, as the scripts do it
  if (what == "warp")
  {
    const float to [3] = { home.pos [0], home.pos [1], home.pos [2] };

    SK_FAR_DebugTools_PutPlayer (to, home.yaw);

    return std::format ("Warped to ({:.2f} {:.2f} {:.2f}), heading {:.3f}", to [0], to [1], to [2], home.yaw);
  }

  if (! SK_FAR_Input_RunOnGameThread (HomeApply))
    return "The game's input update is not hooked";

  return std::format ("Back to ({:.2f} {:.2f} {:.2f}), heading {:.3f}", home.pos [0], home.pos [1], home.pos [2], home.yaw);
}

constexpr const char* debug_help =
  "FAR.Debug <command>: status | track on/off | filter <text> | only on/off | watch <off:type ...> | fast <u/s> | "
  "record on [<tag>]/off (logs\\far_entity_track_<tag>.csv) | fps <n> (Special K's frame rate limit) | statetiming [on/off] (player state change timing, not saved) | hangwatch [on/off] (names the draw that hangs the graphics card, slower) | log game/scripts/signals on/off | capture A/B [on <event>] [until <event>] [for <s>] (event: script/signal/spawn <name>, loaded) | "
  "capture stop/disarm | pause [on/off] | step [n] | scripts hold/run | dump entities/sources/compare | writes <handle> [<offset>] [for <s>] [reads] (hardware write or access breakpoint) / writes exe <rva> (a static in the exe) | writes stop | motionlog <blend> [<s>] (root motion per layer) | "
  "chapter list | chapter <n> [2b/9s/a2] (start a Chapter Select entry) | clear events/sources/signals | reset peaks | windows on/off (the top bar and its windows) | panel [<name> [on/off]] | "
  "culling [list] [hidden/all/overridden/differs/suspect] | culling draw/hide/auto/game <model> [trigger/cell/everywhere] | culling blink <model>/off | culling where <model> | culling blocks [area] | culling entries [text] | culling import "
  "(map models checked here, and FAR_Culling.ini overrides) | "
  "hitboxes on/off (draw the menus' mouse hit boxes) | hits [on/off] (the last frame's hit tests as text) | "
  "mouse [<x> <y> | off] (hold the menu cursor, UI units) | click [left/right/middle] [<x> <y>] | "
  "drag left/right/middle <x> <y> <seconds> [<reports>] (counts a second, for the map) | wheel <notches> | "
  "screenshot [clean] (Special K's capture, works with the desktop locked) | screenshot last (its file) | "
  "gputime [<frames>] [passes] (the GPU's time for each draw and dispatch, or each pass, logs\\far_gputime.csv) | "
  "gputime skipvs <vs crc> [<quarter 0-3>] / gputime skipvs off (the timed frames skip the game's instanced draws with that vertex shader, in one quarter of the target only if given: what they cost) | "
  "frameprobe [<frames>] [hash] (where the CPU's time of each frame goes: uploads, game logic, update, jobs, the game's creations and spawns; hash: the data of large creations too; logs\\far_frameprobe.txt/.csv) | "
  "buffers [reset] (Reuse Identical Buffers: kept, reused, created) | "
  "arealoading [reset|check [<n>]] (Spread Out Area Loading: the frames' time, the area layouts' time a frame; Faster Area Sorting: inserts, time, objects passed; check: the next n inserts against the game's own counts) | "
  "areas [files|load <x> <y>|auto|cubes <n>] (Detailed Areas Further Away: the cells, their files; load: this cell only; cubes: as if there were only n places for reflections) | "
  "rays [reset|check [<n>]] (Faster Collision Rays: mesh parts whose box overlapped a ray's, and those the ray missed; check: the next n skipped parts with the game's own test) | "
  "scripts (Faster Script Lookups: its table, and every function looked up both ways) | "
  "hdrui [watch|stop] (UI Brightness in HDR; watch: counts the draws to the HDR image by shader, until stop) | "
  "timeline [on|off|save|clear|list [<n>]|issues|waits|times [<text>]|forget|<seconds>] (Show Event Timeline; save: logs\\far_event_timeline.tsv; list: its newest n events; issues: what may have gone wrong; waits: the signals scripts wait for now; times: how long scripts and cutscenes take at 60 FPS and at others; seconds: how much it shows) | "
  "scenes run <n>[,<n>...] [rates:60,60,120] [off:routeends,sceneends] [parts:<n>] [limit:<s>] [quiet:<s>] [slot:<1-3>] [boss[:em<class>][:<s>]] [cut:<s>] [nohit] [quarters:<n>] | scenes stop | scenes status (a robot plays story scenes by the phase list's index at each frame rate, FAR compares what happened: logs\\far_scene_runner.txt; off: without those fixes; parts: story parts to get through; boss: watch the boss's attacks and compare each of them; cut: after this many seconds of blows FAR takes the rest of the boss's quarter; nohit: never hurts the boss (does a part end in time?); quarters: stops hurting it after this many quarters; the saves are put back) | scenes look | scenes things [<m>] (the enemies and objects around the player: logs\\far_things.txt) | scenes way <x> <y> <z> | scenes ray <x> <y> <z> <x> <y> <z> (what the robot sees around the player; its way to a place; what is between two places) | "
  "hackplay <games: 1-48> [fps:60,120,60] [tries:<n>] [tag:<text>] [rec] / hackplay stop / hackplay status (a robot plays them, at each frame rate) | "
  "moves run <file> [char:2B|9S|A2] [weapons:<light>,<heavy>[,<light>,<heavy>]] [rates:60,120] [reps:<n>] [foe:<m>] [tag:<text>] | moves stop | moves status (the same button presses at each frame rate in the Debug Room, from <profile>\\FAR Tests\\<file>.txt; where they take the player each frame: logs\\far_moves_<tag>.tsv; foe: puts the nearest enemy so far ahead before each move) | "
  "uitrace start | mark <text> | stop [<tag>] (how the UI's parts move, frame by frame: logs\\far_uitrace_<tag>.bin) | "
  "movie <name>|next|previous|stop|list|then menu/next/again|status / movie window [on|off] (plays any of the game's movies, from the title screen or the main menu: movie ev0240; list: their names; then: what follows) | "
  "subtitles [watch|stop|all] (Subtitle Background; watch: the texts the game's UI draws, and whose they are, until stop; all: the box behind every text, until said again) | "
  "podspeaker [watch|stop|test] (Pod on the Controller's Speaker: what it plays on, and the last sounds; watch: every voice and Pod sound the game starts, until stop; test: three beeps) | "
  "buttonicons (Button Icons: the controller found, the icons' textures the game loaded, and what they show) | "
  "smalljobs [reset] (Small Jobs on One Thread: each entity pass and level's time on the game's threads and alone; reset: the counts) | "
  "sunshadows [check <frames>] (Faster Sun Shadows: the draws skipped in each cascade; check: does them after all and has the GPU count what they draw) | "
  "steam [reset|ask] (Ask Steam in the Background: FAR's asks, how long Steam took, the time FAR counts and the game's; ask: ask Steam again now) | "
  "mempool [touch|fail <n>] (Reserve Less Memory: what is given back, and how often it came in; touch: reads and writes some of it; fail: the next <n> tries to bring memory in fail) | "
  "uploadcheck [<frames>] (reads back the buffers whose uploads Skip Repeated Uploads skipped, compares with what the game sent; the result in the log) | "
  "jobprobe [<frames>] (the game's parallel jobs: forks, wakes, waits; logs\\far_jobprobe.txt) | "
  "entityprobe [<frames>] (the update's entity passes: each class's time and world queries; logs\\far_entityprobe.txt) | "
  "ratefix on [all]|off|reset|report (the frame-rate fixes' calls and steps, filed by frame rate: is each right at every rate; all = in menus and loads too; logs\\far_ratefix.txt) | "
  "cloth [on|off] (cloth and hair in steps of 1/60 s; off: the game's own calls; its steps, calls and time since the last cloth) | "
  "farrate [<hz>|off|reset|all [<near m> [<in view m>]]] (Far Enemy Updates: idle ordinary enemies far from the players and the camera, and out of view unless farther still, updated <hz> times a second this session; the distances; all: whatever the enemy and the scene, a test; none: its counts) | farrate list (each enemy and why it is updated every frame or not, to logs\\far_farrate.txt) | "
  "jobspin [<us>|setting] (Keep Worker Threads Awake's spin in us in place of the setting's, 0: off; setting: back to it; none: its state and counts) | "
  "key <esc|space|letter|digit|index> [frames] (a key press for the game) | "
  "arcade sweep <first> <last> [seconds] | arcade stop | arcade status (60 vs 120 FPS per Arcade game) | "
  "hack <1-48> [arcade] / hack stop (start an Arcade hacking game in gameplay, end it as lost) | debugroom [1-3] (as the Start Menu's Debug Room; with a save slot loaded into the game first) | token <name> (set one of the scripts' states, such as q031/CLR) | spawn list [text] / spawn <em id|name> [variant] [level] [count] [distance] / spawn status / spawn clear / spawn despawn (enemies, as the Debug Menu's model tool) | enemysweep start [from <emXXXX>] [only <emXXXX>] [secs <s>] [periods <n>] [copies <n>] [radius <m>] [models [only]] [hp <percents>] [levels <levels>] [spots <n>] [free] / enemysweep stop / enemysweep status (every enemy variant at 60 vs 120 FPS: fields that change per frame, to logs\\far_enemy_sweep.log; 20 copies in a ring, in groups of HP (default 5,25,50,75,100 %) and level (default 1,99), with each group's states per rate; the player is held in place and moves between spots unless free) | phase list [pXXX] / phase <index> / phase <pXXX> [<label>] (start a phase at a start point) | save [items] / save find <text> / save money <n> / save item <id> <count> / save give <id> [n] (save data editor) | home set [<x> <y> <z> <heading>] / home [warp] (test start point: the player, or the animal ridden; warp: through walls, with the partner) | test run <file> / test stop / test status (test scripts: wait, hold, press, pad, stick, moveto, expect, replay, any FAR.Debug command) | test record [<file>] / test record stop (record input as a replay script; Pause or Scroll Lock also stops) | debugmenu (open the Debug Menu) | spawner [on|off] (Debug Menu enemy spawner outside the Debug Room) | flag list [text] / flag <name|0xCELL> [on|off] (the Debug Menu's FLAG TOOLS flags; also View > Debug Flags).  Output goes to logs\far_entities.log.";

class SK_FAR_DebugCmd : public SK_ICommand
{
public:
  SK_ICommandResult execute (const char* szArgs) override
  {
    std::string args = szArgs != nullptr ? szArgs : "";

    auto take = [&](void) -> std::string
    {
      const size_t start = args.find_first_not_of (' ');

      if (start == std::string::npos)
      {
        args.clear ();
        return { };
      }

      const size_t end  = args.find (' ', start);
      std::string  word = args.substr (start, end == std::string::npos ? std::string::npos : end - start);

      args = end == std::string::npos ? std::string () : args.substr (end + 1);

      for (char& c : word)
        c = static_cast <char> (tolower (static_cast <unsigned char> (c)));

      return word;
    };

    auto rest = [&](void) -> std::string
    {
      const size_t start = args.find_first_not_of (' ');
      return start == std::string::npos ? std::string () : args.substr (start);
    };

    const std::string cmd = take ();
    std::string       result;

    if (! tracker.found)
      return SK_ICommandResult ("FAR.Debug", szArgs, "The entity table was not found", false);

    {
      std::scoped_lock lock (tracker.lock);

      if (cmd.empty () || cmd == "help")
        result = debug_help;

      else if (cmd == "status")
        result = Status ();

      else if (cmd == "track")
        SetTracking (ParseOnOff (take (), tracker.enabled));

      else if (cmd == "filter")
        strncpy_s (tracker.filter, rest ().c_str (), _TRUNCATE);

      else if (cmd == "only")
        tracker.only_matching = ParseOnOff (take (), tracker.only_matching);

      else if (cmd == "watch")
        SetWatchFields (rest ().c_str ());

      else if (cmd == "fast")
        tracker.fast_speed = std::max (0.0f, static_cast <float> (atof (rest ().c_str ())));

      // record on [<tag>] | off   (rec in test scripts, where record records the input)
      else if (cmd == "record" || cmd == "rec")
      {
        const bool enable = ParseOnOff (take (), tracker.recording);

        tracker.csv_tag = take ();
        SetRecording (enable);
      }

      else if (cmd == "fps")
      {
        const int fps = atoi (take ().c_str ());

        SetTargetFPS (fps);
        result = std::format ("Special K's frame rate limit is {} now", fps);
      }

      else if (cmd == "statetiming")
      {
        // For A/B tests only: the setting itself (FAR.FrameRate/PlayerStateTiming) is not changed
        if (std::string arg = take (); arg == "sub")
          SK_FAR_FPSFixes_SetStateTimingSub (ParseOnOff (take (), true));
        else if (! arg.empty ())
          SK_FAR_FPSFixes_SetStateTiming (ParseOnOff (arg, true));

        result = SK_FAR_FPSFixes_StateTimingStatus ();
      }

      else if (cmd == "log")
      {
        const std::string what = take ();
        bool* flag = what == "game"    ? &tracker.log_game    :
                     what == "scripts" ? &tracker.log_scripts :
                     what == "signals" ? &tracker.log_signals : nullptr;

        if (flag != nullptr)
          *flag = ParseOnOff (take (), *flag);
        else
          result = "log game|scripts|signals on|off";
      }

      // capture A|B [on script|signal|spawn <name> | on loaded] [for <seconds>]
      //   capture stop | capture disarm
      else if (cmd == "capture")
      {
        const std::string what = take ();

        if (! tracker.enabled)
          result = "Tracking is off";

        else if (what == "stop")
          StopCapture ();

        else if (what == "disarm")
        {
          tracker.trigger.capture = -1;
          AddEvent ("Frame-rate capture trigger disarmed");
        }

        else if (what == "a" || what == "b")
        {
          int         kind      = trigger_kind_e::now;
          int         stop_kind = -1;
          std::string text, stop_text;
          double      duration  = 0.0;

          const char* usage =
            "capture A|B [on <event>] [until <event>] [for <seconds>], event = script|signal|spawn <name> or loaded";

          // <event>: a kind, and a name for all but loaded
          auto event = [&](int& k, std::string& name)
          {
            const std::string word = take ();

            k = -1;

            for (int n = 1; n < trigger_kind_e::count; ++n)
            {
              if (word == trigger_kind_names [n])
                k = n;
            }

            if (k < 0)
              return false;

            if (k != trigger_kind_e::loaded)
              name = take (); // lower case; matching ignores case anyway

            return true;
          };

          for (std::string word = take (); ! word.empty () && result.empty (); word = take ())
          {
            if      (word == "on")    { if (! event (kind,      text))      result = usage; }
            else if (word == "until") { if (! event (stop_kind, stop_text)) result = usage; }
            else if (word == "for")   duration = atof (take ().c_str ());
            else                      result = usage;
          }

          if (result.empty ())
            ArmCapture (what == "a" ? 0 : 1, kind, text, duration, stop_kind, stop_text);
        }

        else
          result = "capture A|B [on <event>] [until <event>] [for <seconds>] | capture stop | capture disarm";
      }

      else if (cmd == "dump")
      {
        const std::string what = take ();

        if      (what == "entities" || what == "actors") DumpSnapshot ();
        else if (what == "sources") DumpSources  ();
        else if (what == "compare") DumpCompare  ();
        else                        result = "dump entities|sources|compare";
      }

      else if (cmd == "clear")
      {
        const std::string what = take ();

        if      (what == "events")  tracker.events.clear ();
        else if (what == "sources") tracker.source_counts.clear ();
        else if (what == "signals") { tracker.signal_counts.clear (); tracker.signal_log.clear (); }
        else                        result = "clear events|sources|signals";
      }

      else if (cmd == "reset")
      {
        for (auto& [handle, actor] : tracker.actors)
          actor.peak = 0.0f;
      }

      // writes <handle> [<offset>] [for <s>] [reads] | writes stop
      else if (cmd == "writes")
      {
        const std::string what = take ();

        if (what == "stop")
          StopWriteWatch ("by hand");

        else if (! what.empty ())
        {
          const bool     in_exe  = (what == "exe");   // writes exe <rva>: a static in the game's image
          const uint32_t handle  = in_exe ? 0 : static_cast <uint32_t> (strtoul (what.c_str (), nullptr, 16));
          uint32_t       offset  = 0x50;
          double         seconds = 30.0;
          bool           reads   = false;

          for (std::string word = take (); ! word.empty (); word = take ())
          {
            if      (word == "for")   seconds = atof (take ().c_str ());
            else if (word == "reads") reads   = true;
            else                      offset  = static_cast <uint32_t> (strtoul (word.c_str (), nullptr, 16));
          }

          result = StartWriteWatch (handle, offset, seconds, reads, in_exe);
        }

        else
          result = "writes <handle> [<offset hex, default 50>] [for <s>] [reads] | writes exe <rva hex> [for <s>] [reads] | writes stop";
      }

      // objlog <handle> | objlog type <class>  [<size hex>] [for <s>] [resets] [all] | objlog stop
      else if (cmd == "objlog")
      {
        const std::string what = take ();

        if (what == "stop")
        {
          obj_log.armed.type.clear ();
          StopObjLog ("by hand");
        }

        else if (! what.empty ())
        {
          const bool     on_spawn = what == "type";
          const std::string type  = on_spawn ? take () : std::string ();
          const uint32_t handle   = on_spawn ? 0 : static_cast <uint32_t> (strtoul (what.c_str (), nullptr, 16));
          uint32_t       size     = 0x30000;
          double         seconds  = 30.0;
          bool           resets   = false,
                         all      = false;

          for (std::string word = take (); ! word.empty (); word = take ())
          {
            if      (word == "for")    seconds = atof (take ().c_str ());
            else if (word == "resets") resets  = true;
            else if (word == "all")    all     = true;
            else                       size    = static_cast <uint32_t> (strtoul (word.c_str (), nullptr, 16));
          }

          if (on_spawn && type.empty ())
            result = "objlog type <class> [<size hex>] [for <s>] [resets] [all]";
          else if (on_spawn)
          {
            obj_log.armed = { type, size, seconds, resets, all };
            result = "Object log armed for the next spawn of " + type;
          }
          else
            result = StartObjLog (handle, size, seconds, resets, all);
        }

        else
          result = "objlog <handle> | objlog type <class>  [<size hex, default 30000>] [for <s>] [resets] [all] | objlog stop";
      }

      // hwbreak <address> [<size>] [rw] | hwbreak <handle> +<offset> [<size>] [rw] | hwbreak off (up to four)
      else if (cmd == "hwbreak")
      {
        const std::string a = take ();
        const std::string b2 = take ();
        const std::string c = take ();
        const std::string d = take ();
        result = HwBreakCommand (a, b2, c, d);
      }

      // drawlog [<frames, default 2> [<PS constant buffer slot to dump> [<floats, default 64>]]]
      //   | drawlog <frames> ps <pixel shader CRC> (waits for its first draw) | drawlog stop
      else if (cmd == "drawlog")
      {
        extern std::string SK_FAR_StartDrawLog (int frames, int cb_slot, int cb_floats, uint32_t wait_ps);
        extern std::string SK_FAR_StopDrawLog  (void);
        const std::string n      = take ();
        const std::string slot   = take ();
        const std::string floats = take ();

        if (n == "stop")
          result = SK_FAR_StopDrawLog ();

        // drawlog <frames> ps <crc>: from the first draw with that pixel shader
        else if (slot == "ps")
          result = SK_FAR_StartDrawLog ( n.empty () ? 2 : atoi (n.c_str ()), -1, 64,
                                         static_cast <uint32_t> (strtoul (floats.c_str (), nullptr, 16)) );

        else
          result = SK_FAR_StartDrawLog ( n.empty      () ?  2 : atoi (n.c_str      ()),
                                         slot.empty   () ? -1 : atoi (slot.c_str   ()),
                                         floats.empty () ? 64 : atoi (floats.c_str ()), 0 );
      }

      // gputime [<frames>] [passes]: passes times whole passes, not each draw
      else if (cmd == "gputime")
      {
        extern std::string SK_FAR_StartGPUTime (int frames, bool passes);
        std::string n      = take ();
        std::string passes = take ();

        if (n == "passes")
          std::swap (n, passes);

        if (n == "skipvs")
        {
          extern std::string SK_FAR_GPUTime_SkipVS (const std::string& crc, const std::string& quarter);
          result = SK_FAR_GPUTime_SkipVS (passes, take ());
        }

        else
          result = SK_FAR_StartGPUTime (n.empty () ? 8 : atoi (n.c_str ()), passes == "passes");
      }

      // hangwatch [on|off]
      else if (cmd == "hangwatch")
      {
        extern std::string SK_FAR_HangWatch_Command (const std::string& arg);
        result = SK_FAR_HangWatch_Command (take ());
      }

      // jobprobe [<frames>]
      else if (cmd == "jobprobe")
      {
        extern std::string SK_FAR_StartJobProbe (int frames);
        const std::string n = take ();
        result = SK_FAR_StartJobProbe (n.empty () ? 300 : atoi (n.c_str ()));
      }

      // entityprobe [<frames>]
      else if (cmd == "entityprobe")
      {
        extern std::string SK_FAR_StartEntityProbe (int frames);
        const std::string n = take ();
        result = SK_FAR_StartEntityProbe (n.empty () ? 200 : atoi (n.c_str ()));
      }

      // ratefix on [all]|off|reset|report
      else if (cmd == "ratefix")
      {
        const std::string a = take ();
        const std::string b = take ();
        result = SK_FAR_RateProbe_Command (b.empty () ? a : a + " " + b);
      }

      // cloth [on|off]
      else if (cmd == "cloth")
        result = SK_FAR_FPSFixes_ClothCommand (take ());

      // farrate [<hz>|off|reset|all|list [<near m> [<in view m>]]]
      else if (cmd == "farrate")
      {
        const std::string a = take ();
        const std::string b = take ();
        const std::string c = take ();
        result = SK_FAR_EntityRate_Command (a, b, c);
      }

      // jobspin [<us>|setting]
      else if (cmd == "jobspin")
      {
        extern std::string SK_FAR_JobSpin (int us);
        const std::string n = take ();
        result = SK_FAR_JobSpin (n.empty () ? -1 : n == "setting" ? -2 : std::max (0, atoi (n.c_str ())));
      }

      // frameprobe [<frames>]
      else if (cmd == "frameprobe")
      {
        extern std::string SK_FAR_StartFrameProbe (int frames, bool hash);
        std::string n    = take ();
        std::string hash = take ();

        if (n == "hash")
          std::swap (n, hash);

        result = SK_FAR_StartFrameProbe (n.empty () ? 300 : atoi (n.c_str ()), hash == "hash");
      }

      // buffers [reset]: Reuse Identical Buffers' counts
      else if (cmd == "buffers")
      {
        extern std::string SK_FAR_BufferReuse_Status (bool reset);
        result = SK_FAR_BufferReuse_Status (take () == "reset");
      }

      // arealoading [reset|check [<n>]]: Spread Out Area Loading's times, Faster Area Sorting's counts
      else if (cmd == "arealoading")
      {
        const std::string what = take ();

        if (what == "reset")
          SK_FAR_AreaLoading_Reset ();

        else if (what == "check")
        {
          const std::string n = take ();
          SK_FAR_AreaLoading_Check (n.empty () ? 5000 : atoi (n.c_str ()));
        }

        result = SK_FAR_AreaLoading_Status ();
      }

      // areas [files|load <x> <y>|auto|cubes <n>]: Detailed Areas Further Away
      else if (cmd == "areas")
      {
        const std::string what = take ();

        if (what == "load")
        {
          const std::string x = take (), y = take ();

          if (! (x.empty () || y.empty ()))
            SK_FAR_DetailedAreas_LoadOne (true, atoi (x.c_str ()), atoi (y.c_str ()));
        }

        else if (what == "auto")
          SK_FAR_DetailedAreas_LoadOne (false, -1, -1);

        else if (what == "cubes")
          SK_FAR_DetailedAreas_CubeLimit (atoi (take ().c_str ()));

        result = what == "files" ? SK_FAR_DetailedAreas_Files ()
                                 : SK_FAR_DetailedAreas_Status ();
      }

      // rays [reset|check [<n>]]: Faster Collision Rays' counts
      else if (cmd == "rays")
      {
        const std::string what = take ();

        if (what == "reset")
          SK_FAR_Rays_Reset ();

        else if (what == "check")
        {
          const std::string n = take ();
          SK_FAR_Rays_Check (n.empty () ? 100000 : atoi (n.c_str ()));
        }

        result = SK_FAR_Rays_Status ();
      }

      // difficulty [0-3|rebalance|iron|lockon on|off|reset]: what the rebalance does (not saved)
      else if (cmd == "difficulty")
      {
        const std::string what = take ();

        result = SK_FAR_Difficulty_Debug (what, take ());
      }

      // scripts: Faster Script Lookups' table, checked against the game's list
      else if (cmd == "scripts")
      {
        result = SK_FAR_Scripts_Status ();
      }

      // smalljobs [reset]: Small Jobs on One Thread's times
      else if (cmd == "smalljobs")
      {
        result = SK_FAR_SmallJobs_Status (take () == "reset");
      }

      // sunshadows [check <frames>]: Faster Sun Shadows' skipped draws, and whether they would have drawn
      else if (cmd == "sunshadows")
      {
        int check = 0;

        if (take () == "check")
          check = std::max (1, atoi (take ().c_str ()));

        result = SK_FAR_SunShadows_Status (check);
      }

      // hdrui [watch|stop]: UI Brightness, and which shaders drew the UI in HDR
      else if (cmd == "hdrui")
      {
        result = SK_FAR_HDRUI_Status (take ());
      }

      // timeline [on|off|save|clear|list [<n>]|issues|waits|times [<text>]|forget|<seconds>]: Show Event Timeline (on and off: this session only)
      else if (cmd == "timeline")
      {
        const std::string what = take ();

        if (what == "on" || what == "off")
        {
          __FAR_EventTimeline = what == "on";
          result              = "Event timeline " + what;
        }

        else
          result = SK_FAR_EventTimeline_Command (what, take ());
      }

      // subtitles [watch|stop|all]: Subtitle Background, and the UI's texts
      else if (cmd == "subtitles")
      {
        result = SK_FAR_Subtitles_Status (take ());
      }

      // podspeaker [watch|stop|test]: Pod on the Controller's Speaker
      else if (cmd == "podspeaker")
      {
        result = SK_FAR_PodSpeaker_Status (take ());
      }

      // buttonicons: Button Icons
      else if (cmd == "buttonicons")
      {
        result = SK_FAR_ButtonIcons_Status ();
      }

      // mempool [touch|fail <n>]: Reserve Less Memory
      else if (cmd == "mempool")
      {
        const std::string what = take ();

        result = SK_FAR_MemoryPools_Status (what, atoi (take ().c_str ()));
      }

      // steam [reset|ask]: Ask Steam in the Background's asks and answers
      else if (cmd == "steam")
      {
        result = SK_FAR_SteamCalls_Status (take ());
      }

      // uploadcheck [<frames>]
      else if (cmd == "uploadcheck")
      {
        extern std::string SK_FAR_CheckRepeatUploads (int frames);
        const std::string n = take ();
        result = SK_FAR_CheckRepeatUploads (n.empty () ? 60 : atoi (n.c_str ()));
      }

      // motionlog <blend hex> [<s>]
      else if (cmd == "motionlog")
      {
        const std::string what = take ();
        const std::string secs = take ();

        result = what.empty () ? "motionlog <blend hex> [<seconds, default 5>]"
                               : StartMotionLog (static_cast <uintptr_t> (strtoull (what.c_str (), nullptr, 16)),
                                                 secs.empty () ? 5.0 : atof (secs.c_str ()));
      }

      // chapter list | chapter <n> [2b|9s|a2]
      else if (cmd == "chapter")
      {
        const std::string what = take ();

        if (what == "list")
        {
          for (int i = 0, count = ChapterCount (); i < count; ++i)
          {
            chapter_info_s info;

            if (ReadChapter (i, info))
              result += ChapterName (info) + "\n";
          }

          if (result.empty ())
            result = "The chapter list is not loaded";
        }

        else if (! what.empty () && isdigit (static_cast <unsigned char> (what [0])))
        {
          const std::string who = take ();
          int character = -1;

          for (int c = 0; c < 3; ++c)
            if (_stricmp (who.c_str (), chapter_characters [c]) == 0)
              character = c;

          if (! who.empty () && character < 0)
            result = "chapter <n> [2b|9s|a2]";
          else
          {
            result = RequestChapter (atoi (what.c_str ()), character);

            if (result.empty ())
              result = std::format ("Chapter {} starts on the next frame", what);
          }
        }

        else
          result = std::format ("chapter list | chapter <n> [2b|9s|a2]  (last started: {}{})",
                                  chapters.started.load (), chapters.failed ? ", failed" : "");
      }

      // phase list [pXXX] | phase <index> | phase <pXXX> <label>
      else if (cmd == "phase")
      {
        const std::string what = take ();

        auto parse_phase = [](const std::string& w) -> int
        {
          if (w.size () != 4 || w [0] != 'p')
            return -1;
          char* end = nullptr;
          const long v = strtol (w.c_str () + 1, &end, 16);
          return (end != nullptr && *end == '\0') ? static_cast <int> (v) : -1;
        };

        if (what == "list")
        {
          const int only = parse_phase (take ());

          for (int i = 0; i < static_cast <int> (std::size (phase_entries)); ++i)
          {
            const phase_entry_s& e = phase_entries [i];

            if (only < 0 || e.phase == only)
              result += std::format ( "{} p{:03x} {} ({}){}{}\n", i, e.phase, e.label, e.room,
                                        e.restart ? " restart" : "", e.unused ? " unused" : "" );
          }

          if (result.empty ())
            result = "No such phase; phases: p100 p200 p300 p400 pf00 pf10 pf20 pf30 pf31 pf40 pf50 pf60 pfa0";
        }

        else if (! what.empty () && isdigit (static_cast <unsigned char> (what [0])))
          result = RequestPhase (atoi (what.c_str ()));

        else if (const int phase = parse_phase (what); phase >= 0)
        {
          const std::string label = rest ();
          int index = -1;

          for (int i = 0; i < static_cast <int> (std::size (phase_entries)); ++i)
            if (phase_entries [i].phase == phase && (label.empty () ? true : _stricmp (phase_entries [i].label, label.c_str ()) == 0))
            {
              index = i;
              break;
            }

          result = index >= 0 ? RequestPhase (index)
                              : std::format ("p{:03x} has no start point '{}' (phase list p{:03x})", phase, label, phase);
        }

        else
          result = "phase list [pXXX] | phase <index> | phase <pXXX> [<label>]  (labels: phase list)";
      }

      // scenes run <n> ... | scenes stop | scenes status
      else if (cmd == "scenes")
        result = SK_FAR_SceneRunner_Command (rest ());

      else if (cmd == "moves")
        result = SK_FAR_MoveTest_Command (rest ());

      else if (cmd == "hackplay")
        result = SK_FAR_HackPlayer_Command (rest ());

      // uitrace start | mark <text> | stop [<tag>]
      else if (cmd == "uitrace")
      {
        const std::string what = take ();
        result = SK_FAR_UITrace_Command (what, rest ());
      }

      // movie <name>|next|previous|stop|list|then menu/next/again|status | movie window [on|off]
      else if (cmd == "movie")
      {
        const std::string args = rest ();

        if (args.starts_with ("window"))
        {
          ui.movie_player = SK_FAR_MoviePlayer_Available () && ParseOnOff (args.size () > 7 ? args.substr (7) : "", ui.movie_player);
          ui.tools       |= ui.movie_player;

          result = ui.movie_player ? "Movie Player window open (debug tools' top bar: Tools > Movie Player)" : "Movie Player window closed";
        }

        else
          result = SK_FAR_MoviePlayer_Command (args);
      }

      // test run <file> | test stop | test status
      else if (cmd == "test")
      {
        const std::string what = take ();

        if (what == "run" && ! rest ().empty ())
          result = AutoplayRun (rest ());
        else if (what == "stop")
        {
          autoplay.stop = true;
          result = autoplay.running.load () ? "Stopping the test script" : "No test script is running";
        }
        else if (what == "record")
        {
          if (rest () == "stop")
            result = RecorderStop ();
          else
            result = RecorderStart (rest (), { });
        }
        else if (what == "status" || what.empty ())
          result = AutoplayStatus () + (recorder.on.load () ? std::format ("Recording: {:.1f} s\n", InputSeconds (recorder.t0)) : std::string ());
        else
          result = "test run <file> | test stop | test status | test record [<file>] | test record stop";
      }

      // save items | save find <text> | save money <n> | save item <id> <count> | save give <id> [n]
      else if (cmd == "save")
      {
        const std::string what = take ();
        const std::string a    = take ();
        const std::string b    = take ();

        if (what == "items" || what.empty ())
          result = ListItems ();
        else if (what == "money" && ! a.empty ())
          result = QueueMoney (atoll (a.c_str ()));
        else if (what == "item" && ! a.empty () && ! b.empty ())
          result = QueueItem (atoi (a.c_str ()), atoi (b.c_str ()), true);
        else if (what == "give" && ! a.empty ())
          result = QueueItem (atoi (a.c_str ()), b.empty () ? 1 : atoi (b.c_str ()), false);
        else if (what == "find")
          result = FindItems (b.empty () ? a : a + " " + b + (args.empty () ? "" : " " + rest ()));
        else
          result = "save [items] | save find <text> | save money <n> | save item <id> <count> | save give <id> [n]";
      }

      // home set | home
      else if (cmd == "home")
      {
        std::string what = take ();
        std::string more = rest ();

        result = HomeCommand (more.empty () ? what : what + " " + more);
      }

      // pause [on|off] | step [n] | scripts hold|run
      else if (cmd == "pause")
      {
        if (! timectl.available)
          result = "The game's time scale is not known in this build";
        else
          SetPaused (ParseOnOff (take (), ! timectl.paused));
      }

      else if (cmd == "step")
      {
        if (! timectl.available)
          result = "The game's time scale is not known in this build";
        else
        {
          const std::string n = take ();
          StepFrames (n.empty () ? 1 : atoi (n.c_str ()));
        }
      }

      else if (cmd == "scripts")
      {
        const std::string what = take ();

        if      (what == "hold") timectl.freeze_scripts = true;
        else if (what == "run")  timectl.freeze_scripts = false;
        else                     result = "scripts hold|run (while paused)";
      }

      else if (cmd == "windows")
        ui.tools = ParseOnOff (take (), ui.tools);

      // panel [<name> [on|off]]: open or close a panel's window (the debug tools' top bar with it)
      else if (cmd == "panel")
      {
        const std::string name = take ();
        const std::string what = take ();

        int found = -1;

        for (int i = 0; i < panel_count; ++i)
          if (name == panels [i].console)
            found = i;

        if (name == "actors") // the panel's old name
          found = panel_actors;

        if (found < 0)
        {
          result = "panel <name> [on|off]:";

          for (int i = 0; i < panel_count; ++i)
            result += std::format (" {}{}", panels [i].console, ui.windows [i] ? " (open)" : "");

          if (! ui.tools)
            result += "  (debug tools closed)";
        }

        else if (! panels [found].available ())
          result = std::format ("{}: {}", panels [found].console, panels [found].unavailable);

        else
        {
          ui.windows [found] = what.empty () || what == "window" ? true  // window/back: the old words
                             :                     what == "back"   ? false
                             : ParseOnOff (what, ui.windows [found]);
          ui.tools          |= ui.windows [found];

          result = std::format ("{} window {}", panels [found].name, ui.windows [found] ? "open" : "closed");
        }
      }

      // culling [list] [hidden|all|overridden|differs] | culling draw|hide|auto|game <model> [trigger|cell|everywhere]
      //   | culling blink <model>|off   (the Manual Culling window as text)
      else if (cmd == "culling")
      {
        const std::string what = take ();
        const std::string arg1 = take ();
        const std::string arg2 = take ();

        result = SK_FAR_Culling_Command (what, arg1, arg2);
      }

      // hitboxes on|off | hits [on|off] | mouse [<x> <y> | off] | click [button] [<x> <y>]
      else if (cmd == "hitboxes")
      {
        if (! menu_dbg.hooked_hits)
          result = "The menu hit test was not found in this build";
        else
        {
          menu_dbg.overlay = ParseOnOff (take (), menu_dbg.overlay);
          result = std::format ("Menu hit boxes {}", menu_dbg.overlay ? "shown" : "hidden");
        }
      }

      else if (cmd == "hits")
      {
        const std::string what = take ();

        if      (what == "off") { menu_dbg.logging = false; result = "Menu hit tests are no longer recorded (unless hit boxes are shown)"; }
        else if (what == "on")  { menu_dbg.logging = true;  result = "Recording menu hit tests"; }
        else                      result = DumpMenuHits ();
      }

      else if (cmd == "mouse")
      {
        const std::string x = take ();
        const std::string y = take ();

        result = MenuMouse (x, y);
      }

      else if (cmd == "click")
      {
        std::vector <std::string> words;

        for (std::string word = take (); ! word.empty (); word = take ())
          words.push_back (word);

        result = MenuClick (words);
      }

      else if (cmd == "drag")
      {
        std::vector <std::string> words;

        for (std::string word = take (); ! word.empty (); word = take ())
          words.push_back (word);

        result = MenuDrag (words);
      }

      else if (cmd == "wheel")
      {
        std::scoped_lock lock (menu_dbg.lock);

        menu_dbg.inject.wheel = atoi (take ().c_str ());
        result = std::format ("The mouse wheel turns by {} notches in the next frame", menu_dbg.inject.wheel);
      }

      else if (cmd == "screenshot")
        result = Screenshot (take ());

      else if (cmd == "token")
        result = HapTokenCommand (rest ());

      else if (cmd == "debugroom")
        result = DebugRoomCommand (take ());

      else if (cmd == "debugmenu")
        result = SK_FAR_Input_OpenDebugMenu () ? "Debug Menu key pressed for the next frame"
                                               : "The Debug Menu opener was not found in this build";

      else if (cmd == "spawner")
        result = SpawnerCommand (take ());

      else if (cmd == "flag")
      {
        const std::string what  = take ();
        const std::string state = take ();

        result = DebugFlagCommand (what, state);
      }

      else if (cmd == "spawn")
      {
        std::vector <std::string> words;

        for (std::string word = take (); ! word.empty (); word = take ())
          words.push_back (word);

        result = SpawnCommand (words);
      }

      else if (cmd == "enemysweep")
      {
        std::vector <std::string> words;

        for (std::string word = take (); ! word.empty (); word = take ())
          words.push_back (word);

        result = EnemySweepCommand (words);
      }

      else if (cmd == "hack")
      {
        const std::string which  = take ();
        const std::string option = take ();

        result = HackCommand (which, option);
      }

      else if (cmd == "arcade")
      {
        const std::string what = take ();
        const std::string x    = take ();
        const std::string y    = take ();
        const std::string z    = take ();

        result = ArcadeCommand (what, x, y, z);
      }

      // key <esc | space | letter or digit | game key index> [frames, default 6]
      else if (cmd == "key")
      {
        const std::string name   = take ();
        const std::string count  = take ();
        const int         frames = count.empty () ? 6 : atoi (count.c_str ());

        int index = -1;

        if      (name == "esc" || name == "escape") index = 145;
        else if (name == "space")                   index = ' ';
        else if (name.size () == 1 && isalnum (static_cast <unsigned char> (name [0])))
          index = toupper (static_cast <unsigned char> (name [0]));
        else if (! name.empty () && isdigit (static_cast <unsigned char> (name [0])))
          index = atoi (name.c_str ());

        if (index < 0)
          result = "key <esc|space|letter|digit|index> [frames]";
        else
          result = SK_FAR_Input_InjectKey (index, frames)
                 ? std::format ("Key {} held for {} input updates", index, frames)
                 : std::string ("The game's key arrays or input update were not found");
      }

      else
        result = std::string ("Unknown command. ") + debug_help;

      if (result.empty ())
        result = Status ();
    }

    return SK_ICommandResult ("FAR.Debug", szArgs, result.c_str (), true);
  }

  const char* getHelp (void) noexcept override { return debug_help; }

  int getNumArgs         (void) noexcept override { return 1; }
  int getNumOptionalArgs (void) noexcept override { return 1; }
};

} // namespace

void
SK_FAR_DebugTools_RegisterCommands (void)
{
  static bool registered = false;

  if (! std::exchange (registered, true))
    SK_GetCommandProcessor ()->AddCommand ("FAR.Debug", new SK_FAR_DebugCmd ());
}

// FAR is unloading (exit, or a reload): close the files it writes.  They are opened deny-write,
//   so a reloaded copy could not open them again while this copy still held them.
// For the scene runner (scene_runner.cpp)
bool
SK_FAR_DebugTools_Robot (bool on)
{
  static bool ours = false;

  if (on == ours)
    return true;

  if (on && autoplay.running.load ())
    return false;

  if (on)
    AutoplayFind ();

  autoplay.buttons = 0;
  autoplay.lx = autoplay.ly = autoplay.rx = autoplay.ry = 0;

  // (As a test script does: no script can start meanwhile)
  autoplay.stop    = false;
  autoplay.running = on;
  autoplay.pad_on  = on;

  if (on)
    SK_XInput_VirtualPad = AutoplayPad;

  ours = on;

  return true;
}

std::string
SK_FAR_DebugTools_Hack (int game)
{
  return HackCommand (game > 0 ? std::to_string (game) : "stop", "");
}

int
SK_FAR_DebugTools_PlayerLevel (void)
{
  int32_t level = 0;

  if (const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ()); player != 0 && FindPlayerLevel ())
    Read (player + player_level.level, level);

  return level > 0 && level < 1000 ? level : 0;
}

int
SK_FAR_DebugTools_ItemCount (int id)
{
  return FindSaveEditor () ? ItemCount (id) : 0;
}

int
SK_FAR_DebugTools_PodProgram (int program)
{
  constexpr size_t first = 0x38734; // (exe+14949F8, asked at exe+529212)

  uint8_t* const image = LiveSaveImage ();
  int32_t        now   = 0;

  if (image == nullptr)
    return 0;

  memcpy (&now, image + first, sizeof (now));

  if (program >= 0 && program <= 24)
    memcpy (image + first, &program, sizeof (program));

  return now;
}

const uint8_t*
SK_FAR_DebugTools_LiveSave (void)
{
  return LiveSaveImage ();
}

void
SK_FAR_DebugTools_RaisePlayer (int level)
{
  player_level.wish = level;
}

void
SK_FAR_DebugTools_RobotPad (uint32_t buttons, float x, float y, float turn, float tilt)
{
  autoplay.buttons = buttons;
  autoplay.lx      = AutoplayAxis (x);
  autoplay.ly      = AutoplayAxis (y);
  autoplay.rx      = AutoplayAxis (turn);
  autoplay.ry      = AutoplayAxis (tilt);
}

void
SK_FAR_DebugTools_Screenshot (void)
{
  Screenshot ("clean");
}

bool
SK_FAR_DebugTools_RobotSees (float pos [3], float cam [3], float look [3])
{
  return AutoplayPlayerPos (pos [0], pos [1], pos [2]) && AutoplayCamera (cam, look);
}

// The game's own way to move the player (the scripts' Pl0000.setPosRotResetHap), from where its body
//   was too, with the Pod and the partner: a new position alone goes as far as the next wall
using WarpPlayer_pfn = void (*)(void* player, const float pos [4], const float rot [4], int, float);

static WarpPlayer_pfn warp_player = nullptr;

static bool
WarpPlayer (void* player, const float* pos, const float* rot)
{
  __try
  {
    warp_player (player, pos, rot, 0, 0.0f);
    return true;
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void
SK_FAR_DebugTools_PutPlayer (const float pos [3], float heading)
{
  static uint8_t* const site = SK_FAR_Input_FindPattern ( "Player warp",
    "55 56 57 41 54 41 55 48 8D 68 A9 48 81 EC A0 00 00 00 81 B9 ?? ?? 00 00 D3 00 00 00" );

  if (site != nullptr && site [-3] == 0x48 && site [-2] == 0x8B && site [-1] == 0xC4)
    warp_player = reinterpret_cast <WarpPlayer_pfn> (site - 3);

  memcpy (home.pos, pos, sizeof (float) * 3);

  home.yaw = heading;
  home.set = true;

  if (warp_player == nullptr)
  {
    SK_FAR_Input_RunOnGameThread (HomeApply);
    return;
  }

  SK_FAR_Input_RunOnGameThread ([]
  {
    alignas (16) const float to  [4] = { home.pos [0], home.pos [1], home.pos [2], 1.0f },
                             rot [4] = { 0.0f, home.yaw, 0.0f, 1.0f };

    if (void* player = SK_FAR_Game_Player (); player != nullptr)
      WarpPlayer (player, to, rot);
  });
}

// The save of a game just begun, from the game's own two functions for it: level 1, 15 small, 5 medium
//   and 1 large recovery items, the empty places of the lists marked as such (exe+9c37c0), and the first
//     two weapons, in both sets (exe+9c36b0)
using NewGameImage_pfn = void* (*)(uint8_t* image);

static bool
CallNewGameImage (NewGameImage_pfn make, NewGameImage_pfn arm, uint8_t* image)
{
  __try                                { make (image); arm (image); return true; }
  __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

std::string
SK_FAR_DebugTools_NewGameImage (void)
{
  static uint8_t* const site = SK_FAR_Input_FindPattern ( "New game's save",
    "48 89 5C 24 08 57 48 83 EC 20 33 C0 48 8B D9 48 89 01 33 D2 48 89 41 08 41 B8 00 00 03 00 48 83 C1 70" );

  static uint8_t* const arms = SK_FAR_Input_FindPattern ( "New game's weapons",
    "40 53 48 83 EC 20 48 8D 99 60 05 03 00 33 C0 48 8D 0D ?? ?? ?? ?? C7 83 88 81 00 00" );

  // (The file has 12 bytes before what the game keeps in memory)
  std::string file (save_file_size, '\0');

  if (site == nullptr || arms == nullptr ||
        ! CallNewGameImage (reinterpret_cast <NewGameImage_pfn> (site), reinterpret_cast <NewGameImage_pfn> (arms), reinterpret_cast <uint8_t *> (file.data ()) + 12))
    return "";

  return file;
}

// A whole save (SlotData_#.dat) into the live save image on the next time step, before the world's
//   memory is refilled and a phase starts: the player is then made with the save's level, chips and
//     weapons, as after loading it in the menu.  (A game where no save was loaded from the menu has
//       an empty image: the player starts at level 1, with 800 health)
bool
SK_FAR_DebugTools_QueueSaveImage (const std::string& file, bool go_on)
{
  if (file.size () != save_file_size || LiveSaveImage () == nullptr)
    return false;

  std::scoped_lock lock (debug_room.lock);

  debug_room.slot_data.assign (file.begin (), file.end ());
  debug_room.slot          = -1;
  debug_room.go_on         = go_on;
  debug_room.image_pending = true;

  return true;
}

bool
SK_FAR_DebugTools_DebugRoomWith (const std::string& file)
{
  if (! FindPhaseRequest () || ! SK_FAR_DebugTools_QueueSaveImage (file))
    return false;

  debug_room.image_pending = false; // (The Debug Room's start takes it)
  debug_room.pending       = true;

  return true;
}

// The game's time steps so far (0: the time step was not found).  They stop while a window the game
//   waits for is open (a tutorial: the confirm button closes it), and FAR's phase jumps wait with them
uint64_t
SK_FAR_DebugTools_TimeSteps (void)
{
  // (From 1: a reload of FAR while such a window is open starts its own count again)
  return TimeStep_Original != nullptr ? time_steps.load (std::memory_order_relaxed) + 1 : 0;
}

// The story phase (file) of a scene in the list, -1 if there is none
int
SK_FAR_DebugTools_PhaseNumber (int index)
{
  return PhaseLabel (index) != nullptr ? phase_entries [index].phase : -1;
}

void
SK_FAR_DebugTools_RefillWorld (const std::string& world)
{
  if (world.empty () || world.size () >= world_text_size || ! FindWorldMemory ())
    return;

  std::scoped_lock lock (world_memory.lock);

  world_memory.next    = world;
  world_memory.pending = true;
}

// The scene a save goes on from, by its story phase and its name in it; -1: not in the list
int
SK_FAR_DebugTools_SavedScene (const std::string& file)
{
  constexpr size_t phase_at = 0x395F0, name_at = 0x395F4, name_size = 0x20;

  if (file.size () != save_file_size)
    return -1;

  uint32_t phase = 0;
  memcpy (&phase, file.data () + phase_at, sizeof (phase));

  const std::string name (file.data () + name_at, strnlen (file.data () + name_at, name_size));

  for (int i = 0; i < static_cast <int> (std::size (phase_entries)); ++i)
    if (phase_entries [i].phase == phase && name == phase_entries [i].label)
      return i;

  return -1;
}

void
SK_FAR_DebugTools_Click (float x, float y)
{
  if (x < 0.0f)
    MenuMouse ("off", "");
  else
    MenuClick ({ "left", std::to_string (x), std::to_string (y) });
}

// An entry of Chapter Select as its screen lists it: the chapter (from 1), how far down in it (from 0), where
//   the character (0 2B, 1 9S, 2 A2) is in the list it then asks to choose from (-1: it does not ask), and the
//     scene it starts.  False: no such entry, or not as that one
bool
SK_FAR_DebugTools_Chapter (int index, int who, int& chapter, int& row, int& tab, std::string& label)
{
  chapter_info_s info;

  if (! ReadChapter (index, info))
    return false;

  const std::vector <int> list = ChapterCharacters (info);
  const auto              it   = std::find (list.begin (), list.end (), who);

  if (it == list.end ())
    return false;

  chapter = info.chapter;
  row     = 0;
  tab     = list.size () > 1 ? static_cast <int> (it - list.begin ()) : -1;
  label   = info.label;

  for (int i = 0; i < index; ++i)
    if (chapter_info_s other; ReadChapter (i, other) && other.chapter == info.chapter)
      ++row;

  return true;
}

// The scene of that name, -1: not in the list
int
SK_FAR_DebugTools_SceneNamed (const std::string& name)
{
  for (int i = 0; i < static_cast <int> (std::size (phase_entries)); ++i)
    if (phase_entries [i].label != nullptr && name == phase_entries [i].label)
      return i;

  return -1;
}

std::string
SK_FAR_DebugTools_StartPhase (int index, std::string& label)
{
  if (PhaseLabel (index) == nullptr)
    return std::format ("There is no scene {} (phase list)", index);

  if (! FindPhaseRequest ())
    return "The phase request was not found in this build";

  label = PhaseLabel (index);
  RequestPhase (index);

  return { };
}

bool
SK_FAR_DebugTools_SetToken (const char* name)
{
  return SetHapToken (name);
}

int
SK_FAR_DebugTools_HasToken (const char* name)
{
  return HasHapToken ({ name });
}

// The names of up to so many of the game's tokens that begin like that (the name is at token+28h)
size_t
ReadHapTokenNames (const char* begins, size_t length, char (*names) [96], size_t most)
{
  size_t n = 0;

  __try
  {
    const auto*   store   = static_cast <const uint8_t *> (hap_tokens.store);
    const auto*   entries = *reinterpret_cast <const uint8_t * const *> (store + 0x98);
    const int64_t size    = *reinterpret_cast <const int64_t *>         (store + 0xA0);

    for (int64_t i = 0; i < size && n < most; ++i)
    {
      const auto* token = *reinterpret_cast <const uint8_t * const *> (entries + i * 0x20 + 0x10);
      const char* name  = token != nullptr ? *reinterpret_cast <const char * const *> (token + 0x28) : nullptr;

      if (name == nullptr || strncmp (name, begins, length) != 0)
        continue;

      size_t c = 0;

      for ( ; c + 1 < std::size (names [n]) && name [c] != '\0'; ++c)
        names [n][c] = name [c];

      names [n++][c] = '\0';
    }
  }

  __except (EXCEPTION_EXECUTE_HANDLER) { }

  return n;
}

std::vector <std::string>
SK_FAR_DebugTools_Tokens (const char* begins)
{
  static char names [64][96];

  std::vector <std::string> out;

  if (! HapTokenListKnown ())
    return out;

  const size_t n = ReadHapTokenNames (begins, strlen (begins), names, std::size (names));

  for (size_t i = 0; i < n; ++i)
    out.emplace_back (names [i]);

  std::sort (out.begin (), out.end ());

  return out;
}

bool
SK_FAR_DebugTools_Invulnerable (bool on)
{
  const auto& g   = SK_FAR_Game_Globals ();
  const bool  was = g.flags != nullptr && (*(g.flags + 1) & 0x4000) != 0;

  SetInvulnerable (on);

  return was;
}

bool
SK_FAR_DebugTools_KeepHealth (bool on)
{
  const auto& g = SK_FAR_Game_Globals ();

  if (g.flags == nullptr)
    return false;

  auto*      word = const_cast <volatile uint32_t *> (g.flags + 1); // DBG #48: the player's health does not go down
  const bool was  = (*word & 0x8000) != 0;

  if (on) *word |=  0x8000;
  else    *word &= ~0x8000U;

  return was;
}

void
SK_FAR_DebugTools_Shutdown (void)
{
  // A test script goes on in its own thread, and its commands would reach the next copy of FAR (a reload)
  autoplay.stop = true;

  delete std::exchange (tracker.log, nullptr);

  if (tracker.csv    != nullptr) { fclose (tracker.csv);    tracker.csv    = nullptr; }
  if (motion_log.csv != nullptr) { fclose (motion_log.csv); motion_log.csv = nullptr; }
  if (obj_log.csv    != nullptr) { fclose (obj_log.csv);    obj_log.csv    = nullptr; }

  std::scoped_lock lock (hw_break.lock);

  if (hw_break.log != nullptr) { fclose (hw_break.log); hw_break.log = nullptr; }
}
