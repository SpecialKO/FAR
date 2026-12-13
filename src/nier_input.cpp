// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++, C#, and Java: https://pvs-studio.com
//
// Copyright 2026  Special K contributors
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to
// deal in the Software without restriction, including without limitation the
// rights to use, copy, modify, merge, publish, distribute, sub license, and/or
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
// NieR:Automata - Keyboard & Mouse input fixes (part of the FAR plug-in)
//
//  * Dedicated, rebindable Dodge key (and optionally no double-tap dodge)
//  * (Disabled) Rebindable Self-Destruct key: the game already binds it on the keyboard as
//      "B-Mode" (B by default, rebindable in its own key bindings)
//  * Rebindable Taunt key (A2), and optionally no Hold-Light-Attack taunt
//  * Rebindable Next / Previous Pod program keys (the game's own need Alt)
//  * Optionally no Pod fire from Left + Right mouse button
//  * Optionally no Reset Camera or auto-run from the middle mouse button
//  * The mouse cursor appears in the middle of the window when menus show it
//  * A software mouse cursor: the game's own dart, drawn by Special K's overlay
//  * Optionally a custom mouse cursor (.cur / .ani) in place of the Windows arrow
//  * Raw-input style mouse camera (no clamp, no deadzone, no smoothing
//      artifacts on fast flicks) with a sensitivity slider
//  * Mouse 3, 4 and 5 can be bound in the game's own key bindings menu
//
// All code patches are installed once at start-up. Every patch branches into
//   a stub that checks a flag, so toggling a setting only changes data, and
//     with every setting off the stubs behave exactly like the original code.
//

#include <SpecialK/stdafx.h>

#include "nier.h"

extern SK_LazyGlobal <sk::ParameterFactory> far_factory;
extern iSK_INI*                             far_prefs;

#define NIER_INPUT_SECTION L"FAR.Input"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"NieR Input"
#endif

// (__target_fps: Special K's frame rate limit, through the plug-in API)

namespace
{

//////////////////////////////////////////////////////////////////////////////
// Tiny x86-64 code emitter for the stubs
//////////////////////////////////////////////////////////////////////////////
struct emitter_s
{
  uint8_t* p = nullptr;

  void bytes (std::initializer_list <uint8_t> list)
  {
    for (auto b : list)
      *p++ = b;
  }

  void i32 (int64_t v)
  {
    SK_ReleaseAssert (v >= INT32_MIN && v <= INT32_MAX);

    const auto v32 =
      static_cast <int32_t> (v);

    memcpy (p, &v32, 4);
            p +=      4;
  }

  // rel32 to an absolute target, measured from the end of this rel32
  void rel32 (const volatile void* target)
  {
    i32 ( reinterpret_cast <intptr_t> (target) -
         (reinterpret_cast <intptr_t> (p) + 4) );
  }

  // RIP-relative disp32; trailing = bytes of immediate following the disp32
  void rip (const volatile void* target, int trailing = 0)
  {
    i32 ( reinterpret_cast <intptr_t> (target) -
         (reinterpret_cast <intptr_t> (p) + 4 + trailing) );
  }

  void jmp  (const void* target)              { bytes ({ 0xE9 });             rel32 (target); }
  void call (const void* target)              { bytes ({ 0xE8 });             rel32 (target); }
  void jcc  (uint8_t cc, const void* target)  { bytes ({ 0x0F, static_cast <uint8_t> (0x80 | cc) }); rel32 (target); }

  // Forward short jump, bound later
  uint8_t* jcc8 (uint8_t cc)
  {
    bytes ({ static_cast <uint8_t> (0x70 | cc), 0x00 });
    return p - 1;
  }

  // Forward near jump, bound later
  uint8_t* jcc32 (uint8_t cc)
  {
    bytes ({ 0x0F, static_cast <uint8_t> (0x80 | cc) });
    i32   (0);
    return p - 4;
  }

  // Forward near jmp, bound later with bind32
  uint8_t* jmp32 (void)
  {
    bytes ({ 0xE9 });
    i32   (0);
    return p - 4;
  }

  void bind8 (uint8_t* at)
  {
    const intptr_t d = p - (at + 1);
    SK_ReleaseAssert (d >= INT8_MIN && d <= INT8_MAX);
    *at = static_cast <uint8_t> (static_cast <int8_t> (d));
  }

  void bind32 (uint8_t* at)
  {
    const auto d =
      static_cast <int32_t> (p - (at + 4));

    memcpy (at, &d, 4);
  }

  // cmp byte ptr [rip+x], 0
  void cmp_byte0 (const volatile void* x) { bytes ({ 0x80, 0x3D }); rip (x, 1); bytes ({ 0x00 }); }
  // mov byte ptr [rip+x], 0
  void clr_byte  (const volatile void* x) { bytes ({ 0xC6, 0x05 }); rip (x, 1); bytes ({ 0x00 }); }
};

constexpr uint8_t cc_b  = 0x2;
constexpr uint8_t cc_e  = 0x4;
constexpr uint8_t cc_ne = 0x5;
constexpr uint8_t cc_be = 0x6;
constexpr uint8_t cc_le = 0xE;
constexpr uint8_t cc_g  = 0xF;

//////////////////////////////////////////////////////////////////////////////
// Shared data, read by the stubs (lives in the near-allocated cave)
//////////////////////////////////////////////////////////////////////////////
struct alignas (16) cave_data_s
{
  float    camera_prev [4];        // desired eye - desired look-at, last frame
  uint32_t sign_mask   [4];        // 0x80000000 x4
  float    mouse_scale;            // 100 * sensitivity
  float    deadzone;               // 200 (the game's camera stick deadzone)
  void*    client_rect_fn;         // GetClientRect, called through by the cursor lock fix

  volatile uint8_t dodge_held;     // Dodge key held
  volatile uint8_t no_double_tap;  // Disable double-tap dodge
  volatile uint8_t sd_held;        // Self-Destruct key held            (unused: see site_suicide)
  volatile uint8_t sd_prev;        // Self-Destruct key held last frame (unused: see site_suicide)
  volatile uint8_t camera_fix;     // Raw-input mouse camera
  volatile uint8_t mouse_moved;    // Mouse moved this frame (set by input, consumed by camera)
  volatile uint8_t mouse_bind;     // Mouse 3/4/5 bindable in the game's key bindings
  volatile uint8_t menu_repeat;    // Menu key repeat follows the game's time step
  float    min_frame_time;         // Smallest frame time factor the mouse stub divides by
  float    min_sensitivity;        // Smallest game sensitivity the mouse stub divides by
  volatile uint8_t debug_menu;     // Debug menu key pressed this frame (set by input, consumed by the opener)
  volatile uint8_t fast_screens;   // Loading screens play their animations faster
  volatile uint8_t pause_menu;     // Pause menu key armed (set by input, consumed by the pause decision)
  volatile uint8_t hack_aim;       // Hacking: 0 = the game's aim, 1 = virtual stick, 2 = the mouse cursor
  volatile uint8_t hack_live;      // Hacking: frames left since the ship's aim last ran (set by the ship, used by input)
  volatile uint8_t hack_ok;        // Hacking: hack_angle is the cursor's, use it
  volatile uint8_t hack_lock;      // Hacking: frames left to lock and hide the cursor (set by the ship, used by the lock)
  uint8_t  pad2        [1];
  float    hack_angle;             // Hacking: yaw from the ship to the cursor on the floor
  float    hack_one;               // Hacking: aim length handed to the game (1.0)
  uint8_t  pad3        [4];
  void*    hack_input;             // Hacking: the ship's input (set by the ship, used by input)

  volatile uint8_t pod_aim;        // Pod (side views): aim at the mouse cursor
  volatile uint8_t pod_live;       // Pod: frames left since the player's Pod aim last ran (set by the Pod, used by input)
  volatile uint8_t pod_ok;         // Pod: pod_angle is the cursor's, use it
  volatile uint8_t pod_lock;       // Pod: frames left to leave the cursor unlocked (set by the Pod, used by the lock)
  float    pod_angle;              // Pod: yaw from the Pod to the cursor
  float    pod_len;                // Pod: aim length handed to the game (above its 300 threshold)
  volatile uint8_t pod_use;        // Pod: this frame's aim length is ours, the angle stubs hand over the cursor's
  uint8_t  pad4        [3];
  void*    pod_input;              // Pod: the player's input (the one the mouse moves, set by input)
  void*    pod_obj;                // Pod: the player's Pod (its position at +50h, set by the Pod)
  float    pod_screen;             // Pod: screen angle from the Pod to the cursor (0 up, +pi/2 left)
  uint8_t  pad5        [12];       // (144 bytes total)
};

static_assert (sizeof (cave_data_s) == 144);

struct patch_site_s
{
  const char* name;
  const char* pattern; // hex bytes, ?? = wildcard
  ptrdiff_t   offset;  // patch address relative to match
  uint8_t*    addr     = nullptr;
};

// Five cmp [r10+n],1 | jg dodge, then the "no dodge" path. The jumps' lengths differ between
//   builds (NieRAutomataCompat.exe keeps 0 in r14d instead of ebp), see BuildDodgeStub.
patch_site_s site_dodge   { "Dodge (double-tap)",        "41 83 7A 14 01 7F ?? 41 83 7A 30 01 7F ?? 41 83 7A 4C 01 7F ?? 41 83 7A 68 01 7F ?? 41 83 BA 84 00 00 00 01 7F", 0 };
// Self-Destruct (L3 + R3 on gamepads) is already on the keyboard: the game calls it "B-Mode"
//   in its key bindings (B by default, rebindable there).  Our own Self-Destruct key is not
//   needed, so its code is kept but compiled out (#if 0) here and below.
#if 0
patch_site_s site_suicide { "Self-Destruct (L3+R3)",     "41 8B 06 25 00 90 00 00 3D 00 90 00 00 75 07 C7 04 8B 01 00 00 00 41 8B 46 04 25 00 90 00 00 3D 00 90 00 00 75 10 48 63 84 2E ?? ?? ?? ?? C7 44 83 44 01 00 00 00", 0 };
#endif
patch_site_s site_mouse   { "Mouse to camera stick",     "F3 0F 10 8B E8 00 00 00 F3 0F 59 0D ?? ?? ?? ?? 48 8B 8B C0 00 00 00 F3 0F 10 83 E4 00 00 00 F3 0F 59 05 ?? ?? ?? ?? F3 0F 5D CC F3 0F 5D C4 F3 0F 5F 0D ?? ?? ?? ?? F3 0F 5F 05 ?? ?? ?? ??", 0 };
patch_site_s site_turn    { "Camera turn clamp",         "F3 0F 5D 35 ?? ?? ?? ?? F3 44 0F 5D 0D ?? ?? ?? ?? 48 8D 4B 60 F3 0F 5F F7 F3 44 0F 5F CF", 0 };
// The camera turn's "lea rcx,[timer] | call frame time": the game multiplies the camera
//   stick by this frame time factor (1.0 at 60 FPS, 0.5 at 120 FPS), so the mouse stub
//   divides it back out to make mouse turning independent of the frame rate.
patch_site_s site_frametime { "Camera frame time",       "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 0F 28 F0 F3 41 0F 59 F2 E8", 0 };
// The camera turn's calls to the game's Horizontal and Vertical camera sensitivity
//   (settings 0-20 -> 0.1-3.0), which it multiplies the camera stick by. The mouse stub
//     calls them to divide them back out: the mouse follows only its own sensitivity.
patch_site_s site_sens    { "Camera sensitivity",        "E8 ?? ?? ?? ?? 44 0F 28 C8 48 8D 0D ?? ?? ?? ?? F3 44 0F 59 CE E8 ?? ?? ?? ?? 0F 28 F0 F3 41 0F 59 F0 E8", 0 };
// The mouse's camera stick update drops the stick unless its length is at least 300
//   (x^2 + y^2 >= 90000), and the game then reads the gamepad's. The mouse stub adds the
//     camera's 200 deadzone to a moving axis, so movements under 100 more were lost: the
//       jae over the drop becomes a jmp while the mouse camera is fixed.
patch_site_s site_threshold { "Mouse stick threshold",   "0F 2F 0D ?? ?? ?? ?? F3 0F 11 8B 74 01 00 00 73 0D C7 83 74 01 00 00 00 00 00 00 0F 57 C9", 15 };
// Hacking aim: the ship turns toward the aim's angle (the mouse first, then the gamepad), and
//   the mouse's aim is the direction of this frame's movement: it followed each frame's jitter,
//     and fell back to the idle aim when the mouse rested.  FAR aims at the cursor instead.
//  * The player input update runs the mouse's stick struct at [input + n] when the mouse is on:
//      cmp [rbx+724h],0 | je | lea rcx,[rbx+n] | ... | call (the mouse update)
patch_site_s site_mouseinput { "Mouse stick struct",      "83 BB 24 07 00 00 00 74 ?? 48 8D 8B ?? ?? ?? ?? 0F 28 DF 0F 28 D6 48 8B D6 E8", 9 };
//  * The hacking ship's aim reads the angle and length from its input:
//      lea rcx,[rdi+input] | call angle | movaps xmm6,xmm0 | lea rcx,[rdi+input] | call length | ucomiss xmm0,xmm8
patch_site_s site_hackaim  { "Hacking ship aim",          "48 8D 8F ?? ?? ?? ?? E8 ?? ?? ?? ?? 0F 28 F0 48 8D 8F ?? ?? ?? ?? E8 ?? ?? ?? ?? 41 0F 2E C0", 0 };
//  * The current camera: mov rax,[camera] | mov rbx,rcx | mov edx,50h | movups xmm0,[rax] (view, then
//      projection at +40h and view * projection at +80h, row vectors)
//  * The mouse lock: once per frame the game decides whether to lock the cursor (ebx = 1: center
//      it, hide it) and hacking leaves it unlocked.  mov ecx,ebx | call set lock | test ebx,ebx | je
patch_site_s site_shmupaim { "Flight unit 360 aim",       "48 8B CB E8 ?? ?? ?? ?? 48 8B CB 41 0F 2F C3 76 ?? BE 01 00 00 00 E8 ?? ?? ?? ?? 0F 28 F0 F3 41 0F 58 F1", 0 };
// Pod aim in the 2D views (side and top-down): the Pod turns toward the right stick, the mouse's
//   stick being only this frame's movement, so its aim snapped back to 2B's facing once the mouse
//     rested.  FAR aims it at the cursor instead.
//       mov rcx,rsi | call length | movss xmm7,[300] | comiss | jbe idle | comiss xmm9,[rbx+n] | jb |
//       mov [rbx+n],r12d | mov [rbx+n],2.0 | cmp [2D flag],0 | jne 2D | cmp [rdi+n],0 | jne 2D |
//       mov rcx,rsi | call angle (a yaw) | movaps xmm1,xmm0 | jmp turn
patch_site_s site_podaim   { "Pod aim (2D views)",        "48 8B CE E8 ?? ?? ?? ?? F3 0F 10 3D ?? ?? ?? ?? 0F 2F C7 0F 86 ?? ?? ?? ?? 44 0F 2F 8B ?? ?? ?? ?? 0F 82 ?? ?? ?? ?? 44 89 A3 ?? ?? ?? ?? C7 83 ?? ?? ?? ?? 00 00 00 40 83 3D ?? ?? ?? ?? 00 75 ?? 83 BF ?? ?? ?? ?? 00 75 ?? 48 8B CE E8 ?? ?? ?? ?? 0F 28 C8 E9", 0 };
// The shots' direction in the 2D views: the player's update (rdi = the player) reads the stick again
//   each frame, and without it (length under its threshold) the shots go where 2B faces.  World yaw:
//     lea rcx,[rdi+input] | call length (+7h) | comiss xmm0,xmm6 | jbe | lea rcx,[rdi+input] | call yaw
//       (+1Ch) | ...; camera plane: ... | call length (+78h) | ... | call screen angle (+B6h)
patch_site_s site_podshot  { "Pod shot direction (2D views)", "48 8D 8F ?? ?? ?? ?? E8 ?? ?? ?? ?? 0F 2F C6 0F 86 ?? ?? ?? ?? 48 8D 8F ?? ?? ?? ?? E8 ?? ?? ?? ?? 0F 28 C8 48 8D 8D ?? ?? ?? ?? E8 ?? ?? ?? ?? 4C 8D 87 ?? ?? ?? ?? 48 8D 95 ?? ?? ?? ?? 48 8D 8D ?? ?? ?? ?? E8 ?? ?? ?? ?? 4C 8D 85 ?? ?? ?? ?? E9 ?? ?? ?? ?? 41 0F 28 D9 F3 44 0F 11 4C 24 20 0F 57 D2 48 8D 4C 24 70 0F 57 C9 E8 ?? ?? ?? ?? 48 8D 8F ?? ?? ?? ?? E8 ?? ?? ?? ?? 0F 2F C6 76 ?? 48 8D 55 C0 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 0F 57 DB F3 44 0F 11 4C 24 20 41 0F 28 D1 89 75 C4 0F 57 C9 48 8D 4D 90 E8 ?? ?? ?? ?? 48 8D 8F ?? ?? ?? ?? E8 ?? ?? ?? ?? 0F 28 D8", 0 };
patch_site_s site_hacklock { "Mouse lock decision",     "8B CB E8 ?? ?? ?? ?? 85 DB 74 ?? E8 ?? ?? ?? ?? 48 8D 54 24 20 48 8B C8 FF 15", 0 };
// The game's cursor visibility, kept next to its only ShowCursor call (not patched, read only):
//   mov r14d,[shown] | cmp ebx,r14d | je | mov ecx,ebx | call [ShowCursor] | mov [shown],ebx
patch_site_s site_cursorshow { "Cursor visibility",       "44 8B 35 ?? ?? ?? ?? 41 3B DE 74 ?? 8B CB FF 15 ?? ?? ?? ?? 89 1D", 0 };
patch_site_s site_camerap  { "Current camera",            "48 8B 05 ?? ?? ?? ?? 48 8B D9 BA 50 00 00 00 0F 10 00 0F 11 01 0F 10 48 10", 0 };
// Menu key repeat: while the same keys / buttons stay held, a counter goes up by 1 each frame
//   and the keys repeat once it passes the delay (10), then every interval (3) frames.  At 120
//     FPS menus scrolled twice as fast; the stubs add the game's time step instead (x 256).
//  * Keyboard: mov ecx,[count] | mov eax,[delay] | inc ecx | mov [count],ecx | cmp ecx,eax | jbe ...
patch_site_s site_kbrepeat  { "Keyboard key repeat",     "8B 0D ?? ?? ?? ?? 8B 05 ?? ?? ?? ?? FF C1 89 0D ?? ?? ?? ?? 3B C8 76 ?? 8B 15 ?? ?? ?? ?? 03 C2 3B C8 72 ?? 2B CA 89 0D ?? ?? ?? ?? 41 8B 40 04", 0 };
//  * Gamepad:  mov ecx,[rbx+30h] | mov eax,[delay] | inc ecx | mov [rbx+30h],ecx | cmp ecx,eax | jbe ...
patch_site_s site_padrepeat { "Gamepad button repeat",   "8B 4B 30 8B 05 ?? ?? ?? ?? FF C1 89 4B 30 3B C8 76 17 44 8B 05 ?? ?? ?? ?? 41 03 C0 3B C8 72 09 41 2B C8 89 53 2C 89 4B 30", 0 };
// The game's built-in debug menu opens from the main update when gamepad 1 holds Right Trigger
//   (0x4000) and presses Back (0x200):  test [pressed],10000200h | je | test [held],4000h | je
//     The keyboard never reaches those pad bits, so FAR's key skips both tests.
patch_site_s site_debugmenu { "Debug menu opener",       "F7 05 ?? ?? ?? ?? 00 02 00 10 74 ?? F7 05 ?? ?? ?? ?? 00 40 00 00 74 ??", 0 };
// The Arcade's list of hacking games (list mode 3) could not select its top visible row with
//   the mouse.  Before it selects the row under the cursor, the list asks whether the entry is a
//     category header (an Archives ID ending in 000), but it reads the Archives table, not its own
//       list, and by the row's place on screen: row 0 is always Archives entry 0, a header.  The
//         jne over that check becomes a jmp.  Game bug, also without FAR's mouse changes.
//   cmp edi,3 | jne select | mov edx,r14d | lea rcx,[game] | call header check | test eax,eax | jne skip
patch_site_s site_arcadehover { "Arcade list mouse hover", "83 FF 03 75 ?? 41 8B D6 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 75 ??", 3 };
// The debug menu sets TOOL_MODE (DBG bit 7) while it is open: or [DBG flags],1000000h | mov ecx,1 |
//   or [DBGRAPHIC flags],20000000h. It also sets the game's loading flag, which is not a loading screen.
patch_site_s site_toolmode  { "Debug menu open flag",    "81 0D ?? ?? ?? ?? 00 00 00 01 B9 01 00 00 00 81 0D ?? ?? ?? ?? 00 00 00 20", 0 };
const volatile uint32_t* tool_mode_flag = nullptr;

SK_FAR_GameGlobals                game_globals;              // For the debug tools
std::atomic <SK_FAR_SignalSink_pfn> signal_sink = nullptr;   // Debug tools: each frame's signals
// The pause button picks the full Pause Menu (map, items, save / load) or the Pause Screen with no
//   options. Every reason for the Pause Screen (a script's PauseMask, as in conversations; the player
//   jumping, falling or attacking; global event flags) ends at one `mov ecx,4` (4 = Pause Screen,
//   0 = Pause Menu): call [rax+350h] | test eax,eax | je | xor ecx,ecx | jmp | mov ecx,4 | sub ecx,3
patch_site_s site_pausemenu { "Pause menu decision",     "FF 90 50 03 00 00 85 C0 74 04 33 C9 EB 05 B9 04 00 00 00 83 E9 03 74 ?? C7 05 ?? ?? ?? ?? 00 00 00 00 83 F9 01 74 ?? C7 05 ?? ?? ?? ?? 02 00 00 00", 14 };
// The debug menu's FLAG TOOLS screen reads a table of { name, description, group, bit, slot }:
//   lookup by slot:  lea rax,[table+18h] | lea r9,[table+418h] | lea r15,[image] | cmp [rax],esi
//   on open / reset: two loops over the table, 16 entries per pass (cmp edi / r10d,20h | jb)
patch_site_s site_flagfind  { "Debug flag lookup",       "48 8D 05 ?? ?? ?? ?? 4C 8D 0D ?? ?? ?? ?? 4C 8D 3D ?? ?? ?? ?? 39 30 74 0D FF C1 48 83 C0 20 49 3B C1 7C", 0 };
patch_site_s site_flagsync  { "Debug flag display",      "48 8D 05 ?? ?? ?? ?? 4C 8D 1D ?? ?? ?? ?? 0F 1F 80 00 00 00 00 8B 48 E0 48 63 50 DC", 0 };
patch_site_s site_flagclear { "Debug flag reset",        "4C 8D 0D ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 44 8B D3", 0 };
patch_site_s site_camera  { "Camera smoothing",          "E8 ?? ?? ?? ?? 48 8D 97 60 01 00 00 4C 8D 87 10 01 00 00 48 8D 4D E7 E8", 0 };
patch_site_s site_pod1    { "Pod fire (held)",           "39 BB 24 07 00 00 74 13 48 8B 83 C0 01 00 00 0F 2F 70 2C", 6 };
patch_site_s site_pod2    { "Pod fire (pressed)",        "39 BB 24 07 00 00 74 11 48 8B 83 C0 01 00 00 39 78 20",    6 };
patch_site_s site_taunt   { "Hold-to-Taunt",             "0F 2F 87 B4 2A 01 00 73 30 8B 87 B8 05 00 00 2D 00 01 01 00 83 F8 01 77 20", 23 };
// Reset Camera's input getters check the middle mouse button before the action's
//   keyboard binding and the gamepad:  if (mouse active) { if (middle) return 1; }
patch_site_s site_mmb1    { "Middle mouse (pressed)",    "48 83 EC 28 83 B9 24 07 00 00 00 74 0D 48 8B 81 C0 01 00 00 83 78 3C 00 75 37", 11 };
patch_site_s site_mmb2    { "Middle mouse (held)",       "48 83 EC 28 83 B9 24 07 00 00 00 0F 57 C0 74 0D 48 8B 81 C0 01 00 00 0F 2F 40 48 72 37", 14 };
// The player input update toggles auto-run while the middle mouse button is held:
//   if (mouse.middle_held) autorun = ! autorun;   (starts only while moving)
patch_site_s site_mmbrun  { "Middle mouse (auto-run)",   "48 8B 83 C0 01 00 00 44 0F 28 44 24 20 39 68 40 74 11 39 AB 78 06 00 00", 16 };
// When the mouse locks (gameplay), the cursor's position is saved as fractions of the window
//   size, and restored when a menu unlocks it.  The saved fractions are 0, so the cursor
//   appears in the top-left corner; these two movss store them.
patch_site_s site_cursor  { "Menu cursor position",      "F3 0F 5D 05 ?? ?? ?? ?? 89 45 B7 F3 0F 11 05 ?? ?? ?? ?? 0F 57 C0 F3 0F 2A 45 BB F3 0F 5E C3 F3 41 0F 59 D8 F3 0F 5F C2 F3 0F 2C C3 F3 0F 5D 05 ?? ?? ?? ?? F3 0F 11 05 ?? ?? ?? ??", 0 };
// When the mouse locks (a menu closes), the cursor is moved to the window's center:
//   GetWindowRect (screen coordinates) | center = right - w/2, bottom - h/2 | ClientToScreen | SetCursorPos
//   The window's position is added twice, so the cursor lands outside the window (and is clamped
//   to its bottom-right corner) for a frame.  Calling GetClientRect instead makes the center right.
patch_site_s site_lockpos { "Cursor lock position",      "48 8D 54 24 20 48 8B C8 FF 15 ?? ?? ?? ?? 8B 44 24 2C 66 0F 6E C8 2B 44 24 24 0F 5B C9", 8 };
patch_site_s site_input   { "Player input update",      "48 89 5C 24 20 56 48 83 EC 50 0F 29 74 24 40 48 8B D9 48 8B 09 0F 28 F2 0F 29 7C 24 30 0F 28 FB 48 8B F2", 0 };

// Mouse buttons in the game's own key bindings menu
//
//  * Key number -> key index table: xor r9d,r9d | lea rax,[table] | lea r11,[pressed] | lea r10,[table end]
patch_site_s site_keytbl  { "Key code table",            "45 33 C9 48 8D 05 ?? ?? ?? ?? 4C 8D 1D ?? ?? ?? ?? 4C 8D 15 ?? ?? ?? ?? 0F 1F 84 00 00 00 00 00 48 63 10", 0 };
//  * Per-frame input update (mouse, keyboard and gamepad state)
patch_site_s site_keyupd  { "Input update",              "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 40 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 30 E8 ?? ?? ?? ?? 33 D2 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? BD 01 00 00 00", 0 };
//  * Message (MCD) event lookup by name hash
patch_site_s site_msgfind { "Message lookup",            "44 8B 41 20 33 C0 4C 63 49 24 44 8B D2 45 85 C0 74 38", 0 };
// A text object (rcx) takes its message file from [[obj+30h]+10h] in both of these:
//   set text slot edx (0-7) to message r8d, and set the message resource (rdx), which looks up its ids again
patch_site_s site_msgset  { "Message text set",          "48 89 5C 24 08 57 48 83 EC 20 48 8B F9 48 63 DA 48 8B 49 30 48 85 C9 74 ?? 83 FB 07 77 ?? 48 8B 49 10", 0 };
patch_site_s site_msgres  { "Message resource set",      "40 57 48 83 EC 20 48 8B F9 48 39 51 30 74 ?? 48 89 51 30 48 85 D2", 0 };

// Pod program selection (Pod A, B, C), made to step the same way everywhere
//
//  * The Shortcuts wheel calls its two step handlers the wrong way round:
//      Right selects the program to the left (A -> C -> B)
patch_site_s site_wheel1  { "Shortcuts wheel step 1",    "E8 ?? ?? ?? ?? 85 C0 0F 85 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 74 43 8B 05 ?? ?? ?? ?? 41 23 C7 74 38 48 8B 1D ?? ?? ?? ?? 48 8D 4B 40 E8 ?? ?? ?? ?? 85 C0 75 24 8D 50 18", 0 };
patch_site_s site_wheel2  { "Shortcuts wheel step 2",    "E8 ?? ?? ?? ?? 85 C0 0F 85 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 85 C0 74 43 8B 05 ?? ?? ?? ?? 41 23 C7 74 38 48 8B 1D ?? ?? ?? ?? 48 8D 4B 40 E8 ?? ?? ?? ?? 85 C0 75 24 8D 50 16", 0 };
//  * The in-game selector (bottom left): the gamepad's Right sets the "previous" input bit (0x400)
//      and Left the "next" one (0x200); the keyboard (Alt+Left / Alt+Right) is right.  The two
//      cmp [rax+1C4h] / cmp [rax+1E0h] pick which D-Pad button sets which bit.
patch_site_s site_padstep { "Gamepad Pod step",          "48 8B 83 E8 03 00 00 39 B8 ?? 01 00 00 74 0D 48 8B 83 70 06 00 00 F6 40 10 06 75 25 39 BB 20 07 00 00 74 27 39 3D ?? ?? ?? ?? 75 1F BA 0B 00 00 00", 9 };
//  * The selector's HUD slides the new program in from the left on "next": je -> jne picks the
//      other slide animation (in from the right)
patch_site_s site_podslide{ "Pod selector slide",        "48 8B B3 A0 00 00 00 48 83 C6 40 39 3D ?? ?? ?? ?? 48 8B CE 0F ?? ?? ?? ?? ?? E8", 0x15 };
//  * The selector HUD's update; its slide-in-from-the-left animation (7) also lights the right
//      arrow, and the other one (8) lights none, so the arrow is taken out of animation 7
//  * The player's input bits (rebuilt every frame from the keyboard and gamepad); "next" (0x200) and
//      "previous" (0x400) Pod program are only on Alt + the game's Left / Right keys, Alt is hard-wired
patch_site_s site_podbits { "Player input bits",         "48 89 5C 24 08 57 48 83 EC 60 33 C0 0F 29 74 24 50 48 89 81 38 07 00 00 33 FF 48 89 81 40 07 00 00", 0 };
//  * While the selector is shown, a key that is neither Alt nor bound to one of its actions hides it
//      at once; the Pod program keys are made to count as its own keys
patch_site_s site_podhide { "Pod selector hide check",   "48 89 5C 24 10 57 48 83 EC 20 BA 0D 00 00 00 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? BA 0C 00 00 00", 0 };
patch_site_s site_podhud  { "Pod selector HUD",          "40 55 53 56 57 41 57 48 8B EC 48 83 EC 70 0F 29 74 24 60 0F 29 7C 24 50 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 D8 48 8B D9 E8", 0 };

//  * Render target setup (rcx = render target descriptor, rdx = renderer), not an input fix but
//      found the same way; see RenderTargetSetup_Detour
patch_site_s site_rtsetup { "Render target setup",       "48 89 5C 24 10 48 89 7C 24 18 55 48 8D 6C 24 A9 48 81 EC A0 00 00 00 33 FF C7 45 3F 01 00 00 00 4C 8B D2 48 8B D9", 0 };

// Loading screens (2021+ code): the loading screen plays its animation to the end, however soon
//   the load is done.  Its text types one character every few frames (most of it, at 120 FPS),
//     and the rest is timed.  While a load runs, the stubs speed up all three:
//  * Text typing: inc [rsi+4CCh] (frame count) | cmp eax,[rsi+4CCh] | jg | ... | inc [rsi+4D4h] (characters shown)
patch_site_s site_loadtype  { "Loading text typing",     "FF 86 CC 04 00 00 3B 86 CC 04 00 00 7F ?? 44 89 B6 CC 04 00 00 44 39 B6 D8 04 00 00 75 ?? FF 86 D4 04 00 00", 0x1E };
//  * After the last line: mov [rbx+9Ch],110.0 (a countdown in time steps: 1.8 s) | mov [rbx+90h],3
patch_site_s site_loadwait  { "Loading screen countdown","C7 83 9C 00 00 00 00 00 DC 42 C7 83 90 00 00 00 03 00 00 00", 0 };
//  * The UI's animations (the loading screen's intro and outro, 1.5 s each):
//      movss xmm1,[UI frame time] | mov rcx,r8 | call layout update
patch_site_s site_uitime    { "UI animation time",       "F3 0F 10 0D ?? ?? ?? ?? 49 8B C8 E8 ?? ?? ?? ?? 4C 8B 43 18 4D 85 C0", 0 };
//  * Begin load: mov [not loading],edi (0) | lea rbp,[..] | mov [..],edi | mov esi,2
patch_site_s site_loadflag  { "Loading flag",            "89 3D ?? ?? ?? ?? 48 8D 2D ?? ?? ?? ?? 89 3D ?? ?? ?? ?? BE 02 00 00 00", 0 };

//////////////////////////////////////////////////////////////////////////////
// Settings
//////////////////////////////////////////////////////////////////////////////
struct settings_s
{
  bool  no_double_tap_dodge = true;
  bool  no_hold_taunt       = true;
  bool  no_mouse_pod_fire   = true;
  bool  no_mmb_camera_reset = true;
  bool  no_mmb_autorun      = true;
  bool  center_cursor       = true;
  bool  fix_lock_cursor     = true;
  bool  soft_cursor         = true;  // Draw the game's own dart as the cursor (Special K's overlay)
  float soft_cursor_size    = 1.0f;
  bool  soft_cursor_match   = true;   // HDR: the game's own white (when it outputs HDR10)
  float soft_cursor_nits    = 300.0f; // Its white in HDR, in nits (about the Windows cursor's SDR white)
  bool  custom_cursor      = false;
  std::wstring
        cursor_file;        // .cur or .ani; relative to the game's Special K profile
  bool  camera_fix          = true;
  bool  mouse_bindable      = true;
  bool  pod_order           = true;
  float mouse_sensitivity   = 2.5f; // 0.022 degrees per count each (CS:GO's default)
  bool  menu_repeat         = true;  // Lets menus run above 60 FPS (Cap Menus to 60 FPS, nier.cpp)
  bool  hack_aim            = false;  // Hacking: aim at the mouse cursor
  bool  hack_stick          = true;   // Hacking: the mouse turns the aim (when not aiming at the cursor)
  bool  hack_knob           = false;  // Hacking: ... as a knob (only movement around the ship), else by steering
  float hack_stick_radius   = 150.0f; // Mouse counts per radian of turn
  bool  pod_aim             = true;   // Pod in 2D views: aim at the mouse cursor

  SK_Keybind dodge_key   { "NieR_DodgeKey",        L"Left Shift" };
#if 0 // Self-Destruct is the game's "B-Mode" key
  SK_Keybind suicide_key { "NieR_SelfDestructKey", L"X"          };
#endif
  SK_Keybind taunt_key   { "NieR_TauntKey",        L"Z"          };
  SK_Keybind pod_next_key{ "NieR_PodNextKey",      L"4"          };
  SK_Keybind pod_prev_key{ "NieR_PodPrevKey",      L"3"          };
  SK_Keybind debug_menu_key{ "NieR_DebugMenuKey",  L"Ctrl+Shift+F10" };
  SK_Keybind pause_menu_key{ "NieR_PauseMenuKey",  L"Ctrl+Shift+F9"  };

  struct {
    sk::ParameterBool*    no_double_tap_dodge = nullptr;
    sk::ParameterBool*    no_hold_taunt       = nullptr;
    sk::ParameterBool*    no_mouse_pod_fire   = nullptr;
    sk::ParameterBool*    no_mmb_camera_reset = nullptr;
    sk::ParameterBool*    no_mmb_autorun      = nullptr;
    sk::ParameterBool*    center_cursor       = nullptr;
    sk::ParameterBool*    fix_lock_cursor     = nullptr;
    sk::ParameterBool*    soft_cursor         = nullptr;
    sk::ParameterFloat*   soft_cursor_size    = nullptr;
    sk::ParameterFloat*   soft_cursor_nits    = nullptr;
    sk::ParameterBool*    soft_cursor_match   = nullptr;
    sk::ParameterBool*    custom_cursor       = nullptr;
    sk::ParameterStringW* cursor_file         = nullptr;
    sk::ParameterBool*    camera_fix          = nullptr;
    sk::ParameterBool*    mouse_bindable      = nullptr;
    sk::ParameterBool*    pod_order           = nullptr;
    sk::ParameterFloat*   mouse_sensitivity   = nullptr;
    sk::ParameterBool*    menu_repeat         = nullptr;
    sk::ParameterBool*    hack_aim            = nullptr;
    sk::ParameterBool*    hack_stick          = nullptr;
    sk::ParameterBool*    hack_knob           = nullptr;
    sk::ParameterFloat*   hack_stick_radius   = nullptr;
    sk::ParameterBool*    pod_aim             = nullptr;
    sk::ParameterStringW* dodge_key           = nullptr;
#if 0 // Self-Destruct is the game's "B-Mode" key
    sk::ParameterStringW* suicide_key         = nullptr;
#endif
    sk::ParameterStringW* taunt_key           = nullptr;
    sk::ParameterStringW* pod_next_key        = nullptr;
    sk::ParameterStringW* pod_prev_key        = nullptr;
    sk::ParameterStringW* debug_menu_key      = nullptr;
    sk::ParameterStringW* pause_menu_key      = nullptr;
  } ini;
} settings;

cave_data_s* cave        = nullptr;

// Hacking aim at the cursor (see UpdateHackingAim)
struct {
  int32_t   input_off = 0;       // The ship's input in the ship
  int32_t   mouse_off = 0;       // The mouse's stick struct in the input
  int32_t   pad_len   = 0;       // The gamepad's stick length in the input
  uint8_t** camera    = nullptr; // The current camera (view, projection, view * projection)
  bool      mouse     = false;   // The mouse is the aim device (moved since the gamepad's stick last was)
  bool      turned    = false;   // Turn modes: the aim has a direction
  float     theta     = 0.0f;    // Turn modes: the aim's direction on screen (radians; x right, y down)
  float     radius    = 150.0f;  // Turn modes: mouse counts per radian
  bool      knob      = false;   // Turn mode: knob (else steering)
} hack_aim;

// Pod aim at the cursor in the 2D views (see UpdatePodAim); shares hack_aim's offsets and camera
struct {
  bool      mouse     = false;   // The mouse is the aim device (moved since the gamepad's stick last was)
} pod_aim;
bool         fast_screens = true; // Set by nier.cpp (FAR.FrameRate/FastLoadScreens)
bool         initialized = false;
bool         sse41       = false;

// Set by the worker thread once the signatures are scanned and the patches installed
std::atomic <bool> ready = false;

// Feature availability (all signatures for a feature were found and patched)
#if 0 // Self-Destruct is the game's "B-Mode" key
bool has_suicide = false;
#endif

bool has_dodge   = false,
     has_camera  = false,
     has_pod     = false,
     has_taunt   = false,
     has_threshold = false,
     has_mmb     = false, // Middle mouse button Reset Camera
     has_mmbrun  = false, // Middle mouse button auto-run
     has_cursor  = false, // Center the cursor when menus show it
     has_lockpos = false, // Center the cursor in the window when the mouse locks
     has_input   = false,
     has_mouse   = false, // Mouse 3/4/5 in the game's key bindings
     has_podorder = false, // Pod program selection order
     has_podarrow = false, // Pod selector HUD arrow (needs the HUD update hook)
     has_podkeys  = false, // Next / Previous Pod program keys
     has_rtsize   = false, // Render target size repair
     has_repeat   = false, // Menu key repeat follows the time step
     has_debugmenu = false, // Keyboard key for the game's debug menu
     has_pausemenu = false, // Key that forces the full Pause Menu where the game shows the Pause Screen
     has_fastscreens = false, // Faster loading screen animations
     has_debugflags = false, // Hidden flags added to the debug menu's FLAG TOOLS
     has_hackaim    = false, // Hacking: virtual mouse aim stick
     has_podaim     = false; // Pod aims at the cursor in 2D views

//////////////////////////////////////////////////////////////////////////////
// Mouse buttons in the game's key bindings
//
//   The game identifies keys by a "key number" (what its settings store), which
//   a table turns into a "key index": a bit in its held / pressed / repeat key
//   arrays.  Mouse buttons already have key indices (182 = left, 183 = right,
//   184 = middle, set by the game every frame), but no key number points at
//   them, so the bindings menu can never capture one.
//
//   Three key numbers that map to no key are given to Mouse 3, 4 and 5.  Mouse
//   4 and 5 are dropped by the game's DirectInput code, so their key indices
//   (unused by any key) are set here after each input update.  Their icon in
//   menus is the game's middle mouse icon, and their names are added to the
//   message file that holds the key names (CORE_PC_KEY_###).
//////////////////////////////////////////////////////////////////////////////
struct mouse_button_s
{
  uint32_t    number;    // Key number (a value the game's settings store)
  uint32_t    index;     // Key index (bit in the key arrays)
  int         vkey;      // Windows virtual key, if the game does not set it itself
  const char* name;      // Shown in menus
};

constexpr mouse_button_s mouse_buttons [] = {
  { 67, 184, 0,           "Mouse 3" },
  { 70, 185, VK_XBUTTON1, "Mouse 4" },
  { 71, 187, VK_XBUTTON2, "Mouse 5" },
};

constexpr uint32_t KeyIndex_None = 186; // The table's value for "no key"

// Menu cursor position: the two stores of the saved position, and what they store into
uint8_t* cursor_store [2]      = { };
uint8_t  cursor_orig  [2][8]   = { };
float*   cursor_frac  [2]      = { };

// Cursor lock position: the call's displacement, to GetWindowRect (original) or GetClientRect (fixed)
int32_t  lockpos_orig_disp     = 0;
int32_t  lockpos_fixed_disp    = 0;

// Pod program selection: the Shortcuts wheel's two step handlers, and the gamepad's two D-Pad sources
uint8_t* wheel_target [2]      = { };
uint8_t  padstep_orig [2]      = { };

uint32_t* key_table      = nullptr; // Key number -> key index
size_t    key_table_size = 0;
uint32_t* keys_held      = nullptr; // Key arrays, 192 bits each
uint32_t* keys_pressed   = nullptr;
uint32_t* keys_repeat    = nullptr;

// FAR.Debug key: one key held for a number of input updates (pressed on the first), for test runs
std::atomic <int> inject_key    = -1;
std::atomic <int> inject_frames =  0;

// Keys held by FAR.Debug test scripts (192 bits as the game's arrays), pressed when they first appear
std::atomic <uint32_t> hold_mask [6] = { };

// The controlled player's input (player + 0xCA0) and when its update last ran (GetTickCount64)
std::atomic <void *>   player_input      = nullptr;
std::atomic <uint64_t> player_input_tick = 0;
std::atomic <bool>     player_input_seen = false; // The player input update ran since the last frame tick

// FAR.Debug debugmenu: open the game's Debug Menu at the next input update
std::atomic <bool> debug_menu_request = false;

// FAR.Debug: one function to run on the game's thread, at the next input update
std::atomic <void (*)(void)> game_thread_call = nullptr;


//////////////////////////////////////////////////////////////////////////////
// Helpers
//////////////////////////////////////////////////////////////////////////////
bool
ParsePattern ( const char*            szPattern,
               std::vector <uint8_t>& bytes,
               std::vector <uint8_t>& mask )
{
  bytes.clear ();
  mask.clear  ();

  for (const char* p = szPattern; *p != '\0'; )
  {
    if (*p == ' ') { ++p; continue; }

    if (p [0] == '?' && p [1] == '?')
    {
      bytes.push_back (0x00);
      mask.push_back  (0x00);
      p += 2;
      continue;
    }

    char hex [3] = { p [0], p [1], '\0' };
    char* end    = nullptr;

    bytes.push_back (static_cast <uint8_t> (strtoul (hex, &end, 16)));
    mask.push_back  (0xFF);

    if (end != &hex [2])
      return false;

    p += 2;
  }

  return (! bytes.empty ());
}

// Scans only the executable sections of the game's exe, which is all these
//   signatures can match. This runs during Special K's startup, before DXGI
//   is hooked, so it has to be fast: the generic SK_ScanAligned walks every
//   committed page in the process and took ~110 ms per signature, long enough
//   for the game to create its swapchain before Special K's hooks were ready.
uint8_t*
ScanCode ( const std::vector <uint8_t>& bytes,
           const std::vector <uint8_t>& mask,
           uint8_t*                     after     = nullptr,
           bool                         code_only = true )
{
  // Patterns are required to start with a fixed byte (checked by caller)
  const uint8_t first = bytes [0];
  const size_t  len   = bytes.size ();

  auto* base =
    reinterpret_cast <uint8_t *> (GetModuleHandleW (nullptr));
  auto* dos  =
    reinterpret_cast <IMAGE_DOS_HEADER *> (base);
  auto* nt   =
    reinterpret_cast <IMAGE_NT_HEADERS *> (base + dos->e_lfanew);

  IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION (nt);

  for ( WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec )
  {
    if (code_only && (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
      continue;

    uint8_t* begin = base + sec->VirtualAddress;
    uint8_t* end   = begin + sec->Misc.VirtualSize;

    if (after != nullptr)
    {
      if (after >= end) continue;
      if (after >  begin) begin = after;
    }

    if (static_cast <size_t> (end - begin) < len)
      continue;

    uint8_t* last = end - len;

    for ( uint8_t* p = begin; p <= last; ++p )
    {
      p = static_cast <uint8_t *> (
        memchr (p, first, static_cast <size_t> (last - p) + 1)
      );

      if (p == nullptr)
        break;

      size_t j = 1;

      for ( ; j < len; ++j )
      {
        if (mask [j] != 0x00 && p [j] != bytes [j])
          break;
      }

      if (j == len)
        return p;
    }
  }

  return nullptr;
}

bool
FindSite (patch_site_s& site)
{
  std::vector <uint8_t> bytes, mask;

  if (! ParsePattern (site.pattern, bytes, mask) || mask [0] == 0x00)
    return false;

  uint8_t* match = ScanCode (bytes, mask);

  if (match == nullptr)
  {
    SK_LOGi0 (L"Signature not found: %hs", site.name);
    return false;
  }

  // Must be unique
  if (ScanCode (bytes, mask, match + 1) != nullptr)
  {
    SK_LOGi0 (L"Signature not unique: %hs", site.name);
    return false;
  }

  site.addr = match + site.offset;

  SK_LOGi0 (L"%-24hs @ %p", site.name, site.addr);

  return true;
}

void
WriteCode (void* dst, const void* src, size_t len)
{
  DWORD dwOld = 0;

  if (VirtualProtect (dst, len, PAGE_EXECUTE_READWRITE, &dwOld))
  {
    memcpy           (dst, src, len);
    VirtualProtect   (dst, len, dwOld, &dwOld);
    FlushInstructionCache (GetCurrentProcess (), dst, len);
  }
}

void
WriteByte (uint8_t* dst, uint8_t value)
{
  if (dst != nullptr && *dst != value)
    WriteCode (dst, &value, 1);
}

// jmp rel32 from 'site' to 'target', NOP-padding the remainder of 'len'
void
WriteJump (uint8_t* site, const void* target, size_t len = 5)
{
  uint8_t code [64] = { };

  SK_ReleaseAssert (len >= 5 && len <= sizeof (code));

  // The assert only logs: never write past the buffer
  if (len < 5 || len > sizeof (code))
    return;

  const intptr_t rel =
    reinterpret_cast <intptr_t> (target) -
   (reinterpret_cast <intptr_t> (site) + 5);

  SK_ReleaseAssert (rel >= INT32_MIN && rel <= INT32_MAX);

  const auto rel32 =
    static_cast <int32_t> (rel);

  code [0] = 0xE9;
  memcpy (&code [1], &rel32, 4);

  for (size_t i = 5; i < len; ++i)
    code [i] = 0x90;

  WriteCode (site, code, len);
}

// Allocates RWX memory within +/- 2 GiB of 'near_addr' (for rel32 jumps)
uint8_t*
AllocNear (uintptr_t near_addr, size_t size)
{
  SYSTEM_INFO          si = { };
  GetSystemInfo      (&si);

  const uintptr_t gran   = si.dwAllocationGranularity;
  const uintptr_t span   = 0x7FF00000ULL - (16ULL * 1024 * 1024);
  const uintptr_t lowest = std::max ( reinterpret_cast <uintptr_t> (si.lpMinimumApplicationAddress),
                                      near_addr > span ? near_addr - span : 0 );
  const uintptr_t high   = std::min ( reinterpret_cast <uintptr_t> (si.lpMaximumApplicationAddress),
                                      near_addr + span );

  auto TryAt = [&](uintptr_t addr) -> uint8_t*
  {
    MEMORY_BASIC_INFORMATION mbi = { };

    if (VirtualQuery (reinterpret_cast <void *> (addr), &mbi, sizeof (mbi)) == 0 || mbi.State != MEM_FREE)
      return nullptr;

    return
      static_cast <uint8_t *> (
        VirtualAlloc (reinterpret_cast <void *> (addr), size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)
      );
  };

  // Search downwards first (below the executable image), then upwards
  for (uintptr_t addr = (near_addr & ~(gran - 1)) - gran; addr > lowest; addr -= gran)
  {
    if (auto* p = TryAt (addr))
      return p;
  }

  for (uintptr_t addr = (near_addr & ~(gran - 1)) + gran; addr < high; addr += gran)
  {
    if (auto* p = TryAt (addr))
      return p;
  }

  return nullptr;
}

uint8_t*
DecodeRipTarget (uint8_t* instr, size_t disp_offset, size_t instr_len)
{
  int32_t disp = 0;
  memcpy (&disp, instr + disp_offset, 4);

  return instr + instr_len + disp;
}

// A unique, null-terminated string anywhere in the executable's image
uint8_t*
FindString (const char* str)
{
  const size_t len = strlen (str) + 1;

  std::vector <uint8_t> bytes (str, str + len),
                        mask  (len, 0xFF);

  uint8_t* match = ScanCode (bytes, mask, nullptr, false);

  if (match == nullptr || ScanCode (bytes, mask, match + 1, false) != nullptr)
  {
    SK_LOGi0 (L"String not found or not unique: %hs", str);
    return nullptr;
  }

  return match;
}

// The game's key arrays: bit 'index', most significant bit first
void
SetKeyBit (uint32_t* keys, uint32_t index, bool set)
{
  const uint32_t mask = 0x80000000U >> (index & 31);

  if (set) keys [index >> 5] |=  mask;
  else     keys [index >> 5] &= ~mask;
}

// Allocates RW memory above 'base', within 4 GiB of it (for 32-bit offsets from 'base')
uint8_t*
AllocAbove (uintptr_t base, size_t size)
{
  SYSTEM_INFO          si = { };
  GetSystemInfo      (&si);

  const uintptr_t gran = si.dwAllocationGranularity;
  const uintptr_t high = std::min ( reinterpret_cast <uintptr_t> (si.lpMaximumApplicationAddress),
                                    base + 0xF0000000ULL );

  for (uintptr_t addr = (base & ~(gran - 1)) + gran; addr + size < high; addr += gran)
  {
    MEMORY_BASIC_INFORMATION mbi = { };

    if (VirtualQuery (reinterpret_cast <void *> (addr), &mbi, sizeof (mbi)) == 0)
      break;

    if (mbi.State != MEM_FREE)
    {
      // Skip the whole region
      addr = ((reinterpret_cast <uintptr_t> (mbi.BaseAddress) + mbi.RegionSize + gran - 1) & ~(gran - 1)) - gran;
      continue;
    }

    if (auto* p = VirtualAlloc (reinterpret_cast <void *> (addr), size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
      return static_cast <uint8_t *> (p);
  }

  return nullptr;
}

// The game's message (MCD) event ids: CRC-32 of the lower-case name, top bit cleared
uint32_t
MessageEventId (const char* name)
{
  uint32_t crc = 0xFFFFFFFFU;

  for (const char* c = name; *c != '\0'; ++c)
  {
    crc ^= static_cast <uint8_t> (tolower (static_cast <unsigned char> (*c)));

    for (int bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1)));
  }

  return (~crc) & 0x7FFFFFFFU;
}

// A key FAR reads itself (its own key bindings): from the replayed input while a test script
//   replays a recording, so FAR's keys (Dodge, Taunt, Mouse 4/5 ...) replay as the game's do
bool
IsVKeyDown (int vKey)
{
  if (SK_FAR_Replay_Active ())
    return SK_FAR_Replay_KeyHeld (vKey);

  return (SK_GetAsyncKeyState (vKey) & 0x8000) != 0;
}

bool
IsKeyHeld (const SK_Keybind& kb)
{
  if (kb.vKey == 0)
    return false;

  if (! IsVKeyDown (kb.vKey))
    return false;

  if (kb.ctrl  && ! IsVKeyDown (VK_CONTROL)) return false;
  if (kb.shift && ! IsVKeyDown (VK_SHIFT))   return false;
  if (kb.alt   && ! IsVKeyDown (VK_MENU))    return false;

  return true;
}

bool
CanReadKeys (void)
{
  return SK_FAR_Replay_Active () ||
    (SK_IsGameWindowActive () && (! SK_ImGui_WantKeyboardCapture ()));
}

//////////////////////////////////////////////////////////////////////////////
// Stub builders
//////////////////////////////////////////////////////////////////////////////

// The five jg of the tap-count check all go to the "dodge" path, which is past the last one
bool
DodgeJumpsAgree (const uint8_t* site)
{
  static constexpr size_t jg [] = { 5, 12, 19, 26, 36 }; // offsets of the five jg rel8

  const uint8_t* dodge = site + jg [0] + 2 + static_cast <int8_t> (site [jg [0] + 1]);

  for (size_t at : jg)
  {
    if (site [at] != 0x7F || site + at + 2 + static_cast <int8_t> (site [at + 1]) != dodge)
      return false;
  }

  return dodge > site + 0x26;
}

// Dodge: replaces the 5x tap-count check with
//   (dodge key held) || (! no_double_tap && original tap-count check)
uint8_t*
BuildDodgeStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub    = e.p;
  uint8_t* dodge   = site + 7 + static_cast <int8_t> (site [6]); // existing "dodge" path (the jg's target:
                                                                  //   +2Ch, +2Eh in NieRAutomataCompat.exe)
  uint8_t* nododge = site + 0x26;                                 // existing "no dodge" path

  e.cmp_byte0 (&cave->dodge_held);    e.jcc (cc_ne, dodge);
  e.cmp_byte0 (&cave->no_double_tap); e.jcc (cc_ne, nododge);

  e.bytes ({ 0x41, 0x83, 0x7A, 0x14, 0x01 });             e.jcc (cc_g, dodge); // cmp [r10+14h],1
  e.bytes ({ 0x41, 0x83, 0x7A, 0x30, 0x01 });             e.jcc (cc_g, dodge); // cmp [r10+30h],1
  e.bytes ({ 0x41, 0x83, 0x7A, 0x4C, 0x01 });             e.jcc (cc_g, dodge); // cmp [r10+4Ch],1
  e.bytes ({ 0x41, 0x83, 0x7A, 0x68, 0x01 });             e.jcc (cc_g, dodge); // cmp [r10+68h],1
  e.bytes ({ 0x41, 0x83, 0xBA, 0x84, 0x00, 0x00, 0x00, 0x01 }); e.jcc (cc_g, dodge); // cmp [r10+84h],1
  e.jmp   (nododge);

  return stub;
}

#if 0 // Self-Destruct is the game's "B-Mode" key
// Self-Destruct: original L3+R3 check, OR'd with the key (held, and pressed on its rising edge)
uint8_t*
BuildSuicideStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  // Held
  e.bytes ({ 0x41, 0x8B, 0x06 });                     // mov eax,[r14]
  e.bytes ({ 0x25, 0x00, 0x90, 0x00, 0x00 });         // and eax,9000h
  e.bytes ({ 0x3D, 0x00, 0x90, 0x00, 0x00 });         // cmp eax,9000h
  auto set_held  = e.jcc8 (cc_e);
  e.cmp_byte0 (&cave->sd_held);
  auto skip_held = e.jcc8 (cc_e);
  e.bind8 (set_held);
  e.bytes ({ 0xC7, 0x04, 0x8B, 0x01, 0x00, 0x00, 0x00 }); // mov [rbx+rcx*4],1
  e.bind8 (skip_held);

  // Pressed (key rising edge)
  e.bytes ({ 0x0F, 0xB6, 0x05 }); e.rip (&cave->sd_held);  // movzx eax, byte [sd_held]
  e.bytes ({ 0x0F, 0xB6, 0x15 }); e.rip (&cave->sd_prev);  // movzx edx, byte [sd_prev]
  e.bytes ({ 0x88, 0x05 });       e.rip (&cave->sd_prev);  // mov [sd_prev], al
  e.bytes ({ 0xF7, 0xD2 });                                 // not edx
  e.bytes ({ 0x21, 0xD0 });                                 // and eax,edx
  e.bytes ({ 0xA8, 0x01 });                                 // test al,1
  auto set_pressed = e.jcc8 (cc_ne);
  e.bytes ({ 0x41, 0x8B, 0x46, 0x04 });                   // mov eax,[r14+4]
  e.bytes ({ 0x25, 0x00, 0x90, 0x00, 0x00 });             // and eax,9000h
  e.bytes ({ 0x3D, 0x00, 0x90, 0x00, 0x00 });             // cmp eax,9000h
  auto skip_pressed = e.jcc8 (cc_ne);
  e.bind8 (set_pressed);
  e.bytes ({ 0xC7, 0x44, 0x8B, 0x44, 0x01, 0x00, 0x00, 0x00 }); // mov [rbx+rcx*4+44h],1
  e.bind8 (skip_pressed);

  e.jmp (site + 0x36);

  return stub;
}
#endif

// Mouse -> camera stick: when fixed, (dx, dy) * scale + copysign (deadzone) for non-zero
//   axes, with no +/-1000 clamp.  Otherwise, runs the original code.
uint8_t*
BuildMouseStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  e.cmp_byte0 (&cave->camera_fix);
  auto orig = e.jcc32 (cc_e);

  e.bytes ({ 0x8B, 0x83, 0xE4, 0x00, 0x00, 0x00 });              // mov eax,[rbx+E4h]
  e.bytes ({ 0x0B, 0x83, 0xE8, 0x00, 0x00, 0x00 });              // or  eax,[rbx+E8h]
  e.bytes ({ 0x0F, 0x95, 0x05 }); e.rip (&cave->mouse_moved);    // setne [mouse_moved]

  e.bytes ({ 0xF3, 0x0F, 0x10, 0x15 }); e.rip (&cave->mouse_scale); // movss xmm2,[scale]

  // The game turns the camera by stick * frame time, while mouse movement is already
  //   per frame: divide the scale by the frame time factor (leaf function: rax, xmm0)
  if (site_frametime.addr != nullptr)
  {
    e.bytes ({ 0x48, 0x8D, 0x0D }); e.rip (DecodeRipTarget (site_frametime.addr, 3, 7)); // lea rcx,[timer]
    e.call  (DecodeRipTarget (site_frametime.addr + 7, 1, 5));    // call frame time -> xmm0
    e.bytes ({ 0xF3, 0x0F, 0x5F, 0x05 }); e.rip (&cave->min_frame_time); // maxss xmm0,[min]
    e.bytes ({ 0xF3, 0x0F, 0x5E, 0xD0 });                          // divss  xmm2,xmm0
  }

  // The game multiplies the camera stick by its Horizontal and Vertical sensitivity:
  //   divide each axis by it (leaf functions: eax, ecx, xmm0; xmm3 and xmm5 are free here).
  //     The turn code calls the one for the stick's X (horizontal) second.
  if (site_sens.addr != nullptr)
  {
    e.call  (DecodeRipTarget (site_sens.addr + 0x22, 1, 5));     // call horizontal -> xmm0
    e.bytes ({ 0xF3, 0x0F, 0x5F, 0x05 }); e.rip (&cave->min_sensitivity); // maxss xmm0,[min]
    e.bytes ({ 0x0F, 0x28, 0xDA });                                // movaps xmm3,xmm2
    e.bytes ({ 0xF3, 0x0F, 0x5E, 0xD8 });                          // divss  xmm3,xmm0
    e.call  (DecodeRipTarget (site_sens.addr,        1, 5));     // call vertical -> xmm0
    e.bytes ({ 0xF3, 0x0F, 0x5F, 0x05 }); e.rip (&cave->min_sensitivity); // maxss xmm0,[min]
    e.bytes ({ 0xF3, 0x0F, 0x5E, 0xD0 });                          // divss  xmm2,xmm0
    e.bytes ({ 0x0F, 0x14, 0xDA });                                // unpcklps xmm3,xmm2
    e.bytes ({ 0x0F, 0x28, 0xD3 });                                // movaps xmm2,xmm3
  }

  else
    e.bytes ({ 0x0F, 0x14, 0xD2 });                              // unpcklps xmm2,xmm2

  e.bytes ({ 0xF2, 0x0F, 0x10, 0x83, 0xE4, 0x00, 0x00, 0x00 });  // movsd  xmm0,[rbx+E4h]
  e.bytes ({ 0x0F, 0x59, 0xC2 });                                // mulps  xmm0,xmm2
  e.bytes ({ 0x48, 0x8B, 0x8B, 0xC0, 0x00, 0x00, 0x00 });        // mov    rcx,[rbx+C0h]
  e.bytes ({ 0x0F, 0x28, 0xD0 });                                // movaps xmm2,xmm0
  e.bytes ({ 0x0F, 0x54, 0x15 }); e.rip (&cave->sign_mask);      // andps  xmm2,[sign_mask]
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x2D }); e.rip (&cave->deadzone); // movss  xmm5,[deadzone]
  e.bytes ({ 0x0F, 0x14, 0xED });                                // unpcklps xmm5,xmm5
  e.bytes ({ 0x0F, 0x56, 0xD5 });                                // orps   xmm2,xmm5
  e.bytes ({ 0x0F, 0x57, 0xDB });                                // xorps  xmm3,xmm3
  e.bytes ({ 0x0F, 0xC2, 0xD8, 0x04 });                          // cmpneqps xmm3,xmm0
  e.bytes ({ 0x0F, 0x54, 0xD3 });                                // andps  xmm2,xmm3
  e.bytes ({ 0x0F, 0x58, 0xC2 });                                // addps  xmm0,xmm2
  e.bytes ({ 0xF2, 0x0F, 0x11, 0x83, 0x0C, 0x01, 0x00, 0x00 });  // movsd  [rbx+10Ch],xmm0
  e.jmp   (site + 0x57);

  e.bind32 (orig);
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x8B, 0xE8, 0x00, 0x00, 0x00 });  // movss xmm1,[rbx+E8h] (displaced)
  e.jmp   (site + 0x08);

  return stub;
}

// Hacking ship aim: marks the frame and which input is the ship's (for UpdateHackingAim), runs
//   the game's two getters, then, when the cursor's angle is ready, hands it to the game as the
//     aim's angle with a non-zero length.  rax is free (the getters return in xmm0).
uint8_t*
BuildHackAimStub (emitter_s& e, uint8_t* site, int32_t input_off)
{
  uint8_t* stub = e.p;

  const uint8_t* angle  = DecodeRipTarget (site + 0x07, 1, 5);
  const uint8_t* length = DecodeRipTarget (site + 0x16, 1, 5);

  e.bytes ({ 0xC6, 0x05 }); e.rip (&cave->hack_live, 1); e.bytes ({ 0x02 }); // mov byte [live],2
  e.bytes ({ 0xC6, 0x05 }); e.rip (&cave->hack_lock, 1); e.bytes ({ 0x02 }); // mov byte [lock],2
  e.bytes ({ 0x48, 0x8D, 0x87 }); e.i32 (input_off);                           // lea rax,[rdi+input]
  e.bytes ({ 0x48, 0x89, 0x05 }); e.rip (&cave->hack_input);                  // mov [hack_input],rax

  e.bytes ({ 0x48, 0x8D, 0x8F }); e.i32 (input_off);                           // lea rcx,[rdi+input]
  e.call  (angle);
  e.bytes ({ 0x0F, 0x28, 0xF0 });                                              // movaps xmm6,xmm0
  e.bytes ({ 0x48, 0x8D, 0x8F }); e.i32 (input_off);                           // lea rcx,[rdi+input]
  e.call  (length);

  e.cmp_byte0 (&cave->hack_aim); auto off  = e.jcc8 (cc_e);
  e.cmp_byte0 (&cave->hack_ok);  auto none = e.jcc8 (cc_e);
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x35 }); e.rip (&cave->hack_angle);            // movss xmm6,[angle]
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x05 }); e.rip (&cave->hack_one);              // movss xmm0,[one]
  e.bind8 (off);
  e.bind8 (none);
  e.jmp   (site + 27);

  return stub;
}

// Flight unit aim in the 360 degree shoot-'em-up sections (same ship class as hacking, other
//   code): rbx is the input, the length getter decides whether the stick aims, then the angle
//     getter + a camera offset (xmm9) is the target the facing turns to (in xmm6, with esi = 1).
//       The cursor's angle is already a world angle, so it skips the getters and the offset.
uint8_t*
BuildShmupAimStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  const uint8_t* length = DecodeRipTarget (site + 0x03, 1, 5);

  e.bytes ({ 0xC6, 0x05 }); e.rip (&cave->hack_live, 1); e.bytes ({ 0x02 }); // mov byte [live],2
  e.bytes ({ 0xC6, 0x05 }); e.rip (&cave->hack_lock, 1); e.bytes ({ 0x02 }); // mov byte [lock],2
  e.bytes ({ 0x48, 0x89, 0x1D }); e.rip (&cave->hack_input);                  // mov [hack_input],rbx

  e.cmp_byte0 (&cave->hack_aim); auto off  = e.jcc8 (cc_e);
  e.cmp_byte0 (&cave->hack_ok);  auto none = e.jcc8 (cc_e);
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x35 }); e.rip (&cave->hack_angle);            // movss xmm6,[angle]
  e.bytes ({ 0xBE, 0x01, 0x00, 0x00, 0x00 });                                  // mov esi,1
  e.jmp   (site + 0x23);                                                       // after addss xmm6,xmm9
  e.bind8 (off);
  e.bind8 (none);
  e.bytes ({ 0x48, 0x8B, 0xCB });                                              // mov rcx,rbx (displaced)
  e.call  (length);
  e.jmp   (site + 0x08);

  return stub;
}

// Mouse lock decision, while a ship's aim keeps running (a pause menu stops it: the lock lapses
//   two frames later and the menu gets its cursor).  ebx is the game's decision.
//     Knob: locks (centers and hides) the cursor like gameplay does.
//     Mouse Cursor: unlocks it (the shoot-'em-up sections lock it; hacking already doesn't).
uint8_t*
BuildHackLockStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  // The Pod's cursor aim in the 2D views: unlocked while its aim runs
  e.cmp_byte0 (&cave->pod_aim);
  auto no_pod = e.jcc8 (cc_e);
  e.cmp_byte0 (&cave->pod_lock);
  auto pod_idle = e.jcc8 (cc_e);
  e.bytes ({ 0xFE, 0x0D }); e.rip (&cave->pod_lock);                          // dec byte [pod_lock]
  e.bytes ({ 0x31, 0xDB });                                                    // xor ebx,ebx
  e.bytes ({ 0xEB, 0x00 }); auto pod_set = e.p - 1;                           // jmp set
  e.bind8 (no_pod);
  e.bind8 (pod_idle);

  e.cmp_byte0 (&cave->hack_aim);
  auto game  = e.jcc8 (cc_e);
  e.cmp_byte0 (&cave->hack_lock);
  auto idle  = e.jcc8 (cc_e);
  e.bytes ({ 0xFE, 0x0D }); e.rip (&cave->hack_lock);                         // dec byte [lock]
  e.bytes ({ 0x31, 0xDB });                                                    // xor ebx,ebx
  e.bytes ({ 0x80, 0x3D }); e.rip (&cave->hack_aim, 1); e.bytes ({ 0x01 });  // cmp byte [aim],1 (knob)
  e.bytes ({ 0x0F, 0x94, 0xC3 });                                              // sete bl
  e.bind8 (game);
  e.bind8 (idle);
  e.bind8 (pod_set);
  e.bytes ({ 0x8B, 0xCB });                                                    // mov ecx,ebx
  e.call  (DecodeRipTarget (site + 2, 1, 5));                                  // call set lock
  e.jmp   (site + 7);

  return stub;
}

// Pod aim in the 2D views (site_podaim), rsi = the owner's input, rbx = the Pod, rdi = the owner.
//   The player's Pod (its input is the one the mouse moves, see UpdatePodAim; 9S's input reads
//     the mouse too) marks the frame for UpdatePodAim.  While the cursor's angles are ready the aim
//       length is above the game's threshold, so the Pod keeps aiming while the mouse rests, and the
//         angle stubs hand over the cursor's: a yaw (BuildPodAngleStub) or, where the game's 2D flag
//           picks the camera plane, a screen angle whose sign picks left or right (BuildPodScreenStub).
uint8_t*
BuildPodAimStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  const uint8_t* length = DecodeRipTarget (site + 0x03, 1, 5);

  e.bytes ({ 0xC6, 0x05 }); e.rip (&cave->pod_use, 1); e.bytes ({ 0x00 });    // mov byte [pod_use],0
  e.bytes ({ 0x48, 0x8B, 0xCE });                                              // mov rcx,rsi (displaced)
  e.call  (length);

  e.bytes ({ 0x48, 0x3B, 0x35 }); e.rip (&cave->pod_input);                   // cmp rsi,[pod_input]
  auto other = e.jcc8 (cc_ne);
  e.bytes ({ 0xC6, 0x05 }); e.rip (&cave->pod_live, 1); e.bytes ({ 0x02 });   // mov byte [pod_live],2
  e.bytes ({ 0xC6, 0x05 }); e.rip (&cave->pod_lock, 1); e.bytes ({ 0x02 });   // mov byte [pod_lock],2
  e.bytes ({ 0x48, 0x89, 0x1D }); e.rip (&cave->pod_obj);                     // mov [pod_obj],rbx

  e.cmp_byte0 (&cave->pod_aim); auto off  = e.jcc8 (cc_e);
  e.cmp_byte0 (&cave->pod_ok);  auto none = e.jcc8 (cc_e);
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x05 }); e.rip (&cave->pod_len);               // movss xmm0,[pod_len]
  e.bytes ({ 0xC6, 0x05 }); e.rip (&cave->pod_use, 1); e.bytes ({ 0x01 });    // mov byte [pod_use],1
  e.bind8 (other);
  e.bind8 (off);
  e.bind8 (none);
  e.jmp   (site + 0x08);

  return stub;
}

// The shots' direction (site_podshot): its getter calls target this instead, which returns the
//   cursor's value (length, yaw or screen angle) for the player's input while the Pod's cursor aim
//     runs (pod_live: the 2D views), else runs the game's getter.  rcx = the input.
uint8_t*
BuildPodShotStub (emitter_s& e, const float* value, const uint8_t* getter)
{
  uint8_t* stub = e.p;

  e.bytes ({ 0x48, 0x3B, 0x0D }); e.rip (&cave->pod_input);                   // cmp rcx,[pod_input]
  auto other = e.jcc8 (cc_ne);
  e.cmp_byte0 (&cave->pod_aim);  auto off  = e.jcc8 (cc_e);
  e.cmp_byte0 (&cave->pod_ok);   auto none = e.jcc8 (cc_e);
  e.cmp_byte0 (&cave->pod_live); auto idle = e.jcc8 (cc_e);
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x05 }); e.rip (value);                        // movss xmm0,[value]
  e.bytes ({ 0xC3 });                                                          // ret
  e.bind8 (other);
  e.bind8 (off);
  e.bind8 (none);
  e.bind8 (idle);
  e.jmp   (getter);

  return stub;
}

// The camera-plane aim's angle getter (called twice, site_podaim + 5Dh and + C3h): the call targets
//   this instead, which returns the cursor's screen angle while the length stub took this frame's aim.
uint8_t*
BuildPodScreenStub (emitter_s& e, const uint8_t* getter)
{
  uint8_t* stub = e.p;

  e.cmp_byte0 (&cave->pod_use); auto game = e.jcc8 (cc_e);
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x05 }); e.rip (&cave->pod_screen);            // movss xmm0,[pod_screen]
  e.bytes ({ 0xC3 });                                                          // ret
  e.bind8 (game);
  e.jmp   (getter);

  return stub;
}

// The yaw aim's angle getter (site_podaim + 4Ah: mov rcx,rsi | call angle | movaps xmm1,xmm0, then
//   jmp turn at +55h): the cursor's yaw while the length stub took this frame's aim.
uint8_t*
BuildPodAngleStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  const uint8_t* angle = DecodeRipTarget (site + 0x4D, 1, 5);

  e.cmp_byte0 (&cave->pod_use); auto game = e.jcc8 (cc_e);
  e.bytes ({ 0xF3, 0x0F, 0x10, 0x0D }); e.rip (&cave->pod_angle);             // movss xmm1,[pod_angle]
  e.jmp   (site + 0x55);
  e.bind8 (game);
  e.bytes ({ 0x48, 0x8B, 0xCE });                                              // mov rcx,rsi (displaced)
  e.call  (angle);
  e.bytes ({ 0x0F, 0x28, 0xC8 });                                              // movaps xmm1,xmm0
  e.jmp   (site + 0x55);

  return stub;
}

// The UI frame time (seconds), found through site_uitime: unlike the world time step, it keeps
//   running while a menu is open
uint8_t* ui_frame_time = nullptr;

// Menu key repeat (keyboard or gamepad): the counter goes up by the time step x 256 (256 per
//   frame at 60 FPS) and is compared to the delay and interval x 256, or runs the game's own
//     code (+1, unscaled) when off.  rax, rcx and xmm0 are free at both sites (the frame time
//       getter is a leaf using them); the gamepad's held mask (edx) is kept.
//  * The step is the UI frame time (seconds) x 60 when found: the world time step stays
//      frozen while a menu is open (e.g. 0.336), so held keys repeated after 39, then every
//        9 frames at any frame rate.  The world step is only the fallback.
static float repeat_consts [4] = { 0.1f, 4.0f, 256.0f, 60.0f }; // step min, step max, scale, s -> step

uint8_t*
BuildRepeatStub (emitter_s& e, uint8_t* site, bool gamepad, uint8_t* ui_time)
{
  uint8_t* timer  = DecodeRipTarget (site_frametime.addr,     3, 7);
  uint8_t* getter = DecodeRipTarget (site_frametime.addr + 7, 1, 5);

  // The constants live in the cave (rip-relative reach)
  auto* consts = reinterpret_cast <float *> (e.p);
  memcpy (consts, repeat_consts, sizeof (repeat_consts));
  e.p += sizeof (repeat_consts);

  uint8_t* stub = e.p;

  uint8_t *count, *delay, *interval, *no_repeat, *repeat;

  if (gamepad)
  {
    count     = nullptr; // [rbx+30h]
    delay     = DecodeRipTarget (site + 0x03, 2, 6);
    interval  = DecodeRipTarget (site + 0x12, 3, 7);
    no_repeat = site + 0x29; // also where a repeat continues
    repeat    = no_repeat;
  }

  else
  {
    count     = DecodeRipTarget (site + 0x00, 2, 6);
    delay     = DecodeRipTarget (site + 0x06, 2, 6);
    interval  = DecodeRipTarget (site + 0x18, 2, 6);
    no_repeat = (site + 0x18) + static_cast <int8_t> (site [0x17]);
    repeat    = site + 0x2C;
  }

  // eax = flag ? round (clamp (step) * 256) : 1
  e.bytes ({ 0xB8, 0x01, 0x00, 0x00, 0x00 });                    // mov eax,1
  e.cmp_byte0 (&cave->menu_repeat);
  auto have_inc = e.jcc8 (cc_e);
  if (ui_time != nullptr)
  {
    e.bytes ({ 0xF3, 0x0F, 0x10, 0x05 }); e.rip (ui_time);        // movss xmm0,[UI frame time]
    e.bytes ({ 0xF3, 0x0F, 0x59, 0x05 }); e.rip (&consts [3]);    // mulss xmm0,[60]
  }
  else
  {
    e.bytes ({ 0x48, 0x8D, 0x0D }); e.rip (timer);                // lea rcx,[timer]
    e.call  (getter);                                             // call frame time -> xmm0
  }
  e.bytes ({ 0xF3, 0x0F, 0x5F, 0x05 }); e.rip (&consts [0]);      // maxss xmm0,[min]
  e.bytes ({ 0xF3, 0x0F, 0x5D, 0x05 }); e.rip (&consts [1]);      // minss xmm0,[max]
  e.bytes ({ 0xF3, 0x0F, 0x59, 0x05 }); e.rip (&consts [2]);      // mulss xmm0,[256]
  e.bytes ({ 0xF3, 0x0F, 0x2D, 0xC0 });                           // cvtss2si eax,xmm0
  e.bind8 (have_inc);

  // eax = count += eax
  if (gamepad)
  {
    e.bytes ({ 0x03, 0x43, 0x30 });                               // add eax,[rbx+30h]
    e.bytes ({ 0x89, 0x43, 0x30 });                               // mov [rbx+30h],eax
  }
  else
  {
    e.bytes ({ 0x03, 0x05 }); e.rip (count);                      // add eax,[count]
    e.bytes ({ 0x89, 0x05 }); e.rip (count);                      // mov [count],eax
  }

  // ecx = delay (x 256)
  e.bytes ({ 0x8B, 0x0D }); e.rip (delay);                        // mov ecx,[delay]
  e.cmp_byte0 (&cave->menu_repeat);
  auto delay_unscaled = e.jcc8 (cc_e);
  e.bytes ({ 0xC1, 0xE1, 0x08 });                                 // shl ecx,8
  e.bind8 (delay_unscaled);
  e.bytes ({ 0x3B, 0xC1 });                                       // cmp eax,ecx
  e.jcc   (cc_be, no_repeat);

  // interval (x 256): edx (keyboard) or r8d (gamepad, edx is its held mask)
  if (gamepad) { e.bytes ({ 0x44, 0x8B, 0x05 }); e.rip (interval); } // mov r8d,[interval]
  else         { e.bytes ({ 0x8B, 0x15 });       e.rip (interval); } // mov edx,[interval]
  e.cmp_byte0 (&cave->menu_repeat);
  auto interval_unscaled = e.jcc8 (cc_e);
  if (gamepad)   e.bytes ({ 0x41, 0xC1, 0xE0, 0x08 });           // shl r8d,8
  else           e.bytes ({ 0xC1, 0xE2, 0x08 });                 // shl edx,8
  e.bind8 (interval_unscaled);
  if (gamepad)   e.bytes ({ 0x41, 0x03, 0xC8 });                 // add ecx,r8d
  else           e.bytes ({ 0x03, 0xCA });                       // add ecx,edx
  e.bytes ({ 0x3B, 0xC1 });                                       // cmp eax,ecx
  e.jcc   (cc_b, no_repeat);

  // Repeat: count -= interval
  if (gamepad)
  {
    e.bytes ({ 0x41, 0x2B, 0xC0 });                               // sub eax,r8d
    e.bytes ({ 0x89, 0x53, 0x2C });                               // mov [rbx+2Ch],edx (repeat = held)
    e.bytes ({ 0x89, 0x43, 0x30 });                               // mov [rbx+30h],eax
    e.jmp   (repeat);
  }
  else
  {
    e.bytes ({ 0x2B, 0xC2 });                                     // sub eax,edx
    e.bytes ({ 0x89, 0x05 }); e.rip (count);                      // mov [count],eax
    e.jmp   (repeat);
  }

  return stub;
}

// Debug menu opener: when FAR's key was pressed this frame, consumes it and goes straight to
//   the open path (past both gamepad tests); otherwise runs the game's own tests.
uint8_t*
BuildDebugMenuStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub    = e.p;
  uint8_t* pressed = DecodeRipTarget (site, 2, 10);
  uint8_t* skip    = (site + 0x0C) + static_cast <int8_t> (site [0x0B]);

  e.cmp_byte0 (&cave->debug_menu);
  auto orig = e.jcc8 (cc_e);
  e.clr_byte  (&cave->debug_menu);
  e.jmp       (site + 0x18);                                     // open path

  e.bind8 (orig);
  e.bytes ({ 0xF7, 0x05 }); e.rip (pressed, 4);                  // test [pressed],10000200h
  e.bytes ({ 0x00, 0x02, 0x00, 0x10 });
  e.jcc   (cc_e, skip);
  e.jmp   (site + 0x0C);                                         // held test

  return stub;
}

// Pause decision: when FAR's key is armed, consumes it and picks the Pause Menu (ecx = 0)
//   instead of the Pause Screen (ecx = 4)
uint8_t*
BuildPauseMenuStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  e.cmp_byte0 (&cave->pause_menu);
  auto orig = e.jcc8 (cc_e);
  e.clr_byte  (&cave->pause_menu);
  e.bytes     ({ 0x33, 0xC9 });                                  // xor ecx,ecx: Pause Menu
  e.jmp       (site + 5);

  e.bind8 (orig);
  e.bytes ({ 0xB9, 0x04, 0x00, 0x00, 0x00 });                    // mov ecx,4: Pause Screen
  e.jmp   (site + 5);

  return stub;
}

// Loading screens: each stub runs the game's own instruction, and while FAR's setting is on and
//   a load runs ([not loading] == 0), its faster version instead.
constexpr int   LoadTypeChars = 8;     // Characters typed per step, not 1
constexpr float LoadWaitSteps = 20.0f; // Countdown after the last line, not 110 (0.33 s, not 1.8 s)
constexpr float LoadUISpeed   = 4.0f;  // UI animation speed (intro and outro: 0.4 s, not 1.5 s)

// cmp byte [fast_screens],0 | je orig | cmp dword [not loading],0 | jne orig; returns the two jumps
std::pair <uint8_t *, uint8_t *>
EmitLoadCheck (emitter_s& e, uint8_t* not_loading)
{
  e.cmp_byte0 (&cave->fast_screens);
  auto off = e.jcc8 (cc_e);
  e.bytes ({ 0x83, 0x3D }); e.rip (not_loading, 1); e.bytes ({ 0x00 }); // cmp dword [not loading],0
  auto run = e.jcc8 (cc_ne);

  return { off, run };
}

uint8_t*
BuildLoadTypeStub (emitter_s& e, uint8_t* site, uint8_t* not_loading)
{
  uint8_t* stub = e.p;

  auto [off, run] = EmitLoadCheck (e, not_loading);
  e.bytes ({ 0x83, 0x86, 0xD4, 0x04, 0x00, 0x00,                 // add dword [rsi+4D4h],8
             static_cast <uint8_t> (LoadTypeChars) });
  e.jmp   (site + 6);

  e.bind8 (off);
  e.bind8 (run);
  e.bytes ({ 0xFF, 0x86, 0xD4, 0x04, 0x00, 0x00 });              // inc dword [rsi+4D4h]
  e.jmp   (site + 6);

  return stub;
}

uint8_t*
BuildLoadWaitStub (emitter_s& e, uint8_t* site, uint8_t* not_loading)
{
  uint8_t* stub = e.p;

  uint32_t steps;
  memcpy (&steps, &LoadWaitSteps, 4);

  e.bytes ({ 0xC7, 0x83, 0x9C, 0x00, 0x00, 0x00 });              // mov dword [rbx+9Ch],110.0
  e.bytes ({ site [6], site [7], site [8], site [9] });

  auto [off, run] = EmitLoadCheck (e, not_loading);
  e.bytes ({ 0xC7, 0x83, 0x9C, 0x00, 0x00, 0x00 });              // mov dword [rbx+9Ch],20.0
  e.i32   (steps);

  e.bind8 (off);
  e.bind8 (run);
  e.jmp   (site + 10);

  return stub;
}

uint8_t*
BuildUITimeStub (emitter_s& e, uint8_t* site, uint8_t* not_loading)
{
  uint8_t* ui_time = DecodeRipTarget (site, 4, 8);

  // The constant lives in the cave (rip-relative reach)
  auto* speed = reinterpret_cast <float *> (e.p);
       *speed = LoadUISpeed;
  e.p += 16;

  uint8_t* stub = e.p;

  e.bytes ({ 0xF3, 0x0F, 0x10, 0x0D }); e.rip (ui_time);          // movss xmm1,[UI frame time]

  auto [off, run] = EmitLoadCheck (e, not_loading);
  e.bytes ({ 0xF3, 0x0F, 0x59, 0x0D }); e.rip (speed);            // mulss xmm1,[speed]

  e.bind8 (off);
  e.bind8 (run);
  e.jmp   (site + 8);

  return stub;
}

// Camera turn: skips the 800 stick clamp when fixed
uint8_t*
BuildTurnStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  uint8_t* clamp = DecodeRipTarget (site, 4, 8);

  e.cmp_byte0 (&cave->camera_fix);
  auto skip = e.jcc32 (cc_ne);
  e.bytes ({ 0xF3, 0x0F, 0x5D, 0x35 });       e.rip (clamp); // minss xmm6,[clamp]
  e.bytes ({ 0xF3, 0x44, 0x0F, 0x5D, 0x0D }); e.rip (clamp); // minss xmm9,[clamp]
  e.bind32 (skip);
  e.jmp    (site + 0x11);

  return stub;
}

// Camera smoothing: after the game's eye smoothing step, applies only this frame's
//   mouse rotation to the eye, keeping the smoothed distance (no chord cutting).
uint8_t*
BuildCameraStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  uint8_t* vec_add = DecodeRipTarget (site, 1, 5);

  e.call  (vec_add);                                                   // original call

  e.bytes ({ 0x0F, 0x10, 0x8F, 0x40, 0x01, 0x00, 0x00 });              // movups xmm1,[rdi+140h]
  e.bytes ({ 0x0F, 0x10, 0x97, 0x50, 0x01, 0x00, 0x00 });              // movups xmm2,[rdi+150h]
  e.bytes ({ 0x0F, 0x5C, 0xCA });                                      // subps  xmm1,xmm2  (D)
  e.bytes ({ 0x0F, 0x28, 0x15 }); e.rip (&cave->camera_prev);          // movaps xmm2,[prev]
  e.bytes ({ 0x0F, 0x29, 0x0D }); e.rip (&cave->camera_prev);          // movaps [prev],xmm1
  e.bytes ({ 0x0F, 0x5C, 0xCA });                                      // subps  xmm1,xmm2  (delta)

  e.cmp_byte0 (&cave->camera_fix);
  auto done0 = e.jcc32 (cc_e);
  e.cmp_byte0 (&cave->mouse_moved);
  e.clr_byte  (&cave->mouse_moved);                                    // (mov keeps flags)
  auto done1 = e.jcc32 (cc_e);

  e.bytes ({ 0x0F, 0x10, 0x87, 0xF0, 0x00, 0x00, 0x00 });              // movups xmm0,[rdi+F0h]  (S)
  e.bytes ({ 0x0F, 0x10, 0xA7, 0x00, 0x01, 0x00, 0x00 });              // movups xmm4,[rdi+100h] (T)
  e.bytes ({ 0x0F, 0x28, 0xD0 });                                      // movaps xmm2,xmm0
  e.bytes ({ 0x0F, 0x5C, 0xD4 });                                      // subps  xmm2,xmm4      (O)
  e.bytes ({ 0x0F, 0x28, 0xDA });                                      // movaps xmm3,xmm2
  e.bytes ({ 0x0F, 0x58, 0xD9 });                                      // addps  xmm3,xmm1      (O')
  e.bytes ({ 0x66, 0x0F, 0x3A, 0x40, 0xD2, 0x7F });                    // dpps   xmm2,xmm2,7Fh  |O|^2
  e.bytes ({ 0x0F, 0x28, 0xEB });                                      // movaps xmm5,xmm3
  e.bytes ({ 0x66, 0x0F, 0x3A, 0x40, 0xED, 0x7F });                    // dpps   xmm5,xmm5,7Fh  |O'|^2
  e.bytes ({ 0x0F, 0x5E, 0xD5 });                                      // divps  xmm2,xmm5
  e.bytes ({ 0x0F, 0x51, 0xD2 });                                      // sqrtps xmm2,xmm2
  e.bytes ({ 0x0F, 0x59, 0xDA });                                      // mulps  xmm3,xmm2
  e.bytes ({ 0x0F, 0x58, 0xDC });                                      // addps  xmm3,xmm4
  e.bytes ({ 0x66, 0x0F, 0x3A, 0x0C, 0xC3, 0x07 });                    // blendps xmm0,xmm3,7 (keep w)
  e.bytes ({ 0x0F, 0x11, 0x87, 0xF0, 0x00, 0x00, 0x00 });              // movups [rdi+F0h],xmm0

  e.bind32 (done0);
  e.bind32 (done1);
  e.jmp    (site + 0x05);

  return stub;
}

//////////////////////////////////////////////////////////////////////////////
// Player input update hook (polls keys once per game frame, triggers Taunt)
//////////////////////////////////////////////////////////////////////////////
using PlayerInputUpdate_pfn = int64_t (__fastcall *)(void* input, void* ctx, float a, float b);
      PlayerInputUpdate_pfn
      PlayerInputUpdate_Original = nullptr;

constexpr ptrdiff_t PlayerFromInput  = 0xCA0;
constexpr ptrdiff_t PlayerState      = 0x670;
constexpr ptrdiff_t PlayerCharacter  = 0x5B8;
constexpr uint32_t  State_Taunt      = 0x14;
constexpr size_t    VTable_SetState  = 0x90 / sizeof (void *);

void
UpdateKeyFlags (bool& taunt_held)
{
  const bool keys = CanReadKeys ();

  cave->dodge_held = (keys && IsKeyHeld (settings.dodge_key))   ? 1 : 0;
#if 0 // Self-Destruct is the game's "B-Mode" key
  cave->sd_held    = (keys && IsKeyHeld (settings.suicide_key)) ? 1 : 0;
#endif
  taunt_held       = (keys && IsKeyHeld (settings.taunt_key));
}

void
TryTaunt (void* input)
{
  __try
  {
    auto* player =
      static_cast <uint8_t *> (input) - PlayerFromInput;

    const uint32_t character = *reinterpret_cast <uint32_t *> (player + PlayerCharacter);
    const uint32_t state     = *reinterpret_cast <uint32_t *> (player + PlayerState);

    // Only A2 has this taunt; only start it from idle or movement
    if ((character - 0x10100) > 1 || state > 2)
      return;

    using SetState_pfn = int64_t (__fastcall *)(void*, uint32_t, uint32_t, uint32_t, uint32_t);

    auto** vtable =
      *reinterpret_cast <void ***> (player);

    reinterpret_cast <SetState_pfn> (vtable [VTable_SetState])
      (player, State_Taunt, 0, 0, 0);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
  }
}

//////////////////////////////////////////////////////////////////////////////
// Hacking: aim at the mouse cursor
//
//  The cursor's ray (unprojected through the current camera) meets the floor at the ship's
//    height; the ship aims from its position toward that point (yaw = atan2 (dx, dz), as the
//      game's own aim at a target).  The mouse is the aim device once it moves, until the
//        gamepad's stick is used.  Runs after the ship's input update; the ship's aim stub
//          (BuildHackAimStub) hands hack_angle to the game while hack_ok is set.
//
//  Turn modes (the game hides and centers the cursor, see BuildHackLockStub): the mouse turns an
//    aim direction on screen, and the ship aims at a point that way from its position on screen,
//      keeping its aim while the mouse rests.  Steering turns it toward the direction of movement
//        by the distance moved; Knob turns it by the movement around the ship only.  (The game's own mouse aim turns this frame's movement into
//        a stick (built with the ship's own rotation as its frame), so it never held a direction.)
//////////////////////////////////////////////////////////////////////////////
void
UpdateHackingAim (void* input)
{
  if (cave == nullptr || cave->hack_aim == 0 || hack_aim.camera == nullptr)
    return;

  if (cave->hack_live == 0)
  {
    cave->hack_ok  = 0;
    hack_aim.mouse = false;
    hack_aim.turned = false;
    return;
  }

  if (input == nullptr || input != cave->hack_input)
    return;

  cave->hack_live = cave->hack_live - 1;

  __try
  {
    auto* in = static_cast <uint8_t *> (input);

    const float dx  = *reinterpret_cast <float *> (in + hack_aim.mouse_off + 0xE4);
    const float dy  = *reinterpret_cast <float *> (in + hack_aim.mouse_off + 0xE8);
    const float pad = *reinterpret_cast <float *> (in + hack_aim.pad_len);

    if (pad > 0.0f)                    hack_aim.mouse = false;
    else if (dx != 0.0f || dy != 0.0f) hack_aim.mouse = true;

    const bool stick = (cave->hack_aim == 1);

    if (stick)
    {
      const float d = std::sqrt (dx * dx + dy * dy);

      if (! hack_aim.mouse)
        hack_aim.turned = false;

      else if (std::isfinite (d) && d > 0.0f)
      {
        // The first movement sets the direction
        if (! hack_aim.turned)
        {
          hack_aim.theta  = std::atan2 (dy, dx);
          hack_aim.turned = true;
        }

#if 0 // Steering: disabled, it felt disruptive (hard to tell where the aim would end up)
        // Steering: the aim turns toward the direction of movement, by the distance moved
        else if (! hack_aim.knob)
        {
          constexpr float pi = 3.14159265f;

          float diff = std::remainder (std::atan2 (dy, dx) - hack_aim.theta, 2.0f * pi);

          const float step = std::min (std::fabs (diff), d / hack_aim.radius);

          hack_aim.theta += std::copysign (step, diff);
        }
#endif

        // Knob: only movement around the ship turns the aim (its tangential part)
        else
        {
          const float t = std::cos (hack_aim.theta) * dy - std::sin (hack_aim.theta) * dx;

          hack_aim.theta += t / hack_aim.radius;
        }

        hack_aim.theta = std::remainder (hack_aim.theta, 2.0f * 3.14159265f);
      }
    }

    const uint8_t* camera = *hack_aim.camera;
    HWND           hwnd   = game_window.hWnd;

    POINT cursor = { };
    RECT  client = { };

    if ( (! hack_aim.mouse) || camera == nullptr || (! IsWindow (hwnd)) ||
         (! GetCursorPos (&cursor)) || (! ScreenToClient (hwnd, &cursor)) ||
         (! GetClientRect (hwnd, &client)) || client.right <= 0 || client.bottom <= 0 )
    {
      cave->hack_ok = 0;
      return;
    }

    float nx = 2.0f * (static_cast <float> (cursor.x) + 0.5f) / static_cast <float> (client.right)  - 1.0f;
    float ny = 1.0f - 2.0f * (static_cast <float> (cursor.y) + 0.5f) / static_cast <float> (client.bottom);

    DirectX::XMFLOAT4X4 vp_f;
    memcpy (&vp_f, camera + 0x80, sizeof (vp_f));

    const float* ship = reinterpret_cast <float *> (in - hack_aim.input_off + 0x50);

    // Turn modes: a point in the aim's direction, a quarter of the screen's height from the ship
    if (stick)
    {
      if (! hack_aim.turned)
      {
        cave->hack_ok = 0; // Not moved yet: the game's own aim
        return;
      }

      DirectX::XMFLOAT3 s;
      DirectX::XMStoreFloat3 (&s, DirectX::XMVector3TransformCoord (DirectX::XMVectorSet (ship [0], ship [1], ship [2], 1.0f),
                                                                    DirectX::XMLoadFloat4x4 (&vp_f)));

      const float aspect = static_cast <float> (client.right) / static_cast <float> (client.bottom);

      nx = s.x + 0.5f * std::cos (hack_aim.theta) / aspect;
      ny = s.y - 0.5f * std::sin (hack_aim.theta);
    }

    DirectX::XMVECTOR det;
    const DirectX::XMMATRIX inv =
      DirectX::XMMatrixInverse (&det, DirectX::XMLoadFloat4x4 (&vp_f));

    if (std::fabs (DirectX::XMVectorGetX (det)) < 1e-12f)
    {
      cave->hack_ok = 0;
      return;
    }

    // Two points on the cursor's ray (any two depths: the depth convention does not matter)
    DirectX::XMFLOAT3 p0, p1;
    DirectX::XMStoreFloat3 (&p0, DirectX::XMVector3TransformCoord (DirectX::XMVectorSet (nx, ny, 0.25f, 1.0f), inv));
    DirectX::XMStoreFloat3 (&p1, DirectX::XMVector3TransformCoord (DirectX::XMVectorSet (nx, ny, 0.75f, 1.0f), inv));

    const float ry = p1.y - p0.y;

    if (std::fabs (ry) < 1e-6f || (! std::isfinite (ry)))
    {
      cave->hack_ok = 0;
      return;
    }

    const float t  = (ship [1] - p0.y) / ry;
    const float ax = p0.x + t * (p1.x - p0.x) - ship [0];
    const float az = p0.z + t * (p1.z - p0.z) - ship [2];

    // On the ship itself: keep the last angle
    if (std::isfinite (ax) && std::isfinite (az) && (ax * ax + az * az) > 1e-4f)
    {
      cave->hack_angle = std::atan2 (ax, az);
      cave->hack_ok    = 1;
    }
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    cave->hack_ok = 0;
  }
}

//////////////////////////////////////////////////////////////////////////////
// Pod: aim at the mouse cursor in the 2D views (side and top-down)
//
//  The cursor's ray meets a plane through the Pod: the floor when the camera looks down steeply,
//    else the upright plane facing the camera (side views: left / right of the Pod).  The Pod aims
//      along the floor toward that point (its aim is a yaw).  The mouse is the aim device once it
//        moves, until the gamepad's stick is used.  Runs after the player's input update; the
//          Pod's stubs (BuildPodAimStub, BuildPodAngleStub) hand pod_angle to the game.  Side views
//            that aim in the camera's plane (the game's 2D flag) take the screen angle from the Pod
//              to the cursor instead (pod_screen, BuildPodScreenStub): left or right of the Pod.
//////////////////////////////////////////////////////////////////////////////
void
UpdatePodAim (void* input)
{
  if (cave == nullptr || cave->pod_aim == 0 || hack_aim.camera == nullptr || input == nullptr)
    return;

  __try
  {
    auto* in = static_cast <uint8_t *> (input);

    const float dx  = *reinterpret_cast <float *> (in + hack_aim.mouse_off + 0xE4);
    const float dy  = *reinterpret_cast <float *> (in + hack_aim.mouse_off + 0xE8);
    const float pad = *reinterpret_cast <float *> (in + hack_aim.pad_len);

    // The player's input is the one the mouse moves (the Pod stub only takes this one's Pod)
    if (dx != 0.0f || dy != 0.0f)
      cave->pod_input = input;

    if (input != cave->pod_input)
      return;

    if (cave->pod_live == 0)
    {
      cave->pod_ok  = 0;
      pod_aim.mouse = false;
      return;
    }

    cave->pod_live = cave->pod_live - 1;

    if (pad > 0.0f)                    pod_aim.mouse = false;
    else if (dx != 0.0f || dy != 0.0f) pod_aim.mouse = true;

    const uint8_t* camera = *hack_aim.camera;
    const uint8_t* pod    = static_cast <const uint8_t *> (cave->pod_obj);
    HWND           hwnd   = game_window.hWnd;

    POINT cursor = { };
    RECT  client = { };

    if ( (! pod_aim.mouse) || camera == nullptr || pod == nullptr || (! IsWindow (hwnd)) ||
         (! GetCursorPos (&cursor)) || (! ScreenToClient (hwnd, &cursor)) ||
         (! GetClientRect (hwnd, &client)) || client.right <= 0 || client.bottom <= 0 )
    {
      cave->pod_ok = 0;
      return;
    }

    const float nx = 2.0f * (static_cast <float> (cursor.x) + 0.5f) / static_cast <float> (client.right)  - 1.0f;
    const float ny = 1.0f - 2.0f * (static_cast <float> (cursor.y) + 0.5f) / static_cast <float> (client.bottom);

    DirectX::XMFLOAT4X4 vp_f;
    memcpy (&vp_f, camera + 0x80, sizeof (vp_f));

    DirectX::XMVECTOR det;
    const DirectX::XMMATRIX inv =
      DirectX::XMMatrixInverse (&det, DirectX::XMLoadFloat4x4 (&vp_f));

    if (std::fabs (DirectX::XMVectorGetX (det)) < 1e-12f)
    {
      cave->pod_ok = 0;
      return;
    }

    using namespace DirectX;

    // The cursor's ray and the view's center ray (any two depths: the depth convention does not matter)
    const XMVECTOR p0 = XMVector3TransformCoord (XMVectorSet (nx,   ny,   0.25f, 1.0f), inv);
    const XMVECTOR p1 = XMVector3TransformCoord (XMVectorSet (nx,   ny,   0.75f, 1.0f), inv);
    const XMVECTOR c0 = XMVector3TransformCoord (XMVectorSet (0.0f, 0.0f, 0.25f, 1.0f), inv);
    const XMVECTOR c1 = XMVector3TransformCoord (XMVectorSet (0.0f, 0.0f, 0.75f, 1.0f), inv);

    const XMVECTOR ray  = XMVectorSubtract (p1, p0);
    const XMVECTOR view = XMVector3Normalize (XMVectorSubtract (c1, c0));

    const float* pos = reinterpret_cast <const float *> (pod + 0x50);
    const XMVECTOR origin = XMVectorSet (pos [0], pos [1], pos [2], 1.0f);

    // Steep (top-down): the floor; else the upright plane facing the camera
    XMVECTOR normal =
      std::fabs (XMVectorGetY (view)) > 0.5f ? XMVectorSet (0.0f, 1.0f, 0.0f, 0.0f)
                                             : XMVector3Normalize (XMVectorSet (XMVectorGetX (view), 0.0f, XMVectorGetZ (view), 0.0f));

    const float denom = XMVectorGetX (XMVector3Dot (ray, normal));

    if (std::fabs (denom) < 1e-6f || (! std::isfinite (denom)))
    {
      cave->pod_ok = 0;
      return;
    }

    const float    t   = XMVectorGetX (XMVector3Dot (XMVectorSubtract (origin, p0), normal)) / denom;
    const XMVECTOR hit = XMVectorAdd (p0, XMVectorScale (ray, t));

    const float ax = XMVectorGetX (hit) - pos [0];
    const float az = XMVectorGetZ (hit) - pos [2];

    // The camera-plane aim: the screen angle from the Pod to the cursor, its sign picks the side
    //   (0 up, +pi/2 left, as the game's stick angle: tested, +pi/2 turned the Pod screen-left)
    XMFLOAT4 s;
    XMStoreFloat4 (&s, XMVector4Transform (origin, XMLoadFloat4x4 (&vp_f)));

    const float aspect = static_cast <float> (client.right) / static_cast <float> (client.bottom);

    if (s.w > 1e-6f)
    {
      const float sx = (nx - s.x / s.w) * aspect;
      const float sy =  ny - s.y / s.w;

      // Straight above or below the Pod: keep the last side
      if (std::isfinite (sx) && std::isfinite (sy) && std::fabs (sx) > 1e-3f)
        cave->pod_screen = std::atan2 (-sx, sy);
    }

    // On the Pod itself (or straight above it in a side view): keep the last angle
    if (std::isfinite (ax) && std::isfinite (az) && (ax * ax + az * az) > 1e-4f)
    {
      cave->pod_angle = std::atan2 (ax, az);
      cave->pod_ok    = 1;
    }
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    cave->pod_ok = 0;
  }
}

int64_t
__fastcall
PlayerInputUpdate_Detour (void* input, void* ctx, float a, float b)
{
  static bool taunt_prev = false;
         bool taunt_held = false;

  if (cave != nullptr)
    UpdateKeyFlags (taunt_held);

  const int64_t ret =
    PlayerInputUpdate_Original (input, ctx, a, b);

  if (input != nullptr)
  {
    player_input      = input;
    player_input_tick = GetTickCount64 ();
    player_input_seen = true;
  }

  UpdateHackingAim (input);
  UpdatePodAim     (input);

  if (taunt_held && (! taunt_prev) && input != nullptr)
    TryTaunt (input);

  taunt_prev = taunt_held;

  return ret;
}

//////////////////////////////////////////////////////////////////////////////
// Next / Previous Pod program keys
//
//  The game steps the Pod program on bit 0x200 (next) / 0x400 (previous) of the player's
//    "pressed" input word, which it rebuilds every frame.  On the keyboard it sets them only for
//    Alt + its Left / Right keys, with Alt hard-wired.  These keys set them for one frame.
//////////////////////////////////////////////////////////////////////////////
using PlayerInputBits_pfn = void (__fastcall *)(void* input);
      PlayerInputBits_pfn PlayerInputBits_Original = nullptr;

constexpr ptrdiff_t Input_Pressed  = 0x73C; // The "pressed" input word
constexpr ptrdiff_t Input_Keyboard = 0x720; // The keyboard drives this player
constexpr uint32_t  Input_PodNext  = 0x200;
constexpr uint32_t  Input_PodPrev  = 0x400;

void
PodKeys_Apply (uint8_t* input)
{
  static bool next_prev = false,
              prev_prev = false;

  __try
  {
    if (*reinterpret_cast <uint32_t *> (input + Input_Keyboard) == 0)
      return;

    const bool keys = CanReadKeys ();
    const bool next = keys && IsKeyHeld (settings.pod_next_key);
    const bool prev = keys && IsKeyHeld (settings.pod_prev_key);

    auto& pressed =
      *reinterpret_cast <uint32_t *> (input + Input_Pressed);

    if (next && (! next_prev)) pressed |= Input_PodNext;
    if (prev && (! prev_prev)) pressed |= Input_PodPrev;

    next_prev = next;
    prev_prev = prev;
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
  }
}

// The selector's "other input: hide now" check
using PodSelectorHide_pfn = int (__fastcall *)(void);
      PodSelectorHide_pfn PodSelectorHide_Original = nullptr;

int
__fastcall
PodSelectorHide_Detour (void)
{
  // Like Alt + Left / Right, the Pod program keys keep the selector on screen
  if ( CanReadKeys () && ( IsKeyHeld (settings.pod_next_key) ||
                           IsKeyHeld (settings.pod_prev_key) ) )
    return 0;

  return
    PodSelectorHide_Original ();
}

// The game keeps a nominal size for each render target and rescales it in place, rounding down,
//   when the resolution changes. A trip through a size that doesn't divide evenly (such as a
//   Remote Desktop session) leaves the full-screen targets at 1920x1077 and their half / quarter
//   size copies at 960x537 / 480x267 for good, while the depth buffer is always made at the real
//   1920x1080. D3D11 refuses to bind a depth buffer whose size differs from the render targets',
//   so the game draws without depth testing (yellow haze, far objects over near ones).
//
// The descriptor (rcx) holds, at negative offsets: the nominal width / height (-38h / -34h), a
//   flag that the nominal size is relative to a reference size (-10h) and that reference width /
//   height (-0Ch / -08h); the size used is nominal x current resolution / reference. A nominal
//   size a few pixels short of the reference, or of half or a quarter of it, is put back.
using RenderTargetSetup_pfn = uintptr_t (__fastcall *)(uint8_t* desc, void* renderer, void* a3, void* a4);
      RenderTargetSetup_pfn RenderTargetSetup_Original = nullptr;

uintptr_t
__fastcall
RenderTargetSetup_Detour (uint8_t* desc, void* renderer, void* a3, void* a4)
{
  auto* nominal  = reinterpret_cast <uint32_t *>       (desc - 0x38); // width, height
  auto  relative = *reinterpret_cast <const uint32_t *> (desc - 0x10);
  auto* ref      = reinterpret_cast <const uint32_t *> (desc - 0x0C); // width, height

  constexpr uint32_t max_loss = 8; // Pixels lost to rounding that are put back

  if (relative != 0 && ref [0] != 0 && ref [1] != 0)
  {
    for ( uint32_t shift = 0; shift <= 2; ++shift )
    {
      const uint32_t w = ref [0] >> shift,
                     h = ref [1] >> shift;

      // Only exact fractions of the reference size
      if ((w << shift) != ref [0] || (h << shift) != ref [1])
        break;

      if ( nominal [0] <= w && w - nominal [0] <= max_loss &&
           nominal [1] <= h && h - nominal [1] <= max_loss )
      {
        if (nominal [0] != w || nominal [1] != h)
        {
          SK_LOGi0 ( L"Render target size %ux%u (reference %ux%u) repaired to %ux%u",
                       nominal [0], nominal [1], ref [0], ref [1], w, h );

          nominal [0] = w;
          nominal [1] = h;
        }

        break;
      }
    }
  }

  return
    RenderTargetSetup_Original (desc, renderer, a3, a4);
}

void
__fastcall
PlayerInputBits_Detour (void* input)
{
  PlayerInputBits_Original (input);

  if (input != nullptr)
    PodKeys_Apply (static_cast <uint8_t *> (input));
}

//////////////////////////////////////////////////////////////////////////////
// Mouse buttons in the game's key bindings
//////////////////////////////////////////////////////////////////////////////

// call rel32 from 'site' to 'target', NOP-padding the remainder of 'len'
void
WriteCall (uint8_t* site, const void* target, size_t len)
{
  WriteJump (site, target, len);
  WriteByte (site, 0xE8);
}

// Key icons: each place that builds a key's icon name does
//   mov r9d,eax (the key number) | lea r8,["key_%03d"]   (10 bytes)
// and calls this instead, which uses the middle mouse icon for the mouse buttons.
uint8_t*
BuildIconStub (emitter_s& e, const uint8_t* key_fmt, const uint8_t* mouse_icon)
{
  auto* stub = e.p;

  e.bytes ({ 0x44, 0x8B, 0xC8 });                    // mov r9d, eax
  e.bytes ({ 0x4C, 0x8D, 0x05 }); e.rip (key_fmt);   // lea r8,  [key_fmt]
  e.cmp_byte0 (&cave->mouse_bind);
  auto* off = e.jcc8 (cc_e);

  uint8_t* hit [std::size (mouse_buttons)] = { };

  for (size_t i = 0; i < std::size (mouse_buttons); ++i)
  {
    e.bytes ({ 0x3D }); e.i32 (mouse_buttons [i].number); // cmp eax, number
    hit [i] = e.jcc8 (cc_e);
  }

  e.bind8 (off);
  e.bytes ({ 0xC3 });                                // ret

  for (auto* h : hit)
    e.bind8 (h);

  e.bytes ({ 0x4C, 0x8D, 0x05 }); e.rip (mouse_icon); // lea r8, [mouse_icon]
  e.bytes ({ 0xC3 });                                // ret

  return stub;
}

// Software mouse cursor: the dart from the game's own UI atlas, drawn by Special K's overlay at
//   the cursor while the game shows the cursor (its ShowCursor state, site_cursorshow), and the
//     window's class cursor is a blank one meanwhile (UpdateCustomCursor).  The art is read from
//       the player's own game files (data\data009.cpk, ui\ui_core.dtt, core.wtp: the third
//         texture, 2048x2048 BC3) and only the dart's blocks are kept; without them a plain
//           dart shape is drawn instead.
namespace soft_cursor
{
  const volatile uint32_t* game_shown = nullptr; // 1 while the game shows the cursor

  // The dart: 18 x 9 BC3 blocks from block 257,412 (pixels 1028,1648 - 1100,1684), pointing
  //   right; its tip at 66.5,17.5 and its tail at 1,17.5 in that crop
  constexpr UINT  atlas_size = 2048;
  constexpr UINT  block_x    = 257,   block_y  = 412;
  constexpr UINT  blocks_w   = 18,    blocks_h = 9;
  constexpr float tip_x      = 66.5f, tip_y    = 17.5f;
  constexpr float length     = 65.5f;  // Tail to tip

  std::vector <uint8_t>                blocks;               // Loader thread, then read only
  volatile LONG                        load_state = 0;       // 0 idle, 1 loading, 2 ready, 3 failed
  SK_ComPtr <ID3D11ShaderResourceView> srv;
  SK_ComPtr <ID3D11Device>             srv_device;
  bool                                 tex_failed = false;
  HCURSOR                              blank      = nullptr; // Class cursor while drawn

  // CRI @UTF table (big-endian), as in CPK headers and file lists
  struct utf_table_s
  {
    std::vector <uint8_t> d;
    uint16_t rows_off = 0, ncol = 0, rowlen = 0;
    uint32_t str_off  = 0, data_off = 0, nrows = 0;

    struct column_s {
      std::string name;
      uint8_t     storage = 0, type = 0;
      size_t      pos     = 0;   // Constant: its value; per row: offset in the row
    };
    std::vector <column_s> cols;

    static uint32_t be32 (const uint8_t* p) { return (uint32_t)p [0] << 24 | (uint32_t)p [1] << 16 | (uint32_t)p [2] << 8 | p [3]; }
    static uint16_t be16 (const uint8_t* p) { return (uint16_t)(p [0] << 8 | p [1]); }

    static size_t type_size (uint8_t type)
    {
      switch (type)
      {
        case 0: case 1:           return 1;
        case 2: case 3:           return 2;
        case 4: case 5: case 8:   return 4;
        case 6: case 7: case 0xB: return 8;
        case 0xA:                 return 4;
        default:                  return 0;
      }
    }

    std::string string_at (uint32_t off) const
    {
      std::string s;
      for (size_t i = (size_t)str_off + off; i < d.size () && d [i] != 0; ++i)
        s += (char)d [i];
      return s;
    }

    bool parse (const uint8_t* p, size_t n)
    {
      if (n < 32)
        return false;

      std::vector <uint8_t> t (p, p + n);

      // Encrypted tables: the CRI XOR stream
      if (memcmp (t.data (), "@UTF", 4) != 0)
      {
        uint32_t m = 0x655F;
        for (auto& b : t) { b ^= (uint8_t)m; m = m * 0x4115; }
      }

      if (memcmp (t.data (), "@UTF", 4) != 0)
        return false;

      const uint32_t size = be32 (&t [4]);
      if (size < 24 || (size_t)size + 8 > t.size ())
        return false;

      d.assign (t.begin () + 8, t.begin () + 8 + size);

      rows_off = be16 (&d [2]);  str_off = be32 (&d [4]);  data_off = be32 (&d [8]);
      ncol     = be16 (&d [16]); rowlen  = be16 (&d [18]); nrows    = be32 (&d [20]);

      size_t at = 24, row_pos = 0;
      for (uint16_t c = 0; c < ncol; ++c)
      {
        if (at + 5 > d.size ())
          return false;

        column_s col;
        col.storage = d [at] & 0xF0;
        col.type    = d [at] & 0x0F;
        col.name    = string_at (be32 (&d [at + 1]));
        at += 5;

        const size_t sz = type_size (col.type);
        if (sz == 0)
          return false;

        if (col.storage == 0x30)      { col.pos = at;      at      += sz; }
        else if (col.storage == 0x50) { col.pos = row_pos; row_pos += sz; }

        cols.push_back (col);
      }

      return (size_t)rows_off + (size_t)nrows * rowlen <= d.size () && str_off < d.size ();
    }

    const uint8_t* value (uint32_t row, const char* name, uint8_t* type) const
    {
      for (const auto& col : cols)
      {
        if (col.name != name)
          continue;

        size_t at;
        if      (col.storage == 0x30) at = col.pos;
        else if (col.storage == 0x50) at = rows_off + (size_t)row * rowlen + col.pos;
        else                          return nullptr;

        if (at + type_size (col.type) > d.size ())
          return nullptr;

        *type = col.type;
        return &d [at];
      }
      return nullptr;
    }

    bool integer (uint32_t row, const char* name, uint64_t& v) const
    {
      uint8_t type = 0;
      const uint8_t* p = value (row, name, &type);
      if (p == nullptr || type > 7)
        return false;

      v = 0;
      for (size_t i = 0; i < type_size (type); ++i)
        v = (v << 8) | p [i];
      return true;
    }

    bool string (uint32_t row, const char* name, std::string& s) const
    {
      uint8_t type = 0;
      const uint8_t* p = value (row, name, &type);
      if (p == nullptr || type != 0xA)
        return false;

      s = string_at (be32 (p));
      return true;
    }
  };

  bool
  ReadAt (HANDLE file, uint64_t offset, void* out, DWORD size)
  {
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)offset;
    DWORD read = 0;
    return SetFilePointerEx (file, li, nullptr, FILE_BEGIN) &&
           ReadFile         (file, out, size, &read, nullptr) && read == size;
  }

  bool
  LoadDart (std::vector <uint8_t>& out)
  {
    const std::wstring path =
      std::wstring (SK_GetHostPath ()) + L"\\data\\data009.cpk";

    HANDLE file =
      CreateFileW (path.c_str (), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    if (file == INVALID_HANDLE_VALUE)
    {
      SK_LOGi0 (L"Software cursor: cannot open %ws (error %u)", path.c_str (), GetLastError ());
      return false;
    }

    auto fail = [&](const wchar_t* why) {
      SK_LOGi0 (L"Software cursor: %ws in %ws", why, path.c_str ());
      CloseHandle (file);
      return false;
    };

    // CPK header table
    uint8_t head [0x800] = { };
    if (! ReadAt (file, 0, head, sizeof (head)) || memcmp (head, "CPK ", 4) != 0)
      return fail (L"no CPK header");

    utf_table_s cpk;
    uint64_t    toc_off = 0, toc_size = 0;
    if (! cpk.parse (head + 0x10, sizeof (head) - 0x10) ||
        ! cpk.integer (0, "TocOffset", toc_off) || ! cpk.integer (0, "TocSize", toc_size) ||
        toc_size < 32 || toc_size > 64 * 1024 * 1024)
      return fail (L"unexpected CPK header");

    // File list
    std::vector <uint8_t> toc ((size_t)toc_size);
    if (! ReadAt (file, toc_off, toc.data (), (DWORD)toc.size ()) || memcmp (toc.data (), "TOC ", 4) != 0)
      return fail (L"no file list");

    utf_table_s list;
    if (! list.parse (toc.data () + 0x10, toc.size () - 0x10))
      return fail (L"unexpected file list");

    uint64_t dtt_off = 0, dtt_size = 0;
    bool     found   = false;
    for (uint32_t row = 0; row < list.nrows && (! found); ++row)
    {
      std::string dir, name;
      uint64_t    off = 0, size = 0, extract = 0;
      if (list.string  (row, "DirName",     dir)     && dir  == "ui"          &&
          list.string  (row, "FileName",    name)    && name == "ui_core.dtt" &&
          list.integer (row, "FileOffset",  off)     &&
          list.integer (row, "FileSize",    size)    &&
          list.integer (row, "ExtractSize", extract))
      {
        if (size != extract)
          return fail (L"ui_core.dtt is compressed");

        dtt_off = toc_off + off;
        dtt_size = size;
        found   = true;
      }
    }
    if (! found)
      return fail (L"no ui\\ui_core.dtt");

    // DAT archive: count, offsets table, extensions, names (length-prefixed), sizes
    uint8_t dat [0x400] = { };
    if (dtt_size < sizeof (dat) || ! ReadAt (file, dtt_off, dat, sizeof (dat)) || memcmp (dat, "DAT\0", 4) != 0)
      return fail (L"ui_core.dtt is not a DAT archive");

    auto le32 = [&](size_t at) -> uint32_t {
      return at + 4 <= sizeof (dat) ? *reinterpret_cast <const uint32_t *> (&dat [at]) : 0;
    };

    const uint32_t count     = le32 (0x04), offsets = le32 (0x08), names = le32 (0x10), sizes = le32 (0x14);
    const uint32_t name_len  = le32 (names);
    uint64_t       wtp_off   = 0, wtp_size = 0;

    for (uint32_t i = 0; i < count && i < 64 && name_len > 0 && name_len < 64; ++i)
    {
      const size_t at = (size_t)names + 4 + (size_t)i * name_len;
      if (at + name_len > sizeof (dat))
        break;

      if (strncmp (reinterpret_cast <const char *> (&dat [at]), "core.wtp", name_len) == 0)
      {
        wtp_off  = dtt_off + le32 (offsets + i * 4);
        wtp_size = le32 (sizes + i * 4);
      }
    }
    if (wtp_size == 0)
      return fail (L"no core.wtp");

    // The textures, one after another: the atlas is the third
    constexpr uint64_t span    = 8 * 1024 * 1024;
    const     DWORD    to_read = (DWORD)std::min (wtp_size, span);

    std::vector <uint8_t> wtp (to_read);
    if (! ReadAt (file, wtp_off, wtp.data (), to_read))
      return fail (L"cannot read core.wtp");

    CloseHandle (file);
    file = INVALID_HANDLE_VALUE;

    size_t dds = 0, at = 0;
    for (int n = 0; n < 3; ++n)
    {
      auto hit = std::search (wtp.begin () + at, wtp.end (), "DDS |", "DDS |" + 5);
      if (hit == wtp.end ())
      {
        SK_LOGi0 (L"Software cursor: the atlas is missing in core.wtp");
        return false;
      }
      dds = hit - wtp.begin ();
      at  = dds + 4;
    }

    if (dds + 128 > wtp.size ())
      return false;

    const uint32_t height = *reinterpret_cast <const uint32_t *> (&wtp [dds + 12]);
    const uint32_t width  = *reinterpret_cast <const uint32_t *> (&wtp [dds + 16]);

    if (width != atlas_size || height != atlas_size || memcmp (&wtp [dds + 84], "DXT5", 4) != 0)
    {
      SK_LOGi0 (L"Software cursor: unexpected atlas (%ux%u)", width, height);
      return false;
    }

    const size_t pitch = (atlas_size / 4) * 16;
    const size_t data  = dds + 128;

    if (data + (block_y + blocks_h) * pitch > wtp.size ())
      return false;

    out.resize (blocks_w * blocks_h * 16);

    UINT opaque = 0;
    for (UINT y = 0; y < blocks_h; ++y)
    {
      const uint8_t* row = &wtp [data + (block_y + y) * pitch + block_x * 16];
      memcpy (&out [y * blocks_w * 16], row, blocks_w * 16);

      for (UINT x = 0; x < blocks_w; ++x)
        opaque += (row [x * 16] >= 0xC0); // BC3 alpha endpoint 0
    }

    // The dart covers about a third of the blocks; anything else is not it
    if (opaque < 20)
    {
      SK_LOGi0 (L"Software cursor: the dart is not where it was expected (%u opaque blocks)", opaque);
      out.clear ();
      return false;
    }

    SK_LOGi0 (L"Software cursor: loaded the dart from %ws", path.c_str ());
    return true;
  }

  void
  StartLoading (void)
  {
    if (InterlockedCompareExchange (&load_state, 1, 0) != 0)
      return;

    SK_Thread_CreateEx ([](LPVOID) -> DWORD
    {
      const bool ok = LoadDart (blocks);

      InterlockedExchange (&load_state, ok ? 2 : 3);

      SK_Thread_CloseSelf ();

      return 0;
    }, L"[SK] NieR:Automata Cursor Art");
  }

  // The dart's texture, on the render thread (nullptr: draw the plain shape)
  ID3D11ShaderResourceView*
  Texture (void)
  {
    if (ReadAcquire (&load_state) != 2 || tex_failed)
      return nullptr;

    auto& rb = SK_GetCurrentRenderBackend ();
    if (rb.api != SK_RenderAPI::D3D11)
      return nullptr;

    SK_ComQIPtr <ID3D11Device> dev (rb.device);
    if (dev == nullptr)
      return nullptr;

    if (dev.p != srv_device.p)
    {
      srv        = nullptr;
      srv_device = dev.p;

      D3D11_TEXTURE2D_DESC desc = { };
      desc.Width            = blocks_w * 4;
      desc.Height           = blocks_h * 4;
      desc.MipLevels        = 1;
      desc.ArraySize        = 1;
      desc.Format           = DXGI_FORMAT_BC3_UNORM;
      desc.SampleDesc.Count = 1;
      desc.Usage            = D3D11_USAGE_IMMUTABLE;
      desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE;

      D3D11_SUBRESOURCE_DATA init = { blocks.data (), blocks_w * 16, 0 };

      SK_ComPtr <ID3D11Texture2D> tex;
      if (FAILED (dev->CreateTexture2D (&desc, &init, &tex.p)) ||
          FAILED (dev->CreateShaderResourceView (tex, nullptr, &srv.p)))
      {
        SK_LOGi0 (L"Software cursor: could not create its texture");
        tex_failed = true;
        srv        = nullptr;
      }
    }

    return srv.p;
  }

  bool
  Available (void)
  {
    return game_shown != nullptr && has_mouse;
  }
}

// Draws the software cursor (Special K's overlay, every frame, just before the frame is shown)
void
DrawSoftCursor (bool control_panel_open)
{
  using namespace soft_cursor;

  if (control_panel_open || (! settings.soft_cursor) || (! Available ()) || *game_shown == 0)
    return;

  HWND hwnd =
    game_window.child != 0 ? game_window.child : game_window.hWnd;

  POINT pt = { };
  if (! SK_GetCursorPos (&pt))
    return;

  // Not over the game (another window, its title bar or borders): Windows' own cursor shows
  const HWND under = WindowFromPoint (pt);
  if (under != hwnd && under != game_window.hWnd)
    return;

  POINT client = pt;
  RECT  rect   = { };
  ScreenToClient (hwnd, &client);
  GetClientRect  (hwnd, &rect);
  if (! PtInRect (&rect, client))
    return;

  StartLoading ();

  SK_ImGui_Cursor.ScreenToLocal (&pt);

  const float display_height =
    std::max (ImGui::GetIO ().DisplaySize.y, 480.0f);

  // About 30 pixels tail to tip at 1080p, like the Windows arrow; turned from pointing right
  //   to up and to the left (-120 degrees)
  const float scale =
    std::clamp (settings.soft_cursor_size, 0.25f, 4.0f) * (30.0f / length) * (display_height / 1080.0f);

  constexpr float angle = -2.0943951f;
  const     float c     = cosf (angle) * scale,
                  s     = sinf (angle) * scale;

  const ImVec2 at ((float)pt.x, (float)pt.y);

  auto place = [&](float u, float v, ImVec2 offset = ImVec2 (0.0f, 0.0f)) {
    const float x = u - tip_x,
                y = v - tip_y;
    return ImVec2 (at.x + x * c - y * s + offset.x, at.y + x * s + y * c + offset.y);
  };

  ImDrawList* draw = ImGui::GetForegroundDrawList ();

  // Its own HDR brightness (ignored in SDR), back to the overlay's after it
  const float game_white = settings.soft_cursor_match ? SK_FAR_HDRGameWhiteNits () : 0.0f;
  const float nits       = game_white > 0.0f ? game_white : std::clamp (settings.soft_cursor_nits, 80.0f, 10000.0f);

  draw->AddCallback (SK_ImGui_HDRNitsCallback, SK_ImGui_HDRNitsData (nits));

  const float outline = std::max (1.0f, display_height / 1080.0f);
  const ImVec2 around [] = {
    { -outline, 0.0f }, { outline, 0.0f }, { 0.0f, -outline }, { 0.0f, outline },
    { -outline, -outline }, { outline, -outline }, { -outline, outline }, { outline, outline }
  };

  const float w = (float)(blocks_w * 4),
              h = (float)(blocks_h * 4);

  if (ID3D11ShaderResourceView* tex = Texture (); tex != nullptr)
  {
    // A dark outline, so it shows on bright scenes too
    for (const auto& o : around)
      draw->AddImageQuad ( (ImTextureID)tex,
                             place (0.0f, 0.0f, o), place (w, 0.0f, o), place (w, h, o), place (0.0f, h, o),
                               ImVec2 (0.0f, 0.0f), ImVec2 (1.0f, 0.0f), ImVec2 (1.0f, 1.0f), ImVec2 (0.0f, 1.0f),
                                 IM_COL32 (0, 0, 0, 150) );

    draw->AddImageQuad ( (ImTextureID)tex,
                           place (0.0f, 0.0f), place (w, 0.0f), place (w, h), place (0.0f, h),
                             ImVec2 (0.0f, 0.0f), ImVec2 (1.0f, 0.0f), ImVec2 (1.0f, 1.0f), ImVec2 (0.0f, 1.0f),
                               IM_COL32_WHITE );
  }

  else
  {
    // The same shape, plain
    const ImVec2 dart [] = {
      place (tip_x - length, tip_y), place (20.0f, 3.0f), place (tip_x, tip_y), place (20.0f, 32.0f)
    };

    draw->AddConvexPolyFilled (dart, (int)std::size (dart), IM_COL32_WHITE);
    draw->AddPolyline         (dart, (int)std::size (dart), IM_COL32 (0, 0, 0, 200), ImDrawFlags_Closed, outline);
    draw->AddCircleFilled     (place (14.0f, tip_y), 3.0f * scale, IM_COL32 (40, 40, 40, 255));
  }

  draw->AddCallback (SK_ImGui_HDRNitsCallback, SK_ImGui_HDRNitsData (0.0f));
}

// Custom mouse cursor: replaces the game window's class cursor (the standard arrow), which
//   Windows shows whenever the game shows the cursor.  Checked once per input update.  The
//     software cursor uses the same: a blank class cursor while it is drawn.
struct {
  HWND         hwnd           = nullptr; // Window the custom cursor is applied to
  HCURSOR      original       = nullptr; // Its class cursor before that
  HCURSOR      applied        = nullptr; // The class cursor set now
  HCURSOR      loaded         = nullptr;
  std::wstring loaded_file;
  std::wstring failed_file;              // Not retried every frame
} custom_cursor_state;

std::wstring
CursorFilePath (const std::wstring& file)
{
  if (file.empty () || PathIsRelativeW (file.c_str ()) == FALSE)
    return file;

  std::wstring path = SK_GetConfigPath ();

  if ((! path.empty ()) && path.back () != L'\\' && path.back () != L'/')
    path += L'\\';

  return path + file;
}

void
UpdateCustomCursor (void)
{
  const bool want =
    settings.custom_cursor && (! settings.cursor_file.empty ());

  HWND hwnd = game_window.hWnd;

  // Load (or reload) the cursor file
  if (want && settings.cursor_file != custom_cursor_state.loaded_file && settings.cursor_file != custom_cursor_state.failed_file)
  {
    const std::wstring path =
      CursorFilePath (settings.cursor_file);

    if (HCURSOR loaded = LoadCursorFromFileW (path.c_str ()); loaded != nullptr)
    {
      // The old one may be the class cursor: replace it first
      if (custom_cursor_state.hwnd != nullptr && custom_cursor_state.applied == custom_cursor_state.loaded)
      {
        SetClassLongPtrW (custom_cursor_state.hwnd, GCLP_HCURSOR, reinterpret_cast <LONG_PTR> (loaded));
        SetCursor        (loaded);
        custom_cursor_state.applied = loaded;
      }

      if (custom_cursor_state.loaded != nullptr)
        DestroyCursor (custom_cursor_state.loaded);

      custom_cursor_state.loaded      = loaded;
      custom_cursor_state.loaded_file = settings.cursor_file;
      custom_cursor_state.failed_file.clear ();

      SK_LOGi0 (L"Loaded the mouse cursor %ws", path.c_str ());
    }

    else
    {
      custom_cursor_state.failed_file = settings.cursor_file;

      SK_LOGi0 (L"Could not load the mouse cursor %ws (error %u)", path.c_str (), GetLastError ());
    }
  }

  // The software cursor (drawn while the game shows the cursor) hides the Windows one, except
  //   while Special K's control panel is open (it uses the Windows cursor)
  const bool soft =
    settings.soft_cursor && soft_cursor::Available () && (! SK_ImGui_Visible);

  if (soft && soft_cursor::blank == nullptr)
  {
    BYTE and_mask [32 * 32 / 8];
    BYTE xor_mask [32 * 32 / 8] = { };
    memset (and_mask, 0xFF, sizeof (and_mask));

    soft_cursor::blank =
      CreateCursor (GetModuleHandleW (nullptr), 0, 0, 32, 32, and_mask, xor_mask);

    soft_cursor::StartLoading ();
  }

  HCURSOR target = nullptr;

  if (soft)
    target = soft_cursor::blank;
  else if (want && custom_cursor_state.loaded != nullptr && settings.cursor_file == custom_cursor_state.loaded_file)
    target = custom_cursor_state.loaded;

  const bool apply =
    target != nullptr && IsWindow (hwnd);

  if (apply && custom_cursor_state.hwnd != hwnd)
  {
    // A new window: the previous one (if any) is gone or replaced
    custom_cursor_state.original =
      reinterpret_cast <HCURSOR> (SetClassLongPtrW (hwnd, GCLP_HCURSOR, reinterpret_cast <LONG_PTR> (target)));
    custom_cursor_state.hwnd    = hwnd;
    custom_cursor_state.applied = target;

    SetCursor (target);
  }

  else if (apply && custom_cursor_state.applied != target)
  {
    SetClassLongPtrW (hwnd, GCLP_HCURSOR, reinterpret_cast <LONG_PTR> (target));
    custom_cursor_state.applied = target;

    SetCursor (target);
  }

  else if ((! apply) && custom_cursor_state.hwnd != nullptr)
  {
    if (IsWindow (custom_cursor_state.hwnd))
    {
      SetClassLongPtrW (custom_cursor_state.hwnd, GCLP_HCURSOR, reinterpret_cast <LONG_PTR> (custom_cursor_state.original));
      SetCursor        (custom_cursor_state.original);
    }

    custom_cursor_state.hwnd     = nullptr;
    custom_cursor_state.original = nullptr;
    custom_cursor_state.applied  = nullptr;
  }
}

// Mouse 4 and 5 into the key arrays, after the game's own per-frame input update
using InputUpdate_pfn = uint64_t (__fastcall *)(void*, void*, void*, void*);
      InputUpdate_pfn
      InputUpdate_Original = nullptr;

uint64_t
__fastcall
InputUpdate_Detour (void* a, void* b, void* c, void* d)
{
  const uint64_t ret =
    InputUpdate_Original (a, b, c, d);

  if (auto call = game_thread_call.exchange (nullptr); call != nullptr)
    call ();

  // A key injected by FAR.Debug key: pressed on the first update, then held
  if (keys_pressed != nullptr && inject_frames.load () > 0)
  {
    static int step = 0;
    const  int key  = inject_key.load ();

    if (key >= 0 && key < 192)
    {
      SetKeyBit (keys_held, key, true);

      if (step++ == 0)
      {
        SetKeyBit (keys_pressed, key, true);
        SetKeyBit (keys_repeat,  key, true);
      }
    }

    if (inject_frames.fetch_sub (1) <= 1)
      step = 0;
  }

  // Keys held by a test script
  if (keys_pressed != nullptr)
  {
    static uint32_t prev [6] = { };

    for (int i = 0; i < 6; ++i)
    {
      const uint32_t held = hold_mask [i].load (std::memory_order_relaxed);
      const uint32_t edge = held & ~prev [i];

      keys_held    [i] |= held;
      keys_pressed [i] |= edge;
      keys_repeat  [i] |= edge;

      prev [i] = held;
    }
  }

  UpdateCustomCursor ();

  // One frame's worth of "debug menu key pressed", until the next input update
  if (cave != nullptr && has_debugmenu)
  {
    static bool prev = false;

    const bool held =
      CanReadKeys () && IsKeyHeld (settings.debug_menu_key);

    cave->debug_menu = ((held && (! prev)) || debug_menu_request.exchange (false)) ? 1 : 0;
    prev             =  held;
  }

  // The pause menu key arms the next pause for 5 seconds; the pause decision consumes it
  if (cave != nullptr && has_pausemenu)
  {
    static bool  prev     = false;
    static DWORD armed_at = 0;

    const bool held =
      CanReadKeys () && IsKeyHeld (settings.pause_menu_key);

    if (held && (! prev))
    {
      armed_at         = SK_timeGetTime ();
      cave->pause_menu = 1;
    }

    else if (cave->pause_menu != 0 && SK_timeGetTime () - armed_at > 5000)
      cave->pause_menu = 0;

    prev = held;
  }

  if (cave != nullptr && cave->mouse_bind)
  {
    static bool prev [std::size (mouse_buttons)] = { };

    const bool mouse = SK_FAR_Replay_Active () ||
      (SK_IsGameWindowActive () && (! SK_ImGui_WantMouseCapture ()));

    for (size_t i = 0; i < std::size (mouse_buttons); ++i)
    {
      const auto& button = mouse_buttons [i];

      if (button.vkey == 0)
        continue;

      const bool held    = mouse && IsVKeyDown (button.vkey);
      const bool pressed = held  && (! prev [i]);

      SetKeyBit (keys_held,    button.index, held);
      SetKeyBit (keys_pressed, button.index, pressed);
      SetKeyBit (keys_repeat,  button.index, pressed);

      prev [i] = held;
    }
  }

  return ret;
}

// Names: the key names are messages CORE_PC_KEY_### in a message (MCD) file, found by
//   event id.  The mouse buttons' events are added to that file the first time one is
//   looked up, in a copy of its message and event tables (the file is in the middle of
//   a larger buffer, and all of its offsets are 32-bit, relative to its start).
#pragma pack (push, 4)
struct mcd_header_s    { uint32_t message_off, message_count, symbol_off, symbol_count,
                                  glyph_off,   glyph_count,   font_off,   font_count,
                                  event_off,   event_count; };
struct mcd_message_s   { uint32_t paragraph_off, paragraph_count, sequence, event_id; };
struct mcd_paragraph_s { uint32_t line_off, line_count, vpos, hpos, font; };
struct mcd_line_s      { uint32_t letter_off, padding, letter_count, letter_count2; float below, horiz; };
struct mcd_event_s     { uint32_t id, message; char name [32]; };
struct mcd_symbol_s    { uint16_t font, character; uint32_t glyph; };
#pragma pack (pop)

constexpr uint16_t Letter_Space = 0x8001; // followed by the font
constexpr uint16_t Letter_End   = 0x8000;

using MessageLookup_pfn = int32_t (__fastcall *)(uint8_t* mcd, uint32_t event_id);
      MessageLookup_pfn
      MessageLookup_Original = nullptr;

std::mutex              mcd_lock;
std::vector <uint8_t *> mcd_seen;       // Files already checked for the key names (and extended)

// The debug menu's message file is packed in an archive, with the game's own memory all around it:
//   there is no room within reach of its 32-bit offsets. Text objects get a copy of it instead,
//   with the debug flag texts added.
struct mcd_copy_s
{
  uint8_t*              original = nullptr;
  uint8_t*              copy     = nullptr;
  std::vector <uint8_t> pristine;           // The original's bytes, to tell if it was replaced since
};

std::vector <mcd_copy_s> mcd_debug_copies;

// A message to add: event id, event name, text (only characters the file has glyphs for)
struct added_message_s
{
  uint32_t    id;
  char        name [32];
  std::string text;
};

// Adds messages to the file that holds 'template_name', in its template's style:
//   copies of the message and event tables with the new entries, then the header
//   is pointed at the copies.  Nothing changes if the file lacks the template;
//   events the file already has keep its own text.
void
AddMessages_Impl (uint8_t* mcd, const char* template_name, const std::vector <added_message_s>& wanted)
{
  {
    auto* hdr = reinterpret_cast <mcd_header_s *> (mcd);

    if ( hdr->message_count == 0 || hdr->message_count > 65536 ||
         hdr->event_count   == 0 || hdr->event_count   > 65536 ||
         hdr->symbol_count  == 0 || hdr->symbol_count  > 65536 || wanted.empty () )
      return;

    auto* messages = reinterpret_cast <mcd_message_s *> (mcd + hdr->message_off);
    auto* events   = reinterpret_cast <mcd_event_s   *> (mcd + hdr->event_off);
    auto* symbols  = reinterpret_cast <mcd_symbol_s  *> (mcd + hdr->symbol_off);

    const uint32_t template_id = MessageEventId (template_name);
    const mcd_event_s* tmpl    = nullptr;

    for (uint32_t i = 0; i < hdr->event_count; ++i)
    {
      if (events [i].id == template_id)
        tmpl = &events [i];
    }

    if (tmpl == nullptr || tmpl->message >= hdr->message_count)
      return;

    // Only the messages the file does not have yet
    std::vector <added_message_s> add;

    for (const auto& msg : wanted)
    {
      bool present = false;

      for (uint32_t i = 0; i < hdr->event_count && ! present; ++i)
        present = (events [i].id == msg.id);

      if (! present)
        add.push_back (msg);
    }

    if (add.empty ())
      return;

    const auto& tmsg  = messages [tmpl->message];
    const auto* tpara = reinterpret_cast <mcd_paragraph_s *> (mcd + tmsg.paragraph_off);
    const auto* tline = reinterpret_cast <mcd_line_s      *> (mcd + tpara->line_off);
    const auto* tlets = reinterpret_cast <uint16_t        *> (mcd + tline->letter_off);

    if (tlets [0] >= hdr->symbol_count)
      return;

    const uint16_t font = symbols [tlets [0]].font;
    const size_t   N    = add.size ();

    // Letters: (symbol, kerning) pairs, spaces as (Letter_Space, font), then Letter_End
    std::vector <std::vector <uint16_t>> letters (N);

    for (size_t n = 0; n < N; ++n)
    {
      for (const char c : add [n].text)
      {
        if (c == ' ')
        {
          letters [n].push_back (Letter_Space);
          letters [n].push_back (font);
          continue;
        }

        uint32_t found = UINT32_MAX;

        for (uint32_t s = 0; s < hdr->symbol_count; ++s)
        {
          if (symbols [s].character == static_cast <uint16_t> (static_cast <unsigned char> (c)))
          {
            found = s;

            if (symbols [s].font == font)
              break;
          }
        }

        if (found != UINT32_MAX)
        {
          letters [n].push_back (static_cast <uint16_t> (found));
          letters [n].push_back (0);
        }
      }

      letters [n].push_back (Letter_End);
    }

    uint32_t sequence = 0;

    for (uint32_t i = 0; i < hdr->message_count; ++i)
      sequence = std::max (sequence, messages [i].sequence);

    // Layout of the new block
    auto Align = [](size_t x) { return (x + 15) & ~static_cast <size_t> (15); };

    const size_t message_bytes   = Align ((hdr->message_count + N) * sizeof (mcd_message_s));
    const size_t event_bytes     = Align ((hdr->event_count   + N) * sizeof (mcd_event_s));
    const size_t paragraph_bytes = Align (N * sizeof (mcd_paragraph_s));
    const size_t line_bytes      = Align (N * sizeof (mcd_line_s));
          size_t letter_bytes    = 0;

    for (auto& l : letters)
      letter_bytes += Align (l.size () * sizeof (uint16_t));

    const size_t total =
      message_bytes + event_bytes + paragraph_bytes + line_bytes + letter_bytes;

    uint8_t* block =
      AllocAbove (reinterpret_cast <uintptr_t> (mcd), total);

    if (block == nullptr)
    {
      SK_LOGi0 (L"Could not allocate memory for %zu messages like %hs", N, template_name);
      return;
    }

    auto Offset = [&](const void* p) -> uint32_t
    {
      return static_cast <uint32_t> (static_cast <const uint8_t *> (p) - mcd);
    };

    auto* new_messages   = reinterpret_cast <mcd_message_s   *> (block);
    auto* new_events     = reinterpret_cast <mcd_event_s     *> (block + message_bytes);
    auto* new_paragraphs = reinterpret_cast <mcd_paragraph_s *> (block + message_bytes + event_bytes);
    auto* new_lines      = reinterpret_cast <mcd_line_s      *> (block + message_bytes + event_bytes + paragraph_bytes);
    auto* new_letters    =                                       block + message_bytes + event_bytes + paragraph_bytes + line_bytes;

    memcpy (new_messages, messages, hdr->message_count * sizeof (mcd_message_s));

    std::vector <mcd_event_s> added (N);

    for (size_t n = 0; n < N; ++n)
    {
      memcpy (new_letters, letters [n].data (), letters [n].size () * sizeof (uint16_t));

      new_lines [n]               = *tline;
      new_lines [n].letter_off    = Offset (new_letters);
      new_lines [n].letter_count  = static_cast <uint32_t> (letters [n].size ());
      new_lines [n].letter_count2 = static_cast <uint32_t> (letters [n].size ());

      new_paragraphs [n]            = *tpara;
      new_paragraphs [n].line_off   = Offset (&new_lines [n]);
      new_paragraphs [n].line_count = 1;

      auto& msg = new_messages [hdr->message_count + n];

      msg.paragraph_off   = Offset (&new_paragraphs [n]);
      msg.paragraph_count = 1;
      msg.sequence        = sequence + 1 + static_cast <uint32_t> (n);
      msg.event_id        = add [n].id;

      added [n]         = { };
      added [n].id      = add [n].id;
      added [n].message = hdr->message_count + static_cast <uint32_t> (n);

      memcpy (added [n].name, add [n].name, sizeof (added [n].name));

      new_letters += Align (letters [n].size () * sizeof (uint16_t));
    }

    // Events stay sorted by id, as in the file
    std::vector <mcd_event_s> merged (events, events + hdr->event_count);
    merged.insert (merged.end (), added.begin (), added.end ());

    std::stable_sort (merged.begin (), merged.end (),
      [](const mcd_event_s& x, const mcd_event_s& y) { return x.id < y.id; });

    memcpy (new_events, merged.data (), merged.size () * sizeof (mcd_event_s));

    // Offsets before counts: the new tables begin with copies of the old ones,
    //   so any reader sees a consistent table at every step
    hdr->message_off = Offset (new_messages);
    hdr->event_off   = Offset (new_events);

    MemoryBarrier ();

    hdr->message_count += static_cast <uint32_t> (N);
    hdr->event_count   += static_cast <uint32_t> (N);

    SK_LOGi0 (L"Added %zu messages like %hs to the messages @ %p", N, template_name, mcd);
  }
}

bool
AddMessages_Guarded (uint8_t* mcd, const char* template_name, const std::vector <added_message_s>& add)
{
  __try
  {
    AddMessages_Impl (mcd, template_name, add);
    return true;
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return false;
  }
}

void
AddMessages (uint8_t* mcd, const char* template_name, const std::vector <added_message_s>& add)
{
  if (! AddMessages_Guarded (mcd, template_name, add))
    SK_LOGi0 (L"Could not add messages like %hs to the messages @ %p", template_name, mcd);
}

std::vector <added_message_s> mouse_messages;       // Key names of Mouse 3/4/5
std::vector <added_message_s> debug_flag_names;     // FLAG TOOLS: DBG_FLAG_0x##
std::vector <added_message_s> debug_flag_helps;     // FLAG TOOLS: DBG_FLAG_HELP_0x##

void
AddMouseNames (uint8_t* mcd)
{
  std::scoped_lock lock (mcd_lock);

  if (std::find (mcd_seen.begin (), mcd_seen.end (), mcd) != mcd_seen.end ())
    return;

  mcd_seen.push_back (mcd);

  AddMessages (mcd, "CORE_PC_KEY_069", mouse_messages); // "Space" is the template
}

// Size of a message file if it is the debug menu's (has the template DBG_FLAG_0x80), else 0
size_t
DebugMessageFileSize_Impl (const uint8_t* mcd, uint32_t template_id)
{
  const auto* hdr = reinterpret_cast <const mcd_header_s *> (mcd);

  if ( hdr->event_count   == 0 || hdr->event_count   > 65536 ||
       hdr->message_count == 0 || hdr->message_count > 65536 ||
       hdr->symbol_count  > 65536 || hdr->glyph_count > 65536 || hdr->font_count > 256 )
    return 0;

  const auto* events = reinterpret_cast <const mcd_event_s *> (mcd + hdr->event_off);

  bool found = false;

  for (uint32_t i = 0; i < hdr->event_count && ! found; ++i)
    found = (events [i].id == template_id);

  if (! found)
    return 0;

  size_t size = 0;

  auto Extend = [&](size_t end) { size = std::max (size, end); };

  Extend (hdr->message_off + hdr->message_count * sizeof (mcd_message_s));
  Extend (hdr->event_off   + hdr->event_count   * sizeof (mcd_event_s));
  Extend (hdr->symbol_off  + hdr->symbol_count  * sizeof (mcd_symbol_s));
  Extend (hdr->glyph_off   + hdr->glyph_count   * 40);
  Extend (hdr->font_off    + hdr->font_count    * 20);

  const auto* messages = reinterpret_cast <const mcd_message_s *> (mcd + hdr->message_off);

  for (uint32_t m = 0; m < hdr->message_count; ++m)
  {
    const auto& msg = messages [m];

    if (msg.paragraph_count > 256)
      return 0;

    Extend (msg.paragraph_off + msg.paragraph_count * sizeof (mcd_paragraph_s));

    for (uint32_t p = 0; p < msg.paragraph_count; ++p)
    {
      const auto* para = reinterpret_cast <const mcd_paragraph_s *> (mcd + msg.paragraph_off) + p;

      if (para->line_count > 256)
        return 0;

      Extend (para->line_off + para->line_count * sizeof (mcd_line_s));

      for (uint32_t l = 0; l < para->line_count; ++l)
      {
        const auto* line = reinterpret_cast <const mcd_line_s *> (mcd + para->line_off) + l;

        if (line->letter_count > 4096)
          return 0;

        Extend (line->letter_off + line->letter_count * sizeof (uint16_t));
      }
    }
  }

  return (size <= 16 * 1024 * 1024) ? size : 0;
}

size_t
DebugMessageFileSize (const uint8_t* mcd, uint32_t template_id)
{
  __try
  {
    return DebugMessageFileSize_Impl (mcd, template_id);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return 0;
  }
}

bool
ReadPointer (const uint8_t* addr, uint8_t** out)
{
  __try
  {
    *out = *reinterpret_cast <uint8_t * const *> (addr);
    return true;
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    return false;
  }
}

// The copy with the debug flag texts for a message file, or nullptr if it is not the debug menu's
uint8_t*
DebugFlagFileCopy (uint8_t* mcd)
{
  static const uint32_t template_id =
    MessageEventId ("DBG_FLAG_0x80"); // DBDISP_OBJ_NO_DISP; its help line is the other template

  std::scoped_lock lock (mcd_lock);

  for (auto it = mcd_debug_copies.begin (); it != mcd_debug_copies.end (); ++it)
  {
    if (it->copy == mcd)
      return mcd;

    if (it->original == mcd)
    {
      if (DebugMessageFileSize (mcd, template_id) == it->pristine.size () &&
          memcmp (mcd, it->pristine.data (), it->pristine.size ()) == 0)
        return it->copy;

      // A different file was loaded there since; the old copy may still be in use
      it->original = nullptr;
    }
  }

  const size_t size =
    DebugMessageFileSize (mcd, template_id);

  if (size == 0)
    return nullptr;

  auto* copy = static_cast <uint8_t *> (
    VirtualAlloc (nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));

  if (copy == nullptr)
    return nullptr;

  mcd_copy_s entry;

  entry.original = mcd;
  entry.copy     = copy;
  entry.pristine.assign (mcd, mcd + size);

  memcpy (copy, mcd, size);

  AddMessages (copy, "DBG_FLAG_0x80",      debug_flag_names);
  AddMessages (copy, "DBG_FLAG_HELP_0x80", debug_flag_helps);

  mcd_debug_copies.push_back (std::move (entry));

  SK_LOGi0 (L"Debug menu messages @ %p (%zu bytes) copied to %p with the flag texts", mcd, size, copy);

  return copy;
}

// Points a message resource at the copy of the debug menu's file
void
UseDebugFlagFile (uint8_t* resource)
{
  uint8_t* mcd = nullptr;

  if (resource == nullptr || ! ReadPointer (resource + 0x10, &mcd) || mcd == nullptr)
    return;

  uint8_t* copy =
    DebugFlagFileCopy (mcd);

  if (copy != nullptr && copy != mcd)
    *reinterpret_cast <uint8_t **> (resource + 0x10) = copy;
}

using MessageTextSet_pfn = uint32_t  (__fastcall *)(uint8_t* text, int32_t slot, uint32_t event_id);
using MessageResSet_pfn  = uintptr_t (__fastcall *)(uint8_t* text, uint8_t* resource);

MessageTextSet_pfn MessageTextSet_Original = nullptr;
MessageResSet_pfn  MessageResSet_Original  = nullptr;

uint32_t
__fastcall
MessageTextSet_Detour (uint8_t* text, int32_t slot, uint32_t event_id)
{
  uint8_t* resource = nullptr;

  if (text != nullptr && ReadPointer (text + 0x30, &resource))
    UseDebugFlagFile (resource);

  return
    MessageTextSet_Original (text, slot, event_id);
}

uintptr_t
__fastcall
MessageResSet_Detour (uint8_t* text, uint8_t* resource)
{
  UseDebugFlagFile (resource);

  return
    MessageResSet_Original (text, resource);
}

bool
IsAddedMessage (const std::vector <added_message_s>& list, uint32_t event_id)
{
  for (const auto& msg : list)
    if (msg.id == event_id)
      return true;

  return false;
}

int32_t
__fastcall
MessageLookup_Detour (uint8_t* mcd, uint32_t event_id)
{
  if (mcd != nullptr)
  {
    const uint32_t id = event_id & 0x7FFFFFFFU;

    if (cave != nullptr && cave->mouse_bind && IsAddedMessage (mouse_messages, id))
      AddMouseNames (mcd);
  }

  return
    MessageLookup_Original (mcd, event_id);
}

//////////////////////////////////////////////////////////////////////////////
// Pod selector HUD: the arrow in its slide animation
//
//  HUD + 0xA0 -> widget;  widget + 0x40 = animation player;  player + 0x08 -> animation set
//  set + 0x80 = 1 when loaded;  set + 0xC8 -> animations, set + 0xD8 = their count
//  animation (0x58 bytes):  + 0x08 id,  + 0x20 parts it moves (0xFF-terminated),  + 0x50 part count
//
//  Animation 7 moves the icon (slides in from the left) and the right arrow's highlight;
//    animation 8 moves only the icon (slides in from the right).  Animation 7 keeps only the parts
//    that animation 8 also moves.
//////////////////////////////////////////////////////////////////////////////
using PodHudUpdate_pfn = void* (__fastcall *)(void* hud);
      PodHudUpdate_pfn PodHudUpdate_Original = nullptr;

constexpr size_t PodAnim_Size     = 0x58;
constexpr size_t PodAnim_MaxParts = 0x30;

struct {
  uint8_t* set                          = nullptr; // The animation set changed below
  uint8_t* anim                         = nullptr; // Its animation 7
  uint8_t  parts [PodAnim_MaxParts]     = { };     // and that animation's original parts
  uint8_t  count                        = 0;
  bool     patched                      = false;
} pod_arrow;

void
PodArrow_Update (uint8_t* hud)
{
  auto* widget = *reinterpret_cast <uint8_t **> (hud + 0xA0);

  if (widget == nullptr)
    return;

  auto* set = *reinterpret_cast <uint8_t **> (widget + 0x40 + 0x08);

  if (set == nullptr || *reinterpret_cast <uint32_t *> (set + 0x80) != 1)
    return;

  auto*  anims = *reinterpret_cast <uint8_t **> (set + 0xC8);
  size_t count = *reinterpret_cast <size_t   *> (set + 0xD8);

  if (anims == nullptr || count > 64)
    return;

  uint8_t *slide_left  = nullptr,
          *slide_right = nullptr;

  for (size_t i = 0; i < count; ++i)
  {
    uint8_t* anim = anims + i * PodAnim_Size;

    if (anim [0x08] == 7) slide_left  = anim;
    if (anim [0x08] == 8) slide_right = anim;
  }

  if ( slide_left            == nullptr || slide_right           == nullptr ||
       slide_left  [0x50] > PodAnim_MaxParts || slide_right [0x50] > PodAnim_MaxParts )
    return;

  const bool want = settings.pod_order;

  // A new animation set (the HUD was loaded again): nothing of ours in it
  if (set != pod_arrow.set || slide_left != pod_arrow.anim)
  {
    pod_arrow.set     = set;
    pod_arrow.anim    = slide_left;
    pod_arrow.count   = slide_left [0x50];
    pod_arrow.patched = false;

    memcpy (pod_arrow.parts, slide_left + 0x20, PodAnim_MaxParts);
  }

  if (want == pod_arrow.patched)
    return;

  if (want)
  {
    uint8_t parts [PodAnim_MaxParts];
    uint8_t kept = 0;

    memset (parts, 0xFF, sizeof (parts));

    for (uint8_t i = 0; i < pod_arrow.count; ++i)
    {
      const uint8_t part = pod_arrow.parts [i];

      if (memchr (slide_right + 0x20, part, slide_right [0x50]) != nullptr)
        parts [kept++] = part;
    }

    memcpy (slide_left + 0x20, parts, PodAnim_MaxParts);
            slide_left  [0x50] = kept;
  }

  else
  {
    memcpy (slide_left + 0x20, pod_arrow.parts, PodAnim_MaxParts);
            slide_left  [0x50] = pod_arrow.count;
  }

  pod_arrow.patched = want;
}

void
PodArrow_UpdateSafe (void* hud)
{
  __try {
    PodArrow_Update (static_cast <uint8_t *> (hud));
  }

  __except (EXCEPTION_EXECUTE_HANDLER) {
  }
}

void*
__fastcall
PodHudUpdate_Detour (void* hud)
{
  if (hud != nullptr)
    PodArrow_UpdateSafe (hud);

  return
    PodHudUpdate_Original (hud);
}

//////////////////////////////////////////////////////////////////////////////
// Mouse sensitivity is on the scale of Source engine games: 1.0 turns the camera 0.022
//   degrees per mouse count, at the game's usual 50 degree field of view (it turns slower
//     when zoomed in). The camera stick turns 2.5 degrees per 60 Hz frame per 800 of it.
constexpr float DegreesPerCount        = 0.022f;
constexpr float MouseScalePerUnit      = DegreesPerCount * 800.0f / 2.5f; // 7.04

// Without the game's sensitivity divided out, its default Horizontal one (8: 0.82) stays in
constexpr float GameDefaultSensitivity = 0.82f;

// The scale before this one: 1.0 was 100 per count with the game's default, 0.256 degrees
constexpr float OldSensitivityToNew    = 100.0f * GameDefaultSensitivity / MouseScalePerUnit;

void
ApplySettings (void)
{
  if (! initialized)
    return;

  if (cave != nullptr)
  {
    cave->no_double_tap = settings.no_double_tap_dodge     ? 1 : 0;
    cave->camera_fix    = (settings.camera_fix && has_camera) ? 1 : 0;
    cave->menu_repeat   = (settings.menu_repeat && has_repeat) ? 1 : 0;
    cave->fast_screens  = (fast_screens && has_fastscreens) ? 1 : 0;
#if 0 // Game: the original mouse aim (this frame's movement direction) as an option
    cave->hack_aim      = (! has_hackaim)     ? 0 :
                           settings.hack_aim   ? 2 :
                           settings.hack_stick ? 1 : 0;
#else
    cave->hack_aim      = (! has_hackaim)     ? 0 :
                           settings.hack_aim   ? 2 : 1;
#endif
    hack_aim.radius     = std::clamp (settings.hack_stick_radius, 10.0f, 10000.0f);
#if 0 // Steering
    hack_aim.knob       = settings.hack_knob;
#else
    hack_aim.knob       = true;
#endif
    cave->hack_one      = 1.0f;
    cave->pod_aim       = (has_podaim && settings.pod_aim) ? 1 : 0;
    cave->pod_len       = 1000.0f;
    cave->mouse_scale   = MouseScalePerUnit * std::clamp (settings.mouse_sensitivity, 0.01f, 100.0f)
                                 / (site_sens.addr != nullptr ? 1.0f : GameDefaultSensitivity);
  }

  if (has_pod)
  {
    WriteByte (site_pod1.addr, settings.no_mouse_pod_fire ? 0xEB : 0x74);
    WriteByte (site_pod2.addr, settings.no_mouse_pod_fire ? 0xEB : 0x74);
  }

  if (has_taunt)
    WriteByte (site_taunt.addr, settings.no_hold_taunt ? 0xEB : 0x77);

  if (has_threshold)
    WriteByte (site_threshold.addr, (settings.camera_fix && has_camera) ? 0xEB : 0x73);

  if (has_mmb)
  {
    WriteByte (site_mmb1.addr, settings.no_mmb_camera_reset ? 0xEB : 0x74);
    WriteByte (site_mmb2.addr, settings.no_mmb_camera_reset ? 0xEB : 0x74);
  }

  if (has_mmbrun)
    WriteByte (site_mmbrun.addr, settings.no_mmb_autorun ? 0xEB : 0x74);

  if (has_cursor)
  {
    static constexpr uint8_t nop8 [8] = { 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 };

    for (int i = 0; i < 2; ++i)
    {
      const uint8_t* code = settings.center_cursor ? nop8 : cursor_orig [i];

      if (memcmp (cursor_store [i], code, 8) != 0)
        WriteCode (cursor_store [i], code, 8);

      // Restored to the middle of the window (the game recomputes these once the stores run again)
      if (settings.center_cursor)
        *cursor_frac [i] = 0.5f;
    }
  }

  if (has_lockpos)
  {
    const int32_t disp =
      settings.fix_lock_cursor ? lockpos_fixed_disp : lockpos_orig_disp;

    if (memcmp (site_lockpos.addr + 2, &disp, sizeof (disp)) != 0)
      WriteCode (site_lockpos.addr + 2, &disp, sizeof (disp));
  }

  if (has_podorder)
  {
    const bool swap = settings.pod_order;

    // The wheel's two calls trade handlers
    patch_site_s* wheel [2] = { &site_wheel1, &site_wheel2 };

    for (int i = 0; i < 2; ++i)
    {
      const int32_t rel =
        static_cast <int32_t> (wheel_target [swap ? 1 - i : i] - (wheel [i]->addr + 5));

      if (memcmp (wheel [i]->addr + 1, &rel, sizeof (rel)) != 0)
        WriteCode (wheel [i]->addr + 1, &rel, sizeof (rel));
    }

    // The D-Pad's Left and Right trade input bits
    WriteByte (site_padstep.addr,        swap ? padstep_orig [1] : padstep_orig [0]);
    WriteByte (site_padstep.addr + 0x53, swap ? padstep_orig [0] : padstep_orig [1]);

    // je -> jne: the other slide animation
    WriteByte (site_podslide.addr, swap ? 0x85 : 0x84);
  }

  if (has_mouse)
  {
    const bool enable = settings.mouse_bindable;

    cave->mouse_bind = enable ? 1 : 0;

    for (const auto& button : mouse_buttons)
    {
      const uint32_t index = enable ? button.index : KeyIndex_None;

      if (key_table [button.number] != index)
        WriteCode (&key_table [button.number], &index, sizeof (index));

      // Nothing sets the extra buttons' bits any more
      if ((! enable) && button.vkey != 0)
      {
        SetKeyBit (keys_held,    button.index, false);
        SetKeyBit (keys_pressed, button.index, false);
        SetKeyBit (keys_repeat,  button.index, false);
      }
    }
  }
}

void
LoadSettings (void)
{
  auto Bool = [](const wchar_t* key, const wchar_t* desc, bool& value) -> sk::ParameterBool*
  {
    auto* p =
      dynamic_cast <sk::ParameterBool *> (far_factory->create_parameter <bool> (desc));

    p->register_to_ini (far_prefs, NIER_INPUT_SECTION, key);

    if (! p->load (value))
          p->store (value);

    return p;
  };

  auto Float = [](const wchar_t* key, const wchar_t* desc, float& value) -> sk::ParameterFloat*
  {
    auto* p =
      dynamic_cast <sk::ParameterFloat *> (far_factory->create_parameter <float> (desc));

    p->register_to_ini (far_prefs, NIER_INPUT_SECTION, key);

    if (! p->load (value))
          p->store (value);

    return p;
  };

  auto Key = [](const wchar_t* key, SK_Keybind& binding) -> sk::ParameterStringW*
  {
    auto* p =
      dynamic_cast <sk::ParameterStringW *> (far_factory->create_parameter <std::wstring> (L"Keybind"));

    p->register_to_ini (far_prefs, NIER_INPUT_SECTION, key);

    if (! static_cast <sk::iParameter *> (p)->load ())
    {
      binding.parse ();
      p->store (binding.human_readable);
    }

    binding.human_readable = p->get_value ();
    binding.parse ();

    return p;
  };

  settings.ini.no_double_tap_dodge = Bool  (L"DisableDoubleTapDodge",   L"Disable Double-Tap Dodge",   settings.no_double_tap_dodge);
  settings.ini.no_hold_taunt       = Bool  (L"DisableHoldTaunt",        L"Disable Hold-to-Taunt",      settings.no_hold_taunt);
  settings.ini.no_mouse_pod_fire   = Bool  (L"DisableMousePodFire",     L"Disable LMB+RMB Pod Fire",   settings.no_mouse_pod_fire);
  settings.ini.no_mmb_camera_reset = Bool  (L"DisableMiddleMouseCameraReset", L"Disable Middle Mouse Reset Camera", settings.no_mmb_camera_reset);
  settings.ini.no_mmb_autorun      = Bool  (L"DisableMiddleMouseAutoRun",     L"Disable Middle Mouse Auto-Run",     settings.no_mmb_autorun);
  settings.ini.center_cursor       = Bool  (L"CenterMenuCursor",              L"Center the Cursor in Menus",        settings.center_cursor);
  settings.ini.fix_lock_cursor     = Bool  (L"FixCursorLockPosition",         L"Fix the Cursor Lock Position",      settings.fix_lock_cursor);
  settings.ini.soft_cursor         = Bool  (L"SoftwareCursor",               L"Draw the Game's Dart as the Mouse Cursor", settings.soft_cursor);
  settings.ini.soft_cursor_size    = Float (L"SoftwareCursorSize",           L"Software Mouse Cursor Size",        settings.soft_cursor_size);
  settings.ini.soft_cursor_match   = Bool  (L"SoftwareCursorMatchGameHDR",   L"Software Mouse Cursor Matches the Game's HDR White", settings.soft_cursor_match);
  settings.ini.soft_cursor_nits    = Float (L"SoftwareCursorHDRNits",        L"Software Mouse Cursor HDR Brightness (nits)", settings.soft_cursor_nits);
  settings.ini.custom_cursor       = Bool  (L"CustomCursor",                 L"Use a Custom Mouse Cursor",         settings.custom_cursor);

  settings.ini.cursor_file =
    dynamic_cast <sk::ParameterStringW *> (far_factory->create_parameter <std::wstring> (L"Custom Mouse Cursor File"));

  settings.ini.cursor_file->register_to_ini (far_prefs, NIER_INPUT_SECTION, L"CustomCursorFile");

  if (! static_cast <sk::iParameter *> (settings.ini.cursor_file)->load ())
    settings.ini.cursor_file->store (settings.cursor_file);

  settings.cursor_file = settings.ini.cursor_file->get_value ();
  settings.ini.camera_fix          = Bool  (L"FixMouseCamera",          L"Raw-Input Mouse Camera",     settings.camera_fix);
  // MouseSensitivity was on the old scale: carry it over once
  if (far_prefs->contains_section (NIER_INPUT_SECTION))
  {
    auto& sec =
      far_prefs->get_section (NIER_INPUT_SECTION);

    if (sec.contains_key (L"MouseSensitivity"))
    {
      if (! sec.contains_key (L"MouseCameraSensitivity"))
      {
        const float old_value =
          static_cast <float> (_wtof (sec.get_cvalue (L"MouseSensitivity").c_str ()));

        if (old_value > 0.0f)
          settings.mouse_sensitivity =
            std::clamp (std::roundf (old_value * OldSensitivityToNew * 100.0f) / 100.0f, 0.1f, 100.0f);
      }

      sec.remove_key (L"MouseSensitivity");
    }
  }

  settings.ini.mouse_sensitivity   = Float (L"MouseCameraSensitivity",  L"Mouse Camera Sensitivity (Source Scale)", settings.mouse_sensitivity);
  settings.ini.mouse_bindable      = Bool  (L"MouseButtonsInGameBindings", L"Mouse 3/4/5 in Game Key Bindings", settings.mouse_bindable);
  settings.ini.pod_order           = Bool  (L"ConsistentPodSelection",  L"Consistent Pod Program Selection", settings.pod_order);
  settings.ini.menu_repeat         = Bool  (L"TimeBasedMenuRepeat",     L"Menu Key Repeat Independent of Frame Rate", settings.menu_repeat);
  settings.ini.hack_aim            = Bool  (L"HackingAimAtCursor",      L"Hacking: Aim at the Mouse Cursor", settings.hack_aim);
  settings.ini.hack_stick          = Bool  (L"HackingMouseTurnsAim",    L"Hacking: Mouse Turns the Aim", settings.hack_stick);
#if 0 // Steering
  settings.ini.hack_knob           = Bool  (L"HackingAimKnob",          L"Hacking: Turn the Aim as a Knob (else Steering)", settings.hack_knob);
#endif
  settings.ini.hack_stick_radius   = Float (L"HackingAimTurnCounts",    L"Hacking: Mouse Counts per Radian of Aim Turn", settings.hack_stick_radius);
  settings.ini.pod_aim             = Bool  (L"PodAimAtCursor",          L"Pod: Aim at the Mouse Cursor in 2D Views", settings.pod_aim);
  settings.ini.dodge_key           = Key   (L"DodgeKey",                settings.dodge_key);
#if 0 // Self-Destruct is the game's "B-Mode" key
  settings.ini.suicide_key         = Key   (L"SelfDestructKey",         settings.suicide_key);
#endif
  settings.ini.taunt_key           = Key   (L"TauntKey",                settings.taunt_key);
  settings.ini.pod_next_key        = Key   (L"NextPodProgramKey",       settings.pod_next_key);
  settings.ini.pod_prev_key        = Key   (L"PreviousPodProgramKey",   settings.pod_prev_key);
  settings.ini.debug_menu_key      = Key   (L"DebugMenuKey",            settings.debug_menu_key);
  settings.ini.pause_menu_key      = Key   (L"PauseMenuKey",            settings.pause_menu_key);
}

//////////////////////////////////////////////////////////////////////////////
// Hidden flags in the debug menu's FLAG TOOLS
//
//   FLAG TOOLS lists 32 debug flags, but the game still tests more than that.
//   Their names come from a pre-release debug build, which lists every flag.
//   The table is copied with them added, and the menu code is pointed at the
//   copy.  The menu walks the table 16 entries per pass: the copy has 48, the
//   last one a duplicate (the lookup by slot always finds the first).
//
//   Left out: TOOL_MODE and DBSTP_SCENE, which the debug menu sets itself
//   while it is open.
//
struct debug_flag_s
{
  const char* name;
  const char* desc;
  int32_t     group; // Index into the game's flag groups: 0 DBG, 1 DBSTP, 2 DBDISP, 3 DBGRAPHIC
  int32_t     bit;   // Most significant bit of the first word first
  int32_t     slot;  // Cell on the FLAG TOOLS screen (row * 16 + column)
  int32_t     pad;
};

static_assert (sizeof (debug_flag_s) == 32);

constexpr size_t DebugFlagsRetail = 32,
                 DebugFlagsTotal  = 48;

const debug_flag_s debug_flags_extra [] = {
  { "CAMERA_MODE",               "DEBUG CAMERA",               0,   0, 0x00, 0 },
  { "DBG_PLAYER_INVINCIBLE",     "PLAYER IGNORES DAMAGE",      0,  49, 0x31, 0 },
  { "DBG_PL_SLOW_MUGEN",         "UNLIMITED SLOW MOTION",      0,  50, 0x32, 0 },
  { "DBG_PL_GAUGE_MUGEN",        "UNLIMITED GAUGE",            0,  51, 0x33, 0 },
  { "DBG_CAM_MODE_028",          "028 DEBUG CAMERA",           0,  99, 0x63, 0 },
  { "DBG_YASUI_HACK_AUTO_SHOOT", "HACKING GAME: AUTO FIRE",    0, 110, 0x6E, 0 },
  { "DBDISP_UI_NO_DISP",         "DO NOT DRAW UI",        2,   6, 0x86, 0 },
  { "DBSTP_OBJ",                 "STOP ALL MODELS",            1,   0, 0xB0, 0 },
  { "DBSTP_PL",                  "STOP PLAYER",            1,   1, 0xB1, 0 },
  { "DBSTP_EM",                  "STOP ENEMIES",               1,   2, 0xB2, 0 },
  { "DBSTP_ETC",                 "STOP OTHER MODELS",          1,   3, 0xB3, 0 },
  { "DBSTP_ESP",                 "STOP EFFECTS",               1,   4, 0xB4, 0 },
  { "DBSTP_SCRHIT",              "STOP BACKGROUND HIT CHECKS", 1,  18, 0xB5, 0 },
  { "DBSTP_CAMERA",              "STOP CAMERA",            1,  22, 0xB6, 0 },
  { "DBSTP_ALLHIT",              "STOP ALL HIT CHECKS",        1,  32, 0xB7, 0 },
};

static_assert (DebugFlagsRetail + std::size (debug_flags_extra) < DebugFlagsTotal);

// First 'needle' within 'len' bytes after 'from'
uint8_t*
FindAfter (uint8_t* from, size_t len, std::initializer_list <uint8_t> needle)
{
  for (uint8_t* p = from; p + needle.size () <= from + len; ++p)
  {
    if (std::equal (needle.begin (), needle.end (), p))
      return p;
  }

  return nullptr;
}

// Re-targets a RIP-relative operand (disp32 at 'disp', instruction ending at 'end')
void
WriteRipTarget (uint8_t* disp, uint8_t* end, const void* target)
{
  const intptr_t rel =
    reinterpret_cast <intptr_t> (target) - reinterpret_cast <intptr_t> (end);

  SK_ReleaseAssert (rel >= INT32_MIN && rel <= INT32_MAX);

  const auto rel32 = static_cast <int32_t> (rel);

  WriteCode (disp, &rel32, 4);
}

bool
InstallDebugFlags (void)
{
  if (! (FindSite (site_flagfind) && FindSite (site_flagsync) && FindSite (site_flagclear)))
    return false;

  auto* image = reinterpret_cast <uint8_t *> (GetModuleHandleW (nullptr));
  auto* find  = site_flagfind.addr;
  auto* sync  = site_flagsync.addr;
  auto* clear = site_flagclear.addr;
  auto* table = DecodeRipTarget (find, 3, 7) - 0x18;

  // Every operand must point where this build's table layout says
  if ( DecodeRipTarget (find + 7, 3, 7) != table + 0x18 + DebugFlagsRetail * sizeof (debug_flag_s) ||
       DecodeRipTarget (sync,     3, 7) != table + 0x34 ||
       DecodeRipTarget (clear,    3, 7) != table + 0x30 )
  {
    SK_LOGi0 (L"Debug flag table: unexpected layout");
    return false;
  }

  // The display and reset loops end with cmp <count>,20h | jb <loop>
  uint8_t* sync_end  = FindAfter (sync,  0x600, { 0x83, 0xFF, 0x20, 0x0F, 0x82 });
  uint8_t* clear_end = FindAfter (clear, 0x600, { 0x41, 0x83, 0xFA, 0x20, 0x0F, 0x82 });

  auto LoopsBack = [](uint8_t* jb, uint8_t* start) -> bool
  {
    uint8_t* target = DecodeRipTarget (jb, 2, 6);
    return target > start && target < jb;
  };

  if ( sync_end  == nullptr || ! LoopsBack (sync_end  + 3, sync) ||
       clear_end == nullptr || ! LoopsBack (clear_end + 4, clear) )
  {
    SK_LOGi0 (L"Debug flag table: loop ends not found");
    return false;
  }

  // The lookup reads the found entry as [image + index * 32 + table field] (field rva in disp32)
  const auto table_rva =
    static_cast <uint32_t> (table - image);

  std::vector <uint8_t *> fields;

  for (uint8_t* p = find; p < find + 0x800; ++p)
  {
    uint32_t value = 0;
    memcpy (&value, p, 4);

    if (value == table_rva + 0x10 || value == table_rva + 0x14 || value == table_rva + 0x18)
      fields.push_back (p);
  }

  if (fields.size () != 7)
  {
    SK_LOGi0 (L"Debug flag table: %zu field reads instead of 7", fields.size ());
    return false;
  }

  // The copy must be reachable as a positive 32-bit offset from the image
  auto* copy =
    reinterpret_cast <debug_flag_s *> (AllocAbove (reinterpret_cast <uintptr_t> (image), 4096));

  if (copy == nullptr || reinterpret_cast <uint8_t *> (copy) + 4096 - image > INT32_MAX)
  {
    SK_LOGi0 (L"Debug flag table: no memory near the image");
    return false;
  }

  memcpy (copy, table, DebugFlagsRetail * sizeof (debug_flag_s));

  size_t count = DebugFlagsRetail;

  for (const auto& flag : debug_flags_extra)
    copy [count++] = flag;

  while (count < DebugFlagsTotal)
    copy [count++] = copy [0];

  auto* copy_bytes = reinterpret_cast <uint8_t *> (copy);

  WriteRipTarget (find  + 3,  find  + 7,  copy_bytes + 0x18);
  WriteRipTarget (find  + 10, find  + 14, copy_bytes + 0x18 + DebugFlagsTotal * sizeof (debug_flag_s));
  WriteRipTarget (sync  + 3,  sync  + 7,  copy_bytes + 0x34);
  WriteRipTarget (clear + 3,  clear + 7,  copy_bytes + 0x30);

  const auto copy_rva =
    static_cast <uint32_t> (copy_bytes - image);

  for (uint8_t* p : fields)
  {
    uint32_t value = 0;
    memcpy (&value, p, 4);

    value = value - table_rva + copy_rva;

    WriteCode (p, &value, 4);
  }

  WriteByte (sync_end  + 2, DebugFlagsTotal);
  WriteByte (clear_end + 3, DebugFlagsTotal);

  SK_LOGi0 (L"Debug flag table @ %p copied to %p with %zu more flags",
              table, copy, std::size (debug_flags_extra));

  // Their names and help lines: the menu looks up messages DBG_FLAG_0x## and DBG_FLAG_HELP_0x##,
  //   which are added to the game's message file the first time one is asked for
  for (const auto& flag : debug_flags_extra)
  {
    added_message_s name = { },
                    help = { };

    snprintf (name.name, sizeof (name.name), "DBG_FLAG_0x%02x",      flag.slot);
    snprintf (help.name, sizeof (help.name), "DBG_FLAG_HELP_0x%02x", flag.slot);

    name.id   = MessageEventId (name.name);
    name.text = flag.name;
    help.id   = MessageEventId (help.name);
    help.text = flag.desc;

    debug_flag_names.push_back (name);
    debug_flag_helps.push_back (help);
  }

  if (FindSite (site_msgset) && FindSite (site_msgres))
  {
    if ( MH_OK == SK_CreateFuncHook ( L"NieR:Automata Message Text Set",
                                        site_msgset.addr,
                                        MessageTextSet_Detour,
               static_cast_p2p <void> (&MessageTextSet_Original) ) &&
         MH_OK == SK_CreateFuncHook ( L"NieR:Automata Message Resource Set",
                                        site_msgres.addr,
                                        MessageResSet_Detour,
               static_cast_p2p <void> (&MessageResSet_Original) ) )
    {
      MH_QueueEnableHook (site_msgset.addr);
      MH_QueueEnableHook (site_msgres.addr);
    }
  }

  return true;
}

//////////////////////////////////////////////////////////////////////////////
// Frame-rate fixes
//
//   Places that step something by a fixed amount every frame, so it ran faster
//     above 60 FPS.  Each stub scales the step by the game's frame time factor
//       ("step": 1.0 at 60 FPS, 0.5 at 120 FPS), read through the camera turn's
//         getter (site_frametime).  With the setting off the step is 1.0 and every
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
  volatile uint8_t enabled; // Set by nier.cpp (FAR.FrameRate/FixAnimations)
  uint8_t  pad [3];
  float    stop_acc [3];    // Unspent frame time of each stopFrame countdown call site
  float    x60;             // UI frame time (seconds) -> step
  float    frame_eps,       // Whole 60 FPS frames of a timer: less than this over is no frame
           step_whole;      // Below this step a timer is rounded to whole 60 FPS frames
                            // (64 bytes total: the stubs start at +64)
};

static_assert (sizeof (rate_data_s) == 64);

constexpr size_t rate_mem_size = 65536; // Rate data and stubs (one allocation granule)

rate_data_s* rate         = nullptr;
uint8_t*     rate_step_fn = nullptr; // Writes rate->step, step256, step_q16; keeps all registers
bool         rate_wanted  = true;    // Set by nier.cpp
int          rate_groups  = 0,       // Groups installed ...
             rate_total   = 0;       // ... out of

struct rate_group_s
{
  const char* name;
  bool        installed = false;
};

rate_group_s rate_hacking   { "Hacking (ship, enemies, walls, enemy fire)" },
             rate_hackpath  { "Hacking enemy patterns (figure-8, sway, spin)" },
             rate_hackfire  { "Hacking enemy fire cycle (pause timers)" },
             rate_hackburst { "Hacking enemy gun burst (cooldown)" },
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
             rate_fxcache   { "Effect model cache (kept 5 frames)" },
             rate_slowmo    { "Slow motion and hit-stop lengths (frames)" },
             rate_camsnap   { "Camera snap after a reset (frames)" },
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
             rate_animals   { "Animal mounts (turn, charge and slow-down ramps)" },
             rate_objtimers { "Object timers (1/60 s per frame)" },
             rate_enemyramp { "Enemy walk blend, turn limits and spins" },
             rate_eases     { "Per-frame eases, ramps and spins (entities)" },
             rate_menulist  { "Menu list scrolling" },
             rate_marquee   { "Settings text scrolling (long values)" },
             rate_marqueepp { "Settings text scrolling (back and forth, delays)" };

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

// sse op xmm, dword ptr [rip+target]  (prefix F3 = scalar single, op e.g. 59h = mulss)
void
SseRip (emitter_s& e, uint8_t op, int xmm, const volatile void* target, uint8_t prefix = 0xF3)
{
  e.bytes ({ prefix });
  if (xmm >= 8)
    e.bytes ({ 0x44 });
  e.bytes ({ 0x0F, op, static_cast <uint8_t> (0x05 | ((xmm & 7) << 3)) });
  e.rip   (target);
}

constexpr uint8_t sse_movss = 0x10, sse_store = 0x11, sse_addss = 0x58, sse_mulss = 0x59,
                  sse_subss = 0x5C, sse_minss = 0x5D, sse_divss = 0x5E, sse_maxss = 0x5F;
constexpr uint8_t cc_ae     = 0x3;

void
CopyCode (emitter_s& e, const uint8_t* src, size_t len)
{
  memcpy (e.p, src, len);
  e.p += len;
}

// The shared routine: rate->step = enabled ? clamp (frame time factor) : 1.0, and its
//   fixed-point forms.  Every thread that runs a stub writes the same values each frame.
uint8_t*
BuildRateStep (emitter_s& e, uint8_t* timer, uint8_t* getter)
{
  uint8_t* fn = e.p;

  e.bytes ({ 0x9C, 0x50, 0x51 });                                 // pushfq | push rax | push rcx
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  SseRip  (e, sse_movss, 0, &rate->one);                          // xmm0 = 1.0
  e.cmp_byte0 (&rate->enabled);
  auto off = e.jcc8 (cc_e);
  e.bytes ({ 0x48, 0x8D, 0x0D }); e.rip (timer);                  // lea rcx,[timer]
  e.call  (getter);                                               // xmm0 = frame time factor (leaf: rax, xmm0)
  SseRip  (e, sse_maxss, 0, &rate->step_min);
  SseRip  (e, sse_minss, 0, &rate->step_max);
  e.bind8 (off);
  SseRip  (e, sse_store, 0, &rate->step);
  SseRip  (e, sse_mulss, 0, &rate->x256);
  e.bytes ({ 0xF3, 0x0F, 0x2D, 0xC0 });                           // cvtss2si eax,xmm0
  e.bytes ({ 0x89, 0x05 }); e.rip (&rate->step256);
  SseRip  (e, sse_movss, 0, &rate->step);
  SseRip  (e, sse_mulss, 0, &rate->x65536);
  e.bytes ({ 0xF3, 0x0F, 0x2D, 0xC0 });                           // cvtss2si eax,xmm0
  e.bytes ({ 0x89, 0x05 }); e.rip (&rate->step_q16);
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
  e.bytes ({ 0xF3, 0x0F, 0x5A, 0x0D }); e.rip (&rate->step);     // cvtss2sd xmm1,[step]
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
  e.bytes ({ 0x3B, 0x05 }); e.rip (&rate->step_q16);              // cmp eax,[step_q16]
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
  e.bytes ({ 0x8B, 0x05 }); e.rip (&rate->step256);               // mov eax,[step256]
  e.bytes ({ 0x05 }); e.i32 (frames * 256 - 1);                   // add eax,frames*256-1
  e.bytes ({ 0x31, 0xD2 });                                       // xor edx,edx
  e.bytes ({ 0xF7, 0x35 }); e.rip (&rate->step256);               // div dword [step256]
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
  e.bytes ({ 0x8B, 0x05 }); e.rip (&rate->step256);               // mov eax,[step256]
  e.bytes ({ 0x05 }); e.i32 (frames * 256 - 1);                   // add eax,frames*256-1
  e.bytes ({ 0x31, 0xD2 });                                       // xor edx,edx
  e.bytes ({ 0xF7, 0x35 }); e.rip (&rate->step256);               // div dword [step256]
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
  e.bytes ({ 0x8B, 0x05 }); e.rip (&rate->step256);               // mov eax,[step256]
  e.bytes ({ 0x05 }); e.i32 (frames * 256 - 1);                   // add eax,frames*256-1
  e.bytes ({ 0x31, 0xD2 });                                       // xor edx,edx
  e.bytes ({ 0xF7, 0x35 }); e.rip (&rate->step256);               // div dword [step256]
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
  e.bytes ({ 0x8B, 0x05 }); e.rip (&rate->step256);               // mov eax,[step256]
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
  e.bytes  ({ 0x2B, 0x05 }); e.rip (&rate->step256);              // sub eax,[step256]
  CopyCode (e, site + 2, total - 2);
  e.jmp    (site + total);

  return stub;
}

// mov eax,[reg+src] | mov [reg+dst],eax (6 + 6 bytes): a timer of T seconds (re)loaded at the
//   start of a state.  At 60 FPS the state lasts whole frames, ceil (T x 60), and the changes
//     of state around it cost whole frames too; above 60 FPS those shrink to the frame time.
//       Above 60 FPS this loads (ceil (T x 60) + frames - per_step x step) / 60 instead: the
//         same time as at 60 FPS, less what the changes of state still cost at this rate.
//   Keeps every register but eax (left as the value stored) and the flags.
uint8_t*
BuildRateWholeFrameTimer (emitter_s& e, uint8_t* site, float frames, float per_step)
{
  SK_ReleaseAssert (site [0] == 0x8B && (site [1] & 0xC7) == 0x83 &&
                    site [6] == 0x89 && (site [7] & 0xC7) == 0x83);

  uint8_t* stub = e.p;
  uint8_t* data;

  CopyCode (e, site, 12);                                         // the original load and store
  e.call  (rate_step_fn);
  e.bytes ({ 0x9C });                                             // pushfq
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xE0 });                     // lea rsp,[rsp-20h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  e.bytes ({ 0x0F, 0x11, 0x4C, 0x24, 0x10 });                     // movups [rsp+10h],xmm1
  SseRip  (e, sse_movss, 1, &rate->step);
  e.bytes ({ 0x0F, 0x2F, 0x0D }); e.rip (&rate->step_whole);      // comiss xmm1,[step_whole]
  auto at60 = e.jcc8 (cc_ae);                                     // (60 FPS, or the setting off)
  e.bytes ({ 0x66, 0x0F, 0x6E, 0xC0 });                           // movd xmm0,eax
  SseRip  (e, sse_mulss, 0, &rate->x60);
  SseRip  (e, sse_subss, 0, &rate->frame_eps);
  e.bytes ({ 0x66, 0x0F, 0x3A, 0x0A, 0xC0, 0x0A });               // roundss xmm0,xmm0,0Ah (up)
  auto k_frames = e.p + 4;                                        // (its disp32, patched below)
  e.bytes ({ 0xF3, 0x0F, 0x58, 0x05 }); e.i32 (0);                // addss xmm0,[frames]
  auto k_step   = e.p + 4;
  e.bytes ({ 0xF3, 0x0F, 0x59, 0x0D }); e.i32 (0);                // mulss xmm1,[per_step]
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xC1 });                           // subss xmm0,xmm1
  SseRip  (e, sse_divss, 0, &rate->x60);
  e.bytes ({ 0x66, 0x0F, 0x7E, 0xC0 });                           // movd eax,xmm0
  CopyCode (e, site + 6, 6);                                      // mov [reg+dst],eax
  e.bind8 (at60);
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x0F, 0x10, 0x4C, 0x24, 0x10 });                     // movups xmm1,[rsp+10h]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x20 });                     // lea rsp,[rsp+20h]
  e.bytes ({ 0x9D });                                             // popfq
  e.jmp   (site + 12);

  data = e.p;
  memcpy (e.p, &frames,   4); e.p += 4;
  memcpy (e.p, &per_step, 4); e.p += 4;

  auto patch = [](uint8_t* disp, const uint8_t* target)
  {
    const auto rel = static_cast <int32_t> (target - (disp + 4));
    memcpy (disp, &rel, 4);
  };
  patch (k_frames,     data);
  patch (k_step,       data + 4);

  return stub;
}

// <len bytes of the original> | above 60 FPS, if the timer [rbx+disp] > 0 (it was just reloaded):
//   timer += (frames - per_step x step) / 60, the time that changes of state cost at 60 FPS
//     on top of the timer, less what they still cost at this rate.
//   Keeps every register and the flags.
uint8_t*
BuildRateAddLostFrames (emitter_s& e, uint8_t* site, size_t len, int32_t disp,
                        float frames, float per_step)
{
  uint8_t* data = e.p;

  memcpy (e.p, &frames,   4); e.p += 4;
  memcpy (e.p, &per_step, 4); e.p += 4;

  uint8_t* stub = e.p;

  auto rbx_disp = [&](uint8_t op, uint8_t xmm)                     // op xmm,[rbx+disp]
  {
    e.bytes ({ 0xF3, 0x0F, op, static_cast <uint8_t> (0x83 | (xmm << 3)) });
    e.i32   (disp);
  };

  CopyCode (e, site, len);
  e.call  (rate_step_fn);
  e.bytes ({ 0x9C });                                             // pushfq
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xE0 });                     // lea rsp,[rsp-20h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  e.bytes ({ 0x0F, 0x11, 0x4C, 0x24, 0x10 });                     // movups [rsp+10h],xmm1
  SseRip  (e, sse_movss, 1, &rate->step);
  e.bytes ({ 0x0F, 0x2F, 0x0D }); e.rip (&rate->step_whole);      // comiss xmm1,[step_whole]
  auto at60 = e.jcc8 (cc_ae);                                     // (60 FPS, or the setting off)
  rbx_disp (sse_movss, 0);                                        // movss xmm0,[rbx+disp]
  e.bytes ({ 0x0F, 0x57, 0xC9 });                                 // xorps xmm1,xmm1
  e.bytes ({ 0x0F, 0x2F, 0xC1 });                                 // comiss xmm0,xmm1
  auto idle = e.jcc8 (cc_be);                                     // (not reloaded: nothing fired)
  SseRip  (e, sse_movss, 1, &rate->step);
  SseRip  (e, sse_mulss, 1, data + 4);                            // xmm1 = per_step x step
  SseRip  (e, sse_movss, 0, data);
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0xC1 });                           // subss xmm0,xmm1
  SseRip  (e, sse_divss, 0, &rate->x60);
  rbx_disp (sse_addss, 0);                                        // addss xmm0,[rbx+disp]
  rbx_disp (sse_store, 0);                                        // movss [rbx+disp],xmm0
  e.bind8 (at60);
  e.bind8 (idle);
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x0F, 0x10, 0x4C, 0x24, 0x10 });                     // movups xmm1,[rsp+10h]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x20 });                     // lea rsp,[rsp+20h]
  e.bytes ({ 0x9D });                                             // popfq
  e.jmp   (site + len);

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
uint8_t*
BuildRateChase (emitter_s& e, bool inverse = false)
{
  uint8_t* fn = e.p;

  e.call  (rate_step_fn);
  e.bytes ({ 0x9C });                                             // pushfq
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xE0 });                     // lea rsp,[rsp-20h]
  e.bytes ({ 0x0F, 0x11, 0x4C, 0x24, 0x10 });                     // movups [rsp+10h],xmm1
  SseRip  (e, sse_movss, 1, &rate->step);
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
    e.bytes ({ 0xD9, 0xE8, 0xD8, 0x35 }); e.rip (&rate->step);    // fld1 | fdiv [step]
  } else {
    e.bytes ({ 0xD9, 0x05 }); e.rip (&rate->step);                // fld [step]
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

// movss [reg+disp8],xmmN (no REX) -> stores xmmN / step: a count in 60 FPS frames that the
//   game counts down by 1.0 per frame.  Keeps xmm0, xmmN and the flags.
uint8_t*
BuildRateFramesStoreXmm (emitter_s& e, uint8_t* site)
{
  if (site [0] != 0xF3 || site [1] != 0x0F || site [2] != 0x11 || (site [3] & 0xC0) != 0x40)
    return nullptr;

  uint8_t*      stub = e.p;
  const uint8_t n    = static_cast <uint8_t> ((site [3] >> 3) & 7);

  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0xF0 });                     // lea rsp,[rsp-10h]
  e.bytes ({ 0x0F, 0x11, 0x04, 0x24 });                           // movups [rsp],xmm0
  e.call  (rate_step_fn);
  e.bytes ({ 0x0F, 0x28, static_cast <uint8_t> (0xC0 | n) });     // movaps xmm0,xmmN
  SseRip  (e, sse_divss, 0, &rate->step);
  e.bytes ({ 0xF3, 0x0F, 0x11, static_cast <uint8_t> (site [3] & 0xC7), site [4] }); // movss [reg+disp8],xmm0
  e.bytes ({ 0x0F, 0x10, 0x04, 0x24 });                           // movups xmm0,[rsp]
  e.bytes ({ 0x48, 0x8D, 0x64, 0x24, 0x10 });                     // lea rsp,[rsp+10h]
  e.jmp   (site + 5);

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
  //   last check).  Conditions are mruby data; the memory is reused, so making
  //     one always resets its entry.
  std::unordered_map <uintptr_t, uint64_t>
                       seen;
  bool                 ready       = false;
} signals;

uint8_t*& SignalWriteList (void) { return *reinterpret_cast <uint8_t **> (signals.store + 0x28); }
uint8_t*& SignalReadList  (void) { return *reinterpret_cast <uint8_t **> (signals.store + 0x30); }

void TriggerLatchScan (uint8_t* list, uint64_t seq); // Script event triggers, below

void
SignalPruneSeen (uint64_t now)
{
  if (signals.seen.size () > 4096)
  {
    std::erase_if (signals.seen, [now](const auto& kv) { return kv.second + 600 < now; });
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

  if ( (! signals.ready) || rate == nullptr || (! rate->enabled) ||
       list != SignalWriteList () )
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

    signals.seen [reinterpret_cast <uintptr_t> (dst)] = signals.read_seq;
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

  if ( cond == nullptr || (! signals.ready) || rate == nullptr || (! rate->enabled) )
    return hit;

  const uint32_t kind = *reinterpret_cast <uint32_t *> (cond);

  if (kind != 1 && kind != 3) // Signal and signal-once conditions
    return hit;

  auto* cs = reinterpret_cast <CRITICAL_SECTION *> (signals.store);

  EnterCriticalSection (cs);

  const uint64_t now  = signals.read_seq;
  auto           seen = signals.seen.find (reinterpret_cast <uintptr_t> (cond));

  // Lists read after the one it saw last; nothing for a condition not made by a script
  if (! hit && seen != signals.seen.end () && seen->second < now)
  {
    const uint64_t from = seen->second;
    uint8_t*       read = SignalReadList ();

    for (auto& h : signals.ring)
    {
      if (h.list == nullptr || h.seq <= from || h.seq >= now)
        continue;

      SignalReadList () = h.list;
      hit               = signals.check (cond);
      SignalReadList () = read;

      if (hit)
        break;
    }
  }

  if (seen != signals.seen.end ())
    seen->second = now;

  LeaveCriticalSection (cs);

  return hit;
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
//               updated, is lost, and the script waits forever for it (Ending E:
//                 no "Do you give up?" prompt after a death).
//
//   * Kept signals: as each frame's read list rotates out (SignalListRotate), every
//       enabled trigger the game did not test in that frame is tested against it.
//         A signal that newly appeared (it was not there the frame before, so a
//           signal held over many frames does not run the handler twice) is kept
//             until the trigger is idle again; the game's test then reports it and
//               the handler starts as it would have.  Kept signals expire after 30 s.
//////////////////////////////////////////////////////////////////////////////
using TriggerSignalTest_pfn = bool  (*)(uint8_t* store, uint8_t* key, uint8_t* cond);

struct trigger_state_s
{
  uint64_t seen_seq    = 0;     // Last scan that found the trigger
  uint64_t checked_seq = 0;     // Last frame the game tested its signal
  uint64_t fiber       = 0;     // Handler fiber (+190h) at the last scan
  uint64_t kept_ms     = 0;     // When a signal was kept (0 = none)
  bool     present     = false; // Its signal was in the last scanned list
};

struct
{
  TriggerSignalTest_pfn test     = nullptr;
  uint8_t**             managers = nullptr;  // First script manager; next at +21A8h
  std::unordered_map <uintptr_t, trigger_state_s>
                        state;
  bool                  ready    = false;
} triggers;

constexpr ptrdiff_t ScriptMgrNext     = 0x21A8,
                    ScriptMgrTriggers = 0x20,    // Trigger object* array, count at +28h
                    TriggerDone       = 0x04,
                    TriggerKey        = 0x08,
                    TriggerCond       = 0x18,
                    TriggerOwner      = 0x38,    // Name (char*) at +28h
                    TriggerFiber      = 0x190,
                    TriggerSenders    = 0x1A0;   // Optional list: data +8h, count +10h, 18h each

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

// From SignalListRotate (store locked): 'list' was the read list of frame 'seq'
void
TriggerLatchScan (uint8_t* list, uint64_t seq)
{
  if ((! triggers.ready) || triggers.managers == nullptr)
    return;

  const uint64_t now_ms = GetTickCount64 ();
  int            guard  = 0;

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
      const uint64_t fiber = *reinterpret_cast <uint64_t *> (t + TriggerFiber);
      const bool     busy  = fiber != 0 || *reinterpret_cast <uint32_t *> (t + TriggerFiber + 8) != 0;

      s.seen_seq = seq;

      // A new handler fiber: the handler started (and used any kept signal)
      if (known && fiber != 0 && fiber != s.fiber)
      {
        if (s.kept_ms != 0)
          SK_LOGi0 (L"Script event %hs: handler started (kept signal)", TriggerName (t));

        s.kept_ms = 0;
      }

      s.fiber = fiber;

      if (s.kept_ms != 0 && now_ms - s.kept_ms > 30000)
      {
        SK_LOGi0 (L"Script event %hs: kept signal expired", TriggerName (t));
        s.kept_ms = 0;
      }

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

      if (rising && known && s.checked_seq != seq && s.kept_ms == 0)
      {
        s.kept_ms = now_ms | 1;

        SK_LOGi0 ( L"Script event %hs: signal kept (%ls)", TriggerName (t),
                     busy ? L"its handler is still running" : L"not tested that frame" );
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

  if ( (! triggers.ready) || rate == nullptr || (! rate->enabled) || cond == nullptr )
    return hit;

  auto* cs = reinterpret_cast <CRITICAL_SECTION *> (signals.store);

  EnterCriticalSection (cs);

  auto it = triggers.state.find (reinterpret_cast <uintptr_t> (cond - TriggerCond));

  if (it != triggers.state.end ())
  {
    it->second.checked_seq = signals.read_seq;

    if ((! hit) && it->second.kept_ms != 0)
      hit = true;
  }

  LeaveCriticalSection (cs);

  return hit;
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
//////////////////////////////////////////////////////////////////////////////
using InputCountdown_pfn = void (__fastcall *)(uint8_t* input);
      InputCountdown_pfn InputCountdown_Original = nullptr;

constexpr ptrdiff_t Input_Buffers     = 0x770;
constexpr int       Input_BufferCount = 8;

struct input_countdown_s
{
  uint8_t* input = nullptr;
  float    acc   = 0.0f;   // 60 FPS frames of time not yet counted down
};

input_countdown_s input_countdown [8];

void
__fastcall
InputCountdown_Detour (uint8_t* input)
{
  const auto& g = game_globals;

  float step = 1.0f;

  if (rate != nullptr && rate->enabled && g.timer != nullptr && g.timer_get != nullptr)
    step = std::clamp (g.timer_get (g.timer), rate->step_min, rate->step_max);

  // The game's own countdown at 60 FPS and below (a frame's step jitters around 1)
  if (step >= 0.95f)
    return InputCountdown_Original (input);

  // Each input object keeps its own unspent time (the player's, plus any NPC that has one)
  input_countdown_s* slot = nullptr;

  for (auto& c : input_countdown)
  {
    if (c.input == input) { slot = &c; break; }
    if (c.input == nullptr && slot == nullptr) slot = &c;
  }

  if (slot == nullptr)
  {
    slot = &input_countdown [reinterpret_cast <uintptr_t> (input) % std::size (input_countdown)];
    slot->acc = 0.0f;
  }

  if (slot->input != input)
  {
    slot->input = input;
    slot->acc   = 0.0f;
  }

  slot->acc += step;

  const int frames = static_cast <int> (slot->acc);

  if (frames <= 0)
    return;

  slot->acc -= static_cast <float> (frames);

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
  FrameTime_Original (timer, measure, fixed);

  if (measure != 0 && rate != nullptr && rate->enabled && rate_steplock.installed)
  {
    auto* step = reinterpret_cast <float *> (timer + 0xB0);
         *step = RoundFrameStep (*step);
  }
}

//////////////////////////////////////////////////////////////////////////////
// Material clock (grass, trees, other material animations)
//
//  exe+7609B0 (2021+ code, one caller, exe+2F445D) returns the play time in 1/60 s as a float:
//    hours (u16) x 216000 + the frames of the current hour.  It goes to exe+1780FD0 / FE0, and the
//      wind and sway constants are that times a speed.  A float counts single frames only up to
//        2^24 (77.7 h): past that the clock moves in steps of 2 frames (sway at 30 Hz), past 155 h
//          4 frames, 311 h 8 frames...  Long saves get stuttering grass and trees (checked live
//            with the hours set to 100 and 300).
//
//  This returns a clock of its own instead: it starts at 0 and adds what the play time adds each
//    frame, so it runs exactly as the original (stops when play time stops) but stays small.  It
//      only ever counts up: objects keep the clock as a start time (obj+8A8: exe+74D8BA, 74E200,
//        759386) and measure from it.  Jumps of the play time (loading a save) are not followed.
//////////////////////////////////////////////////////////////////////////////
using MaterialClock_pfn = float (__fastcall *)(void);
MaterialClock_pfn MaterialClock_Original = nullptr;

struct material_clock_s
{
  const uint16_t* hours   = nullptr;
  const float*    frames  = nullptr;
  double          last    = 0.0;
  double          clock   = 0.0;
  bool            started = false;
} material_clock;

float
__fastcall
MaterialClock_Detour (void)
{
  auto& c = material_clock;

  if (rate == nullptr || (! rate->enabled) || (! rate_matclock.installed))
  {
    c.started = false;
    return MaterialClock_Original ();
  }

  const double now = static_cast <double> (*c.hours) * 216000.0 + static_cast <double> (*c.frames);

  if (c.started)
  {
    const double delta = now - c.last;

    // Up to a minute per frame; anything else is a load or a new game
    if (delta > 0.0 && delta < 3600.0)
      c.clock += delta;
  }

  c.last    = now;
  c.started = true;

  return static_cast <float> (c.clock);
}

void
InstallRateFixes (void)
{
  if (site_frametime.addr == nullptr)
  {
    SK_LOGi0 (L"Frame-rate fixes: the frame time getter was not found");
    return;
  }

  uint8_t* timer  = DecodeRipTarget (site_frametime.addr,     3, 7);
  uint8_t* getter = DecodeRipTarget (site_frametime.addr + 7, 1, 5);

  auto* mem =
    AllocNear (reinterpret_cast <uintptr_t> (site_frametime.addr), rate_mem_size);

  if (mem == nullptr)
  {
    SK_LOGi0 (L"Frame-rate fixes: could not allocate memory near the executable!");
    return;
  }

  rate = reinterpret_cast <rate_data_s *> (mem);
  *rate = { };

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

  emitter_s e;
            e.p = mem + 64;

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

  // Hacking enemy fire cycle (the core turrets, same class as the pattern flyers above):
  //   armed for a window [+3734] of 0.1 s (from +3730), then a pause [+373C] of 0.01 s
  //     (from +3738), firing whenever armed and the cooldown +36F8 (0.1 s from +3768) is out.
  //       The timers count the entity delta, but at 60 FPS each state lasts whole frames and
  //         every change of state costs one: 8-9 frames a volley, against about 0.11 s plus
  //           a few frame times above 60 FPS.  Measured: 7.1 volleys/s at 60 FPS, 8.9 at 316.
  //
  //   Only the pause is lengthened.  The window must stay as long as the cooldown, or the
  //     cooldown runs out inside the window and the core fires twice per window.
  //
  //   update exe+6c7ec0 (this core): the pause loads on the frame the window runs out and
  //     counts from the next one; arming waits for the cooldown and returns, firing comes on
  //       the next frame.  At 60 FPS the cooldown, as long as the window, is often still a
  //         hair over 0 after 6 frames (float), costing a frame half the time.  60 FPS: fire,
  //           5 frames, pause loaded, 3.5 frames on average to the next fire.  Above 60 FPS:
  //             0.1 + pause + one frame time.  Pause = (ceil (P x 60) + 1.5 - step) / 60.
  //   update exe+6c7640: window and pause both count down on the frame they are loaded, and
  //     the window again on the frame that arms and fires.  Pause = (ceil + 0.5 - step) / 60.
  //     (Simulated, 75-500 FPS: 7.1 and 8.0 volleys/s, as at 60 FPS; 8.3-9.0 without.)
  {
    auto pause1 = FindAll ("Hacking fire pause",        "8B 83 38 37 00 00 89 83 3C 37 00 00 FF 83 EC 3F 00 00 48 8B CB",    0);
    auto pause2 = FindAll ("Hacking fire pause (alt.)", "89 83 F4 36 00 00 8B 83 38 37 00 00 89 83 3C 37 00 00 48 8B CB E8", 6);

    bool ok = all ({ &pause1, &pause2 });

    if (ok)
    {
      jumps.push_back ({ pause1 [0], BuildRateWholeFrameTimer (e, pause1 [0], 0.5f, 1.0f), 12 });
      jumps.push_back ({ pause2 [0], BuildRateWholeFrameTimer (e, pause2 [0], 1.5f, 1.0f), 12 });
    }

    finish (rate_hackfire, ok);
  }

  // Hacking enemy gun burst (exe+6c8650, an attack of the AI exe+6c9260): after a 1 s wind-up,
  //   two rows of three guns fire together whenever the cooldown +36F8 is out; each shot
  //     reloads it (from +3768, 0.1 s on the core).  Above 0 the cooldown is counted down and
  //       the function returns, so the frame it runs out on fires nothing: at 60 FPS a burst
  //         every 7-8 frames (8.06/s), above 60 FPS every 0.1 s plus about a frame (9.6/s at
  //           316 FPS).  After the guns' loop (only reached having fired, or with every gun
  //             masked off, when the cooldown is left alone) the cooldown gets
  //               (1.5 - 1.5 x step) / 60 more.  Simulated, 90-500 FPS: 7.9-8.0 bursts/s.
  {
    auto burst = FindAll ("Hacking gun burst", "4C 8D 8B 90 00 00 00 48 8B CB 4C 8D 44 24 40 48 8D 54 24 30 E8 ?? ?? ?? ?? FF C6 83 FE 03 0F 8C ?? ?? ?? ?? 44 0F 28 64 24 50", 36);

    bool ok = all ({ &burst });

    if (ok)
      jumps.push_back ({ burst [0], BuildRateAddLostFrames (e, burst [0], 6, 0x36F8, 1.5f, 1.5f), 6 }); // movaps xmm12,[rsp+50h]

    finish (rate_hackburst, ok);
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
  //     per frame ([+2C], [+38], [+40], [+50], [+60]; the [+68] delay before the main slow
  //       motion by 1.0), so they end twice as fast at 120 FPS (measured: 120 frames at x0.5
  //         lasted 2.0 s at 60 FPS, 1.0 s at 120).  The main slow motion [+18] already counts
  //           with the frame time.  Each setter converts its length from 60 FPS frames.
  {
    auto s2c   = FindAll ("Slow motion length [+2C]",     "F3 0F 11 73 28 89 7B 2C 48 8B 5C 24 40",                       0);
    auto s50   = FindAll ("Slow motion length [+50]",     "F3 0F 11 73 54 89 73 50 C7 43 58 00 00 70 42",                 0);
    auto s60   = FindAll ("Slow motion length [+60]",     "F3 0F 11 77 5C 89 77 60 83 BF E8 00 00 00 00",                 0);
    auto s38   = FindAll ("Slow motion length [+38]",     "F3 0F 11 7B 30 F3 0F 11 73 34 89 7B 38",                       5);
    auto s40   = FindAll ("Slow motion length [+40]",     "F3 0F 11 49 3C 44 89 41 40 C3",                                0);
    auto s68   = FindAll ("Slow motion delay [+68]",      "F3 0F 11 7B 70 F3 0F 11 73 68 EB",                             5);
    auto set38 = FindAll ("Slow motion length [+38] set", "66 0F 6E C2 0F 57 C9 0F 5B C0 0F 2F C1 76 10 66 0F 6E 41 38", 0);

    // Actor hit-stops: each actor's time node (exe+14BAD0: scale, frames r8d, delay r9d) is
    //   counted down by one per frame (exe+14C090: delay +28, then frames +24), and enemies
    //     can queue one behind a delay of their own (exe+62EA10: +6178, counted down per frame
    //       at exe+600A92).  A hit freezes the struck enemy (and 2B) at 1% for 3 frames: 50 ms
    //         at 60 FPS, 25 ms at 120.  Em8000 (chapter 17-6) finished its attacks ~0.5 s
    //           sooner under attack at 120.  Optional: a build without them keeps the rest.
    auto node  = FindAll ("Entity hit-stop length (time node)", "F3 0F 11 48 14 44 89 40 24 44 89 48 28 C3",                         0);
    auto queue = FindAll ("Entity hit-stop delay (enemy)",      "F3 0F 11 B1 ?? ?? 00 00 44 89 89 ?? ?? 00 00 89 99 ?? ?? 00 00 48 8B 5C 24 40", 8);

    bool ok = all ({ &s2c, &s50, &s60, &s38, &s40, &s68, &set38 });

    uint8_t* delay = ok ? BuildRateFramesStoreXmm (e, s68 [0]) : nullptr;

    ok = ok && delay != nullptr;

    if (ok)
    {
      jumps.push_back ({ s2c   [0], BuildRateFramesReg (e, s2c [0], 5, 8, 7), 8 }); // movss [rbx+28h],xmm6 | mov [rbx+2Ch],edi
      jumps.push_back ({ s50   [0], BuildRateFramesReg (e, s50 [0], 5, 8, 6), 8 }); // movss [rbx+54h],xmm6 | mov [rbx+50h],esi
      jumps.push_back ({ s60   [0], BuildRateFramesReg (e, s60 [0], 5, 8, 6), 8 }); // movss [rdi+5Ch],xmm6 | mov [rdi+60h],esi
      jumps.push_back ({ s38   [0], BuildRateFramesReg (e, s38 [0], 5, 8, 7), 8 }); // movss [rbx+34h],xmm6 | mov [rbx+38h],edi
      jumps.push_back ({ s40   [0], BuildRateFramesReg (e, s40 [0], 5, 9, 8), 9 }); // movss [rcx+3Ch],xmm1 | mov [rcx+40h],r8d
      jumps.push_back ({ s68   [0], delay,                                     5 }); // movss [rbx+68h],xmm6
      jumps.push_back ({ set38 [0], BuildRateFramesEdx (e, set38 [0], 0, 7),   7 }); // edx | movd xmm0,edx | xorps xmm1,xmm1

      for (auto* n : node)
      {
        jumps.push_back ({ n,     BuildRateFramesReg (e, n,     5, 9, 8), 9 });   // movss [rax+14h],xmm1 | mov [rax+24h],r8d
        jumps.push_back ({ n + 9, BuildRateFramesReg (e, n + 9, 0, 5, 9), 5 });   // mov [rax+28h],r9d | ret
      }

      for (auto* q : queue)                                                        // mov [rcx+6178h],r9d
        jumps.push_back ({ q, BuildRateFramesReg (e, q, 0, 7, 9), 7 });
    }

    finish (rate_slowmo, ok);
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
  {
    std::vector <std::vector <uint8_t*>> sites = {
      FindAll ("Angle ease: Player turn (0.3)", "0F 28 C6 41 0F 28 DD E8 ?? ?? ?? ??", 7),
      FindAll ("Angle ease: Flight unit turn (0.2, x2)", "0F 28 DF F3 0F 10 15 ?? ?? ?? ?? F3 41 0F 10 86 84 00 00 00 E8 ?? ?? ?? ??", 20, 2),
      FindAll ("Angle ease: Player state turn (0.2)", "F3 0F 10 15 ?? ?? ?? ?? 41 0F 28 C1 E8 ?? ?? ?? ??", 12),
      FindAll ("Angle ease: Player state turn (0.3)", "F3 0F 10 15 ?? ?? ?? ?? 0F 28 C8 0F 28 C6 E8 ?? ?? ?? ??", 14),
      FindAll ("Angle ease: Shoot 'em up facing (1 deg)", "41 0F 28 C8 F3 0F 10 87 7C 6A 01 00 E8 ?? ?? ?? ??", 12),
      FindAll ("Angle ease: Part turn 546890", "F3 0F 10 15 ?? ?? ?? ?? 0F 28 CF 0F 28 C6 E8 ?? ?? ?? ??", 14),
      FindAll ("Angle ease: Part turn (30 deg, x2)", "F3 0F 10 1D ?? ?? ?? ?? 0F 28 D6 F3 0F 10 83 94 00 00 00 E8 ?? ?? ?? ??", 19, 2),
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
  //   - Walk blend (WalkStateEnemy and kin, 18 copies): +3A1C += +CA0 x 0.01 per frame up to
  //       1.0, the weight of the walk direction blend (exe+266080 -> move exe+471B20).
  //   - Turn limit ramps (+275BC, Em1050 / Em5000 / Em8000 / Em8002 / Em2000 kin, 10 copies right
  //       after a call): the cap handed to the turn function exe+4FE750 grows 0.5 degree per
  //         frame up to 5; the turn scales by the time step, its cap ramp did not.
  //   - Spins: Em1050 +275BC 2 degrees per frame (exe+5B784F), Em2000 +275BC 2 degrees and yaw
  //       1.5 degrees per frame (exe+6A1C7B, 6A1D67).
  //   Each constant becomes constant x step.
  {
    auto walk  = FindAll ("Enemy walk blend ramp (+3A1C)",
      "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 ?? 1C 3A 00 00", 0, 18);
    auto cap   = FindAll ("Enemy turn limit ramp (+275BC)",
      "E8 ?? ?? ?? ?? F3 0F 10 ?? BC 75 02 00 F3 0F 58 05", 13, 10);
    auto spin1 = FindAll ("Enemy spin (Em1050 +275BC)",
      "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 BC 75 02 00 E8 ?? ?? ?? ?? F3 0F 10 BF C0 75 02 00", 0);
    auto spin2 = FindAll ("Enemy spin (Em2000 +275BC)",
      "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 BC 75 02 00 E8 ?? ?? ?? ??", 0);
    auto spin3 = FindAll ("Enemy spin (Em2000 yaw)",
      "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 94 00 00 00 E8 ?? ?? ?? ?? F3 0F 10 83 BC 75 02 00", 0);

    const bool ok = all ({ &walk, &cap, &spin1, &spin2, &spin3 });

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

      for (auto* site : walk)
        jumps.push_back ({ site, BuildRateRipScale (e, site, 0), 8 });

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
      { "F3 0F 59 05 ?? ?? ?? ?? 48 8B 07 F3 0F 58 87 54 0C 00 00", 0, 1, ease_share, 0 }, // exe+465FAA animal +C54 mulss 0.01667
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? 0F 2F C2 F3 0F 11 87 58 0C 00 00", 0, 2, ease_add, 0 }, // exe+46621B animal +C58 addss 0.001
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 87 74 1A 00 00 F3 0F 11 87 74 1A 00 00 F3 0F 10 8F 78 1A 00 00", 0, 1, ease_share, 0 }, // exe+4A826F Pl0000 +1A74 mulss 0.005556
      { "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 8F 98 14 00 00", 0, 1, ease_add, 0 }, // exe+4B6591 Pl0000 +1494 subss 0.1
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 87 74 1A 00 00 F3 0F 11 87 74 1A 00 00 0F 2F C6", 0, 1, ease_share, 0 }, // exe+4BD125 Pl0000 +1A74 mulss 0.02222
      { "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4E 54 F3 0F 11 4E 54 0F 28 DE", 0, 1, ease_share, 1 }, // exe+4C1286 Pl0000 +54 mulss 0.05
      { "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4E 54 F3 0F 11 4E 54 4C 8D 9C 24 D0 00 00 00", 0, 1, ease_share, 1 }, // exe+4C7B20 Pl0000 +54 mulss 0.05
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 2F C7 F3 0F 11 83 7C 1A 00 00", 0, 1, ease_add, 0 }, // exe+4C83E1 Pl0000 +1A7C subss 0.025
      { "F3 0F 59 15 ?? ?? ?? ?? F3 0F 11 97 74 1A 00 00", 0, 1, ease_decay, 2 }, // exe+4CE52E Pl0000 +1A74 mulss 0.9
      { "F3 0F 5C 0D ?? ?? ?? ?? 0F 2F C8 F3 0F 11 8F 7C 1A 00 00", 0, 1, ease_add, 1 }, // exe+4D82C9 Pl0000 +1A7C subss 0.01
      { "F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 4B 50", 0, 1, ease_share, 1 }, // exe+4E33DB Baa010 +50 mulss 0.1
      { "F3 0F 5C 05 ?? ?? ?? ?? F3 0F 11 87 84 6D 01 00", 0, 1, ease_add, 0 }, // exe+4FFD2B BehaviorScr +16D84 subss 0.002778
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 81 E8 5B 01 00", 0, 1, ease_decay, 0 }, // exe+518735 Baa010 +15BE8 mulss 0.95
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 14 6B 01 00", 0, 1, ease_add, 0 }, // exe+526D3E cModel +16B14 addss 0.005
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 C0 75 02 00", 0, 1, ease_add, 0 }, // exe+53E8EC Em0061 +275C0 addss 0.01
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 10 15 ?? ?? ?? ?? 0F 2F C2 F3 0F 11 87 C0 75 02 00", 0, 1, ease_add, 0 }, // exe+542A59 Em0061 +275C0 addss 0.01
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 87 CC 75 02 00", 0, 1, ease_add, 0 }, // exe+553015 Em0030 +275CC addss 0.001
      { "F3 0F 59 35 ?? ?? ?? ?? F3 0F 58 B7 BC 75 02 00", 0, 1, ease_share, 6 }, // exe+555556 Em0061 +275BC mulss 0.01
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 43 54", 0, 1, ease_share, 0 }, // exe+566A88 Em0030 +54 mulss 0.05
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
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 83 60 18 00 00", 0, 1, ease_share, 0 }, // exe+59614F EmBaseManagerImplement +1860 mulss 0.1
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F C7 F3 0F 11 87 C0 75 02 00", 0, 1, ease_add, 0 }, // exe+5AC453 Em0061 +275C0 addss 0.1
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 83 94 00 00 00 F3 0F 11 83 94 00 00 00", 0, 1, ease_share, 0 }, // exe+5ADAB4 Em0061 +94 mulss 0.004363
      { "F3 0F 59 35 ?? ?? ?? ?? F3 0F 58 B6 BC 75 02 00", 0, 1, ease_share, 6 }, // exe+5B57D0 Em1050 +275BC mulss 0.01
      { "F3 0F 5C 05 ?? ?? ?? ?? 0F 28 BC 24 80 00 00 00", 0, 1, ease_add, 0 }, // exe+5B6EF3 Em1050 +275D0 subss 0.01
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 94 00 00 00 E8 ?? ?? ?? ?? F3 44 0F 10 87 BC 75 02 00", 0, 1, ease_add, 0 }, // exe+5B782D Em1050 +94 addss 0.01745
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 18 2D 00 00", 0, 1, ease_add, 0 }, // exe+5BE67D Em1050 +2D18 addss 0.1745
      { "F3 0F 58 05 ?? ?? ?? ?? C1 E8 08", 0, 1, ease_add, 0 }, // exe+5BE6BA Em1050 +2D1C addss 0.2618
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 83 70 1A 00 00", 0, 1, ease_add, 0 }, // exe+5BF601 Em1050 +1A70 addss 0.03491
      { "F3 0F 58 05 ?? ?? ?? ?? F3 0F 11 87 74 1A 00 00", 0, 1, ease_add, 0 }, // exe+5C1C73 Em1050 +1A74 addss 0.004363
      { "F3 0F 5C 05 ?? ?? ?? ?? 41 0F 2F C0 F3 0F 11 83 C4 75 02 00", 0, 1, ease_add, 0 }, // exe+5CAA24 Em1050 +275C4 subss 0.05
      { "F3 0F 58 05 ?? ?? ?? ?? 0F 2F 05 ?? ?? ?? ?? F3 0F 11 83 C4 75 02 00", 0, 1, ease_add, 0 }, // exe+5CB1CD Em1050 +275C4 addss 0.003333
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
      { "F3 0F 59 05 ?? ?? ?? ?? 48 8B F9", 0, 1, ease_share, 0 }, // exe+678030 BehaviorWeapon +4374 mulss 0.01396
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
      { "F3 0F 59 05 ?? ?? ?? ?? F3 0F 58 C6 F3 0F 11 4C 24 44 F3 0F 11 83 FC 17 00 00", 0, 4, ease_share, 0 }, // exe+5971CC EmBaseManagerImplement +17FC bob phase += +CA0 x 0.00873 (x4)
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

  SK_ReleaseAssert (e.p < mem + rate_mem_size);

  FlushInstructionCache (GetCurrentProcess (), mem, rate_mem_size);

  SK_LOGi0 (L"Frame-rate fixes: %d of %d installed, %zu bytes of stubs", rate_groups, rate_total, static_cast <size_t> (e.p - mem));
}

void InstallPatches (void);

} // namespace


void
SK_FAR_Input_Init (void)
{
  if (initialized)
    return;

  initialized = true;

  // Registers keys in FAR.ini, which nier.cpp writes right after this returns
  LoadSettings ();

  sse41 =
    IsProcessorFeaturePresent (PF_SSE4_1_INSTRUCTIONS_AVAILABLE);

  // The scans and patches take about half a second. This is called from SK_InitCore, which
  //   only starts hooking DXGI after the plug-in is initialized, and the game does not wait:
  //   it made its swap chain before IDXGIFactory::CreateSwapChain was hooked, so none of the
  //   swap chain overrides (ALLOW_TEARING, flip model, buffer count...) were applied.
  SK_Thread_CreateEx ([](LPVOID) -> DWORD
  {
    InstallPatches ();

    SK_Thread_CloseSelf ();

    return 0;
  }, L"[SK] NieR:Automata Input Patches");
}


namespace
{

void
InstallPatches (void)
{
  const DWORD64 scan_start = SK_QueryPerf ().QuadPart;

  const bool found_dodge   = FindSite (site_dodge) && DodgeJumpsAgree (site_dodge.addr);
#if 0 // Self-Destruct is the game's "B-Mode" key
  const bool found_suicide = FindSite (site_suicide);
#endif
  const bool found_mouse   = FindSite (site_mouse);
  const bool found_turn    = FindSite (site_turn);
                             FindSite (site_frametime); // Optional: frame-rate independent mouse
                             FindSite (site_sens);      // Optional: mouse ignores the game's sensitivity
  const bool found_camera  = FindSite (site_camera);
  const bool found_repeat  = FindSite (site_kbrepeat) && FindSite (site_padrepeat);
  const bool found_debug   = FindSite (site_debugmenu);
  const bool found_pause   = FindSite (site_pausemenu);
  const bool found_loading = FindSite (site_loadtype) && FindSite (site_loadwait) &&
                             FindSite (site_uitime)   && FindSite (site_loadflag);

  // Software cursor: the game's cursor visibility (read only), and the art read ahead
  if (FindSite (site_cursorshow))
  {
    soft_cursor::game_shown =
      reinterpret_cast <const volatile uint32_t *> (DecodeRipTarget (site_cursorshow.addr, 3, 7));

    if (settings.soft_cursor)
      soft_cursor::StartLoading ();
  }

  if (FindSite (site_toolmode))
  {
    tool_mode_flag =
      reinterpret_cast <const volatile uint32_t *> (DecodeRipTarget (site_toolmode.addr, 2, 10));
  }

  // For the debug tools (nier_debug_tools.cpp), decoded before anything is patched
  {
    auto& g = game_globals;

    if (found_pause)
    {
      uint8_t* match = site_pausemenu.addr - site_pausemenu.offset;

      g.pause_step  = reinterpret_cast <const volatile uint32_t *> (DecodeRipTarget (match + 0x18, 2, 10));
      g.pause_phase = reinterpret_cast <const volatile uint32_t *> (DecodeRipTarget (match + 0x27, 2, 10));
    }

    if (site_loadflag.addr != nullptr || FindSite (site_loadflag))
      g.not_loading = reinterpret_cast <const volatile uint32_t *> (DecodeRipTarget (site_loadflag.addr, 2, 6));

    g.flags = tool_mode_flag;

    if (site_frametime.addr != nullptr)
    {
      g.timer     = DecodeRipTarget (site_frametime.addr,     3, 7);
      g.timer_get = reinterpret_cast <SK_FAR_GameGlobals::timer_get_pfn> (DecodeRipTarget (site_frametime.addr + 7, 1, 5));
    }

    g.ready = true;
  }

  const bool found_pod     = FindSite (site_pod1) && FindSite (site_pod2);
  const bool found_taunt   = FindSite (site_taunt);
  const bool found_mmb     = FindSite (site_mmb1) && FindSite (site_mmb2);
  const bool found_mmbrun  = FindSite (site_mmbrun);
  const bool found_cursor  = FindSite (site_cursor);

  if (found_cursor)
  {
    cursor_store [0] = site_cursor.addr + 0x0B;
    cursor_store [1] = site_cursor.addr + 0x34;

    for (int i = 0; i < 2; ++i)
    {
      memcpy (cursor_orig [i], cursor_store [i], 8);
      cursor_frac [i] = reinterpret_cast <float *> (DecodeRipTarget (cursor_store [i], 4, 8));
    }

    has_cursor = true;
  }

  const bool found_lockpos = FindSite (site_lockpos);
  const bool found_input  = FindSite (site_input);
  const bool found_keytbl  = FindSite (site_keytbl);
  const bool found_keyupd  = FindSite (site_keyupd);
  const bool found_msgfind = FindSite (site_msgfind);

  uint8_t* key_fmt    = FindString ("key_%03d"); // Key icon names
  uint8_t* mouse_icon = FindString ("key_a03");  // The middle mouse button's icon

  // The places that build key icon names: mov r9d,eax | lea r8,[key_fmt]
  std::vector <uint8_t *> icon_sites;

  if (key_fmt != nullptr)
  {
    std::vector <uint8_t> bytes, mask;
    ParsePattern ("44 8B C8 4C 8D 05", bytes, mask);

    for ( uint8_t* p = ScanCode (bytes, mask);
                   p != nullptr;
                   p = ScanCode (bytes, mask, p + 1) )
    {
      if (DecodeRipTarget (p + 3, 3, 7) == key_fmt)
        icon_sites.push_back (p);
    }
  }

  SK_LOGi0 ( L"Signature scan took %.2f ms",
               static_cast <double> (SK_QueryPerf ().QuadPart - scan_start) * 1000.0 /
               static_cast <double> (SK_PerfFreq) );

  uint8_t* anchor =
    site_dodge.addr  != nullptr ? site_dodge.addr  :
    site_mouse.addr  != nullptr ? site_mouse.addr  :
    site_camera.addr != nullptr ? site_camera.addr : nullptr;

  if (anchor != nullptr)
  {
    auto* mem =
      AllocNear (reinterpret_cast <uintptr_t> (anchor), 4096);

    if (mem == nullptr)
      SK_LOGi0 (L"Could not allocate memory near the executable!");

    else
    {
      cave = reinterpret_cast <cave_data_s *> (mem);

      *cave = { };

      for (auto& m : cave->sign_mask) m = 0x80000000;

      cave->deadzone    = 200.0f;
      cave->mouse_scale = 100.0f;

      cave->min_frame_time  = 0.05f; // Never divide by zero (paused); 1.0 = 60 FPS
      cave->min_sensitivity = 0.05f; // The game's lowest is 0.1

      emitter_s e;
                e.p = mem + 256;

      // Input polling (and Taunt key) needs the player input update hook
      if (found_input)
      {
        has_input =
          MH_OK == SK_CreateFuncHook ( L"NieR:Automata Player Input Update",
                                         site_input.addr,
                                         PlayerInputUpdate_Detour,
                static_cast_p2p <void> (&PlayerInputUpdate_Original) );

        if (has_input)
          MH_QueueEnableHook (site_input.addr);
      }

      if (found_dodge && has_input)
      {
        auto* stub = BuildDodgeStub (e, site_dodge.addr);
        WriteJump (site_dodge.addr, stub);
        has_dodge = true;
      }

#if 0 // Self-Destruct is the game's "B-Mode" key
      if (found_suicide && has_input)
      {
        auto* stub = BuildSuicideStub (e, site_suicide.addr);
        WriteJump (site_suicide.addr, stub);
        has_suicide = true;
      }
#endif

      if (found_mouse && found_turn && found_camera && sse41)
      {
        auto* mouse  = BuildMouseStub  (e, site_mouse.addr);
        auto* turn   = BuildTurnStub   (e, site_turn.addr);
        auto* camera = BuildCameraStub (e, site_camera.addr);

        WriteJump (site_mouse.addr,  mouse,  8);
        WriteJump (site_turn.addr,   turn,  17);
        WriteJump (site_camera.addr, camera, 5);

        has_camera = true;
      }

      // Hacking: the ship aims at the mouse cursor
      if (FindSite (site_mouseinput) && FindSite (site_hackaim) && FindSite (site_camerap))
      {
        int32_t input_off = 0, // the player's input in the ship  (lea rcx,[rdi+n])
                mouse_off = 0; // the mouse's stick struct in it (lea rcx,[rbx+n])

        memcpy (&input_off, site_hackaim.addr    + 3, 4);
        memcpy (&mouse_off, site_mouseinput.addr + 3, 4);

        // The length getter: mouse first (cmp [rcx+724h],0 ... [rcx+mouse+178h]), then
        //   the gamepad (cmp [rcx+728h],0 | je | movss xmm1,[rcx+pad length])
        const uint8_t* getter = DecodeRipTarget (site_hackaim.addr + 0x16, 1, 5);

        static constexpr uint8_t head [] = { 0x83, 0xB9, 0x24, 0x07, 0x00, 0x00, 0x00, 0x0F, 0x57, 0xC0, 0x74 };
        static constexpr uint8_t pad  [] = { 0x83, 0xB9, 0x28, 0x07, 0x00, 0x00, 0x00, 0x74 };

        int32_t mouse_len = 0,
                pad_len   = 0;

        const bool getter_ok =
          memcmp (getter,      head, sizeof (head)) == 0 &&
          memcmp (getter + 29, pad,  sizeof (pad))  == 0 &&
          getter [12] == 0xF3 && getter [15] == 0x89 && getter [38] == 0xF3 && getter [41] == 0x89;

        if (getter_ok)
        {
          memcpy (&mouse_len, getter + 16, 4);
          memcpy (&pad_len,   getter + 42, 4);
        }

        if (getter_ok && mouse_len == mouse_off + 0x178 && site_hackaim.addr [0] == 0x48 && has_input)
        {
          hack_aim.input_off = input_off;
          hack_aim.mouse_off = mouse_off;
          hack_aim.pad_len   = pad_len;
          hack_aim.camera    = reinterpret_cast <uint8_t **> (DecodeRipTarget (site_camerap.addr, 3, 7));

          auto* aim = BuildHackAimStub (e, site_hackaim.addr, input_off);

          WriteJump (site_hackaim.addr, aim, 27);

          has_hackaim = true;

          // Optional: the 360 degree shoot-'em-up sections, same getter (length) as hacking
          if (FindSite (site_shmupaim) && DecodeRipTarget (site_shmupaim.addr + 0x03, 1, 5) == getter)
          {
            auto* shmup = BuildShmupAimStub (e, site_shmupaim.addr);
            WriteJump (site_shmupaim.addr, shmup, 8);
          }

          // Optional: without it, the virtual stick leaves the cursor visible and free
          if (FindSite (site_hacklock))
          {
            auto* lock = BuildHackLockStub (e, site_hacklock.addr);
            WriteJump (site_hacklock.addr, lock, 7);

            // Optional: the Pod in the 2D views (needs the unlock: the cursor is its aim).  Its
            //   length getter reads the mouse first, as the ship's (cmp [rcx+724h],0)
            if (FindSite (site_podaim))
            {
              uint8_t* const site = site_podaim.addr;

              const uint8_t* pod_length = DecodeRipTarget (site + 0x03, 1, 5);
              const uint8_t* pod_angle  = DecodeRipTarget (site + 0x4D, 1, 5);

              // The camera-plane aim (the 2D flag's jne lands at +5Ah): mov rcx,rsi | call screen angle,
              //   then again at +C0h (after the camera's basis is built)
              static constexpr uint8_t call_rsi [] = { 0x48, 0x8B, 0xCE, 0xE8 };

              const bool plane_ok =
                memcmp (site + 0x5A, call_rsi, sizeof (call_rsi)) == 0 &&
                memcmp (site + 0xC0, call_rsi, sizeof (call_rsi)) == 0 &&
                DecodeRipTarget (site + 0x5D, 1, 5) == DecodeRipTarget (site + 0xC3, 1, 5) &&
                site + 0x41 + static_cast <int8_t> (site [0x40]) == site + 0x5A; // jne 2D (at +3Fh)

              const uint8_t* pod_plane = plane_ok ? DecodeRipTarget (site + 0x5D, 1, 5) : nullptr;

              if (plane_ok && memcmp (pod_length, head, 7) == 0 && memcmp (pod_angle, head, 7) == 0 &&
                              memcmp (pod_plane,  head, 7) == 0)
              {
                auto* pod    = BuildPodAimStub    (e, site);
                auto* angle  = BuildPodAngleStub  (e, site);
                auto* screen = BuildPodScreenStub (e, pod_plane);

                // Point a call (E8 rel32) at a stub
                auto redirect = [] (uint8_t* call, const uint8_t* target)
                {
                  const intptr_t rel =
                    reinterpret_cast <intptr_t> (target) - reinterpret_cast <intptr_t> (call + 5);

                  SK_ReleaseAssert (rel >= INT32_MIN && rel <= INT32_MAX);

                  const auto rel32 = static_cast <int32_t> (rel);

                  WriteCode (call + 1, &rel32, 4);
                };

                redirect (site + 0x5D, screen);
                redirect (site + 0xC3, screen);

                WriteJump (site,        pod,   8);
                WriteJump (site + 0x4A, angle, 11);

                has_podaim = true;

                // The shots' direction: the player's update reads the same stick (its lengths
                //   through the ship's getter), rcx = the player's input
                if (FindSite (site_podshot))
                {
                  uint8_t* const shot = site_podshot.addr;

                  bool shot_ok =
                    DecodeRipTarget (shot + 0x07, 1, 5) == getter    &&
                    DecodeRipTarget (shot + 0x78, 1, 5) == getter    &&
                    DecodeRipTarget (shot + 0x1C, 1, 5) == pod_angle &&
                    DecodeRipTarget (shot + 0xB6, 1, 5) == pod_plane;

                  for (ptrdiff_t lea : { 0x00, 0x15, 0x71, 0xAF })
                  {
                    int32_t disp = 0;
                    memcpy (&disp, shot + lea + 3, 4);

                    shot_ok &= (disp == PlayerFromInput);
                  }

                  if (shot_ok)
                  {
                    redirect (shot + 0x07, BuildPodShotStub (e, &cave->pod_len,    getter));
                    redirect (shot + 0x78, BuildPodShotStub (e, &cave->pod_len,    getter));
                    redirect (shot + 0x1C, BuildPodShotStub (e, &cave->pod_angle,  pod_angle));
                    redirect (shot + 0xB6, BuildPodShotStub (e, &cave->pod_screen, pod_plane));
                  }

                  else
                    SK_LOGi0 (L"Pod mouse aim: unexpected shot code, shots left to the game");
                }
              }

              else
                SK_LOGi0 (L"Pod mouse aim: unexpected code, left off");
            }
          }
        }

        else
          SK_LOGi0 (L"Hacking mouse aim: unexpected code, left off");
      }

      // Before the loading screen stub replaces site_uitime's instruction
      if (site_uitime.addr != nullptr || FindSite (site_uitime))
        ui_frame_time = DecodeRipTarget (site_uitime.addr, 4, 8);

      if (found_repeat && site_frametime.addr != nullptr)
      {
        // Menus freeze the world time step: prefer the UI frame time
        auto* kb  = BuildRepeatStub (e, site_kbrepeat.addr,  false, ui_frame_time);
        auto* pad = BuildRepeatStub (e, site_padrepeat.addr, true,  ui_frame_time);

        WriteJump (site_kbrepeat.addr,  kb,  0x2C);
        WriteJump (site_padrepeat.addr, pad, 0x29);

        has_repeat = true;
      }

      // call qword ptr [rip+disp] -> call through the cave's GetClientRect pointer
      if (found_lockpos && site_lockpos.addr [0] == 0xFF && site_lockpos.addr [1] == 0x15)
      {
        cave->client_rect_fn =
          reinterpret_cast <void *> (
            GetProcAddress (GetModuleHandleW (L"user32.dll"), "GetClientRect")
          );

        const intptr_t disp =
          reinterpret_cast <uint8_t *> (&cave->client_rect_fn) - (site_lockpos.addr + 6);

        if (cave->client_rect_fn != nullptr && disp == static_cast <int32_t> (disp))
        {
          memcpy (&lockpos_orig_disp, site_lockpos.addr + 2, sizeof (int32_t));
          lockpos_fixed_disp = static_cast <int32_t> (disp);
          has_lockpos        = true;
        }
      }

      if ( found_keytbl && found_keyupd && found_msgfind &&
           mouse_icon != nullptr && (! icon_sites.empty ()) && icon_sites.size () <= 8 )
      {
        uint8_t* table     = DecodeRipTarget (site_keytbl.addr +  3, 3, 7);
        uint8_t* pressed   = DecodeRipTarget (site_keytbl.addr + 10, 3, 7);
        uint8_t* table_end = DecodeRipTarget (site_keytbl.addr + 17, 3, 7);

        key_table      = reinterpret_cast <uint32_t *> (table);
        key_table_size = static_cast <size_t> (table_end - table) / sizeof (uint32_t);
        keys_pressed   = reinterpret_cast <uint32_t *> (pressed);
        keys_held      = keys_pressed - 0x30 / sizeof (uint32_t);
        keys_repeat    = keys_pressed + 0x18 / sizeof (uint32_t);

        // The key numbers must be unused (or already ours), the key indices must fit the arrays
        bool usable = key_table_size <= 256;

        for (const auto& button : mouse_buttons)
        {
          usable &= button.number < key_table_size && button.index < 192 &&
                   ( key_table [button.number] == KeyIndex_None ||
                     key_table [button.number] == button.index );
        }

        if (! usable)
          SK_LOGi0 (L"The key table is not as expected; no mouse buttons in the game's key bindings");

        else
        {
          for (const auto& button : mouse_buttons)
          {
            added_message_s msg = { };
            snprintf (msg.name, sizeof (msg.name), "CORE_PC_KEY_%03u", button.number);
            msg.id   = MessageEventId (msg.name);
            msg.text = button.name;
            mouse_messages.push_back (msg);
          }

          const bool hooked =
            MH_OK == SK_CreateFuncHook ( L"NieR:Automata Input Update",
                                           site_keyupd.addr,
                                           InputUpdate_Detour,
                  static_cast_p2p <void> (&InputUpdate_Original) ) &&
            MH_OK == SK_CreateFuncHook ( L"NieR:Automata Message Lookup",
                                           site_msgfind.addr,
                                           MessageLookup_Detour,
                  static_cast_p2p <void> (&MessageLookup_Original) );

          if (hooked)
          {
            MH_QueueEnableHook (site_keyupd.addr);
            MH_QueueEnableHook (site_msgfind.addr);

            auto* stub = BuildIconStub (e, key_fmt, mouse_icon);

            for (auto* site : icon_sites)
              WriteCall (site, stub, 10);

            has_mouse = true;

            SK_LOGi0 (L"Key table @ %p (%zu keys), key arrays @ %p, %zu key icon sites",
                        key_table, key_table_size, keys_held, icon_sites.size ());
          }
        }
      }

      // The debug and pause menu keys are read in the input update hook (also made when mouse buttons are not)
      if ((found_debug || found_pause) && found_keyupd)
      {
        bool hooked = InputUpdate_Original != nullptr;

        if (! hooked)
        {
          hooked =
            MH_OK == SK_CreateFuncHook ( L"NieR:Automata Input Update",
                                           site_keyupd.addr,
                                           InputUpdate_Detour,
                  static_cast_p2p <void> (&InputUpdate_Original) );

          if (hooked)
            MH_QueueEnableHook (site_keyupd.addr);
        }

        if (hooked && found_debug)
        {
          auto* stub = BuildDebugMenuStub (e, site_debugmenu.addr);
          WriteJump (site_debugmenu.addr, stub, 12);
          has_debugmenu = true;
        }

        if (hooked && found_pause)
        {
          auto* stub = BuildPauseMenuStub (e, site_pausemenu.addr);
          WriteJump (site_pausemenu.addr, stub, 5);
          has_pausemenu = true;
        }
      }

      if (found_loading)
      {
        uint8_t* not_loading = DecodeRipTarget (site_loadflag.addr, 2, 6);

        auto* type = BuildLoadTypeStub (e, site_loadtype.addr, not_loading);
        auto* wait = BuildLoadWaitStub (e, site_loadwait.addr, not_loading);
        auto* ui   = BuildUITimeStub   (e, site_uitime.addr,   not_loading);

        WriteJump (site_loadtype.addr, type,  6);
        WriteJump (site_loadwait.addr, wait, 10);
        WriteJump (site_uitime.addr,   ui,    8);

        has_fastscreens = true;
      }

      SK_ReleaseAssert (e.p < mem + 4096);

      FlushInstructionCache (GetCurrentProcess (), mem, 4096);
    }
  }

  has_debugflags = InstallDebugFlags ();

  InstallRateFixes ();

  has_pod   = found_pod   && site_pod1.addr  [0] == 0x74 && site_pod2.addr [0] == 0x74;
  has_taunt = found_taunt && site_taunt.addr [0] == 0x77;

  has_threshold = FindSite (site_threshold) && site_threshold.addr [0] == 0x73;

  // A game bug: always fixed (the mouse can select the Arcade list's top row)
  if (FindSite (site_arcadehover) && site_arcadehover.addr [0] == 0x75)
    WriteByte (site_arcadehover.addr, 0xEB);
  has_mmb    = found_mmb    && site_mmb1.addr   [0] == 0x74 && site_mmb2.addr [0] == 0x74;
  has_mmbrun = found_mmbrun && site_mmbrun.addr [0] == 0x74;

  // Pod program selection
  {
    const bool found_wheel   = FindSite (site_wheel1) && FindSite (site_wheel2);
    const bool found_padstep = FindSite (site_padstep);
    const bool found_slide   = FindSite (site_podslide);
    const bool found_podhud  = FindSite (site_podhud);

    // cmp [rax+1C4h],edi (next) ... cmp [rax+1E0h],edi (previous)
    const bool padstep_ok =
      found_padstep && site_padstep.addr [-2]   == 0x39 && site_padstep.addr [-1]   == 0xB8 &&
                       site_padstep.addr [0x51] == 0x39 && site_padstep.addr [0x52] == 0xB8 &&
                       site_padstep.addr [0]    != site_padstep.addr [0x53];

    if ( found_wheel && padstep_ok && found_slide &&
         site_podslide.addr [-1] == 0x0F && site_podslide.addr [0] == 0x84 )
    {
      wheel_target [0] = DecodeRipTarget (site_wheel1.addr, 1, 5);
      wheel_target [1] = DecodeRipTarget (site_wheel2.addr, 1, 5);
      padstep_orig [0] = site_padstep.addr [0];
      padstep_orig [1] = site_padstep.addr [0x53];

      has_podorder = true;

      if (found_podhud)
      {
        has_podarrow =
          MH_OK == SK_CreateFuncHook ( L"NieR:Automata Pod Selector HUD",
                                         site_podhud.addr,
                                         PodHudUpdate_Detour,
                static_cast_p2p <void> (&PodHudUpdate_Original) );

        if (has_podarrow)
          MH_QueueEnableHook (site_podhud.addr);
      }
    }

    if (FindSite (site_podbits))
    {
      has_podkeys =
        MH_OK == SK_CreateFuncHook ( L"NieR:Automata Player Input Bits",
                                       site_podbits.addr,
                                       PlayerInputBits_Detour,
              static_cast_p2p <void> (&PlayerInputBits_Original) );

      if (has_podkeys)
        MH_QueueEnableHook (site_podbits.addr);

      // Optional: without it, the selector restarts its fade-in on each key press
      if (has_podkeys && FindSite (site_podhide))
      {
        if ( MH_OK == SK_CreateFuncHook ( L"NieR:Automata Pod Selector Hide Check",
                                            site_podhide.addr,
                                            PodSelectorHide_Detour,
                   static_cast_p2p <void> (&PodSelectorHide_Original) ) )
          MH_QueueEnableHook (site_podhide.addr);
      }
    }
  }

  // Always on: repairs render target sizes left short by a resolution change
  if (FindSite (site_rtsetup))
  {
    has_rtsize =
      MH_OK == SK_CreateFuncHook ( L"NieR:Automata Render Target Setup",
                                     site_rtsetup.addr,
                                     RenderTargetSetup_Detour,
            static_cast_p2p <void> (&RenderTargetSetup_Original) );

    if (has_rtsize)
      MH_QueueEnableHook (site_rtsetup.addr);
  }

  SK_LOGi0 ( L"Dodge: %d, Taunt Key: %d, "
             L"Hold-Taunt: %d, Pod Fire: %d, Middle Mouse Reset Camera: %d, Middle Mouse Auto-Run: %d, "
             L"Centered Menu Cursor: %d, Cursor Lock Position: %d, Mouse Camera: %d (SSE4.1: %d), Mouse 3/4/5 Bindable: %d, "
             L"Pod Selection Order: %d (HUD Arrow: %d), Pod Program Keys: %d, Render Target Size Repair: %d, "
             L"Faster Loading Screens: %d",
               has_dodge, has_input, has_taunt, has_pod, has_mmb, has_mmbrun,
               has_cursor, has_lockpos, has_camera, sse41, has_mouse, has_podorder, has_podarrow, has_podkeys, has_rtsize,
               has_fastscreens );

  ApplySettings ();

  ready.store (true);

  // FAR's own SK_ApplyQueuedHooks has run long before this
  SK_ApplyQueuedHooks ();
}

} // namespace


bool
SK_FAR_Input_MenuRepeatFixed (void)
{
  return ready && cave != nullptr && cave->menu_repeat != 0;
}

bool
SK_FAR_Input_FastLoadScreensAvailable (void)
{
  return ready && has_fastscreens;
}

void
SK_FAR_Input_SetFastLoadScreens (bool enable)
{
  fast_screens = enable;

  if (ready && cave != nullptr)
    cave->fast_screens = (fast_screens && has_fastscreens) ? 1 : 0;
}

bool
SK_FAR_Input_RateFixesAvailable (void)
{
  return ready && rate != nullptr && rate_groups > 0;
}

void
SK_FAR_Input_SetRateFixes (bool enable)
{
  rate_wanted = enable;

  if (rate != nullptr)
    rate->enabled = enable ? 1 : 0;
}

std::string
SK_FAR_Input_RateFixesSummary (void)
{
  std::string summary;

  for ( auto* group : { &rate_hacking,   &rate_hackpath, &rate_hackfire, &rate_hackburst, &rate_hackspin, &rate_plship, &rate_shippush, &rate_hackpush, &rate_hackhoming, &rate_hackease, &rate_pushapart, &rate_camramp, &rate_water,  &rate_flyers, &rate_bossgun, &rate_em4laser, &rate_fxcache, &rate_slowmo, &rate_camsnap, &rate_turnsnap, &rate_crossfade, &rate_shmup,
                        &rate_route,     &rate_laser,  &rate_beam,   &rate_sway,   &rate_stgturn, &rate_stgslide, &rate_angleease, &rate_fxlist,
                        &rate_stop,      &rate_chase,
                        &rate_routemove, &rate_facing, &rate_rumble, &rate_sleep, &rate_signals, &rate_triggers, &rate_inputbuf, &rate_rootblend, &rate_dodgeend, &rate_countdown, &rate_steplock, &rate_airhover, &rate_airmove, &rate_flymove, &rate_platpush, &rate_matclock, &rate_animals, &rate_objtimers, &rate_enemyramp, &rate_eases,
                        &rate_menulist, &rate_marquee, &rate_marqueepp } )
  {
    summary += group->installed ? "  + " : "  - (not found) ";
    summary += group->name;
    summary += "\n";
  }

  return summary;
}

void
SK_FAR_Input_DrawCursor (bool control_panel_open)
{
  DrawSoftCursor (control_panel_open);
}

bool
SK_FAR_Input_DebugMenuOpen (void)
{
  return ready && tool_mode_flag != nullptr && (*tool_mode_flag & 0x1000000) != 0;
}

bool
SK_FAR_Input_OpenDebugMenu (void)
{
  if (! has_debugmenu)
    return false;

  debug_menu_request = true;
  return true;
}

bool
SK_FAR_Input_RunOnGameThread (void (*call)(void))
{
  if (InputUpdate_Original == nullptr)
    return false;

  game_thread_call = call;
  return true;
}

bool
SK_FAR_Input_InjectKey (int index, int frames)
{
  if (keys_pressed == nullptr || InputUpdate_Original == nullptr || index < 0 || index >= 192 || frames <= 0)
    return false;

  inject_frames = 0;
  inject_key    = index;
  inject_frames = frames;

  return true;
}

bool
SK_FAR_Input_HoldKeys (const uint32_t* mask)
{
  if (keys_pressed == nullptr || InputUpdate_Original == nullptr)
    return false;

  for (int i = 0; i < 6; ++i)
    hold_mask [i] = mask != nullptr ? mask [i] : 0;

  return true;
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
//////////////////////////////////////////////////////////////////////////////
constexpr ptrdiff_t Player_Timer     = 0x610; // -> { timer*, name "Player" }
constexpr ptrdiff_t Timer_Scale      = 0x14;
constexpr ptrdiff_t Timer_Step       = 0x1C;

bool state_timing     = true;  // Set by nier.cpp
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
           frames  = 0;       // ... frames held back
} st_timing;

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
  float  step  = *reinterpret_cast <float *> (timer + Timer_Step);

  if (s.holding && (scale != s.scale || *scale != s.written))
  {
    // The game changed the scale (or the timer): it owns it again
    s.holding = false;
    s.scale   = nullptr;
    s.debt    = 0.0f;
  }

  const float base = s.holding ? s.base : *scale;

  // Time spent standing still this frame (in 60 FPS frames), against what it should have cost
  if (s.holding && base > 0.0f)
  {
    s.debt -= std::max (0.0f, global_step - step / base);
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

void
SK_FAR_Input_SetStateTiming (bool enable)
{
  state_timing = enable;
}

void
SK_FAR_Input_SetStateTimingSub (bool enable)
{
  state_timing_sub = enable;
}

std::string
SK_FAR_Input_StateTimingStatus (void)
{
  return std::format ( "player state timing {}{}: {} state changes above 60 FPS, {} frames held back{}",
                         state_timing ? "on" : "off", state_timing_sub ? " (with sub-states)" : "", st_timing.changes, st_timing.frames,
                           st_timing.holding ? " (holding now)" : "" );
}

void
SK_FAR_Input_StateTimingTick (void)
{
  const bool seen = player_input_seen.exchange (false);

  const auto& g = game_globals;

  const bool gameplay =
    g.ready && g.pause_phase != nullptr && *g.pause_phase == 1 &&
               g.timer       != nullptr && g.timer_get   != nullptr;

  uint8_t* player = seen ? static_cast <uint8_t *> (player_input.load ()) : nullptr;

  if ((! state_timing) || (! gameplay) || player == nullptr)
  {
    if (st_timing.holding)
      StateTimingRelease ();

    st_timing.player = nullptr;
    return;
  }

  player -= PlayerFromInput;

  __try
  {
    StateTimingStep (player, g.timer_get (g.timer));
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    st_timing.holding = false;
    st_timing.scale   = nullptr;
    st_timing.player  = nullptr;
  }
}

void*
SK_FAR_Input_Player (void)
{
  // The player input update stops in menus, loading and cutscenes; a stale pointer is not reported
  if (GetTickCount64 () - player_input_tick.load () > 500)
    return nullptr;

  void* input = player_input.load ();

  return input != nullptr ? static_cast <uint8_t *> (input) - PlayerFromInput : nullptr;
}

uint8_t*
SK_FAR_Input_FindPattern (const char* name, const char* pattern)
{
  patch_site_s site { name, pattern, 0 };

  return FindSite (site) ? site.addr : nullptr;
}

const SK_FAR_GameGlobals&
SK_FAR_Input_GameGlobals (void)
{
  return game_globals;
}

bool
SK_FAR_Input_SetSignalSink (SK_FAR_SignalSink_pfn sink)
{
  signal_sink.store (sink);

  return signals.ready;
}

size_t
SK_FAR_Input_ScriptTriggers (SK_FAR_ScriptTrigger* out, size_t max)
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
        s.kind    = *reinterpret_cast <uint32_t *> (t);
        s.done    = t [TriggerDone] != 0;
        s.fiber   = *reinterpret_cast <uint64_t *> (t + TriggerFiber);
        s.busy    = s.fiber != 0 || *reinterpret_cast <uint32_t *> (t + TriggerFiber + 8) != 0;

        // The slot (an mrb_value) keeps the handler's fiber after it returns, so a set
        //   slot does not mean running.  A fiber whose call stack is back at its base
        //     (mrb_context ci == cibase, at RFiber+18h -> +20h / +28h) has finished.
        s.depth = -1;

        if (s.fiber != 0)
        {
          auto* cxt    = *reinterpret_cast <uint8_t **> (s.fiber + 0x18);
          auto  ci     = cxt != nullptr ? *reinterpret_cast <uintptr_t *> (cxt + 0x20) : 0;
          auto  cibase = cxt != nullptr ? *reinterpret_cast <uintptr_t *> (cxt + 0x28) : 0;

          if (ci >= cibase && cibase != 0 && (ci - cibase) % 0x50 == 0 && (ci - cibase) < 0x50 * 4096)
          {
            s.depth = static_cast <int> ((ci - cibase) / 0x50);
            s.busy  = s.depth > 0;
          }
        }

        strncpy_s (s.name, TriggerName (t), _TRUNCATE);
      }
    }
  }
  __except (EXCEPTION_EXECUTE_HANDLER)
  {
  }

  return n;
}

bool
SK_FAR_Input_ControlPanel (void)
{
  if (! ready)
    return false;

  bool changed = false;

  auto Keybinding =
  [](SK_Keybind* binding, sk::ParameterStringW* param) -> bool
  {
    std::string label =
      SK_WideCharToUTF8 (binding->human_readable);

    if (label.empty ())
      label = "(none)";

    ImGui::PushID (binding->bind_name);

    if (SK_ImGui_KeybindSelect (binding, label.c_str ()))
      ImGui::OpenPopup (        binding->bind_name);

    std::wstring original_binding =
                            binding->human_readable;

    SK_ImGui_KeybindDialog (binding);

    ImGui::PopID ();

    if (original_binding != binding->human_readable)
    {
      param->store (binding->human_readable);
      return true;
    }

    return false;
  };

  auto Unavailable = [](bool available)
  {
    if (! available)
    {
      ImGui::SameLine     ();
      ImGui::TextDisabled ("(not supported by this game version)");
    }
  };

  // Key bindings, mouse buttons and sensitivity
  if (ImGui::CollapsingHeader ("Keyboard & Mouse", ImGuiTreeNodeFlags_DefaultOpen))
  {
    ImGui::TreePush ("");

    // Keys
    ImGui::BeginGroup ();
    ImGui::TextUnformatted ("Dodge");
#if 0 // Self-Destruct is the game's "B-Mode" key
    ImGui::TextUnformatted ("Self-Destruct");
#endif
    ImGui::TextUnformatted ("Taunt (A2)");
    ImGui::TextUnformatted ("Next Pod Program");
    ImGui::TextUnformatted ("Previous Pod Program");
    ImGui::TextUnformatted ("Open Debug Menu");
    ImGui::TextUnformatted ("Force Pause Menu");
    ImGui::EndGroup   ();
    ImGui::SameLine   (0.0f, 30.0f);
    ImGui::BeginGroup ();
    ImGui::BeginDisabled (! has_dodge);
    changed |= Keybinding (&settings.dodge_key,   settings.ini.dodge_key);
    ImGui::EndDisabled   ();
#if 0 // Self-Destruct is the game's "B-Mode" key
    ImGui::BeginDisabled (! has_suicide);
    changed |= Keybinding (&settings.suicide_key, settings.ini.suicide_key);
    ImGui::EndDisabled   ();
#endif
    ImGui::BeginDisabled (! has_input);
    changed |= Keybinding (&settings.taunt_key,   settings.ini.taunt_key);
    ImGui::EndDisabled   ();
    ImGui::BeginDisabled (! has_podkeys);
    changed |= Keybinding (&settings.pod_next_key, settings.ini.pod_next_key);
    changed |= Keybinding (&settings.pod_prev_key, settings.ini.pod_prev_key);
    ImGui::EndDisabled   ();
    ImGui::BeginDisabled (! has_debugmenu);
    changed |= Keybinding (&settings.debug_menu_key, settings.ini.debug_menu_key);
    ImGui::EndDisabled   ();
    ImGui::BeginDisabled (! has_pausemenu);
    changed |= Keybinding (&settings.pause_menu_key, settings.ini.pause_menu_key);
    ImGui::EndDisabled   ();
    ImGui::EndGroup   ();

    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ( "Click a key to rebind it.\n\n"
                          "Next / Previous Pod Program step through Pod programs without the Shortcuts wheel, like "
                          "the game's Alt + Right / Left (whose Alt cannot be rebound).\n\n"
                          "Open Debug Menu opens the game's built-in debug menu (normally Right Trigger + Back on "
                          "a gamepad); it is used with the keyboard as usual once open.\n\n"
                          "Force Pause Menu: press it, then pause within 5 seconds, to get the full Pause Menu "
                          "(map, items, save / load) where the game would only show the Pause Screen, such as "
                          "mid-jump or in a conversation that does not end. Saving during an event may not "
                          "restore it properly; loading a save is the safe use.%s",
                          has_debugflags ? "\n\nIts FLAG TOOLS also list 15 debug flags the game still uses but "
                                           "does not show: debug cameras, invincibility, unlimited slow motion "
                                           "and gauge, hacking auto fire, hiding the UI, and stopping models, "
                                           "effects, the camera or hit checks."
                                         : "" );

    ImGui::Separator ();

    ImGui::BeginDisabled (! has_mouse);
    if (ImGui::Checkbox ("Mouse 3/4/5 in the Game's Key Bindings", &settings.mouse_bindable))
    {
      changed = true;
      settings.ini.mouse_bindable->store (settings.mouse_bindable);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ( "The game's own Keyboard settings accept the middle mouse button and mouse buttons 4 and 5.\n\n"
                          "Actions bound to them have no key while this is off (bind them again)." );
    Unavailable (has_mouse);

    // Mouse camera
    ImGui::BeginDisabled (! has_camera);
    if (ImGui::Checkbox ("Raw-Input Mouse Camera", &settings.camera_fix))
    {
      changed = true;
      settings.ini.camera_fix->store (settings.camera_fix);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ( "Removes the mouse camera's speed cap (negative acceleration), its deadzone, "
                          "and the camera diving in on fast flicks.\n\n"
                          "Requires a CPU with SSE4.1." );
    Unavailable (has_camera);

    if (settings.camera_fix && has_camera)
    {
      ImGui::TreePush ("");

      if (ImGui::SliderFloat ("Mouse Sensitivity", &settings.mouse_sensitivity, 0.1f, 10.0f, "%.2f"))
      {
        changed = true;
        settings.ini.mouse_sensitivity->store (settings.mouse_sensitivity);
      }

      if (ImGui::IsItemHovered () && site_sens.addr != nullptr)
        ImGui::SetTooltip ( "The mouse ignores the game's Horizontal and Vertical camera sensitivity, "
                            "which now only affect the gamepad.\n\n"
                            "Same scale as Source engine games (CS, Apex, ...): 1.00 turns 0.022 degrees\n"
                            "per mouse count, the same both ways. Ctrl+Click to type in a value." );

      ImGui::TreePop ();
    }

    // Hacking mouse aim
    ImGui::BeginDisabled (! has_hackaim);
#if 0 // Steering
    int hack_mode = settings.hack_aim ? 3 : (! settings.hack_stick) ? 0 : settings.hack_knob ? 2 : 1;
    if (ImGui::Combo ("Hacking: Mouse Aim", &hack_mode, "Game (flick direction)\0" "Steering (hidden cursor)\0" "Knob (hidden cursor)\0" "Mouse Cursor\0\0"))
    {
      changed = true;
      settings.hack_aim   = (hack_mode == 3);
      settings.hack_stick = (hack_mode == 1 || hack_mode == 2);
      settings.hack_knob  = (hack_mode == 2);
      settings.ini.hack_aim->store   (settings.hack_aim);
      settings.ini.hack_stick->store (settings.hack_stick);
      settings.ini.hack_knob->store  (settings.hack_knob);
    }
#elif 0 // Game: the original mouse aim as an option
    int hack_mode = settings.hack_aim ? 2 : settings.hack_stick ? 1 : 0;
    if (ImGui::Combo ("Hacking: Mouse Aim", &hack_mode, "Game (flick direction)\0" "Knob (hidden cursor)\0" "Mouse Cursor\0\0"))
    {
      changed = true;
      settings.hack_aim   = (hack_mode == 2);
      settings.hack_stick = (hack_mode == 1);
      settings.ini.hack_aim->store   (settings.hack_aim);
      settings.ini.hack_stick->store (settings.hack_stick);
    }
#else
    int hack_mode = settings.hack_aim ? 1 : 0;
    if (ImGui::Combo ("Ship Mouse Aim", &hack_mode, "Knob (hidden cursor)\0" "Mouse Cursor\0\0"))
    {
      changed = true;
      settings.hack_aim   = (hack_mode == 1);
      settings.hack_stick = (hack_mode == 0);
      settings.ini.hack_aim->store   (settings.hack_aim);
      settings.ini.hack_stick->store (settings.hack_stick);
    }
#endif
    ImGui::EndDisabled ();
#if 0 // Steering
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ( "Game: the ship aims in the direction the mouse moved during the last frame, "
                          "so small movements swing it around and it stops aiming when the mouse rests.\n\n"
                          "Steering: the aim turns toward the direction the mouse moves, by how far it moves.\n\n"
                          "Knob: only moving the mouse around the ship turns the aim (clockwise / counter-clockwise).\n\n"
                          "Both turning modes hide the cursor and keep the aim while the mouse rests.\n\n"
                          "Mouse Cursor: the ship turns toward the mouse cursor.\n\n"
                          "The mouse aims once it moves, until the gamepad's stick is used." );
#elif 0 // Game: the original mouse aim as an option
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ( "Game: the ship aims in the direction the mouse moved during the last frame, "
                          "so small movements swing it around and it stops aiming when the mouse rests.\n\n"
                          "Knob: only moving the mouse around the ship turns the aim (clockwise / counter-clockwise); "
                          "the cursor is hidden and the aim stays while the mouse rests.\n\n"
                          "Mouse Cursor: the ship turns toward the mouse cursor.\n\n"
                          "The mouse aims once it moves, until the gamepad's stick is used." );
#else
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ( "Hacking and the flight unit's 360 degree sections.\n\n"
                          "Knob: only moving the mouse around the ship turns the aim (clockwise / counter-clockwise); "
                          "the cursor is hidden and the aim stays while the mouse rests.\n\n"
                          "Mouse Cursor: the ship turns toward the mouse cursor.\n\n"
                          "The mouse aims once it moves, until the gamepad's stick is used." );
#endif
    Unavailable (has_hackaim);

    if ((! settings.hack_aim) && has_hackaim)
    {
      ImGui::TreePush ("");

      if (ImGui::SliderFloat ("Aim Turn Distance", &settings.hack_stick_radius, 20.0f, 1000.0f, "%.0f counts / radian"))
      {
        changed = true;
        settings.ini.hack_stick_radius->store (settings.hack_stick_radius);
      }

      if (ImGui::IsItemHovered ())
        ImGui::SetTooltip ( "How far the mouse moves (in counts) to turn the aim by one radian (57 degrees).\n\n"
                            "Smaller turns faster; larger turns slower and finer." );

      ImGui::TreePop ();
    }

    // Pod mouse aim in the 2D views
    ImGui::BeginDisabled (! has_podaim);
    if (ImGui::Checkbox ("Pod Aims at the Mouse Cursor in 2D Views", &settings.pod_aim))
    {
      changed = true;
      settings.ini.pod_aim->store (settings.pod_aim);
    }
    ImGui::EndDisabled ();

    if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip ( "Side-scrolling and top-down sections: the cursor stays visible and the Pod "
                          "turns toward it, keeping its aim while the mouse rests.\n\n"
                          "The game's own mouse aim follows only each frame's movement, so the Pod "
                          "snapped back to 2B's facing as soon as the mouse stopped.\n\n"
                          "The mouse aims once it moves, until the gamepad's stick is used." );
    Unavailable (has_podaim);

    // Needs the per-frame input update hook (installed with the mouse button support) and the
    //   game's cursor visibility
    const bool has_softcursor = soft_cursor::Available ();

    ImGui::BeginDisabled (! has_softcursor);
    if (ImGui::Checkbox ("Draw the Game's Dart as the Mouse Cursor", &settings.soft_cursor))
    {
      changed = true;
      settings.ini.soft_cursor->store (settings.soft_cursor);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip ( "A software cursor: the dart from the game's own interface art, drawn on top of "
                          "the game wherever the game shows the mouse cursor (menus, map, hacking, the Pod's "
                          "aim...), in place of the Windows arrow.\n\n"
                          "The art is read from the game's files (data\\data009.cpk); a plain dart is drawn "
                          "if it cannot be.  The Windows cursor returns while Special K's control panel is open." );
    Unavailable (has_softcursor);

    if (settings.soft_cursor && has_softcursor)
    {
      ImGui::TreePush ("");

      if (ImGui::SliderFloat ("Cursor Size", &settings.soft_cursor_size, 0.5f, 2.5f, "%.2fx"))
      {
        changed = true;
        settings.ini.soft_cursor_size->store (settings.soft_cursor_size);
      }

      if (ImGui::Checkbox ("Match the Game's HDR Brightness", &settings.soft_cursor_match))
      {
        changed = true;
        settings.ini.soft_cursor_match->store (settings.soft_cursor_match);
      }

      if (ImGui::IsItemHovered ())
        ImGui::SetTooltip ( "While the game itself outputs HDR, the dart's white is the game's white "
                            "(200 nits, as its menus).  Otherwise the brightness below is used." );

      const float game_white = SK_FAR_HDRGameWhiteNits ();

      if (settings.soft_cursor_match && game_white > 0.0f)
      {
        ImGui::SameLine     ();
        ImGui::TextDisabled ("(%.0f nits)", game_white);
      }

      ImGui::BeginDisabled (settings.soft_cursor_match && game_white > 0.0f);
      if (ImGui::SliderFloat ("Cursor Brightness (HDR)", &settings.soft_cursor_nits, 80.0f, 1500.0f, "%.0f nits"))
      {
        changed = true;
        settings.ini.soft_cursor_nits->store (settings.soft_cursor_nits);
      }
      ImGui::EndDisabled ();

      if (ImGui::IsItemHovered ())
        ImGui::SetTooltip ( "The dart's white while the game shows HDR (no effect in SDR).  The Windows "
                            "cursor is drawn at the SDR content brightness set in Windows' HDR settings." );

      if (ReadAcquire (&soft_cursor::load_state) == 3 || soft_cursor::tex_failed)
        ImGui::TextColored (ImVec4 (1.0f, 0.8f, 0.4f, 1.0f), "The game's dart could not be loaded: drawing a plain one (see SpecialK.log)");

      ImGui::TreePop ();
    }

    ImGui::BeginDisabled ((! has_mouse) || (settings.soft_cursor && has_softcursor));
    if (ImGui::Checkbox ("Use a Custom Mouse Cursor", &settings.custom_cursor))
    {
      changed = true;
      settings.ini.custom_cursor->store (settings.custom_cursor);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip ( "Replaces the game's Windows arrow with a cursor file (.cur or .ani) while the game "
                          "shows the cursor.  Only this game's window is affected.\n\n"
                          "Not used while the game's dart is drawn as the cursor." );
    Unavailable (has_mouse);

    if (settings.custom_cursor && has_mouse && (! (settings.soft_cursor && has_softcursor)))
    {
      ImGui::TreePush ("");

      static char file [MAX_PATH * 3] = { };
      static bool init                = false;

      if (! init)
      {
        strncpy_s (file, SK_WideCharToUTF8 (settings.cursor_file).c_str (), _TRUNCATE);
        init = true;
      }

      if (ImGui::InputText ("Cursor File", file, sizeof (file), ImGuiInputTextFlags_EnterReturnsTrue))
      {
        changed = true;
        settings.cursor_file = SK_UTF8ToWideChar (file);
        settings.ini.cursor_file->store (settings.cursor_file);
      }

      if (ImGui::IsItemHovered ())
        ImGui::SetTooltip ( "Path to a .cur or .ani file, absolute or relative to this game's Special K profile "
                            "folder.  Press Enter to load it." );

      if ((! settings.cursor_file.empty ()) && settings.cursor_file == custom_cursor_state.failed_file)
      {
        ImGui::SameLine     ();
        ImGui::TextColored  (ImVec4 (1.0f, 0.4f, 0.4f, 1.0f), "(could not be loaded)");
      }

      ImGui::TreePop ();
    }

    ImGui::TreePop ();
  }

  // Changes to how the game itself behaves
  if (ImGui::CollapsingHeader ("Fixes"))
  {
    ImGui::TreePush ("");

    ImGui::BeginDisabled (! has_dodge);
    if (ImGui::Checkbox ("Disable Double-Tap Dodge", &settings.no_double_tap_dodge))
    {
      changed = true;
      settings.ini.no_double_tap_dodge->store (settings.no_double_tap_dodge);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ("Double-tapping a movement key no longer dodges; use the Dodge key instead.");
    Unavailable (has_dodge);

    ImGui::BeginDisabled (! has_taunt);
    if (ImGui::Checkbox ("Disable Hold-Light-Attack Taunt", &settings.no_hold_taunt))
    {
      changed = true;
      settings.ini.no_hold_taunt->store (settings.no_hold_taunt);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ("A2 no longer taunts when Light Attack is held; use the Taunt key instead.");
    Unavailable (has_taunt);

    ImGui::BeginDisabled (! has_pod);
    if (ImGui::Checkbox ("Disable Left + Right Mouse Pod Fire", &settings.no_mouse_pod_fire))
    {
      changed = true;
      settings.ini.no_mouse_pod_fire->store (settings.no_mouse_pod_fire);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ("Pressing Light and Heavy Attack (mouse) together no longer fires the Pod.");
    Unavailable (has_pod);

    ImGui::BeginDisabled (! has_mmb);
    if (ImGui::Checkbox ("Disable Middle Mouse Reset Camera", &settings.no_mmb_camera_reset))
    {
      changed = true;
      settings.ini.no_mmb_camera_reset->store (settings.no_mmb_camera_reset);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ( "The middle mouse button no longer resets the camera; the key bound to Reset Camera "
                          "in the game's settings (End by default) still does.\n\n"
                          "Frees Mouse 3 for other actions in the game's key bindings." );
    Unavailable (has_mmb);

    ImGui::BeginDisabled (! has_mmbrun);
    if (ImGui::Checkbox ("Disable Middle Mouse Auto-Run", &settings.no_mmb_autorun))
    {
      changed = true;
      settings.ini.no_mmb_autorun->store (settings.no_mmb_autorun);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ( "The middle mouse button no longer toggles auto-run while moving; the key bound to "
                          "Auto-Run in the game's settings (R by default) still does." );
    Unavailable (has_mmbrun);

    ImGui::BeginDisabled (! has_cursor);
    if (ImGui::Checkbox ("Center the Mouse Cursor in Menus", &settings.center_cursor))
    {
      changed = true;
      settings.ini.center_cursor->store (settings.center_cursor);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ( "When a menu (such as the Shortcuts wheel) shows the mouse cursor, it appears "
                          "in the middle of the game window instead of the top-left corner." );
    Unavailable (has_cursor);

    ImGui::BeginDisabled (! has_lockpos);
    if (ImGui::Checkbox ("Fix the Cursor Flashing in a Corner", &settings.fix_lock_cursor))
    {
      changed = true;
      settings.ini.fix_lock_cursor->store (settings.fix_lock_cursor);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ( "When a menu closes and the mouse locks, the game moves the cursor outside the "
                          "window (shown for a moment in its bottom-right corner) instead of to its middle." );
    Unavailable (has_lockpos);

    ImGui::BeginDisabled (! has_podorder);
    if (ImGui::Checkbox ("Consistent Pod Program Selection", &settings.pod_order))
    {
      changed = true;
      settings.ini.pod_order->store (settings.pod_order);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ( "Right selects the next Pod program (A -> B -> C) in both the Shortcuts wheel and the "
                          "small selector in the bottom-left corner, with the keyboard and the D-Pad alike.\n\n"
                          "The selector's new program slides in from the side that was pressed, and its arrows "
                          "no longer light up (the game only lit the wrong one)." );
    Unavailable (has_podorder);

    ImGui::BeginDisabled (! has_repeat);
    if (ImGui::Checkbox ("Menu Key Repeat Independent of Frame Rate", &settings.menu_repeat))
    {
      changed = true;
      settings.ini.menu_repeat->store (settings.menu_repeat);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      ImGui::SetTooltip ( "Holding a key or button in menus repeats it at the same speed at any frame rate, "
                          "so menus no longer need the 60 FPS limit." );
    Unavailable (has_repeat);

    ImGui::TreePop ();
  }

  if (changed)
    ApplySettings ();

  return changed;
}
