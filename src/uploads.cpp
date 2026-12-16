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
// NieR:Automata - smaller buffer uploads (part of the FAR plug-in)
//
//   2021+ code: the game's helpers that upload a buffer it marked as changed send the whole of
//     the buffer's copy in memory with UpdateSubresource, every frame for some.  At the title
//       screen that is six structured buffers of 256 KB to 1 MB (the ones a compute pass reads
//         and writes right after), 3.26 MB a frame, of which about 12 KB is not zero: ~0.26 ms
//           of the GPU's time over PCIe at 3840x2160, and as much of the CPU's.
//
//   FAR's function takes the helpers' call: it sends only the data up to its last byte that is
//     not zero and copies zeros over the rest from a buffer of zeros the graphics card keeps
//       (~60 us for all six).  The buffer ends up with the same bytes (read back and compared).
//         Small buffers, and ones with little to save, go to UpdateSubresource as they are, and
//           so does everything with the setting off.  Title screen, 3840x2160: 463 -> 515 FPS.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Uploads"
#endif

#include "patching.h"

#include <emmintrin.h>

namespace
{
  // Buffers smaller than this, or with less than this many zeros at their end, upload as they are
  constexpr UINT trim_min_size = 64 * 1024;
  constexpr UINT trim_min_zero = 32 * 1024;

  bool installed = false;

  // A buffer of zeros in video memory for each kind of buffer the uploads go to (copies need
  //   the same kind: structured with the same stride, raw, or neither).  Never released: a
  //     game thread could still be copying from one when FAR reloads.
  struct zero_buffer_s
  {
    ID3D11Device* device;
    UINT          misc;   // D3D11_RESOURCE_MISC_BUFFER_STRUCTURED or _ALLOW_RAW_VIEWS
    UINT          stride;
    UINT          size;
    ID3D11Buffer* buffer;
  };

  std::mutex                    zero_lock;
  std::vector <zero_buffer_s>   zero_buffers;

  // A buffer of zeros of at least 'size' bytes, of this kind and on pDev's device
  ID3D11Buffer*
  ZeroBuffer (ID3D11Device* pDev, UINT misc, UINT stride, UINT size)
  {
    std::scoped_lock lock (zero_lock);

    zero_buffer_s* match = nullptr;

    for ( auto& zero : zero_buffers )
    {
      if (zero.device == pDev && zero.misc == misc && zero.stride == stride)
      {
        if (zero.size >= size)
          return zero.buffer;

        match = &zero;
      }
    }

    // In whole MiB, a multiple of the stride
    UINT bytes = (size + (1024 * 1024 - 1)) & ~(1024U * 1024U - 1U);

    if (stride != 0)
      bytes = ((bytes + stride - 1) / stride) * stride;

    D3D11_BUFFER_DESC desc = { };

    desc.ByteWidth           = bytes;
    desc.Usage               = D3D11_USAGE_DEFAULT;
    desc.BindFlags           = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags           = misc;
    desc.StructureByteStride = stride;

    std::vector <uint8_t> zeros (bytes, 0);

    D3D11_SUBRESOURCE_DATA init = { zeros.data (), bytes, 0 };

    ID3D11Buffer* pBuffer = nullptr;

    if ( _D3D11Dev_CreateBuffer_Original == nullptr ||
         FAILED (_D3D11Dev_CreateBuffer_Original (pDev, &desc, &init, &pBuffer)) )
    {
      SK_LOGi0 (L"Could not make a %u-byte buffer of zeros (misc %x, stride %u)", bytes, misc, stride);
      return nullptr;
    }

    // The smaller one stays alive (see above), it is only no longer used
    if (match != nullptr)
    {
      match->size   = bytes;
      match->buffer = pBuffer;
    }

    else
      zero_buffers.push_back ({ pDev, misc, stride, bytes, pBuffer });

    return pBuffer;
  }

  // The end of the data: one past its last byte that is not zero (0 if all of it is)
  UINT
  DataEnd (const uint8_t* data, UINT size)
  {
    UINT end = size;

    for ( ; end % 64 != 0 ; --end )
    {
      if (data [end - 1] != 0)
        return end;
    }

    const __m128i zero = _mm_setzero_si128 ();

    for ( ; end != 0 ; end -= 64 )
    {
      const uint8_t* block = data + end - 64;

      const __m128i any =
        _mm_or_si128 ( _mm_or_si128 ( _mm_loadu_si128 (reinterpret_cast <const __m128i *> (block)),
                                      _mm_loadu_si128 (reinterpret_cast <const __m128i *> (block + 16)) ),
                       _mm_or_si128 ( _mm_loadu_si128 (reinterpret_cast <const __m128i *> (block + 32)),
                                      _mm_loadu_si128 (reinterpret_cast <const __m128i *> (block + 48)) ) );

      if (_mm_movemask_epi8 (_mm_cmpeq_epi8 (any, zero)) != 0xFFFF)
      {
        for ( UINT i = end ; i > end - 64 ; --i )
        {
          if (data [i - 1] != 0)
            return i;
        }
      }
    }

    return 0;
  }

  // The data, and zeros copied after it; false if the upload should go as it is
  bool
  TrimmedUpload (ID3D11DeviceContext* pDevCtx, ID3D11Resource* pDst, const void* pSrcData)
  {
    D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    pDst->GetType (&dim);

    if (dim != D3D11_RESOURCE_DIMENSION_BUFFER)
      return false;

    D3D11_BUFFER_DESC desc = { };
    static_cast <ID3D11Buffer *> (pDst)->GetDesc (&desc);

    if ( desc.Usage     != D3D11_USAGE_DEFAULT                 ||
        (desc.BindFlags &  D3D11_BIND_CONSTANT_BUFFER) != 0    ||
         desc.ByteWidth <  trim_min_size )
      return false;

    const UINT misc   = desc.MiscFlags & ( D3D11_RESOURCE_MISC_BUFFER_STRUCTURED |
                                           D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS );
    const UINT stride = (misc & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) != 0 ? desc.StructureByteStride : 0;

    if ( (misc & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) != 0 &&
         (stride == 0 || desc.ByteWidth % stride != 0) )
      return false;

    // Up to a whole element (16 bytes if it has none)
    const UINT unit = stride != 0 ? stride : 16;

    UINT used = DataEnd (static_cast <const uint8_t *> (pSrcData), desc.ByteWidth);

    used = ((used + unit - 1) / unit) * unit;
    used = std::min (used, desc.ByteWidth);

    if (desc.ByteWidth - used < trim_min_zero)
      return false;

    SK_ComPtr <ID3D11Device> pDev;
    pDevCtx->GetDevice (&pDev.p);

    ID3D11Buffer* pZero =
      pDev.p != nullptr ? ZeroBuffer (pDev.p, misc, stride, desc.ByteWidth - used) : nullptr;

    if (pZero == nullptr)
      return false;

    if (used != 0)
    {
      const D3D11_BOX data = { 0, 0, 0, used, 1, 1 };

      pDevCtx->UpdateSubresource (pDst, 0, &data, pSrcData, used, 0);
    }

    const D3D11_BOX zeros = { 0, 0, 0, desc.ByteWidth - used, 1, 1 };

    pDevCtx->CopySubresourceRegion (pDst, 0, used, 0, 0, pZero, 0, &zeros);

    return true;
  }

  // Takes the game's call to UpdateSubresource (same arguments): the whole buffer, no box
  void STDMETHODCALLTYPE
  BufferUpload ( ID3D11DeviceContext* pDevCtx,  ID3D11Resource* pDstResource, UINT DstSubresource,
                 const D3D11_BOX*     pDstBox,  const void*     pSrcData,
                 UINT                 SrcRowPitch, UINT         SrcDepthPitch )
  {
    if ( __FAR_SmallerUploads && pDstResource != nullptr && pSrcData != nullptr &&
         pDstBox == nullptr && DstSubresource == 0 )
    {
      if (TrimmedUpload (pDevCtx, pDstResource, pSrcData))
        return;
    }

    pDevCtx->UpdateSubresource (pDstResource, DstSubresource, pDstBox, pSrcData, SrcRowPitch, SrcDepthPitch);
  }
}

bool
SK_FAR_BufferUploads_Installed (void)
{
  return installed;
}

// 2021+ code: the three helpers (one binds the buffer to a stage's slot table, one as a compute
//   shader's resource, one as its unordered access view) upload alike.  Their call, call qword
//     [r10+180h] (UpdateSubresource; rcx the context, rdx the buffer, r8d 0, r9 no box, the data
//       and its size on the stack), becomes a call to a near jump to BufferUpload and a 2-byte
//         nop.  The wildcard is the offset of the buffer in the helper's object: 38h, 40h in the
//           Compat executables.  Each pattern is found once in every 2021+ executable (Steam
//             2021 and 2026, its hotfix, the Microsoft Store's, the Compat ones).
void
SK_FAR_InstallBufferUploads (void)
{
  if (installed)
    return;

  patch_site_s sites [] = {
    { "Buffer upload (slots)",
      "41 8B 41 18 45 33 C0 41 0F AF 41 14 49 8B 51 ?? 45 33 C9 48 8B 49 08 89 5C 24 30 "
      "89 44 24 28 48 8B 42 30 4C 8B 11 48 8B 12 48 89 44 24 20 41 FF 92 80 01 00 00",    46 },
    { "Buffer upload (CS SRV)",
      "41 8B 40 18 41 0F AF 40 14 49 8B 50 ?? 45 33 C0 48 8B 49 08 44 89 4C 24 30 "
      "89 44 24 28 48 8B 42 30 4C 8B 11 48 8B 12 48 89 44 24 20 41 FF 92 80 01 00 00",    44 },
    { "Buffer upload (CS UAV)",
      "41 8B 40 18 45 33 C9 41 0F AF 40 14 49 8B 50 ?? 45 33 C0 48 8B 4B 08 44 89 5C 24 30 "
      "89 44 24 28 48 8B 42 30 4C 8B 11 48 8B 12 48 89 44 24 20 41 FF 92 80 01 00 00",    47 }
  };

  uint8_t* thunk = nullptr;

  for ( auto& site : sites )
  {
    if ((! FindSite (site)) || site.addr [0] != 0x41 || site.addr [1] != 0xFF)
      continue;

    if (thunk == nullptr)
    {
      thunk = AllocNear (reinterpret_cast <uintptr_t> (site.addr), 4096);

      if (thunk == nullptr)
      {
        SK_LOGi0 (L"No memory near the buffer upload calls");
        return;
      }

      // jmp qword [rip+0] | dq BufferUpload
      const void* target = reinterpret_cast <const void *> (&BufferUpload);

      const uint8_t jump [6] = { 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 };

      memcpy (thunk,     jump,    sizeof (jump));
      memcpy (thunk + 6, &target, sizeof (target));

      FlushInstructionCache (GetCurrentProcess (), thunk, 14);
    }

    // call thunk | xchg ax,ax
    const int64_t rel = thunk - (site.addr + 5);

    if (rel < INT32_MIN || rel > INT32_MAX)
      continue;

    const auto rel32 = static_cast <int32_t> (rel);

    uint8_t call [7] = { 0xE8, 0x00, 0x00, 0x00, 0x00, 0x66, 0x90 };

    memcpy (&call [1], &rel32, 4);

    WriteCode (site.addr, call, sizeof (call));

    installed = true;
  }

  if (installed)
    SK_LOGi0 (L"Buffer uploads go through FAR (%ws)", __FAR_SmallerUploads ? L"trimmed" : L"as they are");
}
