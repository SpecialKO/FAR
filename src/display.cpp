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
// NieR: Automata virtual display output.
//
//  The game picks an adapter, a monitor (DXGI output) and a display mode before it
//    creates its device, and it keeps only adapters that have at least one output.
//      With no monitor at all (a disconnected Remote Desktop session, a headless
//        machine) the list is empty, but the game never checks the count and reads
//          the first entry anyway: an access violation at startup (Steam exe+25E648).
//
//  Nine places in the game use that list or the chosen output without a check
//    (mode pick, adapter pick, window placement, options menu resolutions, saving
//      the names on exit, HDR check, fullscreen).  Rather than patch each one,
//        this gives the game one believable output when, and only when, no adapter
//          in the system has any:
//
//    * on the adapter with the most dedicated video memory (not a software one)
//    * only for calls from the game's own code; Special K sees the real list
//    * desktop rectangle = the session's screen, modes up to that size at 60 Hz
//    * IDXGIOutput6::GetDesc1 reports SDR, so the game stays on its SDR path
//    * no fullscreen: calls that need a real output fail
//
//  Rendering itself needs no output: a windowed swap chain presents fine without
//    one (DXGI reports the presents as occluded).
//

#include <SpecialK/stdafx.h>

#include "game.h"

#include <dxgi1_6.h>
#include <intrin.h>

#include <vector>

#pragma intrinsic (_ReturnAddress)

namespace
{
  using EnumOutputs_pfn =
    HRESULT (STDMETHODCALLTYPE *)(IDXGIAdapter*, UINT, IDXGIOutput**);

  EnumOutputs_pfn EnumOutputs_Original = nullptr;
  void*           EnumOutputs_Target   = nullptr;

  uintptr_t       game_begin = 0;
  uintptr_t       game_end   = 0;

  volatile LONG   virtual_outputs_made = 0;

  bool
  IsGameCaller (void* ret)
  {
    const auto addr =
      reinterpret_cast <uintptr_t> (ret);

    return addr >= game_begin && addr < game_end;
  }

  // CreateDXGIFactory1 of the system's dxgi.dll, by its full path.  Special K is the game's
  //   local dxgi.dll: LoadLibraryExW (L"dxgi.dll", ..., LOAD_LIBRARY_SEARCH_SYSTEM32) returns
  //     Special K, as a module of that name is loaded already (the search flags only matter for
  //       a file not yet loaded).  Special K's CreateDXGIFactory1 waits for its GPU vendor library
  //         (NvAPI, ~150 ms) and then starts its DXGI start-up on the calling thread: at boot, on
  //           Special K's plug-in thread, while the game's main thread goes on.  A game that asks
  //             for its own factory meanwhile is let through when this thread is, and can make its
  //               D3D11 device before Special K hooks D3D11CreateDevice (~13 ms later): the start
  //                 then fails with the game's "Graphic::Startup() FAILED. No Graphic Memory".
  //                   The system's factory starts nothing of Special K's, and FAR's boot no longer
  //                     waits ~0.5 s in it.  (Special K's own DXGI start-up has the same race with
  //                       the game: startup_error.cpp waits for the hook at the game's call.)
  using CreateDXGIFactory1_pfn = HRESULT (WINAPI *)(REFIID, void**);

  CreateDXGIFactory1_pfn
  SystemCreateDXGIFactory1 (void)
  {
    static const CreateDXGIFactory1_pfn pfn = []
    {
      wchar_t wszPath [MAX_PATH + 16] = { };

      const UINT len =
        GetSystemDirectoryW (wszPath, MAX_PATH);

      if (len == 0 || len >= MAX_PATH)
        return static_cast <CreateDXGIFactory1_pfn> (nullptr);

      wcscat_s (wszPath, L"\\dxgi.dll");

      return
        reinterpret_cast <CreateDXGIFactory1_pfn> (
          GetProcAddress (LoadLibraryExW (wszPath, nullptr, 0), "CreateDXGIFactory1") );
    }();

    return pfn;
  }

  // Does any adapter on the system have a real output?  Also picks the adapter
  //   that should carry the virtual one: hardware, most dedicated video memory.
  bool
  FindVirtualOutputAdapter (LUID& luid_out)
  {
    const auto CreateFactory1 =
      SystemCreateDXGIFactory1 ();

    if (CreateFactory1 == nullptr)
      return false;

    SK_ComPtr <IDXGIFactory1> pFactory;

    if (FAILED (CreateFactory1 (IID_PPV_ARGS (&pFactory.p))))
      return false;

    SIZE_T best_vram = 0;
    bool   found     = false;

    SK_ComPtr <IDXGIAdapter1> pAdapter;

    for ( UINT i = 0 ;
            SUCCEEDED (pFactory->EnumAdapters1 (i, &pAdapter.p)) ;
              ++i, pAdapter.Release () )
    {
      SK_ComPtr <IDXGIOutput> pOutput;

      if (SUCCEEDED (EnumOutputs_Original (pAdapter, 0, &pOutput.p)))
        return false; // A real monitor exists: leave everything alone

      DXGI_ADAPTER_DESC1 desc = { };

      if ( FAILED (pAdapter->GetDesc1 (&desc)) ||
                  (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) )
        continue;

      if ((! found) || desc.DedicatedVideoMemory > best_vram)
      {
        best_vram = desc.DedicatedVideoMemory;
        luid_out  = desc.AdapterLuid;
        found     = true;
      }
    }

    return found;
  }

  class SK_FAR_VirtualOutput final : public IDXGIOutput6
  {
  public:
    explicit
    SK_FAR_VirtualOutput (IDXGIAdapter* pParent) : parent_ (pParent)
    {
      width_  = std::max (640, GetSystemMetrics (SM_CXSCREEN));
      height_ = std::max (360, GetSystemMetrics (SM_CYSCREEN));

      static constexpr POINT sizes [] = {
        {  1280,  720 }, {  1366,  768 }, {  1600,  900 }, {  1920, 1080 },
        {  2560, 1440 }, {  3200, 1800 }, {  3840, 2160 }
      };

      for (const auto& size : sizes)
      {
        if (size.x < width_ && size.y <= height_)
          sizes_.push_back (size);
      }

      sizes_.push_back ({ width_, height_ });
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface (REFIID riid, void** ppvObj) override
    {
      if (ppvObj == nullptr)
        return E_POINTER;

      if ( riid == __uuidof (IUnknown)     || riid == __uuidof (IDXGIObject)  ||
           riid == __uuidof (IDXGIOutput)  || riid == __uuidof (IDXGIOutput1) ||
           riid == __uuidof (IDXGIOutput2) || riid == __uuidof (IDXGIOutput3) ||
           riid == __uuidof (IDXGIOutput4) || riid == __uuidof (IDXGIOutput5) ||
           riid == __uuidof (IDXGIOutput6) )
      {
        AddRef ();
        *ppvObj = static_cast <IDXGIOutput6 *> (this);
        return S_OK;
      }

      *ppvObj = nullptr;
      return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef  (void) override { return InterlockedIncrement (&refs_); }
    ULONG STDMETHODCALLTYPE Release (void) override
    {
      const ULONG refs =
        InterlockedDecrement (&refs_);

      if (refs == 0)
        delete this;

      return refs;
    }

    // IDXGIObject
    HRESULT STDMETHODCALLTYPE SetPrivateData          (REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface (REFGUID, const IUnknown*)   override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPrivateData          (REFGUID, UINT*, void*)      override { return DXGI_ERROR_NOT_FOUND; }
    HRESULT STDMETHODCALLTYPE GetParent               (REFIID riid, void** ppParent) override
    {
      return parent_->QueryInterface (riid, ppParent);
    }

    // IDXGIOutput
    HRESULT STDMETHODCALLTYPE GetDesc (DXGI_OUTPUT_DESC* pDesc) override
    {
      if (pDesc == nullptr)
        return E_INVALIDARG;

      *pDesc = { };

      wcsncpy_s (pDesc->DeviceName, L"\\\\.\\FAR_VIRTUAL1", _TRUNCATE);

      pDesc->DesktopCoordinates = { 0, 0, width_, height_ };
      pDesc->AttachedToDesktop  = TRUE;
      pDesc->Rotation           = DXGI_MODE_ROTATION_IDENTITY;
      pDesc->Monitor            = MonitorFromPoint ({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);

      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetDisplayModeList ( DXGI_FORMAT EnumFormat, UINT, UINT* pNumModes,
                                                   DXGI_MODE_DESC* pDesc ) override
    {
      return FillModes (EnumFormat, pNumModes, pDesc,
        [](DXGI_MODE_DESC& out, const DXGI_MODE_DESC1& in)
        { out = *reinterpret_cast <const DXGI_MODE_DESC *> (&in); });
    }

    HRESULT STDMETHODCALLTYPE FindClosestMatchingMode ( const DXGI_MODE_DESC* pModeToMatch,
                                                        DXGI_MODE_DESC* pClosestMatch, IUnknown* ) override
    {
      if (pModeToMatch == nullptr || pClosestMatch == nullptr)
        return E_INVALIDARG;

      DXGI_MODE_DESC1 match = Closest (pModeToMatch->Width, pModeToMatch->Height);

      match.Format = pModeToMatch->Format != DXGI_FORMAT_UNKNOWN ?
                     pModeToMatch->Format : DXGI_FORMAT_R8G8B8A8_UNORM;

      *pClosestMatch = *reinterpret_cast <DXGI_MODE_DESC *> (&match);

      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE WaitForVBlank               (void)                                   override { return S_OK; }
    HRESULT STDMETHODCALLTYPE TakeOwnership               (IUnknown*, BOOL)                        override { return DXGI_ERROR_UNSUPPORTED; }
    void    STDMETHODCALLTYPE ReleaseOwnership            (void)                                   override { }
    HRESULT STDMETHODCALLTYPE GetGammaControlCapabilities (DXGI_GAMMA_CONTROL_CAPABILITIES*)       override { return DXGI_ERROR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE SetGammaControl             (const DXGI_GAMMA_CONTROL*)              override { return DXGI_ERROR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE GetGammaControl             (DXGI_GAMMA_CONTROL*)                    override { return DXGI_ERROR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE SetDisplaySurface           (IDXGISurface*)                          override { return DXGI_ERROR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE GetDisplaySurfaceData       (IDXGISurface*)                          override { return DXGI_ERROR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE GetFrameStatistics          (DXGI_FRAME_STATISTICS*)                 override { return DXGI_ERROR_FRAME_STATISTICS_DISJOINT; }

    // IDXGIOutput1
    HRESULT STDMETHODCALLTYPE GetDisplayModeList1 ( DXGI_FORMAT EnumFormat, UINT, UINT* pNumModes,
                                                    DXGI_MODE_DESC1* pDesc ) override
    {
      return FillModes (EnumFormat, pNumModes, pDesc,
        [](DXGI_MODE_DESC1& out, const DXGI_MODE_DESC1& in) { out = in; });
    }

    HRESULT STDMETHODCALLTYPE FindClosestMatchingMode1 ( const DXGI_MODE_DESC1* pModeToMatch,
                                                         DXGI_MODE_DESC1* pClosestMatch, IUnknown* ) override
    {
      if (pModeToMatch == nullptr || pClosestMatch == nullptr)
        return E_INVALIDARG;

      *pClosestMatch = Closest (pModeToMatch->Width, pModeToMatch->Height);

      pClosestMatch->Format = pModeToMatch->Format != DXGI_FORMAT_UNKNOWN ?
                              pModeToMatch->Format : DXGI_FORMAT_R8G8B8A8_UNORM;

      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetDisplaySurfaceData1 (IDXGIResource*)                    override { return DXGI_ERROR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DuplicateOutput        (IUnknown*, IDXGIOutputDuplication**) override { return DXGI_ERROR_UNSUPPORTED; }

    // IDXGIOutput2
    BOOL    STDMETHODCALLTYPE SupportsOverlays (void) override { return FALSE; }

    // IDXGIOutput3
    HRESULT STDMETHODCALLTYPE CheckOverlaySupport (DXGI_FORMAT, IUnknown*, UINT* pFlags) override
    {
      if (pFlags != nullptr)
         *pFlags = 0;

      return S_OK;
    }

    // IDXGIOutput4
    HRESULT STDMETHODCALLTYPE CheckOverlayColorSpaceSupport (DXGI_FORMAT, DXGI_COLOR_SPACE_TYPE,
                                                             IUnknown*, UINT* pFlags) override
    {
      if (pFlags != nullptr)
         *pFlags = 0;

      return S_OK;
    }

    // IDXGIOutput5
    HRESULT STDMETHODCALLTYPE DuplicateOutput1 (IUnknown*, UINT, UINT, const DXGI_FORMAT*,
                                                IDXGIOutputDuplication**) override { return DXGI_ERROR_UNSUPPORTED; }

    // IDXGIOutput6
    HRESULT STDMETHODCALLTYPE GetDesc1 (DXGI_OUTPUT_DESC1* pDesc) override
    {
      if (pDesc == nullptr)
        return E_INVALIDARG;

      DXGI_OUTPUT_DESC desc = { };
      GetDesc        (&desc);

      *pDesc = { };

      wcsncpy_s (pDesc->DeviceName, desc.DeviceName, _TRUNCATE);

      pDesc->DesktopCoordinates    = desc.DesktopCoordinates;
      pDesc->AttachedToDesktop     = desc.AttachedToDesktop;
      pDesc->Rotation              = desc.Rotation;
      pDesc->Monitor               = desc.Monitor;
      pDesc->BitsPerColor          = 8;
      pDesc->ColorSpace            = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
      pDesc->RedPrimary   [0]      = 0.640f; pDesc->RedPrimary   [1] = 0.330f;
      pDesc->GreenPrimary [0]      = 0.300f; pDesc->GreenPrimary [1] = 0.600f;
      pDesc->BluePrimary  [0]      = 0.150f; pDesc->BluePrimary  [1] = 0.060f;
      pDesc->WhitePoint   [0]      = 0.3127f;pDesc->WhitePoint   [1] = 0.3290f;
      pDesc->MinLuminance          =   0.5f;
      pDesc->MaxLuminance          = 270.0f;
      pDesc->MaxFullFrameLuminance = 270.0f;

      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CheckHardwareCompositionSupport (UINT* pFlags) override
    {
      if (pFlags != nullptr)
         *pFlags = 0;

      return S_OK;
    }

  private:
    DXGI_MODE_DESC1 Mode (const POINT& size) const
    {
      DXGI_MODE_DESC1 mode = { };

      mode.Width                   = static_cast <UINT> (size.x);
      mode.Height                  = static_cast <UINT> (size.y);
      mode.RefreshRate.Numerator   = 60;
      mode.RefreshRate.Denominator = 1;
      mode.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
      mode.ScanlineOrdering        = DXGI_MODE_SCANLINE_ORDER_PROGRESSIVE;
      mode.Scaling                 = DXGI_MODE_SCALING_UNSPECIFIED;

      return mode;
    }

    DXGI_MODE_DESC1 Closest (UINT width, UINT height) const
    {
      const POINT* best      = &sizes_.back ();
      int64_t      best_diff = INT64_MAX;

      for (const auto& size : sizes_)
      {
        const int64_t diff =
          std::abs (static_cast <int64_t> (size.x) - width) +
          std::abs (static_cast <int64_t> (size.y) - height);

        if (diff < best_diff)
        {
          best_diff = diff;
          best      = &size;
        }
      }

      return Mode (*best);
    }

    template <typename desc_t, typename copy_fn>
    HRESULT FillModes (DXGI_FORMAT format, UINT* pNumModes, desc_t* pDesc, copy_fn copy) const
    {
      if (pNumModes == nullptr)
        return E_INVALIDARG;

      const UINT count =
        format == DXGI_FORMAT_UNKNOWN ? 0 : static_cast <UINT> (sizes_.size ());

      if (pDesc == nullptr)
      {
        *pNumModes = count;
        return S_OK;
      }

      const UINT n =
        std::min (*pNumModes, count);

      for (UINT i = 0; i < n; ++i)
      {
        DXGI_MODE_DESC1 mode = Mode (sizes_ [i]);
                        mode.Format = format;

        copy (pDesc [i], mode);
      }

      *pNumModes = n;

      return n < count ? DXGI_ERROR_MORE_DATA : S_OK;
    }

    volatile ULONG               refs_ = 1;
    SK_ComPtr <IDXGIAdapter>     parent_;
    LONG                         width_  = 0;
    LONG                         height_ = 0;
    std::vector <POINT>          sizes_;
  };

  HRESULT
  STDMETHODCALLTYPE
  EnumOutputs_Detour (IDXGIAdapter* This, UINT Output, IDXGIOutput** ppOutput)
  {
    const HRESULT hr =
      EnumOutputs_Original (This, Output, ppOutput);

    if ( hr       != DXGI_ERROR_NOT_FOUND ||
         Output   != 0                    ||
         ppOutput == nullptr              ||
         (! IsGameCaller (_ReturnAddress ())) )
    {
      return hr;
    }

    LUID luid = { };

    if (! FindVirtualOutputAdapter (luid))
      return hr;

    SK_ComQIPtr <IDXGIAdapter1> pAdapter1 (This);
    DXGI_ADAPTER_DESC1          desc = { };

    if ( pAdapter1 == nullptr || FAILED (pAdapter1->GetDesc1 (&desc)) ||
         desc.AdapterLuid.LowPart  != luid.LowPart                    ||
         desc.AdapterLuid.HighPart != luid.HighPart )
    {
      return hr;
    }

    *ppOutput =
      new SK_FAR_VirtualOutput (This);

    if (InterlockedIncrement (&virtual_outputs_made) == 1)
    {
      dll_log->Log ( L"[ FAR Disp ]  No display output on any adapter; giving the game a "
                     L"virtual %dx%d output on '%ws'",
                       GetSystemMetrics (SM_CXSCREEN), GetSystemMetrics (SM_CYSCREEN),
                         desc.Description );
    }

    return S_OK;
  }
}

void
SK_FAR_Display_Init (void)
{
  auto* const pBase =
    reinterpret_cast <BYTE *> (GetModuleHandleW (nullptr));

  const auto* const pNt =
    reinterpret_cast <IMAGE_NT_HEADERS *> (
      pBase + reinterpret_cast <IMAGE_DOS_HEADER *> (pBase)->e_lfanew );

  game_begin = reinterpret_cast <uintptr_t> (pBase);
  game_end   = game_begin + pNt->OptionalHeader.SizeOfImage;

  // The system's factory, not Special K's (see SystemCreateDXGIFactory1)
  const auto CreateFactory1 =
    SystemCreateDXGIFactory1 ();

  SK_ComPtr <IDXGIFactory1> pFactory;
  SK_ComPtr <IDXGIAdapter1> pAdapter;

  if ( CreateFactory1 == nullptr                                         ||
       FAILED (CreateFactory1 (IID_PPV_ARGS (&pFactory.p)))              ||
       FAILED (pFactory->EnumAdapters1 (0, &pAdapter.p)) )
  {
    dll_log->Log (L"[ FAR Disp ]  No DXGI adapter to hook; virtual output disabled");
    return;
  }

  // Every adapter dxgi.dll hands out shares one vtable (slot 7 = EnumOutputs)
  EnumOutputs_Target =
    (*reinterpret_cast <void ***> (pAdapter.p)) [7];

  if ( SK_CreateFuncHook ( L"IDXGIAdapter::EnumOutputs (FAR)",
                             EnumOutputs_Target,
                             EnumOutputs_Detour,
         reinterpret_cast <void **> (&EnumOutputs_Original) ) == MH_OK )
  {
    SK_EnableHook (EnumOutputs_Target);
  }

  else
    dll_log->Log (L"[ FAR Disp ]  EnumOutputs hook failed; virtual output disabled");
}
