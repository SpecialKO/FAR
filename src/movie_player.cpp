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
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
//

//
// Movie Player (the debug tools' top bar: Tools > Movie Player): plays any of the game's pre-rendered movies
//   from the title screen or the main menu, in a window of its own
//
//   The title screen and the main menu are one object with a mode ([+0]) and the mode's step ([+4]).
//     One function (exe+950460 in Steam's 2026 build) runs the mode's update every frame: 2 is the
//       title screen, 3 the main menu, 0Ch the movie that plays when nobody presses a button.  That
//         one (exe+95a610) fades out, loads a cutscene, plays it, fades back in and goes back to the
//           mode and step in [+8] and [+0Ch]:
//
//     step 0  asks for the cutscene, fades out
//          1  waits for both, starts it
//          3  fades in after 10 frames
//          4  it plays: near its end fades out, a button goes to step 0Ah (fades out, ends it)
//          5  waits for its end
//          6  waits a second, fades in, back to the old mode
//
//   The cutscene is event 1402h, or 1400h for one of the languages, both constants in its code.  Each
//     of the game's movies belongs to an event of its name (ev0240.usm: event 0240h), which brings its
//       sound and subtitles, and plays there the same way.  So to play one, FAR puts its number in both
//         constants and switches to this mode just as the title screen does, and puts the game's numbers
//           back once it is over.  It works while the title screen or the main menu waits for the player.
//
//   FAR's code journal would put the game's numbers back as FAR reloads: the movie mode would then wait
//     for the game's own movie, not playing, and go back to the menu while the movie went on by itself.
//       So the two numbers are written past the journal, and the next copy finds them and follows the
//         movie to its end.
//
//   FAR.Debug movie <name>|next|previous|stop|list|then menu/next/again|status, and movie window [on|off]
//     (debug_tools.cpp)
//
//   2021+ code only.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"MoviePlay"
#endif

#include <algorithm>
#include <atomic>
#include <format>
#include <string>
#include <vector>

// The two numbers are written past FAR's code journal (sk_api.h)
#undef VirtualProtect

namespace
{
  // The title's object, and the steps FAR uses
  constexpr int mode_title      = 2;
  constexpr int mode_menu       = 3;
  constexpr int step_title_wait = 6;    // "Press Any Button"
  constexpr int step_menu_wait  = 2;    // The main menu waits for a choice
  constexpr int step_playing    = 4;    // of the movie's mode
  constexpr int step_skip       = 0x0A;

  using title_update_pfn = void  (__fastcall *)(uint8_t* pTitle);
  using event_time_pfn   = float (__fastcall *)(const int* event); // Where a playing cutscene is, in frames
  using event_length_pfn = int   (__fastcall *)(const int* event);

  title_update_pfn TitleUpdate_Original = nullptr;
  event_time_pfn   EventTime            = nullptr;
  event_length_pfn EventLength          = nullptr;

  uint8_t* number_site [2] = { };                 // The two constants in the movie's mode
  int      number_game [2] = { 0x1400, 0x1402 };
  int      mode_movie      = 0;                   // 0: not found
  int      idle_timer      = 0;                   // The title's idle timer (offset), which the switch zeroes

  enum then_e : int { then_menu, then_next, then_again };

  // Set by the control panel and the console, done by the game's thread
  std::atomic <int>      want       = -1;         // The event to play next
  std::atomic <uint64_t> want_at    = 0;
  std::atomic <bool>     stop       = false;
  std::atomic <int>      at_end     = then_menu;

  // Set by the game's thread
  std::atomic <int>      playing    = -1;         // The event FAR plays
  std::atomic <bool>     shown      = false;      // It got to play
  std::atomic <int>      last_try   = -1;         // The last one that did not
  std::atomic <int>      now_mode   = -1;
  std::atomic <int>      now_step   = -1;
  std::atomic <uint64_t> seen       = 0;          // When the title's object was last updated
  std::atomic <void *>   title_at   = nullptr;    // and where it is
  std::atomic <float>    position   = 0.0f;       // in frames, 60 a second
  std::atomic <float>    length     = 0.0f;

  int selected = -1; // The event picked in the control panel (the render thread's)

  // The events of the movies in the game's folder, in order
  const std::vector <int>&
  Movies (void)
  {
    static const std::vector <int> movies = []
    {
      std::vector <int> found;

      wchar_t exe [MAX_PATH * 2] = { };
      GetModuleFileNameW (nullptr, exe, _countof (exe) - 1);

      if (wchar_t* name = wcsrchr (exe, L'\\'))
        *name = L'\0';

      WIN32_FIND_DATAW file { };
      const HANDLE     find =
        FindFirstFileW ((std::wstring (exe) + L"\\data\\movie\\ev????.usm").c_str (), &file);

      if (find != INVALID_HANDLE_VALUE)
      {
        do
        {
          wchar_t*  end    = nullptr;
          const int number = static_cast <int> (wcstoul (file.cFileName + 2, &end, 16));

          if (end == file.cFileName + 6)
            found.push_back (number);
        } while (FindNextFileW (find, &file));

        FindClose (find);
      }

      std::ranges::sort (found);

      return found;
    } ();

    return movies;
  }

  std::string
  Name (int event)
  {
    return std::format ("ev{:04x}", event);
  }

  // The movie some places after another, around the end; the first one after none
  int
  Neighbor (int event, int by)
  {
    const auto& movies = Movies ();

    if (movies.empty ())
      return -1;

    const auto at = std::ranges::find (movies, event);

    if (at == movies.end ())
      return movies.front ();

    const int count = static_cast <int> (movies.size ());

    return movies [(static_cast <int> (at - movies.begin ()) + by + count) % count];
  }

  void
  SetNumbers (int first, int second)
  {
    const int numbers [2] = { first, second };

    for (int i = 0; i < 2; ++i)
    {
      DWORD old = 0;

      if (memcmp (number_site [i], &numbers [i], 4) != 0 &&
          ::VirtualProtect (number_site [i], 4, PAGE_EXECUTE_READWRITE, &old))
      {
        memcpy (number_site [i], &numbers [i], 4);

        FlushInstructionCache (GetCurrentProcess (), number_site [i], 4);
        ::VirtualProtect      (number_site [i], 4, old, &old);
      }
    }
  }

  bool
  AtTitle (void)
  {
    return mode_movie != 0 && GetTickCount64 () - seen.load () < 1000;
  }

  // After the game's update, on its own thread
  void
  Follow (uint8_t* pTitle)
  {
    auto* title = reinterpret_cast <int *> (pTitle);

    const int mode = title [0];
    const int step = title [1];

    now_mode = mode;
    now_step = step;
    seen     = GetTickCount64 ();
    title_at = pTitle;

    if (want != -1 && GetTickCount64 () - want_at.load () > 15000)
      want = -1;

    if (mode == mode_movie)
    {
      if (step == step_playing)
      {
        const int event [3] = { 0, playing != -1 ? playing.load () : number_game [1], -1 };

        if (playing != -1)
        {
          shown = true;

          if (EventTime != nullptr && EventLength != nullptr)
          {
            position = EventTime (event);
            length   = static_cast <float> (EventLength (event));
          }
        }

        // As a button does
        if (stop.exchange (false) || want != -1)
        {
          want_at   = GetTickCount64 ();
          title [1] = step_skip;
        }
      }

      return;
    }

    // Over: the game's movie again for when nobody presses a button
    if (const int event = playing.exchange (-1); event != -1)
    {
      SetNumbers (number_game [0], number_game [1]);

      last_try = shown ? -1 : event;

      if (! shown)
        SK_LOGi0 (L"%hs did not play", Name (event).c_str ());

      if (want == -1 && (! stop))
      {
        if (at_end == then_next)
          want = Neighbor (event, 1);
        else if (at_end == then_again && shown)
          want = event;

        want_at = GetTickCount64 ();
      }
    }

    stop = false;

    if ( want == -1 || ! ( (mode == mode_title && step == step_title_wait) ||
                           (mode == mode_menu  && step == step_menu_wait) ) )
      return;

    const int event = want.exchange (-1);

    SetNumbers (event, event);

    playing  = event;
    shown    = false;
    position = 0.0f;
    length   = 0.0f;

    // As the title screen's idle timer does, which also starts again (else, back at the title, it would
    //   play the game's movie at once)
    title [2] = mode;
    title [3] = step;
    title [0] = mode_movie;
    title [1] = 0;

    if (idle_timer != 0)
      *reinterpret_cast <float *> (pTitle + idle_timer) = 0.0f;

    SK_LOGi0 (L"Playing %hs", Name (event).c_str ());
  }

  void
  __fastcall
  TitleUpdate_Detour (uint8_t* pTitle)
  {
    TitleUpdate_Original (pTitle);

    __try
    {
      Follow (pTitle);
    }

    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
  }

  void
  Play (int event)
  {
    selected = event;
    want_at  = GetTickCount64 ();
    want     = event;
  }

  std::string
  Clock (float frames)
  {
    const int seconds = static_cast <int> (std::max (0.0f, frames) / 60.0f);

    return std::format ("{}:{:02}", seconds / 60, seconds % 60);
  }

  // What goes on, in a few words
  std::string
  Status (void)
  {
    if (! AtTitle ())
      return "Movies play from the title screen or the main menu: go back there first.";

    if (const int event = playing; event != -1)
      return length > 0.0f ? std::format ("{} plays: {} of {}", Name (event), Clock (position), Clock (length))
                           : std::format ("{} loads...", Name (event));

    if (want != -1)
      return std::format ("{} is next...", Name (want));

    if (now_mode == mode_movie)
      return "The game's own movie plays.";

    if (last_try != -1)
      return std::format ("{} did not play.", Name (last_try));

    if ( (now_mode == mode_title && now_step == step_title_wait) ||
         (now_mode == mode_menu  && now_step == step_menu_wait) )
      return "Ready.";

    return "Waits for the title screen or the main menu itself, without a menu opened in it.";
  }
}

void
SK_FAR_MoviePlayer_Find (const SK_FAR_CodeScan& scan)
{
  uint8_t* pUpdate =
    scan.find ( { 0x40, 0x57,                               // push   rdi
                  0x48, 0x83, 0xEC, 0x20,                   // sub    rsp,20h
                  0x48, 0x8B, 0xF9,                         // mov    rdi,rcx
                  0xB9, 0xFB, 0xFF, 0xFF, 0xFF,             // mov    ecx,-5
                  0xE8,   -1,   -1,   -1,   -1,             // call
                  0x85, 0xC0,                               // test   eax,eax
                  0x74, 0x0A,                               // je
                  0xB9, 0xFB, 0xFF, 0xFF, 0xFF,             // mov    ecx,-5
                  0xE8,   -1,   -1,   -1,   -1,             // call
                  0xBA, 0x2C, 0x00, 0x00, 0x00,             // mov    edx,2Ch
                  0x48, 0x8D, 0x0D,   -1,   -1,   -1,   -1, // lea    rcx,[...]
                  0xE8,   -1,   -1,   -1,   -1,             // call
                  0x48, 0x63, 0x07,                         // movsxd rax,[rdi]
                  0x83, 0xF8                                // cmp    eax,<modes>
                }, 1, true );

  uint8_t* pMovie =
    scan.find ( { 0x40, 0x53,                               // push   rbx
                  0x48, 0x83, 0xEC, 0x60,                   // sub    rsp,60h
                  0x33, 0xD2,                               // xor    edx,edx
                  0x48, 0x8B, 0xD9,                         // mov    rbx,rcx
                  0x41, 0xB8,   -1,   -1, 0x00, 0x00,       // mov    r8d,1400h
                  0x48, 0x8D, 0x4C, 0x24, 0x40,             // lea    rcx,[rsp+40h]
                  0x44, 0x8D, 0x4A, 0xFF,                   // lea    r9d,[rdx-1]
                  0xE8,   -1,   -1,   -1,   -1,             // call   make event
                  0x8B, 0x44, 0x24, 0x44,                   // mov    eax,[rsp+44h]
                  0xB9,   -1,   -1, 0x00, 0x00,             // mov    ecx,1402h
                  0x83, 0x3D,   -1,   -1,   -1,   -1, 0x01, // cmp    [language],1
                  0x0F, 0x44, 0xC1,                         // cmove  eax,ecx
                  0x89, 0x44, 0x24, 0x44                    // mov    [rsp+44h],eax
                }, 1, true );

  // From the idle timer's jbe (game_fixes.cpp): mov eax,[rbx] | mov [rbx+8],eax | mov eax,[rbx+4] | mov [rbx+0Ch],eax |
  //   mov qword ptr [rbx],<mode>
  const uint8_t* pSwitch =
    far_idle_jbe != nullptr ? far_idle_jbe + 13 : nullptr;

  if ( pUpdate == nullptr || pMovie == nullptr || pSwitch == nullptr ||
       pSwitch [0] != 0x48 || pSwitch [1] != 0xC7 || pSwitch [2] != 0x03 )
  {
    SK_LOGi0 (L"The title screen's movie was not found; no movie player");
    return;
  }

  number_site [0] = pMovie + 0x0D;
  number_site [1] = pMovie + 0x24;

  // Another number than the game's: the last copy of FAR was reloaded while its movie played
  const int number = *reinterpret_cast <int *> (number_site [1]);

  if (number != number_game [1] || *reinterpret_cast <int *> (number_site [0]) != number_game [0])
  {
    playing = number;
    SK_LOGi0 (L"Movie player: %hs still plays from before the reload", Name (number).c_str ());
  }

  // How far it is, from step 4: lea rcx,[rsp+40h] | movaps [rsp+50h],xmm6 | call time |
  //   lea rcx,[rsp+40h] | movaps xmm6,xmm0 | call length
  for (uint8_t* p = pMovie + 0x180; p < pMovie + 0x280; ++p)
  {
    static const uint8_t to_time   [] = { 0x48, 0x8D, 0x4C, 0x24, 0x40, 0x0F, 0x29, 0x74, 0x24, 0x50, 0xE8 },
                         to_length [] = { 0x48, 0x8D, 0x4C, 0x24, 0x40, 0x0F, 0x28, 0xF0, 0xE8 };

    if (memcmp (p, to_time, sizeof (to_time)) != 0 || memcmp (p + 15, to_length, sizeof (to_length)) != 0)
      continue;

    EventTime   = reinterpret_cast <event_time_pfn>   (p + 15 + *reinterpret_cast <int32_t *> (p + 11));
    EventLength = reinterpret_cast <event_length_pfn> (p + 28 + *reinterpret_cast <int32_t *> (p + 24));
    break;
  }

  if ( MH_OK != SK_CreateFuncHook ( L"NieR:Automata Title Modes Update", pUpdate,
                                      TitleUpdate_Detour,
                static_cast_p2p <void> (&TitleUpdate_Original) ) ||
       MH_OK != SK_EnableHook (pUpdate) )
  {
    SK_LOGi0 (L"The title screen's update could not be hooked; no movie player");
    return;
  }

  mode_movie = *reinterpret_cast <const int *> (pSwitch + 3);

  // movss [rbx+<timer>],xmm0, just before the jbe
  if (const uint8_t* pTimer = far_idle_jbe - 8; pTimer [0] == 0xF3 && pTimer [1] == 0x0F && pTimer [2] == 0x11 && pTimer [3] == 0x83)
    idle_timer = *reinterpret_cast <const int *> (pTimer + 4);

  SK_LOGi0 (L"Movie player: title update @ %p, its movie @ %p (mode %d)", pUpdate, pMovie, mode_movie);
}

// Whether this version of the game has it (2021+ code)
bool
SK_FAR_MoviePlayer_Available (void)
{
  return mode_movie != 0 && ! Movies ().empty ();
}

// Its window, opened from the debug tools' top bar: Tools > Movie Player
void
SK_FAR_MoviePlayer_Window (bool* open, int flags)
{
  if (! SK_FAR_MoviePlayer_Available ())
  {
    *open = false;
    return;
  }

  // As wide as the movie settings' folder row; as high as what is open
  if (! ImGui::Begin ("FAR Movie Player###FAR_MoviePlayer", open, flags | ImGuiWindowFlags_AlwaysAutoResize))
  {
    ImGui::End ();
    return;
  }

  const bool ready  = AtTitle ();
  const int  active = want != -1 ? want.load () : playing.load ();

  if (active != -1)
    selected = active;

  const ImGuiStyle& style = ImGui::GetStyle ();
  const float       space = style.ItemInnerSpacing.x;
  const float       width = ImGui::GetFontSize () * 36.0f;

  // What goes on, and how far the movie is
  ImGui::PushTextWrapPos  (ImGui::GetCursorPosX () + width);
  ImGui::TextUnformatted  (Status ().c_str ());
  ImGui::PopTextWrapPos   ();

  {
    const int   event = playing;
    const float total = length;
    const float at    = position;

    std::string text = "Nothing plays";
    float       part = 0.0f;

    if (event != -1 && total > 0.0f)
    {
      text = std::format ("{}  {} / {}", Name (event), Clock (at), Clock (total));
      part = std::clamp (at / total, 0.0f, 1.0f);
    }

    else if (event != -1)
      text = Name (event) + " loads";

    else if (now_mode == mode_movie)
      text = "The game's own movie";

    ImGui::ProgressBar (part, ImVec2 (width, 0.0f), text.c_str ());
  }

  ImGui::Spacing ();

  ImGui::BeginDisabled (! ready);

  // < movie > Play
  if (ImGui::ArrowButton ("##FAR_MoviePrevious", ImGuiDir_Left))
    Play (Neighbor (selected, -1));

  if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
    SK_FAR_SetTooltip ("Plays the movie before this one.");

  const float button = std::max (ImGui::CalcTextSize ("Play").x, ImGui::CalcTextSize ("Stop").x) + style.FramePadding.x * 2.0f;

  ImGui::SameLine         (0.0f, space);
  ImGui::SetNextItemWidth (width - ImGui::GetFrameHeight () * 2.0f - button - space * 3.0f);

  if (ImGui::BeginCombo ("##FAR_Movie", selected == -1 ? "Pick a Movie" : Name (selected).c_str (), ImGuiComboFlags_HeightLarge))
  {
    for (const int event : Movies ())
    {
      if (ImGui::Selectable (Name (event).c_str (), event == selected))
        Play (event);

      if (event == selected && ImGui::IsWindowAppearing ())
        ImGui::SetScrollHereY ();
    }

    ImGui::EndCombo ();
  }

  if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
    SK_FAR_SetTooltip ("Plays any of the game's %zu pre-rendered movies, with its sound and subtitles, to see what "
                       "FAR does to them.  Pick one while the title screen or the main menu is open; the game "
                       "goes back there once it is over.\n\n"
                       "With the control panel closed, a button skips the movie.\n\n"
                       "Console: FAR.Debug movie <name>|next|previous|stop|list|then menu/next/again|status|window",
                       Movies ().size ());

  ImGui::SameLine (0.0f, space);

  if (ImGui::ArrowButton ("##FAR_MovieNext", ImGuiDir_Right))
    Play (Neighbor (selected, 1));

  if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
    SK_FAR_SetTooltip ("Plays the movie after this one.");

  ImGui::SameLine (0.0f, space);

  if (active != -1)
  {
    if (ImGui::Button ("Stop###FAR_MoviePlay", ImVec2 (button, 0.0f)))
    {
      want = -1;
      stop = true;
    }
  }

  else
  {
    ImGui::BeginDisabled (selected == -1);

    if (ImGui::Button ("Play###FAR_MoviePlay", ImVec2 (button, 0.0f)))
      Play (selected);

    ImGui::EndDisabled ();
  }

  // What follows
  int then = at_end;

  ImGui::SetNextItemWidth (ImGui::GetFontSize () * 10.0f);

  if (ImGui::Combo ("Once It Is Over", &then, "Stop\0Play the Next One\0Play It Again\0"))
    at_end = then;

  if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
    SK_FAR_SetTooltip ("What follows once the movie is over.  Not saved.");

  ImGui::EndDisabled ();

  // The control panel's Movies section, to try them on the movie as it plays
  ImGui::Spacing ();

  const bool settings = ImGui::CollapsingHeader ("Movie Settings", ImGuiTreeNodeFlags_DefaultOpen);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("The same settings as the Movies section of FAR's control panel.");

  if (settings && SK_FAR_Movies_DrawControls (1))
    far_prefs->write (far_prefs_file);

  ImGui::End ();
}

// FAR.Debug movie <name>|next|previous|stop|list|then menu/next/again|status
std::string
SK_FAR_MoviePlayer_Command (const std::string& args)
{
  if (mode_movie == 0)
    return "The title screen's movie was not found in this version of the game";

  std::string what = args;
  std::ranges::transform (what, what.begin (), [](char c) { return static_cast <char> (tolower (c)); });

  if (what == "list")
  {
    std::string list = std::format ("{} movies:", Movies ().size ());

    for (const int event : Movies ())
      list += " " + Name (event);

    return list;
  }

  if (what.starts_with ("then"))
  {
    if      (what == "then menu")  at_end = then_menu;
    else if (what == "then next")  at_end = then_next;
    else if (what == "then again") at_end = then_again;

    else
      return "movie then menu|next|again";

    return std::format ("After a movie: {}", at_end == then_next  ? "the next one"
                                           : at_end == then_again ? "the same one again" : "back to the title screen or menu");
  }

  if (what.empty () || what == "status")
    return std::format ( "{}  (mode {}, step {} of the title's object @ {}, {:.0f} of {:.0f} frames)", Status (),
                           now_mode.load (), now_step.load (), title_at.load (), position.load (), length.load () );

  if (! AtTitle ())
    return Status ();

  if (what == "stop")
  {
    want = -1;
    stop = true;

    return "Stopping";
  }

  const int current = playing != -1 ? playing.load () : selected;

  int event = -1;

  if      (what == "next")     event = Neighbor (current,  1);
  else if (what == "previous") event = Neighbor (current, -1);

  else
  {
    if (what.starts_with ("ev"))    what.erase (0, 2);
    if (what.ends_with   (".usm"))  what.erase (what.size () - 4);

    char*     end    = nullptr;
    const int number = static_cast <int> (strtoul (what.c_str (), &end, 16));

    if (end != what.c_str () && *end == '\0' && std::ranges::find (Movies (), number) != Movies ().end ())
      event = number;
  }

  if (event == -1)
    return "movie <name>|next|previous|stop|list|then menu/next/again|status  (names: movie list)";

  Play (event);

  return std::format ("{} is next", Name (event));
}
