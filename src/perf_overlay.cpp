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
// NieR:Automata - the performance overlay (part of the FAR plug-in)
//
//   Show Performance Overlay ([FAR.OSD] PerformanceOverlay, FAR.PerfOverlay): what each frame's
//     time is spent on, on the CPU and the GPU, live.
//
//   The CPU: the render thread's frame by phase, from the frame probe's stubs (frame_probe.cpp),
//     which stay in while the overlay is on.  The game logic, the update and the render thread run
//       one after another, so the phases add up to the frame's time; the draw calls (job B) run on a
//         worker beside the game logic, and the render thread waits for them only if they take
//           longer.  2021+ code; the 2017 code shows the present and the rest.
//
//   The GPU: every frame timed by pass (draw_log.cpp's pass timer: a timestamp at each change of
//     render targets, each dispatch and the present, about 150 a frame), each pass put in a group
//       by its first draw's pixel shader (perf_shaders.h, made from the game's shader files); a pass
//         with no draws of its own (clears, copies, FAR's own work there) goes with the pass before.
//           The timestamps measure when the GPU gets to each point: while the GPU waits for the CPU
//             (the CPU or a limit sets the frame rate), the waits are in the passes' times, mostly in
//               "Idle" at the frame's start.  The GPU's times arrive 2 or 3 frames after
//                 the CPU's.
//
//   The window shows the average of the last half second (redone 4 times a second), the worst frame
//     of the last 5 seconds, or one frame held.  The history below draws each frame as a column (CPU
//       and GPU, by phase and group); with the control panel open, the mouse on a column shows that
//         frame, a click holds it.  The history stands still while the mouse is on it (new frames
//           are still kept), and the lists above it are always as high, so a frame stays under it.
//

#include <SpecialK/stdafx.h>

#include "game.h"
#include "perf_overlay.h"
#include "perf_shaders.h"

#include <intrin.h>

bool __FAR_PerfOverlay = false; // the setting

namespace
{
  constexpr size_t history = 1024; // frames kept (a power of two): 5 s at 200 FPS

  const char* const cpu_names [far_cpu_phases] = {
    "Buffer uploads", "Game logic", "Update (entities)", "Waiting for draw calls",
    "Render jobs", "Present", "Waiting & other"
  };

  const char* const cpu_tips [far_cpu_phases] = {
    "The render thread sends the buffers the game changed since the last frame to the graphics card.",
    "The game logic's own systems: input, the camera, the world's streaming (areas, rooms), events.",
    "The update, which the game logic waits for: entities, their AI, animation and physics, "
      "collision tests.",
    "After the game logic, the render thread waits for the draw calls (a worker makes them beside the "
      "game logic) if they take longer.",
    "The render jobs at the end of the frame.",
    "Special K's and the driver's present (and FAR's work just before it).",
    "Before the present, Special K waits for the GPU (when the GPU sets the frame rate) or for its frame "
      "rate limit; and the game's other work between frames."
  };

  const ImU32 cpu_colors [far_cpu_phases] = {
    IM_COL32 ( 64, 196, 196, 255), IM_COL32 ( 80, 140, 240, 255), IM_COL32 (165, 115, 240, 255),
    IM_COL32 (240, 150,  60, 255), IM_COL32 (225, 205,  80, 255), IM_COL32 (150, 150, 160, 255),
    IM_COL32 ( 95,  95, 105, 255)
  };

  const char* const gpu_names [far_gpu_groups] = {
    "Idle (waiting for CPU)", "Depth prepass", "Lights & reflections", "Sun shadows", "Shadow mask",
    "Volumetric lighting", "Ambient occlusion", "Skin blur", "Scene (models)", "Water",
    "Effects & particles", "Motion blur", "Bloom & exposure", "Post-processing", "Tone map & output",
    "HUD & menus", "Other"
  };

  const char* const gpu_tips [far_gpu_groups] = {
    "The GPU had nothing to do: it waited for the CPU's next frame.  Up to about 0.15 ms of it is work, "
      "which the timing cannot tell apart: the present itself and the frame's first clears and copies.",
    "The scene's depth, drawn first.",
    "Light culling (tiles) and picking the reflection cubes (FAR's Faster Reflection Cubes).",
    "The sun's shadow cascades (FAR's shadow resolution and cascades).",
    "Which pixels the sun's shadows cover.",
    "Light scattered in the air: the haze of sunlit scenes, sun shafts (god rays) and spot lights' beams "
      "(FAR's Volumetric Lighting Quality and Steady Volumetric Lighting).  It costs time even where no "
      "shafts can be seen.",
    "Ambient occlusion (FAR's Full-Resolution AO).",
    "Skin's subsurface blur (FAR's Faster Skin Blur).",
    "The scene's models: the world, characters, plants.",
    "Water surfaces.",
    "Effects and particles.",
    "Motion blur and the motion vectors.",
    "Bloom and the exposure.",
    "Other post-processing: depth of field, anti-aliasing, screen filters.",
    "Tone mapping, sharpening and the HDR output.  With V-Sync, the GPU's wait for a free screen buffer "
      "shows here too.",
    "The HUD, menus and text.",
    "Shaders FAR does not know (Special K's, some effects)."
  };

  const ImU32 gpu_colors [far_gpu_groups] = {
    IM_COL32 (130, 130, 140, 255), IM_COL32 (110, 160, 200, 255), IM_COL32 ( 80, 205, 220, 255),
    IM_COL32 ( 70, 105, 225, 255), IM_COL32 (130, 105, 215, 255), IM_COL32 (250, 200,  70, 255),
    IM_COL32 (160, 205,  90, 255), IM_COL32 (240, 150, 170, 255), IM_COL32 (240, 110,  60, 255),
    IM_COL32 ( 60, 150, 255, 255), IM_COL32 (235,  90, 200, 255), IM_COL32 (200, 160, 110, 255),
    IM_COL32 (255, 230, 150, 255), IM_COL32 (170, 170, 120, 255), IM_COL32 (100, 220, 160, 255),
    IM_COL32 (215, 215, 215, 255), IM_COL32 (100, 100, 110, 255)
  };

  const far_perf_shader_s*
  FindShader (uint32_t crc)
  {
    const auto* end = std::end (far_perf_shaders);
    const auto* it  = std::lower_bound ( std::begin (far_perf_shaders), end, crc,
                                         [](const far_perf_shader_s& s, uint32_t c) { return s.crc < c; } );

    return (it != end && it->crc == crc) ? it : nullptr;
  }

  struct frame_s
  {
    uint64_t                     id        = UINT64_MAX;
    double                       at        = 0.0;        // when it was done (Now)
    bool                         has_cpu   = false;
    bool                         has_gpu   = false;
    far_perf_cpu_s               cpu;
    float                        gpu [far_gpu_groups] = { };
    float                        gpu_total = 0.0f;
    std::vector <far_perf_row_s> rows;
  };

  // A pass, or the passes of one shader on targets of one size (the shadow cascades): their time
  struct pass_s
  {
    float    ms    = 0.0f;
    uint32_t ps    = 0;
    uint16_t w     = 0, h = 0;
    uint8_t  group = 0, kind = 0;
    float    count = 0.0f; // a frame
  };

  // What the window shows: the average of some frames, or one
  struct view_s
  {
    bool           valid      = false;
    int            cpu_frames = 0;
    int            gpu_frames = 0;
    uint64_t       id         = 0;     // one frame's
    double         at         = 0.0;   //   when it was done
    far_perf_cpu_s cpu;
    float          gpu [far_gpu_groups] = { };
    float          gpu_total  = 0.0f;
    float          gpu_busy   = 0.0f;  // not idle; one frame's: the most of it and the frames before
    std::vector <pass_s> passes;       // most first
  };

  enum view_mode_e { view_average, view_worst, view_held };

  // The last frames: each in its id's slot
  struct history_s
  {
    std::vector <frame_s> frames;
    uint64_t              newest = 0; // the newest frame with its CPU time

    const frame_s*
    Find (uint64_t id) const
    {
      const frame_s& f = frames [id & (history - 1)];

      return f.id == id ? &f : nullptr;
    }
  };

  struct overlay_s
  {
    std::mutex            lock;
    history_s             live;
    history_s             still;             // a copy, shown while the mouse is on the history, so that
    bool                  paused      = false; //   a frame stays under the mouse

    bool                  applied     = false;
    uint64_t              tsc0        = 0;
    LONGLONG              qpc0        = 0;
    double                qpc_us      = 0.0; // microseconds per QPC tick
    double                ticks_us    = 0.0; // time stamp counter ticks per microsecond
    uint64_t              begin       = 0;   // this frame's present began
    uint64_t              present_end = 0;   //   and ended
    uint64_t              ran         = 0;   // the render thread's own time (ticks) when it began
    DWORD                 ran_thread  = 0;   //   of this thread

    view_mode_e           mode        = view_average;
    view_s                held;              // the frame held
    view_s                shown;
    double                shown_at    = -1.0;
    view_mode_e           shown_mode  = view_average;
    view_s                hovered;           // the frame under the mouse
    float                 scale_ms    = 0.0f;
  } ov;

  double
  Now (void)
  {
    LARGE_INTEGER qpc;
    QueryPerformanceCounter (&qpc);

    return static_cast <double> (qpc.QuadPart) * ov.qpc_us * 1e-6;
  }

  frame_s&
  Slot (uint64_t id)
  {
    frame_s& f = ov.live.frames [id & (history - 1)];

    if (f.id != id)
    {
      f.id        = id;
      f.at        = 0.0;
      f.has_cpu   = false;
      f.has_gpu   = false;
      f.gpu_total = 0.0f;
      f.rows.clear ();

      std::fill (std::begin (f.gpu), std::end (f.gpu), 0.0f);
    }

    return f;
  }

  // The passes of a frame, by shader, group and target size, into a view's list.  Not the present's
  //   rows: they are no passes, but mostly the GPU's wait for the next frame, whose first commands
  //     bring the timestamp after the present.
  void
  AddPasses (std::map <std::tuple <uint32_t, uint16_t, uint16_t, uint8_t, uint8_t>, pass_s>& by, const frame_s& f)
  {
    for ( const auto& r : f.rows )
    {
      if (r.kind == far_row_start || r.kind == far_row_present)
        continue;

      auto& p = by [{ r.ps, r.rt_w, r.rt_h, r.group, r.kind }];

      p.ms    += r.us / 1000.0f;
      p.ps     = r.ps;
      p.w      = r.rt_w;
      p.h      = r.rt_h;
      p.group  = r.group;
      p.kind   = r.kind;
      p.count += 1.0f;
    }
  }

  void
  FinishPasses (view_s& v, std::map <std::tuple <uint32_t, uint16_t, uint16_t, uint8_t, uint8_t>, pass_s>& by)
  {
    v.passes.clear ();

    const float n = static_cast <float> (std::max (v.gpu_frames, 1));

    for ( auto& [key, p] : by )
    {
      p.ms    /= n;
      p.count /= n;

      v.passes.push_back (p);
    }

    std::sort (v.passes.begin (), v.passes.end (), [](const pass_s& a, const pass_s& b) { return a.ms > b.ms; });

    if (v.passes.size () > 8)
      v.passes.resize (8);
  }

  // One frame
  view_s
  FrameView (const history_s& in, const frame_s& f)
  {
    view_s v;

    v.valid      = f.has_cpu || f.has_gpu;
    v.id         = f.id;
    v.at         = f.at;
    v.cpu        = f.cpu;
    v.cpu_frames = f.has_cpu ? 1 : 0;
    v.gpu_frames = f.has_gpu ? 1 : 0;
    v.gpu_total  = f.gpu_total;

    std::copy (std::begin (f.gpu), std::end (f.gpu), std::begin (v.gpu));

    // Its sleep may be in any phase (the driver holds up a buffer upload), but only in Present and
    //   "Waiting & other" is it a wait for the GPU or a limit: what they took over their usual work,
    //     from the frames before it
    auto waits = [](const far_perf_cpu_s& c) { return c.phase [far_cpu_present] + c.phase [far_cpu_other]; };

    float work   = 0.0f;
    int   worked = 0;

    for ( uint64_t i = 1 ; i <= 32 && i <= f.id ; ++i )
    {
      if (const frame_s* g = in.Find (f.id - i); g != nullptr && g->has_cpu && waits (g->cpu) > g->cpu.wait)
      {
        work += waits (g->cpu) - g->cpu.wait;
        ++worked;
      }
    }

    if (worked > 0)
      v.cpu.wait = std::clamp (waits (f.cpu) - work / static_cast <float> (worked), 0.0f, f.cpu.wait);

    // The GPU is up to 3 frames behind: the render thread waits for one of those
    for ( uint64_t i = 0 ; i <= 3 && i <= f.id ; ++i )
      if (const frame_s* g = in.Find (f.id - i); g != nullptr && g->has_gpu)
        v.gpu_busy = std::max (v.gpu_busy, g->gpu_total - g->gpu [far_gpu_present]);

    std::map <std::tuple <uint32_t, uint16_t, uint16_t, uint8_t, uint8_t>, pass_s> by;
    AddPasses    (by, f);
    FinishPasses (v, by);

    return v;
  }

  // The average of the frames in the last half second
  view_s
  AverageView (void)
  {
    view_s v;

    std::map <std::tuple <uint32_t, uint16_t, uint16_t, uint8_t, uint8_t>, pass_s> by;

    double time = 0.0;

    for ( uint64_t i = 0 ; i < history && i <= ov.live.newest && time < 500.0 ; ++i )
    {
      const frame_s* f = ov.live.Find (ov.live.newest - i);

      if (f == nullptr)
        continue;

      if (f->has_cpu)
      {
        time           += f->cpu.period;
        v.cpu.period   += f->cpu.period;
        v.cpu.draws    += f->cpu.draws;
        v.cpu.area     += f->cpu.area;
        v.cpu.wait     += f->cpu.wait;
        v.cpu.probed    = v.cpu.probed || f->cpu.probed;

        for ( int p = 0 ; p < far_cpu_phases ; ++p )
          v.cpu.phase [p] += f->cpu.phase [p];

        ++v.cpu_frames;
      }

      if (f->has_gpu)
      {
        v.gpu_total += f->gpu_total;

        for ( int g = 0 ; g < far_gpu_groups ; ++g )
          v.gpu [g] += f->gpu [g];

        AddPasses (by, *f);

        ++v.gpu_frames;
      }
    }

    if (v.cpu_frames > 0)
    {
      const float n = static_cast <float> (v.cpu_frames);

      v.cpu.period /= n;
      v.cpu.draws  /= n;
      v.cpu.area   /= n;
      v.cpu.wait   /= n;

      for ( float& p : v.cpu.phase )
        p /= n;
    }

    if (v.gpu_frames > 0)
    {
      const float n = static_cast <float> (v.gpu_frames);

      v.gpu_total /= n;

      for ( float& g : v.gpu )
        g /= n;

      v.gpu_busy = v.gpu_total - v.gpu [far_gpu_present];
    }

    FinishPasses (v, by);

    v.valid = v.cpu_frames > 0 || v.gpu_frames > 0;

    return v;
  }

  // The longest frame of the last 5 seconds
  const frame_s*
  Worst (const history_s& in, uint64_t* out_id = nullptr)
  {
    const frame_s* worst = nullptr;
    double         time  = 0.0;

    for ( uint64_t i = 0 ; i < history && i <= in.newest && time < 5000.0 ; ++i )
    {
      const frame_s* f = in.Find (in.newest - i);

      if (f == nullptr || ! f->has_cpu)
        continue;

      time += f->cpu.period;

      if (worst == nullptr || f->cpu.period > worst->cpu.period)
        worst = f;
    }

    if (out_id != nullptr && worst != nullptr)
      *out_id = worst->id;

    return worst;
  }

  // The refresh rate of the window's monitor (asked once a second: 1-2 us), 0 if unknown
  float
  RefreshRate (void)
  {
    static float  hz   = 0.0f;
    static double next = 0.0;

    if (const double now = Now (); now >= next)
    {
      next = now + 1.0;

      MONITORINFOEXW mi = { };
      DEVMODEW       dm = { };

      mi.cbSize = sizeof (mi);
      dm.dmSize = sizeof (dm);

      // (0 and 1 Hz stand for the display's default)
      hz = ( GetMonitorInfoW (MonitorFromWindow (game_window.hWnd, MONITOR_DEFAULTTONEAREST), &mi) &&
             EnumDisplaySettingsW (mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1 )
         ? static_cast <float> (dm.dmDisplayFrequency) : 0.0f;
    }

    return hz;
  }

  // What sets the frame rate, from who waits: the render thread for the GPU (GPU-bound), the GPU for
  //   the CPU (CPU-bound), or both for V-Sync or a limit.  The time in Present and "Waiting & other"
  //     does not tell: 0.8 ms or so of it is work (Special K's windows, the game's input).
  const char*
  Bound (const view_s& v, ImU32& color)
  {
    color = IM_COL32 (200, 200, 200, 255);

    const auto& c = v.cpu;

    if (v.cpu_frames == 0 || v.gpu_frames == 0 || c.period <= 0.0f || ! c.probed)
      return "";

    const float limit = __target_fps;

    // (First: Special K's limiter spins for part of its wait, which is not sleep)
    if (limit > 0.0f && std::abs (c.period - 1000.0f / limit) < 0.02f * c.period)
    {
      color = IM_COL32 (150, 200, 255, 255);
      return "Frame rate limit";
    }

    const float cpu_wait = c.wait                   / c.period; // of the frame
    const float gpu_wait = v.gpu [far_gpu_present] / c.period;

    // V-Sync, by the rate: the GPU's wait for a free back buffer is then in the pass that draws to it
    //   first (Tone map & output), not in its present.  Special K's present interval: 0 is off,
    //     -1 the game's own setting (on or off)
    const int   interval = config.render.framerate.present_interval;
    const float refresh  = interval != 0 ? RefreshRate () / static_cast <float> (std::max (interval, 1)) : 0.0f;

    if (refresh > 0.0f && cpu_wait > 0.04f && std::abs (c.period - 1000.0f / refresh) < 0.02f * c.period)
    {
      color = IM_COL32 (150, 200, 255, 255);
      return "V-Sync";
    }

    if (std::min (cpu_wait, gpu_wait) > 0.10f)
    {
      color = IM_COL32 (150, 200, 255, 255);
      return "Waiting (V-Sync or limit)";
    }

    // The two are about 5 % of the frame apart when neither waits: the GPU's has Special K's own work
    //   in it (0.15 ms at 3840x2160), and the CPU's is as much short (what the render thread runs while
    //     the jobs do counts as sleep).  Within 4 % of that they are too close to tell which sets it.
    const float lead = cpu_wait - gpu_wait + 0.05f;

    // A GPU that was idle for a good part of the frame did not set it, whoever waited (one long frame's
    //   idle time can be in the next frame's passes)
    const bool gpu_busy = v.gpu_busy > 0.8f * c.period;

    if (gpu_busy && std::abs (lead) < 0.04f)
    {
      color = IM_COL32 (225, 205, 80, 255);
      return "CPU- and GPU-bound";
    }

    if (! gpu_busy || lead < 0.0f)
    {
      color = IM_COL32 (255, 170, 80, 255);
      return "CPU-bound";
    }

    color = IM_COL32 (120, 230, 120, 255);
    return "GPU-bound";
  }

  // A value's row in a list: a coloured square, the name, its time (right), a faint bar of its share
  void
  ListRow (ImU32 color, const char* name, float ms, float of, bool dim, const char* tip)
  {
    ImDrawList*  dl    = ImGui::GetWindowDrawList ();
    const float  fs    = ImGui::GetFontSize       ();
    const ImVec2 p     = ImGui::GetCursorScreenPos ();
    const float  avail = ImGui::GetContentRegionAvail ().x;
    const float  share = of > 0.0f ? std::clamp (ms / of, 0.0f, 1.0f) : 0.0f;

    dl->AddRectFilled ( p, ImVec2 (p.x + avail * share, p.y + fs),
                        (color & IM_COL32 (255, 255, 255, 0)) | IM_COL32 (0, 0, 0, dim ? 30 : 60) );
    dl->AddRectFilled ( ImVec2 (p.x + fs * 0.2f, p.y + fs * 0.25f),
                        ImVec2 (p.x + fs * 0.7f, p.y + fs * 0.75f), dim ? (color & IM_COL32 (255, 255, 255, 0)) | IM_COL32 (0, 0, 0, 120) : color );

    ImGui::SetCursorScreenPos (ImVec2 (p.x + fs, p.y));

    if (dim) ImGui::TextDisabled    ("%s", name);
    else     ImGui::TextUnformatted (name);

    if (tip != nullptr && ImGui::IsItemHovered ())
      ImGui::SetTooltip ("%s", tip);

    char value [32];
    snprintf (value, sizeof (value), "%.2f", ms);

    const float tw = ImGui::CalcTextSize (value).x;

    ImGui::SameLine           ();
    ImGui::SetCursorScreenPos (ImVec2 (p.x + avail - tw, p.y));

    if (dim) ImGui::TextDisabled    ("%s", value);
    else     ImGui::TextUnformatted (value);
  }

  // A stacked bar of a frame's parts, at ms_per_px
  void
  StackBar (const char* label, const float* parts, const ImU32* colors, int count, const int* order,
            float total, float scale_ms, const char* const* names)
  {
    ImDrawList*  dl    = ImGui::GetWindowDrawList ();
    const float  fs    = ImGui::GetFontSize       ();

    ImGui::TextUnformatted (label);
    ImGui::SameLine        (fs * 2.5f);

    const ImVec2 p     = ImGui::GetCursorScreenPos ();
    const float  avail = ImGui::GetContentRegionAvail ().x - fs * 3.0f;
    const float  h     = fs;

    dl->AddRectFilled (p, ImVec2 (p.x + avail, p.y + h), IM_COL32 (40, 40, 45, 200));

    float x = p.x;

    for ( int k = 0 ; k < count ; ++k )
    {
      const int   i = order != nullptr ? order [k] : k;
      const float w = scale_ms > 0.0f ? parts [i] / scale_ms * avail : 0.0f;

      if (w <= 0.0f)
        continue;

      const float x1 = std::min (x + w, p.x + avail);

      if (x1 > x)
      {
        dl->AddRectFilled (ImVec2 (x, p.y), ImVec2 (x1, p.y + h), colors [i]);

        if (ImGui::IsMouseHoveringRect (ImVec2 (x, p.y), ImVec2 (x1, p.y + h)))
          ImGui::SetTooltip ("%s: %.2f ms", names [i], parts [i]);

        // Its name, if it fits
        const ImVec2 ts = ImGui::CalcTextSize (names [i]);

        if (x1 - x > ts.x + fs * 0.4f)
          dl->AddText (ImVec2 (x + fs * 0.2f, p.y), IM_COL32 (0, 0, 0, 230), names [i]);
      }

      x += w;
    }

    ImGui::Dummy    (ImVec2 (avail, h));
    ImGui::SameLine ();
    ImGui::Text     ("%.2f", total);
  }

  // Nice ms for a scale: 1, 1.5, 2, 3 or 5 times a power of ten, at least v
  float
  NiceCeil (float v)
  {
    if (v <= 0.0f)
      return 1.0f;

    const float p = std::pow (10.0f, std::floor (std::log10 (v)));

    for ( float m : { 1.0f, 1.5f, 2.0f, 3.0f, 5.0f, 10.0f } )
      if (m * p >= v)
        return m * p;

    return 10.0f * p;
  }

  // The history: a column per frame, newest right, CPU above GPU; the frame under the mouse (or
  //   UINT64_MAX), and whether the mouse's button is down on it
  uint64_t
  DrawHistory (const history_s& in, bool inputs, uint64_t marked, bool& pressed)
  {
    ImDrawList* dl    = ImGui::GetWindowDrawList ();
    const float fs    = ImGui::GetFontSize       ();
    const float label = fs * 2.5f;
    const float avail = ImGui::GetContentRegionAvail ().x;
    const float w     = std::max (avail - label, 16.0f);
    const float h     = fs * 3.2f;
    const int   cols  = static_cast <int> (std::min <size_t> (static_cast <size_t> (w), history));
    const float x_end = ImGui::GetCursorScreenPos ().x + label + w;

    // The scale: the visible frames' longest, rounded up
    float most = 0.0f;
    for ( int i = 0 ; i < cols && static_cast <uint64_t> (i) <= in.newest ; ++i )
      if (const frame_s* f = in.Find (in.newest - i); f != nullptr)
        most = std::max ({ most, f->has_cpu ? f->cpu.period : 0.0f, f->has_gpu ? f->gpu_total : 0.0f });

    // Up at once; down once the long frames are gone, with some room left, so that frames about as
    //   long as a step do not switch it back and forth
    if (most > ov.scale_ms || ov.scale_ms <= 0.0f)
      ov.scale_ms = NiceCeil (most);

    else if (const float smaller = NiceCeil (most * 1.1f); smaller < ov.scale_ms)
      ov.scale_ms = smaller;

    const float scale = ov.scale_ms;

    uint64_t worst_id  = 0;
    int      worst_col = -1;

    if (Worst (in, &worst_id) != nullptr && in.newest - worst_id < static_cast <uint64_t> (cols))
      worst_col = cols - 1 - static_cast <int> (in.newest - worst_id);

    const ImVec2 mouse   = ImGui::GetMousePos ();
    bool         on_mark = false; // the mouse is on the worst frame's triangle

    const ImVec2 top (x_end - w, ImGui::GetCursorScreenPos ().y);
    float        bottom = top.y;

    for ( int graph = 0 ; graph < 2 ; ++graph )
    {
      const bool   gpu = graph == 1;
      const ImVec2 p0  = ImGui::GetCursorScreenPos ();

      ImGui::TextUnformatted (gpu ? "GPU" : "CPU");

      const ImVec2 g0 (p0.x + label, p0.y);
      const ImVec2 g1 (x_end,        p0.y + h);

      dl->AddRectFilled (g0, g1, IM_COL32 (30, 30, 35, 200));

      // A line at half the scale
      dl->AddLine ( ImVec2 (g0.x, g0.y + h * 0.5f), ImVec2 (g1.x, g0.y + h * 0.5f),
                    IM_COL32 (255, 255, 255, 40) );

      for ( int c = 0 ; c < cols ; ++c )
      {
        const uint64_t back = static_cast <uint64_t> (cols - 1 - c);

        if (back > in.newest)
          continue;

        const frame_s* f = in.Find (in.newest - back);

        if (f == nullptr || (gpu ? ! f->has_gpu : ! f->has_cpu))
          continue;

        const float x0 = g1.x - static_cast <float> (cols - c);
        const float x1 = x0 + 1.0f;

        // Stacked from the bottom; parts under a pixel go on with the next
        float acc  = 0.0f;
        float last = g1.y;

        const int n = gpu ? far_gpu_groups : far_cpu_phases;

        for ( int i = 0 ; i < n ; ++i )
        {
          acc += gpu ? f->gpu [i] : f->cpu.phase [i];

          const float y = std::max (g1.y - acc / scale * h, g0.y);

          if (last - y >= 1.0f || (i == n - 1 && last > y))
          {
            dl->AddRectFilled (ImVec2 (x0, y), ImVec2 (x1, last), gpu ? gpu_colors [i] : cpu_colors [i]);
            last = y;
          }
        }

        if (! gpu && ! f->cpu.probed && f->has_cpu) // the 2017 code: the frame's time only
        {
          const float y = std::max (g1.y - f->cpu.period / scale * h, g0.y);
          dl->AddRectFilled (ImVec2 (x0, y), ImVec2 (x1, g1.y), cpu_colors [far_cpu_other]);
        }
      }

      // The worst frame of the last 5 seconds, and the frame shown.  The mouse anywhere on the
      //   triangle is on the worst frame: its own column is a single pixel
      if (worst_col >= 0)
      {
        const float x    = g1.x - static_cast <float> (cols - worst_col) + 0.5f;
        const float half = fs * 0.5f;
        const float tip  = g0.y + fs * 0.75f;

        const bool over = inputs && mouse.x >= x - half && mouse.x <= x + half && mouse.y >= g0.y && mouse.y <= tip;

        on_mark |= over;

        dl->AddTriangleFilled ( ImVec2 (x - half, g0.y), ImVec2 (x + half, g0.y), ImVec2 (x, tip),
                                over ? IM_COL32 (255, 170, 150, 255) : IM_COL32 (255, 80, 80, 255) );
      }

      if (marked != UINT64_MAX && in.newest >= marked && in.newest - marked < static_cast <uint64_t> (cols))
      {
        const float x = g1.x - static_cast <float> (in.newest - marked) - 0.5f;
        dl->AddLine (ImVec2 (x, g0.y), ImVec2 (x, g1.y), IM_COL32 (255, 255, 255, 200), 1.0f);
      }

      if (! gpu)
      {
        char s [32];
        snprintf (s, sizeof (s), "%g ms", scale);
        dl->AddText (ImVec2 (g0.x + fs * 0.2f, g0.y), IM_COL32 (255, 255, 255, 140), s);
      }

      bottom = g1.y;

      ImGui::SetCursorScreenPos (ImVec2 (p0.x, p0.y + h + fs * 0.15f));
      ImGui::Dummy              (ImVec2 (avail, 0.0f));
    }

    uint64_t hover = UINT64_MAX;

    // One button over both graphs: pressing it does not move the window, and the mouse can go along
    //   the frames while it is down
    if (inputs)
    {
      const ImVec2 after = ImGui::GetCursorScreenPos ();

      ImGui::SetCursorScreenPos (top);
      ImGui::InvisibleButton    ("##FAR_Perf_History", ImVec2 (w, bottom - top.y));

      pressed = ImGui::IsItemActive ();

      if (pressed || ImGui::IsItemHovered ())
      {
        const int      c    = static_cast <int> (mouse.x - (x_end - static_cast <float> (cols)));
        const uint64_t back = static_cast <uint64_t> (cols - 1 - std::clamp (c, 0, cols - 1));

        hover = on_mark ? worst_id : in.newest - std::min (back, in.newest);
      }

      ImGui::SetCursorScreenPos (after);
      ImGui::Dummy              (ImVec2 (0.0f, 0.0f));
    }

    return hover;
  }

  // (Always as high, whatever the view has: the history below must not move under the mouse as the
  //   views change)
  void
  DrawView (const view_s& v)
  {
    const float fs = ImGui::GetFontSize ();

    auto pad = [&](int rows, int to) { for ( ; rows < to ; ++rows ) ImGui::Dummy (ImVec2 (0.0f, fs)); };

    // The frame: its time, the rate, what sets it
    ImU32       bound_color;
    const char* bound = Bound (v, bound_color);

    const float period = v.cpu_frames > 0 ? v.cpu.period : v.gpu_total;

    ImGui::Text     ("%.0f FPS", period > 0.0f ? 1000.0f / period : 0.0f);
    ImGui::SameLine (fs * 5.0f);
    ImGui::Text     ("%.2f ms", period);
    ImGui::SameLine (fs * 10.0f);
    ImGui::PushStyleColor  (ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4 (bound_color));
    ImGui::TextUnformatted (bound);
    ImGui::PopStyleColor   ();

    if (*bound != '\0' && ImGui::IsItemHovered ())
      ImGui::SetTooltip ( "Here the CPU waited %.2f ms a frame, and the GPU %.2f ms (idle).\n\n"
                          "CPU-bound: the GPU waits for the CPU's next frame.\n"
                          "GPU-bound: the render thread waits for the GPU before the present.\n"
                          "CPU- and GPU-bound: both are busy nearly all of the frame.\n"
                          "V-Sync, Frame rate limit, Waiting: both wait; the display or a limit sets the rate.\n\n"
                          "The GPU's times include the time it waits for the CPU, so they add up to the\n"
                          "frame's time whatever sets it: they show what the GPU costs only when GPU-bound.",
                            v.cpu.wait, v.gpu [far_gpu_present] );

    // The two bars, on one scale: the longer fills the width
    const float scale = std::max ({ period, v.gpu_total, 0.1f }) * 1.02f;

    StackBar ("CPU", v.cpu.phase, cpu_colors, far_cpu_phases, nullptr, v.cpu.period, scale, cpu_names);
    StackBar ("GPU", v.gpu,       gpu_colors, far_gpu_groups, nullptr, v.gpu_total,  scale, gpu_names);

    ImGui::Spacing ();

    // The lists, most first
    if (ImGui::BeginTable ("##FAR_Perf_Lists", 2, ImGuiTableFlags_SizingStretchSame))
    {
      ImGui::TableNextColumn ();
      ImGui::TextDisabled    ("CPU (render thread), ms");

      int rows = 0;

      if (v.cpu_frames > 0)
      {
        int order [far_cpu_phases];
        for ( int i = 0 ; i < far_cpu_phases ; ++i ) order [i] = i;

        std::sort (order, order + far_cpu_phases, [&](int a, int b) { return v.cpu.phase [a] > v.cpu.phase [b]; });

        for ( int i : order )
        {
          if (! v.cpu.probed && i != far_cpu_present && i != far_cpu_other)
            continue;

          ListRow (cpu_colors [i], cpu_names [i], v.cpu.phase [i], v.cpu.period, false, cpu_tips [i]);
          ++rows;
        }

        if (v.cpu.probed)
        {
          ListRow ( cpu_colors [far_cpu_draw_wait], "Draw calls (worker)", v.cpu.draws, v.cpu.period, true,
                    "The draw calls, made on a worker thread beside the game logic and the update: the render "
                    "thread waits for them only when they take longer (\"Waiting for draw calls\")." );

          ListRow ( cpu_colors [far_cpu_logic], "Game logic: areas", v.cpu.area, v.cpu.period, true,
                    "Of the game logic: building the areas it streams in (layouts and rooms)." );

          rows += 2;
        }
      }

      // (The GPU's list beside it has 8 rows at most)
      pad (rows, SK_FAR_FrameProbe_Live (nullptr) ? far_cpu_phases + 2 : 8);

      ImGui::TableNextColumn ();
      ImGui::TextDisabled    ("GPU, ms");

      if (v.gpu_frames > 0)
      {
        int order [far_gpu_groups];
        for ( int i = 0 ; i < far_gpu_groups ; ++i ) order [i] = i;

        std::sort (order, order + far_gpu_groups, [&](int a, int b) { return v.gpu [a] > v.gpu [b]; });

        for ( int k = 0 ; k < far_gpu_groups && k < 8 ; ++k )
        {
          if (v.gpu [order [k]] < 0.005f)
            break;

          ListRow (gpu_colors [order [k]], gpu_names [order [k]], v.gpu [order [k]], v.gpu_total, false, gpu_tips [order [k]]);
        }
      }

      else
        ImGui::TextDisabled ("(waiting for the GPU)");

      ImGui::EndTable ();
    }

    // The costliest passes
    {
      ImGui::Spacing      ();
      ImGui::TextDisabled ("Costliest GPU passes, ms");

      for ( const auto& p : v.passes )
      {
        char name [96];

        if (p.ps == 0)
          snprintf (name, sizeof (name), "no draws (clears, copies, FAR)");

        else if (const auto* s = FindShader (p.ps); s != nullptr)
          snprintf (name, sizeof (name), "%s", s->name);

        else
          snprintf (name, sizeof (name), "%s %08x", p.kind == far_row_dispatch ? "cs" : "ps", p.ps);

        char line [192];

        if (p.w != 0)
          snprintf (line, sizeof (line), "%s  %ux%u%s", name, p.w, p.h, p.count > 1.5f ? std::format (" x{:.0f}", p.count).c_str () : "");
        else
          snprintf (line, sizeof (line), "%s%s", name, p.count > 1.5f ? std::format (" x{:.0f}", p.count).c_str () : "");

        ListRow (gpu_colors [p.group], line, p.ms, v.gpu_total, false, gpu_names [p.group]);
      }

      pad (static_cast <int> (v.passes.size ()), 8);
    }
  }
}

bool
SK_FAR_PerfOverlay_On (void)
{
  return __FAR_PerfOverlay;
}

void
SK_FAR_PerfOverlay_Set (bool on)
{
  __FAR_PerfOverlay = on;
}

// At the end of each frame, before the present (SK_FAR_EndFrameEx, on the render thread)
void
SK_FAR_PerfOverlay_EndFrame (void)
{
  const uint64_t now = __rdtsc ();

  // The setting changed (the control panel, the console): the timing goes in or out
  if (__FAR_PerfOverlay != ov.applied)
  {
    ov.applied = __FAR_PerfOverlay;

    SK_FAR_GPUTime_SetLive    (ov.applied);
    SK_FAR_FrameProbe_SetLive (ov.applied, nullptr);

    if (ov.applied)
    {
      std::scoped_lock lock (ov.lock);

      LARGE_INTEGER qpc, freq;
      QueryPerformanceCounter   (&qpc);
      QueryPerformanceFrequency (&freq);

      ov.live.frames.assign (history, frame_s { });

      ov.live.newest = 0;
      ov.paused      = false;
      ov.hovered     = { };
      ov.held        = { };
      ov.tsc0        = now;
      ov.qpc0        = qpc.QuadPart;
      ov.qpc_us      = 1e6 / static_cast <double> (freq.QuadPart);
      ov.ticks_us    = 0.0;
      ov.begin       = 0;
      ov.present_end = 0;
      ov.ran         = 0;
      ov.ran_thread  = 0;
      ov.mode        = view_average;
      ov.shown       = { };
      ov.shown_at    = -1.0;
      ov.scale_ms    = 0.0f;
    }

    else
    {
      std::scoped_lock lock (ov.lock);

      ov.live  = { };
      ov.still = { };
    }
  }

  if (! ov.applied)
    return;

  // The time stamp counter's rate, from QPC (once 50 ms have passed)
  {
    LARGE_INTEGER qpc;
    QueryPerformanceCounter (&qpc);

    const double us = static_cast <double> (qpc.QuadPart - ov.qpc0) * ov.qpc_us;

    if (us > 50000.0)
      ov.ticks_us = static_cast <double> (now - ov.tsc0) / us;
  }

  const uint64_t frame   = SK_GetFramesDrawn ();
  const uint64_t present = (ov.begin != 0 && ov.present_end > ov.begin) ? ov.present_end - ov.begin : 0;

  // How long this thread did not run since the last frame's end (its own time is counted in the time
  //   stamp counter's ticks)
  uint64_t asleep = 0;

  if ( ULONG64 ran = 0 ; QueryThreadCycleTime (GetCurrentThread (), &ran) )
  {
    const DWORD thread = GetCurrentThreadId ();

    if (ov.begin != 0 && ov.ran_thread == thread && ran > ov.ran && now - ov.begin > ran - ov.ran)
      asleep = (now - ov.begin) - (ran - ov.ran);

    ov.ran        = ran;
    ov.ran_thread = thread;
  }

  if (ov.ticks_us > 0.0)
  {
    if (SK_FAR_FrameProbe_Live (nullptr))
      SK_FAR_FrameProbe_LiveFrame (frame, present, asleep, ov.ticks_us);

    // No probe (the 2017 code): the frame's time, its present and the rest
    else if (ov.begin != 0)
    {
      const double to_ms = 1.0 / (ov.ticks_us * 1000.0);

      far_perf_cpu_s r;

      r.frame  = frame;
      r.period = static_cast <float> (static_cast <double> (now - ov.begin) * to_ms);

      r.phase [far_cpu_present] = std::min (static_cast <float> (static_cast <double> (present) * to_ms), r.period);
      r.phase [far_cpu_other]   = r.period - r.phase [far_cpu_present];

      SK_FAR_PerfOverlay_AddCPU (r);
    }
  }

  ov.begin = now;
}

// After the present (Special K's END_FRAME)
void
SK_FAR_PerfOverlay_PresentDone (void)
{
  if (ov.applied)
    ov.present_end = __rdtsc ();
}

void
SK_FAR_PerfOverlay_AddCPU (const far_perf_cpu_s& cpu)
{
  std::scoped_lock lock (ov.lock);

  if (ov.live.frames.empty ())
    return;

  frame_s& f = Slot (cpu.frame);

  f.cpu     = cpu;
  f.has_cpu = true;
  f.at      = Now ();

  ov.live.newest = std::max (ov.live.newest, cpu.frame);
}

// A frame the GPU has done: its rows into groups (a pass with no draws of its own goes with the
//   pass before)
void
SK_FAR_PerfOverlay_AddGPU (uint64_t frame, const far_perf_row_s* rows, size_t count)
{
  std::scoped_lock lock (ov.lock);

  if (ov.live.frames.empty () || (ov.live.newest > frame && ov.live.newest - frame >= history))
    return;

  frame_s& f = Slot (frame);

  f.rows.assign (rows, rows + count);
  f.gpu_total = 0.0f;

  std::fill (std::begin (f.gpu), std::end (f.gpu), 0.0f);

  uint8_t group = far_gpu_present;

  for ( auto& r : f.rows )
  {
    if (r.kind == far_row_start || r.kind == far_row_present)
      group = far_gpu_present;

    else if (r.ps != 0)
    {
      const far_perf_shader_s* s = FindShader (r.ps);
      group = s != nullptr ? s->group : far_gpu_other;
    }

    r.group = group;

    f.gpu [group] += r.us / 1000.0f;
    f.gpu_total   += r.us / 1000.0f;
  }

  f.has_gpu = true;
}

// Every frame, in Special K's ImGui frame
void
SK_FAR_PerfOverlay_Draw (bool control_panel_open)
{
  if (! (__FAR_PerfOverlay && ov.applied))
    return;

  std::scoped_lock lock (ov.lock);

  if (ov.live.frames.empty ())
    return;

  const float fs     = ImGui::GetFontSize ();
  const float width  = fs * 30.0f;
  const bool  inputs = control_panel_open;

  ImGui::SetNextWindowPos             (ImVec2 (fs, fs * 6.0f), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSizeConstraints (ImVec2 (width, 0.0f), ImVec2 (width, FLT_MAX));
  ImGui::SetNextWindowBgAlpha         (0.85f);

  bool open = true;

  const ImGuiWindowFlags flags =
    ImGuiWindowFlags_AlwaysAutoResize   | ImGuiWindowFlags_NoCollapse |
    ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav      |
    (inputs ? ImGuiWindowFlags_None : ImGuiWindowFlags_NoInputs);

  if (ImGui::Begin ("FAR Performance###FAR_PerfOverlay", inputs ? &open : nullptr, flags))
  {
    const double now = Now ();

    // What the tables show: made again 4 times a second (the average, the worst), or a held frame
    const bool stale = ov.shown_at < 0.0 || now - ov.shown_at >= 0.25 || ov.shown_mode != ov.mode;

    if (stale)
    {
      switch (ov.mode)
      {
        case view_average:
          ov.shown = AverageView ();
          break;

        case view_worst:
          if (const frame_s* w = Worst (ov.live); w != nullptr)
            ov.shown = FrameView (ov.live, *w);
          break;

        case view_held:
          ov.shown = ov.held;
          break;
      }

      ov.shown_at   = now;
      ov.shown_mode = ov.mode;
    }

    // The frame under the mouse in the history (found there last time), else the mode's
    const view_s& show = ov.hovered.valid ? ov.hovered : ov.shown;

    // The mode
    if (inputs)
    {
      int mode = static_cast <int> (ov.mode);

      ImGui::RadioButton ("Last 0.5 s", &mode, view_average); ImGui::SameLine ();
      ImGui::RadioButton ("Worst of 5 s", &mode, view_worst); ImGui::SameLine ();
      ImGui::BeginDisabled (ov.mode != view_held);
      ImGui::RadioButton ("Held frame", &mode, view_held);
      ImGui::EndDisabled ();

      ov.mode = static_cast <view_mode_e> (mode);
    }

    else
    {
      ImGui::TextDisabled ( "%s", ov.mode == view_average ? "Last 0.5 s (average)" :
                                  ov.mode == view_worst   ? "Worst frame of the last 5 s" : "Held frame" );
    }

    if (show.valid && show.at > 0.0)
    {
      ImGui::SameLine     ();
      ImGui::TextDisabled ("(%.1f s ago)", std::max (now - show.at, 0.0));
    }

    ImGui::Separator ();

    if (show.valid)
      DrawView (show);
    else
      ImGui::TextDisabled ("(waiting for frames)");

    std::string why;
    if (! SK_FAR_FrameProbe_Live (&why) && ! why.empty ())
      ImGui::TextDisabled ("The CPU's phases are not timed: %s", why.c_str ());

    ImGui::Spacing ();
    ImGui::TextDisabled ( ov.paused ? "History, paused (a click holds the frame)" :
                          inputs    ? "History (the mouse on a frame shows it, a click holds it)" : "History" );

    const uint64_t marked = ov.hovered.valid ? ov.hovered.id :
                            ov.mode == view_average ? UINT64_MAX : ov.shown.id;

    bool           pressed = false;
    const uint64_t hover   = DrawHistory (ov.paused ? ov.still : ov.live, inputs, marked, pressed);

    if (hover == UINT64_MAX)
    {
      ov.hovered = { };
      ov.paused  = false;
    }

    // The mouse comes onto the history: it stands still from here on (new frames go on into the live
    //   one), up to the newest frame the GPU's times are in for
    else if (! ov.paused)
    {
      ov.still  = ov.live;
      ov.paused = true;

      for ( int i = 0 ; i < 16 && ov.still.newest > 0 ; ++i )
      {
        if (const frame_s* f = ov.still.Find (ov.still.newest); f != nullptr && f->has_cpu && f->has_gpu)
          break;

        --ov.still.newest;
      }
    }

    // The frame under the mouse shows from the next frame on; a click holds it
    else
    {
      if (ov.hovered.valid && ov.hovered.id == hover)
        ;

      else if (const frame_s* f = ov.still.Find (hover); f != nullptr)
        ov.hovered = FrameView (ov.still, *f);

      if (pressed && ov.hovered.valid)
      {
        ov.held     = ov.hovered;
        ov.mode     = view_held;
        ov.shown_at = -1.0;
      }
    }
  }

  ImGui::End ();

  // Closed with its X: saved, as the control panel's checkbox does
  if (! open)
  {
    __FAR_PerfOverlay = false;

    far_perf_overlay->store (false);
    far_prefs->write        (far_prefs_file);
  }
}
