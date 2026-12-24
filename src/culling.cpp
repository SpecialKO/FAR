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
// NieR:Automata - level of detail and manual culling (part of the FAR plug-in)
//
//   How far objects keep their detailed models, and the game's manual culling: the map
//     models it hides by hand-made lists, which FAR can draw instead. Overrides are kept in
//       FAR_Culling.ini (LodMod's lists can be imported), with a window and console commands
//         to find and change them.
//

#include <SpecialK/stdafx.h>

#include "game.h"

// 2021+ code: the game computes an object's size on screen, radius / distance, clamped to
//   [min, 1], and picks the first LOD whose threshold that size reaches. FAR jumps from the
//     9 bytes divss xmm1,xmm0 | maxss xmm1,xmm8 to a copy that multiplies the size by
//       __FAR_LODDistanceScale in between, so each LOD switches that much further away.
//
//  Installed like the shadow caster check: a 2-byte jmp past both instructions first (the size
//    is then the radius, clamped to 1: the most detailed LOD for that frame), then a frame later
//      the rest of a 5-byte jump to the copy and nops, then the jump's first 2 bytes.
void
SK_FAR_InstallLODDistance (void)
{
  BYTE* pCode = game_state.pLODDistance;

  static constexpr size_t code_len = 9;

  static BYTE* pCopy = nullptr;

  if (game_state.lod_dist_stage == 0)
  {
    // Code on the first page, the multiplier on the second (writable) one
    pCopy = SK_FAR_AllocNear (pCode, 8192);

    if (pCopy == nullptr)
    {
      game_state.pLODDistance = nullptr;
      return;
    }

    __FAR_LODDistanceScale  = reinterpret_cast <volatile float *> (pCopy + 4096);
   *__FAR_LODDistanceScale  = static_cast <float> (__FAR_LODDistance) / 100.0f;

    BYTE* p = pCopy;

    auto emit = [&](std::initializer_list <BYTE> bytes) { for (BYTE b : bytes) *p++ = b; };
    auto rel  = [&](const volatile void* to)            { const int32_t r = static_cast <int32_t> (
                                                            reinterpret_cast <intptr_t> (to) -
                                                            reinterpret_cast <intptr_t> (p + 4));
                                                          memcpy (p, &r, 4); p += 4; };

    emit ({ 0xF3, 0x0F, 0x5E, 0xC8 });                     // divss xmm1,xmm0
    emit ({ 0xF3, 0x0F, 0x59, 0x0D });                     // mulss xmm1,[__FAR_LODDistanceScale]
    rel  (__FAR_LODDistanceScale);
    emit ({ 0xF3, 0x41, 0x0F, 0x5F, 0xC8 });               // maxss xmm1,xmm8
    emit ({ 0xE9 }); rel (pCode + code_len);               // jmp   past them

    DWORD dwOldProt = 0;

    VirtualProtect (pCopy, 4096, PAGE_EXECUTE_READ, &dwOldProt);
    VirtualProtect (pCopy + 4096, 4096, PAGE_READWRITE, &dwOldProt);
    FlushInstructionCache (GetCurrentProcess (), pCopy, 4096);

    if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
    {
      game_state.pLODDistance = nullptr;
      return;
    }

    // jmp +7 (past both)
    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), static_cast <SHORT> (0x07EB));
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);

    game_state.lod_dist_stage = 1;
  }

  else if (game_state.lod_dist_stage == 1)
  {
    DWORD dwOldProt = 0;

    if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
      return;

    // jmp rel32 to the copy, then 4 nops
    const int32_t rel =
      static_cast <int32_t> (reinterpret_cast <intptr_t> (pCopy) -
                             reinterpret_cast <intptr_t> (pCode + 5));

    BYTE jump [code_len] = { 0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90, 0x90 };
    memcpy (jump + 1, &rel, sizeof (rel));

    memcpy (pCode + 2, jump + 2, code_len - 2);
    FlushInstructionCache (GetCurrentProcess (), pCode, code_len);

    SHORT head = 0;
    memcpy (&head, jump, sizeof (head));

    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), head);
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);

    game_state.lod_dist_stage = 2;

    dll_log->Log ( L"[ FARState ]  LOD size on screen at %08zX now jumps to %p",
                     reinterpret_cast <uintptr_t> (pCode) - game_state.uiBaseAddr, pCopy );
  }
}


// Manual culling (2021+ code): LodMod's DisableManualCulling, with its culling lists.
//
//  Map data holds trigger volumes, each with a list of models (area id + name) to hide while
//    the camera is inside it. These lists are how the game hides geometry of places that
//      overlap in space, but they also hide far more than needed, which shows as pop-in.
//
//  Every frame, the culling update picks the volume the camera is in; when it changes, it sets
//    a "changed" flag and every map model asks ShouldBeCulled (area, name) again (1 = hide).
//      ShouldBeCulled sets a "done" flag, which clears the "changed" flag on the next update.
//
//   ShouldBeCulled: mov [rsp+8],rbx | mov [rsp+10h],rsi | push rdi | sub rsp,20h |
//     cmp dword ptr [transition],0 | mov rdi,rdx | mov esi,ecx | mov dword ptr [done],1 | je
//
//   The "changed" flag is the dword before [transition] in every 2021+ build.
//
//  Area ids: a model's area (ecx) is digit-coded, 0x11617 = stage 1, map cell 16,17 (decimal
//    digits). LodMod's player area is the low bytes of the two ints of the current map cell,
//      in raw hex (0x0f13 = cell 15,19), as its [HardFilteredModels] lists them.
//
//   Current cell: je | cmp [cell_x],edi | jne | cmp [cell_z],ebx | jne | mov edx,ebp | mov [...],edx
//
//  Off, as LodMod does: simple models (names with low, lod, dummy, distant or far, except nolow
//    without far) and [SoftFilteredModels] still ask the game; every other model is drawn.
//    [HardFilteredModels] models are always hidden in their player area.
//      LodMod.ini format: model_name = model_area   (soft)
//                         0x<model area>_<model_name> = player_area   (hard)
//
//  FAR's overrides (FAR_Culling.ini) draw or hide a model, or leave it to the game, in one of the
//    game's culling triggers (the volume the camera is in, where the game itself decides), in a
//      map cell (173 m, as LodMod's hard list), or everywhere. They win over LodMod's lists:
//        [Trigger 0x<area>:<index>] / [Cell 0x<player area>] / [Everywhere]
//          0x<model area>_<model_name> = draw | hide | game
//    Debug Tools > Game > Manual Culling lists every model checked in the current place with
//      the game's answer and FAR's (FAR asks the game too); its Draw checkboxes, and
//        FAR.Debug culling, write this file. Blink flips one model to find it on screen, and
//          marks it there (its box, name and distance, or an arrow at the screen edge).
//
//  Where a model is: each map block is an entity (MapInstance) whose meshes are the models.
//    Block: +50 world position, [+3A0] meshes (0x70 each, count +3A8; +20 box centre and +30
//      half size, block-local), [+8D0] culling entries (0x18 each, count +8D8; +8 the name
//        ShouldBeCulled gets). Entry i is mesh i. Found by the name pointer, in the entity table.
//
//   Blocks come in two layers, told apart by +668 (area): 1xxxx / 3xxxx are the near detail,
//     one per hex cell (the camera's and its 6 neighbours, 173.2 m apart); 4xxxx are the far
//       versions, one per group of 7 cells (458 m apart), covering everything further. The same
//         model is in both, at the same place, under its own name pointer; both ask ShouldBeCulled.
//
//   Entity lookup: mov edx,[rcx] | test edx,edx | je | mov eax,edx | sar eax,8 | movzx ecx,ax |
//     cmp ecx,[capacity] | jae | shl rcx,4 | add rcx,[table] | ...   (entry: handle, info*;
//       info +08 name, +2C & 3 = dead, +60 object)
//   Camera: sub rsp,38h | mov rax,[camera] | (mov r10,rcx |) mov [rsp+20h],rax | lea r9,[rax+40h] |
//     lea r8,[rax+258h] | call   (camera: view +0, view * projection +80, inverse view +C0)
//
//   Trigger store in the culling update: mov [area],r14d | mov [index],r15w | mov [table],r12 |
//     mov [changed],edx   (index FFFFh: no trigger)
using SK_FAR_ShouldBeCulled_pfn = int (*)(uint32_t area, const char* name);

static SK_FAR_ShouldBeCulled_pfn SK_FAR_ShouldBeCulled_Original = nullptr;

// An override in FAR_Culling.ini: Auto = none (the rules decide), Game = the game decides
enum class far_cull_act_e   : uint8_t { Auto, Draw, Hide, Game };
enum class far_cull_scope_e : uint8_t { Trigger, Cell, Everywhere };

// What decided a model, in the order FAR asks
enum class far_cull_src_e   : uint8_t {
  Trigger, Cell, Everywhere, // FAR_Culling.ini, by scope
  Hard,                      // LodMod.ini [HardFilteredModels]: hidden in a map cell
  Camp,                      // the Resistance Camp's stand-in, hidden while the camp is loaded
  StandIn,                   // a distant stand-in: the game decides
  Soft,                      // LodMod.ini [SoftFilteredModels]: the game decides
  Rule                       // anything else: drawn
};

using far_cull_list_t = std::unordered_map <std::string, far_cull_act_e>; // "0x1617_name" -> action

static struct far_culling_s {
  volatile LONG*  pChanged   = nullptr;
  volatile LONG*  pDone      = nullptr;
  const int32_t*  pCell      = nullptr; // x, z
  const uint32_t* pTrigArea  = nullptr;
  const uint16_t* pTrigIndex = nullptr;
  uint8_t* const* ppCamera   = nullptr;
  const uint32_t* pEntityCap = nullptr;
  uint8_t* const* ppEntities = nullptr;

  SRWLOCK         lock       = SRWLOCK_INIT;
  std::unordered_map <int, std::vector <std::string>> soft; // model area -> names
  std::unordered_map <int, std::vector <std::string>> hard; // player area -> "0x1617_name"
  std::wstring    list_file;
  size_t          soft_count = 0,
                  hard_count = 0;

  // FAR_Culling.ini
  std::unordered_map <uint64_t, far_cull_list_t> by_trigger; // (area << 16) | index
  std::unordered_map <int,      far_cull_list_t> by_cell;    // LodMod's player area
  far_cull_list_t                                everywhere;
  std::wstring                                   far_file;

  // Blink: one model drawn and hidden in turn, to find it on screen
  std::string     blink_key;
  const char*     blink_name  = nullptr; // the game's, to find the model
  bool            blink_phase = false;
  DWORD           blink_next  = 0,
                  blink_end   = 0,
                  blink_find  = 0;       // next try to find it
  bool            blink_found = false;
  float           blink_center [3] = { },
                  blink_half   [3] = { };

  // Every model checked in the current place (trigger, or map cell outside of triggers)
  struct model_s {
    std::string    key;  // "0x1617_name", lower case
    std::string    name; // as the game names it
    const char*    game_name; // the game's own string, which identifies the model
    far_cull_act_e act;  // what src says: Draw, Hide or Game
    far_cull_src_e src;
    bool           game; // the game hides it
    bool           hide; // FAR hides it (Blink aside)
  };

  SRWLOCK               seen_lock  = SRWLOCK_INIT;
  uint64_t              seen_place = UINT64_MAX;
  std::vector <model_s> seen;

  int             last_cell  = -2;

  bool            log        = false;

  // Notes on FAR_Culling.ini entries ("key = draw ; note"), by "<section>\n<key>"
  std::unordered_map <std::string, std::string> notes;

  // The model the mouse is over in the window, marked like Blink's
  std::string     hover_key;
  const char*     hover_name = nullptr;
  DWORD           hover_time = 0;

  // The loaded map blocks, read every 0.5 s: model boxes by the game's name pointer, and each block
  struct box_s   { float center [3], half [3]; uint32_t block; }; // block: its map block's area
  struct block_s { uint32_t area; float pos [3]; int models; };

  SRWLOCK         box_lock    = SRWLOCK_INIT;
  std::unordered_map <const char*, box_s> boxes;
  std::vector <block_s> blocks;
  DWORD           boxes_next  = 0;
  volatile LONG   camp_loaded = 0; // the Resistance Camp's block (area 1420)
} far_culling;

static int
SK_FAR_GetCullingPlayerArea (void)
{
  if (far_culling.pCell == nullptr)
    return -1;

  return ( static_cast <uint8_t> (far_culling.pCell [0]) << 8 ) |
           static_cast <uint8_t> (far_culling.pCell [1]);
}

// (area << 16) | index of the game's culling trigger the camera is in, UINT64_MAX if none
static uint64_t
SK_FAR_GetCullingTrigger (void)
{
  if (far_culling.pTrigArea == nullptr || far_culling.pTrigIndex == nullptr)
    return UINT64_MAX;

  const uint16_t index = *far_culling.pTrigIndex;

  if (index == 0xFFFF)
    return UINT64_MAX;

  return ( static_cast <uint64_t> (*far_culling.pTrigArea) << 16 ) | index;
}

// The trigger, or the map cell outside of triggers (top bits set)
static uint64_t
SK_FAR_GetCullingPlace (void)
{
  const uint64_t trig = SK_FAR_GetCullingTrigger ();

  return trig != UINT64_MAX ? trig
                            : 0xFFFF000000000000ULL | static_cast <uint16_t> (SK_FAR_GetCullingPlayerArea ());
}

// Next frame, every map model asks ShouldBeCulled again
void
SK_FAR_RecheckCulling (void)
{
  if (far_culling.pChanged == nullptr)
    return;

  InterlockedExchange (far_culling.pDone,    0);
  InterlockedExchange (far_culling.pChanged, 1);
}

static const char*
SK_FAR_CullingActName (far_cull_act_e act)
{
  switch (act)
  {
    case far_cull_act_e::Draw: return "draw";
    case far_cull_act_e::Hide: return "hide";
    case far_cull_act_e::Game: return "game";
    default:                   return "auto";
  }
}

static const char*
SK_FAR_CullingScopeName (far_cull_scope_e scope)
{
  switch (scope)
  {
    case far_cull_scope_e::Trigger: return "in this trigger";
    case far_cull_scope_e::Cell:    return "in this map cell";
    default:                        return "everywhere";
  }
}

static size_t
SK_FAR_CountCullingOverrides (void) // lock held
{
  size_t count = far_culling.everywhere.size ();

  for (const auto& [_, list] : far_culling.by_trigger) count += list.size ();
  for (const auto& [_, list] : far_culling.by_cell)    count += list.size ();

  return count;
}

// "0x1617_name" in lower case, as the lists hold them
static std::string
SK_FAR_CullingKey (int area, const char* name)
{
  std::string key = std::format ("0x{:04x}_{}", area & 0xFFFF, name);

  std::transform (key.begin (), key.end (), key.begin (),
                    [](unsigned char c) { return static_cast <char> (std::tolower (c)); });

  return key;
}

// A FAR_Culling.ini section: "Everywhere", "Cell 0x0c12", "Trigger 0x200:46"
static std::string
SK_FAR_CullingSectionName (far_cull_scope_e scope, uint64_t id)
{
  switch (scope)
  {
    case far_cull_scope_e::Trigger: return std::format ("Trigger 0x{:x}:{}", id >> 16, id & 0xFFFF);
    case far_cull_scope_e::Cell:    return std::format ("Cell 0x{:04x}", id & 0xFFFF);
    default:                        return "Everywhere";
  }
}

static void
SK_FAR_LoadCullingLists (void)
{
  std::vector <std::wstring> paths;

  const std::wstring documents = SK_GetDocumentsDir ();

  paths.emplace_back (std::wstring (SK_GetConfigPath ()) + L"LodMod.ini");
  paths.emplace_back (std::wstring (SK_GetHostPath   ()) + L"\\LodMod.ini");
  paths.emplace_back (documents + L"\\My Games\\NieR_Automata\\LodMod.ini");
  paths.emplace_back (documents + L"\\My Games\\NieR_Automata_PC\\LodMod.ini");

  std::unordered_map <int, std::vector <std::string>> soft, hard;
  size_t       soft_count = 0, hard_count = 0;
  std::wstring list_file;

  auto Trim = [](std::wstring s)
  {
    const size_t b = s.find_first_not_of (L" \t");
    const size_t e = s.find_last_not_of  (L" \t");
    return b == std::wstring::npos ? std::wstring () : s.substr (b, e - b + 1);
  };

  auto Lower = [](std::string s)
  {
    std::transform (s.begin (), s.end (), s.begin (),
                      [](unsigned char c) { return static_cast <char> (std::tolower (c)); });
    return s;
  };

  // key = value lines of one section
  auto ForEachEntry = [&](const wchar_t* section, const std::wstring& path, auto&& fn)
  {
    std::vector <wchar_t> buf (256 * 1024);

    const DWORD len =
      GetPrivateProfileSectionW (section, buf.data (), static_cast <DWORD> (buf.size ()), path.c_str ());

    for (const wchar_t* line = buf.data () ; line < buf.data () + len && *line != L'\0' ; line += wcslen (line) + 1)
    {
      std::wstring entry (line);

      const size_t eq = entry.find (L'=');

      if (entry [0] == L';' || entry [0] == L'#' || eq == std::wstring::npos)
        continue;

      std::wstring key   = Trim (entry.substr (0, eq));
      std::wstring value = Trim (entry.substr (eq + 1));

      if ((! key.empty ()) && (! value.empty ()))
        fn (Lower (SK_WideCharToUTF8 (key)), value);
    }
  };

  // Hard entries and FAR's are "0x<area>_<name>"
  auto IsFullName = [](const std::string& name)
  {
    return name.size () >= 7 && name [0] == '0' && name [1] == 'x' && name [6] == '_';
  };

  for (const auto& path : paths)
  {
    if (GetFileAttributesW (path.c_str ()) == INVALID_FILE_ATTRIBUTES)
      continue;

    list_file = path;

    ForEachEntry (L"SoftFilteredModels", path, [&](std::string name, const std::wstring& value)
    {
      soft [static_cast <int> (wcstol (value.c_str (), nullptr, 0) & 0xFFFF)].emplace_back (std::move (name));
      ++soft_count;
    });

    ForEachEntry (L"HardFilteredModels", path, [&](std::string name, const std::wstring& value)
    {
      if (! IsFullName (name))
        return;

      hard [static_cast <int> (wcstol (value.c_str (), nullptr, 0) & 0xFFFF)].emplace_back (std::move (name));
      ++hard_count;
    });

    break;
  }

  // FAR's own: [Trigger 0x<area>:<index>], [Cell 0x<player area>], [Everywhere]
  //   with 0x<model area>_<model name> = draw | hide | game
  std::unordered_map <uint64_t, far_cull_list_t> by_trigger;
  std::unordered_map <int,      far_cull_list_t> by_cell;
  far_cull_list_t                                everywhere;
  std::unordered_map <std::string, std::string>  notes;
  size_t                                         far_count = 0;

  const std::wstring far_file =
    std::wstring (SK_GetConfigPath ()) + L"FAR_Culling.ini";

  if (GetFileAttributesW (far_file.c_str ()) != INVALID_FILE_ATTRIBUTES)
  {
    std::vector <wchar_t> names (64 * 1024);

    const DWORD len =
      GetPrivateProfileSectionNamesW (names.data (), static_cast <DWORD> (names.size ()), far_file.c_str ());

    for (const wchar_t* section = names.data () ; section < names.data () + len && *section != L'\0' ; section += wcslen (section) + 1)
    {
      far_cull_list_t* list = nullptr;
      std::string      section_name; // as FAR writes it, for the notes

      if (_wcsicmp (section, L"Everywhere") == 0)
      {
        list         = &everywhere;
        section_name = SK_FAR_CullingSectionName (far_cull_scope_e::Everywhere, 0);
      }

      else if (_wcsnicmp (section, L"Cell ", 5) == 0)
      {
        const int cell = static_cast <int> (wcstol (section + 5, nullptr, 0) & 0xFFFF);

        list         = &by_cell [cell];
        section_name = SK_FAR_CullingSectionName (far_cull_scope_e::Cell, cell);
      }

      else if (_wcsnicmp (section, L"Trigger ", 8) == 0)
      {
        wchar_t*   end  = nullptr;
        const auto area = wcstoul (section + 8, &end, 0);

        if (end == nullptr || *end != L':')
          continue;

        const auto     index = wcstoul (end + 1, nullptr, 0);
        const uint64_t trig  = (static_cast <uint64_t> (area) << 16) | (index & 0xFFFF);

        list         = &by_trigger [trig];
        section_name = SK_FAR_CullingSectionName (far_cull_scope_e::Trigger, trig);
      }

      if (list == nullptr)
        continue;

      ForEachEntry (section, far_file, [&](std::string name, const std::wstring& value_and_note)
      {
        // "draw ; a note"
        const size_t       semi  = value_and_note.find (L';');
        const std::wstring value = Trim (value_and_note.substr (0, semi));
        const std::wstring note  = semi == std::wstring::npos ? std::wstring ()
                                                              : Trim (value_and_note.substr (semi + 1));

        far_cull_act_e act = far_cull_act_e::Auto;

        if      (_wcsicmp (value.c_str (), L"draw") == 0) act = far_cull_act_e::Draw;
        else if (_wcsicmp (value.c_str (), L"hide") == 0) act = far_cull_act_e::Hide;
        else if (_wcsicmp (value.c_str (), L"game") == 0) act = far_cull_act_e::Game;

        if (act == far_cull_act_e::Auto || (! IsFullName (name)))
          return;

        if (! note.empty ())
          notes [section_name + "\n" + name] = SK_WideCharToUTF8 (note);

        (*list) [std::move (name)] = act;
        ++far_count;
      });
    }
  }

  AcquireSRWLockExclusive (&far_culling.lock);

  far_culling.soft       = std::move (soft);
  far_culling.hard       = std::move (hard);
  far_culling.soft_count = soft_count;
  far_culling.hard_count = hard_count;
  far_culling.list_file  = list_file;
  far_culling.by_trigger = std::move (by_trigger);
  far_culling.by_cell    = std::move (by_cell);
  far_culling.everywhere = std::move (everywhere);
  far_culling.notes      = std::move (notes);
  far_culling.far_file   = far_file;

  ReleaseSRWLockExclusive (&far_culling.lock);

  if (list_file.empty ())
    dll_log->Log (L"[FAR LOD   ]  No LodMod.ini found for the culling lists");
  else
    dll_log->Log ( L"[FAR LOD   ]  Culling lists from %ws: %zu soft, %zu hard",
                     list_file.c_str (), soft_count, hard_count );

  dll_log->Log ( L"[FAR LOD   ]  Culling overrides from %ws: %zu",
                   far_file.c_str (), far_count );
}

// Writes FAR_Culling.ini (sections and entries sorted)
static bool
SK_FAR_SaveCullingOverrides (void)
{
  using entries_t = std::vector <std::pair <std::string, far_cull_act_e>>;

  auto Sorted = [](const far_cull_list_t& list)
  {
    entries_t entries (list.cbegin (), list.cend ());
    std::sort (entries.begin (), entries.end ());
    return entries;
  };

  std::vector <std::pair <std::string, entries_t>> sections;
  std::unordered_map <std::string, std::string>   notes;
  std::wstring                                    path;

  AcquireSRWLockShared (&far_culling.lock);

  if (! far_culling.everywhere.empty ())
    sections.emplace_back (SK_FAR_CullingSectionName (far_cull_scope_e::Everywhere, 0), Sorted (far_culling.everywhere));

  std::vector <int> cells;
  for (const auto& [cell, _] : far_culling.by_cell) cells.push_back (cell);
  std::sort (cells.begin (), cells.end ());

  for (const int cell : cells)
    sections.emplace_back (SK_FAR_CullingSectionName (far_cull_scope_e::Cell, cell), Sorted (far_culling.by_cell [cell]));

  std::vector <uint64_t> triggers;
  for (const auto& [trig, _] : far_culling.by_trigger) triggers.push_back (trig);
  std::sort (triggers.begin (), triggers.end ());

  for (const uint64_t trig : triggers)
    sections.emplace_back (SK_FAR_CullingSectionName (far_cull_scope_e::Trigger, trig),
                             Sorted (far_culling.by_trigger [trig]));

  notes = far_culling.notes;
  path  = far_culling.far_file;

  ReleaseSRWLockShared (&far_culling.lock);

  FILE* f = _wfopen (path.c_str (), L"wb");

  if (f == nullptr)
  {
    dll_log->Log (L"[FAR LOD   ]  Cannot write %ws", path.c_str ());
    return false;
  }

  fputs ( "; FAR manual culling overrides, written by Debug Tools > Game > Manual Culling\r\n"
          ";   and by FAR.Debug culling.\r\n"
          ";\r\n"
          ";  Sections: [Trigger 0x<area>:<index>] (one of the game's culling triggers),\r\n"
          ";            [Cell 0x<player area>] (a map cell, as LodMod.ini numbers them), [Everywhere]\r\n"
          ";  Entries:  0x<model area>_<model name> = draw | hide | game (the game decides)\r\n"
          ";            optionally followed by ; and a note\r\n"
          ";\r\n"
          ";  A trigger's entry wins over a cell's, which wins over one everywhere; all of them\r\n"
          ";    win over LodMod.ini's lists.\r\n", f );

  for (const auto& [section, entries] : sections)
  {
    if (entries.empty ())
      continue;

    fprintf (f, "\r\n[%s]\r\n", section.c_str ());

    for (const auto& [key, act] : entries)
    {
      const auto note = notes.find (section + "\n" + key);

      if (note != notes.cend () && (! note->second.empty ()))
        fprintf (f, "%s = %s ; %s\r\n", key.c_str (), SK_FAR_CullingActName (act), note->second.c_str ());
      else
        fprintf (f, "%s = %s\r\n", key.c_str (), SK_FAR_CullingActName (act));
    }
  }

  fclose (f);

  return true;
}

// The override at a scope for the current place (Auto: none)
static far_cull_act_e
SK_FAR_GetCullingOverride (far_cull_scope_e scope, const std::string& key)
{
  const uint64_t trig = SK_FAR_GetCullingTrigger    ();
  const int      cell = SK_FAR_GetCullingPlayerArea ();

  far_cull_act_e act = far_cull_act_e::Auto;

  AcquireSRWLockShared (&far_culling.lock);

  const far_cull_list_t* list = nullptr;

  switch (scope)
  {
    case far_cull_scope_e::Trigger:
      if (const auto it = far_culling.by_trigger.find (trig); it != far_culling.by_trigger.cend ())
        list = &it->second;
      break;
    case far_cull_scope_e::Cell:
      if (const auto it = far_culling.by_cell.find (cell); it != far_culling.by_cell.cend ())
        list = &it->second;
      break;
    default:
      list = &far_culling.everywhere;
      break;
  }

  if (list != nullptr)
    if (const auto it = list->find (key); it != list->cend ())
      act = it->second;

  ReleaseSRWLockShared (&far_culling.lock);

  return act;
}

// Sets (or with Auto removes, with its note) one entry of FAR_Culling.ini (lock held).
//   id: the trigger ((area << 16) | index) or the map cell; unused everywhere.
static void
SK_FAR_SetCullingEntryLocked (far_cull_scope_e scope, uint64_t id, const std::string& key, far_cull_act_e act)
{
  far_cull_list_t& list =
    scope == far_cull_scope_e::Trigger ? far_culling.by_trigger [id]                     :
    scope == far_cull_scope_e::Cell    ? far_culling.by_cell    [static_cast <int> (id)] :
                                         far_culling.everywhere;

  if (act == far_cull_act_e::Auto)
  {
    list.erase              (key);
    far_culling.notes.erase (SK_FAR_CullingSectionName (scope, id) + "\n" + key);
  }
  else
    list [key] = act;

  if (list.empty ())
  {
    if      (scope == far_cull_scope_e::Trigger) far_culling.by_trigger.erase (id);
    else if (scope == far_cull_scope_e::Cell)    far_culling.by_cell.erase    (static_cast <int> (id));
  }
}

// Sets (or with Auto removes) one entry anywhere, saves FAR_Culling.ini and has the game
//   check its models again
static void
SK_FAR_SetCullingEntry (far_cull_scope_e scope, uint64_t id, const std::string& key, far_cull_act_e act)
{
  AcquireSRWLockExclusive      (&far_culling.lock);
  SK_FAR_SetCullingEntryLocked (scope, id, key, act);
  ReleaseSRWLockExclusive      (&far_culling.lock);

  SK_FAR_SaveCullingOverrides ();
  SK_FAR_RecheckCulling       ();
}

// Sets (or with Auto removes) an override for the current place, saves FAR_Culling.ini and
//   has the game check its models again; false if there is no trigger here
static bool
SK_FAR_SetCullingOverride (far_cull_scope_e scope, const std::string& key, far_cull_act_e act)
{
  const uint64_t trig = SK_FAR_GetCullingTrigger    ();
  const int      cell = SK_FAR_GetCullingPlayerArea ();

  if (scope == far_cull_scope_e::Trigger && trig == UINT64_MAX)
    return false;

  SK_FAR_SetCullingEntry ( scope, scope == far_cull_scope_e::Trigger ? trig :
                                  scope == far_cull_scope_e::Cell    ? static_cast <uint64_t> (cell) : 0,
                             key, act );

  return true;
}

// The note of an entry (empty: none, or no such entry); saved at once
static void
SK_FAR_SetCullingNote (far_cull_scope_e scope, uint64_t id, const std::string& key, std::string note)
{
  // One line in the INI file
  std::replace_if (note.begin (), note.end (), [](char c) { return c == '\r' || c == '\n'; }, ' ');

  AcquireSRWLockExclusive (&far_culling.lock);

  const std::string at = SK_FAR_CullingSectionName (scope, id) + "\n" + key;

  if (note.empty ())
    far_culling.notes.erase (at);
  else
    far_culling.notes [at] = note;

  ReleaseSRWLockExclusive (&far_culling.lock);

  SK_FAR_SaveCullingOverrides ();
}

// Every entry of FAR_Culling.ini, in file order (everywhere, cells, triggers; by model)
struct far_cull_entry_s {
  far_cull_scope_e scope;
  uint64_t         id;
  std::string      section, key, note;
  far_cull_act_e   act;
};

static std::vector <far_cull_entry_s>
SK_FAR_GetCullingEntries (void)
{
  std::vector <far_cull_entry_s> entries;

  AcquireSRWLockShared (&far_culling.lock);

  auto Add = [&](far_cull_scope_e scope, uint64_t id, const far_cull_list_t& list)
  {
    const std::string section = SK_FAR_CullingSectionName (scope, id);

    for (const auto& [key, act] : list)
    {
      const auto note = far_culling.notes.find (section + "\n" + key);

      entries.push_back ({ scope, id, section, key,
                           note != far_culling.notes.cend () ? note->second : std::string (), act });
    }
  };

  Add (far_cull_scope_e::Everywhere, 0, far_culling.everywhere);

  for (const auto& [cell, list] : far_culling.by_cell)    Add (far_cull_scope_e::Cell,    static_cast <uint64_t> (cell), list);
  for (const auto& [trig, list] : far_culling.by_trigger) Add (far_cull_scope_e::Trigger, trig,                          list);

  ReleaseSRWLockShared (&far_culling.lock);

  // Everywhere first, then cells, then triggers; by model within each
  std::sort (entries.begin (), entries.end (), [](const auto& a, const auto& b)
  {
    auto Rank = [](far_cull_scope_e s) { return s == far_cull_scope_e::Everywhere ? 0 : s == far_cull_scope_e::Cell ? 1 : 2; };

    return std::make_tuple (Rank (a.scope), a.id, std::cref (a.key)) <
           std::make_tuple (Rank (b.scope), b.id, std::cref (b.key));
  });

  return entries;
}

// Copies LodMod.ini's lists into FAR_Culling.ini, so they can be changed in game: a hard
//   entry becomes hide for its map cell, a soft one game everywhere (soft entries without a
//     model area, 0, cannot be named so and are left to LodMod.ini). Entries already in
//       FAR_Culling.ini are kept. Returns the number added; skipped counts the area-0 ones.
static size_t
SK_FAR_ImportLodModLists (size_t& skipped)
{
  size_t added = 0;
  skipped      = 0;

  AcquireSRWLockExclusive (&far_culling.lock);

  const auto hard = far_culling.hard;
  const auto soft = far_culling.soft;

  for (const auto& [cell, names] : hard)
  {
    auto& list = far_culling.by_cell [cell];

    for (const auto& name : names)
      if (list.emplace (name, far_cull_act_e::Hide).second)
        ++added;

    if (list.empty ())
      far_culling.by_cell.erase (cell);
  }

  for (const auto& [area, names] : soft)
  {
    if (area == 0)
    {
      skipped += names.size ();
      continue;
    }

    for (const auto& name : names)
      if (far_culling.everywhere.emplace (std::format ("0x{:04x}_{}", area, name), far_cull_act_e::Game).second)
        ++added;
  }

  ReleaseSRWLockExclusive (&far_culling.lock);

  if (added != 0)
  {
    SK_FAR_SaveCullingOverrides ();
    SK_FAR_RecheckCulling       ();
  }

  dll_log->Log (L"[FAR LOD   ]  Imported %zu LodMod.ini entries into FAR_Culling.ini (%zu soft entries without a model area left)", added, skipped);

  return added;
}


// Finds a model's world box: the map block (MapInstance) whose culling entry has this name
//   pointer, then that mesh's box. Guarded, since blocks come and go.
static bool
SK_FAR_FindCullingBox (const char* game_name, float center [3], float half [3])
{
  if (game_name == nullptr || far_culling.pEntityCap == nullptr || far_culling.ppEntities == nullptr)
    return false;

  uint8_t* table    = nullptr;
  uint32_t capacity = 0;

  __try
  {
    table    = *far_culling.ppEntities;
    capacity = *far_culling.pEntityCap;
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { return false; }

  if (table == nullptr || capacity > 0x10000)
    return false;

  for (uint32_t i = 0 ; i < capacity ; ++i)
  {
    __try
    {
      const uint8_t* info = *reinterpret_cast <uint8_t* const*> (table + i * 16 + 8);

      if (info == nullptr || (info [0x2C] & 3) != 0 || memcmp (info + 8, "MapInstance", 12) != 0)
        continue;

      const uint8_t* obj = *reinterpret_cast <uint8_t* const*> (info + 0x60);

      if (obj == nullptr)
        continue;

      const int32_t  meshes  = *reinterpret_cast <const int32_t*> (obj + 0x3A8);
      const int32_t  count   = *reinterpret_cast <const int32_t*> (obj + 0x8D8);
      const uint8_t* mesh    = *reinterpret_cast <uint8_t* const*> (obj + 0x3A0);
      const uint8_t* entries = *reinterpret_cast <uint8_t* const*> (obj + 0x8D0);

      if (mesh == nullptr || entries == nullptr || count <= 0 || count > meshes || meshes > 0x10000)
        continue;

      for (int32_t e = 0 ; e < count ; ++e)
      {
        if (*reinterpret_cast <const char* const*> (entries + e * 0x18 + 8) != game_name)
          continue;

        const float* pos   = reinterpret_cast <const float*> (obj  + 0x50);
        const float* scale = reinterpret_cast <const float*> (obj  + 0x70);
        const float* c     = reinterpret_cast <const float*> (mesh + e * 0x70 + 0x20);
        const float* h     = reinterpret_cast <const float*> (mesh + e * 0x70 + 0x30);

        // Blocks are not rotated; scale 1 in all seen, applied anyway if sane
        for (int k = 0 ; k < 3 ; ++k)
        {
          const float s = (scale [k] > 0.01f && scale [k] < 100.0f) ? scale [k] : 1.0f;

          center [k] = pos [k] + c [k] * s;
          half   [k] =           h [k] * s;
        }

        return true;
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
  }

  return false;
}

// The current camera: view and view * projection (row vectors), and the eye
static bool
SK_FAR_GetCullingCamera (float view [16], float view_proj [16], float eye [3])
{
  if (far_culling.ppCamera == nullptr)
    return false;

  __try
  {
    const uint8_t* cam = *far_culling.ppCamera;

    if (cam == nullptr)
      return false;

    memcpy (view,      cam,        sizeof (float) * 16);
    memcpy (view_proj, cam + 0x80, sizeof (float) * 16);
    memcpy (eye,       cam + 0xF0, sizeof (float) *  3); // inverse view, translation
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { return false; }

  return true;
}

// Whether the current camera shows a place, or one at most 'margin' (a share of half the picture's
//   width and height) past its edge.  What is in front of it doesn't matter.  True if it can't tell
bool
SK_FAR_Culling_OnScreen (const float pos [3], float margin)
{
  float view [16], vp [16], eye [3];

  if (! SK_FAR_GetCullingCamera (view, vp, eye))
    return true;

  const auto clip = [&](int i) { return pos [0] * vp [i] + pos [1] * vp [4 + i] + pos [2] * vp [8 + i] + vp [12 + i]; };

  const float w = clip (3), edge = w * (1.0f + margin);

  return w > 0.0f && std::abs (clip (0)) <= edge && std::abs (clip (1)) <= edge;
}

// Reads every loaded map block: its models' boxes (up to max_boxes) and the block itself (up to
//   max_blocks). Guarded, since blocks come and go; no C++ objects here for __try.
struct far_cull_box_entry_s { const char* name; far_culling_s::box_s box; };

static void
SK_FAR_ReadMapBlocks ( far_cull_box_entry_s*    boxes,  size_t max_boxes,  size_t& n_boxes,
                       far_culling_s::block_s*  blocks, size_t max_blocks, size_t& n_blocks )
{
  n_boxes  = 0;
  n_blocks = 0;

  if (far_culling.pEntityCap == nullptr || far_culling.ppEntities == nullptr)
    return;

  uint8_t* table    = nullptr;
  uint32_t capacity = 0;

  __try
  {
    table    = *far_culling.ppEntities;
    capacity = *far_culling.pEntityCap;
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { return; }

  if (table == nullptr || capacity > 0x10000)
    return;

  for (uint32_t i = 0 ; i < capacity ; ++i)
  {
    __try
    {
      const uint8_t* info = *reinterpret_cast <uint8_t* const*> (table + i * 16 + 8);

      if (info == nullptr || (info [0x2C] & 3) != 0 || memcmp (info + 8, "MapInstance", 12) != 0)
        continue;

      const uint8_t* obj = *reinterpret_cast <uint8_t* const*> (info + 0x60);

      if (obj == nullptr)
        continue;

      const int32_t  meshes  = *reinterpret_cast <const int32_t*> (obj + 0x3A8);
      const int32_t  count   = *reinterpret_cast <const int32_t*> (obj + 0x8D8);
      const uint8_t* mesh    = *reinterpret_cast <uint8_t* const*> (obj + 0x3A0);
      const uint8_t* entries = *reinterpret_cast <uint8_t* const*> (obj + 0x8D0);

      if (mesh == nullptr || entries == nullptr || count <= 0 || count > meshes || meshes > 0x10000)
        continue;

      const float*   pos   = reinterpret_cast <const float*> (obj + 0x50);
      const float*   scale = reinterpret_cast <const float*> (obj + 0x70);
      const uint32_t area  = *reinterpret_cast <const uint32_t*> (obj + 0x668);

      if (n_blocks < max_blocks)
      {
        auto& block = blocks [n_blocks++];

        block.area    = area;
        block.pos [0] = pos [0];
        block.pos [1] = pos [1];
        block.pos [2] = pos [2];
        block.models  = count;
      }

      for (int32_t e = 0 ; e < count && n_boxes < max_boxes ; ++e)
      {
        const char* name = *reinterpret_cast <const char* const*> (entries + e * 0x18 + 8);

        if (name == nullptr)
          continue;

        const float* c = reinterpret_cast <const float*> (mesh + e * 0x70 + 0x20);
        const float* h = reinterpret_cast <const float*> (mesh + e * 0x70 + 0x30);

        auto& out = boxes [n_boxes++];

        out.name      = name;
        out.box.block = area;

        for (int k = 0 ; k < 3 ; ++k)
        {
          const float s = (scale [k] > 0.01f && scale [k] < 100.0f) ? scale [k] : 1.0f;

          out.box.center [k] = pos [k] + c [k] * s;
          out.box.half   [k] =           h [k] * s;
        }
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
  }
}

// Copies a name the game owns (it may be gone by now)
static bool
SK_FAR_CopyGameName (const char* name, char* out, size_t size)
{
  __try
  {
    size_t i = 0;

    for ( ; i + 1 < size && name [i] != '\0' ; ++i)
      out [i] = name [i];

    out [i] = '\0';
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { out [0] = '\0'; return false; }

  return true;
}

// A model's box from the last read of the map blocks
static bool
SK_FAR_GetCachedCullingBox (const char* game_name, far_culling_s::box_s& box)
{
  AcquireSRWLockShared (&far_culling.box_lock);

  const auto it    = far_culling.boxes.find (game_name);
  const bool found = it != far_culling.boxes.cend ();

  if (found)
    box = it->second;

  ReleaseSRWLockShared (&far_culling.box_lock);

  return found;
}

// The game's name pointer of a model in the current place's list
static const char*
SK_FAR_GetCullingGameName (const std::string& key)
{
  const char* game_name = nullptr;

  AcquireSRWLockShared (&far_culling.seen_lock);

  for (const auto& m : far_culling.seen)
  {
    if (m.key == key)
    {
      game_name = m.game_name;
      break;
    }
  }

  ReleaseSRWLockShared (&far_culling.seen_lock);

  return game_name;
}

// Draws and hides one model in turn for a few seconds (empty key: stop)
static void
SK_FAR_BlinkCulling (const std::string& key)
{
  const DWORD now = GetTickCount ();

  AcquireSRWLockExclusive (&far_culling.lock);

  const bool was_on = (! far_culling.blink_key.empty ()) && far_culling.blink_phase;

  far_culling.blink_key   = key;
  far_culling.blink_name  = key.empty () ? nullptr : SK_FAR_GetCullingGameName (key);
  far_culling.blink_phase = false;
  far_culling.blink_next  = now;
  far_culling.blink_end   = now + 6000;
  far_culling.blink_find  = now;
  far_culling.blink_found = false;

  ReleaseSRWLockExclusive (&far_culling.lock);

  if (was_on)
    SK_FAR_RecheckCulling ();
}

// Once per frame: the cell lists need a recheck when the map cell changes (the game only
//   checks again when the trigger changes), and Blink flips its model
void
SK_FAR_Culling_Tick (void)
{
  if (far_culling.pChanged == nullptr || (! __FAR_DisableManualCulling))
    return;

  bool recheck = false;

  if (const int cell = SK_FAR_GetCullingPlayerArea (); cell != far_culling.last_cell)
  {
    recheck               = far_culling.last_cell != -2;
    far_culling.last_cell = cell;
  }

  AcquireSRWLockExclusive (&far_culling.lock);

  if (! far_culling.blink_key.empty ())
  {
    const DWORD now = GetTickCount ();

    if (static_cast <LONG> (now - far_culling.blink_end) >= 0)
    {
      recheck                 = recheck || far_culling.blink_phase;
      far_culling.blink_key.clear ();
      far_culling.blink_phase = false;
    }

    else if (static_cast <LONG> (now - far_culling.blink_next) >= 0)
    {
      far_culling.blink_phase = ! far_culling.blink_phase;
      far_culling.blink_next  = now + 300;
      recheck                 = true;
    }
  }

  // Where it is, for the marker (tried again every 0.5 s until found)
  const char* find_name = nullptr;

  if ( (! far_culling.blink_key.empty ()) && (! far_culling.blink_found) &&
       static_cast <LONG> (GetTickCount () - far_culling.blink_find) >= 0 )
  {
    find_name              = far_culling.blink_name;
    far_culling.blink_find = GetTickCount () + 500;
  }

  ReleaseSRWLockExclusive (&far_culling.lock);

  if (find_name != nullptr)
  {
    float center [3], half [3];

    if (SK_FAR_FindCullingBox (find_name, center, half))
    {
      AcquireSRWLockExclusive (&far_culling.lock);

      if (far_culling.blink_name == find_name)
      {
        memcpy (far_culling.blink_center, center, sizeof (center));
        memcpy (far_culling.blink_half,   half,   sizeof (half));
        far_culling.blink_found = true;
      }

      ReleaseSRWLockExclusive (&far_culling.lock);
    }
  }

  // The map blocks, every 0.5 s: boxes for the window's marks, and the Resistance Camp
  if (static_cast <LONG> (GetTickCount () - far_culling.boxes_next) >= 0)
  {
    far_culling.boxes_next = GetTickCount () + 500;

    static std::vector <far_cull_box_entry_s>   box_buf   (32768);
    static std::vector <far_culling_s::block_s> block_buf (256);

    size_t n_boxes = 0, n_blocks = 0;

    SK_FAR_ReadMapBlocks ( box_buf.data   (), box_buf.size   (), n_boxes,
                           block_buf.data (), block_buf.size (), n_blocks );

    std::unordered_map <const char*, far_culling_s::box_s> boxes;
    boxes.reserve (n_boxes);

    for (size_t i = 0 ; i < n_boxes ; ++i)
      boxes.emplace (box_buf [i].name, box_buf [i].box);

    std::vector <far_culling_s::block_s> blocks (block_buf.cbegin (), block_buf.cbegin () + n_blocks);

    const bool camp =
      std::any_of (blocks.cbegin (), blocks.cend (), [](const auto& b)
      {
        // 1xxxx and 3xxxx blocks are the near detail (the 7 hex cells around the camera, 173.2 m
        //   apart); 4xxxx are the far versions, one per group of 7 cells (458 m apart), loaded far
        //     beyond the camp. LodMod checks the near ones.
        return (b.area & 0xFFFF) == 0x1420 && (b.area >> 16) < 4;
      });

    AcquireSRWLockExclusive (&far_culling.box_lock);
    far_culling.boxes.swap  (boxes);
    far_culling.blocks.swap (blocks);
    ReleaseSRWLockExclusive (&far_culling.box_lock);

    if (InterlockedExchange (&far_culling.camp_loaded, camp ? 1 : 0) != (camp ? 1 : 0))
    {
      recheck = true;

      dll_log->Log (L"[FAR LOD   ]  Resistance Camp block %ws", camp ? L"loaded" : L"unloaded");
    }
  }

  if (recheck)
    SK_FAR_RecheckCulling ();
}

// FAR's decision for one model (lock held): what decided it, and act = Draw, Hide or Game
static far_cull_src_e
SK_FAR_DecideCulling (const std::string& key, int area, uint64_t trig, int cell, far_cull_act_e& act)
{
  auto Find = [&](const auto& map, auto k)
  {
    const auto it = map.find (k);

    if (it == map.cend ())
      return far_cull_act_e::Auto;

    const auto entry = it->second.find (key);

    return entry != it->second.cend () ? entry->second : far_cull_act_e::Auto;
  };

  if (trig != UINT64_MAX && (act = Find (far_culling.by_trigger, trig)) != far_cull_act_e::Auto)
    return far_cull_src_e::Trigger;

  if ((act = Find (far_culling.by_cell, cell)) != far_cull_act_e::Auto)
    return far_cull_src_e::Cell;

  if (const auto it = far_culling.everywhere.find (key); it != far_culling.everywhere.cend ())
  {
    act = it->second;
    return far_cull_src_e::Everywhere;
  }

  auto InList = [](const auto& map, int k, const std::string& s)
  {
    const auto it = map.find (k);
    return it != map.cend () && std::find (it->second.cbegin (), it->second.cend (), s) != it->second.cend ();
  };

  if (InList (far_culling.hard, cell, key))
  {
    act = far_cull_act_e::Hide;
    return far_cull_src_e::Hard;
  }

  // LodMod's one special case: block 1319 has a crude stand-in of the Resistance Camp building,
  //   drawn next to the real one while the camp's block (1420) is loaded
  if (far_culling.camp_loaded != 0 && key == "0x1319_g11420_dummybuild")
  {
    act = far_cull_act_e::Hide;
    return far_cull_src_e::Camp;
  }

  // The name without its "0x1617_"
  const std::string_view name = std::string_view (key).substr (7);

  auto Has = [&](const char* s) { return name.find (s) != std::string_view::npos; };

  // Distant stand-ins stay cullable; "nolow" marks detailed models the game hides from the
  //   stand-in set, which are kept, except the amusement park's nolowmap_far_01 (a stand-in)
  bool stand_in =
    Has ("low") || Has ("lod") || Has ("dummy") || Has ("distant") || Has ("far");

  if (stand_in && Has ("nolow") && (! Has ("far")))
    stand_in = false;

  if (stand_in)
  {
    act = far_cull_act_e::Game;
    return far_cull_src_e::StandIn;
  }

  if (InList (far_culling.soft, area, std::string (name)) || InList (far_culling.soft, 0, std::string (name)))
  {
    act = far_cull_act_e::Game;
    return far_cull_src_e::Soft;
  }

  act = far_cull_act_e::Draw;
  return far_cull_src_e::Rule;
}

// "Hidden (LodMod hard list)", "Drawn (game decides: distant stand-in)", ...
static std::string
SK_FAR_CullingStatus (const far_culling_s::model_s& m)
{
  const char* why = "";

  switch (m.src)
  {
    case far_cull_src_e::Trigger:    why = "override, this trigger";  break;
    case far_cull_src_e::Cell:       why = "override, this map cell"; break;
    case far_cull_src_e::Everywhere: why = "override, everywhere";    break;
    case far_cull_src_e::Hard:       why = "LodMod hard list";        break;
    case far_cull_src_e::Camp:       why = "the real camp is loaded"; break;
    case far_cull_src_e::StandIn:    why = "distant stand-in";        break;
    case far_cull_src_e::Soft:       why = "LodMod soft list";        break;
    case far_cull_src_e::Rule:       return "Drawn";
  }

  return std::format ( "{} ({}{})", m.hide ? "Hidden" : "Drawn",
                         m.act == far_cull_act_e::Game ? "game decides: " : "", why );
}

static int
SK_FAR_ShouldBeCulled_Detour (uint32_t area_full, const char* name)
{
  if ((! __FAR_DisableManualCulling) || name == nullptr)
    return SK_FAR_ShouldBeCulled_Original (area_full, name);

  // The game's own answer, to list what FAR does instead (it also sets the "done" flag)
  const bool game_hides =
    SK_FAR_ShouldBeCulled_Original (area_full, name) != 0;

  const int         area = static_cast <int> (area_full & 0xFFFF);
  const uint64_t    trig = SK_FAR_GetCullingTrigger    ();
  const int         cell = SK_FAR_GetCullingPlayerArea ();
  const std::string key  = SK_FAR_CullingKey (area, name);

  far_cull_act_e act = far_cull_act_e::Auto;

  AcquireSRWLockShared (&far_culling.lock);

  const far_cull_src_e src =
    SK_FAR_DecideCulling (key, area, trig, cell, act);

  const bool blink =
    far_culling.blink_phase && far_culling.blink_key == key;

  ReleaseSRWLockShared (&far_culling.lock);

  const bool hide =
    act == far_cull_act_e::Game ? game_hides
                                : act == far_cull_act_e::Hide;

  // The list of the current place, started over when it changes. A recheck can take several
  //   frames and starts over if asked again, so a model missing from one is not dropped.
  {
    const uint64_t place = SK_FAR_GetCullingPlace ();

    AcquireSRWLockExclusive (&far_culling.seen_lock);

    auto& seen = far_culling.seen;

    if (far_culling.seen_place != place)
    {
      far_culling.seen_place = place;
      seen.clear ();
    }

    auto it =
      std::find_if (seen.begin (), seen.end (), [&](const auto& m) { return m.key == key; });

    if (it == seen.end ())
      seen.push_back ({ key, name, name, act, src, game_hides, hide });
    else
    {
      it->game_name = name;
      it->act       = act;
      it->src       = src;
      it->game = game_hides;
      it->hide = hide;
    }

    ReleaseSRWLockExclusive (&far_culling.seen_lock);
  }

  const bool culled = blink ? (! hide) : hide;

  if (far_culling.log)
  {
    const far_culling_s::model_s m { key, name, name, act, src, game_hides, hide };

    dll_log->Log ( L"[FAR LOD   ]  Cull %-3ws (game %-3ws) area %05x (player %04x, trigger %llx): %hs - %hs%ws",
                     culled ? L"yes" : L"no", game_hides ? L"yes" : L"no", area_full, cell, trig, name,
                       SK_FAR_CullingStatus (m).c_str (), blink ? L", blinking" : L"" );
  }

  return culled ? 1 : 0;
}

void
SK_FAR_InstallManualCulling (const SK_FAR_CodeScan& scan)
{
  uint8_t* pFunc =
    scan.find ( { 0x48, 0x89, 0x5C, 0x24, 0x08,             // mov  [rsp+8],rbx
                  0x48, 0x89, 0x74, 0x24, 0x10,             // mov  [rsp+10h],rsi
                  0x57,                                     // push rdi
                  0x48, 0x83, 0xEC, 0x20,                   // sub  rsp,20h
                  0x83, 0x3D,   -1,   -1,   -1,   -1, 0x00, // cmp  dword ptr [transition],0
                  0x48, 0x8B, 0xFA,                         // mov  rdi,rdx
                  0x8B, 0xF1,                               // mov  esi,ecx
                  0xC7, 0x05,   -1,   -1,   -1,   -1,       // mov  dword ptr [done],1
                  0x01, 0x00, 0x00, 0x00,
                  0x0F, 0x84                                // je
                }, 1, true );

  uint8_t* pCell =
    scan.find ( { 0x74, 0x1A,                               // je
                  0x39, 0x3D,   -1,   -1,   -1,   -1,       // cmp  [cell_x],edi
                  0x75, 0x12,                               // jne
                  0x39, 0x1D,   -1,   -1,   -1,   -1,       // cmp  [cell_z],ebx
                  0x75, 0x0A,                               // jne
                  0x8B, 0xD5,                               // mov  edx,ebp
                  0x89, 0x15                                // mov  [...],edx
                }, 1, true );

  uint8_t* pTrig =
    scan.find ( { 0x44, 0x89, 0x35,   -1,   -1,   -1,   -1, // mov  [area],r14d
                  0x66, 0x44, 0x89, 0x3D,   -1,   -1,   -1,   -1, // mov  [index],r15w
                  0x4C, 0x89, 0x25,   -1,   -1,   -1,   -1, // mov  [table],r12
                  0x89, 0x15                                // mov  [changed],edx
                }, 1, true );

  if (pFunc == nullptr)
  {
    dll_log->Log (L"[FAR LOD   ]  Manual culling not found; DisableManualCulling has no effect");
    return;
  }

  auto Rip = [](uint8_t* pDisp, size_t insn_end)
  {
    int32_t disp;
    memcpy (&disp, pDisp, sizeof (disp));
    return pDisp + insn_end + disp;
  };

  // cmp [rip+d],0 ends 5 bytes after its disp; mov [rip+d],1 ends 8 bytes after
  uint8_t* pTransition = Rip (pFunc + 17, 5);

  far_culling.pDone    = reinterpret_cast <volatile LONG *> (Rip (pFunc + 29, 8));
  far_culling.pChanged = reinterpret_cast <volatile LONG *> (pTransition - 4);

  if (pCell != nullptr)
    far_culling.pCell  = reinterpret_cast <const int32_t *> (Rip (pCell + 4, 4));
  else
    dll_log->Log (L"[FAR LOD   ]  Current map cell not found; [HardFilteredModels] has no effect");

  if (pTrig != nullptr)
  {
    far_culling.pTrigArea  = reinterpret_cast <const uint32_t *> (Rip (pTrig +  3, 4));
    far_culling.pTrigIndex = reinterpret_cast <const uint16_t *> (Rip (pTrig + 11, 4));
  }
  else
    dll_log->Log (L"[FAR LOD   ]  Culling trigger not found; FAR_Culling.ini has no effect");

  // For Blink's marker: the entity table (map blocks) and the current camera
  uint8_t* pEntities =
    scan.find ( { 0x8B, 0x11, 0x85, 0xD2, 0x74,   -1, 0x8B, 0xC2, 0xC1, 0xF8, 0x08, 0x0F, 0xB7, 0xC8,
                  0x3B, 0x0D,   -1,   -1,   -1,   -1,       // cmp  ecx,[capacity]
                  0x73,   -1, 0x48, 0xC1, 0xE1, 0x04,
                  0x48, 0x03, 0x0D,   -1,   -1,   -1,   -1, // add  rcx,[table]
                  0x8B, 0x01, 0x33, 0xC2, 0xA9, 0x00, 0xFF, 0xFF, 0xFF
                }, 1, true );

  uint8_t* pCamera =
    scan.find ( { 0x48, 0x83, 0xEC, 0x38,
                  0x48, 0x8B, 0x05,   -1,   -1,   -1,   -1, // mov  rax,[camera]
                  0x4C, 0x8B, 0xD1, 0x48, 0x89, 0x44, 0x24, 0x20,
                  0x4C, 0x8D, 0x48, 0x40, 0x4C, 0x8D, 0x80, 0x58, 0x02, 0x00, 0x00, 0xE8
                }, 1, true );

  if (pCamera == nullptr) // Compat exes, without the mov r10,rcx
    pCamera =
      scan.find ( { 0x48, 0x83, 0xEC, 0x38,
                    0x48, 0x8B, 0x05,   -1,   -1,   -1,   -1, // mov  rax,[camera]
                    0x48, 0x89, 0x44, 0x24, 0x20,
                    0x4C, 0x8D, 0x48, 0x40, 0x4C, 0x8D, 0x80, 0x58, 0x02, 0x00, 0x00, 0xE8
                  }, 1, true );

  if (pEntities != nullptr && pCamera != nullptr)
  {
    far_culling.pEntityCap = reinterpret_cast <const uint32_t *> (Rip (pEntities + 16, 4));
    far_culling.ppEntities = reinterpret_cast <uint8_t* const *> (Rip (pEntities + 29, 4));
    far_culling.ppCamera   = reinterpret_cast <uint8_t* const *> (Rip (pCamera   +  7, 4));
  }
  else
    dll_log->Log (L"[FAR LOD   ]  Entity table or camera not found; Blink marks nothing on screen");

  SK_FAR_LoadCullingLists ();

  if ( MH_OK ==
         SK_CreateFuncHook ( L"NieR:Automata ShouldBeCulled", pFunc,
                               SK_FAR_ShouldBeCulled_Detour,
         static_cast_p2p <void> (&SK_FAR_ShouldBeCulled_Original) ) &&
       MH_OK == SK_EnableHook (pFunc) )
  {
    dll_log->Log ( L"[FAR LOD   ]  Manual culling @ %p (changed %p, done %p, cell %p, trigger %p:%p, entities %p, camera %p)%ws",
                     pFunc, far_culling.pChanged, far_culling.pDone, far_culling.pCell,
                       far_culling.pTrigArea, far_culling.pTrigIndex, far_culling.ppEntities, far_culling.ppCamera,
                         __FAR_DisableManualCulling ? L": disabled" : L"" );
  }

  else
    far_culling.pChanged = nullptr;
}

// One model on screen: its box, name and distance, or an arrow at the screen edge pointing to
//   it when it is outside the view
static void
SK_FAR_DrawCullingMark ( const std::string& key, const float center [3], const float half [3], ImU32 color,
                         const float view [16], const float vp [16], const float eye [3] )
{
  const ImVec2 size = ImGui::GetIO ().DisplaySize;
  ImDrawList*  draw = ImGui::GetForegroundDrawList ();

  struct clip_s { float x, y, z, w; };

  auto Clip = [&](const float p [3]) -> clip_s
  {
    return { p [0] * vp [0] + p [1] * vp [4] + p [2] * vp [ 8] + vp [12],
             p [0] * vp [1] + p [1] * vp [5] + p [2] * vp [ 9] + vp [13],
             p [0] * vp [2] + p [1] * vp [6] + p [2] * vp [10] + vp [14],
             p [0] * vp [3] + p [1] * vp [7] + p [2] * vp [11] + vp [15] };
  };

  auto Screen = [&](const clip_s& c)
  {
    return ImVec2 ( ( c.x / c.w * 0.5f + 0.5f) * size.x,
                    (-c.y / c.w * 0.5f + 0.5f) * size.y );
  };

  const float dx = center [0] - eye [0],
              dy = center [1] - eye [1],
              dz = center [2] - eye [2];

  const float distance = sqrtf (dx * dx + dy * dy + dz * dz);

  const std::string label =
    std::format ("{}  {:.0f} m", key.substr (7), distance);

  const ImU32 outline = IM_COL32 (  0,   0,   0, 200);

  auto Text = [&](ImVec2 at, const char* text)
  {
    draw->AddText (ImVec2 (at.x + 1.0f, at.y + 1.0f), outline, text);
    draw->AddText (at,                                color,   text);
  };

  const clip_s c = Clip (center);

  const bool on_screen =
    c.w > 0.05f && fabsf (c.x) <= c.w && fabsf (c.y) <= c.w;

  if (on_screen)
  {
    // The box's 12 edges, cut at the near plane
    float corner [8][3];

    for (int i = 0 ; i < 8 ; ++i)
    {
      corner [i][0] = center [0] + ((i & 1) ? half [0] : -half [0]);
      corner [i][1] = center [1] + ((i & 2) ? half [1] : -half [1]);
      corner [i][2] = center [2] + ((i & 4) ? half [2] : -half [2]);
    }

    static constexpr int edges [12][2] =
      { {0,1}, {2,3}, {4,5}, {6,7}, {0,2}, {1,3}, {4,6}, {5,7}, {0,4}, {1,5}, {2,6}, {3,7} };

    constexpr float near_w = 0.05f;

    ImVec2 top_left (FLT_MAX, FLT_MAX);

    for (const auto& edge : edges)
    {
      clip_s a = Clip (corner [edge [0]]),
             b = Clip (corner [edge [1]]);

      if (a.w < near_w && b.w < near_w)
        continue;

      auto Cut = [&](clip_s& behind, const clip_s& front)
      {
        const float t = (near_w - behind.w) / (front.w - behind.w);

        behind = { behind.x + (front.x - behind.x) * t, behind.y + (front.y - behind.y) * t,
                   behind.z + (front.z - behind.z) * t, near_w };
      };

      if (a.w < near_w) Cut (a, b);
      if (b.w < near_w) Cut (b, a);

      const ImVec2 sa = Screen (a),
                   sb = Screen (b);

      draw->AddLine (sa, sb, outline, 4.0f);
      draw->AddLine (sa, sb, color,   2.0f);

      top_left = ImVec2 (std::min ({ top_left.x, sa.x, sb.x }), std::min ({ top_left.y, sa.y, sb.y }));
    }

    top_left.x = std::clamp (top_left.x, 8.0f, std::max (8.0f, size.x - 200.0f));
    top_left.y = std::clamp (top_left.y - ImGui::GetTextLineHeight () - 4.0f, 8.0f, std::max (8.0f, size.y - 24.0f));

    Text (top_left, label.c_str ());
  }

  else
  {
    // Direction to it in view space (x right, y up), whether in front or behind
    const float vx = center [0] * view [0] + center [1] * view [4] + center [2] * view [ 8] + view [12],
                vy = center [0] * view [1] + center [1] * view [5] + center [2] * view [ 9] + view [13];

    const float len = sqrtf (vx * vx + vy * vy);

    const float ux = len > 1e-4f ?  vx / len : 0.0f,
                uy = len > 1e-4f ? -vy / len : 1.0f; // screen y points down

    // From the screen centre to the edge, less a margin
    const float margin = 48.0f;
    const float half_w = size.x * 0.5f - margin,
                half_h = size.y * 0.5f - margin;

    const float t = std::min (fabsf (ux) > 1e-4f ? half_w / fabsf (ux) : FLT_MAX,
                              fabsf (uy) > 1e-4f ? half_h / fabsf (uy) : FLT_MAX);

    const ImVec2 tip (size.x * 0.5f + ux * t, size.y * 0.5f + uy * t);

    const float  s = 22.0f;
    const ImVec2 base (tip.x - ux * s, tip.y - uy * s);
    const ImVec2 l (base.x - uy * s * 0.6f, base.y + ux * s * 0.6f),
                 r (base.x + uy * s * 0.6f, base.y - ux * s * 0.6f);

    draw->AddTriangleFilled (tip, l, r, color);
    draw->AddTriangle       (tip, l, r, outline, 2.0f);

    const ImVec2 text_size = ImGui::CalcTextSize (label.c_str ());

    ImVec2 at (base.x - ux * (text_size.x * 0.5f + 12.0f) - text_size.x * 0.5f,
               base.y - uy * (text_size.y        + 12.0f) - text_size.y * 0.5f);

    at.x = std::clamp (at.x, 8.0f, std::max (8.0f, size.x - text_size.x - 8.0f));
    at.y = std::clamp (at.y, 8.0f, std::max (8.0f, size.y - text_size.y - 8.0f));

    Text (at, label.c_str ());
  }
}

// The marks, every frame: the blinking model (yellow) and the one the mouse is over in the
//   window (cyan)
void
SK_FAR_Culling_DrawMarker (bool)
{
  if (! __FAR_DisableManualCulling)
    return;

  float       center [3], half [3];
  std::string key, hover_key;
  const char* hover_name = nullptr;

  AcquireSRWLockShared (&far_culling.lock);

  const bool found = (! far_culling.blink_key.empty ()) && far_culling.blink_found;

  if (found)
  {
    memcpy (center, far_culling.blink_center, sizeof (center));
    memcpy (half,   far_culling.blink_half,   sizeof (half));
    key = far_culling.blink_key;
  }

  // Hovered this frame or the last few
  if (far_culling.hover_name != nullptr && GetTickCount () - far_culling.hover_time < 100)
  {
    hover_key  = far_culling.hover_key;
    hover_name = far_culling.hover_name;
  }

  ReleaseSRWLockShared (&far_culling.lock);

  far_culling_s::box_s hover_box;

  const bool hover =
    hover_name != nullptr && hover_key != key && SK_FAR_GetCachedCullingBox (hover_name, hover_box);

  float view [16], vp [16], eye [3];

  if ((! (found || hover)) || (! SK_FAR_GetCullingCamera (view, vp, eye)))
    return;

  if (found)
    SK_FAR_DrawCullingMark (key, center, half, IM_COL32 (255, 210, 60, 255), view, vp, eye);

  if (hover)
    SK_FAR_DrawCullingMark (hover_key, hover_box.center, hover_box.half, IM_COL32 (80, 220, 255, 255), view, vp, eye);
}

// Debug tools, Manual Culling window (Game > Manual Culling): every model checked in the current place, what FAR
//   does with it and why, and a three-state Draw checkbox per model (draw / hide / no override)
bool
SK_FAR_Culling_Available (void)
{
  return far_culling.pChanged != nullptr && far_culling.pTrigIndex != nullptr;
}

// A copy of the current place's list, sorted by key
static std::vector <far_culling_s::model_s>
SK_FAR_GetCullingModels (void)
{
  std::vector <far_culling_s::model_s> seen;

  const uint64_t place = SK_FAR_GetCullingPlace ();

  AcquireSRWLockShared (&far_culling.seen_lock);

  if (far_culling.seen_place == place)
    seen = far_culling.seen;

  ReleaseSRWLockShared (&far_culling.seen_lock);

  std::sort (seen.begin (), seen.end (),
               [](const auto& a, const auto& b) { return a.key < b.key; });

  return seen;
}

enum class far_cull_show_e { GameHides, All, Overridden, Differs, Suspect };

static bool
SK_FAR_CullingShows (const far_culling_s::model_s& m, far_cull_show_e show, bool suspect)
{
  switch (show)
  {
    case far_cull_show_e::GameHides:  return m.game;
    case far_cull_show_e::Overridden: return m.src <= far_cull_src_e::Everywhere;
    case far_cull_show_e::Differs:    return m.game != m.hide;
    case far_cull_show_e::Suspect:    return suspect;
    default:                          return true;
  }
}

// Models FAR draws though the game hides them, that may look wrong drawn (empty: not suspect):
//   the camera is inside it (the game hides some models from inside), or another drawn model
//     fills about the same space (a stand-in and its detailed model both drawn).
//   One entry per model of seen.
static std::vector <std::string>
SK_FAR_CullingSuspects (const std::vector <far_culling_s::model_s>& seen)
{
  std::vector <std::string> why (seen.size ());

  float view [16], vp [16], eye [3];

  const bool have_eye = SK_FAR_GetCullingCamera (view, vp, eye);

  std::vector <far_culling_s::box_s> box   (seen.size ());
  std::vector <bool>                 found (seen.size (), false);

  AcquireSRWLockShared (&far_culling.box_lock);

  for (size_t i = 0 ; i < seen.size () ; ++i)
  {
    if (const auto it = far_culling.boxes.find (seen [i].game_name); it != far_culling.boxes.cend ())
    {
      box   [i] = it->second;
      found [i] = true;
    }
  }

  ReleaseSRWLockShared (&far_culling.box_lock);

  auto Volume = [](const far_culling_s::box_s& b)
  {
    return 8.0f * std::max (b.half [0], 0.01f) * std::max (b.half [1], 0.01f) * std::max (b.half [2], 0.01f);
  };

  // "inbuild" of inbuild_after: the name up to its last '_', for models made as alternatives
  auto Stem = [](const std::string& name)
  {
    std::string stem = name.substr (0, name.rfind ('_'));

    std::transform (stem.begin (), stem.end (), stem.begin (),
                      [](unsigned char c) { return static_cast <char> (std::tolower (c)); });
    return stem;
  };

  // Shared volume / combined volume
  auto Overlap = [&](const far_culling_s::box_s& a, const far_culling_s::box_s& b)
  {
    float shared = 1.0f;

    for (int k = 0 ; k < 3 ; ++k)
    {
      const float lo = std::max (a.center [k] - a.half [k], b.center [k] - b.half [k]),
                  hi = std::min (a.center [k] + a.half [k], b.center [k] + b.half [k]);

      if (hi <= lo)
        return 0.0f;

      shared *= hi - lo;
    }

    return shared / (Volume (a) + Volume (b) - shared);
  };

  for (size_t i = 0 ; i < seen.size () ; ++i)
  {
    const auto& m = seen [i];

    if (! (m.game && (! m.hide) && found [i]))
      continue;

    const auto& b = box [i];

    if ( have_eye && fabsf (eye [0] - b.center [0]) <= b.half [0] &&
                     fabsf (eye [1] - b.center [1]) <= b.half [1] &&
                     fabsf (eye [2] - b.center [2]) <= b.half [2] )
    {
      why [i] = "the camera is inside it";
      continue;
    }

    float  best      = 0.0f;
    size_t best_with = 0;

    for (size_t j = 0 ; j < seen.size () ; ++j)
    {
      if (j == i || (! found [j]) || seen [j].hide)
        continue;

      if (const float o = Overlap (b, box [j]); o > best)
      {
        best      = o;
        best_with = j;
      }
    }

    // Half the space shared, or a quarter by models named alike (inbuild_before and _after)
    if (best >= 0.5f || (best >= 0.25f && Stem (m.name) == Stem (seen [best_with].name) && Stem (m.name) != m.name))
      why [i] = std::format ("{} fills {:.0f}% of the same space", seen [best_with].name, best * 100.0f);
  }

  return why;
}

// Marks a model on screen while the mouse is over its row in the window
static void
SK_FAR_HoverCulling (const far_culling_s::model_s& m)
{
  AcquireSRWLockExclusive (&far_culling.lock);

  far_culling.hover_key  = m.key;
  far_culling.hover_name = m.game_name;
  far_culling.hover_time = GetTickCount ();

  ReleaseSRWLockExclusive (&far_culling.lock);
}

// The window's "Here" tab: the models checked at the current place
static void
SK_FAR_Culling_DrawHere (void)
{
  if (! SK_FAR_Culling_Available ())
  {
    ImGui::TextUnformatted ("Manual culling was not found in this build of the game.");
    return;
  }

  if (! __FAR_DisableManualCulling)
  {
    ImGui::TextWrapped ("Disable Manual Culling (LOD Culling, above) is off: the game hides models\n"
                        "by its own lists, and FAR does not see what it hides.");
    return;
  }

  static int  scope_sel = 0; // far_cull_scope_e
  static int  show_sel  = 0; // far_cull_show_e
  static char filter [64] = { };

  const uint64_t trig = SK_FAR_GetCullingTrigger    ();
  const int      cell = SK_FAR_GetCullingPlayerArea ();

  if (trig != UINT64_MAX)
    ImGui::Text ( "Culling trigger 0x%x:%u, map cell %04x",
                    static_cast <uint32_t> (trig >> 16), static_cast <uint32_t> (trig & 0xFFFF), cell );
  else
    ImGui::Text ("No culling trigger here, map cell %04x", cell);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Culling trigger: the game's culling volume the camera is in (area:index).\n"
                       "Map cell: as LodMod.ini numbers them in [HardFilteredModels].");

  const auto seen = SK_FAR_GetCullingModels ();

  const auto suspects = SK_FAR_CullingSuspects (seen);

  const size_t game_hides = std::count_if (seen.cbegin (), seen.cend (), [](const auto& m) { return m.game; });
  const size_t far_hides  = std::count_if (seen.cbegin (), seen.cend (), [](const auto& m) { return m.hide; });
  const size_t suspect    = std::count_if (suspects.cbegin (), suspects.cend (), [](const auto& s) { return ! s.empty (); });

  ImGui::SameLine ();
  ImGui::TextDisabled ("- %zu models: the game hides %zu, FAR %zu, %zu suspect", seen.size (), game_hides, far_hides, suspect);

  ImGui::SetNextItemWidth (ImGui::GetFontSize () * 9.0f);
  ImGui::Combo ("Overrides For", &scope_sel, "This Trigger\0This Map Cell\0Everywhere\0");

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Where the Draw checkboxes apply. A trigger's override wins over a map cell's, "
                       "which wins over one everywhere; all of them win over LodMod.ini's lists.");

  const far_cull_scope_e scope = static_cast <far_cull_scope_e> (scope_sel);

  ImGui::SameLine ();
  ImGui::SetNextItemWidth (ImGui::GetFontSize () * 10.0f);
  ImGui::Combo ("Show", &show_sel, "Hidden by the Game\0All Models\0Overridden\0Differs from the Game\0Suspect\0");

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Suspect: models FAR draws though the game hides them, where that may look wrong: "
                       "the camera is inside one, or another drawn model fills about the same space "
                       "(a stand-in drawn with its detailed model). Point at a model to mark it on screen.");

  ImGui::SameLine ();
  ImGui::SetNextItemWidth (-FLT_MIN);
  ImGui::InputTextWithHint ("##FAR_CullFilter", "Filter by name", filter, sizeof (filter));

  if (scope == far_cull_scope_e::Trigger && trig == UINT64_MAX)
    ImGui::TextColored (ImVec4 (1.f, .8f, .3f, 1.f), "No culling trigger here: overrides can be set for the map cell or everywhere.");

  if (seen.empty ())
  {
    ImGui::TextDisabled ("No models checked here yet.");
    return;
  }

  // The overrides at the chosen scope, for the checkboxes
  far_cull_list_t overrides;

  AcquireSRWLockShared (&far_culling.lock);

  if (scope == far_cull_scope_e::Trigger)
  {
    if (const auto it = far_culling.by_trigger.find (trig); it != far_culling.by_trigger.cend ())
      overrides = it->second;
  }
  else if (scope == far_cull_scope_e::Cell)
  {
    if (const auto it = far_culling.by_cell.find (cell); it != far_culling.by_cell.cend ())
      overrides = it->second;
  }
  else
    overrides = far_culling.everywhere;

  const std::string blink_key = far_culling.blink_key;

  ReleaseSRWLockShared (&far_culling.lock);

  std::string lower_filter (filter);

  std::transform (lower_filter.begin (), lower_filter.end (), lower_filter.begin (),
                    [](unsigned char c) { return static_cast <char> (std::tolower (c)); });

  const bool can_edit = ! (scope == far_cull_scope_e::Trigger && trig == UINT64_MAX);

  if (ImGui::BeginTable ("##FAR_Culled", 4, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                             ImGuiTableFlags_BordersInnerV, ImVec2 (0.0f, 0.0f)))
  {
    ImGui::TableSetupScrollFreeze (0, 1);
    ImGui::TableSetupColumn       ("Draw",  ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn       ("Model", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn       ("FAR",   ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn       ("",      ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow        ();

    for (size_t i = 0 ; i < seen.size () ; ++i)
    {
      const auto& m   = seen     [i];
      const auto& why = suspects [i];

      if (! SK_FAR_CullingShows (m, static_cast <far_cull_show_e> (show_sel), ! why.empty ()))
        continue;

      if (lower_filter [0] != '\0' && m.key.find (lower_filter) == std::string::npos)
        continue;

      ImGui::PushID          (m.key.c_str ());
      ImGui::TableNextRow    ();
      ImGui::TableNextColumn ();

      const auto it  = overrides.find (m.key);
      const auto cur = it != overrides.cend () ? it->second : far_cull_act_e::Auto;

      // Checked = draw, empty = hide, dash = no override (CheckboxFlags shows partial flags so)
      int flags = cur == far_cull_act_e::Draw ? 3 :
                  cur == far_cull_act_e::Hide ? 0 : 1;

      ImGui::BeginDisabled (! can_edit);

      if (ImGui::CheckboxFlags ("##draw", &flags, 3))
      {
        const far_cull_act_e next =
          cur == far_cull_act_e::Draw ? far_cull_act_e::Hide :
          cur == far_cull_act_e::Hide ? far_cull_act_e::Auto :
                                        far_cull_act_e::Draw;

        SK_FAR_SetCullingOverride (scope, m.key, next);
      }

      ImGui::EndDisabled ();

      if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
        SK_FAR_SetTooltip ("Draw %s: checked = always drawn, empty = always hidden, "
                           "dash = no override%s. Click to cycle.",
                             SK_FAR_CullingScopeName (scope),
                               cur == far_cull_act_e::Game ? " (here: the game decides, from FAR_Culling.ini)" : "");

      ImGui::TableNextColumn ();

      if (why.empty ())
        ImGui::TextUnformatted (m.name.c_str ());
      else
        ImGui::TextColored (ImVec4 (1.f, .6f, .2f, 1.f), "%s", m.name.c_str ());

      if (ImGui::IsItemHovered ())
      {
        SK_FAR_HoverCulling (m);

        SK_FAR_SetTooltip ("%s\nThe game %s it here.%s%s", m.key.c_str (), m.game ? "hides" : "draws",
                             why.empty () ? "" : "\nSuspect: ", why.c_str ());
      }

      ImGui::TableNextColumn ();

      const std::string status = SK_FAR_CullingStatus (m);

      if (m.hide)
        ImGui::TextUnformatted (status.c_str ());
      else
        ImGui::TextColored (ImVec4 (.4f, 1.f, .4f, 1.f), "%s", status.c_str ());

      if (ImGui::IsItemHovered ())
        SK_FAR_HoverCulling (m);

      ImGui::TableNextColumn ();

      const bool blinking = (blink_key == m.key);

      if (ImGui::SmallButton (blinking ? "Stop" : "Blink"))
        SK_FAR_BlinkCulling (blinking ? std::string () : m.key);

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("Draws and hides this model in turn for a few seconds, and marks it on screen "
                           "(its box, or an arrow at the screen edge when it is out of view).");

      ImGui::PopID ();
    }

    ImGui::EndTable ();
  }
}

// The window's "All Entries" tab: every entry of FAR_Culling.ini, wherever it applies
static void
SK_FAR_Culling_DrawEntries (void)
{
  static char filter [64] = { };

  const auto entries = SK_FAR_GetCullingEntries ();

  size_t soft_count = 0, hard_count = 0;

  AcquireSRWLockShared (&far_culling.lock);
  soft_count = far_culling.soft_count;
  hard_count = far_culling.hard_count;
  ReleaseSRWLockShared (&far_culling.lock);

  ImGui::Text ("%zu entries in FAR_Culling.ini", entries.size ());

  ImGui::SameLine ();
  ImGui::BeginDisabled (soft_count + hard_count == 0);

  static std::string import_result;

  if (ImGui::SmallButton ("Import LodMod.ini"))
  {
    size_t       skipped = 0;
    const size_t added   = SK_FAR_ImportLodModLists (skipped);

    import_result =
      std::format ("{} entries added{}", added,
                     skipped != 0 ? std::format (", {} soft entries without a model area left in LodMod.ini", skipped)
                                  : std::string ());
  }

  ImGui::EndDisabled ();

  if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
    SK_FAR_SetTooltip ("Copies LodMod.ini's lists (%zu hard, %zu soft) into FAR_Culling.ini, to change them here:\n"
                       "  hard entries become Hide for their map cell, soft ones Game everywhere.\n"
                       "Entries already in FAR_Culling.ini are kept. LodMod.ini still applies under FAR's entries, "
                       "so to undo a LodMod entry, set it to Draw or Game rather than removing it.",
                         hard_count, soft_count);

  if (! import_result.empty ())
  {
    ImGui::SameLine       ();
    ImGui::TextDisabled   ("%s", import_result.c_str ());
  }

  ImGui::SetNextItemWidth (-FLT_MIN);
  ImGui::InputTextWithHint ("##FAR_CullEntryFilter", "Filter by place, model or note", filter, sizeof (filter));

  std::string lower_filter (filter);

  std::transform (lower_filter.begin (), lower_filter.end (), lower_filter.begin (),
                    [](unsigned char c) { return static_cast <char> (std::tolower (c)); });

  auto Lower = [](std::string s)
  {
    std::transform (s.begin (), s.end (), s.begin (),
                      [](unsigned char c) { return static_cast <char> (std::tolower (c)); });
    return s;
  };

  std::vector <size_t> shown;

  for (size_t i = 0 ; i < entries.size () ; ++i)
  {
    const auto& e = entries [i];

    if ( lower_filter.empty ()                                        ||
         Lower (e.section).find (lower_filter) != std::string::npos ||
         e.key.find             (lower_filter) != std::string::npos ||
         Lower (e.note).find    (lower_filter) != std::string::npos )
      shown.push_back (i);
  }

  if (entries.empty ())
  {
    ImGui::TextDisabled ("No entries yet: set one in the Here tab, or import LodMod.ini.");
    return;
  }

  // The note being typed in (ImGui keeps its own text while the field is active)
  static std::string editing;
  static char        edit_buf [256] = { };

  if (ImGui::BeginTable ("##FAR_CullEntries", 5, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                                  ImGuiTableFlags_BordersInnerV, ImVec2 (0.0f, 0.0f)))
  {
    ImGui::TableSetupScrollFreeze (0, 1);
    ImGui::TableSetupColumn       ("Where", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn       ("Model", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn       ("FAR",   ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn       ("Note",  ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn       ("",      ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow        ();

    ImGuiListClipper clipper;
    clipper.Begin (static_cast <int> (shown.size ()));

    while (clipper.Step ())
    {
      for (int row = clipper.DisplayStart ; row < clipper.DisplayEnd ; ++row)
      {
        const auto&       e  = entries [shown [row]];
        const std::string id = e.section + "\n" + e.key;

        ImGui::PushID          (id.c_str ());
        ImGui::TableNextRow    ();
        ImGui::TableNextColumn ();
        ImGui::TextUnformatted (e.section.c_str ());

        ImGui::TableNextColumn ();
        ImGui::TextUnformatted (e.key.c_str ());

        ImGui::TableNextColumn ();

        int act = e.act == far_cull_act_e::Draw ? 0 :
                  e.act == far_cull_act_e::Hide ? 1 : 2;

        ImGui::SetNextItemWidth (ImGui::GetFontSize () * 4.5f);

        if (ImGui::Combo ("##act", &act, "Draw\0Hide\0Game\0"))
          SK_FAR_SetCullingEntry ( e.scope, e.id, e.key,
                                     act == 0 ? far_cull_act_e::Draw :
                                     act == 1 ? far_cull_act_e::Hide : far_cull_act_e::Game );

        if (ImGui::IsItemHovered ())
          SK_FAR_SetTooltip ("Draw: always drawn, Hide: always hidden, Game: the game decides.");

        ImGui::TableNextColumn  ();
        ImGui::SetNextItemWidth (-FLT_MIN);

        char  shown_buf [256];
        char* buf = edit_buf;

        if (editing != id)
        {
          strncpy_s (shown_buf, e.note.c_str (), _TRUNCATE);
          buf = shown_buf;
        }

        ImGui::InputTextWithHint ("##note", "", buf, sizeof (edit_buf));

        if (ImGui::IsItemActivated ())
        {
          editing = id;
          strncpy_s (edit_buf, buf, _TRUNCATE);
        }

        if (ImGui::IsItemDeactivated () && editing == id)
        {
          if (ImGui::IsItemDeactivatedAfterEdit ())
            SK_FAR_SetCullingNote (e.scope, e.id, e.key, buf);

          editing.clear ();
        }

        ImGui::TableNextColumn ();

        if (ImGui::SmallButton ("Remove"))
          SK_FAR_SetCullingEntry (e.scope, e.id, e.key, far_cull_act_e::Auto);

        ImGui::PopID ();
      }
    }

    ImGui::EndTable ();
  }
}

void
SK_FAR_Culling_DrawWindow (void)
{
  // The control panel's LOD Culling settings, to change them here too (saved to FAR.ini at once)
  if (SK_FAR_Culling_Installed ())
  {
    const bool open = ImGui::CollapsingHeader ("LOD Culling", ImGuiTreeNodeFlags_DefaultOpen);

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("The same settings as Debug Tools > LOD Culling in FAR's control panel.");

    if (open)
    {
      ImGui::TreePush ("");

      if (SK_FAR_Culling_DrawControls (true))
        far_prefs->write (far_prefs_file);

      ImGui::TreePop ();
    }

    ImGui::Spacing ();
  }

  if (ImGui::BeginTabBar ("##FAR_CullTabs"))
  {
    if (ImGui::BeginTabItem ("Here"))
    {
      SK_FAR_Culling_DrawHere ();
      ImGui::EndTabItem       ();
    }

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("The models the game checks where the camera is, and FAR's decision for each.");

    if (ImGui::BeginTabItem ("All Entries"))
    {
      SK_FAR_Culling_DrawEntries ();
      ImGui::EndTabItem          ();
    }

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("Every entry of FAR_Culling.ini, wherever it applies: change, remove or note them.");

    ImGui::EndTabBar ();
  }
}

// FAR.Debug culling: the window as text, and its checkboxes
//   culling [list] [hidden|all|overridden|differs]
//   culling draw|hide|auto|game <model> [trigger|cell|everywhere]
//   culling blink <model>|off
//   culling where <model>
//   culling blocks [area]
//   culling entries [text]
//   culling import
std::string
SK_FAR_Culling_Command (const std::string& what, const std::string& arg1, const std::string& arg2)
{
  if (! SK_FAR_Culling_Available ())
    return "Manual culling was not found in this build of the game";

  if (! __FAR_DisableManualCulling)
    return "Disable Manual Culling is off: the game decides, FAR records nothing";

  const auto     seen = SK_FAR_GetCullingModels ();
  const uint64_t trig = SK_FAR_GetCullingTrigger ();

  auto Lower = [](std::string s)
  {
    std::transform (s.begin (), s.end (), s.begin (),
                      [](unsigned char c) { return static_cast <char> (std::tolower (c)); });
    return s;
  };

  // By model name or 0x<area>_<name>; any 0x<area>_<name> for auto (an override elsewhere)
  auto Resolve = [&](const std::string& model) -> std::string
  {
    const std::string lower = Lower (model);

    const auto it =
      std::find_if (seen.cbegin (), seen.cend (), [&](const auto& m)
      {
        return m.key == lower || m.key.substr (7) == lower;
      });

    if (it != seen.cend ())
      return it->key;

    if (lower.size () >= 7 && lower [0] == '0' && lower [1] == 'x' && lower [6] == '_')
      return lower;

    return { };
  };

  const std::string usage =
    "culling [list] [hidden|all|overridden|differs|suspect] | culling draw|hide|auto|game <model> [trigger|cell|everywhere] | culling blink <model>|off | culling where <model> | culling blocks [area] | culling entries [text] | culling import";

  if (what == "entries")
  {
    const auto entries = SK_FAR_GetCullingEntries ();

    std::string out = std::format ("{} entries in FAR_Culling.ini", entries.size ());
    size_t      shown = 0;

    for (const auto& e : entries)
    {
      const std::string line =
        std::format ("[{}] {} = {}{}{}", e.section, e.key, SK_FAR_CullingActName (e.act),
                       e.note.empty () ? "" : " ; ", e.note);

      if ((! arg1.empty ()) && Lower (line).find (Lower (arg1)) == std::string::npos)
        continue;

      if (++shown > 200)
      {
        out += "\n  ... (more; give a text to narrow it down)";
        break;
      }

      out += "\n  " + line;
    }

    return out;
  }

  if (what == "import")
  {
    size_t       skipped = 0;
    const size_t added   = SK_FAR_ImportLodModLists (skipped);

    return std::format ("{} LodMod.ini entries added to FAR_Culling.ini{}", added,
                          skipped != 0 ? std::format (", {} soft entries without a model area left in LodMod.ini", skipped)
                                       : std::string ());
  }


  if (what == "blocks")
  {
    std::vector <far_culling_s::block_s> blocks;

    AcquireSRWLockShared (&far_culling.box_lock);
    blocks = far_culling.blocks;
    const size_t boxes = far_culling.boxes.size ();
    ReleaseSRWLockShared (&far_culling.box_lock);

    std::string out =
      std::format ("{} map blocks loaded, {} models, Resistance Camp {}", blocks.size (), boxes,
                     far_culling.camp_loaded ? "loaded" : "not loaded");

    // culling blocks <area>: that block's models, and what the game decides for them here
    if (! arg1.empty ())
    {
      const uint32_t area = static_cast <uint32_t> (strtoul (arg1.c_str (), nullptr, 16));

      std::vector <std::pair <const char*, far_culling_s::box_s>> models;

      AcquireSRWLockShared (&far_culling.box_lock);
      for (const auto& [name, box] : far_culling.boxes)
        if (box.block == area)
          models.emplace_back (name, box);
      ReleaseSRWLockShared (&far_culling.box_lock);

      std::string list = std::format ("Block {:05x}: {} models", area, models.size ());

      for (const auto& [name, box] : models)
      {
        char copy [96];

        if (! SK_FAR_CopyGameName (name, copy, sizeof (copy)))
          continue;

        const auto it =
          std::find_if (seen.cbegin (), seen.cend (), [&](const auto& m) { return m.game_name == name; });

        list += std::format ( "\n  {:<36} centre ({:.0f} {:.0f} {:.0f}) half ({:.0f} {:.0f} {:.0f}), {}", copy,
                                box.center [0], box.center [1], box.center [2], box.half [0], box.half [1], box.half [2],
                                  it == seen.cend () ? std::string ("not checked here")
                                                     : std::format ("{} - {}{}", it->key, SK_FAR_CullingStatus (*it),
                                                                      it->game ? ", the game hides it" : "") );
      }

      return list;
    }

    for (const auto& b : blocks)
      out += std::format ("\n  area {:05x} at ({:.1f} {:.1f} {:.1f}), {} models", b.area, b.pos [0], b.pos [1], b.pos [2], b.models);

    return out;
  }

  if (what == "draw" || what == "hide" || what == "auto" || what == "game")
  {
    const std::string key = Resolve (arg1);

    if (key.empty ())
      return std::format ("{} is not among the models checked here", arg1);

    far_cull_scope_e scope =
      trig != UINT64_MAX ? far_cull_scope_e::Trigger : far_cull_scope_e::Cell;

    if      (arg2 == "trigger")    scope = far_cull_scope_e::Trigger;
    else if (arg2 == "cell")       scope = far_cull_scope_e::Cell;
    else if (arg2 == "everywhere") scope = far_cull_scope_e::Everywhere;
    else if (! arg2.empty ())      return usage;

    const far_cull_act_e act =
      what == "draw" ? far_cull_act_e::Draw :
      what == "hide" ? far_cull_act_e::Hide :
      what == "game" ? far_cull_act_e::Game : far_cull_act_e::Auto;

    if (! SK_FAR_SetCullingOverride (scope, key, act))
      return "No culling trigger here: use cell or everywhere";

    return std::format ("{}: {} {} (FAR_Culling.ini)", key, SK_FAR_CullingActName (act),
                          SK_FAR_CullingScopeName (scope));
  }

  if (what == "where")
  {
    const std::string key = Resolve (arg1);

    if (key.empty ())
      return std::format ("{} is not among the models checked here", arg1);

    float center [3], half [3], view [16], vp [16], eye [3];

    if (! SK_FAR_FindCullingBox (SK_FAR_GetCullingGameName (key), center, half))
      return std::format ("{}: not found among the loaded map blocks", key);

    std::string out =
      std::format ( "{}: centre ({:.1f} {:.1f} {:.1f}), half size ({:.1f} {:.1f} {:.1f})",
                      key, center [0], center [1], center [2], half [0], half [1], half [2] );

    if (SK_FAR_GetCullingCamera (view, vp, eye))
    {
      const float w  = center [0] * vp [3] + center [1] * vp [7] + center [2] * vp [11] + vp [15];
      const float x  = center [0] * vp [0] + center [1] * vp [4] + center [2] * vp [ 8] + vp [12];
      const float y  = center [0] * vp [1] + center [1] * vp [5] + center [2] * vp [ 9] + vp [13];
      const float dx = center [0] - eye [0], dy = center [1] - eye [1], dz = center [2] - eye [2];

      out += std::format ( ", {:.0f} m from the camera, {}", sqrtf (dx * dx + dy * dy + dz * dz),
                             w > 0.05f && fabsf (x) <= w && fabsf (y) <= w
                               ? std::format ("on screen at ({:.2f} {:.2f})", x / w, y / w)
                               : std::string ("off screen") );
    }

    return out;
  }

  if (what == "blink")
  {
    if (arg1 == "off")
    {
      SK_FAR_BlinkCulling ({ });
      return "Blink stopped";
    }

    const std::string key = Resolve (arg1);

    if (key.empty ())
      return std::format ("{} is not among the models checked here", arg1);

    SK_FAR_BlinkCulling (key);

    return std::format ("Blinking {} for 6 s", key);
  }

  if (! (what.empty () || what == "list"))
    return usage;

  far_cull_show_e show = far_cull_show_e::GameHides;

  if      (arg1 == "all")        show = far_cull_show_e::All;
  else if (arg1 == "overridden") show = far_cull_show_e::Overridden;
  else if (arg1 == "differs")    show = far_cull_show_e::Differs;
  else if (arg1 == "suspect")    show = far_cull_show_e::Suspect;
  else if (! (arg1.empty () || arg1 == "hidden")) return usage;

  std::string out =
    trig != UINT64_MAX ? std::format ("Culling trigger 0x{:x}:{}", trig >> 16, trig & 0xFFFF)
                       : std::string ("No culling trigger");

  out += std::format (", map cell {:04x}, {} models checked", SK_FAR_GetCullingPlayerArea (), seen.size ());

  const auto suspects = SK_FAR_CullingSuspects (seen);

  for (size_t i = 0 ; i < seen.size () ; ++i)
  {
    const auto& m = seen [i];

    if (SK_FAR_CullingShows (m, show, ! suspects [i].empty ()))
      out += std::format ("\n  {} - {}{}{}{}", m.key, SK_FAR_CullingStatus (m), m.game ? "" : ", the game draws it",
                            suspects [i].empty () ? "" : "; suspect: ", suspects [i]);
  }

  return out;
}


// The game's manual culling was found and hooked
bool
SK_FAR_Culling_Installed (void)
{
  return far_culling.pChanged != nullptr;
}

// The LOD Culling settings, in the control panel (under Debug Tools) and at the top of the
//   Manual Culling window (in_window); true if a setting changed
bool
SK_FAR_Culling_DrawControls (bool in_window)
{
  if (! SK_FAR_Culling_Installed ())
    return false;

  bool changed = false;

  if (ImGui::Checkbox ("Disable Manual Culling", &__FAR_DisableManualCulling))
  {
    changed = true;

    far_manual_culling->store (__FAR_DisableManualCulling);

    SK_FAR_RecheckCulling ();
  }

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("The game hides map models by hand-made lists while the camera is in some "
                       "places, which shows as buildings and terrain popping in. Disabled, only "
                       "simple (distant) models stay hidden.\n\n"
                       "Some places overlap in space; the culling lists of LodMod.ini hide what "
                       "would show through ([SoftFilteredModels] and [HardFilteredModels]).");

  AcquireSRWLockShared (&far_culling.lock);
  const bool has_lists = far_culling.soft_count + far_culling.hard_count != 0;
  ReleaseSRWLockShared (&far_culling.lock);

  // Not by FAR_Culling.ini: one changed model makes that, and an import leaves some soft entries behind
  if (! has_lists)
  {
    ImGui::TextUnformatted ("Recommended with it: the LodMod.ini file from the mod LodMod.");

    if (ImGui::Button ("Open LodMod's Nexus Mods Page"))
      ShellExecuteW (nullptr, L"open", L"https://www.nexusmods.com/nierautomata/mods/165", nullptr, nullptr, SW_SHOWNORMAL);

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("Opens https://www.nexusmods.com/nierautomata/mods/165 in the web browser.\n\n"
                         "FAR only needs the mod's LodMod.ini, for its culling lists. Put it in Special K's profile "
                         "folder, the game's folder, or Documents\\My Games\\NieR_Automata (Steam) or NieR_Automata_PC "
                         "(Microsoft Store), then click Reload.");
  }

  AcquireSRWLockShared (&far_culling.lock);

  if (far_culling.list_file.empty ())
    ImGui::TextColored (ImVec4 (1.f, .8f, .3f, 1.f), "No LodMod.ini found: no culling lists");
  else
  {
    // Older versions of the file have none
    if (! has_lists)
      ImGui::TextColored (ImVec4 (1.f, .8f, .3f, 1.f), "LodMod.ini found, but without culling lists: an older version?");
    else
      ImGui::Text ("LodMod.ini: %zu soft, %zu hard culling list entries", far_culling.soft_count, far_culling.hard_count);

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("%hs", SK_WideCharToUTF8 (far_culling.list_file).c_str ());
  }

  ReleaseSRWLockShared (&far_culling.lock);

  ImGui::SameLine ();

  if (ImGui::Button ("Reload"))
  {
    SK_FAR_LoadCullingLists ();
    SK_FAR_RecheckCulling   ();
  }

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Looked for in Special K's profile folder, the game's folder, and "
                       "Documents\\My Games\\NieR_Automata[_PC].");

  // What it does, while it is on
  if (! __FAR_DisableManualCulling)
    return changed;

  // Of the current place's models
  const uint64_t place  = SK_FAR_GetCullingPlace ();
  size_t         models = 0,
                 hidden = 0;

  AcquireSRWLockShared (&far_culling.seen_lock);

  if (far_culling.seen_place == place)
  {
    models = far_culling.seen.size ();
    hidden = std::count_if (far_culling.seen.cbegin (), far_culling.seen.cend (), [](const auto& m) { return m.hide; });
  }

  ReleaseSRWLockShared (&far_culling.seen_lock);

  ImGui::Text ("Player area %04x, %zu of %zu models hidden", SK_FAR_GetCullingPlayerArea (), hidden, models);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Player area: the current map cell, as [HardFilteredModels] lists it.\n"
                       "Models: the ones the game checked in the current place, its culling trigger or else "
                       "the map cell.");

  ImGui::Checkbox ("Log Culling Decisions", &far_culling.log);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Writes each model's area, name and whether it is hidden to the log "
                       "whenever the game checks them (moving between culling areas).");

  AcquireSRWLockShared (&far_culling.lock);
  const size_t overrides = SK_FAR_CountCullingOverrides ();
  ReleaseSRWLockShared (&far_culling.lock);

  if (const uint64_t trig = SK_FAR_GetCullingTrigger (); trig != UINT64_MAX)
    ImGui::Text ( "Culling trigger 0x%x:%u, %zu FAR_Culling.ini overrides",
                    static_cast <uint32_t> (trig >> 16), static_cast <uint32_t> (trig & 0xFFFF), overrides );
  else
    ImGui::Text ("No culling trigger here, %zu FAR_Culling.ini overrides", overrides);

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ( in_window ? "Every model checked here, what the game and FAR do with it, and overrides "
                                    "to draw or hide it: the Here tab below."
                                  : "Every model checked here, what the game and FAR do with it, and overrides "
                                    "to draw or hide it: Debug Tools > Game > Manual Culling." );

  return changed;
}

// The LOD Culling section, under Debug Tools (debug_tools.cpp); true if a setting changed
bool
SK_FAR_Culling_DrawSettings (void)
{
  if ((! SK_FAR_Culling_Installed ()) || (! SK_FAR_SubHeader ("LOD Culling")))
    return false;

  ImGui::TreePush ("");
  const bool changed = SK_FAR_Culling_DrawControls (false);
  ImGui::TreePop  ();

  return changed;
}

// Graphics > Level of Detail: the control panel (in the control panel's order; true when a setting changed)
bool
SK_FAR_LOD_DrawSettings (void)
{
  const bool advanced = SK_FAR_ShowAdvancedSettings ();
  bool       changed  = false;

  UNREFERENCED_PARAMETER (advanced);

  if ((game_state.is2021 () || game_state.pLODDistance != nullptr) &&
      SK_FAR_SubHeader ("Level of Detail"))
  {
    ImGui::TreePush ("");

    if (game_state.pLODDistance != nullptr)
    {
      int dist = (__FAR_LODDistance >= 400) ? 4 : (__FAR_LODDistance >= 300) ? 3 :
                 (__FAR_LODDistance >= 200) ? 2 : (__FAR_LODDistance >= 150) ? 1 : 0;

      if ( ImGui::Combo ( "Detail Distance", &dist, "1x (Game Default)\0"
                                                     "1.5x\0"
                                                     "2x\0"
                                                     "3x\0"
                                                     "4x\0\0", 5 ) )
      {
        changed = true;

        static constexpr int percent [] = { 100, 150, 200, 300, 400 };

        __FAR_LODDistance = percent [dist];

        far_lod_dist->store (__FAR_LODDistance);

        // Installed: change the copy's multiplier; otherwise the next frame installs it
        if (__FAR_LODDistanceScale != nullptr)
           *__FAR_LODDistanceScale = static_cast <float> (__FAR_LODDistance) / 100.0f;
      }

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("How far away objects keep their detailed models. The game picks them by size "
                           "on screen, so turning the camera, which moves it around the player, swaps "
                           "nearby buildings between their detailed and simple models.\n\n"
                           "Higher values draw more detailed models.");
    }

    if ((! game_state.is2017 ()) && SK_FAR_DetailedAreas_Found ())
    {
      if (ImGui::Checkbox ("Detailed Areas Further Away", &__FAR_DetailedAreas))
      {
        changed = true;

        far_detailed_areas->store (__FAR_DetailedAreas);
      }

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("The game has only the area the player is in and the six around it in detail. "
                           "Everything further away is a very simple model, which changes into the "
                           "detailed one as the player gets closer.\n\n"
                           "This loads up to twelve more areas, to look at only: enemies, objects and "
                           "collision are still the near ones'.\n\n"
                           "Needs about 1 GB more memory and 0.5 GB more video memory. Only two areas "
                           "are added until the next loading screen.");
    }

    ImGui::TreePop ();
  }

  return changed;
}
