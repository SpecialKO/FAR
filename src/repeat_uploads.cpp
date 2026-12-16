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
// NieR:Automata - repeated buffer uploads skipped (part of the FAR plug-in)
//
//   2021+ code (addresses here: Steam's 2026 build): at the start of each frame the render thread
//     sends every buffer the game marked as changed since the last frame (exe+24a070).  Each one
//       is a Map with WRITE_DISCARD, a copy and an Unmap (exe+256500), about 0.4 us of the render
//         thread's time.  The game marks a buffer at each commit, changed or not: in a quiet scene
//           (the sewer, 3840x2160) 1,052 of the 2,234 uploads a frame send the same bytes the buffer
//             got last time (FAR.Debug frameprobe).
//
//   FAR's function takes the flush's call for each upload and keeps a copy of the bytes it last
//     sent to each buffer (the ID3D11Buffer, not the game's object).  An upload of the same size
//       and bytes returns as done without the Map: the buffer still holds them.  The buffers are
//         dynamic, which only Map can write, and the game maps them only here
//           (FAR.Debug uploadcheck reads the skipped ones back and compares: none differed).  A
//             buffer made where one FAR knew was (FAR sees each CreateBuffer) starts over, and so
//               does everything when the setting comes back on.
//
//   Only the game's own upload is skipped: the item's function, the renderer's function and the
//     buffer must be the ones found here; anything else goes as it is, and empty uploads or ones
//       over 64 KB also make FAR forget the buffer's bytes.
//
//   Most of an upload's time is memory the render thread waits for: the game's data (the update
//     wrote it on another core), the buffer's holder, FAR's copy.  The flush takes the uploads from
//       a list, one after another, so FAR's function also asks the CPU in advance for what the next
//         two uploads need (the list's head, the flush's own global, gives them), and those waits
//           overlap the current upload's Map.  Only the flush's thread touches FAR's table (the game
//             runs one flush at a time); CreateBuffer, on any thread, leaves the buffer in a list
//               the flush reads.  A lock there cost more than the Maps it saved: each locked
//                 instruction waits for the memory reads before it.
//
//   Sewer, 3840x2160: the flush's calls 1.03 -> 0.64 ms a frame (frame probe), 231 -> ~255 FPS.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Uploads"
#endif

#include "patching.h"

#include <xmmintrin.h>

namespace
{
  // The flush (exe+24a0d3): takes the next item off the list (rbx = [head], [head] = [rbx+8],
  //   [rbx+8] = 0), skips it if its version [rbx+58h] is below 0, then its call (exe+24a12c):
  //     mov rax, [rbx] | add r8, [rbx+28h] | call [rax+8], with rcx the item, rdx the device's
  //       object, r8 the data ([rbx+28h] + [rbx+30h] * version), r9 its size [rbx+38h]; eax 0 if
  //         it failed
  constexpr const char* site_pattern =
    "48 8B 1D ?? ?? ?? ?? 48 85 DB 74 ?? 48 8B 0D ?? ?? ?? ?? 48 8B 43 08 48 89 05 ?? ?? ?? ?? 48 8D 41 01 "
    "48 89 05 ?? ?? ?? ?? 8B 05 ?? ?? ?? ?? FF C8 89 05 ?? ?? ?? ?? 48 89 7B 08 48 63 43 58 85 C0 78 ?? "
    "4C 8B 43 30 48 8B CB 4C 8B 4B 38 48 8B 15 ?? ?? ?? ?? 4C 0F AF C0 48 8B 03 4C 03 43 28 FF 50 08 85 C0";
  constexpr ptrdiff_t   site_offset        = 0x59;
  constexpr uint8_t     site_original [10] = { 0x48, 0x8B, 0x03, 0x4C, 0x03, 0x43, 0x28, 0xFF, 0x50, 0x08 };

  // The item's fields the flush reads (in its pattern)
  constexpr ptrdiff_t   item_next    = 0x08;
  constexpr ptrdiff_t   item_base    = 0x28;
  constexpr ptrdiff_t   item_stride  = 0x30;
  constexpr ptrdiff_t   item_size    = 0x38;
  constexpr ptrdiff_t   item_version = 0x58;

  // The item's upload (exe+251cd0): the renderer ([device+20h]) does it, its function at slot 0E8h
  constexpr const char* item_pattern =
    "4C 8B D1 48 8B 4A ?? 48 85 C9 75 03 33 C0 C3 48 8B 01 49 8B D2 48 FF A0 ?? ?? 00 00";

  // The renderer's (exe+256500): Map ([renderer+8], [[item+60h]], 0, WRITE_DISCARD, 0), the copy,
  //   Unmap.  The item's buffer is at 68h in the Compat executables
  constexpr const char* map_pattern =
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 40 48 8B 5A ?? 49 8B F1 49 8B E8 48 8B F9 "
    "48 85 DB 74 ?? 48 8B 49 08 48 8D 54 24 30 48 89 54 24 28 41 B9 04 00 00 00 48 8B 13 45 33 C0 "
    "C7 44 24 20 00 00 00 00 48 8B 01 FF 50 70 85 C0 78 ?? 48 8B 4C 24 30 4C 8B C6 48 8B D5 E8 ?? ?? ?? ?? "
    "48 8B 4F 08 45 33 C0 48 8B 13 48 8B 01 FF 50 78 B8 01 00 00 00";

  using upload_pfn = uintptr_t (*)(uint8_t* item, uint8_t* device, const uint8_t* data, uint64_t size);

  struct game_s
  {
    uint8_t* site            = nullptr;
    uint8_t  patch [10]      = { };     // what FAR wrote there
    uint8_t* const* head     = nullptr; // the list's first item (the flush's global)
    uint8_t* item_upload     = nullptr; // the items' function
    uint8_t* map_upload      = nullptr; // the renderer's
    uint32_t device_renderer = 0x20;    // the renderer in the device's object
    uint32_t renderer_slot   = 0xE8;    // its upload in its functions
    uint32_t item_buffer     = 0x60;    // the buffer's holder in the item
  } game;

  bool installed = false;

  // The last bytes sent to each buffer: an open table keyed by the buffer, the bytes in chunks.
  //   Only the flush's thread uses it
  constexpr uint32_t table_bits  = 15;
  constexpr uint32_t table_slots = 1U << table_bits;
  constexpr uint32_t table_limit = table_slots / 2;    // more buffers: start over
  constexpr uint64_t max_size    = 64 * 1024;          // bigger uploads go as they are
  constexpr size_t   chunk_bytes = 4 * 1024 * 1024;
  constexpr size_t   max_chunks  = 16;                 // more bytes: start over

  struct shadow_s
  {
    const void* buffer;   // the ID3D11Buffer
    uint8_t*    bytes;    // the last bytes sent to it
    uint32_t    size;     // their size, 0 if not known
    uint32_t    capacity;
  };

  struct cache_s
  {
    std::unique_ptr <shadow_s []>              slots;
    uint32_t                                   used       = 0;
    std::vector <std::unique_ptr <uint8_t []>> chunks;     // kept when FAR starts over
    size_t                                     chunk      = 0; // the one in use (none yet if chunks is empty)
    size_t                                     chunk_used = chunk_bytes;
    bool                                       full       = false; // start over at the next upload
    std::atomic <bool>                         stale { true };     // the setting was off: start over

    std::atomic <uint64_t>                     uploads    { 0 };   // through FAR's function
    std::atomic <uint64_t>                     skipped    { 0 };
    std::atomic <uint64_t>                     other      { 0 };   // to another function than the game's
  } cache;

  // Buffers made since the flush last looked (CreateBuffer, any thread)
  struct created_s
  {
    std::mutex                 lock;
    std::vector <const void *> buffers;
    bool                       overflow = false; // too many: start over
    std::atomic <bool>         any      { false };
  } created;

  // Counts on the flush's thread (read at the end of a check)
  void
  Bump (std::atomic <uint64_t>& n)
  {
    n.store (n.load (std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  }

  void
  Reset (void)
  {
    if (cache.slots == nullptr)
      cache.slots = std::make_unique <shadow_s []> (table_slots);

    std::fill_n (cache.slots.get (), table_slots, shadow_s { });

    cache.used       = 0;
    cache.chunk      = 0;
    cache.chunk_used = cache.chunks.empty () ? chunk_bytes : 0;
    cache.full       = false;
  }

  uint32_t
  SlotOf (const void* buffer)
  {
    return static_cast <uint32_t> (
      ((reinterpret_cast <uintptr_t> (buffer) >> 4) * 0x9E3779B97F4A7C15ULL) >> (64 - table_bits) );
  }

  // The buffer's entry; with insert, a new one if it has none (nullptr if the table is full)
  shadow_s*
  Find (const void* buffer, bool insert)
  {
    for ( uint32_t i = SlotOf (buffer) ;; i = (i + 1) & (table_slots - 1) )
    {
      shadow_s& s = cache.slots [i];

      if (s.buffer == buffer)
        return &s;

      if (s.buffer == nullptr)
      {
        if (! insert)
          return nullptr;

        if (cache.used >= table_limit)
        {
          cache.full = true;
          return nullptr;
        }

        s.buffer    = buffer;
        cache.used += 1;

        return &s;
      }
    }
  }

  // Room for the buffer's bytes (16-byte aligned); nullptr once FAR keeps too many
  uint8_t*
  Alloc (uint32_t capacity)
  {
    if (cache.chunk_used + capacity > chunk_bytes)
    {
      const size_t next = cache.chunks.empty () ? 0 : cache.chunk + 1;

      if (next >= max_chunks)
      {
        cache.full = true;
        return nullptr;
      }

      if (next == cache.chunks.size ())
        cache.chunks.push_back (std::make_unique_for_overwrite <uint8_t []> (chunk_bytes));

      cache.chunk      = next;
      cache.chunk_used = 0;
    }

    uint8_t* p = cache.chunks [cache.chunk].get () + cache.chunk_used;

    cache.chunk_used += (capacity + 15) & ~15U;

    return p;
  }

  void
  Store (shadow_s& s, const uint8_t* data, uint32_t size)
  {
    if (s.capacity < size)
    {
      const uint32_t capacity = (size + 63) & ~63U;

      s.bytes    = Alloc (capacity);
      s.capacity = s.bytes != nullptr ? capacity : 0;
    }

    if (s.bytes == nullptr)
    {
      s.size = 0;
      return;
    }

    memcpy (s.bytes, data, size);
    s.size = size;
  }

  //
  // FAR.Debug uploadcheck: each skipped upload's buffer is copied to a staging buffer right there
  //   (the GPU copies what the buffer holds at that point), with the bytes the game sent; at the
  //     end of the frame FAR reads the copies back and compares
  //
  constexpr uint32_t check_bytes = 8 * 1024 * 1024;

  struct check_s
  {
    struct record_s
    {
      ID3D11Resource* buffer;
      uint32_t        offset;
      uint32_t        size;
    };

    std::mutex                          lock;
    std::atomic <int>                   frames_left { 0 };
    int                                 frames      = 0;
    ID3D11DeviceContext*                ctx         = nullptr;
    SK_ComPtr <ID3D11Buffer>            staging;
    std::vector <uint8_t>               expected;
    std::vector <record_s>              records;
    uint32_t                            used        = 0;

    uint64_t                            checked     = 0;
    uint64_t                            mismatched  = 0;
    uint64_t                            unchecked   = 0;
    uint64_t                            uploads0    = 0;
    uint64_t                            skipped0    = 0;
    uint64_t                            other0      = 0;
    std::string                         firsts;
  } check;

  void
  CheckSkip (ID3D11DeviceContext* ctx, ID3D11Resource* buffer, const uint8_t* data, uint32_t size)
  {
    std::scoped_lock lock (check.lock);

    if (check.frames_left.load () <= 0)
      return;

    D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    buffer->GetType (&dim);

    if (check.ctx == nullptr)
      check.ctx = ctx;

    const uint32_t offset = (check.used + 15) & ~15U;

    if (ctx != check.ctx || dim != D3D11_RESOURCE_DIMENSION_BUFFER || offset + size > check_bytes)
    {
      check.unchecked += 1;
      return;
    }

    if (check.staging.p == nullptr)
    {
      SK_ComPtr <ID3D11Device> pDev;
      ctx->GetDevice (&pDev.p);

      D3D11_BUFFER_DESC desc = { };

      desc.ByteWidth      = check_bytes;
      desc.Usage          = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

      if (pDev.p == nullptr || FAILED (pDev->CreateBuffer (&desc, nullptr, &check.staging.p)))
      {
        check.unchecked += 1;
        return;
      }

      check.expected.resize (check_bytes);
    }

    const D3D11_BOX box = { 0, 0, 0, size, 1, 1 };

    ctx->CopySubresourceRegion (check.staging.p, 0, offset, 0, 0, buffer, 0, &box);

    memcpy (check.expected.data () + offset, data, size);

    buffer->AddRef ();

    check.records.push_back ({ buffer, offset, size });
    check.used = offset + size;
  }

  // At the end of a frame
  void
  CheckFrame (void)
  {
    std::scoped_lock lock (check.lock);

    if (! check.records.empty ())
    {
      D3D11_MAPPED_SUBRESOURCE mapped = { };

      if (check.ctx != nullptr && SUCCEEDED (check.ctx->Map (check.staging.p, 0, D3D11_MAP_READ, 0, &mapped)))
      {
        const auto* got = static_cast <const uint8_t *> (mapped.pData);

        for ( const auto& r : check.records )
        {
          check.checked += 1;

          const uint8_t* want = check.expected.data () + r.offset;

          if (memcmp (got + r.offset, want, r.size) != 0)
          {
            check.mismatched += 1;

            if (check.mismatched <= 8)
            {
              uint32_t first = 0;

              while (first < r.size && got [r.offset + first] == want [first])
                ++first;

              check.firsts += std::format ( "  buffer {}: {} bytes, the first difference at byte {}\n",
                                              static_cast <const void *> (r.buffer), r.size, first );
            }
          }
        }

        check.ctx->Unmap (check.staging.p, 0);
      }

      else
        check.unchecked += check.records.size ();

      for ( const auto& r : check.records )
        r.buffer->Release ();

      check.records.clear ();
      check.used = 0;
    }

    if (check.frames_left.fetch_sub (1) != 1)
      return;

    const uint64_t uploads = cache.uploads.load () - check.uploads0;
    const uint64_t skipped = cache.skipped.load () - check.skipped0;
    const uint64_t other   = cache.other.load   () - check.other0;

    const std::string text =
      std::format ( "upload check, {} frames: {} uploads, {} skipped, {} to another function than the game's; "
                    "{} of the skipped read back, {} not as the game sent them, {} not checked\n{}",
                      check.frames, uploads, skipped, other, check.checked, check.mismatched, check.unchecked,
                        check.firsts );

    SK_LOGi0 (L"%hs", text.c_str ());

    check.staging.Release ();
    check.expected.clear ();
    check.expected.shrink_to_fit ();
    check.ctx = nullptr;
  }

  // The buffers made since the last look lose what FAR kept for them
  void
  TakeCreated (void)
  {
    std::scoped_lock lock (created.lock);

    if (created.overflow)
      cache.full = true;

    else
    {
      for ( const void* buffer : created.buffers )
      {
        if (shadow_s* s = Find (buffer, false); s != nullptr)
          s->size = 0;
      }
    }

    created.buffers.clear ();
    created.overflow = false;
    created.any.store (false, std::memory_order_relaxed);
  }

  bool
  IsGameItem (const uint8_t* item)
  {
    return (*reinterpret_cast <uint8_t * const * const *> (item)) [1] == game.item_upload;
  }

  void
  PrefetchBytes (const void* p, uint64_t size)
  {
    size = std::min <uint64_t> (size, 2048);

    for ( uint64_t offset = 0 ; offset < size ; offset += 64 )
      _mm_prefetch (static_cast <const char *> (p) + offset, _MM_HINT_T0);
  }

  // What the next uploads will need, asked for now so the waits overlap this one's: for the next
  //   item (its fields and holder were asked for before) FAR's copy of its buffer; for the one
  //     after, its data and holder; for the third, its fields
  void
  Prefetch (void)
  {
    const uint8_t* next = *game.head;

    if (next == nullptr)
      return;

    if (IsGameItem (next))
    {
      if (const uint8_t* holder = *reinterpret_cast <uint8_t * const *> (next + game.item_buffer); holder != nullptr)
      {
        if (const void* buffer = *reinterpret_cast <void * const *> (holder); buffer != nullptr)
        {
          if (const shadow_s* s = Find (buffer, false); s != nullptr && s->size != 0)
            PrefetchBytes (s->bytes, s->size);
        }
      }
    }

    const uint8_t* after = *reinterpret_cast <uint8_t * const *> (next + item_next);

    if (after == nullptr)
      return;

    if (IsGameItem (after))
    {
      _mm_prefetch (*reinterpret_cast <const char * const *> (after + game.item_buffer), _MM_HINT_T0);

      const int32_t version = *reinterpret_cast <const int32_t *> (after + item_version);

      if (version >= 0)
      {
        const uint8_t* data = *reinterpret_cast <uint8_t * const *> (after + item_base) +
                              *reinterpret_cast <const int64_t *>   (after + item_stride) * version;

        PrefetchBytes (data, *reinterpret_cast <const uint64_t *> (after + item_size));
      }
    }

    if (const uint8_t* third = *reinterpret_cast <uint8_t * const *> (after + item_next); third != nullptr)
    {
      _mm_prefetch (reinterpret_cast <const char *> (third),                    _MM_HINT_T0);
      _mm_prefetch (reinterpret_cast <const char *> (third) + 64,               _MM_HINT_T0);
      _mm_prefetch (reinterpret_cast <const char *> (third) + game.item_buffer, _MM_HINT_T0);
    }
  }

  // The flush's call for one upload; skipped tells the frame probe
  uintptr_t
  Upload (uint8_t* item, uint8_t* device, const uint8_t* data, uint64_t size, bool* skipped)
  {
    *skipped = false;

    const upload_pfn fn = (*reinterpret_cast <upload_pfn **> (item)) [1];

    if (! __FAR_SkipRepeatUploads)
    {
      cache.stale.store (true, std::memory_order_relaxed); // the buffers get bytes FAR does not see
      return fn (item, device, data, size);
    }

    if (cache.stale.load (std::memory_order_relaxed) || cache.full || cache.slots == nullptr)
    {
      Reset ();
      cache.stale.store (false, std::memory_order_relaxed);
    }

    if (created.any.load (std::memory_order_acquire))
      TakeCreated ();

    Prefetch ();

    // The game's upload: the buffer it maps
    ID3D11Resource*      buffer = nullptr;
    ID3D11DeviceContext* ctx    = nullptr;
    bool                 known  = false;

    if (reinterpret_cast <uint8_t *> (fn) == game.item_upload && device != nullptr)
    {
      uint8_t* renderer = *reinterpret_cast <uint8_t **> (device + game.device_renderer);

      if ( renderer != nullptr &&
           (*reinterpret_cast <uint8_t ***> (renderer)) [game.renderer_slot / 8] == game.map_upload )
      {
        const uint8_t* holder = *reinterpret_cast <uint8_t **> (item + game.item_buffer);

        known = true;

        if (holder != nullptr)
        {
          buffer = *reinterpret_cast <ID3D11Resource * const *> (holder);
          ctx    = *reinterpret_cast <ID3D11DeviceContext **>   (renderer + 8);
        }
      }
    }

    Bump (known ? cache.uploads : cache.other);

    // Empty or big: sent as it is, and what FAR kept for the buffer is no longer what it holds
    if (data == nullptr || size == 0 || size > max_size)
    {
      if (buffer != nullptr)
      {
        if (shadow_s* s = Find (buffer, false); s != nullptr)
          s->size = 0;
      }

      return fn (item, device, data, size);
    }

    const auto size32 = static_cast <uint32_t> (size);

    shadow_s* s = buffer != nullptr ? Find (buffer, true) : nullptr;

    if (s != nullptr && s->size == size32 && memcmp (s->bytes, data, size32) == 0)
    {
      Bump (cache.skipped);

      if (check.frames_left.load (std::memory_order_relaxed) > 0 && ctx != nullptr)
        CheckSkip (ctx, buffer, data, size32);

      *skipped = true;

      return 1;
    }

    const uintptr_t result = fn (item, device, data, size);

    // The game's function does not touch FAR's table: s is still the buffer's
    if (s != nullptr)
    {
      if (static_cast <uint32_t> (result) != 0)
        Store (*s, data, size32);
      else
        s->size = 0;
    }

    return result;
  }

  // The flush's call goes here
  uintptr_t
  UploadCall (uint8_t* item, uint8_t* device, const uint8_t* data, uint64_t size)
  {
    bool skipped;
    return Upload (item, device, data, size, &skipped);
  }
}

bool
SK_FAR_RepeatUploads_Installed (void)
{
  return installed;
}

// The flush's call FAR took (the frame probe times it), and whether its bytes are still FAR's
uint8_t*
SK_FAR_RepeatUploads_Site (void)
{
  return installed ? game.site : nullptr;
}

bool
SK_FAR_RepeatUploads_SiteIntact (void)
{
  return installed && memcmp (game.site, game.patch, sizeof (game.patch)) == 0;
}

uintptr_t
SK_FAR_RepeatUploads_Upload (uint8_t* item, void* device, const uint8_t* data, uint64_t size, bool* skipped)
{
  return Upload (item, static_cast <uint8_t *> (device), data, size, skipped);
}

// SK_FAR_CreateBuffer: a new buffer may sit where one FAR keeps the bytes of was
void
SK_FAR_RepeatUploads_BufferCreated (const void* buffer)
{
  if ((! installed) || buffer == nullptr)
    return;

  std::scoped_lock lock (created.lock);

  if (created.buffers.size () < 65536)
    created.buffers.push_back (buffer);
  else
    created.overflow = true;

  created.any.store (true, std::memory_order_release);
}

void
SK_FAR_RepeatUploads_EndFrame (void)
{
  if (check.frames_left.load (std::memory_order_relaxed) > 0)
    CheckFrame ();
}

// FAR.Debug uploadcheck [<frames>]
std::string
SK_FAR_CheckRepeatUploads (int frames)
{
  if (! installed)
    return "the upload skip is not in this game version (or its code was not found)";

  if (! __FAR_SkipRepeatUploads)
    return "Skip Repeated Uploads is off";

  std::scoped_lock lock (check.lock);

  if (check.frames_left.load () > 0)
    return "an upload check is running";

  frames = std::clamp (frames, 1, 600);

  check.uploads0 = cache.uploads.load ();
  check.skipped0 = cache.skipped.load ();
  check.other0   = cache.other.load   ();

  check.frames     = frames;
  check.checked    = 0;
  check.mismatched = 0;
  check.unchecked  = 0;
  check.firsts.clear ();

  check.frames_left.store (frames);

  return std::format ("checking the skipped uploads of the next {} frames (the log has the result)", frames);
}

void
SK_FAR_RepeatUploads_Shutdown (void)
{
  std::scoped_lock lock (check.lock);

  for ( const auto& r : check.records )
    r.buffer->Release ();

  check.records.clear ();
  check.frames_left.store (0);
}

// 2021+ code: the flush's call to the item's upload, mov rax, [rbx] | add r8, [rbx+28h] |
//   call [rax+8], becomes add r8, [rbx+28h] | nop | call (a jump to UploadCall): the call ends
//     where the game's did, so a thread inside UploadCall when the game's bytes go back returns
//       to the game's next instruction.  The three patterns are found once in every 2021+
//         executable (Steam 2021 and 2026, its hotfix, the Microsoft Store's, the Compat ones)
void
SK_FAR_InstallRepeatUploads (void)
{
  if (installed)
    return;

  patch_site_s site { "Repeat uploads (flush)", site_pattern, site_offset };
  patch_site_s item { "Repeat uploads (item)",  item_pattern, 0 };
  patch_site_s map  { "Repeat uploads (map)",   map_pattern,  0 };

  if ((! FindSite (site)) || (! FindSite (item)) || (! FindSite (map)))
    return;

  if (memcmp (site.addr, site_original, sizeof (site_original)) != 0)
  {
    SK_LOGi0 (L"The flush's upload call is not the game's");
    return;
  }

  // mov rbx, [head] at the pattern's start
  const uint8_t* pop = site.addr - site_offset;

  game.head            = reinterpret_cast <uint8_t * const *> (pop + 7 + *reinterpret_cast <const int32_t *> (pop + 3));
  game.item_upload     = item.addr;
  game.map_upload      = map.addr;
  game.device_renderer = item.addr [6];
  game.renderer_slot   = *reinterpret_cast <const uint32_t *> (item.addr + 24);
  game.item_buffer     = map.addr [23];

  if (game.renderer_slot % 8 != 0 || game.renderer_slot > 0x400)
  {
    SK_LOGi0 (L"The renderer's upload slot (%x) makes no sense", game.renderer_slot);
    return;
  }

  uint8_t* thunk = AllocNear (reinterpret_cast <uintptr_t> (site.addr), 4096);

  if (thunk == nullptr)
  {
    SK_LOGi0 (L"No memory near the flush's upload call");
    return;
  }

  // jmp qword [rip+0] | dq UploadCall
  const void* target = reinterpret_cast <const void *> (&UploadCall);

  const uint8_t jump [6] = { 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 };

  memcpy (thunk,     jump,    sizeof (jump));
  memcpy (thunk + 6, &target, sizeof (target));

  FlushInstructionCache (GetCurrentProcess (), thunk, 14);

  // add r8, [rbx+28h] | nop | call thunk
  const int64_t rel = thunk - (site.addr + 10);

  if (rel < INT32_MIN || rel > INT32_MAX)
    return;

  const auto rel32 = static_cast <int32_t> (rel);

  uint8_t code [10] = { 0x4C, 0x03, 0x43, 0x28, 0x90, 0xE8, 0x00, 0x00, 0x00, 0x00 };

  memcpy (&code [6], &rel32, 4);

  game.site = site.addr;
  memcpy (game.patch, code, sizeof (code));

  WriteCode (site.addr, code, sizeof (code));

  installed = true;

  SK_LOGi0 ( L"Buffer uploads (Map) go through FAR: renderer at +%x, its upload at slot %x, the item's buffer at +%x (%ws)",
               game.device_renderer, game.renderer_slot, game.item_buffer,
                 __FAR_SkipRepeatUploads ? L"repeats skipped" : L"all sent" );
}
