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
// NieR:Automata - byte pattern scans of the game's code (part of the FAR plug-in)
//
//   Every scan FAR makes comes here. Special K does the search (plug-in API 1.3: its
//     code_search.cpp, which was made from this file). The rest of this is for an older one:
//
//   A pattern is looked for once in the whole of the game's
//     code (12.6 MB in the 2021 release, about 5 ms a pass) and all of its matches are kept,
//       so a later search for the same pattern, from any address, costs nothing.
//
//   The matches are also kept between starts, in FAR_ScanCache.txt in the game's profile,
//     for one build of the game (its exe's time stamp, size and checksum). Before a kept
//       match is used, its bytes are compared with the pattern again, so a wrong one can
//         not be used: the pattern is then looked for again. When the game's build is not the
//           one in the file, the patterns in it are all looked for in one pass.
//
//   FAR's init runs while the game makes its device and swap chain, and Special K hooks DXGI
//     only after the init, so the time saved here is time the game cannot get ahead in.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#undef  __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Scan  "

extern bool SK_FAR_Reloaded;
extern bool SK_FAR_LateLoad;

namespace
{

// How often each byte is in the game's code (the 2021 release's, 65535 = 0x00, the most
//   common). A pass looks for a pattern's rarest fixed byte first: 0x48, the REX.W prefix
//     that starts most patterns, is in 7% of the code, and a rare byte in under 0.1%
constexpr uint16_t byte_frequency [256] = {
  65535,  9150,  3805,  3551,  2862,  6057,  1676,  1685,  4001,   956,  1051,   924,  1600,  3606,   719, 23251,
   6487,  3031,   640,   655,  1187,  1929,   485,   531,  1761,   622,   565,   423,   697,  1014,   476,  1034,
   5320,   361,   340,   438, 13513,   548,   328,   361,  5421,  1309,   565,   779,   639,   461,   388,   954,
   3640,   396,   502,  3373,   581,   609,   293,   319,  1880,  1276,   377,  1811,   785,   849,   348,   497,
   4779,  7689,  1166,  1517,  7672,  3975,   719,   994, 41178,  3936,   783,  1050,  6829,  2137,   567,   753,
   3007,   636,   410,   969,  1726,  1223,   928,  2333,  2145,  1872,   343,  1325,  2847,   705,   904,  1561,
   1639,   331,   304,  1000,   727,   398,  2356,   330,   899,   510,   294,   517,  1044,   346,   594,   584,
   1608,   348,   659,   929,  6884,  3058,   600,   678,  1163,   508,   341,   601,  1622,   640,   751,   731,
   2255,  2163,   588,  8555,  2923,  5853,   720,  1549,  1212, 10625,   493, 23439,   785, 13529,   636,  1013,
   2346,   413,   373,   498,   651,   363,   343,   515,   827,   355,   284,   252,   653,   257,   266,   349,
   1012,   284,   258,   309,   490,   348,   318,   377,   764,   377,   356,   384,   616,   354,   337,   505,
   1116,   424,   349,   515,   822,   308,  1003,   977,  1565,   888,  1422,   774,   713,   382,   567,   754,
   6773,  2989,  1368,  3605,  2829,   698,  1796,  3915,  2631,  2480,   971,  1879, 16250,   574,  1116,  1711,
   1858,   862,  1751,   769,   472,   433,   752,   778,  1240,   937,   580,  1069,   425,   332,   502,   501,
   1200,   681,   471,   447,   447,   319,   334,   384, 10477,  2059,   471,  2051,  1866,   506,   404,   432,
   1611,   678,  1095,  7455,   479,   356,  1067,   827,  1648,  1136,   787,   548,   639,   593,  1155, 16202,
};

// A pattern: where it is looked for ('C' the code, 'I' the whole image), its bytes, then its
//   mask (0xFF fixed, 0x00 any byte), wildcards stored as 0
using key_t = std::string;

key_t
MakeKey (const uint8_t* bytes, const uint8_t* mask, size_t len, bool code_only)
{
  key_t key (1 + len * 2, '\0');

  key [0] = code_only ? 'C' : 'I';

  for ( size_t i = 0; i < len; ++i )
  {
    const uint8_t m = (mask == nullptr || mask [i] != 0) ? 0xFF : 0x00;

    key [1 + i]       = static_cast <char> (bytes [i] & m);
    key [1 + len + i] = static_cast <char> (m);
  }

  return key;
}

struct pattern_view_s
{
  const uint8_t* bytes;
  const uint8_t* mask;
  size_t         len;
  bool           code_only;

  explicit pattern_view_s (const key_t& key) :
    bytes     (reinterpret_cast <const uint8_t *> (key.data ()) + 1),
    mask      (bytes + (key.size () - 1) / 2),
    len       ((key.size () - 1) / 2),
    code_only (key [0] == 'C') { }

  bool matches (const uint8_t* p) const
  {
    for ( size_t i = 0; i < len; ++i )
    {
      if (mask [i] != 0 && p [i] != bytes [i])
        return false;
    }

    return true;
  }
};

struct entry_s
{
  std::vector <uint32_t> rvas;            // Every match, from the start of the exe, in order
  bool                   checked = false; // Kept from an earlier start: compared with the code this time
  bool                   none    = false; // No match, kept (asked for with keep_none)
};

struct code_s
{
  using ranges_t = std::vector <std::pair <uint8_t*, uint8_t*>>;

  uint8_t*                                     base = nullptr;
  ranges_t                                     code;     // Executable sections, [begin, end)
  ranges_t                                     image;    // All sections

  // The game's build
  DWORD                                        stamp    = 0,
                                               size     = 0,
                                               checksum = 0;
};

struct cache_s
{
  SRWLOCK                               lock    = SRWLOCK_INIT;
  bool                                  loaded  = false;
  bool                                  dirty   = false;
  std::unordered_map <key_t, entry_s>   entries;

  // This start
  uint32_t                              hits    = 0,
                                        misses  = 0,
                                        rescans = 0;
  double                                scan_ms = 0.0;
} cache;

const code_s&
Code (void)
{
  static code_s code = []
  {
    code_s c;

    c.base = reinterpret_cast <uint8_t *> (GetModuleHandleW (nullptr));

    auto* dos = reinterpret_cast <IMAGE_DOS_HEADER *> (c.base);
    auto* nt  = reinterpret_cast <IMAGE_NT_HEADERS *> (c.base + dos->e_lfanew);

    c.stamp    = nt->FileHeader.TimeDateStamp;
    c.size     = nt->OptionalHeader.SizeOfImage;
    c.checksum = nt->OptionalHeader.CheckSum;

    IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION (nt);

    for ( WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec )
    {
      uint8_t* begin = c.base + sec->VirtualAddress;

      c.image.emplace_back (begin, begin + sec->Misc.VirtualSize);

      if ((sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0)
        c.code.emplace_back (begin, begin + sec->Misc.VirtualSize);
    }

    return c;
  }();

  return code;
}

double
MillisecondsSince (const LARGE_INTEGER& start)
{
  LARGE_INTEGER now, freq;

  QueryPerformanceCounter   (&now);
  QueryPerformanceFrequency (&freq);

  return 1000.0 * static_cast <double> (now.QuadPart - start.QuadPart) /
                  static_cast <double> (freq.QuadPart);
}

// Every match of one pattern, in one pass: memchr for its rarest fixed byte, then the rest
std::vector <uint32_t>
ScanOne (const key_t& key)
{
  const pattern_view_s pat (key);
  const code_s&        code = Code ();

  size_t anchor = SIZE_MAX;

  for ( size_t i = 0; i < pat.len; ++i )
  {
    if (pat.mask [i] != 0 && (anchor == SIZE_MAX || byte_frequency [pat.bytes [i]] <
                                                    byte_frequency [pat.bytes [anchor]]))
      anchor = i;
  }

  std::vector <uint32_t> rvas;

  if (anchor == SIZE_MAX)
    return rvas;

  const uint8_t want = pat.bytes [anchor];

  for (const auto& [begin, end] : (pat.code_only ? code.code : code.image))
  {
    if (static_cast <size_t> (end - begin) < pat.len)
      continue;

    // Where the anchor byte can be: the pattern must fit in the section around it
    const uint8_t* it   = begin + anchor;
    const uint8_t* last = end   - pat.len + anchor;

    while (it <= last)
    {
      it = static_cast <const uint8_t *> (
        memchr (it, want, static_cast <size_t> (last - it) + 1)
      );

      if (it == nullptr)
        break;

      const uint8_t* p = it - anchor;

      if (pat.matches (p))
        rvas.push_back (static_cast <uint32_t> (p - code.base));

      ++it;
    }
  }

  return rvas;
}

// Every match of many patterns in one pass of the same sections. Each starts with a fixed byte.
//   Most also have their first three fixed, and a bitmap of those turns away most of the code
//     with one test; the rest are found by their first four bytes (many patterns of the frame-rate
//       fixes start alike: 72 with F3 0F 10, movss). Patterns with a wildcard in their first three
//         are sorted by their first two bytes, or the first alone.
std::vector <std::vector <uint32_t>>
ScanMany (const std::vector <const key_t*>& keys, const code_s::ranges_t& sections)
{
  std::vector <std::vector <uint32_t>> found (keys.size ());

  std::vector <uint64_t>                                    first3 ((1 << 24) / 64, 0);
  std::unordered_map <uint32_t, std::vector <uint32_t>>     by_four,   // Fourth byte fixed
                                                            by_three;  // Fourth byte a wildcard (or none)
  std::vector <std::vector <uint32_t>>                      by_two (65536),
                                                            by_one (256);
  std::vector <uint8_t>                                     any_short (256, 0); // A first byte of these

  for ( uint32_t k = 0; k < keys.size (); ++k )
  {
    const pattern_view_s pat (*keys [k]);

    const uint32_t key3 = pat.len >= 3 ?
      pat.bytes [0] | (pat.bytes [1] << 8) | (pat.bytes [2] << 16) : 0;

    if (pat.len >= 3 && pat.mask [1] != 0 && pat.mask [2] != 0)
    {
      first3 [key3 >> 6] |= 1ULL << (key3 & 63);

      if (pat.len >= 4 && pat.mask [3] != 0)
        by_four  [key3 | (static_cast <uint32_t> (pat.bytes [3]) << 24)].push_back (k);
      else
        by_three [key3].push_back (k);
    }

    else
    {
      if (pat.len >= 2 && pat.mask [1] != 0)
        by_two [pat.bytes [0] | (pat.bytes [1] << 8)].push_back (k);
      else
        by_one [pat.bytes [0]].push_back (k);

      any_short [pat.bytes [0]] = 1;
    }
  }

  const code_s& code = Code ();

  // The pass in pieces, one for each of the thread pool's threads: a piece is where matches
  //   start, the bytes after it are still read to the end of the section
  struct piece_s
  {
    const uint8_t*                        from;
    const uint8_t*                        to;
    const uint8_t*                        end;
    std::vector <std::pair <uint32_t, uint32_t>> hits; // Pattern, match
  };

  SYSTEM_INFO          si = { };
  GetSystemInfo      (&si);

  const size_t ways =
    std::clamp <size_t> (si.dwNumberOfProcessors, 1, 8);

  std::vector <piece_s> pieces;

  for (const auto& [begin, end] : sections)
  {
    const size_t size = static_cast <size_t> (end - begin);
    const size_t step = std::max <size_t> ((size + ways - 1) / ways, 65536);

    for ( size_t at = 0; at < size; at += step )
      pieces.push_back ({ begin + at, begin + std::min (size, at + step), end, { } });
  }

  auto scan_piece = [&](piece_s& piece)
  {
    auto test = [&](const std::vector <uint32_t>& list, const uint8_t* p)
    {
      for ( const uint32_t k : list )
      {
        const pattern_view_s pat (*keys [k]);

        if (p + pat.len <= piece.end && pat.matches (p))
          piece.hits.emplace_back (k, static_cast <uint32_t> (p - code.base));
      }
    };

    const uint8_t* end = piece.end;

    for ( const uint8_t* p = piece.from; p < piece.to; ++p )
    {
      if (p + 3 <= end)
      {
        const uint32_t key3 = p [0] | (p [1] << 8) | (p [2] << 16);

        if (first3 [key3 >> 6] & (1ULL << (key3 & 63)))
        {
          if (p + 4 <= end)
          {
            auto four = by_four.find (key3 | (static_cast <uint32_t> (p [3]) << 24));

            if (four != by_four.end ())
              test (four->second, p);
          }

          auto three = by_three.find (key3);

          if (three != by_three.end ())
            test (three->second, p);
        }
      }

      if (any_short [p [0]])
      {
        test (by_one [p [0]], p);

        if (p + 2 <= end)
          test (by_two [p [0] | (p [1] << 8)], p);
      }
    }
  };

  struct job_s
  {
    decltype (scan_piece)* scan;
    piece_s*               piece;
  };

  std::vector <job_s>    jobs;
  std::vector <PTP_WORK> works;

  jobs.reserve (pieces.size ());

  for (auto& piece : pieces)
  {
    // Under the loader lock no pool thread would start before the wait below ends
    if (SK_FAR_InitLoaderLock)
    {
      scan_piece (piece);
      continue;
    }

    jobs.push_back ({ &scan_piece, &piece });

    PTP_WORK work =
      CreateThreadpoolWork ([](PTP_CALLBACK_INSTANCE, PVOID context, PTP_WORK)
      {
        auto* job = static_cast <job_s *> (context);
        (*job->scan) (*job->piece);
      }, &jobs.back (), nullptr);

    if (work != nullptr)
    {
      SubmitThreadpoolWork (work);
      works.push_back      (work);
    }

    else
      scan_piece (piece); // No pool: here
  }

  for (PTP_WORK work : works)
  {
    WaitForThreadpoolWorkCallbacks (work, FALSE);
    CloseThreadpoolWork            (work);
  }

  // In order: the pieces are, and so is each piece's list
  for (const auto& piece : pieces)
  {
    for (const auto& [k, rva] : piece.hits)
      found [k].push_back (rva);
  }

  return found;
}

std::wstring
CachePath (void)
{
  return std::wstring (SK_GetConfigPath ()) + L"FAR_ScanCache.txt";
}

std::string
PatternText (const key_t& key)
{
  const pattern_view_s pat (key);

  std::string text (pat.code_only ? "" : "image ");
  text.reserve (pat.len * 3 + 6);

  char hex [4];

  for ( size_t i = 0; i < pat.len; ++i )
  {
    if (i != 0)
      text += ' ';

    if (pat.mask [i] == 0)
      text += "??";
    else
    {
      snprintf (hex, sizeof (hex), "%02X", pat.bytes [i]);
      text += hex;
    }
  }

  return text;
}

bool
ParseKey (const char* text, size_t len, key_t& key)
{
  std::vector <uint8_t> bytes, mask;

  const bool code_only =
    ! (len > 6 && strncmp (text, "image ", 6) == 0);

  if (! code_only)
  {
    text += 6;
    len  -= 6;
  }

  for ( size_t i = 0; i < len; )
  {
    if (text [i] == ' ') { ++i; continue; }

    if (i + 1 >= len)
      return false;

    if (text [i] == '?' && text [i + 1] == '?')
    {
      bytes.push_back (0x00);
      mask.push_back  (0x00);
    }

    else
    {
      char  hex [3] = { text [i], text [i + 1], '\0' };
      char* end     = nullptr;

      bytes.push_back (static_cast <uint8_t> (strtoul (hex, &end, 16)));
      mask.push_back  (0xFF);

      if (end != &hex [2])
        return false;
    }

    i += 2;
  }

  if (bytes.empty () || mask [0] == 0)
    return false;

  key = MakeKey (bytes.data (), mask.data (), bytes.size (), code_only);

  return true;
}

// The file, once (the cache's lock is held). Its first scan comes before FAR patches any code
void
Load (void)
{
  cache.loaded = true;

  const code_s& code = Code ();

  FILE* f = _wfopen (CachePath ().c_str (), L"rb");

  if (f == nullptr)
  {
    SK_LOGi0 (L"Scan cache: none yet, every pattern is looked for this time");
    return;
  }

  std::string text;
  char        buf [16384];

  for ( size_t n; (n = fread (buf, 1, sizeof (buf), f)) > 0; )
    text.append (buf, n);

  fclose (f);

  bool   same_game = false;
  size_t line_no   = 0;

  std::vector <key_t> patterns;

  for ( size_t at = 0; at < text.size (); )
  {
    size_t eol = text.find ('\n', at);

    if (eol == std::string::npos)
      eol = text.size ();

    std::string line = text.substr (at, eol - at);
    at = eol + 1;

    while ((! line.empty ()) && (line.back () == '\r' || line.back () == ' '))
      line.pop_back ();

    if (line.empty ())
      continue;

    if (line_no++ == 0)
    {
      if (line != "FAR scan cache 1")
        return;

      continue;
    }

    if (line.rfind ("game ", 0) == 0)
    {
      unsigned long stamp = 0, size = 0, checksum = 0;

      same_game =
        sscanf (line.c_str (), "game %lx %lx %lx", &stamp, &size, &checksum) == 3 &&
          stamp == code.stamp && size == code.size && checksum == code.checksum;

      continue;
    }

    const size_t eq = line.find ('=');

    if (eq == std::string::npos)
      continue;

    key_t key;

    if (! ParseKey (line.c_str (), eq, key))
      continue;

    if (! same_game)
    {
      patterns.push_back (std::move (key));
      continue;
    }

    entry_s entry;

    if (strstr (line.c_str () + eq + 1, "none") != nullptr)
    {
      entry.none    = true;
      entry.checked = true;

      cache.entries.emplace (std::move (key), std::move (entry));
      continue;
    }

    for ( const char* p = line.c_str () + eq + 1; *p != '\0'; )
    {
      char*               end = nullptr;
      const unsigned long rva = strtoul (p, &end, 16);

      if (end == p)
        break;

      entry.rvas.push_back (static_cast <uint32_t> (rva));
      p = end;
    }

    if (! entry.rvas.empty ())
      cache.entries.emplace (std::move (key), std::move (entry));
  }

  if (same_game)
  {
    SK_LOGi0 (L"Scan cache: %zu pattern(s) for this build of the game", cache.entries.size ());
    return;
  }

  // Another build: the patterns all at once, in one pass, before FAR changes any code
  if (! patterns.empty ())
  {
    LARGE_INTEGER start;
    QueryPerformanceCounter (&start);

    for ( const bool code_only : { true, false } )
    {
      std::vector <const key_t*> keys;

      for (const auto& key : patterns)
      {
        if ((key [0] == 'C') == code_only)
          keys.push_back (&key);
      }

      if (keys.empty ())
        continue;

      // A few text patterns in the whole image (26 MB): one by one, they skip most of it
      std::vector <std::vector <uint32_t>> found;

      if (code_only)
        found = ScanMany (keys, code.code);
      else
      {
        for (const key_t* key : keys)
          found.push_back (ScanOne (*key));
      }

      for ( size_t i = 0; i < keys.size (); ++i )
      {
        if (found [i].empty ())
          continue;

        entry_s entry;
        entry.rvas    = std::move (found [i]);
        entry.checked = true;

        cache.entries.emplace (*keys [i], std::move (entry));
      }
    }

    const double ms = MillisecondsSince (start);
    cache.scan_ms  += ms;
    cache.dirty     = true;

    SK_LOGi0 ( L"Scan cache: another build of the game, %zu pattern(s) looked for in one pass in %.1f ms",
                 patterns.size (), ms );
  }
}

// Special K keeps the matches, also between starts (CodeSearch.txt in the game's profile)
uint8_t*
ScanWithSpecialK ( const uint8_t* bytes, const uint8_t* mask, size_t len,
                   const uint8_t* after, uintptr_t align, bool code_only, bool keep_none )
{
  const SK_CodeSearch search =
    { sizeof (SK_CodeSearch), (code_only ? 0 : SK_SEARCH_WHOLE_IMAGE) | (keep_none ? SK_SEARCH_KEEP_NONE : 0),
      nullptr, bytes, mask, static_cast <uint32_t> (len) };

  void*                few [32] = { };
  std::vector <void *> many;
  void**               found    = few;

  uint32_t count =
    SK_PlugIn_API->find_code (&search, few, static_cast <uint32_t> (std::size (few)));

  if (count > std::size (few))
  {
    many.resize (count);
    found = many.data ();
    count = std::min (count, SK_PlugIn_API->find_code (&search, found, count));
  }

  // The first one from 'after', at the alignment
  for ( uint32_t i = 0; i < count; ++i )
  {
    auto* p = static_cast <uint8_t *> (found [i]);

    if (p >= after && reinterpret_cast <uintptr_t> (p) % align == 0)
      return p;
  }

  return nullptr;
}

#ifdef FAR_SCAN_VERIFY
volatile LONG verify_checks     = 0;
volatile LONG verify_mismatches = 0;
#endif

} // namespace


uint8_t*
SK_FAR_ScanCode ( const uint8_t* bytes, const uint8_t* mask, size_t len,
                  const uint8_t* after, uintptr_t align, bool code_only, bool keep_none )
{
  if (bytes == nullptr || len == 0 || (mask != nullptr && mask [0] == 0))
    return nullptr;

  if (align == 0)
      align = 1;

  if (SK_PlugIn_HasCodeServices ())
    return ScanWithSpecialK (bytes, mask, len, after, align, code_only, keep_none);

  const key_t    key  = MakeKey (bytes, mask, len, code_only);
  const code_s&  code = Code ();

  std::vector <uint32_t> rvas;

  AcquireSRWLockExclusive (&cache.lock);

  if (! cache.loaded)
    Load ();

  auto it = cache.entries.find (key);

  if (it != cache.entries.end () && it->second.none)
  {
    ++cache.hits;

    ReleaseSRWLockExclusive (&cache.lock);

    return nullptr;
  }

  if (it != cache.entries.end ())
  {
    entry_s& entry = it->second;

    // Kept from an earlier start: every match must still be one
    if (! entry.checked)
    {
      entry.checked = true;

      const pattern_view_s pat (it->first);

      for ( const uint32_t rva : entry.rvas )
      {
        if (! pat.matches (code.base + rva))
        {
          entry.rvas.clear ();
          break;
        }
      }
    }

    if (! entry.rvas.empty ())
    {
      rvas = entry.rvas;

      ++cache.hits;
    }

    else
      ++cache.rescans;
  }

  else
    ++cache.misses;

  ReleaseSRWLockExclusive (&cache.lock);

  // Not kept: one pass, outside the lock (FAR's threads scan at the same time)
  if (rvas.empty ())
  {
    LARGE_INTEGER start;
    QueryPerformanceCounter (&start);

    rvas = ScanOne (key);

    const double ms = MillisecondsSince (start);

    AcquireSRWLockExclusive (&cache.lock);

    cache.scan_ms += ms;

    // No match is not kept: a pattern FAR looks for is in the game, or about to be patched
    if (! rvas.empty ())
    {
      entry_s& entry = cache.entries [key];
      entry.rvas     = rvas;
      entry.checked  = true;
      cache.dirty    = true;
    }

    else if (keep_none)
    {
      entry_s& entry = cache.entries [key];
      entry.rvas.clear ();
      entry.none     = true;
      entry.checked  = true;
      cache.dirty    = true;
    }

    else
    {
      cache.entries.erase (key);

      SK_LOGi0 (L"No match, %.1f ms: %hs", ms, PatternText (key).c_str ());
    }

    ReleaseSRWLockExclusive (&cache.lock);
  }

#ifdef FAR_SCAN_VERIFY
  // Testing: a kept list against a pass of the code as it is now
  else
  {
    const auto fresh = ScanOne (key);

    if (fresh != rvas)
    {
      SK_LOGi0 ( L"Scan cache MISMATCH: %hs kept %zu, found %zu",
                   PatternText (key).c_str (), rvas.size (), fresh.size () );

      InterlockedIncrement (&verify_mismatches);
    }

    InterlockedIncrement (&verify_checks);
  }
#endif

  // The first match from 'after', at the alignment, whose bytes are still the pattern's
  //   (FAR may have patched one since)
  const pattern_view_s pat (key);

  const uintptr_t from =
    after == nullptr || after < code.base ? 0 : static_cast <uintptr_t> (after - code.base);

  for ( auto rva = std::lower_bound (rvas.begin (), rvas.end (), from); rva != rvas.end (); ++rva )
  {
    uint8_t* p = code.base + *rva;

    if (reinterpret_cast <uintptr_t> (p) % align != 0)
      continue;

    if (pat.matches (p))
      return p;
  }

  return nullptr;
}

void
SK_FAR_ScanCache_Save (const wchar_t* when)
{
  // A reloaded or late copy of FAR sees the game's code after FAR changed it.  (Special K saves its own)
  if (SK_FAR_Reloaded || SK_FAR_LateLoad || SK_PlugIn_HasCodeServices ())
    return;

  AcquireSRWLockExclusive (&cache.lock);

  SK_LOGi0 ( L"Scan cache (%ws): %u kept, %u looked for, %u looked for again, %.1f ms scanning",
               when, cache.hits, cache.misses, cache.rescans, cache.scan_ms );

#ifdef FAR_SCAN_VERIFY
  SK_LOGi0 ( L"Scan cache (%ws): verify, %ld checked, %ld MISMATCH(ES)",
               when, ReadAcquire (&verify_checks), ReadAcquire (&verify_mismatches) );
#endif

  if (! cache.dirty)
  {
    ReleaseSRWLockExclusive (&cache.lock);
    return;
  }

  const code_s& code = Code ();

  std::string text = "FAR scan cache 1\r\n";

  char line [64];
  snprintf (line, sizeof (line), "game %08lX %08lX %08lX\r\n", code.stamp, code.size, code.checksum);
  text += line;

  // In order, so the file changes little between starts
  std::vector <std::pair <std::string, const entry_s*>> sorted;
  sorted.reserve (cache.entries.size ());

  for (const auto& [key, entry] : cache.entries)
    sorted.emplace_back (PatternText (key), &entry);

  std::sort (sorted.begin (), sorted.end (),
    [](const auto& a, const auto& b) { return a.first < b.first; });

  for (const auto& [pattern, entry] : sorted)
  {
    text += pattern;
    text += " =";

    if (entry->none)
      text += " none";

    for ( const uint32_t rva : entry->rvas )
    {
      snprintf (line, sizeof (line), " %X", rva);
      text += line;
    }

    text += "\r\n";
  }

  cache.dirty = false;

  ReleaseSRWLockExclusive (&cache.lock);

  // Written next to it, then moved over it: a start never reads half a file
  const std::wstring path = CachePath ();
  const std::wstring temp = path + L".new";

  FILE* f = _wfopen (temp.c_str (), L"wb");

  if (f == nullptr)
    return;

  const bool ok =
    fwrite (text.data (), 1, text.size (), f) == text.size ();

  fclose (f);

  if (! (ok && MoveFileExW (temp.c_str (), path.c_str (), MOVEFILE_REPLACE_EXISTING)))
    DeleteFileW (temp.c_str ());
}
