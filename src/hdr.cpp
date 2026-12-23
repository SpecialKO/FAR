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
// NieR:Automata - HDR output (part of the FAR plug-in)
//
//   In HDR, the 2021+ code tone maps for its own fixed peak brightness. FAR replaces its tone
//     map and HDR10 encode with versions for the display's peak (or a set one), and has the
//       HDR settings in the control panel.
//

#include <SpecialK/stdafx.h>

#include "game.h"


// HDR (2021+ code). The game's tone mapper (pixel shader 26363039) writes two images: an SDR one,
//   and one for HDR output. Both are colour graded through lookup tables that clamp to 0-1; for
//     bright pixels the HDR one only adds 20% of the scene's raw brightness on top. Its HDR10
//       output (compute shader c539f3f2) then puts 1.0 at 200 nits, and squeezes 1-50 into
//         200 nits to the in-game peak, so highlights hardly rise above 200-300 nits. With the
//           game's sharpening on, the output is 0c87de8f instead: the same, but linear (1.0 =
//             10000 nits, no PQ), for the sharpening (25f3360d, AMD's CAS) to encode after it.
//
//  FAR replaces them while the game outputs HDR. Its tone mapper is the game's, but where the
//    curve's input is above 1.0 it scales the graded colour by how much brighter a curve that
//      keeps rising toward the peak is (the same below, with no kink at 1.0). Its output maps
//        linearly, 1.0 = 200 nits as in the game, up to the peak (__FAR_HDRPeak): as HDR10, or
//          linear for the sharpening as the game's.
static constexpr uint32_t FAR_HDR_TONEMAP_PS_CRC   = 0x26363039;
static constexpr uint32_t FAR_HDR_ENCODE_CS_CRC [] = { 0xc539f3f2,   // HDR10
                                                       0x0c87de8f }; // Linear, sharpened after
static constexpr float    FAR_HDR_PAPER_WHITE      = 200.0f; // The game's

// The peak brightness to use, in nits; 0 for the game's own output
int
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

D3D11_Dispatch_pfn _D3D11_Dispatch_Original = nullptr;

struct far_hdr_s {
  SK_ComPtr <ID3D11PixelShader>   game_ps, ps;  // The game's, once seen
  SK_ComPtr <ID3D11ComputeShader> game_cs [2], cs [2]; // Outputs as FAR_HDR_ENCODE_CS_CRC
  int                             ps_peak      = -1;   // What ours were built for
  bool                            ps_vignette  = true;
  int                             cs_peak  [2] = { -1, -1 };
  bool                            ps_failed     = false;
  bool                            cs_failed [2] = { };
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
#if VIGNETTE
  const float2 d        = uv - 0.5;
  const float  vignette = pow (saturate ((1.0 - sqrt (dot (d, d))) / g_VignettoParam.x), g_VignettoParam.y);
#else
  const float  vignette = 1.0; // Disable Vignette (effects.cpp)
#endif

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
#if ENCODE_PQ
RWTexture2D <unorm float4> g_Output : register (u0); // HDR10
#else
RWTexture2D <float4>       g_Output : register (u0); // Linear, 1.0 = 10000 nits
#endif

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

  float3 o = min (max (r, 0.0) * PAPER_WHITE, PEAK_NITS) / 10000.0;

  // Else the game's sharpening encodes it after (and caps it only at 10000 nits)
#if ENCODE_PQ
  o = PQ (o);
#endif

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

  g_Output [id.xy] = float4 (o, 1.0);
}
)";

static SK_ComPtr <ID3DBlob>
SK_FAR_CompileHDRShader ( const char* hlsl, size_t len, const char* name, const char* target, int peak,
                          bool        pq = true, bool vignette = true )
{
  char peak_nits [16] = { }, paper_white [16] = { };
  snprintf (peak_nits,   sizeof (peak_nits),   "%d.0", peak);
  snprintf (paper_white, sizeof (paper_white), "%.1f", FAR_HDR_PAPER_WHITE);

  const D3D_SHADER_MACRO defines [5] = { { "PEAK_NITS",   peak_nits   },
                                         { "PAPER_WHITE", paper_white },
                                         { "ENCODE_PQ",   pq       ? "1" : "0" },
                                         { "VIGNETTE",    vignette ? "1" : "0" }, { nullptr, nullptr } };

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
bool
SK_FAR_DrawHDRToneMap ( ID3D11DeviceContext *pDevCtx,
                        UINT                 VertexCount,
                        UINT                 StartVertexLocation )
{
  auto& state = far_hdr;

  const int peak = SK_FAR_GetHDRPeak ();

  // Only while the game outputs HDR10, which the HDR image is meant for
  if ((peak == 0 && (! SK_FAR_HDRUI_Active ())) || state.encode_frame + 2 < SK_GetFramesDrawn ())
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

  SK_FAR_HDRUI_ToneMap (pDevCtx); // The UI follows (hdr_ui.cpp)

  if (peak == 0 || state.ps_failed)
    return false;

  const bool vignette = (! __FAR_DisableVignette);

  if (state.ps.p == nullptr || state.ps_peak != peak || state.ps_vignette != vignette)
  {
    state.ps.Release ();
    state.ps_peak     = peak;
    state.ps_vignette = vignette;

    SK_ComPtr <ID3D11Device> pDev;
    pDevCtx->GetDevice (&pDev.p);

    auto code =
      SK_FAR_CompileHDRShader (far_hdr_tonemap_hlsl, sizeof (far_hdr_tonemap_hlsl) - 1,
                                 "FAR_HDRToneMap", "ps_5_0", peak, true, vignette);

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
  // The paused world behind the pause menu, kept (game.cpp)
  if (SK_FAR_MenuWorld_Skip (This, 2, ThreadGroupCountX * ThreadGroupCountY * ThreadGroupCountZ))
    return;

  if (SK_FAR_DrawLog_Active ())
    SK_FAR_LogDispatch (This, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ);

  if (SK_FAR_GPUTime_Active ())
    SK_FAR_GPUTime_Draw (This, "Dispatch", ThreadGroupCountX * ThreadGroupCountY * ThreadGroupCountZ);

  if (SK_FAR_HangWatch_Active ())
    SK_FAR_HangWatch_Draw (This, "Dispatch", ThreadGroupCountX * ThreadGroupCountY * ThreadGroupCountZ);

  auto& state = far_hdr;

  SK_ComPtr <ID3D11ComputeShader> pCS;

  if (! game_state.is2017 ())
    This->CSGetShader (&pCS.p, nullptr, nullptr);

  // Which of the game's HDR outputs this is, if one (FAR_HDR_ENCODE_CS_CRC); each is looked
  //   for until seen, as the game's sharpening option picks one or the other as it runs
  int encode = -1;

  if (pCS.p != nullptr)
  {
    for ( int i = 0; i < 2; ++i )
    {
      if (pCS.p == state.game_cs [i].p)
        encode = i;
    }

    if ( encode == -1 && ( state.game_cs [0].p == nullptr ||
                           state.game_cs [1].p == nullptr ) )
    {
      uint32_t crc  = 0;
      UINT     size = sizeof (crc);

      if ( SUCCEEDED (pCS->GetPrivateData (SKID_D3D11KnownShaderCrc32c, &size, &crc)) &&
           size == sizeof (crc) )
      {
        for ( int i = 0; i < 2; ++i )
        {
          if (crc == FAR_HDR_ENCODE_CS_CRC [i] && state.game_cs [i].p == nullptr)
          {
            state.game_cs [i] = pCS;
            encode            = i;
          }
        }
      }
    }
  }

  const int peak = SK_FAR_GetHDRPeak ();

  if (encode != -1)
  {
    state.encode_frame = SK_GetFramesDrawn ();

    auto& cs = state.cs [encode];

    if (peak != 0 && ! state.cs_failed [encode])
    {
      if (cs.p == nullptr || state.cs_peak [encode] != peak)
      {
        cs.Release ();
        state.cs_peak [encode] = peak;

        SK_ComPtr <ID3D11Device> pDev;
        This->GetDevice (&pDev.p);

        auto code =
          SK_FAR_CompileHDRShader (far_hdr_encode_hlsl, sizeof (far_hdr_encode_hlsl) - 1,
                                     encode == 0 ? "FAR_HDREncode" : "FAR_HDRLinear", "cs_5_0", peak,
                                     encode == 0 );

        if ( code.p == nullptr ||
             FAILED (pDev->CreateComputeShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &cs.p)) )
        {
          state.cs_failed [encode] = true;
        }
      }

      if (cs.p != nullptr)
      {
        This->CSSetShader          (cs.p,  nullptr, 0);
        _D3D11_Dispatch_Original   (This, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ);
        This->CSSetShader          (pCS.p, nullptr, 0);

        return;
      }
    }
  }

  // The reflection cube picker: FAR's tiled pass in its place, and the debug views (reflections.cpp)
  if (SK_FAR_ReflectionCubes_Dispatch (This, pCS.p, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ))
    return;

  _D3D11_Dispatch_Original (This, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ);
}


// The game's HDR output was seen (one of its output shaders ran)
bool
SK_FAR_HDR_GameShaderSeen (void)
{
  return far_hdr.game_cs [0].p != nullptr ||
         far_hdr.game_cs [1].p != nullptr;
}

// HDR: the control panel (in the control panel's order; true when a setting changed)
bool
SK_FAR_HDR_DrawSettings (void)
{
  const bool advanced = SK_FAR_ShowAdvancedSettings ();
  bool       changed  = false;

  UNREFERENCED_PARAMETER (advanced);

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

  hdr_seen |= (SK_FAR_HDR_GameShaderSeen () || hdr_hidden);

  const bool hdr_section =
    display_hdr_known ? (display_hdr || SK_FAR_HDR_GameShaderSeen ())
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
      SK_FAR_SetTooltip ("Unchecked, Special K hides the display's HDR support from the game, so it "
                         "shows in SDR and offers no HDR in its options (Special K's \"Disable This "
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
    const bool peak_usable = SK_FAR_HDR_GameShaderSeen ();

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
        SK_FAR_SetTooltip ("The game tone maps and colour grades its HDR output like SDR, so highlights "
                           "end at 200-300 nits (its white is 200), whatever its own peak brightness.\n\n"
                           "FAR keeps everything up to that white as the game has it, and lets brighter "
                           "highlights (sky, sun, lights) rise smoothly up to this; pick about your "
                           "display's peak brightness. Replaces the game's peak brightness setting.\n\n"
                           "Follows the display's peak brightness (Special K's HDR calibration, or "
                           "else what the display reports) until set. Ctrl+Click to type in a value, "
                           "up to 4000 nits.");

      if ((! peak_usable) && ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
        SK_FAR_SetTooltip ("Available once the game shows HDR: High Dynamic Range checked, \"Use HDR\" "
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
          SK_FAR_SetTooltip ("Follow the display's peak brightness, %d nits now: Special K's HDR "
                             "calibration, or else what the display reports.",
                               static_cast <int> (std::lround (SK_GetCurrentRenderBackend ().display_gamut.maxLocalY)));
      }

      // The UI's white (hdr_ui.cpp), up to the peak; the game's own output shows none above its 200 nits
      const int ui_max = std::max (FAR_HDR_UI_GAME, SK_FAR_GetHDRPeak ());

      if (ImGui::SliderInt ( "UI Brightness", &__FAR_HDRUIBrightness, 50, std::min (500, ui_max),
                               __FAR_HDRUIBrightness == FAR_HDR_UI_GAME ? "%d nits (Game Default)"
                                                                        : "%d nits" ))
      {
        // Ctrl+Click can type in any value
        __FAR_HDRUIBrightness = std::clamp (__FAR_HDRUIBrightness, FAR_HDR_UI_MIN, ui_max);
      }

      if (ImGui::IsItemDeactivatedAfterEdit ())
      {
        changed = true;

        far_hdr_ui_brightness->store (__FAR_HDRUIBrightness);
      }

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("How bright the game's menus, HUD and subtitles are: the brightness of their "
                           "white. The game's is 200 nits. The world keeps its brightness. FAR's "
                           "mouse cursor follows it.\n\n"
                           "Goes up to the peak brightness above, so with the game's default peak the "
                           "UI can only be made darker. Ctrl+Click to type in a value.");

      if (__FAR_HDRUIBrightness != FAR_HDR_UI_GAME)
      {
        ImGui::SameLine ();

        if (ImGui::Button ("Use Game's"))
        {
          changed = true;

          __FAR_HDRUIBrightness = FAR_HDR_UI_GAME;

          far_hdr_ui_brightness->store (__FAR_HDRUIBrightness);
        }

        if (ImGui::IsItemHovered ())
          SK_FAR_SetTooltip ("The game's own UI brightness, 200 nits.");
      }

      ImGui::EndDisabled ();
    }

    ImGui::TreePop ();
  }

  return changed;
}
