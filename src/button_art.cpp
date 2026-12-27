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
// PlayStation button icons: the drawing (button_icons.cpp puts it in the game's textures)
//
//   For the 2017 version, and for the later ones when Spodi's pictures are not there.
//
//   The PC version only has icons for an Xbox controller.  FAR draws PlayStation ones over them, in a
//     copy of the picture the game is about to load: the Xbox letters are filled in, and the shapes
//       and letters that take their place are cut out the same way, in the same buttons.  The sticks,
//         the d-pad and the rest stay the game's.
//
//   There are two pictures: the sheet with every icon of the button prompts, and the controller in the
//     options menu.  The 2021+ versions have both at twice the size of 2017's, with the same drawings
//       in other places, so all sizes here are the 2021+ ones, and a scale goes with each picture.
//
//   Both are BC3: 4x4 blocks of texels, each compressed by itself.  Only the blocks that change are
//     compressed again, so the rest of the picture is the game's, to the bit.
//
//   Text is Windows' own Arial, which is close to the game's lettering.
//
//   Nothing here needs Special K or a running game.
//

#include "button_art.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

namespace
{
  struct texel_s
  {
    uint8_t r, g, b, a;

    bool operator== (const texel_s&) const = default;
  };

  constexpr texel_s white = { 255, 255, 255, 255 };

  //
  // BC3
  //
  constexpr size_t block_bytes = 16;

  using block_s = std::array <texel_s, 16>;

  // The colours a pair of 5:6:5 endpoints makes; BC3 always has the four-colour kind
  void
  ColorPalette (uint16_t c0, uint16_t c1, int (&palette) [4][3])
  {
    const uint16_t ends [2] = { c0, c1 };

    for (int i = 0; i < 2; ++i)
    {
      const int r = ends [i] >> 11, g = (ends [i] >> 5) & 63, b = ends [i] & 31;

      palette [i][0] = (r << 3) | (r >> 2);
      palette [i][1] = (g << 2) | (g >> 4);
      palette [i][2] = (b << 3) | (b >> 2);
    }

    for (int c = 0; c < 3; ++c)
    {
      palette [2][c] = (2 * palette [0][c] +     palette [1][c]) / 3;
      palette [3][c] = (    palette [0][c] + 2 * palette [1][c]) / 3;
    }
  }

  // The opacities a pair of ends makes: six steps between them, or four and 0 and 255
  void
  AlphaPalette (int a0, int a1, int (&palette) [8])
  {
    palette [0] = a0;
    palette [1] = a1;

    if (a0 > a1)
    {
      for (int i = 1; i < 7; ++i)
        palette [i + 1] = ((7 - i) * a0 + i * a1) / 7;
    }

    else
    {
      for (int i = 1; i < 5; ++i)
        palette [i + 1] = ((5 - i) * a0 + i * a1) / 5;

      palette [6] = 0;
      palette [7] = 255;
    }
  }

  block_s
  Decode (const uint8_t* in)
  {
    block_s  out;
    int      alpha [8], color [4][3];
    uint64_t alpha_bits = 0;
    uint16_t c0, c1;
    uint32_t color_bits;

    memcpy (&alpha_bits, in + 2,  6);
    memcpy (&c0,         in + 8,  2);
    memcpy (&c1,         in + 10, 2);
    memcpy (&color_bits, in + 12, 4);

    AlphaPalette (in [0], in [1], alpha);
    ColorPalette (c0, c1, color);

    for (int i = 0; i < 16; ++i)
    {
      const int* c = color [(color_bits >> (2 * i)) & 3];

      out [i] = { static_cast <uint8_t> (c [0]), static_cast <uint8_t> (c [1]), static_cast <uint8_t> (c [2]),
                  static_cast <uint8_t> (alpha [(alpha_bits >> (3 * i)) & 7]) };
    }

    return out;
  }

  // How far off the block is with these ends, and the steps to use
  int
  FitAlpha (const block_s& block, int a0, int a1, uint64_t& bits)
  {
    int palette [8], error = 0;

    AlphaPalette (a0, a1, palette);

    bits = 0;

    for (int i = 0; i < 16; ++i)
    {
      int best = INT_MAX, step = 0;

      for (int p = 0; p < 8; ++p)
      {
        const int d = palette [p] - block [i].a;

        if (d * d < best) { best = d * d; step = p; }
      }

      error += best;
      bits  |= static_cast <uint64_t> (step) << (3 * i);
    }

    return error;
  }

  int
  FitColor (const block_s& block, uint16_t c0, uint16_t c1, uint32_t& bits)
  {
    int palette [4][3], error = 0;

    ColorPalette (c0, c1, palette);

    bits = 0;

    for (int i = 0; i < 16; ++i)
    {
      int best = INT_MAX, step = 0;

      for (int p = 0; p < 4; ++p)
      {
        const int r = palette [p][0] - block [i].r,
                  g = palette [p][1] - block [i].g,
                  b = palette [p][2] - block [i].b,
                  d = r * r + g * g + b * b;

        if (d < best) { best = d; step = p; }
      }

      error += best;
      bits  |= static_cast <uint32_t> (step) << (2 * i);
    }

    return error;
  }

  void
  Encode (const block_s& block, uint8_t* out)
  {
    // Opacity: the outermost values as the ends, or those next to 0 and 255, which are then exact
    int low = 255, high = 0, low_in = 255, high_in = 0;

    for (const auto& t : block)
    {
      low  = std::min <int> (low,  t.a);
      high = std::max <int> (high, t.a);

      if (t.a != 0)   low_in  = std::min <int> (low_in,  t.a);
      if (t.a != 255) high_in = std::max <int> (high_in, t.a);
    }

    if (low_in > high_in) // nothing but 0 and 255
      low_in = high_in = 0;

    uint64_t  alpha_bits, inner_bits;
    const int alpha_error = FitAlpha (block, high, low, alpha_bits),
              inner_error = FitAlpha (block, low_in, high_in, inner_bits);
    int       a0 = high,  a1 = low;

    if (inner_error < alpha_error)
    {
      a0 = low_in; a1 = high_in; alpha_bits = inner_bits;
    }

    // Colour: from the darkest to the brightest, then each end's channels a step up or down for as
    //   long as that helps: a colour between two steps is met exactly that way
    auto Luma = [](const texel_s& t) { return 2 * t.r + 5 * t.g + t.b; };
    auto Pack = [](const texel_s& t)
    {
      return static_cast <uint16_t> (((t.r * 31 + 127) / 255) << 11 | ((t.g * 63 + 127) / 255) << 5 |
                                      (t.b * 31 + 127) / 255);
    };

    const auto [dark, bright] =
      std::minmax_element (block.begin (), block.end (), [&](const auto& a, const auto& b) { return Luma (a) < Luma (b); });

    uint16_t ends [2] = { Pack (*bright), Pack (*dark) };
    uint32_t color_bits;
    int      error = FitColor (block, ends [0], ends [1], color_bits);

    for (bool better = true; better && error > 0; )
    {
      better = false;

      for (int e = 0; e < 2; ++e)
      {
        for (const auto [shift, top] : { std::pair { 11, 31 }, std::pair { 5, 63 }, std::pair { 0, 31 } })
        {
          for (const int step : { 1, -1 })
          {
            const int value = ((ends [e] >> shift) & top) + step;

            if (value < 0 || value > top)
              continue;

            uint16_t tried [2] = { ends [0], ends [1] };
            uint32_t bits;

            tried [e] = static_cast <uint16_t> ((tried [e] & ~(top << shift)) | (value << shift));

            if (const int it = FitColor (block, tried [0], tried [1], bits); it < error)
            {
              error = it; ends [e] = tried [e]; color_bits = bits; better = true;
            }
          }
        }
      }
    }

    out [0] = static_cast <uint8_t> (a0);
    out [1] = static_cast <uint8_t> (a1);

    memcpy (out + 2,  &alpha_bits, 6);
    memcpy (out + 8,  &ends,       4);
    memcpy (out + 12, &color_bits, 4);
  }

  //
  // Text, eight times as fine as the picture in both directions
  //
  constexpr int text_fine = 8;

  struct text_s
  {
    int                   width = 0, height = 0;
    int                   ink_left = 0, ink_right = 0; // the letters themselves
    int                   baseline = 0;
    std::vector <uint8_t> ink;                         // 0 or 1

    // How much of the texel that starts there is ink; both in fine texels
    float
    Coverage (int x, int y) const
    {
      int sum = 0;

      for (int j = std::max (y, 0); j < std::min (y + text_fine, height); ++j)
        for (int i = std::max (x, 0); i < std::min (x + text_fine, width); ++i)
          sum += ink [static_cast <size_t> (j) * width + i];

      return static_cast <float> (sum) / (text_fine * text_fine);
    }
  };

  // capitals: their height in the picture's texels
  text_s
  Text (const wchar_t* string, float capitals, bool bold)
  {
    constexpr float arial_capitals = 0.716f; // of the font's size

    text_s    text;
    const int length = static_cast <int> (wcslen (string));
    const int size   = static_cast <int> (std::lround (capitals * text_fine / arial_capitals));

    HDC   dc   = CreateCompatibleDC (nullptr);
    HFONT font = CreateFontW (-size, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE, ANSI_CHARSET,
                                OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Arial");

    if (dc != nullptr && font != nullptr)
    {
      HGDIOBJ     old_font = SelectObject (dc, font);
      SIZE        extent   = { };
      TEXTMETRICW metric   = { };

      GetTextExtentPoint32W (dc, string, length, &extent);
      GetTextMetricsW       (dc, &metric);

      BITMAPINFO info = { };

      info.bmiHeader.biSize        = sizeof (info.bmiHeader);
      info.bmiHeader.biWidth       =  extent.cx + size; // room for what sticks out
      info.bmiHeader.biHeight      = -extent.cy;        // top down
      info.bmiHeader.biPlanes      = 1;
      info.bmiHeader.biBitCount    = 32;
      info.bmiHeader.biCompression = BI_RGB;

      void*   bits   = nullptr;
      HBITMAP bitmap = CreateDIBSection (dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);

      if (bitmap != nullptr && bits != nullptr)
      {
        HGDIOBJ old_bitmap = SelectObject (dc, bitmap);

        SetBkMode    (dc, TRANSPARENT);
        SetTextColor (dc, RGB (255, 255, 255));
        TextOutW     (dc, size / 2, 0, string, length);
        GdiFlush     ();

        text.width    = info.bmiHeader.biWidth;
        text.height   = extent.cy;
        text.baseline = metric.tmAscent;
        text.ink_left = text.width;
        text.ink.resize (static_cast <size_t> (text.width) * text.height);

        for (int y = 0; y < text.height; ++y)
        {
          for (int x = 0; x < text.width; ++x)
          {
            const size_t at = static_cast <size_t> (y) * text.width + x;

            if ((static_cast <const uint32_t *> (bits) [at] & 0xFF) == 0)
              continue;

            text.ink [at]  = 1;
            text.ink_left  = std::min (text.ink_left,  x);
            text.ink_right = std::max (text.ink_right, x + 1);
          }
        }

        SelectObject (dc, old_bitmap);
      }

      if (bitmap != nullptr)
        DeleteObject (bitmap);

      SelectObject (dc, old_font);
    }

    if (font != nullptr) DeleteObject (font);
    if (dc   != nullptr) DeleteDC     (dc);

    return text;
  }

  //
  // Shapes: how far a point is outside of one (below 0: inside)
  //
  struct point_s { float x, y; };

  float
  ToSegment (point_s p, point_s a, point_s b)
  {
    const point_s pa = { p.x - a.x, p.y - a.y },
                  ba = { b.x - a.x, b.y - a.y };
    const float   t  = std::clamp ((pa.x * ba.x + pa.y * ba.y) / (ba.x * ba.x + ba.y * ba.y), 0.0f, 1.0f);

    return std::hypot (pa.x - ba.x * t, pa.y - ba.y * t);
  }

  // Lines from point to point, this wide, with round ends and corners
  template <size_t N>
  float
  ToLines (point_s p, const point_s (&points) [N], float width, bool closed)
  {
    float distance = 1.0e6f;

    for (size_t i = closed ? 0 : 1; i < N; ++i)
      distance = std::min (distance, ToSegment (p, points [i == 0 ? N - 1 : i - 1], points [i]));

    return distance - width / 2.0f;
  }

  float
  ToBox (point_s p, point_s center, float half_width, float half_height, float round)
  {
    const float x = std::abs (p.x - center.x) - half_width  + round,
                y = std::abs (p.y - center.y) - half_height + round;

    return std::hypot (std::max (x, 0.0f), std::max (y, 0.0f)) + std::min (std::max (x, y), 0.0f) - round;
  }

  enum class shape_e { circle, cross, triangle, square };

  // As in the prompts: a button's middle is at 0,0
  float
  ToShape (point_s p, shape_e shape)
  {
    constexpr float width = 4.0f;

    switch (shape)
    {
      case shape_e::circle:
        return std::abs (std::hypot (p.x, p.y) - 11.5f) - width / 2.0f;

      case shape_e::cross:
        return std::min (ToSegment (p, { -10.0f, -10.0f }, {  10.0f, 10.0f }),
                         ToSegment (p, {  10.0f, -10.0f }, { -10.0f, 10.0f })) - width / 2.0f;

      case shape_e::triangle: // its middle is a little above the button's: that looks centred
        return ToLines (p, { { 0.0f, -15.0f }, { 13.0f, 7.5f }, { -13.0f, 7.5f } }, width, true);

      default:
        return ToLines (p, { { -10.0f, -10.0f }, { 10.0f, -10.0f }, { 10.0f, 10.0f }, { -10.0f, 10.0f } }, width, true);
    }
  }

  // The DualSense's symbols: the button, with what is printed above it
  float
  ToCreate (point_s p)
  {
    return std::min ({ ToBox     (p, { 18.0f, 24.0f }, 4.0f, 7.0f, 4.0f),
                       ToSegment (p, { 18.0f,  7.5f }, { 18.0f, 12.0f }) - 1.2f,
                       ToSegment (p, {  8.8f, 10.5f }, { 11.4f, 14.2f }) - 1.2f,
                       ToSegment (p, { 27.2f, 10.5f }, { 24.6f, 14.2f }) - 1.2f });
  }

  float
  ToOptions (point_s p)
  {
    return std::min ({ ToBox (p, { 18.0f, 24.0f }, 4.0f, 7.0f, 4.0f),
                       ToBox (p, { 18.0f,  6.0f }, 7.0f, 1.0f, 0.5f),
                       ToBox (p, { 18.0f, 10.0f }, 7.0f, 1.0f, 0.5f),
                       ToBox (p, { 18.0f, 14.0f }, 7.0f, 1.0f, 0.5f) });
  }

  //
  // The picture
  //
  class picture_c
  {
  public:
    picture_c (uint8_t* blocks_, int width_, int height_, float scale_)
      : blocks (blocks_), width (width_), height (height_), scale (scale_) { }

    // Positions and sizes from here on: from this corner (texels), in the 2021+ versions' texels
    void
    MoveTo (int x, int y)
    {
      origin_x = x; origin_y = y;
    }

    texel_s
    At (float x, float y) const
    {
      const int tx = std::clamp (origin_x + static_cast <int> (x * scale), 0, width  - 1),
                ty = std::clamp (origin_y + static_cast <int> (y * scale), 0, height - 1);

      return Decode (Block (tx / 4, ty / 4)) [(ty % 4) * 4 + tx % 4];
    }

    // Each texel around there: paint (texel, its middle, how much of it a shape covers (distance) covers)
    template <typename distance_t, typename paint_t>
    void
    Paint (point_s from, point_s to, distance_t distance, paint_t paint)
    {
      Each (from, to, [&](texel_s texel, int x, int y)
      {
        const point_s p = { (x - origin_x + 0.5f) / scale, (y - origin_y + 0.5f) / scale };

        return paint (texel, std::clamp (0.5f - distance (p) * scale, 0.0f, 1.0f));
      });
    }

    // The same with text around that point
    template <typename paint_t>
    void
    PaintText (const wchar_t* string, point_s center, float capitals, bool bold, paint_t paint)
    {
      const text_s text = Text (string, capitals * scale, bold);

      if (text.ink_left >= text.ink_right)
        return;

      // Where the picture's origin is in the text's fine texels
      const float fine = scale * text_fine;
      const int   x0   = static_cast <int> (std::lround ((text.ink_left + text.ink_right) / 2.0f - center.x * fine)),
                  y0   = static_cast <int> (std::lround (text.baseline - (center.y + capitals / 2.0f) * fine));
      const float half = (text.ink_right - text.ink_left) / 2.0f / fine + 2.0f;

      Each ({ center.x - half, center.y - capitals }, { center.x + half, center.y + capitals }, [&](texel_s texel, int x, int y)
      {
        return paint (texel, text.Coverage ((x - origin_x) * text_fine + x0, (y - origin_y) * text_fine + y0));
      });
    }

  private:
    uint8_t*    blocks;
    int         width, height;
    float       scale;
    int         origin_x = 0, origin_y = 0;

    uint8_t*
    Block (int x, int y) const
    {
      return blocks + (static_cast <size_t> (y) * (width / 4) + x) * block_bytes;
    }

    // The blocks around there, those that change compressed again
    template <typename paint_t>
    void
    Each (point_s from, point_s to, paint_t paint)
    {
      const int left   = std::clamp (origin_x + static_cast <int> (std::floor (from.x * scale)), 0, width),
                top    = std::clamp (origin_y + static_cast <int> (std::floor (from.y * scale)), 0, height),
                right  = std::clamp (origin_x + static_cast <int> (std::ceil  (to.x   * scale)), 0, width),
                bottom = std::clamp (origin_y + static_cast <int> (std::ceil  (to.y   * scale)), 0, height);

      for (int by = top / 4; by < (bottom + 3) / 4; ++by)
      {
        for (int bx = left / 4; bx < (right + 3) / 4; ++bx)
        {
          const block_s game  = Decode (Block (bx, by));
          block_s       block = game;

          for (int i = 0; i < 16; ++i)
          {
            const int x = bx * 4 + i % 4,
                      y = by * 4 + i / 4;

            if (x >= left && x < right && y >= top && y < bottom)
              block [i] = paint (block [i], x, y);
          }

          if (block != game)
            Encode (block, Block (bx, by));
        }
      }
    }
  };

  uint8_t
  Mix (uint8_t from, uint8_t to, float amount)
  {
    return static_cast <uint8_t> (std::lround (from + (to - from) * amount));
  }

  // What a shape or a text does to a texel it covers so much of: Fill leaves the edges alone
  auto Fill = [](texel_s with)
  {
    return [=](texel_s texel, float amount) { return amount >= 0.5f ? with : texel; };
  };

  auto Cut = [](texel_s texel, float amount)
  {
    texel.a = Mix (texel.a, 0, amount);

    return texel;
  };

  auto Ink = [](texel_s with)
  {
    return [=](texel_s texel, float amount)
    {
      return texel_s { Mix (texel.r, with.r, amount), Mix (texel.g, with.g, amount),
                       Mix (texel.b, with.b, amount), Mix (texel.a, with.a, amount) };
    };
  };

  auto Everywhere = [](point_s) { return -1.0e6f; };

  // The same colour, seen through
  texel_s
  Clear (texel_s texel)
  {
    texel.a = 0;

    return texel;
  }

  void
  DrawButton (picture_c& picture, point_s center, float size, float inside, texel_s color, shape_e shape)
  {
    const point_s from = { center.x - inside, center.y - inside },
                  to   = { center.x + inside, center.y + inside };

    picture.Paint (from, to, [&](point_s p) { return std::hypot (p.x - center.x, p.y - center.y) - inside; }, Fill (color));
    picture.Paint (from, to, [&](point_s p)
    {
      return ToShape ({ (p.x - center.x) / size, (p.y - center.y) / size }, shape) * size;
    }, Cut);
  }

  //
  // The button prompts: where each icon is
  //
  struct prompts_s
  {
    struct { int x, y; } circle, cross, triangle, square, l1, r1, l2, r2, share, options;
  };

  constexpr prompts_s prompts_2021 = { { 360,  92 }, { 344, 180 }, { 344, 268 }, { 336, 356 },   // B A Y X
                                       {   0, 360 }, { 128, 356 }, { 256,   0 }, { 248,  92 },   // LB RB LT RT
                                       { 464,   0 }, {  84, 448 } };                             // View Menu

  constexpr prompts_s prompts_2017 = { {   0, 228 }, {  64, 224 }, { 120, 228 }, { 176, 228 },
                                       {   0, 184 }, {  64, 180 }, { 128,   0 }, { 124,  48 },
                                       { 124,  92 }, { 120, 180 } };                             // Back Start

  void
  DrawPrompts (picture_c& picture, const prompts_s& at, bool year_2017)
  {
    const struct { decltype (at.circle) corner; shape_e shape; } buttons [] = {
      { at.circle,   shape_e::circle   }, { at.cross,  shape_e::cross  },
      { at.triangle, shape_e::triangle }, { at.square, shape_e::square }
    };

    for (const auto& it : buttons)
    {
      picture.MoveTo (it.corner.x, it.corner.y);
      DrawButton     (picture, { 40.0f, 40.0f }, 1.0f, 21.0f, white, it.shape);
    }

    const struct { decltype (at.circle) corner; const wchar_t* text; } shoulders [] = {
      { at.l1, L"L1" }, { at.r1, L"R1" }, { at.l2, L"L2" }, { at.r2, L"R2" }
    };

    for (const auto& it : shoulders)
    {
      picture.MoveTo    (it.corner.x, it.corner.y);
      picture.Paint     ({ 28.0f, 28.0f }, { 80.0f, 56.0f }, Everywhere, Fill (white));
      picture.PaintText (it.text, { 54.0f, 43.0f }, 20.0f, true, Cut);
    }

    // 2017: a name above a button, 2021+: a symbol, too small for a name
    if (year_2017)
    {
      const struct { decltype (at.circle) corner; const wchar_t* text; } names [] = {
        { at.share, L"SHARE" }, { at.options, L"OPTIONS" }
      };

      for (const auto& it : names)
      {
        picture.MoveTo    (it.corner.x, it.corner.y);
        picture.Paint     ({ 0.0f, 22.0f }, { 104.0f, 46.0f }, Everywhere, Fill (Clear (white)));
        picture.PaintText (it.text, { 51.0f, 35.0f }, 14.0f, false, Ink (white));
      }
    }

    else
    {
      picture.MoveTo (at.share.x, at.share.y);
      picture.Paint  ({ 0.0f, 0.0f }, { 36.0f, 36.0f }, Everywhere, Fill (Clear (white)));
      picture.Paint  ({ 0.0f, 0.0f }, { 36.0f, 36.0f }, ToCreate,   Ink  (white));

      picture.MoveTo (at.options.x, at.options.y);
      picture.Paint  ({ 0.0f, 0.0f }, { 36.0f, 36.0f }, Everywhere, Fill (Clear (white)));
      picture.Paint  ({ 0.0f, 0.0f }, { 36.0f, 36.0f }, ToOptions,  Ink  (white));
    }
  }

  //
  // The controller in the options menu, in the same places in all versions
  //
  void
  DrawController (picture_c& picture)
  {
    // The buttons are a little see-through, except in the Asian versions
    const texel_s button = picture.At (80.0f, 55.0f);
    const texel_s name   = { button.r, button.g, button.b, 255 };

    const struct { point_s center; shape_e shape; } buttons [] = {
      { { 948.5f, 365.0f }, shape_e::circle   }, { { 855.5f, 455.0f }, shape_e::cross  },
      { { 855.5f, 273.0f }, shape_e::triangle }, { { 765.0f, 365.0f }, shape_e::square }
    };

    for (const auto& it : buttons)
      DrawButton (picture, it.center, 1.36f, 28.0f, button, it.shape);

    const struct { point_s center; const wchar_t* text; } shoulders [] = {
      { { 154.0f, 155.5f }, L"L1" }, { { 855.0f, 155.5f }, L"R1" },
      { { 154.0f,  56.5f }, L"L2" }, { { 855.0f,  56.5f }, L"R2" }
    };

    for (const auto& [center, text] : shoulders)
    {
      picture.Paint     ({ center.x - 24.0f, center.y - 14.0f }, { center.x + 24.0f, center.y + 14.0f }, Everywhere, Fill (button));
      picture.PaintText (text, center, 19.0f, true, Ink (white));
    }

    const struct { point_s center; const wchar_t* text; } names [] = {
      { { 408.5f, 304.0f }, L"SHARE" }, { { 599.5f, 304.0f }, L"OPTIONS" }
    };

    for (const auto& [center, text] : names)
    {
      picture.Paint     ({ center.x - 56.0f, center.y - 12.0f }, { center.x + 56.0f, center.y + 12.0f }, Everywhere, Fill (Clear (name)));
      picture.PaintText (text, center, 16.0f, false, Ink (name));
    }
  }
}

void
SK_FAR_ButtonArt_Draw (far_button_picture_e which, uint8_t* blocks)
{
  switch (which)
  {
    case far_button_picture_e::prompts_2021:
    {
      picture_c   picture (blocks, 512, 1024, 1.0f);
      DrawPrompts (picture, prompts_2021, false);
    } break;

    case far_button_picture_e::prompts_2017:
    {
      picture_c   picture (blocks, 256, 512, 0.5f);
      DrawPrompts (picture, prompts_2017, true);
    } break;

    case far_button_picture_e::controller_2021:
    {
      picture_c      picture (blocks, 1024, 1024, 1.0f);
      DrawController (picture);
    } break;

    case far_button_picture_e::controller_2017:
    {
      picture_c      picture (blocks, 512, 512, 0.5f);
      DrawController (picture);
    } break;

    default:
      break;
  }
}
