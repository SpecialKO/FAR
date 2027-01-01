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
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
//

//
// NieR:Automata - Pod on the Controller's Speaker (part of the FAR plug-in)
//
//   The Pod's voice, the sounds of its window, and whoever calls over it (6O, 21O, the Commander ...)
//     come out of the speaker of a DualSense or a DualShock 4, on a USB cable or on Sony's wireless
//       adaptor.  Everything else stays where it is.  Without such a controller, or with headphones in
//         its jack, the game plays all of it itself, as always.
//
//   Which sounds.  The game's sound engine is Wwise, and each line is an event with the name of its
//     text: M1060_S0070_G0210_011_op60.  The end of the name is who speaks, and events go by a hash of
//       their names.  FAR notes the names as the game hashes them (exe+28B410 in Steam's 2026 build), and
//         those a cutscene has next to a hash made long ago (exe+7A63F0).  Then it sees every event that
//           starts (AK::SoundEngine::PostEvent, exe+ACB520) and the playing ID it gets.
//
//   A call or a talk?  6O speaks over the radio and in person, by the same kind of name.  The Pod's
//     window tells them apart: core_pod_window_open plays as it comes up for a call, core_pod_window_close
//       as it goes.  In between, any line that is not 2B's, 9S's or A2's is the other end of the call.
//
//   2B and 9S call each other too, and stand next to each other in calls of 6O's.  The scripts say who is
//     in the window (comumess_ex ..., [:a9s]), and the game keeps up to two of them, as numbers (exe+1415CD0,
//       exe+8A3230 makes them of the names).  One of the three who is in the window is far away.
//
//   The sound itself is taken where the engine decodes it: a Vorbis source's GetBuffer (exe+B5DDE0 from
//     a file, exe+B5D130 from memory), whose context (+18h) has the playing ID (+30h).  FAR copies what
//       was decoded, then silences it.  So for the game the line still plays: subtitles, waits and what
//         follows a line keep their timing, a pause pauses it, and a line cut short ends here too.
//
//   FAR plays it with a WASAPI stream of its own, on the controller's audio device.  The right channel is the
//     one that reaches the speaker on all of them; the DualSense's channels 3 and 4 are its vibration motors,
//       and stay silent.
//
//   The controllers are Special K's (plug-in API 1.4): it reads them, so it knows which one was used last and
//     whether headphones are in its jack; it keeps its audio device, has it use its speaker instead of its
//       jack, and tells FAR when any of that changes.  An older Special K does not, and there is no Pod on the
//         controller then.
//
//   How loud: the speaker's own volume in the controller (API 1.5; before that, FAR's samples).  Never the one
//     Windows has for the audio device: it is the vibration's too, and stays changed if the game crashes.
//
//   Not here: the Pods' talk among themselves (pods_only), and controllers on plain Bluetooth, which have
//     no audio device in Windows.  2021+ code only.
//
//   FAR.Debug podspeaker [watch|stop|test]: what it does now, and the last sounds it played; watch: every
//     voice and Pod sound the game starts, until stop; test: three beeps.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Speaker"
#endif

#include "patching.h"
#include "voice_split.h"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

#include <memory>
#include <mutex>

#pragma comment (lib, "ole32.lib")

bool __FAR_PodSpeaker       = false; // FAR.PodSpeaker
int  __FAR_PodSpeakerVolume = 70;    // FAR.PodSpeakerVolume: percent
bool __FAR_PodSpeakerBoth   = false; // FAR.PodSpeakerBoth: on the normal speakers as well

namespace
{
  using Microsoft::WRL::ComPtr;

  //
  // The game's side
  //

  // Each once in every 2021+ executable, at the start of the function

  // The ID of an event's name (0: there is no such event)
  patch_site_s site_hash { "Sound names",
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 8B DA 48 8B F1 E8 ?? ?? ?? ?? 8B E8 85 C0 "
    "0F 84 ?? ?? ?? ?? 85 DB 0F 84 ?? ?? ?? ?? 83 FB 02 0F 85 ?? ?? ?? ?? 4C 8B 1D", 0 };

  // A cutscene's line: rcx: who it comes from, rdx: the name and its hash
  patch_site_s site_scene { "Cutscene voices",
    "40 53 48 83 EC 20 48 8B DA 48 85 C9 74 07 E8 ?? ?? ?? ?? EB 02 33 C0 8B 4B 08 85 C9 75 08 33 C0 48 83 C4 "
    "20 5B C3 44 8B 4B 10 48 85 C0 75 0D 41 8B D1 48 83 C4 20 5B E9 ?? ?? ?? ?? 44 8B 43 0C 48 8B D0 48 83 C4 "
    "20 5B E9", 0 };

  // AK::SoundEngine::PostEvent
  patch_site_s site_post { "Sound events",
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 4C 89 74 24 20 41 57 48 83 EC 60 45 33 D2 49 8B F1 41 8B E8 "
    "4C 8B F2 44 8B F9 44 39 94 24 98 00 00 00 74 32 48 8B 94 24 A0 00 00 00 8B 8C 24 98 00 00 00 4C 89 54 "
    "24 40 44 89 54 24 48 E8", 0 };

  // CAkSrcFileVorbis::GetBuffer
  patch_site_s site_file { "Sound decoder (file)",
    "48 89 5C 24 18 57 48 83 EC 20 48 8B FA 48 8B D9 E8 ?? ?? ?? ?? 83 F8 2D 74 0E 89 47 38 48 8B 5C 24 40 48 "
    "83 C4 20 5F C3 48 89 6C 24 30 33 ED 48 89 74 24 38 0F 1F 40 00 0F 1F 84 00 00 00 00 00 48 8B CB C7 83 8C "
    "00 00 00 2E 00 00 00 89 AB 88 00 00 00 89 AB 94 00 00 00 E8", 0 };

  // CAkSrcBankVorbis::GetBuffer
  patch_site_s site_bank { "Sound decoder (bank)",
    "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 30 66 83 79 54 01 48 8B FA 8B 81 80 01 00 00 "
    "48 8B D9 75 05 03 41 30 EB 0C 03 81 44 01 00 00 03 81 3C 01 00 00 2B 81 78 01 00 00 4C 8D 89 20 01 00 00", 0 };

  // Who is in the Pod's window, asked as a line of theirs starts: lea rcx, [the two numbers]
  patch_site_s site_callers { "Callers in the window",
    "83 3D ?? ?? ?? ?? FF 0F 85 ?? ?? ?? ?? 41 8B D6 8B 05 ?? ?? ?? ?? 85 C0 7E ?? 48 8D 0D ?? ?? ?? ?? 39 39 74 ?? "
    "FF C2 48 83 C1 04 3B D0 7C F2 83 FF 01 76 ?? 83 FF 06", 0x1A };

  // What a source hands on (AkVPLState): 32-bit float, one channel after the other
  struct buffer_s
  {
    float*   data;
    uint32_t channels;   // 08h: the number of channels in the low byte
    uint32_t pad0;
    uint16_t max_frames; // 10h: from one channel to the next
    uint16_t frames;     // 12h: those that hold sound
    uint8_t  pad1 [0x20];
    uint32_t rate;       // 34h
    uint32_t result;     // 38h
  };

  static_assert (offsetof (buffer_s, max_frames) == 0x10 && offsetof (buffer_s, frames) == 0x12 &&
                 offsetof (buffer_s, rate)       == 0x34 && offsetof (buffer_s, result) == 0x38);

  constexpr uint32_t ak_no_more_data = 0x11;
  constexpr uint32_t ak_data_ready   = 0x2D;

  constexpr ptrdiff_t source_context  = 0x18; // of a source
  constexpr ptrdiff_t context_playing = 0x30; // of its context: the playing ID
  constexpr ptrdiff_t context_node    = 0x58; // ... the sound, as it is in its bank
  constexpr ptrdiff_t node_media      = 0xB8; // of that: the number of its file

  struct scene_line_s
  {
    const char* name;  // can be missing
    uint32_t    event;
  };

  using hash_pfn   = uint32_t (__fastcall *)(const char* name, int kind);
  using scene_pfn  = uint32_t (__fastcall *)(void* from, const scene_line_s* line);
  using post_pfn   = uint32_t (__fastcall *)(uint32_t event, uint64_t object, uint32_t flags, void* callback, void* cookie,
                                             uint32_t externals, void* external, uint32_t playing);
  using buffer_pfn = void     (__fastcall *)(uint8_t* source, buffer_s* buffer);

  hash_pfn   Hash_Original  = nullptr;
  scene_pfn  Scene_Original = nullptr;
  post_pfn   Post_Original  = nullptr;
  buffer_pfn File_Original  = nullptr;
  buffer_pfn Bank_Original  = nullptr;

  bool searched = false,
       found    = false,
       hooked   = false;

  // FNV-1, 32 bits, over the lower-case name: Wwise's
  constexpr uint32_t
  EventID (std::string_view name)
  {
    uint32_t hash = 2166136261u;

    for (char c : name)
    {
      hash *= 16777619u;
      hash ^= static_cast <uint8_t> (c >= 'A' && c <= 'Z' ? c + 32 : c);
    }

    return hash;
  }

  constexpr uint32_t window_open     = EventID ("core_pod_window_open"),
                     window_close    = EventID ("core_pod_window_close");
  constexpr uint32_t window_sounds [] = { window_open, window_close, EventID ("core_pod_window_call"),
                                          EventID ("core_pod_window_alart"), EventID ("core_pod_window_radio") };

  static_assert (window_open == 0xCE518CAA && window_close == 0x63A5A86E);

  // The engine turns a sound up or down after it was decoded, so FAR gets all of them as they are stored: the
  //   window's sounds as loud as they can be.  Here is how much quieter than a voice they are in the game, from
  //     the volumes in its sound banks (core.bnk, Init.bnk; the voices are within a few dB of each other)
  float
  Loudness (uint32_t event)
  {
    switch (event)
    {
      case window_open:
      case window_close:                      return 0.24f; // -12.5 dB
      case EventID ("core_pod_window_call"):  return 0.33f; //  -9.5 dB
      case EventID ("core_pod_window_alart"): return 0.27f; // -11.5 dB
      case EventID ("core_pod_window_radio"): return 0.17f; // -15.5 dB
      default:                                return 1.0f;
    }
  }

  enum class sound_e : uint8_t { other, pod, window, voice, a2b, a9s, a2, player };

  constexpr const char* sound_names [] = { "other", "Pod", "window", "voice", "2B", "9S", "A2", "Pod, to the player" };

  // The two who are in the Pod's window (-1: nobody).  Set anew whenever it opens
  const volatile int32_t* callers = nullptr;

  bool
  InWindow (sound_e kind)
  {
    const int32_t number = kind == sound_e::a2b ? 0
                         : kind == sound_e::a9s ? 1
                         : kind == sound_e::a2  ? 6
                                                : -1;

    return number != -1 && callers != nullptr && (callers [0] == number || callers [1] == number);
  }

  // The voices' names the game has hashed: event ID -> who speaks.  Filled once each, never emptied
  constexpr size_t voices_size = 1 << 15;

  std::atomic <uint64_t> voices [voices_size]; // (kind << 32) | event ID; 0: free

  void
  NoteVoice (uint32_t event, sound_e kind)
  {
    const uint64_t entry = (static_cast <uint64_t> (kind) << 32) | event;

    for (size_t i = 0 ; i < 64 ; ++i)
    {
      auto&    slot = voices [(event + i) % voices_size];
      uint64_t was  = slot.load (std::memory_order_relaxed);

      if (was == entry || (was == 0 && slot.compare_exchange_strong (was, entry)) || was == entry)
        return;
    }
  }

  sound_e
  KindOf (uint32_t event)
  {
    for (uint32_t id : window_sounds)
      if (id == event) return sound_e::window;

    for (size_t i = 0 ; i < 64 ; ++i)
    {
      const uint64_t entry = voices [(event + i) % voices_size].load (std::memory_order_relaxed);

      if (entry == 0)
        break;

      if (static_cast <uint32_t> (entry) == event)
        return static_cast <sound_e> (entry >> 32);
    }

    return sound_e::other;
  }

  // The Pods among themselves, by the start of a line's name: their own channel, which nobody in the world hears.
  //   The controller is the voice they have in the world, so all of these stay on the normal speakers
  constexpr std::string_view pods_only [] = {
    "M1030_S0040_", "M1030_S0950_", // they meet, and agree to exchange data
    "M3005_S1010_",                 // two weeks later, before the choice between A2 and 9S
    "M3015_S0010_",                 // compressed conversation mode
    "M3040_S1500_",                 // the state 9S is in
    "M3050_S0010_",                 // ... and what to do about it
    "M3060_S7000_",                 // all black boxes are offline
    "M3060_S7500_", "M3060_S9000_"  // ending E
  };

  // ... but at the end of it they speak to whoever holds the controller, so that comes from both.  In between, from
  //   0420 to 0440, is a word from one Pod to the other
  bool
  ToPlayer (std::string_view name)
  {
    return name.starts_with ("M3060_S9000_G") && (name.substr (13, 4) < "0420" || name.substr (13, 4) >= "0450");
  }

  // Who speaks: a line's name is M, four digits, ..., _ and the speaker
  sound_e
  Speaker (std::string_view name)
  {
    if (name.size () < 8 || name [0] != 'M' || name [5] != '_' || ! isdigit (static_cast <uint8_t> (name [1])))
      return sound_e::other;

    if (ToPlayer (name))
      return sound_e::player;

    if (std::ranges::any_of (pods_only, [&](std::string_view scene) { return name.starts_with (scene); }))
      return sound_e::other;

    const std::string_view who = name.substr (name.rfind ('_') + 1);

    return who == "pod042" || who == "pod153" ? sound_e::pod
         : who == "a2b"                       ? sound_e::a2b
         : who == "a9s"                       ? sound_e::a9s
         : who == "a2"                        ? sound_e::a2
                                              : sound_e::voice;
  }

  //
  // The pre-rendered cutscenes.  The videos have no sound; the game plays two events next to them, one with
  //   everybody's voices (ev0010_vo), the other with the rest.  A voice track is 5.1, all of it in the centre.
  //     Where the Pod speaks was measured from the tracks, at the quietest place before and after; who speaks is
  //       in the names of the subtitles.  Where somebody cuts in (ev0120, ev1220), what each of
  //         them says is taken apart for that moment.  The track's file tells which language it is
  //
  constexpr uint32_t voice_tracks [] = {
    EventID ("ev0010_vo"), EventID ("ev0030_vo"), EventID ("ev0080_vo"), EventID ("ev0120_vo"),
    EventID ("ev0320_vo"), EventID ("ev0322_vo"), EventID ("ev0475_vo"), EventID ("ev0835_vo"),
    EventID ("ev0860_vo"), EventID ("ev0875_vo"), EventID ("ev0930_vo"), EventID ("ev1220_vo"),
    EventID ("ev1240_vo"), EventID ("ev1241_vo"), EventID ("ev1250_vo")
  };

  struct pod_part_s  { float from = 0.0f, to = 0.0f; }; // seconds

  // Where it and somebody else speak at once: taken apart (voice_split.h), each on their own speaker
  struct mixed_part_s
  {
    float from = 0.0f, to = 0.0f;
    float silent = 0.0f; // from here on the Pod is talked down: it goes, and is not heard on either
    float within = 0.0f; // ... this fast.  Gone before the other one is loud: some of that would come along
    float hiss   = 0.0f; // until here the other one only hisses (a long S), which is above all of the Pod's voice
    float all    = 0.0f; // how much of everything stays with the Pod, to hide what the separation does to its voice
    float lifted = 0.0f; // from here on the Pod is louder than recorded: a quiet last word, next to somebody loud
    float lift   = 1.0f; // ... by this factor
  };

  struct pod_track_s
  {
    uint32_t     media;
    pod_part_s   parts [3];
    mixed_part_s mixed [2] = { };
    float        pitch     = 0.0f; // the Pod's, if there are any
  };

  constexpr pod_track_s pod_tracks [] = {
    { 1065374198u, { {   0.40f,   7.45f }, {  11.90f,  15.27f }, {  18.80f,  21.23f } } }, // ev0010, English
    {  498686318u, { {   0.40f,   7.37f }, {  11.90f,  15.12f }, {  18.80f,  21.27f } } }, // ev0010, Japanese
    {  436504846u, { {   4.70f,   6.90f } } }, // ev0030, English
    {  743439158u, { {   4.70f,   7.03f } } }, // ev0030, Japanese
    {  231815137u, { {   7.70f,  10.60f } } }, // ev0080, English
    {    6250955u, { {   7.70f,  11.33f } } }, // ev0080, Japanese
    {  998256660u, { {   9.70f,  13.72f }, {  41.56f,  52.68f } }, { {   9.46f,   9.72f }, {  13.70f,  14.62f, 14.02f, 0.02f, 14.03f, 0.0f, 13.87f, 1.6f } }, 83.04f }, // ev0120, English
    {  564274511u, { {   9.58f,  13.69f }, {  41.46f,  52.72f } }, { {   9.17f,   9.60f }, {  13.67f,  15.75f, 13.69f, 0.02f } }, 83.04f }, // ev0120, Japanese
    {  886208550u, { {   2.62f,   4.46f } } }, // ev0320, English
    {  511245593u, { {   2.56f,   4.55f } } }, // ev0320, Japanese
    {  330090692u, { {   2.62f,   4.46f } } }, // ev0322, English
    {  810240999u, { {   2.56f,   4.55f } } }, // ev0322, Japanese
    {  194841000u, { {   7.82f,  11.95f } } }, // ev0475, English
    {  554191543u, { {   7.66f,  12.20f } } }, // ev0475, Japanese
    {  847256781u, { {   4.97f,   7.69f } } }, // ev0835, English
    {  228363596u, { {   4.95f,   7.30f } } }, // ev0835, Japanese
    {   72351547u, { {  12.90f,  16.65f }, {  18.44f,  21.00f } } }, // ev0860, English
    {  723927311u, { {  12.93f,  16.63f }, {  18.45f,  21.52f } } }, // ev0860, Japanese
    {  769289910u, { {   1.50f,   8.50f } } }, // ev0875, English
    { 1048753452u, { {   1.50f,   8.62f } } }, // ev0875, Japanese
    {  488044171u, { {   9.73f,  10.51f } } }, // ev0930, English
    {  191329637u, { {   9.64f,  10.50f } } }, // ev0930, Japanese
    {  919780524u, { {  34.70f,  38.34f } }, { {  38.32f,  39.60f, 38.34f, 0.35f, 0.0f, 0.2f } }, 83.19f }, // ev1220, English
    {  794746128u, { {  34.91f,  38.43f } }, { {  38.41f,  39.90f, 38.43f, 0.35f, 0.0f, 0.2f } }, 83.19f }, // ev1220, Japanese
    {  709761491u, { {   6.60f,   8.81f } } }, // ev1240, English
    {  488834439u, { {   6.69f,   9.11f } } }, // ev1240, Japanese
    {  214368272u, { {   0.00f,   2.23f } } }, // ev1241, English
    { 1039271200u, { {   0.00f,   2.09f } } }, // ev1241, Japanese
    {  344172934u, { {  23.20f,  26.26f }, {  31.80f,  33.98f } } }, // ev1250, English
    {  488544250u, { {  23.20f,  26.52f }, {  31.77f,  34.21f } } }, // ev1250, Japanese
  };

  const pod_track_s*
  TrackOf (uint32_t media)
  {
    const auto it = std::ranges::find (pod_tracks, media, &pod_track_s::media);

    return it != std::end (pod_tracks) ? &*it : nullptr;
  }

  // Inside one of these: 1, outside 0, on the way for 20 ms
  template <typename part_s, size_t n>
  float
  Inside (const part_s (&parts) [n], double seconds)
  {
    for (const auto& part : parts)
    {
      if (part.to > part.from && seconds > part.from && seconds < part.to)
        return static_cast <float> (std::min (1.0, std::min (seconds - part.from, part.to - seconds) / 0.02));
    }

    return 0.0f;
  }

  // A track with two voices at once somewhere comes out 64 ms later, all of it: taking them apart needs to hear that
  //   far ahead.  The engine's thread only, one track at a time
  struct
  {
    uint32_t      playing  = 0;
    uint32_t      at       = 0;
    voice_split_s voices;
    float         late [8] [voice_split_s::window]; // the other channels
  } splitter;

  // The playing IDs whose sound FAR takes.  A line's sources ask for theirs with every buffer
  struct chosen_s
  {
    std::atomic <uint32_t> playing  { 0 };
    std::atomic <float>    loudness { 1.0f };
    std::atomic <bool>     both     { false };  // on the normal speakers too, whatever is set
    std::atomic <bool>     cutscene { false };  // a voice track: only the Pod's parts of it
    std::atomic <uint32_t> decoded  { 0 };      // ... how far it is, in samples, also while no controller is there
  };

  chosen_s               chosen      [64];
  std::atomic <uint32_t> chosen_next { 0 };

  chosen_s*
  Chosen (uint32_t playing)
  {
    if (playing != 0)
      for (auto& it : chosen)
        if (it.playing.load (std::memory_order_acquire) == playing) return &it;

    return nullptr;
  }

  // When the Pod's window opened, or last had a line, during a call; 0: no call
  std::atomic <ULONGLONG> call_since { 0 };

  // A call that never closed its window (a load, a restart) is over by then
  constexpr ULONGLONG call_longest = 60000;

  std::atomic <bool> ready { false }; // a controller's speaker plays what FAR gives it
  std::atomic <bool> both  { false }; // the game keeps the sound too

  //
  // FAR.Debug podspeaker
  //
  struct played_s
  {
    uint32_t playing = 0, samples = 0, rate = 0, hash = 0, gaps = 0, lost = 0;
    float    peak    = 0.0f;
  };

  std::atomic <bool>               watch { false };
  std::atomic <bool>               test  { false };
  std::mutex                       notes_lock;
  std::map  <uint32_t, std::string> notes_names;
  std::deque <std::string>         notes_posts;
  std::deque <played_s>            notes_played;

  //
  // One sound on its way from the engine's thread to FAR's
  //
  struct stream_s
  {
    static constexpr uint32_t size = 1 << 16; // 1.4 s at 48 kHz

    std::atomic <uint32_t> playing { 0 };      // 0: free.  The engine's thread takes it, FAR's frees it
    const void*            source  = nullptr;  // one event can have several
    uint32_t               rate    = 0;
    std::atomic <uint32_t> written { 0 },      // in samples, since it was taken
                           read    { 0 };
    std::atomic <bool>     done    { false };
    played_s               log;
    float                  ring [size];

    // FAR's thread
    bool      started = false;
    double    at      = 0.0;                   // between two samples
    ULONGLONG quiet   = 0;                     // since when nothing has come
  };

  stream_s streams [8];

  stream_s*
  StreamOf (const void* source, uint32_t playing, uint32_t rate)
  {
    stream_s* spare = nullptr;

    for (auto& it : streams)
    {
      const uint32_t has = it.playing.load (std::memory_order_acquire);

      if (has == playing && it.source == source && ! it.done.load (std::memory_order_relaxed))
        return &it;

      if (has == 0 && spare == nullptr)
        spare = &it;
    }

    if (spare != nullptr)
    {
      spare->source  = source;
      spare->rate    = rate;
      spare->written = 0;
      spare->read    = 0;
      spare->done    = false;
      spare->log     = { playing, 0, rate, 2166136261u };
      spare->started = false;
      spare->at      = 0.0;
      spare->quiet   = 0;

      spare->playing.store (playing, std::memory_order_release);
    }

    return spare;
  }

  // On the engine's thread, with every buffer of every Vorbis sound
  void
  Tap (uint8_t* source, buffer_s* buffer)
  {
    const uint8_t* context = *reinterpret_cast <uint8_t * const *> (source + source_context);

    if (context == nullptr)
      return;

    const uint32_t playing = *reinterpret_cast <const uint32_t *> (context + context_playing);

    chosen_s* taken = Chosen (playing);

    if (taken == nullptr)
      return;

    const bool     cutscene = taken->cutscene.load (std::memory_order_relaxed);
    const uint32_t position =
      cutscene && (buffer->result == ak_data_ready || buffer->result == ak_no_more_data) && buffer->data != nullptr
        ? taken->decoded.fetch_add (buffer->frames, std::memory_order_relaxed) : 0;

    const pod_track_s* track = nullptr;

    if (cutscene)
    {
      const uint8_t* node  = *reinterpret_cast <uint8_t * const *> (context + context_node);
      const uint32_t media = node != nullptr ? *reinterpret_cast <const uint32_t *> (node + node_media) : 0;

      track = TrackOf (media);

      if (position == 0 && watch.load (std::memory_order_relaxed))
        SK_LOGi0 (L"A cutscene's voices: file %u, %hs", media, track != nullptr ? "with the Pod" : "not one FAR knows");

      if (track == nullptr)
        return;
    }

    const bool heard = ready.load (std::memory_order_acquire);

    // (It stays late when a controller comes or goes in between)
    if ((! heard) && (track == nullptr || track->pitch == 0.0f))
      return;

    const float loudness = taken->loudness.load (std::memory_order_relaxed);

    const bool last  = buffer->result == ak_no_more_data;
    const bool sound = (buffer->result == ak_data_ready || last) && buffer->data != nullptr && buffer->frames != 0;

    const uint32_t channels = buffer->channels & 0xFF;

    if (channels == 0 || channels > 8 || buffer->frames > buffer->max_frames || buffer->rate < 8000 || buffer->rate > 96000)
      return;

    stream_s* stream = heard ? StreamOf (source, playing, buffer->rate) : nullptr;

    if (stream == nullptr && (track == nullptr || track->pitch == 0.0f))
      return;

    if (sound && track != nullptr)
    {
      const uint32_t written = stream != nullptr ? stream->written.load (std::memory_order_relaxed) : 0;
      const uint32_t room    = stream != nullptr ? stream_s::size - (written - stream->read.load (std::memory_order_acquire)) : 0;
      const uint32_t frames  = std::min <uint32_t> (buffer->frames, room);
      const bool     keep    = stream == nullptr || both.load (std::memory_order_relaxed);
      const uint32_t voice   = channels > 2 ? 2 : 0;
      const bool     split   = track->pitch > 0.0f && buffer->rate == 48000;

      if (split && std::exchange (splitter.playing, playing) != playing)
      {
        splitter.at = 0;
        splitter.voices.Reset (track->pitch);
        memset (splitter.late, 0, sizeof (splitter.late));
      }

      for (uint32_t i = 0 ; i < buffer->frames ; ++i)
      {
        float* const samples = buffer->data + i;
        const size_t stride  = buffer->max_frames;

        double seconds = static_cast <double> (position + i) / buffer->rate;
        float  centre  = samples [voice * stride],
               robot   = 0.0f;

        if (split)
        {
          constexpr double late = static_cast <double> (voice_split_s::window) / 48000.0;

          const bool mixed = std::ranges::any_of (track->mixed, [&](const auto& it)
            { return it.to > it.from && seconds > it.from - late && seconds < it.to + late; });

          const bool hiss  = std::ranges::any_of (track->mixed, [&](const auto& it)
            { return seconds > it.from - late && seconds - late / 2.0 < it.hiss; });

          splitter.voices.Step (centre, mixed, hiss, centre, robot);

          for (uint32_t c = 0 ; c < channels ; ++c)
            if (c != voice)
              std::swap (samples [c * stride], splitter.late [c] [splitter.at]);

          splitter.at = (splitter.at + 1) % voice_split_s::window;
          seconds    -= late;

          samples [voice * stride] = centre;
        }

        // The Pod alone; or what is the Pod's while others speak too
        const float share = Inside (track->parts, seconds),
                    mixed = Inside (track->mixed, seconds) * (1.0f - share);

        float pod = robot * mixed;

        // What the normal speakers have left
        const float others = centre - centre * share - pod;

        for (const auto& it : track->mixed)
        {
          if (! (it.to > it.from && seconds >= it.from && seconds < it.to))
            continue;

          pod += it.all * (centre - robot) * mixed;

          if (it.lifted > 0.0f)
            pod *= 1.0f + (it.lift - 1.0f) * static_cast <float> (std::clamp ((seconds - it.lifted) / 0.03, 0.0, 1.0));

          if (it.silent > 0.0f)
            pod *= static_cast <float> (std::clamp (1.0 - (seconds - it.silent) / it.within, 0.0, 1.0));
        }

        pod += centre * share;

        if (i < frames)
        {
          stream->log.peak = std::max (stream->log.peak, std::abs (pod));
          stream->ring [(written + i) % stream_s::size] = pod;
        }

        if (! keep)
          for (uint32_t c = 0 ; c < channels ; ++c)
            samples [c * stride] = c == voice ? others : samples [c * stride] * (1.0f - share);
      }

      if (stream != nullptr)
      {
        stream->log.samples += frames;
        stream->log.lost    += buffer->frames - frames;

        stream->written.store (written + frames, std::memory_order_release);
      }
    }

    else if (sound)
    {
      const uint32_t written = stream->written.load (std::memory_order_relaxed);
      const uint32_t room    = stream_s::size - (written - stream->read.load (std::memory_order_acquire));
      const uint32_t frames  = std::min <uint32_t> (buffer->frames, room);

      for (uint32_t i = 0 ; i < frames ; ++i)
      {
        float sum = 0.0f;

        for (uint32_t c = 0 ; c < channels ; ++c)
          sum += buffer->data [static_cast <size_t> (c) * buffer->max_frames + i];

        sum *= loudness / static_cast <float> (channels);

        uint32_t bits;
        memcpy (&bits, &sum, 4);

        stream->log.hash = (stream->log.hash ^ bits) * 16777619u;
        stream->log.peak = std::max (stream->log.peak, std::abs (sum));

        stream->ring [(written + i) % stream_s::size] = sum;
      }

      stream->log.samples += frames;
      stream->log.lost    += buffer->frames - frames;

      stream->written.store (written + frames, std::memory_order_release);

      if (! (both.load (std::memory_order_relaxed) || taken->both.load (std::memory_order_relaxed)))
        for (uint32_t c = 0 ; c < channels ; ++c)
          memset (buffer->data + static_cast <size_t> (c) * buffer->max_frames, 0, buffer->frames * sizeof (float));
    }

    if (last && stream != nullptr)
      stream->done.store (true, std::memory_order_release);
  }

  void __fastcall
  File_Detour (uint8_t* source, buffer_s* buffer)
  {
    File_Original (source, buffer);
    Tap           (source, buffer);
  }

  void __fastcall
  Bank_Detour (uint8_t* source, buffer_s* buffer)
  {
    Bank_Original (source, buffer);
    Tap           (source, buffer);
  }

  void
  NoteName (const char* name, uint32_t event)
  {
    if (name == nullptr || name [0] != 'M' || event == 0)
      return;

    const std::string_view text (name, strnlen (name, 64));
    const sound_e          who = Speaker (text);

    if (who == sound_e::other)
      return;

    NoteVoice (event, who);

    if (watch.load (std::memory_order_relaxed))
    {
      std::scoped_lock <std::mutex> guard (notes_lock);

      notes_names [event] = text;
    }
  }

  uint32_t __fastcall
  Hash_Detour (const char* name, int kind)
  {
    const uint32_t event = Hash_Original (name, kind);

    NoteName (name, event);

    return event;
  }

  uint32_t __fastcall
  Scene_Detour (void* from, const scene_line_s* line)
  {
    NoteName (line->name, line->event);

    return Scene_Original (from, line);
  }

  uint32_t __fastcall
  Post_Detour ( uint32_t event, uint64_t object, uint32_t flags, void* callback, void* cookie,
                uint32_t externals, void* external, uint32_t playing )
  {
    const uint32_t  id   = Post_Original (event, object, flags, callback, cookie, externals, external, playing);

    if (id != 0 && std::ranges::find (voice_tracks, event) != std::end (voice_tracks))
    {
      auto& it = chosen [chosen_next++ % std::size (chosen)];

      it.loudness.store (1.0f, std::memory_order_relaxed);
      it.cutscene.store (true, std::memory_order_relaxed);
      it.decoded.store  (0,    std::memory_order_relaxed);
      it.playing.store  (id,   std::memory_order_release);

      return id;
    }

    const sound_e   kind = KindOf (event);

    if (kind == sound_e::other)
      return id;

    const ULONGLONG now  = GetTickCount64 ();

    if (event == window_open)
      call_since = now;

    const ULONGLONG since = call_since.load ();
    const bool      call  = since != 0 && now - since < call_longest;

    if (call && kind != sound_e::pod && kind != sound_e::player)
      call_since = now;

    const bool ours = kind == sound_e::pod || kind == sound_e::player || kind == sound_e::window || (call && (kind == sound_e::voice || InWindow (kind)));

    if (ours && id != 0)
    {
      auto& it = chosen [chosen_next++ % std::size (chosen)];

      it.loudness.store (Loudness (event), std::memory_order_relaxed);
      it.both.store     (kind == sound_e::player, std::memory_order_relaxed);
      it.cutscene.store (false,            std::memory_order_relaxed);
      it.playing.store  (id,               std::memory_order_release);
    }

    if (event == window_close)
      call_since = 0;

    if (watch.load (std::memory_order_relaxed))
    {
      std::scoped_lock <std::mutex> guard (notes_lock);

      const auto name = notes_names.find (event);

      notes_posts.push_back (
        std::format ( "{:08x} {} = {}: {}{}{}", event, name != notes_names.end () ? name->second : "(a name from before)",
                        id, sound_names [static_cast <int> (kind)],
                          ! call             ? ""
                        : callers == nullptr ? ", in a call"
                                             : std::format (", in a call with {} {}", static_cast <int> (callers [0]),
                                                                                      static_cast <int> (callers [1])),
                          ours ? " -> the controller" : "" ) );

      if (notes_posts.size () > 60)
        notes_posts.pop_front ();
    }

    return id;
  }

  bool
  Find (void)
  {
    if (searched)
      return found;

    searched = true;

    found = (! game_state.is2017 ()) && FindSite (site_hash) && FindSite (site_scene) && FindSite (site_post) &&
                                        FindSite (site_file) && FindSite (site_bank);

    // Without it, 2B, 9S and A2 always stay on the normal speakers
    if (found && FindSite (site_callers))
      callers = reinterpret_cast <const volatile int32_t *> (DecodeRipTarget (site_callers.addr, 3, 7));

    return found;
  }

  bool
  Hook (void)
  {
    static bool tried = false;

    if (tried || ! Find ())
      return hooked;

    tried = true;

    hooked =
      MH_OK == SK_CreateFuncHook ( L"NieR:Automata Sound Names",          site_hash.addr, Hash_Detour,
                                     static_cast_p2p <void> (&Hash_Original) ) &&
      MH_OK == SK_CreateFuncHook ( L"NieR:Automata Cutscene Voices",      site_scene.addr, Scene_Detour,
                                     static_cast_p2p <void> (&Scene_Original) ) &&
      MH_OK == SK_CreateFuncHook ( L"NieR:Automata Sound Events",         site_post.addr, Post_Detour,
                                     static_cast_p2p <void> (&Post_Original) ) &&
      MH_OK == SK_CreateFuncHook ( L"NieR:Automata Sound Decoder (file)", site_file.addr, File_Detour,
                                     static_cast_p2p <void> (&File_Original) ) &&
      MH_OK == SK_CreateFuncHook ( L"NieR:Automata Sound Decoder (bank)", site_bank.addr, Bank_Detour,
                                     static_cast_p2p <void> (&Bank_Original) ) &&
      MH_OK == SK_EnableHook (site_hash.addr)                                  &&
      MH_OK == SK_EnableHook (site_scene.addr)                                 &&
      MH_OK == SK_EnableHook (site_post.addr)                                  &&
      MH_OK == SK_EnableHook (site_file.addr)                                  &&
      MH_OK == SK_EnableHook (site_bank.addr);

    if (! hooked)
      SK_LOGi0 (L"The game's sound code could not be hooked: no Pod on the Controller's Speaker");

    return hooked;
  }

  //
  // The controllers: Special K's, which reads them and keeps each one's audio device.  Others than
  //   PlayStation controllers have none
  //

  // Can it play the Pod?
  bool
  Usable (const SK_ControllerInfo& pad)
  {
    return pad.audio != 0 && pad.headphones == 0;
  }

  //
  // FAR's stream to one controller's speaker
  //
  constexpr DWORD output_rate = 48000; // the lines'; Windows converts it to the controller's

  struct output_s
  {
    SK_ControllerInfo             pad = { };      // none while client is null
    ComPtr <IAudioClient>         client;
    ComPtr <IAudioRenderClient>   render;
    HANDLE                        event    = nullptr;
    UINT32                        frames   = 0;
    WORD                          channels = 0;
    int                           percent  = -1;    // FAR's volume, as set
    float                         gain     = 1.0f;  // of the samples, if the speaker's own cannot be set

    HRESULT
    Open (const SK_ControllerInfo& to)
    {
      ComPtr <IMMDevice> device;
      WAVEFORMATEX*      mix = nullptr;

      device.Attach (SK_PlugIn_API->controller_audio_endpoint (to.id));

      HRESULT hr = device != nullptr ? S_OK : HRESULT_FROM_WIN32 (ERROR_DEVICE_NOT_CONNECTED);

      if (SUCCEEDED (hr)) hr = device->Activate     (__uuidof (IAudioClient), CLSCTX_ALL, nullptr, &client);
      if (SUCCEEDED (hr)) hr = client->GetMixFormat (&mix);

      if (FAILED (hr))
        return hr;

      channels = mix->nChannels;

      WAVEFORMATEXTENSIBLE format = { };

      format.Format.wFormatTag           = WAVE_FORMAT_EXTENSIBLE;
      format.Format.nChannels            = channels;
      format.Format.nSamplesPerSec       = output_rate;
      format.Format.wBitsPerSample       = 32;
      format.Format.nBlockAlign          = static_cast <WORD> (channels * 4);
      format.Format.nAvgBytesPerSec      = output_rate * channels * 4;
      format.Format.cbSize               = sizeof (WAVEFORMATEXTENSIBLE) - sizeof (WAVEFORMATEX);
      format.Samples.wValidBitsPerSample = 32;
      format.dwChannelMask               = mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE ?
        reinterpret_cast <const WAVEFORMATEXTENSIBLE *> (mix)->dwChannelMask : 0;
      format.SubFormat                   = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } }; // float

      CoTaskMemFree (mix);

      constexpr DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                              AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY | AUDCLNT_STREAMFLAGS_NOPERSIST;

      event = CreateEventW (nullptr, FALSE, FALSE, nullptr);

      hr = client->Initialize (AUDCLNT_SHAREMODE_SHARED, flags, 400000 /* 40 ms */, 0, &format.Format, nullptr);

      if (SUCCEEDED (hr)) hr = client->SetEventHandle (event);
      if (SUCCEEDED (hr)) hr = client->GetBufferSize  (&frames);
      if (SUCCEEDED (hr)) hr = client->GetService     (IID_PPV_ARGS (&render));

      if (FAILED (hr))
        return hr;

      pad = to;

      if (! SK_PlugIn_API->controller_speaker (to.id, true))
        SK_LOGi0 (L"%hs: could not be told to use its speaker", SK_PlugIn_ControllerName (to));

      Volume ();

      return client->Start ();
    }

    // The speaker's own, in the controller: the one Windows has for the audio device is the vibration's too
    void
    Volume (void)
    {
      const int now = std::clamp (__FAR_PodSpeakerVolume, 0, 100);

      if (now == percent)
        return;

      percent = now;

      // Special K's plug-in API 1.5
      const bool set = SK_PlugIn_API->minor >= 5 &&
                       SK_PlugIn_API->controller_speaker_volume (pad.id, static_cast <uint32_t> (percent));

      gain = set ? 1.0f : std::pow (static_cast <float> (percent) / 100.0f, 2.0f);
    }

    void
    Close (void)
    {
      if (client != nullptr)
        client->Stop ();

      if (client != nullptr)
        SK_PlugIn_API->controller_speaker (pad.id, false);

      if (event != nullptr)
        CloseHandle (event);

      *this = { };
    }

    // Fills what has been played since the last time
    HRESULT
    Play (void)
    {
      UINT32  queued = 0;
      BYTE*   data   = nullptr;
      HRESULT hr     = client->GetCurrentPadding (&queued);

      if (FAILED (hr) || queued >= frames)
        return hr;

      const UINT32 room = frames - queued;

      if (FAILED (hr = render->GetBuffer (room, &data)))
        return hr;

      static std::vector <float> mixed; // FAR's thread only

      mixed.assign (room, 0.0f);
      Mix (mixed);

      auto*      out   = reinterpret_cast <float *> (data);
      const WORD right = channels > 1 ? 1 : 0;

      memset (out, 0, static_cast <size_t> (room) * channels * sizeof (float));

      for (UINT32 i = 0 ; i < room ; ++i)
        out [static_cast <size_t> (i) * channels + right] = std::clamp (mixed [i] * gain, -1.0f, 1.0f);

      return render->ReleaseBuffer (room, 0);
    }

    static void
    Mix (std::vector <float>& out)
    {
      const ULONGLONG now = GetTickCount64 ();

      for (auto& it : streams)
      {
        const uint32_t playing = it.playing.load (std::memory_order_acquire);

        if (playing == 0)
          continue;

        const bool     done    = it.done.load    (std::memory_order_acquire);
        const uint32_t written = it.written.load (std::memory_order_acquire);
        uint32_t       read    = it.read.load    (std::memory_order_relaxed);

        // The engine decodes a buffer (21 ms) at a time: three in hand, for when its thread is late
        if (! it.started && ! done && written - read < 3072)
        {
          Wait (it, now, false);
          continue;
        }

        it.started = true;

        const double step = static_cast <double> (it.rate) / output_rate;

        for (float& sample : out)
        {
          if (written - read < 2)
            break;

          const float a = it.ring [ read      % stream_s::size],
                      b = it.ring [(read + 1) % stream_s::size];

          sample += a + (b - a) * static_cast <float> (it.at);
          it.at  += step;

          const auto whole = static_cast <uint32_t> (it.at);

          it.at -= whole;
          read  += std::min (whole, written - read);
        }

        it.read.store (read, std::memory_order_release);

        if (written - read < 2)
          Wait (it, now, done);

        else
          it.quiet = 0;
      }

      Test (out);
    }

    // Nothing left of it for now: over, or the game is paused, or the line was cut short
    static void
    Wait (stream_s& it, ULONGLONG now, bool done)
    {
      if (it.quiet == 0)
      {
        it.quiet     = now;
        it.log.gaps += (it.started && ! done) ? 1 : 0;
        it.started   = false;
      }

      if (! done && now - it.quiet < 400)
        return;

      {
        std::scoped_lock <std::mutex> guard (notes_lock);

        notes_played.push_back (it.log);

        if (notes_played.size () > 24)
          notes_played.pop_front ();
      }

      it.playing.store (0, std::memory_order_release);
    }

    // FAR.Debug podspeaker test: three beeps
    static void
    Test (std::vector <float>& out)
    {
      static uint32_t at = 0;

      if (! test.load ())
        return;

      for (float& sample : out)
      {
        const uint32_t part = at % 14400; // 0.15 s of sound in 0.3 s

        if (part < 7200)
        {
          const float edge = std::min ({ 1.0f, static_cast <float> (part) / 480.0f, static_cast <float> (7200 - part) / 480.0f });

          sample += 0.5f * edge * std::sin (static_cast <float> (at) * 6.2831853f * 1400.0f / static_cast <float> (output_rate));
        }

        if (++at >= 14400 * 3)
        {
          at   = 0;
          test = false;
          break;
        }
      }
    }
  };

  //
  // FAR's thread, while the option is on
  //
  HANDLE thread = nullptr;
  HANDLE stop   = nullptr;
  HANDLE change = nullptr; // a controller has come, gone or changed

  enum class state_e : int { off, no_pad, no_device, headphones, failed, on, old_special_k };

  std::atomic <state_e>      state { state_e::off };
  std::atomic <const char *> using_name { "" };

  // Why nothing plays: what the first controller lacks.  (Of a controller that Special K only knows through
  //   Steam Input, there is nothing to say)
  state_e
  WhyNot (std::vector <SK_ControllerInfo> pads)
  {
    std::erase_if (pads, [](const auto& it) { return it.family != SK_CONTROLLER_PLAYSTATION || it.steam_input != 0; });

    for (const auto& pad : pads)
      if (pad.connection != SK_CONTROLLER_BLUETOOTH && pad.headphones != 0) return state_e::headphones;

    for (const auto& pad : pads)
      if (pad.connection != SK_CONTROLLER_BLUETOOTH)                        return state_e::no_device;

    return state_e::no_pad;
  }

  // Are headphones all that is in the way?  Asked by the control panel, for FAR's thread only runs while the option is on
  bool
  HeadphonesInTheWay (void)
  {
    const auto pads = SK_PlugIn_GetControllers ();

    return std::ranges::none_of (pads, Usable) && WhyNot (pads) == state_e::headphones;
  }

  DWORD
  WINAPI
  SpeakerThread (LPVOID)
  {
    const HRESULT com = CoInitializeEx (nullptr, COINIT_MULTITHREADED);

    {
      output_s output;

      ULONGLONG next_look  = 0,
                not_before = 0; // after an audio device that could not be used

      while (true)
      {
        const ULONGLONG now = GetTickCount64 ();

        auto Close = [&](void)
        {
          ready = false;
          output.Close ();

          for (auto& it : streams)
            it.playing.store (0, std::memory_order_release);
        };

        DWORD wait = INFINITE;

        if (now >= next_look)
        {
          next_look = now + 400; // the last one used can change without a notice

          const auto               pads = SK_PlugIn_GetControllers ();
          const SK_ControllerInfo* best = nullptr;
          const SK_ControllerInfo* here = nullptr;

          for (const auto& pad : pads)
          {
            if (! Usable (pad))
              continue;

            if (output.client != nullptr && pad.id == output.pad.id)
              here = &pad;

            // The last one used, or the one that plays now, or the first
            if (best == nullptr || pad.last_active > best->last_active || (pad.last_active == best->last_active && here == &pad))
              best = &pad;
          }

          if (output.client != nullptr && here == nullptr)
          {
            SK_LOGi0 (L"%hs: no longer plays the Pod", SK_PlugIn_ControllerName (output.pad));
            Close ();
          }

          // This takes a while: never in the middle of a line
          const bool idle = output.client == nullptr ||
            std::ranges::all_of (streams, [](const auto& it) { return it.playing.load () == 0; });

          if (best != nullptr && best != here && now >= not_before && idle)
          {
            Close ();

            const HRESULT hr = output.Open (*best);

            if (SUCCEEDED (hr))
            {
              using_name = SK_PlugIn_ControllerName (*best);
              state      = state_e::on;
              ready      = true;

              SK_LOGi0 (L"%hs: plays the Pod (%u channels)", SK_PlugIn_ControllerName (*best), output.channels);
            }

            else
            {
              if (state != state_e::failed)
                SK_LOGi0 (L"%hs: its audio device could not be opened (%x)", SK_PlugIn_ControllerName (*best), hr);

              output.Close ();

              state      = state_e::failed;
              not_before = now + 5000;
            }
          }

          else if (output.client == nullptr && best == nullptr)
            state = WhyNot (pads);

          // Without a controller there is nothing to do until Special K tells
          if (output.client == nullptr && best == nullptr)
            next_look = ~0ULL;
        }

        if (next_look != ~0ULL)
          wait = output.client != nullptr ? 200 : 400;

        // The end, a controller, or the next buffer
        const HANDLE things [] = { stop, change, output.event };
        const DWORD  result    = WaitForMultipleObjects (output.client != nullptr ? 3 : 2, things, FALSE, wait);

        if (result == WAIT_OBJECT_0 || result == WAIT_FAILED)
          break;

        if (result == WAIT_OBJECT_0 + 1)
        {
          next_look  = 0;
          not_before = 0;
        }

        if (output.client != nullptr)
        {
          output.Volume ();

          if (FAILED (output.Play ()))
          {
            SK_LOGi0 (L"%hs: its audio device is gone", SK_PlugIn_ControllerName (output.pad));

            Close ();

            // Special K notices it a moment later
            next_look  = 0;
            not_before = GetTickCount64 () + 1000;
          }
        }
      }

      ready = false;
      output.Close ();
    }

    state = state_e::off;

    if (SUCCEEDED (com))
      CoUninitialize ();

    return 0;
  }

  sk::ParameterBool* ini_on     = nullptr;
  sk::ParameterInt*  ini_volume = nullptr;
  sk::ParameterBool* ini_both   = nullptr;
}

// At FAR's start: the settings
void
SK_FAR_PodSpeaker_Init (void)
{
  ini_on =
    dynamic_cast <sk::ParameterBool *> (far_factory->create_parameter <bool> (L"The Pod's Voice, Its Window's Sounds and Calls on the Controller's Speaker"));
  ini_volume =
    dynamic_cast <sk::ParameterInt *>  (far_factory->create_parameter <int>  (L"Volume of the Controller's Speaker (Percent)"));
  ini_both =
    dynamic_cast <sk::ParameterBool *> (far_factory->create_parameter <bool> (L"The Pod on the Normal Speakers Too"));

  ini_on->register_to_ini     (far_prefs, L"FAR.Sound", L"PodSpeaker");
  ini_volume->register_to_ini (far_prefs, L"FAR.Sound", L"PodSpeakerVolume");
  ini_both->register_to_ini   (far_prefs, L"FAR.Sound", L"PodSpeakerBoth");

  if (! ini_on->load     (__FAR_PodSpeaker))       ini_on->store     (__FAR_PodSpeaker);
  if (! ini_volume->load (__FAR_PodSpeakerVolume)) ini_volume->store (__FAR_PodSpeakerVolume);
  if (! ini_both->load   (__FAR_PodSpeakerBoth))   ini_both->store   (__FAR_PodSpeakerBoth);

  __FAR_PodSpeakerVolume = std::clamp (__FAR_PodSpeakerVolume, 0, 100);
}

// At the end of each frame, on the render thread
void
SK_FAR_PodSpeaker_EndFrame (void)
{
  both = __FAR_PodSpeakerBoth;

  if (thread != nullptr)
  {
    // It puts the controller back first, so nothing waits for it here
    if (! __FAR_PodSpeaker)
    {
      ready = false;
      SetEvent (stop);
    }

    if (WaitForSingleObject (thread, 0) != WAIT_OBJECT_0)
      return;

    CloseHandle (thread);
    thread = nullptr;
  }

  if (__FAR_PodSpeaker && ! SK_PlugIn_HasControllers ())
    state = state_e::old_special_k;

  else if (__FAR_PodSpeaker && Hook ())
  {
    if (stop == nullptr)
      stop = CreateEventW (nullptr, TRUE, FALSE, nullptr);

    if (change == nullptr)
      change = CreateEventW (nullptr, FALSE, FALSE, nullptr);

    ResetEvent (stop);

    thread = SK_Thread_CreateEx (SpeakerThread, L"[FAR] Controller Speaker");
  }
}

// On the render thread: Special K tells that a controller has come, gone or changed
void
SK_FAR_PodSpeaker_ControllersChanged (void)
{
  if (change != nullptr)
    SetEvent (change);
}

// Before a reload, and at the game's end: the game plays everything itself again, FAR's thread is gone
void
SK_FAR_PodSpeaker_Shutdown (void)
{
  ready = false;

  if (thread == nullptr)
    return;

  SetEvent            (stop);
  WaitForSingleObject (thread, 3000);
  CloseHandle         (thread);

  thread = nullptr;
}

// The Sound section of FAR's control panel; true if a setting changed
bool
SK_FAR_PodSpeaker_DrawSettings (void)
{
  if (! Find () || ! ImGui::CollapsingHeader ("Sound", ImGuiTreeNodeFlags_DefaultOpen))
    return false;

  bool changed = false;

  const bool headphones = HeadphonesInTheWay ();

  ImGui::TreePush      ("");
  ImGui::BeginDisabled (headphones);

  if (ImGui::Checkbox ("Pod on the Controller's Speaker", &__FAR_PodSpeaker))
  {
    changed = true;
    ini_on->store (__FAR_PodSpeaker);
  }

  ImGui::EndDisabled ();

  if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
    SK_FAR_SetTooltip ( "The Pod's voice, the sounds of its window and radio calls come out of the speaker in your DualSense "
                        "or DualShock 4: 6O, 21O and others, and 2B or 9S when they call from somewhere else.\n\n"
                        "The controller has to be connected with a USB cable, or with Sony's wireless adaptor. If none is, "
                        "or if headphones are plugged into it, you hear everything on your normal speakers.\n\n"
                        "In the pre-rendered cutscenes, only the Pod's voice does; the music, effects and everybody else "
                        "stay on your normal speakers. So do the Pods when they talk among themselves, without 2B, 9S or A2. "
                        "When a Pod speaks to you, the player, you hear it on both." );

  if (headphones)
  {
    ImGui::SameLine    ();
    ImGui::TextColored (ImVec4 (1.0f, 0.8f, 0.3f, 1.0f), "Headphones are plugged into the controller");
  }

  if (__FAR_PodSpeaker)
  {
    ImGui::TreePush      ("");
    ImGui::BeginDisabled (headphones);

    if (! headphones) switch (state.load ())
    {
      case state_e::on:            ImGui::TextDisabled ("Plays on: %s", using_name.load ());                                  break;
      case state_e::headphones:                                                                                                break; // just unplugged
      case state_e::no_device:     ImGui::TextDisabled ("The controller's audio device is turned off or missing in Windows");  break;
      case state_e::failed:        ImGui::TextDisabled ("The controller's audio device could not be opened");                  break;
      case state_e::old_special_k: ImGui::TextDisabled ("Needs a newer version of Special K");                                 break;
      default:                     ImGui::TextDisabled ("No DualSense or DualShock 4 is connected with a cable or an adaptor"); break;
    }

    if (ImGui::SliderInt ("Volume", &__FAR_PodSpeakerVolume, 0, 100, "%d %%"))
      __FAR_PodSpeakerVolume = std::clamp (__FAR_PodSpeakerVolume, 0, 100); // Ctrl+Click can type in any value

    if (ImGui::IsItemDeactivatedAfterEdit ())
    {
      changed = true;
      ini_volume->store (__FAR_PodSpeakerVolume);
    }

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ( "How loud the controller's speaker is. The game's own volume settings do not change it.\n\n"
                          "It does not change the controller's vibration. If the controller is what Windows plays "
                          "everything on, this is the volume of all of it." );

    if (ImGui::Checkbox ("Also on the Normal Speakers", &__FAR_PodSpeakerBoth))
    {
      changed = true;
      ini_both->store (__FAR_PodSpeakerBoth);
    }

    ImGui::EndDisabled ();
    ImGui::TreePop     ();
  }

  ImGui::TreePop ();

  return changed;
}

// FAR.Debug podspeaker [watch|stop|test]
std::string
SK_FAR_PodSpeaker_Status (const std::string& what)
{
  if (! Find ())
    return "Pod on the Controller's Speaker: the game's sound code was not found in this build";

  if (what == "watch")
  {
    Hook ();

    std::scoped_lock <std::mutex> guard (notes_lock);

    notes_posts.clear ();
    watch = true;

    return "Watching the game's voices and Pod sounds until FAR.Debug podspeaker stop";
  }

  if (what == "stop")
    watch = false;

  if (what == "test")
    test = ready.load ();

  static constexpr const char* states [] = { "off", "no controller", "no audio device", "headphones",
                                             "the audio device could not be opened", "on", "needs a newer Special K" };

  std::string result =
    std::format ( "Pod on the Controller's Speaker: {}{}{}, hooks {}, volume {} %{}",
                    states [static_cast <int> (state.load ())], state == state_e::on ? ", " : "",
                      state == state_e::on ? using_name.load () : "", hooked ? "on" : "off",
                        __FAR_PodSpeakerVolume, __FAR_PodSpeakerBoth ? ", on the normal speakers too" : "" );

  std::scoped_lock <std::mutex> guard (notes_lock);

  for (const auto& it : notes_posts)
    result += "\n  " + it;

  for (const auto& it : notes_played)
    result += std::format ( "\n  played {}: {:.2f} s at {} Hz, peak {:.2f}, {} gap(s), {} sample(s) lost, hash {:08x}", it.playing,
                              static_cast <double> (it.samples) / it.rate, it.rate, it.peak, it.gaps, it.lost, it.hash );

  return result;
}
