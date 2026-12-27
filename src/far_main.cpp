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
// FAR (Fix Automata Rendering): Special K plug-in entry points
//

#include <SpecialK/stdafx.h>
#include <sk_imgui_shim.h>

#include "far_version.h"

void SK_FAR_ScanCache_Save (const wchar_t* when); // scan.cpp

// game.cpp
extern void     SK_FAR_InitPlugin (void);
extern bool     SK_FAR_Reloaded;
extern bool     SK_FAR_LateLoad;
extern bool     SK_FAR_InitLoaderLock; // sk_api.cpp
void            SK_FAR_ReleaseTimeScale (void); // Ends a debug pause before a reload (game_fixes.cpp)
void            SK_FAR_DebugTools_Shutdown (void); // Closes the debug logs (debug_tools.cpp)
void            SK_FAR_SceneRunner_Shutdown   (void); // Gives the pad, the limit and the fixes back (scene_runner.cpp)
void            SK_FAR_MoveTest_Shutdown      (void); // Gives the pad and the limit back (move_test.cpp)
void            SK_FAR_HackPlayer_Shutdown    (void); // ... and this one (hack_player.cpp)
void            SK_FAR_UITrace_Shutdown       (void); // The UI's own draws again (ui_trace.cpp)
void            SK_FAR_EventTimeline_Shutdown (void); // Writes its events to a file, for the next copy of FAR too (event_timeline.cpp)
void            SK_FAR_Movies_Shutdown (void); // Takes FAR's H.264 decoder out of CRI Mana (movies.cpp)
void            SK_FAR_Input_Shutdown   (void); // Lets go of the mouse cursor (input.cpp)
void            SK_FAR_Shadows_Shutdown (void); // The game's code stops calling FAR's (shadows.cpp)
void            SK_FAR_GPUTime_Shutdown (void); // GPU timings put the context's method table back (draw_log.cpp)
void            SK_FAR_HangWatch_Shutdown (void); // its queries and what it holds of the frame (hang_watch.cpp)
void            SK_FAR_FrameProbe_Shutdown (void); // the frame probe's calls go back to the game (frame_probe.cpp)
void            SK_FAR_Jobs_Shutdown (void); // the game's job functions go back to the game's (jobs.cpp)
void            SK_FAR_EntityProbe_Shutdown (void); // the entity passes' calls go back to the game (entity_probe.cpp)
void            SK_FAR_RateProbe_Shutdown (void);   // FAR.Debug ratefix stops counting (fps_fixes.cpp)
void            SK_FAR_FPSFixes_StateTimingShutdown (void); // the player gets their speed back (fps_fixes.cpp)
void            SK_FAR_EntityRate_Shutdown  (void); // the timer update's end back to the game's (entity_rate.cpp)
void            SK_FAR_RepeatUploads_Shutdown (void); // the upload check lets go of its buffers (repeat_uploads.cpp)
void            SK_FAR_BufferReuse_Shutdown (void); // Reuse Identical Buffers lets go of its buffers (buffer_reuse.cpp)
void            SK_FAR_AreaLoading_Shutdown (void); // the area layouts' times back to the game's (area_loading.cpp)
void            SK_FAR_DetailedAreas_Shutdown (void); // the cells further away wait for the next copy of FAR (detailed_areas.cpp)
void            SK_FAR_Rays_Shutdown        (void); // the rays' box test back to the game's (collision_rays.cpp)
void            SK_FAR_Scripts_Shutdown     (void); // the scripts' lookup back to the game's (script_lookup.cpp)
void            SK_FAR_SmallJobs_Shutdown   (void); // the entity levels' jobs back to the game's (small_jobs.cpp)
void            SK_FAR_SunShadows_Shutdown  (void); // the sun shadows' queue back to the game's (shadow_culling.cpp)
void            SK_FAR_SteamCalls_Shutdown (void); // the game asks Steam itself again, FAR's thread stops (steam_calls.cpp)
void            SK_FAR_PodSpeaker_Shutdown (void); // the controller's speaker put back, FAR's thread stops (pod_speaker.cpp)
void            SK_FAR_ButtonIcons_Shutdown (bool exit); // the icons' textures wait for the next copy of FAR (button_icons.cpp)
void            SK_FAR_MemoryPools_Shutdown (void); // the game's memory pools whole again (memory_pools.cpp)
void            SK_FAR_DisplayList_Shutdown (void); // display changes no longer watched (game_fixes.cpp)
extern HRESULT STDMETHODCALLTYPE
                SK_FAR_PresentFirstFrame (IUnknown* pSwapChain, UINT SyncInterval, UINT Flags);
extern iSK_INI* far_prefs;
extern wchar_t  far_prefs_file [MAX_PATH + 2];

namespace
{
  bool init (uint32_t flags)
  {
    SK_PlugIn_OpenLog ((flags & SK_PLUGIN_INIT_RELOAD) != 0);

    uint32_t missing = 0;
    const bool imgui_ok =
      SK_ImGuiShim_Init (SK_PlugIn_API, &missing);

    dll_log->Log ( L"[ FAR ] " FAR_VERSION_STR L" loading (flags %u), ImGui %ws (%u function(s) missing)",
                     flags, imgui_ok ? L"ready" : L"off", missing );

    SK_FAR_Reloaded = (flags & SK_PLUGIN_INIT_RELOAD) != 0;
    SK_FAR_LateLoad = (flags & 0x4)                   != 0; // SK_PLUGIN_INIT_LATE

    // Loaded as Special K's DLL starts, under the loader lock (SK_PLUGIN_INIT_LOADER_LOCK, 0x8,
    //   newer than this SDK): until the init returns, no thread starts, so none is waited for
    SK_FAR_InitLoaderLock = (flags & 0x8) != 0;

    SK_FAR_InitPlugin ();

    SK_FAR_InitLoaderLock = false;

    // Special K's first-frame callback came before this copy (a reload, or installed
    //   while the game runs: SK_PLUGIN_INIT_LATE, 0x4, newer than this SDK): what it does, now
    if (SK_FAR_Reloaded || (flags & 0x4) != 0)
      SK_FAR_PresentFirstFrame (nullptr, 0, 0);

    return true;
  }

  void shutdown (SK_UnloadReason reason)
  {
    if (far_prefs != nullptr)
      far_prefs->write (far_prefs_file);

    // Patterns looked for since the last write (the control panel's tools, for one)
    SK_FAR_ScanCache_Save (L"exit");

    SK_FAR_SceneRunner_Shutdown ();
    SK_FAR_MoveTest_Shutdown ();
    SK_FAR_HackPlayer_Shutdown ();
    SK_FAR_UITrace_Shutdown ();
    SK_FAR_EventTimeline_Shutdown ();
    SK_FAR_DebugTools_Shutdown ();
    SK_FAR_GPUTime_Shutdown    ();
    SK_FAR_HangWatch_Shutdown  ();
    SK_FAR_FrameProbe_Shutdown ();
    SK_FAR_Jobs_Shutdown ();
    SK_FAR_EntityRate_Shutdown ();
    SK_FAR_EntityProbe_Shutdown ();
    SK_FAR_RateProbe_Shutdown ();
    SK_FAR_FPSFixes_StateTimingShutdown ();
    SK_FAR_RepeatUploads_Shutdown ();
    SK_FAR_BufferReuse_Shutdown ();
    SK_FAR_AreaLoading_Shutdown ();
    SK_FAR_DetailedAreas_Shutdown ();
    SK_FAR_Rays_Shutdown ();
    SK_FAR_Scripts_Shutdown ();
    SK_FAR_SmallJobs_Shutdown ();
    SK_FAR_SunShadows_Shutdown ();
    SK_FAR_SteamCalls_Shutdown ();
    SK_FAR_PodSpeaker_Shutdown ();
    SK_FAR_ButtonIcons_Shutdown (reason == SK_UNLOAD_EXIT);
    SK_FAR_MemoryPools_Shutdown ();
    SK_FAR_DisplayList_Shutdown ();
    SK_FAR_Input_Shutdown ();

    // The game's code goes back for the next copy of FAR (a reload); at exit there is no next copy
    if (reason != SK_UNLOAD_EXIT)
    {
      SK_FAR_ReleaseTimeScale ();
      SK_FAR_Movies_Shutdown  ();
      SK_FAR_Shadows_Shutdown ();
    }

    const size_t reverted =
      reason != SK_UNLOAD_EXIT ? SK_PlugIn_RevertCodePatches () : 0;

    dll_log->Log (L"[ FAR ] Shutdown (reason %d), %zu code patch(es) reverted", reason, reverted);

    // The next copy (a reload) goes on in the same file
    SK_PlugIn_CloseLog ();
  }
}

extern "C"
{
  __declspec (dllexport) BOOL SK_PLUGIN_CALL
  SKPlugIn_InitEx (HMODULE, const SK_PlugInAPI* api, uint32_t flags)
  {
    if (api == nullptr || api->major != SK_PLUGIN_API_MAJOR)
      return FALSE;

    SK_PlugIn_API = api;

    return init (flags) ? TRUE : FALSE;
  }

  __declspec (dllexport) BOOL SK_PLUGIN_CALL
  SKPlugIn_ShutdownEx (SK_UnloadReason reason)
  {
    if (SK_PlugIn_API != nullptr)
      shutdown (reason);

    return TRUE;
  }

  // Older Special K: no API table passed in, so ask for it
  __declspec (dllexport) BOOL WINAPI
  SKPlugIn_Init (HMODULE hSpecialK)
  {
    auto SKX_GetPlugInAPI =
      reinterpret_cast <SKX_GetPlugInAPI_pfn> (GetProcAddress (hSpecialK, "SKX_GetPlugInAPI"));

    if (SKX_GetPlugInAPI == nullptr)
      return FALSE; // Too old for FAR

    return SKPlugIn_InitEx (hSpecialK, SKX_GetPlugInAPI (SK_PLUGIN_API_MAJOR, SK_PLUGIN_API_MINOR), SK_PLUGIN_INIT_BOOT);
  }

  __declspec (dllexport) BOOL WINAPI
  SKPlugIn_Shutdown (LPVOID)
  {
    return SKPlugIn_ShutdownEx (SK_UNLOAD_EXIT);
  }
}

BOOL
APIENTRY
DllMain (HMODULE hModule, DWORD dwReason, LPVOID)
{
  if (dwReason == DLL_PROCESS_ATTACH)
  {
    SK_PlugIn_Self = hModule;
    DisableThreadLibraryCalls (hModule);
  }

  return TRUE;
}
