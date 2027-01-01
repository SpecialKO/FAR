//
// Copyright 2017  Andon  "Kaldaien" Coleman,
//                 Niklas "DrDaxxy"  Kielblock,
//                 Peter  "Durante"  Thoman
//
//        Francesco149, Idk31, Smithfield, and GitHub contributors.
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

#ifndef __SK__PlugIn__FAR_Game_H__
#define __SK__PlugIn__FAR_Game_H__

#include <minwindef.h>

using vec3_t = float [3]; // X,Z,Y


// D3D11 function types of the calls FAR handles (Special K's d3d11_core.h had them)
using D3D11_Dispatch_pfn = void (WINAPI *)(
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 ThreadGroupCountX,
  _In_ UINT                 ThreadGroupCountY,
  _In_ UINT                 ThreadGroupCountZ
);
using D3D11_RSSetViewports_pfn = void (WINAPI *)(
        ID3D11DeviceContext* This,
        UINT                 NumViewports,
  const D3D11_VIEWPORT*      pViewports
);
using D3D11_OMSetRenderTargets_pfn = void (WINAPI *)(
           ID3D11DeviceContext           *This,
  _In_     UINT                           NumViews,
  _In_opt_ ID3D11RenderTargetView *const *ppRenderTargetViews,
  _In_opt_ ID3D11DepthStencilView        *pDepthStencilView
);
using D3D11_ResolveSubresource_pfn = void (WINAPI *)(
  _In_ ID3D11DeviceContext *This,
  _In_ ID3D11Resource      *pDstResource,
  _In_ UINT                 DstSubresource,
  _In_ ID3D11Resource      *pSrcResource,
  _In_ UINT                 SrcSubresource,
  _In_ DXGI_FORMAT          Format
);

using D3D11Dev_CreateBuffer_pfn = HRESULT (WINAPI *)(
  _In_           ID3D11Device            *This,
  _In_     const D3D11_BUFFER_DESC       *pDesc,
  _In_opt_ const D3D11_SUBRESOURCE_DATA  *pInitialData,
  _Out_opt_      ID3D11Buffer           **ppBuffer
);
using D3D11Dev_CreateShaderResourceView_pfn = HRESULT (WINAPI *)(
  _In_           ID3D11Device                     *This,
  _In_           ID3D11Resource                   *pResource,
  _In_opt_ const D3D11_SHADER_RESOURCE_VIEW_DESC  *pDesc,
  _Out_opt_      ID3D11ShaderResourceView        **ppSRView
);
using D3D11Dev_CreateUnorderedAccessView_pfn = HRESULT (WINAPI *)(
  _In_            ID3D11Device                     *This,
  _In_            ID3D11Resource                   *pResource,
  _In_opt_  const D3D11_UNORDERED_ACCESS_VIEW_DESC *pDesc,
  _Out_opt_       ID3D11UnorderedAccessView       **ppUAView
);

using D3D11_DrawInstanced_pfn = void (WINAPI *)(
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 VertexCountPerInstance,
  _In_ UINT                 InstanceCount,
  _In_ UINT                 StartVertexLocation,
  _In_ UINT                 StartInstanceLocation
);
using D3D11_DrawInstancedIndirect_pfn = void (WINAPI *)(
  _In_ ID3D11DeviceContext *This,
  _In_ ID3D11Buffer        *pBufferForArgs,
  _In_ UINT                 AlignedByteOffsetForArgs
);
using D3D11Dev_CreateTexture2D_pfn = HRESULT (WINAPI *)(
  _In_            ID3D11Device            *This,
  _In_      const D3D11_TEXTURE2D_DESC    *pDesc,
  _In_opt_  const D3D11_SUBRESOURCE_DATA  *pInitialData,
  _Out_opt_       ID3D11Texture2D        **ppTexture2D
);
using D3D11_DrawIndexed_pfn = void (WINAPI *)(
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 IndexCount,
  _In_ UINT                 StartIndexLocation,
  _In_ INT                  BaseVertexLocation
);
using D3D11_Draw_pfn = void (WINAPI *)(
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 VertexCount,
  _In_ UINT                 StartVertexLocation
);
using D3D11_DrawIndexedInstanced_pfn = void (WINAPI *)(
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 IndexCountPerInstance,
  _In_ UINT                 InstanceCount,
  _In_ UINT                 StartIndexLocation,
  _In_ INT                  BaseVertexLocation,
  _In_ UINT                 StartInstanceLocation
);
using D3D11_DrawIndexedInstancedIndirect_pfn = void (WINAPI *)(
  _In_ ID3D11DeviceContext *This,
  _In_ ID3D11Buffer        *pBufferForArgs,
  _In_ UINT                 AlignedByteOffsetForArgs
);
using D3D11_DrawInstanced_pfn = void (WINAPI *)(
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 VertexCountPerInstance,
  _In_ UINT                 InstanceCount,
  _In_ UINT                 StartVertexLocation,
  _In_ UINT                 StartInstanceLocation
);
using D3D11_DrawInstancedIndirect_pfn = void (WINAPI *)(
  _In_ ID3D11DeviceContext *This,
  _In_ ID3D11Buffer        *pBufferForArgs,
  _In_ UINT                 AlignedByteOffsetForArgs
);


extern
HRESULT
WINAPI
D3D11Dev_CreateBuffer_Override (
  _In_           ID3D11Device            *This,
  _In_     const D3D11_BUFFER_DESC       *pDesc,
  _In_opt_ const D3D11_SUBRESOURCE_DATA  *pInitialData,
  _Out_opt_      ID3D11Buffer           **ppBuffer ) noexcept;

extern
HRESULT
WINAPI
D3D11Dev_CreateShaderResourceView_Override (
  _In_           ID3D11Device                     *This,
  _In_           ID3D11Resource                   *pResource,
  _In_opt_ const D3D11_SHADER_RESOURCE_VIEW_DESC  *pDesc,
  _Out_opt_      ID3D11ShaderResourceView        **ppSRView ) noexcept;

extern
HRESULT
STDMETHODCALLTYPE
D3D11Dev_CreateRenderTargetView_Override (
  _In_            ID3D11Device                   *This,
  _In_            ID3D11Resource                 *pResource,
  _In_opt_  const D3D11_RENDER_TARGET_VIEW_DESC  *pDesc,
  _Out_opt_       ID3D11RenderTargetView        **ppRTView ) noexcept;

extern
HRESULT
STDMETHODCALLTYPE
D3D11Dev_CreateUnorderedAccessView_Override (
  _In_            ID3D11Device                     *This,
  _In_            ID3D11Resource                   *pResource,
  _In_opt_  const D3D11_UNORDERED_ACCESS_VIEW_DESC *pDesc,
  _Out_opt_       ID3D11UnorderedAccessView       **ppUAView ) noexcept;

extern
void
STDMETHODCALLTYPE
D3D11_PSSetConstantBuffers_Override (
  _In_     ID3D11DeviceContext*  This,
  _In_     UINT                  StartSlot,
  _In_     UINT                  NumBuffers,
  _In_opt_ ID3D11Buffer *const  *ppConstantBuffers ) noexcept;

extern
void
STDMETHODCALLTYPE
D3D11_PSSetShaderResources_Override (
  _In_           ID3D11DeviceContext             *This,
  _In_           UINT                             StartSlot,
  _In_           UINT                             NumViews,
  _In_opt_       ID3D11ShaderResourceView* const *ppShaderResourceViews ) noexcept;

extern
void
STDMETHODCALLTYPE
D3D11_CSSetShaderResources_Override (
  _In_           ID3D11DeviceContext             *This,
  _In_           UINT                             StartSlot,
  _In_           UINT                             NumViews,
  _In_opt_       ID3D11ShaderResourceView* const *ppShaderResourceViews ) noexcept;

extern
void
STDMETHODCALLTYPE
D3D11_CSSetUnorderedAccessViews_Override (
  _In_           ID3D11DeviceContext             *This,
  _In_           UINT                             StartSlot,
  _In_           UINT                             NumUAVs,
  _In_opt_       ID3D11UnorderedAccessView *const *ppUnorderedAccessViews,
  _In_opt_ const UINT                             *pUAVInitialCounts ) noexcept;

extern
void
STDMETHODCALLTYPE
D3D11_OMSetRenderTargets_Override (
  _In_     ID3D11DeviceContext           *This,
  _In_     UINT                           NumViews,
  _In_opt_ ID3D11RenderTargetView *const *ppRenderTargetViews,
  _In_opt_ ID3D11DepthStencilView        *pDepthStencilView ) noexcept;

extern
void
STDMETHODCALLTYPE
D3D11_OMSetRenderTargetsAndUnorderedAccessViews_Override (
  _In_           ID3D11DeviceContext              *This,
  _In_           UINT                              NumRTVs,
  _In_opt_       ID3D11RenderTargetView    *const *ppRenderTargetViews,
  _In_opt_       ID3D11DepthStencilView           *pDepthStencilView,
  _In_           UINT                              UAVStartSlot,
  _In_           UINT                              NumUAVs,
  _In_opt_       ID3D11UnorderedAccessView *const *ppUnorderedAccessViews,
  _In_opt_ const UINT                             *pUAVInitialCounts ) noexcept;

extern
void
WINAPI
D3D11_DrawIndexedInstanced_Override (
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 IndexCountPerInstance,
  _In_ UINT                 InstanceCount,
  _In_ UINT                 StartIndexLocation,
  _In_ INT                  BaseVertexLocation,
  _In_ UINT                 StartInstanceLocation ) noexcept;

extern
void
WINAPI
D3D11_DrawIndexedInstancedIndirect_Override (
  _In_ ID3D11DeviceContext *This,
  _In_ ID3D11Buffer        *pBufferForArgs,
  _In_ UINT                 AlignedByteOffsetForArgs ) noexcept;

extern
void
WINAPI
D3D11_DrawInstanced_Override (
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 VertexCountPerInstance,
  _In_ UINT                 InstanceCount,
  _In_ UINT                 StartVertexLocation,
  _In_ UINT                 StartInstanceLocation ) noexcept;

extern
void
WINAPI
D3D11_DrawInstancedIndirect_Override (
  _In_ ID3D11DeviceContext *This,
  _In_ ID3D11Buffer        *pBufferForArgs,
  _In_ UINT                 AlignedByteOffsetForArgs ) noexcept;

extern
void
STDMETHODCALLTYPE
D3D11_UpdateSubresource_Override (
  _In_           ID3D11DeviceContext* This,
  _In_           ID3D11Resource      *pDstResource,
  _In_           UINT                 DstSubresource,
  _In_opt_ const D3D11_BOX           *pDstBox,
  _In_     const void                *pSrcData,
  _In_           UINT                 SrcRowPitch,
  _In_           UINT                 SrcDepthPitch) noexcept;

extern 
HRESULT
WINAPI
D3D11Dev_CreateTexture2D_Override (
  _In_            ID3D11Device           *This,
  _In_      const D3D11_TEXTURE2D_DESC   *pDesc,
  _In_opt_  const D3D11_SUBRESOURCE_DATA *pInitialData,
  _Out_opt_       ID3D11Texture2D        **ppTexture2D ) noexcept;

extern
void
WINAPI
D3D11_DrawIndexed_Override (
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 IndexCount,
  _In_ UINT                 StartIndexLocation,
  _In_ INT                  BaseVertexLocation ) noexcept;

extern
void
WINAPI
D3D11_Draw_Override (
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 VertexCount,
  _In_ UINT                 StartVertexLocation ) noexcept;


// Keyboard & Mouse input fixes (input.cpp)
void SK_FAR_Input_Init         (void);
void SK_FAR_Input_Shutdown     (void); // Unloading: lets go of the mouse cursor
bool SK_FAR_Input_ControlPanel (void);
bool SK_FAR_Input_TweaksControlPanel (void); // Gameplay Tweaks, under Debug Tools
bool SK_FAR_Input_CursorFixCheckbox (void); // One of the Game Bug Fixes (bug_fixes.cpp)
bool SK_FAR_Input_MenuRepeatFixed (void); // Menu key repeat follows the time step
bool SK_FAR_Input_DebugMenuOpen    (void); // The game's debug menu is open
void SK_FAR_Input_DrawCursor       (bool control_panel_open); // Software mouse cursor, every frame
float SK_FAR_HDRGameWhiteNits      (void); // The game's white in nits while it outputs HDR10, else 0 (hdr.cpp)
float SK_FAR_HDRUIWhiteNits        (void); // Its UI's white in nits in HDR, as UI Brightness has it (hdr_ui.cpp)
bool SK_FAR_Input_FastLoadScreensAvailable (void);       // Loading screen animations can be sped up
void SK_FAR_Input_SetFastLoadScreens       (bool enable); // ... and are, while loading
uint8_t*    SK_FAR_Input_FindPattern        (const char* name, const char* pattern); // Unique match in the exe's code, or nullptr

// Byte patterns in the game's code (scan.cpp): every scan of FAR's comes here, and the matches are
//   kept between starts. The first match at or after 'after' (mask 0x00 = any byte, nullptr = none)
//   (code_only false: in all of the exe's sections, for text). No match is kept only with keep_none:
//   for a probe made before FAR changes any code, such as which release this is
uint8_t*    SK_FAR_ScanCode       (const uint8_t* bytes, const uint8_t* mask, size_t len,
                                   const uint8_t* after = nullptr, uintptr_t align = 1,
                                   bool code_only = true, bool keep_none = false);
void        SK_FAR_ScanCache_Save (const wchar_t* when); // Writes what is new in the cache (not in a reloaded copy)

// Work on one of the Windows thread pool's threads (sk_api.cpp): with wait, SK_FAR_Pool_Wait waits
//   for it and must be called. Without a pool, or with wait while SK_FAR_InitLoaderLock is set,
//     the work is done before this returns
PTP_WORK    SK_FAR_Pool_Start     (void (*fn)(void), const wchar_t* name, bool wait);
void        SK_FAR_Pool_Wait      (PTP_WORK work);

// While FAR's init runs under the loader lock (Special K's SK_PLUGIN_INIT_LOADER_LOCK: loaded as
//   Special K's DLL starts, before the game's code). No thread starts before the init returns, so
//     nothing in it may wait for one: work it would wait for is done on the init's own thread
extern bool SK_FAR_InitLoaderLock;

// FAR's patching on other threads after the init: a save loaded at startup waits for all of it (game_fixes.cpp)
void        SK_FAR_Patching_Begin (void);
void        SK_FAR_Patching_End   (void);
bool        SK_FAR_Input_OpenDebugMenu      (void);                                  // As the Debug Menu key, at the next input update
bool        SK_FAR_Input_RunOnGameThread    (void (*call)(void));                    // Once, at the next input update (game thread)
bool        SK_FAR_Input_HoldKeys           (const uint32_t* mask);                  // Hold the game's key indexes in mask (192 bits, MSB first as the game's arrays) until changed; nullptr releases
bool        SK_FAR_Input_InjectKey          (int index, int frames);                 // Hold the game's key index for N input updates (pressed on the first)

// Game state (defined in input.cpp: its start-up scan finds the globals, and its hook on the player's
//   input update is where the player shows up).  Globals: on that scan's own thread, ready once it is done
struct SK_FAR_GameGlobals
{
  using timer_get_pfn = float (*)(void* timer);   // Time step, in 60 FPS frames

  const volatile uint32_t* pause_phase = nullptr; // 1 gameplay, 2 pause menu, 4 pause screen
  const volatile uint32_t* pause_step  = nullptr;
  const volatile uint32_t* not_loading = nullptr; // 0 while loading
  const volatile uint32_t* flags       = nullptr; // Debug flag group 0 (DBG); script flags start 0x80 before it
  void*                    timer       = nullptr;
  timer_get_pfn            timer_get   = nullptr;
  volatile bool            ready       = false;
};

const SK_FAR_GameGlobals& SK_FAR_Game_Globals         (void);
void*                     SK_FAR_Game_Player          (void); // The controlled player (position at +50h), nullptr outside its input updates
void*                     SK_FAR_Game_PlayerThisFrame (void); // The player, if its input update ran since the last call, else nullptr (once a frame)

// One script event trigger (event_trigger), see fps_fixes.cpp
struct SK_FAR_ScriptTrigger
{
  uintptr_t trigger  = 0;
  int       manager  = 0;     // Index in the script manager list
  uintptr_t script   = 0;     // The manager
  uint32_t  event    = 0;     // The signal it waits for, a name's hash
  uint32_t  sender   = 0;     // From whom (a hash too; the first one, if it waits for several)
  uint32_t  kind     = 0;
  uint32_t  state    = 0;     // Its state's name (a hash): which of the script's handlers runs next
  bool      done     = false;
  bool      busy     = false; // Handler running (its fiber has not returned)
  uint64_t  fiber    = 0;     // Handler fiber (kept after it returns)
  int       depth    = -1;    // Handler fiber's call depth (-1 = unknown)
  char      name [64] = { };  // Owner script
  char      when [128] = { }; // The story's states it counts in, any of them, or with a "!" not in that ("q660/RUN_1 !q660_1/DONE")
};

// Called with each frame's signal read list as it rotates out (signal store locked)
using SK_FAR_SignalSink_pfn = void (*)(const uint8_t* list);


// Frame-rate fixes (fps_fixes.cpp)
void        SK_FAR_FPSFixes_Install            (uint8_t* frametime_site, uint8_t* ui_frame_time); // By input.cpp: the camera turn's frame time call, the UI frame time
float       SK_FAR_FPSFixes_WorldStep          (void);        // This frame's step (60 FPS frames) as the fixes read it
void        SK_FAR_FPSFixes_SetExtraStep       (float frames); // This thread's next calls make up for that much more; 0: no more
bool        SK_FAR_FPSFixes_Available          (void);        // Frame-rate fixes for animations that count frames
void        SK_FAR_FPSFixes_Enable             (bool enable);
std::string SK_FAR_FPSFixes_Summary            (void);        // One line per fix, + installed / - not found
void        SK_FAR_FPSFixes_SetStateTiming     (bool enable); // Player state changes cost 1/60 s above 60 FPS
void        SK_FAR_FPSFixes_SetStateTimingSub  (bool enable); // ... also for sub-state changes (test only)
void        SK_FAR_FPSFixes_PressBufferTick    (void);        // Once per frame, after the game's update
void        SK_FAR_FPSFixes_StateTimingTick    (void);        // Once per frame, after the game's update
void        SK_FAR_FPSFixes_UITick             (void);        // Once per frame, after the game's update
void        SK_FAR_FPSFixes_UpdateTick         (void);        // Before each update of the game: ticks if no frame was drawn since the last
std::string SK_FAR_FPSFixes_ClothCommand       (const std::string& what); // FAR.Debug cloth: on|off, what it ran
std::string SK_FAR_FPSFixes_StateTimingStatus  (void);        // On/off, changes seen, frames held back

// Script signals and event triggers (fps_fixes.cpp hooks them for its fixes; the debug tools watch them)
bool        SK_FAR_FPSFixes_SetSignalSink      (SK_FAR_SignalSink_pfn sink); // false: signal hooks not installed
size_t      SK_FAR_FPSFixes_ScriptTriggers     (SK_FAR_ScriptTrigger* out, size_t max);

// Test script input replay (debug_tools.cpp)
bool        SK_FAR_DebugTools_ReplayActive     (void);        // A test script is replaying recorded input
bool        SK_FAR_DebugTools_ReplayKeyHeld    (int vKey);    // ... and this virtual key (or mouse button) is held in it

// Actor tracker, a debugging aid (debug_tools.cpp)
void SK_FAR_DebugTools_Init         (void);
void SK_FAR_DebugTools_Tick         (void); // Once per frame
bool SK_FAR_DebugTools_ControlPanel (void); // The overlays, "Open Debug Tools", Frame Rate, Game Bug Fixes, Gameplay Tweaks, LOD Culling
void SK_FAR_DebugTools_DrawWindows  (bool control_panel_open); // The debug tools' own windows, every frame
void SK_FAR_DebugTools_RegisterCommands (void); // FAR.Debug console command
void SK_FAR_DebugTools_Shutdown         (void); // Unloading: close the debug logs
bool        SK_FAR_DebugTools_EntityTable (uintptr_t& table, uintptr_t& slots); // For event_timeline.cpp
bool        SK_FAR_DebugTools_TimeStep    (float& step);
std::string SK_FAR_DebugTools_HashName    (uint32_t hash);            // A signal's name, or #hash
bool        SK_FAR_DebugTools_AddName     (uint32_t hash, const char* name); // false: it has one
std::string SK_FAR_DebugTools_FlagName    (int word, uint32_t mask);
void        SK_FAR_DebugTools_WantEnemyNames (void);                  // Makes the enemy list, if there is none yet
std::string SK_FAR_DebugTools_EnemyName   (const char* type);

// The event timeline, a debugging aid (event_timeline.cpp)
bool        SK_FAR_Game_FindCutscenes      (void);                                 // Finds the game's cutscene slots
int         SK_FAR_Game_CutscenePlaying    (void);                                 // The number of the in-game cutscene that plays (ev<hex>), or 0
void        SK_FAR_EventTimeline_Set       (bool on, bool always);
bool        SK_FAR_EventTimeline_Recording (void);
void        SK_FAR_EventTimeline_EndFrame  (void);                                 // SK_FAR_EndFrameEx, on the render thread
void        SK_FAR_EventTimeline_Draw      (bool control_panel_open);
void        SK_FAR_EventTimeline_Signal    (uint32_t hash, uint64_t value);        // A signal scripts can read this frame
void        SK_FAR_EventTimeline_Note      (const char* name, const char* detail); // Something FAR did
void        SK_FAR_EventTimeline_NoteMore  (const char* name, const char* more);   // Adds to the last note of that name

// What may have gone wrong, above all because of the frame rate
enum class SK_FAR_IssueLevel : uint8_t { Handled, Possible, Certain };  // Handled: FAR's fixes took care of it
enum class SK_FAR_WaitResult : uint8_t { Waiting, Got, Caught, Missed }; // Caught: only because FAR looked back

void        SK_FAR_EventTimeline_Issue     (const char* name, const char* detail, SK_FAR_IssueLevel level);
// A script looked for a signal it waits for; 'since' its last look, or since it began to wait (its first look)
void        SK_FAR_EventTimeline_Wait      (uintptr_t cond, uint32_t event, uint32_t sender, bool first, float since,
                                            SK_FAR_WaitResult result);
void        SK_FAR_EventTimeline_Shutdown  (void);                                 // Unloading: writes its file
std::string SK_FAR_EventTimeline_Command   (const std::string& what, const std::string& arg); // FAR.Debug timeline

// What the scene runner needs of the timeline
struct SK_FAR_TimelineEvent
{
  int         lane   = 0;       // as SK_FAR_EventTimeline_Lane names it
  std::string name, detail;
  double      t0     = 0.0, t1 = -1.0; // seconds on the timeline's clock, -1: not over
  double      ran    = 0.0;     // what it took without pauses, if it is timed
  uint32_t    frames = 0;
  uint32_t    count  = 1;
  int         status = 0;       // 1 may go wrong, 2 goes wrong
  bool        mark   = false, played = false, whole = true;
};

struct SK_FAR_TimelineState
{
  double      now     = 0.0;
  uint32_t    phase   = 0;
  std::string place;            // the story's part
  bool        loading = false;
  int         running = 0;      // script handlers
  uint64_t    moves   = 0;      // goes up as the story, a cutscene or a script handler begins or ends
};

void                               SK_FAR_EventTimeline_Force   (bool on);   // Records, whatever the setting says
const char*                        SK_FAR_EventTimeline_Lane    (int lane);
SK_FAR_TimelineState               SK_FAR_EventTimeline_State   (void);
std::vector <SK_FAR_TimelineEvent> SK_FAR_EventTimeline_Since   (double t0);
std::string                        SK_FAR_EventTimeline_Waits   (void);      // The signals scripts wait for now
std::vector <std::string>          SK_FAR_EventTimeline_Handlers(void);      // The script event handlers there now, by name

// The scene runner, a debugging aid (scene_runner.cpp): plays story scenes by itself at several frame rates
void        SK_FAR_SceneRunner_EndFrame (void);
bool        SK_FAR_SceneRunner_Between  (void); // Running, but not playing a scene
void        SK_FAR_SceneRunner_Shutdown (void);
std::string SK_FAR_SceneRunner_Command  (const std::string& args); // FAR.Debug scenes

// The fight log, a debugging aid (fight_log.cpp): what each enemy of a fight does, for the scene runner's boss mode
void        SK_FAR_FightLog_Clear    (void);                                    // Another fight
void        SK_FAR_FightLog_Run      (int rate);                                // The same one again
void        SK_FAR_FightLog_Frame    (double time, uint32_t main, uintptr_t player, bool quiet); // A frame begins; main: the boss's class; quiet: a cutscene or the like
void        SK_FAR_FightLog_Entity   (uint32_t handle, uintptr_t obj, uint32_t id, uintptr_t info); // info: its entry in the entity table
void        SK_FAR_FightLog_EndFrame (void);
void        SK_FAR_FightLog_Spell    (void);                                    // Forgets what the boss has done already ...
double      SK_FAR_FightLog_News     (void);                                    // ... and when it last did something for the first or second time
std::string SK_FAR_FightLog_Report   (void);
bool        SK_FAR_FightLog_Write    (const std::wstring& path);
std::string SK_FAR_FightLog_Motion   (uintptr_t obj);                           // The animation with the most weight, "": none
void        SK_FAR_FightLog_Damage   (uintptr_t player, int& hits, int& damage); // What the player took since the last question

// How the scene runner's robot keeps out of the way of attacks, a debugging aid (robot_dodge.cpp)
void        SK_FAR_RobotDodge_Frame  (double now, const float pos [3], const char* doing);
double      SK_FAR_RobotDodge_Blade  (uint32_t owner, float pos [3]);
void        SK_FAR_RobotDodge_Pad    (uint32_t buttons, float x, float y);
bool        SK_FAR_RobotDodge_Way    (double now, const float right [3], const float up [3], const float plan [2], float speed, bool may_dash, int nerve, bool (*open) (float dx, float dz, float far_), float way [2], bool& dash, bool& cut);
bool        SK_FAR_RobotDodge_Soft   (float reach, bool (*aims) (const float at [3], void* user), void* user); // Is a shot near that can be destroyed, and that the caller aims at?
float       SK_FAR_RobotDodge_Meets  (const float (*path) [3], int steps, float step, float room); // When something comes nearer than that to a way through the air, 'step' seconds from place to place: 1e9 never
bool        SK_FAR_RobotDodge_Ball   (float reach, float at [3], float& in); // The first shot to get here of those that can be destroyed, in seconds
int         SK_FAR_RobotDodge_Worst  (double secs); // The most damage of one hit in the last so many seconds
std::string SK_FAR_RobotDodge_Report (bool anew);
std::string SK_FAR_RobotDodge_List   (void);

// What the scene runner's robot owns and wears, and how it changes that through the game's menus (robot_gear.cpp)
void        SK_FAR_RobotGear_Prepare  (int died);                               // (something hard is ahead: buys as if it had died so often)
void        SK_FAR_RobotGear_Reset    (int died = 0);                           // ('died': how often it did before, on the same way)
bool        SK_FAR_RobotGear_Busy     (void);
bool        SK_FAR_RobotGear_Change   (std::string& say);                       // Something better to wear than what it has on: starts it
std::string SK_FAR_RobotGear_Shop     (void);                                   // The shop that opened since ShopDone, or ""
void        SK_FAR_RobotGear_ShopDone (void);
void        SK_FAR_RobotGear_Body     (void);                                   // Beside the player's old body: what it has back
void        SK_FAR_RobotGear_Transport (int skip);                              // At an access point: to the first place on the list after 'skip' ones
void        SK_FAR_RobotGear_Inbox    (const std::string& mail = "scenarioMail", bool chapters = false, int nth = 0, int whose = 0); // At an access point: reads the newest mail
void        SK_FAR_RobotGear_Trade    (const std::string& shop, std::string& say); // Buys there, and leaves
bool        SK_FAR_RobotGear_Wants    (bool weapons, bool near_one);            // Whether to go to a trader (for a weapon, or recovery items)
int         SK_FAR_RobotGear_Lacks    (int item);                                // How many of a material its weapons still lack for their next level
bool        SK_FAR_RobotGear_WantsStorage (void);                               // ... for room for more plug-in chips
bool        SK_FAR_RobotGear_Press    (double now, uint32_t& buttons, std::string& say); // Its presses, each frame: false once it is done
void        SK_FAR_RobotGear_Died     (void);                                   // It died: it buys more recovery items from now on
int         SK_FAR_RobotGear_Money    (void);
int         SK_FAR_RobotGear_Purse    (void);                                   // ... and what the ores it has no use for bring
int         SK_FAR_RobotGear_Healing  (void);
bool        SK_FAR_RobotGear_HealsItself (void);                                // Wears a chip whose name is Auto-Heal
std::string SK_FAR_RobotGear_Status   (void);

// The move test, a debugging aid (move_test.cpp): what the same button presses do at several frame rates
void        SK_FAR_MoveTest_Step     (void);                                    // The debug tools' time step hook
void        SK_FAR_MoveTest_Shutdown (void);
std::string SK_FAR_MoveTest_Command  (const std::string& args);                 // FAR.Debug moves
bool        SK_FAR_MoveTest_UseItem  (int id);                                  // As from the item menu: the player uses one
void        SK_FAR_HackPlayer_Step     (void);                                  // The debug tools' time step hook
void        SK_FAR_HackPlayer_Shutdown (void);
std::string SK_FAR_HackPlayer_Command  (const std::string& args);               // FAR.Debug hackplay

// The UI trace, a debugging aid (ui_trace.cpp): how the UI's parts move, frame by frame
void        SK_FAR_UITrace_EndFrame  (void);
void        SK_FAR_UITrace_Shutdown  (void);
std::string SK_FAR_UITrace_Command   (const std::string& what, const std::string& arg); // FAR.Debug uitrace
void        SK_FAR_SceneRunner_PodProgram (int program);                        // Asks for one as the game's button does, 0: lets it go
void        SK_FAR_SceneRunner_Each  (void (*each) (uint32_t handle, uintptr_t obj, uint32_t id, void* user), void* user); // Every entity there is

struct SK_FAR_Entity
{
  uint32_t    handle, id;
  uintptr_t   obj;
  const char* type;       // Its class as RTTI names it: .?AVHackingEnemy@@
  char        name [32];
};

void        SK_FAR_SceneRunner_EachEntity (void (*each) (const SK_FAR_Entity& e, void* user), void* user);
bool        SK_FAR_SceneRunner_Hacking    (void);                               // A hacking game runs

// The story's digital worlds: the scene runner's robot leaves them to the hacking player
bool        SK_FAR_HackPlayer_World      (bool person, uint32_t& buttons, float& x, float& y, float& aim_x, float& aim_y);
bool        SK_FAR_HackPlayer_Credits    (uint32_t& buttons, float& x, float& y, float& aim_x, float& aim_y);
std::string SK_FAR_HackPlayer_WorldState (void);
void        SK_FAR_HackPlayer_WorldLeft  (void);
void        SK_FAR_HackPlayer_Visit      (const std::vector <float>& places);  // Where the ship is to fly in a game that begins at the first of them (x, z, ...)
bool        SK_FAR_SceneRunner_Ray       (const float from [3], const float to [3], float hit [3], float normal [3], bool* wall = nullptr);
bool        SK_FAR_SceneRunner_StageWall (const float from [3], const float to [3]);
void        SK_FAR_SceneRunner_Zones     (void (*each) (const float pos [3], uint32_t id, void* user), void* user);
void        SK_FAR_SceneRunner_Say       (const std::string& line);             // A line for the run's report
void        SK_FAR_SceneRunner_Run       (int& scene, int& run, float& rate);   // The one that plays

// The movie player, a debugging aid (movie_player.cpp): plays any movie from the title screen
struct      SK_FAR_CodeScan;
void        SK_FAR_MoviePlayer_Find         (const SK_FAR_CodeScan& scan); // After SK_FAR_FindTitlePatches
bool        SK_FAR_MoviePlayer_Available    (void);
bool        SK_FAR_Movies_DrawControls      (int place);                   // movies.cpp: 0 control panel, 1 Movie Player
void        SK_FAR_MoviePlayer_Window       (bool* open, int flags);       // debug tools' top bar: Tools > Movie Player
std::string SK_FAR_MoviePlayer_Command      (const std::string& args);     // FAR.Debug movie

// ... and what it uses of the debug tools
bool        SK_FAR_DebugTools_Robot        (bool on);                         // The virtual gamepad; false: a test script has it
void        SK_FAR_DebugTools_RobotPad     (uint32_t buttons, float x, float y, float turn, float tilt = 0.0f); // XINPUT_GAMEPAD_*, LT 10000h, RT 20000h; the sticks
void        SK_FAR_DebugTools_Screenshot   (void);                                         // As FAR.Debug screenshot clean
bool        SK_FAR_DebugTools_RobotSees    (float pos [3], float cam [3], float look [3]); // The player, the camera
int         SK_FAR_DebugTools_PlayerLevel  (void);                            // The controlled player's level, 0: no player or not known
int         SK_FAR_DebugTools_ItemCount    (int id);                          // How many of an item the player carries
int         SK_FAR_DebugTools_PodProgram (int program = -1);                   // The one the player's first Pod carries (0: none), and gives it another
const uint8_t* SK_FAR_DebugTools_LiveSave  (void);                            // What a save made now would hold (without a file's first 12 bytes), or nullptr
void        SK_FAR_DebugTools_RaisePlayer  (int level);                       // ... raised to it on the next time step, as the game's level-up does
void        SK_FAR_DebugTools_PutPlayer    (const float pos [3], float heading);
int         SK_FAR_DebugTools_PhaseNumber  (int index);                       // The story phase (file) of a scene, -1: there is no such scene
uint64_t    SK_FAR_DebugTools_TimeSteps    (void);                            // The game's time steps so far: they stop while a tutorial window waits
bool        SK_FAR_DebugTools_QueueSaveImage (const std::string& file, bool go_on = false); // A whole SlotData_#.dat into the live save image, before the next phase (go_on: the player goes on where it was saved)
int         SK_FAR_DebugTools_SavedScene     (const std::string& file);       // ... and the scene it was saved in, -1: not known
int         SK_FAR_DebugTools_SceneNamed     (const std::string& name);       // The scene of that name, -1: not known
bool        SK_FAR_DebugTools_Chapter        (int index, int who, int& chapter, int& row, int& tab, std::string& label); // Where Chapter Select's screen has an entry
void        SK_FAR_DebugTools_Click          (float x, float y);              // A click there in the menus (UI units); below 0: the real mouse again
std::string SK_FAR_DebugTools_NewGameImage   (void);                          // ... as a new game has it; empty when the game's function was not found
bool        SK_FAR_DebugTools_DebugRoomWith  (const std::string& file);       // ... and the Debug Room with it, on the next time step
void        SK_FAR_DebugTools_RefillWorld  (const std::string& world);        // Doors, scripts, flags and quests, from a save's text; before a StartPhase
std::string SK_FAR_DebugTools_StartPhase   (int index, std::string& label);   // "" if it starts
std::string SK_FAR_DebugTools_Hack         (int game);                        // Starts an Arcade hacking game (1-48), 0: ends it as lost
bool        SK_FAR_DebugTools_Invulnerable (bool on);                         // What it was
bool        SK_FAR_DebugTools_SetToken     (const char* name);                // One of the story's marks
int         SK_FAR_DebugTools_HasToken     (const char* name);                // ... 1: the game has it, 0: it does not, -1: can not be told
std::vector <std::string>
            SK_FAR_DebugTools_Tokens       (const char* begins);              // ... those whose names begin like that
bool        SK_FAR_DebugTools_KeepHealth   (bool on);                         // Hit, but losing no health; what it was
bool        SK_FAR_FPSFixes_TestOff        (const std::string& fix, bool off); // One fix off, to see if a test finds what it fixes
void        SK_FAR_Input_HoldPartnerPrompt (bool off);                        // No prompt on 2B / 9S, whatever the setting says

struct SK_FAR_ActionPrompt
{
  uint32_t owner   = 0;  // an entity's handle
  uint32_t kind    = 0;  // 3Ch: someone to talk to, 3Eh: the partner
  float    pos [3] = { };
};

int         SK_FAR_Input_ActionPrompts     (SK_FAR_ActionPrompt* out, int max); // What the action button does here: how many
bool SK_FAR_ShowAdvancedSettings (void); // The control panel shows every setting (this session only)
bool SK_FAR_AdvancedHeader (const char* label, int flags = 0); // A section shown only then (its own colour)
std::wstring SK_FAR_DebugTools_SaveFolder (void); // The game's save folder, with a trailing backslash

// Manual culling (culling.cpp): LOD Culling, under Debug Tools, and the debug tools' Manual Culling window
bool SK_FAR_Culling_DrawSettings (void);
bool SK_FAR_Culling_DrawControls (bool in_window); // its settings, also atop the Manual Culling window
bool SK_FAR_Culling_Available  (void);
bool SK_FAR_Culling_OnScreen   (const float pos [3], float margin = 0.0f); // Whether the camera shows a place; true if the camera is not known
void SK_FAR_Culling_DrawWindow (void);
std::string SK_FAR_Culling_Command (const std::string& what, const std::string& arg1, const std::string& arg2); // FAR.Debug culling

// Debug pause / frame step: called once per frame with the game's time scale; returns true
//   when it changed it (0 while paused, 1 for each stepped frame)
bool SK_FAR_DebugTools_TimeScale (float& scale);
bool SK_FAR_DebugTools_TimeHeld  (void); // the debug pause holds game time this frame


//
// Shared by FAR's files: the game's state, the settings, Special K's D3D11 originals and
//   the functions one file calls in another (by the file each is in)
//

struct far_game_state_s;
extern far_game_state_s game_state; // Its methods read it, and these
extern bool             __FAR_FastLoads;
extern bool             __FAR_CapMenus;

struct far_game_state_s
{
  uintptr_t
         uiBaseAddr   = 0x0;

  DWORD* pMenu        = nullptr;
  DWORD* pLoading     = nullptr;
  DWORD* pHacking     = nullptr;
  DWORD* pShortcuts   = nullptr;

  float* pHUDOpacity  = nullptr;

  // 2021+ code only; nullptr if the address could not be verified
  float* pTimeScale     = nullptr;
  float* pFrameStep     = nullptr; // the same timer's +B0h: this frame's step, in 60 FPS frames
  DWORD* pCursorVisible = nullptr;
  DWORD* pWorldActive   = nullptr; // 2021+ code only
  DWORD* pNotLoading    = nullptr; // 2021+ code only: 0 from the start of a load until the game runs again
  BYTE*  pFrameStepMin  = nullptr; // 2021+ code only: jae (73h) that keeps the per-frame step >= 1.0
  bool   step_unclamped = false;   // pFrameStepMin is patched to jmp (EBh)
  BYTE*  pShadowBlurDiv = nullptr; // 2021+ code only: mov eax,eax | xorps xmm0,xmm0 before the
                                   //   shadow atlas size becomes the blur radius divisor
  UINT   shadow_blur_shift = 0;    // pShadowBlurDiv is patched to shl eax,n
  BYTE*  pShadowFitDiag = nullptr; // 2021+ code only: displacement (700h) of the lea that picks
                                   //   the near corner each cascade's size is measured to
  bool   shadow_fit_fixed = false; // pShadowFitDiag is patched to 6C0h (the far corner)
  BYTE*  pShadowSizeCall = nullptr;// 2021+ code only: call (length of that diagonal) | movaps xmm6,xmm0
                                   //   that sizes each sun shadow cascade
  int    shadow_hold_stage = 0;    // 0: game's code, 2: FAR's jump to a copy that holds the sizes
  BYTE*  pShadowFarSplit = nullptr;// 2021+ code only: movss xmm1,[rcx+18h] that loads how far
                                   //   the last sun shadow cascade reaches, then the two stores
                                   //     of the 3rd and 4th cascades' far distances
  int    shadow_far_stage = 0;     // 0: game's code, 1: skipped while FAR writes its jump, 2: FAR's
  BYTE*  pShadowNoCast  = nullptr; // 2021+ code only: cmp [rsi+80h],0 | jne that keeps objects whose
                                   //   material says so out of the sun shadow cascades
  int    shadow_nocast_stage = 0;  // 0: game's code, 1: check skipped while FAR writes its jump, 2: FAR's
  BYTE*  pShadowFarCopy = nullptr; // 2021+ code only: movups xmm1,[1st's far] | movups [rsi+174h],xmm1
                                   //   that copies the four sun shadow cascades' distances for the frame
  float* pShadowFars    = nullptr; // Its source: the four cascades' far distances (read before
                                   //   FAR's jump replaces the instruction that says where they are)
  int    shadow_sharp_stage = 0;   // 0: game's code, 1: skipped while FAR writes its jump, 2: FAR's
  BYTE*  pShadowCascadeCasters = nullptr; // 2021+ code only: mov eax,1 | shl eax,cl | and eax,[r14+60h]
                                   //   that keeps a sun shadow caster out of the cascades culling left it out of
  int    shadow_casters_stage = 0; // 0: game's code, 1: test skipped while FAR rewrites it, 2: FAR's
  BYTE*  pLODDistance   = nullptr; // 2021+ code only: divss xmm1,xmm0 | maxss xmm1,xmm8 that computes an
                                   //   object's size on screen (radius / distance) to pick its LOD
  int    lod_dist_stage = 0;       // 0: game's code, 1: skipped while FAR writes its jump, 2: FAR's

  int    present_rate = 1;     // VSYNC
  bool   fast_loading = false; // Limiter's suspended to make loads faster
  bool   time_scaled  = false; // The game's time scale was changed, and must be put back
  bool   capped       = true;  // Actual state of limiter
  bool   enforce_cap  = true;  // User's current preference
  bool   patchable    = false; // True only if the memory addresses can be validated
  bool   b2017        = false; // 2017 code: the original Steam release
  bool   b2021        = false; // 2021+ code: the Microsoft Store release (March 2021) and its
                               //   updates, and Steam since July 2021 (same code)
  bool   bMicrosoftStore = false; // Sold through the Microsoft Store, whatever the code

  bool isInMenu   (void) { return ( pMenu      != nullptr && (*pMenu      & 0x1) != 0 ); }
  bool isLoading  (void) { return ( pLoading   != nullptr && (*pLoading   & 0x1) != 0 ); }
  bool isHacking  (void) { return ( pHacking   != nullptr && (*pHacking   & 0x1) != 0 ); } // 2017 code only
  bool isShorting (void) { return ( pShortcuts != nullptr && (*pShortcuts & 0x1) != 0 ); }

  // In the 2021+ code the loading flag means resources are waiting to be processed, not a
  //   loading screen: it stays set for seconds after a load, and the menu (the first time
  //   it is opened after a load) and the debug menu set it too. The flag that the game
  //   clears when it starts loading is used instead.
  //
  //  Without that flag:
  //  * The menu also stays open while returning from the game to the main menu,
  //      but then the world is already gone, and that is a loading screen.
  bool isFastLoadable (void) {
    if (is2021 () && pNotLoading != nullptr)
      return *pNotLoading == 0;

    return isLoading () && (! (is2021 () && isInMenu () && (! isOutsideWorld ())))
                        && (! SK_FAR_Input_DebugMenuOpen ());
  }

  // The 2021+ code speeds up the loading screen itself (Faster Loading Screens, input.cpp),
  //   which keeps the framerate limit: Fast Load Mode (no limit while loading) is not used there.
  bool useFastLoads (void) {
    return __FAR_FastLoads && (! (is2021 () && SK_FAR_Input_FastLoadScreensAvailable ()));
  }

  // The main menu sets none of the other flags when it is opened for the first time,
  //   and menus do not tolerate an uncapped framerate.
  bool isOutsideWorld (void) { return is2021 () && pWorldActive != nullptr && *pWorldActive == 0; }

  bool needFPSCap (void) {
    if (! patchable)
      return true;

    if (enforce_cap)
      return true;

    __try {
      if (useFastLoads () && isFastLoadable ())
      {
        return false;
      }

      // Menus ran too fast uncapped because their key repeat counted frames; with it
      //   following the game's time step (input.cpp), they can run uncapped too.
      const bool
        menus_uncappable = is2021 () && SK_FAR_Input_MenuRepeatFixed () && (! __FAR_CapMenus);

      if (isOutsideWorld () && (! menus_uncappable))
        return true;

      if (game_state.is2021 ())
      {
        __try
        {
          if (pCursorVisible != nullptr && *pCursorVisible && (! menus_uncappable))
            return true;
        }

        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
      }

      return (! menus_uncappable) &&
        ( isInMenu () || isShorting () );
    }

    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      patchable = false;

      return true;
    }
  }

  void capFPS   (void);
  void uncapFPS (void);

  // 2017 code: hard-coded addresses, for either 2017 Steam build (see SK_FAR_InitPlugin)
  void initFor2017 (bool march_release);

  void initFor2021 (void);

  // 2021+ code: the game state addresses. Searched for at the first frame, not at startup,
  //   where every millisecond delays hooking DXGI (see SK_FAR_PresentFirstFrame).
  void findAddresses2021 (void);

  // The game's code, whatever the store (see SK_FAR_InitPlugin)
  bool is2017 (void) const { return b2017; }
  bool is2021 (void) const { return b2021; }

  // The store, whatever the code: only for platform differences (install folder, Steam API)
  bool isMicrosoftStore (void) const { return bMicrosoftStore; }

  struct {
    struct {
      uint8_t spinlock_bytes [2] = { 0x0, 0x0                     };
      uint8_t sleep_bytes    [6] = { 0x0, 0x0, 0x0, 0x0, 0x0, 0x0 };
    } enable, disable;
  } fps_limit;
};

// Read by FAR's copy of the game's code that sets the cascades' distances (see
//   SK_FAR_InstallShadowDistance); the game's code stores where its shadow settings are.
struct far_shadow_splits_s {
  float          first     = 0.5f; // The first three cascades' far distances, times the 2nd's
  float          second    = 1.0f; //   in the game's settings
  float          third     = 0.0f; //   (the 3rd is never closer than the game's)
  float          last      = 1.0f; // The last cascade's, times the game's
  volatile BYTE* pSettings = nullptr;
  volatile float game_last = 0.0f; // The last cascade's without that factor: the game's code stores it, and the
                                   //   copy of the distances after it takes it (SK_FAR_InstallShadowSharp)
};

struct far_cam_state_s
{
  SK_Keybind freelook_binding = {
    "Toggle Camera Freelook Mode", L"Num 5",
      false, false, false, VK_NUMPAD5
  };

  // Set by far_game_state_s::initFor2017 or findAddresses2021
  vec3_t* pCamera    = nullptr;
  vec3_t* pLook      = nullptr;
  float*  pRoll      = nullptr;

  vec3_t  fwd   = { 0.0F, 0.0F, 0.0F },
          right = { 0.0F, 0.0F, 0.0F },
          up    = { 0.0F, 0.0F, 0.0F };

  bool center_lock = false,
       focus_lock  = false;

  SK_Keybind center_binding {
     "Camera Center Lock Toggle", L"Num /",
     true, true, false, VK_DIVIDE
  };

  SK_Keybind focus_binding {
     "Camera Focus Lock Toggle", L"Ctrl+Shift+F11",
     true, true, false, VK_F11
  };

  // Writes 8 bytes of the game's code, at an offset from the executable's base (what
  //   Special K's "mem l" command did)
  static void writeCode64 (uintptr_t offset, uint64_t value)
  {
    auto* pAddr =
      reinterpret_cast <uint8_t *> (GetModuleHandleW (nullptr)) + offset;

    DWORD dwOld = 0;

    if (VirtualProtect (pAddr, sizeof (value), PAGE_EXECUTE_READWRITE, &dwOld))
    {
      memcpy                (pAddr, &value, sizeof (value));
      FlushInstructionCache (GetCurrentProcess (), pAddr, sizeof (value));
      VirtualProtect        (pAddr, sizeof (value), dwOld, &dwOld);
    }
  }

  bool toggleCenterLock (void) {
    // { 0x0F, 0xC6, 0xC0, 0x00, 0x0F, 0x5C, 0xF1, 0x0F, 0x59, 0xF0, 0x0F, 0x58, 0xCE }                    -0x7 = Center Lock
    if (center_lock) writeCode64 (0x4d5729, 0x0F0112FCD00D290Full);
    else             writeCode64 (0x4d5729, 0x0F90909090909090ull);

    //4cdc89

    return (center_lock = (! center_lock));
  }

  bool toggleFocusLock (void)
  {
    // Center Lock - C1
    if (focus_lock) writeCode64 (0x4D5668, 0x850112FDA10D290Full);
    else            writeCode64 (0x4D5668, 0x8590909090909090ull);

    return (focus_lock = (! focus_lock));
  }
};

extern far_game_state_s    game_state;
extern far_cam_state_s     far_cam;
extern far_shadow_splits_s __FAR_ShadowSplits;

extern SK_LazyGlobal <sk::ParameterFactory> far_factory;
extern volatile LONG                          __FAR_init;
extern float                                  __FAR_MINIMUM_EXT;
extern bool                                   __FAR_Freelook;
extern bool                                   __FAR_FastLoads;
extern bool                                   __FAR_CapMenus;
extern bool                                   __FAR_FastScreens;
extern bool                                   __FAR_FastPauseMenu;
extern bool                                   __FAR_SmallerUploads;
extern bool                                   __FAR_SkipRepeatUploads;
extern bool                                   __FAR_KeepWorkersAwake;
extern bool                                   __FAR_PerfOverlay;
extern bool                                   __FAR_EventTimeline;
extern bool                                   __FAR_EventTimelineAlways;
extern bool                                   __FAR_StateTiming;
extern bool                                   __FAR_FixRates;
extern bool                                   __FAR_ForeignSaves;
extern bool                                   __FAR_ReserveLessMemory;
extern bool                                   __FAR_FixBossStream;
extern bool                                   __FAR_FixNotices;     // bug_fixes.cpp
extern bool                                   __FAR_FixHangarLifts;
extern bool                                   __FAR_FixCommandLift;
extern bool                                   __FAR_FixLockOn;
#if 0 // Count Play Time Past 99 Hours (game_fixes.cpp): turned off
extern bool                                   __FAR_PlayTimePast99;         // the play time counts on past 99:59:59
#endif
extern bool                                   __FAR_SkipLogos;
extern bool                                   __FAR_NoIdleMovie;
extern bool                                   __FAR_AutoLoad;
extern int                                    __FAR_TitleBackground;
extern int                                    __FAR_ButtonIcons;            // 0: by the controller, 1: Xbox, 2: PlayStation (button_icons.cpp)
extern int                                    __FAR_SubtitleBackground;     // percent, 0: none (subtitles.cpp)
extern bool                                   __FAR_SubtitleBackgroundDialogue;
extern bool                                   __FAR_SubtitlesOnTime;        // no wait before the subtitles of spoken lines
extern bool                                   __FAR_PodSpeaker;             // pod_speaker.cpp
extern int                                    __FAR_PodSpeakerVolume;       // percent
extern bool                                   __FAR_PodSpeakerBoth;
extern iSK_INI*                               far_prefs;
extern wchar_t                                far_prefs_file [MAX_PATH + 2];
extern sk::ParameterInt*                      far_gi_workgroups;
extern sk::ParameterFloat*                    far_gi_min_light_extent;
extern sk::ParameterInt*                      far_bloom_width;
extern sk::ParameterBool*                     far_bloom_disable;
extern sk::ParameterBool*                     far_fix_motion_blur;
extern sk::ParameterInt*                      far_bloom_skip;
extern sk::ParameterInt*                      far_ao_width;
extern sk::ParameterInt*                      far_ao_height;
extern sk::ParameterBool*                     far_ao_disable;
extern sk::ParameterBool*                     far_uncap_fps;
extern sk::ParameterBool*                     far_fastload;
extern sk::ParameterBool*                     far_cap_menus;
extern sk::ParameterBool*                     far_fast_screens;
extern sk::ParameterBool*                     far_fast_pause_menu;
extern sk::ParameterBool*                     far_smaller_uploads;
extern sk::ParameterBool*                     far_skip_repeat_uploads;
extern sk::ParameterBool*                     far_keep_workers_awake;
extern sk::ParameterBool*                     far_perf_overlay;
extern sk::ParameterBool*                     far_event_timeline;
extern sk::ParameterBool*                     far_event_timeline_always;
extern sk::ParameterBool*                     far_fast_reflection_cubes;
extern sk::ParameterBool*                     far_fast_skin_blur;
extern sk::ParameterBool*                     far_fast_sun_shadows;
extern sk::ParameterBool*                     far_reuse_buffers;
extern sk::ParameterBool*                     far_spread_area_loading;
extern sk::ParameterBool*                     far_fast_area_sort;
extern sk::ParameterBool*                     far_fast_rays;
extern sk::ParameterBool*                     far_fast_scripts;
extern sk::ParameterBool*                     far_small_jobs;
extern sk::ParameterInt*                      far_enemy_rate;
extern sk::ParameterBool*                     far_steam_in_background;
extern sk::ParameterBool*                     far_state_timing;
extern sk::ParameterBool*                     far_fix_rates;
extern sk::ParameterBool*                     far_foreign_saves;
extern sk::ParameterBool*                     far_reserve_less_memory;
extern sk::ParameterBool*                     far_fix_boss_stream;
#if 0 // Count Play Time Past 99 Hours
extern sk::ParameterBool*                     far_play_time_past_99;
#endif
extern sk::ParameterBool*                     far_skip_logos;
extern sk::ParameterBool*                     far_no_idle_movie;
extern sk::ParameterBool*                     far_auto_load;
extern sk::ParameterInt*                      far_title_background;
extern sk::ParameterInt*                      far_subtitle_background;
extern sk::ParameterBool*                     far_subtitles_on_time;
extern sk::ParameterBool*                     far_subtitle_bg_dialogue;
extern sk::ParameterBool*                     far_rtss_warned;
extern sk::ParameterBool*                     far_osd_disclaimer;
extern sk::ParameterBool*                     far_accepted_license;
extern sk::ParameterStringW*                  far_hudless_binding;
extern sk::ParameterStringW*                  far_center_lock;
extern sk::ParameterStringW*                  far_focus_lock;
extern sk::ParameterStringW*                  far_free_look;
extern sk::ParameterBool*                     far_ui_smooth_grid;
extern bool                                   __FAR_SmoothUIGrid;
extern sk::ParameterBool*                     far_vignette_disable;
extern bool                                   __FAR_DisableVignette;
extern sk::ParameterBool*                     far_ao_fullres;
extern bool                                   __FAR_FullResAO;
extern bool                                   __FAR_AODepthMips;            // the full-size SAO pass reads depth with mips
extern bool                                   __FAR_FastSkinBlur;           // the skin blur draws only around the skin
extern bool                                   __FAR_ReuseBuffers;           // the game gets a kept buffer for the same bytes
extern int                                    __FAR_BufferReuseMB;          // budget for the buffers only FAR holds
extern bool                                   __FAR_SpreadAreaLoading;      // the area layouts' time a frame shrinks above 60 FPS
extern bool                                   __FAR_FastAreaSort;           // FAR's copy of the area objects' list insert
extern bool                                   __FAR_DetailedAreas;          // the cells around the near ones, drawn in detail
extern bool                                   __FAR_FastRays;               // rays skip the mesh parts they miss
extern bool                                   __FAR_FastScripts;            // the scripts' functions come from a hash table
extern bool                                   __FAR_SmallJobs;              // the entities' small jobs run on one thread
extern bool                                   __FAR_FastSunShadows;         // objects outside a sun shadow cascade's square aren't drawn into it
extern int                                    __FAR_FarEnemyRate;           // far enemies' updates a second (0: every frame)
extern bool                                   __FAR_SteamInBackground;      // FAR's thread asks Steam, the game gets its answers
extern int                                    __FAR_SkinBlurLog;            // log its rectangle for n frames
extern sk::ParameterInt*                      far_shadow_scale;
extern int                                    __FAR_ShadowScale;
extern const GUID                             SKID_FAR_ShadowScale;
extern volatile LONG                          __FAR_ShadowTargets;
extern UINT                                   __FAR_ShadowScaleUsed;
extern volatile LONG                          __FAR_FramesEnded;
extern sk::ParameterBool*                     far_shadow_sharpen;
extern bool                                   __FAR_ShadowSharpen;
extern sk::ParameterBool*                     far_shadow_fit;
extern sk::ParameterInt*                      far_shadow_cascades;
extern int                                    __FAR_ShadowCascades;       // FAR_ShadowCascades_*
extern bool                                   __FAR_ShadowFit;
extern sk::ParameterBool*                     far_shadow_steady;
extern bool                                   __FAR_ShadowSteady;
extern sk::ParameterInt*                      far_shadow_dist;
extern int                                    __FAR_ShadowDistance;
extern bool                                   __FAR_ShaftGameReach;       // the volumetric light ends where it would without it
extern float                                  __FAR_ShadowDistanceScale;
extern sk::ParameterInt*                      far_shadow_sharp;
extern int                                    __FAR_ShadowSharpDistance;
extern float                                  __FAR_ShadowFars [4];
extern sk::ParameterInt*                      far_shadow_near;
extern int                                    __FAR_ShadowNearDistance;
extern sk::ParameterBool*                     far_shadow_auto;
extern bool                                   __FAR_ShadowAuto;           // cascades fitted to the view
extern float                                  __FAR_ShadowBiasScale;      // Debug: FAR's mask's depth bias
extern sk::ParameterBool*                     far_shadow_tight;
extern bool                                   __FAR_ShadowTight;          // squares fitted to what is in view
extern bool                                   __FAR_ShadowCascadeOverlay; // Debug: cascades in use as colours
extern bool                                   __FAR_FastReflectionCubes;   // FAR's tiled pass picks the reflection cubes
extern bool                                   __FAR_ReflectionCubeOverlay; // Debug: the reflection cube each pixel reads, as colours
extern int                                    __FAR_ReflectionCubeSolo;    // Debug: every pixel reads this cube (-1: the game's choice)
extern int                                    __FAR_ReflectionCubeView;    // Debug: 0 the cube each pixel reads, 1 the volumes each tile tests
extern int                                    __FAR_ReflectionCubeSlots;   // Debug: the pass sees only this many slots (0: all)
extern sk::ParameterInt*                      far_shadow_casters;
extern int                                    __FAR_ShadowCasters;
extern sk::ParameterInt*                      far_hdr_peak;
extern sk::ParameterInt*                      far_hdr_pending;
extern int                                    __FAR_HDRPending;
extern int                                    __FAR_HDRPeak;
extern sk::ParameterInt*                      far_hdr_ui_brightness;
extern int                                    __FAR_HDRUIBrightness;
extern sk::ParameterInt*                      far_lod_dist;
extern int                                    __FAR_LODDistance;
extern sk::ParameterBool*                     far_detailed_areas;
extern volatile float*                        __FAR_LODDistanceScale;
extern sk::ParameterBool*                     far_manual_culling;
extern bool                                   __FAR_DisableManualCulling;
extern sk::ParameterBool*                     far_msaa_shadows;
extern bool                                   __FAR_MSAAShadows;
extern sk::ParameterBool*                     far_water_fix;
extern bool                                   __FAR_WaterFix;
extern sk::ParameterBool*                     far_bloom_fix;
extern bool                                   __FAR_BloomFix;
extern sk::ParameterBool*                     far_bloom_smooth;
extern bool                                   __FAR_BloomSmooth;
extern sk::ParameterInt*                      far_shaft_steps;
extern int                                    __FAR_ShaftSteps;
extern sk::ParameterBool*                     far_shaft_steady;
extern bool                                   __FAR_ShaftSteady;
extern bool                                   __FAR_SpotShaftGuard;
extern bool                                   __FAR_FastSkyShafts;          // no shadow tests in the shafts' march where nothing can shade the ray
extern bool                                   __FAR_ShaftSums;              // the shafts' march reads its particle terms from a table
extern int                                    __FAR_SkyShaftLog;            // log the nearest casters for n frames
extern int                                    __FAR_SkyShaftDebug;          // 1: every step taken as lit, 2: no check per step (to measure)
extern D3D11Dev_CreateBuffer_pfn              _D3D11Dev_CreateBuffer_Original;
extern D3D11Dev_CreateShaderResourceView_pfn  _D3D11Dev_CreateShaderResourceView_Original;
extern D3D11Dev_CreateTexture2D_pfn           _D3D11Dev_CreateTexture2D_Original;
extern D3D11_DrawIndexed_pfn                  _D3D11_DrawIndexed_Original;
extern D3D11_Draw_pfn                         _D3D11_Draw_Original;

// 2021+ code: the patterns in its code (game_fixes.cpp, which finds most of them)
// Byte patterns in the game's executable code (scan.cpp, which keeps the matches between starts)
struct SK_FAR_CodeScan
{
  // A match of a pattern (-1 bytes are wildcards) that begins at a multiple of align:
  //   the first one, or with unique set the only one (nullptr if there are more).
  uint8_t* find (const std::vector <int>& pattern, uintptr_t align = 1, bool unique = false) const
  {
    std::vector <uint8_t> bytes (pattern.size ()),
                          mask  (pattern.size ());

    for ( size_t i = 0; i < pattern.size (); ++i )
    {
      bytes [i] = static_cast <uint8_t> (pattern [i] < 0 ? 0x00 : pattern [i]);
      mask  [i] = static_cast <uint8_t> (pattern [i] < 0 ? 0x00 : 0xFF);
    }

    uint8_t* match =
      SK_FAR_ScanCode (bytes.data (), mask.data (), bytes.size (), nullptr, align);

    if ( unique && match != nullptr &&
         SK_FAR_ScanCode (bytes.data (), mask.data (), bytes.size (), match + 1, align) != nullptr )
      return nullptr;

    return match;
  }
};

// HDR peak brightness settings (hdr.cpp)
static constexpr int FAR_HDR_GAME_PEAK    = 200;  // At or under it: the game's output
static constexpr int FAR_HDR_PEAK_DISPLAY = -1;   // Follow the display's peak
static constexpr int FAR_HDR_PEAK_MAX     = 4000;

// HDR UI brightness (hdr_ui.cpp)
static constexpr int FAR_HDR_UI_GAME      = 200;  // The game's
static constexpr int FAR_HDR_UI_MIN       = 10;

using SK_FAR_LoadAndPlay_pfn = void (__fastcall *)(int slot);

extern UINT                          __FAR_GlobalIllumWorkGroupSize;
extern bool                          SK_FAR_Reloaded;
extern bool                          SK_FAR_LateLoad;
extern uint8_t*                      far_save_owner_je;  // game_fixes.cpp: found in this build
extern uint8_t*                      far_logo_call;
extern uint8_t*                      far_idle_jbe;
extern SK_FAR_LoadAndPlay_pfn        SK_FAR_LoadAndPlay;
extern int                           far_auto_load_slot;
extern D3D11_Dispatch_pfn            _D3D11_Dispatch_Original;
extern D3D11_RSSetViewports_pfn      _D3D11_RSSetViewports_Original;
extern D3D11_OMSetRenderTargets_pfn  _D3D11_OMSetRenderTargets_Original;
extern D3D11_ResolveSubresource_pfn  _D3D11_ResolveSubresource_Original;

bool SK_FAR_HDR_GameShaderSeen (void); // hdr.cpp
bool SK_FAR_DrawLog_Active     (void); // draw_log.cpp
bool SK_FAR_GPUTime_Active     (void); // draw_log.cpp
bool SK_FAR_HangWatch_Active   (void); // hang_watch.cpp
bool SK_FAR_Culling_Installed  (void); // culling.cpp
bool SK_FAR_BufferUploads_Installed (void); // uploads.cpp
void SK_FAR_InstallBufferUploads    (void); // uploads.cpp: 2021+ code
bool SK_FAR_RepeatUploads_Installed (void); // repeat_uploads.cpp
void SK_FAR_InstallRepeatUploads    (void); // repeat_uploads.cpp: 2021+ code
void SK_FAR_RepeatUploads_BufferCreated (const void* buffer); // repeat_uploads.cpp: from SK_FAR_CreateBuffer

// buffer_reuse.cpp: Reuse Identical Buffers, from SK_FAR_CreateBuffer
bool    SK_FAR_BufferReuse_Eligible   (const D3D11_BUFFER_DESC* pDesc, const D3D11_SUBRESOURCE_DATA* pInitialData);
HRESULT SK_FAR_BufferReuse_Create     (ID3D11Device* This, const D3D11_BUFFER_DESC* pDesc,
                                       const D3D11_SUBRESOURCE_DATA* pInitialData, ID3D11Buffer** ppBuffer);
bool    SK_FAR_BufferReuse_LastWasHit (void); // the frame probe
void    SK_FAR_BufferReuse_EndFrame   (void);

// area_loading.cpp: Spread Out Area Loading, Faster Area Sorting (2026 code)
bool        SK_FAR_AreaLoading_Found    (void);
bool        SK_FAR_AreaSort_Found       (void); // Faster Area Sorting
void        SK_FAR_AreaLoading_EndFrame (void);
std::string SK_FAR_AreaLoading_Status   (void); // the frame probe, FAR.Debug arealoading
void        SK_FAR_AreaLoading_Reset    (void); // FAR.Debug arealoading reset
void        SK_FAR_AreaLoading_Check    (int n); // FAR.Debug arealoading check [<n>]

// detailed_areas.cpp: the cells around the game's 7 near ones, in detail, drawn only
bool        SK_FAR_DetailedAreas_Found    (void);
void        SK_FAR_DetailedAreas_EndFrame (void);
void        SK_FAR_DetailedAreas_LoadOne  (bool one, int x, int y); // FAR.Debug areas load <x> <y>|auto
void        SK_FAR_DetailedAreas_CubeLimit (int n);                 // FAR.Debug areas cubes <n>
std::string SK_FAR_DetailedAreas_Status   (void);                   // FAR.Debug areas
std::string SK_FAR_DetailedAreas_Files    (void);                   // FAR.Debug areas files

// collision_rays.cpp: Faster Collision Rays (2026 code)
bool        SK_FAR_Rays_Found           (void);
void        SK_FAR_Rays_EndFrame        (void);
std::string SK_FAR_Rays_Status          (void);  // FAR.Debug rays
void        SK_FAR_Rays_Reset           (void);  // FAR.Debug rays reset
void        SK_FAR_Rays_Check           (int n); // FAR.Debug rays check [<n>]

// script_lookup.cpp: Faster Script Lookups (2021+ code)
bool        SK_FAR_Scripts_Found        (void);
void        SK_FAR_Scripts_EndFrame     (void);
std::string SK_FAR_Scripts_Status       (void);       // FAR.Debug scripts

// small_jobs.cpp: Small Jobs on One Thread (2021+ code)
bool        SK_FAR_SmallJobs_Found      (void);
void        SK_FAR_SmallJobs_EndFrame   (void);
std::string SK_FAR_SmallJobs_Status     (bool reset); // FAR.Debug smalljobs [reset]

// bug_fixes.cpp: Game Bug Fixes (2021+ code)
void        SK_FAR_BugFixes_Init         (void);
void        SK_FAR_BugFixes_EndFrame     (void);
bool        SK_FAR_BugFixes_ControlPanel (void);     // Game Bug Fixes, under Debug Tools

// difficulty.cpp: Hard and Very Hard rebalanced, Iron Mode (2021+ code)
void        SK_FAR_Difficulty_Init         (void);
void        SK_FAR_Difficulty_EndFrame     (void);
void        SK_FAR_Difficulty_DrawNote     (void);                    // Over the game: a healing item refused
bool        SK_FAR_Difficulty_DrawSettings (void);                    // the Difficulty section of the control panel
std::string SK_FAR_Difficulty_Debug        (const std::string& what, const std::string& value); // FAR.Debug difficulty

// pod_speaker.cpp: Pod on the Controller's Speaker (2021+ code)
void        SK_FAR_PodSpeaker_Init         (void);
void        SK_FAR_PodSpeaker_EndFrame     (void);
bool        SK_FAR_PodSpeaker_DrawSettings (void);                    // the Sound section of the control panel
std::string SK_FAR_PodSpeaker_Status       (const std::string& what); // FAR.Debug podspeaker [watch|stop|test]
void        SK_FAR_PodSpeaker_ControllersChanged (void);              // Special K's notice

// button_icons.cpp: Button Icons
void        SK_FAR_ButtonIcons_Init          (void);
bool        SK_FAR_ButtonIcons_CreateTexture ( ID3D11Device* pDev, const D3D11_TEXTURE2D_DESC* pDesc,
                                               const D3D11_SUBRESOURCE_DATA* pInitialData, ID3D11Texture2D** ppTexture2D,
                                               HRESULT* pResult );  // true: one of the icons' textures, created here
void        SK_FAR_ButtonIcons_EndFrame      (void);
bool        SK_FAR_ButtonIcons_DrawSettings  (void);                  // the Controller section of the control panel
std::string SK_FAR_ButtonIcons_Status        (void);                  // FAR.Debug buttonicons
void        SK_FAR_ButtonIcons_ControllersChanged (void);             // Special K's notice

// shadow_culling.cpp: Faster Sun Shadows (2021+ code)
bool        SK_FAR_SunShadows_Found     (void);
void        SK_FAR_SunShadows_EndFrame  (void);
void        SK_FAR_SunShadows_Context   (ID3D11DeviceContext* pDevCtx); // for the check
std::string SK_FAR_SunShadows_Status    (int check_frames); // FAR.Debug sunshadows [check <frames>]

// steam_calls.cpp: Ask Steam in the Background (2026 Steam code)
bool        SK_FAR_SteamCalls_Found     (void);
void        SK_FAR_SteamCalls_EndFrame  (void);
std::string SK_FAR_SteamCalls_Status    (const std::string& what); // FAR.Debug steam [reset|ask]

// memory_pools.cpp: Reserve Less Memory (2021+ code)
bool        SK_FAR_MemoryPools_Found    (void);
void        SK_FAR_MemoryPools_EndFrame (void);
bool        SK_FAR_MemoryPools_Given    (size_t& given, size_t& all); // in MB; false: off
std::string SK_FAR_MemoryPools_Status   (const std::string& what, int n); // FAR.Debug mempool [touch|fail <n>]

void SK_FAR_RepeatUploads_EndFrame  (void); // repeat_uploads.cpp: FAR.Debug uploadcheck
void SK_FAR_InstallJobs             (void); // jobs.cpp: 2021+ code
bool SK_FAR_Jobs_Found              (void); // jobs.cpp: Keep Worker Threads Awake can be offered
int  SK_FAR_Jobs_CpuThreads         (void); // jobs.cpp: the CPU threads the game may run on
int  SK_FAR_Jobs_MinThreads         (void); // jobs.cpp: the least Keep Worker Threads Awake runs with
void SK_FAR_RepeatUploads_Shutdown  (void); // repeat_uploads.cpp
void SK_FAR_InstallLODDistance (void);

// game.cpp
HRESULT WINAPI
SK_FAR_CreateBuffer (_In_ ID3D11Device *This,
                     _In_ const D3D11_BUFFER_DESC *pDesc,
                     _In_opt_ const D3D11_SUBRESOURCE_DATA *pInitialData,
                     _Out_opt_ ID3D11Buffer **ppBuffer );
HRESULT WINAPI
SK_FAR_CreateShaderResourceView (_In_ ID3D11Device *This,
                                 _In_ ID3D11Resource *pResource,
                                 _In_opt_ const D3D11_SHADER_RESOURCE_VIEW_DESC *pDesc,
                                 _Out_opt_ ID3D11ShaderResourceView **ppSRView );
__declspec (noinline) HRESULT WINAPI
SK_FAR_CreateTexture2D (_In_ ID3D11Device *This,
                        _In_ const D3D11_TEXTURE2D_DESC *pDesc,
                        _In_opt_ const D3D11_SUBRESOURCE_DATA *pInitialData,
                        _Out_opt_ ID3D11Texture2D **ppTexture2D );
__declspec (noinline) void WINAPI
SK_FAR_Draw (_In_ ID3D11DeviceContext *This,
             _In_ UINT VertexCount,
             _In_ UINT StartVertexLocation );
__declspec (noinline) void WINAPI
SK_FAR_DrawIndexed (_In_ ID3D11DeviceContext *This,
                    _In_ UINT IndexCount,
                    _In_ UINT StartIndexLocation,
                    _In_ INT BaseVertexLocation );
void SK_FAR_SetFramerateCap (bool enable);

// d3d11_events.cpp
void SK_FAR_D3D11_InstallEvents (void);

// shadows.cpp
BYTE* SK_FAR_AllocNear (BYTE* pNear, size_t size); // Within 2 GB of pNear, for a 5-byte jump
__declspec (noinline) void STDMETHODCALLTYPE
SK_FAR_OMSetRenderTargets (ID3D11DeviceContext *This,
                           _In_ UINT NumViews,
                           _In_opt_ ID3D11RenderTargetView *const *ppRenderTargetViews,
                           _In_opt_ ID3D11DepthStencilView *pDepthStencilView );
__declspec (noinline) void WINAPI
SK_FAR_RSSetViewports (ID3D11DeviceContext* This,
                       UINT NumViewports,
                       const D3D11_VIEWPORT* pViewports );
__declspec (noinline) void WINAPI
SK_FAR_ResolveSubresource (_In_ ID3D11DeviceContext *This,
                           _In_ ID3D11Resource *pDstResource,
                           _In_ UINT DstSubresource,
                           _In_ ID3D11Resource *pSrcResource,
                           _In_ UINT SrcSubresource,
                           _In_ DXGI_FORMAT Format );
bool
SK_FAR_DrawMSAAShadowMask (ID3D11DeviceContext *pDevCtx,
                           UINT VertexCount,
                           UINT StartVertexLocation );
void SK_FAR_InstallShadowCasters (void);
void SK_FAR_InstallShadowDistance (void);
void SK_FAR_SetShadowSplits (void);
void SK_FAR_SetShadowSharp (void);
void SK_FAR_InstallShadowSharp (void);
void SK_FAR_HoldShadowSizes (void);

// How far the last sun shadow cascade would reach without Sun Shadow Distance (0: as far as it does)
float SK_FAR_GameShadowReach (void);

// Which sun shadow cascade each pixel reads (__FAR_ShadowCascades)
enum {
  FAR_ShadowCascades_Game     = 0, // the game's: the first whose square seen from the sun holds it
  FAR_ShadowCascades_Distance = 1, // FAR's: by distance from the camera
  FAR_ShadowCascades_Sharpest = 2  // the game's, with every caster drawn into every cascade
};

// FAR's own value of each Graphics setting: what FAR.ini starts with, and what every Graphics
//   preset sets first, before its own values (presets.cpp), so a fix turned off comes back on
struct SK_FAR_GraphicsDefaults
{
  bool  fullres_ao      = true;  // Full-Resolution Ambient Occlusion
  int   shadow_scale    = 1;     // Sun Shadow Resolution (x 2048)
  bool  shadow_sharpen  = true;  // Sharper Shadows with Higher Resolution
  bool  shadow_fit      = true;  // Fix Distant Shadows Cut Off at an Angle
  bool  shadow_steady   = true;  // Steady Shadows While the Camera Zooms
  int   shadow_cascades = FAR_ShadowCascades_Distance; // Sun Shadow Cascades
  int   shadow_dist     = 250;   // Sun Shadow Distance, %
  int   finest_dist     = 0;     // Finest Sun Shadows Up To, metres (0: the game's)
  int   sharp_dist      = 30;    // Sharp Sun Shadows Up To, metres
  bool  shadow_auto     = false; // Sharp Sun Shadows Up To: As Far as the View Reaches
  bool  shadow_tight    = true;  // Fit Each Cascade's Square to What Is in View
  int   shadow_casters  = 1;     // Extra Shadow Casters: map geometry
  int   lod_dist        = 200;   // Detail Distance, %
  bool  no_culling      = false; // Disable Manual Culling
  bool  detailed_areas  = false; // Detailed Areas Further Away (a GB of memory)
  bool  bloom_fix       = true;  // Fix Bloom Flicker
  bool  bloom_smooth    = true;  // Smooth Bloom
  int   shaft_steps     = 4;     // Sun Shaft Quality
  bool  shaft_steady    = true;  // Steady Sun Shafts
  UINT  gi_workgroups   = 128;   // Global Illumination Quality: Ultra
  float gi_min_extent   = 0.0f;  // Minimum Light Extent
};

inline constexpr SK_FAR_GraphicsDefaults far_graphics_defaults = { };

// FAR's own value of each Frame Rate setting: what FAR.ini starts with, and what both Frame Rate
//   presets set before their own values (presets.cpp)
struct SK_FAR_FrameRateDefaults
{
  bool uncap_fps             = true;  // Remove 60 FPS Cap
  bool fast_loads            = true;  // Fast Load Mode
  bool fast_screens          = true;  // Faster Loading Screens
  bool fast_pause_menu       = true;  // Faster Pause Menu
  bool fast_reflection_cubes = true;  // Faster Reflection Cubes
  bool fast_skin_blur        = true;  // Faster Skin Blur
  bool fast_sun_shadows      = true;  // Faster Sun Shadows
  bool reuse_buffers         = true;  // Reuse Identical Buffers
  bool spread_area_loading   = true;  // Spread Out Area Loading
  bool fast_area_sort        = true;  // Faster Area Sorting
  bool fast_rays             = true;  // Faster Collision Rays
  bool fast_scripts          = true;  // Faster Script Lookups
  bool small_jobs            = true;  // Small Jobs on One Thread
  int  far_enemy_rate        = 30;    // Cap Far Enemy Updates to 30 FPS: on (updates a second; 0: every frame)
  bool steam_in_background   = true;  // Ask Steam in the Background
  bool smaller_uploads       = true;  // Smaller Buffer Uploads
  bool skip_repeat_uploads   = true;  // Skip Repeated Uploads
  bool keep_workers_awake    = true;  // Keep Worker Threads Awake (a CPU core's worth of spinning)
  bool state_timing          = true;  // 60 FPS Action Timing
  bool fix_rates             = true;  // Fix Frame-Counted Animations
  bool cap_menus             = false; // Failsafe: Cap Menus to 60 FPS
};

inline constexpr SK_FAR_FrameRateDefaults far_framerate_defaults = { };

int  SK_FAR_ShadowCascadesUsed      (void); // __FAR_ShadowCascades, if the game's code allows it
void SK_FAR_MeasureShadowView       (ID3D11DeviceContext* pDevCtx); // at full-screen draws (__FAR_ShadowAuto)
void SK_FAR_InstallShadowSquareFit  (void);
void SK_FAR_Shadows_Shutdown        (void); // before a reload
void SK_FAR_SetShadowCascadeCasters (void);

// Making one of FAR's shaders at a draw: not again once it failed.  What was broken off by an error in
//   it (d3d11_events.cpp) is tried again after 60 frames, a few times
struct SK_FAR_Attempts {
  bool    failed = false;
  UINT    count  = 0;
  ULONG64 next   = 0; // The first frame to try again in

  bool begin (ULONG64 frame)
  {
    if (failed || count >= 5 || frame < next)
      return false;

    ++count;
    next = frame + 60;

    return true;
  }
};

// shadows.cpp

// Puts the game's pixel shader back after a draw that FAR drew with its own
struct SK_FAR_PixelShaderScope {
  ID3D11DeviceContext*          pDevCtx = nullptr;
  SK_ComPtr <ID3D11PixelShader> game_ps;

 ~SK_FAR_PixelShaderScope (void)
  {
    if (pDevCtx != nullptr)
        pDevCtx->PSSetShader (game_ps.p, nullptr, 0);
  }
};

void
SK_FAR_UseShadowMaskShader (ID3D11DeviceContext     *pDevCtx,
                            SK_FAR_PixelShaderScope& scope );

// effects.cpp: the spot lights' shafts with FAR's copy of their shader, whose march always ends
void
SK_FAR_UseVignetteShader   (ID3D11DeviceContext     *pDevCtx,
                            SK_FAR_PixelShaderScope& scope );
bool
SK_FAR_IsVignetteSprite    (ID3D11DeviceContext     *pDevCtx);
void
SK_FAR_UseSpotShaftShader  (ID3D11DeviceContext     *pDevCtx,
                            SK_FAR_PixelShaderScope& scope );

// Debug overlay of the sun shadow cascades in use: drawn at the mask's draw, shown every frame
void SK_FAR_DrawShadowCascadeOverlay      (ID3D11DeviceContext* pDevCtx, UINT VertexCount, UINT StartVertexLocation);
void SK_FAR_DrawShadowCascadeOverlayImGui (void);

// reflections.cpp: FAR's tiled pass in place of the game's reflection cube picker, and its debug views
//   (true: the dispatch was handled)
bool SK_FAR_ReflectionCubes_Dispatch       (ID3D11DeviceContext* pDevCtx, ID3D11ComputeShader* pCS,
                                            UINT groups_x, UINT groups_y, UINT groups_z);
void SK_FAR_DrawReflectionCubeOverlayImGui (void);

// FAR's tiled pass picks the cubes (Global Illumination Quality and Minimum Light Extent left out)
bool SK_FAR_ReflectionCubes_Tiled          (void);

// effects.cpp

// Puts the game's bloom texture back in the slot where a draw read FAR's upscaled one
struct SK_FAR_BloomCompositeScope {
  ID3D11DeviceContext*                 pDevCtx = nullptr;
  UINT                                 slot    = 0;
  SK_ComPtr <ID3D11ShaderResourceView> game_srv;

 ~SK_FAR_BloomCompositeScope (void);
};

bool
SK_FAR_DrawBloom (ID3D11DeviceContext *pDevCtx,
                  bool indexed,
                  UINT Count,
                  UINT StartLocation,
                  INT BaseVertexLocation,
                  SK_FAR_BloomCompositeScope& scope );
bool
SK_FAR_DrawFullResSAO (ID3D11DeviceContext *pDevCtx,
                       UINT VertexCount,
                       UINT StartVertexLocation );
bool
SK_FAR_DrawSkinBlur (ID3D11DeviceContext *pDevCtx,
                     bool indexed,
                     UINT Count,
                     UINT StartLocation,
                     INT BaseVertexLocation );
bool
SK_FAR_DrawLeafShadow (ID3D11DeviceContext *pDevCtx,
                       UINT IndexCount,
                       UINT StartIndexLocation,
                       INT BaseVertexLocation );
bool
SK_FAR_DrawShaftShadowMin (ID3D11DeviceContext *pDevCtx,
                           UINT IndexCount,
                           UINT StartIndexLocation,
                           INT BaseVertexLocation );
bool
SK_FAR_DrawSmoothUIGrid (ID3D11DeviceContext *pDevCtx,
                         UINT IndexCount,
                         UINT StartIndexLocation,
                         INT BaseVertexLocation );
bool
SK_FAR_DrawSunShafts (ID3D11DeviceContext *pDevCtx,
                      UINT VertexCount,
                      UINT StartVertexLocation );
bool
SK_FAR_DrawWater (ID3D11DeviceContext *pDevCtx,
                  UINT IndexCount,
                  UINT StartIndexLocation,
                  INT BaseVertexLocation );
uint32_t SK_FAR_GetBoundPSCrc (ID3D11DeviceContext* pDevCtx, SK_ComPtr <ID3D11PixelShader>& pPS);
bool     SK_FAR_GetTex2DDesc  (ID3D11Resource* pRes, D3D11_TEXTURE2D_DESC* pDesc);

// game.cpp: the paused world behind the pause menu
bool SK_FAR_MenuWorld_Skip       (ID3D11DeviceContext* pDevCtx, int kind, UINT count); // kind: 0 Draw, 1 DrawIndexed, 2 Dispatch
void SK_FAR_MenuWorld_Invalidate (void);
bool SK_FAR_GetTex2DDesc (ID3D11Resource* pRes, D3D11_TEXTURE2D_DESC* pDesc);

// hdr.cpp
__declspec (noinline) void WINAPI
SK_FAR_Dispatch (_In_ ID3D11DeviceContext *This,
                 _In_ UINT ThreadGroupCountX,
                 _In_ UINT ThreadGroupCountY,
                 _In_ UINT ThreadGroupCountZ );
bool
SK_FAR_DrawHDRToneMap (ID3D11DeviceContext *pDevCtx,
                       UINT VertexCount,
                       UINT StartVertexLocation );
int SK_FAR_GetHDRPeak (void);

// hdr_ui.cpp: the brightness of the game's UI in HDR
bool        SK_FAR_HDRUI_Draw     (ID3D11DeviceContext *pDevCtx, bool indexed, UINT count, UINT start, INT base,
                                   SK_FAR_PixelShaderScope& scope); // true: drawn here
void        SK_FAR_HDRUI_ToneMap  (ID3D11DeviceContext *pDevCtx);    // The tone mapper is about to draw
bool        SK_FAR_HDRUI_Active   (void);
void        SK_FAR_HDRUI_EndFrame (void);
void        SK_FAR_HDRUI_DrawLost (void);                            // An error broke off one of FAR's draws
std::string SK_FAR_HDRUI_Status   (const std::string& what);         // FAR.Debug hdrui

// subtitles.cpp: Subtitle Background
bool        SK_FAR_Subtitles_Found        (void);
void        SK_FAR_Subtitles_EndFrame     (void);
bool        SK_FAR_Subtitles_DrawSettings (void);
void**      SK_FAR_Subtitles_DrawingObject (void);                  // The UI object that draws now, on this thread
std::string SK_FAR_Subtitles_Status       (const std::string& what); // FAR.Debug subtitles

// draw_log.cpp
void
SK_FAR_LogDraw (ID3D11DeviceContext* pDevCtx,
                const char* kind,
                UINT count,
                UINT start,
                INT base );
void
SK_FAR_LogDispatch (ID3D11DeviceContext* pDevCtx,
                    UINT x,
                    UINT y,
                    UINT z );
void SK_FAR_DrawLogEndFrame (void);
void
SK_FAR_GPUTime_Draw (ID3D11DeviceContext* pDevCtx,
                     const char* kind,
                     UINT count );
void SK_FAR_GPUTime_DrawDone (ID3D11DeviceContext* pDevCtx);
void
SK_FAR_GPUTime_Mark (ID3D11DeviceContext*    pDevCtx,
                     const char*             kind,
                     UINT                    count,
                     ID3D11RenderTargetView* pRTV,
                     ID3D11DepthStencilView* pDSV );
void SK_FAR_GPUTimeEndFrame (void);
void SK_FAR_HangWatch_Draw        (ID3D11DeviceContext* pDevCtx, const char* kind, UINT count); // hang_watch.cpp
void SK_FAR_HangWatch_PresentDone (void);
void SK_FAR_FrameProbe_EndFrame (void); // frame_probe.cpp: FAR.Debug frameprobe

// frame_probe.cpp: calls FAR's hooks time while the frame probe records (any thread)
enum far_probe_call_e : uint32_t
{
  far_call_buffer,  // ID3D11Device::CreateBuffer         (d3d11_events.cpp)
  far_call_texture, // ID3D11Device::CreateTexture2D      (d3d11_events.cpp)
  far_call_view,    // ID3D11Device::CreateShaderResourceView
  far_call_spawn,   // the game's entity registration     (debug_tools.cpp)
  far_call_kinds
};

struct far_probe_call_s
{
  uint64_t    t0     = 0; // time stamp counter
  uint64_t    t1     = 0;
  uint64_t    bytes  = 0;
  uint32_t    kind   = 0;
  uint32_t    usage  = 0; // D3D11_USAGE
  uint32_t    bind   = 0; // D3D11_BIND_FLAG
  uint32_t    width  = 0;
  uint32_t    height = 0;
  uint32_t    format = 0; // DXGI_FORMAT
  uint32_t    init   = 0; // created with data
  const char* name   = nullptr; // the entity's
  uint64_t    hash   = 0; // of the data, for the larger creations (0: not hashed)
  uint32_t    reused = 0; // Reuse Identical Buffers gave a kept buffer
};

bool SK_FAR_FrameProbe_Recording (void);
bool SK_FAR_FrameProbe_Hashing   (void); // FAR.Debug frameprobe <n> hash
void SK_FAR_FrameProbe_Call      (const far_probe_call_s& call);
void SK_FAR_Jobs_EndFrame       (void); // jobs.cpp: Keep Worker Threads Awake, FAR.Debug jobprobe
void SK_FAR_EntityProbe_EndFrame (void); // entity_probe.cpp: FAR.Debug entityprobe
void        SK_FAR_RateProbe_EndFrame (void);                   // fps_fixes.cpp: FAR.Debug ratefix
std::string SK_FAR_RateProbe_Command  (const std::string& what); // on|off|reset|report

bool        SK_FAR_EntityPasses_Found   (void); // entity_probe.cpp: the update's entity passes' calls (2021+ code)

// entity_rate.cpp: Far Enemy Updates (FAR.FarEnemyRate; FAR.Debug farrate)
bool        SK_FAR_EntityRate_Found    (void);
bool        SK_FAR_EntityRate_IsBoss   (uint32_t objid);                    // a boss or one of its parts (not the machines of a wave fight)
bool        SK_FAR_EntityRate_PlayerFlies (const uint8_t* player);          // in a flight unit
bool        SK_FAR_EntityRate_Skip     (const uint8_t* obj, uint32_t slot, float& extra); // entity_probe.cpp's stubs: skip this call, or what it makes up for
bool        SK_FAR_EntityRate_Wants    (void);                              // keep the entity passes patched
void        SK_FAR_EntityRate_EndFrame (void);
std::string SK_FAR_EntityRate_Command  (const std::string& a, const std::string& b, const std::string& c);

// culling.cpp
void SK_FAR_InstallManualCulling (const SK_FAR_CodeScan& scan);
void SK_FAR_RecheckCulling (void);

// presets.cpp
bool SK_FAR_DrawPresets (void);
void SK_FAR_SetTooltip   (_In_z_ _Printf_format_string_ const char* fmt, ...); // Wrapped, as ImGui's is not
void SK_FAR_BeginTooltip (void); // The same for one with more than text (BulletText does not wrap)
void SK_FAR_EndTooltip   (void);
bool SK_FAR_SubHeader (const char* label, ImGuiTreeNodeFlags flags = 0);

// game_fixes.cpp
void SK_FAR_ApplySaveOwnerPatch (void);
#if 0 // Count Play Time Past 99 Hours
void SK_FAR_ApplyPlayTimePatch (void);
#endif
void SK_FAR_ApplyTitlePatches (void);
void SK_FAR_FindBossStream (const SK_FAR_CodeScan& scan);
bool SK_FAR_BossStreamFound (void);
void SK_FAR_ApplyBossStreamPatch (void);
void SK_FAR_DefaultKeyboardLayout (const SK_FAR_CodeScan& scan);
void SK_FAR_FindAutoLoad (const SK_FAR_CodeScan& scan);
void SK_FAR_FindDisplayIndex (const SK_FAR_CodeScan& scan);
void SK_FAR_FindDisplayListBuilder (const SK_FAR_CodeScan& scan);
void SK_FAR_KeepGameHDR (const SK_FAR_CodeScan& scan);
void SK_FAR_FindGameHDRSwitch (const SK_FAR_CodeScan& scan);
void SK_FAR_FindOptionsMenu (const SK_FAR_CodeScan& scan);
void SK_FAR_FindSaveOwnerCheck (const SK_FAR_CodeScan& scan);
void SK_FAR_FixSlotPlayTime (const SK_FAR_CodeScan& scan);
#if 0 // Count Play Time Past 99 Hours
void SK_FAR_FindPlayTimeCap (const SK_FAR_CodeScan& scan);
#endif
void SK_FAR_FindTitlePatches (const SK_FAR_CodeScan& scan);
void SK_FAR_TitleChoices_EndFrame (void);
void SK_FAR_FixLeaderboardRange (const SK_FAR_CodeScan& scan);
void SK_FAR_FixRemoteWindowedMode (const SK_FAR_CodeScan& scan);
double SK_FAR_MillisecondsSince (const LARGE_INTEGER& start);
void SK_FAR_PlaceWindowBeforeSwapChain (const SK_FAR_CodeScan& scan);
void SK_FAR_SkipStartupWindow (const SK_FAR_CodeScan& scan);
void SK_FAR_SpaceDisplayName (const SK_FAR_CodeScan& scan);
void SK_FAR_PatchCode (uint8_t* pAddr, const uint8_t* pBytes, size_t len);

// Control panel sections (true when a setting changed)
bool SK_FAR_Shadows_DrawSettings (void); // shadows.cpp
bool SK_FAR_LOD_DrawSettings (void); // culling.cpp
bool SK_FAR_HDR_DrawSettings (void); // hdr.cpp
bool SK_FAR_Startup_DrawSettings (void); // game_fixes.cpp
bool SK_FAR_FrameRate_DrawSettings (void); // game.cpp; under Debug Tools

#endif /* __SK__PlugIn__FAR_Game_H__ */