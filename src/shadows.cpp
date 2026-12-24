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
// NieR:Automata - sun shadows (part of the FAR plug-in)
//
//   Larger sun shadow targets and their viewports, how far the cascades reach, which
//     objects cast shadows, which cascade each pixel reads, multisampled shadow masks
//       without edge artifacts, and the Shadows settings in the control panel.
//

#include <SpecialK/stdafx.h>

#include "game.h"


// 2021+ code: the last sun shadow cascade reaches as far as the distance at +18h of the
//   shadow settings (+14h for the 2nd, the 1st halfway there, the 3rd halfway between the 2nd
//     and the last). FAR jumps from the game's code to a copy of it that sets all four from
//       factors in __FAR_ShadowSplits, which SK_FAR_SetShadowSplits works out every frame.
//
//  Each cascade covers several times the area of the one before it, so the shadows visibly
//    lose detail along the line where the next one starts (thin tree shadows ending at an
//      angle). The game's steps are uneven (15, 30, 95, 160 m in the city, 15, 30, 165, 300 m
//        in the fields: up to 5.5x), and making only the last cascade reach further would make
//          the last step much larger. So when it does, the 1st stays (it has the characters'
//            shadows) and the others are spaced evenly from it: 15, 48, 151, 480 m in the city
//              at 3x, or 15, 59, 234, 900 m in the fields, each step 3.2-3.9x. At 1x the
//                game's distances are kept.
//
//  The volumetric lighting marches to the last cascade's end too, and a longer march adds up more
//    light: a larger, stronger glow around the sun and more haze over everything. So the game's own
//      last distance is kept as well, and FAR's march ends where it would have (effects.cpp).
//
//  A 2-byte jmp over the code goes in first (written atomically), then, a frame later when no
//    thread can still be in the middle of it, the 14-byte jump to the copy, then a nop in place
//      of the 2-byte jmp. Called from SK_FAR_EndFrameEx until it is done (stage 2).

// Every frame: the factors for the copy, from the distances in the game's settings as the copy
//   last saw them (a frame late while they change, which they do over a few frames at most)
void
SK_FAR_SetShadowSplits (void)
{
  auto& splits = __FAR_ShadowSplits;

  const float scale = __FAR_ShadowDistanceScale;

  float first = 0.5f, second = 1.0f, third = 0.0f;

  volatile BYTE* pSettings = splits.pSettings;

  if (scale > 1.0f && pSettings != nullptr)
  {
    const float game_second = *reinterpret_cast <volatile float *> (pSettings + 0x14);
    const float game_last   = *reinterpret_cast <volatile float *> (pSettings + 0x18);

    // The 1st stays where the game has it (half the 2nd), the others an equal step further
    //   each, but none closer than the game has them
    if (game_second > 0.0f && game_last * scale > game_second)
    {
      const float step = cbrtf (game_last * scale / (0.5f * game_second));

      second = std::max (1.0f, 0.5f * step);
      third  =                 0.5f * step * step;
    }
  }

  splits.first  = first;
  splits.second = second;
  splits.third  = third;
  splits.last   = scale;
}

void
SK_FAR_InstallShadowDistance (void)
{
  BYTE* pCode = game_state.pShadowFarSplit;

  // movss [3rd's far],xmm0 at +21, movss [4th's far],xmm1 at +29; the code ends at +37
  static constexpr size_t code_len = 37;

  static BYTE* pCopy = nullptr;

  // As the code below has them
  static_assert (offsetof (far_shadow_splits_s, pSettings) == 0x10 &&
                 offsetof (far_shadow_splits_s, game_last) == 0x18);

  if (game_state.shadow_far_stage == 0)
  {
    auto target = [&](size_t disp_offset, size_t end_offset) -> uint64_t
    {
      int32_t disp = 0;
      memcpy (&disp, pCode + disp_offset, sizeof (disp));

      return reinterpret_cast <uint64_t> (pCode + end_offset + disp);
    };

    // The four distances are consecutive floats; the game stores the 1st and 2nd just before
    const uint64_t pThird  = target (25, 29);
    const uint64_t pFourth = target (33, 37);
    const uint64_t pFirst  = pThird - 8;
    const uint64_t pSecond = pThird - 4;
    const uint64_t pSplits = reinterpret_cast <uint64_t> (&__FAR_ShadowSplits);
    const uint64_t pBack   = reinterpret_cast <uint64_t> (pCode + code_len);

    if (pFourth != pThird + 4)
    {
      game_state.pShadowFarSplit = nullptr;
      return;
    }

    pCopy =
      static_cast <BYTE *> (VirtualAlloc (nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));

    if (pCopy == nullptr)
    {
      game_state.pShadowFarSplit = nullptr;
      return;
    }

    BYTE* p = pCopy;

    auto emit   = [&](std::initializer_list <BYTE> bytes) { for (BYTE b : bytes) *p++ = b; };
    auto emit64 = [&](uint64_t v)                         { memcpy (p, &v, 8); p += 8; };

    // The game's code up to the 3rd cascade's store: rcx = the shadow settings, xmm1 = last
    //   cascade's distance, xmm0 = the game's 3rd, halfway between it and the 2nd's (xmm2)
    memcpy (p, pCode, 21); p += 21;

    // xmm0, xmm1 and xmm2 are all overwritten after the code before being read, and rax is
    emit ({ 0x48, 0xB8 }); emit64 (pSplits);       // mov    rax,&__FAR_ShadowSplits
    emit ({ 0x48, 0x89, 0x48, 0x10 });             // mov    [rax+10h],rcx    (pSettings)
    emit ({ 0xF3, 0x0F, 0x11, 0x48, 0x18 });       // movss  [rax+18h],xmm1   (game_last)
    emit ({ 0xF3, 0x0F, 0x59, 0x48, 0x0C });       // mulss  xmm1,[rax+0Ch]   (last)
    emit ({ 0xF3, 0x0F, 0x59, 0x50, 0x08 });       // mulss  xmm2,[rax+8]     (third)
    emit ({ 0xF3, 0x0F, 0x5F, 0xC2 });             // maxss  xmm0,xmm2
    emit ({ 0xF3, 0x0F, 0x10, 0x51, 0x14 });       // movss  xmm2,[rcx+14h]   (the game's 2nd)
    emit ({ 0xF3, 0x0F, 0x59, 0x50, 0x04 });       // mulss  xmm2,[rax+4]     (second)
    emit ({ 0x48, 0xB8 }); emit64 (pSecond);       // mov    rax,2nd's far
    emit ({ 0xF3, 0x0F, 0x11, 0x10 });             // movss  [rax],xmm2
    emit ({ 0x48, 0xB8 }); emit64 (pSplits);       // mov    rax,&__FAR_ShadowSplits
    emit ({ 0xF3, 0x0F, 0x10, 0x51, 0x14 });       // movss  xmm2,[rcx+14h]
    emit ({ 0xF3, 0x0F, 0x59, 0x10 });             // mulss  xmm2,[rax]       (first)
    emit ({ 0x48, 0xB8 }); emit64 (pFirst);        // mov    rax,1st's far
    emit ({ 0xF3, 0x0F, 0x11, 0x10 });             // movss  [rax],xmm2
    emit ({ 0x48, 0xB8 }); emit64 (pThird);        // mov    rax,3rd's far
    emit ({ 0xF3, 0x0F, 0x11, 0x00 });             // movss  [rax],xmm0
    emit ({ 0x48, 0xB8 }); emit64 (pFourth);       // mov    rax,4th's far
    emit ({ 0xF3, 0x0F, 0x11, 0x08 });             // movss  [rax],xmm1
    emit ({ 0xFF, 0x25, 0, 0, 0, 0 });             // jmp    [back]
    emit64 (pBack);

    DWORD dwOldProt = 0;

    VirtualProtect (pCopy, 4096, PAGE_EXECUTE_READ, &dwOldProt);
    FlushInstructionCache (GetCurrentProcess (), pCopy, 4096);

    if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
    {
      game_state.pShadowFarSplit = nullptr;
      return;
    }

    // jmp +35 (to the end of the code): the distances keep last frame's values meanwhile
    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), static_cast <SHORT> (0x23EB));
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);

    game_state.shadow_far_stage = 1;
  }

  else if (game_state.shadow_far_stage == 1)
  {
    DWORD dwOldProt = 0;

    if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
      return;

    BYTE jump [14] = { 0xFF, 0x25, 0, 0, 0, 0 };
    const uint64_t dest = reinterpret_cast <uint64_t> (pCopy);
    memcpy (jump + 6, &dest, 8);

    memcpy (pCode + 2, jump, sizeof (jump));
    FlushInstructionCache (GetCurrentProcess (), pCode, code_len);

    // 2-byte nop, then the jump
    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), static_cast <SHORT> (0x9066));
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);

    game_state.shadow_far_stage = 2;

    dll_log->Log ( L"[ FARState ]  Sun shadow distance code at %08zX now jumps to %p",
                     reinterpret_cast <uintptr_t> (pCode) - game_state.uiBaseAddr, pCopy );
  }
}

// Memory within reach of a 32-bit relative jump from pNear (+/- 2 GiB)
BYTE*
SK_FAR_AllocNear (BYTE* pNear, size_t size)
{
  SYSTEM_INFO          si = { };
  GetSystemInfo      (&si);

  const uintptr_t gran = si.dwAllocationGranularity;
  const uintptr_t base = reinterpret_cast <uintptr_t> (pNear) & ~(gran - 1);

  for (uintptr_t dist = gran; dist < 0x7FF00000; dist += gran)
  {
    for (const uintptr_t addr : { dist < base ? base - dist : 0, base + dist })
    {
      if (addr < 0x10000)
        continue;

      void* p =
        VirtualAlloc ( reinterpret_cast <void *> (addr), size,
                         MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE );

      if (p != nullptr)
        return static_cast <BYTE *> (p);
    }
  }

  return nullptr;
}

// 2021+ code: the game skips sun shadow casters whose object has +80h set, which its material
//   decides. FAR jumps from the check to a copy of it that also reads __FAR_ShadowCasters:
//     0: skip them (the game), 1: skip them unless their model is map geometry (MapInstance,
//       type 90001h at [[model+20h]+5B8h], rdi = model), 2: skip none.
//
//  The check is 9 bytes, cmp dword [rsi+80h],0 | jne skip; FAR writes a 2-byte jmp past it first
//    (written atomically, the casters all draw for that frame), then, a frame later when no
//      thread can still be in the middle of it, the rest of a 5-byte jump to the copy and nops,
//        then the jump's first 2 bytes. Called from SK_FAR_EndFrameEx until it is done (stage 2).
void
SK_FAR_InstallShadowCasters (void)
{
  BYTE* pCode = game_state.pShadowNoCast;

  static constexpr size_t code_len = 9;

  static BYTE* pCopy = nullptr;

  if (game_state.shadow_nocast_stage == 0)
  {
    const uint64_t pCont = reinterpret_cast <uint64_t> (pCode + code_len);
    const uint64_t pSkip = reinterpret_cast <uint64_t> (pCode + code_len) +
                             static_cast <int8_t> (pCode [8]);
    const uint64_t pMode = reinterpret_cast <uint64_t> (&__FAR_ShadowCasters);

    pCopy = SK_FAR_AllocNear (pCode, 4096);

    if (pCopy == nullptr)
    {
      game_state.pShadowNoCast = nullptr;
      return;
    }

    BYTE* p = pCopy;

    auto emit   = [&](std::initializer_list <BYTE> bytes) { for (BYTE b : bytes) *p++ = b; };
    auto emit64 = [&](uint64_t v)                         { memcpy (p, &v, 8); p += 8; };
    auto jcc8   = [&](BYTE op) -> BYTE*                   { *p++ = op; *p++ = 0; return p - 1; };
    auto bind8  = [&](BYTE* rel)                          { *rel = static_cast <BYTE> (p - (rel + 1)); };

    emit ({ 0x83, 0xBE, 0x80, 0x00, 0x00, 0x00, 0x00 });   // cmp  dword [rsi+80h],0
    BYTE* toCont      = jcc8 (0x74);                       // je   cont
    emit ({ 0x50 });                                       // push rax  (holds a result the
                                                           //            game's skip returns)
    emit ({ 0x48, 0xB8 }); emit64 (pMode);                 // mov  rax,&__FAR_ShadowCasters
    emit ({ 0x8B, 0x00 });                                 // mov  eax,[rax]
    emit ({ 0x83, 0xF8, 0x02 });                           // cmp  eax,2
    BYTE* toPopCont   = jcc8 (0x74);                       // je   pop_cont
    emit ({ 0x83, 0xF8, 0x01 });                           // cmp  eax,1
    BYTE* toPopSkip   = jcc8 (0x75);                       // jne  pop_skip
    emit ({ 0x48, 0x8B, 0x47, 0x20 });                     // mov  rax,[rdi+20h]
    emit ({ 0x81, 0xB8, 0xB8, 0x05, 0x00, 0x00,
            0x01, 0x00, 0x09, 0x00 });                     // cmp  dword [rax+5B8h],90001h
    BYTE* toPopSkip2  = jcc8 (0x75);                       // jne  pop_skip
    bind8 (toPopCont);                                     // pop_cont:
    emit ({ 0x58 });                                       // pop  rax
    bind8 (toCont);                                        // cont:
    emit ({ 0xFF, 0x25, 0, 0, 0, 0 }); emit64 (pCont);     // jmp  [past the check]
    bind8 (toPopSkip); bind8 (toPopSkip2);                 // pop_skip:
    emit ({ 0x58 });                                       // pop  rax
    emit ({ 0xFF, 0x25, 0, 0, 0, 0 }); emit64 (pSkip);     // jmp  [the game's skip]

    DWORD dwOldProt = 0;

    VirtualProtect (pCopy, 4096, PAGE_EXECUTE_READ, &dwOldProt);
    FlushInstructionCache (GetCurrentProcess (), pCopy, 4096);

    if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
    {
      game_state.pShadowNoCast = nullptr;
      return;
    }

    // jmp +7 (past the check)
    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), static_cast <SHORT> (0x07EB));
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);

    game_state.shadow_nocast_stage = 1;
  }

  else if (game_state.shadow_nocast_stage == 1)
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

    game_state.shadow_nocast_stage = 2;

    dll_log->Log ( L"[ FARState ]  Sun shadow caster check at %08zX now jumps to %p",
                     reinterpret_cast <uintptr_t> (pCode) - game_state.uiBaseAddr, pCopy );
  }
}


// 2021+ code: every cascade has a shadow map of the same size, so one that ends closer has
//   sharper shadows. The 1st (the characters') ends 5-15 m from the camera and the 3rd 50-150 m,
//     so beyond the 1st shadows soon soften. Unless the game picks the cascades with its own
//       casters (FAR_ShadowCascades_Game), FAR can end the 1st at __FAR_ShadowNearDistance, and
//         the 3rd a third past __FAR_ShadowSharpDistance (picked by distance, the mask fades it
//           into the last over that third) and at least 4x as far as the 1st, and the 2nd halfway
//             (by ratio) from the 1st to the 3rd; the last stays as it is.
//
//  The game sets the distances on one of four paths, then copies them for the frame with
//    movups xmm1,[1st's far] | movups [rsi+174h],xmm1 (14 bytes). FAR jumps from there to code
//      that first keeps the game's (far_shadow_game), writes those of __FAR_ShadowFars that are
//        set over them, then has each cascade end at least 1% past the one before. It also takes
//          the game's last distance as Sun Shadow Distance's code kept it, if the game went through
//            that this time (far_shadow_game_last). It is installed like the others: a 2-byte jmp
//              over both moves first (the frame keeps last frame's distances), then a frame later
//                the 14-byte jump, its first two bytes last.
//
//  Two cascades must never end at the same distance: for the one between, the game counts
//    (far - near) / step-length sun shaft steps, 0, and the steps' length is then 0 / 0, a NaN.
//      FAR's distances came from the game's 1st as it was in the table the frame before, FAR's
//        own if it set one; from Finest 10 m to Game Default (Sharp 30 m) that kept a 2nd at
//          sqrt (10 * 40) = 20 m for a frame, where the game's 1st also ends in the Forest
//            Castle, and the sun shafts' march never ended (a GPU reset, 2026-12-15).

// The game's distances this frame, before FAR's: written by the code above (the game's thread)
static volatile float far_shadow_game [4] = { };

// The last one without Sun Shadow Distance's factor (0: the game took a path without it)
static volatile float far_shadow_game_last = 0.0f;

// Each cascade ends at least this far past the one before (the code above)
static const    float far_shadow_apart    = 1.01f;

static bool SK_FAR_GetShadowView (float& near_m, float& far_m); // the mask's distances, counted
       bool SK_FAR_ShadowCameraMoves (void);
extern volatile bool far_shadow_camera_moves;                    // for the game's threads

// The view's range for the cascades fitted to it (__FAR_ShadowAuto), in quarter octaves. It
//   reaches further at once when the view does (its far end would otherwise fade into the last
//     cascade, which is far coarser); any other change waits until the view has stayed at least
//       half an octave off for half a second while the camera moves, or for two seconds while it
//         is still, so that the cascades are not drawn at a new scale every frame. Kept while
//           nothing is counted (all sky, or no sun shadows drawn).
static bool
SK_FAR_GetShadowFit (float& fit_near, float& fit_far)
{
  static float   held_near = 0.0f, held_far = 0.0f;
  static int64_t near_off  = 0,    far_off  = 0;     // since when the view has been off

  float near_m = 0.0f,
        far_m  = 0.0f;

  if (SK_FAR_GetShadowView (near_m, far_m))
  {
    // The 3rd fades into the last over the last quarter of its distance: a third further
    const float want_far  = exp2f (ceilf  (log2f (far_m * 4.0f / 3.0f)    * 4.0f) / 4.0f);
    const float want_near = exp2f (floorf (log2f (std::max (near_m, 1.0f)) * 4.0f) / 4.0f);

    const int64_t now   = SK_QueryPerf ().QuadPart;
    const int64_t delay = SK_FAR_ShadowCameraMoves () ? SK_PerfFreq / 2 : SK_PerfFreq * 2;

    auto settle = [&](float& held, float want, int64_t& off, bool further_at_once)
    {
      if (held == 0.0f || (further_at_once && want > held * 1.01f))
      {
        held = want;
        off  = 0;
        return;
      }

      if (want < held * 1.41f && want > held / 1.41f)
      {
        off = 0;
        return;
      }

      if (off == 0)
        off = now;

      else if (now - off >= delay)
      {
        held = want;
        off  = 0;
      }
    };

    settle (held_far,  want_far,  far_off,  true);
    settle (held_near, want_near, near_off, false);
  }

  fit_near = held_near;
  fit_far  = held_far;

  return held_far > 0.0f && held_near > 0.0f;
}

// Every frame: the distances for that code, from the 1st and last as the game set them last
//   frame (they change only with the area or the settings)
void
SK_FAR_SetShadowSharp (void)
{
  // The game's own, as that code kept them; before it runs, the table holds only the game's
  const volatile float* pFar = (far_shadow_game [3] > 0.0f) ? far_shadow_game
                                                            : game_state.pShadowFars;

  float fars [3] = { };

  const bool sharp = __FAR_ShadowSharpDistance > 0;
  const bool near_ = __FAR_ShadowNearDistance  > 0;

  // Fitted to the view, once it has been counted (until then as Sharp Sun Shadows Up To)
  float      fit_near = 0.0f,
             fit_far  = 0.0f;
  const bool fit      = __FAR_ShadowAuto && SK_FAR_GetShadowFit (fit_near, fit_far);

  if (__FAR_ShadowAuto)
    far_shadow_camera_moves = SK_FAR_ShadowCameraMoves ();

  if ( pFar != nullptr && (sharp || near_ || fit) &&
       SK_FAR_ShadowCascadesUsed () != FAR_ShadowCascades_Game )
  {
    const float last  = pFar [3];

    // Each cascade covers the same ratio of distances, so that its texels cover about as many
    //   pixels at its near end as the others' do: on screen they are then equally sharp.  Either
    //     the 1st-3rd share the view from its nearest to where it ends (the last left out), or,
    //       where the view reaches far enough that that ratio would be larger, all four share it
    //         up to the last's end (the Sun Shadow Distance); the two meet where both give the
    //           same.  The 1st reaches at least 4 m, for the characters' own shadows, and at most
    //             Finest Sun Shadows Up To (the game's 1st without it); the 2nd and 3rd then share
    //               the rest the same way.
    if (fit && pFar [0] > 0.0f && last > 0.0f)
    {
      const float cap   = std::min (near_ ? static_cast <float> (__FAR_ShadowNearDistance)
                                          : pFar [0], last / 8.0f);
      const float reach = std::min (fit_far, last);
      const float ratio = std::min (cbrtf (reach / fit_near), sqrtf (sqrtf (last / fit_near)));
      const float first = std::clamp (fit_near * ratio, std::min (4.0f, cap), cap);
      const float step  = std::min (sqrtf (reach / first), cbrtf (last / first));
      const float third = std::clamp (first * step * step, 2.0f * first, 0.5f * last);

      if (first > 0.0f && last > 4.0f * first)
      {
        fars [0] = first;
        fars [1] = sqrtf (first * third);
        fars [2] = third;
      }

      for ( int i = 0 ; i < 3 ; ++i )
        __FAR_ShadowFars [i] = fars [i];

      return;
    }

    // FAR's 1st, with room for the others (its own is then in pFar [0])
    const float first = near_ ? std::min (static_cast <float> (__FAR_ShadowNearDistance), last / 8.0f)
                              : pFar [0];

    if (first > 0.0f && last > 4.0f * first)
    {
      float third = sharp ? static_cast <float> (__FAR_ShadowSharpDistance) * 4.0f / 3.0f : 0.0f;

      if (near_)
        third = std::max (third, 4.0f * first);

      // Between the 1st and the last, with room for the 2nd and for the fade
      third = std::clamp (third, 2.0f * first, 0.5f * last);

      fars [0] = near_ ? first : 0.0f;
      fars [1] = sqrtf (first * third);
      fars [2] = third;
    }
  }

  for ( int i = 0 ; i < 3 ; ++i )
    __FAR_ShadowFars [i] = fars [i];
}

// How far the last cascade would reach without Sun Shadow Distance (0: as far as it does)
float
SK_FAR_GameShadowReach (void)
{
  const float game = far_shadow_game_last,
              last = far_shadow_game [3];

  return (game_state.shadow_sharp_stage == 2 && game > 0.0f && game < last) ? game : 0.0f;
}

void
SK_FAR_InstallShadowSharp (void)
{
  BYTE* pCode = game_state.pShadowFarCopy;

  static constexpr size_t code_len = 14;

  static BYTE* pCopy = nullptr;

  if (game_state.shadow_sharp_stage == 0)
  {
    const uint64_t pFar   = reinterpret_cast <uint64_t> (game_state.pShadowFars);
    const uint64_t pFARs  = reinterpret_cast <uint64_t> (&__FAR_ShadowFars [0]);
    const uint64_t pGame  = reinterpret_cast <uint64_t> (&far_shadow_game [0]);
    const uint64_t pApart = reinterpret_cast <uint64_t> (&far_shadow_apart);
    const uint64_t pKept  = reinterpret_cast <uint64_t> (&__FAR_ShadowSplits.game_last);
    const uint64_t pLast  = reinterpret_cast <uint64_t> (&far_shadow_game_last);
    const uint64_t pBack  = reinterpret_cast <uint64_t> (pCode + code_len);

    pCopy =
      static_cast <BYTE *> (VirtualAlloc (nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));

    if (pCopy == nullptr)
    {
      game_state.pShadowFarCopy = nullptr;
      return;
    }

    BYTE* p = pCopy;

    auto emit   = [&](std::initializer_list <BYTE> bytes) { for (BYTE b : bytes) *p++ = b; };
    auto emit64 = [&](uint64_t v)                         { memcpy (p, &v, 8); p += 8; };

    // rax, xmm0 and xmm2 are overwritten after the code before being read (a call follows);
    //   xmm1 ends as the game's code leaves it, and no flags change
    emit ({ 0x48, 0xB8 }); emit64 (pKept);         // mov    rax,&__FAR_ShadowSplits.game_last
    emit ({ 0xF3, 0x0F, 0x10, 0x00 });             // movss  xmm0,[rax]
    emit ({ 0x0F, 0x57, 0xD2 });                   // xorps  xmm2,xmm2
    emit ({ 0xF3, 0x0F, 0x11, 0x10 });             // movss  [rax],xmm2       (taken)
    emit ({ 0x48, 0xB8 }); emit64 (pLast);         // mov    rax,&far_shadow_game_last
    emit ({ 0xF3, 0x0F, 0x11, 0x00 });             // movss  [rax],xmm0
    emit ({ 0x48, 0xB8 }); emit64 (pFARs);         // mov    rax,&__FAR_ShadowFars
    emit ({ 0x0F, 0x10, 0x00 });                   // movups xmm0,[rax]       (FAR's, 0: the game's)
    emit ({ 0x48, 0xB8 }); emit64 (pFar);          // mov    rax,1st's far
    emit ({ 0x0F, 0x10, 0x08 });                   // movups xmm1,[rax]       (the game's)
    emit ({ 0x48, 0xB8 }); emit64 (pGame);         // mov    rax,&far_shadow_game
    emit ({ 0x0F, 0x11, 0x08 });                   // movups [rax],xmm1       (kept for FAR's)
    emit ({ 0x48, 0xB8 }); emit64 (pFar);          // mov    rax,1st's far
    emit ({ 0x0F, 0x57, 0xD2 });                   // xorps  xmm2,xmm2
    emit ({ 0x0F, 0xC2, 0xD0, 0x01 });             // cmpltps xmm2,xmm0       (FAR's set: all ones)
    emit ({ 0x0F, 0x54, 0xC2 });                   // andps  xmm0,xmm2
    emit ({ 0x0F, 0x55, 0xD1 });                   // andnps xmm2,xmm1
    emit ({ 0x0F, 0x56, 0xD0 });                   // orps   xmm2,xmm0        (FAR's, else the game's)
    emit ({ 0x0F, 0x11, 0x10 });                   // movups [rax],xmm2
    emit ({ 0x48, 0xB8 }); emit64 (pApart);        // mov    rax,&far_shadow_apart
    emit ({ 0xF3, 0x0F, 0x10, 0x10 });             // movss  xmm2,[rax]       (1.01)
    emit ({ 0x48, 0xB8 }); emit64 (pFar);          // mov    rax,1st's far
    emit ({ 0xF3, 0x0F, 0x10, 0x00 });             // movss  xmm0,[rax]
    emit ({ 0xF3, 0x0F, 0x59, 0xC2 });             // mulss  xmm0,xmm2
    emit ({ 0xF3, 0x0F, 0x5F, 0x40, 0x04 });       // maxss  xmm0,[rax+4]     (2nd: 1% past the 1st)
    emit ({ 0xF3, 0x0F, 0x11, 0x40, 0x04 });       // movss  [rax+4],xmm0
    emit ({ 0xF3, 0x0F, 0x59, 0xC2 });             // mulss  xmm0,xmm2
    emit ({ 0xF3, 0x0F, 0x5F, 0x40, 0x08 });       // maxss  xmm0,[rax+8]     (3rd)
    emit ({ 0xF3, 0x0F, 0x11, 0x40, 0x08 });       // movss  [rax+8],xmm0
    emit ({ 0xF3, 0x0F, 0x59, 0xC2 });             // mulss  xmm0,xmm2
    emit ({ 0xF3, 0x0F, 0x5F, 0x40, 0x0C });       // maxss  xmm0,[rax+0Ch]   (last)
    emit ({ 0xF3, 0x0F, 0x11, 0x40, 0x0C });       // movss  [rax+0Ch],xmm0
    emit ({ 0x0F, 0x10, 0x08 });                   // movups xmm1,[rax]       (the game's two moves)
    emit ({ 0x0F, 0x11, 0x8E, 0x74, 0x01, 0x00, 0x00 }); // movups [rsi+174h],xmm1
    emit ({ 0xFF, 0x25, 0, 0, 0, 0 });             // jmp    [back]
    emit64 (pBack);

    DWORD dwOldProt = 0;

    VirtualProtect (pCopy, 4096, PAGE_EXECUTE_READ, &dwOldProt);
    FlushInstructionCache (GetCurrentProcess (), pCopy, 4096);

    if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
    {
      game_state.pShadowFarCopy = nullptr;
      return;
    }

    // jmp +12 (past both moves): the game keeps last frame's distances meanwhile
    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), static_cast <SHORT> (0x0CEB));
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);

    game_state.shadow_sharp_stage = 1;
  }

  else if (game_state.shadow_sharp_stage == 1)
  {
    DWORD dwOldProt = 0;

    if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
      return;

    BYTE jump [code_len] = { 0xFF, 0x25, 0, 0, 0, 0 };
    const uint64_t dest = reinterpret_cast <uint64_t> (pCopy);
    memcpy (jump + 6, &dest, 8);

    memcpy (pCode + 2, jump + 2, code_len - 2);
    FlushInstructionCache (GetCurrentProcess (), pCode, code_len);

    SHORT head = 0;
    memcpy (&head, jump, sizeof (head));

    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), head);
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);

    game_state.shadow_sharp_stage = 2;

    dll_log->Log ( L"[ FARState ]  Sun shadow distances copy at %08zX now jumps to %p",
                     reinterpret_cast <uintptr_t> (pCode) - game_state.uiBaseAddr, pCopy );
  }
}

// 2021+ code: the game sizes each sun shadow cascade by the diagonal of the view at the
//   cascade's far distance, so the sizes follow the field of view. When the camera zooms
//     (entering some rooms it widens from 35 to 50 degrees, and every cascade by half),
//       every cascade is drawn at a new scale each frame and fine shadows (a tree's leaves)
//         shimmer. FAR holds each cascade's size: it grows in steps, to a quarter larger than
//           needed, and shrinks in steps of a fifth, so a zoom rescales the shadows a few times
//             while the camera moves, not every frame. It goes back to the game's size (0.3%
//               larger) once the size needed has stayed put for a quarter of a second, and only
//                 while the camera moves too, so that the change is lost in the motion as the
//                   zoom's own steps are (in a still picture the shadows would visibly jump).
//                     A change by more than a tenth in one frame (a cut) is taken as it is.
//
//  The size is a call (the diagonal's length) followed by movaps xmm6,xmm0. FAR's jump
//    replaces the 5-byte call alone, in one 8-byte locked write, so a thread that is about to
//      call, in the game's function or back from it finds either code whole. The copy calls
//        the game's function and leaves the size to use in xmm0 for the movaps.
//
//  Called from SK_FAR_EndFrameEx every frame: installs the jump once the setting is on, and
//    settles the sizes back to the game's, all in the same frame.
namespace
{
  struct far_shadow_hold_s
  {
    float held   [4]; // +00h: each cascade's size, 0: none yet
    float needed [4]; // +10h: the game's, the last time it was drawn
    DWORD enabled;    // +20h: __FAR_ShadowSteady
    float slack;      // +24h: a size this much larger than the held one still uses it
                      //         (the game's rounding as the camera moves)
    float grow;       // +28h: a held size grows to this much more than needed
    float cut;        // +2Ch: a change by more than this in one frame is taken as it is
    float shrink;     // +30h: a held size shrinks once needed is less than this much of it
    float over;       // +34h: to this much more than needed
  };

  far_shadow_hold_s* far_shadow_hold = nullptr;
}

// Whether the camera moves: it turns faster than 8 degrees or moves faster than half a metre a
//   second, for a tenth of a second (worked out once a frame). Without the camera: always.
bool
SK_FAR_ShadowCameraMoves (void)
{
  static ULONG64 frame       = 0;
  static bool    moves       = true;
  static int64_t cam_at      = 0;
  static int64_t cam_moving  = 0; // since when, 0: still
  static float   cam_pos [3] = { };
  static float   cam_dir [3] = { };

  const ULONG64 now_frame = SK_GetFramesDrawn ();

  if (now_frame == frame && cam_at != 0)
    return moves;

  frame = now_frame;
  moves = true;

  if (far_cam.pCamera == nullptr || far_cam.pLook == nullptr)
    return moves;

  const int64_t now = SK_QueryPerf ().QuadPart;

  const float* pos  = *far_cam.pCamera;
  const float* look = *far_cam.pLook;

  float dir [3] = { look [0] - pos [0], look [1] - pos [1], look [2] - pos [2] };

  const float len =
    sqrtf (dir [0] * dir [0] + dir [1] * dir [1] + dir [2] * dir [2]);

  if (len > 0.001f)
  {
    for ( float& d : dir )
      d /= len;
  }

  const double dt =
    static_cast <double> (now - cam_at) / static_cast <double> (SK_PerfFreq);

  bool fast = false;

  if (cam_at != 0 && dt > 0.0 && dt < 0.25)
  {
    const float dx = pos [0] - cam_pos [0],
                dy = pos [1] - cam_pos [1],
                dz = pos [2] - cam_pos [2];

    const float cosine =
      std::clamp (dir [0] * cam_dir [0] + dir [1] * cam_dir [1] + dir [2] * cam_dir [2], -1.0f, 1.0f);

    const double move = sqrt (dx * dx + dy * dy + dz * dz);
    const double turn = acos (cosine) * (180.0 / 3.14159265358979);

    fast = (move / dt > 0.5) || (turn / dt > 8.0);
  }

  if (! fast)
    cam_moving = 0;
  else if (cam_moving == 0)
    cam_moving = now;

  memcpy (cam_pos, pos, sizeof (cam_pos));
  memcpy (cam_dir, dir, sizeof (cam_dir));

  cam_at = now;
  moves  = cam_moving != 0 && now - cam_moving >= SK_PerfFreq / 10;

  return moves;
}

void
SK_FAR_HoldShadowSizes (void)
{
  BYTE* pCode = game_state.pShadowSizeCall;

  if (game_state.shadow_hold_stage == 0)
  {
    if (! __FAR_ShadowSteady)
      return;

    // The 8 bytes written at once must not cross a cache line
    if ((reinterpret_cast <uintptr_t> (pCode) & 63) > 56 || pCode [0] != 0xE8)
    {
      game_state.pShadowSizeCall = nullptr;
      return;
    }

    int32_t rel = 0;
    memcpy (&rel, pCode + 1, sizeof (rel));

    const uint64_t pLength = reinterpret_cast <uint64_t> (pCode + 5 + rel);
    const uint64_t pBack   = reinterpret_cast <uint64_t> (pCode + 5);

    // The sizes in the first page (read and written), the code in the second
    BYTE* pPages = SK_FAR_AllocNear (pCode, 8192);

    if (pPages == nullptr)
    {
      game_state.pShadowSizeCall = nullptr;
      return;
    }

    auto* hold = reinterpret_cast <far_shadow_hold_s *> (pPages);

    hold->enabled = 1;
    hold->slack   = 1.002f;
    hold->grow    = 1.25f;
    hold->cut     = 1.1f;
    hold->shrink  = 0.99f / 1.25f;
    hold->over    = 1.01f;

    BYTE* const pCopy = pPages + 4096;
    BYTE*       p     = pCopy;

    auto emit   = [&](std::initializer_list <BYTE> bytes) { for (BYTE b : bytes) *p++ = b; };
    auto emit64 = [&](uint64_t v)                         { memcpy (p, &v, 8); p += 8; };
    auto jcc8   = [&](BYTE op) -> BYTE*                   { *p++ = op; *p++ = 0; return p - 1; };
    auto bind8  = [&](BYTE* rel8)                         { *rel8 = static_cast <BYTE> (p - (rel8 + 1)); };
    // RIP-relative disp32 to the sizes; trailing = bytes of immediate after it
    auto rip    = [&](const void* target, int trailing = 0)
    {
      const int32_t disp =
        static_cast <int32_t> ( reinterpret_cast <intptr_t> (target) -
                               (reinterpret_cast <intptr_t> (p) + 4 + trailing) );
      memcpy (p, &disp, 4); p += 4;
    };

    // rax, xmm1 and xmm2 are free (the game's code expects a call to change them), r14 is
    //   the cascade (0-3), and xmm0 ends as the size, in all four lanes as the game's
    emit ({ 0x48, 0xB8 }); emit64 (pLength);                 // mov    rax,the game's length
    emit ({ 0xFF, 0xD0 });                                   // call   rax                (xmm0 = needed)
    emit ({ 0x83, 0x3D }); rip (&hold->enabled, 1);          // cmp    dword [enabled],0
                           emit ({ 0x00 });
    BYTE* toDone  = jcc8 (0x74);                             // je     done
    emit ({ 0x41, 0x83, 0xFE, 0x03 });                       // cmp    r14d,3
    BYTE* toDone2 = jcc8 (0x77);                             // ja     done
    emit ({ 0x48, 0x8D, 0x05 }); rip (hold);                 // lea    rax,[held]
    emit ({ 0xF3, 0x42, 0x0F, 0x10, 0x4C, 0xB0, 0x10 });     // movss  xmm1,[rax+r14*4+10h] (last needed)
    emit ({ 0xF3, 0x42, 0x0F, 0x11, 0x44, 0xB0, 0x10 });     // movss  [rax+r14*4+10h],xmm0
    emit ({ 0x0F, 0x28, 0xD0 });                             // movaps xmm2,xmm0
    emit ({ 0xF3, 0x0F, 0x59, 0x15 }); rip (&hold->cut);     // mulss  xmm2,[cut]
    emit ({ 0x0F, 0x2F, 0xCA });                             // comiss xmm1,xmm2
    BYTE* toSet   = jcc8 (0x77);                             // ja     set    (shrank at once)
    emit ({ 0xF3, 0x0F, 0x59, 0x0D }); rip (&hold->cut);     // mulss  xmm1,[cut]
    emit ({ 0x0F, 0x2F, 0xC1 });                             // comiss xmm0,xmm1
    BYTE* toSet2  = jcc8 (0x77);                             // ja     set    (grew at once, or the first)
    emit ({ 0xF3, 0x42, 0x0F, 0x10, 0x0C, 0xB0 });           // movss  xmm1,[rax+r14*4]     (held)
    emit ({ 0x0F, 0x28, 0xD1 });                             // movaps xmm2,xmm1
    emit ({ 0xF3, 0x0F, 0x59, 0x15 }); rip (&hold->slack);   // mulss  xmm2,[slack]
    emit ({ 0x0F, 0x2F, 0xC2 });                             // comiss xmm0,xmm2
    BYTE* toShrink = jcc8 (0x76);                            // jbe    shrink (it fits, or NaN)
    emit ({ 0xF3, 0x0F, 0x59, 0x05 }); rip (&hold->grow);    // mulss  xmm0,[grow]
    BYTE* toSet3  = jcc8 (0xEB);                             // jmp    set
    bind8 (toShrink);                                        // shrink:
    emit ({ 0xF3, 0x0F, 0x59, 0x0D }); rip (&hold->shrink);  // mulss  xmm1,[shrink]
    emit ({ 0x0F, 0x2F, 0xC8 });                             // comiss xmm1,xmm0
    BYTE* toKeep  = jcc8 (0x76);                             // jbe    keep   (needed is close, or NaN)
    emit ({ 0xF3, 0x0F, 0x59, 0x05 }); rip (&hold->over);    // mulss  xmm0,[over]
    bind8 (toSet); bind8 (toSet2); bind8 (toSet3);           // set:
    emit ({ 0xF3, 0x42, 0x0F, 0x11, 0x04, 0xB0 });           // movss  [rax+r14*4],xmm0
    bind8 (toKeep);                                          // keep:
    emit ({ 0xF3, 0x42, 0x0F, 0x10, 0x04, 0xB0 });           // movss  xmm0,[rax+r14*4]
    emit ({ 0x0F, 0xC6, 0xC0, 0x00 });                       // shufps xmm0,xmm0,0
    bind8 (toDone); bind8 (toDone2);                         // done:
    emit ({ 0xFF, 0x25, 0, 0, 0, 0 }); emit64 (pBack);       // jmp    [movaps xmm6,xmm0]

    DWORD dwOldProt = 0;

    VirtualProtect (pCopy, 4096, PAGE_EXECUTE_READ, &dwOldProt);
    FlushInstructionCache (GetCurrentProcess (), pCopy, 4096);

    if (! VirtualProtect (pCode, 8, PAGE_EXECUTE_READWRITE, &dwOldProt))
    {
      game_state.pShadowSizeCall = nullptr;
      return;
    }

    // jmp rel32 to the copy in place of the call, the 3 bytes after it (movaps) unchanged
    LONG64 before = 0;
    memcpy (&before, pCode, sizeof (before));

    BYTE jump [8] = { };
    memcpy (jump, &before, sizeof (jump));

    const int32_t rel_copy =
      static_cast <int32_t> (reinterpret_cast <intptr_t> (pCopy) -
                             reinterpret_cast <intptr_t> (pCode + 5));

    jump [0] = 0xE9;
    memcpy (jump + 1, &rel_copy, sizeof (rel_copy));

    LONG64 after = 0;
    memcpy (&after, jump, sizeof (after));

    InterlockedCompareExchange64 (reinterpret_cast <volatile LONG64 *> (pCode), after, before);
    FlushInstructionCache (GetCurrentProcess (), pCode, 8);

    VirtualProtect (pCode, 8, dwOldProt, &dwOldProt);

    far_shadow_hold              = hold;
    game_state.shadow_hold_stage = 2;

    dll_log->Log ( L"[ FARState ]  Sun shadow cascade size at %08zX now jumps to %p (sizes at %p)",
                     reinterpret_cast <uintptr_t> (pCode) - game_state.uiBaseAddr, pCopy, hold );
  }

  far_shadow_hold_s* hold = far_shadow_hold;

  if (game_state.shadow_hold_stage != 2 || hold == nullptr)
    return;

  hold->enabled = __FAR_ShadowSteady ? 1 : 0;

  const int64_t now = SK_QueryPerf ().QuadPart;

  // Without the camera: as soon as the zoom stops
  const bool camera_moves = SK_FAR_ShadowCameraMoves ();

  // The size each cascade needed when it last moved, and when
  static float   moved_to [4] = { };
  static int64_t moved_at [4] = { };

  bool still = true; // The sizes needed have stayed put for a quarter of a second

  for ( int c = 0 ; c < 4 ; ++c )
  {
    if (! __FAR_ShadowSteady)
    {
      hold->held   [c] = 0.0f;
      hold->needed [c] = 0.0f;
      moved_to     [c] = 0.0f;
      continue;
    }

    const float needed = hold->needed [c];

    if (! (needed > 0.0f))
      continue;

    if (fabsf (needed - moved_to [c]) > moved_to [c] * 0.0005f)
    {
      moved_to [c] = needed;
      moved_at [c] = now;
    }

    if (now - moved_at [c] < SK_PerfFreq / 4)
      still = false;
  }

  if ((! __FAR_ShadowSteady) || (! still) || (! camera_moves))
    return;

  // Back to the game's sizes, all in the same frame, a hair larger, so that the last of a
  //   zoom easing to a stop fits without growing them again
  for ( int c = 0 ; c < 4 ; ++c )
  {
    const float needed = hold->needed [c];
    const float held   = hold->held   [c];

    if (needed > 0.0f && (held < needed * 0.999f || held > needed * 1.006f))
    {
      hold->held [c] = needed * 1.003f;
    }
  }
}

int
SK_FAR_ShadowCascadesUsed (void)
{
  // Also set from the console
  const int cascades =
    std::clamp (__FAR_ShadowCascades, (int)FAR_ShadowCascades_Game, (int)FAR_ShadowCascades_Sharpest);

  if (cascades == FAR_ShadowCascades_Sharpest && game_state.pShadowCascadeCasters == nullptr)
    return FAR_ShadowCascades_Distance;

  return cascades;
}

// 2021+ code: the game draws a sun shadow caster into a cascade only if culling put it there
//   (bits 1-4 of [obj+60h] for the 1st-4th), which it does by distance from the camera, but its
//     mask reads a cascade as far as its square reaches. For FAR_ShadowCascades_Sharpest, FAR
//       rewrites the test in its own 11 bytes so that a caster culled into a cascade is also
//         drawn into every nearer one, then je skips the cascade as before (cl = cascade + 1):
//
//    mov eax,1  | shl eax,cl | and eax,[r14+60h]                (the game's: its own bit)
//    or  eax,-1 | shl eax,cl | and eax,[r14+60h] | test al,1Eh  (FAR's: its bit or a further one's)
//
//  Each way, it is switched in two steps a frame apart (called every frame): a 2-byte jmp to the
//    je first (only reached with ZF clear, from the test before it, so every caster is drawn into
//      every cascade for that frame), then, when no thread can still be in the middle of the old
//        code, the rest, and the first two bytes last.
void
SK_FAR_SetShadowCascadeCasters (void)
{
  BYTE* pCode = game_state.pShadowCascadeCasters;

  static constexpr size_t code_len = 11;

  static constexpr BYTE game_code [code_len] = { 0xB8, 0x01, 0x00, 0x00, 0x00, 0xD3, 0xE0,
                                                 0x41, 0x23, 0x46, 0x60 };
  static constexpr BYTE far_code  [code_len] = { 0x83, 0xC8, 0xFF, 0xD3, 0xE0, 0x41, 0x23,
                                                 0x46, 0x60, 0xA8, 0x1E };

  const bool all =
    SK_FAR_ShadowCascadesUsed () == FAR_ShadowCascades_Sharpest;

  int& stage = game_state.shadow_casters_stage;

  if (pCode == nullptr || stage == (all ? 2 : 0))
    return;

  DWORD dwOldProt = 0;

  if (! VirtualProtect (pCode, code_len, PAGE_EXECUTE_READWRITE, &dwOldProt))
    return;

  if (stage != 1)
  {
    // jmp +9 (to the je)
    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), static_cast <SHORT> (0x09EB));
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    stage = 1;
  }

  else
  {
    const BYTE* code = all ? far_code : game_code;

    memcpy (pCode + 2, code + 2, code_len - 2);
    FlushInstructionCache (GetCurrentProcess (), pCode, code_len);

    SHORT head = 0;
    memcpy (&head, code, sizeof (head));

    InterlockedExchange16 (reinterpret_cast <SHORT *> (pCode), head);
    FlushInstructionCache (GetCurrentProcess (), pCode, 2);

    stage = all ? 2 : 0;

    dll_log->Log ( L"[ FARState ]  Sun shadow casters at %08zX: %ws",
                     reinterpret_cast <uintptr_t> (pCode) - game_state.uiBaseAddr,
                       all ? L"drawn into every nearer cascade too" : L"the game's" );
  }

  VirtualProtect (pCode, code_len, dwOldProt, &dwOldProt);
}



// Viewports in the sun shadow targets are scaled along with them. The game's own
//   viewports are kept, and applied scaled while a scaled target is bound (it may
//     set them before or after binding the targets).
D3D11_RSSetViewports_pfn     _D3D11_RSSetViewports_Original     = nullptr;
D3D11_OMSetRenderTargets_pfn _D3D11_OMSetRenderTargets_Original = nullptr;

static struct {
  D3D11_VIEWPORT viewports [D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = { };
  UINT           count = 0;
  UINT           scale = 1;   // as applied
} far_shadow_vp;

static UINT
SK_FAR_GetTargetScale (ID3D11View* pView)
{
  if (pView == nullptr)
    return 1;

  SK_ComPtr <ID3D11Resource> pRes;
  pView->GetResource (&pRes.p);

  UINT scale = 1,
       size  = sizeof (UINT);

  if ( pRes.p == nullptr ||
       FAILED (pRes->GetPrivateData (SKID_FAR_ShadowScale, &size, &scale)) || size != sizeof (UINT) )
    return 1;

  return scale;
}

static UINT
SK_FAR_GetBoundShadowScale (ID3D11DeviceContext* pDevCtx)
{
  SK_ComPtr <ID3D11RenderTargetView> pRTV;
  SK_ComPtr <ID3D11DepthStencilView> pDSV;

  pDevCtx->OMGetRenderTargets (1, &pRTV.p, &pDSV.p);

  const UINT scale =
    SK_FAR_GetTargetScale (pDSV.p);

  return scale > 1 ? scale : SK_FAR_GetTargetScale (pRTV.p);
}

static void
SK_FAR_ApplyShadowViewports (ID3D11DeviceContext* pDevCtx, UINT scale)
{
  D3D11_VIEWPORT scaled [D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];

  for ( UINT i = 0 ; i < far_shadow_vp.count ; ++i )
  {
    scaled [i]           = far_shadow_vp.viewports [i];
    scaled [i].TopLeftX *= static_cast <float> (scale);
    scaled [i].TopLeftY *= static_cast <float> (scale);
    scaled [i].Width    *= static_cast <float> (scale);
    scaled [i].Height   *= static_cast <float> (scale);
  }

  _D3D11_RSSetViewports_Original (pDevCtx, far_shadow_vp.count, scaled);

  far_shadow_vp.scale = scale;
}

__declspec (noinline)
void
WINAPI
SK_FAR_RSSetViewports (
        ID3D11DeviceContext* This,
        UINT                 NumViewports,
  const D3D11_VIEWPORT*      pViewports )
{
  if ( ReadAcquire (&__FAR_ShadowTargets) > 0 && pViewports != nullptr &&
       NumViewports > 0 && NumViewports <= D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE &&
       This->GetType () == D3D11_DEVICE_CONTEXT_IMMEDIATE )
  {
    memcpy (far_shadow_vp.viewports, pViewports, sizeof (D3D11_VIEWPORT) * NumViewports);
    far_shadow_vp.count = NumViewports;

    const UINT scale =
      SK_FAR_GetBoundShadowScale (This);

    if (scale > 1)
    {
      SK_FAR_ApplyShadowViewports (This, scale);
      return;
    }

    far_shadow_vp.scale = 1;
  }

  _D3D11_RSSetViewports_Original (This, NumViewports, pViewports);
}

__declspec (noinline)
void
STDMETHODCALLTYPE
SK_FAR_OMSetRenderTargets (
           ID3D11DeviceContext           *This,
  _In_     UINT                           NumViews,
  _In_opt_ ID3D11RenderTargetView *const *ppRenderTargetViews,
  _In_opt_ ID3D11DepthStencilView        *pDepthStencilView )
{
  _D3D11_OMSetRenderTargets_Original (This, NumViews, ppRenderTargetViews, pDepthStencilView);

  // A reloaded copy: the game made its sun shadow targets while an earlier copy ran, which
  //   enlarged them (and tagged them with their scale). Without knowing, this copy would leave
  //     the game's viewports at its 2048x2048: the cascades would fill only a corner of the
  //       atlas, and most shadows go missing or slide with the camera.
  if ( SK_FAR_Reloaded && ReadAcquire (&__FAR_ShadowTargets) == 0 &&
       ReadAcquire (&__FAR_FramesEnded) < 3 && This->GetType () == D3D11_DEVICE_CONTEXT_IMMEDIATE )
  {
    UINT scale = SK_FAR_GetTargetScale (pDepthStencilView);

    if (scale == 1 && NumViews > 0 && ppRenderTargetViews != nullptr)
        scale = SK_FAR_GetTargetScale (ppRenderTargetViews [0]);

    if (scale > 1)
    {
      __FAR_ShadowScaleUsed = scale;

      InterlockedIncrement (&__FAR_ShadowTargets);

      SK_LOG0 ( ( L"Sun shadow targets enlarged %lux by an earlier copy of FAR", scale ), L"FAR PlugIn" );
    }
  }

  if ( ReadAcquire (&__FAR_ShadowTargets) > 0 && far_shadow_vp.count > 0 &&
       This->GetType () == D3D11_DEVICE_CONTEXT_IMMEDIATE )
  {
    UINT scale = SK_FAR_GetTargetScale (pDepthStencilView);

    if (scale == 1 && NumViews > 0 && ppRenderTargetViews != nullptr)
        scale = SK_FAR_GetTargetScale (ppRenderTargetViews [0]);

    // Viewports the game set for the other kind of target
    if (scale != far_shadow_vp.scale)
      SK_FAR_ApplyShadowViewports (This, scale);
  }
}


// Sun shadows with MSAA
//
//  The game draws its sun shadow mask (how lit each pixel is) with one full-screen
//    quad into a multisampled R8G8B8A8 target. The quad reads depth that was resolved
//      by averaging, so it computes one value per pixel, which then lights the samples
//        of an object's edge and of whatever is behind it alike, from a depth between
//          both. Wherever one of them is lit and the other is in shadow, the edge gets
//            bright and dark dots.
//
//  FAR draws the quad once with sample 0's depth for all samples, then again for
//    each other sample at edges only (pixels whose samples are at different depths),
//      each time with that sample's depth and writing only that sample (blend sample
//        mask). The sample depths are copied out of the multisampled depth the game
//          resolved. The game then resolves the mask as before.
//
//  The quad is only drawn where the game's stencil test passes, and increments the
//    stencil there. Edges are marked in bit 7 of a copy of the game's depth-stencil
//      buffer, made before the quad and only where the game's test passes, and the
//        quads for the other samples test that copy, so the game's stencil is only
//          changed by the first quad, as before.
//
//  If the game's quad tested depth, every sample is drawn at every pixel instead
//    (much slower).
//
struct far_msaa_shadow_s {
  // The game's resolves of multisampled R32_FLOAT depth: destination -> source
  struct resolve_s {
    SK_ComPtr <ID3D11Resource>         dst;
    SK_ComPtr <ID3D11Resource>         src;
  } resolves [4];
  int next_resolve = 0;

  SK_ComPtr <ID3D11Texture2D>          msaa_depth;  // source of the depth the mask reads
  SK_ComPtr <ID3D11ShaderResourceView> msaa_srv;
  SK_ComPtr <ID3D11Texture2D>          sample_tex;  // one sample of it
  SK_ComPtr <ID3D11RenderTargetView>   sample_rtv;
  SK_ComPtr <ID3D11ShaderResourceView> sample_srv;
  SK_ComPtr <ID3D11Resource>           game_ds;     // the game's depth-stencil buffer
  SK_ComPtr <ID3D11Texture2D>          edge_tex;    // copy of it, bit 7 of stencil: edges
  SK_ComPtr <ID3D11DepthStencilView>   edge_dsv;
  UINT                                 samples = 0;
  UINT                                 width   = 0;
  UINT                                 height  = 0;

  SK_ComPtr <ID3D11VertexShader>       vs;
  SK_ComPtr <ID3D11PixelShader>        copy_ps;     // one sample's depth
  SK_ComPtr <ID3D11PixelShader>        edge_ps;     // discards all but edges
  SK_ComPtr <ID3D11Buffer>             cb;          // sample index
  SK_ComPtr <ID3D11DepthStencilState>  edge_test;   // bit 7 of stencil set
  SK_ComPtr <ID3D11DepthStencilState>  game_dss;    // the game's state for the quad,
  SK_ComPtr <ID3D11DepthStencilState>  edge_mark;   //   and that test setting bit 7

  bool resources_failed = false;
  bool logged_fallback  = false;
} static far_msaa_shadow;

// Slots for FAR's shaders, far above anything the game uses; saved and restored
static constexpr UINT FAR_MSAA_SHADOW_SRV_SLOT = 120;
static constexpr UINT FAR_MSAA_SHADOW_CB_SLOT  = 13;

D3D11_ResolveSubresource_pfn _D3D11_ResolveSubresource_Original = nullptr;

__declspec (noinline)
void
WINAPI
SK_FAR_ResolveSubresource (
  _In_ ID3D11DeviceContext *This,
  _In_ ID3D11Resource      *pDstResource,
  _In_ UINT                 DstSubresource,
  _In_ ID3D11Resource      *pSrcResource,
  _In_ UINT                 SrcSubresource,
  _In_ DXGI_FORMAT          Format )
{
  if ( Format == DXGI_FORMAT_R32_FLOAT && DstSubresource == 0 && SrcSubresource == 0 &&
       pDstResource != nullptr && pSrcResource != nullptr )
  {
    auto& state = far_msaa_shadow;

    bool known = false;

    for ( auto& resolve : state.resolves )
    {
      if (resolve.dst.p == pDstResource)
      {
        if (resolve.src.p != pSrcResource)
            resolve.src = pSrcResource;

        known = true;
        break;
      }
    }

    if (! known)
    {
      auto& resolve = state.resolves [state.next_resolve];
      state.next_resolve = (state.next_resolve + 1) % _countof (state.resolves);

      resolve.dst = pDstResource;
      resolve.src = pSrcResource;
    }
  }

  _D3D11_ResolveSubresource_Original ( This, pDstResource, DstSubresource,
                                             pSrcResource, SrcSubresource, Format );
}

static bool
SK_FAR_CreateMSAAShadowShaders (ID3D11Device* pDev)
{
  auto& state = far_msaa_shadow;

  if (state.edge_test.p != nullptr)
    return true;

  if (state.resources_failed)
    return false;

  state.resources_failed = true;

  static constexpr char hlsl [] =
    "Texture2DMS <float> depth : register (t120);                                 \n"
    "cbuffer sample_cb         : register (b13) { uint sample_index; uint3 pad; }; \n"
    "                                                                              \n"
    "float4 vs (uint id : SV_VertexID) : SV_Position                               \n"
    "{                                                                             \n"
    "  float2 uv = float2 ((id << 1) & 2, id & 2);                                 \n"
    "  return float4 (uv * float2 (2, -2) + float2 (-1, 1), 0, 1);                 \n"
    "}                                                                             \n"
    "                                                                              \n"
    "float copy_ps (float4 pos : SV_Position) : SV_Target                          \n"
    "{                                                                             \n"
    "  return depth.Load (int2 (pos.xy), sample_index);                            \n"
    "}                                                                             \n"
    "                                                                              \n"
    "// Samples of one surface differ a little too; 2% apart is a different one    \n"
    "void edge_ps (float4 pos : SV_Position)                                       \n"
    "{                                                                             \n"
    "  uint w, h, n;                                                               \n"
    "  depth.GetDimensions (w, h, n);                                              \n"
    "                                                                              \n"
    "  float lo = depth.Load (int2 (pos.xy), 0), hi = lo;                          \n"
    "                                                                              \n"
    "  for (uint i = 1; i < n; ++i)                                                \n"
    "  {                                                                           \n"
    "    float d = depth.Load (int2 (pos.xy), i);                                  \n"
    "    lo = min (lo, d);                                                         \n"
    "    hi = max (hi, d);                                                         \n"
    "  }                                                                           \n"
    "                                                                              \n"
    "  if (hi - lo <= 0.02 * max (abs (hi), abs (lo)))                             \n"
    "    discard;                                                                  \n"
    "}                                                                             \n";

  SK_ComPtr <ID3DBlob> vs_code, copy_code, edge_code, errors;

  if ( FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_MSAAShadow", nullptr, nullptr,
                                 "vs",      "vs_5_0", 0, 0, &vs_code.p,   &errors.p)) ||
       FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_MSAAShadow", nullptr, nullptr,
                                 "copy_ps", "ps_5_0", 0, 0, &copy_code.p, &errors.p)) ||
       FAILED (SK_D3D_Compile (hlsl, sizeof (hlsl) - 1, "FAR_MSAAShadow", nullptr, nullptr,
                                 "edge_ps", "ps_5_0", 0, 0, &edge_code.p, &errors.p)) )
  {
    SK_LOG0 ( ( L"Could not compile the MSAA shadow shaders: %hs",
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "no compiler" ), L"FAR PlugIn" );
    return false;
  }

  D3D11_BUFFER_DESC cb_desc = { 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };

  // Edges: bit 7 of stencil set (ref 80h)
  D3D11_DEPTH_STENCIL_DESC test_desc = { };
  test_desc.DepthEnable                  = FALSE;
  test_desc.DepthWriteMask               = D3D11_DEPTH_WRITE_MASK_ZERO;
  test_desc.DepthFunc                    = D3D11_COMPARISON_ALWAYS;
  test_desc.StencilEnable                = TRUE;
  test_desc.StencilReadMask              = 0x80;
  test_desc.StencilWriteMask             = 0;
  test_desc.FrontFace.StencilFunc        = D3D11_COMPARISON_EQUAL;
  test_desc.FrontFace.StencilPassOp      = D3D11_STENCIL_OP_KEEP;
  test_desc.FrontFace.StencilFailOp      = D3D11_STENCIL_OP_KEEP;
  test_desc.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
  test_desc.BackFace                     = test_desc.FrontFace;

  if ( FAILED (pDev->CreateVertexShader     (vs_code->GetBufferPointer   (), vs_code->GetBufferSize   (), nullptr, &state.vs.p))      ||
       FAILED (pDev->CreatePixelShader      (copy_code->GetBufferPointer (), copy_code->GetBufferSize (), nullptr, &state.copy_ps.p)) ||
       FAILED (pDev->CreatePixelShader      (edge_code->GetBufferPointer (), edge_code->GetBufferSize (), nullptr, &state.edge_ps.p)) ||
       FAILED (pDev->CreateBuffer           (&cb_desc,   nullptr, &state.cb.p))        ||
       FAILED (pDev->CreateDepthStencilState (&test_desc,          &state.edge_test.p)) )
  {
    state.vs.Release        ();
    state.copy_ps.Release   ();
    state.edge_ps.Release   ();
    state.cb.Release        ();
    state.edge_test.Release ();

    SK_LOG0 ( ( L"Could not create the MSAA shadow shaders" ), L"FAR PlugIn" );
    return false;
  }

  state.resources_failed = false;

  return true;
}

// Called at a draw that might be the shadow mask; true if it was drawn here
bool
SK_FAR_DrawMSAAShadowMask ( ID3D11DeviceContext *pDevCtx,
                            UINT                 VertexCount,
                            UINT                 StartVertexLocation )
{
  auto& state = far_msaa_shadow;

  if (pDevCtx->GetType () != D3D11_DEVICE_CONTEXT_IMMEDIATE)
    return false;

  ID3D11RenderTargetView* pRTVs [D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = { };
  SK_ComPtr <ID3D11DepthStencilView> pDSV;

  pDevCtx->OMGetRenderTargets (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pRTVs, &pDSV.p);

  SK_ComPtr <ID3D11RenderTargetView> rtvs [D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];

  for ( UINT i = 0 ; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT ; ++i )
    rtvs [i].Attach (pRTVs [i]);

  if (rtvs [0].p == nullptr || rtvs [1].p != nullptr)
    return false;

  SK_ComPtr <ID3D11Resource> pRT;
  rtvs [0]->GetResource (&pRT.p);

  D3D11_TEXTURE2D_DESC rt_desc = { };

  if ( (! SK_FAR_GetTex2DDesc (pRT.p, &rt_desc)) || rt_desc.SampleDesc.Count < 2 ||
       ( rt_desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
         rt_desc.Format != DXGI_FORMAT_R8G8B8A8_TYPELESS ) )
    return false;

  // Which of the bound textures is resolved depth, from a source with as many samples?
  ID3D11ShaderResourceView* pSRVs [16] = { };
  pDevCtx->PSGetShaderResources (0, 16, pSRVs);

  SK_ComPtr <ID3D11ShaderResourceView> srvs [16];

  for ( UINT i = 0 ; i < 16 ; ++i )
    srvs [i].Attach (pSRVs [i]);

  UINT                       depth_slot = UINT_MAX;
  SK_ComPtr <ID3D11Resource> pMSAADepth;

  for ( UINT i = 0 ; i < 16 && depth_slot == UINT_MAX ; ++i )
  {
    if (srvs [i].p == nullptr)
      continue;

    SK_ComPtr <ID3D11Resource> pTex;
    srvs [i]->GetResource (&pTex.p);

    for ( const auto& resolve : state.resolves )
    {
      if (resolve.dst.p != nullptr && resolve.dst.p == pTex.p)
      {
        D3D11_TEXTURE2D_DESC src_desc = { };

        if ( SK_FAR_GetTex2DDesc (resolve.src.p, &src_desc) &&
             src_desc.SampleDesc.Count == rt_desc.SampleDesc.Count &&
             src_desc.Width  == rt_desc.Width  && src_desc.Height == rt_desc.Height &&
             (src_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0 )
        {
          depth_slot = i;
          pMSAADepth = resolve.src;
        }

        break;
      }
    }
  }

  if (depth_slot == UINT_MAX)
    return false;

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  if (pDev.p == nullptr || ! SK_FAR_CreateMSAAShadowShaders (pDev.p))
    return false;

  // (Re)create the sample copy and edge stencil when the game's depth changes
  if (state.msaa_depth.p != pMSAADepth.p)
  {
    auto release = [&]
    {
      state.msaa_srv.Release   ();
      state.sample_srv.Release ();
      state.sample_rtv.Release ();
      state.sample_tex.Release ();
      state.msaa_depth.Release ();
    };

    release ();

    D3D11_TEXTURE2D_DESC tex_desc = { };
    tex_desc.Width            = rt_desc.Width;
    tex_desc.Height           = rt_desc.Height;
    tex_desc.MipLevels        = 1;
    tex_desc.ArraySize        = 1;
    tex_desc.Format           = DXGI_FORMAT_R32_FLOAT;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.Usage            = D3D11_USAGE_DEFAULT;
    tex_desc.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    D3D11_SHADER_RESOURCE_VIEW_DESC msaa_srv_desc = { };
    msaa_srv_desc.Format        = DXGI_FORMAT_R32_FLOAT;
    msaa_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;

    if ( FAILED (pDev->CreateShaderResourceView (pMSAADepth.p, &msaa_srv_desc, &state.msaa_srv.p))   ||
         FAILED (pDev->CreateTexture2D          (&tex_desc,  nullptr,          &state.sample_tex.p)) ||
         FAILED (pDev->CreateRenderTargetView   (state.sample_tex.p, nullptr,  &state.sample_rtv.p)) ||
         FAILED (pDev->CreateShaderResourceView (state.sample_tex.p, nullptr,  &state.sample_srv.p)) )
    {
      release ();

      return false;
    }

    state.msaa_depth = static_cast <ID3D11Texture2D *> (pMSAADepth.p);
    state.samples    = rt_desc.SampleDesc.Count;
    state.width      = rt_desc.Width;
    state.height     = rt_desc.Height;

    SK_LOG0 ( ( L"Per-sample sun shadows: %lux%lu, %lu samples",
                  state.width, state.height, state.samples ), L"FAR PlugIn" );
  }

  // Save what FAR's passes change
  SK_ComPtr <ID3D11BlendState>        pBlend;
  FLOAT                               blend_factor [4] = { };
  UINT                                sample_mask      = 0;
  pDevCtx->OMGetBlendState (&pBlend.p, blend_factor, &sample_mask);

  SK_ComPtr <ID3D11DepthStencilState> pDepthState;
  UINT                                stencil_ref = 0;
  pDevCtx->OMGetDepthStencilState (&pDepthState.p, &stencil_ref);

  // Edges only if the game's quad does not test depth, and FAR can copy its stencil
  D3D11_DEPTH_STENCIL_DESC game_ds_desc = { };
                           game_ds_desc.DepthEnable = TRUE; // the default state

  if (pDepthState.p != nullptr)
      pDepthState->GetDesc (&game_ds_desc);

  bool edges_only = (! game_ds_desc.DepthEnable);

  if (edges_only && game_ds_desc.StencilEnable && pDSV.p == nullptr)
      edges_only = false;

  // A copy of the game's depth-stencil buffer for the edge bit
  if (edges_only && pDSV.p != nullptr)
  {
    SK_ComPtr <ID3D11Resource> pDS;
    pDSV->GetResource (&pDS.p);

    if (state.game_ds.p != pDS.p)
    {
      state.edge_dsv.Release ();
      state.edge_tex.Release ();
      state.game_ds.Release  ();

      D3D11_TEXTURE2D_DESC          ds_desc  = { };
      D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc = { };
      pDSV->GetDesc (&dsv_desc);

      if ( (! SK_FAR_GetTex2DDesc (pDS.p, &ds_desc))                             ||
           ds_desc.SampleDesc.Count != rt_desc.SampleDesc.Count                  ||
           FAILED (pDev->CreateTexture2D        (&ds_desc, nullptr,   &state.edge_tex.p)) ||
           FAILED (pDev->CreateDepthStencilView (state.edge_tex.p, &dsv_desc, &state.edge_dsv.p)) )
      {
        state.edge_dsv.Release ();
        state.edge_tex.Release ();
      }

      else
        state.game_ds = pDS;
    }

    if (state.edge_dsv.p == nullptr)
      edges_only = false;
  }

  else if (edges_only)
  {
    // No depth-stencil buffer of the game's: FAR's own, stencil only
    if (state.edge_dsv.p == nullptr || state.game_ds.p != nullptr)
    {
      state.edge_dsv.Release ();
      state.edge_tex.Release ();
      state.game_ds.Release  ();

      D3D11_TEXTURE2D_DESC ds_desc = { };
      ds_desc.Width      = rt_desc.Width;
      ds_desc.Height     = rt_desc.Height;
      ds_desc.MipLevels  = 1;
      ds_desc.ArraySize  = 1;
      ds_desc.Format     = DXGI_FORMAT_D24_UNORM_S8_UINT;
      ds_desc.SampleDesc = rt_desc.SampleDesc;
      ds_desc.Usage      = D3D11_USAGE_DEFAULT;
      ds_desc.BindFlags  = D3D11_BIND_DEPTH_STENCIL;

      if ( FAILED (pDev->CreateTexture2D        (&ds_desc, nullptr,         &state.edge_tex.p)) ||
           FAILED (pDev->CreateDepthStencilView (state.edge_tex.p, nullptr, &state.edge_dsv.p)) )
      {
        state.edge_dsv.Release ();
        state.edge_tex.Release ();
      }
    }

    if (state.edge_dsv.p == nullptr)
      edges_only = false;
  }

  // The game's stencil test, setting bit 7 where it passes (at edges, the others discard)
  if (edges_only && state.game_dss.p != pDepthState.p)
  {
    state.edge_mark.Release ();
    state.game_dss.Release  ();

    D3D11_DEPTH_STENCIL_DESC mark_desc = game_ds_desc;
    mark_desc.DepthEnable      = FALSE;
    mark_desc.DepthWriteMask   = D3D11_DEPTH_WRITE_MASK_ZERO;
    mark_desc.StencilWriteMask = 0x80;

    if (! game_ds_desc.StencilEnable)
    {
      mark_desc.StencilEnable          = TRUE;
      mark_desc.StencilReadMask        = 0xFF;
      mark_desc.FrontFace.StencilFunc  = D3D11_COMPARISON_ALWAYS;
      mark_desc.BackFace.StencilFunc   = D3D11_COMPARISON_ALWAYS;
    }

    for ( auto* face : { &mark_desc.FrontFace, &mark_desc.BackFace } )
    {
      face->StencilPassOp      = D3D11_STENCIL_OP_INVERT;
      face->StencilFailOp      = D3D11_STENCIL_OP_KEEP;
      face->StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
    }

    if (SUCCEEDED (pDev->CreateDepthStencilState (&mark_desc, &state.edge_mark.p)))
      state.game_dss = pDepthState;
    else
      edges_only = false;
  }

  if ((! edges_only) && (! state.logged_fallback))
  {
    state.logged_fallback = true;

    SK_LOG0 ( ( L"Cannot draw the sun shadow pass at edges only (depth test: %d); drawing every sample at every pixel",
                  game_ds_desc.DepthEnable ), L"FAR PlugIn" );
  }

  SK_ComPtr <ID3D11RasterizerState>   pRasterState;
  pDevCtx->RSGetState (&pRasterState.p);

  D3D11_VIEWPORT viewports [D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = { };
  UINT           num_viewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  pDevCtx->RSGetViewports (&num_viewports, viewports);

  SK_ComPtr <ID3D11InputLayout>       pLayout;
  D3D11_PRIMITIVE_TOPOLOGY            topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  pDevCtx->IAGetInputLayout       (&pLayout.p);
  pDevCtx->IAGetPrimitiveTopology (&topology);

  SK_ComPtr <ID3D11VertexShader>      pVS;
  SK_ComPtr <ID3D11PixelShader>       pPS;
  pDevCtx->VSGetShader (&pVS.p, nullptr, nullptr);
  pDevCtx->PSGetShader (&pPS.p, nullptr, nullptr);

  SK_ComPtr <ID3D11ShaderResourceView> pOurSlotSRV;
  SK_ComPtr <ID3D11Buffer>             pOurSlotCB;
  pDevCtx->PSGetShaderResources (FAR_MSAA_SHADOW_SRV_SLOT, 1, &pOurSlotSRV.p);
  pDevCtx->PSGetConstantBuffers (FAR_MSAA_SHADOW_CB_SLOT,  1, &pOurSlotCB.p);

  const D3D11_VIEWPORT full_vp = { 0.0f, 0.0f, static_cast <float> (state.width),
                                               static_cast <float> (state.height), 0.0f, 1.0f };

  ID3D11ShaderResourceView* pNoSRV = nullptr;

  // Sets up one of FAR's full-screen passes
  auto beginOurPass = [&] ( ID3D11RenderTargetView*  pOutRTV, ID3D11DepthStencilView* pOutDSV,
                            ID3D11DepthStencilState* pDSS,    UINT                    ref,
                            ID3D11PixelShader*       pOurPS )
  {
    pDevCtx->PSSetShaderResources   (depth_slot, 1, &pNoSRV);
    pDevCtx->OMSetRenderTargets     (pOutRTV != nullptr ? 1 : 0, &pOutRTV, pOutDSV);
    pDevCtx->OMSetBlendState        (nullptr, nullptr, 0xFFFFFFFF);
    pDevCtx->OMSetDepthStencilState (pDSS, ref);
    pDevCtx->RSSetState             (nullptr);
    pDevCtx->RSSetViewports         (1, &full_vp);
    pDevCtx->IASetInputLayout       (nullptr);
    pDevCtx->IASetPrimitiveTopology (D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    pDevCtx->VSSetShader            (state.vs.p, nullptr, 0);
    pDevCtx->PSSetShader            (pOurPS,     nullptr, 0);
    pDevCtx->PSSetShaderResources   (FAR_MSAA_SHADOW_SRV_SLOT, 1, &state.msaa_srv.p);
    pDevCtx->PSSetConstantBuffers   (FAR_MSAA_SHADOW_CB_SLOT,  1, &state.cb.p);
  };

  // Draws the game's quad for the samples in mask, from the sample depth copy
  auto drawGamePass = [&] (UINT mask, bool at_edges)
  {
    pDevCtx->PSSetShaderResources   (FAR_MSAA_SHADOW_SRV_SLOT, 1, &pOurSlotSRV.p);
    pDevCtx->PSSetConstantBuffers   (FAR_MSAA_SHADOW_CB_SLOT,  1, &pOurSlotCB.p);
    pDevCtx->PSSetShader            (pPS.p, nullptr, 0);
    pDevCtx->VSSetShader            (pVS.p, nullptr, 0);
    pDevCtx->IASetPrimitiveTopology (topology);
    pDevCtx->IASetInputLayout       (pLayout.p);
    pDevCtx->RSSetViewports         (num_viewports, viewports);
    pDevCtx->RSSetState             (pRasterState.p);

    if (at_edges)
      pDevCtx->OMSetDepthStencilState (state.edge_test.p, 0x80);
    else
      pDevCtx->OMSetDepthStencilState (pDepthState.p, stencil_ref);

    pDevCtx->OMSetBlendState        (pBlend.p, blend_factor, sample_mask & mask);
    pDevCtx->OMSetRenderTargets     (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pRTVs,
                                       at_edges ? state.edge_dsv.p : pDSV.p);
    pDevCtx->PSSetShaderResources   (depth_slot, 1, &state.sample_srv.p);

    _D3D11_Draw_Original (pDevCtx, VertexCount, StartVertexLocation);
  };

  auto copySample = [&] (UINT sample)
  {
    const UINT cb_data [4] = { sample, 0, 0, 0 };
    pDevCtx->UpdateSubresource (state.cb.p, 0, nullptr, cb_data, 0, 0);

    beginOurPass (state.sample_rtv.p, nullptr, nullptr, 0, state.copy_ps.p);
    _D3D11_Draw_Original (pDevCtx, 3, 0);
  };

  if (edges_only)
  {
    // Mark edges, in a copy of the game's stencil made before its quad changes it
    if (state.game_ds.p != nullptr)
      pDevCtx->CopyResource (state.edge_tex.p, state.game_ds.p);
    else
      pDevCtx->ClearDepthStencilView (state.edge_dsv.p, D3D11_CLEAR_STENCIL, 1.0f, 0);

    beginOurPass (nullptr, state.edge_dsv.p, state.edge_mark.p, stencil_ref, state.edge_ps.p);
    _D3D11_Draw_Original (pDevCtx, 3, 0);

    // Every sample from sample 0's depth, then the other samples at edges
    copySample   (0);
    drawGamePass (0xFFFFFFFF, false);

    for ( UINT sample = 1 ; sample < state.samples ; ++sample )
    {
      copySample   (sample);
      drawGamePass (1u << sample, true);
    }
  }

  else
  {
    for ( UINT sample = 0 ; sample < state.samples ; ++sample )
    {
      copySample   (sample);
      drawGamePass (1u << sample, false);
    }
  }

  // Restore the game's state
  pDevCtx->OMSetDepthStencilState (pDepthState.p, stencil_ref);
  pDevCtx->OMSetRenderTargets     (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pRTVs, pDSV.p);
  pDevCtx->PSSetShaderResources   (depth_slot, 1, &srvs [depth_slot].p);
  pDevCtx->OMSetBlendState        (pBlend.p, blend_factor, sample_mask);

  return true;
}

// The sun shadow mask (2021+ code): one full-screen quad works out how lit each pixel is from
//   the four cascades of the shadow atlas. For each pixel it takes the first cascade whose
//     square (and depth range) holds the pixel, or none (lit) if no cascade does.
//
//  But the casters drawn into a cascade are those of the view up to that cascade's distance
//    (5, 10, 50 and 350 m in some streets of the City Ruins), and towards the sun from
//      there, while its square is wider than the view at that distance (1.9x as wide, to fit its
//        far corners), so it also holds ground and walls further away, whose casters it may not
//          have. Their shadows then end along the edges of the square, as straight lines a few to
//            tens of metres from the camera, and move as the camera turns: a railing's shadow cut
//              off on the ground, the shadows on a wall missing below a line across it.
//
//  By Distance (FAR_ShadowCascades_Distance), FAR draws the mask with a copy of the game's
//    shader (a3bac940) that takes a cascade only if the pixel is also within its distance
//      (g_ShadowFarInv holds the distances, despite the name), so the pixels past it read the
//        next cascade, which has their casters, fading into it over the last quarter of the
//          distance. The last cascade is taken as the game takes it, so the shadows reach as far
//            as before. How sharp shadows are then depends only on the distance from the camera;
//              the thin shadows of railings near the camera, thrown far by a low sun, are as soft
//                as the rest at that distance.
//
//  Sharpest (FAR_ShadowCascades_Sharpest) draws every caster into every nearer cascade too
//    (SK_FAR_SetShadowCascadeCasters) and keeps the game's choice, fading into the next cascade
//      over the last fifth of the way out to the edge of each square: sharper further out, mostly
//        towards and away from the sun, but where shadows soften follows the sun's direction.
//          Into the last, far softer, the 3rd fades from half-way out past the sharp distance
//            (3/4 of its own), so that the edge of its square doesn't sweep over far shadows
//              (a tree's leaves 60 m away) as the camera moves.
static constexpr uint32_t FAR_SHADOW_MASK_PS_CRC = 0xa3bac940;

// The game's shader, with FAR's choice of cascade; it runs once per sample, as the game's does.
//   RULE: FAR_ShadowCascades_* (0: the game's choice, 1: by distance, 2: the game's, fading
//     towards the edges of the squares); OVERLAY 1: the colours of the cascades used instead
//       (FAR.ShadowCascadeOverlay)
static constexpr char far_shadow_mask_hlsl [] =
    "cbuffer SceneBuffer            : register (b0)  { float4 g_Scene [15]; }  // [12-14]: view to world \n"
    "cbuffer ShadowView_Buffer      : register (b10)                                                   \n"
    "{                                                                                                \n"
    "  float4 g_ShadowFarInv;      // each cascade's distance                                          \n"
    "  float4 g_DepthOffset;                                                                          \n"
    "  float4 g_BokeOffset;        // each cascade's filter step                                       \n"
    "  float4 g_ShadowView     [4];                                                                   \n"
    "  float4 g_ShadowViewProj [16];                                                                  \n"
    "};                                                                                               \n"
    "cbuffer CamParam_HPixel_Buffer : register (b13) { float4 g_CameraParam; }                        \n"
    "                                                                                                 \n"
    "Texture2D              g_Z_Tex             : register (t6);                                      \n"
    "SamplerState           g_Z_TexSampler      : register (s6);                                      \n"
    "Texture2D              g_Shadow_Tex        : register (t11);                                     \n"
    "SamplerComparisonState g_Shadow_TexSampler : register (s11);                                     \n"
    "                                                                                                 \n"
    "float Tap (float2 uv, float step, float2 offset, float z)                                        \n"
    "{                                                                                                \n"
    "  return g_Shadow_Tex.SampleCmpLevelZero (g_Shadow_TexSampler, uv + offset * step, z);           \n"
    "}                                                                                                \n"
    "                                                                                                 \n"
    "// The game's filter: how lit the point p (in the cascade's square) is in cascade c              \n"
    "float Lit (uint c, float3 p)                                                                     \n"
    "{                                                                                                \n"
    "  // The cascade's quarter of the atlas                                                          \n"
    "  const float2 tc   = float2 ((p.x + 1.0) * 0.25 + (c &  1) * 0.5,                               \n"
    "                              (1.0 - p.y) * 0.25 + (c >> 1) * 0.5);                              \n"
    "  const float  step = g_BokeOffset [c];                                                          \n"
    "                                                                                                 \n"
    "  float shadow = Tap (tc, step, float2 ( 0.0,  0.0), p.z)                                        \n"
    "        + 0.80 * ( Tap (tc, step, float2 ( 0.5,  0.5), p.z) + Tap (tc, step, float2 (-0.5, -0.5), p.z) \n"
    "                 + Tap (tc, step, float2 (-0.5,  0.5), p.z) + Tap (tc, step, float2 ( 0.5, -0.5), p.z) ) \n"
    "        + 0.45 * ( Tap (tc, step, float2 (-1.5,  0.5), p.z) + Tap (tc, step, float2 ( 1.5, -0.5), p.z) \n"
    "                 + Tap (tc, step, float2 (-0.5,  1.5), p.z) + Tap (tc, step, float2 ( 0.5, -1.5), p.z) ); \n"
    "                                                                                                 \n"
    "  if (shadow != 0.0)                                                                             \n"
    "  {                                                                                              \n"
    "    shadow += 0.15 * ( Tap (tc, step, float2 ( 1.5,  1.5), p.z) + Tap (tc, step, float2 (-1.5, -1.5), p.z) \n"
    "                     + Tap (tc, step, float2 (-1.5,  1.5), p.z) + Tap (tc, step, float2 ( 1.5, -1.5), p.z) ) \n"
    "            + 0.45 * ( Tap (tc, step, float2 ( 1.5,  0.5), p.z) + Tap (tc, step, float2 (-1.5, -0.5), p.z) \n"
    "                     + Tap (tc, step, float2 ( 0.5,  1.5), p.z) + Tap (tc, step, float2 (-0.5, -1.5), p.z) ); \n"
    "    shadow *= 0.119048;                                                                          \n"
    "  }                                                                                              \n"
    "                                                                                                 \n"
    "  return 1.0 - shadow;                                                                           \n"
    "}                                                                                                \n"
    "                                                                                                 \n"
    "#ifndef OVERLAY                                                                                  \n"
    "#define OVERLAY 0                                                                                \n"
    "#endif                                                                                           \n"
    "#ifndef RULE                                                                                     \n"
    "#define RULE    1                                                                                \n"
    "#endif                                                                                           \n"
    "#ifndef BIAS_SCALE                                                                               \n"
    "#define BIAS_SCALE 1.0                                                                           \n"
    "#endif                                                                                           \n"
    "                                                                                                 \n"
    "float4 OneHot (uint c)                                                                           \n"
    "{                                                                                                \n"
    "  return float4 (c == 0, c == 1, c == 2, c == 3);                                                \n"
    "}                                                                                                \n"
    "                                                                                                 \n"
    "float4 main ( float4 pos : SV_Position, sample float2 uv  : TEXCOORD0,                           \n"
    "                                        sample float4 ray : TEXCOORD1 ) : SV_Target              \n"
    "{                                                                                                \n"
    "  const float  depth = g_Z_Tex.Sample (g_Z_TexSampler, uv).x * g_CameraParam.y + g_CameraParam.x; \n"
    "  const float4 view  = float4 (depth * ray.xy * ray.zw, -depth, 1.0);                            \n"
    "  const float4 world = float4 (dot (view, g_Scene [12]), dot (view, g_Scene [13]),               \n"
    "                               dot (view, g_Scene [14]), 1.0);                                   \n"
    "  const float4 bias  = g_ShadowFarInv * g_DepthOffset * 0.1 * BIAS_SCALE;                        \n"
    "                                                                                                 \n"
    "  float3 q     [4];                                                                              \n"
    "  bool   inbox [4];                                                                              \n"
    "                                                                                                 \n"
    "  [unroll] for (uint i = 0; i < 4; ++i)                                                          \n"
    "  {                                                                                              \n"
    "    const float4 s = float4 (dot (world, g_ShadowViewProj [i * 4 + 0]),                          \n"
    "                             dot (world, g_ShadowViewProj [i * 4 + 1]),                          \n"
    "                             dot (world, g_ShadowViewProj [i * 4 + 2]),                          \n"
    "                             dot (world, g_ShadowViewProj [i * 4 + 3]));                         \n"
    "    q     [i] = float3 (s.xy / s.w, s.z / s.w - bias [i]);                                       \n"
    "    inbox [i] = max (max (abs (q [i].z), abs (q [i].y)), abs (q [i].x)) <= 0.99;                 \n"
    "  }                                                                                              \n"
    "                                                                                                 \n"
    "  // RULE 0 and 2 take the first cascade whose square holds the pixel, as the game does (2: with \n"
    "  //   every caster drawn into every cascade); RULE 1 the first that also has the pixel within   \n"
    "  //     its distance: its casters are drawn up to there                                         \n"
    "  uint c = 4;                                                                                    \n"
    "                                                                                                 \n"
    "  [unroll] for (uint j = 0; j < 4; ++j)                                                          \n"
    "  {                                                                                              \n"
    "    if (c == 4 && inbox [j] && (RULE != 1 || j == 3 || depth <= g_ShadowFarInv [j]))             \n"
    "      c = j;                                                                                     \n"
    "  }                                                                                              \n"
    "                                                                                                 \n"
    "  if (c == 4)                                                                                    \n"
    "    return OVERLAY ? 0.0 : 1.0;                                                                  \n"
    "                                                                                                 \n"
    "  float  lit = Lit (c, q [c]);                                                                   \n"
    "  float4 use = OneHot (c); // how much each cascade is used                                      \n"
    "                                                                                                 \n"
    "#if RULE != 0                                                                                    \n"
    "  // Fade into the next cascade, which holds all of this one's casters: RULE 1 over the last     \n"
    "  //   quarter of this one's distance (its square holds all the view up to there), RULE 2 over   \n"
    "  //     the last fifth of the way out to the edge of its square, and the 3rd into the last (far \n"
    "  //       softer) from half-way out, past the sharp distance (3/4 of the 3rd's)                 \n"
    "  if (c < 3 && inbox [c + 1])                                                                    \n"
    "  {                                                                                              \n"
    "    const float far  = g_ShadowFarInv [c];                                                       \n"
    "    const float past = saturate ((depth - far * 0.75) / (far * 0.25));                           \n"
    "#if RULE == 1                                                                                    \n"
    "    const float fade = past;                                                                     \n"
    "#else                                                                                            \n"
    "    const float edge = max (abs (q [c].x), abs (q [c].y));                                       \n"
    "    const float fade = max (saturate ((edge - 0.8) / 0.19),                                      \n"
    "                            c == 2 ? saturate ((edge - 0.5) / 0.49) * past : 0.0);               \n"
    "#endif                                                                                           \n"
    "                                                                                                 \n"
    "    if (fade > 0.0)                                                                              \n"
    "    {                                                                                            \n"
    "      lit = lerp (lit, Lit (c + 1, q [c + 1]), fade);                                            \n"
    "      use = lerp (use, OneHot (c + 1),          fade);                                           \n"
    "    }                                                                                            \n"
    "  }                                                                                              \n"
    "#endif                                                                                           \n"
    "                                                                                                 \n"
    "#if OVERLAY                                                                                      \n"
    "  // Red, green, blue and yellow for cascades 0-3, mixed where they fade; darker in shadow       \n"
    "  const float3 color = use.x * float3 (1.00, 0.25, 0.20) + use.y * float3 (0.25, 0.85, 0.25)     \n"
    "                     + use.z * float3 (0.25, 0.50, 1.00) + use.w * float3 (1.00, 0.85, 0.15);    \n"
    "                                                                                                 \n"
    "  return float4 (color * lerp (0.35, 1.0, lit), 1.0);                                            \n"
    "#else                                                                                            \n"
    "  return lit;                                                                                    \n"
    "#endif                                                                                           \n"
    "}                                                                                                \n";

struct far_shadow_mask_s {
  SK_ComPtr <ID3D11PixelShader> game_ps;  // the game's, once seen

  // FAR's mask, then its overlay, with each rule (FAR_ShadowCascades_*): [overlay * 3 + rule]
  SK_ComPtr <ID3D11PixelShader> ps       [6];
  SK_FAR_Attempts               attempts [6];

  // The overlay: drawn into this at the mask's draw, onto the screen by ImGui
  SK_ComPtr <ID3D11Texture2D>          overlay_tex;
  SK_ComPtr <ID3D11RenderTargetView>   overlay_rtv;
  SK_ComPtr <ID3D11ShaderResourceView> overlay_srv;
  ID3D11Device*                        overlay_dev   = nullptr; // not held
  float                                overlay_uv [2] = { 1.0f, 1.0f }; // the viewport's part
  ULONG64                              overlay_frame = 0;
  int                                  overlay_rule  = 0;       // drawn with (FAR_ShadowCascades_*)
  float                                overlay_far [4] = { };   // the cascades' distances
} static far_shadow_mask;

// FAR's mask, or its overlay, with the choice of cascade of rule (FAR_ShadowCascades_*)
static ID3D11PixelShader*
SK_FAR_GetShadowMaskShader (ID3D11Device* pDev, int rule, bool overlay = false)
{
  auto& state = far_shadow_mask;

  const int variant = (overlay ? 3 : 0) + rule;

  // Debug (FAR.ShadowBiasScale): every variant again with the new depth bias
  static float bias_scale = 1.0f;

  if (__FAR_ShadowBiasScale != bias_scale && std::isfinite (__FAR_ShadowBiasScale))
  {
    bias_scale = __FAR_ShadowBiasScale;

    for ( int i = 0 ; i < 6 ; ++i )
    {
      state.ps       [i] = nullptr;
      state.attempts [i] = { };
    }
  }

  if (state.ps [variant].p != nullptr || (! state.attempts [variant].begin (SK_GetFramesDrawn ())))
    return state.ps [variant].p;

  static constexpr const char* rules [] = { "0", "1", "2" };

  char bias [32] = { };
  snprintf (bias, sizeof (bias), "%.4f", bias_scale);

  const D3D_SHADER_MACRO defines [] = {
    { "OVERLAY",    overlay ? "1" : "0" },
    { "RULE",       rules [rule]        },
    { "BIAS_SCALE", bias                }, { nullptr, nullptr }
  };

  SK_ComPtr <ID3DBlob> code, errors;

  if (FAILED (SK_D3D_Compile (far_shadow_mask_hlsl, sizeof (far_shadow_mask_hlsl) - 1, "FAR_ShadowMask",
                                defines, nullptr,
                                "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)))
  {
    SK_LOG0 ( ( L"Could not compile the shadow mask shader (%d): %hs", variant,
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "no compiler" ), L"FAR PlugIn" );

    state.attempts [variant].failed = true;
    return nullptr;
  }

  if (FAILED (pDev->CreatePixelShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &state.ps [variant].p)))
  {
    SK_LOG0 ( ( L"Could not create the shadow mask shader (%d)", variant ), L"FAR PlugIn" );

    state.attempts [variant].failed = true;
    return nullptr;
  }

  return state.ps [variant].p;
}

// Debug: the mask's depth bias, times this (FAR's copy of the mask only)
float __FAR_ShadowBiasScale = 1.0f;

// Is the draw the game's sun shadow mask? Its shader is looked up by its CRC until it has been
//   seen, then by pointer
static bool
SK_FAR_IsShadowMaskDraw ( ID3D11DeviceContext            *pDevCtx,
                          SK_ComPtr <ID3D11PixelShader>&  pPS )
{
  auto& state = far_shadow_mask;

  if (state.game_ps.p == nullptr)
  {
    if (SK_FAR_GetBoundPSCrc (pDevCtx, pPS) != FAR_SHADOW_MASK_PS_CRC)
      return false;

    state.game_ps = pPS;

    return true;
  }

  pDevCtx->PSGetShader (&pPS.p, nullptr, nullptr);

  return pPS.p == state.game_ps.p;
}

// Called at every full-screen draw; binds FAR's copy of the sun shadow mask shader if it is the
//   game's, until scope ends
void
SK_FAR_UseShadowMaskShader ( ID3D11DeviceContext     *pDevCtx,
                             SK_FAR_PixelShaderScope& scope )
{
  auto& state = far_shadow_mask;

  const int rule = SK_FAR_ShadowCascadesUsed ();

  if (rule == FAR_ShadowCascades_Game || state.attempts [rule].failed)
    return;

  SK_ComPtr <ID3D11PixelShader> pPS;

  if (! SK_FAR_IsShadowMaskDraw (pDevCtx, pPS))
    return;

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  ID3D11PixelShader* pOurPS =
    (pDev.p != nullptr) ? SK_FAR_GetShadowMaskShader (pDev.p, rule) : nullptr;

  if (pOurPS == nullptr)
    return;

  pDevCtx->PSSetShader (pOurPS, nullptr, 0);

  scope.pDevCtx = pDevCtx;
  scope.game_ps = pPS;
}


// The sun shadow cascades in use, as colours over the screen (FAR.ShadowCascadeOverlay): before
//   the game draws the mask, the same full-screen quad is drawn into FAR's own texture, with the
//     overlay variant of the mask shader (with the choice of cascade the mask makes, Sun Shadow
//       Cascades); ImGui then draws that over the screen.
bool __FAR_ShadowCascadeOverlay = false;

void
SK_FAR_DrawShadowCascadeOverlay ( ID3D11DeviceContext *pDevCtx,
                                  UINT                 VertexCount,
                                  UINT                 StartVertexLocation )
{
  auto& state = far_shadow_mask;

  if (pDevCtx->GetType () != D3D11_DEVICE_CONTEXT_IMMEDIATE)
    return;

  SK_ComPtr <ID3D11PixelShader> pPS;

  if (! SK_FAR_IsShadowMaskDraw (pDevCtx, pPS))
    return;

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  if (pDev.p == nullptr)
    return;

  const int rule = SK_FAR_ShadowCascadesUsed ();

  ID3D11PixelShader* pOverlayPS =
    SK_FAR_GetShadowMaskShader (pDev.p, rule, true);

  if (pOverlayPS == nullptr)
    return;

  ID3D11RenderTargetView* pRTVs [D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = { };
  SK_ComPtr <ID3D11DepthStencilView> pDSV;

  pDevCtx->OMGetRenderTargets (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pRTVs, &pDSV.p);

  SK_ComPtr <ID3D11RenderTargetView> rtvs [D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];

  for ( UINT i = 0 ; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT ; ++i )
    rtvs [i].Attach (pRTVs [i]);

  if (rtvs [0].p == nullptr)
    return;

  SK_ComPtr <ID3D11Resource> pRT;
  rtvs [0]->GetResource (&pRT.p);

  D3D11_TEXTURE2D_DESC rt_desc = { };

  if (! SK_FAR_GetTex2DDesc (pRT.p, &rt_desc))
    return;

  // A single-sample texture of the mask's size
  D3D11_TEXTURE2D_DESC desc = { };

  if (state.overlay_tex.p != nullptr)
    state.overlay_tex->GetDesc (&desc);

  if ( state.overlay_tex.p == nullptr || state.overlay_dev != pDev.p ||
       desc.Width != rt_desc.Width    || desc.Height     != rt_desc.Height )
  {
    state.overlay_srv = nullptr;
    state.overlay_rtv = nullptr;
    state.overlay_tex = nullptr;
    state.overlay_dev = pDev.p;

    desc                  = { };
    desc.Width            = rt_desc.Width;
    desc.Height           = rt_desc.Height;
    desc.MipLevels        = 1;
    desc.ArraySize        = 1;
    desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage            = D3D11_USAGE_DEFAULT;
    desc.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    if ( FAILED (pDev->CreateTexture2D          (&desc, nullptr,                   &state.overlay_tex.p)) ||
         FAILED (pDev->CreateRenderTargetView   (state.overlay_tex.p, nullptr,     &state.overlay_rtv.p)) ||
         FAILED (pDev->CreateShaderResourceView (state.overlay_tex.p, nullptr,     &state.overlay_srv.p)) )
    {
      state.overlay_srv = nullptr;
      state.overlay_rtv = nullptr;
      state.overlay_tex = nullptr;
      return;
    }
  }

  // The part of it the viewport covers
  UINT           num_vp = 1;
  D3D11_VIEWPORT vp     = { };
  pDevCtx->RSGetViewports (&num_vp, &vp);

  state.overlay_uv [0] = (num_vp > 0 && vp.Width  > 0.0f) ? std::min (1.0f, vp.Width  / (float)desc.Width)  : 1.0f;
  state.overlay_uv [1] = (num_vp > 0 && vp.Height > 0.0f) ? std::min (1.0f, vp.Height / (float)desc.Height) : 1.0f;

  SK_ComPtr <ID3D11BlendState> pBlend;
  FLOAT                        blend_factor [4] = { };
  UINT                         sample_mask      = 0;
  pDevCtx->OMGetBlendState (&pBlend.p, blend_factor, &sample_mask);

  static constexpr FLOAT clear [4] = { 0.0f, 0.0f, 0.0f, 0.0f };

  // No depth-stencil: every pixel, sky included (no cascade holds it: left clear)
  pDevCtx->ClearRenderTargetView (state.overlay_rtv.p, clear);
  pDevCtx->OMSetRenderTargets    (1, &state.overlay_rtv.p, nullptr);
  pDevCtx->OMSetBlendState       (nullptr, nullptr, 0xFFFFFFFF);
  pDevCtx->PSSetShader           (pOverlayPS, nullptr, 0);

  _D3D11_Draw_Original (pDevCtx, VertexCount, StartVertexLocation);

  pDevCtx->PSSetShader        (pPS.p, nullptr, 0);
  pDevCtx->OMSetBlendState    (pBlend.p, blend_factor, sample_mask);
  pDevCtx->OMSetRenderTargets (D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, pRTVs, pDSV.p);

  state.overlay_frame = SK_GetFramesDrawn ();
  state.overlay_rule  = rule;

  if (const volatile float* pFar = game_state.pShadowFars; pFar != nullptr)
  {
    for ( int i = 0 ; i < 4 ; ++i )
      state.overlay_far [i] = pFar [i];
  }
}


// Sun shadow cascades fitted to the view (__FAR_ShadowAuto): at the mask's draw, a compute
//   shader counts the screen's distances from the camera (every few pixels, the sky left out)
//     in steps of a 16th of an octave, from 0.25 m to 1 km. A few frames later, once the GPU is
//       done, FAR reads the counts back and keeps how near and how far most of the view is;
//         SK_FAR_SetShadowSharp then ends the 3rd cascade where the view ends, and splits the
//           1st and 2nd from there. Looking down a corridor all three cascades are short and
//             sharp; looking out over the Forest Castle, its far rooms are still in the 3rd and
//               not in the last, whose square is several hundred metres wide (light through
//                 thin walls, 2026-12-16).
static constexpr UINT FAR_SHADOW_VIEW_BINS     = 192;  // 16 per octave from 0.25 m
static constexpr UINT FAR_SHADOW_VIEW_SLOTS    = 4;    // read back up to this many frames late
static constexpr UINT FAR_SHADOW_VIEW_COUNTERS = 256;  // the bins, then the sky's and the limits

static constexpr char far_shadow_view_hlsl [] =
    "cbuffer FAR_Area          : register (b0) { uint4  g_Area; }       // width, height, step     \n"
    "cbuffer CamParam_HPixel   : register (b1) { float4 g_CameraParam; }// the game's (its b13)     \n"
    "cbuffer SceneBuffer       : register (b2) { float4 g_Scene [15]; } // the game's (its b0)      \n"
    "cbuffer ShadowView_Buffer : register (b3)                          // the game's (its b10)     \n"
    "{                                                                                                \n"
    "  float4 g_ShadowFarInv;      // each cascade's distance                                          \n"
    "  float4 g_DepthOffset;                                                                          \n"
    "  float4 g_BokeOffset;                                                                           \n"
    "  float4 g_ShadowView     [4];                                                                   \n"
    "  float4 g_ShadowViewProj [16];                                                                  \n"
    "};                                                                                               \n"
    "                                                                                                 \n"
    "Texture2D <float>   g_Z_Tex : register (t0);                       // the game's (its t6)       \n"
    "RWByteAddressBuffer g_Count : register (u0);                                                     \n"
    "                                                                                                 \n"
    "#define BINS 192                                                                                 \n"
    "#define BOX  (BINS + 8)  // per cascade 0-2: ~min x, max x, ~min y, max y (all cleared to 0)     \n"
    "                                                                                                 \n"
    "groupshared uint gs_bins [BINS];                                                                 \n"
    "groupshared uint gs_sky;                                                                         \n"
    "groupshared uint gs_lo, gs_hi;                                                                   \n"
    "groupshared uint gs_box  [12];                                                                   \n"
    "                                                                                                 \n"
    "// Floats as uints in the same order (for atomics)                                               \n"
    "uint Ordered (float f)                                                                           \n"
    "{                                                                                                \n"
    "  const uint u = asuint (f);                                                                     \n"
    "  return (u & 0x80000000) ? ~u : (u | 0x80000000);                                               \n"
    "}                                                                                                \n"
    "                                                                                                 \n"
    "[numthreads (16, 16, 1)]                                                                         \n"
    "void main (uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex)                              \n"
    "{                                                                                                \n"
    "  if (gi < BINS) gs_bins [gi] = 0;                                                               \n"
    "  if (gi < 12)   gs_box  [gi] = 0;                                                               \n"
    "  if (gi == 0) { gs_sky = 0; gs_lo = 0x7F800000; gs_hi = 0; }                                    \n"
    "                                                                                                 \n"
    "  GroupMemoryBarrierWithGroupSync ();                                                            \n"
    "                                                                                                 \n"
    "  const uint2 px = id.xy * g_Area.z + g_Area.z / 2;                                              \n"
    "                                                                                                 \n"
    "  if (all (px < g_Area.xy))                                                                      \n"
    "  {                                                                                              \n"
    "    const float raw = g_Z_Tex.Load (int3 (px, 0));                                               \n"
    "                                                                                                 \n"
    "    // The sky is as far as the camera sees (1.0)                                                \n"
    "    if (raw >= 0.9999 || ! (raw >= 0.0))                                                         \n"
    "      InterlockedAdd (gs_sky, 1);                                                                \n"
    "    else                                                                                         \n"
    "    {                                                                                            \n"
    "      const float depth = raw * g_CameraParam.y + g_CameraParam.x;                               \n"
    "      const uint  bin   = (uint) clamp ((log2 (max (depth, 0.001)) + 2.0) * 16.0, 0.0, BINS - 1.0); \n"
    "                                                                                                 \n"
    "      InterlockedAdd (gs_bins [bin], 1);                                                         \n"
    "      InterlockedMin (gs_lo, asuint (raw));                                                      \n"
    "      InterlockedMax (gs_hi, asuint (raw));                                                      \n"
    "                                                                                                 \n"
    "      // Where the point is, as the mask works it out (the game's VS: uv over the viewport)       \n"
    "      const float2 ndc   = float2 ((px.x + 0.5) / g_Area.x * 2.0 - 1.0,                          \n"
    "                                   1.0 - (px.y + 0.5) / g_Area.y * 2.0);                         \n"
    "      const float4 view  = float4 (depth * ndc.x / g_Scene [4].x, depth * ndc.y / g_Scene [5].y, \n"
    "                                   -depth, 1.0);                                                 \n"
    "      const float3 world = float3 (dot (view, g_Scene [12]), dot (view, g_Scene [13]),           \n"
    "                                   dot (view, g_Scene [14]));                                    \n"
    "                                                                                                 \n"
    "      // The 1st-3rd cascades each read the points up to their distance, and the next as they    \n"
    "      //   fade into it, from 3/4 of the one before's; where it is across and up the sun's view    \n"
    "      //     (the cascade's own axes, without the view's translation)                             \n"
    "      [unroll] for (uint c = 0; c < 3; ++c)                                                      \n"
    "      {                                                                                          \n"
    "        const float from = 0.75 * float4 (0.0, g_ShadowFarInv.xyz) [c];                         \n"
    "                                                                                                 \n"
    "        if (depth > from && depth <= g_ShadowFarInv [c])                                         \n"
    "        {                                                                                        \n"
    "          const float x = dot (world, normalize (g_ShadowViewProj [c * 4 + 0].xyz));             \n"
    "          const float y = dot (world, normalize (g_ShadowViewProj [c * 4 + 1].xyz));             \n"
    "                                                                                                 \n"
    "          InterlockedMax (gs_box [c * 4 + 0], ~Ordered (x));                                     \n"
    "          InterlockedMax (gs_box [c * 4 + 1],  Ordered (x));                                     \n"
    "          InterlockedMax (gs_box [c * 4 + 2], ~Ordered (y));                                     \n"
    "          InterlockedMax (gs_box [c * 4 + 3],  Ordered (y));                                     \n"
    "        }                                                                                        \n"
    "      }                                                                                          \n"
    "    }                                                                                            \n"
    "  }                                                                                              \n"
    "                                                                                                 \n"
    "  GroupMemoryBarrierWithGroupSync ();                                                            \n"
    "                                                                                                 \n"
    "  if (gi < BINS && gs_bins [gi] != 0)                                                            \n"
    "    g_Count.InterlockedAdd (gi * 4, gs_bins [gi]);                                               \n"
    "                                                                                                 \n"
    "  if (gi < 12 && gs_box [gi] != 0)                                                               \n"
    "  {                                                                                              \n"
    "    uint ignored;                                                                                \n"
    "    g_Count.InterlockedMax ((BOX + gi) * 4, gs_box [gi], ignored);                               \n"
    "  }                                                                                              \n"
    "                                                                                                 \n"
    "  if (gi == 0)                                                                                   \n"
    "  {                                                                                              \n"
    "    uint ignored;                                                                                \n"
    "    if (gs_sky != 0) g_Count.InterlockedAdd ((BINS + 0) * 4, gs_sky,  ignored);                  \n"
    "    if (gs_hi  != 0) g_Count.InterlockedMax ((BINS + 1) * 4, ~gs_lo,  ignored); // cleared to 0  \n"
    "    if (gs_hi  != 0) g_Count.InterlockedMax ((BINS + 2) * 4, gs_hi,   ignored);                  \n"
    "                                                                                                 \n"
    "    // The camera's depth range, for the log                                                     \n"
    "    if (all (id.xy == 0))                                                                        \n"
    "    {                                                                                            \n"
    "      g_Count.Store ((BINS + 3) * 4, asuint (g_CameraParam.x));                                  \n"
    "      g_Count.Store ((BINS + 4) * 4, asuint (g_CameraParam.y));                                  \n"
    "    }                                                                                            \n"
    "  }                                                                                              \n"
    "}                                                                                                \n";

struct far_shadow_view_s {
  SK_ComPtr <ID3D11ComputeShader>       cs;
  SK_ComPtr <ID3D11Buffer>              area;                             // g_Area
  SK_ComPtr <ID3D11Buffer>              counts;                           // the GPU's counts
  SK_ComPtr <ID3D11UnorderedAccessView> counts_uav;
  SK_ComPtr <ID3D11Buffer>              readback [FAR_SHADOW_VIEW_SLOTS];
  ULONG64                               copied   [FAR_SHADOW_VIEW_SLOTS] = { }; // frame, 0: free
  ID3D11Device*                         dev       = nullptr;              // not held
  UINT                                  area_now [3] = { };
  ULONG64                               last_frame = 0;
  bool                                  failed     = false;
  bool                                  logged     = false;

  // The last counts read back: how near and how far most of the view is (metres), and the
  //   frame they were counted in (the render thread writes, the frame's end reads)
  volatile float                        near_m   = 0.0f;
  volatile float                        far_m    = 0.0f;
  volatile ULONG64                      frame    = 0;
} static far_shadow_view;

// Where the visible part of each of the 1st-3rd cascades' slices is, as the GPU counted it:
//   bounds across and up the sun's view, without its translation (written at the readback on
//     the render thread, read where the game places the squares, on its own threads)
struct far_shadow_box_s {
  volatile LONG    seq          = 0;   // odd while written
  float            box   [3][4] = { }; // min x, max x, min y, max y
  bool             has   [3]    = { }; // any of the view in it
  volatile ULONG64 frame        = 0;   // counted in
} static far_shadow_box;

static constexpr UINT FAR_SHADOW_VIEW_BOX = FAR_SHADOW_VIEW_BINS + 8;

// The distance at the start of a bin, in metres
static float
SK_FAR_ShadowViewBinStart (UINT bin)
{
  return exp2f (static_cast <float> (bin) / 16.0f - 2.0f);
}

static bool
SK_FAR_CreateShadowViewResources (ID3D11Device* pDev)
{
  auto& v = far_shadow_view;

  v.cs         = nullptr;
  v.area       = nullptr;
  v.counts     = nullptr;
  v.counts_uav = nullptr;

  for ( UINT i = 0 ; i < FAR_SHADOW_VIEW_SLOTS ; ++i )
  {
    v.readback [i] = nullptr;
    v.copied   [i] = 0;
  }

  v.dev = pDev;
  memset (v.area_now, 0, sizeof (v.area_now));

  SK_ComPtr <ID3DBlob> code, errors;

  if (FAILED (SK_D3D_Compile (far_shadow_view_hlsl, sizeof (far_shadow_view_hlsl) - 1, "FAR_ShadowView",
                                nullptr, nullptr,
                                "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)))
  {
    SK_LOG0 ( ( L"Sun shadow cascades fitted to the view: could not compile the shader: %hs",
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "no compiler" ), L"FAR PlugIn" );
    return false;
  }

  D3D11_BUFFER_DESC area_desc = { };
  area_desc.ByteWidth = 16;
  area_desc.Usage     = D3D11_USAGE_DEFAULT;
  area_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

  D3D11_BUFFER_DESC count_desc = { };
  count_desc.ByteWidth = FAR_SHADOW_VIEW_COUNTERS * 4;
  count_desc.Usage     = D3D11_USAGE_DEFAULT;
  count_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
  count_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;

  D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = { };
  uav_desc.Format              = DXGI_FORMAT_R32_TYPELESS;
  uav_desc.ViewDimension       = D3D11_UAV_DIMENSION_BUFFER;
  uav_desc.Buffer.NumElements  = FAR_SHADOW_VIEW_COUNTERS;
  uav_desc.Buffer.Flags        = D3D11_BUFFER_UAV_FLAG_RAW;

  D3D11_BUFFER_DESC read_desc = { };
  read_desc.ByteWidth      = FAR_SHADOW_VIEW_COUNTERS * 4;
  read_desc.Usage          = D3D11_USAGE_STAGING;
  read_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

  bool ok =
    SUCCEEDED (pDev->CreateComputeShader       (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &v.cs.p)) &&
    SUCCEEDED (pDev->CreateBuffer              (&area_desc,  nullptr,   &v.area.p))       &&
    SUCCEEDED (pDev->CreateBuffer              (&count_desc, nullptr,   &v.counts.p))     &&
    SUCCEEDED (pDev->CreateUnorderedAccessView (v.counts.p,  &uav_desc, &v.counts_uav.p));

  for ( UINT i = 0 ; ok && i < FAR_SHADOW_VIEW_SLOTS ; ++i )
    ok = SUCCEEDED (pDev->CreateBuffer (&read_desc, nullptr, &v.readback [i].p));

  if (! ok)
    SK_LOG0 ( ( L"Sun shadow cascades fitted to the view: could not create the shader's resources" ), L"FAR PlugIn" );

  return ok;
}

// Counts read back: how near and how far most of the view is
static void
SK_FAR_ReadShadowView (const uint32_t* pCounts, ULONG64 frame)
{
  auto& v = far_shadow_view;

  uint64_t total = 0;

  for ( UINT i = 0 ; i < FAR_SHADOW_VIEW_BINS ; ++i )
    total += pCounts [i];

  float near_m = 0.0f,
        far_m  = 0.0f;

  // Not counted: all sky (or nothing drawn)
  if (total >= 64)
  {
    // The nearest and the farthest 0.5 % left out: a blade of grass in front of the camera, a
    //   speck of distant land through a gap
    const uint64_t skip = total / 200;

    uint64_t sum = 0;
    UINT     lo  = 0;

    for ( ; lo < FAR_SHADOW_VIEW_BINS - 1 ; ++lo )
    {
      sum += pCounts [lo];

      if (sum > skip)
        break;
    }

    sum     = 0;
    UINT hi = FAR_SHADOW_VIEW_BINS - 1;

    for ( ; hi > 0 ; --hi )
    {
      sum += pCounts [hi];

      if (sum > skip)
        break;
    }

    near_m = SK_FAR_ShadowViewBinStart (lo);
    far_m  = SK_FAR_ShadowViewBinStart (hi + 1);
  }

  v.near_m = near_m;
  v.far_m  = far_m;
  v.frame  = frame;

  // Back from the order the GPU compared them in
  auto Unordered = [](uint32_t u) -> float
  {
    const uint32_t bits = (u & 0x80000000u) ? (u & 0x7FFFFFFFu) : ~u;
    float          f    = 0.0f;
    memcpy (&f, &bits, sizeof (f));
    return f;
  };

  auto& b = far_shadow_box;

  InterlockedIncrement (&b.seq);

  for ( int c = 0 ; c < 3 ; ++c )
  {
    const uint32_t* pBox = &pCounts [FAR_SHADOW_VIEW_BOX + c * 4];

    b.has [c]     = pBox [1] != 0;
    b.box [c][0]  = Unordered (~pBox [0]);
    b.box [c][1]  = Unordered ( pBox [1]);
    b.box [c][2]  = Unordered (~pBox [2]);
    b.box [c][3]  = Unordered ( pBox [3]);
  }

  b.frame = frame;

  InterlockedIncrement (&b.seq);

  if (! v.logged)
  {
    v.logged = true;

    float lo_raw = 0.0f, hi_raw = 0.0f, cam_x = 0.0f, cam_y = 0.0f;

    const uint32_t lo_bits = ~pCounts [FAR_SHADOW_VIEW_BINS + 1]; // kept inverted

    memcpy (&lo_raw, &lo_bits,                            4);
    memcpy (&hi_raw, &pCounts [FAR_SHADOW_VIEW_BINS + 2], 4);
    memcpy (&cam_x,  &pCounts [FAR_SHADOW_VIEW_BINS + 3], 4);
    memcpy (&cam_y,  &pCounts [FAR_SHADOW_VIEW_BINS + 4], 4);

    SK_LOGi0 ( L"Sun shadow cascades fitted to the view: %llu points counted, %u of sky; depth %.6f - %.6f "
               L"(camera: %.4f + %.4f x depth); most of the view from %.2f to %.1f m",
                 total, pCounts [FAR_SHADOW_VIEW_BINS], lo_raw, hi_raw, cam_x, cam_y, near_m, far_m );
  }
}

// At every full-screen draw while the cascades are fitted to the view: if it is the game's sun
//   shadow mask, count its distances (once a frame), and read back counts the GPU is done with
void
SK_FAR_MeasureShadowView (ID3D11DeviceContext* pDevCtx)
{
  auto& v = far_shadow_view;

  if (v.failed || pDevCtx->GetType () != D3D11_DEVICE_CONTEXT_IMMEDIATE)
    return;

  const ULONG64 frame = SK_GetFramesDrawn ();

  if (frame == v.last_frame)
    return;

  SK_ComPtr <ID3D11PixelShader> pPS;

  if (! SK_FAR_IsShadowMaskDraw (pDevCtx, pPS))
    return;

  v.last_frame = frame;

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  if (pDev.p == nullptr)
    return;

  if (pDev.p != v.dev || v.cs.p == nullptr)
  {
    if (! SK_FAR_CreateShadowViewResources (pDev.p))
    {
      v.failed = true;
      return;
    }
  }

  // The counts the GPU is done with, the oldest first; the newest read wins
  int free_slot = -1;

  for ( int pass = 0 ; pass < (int)FAR_SHADOW_VIEW_SLOTS ; ++pass )
  {
    int     oldest   = -1;
    ULONG64 oldest_f = 0;

    for ( UINT i = 0 ; i < FAR_SHADOW_VIEW_SLOTS ; ++i )
    {
      if (v.copied [i] != 0 && (oldest == -1 || v.copied [i] < oldest_f))
      {
        oldest   = static_cast <int> (i);
        oldest_f = v.copied [i];
      }
    }

    if (oldest == -1)
      break;

    D3D11_MAPPED_SUBRESOURCE mapped = { };

    const HRESULT hr =
      pDevCtx->Map (v.readback [oldest].p, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);

    if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
      break;

    if (SUCCEEDED (hr))
    {
      SK_FAR_ReadShadowView (static_cast <const uint32_t *> (mapped.pData), oldest_f);
      pDevCtx->Unmap (v.readback [oldest].p, 0);
    }

    v.copied [oldest] = 0;
  }

  for ( UINT i = 0 ; i < FAR_SHADOW_VIEW_SLOTS ; ++i )
  {
    if (v.copied [i] == 0)
    {
      free_slot = static_cast <int> (i);
      break;
    }
  }

  // All still in use: the GPU is several frames behind; count again once one is read
  if (free_slot == -1)
    return;

  SK_ComPtr <ID3D11ShaderResourceView> depth;
  SK_ComPtr <ID3D11Buffer>             cam, scene, shadow;

  pDevCtx->PSGetShaderResources   (6,  1, &depth.p);
  pDevCtx->PSGetConstantBuffers   (13, 1, &cam.p);
  pDevCtx->PSGetConstantBuffers   (0,  1, &scene.p);
  pDevCtx->PSGetConstantBuffers   (10, 1, &shadow.p);

  if (depth.p == nullptr || cam.p == nullptr || scene.p == nullptr || shadow.p == nullptr)
    return;

  SK_ComPtr <ID3D11Resource> pDepthRes;
  depth->GetResource (&pDepthRes.p);

  D3D11_TEXTURE2D_DESC depth_desc = { };

  if (! SK_FAR_GetTex2DDesc (pDepthRes.p, &depth_desc))
    return;

  // The viewport's part of it
  UINT           num_vp = 1;
  D3D11_VIEWPORT vp     = { };
  pDevCtx->RSGetViewports (&num_vp, &vp);

  UINT width  = depth_desc.Width,
       height = depth_desc.Height;

  if (num_vp > 0 && vp.Width >= 1.0f && vp.Height >= 1.0f)
  {
    width  = std::min (width,  static_cast <UINT> (vp.Width));
    height = std::min (height, static_cast <UINT> (vp.Height));
  }

  // About 960 points across, whatever the resolution
  const UINT step = std::max (1u, (width + 480) / 960);

  const UINT area [4] = { width, height, step, 0 };

  if (memcmp (area, v.area_now, sizeof (v.area_now)) != 0)
  {
    pDevCtx->UpdateSubresource (v.area.p, 0, nullptr, area, 0, 0);
    memcpy (v.area_now, area, sizeof (v.area_now));
  }

  // The compute stage's state, kept
  SK_ComPtr <ID3D11ComputeShader>       old_cs;
  SK_ComPtr <ID3D11Buffer>              old_cb  [4];
  SK_ComPtr <ID3D11ShaderResourceView>  old_srv;
  SK_ComPtr <ID3D11UnorderedAccessView> old_uav;

  pDevCtx->CSGetShader               (&old_cs.p, nullptr, nullptr);
  pDevCtx->CSGetConstantBuffers      (0, 4, &old_cb [0].p);
  pDevCtx->CSGetShaderResources      (0, 1, &old_srv.p);
  pDevCtx->CSGetUnorderedAccessViews (0, 1, &old_uav.p);

  static constexpr UINT clear [4] = { 0, 0, 0, 0 };

  pDevCtx->ClearUnorderedAccessViewUint (v.counts_uav.p, clear);

  ID3D11Buffer* cbs [4] = { v.area.p, cam.p, scene.p, shadow.p };

  pDevCtx->CSSetShader               (v.cs.p, nullptr, 0);
  pDevCtx->CSSetConstantBuffers      (0, 4, cbs);
  pDevCtx->CSSetShaderResources      (0, 1, &depth.p);
  pDevCtx->CSSetUnorderedAccessViews (0, 1, &v.counts_uav.p, nullptr);

  _D3D11_Dispatch_Original ( pDevCtx, ((width  + step - 1) / step + 15) / 16,
                                      ((height + step - 1) / step + 15) / 16, 1 );

  ID3D11Buffer* keep_cb [4] = { old_cb [0].p, old_cb [1].p, old_cb [2].p, old_cb [3].p };

  pDevCtx->CSSetShader               (old_cs.p, nullptr, 0);
  pDevCtx->CSSetConstantBuffers      (0, 4, keep_cb);
  pDevCtx->CSSetShaderResources      (0, 1, &old_srv.p);
  pDevCtx->CSSetUnorderedAccessViews (0, 1, &old_uav.p, nullptr);

  pDevCtx->CopyResource (v.readback [free_slot].p, v.counts.p);
  v.copied [free_slot] = frame;
}

// How near and how far most of the view was a few frames ago (metres), if counted lately
static bool
SK_FAR_GetShadowView (float& near_m, float& far_m)
{
  const auto& v = far_shadow_view;

  const ULONG64 frame = v.frame;

  near_m = v.near_m;
  far_m  = v.far_m;

  return frame != 0 && frame + 30 >= SK_GetFramesDrawn () && far_m > 0.0f;
}

// Each of the 1st-3rd sun shadow cascades' squares fitted to the part of its slice of the view
//   that is in view (__FAR_ShadowAuto and __FAR_ShadowTight). The game makes each square as wide
//     as the view's diagonal at the cascade's distance, so that it holds the slice whichever way
//       the camera turns, centred on the slice as the sun sees it, then moves it to whole texels
//         (exe+780F46-781086, 2021+ code). A corridor, or a room seen through a gap, fills a small
//           part of that. Just before the texels, FAR moves the square onto what the GPU counted in
//             view in the slice (SK_FAR_MeasureShadowView, a few frames late: with a tenth to a fifth
//               more and a metre around it) and shrinks it, in quarter octaves of the game's width,
//                 at most 3 octaves, never past the game's square. It grows back at once; it shrinks
//                   once it could by two steps or more, for half a second while the camera moves (two
//                     while it is still). The last cascade, which holds everything else (the air the
//                       sun shafts are counted in, particles), stays as the game has it.
bool          __FAR_ShadowTight         = far_graphics_defaults.shadow_tight;
volatile bool far_shadow_camera_moves   = true;  // the render thread's, each frame

namespace
{
  struct far_shadow_square_s {
    // The function the copy calls (cleared at shutdown, before a reload frees this copy of FAR)
    float (*fit) (int cascade, float* pMin, const float* pView, float size) = nullptr;
  };

  far_shadow_square_s* far_shadow_square       = nullptr; // in the page next to the code
  int                  far_shadow_square_stage = 0;       // 0: not yet, 1: failed, 2: installed

  // Each cascade's square as last placed: FAR's width and the game's (for the overlay)
  volatile float       far_shadow_square_width [4][2] = { };
}

// Called by the game's code for each cascade (on its threads): pMin is the square's lower corner
//   ([rsp+70h], x, y, z), its upper corner 16 bytes below it ([rsp+60h]), pView the cascade's light
//     view, size the square's width; returns the new width
static float
SK_FAR_FitShadowSquare (int cascade, float* pMin, const float* pView, float size)
{
  float* pMax = pMin - 4;

  if (cascade < 0 || cascade > 3)
    return size;

  far_shadow_square_width [cascade][0] = size;
  far_shadow_square_width [cascade][1] = size;

  if ((! __FAR_ShadowAuto) || (! __FAR_ShadowTight) || cascade > 2 || (! (size > 0.0f)))
    return size;

  const int rule = SK_FAR_ShadowCascadesUsed ();

  if (rule == FAR_ShadowCascades_Game)
    return size;

  // The counts, whole (the render thread may be writing them)
  const auto& b   = far_shadow_box;
  float       box [4] = { };
  bool        has     = false;
  ULONG64     frame   = 0;
  bool        read    = false;

  for ( int tries = 0 ; tries < 16 && (! read) ; ++tries )
  {
    const LONG seq = b.seq;

    if (seq & 1)
    {
      YieldProcessor ();
      continue;
    }

    MemoryBarrier ();

    memcpy (box, b.box [cascade], sizeof (box));
    has   = b.has [cascade];
    frame = b.frame;

    MemoryBarrier ();

    read = (b.seq == seq);
  }

  if ((! read) || (! has) || frame == 0 || frame + 30 < SK_GetFramesDrawn ())
    return size;

  // The game's square, and what is in view in it
  const float gx0 = pMin [0], gx1 = pMax [0],
              gy0 = pMin [1], gy1 = pMax [1];

  const float x0 = std::max (box [0] + pView [12], gx0), x1 = std::min (box [1] + pView [12], gx1),
              y0 = std::max (box [2] + pView [13], gy0), y1 = std::min (box [3] + pView [13], gy1);

  if ((! (x1 > x0)) || (! (y1 > y0)) || (! (gx1 - gx0 > 0.0f)) || (! (gy1 - gy0 > 0.0f)))
    return size;

  // Sharpest fades each cascade into the next over the outer fifth of its square
  const float more = (rule == FAR_ShadowCascades_Sharpest) ? 1.2f : 1.1f;
  const float need = std::max (x1 - x0, y1 - y0) * more + 1.0f;

  const int steps =
    (need >= size) ? 0 : std::min (12, static_cast <int> (floorf (log2f (size / need) * 4.0f)));

  // The steps each cascade is held at, and since when it could have shrunk by two
  static int     held  [3] = { };
  static int64_t since [3] = { };

  const int64_t now   = SK_QueryPerf ().QuadPart;
  const int64_t delay = far_shadow_camera_moves ? SK_PerfFreq / 2 : SK_PerfFreq * 2;

  if (steps < held [cascade])
  {
    held  [cascade] = steps;
    since [cascade] = 0;
  }

  else if (steps >= held [cascade] + 2)
  {
    if (since [cascade] == 0)
      since [cascade] = now;

    else if (now - since [cascade] >= delay)
    {
      held  [cascade] = steps;
      since [cascade] = 0;
    }
  }

  else
    since [cascade] = 0;

  if (held [cascade] <= 0)
    return size;

  const float s    = size * exp2f (-0.25f * static_cast <float> (held [cascade]));
  const float half = 0.5f * s;

  // On what is in view, inside the game's square
  const float cx = std::clamp (0.5f * (x0 + x1), gx0 + half, std::max (gx0 + half, gx1 - half)),
              cy = std::clamp (0.5f * (y0 + y1), gy0 + half, std::max (gy0 + half, gy1 - half));

  pMin [0] = cx - half; pMax [0] = cx + half;
  pMin [1] = cy - half; pMax [1] = cy + half;

  far_shadow_square_width [cascade][0] = s;

  return s;
}

// The jump to FAR's square, at the game's  mulss xmm6,[1/1024]  (the square's width to its texel
//   for the snap), 0xB8 bytes after the width's call: at that point [rsp+70h] and [rsp+60h] hold
//     the square, xmm6 its width, r14 the cascade, rsi the game's shadow object (the cascade's light
//       view at +2B0h + 64 * cascade), and nothing that the call may change is in use. Once, while
//         the cascades are fitted to the view.
void
SK_FAR_InstallShadowSquareFit (void)
{
  if (far_shadow_square_stage != 0 || game_state.pShadowSizeCall == nullptr)
    return;

  far_shadow_square_stage = 1;

  BYTE* pCode = game_state.pShadowSizeCall + 0xB8;

  //   mulss  xmm6,[rip+disp32]    movss  [rsp+20h],xmm11       movaps xmm3,xmm11
  static constexpr BYTE expect [] = {
    0xF3, 0x0F, 0x59, 0x35, 0x00, 0x00, 0x00, 0x00, 0xF3, 0x44, 0x0F, 0x11, 0x5C, 0x24, 0x20, 0x41, 0x0F, 0x28, 0xDB
  };

  for ( size_t i = 0 ; i < sizeof (expect) ; ++i )
  {
    if ((i < 4 || i >= 8) && pCode [i] != expect [i])
    {
      dll_log->Log (L"[ FARState ]  Sun shadow squares: the game's code at %08zX is not as expected",
                      reinterpret_cast <uintptr_t> (pCode) - game_state.uiBaseAddr);
      return;
    }
  }

  int32_t disp = 0;
  memcpy (&disp, pCode + 4, sizeof (disp));

  const float* pTexel = reinterpret_cast <const float *> (pCode + 8 + disp);

  // 1/1024 (and the 8 bytes written at once must not cross a cache line)
  if (*pTexel != 1.0f / 1024.0f || (reinterpret_cast <uintptr_t> (pCode) & 63) > 56)
  {
    dll_log->Log (L"[ FARState ]  Sun shadow squares: the game's code at %08zX is not as expected",
                    reinterpret_cast <uintptr_t> (pCode) - game_state.uiBaseAddr);
    return;
  }

  BYTE* pPages = SK_FAR_AllocNear (pCode, 8192);

  if (pPages == nullptr)
    return;

  auto* square = reinterpret_cast <far_shadow_square_s *> (pPages);

  square->fit = SK_FAR_FitShadowSquare;

  BYTE* const pCopy = pPages + 4096;
  BYTE*       p     = pCopy;

  auto emit   = [&](std::initializer_list <BYTE> bytes) { for (BYTE b : bytes) *p++ = b; };
  auto emit64 = [&](uint64_t v)                         { memcpy (p, &v, 8); p += 8; };
  auto rip    = [&](const void* target)
  {
    const int32_t rel =
      static_cast <int32_t> ( reinterpret_cast <intptr_t> (target) -
                             (reinterpret_cast <intptr_t> (p) + 4) );
    memcpy (p, &rel, 4); p += 4;
  };

  emit ({ 0x48, 0x8B, 0x05 }); rip (&square->fit);          // mov    rax,[fit]
  emit ({ 0x48, 0x85, 0xC0 });                              // test   rax,rax
  emit ({ 0x74, 0x00 }); BYTE* toSnap = p - 1;              // jz     snap
  emit ({ 0x44, 0x89, 0xF1 });                              // mov    ecx,r14d             (cascade)
  emit ({ 0x48, 0x8D, 0x54, 0x24, 0x70 });                  // lea    rdx,[rsp+70h]        (lower corner)
  emit ({ 0x4D, 0x89, 0xF0 });                              // mov    r8,r14
  emit ({ 0x49, 0xC1, 0xE0, 0x06 });                        // shl    r8,6
  emit ({ 0x4E, 0x8D, 0x84, 0x06, 0xB0, 0x02, 0x00, 0x00 });// lea    r8,[rsi+r8+2B0h]     (light view)
  emit ({ 0x0F, 0x28, 0xDE });                              // movaps xmm3,xmm6            (width)
  emit ({ 0x48, 0x83, 0xEC, 0x20 });                        // sub    rsp,20h              (aligned: 0 mod 16)
  emit ({ 0xFF, 0xD0 });                                    // call   rax
  emit ({ 0x48, 0x83, 0xC4, 0x20 });                        // add    rsp,20h
  emit ({ 0x0F, 0x28, 0xF0 });                              // movaps xmm6,xmm0
  *toSnap = static_cast <BYTE> (p - (toSnap + 1));          // snap:
  emit ({ 0x48, 0xB8 }); emit64 (reinterpret_cast <uint64_t> (pTexel)); // mov rax,&(1/1024)
  emit ({ 0xF3, 0x0F, 0x59, 0x30 });                        // mulss  xmm6,[rax]
  emit ({ 0xFF, 0x25, 0, 0, 0, 0 }); emit64 (reinterpret_cast <uint64_t> (pCode + 8)); // jmp back

  DWORD dwOldProt = 0;

  VirtualProtect        (pCopy, 4096, PAGE_EXECUTE_READ, &dwOldProt);
  FlushInstructionCache (GetCurrentProcess (), pCopy, 4096);

  if (! VirtualProtect (pCode, 8, PAGE_EXECUTE_READWRITE, &dwOldProt))
    return;

  // jmp rel32 to the copy, and 3 nops, in place of the mulss: 8 bytes at once
  LONG64 before = 0;
  memcpy (&before, pCode, sizeof (before));

  BYTE jump [8] = { 0xE9, 0, 0, 0, 0, 0x0F, 0x1F, 0x00 };

  const int32_t rel_copy =
    static_cast <int32_t> (reinterpret_cast <intptr_t> (pCopy) -
                           reinterpret_cast <intptr_t> (pCode + 5));

  memcpy (jump + 1, &rel_copy, sizeof (rel_copy));

  LONG64 after = 0;
  memcpy (&after, jump, sizeof (after));

  InterlockedCompareExchange64 (reinterpret_cast <volatile LONG64 *> (pCode), after, before);
  FlushInstructionCache        (GetCurrentProcess (), pCode, 8);

  VirtualProtect (pCode, 8, dwOldProt, &dwOldProt);

  far_shadow_square       = square;
  far_shadow_square_stage = 2;

  dll_log->Log ( L"[ FARState ]  Sun shadow squares at %08zX now jump to %p",
                   reinterpret_cast <uintptr_t> (pCode) - game_state.uiBaseAddr, pCopy );
}

// Before a reload: the game's code no longer calls into this copy of FAR (its bytes go back too)
void
SK_FAR_Shadows_Shutdown (void)
{
  if (far_shadow_square != nullptr)
    InterlockedExchangePointer (reinterpret_cast <void* volatile *> (&far_shadow_square->fit), nullptr);
}

// Every frame (SK's plug-in window hook): the overlay over the screen, and what its colours are
void
SK_FAR_DrawShadowCascadeOverlayImGui (void)
{
  auto& state = far_shadow_mask;

  if ((! __FAR_ShadowCascadeOverlay) || state.overlay_srv.p == nullptr)
    return;

  // Drawn this frame or the last (none while the game draws no sun shadows)
  if (SK_GetFramesDrawn () > state.overlay_frame + 1)
    return;

  auto& rb = SK_GetCurrentRenderBackend ();

  if (rb.api != SK_RenderAPI::D3D11)
    return;

  SK_ComQIPtr <ID3D11Device> pDev (rb.device);

  if (pDev.p != state.overlay_dev)
    return;

  const ImVec2 size = ImGui::GetIO ().DisplaySize;
  ImDrawList*  draw = ImGui::GetBackgroundDrawList ();

  draw->AddImage ( (ImTextureID)state.overlay_srv.p, ImVec2 (0.0f, 0.0f), size,
                     ImVec2 (0.0f, 0.0f), ImVec2 (state.overlay_uv [0], state.overlay_uv [1]),
                       IM_COL32 (255, 255, 255, 140) );

  // What the colours are
  static constexpr ImU32 colors [4] = {
    IM_COL32 (255,  64,  51, 255), IM_COL32 ( 64, 217,  64, 255),
    IM_COL32 ( 64, 128, 255, 255), IM_COL32 (255, 217,  38, 255)
  };

  const float  line = ImGui::GetTextLineHeightWithSpacing ();
  const ImVec2 at (size.x * 0.02f, size.y * 0.70f);

  char text [256] = { };

  auto Text = [&](ImVec2 pos, ImU32 color, const char* str)
  {
    draw->AddText (ImVec2 (pos.x + 1.0f, pos.y + 1.0f), IM_COL32 (0, 0, 0, 220), str);
    draw->AddText (pos,                                 color,                   str);
  };

  static constexpr const char* titles [] = {
    "Sun shadow cascades: the game's choice",
    "Sun shadow cascades: by distance",
    "Sun shadow cascades: sharpest (the game's choice, with every caster in every cascade)"
  };

  Text (at, IM_COL32_WHITE, titles [std::clamp (state.overlay_rule, 0, 2)]);

  float from = 0.0f;

  for ( int i = 0 ; i < 4 ; ++i )
  {
    const ImVec2 pos (at.x, at.y + line * (i + 1));

    draw->AddRectFilled (ImVec2 (pos.x, pos.y + 2.0f), ImVec2 (pos.x + line - 4.0f, pos.y + line - 2.0f), colors [i]);

    snprintf ( text, sizeof (text), "Cascade %d: %.1f - %.1f m from the camera%s", i, from, state.overlay_far [i],
                 state.overlay_rule != FAR_ShadowCascades_Distance && i < 3 ?
                   " (and beyond, as far as its square reaches)" : "" );

    // Its square, as fitted to what is in view
    if (far_shadow_square_stage == 2 && __FAR_ShadowAuto && __FAR_ShadowTight)
    {
      const size_t len = strlen (text);

      snprintf ( text + len, sizeof (text) - len, "; square %.1f m wide (the game's %.1f m)",
                   far_shadow_square_width [i][0], far_shadow_square_width [i][1] );
    }

    Text (ImVec2 (pos.x + line + 2.0f, pos.y), IM_COL32_WHITE, text);

    from = state.overlay_far [i];
  }

  Text ( ImVec2 (at.x, at.y + line * 5), IM_COL32 (210, 210, 210, 255),
           "Mixed colours: fading from one cascade into the next.  Darker: in shadow." );

  float near_m = 0.0f,
        far_m  = 0.0f;

  if (__FAR_ShadowAuto && SK_FAR_GetShadowView (near_m, far_m))
  {
    snprintf ( text, sizeof (text), "Fitted to the view: most of it from %.1f to %.1f m from the camera%s",
                 near_m, far_m, (__FAR_ShadowTight && far_shadow_square_stage == 2) ?
                                  "; the 1st-3rd squares on what is in view" : "" );

    Text (ImVec2 (at.x, at.y + line * 6), IM_COL32 (210, 210, 210, 255), text);
  }
}

// Graphics > Shadows: the control panel (in the control panel's order; true when a setting changed)
bool
SK_FAR_Shadows_DrawSettings (void)
{
  const bool advanced = SK_FAR_ShowAdvancedSettings ();
  bool       changed  = false;

  UNREFERENCED_PARAMETER (advanced);

  if (! game_state.is2017 ())
  {
    if (SK_FAR_SubHeader ("Shadows"))
    {
      ImGui::TreePush ("");

      int shadow_res = (__FAR_ShadowScale >= 8) ? 3 : (__FAR_ShadowScale >= 4) ? 2 :
                       (__FAR_ShadowScale >= 2) ? 1 : 0;

      if ( ImGui::Combo ( "Sun Shadow Resolution", &shadow_res, "2048x2048 (Game Default)\0"
                                                                "4096x4096\0"
                                                                "8192x8192\0"
                                                                "16384x16384\0\0", 4 ) )
      {
        changed = true;

        __FAR_ShadowScale = 1 << shadow_res;

        far_shadow_scale->store (__FAR_ShadowScale);
      }

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("Sharper shadows of characters and objects at the cost of GPU time and VRAM "
                           "(64 MiB at 4096, 256 MiB at 8192, 1 GiB at 16384 per target, two targets).\n\n"
                           "Takes effect when the game is restarted.");

      if (__FAR_ShadowScale > 1 || __FAR_ShadowScaleUsed > 1)
      {
        if (ImGui::Checkbox ("Sharper Shadows with Higher Resolution", &__FAR_ShadowSharpen))
        {
          changed = true;

          far_shadow_sharpen->store (__FAR_ShadowSharpen);
        }

        if (ImGui::IsItemHovered ())
          SK_FAR_SetTooltip ("The game blurs shadow edges by a few texels of its 2048x2048 shadow map.\n\n"
                             "On:  the blur shrinks with the resolution, for sharper shadow edges.\n"
                             "Off: the shadows keep the game's softness, only smoother.");
      }

      if (game_state.pShadowFitDiag != nullptr)
      {
        if (ImGui::Checkbox ("Fix Distant Shadows Cut Off at an Angle", &__FAR_ShadowFit))
        {
          changed = true;

          far_shadow_fit->store (__FAR_ShadowFit);
        }

        if (ImGui::IsItemHovered ())
          SK_FAR_SetTooltip ("The game makes each shadow cascade too narrow for the part of the view it "
                             "covers, so shadows at the sides of the screen end along a straight line. "
                             "Fixing it covers the whole view, with each cascade 20-40%% larger (a little "
                             "softer shadows; a higher Sun Shadow Resolution makes up for it).");
      }

      if (game_state.pShadowSizeCall != nullptr)
      {
        if (ImGui::Checkbox ("Steady Shadows While the Camera Zooms", &__FAR_ShadowSteady))
        {
          changed = true;

          far_shadow_steady->store (__FAR_ShadowSteady);
        }

        if (ImGui::IsItemHovered ())
          SK_FAR_SetTooltip ("The game sizes each shadow cascade to the view, so when the camera zooms (in "
                             "cutscenes, or entering some rooms) every cascade is drawn at a new scale each "
                             "frame and fine shadows, a tree's leaves, shimmer. Holds each cascade's size while "
                             "the camera zooms, changing it a few times in steps (a little softer meanwhile), "
                             "and goes back to the game's the next time the camera moves after the zoom, "
                             "where the change is lost in the motion.");
      }

      int cascades = SK_FAR_ShadowCascadesUsed ();

      // Sharpest only where the game's caster test was found
      const char* choices = (game_state.pShadowCascadeCasters != nullptr) ?
        "Game Default\0By Distance\0Sharpest\0\0" : "Game Default\0By Distance\0\0";

      if (ImGui::Combo ("Sun Shadow Cascades", &cascades, choices, 3))
      {
        changed = true;

        __FAR_ShadowCascades = cascades;

        far_shadow_cascades->store (__FAR_ShadowCascades);
      }

      if (ImGui::IsItemHovered ())
        SK_FAR_SetTooltip ("Which of the four shadow cascades each point reads; the nearer ones are sharper.\n\n"
                           "Game Default: the nearest whose square seen from the sun holds it. But each cascade "
                           "only has the objects that cast shadows up to its distance from the camera, so "
                           "shadows beyond that end along slanted lines, and come and go as the camera moves.\n\n"
                           "By Distance: by distance from the camera, each cascade fading into the next over "
                           "the last quarter of its distance. How sharp shadows are depends only on that.\n\n"
                           "Sharpest: the game's choice, with every object drawn into every nearer cascade too, "
                           "each cascade fading into the next towards the edge of its square. Sharper further "
                           "out, mostly towards and away from the sun, but where shadows soften follows the "
                           "sun's direction (slanted lines). Draws more shadows (0.1 ms per frame on an "
                           "RTX 4090 in the city).");

      if (game_state.pShadowFarCopy != nullptr)
      {
        ImGui::BeginDisabled (SK_FAR_ShadowCascadesUsed () == FAR_ShadowCascades_Game);

        int finest = (__FAR_ShadowNearDistance >= 30) ? 4 : (__FAR_ShadowNearDistance >= 20) ? 3 :
                     (__FAR_ShadowNearDistance >= 15) ? 2 : (__FAR_ShadowNearDistance >= 10) ? 1 : 0;

        if ( ImGui::Combo ( "Finest Sun Shadows Up To", &finest, "Game Default\0"
                                                                "10 m\0"
                                                                "15 m\0"
                                                                "20 m\0"
                                                                "30 m\0\0", 5 ) )
        {
          static constexpr int distances [] = { 0, 10, 15, 20, 30 };

          changed = true;

          __FAR_ShadowNearDistance = distances [finest];

          far_shadow_near->store (__FAR_ShadowNearDistance);
        }

        if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
          SK_FAR_SetTooltip ("How far from the camera the 1st shadow cascade, the sharpest, reaches (the game's: "
                             "5-15 m, 5 m in the city). With Sun Shadow Cascades at By Distance, it reaches that "
                             "far whichever way the camera looks.\n\n"
                             "Its shadow map is the same size whatever its distance, so the further it reaches, "
                             "the softer its shadows, the characters' own among them: about 2 mm per texel at "
                             "5 m, 5 mm at 10 m and 14 mm at 30 m (Sun Shadow Resolution 8192x8192; twice that "
                             "at 4096x4096). The 2nd and 3rd cascades then reach at least 2 and 4 times as far.\n\n"
                             "Not with Sun Shadow Cascades at Game Default.");

        int sharp = __FAR_ShadowAuto                    ? 5 :
                    (__FAR_ShadowSharpDistance >= 60) ? 4 : (__FAR_ShadowSharpDistance >= 45) ? 3 :
                    (__FAR_ShadowSharpDistance >= 30) ? 2 : (__FAR_ShadowSharpDistance >= 20) ? 1 : 0;

        if ( ImGui::Combo ( "Sharp Sun Shadows Up To", &sharp, "Game Default\0"
                                                               "20 m\0"
                                                               "30 m\0"
                                                               "45 m\0"
                                                               "60 m\0"
                                                               "As Far as the View Reaches\0\0", 6 ) )
        {
          static constexpr int distances [] = { 0, 20, 30, 45, 60 };

          changed = true;

          // Fitted to the view: the distance is kept for the frames before the view is counted
          __FAR_ShadowAuto = (sharp == 5);

          if (! __FAR_ShadowAuto)
          {
            __FAR_ShadowSharpDistance = distances [sharp];

            far_shadow_sharp->store (__FAR_ShadowSharpDistance);
          }

          far_shadow_auto->store (__FAR_ShadowAuto);
        }

        if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
          SK_FAR_SetTooltip ("How far from the camera the sharp shadows reach, before they fade over another "
                             "third of that distance into the last cascade, which is much softer (with Sun "
                             "Shadow Cascades at Sharpest, also as far as their squares reach beyond it).\n\n"
                             "Every cascade has a shadow map of the same size, so the closer the nearer ones "
                             "end, the sharper their shadows. The nearest (Finest Sun Shadows Up To) and the "
                             "last (Sun Shadow Distance) are set on their own.\n\n"
                             "As Far as the View Reaches: measured on the GPU every frame, and the cascades "
                             "share what is in view evenly, by ratio: in a corridor the nearer three cover it all "
                             "and stay short; over open land all four share it, up to the Sun Shadow Distance. "
                             "The 1st then reaches at most Finest Sun Shadows Up To. Changes in steps, at once "
                             "when the view reaches further, otherwise once it has for a moment, mostly while "
                             "the camera moves.\n\n"
                             "Not with Sun Shadow Cascades at Game Default.");

        if (__FAR_ShadowAuto && game_state.pShadowSizeCall != nullptr)
        {
          ImGui::TreePush ("");

          if (ImGui::Checkbox ("Fit Each Cascade's Square to What Is in View", &__FAR_ShadowTight))
          {
            changed = true;

            far_shadow_tight->store (__FAR_ShadowTight);
          }

          if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
            SK_FAR_SetTooltip ("The game makes each cascade's shadow map cover a square as wide as the view at "
                               "its distance, whichever way the camera looks; in a corridor, or looking at a wall, "
                               "little of that is in view. Moves the 1st-3rd cascades' squares onto what is, and "
                               "shrinks them to it (up to 8x sharper), in steps: at once when more comes into "
                               "view, otherwise once it could shrink by two steps for a moment. What comes into "
                               "view during a fast turn is read from the next cascade for a few frames.");

          ImGui::TreePop ();
        }

        ImGui::EndDisabled ();
      }

      if (game_state.pShadowFarSplit != nullptr)
      {
        int dist = (__FAR_ShadowDistance >= 300) ? 4 : (__FAR_ShadowDistance >= 250) ? 3 :
                   (__FAR_ShadowDistance >= 200) ? 2 : (__FAR_ShadowDistance >= 150) ? 1 : 0;

        if ( ImGui::Combo ( "Sun Shadow Distance", &dist, "1x (Game Default)\0"
                                                           "1.5x\0"
                                                           "2x\0"
                                                           "2.5x\0"
                                                           "3x\0\0", 5 ) )
        {
          changed = true;

          __FAR_ShadowDistance = 100 + 50 * dist;

          far_shadow_dist->store (__FAR_ShadowDistance);
        }

        if (ImGui::IsItemHovered ())
          SK_FAR_SetTooltip ("How far ahead of the camera the sun casts shadows (160 m in the city). "
                             "Shadows of distant buildings no longer come and go as the camera turns.\n\n"
                             "The three farther shadow cascades grow, evenly spaced from the first, "
                             "so their shadows get softer; a higher Sun Shadow Resolution makes up "
                             "for it. The nearest, with the characters' shadows, stays as it is.");
      }

      if (game_state.pShadowNoCast != nullptr)
      {
        if ( ImGui::Combo ( "Extra Shadow Casters", &__FAR_ShadowCasters, "None (Game Default)\0"
                                                                          "Map Geometry\0"
                                                                          "All Objects\0\0", 3 ) )
        {
          changed = true;

          far_shadow_casters->store (__FAR_ShadowCasters);
        }

        if (ImGui::IsItemHovered ())
          SK_FAR_SetTooltip ("The game leaves some objects out of the sun shadows, among them the low-detail "
                             "buildings drawn beyond the area around the camera that is loaded in full detail. "
                             "Their shadows then appear and disappear as that area moves while walking.\n\n"
                             "Map Geometry lets the city's own geometry cast shadows; All Objects also "
                             "includes the few props the game leaves out. Both add shadow drawing work.");
      }

      ImGui::TreePop ();
    }
  }

  return changed;
}
