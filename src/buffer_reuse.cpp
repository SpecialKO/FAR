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
// NieR:Automata - identical buffers reused (part of the FAR plug-in)
//
//   The world is streamed in hexagonal cells.  Crossing a cell's edge, the game builds the same
//     geometry again: in the Amusement Park, walking back and forth over one edge, its update
//       thread created the same 8 vertex and 4 index buffers (27 MB, the same bytes each time) 0.3 s
//         after each crossing, 5-7 ms of CreateBuffer at about 3 GB/s in one frame, and its loading
//           thread 20 MB more on the way back.  Of the 1,456 MB of large buffers the game created in
//             37 s there, 1,303 MB were bytes it had created before (FAR.Debug frameprobe <n> hash).
//
//   FAR keeps the large immutable vertex and index buffers the game creates (a reference of its
//     own), under a hash of their bytes and their description.  When the game asks for one with the
//       same bytes again, it gets the kept buffer (one more reference) instead of a new one: no
//         allocation and no copy.  An immutable buffer's contents cannot change, so two of the game's
//           objects sharing one draw what two equal buffers would.  FAR lets go of the buffers that
//             only FAR still holds, the longest unasked first, past a budget (FAR.BufferReuseMB), and
//               of all of them when the setting goes off.
//
//   The hash: 128 bits from four lanes over the bytes, at about 14 GB/s (27 MB in about 2 ms, where
//     creating it took 5-7 ms).  A buffer whose bytes differ in a single word always hashes apart.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Buffers"
#endif

bool __FAR_ReuseBuffers  = far_framerate_defaults.reuse_buffers; // Reuse Identical Buffers (FAR.ReuseBuffers)
int  __FAR_BufferReuseMB = 512;                                  // budget for the buffers only FAR holds

namespace
{
  constexpr UINT min_bytes = 64 * 1024; // smaller ones cost little to create

  struct key_s
  {
    uint64_t      lo, hi;  // the bytes' hash
    uint32_t      bytes, bind, stride;
    ID3D11Device* device;

    bool operator== (const key_s&) const = default;
  };

  struct key_hash_s
  {
    size_t operator() (const key_s& k) const noexcept { return static_cast <size_t> (k.lo ^ (k.hi * 0x9E3779B97F4A7C15ULL)); }
  };

  struct entry_s
  {
    ID3D11Buffer* buffer = nullptr; // FAR's reference
    uint64_t      last   = 0;       // last asked for (a counter)
    uint32_t      bytes  = 0;
  };

  struct cache_s
  {
    SRWLOCK                                         lock = SRWLOCK_INIT;
    std::unordered_map <key_s, entry_s, key_hash_s> entries;
    uint64_t                                        held  = 0; // bytes of the kept buffers
    uint64_t                                        clock = 0;

    // Since the last reset (FAR.Debug buffers reset)
    uint64_t hits = 0, misses = 0, hit_bytes = 0, miss_bytes = 0, released = 0, released_bytes = 0;
    uint64_t hash_ticks = 0, create_ticks = 0;
  } cache;

  thread_local bool last_hit = false;

  inline uint64_t
  Mix (uint64_t h)
  {
    h ^= h >> 33; h *= 0xFF51AFD7ED558CCDULL;
    h ^= h >> 33; h *= 0xC4CEB9FE1A85EC53ULL;
    h ^= h >> 33;

    return h;
  }

  // Four lanes, 32 bytes a step; each lane's step is one-to-one in its state, so bytes that differ
  //   in one word keep that lane's state apart to the end
  void
  Hash (const uint8_t* p, size_t n, uint64_t& lo, uint64_t& hi)
  {
    constexpr uint64_t m = 0xFF51AFD7ED558CCDULL;

    uint64_t a = 0x9E3779B97F4A7C15ULL, b = 0x632BE59BD9B4E019ULL,
             c = 0xC4CEB9FE1A85EC53ULL, d = 0x85EBCA77C2B2AE63ULL;

    auto step = [&](const uint64_t (&v) [4])
    {
      a = (a ^ v [0]) * m; a ^= a >> 29;
      b = (b ^ v [1]) * m; b ^= b >> 29;
      c = (c ^ v [2]) * m; c ^= c >> 29;
      d = (d ^ v [3]) * m; d ^= d >> 29;
    };

    size_t i = 0;

    for ( ; i + 32 <= n ; i += 32 )
    {
      uint64_t v [4];
      memcpy (v, p + i, 32);
      step (v);
    }

    // The rest, zero-padded; the length goes into the result
    uint64_t v [4] = { };
    memcpy (v, p + i, n - i);
    step (v);

    lo = Mix (a + Mix (c ^ n));
    hi = Mix (b + Mix (d + n));
  }

  bool
  Eligible (const D3D11_BUFFER_DESC* d, const D3D11_SUBRESOURCE_DATA* init)
  {
    constexpr UINT vb_ib = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER;

    return d    != nullptr && init != nullptr && init->pSysMem != nullptr &&
           d->Usage          == D3D11_USAGE_IMMUTABLE && d->CPUAccessFlags == 0 && d->MiscFlags == 0 &&
           d->BindFlags      != 0 && (d->BindFlags & ~vb_ib) == 0 &&
           d->ByteWidth      >= min_bytes;
  }

  ULONG
  RefCount (IUnknown* p)
  {
    p->AddRef ();
    return p->Release ();
  }

  // Lock held: let go of the buffers only FAR holds, the longest unasked first, past the budget
  void
  Trim (uint64_t budget)
  {
    std::vector <std::pair <uint64_t, key_s>> idle;
    uint64_t                                  idle_bytes = 0;

    for ( const auto& [k, e] : cache.entries )
    {
      if (RefCount (e.buffer) == 1)
      {
        idle.emplace_back (e.last, k);
        idle_bytes += e.bytes;
      }
    }

    if (idle_bytes <= budget)
      return;

    std::sort (idle.begin (), idle.end (), [](const auto& x, const auto& y) { return x.first < y.first; });

    for ( const auto& [last, k] : idle )
    {
      if (idle_bytes <= budget)
        break;

      auto it = cache.entries.find (k);

      if (it == cache.entries.end ())
        continue;

      idle_bytes           -= it->second.bytes;
      cache.held           -= it->second.bytes;
      cache.released_bytes += it->second.bytes;
      cache.released       += 1;

      it->second.buffer->Release ();
      cache.entries.erase (it);
    }
  }

  // Lock held
  void
  ReleaseAll (void)
  {
    for ( auto& [k, e] : cache.entries )
      e.buffer->Release ();

    cache.entries.clear ();
    cache.held = 0;
  }

  uint64_t
  Budget (void)
  {
    return static_cast <uint64_t> (std::clamp (__FAR_BufferReuseMB, 0, 16384)) * 1048576ULL;
  }
}

// SK_FAR_CreateBuffer: a buffer this keeps?
bool
SK_FAR_BufferReuse_Eligible (const D3D11_BUFFER_DESC* pDesc, const D3D11_SUBRESOURCE_DATA* pInitialData)
{
  last_hit = false;

  return __FAR_ReuseBuffers && (! game_state.is2017 ()) && Eligible (pDesc, pInitialData);
}

// SK_FAR_CreateBuffer: the kept buffer with the same bytes, or a new one (then kept)
HRESULT
SK_FAR_BufferReuse_Create ( ID3D11Device*                 This,
                            const D3D11_BUFFER_DESC*      pDesc,
                            const D3D11_SUBRESOURCE_DATA* pInitialData,
                            ID3D11Buffer**                ppBuffer )
{
  const uint64_t t0 = __rdtsc ();

  key_s key { };

  Hash (static_cast <const uint8_t *> (pInitialData->pSysMem), pDesc->ByteWidth, key.lo, key.hi);

  key.bytes  = pDesc->ByteWidth;
  key.bind   = pDesc->BindFlags;
  key.stride = pDesc->StructureByteStride;
  key.device = This;

  const uint64_t t1 = __rdtsc ();

  AcquireSRWLockExclusive (&cache.lock);

  cache.hash_ticks += t1 - t0;

  if (auto it = cache.entries.find (key); it != cache.entries.end ())
  {
    ID3D11Buffer* buffer = it->second.buffer;

    buffer->AddRef ();

    it->second.last  = ++cache.clock;
    cache.hits      += 1;
    cache.hit_bytes += pDesc->ByteWidth;

    ReleaseSRWLockExclusive (&cache.lock);

    *ppBuffer = buffer;
    last_hit  = true;

    return S_OK;
  }

  ReleaseSRWLockExclusive (&cache.lock);

  const HRESULT hr =
    _D3D11Dev_CreateBuffer_Original (This, pDesc, pInitialData, ppBuffer);

  const uint64_t t2 = __rdtsc ();

  if (FAILED (hr) || *ppBuffer == nullptr)
    return hr;

  // A new buffer can sit where one FAR keeps the last upload of was (repeat_uploads.cpp)
  SK_FAR_RepeatUploads_BufferCreated (*ppBuffer);

  AcquireSRWLockExclusive (&cache.lock);

  cache.misses       += 1;
  cache.miss_bytes   += pDesc->ByteWidth;
  cache.create_ticks += t2 - t1;

  // Another thread can have made the same one meanwhile: that one stays the kept one
  if (cache.entries.find (key) == cache.entries.end ())
  {
    (*ppBuffer)->AddRef ();

    cache.entries [key] = { *ppBuffer, ++cache.clock, pDesc->ByteWidth };
    cache.held         += pDesc->ByteWidth;

    if (cache.held > Budget ())
      Trim (Budget ());
  }

  ReleaseSRWLockExclusive (&cache.lock);

  return hr;
}

// The frame probe: did this thread's last CreateBuffer get a kept buffer
bool
SK_FAR_BufferReuse_LastWasHit (void)
{
  return last_hit;
}

// Each frame (render thread): the setting off lets go of every buffer
void
SK_FAR_BufferReuse_EndFrame (void)
{
  static uint64_t frame = 0;

  if (__FAR_ReuseBuffers && (++frame % 120) != 0)
    return;

  AcquireSRWLockExclusive (&cache.lock);

  if (! __FAR_ReuseBuffers)
  {
    if (! cache.entries.empty ())
    {
      SK_LOGi0 (L"Reuse Identical Buffers off: %zu kept buffers (%.1f MB) let go",
                  cache.entries.size (), cache.held / 1048576.0);

      ReleaseAll ();
    }
  }

  // Twice a second: a smaller budget takes effect
  else if (cache.held > Budget ())
    Trim (Budget ());

  ReleaseSRWLockExclusive (&cache.lock);
}

// FAR.Debug buffers [reset]
std::string
SK_FAR_BufferReuse_Status (bool reset)
{
  AcquireSRWLockExclusive (&cache.lock);

  size_t   idle       = 0;
  uint64_t idle_bytes = 0;

  for ( const auto& [k, e] : cache.entries )
  {
    if (RefCount (e.buffer) == 1)
    {
      idle       += 1;
      idle_bytes += e.bytes;
    }
  }

  // The time stamp counter's rate, measured once against QueryPerformanceCounter
  static const double ticks_us = []
  {
    LARGE_INTEGER q0, q1, f;
    QueryPerformanceFrequency (&f);
    QueryPerformanceCounter   (&q0);
    const uint64_t t0 = __rdtsc ();
    Sleep (20);
    QueryPerformanceCounter   (&q1);
    const uint64_t t1 = __rdtsc ();
    return static_cast <double> (t1 - t0) /
          (static_cast <double> (q1.QuadPart - q0.QuadPart) * 1e6 / static_cast <double> (f.QuadPart));
  } ();

  std::string text =
    std::format ( "Reuse Identical Buffers {}: {} kept ({:.1f} MB), {} only FAR holds ({:.1f} MB, budget {} MB); "
                  "{} reused ({:.1f} MB), {} created ({:.1f} MB, {:.1f} ms), {} let go ({:.1f} MB); hashing {:.1f} ms",
                  __FAR_ReuseBuffers ? "on" : "off",
                  cache.entries.size (), cache.held / 1048576.0, idle, idle_bytes / 1048576.0, __FAR_BufferReuseMB,
                  cache.hits, cache.hit_bytes / 1048576.0, cache.misses, cache.miss_bytes / 1048576.0,
                  cache.create_ticks / ticks_us / 1000.0, cache.released, cache.released_bytes / 1048576.0,
                  cache.hash_ticks / ticks_us / 1000.0 );

  if (reset)
  {
    cache.hits = cache.misses = cache.hit_bytes = cache.miss_bytes = 0;
    cache.released = cache.released_bytes = cache.hash_ticks = cache.create_ticks = 0;
  }

  ReleaseSRWLockExclusive (&cache.lock);

  return text;
}

// Unloading: FAR's references go
void
SK_FAR_BufferReuse_Shutdown (void)
{
  AcquireSRWLockExclusive (&cache.lock);
  ReleaseAll ();
  ReleaseSRWLockExclusive (&cache.lock);
}
