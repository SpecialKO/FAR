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
// NieR:Automata - lighting and surface fixes (part of the FAR plug-in)
//
//   Ambient occlusion at full resolution, sun shafts with more steps and their shadow
//     minimum, sharper leaf shadows, water refraction without speckles, and a smooth
//       grid over menus and loading screens. Each draws with FAR's own copy of the game's
//         shader, in place of the game's draw.
//

#include <SpecialK/stdafx.h>

#include "game.h"


// The UI grid is a single 54-index draw (9 quads) of a BC1 texture through a
//   point sampler in slot 0. Returns true if it was drawn with a linear sampler.
bool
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

bool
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
bool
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
uint32_t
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
bool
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
bool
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
bool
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
bool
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

