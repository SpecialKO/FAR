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
//      that first writes those of __FAR_ShadowFars that are set over the game's. It is installed
//        like the others: a 2-byte jmp over both moves first (the frame keeps last frame's
//          distances), then a frame later the 14-byte jump, its first two bytes last.

// Every frame: the distances for that code, from the 1st and last as the game set them last
//   frame (they change only with the area or the settings)
void
SK_FAR_SetShadowSharp (void)
{
  const volatile float* pFar = game_state.pShadowFars;

  float fars [3] = { };

  const bool sharp = __FAR_ShadowSharpDistance > 0;
  const bool near_ = __FAR_ShadowNearDistance  > 0;

  if ( pFar != nullptr && (sharp || near_) &&
       SK_FAR_ShadowCascadesUsed () != FAR_ShadowCascades_Game )
  {
    const float last  = pFar [3];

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
    emit ({ 0x48, 0xB8 }); emit64 (pFARs);         // mov    rax,&__FAR_ShadowFars
    emit ({ 0x0F, 0x10, 0x00 });                   // movups xmm0,[rax]       (FAR's, 0: the game's)
    emit ({ 0x48, 0xB8 }); emit64 (pFar);          // mov    rax,1st's far
    emit ({ 0x0F, 0x10, 0x08 });                   // movups xmm1,[rax]       (the game's)
    emit ({ 0x0F, 0x57, 0xD2 });                   // xorps  xmm2,xmm2
    emit ({ 0x0F, 0xC2, 0xD0, 0x01 });             // cmpltps xmm2,xmm0       (FAR's set: all ones)
    emit ({ 0x0F, 0x54, 0xC2 });                   // andps  xmm0,xmm2
    emit ({ 0x0F, 0x55, 0xD1 });                   // andnps xmm2,xmm1
    emit ({ 0x0F, 0x56, 0xD0 });                   // orps   xmm2,xmm0        (FAR's, else the game's)
    emit ({ 0x0F, 0x11, 0x10 });                   // movups [rax],xmm2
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
    "  const float4 bias  = g_ShadowFarInv * g_DepthOffset * 0.1;                                     \n"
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
    "  //     the last fifth of the way out to the edge of its square                                 \n"
    "  if (c < 3 && inbox [c + 1])                                                                    \n"
    "  {                                                                                              \n"
    "#if RULE == 1                                                                                    \n"
    "    const float far  = g_ShadowFarInv [c];                                                       \n"
    "    const float fade = saturate ((depth - far * 0.75) / (far * 0.25));                           \n"
    "#else                                                                                            \n"
    "    const float fade = saturate ((max (abs (q [c].x), abs (q [c].y)) - 0.8) / 0.19);             \n"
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
  SK_ComPtr <ID3D11PixelShader> ps     [6];
  bool                          failed [6] = { };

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

  if (state.ps [variant].p != nullptr || state.failed [variant])
    return state.ps [variant].p;

  state.failed [variant] = true;

  static constexpr const char* rules [] = { "0", "1", "2" };

  const D3D_SHADER_MACRO defines [] = {
    { "OVERLAY", overlay ? "1" : "0" },
    { "RULE",    rules [rule]        }, { nullptr, nullptr }
  };

  SK_ComPtr <ID3DBlob> code, errors;

  if (FAILED (SK_D3D_Compile (far_shadow_mask_hlsl, sizeof (far_shadow_mask_hlsl) - 1, "FAR_ShadowMask",
                                defines, nullptr,
                                "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)))
  {
    SK_LOG0 ( ( L"Could not compile the shadow mask shader (%d): %hs", variant,
                  errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ())
                                      : "no compiler" ), L"FAR PlugIn" );
    return nullptr;
  }

  if (FAILED (pDev->CreatePixelShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &state.ps [variant].p)))
  {
    SK_LOG0 ( ( L"Could not create the shadow mask shader (%d)", variant ), L"FAR PlugIn" );
    return nullptr;
  }

  state.failed [variant] = false;

  return state.ps [variant].p;
}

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

  if (rule == FAR_ShadowCascades_Game || state.failed [rule])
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

  char text [128] = { };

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

    Text (ImVec2 (pos.x + line + 2.0f, pos.y), IM_COL32_WHITE, text);

    from = state.overlay_far [i];
  }

  Text ( ImVec2 (at.x, at.y + line * 5), IM_COL32 (210, 210, 210, 255),
           "Mixed colours: fading from one cascade into the next.  Darker: in shadow." );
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

      int shadow_res = (__FAR_ShadowScale >= 4) ? 2 : (__FAR_ShadowScale >= 2) ? 1 : 0;

      if ( ImGui::Combo ( "Sun Shadow Resolution", &shadow_res, "2048x2048 (Game Default)\0"
                                                                "4096x4096\0"
                                                                "8192x8192\0\0", 3 ) )
      {
        changed = true;

        __FAR_ShadowScale = (shadow_res == 2) ? 4 : (shadow_res == 1) ? 2 : 1;

        far_shadow_scale->store (__FAR_ShadowScale);
      }

      if (ImGui::IsItemHovered ())
        ImGui::SetTooltip ("Sharper shadows of characters and objects at the cost of GPU time and VRAM\n"
                           "(64 MiB at 4096, 256 MiB at 8192 per target, two targets).\n\n"
                           "Takes effect when the game is restarted.");

      if (__FAR_ShadowScale > 1 || __FAR_ShadowScaleUsed > 1)
      {
        if (ImGui::Checkbox ("Sharper Shadows with Higher Resolution", &__FAR_ShadowSharpen))
        {
          changed = true;

          far_shadow_sharpen->store (__FAR_ShadowSharpen);
        }

        if (ImGui::IsItemHovered ())
          ImGui::SetTooltip ("The game blurs shadow edges by a few texels of its 2048x2048 shadow map.\n\n"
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
          ImGui::SetTooltip ("The game makes each shadow cascade too narrow for the part of the view it\n"
                             "covers, so shadows at the sides of the screen end along a straight line.\n"
                             "Fixing it covers the whole view, with each cascade 20-40%% larger (a little\n"
                             "softer shadows; a higher Sun Shadow Resolution makes up for it).");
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
        ImGui::SetTooltip ("Which of the four shadow cascades each point reads; the nearer ones are sharper.\n\n"
                           "Game Default: the nearest whose square seen from the sun holds it. But each cascade\n"
                           "  only has the objects that cast shadows up to its distance from the camera, so\n"
                           "  shadows beyond that end along slanted lines, and come and go as the camera moves.\n\n"
                           "By Distance: by distance from the camera, each cascade fading into the next over\n"
                           "  the last quarter of its distance. How sharp shadows are depends only on that.\n\n"
                           "Sharpest: the game's choice, with every object drawn into every nearer cascade too,\n"
                           "  each cascade fading into the next towards the edge of its square. Sharper further\n"
                           "  out, mostly towards and away from the sun, but where shadows soften follows the\n"
                           "  sun's direction (slanted lines). Draws more shadows (0.1 ms per frame on an\n"
                           "  RTX 4090 in the city).");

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
          ImGui::SetTooltip ("How far from the camera the 1st shadow cascade, the sharpest, reaches (the game's:\n"
                             "5-15 m, 5 m in the city). With Sun Shadow Cascades at By Distance, it reaches that\n"
                             "far whichever way the camera looks.\n\n"
                             "Its shadow map is the same size whatever its distance, so the further it reaches,\n"
                             "the softer its shadows, the characters' own among them: about 2 mm per texel at\n"
                             "5 m, 5 mm at 10 m and 14 mm at 30 m (Sun Shadow Resolution 8192x8192; twice that\n"
                             "at 4096x4096). The 2nd and 3rd cascades then reach at least 2 and 4 times as far.\n\n"
                             "Not with Sun Shadow Cascades at Game Default.");

        int sharp = (__FAR_ShadowSharpDistance >= 60) ? 4 : (__FAR_ShadowSharpDistance >= 45) ? 3 :
                    (__FAR_ShadowSharpDistance >= 30) ? 2 : (__FAR_ShadowSharpDistance >= 20) ? 1 : 0;

        if ( ImGui::Combo ( "Sharp Sun Shadows Up To", &sharp, "Game Default\0"
                                                               "20 m\0"
                                                               "30 m\0"
                                                               "45 m\0"
                                                               "60 m\0\0", 5 ) )
        {
          static constexpr int distances [] = { 0, 20, 30, 45, 60 };

          changed = true;

          __FAR_ShadowSharpDistance = distances [sharp];

          far_shadow_sharp->store (__FAR_ShadowSharpDistance);
        }

        if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
          ImGui::SetTooltip ("How far from the camera the sharp shadows reach, before they fade over another\n"
                             "third of that distance into the last cascade, which is much softer (with Sun\n"
                             "Shadow Cascades at Sharpest, also as far as their squares reach beyond it).\n\n"
                             "Every cascade has a shadow map of the same size, so the closer the nearer ones\n"
                             "end, the sharper their shadows. The nearest (Finest Sun Shadows Up To) and the\n"
                             "last (Sun Shadow Distance) are set on their own.\n\n"
                             "Not with Sun Shadow Cascades at Game Default.");

        ImGui::EndDisabled ();
      }

      ImGui::Checkbox ("Show Shadow Cascades", &__FAR_ShadowCascadeOverlay);

      if (ImGui::IsItemHovered ())
        ImGui::SetTooltip ("Debug: colours the screen by the shadow cascade each pixel reads: red, green, blue\n"
                           "and yellow for the 1st to the 4th (the nearest to the farthest), mixed where one fades\n"
                           "into the next, darker in shadow, as Sun Shadow Cascades picks them. Not saved.");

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
          ImGui::SetTooltip ("How far ahead of the camera the sun casts shadows (160 m in the city).\n"
                             "Shadows of distant buildings no longer come and go as the camera turns.\n\n"
                             "The three farther shadow cascades grow, evenly spaced from the first,\n"
                             "so their shadows get softer; a higher Sun Shadow Resolution makes up\n"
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
          ImGui::SetTooltip ("The game leaves some objects out of the sun shadows, among them the low-detail\n"
                             "buildings drawn beyond the area around the camera that is loaded in full detail.\n"
                             "Their shadows then appear and disappear as that area moves while walking.\n\n"
                             "Map Geometry lets the city's own geometry cast shadows; All Objects also\n"
                             "includes the few props the game leaves out. Both add shadow drawing work.");
      }

      ImGui::TreePop ();
    }
  }

  return changed;
}
