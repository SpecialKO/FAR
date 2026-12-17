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
//         shader, in place of the game's draw. Also bloom without flickering lights, which
//           draws the game's shaders into a target of FAR's own, and smooth bloom, which
//             upscales it with a cubic filter of FAR's own.
//

#include <SpecialK/stdafx.h>

#include "game.h"
#include "dxbc.h"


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
//  With full-resolution AO on, passes 1-3 run at full size instead, into RGBA8
//    textures of our own, the SAO pass reads the full-size depth instead of
//      Hi-Z (half-size depth there breaks its normal reconstruction), the last
//        blur writes the AO texture directly, and the upscale is skipped. Only
//          the upscale reads A and B, so the game's half-size passes are skipped
//            too, once the full-size ones ran in the frame before (until then a
//              frame whose full-size passes stop half-way still has the game's AO).
//
//  The blur pixel shaders keep the game's half-size cb12: they only use it
//    for their step, and two full-size pixels per step looked best.
//
//  Depth mips: the SAO shader (McGuire's Scalable Ambient Obscurance, 12 taps) reads each tap
//    from a smaller mip the farther it is from the pixel (floor (log2 (distance in pixels)) - 3,
//      at most mip 5), so that the taps of neighbouring pixels share cache lines. The game's
//        depth textures have one mip, so every tap read full-size depth from scattered places:
//          at 3840x2160 the full-size pass took 0.86 ms of the GPU's time, four times the game's
//            half-size one. FAR gives it a copy of the depth with mips 1-5 built by SAO's own
//              rule (each texel takes one of the 2x2 below it, in a rotated grid, not their
//                average, which would be a depth no surface has). FAR.AODepthMips 0 turns it off.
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

  // The full-size depth with mips, for the SAO pass
  static constexpr UINT                depth_mips = 6;
  SK_ComPtr <ID3D11Texture2D>          mip_tex;
  SK_ComPtr <ID3D11ShaderResourceView> mip_srv;                 // all mips
  SK_ComPtr <ID3D11ShaderResourceView> mip_level_srv [depth_mips]; // one mip each
  SK_ComPtr <ID3D11RenderTargetView>   mip_level_rtv [depth_mips];
  D3D11_VIEWPORT                       mip_vp        [depth_mips] = { };

  ULONG64 sao_frame   = 0;  // frames in which each full-size pass ran
  ULONG64 blur1_frame = 0;
  ULONG64 blur2_frame = 0;
  ULONG64 skip_frame  = 0;  // the frame whose half-size passes are skipped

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

  // The full-size depth with mips (without them the SAO pass reads the game's)
  SK_ComPtr <ID3D11Resource> pDepth;
  pFullDepth->GetResource (&pDepth.p);

  D3D11_TEXTURE2D_DESC depth_desc = { };

  if (SK_FAR_GetTex2DDesc (pDepth.p, &depth_desc) && depth_desc.Format == DXGI_FORMAT_R32_FLOAT)
  {
    D3D11_TEXTURE2D_DESC mip_desc = depth_desc;
                         mip_desc.MipLevels      = far_sao_s::depth_mips;
                         mip_desc.ArraySize      = 1;
                         mip_desc.SampleDesc     = { 1, 0 };
                         mip_desc.Usage          = D3D11_USAGE_DEFAULT;
                         mip_desc.BindFlags      = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                         mip_desc.CPUAccessFlags = 0;
                         mip_desc.MiscFlags      = 0;

    bool made =
      SUCCEEDED (pDev->CreateTexture2D          (&mip_desc,            nullptr, &far_sao.mip_tex.p)) &&
      SUCCEEDED (pDev->CreateShaderResourceView (far_sao.mip_tex.p,   nullptr, &far_sao.mip_srv.p));

    for ( UINT i = 0 ; made && i < far_sao_s::depth_mips ; ++i )
    {
      D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = { };
      srv_desc.Format                    = DXGI_FORMAT_R32_FLOAT;
      srv_desc.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
      srv_desc.Texture2D.MostDetailedMip = i;
      srv_desc.Texture2D.MipLevels       = 1;

      D3D11_RENDER_TARGET_VIEW_DESC rtv_desc = { };
      rtv_desc.Format                    = DXGI_FORMAT_R32_FLOAT;
      rtv_desc.ViewDimension             = D3D11_RTV_DIMENSION_TEXTURE2D;
      rtv_desc.Texture2D.MipSlice        = i;

      made =
        SUCCEEDED (pDev->CreateShaderResourceView (far_sao.mip_tex.p, &srv_desc, &far_sao.mip_level_srv [i].p)) &&
        SUCCEEDED (pDev->CreateRenderTargetView   (far_sao.mip_tex.p, &rtv_desc, &far_sao.mip_level_rtv [i].p));

      far_sao.mip_vp [i] = { 0.0f, 0.0f, static_cast <float> (std::max (1U, mip_desc.Width  >> i)),
                                         static_cast <float> (std::max (1U, mip_desc.Height >> i)), 0.0f, 1.0f };
    }

    if (! made)
    {
      SK_LOG0 ( ( L"Full-resolution SAO: could not make the depth mips" ), L"FAR PlugIn" );

      far_sao.mip_tex = nullptr;
      far_sao.mip_srv = nullptr;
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

bool __FAR_AODepthMips = true; // FAR.AODepthMips: the full-size SAO pass reads depth with mips

// Builds mips 1-5 of the full-size depth copy (mip 0: the game's depth), by SAO's rotated grid
static ID3D11PixelShader*
SK_FAR_GetSAODepthMipShader (ID3D11Device* pDev)
{
  static SK_ComPtr <ID3D11PixelShader> ps;
  static bool                          failed = false;

  if (ps.p != nullptr || failed)
    return ps.p;

  failed = true;

  static constexpr char hlsl [] =
    "Texture2D <float> g_Prev : register (t0); // the mip above, as a view of that mip alone  \n"
    "                                                                                        \n"
    "float main (float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target                \n"
    "{                                                                                       \n"
    "  uint w, h;                                                                            \n"
    "  g_Prev.GetDimensions (w, h);                                                          \n"
    "                                                                                        \n"
    "  // One of the 2x2 texels above: (0,0) (1,0) (0,1) (1,1) in turn (McGuire et al. 2012)  \n"
    "  const int2 p  = (int2)pos.xy;                                                         \n"
    "  const int2 at = min (p * 2 + int2 (p.y & 1, p.x & 1), int2 (w, h) - 1);              \n"
    "                                                                                        \n"
    "  return g_Prev.Load (int3 (at, 0));                                                    \n"
    "}                                                                                       \n";

  SK_ComPtr <ID3DBlob> code, errors;

  if (FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_SAODepthMip", nullptr, nullptr,
                                "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)))
  {
    SK_LOG0 ( ( L"Could not compile the SAO depth mip shader: %hs",
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "no compiler" ), L"FAR PlugIn" );
    return nullptr;
  }

  if (FAILED (pDev->CreatePixelShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &ps.p)))
  {
    SK_LOG0 ( ( L"Could not create the SAO depth mip shader" ), L"FAR PlugIn" );
    return nullptr;
  }

  failed = false;

  return ps.p;
}

// Copies the full-size depth into mip 0 and draws mips 1-5 with the game's full-screen quad
//   (bound for the SAO pass). Leaves the targets, viewport and pixel shader resources to the
//     caller, which sets its own next; puts the pixel shader back.
static bool
SK_FAR_BuildSAODepthMips ( ID3D11DeviceContext *pDevCtx,
                           UINT                 VertexCount,
                           UINT                 StartVertexLocation )
{
  if (far_sao.mip_tex.p == nullptr)
    return false;

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  ID3D11PixelShader* pMipPS =
    SK_FAR_GetSAODepthMipShader (pDev.p);

  if (pMipPS == nullptr)
    return false;

  SK_ComPtr <ID3D11Resource> pDepth;
  far_sao.full_depth->GetResource (&pDepth.p);

  if (pDepth.p == nullptr)
    return false;

  SK_ComPtr <ID3D11PixelShader> pGamePS;
  pDevCtx->PSGetShader (&pGamePS.p, nullptr, nullptr);

  pDevCtx->CopySubresourceRegion (far_sao.mip_tex.p, 0, 0, 0, 0, pDepth.p, 0, nullptr);
  pDevCtx->PSSetShader           (pMipPS, nullptr, 0);

  for ( UINT i = 1 ; i < far_sao_s::depth_mips ; ++i )
  {
    ID3D11ShaderResourceView* pNone = nullptr;
    pDevCtx->PSSetShaderResources (0, 1, &pNone); // the mip above was the last target

    pDevCtx->OMSetRenderTargets   (1, &far_sao.mip_level_rtv [i].p, nullptr);
    pDevCtx->PSSetShaderResources (0, 1, &far_sao.mip_level_srv [i - 1].p);
    pDevCtx->RSSetViewports       (1, &far_sao.mip_vp [i]);

    _D3D11_Draw_Original (pDevCtx, VertexCount, StartVertexLocation);
  }

  pDevCtx->PSSetShader (pGamePS.p, nullptr, 0);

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

  // The game's own half-size pass: only its upscale reads it, which the full-size passes skip;
  //   so it runs only while they did not complete in the frame before
  if (pass == SAO && far_sao.blur2_frame + 1 == frame)
    far_sao.skip_frame = frame;

  if (far_sao.skip_frame != frame)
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

  // SAO reads the full-size depth with mips, when they could be made
  if (pass == SAO && __FAR_AODepthMips && SK_FAR_BuildSAODepthMips (pDevCtx, VertexCount, StartVertexLocation))
    pInSRV = far_sao.mip_srv.p;

  switch (pass)
  {
    case SAO:   pOutRTV = far_sao.twin_rtv [0].p; pInSRV = pInSRV != nullptr ? pInSRV : far_sao.full_depth.p;
                                                                                  far_sao.sao_frame   = frame; break;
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
//
//  Steady Sun Shafts: that copy has 512x512 texels per cascade whatever the atlas, so the last
//    one (40 to 600 m) has a texel every 2 m or so, and each step of the ray march takes one
//      texel, all or nothing: as the cascades follow the camera, a shaft's edges jump a texel at
//        a time. And each step reads the cascade its distance from the camera falls in, so where
//          the shafts cross from one cascade into the next (at 40 m into one 15x coarser), that
//            line sweeps along them as the camera moves. FAR's ray march reads the atlas itself
//              (bound for the game's copy, the draw before), takes the four texels around each
//                step, lit or not, weighed by how close the step is to each, and fades each
//                  cascade into the next over the last fifth of its distance (two fifths into the
//                    last). With every caster drawn into every cascade (Sharpest), each step reads
//                      the first cascade whose square holds it instead, fading out at the edge of
//                        the square (from half-way into the last), as the game's shadows on
//                          surfaces do.
//
//  What that costs: every pixel of the full-resolution pass marches its own ray, at Sun Shaft
//    Quality 8x some 250 steps where it sees the sky, and testing the cascades by hand at each
//      step made the steady march about 7x the game's per step (5.7 ms at 3840x2160 looking up
//        in the City Ruins). So the march works out once per pixel where along its ray each
//          cascade's square holds it, and a step tests only the cascades it is in, with the
//            GPU's filtered depth comparison (one instruction for the four texels); and each 2x2
//              quad of pixels shares one march, each pixel taking every 4th step, unless the
//                quad straddles an edge. Same picture (the game blurs the shafts twice after
//                  this), 1.5 ms there.
static constexpr uint32_t FAR_SUN_SHAFT_PS_CRC        = 0x7deed2c5;
static constexpr uint32_t FAR_SUN_SHAFT_SHADOW_PS_CRC = 0x15f4d575;

// How the sun shafts test the shadows (the ray march's variants)
enum {
  FAR_ShaftTest_Game     = 0, // the game's: one texel of its copy at each step
  FAR_ShaftTest_Distance = 1, // steady: the cascade the distance falls in, fading into the next
  FAR_ShaftTest_Square   = 2  // steady: the first cascade whose square holds the step
};

struct far_sun_shafts_s {
  SK_ComPtr <ID3D11PixelShader> ps     [4][3]; // 1x, 2x, 4x, 8x steps; FAR_ShaftTest_*
  bool                          failed [4][3] = { };

  SK_ComPtr <ID3D11SamplerState> cmp;       // Steady Sun Shafts: the shadow test's sampler
  bool                           cmp_failed = false;

  SK_ComPtr <ID3D11PixelShader> min_ps;     // the shadow atlas copy
  bool                          min_failed = false;

  // Steady Sun Shafts: the shadow atlas, as bound for the game's copy (kept for the frame)
  SK_ComPtr <ID3D11ShaderResourceView> atlas_srv;
  ULONG64                              atlas_frame = 0;
  UINT                                 atlas_w     = 0; // as last logged
  UINT                                 atlas_h     = 0;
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
    "  // At most 64x64 texels, whatever the target's size (by 0 a division gives 0xFFFFFFFF) \n"
    "  const uint2 block = clamp (uint2 (w, h) / max ((uint2)g_TargetUvParam.zw, 1), 1, 64); \n"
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

  // Steady Sun Shafts read the atlas itself, bound for this copy (the game's copy is still
  //   drawn, in case anything else reads it)
  if (__FAR_ShaftSteady)
  {
    auto& state = far_sun_shafts;

    state.atlas_srv = nullptr;

    pDevCtx->PSGetShaderResources (6, 1, &state.atlas_srv.p);

    state.atlas_frame = SK_GetFramesDrawn ();

    SK_ComPtr <ID3D11Resource>  pRes;
    SK_ComPtr <ID3D11Texture2D> pTex;

    if (state.atlas_srv.p != nullptr)
      state.atlas_srv->GetResource (&pRes.p);

    if (pRes.p != nullptr && SUCCEEDED (pRes->QueryInterface <ID3D11Texture2D> (&pTex.p)))
    {
      D3D11_TEXTURE2D_DESC desc = { };
      pTex->GetDesc (&desc);

      if (desc.Width != state.atlas_w || desc.Height != state.atlas_h)
      {
        state.atlas_w = desc.Width;
        state.atlas_h = desc.Height;

        D3D11_SHADER_RESOURCE_VIEW_DESC view = { };
        state.atlas_srv->GetDesc (&view);

        SK_LOG0 ( ( L"Sun shafts: reading the shadow atlas, %lux%lu (format %d)",
                      desc.Width, desc.Height, static_cast <int> (view.Format) ), L"FAR PlugIn" );
      }
    }
  }

  return true;
}

static ID3D11PixelShader*
SK_FAR_GetSunShaftShader (ID3D11Device* pDev, int steps, int test)
{
  const int idx = (steps >= 8) ? 3 : (steps >= 4) ? 2 : (steps >= 2) ? 1 : 0;
  const int var = std::clamp (test, (int)FAR_ShaftTest_Game, (int)FAR_ShaftTest_Square);

  auto& state = far_sun_shafts;

  if (state.ps [idx][var].p != nullptr || state.failed [idx][var])
    return state.ps [idx][var].p;

  state.failed [idx][var] = true;

  // TEST 0 is the game's shader, 1 and 2 the steady ones (FAR_ShaftTest_*)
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
    "#if TEST                                                                                    \n"
    "// FAR's comparison sampler (Steady Sun Shafts): 1 where the point is nearer the sun than the\n"
    "//   texel, filtered as a bilinear sample is                                                \n"
    "SamplerComparisonState g_Shadow_Cmp : register (s13);                                       \n"
    "                                                                                            \n"
    "// How much of a point is lit, at q (uv, depth) in cascade k: the four texels around it in  \n"
    "//   its quarter of the atlas, each lit or not, weighed by how close the point is to each   \n"
    "float lit (float3 q, uint k, float2 size)                                                   \n"
    "{                                                                                           \n"
    "  const float2 tile = float2 (k & 1, k >> 1) * 0.5;                                         \n"
    "  const float2 uv   = clamp (q.xy * 0.5, 0.5 / size, 0.5 - 0.5 / size) + tile;              \n"
    "                                                                                            \n"
    "  return g_Shadow_Tex.SampleCmpLevelZero (g_Shadow_Cmp, uv, q.z);                           \n"
    "}                                                                                           \n"
    "#endif                                                                                      \n"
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
    "#if TEST                                                                                    \n"
    "  uint sw, sh;                                                                              \n"
    "  g_Shadow_Tex.GetDimensions (sw, sh);                                                      \n"
    "  const float2 size = float2 (sw, sh);                                                      \n"
    "                                                                                            \n"
    "  // The ray in each cascade's shadow map (uv, depth) at view distance d is o + d * v       \n"
    "  float3 o [4], v [4];                                                                      \n"
    "                                                                                            \n"
    "  [unroll]                                                                                  \n"
    "  for (uint k = 0; k < 4; ++k)                                                              \n"
    "  {                                                                                         \n"
    "    o [k] = shadow_pos (k, ray, 0.0).xyz;                                                   \n"
    "    v [k] = shadow_pos (k, ray, 1.0).xyz - o [k];                                           \n"
    "  }                                                                                         \n"
    "                                                                                            \n"
    "  // Where along the ray each cascade's square holds it (0 < uv < 1 on both axes): from view\n"
    "  //   distance in0 to in1. A step works out only the cascades it is in, not all four       \n"
    "  float in0 [4], in1 [4];                                                                   \n"
    "                                                                                            \n"
    "  [unroll]                                                                                  \n"
    "  for (uint j = 0; j < 4; ++j)                                                              \n"
    "  {                                                                                         \n"
    "    const float2 s  = (abs (v [j].xy) > 1e-20) ? v [j].xy : float2 (1e-20, 1e-20);          \n"
    "    const float2 d0 = -o [j].xy / s;                                                        \n"
    "    const float2 d1 = (1.0 - o [j].xy) / s;                                                 \n"
    "                                                                                            \n"
    "    in0 [j] = max (min (d0.x, d1.x), min (d0.y, d1.y));                                     \n"
    "    in1 [j] = min (max (d0.x, d1.x), max (d0.y, d1.y));                                     \n"
    "  }                                                                                         \n"
    "#endif                                                                                      \n"
    "                                                                                            \n"
    "#if TEST                                                                                    \n"
    "  // Each 2x2 quad of pixels shares one march: each pixel takes every 4th step of it, all with\n"
    "  //   the quad's dither, and the four sums are added up within the quad (ddx/ddy_fine) at the\n"
    "  //     end. A quad whose depths differ by over a tenth straddles an edge: there each pixel\n"
    "  //       marches all of its own steps, as before                                          \n"
    "  const int2   pp   = (int2)pos.xy;                                                         \n"
    "  const float2 sgn  = float2 ((pp.x & 1) ? -1.0 : 1.0, (pp.y & 1) ? -1.0 : 1.0);            \n"
    "  const float  zx   = depth + sgn.x * ddx_fine (depth);                                     \n"
    "  const float  zy   = depth + sgn.y * ddy_fine (depth);                                     \n"
    "  const float  zxy  = zx    + sgn.y * ddy_fine (zx);                                        \n"
    "  const bool   edge = max (max (depth, zx), max (zy, zxy)) >                                \n"
    "                      min (min (depth, zx), min (zy, zxy)) * 1.1;                           \n"
    "  const int2   qp   = pp >> 1;                                                              \n"
    "  const uint   lane   = edge ? 0 : (uint)((pp.x & 1) | ((pp.y & 1) << 1));                  \n"
    "  const uint   stride = edge ? 1 : 4;                                                       \n"
    "  const float  djit   = edge ? jit : dither [((qp.y & 3) << 2) | (qp.x & 3)];               \n"
    "#else                                                                                       \n"
    "  const uint   lane   = 0;                                                                  \n"
    "  const uint   stride = 1;                                                                  \n"
    "  const float  djit   = jit;                                                                \n"
    "#endif                                                                                      \n"
    "                                                                                            \n"
    "  float3 light = 0.0;                                                                       \n"
    "                                                                                            \n"
    "  [loop]                                                                                    \n"
    "  for (uint c = 0; c < count; ++c)                                                          \n"
    "  {                                                                                         \n"
    "    const float  limit = min (depth, Near_Far_Stepnum [c].y) - 0.1;                         \n"
    "    float        sum   = 0.0;                                                               \n"
    "                                                                                            \n"
    "#if TEST                                                                                    \n"
    "    const float  len   = (Near_Far_Stepnum [c].y - Near_Far_Stepnum [c].x)                  \n"
    "                       / (Near_Far_Stepnum [c].z * SHAFT_STEPS);                            \n"
    "    const float  first = Near_Far_Stepnum [c].x + djit * len;                               \n"
    "                                                                                            \n"
    "    // Counted, not marched on d: a cascade that ends where it starts has no steps, and its \n"
    "    //   length is 0 / 0, a NaN. d < limit compiles to an exit on d >= limit, never true   \n"
    "    //     for a NaN, and the GPU stayed in the loop until Windows reset it. None then, and \n"
    "    //       at most 4096, whatever the distances.                                          \n"
    "    const uint   steps = (len > 0.0) ? (uint)min (ceil (max (limit - first, 0.0) / len),    \n"
    "                                                  4096.0) : 0;                              \n"
    "                                                                                            \n"
    "    [loop]                                                                                  \n"
    "    for (uint i = lane; i < steps; i += stride)                                             \n"
    "    {                                                                                       \n"
    "      const float d = first + i * len;                                                      \n"
    "                                                                                            \n"
    "      // Each cascade in turn takes w of what the ones before it left (rest); past every    \n"
    "      //   cascade, the rest is lit, as the game counts it                                  \n"
    "      float shade = 0.0;                                                                    \n"
    "      float rest  = 1.0;                                                                    \n"
    "                                                                                            \n"
    "      [unroll]                                                                              \n"
    "      for (uint k = 0; k < 4; ++k)                                                          \n"
    "      {                                                                                     \n"
    "        // Only the cascades whose square holds the step, while any of it is left           \n"
    "        [branch]                                                                            \n"
    "        if (k < count && rest > 0.0 && d > in0 [k] && d < in1 [k])                          \n"
    "        {                                                                                   \n"
    "          const float3 q    = o [k] + d * v [k];                                            \n"
    "                                                                                            \n"
    "          // Into the last cascade, far coarser (15x at 40 m), it fades over a longer way   \n"
    "          const bool   last = (k + 2 == count);                                             \n"
    "                                                                                            \n"
    "          float w = 1.0;                                                                    \n"
    "                                                                                            \n"
    "          if (k + 1 < count)                                                                \n"
    "          {                                                                                 \n"
    "#if TEST == 2                                                                               \n"
    "            // Out at the edge of its square, over 0.8 to 0.99 of its half-width as the game's\n"
    "            //   mask (Sharpest), or from 0.5 into the last                                 \n"
    "            const float2 a = abs (q.xy - 0.5) * 2.0;                                        \n"
    "                                                                                            \n"
    "            w = saturate ((0.99 - max (a.x, a.y)) / (last ? 0.49 : 0.19));                  \n"
    "#else                                                                                       \n"
    "            // Up to its distance, out over the last fifth of it, or two fifths into the last\n"
    "            w = saturate ((Near_Far_Stepnum [k].y - d) /                                    \n"
    "                          ((last ? 0.4 : 0.2) * Near_Far_Stepnum [k].y));                   \n"
    "#endif                                                                                      \n"
    "          }                                                                                 \n"
    "                                                                                            \n"
    "          if (w > 0.0)                                                                      \n"
    "          {                                                                                 \n"
    "            shade += rest * w * lit (q, k, size);                                           \n"
    "            rest  -= rest * w;                                                              \n"
    "          }                                                                                 \n"
    "        }                                                                                   \n"
    "      }                                                                                     \n"
    "                                                                                            \n"
    "      sum += particle (d) * (shade + rest);                                                 \n"
    "    }                                                                                       \n"
    "#else                                                                                       \n"
    "    const float4 a     = shadow_pos (c, ray, Near_Far_Stepnum [c].x);                       \n"
    "    const float4 b     = shadow_pos (c, ray, Near_Far_Stepnum [c].y);                       \n"
    "    const float4 step  = (b - a) / (Near_Far_Stepnum [c].z * SHAFT_STEPS);                  \n"
    "    const float2 tile  = float2 (c & 1, c >> 1) * 0.5;                                      \n"
    "                                                                                            \n"
    "    float4 p = a + jit * step;                                                              \n"
    "                                                                                            \n"
    "    // (As the game's: a NaN fails p.w < limit. step.w > 0 too, for the loops below)       \n"
    "    if (p.w < limit && step.w > 0.0)                                                        \n"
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
    "#endif                                                                                      \n"
    "                                                                                            \n"
    "    light += sum * phase * LightColor [c].xyz / SHAFT_STEPS;                                \n"
    "  }                                                                                         \n"
    "                                                                                            \n"
    "#if TEST                                                                                    \n"
    "  // The quad's four sums: the pixel's, its neighbour's across, then the other row's        \n"
    "  const float3 across = light + sgn.x * ddx_fine (light);                                   \n"
    "  const float3 row    = light + across;                                                     \n"
    "  const float3 quad   = row   + (row + sgn.y * ddy_fine (row));                             \n"
    "                                                                                            \n"
    "  light = edge ? light : quad;                                                              \n"
    "#endif                                                                                      \n"
    "                                                                                            \n"
    "  return float4 (light, 0.0);                                                               \n"
    "}                                                                                           \n";

  const char* const        scale [4] = { "1", "2", "4", "8" };
  const char* const        tests [3] = { "0", "1", "2" };
  const D3D_SHADER_MACRO defines [3] = { { "SHAFT_STEPS", scale [idx] },
                                         { "TEST",        tests [var] }, { nullptr, nullptr } };

  SK_ComPtr <ID3DBlob> code, errors;

  if (FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_SunShafts", defines, nullptr,
                                "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)))
  {
    SK_LOG0 ( ( L"Could not compile the sun shaft shader: %hs",
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "no compiler" ), L"FAR PlugIn" );
    return nullptr;
  }

  if (FAILED (pDev->CreatePixelShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &state.ps [idx][var].p)))
  {
    SK_LOG0 ( ( L"Could not create the sun shaft shader" ), L"FAR PlugIn" );
    return nullptr;
  }

  state.failed [idx][var] = false;

  return state.ps [idx][var].p;
}

// Steady Sun Shafts' shadow test: the four texels around a point, each 1 where the point is
//   nearer the sun than it, weighed as a bilinear sample is (in one instruction, where the
//     ray march did it by hand)
static ID3D11SamplerState*
SK_FAR_GetShaftShadowSampler (ID3D11Device* pDev)
{
  auto& state = far_sun_shafts;

  if (state.cmp.p != nullptr || state.cmp_failed)
    return state.cmp.p;

  D3D11_SAMPLER_DESC desc = { };

  desc.Filter         = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
  desc.AddressU       = D3D11_TEXTURE_ADDRESS_CLAMP;
  desc.AddressV       = D3D11_TEXTURE_ADDRESS_CLAMP;
  desc.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
  desc.ComparisonFunc = D3D11_COMPARISON_LESS;
  desc.MaxLOD         = D3D11_FLOAT32_MAX;

  if (FAILED (pDev->CreateSamplerState (&desc, &state.cmp.p)))
  {
    state.cmp_failed = true;

    SK_LOG0 ( ( L"Could not create the sun shafts' shadow sampler; the shafts are the game's" ),
                L"FAR PlugIn" );
  }

  return state.cmp.p;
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

  auto& state = far_sun_shafts;

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  // Steady Sun Shafts: the shadow atlas in place of the game's copy of it, if bound for that
  //   copy this frame (not kept any longer), tested with FAR's comparison sampler; without
  //     either, the game's shafts
  SK_ComPtr <ID3D11ShaderResourceView> pAtlas;
  ID3D11SamplerState*                  pCmp = nullptr;

  if (__FAR_ShaftSteady && state.atlas_frame == SK_GetFramesDrawn () && pDev.p != nullptr)
  {
    pAtlas = state.atlas_srv;
    pCmp   = SK_FAR_GetShaftShadowSampler (pDev.p);
  }

  state.atlas_srv = nullptr;

  const bool steady = (pAtlas.p != nullptr && pCmp != nullptr);

  // With every caster drawn into every cascade (Sharpest), each step reads the first cascade
  //   whose square holds it, as the game's shadows on surfaces do
  const int test =
    (! steady)                               ? FAR_ShaftTest_Game     :
    (game_state.shadow_casters_stage != 0)   ? FAR_ShaftTest_Square   :
                                               FAR_ShaftTest_Distance;

  ID3D11PixelShader* pOurPS =
    (pDev.p != nullptr) ? SK_FAR_GetSunShaftShader (pDev.p, __FAR_ShaftSteps, test) : nullptr;

  if (pOurPS == nullptr)
    return false;

  SK_ComPtr <ID3D11ShaderResourceView> pGameShadow;
  SK_ComPtr <ID3D11SamplerState>       pGameSampler;

  if (steady)
  {
    pDevCtx->PSGetShaderResources (11, 1, &pGameShadow.p);
    pDevCtx->PSGetSamplers        (13, 1, &pGameSampler.p);
    pDevCtx->PSSetShaderResources (11, 1, &pAtlas.p);
    pDevCtx->PSSetSamplers        (13, 1, &pCmp);
  }

  pDevCtx->PSSetShader  (pOurPS, nullptr, 0);
  _D3D11_Draw_Original  (pDevCtx, VertexCount, StartVertexLocation);
  pDevCtx->PSSetShader  (pPS.p,  nullptr, 0);

  if (steady)
  {
    pDevCtx->PSSetShaderResources (11, 1, &pGameShadow.p);
    pDevCtx->PSSetSamplers        (13, 1, &pGameSampler.p);
  }

  return true;
}

// The spot lights' shafts (PS 70db2da2, dxbc.h) march through each light's cone in a loop that
//   need not end, and a GPU that stays in it is reset by Windows (the game's white screen is
//     such a reset, cause unknown; this is one way to it). FAR draws them with a copy of the
//       game's shader whose march always ends, made from the game's own bytecode as Special K
//         kept it when the game created the shader; all else in it is the game's. FAR.SpotShaftGuard.
//
//  Special K's record of a shader it tracks (SK_D3D11_ShaderDesc, d3d11_core.h), up to its
//    bytecode; the shader points to it with private data under this GUID
static constexpr GUID SKID_D3D11KnownShaderDesc =
  { 0xf9fb7abb, 0xd954, 0x49ba, { 0xb4, 0xf1, 0xb2, 0xd5, 0x02, 0x8b, 0xc7, 0xab } };

struct far_sk_shader_desc_s {
  int                 type;    // SK_D3D11_ShaderType (2: pixel)
  uint32_t            crc32c;
  IUnknown*           pShader;
  std::string         name;
  std::vector <BYTE>  bytecode;
};

struct far_spot_shafts_s {
  SK_ComPtr <ID3D11PixelShader> game_ps;  // the game's, once seen
  SK_ComPtr <ID3D11PixelShader> ps;
  bool                          failed = false;
} static far_spot_shafts;

// The bytecode Special K kept of a shader, if its record is that shader's with a bytecode of
//   that size (the record's layout is Special K's: one that differs, or cannot be read, gives
//     nothing)
static bool
SK_FAR_ReadShaderBytecode ( uintptr_t desc, const void* pShader, uint32_t crc,
                            uint8_t*  out,  size_t      size )
{
  __try
  {
    const auto* pDesc = reinterpret_cast <const far_sk_shader_desc_s *> (desc);

    if ( pDesc->crc32c != crc || static_cast <const void *> (pDesc->pShader) != pShader ||
         pDesc->bytecode.size () != size )
      return false;

    memcpy (out, pDesc->bytecode.data (), size);

    return true;
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return false;
  }
}

static ID3D11PixelShader*
SK_FAR_GetSpotShaftShader (ID3D11Device* pDev, ID3D11PixelShader* pGamePS)
{
  auto& state = far_spot_shafts;

  if (state.ps.p != nullptr || state.failed)
    return state.ps.p;

  state.failed = true;

  uintptr_t desc = 0;
  UINT      size = sizeof (desc);

  std::vector <uint8_t> code (FAR_SPOT_SHAFT_PS_SIZE);

  if ( FAILED (pGamePS->GetPrivateData (SKID_D3D11KnownShaderDesc, &size, &desc)) ||
       size != sizeof (desc) || desc == 0 ||
       (! SK_FAR_ReadShaderBytecode (desc, pGamePS, FAR_SPOT_SHAFT_PS_CRC, code.data (), code.size ())) ||
       SK_FAR_Crc32c (code.data (), code.size ()) != FAR_SPOT_SHAFT_PS_CRC )
  {
    SK_LOG0 ( ( L"Spot light shafts: no bytecode of the game's shader %08x from Special K; "
                L"drawn as the game draws them", FAR_SPOT_SHAFT_PS_CRC ), L"FAR PlugIn" );
    return nullptr;
  }

  if (! SK_FAR_PatchSpotShaftShader (code))
  {
    SK_LOG0 ( ( L"Spot light shafts: the game's shader is not the one FAR corrects" ), L"FAR PlugIn" );
    return nullptr;
  }

  if (FAILED (pDev->CreatePixelShader (code.data (), code.size (), nullptr, &state.ps.p)))
  {
    SK_LOG0 ( ( L"Could not create the spot light shaft shader" ), L"FAR PlugIn" );
    return nullptr;
  }

  SK_LOG0 ( ( L"Spot light shafts: drawn with FAR's copy of the game's shader, whose march "
              L"always ends" ), L"FAR PlugIn" );

  state.failed = false;

  return state.ps.p;
}

// Called at every draw of up to 6 vertices or indices: binds FAR's copy of the spot lights'
//   shaft shader for the draw if the game's is bound (scope puts the game's back after it)
void
SK_FAR_UseSpotShaftShader ( ID3D11DeviceContext     *pDevCtx,
                            SK_FAR_PixelShaderScope& scope )
{
  auto& state = far_spot_shafts;

  if (state.failed || (! __FAR_SpotShaftGuard))
    return;

  SK_ComPtr <ID3D11PixelShader> pPS;

  // Look the shader up by its CRC until it has been seen, then compare pointers
  if (state.game_ps.p == nullptr)
  {
    if (SK_FAR_GetBoundPSCrc (pDevCtx, pPS) != FAR_SPOT_SHAFT_PS_CRC)
      return;

    state.game_ps = pPS;
  }

  else
  {
    pDevCtx->PSGetShader (&pPS.p, nullptr, nullptr);

    if (pPS.p != state.game_ps.p)
      return;
  }

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  ID3D11PixelShader* pOurPS =
    (pDev.p != nullptr) ? SK_FAR_GetSpotShaftShader (pDev.p, pPS.p) : nullptr;

  if (pOurPS == nullptr)
    return;

  pDevCtx->PSSetShader (pOurPS, nullptr, 0);

  scope.pDevCtx = pDevCtx;
  scope.game_ps = pPS;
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



// Bloom (2021 release)
//
//  Each frame the game builds its bloom in a pyramid of R11G11B10 targets, each half the size
//    of the one above it, with full-screen quads (the sizes are those at 3840x2160):
//
//    1. Downsample  scene                           -> A  (1920x1080)
//    2. Bright pass A                               -> B  (1920x1080)
//    3. Downsample  B -> C (960x540) -> L2 (480x268) -> L3 -> L4 (120x66)
//    4. Blur        L2, L3 and L4, each into a temporary target of its size and back
//    5. Combine     L2 + L3 + L4                    -> the bloom texture (480x268)
//    6. Composite   scene + bloom texture           -> the picture (3840x2160)
//
//  L3's temporary target is 240x134, as it should be, but L3 itself is a 100x56 texture made
//    at startup: the size of that level in the 2017 release, whose pyramid was always built
//      from 1600x900. The game sets the viewport and cb12 (0.5/W, 0.5/H, W, H) of its draws to
//        it from the texture, so it does render the whole of it. But the downsample shader is
//          made to halve, and 480x268 to 100x56 in one pass skips most texels: small lights fall
//            between its samples or not as they move across the screen, and their bloom flickers.
//              The higher the resolution the larger the step (4.8x at 2160p, 3.2x at 1440p, 2.4x
//                at 1080p), and the more it flickers.
//
//  After the combine, the game runs A -> C -> L2 -> 100x56 again for the exposure, and a compute
//    shader reads the 100x56 texture in 13x7 tiles of 8x8, so the texture has to stay 100x56.
//      FAR gives the bloom chain an L3 of its own instead, half the size of L2: from the bright
//        pass to the combine, the two draws to the 100x56 texture (the downsample and the blur)
//          draw to FAR's L3, with its viewport and cb12, and the three draws that read it (the
//            downsample to L4, the blur and the combine) read FAR's L3.
//
//  The combine and the composite take one bilinear sample of each smaller texture, so the bloom
//    is stretched 8x onto the screen (the bloom texture is an eighth of the resolution at any
//      resolution), L3 16x and L4 32x. Bilinear magnification is straight lines between texels:
//        a round glow comes out as a square with creases every 8, 16 and 32 pixels, and at 2160p
//          those are plain to see. With smooth bloom on, the combine of L3 and L4 draws with FAR's
//            copy of the game's shader (one sample times a weight) that takes a cubic B-spline
//              sample instead, and FAR upscales the bloom texture to the size of the picture with
//                the same filter, for the composite to read in its place. The B-spline is smooth to
//                  the second derivative and never negative, so there are no creases and no dark
//                    rings, and the bloom keeps its overall brightness and size.
//
static constexpr uint32_t FAR_BLOOM_BRIGHT_PS_CRC  = 0xc8299925;
static constexpr uint32_t FAR_BLOOM_COMBINE_PS_CRC = 0xf14ae298;

struct far_bloom_chain_s {
  SK_ComPtr <ID3D11Texture2D>          l3_tex;            // FAR's L3
  SK_ComPtr <ID3D11RenderTargetView>   l3_rtv;
  SK_ComPtr <ID3D11ShaderResourceView> l3_srv;
  SK_ComPtr <ID3D11Buffer>             l3_cb12;           // (0.5/W, 0.5/H, W, H)
  UINT                                 l3_width    = 0;
  UINT                                 l3_height   = 0;

  SK_ComPtr <ID3D11Texture2D>          full_tex;          // the bloom at the size of the picture
  SK_ComPtr <ID3D11RenderTargetView>   full_rtv;
  SK_ComPtr <ID3D11ShaderResourceView> full_srv;
  D3D11_TEXTURE2D_DESC                 full_desc   = { };

  SK_ComPtr <ID3D11VertexShader>       upscale_vs;        // a triangle over the whole target
  SK_ComPtr <ID3D11PixelShader>        upscale_ps;
  SK_ComPtr <ID3D11PixelShader>        combine_ps;        // the game's combine, B-spline sample
  SK_ComPtr <ID3D11SamplerState>       linear;            // bilinear, clamped
  SK_ComPtr <ID3D11RasterizerState>    raster;            // no culling, no scissor
  bool                                 shaders_tried = false;

  ULONG64                              frame       = 0;       // of the last bright pass
  ID3D11Resource*                      game_l3     = nullptr; // the game's 100x56 L3 this frame; only compared
  ID3D11Resource*                      bloom_tex   = nullptr; // the combine's target this frame; only compared
  int                                  writes      = 0;       // draws to the game's L3 since the bright pass
  bool                                 active      = false;   // from the bright pass to the end of the combine
  bool                                 combining   = false;   // a combine draw was seen
  ULONG64                              composite_frame = 0;   // the bloom was upscaled for this frame
} static far_bloom_chain;

static void
SK_FAR_LoadBloomShaders (ID3D11Device* pDev)
{
  auto& state = far_bloom_chain;

  if (state.shaders_tried)
    return;

  state.shaders_tried = true;

  static const char hlsl [] =
    "Texture2D    g_Texture0 : register (t0);                                                   \n"
    "SamplerState g_Linear   : register (s0);                                                   \n"
    "                                                                                            \n"
    "// A cubic B-spline through four bilinear samples (GPU Gems 2, chapter 20)                  \n"
    "float4 SampleBSpline (float2 uv)                                                            \n"
    "{                                                                                           \n"
    "  float2 size;                                                                              \n"
    "  g_Texture0.GetDimensions (size.x, size.y);                                                \n"
    "                                                                                            \n"
    "  const float2 p  = uv * size - 0.5;                                                        \n"
    "  const float2 i  = floor (p);                                                              \n"
    "  const float2 f  = p - i;                                                                  \n"
    "  const float2 f2 = f  * f;                                                                 \n"
    "  const float2 f3 = f2 * f;                                                                 \n"
    "                                                                                            \n"
    "  const float2 w0 = (       -f3 + 3.0 * f2 - 3.0 * f + 1.0) / 6.0;                          \n"
    "  const float2 w1 = ( 3.0 * f3  - 6.0 * f2           + 4.0) / 6.0;                          \n"
    "  const float2 w2 = (-3.0 * f3  + 3.0 * f2 + 3.0 * f + 1.0) / 6.0;                          \n"
    "  const float2 w3 =          f3                              / 6.0;                          \n"
    "                                                                                            \n"
    "  // Each pair of texels in one bilinear sample, placed by their weights                    \n"
    "  const float2 g0 = w0 + w1;                                                                \n"
    "  const float2 g1 = w2 + w3;                                                                \n"
    "  const float2 h0 = (i - 0.5 + w1 / g0) / size;                                             \n"
    "  const float2 h1 = (i + 1.5 + w3 / g1) / size;                                             \n"
    "                                                                                            \n"
    "  return g0.y * (g0.x * g_Texture0.Sample (g_Linear, float2 (h0.x, h0.y))  +                \n"
    "                 g1.x * g_Texture0.Sample (g_Linear, float2 (h1.x, h0.y))) +                \n"
    "         g1.y * (g0.x * g_Texture0.Sample (g_Linear, float2 (h0.x, h1.y))  +                \n"
    "                 g1.x * g_Texture0.Sample (g_Linear, float2 (h1.x, h1.y)));                 \n"
    "}                                                                                           \n"
    "                                                                                            \n"
    "// A triangle over the whole target                                                         \n"
    "void upscale_vs (uint id : SV_VertexID, out float4 pos : SV_Position,                       \n"
    "                                        out float2 uv  : TEXCOORD0)                         \n"
    "{                                                                                           \n"
    "  uv  = float2 ((id << 1) & 2, id & 2);                                                     \n"
    "  pos = float4 (uv * float2 (2.0, -2.0) + float2 (-1.0, 1.0), 0.0, 1.0);                    \n"
    "}                                                                                           \n"
    "                                                                                            \n"
    "float4 upscale_ps (float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target             \n"
    "{                                                                                           \n"
    "  return SampleBSpline (uv);                                                                \n"
    "}                                                                                           \n"
    "                                                                                            \n"
    "// The game's combine (one sample times the level's weight), with a B-spline sample         \n"
    "float4 combine_ps (float4 pos    : SV_Position, float2 uv : TEXCOORD0,                      \n"
    "                   float4 weight : TEXCOORD1) : SV_Target                                   \n"
    "{                                                                                           \n"
    "  return SampleBSpline (uv) * weight;                                                       \n"
    "}                                                                                           \n";

  auto compile = [&](const char* entry, const char* target, SK_ComPtr <ID3DBlob>& code) -> bool
  {
    SK_ComPtr <ID3DBlob> errors;

    if (FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_Bloom", nullptr, nullptr,
                                  entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)))
    {
      SK_LOG0 ( ( L"Could not compile the bloom shader %hs: %hs", entry,
                    errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                        : "no compiler" ), L"FAR PlugIn" );
      return false;
    }

    return true;
  };

  SK_ComPtr <ID3DBlob> vs, ps, combine;

  D3D11_SAMPLER_DESC sampler_desc = { };
                     sampler_desc.Filter         = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
                     sampler_desc.AddressU       = D3D11_TEXTURE_ADDRESS_CLAMP;
                     sampler_desc.AddressV       = D3D11_TEXTURE_ADDRESS_CLAMP;
                     sampler_desc.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
                     sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
                     sampler_desc.MaxLOD         = D3D11_FLOAT32_MAX;

  D3D11_RASTERIZER_DESC raster_desc = { };
                        raster_desc.FillMode        = D3D11_FILL_SOLID;
                        raster_desc.CullMode        = D3D11_CULL_NONE;
                        raster_desc.DepthClipEnable = TRUE;

  if ( (! compile ("upscale_vs", "vs_5_0", vs))      ||
       (! compile ("upscale_ps", "ps_5_0", ps))      ||
       (! compile ("combine_ps", "ps_5_0", combine)) ||
       FAILED (pDev->CreateVertexShader    (vs->GetBufferPointer      (), vs->GetBufferSize      (), nullptr, &state.upscale_vs.p)) ||
       FAILED (pDev->CreatePixelShader     (ps->GetBufferPointer      (), ps->GetBufferSize      (), nullptr, &state.upscale_ps.p)) ||
       FAILED (pDev->CreatePixelShader     (combine->GetBufferPointer (), combine->GetBufferSize (), nullptr, &state.combine_ps.p)) ||
       FAILED (pDev->CreateSamplerState    (&sampler_desc, &state.linear.p)) ||
       FAILED (pDev->CreateRasterizerState (&raster_desc,  &state.raster.p)) )
  {
    state.upscale_vs = nullptr;
    state.upscale_ps = nullptr;
    state.combine_ps = nullptr;
    state.linear     = nullptr;
    state.raster     = nullptr;

    SK_LOG0 ( ( L"Bloom: smooth bloom is not available" ), L"FAR PlugIn" );
  }
}

static bool
SK_FAR_MakeBloomL3 ( ID3D11DeviceContext        *pDevCtx,
                     const D3D11_TEXTURE2D_DESC &game_desc,
                     UINT                        width,
                     UINT                        height )
{
  auto& state = far_bloom_chain;

  if (state.l3_tex.p != nullptr && state.l3_width == width && state.l3_height == height)
    return true;

  state.l3_tex    = nullptr;
  state.l3_rtv    = nullptr;
  state.l3_srv    = nullptr;
  state.l3_cb12   = nullptr;
  state.l3_width  = 0;
  state.l3_height = 0;

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  if (pDev.p == nullptr)
    return false;

  D3D11_TEXTURE2D_DESC desc = game_desc;
                       desc.Width          = width;
                       desc.Height         = height;
                       desc.MipLevels      = 1;
                       desc.ArraySize      = 1;
                       desc.SampleDesc     = { 1, 0 };
                       desc.Usage          = D3D11_USAGE_DEFAULT;
                       desc.BindFlags      = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                       desc.CPUAccessFlags = 0;
                       desc.MiscFlags      = 0;

  const float constants [4] = { 0.5f / static_cast <float> (width),
                                0.5f / static_cast <float> (height),
                                       static_cast <float> (width),
                                       static_cast <float> (height) };

  D3D11_BUFFER_DESC cb_desc = { };
                    cb_desc.ByteWidth = sizeof (constants);
                    cb_desc.Usage     = D3D11_USAGE_IMMUTABLE;
                    cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

  D3D11_SUBRESOURCE_DATA cb_data = { };
                         cb_data.pSysMem = constants;

  if ( FAILED (pDev->CreateTexture2D          (&desc,          nullptr, &state.l3_tex.p)) ||
       FAILED (pDev->CreateRenderTargetView   (state.l3_tex.p, nullptr, &state.l3_rtv.p)) ||
       FAILED (pDev->CreateShaderResourceView (state.l3_tex.p, nullptr, &state.l3_srv.p)) ||
       FAILED (pDev->CreateBuffer             (&cb_desc,      &cb_data, &state.l3_cb12.p)) )
  {
    state.l3_tex  = nullptr;
    state.l3_rtv  = nullptr;
    state.l3_srv  = nullptr;
    state.l3_cb12 = nullptr;

    SK_LOG0 ( ( L"Bloom: could not make a %lux%lu level", width, height ), L"FAR PlugIn" );

    return false;
  }

  state.l3_width  = width;
  state.l3_height = height;

  SK_LOG0 ( ( L"Bloom: the pyramid's 100x56 level drawn at %lux%lu", width, height ),
              L"FAR PlugIn" );

  return true;
}

// The bloom texture upscaled to the size of the picture; false if it could not be
static bool
SK_FAR_UpscaleBloom ( ID3D11DeviceContext        *pDevCtx,
                      ID3D11ShaderResourceView   *pBloomSRV,
                      const D3D11_TEXTURE2D_DESC &bloom_desc,
                      UINT                        width,
                      UINT                        height )
{
  auto& state = far_bloom_chain;

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  if (pDev.p == nullptr)
    return false;

  SK_FAR_LoadBloomShaders (pDev.p);

  if (state.upscale_ps.p == nullptr)
    return false;

  if ( state.full_tex.p == nullptr || state.full_desc.Width  != width ||
       state.full_desc.Height != height || state.full_desc.Format != bloom_desc.Format )
  {
    state.full_tex = nullptr;
    state.full_rtv = nullptr;
    state.full_srv = nullptr;

    D3D11_TEXTURE2D_DESC desc = { };
                         desc.Width      = width;
                         desc.Height     = height;
                         desc.MipLevels  = 1;
                         desc.ArraySize  = 1;
                         desc.Format     = bloom_desc.Format;
                         desc.SampleDesc = { 1, 0 };
                         desc.Usage      = D3D11_USAGE_DEFAULT;
                         desc.BindFlags  = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    if ( FAILED (pDev->CreateTexture2D          (&desc,            nullptr, &state.full_tex.p)) ||
         FAILED (pDev->CreateRenderTargetView   (state.full_tex.p, nullptr, &state.full_rtv.p)) ||
         FAILED (pDev->CreateShaderResourceView (state.full_tex.p, nullptr, &state.full_srv.p)) )
    {
      state.full_tex = nullptr;
      state.full_rtv = nullptr;
      state.full_srv = nullptr;

      SK_LOG0 ( ( L"Bloom: could not make a %lux%lu texture to upscale it to", width, height ),
                  L"FAR PlugIn" );

      return false;
    }

    state.full_desc = desc;

    SK_LOG0 ( ( L"Bloom: upscaled from %lux%lu to %lux%lu", bloom_desc.Width, bloom_desc.Height,
                                                            width,            height ), L"FAR PlugIn" );
  }

  // Save what the pass changes
  SK_ComPtr <ID3D11InputLayout>        pLayout;
  D3D11_PRIMITIVE_TOPOLOGY             topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  SK_ComPtr <ID3D11VertexShader>       pVS;
  SK_ComPtr <ID3D11PixelShader>        pPS;
  SK_ComPtr <ID3D11ShaderResourceView> pSRV0;
  SK_ComPtr <ID3D11SamplerState>       pSampler0;
  SK_ComPtr <ID3D11RasterizerState>    pRaster;
  SK_ComPtr <ID3D11BlendState>         pBlend;
  FLOAT                                blend_factor [4] = { };
  UINT                                 sample_mask = 0;
  SK_ComPtr <ID3D11DepthStencilState>  pDepth;
  UINT                                 stencil_ref = 0;
  SK_ComPtr <ID3D11DepthStencilView>   pDSV;
  D3D11_VIEWPORT                       viewports [D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = { };
  UINT                                 num_viewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;

  pDevCtx->IAGetInputLayout       (&pLayout.p);
  pDevCtx->IAGetPrimitiveTopology (&topology);
  pDevCtx->VSGetShader            (&pVS.p, nullptr, nullptr);
  pDevCtx->PSGetShader            (&pPS.p, nullptr, nullptr);
  pDevCtx->PSGetShaderResources   (0, 1, &pSRV0.p);
  pDevCtx->PSGetSamplers          (0, 1, &pSampler0.p);
  pDevCtx->RSGetState             (&pRaster.p);
  pDevCtx->OMGetBlendState        (&pBlend.p, blend_factor, &sample_mask);
  pDevCtx->OMGetDepthStencilState (&pDepth.p, &stencil_ref);
  pDevCtx->RSGetViewports         (&num_viewports, viewports);

  // Every render target: the composite is the game's tone mapper, which in HDR also writes the
  //   HDR image to the second (its HDR10 output reads only that). Restoring only the first left
  //     the second unbound, and the HDR picture kept whatever it last held: black, or a frozen frame.
  ID3D11RenderTargetView* pRTVs [D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = { };

  pDevCtx->OMGetRenderTargets (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pRTVs, &pDSV.p);

  SK_ComPtr <ID3D11RenderTargetView> rtvs [D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];

  for ( UINT i = 0 ; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT ; ++i )
    rtvs [i].Attach (pRTVs [i]);

  const D3D11_VIEWPORT vp = { 0.0f, 0.0f, static_cast <float> (width),
                                          static_cast <float> (height), 0.0f, 1.0f };

  pDevCtx->OMSetRenderTargets     (1, &state.full_rtv.p, nullptr);
  pDevCtx->IASetInputLayout       (nullptr);
  pDevCtx->IASetPrimitiveTopology (D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  pDevCtx->VSSetShader            (state.upscale_vs.p, nullptr, 0);
  pDevCtx->PSSetShader            (state.upscale_ps.p, nullptr, 0);
  pDevCtx->PSSetShaderResources   (0, 1, &pBloomSRV);
  pDevCtx->PSSetSamplers          (0, 1, &state.linear.p);
  pDevCtx->RSSetState             (state.raster.p);
  pDevCtx->OMSetBlendState        (nullptr, nullptr, 0xFFFFFFFF);
  pDevCtx->OMSetDepthStencilState (nullptr, 0);
  pDevCtx->RSSetViewports         (1, &vp);

  _D3D11_Draw_Original (pDevCtx, 3, 0);

  // Restore the game's state
  pDevCtx->RSSetViewports         (num_viewports, viewports);
  pDevCtx->OMSetDepthStencilState (pDepth.p, stencil_ref);
  pDevCtx->OMSetBlendState        (pBlend.p, blend_factor, sample_mask);
  pDevCtx->RSSetState             (pRaster.p);
  pDevCtx->PSSetSamplers          (0, 1, &pSampler0.p);
  pDevCtx->PSSetShaderResources   (0, 1, &pSRV0.p);
  pDevCtx->PSSetShader            (pPS.p, nullptr, 0);
  pDevCtx->VSSetShader            (pVS.p, nullptr, 0);
  pDevCtx->IASetPrimitiveTopology (topology);
  pDevCtx->IASetInputLayout       (pLayout.p);
  pDevCtx->OMSetRenderTargets     (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pRTVs, pDSV.p);

  return true;
}

// The composite: the first full-screen draw after the combine that reads the bloom texture,
//   into a larger target. It reads FAR's upscaled bloom instead, until scope ends the draw.
static void
SK_FAR_BloomComposite ( ID3D11DeviceContext        *pDevCtx,
                        SK_FAR_BloomCompositeScope &scope )
{
  auto& state = far_bloom_chain;

  if ( state.bloom_tex == nullptr || state.active || state.frame != SK_GetFramesDrawn () ||
       state.composite_frame == state.frame )
    return;

  SK_ComPtr <ID3D11RenderTargetView> pRTV;
  pDevCtx->OMGetRenderTargets (1, &pRTV.p, nullptr);

  if (pRTV.p == nullptr)
    return;

  SK_ComPtr <ID3D11Resource> pRT;
  pRTV->GetResource (&pRT.p);

  D3D11_TEXTURE2D_DESC rt_desc = { };

  if (! SK_FAR_GetTex2DDesc (pRT.p, &rt_desc))
    return;

  ID3D11ShaderResourceView* pSRVs [8] = { };
  pDevCtx->PSGetShaderResources (0, 8, pSRVs);

  int slot = -1;

  for ( int i = 0 ; i < 8 ; ++i )
  {
    if (pSRVs [i] != nullptr && slot == -1)
    {
      SK_ComPtr <ID3D11Resource> pRes;
      pSRVs [i]->GetResource (&pRes.p);

      if (pRes.p == state.bloom_tex)
        slot = i;
    }
  }

  SK_ComPtr <ID3D11ShaderResourceView> pBloomSRV;

  if (slot != -1)
    pBloomSRV = pSRVs [slot];

  for ( auto* pSRV : pSRVs )
    if (pSRV != nullptr)
        pSRV->Release ();

  if (slot == -1)
    return;

  D3D11_TEXTURE2D_DESC bloom_desc = { };

  // Only where it is stretched
  if ( (! SK_FAR_GetTex2DDesc (state.bloom_tex, &bloom_desc)) ||
       rt_desc.Width <= bloom_desc.Width * 2 || rt_desc.Height <= bloom_desc.Height * 2 )
    return;

  state.composite_frame = state.frame;

  if (! SK_FAR_UpscaleBloom (pDevCtx, pBloomSRV.p, bloom_desc, rt_desc.Width, rt_desc.Height))
    return;

  pDevCtx->PSSetShaderResources (slot, 1, &state.full_srv.p);

  scope.pDevCtx  = pDevCtx;
  scope.slot     = static_cast <UINT> (slot);
  scope.game_srv = pBloomSRV;
}

SK_FAR_BloomCompositeScope::~SK_FAR_BloomCompositeScope (void)
{
  if (pDevCtx != nullptr)
      pDevCtx->PSSetShaderResources (slot, 1, &game_srv.p);
}

// Called at every full-screen draw (4 vertices or indices); true if it was drawn here.
//   A draw it lets through may read the upscaled bloom until scope ends.
bool
SK_FAR_DrawBloom ( ID3D11DeviceContext        *pDevCtx,
                   bool                        indexed,
                   UINT                        Count,
                   UINT                        StartLocation,
                   INT                         BaseVertexLocation,
                   SK_FAR_BloomCompositeScope &scope )
{
  auto& state = far_bloom_chain;

  SK_ComPtr <ID3D11PixelShader> pPS;

  const uint32_t crc   = SK_FAR_GetBoundPSCrc (pDevCtx, pPS);
  const ULONG64  frame = SK_GetFramesDrawn    ();

  if (crc == FAR_BLOOM_BRIGHT_PS_CRC)
  {
    state.frame     = frame;
    state.game_l3   = nullptr;
    state.bloom_tex = nullptr;
    state.writes    = 0;
    state.active    = true;
    state.combining = false;

    return false;
  }

  if (state.frame != frame)
    return false;

  if (! state.active)
  {
    if (__FAR_BloomSmooth)
      SK_FAR_BloomComposite (pDevCtx, scope);

    return false;
  }

  // The first draw after the combine ends the bloom chain (the next is the exposure's)
  if (state.combining && crc != FAR_BLOOM_COMBINE_PS_CRC)
  {
    state.active = false;

    if (__FAR_BloomSmooth)
      SK_FAR_BloomComposite (pDevCtx, scope);

    return false;
  }

  SK_ComPtr <ID3D11RenderTargetView>   pRTV;
  SK_ComPtr <ID3D11DepthStencilView>   pDSV;
  SK_ComPtr <ID3D11ShaderResourceView> pSRV0;

  pDevCtx->OMGetRenderTargets   (1, &pRTV.p, &pDSV.p);
  pDevCtx->PSGetShaderResources (0, 1, &pSRV0.p);

  SK_ComPtr <ID3D11Resource> pRT, pT0;

  if (pRTV.p  != nullptr) pRTV->GetResource  (&pRT.p);
  if (pSRV0.p != nullptr) pSRV0->GetResource (&pT0.p);

  D3D11_TEXTURE2D_DESC rt_desc = { },
                       t0_desc = { };

  const bool rt_is_tex2d = SK_FAR_GetTex2DDesc (pRT.p, &rt_desc);
  const bool t0_is_tex2d = SK_FAR_GetTex2DDesc (pT0.p, &t0_desc);

  // The first draw to the 100x56 texture is the downsample from L2: L3 is half of L2
  if ( __FAR_BloomFix && state.game_l3 == nullptr && (! state.combining) &&
       rt_is_tex2d && rt_desc.Width == 100 && rt_desc.Height == 56 &&
       t0_is_tex2d && pT0.p != pRT.p )
  {
    const UINT width  = std::max (1U, t0_desc.Width  / 2);
    const UINT height = std::max (1U, t0_desc.Height / 2);

    // Already the right size (1600x900), or no L3 of FAR's own: the game's L3 is drawn this frame
    if ( (width != rt_desc.Width || height != rt_desc.Height) &&
         SK_FAR_MakeBloomL3 (pDevCtx, rt_desc, width, height) )
    {
      state.game_l3 = pRT.p;
    }
  }

  bool writes = (state.game_l3 != nullptr && pRT.p != nullptr && pRT.p == state.game_l3);
  bool reads  = (state.game_l3 != nullptr && pT0.p != nullptr && pT0.p == state.game_l3);

  // The bloom chain draws to it twice; a third draw would be the exposure's, which keeps it
  if (writes && ++state.writes > 2)
  {
    state.active = false;

    return false;
  }

  // The combine: L2, L3 and L4 into the bloom texture
  bool smooth = false;

  if (crc == FAR_BLOOM_COMBINE_PS_CRC)
  {
    state.combining = true;
    state.bloom_tex = pRT.p;

    if (__FAR_BloomSmooth && rt_is_tex2d)
    {
      const UINT src_width = reads ? state.l3_width : (t0_is_tex2d ? t0_desc.Width : 0);

      if (src_width != 0 && src_width < rt_desc.Width)
      {
        SK_ComPtr <ID3D11Device> pDev;
        pDevCtx->GetDevice (&pDev.p);

        if (pDev.p != nullptr)
          SK_FAR_LoadBloomShaders (pDev.p);

        smooth = (state.combine_ps.p != nullptr);
      }
    }
  }

  if (! (writes || reads || smooth))
    return false;

  D3D11_VIEWPORT viewports [D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = { };
  UINT           num_viewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;

  SK_ComPtr <ID3D11Buffer>       pVSCB12, pPSCB12;
  SK_ComPtr <ID3D11SamplerState> pSampler0;

  if (writes)
  {
    pDevCtx->RSGetViewports       (&num_viewports, viewports);
    pDevCtx->VSGetConstantBuffers (12, 1, &pVSCB12.p);
    pDevCtx->PSGetConstantBuffers (12, 1, &pPSCB12.p);

    D3D11_VIEWPORT vp = { 0.0f, 0.0f, static_cast <float> (state.l3_width),
                                      static_cast <float> (state.l3_height), 0.0f, 1.0f };

    if (num_viewports > 0)
    {
      vp.MinDepth = viewports [0].MinDepth;
      vp.MaxDepth = viewports [0].MaxDepth;
    }

    pDevCtx->OMSetRenderTargets   (1, &state.l3_rtv.p, pDSV.p);
    pDevCtx->RSSetViewports       (1, &vp);
    pDevCtx->VSSetConstantBuffers (12, 1, &state.l3_cb12.p);
    pDevCtx->PSSetConstantBuffers (12, 1, &state.l3_cb12.p);
  }

  if (reads)
    pDevCtx->PSSetShaderResources (0, 1, &state.l3_srv.p);

  if (smooth)
  {
    pDevCtx->PSGetSamplers (0, 1, &pSampler0.p);
    pDevCtx->PSSetShader   (state.combine_ps.p, nullptr, 0);
    pDevCtx->PSSetSamplers (0, 1, &state.linear.p);
  }

  if (indexed)
    _D3D11_DrawIndexed_Original (pDevCtx, Count, StartLocation, BaseVertexLocation);
  else
    _D3D11_Draw_Original        (pDevCtx, Count, StartLocation);

  // Restore the game's state
  if (smooth)
  {
    pDevCtx->PSSetSamplers (0, 1, &pSampler0.p);
    pDevCtx->PSSetShader   (pPS.p, nullptr, 0);
  }

  if (reads)
    pDevCtx->PSSetShaderResources (0, 1, &pSRV0.p);

  if (writes)
  {
    pDevCtx->PSSetConstantBuffers (12, 1, &pPSCB12.p);
    pDevCtx->VSSetConstantBuffers (12, 1, &pVSCB12.p);
    pDevCtx->RSSetViewports       (num_viewports, viewports);
    pDevCtx->OMSetRenderTargets   (1, &pRTV.p, pDSV.p);
  }

  return true;
}
