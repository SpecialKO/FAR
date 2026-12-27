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
//  * Direct mouse camera (no clamp, no deadzone, no smoothing
//      artifacts on fast flicks) with a sensitivity slider
//  * Mouse 3, 4 and 5 can be bound in the game's own key bindings menu
//
// All code patches are installed once at start-up. Every patch branches into
//   a stub that checks a flag, so toggling a setting only changes data, and
//     with every setting off the stubs behave exactly like the original code.
//

#include <SpecialK/stdafx.h>

#include "game.h"

extern SK_LazyGlobal <sk::ParameterFactory> far_factory;
extern iSK_INI*                             far_prefs;

#define NIER_INPUT_SECTION L"FAR.Input"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"NieR Input"
#endif

#include "patching.h"

// (__target_fps: Special K's frame rate limit, through the plug-in API)

namespace
{

//////////////////////////////////////////////////////////////////////////////
// Shared data, read by the stubs (lives in the near-allocated cave)
//////////////////////////////////////////////////////////////////////////////
struct alignas (16) cave_data_s
{
  void*    turn_fn;                // TurnWithMouse, called through by the camera's smoothing step
  float    turn_yaw;               // How far the stick or the mouse turned the camera in this frame, round ...
  float    turn_pitch;             // ... and up or down (radians; set by the turn, consumed by TurnWithMouse)
  uint32_t sign_mask   [4];        // 0x80000000 x4
  float    mouse_scale;            // 100 * sensitivity
  float    deadzone;               // 200 (the game's camera stick deadzone)
  void*    client_rect_fn;         // GetClientRect, called through by the cursor lock fix

  volatile uint8_t dodge_held;     // Dodge key held
  volatile uint8_t no_double_tap;  // Disable double-tap dodge
  volatile uint8_t sd_held;        // Self-Destruct key held            (unused: see site_suicide)
  volatile uint8_t sd_prev;        // Self-Destruct key held last frame (unused: see site_suicide)
  volatile uint8_t camera_fix;     // Direct Mouse Camera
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
  volatile uint8_t aim_live;       // A ship or the Pod aims with the mouse (set by their aim, taken by UpdateCursorLock)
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
// The pause button picks the full Pause Menu (map, items, save / load) or the Pause Screen with no
//   options. Every reason for the Pause Screen (a script's PauseMask, as in conversations; the player
//   jumping, falling or attacking; global event flags) ends at one `mov ecx,4` (4 = Pause Screen,
//   0 = Pause Menu): call [rax+350h] | test eax,eax | je | xor ecx,ecx | jmp | mov ecx,4 | sub ecx,3
// Hacking has a screen of its own ("System interference"), picked before that by `mov ecx,3`, which
//   jumps to the same sub ecx,3: test [flags],4000h | jne | test al,2 | je | mov ecx,3 | jmp
patch_site_s site_pausemenu { "Pause menu decision",     "FF 90 50 03 00 00 85 C0 74 04 33 C9 EB 05 B9 04 00 00 00 83 E9 03 74 ?? C7 05 ?? ?? ?? ?? 00 00 00 00 83 F9 01 74 ?? C7 05 ?? ?? ?? ?? 02 00 00 00", 14 };
patch_site_s site_pausehack { "Pause menu in hacking",   "00 40 00 00 75 04 A8 02 74 07 B9 03 00 00 00 EB ?? E8", 10 };
// The debug menu's FLAG TOOLS screen reads a table of { name, description, group, bit, slot }:
//   lookup by slot:  lea rax,[table+18h] | lea r9,[table+418h] | lea r15,[image] | cmp [rax],esi
//   on open / reset: two loops over the table, 16 entries per pass (cmp edi / r10d,20h | jb)
patch_site_s site_flagfind  { "Debug flag lookup",       "48 8D 05 ?? ?? ?? ?? 4C 8D 0D ?? ?? ?? ?? 4C 8D 3D ?? ?? ?? ?? 39 30 74 0D FF C1 48 83 C0 20 49 3B C1 7C", 0 };
patch_site_s site_flagsync  { "Debug flag display",      "48 8D 05 ?? ?? ?? ?? 4C 8D 1D ?? ?? ?? ?? 0F 1F 80 00 00 00 00 8B 48 E0 48 63 50 DC", 0 };
patch_site_s site_flagclear { "Debug flag reset",        "4C 8D 0D ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 44 8B D3", 0 };
// The camera turn's new angles: movss [rbx+3F0h],xmm0 (up and down), and at +23h movss [rbx+3F4h],xmm0
patch_site_s site_turned  { "Camera turn angles",        "F3 0F 11 83 F0 03 00 00 F3 0F 10 83 F4 03 00 00 44 39 A3 D8 05 00 00 74 06 F3 0F 58 C1 EB 04 F3 0F 5C C1 F3 0F 11 83 F4 03 00 00 E8", 0 };
patch_site_s site_camera  { "Camera smoothing",          "F3 44 0F 10 87 10 02 00 00 48 8D 0D", 0 };
patch_site_s site_pod1    { "Pod fire (held)",           "39 BB 24 07 00 00 74 13 48 8B 83 C0 01 00 00 0F 2F 70 2C", 6 };
patch_site_s site_pod2    { "Pod fire (pressed)",        "39 BB 24 07 00 00 74 11 48 8B 83 C0 01 00 00 39 78 20",    6 };
patch_site_s site_taunt   { "Hold-to-Taunt",             "0F 2F 87 B4 2A 01 00 73 30 8B 87 B8 05 00 00 2D 00 01 01 00 83 F8 01 77 20", 23 };
// Puts the selected weapon in the player's hand (not patched, only called for the Taunt key):
//   (player, whether to, whether the attack's second weapon goes along, only while attacking)
patch_site_s site_drawweapon { "Weapon to the hand",     "48 89 5C 24 18 57 48 83 EC 20 48 63 81 CC 07 01 00 41 8B F8 48 8B D9 83 F8 04 0F 84", 0 };
// The same for a change of weapons: lets go of the selected weapon in an attack, and has the player carry
//   the chosen weapon set instead of the one before it, both (player)
patch_site_s site_dropweapon { "Weapon out of the hand", "40 53 48 83 EC 20 48 63 81 CC 07 01 00 48 8B D9 83 F8 04 0F 84", 0 };
patch_site_s site_showset    { "Weapon set to carry",    "40 53 48 83 EC 20 48 63 81 DC 07 01 00 48 8B D9 39 81 D8 07 01 00 75 08 33 C0", 0 };
// The object a handle stands for, nullptr if it is gone (const uint32_t* handle)
patch_site_s site_object     { "Object of a handle",     "8B 11 85 D2 74 35 8B C2 C1 F8 08 0F B7 C8 3B 0D ?? ?? ?? ?? 73 25 48 C1 E1 04 48 03 0D", 0 };
// Reset Camera's input getters check the middle mouse button before the action's
//   keyboard binding and the gamepad:  if (mouse active) { if (middle) return 1; }
patch_site_s site_mmb1    { "Middle mouse (pressed)",    "48 83 EC 28 83 B9 24 07 00 00 00 74 0D 48 8B 81 C0 01 00 00 83 78 3C 00 75 37", 11 };
patch_site_s site_mmb2    { "Middle mouse (held)",       "48 83 EC 28 83 B9 24 07 00 00 00 0F 57 C0 74 0D 48 8B 81 C0 01 00 00 0F 2F 40 48 72 37", 14 };
// The player input update toggles auto-run while the middle mouse button is held:
//   if (mouse.middle_held) autorun = ! autorun;   (starts only while moving)
patch_site_s site_mmbrun  { "Middle mouse (auto-run)",   "48 8B 83 C0 01 00 00 44 0F 28 44 24 20 39 68 40 74 11 39 AB 78 06 00 00", 16 };
// Every frame each character within reach offers the player an action (the prompt, and what the
//   interact button does): the player's partner type 3Eh, everyone else 3Ch (talk).  3Eh is held,
//     and only sends the partner ON_TALK: a line or two, then their combat style, which the game's
//       settings have too (the global script's buddy_9S_ON_TALK, buddy_2B_ON_TALK).  Its jmp's length
//         is patched: 3Ch ends where the action is put on the list, 5Ch past that, where the game
//           goes when it has nothing to offer
patch_site_s site_partner { "Partner's talk action",     "BA 3E 00 00 00 EB 3C 45 33 C9 F3 41 0F 58 F0 48 8B D6 48 8B CB 45 8D 41 01 F3 0F 11 74 24 20 E8 ?? ?? ?? ?? 85 C0 74 3B 48 8B 07 48 8B CF 48 8B 9F 10 06 00 00 FF 90 ?? ?? 00 00 4C 8B C3 BA 3C 00 00 00 48 8D 8F 90 00 00 00 89 44 24 28 48 89 4C 24 20 4C 8D 4F 50 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B AC", 6 };
// When the mouse locks (gameplay), the cursor's position is saved as fractions of the window
//   size, and restored when a menu unlocks it.  The saved fractions are 0, so the cursor
//   appears in the top-left corner; these two movss store them.
patch_site_s site_cursor  { "Menu cursor position",      "F3 0F 5D 05 ?? ?? ?? ?? 89 45 B7 F3 0F 11 05 ?? ?? ?? ?? 0F 57 C0 F3 0F 2A 45 BB F3 0F 5E C3 F3 41 0F 59 D8 F3 0F 5F C2 F3 0F 2C C3 F3 0F 5D 05 ?? ?? ?? ?? F3 0F 11 05 ?? ?? ?? ??", 0 };
// The game's own lock (where it hides the cursor) keeps the cursor in the window too: once, when it
//   locks, and it remembers that it did: lea rcx,[client area] | call ClipCursor | mov [clipped],1
patch_site_s site_clip    { "Cursor clip",               "48 8D 4D EF FF 15 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? 01 00 00 00 EB 16", 10 };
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
  bool  no_partner_talk     = false; // No prompt on the partner (2B, 9S)
  bool  center_cursor       = true;
  bool  fix_lock_cursor     = true;
  bool  soft_cursor         = true;  // Draw the game's own dart as the cursor (Special K's overlay)
  float soft_cursor_size    = 1.0f;
  bool  custom_cursor      = false;
  std::wstring
        cursor_file;        // .cur or .ani; relative to the game's Special K profile
  bool  camera_fix          = true;
  bool  mouse_bindable      = true;
  bool  pod_order           = true;
  float mouse_sensitivity   = 2.5f; // 0.022 degrees per count each (CS:GO's default)
  bool  menu_repeat         = true;  // Lets menus run above 60 FPS (Cap Menus to 60 FPS, game.cpp)
  bool  hack_aim            = false;  // Hacking: aim at the mouse cursor
  bool  hack_stick          = true;   // Hacking: the mouse turns the aim (when not aiming at the cursor)
  bool  hack_knob           = false;  // Hacking: ... as a knob (only movement around the ship), else by steering
  float hack_stick_radius   = 150.0f; // Mouse counts per radian of turn
  bool  pod_aim             = true;   // Pod in 2D views: aim at the mouse cursor
  bool  lock_cursor         = true;   // Keep the cursor in the window while a ship or the Pod aims with it
  bool  smooth_turns        = true;   // Keyboard: no stop or hard turn when the direction changes

  SK_Keybind dodge_key   { "NieR_DodgeKey",        L"Left Ctrl"  };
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
    sk::ParameterBool*    no_partner_talk     = nullptr;
    sk::ParameterBool*    center_cursor       = nullptr;
    sk::ParameterBool*    fix_lock_cursor     = nullptr;
    sk::ParameterBool*    soft_cursor         = nullptr;
    sk::ParameterFloat*   soft_cursor_size    = nullptr;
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
    sk::ParameterBool*    lock_cursor         = nullptr;
    sk::ParameterBool*    smooth_turns        = nullptr;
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
  int32_t   pad_len   = 0;       // The aim getter's second stick's length in the input (+708)
  int32_t   pad_len2  = 0;       // ... and its third's (+118): the gamepad's aim stick in the side views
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
  bool      pad_held  = false;   // The gamepad took the aim: the mouse needs the cursor to move to take it back
  POINT     pad_spot  = { };     // ... from here (screen; Special K reports the last in-window spot while
                                 //   the game is in the background, and the mouse reports stray deltas)
} pod_aim;
bool         fast_screens = true; // Set by game.cpp (FAR.FrameRate/FastLoadScreens)
bool         initialized = false;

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
     has_partner = false, // The partner's talk action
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
std::atomic <void *>   player_object     = nullptr; // Whose input it is
std::atomic <uint64_t> player_input_tick = 0;
std::atomic <bool>     player_input_seen = false; // The player input update ran since the last frame tick

// What the action button would do, as the player's input update and SK_FAR_Input_ActionPrompts saw it last
struct prompt_seen_s
{
  SK_FAR_ActionPrompt prompt;
  uint64_t            at = 0;
};

prompt_seen_s          prompts_seen [32] = { };
SRWLOCK                prompts_lock      = SRWLOCK_INIT;
std::atomic <bool>     prompts_wanted    = false; // Someone asked (the test robot): a player never does

void                   SeePrompts (void);

// FAR.Debug debugmenu: open the game's Debug Menu at the next input update
std::atomic <bool> debug_menu_request = false;

// FAR.Debug: one function to run on the game's thread, at the next input update
std::atomic <void (*)(void)> game_thread_call = nullptr;


// The game's key arrays: bit 'index', most significant bit first
void
SetKeyBit (uint32_t* keys, uint32_t index, bool set)
{
  const uint32_t mask = 0x80000000U >> (index & 31);

  if (set) keys [index >> 5] |=  mask;
  else     keys [index >> 5] &= ~mask;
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
  if (SK_FAR_DebugTools_ReplayActive ())
    return SK_FAR_DebugTools_ReplayKeyHeld (vKey);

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
  return SK_FAR_DebugTools_ReplayActive () ||
    (SK_IsGameWindowActive () && (! SK_ImGui_WantKeyboardCapture ()));
}

//////////////////////////////////////////////////////////////////////////////
// FAR's key binding prompt
//////////////////////////////////////////////////////////////////////////////

// Special K's prompt takes Shift, Ctrl and Alt only as modifiers of another key, and no mouse
//   buttons.  FAR reads its keys with IsKeyHeld (the key's state), so any key works: Left
//     Shift on its own, or Mouse 3-5.  Mouse 1 and 2 stay with the control panel.

namespace far_keybind
{
  const wchar_t*
  MouseName (USHORT vKey)
  {
    switch (vKey)
    {
      case VK_MBUTTON:  return L"Mouse 3";
      case VK_XBUTTON1: return L"Mouse 4";
      case VK_XBUTTON2: return L"Mouse 5";
      default:          return nullptr;
    }
  }

  bool
  IsModifier (int vKey)
  {
    switch (vKey)
    {
      case VK_LSHIFT:   case VK_RSHIFT:
      case VK_LCONTROL: case VK_RCONTROL:
      case VK_LMENU:    case VK_RMENU:
        return true;
      default:
        return false;
    }
  }

  // A modifier bound as the key is not also its own modifier (Left Shift, not Shift+Left Shift)
  void
  DropOwnModifier (SK_Keybind& kb)
  {
    if (kb.vKey == VK_LSHIFT   || kb.vKey == VK_RSHIFT)   kb.shift = FALSE;
    if (kb.vKey == VK_LCONTROL || kb.vKey == VK_RCONTROL) kb.ctrl  = FALSE;
    if (kb.vKey == VK_LMENU    || kb.vKey == VK_RMENU)    kb.alt   = FALSE;
  }

  void
  MaskCode (SK_Keybind& kb)
  {
    kb.masked_code =
      static_cast <UINT> ( (kb.vKey & 0xFF) | ((kb.ctrl  != 0) <<  9) |
                                              ((kb.shift != 0) << 10) |
                                              ((kb.alt   != 0) << 11) );
  }
}

// Keys -> text (Special K names the keys, FAR the mouse buttons)
void
SK_FAR_Keybind_Update (SK_Keybind& kb)
{
  far_keybind::DropOwnModifier (kb);

  if (const wchar_t* mouse = far_keybind::MouseName (kb.vKey))
  {
    std::wstring text;

    if (kb.ctrl)  text += L"Ctrl+";
    if (kb.alt)   text += L"Alt+";
    if (kb.shift) text += L"Shift+";

    kb.human_readable = text + mouse;

    far_keybind::MaskCode (kb);

    return;
  }

  kb.update ();
}

// Text -> keys
void
SK_FAR_Keybind_Parse (SK_Keybind& kb)
{
  USHORT mouse = 0;
  bool   ctrl  = false,
         shift = false,
         alt   = false;

  // "Ctrl+Mouse 4": Special K does not know the mouse buttons
  std::wstring rest = kb.human_readable;

  while (! rest.empty ())
  {
    const size_t plus = rest.find (L'+');

    std::wstring word = rest.substr (0, plus);

    rest = (plus == std::wstring::npos) ? L"" : rest.substr (plus + 1);

    while (! word.empty () && iswspace (word.front ())) word.erase (word.begin ());
    while (! word.empty () && iswspace (word.back  ())) word.pop_back ();

         if (_wcsicmp (word.c_str (), L"Ctrl")    == 0) ctrl  = true;
    else if (_wcsicmp (word.c_str (), L"Shift")   == 0) shift = true;
    else if (_wcsicmp (word.c_str (), L"Alt")     == 0) alt   = true;
    else if (_wcsicmp (word.c_str (), L"Mouse 3") == 0) mouse = VK_MBUTTON;
    else if (_wcsicmp (word.c_str (), L"Mouse 4") == 0) mouse = VK_XBUTTON1;
    else if (_wcsicmp (word.c_str (), L"Mouse 5") == 0) mouse = VK_XBUTTON2;
  }

  if (mouse != 0)
  {
    kb.vKey  = mouse;
    kb.ctrl  = ctrl;
    kb.shift = shift;
    kb.alt   = alt;

    far_keybind::MaskCode (kb);

    return;
  }

  kb.parse ();

  far_keybind::DropOwnModifier (kb);
}

// The prompt, a modal popup named after the binding (ImGui::OpenPopup (kb->bind_name) opens it).
//   A key binds as it is pressed, with the modifiers held then; a modifier binds as it is
//     released if no other key was pressed meanwhile (so Ctrl+Shift+F10 still works).  Escape
//       clears the binding.  Returns true when the binding changed.
bool
SK_FAR_KeybindDialog (SK_Keybind* kb)
{
  static const char* open_for = nullptr; // The binding the prompt was opened for
  static bool        down [256];         // Keys down last frame
  static int         modifier = 0;       // A modifier pressed with no other key since

  auto& io = ImGui::GetIO ();

  const float font_size = ImGui::GetFont ()->FontSize * io.FontGlobalScale;

  // Room for its text and the Cancel button without scrolling
  ImGui::SetNextWindowSizeConstraints ( ImVec2 (font_size * 24.0f, font_size *  8.0f),
                                        ImVec2 (font_size * 48.0f, font_size * 20.0f) );

  if (! ImGui::BeginPopupModal (kb->bind_name, nullptr, ImGuiWindowFlags_AlwaysAutoResize |
                                                        ImGuiWindowFlags_NoCollapse       |
                                                        ImGuiWindowFlags_NoSavedSettings))
  {
    if (open_for == kb->bind_name)
        open_for = nullptr;

    return false;
  }

  // FAR's and Special K's own key handling stay out while the prompt is open
  WriteULong64Release (&SK_FAR_KeybindPromptFrame, SK_GetFramesDrawn ());

  io.WantCaptureKeyboard = true;

  bool now [256] = { };

  for ( int vk = 1 ; vk < 256 ; ++vk )
    now [vk] = (SK_GetAsyncKeyState (vk) & 0x8000) != 0;

  // Just opened: keys already down (the click that opened it) count once released
  if (open_for != kb->bind_name)
  {
    open_for = kb->bind_name;
    modifier = 0;

    memcpy (down, now, sizeof (down));
  }

  SK_Keybind result  = *kb;
  bool       bound   = false;
  bool       cleared = false;

  auto Bind = [&](int vk)
  {
    SK_Keybind candidate = *kb;

    candidate.vKey  = static_cast <USHORT> (vk);
    candidate.ctrl  = now [VK_CONTROL];
    candidate.shift = now [VK_SHIFT];
    candidate.alt   = now [VK_MENU];

    SK_FAR_Keybind_Update (candidate);

    // A key Special K has no name for (it could not be written to FAR.ini)
    if (candidate.human_readable.empty () || candidate.human_readable == L"<Not Bound>")
      return;

    result = candidate;
    bound  = true;
  };

  for ( int vk = VK_MBUTTON ; vk < 256 && (! bound) && (! cleared) ; ++vk )
  {
    // The generic modifiers duplicate their left and right keys
    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU)
      continue;

    const bool pressed  =    now [vk]  && (! down [vk]);
    const bool released = (! now [vk]) &&    down [vk];

    if (vk == VK_ESCAPE)
    {
      cleared = pressed;
      continue;
    }

    if (far_keybind::IsModifier (vk))
    {
      if (pressed)
        modifier = vk;

      else if (released && modifier == vk)
        Bind (vk);
    }

    else if (pressed)
    {
      modifier = 0;

      Bind (vk);
    }
  }

  memcpy (down, now, sizeof (down));

  if (cleared)
  {
    result.vKey  = 0;
    result.ctrl  = FALSE;
    result.shift = FALSE;
    result.alt   = FALSE;

    SK_FAR_Keybind_Update (result);

    bound = true;
  }

  const bool changed = bound && result.human_readable != kb->human_readable;

  if (bound)
  {
    if (changed)
    {
      kb->vKey           = result.vKey;
      kb->ctrl           = result.ctrl;
      kb->shift          = result.shift;
      kb->alt            = result.alt;
      kb->masked_code    = result.masked_code;
      kb->human_readable = result.human_readable;
    }

    open_for = nullptr;

    ImGui::CloseCurrentPopup ();
  }

  else
  {
    ImGui::TextUnformatted ("Press a key or a mouse button (Mouse 3 to 5).");
    ImGui::TextDisabled    ("Shift, Ctrl and Alt bind on their own when released alone;");
    ImGui::TextDisabled    ("held with another key, they become its modifiers.");
    ImGui::Separator       ();
    ImGui::Text            ("Bound to:  %s", SK_WideCharToUTF8 (kb->human_readable).c_str ());
    ImGui::TextDisabled    ("Escape clears it.");

    if (ImGui::Button ("Cancel"))
    {
      open_for = nullptr;

      ImGui::CloseCurrentPopup ();
    }
  }

  ImGui::EndPopup ();

  return changed;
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
  e.bytes ({ 0xC6, 0x05 }); e.rip (&cave->aim_live, 1); e.bytes ({ 0x01 });  // mov byte [aim_live],1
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
  e.bytes ({ 0xC6, 0x05 }); e.rip (&cave->aim_live, 1); e.bytes ({ 0x01 });  // mov byte [aim_live],1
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
  e.bytes ({ 0xC6, 0x05 }); e.rip (&cave->aim_live, 1); e.bytes ({ 0x01 });  // mov byte [aim_live],1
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
//   instead of the game's: the Pause Screen (ecx = 4) or hacking's (ecx = 3)
uint8_t*
BuildPauseMenuStub (emitter_s& e, uint8_t* site, uint8_t screen)
{
  uint8_t* stub = e.p;

  e.cmp_byte0 (&cave->pause_menu);
  auto orig = e.jcc8 (cc_e);
  e.clr_byte  (&cave->pause_menu);
  e.bytes     ({ 0x33, 0xC9 });                                  // xor ecx,ecx: Pause Menu
  e.jmp       (site + 5);

  e.bind8 (orig);
  e.bytes ({ 0xB9, screen, 0x00, 0x00, 0x00 });                  // mov ecx,screen: the game's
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

// Camera turn, movss [rbx+n],xmm0: the stick's new angle (n = 3F0h up and down, 3F4h round).  Notes
//   how far that is from the old one.  xmm2 is free.
uint8_t*
BuildTurnAmountStub (emitter_s& e, uint8_t* site, const float* amount)
{
  uint8_t* stub = e.p;

  e.bytes ({ 0x0F, 0x28, 0xD0 });                                      // movaps xmm2,xmm0
  e.bytes ({ 0xF3, 0x0F, 0x5C, 0x93, site [4], site [5], site [6], site [7] }); // subss xmm2,[rbx+n]
  e.bytes ({ 0xF3, 0x0F, 0x11, 0x15 }); e.rip (amount);                // movss  [amount],xmm2
  for (int i = 0; i < 8; ++i)
    e.bytes ({ site [i] });                                            // movss  [rbx+n],xmm0
  e.jmp   (site + 8);

  return stub;
}

// The camera's eye and what it looks at follow the view the game wants with an ease.  Before that
//   step, this turns the eye by what the mouse turned the camera in this frame, so that the mouse
//     has no ease (and the eye does not cut the corner on fast flicks).  Only the mouse's part: the
//       wanted view also changes by the camera's own moves (another view, a wall behind it, a
//         lock-on), which keep their ease.
void
__fastcall
TurnWithMouse (uint8_t* camera)
{
  static float last [3] = { };                                         // The wanted view, last frame

  constexpr float pi = 3.14159265f;

  const bool  moved = cave->mouse_moved != 0;
  const float yaw   = cave->turn_yaw,
              pitch = cave->turn_pitch;

  cave->mouse_moved = 0;
  cave->turn_yaw    = 0.0f;
  cave->turn_pitch  = 0.0f;

        auto* eye      = reinterpret_cast <float *>       (camera + 0x0F0);
  const auto* at       = reinterpret_cast <const float *> (camera + 0x100);
  const auto* want_eye = reinterpret_cast <const float *> (camera + 0x140);
  const auto* want_at  = reinterpret_cast <const float *> (camera + 0x150);

  const float view [3] = { want_eye [0] - want_at [0], want_eye [1] - want_at [1], want_eye [2] - want_at [2] },
              was  [3] = { last [0], last [1], last [2] };

  memcpy (last, view, sizeof (last));

  if (! moved || (yaw == 0.0f && pitch == 0.0f))
    return;

  const auto Heading = [](const float* v) { return std::atan2 (v [0], v [2]); };
  const auto Height  = [](const float* v) { return std::atan2 (v [1], std::hypot (v [0], v [2])); };

  // Some views limit or bend the angle after the turn: no further than the wanted view went
  const auto Made = [](float turn, float seen)
  {
    return std::clamp (seen, std::min (turn, 0.0f), std::max (turn, 0.0f));
  };

  // The heading's change is only known up to whole turns: the one next to the mouse's turn
  const float seen  = Heading (view) - Heading (was),
              round = Made (  yaw, yaw - std::remainder (yaw - seen, 2.0f * pi)),
              up    = Made (-pitch, Height (view) - Height (was));

  float x = eye [0] - at [0],
        y = eye [1] - at [1],
        z = eye [2] - at [2];

  const float flat     = std::hypot (x, z),
              new_flat = flat * std::cos (up) - y * std::sin (up);

  if (flat > 0.001f && new_flat > 0.001f)                              // (not over the top)
  {
    y  = y * std::cos (up) + flat * std::sin (up);
    x *= new_flat / flat;
    z *= new_flat / flat;
  }

  eye [0] = at [0] + x * std::cos (round) + z * std::sin (round);
  eye [1] = at [1] + y;
  eye [2] = at [2] + z * std::cos (round) - x * std::sin (round);
}

// The start of the camera's smoothing step (movss xmm8,[rdi+210h], the share of the way per frame;
//   a call follows, so the volatile registers are free): the mouse's turn first
uint8_t*
BuildCameraStub (emitter_s& e, uint8_t* site)
{
  uint8_t* stub = e.p;

  e.cmp_byte0 (&cave->camera_fix);
  auto off = e.jcc8 (cc_e);
  e.bytes ({ 0x48, 0x8B, 0xCF });                                      // mov  rcx,rdi
  e.bytes ({ 0xFF, 0x15 }); e.rip (&cave->turn_fn);                    // call [TurnWithMouse]
  e.bind8 (off);
  for (int i = 0; i < 9; ++i)
    e.bytes ({ site [i] });                                            // movss xmm8,[rdi+210h]
  e.jmp   (site + 9);

  return stub;
}

//////////////////////////////////////////////////////////////////////////////
// Player input update hook (polls keys once per game frame, triggers Taunt)
//////////////////////////////////////////////////////////////////////////////
using PlayerInputUpdate_pfn = int64_t (__fastcall *)(void* input, void* ctx, float a, float b);
      PlayerInputUpdate_pfn
      PlayerInputUpdate_Original = nullptr;

constexpr ptrdiff_t PlayerFromInput  = 0xCA0;
constexpr ptrdiff_t PlayerFromCtx    = 0xC0; // The input update's second parameter: the same for every player
constexpr ptrdiff_t PlayerState      = 0x670;
constexpr ptrdiff_t PlayerCharacter  = 0x5B8;
constexpr ptrdiff_t PlayerOnGround   = 0x14A4;
constexpr ptrdiff_t PlayerMoveFlags  = 0x888; // What the animation says about its current frame
constexpr uint32_t  Move_NoTaunt     = 0x4000000;
constexpr ptrdiff_t PlayerWeapons    = 0x107B0; // Handles: set 1 (light, heavy), set 2 (light, heavy), a borrowed weapon
constexpr ptrdiff_t PlayerWeapon     = 0x107CC; // ... which of them the last attack used
constexpr ptrdiff_t PlayerWeaponSet  = 0x107D8; // The chosen set: 0, 1, or 2 for the borrowed weapon
constexpr uint32_t  State_Attack     = 0x10;  // On the ground, all blows of a combo and the pose after them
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

struct
{
  ULONGLONG pressed = 0; // When the Taunt key went down (0: nothing to do)
  ULONGLONG attack  = 0; // When A2 began to attack (0: she does not)
  bool      held    = false;
} taunt;

// The taunt goes by the weapon of the last attack.  After a change of weapons that is still the old one, so
//   the light weapon of the chosen set takes its place, as in the attack that the game's own taunt needs.
void
SelectTauntWeapon (uint8_t* player, uint32_t state)
{
  if (site_dropweapon.addr == nullptr || site_showset.addr == nullptr || site_object.addr == nullptr)
    return;

  using Weapon_pfn = int64_t (__fastcall *)(void*);
  using Object_pfn = void*   (__fastcall *)(const uint32_t*);

  const auto* weapons = reinterpret_cast <uint32_t *> (player + PlayerWeapons);
        auto& weapon  = *reinterpret_cast <uint32_t *> (player + PlayerWeapon);
  const auto  set     = *reinterpret_cast <uint32_t *> (player + PlayerWeaponSet);
  const auto  light   = (set == 1 || set == 2) ? set * 2 : 0;

  // The last attack's weapon stays if it belongs to the set, unless it was the heavy one and is gone.  (A weapon
  //   taken off in the menu leaves its handle behind.)
  const bool  current =
    weapon == light || (weapon == light + 1 && set != 2 &&
      (state == State_Attack || reinterpret_cast <Object_pfn> (site_object.addr) (&weapons [weapon]) != nullptr));

  if (! current)
  {
    if (state == State_Attack)
      reinterpret_cast <Weapon_pfn> (site_dropweapon.addr) (player);

    weapon = light;
  }

  reinterpret_cast <Weapon_pfn> (site_showset.addr) (player);
}

// The Taunt key starts A2's taunt from idle, from movement, and from an attack on the ground as the
//   game does: there it takes a Light Attack held for 1/3 s, so no attack ends sooner than that.
//     A press that comes too early counts for 0.4 s, like the game's own buttons.
void
UpdateTaunt (bool held)
{
  const ULONGLONG now = GetTickCount64 ();

  if (held && (! taunt.held))
    taunt.pressed = now;

  taunt.held = held;

  __try
  {
    auto* player =
      static_cast <uint8_t *> (player_object.load ());

    // Only A2 has this taunt
    if ((*reinterpret_cast <uint32_t *> (player + PlayerCharacter) - 0x10100) > 1)
      return;

    const uint32_t state = *reinterpret_cast <uint32_t *> (player + PlayerState);

    if (state != State_Attack)
      taunt.attack = 0;

    else if (taunt.attack == 0)
      taunt.attack = now;

    if (taunt.pressed == 0)
      return;

    if (now - taunt.pressed > 400)
    {
      taunt.pressed = 0;
      return;
    }

    if (state == State_Attack)
    {
      if (now - taunt.attack < 333 ||
           *reinterpret_cast <uint32_t *> (player + PlayerOnGround)                  == 0 ||
          (*reinterpret_cast <uint32_t *> (player + PlayerMoveFlags) & Move_NoTaunt) != 0)
        return;
    }

    else if (state > 2)
      return;

    taunt.pressed = 0;

    SelectTauntWeapon (player, state);

    using SetState_pfn = int64_t (__fastcall *)(void*, uint32_t, uint32_t, uint32_t, uint32_t);

    auto** vtable =
      *reinterpret_cast <void ***> (player);

    reinterpret_cast <SetState_pfn> (vtable [VTable_SetState])
      (player, State_Taunt, 0, 0, 0);

    // The game only starts this taunt from an attack, which has put the weapon in her hand already.
    //   Without that, the weapon played the taunt from its place on her back, over her shoulder.
    using DrawWeapon_pfn = void (__fastcall *)(void*, int32_t, int32_t);

    if (site_drawweapon.addr != nullptr)
      reinterpret_cast <DrawWeapon_pfn> (site_drawweapon.addr) (player, 1, 1);
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
  }
}

// The gamepad's aim stick length: the aim getter's sticks after the mouse (+708, then +118).  The
//   side views (Pod aim) fill only the third, so checking +708 alone missed the gamepad there.
float
GamepadAimLength (const uint8_t* in)
{
  float len = 0.0f;

  if (hack_aim.pad_len  != 0) len = std::max (len, *reinterpret_cast <const float *> (in + hack_aim.pad_len));
  if (hack_aim.pad_len2 != 0) len = std::max (len, *reinterpret_cast <const float *> (in + hack_aim.pad_len2));

  return len;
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
    const float pad = GamepadAimLength (in);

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
    const float pad = GamepadAimLength (in);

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

    // The gamepad's stick takes the aim; the mouse takes it back only once the cursor has moved
    //   from where it was then, so a frozen or unchanged cursor does not pull the Pod back to it
    //     when the stick is let go (the game's own aim then, until the cursor moves)
    POINT spot = { };

    const bool have_spot = GetCursorPos (&spot) != FALSE;

    if (pad > 0.0f)
    {
      pod_aim.mouse    = false;
      pod_aim.pad_held = have_spot;
      pod_aim.pad_spot = spot;
    }

    else if (dx != 0.0f || dy != 0.0f)
    {
      const bool moved =
        (! pod_aim.pad_held) || (! have_spot) || spot.x != pod_aim.pad_spot.x
                                              || spot.y != pod_aim.pad_spot.y;

      if (moved)
      {
        pod_aim.mouse    = true;
        pod_aim.pad_held = false;
      }
    }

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

//////////////////////////////////////////////////////////////////////////////
// Direction changes on the keyboard
//
//  A gamepad's stick sweeps round to a new direction. Keys jump there, often with a moment in
//    between where none is down, or two opposite ones are (they cancel out). The game stops the
//      run on the first frame without a direction and starts it again: down to walking pace for
//        0.2 s, and a sprint is over for good.
//
//  Its hard turn while sprinting (about half a second) is easier to set off, too: the stick has
//    to snap over to the other side within 0.1 s, but on the keyboard pressing the opposite of a
//      key let go less than 0.25 s ago is enough, even with W down all along (W + A to W + D).
//
//  While the player stands, walks, runs or sprints, the game gets other keys than those down:
//    the last direction for up to 0.08 s after the last key was let go (not from standing), and
//      only the newer one of two opposite keys. Of the keyboard's hard turns only those between
//        forward and back stay, and only if the whole direction turns round, as with the stick (more
//          than 120 degrees within 0.1 s): W to S, not A to D and not W + A to S + A.
//////////////////////////////////////////////////////////////////////////////
struct key_action_s
{
  uint32_t index;   // Bit in the key arrays
  uint32_t pressed;
  uint32_t held;
  uint32_t unknown; // Zeroed with the taps
  float    time;    // Left for the next tap
  uint32_t taps;    // Two are a dodge
  uint32_t window;
};

static_assert (sizeof (key_action_s) == 0x1C);

constexpr ptrdiff_t Input_KeysOn  = 0x728;         // The keyboard moves this player
constexpr ptrdiff_t Keys_Actions  = 0x300 + 0x0E8; // key_action_s *: forward, back, left, right, ...
constexpr ptrdiff_t Keys_AutoRun  = 0x300 + 0x378;
constexpr ptrdiff_t Keys_HardTurn = 0x300 + 0x384;

constexpr uint32_t  State_Walk    = 1;
constexpr uint32_t  State_Sprint  = 3;
constexpr double    TurnKeyHold   = 0.08;
constexpr double    TurnRoundTime = 0.1;  // The gamepad's (exe+524E20)

struct
{
  uint32_t down        = 0;   // Direction keys down (bits: forward, back, left, right)
  uint32_t order [4]   = { }; // When each was pressed
  uint32_t presses     = 0;
  uint32_t given       = 0;   // The last direction the game got
  int64_t  given_at    = 0;
  uint32_t wider       = 0;   // The one before some of its keys were let go: the keys of a diagonal
  int64_t  narrowed_at = 0;   //   never come up in the same frame, and that is no new direction
  int64_t  seen [16]   = { }; // When the game last got each direction (the bits as above)
  uint32_t round       = 0;   // Turned round to this one: forward or back
} turn_keys;

// From one direction to the other: forward to back or the other way, and more than 120 degrees
bool
TurnKeys_IsRound (uint32_t from, uint32_t to)
{
  const auto axis = [](uint32_t keys, uint32_t plus, uint32_t minus)
  {
    return ((keys & plus)  != 0 ? 1 : 0) -
           ((keys & minus) != 0 ? 1 : 0);
  };

  const int y0 = axis (from, 0x1, 0x2), x0 = axis (from, 0x8, 0x4),
            y1 = axis (to,   0x1, 0x2), x1 = axis (to,   0x8, 0x4);

  const float dot    = static_cast <float> (x0 * x1 + y0 * y1),
              length = std::sqrt (static_cast <float> ((x0 * x0 + y0 * y0) * (x1 * x1 + y1 * y1)));

  return y0 * y1 < 0 && dot < -0.5f * length;
}

// The keys to change for this update of the player's input; false: none
bool
TurnKeys_Choose (const uint8_t* player, const uint8_t* input, uint32_t& add, uint32_t& drop)
{
  static const double freq = [] {
    LARGE_INTEGER ticks = { };
    QueryPerformanceFrequency (&ticks);
    return static_cast <double> (ticks.QuadPart); } ();

  const auto hold  = static_cast <int64_t> (freq * TurnKeyHold),
             round = static_cast <int64_t> (freq * TurnRoundTime);

  const auto*    actions = *reinterpret_cast <key_action_s * const *> (input + Keys_Actions);
  const uint32_t state   = *reinterpret_cast <const uint32_t *> (player + PlayerState);
  const int64_t  now     = SK_QueryPerf ().QuadPart;

  if (actions == nullptr)
    return false;

  uint32_t down = 0;

  for (uint32_t i = 0; i < 4; ++i)
  {
    const uint32_t key = actions [i].index;

    if (key < 192 && (keys_held [key / 32] & (0x80000000u >> (key % 32))) != 0)
      down |= (1u << i);
  }

  for (uint32_t i = 0; i < 4; ++i)
  {
    if ((down & ~turn_keys.down) & (1u << i))
      turn_keys.order [i] = ++turn_keys.presses;
  }

  turn_keys.down = down;

  uint32_t give = down;

  if ((down & 0x3) == 0x3) give &= ~(turn_keys.order [0] > turn_keys.order [1] ? 0x2u : 0x1u);
  if ((down & 0xC) == 0xC) give &= ~(turn_keys.order [2] > turn_keys.order [3] ? 0x8u : 0x4u);

  if (give != 0)
  {
    if (give != turn_keys.given)
    {
      turn_keys.wider       = (turn_keys.given & give) == give ? turn_keys.given : 0;
      turn_keys.narrowed_at = now;
    }

    turn_keys.given    = give;
    turn_keys.given_at = now;
  }

  else if (turn_keys.given != 0)
  {
    if (turn_keys.wider != 0 && now - turn_keys.narrowed_at < hold)
      turn_keys.given = turn_keys.wider;

    turn_keys.wider = 0;

    if (now - turn_keys.given_at >= hold)
      turn_keys.given = 0;

    else if (state >= State_Walk && state <= State_Sprint &&
             *reinterpret_cast <const uint32_t *> (input + Keys_AutoRun) == 0)
      give = turn_keys.given;
  }

  if (give != 0)
  {
    for (uint32_t i = 1; i < 16; ++i)
    {
      if (turn_keys.seen [i] != 0 && now - turn_keys.seen [i] < round && TurnKeys_IsRound (i, give))
        turn_keys.round = give & 0x3;
    }

    turn_keys.seen [give] = now;
  }

  // (The game keeps its hard turn for 0.25 s)
  if ((give & turn_keys.round) == 0)
    turn_keys.round = 0;

  if (state > State_Sprint)
    return false;

  add  = give & ~down;
  drop = down & ~give;

  return (add | drop) != 0;
}

void
TurnKeys_Set (const key_action_s* actions, uint32_t keys, bool held)
{
  for (uint32_t i = 0; i < 4; ++i)
  {
    if ((keys & (1u << i)) != 0 && actions [i].index < 192)
      SetKeyBit (keys_held, actions [i].index, held);
  }
}

// The input update of a player, with the keys of a smooth direction change
int64_t
TurnKeys_Update (uint8_t* input, void* ctx, float a, float b)
{
  uint32_t add  = 0;
  uint32_t drop = 0;
  bool     own  = false; // (The companion's input comes here too)

  __try
  {
    auto* player = static_cast <uint8_t *> (ctx) - PlayerFromCtx;

    own = input == player + PlayerFromInput && *reinterpret_cast <uint32_t *> (input + Input_KeysOn) != 0;

    if (! (own && TurnKeys_Choose (player, input, add, drop)))
      add = drop = 0;
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
    add = drop = 0;
    own = false;
  }

  auto* actions = (add | drop) != 0 ? *reinterpret_cast <key_action_s **> (input + Keys_Actions)
                                    : nullptr;

  if (actions != nullptr)
  {
    TurnKeys_Set (actions, add,  true);
    TurnKeys_Set (actions, drop, false);
  }

  const int64_t ret =
    PlayerInputUpdate_Original (input, ctx, a, b);

  if (actions != nullptr)
  {
    TurnKeys_Set (actions, add,  false);
    TurnKeys_Set (actions, drop, true);

    // The game forgets a tap once its time is up and the key is let go: this one is
    for (uint32_t i = 0; i < 4; ++i)
    {
      if ((add & (1u << i)) != 0 && actions [i].time <= 0.0f)
      {
        actions [i].unknown = 0;
        actions [i].taps    = 0;
      }
    }
  }

  if (! own)
    return ret;

  __try
  {
    auto& hard_turn = *reinterpret_cast <uint32_t *> (input + Keys_HardTurn);

    if (hard_turn == 0)
      turn_keys.round = 0;

    else if (turn_keys.round == 0)
      hard_turn = 0;
  }

  __except (EXCEPTION_EXECUTE_HANDLER)
  {
  }

  return ret;
}

int64_t
__fastcall
PlayerInputUpdate_Detour (void* input, void* ctx, float a, float b)
{
  bool taunt_held = false;

  if (cave != nullptr)
    UpdateKeyFlags (taunt_held);

  const int64_t ret =
    (settings.smooth_turns && input != nullptr && ctx != nullptr && keys_held != nullptr)
      ? TurnKeys_Update            (static_cast <uint8_t *> (input), ctx, a, b)
      : PlayerInputUpdate_Original (input, ctx, a, b);

  if (input != nullptr)
  {
    // (Not from the input: that is at +CA0h in 2B, 9S and A2, but at +23DA0h in Pascal, whom the player walks into the
    //   abandoned factory near the end of the third playthrough)
    player_object     = ctx != nullptr ? static_cast <uint8_t *> (ctx)   - PlayerFromCtx
                                       : static_cast <uint8_t *> (input) - PlayerFromInput;
    player_input      = input;
    player_input_tick = GetTickCount64 ();
    player_input_seen = true;

    if (prompts_wanted.load ())
      SeePrompts ();
  }

  UpdateHackingAim (input);
  UpdatePodAim     (input);

  if (input != nullptr)
    UpdateTaunt (taunt_held);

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

  // As bright as the game's UI in HDR (UI Brightness; ignored in SDR), back to the overlay's after it
  draw->AddCallback (SK_ImGui_HDRNitsCallback, SK_ImGui_HDRNitsData (SK_FAR_HDRUIWhiteNits ()));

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

// Keeps the cursor in the window while a ship (hacking, the flight unit) or the Pod (2D views) aims
//   with it.  The game only locks the cursor where it hides it, so here it could leave the window,
//     and the next click went to whatever is next to it.
//
//  Let go in menus (the aim stops), in Special K's control panel and when the game is not in front.
//    Special K hooks ClipCursor: it drops the lock itself when the window is no longer in front.
struct
{
  bool      locked = false;
  ULONGLONG aimed  = 0; // When something last aimed with the mouse

  const volatile int32_t*
            game   = nullptr; // The game's own lock is on (site_clip): the same area, set only once
} cursor_lock;

void
UnlockCursor (void)
{
  if (cursor_lock.locked && (cursor_lock.game == nullptr || *cursor_lock.game == 0))
    ClipCursor (nullptr);

  cursor_lock.locked = false;
}

void
UpdateCursorLock (void)
{
  if (cave == nullptr)
    return;

  const ULONGLONG now = GetTickCount64 ();

  if (cave->aim_live != 0)
  {
    cave->aim_live    = 0;
    cursor_lock.aimed = now;
  }

  RECT rect = { };
  HWND hwnd = game_window.hWnd;

  // (The Pod's aim pauses for a moment now and then)
  if (! (settings.lock_cursor && cursor_lock.aimed != 0 && now - cursor_lock.aimed < 250 &&
         SK_IsGameWindowActive () && (! SK_ImGui_Visible) && GetClientRect (hwnd, &rect) &&
         rect.right > 0 && rect.bottom > 0))
    return UnlockCursor ();

  MapWindowPoints (hwnd, nullptr, reinterpret_cast <POINT *> (&rect), 2);

  // (Windows cuts it to the desktop too: a window may be partly outside)
  const RECT desktop = { GetSystemMetrics (SM_XVIRTUALSCREEN),
                         GetSystemMetrics (SM_YVIRTUALSCREEN),
                         GetSystemMetrics (SM_XVIRTUALSCREEN) + GetSystemMetrics (SM_CXVIRTUALSCREEN),
                         GetSystemMetrics (SM_YVIRTUALSCREEN) + GetSystemMetrics (SM_CYVIRTUALSCREEN) },
             client  = rect;

  if (! IntersectRect (&rect, &client, &desktop))
    return UnlockCursor ();

  // Checked every frame: Special K takes the lock away each frame while the cursor is still outside
  //   of the window, until the mouse moves and Windows brings the cursor in.  It also remembers the
  //     last rectangle and skips the same one, even if another program took it away: hence the
  //       release first.
  RECT now_set = { };

  if (cursor_lock.locked && GetClipCursor (&now_set) && EqualRect (&now_set, &rect))
    return;

  if (cursor_lock.locked)
    ClipCursor (nullptr);

  ClipCursor (&rect);

  cursor_lock.locked = true;
}

// Mouse 4 and 5 into the key arrays, after the game's own per-frame input update
using InputUpdate_pfn = uint64_t (__fastcall *)(void*, void*, void*, void*);
      InputUpdate_pfn
      InputUpdate_Original = nullptr;

uint64_t
__fastcall
InputUpdate_Detour (void* a, void* b, void* c, void* d)
{
  SK_FAR_FPSFixes_UpdateTick ();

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
  UpdateCursorLock   ();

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

    const bool mouse = SK_FAR_DebugTools_ReplayActive () ||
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

  if (has_partner)
    WriteByte (site_partner.addr, settings.no_partner_talk ? 0x5C : 0x3C);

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
      SK_FAR_Keybind_Parse (binding);
      p->store (binding.human_readable);
    }

    binding.human_readable = p->get_value ();
    SK_FAR_Keybind_Parse (binding);

    return p;
  };

  settings.ini.no_double_tap_dodge = Bool  (L"DisableDoubleTapDodge",   L"Disable Double-Tap Dodge",   settings.no_double_tap_dodge);
  settings.ini.no_hold_taunt       = Bool  (L"DisableHoldTaunt",        L"Disable Hold-to-Taunt",      settings.no_hold_taunt);
  settings.ini.no_mouse_pod_fire   = Bool  (L"DisableMousePodFire",     L"Disable LMB+RMB Pod Fire",   settings.no_mouse_pod_fire);
  settings.ini.no_mmb_camera_reset = Bool  (L"DisableMiddleMouseCameraReset", L"Disable Middle Mouse Reset Camera", settings.no_mmb_camera_reset);
  settings.ini.no_mmb_autorun      = Bool  (L"DisableMiddleMouseAutoRun",     L"Disable Middle Mouse Auto-Run",     settings.no_mmb_autorun);
  settings.ini.no_partner_talk     = Bool  (L"DisablePartnerPrompt",          L"Disable the Prompt on the Partner", settings.no_partner_talk);
  settings.ini.center_cursor       = Bool  (L"CenterMenuCursor",              L"Center the Cursor in Menus",        settings.center_cursor);
  settings.ini.fix_lock_cursor     = Bool  (L"FixCursorLockPosition",         L"Fix the Cursor Lock Position",      settings.fix_lock_cursor);
  settings.ini.soft_cursor         = Bool  (L"SoftwareCursor",               L"Draw the Game's Dart as the Mouse Cursor", settings.soft_cursor);
  settings.ini.soft_cursor_size    = Float (L"SoftwareCursorSize",           L"Software Mouse Cursor Size",        settings.soft_cursor_size);
  settings.ini.custom_cursor       = Bool  (L"CustomCursor",                 L"Use a Custom Mouse Cursor",         settings.custom_cursor);

  settings.ini.cursor_file =
    dynamic_cast <sk::ParameterStringW *> (far_factory->create_parameter <std::wstring> (L"Custom Mouse Cursor File"));

  settings.ini.cursor_file->register_to_ini (far_prefs, NIER_INPUT_SECTION, L"CustomCursorFile");

  if (! static_cast <sk::iParameter *> (settings.ini.cursor_file)->load ())
    settings.ini.cursor_file->store (settings.cursor_file);

  settings.cursor_file = settings.ini.cursor_file->get_value ();
  settings.ini.camera_fix          = Bool  (L"FixMouseCamera",          L"Direct Mouse Camera",        settings.camera_fix);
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

    // The software cursor had its own HDR brightness; it is UI Brightness now
    for (const auto* key : { L"SoftwareCursorMatchGameHDR", L"SoftwareCursorHDRNits" })
    {
      if (sec.contains_key (key))
        sec.remove_key (key);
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
  settings.ini.lock_cursor         = Bool  (L"LockCursorWhileAiming",   L"Keep the Mouse Cursor in the Window While Aiming", settings.lock_cursor);
  settings.ini.smooth_turns        = Bool  (L"SmoothKeyboardTurns",     L"Smooth Direction Changes on the Keyboard", settings.smooth_turns);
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

void InstallPatches (void);

} // namespace


void
SK_FAR_Input_Init (void)
{
  if (initialized)
    return;

  initialized = true;

  // Registers keys in FAR.ini, which game.cpp writes right after this returns
  LoadSettings ();

  // The scans and patches take about half a second. This is called from SK_InitCore, which
  //   only starts hooking DXGI after the plug-in is initialized, and the game does not wait:
  //   it made its swap chain before IDXGIFactory::CreateSwapChain was hooked, so none of the
  //   swap chain overrides (ALLOW_TEARING, flip model, buffer count...) were applied.
  SK_FAR_Patching_Begin ();

  SK_FAR_Pool_Start ([]
  {
    InstallPatches ();

    SK_FAR_Patching_End ();
  }, L"[SK] NieR:Automata Input Patches", false);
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
  const bool found_turned  = FindSite (site_turned);
  const bool found_camera  = FindSite (site_camera);
  const bool found_repeat  = FindSite (site_kbrepeat) && FindSite (site_padrepeat);
  const bool found_debug   = FindSite (site_debugmenu);
  const bool found_pause   = FindSite (site_pausemenu);
  const bool found_phack   = FindSite (site_pausehack);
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

  // For the debug tools (debug_tools.cpp), decoded before anything is patched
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
                             FindSite (site_drawweapon);
                             FindSite (site_dropweapon);
                             FindSite (site_showset);
                             FindSite (site_object);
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

  if (FindSite (site_clip))
  {
    cursor_lock.game =
      reinterpret_cast <const volatile int32_t *> (DecodeRipTarget (site_clip.addr, 2, 10));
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

      if (found_mouse && found_turn && found_turned && found_camera)
      {
        auto* mouse  = BuildMouseStub  (e, site_mouse.addr);
        auto* turn   = BuildTurnStub   (e, site_turn.addr);
        auto* pitch  = BuildTurnAmountStub (e, site_turned.addr,        &cave->turn_pitch);
        auto* yaw    = BuildTurnAmountStub (e, site_turned.addr + 0x23, &cave->turn_yaw);

        cave->turn_fn = reinterpret_cast <void *> (&TurnWithMouse);

        auto* camera = BuildCameraStub (e, site_camera.addr);

        WriteJump (site_mouse.addr,  mouse,  8);
        WriteJump (site_turn.addr,   turn,  17);
        WriteJump (site_turned.addr,        pitch, 8);
        WriteJump (site_turned.addr + 0x23, yaw,   8);
        WriteJump (site_camera.addr, camera, 9);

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

          // Third: cmp [rcx+720h],0 | je | movss xmm0,[rcx+length]
          static constexpr uint8_t third [] = { 0x83, 0xB9, 0x20, 0x07, 0x00, 0x00, 0x00, 0x74 };

          if (memcmp (getter + 51, third, sizeof (third)) == 0 && getter [60] == 0xF3 && getter [63] == 0x81)
            memcpy (&hack_aim.pad_len2, getter + 64, 4);
          else
            SK_LOGi0 (L"Mouse aim: the gamepad's third aim stick not found, the gamepad takes over only through the second");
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
          auto* stub = BuildPauseMenuStub (e, site_pausemenu.addr, 4);
          WriteJump (site_pausemenu.addr, stub, 5);
          has_pausemenu = true;

          if (found_phack)
          {
            stub = BuildPauseMenuStub (e, site_pausehack.addr, 3);
            WriteJump (site_pausehack.addr, stub, 5);
          }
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

  SK_FAR_FPSFixes_Install (site_frametime.addr, ui_frame_time);

  has_pod   = found_pod   && site_pod1.addr  [0] == 0x74 && site_pod2.addr [0] == 0x74;
  has_taunt = found_taunt && site_taunt.addr [0] == 0x77;

  has_threshold = FindSite (site_threshold) && site_threshold.addr [0] == 0x73;

  // A game bug: always fixed (the mouse can select the Arcade list's top row)
  if (FindSite (site_arcadehover) && site_arcadehover.addr [0] == 0x75)
    WriteByte (site_arcadehover.addr, 0xEB);
  has_mmb    = found_mmb    && site_mmb1.addr   [0] == 0x74 && site_mmb2.addr [0] == 0x74;
  has_mmbrun = found_mmbrun && site_mmbrun.addr [0] == 0x74;

  has_partner = FindSite (site_partner) && site_partner.addr [0] == 0x3C;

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
             L"Centered Menu Cursor: %d, Cursor Lock Position: %d, Mouse Camera: %d, Mouse 3/4/5 Bindable: %d, "
             L"Pod Selection Order: %d (HUD Arrow: %d), Pod Program Keys: %d, Render Target Size Repair: %d, "
             L"Faster Loading Screens: %d, Partner's Prompt: %d",
               has_dodge, has_input, has_taunt, has_pod, has_mmb, has_mmbrun,
               has_cursor, has_lockpos, has_camera, has_mouse, has_podorder, has_podarrow, has_podkeys, has_rtsize,
               has_fastscreens, has_partner );

  ApplySettings ();

  ready.store (true);

  // FAR's own SK_ApplyQueuedHooks has run long before this
  SK_ApplyQueuedHooks ();

  SK_FAR_ScanCache_Save (L"input patches");
}

} // namespace


void
SK_FAR_Input_Shutdown (void)
{
  settings.lock_cursor = false; // (The game's updates go on until the hooks are gone)

  UnlockCursor ();
}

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

// Game state (game.h): defined here, as this file's start-up scan finds the globals and its hook on
//   the player's input update is where the player shows up

void*
SK_FAR_Game_Player (void)
{
  // The player input update stops in menus, loading and cutscenes; a stale pointer is not reported
  if (GetTickCount64 () - player_input_tick.load () > 500)
    return nullptr;

  return player_object.load ();
}

// The player had input updates, but none for half a second: the game took the control away
bool
SK_FAR_Game_InputTaken (void)
{
  return player_input.load () != nullptr && GetTickCount64 () - player_input_tick.load () > 500;
}

void
SK_FAR_Input_HoldPartnerPrompt (bool off)
{
  if (has_partner)
    WriteByte (site_partner.addr, (off || settings.no_partner_talk) ? 0x5C : 0x3C);
}

// What the player could do here with the action button (a prompt shows): the game's action manager has
//   a linked list of them, the first at +A0h, the end at +A8h (its 32 nodes at +80h, how many are in use at
//     +90h).  A node: a pointer to the prompt, the node before, the one after.  A prompt: whose it is (an
//       entity's handle), at +8 what it is, at +10h its place.  The partner's code, which offers its own,
//         has the manager's address.  (Read as an array of the first few nodes, it missed prompts and had
//           ones long gone, once the nodes were out of order)
//
// The game empties the list in every frame and fills it again, 0.4 ms of 8, while the drawn frame ends on
//   another thread.  The test robot reads it there: in step with the game, it can find the list empty for
//     minutes (a trader it stood in front of).  So the list is read at the player's input update too, and
//       what was there within the last 100 ms counts.  Only while someone asks
namespace
{

void
SeePrompts (void)
{
  if (! has_partner)
    return;

  // (The patched byte is 6 bytes into the pattern, the address of the manager at its end)
  int32_t disp = 0;
  memcpy (&disp, site_partner.addr + 0x54, 4);

  const uint8_t* manager = site_partner.addr + 0x58 + disp;

  __try
  {
    const auto*    node = *reinterpret_cast <const uint8_t * const *> (manager + 0xA0);
    const auto*    end  = *reinterpret_cast <const uint8_t * const *> (manager + 0xA8);
    const uint64_t now  = GetTickCount64 ();

    AcquireSRWLockExclusive (&prompts_lock);

    __try
    {
      for ( int i = 0 ; i < 32 && node != nullptr && node != end ; ++i, node = *reinterpret_cast <const uint8_t * const *> (node + 0x10) )
      {
        const auto* p = *reinterpret_cast <const uint8_t * const *> (node);

        if (p == nullptr)
          continue;

        SK_FAR_ActionPrompt prompt;

        prompt.owner = *reinterpret_cast <const uint32_t *> (p);
        prompt.kind  = *reinterpret_cast <const uint32_t *> (p + 0x08);

        memcpy (prompt.pos, p + 0x10, sizeof (float) * 3);

        // (The same one's place, or else the oldest one's)
        prompt_seen_s* to = &prompts_seen [0];

        for ( auto& s : prompts_seen )
        {
          if (s.at != 0 && s.prompt.owner == prompt.owner && s.prompt.kind == prompt.kind)
          {
            to = &s;
            break;
          }

          if (s.at < to->at)
            to = &s;
        }

        to->prompt = prompt;
        to->at     = now;
      }
    }

    __finally
    {
      ReleaseSRWLockExclusive (&prompts_lock);
    }
  }
  __except (EXCEPTION_EXECUTE_HANDLER) { }
}

}

int
SK_FAR_Input_ActionPrompts (SK_FAR_ActionPrompt* out, int max)
{
  prompts_wanted = true;

  SeePrompts ();

  const uint64_t now = GetTickCount64 ();
  int            k   = 0;

  AcquireSRWLockShared (&prompts_lock);

  for ( const auto& s : prompts_seen )
  {
    if (k < max && s.at != 0 && now - s.at <= 100)
      out [k++] = s.prompt;
  }

  ReleaseSRWLockShared (&prompts_lock);

  return k;
}

uint8_t*
SK_FAR_Input_FindPattern (const char* name, const char* pattern)
{
  patch_site_s site { name, pattern, 0 };

  return FindSite (site) ? site.addr : nullptr;
}

void*
SK_FAR_Game_PlayerThisFrame (void)
{
  // The player input update ran since the last call (once a frame, by the player state timing)
  if (! player_input_seen.exchange (false))
    return nullptr;

  return player_object.load ();
}

const SK_FAR_GameGlobals&
SK_FAR_Game_Globals (void)
{
  return game_globals;
}

static void
Unavailable (bool available)
{
  if (! available)
  {
    ImGui::SameLine     ();
    ImGui::TextDisabled ("(not supported by this game version)");
  }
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

    const bool changed =
      SK_FAR_KeybindDialog (binding);

    ImGui::PopID ();

    if (changed)
      param->store (binding->human_readable);

    return changed;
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
      SK_FAR_SetTooltip ( "Click a key to rebind it.\n\n"
                          "Next / Previous Pod Program step through Pod programs without the Shortcuts wheel, like "
                          "the game's Alt + Right / Left (whose Alt cannot be rebound).\n\n"
                          "Open Debug Menu opens the game's built-in debug menu (normally Right Trigger + Back on "
                          "a gamepad); it is used with the keyboard as usual once open.\n\n"
                          "Force Pause Menu: press it, then pause within 5 seconds, to get the full Pause Menu "
                          "(map, items, save / load) where the game would only show the Pause Screen, such as "
                          "mid-jump, in a conversation that does not end or while hacking. Saving during an "
                          "event may not restore it properly; loading a save is the safe use.%s",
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
      SK_FAR_SetTooltip ( "The game's own Keyboard settings accept the middle mouse button and mouse buttons 4 and 5.\n\n"
                          "Actions bound to them have no key while this is off (bind them again)." );
    Unavailable (has_mouse);

    // Mouse camera
    ImGui::BeginDisabled (! has_camera);
    if (ImGui::Checkbox ("Direct Mouse Camera", &settings.camera_fix))
    {
      changed = true;
      settings.ini.camera_fix->store (settings.camera_fix);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ( "Removes the mouse camera's speed cap (negative acceleration), its deadzone, "
                          "and the camera diving in on fast flicks.\n\n"
                          "The camera's own moves keep their easing." );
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
        SK_FAR_SetTooltip ( "The mouse ignores the game's Horizontal and Vertical camera sensitivity, "
                            "which now only affect the gamepad.\n\n"
                            "Same scale as Source engine games (CS, Apex, ...): 1.00 turns 0.022 degrees "
                            "per mouse count, the same both ways. Ctrl+Click to type in a value." );

      ImGui::TreePop ();
    }

    // Direction changes
    ImGui::BeginDisabled (! has_input);
    if (ImGui::Checkbox ("Smooth Direction Changes", &settings.smooth_turns))
    {
      changed = true;
      settings.ini.smooth_turns->store (settings.smooth_turns);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ( "Changing direction with the movement keys no longer stops 2B, 9S or A2 for a moment.\n\n"
                          "The game stops a run as soon as no direction is held, even for the blink between "
                          "letting go of one key and pressing the next, and turns every quick change between "
                          "opposite keys while sprinting into a hard turn, even with forward held all along.\n\n"
                          "Turning right round from forward to back, or back to forward, while sprinting stays a "
                          "hard turn.\n\n"
                          "Stopping on purpose takes 0.08 seconds longer. Of two opposite keys, the newer one "
                          "counts. The gamepad is not affected." );
    Unavailable (has_input);

    // The cursor while aiming with it
    ImGui::BeginDisabled (! (has_hackaim || has_podaim));
    if (ImGui::Checkbox ("Keep the Cursor in the Window While Aiming", &settings.lock_cursor))
    {
      changed = true;
      settings.ini.lock_cursor->store (settings.lock_cursor);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ( "The mouse cursor cannot leave the game's window where it aims: while hacking, in the "
                          "flight unit's mobile form, and in side-scrolling and top-down sections.\n\n"
                          "Menus and Special K's control panel let go of it." );
    Unavailable (has_hackaim || has_podaim);

    // The partner's prompt (the gamepad's button too)
    ImGui::BeginDisabled (! has_partner);
    if (ImGui::Checkbox ("Disable the Prompt on 2B / 9S", &settings.no_partner_talk))
    {
      changed = true;
      settings.ini.no_partner_talk->store (settings.no_partner_talk);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ( "Your partner no longer shows the interact button (E by default) when you stand next "
                          "to them, so it does not get in the way of what else uses it, such as mounting an "
                          "animal.\n\n"
                          "How your partner fights, which you can pick by holding that button on them, is also "
                          "in the game's settings: Game, Partner NPC Combat Style.\n\n"
                          "Talking to anyone else is not affected." );
    Unavailable (has_partner);

    // The less used mouse options: with Advanced Settings only
    if (SK_FAR_ShowAdvancedSettings ())
    {
      // Pod mouse aim in the 2D views
      ImGui::BeginDisabled (! has_podaim);
      if (ImGui::Checkbox ("Pod Aims at the Mouse Cursor in 2D Views", &settings.pod_aim))
      {
        changed = true;
        settings.ini.pod_aim->store (settings.pod_aim);
      }
      ImGui::EndDisabled ();

      if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
        SK_FAR_SetTooltip ( "Side-scrolling and top-down sections: the cursor stays visible and the Pod "
                            "turns toward it, keeping its aim while the mouse rests.\n\n"
                            "The game's own mouse aim follows only each frame's movement, so the Pod "
                            "snapped back to 2B's facing as soon as the mouse stopped.\n\n"
                            "The mouse aims once it moves, until the gamepad's stick is used." );
      Unavailable (has_podaim);

      // The ship's mouse aim (hacking and the flight unit)
      if (ImGui::TreeNode ("Hacking & Ship Aim"))
      {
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
          SK_FAR_SetTooltip ( "Game: the ship aims in the direction the mouse moved during the last frame, "
                              "so small movements swing it around and it stops aiming when the mouse rests.\n\n"
                              "Steering: the aim turns toward the direction the mouse moves, by how far it moves.\n\n"
                              "Knob: only moving the mouse around the ship turns the aim (clockwise / counter-clockwise).\n\n"
                              "Both turning modes hide the cursor and keep the aim while the mouse rests.\n\n"
                              "Mouse Cursor: the ship turns toward the mouse cursor.\n\n"
                              "The mouse aims once it moves, until the gamepad's stick is used." );
    #elif 0 // Game: the original mouse aim as an option
        if (ImGui::IsItemHovered ())
          SK_FAR_SetTooltip ( "Game: the ship aims in the direction the mouse moved during the last frame, "
                              "so small movements swing it around and it stops aiming when the mouse rests.\n\n"
                              "Knob: only moving the mouse around the ship turns the aim (clockwise / counter-clockwise); "
                              "the cursor is hidden and the aim stays while the mouse rests.\n\n"
                              "Mouse Cursor: the ship turns toward the mouse cursor.\n\n"
                              "The mouse aims once it moves, until the gamepad's stick is used." );
    #else
        if (ImGui::IsItemHovered ())
          SK_FAR_SetTooltip ( "Hacking and the flight unit's 360 degree sections.\n\n"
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
            SK_FAR_SetTooltip ( "How far the mouse moves (in counts) to turn the aim by one radian (57 degrees).\n\n"
                                "Smaller turns faster; larger turns slower and finer." );

          ImGui::TreePop ();
        }

        ImGui::TreePop ();
      }

      // Drawing the mouse cursor
      if (ImGui::TreeNode ("Mouse Cursor"))
      {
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
          SK_FAR_SetTooltip ( "A software cursor: the dart from the game's own interface art, drawn on top of "
                              "the game wherever the game shows the mouse cursor (menus, map, hacking, the Pod's "
                              "aim...), in place of the Windows arrow.  In HDR it is as bright as the game's "
                              "interface (UI Brightness in the HDR section).\n\n"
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

          if (ReadAcquire (&soft_cursor::load_state) == 3 || soft_cursor::tex_failed)
            ImGui::TextColored (ImVec4 (1.0f, 0.8f, 0.4f, 1.0f), "The game's dart could not be loaded: drawing a plain one (see FAR.log)");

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
          SK_FAR_SetTooltip ( "Replaces the game's Windows arrow with a cursor file (.cur or .ani) while the game "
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
            SK_FAR_SetTooltip ( "Path to a .cur or .ani file, absolute or relative to this game's Special K profile "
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
    }

    ImGui::TreePop ();
  }

  if (changed)
    ApplySettings ();

  return changed;
}

// One of the Game Bug Fixes (bug_fixes.cpp); true if it changed
bool
SK_FAR_Input_CursorFixCheckbox (void)
{
  if (! ready)
    return false;

  bool changed = false;

  ImGui::BeginDisabled (! has_lockpos);
  if (ImGui::Checkbox ("Fix the Cursor Flashing in a Corner", &settings.fix_lock_cursor))
  {
    changed = true;
    settings.ini.fix_lock_cursor->store (settings.fix_lock_cursor);
  }
  ImGui::EndDisabled ();
  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ( "When a menu closes and the mouse locks, the game moves the cursor outside the "
                        "window (shown for a moment in its bottom-right corner) instead of to its middle." );
  Unavailable (has_lockpos);

  if (changed)
    ApplySettings ();

  return changed;
}

// The Gameplay Tweaks section, under Debug Tools (debug_tools.cpp); true if a setting changed
bool
SK_FAR_Input_TweaksControlPanel (void)
{
  if (! ready)
    return false;

  bool changed = false;

  // Changes to how the game itself behaves
  if (SK_FAR_SubHeader ("Gameplay Tweaks"))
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
      SK_FAR_SetTooltip ("Double-tapping a movement key no longer dodges; use the Dodge key instead.");
    Unavailable (has_dodge);

    ImGui::BeginDisabled (! has_taunt);
    if (ImGui::Checkbox ("Disable Hold-Light-Attack Taunt", &settings.no_hold_taunt))
    {
      changed = true;
      settings.ini.no_hold_taunt->store (settings.no_hold_taunt);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("A2 no longer taunts when Light Attack is held; use the Taunt key instead.");
    Unavailable (has_taunt);

    ImGui::BeginDisabled (! has_pod);
    if (ImGui::Checkbox ("Disable Left + Right Mouse Pod Fire", &settings.no_mouse_pod_fire))
    {
      changed = true;
      settings.ini.no_mouse_pod_fire->store (settings.no_mouse_pod_fire);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("Pressing Light and Heavy Attack (mouse) together no longer fires the Pod.");
    Unavailable (has_pod);

    ImGui::BeginDisabled (! has_mmb);
    if (ImGui::Checkbox ("Disable Middle Mouse Reset Camera", &settings.no_mmb_camera_reset))
    {
      changed = true;
      settings.ini.no_mmb_camera_reset->store (settings.no_mmb_camera_reset);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ( "The middle mouse button no longer resets the camera; the key bound to Reset Camera "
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
      SK_FAR_SetTooltip ( "The middle mouse button no longer toggles auto-run while moving; the key bound to "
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
      SK_FAR_SetTooltip ( "When a menu (such as the Shortcuts wheel) shows the mouse cursor, it appears "
                          "in the middle of the game window instead of the top-left corner." );
    Unavailable (has_cursor);

    ImGui::BeginDisabled (! has_podorder);
    if (ImGui::Checkbox ("Consistent Pod Program Selection", &settings.pod_order))
    {
      changed = true;
      settings.ini.pod_order->store (settings.pod_order);
    }
    ImGui::EndDisabled ();
    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ( "Right selects the next Pod program (A -> B -> C) in both the Shortcuts wheel and the "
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
      SK_FAR_SetTooltip ( "Holding a key or button in menus repeats it at the same speed at any frame rate, "
                          "so menus no longer need the 60 FPS limit." );
    Unavailable (has_repeat);

    ImGui::TreePop ();
  }

  if (changed)
    ApplySettings ();

  return changed;
}
