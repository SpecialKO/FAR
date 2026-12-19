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
// NieR:Automata - the performance overlay (perf_overlay.cpp): what one frame's CPU and GPU time
//   is spent on, from the frame probe's timing (frame_probe.cpp) and the pass timer (draw_log.cpp)
//

#pragma once

#include <cstdint>
#include <string>

// The render thread's frame, in order, from its buffer uploads to the next frame's: they add up
//   to the frame's time (2021+ code; the 2017 code has only the present and the rest)
enum far_cpu_phase_e
{
  far_cpu_uploads,     // the buffer uploads queued since the last frame
  far_cpu_logic,       // the game logic's own systems (job A, without the update)
  far_cpu_update,      // the update: entities, their AI and physics (the game logic waits for it)
  far_cpu_draw_wait,   // the render thread waits for the draw calls (job B) after the game logic
  far_cpu_render_jobs, // the render jobs at the end of the frame
  far_cpu_present,     // the present (Special K's, the driver's), and FAR's work before it
  far_cpu_other,       // the rest: Special K's frame rate limit, the game's other work
  far_cpu_phases
};

struct far_perf_cpu_s
{
  uint64_t frame  = 0;                   // SK_GetFramesDrawn () when its present began
  float    period = 0.0f;                // ms, to the next frame's start
  float    phase [far_cpu_phases] = { }; // ms
  float    draws  = 0.0f;                // ms of the draw calls (job B, on a worker beside the game logic)
  float    area   = 0.0f;                // ms of the game logic building streamed areas
  float    wait   = 0.0f;                // ms the render thread slept, other than for the game logic and the
                                         //   draw calls: for the GPU, V-Sync or a limit
  bool     probed = false;               // the frame probe timed the phases (else only present and other)
};

// The GPU's work by group, in the frame's order
enum far_gpu_group_e : uint8_t
{
  far_gpu_present, // idle until the CPU's next frame, with the present and the frame's start (clears)
  far_gpu_depth,   // the depth prepass
  far_gpu_lights,  // light culling, reflection cubes
  far_gpu_shadows, // the sun's shadow cascades
  far_gpu_mask,    // the sun's shadow mask
  far_gpu_shafts,  // volumetric lighting: sunlit haze, sun shafts, spot lights' beams
  far_gpu_ao,      // ambient occlusion
  far_gpu_skin,    // skin blur
  far_gpu_scene,   // the scene's models (opaque pass)
  far_gpu_water,
  far_gpu_effects, // effects and particles
  far_gpu_motion,  // motion blur
  far_gpu_bloom,   // bloom and exposure
  far_gpu_post,    // other post-processing (depth of field, anti-aliasing, screen filters)
  far_gpu_output,  // tone mapping, sharpening, the HDR output
  far_gpu_ui,      // HUD, menus, text
  far_gpu_other,   // shaders FAR does not know (Special K's, other effects)
  far_gpu_groups
};

struct far_perf_shader_s
{
  uint32_t        crc;
  far_gpu_group_e group;
  const char*     name;
};

// A timed row of the pass timer: a pass (the work from one change of render targets to the next)
//   or a dispatch
enum far_perf_row_e : uint8_t { far_row_start, far_row_present, far_row_pass, far_row_dispatch };

struct far_perf_row_s
{
  float    us;      // GPU time to the next row
  uint32_t ps;      // its first draw's pixel shader, or the dispatch's compute shader (0: none)
  uint16_t rt_w, rt_h;
  uint16_t draws;
  uint8_t  kind;    // far_perf_row_e
  uint8_t  group;   // far_gpu_group_e (filled in by the overlay)
};

// perf_overlay.cpp
bool                     SK_FAR_PerfOverlay_On         (void); // the setting
void                     SK_FAR_PerfOverlay_Set        (bool on);
void                     SK_FAR_PerfOverlay_EndFrame   (void); // SK_FAR_EndFrameEx, on the render thread
void                     SK_FAR_PerfOverlay_PresentDone(void); // after the present (Special K's END_FRAME)
void                     SK_FAR_PerfOverlay_Draw       (bool control_panel_open);
void                     SK_FAR_PerfOverlay_AddCPU     (const far_perf_cpu_s& cpu);
void                     SK_FAR_PerfOverlay_AddGPU     (uint64_t frame, const far_perf_row_s* rows, size_t count);

// frame_probe.cpp: the probe's timing stubs stay in while the overlay is on (2021+ code)
bool                     SK_FAR_FrameProbe_SetLive     (bool on, std::string* why);
bool                     SK_FAR_FrameProbe_Live        (std::string* why);
void                     SK_FAR_FrameProbe_LiveFrame   (uint64_t frame, uint64_t present_ticks, uint64_t asleep_ticks, double ticks_per_us);

// draw_log.cpp: the GPU's passes timed every frame while the overlay is on
void                     SK_FAR_GPUTime_SetLive        (bool on);
