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
// NieR:Automata - the draw log (part of the FAR plug-in)
//
//   FAR.Debug drawlog <frames>: every draw and compute dispatch of the next frames to a CSV
//     file, with its shaders, textures, targets, viewport and blend state.
//

#include <SpecialK/stdafx.h>

#include "game.h"


// FAR.Debug drawlog <frames>: every Draw / DrawIndexed / Dispatch of the next frames to
//   logs\far_drawlog.csv, with the bound shaders (Special K's CRC32C), texture 0, render target 0,
//     viewport and blend, to find the draws of one thing on screen (e.g. subtitle text).  A debugging aid.
//
//  The last columns name the textures themselves (srv0_res, rtv0_res), not their views, so the
//    passes that write a texture can be matched with those that read it; srvs lists the textures
//      in slots 0 to 7. Full-screen draws (at most 6 vertices or indices) and dispatches also get
//        the first 8 floats of constant buffer 12, where the game's post-processing passes keep
//          the size of their target; reading them waits for the GPU, so only those draws do.
//
//  dsv is the depth target as texture@WxH/array slice (the shadow cascades are drawn with
//    depth only), ib and vb0 the index and first vertex buffer with their offsets, to tell
//      the same mesh apart in different passes. FAR.Debug drawlog <frames> <slot> [<floats>]
//        also dumps that PS constant buffer of full-screen draws in ps_cbx (64 floats by default).
//
//  A dispatch has kind Dispatch, the thread groups in count, start and base, the compute shader
//    in ps (and its cb12 in ps_cb12), its textures in srv0 and srvs, and its first UAV in rtv0.
static volatile LONG far_drawlog_frames = 0;
static FILE*         far_drawlog        = nullptr;
static LONG          far_drawlog_frame  = 0;
static UINT          far_drawlog_n      = 0;
static UINT          far_drawlog_slot   = UINT_MAX; // a PS constant buffer to dump at full-screen draws
static UINT          far_drawlog_floats = 0;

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
SK_FAR_StartDrawLog (int frames, int cb_slot, int cb_floats)
{
  if (far_drawlog != nullptr)
    return "A draw log is already running";

  const std::wstring path = std::wstring (SK_GetConfigPath ()) + LR"(logs\far_drawlog.csv)";

  far_drawlog = _wfsopen (path.c_str (), L"w", _SH_DENYWR);

  if (far_drawlog == nullptr)
    return "Could not open logs\\far_drawlog.csv";

  fputs ( "frame,n,kind,count,start,base,topology,vs,ps,srv0,srv0_fmt,srv0_w,srv0_h,"
          "rtv0,rtv0_fmt,rtv0_w,rtv0_h,vp_x,vp_y,vp_w,vp_h,blend,src,dst,op,src_a,dst_a,write_mask,"
          "srv0_res,rtv0_res,srvs,vs_cb12,ps_cb12,dsv,ib,vb0,ps_cbx\n", far_drawlog );

  far_drawlog_slot   = (cb_slot >= 0 && cb_slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT) ? cb_slot : UINT_MAX;
  far_drawlog_floats = static_cast <UINT> (std::clamp (cb_floats, 1, 1024));

  far_drawlog_frame = 0;
  far_drawlog_n     = 0;
  InterlockedExchange (&far_drawlog_frames, std::max (1, std::min (frames, 30)));

  return std::format ("Logging the draws of the next {} frames to logs\\far_drawlog.csv", std::max (1, std::min (frames, 30)));
}

void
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

// The texture behind a view, with its size; nullptr if the view is not of a 2D texture
static ID3D11Resource*
SK_FAR_DrawLog_ViewTex (ID3D11View* view, UINT& w, UINT& h)
{
  w = h = 0;

  if (view == nullptr)
    return nullptr;

  SK_ComPtr <ID3D11Resource> res;
  view->GetResource (&res.p);

  SK_ComPtr <ID3D11Texture2D> tex;

  if (res.p == nullptr || FAILED (res->QueryInterface <ID3D11Texture2D> (&tex.p)))
    return res.p;

  D3D11_TEXTURE2D_DESC desc = { };
  tex->GetDesc (&desc);

  w = desc.Width;
  h = desc.Height;

  return res.p; // only compared and printed; the view keeps it alive
}

// The first 8 floats of a constant buffer, through a staging copy (waits for the GPU)
static std::string
SK_FAR_DrawLog_ReadCB (ID3D11DeviceContext* pDevCtx, ID3D11Buffer* pCB, UINT floats = 8)
{
  if (pCB == nullptr)
    return "";

  static SK_ComPtr <ID3D11Buffer> pStaging;

  if (pStaging.p == nullptr)
  {
    SK_ComPtr <ID3D11Device> pDev;
    pDevCtx->GetDevice (&pDev.p);

    D3D11_BUFFER_DESC desc = { };
    desc.ByteWidth      = 4096;
    desc.Usage          = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    if (pDev.p == nullptr || FAILED (pDev->CreateBuffer (&desc, nullptr, &pStaging.p)))
      return "?";
  }

  D3D11_BUFFER_DESC cb_desc = { };
  pCB->GetDesc (&cb_desc);

  const UINT bytes = std::min ({ cb_desc.ByteWidth, floats * 4, 4096U });
  D3D11_BOX  box   = { 0, 0, 0, bytes, 1, 1 };

  pDevCtx->CopySubresourceRegion (pStaging.p, 0, 0, 0, 0, pCB, 0, &box);

  D3D11_MAPPED_SUBRESOURCE mapped = { };

  if (FAILED (pDevCtx->Map (pStaging.p, 0, D3D11_MAP_READ, 0, &mapped)))
    return "?";

  float values [1024] = { };
  memcpy (values, mapped.pData, bytes);

  pDevCtx->Unmap (pStaging.p, 0);

  std::string out;

  for ( UINT i = 0 ; i < bytes / 4 ; ++i )
    out += std::format ("{}{:g}", i == 0 ? "" : " ", values [i]);

  return out;
}

// Slots 0 to 7 as slot:texture@WxH, separated by semicolons
static std::string
SK_FAR_DrawLog_SRVs (ID3D11ShaderResourceView* const* pSRVs)
{
  std::string out;

  for ( UINT i = 0 ; i < 8 ; ++i )
  {
    if (pSRVs [i] == nullptr)
      continue;

    UINT w, h;
    ID3D11Resource* res = SK_FAR_DrawLog_ViewTex (pSRVs [i], w, h);

    out += std::format ("{}{}:{:p}@{}x{}", out.empty () ? "" : ";", i, (void *)res, w, h);
  }

  return out;
}

void
SK_FAR_LogDraw (ID3D11DeviceContext* pDevCtx, const char* kind, UINT count, UINT start, INT base)
{
  if (far_drawlog == nullptr || ReadAcquire (&far_drawlog_frames) <= 0)
    return;

  SK_ComPtr <ID3D11VertexShader>       pVS;
  SK_ComPtr <ID3D11PixelShader>        pPS;
  SK_ComPtr <ID3D11ShaderResourceView> pSRVs [8];
  SK_ComPtr <ID3D11RenderTargetView>   pRTV;
  SK_ComPtr <ID3D11DepthStencilView>   pDSV;
  SK_ComPtr <ID3D11BlendState>         pBlend;
  SK_ComPtr <ID3D11Buffer>             pIB, pVB;
  DXGI_FORMAT                          ib_fmt   = DXGI_FORMAT_UNKNOWN;
  UINT                                 ib_off   = 0, vb_stride = 0, vb_off = 0;
  D3D11_PRIMITIVE_TOPOLOGY             topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  FLOAT                                factor [4];
  UINT                                 mask     = 0;

  pDevCtx->VSGetShader            (&pVS.p, nullptr, nullptr);
  pDevCtx->PSGetShader            (&pPS.p, nullptr, nullptr);
  pDevCtx->PSGetShaderResources   (0, 8, &pSRVs [0].p);
  pDevCtx->OMGetRenderTargets     (1, &pRTV.p, &pDSV.p);
  pDevCtx->IAGetIndexBuffer       (&pIB.p, &ib_fmt, &ib_off);
  pDevCtx->IAGetVertexBuffers     (0, 1, &pVB.p, &vb_stride, &vb_off);
  pDevCtx->OMGetBlendState        (&pBlend.p, factor, &mask);
  pDevCtx->IAGetPrimitiveTopology (&topology);

  ID3D11ShaderResourceView* srvs [8];
  for ( int i = 0 ; i < 8 ; ++i ) srvs [i] = pSRVs [i].p;

  UINT srv_w, srv_h, rtv_w, rtv_h;
  ID3D11Resource* srv_res = SK_FAR_DrawLog_ViewTex (srvs [0], srv_w, srv_h);
  ID3D11Resource* rtv_res = SK_FAR_DrawLog_ViewTex (pRTV.p,   rtv_w, rtv_h);

  // The depth target as texture@WxH, with the array slice it is a view of, if any
  UINT dsv_w, dsv_h;
  ID3D11Resource* dsv_res = SK_FAR_DrawLog_ViewTex (pDSV.p, dsv_w, dsv_h);

  D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc = { };
  if (pDSV.p != nullptr) pDSV->GetDesc (&dsv_desc);

  const UINT dsv_slice =
    (dsv_desc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DARRAY) ? dsv_desc.Texture2DArray.FirstArraySlice : 0;

  const std::string dsv = (dsv_res == nullptr) ? std::string ()
    : std::format ("{:p}@{}x{}/{}", (void *)dsv_res, dsv_w, dsv_h, dsv_slice);

  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = { };
  D3D11_RENDER_TARGET_VIEW_DESC   rtv_desc = { };
  if (srvs [0] != nullptr) srvs [0]->GetDesc (&srv_desc);
  if (pRTV.p   != nullptr) pRTV->GetDesc     (&rtv_desc);

  D3D11_BLEND_DESC blend = { };
  if (pBlend.p != nullptr) pBlend->GetDesc (&blend);
  const auto& rt0 = blend.RenderTarget [0];

  UINT           num_vp = 1;
  D3D11_VIEWPORT vp     = { };
  pDevCtx->RSGetViewports (&num_vp, &vp);

  std::string vs_cb12, ps_cb12, ps_cbx;

  if (count <= 6)
  {
    SK_ComPtr <ID3D11Buffer> pVSCB, pPSCB;
    pDevCtx->VSGetConstantBuffers (12, 1, &pVSCB.p);
    pDevCtx->PSGetConstantBuffers (12, 1, &pPSCB.p);

    vs_cb12 = SK_FAR_DrawLog_ReadCB (pDevCtx, pVSCB.p);
    ps_cb12 = SK_FAR_DrawLog_ReadCB (pDevCtx, pPSCB.p);

    if (far_drawlog_slot != UINT_MAX)
    {
      SK_ComPtr <ID3D11Buffer> pCBX;
      pDevCtx->PSGetConstantBuffers (far_drawlog_slot, 1, &pCBX.p);

      ps_cbx = SK_FAR_DrawLog_ReadCB (pDevCtx, pCBX.p, far_drawlog_floats);
    }
  }

  fprintf ( far_drawlog, "%ld,%u,%s,%u,%u,%d,%d,%08x,%08x,%p,%d,%u,%u,%p,%d,%u,%u,%.0f,%.0f,%.0f,%.0f,%d,%d,%d,%d,%d,%d,%x,%p,%p,%s,%s,%s,%s,%p:%u,%p:%u,%s\n",
              far_drawlog_frame, far_drawlog_n++, kind, count, start, base, (int)topology,
                SK_FAR_ShaderCrc (pVS.p), SK_FAR_ShaderCrc (pPS.p),
                  srvs [0], (int)srv_desc.Format, srv_w, srv_h,
                    pRTV.p, (int)rtv_desc.Format, rtv_w, rtv_h,
                      vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height,
                        (int)rt0.BlendEnable, (int)rt0.SrcBlend, (int)rt0.DestBlend, (int)rt0.BlendOp,
                          (int)rt0.SrcBlendAlpha, (int)rt0.DestBlendAlpha, (unsigned)rt0.RenderTargetWriteMask,
                            srv_res, rtv_res, SK_FAR_DrawLog_SRVs (srvs).c_str (), vs_cb12.c_str (), ps_cb12.c_str (),
                              dsv.c_str (), pIB.p, ib_off, pVB.p, vb_off, ps_cbx.c_str () );
}

void
SK_FAR_LogDispatch (ID3D11DeviceContext* pDevCtx, UINT x, UINT y, UINT z)
{
  if (far_drawlog == nullptr || ReadAcquire (&far_drawlog_frames) <= 0)
    return;

  SK_ComPtr <ID3D11ComputeShader>       pCS;
  SK_ComPtr <ID3D11ShaderResourceView>  pSRVs [8];
  SK_ComPtr <ID3D11UnorderedAccessView> pUAV;
  SK_ComPtr <ID3D11Buffer>              pCB;

  pDevCtx->CSGetShader               (&pCS.p, nullptr, nullptr);
  pDevCtx->CSGetShaderResources      (0, 8, &pSRVs [0].p);
  pDevCtx->CSGetUnorderedAccessViews (0, 1, &pUAV.p);
  pDevCtx->CSGetConstantBuffers      (12, 1, &pCB.p);

  ID3D11ShaderResourceView* srvs [8];
  for ( int i = 0 ; i < 8 ; ++i ) srvs [i] = pSRVs [i].p;

  UINT srv_w, srv_h, uav_w, uav_h;
  ID3D11Resource* srv_res = SK_FAR_DrawLog_ViewTex (srvs [0], srv_w, srv_h);
  ID3D11Resource* uav_res = SK_FAR_DrawLog_ViewTex (pUAV.p,   uav_w, uav_h);

  D3D11_SHADER_RESOURCE_VIEW_DESC  srv_desc = { };
  D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = { };
  if (srvs [0] != nullptr) srvs [0]->GetDesc (&srv_desc);
  if (pUAV.p   != nullptr) pUAV->GetDesc     (&uav_desc);

  const std::string cs_cb12 = SK_FAR_DrawLog_ReadCB (pDevCtx, pCB.p);

  fprintf ( far_drawlog, "%ld,%u,Dispatch,%u,%u,%u,0,00000000,%08x,%p,%d,%u,%u,%p,%d,%u,%u,0,0,0,0,0,0,0,0,0,0,0,%p,%p,%s,,%s,,,,\n",
              far_drawlog_frame, far_drawlog_n++, x, y, z,
                SK_FAR_ShaderCrc (pCS.p),
                  srvs [0], (int)srv_desc.Format, srv_w, srv_h,
                    pUAV.p, (int)uav_desc.Format, uav_w, uav_h,
                      srv_res, uav_res, SK_FAR_DrawLog_SRVs (srvs).c_str (), cs_cb12.c_str () );
}


// A draw log is being written
bool
SK_FAR_DrawLog_Active (void)
{
  return far_drawlog != nullptr;
}
