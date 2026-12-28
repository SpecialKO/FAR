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
//   FAR plays it with a WASAPI stream of its own, on the audio device with the same container ID as the
//     controller.  The right channel is the one that reaches the speaker on all three; the DualSense's
//       channels 3 and 4 are its vibration motors, and stay silent.  A controller has to be told to use its
//         speaker instead of its jack: an output report on a DualSense, feature report E0h on a DualShock 4.
//
//   The controller is opened as \\.\hid#..., which Special K does not take for one of the game's.
//
//   Not here: the movies (their sound is one track), and controllers on plain Bluetooth, which have no
//     audio device in Windows.  2021+ code only.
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

#include <audioclient.h>
#include <cfgmgr32.h>
#include <endpointvolume.h>
#include <hidsdi.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

#include <memory>
#include <mutex>

#pragma comment (lib, "cfgmgr32.lib")
#pragma comment (lib, "hid.lib")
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

  enum class sound_e : uint8_t { other, pod, window, voice, a2b, a9s, a2 };

  constexpr const char* sound_names [] = { "other", "Pod", "window", "voice", "2B", "9S", "A2" };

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

  // Who speaks: a line's name is M, four digits, ..., _ and the speaker
  sound_e
  Speaker (std::string_view name)
  {
    if (name.size () < 8 || name [0] != 'M' || name [5] != '_' || ! isdigit (static_cast <uint8_t> (name [1])))
      return sound_e::other;

    const std::string_view who = name.substr (name.rfind ('_') + 1);

    return who == "pod042" || who == "pod153" ? sound_e::pod
         : who == "a2b"                       ? sound_e::a2b
         : who == "a9s"                       ? sound_e::a9s
         : who == "a2"                        ? sound_e::a2
                                              : sound_e::voice;
  }

  // The playing IDs whose sound FAR takes.  A line's sources ask for theirs with every buffer
  std::atomic <uint32_t> chosen      [64];
  std::atomic <uint32_t> chosen_next { 0 };

  bool
  IsChosen (uint32_t playing)
  {
    if (playing != 0)
      for (const auto& it : chosen)
        if (it.load (std::memory_order_relaxed) == playing) return true;

    return false;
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
    if (! ready.load (std::memory_order_acquire))
      return;

    const uint8_t* context = *reinterpret_cast <uint8_t * const *> (source + source_context);

    if (context == nullptr)
      return;

    const uint32_t playing = *reinterpret_cast <const uint32_t *> (context + context_playing);

    if (! IsChosen (playing))
      return;

    const bool last  = buffer->result == ak_no_more_data;
    const bool sound = (buffer->result == ak_data_ready || last) && buffer->data != nullptr && buffer->frames != 0;

    const uint32_t channels = buffer->channels & 0xFF;

    if (channels == 0 || channels > 8 || buffer->frames > buffer->max_frames || buffer->rate < 8000 || buffer->rate > 96000)
      return;

    stream_s* stream = StreamOf (source, playing, buffer->rate);

    if (stream == nullptr)
      return;

    if (sound)
    {
      const uint32_t written = stream->written.load (std::memory_order_relaxed);
      const uint32_t room    = stream_s::size - (written - stream->read.load (std::memory_order_acquire));
      const uint32_t frames  = std::min <uint32_t> (buffer->frames, room);

      for (uint32_t i = 0 ; i < frames ; ++i)
      {
        float sum = 0.0f;

        for (uint32_t c = 0 ; c < channels ; ++c)
          sum += buffer->data [static_cast <size_t> (c) * buffer->max_frames + i];

        sum /= static_cast <float> (channels);

        uint32_t bits;
        memcpy (&bits, &sum, 4);

        stream->log.hash = (stream->log.hash ^ bits) * 16777619u;
        stream->log.peak = std::max (stream->log.peak, std::abs (sum));

        stream->ring [(written + i) % stream_s::size] = sum;
      }

      stream->log.samples += frames;
      stream->log.lost    += buffer->frames - frames;

      stream->written.store (written + frames, std::memory_order_release);

      if (! both.load (std::memory_order_relaxed))
        for (uint32_t c = 0 ; c < channels ; ++c)
          memset (buffer->data + static_cast <size_t> (c) * buffer->max_frames, 0, buffer->frames * sizeof (float));
    }

    if (last)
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
    const sound_e   kind = KindOf (event);

    if (kind == sound_e::other)
      return id;

    const ULONGLONG now  = GetTickCount64 ();

    if (event == window_open)
      call_since = now;

    const ULONGLONG since = call_since.load ();
    const bool      call  = since != 0 && now - since < call_longest;

    if (call && kind != sound_e::pod)
      call_since = now;

    const bool ours = kind == sound_e::pod || kind == sound_e::window || (call && (kind == sound_e::voice || InWindow (kind)));

    if (ours && id != 0)
      chosen [chosen_next++ % std::size (chosen)] = id;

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
  // The controllers
  //
  enum class model_e : uint8_t { dualsense, dualshock4, adaptor };

  constexpr struct
  {
    const wchar_t* path; // on USB; on Bluetooth it looks different, and there is no audio device
    model_e        model;
    DWORD          report; // the output report's length
    const char*    name;
  }
  models [] = {
    { L"vid_054c&pid_0ce6&mi_03", model_e::dualsense,  48, "DualSense" },
    { L"vid_054c&pid_0df2&mi_03", model_e::dualsense,  64, "DualSense Edge" },
    { L"vid_054c&pid_09cc&mi_03", model_e::dualshock4, 32, "DualShock 4" },
    { L"vid_054c&pid_0ba0&mi_03", model_e::adaptor,    32, "DualShock 4 (wireless adaptor)" }
  };

  constexpr DEVPROPKEY key_container = { { 0x8c7ed206, 0x3f8a, 0x4827, { 0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c } }, 2 };
  constexpr DEVPROPKEY key_instance  = { { 0x78c34fc8, 0x104a, 0x4aca, { 0x9e, 0xa4, 0x52, 0x4d, 0x52, 0x99, 0x6e, 0x57 } }, 256 };

  struct pad_s
  {
    std::wstring path;
    size_t       model = 0;                    // in models
    GUID         container = { };
    std::wstring endpoint;                     // its audio device
    HANDLE       file  = INVALID_HANDLE_VALUE;
    HANDLE       event = nullptr;              // a report has come
    OVERLAPPED   io    = { };
    bool         reading = false,
                 gone    = false;
    uint8_t      report [64] = { };
    uint8_t      sticks [4]  = { };
    uint8_t      buttons     [2] = { };

    // From its last report
    bool         seen       = false,
                 absent     = false,           // the adaptor, without a controller
                 headphones = false;
    ULONGLONG    used       = 0;               // when a button or a stick last moved

    pad_s  (void) = default;
    pad_s  (const pad_s&) = delete;
    pad_s& operator= (const pad_s&) = delete;

    ~pad_s (void)
    {
      if (reading)
      {
        DWORD got = 0;

        CancelIoEx          (file, &io);
        GetOverlappedResult (file, &io, &got, TRUE);
      }

      if (file  != INVALID_HANDLE_VALUE) CloseHandle (file);
      if (event != nullptr)              CloseHandle (event);
    }

    bool
    Usable (void) const
    {
      return seen && (! gone) && (! absent) && (! headphones) && ! endpoint.empty ();
    }

    // Asks for its next report
    void
    Ask (void)
    {
      if (reading || gone)
        return;

      HidD_FlushQueue (file); // the newest one, not one from the last half second

      io        = { };
      io.hEvent = event;

      reading = ReadFile (file, report, sizeof (report), nullptr, &io) || GetLastError () == ERROR_IO_PENDING;
      gone    = ! reading;
    }

    void
    Answer (void)
    {
      DWORD got = 0;

      if (! reading)
        return;

      if (! GetOverlappedResult (file, &io, &got, FALSE))
      {
        if (GetLastError () == ERROR_IO_INCOMPLETE)
          return;

        reading = false;
        gone    = true;

        return;
      }

      reading = false;
      ResetEvent (event);

      if (got < 60 || report [0] != 0x01)
        return;

      const bool     dualsense = models [model].model == model_e::dualsense;
      const uint8_t* pressed   = &report [dualsense ? 8 : 5];

      bool moved = memcmp (buttons, pressed, sizeof (buttons)) != 0;

      for (int i = 0 ; i < 4 ; ++i)
        moved |= std::abs (report [1 + i] - sticks [i]) > 24;

      if (moved)
      {
        // The first report only says how it lies there
        used = seen ? GetTickCount64 () : used;

        memcpy (buttons, pressed,     sizeof (buttons));
        memcpy (sticks,  &report [1], sizeof (sticks));
      }

      headphones = dualsense ? (report [54] & 0x01) != 0 : (report [30] & 0x20) != 0;
      absent     = models [model].model == model_e::adaptor && (report [31] & 0x04) != 0;
      seen       = true;
    }

    bool
    Write (std::vector <uint8_t>& out)
    {
      OVERLAPPED writing = { };
      writing.hEvent     = CreateEventW (nullptr, TRUE, FALSE, nullptr);

      DWORD done = 0;
      bool  ok   = WriteFile (file, out.data (), static_cast <DWORD> (out.size ()), nullptr, &writing) ||
                   GetLastError () == ERROR_IO_PENDING;

      if (ok)
      {
        if (WaitForSingleObject (writing.hEvent, 200) != WAIT_OBJECT_0)
          CancelIoEx (file, &writing);

        ok = GetOverlappedResult (file, &writing, &done, TRUE);
      }

      CloseHandle (writing.hEvent);

      return ok;
    }

    // What its audio device plays on: its speaker, or its jack again
    bool
    Route (bool speaker)
    {
      std::vector <uint8_t> out (models [model].report, uint8_t { 0 });

      if (models [model].model == model_e::dualsense)
      {
        // It plays on its speaker by itself, and with path 0 only on the jack: nothing to put back
        if (! speaker)
          return true;

        out [ 0] = 0x02;
        out [ 1] = 0x80 | 0x20; // only these are set: audio control, speaker volume
        out [ 2] = 0x80;        // ... and audio control 2
        out [ 6] = 0x64;        // speaker volume: all of it
        out [ 8] = 3 << 4;      // path 3: the right channel to the speaker
        out [38] = 0x02;        // the speaker's preamplifier

        return Write (out);
      }

      uint8_t    route [3] = { 0xE0, 0x00, static_cast <uint8_t> (speaker ? 3 : 0) };
      const bool ok        = HidD_SetFeature (file, route, sizeof (route)) != FALSE;

      if (! speaker)
        return ok;

      out [ 0] = 0x05;
      out [ 1] = 0x80; // only this is set: speaker volume
      out [22] = 0x4F;
      out [23] = 0x85;

      return Write (out) && ok;
    }
  };

  // FAR's thread only
  std::vector <std::unique_ptr <pad_s>> pads;

  bool
  Container (const wchar_t* path, GUID& container)
  {
    wchar_t     instance [MAX_DEVICE_ID_LEN] = { };
    DEVINST     node = 0;
    DEVPROPTYPE type = 0;
    ULONG       size = sizeof (instance);

    if (CR_SUCCESS != CM_Get_Device_Interface_PropertyW (path, &key_instance, &type, reinterpret_cast <BYTE *> (instance), &size, 0) ||
        CR_SUCCESS != CM_Locate_DevNodeW                (&node, instance, CM_LOCATE_DEVNODE_NORMAL))
      return false;

    size = sizeof (container);

    return CR_SUCCESS == CM_Get_DevNode_PropertyW (node, &key_container, &type, reinterpret_cast <BYTE *> (&container), &size, 0);
  }

  // Each controller's audio device: the one in the same container
  void
  FindEndpoints (IMMDeviceEnumerator* devices)
  {
    ComPtr <IMMDeviceCollection> endpoints;
    UINT                         count = 0;

    if (FAILED (devices->EnumAudioEndpoints (eRender, DEVICE_STATE_ACTIVE, &endpoints)) || FAILED (endpoints->GetCount (&count)))
      return;

    for (UINT i = 0 ; i < count ; ++i)
    {
      ComPtr <IMMDevice>      endpoint;
      ComPtr <IPropertyStore> store;
      LPWSTR                  id    = nullptr;
      PROPVARIANT             value = { };

      if (FAILED (endpoints->Item (i, &endpoint)) || FAILED (endpoint->OpenPropertyStore (STGM_READ, &store)) ||
          FAILED (endpoint->GetId (&id)))
        continue;

      if (SUCCEEDED (store->GetValue (reinterpret_cast <const PROPERTYKEY &> (key_container), &value)) && value.vt == VT_CLSID)
        for (auto& pad : pads)
          if (IsEqualGUID (*value.puuid, pad->container))
            pad->endpoint = id;

      PropVariantClear (&value);
      CoTaskMemFree    (id);
    }
  }

  // The controllers that are here now; those FAR has already stay open.  False: one could not be opened
  bool
  FindPads (IMMDeviceEnumerator* devices)
  {
    std::erase_if (pads, [](const auto& pad) { return pad->gone; });

    bool look = false,
         all  = true;

    for (const auto& present : SK_FAR_Controllers_Paths ())
    {
      const wchar_t* path = present.c_str ();

      for (size_t i = 0 ; i < std::size (models) ; ++i)
      {
        if (StrStrIW (path, models [i].path) == nullptr ||
            std::ranges::any_of (pads, [&](const auto& pad) { return _wcsicmp (pad->path.c_str (), path) == 0; }))
          continue;

        auto pad = std::make_unique <pad_s> ();

        pad->path  = path;
        pad->model = i;

        // \\?\hid#... is a device Special K watches for the game; \\.\hid#... is the same one, unwatched
        std::wstring name (path);

        if (name.starts_with (L"\\\\?\\"))
          name [2] = L'.';

        if (! Container (path, pad->container))
        {
          all = false;
          continue;
        }

        pad->event = CreateEventW (nullptr, TRUE, FALSE, nullptr);
        pad->file  = CreateFileW  ( name.c_str (), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr );

        if (pad->event == nullptr || pad->file == INVALID_HANDLE_VALUE)
        {
          all = false;
          continue;
        }

        SK_LOGi0 (L"%hs found", models [i].name);

        pads.push_back (std::move (pad));
        look = true;
      }
    }

    // Its audio device can come a moment after the controller
    if (look || std::ranges::any_of (pads, [](const auto& pad) { return pad->endpoint.empty (); }))
      FindEndpoints (devices);

    return all;
  }

  // The one to play on: the last one used, or the one that plays now, or the first
  pad_s*
  BestPad (const pad_s* now)
  {
    pad_s* best = nullptr;

    for (auto& pad : pads)
    {
      if (pad->Usable () && (best == nullptr || pad->used > best->used || (pad->used == best->used && pad.get () == now)))
        best = pad.get ();
    }

    return best;
  }

  //
  // FAR's stream to one controller's speaker
  //
  constexpr DWORD output_rate = 48000; // the lines'; Windows converts it to the controller's

  struct output_s
  {
    pad_s*                        pad = nullptr;
    ComPtr <IAudioClient>         client;
    ComPtr <IAudioRenderClient>   render;
    ComPtr <IAudioEndpointVolume> volume;
    HANDLE                        event    = nullptr;
    UINT32                        frames   = 0;
    WORD                          channels = 0;
    float                         before   = -1.0f; // the device's volume in Windows before FAR's, < 0: left alone
    BOOL                          muted    = FALSE;
    int                           percent  = -1;    // FAR's volume, as set

    HRESULT
    Open (IMMDeviceEnumerator* devices, pad_s* to)
    {
      ComPtr <IMMDevice> device, usual;
      WAVEFORMATEX*      mix = nullptr;

      HRESULT hr = devices->GetDevice (to->endpoint.c_str (), &device);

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

      // Its volume in Windows is FAR's while FAR uses it, unless everything else plays there too
      LPWSTR id = nullptr;

      if (SUCCEEDED (devices->GetDefaultAudioEndpoint (eRender, eConsole, &usual)) && SUCCEEDED (usual->GetId (&id)) &&
          to->endpoint != id && SUCCEEDED (device->Activate (__uuidof (IAudioEndpointVolume), CLSCTX_ALL, nullptr, &volume)))
      {
        if (FAILED (volume->GetMasterVolumeLevelScalar (&before)) || FAILED (volume->GetMute (&muted)))
        {
          before = -1.0f;
          volume.Reset ();
        }
      }

      CoTaskMemFree (id);

      if (! pad->Route (true))
        SK_LOGi0 (L"%hs: could not be told to use its speaker (error %u)", models [pad->model].name, GetLastError ());

      Volume ();

      return client->Start ();
    }

    void
    Volume (void)
    {
      const int now = std::clamp (__FAR_PodSpeakerVolume, 0, 100);

      if (now == percent)
        return;

      percent = now;

      if (volume != nullptr)
      {
        volume->SetMasterVolumeLevelScalar (static_cast <float> (percent) / 100.0f, nullptr);
        volume->SetMute                    (FALSE,                                  nullptr);
      }
    }

    void
    Close (void)
    {
      if (client != nullptr)
        client->Stop ();

      // Back, unless somebody else changed it since
      if (volume != nullptr && before >= 0.0f)
      {
        float now = 0.0f;

        if (SUCCEEDED (volume->GetMasterVolumeLevelScalar (&now)) && std::abs (now - static_cast <float> (percent) / 100.0f) < 0.02f)
        {
          volume->SetMasterVolumeLevelScalar (before, nullptr);
          volume->SetMute                    (muted,  nullptr);
        }
      }

      if (pad != nullptr && ! pad->gone)
        pad->Route (false);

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

      // Without a volume of its own in Windows, the samples'
      const float gain = volume != nullptr ? 1.0f : std::pow (static_cast <float> (percent) / 100.0f, 2.0f);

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

  enum class state_e : int { off, no_pad, no_device, absent, headphones, failed, on };

  std::atomic <state_e> state { state_e::off };
  std::atomic <int>     using_model { 0 };

  // Why nothing plays: what the first controller lacks
  state_e
  WhyNot (void)
  {
    for (const auto& pad : pads)
      if (pad->seen && pad->headphones && ! pad->absent) return state_e::headphones;

    for (const auto& pad : pads)
      if (pad->seen && ! pad->absent && pad->endpoint.empty ()) return state_e::no_device;

    for (const auto& pad : pads)
      if (pad->absent) return state_e::absent;

    return state_e::no_pad;
  }

  DWORD
  WINAPI
  SpeakerThread (LPVOID)
  {
    const HRESULT com = CoInitializeEx (nullptr, COINIT_MULTITHREADED);

    {
      ComPtr <IMMDeviceEnumerator> devices;
      output_s                     output;

      constexpr ULONGLONG never = ~0ULL;

      ULONGLONG next_look = 0, last_look = 0, next_ask = 0, not_before = 0;
      bool      again     = false, // a second look soon, in case Windows' list was behind
                refused   = false; // a controller is here, but could not be opened

      // Set when an input device comes or goes: only then is there something to look for
      const HANDLE change       = CreateEventW (nullptr, FALSE, FALSE, nullptr);
      void*        notification = SK_FAR_Controllers_Subscribe (change);

      CoCreateInstance (__uuidof (MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS (&devices));

      if (devices == nullptr)
        WaitForSingleObject (stop, INFINITE);

      while (devices != nullptr)
      {
        const ULONGLONG now = GetTickCount64 ();

        auto Close = [&](void)
        {
          ready = false;
          output.Close ();

          for (auto& it : streams)
            it.playing.store (0, std::memory_order_release);
        };

        // Before a controller that has gone is dropped
        if (output.pad != nullptr && ! output.pad->Usable ())
        {
          SK_LOGi0 (L"%hs: no longer plays the Pod", models [output.pad->model].name);
          Close ();
        }

        // Both of these take a while: never in the middle of a line
        const bool idle = output.pad == nullptr ||
          std::ranges::all_of (streams, [](const auto& it) { return it.playing.load () == 0; });

        if (now >= next_look && idle)
        {
          last_look = now;
          refused   = ! FindPads (devices.Get ());
          next_look = again ? now + 1000 : never;
          again     = false;
        }

        if (now >= next_ask)
        {
          next_ask = now + 400;

          for (auto& pad : pads)
            pad->Ask ();
        }

        pad_s* best = BestPad (output.pad);

        if (best != output.pad && best != nullptr && now >= not_before && idle)
        {
          Close ();

          const HRESULT hr = output.Open (devices.Get (), best);

          if (SUCCEEDED (hr))
          {
            using_model = static_cast <int> (best->model);
            state       = state_e::on;
            ready       = true;

            SK_LOGi0 (L"%hs: plays the Pod (%u channels)", models [best->model].name, output.channels);
          }

          else
          {
            if (state != state_e::failed)
              SK_LOGi0 (L"%hs: its audio device could not be opened (%x)", models [best->model].name, hr);

            output.Close ();

            state      = state_e::failed;
            not_before = now + 5000;
          }
        }

        else if (output.pad == nullptr && now >= not_before)
          state = WhyNot ();

        // Nobody tells when a controller that is here can be used after all: its audio device can come a
        //   moment after it, and another program may have had it to itself
        const bool lacking = refused || std::ranges::any_of (pads, [](const auto& pad)
          { return pad->gone || (! pad->absent && pad->endpoint.empty ()); });

        if (lacking || notification == nullptr)
          next_look = std::min (next_look, last_look + 3000);

        // Without a controller there is nothing to do until one comes
        DWORD wait = 200;

        if (pads.empty () && now >= not_before)
          wait = next_look == never ? INFINITE : static_cast <DWORD> (next_look - std::min (next_look, now));

        // The end, a controller, the next buffer, or a report
        HANDLE things [16];
        DWORD  count = 0;

        things [count++] = stop;
        things [count++] = change;

        if (output.pad != nullptr)
          things [count++] = output.event;

        for (auto& pad : pads)
          if (pad->reading && count < std::size (things)) things [count++] = pad->event;

        const DWORD result = WaitForMultipleObjects (count, things, FALSE, wait);

        if (result == WAIT_OBJECT_0 || result == WAIT_FAILED)
          break;

        if (result == WAIT_OBJECT_0 + 1)
        {
          next_look = 0;
          next_ask  = 0; // one that has gone does not answer
          again     = true;
        }

        for (auto& pad : pads)
          pad->Answer ();

        if (output.pad != nullptr)
        {
          output.Volume ();

          if (FAILED (output.Play ()))
          {
            SK_LOGi0 (L"%hs: its audio device is gone", models [output.pad->model].name);

            output.pad->endpoint.clear ();
            Close ();
            next_look = 0;
          }
        }
      }

      ready = false;
      output.Close ();
      pads.clear   ();

      SK_FAR_Controllers_Unsubscribe (notification);
      CloseHandle                    (change);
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

  if (__FAR_PodSpeaker && Hook ())
  {
    if (stop == nullptr)
      stop = CreateEventW (nullptr, TRUE, FALSE, nullptr);

    ResetEvent (stop);

    thread = SK_Thread_CreateEx (SpeakerThread, L"[FAR] Controller Speaker");
  }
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

  ImGui::TreePush ("");

  if (ImGui::Checkbox ("Pod on the Controller's Speaker", &__FAR_PodSpeaker))
  {
    changed = true;
    ini_on->store (__FAR_PodSpeaker);
  }

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ( "The Pod's voice, the sounds of its window and radio calls come out of the speaker in your DualSense "
                        "or DualShock 4: 6O, 21O and others, and 2B or 9S when they call from somewhere else.\n\n"
                        "The controller has to be connected with a USB cable, or with Sony's wireless adaptor. If none is, "
                        "or if headphones are plugged into it, you hear everything on your normal speakers.\n\n"
                        "Movies always play on your normal speakers." );

  if (__FAR_PodSpeaker)
  {
    ImGui::TreePush ("");

    switch (state.load ())
    {
      case state_e::on:         ImGui::TextDisabled ("Plays on: %s", models [using_model.load ()].name);                     break;
      case state_e::absent:     ImGui::TextDisabled ("No controller is connected to the wireless adaptor");                 break;
      case state_e::headphones: ImGui::TextDisabled ("Headphones are plugged into the controller");                         break;
      case state_e::no_device:  ImGui::TextDisabled ("The controller's audio device is turned off or missing in Windows");  break;
      case state_e::failed:     ImGui::TextDisabled ("The controller's audio device could not be opened");                  break;
      default:                  ImGui::TextDisabled ("No DualSense or DualShock 4 found on USB");                           break;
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
                          "FAR sets the controller's volume in Windows to this while it plays there, and puts it back after." );

    if (ImGui::Checkbox ("Also on the Normal Speakers", &__FAR_PodSpeakerBoth))
    {
      changed = true;
      ini_both->store (__FAR_PodSpeakerBoth);
    }

    ImGui::TreePop ();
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

  static constexpr const char* states [] = { "off", "no controller", "no audio device", "no controller on the adaptor",
                                             "headphones", "the audio device could not be opened", "on" };

  std::string result =
    std::format ( "Pod on the Controller's Speaker: {}{}{}, hooks {}, volume {} %{}",
                    states [static_cast <int> (state.load ())], state == state_e::on ? ", " : "",
                      state == state_e::on ? models [using_model.load ()].name : "", hooked ? "on" : "off",
                        __FAR_PodSpeakerVolume, __FAR_PodSpeakerBoth ? ", on the normal speakers too" : "" );

  std::scoped_lock <std::mutex> guard (notes_lock);

  for (const auto& it : notes_posts)
    result += "\n  " + it;

  for (const auto& it : notes_played)
    result += std::format ( "\n  played {}: {:.2f} s at {} Hz, peak {:.2f}, {} gap(s), {} sample(s) lost, hash {:08x}", it.playing,
                              static_cast <double> (it.samples) / it.rate, it.rate, it.peak, it.gaps, it.lost, it.hash );

  return result;
}
