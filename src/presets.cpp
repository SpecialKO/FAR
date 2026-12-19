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
// NieR:Automata - the control panel's presets (part of the FAR plug-in)
//
//   Graphics and Frame Rate presets that set several settings together, and the headers of
//     the sections shown only with Advanced Settings.
//

#include <SpecialK/stdafx.h>

#include "game.h"


// Presets: the Graphics and Frame Rate settings together, and whether the control panel shows
//   each setting (Advanced Settings, for this session only: off whenever the game starts)
static bool far_show_advanced = false;

bool
SK_FAR_ShowAdvancedSettings (void)
{
  return far_show_advanced;
}

// The shadow, lighting and detail settings of each Graphics preset; Default is the game's own.
//   Each preset first sets every Graphics setting to FAR's default (far_graphics_defaults), then
//     these: the fixes no preset lists (Fix Bloom Flicker, Smooth Bloom, Steady Shadows While the
//       Camera Zooms, Steady Volumetric Lighting) come back on, and global illumination back to
//         the game's highest
struct SK_FAR_GraphicsPreset
{
  const char* name;
  int         shadow_scale;   // Sun Shadow Resolution: 1, 2, 4, 8 (x 2048)
  int         shadow_dist;    // Sun Shadow Distance, %
  int         shadow_casters; // Extra Shadow Casters: 0 none, 1 map geometry, 2 all objects
  int         cascades;       // Sun Shadow Cascades: FAR_ShadowCascades_*
  int         finest_dist;    // Finest Sun Shadows Up To, metres (not set with the game's cascades)
  int         sharp_dist;     // Sharp Sun Shadows Up To, metres (not set with the game's cascades;
                              //   with shadow_auto only until the view has been measured)
  bool        shadow_auto;    // Sharp Sun Shadows Up To: As Far as the View Reaches
  bool        shadow_tight;   // Fit Each Cascade's Square to What Is in View (with shadow_auto)
  int         shaft_steps;    // Volumetric Lighting Quality: 1, 2, 4, 8
  int         lod_dist;       // Detail Distance, %
  bool        shadow_sharpen; // Sharper Shadows with Higher Resolution
  bool        shadow_fit;     // Fix Distant Shadows Cut Off at an Angle
  bool        fullres_ao;     // Full-Resolution Ambient Occlusion
  bool        no_culling;     // Disable Manual Culling
  bool        detailed_areas; // Detailed Areas Further Away
};

static constexpr SK_FAR_GraphicsPreset far_graphics_presets [] = {
  //  name         scale dist casters cascades                     finest sharp auto   tight  shafts lod   sharpen fit    AO     culling areas
  { "Default",     1,    100, 0,      FAR_ShadowCascades_Game,     0,     0,    false, false, 1,     100,  false,  false, false, false,  false },
  { "High",        2,    150, 1,      FAR_ShadowCascades_Sharpest, 10,    30,   true,  true,  2,     150,  true,   true,  true,  false,  false },
  { "Very High",   4,    200, 1,      FAR_ShadowCascades_Sharpest, 10,    30,   true,  true,  4,     200,  true,   true,  true,  false,  true },
  { "Ultra",       4,    300, 1,      FAR_ShadowCascades_Sharpest, 10,    30,   true,  true,  8,     300,  true,   true,  true,  false,  true }
};

// A preset's Sun Shadow Cascades, By Distance where the game's code has no Sharpest
static int
SK_FAR_GetPresetCascades (const SK_FAR_GraphicsPreset& p)
{
  if (p.cascades == FAR_ShadowCascades_Sharpest && game_state.pShadowCascadeCasters == nullptr)
    return FAR_ShadowCascades_Distance;

  return p.cascades;
}

// The preset the settings match, or -1 (Custom); settings this game version lacks are not compared
static int
SK_FAR_GetGraphicsPreset (void)
{
  for ( int i = 0 ; i < static_cast <int> (std::size (far_graphics_presets)) ; ++i )
  {
    const auto& p = far_graphics_presets [i];
    const auto& d = far_graphics_defaults;

    if ( __FAR_ShadowScale != p.shadow_scale || __FAR_ShaftSteps != p.shaft_steps ||
         __FAR_FullResAO   != p.fullres_ao )
      continue;

    // Only FAR's defaults set these (every preset does, first)
    if ( __FAR_BloomFix    != d.bloom_fix    || __FAR_BloomSmooth != d.bloom_smooth ||
         __FAR_ShaftSteady != d.shaft_steady )
      continue;

    if (game_state.pShadowSizeCall != nullptr && __FAR_ShadowSteady != d.shadow_steady)
      continue;

    // Not compared while FAR's tiled pass leaves them out
    if ( (! SK_FAR_ReflectionCubes_Tiled ()) && ( __FAR_GlobalIllumWorkGroupSize != d.gi_workgroups ||
                                                  __FAR_MINIMUM_EXT              != d.gi_min_extent ) )
      continue;

    // No effect at the game's resolution
    if (p.shadow_scale > 1 && __FAR_ShadowSharpen != p.shadow_sharpen)
      continue;

    const int cascades = SK_FAR_GetPresetCascades (p);

    if (SK_FAR_ShadowCascadesUsed () != cascades)
      continue;

    // The distances: not with the game's cascades.  Fitted to the view, Sharp Sun Shadows Up To
    //   only stands in until the view has been measured: not compared then
    if ( cascades != FAR_ShadowCascades_Game && game_state.pShadowFarCopy != nullptr &&
         ( __FAR_ShadowNearDistance != p.finest_dist || __FAR_ShadowAuto != p.shadow_auto ||
           ((! p.shadow_auto) && __FAR_ShadowSharpDistance != p.sharp_dist)               ||
           (p.shadow_auto && game_state.pShadowSizeCall != nullptr && __FAR_ShadowTight != p.shadow_tight) ) )
      continue;

    if (game_state.pShadowFitDiag   != nullptr && __FAR_ShadowFit            != p.shadow_fit)     continue;
    if (game_state.pShadowFarSplit  != nullptr && __FAR_ShadowDistance       != p.shadow_dist)    continue;
    if (game_state.pShadowNoCast    != nullptr && __FAR_ShadowCasters        != p.shadow_casters) continue;
    if (game_state.pLODDistance     != nullptr && __FAR_LODDistance          != p.lod_dist)       continue;
    if (SK_FAR_Culling_Installed ()               && __FAR_DisableManualCulling != p.no_culling)     continue;
    if (SK_FAR_DetailedAreas_Found ()             && __FAR_DetailedAreas        != p.detailed_areas) continue;

    return i;
  }

  return -1;
}

// Every Graphics setting to FAR's default (what FAR.ini starts with)
static void
SK_FAR_SetGraphicsDefaults (void)
{
  const auto& d = far_graphics_defaults;

  __FAR_FullResAO           = d.fullres_ao;      far_ao_fullres->store      (__FAR_FullResAO);
  __FAR_ShadowScale         = d.shadow_scale;    far_shadow_scale->store    (__FAR_ShadowScale);
  __FAR_ShadowSharpen       = d.shadow_sharpen;  far_shadow_sharpen->store  (__FAR_ShadowSharpen);
  __FAR_ShadowFit           = d.shadow_fit;      far_shadow_fit->store      (__FAR_ShadowFit);
  __FAR_ShadowSteady        = d.shadow_steady;   far_shadow_steady->store   (__FAR_ShadowSteady);
  __FAR_ShadowCascades      = d.shadow_cascades; far_shadow_cascades->store (__FAR_ShadowCascades);
  __FAR_ShadowDistance      = d.shadow_dist;     far_shadow_dist->store     (__FAR_ShadowDistance);
  __FAR_ShadowNearDistance  = d.finest_dist;     far_shadow_near->store     (__FAR_ShadowNearDistance);
  __FAR_ShadowSharpDistance = d.sharp_dist;      far_shadow_sharp->store    (__FAR_ShadowSharpDistance);
  __FAR_ShadowAuto          = d.shadow_auto;     far_shadow_auto->store     (__FAR_ShadowAuto);
  __FAR_ShadowTight         = d.shadow_tight;    far_shadow_tight->store    (__FAR_ShadowTight);
  __FAR_ShadowCasters       = d.shadow_casters;  far_shadow_casters->store  (__FAR_ShadowCasters);
  __FAR_LODDistance         = d.lod_dist;        far_lod_dist->store        (__FAR_LODDistance);
  __FAR_DisableManualCulling = d.no_culling;     far_manual_culling->store  (__FAR_DisableManualCulling);
  __FAR_DetailedAreas       = d.detailed_areas;  far_detailed_areas->store  (__FAR_DetailedAreas);
  __FAR_BloomFix            = d.bloom_fix;       far_bloom_fix->store       (__FAR_BloomFix);
  __FAR_BloomSmooth         = d.bloom_smooth;    far_bloom_smooth->store    (__FAR_BloomSmooth);
  __FAR_ShaftSteps          = d.shaft_steps;     far_shaft_steps->store     (__FAR_ShaftSteps);
  __FAR_ShaftSteady         = d.shaft_steady;    far_shaft_steady->store    (__FAR_ShaftSteady);

  __FAR_GlobalIllumWorkGroupSize = d.gi_workgroups; far_gi_workgroups->store       (__FAR_GlobalIllumWorkGroupSize);
  __FAR_MINIMUM_EXT              = d.gi_min_extent; far_gi_min_light_extent->store (__FAR_MINIMUM_EXT);
}

// FAR's defaults first, then the preset's own values
static void
SK_FAR_SetGraphicsPreset (int preset)
{
  const auto& p = far_graphics_presets [preset];

  const bool culling_was = __FAR_DisableManualCulling;

  SK_FAR_SetGraphicsDefaults ();

  __FAR_ShadowScale    = p.shadow_scale;   far_shadow_scale->store   (__FAR_ShadowScale);
  __FAR_ShadowSharpen  = p.shadow_sharpen; far_shadow_sharpen->store (__FAR_ShadowSharpen);
  __FAR_ShadowFit      = p.shadow_fit;     far_shadow_fit->store     (__FAR_ShadowFit);
  __FAR_ShadowDistance = p.shadow_dist;    far_shadow_dist->store    (__FAR_ShadowDistance);
  __FAR_ShadowCasters  = p.shadow_casters; far_shadow_casters->store (__FAR_ShadowCasters);

  __FAR_ShadowCascades = SK_FAR_GetPresetCascades (p);
  far_shadow_cascades->store (__FAR_ShadowCascades);

  // With the game's cascades the distances do nothing: left at FAR's defaults
  if (__FAR_ShadowCascades != FAR_ShadowCascades_Game)
  {
    __FAR_ShadowNearDistance  = p.finest_dist; far_shadow_near->store  (__FAR_ShadowNearDistance);
    __FAR_ShadowSharpDistance = p.sharp_dist;  far_shadow_sharp->store (__FAR_ShadowSharpDistance);
    __FAR_ShadowAuto          = p.shadow_auto; far_shadow_auto->store  (__FAR_ShadowAuto);

    if (p.shadow_auto)
    {
      __FAR_ShadowTight = p.shadow_tight;      far_shadow_tight->store (__FAR_ShadowTight);
    }
  }

  __FAR_ShaftSteps     = p.shaft_steps;    far_shaft_steps->store    (__FAR_ShaftSteps);
  __FAR_FullResAO      = p.fullres_ao;     far_ao_fullres->store     (__FAR_FullResAO);
  __FAR_LODDistance    = p.lod_dist;       far_lod_dist->store       (__FAR_LODDistance);
  __FAR_DetailedAreas  = p.detailed_areas; far_detailed_areas->store (__FAR_DetailedAreas);

  // Installed: change the copy's multiplier; otherwise the next frame installs it
  if (__FAR_LODDistanceScale != nullptr)
     *__FAR_LODDistanceScale = static_cast <float> (__FAR_LODDistance) / 100.0f;

  __FAR_DisableManualCulling = p.no_culling;
  far_manual_culling->store (__FAR_DisableManualCulling);

  if (__FAR_DisableManualCulling != culling_was)
    SK_FAR_RecheckCulling ();
}

// Which Frame Rate options this game version has (as the Frame Rate section shows them)
struct SK_FAR_FrameRateOptions
{
  bool fast_screens = game_state.is2021 () && SK_FAR_Input_FastLoadScreensAvailable ();
  bool fast_loads   = (! game_state.is2017 ()) && (! fast_screens); // Fast Load Mode instead
  bool fast_pause   = ! game_state.is2017 ();
  bool fast_cubes   = ! game_state.is2017 ();
  bool fast_skin    = ! game_state.is2017 ();
  bool sun_shadows  = SK_FAR_SunShadows_Found ();
  bool reuse        = ! game_state.is2017 ();
  bool spread       = SK_FAR_AreaLoading_Found ();
  bool area_sort    = SK_FAR_AreaSort_Found ();
  bool rays         = SK_FAR_Rays_Found ();
  bool scripts      = SK_FAR_Scripts_Found ();
  bool small_jobs   = SK_FAR_SmallJobs_Found ();
  bool far_rate     = SK_FAR_EntityRate_Found ();
  bool steam        = SK_FAR_SteamCalls_Found ();
  bool uploads      = SK_FAR_BufferUploads_Installed ();
  bool repeats      = SK_FAR_RepeatUploads_Installed ();
  bool workers      = SK_FAR_Jobs_Found ();
  bool timing       = game_state.is2021 ();
  bool rates        = game_state.is2021 () && SK_FAR_FPSFixes_Available ();
  bool cap_menus    = game_state.is2021 () && SK_FAR_Input_MenuRepeatFixed (); // shown while unlocked
};

// 0: 60 FPS, 1: Unlocked, -1: Custom.  Each preset sets every Frame Rate option to FAR's default
//   (far_framerate_defaults) first, then the 60 FPS cap and the fixes that keep the game's timing
//     off (60 FPS) or on (Unlocked); the rest stay at FAR's defaults in both: Faster Loading
//       Screens (it works at 60 FPS too), Ask Steam in the Background, Faster Area Sorting, Faster
//         Collision Rays, Faster Pause Menu, Faster Reflection Cubes, Faster Script Lookups, Faster
//           Skin Blur, Faster Sun Shadows, Keep Worker Threads Awake, Reuse Identical Buffers, Small
//             Jobs on One Thread, Smaller Buffer Uploads, Skip Repeated Uploads, Spread Out Area Loading
//               and Cap Far Enemy Updates to 30 FPS on, Failsafe: Cap Menus to 60 FPS off
static int
SK_FAR_GetFrameRatePreset (void)
{
  const SK_FAR_FrameRateOptions has;
  const auto&                   d = far_framerate_defaults;

  const bool uncap = far_uncap_fps->get_value ();

  // The options at FAR's defaults in both presets (Cap Menus only does something while unlocked)
  const bool rest =
    ((! has.fast_screens) || __FAR_FastScreens         == d.fast_screens)          &&
    ((! has.fast_pause)   || __FAR_FastPauseMenu       == d.fast_pause_menu)       &&
    ((! has.fast_cubes)   || __FAR_FastReflectionCubes == d.fast_reflection_cubes) &&
    ((! has.fast_skin)    || __FAR_FastSkinBlur        == d.fast_skin_blur)        &&
    ((! has.sun_shadows)  || __FAR_FastSunShadows      == d.fast_sun_shadows)      &&
    ((! has.reuse)        || __FAR_ReuseBuffers        == d.reuse_buffers)         &&
    ((! has.spread)       || __FAR_SpreadAreaLoading   == d.spread_area_loading)   &&
    ((! has.area_sort)    || __FAR_FastAreaSort        == d.fast_area_sort)        &&
    ((! has.rays)         || __FAR_FastRays            == d.fast_rays)             &&
    ((! has.scripts)      || __FAR_FastScripts         == d.fast_scripts)          &&
    ((! has.small_jobs)   || __FAR_SmallJobs           == d.small_jobs)            &&
    ((! has.far_rate)     || __FAR_FarEnemyRate        == d.far_enemy_rate)        &&
    ((! has.steam)        || __FAR_SteamInBackground   == d.steam_in_background)   &&
    ((! has.uploads)      || __FAR_SmallerUploads      == d.smaller_uploads)       &&
    ((! has.repeats)      || __FAR_SkipRepeatUploads   == d.skip_repeat_uploads)   &&
    ((! has.workers)      || __FAR_KeepWorkersAwake    == d.keep_workers_awake)    &&
    ((! has.cap_menus)    || (! uncap) || __FAR_CapMenus == d.cap_menus);

  auto all = [&](bool on) {
    return uncap == on && ((! has.fast_loads)   || __FAR_FastLoads   == on)
                       && ((! has.timing)       || __FAR_StateTiming == on)
                       && ((! has.rates)        || __FAR_FixRates    == on);
  };

  return (! rest) ? -1 : all (false) ? 0 : all (true) ? 1 : -1;
}

static void
SK_FAR_SetFrameRatePreset (bool unlocked)
{
  const SK_FAR_FrameRateOptions has;
  const auto&                   d = far_framerate_defaults;

  // FAR's defaults for the options neither preset changes (each set once, with what its checkbox
  //   does; the rest follow below)
  if (has.fast_pause)
  {
    __FAR_FastPauseMenu = d.fast_pause_menu;
    far_fast_pause_menu->store (__FAR_FastPauseMenu);
  }

  if (has.fast_cubes)
  {
    __FAR_FastReflectionCubes = d.fast_reflection_cubes;
    far_fast_reflection_cubes->store (__FAR_FastReflectionCubes);
  }

  if (has.fast_skin)
  {
    __FAR_FastSkinBlur = d.fast_skin_blur;
    far_fast_skin_blur->store (__FAR_FastSkinBlur);
  }

  if (has.sun_shadows)
  {
    __FAR_FastSunShadows = d.fast_sun_shadows;
    far_fast_sun_shadows->store (__FAR_FastSunShadows);
  }

  if (has.reuse)
  {
    __FAR_ReuseBuffers = d.reuse_buffers;
    far_reuse_buffers->store (__FAR_ReuseBuffers);
  }

  if (has.spread)
  {
    __FAR_SpreadAreaLoading = d.spread_area_loading;
    far_spread_area_loading->store (__FAR_SpreadAreaLoading);
  }

  if (has.area_sort)
  {
    __FAR_FastAreaSort = d.fast_area_sort;
    far_fast_area_sort->store (__FAR_FastAreaSort);
  }

  if (has.rays)
  {
    __FAR_FastRays = d.fast_rays;
    far_fast_rays->store (__FAR_FastRays);
  }

  if (has.scripts)
  {
    __FAR_FastScripts = d.fast_scripts;
    far_fast_scripts->store (__FAR_FastScripts);
  }

  if (has.small_jobs)
  {
    __FAR_SmallJobs = d.small_jobs;
    far_small_jobs->store (__FAR_SmallJobs);
  }

  if (has.far_rate)
  {
    __FAR_FarEnemyRate = d.far_enemy_rate;
    far_enemy_rate->store (__FAR_FarEnemyRate);
  }

  if (has.steam)
  {
    __FAR_SteamInBackground = d.steam_in_background;
    far_steam_in_background->store (__FAR_SteamInBackground);
  }

  if (has.uploads)
  {
    __FAR_SmallerUploads = d.smaller_uploads;
    far_smaller_uploads->store (__FAR_SmallerUploads);
  }

  if (has.repeats)
  {
    __FAR_SkipRepeatUploads = d.skip_repeat_uploads;
    far_skip_repeat_uploads->store (__FAR_SkipRepeatUploads);
  }

  if (has.workers)
  {
    __FAR_KeepWorkersAwake = d.keep_workers_awake;
    far_keep_workers_awake->store (__FAR_KeepWorkersAwake);
  }

  if (has.cap_menus)
  {
    __FAR_CapMenus = d.cap_menus;
    far_cap_menus->store (__FAR_CapMenus);
  }

  SK_FAR_SetFramerateCap (unlocked);
  far_uncap_fps->store   (unlocked);

  if (has.fast_loads)
  {
    __FAR_FastLoads = unlocked;
    far_fastload->store (__FAR_FastLoads);
  }

  if (has.fast_screens)
  {
    __FAR_FastScreens = d.fast_screens;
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
    SK_FAR_SetTooltip ("%s", tooltip);

  for ( int i = 0 ; i < count ; ++i )
  {
    ImGui::SameLine (i == 0 ? column : 0.0f);

    if (ImGui::RadioButton (names [i], current == i) && current != i)
      clicked = i;

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("%s", tooltip);
  }

  if (current < 0)
  {
    ImGui::SameLine     ();
    ImGui::TextDisabled ("(Custom)");
  }

  ImGui::PopID ();

  return clicked;
}

bool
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
                           "The shadow, lighting and detail settings together.  Default is the game's own; "
                           "the others raise them step by step.  Advanced Settings shows each of them.\n\n"
                           "Each one first sets every graphics setting back to FAR's default, so fixes turned "
                           "off (Fix Bloom Flicker, Smooth Bloom, Steady Volumetric Lighting...) come back on.\n\n"
                           "Very High and Ultra turn on Detailed Areas Further Away, which needs about 1 GB more "
                           "memory and adds most of its areas with the next loading screen.\n\n"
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
                           "Unlocked: no 60 FPS limit (Special K's limiter sets the frame rate), with every "
                           "fix that keeps the game's speed and timing as at 60 FPS, and faster loading screens.\n\n"
                           "Both first set every frame rate option back to FAR's default: Faster Loading Screens, "
                           "Ask Steam in the Background, Cap Far Enemy Updates to 30 FPS, Faster Area Sorting, "
                           "Faster Collision Rays, Faster Pause Menu, Faster Reflection Cubes, Faster Script "
                           "Lookups, Faster Skin Blur, Faster Sun Shadows, Keep Worker Threads Awake, Reuse "
                           "Identical Buffers, Small Jobs on One Thread, Smaller Buffer Uploads, "
                           "Skip Repeated Uploads and Spread Out Area Loading on, and Failsafe: Cap Menus to 60 FPS off." );

    if (pick >= 0)
    {
      SK_FAR_SetFrameRatePreset (pick == 1);
      changed = true;
    }
  }

  ImGui::Checkbox ("Advanced Settings", &far_show_advanced);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Shows every setting, the graphics and frame rate ones one by one, and the debug tools.\n"
                       "Off again whenever the game starts.");

  ImGui::Spacing ();

  return changed;
}

// FAR's tooltips wrap at about 600 pixels (33 times the height of Special K's font at its usual
//   size), so their texts only break lines between paragraphs and list entries
void
SK_FAR_BeginTooltip (void)
{
  ImGui::BeginTooltip    ();
  ImGui::PushTextWrapPos (ImGui::GetFontSize () * 33.0f);
}

void
SK_FAR_EndTooltip (void)
{
  ImGui::PopTextWrapPos ();
  ImGui::EndTooltip     ();
}

void
SK_FAR_SetTooltip (const char* fmt, ...)
{
  SK_FAR_BeginTooltip ();

  va_list   args;
  va_start (args, fmt);
  ImGui::TextV (fmt, args);
  va_end   (args);

  SK_FAR_EndTooltip ();
}

// A header inside one of FAR's sections (Graphics > Shadows, Debug Tools > Frame Rate): slate blue, not
//   the sections' red
bool
SK_FAR_SubHeader (const char* label, ImGuiTreeNodeFlags flags)
{
  ImGui::PushStyleColor (ImGuiCol_Header,        ImVec4 (0.35f, 0.40f, 0.55f, 0.45f));
  ImGui::PushStyleColor (ImGuiCol_HeaderHovered, ImVec4 (0.40f, 0.46f, 0.63f, 0.80f));
  ImGui::PushStyleColor (ImGuiCol_HeaderActive,  ImVec4 (0.46f, 0.53f, 0.71f, 0.80f));

  const bool open =
    ImGui::CollapsingHeader (label, flags);

  ImGui::PopStyleColor (3);

  return open;
}

// A section shown only with Advanced Settings (Graphics, Debug Tools): amber, not the red of the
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

