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
// NieR:Automata - what the scene runner's robot owns and wears (part of the FAR plug-in)
//
//   The robot changes its weapons and plug-in chips, and buys and has weapons made better, as a player
//     does: button by button through the game's menus.  What it owns, what that is worth and what became
//       of it, it reads from the game's data, the same that a save file holds.
//
//   Weapons:  in the first set the strongest small sword for light attacks, the strongest large sword or
//               spear for heavy ones.
//   Chips:    the menu's own "Automatic", as soon as there are new ones.
//   A trader: recovery items, or whatever weapon of the first set there is the money and the material for.  With too
//               little money for the items it sells ores first.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"RobotGear"
#endif

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace
{
  // Places in the live save image
  constexpr ptrdiff_t image_money   = 0x3056C,
                      image_items   = 0x30570,  // 256 of item_s
                      image_weapons = 0x31D70,  //  80 of weapon_s
                      image_room    = 0x324B8,  // which of the six for more room for chips it has bought, a bit each
                      image_chips   = 0x324BC,  // 300 of chip_s
                      image_set     = 0x386F4;  // 2B's first set: the light weapon, the heavy one

  struct item_s   { int32_t id, flags, count; };
  struct weapon_s { int32_t id, level, unused [2], kills; };
  struct chip_s   { int32_t id, name, type, level, cost, at [3], unused [4]; }; // at: its place in the three sets, or -1

  // What it takes to make a weapon better (the game's table of all of them, 184 bytes each)
  struct upgrade_s
  {
    int32_t model, weapon, level, price;
    struct { int32_t item, count; } parts [5];
    char    name [128];
  };

  static_assert (sizeof (item_s) == 12 && sizeof (weapon_s) == 20 && sizeof (chip_s) == 48 && sizeof (upgrade_s) == 184);

  constexpr uint32_t pad_up = 0x0001, pad_down = 0x0002, pad_left = 0x0004, pad_start = 0x0010, pad_rb = 0x0200, pad_a = 0x1000, pad_b = 0x2000;

  // Every weapon in the order of the game's lists, and the middle of its attack at level 1 (times 1.8, 2.8
  //   and 3.8 at levels 2 to 4): small swords, large swords, spears, combat bracers
  struct known_s { int32_t id; float attack; };

  constexpr known_s known [] =
  {
    { 1003, 175.0f }, { 1013, 125.0f }, { 1020, 200.0f }, { 1040, 160.0f }, { 1030, 167.0f }, { 1050, 175.0f }, { 1060, 175.0f },
    { 1070, 165.0f }, { 1071, 165.0f }, { 1080, 165.0f }, { 1090, 175.0f },
    { 1203, 325.0f }, { 1213, 315.0f }, { 1220, 335.0f }, { 1230, 305.0f }, { 1240, 325.0f }, { 1250, 320.0f }, { 1260, 315.0f },
    { 1261, 315.0f }, { 1270, 315.0f },
    { 1400, 230.0f }, { 1420, 252.0f }, { 1430, 255.0f }, { 1440, 245.0f }, { 1450, 245.0f }, { 1460, 240.0f }, { 1470, 230.0f },
    { 1471, 230.0f }, { 1480, 235.0f },
    { 1640, 157.0f }, { 1630, 140.0f }, { 1610, 145.0f }, { 1600, 140.0f }, { 1620, 135.0f }, { 1621, 135.0f }, { 1650, 135.0f },
    { 1875, 180.0f }, { 1876,  70.0f }, { 1877, 135.0f }
  };

  // The buttons it still has to press, each down for a tenth of a second, and the wait after it
  struct key_s
  {
    uint32_t button = 0;
    float    wait   = 0.0f;
    bool     menu   = false;                    // now the pause menu has to be open
    bool     shot   = false;                    // a picture first
    bool     still  = false;                    // now the world has to stand still: a menu is open
    bool     proof  = false;                    // now the first piece has to be there: or it leaves
  };

  struct
  {
    std::vector <key_s>            keys;
    size_t                         at    = 0;
    double                         until = 0.0, next = 0.0;
    std::function <std::string ()> check;       // ... and what came of it
    std::function <bool ()>        proof;

    bool                           on    = false, leaves = false;
    bool                           quick = false; // it may be in the middle of a fight
    uint64_t                       ticks = 0;
    double                         still = 0.0, left_at = 0.0; // since when the world stands, or it leaves the menu
    double                         moves = 0.0; // ... or the world moves again

    std::map <std::string, int>    tries;       // what did not work, how often
    int                            died = 0;    // how often it died in this run: it takes more along then
    int                            presses = 0; // how often it asked for a menu that stayed shut
    int                            chips = 0;   // how many it had as it last had them sorted
  } hands;

  uint8_t* shop_name = nullptr;                 // the shop that opens, or opened last (32 characters)
  int      price     = 100;                     // what a small recovery item costs: 300 G in the third playthrough

  template <typename T>
  bool
  Peek (const void* at, T& to)
  {
    __try
    {
      memcpy (&to, at, sizeof (T));
      return true;
    }

    __except (EXCEPTION_EXECUTE_HANDLER) { }

    return false;
  }

  bool
  Image (ptrdiff_t at, void* to, size_t size)
  {
    const uint8_t* image = SK_FAR_DebugTools_LiveSave ();

    if (image == nullptr)
      return false;

    __try
    {
      memcpy (to, image + at, size);
      return true;
    }

    __except (EXCEPTION_EXECUTE_HANDLER) { }

    return false;
  }

  template <typename T, size_t n>
  std::vector <T>
  List (ptrdiff_t at)
  {
    std::vector <T> all (n);

    if (! Image (at, all.data (), n * sizeof (T)))
      return { };

    std::erase_if (all, [](const T& t) { return t.id == -1; });
    return all;
  }

  std::vector <weapon_s> Weapons (void) { return List <weapon_s,  80> (image_weapons); }
  std::vector <chip_s>   Chips   (void) { return List <chip_s,   300> (image_chips);   }

  // More room for plug-in chips, as the shop lists it: 8, 8, 8, 8, 16 and 16
  constexpr int room_prices [6] = { 5000, 5000, 10000, 10000, 20000, 20000 };

  uint32_t
  RoomBought (void)
  {
    uint32_t bits = 0;

    return Image (image_room, &bits, sizeof (bits)) ? bits : 0x3F;
  }

  // The first of them it does not have yet, or -1
  int
  NextRoom (uint32_t bought)
  {
    for ( int i = 0 ; i < 6 ; ++i )
      if (! (bought & (1U << i)))
        return i;

    return -1;
  }

  std::pair <int32_t, int32_t>
  Set (void)
  {
    int32_t set [2] = { -1, -1 };
    Image (image_set, set, sizeof (set));

    return { set [0], set [1] };
  }

  float
  Attack (const weapon_s& w)
  {
    constexpr float better [] = { 1.0f, 1.8f, 2.8f, 3.8f };

    const auto k = std::find_if (std::begin (known), std::end (known), [&](const known_s& it) { return it.id == w.id; });

    return k == std::end (known) ? 0.0f : k->attack * better [std::clamp (w.level, 1, 4) - 1];
  }

  // Which line of a list with all its weapons this one is in
  int
  Line (int32_t id)
  {
    const auto own  = Weapons ();
    int        line = 0;

    for ( const auto& k : known )
    {
      if (k.id == id)
        return line;

      line += std::any_of (own.begin (), own.end (), [&](const weapon_s& w) { return w.id == k.id; }) ? 1 : 0;
    }

    return -1;
  }

  const upgrade_s*
  Upgrades (size_t& count)
  {
    static const upgrade_s* all    = nullptr;
    static size_t           n      = 0;
    static bool             looked = false;

    // (Filled as the game starts: looked for by its entry for 2B's first sword, in the exe's data)
    if (! std::exchange (looked, true))
    {
      constexpr int32_t first [] = { 0x30070, 1070, 2 };

      const auto* base = reinterpret_cast <const uint8_t *> (GetModuleHandleW (nullptr));
      const auto* nt   = reinterpret_cast <const IMAGE_NT_HEADERS *> (base + reinterpret_cast <const IMAGE_DOS_HEADER *> (base)->e_lfanew);
      const auto* s    = IMAGE_FIRST_SECTION (nt);

      const auto fits = [](const upgrade_s* u) { upgrade_s c; return Peek (u, c) && c.weapon >= 1000 && c.weapon < 2000 && c.level >= 2 && c.level <= 4 && c.price > 0; };

      for ( int i = 0 ; i < nt->FileHeader.NumberOfSections && all == nullptr ; ++i, ++s )
      {
        if ((s->Characteristics & IMAGE_SCN_MEM_WRITE) == 0 || s->Misc.VirtualSize < sizeof (upgrade_s))
          continue;

        const uint8_t* from = base + s->VirtualAddress;

        __try
        {
          for ( size_t at = 0 ; at + sizeof (upgrade_s) <= s->Misc.VirtualSize ; at += 4 )
          {
            if (memcmp (from + at, first, sizeof (first)) == 0)
            {
              all = reinterpret_cast <const upgrade_s *> (from + at);
              break;
            }
          }
        }

        __except (EXCEPTION_EXECUTE_HANDLER) { }
      }

      if (all != nullptr)
      {
        while (fits (all - 1))
          --all;

        while (fits (all + n))
          ++n;
      }

      SK_LOGi0 (L"The robot's gear: %zu upgrades of weapons @ %p", n, all);
    }

    count = n;
    return all;
  }

  // The weapons of the first set there is everything for to make better, in the order of the list
  std::vector <weapon_s>
  Better (void)
  {
    std::vector <weapon_s> out;

    size_t      n   = 0;
    const auto* all = Upgrades (n);

    const auto [light, heavy] = Set ();

    int                    money = SK_FAR_RobotGear_Money ();
    std::map <int, int>    spent;

    auto own = Weapons ();
    std::erase_if   (own, [&](const weapon_s& w) { return w.id != light && w.id != heavy; });
    std::ranges::sort (own, { }, [](const weapon_s& w) { return Line (w.id); });

    for ( const auto& w : own )
    {
      for ( size_t i = 0 ; i < n ; ++i )
      {
        const auto& u = all [i];

        if (u.weapon != w.id || u.level != w.level + 1 || u.price > money)
          continue;

        const bool has = std::all_of (std::begin (u.parts), std::end (u.parts), [&](const auto& p)
        {
          return p.item <= 0 || SK_FAR_DebugTools_ItemCount (p.item) - spent [p.item] >= p.count;
        });

        if (! has)
          continue;

        for ( const auto& p : u.parts )
          if (p.item > 0)
            spent [p.item] += p.count;

        money -= u.price;
        out.push_back (w);
      }
    }

    return out;
  }

  void
  Times (std::vector <key_s>& keys, uint32_t button, int n, float wait)
  {
    for ( int i = 0 ; i < n ; ++i )
      keys.push_back ({ button, wait });
  }

  void
  Begin (std::vector <key_s> keys, std::function <std::string ()> check)
  {
    hands.keys   = std::move (keys);
    hands.check  = std::move (check);
    hands.proof  = nullptr;
    hands.at     = 0;
    hands.until  = hands.next = 0.0;
    hands.on     = true;
    hands.leaves = false;
    hands.quick  = false;
    hands.still  = hands.left_at = hands.moves = 0.0;
    hands.presses = 0;
  }

  // Into the pause menu and to one of its pages: Map, Quests, Items, Weapons, Skills
  std::vector <key_s>
  Page (int page)
  {
    std::vector <key_s> keys = { { pad_start, 2.0f }, { 0, 0.0f, true } };

    Times (keys, pad_rb, page, 0.6f);
    keys.push_back ({ pad_a, 0.8f });

    return keys;
  }

  // ... or says why not, at most three times
  std::string
  Failed (const std::string& what, const std::string& say)
  {
    return ++hands.tries [what] >= 3 ? say + ", for the third time: leaves it" : say;
  }
}

int
SK_FAR_RobotGear_Money (void)
{
  int32_t money = 0;
  return Image (image_money, &money, sizeof (money)) ? money : 0;
}

namespace
{
  // How many of a material the next level of its weapons takes
  int
  Needs (int item)
  {
    size_t      n   = 0;
    const auto* all = Upgrades (n);

    const auto [light, heavy] = Set ();

    int need = 0, money = SK_FAR_RobotGear_Money ();

    for ( const auto& w : Weapons () )
    {
      if (w.id != light && w.id != heavy)
        continue;

      for ( size_t i = 0 ; i < n ; ++i )
      {
        const auto& u = all [i];

        if (u.weapon != w.id || u.level != w.level + 1 || u.price > money)
          continue;

        money -= u.price;

        for ( const auto& p : u.parts )
          need += p.item == item ? p.count : 0;
      }
    }

    return need;
  }

  // The ores it has no use for, and their line in the shops' lists of what one can sell.  Whatever is used up comes first
  //   there (the items below 500), then copper, iron, silver and gold ore.  (With small recovery items at 100 G they bring 19,
  //     187, 937 and 1,875 G.  In the third playthrough three times that: a robot had 58,000 G in ores, and none to heal with)
  struct sale_s { int item, count, keep, line, brings; };

  std::vector <sale_s>
  Sales (void)
  {
    std::vector <sale_s> out;

    const auto bag  = List <item_s, 256> (image_items);
    int        line = static_cast <int> (std::count_if (bag.begin (), bag.end (), [](const item_s& i) { return i.id >= 0 && i.id < 500 && i.count > 0; }));

    for ( const auto [item, brings] : { std::pair { 600, 19 }, { 601, 187 }, { 602, 937 }, { 603, 1875 } } )
    {
      const int has = SK_FAR_DebugTools_ItemCount (item);

      if (has <= 0)
        continue;

      // (Not a single one: the menu asks for no number then, and the presses for it went wrong)
      if (const int keep = std::min (Needs (item), has); keep < has && has > 1)
        out.push_back ({ item, has, keep, line, brings * price / 100 });

      ++line;
    }

    return out;
  }
}

int
SK_FAR_RobotGear_Purse (void)
{
  int out = SK_FAR_RobotGear_Money ();

  for ( const auto& s : hands.tries ["sell"] < 3 ? Sales () : std::vector <sale_s> { } )
    out += (s.count - s.keep) * s.brings;

  return out;
}

// Small, medium, large and full recovery
int
SK_FAR_RobotGear_Healing (void)
{
  int n = 0;

  for ( int i = 0 ; i < 4 ; ++i )
    n += SK_FAR_DebugTools_ItemCount (i);

  return n;
}

// Auto-Heal worn: its health comes back while nothing hits it.  (Kind 12, in the first set, the one it has sorted)
bool
SK_FAR_RobotGear_HealsItself (void)
{
  const auto chips = Chips ();

  return std::any_of (chips.begin (), chips.end (), [](const chip_s& c) { return c.type == 12 && c.at [0] >= 0; });
}

std::string
SK_FAR_RobotGear_Status (void)
{
  const auto [light, heavy] = Set     ();
  const auto own            = Weapons ();
  const auto chips          = Chips   ();

  std::string out = std::format ("{} G, {} recovery items, {} chips, weapons:", SK_FAR_RobotGear_Money (), SK_FAR_RobotGear_Healing (), chips.size ());

  for ( const auto& w : own )
    out += std::format (" {}{} (level {}, attack {:.0f})", w.id, w.id == light ? " light" : w.id == heavy ? " heavy" : "", w.level, Attack (w));

  const auto better = Better ();

  for ( const auto& w : better )
    out += std::format ("; could have {} made better", w.id);

  return out;
}

// Something hard is ahead, with no trader before it: it buys as if it had died so often already
void
SK_FAR_RobotGear_Prepare (int died)
{
  hands.died = std::max (hands.died, died);
}

void
SK_FAR_RobotGear_Reset (int died)
{
  hands      = { };
  hands.died = died;

  // (rcx = the name's place, r8 = the name: a copy of 32 characters, then the flag that opens the shop)
  static bool looked = false;

  if (! std::exchange (looked, true))
  {
    if (const uint8_t* at = SK_FAR_Input_FindPattern ("Shop name", "BA 20 00 00 00 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 81 0D ?? ?? ?? ?? 00 10 00 00 C6 05"); at != nullptr)
      shop_name = const_cast <uint8_t *> (at) + 12 + *reinterpret_cast <const int32_t *> (at + 8);
  }

  SK_FAR_RobotGear_ShopDone ();
}

// The shop that opened since ShopDone, e.g. shop_RC_Grocery
std::string
SK_FAR_RobotGear_Shop (void)
{
  char name [33] = { };

  if (shop_name == nullptr || ! Peek (shop_name, *reinterpret_cast <std::array <char, 32> *> (name)))
    return { };

  return name;
}

void
SK_FAR_RobotGear_ShopDone (void)
{
  if (shop_name != nullptr)
    *shop_name = 0;
}

bool
SK_FAR_RobotGear_Busy (void)
{
  return hands.on;
}

// Whether to go to a trader, for recovery items or for a weapon.  (near_one: it is there anyway)
bool
SK_FAR_RobotGear_Wants (bool weapons, bool near_one)
{
  if (weapons)
    return hands.tries ["upgrade"] < 3 && ! Better ().empty ();

  // (More each time it died: against A2 in the Forest Castle's throne room 12 were too few)
  //   (And more with money to spare: from the Flooded City on there is no trader for hours, and the giant had to be
  //     fought without any, with 50,000 G in hand)
  //   (With a full purse still more: Eve, three fights after the last trader, took it with 76 of them, and 50,000 G left)
  const int money = SK_FAR_RobotGear_Purse (), more = std::min (hands.died, 8), rich = std::clamp ((money - 10000) / 10000, 0, 8);

  return hands.tries ["buy"] < 3 && SK_FAR_RobotGear_Healing () < (near_one ? 15 + more * 10 + rich * 20 : 6 + more * 3 + rich * 2) && money >= 10 * price;
}

int
SK_FAR_RobotGear_Lacks (int item)
{
  return std::max (Needs (item) - SK_FAR_DebugTools_ItemCount (item), 0);
}

// Room for more plug-in chips: with money to spare after its recovery items, till that trader has none left
bool
SK_FAR_RobotGear_WantsStorage (void)
{
  const int next = NextRoom (RoomBought ());

  return hands.tries ["storage"] < 1 && next >= 0 && SK_FAR_RobotGear_Money () >= std::max (15000, room_prices [next] + 8000) && SK_FAR_RobotGear_Healing () >= 6;
}

void
SK_FAR_RobotGear_Died (void)
{
  hands.died++;

  // (What it was still about to press goes to the screens after a death: it died as it bent over its old body, the
  //   confirm opened the words of the body's message to choose from, and it stayed in them)
  hands.on = false;
}

// Something better to wear than what it has on?  Then it is at it, and Press says what to press
bool
SK_FAR_RobotGear_Change (std::string& say)
{
  if (hands.on)
    return false;

  // (The two sets are 2B's and A2's.  9S has his own)
  const auto player = reinterpret_cast <uintptr_t> (SK_FAR_Game_Player ());

  //   (The chips' sets are everybody's: A2 fought her way up the machines' tower without her two for healing)
  uint32_t id = 0;

  if (player == 0 || ! Peek (reinterpret_cast <const void *> (player + 0x5B8), id) || (id != 0x10000 && id != 0x10100 && id != 0x10200))
    return false;

  const auto own            = Weapons ();
  const auto [light, heavy] = Set     ();

  const auto attack = [&](int32_t id)
  {
    const auto w = std::find_if (own.begin (), own.end (), [&](const weapon_s& it) { return it.id == id; });
    return w == own.end () ? 0.0f : Attack (*w);
  };

  for ( const bool heavily : { false, true } )
  {
    if (id != 0x10000)
      break;

    const int32_t   worn = heavily ? heavy : light;
    const weapon_s* best = nullptr;

    for ( const auto& w : own )
    {
      if (heavily ? w.id < 1200 || w.id >= 1600 : w.id >= 1200)
        continue;

      if (Attack (w) > (best != nullptr ? Attack (*best) : attack (worn) * 1.02f))
        best = &w;
    }

    const std::string what = heavily ? "heavy" : "light";

    if (best == nullptr || best->id == worn || hands.tries [what] >= 3)
      continue;

    // Weapons, the first set, its light or heavy attack, all weapons, bare fists and then the weapons
    auto keys = Page (3);

    keys.insert (keys.end (), { { pad_down, 0.4f }, { pad_a, 1.0f } });
    Times       (keys, pad_down, heavily ? 1 : 0, 0.4f);
    keys.insert (keys.end (), { { pad_a, 1.0f }, { pad_a, 1.2f } });
    Times       (keys, pad_down, Line (best->id) + 1, 0.3f);
    keys.insert (keys.end (), { { pad_a, 0.9f }, { pad_a, 1.0f } });

    const int32_t which = best->id;
    const float   power = Attack (*best);

    say = std::format ("takes weapon {} (attack {:.0f}) for its {} attacks, in place of {} ({:.0f})", which, power, what, worn, attack (worn));

    Begin (std::move (keys), [=]() -> std::string
    {
      const auto [l, h] = Set ();
      const int  now    = heavily ? h : l;

      return now == which ? std::format ("has weapon {} for its {} attacks now", which, what) :
                            Failed (what, std::format ("did not get weapon {} for its {} attacks, it has {}", which, what, now));
    });

    return true;
  }

  // Chips: those that came since it last had them sorted.  (The first 290 kinds: attack, defence, support,
  //   hacking.  The rest are the displays and the system's own.  Those and 236 it has from the start, 248 to
  //     252 came with the game's extras)
  const auto chips = Chips ();
  const int  count = static_cast <int> (std::count_if (chips.begin (), chips.end (), [](const chip_s& c) { return c.id < 290 && c.id != 236 && (c.id < 248 || c.id > 252); }));

  // (Not for one or two: each time is 14 s in the menu)
  if (count > hands.chips + (hands.chips == 0 ? 0 : 3) && hands.tries ["chips"] < 3)
  {
    // Skills, plug-in chips, the active set, Automatic, Balance Focus, yes
    auto keys = Page (4);

    keys.insert (keys.end (), { { pad_down, 0.4f }, { pad_a, 1.0f }, { pad_a, 0.9f }, { pad_down, 0.4f }, { pad_a, 1.2f } });

    // ... or the third, Defense Focus, once it has a good Auto-Heal chip (type 12): only that one wears it.  +3 and +4 heal
    //   8.4 % of its health a second, six seconds after a hit.  (Its attack is the same with both)
    const bool heals = std::any_of (chips.begin (), chips.end (), [](const chip_s& c) { return c.type == 12 && c.level >= 2; });

    if (heals)
      Times (keys, pad_down, 2, 0.4f);

    keys.insert (keys.end (), { { pad_a, 1.2f }, { pad_left, 0.4f }, { pad_a, 1.4f } });

    const auto worn = [](const std::vector <chip_s>& all)
    {
      std::array <int, 3> n = { };

      for ( const auto& c : all )
        for ( int i = 0 ; i < 3 ; ++i )
          n [i] += c.at [i] >= 0 ? 1 : 0;

      return n;
    };

    const auto before = worn (chips);

    say         = std::format ("has {} plug-in chips it has not sorted yet: lets the menu choose{}", count - hands.chips, heals ? ", for defence" : "");
    hands.chips = count;

    Begin (std::move (keys), [=]() -> std::string
    {
      const auto now = worn (Chips ());

      return now != before ? std::format ("its chip sets have {}, {} and {} chips now, they had {}, {} and {}", now [0], now [1], now [2], before [0], before [1], before [2]) :
                             std::string ("its chip sets have as many chips as before");
    });

    return true;
  }

  return false;
}

// Beside the player's old body: its button, "Retrieve" (picked already), and "Yes" to wearing the chips again
void
SK_FAR_RobotGear_Body (void)
{
  if (hands.on)
    return;

  std::vector <key_s> keys = { { pad_b, 1.2f }, { 0, 0.0f, false, false, true }, { pad_a, 1.6f }, { 0, 0.0f, false, false, true }, { pad_left, 0.4f }, { pad_a, 0.8f } };

  Begin (std::move (keys), [] { return std::string ("has its chips back from its old body"); });

  hands.quick = true;
}

// At an access point: its button, Transport (below Quick Save), the first place on the list after the ones to skip, and "Yes"
void
SK_FAR_RobotGear_Transport (int skip)
{
  if (hands.on)
    return;

  std::vector <key_s> keys = { { pad_b, 2.0f }, { 0, 0.0f, false, false, true }, { pad_down, 0.6f }, { pad_a, 2.0f }, { 0, 0.0f, false, true },
                               { pad_a, 1.2f }, { pad_left, 0.4f }, { pad_a, 1.5f } };

  keys.insert (keys.end () - 3, static_cast <size_t> (skip), { pad_down, 0.6f });

  Begin (std::move (keys), [] { return std::string ("has asked for the transport"); });

  hands.quick = true;
}

// At an access point: its button, Inbox (the third), 2B's own if the game asks whose, and the newest mail
//   (With Chapter Select below it: up twice, from Quick Save round the end.  Early in the story there is no Transport)
void
SK_FAR_RobotGear_Inbox (const std::string& mail, bool chapters, int nth, int whose)
{
  if (hands.on)
    return;

  const uint32_t      step = chapters ? pad_up : pad_down;
  std::vector <key_s> keys = { { pad_b, 2.0f }, { 0, 0.0f, false, false, true }, { step, 0.6f }, { step, 0.6f }, { pad_a, 2.0f } };

  // (2B's, 9S's, A2's)
  for ( int i = 0 ; i < whose ; ++i )
    keys.push_back ({ pad_down, 0.4f });

  keys.push_back ({ pad_a, 1.5f });

  // (Newer ones above it, read or not)
  for ( int i = 0 ; i < nth ; ++i )
    keys.push_back ({ pad_down, 0.4f });

  keys.push_back ({ pad_a, 2.0f, false, true });

  Begin (std::move (keys), [=]
  {
    return std::format ("{} the mail \"{}\"", SK_FAR_DebugTools_HasToken ((mail + "/OPEN").c_str ()) == 1 ? "has read" : "has not read", mail);
  });

  hands.quick = true;
}

// In a trader's shop, which has just opened: what it buys there.  It leaves again in any case
void
SK_FAR_RobotGear_Trade (const std::string& shop, std::string& say)
{
  std::vector <key_s> keys;

  // Buy, and the first two lines: small recovery, medium recovery
  //   (Devola and Popola's list has swords, salves and chips, and nothing to heal with)
  if (shop.find ("Grocery") != std::string::npos && shop.find ("_DP_") == std::string::npos && SK_FAR_RobotGear_Wants (false, true))
  {
    const int money = SK_FAR_RobotGear_Money (), small_had = SK_FAR_DebugTools_ItemCount (0), medium_had = SK_FAR_DebugTools_ItemCount (1);

    // (100 and 200 G, as long as no weapon makes it cheaper, or three times that.  Two thirds of the money at most)
    const int purse    = SK_FAR_RobotGear_Purse (), more = std::min (hands.died, 8), rich = std::clamp ((purse - 10000) / 10000, 0, 8);
    const int small_most = std::min (15 + more * 5 + rich * 8, 95), medium_most = std::min (8 + more * 6 + rich * 8, 95);
    const int small_n  = std::clamp (std::min (small_most  - small_had,  money / 3 / price),       0, small_most);
    const int medium_n = std::clamp (std::min (medium_most - medium_had, money / 3 / (2 * price)), 0, medium_most);

    // Too little for that: it sells ores, and comes back
    if (const int costs = (std::max (small_most - small_had, 0) + 2 * std::max (medium_most - medium_had, 0)) * price;
          costs * 3 / 2 > money && purse - money >= 10 * price)
    {
      const auto sales = Sales ();
      int        at    = 0;

      say = std::format ("is in the shop {} with {} G, {} small and {} medium recovery items: sells", shop, money, small_had, medium_had);

      // Sell, the line, the number (one less than one is all of them), yes.  From the last line up: one that is sold out is gone
      keys.insert (keys.end (), { { pad_down, 0.5f }, { pad_a, 1.5f } });

      for ( auto s = sales.rbegin () ; s != sales.rend () ; ++s )
      {
        Times       (keys, s->line > at ? pad_down : pad_up, std::abs (s->line - at), 0.15f);
        keys.insert (keys.end (), { { .wait = 0.3f, .shot = s == sales.rbegin () }, { pad_a, 1.0f } });
        Times       (keys, pad_down, 1 + s->keep, 0.2f);
        keys.insert (keys.end (), { { pad_a, 1.0f }, { pad_left, 0.4f }, { pad_a, 1.4f } });

        // (After the first one: the right line?)
        if (s == sales.rbegin ())
          keys.push_back ({ .proof = true });

        at   = s->line;
        say += std::format ("{} {} of {} (item {})", s == sales.rbegin () ? "" : ",", s->count - s->keep, s->count, s->item);
      }

      const sale_s first = sales.back ();

      Begin (std::move (keys), [=]() -> std::string
      {
        const int got = SK_FAR_RobotGear_Money () - money;

        return got > 0 && SK_FAR_DebugTools_ItemCount (first.item) <= first.keep ? std::format ("sold ores for {} G, has {} G", got, money + got) :
                 Failed ("sell", std::format ("sold something else for {} G", got));
      });

      hands.proof = [=] { return SK_FAR_DebugTools_ItemCount (first.item) <= first.keep; };

      return;
    }

    // (Elsewhere the list may start with something else.  The Amusement Park's: copper ore, iron ore, crystal,
    //   seeds.  It had bought 11 and 4 of those for 2,550 G.  So one piece first, to see what it is)
    const bool known_list = shop.find ("_RC_") != std::string::npos;

    keys.push_back ({ pad_a, 1.2f });

    const auto line = [&](int n)
    {
      if (n > 0)
      {
        keys.push_back ({ pad_a, 1.0f });
        Times          (keys, pad_up, n - 1, 0.2f);
        keys.insert    (keys.end (), { { pad_a, 1.0f }, { pad_left, 0.4f }, { pad_a, 1.4f } });
      }
    };

    if (! known_list && small_n > 0)
    {
      line           (1);
      keys.push_back ({ .proof = true });
    }

    line (known_list ? small_n : small_n - 1);
    keys.push_back ({ pad_down, 0.4f });
    line (medium_n);

    // (A picture of a list it doesn't know)
    if (! known_list)
      keys [1].shot = true;

    say = std::format ("is in the shop {} with {} G, {} small and {} medium recovery items: buys {} and {}", shop, money, small_had, medium_had, small_n, medium_n);

    Begin (std::move (keys), [=]() -> std::string
    {
      const int left = SK_FAR_RobotGear_Money (), s = SK_FAR_DebugTools_ItemCount (0) - small_had, m = SK_FAR_DebugTools_ItemCount (1) - medium_had;

      if (s >= 0 && m >= 0 && s + m > 0)
        price = std::clamp ((money - left) / (s + 2 * m), 50, 1000);

      return s + m > 0 ? std::format ("bought {} small and {} medium recovery items for {} G, {} G left", s, m, money - left, left) :
                         Failed ("buy", "bought nothing it wanted, " + std::to_string (money - left) + " G gone");
    });

    hands.proof = [=] { return SK_FAR_DebugTools_ItemCount (0) > small_had; };

    return;
  }

  // Upgrade, and the weapons in the list
  if (shop.find ("Smith") != std::string::npos && SK_FAR_RobotGear_Wants (true, true))
  {
    const auto better = Better ();
    const int  money  = SK_FAR_RobotGear_Money ();
    int        at     = 0;

    keys.insert (keys.end (), { { pad_down, 0.4f }, { pad_a, 1.2f } });
    say = std::format ("is in the shop {} with {} G: has made better", shop, money);

    for ( const auto& w : better )
    {
      const int line = Line (w.id);

      Times       (keys, pad_down, line - at, 0.3f);
      keys.insert (keys.end (), { { pad_a, 1.0f }, { pad_left, 0.4f }, { pad_a, 2.5f } });

      at   = line;
      say += std::format (" weapon {} (level {}, attack {:.0f})", w.id, w.level, Attack (w));
    }

    Begin (std::move (keys), [=]() -> std::string
    {
      std::string out;

      for ( const auto& now : Weapons () )
      {
        const auto was = std::find_if (better.begin (), better.end (), [&](const weapon_s& w) { return w.id == now.id; });

        if (was != better.end () && now.level > was->level)
          out += std::format (" {} (level {}, attack {:.0f})", now.id, now.level, Attack (now));
      }

      return out.empty () ? Failed ("upgrade", "no weapon got better") : std::format ("made better:{}, for {} G", out, money - SK_FAR_RobotGear_Money ());
    });

    return;
  }

  // Buy, and below the seven Pod programs what makes room for more plug-in chips: 8 more for 5,000 G twice, 8 more for
  //   10,000 G twice, 16 more for 20,000 G twice.  (What it has already stays on the list, and can't be bought.  Without
  //     it 18 of the 40 are the displays, and Balance Focus wears two or three chips of the 48 the robot has.  It counted
  //       those it had into what it could pay for, and went away from there with 37,566 G and none of the other three)
  if (shop.find ("Upgrade") != std::string::npos && SK_FAR_RobotGear_WantsStorage ())
  {
    const int      money  = SK_FAR_RobotGear_Money ();
    const uint32_t bought = RoomBought ();
    int            left   = money - 8000, line = 0;

    keys.push_back ({ pad_a, 1.2f });
    Times          (keys, pad_down, 7, 0.3f);

    for ( int i = NextRoom (bought) ; i >= 0 && i < 6 && left >= room_prices [i] ; ++i )
    {
      if (bought & (1U << i))
        continue;

      Times       (keys, pad_down, i - line, 0.4f);
      keys.insert (keys.end (), { { pad_a, 1.0f }, { pad_left, 0.4f }, { pad_a, 1.4f } });

      left -= room_prices [i];
      line  = i;
    }

    say = std::format ("is in the shop {} with {} G: buys room for more plug-in chips", shop, money);

    Begin (std::move (keys), [=]() -> std::string
    {
      const int spent = money - SK_FAR_RobotGear_Money ();

      if (spent <= 0)
      {
        hands.tries ["storage"]++;
        return "bought no room for more plug-in chips";
      }

      // (The menu chooses again)
      hands.chips = 0;

      return std::format ("bought room for more plug-in chips for {} G, {} G left", spent, money - spent);
    });

    return;
  }

  say = std::format ("is in the shop {} and needs nothing there: leaves", shop);
  Begin ({ }, [] { return std::string (); });
}

// Its presses, frame by frame: true as long as it is at it.  Then it leaves the menus, until the world moves
bool
SK_FAR_RobotGear_Press (double now, uint32_t& buttons, std::string& say)
{
  if (! hands.on)
    return false;

  if (const uint64_t ticks = SK_FAR_DebugTools_TimeSteps (); ticks != hands.ticks || hands.still == 0.0)
  {
    hands.ticks = ticks;
    hands.still = now;
  }

  if (! hands.leaves)
  {
    if (now < hands.until)
    {
      buttons |= hands.keys [hands.at - 1].button;
      return true;
    }

    if (now < hands.next)
      return true;

    if (hands.at < hands.keys.size ())
    {
      const auto& key = hands.keys [hands.at++];

      if (key.menu)
      {
        const auto& g = SK_FAR_Game_Globals ();

        if (g.pause_phase == nullptr || *g.pause_phase != 2)
        {
          say            = std::format ("the pause menu did not open (pause phase {})", g.pause_phase != nullptr ? *g.pause_phase : 0u);
          hands.leaves   = true;
          hands.left_at  = now;
          hands.next     = now + 0.5;
        }

        return true;
      }

      if (key.still)
      {
        // (Pressed again when nothing came of it: right after another window it is lost now and then)
        if (now - hands.still < 0.3 && hands.at < 3 && hands.presses < 3)
        {
          hands.presses++;
          hands.at   = 0;
          hands.next = now + 0.7;
        }

        else if (now - hands.still < 0.3)
        {
          say            = hands.at < 3 ? "its menu did not open" : hands.check ? hands.check () : std::string ();
          hands.leaves   = true;
          hands.left_at  = now;
          hands.next     = now + 0.3;
        }

        return true;
      }

      if (key.proof)
      {
        if (hands.proof && ! hands.proof ())
        {
          say           = hands.check ? hands.check () : std::string ();
          hands.leaves  = true;
          hands.left_at = now;
          hands.next    = now + 0.3;
        }

        return true;
      }

      if (key.shot)
        SK::SteamAPI::TakeScreenshot (SK_ScreenshotStage::BeforeOSD, false);

      hands.until = now + 0.1;
      hands.next  = hands.until + key.wait;
      buttons    |= key.button;

      return true;
    }

    say           = hands.check ? hands.check () : std::string ();

    // (What the shop looks like then)
    if (say.starts_with ("bought nothing") || say.starts_with ("no weapon"))
      SK::SteamAPI::TakeScreenshot (SK_ScreenshotStage::BeforeOSD, false);

    hands.leaves  = true;
    hands.left_at = now;
    hands.next    = now + 0.3;

    return true;
  }

  // Out: cancel, again and again, as long as the world stands still
  if (now < hands.until)
    buttons |= pad_b;

  else if (now > hands.next && now - hands.still > 0.5)
  {
    hands.until = now + 0.1;
    hands.next  = now + 0.9;
    buttons    |= pad_b;
  }

  // (... for a whole second)
  if (now - hands.still > 0.1)
    hands.moves = 0.0;

  else if (hands.moves == 0.0)
    hands.moves = now;

  if ((now - hands.left_at > (hands.quick ? 0.3 : 1.5) && hands.moves != 0.0 && now - hands.moves > (hands.quick ? 0.2 : 1.0)) || now - hands.left_at > 30.0)
    hands.on = false;

  return hands.on;
}
