//
// NieR:Automata - takes two voices apart that speak at the same time (part of the FAR plug-in)
//
//   One of them has to be a Pod.  They speak on one pitch that never changes (042 at 83.04 Hz, 153 at
//     83.19 Hz), so all of a Pod's voice is at multiples of it, while a person's goes up and down.  In each
//       piece of 64 ms, what is at those multiples is the Pod's, as far as it is stronger than what is between
//         them: that much of it is the others'.  Where the Pod is strong, most of what is between is its own too
//           (consonants have no pitch), and nothing changes at once from one piece to the next: both make it much
//             easier to understand, if less clean.
//
//   The Pods' voices end at 4.4 kHz, like a radio's.  What is above is never theirs: a hissed S, for one.
//
//   The two parts always add up to what came in, so nothing is lost: what is taken for the wrong one's
//     only comes from the other speaker.
//
//   What goes in comes out 64 ms later.  One thread only.  Needs nothing of FAR or Special K.
//

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>

class voice_split_s
{
public:
  static constexpr uint32_t window = 3072, // samples at 48 kHz: how much later it comes out
                            hop    = window / 4,
                            size   = 4096; // of the transform: the window, and silence

  void
  Reset (float pitch)
  {
    input.fill  (0.0f);
    result.fill (0.0f);
    shares.fill (0.0f);

    at = since = wanted = 0;

    constexpr float bin = 48000.0f / size;

    for (uint32_t i = 0 ; i < window ; ++i)
      shape [i] = std::sqrt (0.5f - 0.5f * std::cos (6.28318531f * static_cast <float> (i) / window));

    for (uint32_t i = 0 ; i < size / 2 ; ++i)
      turn [i] = std::polar (1.0f, -6.28318531f * static_cast <float> (i) / size);

    for (uint32_t i = 0 ; i <= size / 2 ; ++i)
    {
      const float hertz = static_cast <float> (i) * bin, n = std::round (hertz / pitch);

      robot [i] = n >= 1.0f && std::abs (hertz - n * pitch) <= width;
    }

    reach = static_cast <int> (std::round (pitch / bin));
  }

  // One sample in; out come the one from 64 ms ago and how much of it is the Pod's.  split: is there anything to
  //   take apart around now?  (Otherwise the second is not worked out, and 0)  hiss: the other one only hisses in the
  //     middle of the last 64 ms, so everything a Pod's voice can have is its own
  void
  Step (float in, bool split, bool hiss, float& out, float& pod)
  {
    out = input [at];
    pod = result [at];

    input  [at] = in;
    result [at] = 0.0f;
    wanted      = split ? window : wanted > 0 ? wanted - 1 : 0;
    at          = (at + 1) % window;

    if (++since == hop)
    {
      since = 0;

      if (wanted > 0)
        Piece (hiss);
    }
  }

private:
  static constexpr float highest = 4600.0f; // Hz
  static constexpr float width = 24.0f, // Hz to each side of a multiple
                         leave = 1.0f,  // times what is between them has to be there before any is the Pod's
                         voiceless = 0.8f, // of what is between, where the Pod is strong
                         before    = 0.3f; // of the last piece's shares

  using complex = std::complex <float>;

  void
  Transform (std::array <complex, size>& x) const
  {
    for (uint32_t i = 1, j = 0 ; i < size ; ++i)
    {
      uint32_t bit = size >> 1;

      for ( ; j & bit ; bit >>= 1)
        j ^= bit;

      j ^= bit;

      if (i < j)
        std::swap (x [i], x [j]);
    }

    for (uint32_t n = 2 ; n <= size ; n <<= 1)
      for (uint32_t i = 0 ; i < size ; i += n)
        for (uint32_t k = 0 ; k < n / 2 ; ++k)
        {
          const complex a = x [i + k], b = x [i + k + n / 2] * turn [k * (size / n)];

          x [i + k]         = a + b;
          x [i + k + n / 2] = a - b;
        }
  }

  void
  Piece (bool hiss)
  {
    // The oldest sample is at 'at' now
    for (uint32_t i = 0 ; i < size ; ++i)
      work [i] = i < window ? complex (input [(at + i) % window] * shape [i]) : complex ();

    Transform (work);

    for (uint32_t i = 0 ; i <= size / 2 ; ++i)
      power [i] = std::norm (work [i]);

    for (int i = 0 ; i <= static_cast <int> (size / 2) ; ++i)
    {
      if (static_cast <float> (i) * 48000.0f / size > highest)
      {
        work [i] = complex ();

        if (i < static_cast <int> (size / 2))
          work [size - i] = complex ();

        continue;
      }

      // Around here: at the multiples, and between them
      float sum [2] = { }, weight [2] = { };

      for (int k = std::max (0, i - reach) ; k <= std::min (static_cast <int> (size / 2), i + reach) ; ++k)
      {
        const float w = 0.5f + 0.5f * std::cos (3.14159265f * static_cast <float> (k - i) / static_cast <float> (reach + 1));

        sum    [robot [k]] += w * power [k];
        weight [robot [k]] += w;
      }

      const float between = weight [0] > 0.0f ? sum [0] / weight [0] : 0.0f,
                  there   = weight [1] > 0.0f ? sum [1] / weight [1] : 0.0f;

      float share = voiceless * std::clamp ((there - 1.5f * between) / (there + 1.0e-15f), 0.0f, 1.0f);

      if (robot [i])
        share = std::max (share, std::clamp ((power [i] - leave * between) / (power [i] + 1.0e-15f), 0.0f, 1.0f));

      share = shares [i] = hiss ? 1.0f : before * shares [i] + (1.0f - before) * share;

      // Conjugated, for the way back with the same transform
      work [i] = std::conj (work [i] * share);

      if (i > 0 && i < static_cast <int> (size / 2))
        work [size - i] = std::conj (work [i]);
    }

    Transform (work);

    // Four windows lie over each sample, whose squares add up to 2
    for (uint32_t i = 0 ; i < window ; ++i)
      result [(at + i) % window] += work [i].real () * shape [i] / (2.0f * size);
  }

  std::array <float,   window>       input  { }, result { }, shape { };
  std::array <complex, size>         work   { };
  std::array <complex, size / 2>     turn   { };
  std::array <float,   size / 2 + 1> power  { }, shares { };
  std::array <bool,    size / 2 + 1> robot  { };
  uint32_t                           at = 0, since = 0, wanted = 0;
  int                                reach = 0;
};
