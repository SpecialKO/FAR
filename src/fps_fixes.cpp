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
// NieR:Automata - Frame-rate fixes (part of the FAR plug-in)
//
//
//   Places that step something by a fixed amount every frame, so it ran faster
//     above 60 FPS.  Each stub scales the step by the game's frame time factor
//       ("step": 1.0 at 60 FPS, 0.5 at 120 FPS), read through the camera turn's
//         getter (input.cpp's site_frametime).  With the setting off the step is 1.0 and every
//           stub does exactly what the game's own code does.
//
//   Every group was measured in game at 60 vs 120 FPS (and most uncapped) with
//     the same changes made live.  A group is installed only if all of its
//       signatures are found, with the expected number of matches.
//
//   Stubs keep every register and flag except the ones the replaced instructions
//     write, so they can be entered by a jump from the middle of a function.
//
//   Installed by input.cpp once its own signatures are scanned, as both use the
//     camera turn's frame time call (site_frametime there).
//

#include <SpecialK/stdafx.h>

#include <array>
#include <bit>
#include <format>
#include <map>
#include <memory>
#include <unordered_map>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"NieR FPS Fixes"
#endif

#include "patching.h"

namespace
{

uint8_t*           frametime_site = nullptr; // input.cpp's site_frametime: lea rcx,[timer] | call frame time
uint8_t*           ui_frame_time  = nullptr; // The UI frame time (seconds), from input.cpp's site_uitime: it keeps running
                                             //   while a menu is open, unlike the world time step
std::atomic <SK_FAR_SignalSink_pfn>
                   signal_sink    = nullptr; // Debug tools: each frame's signals
std::atomic <bool> installed      = false;

//////////////////////////////////////////////////////////////////////////////
// Frame-rate fixes
//
//   Places that step something by a fixed amount every frame, so it ran faster
//     above 60 FPS.  Each stub scales the step by the game's frame time factor
//       ("step": 1.0 at 60 FPS, 0.5 at 120 FPS), read through the camera turn's
//         getter (input.cpp's site_frametime).  With the setting off the step is 1.0 and every
//           stub does exactly what the game's own code does.
//
//   Every group was measured in game at 60 vs 120 FPS (and most uncapped) with
//     the same changes made live.  A group is installed only if all of its
//       signatures are found, with the expected number of matches.
//
//   Stubs keep every register and flag except the ones the replaced instructions
//     write, so they can be entered by a jump from the middle of a function.
//////////////////////////////////////////////////////////////////////////////
struct alignas (16) rate_data_s
{
  float    step;            // Frame time factor this frame, clamped (1.0 while off)
  int32_t  step256;         // ... x 256, rounded: fixed-point frame countdowns
  uint32_t step_q16;        // ... x 65536, rounded: per-frame chance gates
  uint32_t lcg;             // State of the chance gates' random numbers
  float    one, x256, x65536,
           step_min,        // Never divide by zero, or step a whole second at once
           step_max;
  volatile uint8_t enabled; // Set by game.cpp (FAR.FrameRate/FixAnimations)
  volatile uint8_t ui_tick; // This frame starts a 60 FPS frame (UI time): always 1 at 60 FPS and below, or while off
  volatile uint8_t off_routeends; // Only this fix off, for the scene runner's own test (SK_FAR_FPSFixes_TestOff)
  volatile uint8_t tick_no; // Counts those frames, 1 to 255 and round again: 0 at 60 FPS and below, or while off
  float    stop_acc [3];    // Unspent frame time of each stopFrame countdown call site
  float    x60;             // UI frame time (seconds) -> step
  float    frame_eps,       // Whole 60 FPS frames of a timer: less than this over is no frame
           step_whole;      // Below this step a timer is rounded to whole 60 FPS frames
                            // (64 bytes total: the stubs start at +64)
};

static_assert (sizeof (rate_data_s) == 64);

constexpr size_t rate_mem_size = 196608; // Rate data, stubs and FAR.Debug ratefix's counters (three allocation granules)

rate_data_s* rate         = nullptr;
uint8_t*     rate_step_fn = nullptr; // Writes rate->step, step256, step_q16; keeps all registers
bool         rate_wanted  = true;    // Set by game.cpp

// Each thread's own step: rate->step and its two fixed-point forms live in two of the thread's TLS
//   slots.  Every thread's is the same, but for one that runs a far enemy's update, which comes 30
//     times a second with all the time since the last (Far Enemy Updates, entity_rate.cpp): the second
//       slot's high half holds that extra time, which the step then has on top.  Without the slots
//         the fields in rate_data_s are used, by all threads, and there is no extra time.
struct
{
  bool     on     = false;
  DWORD    slot   [2] = { };         // the slots' numbers
  int32_t  block  = 0;               // gs offset of the pointer to the slots: the thread's block itself (+30h)
                                     //   for the first 64, else the array made when a thread first sets one (+1780h)
  int32_t  step   = 0;               // Offsets from there: the step (float), then x 256
  int32_t  chance = 0;               //                     x 65536, then the extra time (float)
} rate_tls;

const float  rate_extra   = 0.0f;    // Stands for the extra time in RateOp
int          rate_groups  = 0,       // Groups installed ...
             rate_total   = 0;       // ... out of

struct rate_group_s
{
  const char* name;
  bool        installed = false;
};

// FAR.Debug ratefix, a debug tool: InstallRateFixes puts a block in front of each stub of its list of
//   fixes (EmitRateProbe), jumped over until the tool is on.  It counts the stub's calls and adds up
//     the step that each call's thread had (x 65536), in two counters at the top of the rate memory.
//       At the end of each frame FAR takes what came since the last and files it under the frame rate
//         limit in force (SK_FAR_RateProbe_EndFrame), outside menus and loads, and while the scene runner
//           runs, only in the scenes it plays.  A fix that is right gives each thing it moves 60
//             frames' worth of steps a second at any frame rate: the steps of a second, over the calls
//               in a frame that has any.  A place that the game runs only every few frames shows as
//                 frames without a call between ones with (the gaps), and as a lower rate.
struct rate_probe_site_s
{
  const rate_group_s* group  = nullptr;
  int                 kind   = 0;       // rate_kind_e
  const uint8_t*      site   = nullptr; // in the game
  uint8_t*            toggle = nullptr; // EB xx: off, 66 90: on
  uint8_t             skip   = 0;       // xx
  volatile int64_t*   count  = nullptr; // [0] calls, [1] steps x 65536
};

constexpr size_t rate_probe_bytes = 16384; // The counters, at the top of the rate memory: 1024 places

std::vector <rate_probe_site_s> rate_probe_sites;

volatile uint32_t* rate_probe_ui = nullptr; // The UI's step x 65536: in a menu, the world's stays at its last value
std::atomic <bool>              rate_probe_ready = false; // The list is complete (FAR installs on its own thread)

rate_group_s rate_hacking   { "Hacking (ship, enemies, walls, enemy fire)" },
             rate_hackpath  { "Hacking enemy patterns (figure-8, sway, spin)" },
             rate_hackfire  { "Hacking enemies' guns" },
             rate_shipgun   { "Ship gun (hacking, Ending E)" },
             rate_flyergun  { "Enemy guns with a set interval (Em0030, Em3000)" },
             rate_hackspin  { "Hacking core part spin" },
             rate_plship    { "Player ship move (Pl0000, Ending E)" },
             rate_shippush  { "Ship push (knockback, both ships)" },
             rate_hackpush  { "Hacking enemy push (knockback)" },
             rate_hackhoming { "Hacking enemy homing turn" },
             rate_hackease  { "Hacking enemy speed ease" },
             rate_pushapart { "Character push-apart (body collision)" },
             rate_camramp   { "Camera transition ramps" },
             rate_water     { "Water surface scrolling" },
             rate_flyers    { "Et0005 sky flyers" },
             rate_bossgun   { "Engels gun stream (one shot per frame)" },
             rate_em4laser  { "Em4000 laser wait and sweep" },
             rate_empcore   { "Em4000 EMP core turn, spin and bone ease" },
             rate_corestream{ "Em4000 core rapid stream (one shot per 1/30 s)" },
             rate_podburst  { "Pod burst (16 shots, one per frame)" },
             rate_podgun    { "Pod gun reload (rounded up to whole frames)" },
             rate_podprogs  { "Pod programs that repeat (Decoy, Gravity Bomb, Spear)" },
             rate_buddyfire { "Partner's Pod bursts (a shot every 0.1 s)" },
             rate_enrepeats { "Enemy attacks and effects that repeat (every 0.05-0.4 s)" },
             rate_flyrepeats{ "Flying boss: shots that repeat (every 0.07-0.5 s)" },
             rate_gunrepeats{ "Guns and bullets that repeat (every 0.08-0.25 s)" },
             rate_flightgun { "Flight unit's gun (a shot every 3 frames)" },
             rate_hackdown  { "Destroyed hacking enemies (gone after 5, 12 and 300 frames)" },
             rate_npcattacks{ "Androids beside or against the player: attacks' length, knockback" },
             rate_tankturn  { "Goliath Tank turning blend (Em0110)" },
             rate_heal      { "Em8000 healing (per frame)" },
             rate_bipedspin { "Goliath Biped spinning attack (em004x)" },
             rate_tankmove  { "Tanks and airships, route C (Em011E, Em012E)" },
             rate_lobbed    { "Lobbed bullets' fall" },
             rate_shellbrake{ "Engels shell's braking" },
             rate_lunge     { "Em3000 (opera boss) lunge" },
             rate_stagelight{ "Em3000 (opera boss) stage lights' aim" },
             rate_pleases   { "Player eases toward points (Pl0000)" },
             rate_podeases  { "Pod and floating weapon eases" },
             rate_podglides { "Pod program glides" },
             rate_enemyeases{ "Enemy eases toward points (every enemy, Em4100, Em5000, Es4000, Em8800)" },
             rate_npceases  { "NPC eases (flying, scripted motion, following, standing)" },
             rate_hapeases  { "Air curve and shooting camera eases (hap)" },
             rate_blockease { "Movable block ease" },
             rate_cameases  { "Game camera eases (cCameraGame: distance, offsets, after a reset, mode 3)" },
             rate_uieases   { "UI eases (gun cursor and range, side-quest timer)" },
             rate_shotline  { "Bullets' pull onto their shooter's line (Pl0000, 30 frames)" },
             rate_bulletpath{ "Bullets that follow a path" },
             rate_plsteps   { "Player moves, turns and shares counted per frame" },
             rate_ensteps   { "Enemy, animal and NPC moves counted per frame" },
             rate_camsteps  { "Camera sway, scripted camera and side offset shares" },
             rate_cloth     { "Cloth and hair (60 steps a second)" },
             rate_sway2     { "Shoot 'em up flyers' side sway (second copy)" },
             rate_flypoint  { "Small flyer's move to a point (state 5E)" },
             rate_flypush   { "Flying machines' speed (remote-controlled too)" },
             rate_airpull   { "Enemies pulled to the player (hits in the air)" },
             rate_gravity   { "Pod program Gravity's pull on bullets" },
             rate_placed    { "Placed enemies' fall and pull (setRtn 59, 24)" },
             rate_multitier { "Multi-tier Machine timers and eases (Em0101)" },
             rate_redgirls  { "Red Girls drift (Em7000)" },
             rate_engelsaim { "Engels turret spin and aim" },
             rate_shock     { "Shocked enemies' pull (10 frames)" },
             rate_bosstimers{ "Engels and Em3000 gun reloads (short timers)" },
             rate_hackprog  { "9S hacking Eve (progress per frame)" },
             rate_holdend   { "Enemies' wait after a hold is lifted (1/6 s)" },
             rate_eveheal   { "Eve's health refill (1/300 per frame)" },
             rate_elevwait  { "Elevator ride waits (step + 1 per frame)" },
             rate_handstay  { "Black hand's stay and removal (40 and 300 frames)" },
             rate_looks     { "Enemy turns, feet, spins and death poses" },
             rate_em2000    { "Em2000 path speed (step taken twice) and its ease" },
             rate_dropgate  { "Enemy target drop roll (controlled machine nearby)" },
             rate_adampull  { "Em5000 (Adam) pull toward a point (state 3F0)" },
             rate_fxcache   { "Effect model cache (kept 5 frames)" },
             rate_slowmo    { "Slow motion and hit-stop lengths (frames)" },
             rate_camsnap   { "Camera snap after a reset (frames)" },
             rate_slowend   { "Enemy slow motion's end (hold and ease)" },
             rate_shell     { "Rail cannon shell's flight" },
             rate_camsway   { "Camera sway (rail cannon's sight)" },
             rate_cannonseat{ "Rail cannon mounting pull" },
             rate_turnsnap  { "Instant character turns (rate 1)" },
             rate_crossfade { "Lighting crossfades" },
             rate_shmup     { "Shoot 'em up flyers (Em0030)" },
             rate_route     { "Shoot 'em up flyer routes" },
             rate_laser     { "Shoot 'em up laser (ShootingLaserAction)" },
             rate_beam      { "Shoot 'em up laser (owner state machine)" },
             rate_sway      { "Shoot 'em up camera sway" },
             rate_stgturn   { "Shoot 'em up camera turn (formation)" },
             rate_stgslide  { "Shoot 'em up formation slide" },
             rate_angleease { "Turns and camera eases (per-frame constants)" },
             rate_fxlist    { "Timed effect list (fixed 1/30 s step)" },
             rate_stop      { "Position jump input stop (stopFrame)" },
             rate_chase     { "Scripted camera chase" },
             rate_routemove { "hap RouteMove (hacking moving walls)" },
             rate_facing    { "Shoot 'em up flyer facing sway (Em0030)" },
             rate_rumble    { "Controller rumble fades" },
             rate_sleep     { "Script frame waits (sleep, WaitFunc)" },
             rate_signals   { "Script signals (history)" },
             rate_triggers  { "Script event triggers (kept signals)" },
             rate_sceneends { "Script scene ends (the next scene's start)" },
             rate_routeends { "Route ends (where characters on a set path stop)" },
             rate_inputbuf  { "Button press buffers (20 frames)" },
             rate_rootblend { "Root motion blend-in weight" },
             rate_dodgeend  { "Dodge end countdown" },
             rate_countdown { "Player state countdowns" },
             rate_steplock  { "Frame step rounding" },
             rate_airhover  { "Air hover, drift and jump hold" },
             rate_airmove   { "Air forward move (player state 9)" },
             rate_flymove   { "Per-frame position adds (player state 0x9A, Baa020)" },
             rate_platpush  { "Riders pushed off moving platforms (roller coaster)" },
             rate_matclock  { "Material clock (long play times)" },
             rate_sceneclock{ "Scene clock (loading screen step, long sessions)" },
             rate_animals   { "Animal mounts (turn, charge and slow-down ramps)" },
             rate_animaljump{ "Animal mount jumps (take-off, climb, arc, air speed)" },
             rate_framemoves{ "Per-frame moves (player state 0x56, Em0030 rise and fade)" },
             rate_objtimers { "Object timers (1/60 s per frame)" },
             rate_enemyramp { "Enemy turn limits and spins" },
             rate_eases     { "Per-frame eases, ramps and spins (entities)" },
             rate_menulist  { "Menu list scrolling" },
             rate_marquee   { "Settings text scrolling (long values)" },
             rate_marqueepp { "Settings text scrolling (back and forth, delays)" },
             rate_uifade    { "UI fades (menus, HUD, dialogs)" },
             rate_uitimers  { "UI timers (weapon menus, novel window)" },
             rate_textskip  { "Text skip while the button is held" },
             rate_plmoves   { "Player timers (moves, gauges, waits)" },
             rate_weapontimers { "Weapon, bullet and Pod timers" },
             rate_worldtimers { "World timers (doors, floors, NPCs, lights)" },
             rate_enemymoves{ "Enemy timers (turns, slides, ramps)" },
             rate_scriptwaits { "Script and loading waits" },
             rate_camtimers { "Camera timers" },
             rate_systimers { "Hacking, fade and system timers" },
             rate_menutimers{ "Menu and HUD timers" },
             rate_mapmode   { "Map mode (moving, turning, zooming, reset, mouse)" },
             rate_uirotate  { "UI animations (blending rotations)" },
             rate_fxdebris  { "Effects: debris (spread, spin, ground checks)" },
             rate_fxribbons { "Effects: trails and ribbons (texture, fade)" },
             rate_fxbolts   { "Effects: lightning (a new shape 60 times a second)" },
             rate_fxtint    { "Effects: an area's colour values (ease)" },
             rate_fxfades   { "Effects: fades, shrinking and slowing down (what is left after a frame)" };

// All matches of a pattern, or none unless there are exactly 'count'
std::vector <uint8_t *>
FindAll (const char* name, const char* pattern, ptrdiff_t offset, size_t count = 1)
{
  std::vector <uint8_t> bytes, mask;
  std::vector <uint8_t *> found;

  if (! ParsePattern (pattern, bytes, mask) || mask [0] == 0x00)
    return found;

  for ( uint8_t* p = ScanCode (bytes, mask);
                 p != nullptr;
                 p = ScanCode (bytes, mask, p + 1) )
  {
    found.push_back (p + offset);
  }

  if (found.size () != count)
  {
    SK_LOGi0 (L"Signature %hs: %zu matches, expected %zu", name, found.size (), count);
    found.clear ();
  }

  return found;
}

// The calls (E8 rel32, 'call' bytes into a match) to 'target' among all matches of a pattern,
//   or none unless there are exactly 'count'
std::vector <uint8_t *>
FindCallsTo (const char* name, const char* pattern, ptrdiff_t call, const uint8_t* target, size_t count)
{
  std::vector <uint8_t> bytes, mask;
  std::vector <uint8_t *> found;

  if (target == nullptr || ! ParsePattern (pattern, bytes, mask) || mask [0] == 0x00)
    return found;

  for ( uint8_t* p = ScanCode (bytes, mask);
                 p != nullptr;
                 p = ScanCode (bytes, mask, p + 1) )
  {
    if (p [call] == 0xE8 && DecodeRipTarget (p + call, 1, 5) == target)
      found.push_back (p + call);
  }

  if (found.size () != count)
  {
    SK_LOGi0 (L"Signature %hs: %zu calls, expected %zu", name, found.size (), count);
    found.clear ();
  }

  return found;
}

// Where a field of the step is in the thread's TLS slots (rate_tls), or -1
int32_t
RateTlsOffset (const volatile void* field)
{
  return ! rate_tls.on               ? -1                  :
         field == &rate->step        ? rate_tls.step       :
         field == &rate->step256     ? rate_tls.step   + 4 :
         field == &rate->step_q16    ? rate_tls.chance     :
         field == &rate_extra        ? rate_tls.chance + 4 : -1;
}

// <op> reg,[field], for an op without an immediate: rip-relative, or for a field of the step in the
//   thread's own slot, whose block's address goes through rcx, or rax for register 1.  These are kept.
void
RateOp (emitter_s& e, std::initializer_list <uint8_t> op, int reg, const volatile void* field)
{
  const int32_t at = RateTlsOffset (field);
  const uint8_t r  = static_cast <uint8_t> ((reg & 7) << 3);

  if (at < 0)
  {
    e.bytes (op);
    e.bytes ({ static_cast <uint8_t> (0x05 | r) });
    e.rip   (field);
    return;
  }

  const uint8_t via = (reg & 7) == 1 ? 0 : 1;

  e.bytes ({ static_cast <uint8_t> (0x50 | via) });               // push rcx
  e.bytes ({ 0x65, 0x48, 0x8B,
             static_cast <uint8_t> (0x04 | (via << 3)), 0x25 });  // mov  rcx,gs:[block]
  e.i32   (rate_tls.block);
  e.bytes (op);                                                   // <op> reg,[rcx+field]
  e.bytes ({ static_cast <uint8_t> (0x80 | r | via) });
  e.i32   (at);
  e.bytes ({ static_cast <uint8_t> (0x58 | via) });               // pop  rcx
}

// sse op xmm, dword ptr [target]  (prefix F3 = scalar single, op e.g. 59h = mulss)
void
SseRip (emitter_s& e, uint8_t op, int xmm, const volatile void* target, uint8_t prefix = 0xF3)
{
  if (xmm >= 8) RateOp (e, { prefix, 0x44, 0x0F, op }, xmm, target);
  else          RateOp (e, { prefix,       0x0F, op }, xmm, target);
}

constexpr uint8_t sse_movss = 0x10, sse_store = 0x11, sse_addss = 0x58, sse_mulss = 0x59,
                  sse_subss = 0x5C, sse_minss = 0x5D, sse_divss = 0x5E, sse_maxss = 0x5F;
constexpr uint8_t cc_ae     = 0x3, cc_a = 0x7;
constexpr uint8_t cc_s      = 0x8, cc_ns = 0x9, cc_l = 0xC, cc_ge = 0xD;

void
CopyCode (emitter_s& e, const uint8_t* src, size_t len)
{
  memcpy (e.p, src, len);
  e.p += len;
}

// Takes the two TLS slots (rate_tls), once for every copy of FAR in the game: kept in named memory
//   that is never closed, as the old copies' stubs may still run when a new copy starts.  The name's
//     1 is what the slots hold.
void
FindRateSlots (void)
{
  struct slots_s { volatile LONG taken; DWORD step, chance; };

  wchar_t name [64] = { };
  swprintf_s (name, L"Local\\FAR.RateStep.1.%lu", GetCurrentProcessId ());

  HANDLE map =
    CreateFileMappingW (INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof (slots_s), name);

  auto* slots =
    map != nullptr ? static_cast <slots_s *> (MapViewOfFile (map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof (slots_s))) : nullptr;

  if (slots == nullptr)
    return;

  if (slots->taken == 0)
  {
    slots->step   = TlsAlloc ();
    slots->chance = TlsAlloc ();

    // One in the thread's own block and the other not: two that are not
    while (slots->step < 64 && slots->chance >= 64 && slots->chance != TLS_OUT_OF_INDEXES)
    {
      TlsFree (slots->step);
      slots->step   = slots->chance;
      slots->chance = TlsAlloc ();
    }

    slots->taken = 1;
  }

  const DWORD a = slots->step, b = slots->chance;

  // The first 64 slots are in the thread's own block (TEB +1480h), 1,024 more in an array of its own
  if (a < 64 + 1024 && b < 64 + 1024 && (a < 64) == (b < 64))
  {
    const bool own = a < 64;

    rate_tls.slot [0] = a;
    rate_tls.slot [1] = b;
    rate_tls.block    = own ? 0x30 : 0x1780;
    rate_tls.step     = static_cast <int32_t> (own ? 0x1480 + a * 8 : (a - 64) * 8);
    rate_tls.chance   = static_cast <int32_t> (own ? 0x1480 + b * 8 : (b - 64) * 8);
    rate_tls.on       = true;
  }

  SK_LOGi0 ( L"Frame-rate fixes: %ls step for each thread (TLS slots %ld and %ld)",
               rate_tls.on ? L"a" : L"no", static_cast <long> (a), static_cast <long> (b) );
}

// In rate_step_fn, rax free: if this thread has no array for the slots past 64 yet, TlsSetValue makes
//   it (zeroed).  Keeps every other register.
void
EmitRateSlots (emitter_s& e)
{
  if (! rate_tls.on || rate_tls.block != 0x1780)
    return;

  e.bytes ({ 0x65, 0x48, 0x8B, 0x04, 0x25 }); e.i32 (0x1780);     // mov  rax,gs:[1780h]
  e.bytes ({ 0x48, 0x85, 0xC0 });                                 // test rax,rax
  auto have = e.jcc32 (cc_ne);
  e.bytes ({ 0x55, 0x48, 0x89, 0xE5 });                           // push rbp | mov rbp,rsp
  e.bytes ({ 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53 }); // push rdx,r8,r9,r10,r11
  e.bytes ({ 0x48, 0x83, 0xE4, 0xF0 });                           // and  rsp,-10h
  e.bytes ({ 0x48, 0x83, 0xC4, 0x80 });                           // add  rsp,-80h
  for (uint8_t i = 0; i < 6; ++i)                                 // movups [rsp+20h+i*10h],xmmi
    e.bytes ({ 0x0F, 0x11, static_cast <uint8_t> (0x44 | (i << 3)), 0x24, static_cast <uint8_t> (0x20 + i * 0x10) });
  e.bytes ({ 0xB9 }); e.i32 (static_cast <int32_t> (rate_tls.slot [0])); // mov ecx,slot
  e.bytes ({ 0x31, 0xD2 });                                       // xor  edx,edx
  const void* set = reinterpret_cast <const void *> (&TlsSetValue);
  e.bytes ({ 0x48, 0xB8 }); memcpy (e.p, &set, 8); e.p += 8;      // mov  rax,TlsSetValue
  e.bytes ({ 0xFF, 0xD0 });                                       // call rax
  for (uint8_t i = 0; i < 6; ++i)
    e.bytes ({ 0x0F, 0x10, static_cast <uint8_t> (0x44 | (i << 3)), 0x24, static_cast <uint8_t> (0x20 + i * 0x10) });
  e.bytes ({ 0x48, 0x8D, 0x65, 0xD8 });                           // lea  rsp,[rbp-28h]
  e.bytes ({ 0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x5D }); // pop r11,r10,r9,r8,rdx,rbp
  e.bind32 (have);
}

// The shared routine: rate->step = enabled ? clamp (frame time factor) : 1.0, and its
//   fixed-point forms, into the thread's slots (rate_tls), with a far enemy's extra time.
uint8_t*
BuildRateStep (emitter_s& e, uint8_t* timer, uint8_t* getter)
{
  uint8_t* fn = e.p;

  e.bytes ({ 0x9C, 0x50, 0x51 });                                 // pushfq | push rax | push rcx
  EmitRateSlots (e);
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  SseRip  (e, sse_movss, 0, &rate->one);                          // xmm0 = 1.0
  e.cmp_byte0 (&rate->enabled);
  auto off = e.jcc8 (cc_e);
  e.bytes ({ 0x48, 0x8D, 0x0D }); e.rip (timer);                  // lea rcx,[timer]
  e.call  (getter);                                               // xmm0 = frame time factor (leaf: rax, xmm0)
  SseRip  (e, sse_maxss, 0, &rate->step_min);
  SseRip  (e, sse_minss, 0, &rate->step_max);
  if (rate_tls.on)
    SseRip (e, sse_addss, 0, &rate_extra);
  e.bind8 (off);
  SseRip  (e, sse_store, 0, &rate->step);
  SseRip  (e, sse_mulss, 0, &rate->x256);
  e.bytes ({ 0xF3, 0x0F, 0x2D, 0xC0 });                           // cvtss2si eax,xmm0
  RateOp  (e, { 0x89 }, 0, &rate->step256);                       // mov [step256],eax
  SseRip  (e, sse_movss, 0, &rate->step);
  SseRip  (e, sse_mulss, 0, &rate->x65536);
  e.bytes ({ 0xF3, 0x0F, 0x2D, 0xC0 });                           // cvtss2si eax,xmm0
  RateOp  (e, { 0x89 }, 0, &rate->step_q16);                      // mov [step_q16],eax
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.bytes ({ 0x59, 0x58, 0x9D, 0xC3 });                           // pop rcx | pop rax | popfq | ret

  return fn;
}

// Menu list widgets: progress += xmm6 (1.0) | jmp over the clamp, at 'site' (6 bytes).  The
//   world time step is frozen in menus, so this adds the UI frame time x 60 instead.  xmm2 is
//     kept in a slot of its own; flags are dead here (the next instruction is an add).
uint8_t*
BuildRateMenuListAdd (emitter_s& e, uint8_t* site)
{
  auto* keep = reinterpret_cast <float *> (e.p);
  *keep = 0.0f;
  e.p += 16;

  uint8_t* stub = e.p;
  uint8_t* back = site + 6 + static_cast <int8_t> (site [5]);     // the jmp's target

  e.cmp_byte0 (&rate->enabled);
  auto off = e.jcc8 (cc_e);
  SseRip  (e, sse_store, 2, keep);                                // movss [keep],xmm2
  SseRip  (e, sse_movss, 2, ui_frame_time);                       // xmm2 = UI frame time
  SseRip  (e, sse_mulss, 2, &rate->x60);
  SseRip  (e, sse_maxss, 2, &rate->step_min);
  SseRip  (e, sse_minss, 2, &rate->step_max);
  e.bytes ({ 0xF3, 0x0F, 0x58, 0xCA });                           // addss xmm1,xmm2
  SseRip  (e, sse_movss, 2, keep);                                // movss xmm2,[keep]
  e.jmp   (back);
  e.bind8 (off);
  e.bytes ({ 0xF3, 0x0F, 0x58, 0xCE });                           // addss xmm1,xmm6 (original)
  e.jmp   (back);

  return stub;
}

// Menu list widgets' end test: movss xmm0,[length] | subss xmm0,xmm6 (12 bytes at 'site'),
//   then comiss xmm0,[progress]: the step ends once progress passes length - 1.0, one frame
//     early.  With the progress scaled, subtract the same UI step.  Flags are dead (comiss next).
uint8_t*
BuildRateMenuListEnd (emitter_s& e, uint8_t* site)
{
  auto* keep = reinterpret_cast <float *> (e.p);
  *keep = 0.0f;
  e.p += 16;

  uint8_t* stub = e.p;

  e.cmp_byte0 (&rate->enabled);
  auto off = e.jcc8 (cc_e);
  SseRip  (e, sse_movss, 0, ui_frame_time);                       // xmm0 = UI frame time
  SseRip  (e, sse_mulss, 0, &rate->x60);
  SseRip  (e, sse_maxss, 0, &rate->step_min);
  SseRip  (e, sse_minss, 0, &rate->step_max);
  SseRip  (e, sse_store, 0, keep);                                // [keep] = step
  CopyCode (e, site, 8);                                          // movss xmm0,[length]
  SseRip  (e, sse_subss, 0, keep);                                // xmm0 -= step
  e.jmp   (site + 12);
  e.bind8 (off);
  CopyCode (e, site, 12);                                         // original
  e.jmp   (site + 12);

  return stub;
}

// A per-frame UI step  addss xmmN,[rip+k]  (8 bytes at 'site'): xmmN += k x UI frame time x 60
//   instead, the same scale as BuildRateMenuListAdd.  A second register (xmm1, or xmm2 when N
//     is 1) is kept in a slot of its own; flags must be dead after the site.
uint8_t*
BuildRateUiAddConst (emitter_s& e, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0xF3 && site [1] == 0x0F && site [2] == 0x58 &&
                    (site [3] & 0xC7) == 0x05);

  const int    n = (site [3] >> 3) & 7;
  const int    t = (n == 1) ? 2 : 1;
  const float* k = reinterpret_cast <const float *> (DecodeRipTarget (site, 4, 8));

  auto* keep = reinterpret_cast <float *> (e.p);
  *keep = 0.0f;
  e.p += 16;

  uint8_t* stub = e.p;

  e.cmp_byte0 (&rate->enabled);
  auto off = e.jcc8 (cc_e);
  SseRip  (e, sse_store, t, keep);                                // movss [keep],xmmT
  SseRip  (e, sse_movss, t, ui_frame_time);                       // xmmT = UI frame time
  SseRip  (e, sse_mulss, t, &rate->x60);
  SseRip  (e, sse_maxss, t, &rate->step_min);
  SseRip  (e, sse_minss, t, &rate->step_max);
  SseRip  (e, sse_mulss, t, k);                                   // x the game's step
  e.bytes ({ 0xF3, 0x0F, 0x58,
             static_cast <uint8_t> (0xC0 | (n << 3) | t) });     // addss xmmN,xmmT
  SseRip  (e, sse_movss, t, keep);                                // movss xmmT,[keep]
  e.jmp   (site + 8);
  e.bind8 (off);
  SseRip  (e, sse_addss, n, k);                                   // original
  e.jmp   (site + 8);

  return stub;
}

// xmmT = UI step: UI frame time x 60, clamped, or 1.0 while the setting is off.  Sets flags.
void
EmitRateUiStep (emitter_s& e, int t)
{
  SseRip  (e, sse_movss, t, &rate->one);
  e.cmp_byte0 (&rate->enabled);
  auto off = e.jcc8 (cc_e);
  SseRip  (e, sse_movss, t, ui_frame_time);
  SseRip  (e, sse_mulss, t, &rate->x60);
  SseRip  (e, sse_maxss, t, &rate->step_min);
  SseRip  (e, sse_minss, t, &rate->step_max);
  e.bind8 (off);
}

// Code that only runs on frames that start a 60 FPS frame (ui_tick): 'len' bytes at 'site', which
//   set the flags or are followed by code that does.  On other frames it goes on at 'skip'.
uint8_t*
BuildRateUiTickGate (emitter_s& e, uint8_t* site, size_t len, uint8_t* skip)
{
  uint8_t* stub = e.p;

  e.cmp_byte0 (&rate->ui_tick);
  e.jcc    (cc_e, skip);
  CopyCode (e, site, len);
  e.jmp    (site + len);

  return stub;
}

// cmp [rbx+350h],edi | je short (8 bytes at 'site'): the jump is only taken on those frames
uint8_t*
BuildRateUiTickTest (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  e.cmp_byte0 (&rate->ui_tick);
  e.jcc    (cc_e, site + 8);
  CopyCode (e, site, 6);                                          // cmp [rbx+350h],edi
  e.jcc    (cc_e, site + 8 + static_cast <int8_t> (site [7]));
  e.jmp    (site + 8);

  return stub;
}

// Settings text that scrolls back and forth: 27 bytes at 'site',
//   movss xmm1,[rip+2.0] | cmp dword [rbx+98h],0 | je | addss xmm6,xmm1 | jmp | subss xmm6,xmm1
//     xmm1 (the step, also used by the end tests after the site) becomes 2.0 x UI step.  The back
//       end is found by xmm6 == 0.0 exactly, so going back stops at 0 (the original always lands
//         on 0 with whole 2.0 steps).  xmm0 and flags are dead here.
uint8_t*
BuildRateUiPingPong (emitter_s& e, uint8_t* site)
{
  const float* k    = reinterpret_cast <const float *> (DecodeRipTarget (site, 4, 8));
  uint8_t*     back = site + 27;
  uint8_t*     stub = e.p;

  EmitRateUiStep (e, 1);
  SseRip  (e, sse_mulss, 1, k);                                   // xmm1 = 2.0 x step
  CopyCode (e, site + 8, 7);                                      // cmp dword [rbx+98h],0
  auto rev = e.jcc8 (cc_e);
  e.bytes ({ 0xF3, 0x0F, 0x58, 0xF1 });                           // addss xmm6,xmm1
  e.jmp   (back);
  e.bind8 (rev);
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xF1 });                           // subss xmm6,xmm1
  e.cmp_byte0 (&rate->enabled);
  auto off = e.jcc8 (cc_e);
  e.bytes ({ 0x0F, 0x57, 0xC0 });                                 // xorps xmm0,xmm0
  e.bytes ({ 0xF3, 0x0F, 0x5F, 0xF0 });                           // maxss xmm6,xmm0
  e.bind8 (off);
  e.jmp   (back);

  return stub;
}

// mov dword [rbx+disp32],imm32 (10 bytes) or mov qword [rbx+disp32],imm32 (11 bytes): a menu
//   countdown in frames.  Stores ceil (imm / UI step) instead (the qword's high half stays 0).
//     Keeps every register; flags must be dead after the site.
uint8_t*
BuildRateUiFramesRbx (emitter_s& e, uint8_t* site)
{
  const bool qword = site [0] == 0x48;
  const size_t len = qword ? 11 : 10;
  const uint8_t* m = site + (qword ? 1 : 0);

  SK_ReleaseAssert (m [0] == 0xC7 && m [1] == 0x83);

  int32_t disp, frames;
  memcpy (&disp,   m + 2, 4);
  memcpy (&frames, m + 6, 4);

  auto* s256 = reinterpret_cast <int32_t *> (e.p);
  *s256 = 256;
  e.p += 16;

  uint8_t* stub = e.p;

  e.bytes ({ 0x50, 0x52 });                                       // push rax | push rdx
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  EmitRateUiStep (e, 0);
  SseRip  (e, sse_mulss, 0, &rate->x256);
  e.bytes ({ 0xF3, 0x0F, 0x2D, 0xC0 });                           // cvtss2si eax,xmm0
  e.bytes ({ 0x89, 0x05 }); e.rip (s256);                         // mov [s256],eax
  e.bytes ({ 0x05 }); e.i32 (frames * 256 - 1);                   // add eax,frames*256-1
  e.bytes ({ 0x31, 0xD2 });                                       // xor edx,edx
  e.bytes ({ 0xF7, 0x35 }); e.rip (s256);                         // div dword [s256]
  e.bytes ({ 0x89, 0x83 }); e.i32 (disp);                         // mov [rbx+disp],eax
  if (qword)
  {
    e.bytes ({ 0xC7, 0x83 }); e.i32 (disp + 4); e.i32 (0);        // mov dword [rbx+disp+4],0
  }
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.bytes ({ 0x5A, 0x58 });                                       // pop rdx | pop rax
  e.jmp   (site + len);

  return stub;
}

// <len bytes of the original> | xmm *= step
uint8_t*
BuildRateLoadScale (emitter_s& e, uint8_t* site, size_t len, int xmm)
{
  uint8_t* stub = e.p;

  CopyCode (e, site, len);
  e.call   (rate_step_fn);
  SseRip   (e, sse_mulss, xmm, &rate->step);
  e.jmp    (site + len);

  return stub;
}

// A per-frame decay  xmm0 (double) *= k  with  mulsd xmm0,[rip+k]  (8 bytes at 'site'), xmm1 free:
//   xmm0 *= max (0, 1 + (k - 1) x step).  With the per-frame amount scaled by step too, the sum
//     over the whole decay stays s0 / (1 - k) at any frame rate (and is k per frame at 60 FPS).
uint8_t*
BuildRateDecayDouble (emitter_s& e, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0xF2 && site [1] == 0x0F && site [2] == 0x59 && site [3] == 0x05);

  const double k = *reinterpret_cast <const double *> (DecodeRipTarget (site, 4, 8));

  auto* consts = reinterpret_cast <double *> (e.p);
  consts [0] = k - 1.0;
  consts [1] = 1.0;
  consts [2] = 0.0;
  e.p += 32;

  uint8_t* stub = e.p;

  e.call  (rate_step_fn);
  RateOp  (e, { 0xF3, 0x0F, 0x5A }, 1, &rate->step);             // cvtss2sd xmm1,[step]
  e.bytes ({ 0xF2, 0x0F, 0x59, 0x0D }); e.rip (&consts [0]);     // mulsd    xmm1,[k - 1]
  e.bytes ({ 0xF2, 0x0F, 0x58, 0x0D }); e.rip (&consts [1]);     // addsd    xmm1,[1.0]
  e.bytes ({ 0xF2, 0x0F, 0x5F, 0x0D }); e.rip (&consts [2]);     // maxsd    xmm1,[0.0]
  e.bytes ({ 0xF2, 0x0F, 0x59, 0xC1 });                           // mulsd    xmm0,xmm1
  e.jmp   (site + 8);

  return stub;
}

// The same for a float:  mulss xmmN,[rip+k]  (8 bytes at 'site', N != 1)  ->  xmmN *= max (0, 1 + (k - 1) x step).
//   xmm1 is kept.  Also for growth (k > 1).
uint8_t*
BuildRateDecayFloat (emitter_s& e, uint8_t* site)
{
  const uint8_t dst = (site [3] >> 3) & 7;

  SK_ReleaseAssert (site [0] == 0xF3 && site [1] == 0x0F && site [2] == 0x59 &&
                   (site [3] & 0xC7) == 0x05 && dst != 1);

  const float k = *reinterpret_cast <const float *> (DecodeRipTarget (site, 4, 8));

  auto* consts = reinterpret_cast <float *> (e.p);
  consts [0] = k - 1.0f;
  consts [1] = 1.0f;
  consts [2] = 0.0f;
  e.p += 16;

  uint8_t* stub = e.p;

  e.call  (rate_step_fn);
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x0C, 0x24 });                           // movups [rsp],xmm1
  SseRip  (e, sse_movss, 1, &rate->step);
  SseRip  (e, sse_mulss, 1, &consts [0]);                         // xmm1 = (k - 1) x step
  SseRip  (e, sse_addss, 1, &consts [1]);                         //      + 1
  SseRip  (e, sse_maxss, 1, &consts [2]);                         //      max 0
  e.bytes ({ 0xF3, 0x0F, 0x59, static_cast <uint8_t> (0xC1 | (dst << 3)) }); // mulss xmmN,xmm1
  e.bytes ({ 0x0F, 0x10, 0x0C, 0x24 });                           // movups xmm1,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.jmp   (site + 8);

  return stub;
}

// xmm *= step | <len bytes of the original>  (an addss of the per-frame amount in xmm)
uint8_t*
BuildRateScaleThenAdd (emitter_s& e, uint8_t* site, size_t len, int xmm)
{
  uint8_t* stub = e.p;

  e.call   (rate_step_fn);
  SseRip   (e, sse_mulss, xmm, &rate->step);
  CopyCode (e, site, len);
  e.jmp    (site + len);

  return stub;
}

// <F3 0F op xmm,[rip+x]> (8 bytes, moved) | xmm *= step
uint8_t*
BuildRateRipScale (emitter_s& e, uint8_t* site, int xmm)
{
  SK_ReleaseAssert (site [0] == 0xF3 && site [1] == 0x0F && (site [3] & 0xC7) == 0x05);

  uint8_t* stub = e.p;

  e.bytes  ({ 0xF3, 0x0F, site [2], site [3] });
  e.rip    (DecodeRipTarget (site, 4, 8));
  e.call   (rate_step_fn);
  SseRip   (e, sse_mulss, xmm, &rate->step);
  e.jmp    (site + 8);

  return stub;
}

// <len bytes of the original> | xmm /= step  (a period in frames)
uint8_t*
BuildRateLoadDivide (emitter_s& e, uint8_t* site, size_t len, int xmm)
{
  uint8_t* stub = e.p;

  CopyCode (e, site, len);
  e.call   (rate_step_fn);
  SseRip   (e, sse_divss, xmm, &rate->step);
  e.jmp    (site + len);

  return stub;
}

// movss xmm,[rip+x] (8 bytes, moved) | xmm /= step
uint8_t*
BuildRateRipDivide (emitter_s& e, uint8_t* site, int xmm)
{
  SK_ReleaseAssert (site [0] == 0xF3 && site [1] == 0x0F && site [2] == 0x10 && (site [3] & 0xC7) == 0x05);

  uint8_t* stub = e.p;

  SseRip   (e, sse_movss, xmm, DecodeRipTarget (site, 4, 8));
  e.call   (rate_step_fn);
  SseRip   (e, sse_divss, xmm, &rate->step);
  e.jmp    (site + 8);

  return stub;
}

// <keep bytes of the original> | xmm +/-= step, in place of total bytes (an add or subtract of 1.0)
uint8_t*
BuildRateAddStep (emitter_s& e, uint8_t* site, size_t keep, size_t total, int xmm, bool subtract)
{
  uint8_t* stub = e.p;

  CopyCode (e, site, keep);
  e.call   (rate_step_fn);
  SseRip   (e, subtract ? sse_subss : sse_addss, xmm, &rate->step);
  e.jmp    (site + total);

  return stub;
}

// addss xmm1,[reg+disp32] (8 bytes)  ->  xmm1 += [reg+disp32] * step
uint8_t*
BuildRateAddScaledMem (emitter_s& e, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0xF3 && site [1] == 0x0F && site [2] == 0x58 && (site [3] & 0xF8) == 0x88);

  uint8_t* stub = e.p;

  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  e.bytes ({ 0xF3, 0x0F, 0x10, static_cast <uint8_t> (site [3] & 0xC7) }); // movss xmm0,[reg+disp32]
  CopyCode (e, site + 4, 4);
  e.call  (rate_step_fn);
  SseRip  (e, sse_mulss, 0, &rate->step);
  e.bytes ({ 0xF3, 0x0F, 0x58, 0xC8 });                           // addss xmm1,xmm0
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.jmp   (site + 8);

  return stub;
}

// addss xmmN,[rip+x] (8 bytes, N = 0 or 2-7)  ->  xmmN += [x] * step  (xmm1 is kept)
uint8_t*
BuildRateAddScaledRip (emitter_s& e, uint8_t* site)
{
  const uint8_t dst = (site [3] >> 3) & 7;

  SK_ReleaseAssert (site [0] == 0xF3 && site [1] == 0x0F && site [2] == 0x58 &&
                   (site [3] & 0xC7) == 0x05 && dst != 1);

  uint8_t* stub = e.p;

  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x0C, 0x24 });                           // movups [rsp],xmm1
  SseRip  (e, sse_movss, 1, DecodeRipTarget (site, 4, 8));
  e.call  (rate_step_fn);
  SseRip  (e, sse_mulss, 1, &rate->step);
  e.bytes ({ 0xF3, 0x0F, 0x58, static_cast <uint8_t> (0xC1 | (dst << 3)) }); // addss xmmN,xmm1
  e.bytes ({ 0x0F, 0x10, 0x0C, 0x24 });                           // movups xmm1,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.jmp   (site + 8);

  return stub;
}

// addss / subss xmmN,[rip+x] (8 bytes, N = 0-7)  ->  xmmN +/-= [x] * step, with xmm0 or xmm1
//   (whichever N is not) kept as scratch.  nullptr if the instruction is not of that form.
uint8_t*
BuildRateAddScaledRipAny (emitter_s& e, uint8_t* site)
{
  if (site [0] != 0xF3 || site [1] != 0x0F || (site [2] != 0x58 && site [2] != 0x5C) ||
     (site [3] & 0xC7) != 0x05)
    return nullptr;

  const uint8_t op  = site [2];

  const uint8_t dst = (site [3] >> 3) & 7;
  const uint8_t tmp = dst == 0 ? 1 : 0;

  uint8_t* stub = e.p;

  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, static_cast <uint8_t> (0x04 | (tmp << 3)), 0x24 }); // movups [rsp],xmmT
  SseRip  (e, sse_movss, tmp, DecodeRipTarget (site, 4, 8));
  e.call  (rate_step_fn);
  SseRip  (e, sse_mulss, tmp, &rate->step);
  e.bytes ({ 0xF3, 0x0F, op,   static_cast <uint8_t> (0xC0 | (dst << 3) | tmp) }); // addss/subss xmmN,xmmT
  e.bytes ({ 0x0F, 0x10, static_cast <uint8_t> (0x04 | (tmp << 3)), 0x24 }); // movups xmmT,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.jmp   (site + 8);

  return stub;
}

// comiss xmm1,[x] | movaps xmm0,xmm1 | subss xmm0,[x]  (18 bytes, the same x): a countdown that ends
//   when no more than one frame's x is left.  Both use x * step, so it ends on time at any rate.
//     Uses xmm2 as scratch, kept.  nullptr if the code is not of that form.
uint8_t*
BuildRateCountdownCmpSub (emitter_s& e, uint8_t* site)
{
  static const uint8_t head [] = { 0x0F, 0x2F, 0x0D }, mid [] = { 0x0F, 0x28, 0xC1, 0xF3, 0x0F, 0x5C, 0x05 };

  if (memcmp (site, head, sizeof (head)) != 0 || memcmp (site + 7, mid, sizeof (mid)) != 0 ||
      DecodeRipTarget (site, 3, 7) != DecodeRipTarget (site + 10, 4, 8))
    return nullptr;

  uint8_t* stub = e.p;

  e.call  (rate_step_fn);
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x14, 0x24 });                           // movups [rsp],xmm2
  SseRip  (e, sse_movss, 2, DecodeRipTarget (site, 3, 7));
  SseRip  (e, sse_mulss, 2, &rate->step);                         // xmm2 = x * step
  e.bytes ({ 0x0F, 0x2F, 0xCA });                                 // comiss xmm1,xmm2
  e.bytes ({ 0x0F, 0x28, 0xC1 });                                 // movaps xmm0,xmm1
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xC2 });                           // subss xmm0,xmm2 (flags kept)
  e.bytes ({ 0x0F, 0x10, 0x14, 0x24 });                           // movups xmm2,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.jmp   (site + 18);

  return stub;
}

// call vec4 add ([rcx] = [rdx] + [r8])  ->  [rcx] = [rdx] + [r8] * step  (volatile registers are free)
uint8_t*
BuildRateVecAdd (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  e.call  (rate_step_fn);
  SseRip  (e, sse_movss, 0, &rate->step);
  e.bytes ({ 0x0F, 0xC6, 0xC0, 0x00 });                           // shufps xmm0,xmm0,0
  e.bytes ({ 0x41, 0x0F, 0x10, 0x08 });                           // movups xmm1,[r8]
  e.bytes ({ 0x0F, 0x59, 0xC8 });                                 // mulps  xmm1,xmm0
  e.bytes ({ 0x0F, 0x10, 0x02 });                                 // movups xmm0,[rdx]
  e.bytes ({ 0x0F, 0x58, 0xC1 });                                 // addps  xmm0,xmm1
  e.bytes ({ 0x0F, 0x11, 0x01 });                                 // movups [rcx],xmm0
  e.jmp   (site + 5);

  return stub;
}

// call vec4 copy ([rcx] = [rdx])  ->  [rcx] = [rdx] * step  (volatile registers are free)
uint8_t*
BuildRateVecCopy (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  e.call  (rate_step_fn);
  SseRip  (e, sse_movss, 0, &rate->step);
  e.bytes ({ 0x0F, 0xC6, 0xC0, 0x00 });                           // shufps xmm0,xmm0,0
  e.bytes ({ 0x0F, 0x10, 0x0A });                                 // movups xmm1,[rdx]
  e.bytes ({ 0x0F, 0x59, 0xC1 });                                 // mulps  xmm0,xmm1
  e.bytes ({ 0x0F, 0x11, 0x01 });                                 // movups [rcx],xmm0
  e.jmp   (site + 5);

  return stub;
}

// CF = (random 0-65535 < step x 65536): passes with chance 'step'.  Uses only eax.
void
EmitRateGate (emitter_s& e)
{
  e.call  (rate_step_fn);
  e.bytes ({ 0x8B, 0x05 }); e.rip (&rate->lcg);                   // mov eax,[lcg]
  e.bytes ({ 0x69, 0xC0, 0x0D, 0x66, 0x19, 0x00 });               // imul eax,eax,1664525
  e.bytes ({ 0x05, 0x5F, 0xF3, 0x6E, 0x3C });                     // add eax,1013904223
  e.bytes ({ 0x89, 0x05 }); e.rip (&rate->lcg);                   // mov [lcg],eax
  e.bytes ({ 0xC1, 0xE8, 0x10 });                                 // shr eax,16
  RateOp  (e, { 0x3B }, 0, &rate->step_q16);                      // cmp eax,[step_q16]
}

// cvttss2si eax,xmm0 | test eax,eax (then jne): a per-frame roll that passes when eax = 0.
//   It is also let through only with chance 'step', so it passes as often per second.
uint8_t*
BuildRateGateTest (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  CopyCode (e, site, 6);
  e.jcc   (cc_ne, site + 6);
  EmitRateGate (e);
  auto fail = e.jcc8 (cc_ae);
  e.bytes ({ 0x31, 0xC0 });                                       // xor eax,eax (ZF = 1: passes)
  e.jmp   (site + 6);
  e.bind8 (fail);
  e.bytes ({ 0xB8, 0x01, 0x00, 0x00, 0x00, 0x85, 0xC0 });         // mov eax,1 | test eax,eax
  e.jmp   (site + 6);

  return stub;
}

// call rand (then eax % 200 == 0 rolls): with chance 1 - step returns 1 instead (no roll)
//
//  Steam links rand into the executable (call rel32, 5 bytes), the Microsoft Store release
//    imports it from the C runtime (call [rip+slot], 6 bytes): the stub calls it the same way.
uint8_t*
BuildRateGateCall (emitter_s& e, uint8_t* site)
{
  const bool     imported = (site [0] == 0xFF && site [1] == 0x15);
  const size_t   len      = imported ? 6 : 5;
  uint8_t*       rand_fn  = imported ? DecodeRipTarget (site, 2, 6)  // IAT slot
                                     : DecodeRipTarget (site, 1, 5); // rand
  uint8_t*       stub     = e.p;

  EmitRateGate (e);
  auto fail = e.jcc8 (cc_ae);
  if (imported) { e.bytes ({ 0xFF, 0x15 }); e.rip (rand_fn); }      // call [slot]
  else            e.call  (rand_fn);
  e.jmp   (site + len);
  e.bind8 (fail);
  e.bytes ({ 0xB8, 0x01, 0x00, 0x00, 0x00 });                     // mov eax,1
  e.jmp   (site + len);

  return stub;
}

// mov dword [rbx+44h],imm32 (7 bytes): a countdown in frames.  Stores ceil (imm / step)
//   instead, so it lasts as long as 'imm' frames do at 60 FPS.  Uses eax (dead here).
uint8_t*
BuildRateFramesCeil (emitter_s& e, uint8_t* site)
{
  int32_t frames;
  memcpy (&frames, site + 3, 4);

  uint8_t* stub = e.p;

  e.call  (rate_step_fn);
  e.bytes ({ 0x52 });                                             // push rdx
  RateOp  (e, { 0x8B }, 0, &rate->step256);                       // mov eax,[step256]
  e.bytes ({ 0x05 }); e.i32 (frames * 256 - 1);                   // add eax,frames*256-1
  e.bytes ({ 0x31, 0xD2 });                                       // xor edx,edx
  RateOp  (e, { 0xF7 }, 6, &rate->step256);                       // div dword [step256]
  e.bytes ({ 0x5A });                                             // pop rdx
  e.bytes ({ 0x89, 0x43, 0x44 });                                 // mov [rbx+44h],eax
  e.jmp   (site + 7);

  return stub;
}

// mov dword [reg+disp32],imm32 (10 bytes, reg not rax/rdx/rsp): a countdown in frames.  Stores
//   ceil (imm / step) instead, so it lasts as long as 'imm' frames do at 60 FPS.  Keeps every
//     register.
uint8_t*
BuildRateFramesCeilRbx (emitter_s& e, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0xC7 && (site [1] & 0xF8) == 0x80 &&
                    (site [1] & 7) != 0 && (site [1] & 7) != 2 && (site [1] & 7) != 4);

  int32_t disp, frames;
  memcpy (&disp,   site + 2, 4);
  memcpy (&frames, site + 6, 4);

  uint8_t* stub = e.p;

  e.call  (rate_step_fn);
  e.bytes ({ 0x50, 0x52 });                                       // push rax | push rdx
  RateOp  (e, { 0x8B }, 0, &rate->step256);                       // mov eax,[step256]
  e.bytes ({ 0x05 }); e.i32 (frames * 256 - 1);                   // add eax,frames*256-1
  e.bytes ({ 0x31, 0xD2 });                                       // xor edx,edx
  RateOp  (e, { 0xF7 }, 6, &rate->step256);                       // div dword [step256]
  e.bytes ({ 0x89, site [1] }); e.i32 (disp);                     // mov [reg+disp],eax
  e.bytes ({ 0x5A, 0x58 });                                       // pop rdx | pop rax
  e.jmp   (site + 10);

  return stub;
}

// mov dword [rip+target],imm32 (10 bytes): the same, for a static counter.  Keeps every register.
uint8_t*
BuildRateFramesCeilRip (emitter_s& e, uint8_t* site)
{
  int32_t frames;
  memcpy (&frames, site + 6, 4);

  uint8_t* target = DecodeRipTarget (site, 2, 10);
  uint8_t* stub   = e.p;

  e.call  (rate_step_fn);
  e.bytes ({ 0x50, 0x52 });                                       // push rax | push rdx
  RateOp  (e, { 0x8B }, 0, &rate->step256);                       // mov eax,[step256]
  e.bytes ({ 0x05 }); e.i32 (frames * 256 - 1);                   // add eax,frames*256-1
  e.bytes ({ 0x31, 0xD2 });                                       // xor edx,edx
  RateOp  (e, { 0xF7 }, 6, &rate->step256);                       // div dword [step256]
  e.bytes ({ 0x89, 0x05 }); e.rip (target);                       // mov [target],eax
  e.bytes ({ 0x5A, 0x58 });                                       // pop rdx | pop rax
  e.jmp   (site + 10);

  return stub;
}

// Turn toward a direction (exe+416860 and a twin): blend = min (rate x step, 1); with blend 1
//   and a max turn of pi or more, the yaw is set at once.  Rate 1 is meant as "turn now", but
//     at 120 FPS the blend is 0.5 and the character only turns half way (2B leaves the Bunker's
//       transporter at 45 degrees).  Also snaps when the rate itself is 1 or more, which is what
//         60 FPS does.  Replaces minss xmm6,[one] | comiss xmm6,[one] (15 bytes); xmm9 = rate.
uint8_t*
BuildTurnSnap (emitter_s& e, uint8_t* site)
{
  uint8_t* one = DecodeRipTarget (site, 4, 8);

  if (DecodeRipTarget (site + 8, 3, 7) != one || *reinterpret_cast <float *> (one) != 1.0f)
    return nullptr;

  uint8_t* stub = e.p;

  e.bytes ({ 0xF3, 0x0F, 0x5D, 0x35 });       e.rip (one);        // minss  xmm6,[one]
  e.bytes ({ 0x0F, 0x2F, 0x35 });             e.rip (one);        // comiss xmm6,[one]
  e.bytes ({ 0x73, 0x08 });                                       // jae    done
  e.bytes ({ 0x44, 0x0F, 0x2F, 0x0D });       e.rip (one);        // comiss xmm9,[one]
  e.jmp   (site + 15);                                            // done: jb not-instant

  return stub;
}

// call fire | inc dword [reg+disp32] (6 bytes): a shot (and its count) each frame.
//   Fires only with chance 'step', so the shots per second match 60 FPS on average.
uint8_t*
BuildRateGateShot (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  EmitRateGate (e);
  auto skip = e.jcc32 (cc_ae);
  e.call  (DecodeRipTarget (site, 1, 5));
  CopyCode (e, site + 5, 6);
  e.bind32 (skip);
  e.jmp   (site + 11);

  return stub;
}

// <compare, cmp_len bytes> | jne rel8: a per-frame roll that hits on equal (the code after the
//   jne).  A hit is also let through only with chance 'step', so it hits as often per second.
//     Uses eax and the flags, which must be dead on both paths.
uint8_t*
BuildRateGateCmpJne (emitter_s& e, uint8_t* site, size_t cmp_len)
{
  SK_ReleaseAssert (site [cmp_len] == 0x75);

  uint8_t* miss = site + cmp_len + 2 + static_cast <int8_t> (site [cmp_len + 1]);
  uint8_t* stub = e.p;

  CopyCode (e, site, cmp_len);
  e.jcc   (cc_ne, miss);
  EmitRateGate (e);
  e.jcc   (cc_ae, miss);
  e.jmp   (site + cmp_len + 2);

  return stub;
}

// mov eax,[...] (first bytes) <rest> -> the same with shl eax,8: a frame count loaded x 256
uint8_t*
BuildRateLoadX256 (emitter_s& e, uint8_t* site, size_t first, size_t total)
{
  uint8_t* stub = e.p;

  CopyCode (e, site, first);
  e.bytes  ({ 0xC1, 0xE0, 0x08 });                                // shl eax,8
  CopyCode (e, site + first, total - first);
  e.jmp    (site + total);

  return stub;
}

// dec dword ptr [mem] (FF /1, dec_len bytes) <cmp ...>  ->  sub [mem],step256 <cmp ...>
uint8_t*
BuildRateSubMem (emitter_s& e, uint8_t* site, size_t dec_len, size_t total)
{
  SK_ReleaseAssert (site [0] == 0xFF && (site [1] & 0x38) == 0x08);

  uint8_t* stub = e.p;

  e.call  (rate_step_fn);
  e.bytes ({ 0x50 });                                             // push rax
  RateOp  (e, { 0x8B }, 0, &rate->step256);                       // mov eax,[step256]
  e.bytes ({ 0x29, static_cast <uint8_t> (site [1] & 0xC7) });    // sub [mem],eax
  CopyCode (e, site + 2, dec_len - 2);
  e.bytes ({ 0x58 });                                             // pop rax
  CopyCode (e, site + dec_len, total - dec_len);
  e.jmp   (site + total);

  return stub;
}

// dec eax | <mov [...],eax>  ->  sub eax,step256 | <mov [...],eax>
uint8_t*
BuildRateSubEax (emitter_s& e, uint8_t* site, size_t total)
{
  SK_ReleaseAssert (site [0] == 0xFF && site [1] == 0xC8);

  uint8_t* stub = e.p;

  e.call   (rate_step_fn);
  RateOp   (e, { 0x2B }, 0, &rate->step256);                      // sub eax,[step256]
  CopyCode (e, site + 2, total - 2);
  e.jmp    (site + total);

  return stub;
}

// add ebx,eax | add [reg+disp32],ebx (2 + 6 bytes), with ebx = x / n from a multiply before it:
//   whole points added each frame.  Adds round (x / n x step) instead, at least 1 where x / n is,
//     so the amount builds up as fast at any rate.  eax is free there; keeps the other registers.
uint8_t*
BuildRateIntAddEbx (emitter_s& e, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0x03 && site [1] == 0xD8 && site [2] == 0x01 && (site [3] & 0xF8) == 0x98);

  uint8_t* stub = e.p;

  e.call   (rate_step_fn);
  e.bytes  ({ 0x03, 0xD8 });                                      // add  ebx,eax (x / n, rounded to zero)
  RateOp   (e, { 0x8B }, 0, &rate->step_q16);                     // mov  eax,[step_q16]
  e.bytes  ({ 0x0F, 0xAF, 0xC3 });                                // imul eax,ebx
  e.bytes  ({ 0x05 }); e.i32 (0x8000);                            // add  eax,8000h
  e.bytes  ({ 0xC1, 0xF8, 0x10 });                                // sar  eax,16
  e.bytes  ({ 0x85, 0xDB });                                      // test ebx,ebx
  auto none = e.jcc8 (cc_le);                                     // nothing at 60 FPS either: as it is
  e.bytes  ({ 0x85, 0xC0 });                                      // test eax,eax
  auto some = e.jcc8 (cc_g);
  e.bytes  ({ 0xB8 }); e.i32 (1);                                 // mov  eax,1
  e.bind8  (some);
  e.bytes  ({ 0x8B, 0xD8 });                                      // mov  ebx,eax
  e.bind8  (none);
  CopyCode (e, site + 2, 6);                                      // add  [reg+disp32],ebx
  e.jmp    (site + 8);

  return stub;
}

// call <an object's frame time, seconds, in xmm0> (5 bytes), for timers that decide what happens on which
//   frame: above 60 FPS xmm0 is the time of one 60 FPS frame on frames that start one (ui_tick), and 0 on
//     the others, so the timers run out after as many 60 FPS frames as they do at 60 FPS.  It is exactly
//       1/60 then, unless the object is slowed down, as the rounding of the timers depends on it.
//   Keeps every register but xmm0 and those the call itself changes.
uint8_t*
BuildRateBeatTime (emitter_s& e, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0xE8);

  static constexpr float sixtieth = 1.0f / 60.0f,
                         close_sq = 2.8e-8f;                      // (1 % of it) squared

  uint8_t* data = e.p;

  memcpy (e.p, &sixtieth, 4); e.p += 4;
  memcpy (e.p, &close_sq, 4); e.p += 4;

  uint8_t* stub = e.p;

  e.call  (DecodeRipTarget (site, 1, 5));                         // the original call
  e.call  (rate_step_fn);
  e.bytes ({ 0x9C });                                             // pushfq
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x0C, 0x24 });                           // movups [rsp],xmm1
  SseRip  (e, sse_movss, 1, &rate->step);
  e.bytes ({ 0x0F, 0x2F, 0x0D }); e.rip (&rate->step_whole);      // comiss xmm1,[step_whole]
  auto at60 = e.jcc8 (cc_ae);                                     // (60 FPS, or the setting off)
  e.cmp_byte0 (&rate->ui_tick);
  auto tick = e.jcc8 (cc_ne);
  e.bytes ({ 0x0F, 0x57, 0xC0 });                                 // xorps xmm0,xmm0
  auto none = e.jcc8 (cc_e);                                      // (still equal)
  e.bind8 (tick);
  e.bytes ({ 0xF3, 0x0F, 0x5E, 0xC1 });                           // divss xmm0,xmm1
  e.bytes ({ 0x0F, 0x28, 0xC8 });                                 // movaps xmm1,xmm0
  SseRip  (e, sse_subss, 1, data);
  e.bytes ({ 0xF3, 0x0F, 0x59, 0xC9 });                           // mulss xmm1,xmm1
  e.bytes ({ 0x0F, 0x2F, 0x0D }); e.rip (data + 4);               // comiss xmm1,[close_sq]
  auto slowed = e.jcc8 (0x7);                                     // ja
  SseRip  (e, sse_movss, 0, data);
  e.bind8 (slowed);
  e.bind8 (none);
  e.bind8 (at60);
  e.bytes ({ 0x0F, 0x10, 0x0C, 0x24 });                           // movups xmm1,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.bytes ({ 0x9D });                                             // popfq
  e.jmp   (site + 5);

  return stub;
}

// mov dword ptr [reg+disp],T (10 bytes): a countdown of T seconds reloaded once it is at 0 or below,
//   for something that repeats while it runs.  What it had gone past 0 was dropped, so every round
//     came out as whole frames, and one more when rounding left a hair over 0: 1/30 s is 2 frames
//       at 60 FPS, but 5 instead of 4 at 120.  Above 60 FPS this loads the time less what the last
//         round ran over, and a hair (frame_eps) less, so that whole frames end where they should.
//   The time is the one it takes at 60 FPS: 0.25 s is 16 frames there, not 15, for the rounding.
//   Also for mov [reg+disp],eax (6 bytes), with the time that is in eax given, or the two it can be,
//     and for movss xmm0,[rip+T] | movss [reg+disp],xmm0 (16 bytes).
//   Keeps every register and the flags.
uint8_t*
BuildRateReloadCarry (emitter_s& e, uint8_t* site, float in_eax = 0.0f, float or_eax = 0.0f)
{
  const bool     sse = site [0] == 0xF3,                          // movss xmm0,[rip+T] first
                 rex = site [0] == 0x41;                          // reg is r8-r15
  uint8_t*       p   = site + (sse ? 11 : rex ? 2 : 1);           // the store's ModRM
  const uint8_t  reg = *p & 7;
  const bool     d8  = (*p & 0xF8) == 0x40;                       // [reg+disp8]

  SK_ReleaseAssert (p [-1] == (sse ? 0x11 : in_eax > 0.0f ? 0x89 : 0xC7) && (d8 || (*p & 0xF8) == 0x80) && reg != 4 &&
                   (! sse || (site [2] == 0x10 && site [3] == 0x05 && site [8] == 0xF3)));

  int32_t disp;
  float   time, hair = rate->frame_eps / rate->x60;

  ++p;

  if (d8) { disp = static_cast <int8_t> (*p); p += 1; }
  else    { memcpy (&disp, p, 4);             p += 4; }

  if      (in_eax > 0.0f) time = in_eax;
  else if (sse)           memcpy (&time, DecodeRipTarget (site, 4, 8), 4);
  else                  { memcpy (&time, p, 4); p += 4; }

  auto at60fps = [](float seconds)                                // (the game's own rounding)
  {
    volatile float left   = seconds;
    float          time60 = 0.0f;

    for (int frames = 1; left > 0.0f && frames < 1000; ++frames)
    {
      left   = left - 1.0f / 60.0f;
      time60 = static_cast <float> (frames) / 60.0f;
    }

    return time60;
  };

  const float time60 = at60fps (time),
              or60   = at60fps (or_eax);

  uint8_t* data = e.p;

  memcpy (e.p, &time,   4); e.p += 4;
  memcpy (e.p, &hair,   4); e.p += 4;
  memcpy (e.p, &time60, 4); e.p += 4;
  memcpy (e.p, &or60,   4); e.p += 4;

  uint8_t* stub = e.p;

  auto timer = [&](uint8_t op, uint8_t xmm)                       // op xmm,[reg+disp]
  {
    e.bytes ({ 0xF3 }); if (rex) e.bytes ({ 0x41 });
    e.bytes ({ 0x0F, op, static_cast <uint8_t> (0x80 | (xmm << 3) | reg) });
    e.i32   (disp);
  };

  if (sse) SseRip (e, sse_movss, 0, data);                        // movss xmm0,[T]
  e.call  (rate_step_fn);
  e.bytes ({ 0x9C });                                             // pushfq
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xE0 });                     // lea rsp,[rsp-20h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  e.bytes ({ 0x0F, 0x11, 0x4C, 0x24, 0x10 });                     // movups [rsp+10h],xmm1

  if (or_eax > 0.0f) e.bytes ({ 0x66, 0x0F, 0x6E, 0xC0 });        // movd xmm0,eax
  else               SseRip  (e, sse_movss, 0, data);             // xmm0 = T

  SseRip  (e, sse_movss, 1, &rate->step);
  e.bytes ({ 0x0F, 0x2F, 0x0D }); e.rip (&rate->step_whole);      // comiss xmm1,[step_whole]
  auto at60 = e.jcc8 (cc_ae);                                     // (60 FPS, or the setting off)
  SseRip  (e, sse_movss, 0, data + 8);                            // xmm0 = T at 60 FPS

  if (or_eax > 0.0f)
  {
    int32_t bits;
    memcpy (&bits, &time, 4);

    e.bytes ({ 0x3D }); e.i32 (bits);                             // cmp eax,T
    auto first = e.jcc8 (cc_e);
    SseRip  (e, sse_movss, 0, data + 12);                         // ... or the other's
    e.bind8 (first);
  }

  timer   (sse_movss, 1);
  e.bytes ({ 0xF3, 0x0F, 0x58, 0xC8 });                           // addss xmm1,xmm0  (what is left + T)
  SseRip  (e, sse_subss, 0, data + 4);
  e.bytes ({ 0xF3, 0x0F, 0x5D, 0xC1 });                           // minss xmm0,xmm1
  e.bind8 (at60);
  timer   (sse_store, 0);
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x0F, 0x10, 0x4C, 0x24, 0x10 });                     // movups xmm1,[rsp+10h]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x20 });                     // lea rsp,[rsp+20h]
  e.bytes ({ 0x9D });                                             // popfq
  e.jmp   (p);

  return stub;
}

// movss [rbx+disp],xmm0 (8 bytes): a countdown of xmm0 60 FPS frames (T) reloaded by a shot, whose
//   next one comes in the frame that finds the countdown at 0 or below: after ceil (T) frames.  Above
//     60 FPS, this rounds T up as 60 FPS does and takes off what the last countdown ran past 0, or else
//       a hair (frame_eps), so that whole frames end where they should.  Keeps every register and the
//         flags.
uint8_t*
BuildRateReloadWhole (emitter_s& e, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0xF3 && site [1] == 0x0F && site [2] == 0x11 && site [3] == 0x83);

  int32_t disp;
  memcpy (&disp, site + 4, 4);

  uint8_t* stub = e.p;

  e.call  (rate_step_fn);
  e.bytes ({ 0x9C });                                             // pushfq
  e.bytes ({ 0x50 });                                             // push rax
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xE0 });                     // lea rsp,[rsp-20h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  e.bytes ({ 0x0F, 0x11, 0x4C, 0x24, 0x10 });                     // movups [rsp+10h],xmm1
  SseRip  (e, sse_movss, 1, &rate->step);
  e.bytes ({ 0x0F, 0x2F, 0x0D }); e.rip (&rate->step_whole);      // comiss xmm1,[step_whole]
  auto at60 = e.jcc8 (cc_ae);                                     // (60 FPS, or the setting off)
  e.bytes ({ 0xF3, 0x0F, 0x2C, 0xC0 });                           // cvttss2si eax,xmm0
  e.bytes ({ 0x0F, 0x57, 0xC9 });                                 // xorps xmm1,xmm1
  e.bytes ({ 0xF3, 0x0F, 0x2A, 0xC8 });                           // cvtsi2ss xmm1,eax
  e.bytes ({ 0x0F, 0x2F, 0xC8 });                                 // comiss xmm1,xmm0
  auto whole = e.jcc8 (cc_ae);
  SseRip  (e, sse_addss, 1, &rate->one);
  e.bind8 (whole);
  e.bytes ({ 0x0F, 0x28, 0xC1 });                                 // movaps xmm0,xmm1      ceil (T)
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x8B }); e.i32 (disp);             // movss xmm1,[rbx+disp]
  e.bytes ({ 0xF3, 0x0F, 0x58, 0xC8 });                           // addss xmm1,xmm0       (with what is left)
  SseRip  (e, sse_subss, 0, &rate->frame_eps);
  e.bytes ({ 0xF3, 0x0F, 0x5D, 0xC1 });                           // minss xmm0,xmm1
  e.bind8 (at60);
  CopyCode (e, site, 8);                                          // movss [rbx+disp],xmm0
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x0F, 0x10, 0x4C, 0x24, 0x10 });                     // movups xmm1,[rsp+10h]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x20 });                     // lea rsp,[rsp+20h]
  e.bytes ({ 0x58, 0x9D });                                       // pop rax | popfq
  e.jmp   (site + 8);

  return stub;
}

// Replaces calls of the game's int (step + 0.99): 1 per frame at any rate above 60 FPS, so
//   a countdown of n frames was over in n frames.  Returns the whole frames that have
//     passed since this call site's last call instead, carrying the rest over.  The game
//       may clobber eax, xmm0 and flags across the call; this keeps the rest.
uint8_t*
BuildRateWholeFrames (emitter_s& e, float* acc)
{
  uint8_t* fn = e.p;

  e.call  (rate_step_fn);
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x0C, 0x24 });                           // movups [rsp],xmm1
  SseRip  (e, sse_movss, 0, acc);
  SseRip  (e, sse_addss, 0, &rate->step);                         // xmm0 = acc + step
  e.bytes ({ 0xF3, 0x0F, 0x2C, 0xC0 });                           // cvttss2si eax,xmm0
  e.bytes ({ 0xF3, 0x0F, 0x2A, 0xC8 });                           // cvtsi2ss xmm1,eax
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xC1 });                           // subss xmm0,xmm1
  SseRip  (e, sse_store, 0, acc);                                 // acc = the fraction left
  e.bytes ({ 0x0F, 0x10, 0x0C, 0x24 });                           // movups xmm1,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.bytes ({ 0xC3 });                                             // ret

  return fn;
}

// A chase factor t, applied as cur += (target - cur) x t once per frame, made frame-rate
//   independent: xmm0 = 1 - (1 - xmm0)^step.  Left alone outside 0 < t < 1 and at step 1.0
//     (the setting off, or 60 FPS).  Keeps every other register and the flags.
//       2^(step x log2 (1 - t)) in x87: fyl2x, then 2^x = 2^int x (2^frac - 1 + 1).
//   'inverse' raises to 1 / step instead: the game's own factor back from a corrected one,
//     where the game mixes it with other factors or keeps it for the next frame.
//   'ui' uses the UI step (EmitRateUiStep), which keeps running in menus, in place of the world's.
uint8_t*
BuildRateChase (emitter_s& e, bool inverse = false, bool ui = false)
{
  const float* step = &rate->step;

  if (ui)
  {
    auto* slot = reinterpret_cast <float *> (e.p);                // This chase's UI step
    *slot = 1.0f;
    e.p += 16;
    step  = slot;
  }

  uint8_t* fn = e.p;

  if (! ui)
    e.call (rate_step_fn);
  e.bytes ({ 0x9C });                                             // pushfq
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xE0 });                     // lea rsp,[rsp-20h]
  e.bytes ({ 0x0F, 0x11, 0x4C, 0x24, 0x10 });                     // movups [rsp+10h],xmm1
  if (ui)
  {
    EmitRateUiStep (e, 1);
    SseRip (e, sse_store, 1, step);
  }
  SseRip  (e, sse_movss, 1, step);
  e.bytes ({ 0x0F, 0x2E, 0x0D }); e.rip (&rate->one);            // ucomiss xmm1,[one]
  auto at_one = e.jcc8 (cc_e);
  e.bytes ({ 0x0F, 0x57, 0xC9 });                                 // xorps xmm1,xmm1
  e.bytes ({ 0x0F, 0x2F, 0xC1 });                                 // comiss xmm0,xmm1
  auto low  = e.jcc8 (cc_be);
  e.bytes ({ 0x0F, 0x2F, 0x05 }); e.rip (&rate->one);            // comiss xmm0,[one]
  auto high = e.jcc8 (cc_ae);
  SseRip  (e, sse_movss, 1, &rate->one);
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xC8 });                           // subss xmm1,xmm0
  e.bytes ({ 0xF3, 0x0F, 0x11, 0x0C, 0x24 });                     // movss [rsp],xmm1      (1 - t)
  if (inverse) {
    e.bytes ({ 0xD9, 0xE8 });                                     // fld1
    RateOp  (e, { 0xD8 }, 6, step);                               // fdiv [step]
  } else {
    RateOp  (e, { 0xD9 }, 0, step);                               // fld [step]
  }
  e.bytes ({ 0xD9, 0x04, 0x24 });                                 // fld [rsp]
  e.bytes ({ 0xD9, 0xF1 });                                       // fyl2x                 x = step log2 (1 - t)
  e.bytes ({ 0xD9, 0xC0, 0xD9, 0xFC });                           // fld st0 | frndint
  e.bytes ({ 0xDC, 0xE9 });                                       // fsub st1,st0          frac, int
  e.bytes ({ 0xD9, 0xC9, 0xD9, 0xF0 });                           // fxch st1 | f2xm1
  e.bytes ({ 0xD9, 0xE8, 0xDE, 0xC1 });                           // fld1 | faddp st1,st0
  e.bytes ({ 0xD9, 0xFD, 0xDD, 0xD9 });                           // fscale | fstp st1
  e.bytes ({ 0xD9, 0x1C, 0x24 });                                 // fstp [rsp]            (1 - t)^step
  SseRip  (e, sse_movss, 0, &rate->one);
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0x04, 0x24 });                     // subss xmm0,[rsp]
  e.bind8 (at_one);
  e.bind8 (low);
  e.bind8 (high);
  e.bytes ({ 0x0F, 0x10, 0x4C, 0x24, 0x10 });                     // movups xmm1,[rsp+10h]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x20 });                     // lea rsp,[rsp+20h]
  e.bytes ({ 0x9D, 0xC3 });                                       // popfq | ret

  return fn;
}

// movaps xmm0,xmmN | call chase | movaps xmmN,xmm0, keeping xmm0
void
EmitRateChase (emitter_s& e, uint8_t* chase, int xmm)
{
  const uint8_t n = static_cast <uint8_t> (xmm & 7);

  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  if (xmm >= 8) e.bytes ({ 0x41 });
  e.bytes ({ 0x0F, 0x28, static_cast <uint8_t> (0xC0 | n) });     // movaps xmm0,xmmN
  e.call  (chase);
  if (xmm >= 8) e.bytes ({ 0x44 });
  e.bytes ({ 0x0F, 0x28, static_cast <uint8_t> (0xC0 | (n << 3)) }); // movaps xmmN,xmm0
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
}

// <len bytes of the original> | chase-correct each register in xmms
uint8_t*
BuildRateChaseAfter (emitter_s& e, uint8_t* chase, uint8_t* site, size_t len, std::initializer_list <int> xmms)
{
  uint8_t* stub = e.p;
  CopyCode (e, site, len);
  for (int x : xmms)
    EmitRateChase (e, chase, x);
  e.jmp   (site + len);

  return stub;
}

// mulss xmmN,[rip+k]  (8 bytes at 'site', N 1-7): a chase share k, once per frame.  xmmN *=
//   chase (k) instead; keeps xmm0 and the flags.
uint8_t*
BuildRateChaseRipMul (emitter_s& e, uint8_t* chase, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0xF3 && site [1] == 0x0F && site [2] == 0x59 &&
                    (site [3] & 0xC7) == 0x05 && (site [3] & 0x38) != 0);

  const uint8_t n    = (site [3] >> 3) & 7;
  uint8_t*      stub = e.p;

  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  SseRip  (e, sse_movss, 0, DecodeRipTarget (site, 4, 8));        // xmm0 = k
  e.call  (chase);
  e.bytes ({ 0xF3, 0x0F, 0x59,
             static_cast <uint8_t> (0xC0 | (n << 3)) });          // mulss xmmN,xmm0
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.jmp   (site + 8);

  return stub;
}

// A character has reached a point of its route (entered in place of what notes that, 'len' bytes at
//   'site'): if it is the last one it keeps walking, as if it had not been reached yet, for the time
//     its last two steps at 60 FPS are longer than two of this frame rate's, see "Route ends" in
//       InstallRateFixes.  That time is in +BF4, which the game does not use.  'npc': the point and the
//         route are in the NPC's state, else in the enemy itself.  Every volatile register is free here.
uint8_t*
BuildRateRouteEnd (emitter_s& e, uint8_t* site, size_t len, const uint8_t* points, bool npc)
{
  SK_ReleaseAssert (site [-6] == 0x0F && (site [-5] == 0x83 || site [-5] == 0x84));

  const uint8_t* walk_on = DecodeRipTarget (site - 6, 2, 6);      // where "not reached yet" goes

  // 2 - 2 steps, less what a frame at 60 FPS may be short of a whole one (as step_whole)
  const uint8_t* data = e.p;
  const float    two  = 1.9f;
  memcpy (e.p, &two, 4); e.p += 4;

  uint8_t* stub = e.p;

  e.call  (rate_step_fn);
  SseRip  (e, sse_movss, 0, &rate->step);
  e.bytes ({ 0x0F, 0x2F, 0x05 }); e.rip (&rate->step_whole);      // comiss xmm0,[step_whole]
  auto at60 = e.jcc32 (cc_ae);                                    // (60 FPS, or the setting off)
  e.cmp_byte0 (&rate->off_routeends);
  auto off  = e.jcc32 (cc_ne);
  if (npc) e.bytes ({ 0x48, 0x8D, 0x4B, 0x68 });                  // lea rcx,[rbx+68h]
  else     e.bytes ({ 0x48, 0x89, 0xD9 });                        // mov rcx,rbx
  e.call  (points);                                               // eax = how many points it has
  if (npc)
  {
    e.bytes ({ 0x8B, 0x4B, 0x44 });                               // mov ecx,[rbx+44h]       this point
    e.bytes ({ 0x83, 0x7B, 0x60, 0x00 });                         // cmp dword [rbx+60h],0   backwards?
  }
  else
  {
    e.bytes ({ 0x8B, 0x8F, 0xF0, 0x0B, 0x00, 0x00 });             // mov ecx,[rdi+BF0h]
    e.bytes ({ 0x83, 0xBF, 0x10, 0x0C, 0x00, 0x00, 0x00 });       // cmp dword [rdi+C10h],0
  }
  e.bytes ({ 0xBA }); e.i32 (1);                                  // mov edx,1
  e.bytes ({ 0x41, 0xB8 }); e.i32 (-1);                           // mov r8d,-1
  e.bytes ({ 0x41, 0x0F, 0x45, 0xD0 });                           // cmovne edx,r8d
  e.bytes ({ 0x01, 0xD1 });                                       // add ecx,edx             the next one
  auto before = e.jcc8 (cc_s);
  e.bytes ({ 0x39, 0xC1 });                                       // cmp ecx,eax
  auto more = e.jcc32 (cc_l);
  e.bind8 (before);
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x87, 0xF4, 0x0B, 0x00, 0x00 });   // movss xmm0,[rdi+BF4h]
  e.bytes ({ 0x0F, 0x57, 0xC9 });                                 // xorps xmm1,xmm1
  e.bytes ({ 0x0F, 0x2F, 0xC1 });                                 // comiss xmm0,xmm1
  auto none = e.jcc8 (cc_b);                                      // (never a time: start at 0)
  e.bytes ({ 0x0F, 0x2F, 0x05 }); e.rip (&rate->step_max);        // comiss xmm0,[step_max]
  auto time = e.jcc8 (cc_b);
  e.bind8 (none);
  e.bytes ({ 0x0F, 0x57, 0xC0 });                                 // xorps xmm0,xmm0
  e.bind8 (time);
  SseRip  (e, sse_movss, 1, &rate->step);
  SseRip  (e, sse_movss, 2, data);
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xD1 });                           // subss xmm2,xmm1
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xD1 });                           // subss xmm2,xmm1
  e.bytes ({ 0x0F, 0x2F, 0xC2 });                                 // comiss xmm0,xmm2
  auto stop = e.jcc8 (cc_ae);
  e.bytes ({ 0xF3, 0x0F, 0x58, 0xC1 });                           // addss xmm0,xmm1
  e.bytes ({ 0xF3, 0x0F, 0x11, 0x87, 0xF4, 0x0B, 0x00, 0x00 });   // movss [rdi+BF4h],xmm0
  e.jmp   (walk_on);
  e.bind8 (stop);
  e.bytes ({ 0x83, 0xA7, 0xF4, 0x0B, 0x00, 0x00, 0x00 });         // and dword [rdi+BF4h],0
  e.bind32 (at60);
  e.bind32 (off);
  e.bind32 (more);
  CopyCode (e, site, len);
  e.jmp   (site + len);

  return stub;
}

// mulss xmmN,xmmK | <the rest of len bytes>  (N and K 1-7): the same with the share in xmmK, which
//   the code after still needs as it is.  Keeps xmm0, xmmK and the flags.
uint8_t*
BuildRateChaseRegMul (emitter_s& e, uint8_t* chase, uint8_t* site, size_t len)
{
  SK_ReleaseAssert (site [0] == 0xF3 && site [1] == 0x0F && site [2] == 0x59 &&
                    (site [3] & 0xC0) == 0xC0 && (site [3] & 0x38) != 0 && (site [3] & 7) != 0);

  uint8_t* stub = e.p;

  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  e.bytes ({ 0x0F, 0x28,
             static_cast <uint8_t> (0xC0 | (site [3] & 7)) });    // movaps xmm0,xmmK
  e.call  (chase);
  e.bytes ({ 0xF3, 0x0F, 0x59,
             static_cast <uint8_t> (site [3] & 0xF8) });          // mulss xmmN,xmm0
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  CopyCode (e, site + 4, len - 4);
  e.jmp   (site + len);

  return stub;
}

// movss xmmN,[rip+k]  (8 bytes at 'site'): a chase share k, once per frame  ->  chase (k)
uint8_t*
BuildRateChaseRipLoad (emitter_s& e, uint8_t* chase, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0xF3 && site [1] == 0x0F && site [2] == 0x10 && (site [3] & 0xC7) == 0x05);

  const int n    = (site [3] >> 3) & 7;
  uint8_t*  stub = e.p;

  SseRip        (e, sse_movss, n, DecodeRipTarget (site, 4, 8));
  EmitRateChase (e, chase, n);
  e.jmp         (site + 8);

  return stub;
}

// dec eax | mov dword [rbx+held],1  (12 bytes at 'site'), eax a count of frames, held only ever
//   tested for 0: the time that is not a whole 60 FPS frame yet is kept in held above its lowest
//     bit (x 65536), and eax goes down by the whole ones.
uint8_t*
BuildRateHeldFrames (emitter_s& e, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0xFF && site [1] == 0xC8 && site [2] == 0xC7 && site [3] == 0x83);

  int32_t held;
  memcpy (&held, site + 4, 4);

  uint8_t* stub = e.p;

  e.call  (rate_step_fn);
  e.bytes ({ 0x51, 0x52 });                                       // push rcx | push rdx
  e.bytes ({ 0x8B, 0x8B }); e.i32 (held);                         // mov ecx,[rbx+held]
  e.bytes ({ 0xD1, 0xE9 });                                       // shr ecx,1
  e.bytes ({ 0x81, 0xE1 }); e.i32 (0xFFFF);                       // and ecx,0FFFFh
  RateOp  (e, { 0x03 }, 1, &rate->step_q16);                      // add ecx,[step_q16]
  e.bytes ({ 0x89, 0xCA });                                       // mov edx,ecx
  e.bytes ({ 0xC1, 0xEA, 0x10 });                                 // shr edx,16
  e.bytes ({ 0x29, 0xD0 });                                       // sub eax,edx
  e.bytes ({ 0x31, 0xD2 });                                       // xor edx,edx
  e.bytes ({ 0x85, 0xC0 });                                       // test eax,eax
  e.bytes ({ 0x0F, 0x48, 0xC2 });                                 // cmovs eax,edx
  e.bytes ({ 0x81, 0xE1 }); e.i32 (0xFFFF);                       // and ecx,0FFFFh
  e.bytes ({ 0x8D, 0x4C, 0x09, 0x01 });                           // lea ecx,[rcx+rcx+1]
  e.bytes ({ 0x89, 0x8B }); e.i32 (held);                         // mov [rbx+held],ecx
  e.bytes ({ 0x5A, 0x59 });                                       // pop rdx | pop rcx
  e.jmp   (site + 12);

  return stub;
}

// For calls of the game's time scale getter where UI code steps a timer by its result once per
//   frame: calls it, then x UI step (1.0 while the setting is off).  The getter writes rax, xmm0
//     and the flags; so does this.
uint8_t*
BuildRateUiScaleCall (emitter_s& e, uint8_t* getter)
{
  uint8_t* fn = e.p;

  e.call  (getter);                                               // xmm0 = time scale
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x0C, 0x24 });                           // movups [rsp],xmm1
  EmitRateUiStep (e, 1);                                          // xmm1 = UI step
  e.bytes ({ 0xF3, 0x0F, 0x59, 0xC1 });                           // mulss xmm0,xmm1
  e.bytes ({ 0x0F, 0x10, 0x0C, 0x24 });                           // movups xmm1,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.bytes ({ 0xC3 });                                             // ret

  return fn;
}

// A call to the angle ease exe+262910 (xmm0 = cur, xmm1 = target, xmm2 = share, xmm3 = cap per frame)
//   with per-frame constants, at 'site' (E8 rel32):  share chase-corrected, cap x step, then the call.
uint8_t*
BuildRateEaseCall (emitter_s& e, uint8_t* chase, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0xE8);

  uint8_t* target = DecodeRipTarget (site, 1, 5);
  uint8_t* stub   = e.p;

  e.call  (rate_step_fn);
  EmitRateChase (e, chase, 2);
  SseRip  (e, sse_mulss, 3, &rate->step);
  e.call  (target);
  e.jmp   (site + 5);

  return stub;
}

// movss xmm2,[rax+4]  (5 bytes at 'site'): a per-frame multiplier k, used as  x *= k  every
//   frame.  xmm2 = k ^ step = 1 - chase (1 - k), for 0 < k < 1 (others kept).  Keeps the flags.
uint8_t*
BuildRatePowLoadXmm2 (emitter_s& e, uint8_t* chase, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0xF3 && site [1] == 0x0F && site [2] == 0x10 && site [3] == 0x50);

  uint8_t* stub = e.p;

  CopyCode (e, site, 5);
  e.bytes ({ 0x9C });                                             // pushfq
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xE8 });                     // lea rsp,[rsp-18h]  (16-aligned with pushfq)
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  SseRip  (e, sse_movss, 0, &rate->one);
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xC2 });                           // subss xmm0,xmm2      1 - k
  e.call  (chase);
  SseRip  (e, sse_movss, 2, &rate->one);
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xD0 });                           // subss xmm2,xmm0      k ^ step
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x18 });                     // lea rsp,[rsp+18h]
  e.bytes ({ 0x9D });                                             // popfq
  e.jmp   (site + 5);

  return stub;
}

// The +694 lag filter: t = prev + (t - prev) x k every frame, k corrected the same way.
//   mulss xmm7,[rsi+694h] -> xmm7 *= chase (k)
uint8_t*
BuildRateChaseLag (emitter_s& e, uint8_t* chase, uint8_t* site)
{
  uint8_t* stub = e.p;
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x86 }); e.i32 (0x694);            // movss xmm0,[rsi+694h]
  e.call  (chase);
  e.bytes ({ 0xF3, 0x0F, 0x59, 0xF8 });                           // mulss xmm7,xmm0
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.jmp   (site + 8);

  return stub;
}

// movss [rsi+698h],xmm9 -> stores unchase (xmm9): the lag filter's previous factor stays
//   the game's own, so it compares with this frame's uncorrected one
uint8_t*
BuildRateChaseKeep (emitter_s& e, uint8_t* unchase, uint8_t* site)
{
  uint8_t* stub = e.p;
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  e.bytes ({ 0x41, 0x0F, 0x28, 0xC1 });                           // movaps xmm0,xmm9
  e.call  (unchase);
  e.bytes ({ 0xF3, 0x0F, 0x11, 0x86 }); e.i32 (0x698);            // movss [rsi+698h],xmm0
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.jmp   (site + 9);

  return stub;
}

// mulss xmm0,xmm7 | addss xmm9,xmm0: xmm9 = p x rate + (1 - p) x chase factor, mixed
//   from the game's own factor and corrected once; xmm0 left as the game leaves it
uint8_t*
BuildRateChaseMix (emitter_s& e, uint8_t* chase, uint8_t* unchase, uint8_t* site)
{
  uint8_t* stub = e.p;
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x0C, 0x24 });                           // movups [rsp],xmm1
  e.bytes ({ 0x0F, 0x28, 0xC8 });                                 // movaps xmm1,xmm0      (1 - p)
  e.bytes ({ 0x0F, 0x28, 0xC7 });                                 // movaps xmm0,xmm7
  e.call  (unchase);
  e.bytes ({ 0xF3, 0x0F, 0x59, 0xC1 });                           // mulss xmm0,xmm1
  e.bytes ({ 0xF3, 0x44, 0x0F, 0x58, 0xC8 });                     // addss xmm9,xmm0
  EmitRateChase (e, chase, 9);
  e.bytes ({ 0x0F, 0x28, 0xC1 });                                 // movaps xmm0,xmm1
  e.bytes ({ 0xF3, 0x0F, 0x59, 0xC7 });                           // mulss xmm0,xmm7
  e.bytes ({ 0x0F, 0x10, 0x0C, 0x24 });                           // movups xmm1,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.jmp   (site + 9);

  return stub;
}

// mulss xmm8,xmm7 -> xmm8 *= unchase (xmm7)
uint8_t*
BuildRateChaseUnMul (emitter_s& e, uint8_t* unchase, uint8_t* site)
{
  uint8_t* stub = e.p;
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  e.bytes ({ 0x0F, 0x28, 0xC7 });                                 // movaps xmm0,xmm7
  e.call  (unchase);
  e.bytes ({ 0xF3, 0x44, 0x0F, 0x59, 0xC0 });                     // mulss xmm8,xmm0
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.jmp   (site + 5);

  return stub;
}

// mulss xmmN,[rip+c] (re-emitted, since it is rip-relative) | chase-correct xmmN
uint8_t*
BuildRateChaseMul (emitter_s& e, uint8_t* chase, uint8_t* site, size_t len, int xmm)
{
  uint8_t* stub = e.p;
  SseRip  (e, sse_mulss, xmm, DecodeRipTarget (site, len - 4, len));
  EmitRateChase (e, chase, xmm);
  e.jmp   (site + len);

  return stub;
}

// The argument loads of an angle ease  cur += clamp (wrap (target - cur) x min (t, 1), +-cap)
//   (exe+262910: xmm3 = cap per frame, xmm2 = t), len bytes at 'site' (moved, not rip-relative):
//     the cap x step and t chase-corrected, so the angle turns as fast per second at any rate.
uint8_t*
BuildRateEaseCap (emitter_s& e, uint8_t* chase, uint8_t* site, size_t len)
{
  uint8_t* stub = e.p;
  CopyCode (e, site, len);
  e.call   (rate_step_fn);
  SseRip   (e, sse_mulss, 3, &rate->step);
  EmitRateChase (e, chase, 2);
  e.jmp    (site + len);

  return stub;
}

// minss xmm1,[rip+hi] | maxss xmm1,[rip+lo] (16 bytes): a step clamped to so much per frame,
//   made  clamp (xmm1 / step, lo, hi) x step,  the same limit per second at any frame rate.
uint8_t*
BuildRateClampPerFrame (emitter_s& e, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0xF3 && site [1] == 0x0F && site [2]  == 0x5D && site [3]  == 0x0D &&
                    site [8] == 0xF3 && site [9] == 0x0F && site [10] == 0x5F && site [11] == 0x0D);

  uint8_t* stub = e.p;
  e.call  (rate_step_fn);
  SseRip  (e, sse_divss, 1, &rate->step);
  SseRip  (e, sse_minss, 1, DecodeRipTarget (site,     4,  8));
  SseRip  (e, sse_maxss, 1, DecodeRipTarget (site + 8, 4,  8));
  SseRip  (e, sse_mulss, 1, &rate->step);
  e.jmp   (site + 16);

  return stub;
}

// mulss xmmN,[base+disp32] (a chase factor kept in memory; N not 0, base not rsp)
//   -> xmmN *= chase ([base+disp32]).  8 bytes, or 9 with a REX prefix.  nullptr if the
//     instruction is not of that form.
uint8_t*
BuildRateChaseMulMem (emitter_s& e, uint8_t* chase, uint8_t* site)
{
  const bool    has_rex = (site [1] & 0xF0) == 0x40;
  const uint8_t rex     = has_rex ? site [1] : 0;
  const uint8_t* op     = site + (has_rex ? 2 : 1);
  const size_t  len     = has_rex ? 9 : 8;

  if (site [0] != 0xF3 || op [0] != 0x0F || op [1] != 0x59 || (rex & 0x0A) != 0)
    return nullptr;

  const uint8_t modrm = op [2];
  const int     xmm   = ((modrm >> 3) & 7) | ((rex & 4) ? 8 : 0);

  if ((modrm & 0xC0) != 0x80 || (modrm & 7) == 4 || xmm == 0)
    return nullptr;

  int32_t disp = 0;
  memcpy (&disp, op + 3, sizeof (disp));

  uint8_t* stub = e.p;
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  e.bytes ({ 0xF3 });
  if (rex & 1) e.bytes ({ 0x41 });
  e.bytes ({ 0x0F, 0x10, static_cast <uint8_t> (modrm & 0xC7) }); // movss xmm0,[base+disp32]
  e.i32   (disp);
  e.call  (chase);
  e.bytes ({ 0xF3 });
  if (xmm >= 8) e.bytes ({ 0x44 });
  e.bytes ({ 0x0F, 0x59, static_cast <uint8_t> (0xC0 | ((xmm & 7) << 3)) }); // mulss xmmN,xmm0
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.jmp   (site + len);

  return stub;
}

float
ReadRipFloat (uint8_t* instr, size_t disp_offset, size_t instr_len)
{
  float v = 0.0f;
  memcpy (&v, DecodeRipTarget (instr, disp_offset, instr_len), sizeof (v));
  return v;
}

// An effect (this = rcx or r10) that draws a new random shape every frame: above 60 FPS it gets the
//   same random numbers (+1B4) for every frame of a 60 FPS frame, so it keeps its shape for 1/60 s and
//     still follows what it hangs on.  'len' bytes at 'site' come after it and set eax or don't use it.
uint8_t*
BuildRateEffectSeed (emitter_s& e, uint8_t* site, size_t len, bool r10)
{
  uint8_t* stub = e.p;

  e.bytes ({ 0x0F, 0xB6, 0x05 }); e.rip (&rate->tick_no);         // movzx eax,[tick_no]
  e.bytes ({ 0x85, 0xC0 });                                       // test eax,eax
  auto own = e.jcc8 (cc_e);
  e.bytes ({ 0x69, 0xC0, 0xB1, 0x79, 0x37, 0x9E });               // imul eax,eax,9E3779B1h
  if (r10) e.bytes ({ 0x44, 0x31, 0xD0 });                        // xor eax,r10d
  else     e.bytes ({ 0x31, 0xC8 });                              // xor eax,ecx
  e.bytes ({ 0x69, 0xC0, 0x6B, 0xCA, 0xEB, 0x85 });               // imul eax,eax,85EBCA6Bh
  if (r10) e.bytes ({ 0x41, 0x89, 0x82 });
  else     e.bytes ({ 0x89, 0x81 });
  e.i32   (0x1B4);                                                // mov [this+1B4h],eax
  e.bind8 (own);
  CopyCode (e, site, len);
  e.jmp   (site + len);

  return stub;
}

// xmm0 = xmm0 ^ UI step, for anything above 0: what is left of something after this frame, or how much it
//   has grown, from the same for one 60 FPS frame.  Left alone at a step of 1.0.  Keeps every other
//     register and the flags.  As BuildRateChase does it, which takes 1 - xmm0 and stops at 1.
uint8_t*
BuildRatePower (emitter_s& e)
{
  uint8_t* fn = e.p;

  e.bytes ({ 0x9C });                                             // pushfq
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xE0 });                     // lea rsp,[rsp-20h]
  e.bytes ({ 0x0F, 0x11, 0x4C, 0x24, 0x10 });                     // movups [rsp+10h],xmm1
  EmitRateUiStep (e, 1);
  e.bytes ({ 0x0F, 0x2E, 0x0D }); e.rip (&rate->one);            // ucomiss xmm1,[one]
  auto at_one = e.jcc8 (cc_e);
  e.bytes ({ 0xF3, 0x0F, 0x11, 0x4C, 0x24, 0x04 });               // movss [rsp+4],xmm1    (step)
  e.bytes ({ 0x0F, 0x57, 0xC9 });                                 // xorps xmm1,xmm1
  e.bytes ({ 0x0F, 0x2F, 0xC1 });                                 // comiss xmm0,xmm1
  auto low  = e.jcc8 (cc_be);
  e.bytes ({ 0xF3, 0x0F, 0x11, 0x04, 0x24 });                     // movss [rsp],xmm0
  e.bytes ({ 0xD9, 0x44, 0x24, 0x04 });                           // fld [rsp+4]
  e.bytes ({ 0xD9, 0x04, 0x24 });                                 // fld [rsp]
  e.bytes ({ 0xD9, 0xF1 });                                       // fyl2x                 x = step log2 (xmm0)
  e.bytes ({ 0xD9, 0xC0, 0xD9, 0xFC });                           // fld st0 | frndint
  e.bytes ({ 0xDC, 0xE9 });                                       // fsub st1,st0          frac, int
  e.bytes ({ 0xD9, 0xC9, 0xD9, 0xF0 });                           // fxch st1 | f2xm1
  e.bytes ({ 0xD9, 0xE8, 0xDE, 0xC1 });                           // fld1 | faddp st1,st0
  e.bytes ({ 0xD9, 0xFD, 0xDD, 0xD9 });                           // fscale | fstp st1
  e.bytes ({ 0xD9, 0x1C, 0x24 });                                 // fstp [rsp]
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x04, 0x24 });                     // movss xmm0,[rsp]
  e.bind8 (at_one);
  e.bind8 (low);
  e.bytes ({ 0x0F, 0x10, 0x4C, 0x24, 0x10 });                     // movups xmm1,[rsp+10h]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x20 });                     // lea rsp,[rsp+20h]
  e.bytes ({ 0x9D, 0xC3 });                                       // popfq | ret

  return fn;
}

// addss xmmD,xmmX | divss xmmX,xmmD (8 bytes at 'site', registers 0-7, D is not used after): the end of
//   the effects' own form of a decay, x / (step (1 - x) + x), with step (1 - x) in xmmD and x, what is
//     left after a 60 FPS frame, in xmmX.  That is x at a step of 1.0, but not its root at 0.5: two
//       steps of 0.5 leave 0.21 where one of 1.0 leaves 0.3.  So the game's form with the step a
//         60 FPS frame would have here (an effect's own speed and slow motion are in it), and the
//           power of the real one of that.
//   nullptr if the instructions are not these.
uint8_t*
BuildRateEffectDecay (emitter_s& e, uint8_t* power, uint8_t* site)
{
  const int d = (site [3] >> 3) & 7,
            x =  site [3]       & 7;

  if ( site [0] != 0xF3 || site [1] != 0x0F || site [2] != sse_addss || (site [3] & 0xC0) != 0xC0 ||
       site [4] != 0xF3 || site [5] != 0x0F || site [6] != 0x5E || site [7] != (0xC0 | (x << 3) | d) || d == x || x == 0 || d == 0 )
    return nullptr;

  uint8_t* stub = e.p;

  e.bytes  ({ 0x9C });                                            // pushfq
  e.bytes  ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                    // lea rsp,[rsp-10h]
  e.bytes  ({ 0x0F, 0x11, 0x04, 0x24 });                          // movups [rsp],xmm0
  EmitRateUiStep (e, 0);
  e.bytes  ({ 0xF3, 0x0F, 0x5E, static_cast <uint8_t> (0xC0 | (d << 3)) }); // divss xmmD,xmm0
  CopyCode (e, site, 8);
  e.bytes  ({ 0x0F, 0x28, static_cast <uint8_t> (0xC0 | x) });    // movaps xmm0,xmmX
  e.call   (power);
  e.bytes  ({ 0xF3, 0x0F, 0x10, static_cast <uint8_t> (0xC0 | (x << 3)) }); // movss xmmX,xmm0
  e.bytes  ({ 0x0F, 0x10, 0x04, 0x24 });                          // movups xmm0,[rsp]
  e.bytes  ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                    // lea rsp,[rsp+10h]
  e.bytes  ({ 0x9D });                                            // popfq
  e.jmp    (site + 8);

  return stub;
}

// What an amount used once per frame becomes (BuildRateOperand), and the other forms in the list of
//   enemy fixes
enum rate_kind_e
{
  rate_step,      // x * step: added to something
  rate_share,     // 1 - (1 - x) ^ step: the share of a distance that is taken
  rate_keep,      // x ^ step, below 1: what is left of something (x *= 0.9)
  rate_grow,      // x ^ step, above 1: something grows (x *= 1.025)

  rate_reg_keep,  // subss xmmN,xmmK | ...: xmmK = xmmK ^ step first, as the code after uses it too
  rate_vec_add,   // BuildRateVecAdd
  rate_vec_copy,  // BuildRateVecCopy
  rate_ease_call, // BuildRateEaseCall
  rate_before_0,  // BuildRateScaleThenAdd, xmm0
  rate_before_1,  //                        xmm1
  rate_before_8,  //                        xmm8
  rate_after_0,   // BuildRateLoadScale, xmm0
  rate_after_2,   //                     xmm2
  rate_past_zero, // BuildRatePastZero
  rate_reload,    // BuildRateReloadCarry
  rate_reload_eax, //                     mov [reg+disp],eax with 0.25 s in eax
  rate_reload_eax2, //                    ... with 0.1 or 0.05 s
  rate_reload_eax3, //                    ... with 0.2 s
  rate_share_step, // mulss xmmN,xmmK (4 bytes, a share) | <op> xmmN,[rip+c] (an amount x step):
                  //   x -= x * share + c, as two BuildRateOperand stubs in a row

  rate_real,      // x * UI step: added to something that counts in real time (menus, scripts)
  rate_load_step, // movss xmmN,[rip+c] (N 0-7) | <op> xmmM,xmmN: only what is added is x * step, as the
                  //   code after uses xmmN too
  rate_tick,      // BuildRateTick
  rate_tick_cmp,  // BuildRateTickSub
  rate_tick_lea,  // BuildRateTickLea
  rate_tick_ms,   // BuildRateTickMs

  rate_moved_sq,  // BuildRateMovedSq
  rate_moved,     // BuildRateMoved
  rate_per_move,  // BuildRateLoadDivide: a factor in xmm2 for how far something moved in this frame
  rate_stairs,    // BuildRateStairs
  rate_kept_time, // BuildRateKeptTime
  rate_unscaled,  // BuildRateUnscaled
  rate_step_double, // BuildRateStepDouble
  rate_tick_far,  // BuildRateTickFar: an enemy's
  rate_turn_sound, // BuildRateTurnSound
  rate_real_share // rate_share by the UI's step: give the chase function that uses it (BuildRateChase, 'ui')
};

// xmm0 -> what 'kind' makes of it, with xmmT free to use.  Keeps the other registers and the flags.
void
EmitRateKind (emitter_s& e, uint8_t* chase, rate_kind_e kind, int t)
{
  const auto T = static_cast <uint8_t> (t);

  const uint8_t t_less_0 [] = { 0xF3, 0x0F, 0x5C, static_cast <uint8_t> (0xC0 | (T << 3)) },
                t_by_0   [] = { 0xF3, 0x0F, 0x5E, static_cast <uint8_t> (0xC0 | (T << 3)) },
                less_t   [] = { 0xF3, 0x0F, 0x5C, static_cast <uint8_t> (0xC0 | T) },
                by_t     [] = { 0xF3, 0x0F, 0x5E, static_cast <uint8_t> (0xC0 | T) };

  switch (kind)
  {
    case rate_step:
      e.call   (rate_step_fn);
      SseRip   (e, sse_mulss, 0, &rate->step);
      break;

    case rate_real:
      e.bytes  ({ 0x9C });                                        // pushfq
      EmitRateUiStep (e, t);
      e.bytes  ({ 0x9D });                                        // popfq
      e.bytes  ({ 0xF3, 0x0F, 0x59, static_cast <uint8_t> (0xC0 | T) }); // mulss xmm0,xmmT
      break;

    case rate_share:
    case rate_real_share:
      e.call   (chase);
      break;

    case rate_keep:                                               // 1 - chase (1 - x)
      SseRip   (e, sse_movss, t, &rate->one);
      CopyCode (e, t_less_0, 4);                                  // subss xmmT,xmm0
      e.bytes  ({ 0x0F, 0x28, static_cast <uint8_t> (0xC0 | T) }); // movaps xmm0,xmmT
      e.call   (chase);
      SseRip   (e, sse_movss, t, &rate->one);
      CopyCode (e, t_less_0, 4);
      e.bytes  ({ 0x0F, 0x28, static_cast <uint8_t> (0xC0 | T) });
      break;

    case rate_grow:                                               // 1 / (1 - chase (1 - 1 / x))
      SseRip   (e, sse_movss, t, &rate->one);
      CopyCode (e, t_by_0, 4);                                    // divss xmmT,xmm0
      SseRip   (e, sse_movss, 0, &rate->one);
      CopyCode (e, less_t, 4);                                    // subss xmm0,xmmT
      e.call   (chase);
      SseRip   (e, sse_movss, t, &rate->one);
      CopyCode (e, t_less_0, 4);
      SseRip   (e, sse_movss, 0, &rate->one);
      CopyCode (e, by_t, 4);                                      // divss xmm0,xmmT
      break;

    default:
      SK_ReleaseAssert (false);
  }
}

// movss / addss / mulss / subss xmmN,<xmmK or memory>, or movaps xmmN,xmmK | <the rest of len bytes>,
//   none of it rip-relative: the operand is an amount for one 60 FPS frame, and is used as 'kind'
//     makes it, while xmmK or the memory stays as it is.  Keeps the other registers and the flags.
//       nullptr if the instruction is not of that form.  Goes on at 'next' (another stub) if given,
//         else after the len bytes.
uint8_t*
BuildRateOperand (emitter_s& e, uint8_t* chase, uint8_t* site, size_t len, rate_kind_e kind, uint8_t* next = nullptr)
{
  uint8_t*      p    = site;
  const bool    ss   = *p == 0xF3;             if (ss) ++p;
  const uint8_t rex  = (*p & 0xF0) == 0x40 ? *p++ : 0x40;
  const uint8_t op   = p [1],
                mod  = p [2] >> 6,
                rm   = p [2] & 7;
  const int     n    = ((p [2] >> 3) & 7) | ((rex & 4) << 1),
                t    = n == 1 ? 2 : 1;
  const bool    load = op == (ss ? sse_movss : 0x28);

  if (p [0] != 0x0F || (load ? ss == (mod == 3) : ! ss || (op != sse_addss && op != sse_mulss && op != sse_subss)))
    return nullptr;

  p += 3;

  const bool    rip  = mod == 0 && rm == 5;
  const uint8_t sib  = mod != 3 && rm == 4 ? *p++ : 0;

  if (mod == 0 && rm == 4 && (sib & 7) == 5)
    return nullptr;

  int32_t disp = 0;

  if      (rip || mod == 2) { memcpy (&disp, p, 4); p += 4; }
  else if (mod == 1)          disp = static_cast <int8_t> (*p++);

  if (mod != 3 && rm == 4 && (sib & 7) == 4 && ! (rex & 1))       // from rsp, which is 20h lower below
    disp += 0x20;

  const uint8_t T    = static_cast <uint8_t> (t << 3);
  uint8_t*      stub = e.p;

  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xE0 });                     // lea rsp,[rsp-20h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  e.bytes ({ 0x0F, 0x11, static_cast <uint8_t> (0x44 | T), 0x24, 0x10 }); // movups [rsp+10h],xmmT

  if (rip)
    SseRip (e, sse_movss, 0, p + disp);
  else if (mod == 3)
    e.bytes ({ static_cast <uint8_t> (0x40 | (rex & 1)), 0x0F, 0x28, static_cast <uint8_t> (0xC0 | rm) }); // movaps xmm0,xmmK
  else
  {
    e.bytes ({ 0xF3, static_cast <uint8_t> (0x40 | (rex & 3)), 0x0F, 0x10, static_cast <uint8_t> (0x80 | rm) });
    if (rm == 4)
      e.bytes ({ sib });
    e.i32 (disp);                                                 // movss xmm0,[memory]
  }

  EmitRateKind (e, chase, kind, t);

  e.bytes ({ 0x0F, 0x28, static_cast <uint8_t> (0xC0 | T) });     // movaps xmmT,xmm0
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  if (! load)
    e.bytes ({ 0xF3 });
  e.bytes ({ static_cast <uint8_t> (0x40 | (rex & 4)), 0x0F, static_cast <uint8_t> (load ? 0x28 : op),
             static_cast <uint8_t> (0xC0 | ((n & 7) << 3) | t) }); // <op> xmmN,xmmT
  e.bytes ({ 0x0F, 0x10, static_cast <uint8_t> (0x44 | T), 0x24, 0x10 }); // movups xmmT,[rsp+10h]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x20 });                     // lea rsp,[rsp+20h]
  CopyCode (e, p, site + len - p);
  e.jmp   (next != nullptr ? next : site + len);

  return stub;
}

// Whole-number counters (dec eax | mov [rbx+134h],eax ..) can't take half a step: they only count on
//   frames that start a 60 FPS frame (ui_tick).  On the others, the first 'gated' of the len bytes at
//     'site' are left out, or the game goes on where the jump instruction at site + 'jump' leads.
//       'rip': where the gated bytes have a rip-relative address (0: nowhere), which ends its
//         instruction.  The code after must set the flags itself, and may see the same count again.
//           It can also be in the bytes after the gated ones, there in a cmp dword [rip],imm8 as well.
//             A jump that is itself one of the len bytes (at their end) is made again.
uint8_t*
BuildRateTick (emitter_s& e, uint8_t* site, size_t len, size_t gated, size_t rip, ptrdiff_t jump)
{
  uint8_t* other = nullptr;

  if (gated == 0)
      gated = len;

  if (jump != 0)
  {
    uint8_t* j = site + jump;

    if      (j [0] == 0x0F && (j [1] & 0xF0) == 0x80) other = DecodeRipTarget (j, 2, 6);
    else if (                 (j [0] & 0xF0) == 0x70) other = j + 2 + static_cast <int8_t> (j [1]);
    else
      return nullptr;
  }

  uint8_t* stub = e.p;
  uint8_t* skip = nullptr;

  e.cmp_byte0 (&rate->ui_tick);

  if (other != nullptr)
    e.jcc (cc_e, other);
  else
    skip = e.jcc8 (cc_e);

  if (jump > 0 && static_cast <size_t> (jump) < len)
  {
    CopyCode (e, site, jump);
    e.jcc    ((site [jump] == 0x0F ? site [jump + 1] : site [jump]) & 0x0F, other);
    e.jmp    (site + len);

    return stub;
  }

  if (rip != 0 && rip < gated)
  {
    CopyCode (e, site, rip);
    e.rip    (DecodeRipTarget (site, rip, rip + 4));
    CopyCode (e, site + rip + 4, gated - rip - 4);
  }

  else
    CopyCode (e, site, gated);

  if (skip != nullptr)
    e.bind8 (skip);

  if (rip > gated)
  {
    const int imm = site [rip - 2] == 0x83 ? 1 : 0;

    CopyCode (e, site + gated, rip - gated);
    e.rip    (DecodeRipTarget (site, rip, rip + 4 + imm), imm);
    CopyCode (e, site + rip + 4, len - rip - 4);
  }

  else
    CopyCode (e, site + gated, len - gated);

  e.jmp (site + len);

  return stub;
}

// dec eax | mov [rN+disp32],eax (8 bytes, eax > 0) | <the rest of len bytes>, in an enemy's update.  One
//   that is far away only runs every few frames (entity_rate.cpp), and at 120 FPS each of its runs could
//     be on a frame that starts no 60 FPS frame, so that the count never ended.  Its runs count all the
//       60 FPS frames that they make up for (2 at 30 a second), down to 0.
uint8_t*
BuildRateTickFar (emitter_s& e, uint8_t* site, size_t len)
{
  if (memcmp (site, "\xFF\xC8\x89", 3) != 0 || (site [3] & 0xF8) != 0x80 || len < 8 || (site [3] & 7) == 1 || (site [3] & 7) == 4)
    return nullptr;

  uint8_t* stub = e.p;

  e.bytes  ({ 0x51 });                                            // push rcx
  e.call   (rate_step_fn);                                        // (and the thread has its slots)
  RateOp   (e, { 0x8B }, 1, &rate_extra);                         // mov  ecx,[extra]
  e.bytes  ({ 0x85, 0xC9 });                                      // test ecx,ecx
  auto here = e.jcc8 (cc_e);
  RateOp   (e, { 0xF3, 0x0F, 0x2D }, 1, &rate->step);             // cvtss2si ecx,[step]
  e.bytes  ({ 0x29, 0xC8 });                                      // sub  eax,ecx
  auto more = e.jcc8 (cc_ns);
  e.bytes  ({ 0x31, 0xC0 });                                      // xor  eax,eax
  e.bind8  (more);
  CopyCode (e, site + 2, 6);                                      // mov  [rN+disp32],eax
  e.bytes  ({ 0x59 });                                            // pop  rcx
  CopyCode (e, site + 8, len - 8);
  e.jmp    (site + len);

  e.bind8  (here);
  e.bytes  ({ 0x59 });                                            // pop  rcx
  e.cmp_byte0 (&rate->ui_tick);
  auto skip = e.jcc8 (cc_e);
  CopyCode (e, site, 8);
  e.bind8  (skip);
  CopyCode (e, site + 8, len - 8);
  e.jmp    (site + len);

  return stub;
}

// sub dword [reg+disp],1 | <the rest of len bytes, or a short jns>, a wait that is over once it goes
//   below 0, after which the game looks for a button press: on frames that start no 60 FPS frame it
//     only compares (cmp sets the same flags), so that those presses are not lost.
uint8_t*
BuildRateTickSub (emitter_s& e, uint8_t* site, size_t len)
{
  const uint8_t mod = site [1] >> 6;
  const size_t  sub = mod == 1 ? 4 : 7;

  if (site [0] != 0x83 || ((site [1] >> 3) & 7) != 5 || (mod != 1 && mod != 2) || (site [1] & 7) == 4 || site [sub - 1] != 1)
    return nullptr;

  const bool jns  = len == sub + 2 && site [sub] == 0x79;
  uint8_t*   stub = e.p;

  auto rest = [&](void)
  {
    if (jns) e.jcc    (cc_ns, site + len + static_cast <int8_t> (site [sub + 1]));
    else     CopyCode (e, site + sub, len - sub);

    e.jmp (site + len);
  };

  e.cmp_byte0 (&rate->ui_tick);
  auto other = e.jcc8 (cc_e);
  CopyCode (e, site, sub);
  rest ();

  e.bind8  (other);
  e.bytes  ({ 0x83, static_cast <uint8_t> (site [1] | 0x10) });   // cmp dword [reg+disp],1
  CopyCode (e, site + 2, sub - 2);
  rest ();

  return stub;
}

// lea rA,[rB+1] or [rB-1] (3 bytes) | <the rest of len bytes>: rA = rB on those frames
uint8_t*
BuildRateTickLea (emitter_s& e, uint8_t* site, size_t len)
{
  if (site [0] != 0x8D || (site [1] >> 6) != 1 || (site [1] & 7) == 4 || (site [2] != 0x01 && site [2] != 0xFF))
    return nullptr;

  uint8_t* stub = e.p;

  e.bytes  ({ 0x8B, static_cast <uint8_t> (site [1] | 0xC0) });   // mov rA,rB
  e.cmp_byte0 (&rate->ui_tick);
  auto other = e.jcc8 (cc_e);
  CopyCode (e, site, 3);
  e.bind8  (other);
  CopyCode (e, site + 3, len - 3);
  e.jmp    (site + len);

  return stub;
}

// cvttss2si eax,xmm0 | <the rest of len bytes>, the frame's time in whole milliseconds: 16 at 60 FPS,
//   but 6 of 6.9 at 144 and none above 1000.  Now 16 on frames that start a 60 FPS frame, else 0.
uint8_t*
BuildRateTickMs (emitter_s& e, uint8_t* site, size_t len)
{
  if (memcmp (site, "\xF3\x0F\x2C\xC0", 4) != 0)
    return nullptr;

  uint8_t* stub = e.p;

  CopyCode (e, site, 4);
  e.cmp_byte0 (&rate->enabled);
  auto off  = e.jcc8 (cc_e);
  e.cmp_byte0 (&rate->ui_tick);
  auto tick = e.jcc8 (cc_ne);
  e.bytes ({ 0x31, 0xC0 });                                       // xor eax,eax
  auto none = e.jcc8 (cc_e);                                      // (always)
  e.bind8 (tick);
  e.bytes ({ 0x83, 0xF8, 0x10 });                                 // cmp eax,16
  auto more = e.jcc8 (cc_ge);
  e.bytes ({ 0xB8, 0x10, 0x00, 0x00, 0x00 });                     // mov eax,16
  e.bind8 (more);
  e.bind8 (none);
  e.bind8 (off);
  CopyCode (e, site + 4, len - 4);
  e.jmp   (site + len);

  return stub;
}

// comiss xmmN,[rip+c] (7 bytes, N 0-7, not used after): the squared distance that something moved in
//   this frame, against that of a 60 FPS frame
uint8_t*
BuildRateMovedSq (emitter_s& e, uint8_t* site)
{
  if (site [0] != 0x0F || site [1] != 0x2F || (site [2] & 0xC7) != 0x05)
    return nullptr;

  const int n    = (site [2] >> 3) & 7;
  uint8_t*  stub = e.p;

  e.call  (rate_step_fn);
  SseRip  (e, sse_divss, n, &rate->step);
  SseRip  (e, sse_divss, n, &rate->step);
  CopyCode (e, site, 3);
  e.rip   (DecodeRipTarget (site, 3, 7));
  e.jmp   (site + 7);

  return stub;
}

// call [a vector's length] (5 bytes, returns it in xmm0): how far something moved in this frame, brought
//   to a 60 FPS frame
uint8_t*
BuildRateMoved (emitter_s& e, uint8_t* site)
{
  if (site [0] != 0xE8)
    return nullptr;

  uint8_t* stub = e.p;

  e.call  (DecodeRipTarget (site, 1, 5));
  e.call  (rate_step_fn);
  SseRip  (e, sse_divss, 0, &rate->step);
  e.jmp   (site + 5);

  return stub;
}

// movss xmm0,[rip+v] (8 bytes) | ... | movss [rip+v],xmm0, 47 bytes on: how fast the camera turns, for the
//   sound engine ("CameraAngle_S").  xmm6 = degrees in this frame, and v goes half of the way up to it or
//     1/16 of the way down each frame.  Now degrees in a 60 FPS frame, and those shares by the UI's step
//       (the camera turns in real time), as 1 - 2^-s and 1 - (15/16)^s to 3 digits.  xmm1-5 are free.
uint8_t*
BuildRateTurnSound (emitter_s& e, uint8_t* site)
{
  if (memcmp (site, "\xF3\x0F\x10\x05", 4) != 0 || memcmp (site + 47, "\xF3\x0F\x11\x05", 4) != 0)
    return nullptr;

  const uint8_t* v = DecodeRipTarget (site, 4, 8);

  auto* k = reinterpret_cast <float *> (e.p);
  k [0] = 0.693147f; k [1] = 0.240227f; k [2] = 0.04708f;         // 1 - 2^-s     = s (k0 - s (k1 - s k2))
  k [3] = 0.064539f; k [4] = 0.002039f; k [5] = 0.0f;             // 1 - (15/16)^s = s (k3 - s k4)
  k [6] = 0.0f;      k [7] = 0.0f;
  e.p += 32;

  uint8_t* stub = e.p;

  EmitRateUiStep (e, 1);                                          // xmm1 = s
  RateOp   (e, { 0x0F, 0x2F }, 1, &rate->step_whole);             // comiss xmm1,[step_whole]
  auto whole = e.jcc8 (cc_ae);
  e.bytes ({ 0x0F, 0x28, 0xD6 });                                 // movaps xmm2,xmm6
  e.bytes ({ 0xF3, 0x0F, 0x5E, 0xD1 });                           // divss  xmm2,xmm1
  SseRip  (e, sse_movss, 0, v);
  e.bytes ({ 0x0F, 0x2F, 0xC2 });                                 // comiss xmm0,xmm2
  auto down = e.jcc8 (cc_ae);
  SseRip  (e, sse_movss, 4, &k [1]);
  SseRip  (e, sse_movss, 3, &k [2]);
  e.bytes ({ 0xF3, 0x0F, 0x59, 0xD9 });                           // mulss  xmm3,xmm1
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xE3 });                           // subss  xmm4,xmm3
  SseRip  (e, sse_movss, 3, &k [0]);
  e.bytes ({ 0xEB, 0x00 });                                       // jmp    both
  auto both = e.p - 1;
  e.bind8 (down);
  SseRip  (e, sse_movss, 4, &k [4]);
  SseRip  (e, sse_movss, 3, &k [3]);
  e.bind8 (both);
  e.bytes ({ 0xF3, 0x0F, 0x59, 0xE1 });                           // mulss  xmm4,xmm1
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xDC });                           // subss  xmm3,xmm4
  e.bytes ({ 0xF3, 0x0F, 0x59, 0xD9 });                           // mulss  xmm3,xmm1: the share
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xD0 });                           // subss  xmm2,xmm0
  e.bytes ({ 0xF3, 0x0F, 0x59, 0xD3 });                           // mulss  xmm2,xmm3
  e.bytes ({ 0xF3, 0x0F, 0x58, 0xC2 });                           // addss  xmm0,xmm2
  e.jmp   (site + 47);
  e.bind8 (whole);
  SseRip  (e, sse_movss, 0, v);                                   // original
  e.jmp   (site + 8);

  return stub;
}

// Map mode's mouse: how far it moved in this frame becomes how far it moves in 1/60 s.  <len bytes of
//   the original>, where xmm0-2 and the flags are free, then for x and y
//     speed += (moved / step - speed) x min (step, 1)
//   The game squares the number (and ignores small ones), so the plain quotient would do for a mouse
//     that reports often, but not for one with a report in every second or third frame.  At 60 FPS
//       and below it is the quotient.
uint8_t*
BuildRateMouseSpeed (emitter_s& e, uint8_t* site, size_t len, const uint8_t* const (&moved) [2], float*& speed)
{
  speed     = reinterpret_cast <float *> (e.p);
  speed [0] = speed [1] = 0.0f;
  e.p      += 16;

  uint8_t* stub = e.p;

  CopyCode (e, site, len);
  EmitRateUiStep (e, 1);
  e.bytes  ({ 0x0F, 0x28, 0xD1 });                                // movaps xmm2,xmm1
  SseRip   (e, sse_minss, 2, &rate->one);

  for (int i = 0; i < 2; ++i)
  {
    SseRip  (e, sse_movss, 0, moved [i]);
    e.bytes ({ 0xF3, 0x0F, 0x5E, 0xC1 });                         // divss  xmm0,xmm1
    SseRip  (e, sse_subss, 0, &speed [i]);
    e.bytes ({ 0xF3, 0x0F, 0x59, 0xC2 });                         // mulss  xmm0,xmm2
    SseRip  (e, sse_addss, 0, &speed [i]);
    SseRip  (e, sse_store, 0, &speed [i]);
  }

  e.jmp    (site + len);

  return stub;
}

// Map mode's zoom:  mulss xmmN,[rip+20]  (8 bytes, N 0 or 1, xmm2 and the flags free), an amount per frame
//   while a button is held (xmm7 = 1): x the UI's step.  A notch of the mouse wheel (xmm7 = 8) is there
//     for one frame, however long that is, and stays as it is.
uint8_t*
BuildRateMapZoom (emitter_s& e, uint8_t* site)
{
  const int n    = (site [3] >> 3) & 7;
  uint8_t*  stub = e.p;

  SseRip  (e, sse_mulss, n, DecodeRipTarget (site, 4, 8));
  e.bytes ({ 0x0F, 0x2E, 0x3D }); e.rip (&rate->one);             // ucomiss xmm7,[one]
  auto wheel = e.jcc8 (cc_ne);
  EmitRateUiStep (e, 2);
  e.bytes ({ 0xF3, 0x0F, 0x59, static_cast <uint8_t> (0xC2 | (n << 3)) }); // mulss xmmN,xmm2
  e.bind8 (wheel);
  e.jmp   (site + 8);

  return stub;
}

// Map mode's reset is over once it moves the map by less than 10 in a frame:  comiss xmm0,[rip+10]
//   (7 bytes, xmm1 free), with 10 x the UI's step
uint8_t*
BuildRateMapEnd (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  EmitRateUiStep (e, 1);
  SseRip  (e, sse_mulss, 1, DecodeRipTarget (site, 3, 7));
  e.bytes ({ 0x0F, 0x2F, 0xC1 });                                 // comiss xmm0,xmm1
  e.jmp   (site + 7);

  return stub;
}

// UI animations: cmp ebp,5 | jne <blend two keys>, or blend two angles, the short way round.  5 is the
//   rotation in the picture's plane; 3 and 4, around the other two axes, are angles too.  (5 bytes, eax
//     is free.)
uint8_t*
BuildRateUIRotation (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  e.bytes ({ 0x8D, 0x45, 0xFD });                                 // lea eax,[rbp-3]
  e.bytes ({ 0x83, 0xF8, 0x02 });                                 // cmp eax,2
  e.jcc   (cc_a, site + 5 + site [4]);
  e.jmp   (site + 5);

  return stub;
}

// movss xmm2,[rip+speed] (8 bytes, flags not used after): 10 x the player's frame time (rbx, +1470), which
//   the game works out once, on the first frame that needs it, and keeps until it exits (a static
//     variable, the only one of 996 in the game that starts from a frame's time).  Now of this frame.
uint8_t*
BuildRateKeptTime (emitter_s& e, uint8_t* site)
{
  if (memcmp (site, "\xF3\x0F\x10\x15", 4) != 0)
    return nullptr;

  auto* ten = reinterpret_cast <float *> (e.p);
  *ten = 10.0f;
  e.p += 16;

  uint8_t* stub = e.p;

  e.cmp_byte0 (&rate->enabled);
  auto off = e.jcc8 (cc_e);
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x93, 0x70, 0x14, 0x00, 0x00 });   // movss xmm2,[rbx+1470h]
  SseRip  (e, sse_mulss, 2, ten);
  e.jmp   (site + 8);
  e.bind8 (off);
  SseRip  (e, sse_movss, 2, DecodeRipTarget (site, 4, 8));
  e.jmp   (site + 8);

  return stub;
}

// mulss xmm0,[reg+disp32] (8 bytes): a share times this frame's step, where the game keeps the product
//   as the share of the next frame, so it shrinks again every frame, and where the code that takes
//     the share corrects it for the frame rate already.  Now the share itself.
uint8_t*
BuildRateUnscaled (emitter_s& e, uint8_t* site)
{
  // F3 0F 59 /r with a register (not rsp) and a disp32, into xmm0
  if (memcmp (site, "\xF3\x0F\x59", 3) != 0 || (site [3] & 0xF8) != 0x80 || (site [3] & 0x07) == 4)
    return nullptr;

  uint8_t* stub = e.p;

  e.cmp_byte0 (&rate->enabled);
  auto off = e.jcc8 (cc_e);
  for (int i = 0; i < 8; i++)
    e.bytes ({ i == 2 ? static_cast <uint8_t> (0x10) : site [i] }); // movss xmm0,[reg+disp32]
  e.jmp   (site + 8);
  e.bind8 (off);
  for (int i = 0; i < 8; i++)
    e.bytes ({ site [i] });
  e.jmp   (site + 8);

  return stub;
}

// addsd / subsd xmm0,[rip+c] | cvtpd2ps xmm1,xmm0 (8 bytes, xmm1 is free): an amount added or taken
//   away in double precision
uint8_t*
BuildRateStepDouble (emitter_s& e, uint8_t* site)
{
  if (memcmp (site, "\xF2\x0F", 2) != 0 || (site [2] != sse_addss && site [2] != sse_subss) || site [3] != 0x05 ||
      memcmp (site + 8, "\x66\x0F\x5A\xC8", 4) != 0)
    return nullptr;

  uint8_t* stub = e.p;

  e.call  (rate_step_fn);
  SseRip  (e, 0x5A, 1, &rate->step);                              // cvtss2sd xmm1,[step]
  SseRip  (e, sse_mulss, 1, DecodeRipTarget (site, 4, 8), 0xF2);  // mulsd xmm1,[c]
  e.bytes ({ 0xF2, 0x0F, site [2], 0xC1 });                       // addsd / subsd xmm0,xmm1
  e.jmp   (site + 8);

  return stub;
}

// The share of the height that a stair or a kerb lifted 2B by, which her body makes up for in a frame:
//   mulss xmm0,[1.25] | movss xmm7,[1.0] | movaps xmm6,xmm7 | maxss xmm0,[0.1] | minss xmm0,[0.5] |
//     subss xmm6,xmm0  (39 bytes at 'site', xmm0: how far she moved in this frame; the je that follows
//       still needs the flags from before).  The distance of a 60 FPS frame, and the share of this one.
uint8_t*
BuildRateStairs (emitter_s& e, uint8_t* chase, uint8_t* site)
{
  if (memcmp (site + 16, "\x0F\x28\xF7\xF3\x0F\x5F\x05", 7) != 0 || memcmp (site + 35, "\xF3\x0F\x5C\xF0", 4) != 0)
    return nullptr;

  uint8_t* stub = e.p;

  SseRip  (e, sse_mulss, 0, DecodeRipTarget (site,      4, 8));
  e.call  (rate_step_fn);
  SseRip  (e, sse_divss, 0, &rate->step);
  SseRip  (e, sse_movss, 7, DecodeRipTarget (site +  8, 4, 8));
  CopyCode (e, site + 16, 3);
  SseRip  (e, sse_maxss, 0, DecodeRipTarget (site + 19, 4, 8));
  SseRip  (e, sse_minss, 0, DecodeRipTarget (site + 27, 4, 8));
  e.call  (chase);
  CopyCode (e, site + 35, 4);
  e.jmp   (site + 39);

  return stub;
}

// subss xmmN,xmmK | <the rest of len bytes>  (K 2-7, N holds 1.0): xmmK is what is kept of an old
//   value each frame, and 1 - xmmK the share of the new one.  xmmK = xmmK ^ step, then the original.
uint8_t*
BuildRateRegKeep (emitter_s& e, uint8_t* chase, uint8_t* site, size_t len)
{
  const uint8_t k = site [3] & 7;

  if (site [0] != 0xF3 || site [1] != 0x0F || site [2] != sse_subss || (site [3] & 0xC0) != 0xC0 || k < 2)
    return nullptr;

  uint8_t* stub = e.p;

  e.bytes  ({ 0x48, 0x8D, 0x64, 0x24, 0xE0 });                    // lea rsp,[rsp-20h]
  e.bytes  ({ 0x0F, 0x11, 0x04, 0x24 });                          // movups [rsp],xmm0
  e.bytes  ({ 0x0F, 0x11, 0x4C, 0x24, 0x10 });                    // movups [rsp+10h],xmm1
  e.bytes  ({ 0x0F, 0x28, static_cast <uint8_t> (0xC0 | k) });    // movaps xmm0,xmmK
  EmitRateKind (e, chase, rate_keep, 1);
  e.bytes  ({ 0xF3, 0x0F, 0x10, static_cast <uint8_t> (0xC0 | (k << 3)) }); // movss xmmK,xmm0
  e.bytes  ({ 0x0F, 0x10, 0x04, 0x24 });                          // movups xmm0,[rsp]
  e.bytes  ({ 0x0F, 0x10, 0x4C, 0x24, 0x10 });                    // movups xmm1,[rsp+10h]
  e.bytes  ({ 0x48, 0x8D, 0x64, 0x24, 0x20 });                    // lea rsp,[rsp+20h]
  CopyCode (e, site, len);
  e.jmp    (site + len);

  return stub;
}

// movss [reg+disp],xmm1 ('len' bytes at 'site') | comiss xmm1,<0> | jae | (timer = 0): a countdown, set to
//   0 in the frame it goes below.  Now that happens a frame later (the game tests for it before it
//     counts down), or not at all, so that BuildRateReloadCarry finds what it ran over.  One that was
//       at 0 already, with nothing to repeat, stays there: it has run over nothing.
//   Also with the comiss before the store, which leaves the flags alone, and with ja for jae.
uint8_t*
BuildRatePastZero (emitter_s& e, uint8_t* site, size_t len)
{
  uint8_t* jump = site + len;

  if (jump [0] == 0x0F && jump [1] == 0x2F)
    jump += 3;

  if (jump [0] != 0x73 && jump [0] != 0x77)
    return nullptr;

  const bool     rex   = site [1] == 0x41;                        // reg is r8-r15
  const uint8_t* store = site + (rex ? 4 : 3);                    // the store's ModRM, then disp

  if ((*store & 7) == 4)
    return nullptr;

  uint8_t* stub = e.p;

  e.bytes  ({ 0x9C });                                            // pushfq
  if (rex) e.bytes ({ 0x41 });
  e.bytes  ({ 0x83, static_cast <uint8_t> ((*store & 0xC7) | 0x38) }); // cmp dword [reg+disp],0
  for (const uint8_t* p = store + 1; p != site + len; ++p)
    e.bytes ({ *p });
  e.bytes  ({ 0x00 });
  auto idle = e.jcc8 (cc_e);
  e.bytes  ({ 0x9D });                                            // popfq
  CopyCode (e, site, len);
  e.jmp    (jump + 2 + static_cast <int8_t> (jump [1]));
  e.bind8  (idle);
  e.bytes  ({ 0x9D });                                            // popfq
  e.jmp    (jump + 2);                                            // (timer = 0)

  return stub;
}

// <first bytes of the original> | edx = round (edx / step) | <rest>: a duration given in
//   60 FPS frames, converted to frames at the current rate where it is set.  Uses xmm0.
uint8_t*
BuildRateFramesEdx (emitter_s& e, uint8_t* site, size_t first, size_t total)
{
  uint8_t* stub = e.p;

  CopyCode (e, site, first);
  e.call   (rate_step_fn);
  e.bytes  ({ 0xF3, 0x0F, 0x2A, 0xC2 });                          // cvtsi2ss xmm0,edx
  SseRip   (e, sse_divss, 0, &rate->step);
  e.bytes  ({ 0xF3, 0x0F, 0x2D, 0xD0 });                          // cvtss2si edx,xmm0
  CopyCode (e, site + first, total - first);
  e.jmp    (site + total);

  return stub;
}

// <first bytes of the original> | reg = max (1, round (reg / step)) if reg > 0 | <rest>: a
//   duration in 60 FPS frames, converted where it is stored.  reg is 0-15 (eax .. r15d).
//     Keeps xmm0 and the flags.
uint8_t*
BuildRateFramesReg (emitter_s& e, uint8_t* site, size_t first, size_t total, int reg)
{
  uint8_t*      stub = e.p;
  const uint8_t r    = static_cast <uint8_t> (reg & 7);

  CopyCode (e, site, first);
  e.bytes  ({ 0x9C });                                            // pushfq
  e.bytes  ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                    // lea rsp,[rsp-10h]
  e.bytes  ({ 0x0F, 0x11, 0x04, 0x24 });                          // movups [rsp],xmm0
  e.call   (rate_step_fn);
  if (reg >= 8) e.bytes ({ 0x45 });
  e.bytes  ({ 0x85, static_cast <uint8_t> (0xC0 | (r << 3) | r) }); // test reg,reg
  auto none = e.jcc8 (cc_le);
  e.bytes  ({ 0xF3 }); if (reg >= 8) e.bytes ({ 0x41 });
  e.bytes  ({ 0x0F, 0x2A, static_cast <uint8_t> (0xC0 | r) });  // cvtsi2ss xmm0,reg
  SseRip   (e, sse_divss, 0, &rate->step);
  SseRip   (e, sse_maxss, 0, &rate->one);
  e.bytes  ({ 0xF3 }); if (reg >= 8) e.bytes ({ 0x44 });
  e.bytes  ({ 0x0F, 0x2D, static_cast <uint8_t> (0xC0 | (r << 3)) }); // cvtss2si reg,xmm0
  e.bind8  (none);
  e.bytes  ({ 0x0F, 0x10, 0x04, 0x24 });                          // movups xmm0,[rsp]
  e.bytes  ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                    // lea rsp,[rsp+10h]
  e.bytes  ({ 0x9D });                                            // popfq
  CopyCode (e, site + first, total - first);
  e.jmp    (site + total);

  return stub;
}

// Hit-stops and the slow motion's counts: they go down as each frame begins, and a hit-stop holds the
//   frame it is set in, but not the one that ends it.  So what a frame takes off is the time of the frame
//     before, which has been held: with frames of 17 and 2 ms in turns, this frame's own made a hit-stop
//       of 7 frames last 5.8 to 6.8.  And no count ends early, only up to a frame late.
struct stop_time_s
{
  float   step;   // The last frame's real time (1.0 at 60 FPS, slow motion left out; 1.0 while off), 1.0 at the most
  int32_t q16;    // ... x 65536, without the limit
  float   ended;  // A count that has this much left is over (rounding, a limiter's jitter)
  int32_t unused;
} *stop_time = nullptr;

constexpr float stop_time_ended = 0.05f;

// The frame timer has measured a new frame; 'last': what it had for the one before
void
RateStopStep (float last)
{
  if (stop_time == nullptr)
    return;

  const float step = rate->enabled ? std::clamp (last, rate->step_min, rate->step_max) : 1.0f;

  stop_time->step = std::min (step, 1.0f);
  stop_time->q16  = static_cast <int32_t> (lrintf (step * 65536.0f));
}

// ecx = the whole 60 FPS frames that are over now, for a count of them.  eax = the time since the last
//   one was over (x 65536), before and after; it can be a little below 0.  Changes the flags.
void
EmitRateWholeFrames (emitter_s& e)
{
  e.bytes ({ 0x03, 0x05 }); e.rip (&stop_time->q16);              // add  eax,[q16]
  e.bytes ({ 0x8D, 0x88 });                                       // lea  ecx,[rax+0.05]
  e.i32   (static_cast <int32_t> (stop_time_ended * 65536.0f));
  e.bytes ({ 0xC1, 0xF9, 0x10 });                                 // sar  ecx,16
  auto some = e.jcc8 (cc_ns);
  e.bytes ({ 0x31, 0xC9 });                                       // xor  ecx,ecx
  e.bind8 (some);
  e.bytes ({ 0x51 });                                             // push rcx
  e.bytes ({ 0xC1, 0xE1, 0x10 });                                 // shl  ecx,16
  e.bytes ({ 0x29, 0xC8 });                                       // sub  eax,ecx
  e.bytes ({ 0x59 });                                             // pop  rcx
}

// The countdown of an actor's time node (rdx, r10d = 0), 28 bytes at 'site':
//     eax = [rdx+28h] (delay) | > 0: dec, speed [rdx+14h] = 1.0, store, jmp | dec [rdx+24h] (length) |
//       cmp [rdx+24h],r10d
//   Both go down by the whole 60 FPS frames that are over.  The rest is kept in [rdx+20h] above its
//     lowest bit: the game sets it to 1 with each new hit-stop, to 0 at its end, and only tests it for 0.
//       What the delay's last frame had too much is not taken off the length, which would be short.
uint8_t*
BuildRateStopNode (emitter_s& e, uint8_t* site)
{
  if (memcmp (site, "\x8B\x42\x28\x85\xC0\x7E", 6) != 0 || memcmp (site + 21, "\xFF\x4A\x24\x44\x39\x52\x24", 7) != 0)
    return nullptr;

  uint8_t* stub = e.p;

  e.bytes ({ 0x51 });                                             // push rcx
  e.bytes ({ 0x8B, 0x42, 0x20 });                                 // mov  eax,[rdx+20h]
  e.bytes ({ 0xD1, 0xF8 });                                       // sar  eax,1
  EmitRateWholeFrames (e);
  e.bytes ({ 0x8D, 0x44, 0x00, 0x01 });                           // lea  eax,[rax+rax+1]
  e.bytes ({ 0x89, 0x42, 0x20 });                                 // mov  [rdx+20h],eax
  e.bytes ({ 0x8B, 0x42, 0x28 });                                 // mov  eax,[rdx+28h]
  e.bytes ({ 0x85, 0xC0 });                                       // test eax,eax
  auto stopped = e.jcc8 (cc_le);
  e.bytes ({ 0x29, 0xC8 });                                       // sub  eax,ecx
  auto more = e.jcc8 (cc_g);
  e.bytes ({ 0x31, 0xC0 });                                       // xor  eax,eax
  e.bytes ({ 0xC7, 0x42, 0x20, 0x01, 0x00, 0x00, 0x00 });         // mov  dword [rdx+20h],1
  e.bind8 (more);
  e.bytes ({ 0x59 });                                             // pop  rcx
  CopyCode (e, site + 9, 10);                                     // mov  dword [rdx+14h],1.0 | mov [rdx+28h],eax
  e.jmp   (site + 21 + static_cast <int8_t> (site [20]));
  e.bind8 (stopped);
  e.bytes ({ 0x29, 0x4A, 0x24 });                                 // sub  [rdx+24h],ecx
  e.bytes ({ 0x59 });                                             // pop  rcx
  CopyCode (e, site + 24, 4);                                     // cmp  [rdx+24h],r10d
  e.jmp   (site + 28);

  return stub;
}

// dec eax | mov [rdi+disp8],eax  (5 bytes at 'site', eax > 0): a count of frames of the slow motion
//   manager, of which there is one.  It goes down by the whole 60 FPS frames that are over.  What is left
//     of a frame is kept here with the count it belongs to: another count has been set since, and starts
//       a new one.  Keeps the registers, not the flags.
uint8_t*
BuildRateStopCount (emitter_s& e, uint8_t* site)
{
  if (memcmp (site, "\xFF\xC8\x89\x47", 4) != 0)
    return nullptr;

  auto* kept = reinterpret_cast <int32_t *> (e.p);                // The count, and its rest
  kept [0] = kept [1] = 0;
  e.p += 16;

  uint8_t* stub = e.p;

  e.bytes ({ 0x51, 0x52 });                                       // push rcx | push rdx
  e.bytes ({ 0x89, 0xC2 });                                       // mov  edx,eax
  e.bytes ({ 0x8B, 0x05 }); e.rip (&kept [1]);                    // mov  eax,[rest]
  e.bytes ({ 0x3B, 0x15 }); e.rip (&kept [0]);                    // cmp  edx,[count]
  auto same = e.jcc8 (cc_e);
  e.bytes ({ 0x31, 0xC0 });                                       // xor  eax,eax
  e.bind8 (same);
  EmitRateWholeFrames (e);
  e.bytes ({ 0x89, 0x05 }); e.rip (&kept [1]);                    // mov  [rest],eax
  e.bytes ({ 0x89, 0xD0 });                                       // mov  eax,edx
  e.bytes ({ 0x29, 0xC8 });                                       // sub  eax,ecx
  auto more = e.jcc8 (cc_ns);
  e.bytes ({ 0x31, 0xC0 });                                       // xor  eax,eax
  e.bind8 (more);
  e.bytes ({ 0x89, 0x05 }); e.rip (&kept [0]);                    // mov  [count],eax
  e.bytes ({ 0x5A, 0x59 });                                       // pop  rdx | pop rcx
  CopyCode (e, site + 2, 3);                                      // mov  [rdi+disp8],eax
  e.jmp   (site + 5);

  return stub;
}

// dec eax | mov [rdi+disp32],eax  (8 bytes at 'site', eax > 0): a hit-stop that waits in an enemy or the
//   player, its delay or its length.  An enemy's own length ends its hit-stop (exe+6FAD95), not the time
//     node's.  After a hit nothing hurts it for 7 frames ([+5F28]), which only pass once it moves again:
//       at 60 FPS that is over 12 frames after the hit, and 2B's light attack hits it again in the 13th,
//         with the blade about to leave it.  So this one must not end late, as the others may: from 2/3
//           of a frame on, the second hit is lost.  It ends up to a frame early.
//   The game sets both before the enemy's update in the frame of the hit, which takes 1 off right away.
//     So does this, and then each frame's own time.  From then on the count is x 65536, with bit 30 set
//       to tell it from a new one: the game only tests it for 0 by then.
uint8_t*
BuildRateStopQueue (emitter_s& e, uint8_t* site)
{
  if (memcmp (site, "\xFF\xC8\x89\x87", 4) != 0)
    return nullptr;

  uint8_t* stub = e.p;

  e.bytes ({ 0x0F, 0xBA, 0xF0, 0x1E });                           // btr  eax,30
  auto running = e.jcc8 (cc_b);
  e.bytes ({ 0xFF, 0xC8 });                                       // dec  eax
  e.bytes ({ 0xC1, 0xE0, 0x10 });                                 // shl  eax,16
  e.bytes ({ 0xEB, 0x00 });                                       // jmp  first
  uint8_t* first = e.p - 1;
  e.bind8 (running);
  e.call  (rate_step_fn);
  RateOp  (e, { 0x2B }, 0, &rate->step_q16);                      // sub  eax,[step_q16]
  e.bind8 (first);
  e.bytes ({ 0x3D });                                             // cmp  eax,0.95: the last frame that fits is over
  e.i32   (static_cast <int32_t> ((1.0f - stop_time_ended) * 65536.0f));
  auto over = e.jcc8 (cc_l);
  e.bytes ({ 0x0F, 0xBA, 0xE8, 0x1E });                           // bts  eax,30
  e.bytes ({ 0xEB, 0x00 });                                       // jmp  store
  uint8_t* store = e.p - 1;
  e.bind8 (over);
  e.bytes ({ 0x31, 0xC0 });                                       // xor  eax,eax
  e.bind8 (store);
  CopyCode (e, site + 2, 6);                                      // mov  [rdi+disp32],eax
  e.jmp   (site + 8);

  return stub;
}

// subss xmm0,<1.0> ('sub' bytes at 'site') | comiss xmm0,<0>  (3 bytes): the same for a count that is a
//   float.  By no more than 1.0 a frame, as in the game: after a perfect dodge a count of 5 has to end
//     before one of 8 does (see rate_slowmo), and one long frame must not end both.
uint8_t*
BuildRateStopFloat (emitter_s& e, uint8_t* site, size_t sub)
{
  if (memcmp (site, "\xF3\x0F\x5C", 3) != 0 || memcmp (site + sub, "\x0F\x2F", 2) != 0)
    return nullptr;

  uint8_t* stub = e.p;

  e.bytes ({ 0xF3, 0x0F, 0x5C, 0x05 }); e.rip (&stop_time->step); // subss  xmm0,[step]
  e.bytes ({ 0x0F, 0x2F, 0x05 });       e.rip (&stop_time->ended); // comiss xmm0,[ended]
  auto more = e.jcc8 (cc_a);
  e.bytes ({ 0x0F, 0x57, 0xC0 });                                 // xorps  xmm0,xmm0
  e.bind8 (more);
  CopyCode (e, site + sub, 3);                                    // comiss xmm0,<0>
  e.jmp   (site + sub + 3);

  return stub;
}

//////////////////////////////////////////////////////////////////////////////
// Script frame waits
//
//   The script library (core/corehap.dat) defines sleep(n = 1) and WaitFunc(n) as
//     n.times { Fiber.yield }: n frames, not n/60 s, while wait(n = 1) right next to them
//       counts n/60 s down by delta_time.  When the library's bytecode is read (mruby
//         read_irep), 'def sleep' and 'def WaitFunc' are given wait's body instead, and
//           the file's CRC is updated.  Scripts read before then (none: the library is
//             read at boot) and scripts with their own sleep are left alone.
//////////////////////////////////////////////////////////////////////////////
using ScriptReadIrep_pfn = void*    (*)(void* mrb, uint8_t* bin);
using ScriptCrc16_pfn    = uint16_t (*)(const uint8_t* src, size_t len);

ScriptReadIrep_pfn ScriptReadIrep_Original = nullptr;
ScriptCrc16_pfn    ScriptCrc16             = nullptr;

uint32_t ReadBE32 (const uint8_t* p) { return (uint32_t (p [0]) << 24) | (uint32_t (p [1]) << 16) | (uint32_t (p [2]) << 8) | p [3]; }
uint16_t ReadBE16 (const uint8_t* p) { return  static_cast <uint16_t> ((p [0] << 8) | p [1]); }

void WriteBE32 (uint8_t* p, uint32_t v) { p [0] = uint8_t (v >> 24); p [1] = uint8_t (v >> 16); p [2] = uint8_t (v >> 8); p [3] = uint8_t (v); }

// One irep record: header, code (aligned to 4 bytes), literal pool, symbols.  Child
//   records follow it, depth first.  Returns the end of this record, or nullptr.
struct script_irep_s {
  uint8_t*                       iseq = nullptr;
  uint32_t                       ilen = 0;
  uint16_t                       rlen = 0;
  std::vector <std::string_view> syms;
};

uint8_t*
ReadScriptIrep (uint8_t* p, const uint8_t* end, script_irep_s* irep)
{
  // size (u32), nlocals (u16), nregs (u16), rlen (u16), ilen (u32)
  if (p + 14 > end)
    return nullptr;

  const uint16_t rlen = ReadBE16 (p + 8);
  const uint32_t ilen = ReadBE32 (p + 10);
                    p += 14;
                    p += (-reinterpret_cast <intptr_t> (p)) & 3; // Code is aligned to 4 bytes

  uint8_t* iseq = p;

  if (ilen > size_t (end - p) / 4)
    return nullptr;

  p += size_t (ilen) * 4;

  if (p + 4 > end)
    return nullptr;

  // Literal pool: type (u8), length (u16), bytes
  const uint32_t plen = ReadBE32 (p); p += 4;

  for (uint32_t i = 0; i < plen; ++i)
  {
    if (p + 3 > end) return nullptr;
    p += 3 + ReadBE16 (p + 1);
  }

  if (p + 4 > end)
    return nullptr;

  // Symbols: length (u16, FFFF = none), bytes, NUL
  const uint32_t slen = ReadBE32 (p); p += 4;

  for (uint32_t i = 0; i < slen; ++i)
  {
    if (p + 2 > end) return nullptr;
    const uint16_t len = ReadBE16 (p); p += 2;
    if (len == 0xFFFF) { if (irep != nullptr) irep->syms.emplace_back (); continue; }
    if (p + len + 1 > end) return nullptr;
    if (irep != nullptr) irep->syms.emplace_back (reinterpret_cast <const char *> (p), len);
    p += len + 1;
  }

  if (irep != nullptr)
  {
    irep->iseq = iseq;
    irep->ilen = ilen;
    irep->rlen = rlen;
  }

  return p;
}

// Skips a record and all of its children; returns the end, or nullptr
uint8_t*
SkipScriptIrepTree (uint8_t* p, const uint8_t* end, int depth = 0)
{
  script_irep_s irep;

  if (depth > 64 || (p = ReadScriptIrep (p, end, &irep)) == nullptr)
    return nullptr;

  for (uint16_t i = 0; i < irep.rlen && p != nullptr; ++i)
    p = SkipScriptIrepTree (p, end, depth + 1);

  return p;
}

// wait (n = 1) in the library, 22 instructions:
//
//    0  ENTER  A=0 B=64 C=0         8  JMP    +8 -> 16           16  MOVE   R4 R3
//    1  JMP    +2 -> 3  (no arg)    9  GETCONST R4 :Fiber        17  LOADI  R5 0
//    2  JMP    +2 -> 4  (n given)  10  SEND   R4 .yield          18  GT     R4 > R5
//    3  LOADI  R1 1                11-15  t -= delta_time        19  JMPIF  R4 -10 -> 9
//    4-7  t = n / 60.0                                           20  LOADNIL / 21 RETURN
//
//   sleep is pointed at this body, but the library and the game's scripts use a bare
//     sleep only as a poll: 'sleep until window_prompt? == 2', wait_signal's 'sleep;
//       check?', and so on (all 400 scripts checked: 41 bare sleep calls, all polls;
//         sleep (n) only as sleep (10) twice and sleep (1) once; every wait (n) passes a
//           positive constant; bare wait and WaitFunc are never called).  Waiting 1/60 s
//             by time there polls only every few frames above 60 FPS, and a state that
//               lasts a single frame is missed: e.g. Ending E's continue prompt closed
//                 in the 2-15 ms between state 2 and the menu hangs the script forever.
//
//   So a call with no argument starts at t = 0 (pc 3: LOADI R1 0), and the loop yields
//     before its first test (pc 8: JMP +1, a do-while): a bare sleep is exactly one
//       frame, as in the unmodified game, and sleep (n) / wait (n) with n > 0 are
//         unchanged, since such a loop always ran its body at least once anyway.
bool
PatchScriptBareSleep (uint8_t* iseq, uint32_t ilen)
{
  constexpr uint32_t op_loadi = 0x03,
                     op_jmp   = 0x17,
                     op_jmpif = 0x18,
                     sbx_bias = 0x7FFF;

  auto make_asbx = [&](uint32_t op, uint32_t a, int sbx) -> uint32_t
  {
    return (a << 23) | ((static_cast <uint32_t> (sbx + static_cast <int> (sbx_bias)) & 0xFFFF) << 7) | op;
  };

  if (ilen != 22)
    return false;

  // After a death the game reads the library again from the same memory, where this is done already
  if (ReadBE32 (iseq + 3 * 4) == make_asbx (op_loadi, 1, 0) &&
      ReadBE32 (iseq + 8 * 4) == make_asbx (op_jmp,   0, 1))
    return true;

  if (ReadBE32 (iseq +  3 * 4)         != make_asbx (op_loadi, 1,   1) ||
      ReadBE32 (iseq +  8 * 4)         != make_asbx (op_jmp,   0,   8) ||
     (ReadBE32 (iseq + 19 * 4) & 0x7F) != op_jmpif)
    return false;

  WriteBE32 (iseq + 3 * 4, make_asbx (op_loadi, 1, 0));
  WriteBE32 (iseq + 8 * 4, make_asbx (op_jmp,   0, 1));

  return true;
}

// Returns the number of methods redirected to wait (0 if this is not the library)
int
PatchScriptFrameWaits (uint8_t* bin, bool* bare_sleep)
{
  constexpr uint8_t op_lambda = 0x40,
                    op_method = 0x46;

  *bare_sleep = false;

  if (memcmp (bin, "RITE0003", 8) != 0 || memcmp (bin + 0x16, "IREP", 4) != 0)
    return 0;

  const size_t size = ReadBE32 (bin + 0x0A);

  if (size < 0x40 || size > 16 * 1024 * 1024)
    return 0;

  const uint8_t* end = bin + size;
  script_irep_s  top;
  uint8_t*       kids = ReadScriptIrep (bin + 0x22, end, &top); // Top-level irep record

  if (kids == nullptr || top.ilen == 0)
    return 0;

  uint8_t*                              iseq = top.iseq;
  const uint32_t                        ilen = top.ilen;
  const std::vector <std::string_view>& syms = top.syms;

  // def <name> = LAMBDA rA irep Bz | METHOD rA' sym B
  uint8_t* lambda_sleep = nullptr,
         * lambda_func  = nullptr;
  int      wait_irep    = -1;

  for (uint32_t i = 1; i < ilen; ++i)
  {
    const uint32_t w    = ReadBE32 (iseq + i * 4),
                   prev = ReadBE32 (iseq + i * 4 - 4);

    if ((w & 0x7F) != op_method || (prev & 0x7F) != op_lambda)
      continue;

    const uint32_t sym = (w >> 14) & 0x1FF;

    if (sym >= syms.size ())
      continue;

    if      (syms [sym] == "sleep")    lambda_sleep = iseq + i * 4 - 4;
    else if (syms [sym] == "WaitFunc") lambda_func  = iseq + i * 4 - 4;
    else if (syms [sym] == "wait")     wait_irep    = static_cast <int> ((prev >> 9) & 0x3FFF);
  }

  if (wait_irep < 0 || wait_irep >= top.rlen || (lambda_sleep == nullptr && lambda_func == nullptr))
    return 0;

  // wait's own record: skip the top-level irep's children before it
  script_irep_s wait;
  uint8_t*      p = kids;

  for (int i = 0; i < wait_irep && p != nullptr; ++i)
    p = SkipScriptIrepTree (p, end);

  const bool wait_found =
    p != nullptr && ReadScriptIrep (p, end, &wait) != nullptr;

  DWORD dwOld = 0;

  if (! VirtualProtect (bin, size, PAGE_READWRITE, &dwOld))
    return 0;

  int patched = 0;

  for (uint8_t* l : { lambda_sleep, lambda_func })
  {
    if (l == nullptr)
      continue;

    const uint32_t w = ReadBE32 (l);

    WriteBE32 (l, (w & ~(0x3FFFu << 9)) | (static_cast <uint32_t> (wait_irep) << 9));
    ++patched;
  }

  if (wait_found && lambda_sleep != nullptr)
    *bare_sleep = PatchScriptBareSleep (wait.iseq, wait.ilen);

  const uint16_t crc = ScriptCrc16 (bin + 0x0A, size - 0x0A);

  bin [8] = static_cast <uint8_t> (crc >> 8);
  bin [9] = static_cast <uint8_t> (crc);

  VirtualProtect (bin, size, dwOld, &dwOld);

  return patched;
}

void*
ScriptReadIrep_Detour (void* mrb, uint8_t* bin)
{
  if (bin != nullptr && rate != nullptr && rate->enabled)
  {
    __try
    {
      bool bare_sleep = false;

      if (const int n = PatchScriptFrameWaits (bin, &bare_sleep); n > 0)
        SK_LOGi0 (L"Script library: %d frame wait(s) now wait by time; bare sleep %s",
                  n, bare_sleep ? L"waits one frame" : L"NOT patched (unknown wait body)");
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
  }

  return ScriptReadIrep_Original (mrb, bin);
}

//////////////////////////////////////////////////////////////////////////////
// Script signals
//
//   Native code posts signals (e.g. END_ACHIEVEMENT when the Achievement Store
//     closes) into a write list; once per frame the game swaps it with the read
//       list and clears the old read list, so a signal can be read for one frame.
//         wait_signal / wait_state / call_fiber poll with sleep, which waits 1/60 s
//           by time (see PatchScriptFrameWaits), so above 60 FPS (and at ~60 FPS
//             when a frame is a hair short) the poll skips frames and a signal
//               that lands on a skipped frame is lost: the script waits forever.
//
//   * Signal history: the cleared read lists are kept in a ring of the game's own
//       list objects for a few frames, and a script check (PuidCondition check?)
//         of a signal that is not in the current read list also looks at the lists
//           read after the frame the condition was made in, or after its last
//             check.  So a script sees each signal once, as at 60 FPS.  Native
//               readers only ever see the current read list, as before.
//////////////////////////////////////////////////////////////////////////////
using SignalListClear_pfn = void     (*)(uint8_t* list);
using SignalCheck_pfn     = bool     (*)(uint8_t* cond);
using SignalCondAlloc_pfn = uint8_t* (*)(void* mrb, size_t size);

struct signal_hist_s
{
  uint8_t* list = nullptr;
  uint64_t seq  = 0;        // Read-list sequence number it had (0 = never read)
};

struct
{
  uint8_t*             store       = nullptr; // CRITICAL_SECTION, then write list* (+28h), read list* (+30h)
  SignalListClear_pfn  clear       = nullptr;
  SignalCheck_pfn      check       = nullptr;
  SignalCondAlloc_pfn  cond_alloc  = nullptr;

  static constexpr int ring_size   = 8;       // 8 frames: 1/60 s at up to 480 FPS
  signal_hist_s        ring [ring_size];      // [0] = newest
  uint64_t             read_seq    = 1;       // Of the current read list

  // Script condition -> read_seq it has seen up to (when it was made, then its
  //   last check), and when that was.  Conditions are mruby data; the memory is
  //     reused, so making one always resets its entry.
  struct seen_s
  {
    uint64_t seq     = 0;
    int64_t  qpc     = 0;
    bool     checked = false;
  };

  std::unordered_map <uintptr_t, seen_s>
                       seen;
  bool                 ready       = false;
} signals;

uint8_t*& SignalWriteList (void) { return *reinterpret_cast <uint8_t **> (signals.store + 0x28); }
uint8_t*& SignalReadList  (void) { return *reinterpret_cast <uint8_t **> (signals.store + 0x30); }

void TriggerLatchScan (uint8_t* list, uint64_t seq); // Script event triggers, below

int64_t
QpcNow (void)
{
  LARGE_INTEGER t;
  QueryPerformanceCounter (&t);

  return t.QuadPart;
}

float
QpcSince (int64_t then)
{
  static const double period = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency (&f);
    return 1.0 / static_cast <double> (f.QuadPart);
  } ();

  return static_cast <float> (static_cast <double> (QpcNow () - then) * period);
}

void
SignalPruneSeen (uint64_t now)
{
  if (signals.seen.size () > 4096)
  {
    std::erase_if (signals.seen, [now](const auto& kv) { return kv.second.seq + 600 < now; });
  }
}

// Replaces the call that clears the old read list after the swap (store locked).
//   'list' (the new write list) goes into the history; the oldest history list is
//     cleared and becomes the write list instead.
void
SignalListRotate (uint8_t* list)
{
  // The debug tools see each frame's signals once, as its read list rotates out
  if (auto sink = signal_sink.load (); sink != nullptr && list != nullptr)
    sink (list);

  // (The history is kept with the fixes off too: the event timeline tells what the scripts missed)
  if ((! signals.ready) || rate == nullptr || list != SignalWriteList ())
  {
    signals.clear (list);

    if (signals.ready)
      ++signals.read_seq;

    return;
  }

  // 'list' was the read list of frame read_seq
  TriggerLatchScan (list, signals.read_seq);

  auto& ring    = signals.ring;
  auto  recycle = ring [signals.ring_size - 1];

  for (int i = signals.ring_size - 1; i > 0; --i)
    ring [i] = ring [i - 1];

  ring [0] = { list, signals.read_seq };

  signals.clear (recycle.list);
  SignalWriteList () = recycle.list;

  ++signals.read_seq;
}

// Replaces the allocation in the script condition constructor (PuidCondition#initialize)
uint8_t*
SignalCondAlloc_Detour (void* mrb, size_t size)
{
  uint8_t* dst = signals.cond_alloc (mrb, size);

  if (signals.ready && dst != nullptr)
  {
    auto* cs = reinterpret_cast <CRITICAL_SECTION *> (signals.store);

    EnterCriticalSection (cs);

    signals.seen [reinterpret_cast <uintptr_t> (dst)] = { signals.read_seq, QpcNow (), false };
    SignalPruneSeen (signals.read_seq);

    LeaveCriticalSection (cs);
  }

  return dst;
}

// Replaces check?'s call of the condition test
bool
SignalCheck_Detour (uint8_t* cond)
{
  bool hit = signals.check (cond);

  if (cond == nullptr || (! signals.ready) || rate == nullptr)
    return hit;

  const bool     fix   = rate->enabled != 0,
                 watch = SK_FAR_EventTimeline_Recording ();
  const uint32_t kind  = *reinterpret_cast <uint32_t *> (cond);

  if (! (fix || watch) || (kind != 1 && kind != 3)) // Signal and signal-once conditions
    return hit;

  bool  earlier = false, // Found in an earlier list: the game alone would have missed it
        known   = false,
        first   = false;
  float since   = 0.0f;  // ... its last check, or since it was made

  auto* cs = reinterpret_cast <CRITICAL_SECTION *> (signals.store);

  EnterCriticalSection (cs);

  const uint64_t now  = signals.read_seq;
  auto           seen = signals.seen.find (reinterpret_cast <uintptr_t> (cond));

  // Lists read after the one it saw last; nothing for a condition not made by a script
  //   (with the fixes off only to tell the timeline, and not for signal-once: that test uses the signal up)
  if (! hit && seen != signals.seen.end () && seen->second.seq < now && (fix || kind == 1))
  {
    const uint64_t from = seen->second.seq;
    uint8_t*       read = SignalReadList ();

    for (auto& h : signals.ring)
    {
      if (h.list == nullptr || h.seq <= from || h.seq >= now)
        continue;

      SignalReadList () = h.list;
      earlier           = signals.check (cond);
      SignalReadList () = read;

      if (earlier)
        break;
    }
  }

  if (seen != signals.seen.end ())
  {
    known        = true;
    first        = ! seen->second.checked;
    since        = watch ? QpcSince (seen->second.qpc) : 0.0f;
    seen->second = { now, watch ? QpcNow () : 0, true };
  }

  LeaveCriticalSection (cs);

  // { kind, the sender's key (its hash at +10h), the event's hash at +18h, ... }, as in a trigger
  if (watch && known)
    SK_FAR_EventTimeline_Wait ( reinterpret_cast <uintptr_t> (cond), *reinterpret_cast <uint32_t *> (cond + 0x18),
                                *reinterpret_cast <uint32_t *> (cond + 0x10), first, since,
                                hit     ? SK_FAR_WaitResult::Got                                            :
                                earlier ? (fix ? SK_FAR_WaitResult::Caught : SK_FAR_WaitResult::Missed) :
                                          SK_FAR_WaitResult::Waiting );

  return hit || (earlier && fix);
}

//////////////////////////////////////////////////////////////////////////////
// Script event triggers
//
//   event_trigger ('global_stg_continue/a0', 'global', 'stg_continue') makes a
//     trigger object (0x1A8 bytes) in the script manager.  Each frame the manager
//       tests a trigger's signal only while the trigger is idle: its own handler
//         fiber (+190h) is not running and it is not done (+4).  The test looks at
//           the current read list only, so a signal that is readable for its one
//             frame while the handler is still busy, or while the scripts are not
//               updated, is lost.  At 60 FPS that frame is 1/60 s; above it is less,
//                 and a signal is lost that the script would have been in time for.
//
//   * Kept signals: as each frame's read list rotates out (SignalListRotate), every
//       enabled trigger the game did not test in that frame is tested against it.
//         A signal that newly appeared (it was not there the frame before, so a
//           signal held over many frames does not run the handler twice) is kept
//             for as long as it is there at 60 FPS, one frame of 1/60 s; if the trigger
//               is idle again by then, the game's test reports it and the handler
//                 starts as it would have.
//
//   * No longer than that: scripts count on the game losing what comes later.  The Pod's
//       talk on arriving in the Copied City switches its area off only once it is over;
//         crossing that area's edge again meanwhile is a second signal, and kept for longer
//           (FAR once did, for 30 s) it ran the whole talk again.
//////////////////////////////////////////////////////////////////////////////
using TriggerSignalTest_pfn = bool  (*)(uint8_t* store, uint8_t* key, uint8_t* cond);

struct trigger_state_s
{
  uint64_t seen_seq    = 0;     // Last scan that found the trigger
  uint64_t checked_seq = 0;     // Last frame the game tested its signal
  uint64_t fiber       = 0;     // Handler fiber (+190h) at the last scan
  bool     kept        = false; // A signal is kept for it
  float    kept_age    = 0.0f;  // ... for this long, in frames of 60 FPS, with the one it came in
  bool     present     = false; // Its signal was in the last scanned list

  // A signal it did not take (kept or, with the fixes off, lost), until it could have
  int64_t  missed_qpc  = 0;     // When (0 = none)
  uint64_t missed_seq  = 0;
  bool     missed_busy = false; // ... because its handler was still running
};

struct
{
  TriggerSignalTest_pfn test     = nullptr;
  uint8_t**             managers = nullptr;  // First script manager; next at +21A8h
  std::unordered_map <uintptr_t, trigger_state_s>
                        state;
  bool                  ready    = false;
} triggers;

// How long a signal is kept, in frames of 60 FPS: a bit less than one, so at 60 FPS the game loses
//   what it always did
constexpr float     kept_life         = 0.95f;

constexpr ptrdiff_t ScriptMgrNext     = 0x21A8,
                    ScriptMgrTriggers = 0x20,    // Trigger object* array, count at +28h
                    TriggerDone       = 0x04,
                    TriggerKey        = 0x08,
                    TriggerCond       = 0x18,
                    TriggerOwner      = 0x38,    // Name (char*) at +28h
                    TriggerState      = 0x48,    // ... its state's, "ev1" (a hash at +20h)
                    TriggerWhen       = 0x60,    // The story's states it counts in: names, count at +68h
                    TriggerFiber      = 0x190,   // Its handler's fiber, a script value: +0 pointer, +8 type
                    TriggerSenders    = 0x1A0;   // Optional list: data +8h, count +10h, 18h each

// The handler's fiber, 0 without one.  The game empties the slot by its type (and the low half of the
//   value): the upper half then holds whatever was there.
uint64_t
TriggerHandler (const uint8_t* t)
{
  return *reinterpret_cast <const uint32_t *> (t + TriggerFiber + 8) != 0
       ? *reinterpret_cast <const uint64_t *> (t + TriggerFiber) : 0;
}

const char*
TriggerName (const uint8_t* t)
{
  __try
  {
    auto* owner = *reinterpret_cast <uint8_t * const *> (t + TriggerOwner);
    auto* name  = owner != nullptr ? *reinterpret_cast <const char **> (owner + 0x28) : nullptr;

    if (name != nullptr && name [0] != '\0')
      return name;
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { }

  return "(unnamed)";
}

// The game's test of a trigger's signal, against one list (store locked)
bool
TriggerTestList (uint8_t* t, uint8_t* list)
{
  uint8_t*  read    = SignalReadList ();
  uint8_t*  cond    = t + TriggerCond;
  auto*     senders = *reinterpret_cast <uint8_t **> (t + TriggerSenders);
  bool      hit     = false;

  SignalReadList () = list;

  auto test = [&](uint8_t* key)
  {
    return *reinterpret_cast <void **> (key) != nullptr &&
           triggers.test (signals.store, key, cond);
  };

  if (senders == nullptr)
    hit = test (t + TriggerKey);
  else
  {
    auto*        data  = *reinterpret_cast <uint8_t **> (senders + 0x08);
    const size_t count = *reinterpret_cast <size_t   *> (senders + 0x10);

    for (size_t i = 0; i < count && ! hit; ++i)
      hit = test (data + i * 0x18);
  }

  SignalReadList () = read;

  return hit;
}

// This frame's time in 60 FPS frames, also with the fixes off (rate->step is 1 then)
float
FrameStepNow (void)
{
  const auto& g = SK_FAR_Game_Globals ();

  return g.timer != nullptr && g.timer_get != nullptr ? g.timer_get (g.timer) : 1.0f;
}

// A trigger that did not take its signal could take one again now: was it only the frame rate?
//   A signal is there for one frame, at 60 FPS for 1/60 s.  What was over sooner than that after
//     the signal came would mostly have been over in the same frame there.
void
TriggerCouldAgain (const uint8_t* t, trigger_state_s& s, bool fix)
{
  constexpr float frame_60 = 1.0f / 60.0f;

  const float       gap  = QpcSince (std::exchange (s.missed_qpc, 0));
  const std::string name = TriggerName (t),
                    what = std::format ( "{} {:.0f} ms after the signal came", s.missed_busy
                                           ? "Its handler was still running, and ended" : "The script did not look at its signals, and did again",
                                           gap * 1000.0f );

  if (gap < frame_60 && FrameStepNow () < 0.9f)
    SK_FAR_EventTimeline_Issue ( std::format ("{} {} its signal", name, fix ? "nearly missed" : "missed").c_str (),
                                 std::format ( "{}: less than one frame at 60 FPS, where it would most likely have taken the signal.  {}", what,
                                                 fix ? "FAR kept the signal for it, so nothing is lost"
                                                     : "FAR's fix for this is off (Fix Frame-Counted Animations)" ).c_str (),
                                 fix ? SK_FAR_IssueLevel::Handled : SK_FAR_IssueLevel::Certain );

  else
    SK_FAR_EventTimeline_NoteMore ( std::format ("Signal missed: {}", name).c_str (),
                                    std::format ( "{}: not the frame rate's doing, the game alone loses it at 60 FPS too", what ).c_str () );
}

// From SignalListRotate (store locked): 'list' was the read list of frame 'seq'
void
TriggerLatchScan (uint8_t* list, uint64_t seq)
{
  if ((! triggers.ready) || triggers.managers == nullptr)
    return;

  // With the fixes off, only to tell the timeline what was lost
  const bool fix = rate->enabled != 0;

  if (! (fix || SK_FAR_EventTimeline_Recording ()))
  {
    triggers.state.clear ();
    return;
  }

  const float step  = FrameStepNow ();
  int         guard = 0;

  for ( uint8_t* mgr = *triggers.managers;
                 mgr != nullptr && guard < 64;
                 mgr = *reinterpret_cast <uint8_t **> (mgr + ScriptMgrNext), ++guard )
  {
    auto*        objs  = *reinterpret_cast <uint8_t ***> (mgr + ScriptMgrTriggers);
    const size_t count = *reinterpret_cast <size_t    *> (mgr + ScriptMgrTriggers + 8);

    for (size_t i = 0; objs != nullptr && i < count; ++i)
    {
      uint8_t* t = objs [i];

      if (t == nullptr)
        continue;

      auto&          s     = triggers.state [reinterpret_cast <uintptr_t> (t)];
      const bool     known = s.seen_seq != 0;
      const uint64_t fiber = TriggerHandler (t);
      const bool     busy  = fiber != 0;

      s.seen_seq = seq;

      // A new handler fiber: the handler started (and used any kept signal)
      if (known && fiber != 0 && fiber != s.fiber)
      {
        if (s.kept)
        {
          SK_LOGi0 (L"Script event %hs: handler started (kept signal)", TriggerName (t));
          SK_FAR_EventTimeline_Note (std::format ("Kept signal used: {}", TriggerName (t)).c_str (),
                                     "The script's event handler started by a signal that FAR had kept for it");
        }

        s.kept = false;
      }

      if (s.missed_qpc != 0 && (s.missed_busy ? fiber != s.fiber : s.checked_seq > s.missed_seq))
        TriggerCouldAgain (t, s, fix);

      s.fiber = fiber;

      // Gone at 60 FPS too by now
      if (s.kept && (s.kept_age += step) >= kept_life)
        s.kept = false;

      // Signal triggers only, as in the game's test
      if ( *reinterpret_cast <uint32_t *> (t)               == 0 ||
           t [TriggerDone]                                  != 0 ||
           *reinterpret_cast <uint32_t *> (t + TriggerCond) == 0x7F9000CF )
      {
        s.present = false;
        continue;
      }

      const bool present = TriggerTestList (t, list);
      const bool rising  = present && (! s.present);

      s.present = present;

      if (rising && known && s.checked_seq != seq && ! s.kept)
      {
        s.kept     = fix && step < kept_life;
        s.kept_age = step;

        if (fix)
          SK_LOGi0 ( L"Script event %hs: signal missed (%ls)%ls", TriggerName (t),
                       busy   ? L"its handler is still running" : L"not tested that frame",
                       s.kept ? L", kept for the rest of 1/60 s" : L"" );

        s.missed_qpc  = QpcNow ();
        s.missed_seq  = seq;
        s.missed_busy = busy;

        SK_FAR_EventTimeline_Note (std::format ("Signal missed: {}", TriggerName (t)).c_str (),
                                   busy ? "The signal came while the script's event handler was still running: the game loses it"
                                        : "The script did not look at its signals in that frame: the game loses it");
      }
    }
  }

  // Forget triggers that are gone
  std::erase_if (triggers.state, [seq](const auto& kv) { return kv.second.seen_seq != seq; });
}

// Replaces the trigger update's call of the signal test
bool
TriggerSignalTest_Detour (uint8_t* store, uint8_t* key, uint8_t* cond)
{
  bool hit = triggers.test (store, key, cond);

  if ((! triggers.ready) || rate == nullptr || cond == nullptr || ! (rate->enabled || SK_FAR_EventTimeline_Recording ()))
    return hit;

  auto* cs = reinterpret_cast <CRITICAL_SECTION *> (signals.store);

  EnterCriticalSection (cs);

  auto it = triggers.state.find (reinterpret_cast <uintptr_t> (cond - TriggerCond));

  if (it != triggers.state.end ())
  {
    it->second.checked_seq = signals.read_seq;

    if ((! hit) && it->second.kept && rate->enabled)
      hit = true;
  }

  LeaveCriticalSection (cs);

  return hit;
}

//////////////////////////////////////////////////////////////////////////////
// Script scene ends
//
//   The script block that plays an in-engine cutscene (PhaseEventAction) says that it is done as
//     soon as the scene's time is 2 ticks (1/30 s) before its end.  The scene itself runs to its last
//       tick and is cleaned up the frame after that, and a story part that waits for the block
//         starts 2 frames after it was done.
//
//   * At 60 FPS the clean-up comes 1 frame after the block was done, so before the next part.  At
//       120 FPS it comes 2 frames after, when the next part has started its own scene: the clean-up
//         then takes away what that scene has just set (no control, its place for the player, ...).
//           At the Flooded City's cannon, where the flight unit lands (94_15 to 94_30), the black
//             bars then stay and the player can't move.
//
//   Above 60 FPS the block is done once the scene's clock has ended: the clean-up comes in that same
//     frame.  Movies end 2 ticks early in both, so nothing changes for them.
//////////////////////////////////////////////////////////////////////////////
using SceneTotal_pfn = int32_t (*)(const int32_t* scene); // Its length in ticks, -1 if it is gone
using SceneTime_pfn  = float   (*)(const int32_t* scene); // Its time

struct
{
  SceneTotal_pfn total = nullptr;
  SceneTime_pfn  time  = nullptr;
  const uint8_t* slots = nullptr; // The game's 8 scenes
  std::unordered_map <const int32_t *, float>
                 waits;           // How long each block has waited, in 60 FPS frames
} scene_ends;

constexpr ptrdiff_t SceneSlotSize   = 0x60,
                    SceneSlotScene  = 0x04,      // Folder, number, part
                    SceneSlotEvent  = 0x28,
                    EventClockFlags = 0xAC;

constexpr uint32_t  EventClockEnded = 0x40080;   // Last tick reached (40000h), ready for its clean-up (80h)
constexpr float     SceneEndMaxWait = 6.0f;      // Never hold the story up: 3 times what the end can take

bool
SceneClockEnded (const int32_t* scene)
{
  for (int i = 0; i < 8; ++i)
  {
    const uint8_t* slot  = scene_ends.slots + i * SceneSlotSize;
    const uint32_t flags = *reinterpret_cast <const uint32_t *> (slot);

    // In use, and not being replaced: as the game looks them up
    if ((flags & 0x80000001) != 1 || memcmp (slot + SceneSlotScene, scene, 12) != 0)
      continue;

    const uint8_t* event = *reinterpret_cast <const uint8_t* const *> (slot + SceneSlotEvent);

    return event == nullptr ||
             (*reinterpret_cast <const uint32_t *> (event + EventClockFlags) & EventClockEnded) != 0;
  }

  return true;
}

std::atomic <bool> scene_ends_off = false; // Only this fix off, see SK_FAR_FPSFixes_TestOff

// Replaces the block's call for the length, whose only use is the test "time >= length - 2"
int32_t
SceneTotal_Detour (const int32_t* scene)
{
  const int32_t total = scene_ends.total (scene);

  if (rate == nullptr || (! rate->enabled) || total <= 0 || scene_ends_off.load (std::memory_order_relaxed))
    return total;

  const float step = FrameStepNow ();

  if (step >= 1.0f || scene_ends.time (scene) < static_cast <float> (total - 2) || SceneClockEnded (scene))
  {
    scene_ends.waits.erase (scene);
    return total;
  }

  float& waited  = scene_ends.waits [scene];
         waited += std::max (step, 0.01f);

  if (waited > SceneEndMaxWait)
    return total;

  return std::numeric_limits <int32_t>::max (); // Not yet
}

//////////////////////////////////////////////////////////////////////////////
// Button press buffers
//
//  A press (light / heavy attack, ...) loads one of eight per-button buffers in the player's input
//    data (+770 .. +78C) from +790 (20), and the attack code takes the press while its buffer is
//      above 0.  exe+52B220 counts them all down by one per frame, so above 60 FPS a press made a
//        little early is forgotten sooner: at 120 FPS a combo's next hit had to be pressed ~0.12 s
//          later than at 60 (measured in the Debug Room: 4th light attack accepted from 0.27 s after
//            the 3rd at 60, from 0.39 s at 120).  This counts them down by whole 60 FPS frames of
//              elapsed time instead; at 60 FPS and below it is the game's own countdown.
//
//  A frame's countdown is the 60 FPS frames that its time step completes, so it is the same for every
//    input object and needs nothing kept per object.  (Up to 2.0.12 a table of 8 objects kept each
//      one's unspent time.  Loading makes new objects, so it filled up, and from then on no press
//        was ever forgotten: the Flooded City's cannon threw the player off as soon as it was usable.)
//////////////////////////////////////////////////////////////////////////////
using InputCountdown_pfn = void (__fastcall *)(uint8_t* input);
      InputCountdown_pfn InputCountdown_Original = nullptr;

constexpr ptrdiff_t Input_Buffers     = 0x770;
constexpr int       Input_BufferCount = 8;

// How far into a 60 FPS frame (0 .. 1) the game's time was when the last frame ended
std::atomic <float> input_frame_part = 0.0f;

float
InputCountdownStep (void)
{
  const auto& g = SK_FAR_Game_Globals ();

  if (rate != nullptr && rate->enabled && g.timer != nullptr && g.timer_get != nullptr)
    return std::clamp (g.timer_get (g.timer), rate->step_min, rate->step_max);

  return 1.0f;
}

void
__fastcall
InputCountdown_Detour (uint8_t* input)
{
  const float step = InputCountdownStep ();

  // The game's own countdown at 60 FPS and below (a frame's step jitters around 1)
  if (step >= 0.95f)
    return InputCountdown_Original (input);

  const int frames = static_cast <int> (input_frame_part + step);

  if (frames <= 0)
    return;

  auto* buffers = reinterpret_cast <int32_t *> (input + Input_Buffers);

  for (int i = 0; i < Input_BufferCount; ++i)
  {
    if (buffers [i] > 0)
      buffers [i] = std::max (0, buffers [i] - frames);
  }
}

//////////////////////////////////////////////////////////////////////////////
// Root motion blend-in weight
//
//  When an animation starts, it blends in from the previous pose over a set time (0.2 s for a light
//    attack), and its root motion (the distance 2B moves) is scaled by the blend weight.  The weight
//      (layer +A4) is computed after the frame's step is added to the elapsed blend time (+A8), so
//        it runs one frame ahead of the motion it scales: 1/60 s ahead at 60 FPS, 1/120 s at 120.
//          Moves that start fast (attack lunges, dodges) went less far above 60 FPS: a light
//            attack's lunge 1.28 m at 60, 1.19 m at 120, 1.14 m at 240.  The stub gives the weight
//              the lead it has at 60 FPS, relative to the middle of the frame:
//
//                weight' = min (1, weight * (1 + (1/40 - 1.5 * step) / elapsed))
//
//                  (step = +B0, this frame's seconds), so the weight is unchanged at 60 FPS.
//
//  Site: movss xmm1,[rdi+A4h] (8 bytes), in both root motion functions; xmm0 and the flags are
//    free at both.
//////////////////////////////////////////////////////////////////////////////
uint8_t*
BuildRootBlendWeight (emitter_s& e, uint8_t* site)
{
  int32_t weight_at = 0;
  memcpy (&weight_at, site + 4, sizeof (weight_at));

  auto* k = reinterpret_cast <float *> (e.p);
  k [0] =  1.0f;          // one
  k [1] = -1.5f;          // step factor
  k [2] =  1.0f / 40.0f;  // 60 FPS lead, from the middle of a frame (1.5 frames)
  k [3] =  0.95f / 60.0f; // steps this long and longer (60 FPS and below) are left alone
  k [4] =  0.0f;
  e.p += 32;

  auto rdi_disp = [&](uint8_t prefix, uint8_t op, int32_t disp)  // op xmm0,[rdi+disp32]
  {
    if (prefix != 0)
      e.bytes ({ prefix });
    e.bytes ({ 0x0F, op, 0x87 });
    e.i32   (disp);
  };

  auto comiss_rip = [&](int xmm, const float* x)
  {
    e.bytes ({ 0x0F, 0x2F, static_cast <uint8_t> (0x05 | (xmm << 3)) });
    e.rip   (x);
  };

  uint8_t* stub = e.p;

  CopyCode (e, site, 8);                                           // movss xmm1,[rdi+A4h] (weight)

  std::vector <uint8_t *> done;

  e.cmp_byte0 (&rate->enabled);
  done.push_back (e.jcc32 (cc_e));

  comiss_rip (1, &k [4]);  done.push_back (e.jcc32 (cc_be));        // weight <= 0
  comiss_rip (1, &k [0]);  done.push_back (e.jcc32 (cc_ae));        // weight >= 1

  rdi_disp (0xF3, 0x10, weight_at + 0xC);                          // xmm0 = step
  comiss_rip (0, &k [4]);  done.push_back (e.jcc32 (cc_be));        // step <= 0
  comiss_rip (0, &k [3]);  done.push_back (e.jcc32 (cc_ae));        // 60 FPS or below

  rdi_disp (0xF3, 0x10, weight_at + 0x4);                          // xmm0 = elapsed
  comiss_rip (0, &k [4]);  done.push_back (e.jcc32 (cc_be));        // elapsed <= 0

  rdi_disp (0xF3, 0x10, weight_at + 0xC);                          // xmm0 = step
  SseRip   (e, sse_mulss, 0, &k [1]);                              //  * -1.5
  SseRip   (e, sse_addss, 0, &k [2]);                              //  + 1/40
  rdi_disp (0xF3, sse_divss, weight_at + 0x4);                     //  / elapsed
  SseRip   (e, sse_addss, 0, &k [0]);                              //  + 1
  e.bytes  ({ 0xF3, 0x0F, 0x59, 0xC1 });                           // mulss xmm0,xmm1
  SseRip   (e, sse_minss, 0, &k [0]);                              // min 1
  e.bytes  ({ 0x0F, 0x28, 0xC8 });                                 // movaps xmm1,xmm0

  for (auto* j : done)
    e.bind32 (j);

  e.jmp (site + 8);

  return stub;
}

//////////////////////////////////////////////////////////////////////////////
// Dodge end countdown
//
//  A dodge holds until a countdown in 60 FPS frames (player +1A80, about 12) runs out: each frame
//    subtracts the frame step (+1470) and the dodge goes on while it is above 0.  At 60 FPS the step
//      is 1 and it lands on 0; at 120 it jitters around 0.5 (0.495 - 0.506), and after 24 frames a
//        remainder like 0.03 is often left, so the dodge lasts one more frame.  By then its animation
//          is past the cancel point and plays at double speed, so that frame moved 2B a 60 FPS
//            frame's distance: dodges went up to 0.16 m further at 120 (2 of 3 runs).  A remainder
//              under 0.05 frames (under 1 ms) now counts as run out.
//
//  Site: subss xmm0,[rbx+1470h] (8 bytes) in the dodge state; the next instruction sets the flags.
//////////////////////////////////////////////////////////////////////////////
uint8_t*
BuildCountdownSnap (emitter_s& e, uint8_t* site)
{
  auto* eps = reinterpret_cast <float *> (e.p);
  *eps = 0.05f;
  e.p += 16;

  uint8_t* stub = e.p;

  CopyCode (e, site, 8);                                           // subss xmm0,[rbx+1470h]

  e.cmp_byte0 (&rate->enabled);
  auto* off = e.jcc8 (cc_e);

  e.bytes ({ 0x0F, 0x2F, 0x05 }); e.rip (eps);                     // comiss xmm0,[eps]
  auto* big = e.jcc8 (cc_ae);
  e.bytes ({ 0x0F, 0x57, 0xC0 });                                  // xorps xmm0,xmm0

  e.bind8 (off);
  e.bind8 (big);
  e.jmp   (site + 8);

  return stub;
}

//////////////////////////////////////////////////////////////////////////////
// Air attack hover
//
//  While 2B attacks in the air (two states: exe+4A65F9 and exe+4B61D1 in the Steam 2026 exe),
//    the game sets her vertical speed (player +1494) to 0 every frame, then the usual gravity
//      step adds  v -= g x step  and moves her by  v x step:  she sinks g x step^2 per frame.
//        At 60 FPS that is g per frame (0.6 m/s); at 120 a quarter of it per frame, half as fast,
//          so after a spear air combo 2B was 0.8 m higher at 120.  Starting from
//            v = -g x (1 - step)  instead of 0 makes the move  -g x step  per frame: the same speed
//              at any rate (and 0 at 60 FPS, as before).
//
//  Both states also slow her sideways speed by x 0.8 per frame (BuildRateDecayFloat).
//
//  The air drift helper (exe+471960, 11 callers: falls, air dodges, air attacks) eases her
//    sideways speed to the stick's  v = k x v + (1 - k) x target  once per frame (k = 0.9,
//      0.5 or 0.93): after an air dodge 2B drifted 1.0 m at 120 FPS instead of 1.8 m.
//        BuildAirDriftKeep makes k  k^step.
//
//  Jumps hold the same way: while the countdown +1A74 runs, four jump states set the vertical
//    speed to the jump speed [+1A78] every frame (6 sites), so 2B rose at  V - g x step  per
//      frame: 0.163 at 120 FPS instead of 0.156, 0.16 m higher.  BuildJumpHold adds
//        g x (step - 1) after the store, as above.  The one-frame launches are left alone.
//
//  Site: mov [rdi+1494h],r13d (7 bytes, r13d = 0).  Flags are kept.
//////////////////////////////////////////////////////////////////////////////
uint8_t*
BuildHoverReset (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  e.bytes ({ 0x9C });                                              // pushfq
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                      // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                            // movups [rsp],xmm0
  CopyCode (e, site, 7);                                           // mov [rdi+1494h],r13d

  e.cmp_byte0 (&rate->enabled);
  auto* off = e.jcc8 (cc_e);

  e.bytes ({ 0xF3, 0x0F, 0x10, 0x87 }); e.i32 (0x1470);            // movss xmm0,[rdi+1470h]  step
  SseRip  (e, sse_subss, 0, &rate->one);                           // step - 1
  e.bytes ({ 0xF3, 0x0F, 0x59, 0x87 }); e.i32 (0x10484);           // mulss xmm0,[rdi+10484h] x g
  e.bytes ({ 0xF3, 0x0F, 0x11, 0x87 }); e.i32 (0x1494);            // movss [rdi+1494h],xmm0

  e.bind8 (off);
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                            // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                      // lea rsp,[rsp+10h]
  e.bytes ({ 0x9D });                                              // popfq
  e.jmp   (site + 7);

  return stub;
}

// mov [rbx+1094h],eax  (6 bytes): an animal's jump sets its vertical speed (+C58) every frame
//   while the climb lasts, then gravity takes g x step off it.  At 60 FPS the climb's net speed
//     is +C58 - g; here it is set to +C58 + g (step - 1), as at 60 FPS after gravity.  The
//       entity is noted so its arc correction skips this frame (AnimalArc).  Flags and xmm0 kept.
uint8_t*
BuildAnimalJumpHold (emitter_s& e, uint8_t* site, uint64_t* held)
{
  SK_ReleaseAssert (site [0] == 0x89 && site [1] == 0x83);

  uint8_t* stub = e.p;

  e.bytes ({ 0x9C });                                              // pushfq
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                      // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                            // movups [rsp],xmm0
  CopyCode (e, site, 6);

  e.cmp_byte0 (&rate->enabled);
  auto* off = e.jcc8 (cc_e);

  e.bytes ({ 0xF3, 0x0F, 0x10, 0x83 }); e.i32 (0x2BBC);            // movss xmm0,[rbx+2BBCh]  step
  SseRip  (e, sse_subss, 0, &rate->one);                           // step - 1
  e.bytes ({ 0xF3, 0x0F, 0x59, 0x83 }); e.i32 (0x10A4);            // mulss xmm0,[rbx+10A4h]  x g
  e.bytes ({ 0xF3, 0x0F, 0x58, 0x83 }); e.i32 (0x1094);            // addss xmm0,[rbx+1094h]  + speed
  e.bytes ({ 0xF3, 0x0F, 0x11, 0x83 }); e.i32 (0x1094);            // movss [rbx+1094h],xmm0
  e.bytes ({ 0x48, 0x89, 0x1D }); e.rip (held);                    // mov [held],rbx

  e.bind8 (off);
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                            // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                      // lea rsp,[rsp+10h]
  e.bytes ({ 0x9D });                                              // popfq
  e.jmp   (site + 6);

  return stub;
}

// call vec add (pos += velocity x step, 5 bytes) in the animal move (exe+426BE0), then
//   pos.y (+54) -= g (+10A4) x step (1 - step) / 2: see the animal jump group.  Not on a frame
//     whose vertical speed a jump's climb set (held).  Volatile registers are free after the call.
uint8_t*
BuildAnimalArc (emitter_s& e, uint8_t* site, uint64_t* held, float* half)
{
  SK_ReleaseAssert (site [0] == 0xE8);

  uint8_t* add  = DecodeRipTarget (site, 1, 5);
  uint8_t* stub = e.p;

  e.call  (add);

  e.cmp_byte0 (&rate->enabled);
  auto* off = e.jcc8 (cc_e);

  e.bytes ({ 0x48, 0x39, 0x1D }); e.rip (held);                    // cmp [held],rbx
  auto* arc = e.jcc8 (cc_ne);
  e.bytes ({ 0x48, 0xC7, 0x05 }); e.rip (held, 4); e.i32 (0);      // mov qword ptr [held],0
  auto* done = e.jcc8 (cc_e);                                      // (ZF still set by the cmp)

  e.bind8 (arc);
  SseRip  (e, sse_movss, 0, &rate->one);
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0x83 }); e.i32 (0x2BBC);            // subss xmm0,[rbx+2BBCh]  1 - step
  e.bytes ({ 0xF3, 0x0F, 0x59, 0x83 }); e.i32 (0x2BBC);            // mulss xmm0,[rbx+2BBCh]  x step
  e.bytes ({ 0xF3, 0x0F, 0x59, 0x83 }); e.i32 (0x10A4);            // mulss xmm0,[rbx+10A4h]  x g
  SseRip  (e, sse_mulss, 0, half);                                 // / 2
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x4B, 0x54 });                      // movss xmm1,[rbx+54h]    y
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xC8 });                            // subss xmm1,xmm0
  e.bytes ({ 0xF3, 0x0F, 0x11, 0x4B, 0x54 });                      // movss [rbx+54h],xmm1

  e.bind8 (off);
  e.bind8 (done);
  e.jmp   (site + 5);

  return stub;
}

// mov [rbx|rdi+1494h],eax  (6 bytes, a vertical speed set every frame)
//   -> then  [+1494] += g [+10484] x (step [+1470] - 1).  Flags and xmm0 are kept.
uint8_t*
BuildJumpHold (emitter_s& e, uint8_t* site)
{
  SK_ReleaseAssert (site [0] == 0x89 && (site [1] == 0x83 || site [1] == 0x87));

  const uint8_t m = static_cast <uint8_t> (0x80 | (site [1] & 7));  // [base+disp32], xmm0

  uint8_t* stub = e.p;

  e.bytes ({ 0x9C });                                              // pushfq
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                      // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                            // movups [rsp],xmm0
  CopyCode (e, site, 6);

  e.cmp_byte0 (&rate->enabled);
  auto* off = e.jcc8 (cc_e);

  e.bytes ({ 0xF3, 0x0F, 0x10, m }); e.i32 (0x1470);               // movss xmm0,[base+1470h]  step
  SseRip  (e, sse_subss, 0, &rate->one);                           // step - 1
  e.bytes ({ 0xF3, 0x0F, 0x59, m }); e.i32 (0x10484);              // mulss xmm0,[base+10484h] x g
  e.bytes ({ 0xF3, 0x0F, 0x58, m }); e.i32 (0x1494);               // addss xmm0,[base+1494h]  + V
  e.bytes ({ 0xF3, 0x0F, 0x11, m }); e.i32 (0x1494);               // movss [base+1494h],xmm0

  e.bind8 (off);
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                            // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                      // lea rsp,[rsp+10h]
  e.bytes ({ 0x9D });                                              // popfq
  e.jmp   (site + 6);

  return stub;
}

// subss xmm6,xmm2 | movaps xmm0,xmm2  (7 bytes; xmm2 = k, the share of the old speed kept):
//   xmm2 = 1 - chase (1 - xmm2) = k^step first.  Flags are kept (chase keeps them).
uint8_t*
BuildAirDriftKeep (emitter_s& e, uint8_t* chase, uint8_t* site)
{
  uint8_t* stub = e.p;

  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                      // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                            // movups [rsp],xmm0
  SseRip  (e, sse_movss, 0, &rate->one);
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xC2 });                            // subss xmm0,xmm2   t = 1 - k
  e.call  (chase);
  SseRip  (e, sse_movss, 2, &rate->one);
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xD0 });                            // subss xmm2,xmm0   k^step
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                            // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                      // lea rsp,[rsp+10h]
  CopyCode (e, site, 7);
  e.jmp   (site + 7);

  return stub;
}

//////////////////////////////////////////////////////////////////////////////
// Frame step rounding
//
//  The game's time step (frame time x 60: 1.0 at 60 FPS) is measured every frame (exe+14BEA0,
//    written to +B0 of the global timer; slow motion layers multiply it into +A4).  Under a
//      frame rate limit it still varies a little: 0.995 - 1.004 at 60 FPS, 0.495 - 0.506 at 120.
//        Many timers count 60 FPS frames down by the step (x -= step, done at <= 0: ~100 places
//          in the player code alone), so a sum of uneven steps often leaves a tiny remainder and
//            a state lasts one frame longer than it should.  At 60 FPS that frame rarely matters;
//              at 120 the dodge's extra frame plays its animation at double speed and moves 2B a
//                60 FPS frame's distance.
//
//  When the measured step is within 5% of 60 / Special K's frame rate limit (5/12 at 144 FPS),
//    or else of 1/k (k = 1..8: 60, 120, 180 ... 480 FPS, for a limit set elsewhere), it is
//      replaced with exactly that, and the difference is kept.  While the kept difference stays
//      within a quarter of a step, nothing more happens (a limiter's jitter, about 1%, cancels
//        out).  Past that (a limit a little off a multiple of 60), up to 5% of a step is paid
//          back per frame, so game time keeps up with real time.  Other, uneven or uncapped frame
//            rates are left as they are, and so is anything the payback can not catch up with.
//////////////////////////////////////////////////////////////////////////////
using FrameTime_pfn = void (__fastcall *)(uint8_t* timer, int measure, float fixed);
FrameTime_pfn FrameTime_Original = nullptr;

struct {
  float residual = 0.0f;
  float unit     = 0.0f;
} step_lock;

float
RoundFrameStep (float r)
{
  const auto reset = [&](void) { step_lock.residual = 0.0f; step_lock.unit = 0.0f; return r; };

  if (! (r > 0.1f && r < 1.6f))
    return reset ();

  const auto fits = [r](float unit) { return fabsf (r / unit - 1.0f) <= 0.05f; };

  float unit = 0.0f;

  const float target = ::__target_fps;

  if (target >= 30.0f && fits (60.0f / target))
    unit = 60.0f / target;

  else
  {
    const int k = static_cast <int> (lrintf (1.0f / r));

    if (k >= 1 && k <= 8 && fits (1.0f / static_cast <float> (k)))
      unit = 1.0f / static_cast <float> (k);
  }

  if (unit == 0.0f)
    return reset ();

  if (unit != step_lock.unit)
  {
    step_lock.unit     = unit;
    step_lock.residual = 0.0f;
  }

  step_lock.residual += r - unit;

  if (fabsf (step_lock.residual) > unit)
    return reset ();

  float step = unit;

  if (fabsf (step_lock.residual) > 0.25f * unit)
  {
    const float pay =
      std::clamp (step_lock.residual, -0.05f * unit, 0.05f * unit);

    step               += pay;
    step_lock.residual -= pay;
  }

  return step;
}

void
__fastcall
FrameTime_Detour (uint8_t* timer, int measure, float fixed)
{
  const float last = *reinterpret_cast <const float *> (timer + 0xB0);

  FrameTime_Original (timer, measure, fixed);

  RateStopStep (last);

  if (measure != 0 && rate != nullptr && rate->enabled && rate_steplock.installed)
  {
    auto* step = reinterpret_cast <float *> (timer + 0xB0);
         *step = RoundFrameStep (*step);
  }
}

//////////////////////////////////////////////////////////////////////////////
// Cloth and hair
//
//  exe+84F0B0 (cloth, step) runs one cloth: 2B's skirt (96 points) and hair (24), 9S's coat, weapon
//    ribbons, flags.  It takes the time step for the points' speed, but everything that shapes the
//      movement is per frame: the speed kept (m_SpdRate, 0.93 for the skirt), the pull back to the
//        animation (m_OriginalRate), the stretch (m_Stretchy), the angle limits (m_LimitSpringRate).
//          And gravity adds to the speed once per frame.  At 120 FPS the skirt swings half as far as
//            at 60 and settles in half the time; above 600 FPS the points lose their speed, too.
//
//  Converting those numbers to the step was tried first (all of the game's code in the emulator, on
//    the real cloths): it is still 25-60 % off at 240 FPS, as the points' speed comes from where the
//      limits put them.  So the game's code runs as it does at 60 FPS instead, in steps of one 60 FPS
//        frame, and the frames between two steps show the cloth between them:
//
//    - A step that falls between two frames gets the bones' pose of that moment (the last frame's and
//        this one's, blended), so the steps are the same at every frame rate.
//    - The points keep the last step's places for the next one.  To show them, each is put where its
//        bone's animation has it now + its offset from there, blended from the last two steps, and the
//          function is called again with a step of 0: that moves no point by itself, it turns the bones
//            to the points.  The limits and pulls are off for that call, the points are past them.
//    - A single long frame has as many steps as fit in it.
//
//  The cloth so follows its body 1/60 s late, and is otherwise where it is at 60 FPS (0-4 % off, in
//    the emulator at 75-700 FPS).  At 60 FPS and below it is the game's own call.
//
//  A cloth whose last call was not in the last frame (new, hidden, updated less often) starts over with
//    the game's own call, and so does one the game resets (+C04, after a jump to another place).
//////////////////////////////////////////////////////////////////////////////
using Cloth_pfn = void (__fastcall *)(uint8_t* cloth, float step, uint32_t flag);
      Cloth_pfn Cloth_Original = nullptr;

// The cloth
constexpr ptrdiff_t Cloth_On          = 0x000, // int
                    Cloth_Stopped     = 0x014, // int
                    Cloth_PointCount  = 0x020, // int
                    Cloth_Points      = 0x028,
                    Cloth_Model       = 0xB10,
                    Cloth_Parent      = 0xB18, // model
                    Cloth_LimitKeep   = 0xB38, // float, m_LimitSpringRate
                    Cloth_Rounds      = 0xB44, // u16, m_BundleNum
                    Cloth_PullBack    = 0xB74, // float, m_FirstBundleRate
                    Cloth_Follow      = 0xBC4, // float, m_OriginalRate
                    Cloth_Reset       = 0xC04, // int
                    Cloth_Wait        = 0xC08; // int

// Its points
constexpr size_t    ClothPoint_Size   = 0x130;
constexpr ptrdiff_t ClothPoint_Offset = 0x020, // from its bone, float3
                    ClothPoint_Pos    = 0x050, // float4
                    ClothPoint_Place  = 0x070, // where the bone's animation has it, float4
                    ClothPoint_Bone   = 0x110,
                    ClothPoint_Follow = 0x124; // float, instead of the cloth's when above 0

// A model's bones: each starts with its matrix in the world, four rows
constexpr size_t    ModelBone_Size    = 0x0B0;
constexpr ptrdiff_t Model_Root        = 0x010, // a bone of its own
                    Model_Bones       = 0x560,
                    Model_BoneCount   = 0x568, // int
                    Model_Flags       = 0x5C0, // 100000h: hidden
                    Model_Gone        = 0x5C4; // & 3

struct cloth_run_s
{
  struct kept_s { __m128 pos; float follow; };

  const uint8_t*       points     = nullptr; // What it was made for
  const uint8_t*       model      = nullptr;
  const uint8_t*       bones      = nullptr;
  int32_t              bone_count = 0;
  uint32_t             frame      = 0;       // cloth_frame at its last call
  float                part       = 0.0f,    // 60 FPS frames since the last step
                       sum        = 0.0f;    // ... in its character's time
  std::vector <__m128> from, to;             // The points' offsets from their places in the last two steps
  std::vector <__m128> pose, now;            // The bones' matrices in the last frame and in this one, the root's first
  std::vector <kept_s> kept;
};

struct
{
  SRWLOCK                                                            lock = SRWLOCK_INIT;
  std::unordered_map <const void *, std::unique_ptr <cloth_run_s>>   runs;
  uint32_t                                                           cleaned = 0;
} cloths;

std::atomic <uint32_t> cloth_frame = 1;
std::atomic <bool>     cloth_fast  = false; // Above 60 FPS (ClothTick)

// FAR.Debug cloth
struct
{
  std::atomic <bool>     off    = false;
  std::atomic <uint64_t> steps  = 0,
                         shown  = 0,
                         plain  = 0,
                         ticks  = 0;
  uint32_t               frame  = 0;
  int64_t                since  = 0;
} cloth_stats;

template <typename T>
T&
FieldAt (uint8_t* base, ptrdiff_t offset)
{
  return *reinterpret_cast <T *> (base + offset);
}

// Will the game's function run it, without a reset first?
bool
ClothRuns (uint8_t* cloth)
{
  auto* model  = FieldAt <uint8_t *> (cloth, Cloth_Model);
  auto* parent = FieldAt <uint8_t *> (cloth, Cloth_Parent);

  return FieldAt <int32_t>   (cloth, Cloth_On)         != 0       &&
         FieldAt <int32_t>   (cloth, Cloth_Stopped)    == 0       &&
         FieldAt <int32_t>   (cloth, Cloth_PointCount) >  0       &&
         FieldAt <uint8_t *> (cloth, Cloth_Points)     != nullptr &&
         FieldAt <int32_t>   (cloth, Cloth_Reset)      == 0       &&
         FieldAt <int32_t>   (cloth, Cloth_Wait)       >= 0       &&
         model                                         != nullptr &&
        (FieldAt <uint8_t>   (model, Model_Gone)  & 3)        == 0 &&
        (FieldAt <uint32_t>  (model, Model_Flags) & 0x100000) == 0 &&
         FieldAt <uint8_t *> (model, Model_Bones)      != nullptr &&
         FieldAt <int32_t>   (model, Model_BoneCount)  >  0       &&
        (parent == nullptr || (FieldAt <uint32_t> (parent, Model_Flags) & 0x100000) == 0);
}

cloth_run_s&
ClothRun (const void* cloth, uint32_t frame)
{
  AcquireSRWLockExclusive (&cloths.lock);

  // Those not called for a while: their object is likely gone.  None of them is in use, as that is
  //   only ever within a frame
  if (frame - cloths.cleaned > 600)
  {
    std::erase_if (cloths.runs, [&](const auto& run) { return frame - run.second->frame > 600; });
                   cloths.cleaned = frame;
  }

  auto& slot = cloths.runs [cloth];

  if (slot == nullptr)
  {
    slot        = std::make_unique <cloth_run_s> ();
    slot->frame = frame - 2;
  }

  auto& run = *slot;

  ReleaseSRWLockExclusive (&cloths.lock);

  return run;
}

uint8_t*
ModelBone (uint8_t* model, int32_t index)
{
  return index < 0 ? model + Model_Root
                   : FieldAt <uint8_t *> (model, Model_Bones) + index * ModelBone_Size;
}

void
ReadPose (uint8_t* model, int32_t count, std::vector <__m128>& pose)
{
  pose.resize ((count + 1) * 4);

  for (int32_t i = -1; i < count; ++i)
  {
    const auto* rows = reinterpret_cast <const float *> (ModelBone (model, i));
          auto* out  = &pose [(i + 1) * 4];

    for (int r = 0; r < 4; ++r)
      out [r] = _mm_loadu_ps (rows + r * 4);
  }
}

// The pose at 'part' (0 .. 1) of the way from one to the other
void
WritePose (uint8_t* model, int32_t count, const std::vector <__m128>& from, const std::vector <__m128>& to, float part)
{
  const __m128 share = _mm_set1_ps (part);

  for (int32_t i = -1; i < count; ++i)
  {
          auto* rows = reinterpret_cast <float *> (ModelBone (model, i));
    const auto* a    = &from [(i + 1) * 4];
    const auto* b    = &to   [(i + 1) * 4];

    for (int r = 0; r < 4; ++r)
      _mm_storeu_ps (rows + r * 4, part < 1.0f ? _mm_add_ps (a [r], _mm_mul_ps (_mm_sub_ps (b [r], a [r]), share))
                                               : b [r]);
  }
}

void
ReadClothOffsets (uint8_t* points, size_t count, std::vector <__m128>& offsets)
{
  offsets.resize (count);

  for (size_t i = 0; i < count; ++i)
  {
    auto* point = points + i * ClothPoint_Size;

    offsets [i] = _mm_sub_ps (_mm_loadu_ps (&FieldAt <float> (point, ClothPoint_Pos)),
                              _mm_loadu_ps (&FieldAt <float> (point, ClothPoint_Place)));
  }
}

// Turns the bones to where the points are now, between the last two steps
void
ShowCloth (uint8_t* cloth, cloth_run_s& run, uint32_t flag)
{
        auto*  points = FieldAt <uint8_t *> (cloth, Cloth_Points);
  const size_t count  = run.to.size ();
  const __m128 share  = _mm_set1_ps (std::clamp (run.part, 0.0f, 1.0f));

  run.kept.resize (count);

  for (size_t i = 0; i < count; ++i)
  {
          auto* point  = points + i * ClothPoint_Size;
          auto* pos    = &FieldAt <float> (point, ClothPoint_Pos);
    const auto* offset = &FieldAt <float> (point, ClothPoint_Offset);
    const auto* bone   =  FieldAt <const float *> (point, ClothPoint_Bone);
          auto& follow =  FieldAt <float> (point, ClothPoint_Follow);

    run.kept [i] = { _mm_loadu_ps (pos), follow };

    __m128 at = _mm_loadu_ps (bone + 12);
           at = _mm_add_ps (at, _mm_mul_ps (_mm_loadu_ps (bone),     _mm_set1_ps (offset [0])));
           at = _mm_add_ps (at, _mm_mul_ps (_mm_loadu_ps (bone + 4), _mm_set1_ps (offset [1])));
           at = _mm_add_ps (at, _mm_mul_ps (_mm_loadu_ps (bone + 8), _mm_set1_ps (offset [2])));
           at = _mm_add_ps (at, _mm_add_ps (run.from [i], _mm_mul_ps (_mm_sub_ps (run.to [i], run.from [i]), share)));

    alignas (16) float xyz [4];
    _mm_store_ps (xyz, at);
    memcpy (pos, xyz, sizeof (float) * 3);

    if (follow > 0.0f)
        follow = 0.0f;
  }

  auto& limit  = FieldAt <float>    (cloth, Cloth_LimitKeep);
  auto& pull   = FieldAt <float>    (cloth, Cloth_PullBack);
  auto& follow = FieldAt <float>    (cloth, Cloth_Follow);
  auto& rounds = FieldAt <uint16_t> (cloth, Cloth_Rounds);

  const auto kept = std::tuple { limit, pull, follow, rounds };

  std::tie (limit, pull, follow, rounds) = std::tuple { 1.0f, 0.0f, 0.0f, uint16_t { 0 } };

  Cloth_Original (cloth, 0.0f, flag);

  std::tie (limit, pull, follow, rounds) = kept;

  for (size_t i = 0; i < count; ++i)
  {
    auto* point = points + i * ClothPoint_Size;

    _mm_storeu_ps (&FieldAt <float> (point, ClothPoint_Pos), run.kept [i].pos);
                    FieldAt <float> (point, ClothPoint_Follow) = run.kept [i].follow;
  }
}

void
RunCloth (uint8_t* cloth, float step, uint32_t flag)
{
  if ((! rate_cloth.installed) || (! rate->enabled) || cloth_stats.off || (! cloth_fast) || (! ClothRuns (cloth)))
  {
    ++cloth_stats.plain;
    return Cloth_Original (cloth, step, flag);
  }

  // This frame's length in 60 FPS frames.  The world's step is without the frame times' jitter; in
  //   slow motion the steps still come 60 times a second, each as short as at 60 FPS
  const float    ui     = *reinterpret_cast <const float *> (ui_frame_time) * rate->x60;
  const float    length = std::fabs (step - ui) < ui * 0.25f ? step : ui;

  const uint32_t frame  = cloth_frame;
        auto&    run    = ClothRun (cloth, frame);
        auto*    points = FieldAt <uint8_t *> (cloth, Cloth_Points);
  const auto     count  = static_cast <size_t> (FieldAt <int32_t> (cloth, Cloth_PointCount));
        auto*    model  = FieldAt <uint8_t *> (cloth, Cloth_Model);
        auto*    bones  = FieldAt <uint8_t *> (model, Model_Bones);
  const int32_t  bone_n = FieldAt <int32_t>   (model, Model_BoneCount);

  const bool goes_on =
    run.frame == frame - 1   && run.points == points && run.to.size () == count &&
    run.model == model       && run.bones  == bones  && run.bone_count == bone_n &&
    length > 0.0f            && length < 4.0f;

  if (! goes_on)
  {
    ReadPose (model, bone_n, run.pose);

    ++cloth_stats.plain;
    Cloth_Original (cloth, step, flag);

    if (! ClothRuns (cloth))
      return;

    ReadClothOffsets (points, count, run.to);
    run.from       = run.to;
    run.points     = points;
    run.model      = model;
    run.bones      = bones;
    run.bone_count = bone_n;
    run.part       = 0.0f;
    run.sum        = 0.0f;
    run.frame      = frame;
    return;
  }

  ReadPose (model, bone_n, run.now);

  // How much of this frame is done.  Above 60 FPS there is a step in it or none, a slower frame has more
  float done = 0.0f;

  while (run.part + length * (1.0f - done) >= 1.0f - rate->frame_eps)
  {
    const float at = std::clamp (done + (1.0f - run.part) / length, done, 1.0f);

    WritePose (model, bone_n, run.pose, run.now, at);

    ++cloth_stats.steps;
    Cloth_Original (cloth, run.sum + step * (at - done), flag);

    // Gone or hidden by now: nothing to show, it starts over
    if (! ClothRuns (cloth))
      return;

    run.from.swap (run.to);
    ReadClothOffsets (points, count, run.to);

    run.part = 0.0f;
    run.sum  = 0.0f;
    done     = at;
  }

  // A step turned the cloth's bones, too
  if (done > 0.0f)
    WritePose (model, bone_n, run.now, run.now, 1.0f);

  run.part += length * (1.0f - done);
  run.sum  += step   * (1.0f - done);
  run.pose.swap (run.now);
  run.frame = frame;

  ++cloth_stats.shown;
  ShowCloth (cloth, run, flag);
}

// Once per frame.  Whether the game runs above 60 FPS, by the average of the last frames: single
//   frames are often longer or shorter
void
ClothTick (void)
{
  static float average = 1.0f;

  if (rate == nullptr || ui_frame_time == nullptr)
    return;

  average += (std::clamp (*reinterpret_cast <const float *> (ui_frame_time) * rate->x60, 0.0f, 2.0f) - average) * 0.1f;

  if      (average < 0.92f) cloth_fast = true;
  else if (average > 0.97f) cloth_fast = false;

  ++cloth_frame;
}

void
__fastcall
Cloth_Detour (uint8_t* cloth, float step, uint32_t flag)
{
  const int64_t start = SK_QueryPerf ().QuadPart;

  RunCloth (cloth, step, flag);

  cloth_stats.ticks += SK_QueryPerf ().QuadPart - start;
}

//////////////////////////////////////////////////////////////////////////////
// Material clock (grass, trees, other material animations)
//
//  exe+7609B0 (2021+ code, one caller, exe+2F445D) returns the play time in 1/60 s as a float:
//    hours (u16) x 216000 + the frames of the current hour.  It goes to exe+1780FD0 / FE0, and the
//      wind and sway constants are that times a speed.  A float counts single frames only up to
//        2^24 (77.7 h): past that the clock moves in steps of 2 frames (sway at 30 Hz).  And the
//          play time stops at 99:59:59: each update (exe+763385) adds the frame step (the game
//            timer's +B0h) to the frames, and once the hours would pass 99 it puts them back to 99
//              and the frames to 215999.9375 (exe+7633CD), every frame from then on.  The clock
//                stands still, and the grass and trees with it (a 99:59:59 save, checked live).
//
//  This returns a clock of its own instead: it starts at 0 and adds what the play time adds each
//    frame, so it runs as the original (stops when play time stops) but stays small.  Held at
//      99:59:59, the play time no longer says whether it ran: the update also counts itself, + 1
//        each time (exe+1029D50, a float; the clock's caller reads it too, which is where FAR
//          finds it), and for each update the clock adds the frame step, what the update adds to a
//            play time that is not held.  The count stops at 2^24 updates after the game starts
//              (26 h at 180 FPS); past that, at 99:59:59, the clock adds the step at each call.
//                It only ever counts up: objects keep the clock as a start time (obj+8A8: exe+74D8BA,
//                  74E200, 759386) and measure from it.  Jumps of the play time (loading a save)
//                    are not followed.
//
//  The play time keeps running under FAR's debug pause (it holds the time scale, which the play
//    time does not follow), and so would the grass; while the pause holds game time the clock
//      returned holds too, and runs on from there afterwards (it runs during a frame step).
//
//  Long saves have the problem at any frame rate, so the clock runs whether or not Fix
//    Frame-Counted Animations is on (the 60 FPS preset turns that off), and is not in its list.
//////////////////////////////////////////////////////////////////////////////
using MaterialClock_pfn = float (__fastcall *)(void);
MaterialClock_pfn MaterialClock_Original = nullptr;

struct material_clock_s
{
  const uint16_t* hours   = nullptr;
  const float*    frames  = nullptr;
  const float*    updates = nullptr; // the play time's updates (from the clock's caller), or nullptr
  double          last    = 0.0;
  float           last_n  = 0.0f;    // *updates, at the last call
  double          clock   = 0.0;
  bool            started = false;
  float           out     = 0.0f;  // last returned
  bool            has_out = false;
} material_clock;

float
__fastcall
MaterialClock_Detour (void)
{
  auto& c = material_clock;

  // FAR.Debug pause: held as game time is
  const bool held = SK_FAR_DebugTools_TimeHeld () && c.has_out;

  if (! rate_matclock.installed)
  {
    c.started = false;

    if (! held)
      c.out = MaterialClock_Original ();

    c.has_out = true;

    return c.out;
  }

  const double now = static_cast <double> (*c.hours) * 216000.0 + static_cast <double> (*c.frames);
  const float  n   = c.updates != nullptr ? *c.updates : 0.0f;

  if (c.started && ! held)
  {
    double delta = now - c.last;

    // Held at 99:59:59: the frame step for each update since the last call
    const bool capped = *c.hours >= 99 && *c.frames >= 215999.0f;

    if (capped && delta == 0.0 && c.updates != nullptr && game_state.pFrameStep != nullptr)
    {
      const float step = *game_state.pFrameStep;

      if (n > c.last_n)
        delta = static_cast <double> (n - c.last_n) * step;

      // The count no longer moves (a float, at 2^24): every call is an update
      else if (n >= 16777216.0f)
        delta = step;
    }

    // Up to a minute per frame; anything else is a load or a new game
    if (delta > 0.0 && delta < 3600.0)
      c.clock += delta;
  }

  c.last    = now;
  c.last_n  = n;
  c.started = true;
  c.out     = static_cast <float> (c.clock);
  c.has_out = true;

  return c.out;
}

//////////////////////////////////////////////////////////////////////////////
// Scene clock (long sessions)
//
//  The scene manager (exe+102A360, 2021+ code) measures a frame step of its own every frame
//    (exe+760C8C): +5C = (clock - +58) x 0.001 s, where the clock (exe+26CDC0, its only caller)
//      is the milliseconds since the game started, as a float, and +58 is the last one.  The
//        loading screen's countdowns and fades and many menu timers count by that step.  A float
//          holds the milliseconds only to 2 ms after 4.7 hours, 4 ms after 9.3, 8 ms after 18.6
//            and 16 ms after 37: once a frame is shorter than that, the step is often 0 (from 18.6
//              hours at 144 FPS, one frame in eight, or 240; from 9.3 at 360; from 4.7 at 600), and
//                jumps between whole steps of it otherwise (0, 8, 16 ms).
//
//  The step is not measured during a scene change, and the loading screen (exe+97CB4D, its
//    object at exe+14007C0) counts its last 0.5 s down by the step the last frame left: a 0
//      there holds the load forever.  Seen twice at 144 FPS (2026-12-22, games up 20.8 and 22.9
//        hours): the loading screen stayed up, sound and input but nothing else; writing a step
//          let the load finish at once.
//
//  This measures the time between the clock's calls itself (the performance counter, in double
//    precision), and the step's last instruction (mulss xmm1,[0.001], 8 bytes) becomes a load of
//      that (movss xmm1,[step], as long), in FAR's memory near the game.  The clock and +58 stay
//        the game's own, so putting the instruction back (a reload) changes nothing else.  Long
//          sessions have the problem at any frame rate (60 FPS from about 37 hours), so like the
//            material clock this runs whether or not Fix Frame-Counted Animations is on.
//////////////////////////////////////////////////////////////////////////////
using SceneClock_pfn = float (__fastcall *)(void);
SceneClock_pfn SceneClock_Original = nullptr;

struct
{
  float*  step = nullptr; // What the step's instruction loads (seconds), in FAR's memory near the game
  int64_t then = 0;       // The performance counter at the last call
} scene_clock;

float
__fastcall
SceneClock_Detour (void)
{
  const float   clock = SceneClock_Original ();
  const int64_t now   = SK_QueryPerf ().QuadPart;

  // The first call after a start or a reload has no last call to measure from: 1/60 s.  The
  //   game's first frame takes none (its +58 is 0 then, and the step is left at 0)
  float step = 1.0f / 60.0f;

  if (scene_clock.then != 0 && now >= scene_clock.then && SK_PerfFreq > 0)
  {
    const double seconds =
      static_cast <double> (now - scene_clock.then) / static_cast <double> (SK_PerfFreq);

    step = static_cast <float> (std::min (seconds, 3600.0));
  }

  scene_clock.then = now;

  if (scene_clock.step != nullptr)
     *scene_clock.step = step;

  return clock;
}

// FAR.Debug ratefix's block in front of a stub (rate_probe_site_s): jmp over the counting | call
//   rate_step_fn | pushfq | push rax | mov eax,[step_q16] | lock add [steps],rax | lock inc qword
//     [calls] | pop rax | popfq | jmp stub.  Keeps every register and the flags.  Where the game's jump
//       goes: the block, or the stub itself once the counters are used up.
uint8_t*
EmitRateProbe (emitter_s& e, uint8_t* mem, const rate_group_s& group, int kind, const uint8_t* site, uint8_t* stub)
{
  const size_t n = rate_probe_sites.size ();

  // (The last place holds the UI's step)
  if (n >= rate_probe_bytes / 16 - 1)
    return stub;

  const bool ui = kind == rate_real || kind == rate_tick     || kind == rate_tick_cmp || kind == rate_tick_lea ||
                                       kind == rate_tick_ms  || kind == rate_tick_far || kind == rate_turn_sound ||
                                       kind == rate_real_share;

  auto* count =
    reinterpret_cast <volatile int64_t *> (mem + rate_mem_size - rate_probe_bytes + n * 16);

  count [0] = 0;
  count [1] = 0;

  // (The first two bytes are rewritten as one, so they must not cross a cache line)
  if ((reinterpret_cast <uintptr_t> (e.p) & 1) != 0)
    e.bytes ({ 0xCC });

  uint8_t* block = e.p;

  e.bytes ({ 0xEB, 0x00 });                                       // jmp over the counting
  uint8_t* over = e.p - 1;
  e.call  (rate_step_fn);
  e.bytes ({ 0x9C, 0x50 });                                       // pushfq | push rax
  if (ui) { e.bytes ({ 0x8B, 0x05 }); e.rip (rate_probe_ui); }    // mov eax,[the UI's step]
  else RateOp (e, { 0x8B }, 0, &rate->step_q16);                  // mov eax,[step_q16]
  e.bytes ({ 0xF0, 0x48, 0x01, 0x05 }); e.rip (&count [1]);       // lock add [steps],rax
  e.bytes ({ 0xF0, 0x48, 0xFF, 0x05 }); e.rip (&count [0]);       // lock inc qword ptr [calls]
  e.bytes ({ 0x58, 0x9D });                                       // pop rax | popfq
  e.bind8 (over);
  e.jmp   (stub);

  rate_probe_sites.push_back ({ &group, kind, site, block, block [1], count });

  return block;
}

void
InstallRateFixes (void)
{
  if (frametime_site == nullptr)
  {
    SK_LOGi0 (L"Frame-rate fixes: the frame time getter was not found");
    return;
  }

  uint8_t* timer  = DecodeRipTarget (frametime_site,     3, 7);
  uint8_t* getter = DecodeRipTarget (frametime_site + 7, 1, 5);

  auto* mem =
    AllocNear (reinterpret_cast <uintptr_t> (frametime_site), rate_mem_size);

  if (mem == nullptr)
  {
    SK_LOGi0 (L"Frame-rate fixes: could not allocate memory near the executable!");
    return;
  }

  rate = reinterpret_cast <rate_data_s *> (mem);
  *rate = { };

  rate_probe_ui  = reinterpret_cast <volatile uint32_t *> (mem + rate_mem_size - 16);
  *rate_probe_ui = 65536;

  rate->step     = 1.0f;
  rate->step256  = 256;
  rate->step_q16 = 65536;
  rate->lcg      = static_cast <uint32_t> (SK_QueryPerf ().QuadPart);
  rate->one      = 1.0f;
  rate->x256     = 256.0f;
  rate->x65536   = 65536.0f;
  rate->x60      = 60.0f;
  rate->frame_eps  = 0.001f;
  rate->step_whole = 0.95f;
  rate->step_min = 0.01f;
  rate->step_max = 4.0f;
  rate->enabled  = rate_wanted ? 1 : 0;
  rate->ui_tick  = 1;

  emitter_s e;
            e.p = mem + 64;

  FindRateSlots ();

  rate_step_fn = BuildRateStep (e, timer, getter);

  // A group's jumps, written once all of its stubs are built
  struct jump_s { uint8_t* site; uint8_t* stub; size_t len; };
  std::vector <jump_s> jumps;

  auto finish = [&](rate_group_s& group, bool ok)
  {
    ++rate_total;

    if (ok)
    {
      for (auto& j : jumps)
        WriteJump (j.site, j.stub, j.len);

      group.installed = true;
      ++rate_groups;
    }

    SK_LOGi0 (L"Frame-rate fix %-44hs: %hs", group.name, ok ? "installed" : "not found");
    jumps.clear ();
  };

  auto all = [](std::initializer_list <const std::vector <uint8_t *>*> lists)
  {
    for (auto* l : lists) if (l->empty ()) return false;
    return true;
  };

  // Hacking minigame.  The ship and enemies move pos += direction x speed every frame,
  //   speed per frame at +128D8 (ship) / +36AC (enemies, 11 copies of the move by behaviour,
  //     plus a route follow where the new speed is still in xmm2); moving walls turn 3
  //       degrees per frame around their center; enemy fire waits a cooldown that counts
  //         down by 1.0 per frame (+D4C, four copies of the AI step).
  {
    auto ship1  = FindAll ("Hacking ship move",         "F3 0F 10 97 D8 28 01 00 48 8D 54 24 70 48 8D 4D A0", 0);
    auto ship2  = FindAll ("Hacking ship move (alt.)",  "F3 0F 10 97 D8 28 01 00 48 8D 55 80 48 8D 4D A0", 0);
    auto enemy1 = FindAll ("Hacking enemy move (rdi)",  "F3 0F 10 97 AC 36 00 00 48 8D", 0, 9);
    auto enemy2 = FindAll ("Hacking enemy move (rbx)",  "F3 0F 10 93 AC 36 00 00 48 8D", 0, 2);
    auto route  = FindAll ("Hacking enemy route",       "F3 0F 11 93 AC 36 00 00 F3 0F 10 9B E0 36 00 00", 8);
    auto wall   = FindAll ("Hacking wall turn",         "48 8D 57 50 48 8D 4D B0 E8 ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 B0 48 8D 4D B0 E8", 13);
    auto shot   = FindAll ("Hacking enemy fire",        "F3 0F 10 83 4C 0D 00 00 0F 2F C6 76 ?? F3 0F 5C 05", 13, 4);

    bool ok = all ({ &ship1, &ship2, &enemy1, &enemy2, &route, &wall, &shot });

    for (auto* s : shot) ok = ok && ReadRipFloat (s, 4, 8) == 1.0f;

    if (ok)
    {
      for (auto* s : ship1)  jumps.push_back ({ s, BuildRateLoadScale (e, s, 8, 2), 8 });
      for (auto* s : ship2)  jumps.push_back ({ s, BuildRateLoadScale (e, s, 8, 2), 8 });
      for (auto* s : enemy1) jumps.push_back ({ s, BuildRateLoadScale (e, s, 8, 2), 8 });
      for (auto* s : enemy2) jumps.push_back ({ s, BuildRateLoadScale (e, s, 8, 2), 8 });
      for (auto* s : route)  jumps.push_back ({ s, BuildRateLoadScale (e, s, 8, 2), 8 }); // movss xmm3,[rbx+36E0h] | xmm2 (speed) *= step
      for (auto* s : wall)   jumps.push_back ({ s, BuildRateRipScale  (e, s,    2), 8 });
      for (auto* s : shot)   jumps.push_back ({ s, BuildRateAddStep   (e, s, 0, 8, 0, true), 8 });
    }

    finish (rate_hacking, ok);
  }

  // Hacking enemies that fly a pattern instead of moving at a speed (+36AC stays 0, so the
  //   moves above never run for them).  All in one function, every frame:
  //
  //   * Figure-8: two phases step pi/100 and 2pi/100 (wrapping at 2pi), and the position
  //       moves by f(phase) x 0.1 along each axis.  Measured: one loop every 0.55 s at
  //         345 FPS instead of 3.3 s.
  //   * Back-and-forth sway: one phase of pi/100, the same move x 0.1 x amplitude.
  //   * Spin: the heading turns by a rate in degrees per frame.
  //
  //  The phase steps (addss xmm6,[rip]) add pi/100 x step, the 0.1 move factors
  //    (mulss xmm0,[rip]) and the spin's degrees-to-radians factor are multiplied by step.
  {
    auto eight1 = FindAll ("Hacking figure-8 (1st axis)", "E8 ?? ?? ?? ?? F3 0F 58 35 ?? ?? ?? ?? F3 0F 59 05 ?? ?? ?? ?? F3 0F 10 3D", 5);
    auto eight2 = FindAll ("Hacking figure-8 (2nd axis)", "E8 ?? ?? ?? ?? F3 0F 58 35 ?? ?? ?? ?? F3 0F 59 05 ?? ?? ?? ?? 0F 2F F7", 5);
    auto sway   = FindAll ("Hacking sway",                "E8 ?? ?? ?? ?? F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 35 ?? ?? ?? ?? F3 0F 59 87 80 37 00 00", 5);
    auto spin   = FindAll ("Hacking spin",                "F3 0F 10 87 04 15 00 00 F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 87 14 37 00 00", 8);

    bool ok = all ({ &eight1, &eight2, &sway, &spin });

    constexpr float pi = 3.14159265f;

    // A constant that is not what was measured means the code is not what it was
    auto near_to = [](float v, float want) { return v > want * 0.999f && v < want * 1.001f; };

    if (ok)
    {
      ok = near_to (ReadRipFloat (eight1 [0],      4, 8), pi / 100.0f)  && // addss xmm6,[phase step]
           near_to (ReadRipFloat (eight1 [0] +  8, 4, 8), 0.1f)         && // mulss xmm0,[0.1]
           near_to (ReadRipFloat (eight2 [0],      4, 8), pi /  50.0f)  &&
           near_to (ReadRipFloat (eight2 [0] +  8, 4, 8), 0.1f)         &&
           near_to (ReadRipFloat (sway   [0],      4, 8), 0.1f)         && // mulss xmm0,[0.1]
           near_to (ReadRipFloat (sway   [0] +  8, 4, 8), pi / 100.0f)  && // addss xmm6,[phase step]
           near_to (ReadRipFloat (spin   [0],      4, 8), pi / 180.0f);
    }

    if (ok)
    {
      jumps.push_back ({ eight1 [0],     BuildRateAddScaledRip (e, eight1 [0]),        8 });
      jumps.push_back ({ eight1 [0] + 8, BuildRateRipScale     (e, eight1 [0] + 8, 0), 8 });
      jumps.push_back ({ eight2 [0],     BuildRateAddScaledRip (e, eight2 [0]),        8 });
      jumps.push_back ({ eight2 [0] + 8, BuildRateRipScale     (e, eight2 [0] + 8, 0), 8 });
      jumps.push_back ({ sway   [0],     BuildRateRipScale     (e, sway   [0],     0), 8 });
      jumps.push_back ({ sway   [0] + 8, BuildRateAddScaledRip (e, sway   [0] + 8),    8 });
      jumps.push_back ({ spin   [0],     BuildRateRipScale     (e, spin   [0],     0), 8 }); // cmp's flags (je below) are kept
    }

    finish (rate_hackpath, ok);
  }

  // Hacking enemies' guns (the cores' attacks).  Small state machines: armed for a window [+3734], a pause
  //   [+373C], a cooldown [+36F8] between shots, a second to wind up [+5A24], one time per arm of a spiral
  //     (exe+6ca3e0), and every change of state is on a frame of its own.  At 60 FPS each of these takes
  //       whole frames, and one more where rounding leaves a hair over 0: 0.1 s is 7 of them, 0.117 s.
  //         At 120 FPS that was 0.108 s: more shots in a burst, and the pauses did not fit either
  //           (0.625-0.633 s from volley to volley instead of 0.617).
  //
  //   So above 60 FPS all of it only runs on frames that start a 60 FPS frame, with the time of one
  //     (BuildRateBeatTime), while what the same functions move and aim (exe+6ca140, exe+6c8020, the
  //       turning core parts) still runs on every frame:
  //
  //     exe+6c7640  core 1: the window and the pause, then, after the turning and the aiming, the gun
  //     exe+6c7870  core 2: states 0-2 (3 and 4 tilt its parts, over 60 frames)
  //     exe+6c7dd0  core 3: the pause (state 0), then exe+6c9260: the window (state 1), and by the attack
  //                   its movement (exe+6c8020) and guns (exe+6c8650, exe+6b81a0)
  //     exe+6c7ec0  the other cores: all but the aiming
  //     exe+6ca3e0  the spiral's arms, called by the aiming
  {
    auto window1 = FindAll ("Hacking gun time (window 1)",   "E8 ?? ?? ?? ?? F3 0F 10 8B 34 37 00 00 0F 2F CE",       0, 2);
    auto window2 = FindAll ("Hacking gun time (window 2)",   "E8 ?? ?? ?? ?? F3 0F 10 8B 34 37 00 00 33 C0 0F 2F CE", 0);
    auto window3 = FindAll ("Hacking gun time (window 3)",   "E8 ?? ?? ?? ?? F3 0F 10 8B 34 37 00 00 33 C9 0F 2F CE", 0);
    auto pause   = FindAll ("Hacking gun time (pause)",      "E8 ?? ?? ?? ?? F3 0F 10 8B 3C 37 00 00",                0, 4);
    auto cool1   = FindAll ("Hacking gun time (cooldown 1)", "E8 ?? ?? ?? ?? F3 0F 10 8B F8 36 00 00 F3 0F 5C C8",    0, 4);
    auto cool2   = FindAll ("Hacking gun time (cooldown 2)", "E8 ?? ?? ?? ?? F3 0F 10 8E F8 36 00 00 F3 0F 5C C8",    0);
    auto wind1   = FindAll ("Hacking gun time (wind-up 1)",  "E8 ?? ?? ?? ?? F3 0F 10 8B 24 5A 00 00 F3 0F 5C C8",    0);
    auto wind2   = FindAll ("Hacking gun time (wind-up 2)",  "E8 ?? ?? ?? ?? F3 0F 10 8E 24 5A 00 00 F3 0F 5C C8",    0);
    auto arms    = FindAll ("Hacking gun time (arms)",       "48 8B CF E8 ?? ?? ?? ?? F3 0F 10 4C 1E 04 F3 0F 5C C8 0F 2F", 3);

    auto core1   = FindAll ("Hacking core 1",         "8B 81 E8 3F 00 00 48 89 7C 24 40 0F 29 74 24 20", 0);
    auto core1b  = FindAll ("Hacking core 1 (gun)",   "48 8B CB E8 ?? ?? ?? ?? F3 0F 10 8B F8 36 00 00 0F 2F CE 48 8B 7C 24 40", 8);
    auto core2   = FindAll ("Hacking core 2",         "48 8B D9 8B 89 AC 5A 00 00 85 C9 0F 84", 3);
    auto core3   = FindAll ("Hacking core 3",         "48 8B D9 8B 89 F8 59 00 00 85 C9",       3);
    auto core3b  = FindAll ("Hacking core 3 (guns)",  "0F 29 74 24 20 8B 89 FC 59 00 00 0F 57 F6", 5);
    auto others  = FindAll ("Hacking core, others",   "40 53 48 83 EC 30 83 B9 E8 36 00 00 00 48 8B D9 0F 84 ?? ?? ?? ?? 83 B9 F4 36 00 00 00", 0);
    auto rows    = FindAll ("Hacking core gun rows",  "40 53 48 81 EC C0 00 00 00 48 8B D9 0F 29 B4 24 B0 00 00 00 8B 89 04 5A 00 00", 0);
    auto fan     = FindAll ("Hacking core gun fan",   "40 56 48 81 EC A0 00 00 00 48 8B F1 44 0F 29 44 24 60 8B 89 04 5A 00 00", 0);
    auto spiral  = FindAll ("Hacking core gun arms",  "48 8B C4 57 48 81 EC A0 00 00 00 83 B9 F4 36 00 00 00 48 8B F9", 0);

    // The first 'code' after 'from', at most 'most' bytes on
    auto ahead = [](uint8_t* from, std::initializer_list <uint8_t> code, size_t most) -> uint8_t*
    {
      for (uint8_t* p = from; p < from + most; ++p)
        if (std::equal (code.begin (), code.end (), p))
          return p;

      return nullptr;
    };

    bool ok = all ({ &window1, &window2, &window3, &pause, &cool1, &cool2, &wind1, &wind2, &arms,
                     &core1, &core1b, &core2, &core3, &core3b, &others, &rows, &fan, &spiral });

    if (ok)
    {
      uint8_t *aim   = DecodeRipTarget (core1b [0] - 5, 1, 5),                                            // exe+6ca140
              *exit1 = ahead (core1b [0], { 0x0F, 0x28, 0x74, 0x24, 0x20, 0x48, 0x83, 0xC4, 0x30, 0x5B, 0xC3 }, 0x90),
              *exit2 = ahead (core2  [0], { 0x48, 0x83, 0xC4, 0x30, 0x5F, 0x5D, 0x5B, 0xC3 }, 0x180),     // add rsp,30h | pop ... | ret
              *exit3 = ahead (core3  [0], { 0x48, 0x83, 0xC4, 0x30, 0x5B, 0xC3 }, 0x120),
              *exit4 = ahead (core3b [0], { 0x0F, 0x28, 0x74, 0x24, 0x20, 0x48, 0x83, 0xC4, 0x30, 0x5B, 0xC3 }, 0x280),
              *guns  = ahead (core3b [0], { 0x8B, 0x8B, 0x08, 0x5A, 0x00, 0x00, 0x85, 0xC9 }, 0x40);      // which attack: exe+6c9284

      ok = exit1 != nullptr && exit2 != nullptr && exit3 != nullptr && exit4 != nullptr && guns != nullptr;

      if (ok)
      {
        for (auto* list : { &window1, &window2, &window3, &pause, &cool1, &cool2, &wind1, &wind2, &arms })
          for (auto* s : *list)
            jumps.push_back ({ s, BuildRateBeatTime (e, s), 5 });

        // What runs on the other frames, in place of 'len' bytes at 'site'
        auto gate = [&](uint8_t* site, size_t len, uint8_t* between)
        {
          jumps.push_back ({ site, BuildRateUiTickGate (e, site, len, between), len });
        };

        auto cmp_rbx = [&](int32_t disp, uint8_t value)                // cmp dword [rbx+disp],value
        {
          e.bytes ({ 0x83, 0xBB }); e.i32 (disp); e.bytes ({ value });
        };

        uint8_t* between = e.p;                                        // mov eax,-1: neither state 0 nor 3
        e.bytes ({ 0xB8, 0xFF, 0xFF, 0xFF, 0xFF });
        e.jmp   (core1 [0] + 6);
        gate    (core1 [0], 6, between);

        between = e.p;                                                 // mov rdi,[rsp+40h], and done
        e.bytes ({ 0x48, 0x8B, 0x7C, 0x24, 0x40 });
        e.jmp   (exit1);
        gate    (core1b [0], 8, between);

        between = e.p;
        cmp_rbx (0x5AAC, 2);
        e.jcc   (0x6, exit2);                                          // jbe
        CopyCode (e, core2 [0], 6);                                    // mov ecx,[rcx+5AACh]
        e.jmp   (core2 [0] + 6);
        gate    (core2 [0], 6, between);

        between = e.p;
        cmp_rbx (0x59F8, 0);
        e.jcc   (cc_e, exit3);
        CopyCode (e, core3 [0], 6);                                    // mov ecx,[rcx+59F8h]
        e.jmp   (core3 [0] + 6);
        gate    (core3 [0], 6, between);

        between = e.p;
        cmp_rbx (0x59FC, 0);
        e.jcc   (cc_e, exit4);
        e.jmp   (guns);
        gate    (core3b [0], 6, between);

        uint8_t* done = e.p;
        e.bytes ({ 0xC3 });                                            // ret
        gate    (rows   [0],  9, done);
        gate    (fan    [0],  9, done);
        gate    (spiral [0], 11, done);

        between = e.p;
        e.bytes ({ 0x83, 0xB9, 0xE8, 0x36, 0x00, 0x00, 0x00 });        // cmp dword [rcx+36E8h],0
        e.jcc   (cc_e, done);
        e.jmp   (aim);
        gate    (others [0], 6, between);
      }
    }

    finish (rate_hackfire, ok);
  }

  // The ship's gun, in the hacking games and in Ending E: while its cooldown [+128E8] is over 0 it counts
  //   down, and at 0 a held button fires on the same frame.  0.1 s, so 7 frames at 60 FPS: a shot every
  //     0.117 s, but every 0.108 s at 120 FPS (measured in 40 of the hacking games).  It counts on the
  //       frames that start a 60 FPS frame.
  {
    auto hacking = FindAll ("Hacking ship gun time", "48 8B C8 E8 ?? ?? ?? ?? F3 41 0F 59 C6 F3 0F 10 8F E8 28 01 00", 3);
    auto ending  = FindAll ("Ending E ship gun time", "48 8B C8 E8 ?? ?? ?? ?? F3 0F 10 8F E8 28 01 00 F3 41 0F 59 C6", 3);

    const bool ok = all ({ &hacking, &ending });

    if (ok)
      for (auto* s : { hacking [0], ending [0] })
        jumps.push_back ({ s, BuildRateBeatTime (e, s), 5 });

    finish (rate_shipgun, ok);
  }

  // Two enemy guns whose interval is a value of the enemy (or of the scene), not one in the code: the
  //   flyers' (Em0030, exe+6c68e0): the time a burst or the pause after it takes [+2AFBC / +2AFD4] and the
  //     gap between shots [+2AFC8], and Em3000's (exe+6d7810, +2C484, every 1/3 s).  0.2 s is 13 frames at
  //       60 FPS, 0.217 s, but was 0.200 at 120 FPS: 8 % too fast.  Their time counts on the frames that
  //         start a 60 FPS frame, as the hacking guns' does.  0.25 s: 0.267 s, not 0.252.
  {
    auto burst = FindAll ("Em0030 gun time (burst, pause)", "E8 ?? ?? ?? ?? 0F 28 D0 85 DB 74 ?? F3 0F 10 8F BC AF 02 00", 0);
    auto shot  = FindAll ("Em0030 gun time (shots)",        "E8 ?? ?? ?? ?? F3 0F 10 8F C8 AF 02 00 0F 2F CF",             0);
    auto opera = FindAll ("Em3000 gun time (shots)",        "E8 ?? ?? ?? ?? F3 0F 10 8F 84 C4 02 00",                      0);

    const bool ok = all ({ &burst, &shot, &opera });

    if (ok)
      for (auto* s : { burst [0], shot [0], opera [0] })
        jumps.push_back ({ s, BuildRateBeatTime (e, s), 5 });

    finish (rate_flyergun, ok);
  }

  // The flight unit's gun in its two forms (exe+4C5E50 [+16C30], exe+5285B0 [+16C30]), and two guns of
  //   the player built the same way (exe+517030 [+12B74], exe+517370 [+12B70]), which were not seen in
  //     use.  A shot sets the time to [+15D74] frames, always 2, and the next one comes on the frame after
  //       it is out, so every 3 frames at 60 FPS: 50 ms.  Measured: 50 ms at 60 FPS, 38 to 42 ms at 190
  //         to 280.  The whole of it, the counting and the shot, runs on the frames that start a 60 FPS one.
  {
    auto form1 = FindAll ("Flight unit gun (1)", "0F 2F BB 30 6C 01 00 73 ?? 48 8B 8B 10 06 00 00", 0);
    auto form2 = FindAll ("Flight unit gun (2)", "0F 2F BF 30 6C 01 00 73 ?? 48 8B 8F 10 06 00 00", 0);
    auto left  = FindAll ("Player gun (+12B74)", "0F 2F B1 74 2B 01 00 73 ?? 48 8B 89 10 06 00 00", 0);
    auto right = FindAll ("Player gun (+12B70)", "0F 2F B1 70 2B 01 00 73 ?? 48 8B 89 10 06 00 00", 0);

    bool ok = all ({ &form1, &form2, &left, &right });

    // comiss 0,[time] | jae shoot | ... | +26h call <frame time> | ... | +47h jmp <end>
    if (ok)
      for (auto* s : { form1 [0], form2 [0], left [0], right [0] })
        ok = ok && s [0x26] == 0xE8 && s [0x47] == 0xE9;

    if (ok)
      for (auto* s : { form1 [0], form2 [0], left [0], right [0] })
      {
        jumps.push_back ({ s,        BuildRateUiTickGate (e, s, 7, DecodeRipTarget (s + 0x47, 1, 5)), 7 });
        jumps.push_back ({ s + 0x26, BuildRateBeatTime   (e, s + 0x26),                               5 });
      }

    finish (rate_flightgun, ok);
  }

  // Hacking core parts (update exe+6c7640): two parts turn by [+1504] degrees every frame,
  //   [part+84] += [+1504] x pi/180.  The rbx twin of the spin above.  The degrees-to-radians
  //     factor (mulss xmm0,[rip]) is multiplied by step.
  {
    auto spin = FindAll ("Hacking core part spin", "F3 0F 10 83 04 15 00 00 F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 81 84 00 00 00", 8, 2);

    bool ok = all ({ &spin });

    for (auto* s : spin)
      ok = ok && ReadRipFloat (s, 4, 8) > 0.01745f && ReadRipFloat (s, 4, 8) < 0.01746f;

    if (ok)
      for (auto* s : spin) jumps.push_back ({ s, BuildRateRipScale (e, s, 0), 8 });

    finish (rate_hackspin, ok);
  }

  // Player ship (Pl0000 in its flight form, the Ending E credits shooter): the same
  //   pos += direction x speed every frame as the hacking ship, speed at +128D8, in a
  //     function of its own (the hacking ship's signatures differ in one byte).
  {
    auto move = FindAll ("Player ship move", "F3 0F 10 97 D8 28 01 00 48 8D 54 24 70 48 8D 4D 80", 0);

    const bool ok = all ({ &move });

    if (ok)
      jumps.push_back ({ move [0], BuildRateLoadScale (e, move [0], 8, 2), 8 });

    finish (rate_plship, ok);
  }

  // Ship push (knockback; hacking ship and Ending E ship): while strength [+12A60] > 0.01,
  //   pos += normalize (dir [+12A50]) x strength, then strength *= 0.9, both every frame.
  //     Move by strength x step, and decay so the total push distance stays the same.
  {
    auto push  = FindAll ("Ship push move",  "F3 0F 10 93 60 2A 01 00 48 8D 54 24 20 48 8D 4C 24 30", 0);
    auto decay = FindAll ("Ship push decay", "F3 0F 10 83 60 2A 01 00 0F 5A C0 F2 0F 59 05", 0xB);

    const bool ok = all ({ &push, &decay });

    if (ok)
    {
      jumps.push_back ({ push  [0], BuildRateLoadScale   (e, push  [0], 8, 2), 8 });
      jumps.push_back ({ decay [0], BuildRateDecayDouble (e, decay [0]),       8 });
    }

    finish (rate_shippush, ok);
  }

  // Hacking enemy push (knockback, exe+573c40): the enemy twin of the ship push above, with
  //   the strength at +D88.  pos += normalize (dir) x strength, then strength *= 0.9, every
  //     frame.  Move by strength x step, and decay so the total distance stays the same.
  {
    auto push  = FindAll ("Hacking enemy push move",  "F3 0F 10 93 88 0D 00 00 48 8D 54 24 20 48 8D 4C 24 30", 0);
    auto decay = FindAll ("Hacking enemy push decay", "F3 0F 10 83 88 0D 00 00 0F 5A C0 F2 0F 59 05", 0xB);

    const bool ok = all ({ &push, &decay });

    if (ok)
    {
      jumps.push_back ({ push  [0], BuildRateLoadScale   (e, push  [0], 8, 2), 8 });
      jumps.push_back ({ decay [0], BuildRateDecayDouble (e, decay [0]),       8 });
    }

    finish (rate_hackpush, ok);
  }

  // Hacking enemy homing turn (AI states around exe+6d9f00-6dd100): the move direction
  //   +36B0 = lerp (+36B0, toward target, [+1448]) once per frame.  The factor is chase-
  //     corrected, so the turn takes the same time at any frame rate.
  {
    auto lerp1 = FindAll ("Hacking enemy homing (1)", "F3 0F 10 9F 48 14 00 00 4C 8D 44 24 30 F3 0F 10 35", 0);
    auto lerp2 = FindAll ("Hacking enemy homing (2)", "F3 0F 10 9F 48 14 00 00 4C 8D 45 E7 48 8D 97 B0 36 00 00 48 8D 8F B0 36 00 00 E8", 0);
    auto lerp3 = FindAll ("Hacking enemy homing (3)", "F3 0F 10 9B 48 14 00 00 48 8D 8B B0 36 00 00 F3 0F 10 B3 50 14 00 00 4C 8D 44 24 40 48 8B D1 E8", 0);

    const bool ok = all ({ &lerp1, &lerp2, &lerp3 });

    if (ok)
    {
      uint8_t* chase = BuildRateChase (e);

      for (auto* s : { lerp1 [0], lerp2 [0], lerp3 [0] })        // movss xmm3,[reg+1448h]
        jumps.push_back ({ s, BuildRateChaseAfter (e, chase, s, 8, { 3 }), 8 });
    }

    finish (rate_hackhoming, ok);
  }

  // Hacking enemy speed ease (same AI states): speed = cur + (target - cur) x [+1454] once
  //   per frame, as mulss xmmN,[reg+1454h] | addss xmmN,xmm0.  The factor is chase-corrected.
  {
    auto ease  = FindAll ("Hacking enemy speed ease",        "F3 0F 59 ?? 54 14 00 00 F3 0F 58",          0, 7);
    auto ease8 = FindAll ("Hacking enemy speed ease (xmm8)", "F3 44 0F 59 87 54 14 00 00 F3 44 0F 58 C0", 0, 3);

    bool ok = all ({ &ease, &ease8 });

    if (ok)
    {
      uint8_t* chase = BuildRateChase (e);

      std::vector <std::pair <uint8_t*, uint8_t*>> stubs;

      for (auto* list : { &ease, &ease8 })
        for (auto* s : *list)
          stubs.push_back ({ s, BuildRateChaseMulMem (e, chase, s) });

      for (auto& [s, stub] : stubs)
        ok = ok && stub != nullptr;

      if (ok)
        for (auto& [s, stub] : stubs)
          jumps.push_back ({ s, stub, static_cast <size_t> ((s [1] & 0xF0) == 0x40 ? 9 : 8) });
    }

    finish (rate_hackease, ok);
  }

  // Character push-apart (exe+7C64E0, every pair of overlapping bodies): both are moved apart by
  //   overlap x max (0.2, [a+260h], [b+260h]) once per frame, so the overlap closes faster at
  //     high frame rates.  Seen in the hacking games: two enemies pinning the ship against a wall
  //       shove it back and forth at 120 FPS (3-6x the path of 60 FPS); with the factor
  //         chase-corrected the path matches 60 FPS.  maxss xmm6,[rbx+260h] -> then chase (xmm6).
  {
    auto pair = FindAll ("Character push-apart",
                         "F3 0F 10 B7 60 02 00 00 48 8D 55 C7 F3 0F 5F F0 48 8D 4D C7 F3 0F 5F B3 60 02 00 00", 20);

    const bool ok = all ({ &pair });

    if (ok)
      jumps.push_back ({ pair [0], BuildRateChaseAfter (e, BuildRateChase (e), pair [0], 8, { 6 }), 8 });

    finish (rate_pushapart, ok);
  }

  // Camera transition ramps (cCameraGame, static at exe+1020bb0; one function per camera mode,
  //   picked by [+390] in exe+721df0): the follow rate [+39C] rises by a constant every frame
  //     (0.0002 .. 0.02, capped at 0.1 or 1.0), so a mode change settles twice as fast at
  //       120 FPS.  The constant is scaled by step.  28 sites load [+39C] and add a rip
  //         constant at once; the load-and-add with a register (exe+731918) is left alone.
  //   Mode 10 (exe+736a80) adds later, and also eases [+3B0] toward 6.5 by 0.05 every frame
  //     (chase-corrected); exe+737218 adds after storing [+210].
  {
    auto ramp   = FindAll ("Camera ramp",            "F3 0F 10 ?? 9C 03 00 00 F3 0F 58 ?? ?? ?? ?? ??", 8, 29);
    auto ramp10 = FindAll ("Camera ramp (mode 10)",  "F3 0F 58 05 ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? 0F 2F C2 F3 0F 11 83 9C 03 00 00", 0);
    auto ramp2  = FindAll ("Camera ramp (after +210)", "F3 41 0F 11 86 10 02 00 00 F3 0F 58 05", 9);
    auto ease10 = FindAll ("Camera ease (mode 10)",  "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8B B0 03 00 00 F3 0F 11 93 10 02 00 00", 0);

    bool ok = all ({ &ramp, &ramp10, &ramp2, &ease10 });

    if (ok)
    {
      std::vector <std::pair <uint8_t*, uint8_t*>> stubs;

      for (auto* s : ramp)
        if (uint8_t* stub = BuildRateAddScaledRipAny (e, s))       // skips the register add
          stubs.push_back ({ s, stub });

      for (auto* s : { ramp10 [0], ramp2 [0] })
        stubs.push_back ({ s, BuildRateAddScaledRipAny (e, s) });

      ok = stubs.size () == 30;

      for (auto& [s, stub] : stubs)
        ok = ok && stub != nullptr;

      if (ok)
      {
        for (auto& [s, stub] : stubs)
          jumps.push_back ({ s, stub, 8 });

        uint8_t* chase = BuildRateChase (e);
        jumps.push_back ({ ease10 [0], BuildRateChaseMul (e, chase, ease10 [0], 8, 1), 8 });
      }
    }

    finish (rate_camramp, ok);
  }

  // Water surfaces: UV offsets += numerator / period (in frames) every frame, 8 in one block
  //   and 10 in another (prologue ocean); the period loads are divided by the step instead.
  {
    auto period = FindAll ("Water UV period", "F3 0F 10 8E ?? 01 00 00 41 0F 2E C9", 0, 18);

    const bool ok = all ({ &period });

    if (ok)
      for (auto* s : period) jumps.push_back ({ s, BuildRateLoadDivide (e, s, 8, 1), 8 });

    finish (rate_water, ok);
  }

  // Et0005 (flyers high in the sky): turn rate += accel, heading += turn rate, orbit rotated by
  //   the turn rate and its center += drift every frame, and two random maneuver rolls per frame.
  {
    auto turn    = FindAll ("Et0005 turn accel",   "F3 0F 10 8F 60 08 00 00 F3 0F 58 8F 6C 08 00 00 0F 28 C1", 8);
    auto drift   = FindAll ("Et0005 center drift", "48 8D 97 50 08 00 00 48 8D 8F 50 08 00 00 E8 ?? ?? ?? ?? F3 0F 10 8F 40 08 00 00", 14);
    auto roll1   = FindAll ("Et0005 roll (trunc)", "F3 0F 5C C1 F3 0F 2C C0 85 C0 75 27 83 BF 90 05 00 00 03", 4);
    // call rand (Steam), or call [rand] imported from the C runtime (Microsoft Store)
    auto roll2   = FindAll ("Et0005 roll (rand)",  "E9 08 01 00 00 E8 ?? ?? ?? ?? 44 8B C0 B8 1F 85 EB 51", 5);
    if (roll2.empty ())
         roll2   = FindAll ("Et0005 roll (rand, imported)", "E9 09 01 00 00 FF 15 ?? ?? ?? ?? 44 8B C0 B8 1F 85 EB 51", 5);
    auto heading = FindAll ("Et0005 heading",      "F3 0F 58 87 64 08 00 00 E8", 0);
    auto orbit   = FindAll ("Et0005 orbit angle",  "F3 0F 10 97 60 08 00 00 48 8D 97 90 08 00 00", 0);

    bool ok = all ({ &turn, &drift, &roll1, &roll2, &heading, &orbit });

    // The drift's call must be the plain vec4 add: movups xmm0,[rdx] | addps xmm0,[r8] | movups [rcx],xmm0 | ret
    static constexpr uint8_t vec_add [] = { 0x0F, 0x10, 0x02, 0x41, 0x0F, 0x58, 0x00, 0x0F, 0x11, 0x01, 0xC3 };
    ok = ok && memcmp (DecodeRipTarget (drift [0], 1, 5), vec_add, sizeof (vec_add)) == 0;

    if (ok)
    {
      jumps.push_back ({ turn    [0], BuildRateAddScaledMem (e, turn    [0]),       8 });
      jumps.push_back ({ drift   [0], BuildRateVecAdd       (e, drift   [0]),       5 });
      jumps.push_back ({ roll1   [0], BuildRateGateTest     (e, roll1   [0]),       6 });
      jumps.push_back ({ roll2   [0], BuildRateGateCall     (e, roll2   [0]),
                                      roll2 [0][0] == 0xFF ? 6u : 5u });
      jumps.push_back ({ heading [0], BuildRateScaleThenAdd (e, heading [0], 8, 0), 8 });
      jumps.push_back ({ orbit   [0], BuildRateLoadScale    (e, orbit   [0], 8, 2), 8 });
    }

    finish (rate_flyers, ok);
  }

  // Camera snap after a reset (cCameraGame, e.g. when a level finishes loading): [+20C] = 4,
  //   counted down once per frame (exe+73df27).  While it is above 0 the camera turns at
  //     full rate, but each frame's turn is still capped at max speed x step, so at 120 FPS
  //       the 4 frames only turn it half way; the rest eases in slowly ([+39C] ramp).  In
  //         6-5 the side-view camera faded in from the wrong spot.  Count 4 frames' time.
  //   11 more sites store to the static camera's counter directly (4, 15 and 60 frames; the
  //     Bunker's transporter uses 15).  The counter is found through a store of r15d (left
  //       alone, it clears it) right after lea rcx,[camera]; all three exes have 11 sites.
  {
    auto snap   = FindAll ("Camera snap frames",  "C7 83 0C 02 00 00 04 00 00 00", 0, 3);
    auto anchor = FindAll ("Camera snap counter", "48 8D 0D ?? ?? ?? ?? 44 89 3D ?? ?? ?? ?? E8", 7);

    bool ok = all ({ &snap, &anchor });

    std::vector <uint8_t *> statics;

    if (ok)
    {
      uint8_t* counter = DecodeRipTarget (anchor [0],     3, 7);
      uint8_t* camera  = DecodeRipTarget (anchor [0] - 7, 3, 7);

      ok = counter == camera + 0x20C;

      std::vector <uint8_t> bytes, mask;

      if (ok && ParsePattern ("C7 05 ?? ?? ?? ?? ?? ?? 00 00", bytes, mask))
      {
        for ( uint8_t* p = ScanCode (bytes, mask);
                       p != nullptr;
                       p = ScanCode (bytes, mask, p + 1) )
        {
          int32_t frames;
          memcpy (&frames, p + 6, 4);

          if (DecodeRipTarget (p, 2, 10) == counter && frames > 0)
            statics.push_back (p);
        }
      }

      if (statics.size () != 11)
      {
        SK_LOGi0 (L"Camera snap counter: %zu static stores, expected 11", statics.size ());
        ok = false;
      }
    }

    if (ok)
    {
      for (auto* s : snap)    // mov dword ptr [rbx+20Ch],4
        jumps.push_back ({ s, BuildRateFramesCeilRbx (e, s), 10 });

      for (auto* s : statics) // mov dword ptr [camera+20Ch],n
        jumps.push_back ({ s, BuildRateFramesCeilRip (e, s), 10 });
    }

    finish (rate_camsnap, ok);
  }

  // Em4000 laser attack (state C2h, exe+53A9F0): a 120-frame wait before it starts (+275DC) and
  //   a 60-frame wait before the sweep (+275E0) count frames; the effect spin +275BC += 100 or
  //     200 every frame; the sweep angle +275D8 eases toward 10 by 0.004 x the rest per frame
  //       while charging, then falls by 0.002 x angle + 0.02 per frame while firing.  The charge
  //         (3 s) and the beam (6 s) are timed, so at 120 FPS the wait was half as long and the
  //           sweep covered almost twice the angle (7.0 and -6.0 vs 3.8 and -3.3 at 60 FPS).
  //             Waits become ceil (n / step) frames, the per-frame amounts are scaled by step.
  {
    auto wait1 = FindAll ("Em4000 laser wait",           "C7 87 DC 75 02 00 78 00 00 00", 0);
    auto wait2 = FindAll ("Em4000 laser sweep wait",     "C7 87 E0 75 02 00 3C 00 00 00", 0);
    auto spin  = FindAll ("Em4000 laser spin",           "F3 0F 10 87 C4 75 02 00 48 8D ?? 30 F3 0F 58 87 BC 75 02 00", 0, 2);
    auto ease1 = FindAll ("Em4000 laser sweep (charge)", "F3 0F 5C C8 F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C9 F3 0F 58 C8 F3 0F 11 8F D8 75 02 00", 4);
    auto ease2 = FindAll ("Em4000 laser sweep (beam)",   "F3 0F 58 05 ?? ?? ?? ?? F3 0F 5C C8 F3 0F 11 8F D8 75 02 00", 0);

    const bool ok = all ({ &wait1, &wait2, &spin, &ease1, &ease2 });

    if (ok)
    {
      jumps.push_back ({ wait1 [0], BuildRateFramesCeilRbx (e, wait1 [0]), 10 }); // mov dword [rdi+275DCh],78h
      jumps.push_back ({ wait2 [0], BuildRateFramesCeilRbx (e, wait2 [0]), 10 }); // mov dword [rdi+275E0h],3Ch
      for (auto* s : spin)                                                        // movss xmm0,[rdi+275C4h] | * step
        jumps.push_back ({ s, BuildRateLoadScale (e, s, 8, 0), 8 });
      jumps.push_back ({ ease1 [0], BuildRateRipScale (e, ease1 [0], 1), 8 });    // mulss xmm1,[0.002] | * step
      jumps.push_back ({ ease2 [0], BuildRateRipScale (e, ease2 [0], 0), 8 });    // addss xmm0,[0.02]  | * step
    }

    finish (rate_em4laser, ok);
  }

  // Em4000's EMP unit core (Em4000Core, flight battle; its turn plays wp1700_EMP_unit_move_loop).
  //   exe+6B8E50 aims bone yaw [+88] at +2D2C through the angle ease exe+262910, with a share
  //     already x step (exe+4939E0 x 0.1) but a cap of 1 degree a frame, so only the cap is
  //       scaled here (the angle ease group's stub would correct the share twice).  Idle, it adds
  //         +2C10 to the yaw every frame while +2C10 eases 2% a frame toward +2C14 (+-1 degree or
  //           0).  exe+6842E0 eases bone [+48] 10% a frame toward +2D00 / +2D04, by at most 1.0 or
  //             0.25 a frame; its clamped step x step scales the share and the cap alike.  All of
  //               it ran twice as fast at 120 FPS (emulated, not yet measured in game: the aim
  //                 turned 0.8 rad in 0.75 s at 60 FPS and in 0.375 s at 120).
  {
    auto cap  = FindAll ("EMP core aim cap (1 deg)",   "F3 0F 10 1D ?? ?? ?? ?? F3 0F 10 8B 2C 2D 00 00", 0);
    auto spin = FindAll ("EMP core idle spin",         "F3 0F 10 83 10 2C 00 00 F3 0F 58 87 88 00 00 00", 0);
    auto ease = FindAll ("EMP core idle spin ease",    "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D1 F3 0F 11 93 10 2C 00 00", 0);
    auto bone = FindAll ("EMP core bone +48 ease",     "F3 0F 5D C1 0F 57 0D ?? ?? ?? ?? F3 0F 5F C1 F3 0F 58 C2 F3 0F 11 43 48", 15);

    const bool ok = all ({ &cap, &spin, &ease, &bone });

    if (ok)
    {
      jumps.push_back ({ cap  [0], BuildRateRipScale     (e, cap  [0], 3),    8 }); // movss xmm3,[1 deg]  | * step
      jumps.push_back ({ spin [0], BuildRateLoadScale    (e, spin [0], 8, 0), 8 }); // movss xmm0,[rbx+2C10h] | * step
      jumps.push_back ({ ease [0], BuildRateRipScale     (e, ease [0], 2),    8 }); // mulss xmm2,[0.02]   | * step
      jumps.push_back ({ bone [0], BuildRateScaleThenAdd (e, bone [0], 9, 0), 9 }); // * step | addss xmm0,xmm2 | movss [rbx+48h],xmm0
    }

    finish (rate_empcore, ok);
  }

  // Em4000Core's rapid stream (the flying fight, attack state 5, exe+5BEA80): a bullet whenever the
  //   countdown +1A60 is out, which then gets 1/30 s again.  Measured over the attack's 4 s: 121
  //     bullets at 60 FPS, 96 to 100 at 120.
  {
    auto reload = FindAll ("Em4000 core stream reload", "C7 83 60 1A 00 00 89 88 08 3D", 0);

    const bool ok = all ({ &reload });

    if (ok)
      jumps.push_back ({ reload [0], BuildRateReloadCarry (e, reload [0]), 10 }); // mov dword [rbx+1A60h],1/30

    finish (rate_corestream, ok);
  }

  // The Pod's burst (exe+6FBC10, from its update): +4210 is set to 16, and while it counts down by 1
  //   every frame, a shot is fired.  Measured in the Goliath Tank fight: 16 shots in 0.27 s at 60 FPS
  //     and in 0.13 s at 120.
  {
    auto shot = FindAll ("Pod burst", "8B 81 10 42 00 00 48 8B F9 85 C0 0F 8E", 0);

    const bool ok = all ({ &shot });

    if (ok) // mov eax,[rcx+4210h] | mov rdi,rcx, then test eax,eax | jle end
      jumps.push_back ({ shot [0], BuildRateUiTickGate (e, shot [0], 9, DecodeRipTarget (shot [0] + 11, 2, 6)), 9 });

    finish (rate_podburst, ok);
  }

  // The Pod's gun (exe+628A00): each shot sets the countdown +17D0 to the gun's reload (4 to 6), and the
  //   next one comes as soon as that is over.  Measured at 60 FPS: a shot every 4 frames with 4, and
  //     every 6 with 6.  A reload that is no whole number of the frames it takes would last longer, at
  //       144 FPS 10 frames instead of 9.6: what it ran over is taken off the next one.
  //
  //   (2.0.15 to 2.0.19 added the rest of one more 60 FPS frame, after shots 13 frames apart at 120 FPS
  //     with a reload of 6: 40 shots in 3 s at 120 FPS then, against 45 at 60.)
  {
    auto reload = FindAll ("Pod gun reload", "F3 0F 59 C6 F3 0F 11 83 D0 17 00 00 85 FF 75 06 FF 8B D4 17 00 00", 4);

    const bool ok = all ({ &reload });

    if (ok)
      jumps.push_back ({ reload [0], BuildRateReloadWhole (e, reload [0]), 8 }); // movss [rbx+17D0h],xmm0

    finish (rate_podgun, ok);
  }

  // Em0110 (Goliath Tank), attacks (exe+5AA260): +C90, how far its turning animation is blended in,
  //   goes 10% of the way to its target every frame (the share in xmm6, which is also the turn's own).
  {
    auto blend = FindAll ("Goliath Tank turning blend", "F3 0F 59 D6 F3 0F 58 D1 F3 0F 11 97 90 0C 00 00 FF 90 58 02 00 00", 0, 9);

    const bool ok = all ({ &blend });

    if (ok)
    {
      uint8_t* chase = BuildRateChase (e);

      for (auto* s : blend) jumps.push_back ({ s, BuildRateChaseRegMul (e, chase, s, 8), 8 }); // mulss xmm2,xmm6 | addss xmm2,xmm1
    }

    finish (rate_tankturn, ok);
  }

  // Em2000 (the machine that burrows through sand and rock; em2002 parts), following a path
  //   (exe+6B0DA0): its head moves +2CAC0 x +C84 x exe+4939E0 () x +2CDA0 a frame, and +C84 and
  //     exe+4939E0 are both its time step, so the step was taken twice and it moved half as far
  //       per second at 120 FPS (emulated, not yet measured in game: 162, 85.5 and 43.9 path units
  //         in 1 s at 60, 120 and 240 FPS).  The segments behind keep a fixed spacing, so the whole
  //           body slowed down.  The first factor is divided by step again, which keeps any time
  //             scale of its own.  The speed multiplier +2CDA0 eases 10% a frame toward its target
  //               (toward 0.1 while +2CF08 counts down, 0.1 then being both target and share):
  //                 the shares are scaled by step.
  {
    auto twice = FindAll ("Em2000 path speed (step twice)", "F3 44 0F 59 83 84 0C 00 00 FF 92 00 01 00 00", 0);
    auto ease  = FindAll ("Em2000 path speed ease",         "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8B A0 CD 02 00", 0);
    auto slow  = FindAll ("Em2000 path speed ease (slow)",  "C7 83 00 CF 02 00 00 00 70 42 F3 0F 59 C8 F3 0F 58 CA EB", 10);

    const bool ok = all ({ &twice, &ease, &slow });

    if (ok)
    {
      jumps.push_back ({ twice [0], BuildRateLoadDivide   (e, twice [0], 9, 8), 9 }); // mulss xmm8,[rbx+0C84h] | / step
      jumps.push_back ({ ease  [0], BuildRateRipScale     (e, ease  [0], 1),    8 }); // mulss xmm1,[0.1] | * step
      jumps.push_back ({ slow  [0], BuildRateScaleThenAdd (e, slow  [0], 8, 1), 8 }); // * step | mulss xmm1,xmm0 | addss xmm1,xmm2
    }

    finish (rate_em2000, ok);
  }

  // Enemy target drop (the shared enemy AI exe+6AC7B0: every EmBase class, bosses included).
  //   While the enemy manager holds an enemy at +14BC (set from exe+4F75A0, which looks like
  //     9S taking control of a machine) and the player is within 5 m (or the enemy's own radius
  //       +61E8), ([+D440] + rand ()) % 100 == 0 is rolled every frame and a hit drops the enemy's
  //         target (exe+3E6C70): about every 1.7 s at 60 FPS, 0.8 s at 120 (emulated, not yet
  //           measured in game: 220 rolls in 2 s at 60 FPS, 456 at 120).  The roll adds the
  //             enemy's own +D440, so rand () can't be gated as for Et0005: the hit is.
  {
    auto roll = FindAll ("Enemy target drop roll", "6B CA 64 44 3B C1 75 0D 49 8B CC E8", 3);

    const bool ok = all ({ &roll });

    if (ok) // cmp r8d,ecx | jne (no drop)
      jumps.push_back ({ roll [0], BuildRateGateCmpJne (e, roll [0], 3), 5 });

    finish (rate_dropgate, ok);
  }

  // Em5000 (Adam), state 3F0 (exe+5C6066; the chapter 3-3 fight never enters it, most likely the
  //   Copied City one): every frame he moves the share +275C4 of the way from his position +50
  //     to the point +27600 (exe+266010 / 266080 / 266000).  The share starts at 0.1 and, once
  //       he is within the radius, ramps by +C84 x 0.01 (already per second) to 1.0; the state
  //         ends when he is within 0.01.  Unscaled, he closed 99% of the distance in 0.73 s at
  //           60 FPS and in 0.36 s at 120 (emulated, not yet measured in game).  The share is
  //             chase-corrected after the load, which leaves 1.0 as it is.
  {
    auto pull = FindAll ("Em5000 state 3F0 pull share", "F3 0F 10 97 C4 75 02 00 48 8D 54 24 40 48 8D 4C 24 50 E8", 0);

    const bool ok = all ({ &pull });

    if (ok) // movss xmm2,[rdi+275C4h] | chase
      jumps.push_back ({ pull [0], BuildRateChaseAfter (e, BuildRateChase (e), pull [0], 8, { 2 }), 8 });

    finish (rate_adampull, ok);
  }

  // Instant turns: see BuildTurnSnap.  Two copies of the turn function (Pl0000 and another class).
  {
    auto turn = FindAll ("Turn blend clamp", "F3 0F 5D 35 ?? ?? ?? ?? 0F 2F 35 ?? ?? ?? ?? 72 14 44 0F 2F 05", 0, 2);

    bool ok = all ({ &turn });

    std::vector <std::pair <uint8_t*, uint8_t*>> stubs;

    if (ok)
    {
      for (auto* s : turn)
      {
        uint8_t* stub = BuildTurnSnap (e, s);
        ok = ok && stub != nullptr;
        stubs.push_back ({ s, stub });
      }
    }

    if (ok)
      for (auto& [s, stub] : stubs)
        jumps.push_back ({ s, stub, 15 });

    finish (rate_turnsnap, ok);
  }

  // Effect model cache (exe+21d150, once per frame): a finished model effect is parked for
  //   5 frames and reused by the next request for the same model.  At 120 FPS that is half
  //     as long, so time-based requests miss it and spawn new effects (3x in the Gruen fight).
  {
    auto keep = FindAll ("Effect model cache keep", "48 8B 4B 38 48 89 74 24 30 C7 43 44 05 00 00 00 E8 ?? ?? ?? ?? 33 F6 48 8B D0", 9);

    const bool ok = all ({ &keep });

    if (ok) // mov dword ptr [rbx+44h],5
      jumps.push_back ({ keep [0], BuildRateFramesCeil (e, keep [0]), 7 });

    finish (rate_fxcache, ok);
  }

  // Slow motion and hit-stops (static manager exe+12512E8, updated once per frame by
  //   exe+832550): each time scale it sets lasts a number of frames, counted down by one
  //     per frame ([+2C], [+38], [+40], [+50], [+60], [+64]; the [+68] delay before the main slow
  //       motion by 1.0), so they end twice as fast at 120 FPS (measured: 120 frames at x0.5
  //         lasted 2.0 s at 60 FPS, 1.0 s at 120).  The main slow motion [+18] already counts
  //           with the frame time.
  //
  //   The lengths stay as the game sets them, and count down by the real time (RateStopStep; without
  //     its hook, rate_steplock, by one per frame).  Up to 2.0.20 each length was converted where it was
  //       set, with that one frame's time: when frames took turns at 17 and 2 ms on a busy PC, a hit-stop
  //         set in a short one lasted up to 0.64 s instead of 0.12.
  {
    auto s2c   = FindAll ("Slow motion count [+2C]",        "85 C0 7E ?? FF C8 89 47 2C 66 0F 6E C0 0F 5B C0 0F 2F C6 77",                         4);
    auto s38   = FindAll ("Slow motion count [+38]",        "85 C0 7E ?? FF C8 89 47 38 66 0F 6E C0 0F 5B C0 0F 2F C6 77",                         4);
    auto s50   = FindAll ("Slow motion count [+50]",        "85 C0 7E ?? FF C8 89 47 50 85 C0 7F",                                                 4);
    auto s64   = FindAll ("Slow motion counts [+64] [+60]", "85 C0 7E 05 FF C8 89 47 64 8B 47 60 85 C0 7E 07 FF C8 89 47 60 EB",                   4);
    auto s40   = FindAll ("Slow motion count [+40]",        "F3 0F 10 4F 3C FF C8 89 47 40 EB",                                                    5);
    auto s68   = FindAll ("Slow motion delay [+68]",        "0F 2F C6 F3 0F 10 3D ?? ?? ?? ?? 76 ?? F3 0F 5C C7 0F 2F C6 F3 0F 11 47 68 77",      13);

    // A perfect dodge slows the player and the enemies 5 frames after it ([+68]), and the player's
    //   own count of 8 frames, set just before (player +16958h, exe+4a3390, down by 1.0 per frame
    //     at exe+524569), then gives the player back their speed ([+F0] = 1).  The manager clears
    //       [+F0] while nothing is slowed, so the 8 must end after the 5: with only the 5 in real
    //         time, above 96 FPS the player stayed at 10% and the enemies at 1% of their speed
    //           (the manager's scale counts twice for them then), for all 3 s.
    auto pl    = FindAll ("Slow motion, player's delay",    "0F 2F C7 76 ?? F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C7 F3 0F 11 83 ?? ?? ?? ?? 77 ?? 89 AB", 5);

    // Actor hit-stops: each actor's time node (set at exe+14BAD0: scale, frames, delay) is counted
    //   down by one per frame (exe+14C090: delay +28, then frames +24).  A hit freezes the struck
    //     enemy (and 2B) at 1% for 3 frames: 50 ms at 60 FPS, 25 ms at 120.  Em8000 (chapter 17-6)
    //       finished its attacks ~0.5 s sooner under attack at 120.  The enemies' and the player's
    //         own queue of one (exe+62EA10, exe+4354B0) has counts of its own: see BuildRateStopQueue.
    //           Optional: a build without them keeps the rest.
    auto node  = FindAll ("Entity hit-stop count (time node)", "44 39 52 20 74 ?? 8B 42 28 85 C0 7E ?? FF C8 C7 42 14 00 00 80 3F 89 42 28 EB ?? FF 4A 24 44 39 52 24 7F", 6);
    const std::vector <uint8_t*> queue [] = {
      FindAll ("Enemy hit-stop's delay",   "FF C8 89 87 78 61 00 00 85 C0 7F",    0), // exe+600A92 +6178
      FindAll ("Enemy hit-stop's length",  "FF C8 89 87 74 61 00 00 48 8D 8F",    0), // exe+600AE3 +6174
      FindAll ("Player hit-stop's delay",  "FF C8 89 87 3C 06 01 00 85 C0",       0), // exe+42A55C +1063C
      FindAll ("Player hit-stop's length", "FF C8 89 87 38 06 01 00 48 8B 07",    0), // exe+42A676 +10638
    };

    bool ok = all ({ &s2c, &s38, &s50, &s64, &s40, &s68, &pl }) && ReadRipFloat (pl [0], 4, 8) == 1.0f;

    if (ok)
    {
      stop_time  = reinterpret_cast <stop_time_s *> (e.p);
      *stop_time = { 1.0f, 65536, stop_time_ended, 0 };
      e.p       += sizeof (stop_time_s);

      jumps.push_back ({ s2c [0],      BuildRateStopCount (e, s2c [0]),       5 }); // dec eax | mov [rdi+2Ch],eax
      jumps.push_back ({ s38 [0],      BuildRateStopCount (e, s38 [0]),       5 });
      jumps.push_back ({ s50 [0],      BuildRateStopCount (e, s50 [0]),       5 });
      jumps.push_back ({ s64 [0],      BuildRateStopCount (e, s64 [0]),       5 });
      jumps.push_back ({ s64 [0] + 12, BuildRateStopCount (e, s64 [0] + 12),  5 }); // ... [rdi+60h]
      jumps.push_back ({ s40 [0],      BuildRateStopCount (e, s40 [0]),       5 });
      jumps.push_back ({ s68 [0],      BuildRateStopFloat (e, s68 [0], 4),    7 }); // subss xmm0,xmm7 | comiss xmm0,xmm6
      jumps.push_back ({ pl  [0],      BuildRateStopFloat (e, pl  [0], 8),   11 }); // subss xmm0,[1.0] | comiss xmm0,xmm7

      for (auto* n : node)
        jumps.push_back ({ n, BuildRateStopNode (e, n), 5 });                                // mov eax,[rdx+28h] | test eax,eax

      for (auto& sites : queue)
        for (auto* q : sites)
          jumps.push_back ({ q, BuildRateStopQueue (e, q), 8 });                             // dec eax | mov [rdi+..],eax

      for (auto& j : jumps)
        ok = ok && j.stub != nullptr;
    }

    finish (rate_slowmo, ok);
  }

  // The end of an enemy's slow motion after a perfect dodge (exe+6faba0, each enemy's update): its
  //   slow time group is kept for [+5F34] more frames (10, one fewer per frame), then its speed eases
  //     back over 25 frames (the share [+5F2C] of the slow motion left, 1.0, down by 0.04 per frame).
  {
    auto hold = FindAll ("Enemy slow motion's hold", "85 C0 0F 8E ?? ?? ?? ?? FF C8 C7 83 ?? ?? 00 00 01 00 00 00 89 83", 8);
    auto ease = FindAll ("Enemy slow motion's ease", "F3 0F 5C 05 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? 44 0F 29 44 24 20 F3 0F 11 83", 0);

    const bool ok = all ({ &hold, &ease });

    if (ok)
    {
      jumps.push_back ({ hold [0], BuildRateHeldFrames      (e, hold [0]), 12 }); // dec eax | mov dword [rbx+5F30h],1
      jumps.push_back ({ ease [0], BuildRateAddScaledRipAny (e, ease [0]),  8 }); // subss xmm0,[0.04]
    }

    finish (rate_slowend, ok);
  }

  // The rail cannon of the Flooded City (the Kaiju's approach, phase 94_30).  Its shell
  //   (exe+511190) moves by its speed [+860h] each frame: the 1150 m to the Kaiju took 0.9 s at 60
  //     FPS and 0.09 s at 430, so the shot the camera follows was over before it could be seen.
  {
    auto move = FindAll ("Rail cannon shell's move", "4C 8D 87 60 08 00 00 48 8D 56 50 48 8D 4E 50 E8", 15);

    const bool ok = all ({ &move });

    if (ok) // call vec4 add ([rsi+50h] += [rdi+860h])
      jumps.push_back ({ move [0], BuildRateVecAdd (e, move [0]), 5 });

    finish (rate_shell, ok);
  }

  // The game's hold on enemies (exe+1029B00 bit 2000h, set while a boss changes phase): once it
  //   is lifted, enemies still wait [+2D8C], 1/6 s from [+2D88], less 1/60 s each frame (exe+94DDD6),
  //     before they decide anything.  The Desert Housing boss (Em5000, id 25100) stood still for 11
  //       frames after each of its phase changes: 0.18 s at 60 FPS, 0.09 s at 120 (scene runner's
  //         boss mode, cause found live with hwbreak on the flag, 2026-12-21).
  {
    auto wait = FindAll ("Hold's end countdown", "0F 2F 0D ?? ?? ?? ?? 0F 28 C1 F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 86 8C 2D 00 00", 0);

    uint8_t* stub = all ({ &wait }) ? BuildRateCountdownCmpSub (e, wait [0]) : nullptr;

    const bool ok = stub != nullptr;

    if (ok) // comiss xmm1,[1/60] | movaps xmm0,xmm1 | subss xmm0,[1/60]
      jumps.push_back ({ wait [0], stub, 18 });

    finish (rate_holdend, ok);
  }

  // Eve's health refill when her first bar runs out in the City Ruins (200_10, Em5000 state 3EEh
  //   step 3, exe+5C5291): health [+858h] grows by max health [+85Ch] / 300 each frame, so the refill
  //     (animation 05AB) took 300 frames: 5.0 s at 60 FPS, 2.6 s at 120 (scene runner's boss mode,
  //       two runs at each rate, 2026-12-21).
  {
    auto refill = FindAll ("Eve's health refill", "B8 B5 81 4E 1B F7 AE 5C 08 00 00 8B DA C1 FB 05 8B C3 C1 E8 1F 03 D8 01 9E 58 08 00 00", 21);

    const bool ok = all ({ &refill });

    if (ok) // add ebx,eax | add [rsi+858h],ebx
      jumps.push_back ({ refill [0], BuildRateIntAddEbx (e, refill [0]), 8 });

    finish (rate_eveheal, ok);
  }

  // The camera's sway (exe+7440f0: two motions on each axis, speed += acceleration, position += speed,
  //   both once per frame, turning around at random points), which the cannon's sight has: 4.2 s a
  //     sway at 60 FPS, 0.65 s at 430.  The sight's inner ring (exe+996980) is put 8 frames' worth
  //       of the sight's last move behind it.
  {
    auto accel1 = FindAll ("Camera sway speed (1)",    "F3 0F 10 41 E0 F3 0F 59 41 30 F3 0F 58 01 F3 0F 11 01",                        0);
    auto speed1 = FindAll ("Camera sway position (1)", "F3 0F 58 41 F0 F3 0F 11 41 F0 F3 0F 10 49 10",                                 0);
    auto accel2 = FindAll ("Camera sway speed (2)",    "F3 0F 59 89 E0 00 00 00 F3 0F 58 89 B0 00 00 00 F3 0F 11 89 B0 00 00 00",      0);
    auto speed2 = FindAll ("Camera sway position (2)", "F3 0F 58 89 A0 00 00 00 F3 0F 11 89 A0 00 00 00 F3 0F 10 91 C0 00 00 00",      0);
    auto ring   = FindAll ("Rail cannon sight's ring", "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 E7 48 8D 4D F7 E8 ?? ?? ?? ?? 48 8D 55 F7 48 8D 8F B0 00 00 00", 0);

    const bool ok = all ({ &accel1, &speed1, &accel2, &speed2, &ring });

    if (ok)
    {
      jumps.push_back ({ accel1 [0], BuildRateLoadScale    (e, accel1 [0], 10, 0), 10 }); // movss xmm0,[rcx-20h] | mulss xmm0,[rcx+30h]
      jumps.push_back ({ speed1 [0], BuildRateScaleThenAdd (e, speed1 [0],  5, 0),  5 }); // addss xmm0,[rcx-10h]
      jumps.push_back ({ accel2 [0], BuildRateLoadScale    (e, accel2 [0],  8, 1),  8 }); // mulss xmm1,[rcx+0E0h]
      jumps.push_back ({ speed2 [0], BuildRateScaleThenAdd (e, speed2 [0],  8, 1),  8 }); // addss xmm1,[rcx+0A0h]
      jumps.push_back ({ ring   [0], BuildRateRipDivide    (e, ring   [0],     2),  8 }); // movss xmm2,[8.0]
    }

    finish (rate_camsway, ok);
  }

  // Mounting the cannon: the player is drawn to the seat by a tenth of the way left per frame
  {
    auto pull = FindAll ("Rail cannon mounting pull", "F7 86 88 08 00 00 00 00 01 00 74", 0x1E);

    bool ok = all ({ &pull });

    ok = ok && pull [0][0] == 0xF3 && pull [0][1] == 0x0F && pull [0][2] == 0x10 && pull [0][3] == 0x15;

    if (ok) // movss xmm2,[0.1]
      jumps.push_back ({ pull [0], BuildRateChaseRipLoad (e, BuildRateChase (e), pull [0]), 8 });

    finish (rate_cannonseat, ok);
  }

  // Engels (boss, 1-3): gun mode 2 spawns a bullet every frame while its animation event is on
  {
    auto shot = FindAll ("Engels gun stream", "BA 10 00 00 00 48 8B CF E8 ?? ?? ?? ?? FF 87 30 C4 02 00 83 BF 30 C4 02 00 05", 8);

    const bool ok = all ({ &shot });

    if (ok) // call bullet spawn | inc [rdi+2C430h] (shot count, every 5th differs)
      jumps.push_back ({ shot [0], BuildRateGateShot (e, shot [0]), 11 });

    finish (rate_bossgun, ok);
  }

  // Lighting / environment crossfade: a counter += 1.0 (xmm1) every frame, blend = counter / frames
  {
    auto fade = FindAll ("Lighting crossfade", "F3 0F 10 0D ?? ?? ?? ?? F3 0F 10 9B E8 43 00 00 F3 0F 58 C1", 8);

    const bool ok = all ({ &fade }) && ReadRipFloat (fade [0] - 8, 4, 8) == 1.0f;

    if (ok) // movss xmm3,[rbx+43E8h] | addss xmm0,step (was xmm1 = 1.0)
      jumps.push_back ({ fade [0], BuildRateAddStep (e, fade [0], 8, 12, 0, false), 12 });

    finish (rate_crossfade, ok);
  }

  // Em0030 (small shoot 'em up flyers): side speed eases by 0.1 (xmm12) per frame, and the
  //   local offset += axis x speed every frame.
  {
    auto ease  = FindAll ("Em0030 speed ease", "F3 0F 59 8F E8 AF 02 00 F3 0F 5C C8 F3 41 0F 59 CC F3 0F 58 C8", 12, 2);
    auto speed = FindAll ("Em0030 side move",  "E8 ?? ?? ?? ?? F3 0F 10 97 E4 AF 02 00 48 8D 54 24 30", 5);

    const bool ok = all ({ &ease, &speed });

    if (ok)
    {
      for (auto* s : ease)  jumps.push_back ({ s, BuildRateLoadScale (e, s, 5, 1), 5 }); // mulss xmm1,xmm12 | * step
      for (auto* s : speed) jumps.push_back ({ s, BuildRateLoadScale (e, s, 8, 2), 8 });
    }

    finish (rate_shmup, ok);
  }

  // Shoot 'em up flyer routes: the route speed (+275C0) eases by 0.1 per frame in three
  //   movement modes, and the base position steps direction x speed every frame (4 places).
  {
    auto easeA = FindAll ("Route speed ease (B, C)", "F3 0F 5C C1 F3 41 0F 59 C2 F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 C1 F3 0F 11 87 C0 75 02 00", 9, 2);
    auto easeB = FindAll ("Route speed ease (A)",    "49 8D 4F 48 F3 41 0F 59 CE F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8", 9);
    auto step1 = FindAll ("Route step (B, C)",       "F3 0F 11 87 C0 75 02 00 E8 ?? ?? ?? ?? F3 0F 10 97 C0 75 02 00", 13, 2);
    auto step2 = FindAll ("Route step (A, trial)",   "48 8D 4D ?? E8 ?? ?? ?? ?? F3 0F 10 97 C0 75 02 00 48 8D 55 ?? F3 0F 10 B7", 9);
                                               // (lea's stack offsets differ in NieRAutomataCompat.exe)
    auto step3 = FindAll ("Route step (A)",          "F3 0F 11 B7 C8 75 02 00 F3 0F 10 97 C0 75 02 00", 8);

    const bool ok = all ({ &easeA, &easeB, &step1, &step2, &step3 });

    if (ok)
    {
      for (auto* s : easeA) jumps.push_back ({ s, BuildRateRipScale  (e, s,    0), 8 });
      for (auto* s : easeB) jumps.push_back ({ s, BuildRateRipScale  (e, s,    1), 8 });
      for (auto* s : step1) jumps.push_back ({ s, BuildRateLoadScale (e, s, 8, 2), 8 });
      for (auto* s : step2) jumps.push_back ({ s, BuildRateLoadScale (e, s, 8, 2), 8 });
      for (auto* s : step3) jumps.push_back ({ s, BuildRateLoadScale (e, s, 8, 2), 8 });
    }

    finish (rate_route, ok);
  }

  // hap ShootingLaserAction: beam lengths += speed every frame, and its ready / loop / interval
  //   countdowns count frames.  The countdowns are kept x 256 and count down by step x 256.
  //   (Not seen running in game: the prologue's laser is the state machine below.)
  {
    auto grow1 = FindAll ("Laser action length (thin)", "4C 8D 47 10 48 8D 4D F7 F3 0F 58 47 3C", 8);
    auto grow2 = FindAll ("Laser action length (main)", "4C 8D 47 10 48 8D 4D F7 0F 29 B4 24 80 00 00 00 F3 0F 58 47 40", 16);
    auto load  = FindAll ("Laser action countdowns",    "E8 ?? ?? ?? ?? 8B 47 ?? FF 47 44 89 47 50 89 77", 5, 2);
    auto ival  = FindAll ("Laser action interval",      "41 89 7F 4C 41 8B 85 B8 00 00 00 41 FF 8D D4 00 00 00", 4);
    auto dec1  = FindAll ("Laser action countdown 1",   "E8 ?? ?? ?? ?? FF 4F 50 83 7F 50 00 0F 8F", 5);
    auto dec2  = FindAll ("Laser action countdown 2",   "E8 ?? ?? ?? ?? FF 4F 50 39 77 50 7F 03", 5);
    auto dec3  = FindAll ("Laser action interval dec",  "85 C0 7E 0E FF C8 41 89 85 D0 00 00 00 E9", 4);

    const bool ok = all ({ &grow1, &grow2, &load, &ival, &dec1, &dec2, &dec3 });

    if (ok)
    {
      jumps.push_back ({ grow1 [0], BuildRateScaleThenAdd (e, grow1 [0], 5, 0), 5 });
      jumps.push_back ({ grow2 [0], BuildRateScaleThenAdd (e, grow2 [0], 5, 0), 5 });
      for (auto* s : load) // mov eax,[rdi+48h / 4Ch] | inc [rdi+44h] | mov [rdi+50h],eax
        jumps.push_back ({ s,       BuildRateLoadX256     (e, s, 3, 9), 9 });
      jumps.push_back ({ ival [0],  BuildRateLoadX256     (e, ival [0], 7, 7), 7 });
      jumps.push_back ({ dec1 [0],  BuildRateSubMem       (e, dec1 [0], 3, 7), 7 });
      jumps.push_back ({ dec2 [0],  BuildRateSubMem       (e, dec2 [0], 3, 6), 6 });
      jumps.push_back ({ dec3 [0],  BuildRateSubEax       (e, dec3 [0],    9), 9 });
    }

    finish (rate_laser, ok);
  }

  // The prologue's laser (its owner's state machine, state at +674h): beam length += 10.0 every
  //   frame (damage starts past a length), and countdowns of 90, 120 and 300 frames (+1A94h).
  //   Same treatment: the start values x 256, counted down by step x 256.
  {
    auto set90  = FindAll ("Laser beam ready time", "89 B7 74 1A 00 00 C7 87 94 1A 00 00 5A 00 00 00", 12);
    auto set120 = FindAll ("Laser beam fire time",  "89 B7 74 1A 00 00 C7 87 94 1A 00 00 78 00 00 00", 12);
    auto set300 = FindAll ("Laser beam end time",   "FF 87 74 06 00 00 C7 87 94 1A 00 00 2C 01 00 00", 12);
    auto dec1   = FindAll ("Laser beam countdown 1", "FF 8F 94 1A 00 00 83 BF 94 1A 00 00 00 0F 8F", 0);
    auto dec2   = FindAll ("Laser beam countdown 2", "FF 8F 94 1A 00 00 39 B7 94 1A 00 00", 0);
    auto grow   = FindAll ("Laser beam length",      "F3 0F 10 87 74 1A 00 00 48 8D 4D ?? F3 0F 58 05 ?? ?? ?? ?? 0F 28 DF", 12, 2);

    const bool ok = all ({ &set90, &set120, &set300, &dec1, &dec2, &grow });

    if (ok)
    {
      jumps.push_back ({ dec1 [0], BuildRateSubMem (e, dec1 [0], 6, 13), 13 });
      jumps.push_back ({ dec2 [0], BuildRateSubMem (e, dec2 [0], 6, 12), 12 });
      for (auto* s : grow)
        jumps.push_back ({ s,      BuildRateAddScaledRip (e, s), 8 });

      for (auto* s : { set90 [0], set120 [0], set300 [0] })
      {
        int32_t frames = 0;
        memcpy (&frames, s, 4);
        frames *= 256;
        WriteCode (s, &frames, 4);
      }
    }

    finish (rate_beam, ok);
  }

  // Shoot 'em up camera sway (hap CameraShooting): phase += waveXSpd every frame
  {
    auto sway = FindAll ("Camera sway phase", "F3 0F 10 87 9C 6B 01 00 F3 0F 58 87 B8 6B 01 00", 0);

    const bool ok = all ({ &sway });

    if (ok)
      jumps.push_back ({ sway [0], BuildRateLoadScale (e, sway [0], 8, 0), 8 });

    finish (rate_sway, ok);
  }

  // Shoot 'em up camera turn (the player's rig, hap CameraShooting): the rig's three angles
  //   ease toward their targets by t (0.1) of the way every frame, at most cap (5 deg x t)
  //     per frame, and the sway's strength moves 0.1 deg per frame.  The ships of the
  //       formation are attached to an object that copies this rotation, so in the
  //         prologue's turn (~95 s in) they swung around twice as fast at 120 FPS.
  {
    auto ease_x = FindAll ("Camera turn ease (x)",  "F3 0F 10 5D ?? F3 0F 10 55 ?? F3 0F 10 4D ?? F3 0F 10 87 70 6B 01 00 E8", 0);
    auto ease_y = FindAll ("Camera turn ease (y)",  "F3 0F 10 5D ?? F3 0F 10 55 ?? F3 0F 10 4D ?? F3 0F 10 87 74 6B 01 00 E8", 0);
    auto ease_z = FindAll ("Camera turn ease (z)",  "F3 0F 10 5D ?? F3 0F 10 55 ?? F3 0F 10 4D ?? F3 0F 10 87 78 6B 01 00 E8", 0);
    auto ramp   = FindAll ("Camera sway strength",  "F3 0F 5C C8 F3 0F 5D 0D ?? ?? ?? ?? F3 0F 5F 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8F B4 6B 01 00", 4);

    const bool ok = all ({ &ease_x, &ease_y, &ease_z, &ramp });

    if (ok)
    {
      uint8_t* chase = BuildRateChase (e);

      for (auto* s : { ease_x [0], ease_y [0], ease_z [0] })
        jumps.push_back ({ s, BuildRateEaseCap (e, chase, s, 10), 10 });

      jumps.push_back ({ ramp [0], BuildRateClampPerFrame (e, ramp [0]), 16 });
    }

    finish (rate_stgturn, ok);
  }

  // Shoot 'em up formation slide (Pl0000 shooting state, exe+4cefe0): the rig's offset +16A60
  //   moves toward a point by speed [+1A74] x the time step, then speed *= 0.9 every frame
  //     (starts at 0.8, ends with the animation).  At 120 FPS the slide went half as far.
  //       Decay so the total distance stays the same.
  {
    auto decay = FindAll ("Formation slide decay", "F3 0F 10 83 74 1A 00 00 F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 83 74 1A 00 00", 8);

    const bool ok = all ({ &decay });

    if (ok)
      jumps.push_back ({ decay [0], BuildRateDecayFloat (e, decay [0]), 8 });

    finish (rate_stgslide, ok);
  }

  // Angle ease exe+262910 (new = cur + clamp (wrap (target - cur) x min (share, 1), +-cap)) called
  //   with per-frame constants: share 0.1-0.3 and caps of 1-45 degrees, every frame.  Player and
  //     flight unit turns, enemy body and part turns, camera mode turns.  At 120 FPS they turned
  //       up to twice as fast.  Callers that scale by the entity's time step are left alone.
  //   Not in the list: the enemy states 8D and 8E (exe+54E650, exe+54C0F0) call it once, on their
  //     first step, with share 1 and a 30 degree cap: a snap toward the target, not an ease.  FAR
  //       had them in the list until 2026-12-22, and the cap x step cut the snap to 15 degrees at
  //         120 FPS and 7.5 at 240 (small and medium bipeds, small flyers).
  {
    std::vector <std::vector <uint8_t*>> sites = {
      FindAll ("Angle ease: Player turn (0.3)", "0F 28 C6 41 0F 28 DD E8 ?? ?? ?? ??", 7),
      FindAll ("Angle ease: Flight unit turn (0.2, x2)", "0F 28 DF F3 0F 10 15 ?? ?? ?? ?? F3 41 0F 10 86 84 00 00 00 E8 ?? ?? ?? ??", 20, 2),
      FindAll ("Angle ease: Player state turn (0.2)", "F3 0F 10 15 ?? ?? ?? ?? 41 0F 28 C1 E8 ?? ?? ?? ??", 12),
      FindAll ("Angle ease: Player state turn (0.3)", "F3 0F 10 15 ?? ?? ?? ?? 0F 28 C8 0F 28 C6 E8 ?? ?? ?? ??", 14),
      FindAll ("Angle ease: Shoot 'em up facing (1 deg)", "41 0F 28 C8 F3 0F 10 87 7C 6A 01 00 E8 ?? ?? ?? ??", 12),
      FindAll ("Angle ease: Part turn 546890", "F3 0F 10 15 ?? ?? ?? ?? 0F 28 CF 0F 28 C6 E8 ?? ?? ?? ??", 14),
      FindAll ("Angle ease: Part turn 552780 (1)", "41 0F 28 D8 F3 0F 10 87 D8 75 02 00 E8 ?? ?? ?? ??", 12),
      FindAll ("Angle ease: Part turn 552780 (2)", "0F 57 C9 F3 0F 10 87 D8 75 02 00 E8 ?? ?? ?? ??", 11),
      FindAll ("Angle ease: Pod turn 597880 (2 deg)", "F3 0F 10 8B 90 0C 00 00 F3 0F 10 83 74 0C 00 00 E8 ?? ?? ?? ??", 16),
      FindAll ("Angle ease: Part turn 5cbdf0", "0F 28 C6 41 0F 28 D0 E8 ?? ?? ?? ??", 7),
      FindAll ("Angle ease: Part turn 5ed220 (45 deg)", "F3 0F 10 8E 88 0E 00 00 F3 0F 10 86 8C 0E 00 00 E8 ?? ?? ?? ??", 16),
      FindAll ("Angle ease: Enemy turn 652db0 (x2)", "F3 0F 10 15 ?? ?? ?? ?? F3 0F 10 0D ?? ?? ?? ?? F3 0F 10 86 84 00 00 00 E8 ?? ?? ?? ??", 24, 2),
      FindAll ("Angle ease: Enemy turn 67cb80 (1)", "F3 0F 10 15 ?? ?? ?? ?? F3 0F 10 86 80 00 00 00 E8 ?? ?? ?? ??", 16),
      FindAll ("Angle ease: Enemy turn 67cb80 (2)", "F3 0F 10 0D ?? ?? ?? ?? F3 0F 10 86 80 00 00 00 E8 ?? ?? ?? ??", 16),
      FindAll ("Angle ease: Enemy turn 67ff60 (x2)", "F3 0F 10 15 ?? ?? ?? ?? 0F 28 DF F3 0F 10 85 84 00 00 00 E8 ?? ?? ?? ??", 19, 2),
      FindAll ("Angle ease: Enemy turn 682b30 (1)", "0F 28 D6 F3 0F 11 43 44 F3 0F 10 83 80 00 00 00 E8 ?? ?? ?? ??", 16),
      FindAll ("Angle ease: Enemy turn 682b30 (2)", "0F 28 D6 F3 0F 11 83 80 00 00 00 0F 57 C9 F3 0F 10 83 84 00 00 00 E8 ?? ?? ?? ??", 22),
      FindAll ("Angle ease: Enemy turn 6bc570", "F3 0F 10 44 24 34 F3 0F 51 C9 E8 ?? ?? ?? ?? 0F 57 05 ?? ?? ?? ?? 0F 28 D6 F3 0F 10 1D ?? ?? ?? ?? 0F 28 C8 F3 0F 10 83 80 00 00 00 E8 ?? ?? ?? ??", 44),
      FindAll ("Angle ease: Enemy turn 6bd050", "F3 0F 10 44 24 54 F3 0F 51 C9 E8 ?? ?? ?? ?? 0F 57 05 ?? ?? ?? ?? 0F 28 D6 F3 0F 10 1D ?? ?? ?? ?? 0F 28 C8 F3 0F 10 83 80 00 00 00 E8 ?? ?? ?? ??", 44),
      FindAll ("Angle ease: Enemy turn 6c9e30 (1)", "F3 0F 10 0D ?? ?? ?? ?? F3 0F 10 87 80 00 00 00 E8 ?? ?? ?? ??", 16),
      FindAll ("Angle ease: Enemy turn 6c9e30 (2)", "F3 0F 10 15 ?? ?? ?? ?? F3 0F 10 87 80 00 00 00 E8 ?? ?? ?? ??", 16),
      FindAll ("Angle ease: Enemy turn 6c9e30 (3)", "F3 0F 10 87 80 00 00 00 F3 0F 10 15 ?? ?? ?? ?? E8 ?? ?? ?? ??", 16),
      FindAll ("Angle ease: Enemy turn 6dee40 (1)", "F3 0F 10 1D ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? F3 41 0F 10 86 84 00 00 00 E8 ?? ?? ?? ??", 25),
      FindAll ("Angle ease: Enemy turn 6dee40 (2)", "F3 41 0F 11 86 84 00 00 00 F3 0F 10 85 84 00 00 00 E8 ?? ?? ?? ??", 17),
      FindAll ("Angle ease: Enemy turn 6dee40 (3)", "F3 0F 11 85 84 00 00 00 F3 0F 10 86 84 00 00 00 E8 ?? ?? ?? ??", 16),
      FindAll ("Angle ease: Camera turn 721df0 (1)", "F3 0F 10 83 F4 03 00 00 0F 28 D6 0F 28 CF E8 ?? ?? ?? ??", 14),
      FindAll ("Angle ease: Camera turn 721df0 (2)", "0F 28 D6 F3 0F 10 83 F0 03 00 00 E8 ?? ?? ?? ??", 11),
      FindAll ("Angle ease: Camera turn 721df0 (3)", "F3 0F 10 8E 94 00 00 00 F3 0F 5C 0D ?? ?? ?? ?? E8 ?? ?? ?? ??", 16),
      FindAll ("Angle ease: Camera turn 7260f0", "F3 0F 10 0D ?? ?? ?? ?? F3 0F 10 87 E0 07 00 00 E8 ?? ?? ?? ??", 16),
      FindAll ("Angle ease: Camera turn 72bcd0", "F3 0F 10 87 F4 03 00 00 41 0F 28 D1 E8 ?? ?? ?? ??", 12),
      FindAll ("Angle ease: Camera turn 72c4d0 (1)", "F3 0F 10 87 C0 03 00 00 0F 57 C9 E8 ?? ?? ?? ??", 11),
      FindAll ("Angle ease: Camera turn 72c4d0 (2)", "0F 57 C9 F3 0F 10 87 C4 03 00 00 E8 ?? ?? ?? ??", 11),
      FindAll ("Angle ease: Camera turn 72ccb0 (1)", "41 0F 28 DA 41 0F 28 D1 0F 57 C9 E8 ?? ?? ?? ??", 11),
      FindAll ("Angle ease: Camera turn 72ccb0 (2)", "F3 0F 10 87 C4 03 00 00 41 0F 28 D1 0F 57 C9 E8 ?? ?? ?? ??", 15),
    };

    bool ok = true;
    for (auto& s : sites)
      ok &= ! s.empty ();

    if (ok)
    {
      uint8_t* chase = BuildRateChase (e);

      for (auto& s : sites)
        for (uint8_t* site : s)
          jumps.push_back ({ site, BuildRateEaseCall (e, chase, site), 5 });
    }

    finish (rate_angleease, ok);
  }

  // Timed effect list exe+12504D8, stepped once per frame by exe+82cf60 with a fixed 1/30 s:
  //   fade time [+1C] += 1/30 up to [+18], second fade [+30], oscillator phases (exe+82d910)
  //     and the effect's own update (vtbl [1] (1/30)); envelope [+34] *= k every frame.  Output
  //       [+74] = gain x fades.  Effects ran 2x as fast at 120 FPS as at 60.  The step becomes
  //         1/30 x step and k becomes k ^ step, so 60 FPS stays as it was.
  {
    auto step = FindAll ("Effect list step", "0F 29 74 24 50 0F 57 F6 0F 29 7C 24 40 F3 0F 10 3D ?? ?? ?? ?? 44 0F 29 44 24 30 F3 44 0F 10 05 ?? ?? ?? ?? 44 0F 29 4C 24 20 F3 44 0F 10 0D ?? ?? ?? ?? 48 89 B4 24 80 00 00 00", 13);
    auto mul  = FindAll ("Effect list envelope", "F3 0F 10 50 04 F3 0F 59 53 34 F3 0F 11 53 34", 0);

    const bool ok = all ({ &step, &mul });

    if (ok)
    {
      uint8_t* chase = BuildRateChase (e);

      jumps.push_back ({ step [0], BuildRateRipScale    (e, step [0], 7),   8 });
      jumps.push_back ({ mul  [0], BuildRatePowLoadXmm2 (e, chase, mul [0]), 5 });
    }

    finish (rate_fxlist, ok);
  }

  // hap PositionJump / PressAreaAction / TeleportationArea: after a jump the player's input is
  //   held (flag 0x200000) for stopFrame frames, counted down by the game's int (step + 0.99),
  //     which is 1 every frame above 60 FPS.  Each call now returns the whole frames passed.
  //       Leave the subtractions after the calls alone (rate_scriptwaits had them too, in 2.0.19 to 2.0.24):
  //         let through only on frames that start a 60 FPS frame, they could miss every frame at 120 FPS
  //           on which the call returns 1, and the player stood still until a hit shifted the two.
  {
    auto jump  = FindAll ("stopFrame countdown (jump, press area)", "E8 ?? ?? ?? ?? 29 83 14 01 00 00", 0, 2);
    auto tele  = FindAll ("stopFrame countdown (teleport)",         "E8 ?? ?? ?? ?? 44 8B 87 B4 00 00 00 44 2B C0", 0);

    bool ok = all ({ &jump, &tele });

    if (ok)
    {
      // All three must call the same int (step + 0.99) routine
      uint8_t* frames = DecodeRipTarget (tele [0], 1, 5);

      for (auto* s : jump)
        ok &= DecodeRipTarget (s, 1, 5) == frames;

      ok &= memcmp (frames + 0x10, "\xF3\x0F\x58\x05", 4) == 0 && ReadRipFloat (frames + 0x10, 4, 8) == 0.99f;

      if (! ok)
        SK_LOGi0 (L"Signature stopFrame countdown: unexpected call target");
    }

    if (ok)
    {
      int i = 0;

      for (auto* s : { jump [0], jump [1], tele [0] })
      {
        uint8_t* fn   = BuildRateWholeFrames (e, &rate->stop_acc [i++]);
        int32_t  rel  = static_cast <int32_t> (fn - (s + 5));
        WriteCode (s + 1, &rel, 4);
      }
    }

    finish (rate_stop, ok);
  }

  // The black hand (BehaviorFunnelSkillHandModel, sounds core_pl_AS_black_hand_*): after it strikes
  //   it stays 40 frames (+674, set at exe+6775FC), is then hidden and removed 300 frames later
  //     (exe+677647), each counted down by a dec every frame: at 120 FPS it was gone after 0.33 s,
  //       not 0.67 s.  Each countdown now takes the whole 60 FPS frames passed, with its own unspent
  //         time.  (Found by the frame-rate emulator, 2026-12-20; both patterns unique in every 2021+
  //           build.  The game's code at 60 FPS and below, and with the setting off)
  {
    auto stay   = FindAll ("Black hand stay (40 frames)",     "C7 87 74 06 00 00 28 00 00 00 8B 87 74 06 00 00 FF C8 89 87 74 06 00 00 85 C0 7F", 10);
    auto remove = FindAll ("Black hand removal (300 frames)", "C7 87 74 06 00 00 2C 01 00 00 89 87 70 06 00 00 8B 87 74 06 00 00 FF C8 89 87 74 06 00 00 85 C0 7F", 16);

    const bool ok = all ({ &stay, &remove });

    if (ok)
    {
      // mov eax,[rdi+674h] | dec eax (8 bytes) -> eax = [rdi+674h] - whole frames passed.  xmm0 is kept.
      for (auto* s : { stay [0], remove [0] })
      {
        auto* acc = reinterpret_cast <float *> (e.p);            // This countdown's unspent frame time
        *acc      = 0.0f;
        e.p      += 16;

        uint8_t* frames = BuildRateWholeFrames (e, acc);
        uint8_t* stub   = e.p;

        e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });               // lea rsp,[rsp-10h]
        e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                     // movups [rsp],xmm0
        e.call  (frames);                                         // eax = whole 60 FPS frames passed
        e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                     // movups xmm0,[rsp]
        e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });               // lea rsp,[rsp+10h]
        e.bytes ({ 0xF7, 0xD8 });                                 // neg eax
        e.bytes ({ 0x03, 0x87, 0x74, 0x06, 0x00, 0x00 });         // add eax,[rdi+674h]
        e.jmp   (s + 8);                                          // mov [rdi+674h],eax | test eax,eax | jg

        jumps.push_back ({ s, stub, 8 });
      }
    }

    finish (rate_handstay, ok);
  }

  // Scripted camera blends (exe+73b9a0): the eye, target, fov and roll move
  //   cur += (target - cur) x t every frame, t a constant chase factor (0.05, the
  //     camera's own, or hap normalInterRate) clamped where its paths meet, or
  //       (1 - remaining / total) x 0.1 during a timed blend (four copies).  Each t is
  //         made 1 - (1 - t)^step, which moves as far per second at any frame rate.
  //   The clamp also corrects xmm9, the camera's +7F4 rate that some modes use as is.
  //   Where a factor is mixed with others (+210, +22C, +230 per-mode rates over a timed
  //     blend) the game's own factor is recovered (1 / step), mixed, and the mix corrected.
  //       A floor (+508) is corrected before the max; the +694 lag filter's own rate is a
  //         chase factor too, and the factor it keeps for the next frame (+698) stays raw.
  {
    auto clamp  = FindAll ("Camera chase clamp",        "4C 89 B4 24 D8 00 00 00 F3 41 0F 5D F8 44 39 A6 40 07 00 00", 8);
    auto blend1 = FindAll ("Camera chase blend (main)", "F3 44 0F 5C C8 F3 44 0F 59 0D ?? ?? ?? ?? 48 8D 96 40 01 00 00", 5);
    auto blend2 = FindAll ("Camera chase blend (rate)", "F3 44 0F 5C C8 F3 44 0F 59 0D ?? ?? ?? ?? 41 0F 28 F9", 5);
    auto blend3 = FindAll ("Camera chase blend (alt.)", "F3 0F 5C F8 F3 0F 59 3D ?? ?? ?? ?? F3 0F 10 8E 30 07 00 00", 4, 2);
    auto lag    = FindAll ("Camera chase lag filter",   "F3 0F 5C F8 F3 0F 59 BE 94 06 00 00 F3 0F 58 F8", 4);
    auto keep   = FindAll ("Camera chase lag keep",     "F3 44 0F 11 8E 98 06 00 00 E9", 0);
    auto floor  = FindAll ("Camera chase floor",        "F3 44 0F 10 8E 08 05 00 00 F3 44 0F 5F CF", 0, 2);
    auto mix1   = FindAll ("Camera chase mix",          "F3 44 0F 59 8E 10 02 00 00 F3 0F 59 C7 F3 44 0F 58 C8", 9);
    auto mix2   = FindAll ("Camera chase mix (3 rates)","4C 8D 86 10 01 00 00 48 8D 4D E7 F3 44 0F 59 C7 0F 28 F3", 11);
    auto mix3   = FindAll ("Camera chase mix sums",     "F3 41 0F 58 D0 F3 41 0F 58 D8 F3 41 0F 58 F0 F3 0F 59 CA", 0);

    bool ok = all ({ &clamp, &blend1, &blend2, &blend3, &lag, &keep, &floor, &mix1, &mix2, &mix3 });

    if (ok)
    {
      ok = ReadRipFloat (blend1 [0], 5, 9) == 0.1f && ReadRipFloat (blend2 [0], 5, 9) == 0.1f &&
           ReadRipFloat (blend3 [0], 4, 8) == 0.1f && ReadRipFloat (blend3 [1], 4, 8) == 0.1f;

      if (! ok)
        SK_LOGi0 (L"Signature Camera chase blend: unexpected factor");
    }

    if (ok)
    {
      uint8_t* chase   = BuildRateChase (e);
      uint8_t* unchase = BuildRateChase (e, true);

      jumps.push_back ({ clamp  [0], BuildRateChaseAfter (e, chase, clamp [0], 5, { 7, 9 }), 5 });
      jumps.push_back ({ blend1 [0], BuildRateChaseMul   (e, chase, blend1 [0], 9, 9), 9 });
      jumps.push_back ({ blend2 [0], BuildRateChaseMul   (e, chase, blend2 [0], 9, 9), 9 });
      for (auto* s : blend3)
        jumps.push_back ({ s,        BuildRateChaseMul   (e, chase, s, 8, 7), 8 });
      jumps.push_back ({ lag    [0], BuildRateChaseLag   (e, chase,   lag  [0]), 8 });
      jumps.push_back ({ keep   [0], BuildRateChaseKeep  (e, unchase, keep [0]), 9 });
      for (auto* s : floor)
        jumps.push_back ({ s,        BuildRateChaseAfter (e, chase, s, 9, { 9 }), 9 });
      jumps.push_back ({ mix1   [0], BuildRateChaseMix   (e, chase, unchase, mix1 [0]), 9 });
      jumps.push_back ({ mix2   [0], BuildRateChaseUnMul (e, unchase, mix2 [0]), 5 });
      jumps.push_back ({ mix3   [0], BuildRateChaseAfter (e, chase, mix3 [0], 15, { 2, 3, 6 }), 15 });
    }

    finish (rate_chase, ok);
  }

  // hap RouteMove (hacking stages' moving damage walls): distance = direction x speed
  //   per frame along the route (exe+382bf0 forward, 382d80 back)
  {
    auto move = FindAll ("RouteMove step", "F3 0F 10 93 D8 00 00 00 4C 8D 4B 48 F3 0F 59 93 D4 00 00 00 0F 57 C0", 12);

    const bool ok = all ({ &move });

    if (ok)
      jumps.push_back ({ move [0], BuildRateLoadScale (e, move [0], 8, 2), 8 }); // mulss xmm2,[rbx+D4h] | * step

    finish (rate_routemove, ok);
  }

  // Em0030 facing sway: angle (+2AF94) += rate x turn x 0.1 (xmm12) every frame.  Its
  //   relative turn (exe+4fe750) already scales by the frame time itself.
  {
    auto sway = FindAll ("Em0030 facing sway", "F3 0F 59 CE F3 41 0F 59 CC F3 0F 11 8F 9C AF 02 00", 4);

    const bool ok = all ({ &sway });

    if (ok)
      jumps.push_back ({ sway [0], BuildRateLoadScale (e, sway [0], 5, 1), 5 }); // mulss xmm1,xmm12 | * step

    finish (rate_facing, ok);
  }

  // Rumble: each motor fades over n frames, counted down once per frame (exe+276f40).
  //   The setter (exe+2782a0) converts n from 60 FPS frames to frames at the current rate.
  {
    auto set = FindAll ("Rumble duration", "8B 54 24 28 4C 8B C0 4D 03 C0 48 83 C0 04 48 03 C0 8D 4A 01", 0);

    const bool ok = all ({ &set });

    if (ok)
      jumps.push_back ({ set [0], BuildRateFramesEdx (e, set [0], 4, 7), 7 }); // mov edx,[rsp+28h] | / step | mov r8,rax

    finish (rate_rumble, ok);
  }

  // Script frame waits: hook mruby read_irep, see PatchScriptFrameWaits
  {
    auto read = FindAll ("Script read_irep", "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 81 EC 80 00 00 00 33 FF 48 8B DA", 0);
    auto crc  = FindAll ("Script CRC",       "48 83 C2 F6 E8 ?? ?? ?? ?? 0F B6 4B 08", 4);

    bool ok = all ({ &read, &crc });

    if (ok)
    {
      ScriptCrc16 = reinterpret_cast <ScriptCrc16_pfn> (DecodeRipTarget (crc [0], 1, 5));

      ok = MH_OK == SK_CreateFuncHook ( L"NieR:Automata Script Read",
                                          read [0],
                                          ScriptReadIrep_Detour,
                 static_cast_p2p <void> (&ScriptReadIrep_Original) );

      if (ok)
        MH_QueueEnableHook (read [0]);
    }

    finish (rate_sleep, ok);
  }

  // Button press buffers: see InputCountdown_Detour
  {
    auto count = FindAll ("Input buffer countdown",
      "8B 81 70 07 00 00 85 C0 7E 08 FF C8 89 81 70 07 00 00 8B 81 74 07 00 00 85 C0 7E 08 FF C8 89 81 74 07 00 00 8B 81 78 07 00 00", 0);

    bool ok = all ({ &count });

    if (ok)
    {
      ok = MH_OK == SK_CreateFuncHook ( L"NieR:Automata Input Buffer Countdown",
                                          count [0],
                                          InputCountdown_Detour,
                 static_cast_p2p <void> (&InputCountdown_Original) );

      if (ok)
        MH_QueueEnableHook (count [0]);
    }

    // A second set: nine per-button windows in each input device's data (+118 .. +138), loaded
    //   from +13C (20 frames, 30 in some states) on a press and counted down by one per frame
    //     (exe+523850).  The player's lock-on (LT) reads its window (exe+4E4790, 51B140): 0.5 s
    //       at 60 FPS, 0.25 s at 120 (measured: LB and B windows 0.333 s / 0.166 s).  Each load
    //         is converted to frames at the current rate.  Optional: a build without it keeps the
    //           rest.
    if (ok)
    {
      auto load = FindAll ("Input press windows", "8B 83 3C 01 00 00 89 83 ?? 01 00 00", 0, 9);

      for (auto* l : load)                                                    // mov eax,[rbx+13Ch] | mov [rbx+X],eax
        jumps.push_back ({ l, BuildRateFramesReg (e, l, 6, 12, 0), 12 });
    }

    finish (rate_inputbuf, ok);
  }

  // Root motion blend-in weight: see BuildRootBlendWeight (2021+ code)
  {
    auto layer  = FindAll ("Root motion weight",          "F3 0F 10 8F A4 00 00 00 0F 28 C6 48 8B 9C 24 ?? ?? 00 00 0F C6 D6 55", 0);
    auto matrix = FindAll ("Root motion weight (matrix)", "F3 0F 10 8F A4 00 00 00 0F BA E0 0F 73 09 C7 45 ?? 00 00 80 3F",    0);

    bool ok = all ({ &layer, &matrix });

    if (ok)
    {
      for (auto* site : { layer [0], matrix [0] })
        jumps.push_back ({ site, BuildRootBlendWeight (e, site), 8 });
    }

    finish (rate_rootblend, ok);
  }

  // Dodge end countdown: see BuildCountdownSnap (2021+ code)
  {
    auto dodge = FindAll ("Dodge end countdown",
      "F3 0F 10 83 80 1A 00 00 33 FF 0F 29 ?? 24 B0 00 00 00 0F 57 ?? 0F 2F ?? 76 2B F3 0F 5C 83 70 14 00 00", 0x1A);

    bool ok = all ({ &dodge });

    if (ok)
      jumps.push_back ({ dodge [0], BuildCountdownSnap (e, dodge [0]), 8 });

    finish (rate_dodgeend, ok);
  }

  // The same 60 FPS frame countdown (x -= step, done at <= 0) in 13 more player states and
  //   timers: same remainder, same snap.  Names are the Steam 2026 addresses of each subss.
  //     Each pattern starts at the subss and is unique in every 2021+ exe (Compat too).
  {
    static const struct { const char* name; const char* pattern; } sites [] = {
      { "Countdown 430E3C", "F3 0F 5C 83 70 14 00 00 F3 0F 11 83 14 79 ?? 00 39 AB C8 13 00 00 74 ??" },
      { "Countdown 4AD3A3", "F3 0F 5C 83 70 14 00 00 0F 2F ?? F3 0F 11 83 74 ?? 00 00 0F 87 ?? ?? ??" },
      { "Countdown 4B1EFC", "F3 0F 5C 83 70 14 00 00 ?? 0F 2F ?? F3 0F 11 83 78 ?? 00 00 77 ?? FF 83" },
      { "Countdown 4B2F9F", "F3 0F 5C 83 70 14 00 00 F3 0F 11 83 78 ?? 00 00 EB 6C 4C 8D 43 50 48 8D" },
      { "Countdown 4BAFE6", "F3 0F 5C 83 70 14 00 00 C7 83 EC 1A 00 00 00 00 00 40 F3 0F 11 83 74 ??" },
      { "Countdown 4BB032", "F3 0F 5C 83 70 14 00 00 0F 2F ?? F3 0F 11 83 78 ?? 00 00 0F 87 ?? ?? ?? ?? 48 8D 8B" },
      { "Countdown 4BF37A", "F3 0F 5C 83 70 14 00 00 ?? 0F 2F ?? F3 0F 11 83 80 1A 00 00 0F 87 ?? ??" },
      { "Countdown 4CF7D7", "F3 0F 5C 83 70 14 00 00 0F 2F ?? F3 0F 11 83 78 ?? 00 00 0F 87 ?? ?? ?? ?? 33 D2 48" },
      { "Countdown 4E104B", "F3 0F 5C 83 70 14 00 00 0F 2F ?? F3 0F 11 83 80 1A 00 00 77 ?? 8B 83 78" },
      { "Countdown 4FEE9F", "F3 0F 5C 83 70 14 00 00 0F 2F ?? F3 0F 11 83 DC 6F 01 00 0F 87 ?? ?? ??" },
      { "Countdown 50E634", "F3 0F 5C 83 70 14 00 00 44 0F 29 ?? 24 50 01 00 00 45 0F 57 ?? ?? 0F 2F" },
      { "Countdown 512825", "F3 0F 5C 83 70 14 00 00 0F 2F ?? F3 0F 11 83 C8 2A 01 00 0F 87 ?? ?? ??" },
      { "Countdown 51EF2B", "F3 0F 5C 83 70 14 00 00 F3 0F 11 83 E0 64 01 00 EB 0C 48 8D 8B DC 64 01" },
    };

    std::vector <std::vector <uint8_t *>> found;

    bool ok = true;

    for (auto& site : sites)
    {
      found.push_back (FindAll (site.name, site.pattern, 0));
      ok &= (found.back ().size () == 1);
    }

    if (ok)
      for (auto& f : found)
        jumps.push_back ({ f [0], BuildCountdownSnap (e, f [0]), 8 });

    finish (rate_countdown, ok);
  }

  // Air attack hover: see BuildHoverReset (2021+ code; the 2017 code differs)
  {
    auto reset = FindAll ("Air hover speed reset",
      "F7 86 AC 26 00 00 00 10 00 00 75 ?? 44 39 AF A4 14 00 00 75 ?? 44 89 AF 94 14 00 00", 21, 2);
    auto drift = FindAll ("Air hover drift",
      "F3 0F 10 87 90 14 00 00 F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 87 90 14 00 00 "
      "F3 0F 10 87 98 14 00 00 F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 87 98 14 00 00", 8, 2);
    auto keep  = FindAll ("Air drift ease",
      "85 FF 74 03 0F 57 D2 F3 0F 5C F2 0F 28 C2 F3 0F 59 83 90 14 00 00", 7);

    auto hold1 = FindAll ("Jump hold (a)",
      "8B 83 78 1A 00 00 F3 0F 5C C1 89 83 94 14 00 00 F3 0F 11 83 74 1A 00 00", 10, 2);
    auto hold2 = FindAll ("Jump hold (b)",
      "8B 87 78 1A 00 00 FF 87 74 06 00 00 89 87 94 14 00 00 F3 0F 11 87 74 1A 00 00", 12, 2);
    auto hold3 = FindAll ("Jump hold (c)",
      "8B 87 78 1A 00 00 89 87 94 14 00 00 F3 0F 11 87 74 1A 00 00", 6, 2);

    bool ok = all ({ &reset, &drift, &keep, &hold1, &hold2, &hold3 });

    if (ok)
    {
      for (auto* site : reset)
        jumps.push_back ({ site, BuildHoverReset (e, site), 7 });

      for (auto* site : drift)
      {
        jumps.push_back ({ site,      BuildRateDecayFloat (e, site),      8 });
        jumps.push_back ({ site + 24, BuildRateDecayFloat (e, site + 24), 8 });
      }

      uint8_t* chase = BuildRateChase (e);
      jumps.push_back ({ keep [0], BuildAirDriftKeep (e, chase, keep [0]), 7 });

      for (auto* holds : { &hold1, &hold2, &hold3 })
        for (auto* site : *holds)
          jumps.push_back ({ site, BuildJumpHold (e, site), 6 });
    }

    finish (rate_airhover, ok);
  }

  // Player state 9 (exe+4B3960 in the Steam 2026 exe; it follows a double jump with jump and light
  //   attack held) moves 2B forward by  0.14 x stick (0-1000, +1434) x 0.001  every frame while
  //     the animation allows it (+884 & 10h): 140 mm a frame at full stick, so 8.4 m/s at 60 FPS
  //       and 17 m/s at 120. Its turn toward the stick already scales by the time step (exe+4FE750).
  //         The 0.001 becomes 0.001 x step.
  //
  //  Site: mulss xmm6,[rip+0.001] (8 bytes)
  {
    auto move = FindAll ("Air forward move",
      "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 40 48 8D 4C 24 50 E8 ?? ?? ?? ?? "
      "F3 0F 59 35 ?? ?? ?? ?? 48 8D 54 24 50", 23);

    bool ok = all ({ &move });

    if (ok)
      jumps.push_back ({ move [0], BuildRateRipScale (e, move [0], 6), 8 });

    finish (rate_airmove, ok);
  }

  // Position adds that move by a per-frame speed:  pos (+50) += rotate (0, y, z) by +10, every frame.
  //   Player state 0x9A (exe+4C2AA0, case 6 of exe+50CF20): forward speed +1A78, eased toward 3.0.
  //   Baa020 (animal, exe+46F130, through vfunc exe+4183D0): speeds +C54/+C58, eased toward +C60/+C64.
  //     Both moved twice as far per second at 120 FPS.  The call to the vec add (exe+266000)
  //       becomes  pos += v x step;  the eases themselves are in the entity ease list below.
  {
    auto p9a = FindAll ("Player state 0x9A move",
      "F3 0F 11 9B 78 1A 00 00 E8 ?? ?? ?? ?? 4C 8D 43 10 48 8D 54 24 40 48 8D 4C 24 40 "
      "E8 ?? ?? ?? ?? 48 8D 4B 50 48 8B D1 4C 8D 44 24 40 E8", 44);
    auto baa = FindAll ("Baa020 move",
      "F3 0F 11 9B 58 0C 00 00 E8 ?? ?? ?? ?? 4C 8D 43 10 48 8D 54 24 50 48 8D 4C 24 50 "
      "E8 ?? ?? ?? ?? 48 8D 4B 50 48 8B D1 4C 8D 44 24 50 E8", 44);

    bool ok = all ({ &p9a, &baa });

    if (ok)
      for (auto* site : { p9a [0], baa [0] })
        jumps.push_back ({ site, BuildRateVecAdd (e, site), 5 });

    finish (rate_flymove, ok);
  }

  // Riders of a moving platform (the amusement park roller coaster, Ba0011), Pl0000's collision
  //   step exe+4E1390: a body sphere (controller +18C0, radius +1980) is tested for overlaps
  //     (exe+3FB340, the part hit at +1908) and, when it overlaps, pushed out of it (exe+3FB960,
  //       exe+464330), which sets +19F0.  In the coaster's hard turn the car carries its riders
  //         through the level's own collision (map instance walls, e.g. a plane at z 341.85):
  //           each frame the push-out puts them back on the near side, so they stand still in
  //             the world while the car moves on, until its back wall drags them through.  At
  //               165 FPS (0.4 m a frame) that went on for 7-22 frames and slid 2B or 9S 2-8 m
  //                 to the back of the car; at 60 FPS (1.1 m) they mostly passed through in one
  //                   frame (9S once jumped 4 m).  While a rider stands on a platform box
  //                     (+10B20, box +0 = owner handle) of a roller coaster car (Ba0011, found by
  //                       its vtable), the push-out is skipped for parts of anything else (part
  //                         +4 = owner handle); the car's own parts still push.
  //   Only the coaster: elevators and other moving platforms behave as in the game.  If another
  //     platform shows the same push (riders left behind or slid back as it moves through the
  //       level), extend the owner check here: drop the class test for all platforms, or add
  //         that platform's vtable.
  //   Why not run the test at 60 Hz instead (every ~3rd frame at 165 FPS): the car would then
  //     carry riders ~1.1 m between tests, as at 60 FPS, so they would mostly skip through the
  //       wall as they do there; but 60 FPS has the same bug, only less often (the push-out
  //         catching 9S inside the wall threw him 4.2 m back in one frame).  The test is also
  //           2B's and 9S's general body push-out against all geometry and objects: at 60 Hz
  //             they would sink into walls for up to 3 frames and snap back, a visible stutter
  //               at high frame rates.  Pushing a rider out of scenery its own car carries it
  //                 through is wrong at any frame rate, so that push is what is skipped here.
  {
    auto push = FindAll ("Platform rider push-out",
      "E8 ?? ?? ?? ?? 85 C0 0F 84 ?? ?? ?? ?? 48 89 AC 24 B0 00 00 00 48 8D B3 E0 18 00 00", 5);
    auto look = FindAll ("Entity handle lookup",                  // exe+745F20: rcx = &handle -> rax = info (leaf)
      "8B 11 85 D2 74 ?? 8B C2 C1 F8 08 0F B7 C8 3B 0D ?? ?? ?? ?? 73 ?? 48 C1 E1 04 48 03 0D ?? ?? ?? ?? 8B 01 33 C2 A9 00 FF FF FF", 0);
    auto coaster = FindAll ("Roller coaster car vtable (Ba0011)", // exe+449276: lea rax,[vtable] | mov [rbx],rax
      "48 89 5C 24 58 48 8B CB E8 ?? ?? ?? ?? 90 48 8D 05 ?? ?? ?? ?? 48 89 03 33 FF 48 89 BB 60 08 00 00 89 BB 68 08 00 00", 14);

    bool ok = all ({ &push, &look, &coaster });

    if (ok)
    {
      uint8_t* vtable = DecodeRipTarget (coaster [0], 3, 7);
      uint8_t* site   = push [0];                                 // test eax,eax | je skip
      uint8_t* skip   = site + 8 + *reinterpret_cast <int32_t *> (site + 4);
      uint8_t* cont   = site + 8;

      // The platform link is empty for a frame whenever a rider crosses from one floor box to
      //   the next (no box holds the probe point): each rider's last platform owner is kept in
      //     a table of four { rider, owner handle, frames without a link } and used for up to
      //       8 frames after the link drops.  This runs every frame, overlap or not.
      while (reinterpret_cast <uintptr_t> (e.p) & 15) e.bytes ({ 0xCC });
      uint8_t* table = e.p;
      for (int i = 0; i < 64; ++i) e.bytes ({ 0x00 });

      uint8_t* stub = e.p;

      e.bytes ({ 0x41, 0x89, 0xC2 });                             // mov r10d,eax          overlap?
      e.cmp_byte0 (&rate->enabled);
      auto off = e.jcc32 (cc_e);                                  // fixes off: as the game

      e.bytes ({ 0x4C, 0x8D, 0x0D }); e.rip (table);              // lea r9,[table]
      e.bytes ({ 0xB9, 0x04, 0x00, 0x00, 0x00 });                 // mov ecx,4
      e.bytes ({ 0x45, 0x31, 0xDB });                             // xor r11d,r11d         free slot
      uint8_t* loop = e.p;
      e.bytes ({ 0x49, 0x39, 0x19 });                             // cmp [r9],rbx
      auto found = e.jcc8 (cc_e);
      e.bytes ({ 0x49, 0x83, 0x39, 0x00 });                       // cmp qword ptr [r9],0
      auto next1 = e.jcc8 (cc_ne);
      e.bytes ({ 0x4D, 0x85, 0xDB });                             // test r11,r11
      auto next2 = e.jcc8 (cc_ne);
      e.bytes ({ 0x4D, 0x89, 0xCB });                             // mov r11,r9
      e.bind8 (next1);
      e.bind8 (next2);
      e.bytes ({ 0x49, 0x83, 0xC1, 0x10 });                       // add r9,16
      e.bytes ({ 0xFF, 0xC9 });                                   // dec ecx
      e.bytes ({ 0x75, static_cast <uint8_t> (static_cast <int8_t> (loop - (e.p + 2))) }); // jne loop
      e.bytes ({ 0x4D, 0x85, 0xDB });                             // test r11,r11
      auto use = e.jcc8 (cc_ne);
      e.bytes ({ 0x4C, 0x8D, 0x1D }); e.rip (table);              // lea r11,[table]       full: reuse the first
      e.bind8 (use);
      e.bytes ({ 0x49, 0x89, 0x1B });                             // mov [r11],rbx
      e.bytes ({ 0x41, 0xC7, 0x43, 0x08, 0x00, 0x00, 0x00, 0x00 });// mov dword ptr [r11+8],0
      e.bytes ({ 0x41, 0xC7, 0x43, 0x0C, 0xE8, 0x03, 0x00, 0x00 });// mov dword ptr [r11+12],1000  (none yet)
      e.bytes ({ 0x4D, 0x89, 0xD9 });                             // mov r9,r11
      e.bind8 (found);

      e.bytes ({ 0x48, 0x8B, 0x93, 0x20, 0x0B, 0x01, 0x00 });     // mov rdx,[rbx+10B20h]  platform box
      e.bytes ({ 0x48, 0x85, 0xD2 });                             // test rdx,rdx
      auto nolink = e.jcc8 (cc_e);
      e.bytes ({ 0x8B, 0x0A });                                   // mov ecx,[rdx]         its owner
      e.bytes ({ 0x41, 0x89, 0x49, 0x08 });                       // mov [r9+8],ecx
      e.bytes ({ 0x41, 0xC7, 0x41, 0x0C, 0x00, 0x00, 0x00, 0x00 });// mov dword ptr [r9+12],0
      e.bytes ({ 0xEB, 0x00 });                                   // jmp have
      uint8_t* have = e.p - 1;
      e.bind8 (nolink);
      e.bytes ({ 0x41, 0x83, 0x79, 0x0C, 0x08 });                 // cmp dword ptr [r9+12],8
      auto stale = e.jcc32 (0x3);                                 // jae: no recent platform
      e.bytes ({ 0x41, 0xFF, 0x41, 0x0C });                       // inc dword ptr [r9+12]
      e.bytes ({ 0x41, 0x8B, 0x49, 0x08 });                       // mov ecx,[r9+8]        last owner
      e.bind8 (have);

      e.bytes ({ 0x45, 0x85, 0xD2 });                             // test r10d,r10d
      e.jcc   (cc_e, skip);                                       // no overlap
      e.bytes ({ 0x48, 0x8B, 0x83, 0x08, 0x19, 0x00, 0x00 });     // mov rax,[rbx+1908h]   part hit
      e.bytes ({ 0x48, 0x85, 0xC0 });                             // test rax,rax
      e.jcc   (cc_e, cont);
      e.bytes ({ 0x39, 0x48, 0x04 });                             // cmp [rax+4],ecx       part's owner
      e.jcc   (cc_e, cont);                                       // the platform's own part: push out
      e.bytes ({ 0x49, 0x8D, 0x49, 0x08 });                       // lea rcx,[r9+8]        &owner handle
      e.call  (look [0]);                                         // rax = entity info (leaf: rax, rcx, rdx)
      e.bytes ({ 0x48, 0x85, 0xC0 });                             // test rax,rax
      e.jcc   (cc_e, cont);
      e.bytes ({ 0x48, 0x8B, 0x40, 0x48 });                       // mov rax,[rax+48h]     its object
      e.bytes ({ 0x48, 0x85, 0xC0 });                             // test rax,rax
      e.jcc   (cc_e, cont);
      e.bytes ({ 0x48, 0x8D, 0x0D }); e.rip (vtable);             // lea rcx,[Ba0011 vtable]
      e.bytes ({ 0x48, 0x39, 0x08 });                             // cmp [rax],rcx
      e.jcc   (cc_ne, cont);                                      // not a coaster car: as the game
      e.jmp   (skip);                                             // scenery the car carries it through

      e.bind32 (off);
      e.bind32 (stale);
      e.bytes ({ 0x45, 0x85, 0xD2 });                             // test r10d,r10d        as the game
      e.jcc   (cc_e, skip);
      e.jmp   (cont);

      jumps.push_back ({ site, stub, 8 });
    }

    finish (rate_platpush, ok);
  }

  // Animals (boar, moose: Baa000 and kin, state code exe+466000-471000 and exe+502xxx): the run
  //   and charge states ramp two values by a constant every frame, capped:
  //     +C60  turn ramp: turn rate = C60 x 0.02 rad (0.010-0.016 per frame)
  //     +C5C  motion speed for the charge (vfunc +0x260): 0.006 (boar, up to 1.6), 0.008
  //           (up to 1.4), 0.04 (up to 1.0), 0.022 per frame
  //   The charge reached full speed in half the time at 120 FPS and went ~10% further
  //     (boar, 2 s charge: 27.5 m at 60, 30.3 m at 120); turns ramped twice as fast.
  //       Each add becomes constant x step.  Ten sites, same in every 2021+ build.
  //     +C58  turn share of the other run states (Baa000 exe+501F3D/5032AA, kin 4689A5/46DD5C):
  //           += 0.003 or 0.00025 per frame; two more grow 0.0003 -> 0.035 by x1.01 per frame
  //           or += 0.0002 (exe+5020FA, 46DA1F)
  //     +C5C  slows by 0.016 per frame when a run ends (exe+465685)
  //   Turning itself (exe+4FE750) already scales by the time step (measured 17 vs 16 degrees).
  {
    auto c60  = FindAll ("Animal turn ramp (+C60)",
      "F3 0F 10 93 60 0C 00 00 F3 0F 58 15 ?? ?? ?? ?? F3 0F 11 93 60 0C 00 00", 8, 5);
    auto c60b = FindAll ("Animal charge turn ramp (+C60)",
      "F3 0F 10 83 60 0C 00 00 F3 0F 58 05 ?? ?? ?? ?? 41 0F 2F C1", 8);
    auto c5c  = FindAll ("Animal charge speed ramp (+C5C)",
      "F3 0F 10 83 5C 0C 00 00 F3 0F 58 05 ?? ?? ?? ??", 8, 3);
    auto c5cb = FindAll ("Animal speed ramp (+C5C, Baa000)",
      "F3 0F 10 93 5C 0C 00 00 F3 0F 58 15 ?? ?? ?? ?? F3 0F 11 93", 8);

    auto c58  = FindAll ("Animal run turn share ramp (+C58)",
      "F3 0F 58 15 ?? ?? ?? ?? F3 0F 11 93 58 0C 00 00", 0, 4);
    auto c58g = FindAll ("Animal run turn share growth (+C58)",
      "F3 0F 58 15 ?? ?? ?? ?? EB ?? F3 0F 59 15 ?? ?? ?? ?? F3 0F 11 ?? 58 0C 00 00", 0, 2);
    auto c5cd = FindAll ("Animal run slow-down (+C5C)",
      "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C7 F3 0F 11 87 5C 0C 00 00", 0);

    const bool ok = all ({ &c60, &c60b, &c5c, &c5cb, &c58, &c58g, &c5cd });

    if (ok)
    {
      for (auto* sites : { &c60, &c60b, &c5c, &c5cb, &c58, &c58g, &c5cd })
        for (auto* site : *sites)
          jumps.push_back ({ site, BuildRateAddScaledRipAny (e, site), 8 });

      for (auto* site : c58g)                                     // x1.01 -> x(1 + 0.01 step)
        jumps.push_back ({ site + 10, BuildRateDecayFloat (e, site + 10), 8 });
    }

    finish (rate_animals, ok);
  }

  // Animal mount jumps (moose and boar: two copies of the jump state, Baa010's exe+46C3D0 and
  //   exe+467xxx), measured riding a moose: at 240 FPS each jump went 0.5 m higher and 2 m
  //     further than at 60.
  //   - Take-off (substate 1): pos += (0, 0, 0.05) turned by the animal's facing, every frame
  //       (vec add, exe+46C5A0): 3 m/s at 60 FPS, 12 at 240.  Becomes pos += v x step.
  //   - Air speed (exe+471820): the horizontal speed (+1090/+1098) is eased toward the facing
  //       x a target speed, keeping 0.9 (or 0.5) of the old speed every frame.  Becomes k^step.
  //   - The animal move (exe+426BE0) does  vy (+1094) -= g (+10A4) x step;  pos += v x step.
  //       At 60 FPS each frame's gravity lands before that frame's move, so the arc is lower
  //         than the ideal one (by half a frame of gravity per frame): 3.32 m apex at 60 FPS,
  //           3.82 at 240.  The 60 FPS arc is the ideal one with dy/dt = vy - g/2 (60 FPS frame
  //             units); a step of 'step' matches it with  pos.y -= g x step (1 - step) / 2.
  //   - The climb (C54 frames, a countdown by the step) sets vy = +C58 (0.25) every frame
  //       before gravity, so its net speed at 60 FPS is 0.25 - g: set +C58 + g (step - 1)
  //         instead, with no arc correction that frame (the speed did not come from gravity).
  //   With the arc correction on the ground too (vy -0.01 there each frame), the ground keeps
  //     the animal up as before.
  {
    auto push  = FindAll ("Animal jump take-off push",
      "4C 8D 83 90 00 00 00 41 B9 05 00 00 00 48 8D 54 24 40 48 8D 4C 24 40 E8 ?? ?? ?? ?? "
      "48 8D 4B 50 48 8B D1 4C 8D 44 24 40 E8", 40, 2);
    auto ease  = FindAll ("Animal air speed ease",
      "F3 0F 10 15 ?? ?? ?? ?? 85 F6 74 08 F3 0F 10 15 ?? ?? ?? ?? 85 FF 74 03 0F 57 D2 "
      "F3 0F 5C F2 0F 28 CA F3 0F 59 8B 90 10 00 00", 27);
    auto hold1 = FindAll ("Animal jump climb (a)",
      "8B 83 58 0C 00 00 89 83 94 10 00 00 89 BB 90 10 00 00 89 BB 98 10 00 00", 6, 2);
    auto hold2 = FindAll ("Animal jump climb (b)",
      "8B 83 58 0C 00 00 F3 0F 5C C1 89 83 94 10 00 00 F3 0F 11 83 54 0C 00 00", 10, 2);
    auto move  = FindAll ("Animal move (arc)",
      "F3 0F 10 93 BC 2B 00 00 48 8D 54 24 20 48 8D 4C 24 30 E8 ?? ?? ?? ?? "
      "4C 8D 44 24 30 48 8D 53 50 48 8D 4B 50 E8", 36);

    const bool ok = all ({ &push, &ease, &hold1, &hold2, &move });

    if (ok)
    {
      // The animal whose climb set its speed this frame, and 0.5
      while (reinterpret_cast <uintptr_t> (e.p) & 15) e.bytes ({ 0xCC });
      uint64_t* held = reinterpret_cast <uint64_t *> (e.p);
      e.bytes ({ 0, 0, 0, 0, 0, 0, 0, 0 });
      float*    half = reinterpret_cast <float *> (e.p);
      e.bytes ({ 0x00, 0x00, 0x00, 0x3F });                        // 0.5f

      for (auto* site : push)
        jumps.push_back ({ site, BuildRateVecAdd (e, site), 5 });

      uint8_t* chase = BuildRateChase (e);
      jumps.push_back ({ ease [0], BuildAirDriftKeep (e, chase, ease [0]), 7 });

      for (auto* holds : { &hold1, &hold2 })
        for (auto* site : *holds)
          jumps.push_back ({ site, BuildAnimalJumpHold (e, site, held), 6 });

      jumps.push_back ({ move [0], BuildAnimalArc (e, move [0], held, half), 5 });
    }

    finish (rate_animaljump, ok);
  }

  // Per-frame moves found next to the animal jumps (every position add  pos (+50) += v  in the
  //   exe was checked; nearly all scale v by the time step first):
  //   - Player state 0x56 (case of the player's state switch exe+503A00, exe+505474): every
  //       frame, exe+4A1D80 moves her forward by 0.1 (0.2 while +14B4), turned by her
  //         orientation (+10): 6-12 m/s at 60 FPS, 4x as fast at 240.  Becomes v x step.
  //   - Em0030 state 0x3EA substate 2 (exe+69DD40): rises by (0, 0.21, 0) a frame while a fade
  //       (+540) drops by 0.03 a frame, until it reaches 0: the same height at any rate, but in
  //         a quarter of the time at 240 FPS.  Both become  x step.
  //   (Em1050's sway phase +275C0 is in the entity ease list below.)
  {
    auto push  = FindAll ("Player state 0x56 forward push",
      "83 B9 B4 14 00 00 00 48 8B D9 F3 0F 10 1D ?? ?? ?? ?? 74 08 F3 0F 10 1D", 0x59);
    auto rise  = FindAll ("Em0030 rise",
      "F3 0F 10 15 ?? ?? ?? ?? 48 8D 4C 24 50 0F 57 DB F3 0F 11 74 24 20 0F 57 C9 E8 ?? ?? ?? ?? "
      "4C 8D 47 10 48 8D 54 24 50 48 8D 4C 24 50 E8 ?? ?? ?? ?? 48 8D 4F 50 48 8B D1 4C 8D 44 24 50 E8", 61);
    auto fade  = FindAll ("Em0030 fade",
      "F3 0F 10 4C 24 40 48 8D 8F 40 05 00 00 F3 0F 58 0D", 13);

    bool ok = all ({ &push, &rise, &fade });

    if (ok)
    {
      SK_ReleaseAssert (push [0][0] == 0xE8 && rise [0][0] == 0xE8);

      uint8_t* fade_stub = BuildRateAddScaledRipAny (e, fade [0]);

      ok = fade_stub != nullptr;

      if (ok)
      {
        jumps.push_back ({ push [0], BuildRateVecAdd (e, push [0]), 5 });
        jumps.push_back ({ rise [0], BuildRateVecAdd (e, rise [0]), 5 });
        jumps.push_back ({ fade [0], fade_stub,                     8 });
      }
    }

    finish (rate_framemoves, ok);
  }

  // Object timers that count seconds by a fixed 1/60 every frame:  t -= 1/60 (clamped at 0) or
  //   t += 1/60 (capped).  Doors and elevators (Ba0104, Ba1005, Ba2018, Ba3010, Ba0210,
  //     BehaviorManualAutoDoor/ElevDoor), steam pipes, transporters, BgAccess, Bg6001/Bga201,
  //       It0004, hacking floor/enemies (+870), Em0101 (+2CF9C/+2CFA4), A2 (Em1050 +2D17C), NPC
  //         (+848) and the mount's own +2DD8/+2DF4.  Also fast travel's 2 s wait (+44), the Pod
  //           (BehaviorFunnel +3F3C 0.5 s, +3F44 60 s), dropped items (BehaviorDrop/DropItem +CA8,
  //             0.5 s), scripted event and elevator waits (PhaseEventAction +1A0/+1CC,
  //               ElevatorAction +A4), a game camera timer (+38C) and the two countdowns of
  //                 manual culling's update (exe+828040): the 0.2 s window set at exe+42A254, and
  //                   one set at exe+3AE5A2 / 80B4A3.  Ran out twice as fast at 120 FPS; each
  //                     1/60 becomes 1/60 x step.  Patterns unique in every 2021+ build (two
  //                       pairs are byte-identical copies, hence count 2).  Menu/UI timers are
  //                         not included.
  {
    static const struct { const char* pattern; size_t count; } list [] = {
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 83 E4 0A 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 FC 0A 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 44 08 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 8C 09 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 83 C4 11 00 00", 2 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 83 94 0D 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 7C 0E 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 24 0F 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 83 74 0E 00 00", 1 },
      { "F3 0F 58 0D ?? ?? ?? ?? 0F 2F 0D ?? ?? ?? ?? F3 0F 11 8F F4 2D 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 D8 2D 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 87 4C 3F 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 87 54 3F 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 87 3C 3F 00 00 73 ?? 89 B7 3C 3F 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 83 00 0B 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 81 84 0B 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 87 8C 0B 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 86 D4 08 00 00", 1 },
      { "F3 0F 58 05 ?? ?? ?? ?? 41 0F 2F C0 F3 0F 11 86 30 43 00 00 76 ?? C7 86 30 43 00 00 00 00 80 3F F3 0F 10 3D", 1 },
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 F8 0A 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 83 48 08 00 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 9C CF 02 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 A4 CF 02 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C7 F3 0F 11 83 70 08 00 00", 2 },
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 48 08 00 00", 1 },
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 87 7C D1 02 00", 1 },
      { "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 43 44", 1 },                                              // FastTravel +44
      { "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 87 A0 01 00 00", 1 },                                     // PhaseEventAction +1A0
      { "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 87 CC 01 00 00", 1 },                                     // PhaseEventAction +1CC
      { "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 83 A4 00 00 00", 1 },                                     // ElevatorAction +A4
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 87 3C 3F 00 00 73 ?? 44 89 B7 3C 3F 00 00", 1 }, // Pod +3F3C
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 87 44 3F 00 00", 1 },                          // Pod +3F44
      { "F3 0F 5C 05 ?? ?? ?? ?? 48 89 BC 24 90 00 00 00 0F 2F C6 F3 0F 11 83 A8 0C 00 00", 1 },    // BehaviorDrop +CA8
      { "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 87 A8 0C 00 00", 1 },                                     // BehaviorDropItem +CA8
      { "F3 0F 5C 05 ?? ?? ?? ?? 41 0F 2F C0 F3 0F 11 83 8C 03 00 00", 1 },                         // cCameraGame +38C
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 05 ?? ?? ?? ?? 73 0B F3 0F 11 35", 1 },          // Culling window, += -1/60
      { "F3 0F 5C 0D ?? ?? ?? ?? 0F 2F CE F3 0F 11 0D ?? ?? ?? ?? 73 09 44 89 2D", 1 },             // Culling countdown, -= 1/60
    };

    std::vector <uint8_t *> sites;
    bool                    ok = true;

    for (const auto& t : list)
    {
      auto found = FindAll ("Object timer (1/60 s)", t.pattern, 0, t.count);
      ok        &= ! found.empty ();
      sites.insert (sites.end (), found.begin (), found.end ());
    }

    if (ok)
      for (auto* site : sites)
        jumps.push_back ({ site, BuildRateAddScaledRipAny (e, site), 8 });

    finish (rate_objtimers, ok);
  }

  // Enemies:
  //   - Turn limit ramps (+275BC, Em1050 / Em5000 / Em8000 / Em8002 / Em2000 kin, 10 copies right
  //       after a call): the cap handed to the turn function exe+4FE750 grows 0.5 degree per
  //         frame up to 5; the turn scales by the time step, its cap ramp did not.
  //   - Spins: Em1050 +275BC 2 degrees per frame (exe+5B784F), Em2000 +275BC 2 degrees and yaw
  //       1.5 degrees per frame (exe+6A1C7B, 6A1D67).
  //   Each constant becomes constant x step.
  {
    auto cap   = FindAll ("Enemy turn limit ramp (+275BC)",
      "E8 ?? ?? ?? ?? F3 0F 10 ?? BC 75 02 00 F3 0F 58 05", 13, 10);
    auto spin1 = FindAll ("Enemy spin (Em1050 +275BC)",
      "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 BC 75 02 00 E8 ?? ?? ?? ?? F3 0F 10 BF C0 75 02 00", 0);
    auto spin2 = FindAll ("Enemy spin (Em2000 +275BC)",
      "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 BC 75 02 00 E8 ?? ?? ?? ??", 0);
    auto spin3 = FindAll ("Enemy spin (Em2000 yaw)",
      "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 94 00 00 00 E8 ?? ?? ?? ?? F3 0F 10 83 BC 75 02 00", 0);

    const bool ok = all ({ &cap, &spin1, &spin2, &spin3 });

    // Engels (Em1100, chapter 1-3.3) missile barrage: the aim point sweep +2C540 runs -1000 ->
    //   1010 by 6 (or 66.7) per frame (exe+6D51FF, cmp [rdi+27DC8],0 | addss xmm0,xmm1 with the
    //     amount in xmm1); its timers use the entity delta.  Twice as fast at 120 FPS.  Optional:
    //       a build without it keeps the other enemy fixes.
    auto sweep = FindAll ("Engels barrage sweep (+2C540)",
      "83 BF C8 7D 02 00 00 F3 0F 58 C1 F3 0F 11 87 40 C5 02 00", 0);

    // The bullet that carries 2B along Engels's arm (Pl0000_Em1100Shooting, BehaviorBullet
    //   update exe+6E5680): position += velocity +DF0 each frame (vec add at exe+6E5A51), 2 units
    //     per frame.  The arm run took 4.4 s at 120 FPS instead of 8.8 s, and the barrage that
    //       ends when 2B reaches Engels (exe+5F9023) was cut short.  Optional as well.
    auto carry = FindAll ("Bullet move (position += velocity +DF0)",
      "4D 8D 86 F0 0D 00 00 49 8B D7 49 8B CF E8 ?? ?? ?? ?? 49 8B 06 49 8B CE FF 50 08", 13);

    if (ok)
    {
      for (auto* site : sweep)
        jumps.push_back ({ site, BuildRateScaleThenAdd (e, site, 11, 1), 11 });

      for (auto* site : carry)
        jumps.push_back ({ site, BuildRateVecAdd (e, site), 5 });

      for (auto* sites : { &cap, &spin1, &spin2, &spin3 })
        for (auto* site : *sites)
          jumps.push_back ({ site, BuildRateAddScaledRipAny (e, site), 8 });
    }

    finish (rate_enemyramp, ok);
  }

  // Actor eases, ramps and spins that step by a constant each frame (static audit 2026-12-10 of the
  //   whole exe, shapes found by data flow, not by class):
  //     add    x += c        (member loaded, rip constant added, stored back)  ->  c x step
  //     decay  x *= k        (k 0.5-1, loaded, multiplied, stored back)        ->  1 + (k - 1) x step
  //     share  x += d x k    (k multiplied, then the member added and stored)   ->  k x step
  //   Kept out: menus/UI and hap scripts (other clock), sites whose multiplied value is the time
  //     step itself (already in seconds), stack temporaries, event setters, unit conversions.
  //   Every object keeps the time step in a field of its own, so x += field * c may be fine as it is:
  //     Pl0000 +1470, enemies +C84, animals +2BBC, BehaviorFunnel (the Pods) +CA0, BehaviorWeapon +C90,
  //       Em2100Parts +1344.  FAR 2.0.0-2.0.18 scaled 30 of those a second time, so they ran at half speed
  //         at 120 FPS: the Pods' bobbing (exe+596710, 5967AA, 596A0F, 5971CC, 59614F) and their
  //           programs' +3A1C (18 copies, exe+6CC967 ..), exe+465FAA, 4A826F, 4BD125, 566A88, 5ADAB4,
  //             678030, 5BA8EA.
  //   Covers Pl0000 blends (+1A74/+1A7C/+1494/+54 ground ease), animals (+C54/+C58), Em8000-kin
  //     tilts (+90/+94 x4 copies), Em1050 parts, Em2000/Em3000 spins, item pickups (+830),
  //       fish (+868), drops, hacking enemies (+E04 ...), WalkStateEnemy (+3A00/+3A04/+3A10),
  //         NPC follow/jet/warp/death eases, Pod (BehaviorFunnel +423C), camera shake (+3A0).
  //   Every pattern matches the listed number of times in all 2021+ builds; entries that are not
  //     found or whose instruction is not the expected form are skipped one by one.
  {
    enum ease_kind_e { ease_add, ease_decay, ease_share };

    static const struct { const char* pattern; int offset; size_t count; ease_kind_e kind; int xmm; } list [] = {
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 83 54 0C 00 00", 0, 1, ease_add, 0 }, // exe+465DAF animal +C54 addss 0.001745
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? 0F 2F C2 F3 0F 11 87 58 0C 00 00", 0, 2, ease_add, 0 }, // exe+46621B animal +C58 addss 0.001
      { "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 8F 98 14 00 00", 0, 1, ease_add, 0 }, // exe+4B6591 Pl0000 +1494 subss 0.1
      { "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4E 54 F3 0F 11 4E 54 0F 28 DE", 0, 1, ease_share, 1 }, // exe+4C1286 Pl0000 +54 mulss 0.05
      { "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4E 54 F3 0F 11 4E 54 4C 8D 9C 24 D0 00 00 00", 0, 1, ease_share, 1 }, // exe+4C7B20 Pl0000 +54 mulss 0.05
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C7 F3 0F 11 83 7C 1A 00 00", 0, 1, ease_add, 0 }, // exe+4C83E1 Pl0000 +1A7C subss 0.025
      { "F3 0F 59 15 ?? ?? ?? ?? F3 0F 11 97 74 1A 00 00", 0, 1, ease_decay, 2 }, // exe+4CE52E Pl0000 +1A74 mulss 0.9
      { "F3 0F 5C 0D ?? ?? ?? ?? 0F 2F C8 F3 0F 11 8F 7C 1A 00 00", 0, 1, ease_add, 1 }, // exe+4D82C9 Pl0000 +1A7C subss 0.01
      { "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4B 50", 0, 1, ease_share, 1 }, // exe+4E33DB Baa010 +50 mulss 0.1
      { "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4B 58", 0, 1, ease_share, 1 }, // exe+4E33F7 Baa010 +58 mulss 0.1
      { "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 87 84 6D 01 00", 0, 1, ease_add, 0 }, // exe+4FFD2B BehaviorScr +16D84 subss 0.002778
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 81 E8 5B 01 00", 0, 1, ease_decay, 0 }, // exe+518735 Baa010 +15BE8 mulss 0.95
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 14 6B 01 00", 0, 1, ease_add, 0 }, // exe+526D3E cModel +16B14 addss 0.005
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 C0 75 02 00", 0, 1, ease_add, 0 }, // exe+53E8EC Em0061 +275C0 addss 0.01
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? 0F 2F C2 F3 0F 11 87 C0 75 02 00", 0, 1, ease_add, 0 }, // exe+542A59 Em0061 +275C0 addss 0.01
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 87 CC 75 02 00", 0, 1, ease_add, 0 }, // exe+553015 Em0030 +275CC addss 0.001
      { "F3 0F 59 35 ?? ?? ?? ?? F3 0F 58 B7 BC 75 02 00", 0, 1, ease_share, 6 }, // exe+555556 Em0061 +275BC mulss 0.01
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 87 90 00 00 00", 0, 1, ease_add, 0 }, // exe+5682A2 Em0061 +90 subss 0.03491
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 87 94 00 00 00", 0, 1, ease_add, 0 }, // exe+5682CD Em0061 +94 subss 0.1047
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 87 90 00 00 00", 0, 1, ease_add, 0 }, // exe+56839E Em0061 +90 addss 0.03491
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 94 00 00 00 E8 ?? ?? ?? ?? F3 0F 10 05 ?? ?? ?? ??", 0, 1, ease_add, 0 }, // exe+5683C2 Em0061 +94 addss 0.01745
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 83 90 00 00 00", 0, 4, ease_add, 0 }, // exe+56A940 Em0061 +90 subss 0.03491
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 83 94 00 00 00", 0, 4, ease_add, 0 }, // exe+56A96B Em0061 +94 subss 0.1047
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 90 00 00 00 76 ?? 44 89 BB 90 00 00 00", 0, 1, ease_add, 0 }, // exe+56AA29 Em0061 +90 addss 0.03491
      { "44 89 BB 90 00 00 00 F3 0F 10 83 94 00 00 00 F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 94 00 00 00", 15, 1, ease_add, 0 }, // exe+56AA4D Em0061 +94 addss 0.01745
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 90 00 00 00 76 ?? 44 89 B3 90 00 00 00", 0, 1, ease_add, 0 }, // exe+56C63E Em0061 +90 addss 0.03491
      { "44 89 B3 90 00 00 00 F3 0F 10 83 94 00 00 00 F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 94 00 00 00", 15, 1, ease_add, 0 }, // exe+56C662 Em0061 +94 addss 0.01745
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 90 00 00 00 76 ?? 89 B3 90 00 00 00", 0, 1, ease_add, 0 }, // exe+56D202 Em0061 +90 addss 0.03491
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 94 00 00 00 E8 ?? ?? ?? ?? F3 0F 10 05 ?? ?? ?? ?? 48 8D 4D F7", 0, 1, ease_add, 0 }, // exe+56D225 Em0061 +94 addss 0.01745
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 40 54", 0, 1, ease_add, 0 }, // exe+571DAB Em0061 +54 addss 0.1
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 87 A0 0C 00 00", 0, 1, ease_decay, 0 }, // exe+572E15 Em0061 +CA0 mulss 0.8
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 87 A8 0C 00 00", 0, 1, ease_decay, 0 }, // exe+572E2D Em0061 +CA8 mulss 0.8
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 81 80 00 00 00", 0, 1, ease_share, 0 }, // exe+573B11 Et0021 +80 mulss 0.01
      { "F3 0F 58 0D ?? ?? ?? ?? F3 0F 10 05 ?? ?? ?? ?? 0F 2F C8 0F 28 7C 24 50 F3 0F 11 8F 5C 0C 00 00", 0, 1, ease_add, 1 }, // exe+5751D8 Em2000Parts +C5C addss 0.1
      { "F3 0F 58 0D ?? ?? ?? ?? F3 0F 10 05 ?? ?? ?? ?? 0F 2F C8 0F 28 7C 24 50 F3 0F 11 8B BC 13 00 00", 0, 1, ease_add, 1 }, // exe+57532A Em2100Parts +13BC addss 0.1
      { "F3 0F 58 0D ?? ?? ?? ?? F3 0F 10 05 ?? ?? ?? ?? 0F 2F C8 0F 28 7C 24 50 F3 0F 11 8B E4 15 00 00", 0, 1, ease_add, 1 }, // exe+57601A Em8800Parts +15E4 addss 0.1
      { "F3 0F 58 35 ?? ?? ?? ?? 0F 2F 35 ?? ?? ?? ??", 0, 1, ease_add, 6 }, // exe+58A3C0 Em0061 +CA4 addss 0.015
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 FC 17 00 00", 0, 1, ease_add, 0 }, // exe+5960B5 EmBaseManagerImplement +17FC addss 0.2094
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C7 F3 0F 11 87 C0 75 02 00", 0, 1, ease_add, 0 }, // exe+5AC453 Em0061 +275C0 addss 0.1
      { "F3 0F 59 35 ?? ?? ?? ?? F3 0F 58 B6 BC 75 02 00", 0, 1, ease_share, 6 }, // exe+5B57D0 Em1050 +275BC mulss 0.01
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 28 BC 24 80 00 00 00", 0, 1, ease_add, 0 }, // exe+5B6EF3 Em1050 +275D0 subss 0.01
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 94 00 00 00 E8 ?? ?? ?? ?? F3 44 0F 10 87 BC 75 02 00", 0, 1, ease_add, 0 }, // exe+5B782D Em1050 +94 addss 0.01745
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 18 2D 00 00", 0, 1, ease_add, 0 }, // exe+5BE67D Em1050 +2D18 addss 0.1745
      { "F3 0F 58 05 ?? ?? ?? ?? C1 E8 08", 0, 1, ease_add, 0 }, // exe+5BE6BA Em1050 +2D1C addss 0.2618
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 70 1A 00 00", 0, 1, ease_add, 0 }, // exe+5BF601 Em1050 +1A70 addss 0.03491
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 74 1A 00 00", 0, 1, ease_add, 0 }, // exe+5C1C73 Em1050 +1A74 addss 0.004363
      { "F3 0F 10 87 6C 1A 00 00 F3 0F 58 05", 8, 1, ease_add, 0 }, // exe+5C208F Em4000Core +1A6C addss 0.008727 (the five lasers' sweep, -45 to 45 degrees)
      { "F3 0F 5C 05 ?? ?? ?? ?? 41 0F 2F C0 F3 0F 11 83 C4 75 02 00", 0, 1, ease_add, 0 }, // exe+5CAA24 Em1050 +275C4 subss 0.05
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 83 C4 75 02 00", 0, 1, ease_add, 0 }, // exe+5CB1CD Em1050 +275C4 addss 0.003333
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 C0 75 02 00", 0, 1, ease_add, 0 }, // exe+5CAA97 Em1050 +275C0 addss 0.01745 (sway phase)
      { "F3 0F 58 0D ?? ?? ?? ?? F3 0F 11 8E 8C 14 00 00", 0, 1, ease_add, 1 }, // exe+5CDE4A Em1050 +148C addss 0.01745
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C7 0F 28 BC 24 C0 01 00 00", 0, 1, ease_add, 0 }, // exe+5CF008 Em1050 +275C8 addss 0.003333
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 47 58", 0, 1, ease_decay, 0 }, // exe+5D248E Em0061 +58 mulss 0.98
      { "F3 0F 5C 0D ?? ?? ?? ?? F3 0F 11 8B A8 5E 00 00", 0, 1, ease_add, 1 }, // exe+5EE5EF Em0061 +5EA8 subss 0.1
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 87 30 08 00 00", 0, 1, ease_add, 0 }, // exe+5EE991 BehaviorDrop +830 addss 0.005
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C6 0F 28 74 24 70", 0, 2, ease_add, 0 }, // exe+5EEA85 BehaviorHackingItem +830 addss 0.005
      { "F3 0F 58 05 ?? ?? ?? ?? 41 0F 2F C0 F3 0F 11 83 54 C0 02 00", 0, 1, ease_add, 0 }, // exe+5EF594 BehaviorItem +2C054 addss 0.01
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 68 08 00 00 E8 ?? ?? ?? ?? 0F 28 C8 F3 0F 10 83 6C 08 00 00 F3 0F 58 05 ?? ?? ?? ?? E9 ?? ?? ?? ??", 0, 1, ease_add, 0 }, // exe+5F629F BehaviorFish +868 addss 0.03665
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 68 08 00 00 E8 ?? ?? ?? ?? 0F 28 C8 F3 0F 10 83 6C 08 00 00 F3 0F 58 05 ?? ?? ?? ?? EB ??", 0, 1, ease_add, 0 }, // exe+5F62F4 BehaviorFish +868 addss 0.0733
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 68 08 00 00 E8 ?? ?? ?? ?? 0F 28 C8 F3 0F 10 83 6C 08 00 00 F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 6C 08 00 00", 0, 1, ease_add, 0 }, // exe+5F6346 BehaviorFish +868 addss 0.1222
      { "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 58 0D ?? ?? ?? ??", 0, 1, ease_add, 0 }, // exe+60CF6C Et2000 +2CEF8 subss 0.08727
      { "F3 0F 58 0D ?? ?? ?? ?? F3 0F 11 83 F8 CE 02 00", 0, 1, ease_add, 1 }, // exe+60CF74 Et2000 +2CEFC addss 0.08727
      { "F3 0F 58 05 ?? ?? ?? ?? 48 8B D6", 0, 1, ease_add, 0 }, // exe+6448B2 BehaviorCommunChara +884 addss 0.05
      { "F3 0F 58 05 ?? ?? ?? ?? 41 0F 2F C0 F3 0F 11 86 30 43 00 00 76 ?? C7 86 30 43 00 00 00 00 80 3F F3 0F 10 86 90 0C 00 00", 0, 1, ease_add, 0 }, // exe+67361F BehaviorTransporterBa +4330 addss 0.01
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 86 60 43 00 00 E8 ?? ?? ?? ?? 41 0F 28 D8", 0, 1, ease_add, 0 }, // exe+673C7E BehaviorTransporterBa +4360 addss 0.1396
      { "F3 0F 58 05 ?? ?? ?? ?? 41 0F 2F C0 F3 0F 11 86 30 43 00 00 76 ?? C7 86 30 43 00 00 00 00 80 3F F3 0F 10 86 60 43 00 00", 0, 1, ease_add, 0 }, // exe+673F7C BehaviorTransporterBa +4330 addss 0.01
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 86 60 43 00 00 E8 ?? ?? ?? ?? F3 0F 10 8E 28 43 00 00", 0, 1, ease_add, 0 }, // exe+673FA4 BehaviorTransporterBa +4360 addss 0.1047
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 77 54", 0, 1, ease_add, 0 }, // exe+676737 BehaviorFunnel +423C addss 0.05
      { "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4B 48 F3 0F 11 4B 48", 0, 1, ease_share, 1 }, // exe+67CD7A Em0040 +48 mulss 0.15
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 88 00 00 00", 0, 1, ease_add, 0 }, // exe+6820EC Em2000 +88 addss 0.2094
      { "F3 0F 59 35 ?? ?? ?? ?? F3 0F 58 71 44", 0, 1, ease_share, 6 }, // exe+682D20 Em2100Parts +44 mulss 0.3
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 60 C6 02 00", 0, 1, ease_add, 0 }, // exe+683675 Em3000 +2C660 addss 0.2618
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 81 84 00 00 00", 0, 1, ease_add, 0 }, // exe+68DA3E HackingEnemy +84 addss 0.005
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 94 00 00 00 E8 ?? ?? ?? ?? F3 0F 11 87 94 00 00 00", 0, 1, ease_add, 0 }, // exe+691E7F Em8001 +94 addss 0.03491
      { "F3 0F 5C 05 ?? ?? ?? ?? 48 8D 93 00 0E 00 00 48 8D 8B F0 0D 00 00 F3 0F 11 83 04 0E 00 00 E8 ?? ?? ?? ?? 48 8B CB", 0, 1, ease_add, 0 }, // exe+6C0036 Em0061 +E04 subss 0.01
      { "F3 0F 5C 05 ?? ?? ?? ?? 48 8D 93 00 0E 00 00 48 8D 8B F0 0D 00 00 F3 0F 11 83 04 0E 00 00 E8 ?? ?? ?? ?? F3 0F 10 83 80 12 00 00", 0, 1, ease_add, 0 }, // exe+6C026D Em0061 +E04 subss 0.01
      { "0F 8C ?? ?? ?? ?? F3 0F 10 87 04 0E 00 00 4C 8D 87 C0 00 00 00 F3 0F 5C 05 ?? ?? ?? ?? 48 8D 97 00 0E 00 00", 21, 1, ease_add, 0 }, // exe+6C0671 Em0061 +E04 subss 0.01
      { "0F 85 ?? ?? ?? ?? F3 0F 10 87 04 0E 00 00 4C 8D 87 C0 00 00 00 F3 0F 5C 05 ?? ?? ?? ?? 48 8D 97 00 0E 00 00", 21, 1, ease_add, 0 }, // exe+6C0DB8 Em0061 +E04 subss 0.01
      { "F3 0F 5C 0D ?? ?? ?? ?? F3 0F 11 87 88 3E 00 00", 0, 1, ease_add, 1 }, // exe+6C1F83 Em0061 +3E8C subss 0.01
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 83 A4 0C 00 00", 0, 1, ease_add, 0 }, // exe+6C49A0 Em0061 +CA4 addss 0.02
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 46 48", 0, 1, ease_share, 0 }, // exe+6CA0EE HackingEnemy +48 mulss 0.15
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 E0 C3 02 00", 0, 1, ease_add, 0 }, // exe+6D9568 Em0110 +2C3E0 addss 0.01745
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 86 04 0E 00 00", 0, 1, ease_add, 0 }, // exe+6E4F20 WalkStateEnemy +E04 subss 0.005
      { "F3 0F 58 0D ?? ?? ?? ?? 0F 2F C8 F3 0F 11 8B 04 3A 00 00", 0, 1, ease_add, 1 }, // exe+6EDCAC WalkStateEnemy +3A04 addss 0.2
      { "F3 0F 58 0D ?? ?? ?? ?? 0F 2F C8 F3 0F 11 8B 00 3A 00 00", 0, 1, ease_add, 1 }, // exe+6EFCD5 WalkStateEnemy +3A00 addss 0.2
      { "F3 0F 58 0D ?? ?? ?? ?? 0F 2F C8 F3 0F 11 8F 10 3A 00 00", 0, 1, ease_add, 1 }, // exe+6F83C8 WalkStateEnemy +3A10 addss 0.2
      { "F3 0F 59 15 ?? ?? ?? ?? F3 0F 11 91 98 47 02 00", 0, 1, ease_decay, 2 }, // exe+6FF47C NPCManagerImplement +24798 mulss 0.9
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 83 94 00 00 00 F3 0F 11 8B 90 00 00 00 FF 90 ?? ?? ?? ??", 0, 1, ease_decay, 0 }, // exe+71309F Pl0013 +94 mulss 0.98
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 83 94 00 00 00 F3 0F 11 8B 90 00 00 00 E8 ?? ?? ?? ??", 0, 1, ease_decay, 0 }, // exe+713169 Pl0013 +94 mulss 0.9
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 81 80 00 00 00 F3 0F 10 81 84 00 00 00", 0, 1, ease_decay, 0 }, // exe+71329A Pl0013 +80 mulss 0.9
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 81 84 00 00 00", 0, 1, ease_decay, 0 }, // exe+7132B2 Pl0013 +84 mulss 0.9
      { "F3 0F 5C 0D ?? ?? ?? ?? F3 0F 11 4F 54", 0, 1, ease_add, 1 }, // exe+714470 Pl1000JetComeInStateNP +54 subss 0.1
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 43 70", 0, 1, ease_add, 0 }, // exe+714551 Pl1000JetComeInStateNP +70 addss 0.02
      { "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4F 60", 0, 1, ease_share, 1 }, // exe+714732 Pl1000JetComeOutStateN +60 mulss 0.01
      { "F3 0F 5C 0D ?? ?? ?? ?? F3 0F 11 4B 54 83 BB 94 12 00 00 00", 0, 1, ease_add, 1 }, // exe+714945 Pl1000JetComeOutStateN +54 subss 0.1
      { "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4B 60", 0, 1, ease_share, 1 }, // exe+71570B Pl1001ComeOutStateNPC +60 mulss 0.01
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 43 4C", 0, 1, ease_add, 0 }, // exe+719A47 WarpStateNPC +4C subss 0.05
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C7 F3 0F 11 43 4C", 0, 1, ease_add, 0 }, // exe+719A66 WarpStateNPC +4C addss 0.05
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 10 0D ?? ?? ?? ?? 0F 2F C1 F3 0F 11 87 88 00 00 00", 0, 1, ease_add, 0 }, // exe+71AED2 WarpStateNPC +88 addss 0.01
      { "F3 0F 5C 05 ?? ?? ?? ?? 41 0F 2F C1 F3 0F 11 83 A0 03 00 00", 0, 1, ease_add, 0 }, // exe+736FE5 cCameraShakeAxis +3A0 subss 0.005
      // Static audit 2026-12-12 (in-place position adds with a per-frame factor):
      { "F3 0F 59 1D ?? ?? ?? ?? F3 0F 58 D8 F3 0F 11 9B 78 1A 00 00", 0, 1, ease_share, 3 }, // exe+4C2CF2 Pl0000 state 0x9A +1A78 mulss 0.02
      { "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D0 F3 0F 10 83 58 0C 00 00", 0, 1, ease_share, 2 }, // exe+46F222 Baa020 +C54 mulss 0.1
      { "F3 0F 59 1D ?? ?? ?? ?? F3 0F 58 D8 F3 0F 11 9B 58 0C 00 00", 0, 1, ease_share, 3 }, // exe+46F242 Baa020 +C58 mulss 0.1
      { "F3 0F 59 35 ?? ?? ?? ?? F3 0F 58 F0 0F 28 D6 F3 0F 11 B3 20 1B 00 00", 0, 1, ease_share, 6 }, // exe+5972F7 EmBaseManagerImplement +1B20 mulss 0.01 (offset from the parent)
    };

    size_t found = 0, used = 0;

    for (const auto& t : list)
    {
      auto sites = FindAll ("Entity ease", t.pattern, t.offset, t.count);

      found += sites.empty () ? 0 : 1;

      for (auto* site : sites)
      {
        uint8_t* stub = nullptr;

        const bool rip = site [0] == 0xF3 && site [1] == 0x0F && (site [3] & 0xC7) == 0x05 &&
                         ((site [3] >> 3) & 7) == t.xmm;

        if (rip)
        {
          switch (t.kind)
          {
            case ease_add:   stub = BuildRateAddScaledRipAny (e, site);                            break;
            case ease_decay: stub = site [2] == 0x59 && t.xmm != 1 ? BuildRateDecayFloat (e, site)  : nullptr; break;
            case ease_share: stub = site [2] == 0x59               ? BuildRateRipScale (e, site, t.xmm) : nullptr; break;
          }
        }

        if (stub != nullptr) { jumps.push_back ({ site, stub, 8 }); ++used; }
        else SK_LOGi0 (L"Entity ease %hs: unexpected instruction, skipped", t.pattern);
      }
    }

    SK_LOGi0 (L"Entity eases: %zu of %zu patterns found, %zu sites", found, std::size (list), used);

    finish (rate_eases, used > 0);
  }

  // Frame step rounding: see RoundFrameStep (2021+ code).  A function hook, not a stub.
  {
    auto fn = FindAll ("Frame time measure",
      "48 89 5C 24 10 57 48 83 EC 30 48 8B D9 0F 29 74 24 20 48 8D 4C 24 40 0F 28 F2 8B FA FF 15", 0);

    bool ok = all ({ &fn });

    if (ok)
    {
      ok = MH_OK == SK_CreateFuncHook ( L"NieR:Automata Frame Time", fn [0], FrameTime_Detour,
                                          static_cast_p2p <void> (&FrameTime_Original) );
      if (ok)
      {
        MH_QueueEnableHook (fn [0]);
        SK_ApplyQueuedHooks ();
      }
    }

    finish (rate_steplock, ok);
  }

  // Cloth and hair: see RunCloth.  A function hook, not a stub.  The pattern is in the function's checks at
  //   the start (which also has most of the fields' offsets); the Compat build's start differs
  {
    auto checks = FindAll ("Cloth update",
      "48 83 79 28 00 0F 84 ?? ?? ?? ?? F6 80 C4 05 00 00 03 74 0F 45 33 ED 4C 89 A9 10 0B 00 00 E9 ?? ?? ?? ?? "
      "F7 80 C0 05 00 00 00 00 10 00 0F 85 ?? ?? ?? ?? 48 8B 81 18 0B 00 00 48 85 C0 74 10 "
      "F7 80 C0 05 00 00 00 00 10 00 0F 85 ?? ?? ?? ?? 8B 81 04 0C 00 00", 0);
    auto bones  = FindAll ("Cloth points' bones",
      "48 69 F0 30 01 00 00 48 03 77 28 48 8B 9E 10 01 00 00 48 8D 8E 90 00 00 00", 0);
    auto limit  = FindAll ("Cloth angle limits",  "F3 0F 10 8F 38 0B 00 00 0F 28 C6", 0);
    auto pull   = FindAll ("Cloth pull back",     "0F 2F BF 74 0B 00 00", 0);
    auto rounds = FindAll ("Cloth rounds",        "66 44 3B BF 44 0B 00 00 0F 83", 0);
    auto follow = FindAll ("Cloth follow",
      "F3 0F 10 9F C4 0B 00 00 8B C3 4C 69 C0 30 01 00 00 4C 03 47 28 F3 41 0F 10 80 24 01 00 00", 0);

    bool ok = all ({ &checks, &bones, &limit, &pull, &rounds, &follow });

    if (ok)
    {
      static constexpr uint8_t start  [] = { 0x40, 0x55, 0x57, 0x48, 0x8D, 0xAC, 0x24 };             // push rbp | push rdi | lea rbp,[rsp-..]
      static constexpr uint8_t compat [] = { 0x48, 0x8B, 0xC4, 0x44, 0x89, 0x40, 0x18, 0x55, 0x57 }; // mov rax,rsp | mov [rax+18h],r8d | push rbp | push rdi

      uint8_t* fn = nullptr;

      for (ptrdiff_t back = 1; back <= 0x80 && fn == nullptr; ++back)
      {
        uint8_t* at = checks [0] - back;

        if (memcmp (at, start, sizeof (start)) == 0 || memcmp (at, compat, sizeof (compat)) == 0)
          fn = at;
      }

      ok = fn != nullptr &&
           MH_OK == SK_CreateFuncHook ( L"NieR:Automata Cloth Update", fn, Cloth_Detour,
                                          static_cast_p2p <void> (&Cloth_Original) );
      if (ok)
      {
        MH_QueueEnableHook (fn);
        SK_ApplyQueuedHooks ();
      }
    }

    finish (rate_cloth, ok);
  }

  // Material clock: see MaterialClock_Detour (2021+ code).  A function hook, not a stub.
  {
    auto fn = FindAll ("Material clock",
      "0F B7 05 ?? ?? ?? ?? 69 C8 10 0E 00 00 66 0F 6E C1 0F 5B C0 F3 0F 59 05 ?? ?? ?? ?? "
      "F3 0F 58 05 ?? ?? ?? ?? C3", 0);

    bool ok = all ({ &fn });

    if (ok)
    {
      uint8_t* at = fn [0];

      material_clock.hours  = reinterpret_cast <const uint16_t *> (at +  7 + *reinterpret_cast <int32_t *> (at +  3));
      material_clock.frames = reinterpret_cast <const float    *> (at + 36 + *reinterpret_cast <int32_t *> (at + 32));

      // Its one caller reads the play time's update count first, for the shaders (Steam's 2021
      //   and 2026 builds, the Store's): movss xmm6,[count] | call clock | movss [...],xmm6
      auto caller = FindAll ("Material clock's caller",
        "F3 0F 10 35 ?? ?? ?? ?? E8 ?? ?? ?? ?? F3 0F 11 35 ?? ?? ?? ?? 0F 28 74 24 20 F3 0F 11 05", 0);

      if (caller.size () == 1 && caller [0] + 13 + *reinterpret_cast <int32_t *> (caller [0] + 9) == at)
        material_clock.updates =
          reinterpret_cast <const float *> (caller [0] + 8 + *reinterpret_cast <int32_t *> (caller [0] + 4));

      if (material_clock.updates == nullptr)
        SK_LOGi0 (L"Material clock: no update count; it stops at 99:59:59 as the game's");

      ok = MH_OK == SK_CreateFuncHook ( L"NieR:Automata Material Clock", at, MaterialClock_Detour,
                                          static_cast_p2p <void> (&MaterialClock_Original) );
      if (ok)
      {
        MH_QueueEnableHook (at);
        SK_ApplyQueuedHooks ();
      }
    }

    finish (rate_matclock, ok);
  }

  // Scene clock: see SceneClock_Detour (2021+ code).  A function hook and one instruction (the
  //   Store's build keeps the scene manager in rbp, the Steam builds in rbx)
  {
    auto site = FindAll ("Scene clock step",
      "E8 ?? ?? ?? ?? F3 0F 10 ?? 58 0F 57 C9 0F 2F D1 76 0F 0F 28 C8 F3 0F 5C CA "
      "F3 0F 59 0D ?? ?? ?? ?? F3 0F 11 ?? 5C F3 0F 11 ?? 58", 0);

    bool ok = all ({ &site });

    if (ok)
    {
      uint8_t* clock = DecodeRipTarget (site [0], 1, 5);
      uint8_t* load  = site [0] + 25; // mulss xmm1,[0.001]

      e.p = reinterpret_cast <uint8_t *> ((reinterpret_cast <uintptr_t> (e.p) + 15) & ~uintptr_t { 15 });

      scene_clock.step  = reinterpret_cast <float *> (e.p);
     *scene_clock.step  = 1.0f / 60.0f;
      e.p              += 16;

      const intptr_t rel =
        reinterpret_cast <intptr_t> (scene_clock.step) - reinterpret_cast <intptr_t> (load + 8);

      ok = rel >= INT32_MIN && rel <= INT32_MAX &&
           MH_OK == SK_CreateFuncHook ( L"NieR:Automata Scene Clock", clock, SceneClock_Detour,
                                          static_cast_p2p <void> (&SceneClock_Original) );
      if (ok)
      {
        MH_QueueEnableHook (clock);
        SK_ApplyQueuedHooks ();

        // movss xmm1,[step]: the opcode first (until the offset follows, that loads 0.001: a 1 ms
        //   step for a frame), then the offset in one store where it can be
        WriteByte (load + 2, 0x10);

        const auto disp = static_cast <int32_t> (rel);

        if (! StoreDisp (load + 4, disp))
          WriteCode (load + 4, &disp, 4);
      }
    }

    finish (rate_sceneclock, ok);
  }

  // Script signals: signal history, see SignalListRotate
  {
    auto clear  = FindAll ("Signal list clear",   "48 8B 4B 28 E8 ?? ?? ?? ?? 90 48 8B CB", 4);
    auto store  = FindAll ("Signal store",        "4C 8D 47 18 48 8D 57 08 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? E9", 8);
    auto check  = FindAll ("Script check? test",
      "49 8B 00 48 8B D9 48 8B 48 28 48 85 C9 75 1B 33 C0 89 44 24 28 89 44 24 20 48 8B C3 0F 10 44 24 20 0F 11 03 48 83 C4 30 5B C3 E8", 0x2A, 2);

    bool ok = all ({ &clear, &store, &check });

    uint8_t* check_site = nullptr;

    if (ok)
    {
      signals.store     = DecodeRipTarget (store [0], 3, 7);
      signals.clear     = reinterpret_cast <SignalListClear_pfn> (DecodeRipTarget (clear [0], 1, 5));

      // Two copies of the check? method; the PuidCondition one calls the function
      //   that holds the signal test found above
      for (uint8_t* site : check)
      {
        uint8_t* fn = DecodeRipTarget (site, 1, 5);

        if (fn < store [0] && store [0] - fn < 0x400)
        {
          check_site    = site;
          signals.check = reinterpret_cast <SignalCheck_pfn> (fn);
        }
      }

      ok = check_site != nullptr;
    }

    // Script condition objects: the constructor allocates the 0x40-byte condition,
    //   zeroes it and sets it as the object's data
    auto make = FindAll ("Script condition alloc",
      "BA 40 00 00 00 48 8B CE E8 ?? ?? ?? ?? 48 8B F8 33 DB 89 18 48 89 58 08 89 58 10 "
      "89 58 18 48 89 58 20 89 58 28 89 58 30 48 89 58 38 49 8B 04 24 48 8D 0D", 8);

    ok = ok && all ({ &make });

    if (ok)
      signals.cond_alloc = reinterpret_cast <SignalCondAlloc_pfn> (DecodeRipTarget (make [0], 1, 5));

    // Both lists must be the game's inline list type: data at +20h, 0xC00 entries
    if (ok)
    {
      for (uint8_t* list : { SignalWriteList (), SignalReadList () })
      {
        ok = ok && list != nullptr &&
             *reinterpret_cast <uint8_t **> (list + 0x08) == list + 0x20 &&
             *reinterpret_cast <uint64_t *> (list + 0x18) == 0xC00;
      }
    }

    // The history lists: copies of an empty list
    constexpr size_t list_size = 0x20 + 0xC00 * 0x28 + 8;

    if (ok)
    {
      const uint8_t* model = SignalWriteList ();

      for (auto& h : signals.ring)
      {
        auto* list =
          static_cast <uint8_t *> (VirtualAlloc (nullptr, list_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));

        if (list == nullptr)
        {
          ok = false;
          break;
        }

        memcpy (list,                     model,                     0x20);
        memcpy (list + list_size - 8,     model + list_size - 8,     8);

        *reinterpret_cast <uint8_t **> (list + 0x08) = list + 0x20;
        *reinterpret_cast <uint64_t *> (list + 0x10) = 0;

        h = { list, 0 };
      }
    }

    if (ok)
    {
      // Calls into C++ through near jumps: jmp [rip+0] | dq target
      auto thunk = [&](const void* target)
      {
        uint8_t* t = e.p;
        e.bytes ({ 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 });
        memcpy (e.p, &target, 8);
        e.p += 8;
        return t;
      };

      std::vector <std::pair <uint8_t*, const void*>> calls =
      {
        { clear [0],      reinterpret_cast <const void *> (SignalListRotate)      },
        { check_site,     reinterpret_cast <const void *> (SignalCheck_Detour)    },
        { make [0],       reinterpret_cast <const void *> (SignalCondAlloc_Detour) }
      };

      for (auto [site, target] : calls)
      {
        const auto rel32 = static_cast <int32_t> (thunk (target) - (site + 5));
        WriteCode (site + 1, &rel32, 4);
      }

      signals.ready = true;
    }

    finish (rate_signals, ok);
  }

  // Script event triggers: kept signals, see TriggerLatchScan
  {
    auto site = FindAll ("Trigger signal test",  "4C 8B C7 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 84 C0 74 ?? 0F 10", 0);
    auto head = FindAll ("Script manager list",  "4C 8B 2D ?? ?? ?? ?? 48 8D 35 ?? ?? ?? ?? 4D 85 ED 0F 84",      0);
    auto next = FindAll ("Script manager next",  "48 8B BF A8 21 00 00 E9",                                       0);
    auto list = FindAll ("Script manager triggers", "48 8B 7B 20 4C 8B 43 28 4E 8D 0C C7",                         0);

    bool ok = signals.ready && all ({ &site, &head, &next, &list });

    // The test must be on the signal store found above
    ok = ok && DecodeRipTarget (site [0] + 3, 3, 7) == signals.store;

    if (ok)
    {
      uint8_t* call = site [0] + 10;

      triggers.test     = reinterpret_cast <TriggerSignalTest_pfn> (DecodeRipTarget (call, 1, 5));
      triggers.managers = reinterpret_cast <uint8_t **>            (DecodeRipTarget (head [0], 3, 7));

      uint8_t* t = e.p;
      e.bytes ({ 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 });
      const void* target = reinterpret_cast <const void *> (TriggerSignalTest_Detour);
      memcpy (e.p, &target, 8);
      e.p += 8;

      const auto rel32 = static_cast <int32_t> (t - (call + 5));
      WriteCode (call + 1, &rel32, 4);

      triggers.ready = true;
    }

    finish (rate_triggers, ok);
  }

  // Script scene ends, see SceneTotal_Detour.  lea rcx,[rdi+50h] | call time | movaps xmm6,xmm0 |
  //   lea rcx,[rdi+50h] | call length | sub eax,2 | movd xmm1,eax | cvtdq2ps | comiss xmm6,xmm1 | jb
  {
    auto site  = FindAll ("Script scene end test",
      "48 8D 4F 50 E8 ?? ?? ?? ?? 0F 28 F0 48 8D 4F 50 E8 ?? ?? ?? ?? 83 E8 02 66 0F 6E C8 0F 5B C9 0F 2F F1 0F 82", 0);

    // The scene's update: mov edx,[rbx+ACh] (its clock's flags) | test dl,dl | js | bt edx,11h | ...
    auto flags = FindAll ("Scene clock flags",
      "8B 93 AC 00 00 00 84 D2 78 ?? 0F BA E2 11 73 ?? 0F BA E2 0C 72", 0);

    bool ok = all ({ &site, &flags });

    if (ok)
    {
      uint8_t* call  = site [0] + 16;
      uint8_t* total = DecodeRipTarget (call, 1, 5);

      // xor r10d,r10d | lea rdx,[first slot's part]
      ok = total != nullptr && memcmp (total, "\x45\x33\xD2\x48\x8D\x15", 6) == 0;

      if (ok)
      {
        scene_ends.total = reinterpret_cast <SceneTotal_pfn> (total);
        scene_ends.time  = reinterpret_cast <SceneTime_pfn>  (DecodeRipTarget (site [0] + 4, 1, 5));
        scene_ends.slots = DecodeRipTarget (total + 3, 3, 7) - 0x0C;

        uint8_t* t = e.p;
        e.bytes ({ 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 }); // jmp [rip+0] | dq target
        const void* target = reinterpret_cast <const void *> (SceneTotal_Detour);
        memcpy (e.p, &target, 8);
        e.p += 8;

        const auto rel32 = static_cast <int32_t> (t - (call + 5));
        WriteCode (call + 1, &rel32, 4);
      }
    }

    finish (rate_sceneends, ok);
  }

  // Route ends: a character on a set path has reached its last point from 1.5 m away, and walks on for
  //   the two frames it takes to stop.  That is 7 cm at 60 FPS, half at 120, so it stops short.  The
  //     priest in the Abandoned Factory who calls the lift ends up 2 to 5 cm inside the spot that does
  //       it at 60 FPS, and always outside above about 115: the lift never comes (a player's soft-lock).
  //         Enemies, the priest with them, have this in their own update, NPCs the same in a state
  //           (RequestRouteStateNPC).
  //   Where the priest stopped, the spot's edge at -423.166 (2026-12-20): 60 FPS -423.141, 120 FPS
  //     -423.175, 190 FPS -423.188.  With this: 60 FPS -423.149, 120 FPS -423.140, 190 FPS -423.139.
  //       NPCs were only tested as code.
  {
    auto npc = FindAll ("Route end (NPC)",
      "0F 83 ?? ?? ?? ?? 44 89 73 40 44 8B 43 44 BA EA 96 B4 1A 48 8B CF E8 ?? ?? ?? ?? BD FF FF FF FF 83 7B 60 00 "
      "41 0F 44 ED 03 6B 44 48 8D 4B 68 E8", 6);
    auto enemy = FindAll ("Route end (enemy)",
      "0F 84 ?? ?? ?? ?? 44 89 BF EC 0B 00 00 44 8B 87 F0 0B 00 00 BA EA 96 B4 1A 48 8B CF E8 ?? ?? ?? ?? "
      "83 BF 10 0C 00 00 00 41 0F 44 F4 03 B7 F0 0B 00 00 48 8B CB E8", 6);

    const bool ok = all ({ &npc, &enemy });

    if (ok)
    {
      jumps.push_back ({ npc   [0], BuildRateRouteEnd (e, npc   [0], 8, DecodeRipTarget (npc   [0] + 41, 1, 5), true),  8 });
      jumps.push_back ({ enemy [0], BuildRateRouteEnd (e, enemy [0], 7, DecodeRipTarget (enemy [0] + 47, 1, 5), false), 7 });
    }

    finish (rate_routeends, ok);
  }

  // Menu list widgets (Items list and others): a scroll or highlight step runs while a
  //   progress value goes up by 1.0 per frame to its length (5 for the list scroll).  At 60
  //     FPS that is 83 ms, longer than the 50 ms key repeat, so held keys scrolled slower
  //       than at 120 FPS.  movss xmm1,[progress] | movss xmm0,[length] | comiss | jae |
  //         addss xmm1,xmm6 | jmp | movaps xmm1,xmm0 | add eax,-4 | movss [progress],xmm1
  //  * The step ends once progress > length - 1.0 (two tests per widget update, 10 in all)
  {
    auto add = FindAll ("Menu list progress",
      "F3 0F 10 ?? ?? ?? 00 00 F3 0F 10 ?? ?? ?? 00 00 0F 2F C8 73 06 F3 0F 58 CE EB 03 0F 28 C8 83 C0 FC F3 0F 11", 21, 5);

    auto end = FindAll ("Menu list step end",
      "F3 0F 10 ?? ?? ?? 00 00 F3 0F 5C C6 0F 2F ?? ?? ?? 00 00 77 ?? C7", 0, 10);

    const bool ok = ui_frame_time != nullptr && all ({ &add, &end });

    if (ok)
    {
      for (auto* p : add)
        jumps.push_back ({ p, BuildRateMenuListAdd (e, p), 6 });
      for (auto* p : end)
        jumps.push_back ({ p, BuildRateMenuListEnd (e, p), 12 });
    }

    finish (rate_menulist, ok);
  }

  // Settings rows whose value is too wide for its box (Select Monitor's display name) scroll
  //   it 2.0 px per frame: lea rcx,[rsp+30h] | call | movss xmm0,[rbx+ofs] | addss xmm0,[2.0] |
  //     movss [rbx+ofs],xmm0, then the wrap test (comiss, flags set there).  Three row types,
  //       exe+998F63 / 999333 / 999DCD in the 2026 Steam build; 3 matches in every build.
  {
    auto add = FindAll ("Settings text scroll",
      "48 8D 4C 24 30 E8 ?? ?? ?? ?? F3 0F 10 83 ?? 00 00 00 F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 ?? 00 00 00", 18, 3);

    bool ok = ui_frame_time != nullptr && all ({ &add });

    for (auto* p : add)
      ok = ok && *reinterpret_cast <const float *> (DecodeRipTarget (p, 4, 8)) == 2.0f;

    if (ok)
    {
      for (auto* p : add)
        jumps.push_back ({ p, BuildRateUiAddConst (e, p), 8 });
    }

    finish (rate_marquee, ok);
  }

  // The same rows' delays and the back-and-forth variant (all three counted in frames, 2017
  //   debug build has other code):
  //  * 15 frames before the text starts to scroll: mov qword [rbx+94h or B4h],0Fh (3 sites)
  //  * 90 frames at each end of the back-and-forth scroll: mov dword [rbx+90h],5Ah (2 sites)
  //  * Its step, movss xmm1,[2.0] then +/- xmm1 to [rbx+94h] (exe+9981DE in the 2026 Steam build)
  {
    auto delay = FindAll ("Settings text scroll delay",
      "C7 80 30 02 00 00 00 00 00 00 48 C7 83 ?? 00 00 00 0F 00 00 00 48 8D 4B 40", 10, 3);

    auto pause = FindAll ("Settings text scroll pause",
      "C7 83 90 00 00 00 5A 00 00 00 C7 83 98 00 00 00", 0, 2);

    auto pp    = FindAll ("Settings text scroll back and forth",
      "F3 0F 10 0D ?? ?? ?? ?? 83 BB 98 00 00 00 00 74 06 F3 0F 58 F1 EB 04 F3 0F 5C F1 F3 0F 11 B3 94 00 00 00", 0, 1);

    bool ok = ui_frame_time != nullptr && all ({ &delay, &pause, &pp });

    ok = ok && *reinterpret_cast <const float *> (DecodeRipTarget (pp [0], 4, 8)) == 2.0f;

    if (ok)
    {
      for (auto* p : delay) jumps.push_back ({ p, BuildRateUiFramesRbx (e, p), 11 });
      for (auto* p : pause) jumps.push_back ({ p, BuildRateUiFramesRbx (e, p), 10 });

      jumps.push_back ({ pp [0], BuildRateUiPingPong (e, pp [0]), 27 });
    }

    finish (rate_marqueepp, ok);
  }

  // UI fades: the update shared by about 170 UI classes (menus, HUD, dialogs; UIAppWorkBase,
  //   exe+870C90 in the 2026 Steam build) eases the alpha +74 10% of the way to +78 a frame, so
  //     every fade ran twice as fast at 120 FPS (emulated, not yet measured in game).  The share
  //       is chase-corrected with the UI step, which keeps running in menus.  movss xmm6,[rbx+78h] |
  //         ucomiss | je | subss xmm6,xmm0 | ... | mulss xmm6,[0.1] | addss xmm6,xmm0 | movss
  //           [rbx+74h],xmm6.  One match in every build.
  {
    auto fade = FindAll ("UI fade share",
      "F3 0F 10 73 78 0F 2E F0 74 ?? F3 0F 5C F0 48 89 7C 24 40 48 8D 4B 40 F3 0F 59 35 ?? ?? ?? ?? F3 0F 58 F0 F3 0F 11 73 74", 23);

    // UIAllPurpose has its own copy of that update (exe+870BD0).  The mini-map's zoom and height
    //   (UIMiniMap +90 and +A0, exe+942140) go 5% of the way a frame.
    auto own  = FindAll ("UIAllPurpose fade share",
      "F3 0F 5C F0 48 8D 4B 40 F3 0F 59 35 ?? ?? ?? ?? F3 0F 58 F0 F3 0F 11 73 74 E8 ?? ?? ?? ?? 85 C0 75 ?? 48 8D 4B 40 E8 ?? ?? ?? ?? F3 0F 11 70 5C", 8);
    auto map0 = FindAll ("Mini-map share (+A0)",
      "F3 0F 59 0D ?? ?? ?? ?? F3 44 0F 59 35 ?? ?? ?? ??", 0);
    auto map1 = FindAll ("Mini-map share (+90)",
      "F3 44 0F 59 35 ?? ?? ?? ?? F3 0F 11 8F A4 00 00 00", 0);

    bool ok = ui_frame_time != nullptr && all ({ &fade, &own, &map0, &map1 });

    ok = ok && ReadRipFloat (fade [0], 4, 8) == 0.1f && ReadRipFloat (own [0], 4, 8) == 0.1f;

    if (ok) // mulss xmm6,[0.1] | chase (UI step)
    {
      uint8_t* ui_chase = BuildRateChase (e, false, true);

      jumps.push_back ({ fade [0], BuildRateChaseRipMul (e, ui_chase, fade [0]), 8 });
      jumps.push_back ({ own  [0], BuildRateChaseRipMul (e, ui_chase, own  [0]), 8 });

      uint8_t* stub0 = BuildRateOperand (e, ui_chase, map0 [0], 8, rate_share);
      uint8_t* stub1 = BuildRateOperand (e, ui_chase, map1 [0], 9, rate_share);

      ok = stub0 != nullptr && stub1 != nullptr;

      if (ok)
      {
        jumps.push_back ({ map0 [0], stub0, 8 });
        jumps.push_back ({ map1 [0], stub1, 9 });
      }
    }

    finish (rate_uifade, ok);
  }

  // UI timers stepped once per frame by the game's time scale getter (exe+14BB20 in the 2026 Steam
  //   build): it returns the global timer's +10, which stays 1.0 at any frame rate (measured in
  //     game: 1.0 at 120 FPS, while the step +1C was 0.5), so they ran twice as fast at 120 FPS
  //       (emulated, not yet measured in game).  Ten calls, each after lea rcx,[timer]: the novel
  //         window (UICoreMenuItemNovelWindow, +348), the weapon exchange (+98, +9C) and weapon
  //           list (+9A4, +998) menus, and exe+8B7560 (+3A0).  Each goes to a wrapper that
  //             multiplies the result by the UI step.  The getter's one other user, a thunk on an
  //               object's own timer (exe+7519B0), is left alone.  Same ten calls in every build.
  {
    auto getter = FindAll ("Time scale getter",
      "48 8B 01 48 85 C0 75 09 F3 0F 10 05 ?? ?? ?? ?? C3 F3 0F 10 40 10 C3", 0);

    uint8_t* get = getter.empty () ? nullptr : getter [0];

    auto up    = FindCallsTo ("UI timer count-up",
      "E8 ?? ?? ?? ?? F3 0F 58 ?? ?? ?? 00 00 48 8D ?? 40 F3 0F 11", 0, get, 6);
    auto down  = FindCallsTo ("UI timer countdown",
      "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? F3 0F 10 ?? ?? ?? 00 00 F3 0F 5C C8", 7, get, 2);
    auto down8 = FindCallsTo ("UI timer countdown (xmm8)",
      "48 8D 0D ?? ?? ?? ?? 44 0F 29 44 24 20 E8 ?? ?? ?? ?? F3 0F 10 ?? ?? ?? 00 00 45 0F 57 C0 F3 0F 5C C8", 13, get, 2);

    bool ok = ui_frame_time != nullptr && all ({ &getter, &up, &down, &down8 });

    // Each call is on the global timer: lea rcx,[timer] right before it, or before a
    //   movaps [rsp+20h],xmm8
    auto on_timer = [&](uint8_t* call)
    {
      static constexpr uint8_t movaps [] = { 0x44, 0x0F, 0x29, 0x44, 0x24, 0x20 };

      uint8_t* lea = (memcmp (call - 6, movaps, sizeof (movaps)) == 0) ? call - 13 : call - 7;

      return lea [0] == 0x48 && lea [1] == 0x8D && lea [2] == 0x0D && DecodeRipTarget (lea, 3, 7) == timer;
    };

    for (auto* list : { &up, &down, &down8 })
      for (auto* c : *list)
        ok = ok && on_timer (c);

    if (ok)
    {
      uint8_t* wrap = BuildRateUiScaleCall (e, get);

      for (auto* list : { &up, &down, &down8 })
        for (auto* c : *list)
        {
          const auto rel32 = static_cast <int32_t> (wrap - (c + 5));
          WriteCode (c + 1, &rel32, 4);
        }
    }

    finish (rate_uitimers, ok);
  }

  // Text skip: while the button is held, the text windows move on again and again.  They count the
  //   frames it has been down (+350) up to a limit: 15, then 5 (+370) in the fullscreen text
  //     (cUINovelWindow), 10 in the two others.  The frame after that moves the text on, the next one
  //       shows the whole new line.  Above 60 FPS a short press went through several lines: measured
  //         at 717 FPS in the fullscreen text, 5 of them in 43 ms, where 60 FPS has one.
  //  * The count and both tests now only run on frames that start a 60 FPS frame, so the repeat
  //      takes as long as at 60 FPS.  Presses themselves are seen on any frame, as before.
  //  * exe+983BCD / 984260 (fullscreen text), 98E1F0 / 98E751 and 9B30FC / 9B36DB (the others) and
  //      892A20 (the test shared by all) in the 2026 Steam build.  One match each in every build.
  {
    // mov ecx,[rdi+370h] | mov eax,[rdi+350h] | cmp eax,ecx | jge | inc eax | mov | cmp | jne
    auto novel_typing  = FindAll ("Fullscreen text skip, typing",
      "8B 8F 70 03 00 00 8B 87 50 03 00 00 3B C1 7D ?? FF C0 89 87 50 03 00 00 3B C1 75", 0);
    auto novel_waiting = FindAll ("Fullscreen text skip, waiting",
      "8B 87 50 03 00 00 3B 87 70 03 00 00 0F 8D ?? ?? ?? ?? FF C0 89 87 50 03 00 00", 0);

    // mov eax,[rdi+350h] | cmp eax,0Ah | jge | inc eax | mov | ...
    auto text_typing   = FindAll ("Text skip, typing",
      "8B 87 50 03 00 00 83 F8 0A 7D ?? FF C0 89 87 50 03 00 00 83 F8 0A 75", 0);
    auto text_waiting  = FindAll ("Text skip, waiting",
      "8B 87 50 03 00 00 83 F8 0A 7D ?? FF C0 89 87 50 03 00 00 EB", 0);
    auto text2_typing  = FindAll ("Text skip, typing (second window)",
      "8B 83 50 03 00 00 83 F8 0A 7D ?? FF C0 89 83 50 03 00 00 83 F8 0A 0F 85", 0);
    auto text2_waiting = FindAll ("Text skip, waiting (second window)",
      "8B 83 50 03 00 00 83 F8 0A 0F 8D ?? ?? ?? ?? FF C0 89 83 50 03 00 00 E9", 0);

    auto held          = FindAll ("Text skip, held long enough",
      "39 BB 50 03 00 00 74 ?? F7 05", 0);

    const bool ok = ui_frame_time != nullptr &&
      all ({ &novel_typing, &novel_waiting, &text_typing, &text_waiting, &text2_typing, &text2_waiting, &held });

    if (ok)
    {
      // Each goes where its own jump goes while the count is not full (typing) or no longer runs (waiting)
      auto gate = [&](uint8_t* p, uint8_t* skip) { jumps.push_back ({ p, BuildRateUiTickGate (e, p, 6, skip), 6 }); };

      auto short_at = [](uint8_t* jcc) { return jcc + 2 + static_cast <int8_t> (jcc [1]); };
      auto near_at  = [](uint8_t* jcc) { return DecodeRipTarget (jcc, 2, 6); };

      gate (novel_typing  [0], short_at (novel_typing  [0] + 26));
      gate (novel_waiting [0], near_at  (novel_waiting [0] + 12));
      gate (text_typing   [0], short_at (text_typing   [0] + 22));
      gate (text_waiting  [0], short_at (text_waiting  [0] +  9));
      gate (text2_typing  [0], near_at  (text2_typing  [0] + 22));
      gate (text2_waiting [0], near_at  (text2_waiting [0] +  9));

      jumps.push_back ({ held [0], BuildRateUiTickTest (e, held [0]), 8 });
    }

    finish (rate_textskip, ok);
  }

  // Enemies, from reading the code of all of them (2026-12-20) for amounts used once per frame:
  //
  //   * Em8000 heals 1/3600 of its health per frame while its mode (+590) is 1 or 8.
  //   * Goliath Biped's spinning attack (em004x) eases its turn and speed by 0.1 of the way and moves
  //       forward by the speed itself.
  //   * The tanks and airships of route C's fight with a controlled Engels (Em011E, Em012E): the speed
  //       gains 0.0025, the position the speed, and others are pushed away by 0.04.
  //   * Bullets lobbed in a burst fall by +E98, or speed up by 1.025.  An Engels shell keeps
  //       1 - (+11B8) of its speed.
  //   * Em3000's lunge goes 0.05 of the way.  The flyers of the shoot 'em up sections have their sway
  //       in two copies, of which rate_shmup and rate_facing cover the other.  A small flyer goes a
  //         tenth of its way to a point.
  //   * Em3000's two stage lights turn to points that go 0.05 of the way to 2B and to the boss
  //       (+2C400, +2C410), or both to the boss for a while (found in the fight with the scene
  //         runner's boss mode, not by reading: the code is reached by a jump, not a call).  In
  //           mode 2 (+2C458) they go 0.3 of the way.
  //   * Every ordinary enemy is pulled 0.01 of the way to the player for half a second after some hits
  //       in the air, and 0.1 of the way to something for 10 frames when shocked.
  //   * The Pod program Gravity pulls bullets by a move per frame.
  //   * Two states that only placed enemies get (+59C, setRtn 59 and 24), a fall and a pull: the jump
  //       of the Prologue's big machine out of the wall, 0.04 of the way forward per frame.
  //   * Em0101's tiers count 1/60 s per frame and ease by 0.005.  Em7000 drifts 0.05 of the way.
  //       Engels's turret spins up by 0.1, and it aims by half a degree.
  //   * Engels's and Em3000's guns wait 0.13 to 0.42 s between shots, and forget what the wait ran
  //       over: 0.25 s is 16 frames at 60 FPS, but 30 at 120, not 32.
  //   * Points moved a fixed share of the way each frame by the game's vector helpers (exe+266010,
  //       266080 and 266000, or the lerp exe+266630), found by scanning every call of them for a
  //         share that is a constant, or one of a few constants held in a register (2026-12-20;
  //           one scale jumps to an add shared with another path): 2B, 9S and A2 (18: positions,
  //             +1480, +1AC0, +1AD0, +16A60...; the pull onto the rail cannon's seat, exe+4BD738, is
  //               rate_cannonseat's), the Pod (its hover offset among them) and the floating
  //                 weapons, every enemy's +2AED0 and the shared update's +2C340, Em4100, Em5000,
  //                   Es4000, Em8800's joints, NPCs that fly, move by script, follow or stand, hap's
  //                     air curves, path camera and shooting camera, movable blocks, the camera's
  //                       height (exe+73C7F0, called from menus and the HUD) and three UI parts.
  //                         Shares read from fields or worked out each frame were left alone.
  //   * Single values eased with the share in a register (2026-12-21, a scan for subss | mulss xmmN,
  //       xmmK | addss | movss to a field, the share loaded from a constant: 117 places, 46 of them
  //         neither fixed before nor counting time already): 2B, 9S and A2 (+1480, +1488, +1A7C,
  //           +1A88, +1A90, +1AC0, +15BC0 .. +15BCC, +15C14, +15C18, +15CE0, +15D8C), the shooting
  //             camera, every enemy's +C90 and +27600, the floating weapons (+43A0, +43A4) and the
  //               Pod (+1810), NPCs that fly or follow, Pl0013, and the game camera (rate_cameases:
  //                 its distance +3B0, offsets and what it eases back to after a reset).  Left alone:
  //                   picks between two values by a random number, random offsets added to a
  //                     point being built, midpoints, and math helpers that only look alike.
  //       Also the game camera's mode 0, the ordinary one (exe+72f7b0: +39C and the blend +3B4 rise
  //         by a register's 0.02 every frame), and mode 1Eh's pull-back (exe+732ec0: +3C0 and +3D4
  //           lose 1 % and a constant every frame).  Not changed: the flight unit's stick angles
  //             (+15BE0 .., exe+5176f0, only in player states 70h-82h, which none of the flights
  //               tried uses) and the camera's +7E0 turn at exe+72630a (its timer +7CC is only ever
  //                 set to 0).
  //   * Shares read from fields or worked out each frame (2026-12-22, the 49 places the scans above
  //       left alone): 19 still ease once per frame by a share that is not a time.  Some of those
  //         shares grow with time (FAR already counts their growth in time), but each frame's share
  //           is still applied once per frame: 2B, 9S and A2 (+16AF0 twice, an entity held to a bone,
  //             points pulled in by exe+513860), the Pod (following its owner's bone 13, a path that
  //               skips the step the other one counts), the Pod laser's end point (+FA0), a Pod
  //                 program (+3A08), the floating weapons (+4330), bullets pulled onto their
  //                   shooter's line for 30 frames (the frames are counted as time too), the point
  //                     chains of the shared object update (exe+84F0B0), the game camera's mode 3 and
  //                       two of its passes (exe+741B40, exe+743170) and the gun cursors.  The other 30
  //                         were fixed already, count time already, snap (share 1), or blend two fresh
  //                           points (exe+869D27, no ease); the camera's share after a reset is the
  //                             step x a rate.
  //   * Single values eased with the share straight from memory (2026-12-23, a scan for the form left
  //       out above: mulss xmmN,[constant or field]; 71 places that FAR had not touched): 2B, 9S, A2
  //         and the androids (their turning lean +1480, +1488 ..), the flight unit's lean, 2B's place
  //           on what she holds on to (+16B94), four enemies' turning animation (+C90), a Pod program,
  //             the followers' walk (+50, +58, +70 .. +98), the game camera and one scrolling map.
  //       The camera's are the ones to notice: its distance (+837C), angle (+8388) and height (+8398)
  //         in the ordinary mode go 0.1 or 0.01 of the way per frame, so above 60 FPS it settled
  //           behind her sooner.  Left alone: states 70h-82h of the flight unit (exe+5176f0, 518540)
  //             and enemy state 23h, which nothing uses, and the blur's own average of the frame time.
  //       On a ladder (state 3Bh, exe+4C06A0) the height goes 0.1 of the way to the NEAREST rung per frame,
  //         and the nearest is looked up again each frame.  Getting on from the platform above, the animation
  //           moves the player 2 m down meanwhile, and above ~200 FPS the pull held them back: one rung
  //             (0.4 m) too high at 210 FPS, two or three at 300-350.  Measured in Pascal's village,
  //               2026-12-26: with this, the same rung as at 60 FPS, up to steps of 300 FPS.
  //   * One kind of bullet moves along a path by 0.01 of its length between two points per frame.
  //   * Moves and turns by a fixed amount per frame (2026-12-23, a scan of the whole executable for
  //       vectors added to a place or a direction whose size is not a time): the player and androids
  //         (a dying android's health, the spin of a flight unit that falls, places on a path), an
  //           animal's run, enemies (a step forward, Et0024's spin, the flyers' side sway), flying
  //             NPCs on their route, and the camera (the flight unit's sway, a scripted camera's
  //               shares, a side offset).
  //       Left alone: the player's move up and down with the stick at exe+4a0700 (+10710, which
  //         nothing sets) and the red debug line of the curves (exe+3996e0).
  //   * The Desert's sandstorms (HapSandStormAreaAction, exe+3A17D0) blow the player back: the deeper
  //       in, the stronger the wind, up to 0.16 m, and exe+4E2F70 moves the player by all of it once
  //         per frame.  That is 9.6 m/s at 60 FPS, which a sprint (8.9 m/s) and some dodges get through,
  //           but 19 at 120 and 44 at 277 (side quest "Photographs", 2026-12-27: a sprint in the game
  //             was 92 % through after 14 s at 60 FPS, and stood still at 63 % at about 200).  A step
  //               against the wind that it would undo is only taken back: that step is this frame's own
  //                 already, so only the wind is scaled, in both places that use it.
  //   * The search for more like it (2026-12-27, the game's code at 60, 120 and 240 FPS in an emulator):
  //       values that a frame adds to, or keeps 0.9 of, with no frame time.  The player's steered slide
  //         (exe+471D20) that builds up and dies away twice as fast at 120 FPS; the way back into the ring
  //           round Em1100 and Em4000 in the flight unit; the machine knocked out of a stack, thrown twice
  //             as far; enemies and Em5000 that start and stop walking too fast; a path camera's lead before
  //               a runner; the hidden gauge +16A28 (of 600), which only a dodge asks for.
  //   * In the City Ruins fight with Eve (200_20), 9S hacks him (Pl0000 +16500, exe+42BC1E): the
  //       progress grows by 0.0001 per frame while 9S is in state B8, and by the share of health Eve
  //         loses.  At 1 the script hears ON_EVE_HACKING_COMPLETE and the story goes on, so above 60
  //           FPS the fight ended early: 10,000 frames of hacking is 167 s at 60 FPS, 83 s at 120
  //             (found with the scene runner's boss mode, measured with hwbreak at 60 and 120 FPS).
  //   * The world's elevators (the function at exe+8291C0, ElevatorUnlock flags of the Forest Castle,
  //       Flooded City, Desert, Shopping Mall and DLC): a wait of 80 that loses the frame step and
  //         1 more every frame, 0.67 s at 60 FPS, 0.44 s at 120.  The 1 becomes 1 x step (four
  //           identical places, found by the frame-rate emulator, 2026-12-20).
  //   * The last group changes nothing in a fight: turns, feet, spins, death poses.  Each of its
  //       entries works on its own, and one that is not found is skipped.
  //
  //   The numbers are for 60 FPS; below, rate_kind_e says what becomes of each.  Compared in the
  //     game at 60 and 120 FPS with spawned enemies put into these states (2026-12-20), the setRtn 24
  //       pull in the Prologue itself, Em3000's stage light that follows 2B (in the scene runner's
  //         boss mode) and the Pod's hover offset (pushed 1 m away and timed back: 1.21/s at 60, 120
  //           and 144 FPS, 2.43/s at 120 without the fix), except the sway in shoot 'em up sections,
  //             Engels's guns and aim, the stage lights' other modes, the last group and the other
  //               scanned eases: those were only tested as code.  Every pattern matches the listed
  //                 number of times in all 2021+ builds; NieRAutomataCompat.exe needs its own (the
  //                   second one) for ten, two of them a byte longer (other_len), and one leaves the
  //                     register open for the Store build.
  {
    static const struct
    {
      rate_group_s* group;
      rate_kind_e   kind;
      size_t        len;
      const char*   pattern;
      size_t        count  = 1;
      int           offset = 0;
      const char*   other  = nullptr;
      size_t        other_len = 0;               // other's length, when it is not len
    } list [] = {
      { &rate_heal,       rate_step,       8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 8F BC 75 02 00 0F 2F CE F3 0F 11 8F BC 75 02 00 72 ?? F3 0F 10 15" }, // exe+5CCA1F Em8000 heals 1/3600 of its health, mulss 0.0002778
      { &rate_bipedspin,  rate_share,      5, "F3 41 0F 59 C2 F3 0F 58 C6" }, // exe+540731 em004x +275C4 turn, mulss 0.1
      { &rate_bipedspin,  rate_share,      5, "F3 45 0F 59 C2 F3 44 0F 58 C0" }, // exe+540830 em004x +275BC, mulss 0.1
      { &rate_bipedspin,  rate_share,      5, "F3 41 0F 59 F2 44 0F 28 94 24 ?? ?? ?? ?? F3 0F 58 F0" }, // exe+540861 em004x +275C0 forward speed, mulss 0.1
      { &rate_bipedspin,  rate_step,       8, "F3 0F 10 97 C0 75 02 00 48 8D 54 24" }, // exe+5408BD em004x forward move
      { &rate_tankmove,   rate_step,       8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 48 8D 9F F0 0D 00 00", 1, 0,
          "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 ?? 48 8D 4D ?? E8 ?? ?? ?? ?? 48 8D 9F F0 0D 00 00" }, // exe+67EC87 Em011E/012E acceleration, movss 0.0025
      { &rate_tankmove,   rate_vec_add,    5, "E8 ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? 48 8B 97 10 06 00 00" }, // exe+67ED05 Em011E/012E move
      { &rate_tankmove,   rate_step,       8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 4C 8D 44 24 ?? 48 8D 57 50 48 8D 4F 50 E8 ?? ?? ?? ?? 83 BF 04 0E 00 00 00", 1, 0,
          "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 ?? 48 8D 4D ?? E8 ?? ?? ?? ?? 4C 8D 45 ?? 48 8D 57 50 48 8D 4F 50 E8 ?? ?? ?? ?? 83 BF 04 0E 00 00 00" }, // exe+67ED76 Em011E/012E pushed apart, movss 0.04
      { &rate_lobbed,     rate_step,       8, "F3 0F 5C 86 98 0E 00 00" }, // exe+5ED45F BehaviorBullet +E04 -= +E98
      { &rate_lobbed,     rate_grow,       8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 96 00 0E 00 00" }, // exe+5ED486 BehaviorBullet +E00 speed-up, movss 1.025
      { &rate_shellbrake, rate_share,      8, "F3 0F 5C 86 B8 11 00 00" }, // exe+5EDD75 BehaviorBullet +11BC *= 1 - +11B8
      { &rate_lunge,      rate_share,      8, "0F 28 D6 48 8D 54 24 ?? 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 4C 8D 44 24 ?? 49 8B D6 49 8B CE" }, // exe+6838D6 Em3000 toward a point, movaps 0.05
      { &rate_lunge,      rate_step,      12, "F3 0F 58 D6 F3 0F 11 97 94 7E 02 00" }, // exe+683CF3 Em3000 +27E94 ramp, addss 0.05
      { &rate_stagelight, rate_share,      8, "41 0F 28 D3 48 8D 55 30 48 8D 4D 40 E8 ?? ?? ?? ?? 4C 8D 45 40 49 8B D6" }, // exe+6D806C Em3000 lights' aim at 2B and the boss, movaps 0.05
      { &rate_stagelight, rate_share,      7, "0F 28 D7 48 8D 55 80 48 8D 4D A0 E8 ?? ?? ?? ?? 4C 8D 45 A0 49 8B D6", 1, 0,
          "0F 28 D7 48 8D 54 24 70 48 8D 4D 80 E8 ?? ?? ?? ?? 4C 8D 45 80 49 8B D6", 8 }, // exe+6D7927 both at the boss (+2C458 = 4), movaps 0.05
      { &rate_stagelight, rate_share,      8, "41 0F 28 D1 48 8D 55 80 48 8D 4D A0 E8 ?? ?? ?? ?? 4C 8D 45 A0", 1, 0,
          "41 0F 28 D1 48 8D 54 24 70 48 8D 4D 80 E8 ?? ?? ?? ?? 4C 8D 45 80", 9 }, // exe+6D7C7C Em3000 lights' aim while +2C458 = 2, movaps 0.3
      { &rate_pleases,    rate_share,      8, "41 0F 28 D0 48 8D 55 80 48 8D 4D A0 E8 ?? ?? ?? ?? 4C 8D 45 A0" }, // exe+42EFE6 Pl0000 +109A0, movaps 0.1
      { &rate_pleases,    rate_share,      8, "0F 28 D6 48 8D 54 24 40 48 8D 4C 24 50 E8 ?? ?? ?? ?? 4C 8D 44 24 50 48 8D 97 20 6F 01 00", 1, 0,
          "0F 28 D6 48 8D 54 24 30 48 8D 4C 24 40 E8 ?? ?? ?? ?? 4C 8D 44 24 40 48 8D 97 20 6F 01 00" }, // exe+430334 Pl0000 +16F20, movaps 0.1
      { &rate_pleases,    rate_share,      8, "F3 0F 10 1D ?? ?? ?? ?? 48 8D 4B 50 48 8B D1 4C 8D 83 50 6E 01 00 E8 ?? ?? ?? ??" }, // exe+4B3F44 Pl0000 position to +16E50 (lerp), movss 0.01
      { &rate_pleases,    rate_share,      8, "41 0F 28 D2 48 8D 55 80 48 8D 4C 24 60 E8 ?? ?? ?? ?? 4C 8D 44 24 60" }, // exe+4B4416 Pl0000 position to an entity, movaps 0.1
      { &rate_pleases,    rate_share,      8, "41 0F 28 D2 48 8D 55 80 48 8D 4D C0 E8 ?? ?? ?? ?? 4C 8D 45 C0" }, // exe+4B488B Pl0000 an entity's position, movaps 0.1
      { &rate_pleases,    rate_share,      8, "0F 28 D6 48 8D 54 24 60 48 8D 4C 24 70 E8 ?? ?? ?? ?? 4C 8D 44 24 70" }, // exe+4B4D73 Pl0000 position, movaps 0.1
      { &rate_pleases,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 60 48 8D 4C 24 70 E8 ?? ?? ?? ?? 4C 8D 44 24 70 48 8B D3 48 8B CB E8 ?? ?? ?? ?? F3 0F 10 87 88 14 00 00 33 D2 48 8B 06 48 8B CE F3 0F 10 9F 84 14 00 00 F3 0F 10 97 80 14 00 00" }, // exe+4B72B0 Pl0000 +1480, movss 0.3
      { &rate_pleases,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 60 48 8D 4D 80 E8 ?? ?? ?? ?? 4C 8D 45 80 48 8D 97 80 14 00 00" }, // exe+4B781C Pl0000 +1480, movss 0.3
      { &rate_pleases,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 70 48 8D 8C 24 80 00 00 00 E8 ?? ?? ?? ?? 4C 8D 84 24 80 00 00 00 48 8B D3 48 8B CB E8 ?? ?? ?? ?? F3 0F 10 87 88 14 00 00", 1, 0,
          "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 60 48 8D 4C 24 70 E8 ?? ?? ?? ?? 4C 8D 44 24 70 48 8B D3 48 8B CB E8 ?? ?? ?? ?? F3 0F 10 87 88 14 00 00 33 D2 48 8B 06 48 8B CE F3 0F 10 9F 84 14 00 00 F3 0F 10 13" }, // exe+4B8C30 Pl0000 +1480, movss 0.3
      { &rate_pleases,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 E7 48 8D 4D 07 E8 ?? ?? ?? ?? 4C 8D 45 07 48 8D 53 50 48 8D 4B 50" }, // exe+4C5FB7 Pl0000 an entity's position, beyond 5 m, movss 0.05
      { &rate_pleases,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 60 48 8D 4D B0 E8 ?? ?? ?? ?? 4C 8D 45 B0" }, // exe+4CDE8C Pl0000 +1480, movss 0.3
      { &rate_pleases,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 70 48 8D 8C 24 80 00 00 00 E8 ?? ?? ?? ?? 4C 8D 84 24 80 00 00 00 48 8B D3 48 8B CB E8 ?? ?? ?? ?? E9 ?? ?? ?? ??", 1, 0,
          "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 60 48 8D 4C 24 70 E8 ?? ?? ?? ?? 4C 8D 44 24 70 48 8B D7" }, // exe+4CEBE4 Pl0000 +1AC0, movss 0.1
      { &rate_pleases,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 94 24 80 00 00 00 48 8D 4C 24 70 E8 ?? ?? ?? ??", 1, 0,
          "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 70 48 8D 4C 24 60 E8 ?? ?? ?? ?? 4C 8D 44 24 60 48 8B D7" }, // exe+4CECEC Pl0000 +1AC0, movss 0.1
      { &rate_pleases,    rate_share,      8, "F3 0F 10 1D ?? ?? ?? ?? 48 8D 57 40 48 8D 4C 24 40 F3 0F 11 44 24 44 E8 ?? ?? ?? ??" }, // exe+4D7E07 Pl0000 position from its last (+40, lerp), movss 0.1
      { &rate_pleases,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 07 48 8D 4D 17 E8 ?? ?? ?? ?? 4C 8D 45 17 49 8B D6" }, // exe+4E2FC8 Pl0000 +16D70, movss 0.02
      { &rate_pleases,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 40 48 8D 4C 24 60 E8 ?? ?? ?? ?? 4C 8D 44 24 60 48 8D 97 60 6A 01 00" }, // exe+50D8ED Pl0000 +16A60, movss 0.05
      { &rate_pleases,    rate_share,      8, "41 0F 28 D1 48 8D 55 90 48 8D 4D C0 E8 ?? ?? ?? ?? 4C 8D 45 C0 49 8B D6 49 8B CE E8 ?? ?? ?? ?? C7 44 24 70 00 00 00 00" }, // exe+4C4B42 Pl0000 +1AD0, movaps 0.1 (xmm9)
      { &rate_pleases,    rate_share,      8, "41 0F 28 D1 48 8D 55 90 48 8D 4D C0 E8 ?? ?? ?? ?? 4C 8D 45 C0 49 8B D6 49 8B CE E8 ?? ?? ?? ?? EB ??" }, // exe+4C4B95 Pl0000 +1AD0, movaps 0.1 (xmm9)
      { &rate_pleases,    rate_share,      8, "F3 0F 59 D7 F3 0F 58 D1 F3 0F 59 E2" }, // exe+4B256A Pl0000 +1A88 (the share of the +1480 blend), mulss 0.1 (in a register)
      { &rate_pleases,    rate_share,      8, "F3 0F 59 CF F3 0F 58 0A F3 0F 11 0A E9 ?? ?? ?? ?? 48 8D 97 C0 1A 00 00" }, // exe+4C6EEC Pl0000 +1AC0, mulss 0.1 (in a register)
      { &rate_pleases,    rate_share,      5, "F3 41 0F 59 C8 F3 0F 58 0A F3 0F 11 0A" }, // exe+4C7831 Pl0000 +1AC0, mulss 0.1 (in a register)
      { &rate_pleases,    rate_share,      8, "F3 0F 59 CF F3 0F 58 C8 F3 0F 11 8B 90 1A 00 00" }, // exe+4CB35E Pl0000 +1A90, mulss 0.01 (in a register)
      { &rate_pleases,    rate_share,      5, "F3 41 0F 59 D3 F3 0F 58 D1 F3 0F 11 97 80 14 00 00" }, // exe+4CB79B Pl0000 +1480, mulss 0.1 (in a register)
      { &rate_pleases,    rate_share,      5, "F3 41 0F 59 F3 F3 0F 58 F0 F3 0F 11 B7 90 1A 00 00" }, // exe+4CB90E Pl0000 +1A90, mulss 0.1 (in a register)
      { &rate_pleases,    rate_share,      8, "F3 0F 59 CE F3 0F 58 C8 F3 0F 11 8F 7C 1A 00 00" }, // exe+4CBF7C Pl0000 +1A7C, mulss 0.1 (in a register)
      { &rate_pleases,    rate_share,      5, "F3 41 0F 59 CF F3 0F 58 C8 F3 0F 11 8F 88 14 00 00" }, // exe+4D3FEF Pl0000 +1488, mulss 0.01 (in a register)
      { &rate_pleases,    rate_share,      5, "F3 41 0F 59 F9 F3 0F 58 F8 F3 0F 11 BF 7C 1A 00 00" }, // exe+4D4176 Pl0000 +1A7C, mulss 0.01 or worked out (in a register)
      { &rate_pleases,    rate_share,      5, "F3 41 0F 59 CD F3 0F 58 C8 F3 0F 11 8F E0 5C 01 00" }, // exe+4E2099 Pl0000 +15CE0, mulss 0.1 (in a register)
      { &rate_pleases,    rate_share,      8, "F3 0F 10 35 ?? ?? ?? ?? F3 44 0F 59 D6" }, // exe+4E2556 Pl0000 +15D8C and two positions, movss 0.05
      { &rate_pleases,    rate_share,      5, "F3 41 0F 59 F5 F3 0F 58 F0 F3 0F 11 B7 18 5C 01 00" }, // exe+4E28FA Pl0000 +15C18, mulss 0.1 (in a register)
      { &rate_pleases,    rate_share,      5, "F3 41 0F 59 CD F3 0F 58 C8 F3 0F 10 86 1C 5C 01 00" }, // exe+516D2D Pl0000 +15C14, mulss 0.1 (in a register)
      { &rate_pleases,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? F3 0F 5C C8 F3 0F 59 CA" }, // exe+516E50 Pl0000 +15BC0 .. +15BCC (four), movss 0.05 (in a register)
      { &rate_pleases,    rate_share,      8, "F3 0F 10 96 B0 5D 01 00 48 8D 55 90 48 8D 4C 24 70 E8 ?? ?? ?? ??", 1, 0,
          "F3 0F 10 96 B0 5D 01 00 48 8D 55 B7 48 8D 4D 97 E8 ?? ?? ?? ??" }, // exe+4E2E9C Pl0000 an entity (handles +15DB4/+15DB8) to a bone, share +15DB0 (0.1)
      { &rate_pleases,    rate_share,      8, "F3 0F 10 16 48 8D 55 E0 48 8D 4D F0 E8 ?? ?? ?? ??", 1, 0,
          "F3 0F 10 17 48 8D 55 D0 48 8D 4D E0 E8 ?? ?? ?? ??" }, // exe+513C84 Pl0000 (exe+513860) points pulled in, share +174F8.. (grows 0.0025 x step to 1)
      { &rate_pleases,    rate_share,      8, "F3 0F 10 97 14 6B 01 00 48 8D 55 B0 48 8D 4C 24 40 E8 ?? ?? ?? ??" }, // exe+526D08 Pl0000 +16AF0, share +16B14 (grows 0.005, counted in time at exe+526D3E)
      { &rate_pleases,    rate_share,      8, "F3 0F 10 97 18 6B 01 00 48 8D 55 B0 48 8D 4D 80 E8 ?? ?? ?? ??" }, // exe+526EC9 Pl0000 +16AF0, share +16B18 (grows 0.0008 x step)
      { &rate_pleases,     rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D1 F3 0F 11 93 40 2D 00 00 FF 90 58 02 00 00 44 0F 2F 8B 60 0C 00 00" }, // exe+4673D8 Baa000 (2B's child class) +2D40, turning lean, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D1 F3 0F 11 93 40 2D 00 00 FF 90 58 02 00 00 48 8B BB 60 08 00 00" }, // exe+4680AD Baa000 +2D40, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D1 F3 0F 11 93 20 2D 00 00 FF 90 58 02 00 00 48 8B 03 33 D2" }, // exe+46C2B7 Baa010 +2D20, turning lean, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D1 F3 0F 11 93 20 2D 00 00 FF 90 58 02 00 00 48 8B 03 48 8B CB" }, // exe+46CEDD Baa010 +2D20, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8B 88 14 00 00 F3 0F 11 4C 24 20 FF 90 58 02 00 00 0F 28 DF" }, // exe+4A3F27 Pl0000 +1488 back to 1, mulss 0.05
      { &rate_pleases,     rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8B 88 14 00 00 F3 0F 11 4C 24 20 FF 90 58 02 00 00 48 8B 03" }, // exe+4A4335 Pl0000 +1488 back to 1, mulss 0.05
      { &rate_pleases,     rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D1 F3 0F 11 97 80 14 00 00" }, // exe+4A9B70 Pl0000 +1480, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 35 ?? ?? ?? ?? F3 0F 58 F0 F3 0F 11 B7 90 1A 00 00" }, // exe+4A9CF8 Pl0000 +1A90, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 87 80 28 01 00 F3 0F 58 C1 0F 57 C9" }, // exe+4AFD33 Pl0000 +128D8, mulss [+12880]
      { &rate_pleases,     rate_share,      8, "F3 0F 59 8F 80 28 01 00 F3 0F 58 C8" }, // exe+4BC5DC Pl0000 +128D8, mulss [+12880]
      { &rate_pleases,     rate_share,      8, "F3 0F 59 87 80 28 01 00 F3 0F 58 C1 F3 0F 11 87 D8 28 01 00" }, // exe+4BC79B Pl0000 +128D8, mulss [+12880]
      { &rate_pleases,     rate_share,      8, "F3 0F 59 25 ?? ?? ?? ?? F3 0F 58 E0 F3 0F 10 83 78 1A 00 00" }, // exe+4B867D Pl0000 +1A74, mulss 0.004
      { &rate_pleases,     rate_share,      8, "F3 0F 59 2D ?? ?? ?? ?? F3 0F 58 E8" }, // exe+4B86A0 Pl0000 +1A78, mulss 0.004
      { &rate_pleases,     rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C1 F3 0F 11 44 24 44 E8", 2 }, // exe+4C08CA, 4C09BD Pl0000 on a ladder: height to the nearest rung, mulss 0.1
      { &rate_pleases,     rate_share,      9, "F3 44 0F 10 05 ?? ?? ?? ?? 4C 8D B1 00 01 00 00" }, // exe+4C0702 Pl0000 takes hold of a ladder: sideways to its middle, movss 0.3 (else 1)
      { &rate_pleases,     rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8E 78 1A 00 00" }, // exe+4C103A Pl0000 +1A78, mulss 0.2
      { &rate_pleases,     rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D0 F3 0F 11 97 74 1A 00 00" }, // exe+4C4985 Pl0000 +1A74, mulss 0.05
      { &rate_pleases,     rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 0F 28 DF" }, // exe+4C9D9E Pl0000 +1A74, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D0 F3 0F 10 83 88 14 00 00" }, // exe+4CA233 Pl0000 +1480, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D1 F3 0F 11 93 80 14 00 00" }, // exe+4CAAFD Pl0000 +1480, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 C1 F3 0F 11 87 80 14 00 00" }, // exe+4D44FD Pl0000 +1480, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 0F 2F CA" }, // exe+514A3D Pl0000 +12E78 up to 15, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D0 F3 0F 11 96 10 5C 01 00" }, // exe+516D7D Pl0000 +15C10, mulss 0.04
      { &rate_pleases,     rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D0 F3 0F 10 83 D0 64 01 00" }, // exe+520F9D Pl0000 +164CC, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 1D ?? ?? ?? ?? F3 0F 11 93 50 76 01 00" }, // exe+520FBD Pl0000 +164D0, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D1 F3 0F 11 97 14 5C 01 00" }, // exe+526317 Pl0000 +15C14, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 8F 94 6B 01 00 F3 41 0F 58 4D 54" }, // exe+5264DD Pl0000 position y, mulss [+16B94] (0.1, or 1)
      { &rate_pleases,     rate_share,      8, "F3 0F 59 8F 94 6B 01 00 F3 41 0F 58 0F" }, // exe+5264FF Pl0000 position x, mulss [+16B94]
      { &rate_pleases,     rate_share,      8, "F3 0F 59 8F 94 6B 01 00 F3 41 0F 58 4D 58" }, // exe+52651C Pl0000 position z, mulss [+16B94]
      { &rate_pleases,     rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D0 F3 0F 11 97 F4 6B 01 00" }, // exe+526E73 Pl0000 +16BF4, mulss 0.05
      { &rate_pleases,     rate_share,      8, "F3 0F 59 8B 64 5D 01 00 F3 0F 58 C8" }, // exe+4A1350 Pl0000 +15D34 (flight unit), mulss [+15D64] (0.05)
      { &rate_pleases,     rate_share,      8, "F3 0F 59 BB 64 5D 01 00 F3 0F 58 F8" }, // exe+4A15C5 Pl0000 +15D34, mulss [+15D64]
      { &rate_pleases,     rate_share,      8, "F3 0F 59 93 64 5D 01 00 F3 0F 58 D0" }, // exe+4A1692 Pl0000 +15D34, mulss [+15D64]
      { &rate_pleases,     rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8B 90 0C 00 00" }, // exe+4816CC BehaviorFlightUnit +C90, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8B 9C 0C 00 00" }, // exe+481755 BehaviorFlightUnit +C9C, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8B A8 0C 00 00" }, // exe+4817E2 BehaviorFlightUnit +CA8, mulss 0.1
      { &rate_pleases,     rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8E D4 17 00 00" }, // exe+5255BD BehaviorFlightUnit +17D4, mulss 0.1
      { &rate_podeases,   rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 40 48 8D 4C 24 50 E8 ?? ?? ?? ?? 4C 8D 44 24 50 EB ??" }, // exe+598651 BehaviorFunnel (Pod) +1B30 (its hover offset, [+3CF8] set), movss 0.02
      { &rate_podeases,   rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 50 48 8D 4C 24 60 E8 ?? ?? ?? ?? 4C 8D 44 24 60 48 8B D3" }, // exe+59867C BehaviorFunnel (Pod) +1B30, movss 0.02
      { &rate_podeases,   rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 07 48 8D 4D 17 E8 ?? ?? ?? ?? 4C 8D 45 17 48 8D 57 50" }, // exe+6E1472 BehaviorFunnel (Pod) position, movss 0.1
      { &rate_podeases,   rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 17 48 8D 4D 07 E8 ?? ?? ?? ??" }, // exe+6E164C BehaviorFunnel (Pod) position, movss 0.1
      { &rate_podeases,   rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 A0 48 8D 4C 24 50 E8 ?? ?? ?? ?? 4C 8D 44 24 50" }, // exe+6F5DC0 BehaviorFunnel (Pod) position, movss 0.3
      { &rate_podeases,   rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 4D 80 E8 ?? ?? ?? ?? 4C 8D 45 80" }, // exe+673D3E BehaviorWeapon position, movss 0.3
      { &rate_podeases,   rate_share,      7, "0F 28 D6 48 8D 55 80 48 8D 4C 24 60 E8 ?? ?? ?? ?? 4C 8D 44 24 60" }, // exe+596E74 BehaviorFunnel (Pod) +1B30, movaps 0.02 or 1
      { &rate_podeases,   rate_share,      8, "0F 28 D6 48 8D 54 24 50 48 8D 4D 80 E8 ?? ?? ?? ?? 4C 8D 45 80 48 8B D6 48 8B CE E8 ?? ?? ?? ?? F3 0F 10 3D ?? ?? ?? ??" }, // exe+596ECA BehaviorFunnel (Pod) +1B30 (the hover offset while idle), movaps 0.02 or 1
      { &rate_podeases,   rate_share,      8, "F3 0F 59 DE F3 0F 58 D8 F3 0F 11 9B A0 43 00 00" }, // exe+5765E7 BehaviorWeapon +43A0, mulss 0.05 (in a register)
      { &rate_podeases,   rate_share,      8, "F3 0F 59 FE F3 0F 58 F8 0F 28 DF F3 0F 11 BB A4 43 00 00 E8 ?? ?? ?? ?? 48 8D 54 24 50" }, // exe+5766C4 BehaviorWeapon +43A4, mulss 0.01 (in a register)
      { &rate_podeases,   rate_share,      8, "F3 0F 59 FE F3 0F 58 F8 0F 28 DF F3 0F 11 BB A4 43 00 00 E8 ?? ?? ?? ?? 48 8D 54 24 30" }, // exe+57682C BehaviorWeapon +43A4, mulss 0.01 (in a register)
      { &rate_podeases,   rate_share,      8, "F3 0F 59 C6 F3 0F 58 C1 F3 0F 11 83 A0 43 00 00" }, // exe+57674D BehaviorWeapon +43A0, mulss 0.01 (in a register)
      { &rate_podeases,   rate_share,      8, "F3 0F 59 CE F3 0F 58 C8 F3 0F 11 8B A0 43 00 00" }, // exe+5767C1 BehaviorWeapon +43A0, mulss 0.01 (in a register)
      { &rate_podeases,   rate_share,      5, "F3 41 0F 59 CB F3 0F 58 C8 F3 0F 11 8B 10 18 00 00" }, // exe+596603 BehaviorFunnel (Pod) +1810, mulss 0.05 (in a register)
      { &rate_podeases,   rate_share,      5, "F3 41 0F 59 C3 F3 41 0F 58 C0 F3 0F 11 83 10 18 00 00 E9 ?? ?? ?? ??" }, // exe+5967E7 BehaviorFunnel (Pod) +1810, mulss 0.05 (in a register)
      { &rate_podeases,   rate_share,      5, "F3 41 0F 59 C3 F3 41 0F 58 C0 F3 0F 11 83 10 18 00 00 E8 ?? ?? ?? ??" }, // exe+596877 BehaviorFunnel (Pod) +1810, mulss 0.05 (in a register)
      { &rate_podeases,   rate_share,      9, "41 0F 28 D0 48 8D 54 24 50 48 8D 4D 80 E8 ?? ?? ?? ?? 4C 8D 45 80" }, // exe+596D9F BehaviorFunnel (Pod) to its owner's bone 13 (+1808 set or +3BD0 = 0Ah), share from +1810
      { &rate_podeases,   rate_share,      8, "F3 0F 10 97 B0 0F 00 00 48 8D 55 A0 48 8D 4D F0 E8 ?? ?? ?? ??" }, // exe+6D238F BehaviorPodLaser end point +FA0, share +FB0 (1 the first frame, then 0.1)
      { &rate_podeases,   rate_share,      8, "F3 0F 10 97 08 3A 00 00 48 8D 55 90 48 8D 4C 24 70 E8 ?? ?? ?? ??" }, // exe+6F9531 BehaviorFunnel (a Pod program) position, share +3A08 (0.1, grows 0.05 x step to 1)
      { &rate_podeases,   rate_share,      8, "F3 0F 10 96 30 43 00 00 48 8D 54 24 60 48 8D 4C 24 50 E8 ?? ?? ?? ??" }, // exe+6735EE BehaviorWeapon (exe+672F30) position, share +4330 (grows 0.01, counted in time at exe+67361F)
      { &rate_podeases,   rate_share,      8, "F3 0F 10 96 30 43 00 00 48 8D 54 24 70 48 8D 4C 24 40 E8 ?? ?? ?? ??" }, // exe+673F4B BehaviorWeapon position, share +4330 (exe+673F7C)
      // The Pod programs (exe+6E6920 .. 6FCCA0): the Pod glides to its place by a share of what is left, every frame
      { &rate_podglides, rate_share,      8, "0F 28 D6 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8B CF E8 ?? ?? ?? ??", 11, 0 }, // exe+6E6A58 6E75E3 6E8289 6E8EAA 6EA2B9 6EC842 6EE31E 6EED23 6F00B2 6F52BB 6F7C89, share 0.1 in xmm6
      { &rate_podglides, rate_share,      8, "0F 28 D6 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8B CB E8 ?? ?? ?? ??", 7, 0 }, // exe+6EB489 6EC4D6 6ED6FB 6EF501 6F0A5D 6F2B69 6F9D5C, 0.1 in xmm6
      { &rate_podglides, rate_share,      8, "0F 28 D7 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8B CB E8 ?? ?? ?? ??", 2, 0 }, // exe+6EBEC6 6FA336, 0.1 in xmm7
      { &rate_podglides, rate_share,      7, "0F 28 D6 48 8D 4D ?? E8 ?? ?? ?? ?? 48 8D 55 ?? 48 8B CF E8 ?? ?? ?? ??", 3, 0 }, // exe+6F1434 6F3C80 6F4148, 0.1 in xmm6
      { &rate_podglides, rate_share,      8, "41 0F 28 D2 48 8D 55 ?? 48 8D 4D ?? E8 ?? ?? ?? ?? 48 8D 55 ?? 48 8B CF E8 ?? ?? ?? ??", 2, 0 }, // exe+6ECCAF 6ED1BA, 0.1 in xmm10
      { &rate_podglides, rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 ?? 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8B CF E8 ?? ?? ?? ??", 4, 0 }, // exe+6EAAF8 6EEAD3 6F0358 6F64C0, 0.1
      { &rate_podglides, rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 ?? 48 8D 4D ?? E8 ?? ?? ?? ?? 48 8D 55 ?? 48 8B CF E8 ?? ?? ?? ??", 3, 0 }, // exe+6E6CD2 6F5A96 0.1, 6F16A7 0.2
      { &rate_podglides, rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8D 4D ?? E8 ?? ?? ?? ?? 48 8D 55 ?? 48 8B CF E8 ?? ?? ?? ??", 2, 0 }, // exe+6E79EB 6EF135, 0.3
      { &rate_podglides, rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 ?? 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8B CB E8 ?? ?? ?? ??" }, // exe+6EE117, 0.1
      { &rate_podglides, rate_share,      8, "F3 0F 10 93 1C 3A 00 00", 7, 0 }, // exe+6CC94A 6EBC10 6EC1A8 6EFEA6 6F0CE9 6F32E2 6FA111, back beside its owner: the share +3A1C grows 0.01 x step to 1
      { &rate_podglides, rate_share,      8, "F3 0F 10 96 1C 3A 00 00" }, // exe+6F7A1E, the same
      { &rate_podglides, rate_share,      8, "F3 0F 10 97 1C 3A 00 00", 11, 0 }, // exe+6E736C 6E77CF 6E8BB9 6E9A39 6ED3F4 6EEF0F 6F063F 6F20D9 6F481F 6F8D84 6F9915, the same
      { &rate_podglides, rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 07 48 8D 4D 27 E8 ?? ?? ?? ?? 48 8D 55 27 48 8B CB E8 ?? ?? ?? ??" }, // exe+6B65B6 BehaviorFunnel, 0.2
      { &rate_podglides, rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8B CB E8 ?? ?? ?? ??" }, // exe+6FCEA3 BehaviorWeapon, 0.1
      { &rate_podglides, rate_share,      8, "41 0F 28 D0 48 8D 55 ?? 48 8D 4D ?? E8 ?? ?? ?? ?? F3 0F 10 86 00 3A 00 00" }, // exe+6F6955 a Pod program, 0.1 in xmm8, then x (1 - +3A00)
      { &rate_podglides, rate_step,       8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8B CF E8 ?? ?? ?? ??" }, // exe+5D4D21 BehaviorFunnel sinks 0.1 m a frame
      { &rate_podglides, rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 E7 48 8D 4D 07 E8 ?? ?? ?? ?? 48 8D 55 07 48 8B CB E8 ?? ?? ?? ??" }, // exe+541875 the machine that jumps out of the wall in the prologue (state 75h) to its place, 0.1
      { &rate_podeases,    rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8F E8 3D 00 00" }, // exe+5F6E89 Pod program +3DE8, mulss 0.1
      { &rate_enemyeases, rate_share,      9, "41 0F 28 D6 48 8D 54 24 60 48 8D 4D C0 E8 ?? ?? ?? ?? 4C 8D 45 C0", 1, 0,
          "41 0F 28 D6 48 8D 54 24 50 48 8D 4D A0 E8 ?? ?? ?? ?? 4C 8D 45 A0" }, // exe+560552 every enemy (slot +570) +2AED0, movaps 0.1
      { &rate_enemyeases, rate_share,      8, "0F 28 ?? 48 8D 54 24 50 48 8D 4C 24 60 E8 ?? ?? ?? ?? 4C 8D 44 24 60 48 8D 97 40 C3 02 00" }, // exe+68A109 EmBase update +2C340, movaps 0.1
      { &rate_enemyeases, rate_share,      8, "0F 28 D6 48 8D 54 24 20 48 8D 4C 24 30 E8 ?? ?? ?? ?? 4C 8D 44 24 30 48 8B D3 48 8B CB E8 ?? ?? ?? ?? 48 83 C3 30 48 83 C5 30 49 83 EE 01 0F 85 ?? ?? ?? ?? BD 00 0E 00 00" }, // exe+57569B Em4100 +850, movaps 0.1
      { &rate_enemyeases, rate_share,      8, "0F 28 D6 48 8D 54 24 20 48 8D 4C 24 30 E8 ?? ?? ?? ?? 4C 8D 44 24 30 48 8B D3 48 8B CB E8 ?? ?? ?? ?? 48 83 C3 30 48 83 C5 30 49 83 EE 01 0F 85 ?? ?? ?? ?? 44 0F 28 5C 24 40" }, // exe+575B52 Em5000 +2DC50, movaps 0.1
      { &rate_enemyeases, rate_share,      8, "0F 28 D6 48 8D 54 24 20 48 8D 4C 24 30 E8 ?? ?? ?? ?? 4C 8D 44 24 30 48 8B D7" }, // exe+415FDB Es4000 +2C60, movaps 0.1
      { &rate_enemyeases, rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 97 48 8D 4D 87 E8 ?? ?? ?? ??" }, // exe+6E51F5 Em8800 a joint to another, movss 0.1
      { &rate_enemyeases, rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 D7 48 8D 4D C7 E8 ?? ?? ?? ?? 4C 8D 45 C7" }, // exe+6E542E Em8800 a joint to another, movss 0.1
      { &rate_enemyeases, rate_share,      8, "F3 0F 59 CF F3 0F 58 0A F3 0F 11 0A E9 ?? ?? ?? ?? 48 8D 97 00 76 02 00" }, // exe+53F563 every enemy (53F2C0) +27600, mulss 0.1 (in a register)
      { &rate_enemyeases, rate_share,      5, "F3 41 0F 59 D2 F3 0F 58 D0 F3 0F 10 87 98 0C 00 00", 2, 0 }, // exe+55C0B1 every enemy (exe+55BBA0, 55C740) +C90, mulss 0.1 (in a register)
      { &rate_enemyeases,  rate_share,      8, "F3 0F 59 35 ?? ?? ?? ?? F3 0F 58 F0 F3 0F 10 83 98 0C 00 00" }, // exe+5ABE8C Em0110 +C90, mulss 0.05
      { &rate_enemyeases,  rate_share,      8, "F3 0F 59 3D ?? ?? ?? ?? F3 0F 58 F8 F3 0F 10 87 98 0C 00 00" }, // exe+5AC964 Em0110 +C90, mulss 0.05
      { &rate_enemyeases,  rate_share,      8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 C1 0F 28 D0 F3 0F 11 87 90 0C 00 00" }, // exe+5AE3A9 Em1010 +C90, mulss 0.1
      { &rate_enemyeases,  rate_share,      8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 C1 0F 28 D0 F3 0F 11 83 90 0C 00 00" }, // exe+5B0C10 Em1050, Em1080 +C90, mulss 0.1
      { &rate_enemyeases,  rate_share,      8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 45 44" }, // exe+68F089 RunStateEnemy +44, mulss 0.1
      { &rate_npceases,   rate_share,      5, "F3 41 0F 59 C0 F3 0F 58 C7 E8 ?? ?? ?? ?? 0F 57 DB F3 0F 11 74 24 20 0F 28 D0 48 8D 4C 24 50" }, // exe+70CD73 every NPC state turns towards a place (exe+70CC40), mulss 0.05 - 0.3 (in a register)
      { &rate_npceases,   rate_share,      9, "41 0F 28 D6 48 8D 54 24 30 48 8D 4C 24 40 E8 ?? ?? ?? ?? 4C 8D 44 24 40" }, // exe+70FF3D FlightStateNPC position, movaps 0.1
      { &rate_npceases,   rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 C7 48 8D 4D C7 E8 ?? ?? ?? ?? 4C 8D 45 C7" }, // exe+7122B8 MotionSetStateNPC position, beyond 4 cm, movss 0.01
      { &rate_npceases,   rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 97 48 8D 4D A7 C7 45 9B 00 00 00 00 E8 ?? ?? ?? ??" }, // exe+713C82 Pl1000FollowStateNPC position, movss 0.1
      { &rate_npceases,   rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 20 48 8D 4C 24 20 E8 ?? ?? ?? ?? 4C 8D 44 24 20" }, // exe+718842 StandStateNPC position, beyond 4 cm, movss 0.01
      { &rate_npceases,   rate_share,      5, "F3 41 0F 59 CE F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4F 7C" }, // exe+70FA96 FlightStateNPC +7C, mulss 0.1 (in a register)
      { &rate_npceases,   rate_share,      7, "F3 0F 59 DE 0F 57 F6 F3 0F 58 D8 F3 0F 10 05 ?? ?? ?? ??" }, // exe+7130F5 Pl0013 +C70, mulss 0.02 (in a register)
      { &rate_npceases,   rate_share,      8, "F3 0F 59 C6 F3 0F 58 C1 F3 0F 11 46 54" }, // exe+715DDA Pl1001FollowStateNPC +54 (up only), mulss 0.05 (in a register)
      { &rate_npceases,   rate_share,      8, "F3 0F 59 CE F3 0F 58 C8 41 0F 2F C9" }, // exe+71BC92 Pl1000FollowStateNPC +80, mulss 0.02 (in a register)
      { &rate_npceases,   rate_share,      8, "F3 0F 59 CE F3 0F 58 C8 F3 0F 11 8B 88 00 00 00" }, // exe+71BCEF Pl1000FollowStateNPC +88, mulss 0.02 (in a register)
      { &rate_npceases,   rate_share,      8, "F3 0F 59 C6 F3 0F 58 C1 F3 0F 11 47 54" }, // exe+71CCB7 FollowStateNPC +54 (up only), mulss 0.05 (in a register)
      { &rate_npceases,    rate_share,      8, "F3 0F 59 1D ?? ?? ?? ?? F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 5F 58" }, // exe+715CC4 Pl1001FollowStateNPC +58, mulss 0.1
      { &rate_npceases,    rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 5F 58" }, // exe+715CCC Pl1001FollowStateNPC +50, mulss 0.1
      { &rate_npceases,    rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4E 54 F3 0F 5C D1" }, // exe+71C1D1 Pl1000FollowStateNPC +54, mulss 0.02
      { &rate_npceases,    rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D0 F3 0F 10 86 98 00 00 00" }, // exe+71CB6F FollowStateNPC +90, mulss 0.1
      { &rate_npceases,    rate_share,      8, "F3 0F 59 1D ?? ?? ?? ?? F3 0F 58 D8 F3 0F 11 9E 98 00 00 00" }, // exe+71CB8F FollowStateNPC +98, mulss 0.1
      { &rate_npceases,    rate_share,      8, "F3 0F 59 1D ?? ?? ?? ?? F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 5B 78" }, // exe+71E604 Pl1001PlayableStateNPC +78, mulss 0.1
      { &rate_npceases,    rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 5B 78" }, // exe+71E60C Pl1001PlayableStateNPC +70, mulss 0.1
      { &rate_hapeases,   rate_share,      9, "41 0F 28 D3 48 8D 4C 24 40 E8 ?? ?? ?? ?? 4C 8D 44 24 40 48 8B D3" }, // exe+39AA11 AirBezierAction +3A0, movaps 0.01
      { &rate_hapeases,   rate_share,      9, "41 0F 28 D5 48 8D 54 24 30 48 8D 4C 24 40 E8 ?? ?? ?? ?? 4C 8D 44 24 40" }, // exe+39AB7F AirBezierAction +390, movaps 0.05
      { &rate_hapeases,   rate_share,      9, "41 0F 28 D1 48 8D 54 24 30 48 8D 4C 24 60 E8 ?? ?? ?? ?? 4C 8D 44 24 60 48 8B D3" }, // exe+39C691 AirCurveAction +300, movaps 0.05
      { &rate_hapeases,   rate_share,      9, "41 0F 28 D1 48 8D 54 24 30 48 8D 4C 24 60 E8 ?? ?? ?? ?? 4C 8D 44 24 60 49 8B D4" }, // exe+39C761 AirCurveAction +2F0, movaps 0.05
      { &rate_hapeases,   rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 30 48 8D 4C 24 40 E8 ?? ?? ?? ?? 4C 8D 44 24 40 48 8D 97 E0 6B 01 00" }, // exe+4F514F CameraShooting +16BE0, movss 0.05
      { &rate_hapeases,   rate_share,     10, "0F 28 DE 4C 8D 87 20 03 00 00 48 8D 97 70 04 00 00 48 8D 8F 70 04 00 00 E8 ?? ?? ?? ??" }, // exe+3A2F46 PathCameraAction +470 (lerp), movaps 0.1 or 1
      { &rate_hapeases,   rate_share,      5, "F3 41 0F 59 C8 F3 0F 58 C8 F3 0F 10 87 AC 6B 01 00" }, // exe+4F5335 CameraShooting +16BB0, mulss 0.1 (in a register)
      { &rate_hapeases,   rate_share,      5, "F3 41 0F 59 F8 F3 0F 58 CE F3 0F 58 F8" }, // exe+4F535A CameraShooting +16BAC, mulss 0.1 (in a register)
      { &rate_hapeases,    rate_share,      8, "F3 0F 59 8F B8 00 00 00 F3 0F 10 35 ?? ?? ?? ??" }, // exe+82FF69 ScrollMap +B0, mulss [+B8]
      { &rate_blockease,  rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 40 48 8D 4D 80 C7 44 24 44 00 00 00 00 E8 ?? ?? ?? ??" }, // exe+43FD41 BehaviorMovableBlock position, movss 0.05
      { &rate_cameases,   rate_share,      5, "F3 41 0F 59 FA F3 41 0F 5D C1 F3 0F 58 F9" }, // exe+7271FD cCameraGame +550, mulss 0.1 (in a register)
      { &rate_cameases,   rate_share,      8, "F3 0F 59 CE F3 0F 58 C8 F3 0F 11 8B 10 08 00 00" }, // exe+72AD47 cCameraGame +810, mulss 0.5 (in a register)
      { &rate_cameases,   rate_share,      5, "F3 41 0F 59 FA F3 0F 58 F8 F3 0F 10 87 00 8B 00 00" }, // exe+72D66A cCameraGame +8AFC, mulss 0.02 (in a register)
      { &rate_cameases,   rate_share,      5, "F3 41 0F 59 F2 F3 0F 11 7C 24 40 F3 0F 58 F0" }, // exe+72D687 cCameraGame +8B00, mulss 0.02 (in a register)
      { &rate_cameases,   rate_share,      8, "F3 0F 59 CE F3 0F 58 C8 F3 0F 11 8F B0 03 00 00" }, // exe+72E53C cCameraGame +3B0, mulss 0.1 (in a register)
      { &rate_cameases,   rate_share,      5, "F3 44 0F 59 D6 F3 44 0F 58 D0 F3 44 0F 11 97 B0 03 00 00" }, // exe+72E60C cCameraGame +3B0, mulss 0.1 (in a register)
      { &rate_cameases,   rate_share,      5, "F3 45 0F 59 D7 F3 44 0F 58 D0 41 0F 28 DA" }, // exe+730B38 cCameraGame +3B0, mulss 0.1 (in a register)
      { &rate_cameases,   rate_share,      8, "F3 0F 59 CB F3 0F 58 C8 0F 28 C2 F3 0F 59 C3" }, // exe+733086 cCameraGame +3C4, mulss 0.01 (in a register)
      { &rate_cameases,   rate_share,      8, "F3 0F 59 CB F3 0F 58 C8 F3 0F 11 8B E4 03 00 00" }, // exe+7330C5 cCameraGame +3E4, mulss 0.01 (in a register)
      { &rate_cameases,   rate_share,      5, "F3 41 0F 59 CB F3 0F 58 CA F3 0F 11 8F C0 03 00 00" }, // exe+7333B9 cCameraGame +3C0 toward the player's +16BC0, mulss 0.1 (in a register)
      { &rate_cameases,   rate_share,      5, "F3 41 0F 59 CB F3 0F 58 C8 F3 0F 11 8F B0 03 00 00" }, // exe+7336ED cCameraGame +3B0 toward the player's +16BBC, mulss 0.1 (in a register)
      { &rate_cameases,   rate_share,      5, "F3 41 0F 59 C1 F3 0F 58 C1 0F 2F 05 ?? ?? ?? ??" }, // exe+73E0DB cCameraGame +240 (after a reset), mulss 0.1 (in a register)
      { &rate_cameases,   rate_share,      5, "F3 41 0F 59 C1 F3 0F 58 C1 F3 0F 11 87 40 02 00 00" }, // exe+73E125 cCameraGame +240 (after a reset), mulss 0.1 (in a register)
      { &rate_cameases,   rate_share,      5, "F3 41 0F 59 C9 F3 0F 58 CA 0F 2F 0D ?? ?? ?? ??" }, // exe+73E1D8 cCameraGame +238 (after a reset), mulss 0.1 (in a register)
      { &rate_cameases,   rate_share,      5, "F3 41 0F 59 C9 F3 0F 58 CA F3 0F 11 8F 38 02 00 00" }, // exe+73E225 cCameraGame +238 (after a reset), mulss 0.1 (in a register)
      { &rate_cameases,   rate_step,       9, "F3 44 0F 10 05 ?? ?? ?? ?? F3 44 0F 10 3D ?? ?? ?? ?? F3 41 0F 58 F0" }, // exe+730077 mode 0 (and 9): xmm8 = 0.02, added to +39C (up to 0.1) and +3B4 (up to 1.0) every frame
      { &rate_cameases,   rate_step_double, 8, "F2 0F 58 05 ?? ?? ?? ?? 66 0F 5A C8 41 0F 2F CB F3 0F 11 8F 9C 03 00 00" }, // exe+733424 mode Eh (flight unit): +39C up to 0.1, addsd 0.1 / 60
      { &rate_cameases,   rate_share_step, 12, "F3 0F 59 C3 F3 0F 58 05 ?? ?? ?? ?? F3 0F 5C C8 F3 0F 10 83 C4 03 00 00" }, // exe+73305E mode 1Eh pull-back: +3C0 -= +3C0 x 0.01 + 0.35
      { &rate_cameases,   rate_share_step, 12, "F3 0F 59 C3 F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 8B C4 03 00 00" }, // exe+733091 mode 1Eh pull-back: +3D4 -= +3D4 x 0.01 + 0.05
      { &rate_cameases,   rate_share,      7, "0F 28 D6 48 8D 55 90 48 8D 4C 24 70 E8 ?? ?? ?? ?? 4C 8D 44 24 70 48 8D 97 10 06 00 00" }, // exe+7322A9 mode 3 +610, share +62C (+628 beyond 300)
      { &rate_cameases,   rate_share,      7, "0F 28 D6 48 8D 55 90 48 8D 4C 24 70 E8 ?? ?? ?? ?? 4C 8D 44 24 70 48 8D 97 40 06 00 00" }, // exe+73240A mode 3 +640, share +654 (0.1) or +8438
      { &rate_cameases,   rate_share,      8, "0F 28 D6 48 8D 54 24 60 48 8D 4D D0 E8 ?? ?? ?? ?? 4C 8D 45 D0", 1, 0,
          "0F 28 D6 48 8D 54 24 50 48 8D 4D B0 E8 ?? ?? ?? ?? 4C 8D 45 B0" }, // exe+742175 +83B0 (exe+741B40, every frame), share 0.1, or +83AC / +83A8 while +83A0 is set
      { &rate_cameases,   rate_share,      8, "0F 28 D6 48 8D 54 24 60 48 8D 4C 24 50 E8 ?? ?? ?? ?? 4C 8D 44 24 50 48 8B D3" }, // exe+7439D1 +8AB0 (exe+743170, while +89A4 is set), share 0.1, +8AA4 or +8AA0
      { &rate_cameases,   rate_share,      8, "0F 28 D6 48 8D 54 24 60 48 8D 4C 24 40 E8 ?? ?? ?? ?? 4C 8D 44 24 40 48 8D 96 C0 89 00 00" }, // exe+743AA1 +89C0, share +7F4, 0.05 or +8A94, or 0.1 x (1 - +734 / +730)
      { &rate_cameases,   rate_share,      8, "0F 28 D6 48 8D 54 24 60 48 8D 4C 24 40 E8 ?? ?? ?? ?? 4C 8D 44 24 40 48 8D 96 D0 89 00 00" }, // exe+743ADF +89D0, the same share
      { &rate_cameases,    rate_share,      8, "F3 0F 10 93 98 05 00 00 F3 0F 5C C8 F3 0F 59 8B A0 05 00 00 F3 0F 58 C8 F3 0F 10 83 9C 05 00 00 F3 0F 5C D0 F3 0F 11 8B 94 05 00 00 F3 0F 59 93 A4 05 00 00", 1, 12 }, // exe+7270D0 camera +594, mulss [+5A0] (0.01)
      { &rate_cameases,    rate_share,      8, "F3 0F 59 93 A4 05 00 00 F3 0F 58 D0 F3 0F 10 44 24 60" }, // exe+7270F0 camera +59C, mulss [+5A4] (0.01)
      { &rate_cameases,    rate_share,      8, "F3 0F 10 8B 90 05 00 00 F3 0F 5C C8 F3 0F 59 8B A0 05 00 00 F3 0F 58 C8 F3 0F 10 83 9C 05 00 00 F3 0F 5C D0 F3 0F 11 8B 94 05 00 00 F3 0F 59 93 A4 05 00 00", 1, 12 }, // exe+727797 camera +594, mulss [+5A0]
      { &rate_cameases,    rate_share,      8, "F3 0F 59 93 A4 05 00 00 F3 0F 58 D0 F3 0F 10 44 24 40", 1, 0,
          "F3 0F 59 93 A4 05 00 00 F3 0F 58 D0 F3 0F 10 44 24 30" }, // exe+7277B7 camera +59C, mulss [+5A4]
      { &rate_cameases,    rate_share,      8, "F3 0F 59 3D ?? ?? ?? ?? F3 41 0F 5D C3" }, // exe+7278BD camera +550, mulss 0.1
      { &rate_cameases,    rate_share,      9, "F3 44 0F 59 93 90 83 00 00 F3 44 0F 58 D0" }, // exe+72A999 camera +8388 (view angle), mulss [+8390] (0.1, 0.01)
      { &rate_cameases,    rate_share,      8, "F3 0F 59 D1 F3 0F 58 D0 F3 0F 11 97 7C 83 00 00 EB ?? 8B 87 CC 81 00 00 89 87 7C 83 00 00 0F 2F BF 24 05 00 00" }, // exe+72BE79 camera +837C (distance), mulss [+8380] (in a register)
      { &rate_cameases,    rate_share,      9, "F3 44 0F 59 87 90 83 00 00 F3 44 0F 58 C0" }, // exe+72BEE4 camera +8388, mulss [+8390]
      { &rate_cameases,    rate_share,      8, "F3 0F 59 D1 F3 0F 58 D0 F3 0F 11 97 7C 83 00 00 EB ?? 8B 87 CC 81 00 00 89 87 7C 83 00 00 44 0F 2F 87 24 05 00 00" }, // exe+72DEC0 camera +837C, mulss [+8380] (in a register)
      { &rate_cameases,    rate_share,      9, "F3 44 0F 59 8F 90 83 00 00 F3 44 0F 58 C8" }, // exe+72DF2E camera +8388, mulss [+8390]
      { &rate_cameases,    rate_share,      8, "F3 0F 59 CA F3 0F 58 C8 F3 0F 11 8F 7C 83 00 00" }, // exe+72FFC2 ordinary camera +837C, mulss [+8380] (in a register, or 1)
      { &rate_cameases,    rate_share,      9, "F3 44 0F 59 9F 90 83 00 00 F3 44 0F 58 D8" }, // exe+730027 ordinary camera +8388, mulss [+8390]
      { &rate_cameases,    rate_share,      8, "F3 0F 59 BF D0 81 00 00 F3 0F 58 F8" }, // exe+730180 ordinary camera +8398 (height), mulss [+81D0] (0.01)
      { &rate_cameases,    rate_share,      5, "F3 41 0F 59 F7 F3 0F 58 F0 F3 0F 10 45 80", 1, 0,
          "F3 41 0F 59 F7 F3 0F 58 F0 F3 0F 10 44 24 70 F3 0F 58 C6 F3 0F 11 B7 08 8B 00 00" }, // exe+731394 camera +8B08, mulss 0.1 (in a register)
      { &rate_cameases,    rate_share,      8, "F3 0F 59 89 9C 83 00 00 F3 0F 58 C8" }, // exe+739065 camera +830C, mulss [+839C]
      { &rate_cameases,    rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D1 F3 0F 10 8B 4C 05 00 00", 1, 0,
          "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D1 0F 28 CE" }, // exe+739DFD camera +548, mulss 0.1
      { &rate_cameases,    rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D1 F3 0F 11 93 4C 05 00 00", 1, 0,
          "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8B 4C 05 00 00" }, // exe+739E2F camera +54C, mulss 0.1
      { &rate_cameases,    rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8B F0 07 00 00" }, // exe+73D6FA camera +7F0 back to 4, mulss 0.03
      { &rate_cameases,    rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8E 20 8A 00 00" }, // exe+743689 camera +8A20 back to 4, mulss 0.03
      { &rate_cameases,    rate_share,      5, "F3 0F 59 4B 0C F3 0F 58 4B 08 F3 0F 11 4B 08" }, // exe+743DCA camera's list of offsets +8, mulss [+C] (0.1)
      { &rate_cameases,   rate_share,      8, "F3 0F 10 9F 2C 02 00 00" }, // exe+73DFB1 scripted camera, its position's share +22C, movss
      { &rate_cameases,   rate_share,      8, "F3 0F 10 9F 30 02 00 00" }, // exe+73E045 scripted camera, its other share +230, movss
      { &rate_uieases,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 30 48 8D 4C 24 70 E8 ?? ?? ?? ?? 4C 8D 44 24 70 48 8B D3 48 8B CB E8 ?? ?? ?? ?? F3 0F 10 03 48 8D 4F 40 F3 0F 10 4B 04 F3 0F 11 44 24 30 F3 0F 10 43 08 F3 0F 11 44 24 38 F3 0F 11 4C 24 34 E8 ?? ?? ?? ?? 0F 28 B4 24 90 00 00 00" }, // exe+93D337 UIGunRange +A0, movss 0.1
      { &rate_uieases,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 07 48 8D 4D 17 E8 ?? ?? ?? ?? 4C 8D 45 17 48 8B D3" }, // exe+93D75D UIGunRangeCursor +A0, movss 0.1
      { &rate_uieases,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 30 48 8D 4C 24 70 E8 ?? ?? ?? ?? 4C 8D 44 24 70 48 8B D3 48 8B CB E8 ?? ?? ?? ?? F3 0F 10 03 48 8D 4F 40 F3 0F 10 4B 04 F3 0F 11 44 24 30 F3 0F 10 43 08 F3 0F 11 44 24 38 F3 0F 11 4C 24 34 E8 ?? ?? ?? ?? 85 C0" }, // exe+94D82C UISubQuestTimer +A0, movss 0.1
      { &rate_uieases,    rate_share,      7, "0F 28 D6 48 8D 55 07 48 8D 4D F7 E8 ?? ?? ?? ?? 4C 8D 45 F7" }, // exe+98F168 UIGunCursor +90, share by its progress in time (+A4 / +A0)
      { &rate_uieases,    rate_share,      7, "0F 28 D7 48 8D 55 07 48 8D 4D F7 E8 ?? ?? ?? ?? 4C 8D 45 F7" }, // exe+98F474 UIGunRangeCursor +D0, the same
      { &rate_shotline,   rate_step,       5, "F3 41 0F 58 C1 41 0F 28 F1 48 8D 54 24 70 48 8B CB F3 0F 11 86 30 15 00 00" }, // exe+5EDB08 BehaviorBullet frames +1530, addss 1.0 (in a register)
      { &rate_shotline,   rate_share,      7, "0F 28 DE 4C 8D 45 A0 48 8D 56 50 48 8D 4E 50 E8 ?? ?? ?? ??" }, // exe+5EDB95 BehaviorBullet +50 onto the line, share (1 - frames / 30)^2
      { &rate_bulletpath, rate_step,       8, "F3 0F 10 05 ?? ?? ?? ?? 49 8B CE F3 0F 58 86 70 11 00 00" }, // exe+6CC724 BehaviorBullet +1170 += 0.01, its place on a path
      { &rate_sway2,      rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8F E4 AF 02 00", 2 }, // exe+6D74E2 +2AFE4, mulss 0.1
      { &rate_sway2,      rate_step,       8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 11 8F 9C AF 02 00" }, // exe+6D76B1 +2AF94, mulss 0.1
      { &rate_flypoint,   rate_step,       7, "0F 28 D7 48 8D 55 ?? 48 8D 4D ?? E8 ?? ?? ?? ?? 48 8D 55 ?? 48 8B CB" }, // exe+55F0BF state 5E, a tenth of the way, movaps 0.1
      { &rate_flypush,    rate_step,       9, "41 0F 28 D0 48 8D 54 24 50 48 8D 4C 24 60 E8 ?? ?? ?? ?? F3 41 0F 10 86 84 0C 00 00" }, // exe+53BD91 state B4 (remote-controlled), the push on +27600, movaps 0.1; the brake after it already goes by the frame time
      { &rate_flypush,    rate_step,       9, "41 0F 28 D0 48 8D 54 24 50 48 8D 4D ?? E8 ?? ?? ?? ?? F3 0F 10 86 84 0C 00 00 48 8D 9E 00 76 02 00", 2 }, // exe+53CDE6 state B3 (remote-controlled, fast), exe+5436B8 state 35
      { &rate_flypush,    rate_step,       9, "41 0F 28 D0 48 8D 54 24 50 48 8D 4C 24 60 E8 ?? ?? ?? ?? F3 41 0F 10 87 84 0C 00 00" }, // exe+558D52 state E
      { &rate_flypush,    rate_step,       8, "0F 28 D7 48 8D 54 24 50 48 8D 4C 24 60 E8 ?? ?? ?? ?? F3 0F 10 87 84 0C 00 00 48 8D 9F 00 76 02 00", 2 }, // exe+5424AC state 34, exe+5B6397 Em1090
      { &rate_flypush,    rate_step,       7, "0F 28 D7 48 8D 55 B7 48 8D 4D C7 E8 ?? ?? ?? ?? F3 0F 10 83 84 0C 00 00" }, // exe+5B9ECF Em2001
      { &rate_airpull,    rate_share,      8, "F3 0F 59 05 ?? ?? ?? ?? 48 8B CF F3 0F 10 4C 24" }, // exe+600CA7 x share, mulss 0.01
      { &rate_airpull,    rate_share,      8, "F3 0F 59 8F 1C BE 02 00" }, // exe+600CB8 y share (+2BE1C)
      { &rate_airpull,    rate_share,      8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 4C 24 ?? F3 0F 11 44 24" }, // exe+600CCC z share, mulss 0.01
      { &rate_gravity,    rate_vec_add,    5, "E8 ?? ?? ?? ?? 48 8D 8E 00 0E 00 00 E8 ?? ?? ?? ?? 0F 28 D0" }, // exe+5ED5F5 BehaviorBullet +50 += the pull
      { &rate_placed,     rate_step,       8, "F3 0F 5C 83 A4 5F 00 00" }, // exe+566920 setRtn 59 fall
      { &rate_placed,     rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 ?? 48 8D 4D ?? 89 7D" }, // exe+541A65 setRtn 24 pull, movss 0.04
      { &rate_multitier,  rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 84 1F 84 C4 02 00" }, // exe+6020C5 Em0101 timer +2C484, subss 0.01667
      { &rate_multitier,  rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 84 3E 74 C4 02 00" }, // exe+60239B Em0101 timer +2C474, subss 0.01667
      { &rate_multitier,  rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 41 0F 11 84 1F 64 C4 02 00" }, // exe+602D88 Em0101 timer +2C464, subss 0.01667
      { &rate_multitier,  rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 84 3E 6C C4 02 00" }, // exe+603063 Em0101 timer +2C46C, subss 0.01667
      { &rate_multitier,  rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 03" }, // exe+69D614 Em0101 timer, subss 0.01667
      { &rate_multitier,  rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 84 2F 7C C4 02 00" }, // exe+69D719 Em0101 timer +2C47C, subss 0.01667
      { &rate_multitier,  rate_step,       8, "F3 0F 5C C6 F3 0F 11 00" }, // exe+602B8E Em0101 tier ease down, subss 0.005
      { &rate_multitier,  rate_step,       8, "F3 0F 58 C6 F3 0F 11 00" }, // exe+602BA3 Em0101 tier ease up, addss 0.005
      { &rate_multitier,  rate_step,      13, "F3 0F 5C C6 F3 41 0F 11 86 88 00 00 00" }, // exe+602BB9 Em0101 tier +88 down, subss 0.005
      { &rate_multitier,  rate_step,      13, "F3 0F 58 C6 F3 41 0F 11 86 88 00 00 00" }, // exe+602BCB Em0101 tier +88 up, addss 0.005
      { &rate_multitier,  rate_step,      10, "F3 0F 5C CE F3 41 0F 11 4E 44" }, // exe+602C8A Em0101 tier +44 down, subss 0.005
      { &rate_multitier,  rate_step,      10, "F3 0F 58 CE F3 41 0F 11 4E 44" }, // exe+602CE8 Em0101 tier +44 up, addss 0.005
      { &rate_multitier,  rate_vec_add,    5, "E8 ?? ?? ?? ?? 0F 2F B4 2F 7C C4 02 00" }, // exe+69D750 Em0101 a machine knocked out of the stack: +40 += +2C3E0, for the 0.1 s of +2C47C
      { &rate_redgirls,   rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 4C 8D 44 24 ?? 48 8D 57 50 48 8D 4F 50 E8 ?? ?? ?? ?? EB" }, // exe+5C81A7 Em7000 drift, movss 0.05
      { &rate_redgirls,   rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 4C 8D 44 24 ?? 48 8D 57 50 48 8D 4F 50 E8 ?? ?? ?? ?? BA 21 00 00 00" }, // exe+6A50F1 Em7000 drift, movss 0.05
      { &rate_engelsaim,  rate_step,      12, "F3 0F 5C C7 F3 0F 11 87 C0 C7 02 00" }, // exe+5F916C turret +2C7C0 down, subss 0.1
      { &rate_engelsaim,  rate_step,      12, "F3 0F 58 C7 F3 0F 11 87 C0 C7 02 00" }, // exe+5F9190 turret +2C7C0 up, addss 0.1
      { &rate_engelsaim,  rate_step,      12, "F3 0F 5C C7 F3 0F 11 87 C8 C7 02 00" }, // exe+5F926E turret +2C7C8 down, subss 0.1
      { &rate_engelsaim,  rate_step,      12, "F3 0F 58 C7 F3 0F 11 87 C8 C7 02 00" }, // exe+5F9292 turret +2C7C8 up, addss 0.1
      { &rate_engelsaim,  rate_step,      12, "F3 0F 58 CA F3 0F 11 8B 94 00 00 00" }, // exe+681EE4 aim +94 up, addss 0.008727
      { &rate_engelsaim,  rate_step,      12, "F3 0F 5C C2 F3 0F 11 83 94 00 00 00" }, // exe+681F0A aim +94 down, subss 0.008727
      { &rate_engelsaim,  rate_share,      8, "F3 0F 59 CF F3 0F 58 C8 F3 0F 11 8F B0 C3 02 00" }, // exe+681145 aim ease, mulss 0.01
      { &rate_shock,      rate_step,      11, "F3 0F 5C CE 48 8D 93 80 5F 00 00" }, // exe+5476F1 state A8 frames left, subss 1.0
      { &rate_shock,      rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 ?? 48 8D 4D ?? E8 ?? ?? ?? ?? 48 8D 55 ?? 48 8B CB E8 ?? ?? ?? ?? EB" }, // exe+547784 state A8 pull, movss 0.1
      { &rate_shock,      rate_step,      11, "F3 0F 5C C6 48 8D 93 80 5F 00 00" }, // exe+550EA7 state A7 frames left, subss 1.0
      { &rate_shock,      rate_share,      9, "41 0F 28 D0 48 8D 54 24 ?? 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 48 8D 54 24 ?? 48 8B CB" }, // exe+550F3B state A7 pull, movaps 0.1
      { &rate_bosstimers, rate_past_zero,  8, "F3 0F 11 8F BC C3 02 00" }, // exe+6805A3 Em1100 +2C3BC
      { &rate_bosstimers, rate_past_zero,  8, "F3 0F 11 8F 4C C5 02 00" }, // exe+6805D0 Em1100 +2C54C
      { &rate_bosstimers, rate_past_zero,  8, "F3 0F 11 8F 94 C3 02 00" }, // exe+68303A Em3000 +2C394
      { &rate_bosstimers, rate_reload,    10, "C7 87 BC C3 02 00 00 00 80 3E", 3 }, // exe+6809AC Em1100, 0.25 s
      { &rate_bosstimers, rate_reload,    10, "C7 87 BC C3 02 00 AB AA 2A 3E", 2 }, // exe+680A50 Em1100, 0.1667 s
      { &rate_bosstimers, rate_reload,    10, "C7 87 BC C3 02 00 55 55 D5 3E" }, // exe+680F90 Em1100, 0.4167 s
      { &rate_bosstimers, rate_reload,    10, "C7 87 BC C3 02 00 9A 99 19 3E" }, // exe+6812D0 Em1100, 0.15 s
      { &rate_bosstimers, rate_reload,    10, "C7 87 BC C3 02 00 89 88 08 3E" }, // exe+681424 Em1100, 0.1333 s
      { &rate_bosstimers, rate_reload,    10, "C7 87 4C C5 02 00 89 88 08 3E" }, // exe+681B15 Em1100, 0.1333 s
      { &rate_bosstimers, rate_reload,    10, "C7 87 94 C3 02 00 89 88 08 3E" }, // exe+6836C1 Em3000, 0.1333 s
      { &rate_bosstimers, rate_reload,    10, "C7 87 94 C3 02 00 00 00 80 3E" }, // exe+6837CC Em3000, 0.25 s
      { &rate_bosstimers, rate_reload,    10, "C7 87 94 C3 02 00 55 55 D5 3E" }, // exe+6837F9 Em3000, 0.4167 s
      { &rate_podprogs,   rate_reload,    10, "C7 87 0C 3A 00 00 CD CC CC 3D 41 B8 02 00 04 00", 2 }, // exe+6F8871 A100 Decoy, a shot every 0.1 s, and exe+6E6F4D, its twin
      { &rate_podprogs,   rate_reload,    10, "C7 87 04 3A 00 00 CD CC CC 3D" }, // exe+6E945D R050 Spear, the next spear after 0.1 s
      { &rate_podprogs,   rate_reload_eax, 6, "89 87 08 3A 00 00 41 B8 02 00 04 00" }, // exe+6F42DD A130 Gravity Bomb, a bomb every 0.25 s
      { &rate_buddyfire,  rate_reload,    10, "C7 83 C8 64 01 00 CD CC CC 3D" }, // exe+520318 Pl0000 as a partner, +164C8: the first shot of a burst (1 or 2 s) after 0.1 s
      { &rate_buddyfire,  rate_reload_eax2, 6, "89 83 C8 64 01 00 C7 83 E0 0D 00 00 0A 00 00 00" }, // exe+520399 ... and the next ones every 0.1 s (0.05 when told to attack all out)
      { &rate_enrepeats,  rate_past_zero,  8, "F3 0F 11 8B 94 C3 02 00 73 06" }, // exe+67B8A8 Em0000 +2C394, during animation event 22h
      { &rate_enrepeats,  rate_reload,    10, "C7 83 94 C3 02 00 9A 99 19 3E" }, // exe+67B9A4 ... every 0.15 s
      { &rate_enrepeats,  rate_past_zero,  8, "F3 0F 11 8F 9C C4 02 00 73 06" }, // exe+67BD54 Em0010 +2C49C, during animation event 22h
      { &rate_enrepeats,  rate_reload,    10, "C7 87 9C C4 02 00 9A 99 19 3E" }, // exe+67BF26 ... every 0.15 s
      { &rate_enrepeats,  rate_past_zero,  8, "F3 0F 11 8E AC C3 02 00 73 07" }, // exe+67C55C Em0030 +2C3AC, during animation event 21h
      { &rate_enrepeats,  rate_reload,    10, "C7 86 AC C3 02 00 AB AA AA 3D" }, // exe+67C9E6 ... every 0.0833 s
      { &rate_enrepeats,  rate_past_zero,  8, "F3 0F 11 83 A4 CF 02 00 73 0C" }, // exe+67D69B Em0101 +2CFA4
      { &rate_enrepeats,  rate_reload,    10, "C7 83 A4 CF 02 00 00 00 80 3E" }, // exe+67D6B6 ... every 0.25 s
      { &rate_enrepeats,  rate_past_zero,  8, "F3 0F 11 8F 08 AD 02 00 77 0A" }, // exe+6B6FF5 Em0050, Em0060, Em0061 +2AD08
      { &rate_enrepeats,  rate_reload,    10, "C7 87 08 AD 02 00 CD CC CC 3E" }, // exe+6B74A2 ... every 0.4 s
      { &rate_enrepeats,  rate_reload,    10, "C7 87 4C AF 02 00 CD CC 4C 3D" }, // exe+6C755E enemies +2AF4C, an effect every 0.05 s
      { &rate_enrepeats,  rate_past_zero,  8, "F3 0F 11 8F 4C AF 02 00 77 06" }, // exe+6C7588 ...
      { &rate_enrepeats,  rate_reload,     7, "C7 47 78 CD CC 4C 3D" }, // exe+6C9D06 enemies, one per part +78, an effect every 0.05 s
      { &rate_enrepeats,  rate_past_zero,  5, "F3 0F 11 4F 78 77 04" }, // exe+6C9D2F ...
      { &rate_flyrepeats, rate_reload,    10, "C7 83 60 1A 00 00 00 00 00 3F" }, // exe+5BE1B1 Em4000Core +1A60, 10 rounds, every 0.5 s
      { &rate_flyrepeats, rate_reload,    16, "F3 0F 10 05 ?? ?? ?? ?? F3 0F 11 83 60 1A 00 00 48 8D 8D 80" }, // exe+5C04C2 Em4000Core +1A60, over 5 s, every 0.0667 s
      { &rate_flyrepeats, rate_reload,    16, "F3 0F 10 05 ?? ?? ?? ?? F3 0F 11 83 10 0F 00 00 4C 8B BC 24" }, // exe+5C2C47 Em4000Gun +F10, over 2 s, every 0.1333 s
      { &rate_gunrepeats, rate_past_zero,  9, "F3 41 0F 11 8D 14 09 00 00 73 0D" }, // exe+67A783 Bga100 +914
      { &rate_gunrepeats, rate_reload,    11, "41 C7 85 14 09 00 00 AB AA AA 3D" }, // exe+67A7EA ... every 0.0833 s
      { &rate_gunrepeats, rate_reload,    10, "C7 83 28 01 00 00 CD CC CC 3D 48 39" }, // exe+68F933 BehaviorFunnel +128, every 0.1 s
      { &rate_gunrepeats, rate_reload,    10, "C7 87 08 3A 00 00 00 00 80 3E 41 B8 02 00 04 00" }, // exe+6BC1FA BehaviorFunnel +3A08, every 0.25 s
      { &rate_gunrepeats, rate_reload,    10, "C7 86 04 3A 00 00 CD CC CC 3D" }, // exe+6BE018 BehaviorFunnel +3A04, every 0.1 s
      { &rate_gunrepeats, rate_reload,    10, "C7 87 1C 16 00 00 CD CC 4C 3E" }, // exe+6CBDFC BehaviorBullet +161C, every 0.2 s
      { &rate_gunrepeats, rate_reload,    10, "C7 87 D0 1C 00 00 CD CC CC 3D" }, // exe+6D14D4 BehaviorFunnel +1CD0, every 0.1 s
      { &rate_gunrepeats, rate_reload_eax3,  6, "89 87 7C 0C 00 00 48 8B 07" }, // exe+7071A8 Pl0013 +C7C, every 0.2 s

      // Behavior's slot +20 is "how many frames is this step?", and it is 1 for every class (exe+437F70).
      //   Only five places ask.  An attack's TIME_<n> (a weapon's or an android's attack table) is one of
      //     them, for a plunge from the air, which ends after 45 frames; the player's own counts by time
      { &rate_hackdown,   rate_before_0,   8, "F3 0F 10 8F F8 3E 00 00 F3 0F 5C C8" }, // exe+6B954B a destroyed hacking enemy (+3EF0 its step), +3EF8: 5 frames until it cannot be hit
      { &rate_hackdown,   rate_before_0,   8, "F3 0F 10 8F F4 3E 00 00 F3 0F 5C C8", 2 }, // exe+6B95D4, 6B960C ... +3EF4: 12 frames until it is hidden, 300 until it is removed
      { &rate_npcattacks, rate_before_0,  10, "0F 28 C8 48 8D 8B E0 14 00 00 E8 ?? ?? ?? ?? 85 C0" }, // exe+70CF05 AttackStateNPC: TIME_<n>, how long an attack goes on
      { &rate_npcattacks, rate_before_0,   8, "FF 50 20 0F 28 D0 48 8D 54 24 ??", 1, 3 }, // exe+70EBC9 DamageStateNPC: thrown back 0.4 m a frame
      { &rate_hackprog,   rate_step,       8, "F3 0F 10 35 ?? ?? ?? ?? FF 92 00 01 00 00 F3 0F 10 8F 04 65 01 00" }, // exe+42BC1E 9S hacks Eve +16500, movss 0.0001
      { &rate_elevwait,   rate_step,       8, "F3 0F 5C C8 F3 0F 5C 0D ?? ?? ?? ?? F3 0F 11 4F 14 0F 57 C0 0F 2F C8", 4, 4 }, // exe+829CAA, 829D2D, 82A3C6, 82A445 elevator wait +14 -= step + 1, subss 1.0
      { &rate_looks,      rate_share,      5, "F3 41 0F 59 CA F3 0F 58 C8 F3 0F 11 8F BC 75 02 00 F3 0F 10 0D" }, // exe+55BCEB +275BC, mulss 0.1
      { &rate_looks,      rate_share,      8, "F3 0F 59 35 ?? ?? ?? ?? F3 0F 58 F2", 2 }, // exe+55C135 +275D8, mulss 0.01
      { &rate_looks,      rate_share,      5, "F3 41 0F 59 CA F3 0F 58 C8 F3 0F 11 8F 98 0C 00 00", 2 }, // exe+55C0CE +C98, mulss 0.1
      { &rate_looks,      rate_share,      5, "F3 41 0F 59 C8 F3 0F 58 C8 F3 0F 11 8E BC 75 02 00" }, // exe+564C4B +275BC (Em kin), mulss 0.1
      { &rate_looks,      rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 ?? 0F 57 C0" }, // exe+564E22 state 4D pull, movss 0.1
      { &rate_looks,      rate_share,      5, "F3 41 0F 59 FB F3 0F 58 F8 F3 0F 11 BF 30 0C 00 00" }, // exe+421318 +C30, mulss 0.05
      { &rate_looks,      rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8B C8 75 02 00" }, // exe+578374 +275C8, mulss 0.1
      { &rate_looks,      rate_step,       8, "F3 0F 10 87 A4 C3 02 00" }, // exe+57842F Em0040 +2C3A0 ramp, movss 0.005
      { &rate_looks,      rate_share,      8, "F3 0F 59 C7 F3 0F 58 C6 E8 ?? ?? ?? ?? 0F 28 7C 24" }, // exe+5784E6 Em0040 +2C3A8, mulss the ramp
      { &rate_looks,      rate_share,      8, "F3 0F 59 35 ?? ?? ?? ?? F3 0F 58 73 4C" }, // exe+410BC3 foot placement, mulss 0.3
      { &rate_looks,      rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4B 2C" }, // exe+41119C foot placement, mulss 0.3
      { &rate_looks,      rate_keep,       8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 43 2C" }, // exe+4111BF foot placement, mulss 0.9
      { &rate_looks,      rate_keep,       8, "F3 0F 59 15 ?? ?? ?? ?? F3 44 0F 10 1D" }, // exe+4111EC foot placement, mulss 0.9
      { &rate_looks,      rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D0 0F 2F CA" }, // exe+5EF763 +2ACFC, mulss 0.1
      { &rate_looks,      rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 89 94 0C 00 00" }, // exe+69091D +C94, mulss 0.05
      { &rate_looks,      rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4B 48 F3 0F 5C C1" }, // exe+67CDC7 +48, mulss 0.15
      { &rate_looks,      rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4E 48" }, // exe+6C9FE7 +48, mulss 0.15
      { &rate_looks,      rate_share,     12, "F3 0F 59 C6 F3 0F 58 87 94 00 00 00" }, // exe+6BB172 +94, mulss 0.1
      { &rate_looks,      rate_share,      8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 C1 F3 0F 11 83 6C 7E 02 00" }, // exe+6BF15A +27E6C, mulss 0.1
      { &rate_looks,      rate_share,      5, "F3 41 0F 59 C1 F3 0F 58 C1 F3 0F 11 87 6C 7E 02 00" }, // exe+6BF4F5 +27E6C, mulss 0.075
      { &rate_looks,      rate_share,      7, "F3 0F 59 CA 0F 57 D2 F3 0F 58 C8" }, // exe+6BFA49 +2C398, mulss 0.1
      { &rate_looks,      rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 89 80 00 00 00" }, // exe+6885D5 +80, mulss 0.05
      { &rate_looks,      rate_share,      9, "F3 0F 59 CE F3 0F 58 4F 44" }, // exe+5BA424 Em2100Parts +44, mulss 0.3
      { &rate_looks,      rate_keep,       8, "F3 0F 59 05 ?? ?? ?? ?? 0F 57 C9 F3 0F 10 35", 1, 0,
          "F3 0F 59 05 ?? ?? ?? ?? F3 0F 10 35 ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? 0F 28 DE F3 0F 11 43 44" }, // exe+5BA94A Em2100Parts +44, mulss 0.95
      { &rate_looks,      rate_ease_call,  5, "0F 28 DE F3 0F 11 43 44 F3 0F 10 83 80 00 00 00 E8", 1, 16 }, // exe+5BA96D Em2100Parts
      { &rate_looks,      rate_ease_call,  5, "E8 ?? ?? ?? ?? F3 0F 11 83 84 00 00 00 E9" }, // exe+5BA98C Em2100Parts
      { &rate_looks,      rate_before_0,   8, "F3 0F 58 87 80 00 00 00 E8" }, // exe+5BA43A Em2100Parts spin
      { &rate_looks,      rate_before_0,   8, "F3 0F 58 87 84 00 00 00 E8" }, // exe+5BA457 Em2100Parts spin
      { &rate_looks,      rate_step,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 60 0C 00 00" }, // exe+597BFE Em8800Parts +C60, addss 0.1
      { &rate_looks,      rate_step,       8, "F3 0F 58 0D ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? 0F 2F 0D" }, // exe+6BAC54 Em8000 +2C3E0, addss 0.0001745
      { &rate_looks,      rate_step,       8, "F3 0F 5C 0D ?? ?? ?? ?? 0F 57 C0" }, // exe+6BAC89 Em8000 +2C3E0, subss 0.01745
      { &rate_looks,      rate_step,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 A8 C3 02 00" }, // exe+687A0B Em8002 +2C3A8, addss 0.0001745
      { &rate_looks,      rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 83 A8 C3 02 00" }, // exe+687A37 Em8002 +2C3A8, subss 0.01745
      { &rate_looks,      rate_step,       8, "F3 0F 58 0D ?? ?? ?? ?? F3 0F 11 8F C0 75 02 00" }, // exe+5B7877 Em2000 +275C0, addss 0.03491
      { &rate_looks,      rate_step,       9, "F3 0F 58 C6 0F 29 7C 24" }, // exe+6A1D3C Em2000 +90
      { &rate_looks,      rate_before_0,   5, "F3 0F 58 43 18 F3 0F 11 43 18 8B 87 90 05 00 00" }, // exe+65CDDC Em5000FloatRubble +18
      { &rate_looks,      rate_step,       9, "F3 0F 5C C1 F3 0F 11 43 18" }, // exe+65CE30 Em5000FloatRubble +18
      { &rate_looks,      rate_reg_keep,   7, "F3 0F 5C FE 0F 28 CE", 2 }, // exe+5743D0 air speed blend
      { &rate_looks,      rate_reg_keep,   7, "F3 0F 5C F7 0F 28 C7" }, // exe+68FF5D air speed blend
      { &rate_looks,      rate_after_0,    5, "F3 41 0F 5F C1 F3 0F 58 C1" }, // exe+6BBBF9 Em0120 +80
      { &rate_looks,      rate_before_8,   5, "F3 44 0F 58 C1 41 0F 28 C0 E8" }, // exe+6BBCED Em0120 +80
      { &rate_plsteps,    rate_step,       8, "F3 0F 5C 83 80 1A 00 00 F3 0F 11 83 7C 1A 00 00" }, // exe+4ADACB a dying android's health +1A7C -= +1A80
      { &rate_plsteps,    rate_step,       8, "F3 0F 10 1D ?? ?? ?? ?? 48 8D 4C 24 40 0F 57 D2 F3 0F 11 74 24 20 0F 57 C9 E8 ?? ?? ?? ?? 4C 8D 84 24 80 00 00 00", 1, 0,
          "F3 0F 10 1D ?? ?? ?? ?? 48 8D 4C 24 40 0F 57 D2 F3 0F 11 74 24 20 0F 57 C9 E8 ?? ?? ?? ?? 4C 8D 44 24 70 48 8D 54 24 40 48 8D 4C 24 40 E8 ?? ?? ?? ?? 48 8D 9F C0 1A 00 00" }, // exe+4C978B Pl0000 +1AC0 speed-up, movss 0.005
      { &rate_plsteps,    rate_keep,       8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 9F C0 1A 00 00" }, // exe+4C97FD Pl0000 +1AC0 slow-down, movss 0.9
      { &rate_plsteps,    rate_share,      8, "F3 0F 59 05 ?? ?? ?? ?? 48 8B CB F3 0F 58 05 ?? ?? ?? ??" }, // exe+4C2C5D Pl0000 state 0x9A +90, mulss 0.02
      { &rate_plsteps,    rate_step,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 5C C8 F3 0F 11 8B 90 00 00 00 FF 90 28 02 00 00" }, // exe+4C2C68 Pl0000 state 0x9A +90, addss 0.0314
      { &rate_plsteps,    rate_share,      8, "F3 0F 59 05 ?? ?? ?? ?? 0F 28 D6 48 8B CB" }, // exe+4C2D43 Pl0000 state 0x9A +90, mulss 0.1
      { &rate_plsteps,    rate_step,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 5C C8 F3 0F 11 8B 90 00 00 00 0F 28 CE" }, // exe+4C2D51 Pl0000 state 0x9A +90, addss 0.157
      { &rate_plsteps,    rate_share,      7, "F3 0F 59 C6 48 8B CB F3 0F 58 05 ?? ?? ?? ??" }, // exe+713084 Pl0013 +90, mulss 0.02 (in a register)
      { &rate_plsteps,    rate_step,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 5C C8 F3 0F 10 83 94 00 00 00", 2 }, // exe+71308B and exe+713155 Pl0013 +90, addss 0.0314 and 0.157
      { &rate_plsteps,    rate_vec_add,    5, "E8 ?? ?? ?? ?? F3 0F 10 8B 90 00 00 00 48 8B CB" }, // exe+71313A Pl0013 forward by its speed +C70
      { &rate_plsteps,    rate_share,      8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 05 ?? ?? ?? ?? F3 0F 5C C8" }, // exe+71314D Pl0013 +90, mulss 0.1
      { &rate_plsteps,    rate_step,       8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 87 6C 0C 00 00" }, // exe+706D35 Pl0013 place on a path +C6C, mulss 0.01
      { &rate_plsteps,    rate_step,       8, "F3 0F 59 05 ?? ?? ?? ?? 4C 8B BC 24 D8 00 00 00" }, // exe+716818 Pl1001 place on a path +58, mulss 0.01
      { &rate_plsteps,    rate_step,       8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 87 74 1A 00 00 41 0F 2F C0 F3 0F 11 87 74 1A 00 00 72 ??" }, // exe+4C652B Pl0000 place on a path +1A74, mulss 0.01
      { &rate_plsteps,    rate_step,       9, "F3 44 0F 59 05 ?? ?? ?? ?? F3 44 0F 58 87 68 08 00 00" }, // exe+44F7E0 Ba0110 place on a path +868, mulss 0.01
      { &rate_plsteps,    rate_share,      8, "48 8B BC 24 90 00 00 00 F3 0F 10 35 ?? ?? ?? ?? 76 ??", 1, 8 }, // exe+71C00C Pl1000 following, movss 0.01
      { &rate_plsteps,    rate_share,      8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 58 D0 F3 0F 11 97 84 1A 00 00" }, // exe+4D41AC Pl0000 +1A84, mulss 0.05
      { &rate_plsteps,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 70 48 8D 4D A0 E8 ?? ?? ?? ?? 4C 8D 45 A0", 1, 0,
          "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 60 48 8D 4D C0 E8 ?? ?? ?? ?? 4C 8D 45 C0 48 8D 57 50 48 8D 4D 80" }, // exe+4C647F Pl0000 position, movss 0.1
      { &rate_plsteps,    rate_vec_add,    5, "E8 ?? ?? ?? ?? F3 0F 10 06 0F 28 B4 24 A0 00 00 00" }, // exe+4B86C6 Pl0000 +15BE0 += (+1A74, +1A78)
      { &rate_plsteps,    rate_vec_add,    5, "E8 ?? ?? ?? ?? 4C 8D 86 80 06 01 00 48 8D 55 17 48 8D 4D F7" }, // exe+4E309F Pl0000 in a sandstorm: would the wind +16D70 take her back?
      { &rate_plsteps,    rate_vec_copy,   5, "E8 ?? ?? ?? ?? 85 FF 48 8B BC 24 D0 00 00 00 75" }, // exe+4E30D6 Pl0000 in a sandstorm: the wind's push in this frame
      { &rate_plsteps,    rate_step,       9, "0F 28 DF F3 0F 11 44 24 20 0F 57 D2 0F 57 C9 E8 ?? ?? ?? ?? 4C 8D 44 24 40 48 8D 54 24 30" }, // exe+471DE2 Pl0000 steered along (+14D0): faster by the stick, movaps
      { &rate_plsteps,    rate_keep,       8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 99 D0 14 00 00" }, // exe+471E45 ... and slower without it, movss 0.9
      { &rate_plsteps,    rate_keep,       8, "48 8D 9F 80 14 00 00 73 ?? F3 0F 10 15 ?? ?? ?? ?? 48 8B D3 48 8B CB", 2, 9 }, // exe+4B7247, 4B8BBA Pl0000 +1480 without the stick, movss 0.9
      { &rate_plsteps,    rate_keep,       7, "41 0F 28 D4 49 8B D6 49 8B CE E8 ?? ?? ?? ?? F3 0F 10 87 D8 1A 00 00" }, // exe+4C4BB7 Pl0000 +1AD0 without the stick, movaps 0.9
      { &rate_plsteps,    rate_keep,       8, "F3 0F 10 15 ?? ?? ?? ?? E8 ?? ?? ?? ?? F3 0F 10 87 C8 1A 00 00", 1, 0,
          "F3 0F 10 15 ?? ?? ?? ?? 48 8B D7 48 8B CF E8 ?? ?? ?? ?? F3 0F 10 83 C8 1A 00 00" }, // exe+4CED2A Pl0000 +1AC0 without the stick, movss 0.9
      { &rate_plsteps,    rate_keep,       7, "41 0F 28 D1 48 8B D3 48 8B CB E8 ?? ?? ?? ?? 48 8B CB" }, // exe+42F140 Pl0000 +109A0 back to 0, movaps 0.9
      { &rate_plsteps,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8D 97 64 5B 01 00 48 8D 4C 24 30" }, // exe+4E2470 the flight unit, back into its ring round a boss, movss 0.05
      { &rate_plsteps,    rate_step,       8, "F3 0F 10 97 5C 2B 01 00 48 8D 54 24 40 48 8D 4C 24 40 E8" }, // exe+4E241F ... the same for Em1100, by +12B5C (1 m)
      { &rate_plsteps,    rate_step,       8, "F3 0F 59 0D ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? F3 44 0F 10 15" }, // exe+52A2E7 Pl0000 gauge +16A28 in states 8 and 9, mulss -5
      { &rate_plsteps,    rate_step,       8, "F3 0F 59 3D ?? ?? ?? ?? 0F 28 CF 48 8B CB" }, // exe+52A3AD ... fills up again, mulss 0.05
      { &rate_plsteps,    rate_step,       7, "41 0F 28 C8 48 8B CB E8 ?? ?? ?? ?? 48 8D 8B A0 0C 00 00" }, // exe+52A1F3 ... in the flight unit, movaps 1
      { &rate_plsteps,    rate_step,       8, "F3 0F 10 0D ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? E9 ?? ?? ?? ?? 48 8D 8B A0 0C 00 00" }, // exe+52A20F ... the same, movss 3
      { &rate_plsteps,    rate_step,       8, "F3 0F 10 0D ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? E9 ?? ?? ?? ?? F7 05" }, // exe+52A238 ... the same, movss 2
      { &rate_ensteps,    rate_step,       8, "F3 0F 10 83 74 2D 00 00 F3 0F 58 83 70 2D 00 00" }, // exe+41827C Baa020 speed +2D70 += +2D74 (60 frames)
      { &rate_ensteps,    rate_step,       8, "F3 0F 5C 83 74 2D 00 00 F3 0F 11 83 70 2D 00 00" }, // exe+41829B Baa020 speed +2D70 -= +2D74 (20 frames)
      { &rate_ensteps,    rate_step,       8, "F3 0F 10 93 70 2D 00 00 48 8D 54 24 40" }, // exe+46FCC7 Baa020 forward by +2D70
      { &rate_ensteps,    rate_step,       8, "F3 0F 10 87 94 44 00 00 F3 0F 58 87 90 44 00 00" }, // exe+68C094 Et2010 speed +4490 += +4494
      { &rate_ensteps,    rate_after_2,    9, "0F 57 DB F3 0F 11 44 24 20 0F 57 C9 0F 57 F6" }, // exe+68C0DA Et2010 height, and its parts'
      { &rate_ensteps,    rate_step,       8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 10 4F 54 F3 0F 5C C8 F3 0F 10 05 ?? ?? ?? ??" }, // exe+6C23D0 BehaviorFunnel bob, mulss 0.02
      { &rate_ensteps,    rate_step,       8, "83 BF 78 06 00 00 00 7E ?? F3 0F 10 1D", 1, 9 }, // exe+5571B8 every enemy, forward (+678), movss 0.02
      { &rate_ensteps,    rate_step,       8, "F3 0F 10 1D ?? ?? ?? ?? 48 8D 4C 24 40 0F 57 D2 F3 0F 11 74 24 20 0F 57 C9 E8 ?? ?? ?? ?? F3 0F 10 93 94 00 00 00" }, // exe+559E59 every enemy, forward (+2819C), movss 0.02
      { &rate_ensteps,    rate_step,       8, "F3 0F 10 1D ?? ?? ?? ?? 0F 28 D7 0F 28 CF 48 8D 4C 24 40" }, // exe+683A08 Em3000 +27E80 speed-up, movss 0.005
      { &rate_ensteps,    rate_share,      8, "41 0F 28 D0 44 89 7D 8B 48 8D 55 87" }, // exe+5655E6 every enemy, position, movaps 0.1
      { &rate_ensteps,    rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 87 48 8D 4D 87" }, // exe+5656DB every enemy, position, movss 0.1
      { &rate_ensteps,    rate_step,       8, "F3 0F 10 97 E4 AF 02 00 48 8D 55 F7" }, // exe+6D7549 shoot 'em up flyers' side sway +2B000 by +2AFE4
      { &rate_ensteps,    rate_before_0,   8, "F3 0F 58 81 94 00 00 00 F3 0F 11 81 94 00 00 00" }, // exe+6D9EE4 Et0024 spin +94
      { &rate_ensteps,    rate_grow,       8, "F3 0F 59 0D ?? ?? ?? ?? 0F 2F CA F3 0F 11 89 0C 5A 00 00" }, // exe+6D9EF6 Et0024 spin's start +5A0C, mulss 1.2
      { &rate_ensteps,    rate_grow,       8, "F3 0F 59 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 94 59 00 00", 2 }, // exe+6AC4B8, 6AC5AE Et0022 +5994 grows from 0.1 to 1, mulss 1.2
      { &rate_ensteps,    rate_share,      9, "F3 44 0F 10 25 ?? ?? ?? ?? 0F 1F 84 00 00 00 00 00", 1, 0,
          "F3 44 0F 10 25 ?? ?? ?? ?? 0F 1F 80 00 00 00 00" }, // exe+6579EF Em3000, movss 0.5
      { &rate_ensteps,    rate_step,       5, "F3 0F 10 57 7C 48 8D 54 24 50 F3 0F 10 77 74" }, // exe+70FCBC flying NPC along its route, movss +7C
      { &rate_ensteps,    rate_step,       5, "F3 0F 10 57 7C 48 8D 54 24 50 48 8D 4C 24 30" }, // exe+70FD96 flying NPC along its route, movss +7C
      { &rate_ensteps,    rate_step,       8, "0F 28 D8 F3 0F 11 45 44 E8 ?? ?? ?? ??" }, // exe+68F096 RunStateEnemy moves by its +44 (0.2 m), movaps xmm3,xmm0
      { &rate_ensteps,    rate_before_1,   5, "F3 0F 58 4F 54 F3 0F 11 4F 54 F3 0F 5C C8" }, // exe+43F91F BehaviorMovableBlock falls: height += its speed +B24
      { &rate_ensteps,    rate_before_1,   5, "F3 0F 58 4B 54 F3 0F 11 4B 54" }, // exe+714744 Pl1000JetComeOutStateNPC rises by its speed +60
      { &rate_ensteps,    rate_step,       8, "F3 0F 10 86 78 17 00 00 4C 8D 46 50 F3 41 0F 58 47 44" }, // exe+68679D Em5000FloatFloor, the pieces fall by their speed +1778
      { &rate_ensteps,    rate_before_1,   5, "F3 0F 58 4F 54 F3 0F 11 4F 54 E8 ?? ?? ?? ??" }, // exe+71571D Pl1001ComeOutStateNPC, the same
      { &rate_ensteps,    rate_vec_add,    5, "48 8D 8E F0 0D 00 00 E8 ?? ?? ?? ?? 4C 8D 86 F0 0D 00 00 48 8D 56 50 48 8D 4E 50 E8", 1, 27 }, // exe+6E4F6C BehaviorBullet, a missile that falls, +50 += +DF0 (its other states multiply by the frame time)
      { &rate_ensteps,    rate_share,      8, "F3 0F 10 1D ?? ?? ?? ?? 4C 8D 45 ?? 48 8D 56 50 48 8D 4D ?? E8 ?? ?? ?? ??" }, // exe+66F0AC a part of Em0101 (+2CDA0) turns toward its target, slerp 0.1
      { &rate_ensteps,    rate_keep,       8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 8F 00 76 02 00 48 8B D1" }, // exe+5422A4 every enemy, coming to a stop (+27600), movss 0.9
      { &rate_ensteps,    rate_keep,       8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 8E 00 76 02 00 48 8B D1" }, // exe+5434EF every enemy, the same, movss 0.9
      { &rate_ensteps,    rate_keep,       8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 97 00 76 02 00 48 8D 4D ??", 4 }, // exe+555C75, 556BC5 every enemy, 5C3FD8, 5C4E01 Em5000: +27600 = +27600 x 0.9 ...
      { &rate_ensteps,    rate_share,      9, "41 0F 28 D1 48 8D 54 24 ?? 48 8D 4D 80 E8 ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? 48 8D 97 00 76 02 00", 3 }, // exe+555C63, 556BB3, 5C4DEF ... + 0.1 of the speed to reach, movaps
      { &rate_ensteps,    rate_share,      8, "0F 28 D6 48 8D 54 24 60 48 8D 4D 80 E8 ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? 48 8D 97 00 76 02 00" }, // exe+5C3FC7 ... the same, movaps 0.1
      { &rate_camsteps,   rate_share,      5, "F3 41 0F 59 C0 F3 0F 5C F0 0F 28 C1" }, // exe+7324C6 sway +8AEC back to the middle, mulss 0.1 (in a register)
      { &rate_camsteps,   rate_share,      5, "F3 41 0F 59 C0 F3 0F 5C C8 F3 0F 11 B7 EC 8A 00 00" }, // exe+7324D2 sway +8AF0 back to the middle, mulss 0.1 (in a register)
      { &rate_camsteps,   rate_share,      8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 5C C8 0F 28 C2 F3 0F 59 05 ?? ?? ?? ?? F3 0F 5C D0" }, // exe+73255B sway, mulss 0.01
      { &rate_camsteps,   rate_share,      8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 5C D0 F3 0F 11 8F EC 8A 00 00" }, // exe+73256A sway, mulss 0.01
      { &rate_camsteps,   rate_step,       8, "F3 0F 59 35 ?? ?? ?? ?? F3 44 0F 59 05 ?? ?? ?? ??" }, // exe+732620 sway by the stick, mulss 0.0002
      { &rate_camsteps,   rate_step,       9, "F3 44 0F 59 05 ?? ?? ?? ?? F3 0F 58 B7 EC 8A 00 00" }, // exe+732628 sway by the stick, mulss 0.0002
      { &rate_camsteps,   rate_share,      9, "F3 44 0F 10 9F 20 02 00 00 FF C8 89 87 1C 02 00 00" }, // exe+73E0A8 scripted camera, position share +220
      { &rate_camsteps,   rate_share,      8, "F3 0F 10 97 40 02 00 00 EB ?? E8 ?? ?? ?? ??" }, // exe+73E169 scripted camera, position share +240
      { &rate_camsteps,   rate_share,      8, "F3 0F 10 B7 18 02 00 00 FF C8 89 87 14 02 00 00" }, // exe+73E1A2 scripted camera, aim share +218
      { &rate_camsteps,   rate_share,      8, "F3 0F 10 97 38 02 00 00 EB ?? E8 ?? ?? ?? ??" }, // exe+73E269 scripted camera, aim share +238
      { &rate_camsteps,   rate_share,      8, "F3 0F 59 8B 10 08 00 00 F3 0F 58 C8" }, // exe+72AD84 side offset +808, mulss +810
      { &rate_camsteps,   rate_keep,       8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 97 B0 05 00 00" }, // exe+743FFC a path camera's lead before a runner, +5B0 = +5B0 x 0.98 ...
      { &rate_camsteps,   rate_share,      8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 54 24 30 48 8D 8C 24 80 00 00 00" }, // exe+744015 ... + 0.02 of the lead to reach
      { &rate_camsteps,   rate_keep,       8, "F3 0F 10 15 ?? ?? ?? ?? 39 AF C0 05 00 00" }, // exe+744084 ... and back to 0, movss 0.95
    };

    uint8_t* chase = BuildRateChase (e);
    bool     every = true;

    for (size_t i = 0; i < std::size (list); ++i)
    {
      const auto& t = list [i];

      auto   sites = FindAll (t.group->name, t.pattern, t.offset, t.count);
      size_t len   = t.len;

      if (sites.empty () && t.other != nullptr)
      {
        sites = FindAll (t.group->name, t.other,   t.offset, t.count);
        len   = t.other_len != 0 ? t.other_len : t.len;
      }

      every = every && ! sites.empty ();

      for (auto* s : sites)
      {
        uint8_t* stub = nullptr;

        switch (t.kind)
        {
          case rate_reg_keep:  stub = BuildRateRegKeep      (e, chase, s, len);           break;
          case rate_vec_add:   stub = BuildRateVecAdd       (e, s);                       break;
          case rate_vec_copy:  stub = BuildRateVecCopy      (e, s);                       break;
          case rate_ease_call: stub = BuildRateEaseCall     (e, chase, s);                break;
          case rate_before_0:  stub = BuildRateScaleThenAdd (e, s, len, 0);               break;
          case rate_before_1:  stub = BuildRateScaleThenAdd (e, s, len, 1);               break;
          case rate_before_8:  stub = BuildRateScaleThenAdd (e, s, len, 8);               break;
          case rate_after_0:   stub = BuildRateLoadScale    (e, s, len, 0);               break;
          case rate_after_2:   stub = BuildRateLoadScale    (e, s, len, 2);               break;
          case rate_past_zero: stub = BuildRatePastZero     (e, s, len);                  break;
          case rate_reload:    stub = BuildRateReloadCarry  (e, s);                       break;
          case rate_reload_eax: stub = BuildRateReloadCarry (e, s, 0.25f);                break;
          case rate_reload_eax2: stub = BuildRateReloadCarry (e, s, 0.1f, 0.05f);         break;
          case rate_reload_eax3: stub = BuildRateReloadCarry (e, s, 0.2f);                break;
          case rate_share_step:
            if (uint8_t* amount = BuildRateOperand (e, chase, s + 4, len - 4, rate_step))
              stub = BuildRateOperand (e, chase, s, 4, rate_share, amount);
            break;
          case rate_step_double: stub = BuildRateStepDouble (e, s);                      break;
          default:             stub = BuildRateOperand      (e, chase, s, len, t.kind);   break;
        }

        if (stub != nullptr)
          jumps.push_back ({ s, EmitRateProbe (e, mem, *t.group, t.kind, s, stub), len });

        else
        {
          SK_LOGi0 (L"%hs: unexpected instruction (%hs)", t.group->name, t.pattern);
          every = false;
        }
      }

      if (i + 1 == std::size (list) || list [i + 1].group != t.group)
      {
        finish (*t.group, t.group == &rate_looks ? ! jumps.empty () : every);
        every = true;
      }
    }
  }

  // Timers outside the enemies' own code that still counted frames (2026-12-22).  A search for every
  //   place that adds a fixed amount to a value once per frame, or counts it by 1, and then tests it,
  //     was sorted by running the game's own code for 60 and 120 frames in the frame-rate emulator, and
  //       by reading it.  These were left: they ran twice as fast at 120 FPS.
  //
  //   * Player: gauges, turn and cursor blends, falls that slow down by a share, the wait before a
  //       weapon skill's blast, the hit stop, the push of a flight unit that has been hit.  Also what
  //         she does by how far she moved in one frame: how her body follows a stair, whether she goes
  //           on to run, which way she leans (these did not happen at a high frame rate).
  //   * Weapons, bullets, Pod: fades, the length of a beam that grows, a Pod program's spin and waits.
  //   * World: the Tower's barriers and transporter, floors that fall, item boxes, dropped items and
  //       bodies that go away, fish, near fades, NPCs' heads, the lights' blends (which count while the
  //         world stands still, too).
  //   * Scripts: waits of phase actions, of a door, of an elevator, and of the loader.
  //   * Camera, hacking and fades, menus and HUD: they count in real time, also in slow motion and in
  //       menus (rate_real, ui_tick), as each frame counts there in the original.
  //
  //   Left as they are: waits of 1 to 5 frames, which mostly let another part of the game go first, and
  //     the 120 frames before the start-up screens (exe+82EBFB).
  //
  //   Not timers, though they look like one (2.0.19 counted them on 60 FPS frames, too, and so missed
  //     some): what counts events.  The loot list's lines on the screen (exe+97B536, one fewer as a line
  //       goes; it stuck at 6, "full", so no more loot was shown until the list was hidden once), and how
  //         often an animation repeats (animals exe+421DE8, the player exe+506A2F).
  //
  //   Each entry works on its own: one that is not found is skipped.  'other' is a second pattern or a
  //     second number of matches, for NieRAutomataCompat.exe or the Store build.
  {
    static const struct
    {
      rate_group_s* group;
      rate_kind_e   kind;
      size_t        len;
      const char*   pattern;
      int           offset = 0;
      size_t        gated  = 0;                  // BuildRateTick
      size_t        rip    = 0;
      ptrdiff_t     jump   = 0;
      size_t        count  = 1;
      const char*   other  = nullptr;
      size_t        other_count = 1;
    } list [] = {
      { &rate_plmoves,        rate_tick,       8, "FF C8 89 87 80 04 01 00 C7 05 ?? ?? ?? ?? 00 00 00 40" }, // exe+42A71E Pl0000 +10480 60
      { &rate_plmoves,        rate_tick,       8, "FF C8 89 87 88 08 01 00 F3 0F 10 87 5C 08 01 00" }, // exe+42CFFD weapon skill blast wait +10888
      { &rate_plmoves,        rate_step,       5, "F3 41 0F 5C C0 F3 0F 11 87 30 08 01 00" }, // exe+42EA32 cursor blend +10830 -0.1
      { &rate_plmoves,        rate_step,       5, "F3 41 0F 58 C0 F3 0F 11 87 30 08 01 00" }, // exe+42EACD cursor blend +10830 +0.1
      { &rate_plmoves,        rate_keep,       8, "F3 0F 59 05 ?? ?? ?? ?? 89 B7 40 07 01 00" }, // exe+4A0968 +1073C x 0.9
      { &rate_plmoves,        rate_keep,       8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 11 8B 94 14 00 00" }, // exe+4A1287 fall speed +1494 x 0.9
      { &rate_plmoves,        rate_share,      8, "F3 0F 59 3D ?? ?? ?? ?? F3 0F 58 F8 F3 0F 11 BB 94 14 00 00" }, // exe+4A12BB fall speed +1494, 0.1 to 0
      { &rate_plmoves,        rate_step,       5, "F3 41 0F 5C C4 F3 0F 11 8F 98 14 00 00" }, // exe+4A6C7D state 10h fall speed -0.1
      { &rate_plmoves,        rate_step,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 47 54 39 B7 68 0A 00 00" }, // exe+4B2820 state C0h height +0.4
      { &rate_plmoves,        rate_step,       5, "89 87 9C 1A 00 00 EB ?? F3 0F 10 8F 74 1A 00 00 83 F8 01 75 ?? F3 0F 10 44 24 70 F3 41 0F 5C C9", 27 }, // exe+4C4D9A turn blend +1A74 -0.1
      { &rate_plmoves,        rate_step,       5, "F3 41 0F 58 C9 41 0F 2F C8 F3 0F 11 8F 74 1A 00 00", 0, 0, 0, 0, 2 }, // exe+4C4DC4 and exe+4C4EDC, turn blend +1A74 +0.1
      { &rate_plmoves,        rate_step,       5, "44 89 BF 9C 1A 00 00 EB ?? F3 0F 10 8F 74 1A 00 00 83 F8 01 75 ?? F3 0F 10 44 24 70 F3 41 0F 5C C9", 28 }, // exe+4C4EB2 turn blend +1A74 -0.1
      { &rate_plmoves,        rate_step,       8, "F3 0F 58 35 ?? ?? ?? ?? 0F 57 C0" }, // exe+4CCC7E state B1h 9S self-hack gauge +0.005
      { &rate_plmoves,        rate_share,      8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8 F3 0F 11 8F 74 1A 00 00" }, // exe+4CE69C +1A74, 0.1 to 1
      { &rate_plmoves,        rate_step,       8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 CA F3 0F 58 81 68 6A 01 00" }, // exe+4DE9AF flight unit push +16A68 +0.75 x +16C18
      { &rate_plmoves,        rate_step,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 58 8B 18 6C 01 00" }, // exe+4DECC4 flight unit push +16A68 +0.75
      { &rate_plmoves,        rate_kept_time,  8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 ?? 48 8D 4D ?? 41 C7 86 24 0E 00 00 00 00 20 41" }, // exe+4B83A3 player state 7Ch (the Kaiju's last scene, 94_60): what +107F8 names moves on by 10 per 60 FPS frame
      { &rate_plmoves,        rate_stairs,    39, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 10 3D ?? ?? ?? ?? 0F 28 F7 F3 0F 5F 05 ?? ?? ?? ?? F3 0F 5D 05 ?? ?? ?? ?? F3 0F 5C F0 0F 84" }, // exe+471F99 height on stairs +10884
      { &rate_plmoves,        rate_moved_sq,   7, "F3 0F 58 C8 0F 2F 0D ?? ?? ?? ?? 0F 86 ?? ?? ?? ?? 4C 8D 87 80 06 01 00", 4 }, // exe+472024 height on stairs, over 1 cm a frame
      { &rate_plmoves,        rate_moved_sq,   7, "0F 2F 05 ?? ?? ?? ?? 76 ?? 48 8B 03 45 33 C9 44 89 74 24 20 41 8D 51 3A" }, // exe+4DC524 goes on to run, over 5 cm a frame
      { &rate_plmoves,        rate_moved_sq,   7, "0F 2F 05 ?? ?? ?? ?? 76 0F 48 8D 54 24 60 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 4C 8D 87 80 14 00 00", 0, 0, 0, 0, 2,
          "0F 2F 05 ?? ?? ?? ?? 76 0F 48 8D 54 24 60 48 8D 4C 24 ?? E8 ?? ?? ?? ?? 4C 8D 87 80 14 00 00", 1 }, // exe+4BB681 and exe+4C1FDF which way she leans, over 5 cm a frame (one in NieRAutomataCompat.exe)
      { &rate_plmoves,        rate_step,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 BC 74 01 00", 0, 0, 0, 0, 1,
          "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 86 BC 74 01 00" }, // exe+513B56 state 46h spin 5 degrees
      { &rate_plmoves,        rate_step,       8, "F3 0F 5C 0D ?? ?? ?? ?? F3 0F 5F CE" }, // exe+51F09A fade +164C0 -0.02
      { &rate_plmoves,        rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C7 F3 0F 11 83 58 69 01 00" }, // exe+524569 Pl0000 +16958 8
      { &rate_plmoves,        rate_tick,       7, "83 87 10 6F 01 00 FF", 0, 0, 0, 7 }, // exe+42B9B1 +16F10 10
      { &rate_plmoves,        rate_tick,       8, "FF C8 89 87 A0 75 01 00" }, // exe+42D161 +175A0 10
      { &rate_plmoves,        rate_tick,       6, "FF 8F FC 28 01 00 44 39 B7 FC 28 01 00" }, // exe+4AFA84 a player state, +128FC 20 (hacking lost)
      { &rate_plmoves,        rate_tick,       6, "FF 8F FC 28 01 00 44 39 A7 FC 28 01 00 0F 8F ?? ?? ?? ?? F3 0F 10 0D" }, // exe+4BC0BD the same
      { &rate_plmoves,        rate_tick,       6, "FF 8F FC 28 01 00 44 39 A7 FC 28 01 00 0F 8F ?? ?? ?? ?? 48 8D 54 24 70" }, // exe+4BC14E the same
      { &rate_plmoves,        rate_tick,       6, "FF 8B 94 1A 00 00" }, // exe+4B3E7D a player state, +1A94 10
      { &rate_plmoves,        rate_tick,       6, "FF 8B 68 06 01 00" }, // exe+52C622 a downed companion loses 1 HP per frame while the player is away
      { &rate_plmoves,        rate_tick,       7, "83 83 BC 00 00 00 04" }, // exe+7CF325 hold the button, +BC 4 per frame up to 100
      { &rate_plmoves,        rate_tick,       7, "83 83 B8 00 00 00 04" }, // exe+7D0332 hold the button, +B8 4 per frame up to 100
      { &rate_plmoves,        rate_tick,       6, "FF 81 D0 0B 00 00 81 B9 70 06 00 00 C4 00 00 00" }, // exe+42FF77 frames in the air, held to the ground for the first 10 (exe+51D871)
      { &rate_plmoves,        rate_tick,       6, "FF 81 D0 0B 00 00 E8 ?? ?? ?? ?? 48 8D 8B C0 10 00 00" }, // exe+426DA1 the same for animals (exe+421ACF)
      { &rate_weapontimers,   rate_tick,       8, "FF C8 89 83 1C 18 00 00 85 C0" }, // exe+59639C Pod +181C 30
      { &rate_weapontimers,   rate_tick,       7, "41 FF 8E A0 3D 00 00 48 8B BC 24" }, // exe+6FB539 the Pod's black box sonar, frames to the next beep +3DA0
      { &rate_weapontimers,   rate_step,       8, "F3 0F 5C 0D ?? ?? ?? ?? 48 8B CF" }, // exe+5F56F1 bullet +12D4
      { &rate_weapontimers,   rate_step,       7, "F3 0F 5C C6 0F 2F C7 F3 0F 11 83 6C 43 00 00" }, // exe+5F774C weapon +436C
      { &rate_weapontimers,   rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 86 54 43 00 00" }, // exe+6741FC weapon +4354 -0.01
      { &rate_weapontimers,   rate_step,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 10 8F E4 0D 00 00 0F 2F C1 F3 0F 11 87 E8 0D 00 00 76 ?? F3 0F 11 8F E8 0D 00 00 BA 01 00 00 00 89 97 30 0E 00 00" }, // exe+675838 beam length +DE8 +2
      { &rate_weapontimers,   rate_step,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 10 8F E4 0D 00 00 0F 2F C1 F3 0F 11 87 E8 0D 00 00 76 ?? F3 0F 11 8F E8 0D 00 00 BA 01 00 00 00 F3 0F 10 8F 24 0E 00 00" }, // exe+675915 beam length +DE8 +2
      { &rate_weapontimers,   rate_step,       8, "F3 0F 5C 0D ?? ?? ?? ?? 0F 2F C8 F3 0F 11 8F 70 3F 00 00" }, // exe+675F47 weapon +3F70
      { &rate_weapontimers,   rate_load_step, 12, "F3 0F 10 35 ?? ?? ?? ?? F3 0F 58 C6 0F 2F 05" }, // exe+68F9CC Pod +14C +1
      { &rate_weapontimers,   rate_step,       5, "F3 41 0F 58 C0 0F 2F 05 ?? ?? ?? ?? F3 0F 11 87 F4 1C 00 00" }, // exe+6D1549 Pod +1CF4 +1
      { &rate_weapontimers,   rate_step,       8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 87 04 3A 00 00 F3 0F 11 87 04 3A 00 00 E8 ?? ?? ?? ?? 0F 28 DE" }, // exe+6F8F45 Pod spin +3A04
      { &rate_weapontimers,   rate_tick,       6, "FF 8F 74 06 00 00" }, // exe+676C9E Pod program Spear, +674 360 at most
      { &rate_worldtimers,    rate_tick,      10, "FF C0 33 C9 89 83 78 2D 00 00 E8 ?? ?? ?? ??", 0, 2 }, // exe+4182AB Baa020 +2D78, 60 and 80 frames
      { &rate_worldtimers,    rate_tick,       6, "FF 8B 74 06 00 00 83 BB 74 06 00 00 00" }, // exe+4241CC BehaviorStgBgItem +674 30, until it goes
      { &rate_worldtimers,    rate_tick,       6, "FF 8B 74 06 00 00 39 BB 74 06 00 00" }, // exe+68C5C9 Et2020 +674 30, until it goes
      { &rate_worldtimers,    rate_step,       8, "F3 0F 5C 0D ?? ?? ?? ?? F3 0F 11 8F E0 0B 00 00" }, // exe+41BD5D item box fade +BE0
      { &rate_worldtimers,    rate_step,       8, "F3 0F 10 35 ?? ?? ?? ?? 44 0F 28 C0 FF 90 E8 00 00 00 85 C0 74 ?? 44 0F 2F C7" }, // exe+424688 near fade player 0.1
      { &rate_worldtimers,    rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 81 84 09 00 00" }, // exe+4275B1 Ba3010 +984 20 s
      { &rate_worldtimers,    rate_step,      12, "F3 0F 5C CA F3 0F 11 89 CC 11 00 00" }, // exe+43D8CA Ba0104 +11CC
      { &rate_worldtimers,    rate_step,      12, "F3 0F 5C CA F3 0F 11 8F CC 11 00 00" }, // exe+43D9A5 Ba0104 +11CC
      { &rate_worldtimers,    rate_tick_lea,   5, "8D 4B 01 8B C1 0F 57 C0 F3 48 0F 2A C0" }, // exe+43DAA7 Ba0104 shake +11DC 10
      { &rate_worldtimers,    rate_tick,       6, "FF 87 F0 09 00 00 81 BF F0 09 00 00 F0 00 00 00" }, // exe+454604 floor +9F0 240
      { &rate_worldtimers,    rate_tick,       6, "FF 81 F0 09 00 00 81 B9 F0 09 00 00 F0 00 00 00" }, // exe+4547AC floor +9F0 240
      { &rate_worldtimers,    rate_tick,       6, "FF 83 F0 09 00 00 8B 83 F0 09 00 00" }, // exe+473A3E fade +9F0 60
      { &rate_worldtimers,    rate_step_double, 8, "F2 0F 5C 05 ?? ?? ?? ?? 66 0F 5A C8 41 0F 2F C9 F3 0F 11 8F 5C 0C 00 00" }, // exe+4677D4 the ridden boar's slide +C5C -1/1200
      { &rate_worldtimers,    rate_step,      12, "F3 0F 58 D7 F3 0F 11 93 5C 0C 00 00" }, // exe+5026F7 Baa000 +C5C +0.01
      { &rate_worldtimers,    rate_tick,       8, "FF C2 89 93 80 0B 00 00 83 FA 64" }, // exe+51E06D +B80 up to 100
      { &rate_worldtimers,    rate_tick,       6, "FF 83 E0 0A 00 00 83 BB E0 0A 00 00 41 7C ?? 8D 42 01" }, // exe+58ADE6 Tower barrier +AE0 65
      { &rate_worldtimers,    rate_tick,       6, "FF 83 E0 0A 00 00 83 BB E0 0A 00 00 41 7C ?? C7 83 D8 0A 00 00 00 00 00 00" }, // exe+58AE23 Tower barrier +AE0 65
      { &rate_worldtimers,    rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 87 58 08 00 00 73" }, // exe+5EB158 item feed +858 420
      { &rate_worldtimers,    rate_step,       8, "F3 0F 5C 0D ?? ?? ?? ?? 0F 2F C8 F3 0F 11 8B 58 08 00 00 73 ?? 48 8B CB" }, // exe+5EB6E8 corpse +858 100
      { &rate_worldtimers,    rate_step,       8, "F3 0F 5C 0D ?? ?? ?? ?? 0F 2F C8 F3 0F 11 8B 58 08 00 00 73 ?? 48 8B 03" }, // exe+5EBEE9 drop +858 10
      { &rate_worldtimers,    rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 58 08 00 00 73 ?? 48 8B 03" }, // exe+5EBFB9 drop item +858 10
      { &rate_worldtimers,    rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 87 58 08 00 00 77" }, // exe+5EC0B8 hacking item +858 30
      { &rate_worldtimers,    rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 58 08 00 00 73 ?? F6 83 98 05 00 00 01" }, // exe+5EC1BF item +858
      { &rate_worldtimers,    rate_step,       8, "F3 0F 5C 0D ?? ?? ?? ?? 48 89 BC 24 48 01 00 00" }, // exe+5EC264 corpse +858
      { &rate_worldtimers,    rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 58 08 00 00 73 ?? 48 8B CB" }, // exe+5EC3EA item feed +858
      { &rate_worldtimers,    rate_step,       8, "F3 0F 10 35 ?? ?? ?? ?? FF 90 E8 00 00 00" }, // exe+5EE60A near fade enemy
      { &rate_worldtimers,    rate_step,       8, "FF ?? F3 0F 58 35 ?? ?? ?? ?? 0F 28 C6", 2 }, // exe+5F6277 fish
      { &rate_worldtimers,    rate_step,       8, "F3 0F 58 05 ?? ?? ?? ?? E9 ?? ?? ?? ?? F3 0F 58 35" }, // exe+5F62BF fish
      { &rate_worldtimers,    rate_step,       8, "E9 ?? ?? ?? ?? F3 0F 58 35", 5 }, // exe+5F62CC fish
      { &rate_worldtimers,    rate_step,       8, "F3 0F 58 05 ?? ?? ?? ?? EB ?? F3 0F 58 35" }, // exe+5F6314 fish
      { &rate_worldtimers,    rate_step,       8, "EB ?? F3 0F 58 35 ?? ?? ?? ?? 0F 28 C6", 2 }, // exe+5F631E fish
      { &rate_worldtimers,    rate_step,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 6C 08 00 00" }, // exe+5F6366 fish
      { &rate_worldtimers,    rate_tick,       6, "FF 83 DC 0A 00 00 83 BB DC 0A 00 00 2D" }, // exe+604833 Tower barrier +ADC 45
      { &rate_worldtimers,    rate_tick,       6, "FF 83 DC 0A 00 00 8B 83 DC 0A 00 00" }, // exe+6049D7 Tower barrier +ADC 120
      { &rate_worldtimers,    rate_tick,       6, "FF 8F 20 0E 00 00 83 BF 20 0E 00 00 00" }, // exe+604CE2 transporter +E20 100
      { &rate_worldtimers,    rate_keep,       8, "F3 0F 59 15 ?? ?? ?? ?? F3 0F 11 97 98 47 02 00" }, // exe+6FF462 NPC +24798 x 0.9
      { &rate_worldtimers,    rate_step,       8, "F3 0F 10 35 ?? ?? ?? ?? 44 0F 28 C0 FF 90 E8 00 00 00 85 C0 74 ?? 44 0F 2F 05" }, // exe+70632D near fade NPC
      { &rate_worldtimers,    rate_step,       5, "F3 41 0F 5C F1 EB ?? 0F 2F CE" }, // exe+70FD80 NPC +74 -0.01
      { &rate_worldtimers,    rate_step,       5, "F3 41 0F 58 F1 F3 0F 11 77 74" }, // exe+70FD8C NPC +74 +0.01
      { &rate_worldtimers,    rate_step,       7, "F3 0F 5C C7 0F 2F C6 F3 0F 11 87 84 15 02 00" }, // exe+71275B NPC +21584
      { &rate_worldtimers,    rate_keep,       8, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 59 0D ?? ?? ?? ?? F3 0F 11 81 80 00 00 00" }, // exe+7131F4 NPC part +80 x 0.9
      { &rate_worldtimers,    rate_keep,       8, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 11 81 80 00 00 00" }, // exe+7131FC NPC part +84 x 0.9
      { &rate_worldtimers,    rate_tick,       8, "F3 0F 10 81 3C 01 00 00 F3 0F 58 41 14", 0, 0, 0, -6 }, // exe+79795E light parameters over n frames
      { &rate_worldtimers,    rate_tick,       7, "48 8D 8B 4C BE 08 00 BA 00 02 00 00", 0, 0, 0, -12 }, // exe+797CF4 212 countdowns
      { &rate_worldtimers,    rate_real,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 10 3D" }, // exe+79801F lighting phase
      { &rate_worldtimers,    rate_real,      12, "F3 0F 58 CF F3 0F 11 8F DC 49 00 00" }, // exe+798430 lighting blend +49DC
      { &rate_worldtimers,    rate_real,       9, "F3 0F 58 CF F3 41 0F 5E C0 F3 0F 11 87 60 01 00 00" }, // exe+798441 lighting blend +49DC
      { &rate_worldtimers,    rate_real,      12, "F3 0F 58 CF F3 0F 11 8F E0 49 00 00" }, // exe+79852B lighting blend +49E0
      { &rate_worldtimers,    rate_real,       9, "F3 0F 58 CF F3 41 0F 5E C0 F3 0F 11 87 64 01 00 00" }, // exe+79853C lighting blend +49E0
      { &rate_worldtimers,    rate_step,       8, "F3 0F 10 1D ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? F3 0F 10 25 ?? ?? ?? ?? 39 8B 38 01 00 00" }, // exe+84A220 lights of world objects +0.025
      { &rate_worldtimers,    rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 83 F8 05 00 00" }, // exe+854A2A texture animation +5F8
      { &rate_worldtimers,    rate_step,       8, "F3 0F 10 35 ?? ?? ?? ?? EB 53 A8 02 74 4C E8", 0, 0, 0, 0, 2 }, // exe+19F8E5 and exe+1D5D29 a model's animation, 1/60 s a frame whatever its timer says (+C0 bit 10h; no model seen with it)
      { &rate_enemymoves,     rate_keep,       8, "F3 0F 59 1D ?? ?? ?? ?? 0F 57 D2 0F 57 C9 F3 0F 11 74 24 20 F3 0F 11 9B C4 75 02 00" }, // exe+544F17 slide +275C4 x 0.96
      { &rate_enemymoves,     rate_step,       8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 C0 48 8D 4D C0 E8 ?? ?? ?? ?? 4C 8D 83 90 00 00 00" }, // exe+544F38 slide +275C4 / 60
      { &rate_enemymoves,     rate_step,       8, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 C0 48 8D 4D C0 E8 ?? ?? ?? ?? 41 B9 05 00 00 00 4C 8D 83 90 00 00 00" }, // exe+5450CB the same state (73h), the charge before it: +275C4 / 60
      { &rate_enemymoves,     rate_tick,       6, "FF 87 CC 2D 00 00" }, // exe+468182 Baa000 (animal) waits +2DD0 = 100-320 frames before what it does next
      { &rate_enemymoves,     rate_tick,       6, "FF 87 7C 2D 00 00 F3 0F 10 35" }, // exe+46D193 Baa010 (animal) waits +2D80 frames before what it does next
      { &rate_enemymoves,     rate_tick,      14, "2B C7 89 81 D0 2D 00 00 0F 84", 0, 0, 10 }, // exe+46F76A Baa020 (animal) shows up after 0-45 frames
      { &rate_enemymoves,     rate_step,       8, "F3 0F 5C 05 ?? ?? ?? ?? EB ?? 83 BF F8 C4 02 00 01" }, // exe+552E4E Em0030 turn -0.5 degree
      { &rate_enemymoves,     rate_step,       5, "F3 41 0F 5C C0 F3 0F 11 87 94 00 00 00" }, // exe+552E69 Em0030 turn
      { &rate_enemymoves,     rate_tick_far,   8, "FF C8 89 87 DC 75 02 00" }, // exe+53AAA7 Em4000 +275DC 120
      { &rate_enemymoves,     rate_tick_far,   8, "FF C8 89 87 E0 75 02 00" }, // exe+53AD14 Em4000 +275E0 60
      { &rate_enemymoves,     rate_tick_far,   8, "FF C8 89 83 DC 75 02 00 E9" }, // exe+5A7BA2 +275DC, 30 and 120
      { &rate_enemymoves,     rate_step,       8, "F3 0F 10 83 6C 1A 00 00 F3 0F 58 05", 8 }, // exe+5BFB25 Em4000Core +1A6C
      { &rate_enemymoves,     rate_tick_far,   8, "FF C8 89 87 28 C3 02 00 F7 87 98 05 00 00 00 02 00 00" }, // exe+689524 +2C328 10
      { &rate_enemymoves,     rate_tick_far,   8, "FF C8 89 87 64 7E 02 00 EB" }, // exe+68AD6F +27E64 90
      { &rate_enemymoves,     rate_tick_far,   8, "FF C8 89 87 5C 7E 02 00 81 BF B8 05 00 00 00 10 02 00" }, // exe+68ADBC +27E5C 30
      { &rate_enemymoves,     rate_step,      12, "F3 0F 58 C6 F3 0F 11 83 BC 75 02 00 E8 ?? ?? ?? ?? F3 0F 10 93 C0 75 02 00" }, // exe+6A1D84 Em2000 +275BC
      { &rate_enemymoves,     rate_step,      12, "F3 0F 58 D6 F3 0F 11 83 BC 75 02 00" }, // exe+6A1D9D Em2000 +275C0
      { &rate_scriptwaits,    rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 43 58" }, // exe+2F5AE6 +58
      { &rate_scriptwaits,    rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 83 BC 00 00 00 73 ?? 89 BB BC 00 00 00" }, // exe+2F74AE +BC
      { &rate_scriptwaits,    rate_tick,       6, "FF 81 E0 00 00 00 83 B9 E0 00 00 00 1E" }, // exe+348840 BunkerAction +E0 30
      { &rate_scriptwaits,    rate_tick,       8, "FF C0 89 83 E0 00 00 00 83 F8 1E" }, // exe+348965 bunker action +E0
      { &rate_scriptwaits,    rate_tick,       7, "FF 49 28 83 79 28 00 0F 8F ?? ?? ?? ?? F6 41 2C 01", 0, 3 }, // exe+35AA15 talks, 15 from the end of a line to the next +28
      { &rate_scriptwaits,    rate_tick,       7, "FF 49 28 83 79 28 00 7F ?? BA 83 74 FE 31", 0, 3 }, // exe+35ABA9 and after one that was broken off +28
      { &rate_scriptwaits,    rate_real,       5, "F3 41 0F 5C C1 F3 0F 11 86 30 33 00 00" }, // exe+399E47 +3330 -0.1
      { &rate_scriptwaits,    rate_real,       5, "F3 41 0F 58 C1 F3 0F 11 86 30 33 00 00" }, // exe+399E8A +3330 +0.1
      { &rate_scriptwaits,    rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 83 BC 00 00 00 73 ?? 0F 57 C0" }, // exe+3A23F5 MessageWalkAction +BC
      { &rate_scriptwaits,    rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 BC 00 00 00" }, // exe+3A2468 MessageWalkAction +BC
      { &rate_scriptwaits,    rate_real,      12, "F3 0F 5C C1 F3 0F 11 87 A0 01 00 00" }, // exe+3A47C9 PhaseEventAction +1A0
      { &rate_scriptwaits,    rate_real,      12, "F3 0F 5C C1 F3 0F 11 87 B4 01 00 00" }, // exe+3A47EE PhaseEventAction +1B4
      { &rate_scriptwaits,    rate_tick,       5, "FF C8 89 43 50 85 C0", 0, 0, 0, 0, 2,
          "FF C8 89 43 50 85 C0", 3 }, // exe+3A6F52 and exe+3B0810, +50 (three in the Store build)
      { &rate_scriptwaits,    rate_tick,       8, "FF C0 89 05 ?? ?? ?? ?? 3D 08 07 00 00", 0, 0, 4 }, // exe+7A973F load wait 1800
      { &rate_scriptwaits,    rate_tick,       8, "FF C0 89 05 ?? ?? ?? ?? 83 F8 1E", 0, 0, 4 }, // exe+7A97CD load wait 30 in a row
      { &rate_scriptwaits,    rate_tick_ms,    7, "F3 0F 2C C0 8B 5F 30 2B D8" }, // exe+348CA4 EnemyGenerator, ms until the next wave
      { &rate_scriptwaits,    rate_tick,       6, "FF 87 8C 03 00 00 83 BF 8C 03 00 00 1E" }, // exe+82922F elevator +38C 30
      { &rate_scriptwaits,    rate_tick,       6, "FF 4B 3C 39 73 3C 0F 8F ?? ?? ?? ?? 48 8B 4B 28", 0, 3 }, // exe+831CCB +3C 10
      { &rate_scriptwaits,    rate_tick,       5, "FF C8 89 43 3C EB ?? 33 F6" }, // exe+831D46 +3C 5 or 10
      { &rate_scriptwaits,    rate_tick,       8, "FF C0 89 05 ?? ?? ?? ?? 8B 0D", 0, 0, 4 }, // exe+86A213 cutscene sound F64C9C
      { &rate_scriptwaits,    rate_tick,       6, "8B 0D ?? ?? ?? ?? 85 C9 7E ?? 8B 05 ?? ?? ?? ?? FF C9", 0, 0, 2, 8 }, // exe+86A21B cutscene sound 13F88C4
      { &rate_scriptwaits,    rate_real,       8, "F3 0F 58 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 05" }, // exe+86A6AF sound fade 13F8714
      { &rate_camtimers,      rate_unscaled,   8, "F3 0F 59 87 9C 03 00 00 F3 0F 10 0D ?? ?? ?? ?? 0F 2F 8F 08 83 00 00" }, // exe+72CE5C camera mode 18h, the follow rate +39C (0.1 at 60 FPS, was stuck at 0.01 at 120) that goes to +210, see Camera chase mix
      { &rate_camtimers,      rate_turn_sound, 8, "F3 0F 10 05 ?? ?? ?? ?? 0F 2F C6 73 0E F3 0F 58 C6 F3 0F 59 05 ?? ?? ?? ?? EB 14 F3 0F 59 05" }, // exe+869C18 sounds: how fast the camera turns, degrees a frame
      { &rate_camtimers,      rate_per_move,   8, "F3 0F 10 97 A4 83 00 00" }, // exe+742118 a script's camera leads ahead of her by how far she moved in this frame, x +83A4 (the same at exe+743973, +8A9C, is never switched on)
      { &rate_camtimers,      rate_moved,      5, "E8 ?? ?? ?? ?? 41 0F 2F C1 76 08 F3 0F 10 B7 A8 83 00 00" }, // exe+74214A and how fast it does, if she moved over 1 cm
      { &rate_camtimers,      rate_moved,      5, "E8 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? 0F 86 ?? ?? ?? ?? 48 8B 83 E8 00 00 00" }, // exe+83C222 the Bunker's ring turns under the player, if they moved over 1 cm (stood still under a walk)
      { &rate_camtimers,      rate_share,      5, "F3 41 0F 59 F3 F3 41 0F 5D F4 F3 41 0F 5F F5" }, // exe+83C49E by this share of the angle, mulss 0.05 (in a register)
      { &rate_camtimers,      rate_step,       9, "F3 44 0F 10 25 ?? ?? ?? ?? 44 0F 29 AC 24 ?? ?? ?? ?? F3 44 0F 10 2D ?? ?? ?? ?? 44 0F 29 B4 24 ?? ?? ?? ?? F3 44 0F 10 35 ?? ?? ?? ?? 0F 29 B4 24 ?? ?? ?? ?? 48 8B D3 48 8D 4C 24", 0, 0, 0, 0, 1,
          "F3 44 0F 10 25 ?? ?? ?? ?? 44 0F 29 AC 24 ?? ?? ?? ?? F3 44 0F 10 2D ?? ?? ?? ?? 44 0F 29 B4 24 ?? ?? ?? ?? F3 44 0F 10 35 ?? ?? ?? ?? 0F 29 B4 24 ?? ?? ?? ?? 0F 1F 40 00 66 66 0F 1F 84 00 00 00 00 00 48 8B D3 48 8D 8D" }, // exe+83C37B but at most 2 degrees, movss 0.0349066
      { &rate_camtimers,      rate_step,       9, "F3 44 0F 10 2D ?? ?? ?? ?? 44 0F 29 B4 24 ?? ?? ?? ?? F3 44 0F 10 35 ?? ?? ?? ?? 0F 29 B4 24 ?? ?? ?? ?? 48 8B D3 48 8D 4C 24", 0, 0, 0, 0, 1,
          "F3 44 0F 10 2D ?? ?? ?? ?? 44 0F 29 B4 24 ?? ?? ?? ?? F3 44 0F 10 35 ?? ?? ?? ?? 0F 29 B4 24 ?? ?? ?? ?? 0F 1F 40 00 66 66 0F 1F 84 00 00 00 00 00 48 8B D3 48 8D 8D" }, // exe+83C38D and at least 0.01 degrees, movss 0.0002
      { &rate_camtimers,      rate_share,      9, "F3 44 0F 59 0D ?? ?? ?? ?? F3 45 0F 5D CB" }, // exe+838F31 and at a room's door, mulss 0.1
      { &rate_camtimers,      rate_moved,      5, "E8 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? 76 6A 4C 8D 43 50" }, // exe+3A2E4F PathCameraAction pulls the player to the middle of a side-view corridor, if they moved over 1 cm
      { &rate_camtimers,      rate_share,      8, "0F 2F 05 ?? ?? ?? ?? 76 6A 4C 8D 43 50 48 8D 54 24 30 48 8D 4D ?? E8 ?? ?? ?? ?? F3 0F 10 15", 27 }, // exe+3A2E6F by this share of the way, movss 0.02
      { &rate_camtimers,      rate_moved,      5, "E8 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? 73 ?? 48 8D 4C 24 ?? E8" }, // exe+7320E2 mode 3 goes along with what it looks at, if that moved over 1 cm
      { &rate_camtimers,      rate_real,       8, "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 05 ?? ?? ?? ?? 77" }, // exe+725324 G1028FD0
      { &rate_camtimers,      rate_real,       5, "F3 41 0F 5C C2 41 0F 2F C0" }, // exe+726079 +8404
      { &rate_camtimers,      rate_tick,       8, "FF C8 89 86 C8 85 00 00 E9" }, // exe+728607 +85C8 60
      { &rate_camtimers,      rate_grow,       8, "F3 0F 59 05 ?? ?? ?? ?? 0F 2F C7 F3 0F 11 87 9C 03 00 00" }, // exe+72EEAF +39C x 1.2
      { &rate_camtimers,      rate_real,       7, "F3 0F 58 C7 0F 2F C6 F3 0F 11 86 9C 03 00 00" }, // exe+731918 +39C
      { &rate_camtimers,      rate_real,       7, "F3 0F 58 C7 0F 2F C6 F3 0F 11 86 A0 03 00 00" }, // exe+731A97 +3A0
      { &rate_camtimers,      rate_real,       5, "F3 41 0F 58 C2 41 0F 2F C3" }, // exe+731D77 +39C
      { &rate_camtimers,      rate_real,       5, "F3 41 0F 58 C2 41 0F 2F C0" }, // exe+731F74 +3A0
      { &rate_camtimers,      rate_real,      14, "F3 0F 5C C6 C7 83 00 04 00 00 01 00 00 00" }, // exe+736C9D +3A8
      { &rate_camtimers,      rate_tick,       8, "FF C8 89 83 40 05 00 00" }, // exe+739F06 +540, up to 30 frames until it follows again
      { &rate_camtimers,      rate_tick,       8, "FF C8 89 87 08 8C 00 00 EB" }, // exe+73A3A4 +8C08
      { &rate_camtimers,      rate_real,       7, "F3 0F 5C C2 0F 2F C1 F3 0F 11 87 20 84 00 00" }, // exe+73A3C9 +8420
      { &rate_camtimers,      rate_real,       8, "F3 0F 5C C1 41 0F 2F C0 F3 0F 11 87 B4 07 00 00" }, // exe+74242C +7B4
      { &rate_camtimers,      rate_real,       8, "F3 0F 5C C1 41 0F 2F C0 F3 0F 11 87 C8 07 00 00" }, // exe+742473 +7C8
      { &rate_camtimers,      rate_real,       8, "F3 0F 5C C1 41 0F 2F C0 F3 0F 11 87 D0 07 00 00" }, // exe+74249D +7D0
      { &rate_systimers,      rate_tick,       8, "FF C8 89 87 1C 02 00 00 F3 0F 10 87 3C 02 00 00" }, // exe+73E0B1 scripted camera, frames its position share holds +21C
      { &rate_systimers,      rate_tick,       8, "FF C8 89 87 14 02 00 00 F3 0F 10 8F 34 02 00 00" }, // exe+73E1AA scripted camera, frames its aim share holds +214
      { &rate_systimers,      rate_real,       8, "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 05 ?? ?? ?? ?? 77" }, // exe+139F27 colour change wait 10
      { &rate_systimers,      rate_real,       8, "F3 0F 58 0D ?? ?? ?? ?? 0F 2F CE F3 0F 11 0D" }, // exe+139F5B colour blend 30
      { &rate_systimers,      rate_step,       8, "F3 0F 58 87 B0 0D 00 00 0F 2F C6 F3 0F 11 81 88 00 00 00" }, // exe+68D2A2 HackingBomb spin, += +DB0 (up to 18 degrees, faster and faster)
      { &rate_systimers,      rate_step,       8, "F3 0F 5C 87 B0 0D 00 00 0F 2F 05 ?? ?? ?? ?? F3 0F 11 81 80 00 00 00" }, // exe+68D2F0 HackingBomb, its other part
      // One area's look (fog, light, shafts, colours) into the next one's: at the start the game divides
      //   every difference by the number of frames (exe+789420), and then adds that much on each frame, as
      //     long as the count (+8E480) lasts (exe+78AC43 to 78B149).  Count and amounts belong together: with
      //       only the count slowed down, all of it went past its target, 2 times as far at 120 FPS and 4
      //         times at 240, and the steps of the sun's shafts came to nothing or less on the way.
      { &rate_systimers,      rate_tick,       7, "0F 2F B9 80 E4 08 00 0F 83 ?? ?? ?? ?? 45 33 E4", 0, 0, 0, 7 }, // exe+78AC43 +8E480
      { &rate_systimers,      rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 83 E8 01 00 00" }, // exe+7B5428 +1E8
      { &rate_systimers,      rate_real,       7, "F3 0F 5C C7 0F 2F C1 F3 0F 11 81 E4 01 00 00" }, // exe+7B561C +1E4
      { &rate_systimers,      rate_real,       7, "F3 0F 5C C7 0F 2F C1 F3 0F 11 81 E0 01 00 00" }, // exe+7B564A +1E0 60
      { &rate_systimers,      rate_tick,       7, "FF C8 48 8B 5C 24 58 89 05 ?? ?? ?? ?? 85 C0 7F", 0, 2 }, // exe+13A0FA sound: every which distant sound plays, starts anew after 300 frames without one
      { &rate_systimers,      rate_tick,       7, "FF C9 85 C9 0F 4E C6 89 05", 0, 2 }, // exe+13A12C a sound group holds what its last sound set for 10 frames, six groups
      { &rate_systimers,      rate_tick,       8, "FF C9 8B 05 ?? ?? ?? ?? 85 C9 0F 4E C6", 0, 2, 4, 0, 4 }, // exe+13A14A 13A16E 13A192 13A1B6 the same
      { &rate_systimers,      rate_tick,       8, "FF C9 89 05 ?? ?? ?? ?? 8B 05 ?? ?? ?? ?? 85 C9 0F 4E C6", 0, 2, 4 }, // exe+13A1D4 the same
      { &rate_systimers,      rate_tick,       8, "FF C0 89 05 ?? ?? ?? ?? 83 F8 0F 75", 0, 0, 4 }, // exe+83981A pause menu asked for while it cannot open, 15 frames
      { &rate_systimers,      rate_tick,       6, "FF 05 ?? ?? ?? ?? 48 8B 8C 24 ?? 05 00 00 48 33 CC E8 ?? ?? ?? ?? 48 81 C4 ?? 05 00 00", 0, 0, 2, 0, 5 }, // exe+9C8450 9C900C 9C9303 9C9661 9C9B3E saving, loading: the symbol stays up for 60 frames at least
      { &rate_systimers,      rate_tick,       6, "C7 05 ?? ?? ?? ?? 01 00 00 00 89 1D ?? ?? ?? ?? FF 05 ?? ?? ?? ?? E9 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? 85 C9", 16, 0, 2 }, // exe+9C77E7 the same for the settings
      { &rate_systimers,      rate_tick,       6, "89 1D ?? ?? ?? ?? 89 1D ?? ?? ?? ?? FF 05 ?? ?? ?? ?? E9", 12, 0, 2 }, // exe+9C7AF6 the same
      { &rate_systimers,      rate_real,       7, "F3 0F 5C C6 0F 2F C7 F3 41 0F 11 87 E0 00 00 00" }, // exe+826B4B +E0
      { &rate_systimers,      rate_real,       7, "F3 0F 5C C6 0F 2F C7 F3 41 0F 11 87 D4 00 00 00" }, // exe+826BB6 +D4
      { &rate_systimers,      rate_real,       7, "F3 0F 5C C6 0F 2F C7 F3 41 0F 11 87 CC 00 00 00" }, // exe+826BE6 +CC
      { &rate_systimers,      rate_real,       7, "F3 0F 5C C6 0F 2F C7 F3 41 0F 11 87 C4 00 00 00" }, // exe+826CF8 +C4
      { &rate_systimers,      rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 87 F4 01 00 00" }, // exe+8288D2 +1F4
      { &rate_systimers,      rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 43 18" }, // exe+828FD6 +18
      { &rate_systimers,      rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 43 4C 73 ?? 0F 57 C0 89 7B 4C 0F 2F C1 76 ?? F3 0F 11 15" }, // exe+82BD26 +4C
      { &rate_systimers,      rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 43 4C 73 ?? 0F 57 C0 89 7B 4C 0F 2F C1 76 ?? F3 0F 10 53 48" }, // exe+82BDBD +4C
      { &rate_systimers,      rate_tick,       8, "FF C8 89 83 34 01 00 00 8B 83 B0 01 00 00" }, // exe+82C6EF +134 30
      { &rate_systimers,      rate_tick,       8, "FF C8 89 83 B0 01 00 00 8B 83 CC 14 00 00" }, // exe+82C701 +1B0
      { &rate_systimers,      rate_real,       8, "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 05 ?? ?? ?? ?? 73" }, // exe+82D7F9 G13EC814
      { &rate_systimers,      rate_real,       7, "F3 0F 5C C7 0F 2F C6 F3 0F 11 03" }, // exe+830AE1 +3C
      { &rate_systimers,      rate_real,       8, "F3 0F 10 0D ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? 74" }, // exe+831166 fades +4..+40 0.05
      { &rate_systimers,      rate_real,       8, "F3 0F 10 87 5C 01 00 00 F3 0F 58 05", 8 }, // exe+83C639 hacking +15C
      { &rate_systimers,      rate_real,       8, "F3 0F 58 0D ?? ?? ?? ?? 0F 2F CA" }, // exe+83E4A1 pause music 13EC854
      { &rate_systimers,      rate_tick,       5, "FF C8 89 41 34 E9 ?? ?? ?? ?? 8B 41 38" }, // exe+8405A3 +34 60
      { &rate_systimers,      rate_real,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 05 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? 00 00 00 00" }, // exe+8415DC hacking start 11EA264
      { &rate_systimers,      rate_tick,       8, "FF C0 89 81 48 02 00 00 E9" }, // exe+8492D1 +248
      { &rate_systimers,      rate_tick,       8, "FF C8 89 81 48 02 00 00 E9" }, // exe+8492E2 +248
      { &rate_systimers,      rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 83 A8 02 00 00" }, // exe+862FB1 credits +2A8
      { &rate_menutimers,     rate_tick,       6, "FF 86 CC 04 00 00" }, // exe+12CCAB text typed out, frames per letter +4CC
      { &rate_menutimers,     rate_tick,       6, "FF 86 C4 04 00 00" }, // exe+12CE64 pictures in turn, frames per picture +4C4
      { &rate_menutimers,     rate_tick,       9, "FF C8 83 3D ?? ?? ?? ?? 04", 0, 2, 4 }, // exe+941351 pause menu, 10 frames until the page before goes (its fade takes 9)
      { &rate_menutimers,     rate_tick,       5, "FF C8 89 47 08 41 8D 77 01" }, // exe+96EA9C Pod support message +8, wait
      { &rate_menutimers,     rate_tick,       6, "83 6F 04 01 79", 0, 0, 0, 4 }, // exe+96EBB8 Pod support message +4, 4 per letter
      { &rate_menutimers,     rate_tick,       7, "83 AF 94 02 00 00 01 0F 85 ?? ?? ?? ?? 81 25 ?? ?? ?? ?? FF FF FD FF", 0, 0, 0, 7 }, // exe+93090E arcade +294
      { &rate_menutimers,     rate_tick,       7, "83 AF 94 02 00 00 01 0F 85 ?? ?? ?? ?? 48 8B 87 88 02 00 00 48 85 C0", 0, 0, 0, 7 }, // exe+9309C9 arcade +294
      { &rate_menutimers,     rate_tick,       7, "83 AF 94 02 00 00 01 0F 85 ?? ?? ?? ?? 48 8B 87 E8 01 00 00", 0, 0, 0, 7 }, // exe+9633D5 arcade +294
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 87 94 02 00 00" }, // exe+963733 arcade +294
      { &rate_menutimers,     rate_tick,       7, "83 AF 94 02 00 00 01 0F 85 ?? ?? ?? ?? 48 8B 87 88 02 00 00 33 DB", 0, 0, 0, 7 }, // exe+962FA4 arcade +294
      { &rate_menutimers,     rate_tick,       5, "41 FF CA 8B C7", 0, 3 }, // exe+936334 novel window colour blend +344 30
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 83 30 09 00 00" }, // exe+97AB3C title, language change +930 10
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 87 80 16 00 00" }, // exe+983698 screen noise +1680, its length in frames
      { &rate_menutimers,     rate_real,       8, "F3 0F 5C B3 A0 00 00 00 0F 29 7C 24 20" }, // exe+9A3918 end credits fade +A4
      { &rate_menutimers,     rate_tick_cmp,  10, "83 A9 14 04 00 00 01 48 8B D9" }, // exe+891CF6 +414
      { &rate_menutimers,     rate_real,       8, "F3 0F 58 05 ?? ?? ?? ?? 8B C3" }, // exe+8BBE11 13FFEE8
      { &rate_menutimers,     rate_real,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 05 ?? ?? ?? ?? 48 8D 0D", 0, 0, 0, 0, 2,
          "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 05 ?? ?? ?? ?? 48 8D 0D", 1 }, // exe+8BBF3D and exe+938AB0 (one in the Store build)
      { &rate_menutimers,     rate_tick_cmp,  12, "83 A9 20 D3 00 00 01 8B FA" }, // exe+92E54A +D320
      { &rate_menutimers,     rate_tick,       6, "FF 8F 94 02 00 00 83 BF 94 02 00 00 00" }, // exe+9304B7 +294
      { &rate_menutimers,     rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 87 A8 02 00 00" }, // exe+930DD7 +2A8
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 83 9C 02 00 00 0F 2F 05" }, // exe+931628 +29C
      { &rate_menutimers,     rate_tick,       9, "41 2B C5 89 83 9C 02 00 00 0F 85", 0, 0, 0, 9 }, // exe+9313CA +29C 10, before a page shows
      { &rate_menutimers,     rate_tick,       6, "FF 87 58 02 00 00 8B 87 58 02 00 00 83 F8 3C" }, // exe+838A04 text box: its cursor blinks, 30 of 60 frames
      { &rate_menutimers,     rate_tick,      11, "FF C8 44 8B F7 89 83 9C 02 00 00", 0, 2 }, // exe+931EA3 +29C 30
      { &rate_menutimers,     rate_tick,       9, "FF C8 48 8D 35 ?? ?? ?? ?? 89 83 9C 02 00 00", 0, 2, 5 }, // exe+931F38 +29C 30
      { &rate_menutimers,     rate_tick,       9, "FF C8 83 BB D0 01 00 00 03 89 83 9C 02 00 00", 0, 0, 0, 28 }, // exe+9322CB +29C 110, rumbles at 110, 90, 70, 30, 10
      { &rate_menutimers,     rate_tick,       5, "FF C8 89 43 1C 48 83 C4 20 5B C3 C7 43 04 02 00 00 00" }, // exe+93553A chapter select, +1C 10 frames before a page shows or goes
      { &rate_menutimers,     rate_real,       8, "F3 0F 58 05 ?? ?? ?? ?? 48 8B 7C 24 78" }, // exe+938990 HUD blink (not in the Store build)
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 87 80 00 00 00 E9" }, // exe+939580 +80
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 83 94 02 00 00 E9 ?? ?? ?? ?? E8" }, // exe+93C240 +294
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 83 94 02 00 00 E9 ?? ?? ?? ?? 48 83 BB E8 01 00 00 00" }, // exe+93C64B +294
      { &rate_menutimers,     rate_tick,       5, "FF C8 89 43 30 E9 ?? ?? ?? ?? E8" }, // exe+93F4C3 +30
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 83 88 01 00 00 85 C0" }, // exe+93FD09 +188
      { &rate_menutimers,     rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 43 78" }, // exe+940689 +78
      { &rate_menutimers,     rate_tick,      10, "66 FF C8 66 89 05 ?? ?? ?? ?? E9", 0, 0, 6 }, // exe+94095C 13FD7CC
      { &rate_menutimers,     rate_tick,       8, "F3 0F 5C 05 ?? ?? ?? ?? EB ?? F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 90 00 00 00", 0, 0, 4 }, // exe+94437C +90 -1
      { &rate_menutimers,     rate_tick,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 90 00 00 00", 0, 0, 4 }, // exe+944386 +90 +1
      { &rate_menutimers,     rate_tick,      15, "F3 0F 5C C6 0F 2E C1 F3 0F 11 81 9C 00 00 00", 0, 0, 0, 15 }, // exe+9444AA option menu +9C
      { &rate_menutimers,     rate_real,       8, "F3 0F 58 3D ?? ?? ?? ?? 41 0F 2F F8" }, // exe+944D3B +298
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 83 C4 02 00 00 E9" }, // exe+9454A6 +2C4
      { &rate_menutimers,     rate_tick,       5, "FF C8 89 43 1C 48 8B 5C 24 78" }, // exe+945E95 settings, +1C 10 frames before a new page shows
      { &rate_menutimers,     rate_tick,       8, "F3 0F 58 8B 98 00 00 00 F3 0F 5C 15" }, // exe+947881 +90
      { &rate_menutimers,     rate_tick,       8, "F3 0F 5C 15 ?? ?? ?? ?? 0F 2F CE", 0, 0, 4 }, // exe+947889 +A0
      { &rate_menutimers,     rate_tick,       8, "F3 0F 58 0D ?? ?? ?? ?? EB ?? 0F 28 C8", 0, 0, 4 }, // exe+947D7E weapon list +7A8
      { &rate_menutimers,     rate_tick_lea,   9, "8D 41 FF 89 83 04 37 00 00" }, // exe+94B0D1 +3704
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 83 90 00 00 00 E9 ?? ?? ?? ?? B8 FF FF FF FF" }, // exe+94C645 shortcut panels, +90 stay up 60 frames after a Pod change
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 83 90 00 00 00 EB ?? 45 8B 8F" }, // exe+94C720 the same after a weapon set change
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 05 ?? ?? ?? ?? 85 C0 0F 85 ?? ?? ?? ?? 48 8B 1D", 0, 2, 4 }, // exe+98E04F quick menu, 140002C: the Pods' 15 frame slide, cut off halfway at 120 FPS
      { &rate_menutimers,     rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C1 F3 0F 11 83 3C B3 00 00" }, // exe+94E28C +B33C
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 83 F0 25 00 00 E9" }, // exe+94F865 +25F0
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 87 30 09 00 00 E9 ?? ?? ?? ?? 8B 87 30 09 00 00" }, // exe+950864 +930
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 87 30 09 00 00 E9 ?? ?? ?? ?? 48 C7 07 03 00 00 00" }, // exe+950ADE +930
      { &rate_menutimers,     rate_tick,       9, "83 E8 01 89 83 90 00 00 00 75", 0, 0, 0, 9 }, // exe+952305 +90
      { &rate_menutimers,     rate_tick_cmp,   6, "83 6B 60 01 79 ?? F3 0F 10 1D" }, // exe+952FE8 +60
      { &rate_menutimers,     rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 B4 00 00 00" }, // exe+95314B +B4
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 85 9C 00 00 00 48 8B 5C 24 68" }, // exe+953479 +9C
      { &rate_menutimers,     rate_real,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 3C 01 00 00 E8 ?? ?? ?? ?? 85 C0 74 ?? 0F 57 C0 EB ?? BA 07 00 00 00" }, // exe+9555CA item shortcut +13C
      { &rate_menutimers,     rate_real,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 3C 01 00 00 E8 ?? ?? ?? ?? 85 C0 74 ?? 0F 57 C0 EB ?? BA 06 00 00 00" }, // exe+95566A item shortcut +13C
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 87 30 09 00 00 E9 ?? ?? ?? ?? 83 BF E8 05 00 00 00" }, // exe+95DA77 +930
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 86 30 09 00 00 E9" }, // exe+964AB4 +930
      { &rate_menutimers,     rate_real,       8, "F3 0F 58 05 ?? ?? ?? ?? F3 41 0F 11 86 9C 00 00 00" }, // exe+96DCB9 +9C
      { &rate_menutimers,     rate_real,       9, "F3 41 0F 59 86 98 00 00 00 F3 41 0F 58 C0" }, // exe+96DCCA UIPollutionGauge +A0 += +9C x +98
      { &rate_menutimers,     rate_real,       7, "F3 0F 5C C2 0F 2F C1 F3 0F 11 83 BC 01 00 00" }, // exe+97D162 +1BC
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 87 30 09 00 00 48 8B 5C 24 48" }, // exe+98322E +930
      { &rate_menutimers,     rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 F8 00 00 00" }, // exe+9852BB +F8
      { &rate_menutimers,     rate_real,       8, "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C6 F3 0F 11 83 EC 00 00 00" }, // exe+9854D1 +EC
      { &rate_menutimers,     rate_tick,       9, "83 E8 01 89 83 90 00 00 00 0F 85", 0, 0, 0, 9 }, // exe+998080 +90
      { &rate_menutimers,     rate_tick,       9, "83 E8 01 89 83 94 00 00 00 C7 83 98 00 00 00", 0, 0, 0, 19, 2 }, // exe+998E01 and exe+9991D1, +94
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 83 B4 00 00 00 C7 83 B8 00 00 00 00 00 00 00" }, // exe+999D1C +B4
      { &rate_menutimers,     rate_tick,       9, "83 E8 01 89 83 E8 03 00 00", 0, 0, 0, 9 }, // exe+99C43D +3E8
      { &rate_menutimers,     rate_real,       8, "F3 0F 58 0D ?? ?? ?? ?? F3 0F 11 8B 74 0C 00 00" }, // exe+9A17E1 key config +C74
      { &rate_menutimers,     rate_tick,       7, "41 FF 8D C0 B2 00 00 41 83 BD C0 B2 00 00 00" }, // exe+9B1F45 +B2C0
      { &rate_menutimers,     rate_tick,       8, "FF C8 89 87 30 09 00 00 E9 ?? ?? ?? ?? 8B 4F 34" }, // exe+9B49E5 +930
    };

    uint8_t* chase  = BuildRateChase (e);
    size_t   places = 0;

    for (size_t i = 0; i < std::size (list); ++i)
    {
      const auto& t = list [i];

      auto sites = FindAll (t.group->name, t.pattern, t.offset, t.count);

      if (sites.empty () && t.other != nullptr)
        sites = FindAll (t.group->name, t.other, t.offset, t.other_count);

      if ((t.kind == rate_real || t.kind == rate_turn_sound) && ui_frame_time == nullptr)
        sites.clear ();

      for (auto* s : sites)
      {
        uint8_t* stub = nullptr;

        switch (t.kind)
        {
          case rate_tick:      stub = BuildRateTick    (e, s, t.len, t.gated, t.rip, t.jump); break;
          case rate_tick_far:  stub = BuildRateTickFar (e, s, t.len);                         break;
          case rate_tick_cmp:  stub = BuildRateTickSub (e, s, t.len);                         break;
          case rate_tick_lea:  stub = BuildRateTickLea (e, s, t.len);                         break;
          case rate_tick_ms:   stub = BuildRateTickMs  (e, s, t.len);                         break;
          case rate_moved_sq:  stub = BuildRateMovedSq (e, s);                                break;
          case rate_moved:     stub = BuildRateMoved   (e, s);                                break;
          case rate_per_move:  stub = BuildRateLoadDivide (e, s, t.len, 2);                   break;
          case rate_stairs:    stub = BuildRateStairs  (e, chase, s);                         break;
          case rate_kept_time: stub = BuildRateKeptTime (e, s);                               break;
          case rate_turn_sound: stub = BuildRateTurnSound (e, s);                             break;
          case rate_unscaled:  stub = BuildRateUnscaled (e, s);                               break;
          case rate_step_double: stub = BuildRateStepDouble (e, s);                           break;
          case rate_load_step:
            if (uint8_t* amount = BuildRateOperand (e, chase, s + 8, t.len - 8, rate_step))
            {
              stub = e.p;
              SseRip (e, sse_movss, (s [3] >> 3) & 7, DecodeRipTarget (s, 4, 8));
              e.jmp  (amount);
            }
            break;
          default:             stub = BuildRateOperand (e, chase, s, t.len, t.kind);          break;
        }

        if (stub != nullptr)
          jumps.push_back ({ s, EmitRateProbe (e, mem, *t.group, t.kind, s, stub), t.len });

        else
          SK_LOGi0 (L"%hs: unexpected instruction (%hs)", t.group->name, t.pattern);
      }

      if (i + 1 == std::size (list) || list [i + 1].group != t.group)
      {
        places += jumps.size ();
        finish (*t.group, ! jumps.empty ());
      }
    }

    SK_LOGi0 (L"Frame-rate fixes: %zu timers outside the enemies' own code", places);
  }

  // Map mode (exe+73C7F0, 2026-12-24): how long the stick or a button has been held is counted in real
  //   time, but what comes of it was applied once per frame.  At 120 FPS the map moved, turned, tilted
  //     and zoomed twice as fast with a gamepad or the keyboard, and "Reset Position" and the way to a
  //       marker took half as long.  Dragging it with the mouse was too slow instead: half the distance
  //         per frame, squared, for twice as many frames.  And a drag only lets go of the marker in the
  //           middle if the mouse moves 10 pixels or more in one frame (exe+95DEF0): at 120 FPS the map
  //             slid back to the marker after drags that were fast enough at 60.
  {
    const char* name = rate_mapmode.name;

    const auto begin  = FindAll (name, "8B 8B B0 8B 00 00 45 33 F6 8B C1 25 FF FF FF EF", 0), // exe+73C8A8
               drag_x = FindAll (name, "F3 0F 10 35 ?? ?? ?? ?? F3 0F 59 35 ?? ?? ?? ?? EB 65 BA 03 00 00 00", 0), // exe+73C979 moves
               drag_y = FindAll (name, "F3 0F 10 3D ?? ?? ?? ?? F3 0F 59 3D ?? ?? ?? ?? EB 63 33 D2", 0), // exe+73CB9E
               turn_y = FindAll (name, "F3 44 0F 10 05 ?? ?? ?? ?? F3 44 0F 59 05 ?? ?? ?? ?? F3 44 0F 10 25", 0), // exe+73CE04 tilts
               turn_x = FindAll (name, "F3 0F 10 3D ?? ?? ?? ?? F3 0F 59 3D ?? ?? ?? ?? 0F 28 C7 0F 54 C6", 0), // exe+73CF01 turns
               let_go = FindAll (name, "F3 0F 10 05 ?? ?? ?? ?? 0F 54 C6 F3 0F 10 0D ?? ?? ?? ?? 0F 2F C1 73 14 F3 0F 10 05 ?? ?? ?? ?? 0F 54 C6 0F 2F C1", 0), // exe+95DFFF
               move_x = FindAll (name, "F3 41 0F 59 CF F3 0F 58 C8 E8 ?? ?? ?? ?? F3 0F 10 53 44", 0), // exe+73CA80
               move_y = FindAll (name, "F3 41 0F 59 DF F3 0F 58 D8 E8 ?? ?? ?? ?? F3 0F 10 53 44", 0), // exe+73CC91
               turn   = FindAll (name, "F3 44 0F 10 35 ?? ?? ?? ?? 0F 54 C6 41 0F 2F C4", 0), // exe+73CE23 per frame, tilt and turn
               closer = FindAll (name, "F3 0F 59 0D ?? ?? ?? ?? F3 0F 5C F1 F3 0F 5F 35", 0), // exe+73D093
               away   = FindAll (name, "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 C6 0F 28 F0 F3 0F 5D 35", 0), // exe+73D0E4
               height = FindAll (name, "F3 0F 10 15 ?? ?? ?? ?? 48 8D 55 80 48 8D 4C 24 70 E8 ?? ?? ?? ??", 0), // exe+73D1F3 +24 to +8BD0, movss 0.1
               reset  = FindAll (name, "0F 28 D6 48 8D 4D 80 E8 ?? ?? ?? ?? 48 8D 55 80 48 8D 4C 24 30 E8", 0), // exe+73D2A1 to +8BC0, movaps +8BD4 (0.1, 0.3)
               end    = FindAll (name, "0F 2F 05 ?? ?? ?? ?? 77 0A 81 A3 B0 8B 00 00 FF FF FF 7F", 0); // exe+73D30C

    const bool found =
      ! ( begin.empty () || drag_x.empty () || drag_y.empty () || turn_y.empty () || turn_x.empty () || let_go.empty () || move_x.empty () || move_y.empty () ||
          turn.empty ()  || closer.empty () || away.empty ()   || height.empty () || reset.empty ()  || end.empty () );

    if (found && ui_frame_time != nullptr)
    {
      const uint8_t* const moved [2] = { DecodeRipTarget (drag_x [0], 4, 8), DecodeRipTarget (drag_y [0], 4, 8) };

      float*   speed = nullptr;
      uint8_t* chase = BuildRateChase (e, false, true);

      jumps.push_back ({ begin [0], BuildRateMouseSpeed (e, begin [0], 9, moved, speed), 9 });

      const struct { uint8_t* site; size_t len; int xmm, axis; } loads [] = {
        { drag_x [0], 8, 6, 0 }, { drag_y [0], 8, 7, 1 }, { turn_y [0], 9, 8, 1 }, { turn_x [0], 8, 7, 0 },
        { let_go [0], 8, 0, 0 }, { let_go [0] + 24, 8, 0, 1 } };

      for (const auto& l : loads)
      {
        uint8_t* stub = e.p;
        SseRip (e, sse_movss, l.xmm, &speed [l.axis]);
        e.jmp  (l.site + l.len);
        jumps.push_back ({ l.site, stub, l.len });
      }

      // mulss xmmN,<the distance's factor> | addss xmmN,xmm0: both parts
      for (auto* s : { move_x [0], move_y [0] })
        jumps.push_back ({ s, EmitRateProbe (e, mem, rate_mapmode, rate_real, s,
                                             BuildRateOperand (e, chase, s, 5, rate_real,
                                             BuildRateOperand (e, chase, s + 5, 4, rate_real))), 9 });

      for (auto* s : { closer [0], away [0] })
        jumps.push_back ({ s, EmitRateProbe (e, mem, rate_mapmode, rate_real, s, BuildRateMapZoom (e, s)), 8 });

      const struct { uint8_t* site; size_t len; rate_kind_e kind; } plain [] = {
        { turn [0], 9, rate_real }, { height [0], 8, rate_real_share }, { reset [0], 7, rate_real_share } };

      for (const auto& f : plain)
        jumps.push_back ({ f.site, EmitRateProbe (e, mem, rate_mapmode, f.kind, f.site,
                                                  BuildRateOperand (e, chase, f.site, f.len, f.kind)), f.len });

      jumps.push_back ({ end [0], BuildRateMapEnd (e, end [0]), 7 });
    }

    finish (rate_mapmode, ! jumps.empty ());
  }

  // UI animations have a key for every 1/60 s, and frames between two keys show a blend of them.  The
  //   angles in the files jump between 180 and -180 degrees, the same pose, from one key to the next.  The
  //     game only watches for that in the picture's plane: around the other two axes, the frame between
  //       was at 0, upside down (the quick menu's arrow, sliding to "Change Equipment").
  {
    const auto sites = FindAll (rate_uirotate.name, "83 FD 05 75 07 E8 ?? ?? ?? ?? EB 05 E8 ?? ?? ?? ?? 85 C0 74", 0); // exe+1262B4

    if (! sites.empty ())
      jumps.push_back ({ sites [0], BuildRateUIRotation (e, sites [0]), 5 });

    finish (rate_uirotate, ! sites.empty ());
  }

  // Particle effects (2026-12-22).  They are built on time: position, speed, gravity, curves, colours,
  //   the emitters' intervals.  Running the game's own update of the effects alive in story scenes at
  //     60, 120 and 240 steps a second in the frame-rate emulator ends in the same place, and so do the
  //       springy ribbons (esp118).  A search of all effect classes for values that change by an amount
  //         or a share once per frame left these, which ran twice as fast at 120 FPS:
  //
  //   * Debris (esp15, 16, 108, 123: a model that breaks into pieces): the radius within which pieces
  //       have come loose, how fast their spin dies down, their way back.  Pieces and models that
  //         bounce (esp10, 15, 32, 47, 108) look for the ground every 4 frames, and lose half their
  //           speed and one of their bounces each time they touch it, so they came to rest too soon.
  //   * Trails (esp03, 24, 27, 33, 36): +7E0 counts updates, and as long as it is below the number of
  //       points the texture is stretched over the part that exists.  Half as long at 120 FPS, so the
  //         texture jumped.  Ribbons (esp28, 110) scroll their texture, others (esp31) fade out.
  //   * Lightning (esp27, 36) without a period of its own takes a new random shape every frame.
  //   * The three colour values an area gives its effects ease in with a share that grows by 0.03 per
  //       frame (exe+21DBB0).
  //
  //   * Brightness, colour, size, speed and spin that die down are multiplied by what is left after a
  //       60 FPS frame, brought to the real step by a formula that is only right close to 1.  A strong
  //         fade (0.3) took 0.33 s at 60 FPS, 0.28 s at 120 and 0.26 s at 240 (BuildRateEffectDecay).
  //
  //   Each entry works on its own: one that is not found is skipped.
  {
    static const struct
    {
      rate_group_s* group;
      rate_kind_e   kind;
      size_t        len;
      const char*   pattern;
      int           offset = 0;
      size_t        count  = 1;
    } list [] = {
      { &rate_fxdebris,  rate_step,   8, "F3 0F 10 83 70 08 00 00 45 33 ?? F3 0F 58 83 9C 08 00 00" }, // exe+1E1CEB esp15 radius +89C += +870
      { &rate_fxdebris,  rate_step,   8, "F3 0F 10 83 70 08 00 00 33 FF F3 0F 58 83 9C 08 00 00" }, // exe+749E81 esp108 radius +89C += +870
      { &rate_fxdebris,  rate_step,   8, "F3 0F 10 83 50 08 00 00 45 33 D2 F3 0F 58 83 90 08 00 00" }, // exe+1E2B57 esp16 radius +890 += +850
      { &rate_fxdebris,  rate_step,   8, "F3 0F 10 83 20 09 00 00 45 33 ED F3 0F 58 83 4C 09 00 00" }, // exe+75DC7F esp123 radius +94C += +920
      { &rate_fxdebris,  rate_keep,   8, "F3 0F 10 AB 6C 08 00 00 F3 0F 10 9B 68 08 00 00" }, // exe+1E2EF8 esp16 a piece's spin +50 x +86C
      { &rate_fxdebris,  rate_keep,   5, "F3 0F 10 42 1C 0F C6 C0 00 0F 59 41 50" }, // exe+22CE51 esp123 a piece's spin +50 x +93C
      { &rate_fxdebris,  rate_share,  8, "F3 0F 10 A3 64 08 00 00 0F 2E" }, // exe+1E2F17 esp16 a piece's way back, share +864
      { &rate_fxdebris,  rate_step,   5, "F3 41 0F 5C ?? F3 0F 11 83 9C 08 00 00 F3 0F 10 83 AC 08 00 00 F3 0F 5C 83 B0 01 00 00 41 0F 2F" }, // exe+1E1D0F esp15 ground check wait +8A8, subss 1.0
      { &rate_fxdebris,  rate_step,   5, "F3 41 0F 5C ?? F3 0F 11 83 9C 08 00 00 F3 0F 10 83 AC 08 00 00 F3 0F 5C 83 B0 01 00 00 0F 2F" }, // exe+749EA7 esp108 ground check wait +8A8, subss 1.0
      { &rate_fxdebris,  rate_step,   8, "F3 0F 5C 0D ?? ?? ?? ?? 0F 2F C8 F3 0F 11 8F D0 07 00 00" }, // exe+1DEDA6 esp10 ground check wait +7D0, subss 1.0
      { &rate_fxdebris,  rate_step,   8, "F3 0F 5C 0D ?? ?? ?? ?? 0F 2F C8 F3 0F 11 8B 50 08 00 00" }, // exe+1ED9B4 esp32 ground check wait +850, subss 1.0
      { &rate_fxdebris,  rate_step,   8, "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 40 30 0F 57 C0" }, // exe+22BE12 esp47 ground check wait +30, subss 1.0
      { &rate_fxribbons, rate_step,  12, "F3 0F 58 C3 F3 0F 11 83 E0 07 00 00" }, // exe+1D848C esp03 updates +7E0, addss 1.0
      { &rate_fxribbons, rate_step,  12, "F3 0F 58 C2 F3 0F 11 83 E0 07 00 00", 0, 2 }, // exe+1E7848 esp24 and exe+1E8BAB esp27, +7E0
      { &rate_fxribbons, rate_step,   8, "F3 0F 58 05 ?? ?? ?? ?? 8B 8B D0 07 00 00 F3 0F 11 83 E0 07 00 00" }, // exe+1EE0D2 esp33 +7E0
      { &rate_fxribbons, rate_step,   8, "F3 0F 58 05 ?? ?? ?? ?? 0F 58 93 10 02 00 00 48 8B 83 90 00 00 00 F3 0F 11 83 E0 07 00 00" }, // exe+1EF758 esp36 +7E0
      { &rate_fxribbons, rate_step,   8, "F3 0F 10 83 30 08 00 00 F3 0F 58 83 38 08 00 00" }, // exe+1EBBA4 esp28 texture +838 += +830
      { &rate_fxribbons, rate_step,   8, "F3 0F 10 8B 34 08 00 00 F3 0F 58 8B 3C 08 00 00" }, // exe+1EBBB4 esp28 texture +83C += +834
      { &rate_fxribbons, rate_step,   8, "F3 0F 10 87 30 08 00 00 F3 0F 58 87 38 08 00 00" }, // exe+1EC03B esp28, 110 texture +838
      { &rate_fxribbons, rate_step,   8, "F3 0F 10 8F 34 08 00 00 F3 0F 58 8F 3C 08 00 00" }, // exe+1EC04B esp28, 110 texture +83C
      { &rate_fxribbons, rate_step,   8, "F3 0F 10 83 30 08 00 00 41 FF C8 F3 0F 10 8B 34 08 00 00" }, // exe+74B40C esp110 texture +838
      { &rate_fxribbons, rate_step,   8, "F3 0F 10 83 30 08 00 00 41 FF C8 F3 0F 10 8B 34 08 00 00", 11 }, // exe+74B417 esp110 texture +83C
      { &rate_fxribbons, rate_step,   8, "F3 0F 10 83 58 08 00 00 F3 0F 58 83 50 08 00 00" }, // exe+1ED4CE esp31 fade +850 += +858
    };

    uint8_t* chase = BuildRateChase (e);

    for (size_t i = 0; i < std::size (list); ++i)
    {
      const auto& t = list [i];

      for (auto* s : FindAll (t.group->name, t.pattern, t.offset, t.count))
      {
        if (uint8_t* stub = BuildRateOperand (e, chase, s, t.len, t.kind))
          jumps.push_back ({ s, EmitRateProbe (e, mem, *t.group, t.kind, s, stub), t.len });

        else
          SK_LOGi0 (L"%hs: unexpected instruction (%hs)", t.group->name, t.pattern);
      }

      if (i + 1 == std::size (list) || list [i + 1].group != t.group)
        finish (*t.group, ! jumps.empty ());
    }

    // Where the two functions start on a shape without a period (+860 is 0)
    const auto bolt  = FindAll (rate_fxbolts.name, "8B 81 C0 07 00 00 85 C0 0F 84 ?? ?? ?? ?? 0F 29 7C 24 40 F3 0F 10 3D", 0), // exe+1E9407 esp27, 36
               beam  = FindAll (rate_fxbolts.name, "45 8B 9A C0 07 00 00 45 33 C9 45 85 DB 0F 84 ?? ?? ?? ?? 0F 29 7C 24 50", 0); // exe+1EFF11 esp36 between two points

    if (! bolt.empty ()) jumps.push_back ({ bolt [0], BuildRateEffectSeed (e, bolt [0], 8, false), 8 });
    if (! beam.empty ()) jumps.push_back ({ beam [0], BuildRateEffectSeed (e, beam [0], 7, true),  7 });

    finish (rate_fxbolts, ! (bolt.empty () || beam.empty ()));

    // mulss xmm6,xmm3 | mulss xmm5,xmm3 | addss xmm6,[now] | mulss xmm4,xmm3 | addss xmm3,[0.03]: each
    //   share by itself, and what it grows by.  In real time, as it also runs in the Arcade and in a load,
    //     where the world's step stays what its last frame left it at
    const auto tint = FindAll (rate_fxtint.name, "F3 0F 59 F3 F3 0F 59 EB F3 0F 58 35 ?? ?? ?? ?? F3 0F 59 E3 F3 0F 58 1D", 0); // exe+21DC7E

    if (! tint.empty () && ui_frame_time != nullptr)
    {
      uint8_t *ui    = BuildRateChase (e, false, true);
      uint8_t *s     = tint [0],
              *green = BuildRateOperand (e, ui, s +  4, 4, rate_real_share),
              *red   = BuildRateOperand (e, ui, s,      4, rate_real_share, green),
              *grow  = BuildRateOperand (e, ui, s + 20, 8, rate_real),
              *blue  = BuildRateOperand (e, ui, s + 16, 4, rate_real_share, grow);

      if (green != nullptr && red != nullptr && grow != nullptr && blue != nullptr)
      {
        jumps.push_back ({ s,      EmitRateProbe (e, mem, rate_fxtint, rate_real_share, s,      red),   8 });
        jumps.push_back ({ s + 16, EmitRateProbe (e, mem, rate_fxtint, rate_real_share, s + 16, blue), 12 });
      }
    }

    finish (rate_fxtint, ! jumps.empty ());

    // mulss xmmT,<step or x> | subss xmmD,xmmT | addss xmmD,xmmX | divss xmmX,xmmD: 44 times in the
    //   effects' code (exe+1C7F3A to 22CEB0 and 74CDF9 to 75CDD1, the divisions) and nowhere else
    std::vector <uint8_t> bytes, mask;

    if (ParsePattern ("0F 59 ?? F3 0F 5C ?? F3 0F 58 ?? F3 0F 5E ??", bytes, mask))
    {
      uint8_t* power = BuildRatePower (e);

      for ( uint8_t* p = ScanCode (bytes, mask);
                     p != nullptr;
                     p = ScanCode (bytes, mask, p + 1) )
      {
        const uint8_t from_mul = static_cast <uint8_t> (0xC0 | (p [6] & 0x38) | ((p [2] >> 3) & 7));

        if (p [6] != from_mul || ((p [6] ^ p [10]) & 0x38) != 0)
          continue;

        if (uint8_t* stub = BuildRateEffectDecay (e, power, p + 7))
          jumps.push_back ({ p + 7, EmitRateProbe (e, mem, rate_fxfades, rate_keep, p + 7, stub), 8 });
      }
    }

    if (jumps.size () != 44)
      SK_LOGi0 (L"%hs: %zu places, expected 44", rate_fxfades.name, jumps.size ());

    finish (rate_fxfades, ! jumps.empty ());
  }

  SK_ReleaseAssert (e.p < mem + rate_mem_size - rate_probe_bytes);

  FlushInstructionCache (GetCurrentProcess (), mem, rate_mem_size);

  SK_LOGi0 (L"Frame-rate fixes: %d of %d installed, %zu bytes of stubs, %zu places counted by FAR.Debug ratefix",
              rate_groups, rate_total, static_cast <size_t> (e.p - mem), rate_probe_sites.size ());

  rate_probe_ready = true;
}

//////////////////////////////////////////////////////////////////////////////
// Player state change timing (FAR.FrameRate/PlayerStateTiming)
//
//  The frame on which the player's action state (Pl0000 +670) changes moves her not at all, and
//    the new state's timers count from the next frame: each change costs one whole frame.  Sub-
//      state changes (+674, the phases of a dodge...) cost a frame of their timers as well.  At 60
//      FPS that is 1/60 s; at 120 FPS only half of it, so dodges, falls and attack chains run a
//        little ahead (measured: ~0.05 s and 0.3-1 m after a dodge and a ledge drop).
//
//  After a change, this slows the player's own game timer ("Player", [player+610] -> timer,
//    scale +14, step +1C = global step x scale; movement, animation and her state timers follow
//      it) until the rest of that 1/60 s has passed, so each change costs what it does at 60 FPS.
//        The scale is set at the end of a frame for the next one, and put back as soon as the
//          time is spent.  Below 60 FPS a change costs more than 1/60 s, which is left alone.
//
//  Measured (dodge + ledge drop from chapter 1-2.3, 120 vs 60 FPS): state times match to a frame;
//    where she stops is 0.22 m from the 60 FPS spot (0.3 m with main states only, 0.95 m off).
//
//  Left over: one-frame phases.  The standing dodge (no direction) counts its sub-state up in the
//    move code (1 -> 2 -> 3, exe+4B14D8 / 4B1CE0) and keeps moving on those frames; phase 2 lasts
//      one frame at any rate, so at 120 FPS it takes half the time and the faster phase 3 the
//        other half: 9S ends ~0.2 m farther and 0.025 s later (the holds stop his dodge countdown
//          +1A80).  Not holding on such changes fixes the time but not the distance, and makes
//            2B's dodge 0.2 m longer (tried 2026-12-10), so it stays as it is.
//
//  Not in a flight unit: its actions last as long at 120 FPS as at 60 without this, and it moves on
//    during a change, so holding it only took distance away (measured 2026-12-24, scenes 92_AB and
//      160_B: a dodge 9-13 % short, the free form's moves 2-3 %; without it both are as at 60).
//////////////////////////////////////////////////////////////////////////////
constexpr ptrdiff_t PlayerState      = 0x670; // Action state (+674 sub-state)
constexpr ptrdiff_t Player_Timer     = 0x610; // -> { timer*, name "Player" }
constexpr ptrdiff_t Timer_Scale      = 0x14;
constexpr ptrdiff_t Timer_Set        = 0x18; // What +14 goes back to: the two only differ during a hit stop
constexpr ptrdiff_t Timer_HitStop    = 0x20;

bool state_timing     = true;  // Set by game.cpp
bool state_timing_sub = true;  // Also sub-state changes (+674); FAR.Debug statetiming sub on/off

struct state_timing_s
{
  uint8_t* player  = nullptr;
  uint32_t state   = 0,
           sub     = 0;
  float    debt    = 0.0f;    // 60 FPS frames the player still has to stand still
  float*   scale   = nullptr; // Timer scale we changed ...
  float    base    = 1.0f;    // ... its value before
  float    written = 1.0f;    // ... what we wrote
  bool     holding = false;
  uint64_t changes = 0,       // Diagnostics: state changes seen above 60 FPS
           frames  = 0,       // ... frames held back
           left    = 0;       // ... timers put right after FAR had left them
} st_timing;

// A timer FAR slowed must never stay that way: the player on it stands still for good, with everything
//   attached.  FAR 2.0.0 to 2.0.18 lost it when the game changed the player (2B / 9S in the Prologue) on
//     a frame that was being held: the old player kept 0.001, and was stuck once they were played again
//       (scene 2 at 120 FPS, 2 of 6 runs).
void
StateTimingLeft (const char* what, float was, float now)
{
  if (st_timing.left++ < 20)
    SK_LOGi0 (L"60 FPS Action Timing: %hs (%f -> %f)", what, was, now);
}

void
StateTimingRelease (void)
{
  auto& s = st_timing;

  __try
  {
    // Unless the game set its own scale meanwhile (slow motion)
    if (s.holding && s.scale != nullptr && *s.scale == s.written)
      *s.scale = s.base;
  }

  __except (EXCEPTION_EXECUTE_HANDLER) { }

  s.holding = false;
  s.scale   = nullptr;
  s.debt    = 0.0f;
}

void
StateTimingStep (uint8_t* player, float global_step)
{
  auto& s = st_timing;

  uint8_t* timer = nullptr;

  if (auto** holder = *reinterpret_cast <uint8_t ***> (player + Player_Timer); holder != nullptr)
    timer = *holder;

  if (timer == nullptr)
    return StateTimingRelease ();

  float* scale = reinterpret_cast <float *> (timer + Timer_Scale);

  if (s.holding && scale != s.scale)
  {
    // Another player: the last one gets their speed back first
    StateTimingLeft    ("the player changed while held back", s.written, s.base);
    StateTimingRelease ();
  }

  else if (s.holding && *scale != s.written)
  {
    // The game changed the scale: it owns it again
    s.holding = false;
    s.scale   = nullptr;
    s.debt    = 0.0f;
  }

  if ((! s.holding) && *reinterpret_cast <int32_t *> (timer + Timer_HitStop) == 0)
  {
    // Whatever else left it (a copy of FAR unloaded on such a frame)
    if (const float set = *reinterpret_cast <float *> (timer + Timer_Set); *scale != set && std::isfinite (set) && set > 0.0f)
    {
      StateTimingLeft ("the player's timer was left slowed", *scale, set);

      *scale = set;
    }
  }

  const float base = s.holding ? s.base : *scale;

  // Time spent standing still this frame (in 60 FPS frames), against what it should have cost.  Not taken
  //   from the timer's step: that has the move's own speed in it as well (+10, 1.2 while 2B swings), so up
  //     to 2.0.20 too little was counted, or nothing: at 72, 80 and 144 FPS a swing stayed at 84-88 % of
  //       its speed for up to 0.75 s, and the next press could come too early for the second one.
  if (s.holding && base > 0.0f)
  {
    s.debt -= std::max (0.0f, global_step * (1.0f - s.written / base));
    ++s.frames;
  }

  const uint32_t state = *reinterpret_cast <uint32_t *> (player + PlayerState);
  const uint32_t sub   = *reinterpret_cast <uint32_t *> (player + PlayerState + 4);

  const bool changed = state != s.state || (state_timing_sub && sub != s.sub);

  if (player != s.player)
    s.player = player;

  else if (changed && global_step > 0.0f && global_step < 0.95f)
  {
    // This frame (the change) stood still for global_step: the rest of a 60 FPS frame to go
    s.debt = std::min (2.0f, std::max (0.0f, s.debt) + (1.0f - global_step));
    ++s.changes;
  }

  s.state = state;
  s.sub   = sub;

  if (s.debt > 0.001f && global_step > 0.0f && global_step < 0.95f)
  {
    // Next frame: progress max (0, step - debt), assuming the same frame time
    const float factor  = std::max (0.0f, 1.0f - s.debt / global_step);

    s.base    = base;
    s.scale   = scale;
    s.written = base * std::max (0.001f, factor);
    s.holding = true;

    *scale = s.written;
  }

  else if (s.holding)
    StateTimingRelease ();
}

} // namespace


void
SK_FAR_FPSFixes_Install (uint8_t* frametime, uint8_t* ui_time)
{
  frametime_site = frametime;
  ui_frame_time  = ui_time;

  InstallRateFixes ();

  installed = true;
}

// This frame's step as the fixes read it (rate->step with the fixes on)
float
SK_FAR_FPSFixes_WorldStep (void)
{
  return std::clamp (FrameStepNow (), 0.01f, 4.0f);
}

// What this thread runs next also makes up for this many 60 FPS frames (entity_rate.cpp); 0: no more
void
SK_FAR_FPSFixes_SetExtraStep (float frames)
{
  // The slot's low half is only read right after it is written
  if (rate_tls.on)
    TlsSetValue (rate_tls.slot [1], reinterpret_cast <void *> (static_cast <uintptr_t> (std::bit_cast <uint32_t> (frames)) << 32));
}

// FAR.Debug cloth [on|off]: what it ran since the last time asked; off: the game's own calls
std::string
SK_FAR_FPSFixes_ClothCommand (const std::string& what)
{
  auto& s = cloth_stats;

  if (what == "on" || what == "off")
    s.off = what == "off";

  const int64_t  now     = SK_QueryPerf ().QuadPart;
  const uint32_t frame   = cloth_frame;
  const double   seconds = s.since != 0 ? static_cast <double> (now - s.since) / static_cast <double> (SK_PerfFreq) : 0.0;
  const double   frames  = std::max (1.0, static_cast <double> (frame - s.frame));
  const uint64_t steps   = s.steps.exchange (0),
                 shown   = s.shown.exchange (0),
                 plain   = s.plain.exchange (0),
                 ticks   = s.ticks.exchange (0);
  size_t         known   = 0;

  AcquireSRWLockShared (&cloths.lock);
  known = cloths.runs.size ();
  ReleaseSRWLockShared (&cloths.lock);

  s.since = now;
  s.frame = frame;

  if (seconds <= 0.0)
    return std::format ("cloth: {}, counting from now", s.off ? "off" : "on");

  return std::format ("cloth: {}, {} known; {:.1f} s at {:.0f} FPS; per frame {:.2f} steps, {:.2f} shown between steps, "
                      "{:.2f} of the game's own, {:.1f} us",
    s.off ? "off" : "on", known, seconds, frames / seconds, steps / frames, shown / frames, plain / frames,
      static_cast <double> (ticks) * 1.0e6 / static_cast <double> (SK_PerfFreq) / frames);
}

bool
SK_FAR_FPSFixes_Available (void)
{
  return installed && rate != nullptr && rate_groups > 0;
}

void
SK_FAR_FPSFixes_Enable (bool enable)
{
  rate_wanted = enable;

  if (rate != nullptr)
    rate->enabled = enable ? 1 : 0;
}

// Two of the fixes for a soft-lock can go off on their own: a test of scenes that does not find those
//   soft-locks then is not worth much (scene_runner.cpp).  "all": as with the setting off
bool
SK_FAR_FPSFixes_TestOff (const std::string& fix, bool off)
{
  if (fix == "sceneends")
    scene_ends_off = off;

  else if (fix == "routeends" && rate != nullptr)
    rate->off_routeends = off ? 1 : 0;

  else if (fix == "all" && rate != nullptr)
    rate->enabled = rate_wanted && ! off ? 1 : 0;

  else
    return false;

  return true;
}

std::string
SK_FAR_FPSFixes_Summary (void)
{
  std::string summary;

  for ( auto* group : { &rate_hacking,   &rate_hackpath, &rate_hackfire, &rate_shipgun, &rate_flyergun, &rate_hackspin, &rate_plship, &rate_shippush, &rate_hackpush, &rate_hackhoming, &rate_hackease, &rate_pushapart, &rate_camramp, &rate_water,  &rate_flyers, &rate_bossgun, &rate_em4laser, &rate_empcore, &rate_corestream, &rate_podburst, &rate_podgun, &rate_podprogs, &rate_tankturn,
                        &rate_heal,      &rate_bipedspin, &rate_tankmove, &rate_lobbed, &rate_shellbrake, &rate_lunge, &rate_stagelight, &rate_pleases, &rate_podeases,  &rate_podglides, &rate_enemyeases, &rate_npceases, &rate_hapeases, &rate_blockease, &rate_cameases, &rate_uieases, &rate_shotline, &rate_bulletpath, &rate_cloth, &rate_sway2, &rate_flypoint, &rate_flypush, &rate_airpull, &rate_gravity, &rate_placed, &rate_multitier, &rate_redgirls, &rate_engelsaim, &rate_shock, &rate_bosstimers, &rate_hackprog, &rate_holdend, &rate_eveheal, &rate_elevwait, &rate_handstay, &rate_looks, &rate_plsteps, &rate_ensteps, &rate_camsteps,
                        &rate_em2000, &rate_dropgate, &rate_adampull, &rate_fxcache, &rate_slowmo, &rate_slowend, &rate_shell, &rate_camsway, &rate_cannonseat, &rate_camsnap, &rate_turnsnap, &rate_crossfade, &rate_shmup,
                        &rate_route,     &rate_laser,  &rate_beam,   &rate_sway,   &rate_stgturn, &rate_stgslide, &rate_angleease, &rate_fxlist,
                        &rate_stop,      &rate_chase,
                        &rate_routemove, &rate_facing, &rate_rumble, &rate_sleep, &rate_signals, &rate_triggers, &rate_sceneends, &rate_routeends, &rate_inputbuf, &rate_rootblend, &rate_dodgeend, &rate_countdown, &rate_steplock, &rate_airhover, &rate_airmove, &rate_flymove, &rate_platpush, &rate_animals, &rate_animaljump, &rate_framemoves, &rate_objtimers, &rate_enemyramp, &rate_eases,
                        &rate_menulist, &rate_marquee, &rate_marqueepp, &rate_uifade, &rate_uitimers, &rate_textskip,
                        &rate_plmoves, &rate_weapontimers, &rate_worldtimers, &rate_enemymoves, &rate_scriptwaits, &rate_camtimers, &rate_systimers, &rate_menutimers, &rate_mapmode, &rate_uirotate,
                        &rate_fxdebris, &rate_fxribbons, &rate_fxbolts, &rate_fxtint, &rate_fxfades,
                        &rate_podprogs, &rate_buddyfire, &rate_enrepeats, &rate_flyrepeats, &rate_gunrepeats, &rate_flightgun, &rate_hackdown, &rate_npcattacks } )
  {
    summary += group->installed ? "  + " : "  - (not found) ";
    summary += group->name;
    summary += "\n";
  }

  return summary;
}

void
SK_FAR_FPSFixes_SetStateTiming (bool enable)
{
  state_timing = enable;
}

void
SK_FAR_FPSFixes_SetStateTimingSub (bool enable)
{
  state_timing_sub = enable;
}

std::string
SK_FAR_FPSFixes_StateTimingStatus (void)
{
  return std::format ( "player state timing {}{}: {} state changes above 60 FPS, {} frames held back, {} timers put right{}",
                         state_timing ? "on" : "off", state_timing_sub ? " (with sub-states)" : "", st_timing.changes, st_timing.frames, st_timing.left,
                           st_timing.holding ? " (holding now)" : "" );
}

void
SK_FAR_FPSFixes_PressBufferTick (void)
{
  const float part = input_frame_part + InputCountdownStep ();

  input_frame_part = part - std::floor (part);
}

// Does the next update start a 60 FPS frame?  In UI time, as text also runs while the world stands still.
static void
UITick (float step)
{
  ClothTick ();

  if (rate == nullptr)
    return;

  static float    part   = 0.0f;
  static LONGLONG ticked = 0;

  const LONGLONG now = SK_QueryPerf ().QuadPart;

  if (! rate->enabled)
    step = 1.0f;

  *rate_probe_ui = static_cast <uint32_t> (std::clamp (step, rate->step_min, rate->step_max) * 65536.0f + 0.5f);

  // The game's own code at 60 FPS and below (a frame's step jitters around 1)
  if (! (step < rate->step_whole))
  {
    ticked        = now;
    part          = 0.0f;
    rate->ui_tick = 1;
    rate->tick_no = 0;
    return;
  }

  part += std::max (step, 0.0f);

  // At least every 1/10 s, should the UI time ever stand still: the game waits for some of what counts on
  //   these frames (to close, for one), and would lock up
  const bool tick = part >= 1.0f - rate->frame_eps || static_cast <double> (now - ticked) > 0.1 * static_cast <double> (SK_PerfFreq);

  if (tick)
  {
    ticked = now;
    part   = std::max (part - 1.0f, 0.0f);
  }

  rate->ui_tick = tick ? 1 : 0;

  if (tick)
    rate->tick_no = rate->tick_no == 255 ? 1 : rate->tick_no + 1;
}

static std::atomic <bool> frame_drawn = false; // Since the game's last update

void
SK_FAR_FPSFixes_UITick (void)
{
  frame_drawn = true;

  UITick (rate != nullptr && ui_frame_time != nullptr ? *reinterpret_cast <const float *> (ui_frame_time) * rate->x60
                                                      : 1.0f);
}

// The game also updates without drawing: from "Exit Game" on, it takes its world down over many
//   updates and shows none of them.  With the tick only at each drawn frame's end, it stayed what the
//     last frame left it at: above 60 FPS, that is "no" for most of them, and the map areas' countdown
//       (exe+831CCB, 10 updates) then never ended.  The game waits for it, so it never closed.
//
//   These updates tick by the clock.
void
SK_FAR_FPSFixes_UpdateTick (void)
{
  static LONGLONG last = 0;

  const LONGLONG now     = SK_QueryPerf ().QuadPart;
  const double   seconds = static_cast <double> (now - last) / static_cast <double> (SK_PerfFreq);

  last = now;

  if (frame_drawn.exchange (false))
    return;

  SK_FAR_FPSFixes_PressBufferTick ();

  UITick (static_cast <float> (std::clamp (seconds * 60.0, 0.0, 1.0)));
}

void
SK_FAR_FPSFixes_StateTimingTick (void)
{
  // Asked every frame, as it says whether the player's input update ran since the last one
  auto* player = static_cast <uint8_t *> (SK_FAR_Game_PlayerThisFrame ());

  const auto& g = SK_FAR_Game_Globals ();

  const bool gameplay =
    g.ready && g.pause_phase != nullptr && *g.pause_phase == 1 &&
               g.timer       != nullptr && g.timer_get   != nullptr;

  if ((! state_timing) || (! gameplay) || player == nullptr)
  {
    if (st_timing.holding)
      StateTimingRelease ();

    st_timing.player = nullptr;
    return;
  }

  __try
  {
    // (Nor for Pascal, whom the player walks a short way near the end: an NPC, not made of these states)
    if (*reinterpret_cast <uint32_t *> (player + 0x5B8) >= 0x11000 || SK_FAR_EntityRate_PlayerFlies (player))
    {
      StateTimingRelease ();

      st_timing.player = nullptr;
    }

    else
      StateTimingStep (player, g.timer_get (g.timer));
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    StateTimingRelease ();

    st_timing.player = nullptr;
  }
}

// FAR unloads: the player gets their speed back
void
SK_FAR_FPSFixes_StateTimingShutdown (void)
{
  if (st_timing.holding)
    StateTimingRelease ();
}

bool
SK_FAR_FPSFixes_SetSignalSink (SK_FAR_SignalSink_pfn sink)
{
  signal_sink.store (sink);

  return signals.ready;
}

// A fiber's call depth, 0 once it has returned (mrb_context ci == cibase, at RFiber+18h -> +20h / +28h),
//   -1 if that cannot be read
static int
ScriptFiberDepth (uint64_t fiber)
{
  __try
  {
    auto* cxt    = *reinterpret_cast <uint8_t **> (fiber + 0x18);
    auto  ci     = cxt != nullptr ? *reinterpret_cast <uintptr_t *> (cxt + 0x20) : 0;
    auto  cibase = cxt != nullptr ? *reinterpret_cast <uintptr_t *> (cxt + 0x28) : 0;

    if (ci >= cibase && cibase != 0 && (ci - cibase) % 0x50 == 0 && (ci - cibase) < 0x50 * 4096)
      return static_cast <int> ((ci - cibase) / 0x50);
  }
  __except (EXCEPTION_EXECUTE_HANDLER)
  {
  }

  return -1;
}

size_t
SK_FAR_FPSFixes_ScriptTriggers (SK_FAR_ScriptTrigger* out, size_t max)
{
  if (triggers.managers == nullptr || out == nullptr)
    return 0;

  size_t n = 0;

  // The game changes these lists on its own; a torn read only costs one sample
  __try
  {
    int m = 0;

    for ( uint8_t* mgr = *triggers.managers;
                   mgr != nullptr && m < 64 && n < max;
                   mgr = *reinterpret_cast <uint8_t **> (mgr + ScriptMgrNext), ++m )
    {
      auto*        objs  = *reinterpret_cast <uint8_t ***> (mgr + ScriptMgrTriggers);
      const size_t count = *reinterpret_cast <size_t    *> (mgr + ScriptMgrTriggers + 8);

      for (size_t i = 0; objs != nullptr && i < count && i < 4096 && n < max; ++i)
      {
        uint8_t* t = objs [i];

        if (t == nullptr)
          continue;

        auto& s = out [n++];

        s.trigger = reinterpret_cast <uintptr_t> (t);
        s.manager = m;
        s.script  = reinterpret_cast <uintptr_t> (mgr);
        s.kind    = *reinterpret_cast <uint32_t *> (t);
        s.done    = t [TriggerDone] != 0;
        s.fiber   = TriggerHandler (t);
        s.busy    = s.fiber != 0;
        s.event   = *reinterpret_cast <uint32_t *> (t + TriggerCond);
        s.sender  = *reinterpret_cast <uint32_t *> (t + TriggerKey + 8);

        if (auto* state = *reinterpret_cast <uint8_t **> (t + TriggerState); state != nullptr)
          s.state = *reinterpret_cast <uint32_t *> (state + 0x20);

        // A list of senders: { vtable, hash, ... } of 18h bytes each
        if (auto* senders = *reinterpret_cast <uint8_t **> (t + TriggerSenders); senders != nullptr)
        {
          auto* first = *reinterpret_cast <uint8_t **> (senders + 0x08);

          s.sender = first != nullptr && *reinterpret_cast <size_t *> (senders + 0x10) != 0
                   ? *reinterpret_cast <uint32_t *> (first + 8) : 0;
        }

        // The slot (an mrb_value) keeps the handler's fiber after it returns, so a set
        //   slot does not mean running.  A fiber whose call stack is back at its base
        //     has finished.
        s.depth = s.fiber != 0 ? ScriptFiberDepth (s.fiber) : -1;

        if (s.depth >= 0)
          s.busy = s.depth > 0;

        strncpy_s (s.name, TriggerName (t), _TRUNCATE);

        s.when [0] = '\0';

        auto**       when  = *reinterpret_cast <uint8_t ***> (t + TriggerWhen);
        const size_t whens = *reinterpret_cast <size_t    *> (t + TriggerWhen + 8);

        for (size_t w = 0; when != nullptr && w < whens && w < 8; ++w)
        {
          const char* name = when [w] != nullptr ? *reinterpret_cast <const char **> (when [w] + 0x28) : nullptr;

          if (name == nullptr || strnlen (name, 64) >= 64)
            continue;

          if (s.when [0] != '\0')
            strncat_s (s.when, " ", _TRUNCATE);

          strncat_s (s.when, name, _TRUNCATE);
        }
      }
    }
  }
  __except (EXCEPTION_EXECUTE_HANDLER)
  {
  }

  return n;
}


//////////////////////////////////////////////////////////////////////////////
// FAR.Debug ratefix: what the fixes of InstallRateFixes's list do in the game (rate_probe_site_s)
//////////////////////////////////////////////////////////////////////////////
namespace
{
  struct rate_probe_stats_s
  {
    uint64_t frames   = 0,   // with calls
             gaps     = 0,   // without, between two with (up to 3 in a row)
             calls    = 0,
             steps    = 0,   // x 65536
             most     = 0;   // calls in one frame
    double   secs     = 0.0, // the frames with calls
             gap_secs = 0.0, // the gaps
             frame_steps = 0.0; // each frame's mean step (60 FPS frames), added up: a frame counts once, however
                                //   many calls it had.  (By the calls, the slow frames, which have more of them when
                                //     there are more enemies, weigh more: 1.13x at a 96-120 FPS "120", 0.95x elsewhere)
    std::vector <float> runs;   // seconds of each run of frames in a row with calls: how long a timer took
  };

  struct rate_probe_track_s
  {
    int64_t  calls     = 0,  // the counters as last read
             steps     = 0;
    int      zeros     = 0;  // frames without a call since the last with
    double   zero_secs = 0.0;
    bool     seen      = false;
    double   still      = 0.0, // seconds that it ran while the world stood still (step at its least, 0.01),
             still_now  = 0.0, //   in menus and loads too: a wait on the world's step would hang there
             still_most = 0.0; //     (this one's time so far, and the longest)
    double   run       = 0.0;  // seconds of the run it is in, 0: in none
    int      run_fps   = 0;
    std::map <int, rate_probe_stats_s> by_rate;
  };

  struct
  {
    bool                                          on   = false;
    bool                                          all  = false; // menus and loads too
    int64_t                                       last = 0;
    double                                        freq = 0.0;
    double                                        prev = 0.0; // the frame before: its length is this frame's step
    std::vector <rate_probe_track_s>              sites;
    std::map <int, std::pair <uint64_t, double>>  frames; // by rate: frames counted, their seconds
  } rate_probe;

  constexpr int    rate_probe_max_gap  = 3;
  constexpr size_t rate_probe_max_runs = 200; // kept for each place and rate

  void
  RateProbeToggle (bool on)
  {
    for (auto& p : rate_probe_sites)
    {
      const auto v = static_cast <SHORT> (on ? 0x9066 : 0xEB | (p.skip << 8));

      InterlockedExchange16 (reinterpret_cast <volatile SHORT *> (p.toggle), v);
    }

    if (! rate_probe_sites.empty ())
      FlushInstructionCache (GetCurrentProcess (), nullptr, 0);
  }

  void
  RateProbeReset (void)
  {
    rate_probe.sites.assign (rate_probe_sites.size (), { });
    rate_probe.frames.clear ();
    rate_probe.last = 0;
    rate_probe.prev = 0.0;

    for (size_t i = 0; i < rate_probe_sites.size (); ++i)
    {
      rate_probe.sites [i].calls = rate_probe_sites [i].count [0];
      rate_probe.sites [i].steps = rate_probe_sites [i].count [1];
    }
  }

  const char*
  RateKindName (int kind)
  {
    static const char* names [] = { "step", "share", "keep", "grow", "reg keep", "vector add", "vector copy", "ease call",
                                    "before (0)", "before (1)", "before (8)", "after (0)", "after (2)", "past zero", "reload", "reload", "reload", "reload",
                                    "share + step",
                                    "real step", "load + step", "tick", "tick (cmp)", "tick (lea)", "tick (ms)",
                                    "moved (sq)", "moved", "per move", "stairs", "kept time", "unscaled", "step (double)", "tick (far)", "turn sound", "real share" };

    static_assert (std::size (names) == rate_real_share + 1, "a name for each rate_kind_e, in its order");

    return kind >= 0 && kind < static_cast <int> (std::size (names)) ? names [kind] : "?";
  }

  // 60 FPS frames' worth of steps a second, for each thing moved (the calls in a frame with any)
  double
  RateProbeRate (const rate_probe_stats_s& s)
  {
    const double secs = s.secs + s.gap_secs;

    if (s.frames == 0 || s.calls == 0 || secs <= 0.0)
      return 0.0;

    return s.frame_steps / secs;
  }

  std::string
  RateProbeName (int fps)
  {
    return fps > 0 ? std::format ("{} FPS", fps) : std::string ("no limit");
  }

  // The report: logs\far_ratefix.txt, and one line back
  std::string
  RateProbeReport (void)
  {
    if (rate_probe.sites.size () != rate_probe_sites.size ())
      return "FAR.Debug ratefix: nothing counted yet (ratefix on)";

    constexpr uint64_t enough = 30; // frames with calls, for a rate

    const auto base = reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr));

    std::string text, lines;

    text += "FAR.Debug ratefix: the frame-rate fixes of the list in fps_fixes.cpp (InstallRateFixes), as the game ran them\n";
    text += "  rate = 60 FPS frames' worth of steps a second for each thing moved (should be 60 and the same at every frame rate),\n";
    text += "  n = calls in a frame with any, step = mean step of a frame's calls, over the frames (expected: 60 x the frame\n";
    text += "  time), gaps = frames without a call between frames with (up to 3), as a share of all such frames.  Each frame\n";
    text += "  counts once, however many calls it had: slow frames often have more.  Only frames outside menus and loads\n";
    text += "  (unless 'ratefix on all'), and while the scene runner runs, only those of the scenes it plays.\n";
    text += "  runs = how many seconds it ran each time, without a frame between: how long a timer took.\n\n";

    text += "Frames counted:";

    for (const auto& [fps, f] : rate_probe.frames)
      text += std::format ("  {} {} ({:.0f} s)", RateProbeName (fps), f.first, f.second);

    text += "\n\n";

    int same = 0, differs = 0, one = 0, none = 0, off = 0;

    std::map <const rate_group_s*, std::array <int, 5>> groups;
    std::vector <const rate_group_s*>                    order;

    for (size_t i = 0; i < rate_probe_sites.size (); ++i)
    {
      const auto& p = rate_probe_sites [i];
      const auto& t = rate_probe.sites [i];

      if (! groups.contains (p.group))
      {
        groups [p.group] = { };
        order.push_back (p.group);
      }

      auto& g = groups [p.group];

      std::string verdict;

      std::vector <std::pair <int, double>> rates; // with enough frames

      for (const auto& [fps, s] : t.by_rate)
        if (s.frames >= enough)
          rates.push_back ({ fps, RateProbeRate (s) });

      bool any = false;

      for (const auto& [fps, s] : t.by_rate)
        any = any || s.calls != 0;

      if (! p.group->installed)
      {
        verdict = "not installed";
        ++off; ++g [4];
      }

      else if (rates.size () >= 2)
      {
        double lo = rates [0].second, hi = rates [0].second;

        for (const auto& [fps, r] : rates)
        {
          lo = std::min (lo, r);
          hi = std::max (hi, r);
        }

        if (lo > 0.0 && hi / lo <= 1.10)
        {
          verdict = "same rate";
          ++same; ++g [0];
        }

        else
        {
          verdict = std::format ("DIFFERS ({:.2f}x)", lo > 0.0 ? hi / lo : 0.0);
          ++differs; ++g [1];
        }
      }

      else if (any)
      {
        verdict = "reached at one rate only";
        ++one; ++g [2];
      }

      else
      {
        verdict = "not reached";
        ++none; ++g [3];
      }

      lines += std::format ("{:<52} exe+{:06X} {:<11} {}\n", p.group->name,
                              reinterpret_cast <uintptr_t> (p.site) - base, RateKindName (p.kind), verdict);

      for (const auto& [fps, s] : t.by_rate)
      {
        if (s.calls == 0)
          continue;

        const double expect = s.frames != 0 ? 60.0 * s.secs / static_cast <double> (s.frames) : 0.0;

        lines += std::format ("    {:>9}: rate {:6.1f}  n {:6.2f} (most {})  step {:.3f} (expected {:.3f})  gaps {:4.1f} %  {} frames\n",
                                RateProbeName (fps), RateProbeRate (s),
                                static_cast <double> (s.calls) / static_cast <double> (std::max <uint64_t> (1, s.frames)), s.most,
                                s.frame_steps / static_cast <double> (s.frames), expect,
                                100.0 * static_cast <double> (s.gaps) / static_cast <double> (s.frames + s.gaps), s.frames);

        if (rate_probe.all && ! s.runs.empty ())
        {
          std::string list;

          for (const float secs : s.runs)
            list += std::format (" {:.3f}", secs);

          lines += std::format ("               {} runs:{}\n", s.runs.size (), list);
        }
      }
    }

    text += std::format ("{} places: {} at the same rate at every frame rate, {} differ, {} reached at one rate only, {} not reached, {} not installed\n\n",
                           rate_probe_sites.size (), same, differs, one, none, off);

    text += "By fix: same / differ / one rate only / not reached / not installed\n";

    for (const auto* g : order)
    {
      const auto& c = groups [g];
      text += std::format ("  {:<52} {} / {} / {} / {} / {}\n", g->name, c [0], c [1], c [2], c [3], c [4]);
    }

    text += "\nPlaces on the world's clock that ran while it stood still (menus and loads too): seconds in all, the longest\n";

    for (size_t i = 0; i < rate_probe_sites.size (); ++i)
    {
      const auto& p = rate_probe_sites [i];
      const auto& t = rate_probe.sites [i];

      if (t.still > 0.0 && p.kind != rate_real && p.kind != rate_tick && p.kind != rate_tick_cmp && p.kind != rate_tick_lea && p.kind != rate_tick_ms)
        text += std::format ("  exe+{:06X} {:<11} {:7.1f} {:7.1f}  {}\n", reinterpret_cast <uintptr_t> (p.site) - base, RateKindName (p.kind),
                               t.still, t.still_most, p.group->name);
    }

    text += "\n" + lines;

    const std::wstring dir = std::wstring (SK_GetConfigPath ()) + LR"(logs\)";

    if (FILE* txt = _wfsopen ((dir + L"far_ratefix.txt").c_str (), L"w", _SH_DENYWR))
    {
      fputs  (text.c_str (), txt);
      fclose (txt);
    }

    return std::format ("FAR.Debug ratefix: {} places, {} same rate, {} DIFFER, {} one rate only, {} not reached, {} not installed (logs\\far_ratefix.txt)",
                          rate_probe_sites.size (), same, differs, one, none, off);
  }
}

// Once a frame (game.cpp)
void
SK_FAR_RateProbe_EndFrame (void)
{
  if (! rate_probe.on)
    return;

  LARGE_INTEGER now;
  QueryPerformanceCounter (&now);

  const double dt = rate_probe.last != 0 ? static_cast <double> (now.QuadPart - rate_probe.last) / rate_probe.freq : 0.0;

  rate_probe.last = now.QuadPart;

  // The game measures a frame's length when the next one starts, so the steps of this frame are those of
  //   the one before, and it gives out 2 of them (1/30 s) at most.  (With this frame's own length, the
  //     hitches of a load made places that run just after them look up to 1.9x too fast.)
  const double prev  = rate_probe.prev;
  const double given = std::min (prev, 1.0 / 30.0);

  rate_probe.prev = dt;

  const bool counted = dt > 0.0 && dt < 0.25 && prev > 0.0 && prev < 0.25 && (rate_probe.all ||
                       (! game_state.isLoading () && ! game_state.isInMenu ())) &&
                       ! SK_FAR_SceneRunner_Between ();
  const int  fps     = static_cast <int> (std::lround (static_cast <float> (::__target_fps)));

  // An effect's fade has a way of its own for a step of exactly 1.0, past the fixed place: no gap
  const bool whole = std::abs (SK_FAR_FPSFixes_WorldStep () - 1.0f) <= 1.2e-7f;

  if (counted)
  {
    auto& f = rate_probe.frames [fps];

    f.first  += 1;
    f.second += dt;
  }

  for (size_t i = 0; i < rate_probe_sites.size (); ++i)
  {
    const auto& p = rate_probe_sites [i];
    auto&       t = rate_probe.sites [i];

    const int64_t calls = p.count [0],
                  steps = p.count [1];

    const int64_t dc = calls - t.calls,
                  ds = steps - t.steps;

    t.calls = calls;
    t.steps = steps;

    if (dc > 0)
    {
      t.still_now  = ds <= dc * 1311 ? t.still_now + dt : 0.0; // a step of 0.02
      t.still     += ds <= dc * 1311 ? dt               : 0.0;
      t.still_most = std::max (t.still_most, t.still_now);
    }

    if (dc > 0)
    {
      if (t.run == 0.0)
        t.run_fps = fps;

      t.run += dt;
    }

    else if (t.run > 0.0)
    {
      auto& runs = t.by_rate [t.run_fps].runs;

      if (runs.size () < rate_probe_max_runs)
        runs.push_back (static_cast <float> (t.run));

      t.run = 0.0;
    }

    if (! counted)
    {
      t.seen      = false;
      t.zeros     = 0;
      t.zero_secs = 0.0;
      continue;
    }

    if (dc > 0)
    {
      auto& s = t.by_rate [fps];

      s.frames += 1;
      s.calls  += static_cast <uint64_t> (dc);
      s.steps  += static_cast <uint64_t> (ds);
      s.secs   += given;
      s.frame_steps += static_cast <double> (ds) / 65536.0 / static_cast <double> (dc);
      s.most    = std::max (s.most, static_cast <uint64_t> (dc));

      if (t.seen && t.zeros > 0)
      {
        s.gaps     += static_cast <uint64_t> (t.zeros);
        s.gap_secs += t.zero_secs;
      }

      t.seen      = true;
      t.zeros     = 0;
      t.zero_secs = 0.0;
    }

    else if (t.seen && ! (whole && p.group == &rate_fxfades))
    {
      t.zeros     += 1;
      t.zero_secs += given;

      if (t.zeros > rate_probe_max_gap)
      {
        t.seen      = false;
        t.zeros     = 0;
        t.zero_secs = 0.0;
      }
    }
  }
}

// FAR.Debug ratefix on [all]|off|reset|report
std::string
SK_FAR_RateProbe_Command (const std::string& what)
{
  // (Counting from a list that still grows writes past the end of what it was made for)
  if (! rate_probe_ready)
    return "FAR.Debug ratefix: the frame-rate fixes are not installed (or not yet, right after FAR loads)";

  if (what == "on" || what == "on all")
  {
    rate_probe.all = what == "on all";

    if (rate_probe.freq == 0.0)
    {
      LARGE_INTEGER f;
      QueryPerformanceFrequency (&f);
      rate_probe.freq = static_cast <double> (f.QuadPart);
    }

    RateProbeReset ();
    RateProbeToggle (true);
    rate_probe.on = true;

    return std::format ("FAR.Debug ratefix: counting {} places{}; 'ratefix report' writes logs\\far_ratefix.txt", rate_probe_sites.size (),
                          rate_probe.all ? ", in menus and loads too" : "");
  }

  if (what == "off")
  {
    RateProbeToggle (false);
    rate_probe.on = false;

    return RateProbeReport ();
  }

  if (what == "reset")
  {
    RateProbeReset ();
    return "FAR.Debug ratefix: counts cleared";
  }

  if (what == "report" || what.empty ())
    return RateProbeReport ();

  return "FAR.Debug ratefix on [all]|off|reset|report";
}

// FAR is unloading: the stubs stay in the game, but without the counting
void
SK_FAR_RateProbe_Shutdown (void)
{
  if (rate_probe.on)
  {
    RateProbeToggle (false);
    rate_probe.on = false;
  }
}
