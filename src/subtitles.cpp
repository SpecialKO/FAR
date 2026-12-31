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
// Subtitle Background: a see-through black box behind the game's subtitles
//
//   Each piece of the game's UI is an object (cUIWork) with a layout: a tree of parts, each with a
//     layer that draws something: an image, a text, another layout.  The objects draw themselves all
//       in the same way (UIAppWorkBase's method, exe+870ad0 in Steam's 2026 build).  There are two
//         kinds of text: cUILayerText (exe+1354f0), any string, set in lines by the game's font code
//           when it changes (cutscene subtitles), and cUILayerMessage (exe+133210), from the game's
//             message files, whose draw measures its lines first (menus, most of the HUD).  Both put
//               their letters in the UI's queue; what has the same priority there is drawn in the
//                 order it came in.
//
//   FAR notes which object draws, and when a subtitle's text is about to be, first puts a box of the
//     text's size in the queue: an image layer without a picture, in black, which the game's own code
//       draws (exe+1312b0) with the text's place, size, blending and opacity.  So the box fades with
//         its text, comes with any resolution and aspect ratio, and is in both of the game's images in
//           HDR (hdr_ui.cpp).
//
//   In HDR the UI is blended in linear light, in SDR in its sRGB values.  The same opacity darkens
//     less in linear light, so there it is raised, to look the same.
//
//   The subtitles without a panel of their own get it: a cutscene's, and those shown while playing.
//     The conversations' window (shops too) has a faint one already, so that one is a choice.
//
//   FAR.SubtitleBackground ([FAR.UI] SubtitleBackground): its opacity in percent, 0 = none.
//   FAR.SubtitleBackgroundDialogue ([FAR.UI] SubtitleBackgroundDialogue): the conversations too.
//
//   FAR.SubtitlesOnTime ([FAR.UI] SubtitlesOnTime): the game holds the subtitle of a spoken line back, outside
//     of the videos and the conversations' window: by a fifth of the line's length, 1 s at most (exe+8AD554
//       in Steam's 2026 build).  With this, the text comes two frames after the voice starts.  A wait of
//         nothing at all would be none to the game, and the text might not come, so a thousandth is left
//           of it: the instruction before has that number in a register.
//
//   FAR.Debug subtitles [watch|stop|all]: the texts the game draws, and the objects they belong to;
//     all: the box behind every text, until said again.
//
//   2021+ code only.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Subtitles"
#endif

#include "patching.h"

#include <atomic>
#include <format>
#include <map>
#include <mutex>

int  __FAR_SubtitleBackground         = 50;    // FAR.SubtitleBackground
bool __FAR_SubtitleBackgroundDialogue = false; // FAR.SubtitleBackgroundDialogue
bool __FAR_SubtitlesOnTime            = true;  // FAR.SubtitlesOnTime

namespace
{
  // UIAppWorkBase's draw (rcx: the object)
  constexpr const char* object_pattern =
    "40 53 48 83 EC 30 48 8B D9 E8 ?? ?? ?? ?? F7 43 58 00 00 00 01 0F 84";

  // cUILayerMessage's draw (rcx: the layer, rdx: how to draw it): measures the text, then draws its
  //   shadow (style at +ACh) and the text (+C8h)
  constexpr const char* message_pattern =
    "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 48 8B D9 48 83 C2 20 E8 ?? ?? ?? ?? 85 C0 74 58 F3 0F 10 43 58 "
    "4C 8D 83 AC 00 00 00 F3 0F 10 5B 54 48 8B D7 C7 44 24 28 03 00 00 00 48 8B CB F3 0F 11 44 24 20 E8 ?? "
    "?? ?? ?? 0F 57 DB C7 44 24 28 00 00 00 00 4C 8D 83 C8 00 00 00";

  constexpr ptrdiff_t message_measure = 0x15; // its call's rel32

  // cUILayerText's draw (the same): what its font layout holds
  constexpr const char* text_pattern =
    "48 89 5C 24 10 57 48 83 EC 20 48 83 79 28 00 48 8B FA 48 8B D9 0F 84 ?? ?? ?? ?? 48 83 79 08 00 0F 84 ?? "
    "?? ?? ?? 0F B6 42 10 88 41 50";

  // cUILayerImage's draw
  constexpr const char* image_pattern = "40 53 48 83 EC 40 0F 57 C0 48 8B DA 0F 2F 42 6C";

  // How a layer is drawn: the parts' draw (exe+12d960) fills it in
  struct alignas (16) draw_s
  {
    void*    vtable;
    uint8_t  pad0     [8];
    uint8_t  pass     [2];
    uint8_t  pad1     [2];
    uint32_t priority;
    uint8_t  pad2     [8];
    float    matrix   [4][4]; // for row vectors: the last row moves
    float    color    [2][4]; // both ends of a gradient, if the layer has one
    float    tint     [4];
    uint16_t blend    [4];
    uint32_t mask_mode;
    uint32_t pad3;
    void*    mask;
  };

  static_assert (offsetof (draw_s, priority) == 0x14 && offsetof (draw_s, matrix)    == 0x20 &&
                 offsetof (draw_s, color)    == 0x60 && offsetof (draw_s, blend)     == 0x90 &&
                 offsetof (draw_s, mask_mode) == 0x98 && offsetof (draw_s, mask)     == 0xA0);

  // cUILayerMessage, what FAR reads
  struct message_s
  {
    uint8_t  pad0    [0x28];
    int32_t  align_x;         // 28h: the text's left, middle or right is at the part's place
    int32_t  align_y;         // 2Ch
    void*    strings;         // 30h
    uint8_t  pad1    [0x24];
    float    width;           // 5Ch: the widest line, as of the last measure
    float    height;          // 60h: of all lines
    uint8_t  pad2    [0x40];
    float    line_height;     // A4h
    uint8_t  pad3    [0x20];
    uint8_t  style   [0x0C];  // C8h
    float    color   [4];     // D4h
    uint8_t  pad4    [0xAC];
    int32_t  shown;           // 190h: letters shown so far, -1: all
    uint8_t  pad5    [0x310];
    int32_t  lines;           // 4A4h
  };

  static_assert (offsetof (message_s, width)       == 0x5C && offsetof (message_s, height) == 0x60 &&
                 offsetof (message_s, line_height) == 0xA4 && offsetof (message_s, color)  == 0xD4 &&
                 offsetof (message_s, shown)      == 0x190 && offsetof (message_s, lines)  == 0x4A4);

  // cUILayerText's font layout (Font::cLayoutWorkImpl): its letters, set in lines
  struct font_layout_s
  {
    void*    vtable;
    uint16_t letters;       // 08h
    uint8_t  pad0 [0x1E];
    uint16_t lines;         // 28h
    uint8_t  pad1 [0x1E];
    int32_t  x, y;          // 48h: around the letters, as they are aligned
    uint32_t width, height; // 50h
  };

  static_assert (offsetof (font_layout_s, lines) == 0x28 && offsetof (font_layout_s, x)      == 0x48 &&
                 offsetof (font_layout_s, width) == 0x50 && offsetof (font_layout_s, height) == 0x54);

  struct text_s
  {
    uint8_t        pad0 [8];
    void*          font;   // 08h: none, no text
    uint8_t        pad1 [0x18];
    font_layout_s* layout; // 28h
  };

  static_assert (offsetof (text_s, layout) == 0x28);

  // What both come to: around the text's lines, in the part's own units
  struct extent_s
  {
    float   x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f, line = 0.0f;
    float   alpha = 0.0f; // of the text's own colour
    int32_t lines = 0;
  };

  // cUILayerImage: without a texture it draws the game's white one, at the size it is given
  struct image_s
  {
    void*   vtable     = nullptr; // not used by its draw
    void*   texture    = nullptr;
    float   width      = 0.0f;    // 10h
    float   height     = 0.0f;
    uint8_t pad [0x60] = { };     // from the top left, the whole texture, no repeats
  };

  static_assert (sizeof (image_s) == 0x78);

  using object_pfn  = void    (__fastcall *)(void** object);
  using message_pfn = void    (__fastcall *)(message_s* message, const draw_s* draw);
  using text_pfn    = void    (__fastcall *)(text_s* text, const draw_s* draw);
  using measure_pfn = int32_t (__fastcall *)(message_s* message, const float* matrix);
  using image_pfn   = void    (__fastcall *)(const image_s* image, const draw_s* draw);

  object_pfn  Object_Original  = nullptr;
  message_pfn Message_Original = nullptr;
  text_pfn    Text_Original    = nullptr;

  struct
  {
    bool        searched = false;
    bool        found    = false;
    bool        hooked   = false;
    uint8_t*    object   = nullptr;
    uint8_t*    message  = nullptr;
    uint8_t*    text     = nullptr;
    measure_pfn measure  = nullptr;
    image_pfn   image    = nullptr;
  } site;

  // Whose text it is
  enum class owner_e : uint8_t { other, subtitle, dialogue };

  constexpr struct { const char* name; owner_e kind; } owner_classes [] = {
    { "UISubtitleEvent",             owner_e::subtitle }, // a cutscene's
    { "UISubtitleEventPV",           owner_e::subtitle }, // a trailer's
    { "UICoreMenuItemSubtitles",     owner_e::subtitle }, // without a window, above the picture's lower edge
    { "UICoreMenuItemMessageWindow", owner_e::dialogue }  // a conversation's: who speaks, and the line
  };

  // The object that draws now, on this thread
  thread_local void** owner = nullptr;

  // The box's opacity as the game blends it (the render thread sets it), 0: none
  std::atomic <float> opacity  { 0.0f };
  std::atomic <bool>  dialogue { false }; // the conversations' texts too

  //
  // FAR.Debug subtitles watch
  //
  struct place_s // whose, what kind of layer, where on the UI's 1600x900
  {
    std::string name, kind;
    int32_t     x = 0, y = 0;

    auto operator<=> (const place_s&) const = default;
  };

  struct seen_s // the last text there that had letters
  {
    uint32_t draws = 0, priority = 0;
    float    scale = 0.0f, alpha = 0.0f;
    extent_s extent;
  };

  std::atomic <bool> watch { false };
  std::atomic <bool> all   { false }; // the box behind every text

  struct
  {
    std::mutex                 lock;
    std::map <place_s, seen_s> texts;
  } seen;

  bool
  InImage (const void* p, size_t len)
  {
    static const auto base = reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr));
    static const auto size = reinterpret_cast <const IMAGE_NT_HEADERS *> (
      base + reinterpret_cast <const IMAGE_DOS_HEADER *> (base)->e_lfanew)->OptionalHeader.SizeOfImage;

    const auto a = reinterpret_cast <uintptr_t> (p);

    return a >= base && a + len <= base + size;
  }

  // An object's class, from MSVC's RTTI: vtable [-1] is the complete object locator, whose type
  //   descriptor holds a name like ".?AVUISubtitleEvent@@"
  std::string_view
  ClassName (void** vtable)
  {
    if (! InImage (vtable - 1, 16) || ! InImage (vtable [-1], 24))
      return { };

    const auto  base = reinterpret_cast <const char *>     (GetModuleHandleW (nullptr));
    const auto  col  = reinterpret_cast <const uint32_t *> (vtable [-1]);
    const char* name = base + col [3] + 16;

    if (col [0] != 1 || ! InImage (name, 128) || strncmp (name, ".?AV", 4) != 0)
      return { };

    std::string_view view (name + 4, strnlen (name + 4, 120));

    if (view.ends_with ("@@"))
      view.remove_suffix (2);

    return view;
  }

  owner_e
  OwnerKind (void** object)
  {
    if (object == nullptr)
      return owner_e::other;

    // The classes looked at before, by vtable (no destructors: the game's threads outlive FAR's DLL)
    struct known_s { void** vtable; owner_e kind; };

    thread_local known_s  known [16] = { };
    thread_local uint32_t next       = 0;

    void** const vtable = static_cast <void **> (*object);

    for (const auto& it : known)
      if (it.vtable == vtable) return it.kind;

    const auto name = ClassName (vtable);
    auto       kind = owner_e::other;

    for (const auto& it : owner_classes)
      if (name == it.name) kind = it.kind;

    known [next++ % std::size (known)] = { vtable, kind };

    return kind;
  }

  // How far an edge of a text of this size is from its place: 0 at the part's, 1 centred, 2 before it
  float
  AlignOffset (int32_t align, float size)
  {
    return align == 1 ? size * -0.5f :
           align == 2 ? -size        : 0.0f;
  }

  // As of its last measure
  extent_s
  Extent (const message_s* message)
  {
    extent_s extent;

    // The letters can come one by one: the box is the whole text's as soon as any shows
    if (message->shown == 0)
      return extent;

    extent.width  = message->width;
    extent.height = message->height;
    extent.x      = AlignOffset (message->align_x, message->width);
    extent.y      = AlignOffset (message->align_y, message->height);
    extent.line   = message->line_height;
    extent.alpha  = message->color [3];
    extent.lines  = message->lines;

    return extent;
  }

  extent_s
  Extent (const text_s* text)
  {
    extent_s extent;

    if (text->font == nullptr || text->layout == nullptr || text->layout->letters == 0 || text->layout->lines == 0)
      return extent;

    extent.x      = static_cast <float> (text->layout->x);
    extent.y      = static_cast <float> (text->layout->y);
    extent.width  = static_cast <float> (text->layout->width);
    extent.height = static_cast <float> (text->layout->height);
    extent.lines  = text->layout->lines;
    extent.line   = extent.height / static_cast <float> (extent.lines);
    extent.alpha  = 1.0f;

    return extent;
  }

  void
  DrawBox (const extent_s& extent, const draw_s* draw, float alpha)
  {
    if (! (extent.width > 0.0f && extent.height > 0.0f))
      return;

    const float pad_x = extent.line * 0.45f,
                pad_y = extent.line * 0.15f;

    image_s box;

    box.width  = extent.width  + pad_x * 2.0f;
    box.height = extent.height + pad_y * 2.0f;

    const float x = extent.x - pad_x,
                y = extent.y - pad_y;

    draw_s how = *draw;

    for (int i = 0; i < 4; ++i)
      how.matrix [3][i] += x * how.matrix [0][i] + y * how.matrix [1][i];

    for (auto& color : how.color)
    {
      color [0] = color [1] = color [2] = 0.0f;
      color [3] = std::clamp (color [3] * extent.alpha, 0.0f, 1.0f) * alpha;
    }

    site.image (&box, &how);
  }

  void
  Note (const char* kind, const extent_s& extent, const draw_s* draw)
  {
    if (! (extent.width > 0.0f && extent.height > 0.0f))
      return;

    const place_s place { owner != nullptr ? std::string (ClassName (static_cast <void **> (*owner))) : "(no object)", kind,
                            static_cast <int32_t> (draw->matrix [3][0]), static_cast <int32_t> (draw->matrix [3][1]) };

    std::scoped_lock <std::mutex> guard (seen.lock);

    // Some texts move with the world (the markers): a few places of each are enough
    if (! seen.texts.contains (place) &&
          std::ranges::count_if (seen.texts, [&](const auto& it) { return it.first.name == place.name &&
                                                                          it.first.kind == place.kind; }) >= 6)
      return;

    auto& it = seen.texts [place];

    it.draws   += 1;
    it.priority = draw->priority;
    it.scale    = draw->matrix [0][0];
    it.alpha    = draw->color  [0][3] * extent.alpha;
    it.extent   = extent;
  }

  // The box's opacity for the text about to be drawn, 0: none
  float
  BoxOpacity (void)
  {
    const float alpha = opacity.load (std::memory_order_relaxed);

    if (! (alpha > 0.0f) || all.load (std::memory_order_relaxed))
      return alpha;

    switch (OwnerKind (owner))
    {
      case owner_e::subtitle: return alpha;
      case owner_e::dialogue: return dialogue.load (std::memory_order_relaxed) ? alpha : 0.0f;
      default:                return 0.0f;
    }
  }

  void __fastcall
  Object_Detour (void** object)
  {
    void** const outer = owner;

    owner = object;
    Object_Original (object);
    owner = outer;
  }

  void __fastcall
  Message_Detour (message_s* message, const draw_s* draw)
  {
    if (const float alpha = BoxOpacity (); alpha > 0.0f)
    {
      // The game measures again in its draw, with the same result
      if (site.measure (message, &draw->matrix [0][0]) != 0)
        DrawBox (Extent (message), draw, alpha);
    }

    Message_Original (message, draw);

    if (watch.load (std::memory_order_relaxed))
      Note ("message", Extent (message), draw);
  }

  void __fastcall
  Text_Detour (text_s* text, const draw_s* draw)
  {
    if (const float alpha = BoxOpacity (); alpha > 0.0f)
      DrawBox (Extent (text), draw, alpha);

    Text_Original (text, draw);

    if (watch.load (std::memory_order_relaxed))
      Note ("text", Extent (text), draw);
  }

  bool
  Find (void)
  {
    if (site.searched)
      return site.found;

    site.searched = true;

    if (game_state.is2017 ())
      return false;

    patch_site_s object  { "UI objects' draw",         object_pattern, 0 };
    patch_site_s message { "UI message layer's draw", message_pattern, 0 };
    patch_site_s text    { "UI text layer's draw",       text_pattern, 0 };
    patch_site_s image   { "UI image layer's draw",     image_pattern, 0 };

    if (! (FindSite (object) && FindSite (message) && FindSite (text) && FindSite (image)))
    {
      SK_LOGi0 (L"The game's UI text was not found: no Subtitle Background");
      return false;
    }

    site.object  = object.addr;
    site.message = message.addr;
    site.text    = text.addr;
    site.measure = reinterpret_cast <measure_pfn> (DecodeRipTarget (message.addr + message_measure - 1, 1, 5));
    site.image   = reinterpret_cast <image_pfn>   (image.addr);
    site.found   = true;

    return true;
  }

  // The wait before a spoken line's subtitle.  xmm6: the line's length; mulss xmm6, xmm12 (0.2), then to the window's
  //   +2E0h, 1 at most.  In xmm10 is 0.001, which the length was multiplied by just before, to have it in seconds
  constexpr const char* wait_pattern =
    "8D 41 FF 83 F8 01 77 1F F3 41 0F 59 F4 F3 41 0F 11 B7 E0 02 00 00 41 0F 2F F0 72 0B 41 C7 87 E0 02 00 00 00 00 80 3F";

  constexpr ptrdiff_t wait_operand  = 12;     // from the pattern's start: the byte that says which register
  constexpr ptrdiff_t wait_seconds  = -0x12C; // ... to mulss xmm6, xmm10
  constexpr uint8_t   wait_fifth    = 0xF4,
                      wait_none     = 0xF2;

  uint8_t*
  FindWait (void)
  {
    static bool     searched = false;
    static uint8_t* operand  = nullptr;

    if (std::exchange (searched, true) || game_state.is2017 ())
      return operand;

    patch_site_s wait { "Wait before subtitles", wait_pattern, 0 };

    static constexpr uint8_t seconds [] = { 0xF3, 0x41, 0x0F, 0x59, 0xF2 };

    if (FindSite (wait) && memcmp (wait.addr + wait_seconds, seconds, sizeof (seconds)) == 0)
      operand = wait.addr + wait_operand;

    return operand;
  }

  // Once there is something to do; Special K takes the hooks out when FAR unloads
  bool
  Hook (void)
  {
    static bool tried = false;

    if (tried || ! Find ())
      return site.hooked;

    tried = true;

    site.hooked =
      MH_OK == SK_CreateFuncHook ( L"NieR:Automata UI Objects' Draw", site.object,  Object_Detour,
                                     static_cast_p2p <void> (&Object_Original) )  &&
      MH_OK == SK_CreateFuncHook ( L"NieR:Automata UI Message's Draw", site.message, Message_Detour,
                                     static_cast_p2p <void> (&Message_Original) ) &&
      MH_OK == SK_CreateFuncHook ( L"NieR:Automata UI Text's Draw",   site.text,    Text_Detour,
                                     static_cast_p2p <void> (&Text_Original) )    &&
      MH_OK == SK_EnableHook (site.object)                                        &&
      MH_OK == SK_EnableHook (site.message)                                       &&
      MH_OK == SK_EnableHook (site.text);

    return site.hooked;
  }
}

void**
SK_FAR_Subtitles_DrawingObject (void)
{
  return owner;
}

// The setting: the build has the game's UI text
bool
SK_FAR_Subtitles_Found (void)
{
  return Find ();
}

// At the end of each frame, on the render thread
void
SK_FAR_Subtitles_EndFrame (void)
{
  // One byte, so no thread sees half of it.  Special K puts it back when FAR unloads
  if (uint8_t* const wait = FindWait (); wait != nullptr)
    WriteByte (wait, __FAR_SubtitlesOnTime ? wait_none : wait_fifth);

  const float percent = static_cast <float> (std::clamp (__FAR_SubtitleBackground, 0, 100));

  if ((percent > 0.0f || watch) && ! Hook ())
    return;

  const float alpha = percent / 100.0f;

  dialogue = __FAR_SubtitleBackgroundDialogue;

  // What is left of the light behind it: in HDR the blend works on that, in SDR on its sRGB values
  opacity = SK_FAR_HDRGameWhiteNits () > 0.0f ? 1.0f - std::pow (1.0f - alpha, 2.2f) : alpha;
}

// FAR.Debug subtitles [watch|stop|all]
std::string
SK_FAR_Subtitles_Status (const std::string& what)
{
  if (! SK_FAR_Subtitles_Found ())
    return "Subtitle Background: the game's UI text was not found in this build";

  if (what == "watch")
  {
    std::scoped_lock <std::mutex> guard (seen.lock);

    seen.texts.clear ();
    watch = true;

    return "Watching the UI's texts until FAR.Debug subtitles stop";
  }

  if (what == "stop")
    watch = false;

  if (what == "all")
    all = ! all;

  std::string result =
    std::format ( "Subtitle Background: {} % ({:.2f} as the game blends it), hooks {}, behind {}", __FAR_SubtitleBackground,
                    opacity.load (), site.hooked ? "on" : "off",
                      all                              ? "every text"                      :
                      __FAR_SubtitleBackgroundDialogue ? "the subtitles and conversations" : "the subtitles" );

  std::scoped_lock <std::mutex> guard (seen.lock);

  for (const auto& [place, it] : seen.texts)
  {
    result +=
      std::format ( "\n  {} {} at {},{} x{:.2f}: {} draws, last {:.0f}x{:.0f} from {:.0f},{:.0f} ({} lines of {:.0f}), "
                    "alpha {:.2f}, priority {}",
                      place.name, place.kind, place.x, place.y, it.scale, it.draws, it.extent.width, it.extent.height,
                        it.extent.x, it.extent.y, it.extent.lines, it.extent.line, it.alpha, it.priority );
  }

  return result;
}

// The Subtitles section of FAR's control panel; true if a setting changed
bool
SK_FAR_Subtitles_DrawSettings (void)
{
  if (! SK_FAR_Subtitles_Found () || ! ImGui::CollapsingHeader ("Subtitles", ImGuiTreeNodeFlags_DefaultOpen))
    return false;

  bool changed = false;

  ImGui::TreePush ("");

  if (FindWait () != nullptr)
  {
    if (ImGui::Checkbox ("Subtitles on Time", &__FAR_SubtitlesOnTime))
    {
      changed = true;

      far_subtitles_on_time->store (__FAR_SubtitlesOnTime);
    }

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("Subtitles appear as soon as somebody starts to speak.\n\n"
                         "The game shows them late on purpose: by a fifth of the spoken line's length, up to a second.\n\n"
                         "Pre-rendered cutscenes keep the times they were made with.");
  }

  if (ImGui::SliderInt ( "Subtitle Background", &__FAR_SubtitleBackground, 0, 100,
                           __FAR_SubtitleBackground == 0 ? "Off (Game Default)" : "%d %%" ))
  {
    // Ctrl+Click can type in any value
    __FAR_SubtitleBackground = std::clamp (__FAR_SubtitleBackground, 0, 100);
  }

  if (ImGui::IsItemDeactivatedAfterEdit ())
  {
    changed = true;

    far_subtitle_background->store (__FAR_SubtitleBackground);
  }

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("A see-through black box behind the subtitles, so they are easier to read: "
                       "how much of the picture behind them it covers.\n\n"
                       "Conversations and shops have a panel of their own, so they are left as they are. "
                       "SubtitleBackgroundDialogue=true in FAR.ini puts the box behind their texts too.");

  ImGui::TreePop ();

  return changed;
}
