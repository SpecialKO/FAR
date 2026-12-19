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
#include "perf_overlay.h"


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
//
//  rtvs is how many render targets the draw writes (the game's HDR passes after the tone map write
//    two: the SDR image and the HDR one), rtv1_fmt the second one's format.
//
//  FAR.Debug drawlog <frames> ps <crc> waits for a draw with that pixel shader (hexadecimal, as in
//    the ps column), and logs from it on: for draws that come seldom or briefly (a screen fade).
//      FAR.Debug drawlog stop ends a log, or the wait.
static volatile LONG far_drawlog_frames = 0;
static uint32_t      far_drawlog_wait   = 0; // a pixel shader to wait for before logging; 0: none
static LONG          far_drawlog_after  = 0; // the frames to log once it draws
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
SK_FAR_StopDrawLog (void)
{
  if (far_drawlog == nullptr)
    return "No draw log is running";

  InterlockedExchange (&far_drawlog_frames, 0);
  far_drawlog_wait = 0;

  fclose (far_drawlog);
  far_drawlog = nullptr;

  return "Draw log stopped";
}

std::string
SK_FAR_StartDrawLog (int frames, int cb_slot, int cb_floats, uint32_t wait_ps)
{
  if (far_drawlog != nullptr)
    return far_drawlog_wait != 0 ? std::format ("A draw log is waiting for pixel shader {:08x}", far_drawlog_wait)
                                 : "A draw log is already running";

  const std::wstring path = std::wstring (SK_GetConfigPath ()) + LR"(logs\far_drawlog.csv)";

  far_drawlog = _wfsopen (path.c_str (), L"w", _SH_DENYWR);

  if (far_drawlog == nullptr)
    return "Could not open logs\\far_drawlog.csv";

  fputs ( "frame,n,kind,count,start,base,topology,vs,ps,srv0,srv0_fmt,srv0_w,srv0_h,"
          "rtv0,rtv0_fmt,rtv0_w,rtv0_h,vp_x,vp_y,vp_w,vp_h,blend,src,dst,op,src_a,dst_a,write_mask,"
          "srv0_res,rtv0_res,srvs,vs_cb12,ps_cb12,dsv,ib,vb0,ps_cbx,rtvs,rtv1_fmt\n", far_drawlog );

  far_drawlog_slot   = (cb_slot >= 0 && cb_slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT) ? cb_slot : UINT_MAX;
  far_drawlog_floats = static_cast <UINT> (std::clamp (cb_floats, 1, 1024));

  far_drawlog_frame = 0;
  far_drawlog_n     = 0;

  const int n = std::max (1, std::min (frames, 30));

  if (wait_ps != 0)
  {
    far_drawlog_after = n;
    far_drawlog_wait  = wait_ps;

    return std::format ( "Waiting for a draw with pixel shader {:08x}, then logging {} frames to "
                         "logs\\far_drawlog.csv (FAR.Debug drawlog stop ends it)", wait_ps, n );
  }

  InterlockedExchange (&far_drawlog_frames, n);

  return std::format ("Logging the draws of the next {} frames to logs\\far_drawlog.csv", n);
}

void
SK_FAR_DrawLogEndFrame (void)
{
  if (far_drawlog == nullptr || far_drawlog_wait != 0)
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
SK_FAR_DrawLog_ViewTex (ID3D11View* view, UINT& w, UINT& h, UINT* mips = nullptr)
{
  w = h = 0;

  if (mips != nullptr)
     *mips = 0;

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

  if (mips != nullptr)
     *mips = desc.MipLevels;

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

// Slots 0 to 7 as slot:texture@WxH, separated by semicolons; /mN: a 2D texture with N mip levels
static std::string
SK_FAR_DrawLog_SRVs (ID3D11ShaderResourceView* const* pSRVs)
{
  std::string out;

  for ( UINT i = 0 ; i < 24 ; ++i )
  {
    if (pSRVs [i] == nullptr)
      continue;

    UINT w, h, mips;
    ID3D11Resource* res = SK_FAR_DrawLog_ViewTex (pSRVs [i], w, h, &mips);

    out += std::format ("{}{}:{:p}@{}x{}", out.empty () ? "" : ";", i, (void *)res, w, h);

    if (mips > 1)
      out += std::format ("/m{}", mips);
  }

  return out;
}

void
SK_FAR_LogDraw (ID3D11DeviceContext* pDevCtx, const char* kind, UINT count, UINT start, INT base)
{
  if (far_drawlog == nullptr)
    return;

  // Waiting for a pixel shader: the log starts at its first draw
  if (far_drawlog_wait != 0)
  {
    SK_ComPtr <ID3D11PixelShader> pWaitPS;
    pDevCtx->PSGetShader (&pWaitPS.p, nullptr, nullptr);

    if (SK_FAR_ShaderCrc (pWaitPS.p) != far_drawlog_wait)
      return;

    far_drawlog_wait = 0;
    InterlockedExchange (&far_drawlog_frames, far_drawlog_after);
  }

  if (ReadAcquire (&far_drawlog_frames) <= 0)
    return;

  SK_ComPtr <ID3D11VertexShader>       pVS;
  SK_ComPtr <ID3D11PixelShader>        pPS;
  SK_ComPtr <ID3D11ShaderResourceView> pSRVs [24];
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
  pDevCtx->PSGetShaderResources   (0, 24, &pSRVs [0].p);
  pDevCtx->OMGetRenderTargets     (1, &pRTV.p, &pDSV.p);

  // How many render targets it writes, and the second one's format
  SK_ComPtr <ID3D11RenderTargetView> pRTVs [D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
  pDevCtx->OMGetRenderTargets (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, &pRTVs [0].p, nullptr);

  UINT rtvs = 0;
  for ( const auto& rtv : pRTVs ) rtvs += (rtv.p != nullptr) ? 1 : 0;

  D3D11_RENDER_TARGET_VIEW_DESC rtv1_desc = { };
  if (pRTVs [1].p != nullptr) pRTVs [1]->GetDesc (&rtv1_desc);
  pDevCtx->IAGetIndexBuffer       (&pIB.p, &ib_fmt, &ib_off);
  pDevCtx->IAGetVertexBuffers     (0, 1, &pVB.p, &vb_stride, &vb_off);
  pDevCtx->OMGetBlendState        (&pBlend.p, factor, &mask);
  pDevCtx->IAGetPrimitiveTopology (&topology);

  ID3D11ShaderResourceView* srvs [24];
  for ( int i = 0 ; i < 24 ; ++i ) srvs [i] = pSRVs [i].p;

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

  fprintf ( far_drawlog, "%ld,%u,%s,%u,%u,%d,%d,%08x,%08x,%p,%d,%u,%u,%p,%d,%u,%u,%.0f,%.0f,%.0f,%.0f,%d,%d,%d,%d,%d,%d,%x,%p,%p,%s,%s,%s,%s,%p:%u,%p:%u,%s,%u,%d\n",
              far_drawlog_frame, far_drawlog_n++, kind, count, start, base, (int)topology,
                SK_FAR_ShaderCrc (pVS.p), SK_FAR_ShaderCrc (pPS.p),
                  srvs [0], (int)srv_desc.Format, srv_w, srv_h,
                    pRTV.p, (int)rtv_desc.Format, rtv_w, rtv_h,
                      vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height,
                        (int)rt0.BlendEnable, (int)rt0.SrcBlend, (int)rt0.DestBlend, (int)rt0.BlendOp,
                          (int)rt0.SrcBlendAlpha, (int)rt0.DestBlendAlpha, (unsigned)rt0.RenderTargetWriteMask,
                            srv_res, rtv_res, SK_FAR_DrawLog_SRVs (srvs).c_str (), vs_cb12.c_str (), ps_cb12.c_str (),
                              dsv.c_str (), pIB.p, ib_off, pVB.p, vb_off, ps_cbx.c_str (),
                                rtvs, (int)rtv1_desc.Format );
}

void
SK_FAR_LogDispatch (ID3D11DeviceContext* pDevCtx, UINT x, UINT y, UINT z)
{
  if (far_drawlog == nullptr || far_drawlog_wait != 0 || ReadAcquire (&far_drawlog_frames) <= 0)
    return;

  SK_ComPtr <ID3D11ComputeShader>       pCS;
  SK_ComPtr <ID3D11ShaderResourceView>  pSRVs [24];
  SK_ComPtr <ID3D11UnorderedAccessView> pUAV;
  SK_ComPtr <ID3D11Buffer>              pCB;

  pDevCtx->CSGetShader               (&pCS.p, nullptr, nullptr);
  pDevCtx->CSGetShaderResources      (0, 24, &pSRVs [0].p);
  pDevCtx->CSGetUnorderedAccessViews (0, 1, &pUAV.p);
  pDevCtx->CSGetConstantBuffers      (12, 1, &pCB.p);

  ID3D11ShaderResourceView* srvs [24];
  for ( int i = 0 ; i < 24 ; ++i ) srvs [i] = pSRVs [i].p;

  UINT srv_w, srv_h, uav_w, uav_h;
  ID3D11Resource* srv_res = SK_FAR_DrawLog_ViewTex (srvs [0], srv_w, srv_h);
  ID3D11Resource* uav_res = SK_FAR_DrawLog_ViewTex (pUAV.p,   uav_w, uav_h);

  D3D11_SHADER_RESOURCE_VIEW_DESC  srv_desc = { };
  D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = { };
  if (srvs [0] != nullptr) srvs [0]->GetDesc (&srv_desc);
  if (pUAV.p   != nullptr) pUAV->GetDesc     (&uav_desc);

  const std::string cs_cb12 = SK_FAR_DrawLog_ReadCB (pDevCtx, pCB.p);

  fprintf ( far_drawlog, "%ld,%u,Dispatch,%u,%u,%u,0,00000000,%08x,%p,%d,%u,%u,%p,%d,%u,%u,0,0,0,0,0,0,0,0,0,0,0,%p,%p,%s,,%s,,,,,,\n",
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


// FAR.Debug gputime [<frames>]: how long the GPU spends on each draw and dispatch of the next
//   frames (1 to 30, default 8), to logs\far_gputime.csv.  Timestamp queries go before and after
//     every draw and dispatch that FAR sees and at the end of each frame, inside one disjoint
//       query per frame.  "us" is a draw's own time (with the draws FAR adds in its place), and
//         "after_us" the time from its end to the next draw's start: the clears, copies and
//           instanced draws that the game issues in between.  Those calls get rows of their own
//             too (far_gputime_calls below), and marks split the time between draws further:
//               "Present" (after the present returns),
//               "OMSetRenderTargets" (a change of targets; count: render targets, then the first
//                 or else the depth target) and "ResolveSubresource"; a mark's "us" runs to the
//                   next draw or mark.  The "start" row covers the frame's work before its first
//                     draw or mark (the present among it), and the "frame" row the whole frame.
//
//  Nothing waits for the GPU while frames are timed: each frame's queries are read at the end
//    of a later frame, once the GPU has done them.  Each row has the shaders (Special K's
//      CRC32C), render target (a dispatch: its first UAV) and viewport, as the draw log does,
//        to tell the draws apart and match them to a draw log of the same scene.
//
//  Two timestamps around each of thousands of small draws (a shadow pass) slow the frame and
//    the draws themselves, so their times are no good, and neither is the frame's.  FAR.Debug
//      gputime <frames> passes times passes instead: only the marks (a change of render
//        targets, the present) and dispatches get timestamps, and the draws and other calls
//          until the next mark are counted into the mark's row ("draws", "calls"), which takes
//            the shaders of its first draw; draws after a dispatch, with no mark between, get a
//              row of their own ("Draws").  About 200 timestamps a frame instead of 10,000.
struct far_gputime_draw_s
{
  const char*     kind;
  UINT            count;
  uint32_t        vs, ps;     // a dispatch: no vs, its compute shader as ps
  int             rt_fmt;
  UINT            rt_w, rt_h;
  float           vp_w, vp_h;
  ID3D11Resource* rt;         // only printed, to match the draw log's rtv0_res
  size_t          before;     // its timestamps in the frame's stamps
  size_t          after;      //   (SIZE_MAX: not timed)
  LONGLONG        qpc;        // when the CPU made the call
  LONGLONG        qpc_end;    //   and when it returned (0: not known)
  bool            pass  = false; // a mark: in passes mode, the draws up to the next row are its own
  UINT            draws = 0;     //   the draws counted into it
  UINT            calls = 0;     //   and the other calls (clears, copies, instanced draws, ...)
};

struct far_gputime_frame_s
{
  SK_ComPtr <ID3D11Query>               disjoint;
  std::vector <SK_ComPtr <ID3D11Query>> stamps;  // the frame's start, two per draw, the frame's end
  std::vector <far_gputime_draw_s>      draws;
  LONGLONG                              qpc    = 0; // when the CPU started the frame
  size_t                                end    = SIZE_MAX;
  bool                                  open   = false; // the last draw's start is timed, its end not yet
  LONG                                  number = 0;
  UINT                                  waited = 0;
  uint64_t                              frame  = 0; // SK_GetFramesDrawn () when it ended (the overlay's)
};

static volatile LONG                                      far_gputime_asked  = 0;  // frames asked for; 0 again when done
static LONG                                               far_gputime_left   = 0;  // frames still to start
static LONG                                               far_gputime_number = 0;
static FILE*                                              far_gputime_file   = nullptr;
static SK_ComPtr <ID3D11DeviceContext>                    far_gputime_ctx;         // the immediate context, from a draw
static std::unique_ptr <far_gputime_frame_s>              far_gputime_cur;         // the frame being timed
static std::deque <std::unique_ptr <far_gputime_frame_s>> far_gputime_waiting;     // timed, results not read yet
static std::vector <SK_ComPtr <ID3D11Query>>              far_gputime_spare;       // timestamp queries to use again
static bool                                               far_gputime_passes = false; // times only marks and dispatches
static uint32_t                                           far_gputime_skip_vs = 0;    // instanced draws with this vertex shader are skipped while timing
static int                                                far_gputime_skip_vp = -1;   // only in this quarter of the target (right half +1, bottom half +2), -1: anywhere

// The performance overlay (perf_overlay.cpp): while it is on, every frame is timed by pass (no
//   CSV, none of the context's methods taken) and each frame the GPU has done goes to it
static volatile bool                                      far_gputime_live      = false;
static bool                                               far_gputime_live_want = false;
static std::vector <std::unique_ptr <far_gputime_frame_s>> far_gputime_live_spare;    // frames (and their disjoint queries) to use again
static std::vector <far_perf_row_s>                       far_gputime_live_rows;

void
SK_FAR_GPUTime_SetLive (bool on)
{
  far_gputime_live_want = on;
}

// gputime skipvs <crc> [<quarter>] / skipvs off: the timed frames skip the game's instanced draws with
//   that vertex shader, only in that quarter of the target if given (a shadow cascade of the atlas), to
//     measure what they cost, by the time with and without them
std::string
SK_FAR_GPUTime_SkipVS (const std::string& crc, const std::string& quarter)
{
  far_gputime_skip_vs = (crc.empty () || crc == "off") ? 0 : strtoul (crc.c_str (), nullptr, 16);
  far_gputime_skip_vp = quarter.empty () ? -1 : atoi (quarter.c_str ());

  return far_gputime_skip_vs == 0 ? std::string ("Timed frames skip no draws")
                                  : std::format ("Timed frames skip instanced draws with vertex shader {:08x}",
                                                   far_gputime_skip_vs);
}

std::string
SK_FAR_StartGPUTime (int frames, bool passes)
{
  frames = std::clamp (frames, 1, 30);

  if (far_gputime_live || far_gputime_live_want)
    return "The performance overlay times the GPU's passes now: turn it off first";

  if (ReadAcquire (&far_gputime_asked) != 0)
    return "GPU times are already being taken";

  far_gputime_passes = passes;

  if (InterlockedCompareExchange (&far_gputime_asked, frames, 0) != 0)
    return "GPU times are already being taken";

  return std::format ( "Timing the GPU's work {}in the next {} frames to logs\\far_gputime.csv",
                         passes ? "by pass " : "", frames );
}

bool
SK_FAR_GPUTime_Active (void)
{
  return far_gputime_live || ReadAcquire (&far_gputime_asked) > 0;
}

// A timestamp at this point of the frame being timed; its index in the frame's stamps, or SIZE_MAX
static size_t
SK_FAR_GPUTime_Stamp (void)
{
  SK_ComPtr <ID3D11Query> query;

  if (! far_gputime_spare.empty ())
  {
    query = far_gputime_spare.back ();
    far_gputime_spare.pop_back ();
  }

  else
  {
    SK_ComPtr <ID3D11Device> pDev;
    far_gputime_ctx->GetDevice (&pDev.p);

    const D3D11_QUERY_DESC desc = { D3D11_QUERY_TIMESTAMP, 0 };

    if (pDev.p == nullptr || FAILED (pDev->CreateQuery (&desc, &query.p)))
      return SIZE_MAX;
  }

  far_gputime_ctx->End (query.p);
  far_gputime_cur->stamps.push_back (query);

  return far_gputime_cur->stamps.size () - 1;
}

// Draws and dispatches on contexts other than the timed one (deferred ones, other devices'),
//   counted while timing: written as "context" rows at the end of the CSV
struct far_gputime_other_s
{
  ID3D11DeviceContext* ctx;
  void*                vtable;
  ID3D11Device*        device;     // not held: only printed
  int                  type;       // D3D11_DEVICE_CONTEXT_TYPE
  DWORD                thread;
  LONG                 draws, dispatches;
};

static far_gputime_other_s far_gputime_others [8] = { };
static std::mutex          far_gputime_others_lock;

static void
SK_FAR_GPUTime_OtherContext (ID3D11DeviceContext* pDevCtx, const char* kind)
{
  std::scoped_lock lock (far_gputime_others_lock);

  for ( auto& other : far_gputime_others )
  {
    if (other.ctx == nullptr)
    {
      SK_ComPtr <ID3D11Device> pDev;
      pDevCtx->GetDevice (&pDev.p);

      other.ctx    = pDevCtx;
      other.vtable = *reinterpret_cast <void **> (pDevCtx);
      other.device = pDev.p;
      other.type   = static_cast <int> (pDevCtx->GetType ());
      other.thread = GetCurrentThreadId ();
    }

    if (other.ctx == pDevCtx)
    {
      if (strcmp (kind, "Dispatch") == 0) ++other.dispatches;
      else                                ++other.draws;

      return;
    }
  }
}

// The calls between the game's Map for reading and the next timed row end there (below)
namespace far_gputime_calls { static void window_close (void); static void retake (void); }

// Before a draw or dispatch (kind "Dispatch"): its first timestamp, with what it draws
void
SK_FAR_GPUTime_Draw (ID3D11DeviceContext* pDevCtx, const char* kind, UINT count)
{
  // Not timing yet: the immediate context for the frames to come
  if (far_gputime_cur == nullptr)
  {
    if ( far_gputime_ctx.p == nullptr &&
         pDevCtx->GetType () == D3D11_DEVICE_CONTEXT_IMMEDIATE )
      far_gputime_ctx = pDevCtx;

    return;
  }

  if (pDevCtx != far_gputime_ctx.p)
  {
    SK_FAR_GPUTime_OtherContext (pDevCtx, kind);
    return;
  }

  // Passes: a draw is counted into the mark before it (dispatches are still timed)
  if (far_gputime_passes && strcmp (kind, "Dispatch") != 0)
  {
    auto& draws = far_gputime_cur->draws;

    if (draws.empty () || ! draws.back ().pass)
    {
      SK_ComPtr <ID3D11RenderTargetView> pRTV;
      SK_ComPtr <ID3D11DepthStencilView> pDSV;
      pDevCtx->OMGetRenderTargets (1, &pRTV.p, &pDSV.p);

      SK_FAR_GPUTime_Mark (pDevCtx, "Draws", 0, pRTV.p, pDSV.p);

      if (draws.empty () || ! draws.back ().pass)
        return;
    }

    auto& pass = draws.back ();

    if (pass.draws++ == 0)
    {
      SK_ComPtr <ID3D11VertexShader> pVS;
      SK_ComPtr <ID3D11PixelShader>  pPS;

      pDevCtx->VSGetShader (&pVS.p, nullptr, nullptr);
      pDevCtx->PSGetShader (&pPS.p, nullptr, nullptr);

      pass.vs = SK_FAR_ShaderCrc (pVS.p);
      pass.ps = SK_FAR_ShaderCrc (pPS.p);

      UINT           num_vp = 1;
      D3D11_VIEWPORT vp     = { };
      pDevCtx->RSGetViewports (&num_vp, &vp);

      pass.vp_w = vp.Width;
      pass.vp_h = vp.Height;
    }

    return;
  }

  far_gputime_calls::retake       ();
  far_gputime_calls::window_close ();

  const size_t before = SK_FAR_GPUTime_Stamp ();

  if (before == SIZE_MAX)
    return;

  far_gputime_draw_s draw = { kind, count };

  draw.before = before;
  draw.after  = SIZE_MAX;
  draw.qpc    = SK_QueryPerf ().QuadPart;

  if (strcmp (kind, "Dispatch") == 0)
  {
    SK_ComPtr <ID3D11ComputeShader>       pCS;
    SK_ComPtr <ID3D11UnorderedAccessView> pUAV;

    pDevCtx->CSGetShader               (&pCS.p, nullptr, nullptr);
    pDevCtx->CSGetUnorderedAccessViews (0, 1, &pUAV.p);

    D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = { };
    if (pUAV.p != nullptr) pUAV->GetDesc (&uav_desc);

    draw.ps     = SK_FAR_ShaderCrc (pCS.p);
    draw.rt     = SK_FAR_DrawLog_ViewTex (pUAV.p, draw.rt_w, draw.rt_h);
    draw.rt_fmt = static_cast <int> (uav_desc.Format);
  }

  else
  {
    SK_ComPtr <ID3D11VertexShader>     pVS;
    SK_ComPtr <ID3D11PixelShader>      pPS;
    SK_ComPtr <ID3D11RenderTargetView> pRTV;

    pDevCtx->VSGetShader        (&pVS.p, nullptr, nullptr);
    pDevCtx->PSGetShader        (&pPS.p, nullptr, nullptr);
    pDevCtx->OMGetRenderTargets (1, &pRTV.p, nullptr);

    D3D11_RENDER_TARGET_VIEW_DESC rtv_desc = { };
    if (pRTV.p != nullptr) pRTV->GetDesc (&rtv_desc);

    UINT           num_vp = 1;
    D3D11_VIEWPORT vp     = { };
    pDevCtx->RSGetViewports (&num_vp, &vp);

    draw.vs     = SK_FAR_ShaderCrc (pVS.p);
    draw.ps     = SK_FAR_ShaderCrc (pPS.p);
    draw.rt     = SK_FAR_DrawLog_ViewTex (pRTV.p, draw.rt_w, draw.rt_h);
    draw.rt_fmt = static_cast <int> (rtv_desc.Format);
    draw.vp_w   = vp.Width;
    draw.vp_h   = vp.Height;
  }

  far_gputime_cur->draws.push_back (draw);
  far_gputime_cur->open = true;
}

// After a draw or dispatch that SK_FAR_GPUTime_Draw timed: its second timestamp
void
SK_FAR_GPUTime_DrawDone (ID3D11DeviceContext* pDevCtx)
{
  if (far_gputime_cur == nullptr || (! far_gputime_cur->open) || pDevCtx != far_gputime_ctx.p)
    return;

  far_gputime_cur->open                  = false;
  far_gputime_cur->draws.back ().after   = SK_FAR_GPUTime_Stamp ();
  far_gputime_cur->draws.back ().qpc_end = SK_QueryPerf ().QuadPart;
}

// The resource behind a view, or nullptr
static ID3D11Resource*
SK_FAR_GPUTime_ViewRes (ID3D11View* pView)
{
  if (pView == nullptr)
    return nullptr;

  SK_ComPtr <ID3D11Resource> res;
  pView->GetResource (&res.p);

  return res.p; // the view keeps it alive
}

// A row with no shaders (kind: what happens there), with the resource it is about: a texture's
//   size and format, a buffer's size in bytes as rt_w.  Its first timestamp; false if not timed:
//     not timing, another context (pDevCtx nullptr: the immediate one), or inside a draw, whose
//       own calls would split its time.
static bool
SK_FAR_GPUTime_Record ( ID3D11DeviceContext* pDevCtx, const char* kind, UINT count,
                        ID3D11Resource*      pRes )
{
  if ( far_gputime_cur == nullptr || far_gputime_cur->open ||
       (pDevCtx != nullptr && pDevCtx != far_gputime_ctx.p) )
    return false;

  far_gputime_calls::retake       ();
  far_gputime_calls::window_close ();

  const size_t before = SK_FAR_GPUTime_Stamp ();

  if (before == SIZE_MAX)
    return false;

  far_gputime_draw_s row = { kind, count };

  row.before = before;
  row.after  = SIZE_MAX;
  row.rt     = pRes;
  row.qpc    = SK_QueryPerf ().QuadPart;

  if (pRes != nullptr)
  {
    D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    pRes->GetType (&dim);

    if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
    {
      D3D11_TEXTURE2D_DESC desc = { };
      static_cast <ID3D11Texture2D *> (pRes)->GetDesc (&desc);

      row.rt_w   = desc.Width;
      row.rt_h   = desc.Height;
      row.rt_fmt = static_cast <int> (desc.Format);
    }

    else if (dim == D3D11_RESOURCE_DIMENSION_BUFFER)
    {
      D3D11_BUFFER_DESC desc = { };
      static_cast <ID3D11Buffer *> (pRes)->GetDesc (&desc);

      row.rt_w = desc.ByteWidth;
    }
  }

  far_gputime_cur->draws.push_back (row);

  return true;
}

// A point of the frame between draws (kind: what happens there, e.g. the present or a change of
//   render targets, with the first target or else the depth target in the row): its timestamp.
//     Its time runs to the next draw or mark, so work after it that FAR does not time shows in
//       that row.
void
SK_FAR_GPUTime_Mark ( ID3D11DeviceContext*    pDevCtx, const char* kind, UINT count,
                      ID3D11RenderTargetView* pRTV,    ID3D11DepthStencilView* pDSV )
{
  if ( SK_FAR_GPUTime_Record ( pDevCtx, kind, count,
                               SK_FAR_GPUTime_ViewRes (pRTV != nullptr ? static_cast <ID3D11View *> (pRTV)
                                                                       : static_cast <ID3D11View *> (pDSV)) ) )
    far_gputime_cur->draws.back ().pass = true;
}


// The immediate context's calls that make GPU work but raise no Special K event (clears, copies,
//   updates, instanced and indirect draws, mips) are timed as draws too: while frames are timed,
//     FAR's functions below take their slots in the context's method table, time the call and
//       call what was there.  The slots go back when the timing ends, and when FAR unloads.
//         Special K hooks these methods by detouring the functions themselves, so its hooks still
//           run.  Map, GetData and Flush, which make no GPU work but can make the CPU wait for the
//             GPU, get rows too (only the game's own calls).
namespace far_gputime_calls
{
  constexpr UINT max_slots = 134; // ID3D11DeviceContext1's last, DiscardView1

  static void** table      = nullptr;
  static bool   has_ctx1   = false; // the table goes on with ID3D11DeviceContext1's methods
  static void*  orig [max_slots] = { };

  // Calls to each slot while installed: on any context, on the timed one, timed
  static const char* names [max_slots] = { };
  static LONG        calls [max_slots] = { }, on_ctx [max_slots] = { }, timed_calls [max_slots] = { };

  template <class T>
  static T original (UINT slot) { return reinterpret_cast <T> (orig [slot]); }

  // Before the call; true if it is timed and needs its end
  static bool
  start_call (UINT slot, ID3D11DeviceContext* This, const char* kind, UINT count, ID3D11Resource* pRes)
  {
    names [slot] = kind;
    InterlockedIncrement (&calls [slot]);

    if (This == far_gputime_ctx.p)
      InterlockedIncrement (&on_ctx [slot]);

    // Passes: counted into the mark before it
    if (far_gputime_passes)
    {
      if ( This == far_gputime_ctx.p && far_gputime_cur != nullptr &&
           (! far_gputime_cur->draws.empty ()) && far_gputime_cur->draws.back ().pass )
        ++far_gputime_cur->draws.back ().calls;

      return false;
    }

    if (! SK_FAR_GPUTime_Record (This, kind, count, pRes))
      return false;

    // Instanced and indirect draws: their shaders and viewport too, as the draws Special K reports
    if (slot == 20 || slot == 21 || slot == 38 || slot == 39 || slot == 40)
    {
      SK_ComPtr <ID3D11VertexShader> pVS;
      SK_ComPtr <ID3D11PixelShader>  pPS;

      This->VSGetShader (&pVS.p, nullptr, nullptr);
      This->PSGetShader (&pPS.p, nullptr, nullptr);

      UINT           num_vp = 1;
      D3D11_VIEWPORT vp     = { };
      This->RSGetViewports (&num_vp, &vp);

      auto& row = far_gputime_cur->draws.back ();

      row.vs   = SK_FAR_ShaderCrc (pVS.p);
      row.ps   = SK_FAR_ShaderCrc (pPS.p);
      row.vp_w = vp.Width;
      row.vp_h = vp.Height;
    }

    InterlockedIncrement (&timed_calls [slot]);
    far_gputime_cur->open = true;

    return true;
  }

  // The counts, as rows of the CSV ("calls": slot, then on any context, on the timed one, timed)
  static void
  write_counts (FILE* file)
  {
    for ( UINT slot = 0 ; slot < max_slots ; ++slot )
    {
      if (names [slot] != nullptr)
        fprintf (file, ",%u,calls,%ld,,,,,,,,,%ld,%ld,,,\n", slot, calls [slot], on_ctx [slot], timed_calls [slot]);

      names [slot] = nullptr;
      calls [slot] = on_ctx [slot] = timed_calls [slot] = 0;
    }
  }

  static void
  end_call (ID3D11DeviceContext* This, bool timed)
  {
    if (timed)
      SK_FAR_GPUTime_DrawDone (This);
  }

  // Every other method of the context's table (0) and the device's (1) while frames are timed: a
  //   stub counts its calls, keeps the last object it was called on and jumps on to the method.
  //     The calls between the game's Map for reading on the timed context and the next timed row
  //       are summed up in "window" rows; all calls in "method" rows.
  struct gen_slot_s { volatile LONG64 count; void* last_this; void* orig; };

  constexpr UINT gen_tables    = 2;
  constexpr UINT gen_dev_slots = 43; // ID3D11Device's methods

  struct gen_block_s
  {
    uint8_t    code [gen_tables][max_slots][32];
    gen_slot_s data [gen_tables][max_slots];
  };

  static gen_block_s* gen                   = nullptr; // kept once made: a call may still be in a stub
  static void**       gen_vtbl  [gen_tables] = { };
  static UINT         gen_last  [gen_tables] = { };

  static LONG64       win_start [gen_tables][max_slots] = { };
  static LONG64       win_sum   [gen_tables][max_slots] = { };
  static void*        win_this  [gen_tables][max_slots] = { };
  static LONG         win_count = 0;
  static bool         win_open  = false;

  static void
  window_start (void)
  {
    if (gen == nullptr)
      return;

    for ( UINT t = 0 ; t < gen_tables ; ++t )
      for ( UINT slot = 0 ; slot < max_slots ; ++slot )
        win_start [t][slot] = gen->data [t][slot].count;

    win_open = true;
  }

  static void
  window_close (void)
  {
    if (! win_open)
      return;

    for ( UINT t = 0 ; t < gen_tables ; ++t )
      for ( UINT slot = 0 ; slot < max_slots ; ++slot )
      {
        const LONG64 n = gen->data [t][slot].count - win_start [t][slot];

        if (n > 0)
        {
          win_sum  [t][slot] += n;
          win_this [t][slot]  = gen->data [t][slot].last_this;
        }
      }

    ++win_count;
    win_open = false;
  }

  // "method": table (ctx, dev), slot, calls, the last object; "window": the same for the calls
  //   between the Map for reading and the next timed row, and how many such windows there were
  static void
  write_methods (FILE* file)
  {
    if (gen == nullptr)
      return;

    for ( UINT t = 0 ; t < gen_tables ; ++t )
      for ( UINT slot = 0 ; slot < max_slots ; ++slot )
      {
        if (gen->data [t][slot].count > 0)
          fprintf (file, "-,%s,method,%u,%lld,%p,,,,,,,,,,,\n", t == 0 ? "ctx" : "dev", slot,
                     gen->data [t][slot].count, gen->data [t][slot].last_this);

        if (win_sum [t][slot] > 0)
          fprintf (file, "-,%s,window,%u,%lld,%p,%ld,,,,,,,,,,\n", t == 0 ? "ctx" : "dev", slot,
                     win_sum [t][slot], win_this [t][slot], win_count);

        win_sum [t][slot] = 0;
      }

    win_count = 0;
    win_open  = false;
  }

  static void STDMETHODCALLTYPE
  DrawIndexedInstanced (ID3D11DeviceContext* This, UINT IndexCountPerInstance, UINT InstanceCount,
                        UINT StartIndexLocation, INT BaseVertexLocation, UINT StartInstanceLocation)
  {
    // (gputime skipvs)
    if (far_gputime_skip_vs != 0 && This == far_gputime_ctx.p)
    {
      SK_ComPtr <ID3D11VertexShader> pVS;
      This->VSGetShader (&pVS.p, nullptr, nullptr);

      UINT           num_vp = 1;
      D3D11_VIEWPORT vp     = { };
      This->RSGetViewports (&num_vp, &vp);

      const int quarter = (vp.TopLeftX > 0.0f ? 1 : 0) + (vp.TopLeftY > 0.0f ? 2 : 0);

      if ( SK_FAR_ShaderCrc (pVS.p) == far_gputime_skip_vs &&
           (far_gputime_skip_vp < 0 || far_gputime_skip_vp == quarter) )
        return;
    }

    const bool timed = start_call (20, This, "DrawIndexedInstanced", IndexCountPerInstance * InstanceCount, nullptr);
    original <decltype (&DrawIndexedInstanced)> (20) (This, IndexCountPerInstance, InstanceCount,
                                                        StartIndexLocation, BaseVertexLocation, StartInstanceLocation);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  DrawInstanced (ID3D11DeviceContext* This, UINT VertexCountPerInstance, UINT InstanceCount,
                 UINT StartVertexLocation, UINT StartInstanceLocation)
  {
    const bool timed = start_call (21, This, "DrawInstanced", VertexCountPerInstance * InstanceCount, nullptr);
    original <decltype (&DrawInstanced)> (21) (This, VertexCountPerInstance, InstanceCount,
                                                 StartVertexLocation, StartInstanceLocation);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  OMSetRenderTargetsAndUnorderedAccessViews (ID3D11DeviceContext* This, UINT NumRTVs,
                                             ID3D11RenderTargetView* const* ppRenderTargetViews,
                                             ID3D11DepthStencilView* pDepthStencilView, UINT UAVStartSlot,
                                             UINT NumUAVs, ID3D11UnorderedAccessView* const* ppUnorderedAccessViews,
                                             const UINT* pUAVInitialCounts)
  {
    names [34] = "OMSetRenderTargetsAndUnorderedAccessViews";
    InterlockedIncrement (&calls [34]);

    // Only a change of targets, as OMSetRenderTargets: a mark
    if (NumRTVs != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL)
      SK_FAR_GPUTime_Mark ( This, "OMSetRenderTargetsAndUnorderedAccessViews", NumRTVs,
                              (NumRTVs > 0 && ppRenderTargetViews != nullptr) ? ppRenderTargetViews [0] : nullptr,
                                pDepthStencilView );

    original <decltype (&OMSetRenderTargetsAndUnorderedAccessViews)> (34) (This, NumRTVs, ppRenderTargetViews,
                                                                             pDepthStencilView, UAVStartSlot, NumUAVs,
                                                                               ppUnorderedAccessViews, pUAVInitialCounts);
  }

  static void STDMETHODCALLTYPE
  DrawAuto (ID3D11DeviceContext* This)
  {
    const bool timed = start_call (38, This, "DrawAuto", 0, nullptr);
    original <decltype (&DrawAuto)> (38) (This);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  DrawIndexedInstancedIndirect (ID3D11DeviceContext* This, ID3D11Buffer* pBufferForArgs, UINT AlignedByteOffsetForArgs)
  {
    const bool timed = start_call (39, This, "DrawIndexedInstancedIndirect", 0, nullptr);
    original <decltype (&DrawIndexedInstancedIndirect)> (39) (This, pBufferForArgs, AlignedByteOffsetForArgs);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  DrawInstancedIndirect (ID3D11DeviceContext* This, ID3D11Buffer* pBufferForArgs, UINT AlignedByteOffsetForArgs)
  {
    const bool timed = start_call (40, This, "DrawInstancedIndirect", 0, nullptr);
    original <decltype (&DrawInstancedIndirect)> (40) (This, pBufferForArgs, AlignedByteOffsetForArgs);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  DispatchIndirect (ID3D11DeviceContext* This, ID3D11Buffer* pBufferForArgs, UINT AlignedByteOffsetForArgs)
  {
    const bool timed = start_call (42, This, "DispatchIndirect", 0, nullptr);
    original <decltype (&DispatchIndirect)> (42) (This, pBufferForArgs, AlignedByteOffsetForArgs);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  CopySubresourceRegion (ID3D11DeviceContext* This, ID3D11Resource* pDstResource, UINT DstSubresource,
                         UINT DstX, UINT DstY, UINT DstZ, ID3D11Resource* pSrcResource, UINT SrcSubresource,
                         const D3D11_BOX* pSrcBox)
  {
    const bool timed = start_call (46, This, "CopySubresourceRegion", DstSubresource, pDstResource);
    original <decltype (&CopySubresourceRegion)> (46) (This, pDstResource, DstSubresource, DstX, DstY, DstZ,
                                                         pSrcResource, SrcSubresource, pSrcBox);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  CopyResource (ID3D11DeviceContext* This, ID3D11Resource* pDstResource, ID3D11Resource* pSrcResource)
  {
    const bool timed = start_call (47, This, "CopyResource", 0, pDstResource);
    original <decltype (&CopyResource)> (47) (This, pDstResource, pSrcResource);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  UpdateSubresource (ID3D11DeviceContext* This, ID3D11Resource* pDstResource, UINT DstSubresource,
                     const D3D11_BOX* pDstBox, const void* pSrcData, UINT SrcRowPitch, UINT SrcDepthPitch)
  {
    const bool timed = start_call (48, This, "UpdateSubresource", DstSubresource, pDstResource);

    // A buffer's update: count the caller (offset in the game's exe), vs / ps a hash of the data,
    //   rt_fmt the usage, rt_h the bytes updated, vp_w the end of the data that is not zero, vp_h
    //     the bind flags
    if (timed && pSrcData != nullptr && pDstResource != nullptr)
    {
      D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
      pDstResource->GetType (&dim);

      if (dim == D3D11_RESOURCE_DIMENSION_BUFFER)
      {
        D3D11_BUFFER_DESC desc = { };
        static_cast <ID3D11Buffer *> (pDstResource)->GetDesc (&desc);

        const UINT bytes = pDstBox != nullptr ? pDstBox->right - pDstBox->left : desc.ByteWidth;

        const auto* words = static_cast <const uint64_t *> (pSrcData);
        const UINT  count = bytes / 8;

        uint64_t hash = 14695981039346656037ULL;
        UINT     used = 0;

        for ( UINT i = 0 ; i < count ; ++i )
        {
          hash = (hash ^ words [i]) * 1099511628211ULL;

          if (words [i] != 0)
            used = (i + 1) * 8;
        }

        const uintptr_t exe = reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr));
        const uintptr_t ret = reinterpret_cast <uintptr_t> (_ReturnAddress ());

        auto& row = far_gputime_cur->draws.back ();

        row.count  = static_cast <UINT> (ret - exe);
        row.vs     = static_cast <uint32_t> (hash);
        row.ps     = static_cast <uint32_t> (hash >> 32);
        row.rt_fmt = static_cast <int>   (desc.Usage);
        row.rt_h   = bytes;
        row.vp_w   = static_cast <float> (used);
        row.vp_h   = static_cast <float> (desc.BindFlags);
      }
    }

    original <decltype (&UpdateSubresource)> (48) (This, pDstResource, DstSubresource, pDstBox,
                                                     pSrcData, SrcRowPitch, SrcDepthPitch);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  CopyStructureCount (ID3D11DeviceContext* This, ID3D11Buffer* pDstBuffer, UINT DstAlignedByteOffset,
                      ID3D11UnorderedAccessView* pSrcView)
  {
    const bool timed = start_call (49, This, "CopyStructureCount", 0, pDstBuffer);
    original <decltype (&CopyStructureCount)> (49) (This, pDstBuffer, DstAlignedByteOffset, pSrcView);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  ClearRenderTargetView (ID3D11DeviceContext* This, ID3D11RenderTargetView* pRenderTargetView, const FLOAT ColorRGBA [4])
  {
    const bool timed = start_call (50, This, "ClearRenderTargetView", 0, SK_FAR_GPUTime_ViewRes (pRenderTargetView));
    original <decltype (&ClearRenderTargetView)> (50) (This, pRenderTargetView, ColorRGBA);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  ClearUnorderedAccessViewUint (ID3D11DeviceContext* This, ID3D11UnorderedAccessView* pUnorderedAccessView,
                                const UINT Values [4])
  {
    const bool timed = start_call (51, This, "ClearUnorderedAccessViewUint", 0, SK_FAR_GPUTime_ViewRes (pUnorderedAccessView));
    original <decltype (&ClearUnorderedAccessViewUint)> (51) (This, pUnorderedAccessView, Values);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  ClearUnorderedAccessViewFloat (ID3D11DeviceContext* This, ID3D11UnorderedAccessView* pUnorderedAccessView,
                                 const FLOAT Values [4])
  {
    const bool timed = start_call (52, This, "ClearUnorderedAccessViewFloat", 0, SK_FAR_GPUTime_ViewRes (pUnorderedAccessView));
    original <decltype (&ClearUnorderedAccessViewFloat)> (52) (This, pUnorderedAccessView, Values);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  ClearDepthStencilView (ID3D11DeviceContext* This, ID3D11DepthStencilView* pDepthStencilView, UINT ClearFlags,
                         FLOAT Depth, UINT8 Stencil)
  {
    const bool timed = start_call (53, This, "ClearDepthStencilView", ClearFlags, SK_FAR_GPUTime_ViewRes (pDepthStencilView));
    original <decltype (&ClearDepthStencilView)> (53) (This, pDepthStencilView, ClearFlags, Depth, Stencil);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  GenerateMips (ID3D11DeviceContext* This, ID3D11ShaderResourceView* pShaderResourceView)
  {
    const bool timed = start_call (54, This, "GenerateMips", 0, SK_FAR_GPUTime_ViewRes (pShaderResourceView));
    original <decltype (&GenerateMips)> (54) (This, pShaderResourceView);
    end_call (This, timed);
  }

  // Work recorded on a deferred context, run here
  static void STDMETHODCALLTYPE
  ExecuteCommandList (ID3D11DeviceContext* This, ID3D11CommandList* pCommandList, BOOL RestoreContextState)
  {
    const bool timed = start_call (58, This, "ExecuteCommandList", 0, nullptr);
    original <decltype (&ExecuteCommandList)> (58) (This, pCommandList, RestoreContextState);
    end_call (This, timed);
  }

  // Calls that can make the CPU wait for the GPU (and so leave the GPU with nothing queued
  //   after): only the game's own, from its exe, count
  static bool
  from_game (void* ret)
  {
    static uintptr_t base = 0, end = 0;

    if (base == 0)
    {
      auto* mod = reinterpret_cast <BYTE *> (GetModuleHandleW (nullptr));
      auto* nt  = reinterpret_cast <IMAGE_NT_HEADERS *> (mod + reinterpret_cast <IMAGE_DOS_HEADER *> (mod)->e_lfanew);

      base = reinterpret_cast <uintptr_t> (mod);
      end  = base + nt->OptionalHeader.SizeOfImage;
    }

    return reinterpret_cast <uintptr_t> (ret) >= base && reinterpret_cast <uintptr_t> (ret) < end;
  }

  static LONGLONG
  qpc_now (void) { return SK_QueryPerf ().QuadPart; }

  // A row for a call that is no GPU work, after it: its CPU time (from t0)
  static void
  record_after (ID3D11DeviceContext* This, UINT slot, const char* kind, UINT count, ID3D11Resource* pRes, LONGLONG t0)
  {
    const LONGLONG t1 = qpc_now ();

    if (SK_FAR_GPUTime_Record (This, kind, count, pRes))
    {
      InterlockedIncrement (&timed_calls [slot]);

      far_gputime_cur->draws.back ().qpc     = t0;
      far_gputime_cur->draws.back ().qpc_end = t1;
    }
  }

  // Map: a row unless it can not wait (discard, no overwrite) and did not take 10 us
  static HRESULT STDMETHODCALLTYPE
  Map (ID3D11DeviceContext* This, ID3D11Resource* pResource, UINT Subresource, D3D11_MAP MapType,
       UINT MapFlags, D3D11_MAPPED_SUBRESOURCE* pMappedResource)
  {
    const LONGLONG t0 = qpc_now ();
    const HRESULT  hr = original <decltype (&Map)> (14) (This, pResource, Subresource, MapType, MapFlags, pMappedResource);

    if (from_game (_ReturnAddress ()))
    {
      names [14] = "Map";
      InterlockedIncrement (&calls [14]);

      if (This == far_gputime_ctx.p)
        InterlockedIncrement (&on_ctx [14]);

      static LARGE_INTEGER freq = { };
      if (freq.QuadPart == 0) QueryPerformanceFrequency (&freq);

      if ( (MapType != D3D11_MAP_WRITE_DISCARD && MapType != D3D11_MAP_WRITE_NO_OVERWRITE) ||
           (qpc_now () - t0) * 100000 > freq.QuadPart )
      {
        record_after (This, 14, "Map", MapType, pResource, t0);

        if (MapType == D3D11_MAP_READ && This == far_gputime_ctx.p && far_gputime_cur != nullptr)
          window_start ();

        // vs: MapFlags, ps: its result; vp_w / vp_h: a buffer's usage and CPU access
        if ( far_gputime_cur != nullptr && (! far_gputime_cur->draws.empty ()) &&
             far_gputime_cur->draws.back ().kind != nullptr && strcmp (far_gputime_cur->draws.back ().kind, "Map") == 0 )
        {
          auto& row = far_gputime_cur->draws.back ();

          row.vs = MapFlags;
          row.ps = static_cast <uint32_t> (hr);

          D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
          pResource->GetType (&dim);

          if (dim == D3D11_RESOURCE_DIMENSION_BUFFER)
          {
            D3D11_BUFFER_DESC desc = { };
            static_cast <ID3D11Buffer *> (pResource)->GetDesc (&desc);

            row.vp_w = static_cast <float> (desc.Usage);
            row.vp_h = static_cast <float> (desc.CPUAccessFlags);
          }
        }
      }
    }

    return hr;
  }

  // GetData: the game's waits for its queries.  A row when one is answered after it was not
  //   ready before, timed from the first time it was not
  static HRESULT STDMETHODCALLTYPE
  GetData (ID3D11DeviceContext* This, ID3D11Asynchronous* pAsync, void* pData, UINT DataSize, UINT GetDataFlags)
  {
    static ID3D11Asynchronous* waiting_for = nullptr;
    static LONGLONG            waiting_t0  = 0;
    static UINT                tries       = 0;

    const LONGLONG t0 = qpc_now ();
    const HRESULT  hr = original <decltype (&GetData)> (29) (This, pAsync, pData, DataSize, GetDataFlags);

    if (from_game (_ReturnAddress ()))
    {
      names [29] = "GetData";
      InterlockedIncrement (&calls [29]);

      if (This == far_gputime_ctx.p)
        InterlockedIncrement (&on_ctx [29]);

      if (hr == S_FALSE)
      {
        if (waiting_for != pAsync)
        {
          waiting_for = pAsync;
          waiting_t0  = t0;
          tries       = 0;
        }

        ++tries;
      }

      else if (waiting_for == pAsync)
      {
        D3D11_QUERY_DESC desc = { };
        SK_ComPtr <ID3D11Query> pQuery;

        if (SUCCEEDED (pAsync->QueryInterface (IID_PPV_ARGS (&pQuery.p))))
          pQuery->GetDesc (&desc);

        // count: tries; rt_fmt: the query's type (0: event)
        record_after (This, 29, "GetData wait", tries, nullptr, waiting_t0);

        if (far_gputime_cur != nullptr && (! far_gputime_cur->draws.empty ()) &&
            far_gputime_cur->draws.back ().kind != nullptr && strcmp (far_gputime_cur->draws.back ().kind, "GetData wait") == 0)
          far_gputime_cur->draws.back ().rt_fmt = static_cast <int> (desc.Query);

        waiting_for = nullptr;
      }
    }

    return hr;
  }

  static void STDMETHODCALLTYPE
  Flush (ID3D11DeviceContext* This)
  {
    const LONGLONG t0 = qpc_now ();
    original <decltype (&Flush)> (111) (This);

    if (from_game (_ReturnAddress ()))
    {
      names [111] = "Flush";
      InterlockedIncrement (&calls [111]);

      record_after (This, 111, "Flush", 0, nullptr, t0);
    }
  }

  // ID3D11DeviceContext1
  static void STDMETHODCALLTYPE
  CopySubresourceRegion1 (ID3D11DeviceContext1* This, ID3D11Resource* pDstResource, UINT DstSubresource,
                          UINT DstX, UINT DstY, UINT DstZ, ID3D11Resource* pSrcResource, UINT SrcSubresource,
                          const D3D11_BOX* pSrcBox, UINT CopyFlags)
  {
    const bool timed = start_call (115, This, "CopySubresourceRegion1", DstSubresource, pDstResource);
    original <decltype (&CopySubresourceRegion1)> (115) (This, pDstResource, DstSubresource, DstX, DstY, DstZ,
                                                           pSrcResource, SrcSubresource, pSrcBox, CopyFlags);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  UpdateSubresource1 (ID3D11DeviceContext1* This, ID3D11Resource* pDstResource, UINT DstSubresource,
                      const D3D11_BOX* pDstBox, const void* pSrcData, UINT SrcRowPitch, UINT SrcDepthPitch,
                      UINT CopyFlags)
  {
    const bool timed = start_call (116, This, "UpdateSubresource1", DstSubresource, pDstResource);
    original <decltype (&UpdateSubresource1)> (116) (This, pDstResource, DstSubresource, pDstBox,
                                                       pSrcData, SrcRowPitch, SrcDepthPitch, CopyFlags);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  DiscardResource (ID3D11DeviceContext1* This, ID3D11Resource* pResource)
  {
    const bool timed = start_call (117, This, "DiscardResource", 0, pResource);
    original <decltype (&DiscardResource)> (117) (This, pResource);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  DiscardView (ID3D11DeviceContext1* This, ID3D11View* pResourceView)
  {
    const bool timed = start_call (118, This, "DiscardView", 0, SK_FAR_GPUTime_ViewRes (pResourceView));
    original <decltype (&DiscardView)> (118) (This, pResourceView);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  ClearView (ID3D11DeviceContext1* This, ID3D11View* pView, const FLOAT Color [4], const D3D11_RECT* pRect, UINT NumRects)
  {
    const bool timed = start_call (132, This, "ClearView", NumRects, SK_FAR_GPUTime_ViewRes (pView));
    original <decltype (&ClearView)> (132) (This, pView, Color, pRect, NumRects);
    end_call (This, timed);
  }

  static void STDMETHODCALLTYPE
  DiscardView1 (ID3D11DeviceContext1* This, ID3D11View* pResourceView, const D3D11_RECT* pRects, UINT NumRects)
  {
    const bool timed = start_call (133, This, "DiscardView1", NumRects, SK_FAR_GPUTime_ViewRes (pResourceView));
    original <decltype (&DiscardView1)> (133) (This, pResourceView, pRects, NumRects);
    end_call (This, timed);
  }

  struct slot_s { UINT index; void* fn; };

  static const slot_s slots [] = {
    { 20, reinterpret_cast <void *> (&DrawIndexedInstanced)                      },
    { 21, reinterpret_cast <void *> (&DrawInstanced)                             },
    { 34, reinterpret_cast <void *> (&OMSetRenderTargetsAndUnorderedAccessViews) },
    { 38, reinterpret_cast <void *> (&DrawAuto)                                  },
    { 39, reinterpret_cast <void *> (&DrawIndexedInstancedIndirect)              },
    { 40, reinterpret_cast <void *> (&DrawInstancedIndirect)                     },
    { 42, reinterpret_cast <void *> (&DispatchIndirect)                          },
    { 46, reinterpret_cast <void *> (&CopySubresourceRegion)                     },
    { 47, reinterpret_cast <void *> (&CopyResource)                              },
    { 48, reinterpret_cast <void *> (&UpdateSubresource)                         },
    { 49, reinterpret_cast <void *> (&CopyStructureCount)                        },
    { 50, reinterpret_cast <void *> (&ClearRenderTargetView)                     },
    { 51, reinterpret_cast <void *> (&ClearUnorderedAccessViewUint)              },
    { 52, reinterpret_cast <void *> (&ClearUnorderedAccessViewFloat)             },
    { 53, reinterpret_cast <void *> (&ClearDepthStencilView)                     },
    { 54, reinterpret_cast <void *> (&GenerateMips)                              },
    { 58, reinterpret_cast <void *> (&ExecuteCommandList)                        },
    { 14, reinterpret_cast <void *> (&Map)                                       },
    { 29, reinterpret_cast <void *> (&GetData)                                   },
    {111, reinterpret_cast <void *> (&Flush)                                     },
    {115, reinterpret_cast <void *> (&CopySubresourceRegion1)                    },
    {116, reinterpret_cast <void *> (&UpdateSubresource1)                        },
    {117, reinterpret_cast <void *> (&DiscardResource)                           },
    {118, reinterpret_cast <void *> (&DiscardView)                               },
    {132, reinterpret_cast <void *> (&ClearView)                                 },
    {133, reinterpret_cast <void *> (&DiscardView1)                              }
  };

  // Writes slots of the method table (read-only memory)
  static bool
  write (void** vtbl, bool install)
  {
    DWORD old_protect = 0;

    const SIZE_T bytes = (has_ctx1 ? max_slots : 115) * sizeof (void *);

    if (! VirtualProtect (vtbl, bytes, PAGE_READWRITE, &old_protect))
      return false;

    for ( const auto& slot : slots )
    {
      if (slot.index >= 115 && ! has_ctx1)
        continue;

      if (install)
      {
        orig [slot.index] = vtbl [slot.index];
        vtbl [slot.index] = slot.fn;
      }

      // Put back only FAR's own: something that came after FAR keeps its slot
      else if (vtbl [slot.index] == slot.fn)
        vtbl [slot.index] = orig [slot.index];
    }

    VirtualProtect (vtbl, bytes, old_protect, &old_protect);
    FlushInstructionCache (GetCurrentProcess (), vtbl, bytes);

    return true;
  }

  // The stubs into a table (t 0: the context's, slots FAR does not take itself; 1: the device's)
  static bool
  gen_write (UINT t, void** vtbl, UINT last, bool install)
  {
    DWORD old_protect = 0;

    if (! VirtualProtect (vtbl, last * sizeof (void *), PAGE_READWRITE, &old_protect))
      return false;

    for ( UINT slot = 3 ; slot < last ; ++slot )
    {
      bool far_slot = false;

      for ( const auto& s : slots )
        far_slot |= (t == 0 && s.index == slot);

      if (far_slot)
        continue;

      uint8_t*    code = gen->code [t][slot];
      gen_slot_s* data = &gen->data [t][slot];

      if (install)
      {
        // lock inc qword [count]; mov [last_this], rcx; jmp [orig]
        auto rel = [&](size_t end, const void* target)
        {
          const int32_t d = static_cast <int32_t> ( reinterpret_cast <intptr_t> (target) -
                                                    reinterpret_cast <intptr_t> (code + end) );
          memcpy (code + end - 4, &d, 4);
        };

        const uint8_t bytes [21] = { 0xF0, 0x48, 0xFF, 0x05, 0, 0, 0, 0,
                                     0x48, 0x89, 0x0D,       0, 0, 0, 0,
                                     0xFF, 0x25,             0, 0, 0, 0 };
        memcpy (code, bytes, sizeof (bytes));
        rel ( 8, const_cast <LONG64 *> (&data->count));
        rel (15, &data->last_this);
        rel (21, &data->orig);

        data->count     = 0;
        data->last_this = nullptr;
        data->orig      = vtbl [slot];
        vtbl [slot]     = code;
      }

      else if (vtbl [slot] == code)
        vtbl [slot] = data->orig;
    }

    VirtualProtect (vtbl, last * sizeof (void *), old_protect, &old_protect);

    return true;
  }

  static void
  gen_install (ID3D11DeviceContext* pDevCtx, void** ctx_vtbl)
  {
    if (gen == nullptr)
      gen = static_cast <gen_block_s *> (VirtualAlloc (nullptr, sizeof (gen_block_s), MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));

    if (gen == nullptr)
      return;

    SK_ComPtr <ID3D11Device> pDev;
    pDevCtx->GetDevice (&pDev.p);

    gen_last [0] = has_ctx1 ? max_slots : 115;
    gen_last [1] = gen_dev_slots;

    gen_vtbl [0] = ctx_vtbl;
    gen_vtbl [1] = pDev.p != nullptr ? *reinterpret_cast <void ***> (pDev.p) : nullptr;

    for ( UINT t = 0 ; t < gen_tables ; ++t )
      if (gen_vtbl [t] != nullptr && ! gen_write (t, gen_vtbl [t], gen_last [t], true))
        gen_vtbl [t] = nullptr;

    FlushInstructionCache (GetCurrentProcess (), gen, sizeof (gen_block_s));
  }

  static void
  gen_remove (void)
  {
    for ( UINT t = 0 ; t < gen_tables ; ++t )
    {
      if (gen_vtbl [t] != nullptr)
        gen_write (t, gen_vtbl [t], gen_last [t], false);

      gen_vtbl [t] = nullptr;
    }
  }

  // On the render thread, between frames
  static void
  install (ID3D11DeviceContext* pDevCtx)
  {
    if (table != nullptr || pDevCtx == nullptr)
      return;

    void** vtbl = *reinterpret_cast <void ***> (pDevCtx);

    // The same object as an ID3D11DeviceContext1, with the same table: it has those methods
    SK_ComPtr <ID3D11DeviceContext1> pDevCtx1;
    has_ctx1 = SUCCEEDED (pDevCtx->QueryInterface (IID_PPV_ARGS (&pDevCtx1.p))) &&
                 *reinterpret_cast <void ***> (pDevCtx1.p) == vtbl;

    if (write (vtbl, true))
    {
      table = vtbl;
      gen_install (pDevCtx, vtbl);
    }
  }

  // The runtime writes its own functions back into some slots of the immediate context's table
  //   (which is in the context object itself) while it runs: FAR takes them again before each
  //     timed row, calling on to what the runtime put there.  Each time, a "retake" row: the
  //       slot, the frame and row it was found at, and the kind of the row before.
  struct retake_s { UINT slot; LONG frame; size_t row; const char* after; };

  static retake_s retakes      [256] = { };
  static UINT     retake_count       = 0;
  static LONG     retake_total [max_slots] = { };

  static void
  retake_note (UINT slot)
  {
    ++retake_total [slot];

    if (retake_count < std::size (retakes) && far_gputime_cur != nullptr)
    {
      const auto& draws = far_gputime_cur->draws;

      retakes [retake_count++] = { slot, far_gputime_cur->number, draws.size (),
                                   draws.empty () ? "(frame start)" : draws.back ().kind };
    }
  }

  static void
  retake (void)
  {
    if (table == nullptr)
      return;

    const UINT last = has_ctx1 ? max_slots : 115;

    for ( const auto& slot : slots )
    {
      if (slot.index < last && table [slot.index] != slot.fn)
      {
        orig  [slot.index] = table [slot.index];
        table [slot.index] = slot.fn;
        retake_note (slot.index);
      }
    }

    if (gen_vtbl [0] == table)
    {
      for ( UINT slot = 3 ; slot < gen_last [0] ; ++slot )
      {
        void* code = gen->code [0][slot];

        if (gen->data [0][slot].orig != nullptr && table [slot] != code)
        {
          gen->data [0][slot].orig = table [slot];
          table [slot]             = code;
          retake_note (slot);
        }
      }
    }
  }

  static void
  write_retakes (FILE* file)
  {
    for ( UINT slot = 0 ; slot < max_slots ; ++slot )
    {
      if (retake_total [slot] > 0)
        fprintf (file, "-,retaken,slot,%u,%ld,,,,,,,,,,,,\n", slot, retake_total [slot]);

      retake_total [slot] = 0;
    }

    for ( UINT i = 0 ; i < retake_count ; ++i )
      fprintf (file, "-,retake,%s,%u,%ld,%zu,,,,,,,,,,,\n", retakes [i].after != nullptr ? retakes [i].after : "?",
                 retakes [i].slot, retakes [i].frame, retakes [i].row);

    retake_count = 0;
  }

  static void
  remove (void)
  {
    gen_remove ();

    if (table != nullptr && write (table, false))
      table = nullptr;
  }
}

// FAR unloads (a reload happens between frames, on the render thread)
void
SK_FAR_GPUTime_Shutdown (void)
{
  far_gputime_calls::remove ();
}

// The frames the GPU has done, to the CSV, oldest first
static void
SK_FAR_GPUTime_Collect (void)
{
  while (! far_gputime_waiting.empty ())
  {
    auto& frame = *far_gputime_waiting.front ();

    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = { };

    const HRESULT hr =
      far_gputime_ctx->GetData ( frame.disjoint.p, &disjoint, sizeof (disjoint),
                                   D3D11_ASYNC_GETDATA_DONOTFLUSH );

    if (hr == S_FALSE && ++frame.waited < 120)
      return;

    // A frame whose end could not be timed has nothing to measure to
    std::vector <UINT64> ticks (frame.stamps.size (), 0);
    bool                 valid = (hr == S_OK) && (! disjoint.Disjoint) && disjoint.Frequency != 0 &&
                                   frame.end != SIZE_MAX;

    for ( size_t i = 0 ; valid && i < ticks.size () ; ++i )
    {
      valid = far_gputime_ctx->GetData ( frame.stamps [i].p, &ticks [i], sizeof (UINT64),
                                           D3D11_ASYNC_GETDATA_DONOTFLUSH ) == S_OK;
    }

    // The overlay's: a row from the frame's start to the first mark, then each mark's or dispatch's
    //   time to the next (a dispatch's with the work after it)
    if (far_gputime_live)
    {
      if (valid)
      {
        const double us_per_tick = 1000000.0 / static_cast <double> (disjoint.Frequency);
        const auto&  draws       = frame.draws;

        auto us = [&](size_t from, size_t to) {
          return static_cast <float> (static_cast <double> (ticks [to] - ticks [from]) * us_per_tick);
        };

        auto& rows = far_gputime_live_rows;

        rows.clear ();

        far_perf_row_s start = { };
        start.kind = far_row_start;
        start.us   = us (0, draws.empty () ? frame.end : draws.front ().before);

        rows.push_back (start);

        for ( size_t i = 0 ; i < draws.size () ; ++i )
        {
          const auto&  d    = draws [i];
          const size_t next = (i + 1 < draws.size ()) ? draws [i + 1].before : frame.end;

          far_perf_row_s row = { };

          row.us    = us (d.before, next);
          row.ps    = d.ps;
          row.rt_w  = static_cast <uint16_t> (std::min (d.rt_w, 65535U));
          row.rt_h  = static_cast <uint16_t> (std::min (d.rt_h, 65535U));
          row.draws = static_cast <uint16_t> (std::min (d.draws, 65535U));
          row.kind  = strcmp (d.kind, "Dispatch") == 0 ? far_row_dispatch :
                      strcmp (d.kind, "Present")  == 0 ? far_row_present  : far_row_pass;

          rows.push_back (row);
        }

        SK_FAR_PerfOverlay_AddGPU (frame.frame, rows.data (), rows.size ());
      }

      for ( auto& query : frame.stamps )
        far_gputime_spare.push_back (query);

      frame.stamps.clear ();

      far_gputime_live_spare.push_back (std::move (far_gputime_waiting.front ()));
      far_gputime_waiting.pop_front ();

      continue;
    }

    if (! valid)
      fprintf (far_gputime_file, "%ld,,invalid,,,,,,,,,,,,,,\n", frame.number);

    else
    {
      const double us_per_tick = 1000000.0 / static_cast <double> (disjoint.Frequency);
      LARGE_INTEGER qpc_freq = { };
      QueryPerformanceFrequency (&qpc_freq);

      const double us_per_qpc  = 1000000.0 / static_cast <double> (qpc_freq.QuadPart);

      auto us = [&](size_t from, size_t to) {
        return static_cast <double> (ticks [to] - ticks [from]) * us_per_tick;
      };

      // ticks: [0] the frame's start, then each draw's before and after, [end] the frame's end
      const auto& draws = frame.draws;

      fprintf ( far_gputime_file, "%ld,-1,start,,,,,,,,,,%.2f,,0.00,0.00,,,\n", frame.number,
                  us (0, draws.empty () ? frame.end : draws.front ().before) );

      // cpu_at_us / gpu_at_us: when the CPU made the call and when the GPU reached it, from the
      //   frame's start on each; where the GPU runs right behind the CPU, it waits for it
      for ( size_t i = 0 ; i < draws.size () ; ++i )
      {
        const auto&  d    = draws [i];
        const size_t next = (i + 1 < draws.size ()) ? draws [i + 1].before : frame.end;
        const size_t done = (d.after != SIZE_MAX)   ? d.after               : next;

        fprintf ( far_gputime_file, "%ld,%zu,%s,%u,%08x,%08x,%d,%u,%u,%.0f,%.0f,%p,%.2f,%.2f,%.2f,%.2f,%.2f,%u,%u\n",
                    frame.number, i, d.kind, d.count, d.vs, d.ps, d.rt_fmt, d.rt_w, d.rt_h,
                      d.vp_w, d.vp_h, (void *)d.rt, us (d.before, done), us (done, next),
                        static_cast <double> (d.qpc - frame.qpc) * us_per_qpc, us (0, d.before),
                          d.qpc_end != 0 ? static_cast <double> (d.qpc_end - d.qpc) * us_per_qpc : 0.0,
                            d.draws, d.calls );
      }

      fprintf (far_gputime_file, "%ld,,frame,,,,,,,,,,%.2f,,,,,,\n", frame.number, us (0, frame.end));
    }

    for ( auto& query : frame.stamps )
      far_gputime_spare.push_back (query);

    far_gputime_waiting.pop_front ();
  }
}

// At the end of each frame (before it is presented)
void
SK_FAR_GPUTimeEndFrame (void)
{
  // The overlay's timing starts or stops between frames, not while frames are timed to the CSV
  if (far_gputime_live_want != far_gputime_live && ReadAcquire (&far_gputime_asked) == 0)
  {
    if (far_gputime_live_want)
    {
      far_gputime_passes = true;
      far_gputime_live   = true;
    }

    else
    {
      far_gputime_live = false;

      far_gputime_cur.reset          ();
      far_gputime_waiting.clear      ();
      far_gputime_live_spare.clear   ();
      far_gputime_spare.clear        ();
      far_gputime_ctx.Release        ();

      return;
    }
  }

  if (far_gputime_file != nullptr || far_gputime_live)
    SK_FAR_GPUTime_Collect ();

  // The frame being timed ends
  if (far_gputime_cur != nullptr)
  {
    far_gputime_cur->end   = SK_FAR_GPUTime_Stamp ();
    far_gputime_cur->frame = SK_GetFramesDrawn    ();

    far_gputime_ctx->End (far_gputime_cur->disjoint.p);
    far_gputime_waiting.push_back (std::move (far_gputime_cur));
  }

  // The overlay's next frame (its queries used again)
  if (far_gputime_live)
  {
    if (far_gputime_ctx.p == nullptr)
      return;

    // Frames the GPU has not done after 8 more are not waited for
    while (far_gputime_waiting.size () > 8)
    {
      auto& old = far_gputime_waiting.front ();

      for ( auto& query : old->stamps )
        far_gputime_spare.push_back (query);

      old->stamps.clear ();

      far_gputime_live_spare.push_back (std::move (old));
      far_gputime_waiting.pop_front ();
    }

    std::unique_ptr <far_gputime_frame_s> frame;

    if (! far_gputime_live_spare.empty ())
    {
      frame = std::move (far_gputime_live_spare.back ());
      far_gputime_live_spare.pop_back ();

      frame->draws.clear ();
      frame->end    = SIZE_MAX;
      frame->open   = false;
      frame->waited = 0;
    }

    else
    {
      frame = std::make_unique <far_gputime_frame_s> ();

      SK_ComPtr <ID3D11Device> pDev;
      far_gputime_ctx->GetDevice (&pDev.p);

      const D3D11_QUERY_DESC desc = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };

      if (pDev.p == nullptr || FAILED (pDev->CreateQuery (&desc, &frame->disjoint.p)))
        return;

      frame->stamps.reserve (256);
      frame->draws.reserve  (256);
    }

    frame->number = far_gputime_number++;
    frame->qpc    = SK_QueryPerf ().QuadPart;

    far_gputime_ctx->Begin (frame->disjoint.p);
    far_gputime_cur = std::move (frame);

    if (SK_FAR_GPUTime_Stamp () == SIZE_MAX)
      far_gputime_cur.reset ();

    return;
  }

  const LONG asked = ReadAcquire (&far_gputime_asked);

  if (asked <= 0 || far_gputime_ctx.p == nullptr)
    return;

  if (far_gputime_file == nullptr && far_gputime_left == 0 && far_gputime_waiting.empty ())
  {
    const std::wstring path = std::wstring (SK_GetConfigPath ()) + LR"(logs\far_gputime.csv)";

    far_gputime_file = _wfsopen (path.c_str (), L"w", _SH_DENYWR);

    if (far_gputime_file == nullptr)
    {
      far_gputime_ctx.Release ();
      InterlockedExchange (&far_gputime_asked, 0);
      return;
    }

    fputs ("frame,n,kind,count,vs,ps,rt_fmt,rt_w,rt_h,vp_w,vp_h,rt_res,us,after_us,cpu_at_us,gpu_at_us,cpu_us,draws,calls\n", far_gputime_file);

    far_gputime_left   = asked;
    far_gputime_number = 0;

    // Clears, copies and the other calls with no Special K event
    far_gputime_calls::install (far_gputime_ctx.p);
  }

  // The next frame to time starts
  if (far_gputime_left > 0)
  {
    auto frame = std::make_unique <far_gputime_frame_s> ();

    SK_ComPtr <ID3D11Device> pDev;
    far_gputime_ctx->GetDevice (&pDev.p);

    const D3D11_QUERY_DESC desc = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };

    if (pDev.p != nullptr && SUCCEEDED (pDev->CreateQuery (&desc, &frame->disjoint.p)))
    {
      frame->number = far_gputime_number++;
      frame->qpc    = SK_QueryPerf ().QuadPart;
      frame->stamps.reserve (256);
      frame->draws.reserve  (256);

      far_gputime_ctx->Begin (frame->disjoint.p);
      far_gputime_cur = std::move (frame);

      if (SK_FAR_GPUTime_Stamp () != SIZE_MAX)
      {
        --far_gputime_left;
        return;
      }

      far_gputime_cur.reset ();
    }

    far_gputime_left = 0; // no queries: what was timed is still written
  }

  // Done once every frame timed is written
  if (far_gputime_left == 0 && far_gputime_cur == nullptr && far_gputime_waiting.empty ())
  {
    far_gputime_calls::remove ();

    if (far_gputime_file != nullptr)
    {
      far_gputime_calls::write_counts  (far_gputime_file);
      far_gputime_calls::write_methods (far_gputime_file);
      far_gputime_calls::write_retakes (far_gputime_file);

      // The contexts: the timed one, then the others that drew ("context": index, draws,
      //   method table, device, type (0 immediate, 1 deferred), thread, dispatches, the context)
      {
        SK_ComPtr <ID3D11Device> pDev;
        far_gputime_ctx->GetDevice (&pDev.p);

        fprintf ( far_gputime_file, "-,timed,context,0,%p,%p,%d,,,,,%p,,,,,\n",
                    *reinterpret_cast <void **> (far_gputime_ctx.p), (void *)pDev.p,
                      static_cast <int> (far_gputime_ctx->GetType ()), (void *)far_gputime_ctx.p );
      }

      std::scoped_lock lock (far_gputime_others_lock);

      int i = 0;
      for ( auto& other : far_gputime_others )
      {
        if (other.ctx != nullptr)
          fprintf ( far_gputime_file, "-,%d,context,%ld,%p,%p,%d,%lu,%ld,,,%p,,,,,\n", i++, other.draws, other.vtable,
                      (void *)other.device, other.type, other.thread, other.dispatches, (void *)other.ctx );

        other = { };
      }

      fclose (far_gputime_file);
      far_gputime_file = nullptr;
    }

    far_gputime_spare.clear   ();
    far_gputime_ctx.Release   ();
    InterlockedExchange (&far_gputime_asked, 0);
  }
}
