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
// NieR:Automata - the brightness of the game's UI in HDR (part of the FAR plug-in)
//
//   In HDR, the 2021+ code draws its UI (menus, HUD, subtitles) into two images at once after the
//     tone mapper: the SDR one and the one its HDR10 output reads (hdr.cpp), with "_hdr" versions
//       of its UI pixel shaders.  They write the same colour to both, made linear for HDR, where
//         1.0 is 200 nits: the UI's white is always 200 nits.
//
//   UI Brightness (__FAR_HDRUIBrightness, nits) draws the UI with FAR's copies of those shaders
//     (SK_FAR_PatchHDRUIShader, dxbc.h), whose colours are scaled.  The world and how the UI is
//       blended with it stay the game's.  Not scaled:
//
//     * Draws that multiply what is there, or subtract from it (the menus' grid, the Bunker's film
//         grain): they act on the world.  Only in the pause menu, which covers the world, what is
//           subtracted follows the menu's brightness.
//
//     * Fades and other fills, and movies.
//
//     * The title screen's logo and plants: the game draws them in the world.  The pause menu's map
//         is a world of its own, which the menu then draws as a picture, from a copy of the screen:
//           that one is scaled.
//
//   Some of those shaders draw the screen again, distorted or blurred (the title screen and the
//     menus, all of it), into both images from a copy of the SDR one.  So the UI is scaled in that
//       one as well (which shows nowhere else in HDR), in its sRGB values.  The image can hold
//         values above its white but the game's copy of it cannot (R8G8B8A8_UNORM): FAR makes one
//           in floating point along with it, for those draws, and repeats in it what the UI then
//             draws to the game's (the menus' blur takes two passes, the first only into the copy).
//               The HDR image is no source for it: the UI is blended in linear light there, which
//                 looks different.
//
//   When a draw to the game's copy was not repeated in FAR's (its shader could not be made, or is
//     not known), FAR's is behind, and the screen is drawn from the game's until FAR's holds the
//       same again.  Drawn from one that is behind, the menus' last draw covered them with an old
//         picture (the pause menu became four flat colours, each frame blurring the last).  From
//           the game's, the UI is cut off at its 200 nits, but it is all there.
//
//   At the game's 200 nits nothing here runs.  FAR.Debug hdrui: what the UI's draws were.
//

#include <SpecialK/stdafx.h>

#include "game.h"
#include "dxbc.h"

#include <atomic>
#include <map>
#include <mutex>
#include <unordered_map>

int __FAR_HDRUIBrightness = FAR_HDR_UI_GAME;

enum far_hdr_ui_kind_e {
  far_hdr_ui_target, // Draws the world into the two images
  far_hdr_ui_copy,   // Copies the SDR image to a texture
  far_hdr_ui_fill,   // Writes both images, not scaled
  far_hdr_ui_draw    // The UI's
};

struct far_hdr_ui_shader_s {
  uint32_t          crc;
  far_hdr_ui_kind_e kind;
  const char*       name;
};

static constexpr uint32_t FAR_HDR_UI_BASE = 0x70de0bfd;

static constexpr far_hdr_ui_shader_s far_hdr_ui_shaders [] = {
  { FAR_HDR_UI_BASE, far_hdr_ui_draw, "uibaseshader_hdr"        },
  { 0x292622b5, far_hdr_ui_draw,   "uiblackalphashader_hdr"     },
  { 0x6430a379, far_hdr_ui_draw,   "uichromatshader_hdr"        },
  { 0x83240cc9, far_hdr_ui_draw,   "uicolornoise_hdr"           },
  { 0x82278a30, far_hdr_ui_draw,   "uigaussshader_hdr"          },
  { 0xe6d3c81d, far_hdr_ui_draw,   "uinostalgic_hdr"            },
  { 0x9956e9f3, far_hdr_ui_draw,   "uipowshader_hdr"            },
  { 0x48ffd898, far_hdr_ui_draw,   "uipunchthrough_hdr"         },
  { 0xa3ddb7ae, far_hdr_ui_draw,   "uipunchthrough2_hdr"        },
  { 0xe3c4163f, far_hdr_ui_draw,   "uiradialchromatic_hdr"      },
  { 0xf438d026, far_hdr_ui_draw,   "fontrender_hdr"             },
  { 0x2662f051, far_hdr_ui_draw,   "hwshaderpfta8_hdr"          },
  { 0x73be09d4, far_hdr_ui_fill,   "hwshaderpf_hdr"             },
  { 0xf6347b96, far_hdr_ui_fill,   "hwshaderpfv_hdr"            },
  { 0x5652be7d, far_hdr_ui_fill,   "hwshaderpft_hdr"            },
  { 0x0b106445, far_hdr_ui_fill,   "hwshaderpftyuv_hdr"         },
  { 0x28320056, far_hdr_ui_fill,   "hwshaderpftyuva_hdr"        },
  { 0x180ac381, far_hdr_ui_fill,   "hwshaderpftyuvb_hdr"        },
  { 0xf3bac6ca, far_hdr_ui_fill,   "EffectShaderFillScreen_HDR" },
  { 0x0ed021e3, far_hdr_ui_fill,   "nameentryfilter"            },
  { 0x46a09004, far_hdr_ui_fill,   "filtershadercopytexwithhdr" },
  { 0xfcd16704, far_hdr_ui_target, "filtersmaablend_hdr"        },
  { 0x26363039, far_hdr_ui_target, "filtershadertonemap_hdr"    },
  { 0x0bc26c17, far_hdr_ui_copy,   "HwResolveCopyTex"           },
};

struct far_hdr_ui_s {
  float scale             = 1.0f;  // The UI's white over the game's, for this frame's draws
  bool  watch             = false; // FAR.Debug hdrui: count the draws
  bool  tonemapped        = false; // The tone mapper drew this frame
  bool  tonemapped_before = false; //                      the frame before
  UINT  draws             = 0;     // Looked at this frame, before the tone mapper
  bool  drawn             = false; // The images hold scaled UI, not only the world
  ULONG frame             = 0;

  std::atomic <bool> behind = false; // All of FAR's copies are (SK_FAR_HDRUI_DrawLost)

  std::mutex lock; // All below

  // Making one of FAR's shaders: not again once it failed.  What was broken off by an error in it is
  //   tried again after a second or so, a few times
  struct attempts_s {
    bool  failed = false;
    UINT  count  = 0;
    ULONG next   = 0; // The first frame to try again in

    bool begin (ULONG frame_now)
    {
      if (failed || count >= 5 || frame_now < next)
        return false;

      ++count;
      next = frame_now + 60;

      return true;
    }
  };

  struct shader_s {
    SK_ComPtr <ID3D11PixelShader> game_ps;
    const far_hdr_ui_shader_s*    info   = nullptr; // none: not one of far_hdr_ui_shaders
    uint32_t                      crc    = 0;
    SK_ComPtr <ID3D11PixelShader> ps;               // FAR's copy
    attempts_s                    attempts;
    bool                          behind_logged = false;
  };

  std::unordered_map <ID3D11PixelShader *, shader_s> shaders;

  // The SDR images, drawn to together with an HDR one
  struct image_s {
    SK_ComPtr <ID3D11Resource> sdr;
    ULONG                      used = 0;
  } images [4];

  // The game's copies of an SDR image, and FAR's
  struct copy_s {
    SK_ComPtr <ID3D11Resource>           game;
    SK_ComPtr <ID3D11Texture2D>          tex;
    SK_ComPtr <ID3D11RenderTargetView>   rtv;
    SK_ComPtr <ID3D11ShaderResourceView> srv;
    UINT                                 w = 0, h = 0;
    ULONG                                used = 0;
    bool                                 ui    = false; // It holds scaled UI, not only the world
    bool                                 valid = false; // FAR's holds what the game's does
  } copies [4];

  SK_ComPtr <ID3D11Buffer>      cb;
  float                         cb_scale       = 0.0f;
  SK_ComPtr <ID3D11PixelShader> copy_ps;
  attempts_s                    copy_ps_attempts;
  UINT                          behind_logged  = 0;

  std::map <std::string, UINT> seen;
  ULONG                        seen_frames = 0;
} static far_hdr_ui;

// The UI's white in nits as UI Brightness has it, within what the output can show (the game's own
//   output squeezes all above 200 nits, so there it can only be darker).  FAR's mouse cursor too.
float
SK_FAR_HDRUIWhiteNits (void)
{
  const int peak = std::max (FAR_HDR_GAME_PEAK, SK_FAR_GetHDRPeak ());

  return static_cast <float> (std::clamp (__FAR_HDRUIBrightness, FAR_HDR_UI_MIN, peak));
}

void
SK_FAR_HDRUI_EndFrame (void)
{
  auto& state = far_hdr_ui;

  const float white = game_state.is2017 () ? 0.0f : SK_FAR_HDRGameWhiteNits ();
  const float scale = white > 0.0f ? SK_FAR_HDRUIWhiteNits () / white : 1.0f;

  // At the game's brightness, nothing is repeated in FAR's copies
  if (scale == 1.0f && state.scale != 1.0f)
    state.behind = true;

  state.scale             = scale;
  state.tonemapped_before = state.tonemapped;
  state.tonemapped        = false;
  state.draws             = 0;

  ++state.frame;

  if (state.watch)
    ++state.seen_frames;

  // Textures the game no longer draws to (it makes new ones for another resolution)
  if (state.frame % 256 == 0)
  {
    std::scoped_lock <std::mutex> guard (state.lock);

    for (auto& it : state.images)
      if (it.sdr.p != nullptr && state.frame - it.used > 1024)  it = { };

    for (auto& it : state.copies)
      if (it.game.p != nullptr && state.frame - it.used > 1024) it = { };
  }
}

// An error broke off one of FAR's draws, any of them: the game's was made without FAR, so what
//   FAR's copies of the screen hold is not known (d3d11_events.cpp)
void
SK_FAR_HDRUI_DrawLost (void)
{
  far_hdr_ui.behind = true;
}

static far_hdr_ui_s::shader_s&
SK_FAR_HDRUI_Find (ID3D11PixelShader* pPS)
{
  auto& state = far_hdr_ui;
  auto  it    = state.shaders.find (pPS);

  if (it != state.shaders.end ())
    return it->second;

  uint32_t crc  = 0;
  UINT     size = sizeof (crc);

  // Without a checksum (Special K notes it once the shader is made): looked at again the next time
  if ( FAILED (pPS->GetPrivateData (SKID_D3D11KnownShaderCrc32c, &size, &crc)) ||
       size != sizeof (crc) || crc == 0 )
  {
    static far_hdr_ui_s::shader_s unknown;
    return unknown;
  }

  if (state.shaders.size () >= 1024)
      state.shaders.clear ();

  auto& shader = state.shaders [pPS];

  shader.game_ps = pPS; // Kept, so no other shader gets its address
  shader.crc     = crc;

  for (const auto& known : far_hdr_ui_shaders)
    if (known.crc == crc) shader.info = &known;

  return shader;
}

static void
SK_FAR_HDRUI_Seen (const char* what, const far_hdr_ui_s::shader_s& shader)
{
  auto& state = far_hdr_ui;

  if (state.watch && state.seen.size () < 256)
    state.seen [std::format ("{}: {:08x} {}", what, shader.crc, shader.info != nullptr ? shader.info->name : "?")]++;
}

// Remembers the SDR image drawn to now; false if there is no HDR one with it
static bool
SK_FAR_HDRUI_NoteImages (ID3D11DeviceContext* pDevCtx)
{
  auto& state = far_hdr_ui;

  ID3D11RenderTargetView* rtv [2] = { };
  pDevCtx->OMGetRenderTargets (2, rtv, nullptr);

  const bool both = rtv [0] != nullptr && rtv [1] != nullptr;

  SK_ComPtr <ID3D11Resource> sdr;

  if (both)
    rtv [0]->GetResource (&sdr.p);

  for (auto* it : rtv)
    if (it != nullptr) it->Release ();

  if (! both)
    return false;

  auto* at = &state.images [0];

  for (auto& it : state.images)
  {
    if (it.sdr.p == sdr.p)
    {
      it.used = state.frame;
      return true;
    }

    // Else in a free place, or that of the one not used for longest
    if (at->sdr.p != nullptr && (it.sdr.p == nullptr || it.used < at->used))
      at = &it;
  }

  at->sdr  = sdr;
  at->used = state.frame;

  return true;
}

static bool
SK_FAR_HDRUI_InPauseMenu (void)
{
  const auto& g = SK_FAR_Game_Globals ();

  return g.ready && g.pause_phase != nullptr && *g.pause_phase == 2;
}

// Whether the bound blending adds the draw's colour, so that scaling it scales the UI's light
static bool
SK_FAR_HDRUI_BlendScales (ID3D11DeviceContext* pDevCtx, UINT target = 1)
{
  SK_ComPtr <ID3D11BlendState> pBlend;
  FLOAT                        factor [4] = { };
  UINT                         mask       = 0;

  pDevCtx->OMGetBlendState (&pBlend.p, factor, &mask);

  if (pBlend.p == nullptr)
    return true;

  D3D11_BLEND_DESC desc = { };
  pBlend->GetDesc (&desc);

  const auto& rt = desc.RenderTarget [desc.IndependentBlendEnable ? target : 0];

  if (! rt.BlendEnable)
    return true;

  if (rt.SrcBlend != D3D11_BLEND_ONE && rt.SrcBlend != D3D11_BLEND_SRC_ALPHA)
    return false;

  if (rt.BlendOp == D3D11_BLEND_OP_ADD)
    return rt.DestBlend == D3D11_BLEND_ZERO || rt.DestBlend == D3D11_BLEND_ONE ||
           rt.DestBlend == D3D11_BLEND_INV_SRC_ALPHA;

  // Subtracted from the world; in the pause menu, from the menu
  return rt.BlendOp == D3D11_BLEND_OP_REV_SUBTRACT && rt.DestBlend == D3D11_BLEND_ONE &&
         SK_FAR_HDRUI_InPauseMenu ();
}

// Binds FAR's constants (SK_FAR_PatchHDRUIShader): the two factors of the conversion from sRGB, the
//   screen copy's limit, and the factor for the SDR image.  The game's pixel shaders use no buffer
//     in this slot
static bool
SK_FAR_HDRUI_BindScale (ID3D11DeviceContext* pDevCtx, ID3D11Device* pDev)
{
  auto& state = far_hdr_ui;

  if (state.cb.p == nullptr)
  {
    const D3D11_BUFFER_DESC desc = { 32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };

    if (FAILED (pDev->CreateBuffer (&desc, nullptr, &state.cb.p)))
      return false;

    state.cb_scale = 0.0f;
  }

  if (state.cb_scale != state.scale)
  {
    state.cb_scale = state.scale;

    // What the UI's white is in sRGB values: made linear, it is the scale
    const float k     = state.cb_scale,
                white = 1.055f * powf (k, 1.0f / 2.4f) - 0.055f;

    const float data [8] = { k / 12.92f, powf (k, 1.0f / 2.4f) / 1.055f, std::max (1.0f, white), 0.0f,
                             white, white, white, 1.0f };

    pDevCtx->UpdateSubresource (state.cb.p, 0, nullptr, data, 0, 0);
  }

  pDevCtx->PSSetConstantBuffers (FAR_HDR_UI_CB_SLOT, 1, &state.cb.p);

  return true;
}

// FAR's copy of one of the UI's shaders, made from the game's own bytecode
static ID3D11PixelShader*
SK_FAR_HDRUI_GetShader (ID3D11Device* pDev, far_hdr_ui_s::shader_s& shader)
{
  if (shader.ps.p != nullptr || (! shader.attempts.begin (far_hdr_ui.frame)))
    return shader.ps.p;

  std::vector <uint8_t> code = SK_FAR_GetShaderBytecode (shader.game_ps.p, shader.crc);

  if ( code.empty () || (! SK_FAR_PatchHDRUIShader (code)) ||
       FAILED (pDev->CreatePixelShader (code.data (), code.size (), nullptr, &shader.ps.p)) )
  {
    SK_LOG0 ( ( L"UI Brightness: no copy of the game's shader %08x (%hs, %zu bytes): drawn as the game draws it",
                  shader.crc, shader.info->name, code.size () ), L"FAR PlugIn" );

    shader.attempts.failed = true;
    return nullptr;
  }

  return shader.ps.p;
}

static ID3D11PixelShader*
SK_FAR_HDRUI_GetCopyShader (ID3D11Device* pDev)
{
  auto& state = far_hdr_ui;

  if (state.copy_ps.p != nullptr || (! state.copy_ps_attempts.begin (state.frame)))
    return state.copy_ps.p;

  // The game's (HwResolveCopyTex), but cut off at the UI's white if that is above 1.0
  static constexpr char hlsl [] =
    "cbuffer FAR_HDRUI : register (b11) { float4 g_Factors; float4 g_White; }  \n"
    "Texture2D    g_Screen  : register (t0);                                   \n"
    "SamplerState g_Sampler : register (s0);                                   \n"
    "                                                                          \n"
    "float4 main (float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target \n"
    "{                                                                         \n"
    "  return clamp (g_Screen.Sample (g_Sampler, uv), 0.0, g_Factors.z);       \n"
    "}                                                                         \n";

  SK_ComPtr <ID3DBlob> code, errors;

  if ( FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_HDRUICopy", nullptr, nullptr, "main", "ps_5_0",
                                 D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)) ||
       FAILED (pDev->CreatePixelShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &state.copy_ps.p)) )
  {
    SK_LOG0 ( ( L"UI Brightness: no shader for the copy of the screen: %hs",
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "not created" ), L"FAR PlugIn" );

    state.copy_ps_attempts.failed = true;
    return nullptr;
  }

  return state.copy_ps.p;
}

struct far_hdr_ui_call_s {
  ID3D11DeviceContext* pDevCtx;
  bool                 indexed;
  UINT                 count, start;
  INT                  base;

  void operator() (void) const
  {
    if (indexed) _D3D11_DrawIndexed_Original (pDevCtx, count, start, base);
    else         _D3D11_Draw_Original        (pDevCtx, count, start);
  }
};

// The render targets bound now, back when this goes
struct far_hdr_ui_targets_s {
  ID3D11DeviceContext*    pDevCtx;
  ID3D11RenderTargetView* rtv [D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = { };
  ID3D11DepthStencilView* dsv                                          = nullptr;

  explicit far_hdr_ui_targets_s (ID3D11DeviceContext* ctx) : pDevCtx (ctx)
  {
    pDevCtx->OMGetRenderTargets (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv, &dsv);
  }

 ~far_hdr_ui_targets_s (void)
  {
    pDevCtx->OMSetRenderTargets (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv, dsv);

    for (auto* it : rtv)
      if (it != nullptr) it->Release ();

    if (dsv != nullptr)
        dsv->Release ();
  }

  far_hdr_ui_targets_s            (const far_hdr_ui_targets_s&) = delete;
  far_hdr_ui_targets_s& operator= (const far_hdr_ui_targets_s&) = delete;
};

static bool
SK_FAR_HDRUI_IsImage (ID3D11Resource* pRes)
{
  return std::any_of (std::begin (far_hdr_ui.images), std::end (far_hdr_ui.images),
                        [&](const auto& it) { return pRes != nullptr && it.sdr.p == pRes; });
}

// FAR's texture for one the game copies the SDR image to, if it has one
static far_hdr_ui_s::copy_s*
SK_FAR_HDRUI_FindCopy (ID3D11Resource* pGame)
{
  for (auto& it : far_hdr_ui.copies)
    if (pGame != nullptr && it.game.p == pGame)
      return &it;

  return nullptr;
}

// The same, made if it has none.  If that fails, the game's is noted all the same: it holds the
//   screen, so what draws from it is not scaled again
static far_hdr_ui_s::copy_s*
SK_FAR_HDRUI_GetCopy (ID3D11Device* pDev, ID3D11Resource* pGame)
{
  auto& state = far_hdr_ui;

  D3D11_TEXTURE2D_DESC desc = { };

  if (! SK_FAR_GetTex2DDesc (pGame, &desc))
    return nullptr;

  auto* copy = SK_FAR_HDRUI_FindCopy (pGame);

  if (copy == nullptr)
  {
    // In a free place, or that of the one not used for longest
    copy = &state.copies [0];

    for (auto& it : state.copies)
      if (copy->game.p != nullptr && (it.game.p == nullptr || it.used < copy->used))
        copy = &it;
  }

  if (copy->tex.p == nullptr || copy->w != desc.Width || copy->h != desc.Height)
  {
    *copy = { };

    desc.MipLevels      = 1;
    desc.ArraySize      = 1;
    desc.Format         = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc     = { 1, 0 };
    desc.Usage          = D3D11_USAGE_DEFAULT;
    desc.BindFlags      = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.CPUAccessFlags = 0;
    desc.MiscFlags      = 0;

    if ( FAILED (pDev->CreateTexture2D          (&desc,       nullptr, &copy->tex.p)) ||
         FAILED (pDev->CreateRenderTargetView   (copy->tex.p, nullptr, &copy->rtv.p)) ||
         FAILED (pDev->CreateShaderResourceView (copy->tex.p, nullptr, &copy->srv.p)) )
    {
      *copy      = { };
      copy->game = pGame;
      copy->used = state.frame;

      return nullptr;
    }

    copy->w = desc.Width;
    copy->h = desc.Height;
  }

  // Its place was another's
  if (copy->game.p != pGame)
    copy->valid = false;

  copy->game = pGame;
  copy->used = state.frame;

  return copy;
}

// The game makes this draw alone: if it draws to a texture FAR has a copy of, FAR's is behind now
static void
SK_FAR_HDRUI_NotRepeated (ID3D11DeviceContext* pDevCtx, far_hdr_ui_s::shader_s& shader)
{
  auto& state = far_hdr_ui;

  if (std::none_of (std::begin (state.copies), std::end (state.copies), [](const auto& it) { return it.valid; }))
    return;

  SK_ComPtr <ID3D11RenderTargetView> game_rtv;
  pDevCtx->OMGetRenderTargets (1, &game_rtv.p, nullptr);

  if (game_rtv.p == nullptr)
    return;

  SK_ComPtr <ID3D11Resource> to;
  game_rtv->GetResource (&to.p);

  auto* copy = SK_FAR_HDRUI_FindCopy (to.p);

  if (copy == nullptr || (! copy->valid))
    return;

  copy->valid = false;

  if (state.behind_logged < 8 && (! shader.behind_logged))
  {
    shader.behind_logged = true;
    ++state.behind_logged;

    SK_LOG0 ( ( L"UI Brightness: the game drew to its copy of the screen, and FAR did not to its own (shader %08x, %hs): "
                L"the menu is drawn from the game's, no brighter than %d nits",
                  shader.crc, shader.info != nullptr ? shader.info->name : "not known", FAR_HDR_UI_GAME ), L"FAR PlugIn" );
  }
}

// The game copies the SDR image to a texture: the same to FAR's
static bool
SK_FAR_HDRUI_DrawCopy (const far_hdr_ui_call_s& call, ID3D11Device* pDev, const far_hdr_ui_s::shader_s& shader)
{
  auto* pDevCtx = call.pDevCtx;

  SK_ComPtr <ID3D11ShaderResourceView> game_srv;
  pDevCtx->PSGetShaderResources (0, 1, &game_srv.p);

  if (game_srv.p == nullptr)
    return false;

  SK_ComPtr <ID3D11Resource> source;
  game_srv->GetResource (&source.p);

  if (! SK_FAR_HDRUI_IsImage (source.p))
    return false;

  far_hdr_ui_targets_s targets (pDevCtx);

  if (targets.rtv [0] == nullptr)
    return false;

  SK_ComPtr <ID3D11Resource> to;
  targets.rtv [0]->GetResource (&to.p);

  auto* copy = SK_FAR_HDRUI_GetCopy (pDev, to.p);

  if (copy == nullptr)
    return false;

  copy->ui = far_hdr_ui.drawn;

  auto* copy_ps = SK_FAR_HDRUI_GetCopyShader (pDev);

  if (copy_ps == nullptr || (! SK_FAR_HDRUI_BindScale (pDevCtx, pDev)))
    return false;

  SK_FAR_HDRUI_Seen ("screen copied", shader);

  call (); // The game's

  pDevCtx->OMSetRenderTargets (1, &copy->rtv.p, nullptr);
  pDevCtx->PSSetShader        (copy_ps, nullptr, 0);

  call ();

  copy->valid = true;

  pDevCtx->PSSetShader        (shader.game_ps.p, nullptr, 0);

  return true;
}

// The UI draws to a texture only, not to the two images: if that holds the screen, the same to FAR's
static bool
SK_FAR_HDRUI_DrawToCopy (const far_hdr_ui_call_s& call, ID3D11Device* pDev, far_hdr_ui_s::shader_s& shader)
{
  auto* pDevCtx = call.pDevCtx;

  SK_ComPtr <ID3D11RenderTargetView> game_rtv;
  pDevCtx->OMGetRenderTargets (1, &game_rtv.p, nullptr);

  if (game_rtv.p == nullptr)
    return false;

  SK_ComPtr <ID3D11Resource> to;
  game_rtv->GetResource (&to.p);

  SK_ComPtr <ID3D11ShaderResourceView> game_srv;
  pDevCtx->PSGetShaderResources (0, 1, &game_srv.p);

  SK_ComPtr <ID3D11Resource> source;

  if (game_srv.p != nullptr)
      game_srv->GetResource (&source.p);

  // The screen, where the UI is scaled already; else more of the UI
  auto*       from   = SK_FAR_HDRUI_FindCopy (source.p);
  const bool  screen = from != nullptr || SK_FAR_HDRUI_IsImage (source.p);

  if (from != nullptr)
      from->used = far_hdr_ui.frame; // Its place is not taken for the other

  // (the SDR image itself is drawn to without its HDR one by nothing known)
  auto* copy = SK_FAR_HDRUI_IsImage (to.p) ? nullptr
                                  : screen ? SK_FAR_HDRUI_GetCopy  (pDev, to.p)
                                           : SK_FAR_HDRUI_FindCopy (to.p);

  if (copy == nullptr || copy == from)
    return false;

  // More of the UI over a copy that is behind does not make it whole
  if ((! screen) && (! copy->valid))
    return false;

  ID3D11PixelShader* pPS = shader.game_ps.p;

  if ((! screen) && SK_FAR_HDRUI_BlendScales (pDevCtx, 0))
  {
    pPS = SK_FAR_HDRUI_GetShader (pDev, shader);

    if (pPS == nullptr || (! SK_FAR_HDRUI_BindScale (pDevCtx, pDev)))
      return false;
  }

  copy->ui = from != nullptr ? from->ui
                    : screen ? far_hdr_ui.drawn
                             : true;

  SK_FAR_HDRUI_Seen (screen ? "screen drawn to its copy" : "UI drawn to the screen's copy", shader);

  far_hdr_ui_targets_s targets (pDevCtx);

  call (); // The game's

  pDevCtx->OMSetRenderTargets     (1, &copy->rtv.p, nullptr);
  pDevCtx->PSSetShader            (pPS, nullptr, 0);

  const bool from_ours = from != nullptr && from->valid;

  if (from_ours)
    pDevCtx->PSSetShaderResources (0, 1, &from->srv.p);

  call ();

  copy->valid = true;

  if (from_ours)
    pDevCtx->PSSetShaderResources (0, 1, &game_srv.p);

  pDevCtx->PSSetShader            (shader.game_ps.p, nullptr, 0);

  return true;
}

// The tone mapper is about to draw: what follows in this frame is the UI
void
SK_FAR_HDRUI_ToneMap (ID3D11DeviceContext* pDevCtx)
{
  auto& state = far_hdr_ui;

  state.tonemapped = true;
  state.drawn      = false;

  if (! SK_FAR_HDRUI_Active ())
    return;

  std::scoped_lock <std::mutex> guard (state.lock);

  SK_FAR_HDRUI_NoteImages (pDevCtx);
}

bool
SK_FAR_HDRUI_Active (void)
{
  return far_hdr_ui.scale != 1.0f || far_hdr_ui.watch;
}

// Called at every draw: true if it was drawn here; else it may draw with FAR's copy of its shader
//   (scope puts the game's back after it)
bool
SK_FAR_HDRUI_Draw ( ID3D11DeviceContext     *pDevCtx,
                    bool                     indexed,
                    UINT                     count,
                    UINT                     start,
                    INT                      base,
                    SK_FAR_PixelShaderScope& scope )
{
  auto& state = far_hdr_ui;

  if ((! SK_FAR_HDRUI_Active ()) || scope.pDevCtx != nullptr)
    return false;

  // The UI comes after the world and the tone mapper, if the frame has them: the world's
  //   thousands of draws are not looked at
  if ((! state.tonemapped) && state.tonemapped_before && state.draws++ >= 256)
    return false;

  SK_ComPtr <ID3D11PixelShader> pPS;
  pDevCtx->PSGetShader (&pPS.p, nullptr, nullptr);

  if (pPS.p == nullptr)
    return false;

  std::scoped_lock <std::mutex> guard (state.lock);

  if (state.behind.load () && state.behind.exchange (false))
  {
    for (auto& it : state.copies)
      it.valid = false;
  }

  auto& shader = SK_FAR_HDRUI_Find (pPS.p);

  if (shader.info == nullptr)
  {
    SK_FAR_HDRUI_NotRepeated (pDevCtx, shader);

    // A shader that writes the HDR image, not known here
    if (state.watch && state.tonemapped && SK_FAR_HDRUI_NoteImages (pDevCtx))
      SK_FAR_HDRUI_Seen ("not known", shader);

    return false;
  }

  const bool scaled = state.scale != 1.0f;

  if (shader.info->kind == far_hdr_ui_copy)
  {
    if (! scaled)
      return false;

    SK_ComPtr <ID3D11Device> pDev;
    pDevCtx->GetDevice (&pDev.p);

    if (SK_FAR_HDRUI_DrawCopy ({ pDevCtx, indexed, count, start, base }, pDev.p, shader))
      return true;

    SK_FAR_HDRUI_NotRepeated (pDevCtx, shader);
    return false;
  }

  if (! SK_FAR_HDRUI_NoteImages (pDevCtx))
  {
    if (scaled && shader.info->kind == far_hdr_ui_draw)
    {
      SK_ComPtr <ID3D11Device> pDev;
      pDevCtx->GetDevice (&pDev.p);

      if (SK_FAR_HDRUI_DrawToCopy ({ pDevCtx, indexed, count, start, base }, pDev.p, shader))
        return true;
    }

    SK_FAR_HDRUI_NotRepeated (pDevCtx, shader);
    SK_FAR_HDRUI_Seen        ("one image only", shader);
    return false;
  }

  if (shader.info->kind == far_hdr_ui_target)
    return false;

  if (shader.info->kind == far_hdr_ui_fill)
  {
    SK_FAR_HDRUI_Seen ("not scaled (fill, movie)", shader);
    return false;
  }

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  if (scaled)
  {
    SK_ComPtr <ID3D11ShaderResourceView> game_srv;
    pDevCtx->PSGetShaderResources (0, 1, &game_srv.p);

    SK_ComPtr <ID3D11Resource> texture;

    if (game_srv.p != nullptr)
        game_srv->GetResource (&texture.p);

    if (auto* copy = SK_FAR_HDRUI_FindCopy (texture.p))
    {
      copy->used = state.frame;

      // The pause menu's map: the world, drawn as a picture (the blurred or distorted one behind
      //   the menu has other shaders)
      ID3D11PixelShader* pMapPS = nullptr;

      if ( (! copy->ui) && shader.crc == FAR_HDR_UI_BASE && SK_FAR_HDRUI_InPauseMenu () &&
           SK_FAR_HDRUI_BlendScales (pDevCtx) )
      {
        pMapPS = SK_FAR_HDRUI_GetShader (pDev.p, shader);

        if (! SK_FAR_HDRUI_BindScale (pDevCtx, pDev.p))
          pMapPS = nullptr;
      }

      SK_FAR_HDRUI_Seen (pMapPS != nullptr ? "map" : "screen drawn again", shader);

      state.drawn |= copy->ui || pMapPS != nullptr;

      // The same draw, from FAR's copy (from the game's, if that is behind)
      if (copy->valid)
        pDevCtx->PSSetShaderResources (0, 1, &copy->srv.p);

      if (pMapPS != nullptr)
        pDevCtx->PSSetShader (pMapPS, nullptr, 0);

      far_hdr_ui_call_s { pDevCtx, indexed, count, start, base } ();

      if (pMapPS != nullptr)
        pDevCtx->PSSetShader (pPS.p, nullptr, 0);

      pDevCtx->PSSetShaderResources (0, 1, &game_srv.p);

      return true;
    }
  }

  if (! SK_FAR_HDRUI_BlendScales (pDevCtx))
  {
    SK_FAR_HDRUI_Seen ("not scaled (multiplies or subtracts)", shader);
    return false;
  }

  SK_FAR_HDRUI_Seen ("UI", shader);

  if (! scaled)
    return false;

  ID3D11PixelShader* pOurPS = SK_FAR_HDRUI_GetShader (pDev.p, shader);

  if (pOurPS == nullptr || (! SK_FAR_HDRUI_BindScale (pDevCtx, pDev.p)))
    return false;

  pDevCtx->PSSetShader (pOurPS, nullptr, 0);

  state.drawn   = true;
  scope.pDevCtx = pDevCtx;
  scope.game_ps = pPS;

  return false;
}

// FAR.Debug hdrui [watch|stop]
std::string
SK_FAR_HDRUI_Status (const std::string& what)
{
  auto& state = far_hdr_ui;

  std::scoped_lock <std::mutex> guard (state.lock);

  if (what == "watch")
  {
    state.seen.clear ();
    state.seen_frames = 0;
    state.watch       = true;
  }

  std::string text =
    std::format ( "UI Brightness: {} nits set, the UI's white at {:.0f} nits (scale {:.3f}); {}",
                    __FAR_HDRUIBrightness, SK_FAR_HDRGameWhiteNits () * state.scale, state.scale,
                    state.watch ? std::format ("draws in {} frames:", state.seen_frames)
                                : "\"hdrui watch\" counts the draws" );

  for (const auto& [name, count] : state.seen)
    text += std::format ("\n  {:8} {}", count, name);

  if (what == "stop")
    state.watch = false;

  return text;
}
