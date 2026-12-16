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


//
// D3D11: Special K's before events stand in for the detours FAR used to put on
//   Special K's own D3D11 hooks.  A before listener calls FAR's detour, which does
//     what it did before and calls the "original" itself; Special K then skips its
//       own call.  The originals call the device or context again: Special K does not
//         raise an event for a call made from inside that same event, so the call goes
//           through Special K's usual path, as the detour's original did.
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

  void SK_PLUGIN_CALL OnEvent (SK_D3D11_Event ev, SK_D3D11_EventHeader* hdr, void*)
  {
    if (hdr->phase != SK_D3D11_PHASE_BEFORE || in_original != 0)
      return;

    switch (ev)
    {
      case SK_D3D11_EVENT_CREATE_BUFFER: {
        auto* a = reinterpret_cast <SK_D3D11_CreateBufferArgs *> (hdr);
        hdr->hr = SK_FAR_CreateBuffer (a->pDevice, a->pDesc, a->pInitialData, a->ppBuffer);
      } break;

      case SK_D3D11_EVENT_CREATE_TEXTURE2D: {
        auto* a = reinterpret_cast <SK_D3D11_CreateTexture2DArgs *> (hdr);
        hdr->hr = SK_FAR_CreateTexture2D (a->pDevice, a->pDesc, a->pInitialData, a->ppTexture2D);
      } break;

      case SK_D3D11_EVENT_CREATE_SHADER_RESOURCE_VIEW: {
        auto* a = reinterpret_cast <SK_D3D11_CreateShaderResourceViewArgs *> (hdr);
        hdr->hr = SK_FAR_CreateShaderResourceView (a->pDevice, a->pResource, a->pDesc, a->ppSRView);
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

