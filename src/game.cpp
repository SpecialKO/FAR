//
// Copyright 2017-2023  Andon  "Kaldaien" Coleman,
//                      Niklas "DrDaxxy"  Kielblock,
//                      Peter  "Durante"  Thoman
//
//        Francesco149, Idk31, Smithfield, emoose,
//          Lilium and GitHub contributors.
//
// Copyright 2026       Aemony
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
// NieR:Automata - FAR's core (part of the FAR plug-in)
//
//   Settings, the fixes from the 2017 FAR (global illumination, bloom and ambient occlusion
//     resolution, the frame rate cap, the camera and HUD), the D3D11 hooks that the other
//       files' fixes draw through, the start of the plug-in and the control panel.
//

#include <SpecialK/stdafx.h>


#include "game.h"



#include "far_version.h"
#include "perf_overlay.h"

// Block until update finishes, otherwise the update dialog
//   will be dismissed as the game crashes when it tries to
//     draw the first frame.
volatile LONG   __FAR_init        = FALSE;
         float  __FAR_MINIMUM_EXT = far_graphics_defaults.gi_min_extent;
         bool   __FAR_Freelook    = false;
         bool   __FAR_FastLoads   = false;
         bool   __FAR_CapMenus    = far_framerate_defaults.cap_menus; // Cap menus to 60 FPS even when their key repeat is fixed
         bool   __FAR_FastScreens = far_framerate_defaults.fast_screens; // Loading screens play their animations faster (2021+ code)
         bool   __FAR_FastPauseMenu = far_framerate_defaults.fast_pause_menu; // The frozen world behind the pause menu is drawn once (2021+ code)
         bool   __FAR_SmallerUploads = far_framerate_defaults.smaller_uploads; // Buffer uploads send their data, not the zeros after it (2021+ code)
         bool   __FAR_SkipRepeatUploads = far_framerate_defaults.skip_repeat_uploads; // Uploads of the bytes a buffer already has are skipped (2021+ code)
         bool   __FAR_KeepWorkersAwake  = far_framerate_defaults.keep_workers_awake; // The game's worker threads spin between jobs (2021+ code)
         bool   __FAR_StateTiming = far_framerate_defaults.state_timing; // Player state changes cost 1/60 s above 60 FPS
         bool   __FAR_FixRates    = far_framerate_defaults.fix_rates; // Frame-counted animations follow the frame time (2021+ code)
         bool   __FAR_ForeignSaves = true; // Load save games written by other users (other accounts, or Steam <-> Microsoft Store)
         bool   __FAR_FixBossStream = true; // The Flooded City boss's rapid stream of bullets flies where the player is (2021+ code)
#if 0 // Count Play Time Past 99 Hours (game_fixes.cpp): turned off
         bool   __FAR_PlayTimePast99 = false; // The play time counts on past 99:59:59
#endif
         bool   __FAR_SkipLogos    = true; // Skip the startup logo movies
         bool   __FAR_NoIdleMovie  = false; // The title screen does not play the intro movie when idle
         bool   __FAR_AutoLoad     = false; // At startup, load the save slot written last instead of waiting at the title screen
         int    __FAR_TitleBackground = 0; // The title screen's scene: 0 = the game's choice, 1-3 = ruined city, flower field, starry night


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


far_game_state_s game_state;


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
sk::ParameterBool*    far_fast_pause_menu           = nullptr;
sk::ParameterBool*    far_smaller_uploads           = nullptr;
sk::ParameterBool*    far_skip_repeat_uploads       = nullptr;
sk::ParameterBool*    far_keep_workers_awake        = nullptr;
sk::ParameterBool*    far_fast_reflection_cubes     = nullptr;
sk::ParameterBool*    far_fast_skin_blur            = nullptr;
sk::ParameterBool*    far_fast_sun_shadows          = nullptr;
sk::ParameterBool*    far_reuse_buffers             = nullptr;
sk::ParameterBool*    far_spread_area_loading       = nullptr;
sk::ParameterBool*    far_fast_area_sort            = nullptr;
sk::ParameterBool*    far_fast_rays                 = nullptr;
sk::ParameterBool*    far_fast_scripts              = nullptr;
sk::ParameterBool*    far_small_jobs                = nullptr;
sk::ParameterInt*     far_enemy_rate                = nullptr;
sk::ParameterBool*    far_steam_in_background       = nullptr;
sk::ParameterBool*    far_state_timing              = nullptr;
sk::ParameterBool*    far_fix_rates                 = nullptr;
sk::ParameterBool*    far_foreign_saves             = nullptr;
sk::ParameterBool*    far_reserve_less_memory       = nullptr;
sk::ParameterBool*    far_fix_boss_stream           = nullptr;
#if 0 // Count Play Time Past 99 Hours
sk::ParameterBool*    far_play_time_past_99         = nullptr;
#endif
sk::ParameterBool*    far_skip_logos                = nullptr;
sk::ParameterBool*    far_no_idle_movie             = nullptr;
sk::ParameterBool*    far_auto_load                 = nullptr;
sk::ParameterInt*     far_title_background          = nullptr;
sk::ParameterInt*     far_subtitle_background       = nullptr;   // __FAR_SubtitleBackground (subtitles.cpp)
sk::ParameterBool*    far_subtitle_bg_dialogue      = nullptr;
sk::ParameterBool*    far_subtitles_on_time         = nullptr;   // __FAR_SubtitlesOnTime (subtitles.cpp)
sk::ParameterBool*    far_rtss_warned               = nullptr;
sk::ParameterBool*    far_osd_disclaimer            = nullptr;
sk::ParameterBool*    far_perf_overlay              = nullptr;
sk::ParameterBool*    far_event_timeline            = nullptr;
sk::ParameterBool*    far_event_timeline_always     = nullptr;
sk::ParameterBool*    far_accepted_license          = nullptr;
sk::ParameterStringW* far_hudless_binding           = nullptr;
sk::ParameterStringW* far_center_lock               = nullptr;
sk::ParameterStringW* far_focus_lock                = nullptr;
sk::ParameterStringW* far_free_look                 = nullptr;
sk::ParameterBool*    far_ui_smooth_grid            = nullptr;

// The faint grid drawn over menus, loading screens and hacking is authored for
//   1600x900 and drawn with a point sampler; at other resolutions its lines
//     alternate between thinner and thicker. Drawing it a little larger or
//       smaller puts them on whole pixels, each as wide and as far apart.
bool                  __FAR_SmoothUIGrid            = true;

sk::ParameterBool*    far_ao_fullres                = nullptr;

// Newer releases compute SAO at half resolution into R8_UNORM targets, which
//   makes the AO shimmer on fine detail; FAR can redo it at full resolution.
bool                  __FAR_FullResAO               = far_graphics_defaults.fullres_ao;

sk::ParameterInt*     far_shadow_scale              = nullptr;

// Newer releases render sun shadows into a 2048x2048 atlas of four 1024x1024 cascades;
//   FAR can create it 2x or 4x larger (needs a restart, it is created at startup).
int                   __FAR_ShadowScale             = far_graphics_defaults.shadow_scale;

// Private data of the enlarged shadow targets: their scale (UINT)
const GUID SKID_FAR_ShadowScale =
  { 0x6f2b4c1e, 0x93a7, 0x4d55, { 0xb8, 0x21, 0x4e, 0x0c, 0x7a, 0x93, 0x5d, 0x16 } };

volatile LONG  __FAR_ShadowTargets           = 0;

// Scale the shadow targets were actually created with (1 until one is)
UINT           __FAR_ShadowScaleUsed         = 1;

// Frames this copy of FAR has seen end (a reloaded copy looks for the shadow targets
//   an earlier copy enlarged during its first few)
volatile LONG  __FAR_FramesEnded             = 0;

sk::ParameterBool*    far_shadow_sharpen            = nullptr;

// The game blurs its shadows by a radius in texels of a 2048x2048 atlas, so a larger
//   atlas alone gives smoother but just as soft shadows; FAR can shrink the radius with it.
bool                  __FAR_ShadowSharpen           = far_graphics_defaults.shadow_sharpen;

sk::ParameterBool*    far_shadow_fit                = nullptr;

// Each sun shadow cascade is a square as wide as the distance from a far corner of its slice
//   of the view to the opposite near corner; the far plane's own diagonal is longer, so the
//     sides of the view fall outside it, and shadows there end along its edge. FAR measures
//       the far plane's diagonal instead.
bool                  __FAR_ShadowFit               = far_graphics_defaults.shadow_fit;

sk::ParameterBool*    far_shadow_steady             = nullptr;

// The game sizes each sun shadow cascade to the view at its distance, so as the camera zooms
//   every cascade is drawn at a new scale each frame and fine shadows shimmer; FAR holds the
//     sizes through a zoom (shadows.cpp, SK_FAR_HoldShadowSizes).
bool                  __FAR_ShadowSteady            = far_graphics_defaults.shadow_steady;

sk::ParameterInt*     far_shadow_cascades           = nullptr;

// The sun shadow mask uses a cascade for everything inside its square, but the casters drawn
//   into it only cover the view up to its distance, so shadows beyond that end along the edges
//     of the square. FAR either picks the cascades by distance too (its copy of the mask shader),
//       or draws every caster into every cascade and keeps the game's choice (FAR_ShadowCascades_*).
int                   __FAR_ShadowCascades          = far_graphics_defaults.shadow_cascades;

sk::ParameterInt*     far_shadow_dist               = nullptr;

// The last sun shadow cascade ends a set distance ahead of the camera (160 m in most of the
//   city), so the shadows of distant buildings come and go as the camera turns; FAR can
//     make it reach further (percent), without changing the nearer cascades.
int                   __FAR_ShadowDistance          = far_graphics_defaults.shadow_dist;

far_shadow_splits_s __FAR_ShadowSplits;

sk::ParameterInt*     far_shadow_sharp              = nullptr;

// How far the sharpest sun shadows reach (metres; 0: the game's cascades). Unless the game picks
//   the cascades with its own casters (FAR_ShadowCascades_Game), the 3rd ends a third further,
//     fading into the last over that third, and the 2nd ends halfway (by ratio) from the 1st to
//       the 3rd.
int                   __FAR_ShadowSharpDistance     = far_graphics_defaults.sharp_dist;

sk::ParameterInt*     far_shadow_near               = nullptr;

// How far the 1st sun shadow cascade, the sharpest, reaches (metres; 0: the game's, 5-15 m).
//   Its shadow map is the same size whatever its distance, so the further it reaches, the
//     softer its shadows, the characters' own among them. Not with FAR_ShadowCascades_Game.
int                   __FAR_ShadowNearDistance      = far_graphics_defaults.finest_dist;

sk::ParameterBool*    far_shadow_auto               = nullptr;

// The 2nd and 3rd sun shadow cascades (and the 1st, up to Finest Sun Shadows Up To) fitted to how
//   far the view reaches, measured on the GPU every frame (shadows.cpp, SK_FAR_MeasureShadowView),
//     in place of Sharp Sun Shadows Up To. Not with FAR_ShadowCascades_Game.
bool                  __FAR_ShadowAuto              = far_graphics_defaults.shadow_auto;

// With it, the 1st-3rd cascades' squares fitted to what is in view (shadows.cpp,
//   SK_FAR_FitShadowSquare)
sk::ParameterBool*    far_shadow_tight              = nullptr;

// The 1st-3rd cascades' distances FAR sets every frame (0: the game's); the 4th is always 0
float                 __FAR_ShadowFars [4]          = { };

float          __FAR_ShadowDistanceScale     = 1.0f;

sk::ParameterInt*     far_shadow_casters            = nullptr;

// The game keeps objects out of the sun shadows when their material says so. In the city that
//   includes much of the map geometry, among it the low-detail buildings shown outside the 7
//     hexagonal map cells (173 m apart) loaded in full detail around the camera, so shadows of
//       distant buildings appear and disappear as those cells swap.
//       0: the game's choice, 1: map geometry (MapInstance models) casts anyway, 2: everything does.
//         Read by FAR's copy of the game's check.
int                   __FAR_ShadowCasters           = far_graphics_defaults.shadow_casters;

sk::ParameterInt*     far_hdr_peak                  = nullptr;

// The High Dynamic Range checkbox, until the game next starts: -1 none, 0 hide HDR, 1 show it.
//   The game asks about HDR as it starts and again whenever it recreates its swap chain (applying
//     graphics options does), and it cannot switch between SDR and HDR10 output while it runs:
//       Special K's setting changes only as FAR loads at the next start.
sk::ParameterInt*     far_hdr_pending               = nullptr;
int            __FAR_HDRPending              = -1;

// 2021+ code, in HDR: the game tone maps and colour grades into 0-1 (SDR) and its HDR10 output
//   puts 1.0 at 200 nits, so highlights end there. FAR lets them reach this many nits instead.
//     0 (or up to 200, its white): the game's own output.
//    -1: the display's peak, as Special K knows it (its HDR calibration, or else the display's own).
int                   __FAR_HDRPeak                 = -1;
sk::ParameterInt*     far_hdr_ui_brightness         = nullptr;   // __FAR_HDRUIBrightness (hdr_ui.cpp)

sk::ParameterInt*     far_lod_dist                  = nullptr;

// 2021+ code: the game picks each object's level of detail from its size on screen (bounding
//   sphere radius / distance to the camera), so turning the camera, which moves it around the
//     player, swaps nearby buildings between their detailed and simple models. FAR multiplies
//       that size by this percent, so the detailed models are kept that much further away.
int                   __FAR_LODDistance             = far_graphics_defaults.lod_dist;

// Read by FAR's copy of the game's code; on a page of its own that FAR can write
volatile float* __FAR_LODDistanceScale       = nullptr;

sk::ParameterBool*    far_detailed_areas            = nullptr;   // __FAR_DetailedAreas (detailed_areas.cpp)

sk::ParameterBool*    far_manual_culling            = nullptr;

// 2021+ code: the game hides map models by hand-made lists while the camera is in trigger
//   volumes (manual culling), which shows as pop-in. Off: only simple (low/LOD/far) models
//     stay hidden, plus the models of LodMod.ini's [SoftFilteredModels] and [HardFilteredModels].
bool                  __FAR_DisableManualCulling    = far_graphics_defaults.no_culling;

sk::ParameterBool*    far_msaa_shadows              = nullptr;

// With MSAA, the game computes its sun shadows once per pixel, which leaves bright
//   and dark dots along the edges of objects; FAR can compute them per sample.
bool                  __FAR_MSAAShadows             = true;

sk::ParameterBool*    far_water_fix                 = nullptr;

// The water's refraction splits colour, which turns see-through objects in or behind it
//   (the fishing chair) into pink, red and blue speckles; FAR draws it with a fixed copy.
bool                  __FAR_WaterFix                = true;

sk::ParameterBool*    far_bloom_fix                 = nullptr;

// One level of the bloom pyramid is still the 2017 release's 100x56, which makes the bloom
//   of small lights flicker at high resolutions; FAR draws that level at its proper size.
bool                  __FAR_BloomFix                = far_graphics_defaults.bloom_fix;

sk::ParameterBool*    far_bloom_smooth              = nullptr;

// The bloom is an eighth of the resolution, stretched onto the screen with bilinear filtering,
//   which leaves square glows with creases around lights at high resolutions; FAR upscales it
//     with a smooth filter.
bool                  __FAR_BloomSmooth             = far_graphics_defaults.bloom_smooth;

sk::ParameterBool*    far_vignette_disable          = nullptr;

// The picture without the darkened edges the game gives it, in the world and over menus and
//   hacking (effects.cpp, SK_FAR_UseVignetteShader). A matter of taste, so no preset sets it.
bool                  __FAR_DisableVignette         = false;

sk::ParameterInt*     far_shaft_steps               = nullptr;
sk::ParameterBool*    far_shaft_steady              = nullptr;

// The sun shafts are ray marched through the shadow cascades in only 4 to 12 steps
//   each, which leaves them blocky; FAR can multiply the steps (1, 2, 4 or 8).
int                   __FAR_ShaftSteps              = far_graphics_defaults.shaft_steps;

// Each step of the sun shafts' ray march tests one texel of a coarse copy of the shadow atlas,
//   all or nothing, and the shafts switch to a far coarser cascade at a set distance, so they
//     flicker as the camera moves; FAR tests the atlas itself, blending neighbouring texels, and
//       fades from one cascade into the next (effects.cpp, SK_FAR_DrawSunShafts).
bool                  __FAR_ShaftSteady             = far_graphics_defaults.shaft_steady;

// The spot lights' shafts drawn with FAR's copy of their shader, whose march always ends
//   (effects.cpp, SK_FAR_UseSpotShaftShader); console only, for comparisons
bool                  __FAR_SpotShaftGuard          = true;


D3D11Dev_CreateBuffer_pfn             _D3D11Dev_CreateBuffer_Original              = nullptr;
D3D11Dev_CreateShaderResourceView_pfn _D3D11Dev_CreateShaderResourceView_Original  = nullptr;
D3D11Dev_CreateTexture2D_pfn          _D3D11Dev_CreateTexture2D_Original           = nullptr;
D3D11_DrawIndexed_pfn                 _D3D11_DrawIndexed_Original                  = nullptr;
D3D11_Draw_pfn                        _D3D11_Draw_Original                         = nullptr;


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

far_cam_state_s far_cam;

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
UINT   __FAR_GlobalIllumWorkGroupSize = far_graphics_defaults.gi_workgroups;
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
  // Large immutable vertex and index buffers: the same bytes again get the kept buffer (buffer_reuse.cpp)
  if (ppBuffer != nullptr && SK_FAR_BufferReuse_Eligible (pDesc, pInitialData))
    return SK_FAR_BufferReuse_Create (This, pDesc, pInitialData, ppBuffer);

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

  // Global Illumination (DrDaxxy); left out while FAR's tiled pass picks the cubes, since Ultra
  //   costs about what Off does there (the view below follows the buffer's size either way)
  if ( pDesc != nullptr && pDesc->StructureByteStride == sizeof (far_light_volume_s)       &&
                           pDesc->ByteWidth           == sizeof (far_light_volume_s) * 128 &&
                           (pDesc->BindFlags           & D3D11_BIND_SHADER_RESOURCE) ==
                                                         D3D11_BIND_SHADER_RESOURCE        &&
                           ! SK_FAR_ReflectionCubes_Tiled () )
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

  const HRESULT hr =
    _D3D11Dev_CreateBuffer_Original (This, pDesc, pInitialData, ppBuffer);

  // A new buffer can sit where one FAR keeps the last upload of was (repeat_uploads.cpp)
  if (SUCCEEDED (hr) && ppBuffer != nullptr)
    SK_FAR_RepeatUploads_BufferCreated (*ppBuffer);

  return hr;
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


void
STDMETHODCALLTYPE
SK_FAR_EndFrameEx (BOOL bWaitOnFail)
{
  static LONGLONG frames_drawn = 0;

  UNREFERENCED_PARAMETER (bWaitOnFail);

  InterlockedIncrement (&__FAR_FramesEnded);

  SK_FAR_PerfOverlay_EndFrame ();
  SK_FAR_DrawLogEndFrame ();
  SK_FAR_GPUTimeEndFrame ();
  SK_FAR_FrameProbe_EndFrame ();
  SK_FAR_RepeatUploads_EndFrame ();
  SK_FAR_BufferReuse_EndFrame ();
  SK_FAR_AreaLoading_EndFrame ();
  SK_FAR_DetailedAreas_EndFrame ();
  SK_FAR_Rays_EndFrame ();
  SK_FAR_Scripts_EndFrame ();
  SK_FAR_SmallJobs_EndFrame ();
  SK_FAR_BugFixes_EndFrame ();
  SK_FAR_Difficulty_EndFrame ();
  SK_FAR_PodSpeaker_EndFrame ();
  SK_FAR_ButtonIcons_EndFrame ();
  SK_FAR_SunShadows_EndFrame ();
  SK_FAR_HDRUI_EndFrame ();
  SK_FAR_Subtitles_EndFrame ();
  SK_FAR_SteamCalls_EndFrame ();
  SK_FAR_MemoryPools_EndFrame ();
  SK_FAR_Jobs_EndFrame ();
  SK_FAR_EntityRate_EndFrame ();
  SK_FAR_EntityProbe_EndFrame ();
  SK_FAR_RateProbe_EndFrame ();
  SK_FAR_UITrace_EndFrame ();
  SK_FAR_TitleChoices_EndFrame ();

  SK_FAR_DebugTools_Tick ();
  SK_FAR_EventTimeline_EndFrame ();
  SK_FAR_SceneRunner_EndFrame ();

  extern void SK_FAR_Culling_Tick (void);
              SK_FAR_Culling_Tick ();

  extern void SK_FAR_RefreshDisplayList (void);
              SK_FAR_RefreshDisplayList ();

  extern void SK_FAR_FollowGameHDR (void);
              SK_FAR_FollowGameHDR ();

  extern void SK_FAR_FollowWindowMonitor (void);
              SK_FAR_FollowWindowMonitor ();

  SK_FAR_FPSFixes_PressBufferTick ();
  SK_FAR_FPSFixes_StateTimingTick ();
  SK_FAR_FPSFixes_UITick ();

  // The keys for the settings, at each start until the user has opened them
  if (far_osd_disclaimer->get_value () && SK_PlugIn_HasCodeServices ())
  {
    static bool shown = false;

    if (! std::exchange (shown, true))
    {
      SK_PlugIn_Notify ( SK_NOTIFY_INFO, "Keys", "FAR (Fix Automata Rendering)",
                         "Ctrl + Shift + Backspace opens the settings (Select + Start on a gamepad).\n"
                         "Ctrl + Shift + O turns the on-screen display off and on.", 20000 );
    }

    if (SK_ImGui_ControlPanelOpen ())
    {
      SK_PlugIn_Dismiss         ("Keys");
      far_osd_disclaimer->store (false);
      far_prefs->write          (far_prefs_file);
    }
  }

  else if (far_osd_disclaimer->get_value ())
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

    // 2021+ code: hold each sun shadow cascade's size while the camera zooms.
    if (game_state.pShadowSizeCall != nullptr)
    {
      SK_FAR_HoldShadowSizes ();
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

    // 2021+ code: move the 1st sun shadow cascade to Finest Sun Shadows Up To, and the 2nd and
    //   3rd to Sharp Sun Shadows Up To.
    SK_FAR_SetShadowSharp ();

    if (game_state.pShadowFarCopy != nullptr && game_state.shadow_sharp_stage < 2 &&
        (__FAR_ShadowFars [0] > 0.0f || __FAR_ShadowFars [2] > 0.0f ||
         game_state.shadow_far_stage != 0)) // (Sun Shadow Distance: it keeps the game's last)
    {
      SK_FAR_InstallShadowSharp ();
    }

    // 2021+ code: fit the 1st-3rd cascades' squares to what is in view (with the distances)
    if (__FAR_ShadowAuto && __FAR_ShadowTight && game_state.pShadowSizeCall != nullptr &&
        SK_FAR_ShadowCascadesUsed () != FAR_ShadowCascades_Game)
    {
      SK_FAR_InstallShadowSquareFit ();
    }

    // 2021+ code: draw every sun shadow caster into every cascade for Sharpest (or back).
    if (game_state.pShadowCascadeCasters != nullptr)
    {
      SK_FAR_SetShadowCascadeCasters ();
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
          ( __FAR_ShadowScaleUsed >= 8 ? 3 :
            __FAR_ShadowScaleUsed >= 4 ? 2 : 1 )             : 0;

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
    // How the graphics start-up went (whether the game made its device before Special K hooked it)
    extern void SK_FAR_StartupError_LogStart (void);
                SK_FAR_StartupError_LogStart ();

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

        if (! SK_PlugIn_Notify ( SK_NOTIFY_WARNING, "RTSS", "RivaTuner Statistics Server is running",
                                 "If FAR does not work correctly, this is probably why.", 20000 ))
          SK_MessageBox ( L"RivaTuner Statistics Server Detected\r\n\r\n\t"
                          L"If FAR does not work correctly, this is probably why.",
                            L"Incompatible Third-Party Software", MB_OK | MB_ICONWARNING );

        far_rtss_warned->store     (true);
        far_prefs->write           (far_prefs_file);
      }
    }

    // Since people don't read guides, nag them to death... (once per game start).  For the text in the
    //   OSD only: a notification is also seen with the OSD off
    if (far_osd_disclaimer->get_value () && ! SK_FAR_Reloaded && ! SK_PlugIn_HasCodeServices ())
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
//     All but one level: the 2021+ code still draws one into a 100x56 texture, which FAR
//       replaces in its draws instead (SK_FAR_DrawBloom in effects.cpp).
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

  // Button Icons: the prompts' icons, and the controller in the options menu (button_icons.cpp)
  if (HRESULT hr; SK_FAR_ButtonIcons_CreateTexture (This, pDesc, pInitialData, ppTexture2D, &hr))
    return hr;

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


  // The sun shadow atlas (depth) and the R32_FLOAT target drawn with it; 8x is 16384x16384,
  //   the largest texture D3D11 allows
  static const UINT shadow_scale =
    ( (! game_state.is2017 ()) && ( __FAR_ShadowScale == 2 || __FAR_ShadowScale == 4 ||
                                     __FAR_ShadowScale == 8 ) ) ?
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

//
// The pause menu (2021+ code): with the world paused, the game still runs the frozen world's
//   lighting and post-processing behind the menu every frame (ambient occlusion, the shadow
//     mask, sun shafts, depth of field, bloom), though in every tab but the Map the menu covers
//       it whole: at 3840x2160 that is most of the frame (110 FPS in the Quests tab, 300 in the
//         Map, which shows a picture the game keeps).  Faster Pause Menu runs it once when the
//           menu opens and keeps what the tone mapper reads; on later frames it skips it and puts
//             the kept textures back before the tone mapper, which still draws every frame, with
//               the game's brightness setting and FAR's HDR as they are then.  The menu's own
//                 passes after it (the world seen as the menu opens and closes) run as before.
//
//  The world's chain is the frame's first draws and dispatches up to the tone mapper (PS 26363039 in
//    HDR, 7fd47208 in SDR: the same inputs, and HDR's also writes the HDR image),
//    none of them a draw of more than 24 vertices or indices (the world's own draws are larger).
//      A frame is skipped only while its calls are those of the kept frame, the same shaders in the
//        same order, and the tone mapper reads textures like those kept (the scene's own alternates
//          between two from frame to frame; the kept one is copied to the one bound): anything else
//            (the world drawn again, a setting that changes the chain) runs the frame as it is and
//              keeps the next one.
//            Some menu frames only show the last picture again (every frame in the Map tab, some in
//              others): with no call of the chain, they leave the kept textures as they are, unless
//                the tone mapper draws later in the frame.  A change of FAR's settings also keeps the
//                  chain anew.
static constexpr uint32_t FAR_MENU_TONEMAP_PS_CRC [] = { 0x26363039,   // HDR
                                                         0x7fd47208 }; // SDR
static constexpr UINT     FAR_MENU_TONEMAP_PS_SLOTS = 0x2f; // what they read: t0-t3, t5 (the others may
                                                            //   hold whatever an earlier pass left there)

static struct far_menu_world_s {
  struct call_s {
    SK_ComPtr <ID3D11DeviceChild> shader; // the pixel shader of a draw, the compute shader of a dispatch
    UINT                          count = 0;
    int                           kind  = 0; // 0 Draw, 1 DrawIndexed, 2 Dispatch
  };

  ULONG64 frame = MAXULONG64;
  int     mode  = 0;     // this frame: 0 run as it is, 1 keep the chain, 2 skip it, 3 not the chain:
                         //   run as it is, and forget the kept textures if the tone mapper draws
  UINT    index = 0;     // the chain's calls so far this frame
  bool    kept  = false; // copy [] holds what the tone mapper read, for this pause

  volatile LONG stale = 0; // a setting changed

  std::vector <call_s> calls; // the kept chain; the last one is the tone mapper's draw

  SK_ComPtr <ID3D11PixelShader> tonemap [2]; // as FAR_MENU_TONEMAP_PS_CRC, once seen (HDR switches as
                                             //   the game runs, game_fixes.cpp)

  static constexpr UINT slots = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;

  SK_ComPtr <ID3D11Resource> input [slots]; // the tone mapper's textures and buffers, by slot
  SK_ComPtr <ID3D11Resource> copy  [slots]; // FAR's copies of those the GPU writes (none: left as they are)
} far_menu_world;

void
SK_FAR_MenuWorld_Invalidate (void)
{
  InterlockedExchange (&far_menu_world.stale, 1);
}

// The textures and buffers bound to the pixel shader, in the tone mapper's slots
static void
SK_FAR_MenuWorld_GetInputs (ID3D11DeviceContext* pDevCtx, SK_ComPtr <ID3D11Resource> (&out) [far_menu_world_s::slots])
{
  ID3D11ShaderResourceView* srv [far_menu_world_s::slots] = { };

  pDevCtx->PSGetShaderResources (0, far_menu_world_s::slots, srv);

  for (UINT i = 0; i < far_menu_world_s::slots; ++i)
  {
    out [i].Release ();

    if (srv [i] != nullptr)
    {
      if ((FAR_MENU_TONEMAP_PS_SLOTS >> i) & 1)
        srv [i]->GetResource (&out [i].p);

      srv [i]->Release ();
    }
  }
}

// FAR's copy of one of the tone mapper's textures or buffers that the GPU writes, made if needed;
//   nothing for one that only the CPU writes, or that never changes
static bool
SK_FAR_MenuWorld_MakeCopy (ID3D11Device* pDev, ID3D11Resource* pRes, SK_ComPtr <ID3D11Resource>& copy)
{
  D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  pRes->GetType (&dim);

  if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
  {
    SK_ComPtr <ID3D11Texture2D> pTex;

    if (FAILED (pRes->QueryInterface (IID_PPV_ARGS (&pTex.p))))
      return false;

    D3D11_TEXTURE2D_DESC desc = { };
    pTex->GetDesc (&desc);

    if (desc.Usage != D3D11_USAGE_DEFAULT)
    {
      copy.Release ();
      return true;
    }

    SK_ComPtr <ID3D11Texture2D> have;

    if (copy.p != nullptr && SUCCEEDED (copy->QueryInterface (IID_PPV_ARGS (&have.p))))
    {
      D3D11_TEXTURE2D_DESC was = { };
      have->GetDesc (&was);

      if ( was.Width     == desc.Width     && was.Height             == desc.Height             &&
           was.Format    == desc.Format    && was.MipLevels          == desc.MipLevels          &&
           was.ArraySize == desc.ArraySize && was.SampleDesc.Count   == desc.SampleDesc.Count   &&
                                              was.SampleDesc.Quality == desc.SampleDesc.Quality )
        return true;
    }

    copy.Release ();

    desc.BindFlags      = D3D11_BIND_SHADER_RESOURCE; // it is bound as one: its format allows it
    desc.CPUAccessFlags = 0;
    desc.MiscFlags      = 0;

    SK_ComPtr <ID3D11Texture2D> pNew;

    if (FAILED (pDev->CreateTexture2D (&desc, nullptr, &pNew.p)))
      return false;

    copy = pNew.p;
    return true;
  }

  if (dim == D3D11_RESOURCE_DIMENSION_BUFFER)
  {
    SK_ComPtr <ID3D11Buffer> pBuf;

    if (FAILED (pRes->QueryInterface (IID_PPV_ARGS (&pBuf.p))))
      return false;

    D3D11_BUFFER_DESC desc = { };
    pBuf->GetDesc (&desc);

    if (desc.Usage != D3D11_USAGE_DEFAULT)
    {
      copy.Release ();
      return true;
    }

    SK_ComPtr <ID3D11Buffer> have;

    if (copy.p != nullptr && SUCCEEDED (copy->QueryInterface (IID_PPV_ARGS (&have.p))))
    {
      D3D11_BUFFER_DESC was = { };
      have->GetDesc (&was);

      if ( was.ByteWidth == desc.ByteWidth && was.MiscFlags           == desc.MiscFlags &&
                                              was.StructureByteStride == desc.StructureByteStride )
        return true;
    }

    copy.Release ();

    desc.BindFlags      = D3D11_BIND_SHADER_RESOURCE;
    desc.CPUAccessFlags = 0;
    desc.MiscFlags     &= (D3D11_RESOURCE_MISC_BUFFER_STRUCTURED | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);

    SK_ComPtr <ID3D11Buffer> pNew;

    if (FAILED (pDev->CreateBuffer (&desc, nullptr, &pNew.p)))
      return false;

    copy = pNew.p;
    return true;
  }

  return false; // Not seen with the tone mapper
}

// The same kind of texture or buffer, of the same size and format, that the GPU can write
static bool
SK_FAR_MenuWorld_SameShape (ID3D11Resource* pRes, ID3D11Resource* pCopy)
{
  D3D11_RESOURCE_DIMENSION dim  = D3D11_RESOURCE_DIMENSION_UNKNOWN,
                           dim2 = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  pRes->GetType  (&dim);
  pCopy->GetType (&dim2);

  if (dim != dim2)
    return false;

  if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
  {
    SK_ComPtr <ID3D11Texture2D> a, b;

    if ( FAILED (pRes->QueryInterface  (IID_PPV_ARGS (&a.p))) ||
         FAILED (pCopy->QueryInterface (IID_PPV_ARGS (&b.p))) )
      return false;

    D3D11_TEXTURE2D_DESC da = { }, db = { };
    a->GetDesc (&da);
    b->GetDesc (&db);

    return da.Usage     == D3D11_USAGE_DEFAULT &&
           da.Width     == db.Width     && da.Height             == db.Height             &&
           da.Format    == db.Format    && da.MipLevels          == db.MipLevels          &&
           da.ArraySize == db.ArraySize && da.SampleDesc.Count   == db.SampleDesc.Count   &&
                                           da.SampleDesc.Quality == db.SampleDesc.Quality;
  }

  if (dim == D3D11_RESOURCE_DIMENSION_BUFFER)
  {
    SK_ComPtr <ID3D11Buffer> a, b;

    if ( FAILED (pRes->QueryInterface  (IID_PPV_ARGS (&a.p))) ||
         FAILED (pCopy->QueryInterface (IID_PPV_ARGS (&b.p))) )
      return false;

    D3D11_BUFFER_DESC da = { }, db = { };
    a->GetDesc (&da);
    b->GetDesc (&db);

    return da.Usage               == D3D11_USAGE_DEFAULT &&
           da.ByteWidth           == db.ByteWidth        &&
           da.StructureByteStride == db.StructureByteStride;
  }

  return false;
}

// Keeps what the tone mapper reads, as it is bound now
static bool
SK_FAR_MenuWorld_Keep (ID3D11DeviceContext* pDevCtx)
{
  auto& state = far_menu_world;

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  if (pDev.p == nullptr)
    return false;

  SK_FAR_MenuWorld_GetInputs (pDevCtx, state.input);

  for (UINT i = 0; i < far_menu_world_s::slots; ++i)
  {
    if (state.input [i].p == nullptr)
    {
      state.copy [i].Release ();
      continue;
    }

    if (! SK_FAR_MenuWorld_MakeCopy (pDev.p, state.input [i].p, state.copy [i]))
    {
      state.copy [i].Release ();
      return false;
    }

    if (state.copy [i].p != nullptr)
      pDevCtx->CopyResource (state.copy [i].p, state.input [i].p);
  }

  return true;
}

// Draw, DrawIndexed and Dispatch ask first: true skips the call
bool
SK_FAR_MenuWorld_Skip (ID3D11DeviceContext* pDevCtx, int kind, UINT count)
{
  auto& state = far_menu_world;

  const ULONG64 frame = SK_GetFramesDrawn ();

  if (frame != state.frame)
  {
    state.frame = frame;
    state.index = 0;
    state.mode  = 0;

    const auto& g = SK_FAR_Game_Globals ();

    const bool menu =
      __FAR_FastPauseMenu && (! game_state.is2017 ()) &&
      g.ready && g.pause_phase != nullptr && *g.pause_phase == 2;

    if (InterlockedExchange (&state.stale, 0) != 0 || ! menu)
      state.kept = false;

    if (menu)
    {
      state.mode = state.kept ? 2 : 1;

      if (state.mode == 1)
        state.calls.clear ();
    }
  }

  if (state.mode == 0)
    return false;

  SK_ComPtr <ID3D11DeviceChild> shader;

  if (kind == 2)
  {
    SK_ComPtr <ID3D11ComputeShader> pCS;
    pDevCtx->CSGetShader (&pCS.p, nullptr, nullptr);
    shader = pCS.p;
  }

  else
  {
    SK_ComPtr <ID3D11PixelShader> pPS;
    pDevCtx->PSGetShader (&pPS.p, nullptr, nullptr);
    shader = pPS.p;
  }

  const bool tonemap =
    kind == 0 && shader.p != nullptr && ( shader.p == state.tonemap [0].p ||
                                          shader.p == state.tonemap [1].p );

  // Keep the chain
  if (state.mode == 1)
  {
    // The world itself is drawn, or this is no chain of full-screen passes
    if ((kind != 2 && count > 24) || state.calls.size () >= 128)
    {
      state.mode = 0;
      return false;
    }

    state.calls.push_back ({ shader, count, kind });

    bool last = tonemap;

    if ( kind == 0 && (! tonemap) && ( state.tonemap [0].p == nullptr ||
                                       state.tonemap [1].p == nullptr ) )
    {
      SK_ComPtr <ID3D11PixelShader> pPS;

      const uint32_t crc =
        SK_FAR_GetBoundPSCrc (pDevCtx, pPS);

      for ( int i = 0; i < 2; ++i )
      {
        if (crc == FAR_MENU_TONEMAP_PS_CRC [i] && state.tonemap [i].p == nullptr)
        {
          state.tonemap [i] = pPS;
          last              = true;
        }
      }
    }

    if (last)
    {
      state.mode = 0;
      state.kept = SK_FAR_MenuWorld_Keep (pDevCtx);
    }

    return false;
  }

  // Not the chain: the world was drawn anew if the tone mapper draws
  if (state.mode == 3)
  {
    if (tonemap)
    {
      state.mode = 0;
      state.kept = false;
    }

    return false;
  }

  // Skip the chain, while it is the kept one
  const auto& call = state.calls [state.index];

  if (call.kind != kind || call.count != count || call.shader.p != shader.p)
  {
    // Its first call: a frame with no chain, or another one
    state.mode = (state.index == 0 && ! tonemap) ? 3 : 0;

    if (state.mode == 0)
      state.kept = false;

    return false;
  }

  if (++state.index < state.calls.size ())
    return true;

  // The tone mapper: what it read then, and it draws
  state.mode = 0;

  SK_ComPtr <ID3D11Resource> input [far_menu_world_s::slots];
  SK_FAR_MenuWorld_GetInputs (pDevCtx, input);

  for (UINT i = 0; i < far_menu_world_s::slots; ++i)
  {
    // Kept: one like it.  Not kept (only the CPU writes it, or it never changes): the same one
    const bool fits =
      state.copy [i].p != nullptr ? input [i].p != nullptr &&
                                    SK_FAR_MenuWorld_SameShape (input [i].p, state.copy [i].p)
                                  : input [i].p == state.input [i].p;

    if (! fits)
    {
      state.kept = false;
      return false;
    }
  }

  for (UINT i = 0; i < far_menu_world_s::slots; ++i)
  {
    if (state.copy [i].p != nullptr)
      pDevCtx->CopyResource (input [i].p, state.copy [i].p);
  }

  return false;
}

__declspec (noinline)
void
WINAPI
SK_FAR_DrawIndexed (
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 IndexCount,
  _In_ UINT                 StartIndexLocation,
  _In_ INT                  BaseVertexLocation )
{
  // The paused world behind the pause menu, kept
  if (SK_FAR_MenuWorld_Skip (This, 1, IndexCount))
    return;

  bool cull = false;

  // The bloom composite may read FAR's upscaled bloom until this returns
  SK_FAR_BloomCompositeScope bloom_composite;

  // The UI draws with FAR's copy of its shader, for its brightness in HDR, until this returns
  SK_FAR_PixelShaderScope hdr_ui;

  if (SK_FAR_DrawLog_Active ())
    SK_FAR_LogDraw (This, "DrawIndexed", IndexCount, StartIndexLocation, BaseVertexLocation);

  if (SK_FAR_GPUTime_Active ())
    SK_FAR_GPUTime_Draw (This, "DrawIndexed", IndexCount);

  if (SK_FAR_HangWatch_Active ())
    SK_FAR_HangWatch_Draw (This, "DrawIndexed", IndexCount);

  if (IndexCount == 4 && StartIndexLocation == 0 && BaseVertexLocation == 0)
  {
    cull = SK_FAR_PreDraw (This);

    if ( (! cull) && (__FAR_BloomFix || __FAR_BloomSmooth) && (! game_state.is2017 ()) &&
         SK_FAR_DrawBloom (This, true, IndexCount, StartIndexLocation, BaseVertexLocation, bloom_composite) )
      return;

    // A movie frame (RTX Video, movies.cpp)
    extern bool SK_FAR_Movies_DrawFrame ( ID3D11DeviceContext*, UINT, UINT, INT,
                                          void (STDMETHODCALLTYPE *)(ID3D11DeviceContext*, UINT, UINT, INT) );

    if ((! cull) && SK_FAR_Movies_DrawFrame (This, IndexCount, StartIndexLocation, BaseVertexLocation, _D3D11_DrawIndexed_Original))
      return;

    // The skin blur's copy back (filtershadercopytex), around the skin
    if ((! cull) && __FAR_FastSkinBlur && (! game_state.is2017 ()) &&
        SK_FAR_DrawSkinBlur (This, true, IndexCount, StartIndexLocation, BaseVertexLocation))
      return;
  }

  else if (IndexCount == 54 && __FAR_SmoothUIGrid)
  {
    if (SK_FAR_HDRUI_Draw (This, true, IndexCount, StartIndexLocation, BaseVertexLocation, hdr_ui))
      return;

    if (SK_FAR_DrawSmoothUIGrid (This, IndexCount, StartIndexLocation, BaseVertexLocation))
      return;
  }

  else if (IndexCount == 6 && __FAR_DisableVignette && (! game_state.is2017 ()))
  {
    if (SK_FAR_IsVignetteSprite (This))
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

    if (SK_FAR_HDRUI_Draw (This, true, IndexCount, StartIndexLocation, BaseVertexLocation, hdr_ui))
      return;

    // The spot lights' shafts draw with FAR's copy of their shader until this returns
    SK_FAR_PixelShaderScope spot_shafts;

    if (IndexCount <= 6)
      SK_FAR_UseSpotShaftShader (This, spot_shafts);

    _D3D11_DrawIndexed_Original ( This, IndexCount,
                                    StartIndexLocation, BaseVertexLocation );
  }
}

__declspec (noinline)
void
WINAPI
SK_FAR_Draw (
  _In_ ID3D11DeviceContext *This,
  _In_ UINT                 VertexCount,
  _In_ UINT                 StartVertexLocation )
{
  // The paused world behind the pause menu, kept
  if (SK_FAR_MenuWorld_Skip (This, 0, VertexCount))
    return;

  bool cull = false;

  // The bloom composite may read FAR's upscaled bloom until this returns
  SK_FAR_BloomCompositeScope bloom_composite;

  if (SK_FAR_DrawLog_Active ())
    SK_FAR_LogDraw (This, "Draw", VertexCount, StartVertexLocation, 0);

  if (SK_FAR_GPUTime_Active ())
    SK_FAR_GPUTime_Draw (This, "Draw", VertexCount);

  if (SK_FAR_HangWatch_Active ())
    SK_FAR_HangWatch_Draw (This, "Draw", VertexCount);

  if (VertexCount == 4 && StartVertexLocation == 0)
    cull = SK_FAR_PreDraw (This);

  if ( (! cull) && VertexCount == 4 && StartVertexLocation == 0 && (__FAR_BloomFix || __FAR_BloomSmooth) &&
       (! game_state.is2017 ()) && SK_FAR_DrawBloom (This, false, VertexCount, StartVertexLocation, 0, bloom_composite) )
    return;

  if ((! cull) && (__FAR_ShaftSteps > 1 || __FAR_ShaftSteady) && (! game_state.is2017 ()))
  {
    if (SK_FAR_DrawSunShafts (This, VertexCount, StartVertexLocation))
      return;
  }

  if ((! cull) && VertexCount == 4 && __FAR_FullResAO && (! game_state.is2017 ()))
  {
    if (SK_FAR_DrawFullResSAO (This, VertexCount, StartVertexLocation))
      return;
  }

  // The skin blur's passes, around the skin
  if ((! cull) && VertexCount == 4 && StartVertexLocation == 0 && __FAR_FastSkinBlur && (! game_state.is2017 ()))
  {
    if (SK_FAR_DrawSkinBlur (This, false, VertexCount, StartVertexLocation, 0))
      return;
  }

  // The sun shadow mask draws with FAR's copy of its shader until this returns, also when the
  //   MSAA shadow mask below draws it (it draws with the shader bound when it is called)
  SK_FAR_PixelShaderScope shadow_mask;

  if ((! cull) && VertexCount == 4 && __FAR_ShadowCascadeOverlay && (! game_state.is2017 ()))
    SK_FAR_DrawShadowCascadeOverlay (This, VertexCount, StartVertexLocation);

  if ((! cull) && VertexCount == 4 && (! game_state.is2017 ()) &&
      SK_FAR_ShadowCascadesUsed () != FAR_ShadowCascades_Game)
  {
    // How far the view reaches, for the cascades fitted to it
    if (__FAR_ShadowAuto && game_state.pShadowFarCopy != nullptr)
      SK_FAR_MeasureShadowView (This);

    SK_FAR_UseShadowMaskShader (This, shadow_mask);
  }

  if ((! cull) && VertexCount == 4 && __FAR_MSAAShadows)
  {
    if (SK_FAR_DrawMSAAShadowMask (This, VertexCount, StartVertexLocation))
      return;
  }

  if ((! cull) && VertexCount == 4 && (! game_state.is2017 ()))
  {
    if (SK_FAR_DrawHDRToneMap (This, VertexCount, StartVertexLocation))
      return;
  }

  // The UI draws with FAR's copy of its shader, for its brightness in HDR, until this returns
  SK_FAR_PixelShaderScope hdr_ui;

  if ((! cull) && SK_FAR_HDRUI_Draw (This, false, VertexCount, StartVertexLocation, 0, hdr_ui))
    return;

  // The tone mapper draws with FAR's copy of its shader, without the vignette, until this returns
  SK_FAR_PixelShaderScope vignette;

  if ((! cull) && VertexCount == 4 && __FAR_DisableVignette && (! game_state.is2017 ()))
    SK_FAR_UseVignetteShader (This, vignette);

  // The spot lights' shafts draw with FAR's copy of their shader until this returns
  SK_FAR_PixelShaderScope spot_shafts;

  if ((! cull) && VertexCount <= 6)
    SK_FAR_UseSpotShaftShader (This, spot_shafts);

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
    ImGui::TextWrapped ( " Copyright 2017-2023  Andon  \"Kaldaien\" Coleman,\n"
                         "                      Niklas \"DrDaxxy\" Kielblock,\n"
                         "                      Peter  \"Durante\" Thoman\n"
                         "\n"
                         "        Francesco149, Idk31, Smithfield, emoose, Lilium and GitHub contributors.\n"
                         "\n"
                         " Copyright 2026       Aemony\n"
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
                         " DEALINGS IN THE SOFTWARE.\n"
                         "\n"
                         " FAR64.dll also contains code from Special K (its ini.cpp and parameter.cpp, its COM\n"
                         " pointer templates and a keybind helper), licensed under the GNU General Public License, version 3\n"
                         " or later, and so FAR64.dll as a whole is licensed under it. Source code:\n"
                         " https://github.com/SpecialKO/FAR and https://github.com/SpecialKO/SpecialK\n" );
  }
}



SK_D3D11_CBufferOverride* SK_FAR_CB_Override;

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

  // What fails, if the game's graphics do not start (its "No Graphic Memory" covers anything)
  if (! (SK_FAR_Reloaded || SK_FAR_LateLoad))
  {
    extern void SK_FAR_StartupError_Init (void);
                SK_FAR_StartupError_Init ();
  }

              SK_FAR_FindDisplayIndex     (SK_FAR_CodeScan { });
              SK_FAR_FindDisplayListBuilder     (SK_FAR_CodeScan { });
              SK_FAR_KeepGameHDR                (SK_FAR_CodeScan { });
              SK_FAR_FindGameHDRSwitch          (SK_FAR_CodeScan { });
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

  // jae +1Ch | mov [...] in the original Steam release (none in the 2021+ code, which is kept too)
  static constexpr uint8_t tstep_check [] = { 0x73, 0x1C, 0xC7, 0x05 };

  pmin_tstep =
    SK_FAR_ScanCode (tstep_check, nullptr, sizeof (tstep_check), nullptr, 4, true, true);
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
    SK_FAR_Difficulty_DrawNote ();
    SK_FAR_Input_DrawCursor   (control_panel_open);
    SK_FAR_Culling_DrawMarker (control_panel_open);
    SK_FAR_DrawShadowCascadeOverlayImGui ();
    SK_FAR_DrawReflectionCubeOverlayImGui ();
    SK_FAR_EventTimeline_Draw (control_panel_open);
    SK_FAR_PerfOverlay_Draw   (control_panel_open);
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
      far_uncap_fps->store (far_framerate_defaults.uncap_fps);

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
      far_fastload->store (__FAR_FastLoads = far_framerate_defaults.fast_loads);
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
      far_cap_menus->store (__FAR_CapMenus = far_framerate_defaults.cap_menus);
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
      far_fast_screens->store (__FAR_FastScreens = far_framerate_defaults.fast_screens);
    }

    far_fast_pause_menu =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"The frozen world behind the pause menu is drawn once") );

    far_fast_pause_menu->register_to_ini ( far_prefs,
                                             L"FAR.FrameRate",
                                               L"FastPauseMenu" );

    if (! far_fast_pause_menu->load (__FAR_FastPauseMenu))
    {
      far_fast_pause_menu->store (__FAR_FastPauseMenu = far_framerate_defaults.fast_pause_menu);
    }

    far_smaller_uploads =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"Buffer uploads send their data, not the zeros after it") );

    far_smaller_uploads->register_to_ini ( far_prefs,
                                          L"FAR.FrameRate",
                                            L"SmallerUploads" );

    if (! far_smaller_uploads->load (__FAR_SmallerUploads))
    {
      far_smaller_uploads->store (__FAR_SmallerUploads = far_framerate_defaults.smaller_uploads);
    }

    far_skip_repeat_uploads =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"Uploads of the bytes a buffer already has are skipped") );

    far_skip_repeat_uploads->register_to_ini ( far_prefs,
                                                 L"FAR.FrameRate",
                                                   L"SkipRepeatUploads" );

    if (! far_skip_repeat_uploads->load (__FAR_SkipRepeatUploads))
    {
      far_skip_repeat_uploads->store (__FAR_SkipRepeatUploads = far_framerate_defaults.skip_repeat_uploads);
    }

    far_keep_workers_awake =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"The game's worker threads spin between jobs instead of sleeping") );

    far_keep_workers_awake->register_to_ini ( far_prefs,
                                                L"FAR.FrameRate",
                                                  L"KeepWorkersAwake" );

    if (! far_keep_workers_awake->load (__FAR_KeepWorkersAwake))
    {
      far_keep_workers_awake->store (__FAR_KeepWorkersAwake = far_framerate_defaults.keep_workers_awake);
    }

    far_fast_reflection_cubes =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"FAR's tiled pass picks the reflection cubes, for the game's result") );

    far_fast_reflection_cubes->register_to_ini ( far_prefs,
                                                   L"FAR.FrameRate",
                                                     L"FastReflectionCubes" );

    if (! far_fast_reflection_cubes->load (__FAR_FastReflectionCubes))
    {
      far_fast_reflection_cubes->store (__FAR_FastReflectionCubes = far_framerate_defaults.fast_reflection_cubes);
    }

    far_fast_skin_blur =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"The skin blur draws only around the skin") );

    far_fast_skin_blur->register_to_ini ( far_prefs,
                                            L"FAR.FrameRate",
                                              L"FastSkinBlur" );

    if (! far_fast_skin_blur->load (__FAR_FastSkinBlur))
    {
      far_fast_skin_blur->store (__FAR_FastSkinBlur = far_framerate_defaults.fast_skin_blur);
    }

    far_fast_sun_shadows =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"Objects outside a sun shadow cascade's square are not drawn into it") );

    far_fast_sun_shadows->register_to_ini ( far_prefs,
                                              L"FAR.FrameRate",
                                                L"FasterSunShadows" );

    if (! far_fast_sun_shadows->load (__FAR_FastSunShadows))
    {
      far_fast_sun_shadows->store (__FAR_FastSunShadows = far_framerate_defaults.fast_sun_shadows);
    }

    far_reuse_buffers =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"The game gets a kept buffer when it creates the same bytes again") );

    far_reuse_buffers->register_to_ini ( far_prefs,
                                           L"FAR.FrameRate",
                                             L"ReuseIdenticalBuffers" );

    if (! far_reuse_buffers->load (__FAR_ReuseBuffers))
    {
      far_reuse_buffers->store (__FAR_ReuseBuffers = far_framerate_defaults.reuse_buffers);
    }

    far_spread_area_loading =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"Above 60 FPS the area layouts get the same time a second as at 60 FPS") );

    far_spread_area_loading->register_to_ini ( far_prefs,
                                                 L"FAR.FrameRate",
                                                   L"SpreadOutAreaLoading" );

    if (! far_spread_area_loading->load (__FAR_SpreadAreaLoading))
    {
      far_spread_area_loading->store (__FAR_SpreadAreaLoading = far_framerate_defaults.spread_area_loading);
    }

    far_fast_area_sort =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"FAR's copy of the game's insert into its sorted list of the areas' objects") );

    far_fast_area_sort->register_to_ini ( far_prefs,
                                            L"FAR.FrameRate",
                                              L"FasterAreaSorting" );

    if (! far_fast_area_sort->load (__FAR_FastAreaSort))
    {
      far_fast_area_sort->store (__FAR_FastAreaSort = far_framerate_defaults.fast_area_sort);
    }

    far_fast_rays =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"The game's collision rays skip the mesh parts they miss") );

    far_fast_rays->register_to_ini ( far_prefs,
                                       L"FAR.FrameRate",
                                         L"FasterCollisionRays" );

    if (! far_fast_rays->load (__FAR_FastRays))
    {
      far_fast_rays->store (__FAR_FastRays = far_framerate_defaults.fast_rays);
    }

    far_fast_scripts =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"The level scripts' functions are found in a hash table") );

    far_fast_scripts->register_to_ini ( far_prefs,
                                          L"FAR.FrameRate",
                                            L"FasterScriptLookups" );

    if (! far_fast_scripts->load (__FAR_FastScripts))
    {
      far_fast_scripts->store (__FAR_FastScripts = far_framerate_defaults.fast_scripts);
    }

    far_small_jobs =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"The entities' jobs that are faster on one thread run on one") );

    far_small_jobs->register_to_ini ( far_prefs,
                                        L"FAR.FrameRate",
                                          L"SmallJobsOnOneThread" );

    if (! far_small_jobs->load (__FAR_SmallJobs))
    {
      far_small_jobs->store (__FAR_SmallJobs = far_framerate_defaults.small_jobs);
    }

    far_enemy_rate =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Enemies far from 2B and the camera are updated this many times a second (0 = every frame)"));

    far_enemy_rate->register_to_ini ( far_prefs,
                                        L"FAR.FrameRate",
                                          L"FarEnemyUpdateRate" );

    if (! static_cast <sk::iParameter *> (far_enemy_rate)->load ())
    {
      far_enemy_rate->store (far_framerate_defaults.far_enemy_rate);
    }

    __FAR_FarEnemyRate = far_enemy_rate->get_value ();

    far_steam_in_background =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"FAR's thread asks Steam, the game's render thread gets FAR's answers") );

    far_steam_in_background->register_to_ini ( far_prefs,
                                                 L"FAR.FrameRate",
                                                   L"AskSteamInTheBackground" );

    if (! far_steam_in_background->load (__FAR_SteamInBackground))
    {
      far_steam_in_background->store (__FAR_SteamInBackground = far_framerate_defaults.steam_in_background);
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

    far_reserve_less_memory =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"Memory of the game's pools that was never used is given back to Windows until the game needs it") );

    far_reserve_less_memory->register_to_ini ( far_prefs,
                                                 L"FAR.Memory",
                                                   L"ReserveLessMemory" );

    if (! far_reserve_less_memory->load (__FAR_ReserveLessMemory))
    {
      far_reserve_less_memory->store (__FAR_ReserveLessMemory = false);
    }

    // Before the game reads its saves, which can be before the first frame
    SK_FAR_FindSaveOwnerCheck  (SK_FAR_CodeScan { });
    SK_FAR_ApplySaveOwnerPatch ();

    // Saves of over 99 hours crash the Load, Save and Continue screens
    SK_FAR_FixSlotPlayTime (SK_FAR_CodeScan { });

#if 0 // Count Play Time Past 99 Hours (game_fixes.cpp): turned off
    far_play_time_past_99 =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"The play time counts on past 99:59:59") );

    far_play_time_past_99->register_to_ini ( far_prefs,
                                               L"FAR.Saves",
                                                 L"PlayTimePast99Hours" );

    if (! far_play_time_past_99->load (__FAR_PlayTimePast99))
    {
      far_play_time_past_99->store (__FAR_PlayTimePast99 = false);
    }

    SK_FAR_FindPlayTimeCap    (SK_FAR_CodeScan { });
    SK_FAR_ApplyPlayTimePatch ();
#endif

    far_fix_boss_stream =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (
            L"The Flooded City boss's rapid stream of bullets flies where the player is") );

    far_fix_boss_stream->register_to_ini ( far_prefs,
                                             L"FAR.Gameplay",
                                               L"FixFloodedCityBossAttack" );

    if (! far_fix_boss_stream->load (__FAR_FixBossStream))
    {
      far_fix_boss_stream->store (__FAR_FixBossStream = true);
    }

    SK_FAR_FindBossStream       (SK_FAR_CodeScan { });
    SK_FAR_ApplyBossStreamPatch ();

    // The other Game Bug Fixes
    SK_FAR_BugFixes_Init ();
    SK_FAR_Difficulty_Init ();
    SK_FAR_PodSpeaker_Init ();
    SK_FAR_ButtonIcons_Init ();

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

    far_title_background =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Title screen background (0 = the game's choice, 1 = ruined city, 2 = flower field, 3 = starry night)"));

    far_title_background->register_to_ini ( far_prefs,
                                              L"FAR.Title",
                                                L"Background" );

    if (! static_cast <sk::iParameter *> (far_title_background)->load ())
    {
      far_title_background->store (0);
    }

    __FAR_TitleBackground = std::clamp (far_title_background->get_value (), 0, 3);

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

    // Before the game creates its movie heaps and initializes CRI Mana. Its scans, heaps and
    //   Media Foundation (about 80 ms) run on a thread of their own while the rest of this
    //     goes on, and are waited for below
    extern void SK_FAR_Movies_Init (void);
                SK_FAR_Movies_Init ();

    // Before the swap chain exists: the logos start right after it is created
    SK_FAR_FixRemoteWindowedMode (SK_FAR_CodeScan { });

    SK_FAR_FindTitlePatches  (SK_FAR_CodeScan { });
    SK_FAR_ApplyTitlePatches ();
    SK_FAR_FindAutoLoad      (SK_FAR_CodeScan { });
    SK_FAR_MoviePlayer_Find  (SK_FAR_CodeScan { });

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
      far_state_timing->store (__FAR_StateTiming = far_framerate_defaults.state_timing);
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
      far_fix_rates->store (__FAR_FixRates = far_framerate_defaults.fix_rates);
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


    far_perf_overlay =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (L"Show the performance overlay"));

    far_perf_overlay->register_to_ini ( far_prefs,
                                          L"FAR.OSD",
                                            L"PerformanceOverlay" );

    bool perf_overlay = false;

    if (! far_perf_overlay->load (perf_overlay))
      far_perf_overlay->store (perf_overlay = false);

    SK_FAR_PerfOverlay_Set (perf_overlay);


    far_event_timeline =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (L"Show the event timeline"));

    far_event_timeline->register_to_ini ( far_prefs,
                                            L"FAR.OSD",
                                              L"EventTimeline" );

    far_event_timeline_always =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (L"Show it while the control panel is closed too"));

    far_event_timeline_always->register_to_ini ( far_prefs,
                                                   L"FAR.OSD",
                                                     L"EventTimelineWhilePlaying" );

    bool event_timeline        = false,
         event_timeline_always = true;

    if (! far_event_timeline->load (event_timeline))
      far_event_timeline->store (event_timeline = false);

    if (! far_event_timeline_always->load (event_timeline_always))
      far_event_timeline_always->store (event_timeline_always = true);

    SK_FAR_EventTimeline_Set (event_timeline, event_timeline_always);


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


    far_subtitle_background =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Subtitle Background's Opacity (Percent, 0 = None)"));

    far_subtitle_background->register_to_ini ( far_prefs,
                                                 L"FAR.UI",
                                                   L"SubtitleBackground" );

    if (! static_cast <sk::iParameter *> (far_subtitle_background)->load ())
    {
      far_subtitle_background->store (50);
    }

    __FAR_SubtitleBackground = std::clamp (far_subtitle_background->get_value (), 0, 100);


    // No control of its own in the panel: only here and as a console variable
    far_subtitle_bg_dialogue =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Subtitle Background Behind Conversations and Shops Too"));

    far_subtitle_bg_dialogue->register_to_ini ( far_prefs,
                                                  L"FAR.UI",
                                                    L"SubtitleBackgroundDialogue" );

    if (! static_cast <sk::iParameter *> (far_subtitle_bg_dialogue)->load ())
    {
      far_subtitle_bg_dialogue->store (false);
    }

    __FAR_SubtitleBackgroundDialogue = far_subtitle_bg_dialogue->get_value ();


    far_subtitles_on_time =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Subtitles Appear as the Line Starts, Not Up to a Second Later"));

    far_subtitles_on_time->register_to_ini ( far_prefs,
                                               L"FAR.UI",
                                                 L"SubtitlesOnTime" );

    if (! static_cast <sk::iParameter *> (far_subtitles_on_time)->load ())
    {
      far_subtitles_on_time->store (true);
    }

    __FAR_SubtitlesOnTime = far_subtitles_on_time->get_value ();


    far_ao_fullres =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Full-Resolution Ambient Occlusion"));

    far_ao_fullres->register_to_ini ( far_prefs,
                                        L"FAR.Lighting",
                                          L"FullResAO" );

    if (! static_cast <sk::iParameter *> (far_ao_fullres)->load ())
    {
      far_ao_fullres->store (far_graphics_defaults.fullres_ao);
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
      far_shadow_scale->store (far_graphics_defaults.shadow_scale);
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
      far_shadow_sharpen->store (far_graphics_defaults.shadow_sharpen);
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
      far_shadow_fit->store (far_graphics_defaults.shadow_fit);
    }

    __FAR_ShadowFit = far_shadow_fit->get_value ();


    far_shadow_steady =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Hold Sun Shadow Cascade Sizes While the Camera Zooms"));

    far_shadow_steady->register_to_ini ( far_prefs,
                                           L"FAR.Lighting",
                                             L"SteadyShadowZoom" );

    if (! static_cast <sk::iParameter *> (far_shadow_steady)->load ())
    {
      far_shadow_steady->store (far_graphics_defaults.shadow_steady);
    }

    __FAR_ShadowSteady = far_shadow_steady->get_value ();


    far_shadow_cascades =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Sun Shadow Cascades (0 = Game's, 1 = By Distance, 2 = Sharpest)"));

    far_shadow_cascades->register_to_ini ( far_prefs,
                                             L"FAR.Lighting",
                                               L"ShadowCascades" );

    if (! static_cast <sk::iParameter *> (far_shadow_cascades)->load ())
    {
      // FAR 2.0.5 had FixShadowCascades (true: by distance)
      auto* old_fix =
        dynamic_cast <sk::ParameterBool *>
          (far_factory->create_parameter <bool> (L"Pick Sun Shadow Cascades by Distance Too"));

      old_fix->register_to_ini (far_prefs, L"FAR.Lighting", L"FixShadowCascades");

      const bool was_off =
        static_cast <sk::iParameter *> (old_fix)->load () && (! old_fix->get_value ());

      far_shadow_cascades->store (was_off ? FAR_ShadowCascades_Game
                                          : far_graphics_defaults.shadow_cascades);
    }

    __FAR_ShadowCascades = far_shadow_cascades->get_value ();

    if (__FAR_ShadowCascades < FAR_ShadowCascades_Game || __FAR_ShadowCascades > FAR_ShadowCascades_Sharpest)
    {
      __FAR_ShadowCascades = far_graphics_defaults.shadow_cascades;
      far_shadow_cascades->store (__FAR_ShadowCascades);
    }


    far_shadow_dist =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Sun Shadow Distance (Percent of the Game's)"));

    far_shadow_dist->register_to_ini ( far_prefs,
                                         L"FAR.Lighting",
                                           L"SunShadowDistance" );

    if (! static_cast <sk::iParameter *> (far_shadow_dist)->load ())
    {
      far_shadow_dist->store (far_graphics_defaults.shadow_dist);
    }

    __FAR_ShadowDistance = far_shadow_dist->get_value ();

    if (__FAR_ShadowDistance < 100 || __FAR_ShadowDistance > 400)
    {
      __FAR_ShadowDistance = 250;
      far_shadow_dist->store (__FAR_ShadowDistance);
    }


    far_shadow_sharp =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Sharpest Sun Shadows Up To (Metres, 0 = Game's)"));

    far_shadow_sharp->register_to_ini ( far_prefs,
                                          L"FAR.Lighting",
                                            L"SharpShadowDistance" );

    if (! static_cast <sk::iParameter *> (far_shadow_sharp)->load ())
    {
      far_shadow_sharp->store (far_graphics_defaults.sharp_dist);
    }

    __FAR_ShadowSharpDistance = far_shadow_sharp->get_value ();

    if (__FAR_ShadowSharpDistance < 0 || __FAR_ShadowSharpDistance > 200)
    {
      __FAR_ShadowSharpDistance = 30;
      far_shadow_sharp->store (__FAR_ShadowSharpDistance);
    }


    far_shadow_near =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Finest Sun Shadows Up To (Metres, 0 = Game's)"));

    far_shadow_near->register_to_ini ( far_prefs,
                                         L"FAR.Lighting",
                                           L"NearShadowDistance" );

    if (! static_cast <sk::iParameter *> (far_shadow_near)->load ())
    {
      far_shadow_near->store (far_graphics_defaults.finest_dist);
    }

    __FAR_ShadowNearDistance = far_shadow_near->get_value ();

    if (__FAR_ShadowNearDistance < 0 || __FAR_ShadowNearDistance > 100)
    {
      __FAR_ShadowNearDistance = 0;
      far_shadow_near->store (__FAR_ShadowNearDistance);
    }


    far_shadow_auto =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Fit Sun Shadow Cascades to How Far the View Reaches"));

    far_shadow_auto->register_to_ini ( far_prefs,
                                         L"FAR.Lighting",
                                           L"AutoShadowCascades" );

    if (! static_cast <sk::iParameter *> (far_shadow_auto)->load ())
    {
      far_shadow_auto->store (far_graphics_defaults.shadow_auto);
    }

    __FAR_ShadowAuto = far_shadow_auto->get_value ();


    far_shadow_tight =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Fit Each Sun Shadow Cascade's Square to What Is in View"));

    far_shadow_tight->register_to_ini ( far_prefs,
                                          L"FAR.Lighting",
                                            L"TightShadowCascades" );

    if (! static_cast <sk::iParameter *> (far_shadow_tight)->load ())
    {
      far_shadow_tight->store (far_graphics_defaults.shadow_tight);
    }

    __FAR_ShadowTight = far_shadow_tight->get_value ();


    far_shadow_casters =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Sun Shadows of Objects the Game Leaves Out"));

    far_shadow_casters->register_to_ini ( far_prefs,
                                            L"FAR.Lighting",
                                              L"ExtraShadowCasters" );

    if (! static_cast <sk::iParameter *> (far_shadow_casters)->load ())
    {
      far_shadow_casters->store (far_graphics_defaults.shadow_casters);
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


    far_hdr_ui_brightness =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"HDR UI Brightness (Nits, 200 = Game's)"));

    far_hdr_ui_brightness->register_to_ini ( far_prefs,
                                               L"FAR.HDR",
                                                 L"UIBrightness" );

    if (! static_cast <sk::iParameter *> (far_hdr_ui_brightness)->load ())
    {
      far_hdr_ui_brightness->store (FAR_HDR_UI_GAME);
    }

    __FAR_HDRUIBrightness = far_hdr_ui_brightness->get_value ();

    if (__FAR_HDRUIBrightness < FAR_HDR_UI_MIN || __FAR_HDRUIBrightness > FAR_HDR_PEAK_MAX)
    {
      __FAR_HDRUIBrightness = FAR_HDR_UI_GAME;
      far_hdr_ui_brightness->store (__FAR_HDRUIBrightness);
    }

    far_lod_dist =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Distance Detailed Models Are Kept To (Percent)"));

    far_lod_dist->register_to_ini ( far_prefs,
                                      L"FAR.LOD",
                                        L"Distance" );

    if (! static_cast <sk::iParameter *> (far_lod_dist)->load ())
    {
      far_lod_dist->store (far_graphics_defaults.lod_dist);
    }

    __FAR_LODDistance = far_lod_dist->get_value ();

    if (__FAR_LODDistance < 100 || __FAR_LODDistance > 400)
    {
      __FAR_LODDistance = 200;
      far_lod_dist->store (__FAR_LODDistance);
    }

    far_detailed_areas =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Draw the Map Areas Around the Near Ones in Detail"));

    far_detailed_areas->register_to_ini ( far_prefs,
                                            L"FAR.LOD",
                                              L"DetailedAreas" );

    if (! far_detailed_areas->load (__FAR_DetailedAreas))
    {
      far_detailed_areas->store (__FAR_DetailedAreas = far_graphics_defaults.detailed_areas);
    }

    far_manual_culling =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Disable the Game's Manual Culling (LodMod.ini Lists)"));

    far_manual_culling->register_to_ini ( far_prefs,
                                            L"FAR.LOD",
                                              L"DisableManualCulling" );

    if (! far_manual_culling->load (__FAR_DisableManualCulling))
    {
      far_manual_culling->store (__FAR_DisableManualCulling = far_graphics_defaults.no_culling);
    }

    if (! game_state.is2017 ())
      SK_FAR_InstallManualCulling (SK_FAR_CodeScan { });

    if (! game_state.is2017 ())
      SK_FAR_InstallBufferUploads ();

    if (! game_state.is2017 ())
      SK_FAR_InstallRepeatUploads ();

    if (! game_state.is2017 ())
      SK_FAR_InstallJobs ();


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


    far_bloom_fix =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Fix Bloom Flicker"));

    far_bloom_fix->register_to_ini ( far_prefs,
                                       L"FAR.Lighting",
                                         L"FixBloomFlicker" );

    if (! static_cast <sk::iParameter *> (far_bloom_fix)->load ())
    {
      far_bloom_fix->store (far_graphics_defaults.bloom_fix);
    }

    __FAR_BloomFix = far_bloom_fix->get_value ();


    far_bloom_smooth =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Smooth Bloom"));

    far_bloom_smooth->register_to_ini ( far_prefs,
                                          L"FAR.Lighting",
                                            L"SmoothBloom" );

    if (! static_cast <sk::iParameter *> (far_bloom_smooth)->load ())
    {
      far_bloom_smooth->store (far_graphics_defaults.bloom_smooth);
    }

    __FAR_BloomSmooth = far_bloom_smooth->get_value ();


    far_vignette_disable =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Disable Vignette"));

    far_vignette_disable->register_to_ini ( far_prefs,
                                              L"FAR.Lighting",
                                                L"DisableVignette" );

    if (! static_cast <sk::iParameter *> (far_vignette_disable)->load ())
    {
      far_vignette_disable->store (false);
    }

    __FAR_DisableVignette = far_vignette_disable->get_value ();


    far_shaft_steps =
      dynamic_cast <sk::ParameterInt *>
        (far_factory->create_parameter <int> (L"Sun Shaft Ray March Step Multiplier"));

    far_shaft_steps->register_to_ini ( far_prefs,
                                         L"FAR.Lighting",
                                           L"SunShaftSteps" );

    if (! static_cast <sk::iParameter *> (far_shaft_steps)->load ())
    {
      far_shaft_steps->store (far_graphics_defaults.shaft_steps);
    }

    __FAR_ShaftSteps = far_shaft_steps->get_value ();

    if ( __FAR_ShaftSteps != 1 && __FAR_ShaftSteps != 2 &&
         __FAR_ShaftSteps != 4 && __FAR_ShaftSteps != 8 )
    {
      __FAR_ShaftSteps = 4;
      far_shaft_steps->store (__FAR_ShaftSteps);
    }


    far_shaft_steady =
      dynamic_cast <sk::ParameterBool *>
        (far_factory->create_parameter <bool> (L"Steady Sun Shafts"));

    far_shaft_steady->register_to_ini ( far_prefs,
                                          L"FAR.Lighting",
                                            L"SteadySunShafts" );

    if (! static_cast <sk::iParameter *> (far_shaft_steady)->load ())
    {
      far_shaft_steady->store (far_graphics_defaults.shaft_steady);
    }

    __FAR_ShaftSteady = far_shaft_steady->get_value ();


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

    // After the frame is presented: GPU timings (draw_log.cpp) mark where the present ends
    SK_PlugIn_API->register_cb (SK_PlugIn_Self, SK_PLUGIN_CB_END_FRAME,
      reinterpret_cast <void *> (+[](void) {
        SK_FAR_PerfOverlay_PresentDone ();

        if (SK_FAR_GPUTime_Active ())
          SK_FAR_GPUTime_Mark (nullptr, "Present", 0, nullptr, nullptr);

        SK_FAR_HangWatch_PresentDone ();
      }));

    // A controller has come or gone, or something about it has changed; an older Special K refuses this
    SK_PlugIn_API->register_cb (SK_PlugIn_Self, SK_PLUGIN_CB_CONTROLLERS_CHANGED,
      reinterpret_cast <void *> (+[](void) {
        SK_FAR_ButtonIcons_ControllersChanged ();
        SK_FAR_PodSpeaker_ControllersChanged  ();
      }));

    // So have the displays (game_fixes.cpp)
    extern void SK_FAR_DisplaysChanged (void);

    SK_PlugIn_API->register_cb (SK_PlugIn_Self, SK_PLUGIN_CB_DISPLAYS_CHANGED,
      reinterpret_cast <void *> (&SK_FAR_DisplaysChanged));

    dll_log->Log ( L"[   FAR    ] Special K's plug-in API %u.%u%ws", SK_PlugIn_API->major, SK_PlugIn_API->minor,
                     SK_PlugIn_HasServices () ? L"" : L": some features need a newer Special K" );


    // Special K's DXGI hooks go in only after this returns, while the game makes its device and
    //   swap chain. When they came in later than that (FAR's init was ~50 ms longer with the
    //     movie setup in line), some starts lost the game's first resize: render targets made
    //       later at another size, no logo or title background, black movies
    extern void SK_FAR_Movies_InitWait (void);
                SK_FAR_Movies_InitWait ();

    SK_FAR_ScanCache_Save (L"init");

    far_prefs->write (far_prefs_file);


    SK_ApplyQueuedHooks ();

    SK_GetCommandProcessor ()->AddVariable ("FAR.GIWorkgroups", SK_CreateVar (SK_IVariable::Int,     &__FAR_GlobalIllumWorkGroupSize));
    SK_GetCommandProcessor ()->AddVariable ("FAR.BloomFix",     SK_CreateVar (SK_IVariable::Boolean, &__FAR_BloomFix));
    SK_GetCommandProcessor ()->AddVariable ("FAR.BloomSmooth",  SK_CreateVar (SK_IVariable::Boolean, &__FAR_BloomSmooth));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ShaftGameReach", SK_CreateVar (SK_IVariable::Boolean, &__FAR_ShaftGameReach));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ShaftSteady",  SK_CreateVar (SK_IVariable::Boolean, &__FAR_ShaftSteady));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FastSkyShafts", SK_CreateVar (SK_IVariable::Boolean, &__FAR_FastSkyShafts));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ShaftSums",     SK_CreateVar (SK_IVariable::Boolean, &__FAR_ShaftSums));
    SK_GetCommandProcessor ()->AddVariable ("FAR.SkyShaftLog",   SK_CreateVar (SK_IVariable::Int,     &__FAR_SkyShaftLog));
    SK_GetCommandProcessor ()->AddVariable ("FAR.SkyShaftDebug", SK_CreateVar (SK_IVariable::Int,     &__FAR_SkyShaftDebug));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FastPauseMenu", SK_CreateVar (SK_IVariable::Boolean, &__FAR_FastPauseMenu));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FullResAO",     SK_CreateVar (SK_IVariable::Boolean, &__FAR_FullResAO));
    SK_GetCommandProcessor ()->AddVariable ("FAR.DisableVignette", SK_CreateVar (SK_IVariable::Boolean, &__FAR_DisableVignette));
    SK_GetCommandProcessor ()->AddVariable ("FAR.AODepthMips",   SK_CreateVar (SK_IVariable::Boolean, &__FAR_AODepthMips));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FastSkinBlur",  SK_CreateVar (SK_IVariable::Boolean, &__FAR_FastSkinBlur));
    SK_GetCommandProcessor ()->AddVariable ("FAR.SkinBlurLog",   SK_CreateVar (SK_IVariable::Int,     &__FAR_SkinBlurLog));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ReuseBuffers",  SK_CreateVar (SK_IVariable::Boolean, &__FAR_ReuseBuffers));
    SK_GetCommandProcessor ()->AddVariable ("FAR.BufferReuseMB", SK_CreateVar (SK_IVariable::Int,     &__FAR_BufferReuseMB));
    SK_GetCommandProcessor ()->AddVariable ("FAR.SpreadAreaLoading", SK_CreateVar (SK_IVariable::Boolean, &__FAR_SpreadAreaLoading));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FastAreaSort",      SK_CreateVar (SK_IVariable::Boolean, &__FAR_FastAreaSort));
    SK_GetCommandProcessor ()->AddVariable ("FAR.DetailedAreas",     SK_CreateVar (SK_IVariable::Boolean, &__FAR_DetailedAreas));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FastRays",          SK_CreateVar (SK_IVariable::Boolean, &__FAR_FastRays));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FastScripts",       SK_CreateVar (SK_IVariable::Boolean, &__FAR_FastScripts));
    SK_GetCommandProcessor ()->AddVariable ("FAR.SmallJobs",         SK_CreateVar (SK_IVariable::Boolean, &__FAR_SmallJobs));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FastSunShadows",    SK_CreateVar (SK_IVariable::Boolean, &__FAR_FastSunShadows));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FixNotices",        SK_CreateVar (SK_IVariable::Boolean, &__FAR_FixNotices));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FixHangarLifts",    SK_CreateVar (SK_IVariable::Boolean, &__FAR_FixHangarLifts));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FixCommandLift",    SK_CreateVar (SK_IVariable::Boolean, &__FAR_FixCommandLift));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FixLockOn",         SK_CreateVar (SK_IVariable::Boolean, &__FAR_FixLockOn));
    SK_GetCommandProcessor ()->AddVariable ("FAR.HDRUIBrightness",   SK_CreateVar (SK_IVariable::Int,     &__FAR_HDRUIBrightness));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ButtonIcons",       SK_CreateVar (SK_IVariable::Int,     &__FAR_ButtonIcons));
    SK_GetCommandProcessor ()->AddVariable ("FAR.SubtitleBackground", SK_CreateVar (SK_IVariable::Int,    &__FAR_SubtitleBackground));
    SK_GetCommandProcessor ()->AddVariable ("FAR.SubtitleBackgroundDialogue",
                                                                     SK_CreateVar (SK_IVariable::Boolean, &__FAR_SubtitleBackgroundDialogue));
    SK_GetCommandProcessor ()->AddVariable ("FAR.SubtitlesOnTime",    SK_CreateVar (SK_IVariable::Boolean, &__FAR_SubtitlesOnTime));
    SK_GetCommandProcessor ()->AddVariable ("FAR.PodSpeaker",        SK_CreateVar (SK_IVariable::Boolean, &__FAR_PodSpeaker));
    SK_GetCommandProcessor ()->AddVariable ("FAR.PodSpeakerVolume",  SK_CreateVar (SK_IVariable::Int,     &__FAR_PodSpeakerVolume));
    SK_GetCommandProcessor ()->AddVariable ("FAR.PodSpeakerBoth",    SK_CreateVar (SK_IVariable::Boolean, &__FAR_PodSpeakerBoth));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FarEnemyRate",      SK_CreateVar (SK_IVariable::Int,     &__FAR_FarEnemyRate));
    SK_GetCommandProcessor ()->AddVariable ("FAR.SteamInBackground", SK_CreateVar (SK_IVariable::Boolean, &__FAR_SteamInBackground));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ReserveLessMemory", SK_CreateVar (SK_IVariable::Boolean, &__FAR_ReserveLessMemory));
    SK_GetCommandProcessor ()->AddVariable ("FAR.TitleBackground",   SK_CreateVar (SK_IVariable::Int,     &__FAR_TitleBackground));
    SK_GetCommandProcessor ()->AddVariable ("FAR.SmallerUploads", SK_CreateVar (SK_IVariable::Boolean, &__FAR_SmallerUploads));
    SK_GetCommandProcessor ()->AddVariable ("FAR.SkipRepeatUploads", SK_CreateVar (SK_IVariable::Boolean, &__FAR_SkipRepeatUploads));
    SK_GetCommandProcessor ()->AddVariable ("FAR.KeepWorkersAwake", SK_CreateVar (SK_IVariable::Boolean, &__FAR_KeepWorkersAwake));
    SK_GetCommandProcessor ()->AddVariable ("FAR.PerfOverlay",      SK_CreateVar (SK_IVariable::Boolean, &__FAR_PerfOverlay));
    SK_GetCommandProcessor ()->AddVariable ("FAR.EventTimeline",    SK_CreateVar (SK_IVariable::Boolean, &__FAR_EventTimeline));
    SK_GetCommandProcessor ()->AddVariable ("FAR.SpotShaftGuard", SK_CreateVar (SK_IVariable::Boolean, &__FAR_SpotShaftGuard));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ShadowCascades", SK_CreateVar (SK_IVariable::Int, &__FAR_ShadowCascades));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ShadowSteady",   SK_CreateVar (SK_IVariable::Boolean, &__FAR_ShadowSteady));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ShadowSharpDistance", SK_CreateVar (SK_IVariable::Int, &__FAR_ShadowSharpDistance));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ShadowNearDistance", SK_CreateVar (SK_IVariable::Int, &__FAR_ShadowNearDistance));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ShadowAuto",     SK_CreateVar (SK_IVariable::Boolean, &__FAR_ShadowAuto));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ShadowTight",    SK_CreateVar (SK_IVariable::Boolean, &__FAR_ShadowTight));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ShadowBiasScale", SK_CreateVar (SK_IVariable::Float, &__FAR_ShadowBiasScale));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ShadowCascadeOverlay", SK_CreateVar (SK_IVariable::Boolean, &__FAR_ShadowCascadeOverlay));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ReflectionCubeOverlay", SK_CreateVar (SK_IVariable::Boolean, &__FAR_ReflectionCubeOverlay));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ReflectionCubeSolo",    SK_CreateVar (SK_IVariable::Int,     &__FAR_ReflectionCubeSolo));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ReflectionCubeView",    SK_CreateVar (SK_IVariable::Int,     &__FAR_ReflectionCubeView));
    SK_GetCommandProcessor ()->AddVariable ("FAR.ReflectionCubeSlots",   SK_CreateVar (SK_IVariable::Int,     &__FAR_ReflectionCubeSlots));
    SK_GetCommandProcessor ()->AddVariable ("FAR.FastReflectionCubes",   SK_CreateVar (SK_IVariable::Boolean, &__FAR_FastReflectionCubes));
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

    if (! SK_PlugIn_HasServices ())
    {
      ImGui::TextDisabled ("Some of FAR's features need a newer version of Special K.");

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("With this version of Special K, FAR does not have:\n\n"
                           "- Shift, Ctrl or Alt alone, and mouse buttons, as new key bindings (ones made earlier "
                           "with a mouse button do nothing)\n"
                           "- The game following displays that are connected, and HDR turned on or off, while it runs\n"
                           "- Keep the Cursor in the Window While Aiming\n"
                           "- PlayStation button icons by the controller, and the Pod on the controller's speaker\n\n"
                           "The settings stay as they are, and all of it is back with an update of Special K.");
    }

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
        SK_FAR_SetTooltip ("For Debug Purposes ONLY, please leave enabled ;)");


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
          SK_FAR_BeginTooltip ();
          ImGui::Text        ("Improve Bloom Quality");
          ImGui::Separator   ();
          ImGui::BulletText  ("Performance Cost is Negligible");
          ImGui::BulletText  ("Changing this setting requires a full application restart");
          SK_FAR_EndTooltip ();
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
          SK_FAR_SetTooltip ("For Debug Purposes ONLY, please leave enabled ;)");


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
            SK_FAR_BeginTooltip ();
            ImGui::Text        ("Improve AO Quality");
            ImGui::Separator   ();
            ImGui::BulletText  ("Performance Cost is Negligible");
            ImGui::BulletText  ("Changing this setting requires a full application restart");
            SK_FAR_EndTooltip ();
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

      changed |= SK_FAR_Shadows_DrawSettings ();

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
            SK_FAR_SetTooltip ("Computes ambient occlusion at full resolution instead of half, "
                               "which reduces shimmering on fine detail, for about the GPU time "
                               "of the game's own (0.3 ms at 3840x2160 on an RTX 4090).");

          if (ImGui::Checkbox ("Fix Bloom Flicker", &__FAR_BloomFix))
          {
            changed = true;

            far_bloom_fix->store (__FAR_BloomFix);
          }

          if (ImGui::IsItemHovered ())
            SK_FAR_SetTooltip ("One level of the game's bloom is still sized for 1600x900, which makes the "
                               "glow of small lights flicker as they move, more so at high resolutions. "
                               "Draws that level at the size the rest of the bloom expects.");

          if (ImGui::Checkbox ("Smooth Bloom", &__FAR_BloomSmooth))
          {
            changed = true;

            far_bloom_smooth->store (__FAR_BloomSmooth);
          }

          if (ImGui::IsItemHovered ())
            SK_FAR_SetTooltip ("The game's bloom is an eighth of the resolution and stretched onto the screen, "
                               "which gives the glow around lights square, blocky edges at high resolutions. "
                               "Upscales it with a smooth filter instead, at a small GPU cost.");

          if (ImGui::Checkbox ("Disable Vignette", &__FAR_DisableVignette))
          {
            changed = true;

            far_vignette_disable->store (__FAR_DisableVignette);
          }

          if (ImGui::IsItemHovered ())
            SK_FAR_SetTooltip ("The game darkens the edges and corners of the screen, in the world and over "
                               "menus and hacking. Leaves that out.\n\n"
                               "Over menus and hacking it is a picture drawn across the screen, so leaving it "
                               "out also saves a little GPU time there (about 0.05 ms per frame at 3840x2160 "
                               "on an RTX 4090). In the world it makes no difference to performance.");

          int shaft_steps = (__FAR_ShaftSteps >= 8) ? 3 : (__FAR_ShaftSteps >= 4) ? 2 :
                            (__FAR_ShaftSteps >= 2) ? 1 : 0;

          // (The INI and the console keep the names these two had first, after the sun shafts)
          if ( ImGui::Combo ( "Volumetric Lighting Quality", &shaft_steps, "Game Default\0"
                                                                           "2x Steps\0"
                                                                           "4x Steps\0"
                                                                           "8x Steps\0\0", 4 ) )
          {
            changed = true;

            __FAR_ShaftSteps = 1 << shaft_steps;

            far_shaft_steps->store (__FAR_ShaftSteps);
          }

          if (ImGui::IsItemHovered ())
            SK_FAR_SetTooltip ("The sunlight scattered in the air: the haze of sunlit scenes and the sun shafts "
                               "(god rays) in it, so it costs GPU time even where no shafts can be seen.\n\n"
                               "The game ray marches it in only 4 to 12 steps per shadow cascade, which makes "
                               "the shafts blocky. More steps give smoother, more detailed shafts at some GPU "
                               "cost; the brightness stays the same.");

          if (ImGui::Checkbox ("Steady Volumetric Lighting", &__FAR_ShaftSteady))
          {
            changed = true;

            far_shaft_steady->store (__FAR_ShaftSteady);
          }

          if (ImGui::IsItemHovered ())
            SK_FAR_SetTooltip ("The game's sun shafts (god rays) test a coarse copy of the sun's shadows, all "
                               "or nothing at each step (in the distance a texel every 2 m or so), and switch "
                               "to a far coarser cascade at a set distance: their edges flicker, and that line "
                               "sweeps along them as the camera moves. Tests the shadows themselves, blends "
                               "neighbouring texels and fades from one cascade into the next (with Sharpest "
                               "Sun Shadow Cascades, the finest one at each point, as the shadows do), so the "
                               "shafts move smoothly and light through foliage is less blocked.\n\n"
                               "Costs up to about 1.5 ms per frame at 3840x2160 with 8x Volumetric Lighting "
                               "Quality, where the sky fills the view (each 2x2 pixels share one march, except "
                               "across edges); less with fewer steps.");
        }

        // Left out while FAR's tiled pass picks the cubes: Ultra costs about what Off does there
        if (SK_FAR_ReflectionCubes_Tiled ())
        {
          ImGui::TextDisabled ("Global Illumination Quality: Ultra (Faster Reflection Cubes)");

          if (ImGui::IsItemHovered ())
            SK_FAR_SetTooltip ("Faster Reflection Cubes tests per tile only the light volumes that can still be "
                               "picked there, so the game's full quality costs about what Off did. A lower "
                               "quality or a Minimum Light Extent would only drop reflection cubes (at Off, a "
                               "reddish cast), so both are left out while it is on. Your settings are kept and "
                               "apply again with it off.");
        }

        else
        {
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
            SK_FAR_BeginTooltip ();
            ImGui::Text         ("Global Illumination Simulates Indirect Light Bouncing");
            ImGui::Separator    ();
            ImGui::BulletText   ("Lower quality for better performance, but less realistic lighting in shadows.");
            ImGui::BulletText   ("Please direct thanks for this feature to DrDaxxy ;)");
            SK_FAR_EndTooltip ();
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
              SK_FAR_BeginTooltip ();
              ImGui::Text         ("Fine-tune Light Culling");
              ImGui::Separator    ();
              ImGui::BulletText   ("Higher values are faster, but will produce visible artifacts.");
              ImGui::BulletText   ("Use Park Ruins: Attraction Sq. as a reference when adjusting this.");
              SK_FAR_EndTooltip ();
            }
          }
        }

        ImGui::TreePop ();
      }

      changed |= SK_FAR_LOD_DrawSettings ();

      // Fix Water Refraction Speckles, Fix MSAA Edge Artifacts and Smooth Menu Grid: on by default,
      //   set in FAR.ini only ([FAR.Lighting] FixWaterRefraction, [FAR.AntiAliasing] PerSampleShadows,
      //     [FAR.UI] SmoothGrid)

      ImGui::TreePop ();
    }

    changed |= SK_FAR_HDR_DrawSettings ();
    changed |= SK_FAR_Difficulty_DrawSettings ();
    changed |= SK_FAR_Subtitles_DrawSettings ();
    changed |= SK_FAR_PodSpeaker_DrawSettings ();
    changed |= SK_FAR_ButtonIcons_DrawSettings ();

    // FAR's movie folder, H.264 decoding and RTX Video (movies.cpp)
    extern bool SK_FAR_Movies_DrawSettings (void);

    changed |= SK_FAR_Movies_DrawSettings ();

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

    changed |= SK_FAR_Startup_DrawSettings ();

    if (advanced)
      changed |= SK_FAR_DebugTools_ControlPanel ();

    // (The ReShade section that was here moved out with FAR: ReShade is set up in
    //   Special K's own plug-in list, Control Panel > Plug-Ins.)

    ImGui::TreePop       ( );
    ImGui::PopStyleColor (3);
  }

  if (changed)
  {
    far_prefs->write (far_prefs_file);

    // The world behind the pause menu may look different now
    SK_FAR_MenuWorld_Invalidate ();
  }

  ImGui::PopID ();

  return true;
}

// The Frame Rate section, under Debug Tools (debug_tools.cpp); true if a setting changed
bool
SK_FAR_FrameRate_DrawSettings (void)
{
  if (! game_state.patchable)
    return false;

  bool changed = false;

  if (SK_FAR_SubHeader ("Frame Rate"))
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
      SK_FAR_BeginTooltip ();
      ImGui::Text          ("Can be toggled with "); ImGui::SameLine ();
      ImGui::TextColored   (ImVec4 (1.0f, 0.8f, 0.1f, 1.0f), "Ctrl + Shift + .");
      ImGui::Separator     ();
      ImGui::TreePush      ("");

      if (game_state.is2017 ())
      {
        ImGui::TextColored (ImVec4 (0.9f, 0.9f, 0.9f, 1.0f), "Two things to consider when enabling this");
        ImGui::TreePush    ("");
        ImGui::Bullet      ();
        ImGui::TextUnformatted ("The game has no refresh rate setting, edit dxgi.ini to establish fullscreen refresh rate.");
        ImGui::BulletText  ("The mod is pre-configured with a 59.94 FPS framerate limit, adjust accordingly.");
        ImGui::TreePop     ();
      }

      else
      {
        if (SK_FAR_Input_MenuRepeatFixed ())
          ImGui::BulletText ("Menus run uncapped too, unless Failsafe: Cap Menus to 60 FPS is checked");
        else
        {
          ImGui::Bullet          ();
          ImGui::TextUnformatted ("Menus stay capped to 60 FPS: their key repeat counts frames (see Gameplay Tweaks > "
                                  "Menu Key Repeat Independent of Frame Rate)");
        }
      }

      ImGui::TreePop       ();
      SK_FAR_EndTooltip ();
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
        SK_FAR_SetTooltip ("Disables framerate limits during load screens to speed things the hell up.");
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
        SK_FAR_SetTooltip ( "Loading screens play their whole animation however soon the load is done; "
                            "its text types one character every few frames.  This plays it faster while "
                            "loading, so loads are quick without lifting the framerate limit." );
      }
    }

    // The frozen world behind the pause menu (game.cpp)
    if (! game_state.is2017 ())
    {
      if (ImGui::Checkbox ("Faster Pause Menu", &__FAR_FastPauseMenu))
      {
        changed = true;

        far_fast_pause_menu->store (__FAR_FastPauseMenu);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "Behind the pause menu the game redraws the paused world's lighting and "
                            "post-processing every frame, though every tab but the Map covers it.  This "
                            "draws it once when the menu opens and reuses it while the menu stays open "
                            "(at 3840x2160 about 2.5x the framerate in the Quests tab)." );
      }
    }

    // The reflection cube picker, tiled (reflections.cpp)
    if (! game_state.is2017 ())
    {
      if (ImGui::Checkbox ("Faster Reflection Cubes", &__FAR_FastReflectionCubes))
      {
        changed = true;

        far_fast_reflection_cubes->store (__FAR_FastReflectionCubes);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "Every frame the game picks the reflection cubes for each pixel by testing every "
                            "slot of the level's list (128) at every pixel.  This tests per tile of 32 x 18 "
                            "pixels only the volumes that can still be picked there, for the same result.  "
                            "Global Illumination Quality and Minimum Light Extent are left out while it is on: "
                            "the full quality costs about what Off did, and they would only drop cubes." );
      }
    }

    // The skin blur, around the skin (effects.cpp)
    if (! game_state.is2017 ())
    {
      if (ImGui::Checkbox ("Faster Skin Blur", &__FAR_FastSkinBlur))
      {
        changed = true;

        far_fast_skin_blur->store (__FAR_FastSkinBlur);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "Every frame the game blurs the characters' skin (subsurface scattering) in six "
                            "passes over the whole screen, for the few pixels of skin.  This draws them only "
                            "in the rectangle around the skin that the blur can reach (at 3840x2160 about "
                            "0.15 ms less GPU time).  The skin looks the same, but for faint traces of earlier "
                            "frames that the game leaves in its blur buffers and blurs on." );
      }
    }

    // The sun shadows' casters (shadow_culling.cpp)
    if (SK_FAR_SunShadows_Found ())
    {
      if (ImGui::Checkbox ("Faster Sun Shadows", &__FAR_FastSunShadows))
      {
        changed = true;

        far_fast_sun_shadows->store (__FAR_FastSunShadows);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "The sun's shadows are drawn in four maps, from a small one around the camera to one "
                            "that covers the whole view, and with Shadow Cascades at Sharpest every object is "
                            "drawn into all of them.  This skips an object in the maps it lies outside of, where "
                            "nothing of it would be drawn: the shadows stay exactly the same (in the City Ruins "
                            "half of the 3,400 draws, about 0.25 ms per frame)." );
      }
    }

    // Geometry the game builds again (buffer_reuse.cpp)
    if (! game_state.is2017 ())
    {
      if (ImGui::Checkbox ("Reuse Identical Buffers", &__FAR_ReuseBuffers))
      {
        changed = true;

        far_reuse_buffers->store (__FAR_ReuseBuffers);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "Crossing the edges of the cells the world streams in, the game builds the same "
                            "geometry again (in the Amusement Park 27 MB, 5-7 ms in one frame: a stutter at "
                            "high frame rates).  FAR keeps the large geometry buffers the game creates and "
                            "gives it the kept one when it creates the same bytes again.  Keeps up to 512 MB "
                            "of video memory that the game no longer uses (FAR.BufferReuseMB)." );
      }
    }

    // The area layouts' time a frame (area_loading.cpp)
    if (SK_FAR_AreaLoading_Found ())
    {
      if (ImGui::Checkbox ("Spread Out Area Loading", &__FAR_SpreadAreaLoading))
      {
        changed = true;

        far_spread_area_loading->store (__FAR_SpreadAreaLoading);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "Crossing into a new part of the world, the game builds its layout a slice at a "
                            "time: up to 5 ms of each frame, 30 %% of a frame at 60 FPS but 60 %% at 120 FPS (a "
                            "stutter at each crossing).  Above 60 FPS this shrinks the slices with the frame "
                            "time (2.5 ms at 120 FPS), so each second still gets as much loading as at 60 FPS: "
                            "areas are ready as soon, over more frames.  Loading screens keep the game's slices." );
      }
    }

    // The areas' objects' sorted list (area_loading.cpp)
    if (SK_FAR_AreaSort_Found ())
    {
      if (ImGui::Checkbox ("Faster Area Sorting", &__FAR_FastAreaSort))
      {
        changed = true;

        far_fast_area_sort->store (__FAR_FastAreaSort);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "Crossing into a new part of the world, the game adds each object of its layout to "
                            "one sorted list of all of them, and at every object it passes it counts the "
                            "ancestors of both again (in the Amusement Park 2.5 ms in one frame: a stutter at "
                            "high frame rates).  FAR's copy puts each object in the same place, counting each "
                            "one once, about 13 times as fast." );
      }
    }

    // The game's collision rays (collision_rays.cpp)
    if (SK_FAR_Rays_Found ())
    {
      if (ImGui::Checkbox ("Faster Collision Rays", &__FAR_FastRays))
      {
        changed = true;

        far_fast_rays->store (__FAR_FastRays);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "The game casts rays through the world for its machines and 2B: line of sight, the "
                            "ground underfoot.  It tries every triangle of each mesh part whose box overlaps a box "
                            "drawn around the whole ray, and a long ray at a slant has a box that holds much of an "
                            "area (in the City Ruins, a machine's line-of-sight check took 0.19 ms, 0.08 ms with "
                            "this).  This first "
                            "tests whether the ray itself passes through the part's box, and skips the parts it "
                            "misses: the same parts are hit, at the same places." );
      }
    }

    // The level scripts' functions (script_lookup.cpp)
    if (SK_FAR_Scripts_Found ())
    {
      if (ImGui::Checkbox ("Faster Script Lookups", &__FAR_FastScripts))
      {
        changed = true;

        far_fast_scripts->store (__FAR_FastScripts);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "The game's level scripts (quest areas, enemy spawners, conditions) look for each "
                            "function they ask from the start of a list of 869 of them, every frame.  This "
                            "finds the same function at once in a table (at the Resistance Camp about 0.1 ms "
                            "less of the game's update per frame)." );
      }
    }

    // The entities' jobs with little to do (small_jobs.cpp)
    if (SK_FAR_SmallJobs_Found ())
    {
      if (ImGui::Checkbox ("Small Jobs on One Thread", &__FAR_SmallJobs))
      {
        changed = true;

        far_small_jobs->store (__FAR_SmallJobs);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "The game updates its characters and objects in about 30 steps a frame, and wakes 5 "
                            "worker threads for each, even where there is less to do than waking them takes (about "
                            "8 microseconds).  This measures each step both ways and runs the small ones on the one "
                            "thread that would wait for them (at the Resistance Camp about 0.1 ms less of the "
                            "game's update per frame)." );
      }
    }

    // Enemies far from 2B and the camera, updated less often (entity_rate.cpp)
    if (SK_FAR_EntityRate_Found ())
    {
      // Any other rate (FAR.ini, the console) counts as on
      bool capped = __FAR_FarEnemyRate > 0;

      if (ImGui::Checkbox ("Cap Far Enemy Updates to 30 FPS", &capped))
      {
        changed = true;

        __FAR_FarEnemyRate = capped ? 30 : 0;

        far_enemy_rate->store (__FAR_FarEnemyRate);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "The game updates every machine in the area every frame, however far away (in the "
                            "City Ruins about 60 of them, 30 to 320 m from 2B: most of the update's time).  This "
                            "updates those farther than 100 m from 2B, the NPCs and the camera, and out of view "
                            "unless farther than 150 m, at most 30 times a second.  Each update gets the time "
                            "since the last, as at that frame rate: as much as the game itself ever gives (2 "
                            "frames).\n\n"
                            "Only for ordinary machines that mind their own business.  One that has noticed "
                            "someone, fights or was given an order by a script is updated every frame, and so is "
                            "every machine while a boss is there, a cutscene plays, 2B flies a flight unit, or the "
                            "game takes the controls or the camera away." );
      }
    }

    // The game's questions to Steam each frame (steam_calls.cpp)
    if (SK_FAR_SteamCalls_Found ())
    {
      if (ImGui::Checkbox ("Ask Steam in the Background", &__FAR_SteamInBackground))
      {
        changed = true;

        far_steam_in_background->store (__FAR_SteamInBackground);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "Each frame the game asks the Steam client for the time on Steam's servers (and "
                            "whether you are logged on) and waits for the answer.  Every few seconds the Steam "
                            "client keeps it waiting 3 to 11 ms: a stutter.  FAR asks Steam once, on a thread "
                            "of its own, counts the seconds itself and asks again once an hour; the game gets "
                            "FAR's answers right away." );
      }
    }

    // Buffer uploads that are mostly zeros (uploads.cpp)
    if (SK_FAR_BufferUploads_Installed ())
    {
      if (ImGui::Checkbox ("Smaller Buffer Uploads", &__FAR_SmallerUploads))
      {
        changed = true;

        far_smaller_uploads->store (__FAR_SmallerUploads);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "Every frame the game sends some buffers to the graphics card whole, though "
                            "nearly all of them is zeros (3.2 MB for 12 KB of data at the title screen).  "
                            "This sends only the data and has the graphics card write the zeros itself, "
                            "for the same result (about 0.25 ms less of the GPU's time per frame)." );
      }
    }

    // Buffer uploads of the bytes the buffer already has (repeat_uploads.cpp)
    if (SK_FAR_RepeatUploads_Installed ())
    {
      if (ImGui::Checkbox ("Skip Repeated Uploads", &__FAR_SkipRepeatUploads))
      {
        changed = true;

        far_skip_repeat_uploads->store (__FAR_SkipRepeatUploads);
      }

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_SetTooltip ( "Every frame the game sends each small buffer it marked as changed to the "
                            "graphics card again, though about half of them hold the same bytes as last "
                            "time.  This keeps a copy of what each buffer last got and skips the uploads "
                            "that would send it the same bytes, for the same result (about 0.4 ms less "
                            "of the render thread's time per frame in a quiet scene)." );
      }
    }

    // The game's worker threads spin between jobs instead of sleeping (jobs.cpp)
    if (SK_FAR_Jobs_Found ())
    {
      const bool enough = SK_FAR_Jobs_CpuThreads () >= SK_FAR_Jobs_MinThreads ();

      ImGui::BeginDisabled (! enough);

      bool awake = enough && __FAR_KeepWorkersAwake; // it does nothing with fewer

      if (ImGui::Checkbox ("Keep Worker Threads Awake", &awake))
      {
        changed = true;

        __FAR_KeepWorkersAwake = awake;
        far_keep_workers_awake->store (__FAR_KeepWorkersAwake);
      }

      ImGui::EndDisabled ();

      if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
      {
        SK_FAR_BeginTooltip ();
        ImGui::TextUnformatted ( "About 50 times a frame the game splits work between 5 worker threads, and after "
                                 "each piece the workers go to sleep: waking them again and waiting for them costs "
                                 "about 7 microseconds each time, often more than the work.  This keeps the workers "
                                 "(and the thread waiting for them) awake for up to 50 microseconds after each piece "
                                 "instead, so the next one starts at once.\n\n"
                                 "In a quiet scene at 3840x2160 with no frame rate limit: about 0.3 ms less of the "
                                 "game's update per frame, 7 to 13 % more FPS, for about one more CPU core's worth "
                                 "of time.  It gains nothing while the graphics card or a frame rate limit sets the "
                                 "frame rate, yet still costs CPU time (about half a core at 60 FPS): turn it off to "
                                 "save power then." );

        if (! enough)
        {
          ImGui::Separator ();
          ImGui::Text      ( "Needs %d or more CPU threads for the game; it may run on %d.",
                               SK_FAR_Jobs_MinThreads (), SK_FAR_Jobs_CpuThreads () );
        }

        SK_FAR_EndTooltip ();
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
        SK_FAR_SetTooltip ( "Each time the player's action changes (dodge, fall, landing, attacks...) the game "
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
        SK_FAR_BeginTooltip ();
        ImGui::TextUnformatted ( "Some animations and movement step a fixed amount every frame, so above 60 FPS "
                                 "they run faster.  This scales them by the frame time:" );
        ImGui::Separator       ();
        ImGui::TextUnformatted (SK_FAR_FPSFixes_Summary ().c_str ());
        ImGui::TextUnformatted ("At 60 FPS they are unchanged.");
        SK_FAR_EndTooltip ();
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
        SK_FAR_SetTooltip ( "Menus run uncapped, with held keys repeating at the same speed at any framerate, "
                            "but their animations still play faster above 60 FPS, so scrolling a held list "
                            "is somewhat faster.  This brings back the 60 FPS limit in menus." );
      }
    }
#endif

    ImGui::TreePop ();
  }

  return changed;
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