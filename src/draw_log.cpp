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
//   FAR.Debug drawlog <frames>: every draw of the next frames to a CSV file, with its shaders,
//     textures, targets, viewport and blend state.
//

#include <SpecialK/stdafx.h>

#include "game.h"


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

void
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


// A draw log is being written
bool
SK_FAR_DrawLog_Active (void)
{
  return far_drawlog != nullptr;
}
