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
// NieR:Automata - Detailed Areas Further Away (part of the FAR plug-in)
//
//   The open world is hexagonal cells, 173 m apart.  The game has 7 of them loaded in detail: the
//     one the player is in and the 6 around it.  Everything past those is one of 7 far blocks (one
//       block for about 7 cells), in models of a few thousand triangles, so a mountain 250 m away
//         changes shape when the player crosses into the next cell.
//
//   This loads the 12 cells around the game's 7 too, to be drawn only: no collision, no objects, no
//     enemies, no scripts.  It does not load them itself: the game has one class for this (exe+7d55b0
//       makes a manager, exe+8315e0 runs it each frame; Steam's 2026 build), one manager for the near
//         cells and one for the far blocks, and FAR makes a third.  The game then opens the files,
//           makes the textures and models on its own worker thread, and puts the map block in the
//             world, with its own code.  What differs from the game's two:
//
//     - The memory: the game's pools hold 7 cells.  A cell FAR loads gets two heaps of the game's
//         kind (exe+261b90) in memory FAR allocates, as large as the cell's two files, and freed
//           with the cell.
//     - The registration: a near cell's collision, objects, scripts and rooms go into tables once its
//         files are in (exe+7c69f0, exe+7c6c30: the request's states 3, 4 and 6).  FAR's cells pass
//           those states by: FAR does what is left of them (Requests).
//     - Which: the game's picks for its managers are functions of their own.  FAR writes the slots'
//         wanted cells (Pick), one at a time, after the game's own are in.
//     - How much of it shows: a map block asks exe+7c4e50 for its cell's alpha, and the far block
//         asks the same and draws that cell's simple model by the rest.  The game answers from its
//           near cells' table; FAR's hook adds FAR's cells, so they fade in over the simple models
//             the way the game's do.
//
//   There is one copy of a cell at most.  One of FAR's that the player comes near to becomes one of the
//     game's: its request (the files) moves to the near manager's list, which registers it, and the
//       near slot gets the map block that is there instead of a new one (Arriving, the hook of
//         exe+745af0).  One of the game's the player leaves goes the other way (Departing).  For that,
//           the files of the near cells are in FAR's memory too, as the game's own has to be free for
//             the next cell at once.
//
//   The collision: a map block puts that of its files in the world by itself (exe+4ea920), and all
//     objects of the same files share one model of it, which only the end of the registration frees.  A
//       map block that outlives that would leave the game's rays searching freed memory, without end.
//         So FAR's map blocks have none: not when they start (the hook of exe+4ea920), it goes with the
//           hand-over to FAR (Departing), and comes back with the one to the game (exe+745af0's hook).
//
//   The bounced light (Enlighten): each cell with any has a layer of its own in two textures of 16
//     layers, one slot each, and the game's 7 near cells and 7 far blocks may need 14.  A cell without
//       is much too dark.  FAR makes the textures 32 layers deep once nothing uses them (a loading
//         screen; Deepen), and keeps the slots past the game's table of 16 in one of its own (the hooks
//           of exe+77bce0 and exe+78d5b0).  Until then there is room for 2 cells.
//
//   The reflections: each cell brings up to 14 cube maps, and there are 128 places for them, where one
//     that was freed stays empty for 30 frames more.  19 cells in the middle of the City Ruins have 117,
//       and a crossing needs some twice for a while.  The game does not look whether it got a place: its
//         light's worker then writes to nothing (a crash).  So cells there is no room for get their cube
//           maps later, the game's own first (the hook of exe+77c7b0).
//
//   The stand-ins: an area can have a simple model of something in another one, for where that is not
//     loaded or not shown.  The game hides models by lists (MeshControlInfo.mcu) for each place the
//       player can be in, made for its own 7 cells: with FAR's, a stand-in can be there without a list
//         that hides it, and cover what it stands for.  FAR hides it while that shows (StandIns).
//
//   The Flooded City's sea is one flat model, 10 km wide and 84 m down, in one of its areas.  From
//     there it goes through everything else that deep, such as the aliens' ship, where a jump lifts
//       the camera out of the water.  So FAR's cells come without it (Sea), as the far blocks do.
//
//   The game's stop of the map (a new stage) waits for its managers to be empty; FAR's counts as a
//     part of the near one then.  A live reload of FAR leaves the cells as they are: the state is in
//       memory of its own, and the next copy goes on with it.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Areas"
#endif

#include "patching.h"

#include <optional>
#include <unordered_map>
#include <unordered_set>

bool __FAR_DetailedAreas = far_graphics_defaults.detailed_areas; // FAR.DetailedAreas

void  __fastcall SK_FAR_DetailedAreas_Manager (uint8_t* mgr, void* fade, int* destroy, int enable);
void  __fastcall SK_FAR_DetailedAreas_Alpha   (float* alpha, int* out, uint32_t area);
void  __fastcall SK_FAR_DetailedAreas_MapEnd  (void);
int   __fastcall SK_FAR_DetailedAreas_Light   (uint8_t* lights, uint8_t* block, void* model);
void  __fastcall SK_FAR_DetailedAreas_Dark    (uint8_t* lights, uint32_t id, uint32_t area);
void  __fastcall SK_FAR_DetailedAreas_Cubes   (uint8_t* lights);
void* __fastcall SK_FAR_DetailedAreas_Object  (void* objects, const void* desc);
int   __fastcall SK_FAR_DetailedAreas_Collide (uint8_t* object, int refresh);

namespace
{
  // The map's update: mov ebx, [enable] | test eax, eax | je | lea r8, [centre] | lea rdx, [fade] |
  //   lea rcx, [near manager] | call (its pick) | ... | call (a manager's update) | ... |
  //     lea rcx, [far manager] | call (its update)
  constexpr const char* update_pattern =
    "8B 1D ?? ?? ?? ?? 85 C0 74 1A 4C 8D 05 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 "
    "?? ?? ?? ?? 44 8B CB 4C 8D 44 24 70 48 8D 15 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 39 "
    "2D ?? ?? ?? ?? 8B 1D ?? ?? ?? ?? 74 13 48 8D 15 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? "
    "44 8B CB 4C 8D 44 24 70 33 D2 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ??";

  // The same function, the player's cell: mov edx, [y] | mov r8d, 1 | mov ecx, [x] | call (its id)
  constexpr const char* cell_pattern =
    "8B 15 ?? ?? ?? ?? 41 B8 01 00 00 00 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B D5 C7 05 ?? ?? ?? ?? FF "
    "FF FF FF 48 8D 0D ?? ?? ?? ??";

  // exe+7c4e50, whole: a cell's alpha (and whether it is on its way out)
  constexpr const char* alpha_pattern =
    "83 3D ?? ?? ?? ?? 01 75 36 41 83 F8 FF 74 30 33 C0 4C 8D 0D ?? ?? ?? ?? 89 01 89 02 48 8D 05 ?? "
    "?? ?? ?? 45 39 01 74 0A 49 83 C1 0C 4C 3B C8 7C F2 C3 41 8B 41 04 89 01 41 8B 41 08 89 02 C3 33 "
    "C0 C7 01 00 00 80 3F 89 02 C3";

  // exe+7d55b0: a manager for a number of cells
  constexpr const char* create_pattern =
    "40 56 57 41 54 41 56 41 57 48 83 EC 40 48 C7 44 24 30 FE FF FF FF 48 89 5C 24 78 48 89 AC 24 80 "
    "00 00 00 4D 8B F9 4D 8B E0 48 63 EA 48 8B D9 E8 ?? ?? ?? ?? 48 8D 4B 08 E8 ?? ?? ?? ?? B8 50 00 "
    "00 00 48 F7 E5 48 C7 C1 FF FF FF FF 48 0F 40 C1 48 83 C0 10 48 0F 42 C1 48 8D 15 ?? ?? ?? ??";

  // exe+261b90: a heap in memory given to it; exe+261a90: it goes
  constexpr const char* heap_make_pattern =
    "48 89 5C 24 18 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 60 45 8B E9 49 8B F8 49 "
    "83 F8 50 0F 86 0A 02 00 00";

  constexpr const char* heap_free_pattern =
    "48 85 D2 0F 84 94 00 00 00 48 89 5C 24 08 57 48 83 EC 20 48 8B DA 49 8B F8 48 8B 52 60 48 85 D2 "
    "74 0C 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 53 68 48 85 D2";

  // A request's state 3: cmp [refs], 0 | jle | mov ecx, [work] | call (done?) | test | je |
  //   lea rcx, [work] | call (let go of it) | lea rcx, [area] | call (register) | ... | jmp
  constexpr const char* request_pattern =
    "39 6E 40 7E 6F 8B 4E 2C E8 ?? ?? ?? ?? 85 C0 0F 84 05 01 00 00 48 8D 4E 2C E8 ?? ?? ?? ?? 48 8D "
    "4E 08 E8 ?? ?? ?? ?? C7 46 30 01 00 00 00 C7 46 20 04 00 00 00 E9";

  // A request's state 1: the file's name is made, then call (is there such a file?)
  constexpr const char* open_pattern =
    "8B 41 38 4C 8D 05 ?? ?? ?? ?? 48 89 6C 24 78 48 8D 4C 24 30 48 89 B4 24 80 00 00 00 BA 20 00 00 "
    "00 8B F0 0F B7 E8 C1 EE 10 83 E6 0F 89 6C 24 28 44 8B CE 89 74 24 20 E8 ?? ?? ?? ?? 48 8D 4C 24 "
    "30 E8 ?? ?? ?? ?? 85 C0";

  // exe+7c2f40: the stage ends, the map's managers go
  constexpr const char* end_pattern =
    "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8D 1D ?? ?? ?? ?? 33 FF 48 8D 35 ?? ?? ?? ?? 90 "
    "8B 53 FC 85 D2";

  // exe+804d00: what is in a manager goes
  constexpr const char* clear_pattern =
    "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F9 48 83 C1 28 E8 ?? ?? ?? ?? 48 8B 4F 50 48 "
    "85 C9 74 05 E8 ?? ?? ?? ?? 48 8B 4F 58 48 85 C9 74 05 E8 ?? ?? ?? ?? 33 F6 C7 47 64 FF FF FF FF "
    "48 89 77 50 48 8D 4F 08 48 89 77 58";

  // exe+77bce0: a new map block's bounced light
  constexpr const char* light_pattern =
    "40 55 56 57 41 54 41 55 41 56 41 57 48 81 EC 00 05 00 00 48 C7 44 24 60 FE FF FF FF 48 89 9C 24 "
    "50 05 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 F0 04 00 00 4D 8B E8 48 8B EA 48 89 4C 24 "
    "40 8B BA B8 05 00 00 8B 9A 68 06 00 00";

  // A request's state 6: cmp [registered], 0 | je | lea rcx, [area] | call (what registering did goes) | ...
  constexpr const char* leave_pattern =
    "39 6E 30 74 17 48 8D 4E 08 E8 ?? ?? ?? ?? 48 8D 4E 10 45 33 C0 33 D2 E8";

  // A slot's state 2: mov r8d, [enable] | mov rdx, rdi | mov rcx, rbx | call (its map block) | jmp
  constexpr const char* spawn_pattern =
    "44 8B 44 24 60 48 8B D7 48 8B CB E8 ?? ?? ?? ?? E9";

  // exe+4ea920: an object's collision (the "col" of its files) comes into the world
  constexpr const char* collide_pattern =
    "48 89 6C 24 18 56 41 56 41 57 48 83 EC 50 4C 8B B1 10 06 00 00 8B EA 48 8B F1";

  // In it: lea rcx, [its collision] | test ebp, ebp | je | call (its bounds, with the next step of the
  //   collision) | jmp | call (now).  The game does that only once the object's bones have moved
  constexpr const char* bounds_pattern =
    "48 8D 8E A0 06 00 00 85 ED 74 07 E8 ?? ?? ?? ?? EB 05 E8";

  // exe+1ba420: it goes, with the next step of the collision
  constexpr const char* uncollide_pattern =
    "48 8B 01 48 85 C0 74 07 C7 40 54 01 00 00 00 48 C7 01 00 00 00 00 C3";

  // exe+78d5b0: a map block's bounced light goes
  constexpr const char* dark_pattern =
    "40 57 41 54 41 55 41 56 41 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 68 48 89 6C 24 "
    "70 48 89 74 24 78 45 8B F8 44 8B E2 4C 8B F1 48 8D B1 08 60 00 00";

  // The same: movsxd rcx, [its slot] | mov [the table of slots], ebp
  constexpr const char* dark_slot_pattern =
    "48 63 88 B4 00 00 00 41 89 AC 8E E0 BD 08 00";

  // A map block asks for its light: mov r8, rbp | lea rcx, [all the light] | mov rdx, rbx | call
  constexpr const char* lights_pattern =
    "4C 8B C5 48 8D 0D ?? ?? ?? ?? 48 8B D3 E8 ?? ?? ?? ?? 85 C0";

  // The light's second texture: 16 layers | ... | lea rcx, [it] | lea rdx, [what it is like] | call (make it)
  constexpr const char* layers_pattern =
    "48 C7 45 D3 10 00 00 00 89 75 DB C7 45 DF 03 00 00 00 48 8D 8F C8 BD 08 00 48 8D 55 C7 E8";

  // exe+797cc0, the light's update: call (exe+77c7b0: what new map blocks need) | ... | mov rcx, [Enlighten's
  //   manager] | ... | lea rcx, [another table of waits], left open: a frame-rate fix (fps_fixes.cpp, +34h) may jump there
  constexpr const char* light_update_pattern =
    "40 53 48 83 EC 20 48 8B D9 E8 ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? 48 8B "
    "0D ?? ?? ?? ?? 48 85 C9 0F 84 ?? ?? ?? ?? 48 8B 01 FF 50 10 ?? ?? ?? ?? ?? ?? ?? BA 00 02 00 00";

  // exe+472270, a map block's update: mov rsi, [its models] | mov ecx, [rdi + rsi + 14h] | and [rdi + rsi
  //   + 10h], ~1 | call (its story's state?) | ... | or [rdi + rsi + 10h], 1 | inc | add rdi, 18h |
  //     cmp ebp, [their count] | jl | mov [look at them again], 1
  constexpr const char* models_pattern =
    "48 8B B3 D0 08 00 00 8B 4C 37 14 83 64 37 10 FE E8 ?? ?? ?? ?? 85 C0 75 05 83 4C 37 10 01 FF C5 "
    "48 83 C7 18 3B AB D8 08 00 00 7C D4 C7 83 DC 08 00 00 01 00 00 00";

  // In exe+77c7b0: mov rdx, [a cube map's data] | cmp [its size], 16 | jne (none is made)
  constexpr const char* cube_make_pattern =
    "48 8B 53 28 83 7A 10 10 0F 85 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? 48 8B 01";

  // The same: mov rcx, [Enlighten's manager] | ... | call [+1D0h] (the cube map with this id) | mov rsi, rax
  constexpr const char* cube_find_pattern =
    "48 8B 0D ?? ?? ?? ?? 48 8B 01 48 8D 54 24 40 FF 90 D0 01 00 00 48 8B F0 48 85 C0";

  // A cube map's place comes free: mov [...], esi | mov [its wait], 30
  constexpr const char* cube_free_pattern =
    "89 B4 08 BC 65 08 00 42 C7 84 81 B0 63 08 00 1E 00 00 00";

  // -- The game's structures --------------------------------------------------

  constexpr uint32_t no_area = 0xFFFFFFFF;

  // The files of one cell, and their way into the game
  struct request_s
  {
    void*      pools;      // +00h
    uint32_t   loaded;     // +08h
    uint32_t   pad0;
    void*      dat;        // +10h: the files' data
    void*      dtt;        // +18h
    int32_t    state;      // +20h
    int32_t    dat_file;   // +24h
    int32_t    dtt_file;   // +28h
    int32_t    work;       // +2Ch: the worker thread making the textures and models
    int32_t    registered; // +30h
    int32_t    retry;      // +34h
    uint32_t   area;       // +38h
    int32_t    index;      // +3Ch: which of the heaps
    int32_t    refs;       // +40h
    int32_t    pad1;
    request_s* prev;       // +48h
    request_s* next;       // +50h
  };

  static_assert (sizeof (request_s) == 0x58);

  enum request_state_e { request_free = 0, request_open = 1, request_files = 2, request_work = 3, request_register = 4,
                         request_ready = 5, request_leave = 6, request_gone = 7,
                         request_far = 8 }; // 8: none of the game's, it leaves it alone

  // One of a manager's cells
  struct slot_s
  {
    request_s* request;      // +00h
    uint32_t   loaded;       // +08h: the cell it has
    uint32_t   wanted;       // +0Ch: the cell it should have
    float      position [4]; // +10h
    int32_t    moved;        // +20h
    int32_t    registered;   // +24h: its end goes into the tables of 16
    void*      entity;       // +28h
    void*      object;       // +30h
    int32_t    state;        // +38h
    int32_t    countdown;    // +3Ch
    int32_t    waiting;      // +40h
    int32_t    pad [3];
  };

  static_assert (sizeof (slot_s) == 0x50);

  enum slot_state_e { slot_idle = 0, slot_loading = 1, slot_spawning = 2, slot_shown = 3, slot_leaving = 4, slot_empty = 6,
                      slot_holding = 7 }; // 7: none of the game's, it leaves it alone

  // The game's handle of a heap
  struct heap_s
  {
    uint8_t* object;
    heap_s*  parent;
    heap_s*  child;
    heap_s*  prev;
    heap_s*  next;
    void*    fallback;
  };

  static_assert (sizeof (heap_s) == 0x30);

  // A manager (exe+7d55b0) and its requests' pool (exe+7d56c0)
  constexpr size_t o_slots      = 0x08; // slot_s [count]
  constexpr size_t o_count      = 0x10; // int
  constexpr size_t o_valid      = 0x14; // int
  constexpr size_t o_settled    = 0x18; // int: every slot shows what it should
  constexpr size_t o_busy       = 0x1C; // int: slots that are not idle
  constexpr size_t o_pools      = 0x28; // what a request points to
  constexpr size_t o_dat_heap   = 0x28; // heap_s*: for all, without the next two
  constexpr size_t o_dat_heaps  = 0x30; // heap_s [count]: one for each request
  constexpr size_t o_dtt_heap   = 0x38;
  constexpr size_t o_dtt_heaps  = 0x40;
  constexpr size_t o_own_heaps  = 0x4C; // int: use the ones for each request
  constexpr size_t o_requests   = 0x50; // request_s [count]
  constexpr size_t o_free       = 0x58; // request_s* [count]: the free ones
  constexpr size_t o_free_top   = 0x64; // int: the last one's place
  constexpr size_t o_active     = 0x68; // request_s*: a list
  constexpr size_t o_loaded     = 0x74; // int: no request is on its way
  constexpr size_t o_leave_all  = 0x7C; // int: this frame, every slot lets go

  struct fade_s
  {
    uint32_t area;
    float    alpha;
    int32_t  out;
  };

  // The game's code walks 14 entries of the table of these it is given
  constexpr int fades = 14;

  // What a new object is (exe+745af0), as far as needed here
  struct new_object_s
  {
    const char* name;
    uint32_t    id [2];
    uint8_t*    param; // +80h: a map block's cell
  };

  constexpr size_t o_param_area = 0x80;

  // An object: its files' data (+38h of that: the .dat), its collision
  constexpr size_t o_object_files     = 0x610;
  constexpr size_t o_object_collision = 0x6A0;
  constexpr size_t o_files_dat        = 0x038;

  constexpr size_t o_collision_found = 0x50; // int: it has bounds, rays and steps look into it

  // A map block's models: shown while no bit says otherwise
  struct model_s
  {
    int32_t     alpha;  // +00h: which of the block's areas' alphas it has
    const char* name;   // +08h
    uint32_t    hidden; // +10h: 1 by the story, 2 by the list for where the player is
    int32_t     story;  // +14h
  };

  static_assert (sizeof (model_s) == 0x18);

  constexpr size_t o_block_models  = 0x8D0; // model_s [count]
  constexpr size_t o_block_count   = 0x8D8; // int
  constexpr size_t o_block_refresh = 0x8DC; // int: the next update goes by the models' bits again

  constexpr uint32_t hidden_by_far = 0x40000000; // FAR's bit

  // All the bounced light (exe+10c56b0), a map block's and its place in the list
  constexpr size_t o_light_lock    = 0x06008; // CRITICAL_SECTION
  constexpr size_t o_light_locks   = 0x06030; // int: use it
  constexpr size_t o_light_count   = 0x06050; // int64: of 32
  constexpr size_t o_light_first   = 0x06060; // light_node_s*
  constexpr size_t o_light_end     = 0x06068; // light_node_s*: past the last
  constexpr size_t o_light_texture = 0x8BDB0; // texture_s [2]
  constexpr size_t o_light_slots   = 0x8BDE0; // int [16]: the layers in use

  struct light_node_s
  {
    uint8_t*      light;
    light_node_s* prev;
    light_node_s* next;
  };

  constexpr size_t o_one_id   = 0xA0; // uint32: the same for all map blocks
  constexpr size_t o_one_area = 0xA4; // uint32
  constexpr size_t o_one_slot = 0xB4; // int
  constexpr size_t o_one_made = 0xB0; // int: Enlighten has what the block needs

  // What it needs of Enlighten: two vectors, and a tree of cube maps
  constexpr size_t o_one_systems     = 0x10; // void*
  constexpr size_t o_one_systems_end = 0x20;
  constexpr size_t o_one_probes      = 0x40;
  constexpr size_t o_one_probes_end  = 0x50;
  constexpr size_t o_one_cubes       = 0x60; // cube_node_s*: the tree's own node

  struct cube_node_s
  {
    cube_node_s*   left;
    cube_node_s*   parent;
    cube_node_s*   right;
    uint8_t        pad0 [0x10];
    const uint8_t* data;  // +28h: its id (16 bytes), its size (+10h)
    uint8_t        pad1 [0x28];
    uint8_t        color; // +58h
    uint8_t        end;   // +59h: the tree's own node
  };

  static_assert (offsetof (cube_node_s, data) == 0x28 && offsetof (cube_node_s, end) == 0x59);

  // The places for all the cube maps
  constexpr size_t o_cube_count = 0x86174; // int: the cube maps of all blocks
  constexpr size_t o_cube_used  = 0x861B0; // int [128]
  constexpr size_t o_cube_waits = 0x863B0; // int [128]: frames until one that was freed may be used

  constexpr int cube_places = 128;
  constexpr int cube_spare  = 16; // that stay for the game's own cells: the most one has is 14

  struct texture_s
  {
    void*    methods;
    uint8_t* object;
    int32_t  owned;
    int32_t  pad;
  };

  static_assert (sizeof (texture_s) == 0x18);

  constexpr size_t o_texture_views = 0x68; // ID3D11Texture2D**, then its views

  struct texture_desc_s
  {
    int32_t width, height, mips, layers, format, flags, kind;
  };

  constexpr int slots_own = 16; // the game's table of layers

  // -- FAR's state, in memory that outlives this copy of FAR ------------------

  // FAR's manager's slots, and its requests: the near cells' are from these too
  constexpr int cells = 32;

  struct memory_s
  {
    uint8_t* heap;   // the game's object
    void*    base;   // the pages
    size_t   size;
    uint32_t frames; // since nothing of it is in use
  };

  struct show_s
  {
    float   alpha;
    int32_t out;
  };

  struct block_s
  {
    char     magic [8];
    uint32_t version;
    uint32_t size;

    alignas (16) uint8_t manager [0x200];

    bool     made;           // the manager is the game's to run
    void*    stage;          // the near manager's slots when it was made: another stage has others
    show_s   show    [cells];    // of each slot
    uint32_t rest    [cells];    // of each request: frames until the game may register it again
    memory_s memory  [cells][2]; // of each request
    memory_s old     [cells * 2];
    fade_s   spawned [fades];    // the game's code says here what it put in the world
    int32_t  destroy;
    int32_t  light   [slots_own]; // the layers from 16 on in use

    uint8_t  spare [0x400];
  };

  constexpr char     block_magic [8] = { 'F', 'A', 'R', 'A', 'R', 'E', 'A', 'S' };
  constexpr uint32_t block_version   = 2;

  block_s* block = nullptr;

  using Manager_pfn = void  (__fastcall *)(uint8_t* mgr, void* fade, int* destroy, int enable);
  using Alpha_pfn   = void  (__fastcall *)(float* alpha, int* out, uint32_t area);
  using MapEnd_pfn  = void  (__fastcall *)(void);
  using Light_pfn   = int   (__fastcall *)(uint8_t* lights, uint8_t* map_block, void* model);
  using Dark_pfn    = void  (__fastcall *)(uint8_t* lights, uint32_t id, uint32_t area);
  using Cubes_pfn   = void  (__fastcall *)(uint8_t* lights);
  using Object_pfn  = void* (__fastcall *)(void* objects, const new_object_s* desc);
  using Collide_pfn = int   (__fastcall *)(uint8_t* object, int refresh);

  Manager_pfn Manager_Original = nullptr;
  Alpha_pfn   Alpha_Original   = nullptr;
  MapEnd_pfn  MapEnd_Original  = nullptr;
  Light_pfn   Light_Original   = nullptr;
  Dark_pfn    Dark_Original    = nullptr;
  Cubes_pfn   Cubes_Original   = nullptr;
  Object_pfn  Object_Original  = nullptr;
  Collide_pfn Collide_Original = nullptr;

  struct
  {
    bool searched = false;
    bool found    = false;
    bool hooked   = false;

    uint8_t*   near_mgr = nullptr;
    uint8_t*   far_mgr  = nullptr;
    uint8_t*   lights   = nullptr;
    fade_s*    fade     = nullptr; // the near cells'
    const int* cell_x   = nullptr; // the player's cell
    const int* cell_y   = nullptr;
    void**     enlighten = nullptr; // its manager

    uint8_t* manager_fn = nullptr; // hooked
    uint8_t* alpha_fn   = nullptr;
    uint8_t* end_fn     = nullptr;
    uint8_t* light_fn   = nullptr;
    uint8_t* dark_fn    = nullptr;
    uint8_t* cubes_fn   = nullptr;
    uint8_t* object_fn  = nullptr;
    uint8_t* collide_fn = nullptr;

    uint32_t (__fastcall* AreaOf)     (int x, int y, int kind)                          = nullptr;
    int      (__fastcall* Create)     (uint8_t* mgr, int count, void* dat, void* dtt)   = nullptr;
    void     (__fastcall* Clear)      (uint8_t* mgr)                                    = nullptr;
    int      (__fastcall* Request)    (request_s* request)                              = nullptr;
    void     (__fastcall* Unregister) (uint32_t* area)                                  = nullptr; // &request.loaded
    int      (__fastcall* WorkDone)   (int work)                                        = nullptr;
    void     (__fastcall* WorkEnd)    (int* work)                                       = nullptr;
    uint32_t (__fastcall* FileSize)   (const char* name)                                = nullptr;
    uint8_t* (__fastcall* HeapMake)   (void*, void* base, size_t size, int parts, int flags, int kind) = nullptr;
    void     (__fastcall* HeapFree)   (void*, uint8_t* heap, heap_s* parent)            = nullptr;
    int      (__fastcall* Texture)    (texture_s* texture, const texture_desc_s* desc)  = nullptr;
    void     (__fastcall* Uncollide)  (uint8_t* collision)                              = nullptr; // &object's
    void     (__fastcall* Bounds)     (uint8_t* collision)                              = nullptr; // &object's
  } game;

  // The console (render thread) asks, the map's update (the game's thread) does
  std::atomic <int>  ask_x   { -1 }; // FAR.Debug areas load <x> <y>: this cell only
  std::atomic <int>  ask_y   { -1 };
  std::atomic <bool> ask_one { false };
  std::atomic <bool> closing { false };

  // The near manager's update runs (the game's thread), and may put cells in the world that are there
  bool near_runs = false;

  // What it took from FAR in this one
  fade_s taken [cells];
  int    takes = 0;

  // The layers of the light's textures; 0: not looked at yet
  std::atomic <int> layers { 0 };

  // The places for cube maps FAR counts with (FAR.Debug areas cubes <n>: fewer, to test)
  std::atomic <int> cube_limit { cube_places };

  // The map blocks that wait for theirs (the light's lock)
  struct cubes_s
  {
    uint8_t* light;
    uint32_t area;
    int      count;
  };

  std::vector <cubes_s> cubes_wait;
  int                   cubes_most  = 0; // places in use at once
  uint64_t              cubes_waits = 0, cubes_late = 0;

  LONGLONG last_qpc = 0;

  struct stats_s
  {
    std::atomic <uint64_t> spawned { 0 }, arrived { 0 }, departed { 0 }, left { 0 }, failed { 0 }, light { 0 }, no_light { 0 };
    std::atomic <float>    longest_ms { 0.0f }, last_ms { 0.0f };
  } stats;

  // Where the time goes (the game's thread)
  struct parts_s
  {
    float blocks = 0.0f, // making map blocks, with their light
          light  = 0.0f,
          lock   = 0.0f, // of that, waiting for another thread
          memory = 0.0f;
  };

  bool    own_runs = false; // FAR's manager's update
  parts_s parts, longest;   // this frame's, and the longest one's

  struct timed_s
  {
    float&        to;
    LARGE_INTEGER t0;

    timed_s (float& part) : to (part) { QueryPerformanceCounter (&t0); }

    ~timed_s (void)
    {
      LARGE_INTEGER t1, freq;
      QueryPerformanceCounter   (&t1);
      QueryPerformanceFrequency (&freq);

      to += static_cast <float> (static_cast <double> (t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast <double> (freq.QuadPart));
    }
  };

  // The last map blocks made, for FAR.Debug areas
  struct made_s
  {
    uint32_t area;
    bool     own;
    parts_s  cost;
  };

  constexpr int made_kept = 256;

  made_s           made_last [made_kept] = { };
  std::atomic <int> made_count { 0 };

  template <typename T> T& At (uint8_t* base, size_t offset) { return *reinterpret_cast <T *> (base + offset); }

  uint8_t*   Near      (void) { return game.near_mgr; }
  uint8_t*   Own       (void) { return block->manager; }

  slot_s*    Slots     (void) { return At <slot_s *>    (Own  (), o_slots); }
  request_s* Pool      (void) { return At <request_s *> (Own  (), o_requests); }
  slot_s*    NearSlots (void) { return At <slot_s *>    (Near (), o_slots); }
  int        NearCount (void) { return NearSlots () != nullptr ? At <int> (Near (), o_count) : 0; }

  uint8_t*
  Target (uint8_t* at, ptrdiff_t disp_at, ptrdiff_t end)
  {
    return at + end + *reinterpret_cast <const int32_t *> (at + disp_at);
  }

  bool
  Find (void)
  {
    if (game.searched)
      return game.found;

    game.searched = true;

    if (game_state.is2017 ())
      return false;

    patch_site_s update    { "map areas' update",             update_pattern,    0 };
    patch_site_s cell      { "player's area",                 cell_pattern,      0 };
    patch_site_s alpha     { "map areas' alpha",              alpha_pattern,     0 };
    patch_site_s create    { "map areas' manager",            create_pattern,    0 };
    patch_site_s make      { "heap's start",                  heap_make_pattern, 0 };
    patch_site_s free      { "heap's end",                    heap_free_pattern, 0 };
    patch_site_s request   { "map area's request",            request_pattern,   0 };
    patch_site_s leave     { "map area's end",                leave_pattern,     0 };
    patch_site_s spawn     { "map area's start",              spawn_pattern,     0 };
    patch_site_s open      { "map area's files",              open_pattern,      0 };
    patch_site_s end       { "map areas' end",                end_pattern,       0 };
    patch_site_s clear     { "map areas' manager's end",      clear_pattern,     0 };
    patch_site_s light     { "map area's light",              light_pattern,     0 };
    patch_site_s dark      { "map area's light's end",        dark_pattern,      0 };
    patch_site_s dark_slot { "map area's light's slot",       dark_slot_pattern, 0 };
    patch_site_s lights    { "map areas' light",              lights_pattern,    0 };
    patch_site_s textures  { "map areas' light's textures",   layers_pattern,    0 };
    patch_site_s collide   { "object's collision",            collide_pattern,   0 };
    patch_site_s uncollide { "object's collision's end",      uncollide_pattern, 0 };
    patch_site_s bounds    { "object's collision's bounds",   bounds_pattern,    0 };
    patch_site_s relight   { "map areas' light's update",     light_update_pattern, 0 };
    patch_site_s models    { "map area's models",             models_pattern,    0 };
    patch_site_s cube_make { "map area's reflections",        cube_make_pattern, 0 };
    patch_site_s cube_find { "map area's reflection",         cube_find_pattern, 0 };
    patch_site_s cube_free { "map area's reflection's end",   cube_free_pattern, 0 };

    for (patch_site_s* site : { &update, &cell, &alpha, &create, &make, &free, &request, &leave, &spawn, &open, &end, &clear,
                                &light, &dark, &dark_slot, &lights, &textures, &collide, &uncollide, &bounds,
                                &relight, &models, &cube_make, &cube_find, &cube_free })
    {
      if (FindSite (*site))
        continue;

      SK_LOGi0 (L"The map areas' code was not found: no Detailed Areas Further Away");
      return false;
    }

    // The offsets of the operands in the map's update
    game.near_mgr   = Target (update.addr, 0x36, 0x3A);
    game.fade       = reinterpret_cast <fade_s *> (Target (update.addr, 0x2F, 0x33));
    game.manager_fn = Target (update.addr, 0x3B, 0x3F);
    game.far_mgr    = Target (update.addr, 0x6D, 0x71);

    const bool agree =
      game.near_mgr   == Target (update.addr, 0x1B, 0x1F) &&
      game.manager_fn == Target (update.addr, 0x72, 0x76) &&
      light.addr      == Target (lights.addr, 0x0E, 0x12) &&
      Target (relight.addr, 0x21, 0x25) == Target (cube_find.addr, 0x03, 0x07) &&
      reinterpret_cast <uint8_t *> (game.fade) == Target (alpha.addr, 0x14, 0x18);

    if (! agree)
    {
      SK_LOGi0 (L"The map areas' code does not read what FAR expects: no Detailed Areas Further Away");
      return false;
    }

    game.lights = Target (lights.addr, 0x06, 0x0A);
    game.cell_y = reinterpret_cast <const int *> (Target (cell.addr, 0x02, 0x06));
    game.cell_x = reinterpret_cast <const int *> (Target (cell.addr, 0x0E, 0x12));

    game.AreaOf     = reinterpret_cast <decltype (game.AreaOf)>     (Target (cell.addr, 0x13, 0x17));
    game.Create     = reinterpret_cast <decltype (game.Create)>     (create.addr);
    game.Clear      = reinterpret_cast <decltype (game.Clear)>      (clear.addr);
    game.HeapMake   = reinterpret_cast <decltype (game.HeapMake)>   (make.addr);
    game.HeapFree   = reinterpret_cast <decltype (game.HeapFree)>   (free.addr);
    game.WorkDone   = reinterpret_cast <decltype (game.WorkDone)>   (Target (request.addr, 0x09, 0x0D));
    game.WorkEnd    = reinterpret_cast <decltype (game.WorkEnd)>    (Target (request.addr, 0x1A, 0x1E));
    game.Unregister = reinterpret_cast <decltype (game.Unregister)> (Target (leave.addr, 0x0A, 0x0E));
    game.Texture    = reinterpret_cast <decltype (game.Texture)>    (Target (textures.addr, 0x1E, 0x22));
    game.Uncollide  = reinterpret_cast <decltype (game.Uncollide)>  (uncollide.addr);
    game.Bounds     = reinterpret_cast <decltype (game.Bounds)>     (Target (bounds.addr, 0x0C, 0x10));

    // A manager's update: its first call is the one for each request
    uint8_t* call = game.manager_fn + 0x5E;

    if (*call != 0xE8)
    {
      SK_LOGi0 (L"The map areas' manager is not the one FAR knows: no Detailed Areas Further Away");
      return false;
    }

    game.Request = reinterpret_cast <decltype (game.Request)> (Target (call, 1, 5));

    // A slot's map block: the first call with mov [slot.entity], rax after it makes the object
    uint8_t* block_fn = Target (spawn.addr, 0x0C, 0x10);

    for (uint8_t* at = block_fn ; at < block_fn + 0x280 && game.object_fn == nullptr ; ++at)
      if (*at == 0xE8 && memcmp (at + 5, "\x48\x89\x43\x28", 4) == 0)
        game.object_fn = Target (at, 1, 5);

    if (game.object_fn == nullptr)
    {
      SK_LOGi0 (L"The game's way to make a map area's object was not found: no Detailed Areas Further Away");
      return false;
    }

    // "Is there such a file?" is sub rsp, 28h | call (its size) | ...
    uint8_t* exists = Target (open.addr, 0x42, 0x46);

    if (memcmp (exists, "\x48\x83\xEC\x28\xE8", 5) != 0)
    {
      SK_LOGi0 (L"The game's file size was not found: no Detailed Areas Further Away");
      return false;
    }

    game.FileSize = reinterpret_cast <decltype (game.FileSize)> (Target (exists, 5, 9));

    game.alpha_fn   = alpha.addr;
    game.end_fn     = end.addr;
    game.light_fn   = light.addr;
    game.dark_fn    = dark.addr;
    game.cubes_fn   = Target (relight.addr, 0x0A, 0x0E);
    game.enlighten  = reinterpret_cast <void **> (Target (cube_find.addr, 0x03, 0x07));
    game.collide_fn = collide.addr;

    game.found = true;

    SK_LOGi0 (L"Map areas: the near ones @ %p, the far blocks @ %p, their light @ %p", game.near_mgr, game.far_mgr, game.lights);

    return true;
  }

  struct light_lock_s
  {
    CRITICAL_SECTION* lock = nullptr;

    light_lock_s (uint8_t* lights)
    {
      if (At <int> (lights, o_light_locks) != 0)
        EnterCriticalSection (lock = &At <CRITICAL_SECTION> (lights, o_light_lock));
    }

    ~light_lock_s (void)
    {
      if (lock != nullptr)
        LeaveCriticalSection (lock);
    }
  };

  bool
  Hook (void)
  {
    if (game.hooked)
      return true;

    if ( MH_OK != SK_CreateFuncHook ( L"NieR:Automata Map Areas' Update",     game.manager_fn, SK_FAR_DetailedAreas_Manager,
                                        static_cast_p2p <void> (&Manager_Original) ) ||
         MH_OK != SK_CreateFuncHook ( L"NieR:Automata Map Area's Alpha",      game.alpha_fn,   SK_FAR_DetailedAreas_Alpha,
                                        static_cast_p2p <void> (&Alpha_Original) )   ||
         MH_OK != SK_CreateFuncHook ( L"NieR:Automata Map Areas' End",        game.end_fn,     SK_FAR_DetailedAreas_MapEnd,
                                        static_cast_p2p <void> (&MapEnd_Original) )  ||
         MH_OK != SK_CreateFuncHook ( L"NieR:Automata Map Area's Light",      game.light_fn,   SK_FAR_DetailedAreas_Light,
                                        static_cast_p2p <void> (&Light_Original) )   ||
         MH_OK != SK_CreateFuncHook ( L"NieR:Automata Map Area's Light's End", game.dark_fn,   SK_FAR_DetailedAreas_Dark,
                                        static_cast_p2p <void> (&Dark_Original) )    ||
         MH_OK != SK_CreateFuncHook ( L"NieR:Automata Map Areas' Light's Needs", game.cubes_fn, SK_FAR_DetailedAreas_Cubes,
                                        static_cast_p2p <void> (&Cubes_Original) )   ||
         MH_OK != SK_CreateFuncHook ( L"NieR:Automata New Object",            game.object_fn,  SK_FAR_DetailedAreas_Object,
                                        static_cast_p2p <void> (&Object_Original) )  ||
         MH_OK != SK_CreateFuncHook ( L"NieR:Automata Object's Collision",    game.collide_fn, SK_FAR_DetailedAreas_Collide,
                                        static_cast_p2p <void> (&Collide_Original) ) )
    {
      SK_LOGi0 (L"The map areas' functions could not be hooked: no Detailed Areas Further Away");
      game.found = false;

      return false;
    }

    {
      // Layers in use from an earlier copy of FAR whose state is gone
      const light_lock_s lock (game.lights);

      for (light_node_s* node = At <light_node_s *> (game.lights, o_light_first) ; node != At <light_node_s *> (game.lights, o_light_end) ; node = node->next)
        if (const int slot = At <int> (node->light, o_one_slot) ; slot >= slots_own && slot < slots_own * 2)
          block->light [slot - slots_own] = 1;
    }

    SK_EnableHook (game.alpha_fn);
    SK_EnableHook (game.end_fn);
    SK_EnableHook (game.light_fn);
    SK_EnableHook (game.dark_fn);
    SK_EnableHook (game.cubes_fn);
    SK_EnableHook (game.object_fn);
    SK_EnableHook (game.collide_fn);
    SK_EnableHook (game.manager_fn); // last: it makes use of the others

    game.hooked = true;

    return true;
  }

  // -- FAR's memory ------------------------------------------------------------

  constexpr wchar_t block_variable [] = L"FAR_DETAILED_AREAS_BLOCK";

  // The block an earlier copy of FAR made (a live reload), or none
  block_s*
  OldBlock (void)
  {
    wchar_t env [32] = { };

    if (GetEnvironmentVariableW (block_variable, env, static_cast <DWORD> (std::size (env))) == 0)
      return nullptr;

    auto*                    old  = reinterpret_cast <block_s *> (wcstoull (env, nullptr, 16));
    MEMORY_BASIC_INFORMATION info = { };

    if ( old == nullptr || VirtualQuery (old, &info, sizeof (info)) != sizeof (info) || info.State != MEM_COMMIT ||
         info.AllocationBase != old || memcmp (old->magic, block_magic, sizeof (block_magic)) != 0 ||
         old->version != block_version || old->size != sizeof (block_s) )
      return nullptr;

    return old;
  }

  bool
  MakeBlock (void)
  {
    if (block != nullptr)
      return true;

    if ((block = OldBlock ()) != nullptr)
      return true;

    block = reinterpret_cast <block_s *> (VirtualAlloc (nullptr, sizeof (block_s), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));

    if (block == nullptr)
      return false;

    memcpy (block->magic, block_magic, sizeof (block_magic));
    block->version = block_version;
    block->size    = sizeof (block_s);

    SetEnvironmentVariableW (block_variable, std::format (L"{:x}", reinterpret_cast <uintptr_t> (block)).c_str ());

    return true;
  }

  heap_s*
  Heaps (int kind)
  {
    return At <heap_s *> (Own (), kind == 0 ? o_dat_heaps : o_dtt_heaps);
  }

  // The game's files: wd1\g1xxyy.dat and .dtt
  uint32_t
  FindSize (uint32_t area, int kind)
  {
    char name [32];

    sprintf_s ( name, "wd%x\\g%x%04x.%s", (area >> 16) & 0xF, (area >> 16) & 0xF, area & 0xFFFF,
                  kind == 0 ? "dat" : "dtt" );

    return game.FileSize (name);
  }

  // On the game's thread only
  uint32_t
  FileSize (uint32_t area, int kind)
  {
    static std::unordered_map <uint32_t, uint32_t> known;

    const auto [it, added] = known.try_emplace (area << 1 | kind, 0);

    if (added)
      it->second = FindSize (area, kind);

    return it->second;
  }

  bool
  MakeHeap (int index, int kind, size_t bytes)
  {
    const timed_s timed (parts.memory);

    memory_s& m = block->memory [index][kind];

    // The kind the game's own pool is (the second one's holds no headers between the blocks)
    const heap_s* pool = At <heap_s *> (Near (), kind == 0 ? o_dat_heap : o_dtt_heap);

    if (pool == nullptr || pool->object == nullptr)
      return false;

    const int type = At <int> (pool->object, 0x80);

    // The loader rounds up to the disc's sectors and aligns: room to spare, not touched if not used
    m.size = (bytes + 0x200000 + 0xFFFF) & ~size_t { 0xFFFF };
    m.base = VirtualAlloc (nullptr, m.size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);

    if (m.base == nullptr)
    {
      m = { };
      return false;
    }

    m.heap = game.HeapMake (nullptr, m.base, m.size, 1, 0, type);

    if (m.heap == nullptr)
    {
      VirtualFree (m.base, 0, MEM_RELEASE);
      m = { };

      return false;
    }

    heap_s& h = Heaps (kind) [index];

    h        = { };
    h.object = m.heap;

    At <heap_s *> (m.heap, 0x38) = &h;

    return true;
  }

  // What the request with this number had: freed once the game's loader has let go of all of it
  void
  RetireHeap (int index, int kind)
  {
    memory_s& m = block->memory [index][kind];

    if (m.heap == nullptr)
      return;

    if (block->made && Heaps (kind) != nullptr)
      Heaps (kind) [index] = { };

    At <heap_s *> (m.heap, 0x38) = nullptr;

    for (memory_s& old : block->old)
    {
      if (old.heap != nullptr)
        continue;

      old        = m;
      old.frames = 0;
      m          = { };

      return;
    }

    // No room on the list: it stays allocated
    SK_LOGi0 (L"An area's memory stays allocated (%zu MB)", m.size >> 20);
    m = { };
  }

  // Each frame: heaps that nothing has been in for a while
  void
  FreeOld (void)
  {
    for (memory_s& old : block->old)
    {
      if (old.heap == nullptr)
        continue;

      if (At <volatile int> (old.heap, 0x88) != 0)
      {
        old.frames = 0;
        continue;
      }

      if (++old.frames < 60)
        continue;

      game.HeapFree (nullptr, old.heap, nullptr);
      VirtualFree   (old.base, 0, MEM_RELEASE);

      old = { };
    }
  }

  // -- The bounced light --------------------------------------------------------

  int
  UsedLayers (void)
  {
    const int32_t* slots = &At <int32_t> (game.lights, o_light_slots);

    int used = 0;

    for (int i = 0 ; i < slots_own ; ++i)
      used += (slots [i] != 0 ? 1 : 0) + (block->light [i] != 0 ? 1 : 0);

    return used;
  }

  int
  LayersOf (const texture_s& texture)
  {
    ID3D11Texture2D** views = texture.object != nullptr ? At <ID3D11Texture2D **> (texture.object, o_texture_views) : nullptr;

    if (views == nullptr || *views == nullptr)
      return 0;

    D3D11_TEXTURE2D_DESC desc = { };
    (*views)->GetDesc (&desc);

    return static_cast <int> (desc.ArraySize);
  }

  // On the render thread, while the game logic waits: 32 layers, once no map block uses the 16
  void
  Deepen (bool want)
  {
    static bool failed = false;

    texture_s* textures = &At <texture_s> (game.lights, o_light_texture);

    if (failed || textures [0].object == nullptr || textures [1].object == nullptr)
      return;

    if (layers == 0)
      layers = std::min (LayersOf (textures [0]), LayersOf (textures [1]));

    if ((! want) || layers != slots_own || At <void *> (game.lights, o_light_first) != At <void *> (game.lights, o_light_end))
      return;

    // As the game's (exe+7943f0), but for the number of layers
    texture_desc_s desc [2] = { { 512, 512, 0, slots_own * 2, 5, 0, 3 },
                                { 512, 512, 0, slots_own * 2, 0, 0, 3 } };

    failed = game.Texture (&textures [0], &desc [0]) == 0 || game.Texture (&textures [1], &desc [1]) == 0;

    if (failed)
    {
      for (int i = 0 ; i < 2 ; ++i)
      {
        desc [i].layers = slots_own;
        game.Texture (&textures [i], &desc [i]);
      }

      SK_LOGi0 (L"No larger textures for the map areas' light: only 2 of the areas further away");
      return;
    }

    layers = std::min (LayersOf (textures [0]), LayersOf (textures [1]));

    SK_LOGi0 (L"The map areas' light has %d layers now", layers.load ());
  }

  // -- The cells ----------------------------------------------------------------

  // The requests' lists
  bool
  InList (uint8_t* mgr, const request_s* request)
  {
    for (const request_s* r = At <request_s *> (mgr, o_active) ; r != nullptr ; r = r->next)
      if (r == request)
        return true;

    return false;
  }

  request_s*
  InList (uint8_t* mgr, uint32_t area)
  {
    for (request_s* r = At <request_s *> (mgr, o_active) ; r != nullptr ; r = r->next)
      if (r->area == area)
        return r;

    return nullptr;
  }

  void
  Link (uint8_t* mgr, request_s* r)
  {
    request_s*& first = At <request_s *> (mgr, o_active);

    r->prev = nullptr;
    r->next = first;

    if (first != nullptr)
      first->prev = r;

    first = r;
  }

  void
  Unlink (uint8_t* mgr, request_s* r)
  {
    if (! InList (mgr, r))
      return;

    if (r->next != nullptr)
      r->next->prev = r->prev;

    (r->prev != nullptr ? r->prev->next : At <request_s *> (mgr, o_active)) = r->next;

    r->prev = r->next = nullptr;
  }

  bool
  IsOwn (const request_s* r)
  {
    return block->made && r >= Pool () && r < Pool () + cells;
  }

  bool
  IsFree (const request_s* r)
  {
    request_s** free = At <request_s **> (Own (), o_free);

    for (int i = At <int> (Own (), o_free_top) ; i >= 0 ; --i)
      if (free [i] == r)
        return true;

    return false;
  }

  // A new one, as the game makes one (exe+8319f0, a slot's state 0)
  request_s*
  NewRequest (uint32_t area)
  {
    int& top = At <int> (Own (), o_free_top);

    if (top < 0)
      return nullptr;

    request_s*& free = At <request_s **> (Own (), o_free) [top--];
    request_s*  r    = free;
                free = nullptr;

    *r        = { };
    r->pools  = Own () + o_pools;
    r->loaded = no_area;
    r->area   = area;
    r->index  = static_cast <int> (r - Pool ());

    return r;
  }

  bool
  Idle (const slot_s& slot)
  {
    return slot.state == slot_idle && slot.loaded == no_area && slot.wanted == no_area;
  }

  // Does the game's near manager want this cell?
  slot_s*
  NearWants (uint32_t area)
  {
    for (int i = 0 ; i < NearCount () ; ++i)
      if (NearSlots () [i].wanted == area)
        return &NearSlots () [i];

    return nullptr;
  }

  // Has it, or still has?
  slot_s*
  NearHas (uint32_t area)
  {
    for (int i = 0 ; i < NearCount () ; ++i)
      if (NearSlots () [i].loaded == area && NearSlots () [i].state != slot_idle)
        return &NearSlots () [i];

    return nullptr;
  }

  slot_s*
  NearWith (const request_s* r)
  {
    for (int i = 0 ; i < NearCount () ; ++i)
      if (NearSlots () [i].request == r)
        return &NearSlots () [i];

    return nullptr;
  }

  slot_s*
  SlotWith (const request_s* r)
  {
    for (int i = 0 ; i < cells ; ++i)
      if (Slots () [i].request == r)
        return &Slots () [i];

    return nullptr;
  }

  slot_s*
  EmptySlot (void)
  {
    for (int i = 0 ; i < cells ; ++i)
      if (Idle (Slots () [i]))
        return &Slots () [i];

    return nullptr;
  }

  show_s&
  ShowOf (const slot_s* slot)
  {
    return block->show [slot - Slots ()];
  }

  // The slot lets go of its cell at once, without the game's steps
  void
  Forget (slot_s* slot)
  {
    if (slot->request != nullptr)
      --slot->request->refs;

    ShowOf (slot) = { };

    *slot        = { };
    slot->loaded = no_area;
    slot->wanted = no_area;
  }

  struct cell_s { uint32_t area; int x, y; };

  struct ring_s
  {
    cell_s cell [12];
    int    count = 0;

    const cell_s*
    Has (uint32_t area) const
    {
      for (int i = 0 ; i < count ; ++i)
        if (cell [i].area == area)
          return &cell [i];

      return nullptr;
    }
  };

  // The cells two away from the player's, the closest first
  ring_s
  Ring (void)
  {
    ring_s ring;

    const int x = *game.cell_x,
              y = *game.cell_y;

    auto add = [&](int cx, int cy)
    {
      if (cx < 0 || cy < 0)
        return;

      const uint32_t area = game.AreaOf (cx, cy, 1);

      if (area != 0 && area != no_area)
        ring.cell [ring.count++] = { area, cx, cy };
    };

    if (ask_one)
      add (ask_x, ask_y);

    else if (x >= 0 && y >= 0)
    {
      static constexpr int steps [12][2] = { {  1, 1 }, {  2, -1 }, { 1, -2 }, { -1, -1 }, { -2, 1 }, { -1, 2 },   // 300 m
                                             {  2, 0 }, {  0,  2 }, { 2, -2 }, { -2,  0 }, { 0, -2 }, { -2, 2 } }; // 346 m

      for (const auto& step : steps)
        add (x + step [0], y + step [1]);
    }

    return ring;
  }

  // FAR's cells that are to stay, and how many there may be
  int
  Staying (const ring_s& ring)
  {
    int count = 0;

    for (int i = 0 ; i < cells ; ++i)
      count += Slots () [i].wanted != no_area && ring.Has (Slots () [i].wanted) != nullptr ? 1 : 0;

    return count;
  }

  int
  MayStay (void)
  {
    return layers > slots_own ? 12 : 2;
  }

  // Where a cell's map block goes: every one the game had in did
  void
  Place (slot_s& slot, int x, int y)
  {
    slot.position [0] = static_cast <float> (x - 12) * 150.0f;
    slot.position [1] = 0.0f;
    slot.position [2] = static_cast <float> (y - 17) * 173.205078125f + static_cast <float> (x - 12) * 86.6025390625f;
    slot.position [3] = 1.0f;
  }

  // The memory for the files, once the game is about to open them
  void
  Memory (request_s* r)
  {
    if (r->state >= request_files || r->refs <= 0 || r->area == no_area)
      return;

    for (int kind = 0 ; kind < 2 ; ++kind)
    {
      if (block->memory [r->index][kind].heap != nullptr || MakeHeap (r->index, kind, FileSize (r->area, kind)))
        continue;

      ++stats.failed;
      r->retry = 60; // the game's own: tries again in that many frames
    }
  }

  // Cells whose files have no map block (only rooms and scripts): nothing for FAR to show
  std::unordered_set <uint32_t> bare;

  // Before the near manager's update: cells the player leaves become FAR's
  void
  Departing (const ring_s& ring)
  {
    for (int i = 0 ; i < NearCount () ; ++i)
    {
      slot_s&    slot = NearSlots () [i];
      request_s* r    = slot.request;

      if (slot.state != slot_shown || slot.wanted == slot.loaded || slot.loaded == no_area || slot.entity == nullptr || ! IsOwn (r))
        continue;

      const cell_s* cell = ring.Has (slot.loaded);
      slot_s*       own  = EmptySlot ();

      if (cell == nullptr || own == nullptr || Staying (ring) >= MayStay ())
        continue;

      own->request = r;
      own->loaded  = cell->area;
      own->wanted  = cell->area;
      own->entity  = slot.entity;
      own->object  = slot.object;
      own->state   = slot_shown;

      Place (*own, cell->x, cell->y);
      ++r->refs;

      ShowOf (own) = { 1.0f, 0 };

      // The game's slot ends the cell's collision model some frames from now (Unregister): the map
      //   block must not look into it any longer
      if (own->object != nullptr)
        game.Uncollide (static_cast <uint8_t *> (own->object) + o_object_collision);

      for (int f = 0 ; f < fades ; ++f)
      {
        if (game.fade [f].area != cell->area)
          continue;

        ShowOf (own).alpha = game.fade [f].alpha;
        game.fade [f]      = { no_area, 0.0f, 0 };
      }

      // The game's slot goes on without: its objects leave, and it is free for another cell
      slot.entity = nullptr;
      slot.object = nullptr;

      ++stats.departed;
    }
  }

  // A near slot waits, or it would load the cell a second time
  void
  Wait (slot_s& slot)
  {
    if (slot.state != slot_idle && slot.state != slot_empty)
      return;

    slot.state     = slot_empty;
    slot.countdown = std::max (slot.countdown, 1);
  }

  // Before the near manager's update: the files of the cells it wants, FAR's if it has them
  void
  Arriving (bool make)
  {
    for (int i = 0 ; i < NearCount () ; ++i)
    {
      slot_s&        slot = NearSlots () [i];
      const uint32_t area = slot.wanted;

      if (area == no_area || area == slot.loaded)
        continue;

      if (const request_s* there = InList (Near (), area) ; there != nullptr)
      {
        // Another slot still lets go of it
        if (IsOwn (there) && slot.state == slot_idle && NearHas (area) != nullptr)
          Wait (slot);

        continue;
      }

      request_s* r = InList (Own (), area);

      if (r == nullptr)
      {
        // It picks it up in this update
        if (make && slot.state == slot_idle && FileSize (area, 0) != 0 && (r = NewRequest (area)) != nullptr)
          Link (Near (), r);

        continue;
      }

      slot_s* own = SlotWith (r);

      const bool move =
        own != nullptr && block->rest [r->index] == 0 &&
        (own->state == slot_loading || own->state == slot_shown) && r->state != request_leave && r->state != request_gone;

      // A step of FAR's first
      if (! move)
      {
        Wait (slot);
        continue;
      }

      if (own->state == slot_loading)
        own->state = slot_holding;

      Unlink (Own (), r);

      // Its next step is the game's: collision, objects, scripts and rooms
      if (r->state == request_far || r->state == request_ready)
        r->state = request_work;

      r->registered = 0;

      Link (Near (), r);

      ++stats.arrived;
    }
  }

  // After it
  void
  Passed (void)
  {
    // The cells it took show as much as they did
    for (int i = 0 ; i < takes ; ++i)
      for (int f = 0 ; f < fades ; ++f)
        if (game.fade [f].area == taken [i].area)
          game.fade [f].alpha = std::max (game.fade [f].alpha, taken [i].alpha);

    takes = 0;

    for (int i = 0 ; i < cells ; ++i)
    {
      slot_s& own = Slots () [i];

      if (own.state == slot_shown && own.entity == nullptr && own.loaded != no_area)
      {
        bare.emplace (own.loaded);

        if (NearWith (own.request) != nullptr)
          Forget (&own);
      }

      if (own.state != slot_holding)
        continue;

      if (NearWith (own.request) != nullptr) // the game's slot has it now
        Forget (&own);

      else if (NearWants (own.loaded) == nullptr)
        own.state = slot_loading;
    }

    request_s* next = nullptr;

    for (request_s* r = At <request_s *> (Near (), o_active) ; r != nullptr ; r = next)
    {
      next = r->next;

      if (! IsOwn (r))
        continue;

      Memory (r);

      const slot_s* own = SlotWith (r);

      // The game's slot let go of it, only FAR's is left
      if (own == nullptr || own->state == slot_holding || r->refs != 1 || (NearWants (r->area) != nullptr && own->state != slot_shown))
        continue;

      if (r->state == request_ready)
      {
        // Not yet: on its way to the game's, and nothing has to go
        if (NearWants (r->area) != nullptr && block->rest [r->index] == 0 && NearHas (r->area) == nullptr)
          continue;

        if (r->registered != 0)
          game.Unregister (&r->loaded);

        block->rest [r->index] = 30;
        r->registered          = 1; // the data is there: the slot's next step looks at this
      }

      else if (r->state == request_work)
      {
        if (NearWants (r->area) != nullptr)
          continue;

        r->state      = request_far;
        r->registered = 0;
      }

      else if (r->state > request_work || NearWants (r->area) != nullptr)
        continue; // the game registers it, or it is on its way to the game's

      Unlink (Near (), r);
      Link   (Own  (), r);
    }
  }

  // Which cells the slots want, before the game's code runs them
  void
  Pick (const ring_s& ring)
  {
    for (int i = 0 ; i < cells ; ++i)
    {
      slot_s& slot = Slots () [i];

      if (slot.wanted == no_area)
        continue;

      // The game's slots take what they want of these on their own
      bool keep = (ring.Has (slot.wanted) != nullptr && ! bare.contains (slot.wanted)) || NearWants (slot.wanted) != nullptr;

      // It has one that is not FAR's
      if (const slot_s* has = NearHas (slot.wanted) ; has != nullptr && has->request != slot.request && has->state == slot_shown)
        keep = false;

      if (slot.state != slot_shown)
      {
        if (! keep && slot.state != slot_holding)
          slot.wanted = no_area;

        continue;
      }

      block->show [i].out = keep ? 0 : 1;

      if (! keep && block->show [i].alpha <= 0.0f)
        slot.wanted = no_area;
    }

    // A new one: one at a time, and the game's own first
    for (const request_s* r = At <request_s *> (Own (), o_active) ; r != nullptr ; r = r->next)
      if (r->state != request_ready)
        return;

    if (At <int> (Near (), o_loaded) == 0 || At <int> (game.far_mgr, o_loaded) == 0 || At <int> (Near (), o_settled) == 0)
      return;

    if (Staying (ring) >= MayStay () || UsedLayers () >= layers - (layers > slots_own ? 4 : 1))
      return;

    for (int i = 0 ; i < ring.count ; ++i)
    {
      const cell_s& cell = ring.cell [i];

      if (bare.contains (cell.area) || NearWants (cell.area) != nullptr || NearHas (cell.area) != nullptr)
        continue;

      bool have = false;

      for (int s = 0 ; s < cells ; ++s)
        have |= Slots () [s].wanted == cell.area || Slots () [s].loaded == cell.area;

      if (have || FileSize (cell.area, 0) == 0)
        continue;

      if (slot_s* empty = EmptySlot () ; empty != nullptr)
      {
        Place (*empty, cell.x, cell.y);
        empty->wanted = cell.area;
      }

      return;
    }
  }

  // The states of a request FAR does in the game's place: no collision, no objects, no rooms
  void
  Requests (void)
  {
    for (request_s* r = At <request_s *> (Own (), o_active) ; r != nullptr ; r = r->next)
    {
      Memory (r);

      // The worker thread has it: the game's next step would register the cell
      if (r->state == request_work)
        r->state = request_far;

      if (r->state == request_far)
      {
        if (r->refs <= 0)
        {
          r->registered = 0;
          r->state      = request_leave;
        }

        else if (game.WorkDone (r->work))
        {
          game.WorkEnd (&r->work);

          r->registered = 1; // the data is there: the slot's next step looks at this
          r->state      = request_ready;
        }
      }

      // On its way out: nothing was registered
      if (r->state == request_leave)
      {
        r->registered = 0;
        r->dat        = nullptr;
        r->dtt        = nullptr;
      }
    }

    // Requests the game is done with
    for (int i = 0 ; i < cells ; ++i)
    {
      request_s* r = Pool () + i;

      if (block->rest [i] > 0)
        --block->rest [i];

      if (InList (Own (), r) || InList (Near (), r))
        continue;

      // One the near manager had: it only puts its own back
      if (! IsFree (r))
      {
        *r       = { };
        r->area  = no_area;
        r->index = -1;

        At <request_s **> (Own (), o_free) [++At <int> (Own (), o_free_top)] = r;
      }

      for (int kind = 0 ; kind < 2 ; ++kind)
        RetireHeap (i, kind);
    }
  }

  // As the game's (0.05 a frame at 60 FPS), by time
  void
  Fade (void)
  {
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter   (&now);
    QueryPerformanceFrequency (&freq);

    const double seconds = last_qpc != 0 ? static_cast <double> (now.QuadPart - last_qpc) / static_cast <double> (freq.QuadPart) : 0.0;
    last_qpc = now.QuadPart;

    const float step = static_cast <float> (std::clamp (seconds, 0.0, 0.1) * 3.0);

    for (int i = 0 ; i < cells ; ++i)
    {
      show_s& show = block->show [i];

      if (Slots () [i].state == slot_shown)
        show.alpha = std::clamp (show.alpha + (show.out != 0 ? -step : step), 0.0f, 1.0f);
      else
        show = { };
    }
  }

  bool
  MakeManager (void)
  {
    if (block->made)
      return true;

    memset (block->manager, 0, sizeof (block->manager));

    if (game.Create (Own (), cells, At <void *> (Near (), o_dat_heap), At <void *> (Near (), o_dtt_heap)) == 0)
    {
      SK_LOGi0 (L"The game could not make a manager for the areas further away");
      return false;
    }

    At <int> (Own (), o_own_heaps) = 1;

    memset (block->show, 0, sizeof (block->show));
    memset (block->rest, 0, sizeof (block->rest));

    block->stage = NearSlots ();
    block->made  = true;

    SK_LOGi0 (L"Detailed areas further away: started");

    return true;
  }

  // Nothing of it is in the world or on its way, and none of the game's cells use its memory
  bool
  Empty (void)
  {
    if (! block->made)
      return true;

    if (At <int> (Own (), o_free_top) != cells - 1)
      return false;

    for (int i = 0 ; i < cells ; ++i)
      if (! Idle (Slots () [i]))
        return false;

    return true;
  }

  // At once: the stage ends, or it did without this
  void
  ClearManager (void)
  {
    if (! block->made)
      return;

    const bool same = block->stage == NearSlots ();

    for (int i = 0 ; i < cells ; ++i)
    {
      slot_s& slot = Slots () [i];

      // Another stage than the one its map blocks were in: those went with it
      if (! same)
        slot.entity = nullptr;

      slot.request = nullptr;
    }

    for (int i = 0 ; same && i < NearCount () ; ++i)
      if (IsOwn (NearSlots () [i].request))
        NearSlots () [i].request = nullptr;

    for (int i = 0 ; i < cells ; ++i)
    {
      request_s* r = Pool () + i;

      if (IsFree (r))
        continue;

      Unlink (Own  (), r);
      Unlink (Near (), r);

      r->refs       = 0;
      r->registered = 0;
      r->dat        = nullptr;
      r->dtt        = nullptr;

      if (r->state != request_gone)
      {
        r->state = request_leave;
        game.Request (r); // lets go of the files
      }
    }

    for (int i = 0 ; i < cells ; ++i)
      for (int kind = 0 ; kind < 2 ; ++kind)
        RetireHeap (i, kind);

    game.Clear (Own ()); // the map blocks go

    block->made = false;

    SK_LOGi0 (L"Detailed areas further away: stopped");
  }

  bool
  Wanted (void)
  {
    return __FAR_DetailedAreas || ask_one;
  }

  // Is there something to do this frame?
  bool
  Ready (bool want)
  {
    if (closing || (block == nullptr && ((! want) || (! MakeBlock ()))))
      return false;

    FreeOld ();

    // A stage that ended while no copy of FAR was looking
    if (block->made && block->stage != NearSlots ())
      ClearManager ();

    return block->made || (want && At <int> (Near (), o_valid) != 0 && MakeManager ());
  }

  // -- The stand-ins ------------------------------------------------------------

  // What has one, and where (an area without its first digit: a cell's files differ by the story)
  struct stand_in_s
  {
    uint32_t    area;
    const char* name;
    uint32_t    real_area;
    const char* real_name;
  };

  constexpr stand_in_s stand_ins [] =
  {
    { 0x1319, "g11420_dummybuild", 0x1420, "nolowmap_campbuild5" }, // at the Resistance Camp
  };

  // The map blocks of an area that are in the world: the game's, then FAR's
  template <typename F>
  void
  EachShown (uint32_t area, F&& f)
  {
    auto look = [&](slot_s* slots, int count)
    {
      for (int i = 0 ; i < count ; ++i)
        if (slots [i].state == slot_shown && slots [i].loaded != no_area && (slots [i].loaded & 0xFFFF) == area &&
            slots [i].entity != nullptr && slots [i].object != nullptr)
          f (slots [i]);
    };

    look (NearSlots (), NearCount ());
    look (Slots     (), cells);
  }

  model_s*
  ModelOf (const slot_s& slot, const char* name)
  {
    auto* object = static_cast <uint8_t *> (slot.object);

    model_s* models = At <model_s *> (object, o_block_models);

    if (models == nullptr)
      return nullptr;

    for (int i = 0 ; i < At <int> (object, o_block_count) ; ++i)
      if (models [i].name != nullptr && strcmp (models [i].name, name) == 0)
        return &models [i];

    return nullptr;
  }

  void
  SetHidden (const slot_s& slot, model_s* model, bool hide)
  {
    if (((model->hidden & hidden_by_far) != 0) == hide)
      return;

    model->hidden ^= hidden_by_far;
    At <int> (static_cast <uint8_t *> (slot.object), o_block_refresh) = 1;
  }

  int stand_ins_hidden = 0; // for FAR.Debug areas

  // The game's cells too: it shows both in places.  hide false: as the game has them
  void
  StandIns (bool hide)
  {
    int count = 0;

    for (const stand_in_s& s : stand_ins)
    {
      bool shows = false; // what it stands for, without any of the far block's model left

      if (hide)
      {
        EachShown (s.real_area, [&](const slot_s& slot)
        {
          float alpha = 0.0f;
          int   out   = 0;

          SK_FAR_DetailedAreas_Alpha (&alpha, &out, slot.loaded);

          // As exe+472270 does it
          if (out == 0)
            alpha *= 2.0f;

          const model_s* model = ModelOf (slot, s.real_name);

          shows |= alpha >= 1.0f && model != nullptr && model->hidden == 0;
        });
      }

      EachShown (s.area, [&](const slot_s& slot)
      {
        model_s* model = ModelOf (slot, s.name);

        if (model == nullptr)
          return;

        count += shows ? 1 : 0;

        SetHidden (slot, model, shows);
      });
    }

    stand_ins_hidden = count;
  }

  // -- The sea ------------------------------------------------------------------

  constexpr uint32_t    sea_area = 0x1520;
  constexpr const char* sea_name = "nolowmap_bg0410_sea";

  int seas_hidden = 0; // for FAR.Debug areas

  // In FAR's cells only: one that becomes the game's gets it back
  void
  Sea (void)
  {
    int count = 0;

    EachShown (sea_area, [&](const slot_s& slot)
    {
      model_s* model = ModelOf (slot, sea_name);

      if (model == nullptr)
        return;

      const bool own = &slot >= Slots () && &slot < Slots () + cells;

      count += own ? 1 : 0;

      SetHidden (slot, model, own);
    });

    seas_hidden = count;
  }

  // -- The reflections ---------------------------------------------------------

  // The cube maps the game makes for a map block: those of a side of 16
  template <typename F>
  void
  EachCube (const cube_node_s* node, F&& f)
  {
    if (node->end != 0)
      return;

    EachCube (node->left, f);

    if (At <const int> (const_cast <uint8_t *> (node->data), 0x10) == 16)
      f (node->data);

    EachCube (node->right, f);
  }

  int
  CubesOf (uint8_t* light)
  {
    int count = 0;

    EachCube (At <cube_node_s *> (light, o_one_cubes)->parent, [&](const uint8_t*) { ++count; });

    return count;
  }

  // The places in use, and those that wait after one
  std::pair <int, int>
  CubePlaces (uint8_t* lights)
  {
    const int* used  = &At <int> (lights, o_cube_used);
    const int* waits = &At <int> (lights, o_cube_waits);

    std::pair <int, int> count { 0, 0 };

    for (int i = 0 ; i < cube_places ; ++i)
    {
      count.first  += used [i] != 0                   ? 1 : 0;
      count.second += used [i] == 0 && waits [i] >  0 ? 1 : 0;
    }

    return count;
  }

  // A cell only FAR has
  bool
  OnlyOwn (uint32_t area)
  {
    if (block == nullptr || (! block->made) || NearWants (area) != nullptr || NearHas (area) != nullptr)
      return false;

    for (int i = 0 ; i < cells ; ++i)
      if (Slots () [i].loaded == area || Slots () [i].wanted == area)
        return true;

    return false;
  }

  // Blocks that waited when an earlier copy of FAR went (a live reload): they have cube maps, and
  //   Enlighten knows none of them
  void
  FindWaiting (uint8_t* lights)
  {
    void* enlighten = *game.enlighten;

    if (enlighten == nullptr)
      return;

    auto CubeWith = (*reinterpret_cast <void* (__fastcall ***)(void *, const void *)> (enlighten)) [0x1D0 / sizeof (void *)];

    for (light_node_s* node = At <light_node_s *> (lights, o_light_first) ; node != At <light_node_s *> (lights, o_light_end) ; node = node->next)
    {
      if (At <int> (node->light, o_one_made) == 0)
        continue;

      int count = 0, known = 0;

      EachCube (At <cube_node_s *> (node->light, o_one_cubes)->parent, [&](const uint8_t* data)
      {
        alignas (16) uint8_t id [16];
        memcpy (id, data, sizeof (id));

        ++count;
        known += CubeWith (enlighten, id) != nullptr ? 1 : 0;
      });

      if (count > 0 && known == 0)
        cubes_wait.push_back ({ node->light, At <uint32_t> (node->light, o_one_area), count });
    }
  }

  // FAR's own manager. leaving: the map stops, every one of its cells goes
  void
  Update (const ring_s& ring, bool enable, bool leaving)
  {
    parts    = { };
    own_runs = true;

    Pick (ring);
    Fade ();

    block->destroy = 1;

    for (fade_s& f : block->spawned)
      f = { no_area, 0.0f, 0 };

    Requests         ();
    Manager_Original (Own (), block->spawned, &block->destroy, enable && (! leaving) ? 1 : 0);
    Requests         ();

    own_runs = false;

    for (int i = 0 ; i < cells ; ++i)
    {
      slot_s& slot = Slots () [i];

      // The game's tables have nothing of these cells to let go of
      slot.registered = 0;

      for (const fade_s& f : block->spawned)
      {
        if (f.area == no_area || f.area != slot.loaded)
          continue;

        block->show [i] = { f.alpha, 0 };
        ++stats.spawned;
      }
    }

    if (leaving)
    {
      // The game waits with the stage's end while the near manager has busy slots
      if (! Empty ())
        ++At <int> (Near (), o_busy);
    }

    else if ((! Wanted ()) && Empty ())
      ClearManager ();
  }
}

// A map manager's update: the near cells' with FAR's around it
void
__fastcall
SK_FAR_DetailedAreas_Manager (uint8_t* mgr, void* fade, int* destroy, int enable)
{
  if (mgr != game.near_mgr)
  {
    Manager_Original (mgr, fade, destroy, enable);
    return;
  }

  const bool leaving = At <int> (mgr, o_leave_all) != 0; // the game's code clears it
  const bool want    = Wanted () && enable != 0 && (! leaving);

  LARGE_INTEGER t0, t1, t2, t3, freq;
  QueryPerformanceCounter (&t0);

  const bool ready = Ready (want);

  ring_s ring;

  if (ready && want)
    Departing (ring = Ring ());

  if (ready && enable != 0 && (! leaving))
    Arriving (want);

  QueryPerformanceCounter (&t1);

  near_runs = ready;
  Manager_Original (mgr, fade, destroy, enable);
  near_runs = false;

  QueryPerformanceCounter (&t2);

  if (! ready)
  {
    stats.last_ms = 0.0f;
    return;
  }

  Passed   ();
  StandIns (Wanted () && ! leaving);
  Sea      ();
  Update   (ring, enable != 0, leaving);

  QueryPerformanceCounter   (&t3);
  QueryPerformanceFrequency (&freq);

  const float ms =
    static_cast <float> (static_cast <double> ((t1.QuadPart - t0.QuadPart) + (t3.QuadPart - t2.QuadPart)) * 1000.0 / static_cast <double> (freq.QuadPart));

  stats.last_ms = ms;

  if (ms > stats.longest_ms)
  {
    stats.longest_ms = ms;
    longest          = parts;
  }

  if (ms > 50.0f)
    SK_LOGi0 ( L"Detailed areas further away: %.0f ms in one frame (before the game's update %.0f; map blocks %.0f, of that light %.0f; memory %.0f)",
                 ms, static_cast <double> (t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast <double> (freq.QuadPart),
                 parts.blocks, parts.light, parts.memory );
}

// A new object (exe+745af0).  A near cell FAR has in the world already: the game's slot gets that one
void*
__fastcall
SK_FAR_DetailedAreas_Object (void* objects, const void* what)
{
  const auto* desc = static_cast <const new_object_s *> (what);

  if (near_runs && desc->param != nullptr && desc->name != nullptr && strcmp (desc->name, "MapInstance") == 0)
  {
    const uint32_t area = At <uint32_t> (desc->param, o_param_area);

    for (int i = 0 ; i < cells ; ++i)
    {
      slot_s& own = Slots () [i];

      if (own.loaded != area || own.state != slot_shown || own.entity == nullptr)
        continue;

      bool asks = false;

      for (int s = 0 ; s < NearCount () ; ++s)
        asks |= NearSlots () [s].request == own.request && NearSlots () [s].loaded == area && NearSlots () [s].state == slot_spawning;

      if (! asks)
        continue;

      void* entity = own.entity;
      auto* object = static_cast <uint8_t *> (own.object);

      // FAR's had no collision. The game's code leaves a new one without bounds until the object's bones
      //   move, and nothing looks into it until it has them: a map block's moved when it was made, so the
      //   player would fall through
      if (object != nullptr && Collide_Original (object, 1) != 0)
        game.Bounds (object + o_object_collision);

      taken [takes++] = { area, ShowOf (&own).alpha, 0 };

      Forget (&own);

      return entity;
    }
  }

  if (! (near_runs || own_runs))
    return Object_Original (objects, desc);

  const parts_s before = parts;
  void*         entity = nullptr;

  {
    const timed_s timed (parts.blocks);
    entity = Object_Original (objects, desc);
  }

  if (desc->param != nullptr)
  {
    made_s& m = made_last [made_count % made_kept];

    m = { At <uint32_t> (desc->param, o_param_area), own_runs,
            { parts.blocks - before.blocks, parts.light - before.light, parts.lock - before.lock, 0.0f } };

    ++made_count;
  }

  return entity;
}

// An object's collision (exe+4ea920).  FAR's map blocks get none: the game would share its model with
//   every other one of the same files, and only end it with what else is registered for a cell
int
__fastcall
SK_FAR_DetailedAreas_Collide (uint8_t* object, int refresh)
{
  const uint8_t* files = At <uint8_t *> (object, o_object_files);

  if (files != nullptr && block != nullptr && block->made)
  {
    const void* dat = *reinterpret_cast <void* const *> (files + o_files_dat);

    for (const request_s* r = At <request_s *> (Own (), o_active) ; dat != nullptr && r != nullptr ; r = r->next)
      if (r->dat == dat)
        return 0; // as without a "col"
  }

  return Collide_Original (object, refresh);
}

// How much of a cell shows: the game's near ones', or FAR's
void
__fastcall
SK_FAR_DetailedAreas_Alpha (float* alpha, int* out, uint32_t area)
{
  Alpha_Original (alpha, out, area);

  if (block == nullptr || (! block->made) || area == no_area)
    return;

  for (int i = 0 ; i < cells ; ++i)
  {
    const slot_s& slot = Slots () [i];

    if (slot.loaded != area || slot.state != slot_shown || slot.entity == nullptr || block->show [i].alpha <= *alpha)
      continue;

    *alpha = block->show [i].alpha;
    *out   = block->show [i].out;

    return;
  }
}

// The stage ends
void
__fastcall
SK_FAR_DetailedAreas_MapEnd (void)
{
  if (block != nullptr)
    ClearManager ();

  MapEnd_Original ();
}

// A new map block's bounced light (exe+77bce0): past the 16 layers of the game's table, from FAR's
int
__fastcall
SK_FAR_DetailedAreas_Light (uint8_t* lights, uint8_t* map_block, void* model)
{
  const timed_s           timed (parts.light);
  std::optional <timed_s> waits (std::in_place, parts.lock);
  const light_lock_s      lock  (lights);

  waits.reset ();

  int32_t* slots = &At <int32_t> (lights, o_light_slots);
  bool     more  = block != nullptr && layers > slots_own;

  for (int i = 0 ; i < slots_own ; ++i)
    more &= slots [i] != 0;

  int32_t own [slots_own];

  if (more)
  {
    memcpy (own,   slots,        sizeof (own));
    memcpy (slots, block->light, sizeof (own));
  }

  const int64_t before = At <int64_t> (lights, o_light_count);
  const int     result = Light_Original (lights, map_block, model);

  if (more)
  {
    // The new one is the first of the list
    if (At <int64_t> (lights, o_light_count) > before)
      At <int> (At <light_node_s *> (lights, o_light_first)->light, o_one_slot) += slots_own;

    memcpy (block->light, slots, sizeof (own));
    memcpy (slots,        own,   sizeof (own));
  }

  ++(result != 0 ? stats.light : stats.no_light);

  return result;
}

// It goes (exe+78d5b0): a layer past the game's table is FAR's to free
void
__fastcall
SK_FAR_DetailedAreas_Dark (uint8_t* lights, uint32_t id, uint32_t area)
{
  const light_lock_s lock (lights);

  for (light_node_s* node = At <light_node_s *> (lights, o_light_first) ; node != At <light_node_s *> (lights, o_light_end) ; node = node->next)
  {
    if (At <uint32_t> (node->light, o_one_id) != id || At <uint32_t> (node->light, o_one_area) != area)
      continue;

    int& slot = At <int> (node->light, o_one_slot);

    if (slot >= slots_own)
    {
      if (block != nullptr && slot < slots_own * 2)
        block->light [slot - slots_own] = 0;

      slot = -1; // the game's code clears the number before its table: unused
    }

    break;
  }

  Dark_Original (lights, id, area);
}

// What new map blocks need of Enlighten is made (exe+77c7b0, each frame): without the cube maps of those
//   there is no room for, and with only the cube maps of those that waited for it
void
__fastcall
SK_FAR_DetailedAreas_Cubes (uint8_t* lights)
{
  const light_lock_s lock (lights);

  if (static bool looked = false ; ! std::exchange (looked, true))
    FindWaiting (lights);

  auto each = [&](auto&& f)
  {
    for (light_node_s* node = At <light_node_s *> (lights, o_light_first) ; node != At <light_node_s *> (lights, o_light_end) ; node = node->next)
      f (node->light);
  };

  // Those that are gone (a new block may have the memory of one)
  std::erase_if (cubes_wait, [&](const cubes_s& wait)
  {
    bool there = false;

    each ([&](uint8_t* light)
    {
      there |= light == wait.light && At <uint32_t> (light, o_one_area) == wait.area && At <int> (light, o_one_made) != 0;
    });

    return ! there;
  });

  bool any = ! cubes_wait.empty ();

  each ([&](uint8_t* light) { any |= At <int> (light, o_one_made) == 0; });

  if (! any)
  {
    Cubes_Original (lights);
    return;
  }

  static cube_node_s none = { &none, &none, &none, { }, nullptr, { }, 1, 1 };

  struct without_s { uint8_t* light; cube_node_s* cubes; int count; };
  struct only_s    { uint8_t* light; void* systems_end; void* probes_end; };

  std::vector <without_s> without;
  std::vector <only_s>    only;

  const auto [used, waits] = CubePlaces (lights);

  int  free  = cube_limit - used - waits;
  bool short_of = false; // one of the game's own waits

  for (const bool own : { false, true })
  {
    each ([&](uint8_t* light)
    {
      const uint32_t area = At <uint32_t> (light, o_one_area);

      if (OnlyOwn (area) != own)
        return;

      const bool fresh = At <int> (light, o_one_made) == 0;
      const auto wait  = std::find_if (cubes_wait.begin (), cubes_wait.end (), [&](const cubes_s& w) { return w.light == light; });

      if ((! fresh) && wait == cubes_wait.end ())
        return;

      const int count = CubesOf (light);

      if (count == 0)
        return;

      const bool fits = own ? (! short_of) && count <= free - cube_spare
                            :                 count <= free;

      if (fits)
        free -= count;
      else
        short_of |= ! own;

      if (fresh && ! fits)
      {
        without.push_back ({ light, std::exchange (At <cube_node_s *> (light, o_one_cubes), &none), count });
        cubes_wait.push_back ({ light, area, count });
        ++cubes_waits;
      }

      else if (fits && ! fresh)
      {
        only.push_back ({ light, std::exchange (At <void *> (light, o_one_systems_end), At <void *> (light, o_one_systems)),
                                 std::exchange (At <void *> (light, o_one_probes_end),  At <void *> (light, o_one_probes)) });

        At <int> (light,  o_one_made)    = 0;
        At <int> (lights, o_cube_count) -= count; // the game counts them now

        cubes_wait.erase (wait);
        ++cubes_late;
      }
    });
  }

  Cubes_Original (lights);

  for (const without_s& w : without)
  {
    At <cube_node_s *> (w.light, o_one_cubes)   = w.cubes;
    At <int>           (lights,  o_cube_count) += w.count; // the block's end takes them off
  }

  for (const only_s& o : only)
  {
    At <void *> (o.light, o_one_systems_end) = o.systems_end;
    At <void *> (o.light, o_one_probes_end)  = o.probes_end;
  }

  cubes_most = std::max (cubes_most, CubePlaces (lights).first);
}

// FAR.Debug areas cubes <n>: as if there were only so many places for cube maps
void
SK_FAR_DetailedAreas_CubeLimit (int n)
{
  cube_limit = n > 0 ? std::min (n, cube_places) : cube_places;
}

// The checkbox: the build has the map areas' code
bool
SK_FAR_DetailedAreas_Found (void)
{
  return Find ();
}

// At the end of each frame, on the render thread, while the game logic waits to be resumed
void
SK_FAR_DetailedAreas_EndFrame (void)
{
  if (closing)
    return;

  if (! game.hooked)
  {
    if (! game.searched)
    {
      if ((! Wanted ()) && OldBlock () == nullptr)
        return;

      if (! Find ())
        return;

      block = OldBlock (); // cells an earlier copy of FAR loaded (a live reload)
    }

    if (! (game.found && (Wanted () || block != nullptr) && MakeBlock () && Hook ()))
      return;
  }

  if (layers <= slots_own)
    Deepen (Wanted ());
}

// Before a reload: the cells stay as they are for the next copy of FAR (no hook of this one's runs)
void
SK_FAR_DetailedAreas_Shutdown (void)
{
  closing = true;
}

// FAR.Debug areas load <x> <y>: this one cell; areas auto: what the setting says
void
SK_FAR_DetailedAreas_LoadOne (bool one, int x, int y)
{
  ask_x   = x;
  ask_y   = y;
  ask_one = one;
}

// FAR.Debug areas
std::string
SK_FAR_DetailedAreas_Status (void)
{
  if (! Find ())
    return "Detailed Areas Further Away: the map areas' code is not in this build";

  std::string text = std::format ( "Detailed Areas Further Away {}; the player is in area {},{}; {} put in the world, {} became the game's, {} became "
                                   "FAR's, {} without memory; FAR's part of the map's update {:.3f} ms, at most {:.2f} ms (map blocks {:.2f}, of that light {:.2f}; memory {:.2f})",
                                     ask_one ? std::format ("loads {},{} only", ask_x.load (), ask_y.load ())
                                             : std::string (__FAR_DetailedAreas ? "on" : "off"),
                                     *game.cell_x, *game.cell_y, stats.spawned.load (), stats.arrived.load (), stats.departed.load (),
                                     stats.failed.load (), stats.last_ms.load (), stats.longest_ms.load (), longest.blocks, longest.light,
                                     longest.memory );

  stats.longest_ms = 0.0f;

  auto block_text = [](const slot_s& s) -> const char*
  {
    if (s.object == nullptr)
      return "no map block";

    uint8_t* collision = At <uint8_t *> (static_cast <uint8_t *> (s.object), o_object_collision);

    return collision == nullptr ? "not solid" : At <int> (collision, o_collision_found) != 0 ? "solid" : "solid, but without bounds";
  };

  auto request_text = [](const request_s* r) -> std::string
  {
    if (r == nullptr)
      return "-";

    return std::format ("{}{}/{}", block != nullptr && IsOwn (r) ? "FAR " : "", r->state, r->refs);
  };

  const int made = made_count;

  std::vector <made_s> slowest (made_last, made_last + std::min (made, made_kept));

  std::sort (slowest.begin (), slowest.end (), [](const made_s& a, const made_s& b) { return a.cost.blocks > b.cost.blocks; });

  text += std::format ("\n  {} map blocks made, the slowest of the last {}, ms (light; of that waiting):", made, slowest.size ());

  for (size_t i = 0 ; i < std::min <size_t> (slowest.size (), 16) ; ++i)
  {
    const made_s& m = slowest [i];
    text += std::format (" {:05x}{} {:.1f} ({:.1f}; {:.1f})", m.area, m.own ? " FAR" : "", m.cost.blocks, m.cost.light, m.cost.lock);
  }

  text += "\n  the game's:";

  for (int i = 0 ; i < NearCount () ; ++i)
    text += std::format (" {:05x} ({}, {}, {})", NearSlots () [i].wanted, NearSlots () [i].state, request_text (NearSlots () [i].request),
                           block_text (NearSlots () [i]));

  if (block == nullptr)
    return text + "\n  FAR's: none";

  text += std::format ("\n  bounced light: {} of {} layers in use, {} blocks got one, {} none", UsedLayers (), layers.load (),
                         stats.light.load (), stats.no_light.load ());

  {
    const light_lock_s lock (game.lights);

    const auto [used, waits] = CubePlaces (game.lights);

    text += std::format ( "\n  reflections: {} of {} places in use (at most {}), {} just freed; {} blocks had to wait, {} of them got theirs since; now waiting:",
                            used, cube_limit.load (), cubes_most, waits, cubes_waits, cubes_late );

    for (const cubes_s& wait : cubes_wait)
      text += std::format (" {:05x} ({})", wait.area, wait.count);

    if (cubes_wait.empty ())
      text += " none";
  }

  if (! block->made)
    return text + "\n  FAR's: none";

  size_t bytes = 0, waiting = 0;

  for (int i = 0 ; i < cells ; ++i)
  {
    const slot_s& s = Slots () [i];

    for (int kind = 0 ; kind < 2 ; ++kind)
      bytes += block->memory [i][kind].size;

    if (Idle (s))
      continue;

    text += std::format ( "\n  FAR's {:2}: {:05x}, wants {:05x}, state {}, request {}, {}, shows {:.2f}{}", i, s.loaded, s.wanted, s.state,
                            request_text (s.request), block_text (s), block->show [i].alpha, block->show [i].out != 0 ? " (leaves)" : "" );
  }

  for (const memory_s& old : block->old)
    waiting += old.size;

  text += std::format ("\n  simple models hidden, as what they stand for shows: {}; the sea hidden in FAR's cells: {}",
                         stand_ins_hidden, seas_hidden);

  return text + std::format ("\n  {} MB for FAR's and the near cells' files, {} MB waits to be freed", bytes >> 20, waiting >> 20);
}

// FAR.Debug areas files: the cells around the player, and what their files are
std::string
SK_FAR_DetailedAreas_Files (void)
{
  if (! Find ())
    return "Detailed Areas Further Away: the map areas' code is not in this build";

  std::string text;
  uint64_t    total = 0;

  const ring_s ring = Ring ();

  for (int i = 0 ; i < ring.count ; ++i)
  {
    const uint32_t size [2] = { FindSize (ring.cell [i].area, 0), FindSize (ring.cell [i].area, 1) };

    text  += std::format ("{},{} ({:05x}): {} + {} bytes\n", ring.cell [i].x, ring.cell [i].y, ring.cell [i].area, size [0], size [1]);
    total += uint64_t { size [0] } + size [1];
  }

  return text + std::format ("{} MB", total >> 20);
}
