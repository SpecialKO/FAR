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
// NieR:Automata - the hang watch (part of the FAR plug-in)
//
//   FAR.Debug hangwatch on: finds the draw that hangs the graphics card. The driver resets a card
//     that is stuck for about 2 seconds, and after that nothing can be asked of the device any more
//       (the game never makes a new one: its picture stays white, or it loads forever). So markers
//         (event queries) go between the draws of each frame, and after its present the render
//           thread waits for the frame. One that is not done after 0.9 s is stuck: the first
//             marker the card has not passed tells which draws it is in, and FAR.log gets them,
//               with their shaders and the light list the lit ones read.
//
//  Several games share a card: when another one hangs it, this one stands still too, mostly before its
//    first marker, and goes on once the driver has reset the card.  The one that hung it loses its device.
//
//  The wait makes the CPU and the card take turns, so the game runs somewhat slower: a debugging aid.
//
//  The sun shafts' march (PS 7deed2c5) hung a card on 2026-12-23.  It goes through as many cascades as its
//    buffer (cb8) says, so that is copied before each of its draws and looked at once the frame is done:
//      anything but the game's 2 or 4 cascades in order is logged, and what a stuck draw had too. The same for
//        the spot lights' (PS 70db2da2), which use the same buffer laid out differently.
//
//  A marker before each dispatch and full-screen draw, and one every 4 draws otherwise. Instanced and
//    indirect draws raise no Special K event: a stuck one shows as the draw before it.
//

#include <SpecialK/stdafx.h>

#include "game.h"
#include "perf_overlay.h"
#include "perf_shaders.h"

namespace
{
  constexpr UINT  group_draws = 4;
  constexpr DWORD stuck_ms    = 900;   // the driver's own limit is 2000
  constexpr DWORD give_up_ms  = 20000;

  struct draw_s
  {
    const char*                   kind;
    UINT                          count;
    SK_ComPtr <ID3D11DeviceChild> vs, ps; // ps: a dispatch's compute shader
  };

  struct point_s
  {
    SK_ComPtr <ID3D11Query>              query;
    size_t                               first = 0;             // the first draw after it
    SK_ComPtr <ID3D11ShaderResourceView> lights, list;          // PS t20 and t21: the lights, each tile's
    SK_ComPtr <ID3D11RenderTargetView>   rtv;
  };

  struct watch_s
  {
    bool                                   on     = false;
    SK_ComPtr <ID3D11DeviceContext>        ctx;
    std::vector <draw_s>                   draws;
    std::vector <point_s>                  points;
    std::vector <SK_ComPtr <ID3D11Query>>  spare;
    bool                                   single = false;      // the last draw stands alone

    uint64_t frames = 0, other = 0, stuck = 0;
    double   wait_ms = 0.0, longest_ms = 0.0;
    uint32_t most_lights = 0;

    SK_ComPtr <ID3D11Buffer> shaft_cb;       // The march's buffer as its last draw this frame had it
    UINT                     shaft_bytes = 0;
    bool                     shaft_drawn = false, shaft_spot = false;
    uint64_t                 shafts = 0, odd_shafts = 0;
  } watch;

  constexpr uint32_t shaft_crc      = 0x7deed2c5;
  constexpr uint32_t spot_shaft_crc = 0x70db2da2;

  uint32_t
  Crc (ID3D11DeviceChild* shader)
  {
    uint32_t crc  = 0;
    UINT     size = sizeof (crc);

    return ( shader != nullptr &&
             SUCCEEDED (shader->GetPrivateData (SKID_D3D11KnownShaderCrc32c, &size, &crc)) &&
             size == sizeof (crc) ) ? crc : 0;
  }

  const char*
  Name (uint32_t crc)
  {
    const auto* end = std::end (far_perf_shaders);
    const auto* it  = std::lower_bound ( std::begin (far_perf_shaders), end, crc,
                                         [](const far_perf_shader_s& s, uint32_t c) { return s.crc < c; } );

    return (it != end && it->crc == crc) ? it->name : "?";
  }

  UINT
  Elements (ID3D11ShaderResourceView* view)
  {
    if (view == nullptr)
      return 0;

    D3D11_SHADER_RESOURCE_VIEW_DESC desc = { };
    view->GetDesc (&desc);

    return desc.ViewDimension == D3D11_SRV_DIMENSION_BUFFER   ? desc.Buffer.NumElements   :
           desc.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX ? desc.BufferEx.NumElements : 0;
  }

  bool
  Marker (SK_ComPtr <ID3D11Query>& query)
  {
    if (! watch.spare.empty ())
    {
      query = watch.spare.back ();
      watch.spare.pop_back ();
    }

    else
    {
      SK_ComPtr <ID3D11Device> pDev;
      watch.ctx->GetDevice (&pDev.p);

      const D3D11_QUERY_DESC desc = { D3D11_QUERY_EVENT, 0 };

      if (pDev.p == nullptr || FAILED (pDev->CreateQuery (&desc, &query.p)))
        return false;
    }

    watch.ctx->End (query.p);

    return true;
  }

  // Before a draw of the sun shafts' march
  void
  CopyShaftBuffer (bool spot)
  {
    SK_ComPtr <ID3D11Buffer> pCB;
    watch.ctx->PSGetConstantBuffers (8, 1, &pCB.p);

    if (pCB.p == nullptr)
      return;

    D3D11_BUFFER_DESC desc = { };
    pCB->GetDesc (&desc);

    if (watch.shaft_cb.p == nullptr || watch.shaft_bytes != desc.ByteWidth)
    {
      watch.shaft_cb.Release ();
      watch.shaft_bytes = 0;

      SK_ComPtr <ID3D11Device> pDev;
      watch.ctx->GetDevice (&pDev.p);

      const D3D11_BUFFER_DESC copy = { desc.ByteWidth, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };

      if (desc.ByteWidth < 160 || pDev.p == nullptr || FAILED (pDev->CreateBuffer (&copy, nullptr, &watch.shaft_cb.p)))
        return;

      watch.shaft_bytes = desc.ByteWidth;
    }

    // (Sent off at once: a copy that waits in the same batch as a stuck draw can not be read)
    watch.ctx->CopyResource (watch.shaft_cb.p, pCB.p);
    watch.ctx->Flush        ();

    watch.shaft_drawn = true;
    watch.shaft_spot  = spot;
    ++watch.shafts;
  }

  // What the march had: logged if it is odd, or always
  void
  ReadShaftBuffer (bool always)
  {
    if (! watch.shaft_drawn || watch.shaft_cb.p == nullptr)
      return;

    D3D11_MAPPED_SUBRESOURCE map = { };
    const HRESULT            hr  =
      watch.ctx->Map (watch.shaft_cb.p, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map);

    if (FAILED (hr))
    {
      if (always)
        dll_log->Log (L"[   FAR    ] Hang watch:   the sun shafts' buffer can not be read (%08x)", static_cast <uint32_t> (hr));

      return;
    }

    // The sun's: Near_Far_Stepnum [4] (from, to, steps, -), LightColor [4] (w of the first: how many
    //   cascades), two more.  The spot lights': LightPos, LightDir, LightColor, AttnParam [4] of each, then
    //     Num_Far_Step2 (how many lights, how far, the first step, the last), ScatterParam
    float f [72] = { };
    memcpy (f, map.pData, std::min <size_t> (sizeof (f), watch.shaft_bytes));

    watch.ctx->Unmap (watch.shaft_cb.p, 0);

    if (watch.shaft_spot)
    {
      const bool odd = ! (f [64] >= 0.0f && f [64] <= 4.0f) || ! (f [65] > 0.0f) || ! (f [66] > 0.0f);

      if (odd)
        ++watch.odd_shafts;

      if (always || (odd && watch.odd_shafts <= 40))
        dll_log->Log ( L"[   FAR    ] Hang watch:   the spot lights' march had %g lights, to %g m, steps from %g to %g m; "
                       L"scatter %g %g %g%ws", f [64], f [65], f [66], f [67], f [68], f [69], f [70], odd ? L" (ODD)" : L"" );

      return;
    }

    // (The game has 2 or 4 cascades, and one from 0 to 0 in 0 steps for each it does not use in an area's first frame)
    bool odd = f [19] != 4.0f && f [19] != 2.0f;

    for ( int i = 0 ; i < 40 ; ++i )
      odd = odd || ! std::isfinite (f [i]);

    for ( int c = 0 ; c < 4 && ! odd ; ++c )
    {
      const bool unused = f [c * 4] == 0.0f && f [c * 4 + 1] == 0.0f && f [c * 4 + 2] == 0.0f;

      odd = ! unused && ( ! (f [c * 4 + 1] > f [c * 4]) || ! (f [c * 4 + 2] > 0.0f && f [c * 4 + 2] <= 512.0f) );
    }

    if (odd)
      ++watch.odd_shafts;

    if (always || (odd && watch.odd_shafts <= 40))
      dll_log->Log ( L"[   FAR    ] Hang watch:   the sun shafts' march had %g cascades: %g to %g m in %g steps, %g to %g in %g, "
                     L"%g to %g in %g, %g to %g in %g; light %g %g %g, range %g%ws", f [19],
                       f [0], f [1], f [2], f [4], f [5], f [6], f [8], f [9], f [10], f [12], f [13], f [14],
                         f [16], f [17], f [18], f [35], odd ? L" (ODD)" : L"" );
  }

  void
  Report (double ms)
  {
    // The first marker the card has not passed: it is in the draws before that one
    size_t next = 0;

    while ( next < watch.points.size () &&
            watch.ctx->GetData (watch.points [next].query.p, nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK )
      ++next;

    const size_t from = next == 0                      ? 0                     : watch.points [next - 1].first;
    const size_t to   = next == watch.points.size ()   ? watch.draws.size ()   : watch.points [next].first;

    dll_log->Log ( L"[   FAR    ] Hang watch: the graphics card has not finished a frame after %.0f ms. It passed %zu "
                   L"of %zu markers and is in draws %zu to %zu of %zu%ws:", ms, next, watch.points.size (), from,
                     to, watch.draws.size (),
                     next == watch.points.size () ? L" (or in the present)" : L"" );

    if (next > 0)
    {
      const auto&              at = watch.points [next - 1];
      D3D11_TEXTURE2D_DESC     td = { };
      SK_ComPtr <ID3D11Resource> pRes;

      if (at.rtv.p != nullptr)
        at.rtv->GetResource (&pRes.p);

      if (SK_ComQIPtr <ID3D11Texture2D> pTex (pRes); pTex.p != nullptr)
        pTex->GetDesc (&td);

      dll_log->Log ( L"[   FAR    ] Hang watch:   target %ux%u, format %d; lights (t20): %ws, %u; light list (t21): %ws, %u",
                       td.Width, td.Height, static_cast <int> (td.Format),
                       at.lights.p != nullptr ? L"bound" : L"NOT BOUND", Elements (at.lights.p),
                       at.list.p   != nullptr ? L"bound" : L"NOT BOUND", Elements (at.list.p) );
    }

    for ( size_t i = from ; i < to && i < from + 24 ; ++i )
    {
      const auto&    d  = watch.draws [i];
      const uint32_t vs = Crc (d.vs.p), ps = Crc (d.ps.p);

      dll_log->Log ( L"[   FAR    ] Hang watch:   %zu %hs %u, vs %08x %hs, ps/cs %08x %hs", i, d.kind, d.count,
                       vs, Name (vs), ps, Name (ps) );
    }

    ReadShaftBuffer (true);
  }

  void
  Forget (void)
  {
    for ( auto& point : watch.points )
      watch.spare.push_back (point.query);

    watch.points.clear ();
    watch.draws.clear  ();
    watch.single      = false;
    watch.shaft_drawn = false;
  }

  void
  End (void)
  {
    watch.on = false;

    Forget ();
    watch.spare.clear ();
    watch.shaft_cb.Release ();
    watch.shaft_bytes = 0;
    watch.ctx = nullptr;
  }
}

bool
SK_FAR_HangWatch_Active (void)
{
  return watch.on;
}

// Before a draw or dispatch
void
SK_FAR_HangWatch_Draw (ID3D11DeviceContext* pDevCtx, const char* kind, UINT count)
{
  if (watch.ctx.p == nullptr && pDevCtx->GetType () == D3D11_DEVICE_CONTEXT_IMMEDIATE)
    watch.ctx = pDevCtx;

  if (pDevCtx != watch.ctx.p)
  {
    ++watch.other;
    return;
  }

  const bool dispatch = strcmp (kind, "Dispatch") == 0;
  const bool alone    = dispatch || count <= 6;

  if ( alone || watch.single || watch.points.empty () ||
       watch.draws.size () - watch.points.back ().first >= group_draws )
  {
    point_s point;

    if (Marker (point.query))
    {
      point.first = watch.draws.size ();

      if (! dispatch)
      {
        ID3D11ShaderResourceView* views [2] = { };
        pDevCtx->PSGetShaderResources (20, 2, views);
        point.lights.p = views [0]; // already counted for us
        point.list.p   = views [1];

        pDevCtx->OMGetRenderTargets (1, &point.rtv.p, nullptr);

        watch.most_lights = std::max (watch.most_lights, Elements (point.lights.p));
      }

      watch.points.push_back (std::move (point));
    }
  }

  watch.single = alone;

  draw_s draw;

  draw.kind  = kind;
  draw.count = count;

  if (dispatch)
  {
    SK_ComPtr <ID3D11ComputeShader> pCS;
    pDevCtx->CSGetShader (&pCS.p, nullptr, nullptr);
    draw.ps = static_cast <ID3D11DeviceChild *> (pCS.p);
  }

  else
  {
    SK_ComPtr <ID3D11VertexShader> pVS;
    SK_ComPtr <ID3D11PixelShader>  pPS;
    pDevCtx->VSGetShader (&pVS.p, nullptr, nullptr);
    pDevCtx->PSGetShader (&pPS.p, nullptr, nullptr);
    draw.vs = static_cast <ID3D11DeviceChild *> (pVS.p);
    draw.ps = static_cast <ID3D11DeviceChild *> (pPS.p);

    if (count == 4)
    {
      const uint32_t crc = Crc (draw.ps.p);

      if (crc == shaft_crc || crc == spot_shaft_crc)
        CopyShaftBuffer (crc == spot_shaft_crc);
    }
  }

  watch.draws.push_back (std::move (draw));
}

// After the present, on the render thread: until the card is done with the frame
void
SK_FAR_HangWatch_PresentDone (void)
{
  if (watch.ctx.p == nullptr)
    return;

  if (! watch.on)
  {
    End ();
    return;
  }

  SK_ComPtr <ID3D11Query> last;

  if (watch.points.empty () || ! Marker (last))
  {
    Forget ();
    return;
  }

  LARGE_INTEGER freq = { };
  QueryPerformanceFrequency (&freq);

  const LONGLONG t0       = SK_QueryPerf ().QuadPart;
  bool           reported = false;
  double         ms       = 0.0;
  HRESULT        hr       = S_FALSE;

  while ((hr = watch.ctx->GetData (last.p, nullptr, 0, 0)) == S_FALSE)
  {
    ms = 1000.0 * static_cast <double> (SK_QueryPerf ().QuadPart - t0) / static_cast <double> (freq.QuadPart);

    if (ms >= stuck_ms && ! reported)
    {
      reported = true;
      ++watch.stuck;
      Report (ms);
    }

    if (ms >= give_up_ms)
      break;

    if (ms > 3.0) Sleep (1);
    else          SwitchToThread ();
  }

  ms = 1000.0 * static_cast <double> (SK_QueryPerf ().QuadPart - t0) / static_cast <double> (freq.QuadPart);

  if (FAILED (hr))
  {
    SK_ComPtr <ID3D11Device> pDev;
    watch.ctx->GetDevice (&pDev.p);

    dll_log->Log ( L"[   FAR    ] Hang watch: the device is lost after %.0f ms (%08x, reason %08x: 887a0006 is this game's own "
                   L"work, 887a0007 another program's); the watch ends", ms, static_cast <uint32_t> (hr),
                     static_cast <uint32_t> (pDev.p != nullptr ? pDev->GetDeviceRemovedReason () : S_OK) );

    watch.on = false;
  }

  else if (reported)
    dll_log->Log (L"[   FAR    ] Hang watch: the card went on after %.0f ms", ms);

  if (hr == S_OK && ! reported)
    ReadShaftBuffer (false);

  watch.spare.push_back (last);

  ++watch.frames;
  watch.wait_ms   += ms;
  watch.longest_ms = std::max (watch.longest_ms, ms);

  Forget ();
}

// FAR unloads (a reload happens between frames, on the render thread)
void
SK_FAR_HangWatch_Shutdown (void)
{
  End ();
}

// FAR.Debug hangwatch on|off (nothing: how it goes)
std::string
SK_FAR_HangWatch_Command (const std::string& arg)
{
  if (arg == "on" || arg == "off")
  {
    watch.on = arg == "on";

    if (watch.on)
    {
      watch.frames  = watch.other      = watch.stuck = 0;
      watch.wait_ms = watch.longest_ms = 0.0;
      watch.most_lights = 0;
      watch.shafts      = watch.odd_shafts = 0;
    }
  }

  return std::format ( "Hang watch {}: {} frames, {:.3f} ms waited per frame, {:.0f} ms at most, {} stuck, {} draws on other "
                       "contexts, at most {} lights; {} sun shaft marches, {} with an odd buffer", watch.on ? "on" : "off", watch.frames,
                         watch.frames > 0 ? watch.wait_ms / static_cast <double> (watch.frames) : 0.0,
                         watch.longest_ms, watch.stuck, watch.other, watch.most_lights, watch.shafts, watch.odd_shafts );
}
