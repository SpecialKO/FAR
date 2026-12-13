//
// Copyright 2017  Andon  "Kaldaien" Coleman,
//                 Niklas "DrDaxxy"  Kielblock,
//                 Peter  "Durante"  Thoman
//
//        Francesco149, Idk31, Smithfield, and GitHub contributors.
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
bool SK_FAR_Input_ControlPanel (void);
bool SK_FAR_Input_MenuRepeatFixed (void); // Menu key repeat follows the time step
bool SK_FAR_Input_DebugMenuOpen    (void); // The game's debug menu is open
void SK_FAR_Input_DrawCursor       (bool control_panel_open); // Software mouse cursor, every frame
float SK_FAR_HDRGameWhiteNits      (void); // The game's white in nits while it outputs HDR10, else 0 (game.cpp)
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
//   for it and must be called. Without a pool, the work is done before this returns
PTP_WORK    SK_FAR_Pool_Start     (void (*fn)(void), const wchar_t* name, bool wait);
void        SK_FAR_Pool_Wait      (PTP_WORK work);

// FAR's patching on other threads after the init: a save loaded at startup waits for all of it (game.cpp)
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
  uint32_t  kind     = 0;
  bool      done     = false;
  bool      busy     = false; // Handler running (its fiber has not returned)
  uint64_t  fiber    = 0;     // Handler fiber (kept after it returns)
  int       depth    = -1;    // Handler fiber's call depth (-1 = unknown)
  char      name [64] = { };  // Owner script
};

// Called with each frame's signal read list as it rotates out (signal store locked)
using SK_FAR_SignalSink_pfn = void (*)(const uint8_t* list);


// Frame-rate fixes (fps_fixes.cpp)
void        SK_FAR_FPSFixes_Install            (uint8_t* frametime_site, uint8_t* ui_frame_time); // By input.cpp: the camera turn's frame time call, the UI frame time
bool        SK_FAR_FPSFixes_Available          (void);        // Frame-rate fixes for animations that count frames
void        SK_FAR_FPSFixes_Enable             (bool enable);
std::string SK_FAR_FPSFixes_Summary            (void);        // One line per fix, + installed / - not found
void        SK_FAR_FPSFixes_SetStateTiming     (bool enable); // Player state changes cost 1/60 s above 60 FPS
void        SK_FAR_FPSFixes_SetStateTimingSub  (bool enable); // ... also for sub-state changes (test only)
void        SK_FAR_FPSFixes_StateTimingTick    (void);        // Once per frame, after the game's update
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
bool SK_FAR_DebugTools_ControlPanel (void); // "Open Debug Tools"
void SK_FAR_DebugTools_DrawWindows  (bool control_panel_open); // The debug tools' own windows, every frame
void SK_FAR_DebugTools_RegisterCommands (void); // FAR.Debug console command
void SK_FAR_DebugTools_Shutdown         (void); // Unloading: close the debug logs
void SK_FAR_DrawCullingStatus (void); // Manual culling's state, while it is disabled (game.cpp)
bool SK_FAR_ShowAdvancedSettings (void); // The control panel shows every setting (this session only)
bool SK_FAR_AdvancedHeader (const char* label, int flags = 0); // A section shown only then (its own colour)
std::wstring SK_FAR_DebugTools_SaveFolder (void); // The game's save folder, with a trailing backslash

// Manual culling (game.cpp): the debug tools' Manual Culling window
bool SK_FAR_Culling_Available  (void);
void SK_FAR_Culling_DrawWindow (void);
std::string SK_FAR_Culling_Command (const std::string& what, const std::string& arg1, const std::string& arg2); // FAR.Debug culling

// Debug pause / frame step: called once per frame with the game's time scale; returns true
//   when it changed it (0 while paused, 1 for each stepped frame)
bool SK_FAR_DebugTools_TimeScale (float& scale);


#endif /* __SK__PlugIn__FAR_Game_H__ */