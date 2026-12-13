// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++, C#, and Java: https://pvs-studio.com
//
// Copyright 2017-2023  Andon  "Kaldaien" Coleman,
//                      Niklas "DrDaxxy"  Kielblock,
//                      Peter  "Durante"  Thoman
//
//        Francesco149, Idk31, Smithfield, emoose,
//          Lilium and GitHub contributors.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to
// deal in the Software without restriction, including without limitation the
// rights to use, copy, modify, merge, publish, distribute, sub license, and/or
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

#include <SpecialK/stdafx.h>


#include "game.h"



#include "far_version.h"

// Block until update finishes, otherwise the update dialog
//   will be dismissed as the game crashes when it tries to
//     draw the first frame.
volatile LONG   __FAR_init        = FALSE;
         float  __FAR_MINIMUM_EXT = 0.0F;
         bool   __FAR_Freelook    = false;
         bool   __FAR_FastLoads   = false;
         bool   __FAR_CapMenus    = false; // Cap menus to 60 FPS even when their key repeat is fixed
         bool   __FAR_FastScreens = true;  // Loading screens play their animations faster (2021+ code)
         bool   __FAR_StateTiming = true;  // Player state changes cost 1/60 s above 60 FPS
         bool   __FAR_FixRates    = true;  // Frame-counted animations follow the frame time (2021+ code)
         bool   __FAR_ForeignSaves = true; // Load save games written by other users (other accounts, or Steam <-> Microsoft Store)
         bool   __FAR_SkipLogos    = true; // Skip the startup logo movies
         bool   __FAR_NoIdleMovie  = false; // The title screen does not play the intro movie when idle
         bool   __FAR_AutoLoad     = false; // At startup, load the save slot written last instead of waiting at the title screen


#define WORKING_FPS_UNCAP
#define WORKING_CAMERA_CONTROLS
#define WORKING_GAMESTATES
#define WORKING_FPS_SLEEP_FIX


#define mbegin(addr, len)   \
  VirtualProtect (          \
    addr,                   \
    len,                    \
    PAGE_EXECUTE_READWRITE, \
    &old_protect_mask       \
);

#define mend(addr, len)  \
  VirtualProtect (       \
    addr,                \
    len,                 \
    old_protect_mask,    \
    &old_protect_mask    \
);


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
  BYTE*  pShadowFarSplit = nullptr;// 2021+ code only: movss xmm1,[rcx+18h] that loads how far
                                   //   the last sun shadow cascade reaches, then the two stores
                                   //     of the 3rd and 4th cascades' far distances
  int    shadow_far_stage = 0;     // 0: game's code, 1: skipped while FAR writes its jump, 2: FAR's
  BYTE*  pShadowNoCast  = nullptr; // 2021+ code only: cmp [rsi+80h],0 | jne that keeps objects whose
                                   //   material says so out of the sun shadow cascades
  int    shadow_nocast_stage = 0;  // 0: game's code, 1: check skipped while FAR writes its jump, 2: FAR's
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
} static game_state;


SK_LazyGlobal <sk::ParameterFactory>
                      far_factory;
iSK_INI*              far_prefs                     = nullptr;
wchar_t               far_prefs_file [MAX_PATH + 2] = {     };
sk::ParameterInt*     far_gi_workgroups             = nullptr;
sk::ParameterFloat*   far_gi_min_light_extent       = nullptr;
sk::ParameterInt*     far_bloom_width               = nullptr;
sk::ParameterBool*    far_bloom_disable             = nullptr;
sk::ParameterBool*    far_fix_motion_blur           = nullptr;
sk::ParameterInt*     far_bloom_skip                = nullptr;
sk::ParameterInt*     far_ao_width                  = nullptr;
sk::ParameterInt*     far_ao_height                 = nullptr;
sk::ParameterBool*    far_ao_disable                = nullptr;
//sk::ParameterBool*    far_limiter_busy              = nullptr;
sk::ParameterBool*    far_uncap_fps                 = nullptr;
sk::ParameterBool*    far_fastload                  = nullptr;
sk::ParameterBool*    far_cap_menus                 = nullptr;
sk::ParameterBool*    far_fast_screens              = nullptr;
sk::ParameterBool*    far_state_timing              = nullptr;
sk::ParameterBool*    far_fix_rates                 = nullptr;
sk::ParameterBool*    far_foreign_saves             = nullptr;
sk::ParameterBool*    far_skip_logos                = nullptr;
sk::ParameterBool*    far_no_idle_movie             = nullptr;
sk::ParameterBool*    far_auto_load                 = nullptr;
sk::ParameterBool*    far_rtss_warned               = nullptr;
sk::ParameterBool*    far_osd_disclaimer            = nullptr;
sk::ParameterBool*    far_accepted_license          = nullptr;
sk::ParameterStringW* far_hudless_binding           = nullptr;
sk::ParameterStringW* far_center_lock               = nullptr;
sk::ParameterStringW* far_focus_lock                = nullptr;
sk::ParameterStringW* far_free_look                 = nullptr;
sk::ParameterBool*    far_ui_smooth_grid            = nullptr;

// The faint grid drawn over menus and loading screens is authored for 1600x900
//   and drawn with a point sampler; at other resolutions its lines alternate
//     between thinner and thicker. Drawing it with a linear sampler instead
//       evens the lines out.
bool                  __FAR_SmoothUIGrid            = true;

sk::ParameterBool*    far_ao_fullres                = nullptr;

// Newer releases compute SAO at half resolution into R8_UNORM targets, which
//   makes the AO shimmer on fine detail; FAR can redo it at full resolution.
bool                  __FAR_FullResAO               = true;

sk::ParameterInt*     far_shadow_scale              = nullptr;

// Newer releases render sun shadows into a 2048x2048 atlas of four 1024x1024 cascades;
//   FAR can create it 2x or 4x larger (needs a restart, it is created at startup).
int                   __FAR_ShadowScale             = 1;

// Private data of the enlarged shadow targets: their scale (UINT)
static const GUID SKID_FAR_ShadowScale =
  { 0x6f2b4c1e, 0x93a7, 0x4d55, { 0xb8, 0x21, 0x4e, 0x0c, 0x7a, 0x93, 0x5d, 0x16 } };

static volatile LONG  __FAR_ShadowTargets           = 0;

// Scale the shadow targets were actually created with (1 until one is)
static UINT           __FAR_ShadowScaleUsed         = 1;

// Frames this copy of FAR has seen end (a reloaded copy looks for the shadow targets
//   an earlier copy enlarged during its first few)
static volatile LONG  __FAR_FramesEnded             = 0;

sk::ParameterBool*    far_shadow_sharpen            = nullptr;

// The game blurs its shadows by a radius in texels of a 2048x2048 atlas, so a larger
//   atlas alone gives smoother but just as soft shadows; FAR can shrink the radius with it.
bool                  __FAR_ShadowSharpen           = true;

sk::ParameterBool*    far_shadow_fit                = nullptr;

// Each sun shadow cascade is a square as wide as the distance from a far corner of its slice
//   of the view to the opposite near corner; the far plane's own diagonal is longer, so the
//     sides of the view fall outside it, and shadows there end along its edge. FAR measures
//       the far plane's diagonal instead.
bool                  __FAR_ShadowFit               = true;

sk::ParameterInt*     far_shadow_dist               = nullptr;

// The last sun shadow cascade ends a set distance ahead of the camera (160 m in most of the
//   city), so the shadows of distant buildings come and go as the camera turns; FAR can
//     make it reach further (percent), without changing the nearer cascades.
int                   __FAR_ShadowDistance          = 250;

// Read by FAR's copy of the game's code that sets the cascades' distances (see
//   SK_FAR_InstallShadowDistance); the game's code stores where its shadow settings are.
struct far_shadow_splits_s {
  float          first     = 0.5f; // The first three cascades' far distances, times the 2nd's
  float          second    = 1.0f; //   in the game's settings
  float          third     = 0.0f; //   (the 3rd is never closer than the game's)
  float          last      = 1.0f; // The last cascade's, times the game's
  volatile BYTE* pSettings = nullptr;
} static __FAR_ShadowSplits;

static float          __FAR_ShadowDistanceScale     = 1.0f;

sk::ParameterInt*     far_shadow_casters            = nullptr;

// The game keeps objects out of the sun shadows when their material says so. In the city that
//   includes much of the map geometry, among it the low-detail buildings shown outside the 7
//     hexagonal map cells (173 m apart) loaded in full detail around the camera, so shadows of
//       distant buildings appear and disappear as those cells swap.
//       0: the game's choice, 1: map geometry (MapInstance models) casts anyway, 2: everything does.
//         Read by FAR's copy of the game's check.
int                   __FAR_ShadowCasters           = 1;

sk::ParameterInt*     far_hdr_peak                  = nullptr;

// The High Dynamic Range checkbox, until the game next starts: -1 none, 0 hide HDR, 1 show it.
//   The game asks about HDR as it starts and again whenever it recreates its swap chain (applying
//     graphics options does), and it cannot switch between SDR and HDR10 output while it runs:
//       Special K's setting changes only as FAR loads at the next start.
sk::ParameterInt*     far_hdr_pending               = nullptr;
static int            __FAR_HDRPending              = -1;

// 2021+ code, in HDR: the game tone maps and colour grades into 0-1 (SDR) and its HDR10 output
//   puts 1.0 at 200 nits, so highlights end there. FAR lets them reach this many nits instead.
//     0 (or up to 200, its white): the game's own output.
//    -1: the display's peak, as Special K knows it (its HDR calibration, or else the display's own).
int                   __FAR_HDRPeak                 = -1;

sk::ParameterInt*     far_lod_dist                  = nullptr;

// 2021+ code: the game picks each object's level of detail from its size on screen (bounding
//   sphere radius / distance to the camera), so turning the camera, which moves it around the
//     player, swaps nearby buildings between their detailed and simple models. FAR multiplies
//       that size by this percent, so the detailed models are kept that much further away.
int                   __FAR_LODDistance             = 200;

// Read by FAR's copy of the game's code; on a page of its own that FAR can write
static volatile float* __FAR_LODDistanceScale       = nullptr;

sk::ParameterBool*    far_manual_culling            = nullptr;

// 2021+ code: the game hides map models by hand-made lists while the camera is in trigger
//   volumes (manual culling), which shows as pop-in. Off: only simple (low/LOD/far) models
//     stay hidden, plus the models of LodMod.ini's [SoftFilteredModels] and [HardFilteredModels].
bool                  __FAR_DisableManualCulling    = false;

sk::ParameterBool*    far_msaa_shadows              = nullptr;

// With MSAA, the game computes its sun shadows once per pixel, which leaves bright
//   and dark dots along the edges of objects; FAR can compute them per sample.
bool                  __FAR_MSAAShadows             = true;

sk::ParameterBool*    far_water_fix                 = nullptr;

// The water's refraction splits colour, which turns see-through objects in or behind it
//   (the fishing chair) into pink, red and blue speckles; FAR draws it with a fixed copy.
bool                  __FAR_WaterFix                = true;

sk::ParameterInt*     far_shaft_steps               = nullptr;

// The sun shafts are ray marched through the shadow cascades in only 4 to 12 steps
//   each, which leaves them blocky; FAR can multiply the steps (1, 2, 4 or 8).
int                   __FAR_ShaftSteps              = 4;


static D3D11Dev_CreateBuffer_pfn             _D3D11Dev_CreateBuffer_Original              = nullptr;
static D3D11Dev_CreateShaderResourceView_pfn _D3D11Dev_CreateShaderResourceView_Original  = nullptr;
static D3D11Dev_CreateTexture2D_pfn          _D3D11Dev_CreateTexture2D_Original           = nullptr;
static D3D11_DrawIndexed_pfn                 _D3D11_DrawIndexed_Original                  = nullptr;
static D3D11_Draw_pfn                        _D3D11_Draw_Original                         = nullptr;


struct
{
  bool        enqueue = false; // Trigger a Steam screenshot
  int         clear   = 4;     // Reset enqueue after 3 frames
  float       opacity = 1.0F;  // Original HUD opacity

  SK_Keybind  keybind = {
    "HUD Free Screenshot", L"Num -",
     false, false, false, VK_OEM_MINUS
  };
} static __FAR_HUDLESS;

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
} static far_cam;

// The two 2017 Steam builds keep the same things at different addresses: the original release
//   (March 2017) and the update that added the DLC (April 2017). The March ones were checked
//     against that exe: each is used by its code, and none of the April ones is.
void
far_game_state_s::initFor2017 (bool march_release)
{
  b2017           = true;
  b2021           = false;
  __FAR_FastLoads = false;

  // Game state addresses courtesy of Francesco149
  pMenu        = reinterpret_cast <DWORD *> (march_release ? 0x1418F39C4 : 0x14190D494);
  pLoading     = reinterpret_cast <DWORD *> (march_release ? 0x141975520 : 0x14198F0A0);
  pHacking     = reinterpret_cast <DWORD *> (march_release ? 0x1410E0AB4 : 0x1410FA090);
  pShortcuts   = reinterpret_cast <DWORD *> (march_release ? 0x1413FC35C : 0x141415AC4);

  pHUDOpacity  = reinterpret_cast <float *> (march_release ? 0x14196C63C : 0x1419861BC);

  // Camera addresses courtesy of Idk31 and Smithfield
  //  Ptr at  { F3 44 0F 11 88 74 02 00 00 89 88 84 02 00 00 }  +  4
  far_cam.pCamera = reinterpret_cast <vec3_t *> (march_release ? 0x1415EB950 : 0x141605400);
  far_cam.pLook   = reinterpret_cast <vec3_t *> (march_release ? 0x1415EB960 : 0x141605410);
  far_cam.pRoll   = reinterpret_cast <float  *> (march_release ? 0x1415EB990 : 0x141415B90);
}

// (Presumable) Size of compute shader workgroup
UINT   __FAR_GlobalIllumWorkGroupSize =   128;
bool   __FAR_GlobalIllumCompatMode    =  true;

struct {
  int  width   =    -1; // Set at startup from user prefs, never changed
  int  skip    =     0;

  bool disable = false;
  bool active  = false;
} far_bloom;

struct {
  int  width           =    -1; // Set at startup from user prefs, never changed
  int  height          =    -1; // Set at startup from user prefs, never changed

  bool active          = false;

  bool disable         = false;
  bool fix_motion_blur = true;
} far_ao;

bool                      SK_FAR_PlugInCfg         (void);

HRESULT
WINAPI
SK_FAR_CreateBuffer (
  _In_           ID3D11Device            *This,
  _In_     const D3D11_BUFFER_DESC       *pDesc,
  _In_opt_ const D3D11_SUBRESOURCE_DATA  *pInitialData,
  _Out_opt_      ID3D11Buffer           **ppBuffer )
{
  D3D11_SUBRESOURCE_DATA new_data =
    ( (pInitialData != nullptr)  ?  (*pInitialData)  :
                                      D3D11_SUBRESOURCE_DATA { } );

  D3D11_BUFFER_DESC      new_desc =
    ( (pDesc        != nullptr)  ?  (*pDesc)         :
                                      D3D11_BUFFER_DESC      { } );


  struct far_light_volume_s {
    float world_pos    [ 4];
    float world_to_vol [16];
    float half_extents [ 4];
  } static new_lights  [128] = { };

  // Global Illumination (DrDaxxy)
  if ( pDesc != nullptr && pDesc->StructureByteStride == sizeof (far_light_volume_s)       &&
                           pDesc->ByteWidth           == sizeof (far_light_volume_s) * 128 &&
                           (pDesc->BindFlags           & D3D11_BIND_SHADER_RESOURCE) ==
                                                         D3D11_BIND_SHADER_RESOURCE )
  {
    new_desc.ByteWidth =
      sizeof (far_light_volume_s) * std::max (1U, __FAR_GlobalIllumWorkGroupSize);

    // New Stuff for 0.6.0
    // -------------------
    //
    //  >> Project small lights to infinity and leave large lights lit <<
    //
    if (pInitialData != nullptr && pInitialData->pSysMem != nullptr)
    {
      auto* lights =
        static_const_cast <far_light_volume_s *, void *> (pInitialData->pSysMem);

      ZeroMemory ( new_lights, pDesc->ByteWidth );

      if (__FAR_GlobalIllumWorkGroupSize != 0)
      {
        CopyMemory ( new_lights,
                         lights,
             sizeof (far_light_volume_s) * __FAR_GlobalIllumWorkGroupSize );

        if (far_cam.pCamera != nullptr)
        {
          // This code is bloody ugly, but it works ;)
          for (UINT i = 0; i < std::min (__FAR_GlobalIllumWorkGroupSize, 128U); i++)
          {
            float light_pos [4] = { lights [i].world_pos [0], lights [i].world_pos [1],
                                    lights [i].world_pos [2], lights [i].world_pos [3] };

            glm::vec4   cam_pos_world ( light_pos [0] - (reinterpret_cast <float *> (far_cam.pCamera)) [0],
                                        light_pos [1] - (reinterpret_cast <float *> (far_cam.pCamera)) [1],
                                        light_pos [2] - (reinterpret_cast <float *> (far_cam.pCamera)) [2],
                                                     1.0f );

            glm::mat4x4 world_mat ( lights [i].world_to_vol [ 0], lights [i].world_to_vol [ 1], lights [i].world_to_vol [ 2], lights [i].world_to_vol [ 3],
                                    lights [i].world_to_vol [ 4], lights [i].world_to_vol [ 5], lights [i].world_to_vol [ 6], lights [i].world_to_vol [ 7],
                                    lights [i].world_to_vol [ 8], lights [i].world_to_vol [ 9], lights [i].world_to_vol [10], lights [i].world_to_vol [11],
                                    lights [i].world_to_vol [12], lights [i].world_to_vol [13], lights [i].world_to_vol [14], lights [i].world_to_vol [15] );

            glm::vec4   test = world_mat * cam_pos_world;

            if ( ( fabs (lights [i].half_extents [0]) <= fabs (test.x) * __FAR_MINIMUM_EXT ||
                   fabs (lights [i].half_extents [1]) <= fabs (test.y) * __FAR_MINIMUM_EXT ||
                   fabs (lights [i].half_extents [2]) <= fabs (test.z) * __FAR_MINIMUM_EXT )  /* && ( fabs (lights [i].half_extents [0]) > 0.0001f ||
                                                                                                      fabs (lights [i].half_extents [1]) > 0.0001f ||
                                                                                                      fabs (lights [i].half_extents [2]) > 0.0001f ) */ )
            {
              // Degenerate light volume
              new_lights [i].half_extents [0] = 0.0F;
              new_lights [i].half_extents [1] = 0.0F;
              new_lights [i].half_extents [2] = 0.0F;

              // Project to infinity (but not beyond, because that makes no sense)
              new_lights [i].world_pos [0] = 0.0F; new_lights [i].world_pos [1] = 0.0F;
              new_lights [i].world_pos [2] = 0.0F; new_lights [i].world_pos [3] = 0.0F;
            }
          }
        }
      }

      new_data.pSysMem = static_cast <void *> (new_lights);

      pInitialData = &new_data;
    }

    pDesc = &new_desc;
  }

  return
    _D3D11Dev_CreateBuffer_Original (This, pDesc, pInitialData, ppBuffer);
}

HRESULT
WINAPI
SK_FAR_CreateShaderResourceView (
  _In_           ID3D11Device                     *This,
  _In_           ID3D11Resource                   *pResource,
  _In_opt_ const D3D11_SHADER_RESOURCE_VIEW_DESC  *pDesc,
  _Out_opt_      ID3D11ShaderResourceView        **ppSRView )
{
  D3D11_SHADER_RESOURCE_VIEW_DESC new_desc =
    ( pDesc != nullptr ?
                *pDesc : D3D11_SHADER_RESOURCE_VIEW_DESC { } );

  // Global Illumination (DrDaxxy)
  if ( pDesc != nullptr && pDesc->ViewDimension        == D3D_SRV_DIMENSION_BUFFEREX &&
                           pDesc->BufferEx.NumElements == 128 )
  {
    if (! __FAR_GlobalIllumCompatMode)
      return _D3D11Dev_CreateShaderResourceView_Original (This, pResource, pDesc, ppSRView);

    SK_ComPtr <ID3D11Buffer> pBuf;

    if ( SUCCEEDED (
           pResource->QueryInterface <ID3D11Buffer> (&pBuf)
         )
       )
    {
      D3D11_BUFFER_DESC buf_desc;

      pBuf->GetDesc (&buf_desc);

      if (buf_desc.ByteWidth    == 96 * std::max (1U, __FAR_GlobalIllumWorkGroupSize))
        new_desc.BufferEx.NumElements = std::max (1U, __FAR_GlobalIllumWorkGroupSize);

      pDesc = &new_desc;
    }
  }

  HRESULT hr =
    _D3D11Dev_CreateShaderResourceView_Original (This, pResource, pDesc, ppSRView);

  return hr;
}


enum class SK_FAR_WaitBehavior
{
  Sleep = 0x1,
  Busy  = 0x2
};

SK_FAR_WaitBehavior wait_behavior (SK_FAR_WaitBehavior::Sleep);

void
SK_FAR_SetFramerateCap (bool enable)
{
  if (enable)
  {
    game_state.enforce_cap =  false;
    far_uncap_fps->set_value (true);
  } else {
    far_uncap_fps->set_value (false);
    game_state.enforce_cap =  true;
  }
}

// Altimor's FPS cap removal
//
uint8_t* psleep     = reinterpret_cast <uint8_t *> (0x14092E887); // Original pre-patch
uint8_t* pspinlock  = reinterpret_cast <uint8_t *> (0x14092E8CF); // +0x48
uint8_t* pmin_tstep = reinterpret_cast <uint8_t *> (0x140805DEC); // Original pre-patch
uint8_t* pmax_tstep = reinterpret_cast <uint8_t *> (0x140805E18); // +0x2c

bool
SK_FAR_SetLimiterWait (SK_FAR_WaitBehavior behavior)
{
                                          // Bytecode                         //  Offset
  static uint8_t sleep_wait_steam     [] = { 0x7e, 0x08, 0x8b, 0xca, 0xff, 0x15, { 0x48 } };
  static uint8_t sleep_wait_steam2021 [] = { 0x85, 0xc9, 0x7e, 0x06, 0xff, 0x15, { 0x4A } };
  static uint8_t busy_wait            [] = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90        };

  static bool init = false;

  // Square-Enix rarely patches the games they publish, so just search for this pattern and
  //   don't bother to adjust memory addresses... if it's not found using the hard-coded address,
  //     bail-out.
  if (! init)
  {
    init = true;

    uint8_t *pSleepPattern =
      game_state.is2017 () ? sleep_wait_steam : sleep_wait_steam2021;

    psleep =
      pSleepPattern == nullptr ?
                       nullptr :
      static_cast <uint8_t *> (SK_ScanAligned ( pSleepPattern, 6, nullptr, 1 ));

    if ( psleep == nullptr )
    {
      dll_log->Log (L"[ FARLimit ]  Could not locate Framerate Limiter Sleep Addr.");

      pspinlock  = nullptr;
      pmin_tstep = nullptr;
      pmax_tstep = nullptr;
    }

    else
    {
      ptrdiff_t spinlock_offset =
          pSleepPattern [6];

      psleep += 4;

      dll_log->Log (L"[ FARLimit ]  Scanned Framerate Limiter Sleep Addr.: 0x%p", psleep);

      // Backup the original instructions
      memcpy (pSleepPattern, psleep, 6);

      // Relative adddress of spinlock
      pspinlock = psleep + spinlock_offset;

      if (game_state.is2017 ())
      {
        uint8_t tstep0      [] = { 0x73, 0x1C, 0xC7, 0x05, 0x00, 0x00 };
        uint8_t tstep0_mask [] = { 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00 };

        pmin_tstep = static_cast <uint8_t *> (SK_ScanAligned ( tstep0, sizeof tstep0, tstep0_mask, 1 ));
        pmax_tstep = pmin_tstep + 0x2c;

        if (pmin_tstep != nullptr) // Steam Version
          dll_log->Log (L"[ FARLimit ]  Scanned Framerate Limiter TStepMin Addr.: 0x%p", pmin_tstep);
      }

      else
      {
        pmin_tstep = nullptr;
        pmax_tstep = nullptr;
      }

      //{ 0xF3, 0x0F, 0x11, 0x44, 0x24, 0x20, 0xF3, 0x0F, 0x11, 0x4C, 0x24, 0x24, 0xF3, 0x0F, 0x11, 0x54, 0x24, 0x28, 0xF3, 0x0F, 0x11, 0x5C, 0x24, 0x2C }    (-4) = HUD Opacity
    }
  }

  if (psleep == nullptr)
    return false;

  wait_behavior = behavior;

  DWORD old_protect_mask;

  // Hard coded for now; safe to do this without pausing threads and flushing caches
  //   because the config UI runs from the only thread that the game framerate limits.
  mbegin (psleep, 6);
  switch (behavior)
  {
    case SK_FAR_WaitBehavior::Busy:
      memcpy (psleep, busy_wait,            6); break;
    case SK_FAR_WaitBehavior::Sleep:
      if (game_state.is2017 ()) memcpy (psleep, sleep_wait_steam,     6);
      else                       memcpy (psleep, sleep_wait_steam2021, 6); break;
  }
  mend (psleep, 6);

  return true;
}



// 2021+ code: the last sun shadow cascade reaches as far as the distance at +18h of the
//   shadow settings (+14h for the 2nd, the 1st halfway there, the 3rd halfway between the 2nd
//     and the last). FAR jumps from the game's code to a copy of it that sets all four from
//       factors in __FAR_ShadowSplits, which SK_FAR_SetShadowSplits works out every frame.
//
//  Each cascade covers several times the area of the one before it, so the shadows visibly
//    lose detail along the line where the next one starts (thin tree shadows ending at an
//      angle). The game's steps are uneven (15, 30, 95, 160 m in the city, 15, 30, 165, 300 m
//        in the fields: up to 5.5x), and making only the last cascade reach further would make
//          the last step much larger. So when it does, the 1st stays (it has the characters'
//            shadows) and the others are spaced evenly from it: 15, 48, 151, 480 m in the city
//              at 3x, or 15, 59, 234, 900 m in the fields, each step 3.2-3.9x. At 1x the
//                game's distances are kept.
//
//  A 2-byte jmp over the code goes in first (written atomically), then, a frame later when no
//    thread can still be in the middle of it, the 14-byte jump to the copy, then a nop in place
//      of the 2-byte jmp. Called from SK_FAR_EndFrameEx until it is done (stage 2).

// Every frame: the factors for the copy, from the distances in the game's settings as the copy
//   last saw them (a frame late while they change, which they do over a few frames at most)
static void
SK_FAR_SetShadowSplits (void)
{
  auto& splits = __FAR_ShadowSplits;

  const float scale = __FAR_ShadowDistanceScale;

  float first = 0.5f, second = 1.0f, third = 0.0f;

  volatile BYTE* pSettings = splits.pSettings;

  if (scale > 1.0f && pSettings != nullptr)
  {
    const float game_second = *reinterpret_cast <volatile float *> (pSettings + 0x14);
    const float game_last   = *reinterpret_cast <volatile float *> (pSettings + 0x18);

    // The 1st stays where the game has it (half the 2nd), the others an equal step further
    //   each, but none closer than the game has them
    if (game_second > 0.0f && game_last * scale > game_second)
    {
      const float step = cbrtf (game_last * scale / (0.5f * game_second));

      second = std::max (1.0f, 0.5f * step);
      third  =                 0.5f * step * step;
    }
  }

  splits.first  = first;
  splits.second = second;
  splits.third  = third;
  splits.last   = scale;
}

static void
SK_FAR_InstallShadowDistance (void)
{
  BYTE* pCode = game_state.pShadowFarSplit;

  // movss [3rd's far],xmm0 at +21, movss [4th's far],xmm1 at +29; the code ends at +37
  static constexpr size_t code_len = 37;

  static BYTE* pCopy = nullptr;

  if (game_state.shadow_far_stage == 0)
  {
    auto target = [&](size_t disp_offset, size_t end_offset) -> uint64_t
    {
      int32_t disp = 0;
      memcpy (&disp, pCode + disp_offset, sizeof (disp));

      return reinterpret_cast <uint64_t> (pCode + end_offset + disp);
    };

    // The four distances are consecutive floats; the game stores the 1st and 2nd just before
    const uint64_t pThird  = target (25, 29);
    const uint64_t pFourth = target (33, 37);
    const uint64_t pFirst  = pThird - 8;
    const uint64_t pSecond = pThird - 4;
    const uint64_t pSplits = reinterpret_cast <uint64_t> (&__FAR_ShadowSplits);
    const uint64_t pBack   = reinterpret_cast <uint64_t> (pCode + code_len);

    if (pFourth != pThird + 4)
    {
      game_state.pShadowFarSplit = nullptr;
      return;
    }

    pCopy =
      static_cast <BYTE *> (VirtualAlloc (nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));

    if (pCopy == nullptr)
    {
      game_state.pShadowFarSplit = nullptr;
      return;
    }

    BYTE* p = pCopy;

    auto emit   = [&](std::initializer_list <BYTE> bytes) { for (BYTE b : bytes) *p++ = b; };
    auto emit64 = [&](uint64_t v)                         { memcpy (p, &v, 8); p += 8; };

    // The game's code up to the 3rd cascade's store: rcx = the shadow settings, xmm1 = last
    //   cascade's distance, xmm0 = the game's 3rd, halfway between it and the 2nd's (xmm2)
    memcpy (p, pCode, 21); p += 21;

    // xmm0, xmm1 and xmm2 are all overwritten after the code before being read, and rax is
    emit ({ 0x48, 0xB8 }); emit64 (pSplits);       // mov    rax,&__FAR_ShadowSplits
    emit ({ 0x48, 0x89, 0x48, 0x10 });             // mov    [rax+10h],rcx    (pSettings)
    emit ({ 0xF3, 0x0F, 0x59, 0x48, 0x0C });       // mulss  xmm1,[rax+0Ch]   (last)
    emit ({ 0xF3, 0x0F, 0x59, 0x50, 0x08 });       // mulss  xmm2,[rax+8]     (third)
    emit ({ 0xF3, 0x0F, 0x5F, 0xC2 });             // maxss  xmm0,xmm2
    emit ({ 0xF3, 0x0F, 0x10, 0x51, 0x14 });       // movss  xmm2,[rcx+14h]   (the game's 2nd)
    emit ({ 0xF3, 0x0F, 0x59, 0x50, 0x04 });       // mulss  xmm2,[rax+4]     (second)
    emit ({ 0x48, 0xB8 }); emit64 (pSecond);       // mov    rax,2nd's far
    emit ({ 0xF3, 0x0F, 0x11, 0x10 });             // movss  [rax],xmm2
    emit ({ 0x48, 0xB8 }); emit64 (pSplits);       // mov    rax,&__FAR_ShadowSplits
    emit ({ 0xF3, 0x0F, 0x10, 0x51, 0x14 });       // movss  xmm2,[rcx+14h]
    emit ({ 0xF3, 0x0F, 0x59, 0x10 });             // mulss  xmm2,[rax]       (first)
    emit ({ 0x48, 0xB8 }); emit64 (pFirst);        // mov    rax,1st's far
    emit ({ 0xF3, 0x0F, 0x11, 0x10 });             // movss  [rax],xmm2
    emit ({ 0x48, 0xB8 }); emit64 (pThird);        // mov    rax,3rd's far
    emit ({ 0xF3, 0x0F, 0x11, 0x00 });             // movss  [rax],xmm0
    emit ({ 0x48, 0xB8 }); emit64 (pFourth);       // mov    rax,4th's far
    emit ({ 0xF3, 0x0F, 0x11, 0x08 });             // movss  [rax],xmm1
    emit ({ 0xFF, 0x25, 0, 0, 0, 0 });             // jmp    [back]
    emit64 (pBack);

    DWORD dwOldProt = 0;

    VirtualProtect (pCopy, 4096, PAGE_EXECUTE_READ, &dwOldProt);
    FlushInstructionCache (GetCurrentProcess (), pCopy, 4096);

    if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
    {
      game_state.pShadowFarSplit = nullptr;
      return;
    }

    // jmp +35 (to the end of the code): the distances keep last frame's values meanwhile
    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), static_cast <SHORT> (0x23EB));
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);

    game_state.shadow_far_stage = 1;
  }

  else if (game_state.shadow_far_stage == 1)
  {
    DWORD dwOldProt = 0;

    if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
      return;

    BYTE jump [14] = { 0xFF, 0x25, 0, 0, 0, 0 };
    const uint64_t dest = reinterpret_cast <uint64_t> (pCopy);
    memcpy (jump + 6, &dest, 8);

    memcpy (pCode + 2, jump, sizeof (jump));
    FlushInstructionCache (GetCurrentProcess (), pCode, code_len);

    // 2-byte nop, then the jump
    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), static_cast <SHORT> (0x9066));
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);

    game_state.shadow_far_stage = 2;

    dll_log->Log ( L"[ FARState ]  Sun shadow distance code at %08zX now jumps to %p",
                     reinterpret_cast <uintptr_t> (pCode) - game_state.uiBaseAddr, pCopy );
  }
}

// Memory within reach of a 32-bit relative jump from pNear (+/- 2 GiB)
static BYTE*
SK_FAR_AllocNear (BYTE* pNear, size_t size)
{
  SYSTEM_INFO          si = { };
  GetSystemInfo      (&si);

  const uintptr_t gran = si.dwAllocationGranularity;
  const uintptr_t base = reinterpret_cast <uintptr_t> (pNear) & ~(gran - 1);

  for (uintptr_t dist = gran; dist < 0x7FF00000; dist += gran)
  {
    for (const uintptr_t addr : { dist < base ? base - dist : 0, base + dist })
    {
      if (addr < 0x10000)
        continue;

      void* p =
        VirtualAlloc ( reinterpret_cast <void *> (addr), size,
                         MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE );

      if (p != nullptr)
        return static_cast <BYTE *> (p);
    }
  }

  return nullptr;
}

// 2021+ code: the game skips sun shadow casters whose object has +80h set, which its material
//   decides. FAR jumps from the check to a copy of it that also reads __FAR_ShadowCasters:
//     0: skip them (the game), 1: skip them unless their model is map geometry (MapInstance,
//       type 90001h at [[model+20h]+5B8h], rdi = model), 2: skip none.
//
//  The check is 9 bytes, cmp dword [rsi+80h],0 | jne skip; FAR writes a 2-byte jmp past it first
//    (written atomically, the casters all draw for that frame), then, a frame later when no
//      thread can still be in the middle of it, the rest of a 5-byte jump to the copy and nops,
//        then the jump's first 2 bytes. Called from SK_FAR_EndFrameEx until it is done (stage 2).
static void
SK_FAR_InstallShadowCasters (void)
{
  BYTE* pCode = game_state.pShadowNoCast;

  static constexpr size_t code_len = 9;

  static BYTE* pCopy = nullptr;

  if (game_state.shadow_nocast_stage == 0)
  {
    const uint64_t pCont = reinterpret_cast <uint64_t> (pCode + code_len);
    const uint64_t pSkip = reinterpret_cast <uint64_t> (pCode + code_len) +
                             static_cast <int8_t> (pCode [8]);
    const uint64_t pMode = reinterpret_cast <uint64_t> (&__FAR_ShadowCasters);

    pCopy = SK_FAR_AllocNear (pCode, 4096);

    if (pCopy == nullptr)
    {
      game_state.pShadowNoCast = nullptr;
      return;
    }

    BYTE* p = pCopy;

    auto emit   = [&](std::initializer_list <BYTE> bytes) { for (BYTE b : bytes) *p++ = b; };
    auto emit64 = [&](uint64_t v)                         { memcpy (p, &v, 8); p += 8; };
    auto jcc8   = [&](BYTE op) -> BYTE*                   { *p++ = op; *p++ = 0; return p - 1; };
    auto bind8  = [&](BYTE* rel)                          { *rel = static_cast <BYTE> (p - (rel + 1)); };

    emit ({ 0x83, 0xBE, 0x80, 0x00, 0x00, 0x00, 0x00 });   // cmp  dword [rsi+80h],0
    BYTE* toCont      = jcc8 (0x74);                       // je   cont
    emit ({ 0x50 });                                       // push rax  (holds a result the
                                                           //            game's skip returns)
    emit ({ 0x48, 0xB8 }); emit64 (pMode);                 // mov  rax,&__FAR_ShadowCasters
    emit ({ 0x8B, 0x00 });                                 // mov  eax,[rax]
    emit ({ 0x83, 0xF8, 0x02 });                           // cmp  eax,2
    BYTE* toPopCont   = jcc8 (0x74);                       // je   pop_cont
    emit ({ 0x83, 0xF8, 0x01 });                           // cmp  eax,1
    BYTE* toPopSkip   = jcc8 (0x75);                       // jne  pop_skip
    emit ({ 0x48, 0x8B, 0x47, 0x20 });                     // mov  rax,[rdi+20h]
    emit ({ 0x81, 0xB8, 0xB8, 0x05, 0x00, 0x00,
            0x01, 0x00, 0x09, 0x00 });                     // cmp  dword [rax+5B8h],90001h
    BYTE* toPopSkip2  = jcc8 (0x75);                       // jne  pop_skip
    bind8 (toPopCont);                                     // pop_cont:
    emit ({ 0x58 });                                       // pop  rax
    bind8 (toCont);                                        // cont:
    emit ({ 0xFF, 0x25, 0, 0, 0, 0 }); emit64 (pCont);     // jmp  [past the check]
    bind8 (toPopSkip); bind8 (toPopSkip2);                 // pop_skip:
    emit ({ 0x58 });                                       // pop  rax
    emit ({ 0xFF, 0x25, 0, 0, 0, 0 }); emit64 (pSkip);     // jmp  [the game's skip]

    DWORD dwOldProt = 0;

    VirtualProtect (pCopy, 4096, PAGE_EXECUTE_READ, &dwOldProt);
    FlushInstructionCache (GetCurrentProcess (), pCopy, 4096);

    if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
    {
      game_state.pShadowNoCast = nullptr;
      return;
    }

    // jmp +7 (past the check)
    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), static_cast <SHORT> (0x07EB));
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);

    game_state.shadow_nocast_stage = 1;
  }

  else if (game_state.shadow_nocast_stage == 1)
  {
    DWORD dwOldProt = 0;

    if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
      return;

    // jmp rel32 to the copy, then 4 nops
    const int32_t rel =
      static_cast <int32_t> (reinterpret_cast <intptr_t> (pCopy) -
                             reinterpret_cast <intptr_t> (pCode + 5));

    BYTE jump [code_len] = { 0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90, 0x90 };
    memcpy (jump + 1, &rel, sizeof (rel));

    memcpy (pCode + 2, jump + 2, code_len - 2);
    FlushInstructionCache (GetCurrentProcess (), pCode, code_len);

    SHORT head = 0;
    memcpy (&head, jump, sizeof (head));

    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), head);
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);

    game_state.shadow_nocast_stage = 2;

    dll_log->Log ( L"[ FARState ]  Sun shadow caster check at %08zX now jumps to %p",
                     reinterpret_cast <uintptr_t> (pCode) - game_state.uiBaseAddr, pCopy );
  }
}

// 2021+ code: the game computes an object's size on screen, radius / distance, clamped to
//   [min, 1], and picks the first LOD whose threshold that size reaches. FAR jumps from the
//     9 bytes divss xmm1,xmm0 | maxss xmm1,xmm8 to a copy that multiplies the size by
//       __FAR_LODDistanceScale in between, so each LOD switches that much further away.
//
//  Installed like the shadow caster check: a 2-byte jmp past both instructions first (the size
//    is then the radius, clamped to 1: the most detailed LOD for that frame), then a frame later
//      the rest of a 5-byte jump to the copy and nops, then the jump's first 2 bytes.
static void
SK_FAR_InstallLODDistance (void)
{
  BYTE* pCode = game_state.pLODDistance;

  static constexpr size_t code_len = 9;

  static BYTE* pCopy = nullptr;

  if (game_state.lod_dist_stage == 0)
  {
    // Code on the first page, the multiplier on the second (writable) one
    pCopy = SK_FAR_AllocNear (pCode, 8192);

    if (pCopy == nullptr)
    {
      game_state.pLODDistance = nullptr;
      return;
    }

    __FAR_LODDistanceScale  = reinterpret_cast <volatile float *> (pCopy + 4096);
   *__FAR_LODDistanceScale  = static_cast <float> (__FAR_LODDistance) / 100.0f;

    BYTE* p = pCopy;

    auto emit = [&](std::initializer_list <BYTE> bytes) { for (BYTE b : bytes) *p++ = b; };
    auto rel  = [&](const volatile void* to)            { const int32_t r = static_cast <int32_t> (
                                                            reinterpret_cast <intptr_t> (to) -
                                                            reinterpret_cast <intptr_t> (p + 4));
                                                          memcpy (p, &r, 4); p += 4; };

    emit ({ 0xF3, 0x0F, 0x5E, 0xC8 });                     // divss xmm1,xmm0
    emit ({ 0xF3, 0x0F, 0x59, 0x0D });                     // mulss xmm1,[__FAR_LODDistanceScale]
    rel  (__FAR_LODDistanceScale);
    emit ({ 0xF3, 0x41, 0x0F, 0x5F, 0xC8 });               // maxss xmm1,xmm8
    emit ({ 0xE9 }); rel (pCode + code_len);               // jmp   past them

    DWORD dwOldProt = 0;

    VirtualProtect (pCopy, 4096, PAGE_EXECUTE_READ, &dwOldProt);
    VirtualProtect (pCopy + 4096, 4096, PAGE_READWRITE, &dwOldProt);
    FlushInstructionCache (GetCurrentProcess (), pCopy, 4096);

    if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
    {
      game_state.pLODDistance = nullptr;
      return;
    }

    // jmp +7 (past both)
    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), static_cast <SHORT> (0x07EB));
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);

    game_state.lod_dist_stage = 1;
  }

  else if (game_state.lod_dist_stage == 1)
  {
    DWORD dwOldProt = 0;

    if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
      return;

    // jmp rel32 to the copy, then 4 nops
    const int32_t rel =
      static_cast <int32_t> (reinterpret_cast <intptr_t> (pCopy) -
                             reinterpret_cast <intptr_t> (pCode + 5));

    BYTE jump [code_len] = { 0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90, 0x90 };
    memcpy (jump + 1, &rel, sizeof (rel));

    memcpy (pCode + 2, jump + 2, code_len - 2);
    FlushInstructionCache (GetCurrentProcess (), pCode, code_len);

    SHORT head = 0;
    memcpy (&head, jump, sizeof (head));

    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), head);
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);

    game_state.lod_dist_stage = 2;

    dll_log->Log ( L"[ FARState ]  LOD size on screen at %08zX now jumps to %p",
                     reinterpret_cast <uintptr_t> (pCode) - game_state.uiBaseAddr, pCopy );
  }
}

static void SK_FAR_DrawLogEndFrame (void);

void
STDMETHODCALLTYPE
SK_FAR_EndFrameEx (BOOL bWaitOnFail)
{
  static LONGLONG frames_drawn = 0;

  UNREFERENCED_PARAMETER (bWaitOnFail);

  InterlockedIncrement (&__FAR_FramesEnded);

  SK_FAR_DrawLogEndFrame ();

  SK_FAR_DebugTools_Tick ();

  extern void SK_FAR_Culling_Tick (void);
              SK_FAR_Culling_Tick ();

  extern void SK_FAR_FollowWindowMonitor (void);
              SK_FAR_FollowWindowMonitor ();

  SK_FAR_FPSFixes_StateTimingTick ();

  if (far_osd_disclaimer->get_value ())
    SK_DrawExternalOSD ( "FAR", "  Press Ctrl + Shift + O         to toggle In-Game OSD\n"
                                "  Press Ctrl + Shift + Backspace to access In-Game Config Menu\n"
                                "    ( Select + Start on Gamepads )\n\n"
                                "   * This message will go away the first time you actually read it and successfully toggle the OSD.\n" );
  else if (config.system.log_level == 1)
  {
    std::string validation;

    if (frames_drawn >= 0 && game_state.needFPSCap ())
    {
      validation += "FRAME: ";

      static char szFrameNum [32] = { '\0' };
      snprintf (szFrameNum, 31, "%lli (%c) ", frames_drawn, 'A' +
                        sk::narrow_cast <int>(frames_drawn++ % 26LL) );

      validation += szFrameNum;
    }

    else //if ((! game_state.needFPSCap ()) || frames_drawn < 0)
    {
      // First offense is last offense
      frames_drawn = -1;

      validation += "*** CHEATER ***";
    }

    SK_DrawExternalOSD ( "FAR", validation );
  }

  else if (config.system.log_level > 1)
  {
    std::string state = "";

    if (game_state.needFPSCap ()) {
      state += "< Needs Cap :";

      std::string reasons;

      if (game_state.isLoading  ())   reasons += " loading ";
      if (game_state.isInMenu   ())      reasons += " menu ";
      if (game_state.isHacking  ())   reasons += " hacking ";
      if (game_state.isShorting ()) reasons += " shortcuts ";

      state += reasons;
      state += ">";
    }

    if (game_state.capped)
      state += " { Capped }";
    else
      state += " { Uncapped }";

    SK_DrawExternalOSD ( "FAR", state);

    if (frames_drawn > 0)
      frames_drawn = -1;
  }

  else
  {
    SK_DrawExternalOSD            ( "FAR", "" );

    if (frames_drawn > 0)
      frames_drawn = -1;
  }

  // Prevent patching an altered executable
  if (game_state.patchable)
  {
    if (game_state.needFPSCap () && (! game_state.capped))
    {
      game_state.capFPS ();
      game_state.capped = true;
    }

    if ((! game_state.needFPSCap ()) && game_state.capped)
    {
      game_state.uncapFPS ();
      game_state.capped = false;
    }


    // 2021+ code: let the game's own per-frame step follow the framerate below 1.0. It
    //   moves everything at the right speed, the time scale would slow the player down twice.
    if (game_state.pFrameStepMin != nullptr)
    {
      const bool unclamp =
        far_uncap_fps->get_value ();

      if (unclamp != game_state.step_unclamped)
      {
        DWORD dwOldProt = 0;

        if (VirtualProtect (game_state.pFrameStepMin, 1, PAGE_EXECUTE_READWRITE, &dwOldProt))
        {
          *game_state.pFrameStepMin = unclamp ? 0xEB : 0x73;

          VirtualProtect           (game_state.pFrameStepMin, 1, dwOldProt, &dwOldProt);
          FlushInstructionCache    (GetCurrentProcess (), game_state.pFrameStepMin, 1);

          game_state.step_unclamped = unclamp;
        }
      }

      if (game_state.time_scaled && game_state.pTimeScale != nullptr)
      {
        *game_state.pTimeScale = 1.0f;

        game_state.time_scaled = false;
      }
    }


    // 2021+ code: size each sun shadow cascade by the diagonal of the far plane of its slice
    //   of the view, which is longer than the far-to-near diagonal the game measures.
    if (game_state.pShadowFitDiag != nullptr && __FAR_ShadowFit != game_state.shadow_fit_fixed)
    {
      BYTE* pDisp     = game_state.pShadowFitDiag;
      DWORD dwOldProt = 0;

      if (VirtualProtect (pDisp, 2, PAGE_EXECUTE_READWRITE, &dwOldProt))
      {
        // lea rdx,[rsi+700h] (near corner 2) <-> lea rdx,[rsi+6C0h] (far corner 2); only the
        //   low two bytes of the displacement differ, and both are valid while it runs.
        InterlockedExchange16 ( reinterpret_cast <SHORT *> (pDisp),
                                  static_cast <SHORT> (__FAR_ShadowFit ? 0x06C0 : 0x0700) );
        FlushInstructionCache (GetCurrentProcess (), pDisp, 2);

        VirtualProtect (pDisp, 2, dwOldProt, &dwOldProt);

        game_state.shadow_fit_fixed = __FAR_ShadowFit;
      }
    }

    // 2021+ code: make the last sun shadow cascade reach further than the game's distance.
    __FAR_ShadowDistanceScale =
      static_cast <float> (__FAR_ShadowDistance) / 100.0f;

    SK_FAR_SetShadowSplits ();

    if (game_state.pShadowFarSplit != nullptr && game_state.shadow_far_stage < 2 &&
        __FAR_ShadowDistance != 100)
    {
      SK_FAR_InstallShadowDistance ();
    }

    // 2021+ code: let objects the game keeps out of the sun shadows cast them anyway.
    if (game_state.pShadowNoCast != nullptr && game_state.shadow_nocast_stage < 2 &&
        __FAR_ShadowCasters != 0)
    {
      SK_FAR_InstallShadowCasters ();
    }

    // 2021+ code: keep the detailed models of objects further away.
    if (game_state.pLODDistance != nullptr && game_state.lod_dist_stage < 2 &&
        __FAR_LODDistance != 100)
    {
      SK_FAR_InstallLODDistance ();
    }

    // 2021+ code: divide the shadow blur radius by the size of the enlarged atlas, not by
    //   the 2048 the game keeps for it, so the blur stays as many texels wide as the game's.
    if (game_state.pShadowBlurDiv != nullptr)
    {
      const UINT shift =
        ( __FAR_ShadowSharpen && __FAR_ShadowScaleUsed > 1 ) ?
          ( __FAR_ShadowScaleUsed >= 4 ? 2 : 1 )             : 0;

      if (shift != game_state.shadow_blur_shift)
      {
        BYTE* pCode     = game_state.pShadowBlurDiv;
        DWORD dwOldProt = 0;

        if (VirtualProtect (pCode, 5, PAGE_EXECUTE_READWRITE, &dwOldProt))
        {
          // The game runs this code on another thread, and the five bytes cross a cache line,
          //   so every step leaves valid code: first jmp +3 (straight to cvtsi2ss, eax is already
          //     zero-extended), then the three bytes it skips, then the first two.
          //
          //  Original: 8B C0    mov eax,eax  | 0F 57 C0 xorps xmm0,xmm0
          //  Patched:  C1 E0 0n shl eax,n    | 66 90    nop
          static constexpr BYTE orig [5] = { 0x8B, 0xC0, 0x0F, 0x57, 0xC0 };
                           BYTE code [5] = { 0xC1, 0xE0, static_cast <BYTE> (shift), 0x66, 0x90 };

          const BYTE* pNew = (shift != 0) ? code : orig;

          InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), static_cast <SHORT> (0x03EB));
          FlushInstructionCache (GetCurrentProcess (), pCode, 5);

          memcpy (pCode + 2, pNew + 2, 3);
          FlushInstructionCache (GetCurrentProcess (), pCode, 5);

          SHORT first = 0;
          memcpy (&first, pNew, sizeof (first));

          InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), first);
          FlushInstructionCache (GetCurrentProcess (), pCode, 5);

          VirtualProtect (pCode, 5, dwOldProt, &dwOldProt);

          game_state.shadow_blur_shift = shift;
        }
      }
    }

    else if (game_state.is2021 ())
    {
      if (far_uncap_fps->get_value () && game_state.pTimeScale != nullptr)
      {
        static constexpr auto
          NIER_INTERNAL_FPS = 60;

        static const
          LONGLONG llClockFreq =
                   (SK_PerfFreq / NIER_INTERNAL_FPS);

        const SK_RenderBackend& rb =
          SK_GetCurrentRenderBackend ();

        ULONG64 llDeltaTime =
          rb.frame_delta.getDeltaTime ();

        float scale =
            game_state.isInMenu () && (! game_state.fast_loading) ?
                              1.0f : static_cast <float>
                                       ( static_cast <double> (llDeltaTime) /
                                         static_cast <double> (llClockFreq) );

        // Game has sketchy < 30 FPS compensation, we need to not mess with it.
        if (scale >= 1.075f)
            scale  = 1.0f;

        *game_state.pTimeScale =
              scale;

        game_state.time_scaled = true;
      }

      // The game never resets this by itself, and at 60 FPS the scale
      //   for a higher framerate would leave it in slow-motion.
      else if (game_state.time_scaled)
      {
        *game_state.pTimeScale = 1.0f;

        game_state.time_scaled = false;
      }
    }

    // FAR Debug pause / frame step (debug_tools.cpp): holds game time, or lets one frame through
    if (game_state.pTimeScale != nullptr)
    {
      float scale = *game_state.pTimeScale;

      if (SK_FAR_DebugTools_TimeScale (scale))
      {
        *game_state.pTimeScale = scale;

        game_state.time_scaled = true; // put back to 1.0 once the pause ends
      }
    }


    // Also puts the limiter back if Fast Load Mode was turned off during a load
    if (game_state.useFastLoads () || game_state.fast_loading)
    {
      if (game_state.useFastLoads () && game_state.isFastLoadable ())
      {
        if (! game_state.fast_loading)
        {
          SK_PlugIn_API->limiter_suspend (true);

          game_state.present_rate =
            config.render.framerate.present_interval;
            config.render.framerate.present_interval = 0;

          game_state.fast_loading = true;
        }
      }

      else
      {
        if (game_state.fast_loading)
        {
          SK_PlugIn_API->limiter_suspend (false);

          config.render.framerate.present_interval =
                       game_state.present_rate;

          game_state.fast_loading = false;
        }
      }
    }


    if (__FAR_HUDLESS.enqueue)
    {
      if (__FAR_HUDLESS.clear == 4-1)
      {
        // In all truth, I should capture the screenshot myself, but I don't
        //   want to bother with that right now ;)
        SK_SteamAPI_TakeScreenshot ();
        __FAR_HUDLESS.clear--;
      }

      else if (__FAR_HUDLESS.clear <= 0)
      {
        (*game_state.pHUDOpacity) =
          __FAR_HUDLESS.opacity;

        __FAR_HUDLESS.clear   = 4;
        __FAR_HUDLESS.enqueue = false;
      }

      else
        __FAR_HUDLESS.clear--;
    }
  }

  XINPUT_STATE state = { };

  if (__FAR_Freelook && far_cam.pCamera != nullptr && SK_XInput_PollController (0, &state))
  {
    float LX   = state.Gamepad.sThumbLX;
    float LY   = state.Gamepad.sThumbLY;

    float norm = sqrt (LX*LX + LY*LY);
    float unit = 1.0f;

    if (norm > static_cast <float> (XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE))
    {
      norm = std::min (norm, 32767.0f) - static_cast <float> (XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
      unit =           norm/(32767.0f  - static_cast <float> (XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE));
    }

    else
    {
      norm = 0.0f;
      unit = 0.0f;
    }

    float uLX = (LX / 32767.0f) * unit;
    float uLY = (LY / 32767.0f) * unit;


    float RX   = state.Gamepad.sThumbRX;
    float RY   = state.Gamepad.sThumbRY;

    norm = sqrt (RX*RX + RY*RY);
    unit = 1.0f;

    if (norm > static_cast <float> (XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE))
    {
      norm = std::min (norm, 32767.0f) - static_cast <float> (XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
      unit =           norm/(32767.0f  - static_cast <float> (XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE));
    }

    else
    {
      norm = 0.0f;
      unit = 0.0f;
    }

    float ddX = uLX;
    float ddY = uLY;

    vec3_t pos;     pos     [0] = (*far_cam.pCamera) [0]; pos    [1] = (*far_cam.pCamera) [1]; pos    [2] = (*far_cam.pCamera) [2];
    vec3_t target;  target  [0] = (*far_cam.pLook)   [0]; target [1] = (*far_cam.pLook)   [1]; target [2] = (*far_cam.pLook)   [2];

    vec3_t diff; diff [0] = target [0] - pos [0];
                 diff [1] = target [1] - pos [1];
                 diff [2] = target [2] - pos [2];

    float hypXY = sqrtf (diff [0] * diff [0] + diff [2] * diff [2]);

    float dX, dY, dZ;

    dX = ddX*diff [2]/hypXY;
    dY = ddX*diff [0]/hypXY;

    (*far_cam.pLook) [0]   = target [0] - dX;
    (*far_cam.pLook) [2]   = target [2] + dY;

    (*far_cam.pCamera) [0] = pos    [0] - dX;
    (*far_cam.pCamera) [2] = pos    [2] + dY;

    pos     [0] = (*far_cam.pCamera) [0]; pos    [1] = (*far_cam.pCamera) [1]; pos    [2] = (*far_cam.pCamera) [2];
    target  [0] = (*far_cam.pLook)   [0]; target [1] = (*far_cam.pLook)   [1]; target [2] = (*far_cam.pLook)   [2];

    diff    [0] = target [0] - pos [0];
    diff    [1] = target [1] - pos [1];
    diff    [2] = target [2] - pos [2];

    hypXY = sqrtf (diff [0] * diff [0] + diff [2] * diff [2]);

    dX = ddY * diff [0] / hypXY;
    dY = ddY * diff [2] / hypXY;
    dZ = ddY * diff [1] / hypXY;


    (*far_cam.pLook) [0]   = target [0] + dX;
    (*far_cam.pLook) [2]   = target [2] + dY;

    (*far_cam.pCamera) [0] = pos    [0] + dX;
    (*far_cam.pCamera) [2] = pos    [2] + dY;
  }
}


// Sit and spin until the user figures out what an OSD is
//
DWORD
WINAPI
SK_FAR_OSD_Disclaimer (LPVOID user)
{
  UNREFERENCED_PARAMETER (user);

  while (config.osd.show.get ())
    SK_Sleep (66);

  far_osd_disclaimer->store     (false);

  far_prefs->write              (far_prefs_file);

  SK_CloseHandle (GetCurrentThread ());

  return 0;
}




#define SK_MakeKeyMask(vKey,ctrl,shift,alt) \
  static_cast <UINT>((vKey) | (((ctrl) != 0) <<  9) |   \
                              (((shift)!= 0) << 10) |   \
                              (((alt)  != 0) << 11))

#define SK_ControlShiftKey(vKey) SK_MakeKeyMask ((vKey), true, true, false)

void
CALLBACK
SK_FAR_PluginKeyPress (BOOL Control, BOOL Shift, BOOL Alt, BYTE vkCode)
{
  if (SK_ImGui_GetLastKeybindEditorFrame () >= SK_GetFramesDrawn () - 5)
    return;

  auto uiMaskedKeyCode =
    SK_MakeKeyMask (vkCode, Control, Shift, Alt);

  const auto uiHudlessMask =
    SK_MakeKeyMask ( __FAR_HUDLESS.keybind.vKey,  __FAR_HUDLESS.keybind.ctrl,
                     __FAR_HUDLESS.keybind.shift, __FAR_HUDLESS.keybind.alt );

  const auto uiLockCenterMask =
    SK_MakeKeyMask ( far_cam.center_binding.vKey,  far_cam.center_binding.ctrl,
                     far_cam.center_binding.shift, far_cam.center_binding.alt );

  const auto uiLockFocusMask =
    SK_MakeKeyMask ( far_cam.focus_binding.vKey,  far_cam.focus_binding.ctrl,
                     far_cam.focus_binding.shift, far_cam.focus_binding.alt );

  const auto uiToggleFreelookMask =
    SK_MakeKeyMask ( far_cam.freelook_binding.vKey,  far_cam.freelook_binding.ctrl,
                     far_cam.freelook_binding.shift, far_cam.freelook_binding.alt );

  switch (uiMaskedKeyCode)
  {
#ifdef WORKING_FPS_UNCAP
    case SK_ControlShiftKey (VK_OEM_PERIOD):
      SK_FAR_SetFramerateCap (game_state.enforce_cap);
      break;
#endif

    case SK_ControlShiftKey (VK_OEM_6): // ']'
    {
      if (__FAR_GlobalIllumWorkGroupSize < 8)
        __FAR_GlobalIllumWorkGroupSize = 8;

      __FAR_GlobalIllumWorkGroupSize <<= 1ULL;

      if (__FAR_GlobalIllumWorkGroupSize > 128)
        __FAR_GlobalIllumWorkGroupSize = 128;
    } break;

    case SK_ControlShiftKey (VK_OEM_4): // '['
    {
      if (__FAR_GlobalIllumWorkGroupSize > 128)
        __FAR_GlobalIllumWorkGroupSize = 128;

      __FAR_GlobalIllumWorkGroupSize >>= 1UL;

      if (__FAR_GlobalIllumWorkGroupSize < 16)
        __FAR_GlobalIllumWorkGroupSize = 0;
    } break;

    default:
    {
      if (game_state.pHUDOpacity != nullptr)
      {
        if (uiMaskedKeyCode == uiHudlessMask)
        {
          if (__FAR_HUDLESS.enqueue == false )
          {
            __FAR_HUDLESS.clear     = 4;
            __FAR_HUDLESS.enqueue   = true;
            __FAR_HUDLESS.opacity   = (*game_state.pHUDOpacity);
            *game_state.pHUDOpacity = 0.0f;
          }
        }

        else if (uiMaskedKeyCode == uiLockCenterMask)
        {
          far_cam.toggleCenterLock ();
        }

        else if (uiMaskedKeyCode == uiLockFocusMask)
        {
          far_cam.toggleFocusLock ();
        }

        else if (uiMaskedKeyCode == uiToggleFreelookMask)
        {
          __FAR_Freelook = (! __FAR_Freelook);
        }
      }
    } break;
  }

}


extern void WINAPI SK_PluginKeyPress (BOOL,BOOL,BOOL,BYTE);
extern bool SK_FAR_Reloaded;
extern bool SK_FAR_LateLoad;

HRESULT
STDMETHODCALLTYPE
SK_FAR_PresentFirstFrame (IUnknown* pSwapChain, UINT SyncInterval, UINT Flags)
{
  UNREFERENCED_PARAMETER (pSwapChain);
  UNREFERENCED_PARAMETER (SyncInterval);
  UNREFERENCED_PARAMETER (Flags);

  if (0 == InterlockedCompareExchange (&__FAR_init, 1, 0))
  {
    // The game has loaded SystemData.dat and set up its display by now
    extern void SK_FAR_SyncDisplayIndex (void);
                SK_FAR_SyncDisplayIndex ();

    if (game_state.is2021 ())
        game_state.findAddresses2021 ();

    // Force VSYNC back on in case of a crash while fast loading; only where Fast Load Mode is
    //   used (the 2021+ code speeds up the loading screen instead, and keep the user's settings)
    if (game_state.useFastLoads ())
    {
#ifdef WORKING_FPS_UNCAP
      far_uncap_fps->set_value (true);
#endif
      config.render.framerate.present_interval = 1;
    }

    game_state.enforce_cap = (! far_uncap_fps->get_value ());

    bool busy_wait = true;// far_limiter_busy->get_value ();

    // Removing the limiter without a working time scale would fast-forward the game
    game_state.patchable =
      (game_state.is2017 () || game_state.pTimeScale    != nullptr
                                   || game_state.pFrameStepMin != nullptr) &&
      SK_FAR_SetLimiterWait ( busy_wait ? SK_FAR_WaitBehavior::Busy :
                                          SK_FAR_WaitBehavior::Sleep );

    //
    // Hook keyboard input, only necessary for the FPS cap toggle right now
    //
    SK_PlugIn_API->register_cb (SK_PlugIn_Self, SK_PLUGIN_CB_KEY_PRESS,
      reinterpret_cast <void *> (+[](BOOL Control, BOOL Shift, BOOL Alt, BYTE vkCode)
      {
        SK_FAR_PluginKeyPress (Control, Shift, Alt, vkCode);
      }));

    if (SK_GetModuleHandle (L"RTSSHooks64.dll"))
    {
      bool warned = far_rtss_warned->get_value ();

      if (! warned)
      {
        warned = true;

        SK_MessageBox ( L"RivaTuner Statistics Server Detected\r\n\r\n\t"
                        L"If FAR does not work correctly, this is probably why.",
                          L"Incompatible Third-Party Software", MB_OK | MB_ICONWARNING );

        far_rtss_warned->store     (true);
        far_prefs->write           (far_prefs_file);
      }
    }

    // Since people don't read guides, nag them to death... (once per game start)
    if (far_osd_disclaimer->get_value () && ! SK_FAR_Reloaded)
    {
      SK_Thread_Create ( SK_FAR_OSD_Disclaimer );
    }
  }

  return S_OK;
}

// Overview (Durante):
//
//  The bloom pyramid in Nier:A is built up of 5 buffers, which are sized
//  800x450, 400x225, 200x112, 100x56 and 50x28, regardless of resolution
//  the mismatch between the largest buffer size and the screen resolution (in e.g. 2560x1440 or even 1920x1080)
//  leads to some really ugly artifacts.
//
//  To change this, we need to
//    1) Replace the rendertarget textures in question at their creation point
//    2) Adjust the viewport and some constant shader parameter each time they are rendered to
//
//  Examples here:
//    http://abload.de/img/bloom_defaultjhuq9.jpg
//    http://abload.de/img/bloom_fixedp7uef.jpg
//
//  Note that there are more low-res 800x450 buffers not yet handled by this,
//  but which could probably be handled similarly. Primarily, SSAO.

// NOTE (Kaldaien):
//
//  Windows Store version increased the resolution to 960x540, but the general overview remains
//
// NOTE: The 2021+ code (Microsoft Store and later Steam) makes the pyramid half the render
//   resolution (960x540 at 1920x1080), so FAR only resizes it for the 2017 code; see BloomWidth.
//

__declspec (noinline)
HRESULT
WINAPI
SK_FAR_CreateTexture2D (
  _In_            ID3D11Device           *This,
  _In_      const D3D11_TEXTURE2D_DESC   *pDesc,
  _In_opt_  const D3D11_SUBRESOURCE_DATA *pInitialData,
  _Out_opt_       ID3D11Texture2D        **ppTexture2D )
{
  //if (! game_state.is2017 ())
  // return
  //  _D3D11Dev_CreateTexture2D_Original ( This,
  //                                        pDesc, pInitialData,
  //                                          ppTexture2D );

  if (ppTexture2D == nullptr)
    return _D3D11Dev_CreateTexture2D_Original ( This, pDesc, pInitialData, nullptr );

  static UINT   resW      = far_bloom.width; // horizontal resolution, must be set at application start
  static double resFactor =
        (double)resW / (
           game_state.is2017 () ?
                          1600.0 : 1920.0 ); // the factor required to scale to the largest part of the pyramid

  bool bloom = false;
  bool ao    = false;

  D3D11_TEXTURE2D_DESC copy (*pDesc);

  ////if (! DirectX::IsCompressed (pDesc->Format))
  ////{
  ////  dll_log->Log (L"Tex2D: (%lux%lu): %s { %s/%s }",
  ////          pDesc->Width,
  ////          pDesc->Height, SK_DXGI_FormatToStr (pDesc->Format)   .c_str (),
  ////                      SK_D3D11_DescribeUsage (pDesc->Usage),
  ////                  SK_D3D11_DescribeBindFlags (pDesc->BindFlags).c_str ());
  ////}

  switch (pDesc->Format)
  {
    // R11G11B10 float textures of these sizes are part of the BLOOM PYRAMID
    // Note: we do not manipulate the 50x28 buffer
    //    -- it's read by a compute shader and the whole screen white level can be off if it is the wrong size
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    {
      if (__SK_HDR_16BitSwap || pDesc->Format != DXGI_FORMAT_R16G16B16A16_FLOAT)
      {
        if ( (                (pDesc->Width == 800 && pDesc->Height == 450)
                           || (pDesc->Width == 400 && pDesc->Height == 225)
                           || (pDesc->Width == 200 && pDesc->Height == 112)
                           || (pDesc->Width == 100 && pDesc->Height == 56)
                         /*|| (pDesc->Width == 50 && pDesc->Height == 28)*/ ) ||
            (                ( pDesc->Width == 960 && pDesc->Height == 540)
                           || (pDesc->Width == 480 && pDesc->Height == 268)
                           || (pDesc->Width == 240 && pDesc->Height == 134)
                           || (pDesc->Width == 120 && pDesc->Height == 67)
                         /*|| (pDesc->Width == 60 && pDesc->Height == 67)*/ )
           )
        {
          static int num_r11g11b10_textures = 0;

          num_r11g11b10_textures++;

          if (num_r11g11b10_textures > far_bloom.skip)
          {
            bloom = true;

            SK_LOG2 ( ( L"Bloom Tex (%lux%lu : %lu)",
                          pDesc->Width, pDesc->Height, pDesc->MipLevels ),
                        L"FAR PlugIn" );

            if (far_bloom.width != -1)
            {
              // Scale the upper parts of the pyramid fully
              // and lower levels progressively less
              double pyramidLevelFactor  = game_state.is2017 () ? (static_cast <double> (pDesc->Width) - 50.0) / 750.0
                                                                 : (static_cast <double> (pDesc->Width) - 60.0) / 900.0;
              double scalingFactor       = 1.0 + (resFactor - 1.0) * pyramidLevelFactor;

              copy.Width  = static_cast <UINT> (static_cast <double> (copy.Width)  * scalingFactor);
              copy.Height = static_cast <UINT> (static_cast <double> (copy.Height) * scalingFactor);

              pDesc       = &copy;
            }
          }
        }
      }
    } break;

    // 800x450 R8G8B8A8_UNORM is the buffer used to store the AO result and subsequently blur it
    // 800x450 R32_FLOAT is used to store hierarchical Z information (individual mipmap levels are rendered to)
    //                   and serves as input to the main AO pass
    // 800x450 D24_UNORM_S8_UINT depth/stencil used together with R8G8B8A8_UNORM buffer for something (unclear) later on
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R32_FLOAT:
  //case DXGI_FORMAT_R8_UNORM: // ??
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    {
      if (game_state.is2017 () && pDesc->Width == 800 && pDesc->Height == 450)
      {
        // Skip the first two textures that match this pattern, they are
        //   not related to AO.
        static int num_r32_textures = 0;

        if (pDesc->Format == DXGI_FORMAT_R32_FLOAT)
          num_r32_textures++;

        if ((! far_ao.fix_motion_blur) || (num_r32_textures > 0))
        {
          ao = true;

          if (far_ao.width != -1)
          {
            SK_LOG1 ( ( L"Mip Levels: %lu, Format: %x, (%x:%x:%x)",
                          pDesc->MipLevels,      pDesc->Format,
                          pDesc->CPUAccessFlags, pDesc->Usage,
                          pDesc->MiscFlags ),
                        L"FAR PlugIn" );

            SK_LOG1 ( ( L"AO Buffer (%lux%lu - Fmt: %x",
                          pDesc->Width, pDesc->Height,
                          pDesc->Format ),
                        L"FAR PlugIn" );

            copy.Width  = far_ao.width;
            copy.Height = far_ao.height;

            pDesc = &copy;
          }
        }
      }
    } break;
  }


  // The sun shadow atlas (depth) and the R32_FLOAT target drawn with it
  static const UINT shadow_scale =
    ( (! game_state.is2017 ()) && (__FAR_ShadowScale == 2 || __FAR_ShadowScale == 4) ) ?
                                    static_cast <UINT> (__FAR_ShadowScale) : 1;

  bool shadow = false;

  if ( shadow_scale > 1 && pDesc->Width == 2048 && pDesc->Height == 2048 &&
       pDesc->MipLevels == 1 && pDesc->ArraySize == 1 && pDesc->SampleDesc.Count == 1 &&
       pInitialData == nullptr &&
       ( (pDesc->Format == DXGI_FORMAT_R32_TYPELESS && (pDesc->BindFlags & D3D11_BIND_DEPTH_STENCIL)) ||
         (pDesc->Format == DXGI_FORMAT_R32_FLOAT    && (pDesc->BindFlags & D3D11_BIND_RENDER_TARGET)) ) )
  {
    shadow = true;

    copy.Width  = pDesc->Width  * shadow_scale;
    copy.Height = pDesc->Height * shadow_scale;

    pDesc = &copy;
  }

  HRESULT hr =
    _D3D11Dev_CreateTexture2D_Original ( This,
                                           pDesc, pInitialData,
                                             ppTexture2D );

  if (shadow && SUCCEEDED (hr) && *ppTexture2D != nullptr)
  {
    (*ppTexture2D)->SetPrivateData (SKID_FAR_ShadowScale, sizeof (UINT), &shadow_scale);

    InterlockedIncrement (&__FAR_ShadowTargets);

    __FAR_ShadowScaleUsed = shadow_scale;

    SK_LOG0 ( ( L"Sun shadow target (format %lu) created at %lux%lu",
                  pDesc->Format, pDesc->Width, pDesc->Height ), L"FAR PlugIn" );
  }

  return hr;
}


// Viewports in the sun shadow targets are scaled along with them. The game's own
//   viewports are kept, and applied scaled while a scaled target is bound (it may
//     set them before or after binding the targets).
static D3D11_RSSetViewports_pfn     _D3D11_RSSetViewports_Original     = nullptr;
static D3D11_OMSetRenderTargets_pfn _D3D11_OMSetRenderTargets_Original = nullptr;

static struct {
  D3D11_VIEWPORT viewports [D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = { };
  UINT           count = 0;
  UINT           scale = 1;   // as applied
} far_shadow_vp;

static UINT
SK_FAR_GetTargetScale (ID3D11View* pView)
{
  if (pView == nullptr)
    return 1;

  SK_ComPtr <ID3D11Resource> pRes;
  pView->GetResource (&pRes.p);

  UINT scale = 1,
       size  = sizeof (UINT);

  if ( pRes.p == nullptr ||
       FAILED (pRes->GetPrivateData (SKID_FAR_ShadowScale, &size, &scale)) || size != sizeof (UINT) )
    return 1;

  return scale;
}

static UINT
SK_FAR_GetBoundShadowScale (ID3D11DeviceContext* pDevCtx)
{
  SK_ComPtr <ID3D11RenderTargetView> pRTV;
  SK_ComPtr <ID3D11DepthStencilView> pDSV;

  pDevCtx->OMGetRenderTargets (1, &pRTV.p, &pDSV.p);

  const UINT scale =
    SK_FAR_GetTargetScale (pDSV.p);

  return scale > 1 ? scale : SK_FAR_GetTargetScale (pRTV.p);
}

static void
SK_FAR_ApplyShadowViewports (ID3D11DeviceContext* pDevCtx, UINT scale)
{
  D3D11_VIEWPORT scaled [D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];

  for ( UINT i = 0 ; i < far_shadow_vp.count ; ++i )
  {
    scaled [i]           = far_shadow_vp.viewports [i];
    scaled [i].TopLeftX *= static_cast <float> (scale);
    scaled [i].TopLeftY *= static_cast <float> (scale);
    scaled [i].Width    *= static_cast <float> (scale);
    scaled [i].Height   *= static_cast <float> (scale);
  }

  _D3D11_RSSetViewports_Original (pDevCtx, far_shadow_vp.count, scaled);

  far_shadow_vp.scale = scale;
}

__declspec (noinline)
void
WINAPI
SK_FAR_RSSetViewports (
        ID3D11DeviceContext* This,
        UINT                 NumViewports,
  const D3D11_VIEWPORT*      pViewports )
{
  if ( ReadAcquire (&__FAR_ShadowTargets) > 0 && pViewports != nullptr &&
       NumViewports > 0 && NumViewports <= D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE &&
       This->GetType () == D3D11_DEVICE_CONTEXT_IMMEDIATE )
  {
    memcpy (far_shadow_vp.viewports, pViewports, sizeof (D3D11_VIEWPORT) * NumViewports);
    far_shadow_vp.count = NumViewports;

    const UINT scale =
      SK_FAR_GetBoundShadowScale (This);

    if (scale > 1)
    {
      SK_FAR_ApplyShadowViewports (This, scale);
      return;
    }

    far_shadow_vp.scale = 1;
  }

  _D3D11_RSSetViewports_Original (This, NumViewports, pViewports);
}

__declspec (noinline)
void
STDMETHODCALLTYPE
SK_FAR_OMSetRenderTargets (
           ID3D11DeviceContext           *This,
  _In_     UINT                           NumViews,
  _In_opt_ ID3D11RenderTargetView *const *ppRenderTargetViews,
  _In_opt_ ID3D11DepthStencilView        *pDepthStencilView )
{
  _D3D11_OMSetRenderTargets_Original (This, NumViews, ppRenderTargetViews, pDepthStencilView);

  // A reloaded copy: the game made its sun shadow targets while an earlier copy ran, which
  //   enlarged them (and tagged them with their scale). Without knowing, this copy would leave
  //     the game's viewports at its 2048x2048: the cascades would fill only a corner of the
  //       atlas, and most shadows go missing or slide with the camera.
  if ( SK_FAR_Reloaded && ReadAcquire (&__FAR_ShadowTargets) == 0 &&
       ReadAcquire (&__FAR_FramesEnded) < 3 && This->GetType () == D3D11_DEVICE_CONTEXT_IMMEDIATE )
  {
    UINT scale = SK_FAR_GetTargetScale (pDepthStencilView);

    if (scale == 1 && NumViews > 0 && ppRenderTargetViews != nullptr)
        scale = SK_FAR_GetTargetScale (ppRenderTargetViews [0]);

    if (scale > 1)
    {
      __FAR_ShadowScaleUsed = scale;

      InterlockedIncrement (&__FAR_ShadowTargets);

      SK_LOG0 ( ( L"Sun shadow targets enlarged %lux by an earlier copy of FAR", scale ), L"FAR PlugIn" );
    }
  }

  if ( ReadAcquire (&__FAR_ShadowTargets) > 0 && far_shadow_vp.count > 0 &&
       This->GetType () == D3D11_DEVICE_CONTEXT_IMMEDIATE )
  {
    UINT scale = SK_FAR_GetTargetScale (pDepthStencilView);

    if (scale == 1 && NumViews > 0 && ppRenderTargetViews != nullptr)
        scale = SK_FAR_GetTargetScale (ppRenderTargetViews [0]);

    // Viewports the game set for the other kind of target
    if (scale != far_shadow_vp.scale)
      SK_FAR_ApplyShadowViewports (This, scale);
  }
}


// High level description:
//
//  IF we have
//   - 1 viewport
//   - with the size of one of the 4 elements of the pyramid we changed
//   - and a primary rendertarget of type R11G11B10
//   - which is associated with a texture of a size different from the viewport
//  THEN
//   - set the viewport to the texture size
//   - adjust the pixel shader constant buffer in slot #12 to this format (4 floats):
//     [ 0.5f / W, 0.5f / H, W, H ] (half-pixel size and total dimensions)
bool
SK_FAR_PreDraw (ID3D11DeviceContext* pDevCtx)
{
  if (far_bloom.active)
  {
    far_bloom.active = false;

    //if (far_bloom.disable)
      //return true;
  }

  if (far_ao.active)
  {
    far_ao.active = false;

    //if (far_ao.disable)
      //return true;
  }

  UINT                      numViewports = 0;
  pDevCtx->RSGetViewports (&numViewports, nullptr);

  if (numViewports == 1 && (far_bloom.width != -1 || far_ao.width != -1))
  {
    D3D11_VIEWPORT            vp = { };
    pDevCtx->RSGetViewports
             (&numViewports, &vp);

    //{
    //  SK_ComPtr <ID3D11RenderTargetView> rtView = nullptr;
    //
    //  pDevCtx->OMGetRenderTargets (1,   &rtView, nullptr);
    //
    //  if (rtView)
    //  {
    //    D3D11_RENDER_TARGET_VIEW_DESC
    //                      desc = { };
    //    rtView->GetDesc (&desc);
    //
    //    if (desc.Format == DXGI_FORMAT_R11G11B10_FLOAT ||
    //        desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT)
    //    {
    //      dll_log->Log (L"%fx%f", vp.Width, vp.Height);
    //    }
    //  }
    //}

    if (  (game_state.is2017 () &&
                          (vp.Width == 800.0f && vp.Height == 450.0f)
                       || (vp.Width == 400.0f && vp.Height == 225.0f)
                       || (vp.Width == 200.0f && vp.Height == 112.0f)
                       || (vp.Width == 100.0f && vp.Height == 56.0f )
                       || (vp.Width == 50.0f  && vp.Height == 28.0f )
                       || (vp.Width == 25.0f  && vp.Height == 14.0f ) ) ||
          (               (vp.Width == 960.0f && vp.Height == 540.0f)
                       || (vp.Width == 480.0f && vp.Height == 268.0f)
                       || (vp.Width == 240.0f && vp.Height == 134.0f)
                       || (vp.Width == 120.0f && vp.Height == 67.0f )
                       || (vp.Width == 100.0f && vp.Height == 56.0f ) )
       )
    {
      SK_ComPtr <ID3D11RenderTargetView> rtView = nullptr;

      pDevCtx->OMGetRenderTargets (1,   &rtView, nullptr);

      if (rtView)
      {
        D3D11_RENDER_TARGET_VIEW_DESC desc;

        rtView->GetDesc (&desc);

        if ( desc.Format == DXGI_FORMAT_R11G11B10_FLOAT    || // Bloom
            (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && __SK_HDR_16BitSwap)
                                                           ||
            ( game_state.is2017 () &&
           ( desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM     || // AO
             desc.Format == DXGI_FORMAT_R32_FLOAT )           // AO
            )
           )
        {
          SK_ComPtr <ID3D11Resource> rt = nullptr;

          rtView->GetResource (&rt);

          if (rt != nullptr)
          {
            SK_ComQIPtr <ID3D11Texture2D>
                rttex (rt);
            if (rttex != nullptr)
            {
              D3D11_TEXTURE2D_DESC texdesc = { };
              rttex->GetDesc     (&texdesc);

              if (texdesc.Width != vp.Width)
              {
                // Here we go!
                // Viewport is the easy part

                vp.Width  = static_cast <float> (texdesc.Width);
                vp.Height = static_cast <float> (texdesc.Height);

                // AO
                //   If we are at mip slice N, divide by 2^N
                if (desc.Texture2D.MipSlice > 0)
                {
                  vp.Width  = ( texdesc.Width  /
                                  powf ( 2.0f,
                    static_cast <float> (desc.Texture2D.MipSlice) ) );
                  vp.Height = ( texdesc.Height /
                                  powf ( 2.0f,
                    static_cast <float> (desc.Texture2D.MipSlice) ) );
                }

                pDevCtx->RSSetViewports (1, &vp);

                // The constant buffer is a bit more difficult

                // We don't want to create a new buffer every frame,
                // but we also can't use the game's because they are read-only
                // this just-in-time initialized map is a rather ugly solution,
                // but it works as long as the game only renders from 1 thread (which it does)
                // NOTE: rather than storing them statically here (basically a global) the lifetime should probably be managed

                SK_ComPtr <ID3D11Device> dev;
                pDevCtx->GetDevice     (&dev);

                D3D11_BUFFER_DESC
                  buffdesc;
                  buffdesc.ByteWidth           = 16;
                  buffdesc.Usage               = D3D11_USAGE_IMMUTABLE;
                  buffdesc.BindFlags           = D3D11_BIND_CONSTANT_BUFFER;
                  buffdesc.CPUAccessFlags      = 0;
                  buffdesc.MiscFlags           = 0;
                  buffdesc.StructureByteStride = 16;

                D3D11_SUBRESOURCE_DATA
                           initialdata = { };

                // Bloom
                //   If we are not rendering to a mip map for hierarchical Z, the format is
                //   [ 0.5f / W, 0.5f / H, W, H ] (half-pixel size and total dimensions)
                if (desc.Texture2D.MipSlice == 0 && far_bloom.width != -1)
                {
                  static std::unordered_map <UINT, ID3D11Buffer*> buffers;

                  if (! buffers.count (texdesc.Width))
                  {
                    SK_LOG3 ( ( L"Create Bloom Buffer (%lu)", texdesc.Width ),
                                L"FAR PlugIn" );

                    static float constants [4];
                                 constants [0] = 0.5f / vp.Width;
                                 constants [1] = 0.5f / vp.Height;
                                 constants [2] =        vp.Width;
                                 constants [3] =        vp.Height;

                    initialdata.pSysMem =
                      constants;

                    ID3D11Buffer                                *replacementbuffer = nullptr;
                    dev->CreateBuffer (&buffdesc, &initialdata, &replacementbuffer);

                    buffers [texdesc.Width] =
                      replacementbuffer;
                  }

                  pDevCtx->PSSetConstantBuffers (
                    12, 1, &buffers [texdesc.Width]
                  );

                  if (far_bloom.disable)
                    return true;
                }

                // AO
                //
                //   For hierarchical Z mips, the format is
                //   [ W, H, LOD (Mip-1), 0.0f ]
                else if (game_state.is2017 () && far_ao.width != -1)
                {
                  static std::unordered_map <UINT, ID3D11Buffer*> mipBuffers;

                  if (0 == mipBuffers.count (desc.Texture2D.MipSlice))
                  {
                    SK_LOG3 ( ( L"Create AO Buffer (%lu)", desc.Texture2D.MipSlice ),
                                L"FAR PlugIn" );

                    static float constants [4];
                                 constants [0] = vp.Width;
                                 constants [1] = vp.Height;
                                 constants [2] =
                            static_cast <float> (desc.Texture2D.MipSlice) - 1.0F;
                                 constants [3] = 0.0F;

                    initialdata.pSysMem = constants;

                    ID3D11Buffer                                *replacementbuffer = nullptr;
                    dev->CreateBuffer (&buffdesc, &initialdata, &replacementbuffer);

                    mipBuffers [desc.Texture2D.MipSlice] = replacementbuffer;
                  }

                  pDevCtx->PSSetConstantBuffers (8, 1, &mipBuffers [desc.Texture2D.MipSlice]);

                  if (far_ao.disable)
                    return true;
                }
              }
            }
          }
        }
      }
    }
  }

  return false;
}

// FAR.Debug drawlog <frames>: every Draw / DrawIndexed of the next frames to logs\far_drawlog.csv,
//   with the bound shaders (Special K's CRC32C), texture 0, render target 0, viewport and blend,
//     to find the draws of one thing on screen (e.g. subtitle text).  A debugging aid.
static volatile LONG far_drawlog_frames = 0;
static FILE*         far_drawlog        = nullptr;
static LONG          far_drawlog_frame  = 0;
static UINT          far_drawlog_n      = 0;

template <class T>
static uint32_t
SK_FAR_ShaderCrc (T* pShader)
{
  uint32_t crc  = 0;
  UINT     size = sizeof (crc);

  if ( pShader == nullptr ||
       FAILED (pShader->GetPrivateData (SKID_D3D11KnownShaderCrc32c, &size, &crc)) ||
       size != sizeof (crc) )
    return 0;

  return crc;
}

std::string
SK_FAR_StartDrawLog (int frames)
{
  if (far_drawlog != nullptr)
    return "A draw log is already running";

  const std::wstring path = std::wstring (SK_GetConfigPath ()) + LR"(logs\far_drawlog.csv)";

  far_drawlog = _wfsopen (path.c_str (), L"w", _SH_DENYWR);

  if (far_drawlog == nullptr)
    return "Could not open logs\\far_drawlog.csv";

  fputs ( "frame,n,kind,count,start,base,topology,vs,ps,srv0,srv0_fmt,srv0_w,srv0_h,"
          "rtv0,rtv0_fmt,rtv0_w,rtv0_h,vp_x,vp_y,vp_w,vp_h,blend,src,dst,op,src_a,dst_a,write_mask\n", far_drawlog );

  far_drawlog_frame = 0;
  far_drawlog_n     = 0;
  InterlockedExchange (&far_drawlog_frames, std::max (1, std::min (frames, 30)));

  return std::format ("Logging the draws of the next {} frames to logs\\far_drawlog.csv", std::max (1, std::min (frames, 30)));
}

static void
SK_FAR_DrawLogEndFrame (void)
{
  if (far_drawlog == nullptr)
    return;

  ++far_drawlog_frame;
  far_drawlog_n = 0;

  if (InterlockedDecrement (&far_drawlog_frames) <= 0)
  {
    fclose (far_drawlog);
    far_drawlog = nullptr;
  }
}

static void
SK_FAR_LogDraw (ID3D11DeviceContext* pDevCtx, const char* kind, UINT count, UINT start, INT base)
{
  if (far_drawlog == nullptr || ReadAcquire (&far_drawlog_frames) <= 0)
    return;

  SK_ComPtr <ID3D11VertexShader>       pVS;
  SK_ComPtr <ID3D11PixelShader>        pPS;
  SK_ComPtr <ID3D11ShaderResourceView> pSRV;
  SK_ComPtr <ID3D11RenderTargetView>   pRTV;
  SK_ComPtr <ID3D11BlendState>         pBlend;
  D3D11_PRIMITIVE_TOPOLOGY             topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  FLOAT                                factor [4];
  UINT                                 mask     = 0;

  pDevCtx->VSGetShader            (&pVS.p, nullptr, nullptr);
  pDevCtx->PSGetShader            (&pPS.p, nullptr, nullptr);
  pDevCtx->PSGetShaderResources   (0, 1, &pSRV.p);
  pDevCtx->OMGetRenderTargets     (1, &pRTV.p, nullptr);
  pDevCtx->OMGetBlendState        (&pBlend.p, factor, &mask);
  pDevCtx->IAGetPrimitiveTopology (&topology);

  auto size_of = [](ID3D11View* view, UINT& w, UINT& h)
  {
    w = h = 0;
    if (view == nullptr) return;
    SK_ComPtr <ID3D11Resource> res;
    view->GetResource (&res.p);
    SK_ComPtr <ID3D11Texture2D> tex;
    if (res.p != nullptr && SUCCEEDED (res->QueryInterface <ID3D11Texture2D> (&tex.p)))
    {
      D3D11_TEXTURE2D_DESC desc = { };
      tex->GetDesc (&desc);
      w = desc.Width; h = desc.Height;
    }
  };

  UINT srv_w, srv_h, rtv_w, rtv_h;
  size_of (pSRV.p, srv_w, srv_h);
  size_of (pRTV.p, rtv_w, rtv_h);

  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = { };
  D3D11_RENDER_TARGET_VIEW_DESC   rtv_desc = { };
  if (pSRV.p != nullptr) pSRV->GetDesc (&srv_desc);
  if (pRTV.p != nullptr) pRTV->GetDesc (&rtv_desc);

  D3D11_BLEND_DESC blend = { };
  if (pBlend.p != nullptr) pBlend->GetDesc (&blend);
  const auto& rt0 = blend.RenderTarget [0];

  UINT           num_vp = 1;
  D3D11_VIEWPORT vp     = { };
  pDevCtx->RSGetViewports (&num_vp, &vp);

  fprintf ( far_drawlog, "%ld,%u,%s,%u,%u,%d,%d,%08x,%08x,%p,%d,%u,%u,%p,%d,%u,%u,%.0f,%.0f,%.0f,%.0f,%d,%d,%d,%d,%d,%d,%x\n",
              far_drawlog_frame, far_drawlog_n++, kind, count, start, base, (int)topology,
                SK_FAR_ShaderCrc (pVS.p), SK_FAR_ShaderCrc (pPS.p),
                  pSRV.p, (int)srv_desc.Format, srv_w, srv_h,
                    pRTV.p, (int)rtv_desc.Format, rtv_w, rtv_h,
                      vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height,
                        (int)rt0.BlendEnable, (int)rt0.SrcBlend, (int)rt0.DestBlend, (int)rt0.BlendOp,
                          (int)rt0.SrcBlendAlpha, (int)rt0.DestBlendAlpha, (unsigned)rt0.RenderTargetWriteMask );
}

// The UI grid is a single 54-index draw (9 quads) of a BC1 texture through a
//   point sampler in slot 0. Returns true if it was drawn with a linear sampler.
static bool
SK_FAR_DrawSmoothUIGrid ( ID3D11DeviceContext *pDevCtx,
                          UINT                 IndexCount,
                          UINT                 StartIndexLocation,
                          INT                  BaseVertexLocation )
{
  SK_ComPtr <ID3D11SamplerState>       pSampler;
  SK_ComPtr <ID3D11ShaderResourceView> pSRV;

  pDevCtx->PSGetSamplers        (0, 1, &pSampler.p);
  pDevCtx->PSGetShaderResources (0, 1, &pSRV.p);

  if (pSampler.p == nullptr || pSRV.p == nullptr)
    return false;

  D3D11_SAMPLER_DESC sampler_desc = { };
  pSampler->GetDesc (&sampler_desc);

  if (sampler_desc.Filter != D3D11_FILTER_MIN_MAG_MIP_POINT)
    return false;

  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = { };
  pSRV->GetDesc (&srv_desc);

  if (srv_desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D ||
      srv_desc.Format        != DXGI_FORMAT_BC1_UNORM)
    return false;

  // The game reuses one point sampler; remember the linear twin of the last one seen
  static SK_ComPtr <ID3D11SamplerState> pLastPoint;
  static SK_ComPtr <ID3D11SamplerState> pLinear;

  if (pLastPoint.p != pSampler.p)
  {
    SK_ComPtr <ID3D11Device> pDev;
    pDevCtx->GetDevice (&pDev.p);

    if (pDev.p == nullptr)
      return false;

    D3D11_SAMPLER_DESC linear_desc = sampler_desc;
                       linear_desc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;

    SK_ComPtr <ID3D11SamplerState> pNewLinear;

    if (FAILED (pDev->CreateSamplerState (&linear_desc, &pNewLinear.p)))
      return false;

    pLinear    = pNewLinear;
    pLastPoint = pSampler;
  }

  pDevCtx->PSSetSamplers (0, 1, &pLinear.p);

  _D3D11_DrawIndexed_Original ( pDevCtx, IndexCount,
                                  StartIndexLocation, BaseVertexLocation );

  pDevCtx->PSSetSamplers (0, 1, &pSampler.p);

  return true;
}

static bool SK_FAR_DrawShaftShadowMin (ID3D11DeviceContext*, UINT, UINT, INT);
static bool SK_FAR_DrawLeafShadow     (ID3D11DeviceContext*, UINT, UINT, INT);
static bool SK_FAR_DrawWater          (ID3D11DeviceContext*, UINT, UINT, INT);

__declspec (noinline)
void
WINAPI
SK_FAR_DrawIndexed (
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 IndexCount,
  _In_ UINT                 StartIndexLocation,
  _In_ INT                  BaseVertexLocation )
{
  bool cull = false;

  if (far_drawlog != nullptr)
    SK_FAR_LogDraw (This, "DrawIndexed", IndexCount, StartIndexLocation, BaseVertexLocation);

  if (IndexCount == 4 && StartIndexLocation == 0 && BaseVertexLocation == 0)
  {
    cull = SK_FAR_PreDraw (This);

    // A movie frame (RTX Video, movies.cpp)
    extern bool SK_FAR_Movies_DrawFrame ( ID3D11DeviceContext*, UINT, UINT, INT,
                                          void (STDMETHODCALLTYPE *)(ID3D11DeviceContext*, UINT, UINT, INT) );

    if ((! cull) && SK_FAR_Movies_DrawFrame (This, IndexCount, StartIndexLocation, BaseVertexLocation, _D3D11_DrawIndexed_Original))
      return;
  }

  else if (IndexCount == 54 && __FAR_SmoothUIGrid)
  {
    if (SK_FAR_DrawSmoothUIGrid (This, IndexCount, StartIndexLocation, BaseVertexLocation))
      return;
  }

  else if (IndexCount == 24 && __FAR_ShadowScaleUsed > 1 && (! game_state.is2017 ()))
  {
    if (SK_FAR_DrawShaftShadowMin (This, IndexCount, StartIndexLocation, BaseVertexLocation))
      return;
  }

  if (! cull)
  {
    if (SK_FAR_DrawLeafShadow (This, IndexCount, StartIndexLocation, BaseVertexLocation))
      return;

    if (__FAR_WaterFix && SK_FAR_DrawWater (This, IndexCount, StartIndexLocation, BaseVertexLocation))
      return;

    _D3D11_DrawIndexed_Original ( This, IndexCount,
                                    StartIndexLocation, BaseVertexLocation );
  }
}

// Full-resolution SAO (releases after the original Steam one)
//
//  Each frame the game draws, as full-screen quads:
//
//    1. SAO     Hi-Z depth          -> A          (half size, R8_UNORM)
//    2. Blur    A                   -> B          (half size, R8_UNORM)
//    3. Blur    B                   -> A
//    4. Upscale A + full-size depth -> AO texture (full size, R8_UNORM)
//
//  The SAO and blur shaders write AO in .x, a 16-bit depth key in .yz and a
//    weight in .w; the R8 targets drop the key, so the blur and upscale also
//      blur AO across depth edges. cb12 holds (0.5/W, 0.5/H, W, H) of the
//        target, and the game already has a full-size one for the upscale.
//
//  With full-resolution AO on, passes 1-3 also run at full size into RGBA8
//    textures of our own (the game's half-size passes still run, in case
//      anything else reads A), the SAO pass reads the full-size depth instead
//        of Hi-Z (half-size depth there breaks its normal reconstruction), the
//          last blur writes the AO texture directly, and the upscale is skipped.
//
//  The blur pixel shaders keep the game's half-size cb12: they only use it
//    for their step, and two full-size pixels per step looked best.
//
struct far_sao_s {
  SK_ComPtr <ID3D11Texture2D>          half_a;      // game's A
  SK_ComPtr <ID3D11Texture2D>          half_b;      // game's B
  SK_ComPtr <ID3D11Texture2D>          full_ao;     // game's full-size AO texture
  SK_ComPtr <ID3D11RenderTargetView>   full_ao_rtv;
  SK_ComPtr <ID3D11ShaderResourceView> full_depth;  // game's full-size depth (the upscale's t1)
  SK_ComPtr <ID3D11Buffer>             full_cb12;   // game's full-size cb12
  D3D11_VIEWPORT                       full_vp = { };

  SK_ComPtr <ID3D11Texture2D>          twin_tex [2];
  SK_ComPtr <ID3D11RenderTargetView>   twin_rtv [2];
  SK_ComPtr <ID3D11ShaderResourceView> twin_srv [2];

  ULONG64 sao_frame   = 0;  // frames in which each full-size pass ran
  ULONG64 blur1_frame = 0;
  ULONG64 blur2_frame = 0;

  bool ready = false;

  void reset (void)
  {
    *this = far_sao_s { };
  }
} static far_sao;

static bool
SK_FAR_GetTex2DDesc (ID3D11Resource* pRes, D3D11_TEXTURE2D_DESC* pDesc)
{
  if (pRes == nullptr)
    return false;

  D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  pRes->GetType (&dim);

  if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
    return false;

  static_cast <ID3D11Texture2D *> (pRes)->GetDesc (pDesc);

  return true;
}

static bool
SK_FAR_IsSAOTarget (const D3D11_TEXTURE2D_DESC& desc)
{
  return desc.Format == DXGI_FORMAT_R8_UNORM && desc.MipLevels == 1 && desc.ArraySize == 1 &&
        (desc.BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE)) ==
                          (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
}

// Called at the upscale; remembers what the full-size passes need
static bool
SK_FAR_LearnSAO ( ID3D11DeviceContext      *pDevCtx,
                  ID3D11Texture2D          *pFullAO,
                  ID3D11Texture2D          *pHalfA,
                  ID3D11ShaderResourceView *pFullDepth )
{
  far_sao.reset ();

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  if (pDev.p == nullptr)
    return false;

  D3D11_TEXTURE2D_DESC desc = { };
  pFullAO->GetDesc (&desc);

  D3D11_TEXTURE2D_DESC twin_desc = desc;
                       twin_desc.Format         = DXGI_FORMAT_R8G8B8A8_UNORM;
                       twin_desc.Usage          = D3D11_USAGE_DEFAULT;
                       twin_desc.BindFlags      = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                       twin_desc.CPUAccessFlags = 0;
                       twin_desc.MiscFlags      = 0;

  if (FAILED (pDev->CreateRenderTargetView (pFullAO, nullptr, &far_sao.full_ao_rtv.p)))
    return false;

  for ( int i = 0 ; i < 2 ; ++i )
  {
    if ( FAILED (pDev->CreateTexture2D          (&twin_desc,              nullptr, &far_sao.twin_tex [i].p)) ||
         FAILED (pDev->CreateRenderTargetView   (far_sao.twin_tex [i].p, nullptr, &far_sao.twin_rtv [i].p)) ||
         FAILED (pDev->CreateShaderResourceView (far_sao.twin_tex [i].p, nullptr, &far_sao.twin_srv [i].p)) )
    {
      far_sao.reset ();
      return false;
    }
  }

  pDevCtx->PSGetConstantBuffers (12, 1, &far_sao.full_cb12.p);

  UINT num_viewports = 1;
  pDevCtx->RSGetViewports (&num_viewports, &far_sao.full_vp);

  if (far_sao.full_cb12.p == nullptr || num_viewports == 0)
  {
    far_sao.reset ();
    return false;
  }

  far_sao.full_ao    = pFullAO;
  far_sao.half_a     = pHalfA;
  far_sao.full_depth = pFullDepth;
  far_sao.ready      = true;

  SK_LOG0 ( ( L"Full-resolution SAO: %lux%lu", desc.Width, desc.Height ),
              L"FAR PlugIn" );

  return true;
}

// Returns true if the draw was handled and must not be issued again
static bool
SK_FAR_DrawFullResSAO ( ID3D11DeviceContext *pDevCtx,
                        UINT                 VertexCount,
                        UINT                 StartVertexLocation )
{
  SK_ComPtr <ID3D11RenderTargetView> pRTV;
  SK_ComPtr <ID3D11DepthStencilView> pDSV;

  pDevCtx->OMGetRenderTargets (1, &pRTV.p, &pDSV.p);

  if (pRTV.p == nullptr)
    return false;

  SK_ComPtr <ID3D11Resource> pRT;
  pRTV->GetResource (&pRT.p);

  D3D11_TEXTURE2D_DESC rt_desc = { };

  if (! SK_FAR_GetTex2DDesc (pRT.p, &rt_desc) || ! SK_FAR_IsSAOTarget (rt_desc))
    return false;

  ID3D11ShaderResourceView* pSRVs [2] = { };
  pDevCtx->PSGetShaderResources (0, 2, pSRVs);

  SK_ComPtr <ID3D11ShaderResourceView> pSRV0, pSRV1;
  pSRV0.Attach (pSRVs [0]);
  pSRV1.Attach (pSRVs [1]);

  SK_ComPtr <ID3D11Resource> pT0;
  if (pSRV0.p != nullptr)
      pSRV0->GetResource (&pT0.p);

  D3D11_TEXTURE2D_DESC t0_desc = { };
  const bool t0_is_tex2d = SK_FAR_GetTex2DDesc (pT0.p, &t0_desc);

  // The upscale: half-size SAO texture + full-size depth -> full-size AO
  if ( t0_is_tex2d && SK_FAR_IsSAOTarget (t0_desc) &&
       rt_desc.Width  > t0_desc.Width  && rt_desc.Width  <= t0_desc.Width  * 2 + 1 &&
       rt_desc.Height > t0_desc.Height && rt_desc.Height <= t0_desc.Height * 2 + 1 )
  {
    SK_ComPtr <ID3D11Resource> pT1;
    if (pSRV1.p != nullptr)
        pSRV1->GetResource (&pT1.p);

    D3D11_TEXTURE2D_DESC t1_desc = { };

    if ( SK_FAR_GetTex2DDesc (pT1.p, &t1_desc) && t1_desc.Format == DXGI_FORMAT_R32_FLOAT &&
         t1_desc.Width == rt_desc.Width && t1_desc.Height == rt_desc.Height )
    {
      if ( far_sao.full_ao.p != pRT.p || far_sao.half_a.p != pT0.p ||
           far_sao.full_depth.p != pSRV1.p )
      {
        SK_FAR_LearnSAO ( pDevCtx, static_cast <ID3D11Texture2D *> (pRT.p),
                                   static_cast <ID3D11Texture2D *> (pT0.p), pSRV1.p );
      }

      // The last full-size blur already wrote the AO texture this frame
      return far_sao.ready && far_sao.blur2_frame == SK_GetFramesDrawn ();
    }

    return false;
  }

  if (! far_sao.ready)
    return false;

  const ULONG64 frame = SK_GetFramesDrawn ();

  enum { None, SAO, Blur1, Blur2 } pass = None;

  if (pRT.p == far_sao.half_a.p && ! (t0_is_tex2d && SK_FAR_IsSAOTarget (t0_desc)))
    pass = SAO;

  else if (pT0.p == far_sao.half_a.p && pRT.p != far_sao.half_a.p && far_sao.sao_frame == frame)
  {
    if (far_sao.half_b.p == nullptr)
        far_sao.half_b = static_cast <ID3D11Texture2D *> (pRT.p);

    if (pRT.p == far_sao.half_b.p)
      pass = Blur1;
  }

  else if (pRT.p == far_sao.half_a.p && pT0.p != nullptr && pT0.p == far_sao.half_b.p && far_sao.blur1_frame == frame)
    pass = Blur2;

  if (pass == None)
    return false;

  // The game's own half-size pass
  _D3D11_Draw_Original (pDevCtx, VertexCount, StartVertexLocation);

  // Save what the full-size pass changes
  D3D11_VIEWPORT viewports [D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = { };
  UINT           num_viewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  pDevCtx->RSGetViewports (&num_viewports, viewports);

  SK_ComPtr <ID3D11Buffer> pVSCB12, pPSCB12;
  pDevCtx->VSGetConstantBuffers (12, 1, &pVSCB12.p);
  pDevCtx->PSGetConstantBuffers (12, 1, &pPSCB12.p);

  ID3D11RenderTargetView*   pOutRTV = nullptr;
  ID3D11ShaderResourceView* pInSRV  = nullptr;

  switch (pass)
  {
    case SAO:   pOutRTV = far_sao.twin_rtv [0].p; pInSRV = far_sao.full_depth.p;  far_sao.sao_frame   = frame; break;
    case Blur1: pOutRTV = far_sao.twin_rtv [1].p; pInSRV = far_sao.twin_srv [0].p; far_sao.blur1_frame = frame; break;
    case Blur2: pOutRTV = far_sao.full_ao_rtv.p;  pInSRV = far_sao.twin_srv [1].p; far_sao.blur2_frame = frame; break;
    default: break;
  }

  pDevCtx->OMSetRenderTargets   (1, &pOutRTV, pDSV.p);
  pDevCtx->PSSetShaderResources (0, 1, &pInSRV);
  pDevCtx->RSSetViewports       (1, &far_sao.full_vp);
  pDevCtx->VSSetConstantBuffers (12, 1, &far_sao.full_cb12.p);

  if (pass == SAO)
    pDevCtx->PSSetConstantBuffers (12, 1, &far_sao.full_cb12.p);

  _D3D11_Draw_Original (pDevCtx, VertexCount, StartVertexLocation);

  // Restore the game's state
  pDevCtx->PSSetConstantBuffers (12, 1, &pPSCB12.p);
  pDevCtx->VSSetConstantBuffers (12, 1, &pVSCB12.p);
  pDevCtx->RSSetViewports       (num_viewports, viewports);
  pDevCtx->PSSetShaderResources (0, 1, &pSRV0.p);
  pDevCtx->OMSetRenderTargets   (1, &pRTV.p, pDSV.p);

  return true;
}

// Sun shadows with MSAA
//
//  The game draws its sun shadow mask (how lit each pixel is) with one full-screen
//    quad into a multisampled R8G8B8A8 target. The quad reads depth that was resolved
//      by averaging, so it computes one value per pixel, which then lights the samples
//        of an object's edge and of whatever is behind it alike, from a depth between
//          both. Wherever one of them is lit and the other is in shadow, the edge gets
//            bright and dark dots.
//
//  FAR draws the quad once with sample 0's depth for all samples, then again for
//    each other sample at edges only (pixels whose samples are at different depths),
//      each time with that sample's depth and writing only that sample (blend sample
//        mask). The sample depths are copied out of the multisampled depth the game
//          resolved. The game then resolves the mask as before.
//
//  The quad is only drawn where the game's stencil test passes, and increments the
//    stencil there. Edges are marked in bit 7 of a copy of the game's depth-stencil
//      buffer, made before the quad and only where the game's test passes, and the
//        quads for the other samples test that copy, so the game's stencil is only
//          changed by the first quad, as before.
//
//  If the game's quad tested depth, every sample is drawn at every pixel instead
//    (much slower).
//
struct far_msaa_shadow_s {
  // The game's resolves of multisampled R32_FLOAT depth: destination -> source
  struct resolve_s {
    SK_ComPtr <ID3D11Resource>         dst;
    SK_ComPtr <ID3D11Resource>         src;
  } resolves [4];
  int next_resolve = 0;

  SK_ComPtr <ID3D11Texture2D>          msaa_depth;  // source of the depth the mask reads
  SK_ComPtr <ID3D11ShaderResourceView> msaa_srv;
  SK_ComPtr <ID3D11Texture2D>          sample_tex;  // one sample of it
  SK_ComPtr <ID3D11RenderTargetView>   sample_rtv;
  SK_ComPtr <ID3D11ShaderResourceView> sample_srv;
  SK_ComPtr <ID3D11Resource>           game_ds;     // the game's depth-stencil buffer
  SK_ComPtr <ID3D11Texture2D>          edge_tex;    // copy of it, bit 7 of stencil: edges
  SK_ComPtr <ID3D11DepthStencilView>   edge_dsv;
  UINT                                 samples = 0;
  UINT                                 width   = 0;
  UINT                                 height  = 0;

  SK_ComPtr <ID3D11VertexShader>       vs;
  SK_ComPtr <ID3D11PixelShader>        copy_ps;     // one sample's depth
  SK_ComPtr <ID3D11PixelShader>        edge_ps;     // discards all but edges
  SK_ComPtr <ID3D11Buffer>             cb;          // sample index
  SK_ComPtr <ID3D11DepthStencilState>  edge_test;   // bit 7 of stencil set
  SK_ComPtr <ID3D11DepthStencilState>  game_dss;    // the game's state for the quad,
  SK_ComPtr <ID3D11DepthStencilState>  edge_mark;   //   and that test setting bit 7

  bool resources_failed = false;
  bool logged_fallback  = false;
} static far_msaa_shadow;

// Slots for FAR's shaders, far above anything the game uses; saved and restored
static constexpr UINT FAR_MSAA_SHADOW_SRV_SLOT = 120;
static constexpr UINT FAR_MSAA_SHADOW_CB_SLOT  = 13;

static D3D11_ResolveSubresource_pfn _D3D11_ResolveSubresource_Original = nullptr;

__declspec (noinline)
void
WINAPI
SK_FAR_ResolveSubresource (
  _In_ ID3D11DeviceContext *This,
  _In_ ID3D11Resource      *pDstResource,
  _In_ UINT                 DstSubresource,
  _In_ ID3D11Resource      *pSrcResource,
  _In_ UINT                 SrcSubresource,
  _In_ DXGI_FORMAT          Format )
{
  if ( Format == DXGI_FORMAT_R32_FLOAT && DstSubresource == 0 && SrcSubresource == 0 &&
       pDstResource != nullptr && pSrcResource != nullptr )
  {
    auto& state = far_msaa_shadow;

    bool known = false;

    for ( auto& resolve : state.resolves )
    {
      if (resolve.dst.p == pDstResource)
      {
        if (resolve.src.p != pSrcResource)
            resolve.src = pSrcResource;

        known = true;
        break;
      }
    }

    if (! known)
    {
      auto& resolve = state.resolves [state.next_resolve];
      state.next_resolve = (state.next_resolve + 1) % _countof (state.resolves);

      resolve.dst = pDstResource;
      resolve.src = pSrcResource;
    }
  }

  _D3D11_ResolveSubresource_Original ( This, pDstResource, DstSubresource,
                                             pSrcResource, SrcSubresource, Format );
}

static bool
SK_FAR_CreateMSAAShadowShaders (ID3D11Device* pDev)
{
  auto& state = far_msaa_shadow;

  if (state.edge_test.p != nullptr)
    return true;

  if (state.resources_failed)
    return false;

  state.resources_failed = true;

  static constexpr char hlsl [] =
    "Texture2DMS <float> depth : register (t120);                                 \n"
    "cbuffer sample_cb         : register (b13) { uint sample_index; uint3 pad; }; \n"
    "                                                                              \n"
    "float4 vs (uint id : SV_VertexID) : SV_Position                               \n"
    "{                                                                             \n"
    "  float2 uv = float2 ((id << 1) & 2, id & 2);                                 \n"
    "  return float4 (uv * float2 (2, -2) + float2 (-1, 1), 0, 1);                 \n"
    "}                                                                             \n"
    "                                                                              \n"
    "float copy_ps (float4 pos : SV_Position) : SV_Target                          \n"
    "{                                                                             \n"
    "  return depth.Load (int2 (pos.xy), sample_index);                            \n"
    "}                                                                             \n"
    "                                                                              \n"
    "// Samples of one surface differ a little too; 2% apart is a different one    \n"
    "void edge_ps (float4 pos : SV_Position)                                       \n"
    "{                                                                             \n"
    "  uint w, h, n;                                                               \n"
    "  depth.GetDimensions (w, h, n);                                              \n"
    "                                                                              \n"
    "  float lo = depth.Load (int2 (pos.xy), 0), hi = lo;                          \n"
    "                                                                              \n"
    "  for (uint i = 1; i < n; ++i)                                                \n"
    "  {                                                                           \n"
    "    float d = depth.Load (int2 (pos.xy), i);                                  \n"
    "    lo = min (lo, d);                                                         \n"
    "    hi = max (hi, d);                                                         \n"
    "  }                                                                           \n"
    "                                                                              \n"
    "  if (hi - lo <= 0.02 * max (abs (hi), abs (lo)))                             \n"
    "    discard;                                                                  \n"
    "}                                                                             \n";

  SK_ComPtr <ID3DBlob> vs_code, copy_code, edge_code, errors;

  if ( FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_MSAAShadow", nullptr, nullptr,
                                 "vs",      "vs_5_0", 0, 0, &vs_code.p,   &errors.p)) ||
       FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_MSAAShadow", nullptr, nullptr,
                                 "copy_ps", "ps_5_0", 0, 0, &copy_code.p, &errors.p)) ||
       FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_MSAAShadow", nullptr, nullptr,
                                 "edge_ps", "ps_5_0", 0, 0, &edge_code.p, &errors.p)) )
  {
    SK_LOG0 ( ( L"Could not compile the MSAA shadow shaders: %hs",
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "no compiler" ), L"FAR PlugIn" );
    return false;
  }

  D3D11_BUFFER_DESC cb_desc = { 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };

  // Edges: bit 7 of stencil set (ref 80h)
  D3D11_DEPTH_STENCIL_DESC test_desc = { };
  test_desc.DepthEnable                  = FALSE;
  test_desc.DepthWriteMask               = D3D11_DEPTH_WRITE_MASK_ZERO;
  test_desc.DepthFunc                    = D3D11_COMPARISON_ALWAYS;
  test_desc.StencilEnable                = TRUE;
  test_desc.StencilReadMask              = 0x80;
  test_desc.StencilWriteMask             = 0;
  test_desc.FrontFace.StencilFunc        = D3D11_COMPARISON_EQUAL;
  test_desc.FrontFace.StencilPassOp      = D3D11_STENCIL_OP_KEEP;
  test_desc.FrontFace.StencilFailOp      = D3D11_STENCIL_OP_KEEP;
  test_desc.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
  test_desc.BackFace                     = test_desc.FrontFace;

  if ( FAILED (pDev->CreateVertexShader     (vs_code->GetBufferPointer   (), vs_code->GetBufferSize   (), nullptr, &state.vs.p))      ||
       FAILED (pDev->CreatePixelShader      (copy_code->GetBufferPointer (), copy_code->GetBufferSize (), nullptr, &state.copy_ps.p)) ||
       FAILED (pDev->CreatePixelShader      (edge_code->GetBufferPointer (), edge_code->GetBufferSize (), nullptr, &state.edge_ps.p)) ||
       FAILED (pDev->CreateBuffer           (&cb_desc,   nullptr, &state.cb.p))        ||
       FAILED (pDev->CreateDepthStencilState (&test_desc,          &state.edge_test.p)) )
  {
    state.vs.Release        ();
    state.copy_ps.Release   ();
    state.edge_ps.Release   ();
    state.cb.Release        ();
    state.edge_test.Release ();

    SK_LOG0 ( ( L"Could not create the MSAA shadow shaders" ), L"FAR PlugIn" );
    return false;
  }

  state.resources_failed = false;

  return true;
}

// Called at a draw that might be the shadow mask; true if it was drawn here
static bool
SK_FAR_DrawMSAAShadowMask ( ID3D11DeviceContext *pDevCtx,
                            UINT                 VertexCount,
                            UINT                 StartVertexLocation )
{
  auto& state = far_msaa_shadow;

  if (pDevCtx->GetType () != D3D11_DEVICE_CONTEXT_IMMEDIATE)
    return false;

  ID3D11RenderTargetView* pRTVs [D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = { };
  SK_ComPtr <ID3D11DepthStencilView> pDSV;

  pDevCtx->OMGetRenderTargets (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pRTVs, &pDSV.p);

  SK_ComPtr <ID3D11RenderTargetView> rtvs [D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];

  for ( UINT i = 0 ; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT ; ++i )
    rtvs [i].Attach (pRTVs [i]);

  if (rtvs [0].p == nullptr || rtvs [1].p != nullptr)
    return false;

  SK_ComPtr <ID3D11Resource> pRT;
  rtvs [0]->GetResource (&pRT.p);

  D3D11_TEXTURE2D_DESC rt_desc = { };

  if ( (! SK_FAR_GetTex2DDesc (pRT.p, &rt_desc)) || rt_desc.SampleDesc.Count < 2 ||
       ( rt_desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
         rt_desc.Format != DXGI_FORMAT_R8G8B8A8_TYPELESS ) )
    return false;

  // Which of the bound textures is resolved depth, from a source with as many samples?
  ID3D11ShaderResourceView* pSRVs [16] = { };
  pDevCtx->PSGetShaderResources (0, 16, pSRVs);

  SK_ComPtr <ID3D11ShaderResourceView> srvs [16];

  for ( UINT i = 0 ; i < 16 ; ++i )
    srvs [i].Attach (pSRVs [i]);

  UINT                       depth_slot = UINT_MAX;
  SK_ComPtr <ID3D11Resource> pMSAADepth;

  for ( UINT i = 0 ; i < 16 && depth_slot == UINT_MAX ; ++i )
  {
    if (srvs [i].p == nullptr)
      continue;

    SK_ComPtr <ID3D11Resource> pTex;
    srvs [i]->GetResource (&pTex.p);

    for ( const auto& resolve : state.resolves )
    {
      if (resolve.dst.p != nullptr && resolve.dst.p == pTex.p)
      {
        D3D11_TEXTURE2D_DESC src_desc = { };

        if ( SK_FAR_GetTex2DDesc (resolve.src.p, &src_desc) &&
             src_desc.SampleDesc.Count == rt_desc.SampleDesc.Count &&
             src_desc.Width  == rt_desc.Width  && src_desc.Height == rt_desc.Height &&
             (src_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0 )
        {
          depth_slot = i;
          pMSAADepth = resolve.src;
        }

        break;
      }
    }
  }

  if (depth_slot == UINT_MAX)
    return false;

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  if (pDev.p == nullptr || ! SK_FAR_CreateMSAAShadowShaders (pDev.p))
    return false;

  // (Re)create the sample copy and edge stencil when the game's depth changes
  if (state.msaa_depth.p != pMSAADepth.p)
  {
    auto release = [&]
    {
      state.msaa_srv.Release   ();
      state.sample_srv.Release ();
      state.sample_rtv.Release ();
      state.sample_tex.Release ();
      state.msaa_depth.Release ();
    };

    release ();

    D3D11_TEXTURE2D_DESC tex_desc = { };
    tex_desc.Width            = rt_desc.Width;
    tex_desc.Height           = rt_desc.Height;
    tex_desc.MipLevels        = 1;
    tex_desc.ArraySize        = 1;
    tex_desc.Format           = DXGI_FORMAT_R32_FLOAT;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.Usage            = D3D11_USAGE_DEFAULT;
    tex_desc.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    D3D11_SHADER_RESOURCE_VIEW_DESC msaa_srv_desc = { };
    msaa_srv_desc.Format        = DXGI_FORMAT_R32_FLOAT;
    msaa_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;

    if ( FAILED (pDev->CreateShaderResourceView (pMSAADepth.p, &msaa_srv_desc, &state.msaa_srv.p))   ||
         FAILED (pDev->CreateTexture2D          (&tex_desc,  nullptr,          &state.sample_tex.p)) ||
         FAILED (pDev->CreateRenderTargetView   (state.sample_tex.p, nullptr,  &state.sample_rtv.p)) ||
         FAILED (pDev->CreateShaderResourceView (state.sample_tex.p, nullptr,  &state.sample_srv.p)) )
    {
      release ();

      return false;
    }

    state.msaa_depth = static_cast <ID3D11Texture2D *> (pMSAADepth.p);
    state.samples    = rt_desc.SampleDesc.Count;
    state.width      = rt_desc.Width;
    state.height     = rt_desc.Height;

    SK_LOG0 ( ( L"Per-sample sun shadows: %lux%lu, %lu samples",
                  state.width, state.height, state.samples ), L"FAR PlugIn" );
  }

  // Save what FAR's passes change
  SK_ComPtr <ID3D11BlendState>        pBlend;
  FLOAT                               blend_factor [4] = { };
  UINT                                sample_mask      = 0;
  pDevCtx->OMGetBlendState (&pBlend.p, blend_factor, &sample_mask);

  SK_ComPtr <ID3D11DepthStencilState> pDepthState;
  UINT                                stencil_ref = 0;
  pDevCtx->OMGetDepthStencilState (&pDepthState.p, &stencil_ref);

  // Edges only if the game's quad does not test depth, and FAR can copy its stencil
  D3D11_DEPTH_STENCIL_DESC game_ds_desc = { };
                           game_ds_desc.DepthEnable = TRUE; // the default state

  if (pDepthState.p != nullptr)
      pDepthState->GetDesc (&game_ds_desc);

  bool edges_only = (! game_ds_desc.DepthEnable);

  if (edges_only && game_ds_desc.StencilEnable && pDSV.p == nullptr)
      edges_only = false;

  // A copy of the game's depth-stencil buffer for the edge bit
  if (edges_only && pDSV.p != nullptr)
  {
    SK_ComPtr <ID3D11Resource> pDS;
    pDSV->GetResource (&pDS.p);

    if (state.game_ds.p != pDS.p)
    {
      state.edge_dsv.Release ();
      state.edge_tex.Release ();
      state.game_ds.Release  ();

      D3D11_TEXTURE2D_DESC          ds_desc  = { };
      D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc = { };
      pDSV->GetDesc (&dsv_desc);

      if ( (! SK_FAR_GetTex2DDesc (pDS.p, &ds_desc))                             ||
           ds_desc.SampleDesc.Count != rt_desc.SampleDesc.Count                  ||
           FAILED (pDev->CreateTexture2D        (&ds_desc, nullptr,   &state.edge_tex.p)) ||
           FAILED (pDev->CreateDepthStencilView (state.edge_tex.p, &dsv_desc, &state.edge_dsv.p)) )
      {
        state.edge_dsv.Release ();
        state.edge_tex.Release ();
      }

      else
        state.game_ds = pDS;
    }

    if (state.edge_dsv.p == nullptr)
      edges_only = false;
  }

  else if (edges_only)
  {
    // No depth-stencil buffer of the game's: FAR's own, stencil only
    if (state.edge_dsv.p == nullptr || state.game_ds.p != nullptr)
    {
      state.edge_dsv.Release ();
      state.edge_tex.Release ();
      state.game_ds.Release  ();

      D3D11_TEXTURE2D_DESC ds_desc = { };
      ds_desc.Width      = rt_desc.Width;
      ds_desc.Height     = rt_desc.Height;
      ds_desc.MipLevels  = 1;
      ds_desc.ArraySize  = 1;
      ds_desc.Format     = DXGI_FORMAT_D24_UNORM_S8_UINT;
      ds_desc.SampleDesc = rt_desc.SampleDesc;
      ds_desc.Usage      = D3D11_USAGE_DEFAULT;
      ds_desc.BindFlags  = D3D11_BIND_DEPTH_STENCIL;

      if ( FAILED (pDev->CreateTexture2D        (&ds_desc, nullptr,         &state.edge_tex.p)) ||
           FAILED (pDev->CreateDepthStencilView (state.edge_tex.p, nullptr, &state.edge_dsv.p)) )
      {
        state.edge_dsv.Release ();
        state.edge_tex.Release ();
      }
    }

    if (state.edge_dsv.p == nullptr)
      edges_only = false;
  }

  // The game's stencil test, setting bit 7 where it passes (at edges, the others discard)
  if (edges_only && state.game_dss.p != pDepthState.p)
  {
    state.edge_mark.Release ();
    state.game_dss.Release  ();

    D3D11_DEPTH_STENCIL_DESC mark_desc = game_ds_desc;
    mark_desc.DepthEnable      = FALSE;
    mark_desc.DepthWriteMask   = D3D11_DEPTH_WRITE_MASK_ZERO;
    mark_desc.StencilWriteMask = 0x80;

    if (! game_ds_desc.StencilEnable)
    {
      mark_desc.StencilEnable          = TRUE;
      mark_desc.StencilReadMask        = 0xFF;
      mark_desc.FrontFace.StencilFunc  = D3D11_COMPARISON_ALWAYS;
      mark_desc.BackFace.StencilFunc   = D3D11_COMPARISON_ALWAYS;
    }

    for ( auto* face : { &mark_desc.FrontFace, &mark_desc.BackFace } )
    {
      face->StencilPassOp      = D3D11_STENCIL_OP_INVERT;
      face->StencilFailOp      = D3D11_STENCIL_OP_KEEP;
      face->StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
    }

    if (SUCCEEDED (pDev->CreateDepthStencilState (&mark_desc, &state.edge_mark.p)))
      state.game_dss = pDepthState;
    else
      edges_only = false;
  }

  if ((! edges_only) && (! state.logged_fallback))
  {
    state.logged_fallback = true;

    SK_LOG0 ( ( L"Cannot draw the sun shadow pass at edges only (depth test: %d); drawing every sample at every pixel",
                  game_ds_desc.DepthEnable ), L"FAR PlugIn" );
  }

  SK_ComPtr <ID3D11RasterizerState>   pRasterState;
  pDevCtx->RSGetState (&pRasterState.p);

  D3D11_VIEWPORT viewports [D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = { };
  UINT           num_viewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  pDevCtx->RSGetViewports (&num_viewports, viewports);

  SK_ComPtr <ID3D11InputLayout>       pLayout;
  D3D11_PRIMITIVE_TOPOLOGY            topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  pDevCtx->IAGetInputLayout       (&pLayout.p);
  pDevCtx->IAGetPrimitiveTopology (&topology);

  SK_ComPtr <ID3D11VertexShader>      pVS;
  SK_ComPtr <ID3D11PixelShader>       pPS;
  pDevCtx->VSGetShader (&pVS.p, nullptr, nullptr);
  pDevCtx->PSGetShader (&pPS.p, nullptr, nullptr);

  SK_ComPtr <ID3D11ShaderResourceView> pOurSlotSRV;
  SK_ComPtr <ID3D11Buffer>             pOurSlotCB;
  pDevCtx->PSGetShaderResources (FAR_MSAA_SHADOW_SRV_SLOT, 1, &pOurSlotSRV.p);
  pDevCtx->PSGetConstantBuffers (FAR_MSAA_SHADOW_CB_SLOT,  1, &pOurSlotCB.p);

  const D3D11_VIEWPORT full_vp = { 0.0f, 0.0f, static_cast <float> (state.width),
                                               static_cast <float> (state.height), 0.0f, 1.0f };

  ID3D11ShaderResourceView* pNoSRV = nullptr;

  // Sets up one of FAR's full-screen passes
  auto beginOurPass = [&] ( ID3D11RenderTargetView*  pOutRTV, ID3D11DepthStencilView* pOutDSV,
                            ID3D11DepthStencilState* pDSS,    UINT                    ref,
                            ID3D11PixelShader*       pOurPS )
  {
    pDevCtx->PSSetShaderResources   (depth_slot, 1, &pNoSRV);
    pDevCtx->OMSetRenderTargets     (pOutRTV != nullptr ? 1 : 0, &pOutRTV, pOutDSV);
    pDevCtx->OMSetBlendState        (nullptr, nullptr, 0xFFFFFFFF);
    pDevCtx->OMSetDepthStencilState (pDSS, ref);
    pDevCtx->RSSetState             (nullptr);
    pDevCtx->RSSetViewports         (1, &full_vp);
    pDevCtx->IASetInputLayout       (nullptr);
    pDevCtx->IASetPrimitiveTopology (D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    pDevCtx->VSSetShader            (state.vs.p, nullptr, 0);
    pDevCtx->PSSetShader            (pOurPS,     nullptr, 0);
    pDevCtx->PSSetShaderResources   (FAR_MSAA_SHADOW_SRV_SLOT, 1, &state.msaa_srv.p);
    pDevCtx->PSSetConstantBuffers   (FAR_MSAA_SHADOW_CB_SLOT,  1, &state.cb.p);
  };

  // Draws the game's quad for the samples in mask, from the sample depth copy
  auto drawGamePass = [&] (UINT mask, bool at_edges)
  {
    pDevCtx->PSSetShaderResources   (FAR_MSAA_SHADOW_SRV_SLOT, 1, &pOurSlotSRV.p);
    pDevCtx->PSSetConstantBuffers   (FAR_MSAA_SHADOW_CB_SLOT,  1, &pOurSlotCB.p);
    pDevCtx->PSSetShader            (pPS.p, nullptr, 0);
    pDevCtx->VSSetShader            (pVS.p, nullptr, 0);
    pDevCtx->IASetPrimitiveTopology (topology);
    pDevCtx->IASetInputLayout       (pLayout.p);
    pDevCtx->RSSetViewports         (num_viewports, viewports);
    pDevCtx->RSSetState             (pRasterState.p);

    if (at_edges)
      pDevCtx->OMSetDepthStencilState (state.edge_test.p, 0x80);
    else
      pDevCtx->OMSetDepthStencilState (pDepthState.p, stencil_ref);

    pDevCtx->OMSetBlendState        (pBlend.p, blend_factor, sample_mask & mask);
    pDevCtx->OMSetRenderTargets     (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pRTVs,
                                       at_edges ? state.edge_dsv.p : pDSV.p);
    pDevCtx->PSSetShaderResources   (depth_slot, 1, &state.sample_srv.p);

    _D3D11_Draw_Original (pDevCtx, VertexCount, StartVertexLocation);
  };

  auto copySample = [&] (UINT sample)
  {
    const UINT cb_data [4] = { sample, 0, 0, 0 };
    pDevCtx->UpdateSubresource (state.cb.p, 0, nullptr, cb_data, 0, 0);

    beginOurPass (state.sample_rtv.p, nullptr, nullptr, 0, state.copy_ps.p);
    _D3D11_Draw_Original (pDevCtx, 3, 0);
  };

  if (edges_only)
  {
    // Mark edges, in a copy of the game's stencil made before its quad changes it
    if (state.game_ds.p != nullptr)
      pDevCtx->CopyResource (state.edge_tex.p, state.game_ds.p);
    else
      pDevCtx->ClearDepthStencilView (state.edge_dsv.p, D3D11_CLEAR_STENCIL, 1.0f, 0);

    beginOurPass (nullptr, state.edge_dsv.p, state.edge_mark.p, stencil_ref, state.edge_ps.p);
    _D3D11_Draw_Original (pDevCtx, 3, 0);

    // Every sample from sample 0's depth, then the other samples at edges
    copySample   (0);
    drawGamePass (0xFFFFFFFF, false);

    for ( UINT sample = 1 ; sample < state.samples ; ++sample )
    {
      copySample   (sample);
      drawGamePass (1u << sample, true);
    }
  }

  else
  {
    for ( UINT sample = 0 ; sample < state.samples ; ++sample )
    {
      copySample   (sample);
      drawGamePass (1u << sample, false);
    }
  }

  // Restore the game's state
  pDevCtx->OMSetDepthStencilState (pDepthState.p, stencil_ref);
  pDevCtx->OMSetRenderTargets     (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pRTVs, pDSV.p);
  pDevCtx->PSSetShaderResources   (depth_slot, 1, &srvs [depth_slot].p);
  pDevCtx->OMSetBlendState        (pBlend.p, blend_factor, sample_mask);

  return true;
}

// Sun shafts (2021 release): one full-screen pass ray marches from the camera through each
//   of the four shadow cascades, in Near_Far_Stepnum [c].z steps (4 to 12), offset per pixel
//     by a 4x4 dither pattern, and adds up the light of every lit step. So few steps leave
//       the shafts blocky. FAR draws it with its own copy of the game's shader (identical
//         output with SHAFT_STEPS 1) that takes SHAFT_STEPS times the steps, and divides the
//           light of each by as much, so the brightness stays the same.
//
//  The ray march tests a 1024x1024 copy of the shadow atlas, with the closest depth of
//    each 2x2 texels of the game's 2048x2048 atlas. With a larger atlas (ShadowScale),
//      the game's shader still reads 2x2 texels, which then covers only the top left of
//        the atlas, and the shafts are tested against the wrong shadows (they appear in
//          the wrong places, e.g. through walls instead of through the windows). FAR draws
//            that copy with a shader that takes the closest depth of all texels under each.
static constexpr uint32_t FAR_SUN_SHAFT_PS_CRC        = 0x7deed2c5;
static constexpr uint32_t FAR_SUN_SHAFT_SHADOW_PS_CRC = 0x15f4d575;

struct far_sun_shafts_s {
  SK_ComPtr <ID3D11PixelShader> ps     [4]; // 1x, 2x, 4x, 8x steps; only 2x - 8x are used
  bool                          failed [4] = { };

  SK_ComPtr <ID3D11PixelShader> min_ps;     // the shadow atlas copy
  bool                          min_failed = false;
} static far_sun_shafts;

// The CRC32C Special K gave the shader bound to the pixel shader stage, 0 if none
static uint32_t
SK_FAR_GetBoundPSCrc (ID3D11DeviceContext* pDevCtx, SK_ComPtr <ID3D11PixelShader>& pPS)
{
  pDevCtx->PSGetShader (&pPS.p, nullptr, nullptr);

  uint32_t crc  = 0;
  UINT     size = sizeof (crc);

  if ( pPS.p == nullptr ||
       FAILED (pPS->GetPrivateData (SKID_D3D11KnownShaderCrc32c, &size, &crc)) ||
       size != sizeof (crc) )
    return 0;

  return crc;
}

static ID3D11PixelShader*
SK_FAR_GetShaftShadowMinShader (ID3D11Device* pDev)
{
  auto& state = far_sun_shafts;

  if (state.min_ps.p != nullptr || state.min_failed)
    return state.min_ps.p;

  state.min_failed = true;

  static constexpr char hlsl [] =
    "cbuffer HPixel_Buffer : register (b12) { float4 g_TargetUvParam; }                      \n"
    "Texture2D g_TexShadow : register (t6);                                                  \n"
    "                                                                                        \n"
    "float main (float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target                \n"
    "{                                                                                       \n"
    "  uint w, h;                                                                            \n"
    "  g_TexShadow.GetDimensions (w, h);                                                     \n"
    "                                                                                        \n"
    "  const uint2 block = max (uint2 (w, h) / (uint2)g_TargetUvParam.zw, 1);                \n"
    "  const int2  base  = (int2)floor (uv * g_TargetUvParam.zw) * block;                    \n"
    "                                                                                        \n"
    "  float closest = g_TexShadow.Load (int3 (base, 0)).x;                                  \n"
    "                                                                                        \n"
    "  [loop] for (uint y = 0; y < block.y; ++y)                                             \n"
    "  [loop] for (uint x = 0; x < block.x; ++x)                                             \n"
    "    closest = min (closest, g_TexShadow.Load (int3 (base + int2 (x, y), 0)).x);         \n"
    "                                                                                        \n"
    "  return closest;                                                                       \n"
    "}                                                                                       \n";

  SK_ComPtr <ID3DBlob> code, errors;

  if (FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_SunShaftShadow", nullptr, nullptr,
                                "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)))
  {
    SK_LOG0 ( ( L"Could not compile the sun shaft shadow shader: %hs",
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "no compiler" ), L"FAR PlugIn" );
    return nullptr;
  }

  if (FAILED (pDev->CreatePixelShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &state.min_ps.p)))
  {
    SK_LOG0 ( ( L"Could not create the sun shaft shadow shader" ), L"FAR PlugIn" );
    return nullptr;
  }

  state.min_failed = false;

  return state.min_ps.p;
}

// Called at a 24-index draw; true if it was the sun shafts' shadow atlas copy and drawn here
static bool
SK_FAR_DrawShaftShadowMin ( ID3D11DeviceContext *pDevCtx,
                            UINT                 IndexCount,
                            UINT                 StartIndexLocation,
                            INT                  BaseVertexLocation )
{
  SK_ComPtr <ID3D11PixelShader> pPS;

  if (SK_FAR_GetBoundPSCrc (pDevCtx, pPS) != FAR_SUN_SHAFT_SHADOW_PS_CRC)
    return false;

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  ID3D11PixelShader* pOurPS =
    SK_FAR_GetShaftShadowMinShader (pDev.p);

  if (pOurPS == nullptr)
    return false;

  pDevCtx->PSSetShader         (pOurPS, nullptr, 0);
  _D3D11_DrawIndexed_Original  (pDevCtx, IndexCount, StartIndexLocation, BaseVertexLocation);
  pDevCtx->PSSetShader         (pPS.p,  nullptr, 0);

  return true;
}

static ID3D11PixelShader*
SK_FAR_GetSunShaftShader (ID3D11Device* pDev, int steps)
{
  const int idx = (steps >= 8) ? 3 : (steps >= 4) ? 2 : (steps >= 2) ? 1 : 0;

  auto& state = far_sun_shafts;

  if (state.ps [idx].p != nullptr || state.failed [idx])
    return state.ps [idx].p;

  state.failed [idx] = true;

  static constexpr char hlsl [] =
    "cbuffer SceneBuffer            : register (b0)  { float4 Scene [16]; }                      \n"
    "cbuffer CB                     : register (b8)  { float4 Near_Far_Stepnum [4];              \n"
    "                                                  float4 LightColor       [4];              \n"
    "                                                  float4 LightDirView_Range15;              \n"
    "                                                  float4 ScatterParam_Range7; }             \n"
    "cbuffer ShadowView_Buffer      : register (b10) { float4 ShadowView [23]; }                 \n"
    "cbuffer HPixel_Buffer          : register (b12) { float4 g_TargetUvParam; }                 \n"
    "cbuffer CamParam_HPixel_Buffer : register (b13) { float4 g_CameraParam; }                   \n"
    "                                                                                            \n"
    "SamplerState g_Z_TexSampler        : register (s6);                                         \n"
    "SamplerState g_Shadow_TexSampler   : register (s11);                                        \n"
    "SamplerState g_Particle_TexSampler : register (s12);                                        \n"
    "Texture2D    g_Z_Tex               : register (t6);                                         \n"
    "Texture2D    g_Shadow_Tex          : register (t11);                                        \n"
    "Texture2D    g_Particle_Tex        : register (t12);                                        \n"
    "                                                                                            \n"
    "static const float dither [16] = { 0.0,    0.5,    0.125,  0.625,  0.75,   0.25,   0.875,  0.375, \n"
    "                                   0.1875, 0.6875, 0.0625, 0.5625, 0.9375, 0.4375, 0.8125, 0.3125 };\n"
    "                                                                                            \n"
    "// Point at view distance d along the ray: shadow map uv, its depth there, and d            \n"
    "float4 shadow_pos (uint c, float2 ray, float d)                                             \n"
    "{                                                                                           \n"
    "  const float4 view  = float4 (ray * d, -d, 1.0);                                           \n"
    "  const float4 world = float4 (dot (view, Scene [12]), dot (view, Scene [13]),              \n"
    "                               dot (view, Scene [14]), 1.0);                                \n"
    "  const float3 clip  = float3 (dot (world, ShadowView [c * 4 + 7]),                         \n"
    "                               dot (world, ShadowView [c * 4 + 8]),                         \n"
    "                               dot (world, ShadowView [c * 4 + 9]));                        \n"
    "  return float4 (clip.xy * float2 (0.5, -0.5) + 0.5, clip.z, d);                            \n"
    "}                                                                                           \n"
    "                                                                                            \n"
    "bool outside (float2 uv) { return any (uv < 0.0) || any (uv > 1.0); }                       \n"
    "                                                                                            \n"
    "float particle (float d)                                                                    \n"
    "{                                                                                           \n"
    "  return g_Particle_Tex.SampleLevel (g_Particle_TexSampler,                                 \n"
    "           float2 (d * LightDirView_Range15.w, 0.0), 0).x;                                  \n"
    "}                                                                                           \n"
    "                                                                                            \n"
    "float4 main (float4 pos : SV_Position, float2 uv_in : TEXCOORD0) : SV_Target                \n"
    "{                                                                                           \n"
    "  const float2 uv    = uv_in - (0.25 / g_TargetUvParam.zw) * Near_Far_Stepnum [0].w;        \n"
    "  const float  depth = g_Z_Tex.Sample (g_Z_TexSampler, uv).x * g_CameraParam.y              \n"
    "                                                              + g_CameraParam.x;            \n"
    "  const uint   count = (uint)LightColor [0].w;                                              \n"
    "                                                                                            \n"
    "  const float2 ray = float2 ((uv.x * 2.0 - 1.0) / Scene [4].x,                              \n"
    "                             (1.0 - uv.y * 2.0) / Scene [5].y);                             \n"
    "  const int2   px  = (int2)(uv * g_TargetUvParam.zw);                                       \n"
    "  const float  jit = dither [((px.y & 3) << 2) | (px.x & 3)];                               \n"
    "                                                                                            \n"
    "  const float3 dir   = normalize (float3 (ray, -1.0));                                      \n"
    "  const float  phase = ScatterParam_Range7.x /                                              \n"
    "    pow (abs (dot (dir, LightDirView_Range15.xyz) * ScatterParam_Range7.z                   \n"
    "                                                  + ScatterParam_Range7.y), 1.5);           \n"
    "                                                                                            \n"
    "  float3 light = 0.0;                                                                       \n"
    "                                                                                            \n"
    "  [loop]                                                                                    \n"
    "  for (uint c = 0; c < count; ++c)                                                          \n"
    "  {                                                                                         \n"
    "    const float4 a     = shadow_pos (c, ray, Near_Far_Stepnum [c].x);                       \n"
    "    const float4 b     = shadow_pos (c, ray, Near_Far_Stepnum [c].y);                       \n"
    "    const float4 step  = (b - a) / (Near_Far_Stepnum [c].z * SHAFT_STEPS);                  \n"
    "    const float  limit = min (depth, Near_Far_Stepnum [c].y) - 0.1;                         \n"
    "    const float2 tile  = float2 (c & 1, c >> 1) * 0.5;                                      \n"
    "                                                                                            \n"
    "    float4 p   = a + jit * step;                                                            \n"
    "    float  sum = 0.0;                                                                       \n"
    "                                                                                            \n"
    "    if (p.w < limit)                                                                        \n"
    "    {                                                                                       \n"
    "      // Shadowed steps add nothing; past the edge of the cascade, all are lit              \n"
    "      [loop]                                                                                \n"
    "      while (p.w < limit && ! outside (p.xy))                                               \n"
    "      {                                                                                     \n"
    "        if (p.z < g_Shadow_Tex.SampleLevel (g_Shadow_TexSampler, p.xy * 0.5 + tile, 0).x)   \n"
    "          sum += particle (p.w);                                                            \n"
    "        p += step;                                                                          \n"
    "      }                                                                                     \n"
    "                                                                                            \n"
    "      [loop]                                                                                \n"
    "      for (float d = p.w; d < limit; d += step.w)                                           \n"
    "        sum += particle (d);                                                                \n"
    "    }                                                                                       \n"
    "                                                                                            \n"
    "    light += sum * phase * LightColor [c].xyz / SHAFT_STEPS;                                \n"
    "  }                                                                                         \n"
    "                                                                                            \n"
    "  return float4 (light, 0.0);                                                               \n"
    "}                                                                                           \n";

  const char* const        scale [4] = { "1", "2", "4", "8" };
  const D3D_SHADER_MACRO defines [2] = { { "SHAFT_STEPS", scale [idx] }, { nullptr, nullptr } };

  SK_ComPtr <ID3DBlob> code, errors;

  if (FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_SunShafts", defines, nullptr,
                                "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)))
  {
    SK_LOG0 ( ( L"Could not compile the sun shaft shader: %hs",
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "no compiler" ), L"FAR PlugIn" );
    return nullptr;
  }

  if (FAILED (pDev->CreatePixelShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &state.ps [idx].p)))
  {
    SK_LOG0 ( ( L"Could not create the sun shaft shader" ), L"FAR PlugIn" );
    return nullptr;
  }

  state.failed [idx] = false;

  return state.ps [idx].p;
}

// Called at a full-screen draw; true if it was the sun shafts and drawn here
static bool
SK_FAR_DrawSunShafts ( ID3D11DeviceContext *pDevCtx,
                       UINT                 VertexCount,
                       UINT                 StartVertexLocation )
{
  SK_ComPtr <ID3D11PixelShader> pPS;

  if (SK_FAR_GetBoundPSCrc (pDevCtx, pPS) != FAR_SUN_SHAFT_PS_CRC)
    return false;

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  ID3D11PixelShader* pOurPS =
    SK_FAR_GetSunShaftShader (pDev.p, __FAR_ShaftSteps);

  if (pOurPS == nullptr)
    return false;

  pDevCtx->PSSetShader  (pOurPS, nullptr, 0);
  _D3D11_Draw_Original  (pDevCtx, VertexCount, StartVertexLocation);
  pDevCtx->PSSetShader  (pPS.p,  nullptr, 0);

  return true;
}

// Sun shadow casters cut out of their texture (leaves, grass, fences) are drawn into the shadow
//   atlas with a pixel shader that discards texels whose alpha is under 0.8, sampled at the mip
//     level the shadow map's texel size picks. The larger a cascade's texels, the blurrier that
//       mip, and the more of a tree's canopy falls under 0.8 and casts nothing. So the canopy's
//         shadow thins out from one cascade to the next, and where the farthest one starts it
//           can end along a line (with a larger last cascade: Sun Shadow Distance, or the Fit fix).
//
//  FAR draws them with a copy of the game's shader that samples the alpha 2 mip levels sharper.
static constexpr uint32_t FAR_LEAF_SHADOW_PS_CRC   = 0x1c00599b;
static constexpr float    FAR_LEAF_SHADOW_MIP_BIAS = -2.0f;

struct far_leaf_shadow_s {
  SK_ComPtr <ID3D11PixelShader> game_ps;  // the game's, once seen
  SK_ComPtr <ID3D11PixelShader> ps;
  bool                          failed = false;
} static far_leaf_shadow;

static ID3D11PixelShader*
SK_FAR_GetLeafShadowShader (ID3D11Device* pDev)
{
  auto& state = far_leaf_shadow;

  if (state.ps.p != nullptr || state.failed)
    return state.ps.p;

  state.failed = true;

  // The game's shader, but for SampleBias
  static constexpr char hlsl [] =
    "cbuffer MeshBuffer1 : register (b3) { float4 g_Category; float4 g_UvOffset; }           \n"
    "                                                                                        \n"
    "Texture2D    g_Texture0        : register (t0);                                         \n"
    "SamplerState g_Texture0Sampler : register (s0);                                         \n"
    "                                                                                        \n"
    "float4 main ( float4 pos : SV_POSITION, float2 uv : TEXCOORD0,                          \n"
    "              float4 z   : TEXCOORD1 ) : SV_Target                                      \n"
    "{                                                                                       \n"
    "  if (g_Texture0.SampleBias (g_Texture0Sampler, uv + g_UvOffset.xy, MIP_BIAS).a < 0.8)  \n"
    "    discard;                                                                            \n"
    "                                                                                        \n"
    "  const float slope = min (max (abs (ddy_coarse (z.z)), abs (ddx_coarse (z.z))), 1.0);  \n"
    "                                                                                        \n"
    "  return float4 (z.z - (slope * 0.4 + 0.0001), 0.0, 0.0, 1.0);                          \n"
    "}                                                                                       \n";

  char bias [16] = { };
  snprintf (bias, sizeof (bias), "%.1f", FAR_LEAF_SHADOW_MIP_BIAS);

  const D3D_SHADER_MACRO defines [2] = { { "MIP_BIAS", bias }, { nullptr, nullptr } };

  SK_ComPtr <ID3DBlob> code, errors;

  if (FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_LeafShadow", defines, nullptr,
                                "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)))
  {
    SK_LOG0 ( ( L"Could not compile the leaf shadow shader: %hs",
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "no compiler" ), L"FAR PlugIn" );
    return nullptr;
  }

  if (FAILED (pDev->CreatePixelShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &state.ps.p)))
  {
    SK_LOG0 ( ( L"Could not create the leaf shadow shader" ), L"FAR PlugIn" );
    return nullptr;
  }

  state.failed = false;

  return state.ps.p;
}

// Called at every indexed draw; true if it was a cut-out sun shadow caster and drawn here
static bool
SK_FAR_DrawLeafShadow ( ID3D11DeviceContext *pDevCtx,
                        UINT                 IndexCount,
                        UINT                 StartIndexLocation,
                        INT                  BaseVertexLocation )
{
  auto& state = far_leaf_shadow;

  if (state.failed)
    return false;

  SK_ComPtr <ID3D11PixelShader> pPS;

  // Look the shader up by its CRC until it has been seen, then compare pointers
  if (state.game_ps.p == nullptr)
  {
    if (SK_FAR_GetBoundPSCrc (pDevCtx, pPS) != FAR_LEAF_SHADOW_PS_CRC)
      return false;

    state.game_ps = pPS;
  }

  else
  {
    pDevCtx->PSGetShader (&pPS.p, nullptr, nullptr);

    if (pPS.p != state.game_ps.p)
      return false;
  }

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  ID3D11PixelShader* pOurPS =
    SK_FAR_GetLeafShadowShader (pDev.p);

  if (pOurPS == nullptr)
    return false;

  pDevCtx->PSSetShader         (pOurPS, nullptr, 0);
  _D3D11_DrawIndexed_Original  (pDevCtx, IndexCount, StartIndexLocation, BaseVertexLocation);
  pDevCtx->PSSetShader         (pPS.p,  nullptr, 0);

  return true;
}

// The water's pixel shader refracts the scene behind it and splits colour while doing so: it
//   reads red, green and blue from the scene copy at the refracted UV scaled by 1 + k, 1 and
//     1 - k (k up to 0.1). Objects drawn see-through by leaving out pixels in a 2x2 pattern
//       (2B's chair while fishing) put white next to the riverbed at every other pixel, so the
//         three reads land on different parts of the pattern: pink, red, blue and green speckles
//           that move with the waves. And only green's UV is tested against the depth buffer, so
//             red and blue can read objects in front of the water.
//
//  FAR draws it with a copy of the game's shader (tools\water\make_water.py) that averages each
//    channel over the 2x2 texels around its UV, and depth-tests red's and blue's UVs too.
static constexpr uint32_t FAR_WATER_PS_CRC = 0x57fa1827;

struct far_water_s {
  SK_ComPtr <ID3D11PixelShader> game_ps;  // the game's, once seen
  SK_ComPtr <ID3D11PixelShader> ps;
  bool                          failed = false;
} static far_water;

static ID3D11PixelShader*
SK_FAR_GetWaterShader (ID3D11Device* pDev)
{
  auto& state = far_water;

  if (state.ps.p != nullptr || state.failed)
    return state.ps.p;

  state.failed = true;

  static constexpr char hlsl [] =
#include "water.inl"
    ;

  SK_ComPtr <ID3DBlob> code, errors;

  if (FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_Water", nullptr, nullptr,
                                "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)))
  {
    SK_LOG0 ( ( L"Could not compile the water shader: %hs",
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "no compiler" ), L"FAR PlugIn" );
    return nullptr;
  }

  if (FAILED (pDev->CreatePixelShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &state.ps.p)))
  {
    SK_LOG0 ( ( L"Could not create the water shader" ), L"FAR PlugIn" );
    return nullptr;
  }

  state.failed = false;

  return state.ps.p;
}

// Called at every indexed draw; true if it was the water and drawn here
static bool
SK_FAR_DrawWater ( ID3D11DeviceContext *pDevCtx,
                   UINT                 IndexCount,
                   UINT                 StartIndexLocation,
                   INT                  BaseVertexLocation )
{
  auto& state = far_water;

  if (state.failed)
    return false;

  SK_ComPtr <ID3D11PixelShader> pPS;

  // Look the shader up by its CRC until it has been seen, then compare pointers
  if (state.game_ps.p == nullptr)
  {
    if (SK_FAR_GetBoundPSCrc (pDevCtx, pPS) != FAR_WATER_PS_CRC)
      return false;

    state.game_ps = pPS;
  }

  else
  {
    pDevCtx->PSGetShader (&pPS.p, nullptr, nullptr);

    if (pPS.p != state.game_ps.p)
      return false;
  }

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  ID3D11PixelShader* pOurPS =
    SK_FAR_GetWaterShader (pDev.p);

  if (pOurPS == nullptr)
    return false;

  pDevCtx->PSSetShader         (pOurPS, nullptr, 0);
  _D3D11_DrawIndexed_Original  (pDevCtx, IndexCount, StartIndexLocation, BaseVertexLocation);
  pDevCtx->PSSetShader         (pPS.p,  nullptr, 0);

  return true;
}

// HDR (2021+ code). The game's tone mapper (pixel shader 26363039) writes two images: an SDR one,
//   and one for HDR output. Both are colour graded through lookup tables that clamp to 0-1; for
//     bright pixels the HDR one only adds 20% of the scene's raw brightness on top. Its HDR10
//       output (compute shader c539f3f2) then puts 1.0 at 200 nits, and squeezes 1-50 into
//         200 nits to the in-game peak, so highlights hardly rise above 200-300 nits.
//
//  FAR replaces both while the game outputs HDR. Its tone mapper is the game's, but where the
//    curve's input is above 1.0 it scales the graded colour by how much brighter a curve that
//      keeps rising toward the peak is (the same below, with no kink at 1.0). Its output maps
//        linearly, 1.0 = 200 nits as in the game, up to the peak (__FAR_HDRPeak).
static constexpr uint32_t FAR_HDR_TONEMAP_PS_CRC = 0x26363039;
static constexpr uint32_t FAR_HDR_ENCODE_CS_CRC  = 0xc539f3f2;
static constexpr float    FAR_HDR_PAPER_WHITE    = 200.0f; // The game's
static constexpr int      FAR_HDR_GAME_PEAK      = 200;    // At or under it: the game's output
static constexpr int      FAR_HDR_PEAK_DISPLAY   = -1;     // Follow the display's peak
static constexpr int      FAR_HDR_PEAK_MAX       = 4000;

// The peak brightness to use, in nits; 0 for the game's own output
static int
SK_FAR_GetHDRPeak (void)
{
  if (__FAR_HDRPeak != FAR_HDR_PEAK_DISPLAY)
    return __FAR_HDRPeak;

  // The HDR widget's calibrated peak, or the display's reported one
  const float nits =
    SK_GetCurrentRenderBackend ().display_gamut.maxLocalY;

  if (! (nits > 0.0f))
    return 1000; // Unknown

  if (nits <= static_cast <float> (FAR_HDR_GAME_PEAK))
    return 0;

  return std::min (FAR_HDR_PEAK_MAX, static_cast <int> (std::lround (nits)));
}

static D3D11_Dispatch_pfn _D3D11_Dispatch_Original = nullptr;

struct far_hdr_s {
  SK_ComPtr <ID3D11PixelShader>   game_ps, ps;  // The game's, once seen
  SK_ComPtr <ID3D11ComputeShader> game_cs, cs;
  int                             ps_peak  = -1;   // What ours were built for
  int                             cs_peak  = -1;
  bool                            ps_failed = false;
  bool                            cs_failed = false;
  volatile ULONG64                encode_frame = 0; // When the game last wrote HDR10
} static far_hdr;

// The game's white (its 1.0, which its menus use) while it outputs HDR10, in nits; else 0.
//   The game's encode puts it at 200 nits, and so does FAR's.
float
SK_FAR_HDRGameWhiteNits (void)
{
  const ULONG64 frame = ReadULong64Acquire (&far_hdr.encode_frame);

  return (frame != 0 && frame + 2 >= SK_GetFramesDrawn ()) ? FAR_HDR_PAPER_WHITE
                                                           : 0.0f;
}

static const char far_hdr_tonemap_hlsl [] = R"(
cbuffer PSParamBuffer1 : register (b1) { float4 g_ExposureParam; float4 g_Brightness; float4 g_VignettoParam; }

Texture2D    g_Texture0 : register (t0);  SamplerState g_Texture0Sampler : register (s0);
Texture2D    g_Texture1 : register (t1);  SamplerState g_Texture1Sampler : register (s1);
Texture2D    g_Texture2 : register (t2);  SamplerState g_Texture2Sampler : register (s2);
Texture2D    g_Texture3 : register (t3);  SamplerState g_Texture3Sampler : register (s3);

StructuredBuffer <float> g_AverageBrightnessBuffer : register (t5);

float  Curve (float  x) { float  a = x * (x * (2.0 / 3.0) + 1.0); return a / (a + 1.0); }
float3 Curve (float3 x) { float3 a = x * (x * (2.0 / 3.0) + 1.0); return a / (a + 1.0); }

// The same as Curve up to 1.0, then rising toward the peak, with no kink at 1.0
float HDRCurve (float x)
{
  const float peak = PEAK_NITS / PAPER_WHITE;
  const float t    = max (x - 1.0, 0.0) / peak;

  return Curve (x) + (peak - 1.0) * (t * t) / (1.0 + t * t);
}

// 16x16x16 colour grading table: blue in 16 slices across, red across each, green down
float3 Grade (Texture2D lut, SamplerState s, float3 c)
{
  c = saturate (c);

  const float  slice = floor (c.b * 14.9999);
  const float2 uv    = float2 (slice * 0.0625 + c.r * 0.058594 + 0.001953,
                                                 c.g * 0.9375   + 0.03125);

  return lerp ( lut.Sample (s, uv).rgb,
                lut.Sample (s, uv + float2 (0.0625, 0.0)).rgb, c.b * 15.0 - slice );
}

void main ( float4 pos : SV_POSITION,  float2 uv : TEXCOORD0,
        out float4 o0  : SV_Target0, out float4 o1 : SV_Target1 )
{
  const float2 d        = uv - 0.5;
  const float  vignette = pow (saturate ((1.0 - sqrt (dot (d, d))) / g_VignettoParam.x), g_VignettoParam.y);

  const float3 scene  = g_Texture0.Sample (g_Texture0Sampler, uv).rgb * vignette +
                        g_Texture2.Sample (g_Texture2Sampler, uv).rgb;
  const float3 x      = scene * g_AverageBrightnessBuffer [0];
  const bool   mapped = 0.0 < g_ExposureParam.y;
  const float3 tm     = mapped ? Curve (x) : scene;
  const float3 mix    = lerp (tm, scene, 0.2);

  o0 = float4 (Grade (g_Texture1, g_Texture1Sampler, tm), 0.0);

  float s = saturate ((dot (mix, float3 (0.298912, 0.586611, 0.114478)) - 0.25) * 1.333333);
        s = s * s * (3.0 - 2.0 * s);

  const float3 hdr = lerp (Grade (g_Texture3, g_Texture3Sampler, mix), mix, s);

  const float lum = dot (x, float3 (0.2126, 0.7152, 0.0722));

  o1 = float4 (hdr * ((mapped && lum > 1.0) ? HDRCurve (lum) / Curve (lum) : 1.0), 0.0);
}
)";

static const char far_hdr_encode_hlsl [] = R"(
cbuffer cb : register (b0) { float4 maxTVoutputNits; } // x: the game's peak / 10000, y, z: size, w: crop

Texture2D   <float4>       g_Rec709 : register (t1);
RWTexture2D <unorm float4> g_ST2084 : register (u0);

float3 PQ (float3 y)
{
  const float3 p = pow (max (y, 0.0), 0.1593017578);

  return pow ((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), 78.84375);
}

[numthreads (16, 4, 1)]
void main (uint3 id : SV_DispatchThreadID)
{
  const float3 c = g_Rec709.Load (int3 (id.xy, 0)).rgb;
  const float3 r = float3 ( dot (float3 (0.627404, 0.329282, 0.043314), c),
                            dot (float3 (0.069097, 0.919540, 0.011361), c),
                            dot (float3 (0.016392, 0.088013, 0.895595), c) );

  float3 o = PQ (min (max (r, 0.0) * PAPER_WHITE, PEAK_NITS) / 10000.0);

  // As the game: black bars outside a 16:9 (or 5:4) picture, when asked to
  const float w = maxTVoutputNits.y, h = maxTVoutputNits.z, b = maxTVoutputNits.w - 1.0;
  const float aspect = w / h;

  if (0.0 < maxTVoutputNits.w)
  {
    if (aspect > 16.0 / 9.0)
    {
      const float side = w - (h * (16.0 / 9.0) - b);
      if (float (id.x) < side * 0.5 || w - side * 0.5 < float (id.x)) o = 0.0;
    }

    else if (aspect < 16.0 / 9.0)
    {
      const float side = h - ((aspect < 1.25 ? w * 0.703125 : w * 0.5625) - b);
      if (float (id.y) < side * 0.5 || h - side * 0.5 < float (id.y)) o = 0.0;
    }
  }

  g_ST2084 [id.xy] = float4 (o, 1.0);
}
)";

static SK_ComPtr <ID3DBlob>
SK_FAR_CompileHDRShader (const char* hlsl, size_t len, const char* name, const char* target, int peak)
{
  char peak_nits [16] = { }, paper_white [16] = { };
  snprintf (peak_nits,   sizeof (peak_nits),   "%d.0", peak);
  snprintf (paper_white, sizeof (paper_white), "%.1f", FAR_HDR_PAPER_WHITE);

  const D3D_SHADER_MACRO defines [3] = { { "PEAK_NITS",   peak_nits   },
                                         { "PAPER_WHITE", paper_white }, { nullptr, nullptr } };

  SK_ComPtr <ID3DBlob> code, errors;

  if (FAILED (SK_D3D_Compile (hlsl, len, name, defines, nullptr,
                                "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)))
  {
    SK_LOG0 ( ( L"Could not compile %hs: %hs", name,
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "no compiler" ), L"FAR PlugIn" );
    return nullptr;
  }

  return code;
}

// Called at every full-screen draw; true if it was the tone mapper and drawn here
static bool
SK_FAR_DrawHDRToneMap ( ID3D11DeviceContext *pDevCtx,
                        UINT                 VertexCount,
                        UINT                 StartVertexLocation )
{
  auto& state = far_hdr;

  const int peak = SK_FAR_GetHDRPeak ();

  // Only while the game outputs HDR10, which the HDR image is meant for
  if (peak == 0 || state.ps_failed || state.encode_frame + 2 < SK_GetFramesDrawn ())
    return false;

  SK_ComPtr <ID3D11PixelShader> pPS;

  if (state.game_ps.p == nullptr)
  {
    if (SK_FAR_GetBoundPSCrc (pDevCtx, pPS) != FAR_HDR_TONEMAP_PS_CRC)
      return false;

    state.game_ps = pPS;
  }

  else
  {
    pDevCtx->PSGetShader (&pPS.p, nullptr, nullptr);

    if (pPS.p != state.game_ps.p)
      return false;
  }

  if (state.ps.p == nullptr || state.ps_peak != peak)
  {
    state.ps.Release ();
    state.ps_peak = peak;

    SK_ComPtr <ID3D11Device> pDev;
    pDevCtx->GetDevice (&pDev.p);

    auto code =
      SK_FAR_CompileHDRShader (far_hdr_tonemap_hlsl, sizeof (far_hdr_tonemap_hlsl) - 1,
                                 "FAR_HDRToneMap", "ps_5_0", peak);

    if ( code.p == nullptr ||
         FAILED (pDev->CreatePixelShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &state.ps.p)) )
    {
      state.ps_failed = true;
      return false;
    }
  }

  pDevCtx->PSSetShader  (state.ps.p, nullptr, 0);
  _D3D11_Draw_Original  (pDevCtx, VertexCount, StartVertexLocation);
  pDevCtx->PSSetShader  (pPS.p,      nullptr, 0);

  return true;
}

__declspec (noinline)
void
WINAPI
SK_FAR_Dispatch (
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 ThreadGroupCountX,
  _In_ UINT                 ThreadGroupCountY,
  _In_ UINT                 ThreadGroupCountZ )
{
  auto& state = far_hdr;

  SK_ComPtr <ID3D11ComputeShader> pCS;

  if (! game_state.is2017 ())
    This->CSGetShader (&pCS.p, nullptr, nullptr);

  bool encode = false;

  if (pCS.p != nullptr)
  {
    if (state.game_cs.p != nullptr)
      encode = (pCS.p == state.game_cs.p);

    else
    {
      uint32_t crc  = 0;
      UINT     size = sizeof (crc);

      if ( SUCCEEDED (pCS->GetPrivateData (SKID_D3D11KnownShaderCrc32c, &size, &crc)) &&
           size == sizeof (crc) && crc == FAR_HDR_ENCODE_CS_CRC )
      {
        state.game_cs = pCS;
        encode        = true;
      }
    }
  }

  const int peak = SK_FAR_GetHDRPeak ();

  if (encode)
  {
    state.encode_frame = SK_GetFramesDrawn ();

    if (peak != 0 && ! state.cs_failed)
    {
      if (state.cs.p == nullptr || state.cs_peak != peak)
      {
        state.cs.Release ();
        state.cs_peak = peak;

        SK_ComPtr <ID3D11Device> pDev;
        This->GetDevice (&pDev.p);

        auto code =
          SK_FAR_CompileHDRShader (far_hdr_encode_hlsl, sizeof (far_hdr_encode_hlsl) - 1,
                                     "FAR_HDREncode", "cs_5_0", peak);

        if ( code.p == nullptr ||
             FAILED (pDev->CreateComputeShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &state.cs.p)) )
        {
          state.cs_failed = true;
        }
      }

      if (state.cs.p != nullptr)
      {
        This->CSSetShader          (state.cs.p, nullptr, 0);
        _D3D11_Dispatch_Original   (This, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ);
        This->CSSetShader          (pCS.p,      nullptr, 0);

        return;
      }
    }
  }

  _D3D11_Dispatch_Original (This, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ);
}

__declspec (noinline)
void
WINAPI
SK_FAR_Draw (
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 VertexCount,
  _In_ UINT                 StartVertexLocation )
{
  bool cull = false;

  if (far_drawlog != nullptr)
    SK_FAR_LogDraw (This, "Draw", VertexCount, StartVertexLocation, 0);

  if (VertexCount == 4 && StartVertexLocation == 0)
    cull = SK_FAR_PreDraw (This);

  if ((! cull) && __FAR_ShaftSteps > 1 && (! game_state.is2017 ()))
  {
    if (SK_FAR_DrawSunShafts (This, VertexCount, StartVertexLocation))
      return;
  }

  if ((! cull) && VertexCount == 4 && __FAR_FullResAO && (! game_state.is2017 ()))
  {
    if (SK_FAR_DrawFullResSAO (This, VertexCount, StartVertexLocation))
      return;
  }

  if ((! cull) && VertexCount == 4 && __FAR_MSAAShadows)
  {
    if (SK_FAR_DrawMSAAShadowMask (This, VertexCount, StartVertexLocation))
      return;
  }

  if ((! cull) && VertexCount == 4 && __FAR_HDRPeak != 0 && (! game_state.is2017 ()))
  {
    if (SK_FAR_DrawHDRToneMap (This, VertexCount, StartVertexLocation))
      return;
  }

  if (! cull)
    _D3D11_Draw_Original ( This, VertexCount,
                             StartVertexLocation );
}


__declspec (noinline)
void
__stdcall
SK_FAR_EULA_Insert (LPVOID reserved)
{
  UNREFERENCED_PARAMETER (reserved);

  if (ImGui::CollapsingHeader ("FAR (Fix Automata Rendering)", ImGuiTreeNodeFlags_DefaultOpen))
  {
    ImGui::TextWrapped ( " Copyright 2017-2021  Andon  \"Kaldaien\" Coleman,\n"
                         "                      Niklas \"DrDaxxy\" Kielblock,\n"
                         "                      Peter  \"Durante\" Thoman\n"
                         "\n"
                         "        Francesco149, Idk31, Smithfield, emoose, and GitHub contributors.\n"
                         "\n"
                         " Permission is hereby granted, free of charge, to any person obtaining a copy\n"
                         " of this software and associated documentation files (the \"Software\"), to\n"
                         " deal in the Software without restriction, including without limitation the\n"
                         " rights to use, copy, modify, merge, publish, distribute, sublicense, and/or\n"
                         " sell copies of the Software, and to permit persons to whom the Software is\n"
                         " furnished to do so, subject to the following conditions:\n"
                         " \n"
                         " The above copyright notice and this permission notice shall be included in\n"
                         " all copies or substantial portions of the Software.\n"
                         "\n"
                         " THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR\n"
                         " IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,\n"
                         " FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL\n"
                         " THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER\n"
                         " LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING\n"
                         " FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER\n"
                         " DEALINGS IN THE SOFTWARE.\n" );
  }
}



SK_D3D11_CBufferOverride* SK_FAR_CB_Override;

// Byte patterns in the game's executable code.
//
//  This does not use SK_ScanAlignedEx (...), it is much too slow: it tests the whole
//    image a byte at a time. The plug-in is initialized before DXGI is hooked, and the
//      game would finish creating its SwapChain before that.
struct SK_FAR_CodeScan
{
  // Adjacent regions are merged, a pattern may cross them.
  std::vector <std::pair <const uint8_t*, const uint8_t*>> code;

  SK_FAR_CodeScan (void)
  {
    const auto* const pImage    = reinterpret_cast <const uint8_t *> (SK_Debug_GetImageBaseAddr ());
    const auto* const pNtHdr    = reinterpret_cast <const IMAGE_NT_HEADERS *> (
      pImage + reinterpret_cast <const IMAGE_DOS_HEADER *> (pImage)->e_lfanew );
    const auto* const pImageEnd = pImage + pNtHdr->OptionalHeader.SizeOfImage;

    MEMORY_BASIC_INFORMATION mbi = { };

    for ( const uint8_t* it = pImage ; it < pImageEnd && VirtualQuery (it, &mbi, sizeof (mbi)) ; )
    {
      const uint8_t* next =
        std::min (static_cast <const uint8_t *> (mbi.BaseAddress) + mbi.RegionSize, pImageEnd);

      if ( mbi.State == MEM_COMMIT && (mbi.Protect & PAGE_GUARD) == 0 &&
           (mbi.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) )
      {
        if ((! code.empty ()) && code.back ().second == it)
                                 code.back ().second  = next;
        else
          code.emplace_back (it, next);
      }

      it = next;
    }
  }

  // A match of a pattern (-1 bytes are wildcards) that begins at a multiple of align:
  //   the first one, or with unique set the only one (nullptr if there are more).
  uint8_t* find (const std::vector <int>& pattern, uintptr_t align = 1, bool unique = false) const
  {
    const uint8_t* match = nullptr;
    const int*     bytes = pattern.data ();
    const size_t   len   = pattern.size ();

    // No pattern begins with a wildcard, but some end with one
    size_t tail = len - 1;

    while (bytes [tail] < 0)
                --tail;

    const auto first_byte = static_cast <uint8_t> (bytes [   0]);
    const auto  tail_byte = static_cast <uint8_t> (bytes [tail]);

    for (const auto& [begin, end] : code)
    {
      if (static_cast <size_t> (end - begin) < len)
        continue;

      for (const uint8_t *it = begin, *last = end - len ; it <= last ; ++it)
      {
        // Both at once, the first byte alone is too common to predict
        if ((it [0] ^ first_byte) | (it [tail] ^ tail_byte))
          continue;

        if (reinterpret_cast <uintptr_t> (it) % align != 0)
          continue;

        size_t idx = 1;

        while (idx < len && (bytes [idx] < 0 || bytes [idx] == it [idx]))
             ++idx;

        if (idx < len)
          continue;

        if (! unique)
          return const_cast <uint8_t *> (it);

        if (match != nullptr)
          return nullptr;

        match = it;
      }
    }

    return const_cast <uint8_t *> (match);
  }
};

static double
SK_FAR_MillisecondsSince (const LARGE_INTEGER& start)
{
  LARGE_INTEGER now, freq;

  QueryPerformanceCounter   (&now);
  QueryPerformanceFrequency (&freq);

  return 1000.0 * static_cast <double> (now.QuadPart - start.QuadPart) /
                  static_cast <double> (freq.QuadPart);
}

// Save games of other users.
//
//  Each save file holds the ID of the user that wrote it (at +4 in SlotData_#.dat,
//    at +0 in GameData.dat and SystemData.dat). After reading a slot, the game compares it to
//      the current user's and fails the read (error 7) if they differ, so the saves of another
//        user are not shown.  Saving again stamps the current user's ID.
//
//  Steam: the Steam ID, from SteamUser ()->GetSteamID ()
//   call [rax+10h] (GetSteamID) | mov rcx,[rax] | cmp [rdi],rcx | mov rcx,rbx | je ok | mov edx,7
//
//  Microsoft Store: the Xbox user ID (XUID, also the name of the save container folder),
//    from the signed-in user object; the read also succeeds if [rbx+38h] is negative
//   mov rcx,[rax+88h] | cmp [rdi],rcx | mov rdi,[rsp+178h] | je ok | cmp dword [rbx+38h],0 | jl ok
//     | mov edx,7
//
//  The je becomes a jmp, so the read always succeeds.
static uint8_t* far_save_owner_je = nullptr;

static void
SK_FAR_ApplySaveOwnerPatch (void)
{
  uint8_t* pJcc = far_save_owner_je;

  if (pJcc == nullptr)
    return;

  const uint8_t op =
    __FAR_ForeignSaves ? 0xEB : 0x74; // jmp : je

  if (*pJcc == op)
    return;

  DWORD dwOldProt = 0;

  if (VirtualProtect (pJcc, 1, PAGE_EXECUTE_READWRITE, &dwOldProt))
  {
    *pJcc = op;

    FlushInstructionCache (GetCurrentProcess (), pJcc, 1);
    VirtualProtect        (pJcc, 1, dwOldProt, &dwOldProt);
  }
}

static void
SK_FAR_FindSaveOwnerCheck (const SK_FAR_CodeScan& scan)
{
  uint8_t* pMatch =
    scan.find ( { 0xFF, 0x50, 0x10,             // call [rax+10h]
                  0x48, 0x8B, 0x08,             // mov  rcx,[rax]
                  0x48, 0x39, 0x0F,             // cmp  [rdi],rcx
                  0x48, 0x8B, 0xCB,             // mov  rcx,rbx
                  0x74,   -1,                   // je   ok
                  0xBA, 0x07, 0x00, 0x00, 0x00  // mov  edx,7
                }, 1, true );

  far_save_owner_je =
    pMatch != nullptr ? pMatch + 12 : nullptr;

  if (far_save_owner_je == nullptr)
  {
    pMatch =
      scan.find ( { 0x48, 0x8B, 0x88,   -1,   -1, 0x00, 0x00, // mov rcx,[rax+88h]  (XUID)
                    0x48, 0x39, 0x0F,                         // cmp [rdi],rcx
                    0x48, 0x8B, 0xBC, 0x24, -1, -1, -1, -1,   // mov rdi,[rsp+...]
                    0x74,   -1,                               // je  ok
                    0x83, 0x7B,   -1, 0x00,                   // cmp dword [rbx+38h],0
                    0x7C,   -1,                               // jl  ok
                    0xBA, 0x07, 0x00, 0x00, 0x00              // mov edx,7
                  }, 1, true );

    far_save_owner_je =
      pMatch != nullptr ? pMatch + 18 : nullptr;
  }

  if (far_save_owner_je != nullptr)
    dll_log->Log (L"[ FARSaves ]  Save owner check @ %p", far_save_owner_je);
  else
    dll_log->Log (L"[ FARSaves ]  Save owner check not found; saves of other users stay hidden");
}

// Startup logos and the title screen's idle movie.
//
//  Logos: the startup loop calls updateLogoSequence (a state machine that plays
//    movie_logo/logo_01.usm and logo_02.usm) and moves on once it returns 1:
//
//   mov rcx,rbx | call updateLogoSequence | test eax,eax | je | inc [rbx] | mov [rbx+4],1 |
//     mov rax,[rdi+120h]
//
//  The call becomes mov eax,1, so the loop goes on as if the logos had finished (it still
//    waits for its loading steps).
//
//  Idle movie: while the title screen waits for input it adds the frame's time step (60 per
//    second) to a timer at +954h and, past 1800 (30 s), switches to mode 12, which queues the
//      intro movie (event 1400h / 1402h):
//
//   addss xmm0,[rbx+954h] | comiss xmm0,[1800.0] | movss [rbx+954h],xmm0 | jbe skip |
//     mov eax,[rbx] | mov [rbx+8],eax
//
//  The jbe becomes a jmp, so the timer never switches to the movie.
static uint8_t* far_logo_call   = nullptr;
static uint8_t  far_logo_orig [5] = { };
static uint8_t* far_idle_jbe    = nullptr;

static void
SK_FAR_PatchCode (uint8_t* pAddr, const uint8_t* pBytes, size_t len)
{
  if (pAddr == nullptr || memcmp (pAddr, pBytes, len) == 0)
    return;

  DWORD dwOldProt = 0;

  if (VirtualProtect (pAddr, len, PAGE_EXECUTE_READWRITE, &dwOldProt))
  {
    memcpy (pAddr, pBytes, len);

    FlushInstructionCache (GetCurrentProcess (), pAddr, len);
    VirtualProtect        (pAddr, len, dwOldProt, &dwOldProt);
  }
}

static void
SK_FAR_ApplyTitlePatches (void)
{
  if (far_logo_call != nullptr)
  {
    static const uint8_t mov_eax_1 [5] = { 0xB8, 0x01, 0x00, 0x00, 0x00 };

    SK_FAR_PatchCode (far_logo_call, __FAR_SkipLogos ? mov_eax_1 : far_logo_orig, 5);
  }

  if (far_idle_jbe != nullptr)
  {
    const uint8_t op = __FAR_NoIdleMovie ? 0xEB : 0x76; // jmp : jbe

    SK_FAR_PatchCode (far_idle_jbe, &op, 1);
  }
}

static void
SK_FAR_FindTitlePatches (const SK_FAR_CodeScan& scan)
{
  uint8_t* pLogo =
    scan.find ( { 0x48, 0x8B, 0xCB,                   // mov  rcx,rbx
                  0xE8,   -1,   -1,   -1,   -1,       // call updateLogoSequence
                  0x85, 0xC0,                         // test eax,eax
                  0x74, 0x09,                         // je
                  0xFF, 0x03,                         // inc  dword ptr [rbx]
                  0xC7, 0x43, 0x04, 0x01, 0x00, 0x00, 0x00, // mov dword ptr [rbx+4],1
                  0x48, 0x8B, 0x87, 0x20, 0x01, 0x00, 0x00  // mov  rax,[rdi+120h]
                }, 1, true );

  if (pLogo != nullptr)
  {
    far_logo_call = pLogo + 3;
    memcpy (far_logo_orig, far_logo_call, 5);

    dll_log->Log (L"[FAR Title ]  Startup logo sequence call @ %p", far_logo_call);
  }
  else
    dll_log->Log (L"[FAR Title ]  Startup logo sequence call not found; logos stay");

  uint8_t* pIdle =
    scan.find ( { 0xF3, 0x0F, 0x58, 0x83, 0x54, 0x09, 0x00, 0x00, // addss xmm0,[rbx+954h]
                  0x0F, 0x2F, 0x05,   -1,   -1,   -1,   -1,       // comiss xmm0,[1800.0]
                  0xF3, 0x0F, 0x11, 0x83, 0x54, 0x09, 0x00, 0x00, // movss [rbx+954h],xmm0
                  0x76,   -1,                                     // jbe   skip
                  0x8B, 0x03,                                     // mov   eax,[rbx]
                  0x89, 0x43, 0x08                                // mov   [rbx+8],eax
                }, 1, true );

  far_idle_jbe =
    pIdle != nullptr ? pIdle + 23 : nullptr;

  if (far_idle_jbe != nullptr)
    dll_log->Log (L"[FAR Title ]  Title idle movie timer @ %p", far_idle_jbe);
  else
    dll_log->Log (L"[FAR Title ]  Title idle movie timer not found; the intro still plays when idle");
}

// Loading the last save at startup.
//
//  The title screen's update (this = the title screen, [this+4] its step): at startup it goes
//    from step 0 (setup) to 4, which waits for the title screen to load (the first loading
//      screen), then 5, and 6 plays the main menu's animation and waits for a button.  The system
//        and game data have been read before step 4.  The load starts in step 4, so the main menu
//          never shows.
//
//  The save system's "load and play" (exe+9c6b90, ecx = slot 0-3) is what the game uses to load
//    the save again, for example after a death: it sets the load-and-play flags, slot and mode 4,
//      and the save system then reads SlotData_<slot>.dat into the live save and asks for a
//        phase change to the phase in it, as the title menu's Load does.  It does nothing while
//          the save system is busy, so the mode it sets tells whether the load started; if not,
//            FAR tries again on the next frame, until the title screen takes a button (step 7).
//
//   push rbx | sub rsp,20h | mov eax,[busy] | mov ebx,ecx | test eax,eax | je | js | cmp ebx,4 | jae
//     ... | mov [mode],4 (+44h)
//
//  The slot is the SlotData_<n>.dat written last: the game saves (and autosaves) into the slot
//    that was loaded, so that is the slot last played.  Holding Shift as the title screen comes
//      up stays at the title screen.
using SK_FAR_TitleUpdate_pfn = void (__fastcall *)(uint8_t* pTitle);
using SK_FAR_LoadAndPlay_pfn = void (__fastcall *)(int slot);

static SK_FAR_TitleUpdate_pfn SK_FAR_TitleUpdate_Original = nullptr;
static SK_FAR_LoadAndPlay_pfn SK_FAR_LoadAndPlay          = nullptr;
static bool                   far_auto_load_done          = false; // Once per game start
static int                    far_auto_load_slot          = -1;    // The slot loaded, for the control panel
static volatile int*          far_save_mode               = nullptr; // The save system's mode: 4 while it loads a slot


// The SlotData_<n>.dat written last, or -1 without any
static int
SK_FAR_LastSaveSlot (void)
{
  const std::wstring folder = SK_FAR_DebugTools_SaveFolder ();

  int      slot = -1;
  FILETIME newest { };

  for (int i = 0; i < 3; ++i)
  {
    WIN32_FILE_ATTRIBUTE_DATA attrs { };

    if (! GetFileAttributesExW ((folder + SK_FormatStringW (L"SlotData_%d.dat", i)).c_str (),
                                  GetFileExInfoStandard, &attrs))
      continue;

    if (slot == -1 || CompareFileTime (&attrs.ftLastWriteTime, &newest) > 0)
    {
      slot   = i;
      newest = attrs.ftLastWriteTime;
    }
  }

  return slot;
}

static void
__fastcall
SK_FAR_TitleUpdate_Detour (uint8_t* pTitle)
{
  SK_FAR_TitleUpdate_Original (pTitle);

  if (far_auto_load_done)
    return;

  int step = -1;

  __try
  {
    step = *reinterpret_cast <int *> (pTitle + 4);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return;
  }

  if (step > 6)                 // The title screen took a button: the player is at the menu
    far_auto_load_done = true;

  if (step < 4 || step > 6)
    return;

  if (! __FAR_AutoLoad)
  {
    far_auto_load_done = true;
    return;
  }

  if (GetAsyncKeyState (VK_SHIFT) & 0x8000)
  {
    far_auto_load_done = true;
    dll_log->Log (L"[FAR Title ]  Shift held: staying at the title screen");
    return;
  }

  static int slot = -2;

  if (slot == -2)
    slot = SK_FAR_LastSaveSlot ();

  if (slot < 0)
  {
    far_auto_load_done = true;
    dll_log->Log (L"[FAR Title ]  No save to load; staying at the title screen");
    return;
  }

  SK_FAR_LoadAndPlay (slot);

  if (*far_save_mode != 4)      // The save system was busy: again on the next frame
    return;

  far_auto_load_done = true;
  far_auto_load_slot = slot;

  dll_log->Log (L"[FAR Title ]  Loading save slot %d (the one written last), title screen step %d", slot, step);
}

static void
SK_FAR_FindAutoLoad (const SK_FAR_CodeScan& scan)
{
  uint8_t* pTitle =
    scan.find ( { 0x40, 0x53,                               // push   rbx
                  0x48, 0x83, 0xEC, 0x20,                   // sub    rsp,20h
                  0x48, 0x8B, 0x51, 0x20,                   // mov    rdx,[rcx+20h]
                  0x48, 0x8B, 0xD9,                         // mov    rbx,rcx
                  0x48, 0x85, 0xD2,                         // test   rdx,rdx
                  0x0F, 0x84,   -1,   -1,   -1,   -1,       // je
                  0x48, 0x63, 0x41, 0x04,                   // movsxd rax,[rcx+4]
                  0x48, 0x89, 0x74, 0x24, 0x38,             // mov    [rsp+38h],rsi
                  0x33, 0xF6,                               // xor    esi,esi
                  0x83, 0xF8, 0x08                          // cmp    eax,8
                }, 1, true );

  uint8_t* pLoad =
    scan.find ( { 0x40, 0x53,                               // push   rbx
                  0x48, 0x83, 0xEC, 0x20,                   // sub    rsp,20h
                  0x8B, 0x05,   -1,   -1,   -1,   -1,       // mov    eax,[busy]
                  0x8B, 0xD9,                               // mov    ebx,ecx
                  0x85, 0xC0,                               // test   eax,eax
                  0x74, 0x02,                               // je
                  0x78, 0x4C,                               // js
                  0x83, 0xFB, 0x04,                         // cmp    ebx,4
                  0x73, 0x47                                // jae
                }, 1, true );

  if (pTitle == nullptr || pLoad == nullptr)
  {
    dll_log->Log (L"[FAR Title ]  Title screen update or save loading not found; no loading the last save");
    return;
  }

  // mov dword ptr [mode],4
  if (pLoad [0x44] != 0xC7 || pLoad [0x45] != 0x05 || *reinterpret_cast <uint32_t *> (pLoad + 0x4A) != 4)
  {
    dll_log->Log (L"[FAR Title ]  Save system mode not found; no loading the last save");
    return;
  }

  far_save_mode =
    reinterpret_cast <volatile int *> (pLoad + 0x4E + *reinterpret_cast <int32_t *> (pLoad + 0x46));

  SK_FAR_LoadAndPlay =
    reinterpret_cast <SK_FAR_LoadAndPlay_pfn> (pLoad);

  // A reload of FAR is not a game start: the game is past its title screen, or the player is at it
  far_auto_load_done = SK_FAR_Reloaded;

  if ( MH_OK ==
         SK_CreateFuncHook ( L"NieR:Automata Title Screen Update", pTitle,
                               SK_FAR_TitleUpdate_Detour,
         static_cast_p2p <void> (&SK_FAR_TitleUpdate_Original) ) &&
       MH_OK == SK_EnableHook (pTitle) )
  {
    dll_log->Log (L"[FAR Title ]  Title screen update @ %p, load and play @ %p", pTitle, pLoad);
  }

  else
    SK_FAR_LoadAndPlay = nullptr;
}

// Windowed mode in a remote desktop session.
//
//  At startup the game asks GetSystemMetrics (SM_REMOTESESSION) and, in a remote session,
//    sets the display mode to 2 (a borderless window at the desktop size) whatever the saved
//      mode is. Its options menu only does that for modes other than 1 (windowed), so a
//        windowed game gets the desktop size only when it starts. Here the startup code
//          passes the saved mode instead, so mode 0 still becomes 2 but windowed stays windowed:
//
//   test eax,eax | je | cmp [mode],ebx | jne x | lea ecx,[rbx+2] | mov [mode],2 | call set | ...
//     x: lea ecx,[rbx+2] | call set | mov [saved],2 | mov ecx,2 | call set
//
//  The last mov ecx,2 becomes mov ecx,[mode] (the slot is [rsp+58h] in the Steam builds and
//    [rbp-10h] in the Microsoft Store one, so it is taken from the cmp).
static void
SK_FAR_FixRemoteWindowedMode (const SK_FAR_CodeScan& scan)
{
  uint8_t* pTail =
    scan.find ( { 0x8D, 0x4B, 0x02,                         // lea  ecx,[rbx+2]
                  0xE8,   -1,   -1,   -1,   -1,             // call set display mode
                  0xC7, 0x05,   -1,   -1,   -1,   -1,       // mov  [saved mode],2
                  0x02, 0x00, 0x00, 0x00,
                  0xB9, 0x02, 0x00, 0x00, 0x00,             // mov  ecx,2
                  0xE8                                      // call set display mode
                }, 1, true );

  uint8_t* pMov = nullptr;
  uint8_t  mov [5] = { 0x8B, 0, 0x90, 0x90, 0x90 };         // mov ecx,[mode] | nop...

  // The cmp [mode],ebx that follows the first GetSystemMetrics: test eax,eax | je | cmp
  for (uint8_t* p = pTail; p != nullptr && p > pTail - 0x60; --p)
  {
    if (p [0] == 0x85 && p [1] == 0xC0 && p [2] == 0x74 && p [4] == 0x39)
    {
      const uint8_t modrm = p [5];
      const uint8_t md    = modrm >> 6;
      const uint8_t rm    = modrm & 7;

      if (md != 1 || ((modrm >> 3) & 7) != 3)               // [base+disp8], ebx
        break;

      const size_t len = (rm == 4) ? 3 : 2;                 // modrm (+ SIB) + disp8

      mov [1] = static_cast <uint8_t> ((modrm & 0xC7) | 0x08); // reg = ecx
      memcpy (&mov [2], &p [6], len - 1);

      pMov = pTail + 18;
      break;
    }
  }

  if (pMov == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Remote session display mode check not found; windowed mode stays a desktop-sized window over remote desktop");
    return;
  }

  SK_FAR_PatchCode (pMov, mov, 5);

  dll_log->Log (L"[FAR Window]  Windowed mode kept in remote sessions @ %p", pMov);
}

// Steam leaderboard range off by one (the Ending E crash at about the 21st death).
//
//  The game's network messages (the player messages shown in Ending E, among others) are
//    Steam leaderboard entries. A global read of `count` entries from the 0-based `start`
//      asks Steam for ranks start .. start + count, but Steam's ranks begin at 1 and its
//        range includes both ends, so a full board returns count + 1 entries once start
//          is above 0. The result handler stores every entry into an array allocated for
//            `count` (heap corruption), and the Ending E message reader then copies all of
//              them into a 100-entry stack buffer (stack cookie failure).
//
//   Ending E reads 100 messages at a time and reads again when fewer than 13 are left
//     (5 are used per death). The first read, ranks 0-100, gets 100 (there is no rank 0);
//       the second, ranks 100-200, gets 101 (and repeats rank 100).
//
//   mov ecx,[rbx+44h] | mov eax,1 | mov [rbx+0ACh],ecx | add ecx,[rbx+48h] |
//     mov [rbx+0B0h],ecx | mov dword ptr [rbx+0A8h],0
//
//  The range becomes start + 1 .. start + count (1-100, 101-200, ...):
//   lea edx,[rcx+1] | mov [rbx+0ACh],edx | add ecx,[rbx+48h] | mov [rbx+0B0h],ecx |
//     and dword ptr [rbx+0A8h],0      (edx is free: the function returns right after)
static void
SK_FAR_FixLeaderboardRange (const SK_FAR_CodeScan& scan)
{
  uint8_t* pMatch =
    scan.find ( { 0x8B, 0x4B, 0x44,                         // mov ecx,[rbx+44h]
                  0xB8, 0x01, 0x00, 0x00, 0x00,             // mov eax,1
                  0x89, 0x8B, 0xAC, 0x00, 0x00, 0x00,       // mov [rbx+0ACh],ecx
                  0x03, 0x4B, 0x48,                         // add ecx,[rbx+48h]
                  0x89, 0x8B, 0xB0, 0x00, 0x00, 0x00,       // mov [rbx+0B0h],ecx
                  0xC7, 0x83, 0xA8, 0x00, 0x00, 0x00,
                              0x00, 0x00, 0x00, 0x00        // mov dword ptr [rbx+0A8h],0
                }, 1, true );

  if (pMatch == nullptr)
  {
    dll_log->Log (L"[ FAR Net  ]  Leaderboard range not found; not fixed");
    return;
  }

  static constexpr uint8_t fix [] = {
    0x8D, 0x51, 0x01,                         // lea edx,[rcx+1]
    0x89, 0x93, 0xAC, 0x00, 0x00, 0x00,       // mov [rbx+0ACh],edx
    0x03, 0x4B, 0x48,                         // add ecx,[rbx+48h]
    0x89, 0x8B, 0xB0, 0x00, 0x00, 0x00,       // mov [rbx+0B0h],ecx
    0x83, 0xA3, 0xA8, 0x00, 0x00, 0x00, 0x00  // and dword ptr [rbx+0A8h],0
  };

  static_assert (sizeof (fix) == 25, "Must replace exactly the 25 bytes after mov eax,1");

  uint8_t* pPatch = pMatch + 8;
  DWORD    dwOldProt = 0;

  if (VirtualProtect (pPatch, sizeof (fix), PAGE_EXECUTE_READWRITE, &dwOldProt))
  {
    memcpy (pPatch, fix, sizeof (fix));

    FlushInstructionCache (GetCurrentProcess (), pPatch, sizeof (fix));
    VirtualProtect        (pPatch, sizeof (fix), dwOldProt, &dwOldProt);

    dll_log->Log (L"[ FAR Net  ]  Leaderboard range fixed @ %p", pPatch);
  }
}

// Display choice kept in sync between Graphic.ini and SystemData.dat.
//
//  The game stores the display twice. Graphic.ini has the graphics card and monitor by
//    name, and startup uses only that: the device, window and fullscreen go to the
//      display it names (the first one if the name is not found). SystemData.dat has the
//        same choice as a position in the game's list (card << 8 | monitor, at +18h), and
//          only the options menu uses it: a new choice that equals it counts as unchanged
//            and is ignored. Only confirming a change in the menu writes it.
//
//  When monitors are reconnected or the list order changes, Graphic.ini keeps finding
//    the monitor by name while the position in SystemData.dat goes stale. From then on
//      the display at that stale position cannot be chosen in the menu; the only way out
//        was to choose some other display, then the wanted one, and restart.
//
//  Once at startup (first frame: SystemData.dat is loaded and the display is set up), the
//    position is set to the display manager's selected pair (+120h card, +124h monitor),
//      the display in use, which is also what is written back to Graphic.ini on exit.
//
//  After that, whenever the game's window moves to another monitor than the one it was on
//    at the first frame (dragged, snapped or moved by Windows or Special K), the new monitor becomes both the current pair (+118h,
//      what the options menu shows) and the selected pair (+120h, saved by name to
//        Graphic.ini on exit), and the SystemData.dat position follows, to be written with
//          the next SystemData.dat save. The monitor is matched by the desktop rectangle of
//            each output in the game's own list (+A4h), so the numbers are the game's.
//
//   options menu:  shl eax,8 | or eax,[rdi+78h] | cmp [SystemData+18h],eax
//   renderer:      mov rcx,[renderer] | ... | mov rcx,[rcx+displayMgr] | ... | call [rax+190h]
//   list layout:   movsxd rax,[rdi+120h] | imul r8,rax,118h | add r8,[rdi+128h] |
//                    movsxd rax,[rdi+124h] | imul rbx,rax,0B8h | add rbx,[r8+108h]
//                  (Graphic.ini save: cards of 118h at +128h, their monitors of B8h at +108h)
static int*      far_sysdata_display = nullptr;
static uint8_t** far_renderer_ptr    = nullptr;
static int32_t   far_display_mgr_ofs = 0;
static bool      far_display_layout  = false; // the list layout above was found
static bool      far_display_synced  = false; // the first-frame sync has run
static int       far_display_applied = -1;    // SystemData position last set here

static void
SK_FAR_FindDisplayIndex (const SK_FAR_CodeScan& scan)
{
  uint8_t* pCmp =
    scan.find ( { 0xC1, 0xE0, 0x08,                         // shl eax,8
                  0x0B, 0x47, 0x78,                         // or  eax,[rdi+78h]
                  0x39, 0x05,   -1,   -1,   -1,   -1        // cmp [SystemData+18h],eax
                }, 1, true );

  uint8_t* pWrap =
    scan.find ( { 0x48, 0x83, 0xEC, 0x28,                   // sub  rsp,28h
                  0x48, 0x8B, 0xD1,                         // mov  rdx,rcx
                  0x48, 0x8B, 0x0D,   -1,   -1,   -1,   -1, // mov  rcx,[renderer]
                  0x48, 0x85, 0xC9,                         // test rcx,rcx
                  0x75,   -1,                               // jne
                  0x33, 0xC0,                               // xor  eax,eax
                  0x48, 0x83, 0xC4, 0x28,                   // add  rsp,28h
                  0xC3,                                     // ret
                  0x48, 0x8B, 0x89,   -1,   -1,   -1,   -1, // mov  rcx,[rcx+displayMgr]
                  0x48, 0x85, 0xC9,                         // test rcx,rcx
                  0x74,   -1,                               // je
                  0x48, 0x8B, 0x01,                         // mov  rax,[rcx]
                  0xFF, 0x90, 0x90, 0x01, 0x00, 0x00        // call [rax+190h] (current pair)
                }, 1, true );

  if (pCmp == nullptr || pWrap == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Display index in SystemData not found; not kept in sync");
    return;
  }

  far_sysdata_display =
    reinterpret_cast <int *> (pCmp + 12 + *reinterpret_cast <int32_t *> (pCmp + 8));
  far_renderer_ptr =
    reinterpret_cast <uint8_t **> (pWrap + 14 + *reinterpret_cast <int32_t *> (pWrap + 10));
  far_display_mgr_ofs =
    *reinterpret_cast <int32_t *> (pWrap + 29);

  far_display_layout =
    nullptr != scan.find ( { 0x48, 0x63, 0x87, 0x20, 0x01, 0x00, 0x00,     // movsxd rax,[rdi+120h]
                             0x4C, 0x69, 0xC0, 0x18, 0x01, 0x00, 0x00,     // imul   r8,rax,118h
                             0x4C, 0x03, 0x87, 0x28, 0x01, 0x00, 0x00,     // add    r8,[rdi+128h]
                             0x48, 0x63, 0x87, 0x24, 0x01, 0x00, 0x00,     // movsxd rax,[rdi+124h]
                             0x48, 0x69, 0xD8, 0xB8, 0x00, 0x00, 0x00,     // imul   rbx,rax,0B8h
                             0x49, 0x03, 0x98, 0x08, 0x01, 0x00, 0x00      // add    rbx,[r8+108h]
                           } );

  if (! far_display_layout)
    dll_log->Log (L"[FAR Window]  Display list layout not found; window moves not followed");

  dll_log->Log ( L"[FAR Window]  Display index in SystemData @ %p kept in sync "
                 L"(renderer %p, display manager +%xh)",
                   far_sysdata_display, far_renderer_ptr, far_display_mgr_ofs );
}

void
SK_FAR_SyncDisplayIndex (void)
{
  if (far_sysdata_display == nullptr)
    return;

  const uint8_t* pRenderer = *far_renderer_ptr;

  if (pRenderer == nullptr)
    return;

  const uint8_t* pDisplayMgr =
    *reinterpret_cast <uint8_t * const *> (pRenderer + far_display_mgr_ofs);

  if (pDisplayMgr == nullptr)
    return;

  const int adapter = *reinterpret_cast <const int *> (pDisplayMgr + 0x120);
  const int output  = *reinterpret_cast <const int *> (pDisplayMgr + 0x124);

  // Not set up yet (-1) or out of the menu's range
  if (adapter < 0 || adapter > 0xFF || output < 0 || output > 0xFF)
    return;

  const int index = (adapter << 8) | output;

  if (*far_sysdata_display != index)
  {
    dll_log->Log ( L"[FAR Window]  SystemData display index %d:%d -> %d:%d (display in use)",
                     *far_sysdata_display >> 8, *far_sysdata_display & 0xFF, adapter, output );

    *far_sysdata_display = index;
  }

  far_display_applied = index;
  far_display_synced  = true;
}

// The options menu keeps its own copy of the display choice while it is open: the Screen page's
//   items are ints at +0Ch + item * 4 (Select Monitor is item 1Bh, +78h) and the card is at
//     +2F0h. They are read from the display manager when the page opens, so a window moved while
//       it is open did not show there; when the follow below changes the display, the copy follows,
//         and the row is drawn again by the game's own row text setup (as after a change in the
//           menu), which names the display from the display manager's current pair.
//
//   Menu: +194h page, +198h selected row, +1A0h first row shown (8 rows are shown),
//     +1F0h and +260h the menu's drawing (both set while it is shown).
//   Pages: an array of pointers to rows of 1Ch bytes, the item id (word) first:
//     lea rdi,[pages] | imul rcx,r10,1Ch | mov rax,[rdi+r9*8]
//   Row text setup (menu, page, first row shown, row, value, 0), as the menu calls it:
//     mov [rsp+28h],esi | mov [rsp+20h],eax | call setup | cmp [rdi+1B8h],esi
//
//   Options menu update (each frame while open, rcx = the menu):
//     mov r11,rsp | push rbx | sub rsp,0A0h | mov rax,[cookie] | xor rax,rsp | mov [rsp+70h],rax |
//       movsxd rax,[rcx+8] | mov rbx,rcx | cmp eax,0Ch
using SK_FAR_OptionsMenuUpdate_pfn = void (__fastcall *)(uint8_t* pMenu);
static SK_FAR_OptionsMenuUpdate_pfn SK_FAR_OptionsMenuUpdate_Original = nullptr;

using SK_FAR_OptionsRowText_pfn = void (__fastcall *)(uint8_t* pMenu, int page, int first, int row, int value, int mode);
static SK_FAR_OptionsRowText_pfn SK_FAR_OptionsRowText = nullptr;
static const uint16_t* const*    far_options_pages     = nullptr;

static std::atomic <uint8_t*>  far_options_menu      = nullptr;
static std::atomic <ULONGLONG> far_options_menu_seen = 0;
static std::atomic <bool>      far_options_redraw    = false;

constexpr int far_options_monitor_item = 0x1B;

// Select Monitor drawn again, if it is one of the rows shown; on the menu's own thread
static void
SK_FAR_OptionsMenuRedraw (uint8_t* pMenu)
{
  if (SK_FAR_OptionsRowText == nullptr || far_options_pages == nullptr)
    return;

  __try
  {
    if ( *reinterpret_cast <void * const *> (pMenu + 0x1F0) == nullptr ||
         *reinterpret_cast <void * const *> (pMenu + 0x260) == nullptr )
      return;

    const int page  = *reinterpret_cast <const int *> (pMenu + 0x194);
    const int first = *reinterpret_cast <const int *> (pMenu + 0x1A0);

    if (page < 0 || page > 0xFF || first < 0 || first > 0xFF)
      return;

    const uint16_t* pRows = far_options_pages [page];

    if (pRows == nullptr)
      return;

    for ( int row = first ; row < first + 8 ; ++row )
    {
      // Rows of 1Ch bytes (0Eh words), the item id first
      if (pRows [row * 0x0E] != far_options_monitor_item)
        continue;

      SK_FAR_OptionsRowText ( pMenu, page, first, row,
        *reinterpret_cast <const int *> (pMenu + 0x0C + far_options_monitor_item * 4), 0 );
      break;
    }
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { }
}

static void
__fastcall
SK_FAR_OptionsMenuUpdate_Detour (uint8_t* pMenu)
{
  far_options_menu      = pMenu;
  far_options_menu_seen = GetTickCount64 ();

  SK_FAR_OptionsMenuUpdate_Original (pMenu);

  if (far_options_redraw.exchange (false))
    SK_FAR_OptionsMenuRedraw (pMenu);
}

static void
SK_FAR_FindOptionsMenu (const SK_FAR_CodeScan& scan)
{
  uint8_t* pFunc =
    scan.find ( { 0x4C, 0x8B, 0xDC,                         // mov    r11,rsp
                  0x53,                                     // push   rbx
                  0x48, 0x81, 0xEC, 0xA0, 0x00, 0x00, 0x00, // sub    rsp,0A0h
                  0x48, 0x8B, 0x05,   -1,   -1,   -1,   -1, // mov    rax,[cookie]
                  0x48, 0x33, 0xC4,                         // xor    rax,rsp
                  0x48, 0x89, 0x44, 0x24, 0x70,             // mov    [rsp+70h],rax
                  0x48, 0x63, 0x41, 0x08,                   // movsxd rax,[rcx+8]
                  0x48, 0x8B, 0xD9,                         // mov    rbx,rcx
                  0x83, 0xF8, 0x0C                          // cmp    eax,0Ch
                }, 1, true );

  if (pFunc == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Options menu update not found; its display choice not followed");
    return;
  }

  if ( MH_OK ==
         SK_CreateFuncHook ( L"NieR:Automata Options Menu Update", pFunc,
                               SK_FAR_OptionsMenuUpdate_Detour,
         static_cast_p2p <void> (&SK_FAR_OptionsMenuUpdate_Original) ) &&
       MH_OK == SK_EnableHook (pFunc) )
  {
    dll_log->Log (L"[FAR Window]  Options menu display choice follows the window @ %p", pFunc);
  }

  uint8_t* pCall =
    scan.find ( { 0x89, 0x74, 0x24, 0x28,                   // mov  [rsp+28h],esi
                  0x89, 0x44, 0x24, 0x20,                   // mov  [rsp+20h],eax
                  0xE8,   -1,   -1,   -1,   -1,             // call (row text setup)
                  0x39, 0xB7, 0xB8, 0x01, 0x00, 0x00        // cmp  [rdi+1B8h],esi
                } );
  uint8_t* pPages =
    scan.find ( { 0x48, 0x8D, 0x3D,   -1,   -1,   -1,   -1, // lea  rdi,[pages]
                  0x49, 0x6B, 0xCA, 0x1C,                   // imul rcx,r10,1Ch
                  0x4A, 0x8B, 0x04, 0xCF                    // mov  rax,[rdi+r9*8]
                }, 1, true );

  if (pCall != nullptr && pPages != nullptr)
  {
    SK_FAR_OptionsRowText =
      reinterpret_cast <SK_FAR_OptionsRowText_pfn> (pCall + 13 + *reinterpret_cast <int32_t *> (pCall + 9));
    far_options_pages =
      reinterpret_cast <const uint16_t * const *> (pPages + 7 + *reinterpret_cast <int32_t *> (pPages + 3));

    dll_log->Log ( L"[FAR Window]  Options menu row text setup @ %p, pages @ %p",
                     SK_FAR_OptionsRowText, far_options_pages );
  }
  else
    dll_log->Log (L"[FAR Window]  Options menu row text setup not found; Select Monitor shown on the next visit");
}

// A space between the card and the monitor in the options menu's display name:
//   "NVIDIA GeForce RTX 4090 (PGO27QFS)" instead of "NVIDIA GeForce RTX 4090(PGO27QFS)".
//
//  The name is built in a zeroed buffer of 180h bytes (C0h characters): the card's name, "(",
//    the monitor's name, ")". Card names have at most 128 characters and monitor names 32, so
//      one more character still fits with the terminator.
//
//   mov eax,28h | mov [rsp+rbx+60h],ax | inc rdi      ("(" after the card name; rdi = length)
//     becomes
//   mov eax,00280020h | mov [rsp+rbx+60h],eax | add rdi,2   (" (")
static void
SK_FAR_SpaceDisplayName (const SK_FAR_CodeScan& scan)
{
  uint8_t* pCode =
    scan.find ( { 0xB8, 0x28, 0x00, 0x00, 0x00,             // mov  eax,28h
                  0x66, 0x89, 0x44, 0x1C, 0x60,             // mov  [rsp+rbx+60h],ax
                  0x48, 0xFF, 0xC7,                         // inc  rdi
                  0x48, 0x8D, 0x4C, 0x24, 0x38,             // lea  rcx,[rsp+38h]
                  0xE8                                      // call (the monitor's name)
                }, 1, true );

  if (pCode == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Display name in the options menu not found; left as is");
    return;
  }

  static constexpr uint8_t fix [] = {
    0xB8, 0x20, 0x00, 0x28, 0x00,                           // mov  eax,00280020h
    0x89, 0x44, 0x1C, 0x60,                                 // mov  [rsp+rbx+60h],eax
    0x48, 0x83, 0xC7, 0x02                                  // add  rdi,2
  };

  DWORD dwOldProt = 0;

  if (! VirtualProtect (pCode, sizeof (fix), PAGE_EXECUTE_READWRITE, &dwOldProt))
    return;

  memcpy (pCode, fix, sizeof (fix));

  FlushInstructionCache (GetCurrentProcess (), pCode, sizeof (fix));
  VirtualProtect        (pCode, sizeof (fix), dwOldProt, &dwOldProt);

  dll_log->Log (L"[FAR Window]  Space before the monitor in the options menu's display name @ %p", pCode);
}

// The display the open options menu shows, from (old) to (adapter, output); runs on the render
//   thread, as the menu does
static void
SK_FAR_OptionsMenuFollow (int old_adapter, int old_output, int adapter, int output)
{
  uint8_t* pMenu = far_options_menu.load ();

  if (pMenu == nullptr || GetTickCount64 () - far_options_menu_seen.load () > 250)
    return;

  __try
  {
    int* menu_output  = reinterpret_cast <int *> (pMenu + 0x78);
    int* menu_adapter = reinterpret_cast <int *> (pMenu + 0x2F0);

    // Only the copy of the display that was in use; a choice made in the menu but not yet
    //   confirmed stays
    if (*menu_adapter == old_adapter && *menu_output == old_output)
    {
      *menu_adapter = adapter;
      *menu_output  = output;

      far_options_redraw = true;

      dll_log->Log ( L"[FAR Window]  Options menu display %d:%d -> %d:%d",
                       old_adapter, old_output, adapter, output );
    }
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { far_options_menu = nullptr; }
}

// Called every frame.  Two cheap checks, and writes only when one of them finds a change:
//
//  * The window's monitor changed: that monitor becomes the game's current and selected
//      display.
//  * SystemData.dat was loaded after the values were set (the game loads it after its first
//      frame, which puts back the saved position): set it again, as long as the selected
//        display is still the one set here (a change in the options menu moves both).
void
SK_FAR_FollowWindowMonitor (void)
{
  static HMONITOR hLastMonitor = nullptr;

  if (! (far_display_synced && far_display_layout))
    return;

  const uint8_t* pRenderer = *far_renderer_ptr;

  if (pRenderer == nullptr)
    return;

  uint8_t* pDisplayMgr =
    *reinterpret_cast <uint8_t * const *> (pRenderer + far_display_mgr_ofs);

  if (pDisplayMgr == nullptr)
    return;

  int* current  = reinterpret_cast <int *> (pDisplayMgr + 0x118);
  int* selected = reinterpret_cast <int *> (pDisplayMgr + 0x120);

  if ( far_display_applied >= 0 && *far_sysdata_display != far_display_applied &&
       ((selected [0] << 8) | selected [1]) == far_display_applied )
  {
    dll_log->Log ( L"[FAR Window]  SystemData display index reloaded as %d:%d; set back to %d:%d",
                     *far_sysdata_display >> 8, *far_sysdata_display & 0xFF,
                       far_display_applied >> 8, far_display_applied & 0xFF );

    *far_sysdata_display = far_display_applied;
  }

  // The window's own monitor: Special K's tracked one can lag behind a move
  const HMONITOR hMonitor =
    IsWindow (game_window.hWnd) ? MonitorFromWindow (game_window.hWnd, MONITOR_DEFAULTTONULL)
                                : SK_GetCurrentRenderBackend ().monitor;

  if (hMonitor == nullptr || hMonitor == hLastMonitor)
    return;


  // The first monitor seen is only a starting point.  At the first frame it can still be
  //   where Windows put the new window (the primary display), before the game centers it
  //     on its selected display; following it would make that the selected display, and
  //       the game's next placement would then move the window there.
  if (std::exchange (hLastMonitor, hMonitor) == nullptr)
    return;

  const uint8_t* pCards =
    *reinterpret_cast <uint8_t * const *> (pDisplayMgr + 0x128);
  const int      cards  =
    *reinterpret_cast <const int *>       (pDisplayMgr + 0x130);

  if (pCards == nullptr || cards <= 0 || cards > 0xFF)
    return;

  for ( int adapter = 0 ; adapter < cards ; ++adapter )
  {
    const uint8_t* pCard     = pCards + adapter * 0x118;
    const uint8_t* pOutputs  = *reinterpret_cast <uint8_t * const *> (pCard + 0x108);
    const int      outputs   = *reinterpret_cast <const int *>       (pCard + 0x110);

    if (pOutputs == nullptr || outputs <= 0 || outputs > 0xFF)
      continue;

    for ( int output = 0 ; output < outputs ; ++output )
    {
      // By the entry's desktop rectangle (+A4h), as the window placement does: the DXGI output
      //   kept at +80h is not always this entry's (with two monitors it was the other one's, and
      //     each move selected the other display)
      const RECT rcOut = *reinterpret_cast <const RECT *> (pOutputs + output * 0xB8 + 0xA4);

      if ( rcOut.right <= rcOut.left || rcOut.bottom <= rcOut.top ||
           MonitorFromRect (&rcOut, MONITOR_DEFAULTTONULL) != hMonitor )
        continue;

      const int index = (adapter << 8) | output;

      if (current  [0] != adapter || current  [1] != output ||
          selected [0] != adapter || selected [1] != output || *far_sysdata_display != index)
      {
        dll_log->Log ( L"[FAR Window]  Window moved to %ws: display %d:%d -> %d:%d "
                       L"(SystemData was %d:%d)",
                         reinterpret_cast <const wchar_t *> (pOutputs + output * 0xB8),
                           selected [0], selected [1], adapter, output,
                             *far_sysdata_display >> 8, *far_sysdata_display & 0xFF );

        SK_FAR_OptionsMenuFollow (selected [0], selected [1], adapter, output);

        current  [0] = adapter; current  [1] = output;
        selected [0] = adapter; selected [1] = output;

        *far_sysdata_display = index;
      }

      far_display_applied = index;

      return;
    }
  }
}

// Window on its display before the swap chain is created.
//
//  The game creates its window at CW_USEDEFAULT (Windows puts it on the primary display),
//    creates the device and the swap chain, and only then centers the window on the display
//      it picked from Graphic.ini. Started on another display than the primary one, the swap
//        chain was created on the primary display and moved a moment later.
//
//  The function that creates the swap chain gets the display manager, the window and the
//    chosen (card, monitor) pair. Before it runs, the window is centered on that monitor
//      (its desktop rectangle from the game's own list), unless it is already there. The
//        game's own placement afterwards then leaves it on the same display.
//
//   mov [rsp+8],rbx | mov [rsp+10h],rbp | mov [rsp+18h],rsi | push rdi,r12,r13,r14,r15 |
//     sub rsp,70h | movsxd rax,[r9] | xor ebx,ebx | mov r10,[rcx+128h] | mov r12,r8 | movss
using SK_FAR_CreateGameSwapChain_pfn = int (__fastcall *)(uint8_t*, void*, HWND, const int*, void*, void*);
static SK_FAR_CreateGameSwapChain_pfn SK_FAR_CreateGameSwapChain_Original = nullptr;

static int
__fastcall
SK_FAR_CreateGameSwapChain_Detour (uint8_t* pDisplayMgr, void* a2, HWND hWnd, const int* pPair, void* a5, void* a6)
{
  if (pDisplayMgr != nullptr && pPair != nullptr && IsWindow (hWnd))
  {
    const int      adapter = pPair [0];
    const int      output  = pPair [1];
    const uint8_t* pCards  = *reinterpret_cast <uint8_t * const *> (pDisplayMgr + 0x128);
    const int      cards   = *reinterpret_cast <const int *>       (pDisplayMgr + 0x130);

    if (pCards != nullptr && adapter >= 0 && adapter < cards)
    {
      const uint8_t* pOutputs = *reinterpret_cast <uint8_t * const *> (pCards + adapter * 0x118 + 0x108);
      const int      outputs  = *reinterpret_cast <const int *>       (pCards + adapter * 0x118 + 0x110);

      if (pOutputs != nullptr && output >= 0 && output < outputs)
      {
        const uint8_t* pOutput = pOutputs + output * 0xB8;
        const RECT     rcOut   = *reinterpret_cast <const RECT *> (pOutput + 0xA4);
        RECT           rcWnd   = { };

        if ( rcOut.right > rcOut.left && rcOut.bottom > rcOut.top &&
             GetWindowRect (hWnd, &rcWnd) &&
             MonitorFromWindow (hWnd, MONITOR_DEFAULTTONEAREST) !=
             MonitorFromRect   (&rcOut, MONITOR_DEFAULTTONEAREST) )
        {
          const int w = rcWnd.right  - rcWnd.left;
          const int h = rcWnd.bottom - rcWnd.top;
          const int x = rcOut.left + std::max (0L, ((rcOut.right  - rcOut.left) - w) / 2);
          const int y = rcOut.top  + std::max (0L, ((rcOut.bottom - rcOut.top)  - h) / 2);

          // The window belongs to this thread at startup; from another one, don't wait on it
          const bool same_thread =
            GetWindowThreadProcessId (hWnd, nullptr) == GetCurrentThreadId ();

          SetWindowPos ( hWnd, nullptr, x, y, 0, 0,
                           SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                             (same_thread ? 0 : SWP_ASYNCWINDOWPOS) );

          dll_log->Log ( L"[FAR Window]  Window placed on %ws (display %d:%d) before the swap chain"
                         L" is created: (%d,%d) -> (%d,%d)%ws",
                           reinterpret_cast <const wchar_t *> (pOutput), adapter, output,
                             rcWnd.left, rcWnd.top, x, y, same_thread ? L"" : L" (async)" );
        }
      }
    }
  }

  return
    SK_FAR_CreateGameSwapChain_Original (pDisplayMgr, a2, hWnd, pPair, a5, a6);
}

static void
SK_FAR_PlaceWindowBeforeSwapChain (const SK_FAR_CodeScan& scan)
{
  if (! far_display_layout)
    return;

  uint8_t* pFunc =
    scan.find ( { 0x48, 0x89, 0x5C, 0x24, 0x08,             // mov  [rsp+8],rbx
                  0x48, 0x89, 0x6C, 0x24, 0x10,             // mov  [rsp+10h],rbp
                  0x48, 0x89, 0x74, 0x24, 0x18,             // mov  [rsp+18h],rsi
                  0x57, 0x41, 0x54, 0x41, 0x55,             // push rdi | push r12 | push r13
                  0x41, 0x56, 0x41, 0x57,                   // push r14 | push r15
                  0x48, 0x83, 0xEC, 0x70,                   // sub  rsp,70h
                  0x49, 0x63, 0x01,                         // movsxd rax,[r9]
                  0x33, 0xDB,                               // xor  ebx,ebx
                  0x4C, 0x8B, 0x91, 0x28, 0x01, 0x00, 0x00, // mov  r10,[rcx+128h]
                  0x4D, 0x8B, 0xE0,                         // mov  r12,r8
                  0xF3, 0x0F, 0x10                          // movss
                }, 1, true );

  if (pFunc == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Swap chain setup not found; window not placed before it");
    return;
  }

  if ( MH_OK ==
         SK_CreateFuncHook ( L"NieR:Automata Swap Chain Setup", pFunc,
                               SK_FAR_CreateGameSwapChain_Detour,
         static_cast_p2p <void> (&SK_FAR_CreateGameSwapChain_Original) ) &&
       MH_OK == SK_EnableHook (pFunc) )
  {
    dll_log->Log (L"[FAR Window]  Window placed on its display before the swap chain @ %p", pFunc);
  }
}

// Manual culling (2021+ code): LodMod's DisableManualCulling, with its culling lists.
//
//  Map data holds trigger volumes, each with a list of models (area id + name) to hide while
//    the camera is inside it. These lists are how the game hides geometry of places that
//      overlap in space, but they also hide far more than needed, which shows as pop-in.
//
//  Every frame, the culling update picks the volume the camera is in; when it changes, it sets
//    a "changed" flag and every map model asks ShouldBeCulled (area, name) again (1 = hide).
//      ShouldBeCulled sets a "done" flag, which clears the "changed" flag on the next update.
//
//   ShouldBeCulled: mov [rsp+8],rbx | mov [rsp+10h],rsi | push rdi | sub rsp,20h |
//     cmp dword ptr [transition],0 | mov rdi,rdx | mov esi,ecx | mov dword ptr [done],1 | je
//
//   The "changed" flag is the dword before [transition] in every 2021+ build.
//
//  Area ids: a model's area (ecx) is digit-coded, 0x11617 = stage 1, map cell 16,17 (decimal
//    digits). LodMod's player area is the low bytes of the two ints of the current map cell,
//      in raw hex (0x0f13 = cell 15,19), as its [HardFilteredModels] lists them.
//
//   Current cell: je | cmp [cell_x],edi | jne | cmp [cell_z],ebx | jne | mov edx,ebp | mov [...],edx
//
//  Off, as LodMod does: simple models (names with low, lod, dummy, distant or far, except nolow
//    without far) and [SoftFilteredModels] still ask the game; every other model is drawn.
//    [HardFilteredModels] models are always hidden in their player area.
//      LodMod.ini format: model_name = model_area   (soft)
//                         0x<model area>_<model_name> = player_area   (hard)
//
//  FAR's overrides (FAR_Culling.ini) draw or hide a model, or leave it to the game, in one of the
//    game's culling triggers (the volume the camera is in, where the game itself decides), in a
//      map cell (173 m, as LodMod's hard list), or everywhere. They win over LodMod's lists:
//        [Trigger 0x<area>:<index>] / [Cell 0x<player area>] / [Everywhere]
//          0x<model area>_<model_name> = draw | hide | game
//    Debug Tools > View > Manual Culling lists every model checked in the current place with
//      the game's answer and FAR's (FAR asks the game too); its Draw checkboxes, and
//        FAR.Debug culling, write this file. Blink flips one model to find it on screen, and
//          marks it there (its box, name and distance, or an arrow at the screen edge).
//
//  Where a model is: each map block is an entity (MapInstance) whose meshes are the models.
//    Block: +50 world position, [+3A0] meshes (0x70 each, count +3A8; +20 box centre and +30
//      half size, block-local), [+8D0] culling entries (0x18 each, count +8D8; +8 the name
//        ShouldBeCulled gets). Entry i is mesh i. Found by the name pointer, in the entity table.
//
//   Blocks come in two layers, told apart by +668 (area): 1xxxx / 3xxxx are the near detail,
//     one per hex cell (the camera's and its 6 neighbours, 173.2 m apart); 4xxxx are the far
//       versions, one per group of 7 cells (458 m apart), covering everything further. The same
//         model is in both, at the same place, under its own name pointer; both ask ShouldBeCulled.
//
//   Entity lookup: mov edx,[rcx] | test edx,edx | je | mov eax,edx | sar eax,8 | movzx ecx,ax |
//     cmp ecx,[capacity] | jae | shl rcx,4 | add rcx,[table] | ...   (entry: handle, info*;
//       info +08 name, +2C & 3 = dead, +60 object)
//   Camera: sub rsp,38h | mov rax,[camera] | (mov r10,rcx |) mov [rsp+20h],rax | lea r9,[rax+40h] |
//     lea r8,[rax+258h] | call   (camera: view +0, view * projection +80, inverse view +C0)
//
//   Trigger store in the culling update: mov [area],r14d | mov [index],r15w | mov [table],r12 |
//     mov [changed],edx   (index FFFFh: no trigger)
using SK_FAR_ShouldBeCulled_pfn = int (*)(uint32_t area, const char* name);

static SK_FAR_ShouldBeCulled_pfn SK_FAR_ShouldBeCulled_Original = nullptr;

// An override in FAR_Culling.ini: Auto = none (the rules decide), Game = the game decides
enum class far_cull_act_e   : uint8_t { Auto, Draw, Hide, Game };
enum class far_cull_scope_e : uint8_t { Trigger, Cell, Everywhere };

// What decided a model, in the order FAR asks
enum class far_cull_src_e   : uint8_t {
  Trigger, Cell, Everywhere, // FAR_Culling.ini, by scope
  Hard,                      // LodMod.ini [HardFilteredModels]: hidden in a map cell
  Camp,                      // the Resistance Camp's stand-in, hidden while the camp is loaded
  StandIn,                   // a distant stand-in: the game decides
  Soft,                      // LodMod.ini [SoftFilteredModels]: the game decides
  Rule                       // anything else: drawn
};

using far_cull_list_t = std::unordered_map <std::string, far_cull_act_e>; // "0x1617_name" -> action

static struct far_culling_s {
  volatile LONG*  pChanged   = nullptr;
  volatile LONG*  pDone      = nullptr;
  const int32_t*  pCell      = nullptr; // x, z
  const uint32_t* pTrigArea  = nullptr;
  const uint16_t* pTrigIndex = nullptr;
  uint8_t* const* ppCamera   = nullptr;
  const uint32_t* pEntityCap = nullptr;
  uint8_t* const* ppEntities = nullptr;

  SRWLOCK         lock       = SRWLOCK_INIT;
  std::unordered_map <int, std::vector <std::string>> soft; // model area -> names
  std::unordered_map <int, std::vector <std::string>> hard; // player area -> "0x1617_name"
  std::wstring    list_file;
  size_t          soft_count = 0,
                  hard_count = 0;

  // FAR_Culling.ini
  std::unordered_map <uint64_t, far_cull_list_t> by_trigger; // (area << 16) | index
  std::unordered_map <int,      far_cull_list_t> by_cell;    // LodMod's player area
  far_cull_list_t                                everywhere;
  std::wstring                                   far_file;

  // Blink: one model drawn and hidden in turn, to find it on screen
  std::string     blink_key;
  const char*     blink_name  = nullptr; // the game's, to find the model
  bool            blink_phase = false;
  DWORD           blink_next  = 0,
                  blink_end   = 0,
                  blink_find  = 0;       // next try to find it
  bool            blink_found = false;
  float           blink_center [3] = { },
                  blink_half   [3] = { };

  // Every model checked in the current place (trigger, or map cell outside of triggers)
  struct model_s {
    std::string    key;  // "0x1617_name", lower case
    std::string    name; // as the game names it
    const char*    game_name; // the game's own string, which identifies the model
    far_cull_act_e act;  // what src says: Draw, Hide or Game
    far_cull_src_e src;
    bool           game; // the game hides it
    bool           hide; // FAR hides it (Blink aside)
  };

  SRWLOCK               seen_lock  = SRWLOCK_INIT;
  uint64_t              seen_place = UINT64_MAX;
  std::vector <model_s> seen;

  int             last_cell  = -2;

  volatile LONG   calls      = 0,
                  hidden     = 0;
  bool            log        = false;

  // Notes on FAR_Culling.ini entries ("key = draw ; note"), by "<section>\n<key>"
  std::unordered_map <std::string, std::string> notes;

  // The model the mouse is over in the window, marked like Blink's
  std::string     hover_key;
  const char*     hover_name = nullptr;
  DWORD           hover_time = 0;

  // The loaded map blocks, read every 0.5 s: model boxes by the game's name pointer, and each block
  struct box_s   { float center [3], half [3]; uint32_t block; }; // block: its map block's area
  struct block_s { uint32_t area; float pos [3]; int models; };

  SRWLOCK         box_lock    = SRWLOCK_INIT;
  std::unordered_map <const char*, box_s> boxes;
  std::vector <block_s> blocks;
  DWORD           boxes_next  = 0;
  volatile LONG   camp_loaded = 0; // the Resistance Camp's block (area 1420)
} far_culling;

static int
SK_FAR_GetCullingPlayerArea (void)
{
  if (far_culling.pCell == nullptr)
    return -1;

  return ( static_cast <uint8_t> (far_culling.pCell [0]) << 8 ) |
           static_cast <uint8_t> (far_culling.pCell [1]);
}

// (area << 16) | index of the game's culling trigger the camera is in, UINT64_MAX if none
static uint64_t
SK_FAR_GetCullingTrigger (void)
{
  if (far_culling.pTrigArea == nullptr || far_culling.pTrigIndex == nullptr)
    return UINT64_MAX;

  const uint16_t index = *far_culling.pTrigIndex;

  if (index == 0xFFFF)
    return UINT64_MAX;

  return ( static_cast <uint64_t> (*far_culling.pTrigArea) << 16 ) | index;
}

// The trigger, or the map cell outside of triggers (top bits set)
static uint64_t
SK_FAR_GetCullingPlace (void)
{
  const uint64_t trig = SK_FAR_GetCullingTrigger ();

  return trig != UINT64_MAX ? trig
                            : 0xFFFF000000000000ULL | static_cast <uint16_t> (SK_FAR_GetCullingPlayerArea ());
}

// Next frame, every map model asks ShouldBeCulled again
static void
SK_FAR_RecheckCulling (void)
{
  if (far_culling.pChanged == nullptr)
    return;

  InterlockedExchange (far_culling.pDone,    0);
  InterlockedExchange (far_culling.pChanged, 1);
}

static const char*
SK_FAR_CullingActName (far_cull_act_e act)
{
  switch (act)
  {
    case far_cull_act_e::Draw: return "draw";
    case far_cull_act_e::Hide: return "hide";
    case far_cull_act_e::Game: return "game";
    default:                   return "auto";
  }
}

static const char*
SK_FAR_CullingScopeName (far_cull_scope_e scope)
{
  switch (scope)
  {
    case far_cull_scope_e::Trigger: return "in this trigger";
    case far_cull_scope_e::Cell:    return "in this map cell";
    default:                        return "everywhere";
  }
}

static size_t
SK_FAR_CountCullingOverrides (void) // lock held
{
  size_t count = far_culling.everywhere.size ();

  for (const auto& [_, list] : far_culling.by_trigger) count += list.size ();
  for (const auto& [_, list] : far_culling.by_cell)    count += list.size ();

  return count;
}

// "0x1617_name" in lower case, as the lists hold them
static std::string
SK_FAR_CullingKey (int area, const char* name)
{
  std::string key = std::format ("0x{:04x}_{}", area & 0xFFFF, name);

  std::transform (key.begin (), key.end (), key.begin (),
                    [](unsigned char c) { return static_cast <char> (std::tolower (c)); });

  return key;
}

// A FAR_Culling.ini section: "Everywhere", "Cell 0x0c12", "Trigger 0x200:46"
static std::string
SK_FAR_CullingSectionName (far_cull_scope_e scope, uint64_t id)
{
  switch (scope)
  {
    case far_cull_scope_e::Trigger: return std::format ("Trigger 0x{:x}:{}", id >> 16, id & 0xFFFF);
    case far_cull_scope_e::Cell:    return std::format ("Cell 0x{:04x}", id & 0xFFFF);
    default:                        return "Everywhere";
  }
}

static void
SK_FAR_LoadCullingLists (void)
{
  std::vector <std::wstring> paths;

  const std::wstring documents = SK_GetDocumentsDir ();

  paths.emplace_back (std::wstring (SK_GetConfigPath ()) + L"LodMod.ini");
  paths.emplace_back (std::wstring (SK_GetHostPath   ()) + L"\\LodMod.ini");
  paths.emplace_back (documents + L"\\My Games\\NieR_Automata\\LodMod.ini");
  paths.emplace_back (documents + L"\\My Games\\NieR_Automata_PC\\LodMod.ini");

  std::unordered_map <int, std::vector <std::string>> soft, hard;
  size_t       soft_count = 0, hard_count = 0;
  std::wstring list_file;

  auto Trim = [](std::wstring s)
  {
    const size_t b = s.find_first_not_of (L" \t");
    const size_t e = s.find_last_not_of  (L" \t");
    return b == std::wstring::npos ? std::wstring () : s.substr (b, e - b + 1);
  };

  auto Lower = [](std::string s)
  {
    std::transform (s.begin (), s.end (), s.begin (),
                      [](unsigned char c) { return static_cast <char> (std::tolower (c)); });
    return s;
  };

  // key = value lines of one section
  auto ForEachEntry = [&](const wchar_t* section, const std::wstring& path, auto&& fn)
  {
    std::vector <wchar_t> buf (256 * 1024);

    const DWORD len =
      GetPrivateProfileSectionW (section, buf.data (), static_cast <DWORD> (buf.size ()), path.c_str ());

    for (const wchar_t* line = buf.data () ; line < buf.data () + len && *line != L'\0' ; line += wcslen (line) + 1)
    {
      std::wstring entry (line);

      const size_t eq = entry.find (L'=');

      if (entry [0] == L';' || entry [0] == L'#' || eq == std::wstring::npos)
        continue;

      std::wstring key   = Trim (entry.substr (0, eq));
      std::wstring value = Trim (entry.substr (eq + 1));

      if ((! key.empty ()) && (! value.empty ()))
        fn (Lower (SK_WideCharToUTF8 (key)), value);
    }
  };

  // Hard entries and FAR's are "0x<area>_<name>"
  auto IsFullName = [](const std::string& name)
  {
    return name.size () >= 7 && name [0] == '0' && name [1] == 'x' && name [6] == '_';
  };

  for (const auto& path : paths)
  {
    if (GetFileAttributesW (path.c_str ()) == INVALID_FILE_ATTRIBUTES)
      continue;

    list_file = path;

    ForEachEntry (L"SoftFilteredModels", path, [&](std::string name, const std::wstring& value)
    {
      soft [static_cast <int> (wcstol (value.c_str (), nullptr, 0) & 0xFFFF)].emplace_back (std::move (name));
      ++soft_count;
    });

    ForEachEntry (L"HardFilteredModels", path, [&](std::string name, const std::wstring& value)
    {
      if (! IsFullName (name))
        return;

      hard [static_cast <int> (wcstol (value.c_str (), nullptr, 0) & 0xFFFF)].emplace_back (std::move (name));
      ++hard_count;
    });

    break;
  }

  // FAR's own: [Trigger 0x<area>:<index>], [Cell 0x<player area>], [Everywhere]
  //   with 0x<model area>_<model name> = draw | hide | game
  std::unordered_map <uint64_t, far_cull_list_t> by_trigger;
  std::unordered_map <int,      far_cull_list_t> by_cell;
  far_cull_list_t                                everywhere;
  std::unordered_map <std::string, std::string>  notes;
  size_t                                         far_count = 0;

  const std::wstring far_file =
    std::wstring (SK_GetConfigPath ()) + L"FAR_Culling.ini";

  if (GetFileAttributesW (far_file.c_str ()) != INVALID_FILE_ATTRIBUTES)
  {
    std::vector <wchar_t> names (64 * 1024);

    const DWORD len =
      GetPrivateProfileSectionNamesW (names.data (), static_cast <DWORD> (names.size ()), far_file.c_str ());

    for (const wchar_t* section = names.data () ; section < names.data () + len && *section != L'\0' ; section += wcslen (section) + 1)
    {
      far_cull_list_t* list = nullptr;
      std::string      section_name; // as FAR writes it, for the notes

      if (_wcsicmp (section, L"Everywhere") == 0)
      {
        list         = &everywhere;
        section_name = SK_FAR_CullingSectionName (far_cull_scope_e::Everywhere, 0);
      }

      else if (_wcsnicmp (section, L"Cell ", 5) == 0)
      {
        const int cell = static_cast <int> (wcstol (section + 5, nullptr, 0) & 0xFFFF);

        list         = &by_cell [cell];
        section_name = SK_FAR_CullingSectionName (far_cull_scope_e::Cell, cell);
      }

      else if (_wcsnicmp (section, L"Trigger ", 8) == 0)
      {
        wchar_t*   end  = nullptr;
        const auto area = wcstoul (section + 8, &end, 0);

        if (end == nullptr || *end != L':')
          continue;

        const auto     index = wcstoul (end + 1, nullptr, 0);
        const uint64_t trig  = (static_cast <uint64_t> (area) << 16) | (index & 0xFFFF);

        list         = &by_trigger [trig];
        section_name = SK_FAR_CullingSectionName (far_cull_scope_e::Trigger, trig);
      }

      if (list == nullptr)
        continue;

      ForEachEntry (section, far_file, [&](std::string name, const std::wstring& value_and_note)
      {
        // "draw ; a note"
        const size_t       semi  = value_and_note.find (L';');
        const std::wstring value = Trim (value_and_note.substr (0, semi));
        const std::wstring note  = semi == std::wstring::npos ? std::wstring ()
                                                              : Trim (value_and_note.substr (semi + 1));

        far_cull_act_e act = far_cull_act_e::Auto;

        if      (_wcsicmp (value.c_str (), L"draw") == 0) act = far_cull_act_e::Draw;
        else if (_wcsicmp (value.c_str (), L"hide") == 0) act = far_cull_act_e::Hide;
        else if (_wcsicmp (value.c_str (), L"game") == 0) act = far_cull_act_e::Game;

        if (act == far_cull_act_e::Auto || (! IsFullName (name)))
          return;

        if (! note.empty ())
          notes [section_name + "\n" + name] = SK_WideCharToUTF8 (note);

        (*list) [std::move (name)] = act;
        ++far_count;
      });
    }
  }

  AcquireSRWLockExclusive (&far_culling.lock);

  far_culling.soft       = std::move (soft);
  far_culling.hard       = std::move (hard);
  far_culling.soft_count = soft_count;
  far_culling.hard_count = hard_count;
  far_culling.list_file  = list_file;
  far_culling.by_trigger = std::move (by_trigger);
  far_culling.by_cell    = std::move (by_cell);
  far_culling.everywhere = std::move (everywhere);
  far_culling.notes      = std::move (notes);
  far_culling.far_file   = far_file;

  ReleaseSRWLockExclusive (&far_culling.lock);

  if (list_file.empty ())
    dll_log->Log (L"[FAR LOD   ]  No LodMod.ini found for the culling lists");
  else
    dll_log->Log ( L"[FAR LOD   ]  Culling lists from %ws: %zu soft, %zu hard",
                     list_file.c_str (), soft_count, hard_count );

  dll_log->Log ( L"[FAR LOD   ]  Culling overrides from %ws: %zu",
                   far_file.c_str (), far_count );
}

// Writes FAR_Culling.ini (sections and entries sorted)
static bool
SK_FAR_SaveCullingOverrides (void)
{
  using entries_t = std::vector <std::pair <std::string, far_cull_act_e>>;

  auto Sorted = [](const far_cull_list_t& list)
  {
    entries_t entries (list.cbegin (), list.cend ());
    std::sort (entries.begin (), entries.end ());
    return entries;
  };

  std::vector <std::pair <std::string, entries_t>> sections;
  std::unordered_map <std::string, std::string>   notes;
  std::wstring                                    path;

  AcquireSRWLockShared (&far_culling.lock);

  if (! far_culling.everywhere.empty ())
    sections.emplace_back (SK_FAR_CullingSectionName (far_cull_scope_e::Everywhere, 0), Sorted (far_culling.everywhere));

  std::vector <int> cells;
  for (const auto& [cell, _] : far_culling.by_cell) cells.push_back (cell);
  std::sort (cells.begin (), cells.end ());

  for (const int cell : cells)
    sections.emplace_back (SK_FAR_CullingSectionName (far_cull_scope_e::Cell, cell), Sorted (far_culling.by_cell [cell]));

  std::vector <uint64_t> triggers;
  for (const auto& [trig, _] : far_culling.by_trigger) triggers.push_back (trig);
  std::sort (triggers.begin (), triggers.end ());

  for (const uint64_t trig : triggers)
    sections.emplace_back (SK_FAR_CullingSectionName (far_cull_scope_e::Trigger, trig),
                             Sorted (far_culling.by_trigger [trig]));

  notes = far_culling.notes;
  path  = far_culling.far_file;

  ReleaseSRWLockShared (&far_culling.lock);

  FILE* f = _wfopen (path.c_str (), L"wb");

  if (f == nullptr)
  {
    dll_log->Log (L"[FAR LOD   ]  Cannot write %ws", path.c_str ());
    return false;
  }

  fputs ( "; FAR manual culling overrides, written by Debug Tools > View > Manual Culling\r\n"
          ";   and by FAR.Debug culling.\r\n"
          ";\r\n"
          ";  Sections: [Trigger 0x<area>:<index>] (one of the game's culling triggers),\r\n"
          ";            [Cell 0x<player area>] (a map cell, as LodMod.ini numbers them), [Everywhere]\r\n"
          ";  Entries:  0x<model area>_<model name> = draw | hide | game (the game decides)\r\n"
          ";            optionally followed by ; and a note\r\n"
          ";\r\n"
          ";  A trigger's entry wins over a cell's, which wins over one everywhere; all of them\r\n"
          ";    win over LodMod.ini's lists.\r\n", f );

  for (const auto& [section, entries] : sections)
  {
    if (entries.empty ())
      continue;

    fprintf (f, "\r\n[%s]\r\n", section.c_str ());

    for (const auto& [key, act] : entries)
    {
      const auto note = notes.find (section + "\n" + key);

      if (note != notes.cend () && (! note->second.empty ()))
        fprintf (f, "%s = %s ; %s\r\n", key.c_str (), SK_FAR_CullingActName (act), note->second.c_str ());
      else
        fprintf (f, "%s = %s\r\n", key.c_str (), SK_FAR_CullingActName (act));
    }
  }

  fclose (f);

  return true;
}

// The override at a scope for the current place (Auto: none)
static far_cull_act_e
SK_FAR_GetCullingOverride (far_cull_scope_e scope, const std::string& key)
{
  const uint64_t trig = SK_FAR_GetCullingTrigger    ();
  const int      cell = SK_FAR_GetCullingPlayerArea ();

  far_cull_act_e act = far_cull_act_e::Auto;

  AcquireSRWLockShared (&far_culling.lock);

  const far_cull_list_t* list = nullptr;

  switch (scope)
  {
    case far_cull_scope_e::Trigger:
      if (const auto it = far_culling.by_trigger.find (trig); it != far_culling.by_trigger.cend ())
        list = &it->second;
      break;
    case far_cull_scope_e::Cell:
      if (const auto it = far_culling.by_cell.find (cell); it != far_culling.by_cell.cend ())
        list = &it->second;
      break;
    default:
      list = &far_culling.everywhere;
      break;
  }

  if (list != nullptr)
    if (const auto it = list->find (key); it != list->cend ())
      act = it->second;

  ReleaseSRWLockShared (&far_culling.lock);

  return act;
}

// Sets (or with Auto removes, with its note) one entry of FAR_Culling.ini (lock held).
//   id: the trigger ((area << 16) | index) or the map cell; unused everywhere.
static void
SK_FAR_SetCullingEntryLocked (far_cull_scope_e scope, uint64_t id, const std::string& key, far_cull_act_e act)
{
  far_cull_list_t& list =
    scope == far_cull_scope_e::Trigger ? far_culling.by_trigger [id]                     :
    scope == far_cull_scope_e::Cell    ? far_culling.by_cell    [static_cast <int> (id)] :
                                         far_culling.everywhere;

  if (act == far_cull_act_e::Auto)
  {
    list.erase              (key);
    far_culling.notes.erase (SK_FAR_CullingSectionName (scope, id) + "\n" + key);
  }
  else
    list [key] = act;

  if (list.empty ())
  {
    if      (scope == far_cull_scope_e::Trigger) far_culling.by_trigger.erase (id);
    else if (scope == far_cull_scope_e::Cell)    far_culling.by_cell.erase    (static_cast <int> (id));
  }
}

// Sets (or with Auto removes) one entry anywhere, saves FAR_Culling.ini and has the game
//   check its models again
static void
SK_FAR_SetCullingEntry (far_cull_scope_e scope, uint64_t id, const std::string& key, far_cull_act_e act)
{
  AcquireSRWLockExclusive      (&far_culling.lock);
  SK_FAR_SetCullingEntryLocked (scope, id, key, act);
  ReleaseSRWLockExclusive      (&far_culling.lock);

  SK_FAR_SaveCullingOverrides ();
  SK_FAR_RecheckCulling       ();
}

// Sets (or with Auto removes) an override for the current place, saves FAR_Culling.ini and
//   has the game check its models again; false if there is no trigger here
static bool
SK_FAR_SetCullingOverride (far_cull_scope_e scope, const std::string& key, far_cull_act_e act)
{
  const uint64_t trig = SK_FAR_GetCullingTrigger    ();
  const int      cell = SK_FAR_GetCullingPlayerArea ();

  if (scope == far_cull_scope_e::Trigger && trig == UINT64_MAX)
    return false;

  SK_FAR_SetCullingEntry ( scope, scope == far_cull_scope_e::Trigger ? trig :
                                  scope == far_cull_scope_e::Cell    ? static_cast <uint64_t> (cell) : 0,
                             key, act );

  return true;
}

// The note of an entry (empty: none, or no such entry); saved at once
static void
SK_FAR_SetCullingNote (far_cull_scope_e scope, uint64_t id, const std::string& key, std::string note)
{
  // One line in the INI file
  std::replace_if (note.begin (), note.end (), [](char c) { return c == '\r' || c == '\n'; }, ' ');

  AcquireSRWLockExclusive (&far_culling.lock);

  const std::string at = SK_FAR_CullingSectionName (scope, id) + "\n" + key;

  if (note.empty ())
    far_culling.notes.erase (at);
  else
    far_culling.notes [at] = note;

  ReleaseSRWLockExclusive (&far_culling.lock);

  SK_FAR_SaveCullingOverrides ();
}

// Every entry of FAR_Culling.ini, in file order (everywhere, cells, triggers; by model)
struct far_cull_entry_s {
  far_cull_scope_e scope;
  uint64_t         id;
  std::string      section, key, note;
  far_cull_act_e   act;
};

static std::vector <far_cull_entry_s>
SK_FAR_GetCullingEntries (void)
{
  std::vector <far_cull_entry_s> entries;

  AcquireSRWLockShared (&far_culling.lock);

  auto Add = [&](far_cull_scope_e scope, uint64_t id, const far_cull_list_t& list)
  {
    const std::string section = SK_FAR_CullingSectionName (scope, id);

    for (const auto& [key, act] : list)
    {
      const auto note = far_culling.notes.find (section + "\n" + key);

      entries.push_back ({ scope, id, section, key,
                           note != far_culling.notes.cend () ? note->second : std::string (), act });
    }
  };

  Add (far_cull_scope_e::Everywhere, 0, far_culling.everywhere);

  for (const auto& [cell, list] : far_culling.by_cell)    Add (far_cull_scope_e::Cell,    static_cast <uint64_t> (cell), list);
  for (const auto& [trig, list] : far_culling.by_trigger) Add (far_cull_scope_e::Trigger, trig,                          list);

  ReleaseSRWLockShared (&far_culling.lock);

  // Everywhere first, then cells, then triggers; by model within each
  std::sort (entries.begin (), entries.end (), [](const auto& a, const auto& b)
  {
    auto Rank = [](far_cull_scope_e s) { return s == far_cull_scope_e::Everywhere ? 0 : s == far_cull_scope_e::Cell ? 1 : 2; };

    return std::make_tuple (Rank (a.scope), a.id, std::cref (a.key)) <
           std::make_tuple (Rank (b.scope), b.id, std::cref (b.key));
  });

  return entries;
}

// Copies LodMod.ini's lists into FAR_Culling.ini, so they can be changed in game: a hard
//   entry becomes hide for its map cell, a soft one game everywhere (soft entries without a
//     model area, 0, cannot be named so and are left to LodMod.ini). Entries already in
//       FAR_Culling.ini are kept. Returns the number added; skipped counts the area-0 ones.
static size_t
SK_FAR_ImportLodModLists (size_t& skipped)
{
  size_t added = 0;
  skipped      = 0;

  AcquireSRWLockExclusive (&far_culling.lock);

  const auto hard = far_culling.hard;
  const auto soft = far_culling.soft;

  for (const auto& [cell, names] : hard)
  {
    auto& list = far_culling.by_cell [cell];

    for (const auto& name : names)
      if (list.emplace (name, far_cull_act_e::Hide).second)
        ++added;

    if (list.empty ())
      far_culling.by_cell.erase (cell);
  }

  for (const auto& [area, names] : soft)
  {
    if (area == 0)
    {
      skipped += names.size ();
      continue;
    }

    for (const auto& name : names)
      if (far_culling.everywhere.emplace (std::format ("0x{:04x}_{}", area, name), far_cull_act_e::Game).second)
        ++added;
  }

  ReleaseSRWLockExclusive (&far_culling.lock);

  if (added != 0)
  {
    SK_FAR_SaveCullingOverrides ();
    SK_FAR_RecheckCulling       ();
  }

  dll_log->Log (L"[FAR LOD   ]  Imported %zu LodMod.ini entries into FAR_Culling.ini (%zu soft entries without a model area left)", added, skipped);

  return added;
}


// Finds a model's world box: the map block (MapInstance) whose culling entry has this name
//   pointer, then that mesh's box. Guarded, since blocks come and go.
static bool
SK_FAR_FindCullingBox (const char* game_name, float center [3], float half [3])
{
  if (game_name == nullptr || far_culling.pEntityCap == nullptr || far_culling.ppEntities == nullptr)
    return false;

  uint8_t* table    = nullptr;
  uint32_t capacity = 0;

  __try
  {
    table    = *far_culling.ppEntities;
    capacity = *far_culling.pEntityCap;
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { return false; }

  if (table == nullptr || capacity > 0x10000)
    return false;

  for (uint32_t i = 0 ; i < capacity ; ++i)
  {
    __try
    {
      const uint8_t* info = *reinterpret_cast <uint8_t* const*> (table + i * 16 + 8);

      if (info == nullptr || (info [0x2C] & 3) != 0 || memcmp (info + 8, "MapInstance", 12) != 0)
        continue;

      const uint8_t* obj = *reinterpret_cast <uint8_t* const*> (info + 0x60);

      if (obj == nullptr)
        continue;

      const int32_t  meshes  = *reinterpret_cast <const int32_t*> (obj + 0x3A8);
      const int32_t  count   = *reinterpret_cast <const int32_t*> (obj + 0x8D8);
      const uint8_t* mesh    = *reinterpret_cast <uint8_t* const*> (obj + 0x3A0);
      const uint8_t* entries = *reinterpret_cast <uint8_t* const*> (obj + 0x8D0);

      if (mesh == nullptr || entries == nullptr || count <= 0 || count > meshes || meshes > 0x10000)
        continue;

      for (int32_t e = 0 ; e < count ; ++e)
      {
        if (*reinterpret_cast <const char* const*> (entries + e * 0x18 + 8) != game_name)
          continue;

        const float* pos   = reinterpret_cast <const float*> (obj  + 0x50);
        const float* scale = reinterpret_cast <const float*> (obj  + 0x70);
        const float* c     = reinterpret_cast <const float*> (mesh + e * 0x70 + 0x20);
        const float* h     = reinterpret_cast <const float*> (mesh + e * 0x70 + 0x30);

        // Blocks are not rotated; scale 1 in all seen, applied anyway if sane
        for (int k = 0 ; k < 3 ; ++k)
        {
          const float s = (scale [k] > 0.01f && scale [k] < 100.0f) ? scale [k] : 1.0f;

          center [k] = pos [k] + c [k] * s;
          half   [k] =           h [k] * s;
        }

        return true;
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
  }

  return false;
}

// The current camera: view and view * projection (row vectors), and the eye
static bool
SK_FAR_GetCullingCamera (float view [16], float view_proj [16], float eye [3])
{
  if (far_culling.ppCamera == nullptr)
    return false;

  __try
  {
    const uint8_t* cam = *far_culling.ppCamera;

    if (cam == nullptr)
      return false;

    memcpy (view,      cam,        sizeof (float) * 16);
    memcpy (view_proj, cam + 0x80, sizeof (float) * 16);
    memcpy (eye,       cam + 0xF0, sizeof (float) *  3); // inverse view, translation
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { return false; }

  return true;
}

// Reads every loaded map block: its models' boxes (up to max_boxes) and the block itself (up to
//   max_blocks). Guarded, since blocks come and go; no C++ objects here for __try.
struct far_cull_box_entry_s { const char* name; far_culling_s::box_s box; };

static void
SK_FAR_ReadMapBlocks ( far_cull_box_entry_s*    boxes,  size_t max_boxes,  size_t& n_boxes,
                       far_culling_s::block_s*  blocks, size_t max_blocks, size_t& n_blocks )
{
  n_boxes  = 0;
  n_blocks = 0;

  if (far_culling.pEntityCap == nullptr || far_culling.ppEntities == nullptr)
    return;

  uint8_t* table    = nullptr;
  uint32_t capacity = 0;

  __try
  {
    table    = *far_culling.ppEntities;
    capacity = *far_culling.pEntityCap;
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { return; }

  if (table == nullptr || capacity > 0x10000)
    return;

  for (uint32_t i = 0 ; i < capacity ; ++i)
  {
    __try
    {
      const uint8_t* info = *reinterpret_cast <uint8_t* const*> (table + i * 16 + 8);

      if (info == nullptr || (info [0x2C] & 3) != 0 || memcmp (info + 8, "MapInstance", 12) != 0)
        continue;

      const uint8_t* obj = *reinterpret_cast <uint8_t* const*> (info + 0x60);

      if (obj == nullptr)
        continue;

      const int32_t  meshes  = *reinterpret_cast <const int32_t*> (obj + 0x3A8);
      const int32_t  count   = *reinterpret_cast <const int32_t*> (obj + 0x8D8);
      const uint8_t* mesh    = *reinterpret_cast <uint8_t* const*> (obj + 0x3A0);
      const uint8_t* entries = *reinterpret_cast <uint8_t* const*> (obj + 0x8D0);

      if (mesh == nullptr || entries == nullptr || count <= 0 || count > meshes || meshes > 0x10000)
        continue;

      const float*   pos   = reinterpret_cast <const float*> (obj + 0x50);
      const float*   scale = reinterpret_cast <const float*> (obj + 0x70);
      const uint32_t area  = *reinterpret_cast <const uint32_t*> (obj + 0x668);

      if (n_blocks < max_blocks)
      {
        auto& block = blocks [n_blocks++];

        block.area    = area;
        block.pos [0] = pos [0];
        block.pos [1] = pos [1];
        block.pos [2] = pos [2];
        block.models  = count;
      }

      for (int32_t e = 0 ; e < count && n_boxes < max_boxes ; ++e)
      {
        const char* name = *reinterpret_cast <const char* const*> (entries + e * 0x18 + 8);

        if (name == nullptr)
          continue;

        const float* c = reinterpret_cast <const float*> (mesh + e * 0x70 + 0x20);
        const float* h = reinterpret_cast <const float*> (mesh + e * 0x70 + 0x30);

        auto& out = boxes [n_boxes++];

        out.name      = name;
        out.box.block = area;

        for (int k = 0 ; k < 3 ; ++k)
        {
          const float s = (scale [k] > 0.01f && scale [k] < 100.0f) ? scale [k] : 1.0f;

          out.box.center [k] = pos [k] + c [k] * s;
          out.box.half   [k] =           h [k] * s;
        }
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
  }
}

// Copies a name the game owns (it may be gone by now)
static bool
SK_FAR_CopyGameName (const char* name, char* out, size_t size)
{
  __try
  {
    size_t i = 0;

    for ( ; i + 1 < size && name [i] != '\0' ; ++i)
      out [i] = name [i];

    out [i] = '\0';
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { out [0] = '\0'; return false; }

  return true;
}

// A model's box from the last read of the map blocks
static bool
SK_FAR_GetCachedCullingBox (const char* game_name, far_culling_s::box_s& box)
{
  AcquireSRWLockShared (&far_culling.box_lock);

  const auto it    = far_culling.boxes.find (game_name);
  const bool found = it != far_culling.boxes.cend ();

  if (found)
    box = it->second;

  ReleaseSRWLockShared (&far_culling.box_lock);

  return found;
}

// The game's name pointer of a model in the current place's list
static const char*
SK_FAR_GetCullingGameName (const std::string& key)
{
  const char* game_name = nullptr;

  AcquireSRWLockShared (&far_culling.seen_lock);

  for (const auto& m : far_culling.seen)
  {
    if (m.key == key)
    {
      game_name = m.game_name;
      break;
    }
  }

  ReleaseSRWLockShared (&far_culling.seen_lock);

  return game_name;
}

// Draws and hides one model in turn for a few seconds (empty key: stop)
static void
SK_FAR_BlinkCulling (const std::string& key)
{
  const DWORD now = GetTickCount ();

  AcquireSRWLockExclusive (&far_culling.lock);

  const bool was_on = (! far_culling.blink_key.empty ()) && far_culling.blink_phase;

  far_culling.blink_key   = key;
  far_culling.blink_name  = key.empty () ? nullptr : SK_FAR_GetCullingGameName (key);
  far_culling.blink_phase = false;
  far_culling.blink_next  = now;
  far_culling.blink_end   = now + 6000;
  far_culling.blink_find  = now;
  far_culling.blink_found = false;

  ReleaseSRWLockExclusive (&far_culling.lock);

  if (was_on)
    SK_FAR_RecheckCulling ();
}

// Once per frame: the cell lists need a recheck when the map cell changes (the game only
//   checks again when the trigger changes), and Blink flips its model
void
SK_FAR_Culling_Tick (void)
{
  if (far_culling.pChanged == nullptr || (! __FAR_DisableManualCulling))
    return;

  bool recheck = false;

  if (const int cell = SK_FAR_GetCullingPlayerArea (); cell != far_culling.last_cell)
  {
    recheck               = far_culling.last_cell != -2;
    far_culling.last_cell = cell;
  }

  AcquireSRWLockExclusive (&far_culling.lock);

  if (! far_culling.blink_key.empty ())
  {
    const DWORD now = GetTickCount ();

    if (static_cast <LONG> (now - far_culling.blink_end) >= 0)
    {
      recheck                 = recheck || far_culling.blink_phase;
      far_culling.blink_key.clear ();
      far_culling.blink_phase = false;
    }

    else if (static_cast <LONG> (now - far_culling.blink_next) >= 0)
    {
      far_culling.blink_phase = ! far_culling.blink_phase;
      far_culling.blink_next  = now + 300;
      recheck                 = true;
    }
  }

  // Where it is, for the marker (tried again every 0.5 s until found)
  const char* find_name = nullptr;

  if ( (! far_culling.blink_key.empty ()) && (! far_culling.blink_found) &&
       static_cast <LONG> (GetTickCount () - far_culling.blink_find) >= 0 )
  {
    find_name              = far_culling.blink_name;
    far_culling.blink_find = GetTickCount () + 500;
  }

  ReleaseSRWLockExclusive (&far_culling.lock);

  if (find_name != nullptr)
  {
    float center [3], half [3];

    if (SK_FAR_FindCullingBox (find_name, center, half))
    {
      AcquireSRWLockExclusive (&far_culling.lock);

      if (far_culling.blink_name == find_name)
      {
        memcpy (far_culling.blink_center, center, sizeof (center));
        memcpy (far_culling.blink_half,   half,   sizeof (half));
        far_culling.blink_found = true;
      }

      ReleaseSRWLockExclusive (&far_culling.lock);
    }
  }

  // The map blocks, every 0.5 s: boxes for the window's marks, and the Resistance Camp
  if (static_cast <LONG> (GetTickCount () - far_culling.boxes_next) >= 0)
  {
    far_culling.boxes_next = GetTickCount () + 500;

    static std::vector <far_cull_box_entry_s>   box_buf   (32768);
    static std::vector <far_culling_s::block_s> block_buf (256);

    size_t n_boxes = 0, n_blocks = 0;

    SK_FAR_ReadMapBlocks ( box_buf.data   (), box_buf.size   (), n_boxes,
                           block_buf.data (), block_buf.size (), n_blocks );

    std::unordered_map <const char*, far_culling_s::box_s> boxes;
    boxes.reserve (n_boxes);

    for (size_t i = 0 ; i < n_boxes ; ++i)
      boxes.emplace (box_buf [i].name, box_buf [i].box);

    std::vector <far_culling_s::block_s> blocks (block_buf.cbegin (), block_buf.cbegin () + n_blocks);

    const bool camp =
      std::any_of (blocks.cbegin (), blocks.cend (), [](const auto& b)
      {
        // 1xxxx and 3xxxx blocks are the near detail (the 7 hex cells around the camera, 173.2 m
        //   apart); 4xxxx are the far versions, one per group of 7 cells (458 m apart), loaded far
        //     beyond the camp. LodMod checks the near ones.
        return (b.area & 0xFFFF) == 0x1420 && (b.area >> 16) < 4;
      });

    AcquireSRWLockExclusive (&far_culling.box_lock);
    far_culling.boxes.swap  (boxes);
    far_culling.blocks.swap (blocks);
    ReleaseSRWLockExclusive (&far_culling.box_lock);

    if (InterlockedExchange (&far_culling.camp_loaded, camp ? 1 : 0) != (camp ? 1 : 0))
    {
      recheck = true;

      dll_log->Log (L"[FAR LOD   ]  Resistance Camp block %ws", camp ? L"loaded" : L"unloaded");
    }
  }

  if (recheck)
    SK_FAR_RecheckCulling ();
}

// FAR's decision for one model (lock held): what decided it, and act = Draw, Hide or Game
static far_cull_src_e
SK_FAR_DecideCulling (const std::string& key, int area, uint64_t trig, int cell, far_cull_act_e& act)
{
  auto Find = [&](const auto& map, auto k)
  {
    const auto it = map.find (k);

    if (it == map.cend ())
      return far_cull_act_e::Auto;

    const auto entry = it->second.find (key);

    return entry != it->second.cend () ? entry->second : far_cull_act_e::Auto;
  };

  if (trig != UINT64_MAX && (act = Find (far_culling.by_trigger, trig)) != far_cull_act_e::Auto)
    return far_cull_src_e::Trigger;

  if ((act = Find (far_culling.by_cell, cell)) != far_cull_act_e::Auto)
    return far_cull_src_e::Cell;

  if (const auto it = far_culling.everywhere.find (key); it != far_culling.everywhere.cend ())
  {
    act = it->second;
    return far_cull_src_e::Everywhere;
  }

  auto InList = [](const auto& map, int k, const std::string& s)
  {
    const auto it = map.find (k);
    return it != map.cend () && std::find (it->second.cbegin (), it->second.cend (), s) != it->second.cend ();
  };

  if (InList (far_culling.hard, cell, key))
  {
    act = far_cull_act_e::Hide;
    return far_cull_src_e::Hard;
  }

  // LodMod's one special case: block 1319 has a crude stand-in of the Resistance Camp building,
  //   drawn next to the real one while the camp's block (1420) is loaded
  if (far_culling.camp_loaded != 0 && key == "0x1319_g11420_dummybuild")
  {
    act = far_cull_act_e::Hide;
    return far_cull_src_e::Camp;
  }

  // The name without its "0x1617_"
  const std::string_view name = std::string_view (key).substr (7);

  auto Has = [&](const char* s) { return name.find (s) != std::string_view::npos; };

  // Distant stand-ins stay cullable; "nolow" marks detailed models the game hides from the
  //   stand-in set, which are kept, except the amusement park's nolowmap_far_01 (a stand-in)
  bool stand_in =
    Has ("low") || Has ("lod") || Has ("dummy") || Has ("distant") || Has ("far");

  if (stand_in && Has ("nolow") && (! Has ("far")))
    stand_in = false;

  if (stand_in)
  {
    act = far_cull_act_e::Game;
    return far_cull_src_e::StandIn;
  }

  if (InList (far_culling.soft, area, std::string (name)) || InList (far_culling.soft, 0, std::string (name)))
  {
    act = far_cull_act_e::Game;
    return far_cull_src_e::Soft;
  }

  act = far_cull_act_e::Draw;
  return far_cull_src_e::Rule;
}

// "Hidden (LodMod hard list)", "Drawn (game decides: distant stand-in)", ...
static std::string
SK_FAR_CullingStatus (const far_culling_s::model_s& m)
{
  const char* why = "";

  switch (m.src)
  {
    case far_cull_src_e::Trigger:    why = "override, this trigger";  break;
    case far_cull_src_e::Cell:       why = "override, this map cell"; break;
    case far_cull_src_e::Everywhere: why = "override, everywhere";    break;
    case far_cull_src_e::Hard:       why = "LodMod hard list";        break;
    case far_cull_src_e::Camp:       why = "the real camp is loaded"; break;
    case far_cull_src_e::StandIn:    why = "distant stand-in";        break;
    case far_cull_src_e::Soft:       why = "LodMod soft list";        break;
    case far_cull_src_e::Rule:       return "Drawn";
  }

  return std::format ( "{} ({}{})", m.hide ? "Hidden" : "Drawn",
                         m.act == far_cull_act_e::Game ? "game decides: " : "", why );
}

static int
SK_FAR_ShouldBeCulled_Detour (uint32_t area_full, const char* name)
{
  if ((! __FAR_DisableManualCulling) || name == nullptr)
    return SK_FAR_ShouldBeCulled_Original (area_full, name);

  // The game's own answer, to list what FAR does instead (it also sets the "done" flag)
  const bool game_hides =
    SK_FAR_ShouldBeCulled_Original (area_full, name) != 0;

  const int         area = static_cast <int> (area_full & 0xFFFF);
  const uint64_t    trig = SK_FAR_GetCullingTrigger    ();
  const int         cell = SK_FAR_GetCullingPlayerArea ();
  const std::string key  = SK_FAR_CullingKey (area, name);

  far_cull_act_e act = far_cull_act_e::Auto;

  AcquireSRWLockShared (&far_culling.lock);

  const far_cull_src_e src =
    SK_FAR_DecideCulling (key, area, trig, cell, act);

  const bool blink =
    far_culling.blink_phase && far_culling.blink_key == key;

  ReleaseSRWLockShared (&far_culling.lock);

  const bool hide =
    act == far_cull_act_e::Game ? game_hides
                                : act == far_cull_act_e::Hide;

  // The list of the current place, started over when it changes. A recheck can take several
  //   frames and starts over if asked again, so a model missing from one is not dropped.
  {
    const uint64_t place = SK_FAR_GetCullingPlace ();

    AcquireSRWLockExclusive (&far_culling.seen_lock);

    auto& seen = far_culling.seen;

    if (far_culling.seen_place != place)
    {
      far_culling.seen_place = place;
      seen.clear ();
    }

    auto it =
      std::find_if (seen.begin (), seen.end (), [&](const auto& m) { return m.key == key; });

    if (it == seen.end ())
      seen.push_back ({ key, name, name, act, src, game_hides, hide });
    else
    {
      it->game_name = name;
      it->act       = act;
      it->src       = src;
      it->game = game_hides;
      it->hide = hide;
    }

    ReleaseSRWLockExclusive (&far_culling.seen_lock);
  }

  const bool culled = blink ? (! hide) : hide;

  InterlockedIncrement (&far_culling.calls);

  if (culled)
    InterlockedIncrement (&far_culling.hidden);

  if (far_culling.log)
  {
    const far_culling_s::model_s m { key, name, name, act, src, game_hides, hide };

    dll_log->Log ( L"[FAR LOD   ]  Cull %-3ws (game %-3ws) area %05x (player %04x, trigger %llx): %hs - %hs%ws",
                     culled ? L"yes" : L"no", game_hides ? L"yes" : L"no", area_full, cell, trig, name,
                       SK_FAR_CullingStatus (m).c_str (), blink ? L", blinking" : L"" );
  }

  return culled ? 1 : 0;
}

static void
SK_FAR_InstallManualCulling (const SK_FAR_CodeScan& scan)
{
  uint8_t* pFunc =
    scan.find ( { 0x48, 0x89, 0x5C, 0x24, 0x08,             // mov  [rsp+8],rbx
                  0x48, 0x89, 0x74, 0x24, 0x10,             // mov  [rsp+10h],rsi
                  0x57,                                     // push rdi
                  0x48, 0x83, 0xEC, 0x20,                   // sub  rsp,20h
                  0x83, 0x3D,   -1,   -1,   -1,   -1, 0x00, // cmp  dword ptr [transition],0
                  0x48, 0x8B, 0xFA,                         // mov  rdi,rdx
                  0x8B, 0xF1,                               // mov  esi,ecx
                  0xC7, 0x05,   -1,   -1,   -1,   -1,       // mov  dword ptr [done],1
                  0x01, 0x00, 0x00, 0x00,
                  0x0F, 0x84                                // je
                }, 1, true );

  uint8_t* pCell =
    scan.find ( { 0x74, 0x1A,                               // je
                  0x39, 0x3D,   -1,   -1,   -1,   -1,       // cmp  [cell_x],edi
                  0x75, 0x12,                               // jne
                  0x39, 0x1D,   -1,   -1,   -1,   -1,       // cmp  [cell_z],ebx
                  0x75, 0x0A,                               // jne
                  0x8B, 0xD5,                               // mov  edx,ebp
                  0x89, 0x15                                // mov  [...],edx
                }, 1, true );

  uint8_t* pTrig =
    scan.find ( { 0x44, 0x89, 0x35,   -1,   -1,   -1,   -1, // mov  [area],r14d
                  0x66, 0x44, 0x89, 0x3D,   -1,   -1,   -1,   -1, // mov  [index],r15w
                  0x4C, 0x89, 0x25,   -1,   -1,   -1,   -1, // mov  [table],r12
                  0x89, 0x15                                // mov  [changed],edx
                }, 1, true );

  if (pFunc == nullptr)
  {
    dll_log->Log (L"[FAR LOD   ]  Manual culling not found; DisableManualCulling has no effect");
    return;
  }

  auto Rip = [](uint8_t* pDisp, size_t insn_end)
  {
    int32_t disp;
    memcpy (&disp, pDisp, sizeof (disp));
    return pDisp + insn_end + disp;
  };

  // cmp [rip+d],0 ends 5 bytes after its disp; mov [rip+d],1 ends 8 bytes after
  uint8_t* pTransition = Rip (pFunc + 17, 5);

  far_culling.pDone    = reinterpret_cast <volatile LONG *> (Rip (pFunc + 29, 8));
  far_culling.pChanged = reinterpret_cast <volatile LONG *> (pTransition - 4);

  if (pCell != nullptr)
    far_culling.pCell  = reinterpret_cast <const int32_t *> (Rip (pCell + 4, 4));
  else
    dll_log->Log (L"[FAR LOD   ]  Current map cell not found; [HardFilteredModels] has no effect");

  if (pTrig != nullptr)
  {
    far_culling.pTrigArea  = reinterpret_cast <const uint32_t *> (Rip (pTrig +  3, 4));
    far_culling.pTrigIndex = reinterpret_cast <const uint16_t *> (Rip (pTrig + 11, 4));
  }
  else
    dll_log->Log (L"[FAR LOD   ]  Culling trigger not found; FAR_Culling.ini has no effect");

  // For Blink's marker: the entity table (map blocks) and the current camera
  uint8_t* pEntities =
    scan.find ( { 0x8B, 0x11, 0x85, 0xD2, 0x74,   -1, 0x8B, 0xC2, 0xC1, 0xF8, 0x08, 0x0F, 0xB7, 0xC8,
                  0x3B, 0x0D,   -1,   -1,   -1,   -1,       // cmp  ecx,[capacity]
                  0x73,   -1, 0x48, 0xC1, 0xE1, 0x04,
                  0x48, 0x03, 0x0D,   -1,   -1,   -1,   -1, // add  rcx,[table]
                  0x8B, 0x01, 0x33, 0xC2, 0xA9, 0x00, 0xFF, 0xFF, 0xFF
                }, 1, true );

  uint8_t* pCamera =
    scan.find ( { 0x48, 0x83, 0xEC, 0x38,
                  0x48, 0x8B, 0x05,   -1,   -1,   -1,   -1, // mov  rax,[camera]
                  0x4C, 0x8B, 0xD1, 0x48, 0x89, 0x44, 0x24, 0x20,
                  0x4C, 0x8D, 0x48, 0x40, 0x4C, 0x8D, 0x80, 0x58, 0x02, 0x00, 0x00, 0xE8
                }, 1, true );

  if (pCamera == nullptr) // Compat exes, without the mov r10,rcx
    pCamera =
      scan.find ( { 0x48, 0x83, 0xEC, 0x38,
                    0x48, 0x8B, 0x05,   -1,   -1,   -1,   -1, // mov  rax,[camera]
                    0x48, 0x89, 0x44, 0x24, 0x20,
                    0x4C, 0x8D, 0x48, 0x40, 0x4C, 0x8D, 0x80, 0x58, 0x02, 0x00, 0x00, 0xE8
                  }, 1, true );

  if (pEntities != nullptr && pCamera != nullptr)
  {
    far_culling.pEntityCap = reinterpret_cast <const uint32_t *> (Rip (pEntities + 16, 4));
    far_culling.ppEntities = reinterpret_cast <uint8_t* const *> (Rip (pEntities + 29, 4));
    far_culling.ppCamera   = reinterpret_cast <uint8_t* const *> (Rip (pCamera   +  7, 4));
  }
  else
    dll_log->Log (L"[FAR LOD   ]  Entity table or camera not found; Blink marks nothing on screen");

  SK_FAR_LoadCullingLists ();

  if ( MH_OK ==
         SK_CreateFuncHook ( L"NieR:Automata ShouldBeCulled", pFunc,
                               SK_FAR_ShouldBeCulled_Detour,
         static_cast_p2p <void> (&SK_FAR_ShouldBeCulled_Original) ) &&
       MH_OK == SK_EnableHook (pFunc) )
  {
    dll_log->Log ( L"[FAR LOD   ]  Manual culling @ %p (changed %p, done %p, cell %p, trigger %p:%p, entities %p, camera %p)%ws",
                     pFunc, far_culling.pChanged, far_culling.pDone, far_culling.pCell,
                       far_culling.pTrigArea, far_culling.pTrigIndex, far_culling.ppEntities, far_culling.ppCamera,
                         __FAR_DisableManualCulling ? L": disabled" : L"" );
  }

  else
    far_culling.pChanged = nullptr;
}

// One model on screen: its box, name and distance, or an arrow at the screen edge pointing to
//   it when it is outside the view
static void
SK_FAR_DrawCullingMark ( const std::string& key, const float center [3], const float half [3], ImU32 color,
                         const float view [16], const float vp [16], const float eye [3] )
{
  const ImVec2 size = ImGui::GetIO ().DisplaySize;
  ImDrawList*  draw = ImGui::GetForegroundDrawList ();

  struct clip_s { float x, y, z, w; };

  auto Clip = [&](const float p [3]) -> clip_s
  {
    return { p [0] * vp [0] + p [1] * vp [4] + p [2] * vp [ 8] + vp [12],
             p [0] * vp [1] + p [1] * vp [5] + p [2] * vp [ 9] + vp [13],
             p [0] * vp [2] + p [1] * vp [6] + p [2] * vp [10] + vp [14],
             p [0] * vp [3] + p [1] * vp [7] + p [2] * vp [11] + vp [15] };
  };

  auto Screen = [&](const clip_s& c)
  {
    return ImVec2 ( ( c.x / c.w * 0.5f + 0.5f) * size.x,
                    (-c.y / c.w * 0.5f + 0.5f) * size.y );
  };

  const float dx = center [0] - eye [0],
              dy = center [1] - eye [1],
              dz = center [2] - eye [2];

  const float distance = sqrtf (dx * dx + dy * dy + dz * dz);

  const std::string label =
    std::format ("{}  {:.0f} m", key.substr (7), distance);

  const ImU32 outline = IM_COL32 (  0,   0,   0, 200);

  auto Text = [&](ImVec2 at, const char* text)
  {
    draw->AddText (ImVec2 (at.x + 1.0f, at.y + 1.0f), outline, text);
    draw->AddText (at,                                color,   text);
  };

  const clip_s c = Clip (center);

  const bool on_screen =
    c.w > 0.05f && fabsf (c.x) <= c.w && fabsf (c.y) <= c.w;

  if (on_screen)
  {
    // The box's 12 edges, cut at the near plane
    float corner [8][3];

    for (int i = 0 ; i < 8 ; ++i)
    {
      corner [i][0] = center [0] + ((i & 1) ? half [0] : -half [0]);
      corner [i][1] = center [1] + ((i & 2) ? half [1] : -half [1]);
      corner [i][2] = center [2] + ((i & 4) ? half [2] : -half [2]);
    }

    static constexpr int edges [12][2] =
      { {0,1}, {2,3}, {4,5}, {6,7}, {0,2}, {1,3}, {4,6}, {5,7}, {0,4}, {1,5}, {2,6}, {3,7} };

    constexpr float near_w = 0.05f;

    ImVec2 top_left (FLT_MAX, FLT_MAX);

    for (const auto& edge : edges)
    {
      clip_s a = Clip (corner [edge [0]]),
             b = Clip (corner [edge [1]]);

      if (a.w < near_w && b.w < near_w)
        continue;

      auto Cut = [&](clip_s& behind, const clip_s& front)
      {
        const float t = (near_w - behind.w) / (front.w - behind.w);

        behind = { behind.x + (front.x - behind.x) * t, behind.y + (front.y - behind.y) * t,
                   behind.z + (front.z - behind.z) * t, near_w };
      };

      if (a.w < near_w) Cut (a, b);
      if (b.w < near_w) Cut (b, a);

      const ImVec2 sa = Screen (a),
                   sb = Screen (b);

      draw->AddLine (sa, sb, outline, 4.0f);
      draw->AddLine (sa, sb, color,   2.0f);

      top_left = ImVec2 (std::min ({ top_left.x, sa.x, sb.x }), std::min ({ top_left.y, sa.y, sb.y }));
    }

    top_left.x = std::clamp (top_left.x, 8.0f, std::max (8.0f, size.x - 200.0f));
    top_left.y = std::clamp (top_left.y - ImGui::GetTextLineHeight () - 4.0f, 8.0f, std::max (8.0f, size.y - 24.0f));

    Text (top_left, label.c_str ());
  }

  else
  {
    // Direction to it in view space (x right, y up), whether in front or behind
    const float vx = center [0] * view [0] + center [1] * view [4] + center [2] * view [ 8] + view [12],
                vy = center [0] * view [1] + center [1] * view [5] + center [2] * view [ 9] + view [13];

    const float len = sqrtf (vx * vx + vy * vy);

    const float ux = len > 1e-4f ?  vx / len : 0.0f,
                uy = len > 1e-4f ? -vy / len : 1.0f; // screen y points down

    // From the screen centre to the edge, less a margin
    const float margin = 48.0f;
    const float half_w = size.x * 0.5f - margin,
                half_h = size.y * 0.5f - margin;

    const float t = std::min (fabsf (ux) > 1e-4f ? half_w / fabsf (ux) : FLT_MAX,
                              fabsf (uy) > 1e-4f ? half_h / fabsf (uy) : FLT_MAX);

    const ImVec2 tip (size.x * 0.5f + ux * t, size.y * 0.5f + uy * t);

    const float  s = 22.0f;
    const ImVec2 base (tip.x - ux * s, tip.y - uy * s);
    const ImVec2 l (base.x - uy * s * 0.6f, base.y + ux * s * 0.6f),
                 r (base.x + uy * s * 0.6f, base.y - ux * s * 0.6f);

    draw->AddTriangleFilled (tip, l, r, color);
    draw->AddTriangle       (tip, l, r, outline, 2.0f);

    const ImVec2 text_size = ImGui::CalcTextSize (label.c_str ());

    ImVec2 at (base.x - ux * (text_size.x * 0.5f + 12.0f) - text_size.x * 0.5f,
               base.y - uy * (text_size.y        + 12.0f) - text_size.y * 0.5f);

    at.x = std::clamp (at.x, 8.0f, std::max (8.0f, size.x - text_size.x - 8.0f));
    at.y = std::clamp (at.y, 8.0f, std::max (8.0f, size.y - text_size.y - 8.0f));

    Text (at, label.c_str ());
  }
}

// The marks, every frame: the blinking model (yellow) and the one the mouse is over in the
//   window (cyan)
void
SK_FAR_Culling_DrawMarker (bool)
{
  if (! __FAR_DisableManualCulling)
    return;

  float       center [3], half [3];
  std::string key, hover_key;
  const char* hover_name = nullptr;

  AcquireSRWLockShared (&far_culling.lock);

  const bool found = (! far_culling.blink_key.empty ()) && far_culling.blink_found;

  if (found)
  {
    memcpy (center, far_culling.blink_center, sizeof (center));
    memcpy (half,   far_culling.blink_half,   sizeof (half));
    key = far_culling.blink_key;
  }

  // Hovered this frame or the last few
  if (far_culling.hover_name != nullptr && GetTickCount () - far_culling.hover_time < 100)
  {
    hover_key  = far_culling.hover_key;
    hover_name = far_culling.hover_name;
  }

  ReleaseSRWLockShared (&far_culling.lock);

  far_culling_s::box_s hover_box;

  const bool hover =
    hover_name != nullptr && hover_key != key && SK_FAR_GetCachedCullingBox (hover_name, hover_box);

  float view [16], vp [16], eye [3];

  if ((! (found || hover)) || (! SK_FAR_GetCullingCamera (view, vp, eye)))
    return;

  if (found)
    SK_FAR_DrawCullingMark (key, center, half, IM_COL32 (255, 210, 60, 255), view, vp, eye);

  if (hover)
    SK_FAR_DrawCullingMark (hover_key, hover_box.center, hover_box.half, IM_COL32 (80, 220, 255, 255), view, vp, eye);
}

// FAR Debug window, Manual Culling panel: every model checked in the current place, what FAR
//   does with it and why, and a three-state Draw checkbox per model (draw / hide / no override)
bool
SK_FAR_Culling_Available (void)
{
  return far_culling.pChanged != nullptr && far_culling.pTrigIndex != nullptr;
}

// A copy of the current place's list, sorted by key
static std::vector <far_culling_s::model_s>
SK_FAR_GetCullingModels (void)
{
  std::vector <far_culling_s::model_s> seen;

  const uint64_t place = SK_FAR_GetCullingPlace ();

  AcquireSRWLockShared (&far_culling.seen_lock);

  if (far_culling.seen_place == place)
    seen = far_culling.seen;

  ReleaseSRWLockShared (&far_culling.seen_lock);

  std::sort (seen.begin (), seen.end (),
               [](const auto& a, const auto& b) { return a.key < b.key; });

  return seen;
}

enum class far_cull_show_e { GameHides, All, Overridden, Differs, Suspect };

static bool
SK_FAR_CullingShows (const far_culling_s::model_s& m, far_cull_show_e show, bool suspect)
{
  switch (show)
  {
    case far_cull_show_e::GameHides:  return m.game;
    case far_cull_show_e::Overridden: return m.src <= far_cull_src_e::Everywhere;
    case far_cull_show_e::Differs:    return m.game != m.hide;
    case far_cull_show_e::Suspect:    return suspect;
    default:                          return true;
  }
}

// Models FAR draws though the game hides them, that may look wrong drawn (empty: not suspect):
//   the camera is inside it (the game hides some models from inside), or another drawn model
//     fills about the same space (a stand-in and its detailed model both drawn).
//   One entry per model of seen.
static std::vector <std::string>
SK_FAR_CullingSuspects (const std::vector <far_culling_s::model_s>& seen)
{
  std::vector <std::string> why (seen.size ());

  float view [16], vp [16], eye [3];

  const bool have_eye = SK_FAR_GetCullingCamera (view, vp, eye);

  std::vector <far_culling_s::box_s> box   (seen.size ());
  std::vector <bool>                 found (seen.size (), false);

  AcquireSRWLockShared (&far_culling.box_lock);

  for (size_t i = 0 ; i < seen.size () ; ++i)
  {
    if (const auto it = far_culling.boxes.find (seen [i].game_name); it != far_culling.boxes.cend ())
    {
      box   [i] = it->second;
      found [i] = true;
    }
  }

  ReleaseSRWLockShared (&far_culling.box_lock);

  auto Volume = [](const far_culling_s::box_s& b)
  {
    return 8.0f * std::max (b.half [0], 0.01f) * std::max (b.half [1], 0.01f) * std::max (b.half [2], 0.01f);
  };

  // "inbuild" of inbuild_after: the name up to its last '_', for models made as alternatives
  auto Stem = [](const std::string& name)
  {
    std::string stem = name.substr (0, name.rfind ('_'));

    std::transform (stem.begin (), stem.end (), stem.begin (),
                      [](unsigned char c) { return static_cast <char> (std::tolower (c)); });
    return stem;
  };

  // Shared volume / combined volume
  auto Overlap = [&](const far_culling_s::box_s& a, const far_culling_s::box_s& b)
  {
    float shared = 1.0f;

    for (int k = 0 ; k < 3 ; ++k)
    {
      const float lo = std::max (a.center [k] - a.half [k], b.center [k] - b.half [k]),
                  hi = std::min (a.center [k] + a.half [k], b.center [k] + b.half [k]);

      if (hi <= lo)
        return 0.0f;

      shared *= hi - lo;
    }

    return shared / (Volume (a) + Volume (b) - shared);
  };

  for (size_t i = 0 ; i < seen.size () ; ++i)
  {
    const auto& m = seen [i];

    if (! (m.game && (! m.hide) && found [i]))
      continue;

    const auto& b = box [i];

    if ( have_eye && fabsf (eye [0] - b.center [0]) <= b.half [0] &&
                     fabsf (eye [1] - b.center [1]) <= b.half [1] &&
                     fabsf (eye [2] - b.center [2]) <= b.half [2] )
    {
      why [i] = "the camera is inside it";
      continue;
    }

    float  best      = 0.0f;
    size_t best_with = 0;

    for (size_t j = 0 ; j < seen.size () ; ++j)
    {
      if (j == i || (! found [j]) || seen [j].hide)
        continue;

      if (const float o = Overlap (b, box [j]); o > best)
      {
        best      = o;
        best_with = j;
      }
    }

    // Half the space shared, or a quarter by models named alike (inbuild_before and _after)
    if (best >= 0.5f || (best >= 0.25f && Stem (m.name) == Stem (seen [best_with].name) && Stem (m.name) != m.name))
      why [i] = std::format ("{} fills {:.0f}% of the same space", seen [best_with].name, best * 100.0f);
  }

  return why;
}

// Marks a model on screen while the mouse is over its row in the window
static void
SK_FAR_HoverCulling (const far_culling_s::model_s& m)
{
  AcquireSRWLockExclusive (&far_culling.lock);

  far_culling.hover_key  = m.key;
  far_culling.hover_name = m.game_name;
  far_culling.hover_time = GetTickCount ();

  ReleaseSRWLockExclusive (&far_culling.lock);
}

// The window's "Here" tab: the models checked at the current place
static void
SK_FAR_Culling_DrawHere (void)
{
  if (! SK_FAR_Culling_Available ())
  {
    ImGui::TextUnformatted ("Manual culling was not found in this build of the game.");
    return;
  }

  if (! __FAR_DisableManualCulling)
  {
    ImGui::TextWrapped ("Level of Detail > Disable Manual Culling is off: the game hides models by its\n"
                        "own lists, and FAR does not see what it hides.");
    return;
  }

  static int  scope_sel = 0; // far_cull_scope_e
  static int  show_sel  = 0; // far_cull_show_e
  static char filter [64] = { };

  const uint64_t trig = SK_FAR_GetCullingTrigger    ();
  const int      cell = SK_FAR_GetCullingPlayerArea ();

  if (trig != UINT64_MAX)
    ImGui::Text ( "Culling trigger 0x%x:%u, map cell %04x",
                    static_cast <uint32_t> (trig >> 16), static_cast <uint32_t> (trig & 0xFFFF), cell );
  else
    ImGui::Text ("No culling trigger here, map cell %04x", cell);

  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ("Culling trigger: the game's culling volume the camera is in (area:index).\n"
                       "Map cell: as LodMod.ini numbers them in [HardFilteredModels].");

  const auto seen = SK_FAR_GetCullingModels ();

  const auto suspects = SK_FAR_CullingSuspects (seen);

  const size_t game_hides = std::count_if (seen.cbegin (), seen.cend (), [](const auto& m) { return m.game; });
  const size_t far_hides  = std::count_if (seen.cbegin (), seen.cend (), [](const auto& m) { return m.hide; });
  const size_t suspect    = std::count_if (suspects.cbegin (), suspects.cend (), [](const auto& s) { return ! s.empty (); });

  ImGui::SameLine ();
  ImGui::TextDisabled ("- %zu models: the game hides %zu, FAR %zu, %zu suspect", seen.size (), game_hides, far_hides, suspect);

  ImGui::SetNextItemWidth (ImGui::GetFontSize () * 9.0f);
  ImGui::Combo ("Overrides For", &scope_sel, "This Trigger\0This Map Cell\0Everywhere\0");

  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ("Where the Draw checkboxes apply. A trigger's override wins over a map cell's,\n"
                       "which wins over one everywhere; all of them win over LodMod.ini's lists.");

  const far_cull_scope_e scope = static_cast <far_cull_scope_e> (scope_sel);

  ImGui::SameLine ();
  ImGui::SetNextItemWidth (ImGui::GetFontSize () * 10.0f);
  ImGui::Combo ("Show", &show_sel, "Hidden by the Game\0All Models\0Overridden\0Differs from the Game\0Suspect\0");

  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ("Suspect: models FAR draws though the game hides them, where that may look wrong:\n"
                       "the camera is inside one, or another drawn model fills about the same space\n"
                       "(a stand-in drawn with its detailed model). Point at a model to mark it on screen.");

  ImGui::SameLine ();
  ImGui::SetNextItemWidth (-FLT_MIN);
  ImGui::InputTextWithHint ("##FAR_CullFilter", "Filter by name", filter, sizeof (filter));

  if (scope == far_cull_scope_e::Trigger && trig == UINT64_MAX)
    ImGui::TextColored (ImVec4 (1.f, .8f, .3f, 1.f), "No culling trigger here: overrides can be set for the map cell or everywhere.");

  if (seen.empty ())
  {
    ImGui::TextDisabled ("No models checked here yet.");
    return;
  }

  // The overrides at the chosen scope, for the checkboxes
  far_cull_list_t overrides;

  AcquireSRWLockShared (&far_culling.lock);

  if (scope == far_cull_scope_e::Trigger)
  {
    if (const auto it = far_culling.by_trigger.find (trig); it != far_culling.by_trigger.cend ())
      overrides = it->second;
  }
  else if (scope == far_cull_scope_e::Cell)
  {
    if (const auto it = far_culling.by_cell.find (cell); it != far_culling.by_cell.cend ())
      overrides = it->second;
  }
  else
    overrides = far_culling.everywhere;

  const std::string blink_key = far_culling.blink_key;

  ReleaseSRWLockShared (&far_culling.lock);

  std::string lower_filter (filter);

  std::transform (lower_filter.begin (), lower_filter.end (), lower_filter.begin (),
                    [](unsigned char c) { return static_cast <char> (std::tolower (c)); });

  const bool can_edit = ! (scope == far_cull_scope_e::Trigger && trig == UINT64_MAX);

  if (ImGui::BeginTable ("##FAR_Culled", 4, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                             ImGuiTableFlags_BordersInnerV, ImVec2 (0.0f, 0.0f)))
  {
    ImGui::TableSetupScrollFreeze (0, 1);
    ImGui::TableSetupColumn       ("Draw",  ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn       ("Model", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn       ("FAR",   ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn       ("",      ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow        ();

    for (size_t i = 0 ; i < seen.size () ; ++i)
    {
      const auto& m   = seen     [i];
      const auto& why = suspects [i];

      if (! SK_FAR_CullingShows (m, static_cast <far_cull_show_e> (show_sel), ! why.empty ()))
        continue;

      if (lower_filter [0] != '\0' && m.key.find (lower_filter) == std::string::npos)
        continue;

      ImGui::PushID          (m.key.c_str ());
      ImGui::TableNextRow    ();
      ImGui::TableNextColumn ();

      const auto it  = overrides.find (m.key);
      const auto cur = it != overrides.cend () ? it->second : far_cull_act_e::Auto;

      // Checked = draw, empty = hide, dash = no override (CheckboxFlags shows partial flags so)
      int flags = cur == far_cull_act_e::Draw ? 3 :
                  cur == far_cull_act_e::Hide ? 0 : 1;

      ImGui::BeginDisabled (! can_edit);

      if (ImGui::CheckboxFlags ("##draw", &flags, 3))
      {
        const far_cull_act_e next =
          cur == far_cull_act_e::Draw ? far_cull_act_e::Hide :
          cur == far_cull_act_e::Hide ? far_cull_act_e::Auto :
                                        far_cull_act_e::Draw;

        SK_FAR_SetCullingOverride (scope, m.key, next);
      }

      ImGui::EndDisabled ();

      if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip ("Draw %s: checked = always drawn, empty = always hidden,\n"
                           "dash = no override%s. Click to cycle.",
                             SK_FAR_CullingScopeName (scope),
                               cur == far_cull_act_e::Game ? " (here: the game decides, from FAR_Culling.ini)" : "");

      ImGui::TableNextColumn ();

      if (why.empty ())
        ImGui::TextUnformatted (m.name.c_str ());
      else
        ImGui::TextColored (ImVec4 (1.f, .6f, .2f, 1.f), "%s", m.name.c_str ());

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_HoverCulling (m);

        ImGui::SetTooltip ("%s\nThe game %s it here.%s%s", m.key.c_str (), m.game ? "hides" : "draws",
                             why.empty () ? "" : "\nSuspect: ", why.c_str ());
      }

      ImGui::TableNextColumn ();

      const std::string status = SK_FAR_CullingStatus (m);

      if (m.hide)
        ImGui::TextUnformatted (status.c_str ());
      else
        ImGui::TextColored (ImVec4 (.4f, 1.f, .4f, 1.f), "%s", status.c_str ());

      if (ImGui::IsItemHovered ())
        SK_FAR_HoverCulling (m);

      ImGui::TableNextColumn ();

      const bool blinking = (blink_key == m.key);

      if (ImGui::SmallButton (blinking ? "Stop" : "Blink"))
        SK_FAR_BlinkCulling (blinking ? std::string () : m.key);

      if (ImGui::IsItemHovered ())
        ImGui::SetTooltip ("Draws and hides this model in turn for a few seconds, and marks it on screen\n"
                           "(its box, or an arrow at the screen edge when it is out of view).");

      ImGui::PopID ();
    }

    ImGui::EndTable ();
  }
}

// The window's "All Entries" tab: every entry of FAR_Culling.ini, wherever it applies
static void
SK_FAR_Culling_DrawEntries (void)
{
  static char filter [64] = { };

  const auto entries = SK_FAR_GetCullingEntries ();

  size_t soft_count = 0, hard_count = 0;

  AcquireSRWLockShared (&far_culling.lock);
  soft_count = far_culling.soft_count;
  hard_count = far_culling.hard_count;
  ReleaseSRWLockShared (&far_culling.lock);

  ImGui::Text ("%zu entries in FAR_Culling.ini", entries.size ());

  ImGui::SameLine ();
  ImGui::BeginDisabled (soft_count + hard_count == 0);

  static std::string import_result;

  if (ImGui::SmallButton ("Import LodMod.ini"))
  {
    size_t       skipped = 0;
    const size_t added   = SK_FAR_ImportLodModLists (skipped);

    import_result =
      std::format ("{} entries added{}", added,
                     skipped != 0 ? std::format (", {} soft entries without a model area left in LodMod.ini", skipped)
                                  : std::string ());
  }

  ImGui::EndDisabled ();

  if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip ("Copies LodMod.ini's lists (%zu hard, %zu soft) into FAR_Culling.ini, to change them here:\n"
                       "  hard entries become Hide for their map cell, soft ones Game everywhere.\n"
                       "Entries already in FAR_Culling.ini are kept. LodMod.ini still applies under FAR's entries,\n"
                       "so to undo a LodMod entry, set it to Draw or Game rather than removing it.",
                         hard_count, soft_count);

  if (! import_result.empty ())
  {
    ImGui::SameLine       ();
    ImGui::TextDisabled   ("%s", import_result.c_str ());
  }

  ImGui::SetNextItemWidth (-FLT_MIN);
  ImGui::InputTextWithHint ("##FAR_CullEntryFilter", "Filter by place, model or note", filter, sizeof (filter));

  std::string lower_filter (filter);

  std::transform (lower_filter.begin (), lower_filter.end (), lower_filter.begin (),
                    [](unsigned char c) { return static_cast <char> (std::tolower (c)); });

  auto Lower = [](std::string s)
  {
    std::transform (s.begin (), s.end (), s.begin (),
                      [](unsigned char c) { return static_cast <char> (std::tolower (c)); });
    return s;
  };

  std::vector <size_t> shown;

  for (size_t i = 0 ; i < entries.size () ; ++i)
  {
    const auto& e = entries [i];

    if ( lower_filter.empty ()                                        ||
         Lower (e.section).find (lower_filter) != std::string::npos ||
         e.key.find             (lower_filter) != std::string::npos ||
         Lower (e.note).find    (lower_filter) != std::string::npos )
      shown.push_back (i);
  }

  if (entries.empty ())
  {
    ImGui::TextDisabled ("No entries yet: set one in the Here tab, or import LodMod.ini.");
    return;
  }

  // The note being typed in (ImGui keeps its own text while the field is active)
  static std::string editing;
  static char        edit_buf [256] = { };

  if (ImGui::BeginTable ("##FAR_CullEntries", 5, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                                  ImGuiTableFlags_BordersInnerV, ImVec2 (0.0f, 0.0f)))
  {
    ImGui::TableSetupScrollFreeze (0, 1);
    ImGui::TableSetupColumn       ("Where", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn       ("Model", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn       ("FAR",   ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn       ("Note",  ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn       ("",      ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow        ();

    ImGuiListClipper clipper;
    clipper.Begin (static_cast <int> (shown.size ()));

    while (clipper.Step ())
    {
      for (int row = clipper.DisplayStart ; row < clipper.DisplayEnd ; ++row)
      {
        const auto&       e  = entries [shown [row]];
        const std::string id = e.section + "\n" + e.key;

        ImGui::PushID          (id.c_str ());
        ImGui::TableNextRow    ();
        ImGui::TableNextColumn ();
        ImGui::TextUnformatted (e.section.c_str ());

        ImGui::TableNextColumn ();
        ImGui::TextUnformatted (e.key.c_str ());

        ImGui::TableNextColumn ();

        int act = e.act == far_cull_act_e::Draw ? 0 :
                  e.act == far_cull_act_e::Hide ? 1 : 2;

        ImGui::SetNextItemWidth (ImGui::GetFontSize () * 4.5f);

        if (ImGui::Combo ("##act", &act, "Draw\0Hide\0Game\0"))
          SK_FAR_SetCullingEntry ( e.scope, e.id, e.key,
                                     act == 0 ? far_cull_act_e::Draw :
                                     act == 1 ? far_cull_act_e::Hide : far_cull_act_e::Game );

        if (ImGui::IsItemHovered ())
          ImGui::SetTooltip ("Draw: always drawn, Hide: always hidden, Game: the game decides.");

        ImGui::TableNextColumn  ();
        ImGui::SetNextItemWidth (-FLT_MIN);

        char  shown_buf [256];
        char* buf = edit_buf;

        if (editing != id)
        {
          strncpy_s (shown_buf, e.note.c_str (), _TRUNCATE);
          buf = shown_buf;
        }

        ImGui::InputTextWithHint ("##note", "", buf, sizeof (edit_buf));

        if (ImGui::IsItemActivated ())
        {
          editing = id;
          strncpy_s (edit_buf, buf, _TRUNCATE);
        }

        if (ImGui::IsItemDeactivated () && editing == id)
        {
          if (ImGui::IsItemDeactivatedAfterEdit ())
            SK_FAR_SetCullingNote (e.scope, e.id, e.key, buf);

          editing.clear ();
        }

        ImGui::TableNextColumn ();

        if (ImGui::SmallButton ("Remove"))
          SK_FAR_SetCullingEntry (e.scope, e.id, e.key, far_cull_act_e::Auto);

        ImGui::PopID ();
      }
    }

    ImGui::EndTable ();
  }
}

void
SK_FAR_Culling_DrawWindow (void)
{
  if (ImGui::BeginTabBar ("##FAR_CullTabs"))
  {
    if (ImGui::BeginTabItem ("Here"))
    {
      SK_FAR_Culling_DrawHere ();
      ImGui::EndTabItem       ();
    }

    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ("The models the game checks where the camera is, and FAR's decision for each.");

    if (ImGui::BeginTabItem ("All Entries"))
    {
      SK_FAR_Culling_DrawEntries ();
      ImGui::EndTabItem          ();
    }

    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ("Every entry of FAR_Culling.ini, wherever it applies: change, remove or note them.");

    ImGui::EndTabBar ();
  }
}

// FAR.Debug culling: the window as text, and its checkboxes
//   culling [list] [hidden|all|overridden|differs]
//   culling draw|hide|auto|game <model> [trigger|cell|everywhere]
//   culling blink <model>|off
//   culling where <model>
//   culling blocks [area]
//   culling entries [text]
//   culling import
std::string
SK_FAR_Culling_Command (const std::string& what, const std::string& arg1, const std::string& arg2)
{
  if (! SK_FAR_Culling_Available ())
    return "Manual culling was not found in this build of the game";

  if (! __FAR_DisableManualCulling)
    return "Disable Manual Culling is off: the game decides, FAR records nothing";

  const auto     seen = SK_FAR_GetCullingModels ();
  const uint64_t trig = SK_FAR_GetCullingTrigger ();

  auto Lower = [](std::string s)
  {
    std::transform (s.begin (), s.end (), s.begin (),
                      [](unsigned char c) { return static_cast <char> (std::tolower (c)); });
    return s;
  };

  // By model name or 0x<area>_<name>; any 0x<area>_<name> for auto (an override elsewhere)
  auto Resolve = [&](const std::string& model) -> std::string
  {
    const std::string lower = Lower (model);

    const auto it =
      std::find_if (seen.cbegin (), seen.cend (), [&](const auto& m)
      {
        return m.key == lower || m.key.substr (7) == lower;
      });

    if (it != seen.cend ())
      return it->key;

    if (lower.size () >= 7 && lower [0] == '0' && lower [1] == 'x' && lower [6] == '_')
      return lower;

    return { };
  };

  const std::string usage =
    "culling [list] [hidden|all|overridden|differs|suspect] | culling draw|hide|auto|game <model> [trigger|cell|everywhere] | culling blink <model>|off | culling where <model> | culling blocks [area] | culling entries [text] | culling import";

  if (what == "entries")
  {
    const auto entries = SK_FAR_GetCullingEntries ();

    std::string out = std::format ("{} entries in FAR_Culling.ini", entries.size ());
    size_t      shown = 0;

    for (const auto& e : entries)
    {
      const std::string line =
        std::format ("[{}] {} = {}{}{}", e.section, e.key, SK_FAR_CullingActName (e.act),
                       e.note.empty () ? "" : " ; ", e.note);

      if ((! arg1.empty ()) && Lower (line).find (Lower (arg1)) == std::string::npos)
        continue;

      if (++shown > 200)
      {
        out += "\n  ... (more; give a text to narrow it down)";
        break;
      }

      out += "\n  " + line;
    }

    return out;
  }

  if (what == "import")
  {
    size_t       skipped = 0;
    const size_t added   = SK_FAR_ImportLodModLists (skipped);

    return std::format ("{} LodMod.ini entries added to FAR_Culling.ini{}", added,
                          skipped != 0 ? std::format (", {} soft entries without a model area left in LodMod.ini", skipped)
                                       : std::string ());
  }


  if (what == "blocks")
  {
    std::vector <far_culling_s::block_s> blocks;

    AcquireSRWLockShared (&far_culling.box_lock);
    blocks = far_culling.blocks;
    const size_t boxes = far_culling.boxes.size ();
    ReleaseSRWLockShared (&far_culling.box_lock);

    std::string out =
      std::format ("{} map blocks loaded, {} models, Resistance Camp {}", blocks.size (), boxes,
                     far_culling.camp_loaded ? "loaded" : "not loaded");

    // culling blocks <area>: that block's models, and what the game decides for them here
    if (! arg1.empty ())
    {
      const uint32_t area = static_cast <uint32_t> (strtoul (arg1.c_str (), nullptr, 16));

      std::vector <std::pair <const char*, far_culling_s::box_s>> models;

      AcquireSRWLockShared (&far_culling.box_lock);
      for (const auto& [name, box] : far_culling.boxes)
        if (box.block == area)
          models.emplace_back (name, box);
      ReleaseSRWLockShared (&far_culling.box_lock);

      std::string list = std::format ("Block {:05x}: {} models", area, models.size ());

      for (const auto& [name, box] : models)
      {
        char copy [96];

        if (! SK_FAR_CopyGameName (name, copy, sizeof (copy)))
          continue;

        const auto it =
          std::find_if (seen.cbegin (), seen.cend (), [&](const auto& m) { return m.game_name == name; });

        list += std::format ( "\n  {:<36} centre ({:.0f} {:.0f} {:.0f}) half ({:.0f} {:.0f} {:.0f}), {}", copy,
                                box.center [0], box.center [1], box.center [2], box.half [0], box.half [1], box.half [2],
                                  it == seen.cend () ? std::string ("not checked here")
                                                     : std::format ("{} - {}{}", it->key, SK_FAR_CullingStatus (*it),
                                                                      it->game ? ", the game hides it" : "") );
      }

      return list;
    }

    for (const auto& b : blocks)
      out += std::format ("\n  area {:05x} at ({:.1f} {:.1f} {:.1f}), {} models", b.area, b.pos [0], b.pos [1], b.pos [2], b.models);

    return out;
  }

  if (what == "draw" || what == "hide" || what == "auto" || what == "game")
  {
    const std::string key = Resolve (arg1);

    if (key.empty ())
      return std::format ("{} is not among the models checked here", arg1);

    far_cull_scope_e scope =
      trig != UINT64_MAX ? far_cull_scope_e::Trigger : far_cull_scope_e::Cell;

    if      (arg2 == "trigger")    scope = far_cull_scope_e::Trigger;
    else if (arg2 == "cell")       scope = far_cull_scope_e::Cell;
    else if (arg2 == "everywhere") scope = far_cull_scope_e::Everywhere;
    else if (! arg2.empty ())      return usage;

    const far_cull_act_e act =
      what == "draw" ? far_cull_act_e::Draw :
      what == "hide" ? far_cull_act_e::Hide :
      what == "game" ? far_cull_act_e::Game : far_cull_act_e::Auto;

    if (! SK_FAR_SetCullingOverride (scope, key, act))
      return "No culling trigger here: use cell or everywhere";

    return std::format ("{}: {} {} (FAR_Culling.ini)", key, SK_FAR_CullingActName (act),
                          SK_FAR_CullingScopeName (scope));
  }

  if (what == "where")
  {
    const std::string key = Resolve (arg1);

    if (key.empty ())
      return std::format ("{} is not among the models checked here", arg1);

    float center [3], half [3], view [16], vp [16], eye [3];

    if (! SK_FAR_FindCullingBox (SK_FAR_GetCullingGameName (key), center, half))
      return std::format ("{}: not found among the loaded map blocks", key);

    std::string out =
      std::format ( "{}: centre ({:.1f} {:.1f} {:.1f}), half size ({:.1f} {:.1f} {:.1f})",
                      key, center [0], center [1], center [2], half [0], half [1], half [2] );

    if (SK_FAR_GetCullingCamera (view, vp, eye))
    {
      const float w  = center [0] * vp [3] + center [1] * vp [7] + center [2] * vp [11] + vp [15];
      const float x  = center [0] * vp [0] + center [1] * vp [4] + center [2] * vp [ 8] + vp [12];
      const float y  = center [0] * vp [1] + center [1] * vp [5] + center [2] * vp [ 9] + vp [13];
      const float dx = center [0] - eye [0], dy = center [1] - eye [1], dz = center [2] - eye [2];

      out += std::format ( ", {:.0f} m from the camera, {}", sqrtf (dx * dx + dy * dy + dz * dz),
                             w > 0.05f && fabsf (x) <= w && fabsf (y) <= w
                               ? std::format ("on screen at ({:.2f} {:.2f})", x / w, y / w)
                               : std::string ("off screen") );
    }

    return out;
  }

  if (what == "blink")
  {
    if (arg1 == "off")
    {
      SK_FAR_BlinkCulling ({ });
      return "Blink stopped";
    }

    const std::string key = Resolve (arg1);

    if (key.empty ())
      return std::format ("{} is not among the models checked here", arg1);

    SK_FAR_BlinkCulling (key);

    return std::format ("Blinking {} for 6 s", key);
  }

  if (! (what.empty () || what == "list"))
    return usage;

  far_cull_show_e show = far_cull_show_e::GameHides;

  if      (arg1 == "all")        show = far_cull_show_e::All;
  else if (arg1 == "overridden") show = far_cull_show_e::Overridden;
  else if (arg1 == "differs")    show = far_cull_show_e::Differs;
  else if (arg1 == "suspect")    show = far_cull_show_e::Suspect;
  else if (! (arg1.empty () || arg1 == "hidden")) return usage;

  std::string out =
    trig != UINT64_MAX ? std::format ("Culling trigger 0x{:x}:{}", trig >> 16, trig & 0xFFFF)
                       : std::string ("No culling trigger");

  out += std::format (", map cell {:04x}, {} models checked", SK_FAR_GetCullingPlayerArea (), seen.size ());

  const auto suspects = SK_FAR_CullingSuspects (seen);

  for (size_t i = 0 ; i < seen.size () ; ++i)
  {
    const auto& m = seen [i];

    if (SK_FAR_CullingShows (m, show, ! suspects [i].empty ()))
      out += std::format ("\n  {} - {}{}{}{}", m.key, SK_FAR_CullingStatus (m), m.game ? "" : ", the game draws it",
                            suspects [i].empty () ? "" : "; suspect: ", suspects [i]);
  }

  return out;
}

// Startup splash window (HW::StartupWindow): never started.
//
//  Early in its init the game starts a thread that looks for a random *.jpg in
//    D:\project\PRJ_028\p2\win32\data\startup (a folder on the developers' machines) and
//      would show it in a centered borderless window until loading is done. On a player's
//        PC the folder is missing and the thread quits; with an image there, the window
//          still fails to be created (its window procedure cuts wParam and lParam to 32 bits)
//            and the game shows an error box. Nothing useful can come of it.
//
//  The start function returns 1 at once without starting the thread (0 would send the
//    game's init down its failure path). Its "started" flag stays 0, so the matching close
//      function does nothing either.
//
//   push rbx | sub rsp,20h | cmp dword ptr [started],0 | mov rbx,rdx | jne |
//     test rcx,rcx | je | test rdx,rdx | je | mov r8,rcx
//
//  becomes  mov eax,1 | ret  (6 bytes, the push and sub)
static void
SK_FAR_SkipStartupWindow (const SK_FAR_CodeScan& scan)
{
  uint8_t* pStart =
    scan.find ( { 0x40, 0x53,                               // push rbx
                  0x48, 0x83, 0xEC, 0x20,                   // sub  rsp,20h
                  0x83, 0x3D,   -1,   -1,   -1,   -1, 0x00, // cmp  dword ptr [started],0
                  0x48, 0x8B, 0xDA,                         // mov  rbx,rdx
                  0x75,   -1,                               // jne  done
                  0x48, 0x85, 0xC9,                         // test rcx,rcx
                  0x74,   -1,                               // je   done
                  0x48, 0x85, 0xD2,                         // test rdx,rdx
                  0x74,   -1,                               // je   done
                  0x4C, 0x8B, 0xC1                          // mov  r8,rcx
                }, 1, true );

  if (pStart == nullptr)
  {
    dll_log->Log (L"[FAR Window]  Startup splash window start not found; not skipped");
    return;
  }

  static constexpr uint8_t ret1 [] = { 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3 }; // mov eax,1 | ret

  DWORD dwOldProt = 0;

  if (VirtualProtect (pStart, sizeof (ret1), PAGE_EXECUTE_READWRITE, &dwOldProt))
  {
    memcpy (pStart, ret1, sizeof (ret1));

    FlushInstructionCache (GetCurrentProcess (), pStart, sizeof (ret1));
    VirtualProtect        (pStart, sizeof (ret1), dwOldProt, &dwOldProt);

    dll_log->Log (L"[FAR Window]  Startup splash window skipped @ %p", pStart);
  }
}

// Default keyboard layout from Windows.
//
//  Settings > Language > Keyboard Layout (0 QWERTY, 1 AZERTY, 2 QWERTZ) remaps the game's
//    letter keys. The game never looks at the Windows layout: when it builds fresh settings
//      (no GameData.dat yet) it always writes 0. FAR changes that 0 to the layout that fits the
//        active Windows keyboard layout. Settings loaded from GameData.dat are kept.
//
//  The layout is told by where Windows puts W, Q and Y (scan codes), as SK_Input_InitKeyboard does:
//    QWERTY W 11 Q 10 Y 15, QWERTZ W 11 Q 10 Y 2C, AZERTY W 2C Q 1E.
//
//   mov [rdi+1F0h],eax (voice) | call | lea rcx,[rdi+250h] | mov [rdi+1F4h],eax (text) |
//     xor edx,edx | mov dword ptr [rdi+1F8h],0 (keyboard layout)
static void
SK_FAR_DefaultKeyboardLayout (const SK_FAR_CodeScan& scan)
{
  uint8_t* pDefault =
    scan.find ( { 0x89, 0x87, 0xF0, 0x01, 0x00, 0x00,       // mov [rdi+1F0h],eax  (voice)
                  0xE8,   -1,   -1,   -1,   -1,             // call
                  0x48, 0x8D, 0x8F, 0x50, 0x02, 0x00, 0x00, // lea rcx,[rdi+250h]
                  0x89, 0x87, 0xF4, 0x01, 0x00, 0x00,       // mov [rdi+1F4h],eax  (text)
                  0x33, 0xD2,                               // xor edx,edx
                  0xC7, 0x87, 0xF8, 0x01, 0x00, 0x00,       // mov dword ptr [rdi+1F8h],
                  0x00, 0x00, 0x00, 0x00                    //   0  (keyboard layout)
                }, 1, true );

  if (pDefault == nullptr)
  {
    dll_log->Log (L"[FAR Input ]  Default keyboard layout not found; QWERTY stays the default");
    return;
  }

  // SK_Input_GetKeyboardLayout () is still null here: SK_InitCore runs plug-ins before SK_Input_Init
  const HKL hkl = GetKeyboardLayout (0);

  const UINT w = MapVirtualKeyExW ('W', MAPVK_VK_TO_VSC, hkl);
  const UINT q = MapVirtualKeyExW ('Q', MAPVK_VK_TO_VSC, hkl);
  const UINT y = MapVirtualKeyExW ('Y', MAPVK_VK_TO_VSC, hkl);

  int layout = 0; // QWERTY, and anything else

  if      (w == 0x2C && q == 0x1E)              layout = 1; // AZERTY
  else if (w == 0x11 && q == 0x10 && y == 0x2C) layout = 2; // QWERTZ

  static const wchar_t* names [] = { L"QWERTY", L"AZERTY", L"QWERTZ" };

  bool written = true;

  if (layout != 0)
  {
    uint8_t* pImm = pDefault + 32;

    DWORD dwOldProt = 0;

    written =
      VirtualProtect (pImm, sizeof (int), PAGE_EXECUTE_READWRITE, &dwOldProt);

    if (written)
    {
      memcpy (pImm, &layout, sizeof (int));

      FlushInstructionCache (GetCurrentProcess (), pImm, sizeof (int));
      VirtualProtect        (pImm, sizeof (int), dwOldProt, &dwOldProt);
    }
  }

  dll_log->Log ( L"[FAR Input ]  Keyboard layout %p (W=%x, Q=%x, Y=%x): new settings default to %ws%ws @ %p",
                   hkl, w, q, y, written ? names [layout] : L"QWERTY",
                                 written ? L""            : L" (could not patch)", pDefault + 26 );
}

//
// D3D11: Special K's before events stand in for the detours FAR used to put on
//   Special K's own D3D11 hooks.  A before listener calls FAR's detour, which does
//     what it did before and calls the "original" itself; Special K then skips its
//       own call.  The originals call the device or context again: Special K does not
//         raise an event for a call made from inside that same event, so the call goes
//           through Special K's usual path, as the detour's original did.
//
//  FAR also calls the originals outside its events (its own draws); those calls do raise
//    events, which FAR's listeners pass on untouched.
//
namespace far_d3d11
{
  thread_local int in_original = 0;

  struct original_scope {
    original_scope  (void) { ++in_original; }
   ~original_scope  (void) { --in_original; }
  };

  HRESULT WINAPI CreateBuffer (ID3D11Device* This, const D3D11_BUFFER_DESC* pDesc,
                               const D3D11_SUBRESOURCE_DATA* pInitialData, ID3D11Buffer** ppBuffer)
  { original_scope _; return This->CreateBuffer (pDesc, pInitialData, ppBuffer); }

  HRESULT WINAPI CreateTexture2D (ID3D11Device* This, const D3D11_TEXTURE2D_DESC* pDesc,
                                  const D3D11_SUBRESOURCE_DATA* pInitialData, ID3D11Texture2D** ppTexture2D)
  { original_scope _; return This->CreateTexture2D (pDesc, pInitialData, ppTexture2D); }

  HRESULT WINAPI CreateShaderResourceView (ID3D11Device* This, ID3D11Resource* pResource,
                                           const D3D11_SHADER_RESOURCE_VIEW_DESC* pDesc,
                                           ID3D11ShaderResourceView** ppSRView)
  { original_scope _; return This->CreateShaderResourceView (pResource, pDesc, ppSRView); }

  void WINAPI Draw (ID3D11DeviceContext* This, UINT VertexCount, UINT StartVertexLocation)
  { original_scope _; This->Draw (VertexCount, StartVertexLocation); }

  void WINAPI DrawIndexed (ID3D11DeviceContext* This, UINT IndexCount, UINT StartIndexLocation,
                           INT BaseVertexLocation)
  { original_scope _; This->DrawIndexed (IndexCount, StartIndexLocation, BaseVertexLocation); }

  void WINAPI Dispatch (ID3D11DeviceContext* This, UINT X, UINT Y, UINT Z)
  { original_scope _; This->Dispatch (X, Y, Z); }

  void WINAPI RSSetViewports (ID3D11DeviceContext* This, UINT NumViewports, const D3D11_VIEWPORT* pViewports)
  { original_scope _; This->RSSetViewports (NumViewports, pViewports); }

  void WINAPI OMSetRenderTargets (ID3D11DeviceContext* This, UINT NumViews,
                                  ID3D11RenderTargetView* const* ppRenderTargetViews,
                                  ID3D11DepthStencilView* pDepthStencilView)
  { original_scope _; This->OMSetRenderTargets (NumViews, ppRenderTargetViews, pDepthStencilView); }

  void WINAPI ResolveSubresource (ID3D11DeviceContext* This, ID3D11Resource* pDstResource, UINT DstSubresource,
                                  ID3D11Resource* pSrcResource, UINT SrcSubresource, DXGI_FORMAT Format)
  { original_scope _; This->ResolveSubresource (pDstResource, DstSubresource, pSrcResource, SrcSubresource, Format); }

  void SK_PLUGIN_CALL OnEvent (SK_D3D11_Event ev, SK_D3D11_EventHeader* hdr, void*)
  {
    if (hdr->phase != SK_D3D11_PHASE_BEFORE || in_original != 0)
      return;

    switch (ev)
    {
      case SK_D3D11_EVENT_CREATE_BUFFER: {
        auto* a = reinterpret_cast <SK_D3D11_CreateBufferArgs *> (hdr);
        hdr->hr = SK_FAR_CreateBuffer (a->pDevice, a->pDesc, a->pInitialData, a->ppBuffer);
      } break;

      case SK_D3D11_EVENT_CREATE_TEXTURE2D: {
        auto* a = reinterpret_cast <SK_D3D11_CreateTexture2DArgs *> (hdr);
        hdr->hr = SK_FAR_CreateTexture2D (a->pDevice, a->pDesc, a->pInitialData, a->ppTexture2D);
      } break;

      case SK_D3D11_EVENT_CREATE_SHADER_RESOURCE_VIEW: {
        auto* a = reinterpret_cast <SK_D3D11_CreateShaderResourceViewArgs *> (hdr);
        hdr->hr = SK_FAR_CreateShaderResourceView (a->pDevice, a->pResource, a->pDesc, a->ppSRView);
      } break;

      case SK_D3D11_EVENT_DRAW: {
        auto* a = reinterpret_cast <SK_D3D11_DrawArgs *> (hdr);
        SK_FAR_Draw (a->pDevCtx, a->VertexCount, a->StartVertexLocation);
      } break;

      case SK_D3D11_EVENT_DRAW_INDEXED: {
        auto* a = reinterpret_cast <SK_D3D11_DrawIndexedArgs *> (hdr);
        SK_FAR_DrawIndexed (a->pDevCtx, a->IndexCount, a->StartIndexLocation, a->BaseVertexLocation);
      } break;

      case SK_D3D11_EVENT_DISPATCH: {
        auto* a = reinterpret_cast <SK_D3D11_DispatchArgs *> (hdr);
        SK_FAR_Dispatch (a->pDevCtx, a->ThreadGroupCountX, a->ThreadGroupCountY, a->ThreadGroupCountZ);
      } break;

      case SK_D3D11_EVENT_RS_SET_VIEWPORTS: {
        auto* a = reinterpret_cast <SK_D3D11_RSSetViewportsArgs *> (hdr);
        SK_FAR_RSSetViewports (a->pDevCtx, a->NumViewports, a->pViewports);
      } break;

      case SK_D3D11_EVENT_OM_SET_RENDER_TARGETS: {
        auto* a = reinterpret_cast <SK_D3D11_OMSetRenderTargetsArgs *> (hdr);
        SK_FAR_OMSetRenderTargets (a->pDevCtx, a->NumViews, a->ppRenderTargetViews, a->pDepthStencilView);
      } break;

      case SK_D3D11_EVENT_RESOLVE_SUBRESOURCE: {
        auto* a = reinterpret_cast <SK_D3D11_ResolveSubresourceArgs *> (hdr);
        SK_FAR_ResolveSubresource (a->pDevCtx, a->pDstResource, a->DstSubresource,
                                   a->pSrcResource, a->SrcSubresource, a->Format);
      } break;

      default:
        return;
    }

    hdr->skip = true; // FAR's detour made the call
  }
}

static void
SK_FAR_D3D11_InstallEvents (void)
{
  _D3D11Dev_CreateBuffer_Original             = far_d3d11::CreateBuffer;
  _D3D11Dev_CreateTexture2D_Original          = far_d3d11::CreateTexture2D;
  _D3D11Dev_CreateShaderResourceView_Original = far_d3d11::CreateShaderResourceView;
  _D3D11_Draw_Original                        = far_d3d11::Draw;
  _D3D11_DrawIndexed_Original                 = far_d3d11::DrawIndexed;
  _D3D11_Dispatch_Original                    = far_d3d11::Dispatch;
  _D3D11_RSSetViewports_Original              = far_d3d11::RSSetViewports;
  _D3D11_OMSetRenderTargets_Original          = far_d3d11::OMSetRenderTargets;
  _D3D11_ResolveSubresource_Original          = far_d3d11::ResolveSubresource;

  for ( auto ev : { SK_D3D11_EVENT_CREATE_BUFFER,         SK_D3D11_EVENT_CREATE_TEXTURE2D,
                    SK_D3D11_EVENT_CREATE_SHADER_RESOURCE_VIEW,
                    SK_D3D11_EVENT_DRAW,                  SK_D3D11_EVENT_DRAW_INDEXED,
                    SK_D3D11_EVENT_DISPATCH,              SK_D3D11_EVENT_RS_SET_VIEWPORTS,
                    SK_D3D11_EVENT_OM_SET_RENDER_TARGETS, SK_D3D11_EVENT_RESOLVE_SUBRESOURCE } )
  {
    SK_PlugIn_API->register_d3d11_cb (SK_PlugIn_Self, ev, far_d3d11::OnEvent, nullptr);
  }
}

// Before this copy of FAR unloads (a live reload): ends a debug pause and puts the game's
//   time scale back, which the next copy would otherwise find at 0 (game time stopped)
void
SK_FAR_ReleaseTimeScale (void)
{
  extern bool SK_FAR_DebugTools_EndPause (void);

  const bool paused = SK_FAR_DebugTools_EndPause ();

  if (game_state.pTimeScale != nullptr && (paused || game_state.time_scaled))
  {
    *game_state.pTimeScale = 1.0f;

    game_state.time_scaled = false;
  }
}

// This copy of FAR replaced another while the game runs (a live reload): the game
//   has started, and its first frame is behind it
bool SK_FAR_Reloaded = false;
bool SK_FAR_LateLoad = false; // Installed and loaded while the game runs (after its start)

void
SK_FAR_InitPlugin (void)
{
  // First, before the game can enumerate its display outputs
  extern void SK_FAR_Display_Init (void);
              SK_FAR_Display_Init ();
              SK_FAR_FindDisplayIndex     (SK_FAR_CodeScan { });
              SK_FAR_PlaceWindowBeforeSwapChain (SK_FAR_CodeScan { });
              SK_FAR_FindOptionsMenu            (SK_FAR_CodeScan { });
              SK_FAR_SpaceDisplayName           (SK_FAR_CodeScan { });

  // Code the game runs only while it starts
  if (! SK_FAR_Reloaded)
  {
    SK_FAR_SkipStartupWindow     (SK_FAR_CodeScan { });
    SK_FAR_DefaultKeyboardLayout (SK_FAR_CodeScan { });
  }

  LARGE_INTEGER start;
  QueryPerformanceCounter (&start);

  // jae +1Ch | mov [...] in the original Steam release
  pmin_tstep =
    SK_FAR_CodeScan { }.find ({ 0x73, 0x1C, 0xC7, 0x05 }, 4);
  pmax_tstep = pmin_tstep + 0x2c;

  // The release is told apart by its code, not by the store. There are two codebases: the
  //   original 2017 Steam release, and the 2021+ code of the Microsoft Store release (March
  //     2021), which Steam moved to in July 2021. Features of the 2021+ code find their
  //       addresses by pattern, and stay off in a build where a pattern is not found.
  const bool microsoft_store =
    (SK_Steam_GetAppID_NoAPI () == 0);

  // The two 2017 Steam builds: the time step check is at exe+805DEC in the March 2017
  //   release, and at exe+81607C in the April 2017 update (DLC) that the addresses were found in
  const bool march_2017 = pmin_tstep != nullptr &&
    ( reinterpret_cast <uintptr_t> (pmin_tstep) -
      reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr)) ) == 0x805DEC;

  if (pmin_tstep != nullptr)
    game_state.initFor2017 (march_2017);
  else
    game_state.initFor2021 ();

  game_state.bMicrosoftStore = microsoft_store;

  dll_log->Log ( L"[ FARState ]  Release identified in %.1f ms: %s%s",
                   SK_FAR_MillisecondsSince (start),
                     game_state.is2017 () ? ( march_2017 ? L"2017 code (March 2017 Steam release)"
                                                         : L"2017 code (April 2017 Steam update with the DLC)" )
                                          : L"2021+ code",
                     game_state.isMicrosoftStore () ? L" (Microsoft Store)" : L"" );

  SK_SetPluginName (L"Special K Plug-In :: (" FAR_VERSION_STR ")");

  // Special K's callbacks (FAR registered these, or detoured Special K, before it was a plug-in)
  auto Register = [](SK_PlugIn_CallbackType type, auto fn)
  {
    SK_PlugIn_API->register_cb (SK_PlugIn_Self, type, reinterpret_cast <void *> (fn));
  };

  Register (SK_PLUGIN_CB_FIRST_FRAME, +[](IUnknown* pSwapChain, UINT SyncInterval, UINT Flags)
  {
    SK_FAR_PresentFirstFrame (pSwapChain, SyncInterval, Flags);
  });

  Register (SK_PLUGIN_CB_CONTROL_PANEL, +[](void) -> bool
  {
    SK_ImGuiShim_Sync ();
    return SK_FAR_PlugInCfg ();
  });

  Register (SK_PLUGIN_CB_DRAW_WINDOWS, +[](bool control_panel_open)
  {
    extern void SK_FAR_Culling_DrawMarker (bool);

    SK_ImGuiShim_Sync         ();
    SK_FAR_DebugTools_DrawWindows (control_panel_open);
    SK_FAR_Input_DrawCursor   (control_panel_open);
    SK_FAR_Culling_DrawMarker (control_panel_open);
  });

  Register (SK_PLUGIN_CB_EULA, +[](void)
  {
    SK_ImGuiShim_Sync  ();
    SK_FAR_EULA_Insert (nullptr);
  });

  SK_FAR_D3D11_InstallEvents ();

  if (far_prefs == nullptr)
  {
    lstrcatW (far_prefs_file, SK_GetConfigPath ());
    lstrcatW (far_prefs_file, L"FAR.ini");

    far_prefs =
      SK_CreateINI (far_prefs_file);

    far_gi_workgroups =
        dynamic_cast <sk::ParameterInt *>
          (far_factory->create_parameter <int> (L"Global Illumination Compute Shader Workgroups"));

    far_gi_workgroups->register_to_ini ( far_prefs,
                                      L"FAR.Lighting",
                                        L"GlobalIlluminationWorkgroups" );

    if (static_cast <sk::iParameter *> (far_gi_workgroups)->load ())
      __FAR_GlobalIllumWorkGroupSize = far_gi_workgroups->get_value ();

    far_gi_workgroups->store (__FAR_GlobalIllumWorkGroupSize);

    far_gi_min_light_extent =
        dynamic_cast <sk::ParameterFloat *>
          (far_factory->create_parameter <float> (L"Global Illumination Minimum Unclipped Light Volume"));

    far_gi_min_light_extent->register_to_ini ( far_prefs,
                                      L"FAR.Lighting",
                                        L"MinLightVolumeExtent" );

    if (static_cast <sk::iParameter *> (far_gi_min_light_extent)->load ())
      __FAR_MINIMUM_EXT = far_gi_min_light_extent->get_value ();

    far_gi_min_light_extent->store     (__FAR_MINIMUM_EXT);

    far_uncap_fps =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (L"Bypass game's framerate ceiling"));

    far_uncap_fps->register_to_ini ( far_prefs,
                                       L"FAR.FrameRate",
                                         L"UncapFPS" );

    // Disable by default, needs more testing :)
    if (! static_cast <sk::iParameter *> (far_uncap_fps)->load ())
    {
      far_uncap_fps->store (true);

      config.render.framerate.target_fps = 60.0;
                            __target_fps = 60.0;

      config.render.framerate.sleepless_render = true;
      config.render.framerate.sleepless_window = true;
    }

    far_fastload =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"Kill framerate limits during load") );

    far_fastload->register_to_ini ( far_prefs,
                                      L"FAR.FrameRate",
                                        L"FastLoad" );

    if (! far_fastload->load (__FAR_FastLoads))
    {
      far_fastload->store (__FAR_FastLoads = true);
    }

    far_cap_menus =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"Cap menus to 60 FPS") );

    far_cap_menus->register_to_ini ( far_prefs,
                                       L"FAR.FrameRate",
                                         L"CapMenus" );

    if (! far_cap_menus->load (__FAR_CapMenus))
    {
      far_cap_menus->store (__FAR_CapMenus = false);
    }

    far_fast_screens =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"Faster loading screen animations") );

    far_fast_screens->register_to_ini ( far_prefs,
                                          L"FAR.FrameRate",
                                            L"FastLoadScreens" );

    if (! far_fast_screens->load (__FAR_FastScreens))
    {
      far_fast_screens->store (__FAR_FastScreens = true);
    }

    far_foreign_saves =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"Load save games of other Steam users") );

    far_foreign_saves->register_to_ini ( far_prefs,
                                           L"FAR.Saves",
                                             L"LoadOtherUsers" );

    if (! far_foreign_saves->load (__FAR_ForeignSaves))
    {
      far_foreign_saves->store (__FAR_ForeignSaves = true);
    }

    // Before the game reads its saves, which can be before the first frame
    SK_FAR_FindSaveOwnerCheck  (SK_FAR_CodeScan { });
    SK_FAR_ApplySaveOwnerPatch ();

    far_skip_logos =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"Skip the startup logos") );

    far_skip_logos->register_to_ini ( far_prefs,
                                        L"FAR.Title",
                                          L"SkipLogos" );

    if (! far_skip_logos->load (__FAR_SkipLogos))
    {
      far_skip_logos->store (__FAR_SkipLogos = true);
    }

    far_no_idle_movie =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"No intro movie when idle on the title screen") );

    far_no_idle_movie->register_to_ini ( far_prefs,
                                           L"FAR.Title",
                                             L"NoIdleMovie" );

    if (! far_no_idle_movie->load (__FAR_NoIdleMovie))
    {
      far_no_idle_movie->store (__FAR_NoIdleMovie = false);
    }

    far_auto_load =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"Load the last save at startup") );

    far_auto_load->register_to_ini ( far_prefs,
                                       L"FAR.Title",
                                         L"LoadLastSave" );

    if (! far_auto_load->load (__FAR_AutoLoad))
    {
      far_auto_load->store (__FAR_AutoLoad = false);
    }

    far_hdr_pending =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"HDR at the next start (-1 = as Special K has it, 0 = off, 1 = on)"));

    far_hdr_pending->register_to_ini ( far_prefs,
                                         L"FAR.HDR",
                                           L"HighDynamicRangeNextStart" );

    if (! static_cast <sk::iParameter *> (far_hdr_pending)->load ())
    {
      far_hdr_pending->store (-1);
    }

    __FAR_HDRPending = far_hdr_pending->get_value ();

    if (__FAR_HDRPending != 0 && __FAR_HDRPending != 1)
        __FAR_HDRPending = -1;

    // Before the game first asks about HDR; a reload, or FAR installed while the game runs, is the
    //   same session, so it keeps waiting
    if (__FAR_HDRPending != -1 && (! SK_FAR_Reloaded) && (! SK_FAR_LateLoad) && SK_PlugIn_HDRHideAvailable ())
    {
      const bool hide = (__FAR_HDRPending == 0);

      if (SK_PlugIn_HDRHidden () != hide)
        SK_PlugIn_SetHDRHidden (hide);

      SK_LOG0 ( ( L"High Dynamic Range: %ls, as set in the control panel", hide ? L"off (hidden from the game)" : L"on" ),
                  L"FAR HDR   " );

      __FAR_HDRPending = -1;
      far_hdr_pending->store (__FAR_HDRPending);
    }

    // Before the game creates its movie heaps and initializes CRI Mana
    extern void SK_FAR_Movies_Init (void);
                SK_FAR_Movies_Init ();

    // Before the swap chain exists: the logos start right after it is created
    SK_FAR_FixRemoteWindowedMode (SK_FAR_CodeScan { });

    SK_FAR_FindTitlePatches  (SK_FAR_CodeScan { });
    SK_FAR_ApplyTitlePatches ();
    SK_FAR_FindAutoLoad      (SK_FAR_CodeScan { });

    SK_FAR_FixLeaderboardRange (SK_FAR_CodeScan { });

    SK_FAR_Input_SetFastLoadScreens (__FAR_FastScreens);

    far_state_timing =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"Player state changes take 1/60 s at any framerate") );

    far_state_timing->register_to_ini ( far_prefs,
                                          L"FAR.FrameRate",
                                            L"PlayerStateTiming" );

    if (! far_state_timing->load (__FAR_StateTiming))
    {
      far_state_timing->store (__FAR_StateTiming = true);
    }

    SK_FAR_FPSFixes_SetStateTiming (__FAR_StateTiming);

    far_fix_rates =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"Frame-counted animations follow the frame time") );

    far_fix_rates->register_to_ini ( far_prefs,
                                       L"FAR.FrameRate",
                                         L"FixAnimations" );

    if (! far_fix_rates->load (__FAR_FixRates))
    {
      far_fix_rates->store (__FAR_FixRates = true);
    }

    SK_FAR_FPSFixes_Enable (__FAR_FixRates);

    // VSYNC is forced back on for Fast Load Mode in SK_FAR_PresentFirstFrame, once the build is known

#ifndef WORKING_FPS_UNCAP
    // FORCE OFF UNTIL I CAN FIX
    far_uncap_fps->set_value (false);
#endif


    far_rtss_warned =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (L"RTSS Warning Issued"));

    far_rtss_warned->register_to_ini ( far_prefs,
                                         L"FAR.Compatibility",
                                           L"WarnedAboutRTSS" );

    if (! static_cast <sk::iParameter *> (far_rtss_warned)->load ())
    {
      far_rtss_warned->store (false);
    }

    far_osd_disclaimer =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (L"OSD Disclaimer Dismissed"));

    far_osd_disclaimer->register_to_ini ( far_prefs,
                                            L"FAR.OSD",
                                              L"ShowDisclaimer" );

    if (! static_cast <sk::iParameter *> (far_osd_disclaimer)->load ())
    {
      far_osd_disclaimer->store (true);
    }


    far_accepted_license =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (L"Has accepted the license terms"));

    far_accepted_license->register_to_ini ( far_prefs,
                                              L"FAR.System",
                                                L"AcceptedLicense" );

    if (! static_cast <sk::iParameter *> (far_accepted_license)->load ())
    {
      far_accepted_license->store (false);
    }

    else
      config.imgui.show_eula = (! far_accepted_license->get_value ());


    far_bloom_width =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Width of Bloom Post-Process"));

    far_bloom_width->register_to_ini ( far_prefs,
                                         L"FAR.Lighting",
                                           L"BloomWidth" );

    if (! static_cast <sk::iParameter *> (far_bloom_width)->load ())
    {
      far_bloom_width->store (-1);
    }

    far_bloom.width = far_bloom_width->get_value ();

    // Bloom Width must be > 0 or -1, never 0!
    if (far_bloom.width <= 0) {
      far_bloom.width =                     -1;
      far_bloom_width->store (far_bloom.width);
    }

    // Only the 2017 code has a fixed-size bloom pyramid. The 2021+ code (the March 2021
    //   Microsoft Store release and everything since) sizes it to the render resolution
    //     (half of it, measured at 1600x900 and 1920x1080), so the fix would rescale an
    //       already correct pyramid. Its settings are not shown there either; FAR.ini is
    //         left alone in case the same profile is used with the 2017 build.
    if ((! game_state.is2017 ()) && far_bloom.width != -1)
    {
      dll_log->Log ( L"[FAR PlugIn]  BloomWidth=%d ignored: this release sizes its bloom to the resolution",
                       far_bloom.width );

      far_bloom.width = -1;
    }


    far_bloom_disable =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Disable Bloom"));

    far_bloom_disable->register_to_ini ( far_prefs,
                                           L"FAR.Lighting",
                                             L"DisableBloom" );

    if (! static_cast <sk::iParameter *> (far_bloom_disable)->load ())
    {
      far_bloom_disable->store (false);
    }

    far_bloom.disable = far_bloom_disable->get_value ();


    far_bloom_skip =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Test Texture Skip Factor"));

    far_bloom_skip->register_to_ini ( far_prefs,
                                        L"FAR.Temporary",
                                          L"BloomSkipLevels" );

    if (! static_cast <sk::iParameter *> (far_bloom_skip)->load ())
    {
      far_bloom_skip->store (0);
    }

    far_bloom.skip = far_bloom_skip->get_value ();


    far_fix_motion_blur =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Test Fix for Motion Blur"));

    far_fix_motion_blur->register_to_ini ( far_prefs,
                                             L"FAR.Temporary",
                                               L"FixMotionBlur" );

    if (! static_cast <sk::iParameter *> (far_fix_motion_blur)->load ())
    {
      far_fix_motion_blur->store (true);
    }

    far_ao.fix_motion_blur = far_fix_motion_blur->get_value ();


    far_ao_disable =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Disable AO"));

    far_ao_disable->register_to_ini ( far_prefs,
                                        L"FAR.Lighting",
                                          L"DisableAO" );

    if (! static_cast <sk::iParameter *> (far_ao_disable)->load ())
    {
      far_ao_disable->store (false);
    }

    far_ao.disable = far_ao_disable->get_value ();


    far_ui_smooth_grid =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Smooth UI Grid Scaling"));

    far_ui_smooth_grid->register_to_ini ( far_prefs,
                                            L"FAR.UI",
                                              L"SmoothGrid" );

    if (! static_cast <sk::iParameter *> (far_ui_smooth_grid)->load ())
    {
      far_ui_smooth_grid->store (true);
    }

    __FAR_SmoothUIGrid = far_ui_smooth_grid->get_value ();


    far_ao_fullres =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Full-Resolution Ambient Occlusion"));

    far_ao_fullres->register_to_ini ( far_prefs,
                                        L"FAR.Lighting",
                                          L"FullResAO" );

    if (! static_cast <sk::iParameter *> (far_ao_fullres)->load ())
    {
      far_ao_fullres->store (true);
    }

    __FAR_FullResAO = far_ao_fullres->get_value ();


    far_shadow_scale =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Sun Shadow Resolution Scale"));

    far_shadow_scale->register_to_ini ( far_prefs,
                                          L"FAR.Lighting",
                                            L"ShadowScale" );

    if (! static_cast <sk::iParameter *> (far_shadow_scale)->load ())
    {
      far_shadow_scale->store (1);
    }

    __FAR_ShadowScale = far_shadow_scale->get_value ();


    far_shadow_sharpen =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Shrink Sun Shadow Blur with Resolution"));

    far_shadow_sharpen->register_to_ini ( far_prefs,
                                            L"FAR.Lighting",
                                              L"SharpenShadows" );

    if (! static_cast <sk::iParameter *> (far_shadow_sharpen)->load ())
    {
      far_shadow_sharpen->store (true);
    }

    __FAR_ShadowSharpen = far_shadow_sharpen->get_value ();


    far_shadow_fit =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Fit Sun Shadow Cascades to the Whole View"));

    far_shadow_fit->register_to_ini ( far_prefs,
                                        L"FAR.Lighting",
                                          L"FixDistantShadows" );

    if (! static_cast <sk::iParameter *> (far_shadow_fit)->load ())
    {
      far_shadow_fit->store (true);
    }

    __FAR_ShadowFit = far_shadow_fit->get_value ();


    far_shadow_dist =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Sun Shadow Distance (Percent of the Game's)"));

    far_shadow_dist->register_to_ini ( far_prefs,
                                         L"FAR.Lighting",
                                           L"SunShadowDistance" );

    if (! static_cast <sk::iParameter *> (far_shadow_dist)->load ())
    {
      far_shadow_dist->store (250);
    }

    __FAR_ShadowDistance = far_shadow_dist->get_value ();

    if (__FAR_ShadowDistance < 100 || __FAR_ShadowDistance > 400)
    {
      __FAR_ShadowDistance = 250;
      far_shadow_dist->store (__FAR_ShadowDistance);
    }


    far_shadow_casters =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Sun Shadows of Objects the Game Leaves Out"));

    far_shadow_casters->register_to_ini ( far_prefs,
                                            L"FAR.Lighting",
                                              L"ExtraShadowCasters" );

    if (! static_cast <sk::iParameter *> (far_shadow_casters)->load ())
    {
      far_shadow_casters->store (1);
    }

    __FAR_ShadowCasters = far_shadow_casters->get_value ();

    if (__FAR_ShadowCasters < 0 || __FAR_ShadowCasters > 2)
    {
      __FAR_ShadowCasters = 1;
      far_shadow_casters->store (__FAR_ShadowCasters);
    }


    far_hdr_peak =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"HDR Peak Brightness (Nits, -1 = Display's, 200 or less = Game's)"));

    far_hdr_peak->register_to_ini ( far_prefs,
                                      L"FAR.HDR",
                                        L"PeakBrightness" );

    if (! static_cast <sk::iParameter *> (far_hdr_peak)->load ())
    {
      far_hdr_peak->store (FAR_HDR_PEAK_DISPLAY);
    }

    __FAR_HDRPeak = far_hdr_peak->get_value ();

    // 200 nits or less: the game's own output
    if (__FAR_HDRPeak < FAR_HDR_PEAK_DISPLAY || __FAR_HDRPeak > FAR_HDR_PEAK_MAX)
    {
      __FAR_HDRPeak = FAR_HDR_PEAK_DISPLAY;
      far_hdr_peak->store (__FAR_HDRPeak);
    }

    else if (__FAR_HDRPeak != FAR_HDR_PEAK_DISPLAY && __FAR_HDRPeak <= FAR_HDR_GAME_PEAK)
      __FAR_HDRPeak = 0;


    far_lod_dist =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Distance Detailed Models Are Kept To (Percent)"));

    far_lod_dist->register_to_ini ( far_prefs,
                                      L"FAR.LOD",
                                        L"Distance" );

    if (! static_cast <sk::iParameter *> (far_lod_dist)->load ())
    {
      far_lod_dist->store (200);
    }

    __FAR_LODDistance = far_lod_dist->get_value ();

    if (__FAR_LODDistance < 100 || __FAR_LODDistance > 400)
    {
      __FAR_LODDistance = 200;
      far_lod_dist->store (__FAR_LODDistance);
    }


    far_manual_culling =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Disable the Game's Manual Culling (LodMod.ini Lists)"));

    far_manual_culling->register_to_ini ( far_prefs,
                                            L"FAR.LOD",
                                              L"DisableManualCulling" );

    if (! far_manual_culling->load (__FAR_DisableManualCulling))
    {
      far_manual_culling->store (__FAR_DisableManualCulling = false);
    }

    if (! game_state.is2017 ())
      SK_FAR_InstallManualCulling (SK_FAR_CodeScan { });


    far_msaa_shadows =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Per-Sample Sun Shadows with MSAA"));

    far_msaa_shadows->register_to_ini ( far_prefs,
                                          L"FAR.AntiAliasing",
                                            L"PerSampleShadows" );

    if (! static_cast <sk::iParameter *> (far_msaa_shadows)->load ())
    {
      far_msaa_shadows->store (true);
    }

    __FAR_MSAAShadows = far_msaa_shadows->get_value ();


    far_water_fix =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Fix Water Refraction Speckles"));

    far_water_fix->register_to_ini ( far_prefs,
                                       L"FAR.Lighting",
                                         L"FixWaterRefraction" );

    if (! static_cast <sk::iParameter *> (far_water_fix)->load ())
    {
      far_water_fix->store (true);
    }

    __FAR_WaterFix = far_water_fix->get_value ();


    far_shaft_steps =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Sun Shaft Ray March Step Multiplier"));

    far_shaft_steps->register_to_ini ( far_prefs,
                                         L"FAR.Lighting",
                                           L"SunShaftSteps" );

    if (! static_cast <sk::iParameter *> (far_shaft_steps)->load ())
    {
      far_shaft_steps->store (4);
    }

    __FAR_ShaftSteps = far_shaft_steps->get_value ();

    if ( __FAR_ShaftSteps != 1 && __FAR_ShaftSteps != 2 &&
         __FAR_ShaftSteps != 4 && __FAR_ShaftSteps != 8 )
    {
      __FAR_ShaftSteps = 4;
      far_shaft_steps->store (__FAR_ShaftSteps);
    }


    far_ao_width =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Width of AO Post-Process"));

    far_ao_width->register_to_ini ( far_prefs,
                                      L"FAR.Lighting",
                                        L"AOWidth" );

    if (! static_cast <sk::iParameter *> (far_ao_width)->load ())
    {
      far_ao_width->store (-1);
    }

    far_ao.width = far_ao_width->get_value ();

    // AO Width must be > 0 or -1, never 0!
    if (far_ao.width <= 0) {
      far_ao.width =                  -1;
      far_ao_width->store (far_ao.width);
    }

    far_ao_height =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Height of AO Post-Process"));

    far_ao_height->register_to_ini ( far_prefs,
                                       L"FAR.Lighting",
                                         L"AOHeight" );

    if (! static_cast <sk::iParameter *> (far_ao_height)->load ())
    {
      far_ao_height->store (-1);
    }

    far_ao.height = far_ao_height->get_value ();

    // AO Height must be > 0 or -1, never 0!
    if (far_ao.height <= 0) {
      far_ao.height =                   -1;
      far_ao_height->store (far_ao.height);
    }






    auto LoadKeybind =
      [](SK_Keybind* binding, const wchar_t* ini_name) ->
        auto
        {
          auto* ret =
           dynamic_cast <sk::ParameterStringW *>
            (far_factory->create_parameter <std::wstring> (L"DESCRIPTION HERE"));

          ret->register_to_ini ( far_prefs, L"FAR.Keybinds", ini_name );

          if (! static_cast <sk::iParameter *> (ret)->load ())
          {
            binding->parse ();
            ret->store     (binding->human_readable);
          }

          binding->human_readable = ret->get_value ();
          binding->parse ();

          return ret;
        };

    far_hudless_binding = LoadKeybind (&__FAR_HUDLESS.keybind,    L"HUDFreeScreenshot");
    far_center_lock     = LoadKeybind (&far_cam.center_binding,   L"ToggleCameraCenterLock");
    far_focus_lock      = LoadKeybind (&far_cam.focus_binding,    L"ToggleCameraFocusLock");
    far_free_look       = LoadKeybind (&far_cam.freelook_binding, L"ToggleCameraFreelook");


    // Keyboard & Mouse fixes; queues hooks applied below
    SK_FAR_Input_Init ();

    // Actor tracker (debugging aid, off until enabled in the control panel)
    SK_FAR_DebugTools_Init ();



    // Right after Special K's frame limiter, before the game's frame is presented
    //   (FAR detoured SK_BeginBufferSwapEx for this before it was a plug-in)
    SK_PlugIn_API->register_cb (SK_PlugIn_Self, SK_PLUGIN_CB_BEGIN_FRAME,
      reinterpret_cast <void *> (+[](void) { SK_FAR_EndFrameEx (TRUE); }));


    far_prefs->write (far_prefs_file);


    SK_ApplyQueuedHooks ();

    SK_GetCommandProcessor ()->AddVariable ("FAR.GIWorkgroups", SK_CreateVar (SK_IVariable::Int,     &__FAR_GlobalIllumWorkGroupSize));
    //SK_GetCommandProcessor ()->AddVariable ("FAR.BusyWait",     SK_CreateVar (SK_IVariable::Boolean, &__FAR_BusyWait));

    if (game_state.is2017 ())
    {
      __SK_D3D11_PixelShader_CBuffer_Overrides->push_back (
        { 0x49a3eacf, 48, false, 1, 0, 48, { 0.0f, 1.0f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f } }
      );

      SK_FAR_CB_Override = &__SK_D3D11_PixelShader_CBuffer_Overrides->back ();
    }
  }
}

// Not currently used
bool
WINAPI
SK_FAR_ShutdownPlugin (const wchar_t* backend)
{
  UNREFERENCED_PARAMETER (backend);

  return true;
}

// Presets: the Graphics and Frame Rate settings together, and whether the control panel shows
//   each setting (Advanced Settings, for this session only: off whenever the game starts)
static bool far_show_advanced = false;

bool
SK_FAR_ShowAdvancedSettings (void)
{
  return far_show_advanced;
}

// The shadow, lighting and detail settings of each Graphics preset; Default is the game's own.
//   Global illumination is at its highest in the game already: every preset keeps it there.
struct SK_FAR_GraphicsPreset
{
  const char* name;
  int         shadow_scale;   // Sun Shadow Resolution: 1, 2, 4 (x 2048)
  int         shadow_dist;    // Sun Shadow Distance, %
  int         shadow_casters; // Extra Shadow Casters: 0 none, 1 map geometry, 2 all objects
  int         shaft_steps;    // Sun Shaft Quality: 1, 2, 4, 8
  int         lod_dist;       // Detail Distance, %
  bool        shadow_sharpen; // Sharper Shadows with Higher Resolution
  bool        shadow_fit;     // Fix Distant Shadows Cut Off at an Angle
  bool        fullres_ao;     // Full-Resolution Ambient Occlusion
  bool        no_culling;     // Disable Manual Culling
};

static constexpr SK_FAR_GraphicsPreset far_graphics_presets [] = {
  //  name         scale dist casters shafts lod   sharpen fit    AO     culling
  { "Default",     1,    100, 0,      1,     100,  false,  false, false, false },
  { "High",        2,    150, 1,      2,     150,  true,   true,  true,  false },
  { "Very High",   4,    200, 1,      4,     200,  true,   true,  true,  false },
  { "Ultra",       4,    300, 2,      8,     300,  true,   true,  true,  false }
};

// The preset the settings match, or -1 (Custom); settings this game version lacks are not compared
static int
SK_FAR_GetGraphicsPreset (void)
{
  for ( int i = 0 ; i < static_cast <int> (std::size (far_graphics_presets)) ; ++i )
  {
    const auto& p = far_graphics_presets [i];

    if ( __FAR_ShadowScale != p.shadow_scale || __FAR_ShaftSteps != p.shaft_steps ||
         __FAR_FullResAO   != p.fullres_ao   || __FAR_GlobalIllumWorkGroupSize != 128 ||
         __FAR_MINIMUM_EXT != 0.0f )
      continue;

    // No effect at the game's resolution
    if (p.shadow_scale > 1 && __FAR_ShadowSharpen != p.shadow_sharpen)
      continue;

    if (game_state.pShadowFitDiag   != nullptr && __FAR_ShadowFit            != p.shadow_fit)     continue;
    if (game_state.pShadowFarSplit  != nullptr && __FAR_ShadowDistance       != p.shadow_dist)    continue;
    if (game_state.pShadowNoCast    != nullptr && __FAR_ShadowCasters        != p.shadow_casters) continue;
    if (game_state.pLODDistance     != nullptr && __FAR_LODDistance          != p.lod_dist)       continue;
    if (far_culling.pChanged        != nullptr && __FAR_DisableManualCulling != p.no_culling)     continue;

    return i;
  }

  return -1;
}

static void
SK_FAR_SetGraphicsPreset (int preset)
{
  const auto& p = far_graphics_presets [preset];

  __FAR_ShadowScale    = p.shadow_scale;   far_shadow_scale->store   (__FAR_ShadowScale);
  __FAR_ShadowSharpen  = p.shadow_sharpen; far_shadow_sharpen->store (__FAR_ShadowSharpen);
  __FAR_ShadowFit      = p.shadow_fit;     far_shadow_fit->store     (__FAR_ShadowFit);
  __FAR_ShadowDistance = p.shadow_dist;    far_shadow_dist->store    (__FAR_ShadowDistance);
  __FAR_ShadowCasters  = p.shadow_casters; far_shadow_casters->store (__FAR_ShadowCasters);
  __FAR_ShaftSteps     = p.shaft_steps;    far_shaft_steps->store    (__FAR_ShaftSteps);
  __FAR_FullResAO      = p.fullres_ao;     far_ao_fullres->store     (__FAR_FullResAO);

  __FAR_GlobalIllumWorkGroupSize = 128;    far_gi_workgroups->store       (__FAR_GlobalIllumWorkGroupSize);
  __FAR_MINIMUM_EXT              = 0.0f;   far_gi_min_light_extent->store (__FAR_MINIMUM_EXT);

  __FAR_LODDistance = p.lod_dist;          far_lod_dist->store (__FAR_LODDistance);

  // Installed: change the copy's multiplier; otherwise the next frame installs it
  if (__FAR_LODDistanceScale != nullptr)
     *__FAR_LODDistanceScale = static_cast <float> (__FAR_LODDistance) / 100.0f;

  if (__FAR_DisableManualCulling != p.no_culling)
  {
    __FAR_DisableManualCulling = p.no_culling;
    far_manual_culling->store (__FAR_DisableManualCulling);

    SK_FAR_RecheckCulling ();
  }
}

// Which Frame Rate options this game version has (as the Frame Rate section shows them)
struct SK_FAR_FrameRateOptions
{
  bool fast_screens = game_state.is2021 () && SK_FAR_Input_FastLoadScreensAvailable ();
  bool fast_loads   = (! game_state.is2017 ()) && (! fast_screens); // Fast Load Mode instead
  bool timing       = game_state.is2021 ();
  bool rates        = game_state.is2021 () && SK_FAR_FPSFixes_Available ();
};

// 0: 60 FPS (every option off), 1: Unlocked (every option on), -1: Custom.  Both keep Faster
//   Loading Screens on: it works at 60 FPS too.  Failsafe: Cap Menus to 60 FPS
//   is left as it is: it keeps menus at 60 FPS while unlocked.
static int
SK_FAR_GetFrameRatePreset (void)
{
  const SK_FAR_FrameRateOptions has;

  const bool uncap = far_uncap_fps->get_value ();

  auto all = [&](bool on) {
    return uncap == on && ((! has.fast_screens) || __FAR_FastScreens)
                       && ((! has.fast_loads)   || __FAR_FastLoads   == on)
                       && ((! has.timing)       || __FAR_StateTiming == on)
                       && ((! has.rates)        || __FAR_FixRates    == on);
  };

  return all (false) ? 0 : all (true) ? 1 : -1;
}

static void
SK_FAR_SetFrameRatePreset (bool unlocked)
{
  const SK_FAR_FrameRateOptions has;

  SK_FAR_SetFramerateCap (unlocked);
  far_uncap_fps->store   (unlocked);

  if (has.fast_loads)
  {
    __FAR_FastLoads = unlocked;
    far_fastload->store (__FAR_FastLoads);
  }

  if (has.fast_screens)
  {
    __FAR_FastScreens = true;
    far_fast_screens->store         (__FAR_FastScreens);
    SK_FAR_Input_SetFastLoadScreens (__FAR_FastScreens);
  }

  if (has.timing)
  {
    __FAR_StateTiming = unlocked;
    far_state_timing->store        (__FAR_StateTiming);
    SK_FAR_FPSFixes_SetStateTiming (__FAR_StateTiming);
  }

  if (has.rates)
  {
    __FAR_FixRates = unlocked;
    far_fix_rates->store   (__FAR_FixRates);
    SK_FAR_FPSFixes_Enable (__FAR_FixRates);
  }
}

// One row of preset radio buttons; returns the one clicked, or -1
static int
SK_FAR_PresetRow (const char* label, const char* const* names, int count, int current, const char* tooltip)
{
  int clicked = -1;

  // The buttons start in one column, past the longest label (with the section's indent)
  const float column =
    ImGui::GetCursorPosX () + ImGui::CalcTextSize ("Frame Rate").x + ImGui::GetStyle ().ItemSpacing.x * 3.0f;

  ImGui::PushID                  (label);
  ImGui::AlignTextToFramePadding ();
  ImGui::TextUnformatted         (label);

  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ("%s", tooltip);

  for ( int i = 0 ; i < count ; ++i )
  {
    ImGui::SameLine (i == 0 ? column : 0.0f);

    if (ImGui::RadioButton (names [i], current == i) && current != i)
      clicked = i;

    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ("%s", tooltip);
  }

  if (current < 0)
  {
    ImGui::SameLine     ();
    ImGui::TextDisabled ("(Custom)");
  }

  ImGui::PopID ();

  return clicked;
}

static bool
SK_FAR_DrawPresets (void)
{
  bool changed = false;

  if (! game_state.is2017 ())
  {
    const char* names [std::size (far_graphics_presets)];

    for ( size_t i = 0 ; i < std::size (far_graphics_presets) ; ++i )
      names [i] = far_graphics_presets [i].name;

    const int pick =
      SK_FAR_PresetRow ( "Graphics", names, static_cast <int> (std::size (names)), SK_FAR_GetGraphicsPreset (),
                           "The shadow, lighting and detail settings together.  Default is the game's own;\n"
                           "the others raise them step by step.  Advanced Settings shows each of them.\n\n"
                           "Sun Shadow Resolution takes effect when the game is restarted." );

    if (pick >= 0)
    {
      SK_FAR_SetGraphicsPreset (pick);
      changed = true;
    }

    if (static_cast <UINT> (__FAR_ShadowScale) != __FAR_ShadowScaleUsed)
    {
      ImGui::SameLine     ();
      ImGui::TextDisabled ("(shadow resolution: when the game restarts)");
    }
  }

  if (game_state.patchable)
  {
    static const char* names [] = { "60 FPS", "Unlocked" };

    const int pick =
      SK_FAR_PresetRow ( "Frame Rate", names, 2, SK_FAR_GetFrameRatePreset (),
                           "60 FPS: the game's frame rate limit and none of the frame-rate fixes, with faster loading screens.\n"
                           "Unlocked: no 60 FPS limit (Special K's limiter sets the frame rate), with every\n"
                           "fix that keeps the game's speed and timing as at 60 FPS, and faster loading screens.\n\n"
                           "Faster Loading Screens is on in both." );

    if (pick >= 0)
    {
      SK_FAR_SetFrameRatePreset (pick == 1);
      changed = true;
    }
  }

  ImGui::Checkbox ("Advanced Settings", &far_show_advanced);

  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ("Shows every setting, the graphics and frame rate ones one by one, and the debug tools.\n"
                       "Off again whenever the game starts.");

  ImGui::Spacing ();

  return changed;
}

// A header inside one of FAR's sections (Graphics > Shadows): slate blue, not the sections' red
static bool
SK_FAR_SubHeader (const char* label, ImGuiTreeNodeFlags flags = 0)
{
  ImGui::PushStyleColor (ImGuiCol_Header,        ImVec4 (0.35f, 0.40f, 0.55f, 0.45f));
  ImGui::PushStyleColor (ImGuiCol_HeaderHovered, ImVec4 (0.40f, 0.46f, 0.63f, 0.80f));
  ImGui::PushStyleColor (ImGuiCol_HeaderActive,  ImVec4 (0.46f, 0.53f, 0.71f, 0.80f));

  const bool open =
    ImGui::CollapsingHeader (label, flags);

  ImGui::PopStyleColor (3);

  return open;
}

// A section shown only with Advanced Settings (Graphics, Frame Rate...): amber, not the red of the
//   sections always shown
bool
SK_FAR_AdvancedHeader (const char* label, ImGuiTreeNodeFlags flags)
{
  ImGui::PushStyleColor (ImGuiCol_Header,        ImVec4 (0.80f, 0.55f, 0.15f, 0.45f));
  ImGui::PushStyleColor (ImGuiCol_HeaderHovered, ImVec4 (0.85f, 0.60f, 0.20f, 0.80f));
  ImGui::PushStyleColor (ImGuiCol_HeaderActive,  ImVec4 (0.90f, 0.67f, 0.28f, 0.80f));

  const bool open =
    ImGui::CollapsingHeader (label, flags);

  ImGui::PopStyleColor (3);

  return open;
}

// Manual culling's state, under Debug Tools in the control panel (debug_tools.cpp)
void
SK_FAR_DrawCullingStatus (void)
{
  if (! __FAR_DisableManualCulling)
    return;

  ImGui::TextDisabled ("Manual Culling (disabled)");

  AcquireSRWLockShared (&far_culling.lock);

  if (far_culling.list_file.empty ())
    ImGui::TextColored (ImVec4 (1.f, .8f, .3f, 1.f), "No LodMod.ini found: no culling lists");
  else
  {
    ImGui::Text ("%zu soft, %zu hard culling list entries", far_culling.soft_count, far_culling.hard_count);

    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ("%hs", SK_WideCharToUTF8 (far_culling.list_file).c_str ());
  }

  ReleaseSRWLockShared (&far_culling.lock);

  ImGui::SameLine ();

  if (ImGui::Button ("Reload"))
  {
    SK_FAR_LoadCullingLists ();
    SK_FAR_RecheckCulling   ();
  }

  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ("Looked for in Special K's profile folder, the game's folder, and\n"
                       "Documents\\My Games\\NieR_Automata[_PC].");

  ImGui::Text ( "Player area %04x, %ld of %ld models hidden",
                  SK_FAR_GetCullingPlayerArea (), ReadAcquire (&far_culling.hidden),
                                                  ReadAcquire (&far_culling.calls) );

  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ("Player area: the current map cell, as [HardFilteredModels] lists it.\n"
                       "Models: counted since the game was started.");

  ImGui::Checkbox ("Log Culling Decisions", &far_culling.log);

  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ("Writes each model's area, name and whether it is hidden to the log\n"
                       "whenever the game checks them (moving between culling areas).");

  AcquireSRWLockShared (&far_culling.lock);
  const size_t overrides = SK_FAR_CountCullingOverrides ();
  ReleaseSRWLockShared (&far_culling.lock);

  if (const uint64_t trig = SK_FAR_GetCullingTrigger (); trig != UINT64_MAX)
    ImGui::Text ( "Culling trigger 0x%x:%u, %zu FAR_Culling.ini overrides",
                    static_cast <uint32_t> (trig >> 16), static_cast <uint32_t> (trig & 0xFFFF), overrides );
  else
    ImGui::Text ("No culling trigger here, %zu FAR_Culling.ini overrides", overrides);

  if (ImGui::IsItemHovered ())
    ImGui::SetTooltip ("Every model checked here, what the game and FAR do with it, and overrides\n"
                       "to draw or hide it: Debug Tools > View > Manual Culling.");
}

bool
__stdcall
SK_FAR_PlugInCfg (void)
{
  // Push this to FAR.ini so that mod updates don't repeatedly present the user with a license agreement.
  if ((! config.imgui.show_eula) && (! far_accepted_license->get_value ()))
  {
    far_accepted_license->store (true);
    far_prefs->write            (far_prefs_file);
  }


  ImGui::PushID ((const char *)u8"NieR:Automata™_CPL");

  bool changed = false;

  if (ImGui::CollapsingHeader ((const char *)u8"NieR:Automata™", ImGuiTreeNodeFlags_DefaultOpen))
  {
    ImGui::PushStyleColor (ImGuiCol_Header,        ImVec4 (0.90f, 0.40f, 0.40f, 0.45f));
    ImGui::PushStyleColor (ImGuiCol_HeaderHovered, ImVec4 (0.90f, 0.45f, 0.45f, 0.80f));
    ImGui::PushStyleColor (ImGuiCol_HeaderActive,  ImVec4 (0.87f, 0.53f, 0.53f, 0.80f));
    ImGui::TreePush       ("");

    changed |= SK_FAR_DrawPresets ();

    const bool advanced = SK_FAR_ShowAdvancedSettings ();

    // Bloom and AO size fixes for the 2017 code's fixed-size buffers; the 2021+ code sizes both to the resolution
    if (advanced && game_state.is2017 () && SK_FAR_AdvancedHeader ("Post-Processing", ImGuiTreeNodeFlags_DefaultOpen))
    {
#if 0
      if (game_state.patchable)
      {
        changed |= ImGui::Checkbox ("Manual Override", &SK_FAR_CB_Override->Enable);
      }

      if (SK_FAR_CB_Override->Enable)
      {
        ImGui::TreePush    ("");
        ImGui::BeginGroup  ();
        changed |= ImGui::SliderFloat ("Exposure",   &SK_FAR_CB_Override->Values [1], 0.0f, 1.0f);
        changed |= ImGui::SliderFloat ("Brightness", &SK_FAR_CB_Override->Values [4], 0.0f, 1.0f);
        changed |= ImGui::SliderFloat ("Vignette0",  &SK_FAR_CB_Override->Values [8], 0.0f, 1.0f);
        changed |= ImGui::SliderFloat ("Vignette1",  &SK_FAR_CB_Override->Values [9], 0.0f, 1.0f);
        ImGui::EndGroup    ();
        ImGui::TreePop     ();
      }
#endif

      ImGui::TreePush ("");

      bool bloom = (! far_bloom.disable);

      if (ImGui::Checkbox ("Bloom", &bloom))
      {
        far_bloom.disable = (! bloom);
        far_bloom_disable->store (far_bloom.disable);

        changed = true;
      }

      if (ImGui::IsItemHovered ())
        ImGui::SetTooltip ("For Debug Purposes ONLY, please leave enabled ;)");


      if (! far_bloom.disable)
      {
        ImGui::TreePush ("");

        int bloom_behavior = (far_bloom_width->get_value () != -1) ? 1 : 0;

        ImGui::BeginGroup ();

        if (ImGui::RadioButton ("Default Bloom Res. (800x450)", &bloom_behavior, 0))
        {
          changed = true;

          far_bloom_width->store (-1);
        }

        ImGui::SameLine ();

        // 1/4 resolution actually, but this is easier to describe to the end-user
        if (ImGui::RadioButton ("Native Bloom Res.",            &bloom_behavior, 1))
        {
          far_bloom_width->store (static_cast <int> (ImGui::GetIO ().DisplaySize.x));

          changed = true;
        }

        if (ImGui::IsItemHovered ()) {
          ImGui::BeginTooltip ();
          ImGui::Text        ("Improve Bloom Quality");
          ImGui::Separator   ();
          ImGui::BulletText  ("Performance Cost is Negligible");
          ImGui::BulletText  ("Changing this setting requires a full application restart");
          ImGui::EndTooltip  ();
        }

        ImGui::EndGroup ();
        ImGui::TreePop  ();
      }


      bool ao = (! far_ao.disable);

      if (game_state.is2017 ())
      {
        if (ImGui::Checkbox ("Ambient Occlusion", &ao))
        {
          far_ao.disable = (! ao);

          far_ao_disable->store (far_ao.disable);

          changed = true;
        }

        if (ImGui::IsItemHovered ())
          ImGui::SetTooltip ("For Debug Purposes ONLY, please leave enabled ;)");


        if (! far_ao.disable)
        {
          ImGui::TreePush ("");

          int ao_behavior = (far_ao_width->get_value () != -1) ? 3 : 2;

          ImGui::BeginGroup      ();
          if (ImGui::RadioButton ( game_state.is2017 ()
                                  ? "Default AO Res.    (800x450)"
                                  : "Default AO Res.    (960x540)", &ao_behavior, 2))
          {
            changed = true;

            far_ao_width->store  (-1);
            far_ao_height->store (-1);
          }

          ImGui::SameLine ();

          // 1/4 resolution actually, but this is easier to describe to the end-user
          if (ImGui::RadioButton ("Native AO Res.   ",            &ao_behavior, 3))
          {
            far_ao_width->store  (static_cast <int> (ImGui::GetIO ().DisplaySize.x));
            far_ao_height->store (static_cast <int> (ImGui::GetIO ().DisplaySize.y));

            changed = true;
          }

          if (ImGui::IsItemHovered ()) {
            ImGui::BeginTooltip ();
            ImGui::Text        ("Improve AO Quality");
            ImGui::Separator   ();
            ImGui::BulletText  ("Performance Cost is Negligible");
            ImGui::BulletText  ("Changing this setting requires a full application restart");
            ImGui::EndTooltip  ();
          }

          ImGui::EndGroup ();
          ImGui::TreePop  ();
        }
      }

      ImGui::TreePop  ();
    }

    if (advanced && SK_FAR_AdvancedHeader ("Graphics", ImGuiTreeNodeFlags_DefaultOpen))
    {
      ImGui::TreePush ("");

      if (! game_state.is2017 ())
      {
        if (SK_FAR_SubHeader ("Shadows"))
        {
          ImGui::TreePush ("");

          int shadow_res = (__FAR_ShadowScale >= 4) ? 2 : (__FAR_ShadowScale >= 2) ? 1 : 0;

          if ( ImGui::Combo ( "Sun Shadow Resolution", &shadow_res, "2048x2048 (Game Default)\0"
                                                                    "4096x4096\0"
                                                                    "8192x8192\0\0", 3 ) )
          {
            changed = true;

            __FAR_ShadowScale = (shadow_res == 2) ? 4 : (shadow_res == 1) ? 2 : 1;

            far_shadow_scale->store (__FAR_ShadowScale);
          }

          if (ImGui::IsItemHovered ())
            ImGui::SetTooltip ("Sharper shadows of characters and objects at the cost of GPU time and VRAM\n"
                               "(64 MiB at 4096, 256 MiB at 8192 per target, two targets).\n\n"
                               "Takes effect when the game is restarted.");

          if (__FAR_ShadowScale > 1 || __FAR_ShadowScaleUsed > 1)
          {
            if (ImGui::Checkbox ("Sharper Shadows with Higher Resolution", &__FAR_ShadowSharpen))
            {
              changed = true;

              far_shadow_sharpen->store (__FAR_ShadowSharpen);
            }

            if (ImGui::IsItemHovered ())
              ImGui::SetTooltip ("The game blurs shadow edges by a few texels of its 2048x2048 shadow map.\n\n"
                                 "On:  the blur shrinks with the resolution, for sharper shadow edges.\n"
                                 "Off: the shadows keep the game's softness, only smoother.");
          }

          if (game_state.pShadowFitDiag != nullptr)
          {
            if (ImGui::Checkbox ("Fix Distant Shadows Cut Off at an Angle", &__FAR_ShadowFit))
            {
              changed = true;

              far_shadow_fit->store (__FAR_ShadowFit);
            }

            if (ImGui::IsItemHovered ())
              ImGui::SetTooltip ("The game makes each shadow cascade too narrow for the part of the view it\n"
                                 "covers, so shadows at the sides of the screen end along a straight line.\n"
                                 "Fixing it covers the whole view, with each cascade 20-40%% larger (a little\n"
                                 "softer shadows; a higher Sun Shadow Resolution makes up for it).");
          }

          if (game_state.pShadowFarSplit != nullptr)
          {
            int dist = (__FAR_ShadowDistance >= 300) ? 4 : (__FAR_ShadowDistance >= 250) ? 3 :
                       (__FAR_ShadowDistance >= 200) ? 2 : (__FAR_ShadowDistance >= 150) ? 1 : 0;

            if ( ImGui::Combo ( "Sun Shadow Distance", &dist, "1x (Game Default)\0"
                                                               "1.5x\0"
                                                               "2x\0"
                                                               "2.5x\0"
                                                               "3x\0\0", 5 ) )
            {
              changed = true;

              __FAR_ShadowDistance = 100 + 50 * dist;

              far_shadow_dist->store (__FAR_ShadowDistance);
            }

            if (ImGui::IsItemHovered ())
              ImGui::SetTooltip ("How far ahead of the camera the sun casts shadows (160 m in the city).\n"
                                 "Shadows of distant buildings no longer come and go as the camera turns.\n\n"
                                 "The three farther shadow cascades grow, evenly spaced from the first,\n"
                                 "so their shadows get softer; a higher Sun Shadow Resolution makes up\n"
                                 "for it. The nearest, with the characters' shadows, stays as it is.");
          }

          if (game_state.pShadowNoCast != nullptr)
          {
            if ( ImGui::Combo ( "Extra Shadow Casters", &__FAR_ShadowCasters, "None (Game Default)\0"
                                                                              "Map Geometry\0"
                                                                              "All Objects\0\0", 3 ) )
            {
              changed = true;

              far_shadow_casters->store (__FAR_ShadowCasters);
            }

            if (ImGui::IsItemHovered ())
              ImGui::SetTooltip ("The game leaves some objects out of the sun shadows, among them the low-detail\n"
                                 "buildings drawn beyond the area around the camera that is loaded in full detail.\n"
                                 "Their shadows then appear and disappear as that area moves while walking.\n\n"
                                 "Map Geometry lets the city's own geometry cast shadows; All Objects also\n"
                                 "includes the few props the game leaves out. Both add shadow drawing work.");
          }

          ImGui::TreePop ();
        }
      }

      if (SK_FAR_SubHeader ("Lighting"))
      {
        ImGui::TreePush ("");

        // Only the 2021 release has been looked at
        if (! game_state.is2017 ())
        {
          if (ImGui::Checkbox ("Full-Resolution Ambient Occlusion", &__FAR_FullResAO))
          {
            changed = true;

            far_ao_fullres->store (__FAR_FullResAO);
          }

          if (ImGui::IsItemHovered ())
            ImGui::SetTooltip ("Computes ambient occlusion at full resolution instead of half,\n"
                               "which reduces shimmering on fine detail at a small GPU cost.");

          int shaft_steps = (__FAR_ShaftSteps >= 8) ? 3 : (__FAR_ShaftSteps >= 4) ? 2 :
                            (__FAR_ShaftSteps >= 2) ? 1 : 0;

          if ( ImGui::Combo ( "Sun Shaft Quality", &shaft_steps, "Game Default\0"
                                                                 "2x Steps\0"
                                                                 "4x Steps\0"
                                                                 "8x Steps\0\0", 4 ) )
          {
            changed = true;

            __FAR_ShaftSteps = 1 << shaft_steps;

            far_shaft_steps->store (__FAR_ShaftSteps);
          }

          if (ImGui::IsItemHovered ())
            ImGui::SetTooltip ("The game ray marches its sun shafts in only 4 to 12 steps per shadow cascade,\n"
                               "which makes them blocky. More steps give smoother, more detailed shafts at\n"
                               "some GPU cost; the brightness stays the same.");
        }

        int quality = 0;

        if (__FAR_GlobalIllumWorkGroupSize < 16)
          quality = 0;
        else if (__FAR_GlobalIllumWorkGroupSize < 32)
          quality = 1;
        else if (__FAR_GlobalIllumWorkGroupSize < 64)
          quality = 2;
        else if (__FAR_GlobalIllumWorkGroupSize < 128)
          quality = 3;
        else
          quality = 4;

        if ( ImGui::Combo ( "Global Illumination Quality", &quality, "Off (High Performance)\0"
                                                                     "Low\0"
                                                                     "Medium\0"
                                                                     "High\0"
                                                                     "Ultra (Game Default)\0\0", 5 ) )
        {
          changed = true;

          switch (quality)
          {
            case 0:
              __FAR_GlobalIllumWorkGroupSize = 0;
              break;

            case 1:
              __FAR_GlobalIllumWorkGroupSize = 16;
              break;

            case 2:
              __FAR_GlobalIllumWorkGroupSize = 32;
              break;

            case 3:
              __FAR_GlobalIllumWorkGroupSize = 64;
              break;

            default:
            case 4:
              __FAR_GlobalIllumWorkGroupSize = 128;
              break;
          }
        }

        far_gi_workgroups->store (__FAR_GlobalIllumWorkGroupSize);

        if (ImGui::IsItemHovered ())
        {
          ImGui::BeginTooltip ();
          ImGui::Text         ("Global Illumination Simulates Indirect Light Bouncing");
          ImGui::Separator    ();
          ImGui::BulletText   ("Lower quality for better performance, but less realistic lighting in shadows.");
          ImGui::BulletText   ("Please direct thanks for this feature to DrDaxxy ;)");
          ImGui::EndTooltip   ();
        }

        {
          float extent = __FAR_MINIMUM_EXT * 100.0f;

          if (ImGui::SliderFloat ("Minimum Light Extent", &extent, 0.0f, 100.0f, "%0.2f%%"))
          {
            __FAR_MINIMUM_EXT = std::min (1.0f, std::max (0.0f, extent / 100.0f));

            far_gi_min_light_extent->store (__FAR_MINIMUM_EXT);
          }

          if (ImGui::IsItemHovered ())
          {
            ImGui::BeginTooltip ();
            ImGui::Text         ("Fine-tune Light Culling");
            ImGui::Separator    ();
            ImGui::BulletText   ("Higher values are faster, but will produce visible artifacts.");
            ImGui::BulletText   ("Use Park Ruins: Attraction Sq. as a reference when adjusting this.");
            ImGui::EndTooltip   ();
          }
        }

        ImGui::TreePop ();
      }

      if ((game_state.is2021 () || game_state.pLODDistance != nullptr) &&
          SK_FAR_SubHeader ("Level of Detail"))
      {
        ImGui::TreePush ("");

        if (game_state.pLODDistance != nullptr)
        {
          int dist = (__FAR_LODDistance >= 400) ? 4 : (__FAR_LODDistance >= 300) ? 3 :
                     (__FAR_LODDistance >= 200) ? 2 : (__FAR_LODDistance >= 150) ? 1 : 0;

          if ( ImGui::Combo ( "Detail Distance", &dist, "1x (Game Default)\0"
                                                         "1.5x\0"
                                                         "2x\0"
                                                         "3x\0"
                                                         "4x\0\0", 5 ) )
          {
            changed = true;

            static constexpr int percent [] = { 100, 150, 200, 300, 400 };

            __FAR_LODDistance = percent [dist];

            far_lod_dist->store (__FAR_LODDistance);

            // Installed: change the copy's multiplier; otherwise the next frame installs it
            if (__FAR_LODDistanceScale != nullptr)
               *__FAR_LODDistanceScale = static_cast <float> (__FAR_LODDistance) / 100.0f;
          }

          if (ImGui::IsItemHovered ())
            ImGui::SetTooltip ("How far away objects keep their detailed models. The game picks them by size\n"
                               "on screen, so turning the camera, which moves it around the player, swaps\n"
                               "nearby buildings between their detailed and simple models.\n\n"
                               "Higher values draw more detailed models.");
        }

        if (far_culling.pChanged != nullptr)
        {
          if (ImGui::Checkbox ("Disable Manual Culling", &__FAR_DisableManualCulling))
          {
            changed = true;

            far_manual_culling->store (__FAR_DisableManualCulling);

            SK_FAR_RecheckCulling ();
          }

          if (ImGui::IsItemHovered ())
            ImGui::SetTooltip ("The game hides map models by hand-made lists while the camera is in some\n"
                               "places, which shows as buildings and terrain popping in. Disabled, only\n"
                               "simple (distant) models stay hidden.\n\n"
                               "Some places overlap in space; the culling lists of LodMod.ini hide what\n"
                               "would show through ([SoftFilteredModels] and [HardFilteredModels]).");

        }


        ImGui::TreePop ();
      }

      // Fix Water Refraction Speckles, Fix MSAA Edge Artifacts and Smooth Menu Grid: on by default,
      //   set in FAR.ini only ([FAR.Lighting] FixWaterRefraction, [FAR.AntiAliasing] PerSampleShadows,
      //     [FAR.UI] SmoothGrid)

      ImGui::TreePop ();
    }

    // Special K hides the display's HDR support from the game (as its own "Disable This Game's
    //   Native HDR" does, which also turns off the NVIDIA driver's HDR for the game); needs a
    //     Special K whose plug-in API has that setting
    const bool hdr_hide_available = SK_PlugIn_HDRHideAvailable ();
    const bool hdr_hidden         = hdr_hide_available && SK_PlugIn_HDRHidden ();

    // HDR as the game will have it at its next start (as now, unless changed below)
    const bool hdr_next = (__FAR_HDRPending != -1) ? (__FAR_HDRPending == 1)
                                                   : (! hdr_hidden);

    // Whether the game's display can show HDR, as Windows has it (hiding HDR from the game does
    //   not change it)
    bool       display_hdr         = false,
               display_hdr_on      = false;
    const bool display_hdr_known   = SK_PlugIn_DisplayHDR (display_hdr, display_hdr_on);

    // Shown while the game's display can show HDR, or the game writes HDR10 output (it then uses
    //   FAR's, unless set to the game's).  A Special K that does not tell about the display:
    //     once the game has written HDR10 output or while HDR is hidden, so it can be turned back
    //       on, and then for the session, as ticking the checkbox in SDR changes nothing until
    //         the game restarts
    static bool hdr_seen = false;

    hdr_seen |= (far_hdr.game_cs.p != nullptr || hdr_hidden);

    const bool hdr_section =
      display_hdr_known ? (display_hdr || far_hdr.game_cs.p != nullptr)
                        : hdr_seen;

    if ((! game_state.is2017 ()) && hdr_section &&
        ImGui::CollapsingHeader ("HDR", ImGuiTreeNodeFlags_DefaultOpen))
    {
      ImGui::TreePush ("");

      bool hdr = hdr_next;

      // Kept in FAR.ini until the game next starts: Special K's setting changes then
      if (hdr_hide_available && ImGui::Checkbox ("High Dynamic Range", &hdr))
      {
        __FAR_HDRPending = (hdr == (! hdr_hidden)) ? -1 : (hdr ? 1 : 0);

        far_hdr_pending->store (__FAR_HDRPending);
      }

      if (hdr_hide_available && ImGui::IsItemHovered ())
        ImGui::SetTooltip ("Unchecked, Special K hides the display's HDR support from the game, so it\n"
                           "shows in SDR and offers no HDR in its options (Special K's \"Disable This\n"
                           "Game's Native HDR\").\n\n"
                           "Takes effect the next time the game starts.");

      if (hdr_hide_available && __FAR_HDRPending != -1)
      {
        ImGui::SameLine     ();
        ImGui::TextDisabled ("(applies when the game restarts)");
      }

      // The game can only use HDR once Windows has it on for the display
      if (display_hdr_known && display_hdr && (! display_hdr_on) && hdr_next)
      {
        ImGui::TextDisabled ("HDR is off in Windows for this display: turn on \"Use HDR\" in Windows' display settings.");
      }

      // Usable once the game has written HDR10 output (it still does until it restarts, if HDR was
      //   just hidden); shown but disabled before that while the display can show HDR
      const bool peak_usable = (far_hdr.game_cs.p != nullptr);

      if (peak_usable || (display_hdr_known && display_hdr))
      {
        ImGui::BeginDisabled (! peak_usable);

        // Each new value rebuilds two shaders, so it is applied when the slider is let go
        static int  peak    = 0;
        static bool editing = false;

        const bool display = (__FAR_HDRPeak == FAR_HDR_PEAK_DISPLAY);

        if (! editing)
          peak = std::max (FAR_HDR_GAME_PEAK, SK_FAR_GetHDRPeak ());

        ImGui::SliderInt ( "Peak Brightness", &peak, FAR_HDR_GAME_PEAK, 1500,
                             peak <= FAR_HDR_GAME_PEAK ? "Game Default"
                                           : display ? "%d nits (Display)"
                                                     : "%d nits" );

        editing = ImGui::IsItemActive ();

        // Ctrl+Click can type in any value
        peak = std::clamp (peak, 0, FAR_HDR_PEAK_MAX);

        if (ImGui::IsItemDeactivatedAfterEdit ())
        {
          changed = true;

          __FAR_HDRPeak = peak <= FAR_HDR_GAME_PEAK ? 0 : peak;

          far_hdr_peak->store (__FAR_HDRPeak);
        }

        if (ImGui::IsItemHovered ())
          ImGui::SetTooltip ("The game tone maps and colour grades its HDR output like SDR, so highlights\n"
                             "end at 200-300 nits (its white is 200), whatever its own peak brightness.\n\n"
                             "FAR keeps everything up to that white as the game has it, and lets brighter\n"
                             "highlights (sky, sun, lights) rise smoothly up to this; pick about your\n"
                             "display's peak brightness. Replaces the game's peak brightness setting.\n\n"
                             "Follows the display's peak brightness (Special K's HDR calibration, or\n"
                             "else what the display reports) until set. Ctrl+Click to type in a value,\n"
                             "up to 4000 nits.");

        if ((! peak_usable) && ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
          ImGui::SetTooltip ("Available once the game shows HDR: High Dynamic Range checked, \"Use HDR\"\n"
                             "on in Windows' display settings, and the game's own HDR option on.");

        if (! display)
        {
          ImGui::SameLine ();

          if (ImGui::Button ("Use Display's"))
          {
            changed = true;

            __FAR_HDRPeak = FAR_HDR_PEAK_DISPLAY;

            far_hdr_peak->store (__FAR_HDRPeak);
          }

          if (ImGui::IsItemHovered ())
            ImGui::SetTooltip ("Follow the display's peak brightness, %d nits now: Special K's HDR\n"
                               "calibration, or else what the display reports.",
                                 static_cast <int> (std::lround (SK_GetCurrentRenderBackend ().display_gamut.maxLocalY)));
        }

        ImGui::EndDisabled ();
      }

      ImGui::TreePop ();
    }

    // FAR's movie folder, H.264 decoding and RTX Video (movies.cpp)
    extern bool SK_FAR_Movies_DrawSettings (void);

    changed |= SK_FAR_Movies_DrawSettings ();

    if (advanced && game_state.patchable && SK_FAR_AdvancedHeader ("Frame Rate"))
    {
      ImGui::TreePush ("");

      bool remove_cap = far_uncap_fps->get_value ();

#ifdef WORKING_FPS_UNCAP
      if (ImGui::Checkbox ("Remove 60 FPS Cap  ", &remove_cap))
      {
        changed = true;

        SK_FAR_SetFramerateCap (remove_cap);
        far_uncap_fps->store   (remove_cap);

        if (! remove_cap)
        {
                               __FAR_FastLoads = false;
          far_fastload->store (__FAR_FastLoads);
        }
      }

      if (ImGui::IsItemHovered ())
      {
        ImGui::BeginTooltip  ();
        ImGui::Text          ("Can be toggled with "); ImGui::SameLine ();
        ImGui::TextColored   (ImVec4 (1.0f, 0.8f, 0.1f, 1.0f), "Ctrl + Shift + .");
        ImGui::Separator     ();
        ImGui::TreePush      ("");

        if (game_state.is2017 ())
        {
          ImGui::TextColored (ImVec4 (0.9f, 0.9f, 0.9f, 1.0f), "Two things to consider when enabling this");
          ImGui::TreePush    ("");
          ImGui::BulletText  ("The game has no refresh rate setting, edit dxgi.ini to establish fullscreen refresh rate.");
          ImGui::BulletText  ("The mod is pre-configured with a 59.94 FPS framerate limit, adjust accordingly.");
          ImGui::TreePop     ();
        }

        else
        {
          if (SK_FAR_Input_MenuRepeatFixed ())
            ImGui::BulletText ("Menus run uncapped too, unless Failsafe: Cap Menus to 60 FPS is checked");
          else
            ImGui::BulletText ("Menus stay capped to 60 FPS: their key repeat counts frames (see Gameplay Fixes > Menu Key Repeat Independent of Frame Rate)");
        }

        ImGui::TreePop       ();
        ImGui::EndTooltip    ();
      }

      // Not on the 2021+ code with Faster Loading Screens (see useFastLoads)
      if (remove_cap && (! game_state.is2017 ()) &&
          (! (game_state.is2021 () && SK_FAR_Input_FastLoadScreensAvailable ())))
      {
        ImGui::SameLine ();

        if (ImGui::Checkbox ("Fast Load Mode", &__FAR_FastLoads))
        {
          changed = true;

          far_fastload->store (__FAR_FastLoads);

          if (__FAR_FastLoads)
          {
            SK_FAR_SetFramerateCap (true);
            far_uncap_fps->store   (true);
          }
        }

        if (ImGui::IsItemHovered ())
        {
          ImGui::SetTooltip ("Disables framerate limits during load screens to speed things the hell up.");
        }
      }

#endif

      // Loading screens wait for their animations, not only for the load (input.cpp)
      if (game_state.is2021 () && SK_FAR_Input_FastLoadScreensAvailable ())
      {
        if (ImGui::Checkbox ("Faster Loading Screens", &__FAR_FastScreens))
        {
          changed = true;

          far_fast_screens->store         (__FAR_FastScreens);
          SK_FAR_Input_SetFastLoadScreens (__FAR_FastScreens);
        }

        if (ImGui::IsItemHovered ())
        {
          ImGui::SetTooltip ( "Loading screens play their whole animation however soon the load is done; "
                              "its text types one character every few frames.  This plays it faster while "
                              "loading, so loads are quick without lifting the framerate limit." );
        }
      }

      // Each change of the player's action state costs one whole frame (input.cpp)
      if (game_state.is2021 ())
      {
        if (ImGui::Checkbox ("60 FPS Action Timing", &__FAR_StateTiming))
        {
          changed = true;

          far_state_timing->store     (__FAR_StateTiming);
          SK_FAR_FPSFixes_SetStateTiming (__FAR_StateTiming);
        }

        if (ImGui::IsItemHovered ())
        {
          ImGui::SetTooltip ( "Each time the player's action changes (dodge, fall, landing, attacks...) the game "
                              "spends one whole frame on it, so above 60 FPS action chains run a little ahead "
                              "and dodges carry slightly farther.  This holds the player still for the rest of "
                              "1/60 s after each change, as at 60 FPS." );
        }
      }

      // Animations and movement that step a fixed amount every frame (input.cpp)
      if (game_state.is2021 () && SK_FAR_FPSFixes_Available ())
      {
        if (ImGui::Checkbox ("Fix Frame-Counted Animations", &__FAR_FixRates))
        {
          changed = true;

          far_fix_rates->store      (__FAR_FixRates);
          SK_FAR_FPSFixes_Enable (__FAR_FixRates);
        }

        if (ImGui::IsItemHovered ())
        {
          ImGui::BeginTooltip ();
          ImGui::TextUnformatted ( "Some animations and movement step a fixed amount every frame, so above 60 FPS "
                                   "they run faster.  This scales them by the frame time:" );
          ImGui::Separator       ();
          ImGui::TextUnformatted (SK_FAR_FPSFixes_Summary ().c_str ());
          ImGui::TextUnformatted ("At 60 FPS they are unchanged.");
          ImGui::EndTooltip      ();
        }
      }

#ifdef WORKING_FPS_UNCAP
      // Menus run uncapped once their key repeat follows the time step (input.cpp)
      if (remove_cap && game_state.is2021 () && SK_FAR_Input_MenuRepeatFixed ())
      {
        if (ImGui::Checkbox ("Failsafe: Cap Menus to 60 FPS", &__FAR_CapMenus))
        {
          changed = true;

          far_cap_menus->store (__FAR_CapMenus);
        }

        if (ImGui::IsItemHovered ())
        {
          ImGui::SetTooltip ( "Menus run uncapped, with held keys repeating at the same speed at any framerate, "
                              "but their animations still play faster above 60 FPS, so scrolling a held list "
                              "is somewhat faster.  This brings back the 60 FPS limit in menus." );
        }
      }
#endif

      ImGui::TreePop ();
    }

    if (advanced && (game_state.is2017 () /*|| game_state.is2021 ()*/) && SK_FAR_AdvancedHeader ("Camera and HUD"))
    {
      auto Keybinding = [](SK_Keybind* binding, sk::ParameterStringW* param) ->
        auto
        {
          std::string label  = SK_WideCharToUTF8 (binding->human_readable) + "##";
                      label += binding->bind_name;

          if (ImGui::Selectable (label.c_str (), false))
          {
            ImGui::OpenPopup (binding->bind_name);
          }

          std::wstring   original_binding =
                                  binding->human_readable;
          SK_ImGui_KeybindDialog (binding);

          if (original_binding != binding->human_readable)
          {         param->store (binding->human_readable);

            return true;
          }

          return false;
        };

      ImGui::TreePush      ("");

      if (                                 game_state.pHUDOpacity != nullptr)
      ImGui::SliderFloat   ("HUD Opacity", game_state.pHUDOpacity, 0.0f, 2.0f);

      ImGui::Text          ("HUD Free Screenshot Keybinding:  "); ImGui::SameLine ();

      changed |= Keybinding (&__FAR_HUDLESS.keybind, far_hudless_binding);

      ImGui::Separator ();

      if (ImGui::Checkbox   ("Lock Camera Origin", &far_cam.center_lock))
      {
        far_cam.center_lock = (! far_cam.center_lock);
        far_cam.toggleCenterLock ();
      }

      ImGui::SameLine       ();
      changed |= Keybinding (&far_cam.center_binding, far_center_lock);

      if (ImGui::Checkbox   ("Lock Camera Focus", &far_cam.focus_lock))
      {
        far_cam.focus_lock = (! far_cam.focus_lock);
        far_cam.toggleFocusLock ();
      }


      ImGui::SameLine ();
      changed |= Keybinding (&far_cam.focus_binding, far_focus_lock);

      ImGui::Checkbox ("Use Gamepad Freelook", &__FAR_Freelook);

      ImGui::SameLine       ();
      changed |= Keybinding (&far_cam.freelook_binding, far_free_look);

      ImGui::Separator ();

      if (far_cam.pCamera != nullptr)
      ImGui::Text ( "Origin: (%.3f, %.3f, %.3f) - Look: (%.3f,%.3f,%.3f",
                      ((float *)far_cam.pCamera)[0], ((float *)far_cam.pCamera)[1], ((float *)far_cam.pCamera)[2],
                      ((float *)far_cam.pLook)[0],   ((float *)far_cam.pLook)[1],   ((float *)far_cam.pLook)[2] );

      ImGui::TreePop        ();
    }

    changed |= SK_FAR_Input_ControlPanel ();

    if ((far_logo_call != nullptr || far_idle_jbe != nullptr || SK_FAR_LoadAndPlay != nullptr ||
         far_save_owner_je != nullptr) && ImGui::CollapsingHeader ("Startup & Saves"))
    {
      ImGui::TreePush ("");

      if (far_logo_call != nullptr && ImGui::Checkbox ("Skip Startup Logos", &__FAR_SkipLogos))
      {
        changed = true;

        far_skip_logos->store    (__FAR_SkipLogos);
        SK_FAR_ApplyTitlePatches ();
      }

      if (far_logo_call != nullptr && ImGui::IsItemHovered ())
        ImGui::SetTooltip ("The game starts at the title screen without playing the logo movies.\n"
                           "Takes effect the next time the game starts.");

      if (far_idle_jbe != nullptr && ImGui::Checkbox ("No Intro Movie When Idle", &__FAR_NoIdleMovie))
      {
        changed = true;

        far_no_idle_movie->store (__FAR_NoIdleMovie);
        SK_FAR_ApplyTitlePatches ();
      }

      if (far_idle_jbe != nullptr && ImGui::IsItemHovered ())
        ImGui::SetTooltip ("The title screen plays the intro movie after 30 seconds without input.\n"
                           "This keeps it at the title screen instead.");

      if (SK_FAR_LoadAndPlay != nullptr && ImGui::Checkbox ("Load the Last Save at Startup", &__FAR_AutoLoad))
      {
        changed = true;

        far_auto_load->store (__FAR_AutoLoad);
      }

      if (SK_FAR_LoadAndPlay != nullptr && ImGui::IsItemHovered ())
      {
        ImGui::BeginTooltip ();
        ImGui::TextUnformatted ("At startup the game loads the save slot written last instead of showing the "
                                "main menu, as if it had been picked in Load.");
        ImGui::BulletText      ("Hold Shift while the game starts to go to the main menu instead.");
        ImGui::BulletText      ("Takes effect the next time the game starts.");
        ImGui::EndTooltip      ();
      }

      if (SK_FAR_LoadAndPlay != nullptr && far_auto_load_slot >= 0)
      {
        ImGui::SameLine     ();
        ImGui::TextDisabled ("(loaded slot %d this time)", far_auto_load_slot + 1);
      }

      if (far_save_owner_je != nullptr)
      {
        if (ImGui::Checkbox ("Load Other Users' Saves", &__FAR_ForeignSaves))
        {
          changed = true;

          far_foreign_saves->store   (__FAR_ForeignSaves);
          SK_FAR_ApplySaveOwnerPatch ();
        }

        if (ImGui::IsItemHovered ())
          ImGui::SetTooltip ("The game hides save games written by another user, such as saves copied from\n"
                             "a friend, from another account, or between the Steam and Microsoft Store\n"
                             "versions.  This shows and loads them anyway.\n\n"
                             "Saving again makes them yours: the game writes your user ID into them.\n"
                             "Takes effect the next time the game reads its saves (e.g. the Load menu).");
      }

      ImGui::TreePop ();
    }

    if (advanced)
      changed |= SK_FAR_DebugTools_ControlPanel ();

    // (The ReShade section that was here moved out with FAR: ReShade is set up in
    //   Special K's own plug-in list, Control Panel > Plug-Ins.)

    ImGui::TreePop       ( );
    ImGui::PopStyleColor (3);
  }

  if (changed)
    far_prefs->write (far_prefs_file);

  ImGui::PopID ();

  return true;
}

bool
__stdcall
SK_FAR_IsPlugIn (void)
{
  return far_prefs != nullptr;
}

void
far_game_state_s::uncapFPS (void)
{
  DWORD old_protect_mask;

  SK_RunOnce (SK_FAR_SetLimiterWait (SK_FAR_WaitBehavior::Busy));

  __target_fps =
    config.render.framerate.target_fps;

  if (game_state.is2017 ())
  {
    mbegin (pspinlock, 2)
    memset (pspinlock, 0x90, 2);
    mend   (pspinlock, 2)
  }

  else
  {
    mbegin (pspinlock, 2)
    pspinlock [0] = 0xEB;
    pspinlock [1] = 0x48;
    mend   (pspinlock, 2)
  }

  if (game_state.is2017 ())
  {
    mbegin (pmin_tstep, 1)
    *pmin_tstep = 0xEB;
    mend   (pmin_tstep, 1)

    mbegin (pmax_tstep, 2)
    pmax_tstep [0] = 0x90;
    pmax_tstep [1] = 0xE9;
    mend   (pmax_tstep, 2)
  }
}



void
far_game_state_s::capFPS (void)
{
  SK_RunOnce (SK_FAR_SetLimiterWait (SK_FAR_WaitBehavior::Busy));

  //if (! far_limiter_busy->get_value ())
  //  SK_FAR_SetLimiterWait (SK_FAR_WaitBehavior::Sleep);
  //else {
  // Save and later restore FPS
  //
  //   Avoid using Special K's command processor because that
  //     would store this value persistently.
  if ( config.render.framerate.target_fps <= 0.0f ||
       config.render.framerate.target_fps > 60.0f ||
                             __target_fps > 60.0f ||
                             __target_fps <= 0.0f )
  {
                             __target_fps = 60.0f;
  }

  if (game_state.is2021 ())
    return;

  DWORD  old_protect_mask;

  if (game_state.is2017 ())
  {
    mbegin (pspinlock, 2)
    pspinlock [0] = 0x77;
    pspinlock [1] = 0x9F;
    mend   (pspinlock, 2)

    mbegin (pmin_tstep, 1)
    *pmin_tstep = 0x73;
    mend   (pmin_tstep, 1)

    mbegin (pmax_tstep, 2)
    pmax_tstep [0] = 0x0F;
    pmax_tstep [1] = 0x86;
    mend   (pmax_tstep, 2)
  }

  else
  {
    if (game_state.is2017 ())
    {
      mbegin (pspinlock, 2)
      pspinlock [0] = 0x77;
      pspinlock [1] = 0x9D;
      mend   (pspinlock, 2)
    }

    else
    {
      mbegin (pspinlock, 2)
      pspinlock [0] = 0x7E;
      pspinlock [1] = 0x48;
      mend   (pspinlock, 2)
    }
  }
}


#undef mbegin
#undef mend






void far_game_state_s::initFor2021 (void)
{
  b2017          = false;
  b2021      = true;
  __FAR_FastLoads = true;

  uiBaseAddr =
    reinterpret_cast <uintptr_t> (
      SK_Debug_GetImageBaseAddr ()
    );
}

void far_game_state_s::findAddresses2021 (void)
{
  LARGE_INTEGER start;
  QueryPerformanceCounter (&start);

  const SK_FAR_CodeScan scan;

  // The only match of a pattern (-1 bytes are wildcards) in the game's code,
  //   nullptr if there is none or more than one.
  auto findUnique = [&] (const std::vector <int>& pattern) -> uint8_t*
  {
    return scan.find (pattern, 1, true);
  };

  // Data referenced by an instruction: RIP-relative displacement at disp_offset,
  //   relative to the end of the instruction at end_offset.
  //
  //  Returns nullptr unless exactly one match exists in the game's code.
  auto resolveRef = [&] ( const std::vector <int>& pattern,
                          size_t disp_offset, size_t end_offset ) -> uint8_t*
  {
    uint8_t* match =
      findUnique (pattern);

    if (match == nullptr)
      return nullptr;

    int32_t disp = 0;
    memcpy (&disp, match + disp_offset, sizeof (disp));

    return match + end_offset + disp;
  };

  {
    constexpr int X = -1; // Wildcard

    // Object that scales game time, the factor for the main clock is at +68h
    //   mov eax,[flags] | lea rcx,[object] | xor edx,edx | and eax,50000000h | cmp eax,50000000h
    uint8_t* pTimer =
      resolveRef ({ 0x8B, 0x05, X, X, X, X, 0x48, 0x8D, 0x0D, X, X, X, X, 0x33, 0xD2,
                    0x25, 0x00, 0x00, 0x00, 0x50, 0x3D, 0x00, 0x00, 0x00, 0x50 }, 9, 13);

    // The Microsoft Store build orders it differently (verified live, timer at exe+10ADD90):
    //   mov eax,[flags] | lea rcx,[object] | and eax,50000000h | mov edx,edi | cmp eax,50000000h
    if (pTimer == nullptr)
      pTimer =
        resolveRef ({ 0x8B, 0x05, X, X, X, X, 0x48, 0x8D, 0x0D, X, X, X, X,
                      0x25, 0x00, 0x00, 0x00, 0x50, 0x8B, X, 0x3D, 0x00, 0x00, 0x00, 0x50 }, 9, 13);

    // mov [loading],ebx | mov [...],ebx | mov [rbp-30h],rdi | test rcx,rcx | je  ; Load End
    uint8_t* pLoad =
      resolveRef ({ 0x89, 0x1D, X, X, X, X, 0x89, 0x1D, X, X, X, X, 0x48, 0x89, 0x7D, 0xD0,
                    0x48, 0x85, 0xC9, 0x74 }, 2, 6);

    // Cleared when the game starts loading, set again once it runs:
    //   mov [not loading],edi | lea rbp,[...] | mov [...],edi | mov esi,2  ; Load Start
    uint8_t* pNotLoad =
      resolveRef ({ 0x89, 0x3D, X, X, X, X, 0x48, 0x8D, 0x2D, X, X, X, X, 0x89, 0x3D, X, X, X, X,
                    0xBE, 0x02, 0x00, 0x00, 0x00 }, 2, 6);

    // call | mov [shortcuts],eax | mov ecx,[...]
    uint8_t* pShort =
      resolveRef ({ 0xE8, X, X, X, X, 0x89, 0x05, X, X, X, X, 0x8B, 0x0D, X, X, X, X }, 7, 11);

    // mov [cursor visible],ebx | mov eax,[...] | movss xmm8+,...
    uint8_t* pCursor =
      resolveRef ({ 0x89, 0x1D, X, X, X, X, 0x8B, 0x05, X, X, X, X, 0xF3, 0x44, 0x0F, 0x10 }, 2, 6);

    // cmp [world active],0 | movsxd rbx,ecx | jne | mov [rsp+34h],edx | lea rcx,[rsp+20h] | mov rdx,r8
    uint8_t* pWorld =
      resolveRef ({ 0x83, 0x3D, X, X, X, X, 0x00, 0x48, 0x63, 0xD9, 0x75, 0x64, 0x89, 0x54,
                    0x24, 0x34, 0x48, 0x8D, 0x4C, 0x24, 0x20, 0x49, 0x8B, 0xD0 }, 2, 7);

    // lea r8,[camera] | lea rdx,[look] | lea rcx,[rsp+40h] | call | xorps xmm3,xmm3
    uint8_t* pCam =
      resolveRef ({ 0x4C, 0x8D, 0x05, X, X, X, X, 0x48, 0x8D, 0x15, X, X, X, X, 0x48, 0x8D,
                    0x4C, 0x24, 0x40, 0xE8, X, X, X, X, 0x0F, 0x57, 0xDB }, 3, 7);

    // Menu object, its state is at +1E4h (verified by watching it while pausing)
    //   lea rcx,[object] | call | mov edx,[rbx+4] | cmp edx,500h
    uint8_t* pMenuObj =
      resolveRef ({ 0x48, 0x8D, 0x0D, X, X, X, X, 0xE8, X, X, X, X, 0x8B, 0x53, 0x04,
                    0x81, 0xFA, 0x00, 0x05, 0x00, 0x00 }, 3, 7);

    // The same object's per-frame step (+B0h, frame time * 60) is kept between 1.0 and 2.0,
    //   so above 60 FPS anything that uses it (cloth physics, icons above NPCs) runs too fast.
    //   This is the jae that skips over the 1.0 minimum.
    //
    //  divss xmm1,xmm0 | mulss xmm1,[rbx+B8h] | comiss xmm1,[1.0] | movss [rbx+B0h],xmm1
    //  jae +0F | mov [rbx+B0h],3F800000h
    uint8_t* pStepMin =
      findUnique ({ 0xF3, 0x0F, 0x5E, 0xC8, 0xF3, 0x0F, 0x59, 0x8B, 0xB8, 0x00, 0x00, 0x00,
                    0x0F, 0x2F, 0x0D, X, X, X, X, 0xF3, 0x0F, 0x11, 0x8B, 0xB0, 0x00, 0x00, 0x00,
                    0x73, 0x0F, 0xC7, 0x83, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3F });

    pFrameStepMin  = pStepMin != nullptr ? pStepMin + 27 : nullptr;

    // The sun shadow constants divide the blur radius by the atlas size the game keeps (2048):
    //   mov eax,eax | xorps xmm0,xmm0 | cvtsi2ss xmm0,rax | divss xmm11,xmm0
    pShadowBlurDiv =
      findUnique ({ 0x8B, 0xC0, 0x0F, 0x57, 0xC0, 0xF3, 0x48, 0x0F, 0x2A, 0xC0,
                    0xF3, 0x44, 0x0F, 0x5E, 0xD8 });

    // Each sun shadow cascade's size is the distance between two corners of its slice of the
    //   view, the 1st (far) and the 7th (near), copied from the corners at +6A0h + 0A0h * n:
    //   lea rbx,[r14+r14*4] | shl rbx,5 | lea rdx,[rsi+700h] | add rdx,rbx
    uint8_t* pFitDiag =
      findUnique ({ 0x4B, 0x8D, 0x1C, 0xB6, 0x48, 0xC1, 0xE3, 0x05, 0x48, 0x8D, 0x96,
                    0x00, 0x07, 0x00, 0x00, 0x48, 0x03, 0xD3 });

    pShadowFitDiag = pFitDiag != nullptr ? pFitDiag + 11 : nullptr;

    // How far each sun shadow cascade reaches, from the distances at +14h and +18h:
    //   movss xmm1,[rcx+18h] | movaps xmm0,xmm1 | subss xmm0,xmm2 | mulss xmm0,xmm13 (0.5)
    //   addss xmm0,xmm2 | movss [3rd's far],xmm0 | movss [4th's far],xmm1
    pShadowFarSplit =
      findUnique ({ 0xF3, 0x0F, 0x10, 0x49, 0x18, 0x0F, 0x28, 0xC1, 0xF3, 0x0F, 0x5C, 0xC2,
                    0xF3, 0x41, 0x0F, 0x59, 0xC5, 0xF3, 0x0F, 0x58, 0xC2,
                    0xF3, 0x0F, 0x11, 0x05, X, X, X, X, 0xF3, 0x0F, 0x11, 0x0D, X, X, X, X });

    // Sun shadow casters whose object has +80h set (from its material) are skipped:
    //   test eax,eax | je | cmp dword [rsi+80h],0 | jne skip | mov rax,[rbp+8] | test rax,rax
    //   je | cmp dword [rax+0E4h],1
    uint8_t* pNoCast =
      findUnique ({ 0x85, 0xC0, 0x74, X, 0x83, 0xBE, 0x80, 0x00, 0x00, 0x00, 0x00, 0x75, X,
                    0x48, 0x8B, 0x45, 0x08, 0x48, 0x85, 0xC0, 0x74, X,
                    0x83, 0xB8, 0xE4, 0x00, 0x00, 0x00, 0x01 });

    pShadowNoCast = pNoCast != nullptr ? pNoCast + 4 : nullptr;

    // An object's size on screen, which picks its LOD: divss xmm1,xmm0 (radius / distance)
    //   maxss xmm1,xmm8 | minss xmm1,xmm7 (1.0) | comiss xmm1,xmm7 | jb
    pLODDistance =
      findUnique ({ 0xF3, 0x0F, 0x5E, 0xC8, 0xF3, 0x41, 0x0F, 0x5F, 0xC8, 0xF3, 0x0F, 0x5D, 0xCF,
                    0x0F, 0x2F, 0xCF, 0x72 });

    pMenu          = pMenuObj != nullptr ? reinterpret_cast <DWORD *> (pMenuObj + 0x1E4) : nullptr;
    pTimeScale     = pTimer != nullptr ? reinterpret_cast <float *> (pTimer + 0x68) : nullptr;
    pLoading       = reinterpret_cast <DWORD *> (pLoad);
    pNotLoading    = reinterpret_cast <DWORD *> (pNotLoad);
    pShortcuts     = reinterpret_cast <DWORD *> (pShort);
    pCursorVisible = reinterpret_cast <DWORD *> (pCursor);
    pWorldActive   = reinterpret_cast <DWORD *> (pWorld);

    far_cam.pCamera = reinterpret_cast <vec3_t *> (pCam);
    far_cam.pLook   = pCam != nullptr ? reinterpret_cast <vec3_t *> (pCam + 0x10) : nullptr;
    far_cam.pRoll   = pCam != nullptr ? reinterpret_cast <float  *> (pCam + 0x48) : nullptr;
  }

  auto rva = [&](const void* ptr) -> uintptr_t
  {
    return ptr != nullptr ? reinterpret_cast <uintptr_t> (ptr) - uiBaseAddr : 0;
  };

  dll_log->Log ( L"[ FARState ]  Addresses searched for in %.1f ms (first frame)",
                   SK_FAR_MillisecondsSince (start) );
  dll_log->Log ( L"[ FARState ]  Per-Frame Step Minimum: %08zX, Shadow Blur Divisor: %08zX, Shadow Cascade Size: %08zX, Shadow Distance: %08zX, Shadow Casters: %08zX, LOD Distance: %08zX",
                   rva (pFrameStepMin), rva (pShadowBlurDiv), rva (pShadowFitDiag), rva (pShadowFarSplit),
                   rva (pShadowNoCast), rva (pLODDistance) );
  dll_log->Log ( L"[ FARState ]  Time Scale: %08zX, Menu: %08zX, Loading: %08zX, Not Loading: %08zX, Shortcuts: %08zX, Cursor: %08zX, World: %08zX, Camera: %08zX",
                     rva (pTimeScale),     rva (pMenu),    rva (pLoading), rva (pNotLoading), rva (pShortcuts),
                     rva (pCursorVisible), rva (pWorldActive), rva (far_cam.pCamera) );
}