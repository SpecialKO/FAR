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
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
//

//
// The UI's movements, frame by frame: a debugging aid
//
//   Every part of the game's UI has a layer that draws something (an image, a frame, a text), and is
//     told where, how large and how opaque (subtitles.cpp says more).  While this is on, FAR notes
//       that for every part on the screen, each frame it is not what it was the frame before.  The same
//         button presses at 60 and at 120 FPS should move, fade and resize every part the same way,
//           against time.
//
//   FAR.Debug uitrace start | mark <text> | stop [<tag>]: logs\far_uitrace_<tag>.bin
//
//   2021+ code only.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR UI Trace"
#endif

#include "patching.h"

#include <atomic>
#include <format>
#include <limits>
#include <mutex>
#include <unordered_map>

namespace
{
  using layer_draw_pfn = void (__fastcall *)(void* layer, const void* draw);

  constexpr size_t slot_draw = 4; // the layers' draw, in their vtable (rdx: how, subtitles.cpp's draw_s)

  struct layer_class_s
  {
    const char*    name;
    layer_draw_pfn detour;
    layer_draw_pfn original = nullptr;
    void**         vtable   = nullptr;
  };

  constexpr int values = 18;

  struct trace_record_s
  {
    uint32_t key   = 0,
             frame = 0;
    float    v [values] = { }; // the first is NaN: gone from the screen
  };

  struct trace_key_s
  {
    void*       object  = nullptr;
    void*       layer   = nullptr;
    int         kind    = 0;
    int         ordinal = 0; // among its object's parts, as they first drew
    std::string name;
    uint32_t    frame   = 0; // drawn last
    float       v [values] = { };
  };

  struct
  {
    std::atomic <bool>                       on = false;
    std::mutex                               lock;
    uint32_t                                 frame = 0;
    int64_t                                  start = 0;
    std::vector <double>                     times;  // of each frame's end
    std::vector <trace_key_s>                keys;
    std::unordered_map <uint64_t, uint32_t>  by_layer;
    std::unordered_map <void *, int>         parts;  // of each object, so far
    std::vector <trace_record_s>             records;
    std::vector <std::pair <double, std::string>> marks;
  } trace;

  constexpr size_t max_records = 3'000'000;

  double
  TraceNow (void)
  {
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter   (&now);
    QueryPerformanceFrequency (&freq);

    return static_cast <double> (now.QuadPart - trace.start) / static_cast <double> (freq.QuadPart);
  }

  uintptr_t
  ImageBase (void)
  {
    return reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr));
  }

  size_t
  ImageSize (void)
  {
    return reinterpret_cast <const IMAGE_NT_HEADERS *> (
      ImageBase () + reinterpret_cast <const IMAGE_DOS_HEADER *> (ImageBase ())->e_lfanew)->OptionalHeader.SizeOfImage;
  }

  std::string
  ObjectClass (void** object)
  {
    if (object == nullptr)
      return "(no object)";

    auto inside = [](const void* p, size_t len)
    {
      const auto a = reinterpret_cast <uintptr_t> (p);
      return a >= ImageBase () && a + len <= ImageBase () + ImageSize ();
    };

    void** const vtable = static_cast <void **> (*object);

    if (! inside (vtable - 1, 16) || ! inside (vtable [-1], 24))
      return "?";

    const auto  col  = reinterpret_cast <const uint32_t *> (vtable [-1]);
    const char* name = reinterpret_cast <const char *> (ImageBase ()) + col [3] + 16;

    if (! inside (name, 128) || strncmp (name, ".?A", 3) != 0)
      return "?";

    std::string text (name + 4, strnlen (name + 4, 120));

    if (text.ends_with ("@@"))
      text.resize (text.size () - 2);

    return text;
  }

  void
  TraceDraw (int kind, void* layer, const void* how)
  {
    void** const object = SK_FAR_Subtitles_DrawingObject ();
    const auto   at     = static_cast <const uint8_t *> (how);
    const auto   part   = static_cast <const uint8_t *> (layer);
    const auto   m      = reinterpret_cast <const float *> (at + 0x20);
    const auto   color  = reinterpret_cast <const float *> (at + 0x60);

    float v [values] = { m [12], m [13], m [0], m [1], m [4], m [5], color [0], color [1], color [2], color [3], color [7] };

    auto f = [&](size_t offset) { return *reinterpret_cast <const float   *> (part + offset); };
    auto i = [&](size_t offset) { return static_cast <float> (*reinterpret_cast <const int32_t *> (part + offset)); };

    if (kind == 0 || kind == 1) // an image, a frame: size, place in the texture
    {
      for (int n = 0; n < 6; ++n)
        v [11 + n] = f (0x10 + n * 4);
    }

    else if (kind == 2) // a message: size, letters shown
    {
      v [11] = f (0x5C); v [12] = f (0x60); v [13] = i (0x190);
    }

    for (auto& it : v)
      if (! std::isfinite (it)) it = -1.0e30f;

    std::scoped_lock <std::mutex> guard (trace.lock);

    if (! trace.on)
      return;

    const uint64_t id = reinterpret_cast <uint64_t> (layer) * 31 + reinterpret_cast <uint64_t> (object);

    auto [it, added] = trace.by_layer.try_emplace (id, static_cast <uint32_t> (trace.keys.size ()));

    // Memory used again for another object
    if (! added && trace.keys [it->second].frame + 1 < trace.frame)
    {
      auto name = ObjectClass (object);

      if (name != trace.keys [it->second].name || kind != trace.keys [it->second].kind)
      {
        it->second = static_cast <uint32_t> (trace.keys.size ());
        added      = true;
      }
    }

    if (added)
    {
      trace_key_s key;

      key.object  = object;
      key.layer   = layer;
      key.kind    = kind;
      key.ordinal = trace.parts [object]++;
      key.name    = ObjectClass (object);
      key.v [0]   = std::numeric_limits <float>::quiet_NaN ();

      trace.keys.push_back (std::move (key));
    }

    auto& key = trace.keys [it->second];

    if (memcmp (key.v, v, sizeof (v)) != 0 && trace.records.size () < max_records)
    {
      trace_record_s record;

      record.key   = it->second;
      record.frame = trace.frame;
      memcpy (record.v, v, sizeof (v));

      trace.records.push_back (record);
      memcpy (key.v, v, sizeof (v));
    }

    key.frame = trace.frame;
  }

  template <int kind> void __fastcall LayerDetour (void* layer, const void* draw);

  layer_class_s classes [] = {
    { "cUILayerImage",   LayerDetour <0> },
    { "cUILayer9Grid",   LayerDetour <1> },
    { "cUILayerMessage", LayerDetour <2> },
    { "cUILayerText",    LayerDetour <3> },
    { "cUILayerString",  LayerDetour <4> },
    { "cUILayerMask",    LayerDetour <5> }
  };

  template <int kind> void __fastcall
  LayerDetour (void* layer, const void* draw)
  {
    TraceDraw (kind, layer, draw);
    classes [kind].original (layer, draw);
  }

  // A class's vtable, from its name: type descriptor <- complete object locator <- the pointer in front of it
  void**
  FindVtable (const char* name)
  {
    const auto        base = reinterpret_cast <const uint8_t *> (ImageBase ());
    const std::string text = std::string (".?AV") + name + "@@";
    const auto        nt   = reinterpret_cast <const IMAGE_NT_HEADERS *> (base + reinterpret_cast <const IMAGE_DOS_HEADER *> (base)->e_lfanew);

    auto scan = [&](auto&& fn)
    {
      const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION (nt);

      for (int s = 0; s < nt->FileHeader.NumberOfSections; ++s, ++section)
      {
        // Read-only and initialized data
        if ((section->Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA) == 0 || (section->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0)
          continue;

        const uint8_t* p   = base + section->VirtualAddress;
        const uint8_t* end = p + std::min (section->Misc.VirtualSize, section->SizeOfRawData) - 128;

        for (; p < end; p += 8)
          if (const void* hit = fn (p); hit != nullptr) return hit;
      }

      return static_cast <const void *> (nullptr);
    };

    const auto type = static_cast <const uint8_t *> (scan ([&](const uint8_t* p) -> const void*
      { return memcmp (p + 16, text.c_str (), text.size () + 1) == 0 ? p : nullptr; }));

    if (type == nullptr)
      return nullptr;

    const auto rva     = static_cast <uint32_t> (type - base);
    const void* vtable = scan ([&](const uint8_t* p) -> const void*
    {
      const auto locator = *reinterpret_cast <const uint8_t * const *> (p);

      if (locator < base || locator + 24 > base + ImageSize ())
        return nullptr;

      const auto col = reinterpret_cast <const uint32_t *> (locator);

      return (reinterpret_cast <uintptr_t> (locator) & 3) == 0 && col [0] == 1 && col [1] == 0 && col [3] == rva ? p + 8 : nullptr;
    });

    return static_cast <void **> (const_cast <void *> (vtable));
  }

  void
  SetSlot (void** vtable, void* target)
  {
    DWORD old = 0;

    if (VirtualProtect (&vtable [slot_draw], 8, PAGE_READWRITE, &old))
    {
      InterlockedExchangePointer (&vtable [slot_draw], target);
      VirtualProtect (&vtable [slot_draw], 8, old, &old);
    }
  }

  // The game's own draws again; a draw in one of FAR's may still be running
  void
  TraceUnhook (void)
  {
    for (auto& it : classes)
      if (it.vtable != nullptr && it.original != nullptr && it.vtable [slot_draw] == reinterpret_cast <void *> (it.detour))
        SetSlot (it.vtable, reinterpret_cast <void *> (it.original));
  }
}

// Once a frame (game.cpp)
void
SK_FAR_UITrace_EndFrame (void)
{
  if (! trace.on)
    return;

  std::scoped_lock <std::mutex> guard (trace.lock);

  trace.times.push_back (TraceNow ());

  for (uint32_t i = 0; i < trace.keys.size (); ++i)
  {
    auto& key = trace.keys [i];

    // The parts not drawn in this frame
    if (key.frame != trace.frame && ! std::isnan (key.v [0]))
    {
      trace_record_s record;

      record.key   = i;
      record.frame = trace.frame;
      record.v [0] = std::numeric_limits <float>::quiet_NaN ();

      if (trace.records.size () < max_records)
        trace.records.push_back (record);

      key.v [0] = record.v [0];
    }
  }

  trace.frame++;
}

// FAR.Debug uitrace start | mark <text> | stop [<tag>]
std::string
SK_FAR_UITrace_Command (const std::string& what, const std::string& arg)
{
  if (what == "start")
  {
    if (game_state.is2017 ())
      return "uitrace: not in this build";

    for (auto& it : classes)
    {
      if (it.vtable == nullptr)
        it.vtable = FindVtable (it.name);

      if (it.vtable == nullptr)
        return std::format ("uitrace: {} was not found", it.name);
    }

    {
      std::scoped_lock <std::mutex> guard (trace.lock);

      LARGE_INTEGER now;
      QueryPerformanceCounter (&now);

      trace.start = now.QuadPart;
      trace.frame = 0;
      trace.times.clear (); trace.keys.clear (); trace.by_layer.clear (); trace.parts.clear (); trace.records.clear (); trace.marks.clear ();
      trace.records.reserve (200'000);
      trace.on    = true;
    }

    for (auto& it : classes)
      if (it.vtable [slot_draw] != reinterpret_cast <void *> (it.detour))
      {
        it.original = reinterpret_cast <layer_draw_pfn> (it.vtable [slot_draw]);
        SetSlot (it.vtable, reinterpret_cast <void *> (it.detour));
      }

    return "uitrace: noting the UI's movements until 'uitrace stop <tag>'";
  }

  if (what == "mark")
  {
    std::scoped_lock <std::mutex> guard (trace.lock);

    trace.marks.push_back ({ TraceNow (), arg });
    return "uitrace: marked";
  }

  if (what == "stop")
  {
    TraceUnhook ();

    std::scoped_lock <std::mutex> guard (trace.lock);

    if (! trace.on)
      return "uitrace: was not on";

    trace.on = false;

    const std::wstring path = std::wstring (SK_GetConfigPath ()) + LR"(logs\far_uitrace_)" + SK_UTF8ToWideChar (arg.empty () ? "x" : arg) + L".bin";

    FILE* out = _wfsopen (path.c_str (), L"wb", _SH_DENYWR);

    if (out == nullptr)
      return "uitrace: the file could not be written";

    // A text line for each count, key and mark, then the frames' times and the records as they are
    std::string text = std::format ("UITRACE 1 {} {} {} {} {} {}\n", trace.keys.size (), trace.marks.size (), trace.times.size (), trace.records.size (),
                                      values, static_cast <int> (std::lround (static_cast <float> (__target_fps))));

    for (const auto& key : trace.keys)
      text += std::format ("{}\t{}\t{}\t{:x}\t{:x}\n", key.name, classes [key.kind].name, key.ordinal,
                             reinterpret_cast <uintptr_t> (key.object), reinterpret_cast <uintptr_t> (key.layer));

    for (const auto& [time, mark] : trace.marks)
      text += std::format ("{:.6f}\t{}\n", time, mark);

    fwrite (text.data (), 1, text.size (), out);
    fwrite (trace.times.data (),   sizeof (double),         trace.times.size (),   out);
    fwrite (trace.records.data (), sizeof (trace_record_s), trace.records.size (), out);
    fclose (out);

    const auto line = std::format ("uitrace: {} frames, {} parts, {} changes{}", trace.times.size (), trace.keys.size (), trace.records.size (),
                                     trace.records.size () >= max_records ? " (full)" : "");

    trace.records.clear (); trace.records.shrink_to_fit ();

    return line;
  }

  return "FAR.Debug uitrace start|mark <text>|stop [<tag>]";
}

// FAR is unloading
void
SK_FAR_UITrace_Shutdown (void)
{
  if (trace.on)
  {
    TraceUnhook ();
    trace.on = false;
    Sleep (50);
  }
}
