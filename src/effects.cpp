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
//     minimum, sharper leaf shadows, water refraction without speckles, and an even
//       grid over menus and loading screens. Each draws with FAR's own copy of the game's
//         shader, in place of the game's draw. Also bloom without flickering lights, which
//           draws the game's shaders into a target of FAR's own, smooth bloom, which upscales
//             it with a cubic filter of FAR's own, and the skin blur drawn only around the skin.
//               And the picture without its darkened edges (Disable Vignette).
//

#include <SpecialK/stdafx.h>

#include "game.h"
#include "dxbc.h"


//////////////////////////////////////////////////////////////////////////////
// The grid over menus, loading screens and hacking
//
//   The UI grid is a single 54-index draw (9 quads) of a BC1 texture through a point sampler in
//     slot 0: lines 4 units wide, one every 12, in a picture of 3200x1800 units that fills the
//       viewport.  Those are whole pixels only at 1600x900 and 3200x1800.  At 1920x1080 a line of
//         2.4 pixels comes every 7.2: they were 2 or 3 pixels wide, with 4 or 5 in between.
//
//   The same draw goes through a viewport of another size instead, so that 12 units are the nearest
//     whole number of pixels (7 at 1920x1080, 10 at 2560x1440, 14 at 3840x2160), moved by less than
//       a pixel so that every line covers whole pixels.  Where that viewport is the smaller one, the
//         halves of the picture are drawn one by one, each moved outward by whole steps of the grid.
//
//   Other draws have as many quads (windows), but the grid is subtracted from what is there.  Each
//     texture is tried first as well: its draw's middle, a pixel per unit, is drawn to a texture of
//       FAR's own, whose lines are then looked for.  Until that is known, and if it is no such grid,
//         it is drawn with a linear sampler.
//////////////////////////////////////////////////////////////////////////////
constexpr int FAR_UIGridStep  = 12,                           // Units from a line to the next
              FAR_UIGridWidth = 3200, FAR_UIGridHeight = 1800, // Units in the picture
              FAR_UIGridTry   = FAR_UIGridStep * 2;

struct far_ui_grid_lines_s
{
  int start = 0, // Of a line, in units from the picture's middle (0-11)
      width = 0;
};

struct far_ui_grid_s
{
  enum kind_e { asking, grid, other };

  struct texture_s
  {
    const void*         texture = nullptr; // Only compared
    kind_e              kind    = asking;
    ULONG64             used    = 0;       // Frame
    far_ui_grid_lines_s x, y;
  } textures [8];

  const void*                        trying = nullptr; // The texture whose try is on its way
  SK_ComPtr <ID3D11Texture2D>        tex, read;
  SK_ComPtr <ID3D11RenderTargetView> rtv;

  SK_ComPtr <ID3D11RasterizerState>  game_rs, our_rs;  // The last one seen, and its twin with a scissor test
} static far_ui_grid;

// The lines of one axis: one run of 'width' in each step
bool
SK_FAR_UIGrid_FindLines (const bool (&on) [FAR_UIGridTry], far_ui_grid_lines_s& lines)
{
  int width = 0, start = -1;

  for (int i = 0; i < FAR_UIGridStep; ++i)
  {
    if (on [i] != on [i + FAR_UIGridStep])
      return false;

    if (on [i])
    {
      ++width;

      if (! on [(i + FAR_UIGridStep - 1) % FAR_UIGridStep])
      {
        if (start >= 0)
          return false;

        start = i;
      }
    }
  }

  lines = { start, width };

  return start >= 0;
}

// What came of a try, or asking if there is nothing to tell yet (the grid fades in)
far_ui_grid_s::kind_e
SK_FAR_UIGrid_Look (const D3D11_MAPPED_SUBRESOURCE& map, far_ui_grid_s::texture_s& texture)
{
  float value [FAR_UIGridTry][FAR_UIGridTry],
        low  = std::numeric_limits <float>::max (),
        high = 0.0f;

  for (int y = 0; y < FAR_UIGridTry; ++y)
  {
    auto* row = reinterpret_cast <const float *> (static_cast <const uint8_t *> (map.pData) + y * map.RowPitch);

    for (int x = 0; x < FAR_UIGridTry; ++x)
    {
      const float* c = row + x * 4;

      value [y][x] = (c [0] + c [1] + c [2]) * c [3];

      low  = std::min (low,  value [y][x]);
      high = std::max (high, value [y][x]);
    }
  }

  if (! (high > 0.0001f && high - low > high * 0.1f))
    return far_ui_grid_s::asking;

  const float middle = (low + high) * 0.5f;

  bool columns [FAR_UIGridTry],
       rows    [FAR_UIGridTry];

  std::fill (std::begin (columns), std::end (columns), true);
  std::fill (std::begin (rows),    std::end (rows),    true);

  for   (int y = 0; y < FAR_UIGridTry; ++y)
    for (int x = 0; x < FAR_UIGridTry; ++x)
      if (value [y][x] < middle)
        columns [x] = rows [y] = false;

  for   (int y = 0; y < FAR_UIGridTry; ++y)
    for (int x = 0; x < FAR_UIGridTry; ++x)
      if ((value [y][x] >= middle) != (columns [x] || rows [y]))
        return far_ui_grid_s::other;

  return SK_FAR_UIGrid_FindLines (columns, texture.x) &&
         SK_FAR_UIGrid_FindLines (rows,    texture.y) ? far_ui_grid_s::grid
                                                      : far_ui_grid_s::other;
}

// Draws the picture's middle, a pixel per unit, to FAR's own texture
void
SK_FAR_UIGrid_Try ( ID3D11DeviceContext *pDevCtx,
                    UINT                 IndexCount,
                    UINT                 StartIndexLocation,
                    INT                  BaseVertexLocation )
{
  auto& grid = far_ui_grid;

  if (grid.read.p == nullptr)
  {
    SK_ComPtr <ID3D11Device> pDev;
    pDevCtx->GetDevice (&pDev.p);

    CD3D11_TEXTURE2D_DESC desc ( DXGI_FORMAT_R32G32B32A32_FLOAT, FAR_UIGridTry, FAR_UIGridTry, 1, 1,
                                 D3D11_BIND_RENDER_TARGET );

    if (pDev.p == nullptr || FAILED (pDev->CreateTexture2D (&desc, nullptr, &grid.tex.p)) ||
                             FAILED (pDev->CreateRenderTargetView (grid.tex.p, nullptr, &grid.rtv.p)))
      return;

    desc.BindFlags      = 0;
    desc.Usage          = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    if (FAILED (pDev->CreateTexture2D (&desc, nullptr, &grid.read.p)))
      return;
  }

  ID3D11RenderTargetView*           rtvs [D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = { };
  SK_ComPtr <ID3D11DepthStencilView> dsv;
  SK_ComPtr <ID3D11BlendState>       blend;
  FLOAT                              factor [4] = { };
  UINT                               mask       = 0;

  pDevCtx->OMGetRenderTargets (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv.p);
  pDevCtx->OMGetBlendState    (&blend.p, factor, &mask);

  const CD3D11_VIEWPORT view ( FAR_UIGridStep - FAR_UIGridWidth  * 0.5f,
                               FAR_UIGridStep - FAR_UIGridHeight * 0.5f, FAR_UIGridWidth, FAR_UIGridHeight );
  const D3D11_RECT      all  = { 0, 0, FAR_UIGridTry, FAR_UIGridTry };
  constexpr FLOAT       none [4] = { };

  pDevCtx->ClearRenderTargetView (grid.rtv.p, none);
  pDevCtx->OMSetRenderTargets    (1, &grid.rtv.p, nullptr);
  pDevCtx->OMSetBlendState       (nullptr, nullptr, 0xFFFFFFFF);
  pDevCtx->RSSetViewports        (1, &view);
  pDevCtx->RSSetScissorRects     (1, &all);

  _D3D11_DrawIndexed_Original (pDevCtx, IndexCount, StartIndexLocation, BaseVertexLocation);

  pDevCtx->OMSetRenderTargets    (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv.p);
  pDevCtx->OMSetBlendState       (blend.p, factor, mask);

  for (auto* rtv : rtvs)
    if (rtv != nullptr)
        rtv->Release ();

  pDevCtx->CopyResource (grid.read.p, grid.tex.p);
}

struct far_ui_grid_axis_s
{
  float left, size; // Of the viewport
  float move;       // Of each half, outward (0: drawn in one)
  LONG  middle;     // Where the halves meet
  int   step, line; // Pixels
};

// Where the viewport has to be for lines on whole pixels
far_ui_grid_axis_s
SK_FAR_UIGrid_Align (float left, float size, int units, const far_ui_grid_lines_s& lines)
{
  const double step   = std::max (1.0, std::round (static_cast <double> (size) * FAR_UIGridStep / units)),
               unit   = step / FAR_UIGridStep,
               line   = std::clamp (std::round (lines.width * unit), 1.0, std::max (1.0, step - 1.0)),
               middle = left + size * 0.5;

  // A line's middle, to the middle of as many whole pixels
  double move  = line * 0.5 - (middle + (lines.start + lines.width * 0.5) * unit);
         move -= std::round (move);

  const double our_size = units * unit,
               our_left = middle + move - our_size * 0.5,
               gap      = std::max (our_left - left, (left + size) - (our_left + our_size));

  return { static_cast <float> (our_left), static_cast <float> (our_size),
           static_cast <float> (gap > 0.01 ? std::ceil (gap / step) * step : 0.0),
           std::lround (middle), static_cast <int> (step), static_cast <int> (line) };
}

// True if the draw's texture is the grid, and was drawn on whole pixels
bool
SK_FAR_UIGrid_Draw ( ID3D11DeviceContext      *pDevCtx,
                     ID3D11ShaderResourceView *pSRV,
                     UINT                      IndexCount,
                     UINT                      StartIndexLocation,
                     INT                       BaseVertexLocation )
{
  auto& grid = far_ui_grid;

  SK_ComPtr <ID3D11BlendState> pBlend;
  FLOAT                        factor [4] = { };
  UINT                         mask       = 0;

  pDevCtx->OMGetBlendState (&pBlend.p, factor, &mask);

  if (pBlend.p == nullptr)
    return false;

  D3D11_BLEND_DESC blend_desc = { };
  pBlend->GetDesc (&blend_desc);

  if (! blend_desc.RenderTarget [0].BlendEnable || blend_desc.RenderTarget [0].BlendOp != D3D11_BLEND_OP_REV_SUBTRACT)
    return false;

  SK_ComPtr <ID3D11Resource> pTexture;
  pSRV->GetResource (&pTexture.p);

  const ULONG64 frame = SK_GetFramesDrawn ();

  // This texture's, or the one unused for the longest time.  One not seen for a while may be gone,
  //   with another in its place.
  auto* texture = &grid.textures [0];

  for (auto& it : grid.textures)
  {
    if (it.texture == pTexture.p) { texture = &it; break; }
    if (it.used < texture->used)    texture = &it;
  }

  if (texture->texture != pTexture.p || texture->used + 600 < frame)
  {
    *texture = { pTexture.p };

    if (grid.trying == pTexture.p)
        grid.trying  = nullptr;
  }

  texture->used = frame;

  if (texture->kind == far_ui_grid_s::other || pDevCtx->GetType () != D3D11_DEVICE_CONTEXT_IMMEDIATE)
    return false;

  UINT           views = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE,
                 rects = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  D3D11_VIEWPORT view [D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = { };
  D3D11_RECT     rect [D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = { };

  pDevCtx->RSGetViewports    (&views, view);
  pDevCtx->RSGetScissorRects (&rects, rect);

  if (views == 0)
    return false;

  auto restore = [&]
  {
    pDevCtx->RSSetViewports    (views, view);
    pDevCtx->RSSetScissorRects (rects, rects != 0 ? rect : nullptr);
  };

  if (texture->kind == far_ui_grid_s::asking)
  {
    D3D11_MAPPED_SUBRESOURCE map = { };

    if (grid.trying == pTexture.p && grid.read.p != nullptr)
    {
      const HRESULT hr = pDevCtx->Map (grid.read.p, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map);

      if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
        return false;

      grid.trying = nullptr;

      if (SUCCEEDED (hr))
      {
        texture->kind = SK_FAR_UIGrid_Look (map, *texture);

        pDevCtx->Unmap (grid.read.p, 0);
      }
    }

    if (texture->kind == far_ui_grid_s::asking)
    {
      SK_FAR_UIGrid_Try (pDevCtx, IndexCount, StartIndexLocation, BaseVertexLocation);
      restore ();

      grid.trying = pTexture.p;
    }

    if (texture->kind != far_ui_grid_s::grid)
      return false;
  }

  // Too small for lines and gaps of whole pixels
  if (view [0].Width  * FAR_UIGridStep < FAR_UIGridWidth  * 2.5f ||
      view [0].Height * FAR_UIGridStep < FAR_UIGridHeight * 2.5f)
    return false;

  SK_ComPtr <ID3D11RasterizerState> pRS;
  pDevCtx->RSGetState (&pRS.p);

  D3D11_RASTERIZER_DESC rs_desc = CD3D11_RASTERIZER_DESC (D3D11_DEFAULT);

  if (pRS.p != nullptr)
      pRS->GetDesc (&rs_desc);

  const bool game_scissor = rs_desc.ScissorEnable != FALSE && rects != 0;

  if (grid.our_rs.p == nullptr || grid.game_rs.p != pRS.p)
  {
    SK_ComPtr <ID3D11Device> pDev;
    pDevCtx->GetDevice (&pDev.p);

    rs_desc.ScissorEnable = TRUE;

    SK_ComPtr <ID3D11RasterizerState> pNew;

    if (pDev.p == nullptr || FAILED (pDev->CreateRasterizerState (&rs_desc, &pNew.p)))
      return false;

    grid.our_rs  = pNew;
    grid.game_rs = pRS;
  }

  const auto x = SK_FAR_UIGrid_Align (view [0].TopLeftX, view [0].Width,  FAR_UIGridWidth,  texture->x),
             y = SK_FAR_UIGrid_Align (view [0].TopLeftY, view [0].Height, FAR_UIGridHeight, texture->y);

  static int last_step = 0;

  if (std::exchange (last_step, x.step * 1000 + y.step) != x.step * 1000 + y.step)
    SK_LOG0 ( ( L"Menu grid: lines of %d pixels every %d, %d every %d down (%.0fx%.0f)",
                x.line, x.step, y.line, y.step, view [0].Width, view [0].Height ), L"FAR PlugIn" );

  const D3D11_RECT whole =
  {
    std::lround (view [0].TopLeftX),                  std::lround (view [0].TopLeftY),
    std::lround (view [0].TopLeftX + view [0].Width), std::lround (view [0].TopLeftY + view [0].Height)
  };

  pDevCtx->RSSetState (grid.our_rs.p);

  for   (int down  = 0; down  < (y.move != 0.0f ? 2 : 1); ++down)
    for (int right = 0; right < (x.move != 0.0f ? 2 : 1); ++right)
    {
      D3D11_VIEWPORT part = view [0];

      part.TopLeftX = x.left + (right != 0 ? x.move : -x.move);
      part.TopLeftY = y.left + (down  != 0 ? y.move : -y.move);
      part.Width    = x.size;
      part.Height   = y.size;

      D3D11_RECT cut = whole;

      if (x.move != 0.0f) (right != 0 ? cut.left : cut.right)  = x.middle;
      if (y.move != 0.0f) (down  != 0 ? cut.top  : cut.bottom) = y.middle;

      if (game_scissor)
      {
        cut.left   = std::max (cut.left,   rect [0].left);
        cut.top    = std::max (cut.top,    rect [0].top);
        cut.right  = std::min (cut.right,  rect [0].right);
        cut.bottom = std::min (cut.bottom, rect [0].bottom);
      }

      if (cut.left >= cut.right || cut.top >= cut.bottom)
        continue;

      pDevCtx->RSSetViewports    (1, &part);
      pDevCtx->RSSetScissorRects (1, &cut);

      _D3D11_DrawIndexed_Original (pDevCtx, IndexCount, StartIndexLocation, BaseVertexLocation);
    }

  pDevCtx->RSSetState (pRS.p);
  restore ();

  return true;
}

// Returns true if the grid was drawn: on whole pixels, or with a linear sampler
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

  if (SK_FAR_UIGrid_Draw (pDevCtx, pSRV.p, IndexCount, StartIndexLocation, BaseVertexLocation))
    return true;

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


// Skin subsurface scattering (2021 release): the lit skin of the characters (ps_fp_skinsssss)
//   is drawn into a cleared full-size buffer S (R11G11B10). Two rounds follow, each a
//     horizontal blur into A (filtershadersssssblurh), a vertical blur of A into B
//       (filtershadersssssblurv) and B blended over S (filtershadercopytex, by the blend
//         factor); the second round blurs B, not S. The main pass reads S where it draws skin.
//   Each blur pass draws the whole screen, and discards a pixel when its middle tap and both
//     outer taps are zero, so ~0.2 ms at 3840x2160 go to a few skin pixels.
//   A pass's taps reach 30 * width / depth' pixels (PSParamBuffer1, the depth of the pixel it
//     draws, plus up to 0.8): the reach of a round is bounded by the near plane's depth. So a
//       pixel can only differ from zero within the rectangle around S's skin pixels grown by
//         the reach of the rounds so far.
//   Faster Skin Blur: a compute pass finds that rectangle in S, and a stencil of FAR's own
//     limits the six passes to it, grown by round 1's reach for round 1 and by both rounds'
//       for round 2. Inside it they draw as the game's (the same shaders, quads and taps);
//         outside, the game's passes find zero and discard, or blend zero over zero. Not quite:
//           the game never clears A and B, so its discarded pixels keep what earlier frames
//             left there, and the passes keep blurring that over the whole screen. FAR leaves
//               those pixels as they were outside the rectangle: what blurs into skin from more
//                 than the reach away can differ, slightly.
//

bool __FAR_FastSkinBlur = far_framerate_defaults.fast_skin_blur; // Faster Skin Blur (FAR.FastSkinBlur)
int  __FAR_SkinBlurLog  = 0;    // FAR.SkinBlurLog: log the rectangle of the next n frames

static constexpr uint32_t FAR_SKIN_BLUR_H_PS_CRC = 0x6d1aaf1b; // filtershadersssssblurh
static constexpr uint32_t FAR_SKIN_BLUR_V_PS_CRC = 0x7ee3b374; // filtershadersssssblurv
static constexpr uint32_t FAR_COPY_TEX_PS_CRC    = 0xf14ae298; // filtershadercopytex (also other copies)

struct far_skin_blur_s {
  SK_ComPtr <ID3D11ComputeShader>       scan_cs;   // the rectangle, and round 1's reach
  SK_ComPtr <ID3D11VertexShader>        mark_vs;   // the rectangle grown by the reach, for the stencil
  SK_ComPtr <ID3D11Buffer>              box;       // x0, y0, ~x1, ~y1 of the skin pixels; reach x, y
  SK_ComPtr <ID3D11UnorderedAccessView> box_uav;
  SK_ComPtr <ID3D11ShaderResourceView>  box_srv;
  SK_ComPtr <ID3D11Buffer>              box_copy;  // FAR.SkinBlurLog
  bool                                  box_copied = false;
  SK_ComPtr <ID3D11Buffer>              mark_cb [3]; // width, height, round (0: 1, 1: 2, 2: all)
  SK_ComPtr <ID3D11DepthStencilState>   mark_dss;
  SK_ComPtr <ID3D11DepthStencilState>   test_dss;
  SK_ComPtr <ID3D11Texture2D>           stencil_tex;
  SK_ComPtr <ID3D11DepthStencilView>    stencil_dsv;
  UINT                                  width  = 0;
  UINT                                  height = 0;
  bool                                  failed = false;

  // The chain in this frame
  ULONG64                    frame  = 0;
  UINT                       rounds = 0;  // horizontal passes drawn with the stencil
  SK_ComPtr <ID3D11Resource> skin;        // S: round 1 reads it, the copies blend into it
  SK_ComPtr <ID3D11Resource> h_out;       // A: the vertical pass reads it
  SK_ComPtr <ID3D11Resource> v_out;       // B: the copy and the next round read it
} static far_skin_blur;

static bool
SK_FAR_SkinBlur_Init (ID3D11Device* pDev)
{
  auto& state = far_skin_blur;

  if (state.scan_cs.p != nullptr || state.failed)
    return state.scan_cs.p != nullptr;

  state.failed = true;

  static constexpr char hlsl [] =
    "// The game's constants of the blur pass, bound to the slots of its pixel shader           \n"
    "cbuffer SceneBuffer    : register (b0)  { float4 g_Scene [8]; };  // [7]: g_Proj's last column \n"
    "cbuffer PSParamBuffer1 : register (b1)  { float4 g_CamParam; float4 g_Param1; };          \n"
    "cbuffer HPixel_Buffer  : register (b12) { float4 g_TargetUvParam; };                      \n"
    "cbuffer CamParam       : register (b13) { float4 g_CameraParam; };                        \n"
    "cbuffer FAR_SkinMark   : register (b2)  { float4 g_Mark; };    // width, height, round    \n"
    "                                                                                          \n"
    "// The pass's longest step in pixels of a size x size target, plus 2 (bilinear taps and   \n"
    "//   rounding); 1e6 if it has no bound. Its step: g_Param1.x * g_CamParam.x / d' pixels    \n"
    "//   (of g_TargetUvParam.zw), d' = z' + g_Param1.y * min (|ddx z'|, g_Param1.z) and        \n"
    "//   z' = dot (float4 (x, y, -z, 1), g_Scene [7]), z = g_CameraParam.x + g_CameraParam.y * \n"
    "//   [0, 1]                                                                               \n"
    "float2 Reach (float2 size)                                                                \n"
    "{                                                                                         \n"
    "  const float4 p    = g_Scene [7];                                                        \n"
    "  const float  z0   = g_CameraParam.x;                                                    \n"
    "  const float  z1   = g_CameraParam.x + g_CameraParam.y;                                  \n"
    "  const float  dmin = min (p.w - p.z * z0, p.w - p.z * z1) + min (0.0, g_Param1.y * g_Param1.z); \n"
    "  const float2 step = abs (g_Param1.x * g_CamParam.x) / dmin * size / g_TargetUvParam.zw; \n"
    "                                                                                          \n"
    "  // NaN fails each test                                                                  \n"
    "  const bool bounded = p.x == 0.0 && p.y == 0.0 && dmin > 1e-3 &&                         \n"
    "                       all (g_TargetUvParam.zw > 0.0) && all (step < 1e5);                \n"
    "                                                                                          \n"
    "  return bounded ? ceil (step) + 2.0 : 1e6;                                               \n"
    "}                                                                                         \n"
    "                                                                                          \n"
    "Texture2D <float4> g_Skin  : register (t0); // S                                          \n"
    "RWBuffer  <uint>   g_Box   : register (u0); // x0, y0, ~x1, ~y1 of its skin pixels, reach  \n"
    "Buffer    <uint>   g_BoxIn : register (t1);                                               \n"
    "                                                                                          \n"
    "groupshared uint s_box [4];                                                               \n"
    "                                                                                          \n"
    "// 64x32 pixels per group, 4x2 per thread                                                 \n"
    "[numthreads (16, 16, 1)]                                                                  \n"
    "void scan (uint3 g : SV_GroupID, uint3 t : SV_GroupThreadID, uint i : SV_GroupIndex)      \n"
    "{                                                                                         \n"
    "  if (i < 4)                                                                              \n"
    "    s_box [i] = 0xFFFFFFFF;                                                               \n"
    "                                                                                          \n"
    "  GroupMemoryBarrierWithGroupSync ();                                                     \n"
    "                                                                                          \n"
    "  const uint2 base = g.xy * uint2 (64, 32) + t.xy * uint2 (4, 2);                         \n"
    "        uint4 box  = 0xFFFFFFFF;                                                          \n"
    "                                                                                          \n"
    "  [unroll] for (uint y = 0; y < 2; ++y)                                                   \n"
    "  [unroll] for (uint x = 0; x < 4; ++x)                                                   \n"
    "  {                                                                                       \n"
    "    const uint2 at = base + uint2 (x, y); // reads zero outside                           \n"
    "                                                                                          \n"
    "    if (any (g_Skin.Load (int3 (at, 0)).rgb != 0.0))                                      \n"
    "      box = min (box, uint4 (at, ~at));                                                   \n"
    "  }                                                                                       \n"
    "                                                                                          \n"
    "  if (box.x != 0xFFFFFFFF)                                                                \n"
    "  {                                                                                       \n"
    "    InterlockedMin (s_box [0], box.x); InterlockedMin (s_box [1], box.y);                 \n"
    "    InterlockedMin (s_box [2], box.z); InterlockedMin (s_box [3], box.w);                 \n"
    "  }                                                                                       \n"
    "                                                                                          \n"
    "  GroupMemoryBarrierWithGroupSync ();                                                     \n"
    "                                                                                          \n"
    "  if (i == 0 && s_box [0] != 0xFFFFFFFF)                                                  \n"
    "  {                                                                                       \n"
    "    InterlockedMin (g_Box [0], s_box [0]); InterlockedMin (g_Box [1], s_box [1]);         \n"
    "    InterlockedMin (g_Box [2], s_box [2]); InterlockedMin (g_Box [3], s_box [3]);         \n"
    "  }                                                                                       \n"
    "                                                                                          \n"
    "  if (i == 0 && g.x == 0 && g.y == 0)                                                     \n"
    "  {                                                                                       \n"
    "    uint w, h;                                                                            \n"
    "    g_Skin.GetDimensions (w, h);                                                          \n"
    "                                                                                          \n"
    "    const float2 r = Reach (float2 (w, h));                                               \n"
    "                                                                                          \n"
    "    g_Box [4] = asuint (r.x);                                                             \n"
    "    g_Box [5] = asuint (r.y);                                                             \n"
    "  }                                                                                       \n"
    "}                                                                                         \n"
    "                                                                                          \n"
    "// The rectangle grown by the reach of the rounds so far (4-vertex strip)                 \n"
    "float4 mark (uint id : SV_VertexID) : SV_Position                                         \n"
    "{                                                                                         \n"
    "  const float2 size  = g_Mark.xy;                                                         \n"
    "        float2 reach = asfloat (uint2 (g_BoxIn [4], g_BoxIn [5]));                        \n"
    "                                                                                          \n"
    "  if (g_Mark.z != 0.0)                                                                    \n"
    "    reach += Reach (size);                                                                \n"
    "                                                                                          \n"
    "  const uint4 box = uint4 (g_BoxIn [0], g_BoxIn [1], ~g_BoxIn [2], ~g_BoxIn [3]);         \n"
    "                                                                                          \n"
    "  float2 lo = 0.0, hi = 0.0; // nothing                                                   \n"
    "                                                                                          \n"
    "  if (g_Mark.z >= 2.0)                                                                    \n"
    "    hi = size;                                                                            \n"
    "                                                                                          \n"
    "  else if (box.x <= box.z)                                                                \n"
    "  {                                                                                       \n"
    "    lo = max (float2 (box.xy) - reach,       0.0);                                        \n"
    "    hi = min (float2 (box.zw) + 1.0 + reach, size);                                       \n"
    "  }                                                                                       \n"
    "                                                                                          \n"
    "  const float2 px = lerp (lo, hi, float2 (id & 1, id >> 1));                              \n"
    "                                                                                          \n"
    "  return float4 (px / size * float2 (2.0, -2.0) + float2 (-1.0, 1.0), 0.0, 1.0);          \n"
    "}                                                                                         \n";

  SK_ComPtr <ID3DBlob> cs_code, vs_code, errors;

  if ( FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_SkinBlur", nullptr, nullptr,
                                 "scan", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs_code.p, &errors.p)) ||
       FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_SkinBlur", nullptr, nullptr,
                                 "mark", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs_code.p, &errors.p)) )
  {
    SK_LOG0 ( ( L"Could not compile the skin blur shaders: %hs",
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "no compiler" ), L"FAR PlugIn" );
    return false;
  }

  D3D11_BUFFER_DESC box_desc = { 8 * sizeof (UINT), D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, 0, 0 };
  D3D11_BUFFER_DESC copy_desc = { 8 * sizeof (UINT), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };

  D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = { };
  uav_desc.Format              = DXGI_FORMAT_R32_UINT;
  uav_desc.ViewDimension       = D3D11_UAV_DIMENSION_BUFFER;
  uav_desc.Buffer.NumElements  = 8;

  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = { };
  srv_desc.Format              = DXGI_FORMAT_R32_UINT;
  srv_desc.ViewDimension       = D3D11_SRV_DIMENSION_BUFFER;
  srv_desc.Buffer.NumElements  = 8;

  // Marks the rectangle with 1; the passes draw where it is 1
  D3D11_DEPTH_STENCIL_DESC mark_desc = { };
  mark_desc.DepthEnable                  = FALSE;
  mark_desc.DepthWriteMask               = D3D11_DEPTH_WRITE_MASK_ZERO;
  mark_desc.DepthFunc                    = D3D11_COMPARISON_ALWAYS;
  mark_desc.StencilEnable                = TRUE;
  mark_desc.StencilReadMask              = 0xFF;
  mark_desc.StencilWriteMask             = 0xFF;
  mark_desc.FrontFace.StencilFunc        = D3D11_COMPARISON_ALWAYS;
  mark_desc.FrontFace.StencilPassOp      = D3D11_STENCIL_OP_REPLACE;
  mark_desc.FrontFace.StencilFailOp      = D3D11_STENCIL_OP_KEEP;
  mark_desc.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
  mark_desc.BackFace                     = mark_desc.FrontFace;

  D3D11_DEPTH_STENCIL_DESC test_desc = mark_desc;
  test_desc.StencilWriteMask             = 0;
  test_desc.FrontFace.StencilFunc        = D3D11_COMPARISON_EQUAL;
  test_desc.FrontFace.StencilPassOp      = D3D11_STENCIL_OP_KEEP;
  test_desc.BackFace                     = test_desc.FrontFace;

  if ( FAILED (pDev->CreateComputeShader       (cs_code->GetBufferPointer (), cs_code->GetBufferSize (), nullptr, &state.scan_cs.p)) ||
       FAILED (pDev->CreateVertexShader        (vs_code->GetBufferPointer (), vs_code->GetBufferSize (), nullptr, &state.mark_vs.p)) ||
       FAILED (pDev->CreateBuffer              (&box_desc,  nullptr, &state.box.p))                  ||
       FAILED (pDev->CreateBuffer              (&copy_desc, nullptr, &state.box_copy.p))             ||
       FAILED (pDev->CreateUnorderedAccessView (state.box.p, &uav_desc, &state.box_uav.p))          ||
       FAILED (pDev->CreateShaderResourceView  (state.box.p, &srv_desc, &state.box_srv.p))          ||
       FAILED (pDev->CreateDepthStencilState   (&mark_desc, &state.mark_dss.p))                     ||
       FAILED (pDev->CreateDepthStencilState   (&test_desc, &state.test_dss.p)) )
  {
    state.scan_cs.Release  (); state.mark_vs.Release  ();
    state.box.Release      (); state.box_copy.Release ();
    state.box_uav.Release  (); state.box_srv.Release  ();
    state.mark_dss.Release (); state.test_dss.Release ();

    SK_LOG0 ( ( L"Could not create the skin blur shaders" ), L"FAR PlugIn" );
    return false;
  }

  state.failed = false;

  return true;
}

// FAR's stencil (and the constants with its size) for a target of the given size
static bool
SK_FAR_SkinBlur_Size (ID3D11Device* pDev, UINT width, UINT height)
{
  auto& state = far_skin_blur;

  if (state.stencil_dsv.p != nullptr && state.width == width && state.height == height)
    return true;

  state.stencil_dsv.Release ();
  state.stencil_tex.Release ();

  for ( auto& cb : state.mark_cb )
    cb.Release ();

  state.width  = 0;
  state.height = 0;

  D3D11_TEXTURE2D_DESC ds_desc = { };
  ds_desc.Width              = width;
  ds_desc.Height             = height;
  ds_desc.MipLevels          = 1;
  ds_desc.ArraySize          = 1;
  ds_desc.Format             = DXGI_FORMAT_D24_UNORM_S8_UINT;
  ds_desc.SampleDesc.Count   = 1;
  ds_desc.Usage              = D3D11_USAGE_DEFAULT;
  ds_desc.BindFlags          = D3D11_BIND_DEPTH_STENCIL;

  if ( FAILED (pDev->CreateTexture2D        (&ds_desc, nullptr,            &state.stencil_tex.p)) ||
       FAILED (pDev->CreateDepthStencilView (state.stencil_tex.p, nullptr, &state.stencil_dsv.p)) )
  {
    state.stencil_dsv.Release ();
    state.stencil_tex.Release ();

    return false;
  }

  for ( UINT i = 0; i < 3; ++i )
  {
    const float mark [4] = { static_cast <float> (width), static_cast <float> (height),
                             static_cast <float> (i),     0.0f };

    D3D11_BUFFER_DESC      cb_desc = { sizeof (mark), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA cb_data = { mark, 0, 0 };

    if (FAILED (pDev->CreateBuffer (&cb_desc, &cb_data, &state.mark_cb [i].p)))
    {
      state.stencil_dsv.Release ();
      state.stencil_tex.Release ();

      return false;
    }
  }

  state.width  = width;
  state.height = height;

  SK_LOG0 ( ( L"Faster skin blur: %lux%lu", width, height ), L"FAR PlugIn" );

  return true;
}

// The game's constants of the pass, also bound to the same slots of another stage
static constexpr UINT far_skin_blur_cb_slots [] = { 0, 1, 12, 13 };

// Finds the rectangle around S's skin pixels and round 1's reach (round 1's horizontal pass)
static void
SK_FAR_SkinBlur_Scan (ID3D11DeviceContext* pDevCtx, ID3D11ShaderResourceView* pSkinSRV)
{
  auto& state = far_skin_blur;

  // FAR.SkinBlurLog: the rectangle of a frame before
  if (state.box_copied)
  {
    D3D11_MAPPED_SUBRESOURCE mapped = { };

    if (SUCCEEDED (pDevCtx->Map (state.box_copy.p, 0, D3D11_MAP_READ, 0, &mapped)))
    {
      const UINT* box = static_cast <const UINT *> (mapped.pData);

      SK_LOG0 ( ( L"Skin blur: skin %d,%d - %d,%d, round 1's reach %.1f x %.1f pixels",
                    static_cast <int> (box [0]), static_cast <int> (box [1]),
                    static_cast <int> (~box [2]), static_cast <int> (~box [3]),
                    *reinterpret_cast <const float *> (&box [4]),
                    *reinterpret_cast <const float *> (&box [5]) ), L"FAR PlugIn" );

      pDevCtx->Unmap (state.box_copy.p, 0);
    }

    state.box_copied = false;
  }

  SK_ComPtr <ID3D11ComputeShader>       pCS;
  SK_ComPtr <ID3D11ShaderResourceView>  pCSSRV;
  SK_ComPtr <ID3D11UnorderedAccessView> pCSUAV;
  SK_ComPtr <ID3D11Buffer>              pCSCB [4], pPSCB [4];

  pDevCtx->CSGetShader               (&pCS.p, nullptr, nullptr);
  pDevCtx->CSGetShaderResources      (0, 1, &pCSSRV.p);
  pDevCtx->CSGetUnorderedAccessViews (0, 1, &pCSUAV.p);

  for ( UINT i = 0; i < 4; ++i )
  {
    pDevCtx->CSGetConstantBuffers (far_skin_blur_cb_slots [i], 1, &pCSCB [i].p);
    pDevCtx->PSGetConstantBuffers (far_skin_blur_cb_slots [i], 1, &pPSCB [i].p);
    pDevCtx->CSSetConstantBuffers (far_skin_blur_cb_slots [i], 1, &pPSCB [i].p);
  }

  static constexpr UINT none [4] = { 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF };
  pDevCtx->ClearUnorderedAccessViewUint (state.box_uav.p, none);

  pDevCtx->CSSetShader               (state.scan_cs.p, nullptr, 0);
  pDevCtx->CSSetShaderResources      (0, 1, &pSkinSRV);
  pDevCtx->CSSetUnorderedAccessViews (0, 1, &state.box_uav.p, nullptr);

  _D3D11_Dispatch_Original (pDevCtx, (state.width + 63) / 64, (state.height + 31) / 32, 1);

  pDevCtx->CSSetUnorderedAccessViews (0, 1, &pCSUAV.p, nullptr);
  pDevCtx->CSSetShaderResources      (0, 1, &pCSSRV.p);
  pDevCtx->CSSetShader               (pCS.p, nullptr, 0);

  for ( UINT i = 0; i < 4; ++i )
    pDevCtx->CSSetConstantBuffers (far_skin_blur_cb_slots [i], 1, &pCSCB [i].p);

  if (__FAR_SkinBlurLog > 0)
  {
    --__FAR_SkinBlurLog;

    pDevCtx->CopyResource (state.box_copy.p, state.box.p);
    state.box_copied = true;
  }
}

// Sets FAR's stencil to 1 in the rectangle grown by the reach of the rounds so far
//   (round: 0 = 1, 1 = 2, 2 = everywhere), with the constants of the pass bound now
static void
SK_FAR_SkinBlur_Mark (ID3D11DeviceContext* pDevCtx, UINT round)
{
  auto& state = far_skin_blur;

  SK_ComPtr <ID3D11VertexShader>        pVS;
  SK_ComPtr <ID3D11PixelShader>         pPS;
  SK_ComPtr <ID3D11ShaderResourceView>  pVSSRV;
  SK_ComPtr <ID3D11Buffer>              pVSCB [5], pPSCB [4];
  SK_ComPtr <ID3D11InputLayout>         pLayout;
  SK_ComPtr <ID3D11RasterizerState>     pRasterState;
  D3D11_PRIMITIVE_TOPOLOGY              topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;

  D3D11_VIEWPORT viewports [D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = { };
  UINT           num_viewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;

  pDevCtx->VSGetShader            (&pVS.p, nullptr, nullptr);
  pDevCtx->PSGetShader            (&pPS.p, nullptr, nullptr);
  pDevCtx->VSGetShaderResources   (1, 1, &pVSSRV.p);
  pDevCtx->VSGetConstantBuffers   (2, 1, &pVSCB [4].p);
  pDevCtx->IAGetInputLayout       (&pLayout.p);
  pDevCtx->IAGetPrimitiveTopology (&topology);
  pDevCtx->RSGetState             (&pRasterState.p);
  pDevCtx->RSGetViewports         (&num_viewports, viewports);

  for ( UINT i = 0; i < 4; ++i )
  {
    pDevCtx->VSGetConstantBuffers (far_skin_blur_cb_slots [i], 1, &pVSCB [i].p);
    pDevCtx->PSGetConstantBuffers (far_skin_blur_cb_slots [i], 1, &pPSCB [i].p);
    pDevCtx->VSSetConstantBuffers (far_skin_blur_cb_slots [i], 1, &pPSCB [i].p);
  }

  const D3D11_VIEWPORT full_vp = { 0.0f, 0.0f, static_cast <float> (state.width),
                                               static_cast <float> (state.height), 0.0f, 1.0f };

  pDevCtx->VSSetShader            (state.mark_vs.p, nullptr, 0);
  pDevCtx->VSSetShaderResources   (1, 1, &state.box_srv.p);
  pDevCtx->VSSetConstantBuffers   (2, 1, &state.mark_cb [round].p);
  pDevCtx->PSSetShader            (nullptr, nullptr, 0);
  pDevCtx->IASetInputLayout       (nullptr);
  pDevCtx->IASetPrimitiveTopology (D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  pDevCtx->RSSetState             (nullptr);
  pDevCtx->RSSetViewports         (1, &full_vp);
  pDevCtx->OMSetRenderTargets     (0, nullptr, state.stencil_dsv.p);
  pDevCtx->OMSetDepthStencilState (state.mark_dss.p, 1);

  _D3D11_Draw_Original (pDevCtx, 4, 0);

  // The caller sets the targets and depth-stencil state next
  pDevCtx->RSSetViewports         (num_viewports, viewports);
  pDevCtx->RSSetState             (pRasterState.p);
  pDevCtx->IASetPrimitiveTopology (topology);
  pDevCtx->IASetInputLayout       (pLayout.p);
  pDevCtx->PSSetShader            (pPS.p, nullptr, 0);
  pDevCtx->VSSetConstantBuffers   (2, 1, &pVSCB [4].p);
  pDevCtx->VSSetShaderResources   (1, 1, &pVSSRV.p);
  pDevCtx->VSSetShader            (pVS.p, nullptr, 0);

  for ( UINT i = 0; i < 4; ++i )
    pDevCtx->VSSetConstantBuffers (far_skin_blur_cb_slots [i], 1, &pVSCB [i].p);
}

// Called at full-screen draws (4 vertices or indices); true if it drew this one
bool
SK_FAR_DrawSkinBlur ( ID3D11DeviceContext *pDevCtx, bool indexed,
                      UINT                 Count,
                      UINT                 StartLocation,
                      INT                  BaseVertexLocation )
{
  SK_ComPtr <ID3D11PixelShader> pGamePS;

  const uint32_t crc =
    SK_FAR_GetBoundPSCrc (pDevCtx, pGamePS);

  enum { H, V, Copy } pass;

  switch (crc)
  {
    case FAR_SKIN_BLUR_H_PS_CRC: pass = H;    break;
    case FAR_SKIN_BLUR_V_PS_CRC: pass = V;    break;
    case FAR_COPY_TEX_PS_CRC:    pass = Copy; break;
    default: return false;
  }

  auto&         state = far_skin_blur;
  const ULONG64 frame = SK_GetFramesDrawn ();

  if (state.frame != frame)
  {
    state.frame  = frame;
    state.rounds = 0;
    state.skin.Release  ();
    state.h_out.Release ();
    state.v_out.Release ();
  }

  // Not a chain that FAR marked
  if (pass != H && state.rounds == 0)
    return false;

  ID3D11RenderTargetView* pRTVs [D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = { };
  SK_ComPtr <ID3D11DepthStencilView>   pDSV;
  SK_ComPtr <ID3D11ShaderResourceView> pSRV0;

  pDevCtx->OMGetRenderTargets   (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pRTVs, &pDSV.p);
  pDevCtx->PSGetShaderResources (0, 1, &pSRV0.p);

  SK_ComPtr <ID3D11RenderTargetView> pRTV [D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];

  for ( UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i )
    pRTV [i].Attach (pRTVs [i]);

  SK_ComPtr <ID3D11Resource> pOut, pIn;

  if (pRTV [0].p != nullptr) pRTV [0]->GetResource (&pOut.p);
  if (pSRV0.p    != nullptr) pSRV0->GetResource    (&pIn.p);

  D3D11_TEXTURE2D_DESC out_desc = { },
                       in_desc  = { };

  // One target of the size of FAR's stencil, no depth buffer of the game's
  const bool fits =
    pDSV.p == nullptr && pRTV [1].p == nullptr &&
    SK_FAR_GetTex2DDesc (pOut.p, &out_desc) && SK_FAR_GetTex2DDesc (pIn.p, &in_desc) &&
    out_desc.SampleDesc.Count == 1 && in_desc.Width == out_desc.Width && in_desc.Height == out_desc.Height;

  if (pass == V || pass == Copy)
  {
    // The chain FAR marked: the vertical pass reads A, the copy blends B into S
    if ( (! fits) || out_desc.Width != far_skin_blur.width || out_desc.Height != far_skin_blur.height ||
         pIn.p != (pass == V ? state.h_out.p : state.v_out.p) || (pass == Copy && pOut.p != state.skin.p) )
    {
      if (pass == V)
        state.rounds = 0; // not drawn with the stencil: the rounds after neither

      return false;
    }

    if (pass == V)
      state.v_out = pOut;
  }

  else
  {
    if (! __FAR_FastSkinBlur)
      return false;

    SK_ComPtr <ID3D11Device> pDev;
    pDevCtx->GetDevice (&pDev.p);

    // A new chain reads its own S; the next round reads B
    const bool next_round = state.rounds > 0 && pIn.p == state.v_out.p;

    if ( (! fits) || pDev.p == nullptr || (! SK_FAR_SkinBlur_Init (pDev.p)) ||
         ((! next_round) && (! SK_FAR_SkinBlur_Size (pDev.p, out_desc.Width, out_desc.Height))) ||
         out_desc.Width != state.width || out_desc.Height != state.height )
    {
      state.rounds = 0;
      return false;
    }

    if (! next_round)
    {
      state.rounds = 0;
      state.skin   = pIn;

      SK_FAR_SkinBlur_Scan (pDevCtx, pSRV0.p);
      pDevCtx->ClearDepthStencilView (state.stencil_dsv.p, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    }

    SK_FAR_SkinBlur_Mark (pDevCtx, std::min (state.rounds, 2U));

    ++state.rounds;
    state.h_out = pOut;
  }

  // The game's pass, where the stencil is 1
  SK_ComPtr <ID3D11DepthStencilState> pDepthState;
  UINT                                stencil_ref = 0;
  pDevCtx->OMGetDepthStencilState (&pDepthState.p, &stencil_ref);

  pDevCtx->OMSetRenderTargets     (1, &pRTV [0].p, state.stencil_dsv.p);
  pDevCtx->OMSetDepthStencilState (state.test_dss.p, 1);

  if (indexed)
    _D3D11_DrawIndexed_Original (pDevCtx, Count, StartLocation, BaseVertexLocation);
  else
    _D3D11_Draw_Original        (pDevCtx, Count, StartLocation);

  pDevCtx->OMSetDepthStencilState (pDepthState.p, stencil_ref);
  pDevCtx->OMSetRenderTargets     (1, &pRTV [0].p, nullptr);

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
//
//  Fast Sky Shafts: where a pixel sees the sky, nothing ends its ray before the last cascade's
//    far end (900 m with Sun Shadow Distance at 300 %, where the game takes a step every 15 m or
//      so: 49 steps, times Sun Shaft Quality's 8): some 490 steps, 4.5 ms at 3840x2160 looking
//        up in the City Ruins. Yet where nothing under the ray is nearer the sun than the ray, no
//          step is in shadow. So a compute pass takes the nearest caster to the sun in each 16x16
//            texels of the 1024x1024 copy (each of whose texels is the nearest of the atlas texels
//              under it) and in each cascade, and the march works out once per pixel the view
//                distance past which every step is lit: in each cascade, the ray has left the
//                  square, or is nearer the sun than that cascade's nearest caster, or is where a
//                    cascade before it weighs 1 (so it is not read), or, walking back from there
//                      in pieces under a tile wide, nothing in the tiles under it is nearer the
//                        sun. From there on each step adds only its particle term, as the full
//                          step would. A single nearest caster per cascade was not enough: in the
//                            last one something always reaches the light's near plane (73 texels
//                              at 0). 4.7 -> 2.5 ms there; the same picture (captures with it on
//                                and off differ only where two with it on do too).
//
//  Fast Sky Shafts, for each step: a ray that ends on a surface (looking down from a height)
//    ends among that surface's own texels, so it gets no such tail, nor the work to find one.
//      There each step first reads the copy: the 2x2 of its texels over the four the test reads.
//        A step nearer the sun than all of them is lit, without reading the atlas. 2.6 -> 1.6 ms
//          looking down into the flooded valley from a cliff in the City Ruins. A step counts its
//            unlit part (1 - unlit, where it was shade + rest), so that a step lit all through
//              gives exactly 1 either way: shade + rest is not 1 for 3 % of the steps where two
//                cascades blend. Builds that marked every step the shortcuts take as lit while
//                  the full test does not found none (and with FAR.SkyShaftDebug 1, many).
//                    FAR.FastSkyShafts, FAR.SkyShaftLog, FAR.SkyShaftDebug 1 (every step lit)
//                      and 2 (no check per step).
//
//  Sun Shadow Distance: the game marches to the last cascade's end, or the area's own range (300 m
//    in the desert) if that is further, and every step adds light. With the last cascade at 3x its
//      distance (200 to 600 m there), that was twice the way: a larger, stronger glow around the
//        sun, in the light's colour (orange to red in places), and haze over everything. So the
//          march ends where it would with the game's own distance, at cb9. FAR.ShaftGameReach.
static constexpr uint32_t FAR_SUN_SHAFT_PS_CRC        = 0x7deed2c5;

// FAR_ShaftLimits: how many cascades and steps the march has comes from the area's settings, and the
//   shader's loops trust them: a step length close to 0 or a wrong number of cascades makes a march
//     that keeps the GPU busy until Windows resets it. The game never means more than 4 cascades (nor
//       more than one spot light at a time, PS 70db2da2), and its nominal steps are 3 to 15 m long.
//         A safety limit: on 2026-12-23 a graphics card hung in this draw (FAR.Debug hangwatch), and
//           settings that slid through 0 between two areas were seen (a mistake in FAR, corrected),
//             but not the two together.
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
  int                           ps_debug      = 0;   // FAR.SkyShaftDebug 9 to 11, compiled into them

  SK_ComPtr <ID3D11SamplerState> cmp;       // Steady Sun Shafts: the shadow test's sampler
  bool                           cmp_failed = false;

  SK_ComPtr <ID3D11PixelShader> min_ps;     // the shadow atlas copy
  SK_FAR_Attempts               min_attempts;

  // Steady Sun Shafts: the shadow atlas, as bound for the game's copy (kept for the frame)
  SK_ComPtr <ID3D11ShaderResourceView> atlas_srv;
  ULONG64                              atlas_frame = 0;
  UINT                                 atlas_w     = 0; // as last logged
  UINT                                 atlas_h     = 0;

  // Fast Sky Shafts: the copy FAR's shader drew this frame (compared, never used), and the
  //   nearest caster to the sun in each cascade, worked out from it
  uintptr_t                             copy_res       = 0;
  ULONG64                               copy_frame     = 0;
  SK_ComPtr <ID3D11ComputeShader>       nearest_cs;
  SK_ComPtr <ID3D11Buffer>              nearest;
  SK_ComPtr <ID3D11Buffer>              nearest_copy;   // FAR.SkyShaftLog
  SK_ComPtr <ID3D11UnorderedAccessView> nearest_uav;
  SK_ComPtr <ID3D11ShaderResourceView>  nearest_srv;
  bool                                  nearest_failed = false;
  bool                                  nearest_copied = false;
  SK_ComPtr <ID3D11Texture2D>           tiles;          // the nearest of each 16x16 texels of the copy
  SK_ComPtr <ID3D11UnorderedAccessView> tiles_uav;
  SK_ComPtr <ID3D11ShaderResourceView>  tiles_srv;

  // Particle Sums: each cascade's particle terms, added up per dither value (4096 steps x 64 rows)
  SK_ComPtr <ID3D11ComputeShader>       sums_cs     [4];  // 1x, 2x, 4x, 8x steps
  bool                                  sums_failed [4] = { };
  SK_ComPtr <ID3D11Texture2D>           sums;
  SK_ComPtr <ID3D11UnorderedAccessView> sums_uav;
  SK_ComPtr <ID3D11ShaderResourceView>  sums_srv;
  bool                                  sums_tex_failed = false;
  UINT                                  tiles_w        = 0;
  UINT                                  tiles_h        = 0;

  // Where the march ends with a longer Sun Shadow Distance (cb9; FAR.ShaftGameReach)
  SK_ComPtr <ID3D11Buffer>              reach_cb;
  float                                 reach          = -1.0f;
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

  // Without it the game's copies only part of a larger atlas: the shafts of the wrong shadows
  if (state.min_ps.p != nullptr || (! state.min_attempts.begin (SK_GetFramesDrawn ())))
    return state.min_ps.p;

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

    state.min_attempts.failed = true;
    return nullptr;
  }

  if (FAILED (pDev->CreatePixelShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &state.min_ps.p)))
  {
    SK_LOG0 ( ( L"Could not create the sun shaft shadow shader" ), L"FAR PlugIn" );

    state.min_attempts.failed = true;
    return nullptr;
  }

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

  // Fast Sky Shafts: this target now holds FAR's copy of the whole atlas
  {
    auto& state = far_sun_shafts;

    SK_ComPtr <ID3D11RenderTargetView> pRTV;
    SK_ComPtr <ID3D11Resource>         pCopy;

    pDevCtx->OMGetRenderTargets (1, &pRTV.p, nullptr);

    if (pRTV.p != nullptr)
      pRTV->GetResource (&pCopy.p);

    state.copy_res   = reinterpret_cast <uintptr_t> (pCopy.p);
    state.copy_frame = SK_GetFramesDrawn ();
  }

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

  // FAR.SkyShaftDebug 9 to 11 are compiled in: made again when it changes
  const int debug = (__FAR_SkyShaftDebug >= 9 && __FAR_SkyShaftDebug <= 11) ? __FAR_SkyShaftDebug : 0;

  if (debug != state.ps_debug)
  {
    for ( auto& row : state.ps     ) for ( auto& ps : row ) ps.Release ();
    for ( auto& row : state.failed ) for ( auto& f  : row ) f = false;

    state.ps_debug = debug;
  }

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
    "cbuffer FAR_Reach              : register (b9)  { float4 g_Reach; }                         \n"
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
    "// Fast Sky Shafts: the nearest caster to the sun in each cascade, as FAR's pass stored it (bits\n"
    "//   that sort as the float does); none (0xFFFFFFFF, or 0 with nothing bound) gives a depth \n"
    "//     nothing is nearer than: no shortcut                                                  \n"
    "Buffer <uint> g_Shadow_Nearest : register (t13);                                            \n"
    "                                                                                            \n"
    "float nearest (uint k)                                                                      \n"
    "{                                                                                           \n"
    "  const uint e = g_Shadow_Nearest [k];                                                      \n"
    "                                                                                            \n"
    "  if (e == 0xFFFFFFFF || e == 0)                                                            \n"
    "    return -1e30;                                                                           \n"
    "                                                                                            \n"
    "  const float z = asfloat ((e & 0x80000000) ? (e & 0x7FFFFFFF) : ~e);                       \n"
    "                                                                                            \n"
    "  // A hair nearer: the copy's 16-bit floats are rounded to the nearest (at most 2^-11 of it)\n"
    "  return z - abs (z) * (1.0 / 1024.0) - 1e-7;                                               \n"
    "}                                                                                           \n"
    "                                                                                            \n"
    "// ... and in each 16x16 texels of the copy (128x128 of the 8192x8192 atlas)                \n"
    "Texture2D <float> g_Shadow_Tiles : register (t14);                                          \n"
    "                                                                                            \n"
    "// Whether no caster in cascade k is nearer the sun than the ray from view distance a to b (in\n"
    "//   its square): the ray's depth is deepest at an end, the tiles under it (and a texel of the\n"
    "//     atlas around it, which the test's four reach) no more than 2x2, else no answer       \n"
    "bool tiles_lit (uint k, float a, float b, float3 o, float3 v, float2 tiles, float2 reach)   \n"
    "{                                                                                           \n"
    "  const float3 qa  = o + a * v;                                                             \n"
    "  const float3 qb  = o + b * v;                                                             \n"
    "  const float2 off = float2 (k & 1, k >> 1) * 0.5 * tiles;                                  \n"
    "  const float2 lo  = min (qa.xy, qb.xy) * 0.5 * tiles + off - reach;                        \n"
    "  const float2 hi  = max (qa.xy, qb.xy) * 0.5 * tiles + off + reach;                        \n"
    "  const int2   t0  = (int2)clamp (floor (lo), off, off + tiles * 0.5 - 1.0);                \n"
    "  const int2   t1  = (int2)clamp (floor (hi), off, off + tiles * 0.5 - 1.0);                \n"
    "                                                                                            \n"
    "  if (any (t1 - t0 > 1))                                                                    \n"
    "    return false;                                                                           \n"
    "                                                                                            \n"
    "  const float n = min (min (g_Shadow_Tiles.Load (int3 (t0,         0)), g_Shadow_Tiles.Load (int3 (t1.x, t0.y, 0))),\n"
    "                       min (g_Shadow_Tiles.Load (int3 (t0.x, t1.y, 0)), g_Shadow_Tiles.Load (int3 (t1,         0))));\n"
    "                                                                                            \n"
    "  return max (qa.z, qb.z) < n - abs (n) * (1.0 / 1024.0) - 1e-7;                            \n"
    "}                                                                                           \n"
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
    "                                                                                            \n"
    "// Fast Sky Shafts, for each step: the copy itself (each texel the nearest of a block of the atlas)\n"
    "Texture2D <float> g_Shadow_Copy : register (t15);                                           \n"
    "                                                                                            \n"
    "// lit (), but first against the copy's texels over the four the test reads (csize: the copy's\n"
    "//   size, 0 for no check; crate: 1 / the atlas texels per copy texel): a point nearer the sun\n"
    "//     than all of them is lit, 1 as the test gives, without reading the atlas              \n"
    "float lit_fast (float3 q, uint k, float2 size, float2 csize, float2 crate)                  \n"
    "{                                                                                           \n"
    "  // (One way out: FXC handles a return inside a branch of a function called in a loop badly)\n"
    "  bool sure = false;                                                                        \n"
    "                                                                                            \n"
    "  [branch]                                                                                  \n"
    "  if (csize.x > 0.0)                                                                        \n"
    "  {                                                                                         \n"
    "    const float2 tile = float2 (k & 1, k >> 1) * 0.5;                                       \n"
    "    const float2 uv   = clamp (q.xy * 0.5, 0.5 / size, 0.5 - 0.5 / size) + tile;            \n"
    "                                                                                            \n"
    "    // The test reads texels a0 and a0 + 1, give or take the sampler's own rounding (so from a0\n"
    "    //   to a0 + 2 here): 2x2 of the copy's texels hold them, from c0 on                    \n"
    "    const float2 a0 = max (floor (uv * size - 0.5 - 1.0 / 64.0), 0.0);                      \n"
    "    const float2 c0 = floor ((a0 + 0.5) * crate);                                           \n"
    "    const float4 g  = g_Shadow_Copy.GatherRed (g_Z_TexSampler, (c0 + 1.0) / csize);         \n"
    "    const float  n  = min (min (g.x, g.y), min (g.z, g.w));                                 \n"
    "                                                                                            \n"
    "    // (A hair nearer: the copy's 16-bit floats are rounded to the nearest)                 \n"
    "    sure = q.z < n - abs (n) * (1.0 / 1024.0) - 1e-7;                                       \n"
    "  }                                                                                         \n"
    "                                                                                            \n"
    "  float l = 1.0;                                                                            \n"
    "                                                                                            \n"
    "  [branch]                                                                                  \n"
    "  if (! sure)                                                                               \n"
    "    l = lit (q, k, size);                                                                   \n"
    "                                                                                            \n"
    "  return l;                                                                                 \n"
    "}                                                                                           \n"
    "#endif                                                                                      \n"
    "                                                                                            \n"
    "#if TEST                                                                                    \n"
    "// Particle Sums: FAR's table of the particle terms of each cascade's steps with each dither\n"
    "//   value (row c * 16 + j), added up: at i, those of steps i, i - 4, i - 8 ... down to i & 3,\n"
    "//     made this frame with this march's own step distances; none bound: width 0            \n"
    "Texture2D <float> g_Particle_Sums : register (t16);                                         \n"
    "                                                                                            \n"
    "float psum (uint row, int i)                                                                \n"
    "{                                                                                           \n"
    "  return (i >= 0) ? g_Particle_Sums.Load (int3 (i, row, 0)) : 0.0;                          \n"
    "}                                                                                           \n"
    "                                                                                            \n"
    "// The particle terms of steps a, a + stride, a + 2 * stride ... below n (stride 1 or 4)    \n"
    "float particles (uint row, uint a, uint n, uint stride)                                     \n"
    "{                                                                                           \n"
    "  float s = 0.0;                                                                            \n"
    "                                                                                            \n"
    "  [unroll]                                                                                  \n"
    "  for (uint k = 0; k < 4; ++k)                                                              \n"
    "  {                                                                                         \n"
    "    const uint b = a + k;                                                                   \n"
    "                                                                                            \n"
    "    if ((k & (stride - 1)) == 0 && b < n)                                                   \n"
    "      s += psum (row, (int)(b + ((n - 1 - b) & ~3u))) - psum (row, (int)b - 4);             \n"
    "  }                                                                                         \n"
    "                                                                                            \n"
    "  return s;                                                                                 \n"
    "}                                                                                           \n"
    "#endif                                                                                      \n"
    "                                                                                            \n"
    "float4 main (float4 pos : SV_Position, float2 uv_in : TEXCOORD0) : SV_Target                \n"
    "{                                                                                           \n"
    "  const float2 uv    = uv_in - (0.25 / g_TargetUvParam.zw) * Near_Far_Stepnum [0].w;        \n"
    "  const float  depth = g_Z_Tex.Sample (g_Z_TexSampler, uv).x * g_CameraParam.y              \n"
    "                                                              + g_CameraParam.x;            \n"
    "                                                                                            \n"
    "  // The game's cascades: 2 or 4. Never more, whatever is in the buffer (FAR_ShaftLimits)   \n"
    "  const uint   count = min ((uint)LightColor [0].w, 4);                                     \n"
    "                                                                                            \n"
    "  // With a longer Sun Shadow Distance (g_Reach.x: the last cascade's end without it), the  \n"
    "  //   light ends where the game would end it: there, or at the area's own range if further \n"
    "  const float  stop  = (g_Reach.x > 0.0) ? max (g_Reach.x, 1.0 / LightDirView_Range15.w)    \n"
    "                                         : 1e30;                                            \n"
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
    "  // Fast Sky Shafts, for each step: the copy's size (0: no check) and 1 / the atlas texels per\n"
    "  //   copy texel, for a copy that FAR's copy shader made from blocks of 2x2 to 64x64       \n"
    "  float2 csize;                                                                             \n"
    "  g_Shadow_Copy.GetDimensions (csize.x, csize.y);                                           \n"
    "                                                                                            \n"
    "  const uint2  cblock = uint2 (sw, sh) / max ((uint2)csize, 1);                             \n"
    "  const bool   cfast  = csize.x > 0.0 && all (cblock >= 2) && all (cblock <= 64);           \n"
    "  const float2 crate  = cfast ? 1.0 / (float2)cblock : 0.0;                                 \n"
    "                                                                                            \n"
    "  csize = cfast ? csize : 0.0;                                                              \n"
    "  // Particle Sums: whether FAR's table is bound                                            \n"
    "  uint pw, ph;                                                                              \n"
    "  g_Particle_Sums.GetDimensions (pw, ph);                                                   \n"
    "                                                                                            \n"
    "  const bool sums = pw >= 4096 && ph >= 64;                                                 \n"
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
    "                                                                                            \n"
    "  // Fast Sky Shafts: past this view distance every step is lit, as in each cascade the ray has\n"
    "  //   left the square or is nearer the sun than anything in it (its depth falls along the ray\n"
    "  //     while it heads for the sun, and otherwise is deepest where it leaves the square)   \n"
    "  float lit_from = -1e30;                                                                   \n"
    "                                                                                            \n"
    "  float2 tiles;                                                                             \n"
    "  g_Shadow_Tiles.GetDimensions (tiles.x, tiles.y);                                          \n"
    "                                                                                            \n"
    "  // Two texels of the atlas in tiles: past what the test's four texels reach               \n"
    "  const float2 reach = 2.0 * tiles / size;                                                  \n"
    "                                                                                            \n"
    "  // The march's first and last distance                                                    \n"
    "  const float d0 = Near_Far_Stepnum [0].x;                                                  \n"
    "  const float d1 = min (Near_Far_Stepnum [max (count, 1) - 1].y, stop);                     \n"
    "                                                                                            \n"
    "  // Where each cascade weighs 1 (no cascade after it is read there): its square, shrunk to where\n"
    "  //   the square does not fade out (a hair more), or up to the distance where it starts fading\n"
    "  float full0 [4], full1 [4];                                                               \n"
    "                                                                                            \n"
    "  [unroll]                                                                                  \n"
    "  for (uint f = 0; f < 4; ++f)                                                              \n"
    "  {                                                                                         \n"
    "#if TEST == 2                                                                               \n"
    "    const float  h  = (f + 1 >= count) ? 0.5 : ((f + 2 == count) ? 0.25 : 0.4);             \n"
    "    const float2 s  = (abs (v [f].xy) > 1e-20) ? v [f].xy : float2 (1e-20, 1e-20);          \n"
    "    const float2 e0 = (0.5 - h + 1e-4 - o [f].xy) / s;                                      \n"
    "    const float2 e1 = (0.5 + h - 1e-4 - o [f].xy) / s;                                      \n"
    "                                                                                            \n"
    "    full0 [f] = max (min (e0.x, e1.x), min (e0.y, e1.y));                                   \n"
    "    full1 [f] = min (max (e0.x, e1.x), max (e0.y, e1.y));                                   \n"
    "#else                                                                                       \n"
    "    full0 [f] = in0 [f];                                                                    \n"
    "    full1 [f] = (f + 1 >= count) ? in1 [f] :                                                \n"
    "                  min (in1 [f], (1.0 - ((f + 2 == count) ? 0.4 : 0.2)) * Near_Far_Stepnum [f].y * 0.9999);\n"
    "#endif                                                                                      \n"
    "  }                                                                                         \n"
    "                                                                                            \n"
    "  // Only where the march runs to its end with the pixel's surface past it: one that ends at a\n"
    "  //   surface ends among that surface's own texels, which the tiles never show lit         \n"
    "  const bool open = depth - 0.1 >= d1;                                                      \n"
    "                                                                                            \n"
    "  if (! open)                                                                               \n"
    "    lit_from = 1e30;                                                                        \n"
    "                                                                                            \n"
    "  [unroll]                                                                                  \n"
    "  for (uint m = 0; m < 4; ++m)                                                              \n"
    "  {                                                                                         \n"
    "    if (open && m < count && in0 [m] < in1 [m])                                             \n"
    "    {                                                                                       \n"
    "      const float zc = nearest (m);                                                         \n"
    "            float hi = in1 [m];                                                             \n"
    "                                                                                            \n"
    "      if (v [m].z < 0.0)                                                                    \n"
    "        hi = min (hi, (zc - o [m].z) / v [m].z);                                            \n"
    "      else if (o [m].z + in1 [m] * v [m].z < zc)                                            \n"
    "        hi = -1e30;                                                                         \n"
    "                                                                                            \n"
    "      // Not read where a cascade before it weighs 1: from the end of that on               \n"
    "      float lo = max (in0 [m], d0);                                                         \n"
    "                                                                                            \n"
    "      [unroll]                                                                              \n"
    "      for (uint r = 0; r < 2; ++r)                                                          \n"
    "      {                                                                                     \n"
    "        [unroll]                                                                            \n"
    "        for (uint j = 0; j < 3; ++j)                                                        \n"
    "        {                                                                                   \n"
    "          if (j < m && full0 [j] < lo && lo < full1 [j])                                    \n"
    "            lo = full1 [j];                                                                 \n"
    "        }                                                                                   \n"
    "      }                                                                                     \n"
    "                                                                                            \n"
    "      // Then back from there (or from the march's end) through the grid, as long as nothing\n"
    "      //   in the tiles under the ray is nearer the sun than it; in pieces just under a tile's\n"
    "      //     width with the test's reach (so under 2x2 tiles), at most 32                   \n"
    "      const float top = min (hi, d1);                                                       \n"
    "                                                                                            \n"
    "      if (zc > -1e29 && top <= lo)                                                          \n"
    "        hi = -1e30;                                                                         \n"
    "                                                                                            \n"
    "      else if (zc > -1e29)                                                                  \n"
    "      {                                                                                     \n"
    "        const float rate = max (abs (v [m].x) * tiles.x, abs (v [m].y) * tiles.y) * 0.5;    \n"
    "        const float len  = (0.98 - 2.0 * max (reach.x, reach.y)) / max (rate, 1e-6);        \n"
    "        const uint  n    = (uint)min (ceil ((top - lo) / len), 32.0);                       \n"
    "                                                                                            \n"
    "        float b = top;                                                                      \n"
    "                                                                                            \n"
    "        [loop]                                                                              \n"
    "        for (uint j = 0; j < n; ++j)                                                        \n"
    "        {                                                                                   \n"
    "          const float a = max (lo, b - len);                                                \n"
    "                                                                                            \n"
    "          if (! tiles_lit (m, a, b, o [m], v [m], tiles, reach))                            \n"
    "            break;                                                                          \n"
    "                                                                                            \n"
    "          b = a;                                                                            \n"
    "        }                                                                                   \n"
    "                                                                                            \n"
    "        hi = (b <= lo) ? -1e30 : b;                                                         \n"
    "      }                                                                                     \n"
    "                                                                                            \n"
    "      lit_from = max (lit_from, hi);                                                        \n"
    "    }                                                                                       \n"
    "  }                                                                                         \n"
    "#endif                                                                                      \n"
    "                                                                                            \n"
    "#if TEST                                                                                    \n"
    "  // Each 2x2 quad of pixels shares one march: each pixel takes every 4th step of it, all with\n"
    "  //   the quad's dither, and at the end each adds up the sums of the pixels in the quad at a\n"
    "  //     like depth to its own (within a tenth of the nearer one: ddx/ddy_fine), scaled up to\n"
    "  //       four. A quad all alike adds up all four, as each covers a quarter of the steps; a\n"
    "  //         pixel alone at its depth (an edge) has only its own quarter, which the game's blurs\n"
    "  //           after it (by depth) average with its like neighbours                         \n"
    "  const int2   pp   = (int2)pos.xy;                                                         \n"
    "  const float2 sgn  = float2 ((pp.x & 1) ? -1.0 : 1.0, (pp.y & 1) ? -1.0 : 1.0);            \n"
    "  const float  zx   = depth + sgn.x * ddx_fine (depth);                                     \n"
    "  const float  zy   = depth + sgn.y * ddy_fine (depth);                                     \n"
    "  const float  zxy  = zx    + sgn.y * ddy_fine (zx);                                        \n"
    "                                                                                            \n"
    "  // (FAR.SkyShaftDebug 9: all alike, edges or not: wrong at edges)                         \n"
    "  const bool   lx   = (SHAFT_DEBUG == 9) || abs (zx  - depth) <= min (zx,  depth) * 0.1;    \n"
    "  const bool   ly   = (SHAFT_DEBUG == 9) || abs (zy  - depth) <= min (zy,  depth) * 0.1;    \n"
    "  const bool   ld   = (SHAFT_DEBUG == 9) || abs (zxy - depth) <= min (zxy, depth) * 0.1;    \n"
    "  const uint   n    = 1 + (lx ? 1 : 0) + (ly ? 1 : 0) + (ld ? 1 : 0);                       \n"
    "                                                                                            \n"
    "  const int2   qp     = pp >> 1;                                                            \n"
    "  const uint   lane   = (uint)((pp.x & 1) | ((pp.y & 1) << 1));                             \n"
    "  const uint   stride = 4;                                                                  \n"
    "  const uint   jidx   = (uint)(((qp.y & 3) << 2) | (qp.x & 3));                             \n"
    "  const float  djit   = dither [jidx];                                                      \n"
    "#else                                                                                       \n"
    "  const uint   lane   = 0;                                                                  \n"
    "  const uint   stride = 1;                                                                  \n"
    "  const float  djit   = jit;                                                                \n"
    "#endif                                                                                      \n"
    "                                                                                            \n"
    "  float3 light = 0.0;                                                                       \n"
    "  uint   nfull = 0;   // (FAR.SkyShaftDebug 11: the steps fully tested)                     \n"
    "                                                                                            \n"
    "  [loop]                                                                                    \n"
    "  for (uint c = 0; c < count; ++c)                                                          \n"
    "  {                                                                                         \n"
    "    const float  limit = min (depth, min (Near_Far_Stepnum [c].y, stop)) - 0.1;             \n"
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
    "    // (FAR.SkyShaftDebug 10: no steps, only what comes before them; a test the compiler    \n"
    "    //   cannot see through, so it keeps all of that)                                       \n"
    "    const uint   steps = (SHAFT_DEBUG == 10 && asuint (g_TargetUvParam.x) != 0x7F7FFFFF) ? 0 :\n"
    "                         (len > 0.0) ? (uint)min (ceil (max (limit - first, 0.0) / len),    \n"
    "                                                  4096.0) : 0;                              \n"
    "                                                                                            \n"
    "    // Fast Sky Shafts: from the first step a hair past lit_from (the steps' own rounding) on,\n"
    "    //   each adds its particle term only, as the full step would (its unlit part is 0)     \n"
    "    const float  tail_d = lit_from * (1.0 + 1.0 / 65536.0) + 1e-3;                          \n"
    "    const uint   tail   = (len > 0.0 && tail_d > first) ?                                   \n"
    "                            (uint)min (ceil ((tail_d - first) / len), 4096.0) : 0;          \n"
    "    const uint   full   = min (steps, tail);                                                \n"
    "    uint         i      = lane;                                                             \n"
    "                                                                                            \n"
    "    [loop]                                                                                  \n"
    "    for (; i < full; i += stride)                                                           \n"
    "    {                                                                                       \n"
    "      const float d = first + i * len;                                                      \n"
    "      nfull += 1;                                                                           \n"
    "                                                                                            \n"
    "      // Each cascade in turn takes w of what the ones before it left (rest), and of that what\n"
    "      //   it finds in shadow is unlit; past every cascade, the rest is lit, as the game counts\n"
    "      //     it. (Kept as the unlit part, so that a step lit all through gives exactly 1, as the\n"
    "      //       particle-only steps of Fast Sky Shafts take it)                              \n"
    "      float unlit = 0.0;                                                                    \n"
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
    "            unlit += rest * w * (1.0 - lit_fast (q, k, size, csize, crate));                \n"
    "            rest  -= rest * w;                                                              \n"
    "          }                                                                                 \n"
    "        }                                                                                   \n"
    "      }                                                                                     \n"
    "                                                                                            \n"
    "      // Particle Sums: the table has every step's particle term; only the unlit parts are  \n"
    "      //   sampled here, and taken out                                                      \n"
    "      [branch]                                                                              \n"
    "      if (sums)                                                                             \n"
    "      {                                                                                     \n"
    "        if (unlit > 0.0)                                                                    \n"
    "          sum -= particle (d) * unlit;                                                      \n"
    "      }                                                                                     \n"
    "                                                                                            \n"
    "      else                                                                                  \n"
    "        sum += particle (d) * (1.0 - unlit);                                                \n"
    "    }                                                                                       \n"
    "                                                                                            \n"
    "    if (sums)                                                                               \n"
    "      sum += particles (c * 16 + jidx, lane, steps, stride);                                \n"
    "                                                                                            \n"
    "    else                                                                                    \n"
    "    {                                                                                       \n"
    "      [loop]                                                                                \n"
    "      for (; i < steps; i += stride)                                                        \n"
    "        sum += particle (first + i * len);                                                  \n"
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
    "      // Shadowed steps add nothing; past the edge of the cascade, all are lit. (At most 4096: a\n"
    "      //   step too short for the distance's precision never gets there)                    \n"
    "      uint taken = 0;                                                                       \n"
    "                                                                                            \n"
    "      [loop]                                                                                \n"
    "      while (p.w < limit && ! outside (p.xy) && taken++ < 4096)                             \n"
    "      {                                                                                     \n"
    "        if (p.z < g_Shadow_Tex.SampleLevel (g_Shadow_TexSampler, p.xy * 0.5 + tile, 0).x)   \n"
    "          sum += particle (p.w);                                                            \n"
    "        p += step;                                                                          \n"
    "      }                                                                                     \n"
    "                                                                                            \n"
    "      [loop]                                                                                \n"
    "      for (float d = p.w; d < limit && taken++ < 4096; d += step.w)                         \n"
    "        sum += particle (d);                                                                \n"
    "    }                                                                                       \n"
    "#endif                                                                                      \n"
    "                                                                                            \n"
    "    light += sum * phase * LightColor [c].xyz / SHAFT_STEPS;                                \n"
    "  }                                                                                         \n"
    "                                                                                            \n"
    "#if TEST                                                                                    \n"
    "  // The quad's sums: the pixel's, across, the other row's and diagonal; those at a like depth\n"
    "  const float3 across = light  + sgn.x * ddx_fine (light);                                  \n"
    "  const float3 down   = light  + sgn.y * ddy_fine (light);                                  \n"
    "  const float3 diag   = across + sgn.y * ddy_fine (across);                                 \n"
    "                                                                                            \n"
    "  light = (light + (lx ? across : 0.0) + (ly ? down : 0.0) + (ld ? diag : 0.0)) * (4.0 / n);\n"
    "#endif                                                                                      \n"
    "#if SHAFT_DEBUG == 10 && TEST                                                                \n"
    "  light += min (abs (lit_from), 1.0) * 1e-30;                                               \n"
    "#endif                                                                                      \n"
    "                                                                                            \n"
    "#if SHAFT_DEBUG == 11 && TEST                                                                \n"
    "  // Red: the steps this pixel tested fully (64: full), green: not all of its quad alike    \n"
    "  light = float3 (nfull / 64.0, (n < 4) ? 0.25 : 0.0, 0.0);                                 \n"
    "#endif                                                                                      \n"
    "                                                                                            \n"
    "  return float4 (light, 0.0);                                                               \n"
    "}                                                                                           \n";

  const char* const        scale [4] = { "1", "2", "4", "8" };
  const char* const        tests [3] = { "0", "1", "2" };
  const char* const        debugs [12] = { "0", "0", "0", "0", "0", "0", "0", "0", "0", "9", "10", "11" };
  const D3D_SHADER_MACRO defines [4] = { { "SHAFT_STEPS", scale [idx] },
                                         { "TEST",        tests [var] },
                                         { "SHAFT_DEBUG", debugs [debug] }, { nullptr, nullptr } };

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

bool __FAR_ShaftGameReach = true; // FAR.ShaftGameReach: the light ends where it would without Sun Shadow Distance
bool __FAR_FastSkyShafts = true; // Fast Sky Shafts (FAR.FastSkyShafts): no shadow tests where nothing can shadow the ray
int  __FAR_SkyShaftLog   = 0;    // FAR.SkyShaftLog: log the nearest casters of the next n frames
bool __FAR_ShaftSums      = true; // Particle Sums (FAR.ShaftSums): the march reads its particle terms from a table
int  __FAR_SkyShaftDebug = 0;    // FAR.SkyShaftDebug 1: every step taken as lit (wrong picture), 2: no check per step (to measure),
                                 //   3: no shafts, 4 to 7: 1, 2, 4 or 8 times the game's steps, 8: log the particle texture once,
                                 //   9: every quad shares its march, edges too (wrong at edges), 10: no steps (the set-up's
                                 //   cost), 11: a heat map (red: steps tested fully, green: a quad not all at a like depth)

// FAR.SkyShaftDebug 8: the particle texture the march reads (t12) and its sampler (s12), in the log
static void
SK_FAR_LogShaftParticles (ID3D11DeviceContext* pDevCtx, ID3D11Device* pDev)
{
  SK_ComPtr <ID3D11ShaderResourceView> pSRV;
  SK_ComPtr <ID3D11SamplerState>       pSmp;

  pDevCtx->PSGetShaderResources (12, 1, &pSRV.p);
  pDevCtx->PSGetSamplers        (12, 1, &pSmp.p);

  if (pSmp.p != nullptr)
  {
    D3D11_SAMPLER_DESC s = { };
    pSmp->GetDesc (&s);

    SK_LOG0 ( ( L"Sun shafts: particle sampler filter %x, address %d %d, lod %.1f to %.1f, bias %.2f",
                  s.Filter, s.AddressU, s.AddressV, s.MinLOD, s.MaxLOD, s.MipLODBias ), L"FAR PlugIn" );
  }

  SK_ComPtr <ID3D11Resource>  pRes;
  SK_ComPtr <ID3D11Texture2D> pTex;

  if (pSRV.p != nullptr)
    pSRV->GetResource (&pRes.p);

  if (pRes.p == nullptr || FAILED (pRes->QueryInterface (IID_PPV_ARGS (&pTex.p))))
  {
    SK_LOG0 ( ( L"Sun shafts: no particle texture" ), L"FAR PlugIn" );
    return;
  }

  D3D11_TEXTURE2D_DESC desc = { };
  pTex->GetDesc (&desc);

  SK_LOG0 ( ( L"Sun shafts: particle texture %ux%u, format %d, %u mips, %u in its array",
                desc.Width, desc.Height, desc.Format, desc.MipLevels, desc.ArraySize ), L"FAR PlugIn" );

  D3D11_TEXTURE2D_DESC sd = desc;
  sd.MipLevels      = 1;
  sd.ArraySize      = 1;
  sd.Usage          = D3D11_USAGE_STAGING;
  sd.BindFlags      = 0;
  sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  sd.MiscFlags      = 0;

  SK_ComPtr <ID3D11Texture2D> pStage;

  if (FAILED (pDev->CreateTexture2D (&sd, nullptr, &pStage.p)))
    return;

  pDevCtx->CopySubresourceRegion (pStage.p, 0, 0, 0, 0, pTex.p, 0, nullptr);

  D3D11_MAPPED_SUBRESOURCE m = { };

  if (FAILED (pDevCtx->Map (pStage.p, 0, D3D11_MAP_READ, 0, &m)))
    return;

  auto half = [](uint16_t h) -> float
  {
    const uint32_t e = (h >> 10) & 0x1F, f = h & 0x3FF;
    const float    v = (e == 0) ? ldexpf (static_cast <float> (f), -24) :
                                  ldexpf (static_cast <float> (f | 0x400), static_cast <int> (e) - 25);
    return (h & 0x8000) ? -v : v;
  };

  auto texel = [&](UINT x, UINT y) -> float
  {
    const uint8_t* row = static_cast <const uint8_t *> (m.pData) + static_cast <size_t> (y) * m.RowPitch;

    switch (desc.Format)
    {
      case DXGI_FORMAT_R8_UNORM:
      case DXGI_FORMAT_A8_UNORM:            return row [x] / 255.0f;
      case DXGI_FORMAT_R8G8_UNORM:          return row [x * 2] / 255.0f;
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return row [x * 4] / 255.0f;
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return row [x * 4 + 2] / 255.0f;
      case DXGI_FORMAT_R16_UNORM:           return reinterpret_cast <const uint16_t *> (row) [x] / 65535.0f;
      case DXGI_FORMAT_R16_FLOAT:           return half (reinterpret_cast <const uint16_t *> (row) [x]);
      case DXGI_FORMAT_R16G16_FLOAT:        return half (reinterpret_cast <const uint16_t *> (row) [x * 2]);
      case DXGI_FORMAT_R16G16B16A16_FLOAT:  return half (reinterpret_cast <const uint16_t *> (row) [x * 4]);
      case DXGI_FORMAT_R32_FLOAT:           return reinterpret_cast <const float *> (row) [x];
      case DXGI_FORMAT_R32G32B32A32_FLOAT:  return reinterpret_cast <const float *> (row) [x * 4];
      default:                              return -1.0f;
    }
  };

  // Rows 0, the middle and the last, at up to 64 points along each (the march reads v = 0)
  const UINT rows [3] = { 0, desc.Height / 2, desc.Height - 1 };
  const UINT every    = std::max (1U, desc.Width / 64);

  for ( UINT r : rows )
  {
    std::wstring line;

    for ( UINT x = 0; x < desc.Width; x += every )
      line += std::format (L" {:.4f}", texel (x, r));

    SK_LOG0 ( ( L"Sun shafts: particle row %u (every %u texels):%ls", r, every, line.c_str () ), L"FAR PlugIn" );
  }

  pDevCtx->Unmap (pStage.p, 0);
}

// Fast Sky Shafts: from the copy FAR drew of the atlas this frame, the nearest caster to the sun
//   in each 16x16 of its texels (state.tiles) and in each cascade (state.nearest); false if the
//     copy given is not that one (then the march takes no shortcut)
static bool
SK_FAR_ShaftNearestCasters ( ID3D11DeviceContext      *pDevCtx,
                             ID3D11Device             *pDev,
                             ID3D11ShaderResourceView *pCopySRV )
{
  auto& state = far_sun_shafts;

  if (pCopySRV == nullptr || pDev == nullptr || state.copy_res == 0 || state.copy_frame != SK_GetFramesDrawn ())
    return false;

  SK_ComPtr <ID3D11Resource>  pRes;
  SK_ComPtr <ID3D11Texture2D> pTex;

  pCopySRV->GetResource (&pRes.p);

  if ( reinterpret_cast <uintptr_t> (pRes.p) != state.copy_res ||
       FAILED (pRes->QueryInterface <ID3D11Texture2D> (&pTex.p)) )
    return false;

  D3D11_TEXTURE2D_DESC desc = { };
  pTex->GetDesc (&desc);

  if (desc.Width == 0 || desc.Height == 0 || (desc.Width % 32) != 0 || (desc.Height % 32) != 0)
    return false;

  if (state.nearest_cs.p == nullptr && (! state.nearest_failed))
  {
    state.nearest_failed = true;

    static constexpr char hlsl [] =
    "Texture2D <float>   g_Copy    : register (t0);                                                      \n"
    "RWBuffer  <uint>    g_Nearest : register (u0); // per cascade, bits that sort as the float does: 0-3 its\n"
    "                                               //   nearest; 4-7 its texels at 0 (counted from 0xFFFFFFFF);\n"
    "                                               //     8-11 its nearest above 0 (the last two for the log)\n"
    "RWTexture2D <float> g_Tiles   : register (u1); // the nearest of each 16x16 texels of the copy      \n"
    "                                                                                                    \n"
    "groupshared uint s_tile, s_above, s_zeros;                                                          \n"
    "                                                                                                    \n"
    "uint order (float f)                                                                                \n"
    "{                                                                                                   \n"
    "  const uint u = asuint (f);                                                                        \n"
    "                                                                                                    \n"
    "  return (u & 0x80000000) ? ~u : (u | 0x80000000);                                                  \n"
    "}                                                                                                   \n"
    "                                                                                                    \n"
    "// A group per tile, a thread per texel (the copy's size is a multiple of 32)                       \n"
    "[numthreads (16, 16, 1)]                                                                            \n"
    "void main (uint3 g : SV_GroupID, uint3 id : SV_DispatchThreadID, uint i : SV_GroupIndex)            \n"
    "{                                                                                                   \n"
    "  if (i == 0)                                                                                       \n"
    "  {                                                                                                 \n"
    "    s_tile  = 0xFFFFFFFF;                                                                           \n"
    "    s_above = 0xFFFFFFFF;                                                                           \n"
    "    s_zeros = 0;                                                                                    \n"
    "  }                                                                                                 \n"
    "                                                                                                    \n"
    "  GroupMemoryBarrierWithGroupSync ();                                                               \n"
    "                                                                                                    \n"
    "  const float z = g_Copy.Load (int3 (id.xy, 0));                                                    \n"
    "                                                                                                    \n"
    "  InterlockedMin (s_tile, order (z));                                                               \n"
    "                                                                                                    \n"
    "  if (z > 0.0) InterlockedMin (s_above, order (z));                                                 \n"
    "  else         InterlockedAdd (s_zeros, 1);                                                         \n"
    "                                                                                                    \n"
    "  GroupMemoryBarrierWithGroupSync ();                                                               \n"
    "                                                                                                    \n"
    "  if (i == 0)                                                                                       \n"
    "  {                                                                                                 \n"
    "    const uint e = s_tile;                                                                          \n"
    "                                                                                                    \n"
    "    g_Tiles [g.xy] = asfloat ((e & 0x80000000) ? (e & 0x7FFFFFFF) : ~e);                            \n"
    "                                                                                                    \n"
    "    uint w, h;                                                                                      \n"
    "    g_Copy.GetDimensions (w, h);                                                                    \n"
    "                                                                                                    \n"
    "    const uint k = (g.x * 16 >= w / 2 ? 1 : 0) + (g.y * 16 >= h / 2 ? 2 : 0);                       \n"
    "                                                                                                    \n"
    "    InterlockedMin (g_Nearest [k], e);                                                              \n"
    "                                                                                                    \n"
    "    if (s_zeros != 0)          InterlockedAdd (g_Nearest [k + 4], s_zeros);                         \n"
    "    if (s_above != 0xFFFFFFFF) InterlockedMin (g_Nearest [k + 8], s_above);                         \n"
    "  }                                                                                                 \n"
    "}                                                                                                   \n";

    SK_ComPtr <ID3DBlob> code, errors;

    if (FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_SunShaftNearest", nullptr, nullptr,
                                  "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)))
    {
      SK_LOG0 ( ( L"Could not compile the sun shafts' nearest caster shader: %hs",
                    errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                        : "no compiler" ), L"FAR PlugIn" );
      return false;
    }

    D3D11_BUFFER_DESC buf_desc  = { 12 * sizeof (UINT), D3D11_USAGE_DEFAULT,
                                    D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, 0, 0 };
    D3D11_BUFFER_DESC copy_desc = { 12 * sizeof (UINT), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };

    D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = { };
    uav_desc.Format             = DXGI_FORMAT_R32_UINT;
    uav_desc.ViewDimension      = D3D11_UAV_DIMENSION_BUFFER;
    uav_desc.Buffer.NumElements = 12;

    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = { };
    srv_desc.Format             = DXGI_FORMAT_R32_UINT;
    srv_desc.ViewDimension      = D3D11_SRV_DIMENSION_BUFFER;
    srv_desc.Buffer.NumElements = 12;

    if ( FAILED (pDev->CreateComputeShader       (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &state.nearest_cs.p)) ||
         FAILED (pDev->CreateBuffer              (&buf_desc,  nullptr, &state.nearest.p))                ||
         FAILED (pDev->CreateBuffer              (&copy_desc, nullptr, &state.nearest_copy.p))           ||
         FAILED (pDev->CreateUnorderedAccessView (state.nearest.p, &uav_desc, &state.nearest_uav.p))    ||
         FAILED (pDev->CreateShaderResourceView  (state.nearest.p, &srv_desc, &state.nearest_srv.p)) )
    {
      state.nearest_cs.Release  (); state.nearest.Release     (); state.nearest_copy.Release ();
      state.nearest_uav.Release (); state.nearest_srv.Release ();

      SK_LOG0 ( ( L"Could not create the sun shafts' nearest caster pass" ), L"FAR PlugIn" );
      return false;
    }

    state.nearest_failed = false;
  }

  if (state.nearest_cs.p == nullptr)
    return false;

  // The grid, a texel per 16x16 of the copy
  if (state.tiles_w != desc.Width / 16 || state.tiles_h != desc.Height / 16)
  {
    state.tiles_uav.Release ();
    state.tiles_srv.Release ();
    state.tiles.Release     ();

    state.tiles_w = 0;
    state.tiles_h = 0;

    D3D11_TEXTURE2D_DESC tiles_desc = { };
    tiles_desc.Width            = desc.Width  / 16;
    tiles_desc.Height           = desc.Height / 16;
    tiles_desc.MipLevels        = 1;
    tiles_desc.ArraySize        = 1;
    tiles_desc.Format           = DXGI_FORMAT_R32_FLOAT;
    tiles_desc.SampleDesc.Count = 1;
    tiles_desc.Usage            = D3D11_USAGE_DEFAULT;
    tiles_desc.BindFlags        = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;

    if ( FAILED (pDev->CreateTexture2D           (&tiles_desc, nullptr, &state.tiles.p))         ||
         FAILED (pDev->CreateUnorderedAccessView (state.tiles.p, nullptr, &state.tiles_uav.p))   ||
         FAILED (pDev->CreateShaderResourceView  (state.tiles.p, nullptr, &state.tiles_srv.p)) )
    {
      state.tiles_uav.Release ();
      state.tiles_srv.Release ();
      state.tiles.Release     ();

      return false;
    }

    state.tiles_w = tiles_desc.Width;
    state.tiles_h = tiles_desc.Height;

    SK_LOG0 ( ( L"Sun shafts: nearest casters in a %lux%lu grid over the %lux%lu shadow copy (Fast Sky Shafts)",
                  state.tiles_w, state.tiles_h, desc.Width, desc.Height ), L"FAR PlugIn" );
  }

  // FAR.SkyShaftLog: the nearest casters of a frame before
  if (state.nearest_copied)
  {
    D3D11_MAPPED_SUBRESOURCE mapped = { };

    if (SUCCEEDED (pDevCtx->Map (state.nearest_copy.p, 0, D3D11_MAP_READ, 0, &mapped)))
    {
      const UINT* stored = static_cast <const UINT *> (mapped.pData);

      auto depth = [](UINT e) -> float
      {
        const UINT bits = (e & 0x80000000) ? (e & 0x7FFFFFFF) : ~e;
        float      z    = -1.0f;

        if (e != 0xFFFFFFFF)
          memcpy (&z, &bits, sizeof (float));

        return z;
      };

      SK_LOG0 ( ( L"Sun shafts: nearest casters to the sun per cascade %.6f %.6f %.6f %.6f (-1: none); "
                  L"texels at 0: %u %u %u %u; nearest above 0: %.6f %.6f %.6f %.6f",
                    depth (stored [0]), depth (stored [1]), depth (stored [2]), depth (stored [3]),
                    stored [4] + 1, stored [5] + 1, stored [6] + 1, stored [7] + 1,
                    depth (stored [8]), depth (stored [9]), depth (stored [10]), depth (stored [11]) ), L"FAR PlugIn" );

      pDevCtx->Unmap (state.nearest_copy.p, 0);
    }

    state.nearest_copied = false;
  }

  SK_ComPtr <ID3D11ComputeShader>       pCS;
  SK_ComPtr <ID3D11ShaderResourceView>  pCSSRV;
  SK_ComPtr <ID3D11UnorderedAccessView> pCSUAV [2];

  pDevCtx->CSGetShader               (&pCS.p, nullptr, nullptr);
  pDevCtx->CSGetShaderResources      (0, 1, &pCSSRV.p);
  pDevCtx->CSGetUnorderedAccessViews (0, 2, &pCSUAV [0].p);

  static constexpr UINT none [4] = { 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF };
  pDevCtx->ClearUnorderedAccessViewUint (state.nearest_uav.p, none);

  // FAR.SkyShaftDebug 1: the nearest casters at 1e30 (bits 0xF149F2CA), so every step is lit
  if (__FAR_SkyShaftDebug == 1)
  {
    static constexpr UINT all_lit [4] = { 0xF149F2CA, 0xF149F2CA, 0xF149F2CA, 0xF149F2CA };
    pDevCtx->ClearUnorderedAccessViewUint (state.nearest_uav.p, all_lit);
  }

  else
  {
    ID3D11UnorderedAccessView* uavs [2] = { state.nearest_uav.p, state.tiles_uav.p };

    pDevCtx->CSSetShader               (state.nearest_cs.p, nullptr, 0);
    pDevCtx->CSSetShaderResources      (0, 1, &pCopySRV);
    pDevCtx->CSSetUnorderedAccessViews (0, 2, uavs, nullptr);

    _D3D11_Dispatch_Original (pDevCtx, desc.Width / 16, desc.Height / 16, 1);

    ID3D11UnorderedAccessView* game_uavs [2] = { pCSUAV [0].p, pCSUAV [1].p };

    pDevCtx->CSSetUnorderedAccessViews (0, 2, game_uavs, nullptr);
    pDevCtx->CSSetShaderResources      (0, 1, &pCSSRV.p);
    pDevCtx->CSSetShader               (pCS.p, nullptr, 0);
  }

  if (__FAR_SkyShaftLog > 0)
  {
    --__FAR_SkyShaftLog;

    pDevCtx->CopyResource (state.nearest_copy.p, state.nearest.p);
    state.nearest_copied = true;
  }

  return true;
}

// Particle Sums: each step of the march adds the particle texture at its view distance (u = d /
//   150 m, clamped, so past 150 m it is the same at every step), and that distance is the same
//     for every pixel with the same dither value: cascade c's step i is at Near_Far_Stepnum [c].x
//       + (dither + i) * its step length, whatever the pixel. Only where its ray ends differs. So
//         a pass works out, for each cascade and each of the 16 dither values, the particle terms
//           of all steps (up to the march's 4096) with the march's own arithmetic, texture and
//             sampler, and adds them up (each pixel of a 2x2 quad takes every 4th step: so each
//               sum is of steps i, i - 4, i - 8 ...); the march then reads the sum over any of its
//                 stretches as two values, and samples the texture only where a step is in
//                   shadow (to take that part out). The sky's ~270 steps (8x) were each a sample.
//                     The sums are added in another order than the march's, so they can differ in
//                       their last bits. FAR.ShaftSums.
static ID3D11ShaderResourceView*
SK_FAR_ShaftParticleSums (ID3D11DeviceContext* pDevCtx, ID3D11Device* pDev, int steps)
{
  auto& state = far_sun_shafts;

  const int idx = (steps >= 8) ? 3 : (steps >= 4) ? 2 : (steps >= 2) ? 1 : 0;

  if (state.sums_cs [idx].p == nullptr && (! state.sums_failed [idx]))
  {
    state.sums_failed [idx] = true;

    static constexpr char hlsl [] =
    "cbuffer CB : register (b8) { float4 Near_Far_Stepnum [4];                                           \n"
    "                             float4 LightColor       [4];                                           \n"
    "                             float4 LightDirView_Range15;                                           \n"
    "                             float4 ScatterParam_Range7; }                                          \n"
    "                                                                                                    \n"
    "SamplerState        g_Particle_TexSampler : register (s12);                                         \n"
    "Texture2D           g_Particle_Tex        : register (t12);                                         \n"
    "RWTexture2D <float> g_Sums                : register (u0);                                          \n"
    "                                                                                                    \n"
    "// The march's (FAR_SunShafts)                                                                      \n"
    "static const float dither [16] = { 0.0,    0.5,    0.125,  0.625,  0.75,   0.25,   0.875,  0.375,   \n"
    "                                   0.1875, 0.6875, 0.0625, 0.5625, 0.9375, 0.4375, 0.8125, 0.3125 };\n"
    "                                                                                                    \n"
    "groupshared float4 s_scan [256];                                                                    \n"
    "                                                                                                    \n"
    "// A group per cascade and dither value (row c * 16 + j), a thread per 16 steps of it              \n"
    "[numthreads (256, 1, 1)]                                                                            \n"
    "void main (uint3 g : SV_GroupID, uint t : SV_GroupIndex)                                            \n"
    "{                                                                                                   \n"
    "  const uint   c     = g.x >> 4;                                                                    \n"
    "  const uint   j     = g.x & 15;                                                                    \n"
    "                                                                                                    \n"
    "  // As the march works out its steps                                                              \n"
    "  const float  len   = (Near_Far_Stepnum [c].y - Near_Far_Stepnum [c].x)                            \n"
    "                     / (Near_Far_Stepnum [c].z * SHAFT_STEPS);                                      \n"
    "  const float  first = Near_Far_Stepnum [c].x + dither [j] * len;                                   \n"
    "                                                                                                    \n"
    "  // The march takes at most ceil (Near_Far_Stepnum [c].z * SHAFT_STEPS) of them                   \n"
    "  const bool   used  = c < (uint)LightColor [0].w && len > 0.0;                                     \n"
    "  const float  most  = used ? min (ceil (Near_Far_Stepnum [c].z * SHAFT_STEPS) + 1.0, 4096.0) : 0.0; \n"
    "                                                                                                    \n"
    "  float run [16];                                                                                   \n"
    "                                                                                                    \n"
    "  [unroll]                                                                                          \n"
    "  for (uint k = 0; k < 16; ++k)                                                                     \n"
    "  {                                                                                                 \n"
    "    const uint  i = t * 16 + k;                                                                     \n"
    "    const float d = first + i * len;                                                                \n"
    "    const float f = ((float)i < most) ?                                                             \n"
    "      g_Particle_Tex.SampleLevel (g_Particle_TexSampler,                                            \n"
    "                                  float2 (d * LightDirView_Range15.w, 0.0), 0).x : 0.0;             \n"
    "                                                                                                    \n"
    "    run [k] = f;                                                                                    \n"
    "  }                                                                                                 \n"
    "                                                                                                    \n"
    "  // Added up within each lane                                                                     \n"
    "  [unroll]                                                                                          \n"
    "  for (uint r = 4; r < 16; ++r)                                                                     \n"
    "    run [r] += run [r - 4];                                                                         \n"
    "                                                                                                    \n"
    "  // Each lane's (i & 3) total over the threads before this one                                    \n"
    "  s_scan [t] = float4 (run [12], run [13], run [14], run [15]);                                     \n"
    "                                                                                                    \n"
    "  GroupMemoryBarrierWithGroupSync ();                                                               \n"
    "                                                                                                    \n"
    "  [unroll]                                                                                          \n"
    "  for (uint o = 1; o < 256; o <<= 1)                                                                \n"
    "  {                                                                                                 \n"
    "    const float4 v = (t >= o) ? s_scan [t - o] : 0.0;                                               \n"
    "                                                                                                    \n"
    "    GroupMemoryBarrierWithGroupSync ();                                                             \n"
    "                                                                                                    \n"
    "    s_scan [t] += v;                                                                                \n"
    "                                                                                                    \n"
    "    GroupMemoryBarrierWithGroupSync ();                                                             \n"
    "  }                                                                                                 \n"
    "                                                                                                    \n"
    "  const float4 before = (t > 0) ? s_scan [t - 1] : 0.0;                                             \n"
    "                                                                                                    \n"
    "  [unroll]                                                                                          \n"
    "  for (uint m = 0; m < 16; ++m)                                                                     \n"
    "    g_Sums [uint2 (t * 16 + m, g.x)] = run [m] + before [m & 3];                                    \n"
    "}                                                                                                   \n";

    const char* const        scale [4] = { "1", "2", "4", "8" };
    const D3D_SHADER_MACRO defines [2] = { { "SHAFT_STEPS", scale [idx] }, { nullptr, nullptr } };

    SK_ComPtr <ID3DBlob> code, errors;

    if (FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_SunShaftSums", defines, nullptr,
                                  "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)) ||
        FAILED (pDev->CreateComputeShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &state.sums_cs [idx].p)))
    {
      SK_LOG0 ( ( L"Could not make the sun shafts' particle sum shader: %hs",
                    errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                        : "no compiler" ), L"FAR PlugIn" );
      return nullptr;
    }

    state.sums_failed [idx] = false;
  }

  if (state.sums_cs [idx].p == nullptr)
    return nullptr;

  if (state.sums.p == nullptr && (! state.sums_tex_failed))
  {
    state.sums_tex_failed = true;

    D3D11_TEXTURE2D_DESC desc = { };
    desc.Width            = 4096;
    desc.Height           = 64;
    desc.MipLevels        = 1;
    desc.ArraySize        = 1;
    desc.Format           = DXGI_FORMAT_R32_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage            = D3D11_USAGE_DEFAULT;
    desc.BindFlags        = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;

    if ( FAILED (pDev->CreateTexture2D           (&desc, nullptr, &state.sums.p))         ||
         FAILED (pDev->CreateUnorderedAccessView (state.sums.p, nullptr, &state.sums_uav.p)) ||
         FAILED (pDev->CreateShaderResourceView  (state.sums.p, nullptr, &state.sums_srv.p)) )
    {
      state.sums_uav.Release ();
      state.sums_srv.Release ();
      state.sums.Release     ();

      SK_LOG0 ( ( L"Could not create the sun shafts' particle sums" ), L"FAR PlugIn" );
      return nullptr;
    }

    state.sums_tex_failed = false;

    SK_LOG0 ( ( L"Sun shafts: the march reads its particle terms from a table (Particle Sums)" ),
                L"FAR PlugIn" );
  }

  if (state.sums.p == nullptr)
    return nullptr;

  // The march's own: its cascades (cb8), the particle texture (t12) and its sampler (s12)
  SK_ComPtr <ID3D11Buffer>             pCB;
  SK_ComPtr <ID3D11ShaderResourceView> pParticles;
  SK_ComPtr <ID3D11SamplerState>       pSampler;

  pDevCtx->PSGetConstantBuffers (8,  1, &pCB.p);
  pDevCtx->PSGetShaderResources (12, 1, &pParticles.p);
  pDevCtx->PSGetSamplers        (12, 1, &pSampler.p);

  if (pCB.p == nullptr || pParticles.p == nullptr || pSampler.p == nullptr)
    return nullptr;

  SK_ComPtr <ID3D11ComputeShader>       pCS;
  SK_ComPtr <ID3D11Buffer>              pCSCB;
  SK_ComPtr <ID3D11ShaderResourceView>  pCSSRV;
  SK_ComPtr <ID3D11SamplerState>        pCSSampler;
  SK_ComPtr <ID3D11UnorderedAccessView> pCSUAV;

  pDevCtx->CSGetShader               (&pCS.p, nullptr, nullptr);
  pDevCtx->CSGetConstantBuffers      (8,  1, &pCSCB.p);
  pDevCtx->CSGetShaderResources      (12, 1, &pCSSRV.p);
  pDevCtx->CSGetSamplers             (12, 1, &pCSSampler.p);
  pDevCtx->CSGetUnorderedAccessViews (0,  1, &pCSUAV.p);

  pDevCtx->CSSetShader               (state.sums_cs [idx].p, nullptr, 0);
  pDevCtx->CSSetConstantBuffers      (8,  1, &pCB.p);
  pDevCtx->CSSetShaderResources      (12, 1, &pParticles.p);
  pDevCtx->CSSetSamplers             (12, 1, &pSampler.p);
  pDevCtx->CSSetUnorderedAccessViews (0,  1, &state.sums_uav.p, nullptr);

  _D3D11_Dispatch_Original (pDevCtx, 64, 1, 1);

  pDevCtx->CSSetUnorderedAccessViews (0,  1, &pCSUAV.p, nullptr);
  pDevCtx->CSSetSamplers             (12, 1, &pCSSampler.p);
  pDevCtx->CSSetShaderResources      (12, 1, &pCSSRV.p);
  pDevCtx->CSSetConstantBuffers      (8,  1, &pCSCB.p);
  pDevCtx->CSSetShader               (pCS.p, nullptr, 0);

  return state.sums_srv.p;
}

// Where the march ends (cb9 of FAR's shader), nullptr to leave that to the cascades
static ID3D11Buffer*
SK_FAR_GetShaftReach (ID3D11Device* pDev)
{
  auto& state = far_sun_shafts;

  const float reach = __FAR_ShaftGameReach ? SK_FAR_GameShadowReach () : 0.0f;

  if (reach <= 0.0f)
    return nullptr;

  // It changes with the area and the setting only
  if (state.reach_cb.p == nullptr || state.reach != reach)
  {
    const float data [4] = { reach };

    D3D11_BUFFER_DESC desc = { };
    desc.ByteWidth         = sizeof (data);
    desc.Usage             = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags         = D3D11_BIND_CONSTANT_BUFFER;

    const D3D11_SUBRESOURCE_DATA init = { data, 0, 0 };

    state.reach_cb.Release ();

    if (FAILED (pDev->CreateBuffer (&desc, &init, &state.reach_cb.p)))
      return nullptr;

    state.reach = reach;
  }

  return state.reach_cb.p;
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

  // FAR.SkyShaftDebug 3: no shafts (the target cleared), to see what they add to the picture
  if (__FAR_SkyShaftDebug == 3)
  {
    SK_ComPtr <ID3D11RenderTargetView> pRTV;
    pDevCtx->OMGetRenderTargets (1, &pRTV.p, nullptr);

    static constexpr float zero [4] = { };

    if (pRTV.p != nullptr)
      pDevCtx->ClearRenderTargetView (pRTV.p, zero);

    return true;
  }

  // FAR.SkyShaftDebug 8: the particle texture, once
  if (__FAR_SkyShaftDebug == 8 && pDev.p != nullptr)
  {
    __FAR_SkyShaftDebug = 0;
    SK_FAR_LogShaftParticles (pDevCtx, pDev.p);
  }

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

  // (FAR.SkyShaftDebug 4 to 7: 1x to 8x, to time them)
  const int steps = (__FAR_SkyShaftDebug >= 4 && __FAR_SkyShaftDebug <= 7) ?
                      (1 << (__FAR_SkyShaftDebug - 4)) : __FAR_ShaftSteps;

  ID3D11PixelShader* pOurPS =
    (pDev.p != nullptr) ? SK_FAR_GetSunShaftShader (pDev.p, steps, test) : nullptr;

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

  // Fast Sky Shafts: the nearest casters at t13, or nothing there (no shortcut)...
  SK_ComPtr <ID3D11ShaderResourceView> pGameT13 [3];
  ID3D11ShaderResourceView*            pNearest = nullptr;

  if (steady)
  {
    if (__FAR_FastSkyShafts && SK_FAR_ShaftNearestCasters (pDevCtx, pDev.p, pGameShadow.p))
      pNearest = state.nearest_srv.p;

    // ... the grid at t14, and the copy at t15 for each step's check (FAR.SkyShaftDebug 2: none)
    ID3D11ShaderResourceView* nearest [3] =
      { pNearest,
        pNearest != nullptr                                ? state.tiles_srv.p : nullptr,
        pNearest != nullptr && __FAR_SkyShaftDebug != 2   ? pGameShadow.p     : nullptr };

    pDevCtx->PSGetShaderResources (13, 3, &pGameT13 [0].p);
    pDevCtx->PSSetShaderResources (13, 3, nearest);
  }

  // Particle Sums at t16, or nothing there (the march samples every step)
  SK_ComPtr <ID3D11ShaderResourceView> pGameT16;

  if (steady)
  {
    ID3D11ShaderResourceView* pSums =
      (__FAR_ShaftSums && pDev.p != nullptr) ? SK_FAR_ShaftParticleSums (pDevCtx, pDev.p, steps) : nullptr;

    pDevCtx->PSGetShaderResources (16, 1, &pGameT16.p);
    pDevCtx->PSSetShaderResources (16, 1, &pSums);
  }

  // Where the march ends with a longer Sun Shadow Distance, or nothing there (reads as 0)
  ID3D11Buffer*            pReach = SK_FAR_GetShaftReach (pDev.p);
  SK_ComPtr <ID3D11Buffer> pGameCB9;

  pDevCtx->PSGetConstantBuffers (9, 1, &pGameCB9.p);
  pDevCtx->PSSetConstantBuffers (9, 1, &pReach);

  pDevCtx->PSSetShader  (pOurPS, nullptr, 0);
  _D3D11_Draw_Original  (pDevCtx, VertexCount, StartVertexLocation);
  pDevCtx->PSSetShader  (pPS.p,  nullptr, 0);

  pDevCtx->PSSetConstantBuffers (9, 1, &pGameCB9.p);

  if (steady)
  {
    pDevCtx->PSSetShaderResources (11, 1, &pGameShadow.p);
    pDevCtx->PSSetShaderResources (16, 1, &pGameT16.p);
    ID3D11ShaderResourceView* game [3] = { pGameT13 [0].p, pGameT13 [1].p, pGameT13 [2].p };

    pDevCtx->PSSetShaderResources (13, 3, game);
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
  SK_FAR_Attempts               attempts;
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

// Its size, of the same record
static size_t
SK_FAR_ReadShaderBytecodeSize (uintptr_t desc, const void* pShader, uint32_t crc)
{
  __try
  {
    const auto* pDesc = reinterpret_cast <const far_sk_shader_desc_s *> (desc);

    return pDesc->crc32c == crc && static_cast <const void *> (pDesc->pShader) == pShader ? pDesc->bytecode.size ()
                                                                                          : 0;
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return 0;
  }
}

std::vector <uint8_t>
SK_FAR_GetShaderBytecode (ID3D11PixelShader* pPS, uint32_t crc)
{
  uintptr_t desc = 0;
  UINT      size = sizeof (desc);

  if ( FAILED (pPS->GetPrivateData (SKID_D3D11KnownShaderDesc, &size, &desc)) ||
       size != sizeof (desc) || desc == 0 )
    return { };

  const size_t length =
    SK_FAR_ReadShaderBytecodeSize (desc, pPS, crc);

  if (length < 32 || length > 1024 * 1024)
    return { };

  std::vector <uint8_t> code (length);

  if ( (! SK_FAR_ReadShaderBytecode (desc, pPS, crc, code.data (), code.size ())) ||
       SK_FAR_Crc32c (code.data (), code.size ()) != crc )
    return { };

  return code;
}

static ID3D11PixelShader*
SK_FAR_GetSpotShaftShader (ID3D11Device* pDev, ID3D11PixelShader* pGamePS)
{
  auto& state = far_spot_shafts;

  if (state.ps.p != nullptr || (! state.attempts.begin (SK_GetFramesDrawn ())))
    return state.ps.p;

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

    state.attempts.failed = true;
    return nullptr;
  }

  if (! SK_FAR_PatchSpotShaftShader (code))
  {
    SK_LOG0 ( ( L"Spot light shafts: the game's shader is not the one FAR corrects" ), L"FAR PlugIn" );

    state.attempts.failed = true;
    return nullptr;
  }

  if (FAILED (pDev->CreatePixelShader (code.data (), code.size (), nullptr, &state.ps.p)))
  {
    SK_LOG0 ( ( L"Could not create the spot light shaft shader" ), L"FAR PlugIn" );

    state.attempts.failed = true;
    return nullptr;
  }

  SK_LOG0 ( ( L"Spot light shafts: drawn with FAR's copy of the game's shader, whose march "
              L"always ends" ), L"FAR PlugIn" );

  return state.ps.p;
}

// Called at every draw of up to 6 vertices or indices: binds FAR's copy of the spot lights'
//   shaft shader for the draw if the game's is bound (scope puts the game's back after it)
void
SK_FAR_UseSpotShaftShader ( ID3D11DeviceContext     *pDevCtx,
                            SK_FAR_PixelShaderScope& scope )
{
  auto& state = far_spot_shafts;

  if (state.attempts.failed || (! __FAR_SpotShaftGuard))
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

//////////////////////////////////////////////////////////////////////////////
// The vignette, the darkened edges of the picture (Disable Vignette)
//
//   In the world it is part of the tone mapper, worked out for each pixel (SK_FAR_PatchVignetteShader):
//     the scene is multiplied by it, then the bloom is added. FAR draws with a copy of the game's
//       shader that multiplies by 1.
//
//   Over menus and hacking, the UI also draws a picture of one across the screen: 2134x1200 texels
//     of the 4096x4096 sheet that has the film grain above it and the grid's lines below, with its
//       brightness as the opacity of black. That draw is left out.
static constexpr uint32_t FAR_TONEMAP_PS_CRC [] = { 0x7fd47208,   // SDR
                                                    0x26363039,   // HDR
                                                    0xa3b040a5,   // Simple
                                                    0x85e0a27b }; // HDR, "hdrwin"

struct far_vignette_s {
  struct tonemap_s {
    SK_ComPtr <ID3D11PixelShader> game_ps, ps;
    bool                          failed = false;
  } tonemap [std::size (FAR_TONEMAP_PS_CRC)];

  SK_ComPtr <ID3D11Texture2D>     asking, read; // The sheet being looked at, and its four blocks
} static far_vignette;

void
SK_FAR_UseVignetteShader ( ID3D11DeviceContext     *pDevCtx,
                           SK_FAR_PixelShaderScope& scope )
{
  SK_ComPtr <ID3D11PixelShader> pPS;

  const uint32_t crc =
    SK_FAR_GetBoundPSCrc (pDevCtx, pPS);

  for ( size_t i = 0 ; i < std::size (FAR_TONEMAP_PS_CRC) ; ++i )
  {
    if (crc != FAR_TONEMAP_PS_CRC [i])
      continue;

    auto& state = far_vignette.tonemap [i];

    // (Another one of the same: the game can make its shaders again)
    if (state.game_ps.p != pPS.p)
    {
      state.game_ps = pPS;
      state.ps.Release ();
      state.failed  = true;

      SK_ComPtr <ID3D11Device> pDev;
      pDevCtx->GetDevice (&pDev.p);

      std::vector <uint8_t> code = SK_FAR_GetShaderBytecode (pPS.p, crc);

      if ( pDev.p != nullptr && SK_FAR_PatchVignetteShader (code) &&
           SUCCEEDED (pDev->CreatePixelShader (code.data (), code.size (), nullptr, &state.ps.p)) )
        state.failed = false;

      SK_LOG0 ( ( L"Vignette: %ws the tone mapper %08x",
                    state.failed ? L"FAR cannot leave it out of"
                                 : L"left out of", crc ), L"FAR PlugIn" );
    }

    if (state.failed)
      return;

    pDevCtx->PSSetShader (state.ps.p, nullptr, 0);

    scope.pDevCtx = pDevCtx;
    scope.game_ps = pPS;

    return;
  }
}

// What a sheet turned out to be, kept with it (a byte: 1 if it is the one with the vignette)
static constexpr GUID FAR_VignetteSheet =
  { 0x5b0c6a1e, 0x3d57, 0x4f0e, { 0x9a, 0x41, 0x7c, 0x2e, 0xd8, 0x66, 0x10, 0xb3 } };

// Whether a 6-index draw (one sprite) is the UI's picture of a vignette
bool
SK_FAR_IsVignetteSprite (ID3D11DeviceContext *pDevCtx)
{
  static constexpr UINT FAR_SheetSize = 4096;

  SK_ComPtr <ID3D11ShaderResourceView> pSRV;
  pDevCtx->PSGetShaderResources (0, 1, &pSRV.p);

  if (pSRV.p == nullptr)
    return false;

  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = { };
  pSRV->GetDesc (&srv_desc);

  if (srv_desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D ||
      srv_desc.Format        != DXGI_FORMAT_BC1_UNORM)
    return false;

  SK_ComPtr <ID3D11Resource>  pRes;
  SK_ComPtr <ID3D11Texture2D> pTex;

  pSRV->GetResource (&pRes.p);

  if (pRes.p == nullptr || FAILED (pRes->QueryInterface <ID3D11Texture2D> (&pTex.p)))
    return false;

  D3D11_TEXTURE2D_DESC desc = { };
  pTex->GetDesc (&desc);

  if (desc.Width != FAR_SheetSize || desc.Height != FAR_SheetSize)
    return false;

  // Laid over the picture (the sheet's film grain and grid are subtracted from it)
  SK_ComPtr <ID3D11BlendState> pBlend;
  FLOAT                        factor [4];
  UINT                         mask;

  pDevCtx->OMGetBlendState (&pBlend.p, factor, &mask);

  if (pBlend.p == nullptr)
    return false;

  D3D11_BLEND_DESC blend = { };
  pBlend->GetDesc (&blend);

  if ( (! blend.RenderTarget [0].BlendEnable)                            ||
       blend.RenderTarget [0].BlendOp   != D3D11_BLEND_OP_ADD            ||
       blend.RenderTarget [0].SrcBlend  != D3D11_BLEND_SRC_ALPHA         ||
       blend.RenderTarget [0].DestBlend != D3D11_BLEND_INV_SRC_ALPHA )
    return false;

  uint8_t verdict = 0;
  UINT    size    = sizeof (verdict);

  if (SUCCEEDED (pTex->GetPrivateData (FAR_VignetteSheet, &size, &verdict)) && size == sizeof (verdict))
    return verdict != 0;

  // Not seen yet: read two of the vignette's corners, its left edge and its middle. Drawn as the
  //   game draws it for the frame or two until they are here.
  auto& state = far_vignette;

  static constexpr UINT blocks [4][2] = { { 0, 1804 }, { 0, 3000 }, { 0, 2404 }, { 1068, 2404 } };

  if (state.asking.p == nullptr)
  {
    if (state.read.p == nullptr)
    {
      SK_ComPtr <ID3D11Device> pDev;
      pDevCtx->GetDevice (&pDev.p);

      const CD3D11_TEXTURE2D_DESC read_desc ( DXGI_FORMAT_BC1_UNORM, 4 * 4, 4, 1, 1, 0,
                                              D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ );

      if (pDev.p == nullptr || FAILED (pDev->CreateTexture2D (&read_desc, nullptr, &state.read.p)))
        return false;
    }

    for ( UINT i = 0 ; i < 4 ; ++i )
    {
      const D3D11_BOX box = { blocks [i][0], blocks [i][1], 0, blocks [i][0] + 4, blocks [i][1] + 4, 1 };

      pDevCtx->CopySubresourceRegion (state.read.p, 0, i * 4, 0, 0, pTex.p, 0, &box);
    }

    state.asking = pTex;

    return false;
  }

  D3D11_MAPPED_SUBRESOURCE mapped = { };

  if (FAILED (pDevCtx->Map (state.read.p, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped)))
    return false;

  float bright [4] = { };

  for ( UINT i = 0 ; i < 4 ; ++i )
  {
    // A block's two end colours (5:6:5)
    const uint16_t* ends =
      reinterpret_cast <const uint16_t *> (static_cast <const uint8_t *> (mapped.pData) + i * 8);

    for ( int c = 0 ; c < 2 ; ++c )
      bright [i] += ((ends [c] >> 11) / 31.0f + ((ends [c] >> 5) & 63) / 63.0f + (ends [c] & 31) / 31.0f) / 6.0f;
  }

  pDevCtx->Unmap (state.read.p, 0);

  // (0.47, 0.47, 0.28 and 0.01)
  verdict =
    ( bright [0] > 0.35f && bright [1] > 0.35f && bright [2] > 0.15f && bright [2] < 0.4f && bright [3] < 0.06f )
                         ? 1 : 0;

  SK_LOG0 ( ( L"Vignette: %ws (%.2f, %.2f, %.2f, %.2f)",
                verdict != 0 ? L"the UI's picture of one is left out"
                             : L"a sheet of the UI's without one",
                bright [0], bright [1], bright [2], bright [3] ), L"FAR PlugIn" );

  state.asking->SetPrivateData (FAR_VignetteSheet, sizeof (verdict), &verdict);
  state.asking.Release ();

  return false;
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
