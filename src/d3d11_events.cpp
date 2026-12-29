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
// NieR:Automata - Special K's D3D11 events to FAR's draw hooks (part of the FAR plug-in)
//

#include <SpecialK/stdafx.h>

#include "game.h"

#include <atomic>
#include <intrin.h>


//
// D3D11: Special K's before events stand in for the detours FAR used to put on
//   Special K's own D3D11 hooks.  A before listener calls FAR's detour, which does
//     what it did before and calls the "original" itself; Special K then skips its
//       own call.  The originals call the device or context again: Special K does not
//         raise the event for FAR again when the call is made from inside that same event,
//           so the call goes through Special K's usual path, as the detour's original did.
//             Plug-ins that come after FAR get the event for that call (since API 1.4).
//
//  FAR also calls the originals outside its events (its own draws); those calls do raise
//    events, which FAR's listeners pass on untouched.
//
namespace far_d3d11
{
  thread_local int in_original = 0;

  struct original_scope {
    original_scope  (void) { ++in_original; }
   ~original_scope  (void) { --in_original; }
  };

  HRESULT WINAPI CreateBuffer (ID3D11Device* This, const D3D11_BUFFER_DESC* pDesc,
                               const D3D11_SUBRESOURCE_DATA* pInitialData, ID3D11Buffer** ppBuffer)
  { original_scope _; return This->CreateBuffer (pDesc, pInitialData, ppBuffer); }

  HRESULT WINAPI CreateTexture2D (ID3D11Device* This, const D3D11_TEXTURE2D_DESC* pDesc,
                                  const D3D11_SUBRESOURCE_DATA* pInitialData, ID3D11Texture2D** ppTexture2D)
  { original_scope _; return This->CreateTexture2D (pDesc, pInitialData, ppTexture2D); }

  HRESULT WINAPI CreateShaderResourceView (ID3D11Device* This, ID3D11Resource* pResource,
                                           const D3D11_SHADER_RESOURCE_VIEW_DESC* pDesc,
                                           ID3D11ShaderResourceView** ppSRView)
  { original_scope _; return This->CreateShaderResourceView (pResource, pDesc, ppSRView); }

  void WINAPI Draw (ID3D11DeviceContext* This, UINT VertexCount, UINT StartVertexLocation)
  { original_scope _; This->Draw (VertexCount, StartVertexLocation); }

  void WINAPI DrawIndexed (ID3D11DeviceContext* This, UINT IndexCount, UINT StartIndexLocation,
                           INT BaseVertexLocation)
  { original_scope _; This->DrawIndexed (IndexCount, StartIndexLocation, BaseVertexLocation); }

  void WINAPI Dispatch (ID3D11DeviceContext* This, UINT X, UINT Y, UINT Z)
  { original_scope _; This->Dispatch (X, Y, Z); }

  void WINAPI RSSetViewports (ID3D11DeviceContext* This, UINT NumViewports, const D3D11_VIEWPORT* pViewports)
  { original_scope _; This->RSSetViewports (NumViewports, pViewports); }

  void WINAPI OMSetRenderTargets (ID3D11DeviceContext* This, UINT NumViews,
                                  ID3D11RenderTargetView* const* ppRenderTargetViews,
                                  ID3D11DepthStencilView* pDepthStencilView)
  { original_scope _; This->OMSetRenderTargets (NumViews, ppRenderTargetViews, pDepthStencilView); }

  void WINAPI ResolveSubresource (ID3D11DeviceContext* This, ID3D11Resource* pDstResource, UINT DstSubresource,
                                  ID3D11Resource* pSrcResource, UINT SrcSubresource, DXGI_FORMAT Format)
  { original_scope _; This->ResolveSubresource (pDstResource, DstSubresource, pSrcResource, SrcSubresource, Format); }

  // Bits per texel of the formats the game uses (block-compressed ones per texel too)
  uint32_t
  BitsPerTexel (DXGI_FORMAT fmt)
  {
    switch (fmt)
    {
      case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB:
      case DXGI_FORMAT_BC4_TYPELESS: case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM:
        return 4;
      case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB:
      case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB:
      case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC5_SNORM:
      case DXGI_FORMAT_BC6H_TYPELESS: case DXGI_FORMAT_BC6H_UF16: case DXGI_FORMAT_BC6H_SF16:
      case DXGI_FORMAT_BC7_TYPELESS: case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB:
      case DXGI_FORMAT_R8_TYPELESS: case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_R8_UINT:
      case DXGI_FORMAT_A8_UNORM:
        return 8;
      case DXGI_FORMAT_R8G8_TYPELESS: case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R16_TYPELESS:
      case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_D16_UNORM:
        return 16;
      case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R16G16B16A16_FLOAT:
      case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R32G32_TYPELESS: case DXGI_FORMAT_R32G32_FLOAT:
        return 64;
      case DXGI_FORMAT_R32G32B32A32_TYPELESS: case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return 128;
      default:
        return 32;
    }
  }

  bool
  IsBlockCompressed (DXGI_FORMAT fmt)
  {
    return (fmt >= DXGI_FORMAT_BC1_TYPELESS  && fmt <= DXGI_FORMAT_BC5_SNORM) ||
           (fmt >= DXGI_FORMAT_BC6H_TYPELESS && fmt <= DXGI_FORMAT_BC7_UNORM_SRGB);
  }

  uint32_t
  MipCount (const D3D11_TEXTURE2D_DESC& d)
  {
    return d.MipLevels != 0 ? d.MipLevels : 1 + static_cast <uint32_t> (std::log2 (std::max (1U, std::max (d.Width, d.Height))));
  }

  // The frame probe's hash of the data the game creates with: four lanes, 32 bytes a step
  uint64_t
  ContentHash (const uint8_t* p, size_t n, uint64_t seed)
  {
    constexpr uint64_t m = 0xFF51AFD7ED558CCDULL;

    uint64_t a = seed ^ 0x9E3779B97F4A7C15ULL, b = seed + 0x632BE59BD9B4E019ULL,
             c = seed ^ 0xC4CEB9FE1A85EC53ULL, d = seed - 0x9E3779B97F4A7C15ULL;
    size_t   i = 0;

    for ( ; i + 32 <= n ; i += 32 )
    {
      uint64_t v [4];
      memcpy (v, p + i, 32);

      a = (a ^ v [0]) * m; a ^= a >> 29;
      b = (b ^ v [1]) * m; b ^= b >> 29;
      c = (c ^ v [2]) * m; c ^= c >> 29;
      d = (d ^ v [3]) * m; d ^= d >> 29;
    }

    for ( ; i < n ; ++i )
      a = (a ^ p [i]) * 0x100000001B3ULL;

    uint64_t h = a ^ (b * 3) ^ (c * 5) ^ (d * 7) ^ n;

    h ^= h >> 33; h *= m; h ^= h >> 33;

    return h;
  }

  // A texture's data, each subresource's rows (a row of 4x4 blocks for the compressed formats)
  uint64_t
  TextureHash (const D3D11_TEXTURE2D_DESC& d, const D3D11_SUBRESOURCE_DATA* init)
  {
    const bool     bc   = IsBlockCompressed (d.Format);
    const uint32_t bits = BitsPerTexel (d.Format);
    const uint32_t mips = MipCount (d);

    uint64_t h = 0;

    for ( uint32_t s = 0 ; s < std::max (1U, d.ArraySize) ; ++s )
    {
      for ( uint32_t m = 0 ; m < mips ; ++m )
      {
        const auto& sub = init [s * mips + m];

        if (sub.pSysMem == nullptr)
          return 0;

        const uint32_t w    = std::max (1U, d.Width  >> m),
                       hgt  = std::max (1U, d.Height >> m);
        const uint32_t rows = bc ? (hgt + 3) / 4 : hgt;
        const size_t   row  = bc ? static_cast <size_t> ((w + 3) / 4) * bits * 2
                                 : static_cast <size_t> (w) * bits / 8;

        for ( uint32_t r = 0 ; r < rows ; ++r )
          h = ContentHash (static_cast <const uint8_t *> (sub.pSysMem) + static_cast <size_t> (r) * sub.SysMemPitch, row, h);
      }
    }

    return h;
  }

  constexpr uint64_t hash_min_bytes = 256 * 1024; // the probe hashes creations at least this large

  // A texture's bytes with its mips (whole 4x4 blocks for the compressed formats)
  uint64_t
  TextureBytes (const D3D11_TEXTURE2D_DESC& d)
  {
    const bool     bc   = IsBlockCompressed (d.Format);
    const uint32_t bits = BitsPerTexel (d.Format);
    const uint32_t mips = MipCount (d);

    uint64_t bytes = 0;

    for ( uint32_t m = 0 ; m < mips ; ++m )
    {
      uint64_t w = std::max (1U, d.Width  >> m),
               h = std::max (1U, d.Height >> m);

      if (bc) { w = (w + 3) & ~3ULL; h = (h + 3) & ~3ULL; }

      bytes += w * h * bits / 8;
    }

    return bytes * std::max (1U, d.ArraySize);
  }

  void HandleEvent (SK_D3D11_Event ev, SK_D3D11_EventHeader* hdr)
  {
    if (hdr->phase != SK_D3D11_PHASE_BEFORE || in_original != 0)
      return;

    // The frame probe times the game's creations (frame_probe.cpp)
    const bool     timed = SK_FAR_FrameProbe_Recording ();
    const uint64_t t0    = timed ? __rdtsc () : 0;

    switch (ev)
    {
      case SK_D3D11_EVENT_CREATE_BUFFER: {
        auto* a = reinterpret_cast <SK_D3D11_CreateBufferArgs *> (hdr);
        hdr->hr = SK_FAR_CreateBuffer (a->pDevice, a->pDesc, a->pInitialData, a->ppBuffer);

        if (timed && a->pDesc != nullptr)
        {
          far_probe_call_s call;

          call.t0    = t0;
          call.t1    = __rdtsc ();
          call.kind  = far_call_buffer;
          call.bytes = a->pDesc->ByteWidth;
          call.usage = a->pDesc->Usage;
          call.bind  = a->pDesc->BindFlags;
          call.init  = a->pInitialData != nullptr;

          call.reused = SK_FAR_BufferReuse_LastWasHit ();

          // After the timing: the probe's own cost
          if (SK_FAR_FrameProbe_Hashing () && call.init && a->pInitialData->pSysMem != nullptr && call.bytes >= hash_min_bytes)
            call.hash = ContentHash (static_cast <const uint8_t *> (a->pInitialData->pSysMem), call.bytes, 0);

          SK_FAR_FrameProbe_Call (call);
        }
      } break;

      case SK_D3D11_EVENT_CREATE_TEXTURE2D: {
        auto* a = reinterpret_cast <SK_D3D11_CreateTexture2DArgs *> (hdr);
        hdr->hr = SK_FAR_CreateTexture2D (a->pDevice, a->pDesc, a->pInitialData, a->ppTexture2D);

        if (timed && a->pDesc != nullptr)
        {
          far_probe_call_s call;

          call.t0     = t0;
          call.t1     = __rdtsc ();
          call.kind   = far_call_texture;
          call.bytes  = TextureBytes (*a->pDesc);
          call.usage  = a->pDesc->Usage;
          call.bind   = a->pDesc->BindFlags;
          call.width  = a->pDesc->Width;
          call.height = a->pDesc->Height;
          call.format = a->pDesc->Format;
          call.init   = a->pInitialData != nullptr;

          if (SK_FAR_FrameProbe_Hashing () && call.init && call.bytes >= hash_min_bytes)
            call.hash = TextureHash (*a->pDesc, a->pInitialData);

          SK_FAR_FrameProbe_Call (call);
        }
      } break;

      case SK_D3D11_EVENT_CREATE_SHADER_RESOURCE_VIEW: {
        auto* a = reinterpret_cast <SK_D3D11_CreateShaderResourceViewArgs *> (hdr);
        hdr->hr = SK_FAR_CreateShaderResourceView (a->pDevice, a->pResource, a->pDesc, a->ppSRView);

        if (timed)
        {
          far_probe_call_s call;

          call.t0     = t0;
          call.t1     = __rdtsc ();
          call.kind   = far_call_view;
          call.format = a->pDesc != nullptr ? a->pDesc->Format : 0;

          SK_FAR_FrameProbe_Call (call);
        }
      } break;

      // GPU timings (draw_log.cpp): FAR's hooks time the start of each draw, and here its end
      case SK_D3D11_EVENT_DRAW: {
        auto* a = reinterpret_cast <SK_D3D11_DrawArgs *> (hdr);
        SK_FAR_Draw (a->pDevCtx, a->VertexCount, a->StartVertexLocation);

        if (SK_FAR_GPUTime_Active ())
          SK_FAR_GPUTime_DrawDone (a->pDevCtx);
      } break;

      case SK_D3D11_EVENT_DRAW_INDEXED: {
        auto* a = reinterpret_cast <SK_D3D11_DrawIndexedArgs *> (hdr);
        SK_FAR_DrawIndexed (a->pDevCtx, a->IndexCount, a->StartIndexLocation, a->BaseVertexLocation);

        if (SK_FAR_GPUTime_Active ())
          SK_FAR_GPUTime_DrawDone (a->pDevCtx);
      } break;

      case SK_D3D11_EVENT_DISPATCH: {
        auto* a = reinterpret_cast <SK_D3D11_DispatchArgs *> (hdr);
        SK_FAR_Dispatch (a->pDevCtx, a->ThreadGroupCountX, a->ThreadGroupCountY, a->ThreadGroupCountZ);

        if (SK_FAR_GPUTime_Active ())
          SK_FAR_GPUTime_DrawDone (a->pDevCtx);
      } break;

      case SK_D3D11_EVENT_RS_SET_VIEWPORTS: {
        auto* a = reinterpret_cast <SK_D3D11_RSSetViewportsArgs *> (hdr);
        SK_FAR_SunShadows_Context (a->pDevCtx);
        SK_FAR_RSSetViewports (a->pDevCtx, a->NumViewports, a->pViewports);
      } break;

      case SK_D3D11_EVENT_OM_SET_RENDER_TARGETS: {
        auto* a = reinterpret_cast <SK_D3D11_OMSetRenderTargetsArgs *> (hdr);

        if (SK_FAR_GPUTime_Active ())
          SK_FAR_GPUTime_Mark ( a->pDevCtx, "OMSetRenderTargets", a->NumViews,
                                  (a->NumViews > 0 && a->ppRenderTargetViews != nullptr) ? a->ppRenderTargetViews [0]
                                                                                         : nullptr,
                                    a->pDepthStencilView );

        SK_FAR_OMSetRenderTargets (a->pDevCtx, a->NumViews, a->ppRenderTargetViews, a->pDepthStencilView);
      } break;

      case SK_D3D11_EVENT_RESOLVE_SUBRESOURCE: {
        auto* a = reinterpret_cast <SK_D3D11_ResolveSubresourceArgs *> (hdr);

        if (SK_FAR_GPUTime_Active ())
          SK_FAR_GPUTime_Mark (a->pDevCtx, "ResolveSubresource", 0, nullptr, nullptr);

        SK_FAR_ResolveSubresource (a->pDevCtx, a->pDstResource, a->DstSubresource,
                                   a->pSrcResource, a->SrcSubresource, a->Format);
      } break;

      default:
        return;
    }

    hdr->skip = true; // FAR's detour made the call
  }

  // What went wrong in one of FAR's hooks
  struct error_s {
    DWORD     code    = 0;
    void*     at      = nullptr;
    ULONG_PTR access  = 0; // An access violation: 0 read, 1 write, 8 execute
    ULONG_PTR address = 0;
  };

  int NoteError (const EXCEPTION_POINTERS* pointers, error_s* error) noexcept
  {
    const auto& record = *pointers->ExceptionRecord;

    error->code = record.ExceptionCode;
    error->at   = record.ExceptionAddress;

    if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2)
    {
      error->access  = record.ExceptionInformation [0];
      error->address = record.ExceptionInformation [1];
    }

    return EXCEPTION_EXECUTE_HANDLER;
  }

  void LogError (SK_D3D11_Event ev, const error_s& error)
  {
    static constexpr const char* names [] =
      { "CreateBuffer", "CreateTexture2D", "CreateShaderResourceView", "Draw", "DrawIndexed", "Dispatch",
        "RSSetViewports", "OMSetRenderTargets", "ResolveSubresource" };

    static std::atomic <UINT> logged = 0;

    if (logged >= 20 || logged++ >= 20)
      return;

    HMODULE hModule              = nullptr;
    wchar_t wszPath [MAX_PATH+2] = { };

    if (GetModuleHandleExW ( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast <LPCWSTR> (error.at), &hModule ))
      GetModuleFileNameW (hModule, wszPath, MAX_PATH);

    const wchar_t* wszName = wcsrchr (wszPath, L'\\');

    const auto idx = static_cast <size_t> (ev);

    SK_LOG0 ( ( L"Error %08x at %ws+%llx in FAR's %hs (access %llu, address %llx): the game's call is made without FAR",
                  error.code, wszName != nullptr ? wszName + 1 : L"?",
                    reinterpret_cast <uintptr_t> (error.at) - reinterpret_cast <uintptr_t> (hModule),
                      idx < std::size (names) ? names [idx] : "event",
                        static_cast <uint64_t> (error.access), static_cast <uint64_t> (error.address) ), L"FAR PlugIn" );
  }

  // Special K catches an error in a plug-in's listener and makes the call itself, without a word in
  //   any log.  The same here (skip stays false), but FAR says so, and forgets what it kept of the
  //     draws before
  void SK_PLUGIN_CALL OnEvent (SK_D3D11_Event ev, SK_D3D11_EventHeader* hdr, void*)
  {
    error_s error;

    __try {
      HandleEvent (ev, hdr);
      return;
    }
    __except (NoteError (GetExceptionInformation (), &error)) {
    }

    SK_FAR_HDRUI_DrawLost ();
    LogError              (ev, error);
  }
}

void
SK_FAR_D3D11_InstallEvents (void)
{
  _D3D11Dev_CreateBuffer_Original             = far_d3d11::CreateBuffer;
  _D3D11Dev_CreateTexture2D_Original          = far_d3d11::CreateTexture2D;
  _D3D11Dev_CreateShaderResourceView_Original = far_d3d11::CreateShaderResourceView;
  _D3D11_Draw_Original                        = far_d3d11::Draw;
  _D3D11_DrawIndexed_Original                 = far_d3d11::DrawIndexed;
  _D3D11_Dispatch_Original                    = far_d3d11::Dispatch;
  _D3D11_RSSetViewports_Original              = far_d3d11::RSSetViewports;
  _D3D11_OMSetRenderTargets_Original          = far_d3d11::OMSetRenderTargets;
  _D3D11_ResolveSubresource_Original          = far_d3d11::ResolveSubresource;

  for ( auto ev : { SK_D3D11_EVENT_CREATE_BUFFER,         SK_D3D11_EVENT_CREATE_TEXTURE2D,
                    SK_D3D11_EVENT_CREATE_SHADER_RESOURCE_VIEW,
                    SK_D3D11_EVENT_DRAW,                  SK_D3D11_EVENT_DRAW_INDEXED,
                    SK_D3D11_EVENT_DISPATCH,              SK_D3D11_EVENT_RS_SET_VIEWPORTS,
                    SK_D3D11_EVENT_OM_SET_RENDER_TARGETS, SK_D3D11_EVENT_RESOLVE_SUBRESOURCE } )
  {
    SK_PlugIn_API->register_d3d11_cb (SK_PlugIn_Self, ev, far_d3d11::OnEvent, nullptr);
  }
}

