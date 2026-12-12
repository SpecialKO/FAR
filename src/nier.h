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
#ifndef __SK__PlugIn__NieR_H__
#define __SK__PlugIn__NieR_H__

#include <minwindef.h>

using vec3_t = float [3]; // X,Z,Y


using SK_PlugIn_ControlPanelWidget_pfn = void (__stdcall         *)(void);
using SK_EndFrame_pfn                  = void (STDMETHODCALLTYPE *)(void);
using SK_PluginKeyPress_pfn            = void (CALLBACK          *)( BOOL Control,
                                                                     BOOL Shift,
                                                                     BOOL Alt,
                                                                     BYTE vkCode );


extern LPVOID __SK_base_img_addr;
extern LPVOID __SK_end_img_addr;


extern void*
__stdcall
SK_Scan                  ( const uint8_t* pattern,
                                 size_t   len,
                           const uint8_t* mask );

extern void
STDMETHODCALLTYPE
SK_BeginBufferSwap       (void);

extern BOOL
__stdcall
SK_DrawExternalOSD       ( std::string app_name,
                           std::string text );

extern void
__stdcall
SK_ImGui_DrawEULA_PlugIn (LPVOID reserved);

extern void
__stdcall
SK_SetPluginName         (std::wstring name);

extern bool
__stdcall
SK_FetchVersionInfo (const wchar_t* wszProduct);

extern HRESULT
__stdcall
SK_UpdateSoftware   (const wchar_t* wszProduct);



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


// Keyboard & Mouse input fixes (nier_input.cpp)
void SK_FAR_Input_Init         (void);
bool SK_FAR_Input_ControlPanel (void);
bool SK_FAR_Input_MenuRepeatFixed (void); // Menu key repeat follows the time step
bool SK_FAR_Input_DebugMenuOpen    (void); // The game's debug menu is open
void SK_FAR_Input_DrawCursor       (bool control_panel_open); // Software mouse cursor, every frame
float SK_FAR_HDRGameWhiteNits      (void); // The game's white in nits while it outputs HDR10, else 0 (nier.cpp)
bool SK_FAR_Input_FastLoadScreensAvailable (void);       // Loading screen animations can be sped up
void SK_FAR_Input_SetFastLoadScreens       (bool enable); // ... and are, while loading
void SK_FAR_Input_SetStateTiming           (bool enable); // Player state changes cost 1/60 s above 60 FPS
void SK_FAR_Input_StateTimingTick          (void);        // Once per frame, after the game's update
std::string SK_FAR_Input_StateTimingStatus (void);
void SK_FAR_Input_SetStateTimingSub        (bool enable); // ... also for sub-state changes (test only)        // On/off, changes seen, frames held back
bool        SK_FAR_Input_RateFixesAvailable (void);        // Frame-rate fixes for animations that count frames
void        SK_FAR_Input_SetRateFixes       (bool enable);
std::string SK_FAR_Input_RateFixesSummary   (void);        // One line per fix, + installed / - not found
uint8_t*    SK_FAR_Input_FindPattern        (const char* name, const char* pattern); // Unique match in the exe's code, or nullptr
bool        SK_FAR_Input_OpenDebugMenu      (void);                                  // As the Debug Menu key, at the next input update
bool        SK_FAR_Input_RunOnGameThread    (void (*call)(void));                    // Once, at the next input update (game thread)
bool        SK_FAR_Input_HoldKeys           (const uint32_t* mask);                  // Hold the game's key indexes in mask (192 bits, MSB first as the game's arrays) until changed; nullptr releases
void*       SK_FAR_Input_Player             (void);                                  // The controlled player (position at +50h), nullptr outside its input updates
bool        SK_FAR_Replay_Active            (void);                                  // A test script is replaying recorded input
bool        SK_FAR_Replay_KeyHeld           (int vKey);                              // ... and this virtual key (or mouse button) is held in it
bool        SK_FAR_Input_InjectKey          (int index, int frames);                 // Hold the game's key index for N input updates (pressed on the first)

// Game globals found by the input patches (on their own thread: ready once they are done)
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

// One script event trigger (event_trigger), see nier_input.cpp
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

const SK_FAR_GameGlobals& SK_FAR_Input_GameGlobals    (void);
bool                      SK_FAR_Input_SetSignalSink  (SK_FAR_SignalSink_pfn sink); // false: signal hooks not installed
size_t                    SK_FAR_Input_ScriptTriggers (SK_FAR_ScriptTrigger* out, size_t max);

// Actor tracker, a debugging aid (nier_actors.cpp)
void SK_FAR_Actors_Init         (void);
void SK_FAR_Actors_Tick         (void); // Once per frame
bool SK_FAR_Actors_ControlPanel (void); // "Open Debug Tools"
void SK_FAR_Actors_DrawWindows  (bool control_panel_open); // The debug tools' own windows, every frame
void SK_FAR_Actors_RegisterCommands (void); // FAR.Debug console command

// Manual culling (nier.cpp): the debug tools' Manual Culling window
bool SK_FAR_Culling_Available  (void);
void SK_FAR_Culling_DrawWindow (void);
std::string SK_FAR_Culling_Command (const std::string& what, const std::string& arg1, const std::string& arg2); // FAR.Debug culling

// Debug pause / frame step: called once per frame with the game's time scale; returns true
//   when it changed it (0 while paused, 1 for each stepped frame)
bool SK_FAR_Debug_TimeScale (float& scale);


#endif /* __SK__PlugIn__NieR_H__ */