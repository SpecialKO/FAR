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
// NieR:Automata - H.264 and VP9 movies (part of the FAR plug-in)
//
//   The game plays its pre-rendered movies (data\movie\*.usm) with CRI Mana 2.09, which
//     only has CRI's MPEG-1 decoder ("MPV").  The USM container also allows H.264 and VP9
//       video (the @SFV header's mpeg_codec = 5 and 9), but the game has no decoder for
//         them, so such movies made with CRI's tools fail to play.  This adds FAR's own, on
//           top of Windows' Media Foundation decoders.  No CRI code is used.
//
//   VP9 is one raw frame (or superframe) per USM data chunk, as H.264 is one access unit,
//     so both go the same way; only the Media Foundation decoder differs.  Windows' VP9
//       decoder is the Store's "VP9 Video Extensions" (in Windows by default): an MFT its
//         package registers, found by enumerating decoders, not by its class id.
//
//   How CRI Mana picks a decoder:
//
//     criMvPly_AttachCodec (entry) adds { codec id, video interface, alpha interface } to a
//       small table (criMana_Initialize attaches MPV as id 1).  When a movie is opened, the
//         player looks up the header's mpeg_codec there, and the generic decoder layer
//           (criVdec) drives the codec only through the video interface: a table of ~30
//             function pointers (create, destroy, decode one picture, get a frame, ...).
//
//   FAR attaches ids 5 and 9, each with a copy of MPV's video interface, in which only the
//     slots that touch the bitstream are FAR's (the table holds 10 codecs in every release;
//       the next variable is 0xF0 bytes after it).  MPV's own slots still create the decoder handle,
//       its frame pool (planar YUV 4:2:0, pitch aligned to 128) and its queues, and hand
//         frames to the player, so everything the player sees stays as it is for MPEG-1:
//
//     slot 0x00, 0x08  init / finalize: nothing (MPV's own entry does them)
//     slot 0x20        destroy: stop FAR's decoder, then MPV's
//     slot 0x38        execute: as MPV's, which also resets the handle when stopped
//     slot 0x40        decode one picture: FAR's (MPV's decodes MPEG-1)
//     slot 0x50        reset (start, seek): flush FAR's decoder, then MPV's
//
//   The handle (MPV's, 0x268 bytes) as FAR's decode uses it:
//
//     +18 state (1 ready, 2 decoding, 3 done, 4 error)  +1C stop  +20 end of input  +24 busy
//     +28 / +2C  width / height the frame pool is made for (the USM header's)
//     +38 / +3C  frame rate n / d                           +58 frame queue  +180 input queue
//     +188 pictures waiting in the input  +18C pictures received  +190 frames handed out
//     +194 pictures decoded  +198 frames queued  +1A0 skips asked for  +1A4 frames skipped
//     +24C pictures output  +250 / +258 the player's picture data callback and its context
//     +260 1 = never skip   +F8 / +FC  the width and height of the last picture
//
//   Queues are CRI "stream joints": units moved between numbered lanes, called through a
//     vtable (+10 get, +18 unget, +20 put, +28 total size).  Input lanes: 0 free, 1 from the
//       demuxer, 2 a picture's USM chunks (execute moves them from 1).  Frame lanes: 0 free,
//         1 decoded, 2 held by the player.  A frame unit is 0xD8 bytes: +0 its buffer, +8 the
//           buffer's size, +10 the frame information the player copies (0xC0 bytes).
//
//   Media Foundation decodes on FAR's own thread: the decode slot runs under a lock that
//     all of Mana's players share, so it only queues the pictures and copies finished
//       frames.  4K at 60 FPS decodes in software on the CPU's cores.
//
//   The game's movie memory (its "MOVIE FILE" and "MOVIE VRAM" heaps) is made for 1080p;
//     a 4K movie's work area does not fit, and the game then ends the movie at once.  The
//       game makes those heaps before Special K loads FAR, so FAR makes its own, scaled by
//         the largest movie in data\movie and data\movie_logo, and the function the game
//           asks for its movie heaps returns FAR's.  The game makes its movie memory slots
//             from them on first use (after FAR loads), so all of its movie memory is FAR's.
//             FAR's heaps stay with the game: a reloaded FAR finds them again.
//
//   FAR's movie folder (FAR.Movies/Folder, default FAR\Movies in the game's folder) is laid
//     out as the game's data folder.  A movie there plays instead of the game's own, which
//       stays where it is: without FAR, or once FAR is unloaded, the game plays its own.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"NieR Movies"
#endif

#include "patching.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <d3d11_4.h>
#include <dxgi.h>
#include <emmintrin.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_set>

#pragma comment (lib, "mfuuid.lib")
#pragma comment (lib, "ole32.lib")

extern SK_LazyGlobal <sk::ParameterFactory> far_factory;
extern iSK_INI*                             far_prefs;
extern bool                                 SK_FAR_Reloaded;
extern bool                                 SK_FAR_LateLoad;

bool __FAR_H264Movies   = true;
bool __FAR_VP9Movies    = true;
bool __FAR_H264Hardware = true;  // decode on the GPU, if it can
bool __FAR_RTXVideoSR   = true;  // NVIDIA RTX Video Super Resolution, on GPU-decoded movies
bool __FAR_RTXVideoHDR  = true;  // NVIDIA RTX Video HDR, while the game outputs HDR10
bool __FAR_MovieHDR     = true;  // FAR's own SDR to HDR, on any GPU, where RTX Video HDR is not used
bool __FAR_MovieDeband  = true;  // Takes the bands out of smooth areas
int  __FAR_MovieHDRNits = 600;   // its brightest white

namespace
{

sk::ParameterBool* far_h264_movies   = nullptr;
sk::ParameterBool* far_vp9_movies    = nullptr;
sk::ParameterBool* far_h264_hardware = nullptr;
sk::ParameterBool* far_rtx_video_sr  = nullptr;
sk::ParameterBool* far_rtx_video_hdr = nullptr;
sk::ParameterBool* far_movie_hdr      = nullptr;
sk::ParameterInt*  far_movie_hdr_nits = nullptr;
sk::ParameterBool* far_movie_deband   = nullptr;
sk::ParameterInt*  far_movie_memory  = nullptr;
sk::ParameterStringW* far_movie_folder = nullptr;
int                movie_memory_auto = 0;   // 0 = from the movies' size, else the scale

//////////////////////////////////////////////////////////////////////////////
// RTX Video: NVIDIA's super resolution and SDR-to-HDR for video, done by the
//   driver in the D3D11 video processor when a stream extension asks for it.
//
//  With GPU decoding, FAR runs each decoded frame through a video processor on
//    its own device, into one slice of a texture array (the "ring") shared with
//      the game's device: scaled to the size the game draws movies at (super
//        resolution engages when that is larger), and as HDR10 while the game
//          outputs HDR10.  The frame still goes to the game as before, through
//            CRI's frame pool, with a tag in its first 12 Y bytes: which ring and
//              slice hold its processed copy, and its size.
//
//  The game draws a movie frame as one quad with its own pixel shader (Y, U and
//    V in three A8 textures, BT.601, into its SDR and linear HDR images, or the
//      first alone while it outputs SDR, with other shaders).  FAR's
//      replacement reads the tag from the Y texture on the GPU: with a valid tag
//        it draws the processed copy, else (MPEG-1 movies, or a stale ring) the
//          game's own conversion.  So which frame the game shows never matters
//            to FAR, and a frame without its copy still shows as before.
//
// SDR to HDR, FAR's own, on any GPU: the same shader can brighten what it writes to
//   the HDR image, which else ends at the game's 200 nits white.  Nothing changes up
//     to half of that white; from there colours rise along a cubic curve, white to the
//       set brightness (MovieHDRWhite).
//
//   * A colour counts by the middle of its luminance and its largest channel: by the
//       first alone a fire would stay as it was, by the second a blue sky would glare.
//
//   * Movies are 8 bit: near white the curve makes about four steps of one, which would
//       show as bands.  Noise of one step, only in what is added, hides them.
//
//   * Bright scenes are held back, so a white one does not glare: what a frame gains on
//       average nears 50 nits and never passes it (a small highlight gets all of its
//         brightness, an all white frame 250 nits).  A compute shader measures it at
//           each draw, from the frame alone, so nothing lags behind a cut or a flash.
//
//   The SDR image stays the game's, and so do movies with RTX Video HDR, which goes first.
//////////////////////////////////////////////////////////////////////////////
const GUID FAR_NV_VSR_GUID     = { 0xd43ce1b3, 0x1f4b, 0x48ac, { 0xba, 0xee, 0xc3, 0xc2, 0x53, 0x75, 0xe6, 0xf7 } };
const GUID FAR_NV_TRUEHDR_GUID = { 0xfdd62bb4, 0x620b, 0x4fd7, { 0x9a, 0xb3, 0x1e, 0x59, 0xd0, 0xd5, 0x44, 0xb3 } };

constexpr UINT    rtx_slices    = 12;   // frames decoded ahead (4) + CRI's pool + the game's, with room
constexpr uint8_t rtx_tag_a     = 0xFA, rtx_tag_b = 0xC7;
constexpr size_t  rtx_tag_bytes = 12;

// One movie's processed frames, shared with the game's device
struct rtx_ring_s
{
  uint8_t             id       = 0;
  UINT                width    = 0, height = 0;
  bool                hdr      = false;         // HDR10 (R10G10B10A2, PQ, BT.2020), else sRGB-like RGBA8
  HANDLE              texture  = nullptr;       // NT handles of FAR's device's objects
  HANDLE              fence    = nullptr;
  std::atomic <UINT64> signaled { 0 };          // the fence's value once the latest frame is done

  ~rtx_ring_s (void)
  {
    if (texture != nullptr) CloseHandle (texture);
    if (fence   != nullptr) CloseHandle (fence);
  }
};

// What every copy of FAR in the game uses together (after a reload, the movies that were open
//   play on in the copy before, and the new one draws them).  The name's 1 is this layout.
struct movie_shared_s
{
  std::atomic <uint32_t> picture;   // see game_picture
  std::atomic <uint32_t> ring_id;   // the last ring's: no two copies' frames have the same
};

movie_shared_s&
MovieShared (void)
{
  static movie_shared_s own = { };

  wchar_t name [64] = { };
  swprintf_s (name, L"Local\\FAR.Movies.1.%lu", GetCurrentProcessId ());

  // Zeroed by the first copy, and not closed: it is there until the game exits
  HANDLE map =
    CreateFileMappingW (INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof (movie_shared_s), name);

  void* view =
    map != nullptr ? MapViewOfFile (map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof (movie_shared_s)) : nullptr;

  return view != nullptr ? *static_cast <movie_shared_s *> (view) : own;
}

movie_shared_s&               movie_shared = MovieShared ();

std::mutex                    rtx_lock;
std::shared_ptr <rtx_ring_s>  rtx_current;      // the ring of the movie that opened last

// Seen by the render thread at the game's movie draws
std::atomic <bool>            rtx_draw_failed { false };  // FAR's movie shader cannot be used
std::atomic <UINT>            rtx_target_w    { 0 },
                              rtx_target_h    { 0 };      // the size the game draws movies at
std::atomic <UINT>            rtx_target_gen  { 0 };      // changes with it (and with the settings and the output)
std::atomic <bool>            rtx_target_sdr  { false };  // the last movie draw was for SDR output (its shader tells)

// The picture size of the last frame decoded for the game to convert itself (MPV's, and FAR's
//   H.264 frames without a processed copy): w | h << 16.  For RTX Video at the draw.
std::atomic <uint32_t>&       game_picture = movie_shared.picture;

// FAR was reloaded: this copy only plays the movies it had open (see SK_FAR_Movies_Shutdown),
//   and the new one draws them
std::atomic <bool>            movies_old_copy { false };

// What the last movie used, for the control panel
std::mutex                    status_lock;
std::wstring                  decoder_status;   // "GPU (name)" or "CPU"
std::wstring                  rtx_status;       // what RTX Video did, or why not
UINT                          gpu_vendor_seen = 0;

void
SetStatus (std::wstring& which, std::wstring text)
{
  std::scoped_lock lock (status_lock);
  which = std::move (text);
}

std::wstring
GetStatus (const std::wstring& which)
{
  std::scoped_lock lock (status_lock);
  return which;
}

// Whether the game outputs HDR10, for RTX Video HDR
bool
MovieOutputIsHDR (void)
{
  return (! rtx_target_sdr.load ()) && SK_FAR_HDRGameWhiteNits () > 0.0f;
}

// A video processor for RTX Video: which of the two the driver offers (has_sr, has_hdr, as
//   asked by sr and hdr), turned on, from the game's conversion (BT.601, studio range) to
//     HDR10 with RTX Video HDR, else SDR; the picture (src_w x src_h, at the input's top left)
//       scaled to out_w x out_h.  False if the driver offers neither.
bool
RtxConfigure ( ID3D11VideoContext* vctx, ID3D11VideoProcessor* vproc, bool sr, bool hdr,
               UINT src_w, UINT src_h, UINT out_w, UINT out_h, bool& has_sr, bool& has_hdr )
{
  UINT offers_sr = 0, offers_hdr = 0;

  if (sr)  vctx->VideoProcessorGetStreamExtension (vproc, 0, &FAR_NV_VSR_GUID,     sizeof (offers_sr),  &offers_sr);
  if (hdr) vctx->VideoProcessorGetStreamExtension (vproc, 0, &FAR_NV_TRUEHDR_GUID, sizeof (offers_hdr), &offers_hdr);

  has_sr  = (offers_sr  != 0);
  has_hdr = (offers_hdr != 0);

  if (! (has_sr || has_hdr))
    return false;

  struct { UINT version, method, enable; }                  vsr  = { 1, 2, 1 };
  struct { UINT version, method; UINT enable : 1, : 31; }   thdr = { 4, 3, 1 };

  if (has_sr)  vctx->VideoProcessorSetStreamExtension (vproc, 0, &FAR_NV_VSR_GUID,     sizeof (vsr),  &vsr);
  if (has_hdr) vctx->VideoProcessorSetStreamExtension (vproc, 0, &FAR_NV_TRUEHDR_GUID, sizeof (thdr), &thdr);

  ID3D11VideoContext1* vctx1 = nullptr;

  if (SUCCEEDED (vctx->QueryInterface (IID_PPV_ARGS (&vctx1))))
  {
    vctx1->VideoProcessorSetStreamColorSpace1 (vproc, 0, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601);
    vctx1->VideoProcessorSetOutputColorSpace1 (vproc, has_hdr ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                                              : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    vctx1->Release ();
  }

  const RECT src = { 0, 0, LONG (src_w), LONG (src_h) },
             dst = { 0, 0, LONG (out_w), LONG (out_h) };

  vctx->VideoProcessorSetStreamFrameFormat        (vproc, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
  vctx->VideoProcessorSetStreamSourceRect         (vproc, 0, TRUE, &src);
  vctx->VideoProcessorSetStreamDestRect           (vproc, 0, TRUE, &dst);
  vctx->VideoProcessorSetOutputTargetRect         (vproc, TRUE, &dst);
  vctx->VideoProcessorSetStreamAutoProcessingMode (vproc, 0, FALSE);

  return true;
}

// What RTX Video does, in words (the log and the control panel)
const wchar_t*
RtxSrText (bool has, bool asked)
{
  return has ? L"on" : (asked ? L"off in the driver" : (__FAR_RTXVideoSR ? L"not needed" : L"off"));
}

const wchar_t*
RtxHdrText (bool has, bool asked)
{
  return has ? L"on" : (asked ? L"off in the driver" : (__FAR_RTXVideoHDR ? L"off (SDR output)" : L"off"));
}

//////////////////////////////////////////////////////////////////////////////
// Media Foundation, loaded when first used (Windows "N" editions have none)
//////////////////////////////////////////////////////////////////////////////
struct mf_api_s
{
  HRESULT (STDAPICALLTYPE *Startup)            (ULONG, DWORD)                    = nullptr;
  HRESULT (STDAPICALLTYPE *Shutdown)           (void)                            = nullptr;
  HRESULT (STDAPICALLTYPE *CreateMediaType)    (IMFMediaType**)                  = nullptr;
  HRESULT (STDAPICALLTYPE *CreateSample)       (IMFSample**)                     = nullptr;
  HRESULT (STDAPICALLTYPE *CreateMemoryBuffer) (DWORD, IMFMediaBuffer**)         = nullptr;
  HRESULT (STDAPICALLTYPE *CreateAlignedMemoryBuffer) (DWORD, DWORD, IMFMediaBuffer**) = nullptr;
  HRESULT (STDAPICALLTYPE *CreateDXGIDeviceManager)   (UINT*, IMFDXGIDeviceManager**)  = nullptr;
  HRESULT (STDAPICALLTYPE *TEnumEx) (GUID, UINT32, const MFT_REGISTER_TYPE_INFO*, const MFT_REGISTER_TYPE_INFO*,
                                     IMFActivate***, UINT32*)                     = nullptr;

  bool load (void)
  {
    HMODULE hMod =
      LoadLibraryExW (L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);

    if (hMod == nullptr)
      return false;

    auto Get = [&](auto& fn, const char* name)
    {
      fn = reinterpret_cast <std::remove_reference_t <decltype (fn)>> (GetProcAddress (hMod, name));
      return fn != nullptr;
    };

    return Get (Startup,                   "MFStartup")             &&
           Get (Shutdown,                  "MFShutdown")            &&
           Get (CreateMediaType,           "MFCreateMediaType")     &&
           Get (CreateSample,              "MFCreateSample")        &&
           Get (CreateMemoryBuffer,        "MFCreateMemoryBuffer")  &&
           Get (CreateAlignedMemoryBuffer, "MFCreateAlignedMemoryBuffer") &&
          (Get (CreateDXGIDeviceManager,   "MFCreateDXGIDeviceManager"), true) && // optional: GPU decoding
          (Get (TEnumEx,                   "MFTEnumEx"),                 true);   // optional: VP9
  }

  // Loaded once, by whichever comes first: the load started after FAR's init (mfplat.dll
  //   and what it loads took ~20 ms, too long for the init), or the first movie decoder
  bool ready (void)
  {
    InitOnceExecuteOnce (&once, [](PINIT_ONCE, PVOID self, PVOID*) -> BOOL
    {
      auto* api = static_cast <mf_api_s *> (self);

      if (! (api->loaded = api->load ()))
        SK_LOGi0 (L"Movies: Media Foundation could not be loaded");

      return TRUE;
    }, this, nullptr);

    return loaded;
  }

  // Without loading it: Windows "N" editions have no mfplat.dll (until the Media Feature Pack)
  static bool installed (void)
  {
    wchar_t path [MAX_PATH] = { };

    const UINT len =
      GetSystemDirectoryW (path, MAX_PATH);

    return len != 0 && len < MAX_PATH - 12 && wcscat_s (path, L"\\mfplat.dll") == 0 &&
           GetFileAttributesW (path) != INVALID_FILE_ATTRIBUTES;
  }

  INIT_ONCE once   = INIT_ONCE_STATIC_INIT;
  bool      loaded = false;
} mf;

// Microsoft's H.264 decoder (msmpeg2vdec.dll)
constexpr CLSID CLSID_FAR_MSH264DecoderMFT =
  { 0x62CE7E72, 0x4C71, 0x4D20, { 0xB1, 0x5D, 0x45, 0x28, 0x31, 0xA8, 0x7D, 0x9D } };

template <typename T>
void SafeRelease (T*& p) { if (p != nullptr) { p->Release (); p = nullptr; } }

//////////////////////////////////////////////////////////////////////////////
// CRI Mana's structures, as the MPEG-1 decoder (criVmpv) uses them
//////////////////////////////////////////////////////////////////////////////
struct cri_chunk_s
{
  uint8_t* data;
  uint64_t size;
};

struct cri_sj_vtbl_s
{
  void* reserved [2];
  void  (*get)   (void* sj, int lane, int max_size, cri_chunk_s* chunk);
  void  (*unget) (void* sj, int lane, cri_chunk_s* chunk);
  void  (*put)   (void* sj, int lane, cri_chunk_s* chunk);
  int   (*total) (void* sj, int lane);
};

struct cri_sj_s
{
  const cri_sj_vtbl_s* vtbl;

  bool get   (int lane, cri_chunk_s& c) { c = { }; vtbl->get (this, lane, -1, &c); return c.data != nullptr; }
  void unget (int lane, cri_chunk_s& c) { vtbl->unget (this, lane, &c); }
  void put   (int lane, cri_chunk_s& c) { vtbl->put   (this, lane, &c); }
  int  total (int lane)                 { return vtbl->total (this, lane); }
};

// The codec table entry criMvPly_AttachCodec copies
struct cri_codec_entry_s
{
  uint32_t id;
  void*    video;
  void*    alpha;
};

constexpr uint32_t cri_codec_h264 = 5;
constexpr uint32_t cri_codec_vp9  = 9;
constexpr size_t   cri_vdec_slots = 0x108 / 8; // MPV's table, with the zeroed tail the layer reads

template <typename T> T& Field (void* h, size_t off) { return *reinterpret_cast <T *> (static_cast <uint8_t *> (h) + off); }

int32_t&  HandleI32 (void* h, size_t off) { return Field <int32_t>  (h, off); }
uint32_t& HandleU32 (void* h, size_t off) { return Field <uint32_t> (h, off); }
cri_sj_s* HandleSj  (void* h, size_t off) { return Field <cri_sj_s*> (h, off); }

// A USM chunk header: "@SFV", size (big-endian, after these 8 bytes), ..., data offset at +9,
//   padding at +A (big-endian), and its type at +F (0 = data, 1 = header, 2 = end, 3 = seek)
struct usm_chunk_s
{
  uint32_t total;   // the whole chunk: 8 + size
  uint32_t begin;   // its data: from here
  uint32_t end;     //   to here
  uint8_t  type;
};

uint32_t BE32 (const uint8_t* p) { return (uint32_t (p [0]) << 24) | (uint32_t (p [1]) << 16) | (uint32_t (p [2]) << 8) | p [3]; }
uint16_t BE16 (const uint8_t* p) { return  uint16_t ((p [0] << 8) | p [1]); }

bool
ParseUsmChunk (const cri_chunk_s& c, usm_chunk_s& out)
{
  if (c.data == nullptr || static_cast <uint32_t> (c.size) < 0x10)
    return false;

  const uint8_t* p = c.data;

  out.total = BE32 (p + 4) + 8;
  out.begin = 8 + p [9];
  out.type  = p [0xF] & 3;

  const uint32_t pad = BE16 (p + 0xA);

  if (p [9] == 0 || out.begin + pad > out.total)
    return false;

  out.end = out.total - pad;

  return true;
}

//////////////////////////////////////////////////////////////////////////////
// FAR's H.264 or VP9 decoder for one Mana decoder handle
//////////////////////////////////////////////////////////////////////////////
struct far_format_s
{
  GUID     subtype = { };
  UINT32   width   = 0, height = 0;   // the buffer's frame size
  UINT32   disp_w  = 0, disp_h = 0;   // the picture in it
  LONG     stride  = 0;
};

struct far_frame_s
{
  IMFSample*    sample = nullptr;
  far_format_s format;
  int           rtx_slot = -1;   // the ring slice with its processed copy, -1 none
  uint8_t       rtx_id   = 0;
};

void CopyPlane (uint8_t* dst, size_t dst_pitch, const uint8_t* src, size_t src_pitch, size_t width, size_t rows);

class far_decoder_s
{
public:
  static constexpr size_t max_frames = 4; // decoded and waiting for the frame pool

  bool start (uint32_t codec, UINT32 width, UINT32 height, UINT32 fr_n, UINT32 fr_d)
  {
    vp9_    = (codec == cri_codec_vp9);
    name_   = vp9_ ? L"VP9" : L"H.264";
    width_  = width;  height_ = height;
    fr_n_   = fr_n != 0 ? fr_n : 30000;
    fr_d_   = fr_d != 0 ? fr_d : 1000;

    thread_ =
      CreateThread (nullptr, 0, [](LPVOID p) -> DWORD
      {
        static_cast <far_decoder_s *> (p)->run ();
        return 0;
      }, this, 0, nullptr);

    if (thread_ == nullptr)
      return false;

    SetThreadDescription (thread_, vp9_ ? L"[FAR] VP9 Movie Decoder" : L"[FAR] H.264 Movie Decoder");

    std::unique_lock lock (lock_);
    cv_.wait (lock, [&] { return started_; });

    return (! failed_);
  }

  ~far_decoder_s (void)
  {
    {
      std::scoped_lock lock (lock_);
      quit_ = true;
    }
    cv_.notify_all ();

    if (thread_ != nullptr)
    {
      WaitForSingleObject (thread_, INFINITE);
      CloseHandle         (thread_);
    }

    for (auto& f : out_)   SafeRelease (f.sample);
    for (auto* s : spare_) s->Release   ();
  }

  // Everything below is called by the codec slots, under Mana's lock

  void push (std::vector <uint8_t>&& au)
  {
    {
      std::scoped_lock lock (lock_);

      in_.emplace_back (std::move (au));

      // Input after the end (the player concatenates or loops): decode on
      drain_req_ = false;
      drained_   = false;
    }
    cv_.notify_all ();
  }

  void drain (void)
  {
    {
      std::scoped_lock lock (lock_);

      if (drain_req_ || draining_ || drained_)
        return;

      drain_req_ = true;
    }
    cv_.notify_all ();
  }

  // Drops all input and output (start, seek, stop)
  void flush (void)
  {
    {
      std::scoped_lock lock (lock_);

      in_.clear ();

      for (auto& f : out_)
        recycle (f.sample);

      out_.clear ();

      flush_req_ = true;
      drain_req_ = false;
      draining_  = false;
      drained_   = false;
    }
    cv_.notify_all ();
  }

  bool failed  (void) { std::scoped_lock lock (lock_); return failed_; }
  bool vp9     (void) const { return vp9_; }

  // The end of the movie: drained and every frame taken
  bool finished (void)
  {
    std::scoped_lock lock (lock_);
    return drained_ && out_.empty () && in_.empty () && (! flush_req_);
  }

  bool pop (far_frame_s& frame)
  {
    std::scoped_lock lock (lock_);

    if (out_.empty ())
      return false;

    frame = out_.front ();
            out_.pop_front ();

    cv_.notify_all ();

    return true;
  }

  void release (far_frame_s& frame)
  {
    std::scoped_lock lock (lock_);
    recycle (frame.sample);
  }

private:
  void recycle (IMFSample*& s)
  {
    if (s != nullptr)
    {
      if (spare_.size () < max_frames + 2) spare_.push_back (s);
      else                                 s->Release ();
      s = nullptr;
    }
  }

  bool create (void)
  {
    if (! vp9_)
      return SUCCEEDED (CoCreateInstance (CLSID_FAR_MSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS (&mft_)));

    // The VP9 Video Extensions' decoder is registered by its package: enumerated, not made by class id
    if (mf.TEnumEx == nullptr)
      return false;

    MFT_REGISTER_TYPE_INFO in  = { MFMediaType_Video, MFVideoFormat_VP90 };
    IMFActivate**          all = nullptr;
    UINT32                 n   = 0;

    if (FAILED (mf.TEnumEx (MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
                              &in, nullptr, &all, &n)))
      return false;

    for (UINT32 i = 0; i < n; ++i)
    {
      if (mft_ == nullptr && SUCCEEDED (all [i]->ActivateObject (IID_PPV_ARGS (&mft_))))
        activate_ = all [i];
      else
        all [i]->Release ();
    }

    CoTaskMemFree (all);

    return mft_ != nullptr;
  }

  void destroy (void)
  {
    SafeRelease (mft_);

    if (activate_ != nullptr)
    {
      activate_->ShutdownObject ();
      SafeRelease (activate_);
    }
  }

  bool configure (void)
  {
    if (! create ())
    {
      SK_LOGi0 ( L"Media Foundation's %ws decoder is not installed%ws", name_,
                   vp9_ ? L" (the Microsoft Store's VP9 Video Extensions)" : L"" );
      return false;
    }

    hw_ = __FAR_H264Hardware && setup_hardware ();

    // The GPU may not take every stream: then the CPU decodes it
    if (! (set_input () && select_output ()))
    {
      if (! hw_)
        return false;

      SK_LOGi0 (L"The GPU's %ws decoder refused %ux%u; decoding on the CPU", name_, width_, height_);

      release_hardware ();

      if (! (set_input () && select_output ()))
        return false;
    }

    mft_->ProcessMessage (MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft_->ProcessMessage (MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    static bool once [2] = { };

    if (! std::exchange (once [vp9_], true))
      SK_LOGi0 (L"%ws decoder: %ws", name_, hw_ ? (L"GPU (" + gpu_name_ + L")").c_str () : L"CPU");

    SetStatus (decoder_status, std::wstring (name_) + (hw_ ? L", GPU (" + gpu_name_ + L")" : std::wstring (L", CPU")));

    return true;
  }

  bool set_input (void)
  {
    IMFMediaType* in_type = nullptr;

    if (FAILED (mf.CreateMediaType (&in_type)))
      return false;

    in_type->SetGUID   (MF_MT_MAJOR_TYPE,     MFMediaType_Video);
    in_type->SetGUID   (MF_MT_SUBTYPE,        vp9_ ? MFVideoFormat_VP90 : MFVideoFormat_H264);
    in_type->SetUINT32 (MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize  (in_type, MF_MT_FRAME_SIZE, width_, height_);
    MFSetAttributeRatio (in_type, MF_MT_FRAME_RATE, fr_n_,  fr_d_);

    const HRESULT hr =
      mft_->SetInputType (0, in_type, 0);

    in_type->Release ();

    if (FAILED (hr) && ! hw_)
      SK_LOGi0 (L"The %ws decoder refused %ux%u: %x", name_, width_, height_, hr);

    return SUCCEEDED (hr);
  }

  // The D3D11 device all movies decode on: FAR's own (not the game's), on the game's GPU
  //   (the processed frames are shared with its device), made once and never released.
  //     Special K's D3D11 hooks remember the last immediate context they saw and its
  //       device by address: a released device's context at the same address as a new
  //         one's would send them to the released device.
  static bool MovieDevice (ID3D11Device** ppDev, ID3D11DeviceContext** ppCtx)
  {
    static std::mutex           lock;
    static ID3D11Device*        device  = nullptr;
    static ID3D11DeviceContext* context = nullptr;
    static bool                 tried   = false;

    std::scoped_lock scope (lock);

    if (! std::exchange (tried, true))
    {
      auto create =
        reinterpret_cast <PFN_D3D11_CREATE_DEVICE> (
          GetProcAddress (LoadLibraryExW (L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), "D3D11CreateDevice") );

      IDXGIAdapter* game_adapter = nullptr;
      {
        SK_ComPtr <IDXGIDevice> game_dxgi;
        auto&                   rb = SK_GetCurrentRenderBackend ();

        if (rb.device.p != nullptr && SUCCEEDED (rb.device->QueryInterface (IID_PPV_ARGS (&game_dxgi.p))))
          game_dxgi->GetAdapter (&game_adapter);
      }

      if ( create != nullptr &&
           SUCCEEDED (create ( game_adapter, game_adapter != nullptr ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                                 nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                 &device, nullptr, &context )) )
      {
        // Decoders use it from their own threads
        ID3D11Multithread* mt = nullptr;

        if (SUCCEEDED (context->QueryInterface (IID_PPV_ARGS (&mt))))
        {
          mt->SetMultithreadProtected (TRUE);
          mt->Release                 ();
        }
      }

      SafeRelease (game_adapter);
    }

    if (device == nullptr)
      return false;

    device->AddRef  (); *ppDev = device;
    context->AddRef (); *ppCtx = context;

    return true;
  }

  // GPU decoding: FAR's movie device, handed to the decoder
  bool setup_hardware (void)
  {
    IMFAttributes* attrs = nullptr;
    UINT32         aware = 0;

    if (SUCCEEDED (mft_->GetAttributes (&attrs)))
    {
      attrs->GetUINT32 (MF_SA_D3D11_AWARE, &aware);
      attrs->Release   ();
    }

    if (aware == 0 || mf.CreateDXGIDeviceManager == nullptr || ! MovieDevice (&device_, &context_))
      return false;

    UINT token = 0;

    if ( FAILED (mf.CreateDXGIDeviceManager (&token, &manager_)) ||
         FAILED (manager_->ResetDevice (device_, token))          ||
         FAILED (mft_->ProcessMessage (MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast <ULONG_PTR> (manager_))) )
    {
      release_hardware ();
      return false;
    }

    IDXGIDevice*  dxgi    = nullptr;
    IDXGIAdapter* adapter = nullptr;

    if (SUCCEEDED (device_->QueryInterface (IID_PPV_ARGS (&dxgi))) && SUCCEEDED (dxgi->GetAdapter (&adapter)))
    {
      DXGI_ADAPTER_DESC desc = { };

      if (SUCCEEDED (adapter->GetDesc (&desc)))
      {
        gpu_name_   = desc.Description;
        gpu_vendor_ = desc.VendorId;
      }
    }

    SafeRelease (adapter);
    SafeRelease (dxgi);

    return true;
  }

  void release_hardware (void)
  {
    if (manager_ != nullptr && mft_ != nullptr)
      mft_->ProcessMessage (MFT_MESSAGE_SET_D3D_MANAGER, 0);

    release_rtx ();

    SafeRelease (staging_);
    SafeRelease (manager_);
    SafeRelease (context_);
    SafeRelease (device_);

    hw_ = false;
  }

  // RTX Video for this movie: a video processor with NVIDIA's extensions and a ring shared
  //   with the game's device.  Only on an NVIDIA GPU, once the game has drawn a movie frame
  //     (so FAR's replacement is ready and the size it draws at is known), and when there is
  //       something to do: a larger picture to scale up to, or HDR10 output.
  void setup_rtx (const far_format_s& f)
  {
    release_rtx ();

    rtx_format_ = f;
    rtx_gen_    = rtx_target_gen.load ();

    if (! hw_)
      return;

    if (gpu_vendor_ != 0)
      gpu_vendor_seen = gpu_vendor_;

    if (gpu_vendor_ != 0x10DE)
      return SetStatus (rtx_status, L"Not used: not an NVIDIA GPU");

    if (rtx_draw_failed.load ())
      return SetStatus (rtx_status, L"Not used: FAR's movie shader could not be used (see the log)");

    if (! (__FAR_RTXVideoSR || __FAR_RTXVideoHDR))
      return SetStatus (rtx_status, L"Off");

    // Until the game has drawn a movie frame, the picture's own size
    UINT out_w = rtx_target_w.load (), out_h = rtx_target_h.load ();

    if (out_w == 0 || out_h == 0) { out_w = f.disp_w; out_h = f.disp_h; }

    const bool hdr = __FAR_RTXVideoHDR && MovieOutputIsHDR ();
    const bool sr  = __FAR_RTXVideoSR  && (out_w > f.disp_w || out_h > f.disp_h);

    static int logged = -1;  // what was last logged, to log changes only
    const  int what   = (sr ? 1 : 0) | (hdr ? 2 : 0);

    auto fail = [&](const wchar_t* what_failed, HRESULT hr)
    {
      SK_LOGi0 (L"RTX Video: %ws failed (%x)", what_failed, hr);
      SetStatus (rtx_status, std::format (L"Not used: {} failed ({:x})", what_failed, static_cast <uint32_t> (hr)));
      release_rtx ();
    };

    if (! (sr || hdr))
    {
      if (std::exchange (logged, 0) != 0)
        SK_LOGi0 (L"RTX Video: not used for %ux%u (drawn at %ux%u, SDR output)", f.disp_w, f.disp_h, out_w, out_h);

      SetStatus ( rtx_status,
        std::format ( L"Not used for {}x{} drawn at {}x{}: {}", f.disp_w, f.disp_h, out_w, out_h,
                        __FAR_RTXVideoSR ? (__FAR_RTXVideoHDR ? L"no larger size to scale to, and SDR output"
                                                              : L"no larger size to scale to")
                                         : L"SDR output" ) );
      return;
    }

    HRESULT hr = S_OK;

    if ( FAILED (hr = device_->QueryInterface  (IID_PPV_ARGS (&vdev_))) ||
         FAILED (hr = context_->QueryInterface (IID_PPV_ARGS (&vctx_))) )
      return fail (L"the video device", hr);

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = { };
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate   = { fr_n_, fr_d_ };
    cd.OutputFrameRate  = { fr_n_, fr_d_ };
    cd.InputWidth       = f.width;   cd.InputHeight  = f.height;
    cd.OutputWidth      = out_w;     cd.OutputHeight = out_h;
    cd.Usage            = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    if ( FAILED (hr = vdev_->CreateVideoProcessorEnumerator (&cd, &venum_)) ||
         FAILED (hr = vdev_->CreateVideoProcessor           (venum_, 0, &vproc_)) )
      return fail (L"the video processor", hr);

    // What the driver offers (the NVIDIA App's switches)
    bool has_sr = false, has_hdr = false;

    if (! RtxConfigure (vctx_, vproc_, sr, hdr, f.disp_w, f.disp_h, out_w, out_h, has_sr, has_hdr))
    {
      if (std::exchange (logged, 4) != 4)
        SK_LOGi0 (L"RTX Video: the driver offers neither super resolution nor HDR (driver too old?)");

      SetStatus (rtx_status, L"Not used: the driver offers neither (off in the NVIDIA App, or too old)");
      return release_rtx ();
    }

    rtx_hdr_ = has_hdr;

    // The ring.  10-bit only for HDR10: super resolution alone into a 10-bit target gives
    //   HDR10 too (at Windows' SDR white), not SDR
    D3D11_TEXTURE2D_DESC td = { };
    td.Width      = out_w;
    td.Height     = out_h;
    td.MipLevels  = 1;
    td.ArraySize  = rtx_slices;
    td.Format     = rtx_hdr_ ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc = { 1, 0 };
    td.Usage      = D3D11_USAGE_DEFAULT;
    td.BindFlags  = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags  = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

    auto ring = std::make_shared <rtx_ring_s> ();
    ring->width  = out_w;
    ring->height = out_h;
    ring->hdr    = rtx_hdr_;

    IDXGIResource1* shared = nullptr;
    ID3D11Device5*  dev5   = nullptr;

    if ( FAILED (hr = device_->CreateTexture2D (&td, nullptr, &ring_))                   ||
         FAILED (hr = ring_->QueryInterface    (IID_PPV_ARGS (&shared)))                 ||
         FAILED (hr = shared->CreateSharedHandle (nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                    nullptr, &ring->texture))            ||
         FAILED (hr = device_->QueryInterface  (IID_PPV_ARGS (&dev5)))                   ||
         FAILED (hr = dev5->CreateFence        (0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS (&fence_))) ||
         FAILED (hr = fence_->CreateSharedHandle (nullptr, GENERIC_ALL, nullptr, &ring->fence))      ||
         FAILED (hr = context_->QueryInterface (IID_PPV_ARGS (&context4_))) )
    {
      SafeRelease (shared);
      SafeRelease (dev5);
      return fail (L"the shared frames", hr);
    }

    SafeRelease (shared);
    SafeRelease (dev5);

    for (UINT i = 0; i < rtx_slices; ++i)
    {
      D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd = { D3D11_VPOV_DIMENSION_TEXTURE2DARRAY };
      ovd.Texture2DArray.FirstArraySlice = i;
      ovd.Texture2DArray.ArraySize       = 1;

      if (FAILED (hr = vdev_->CreateVideoProcessorOutputView (ring_, venum_, &ovd, &out_views_ [i])))
        return fail (L"an output view", hr);
    }

    {
      std::scoped_lock lock (rtx_lock);

      ring->id    = static_cast <uint8_t> (++movie_shared.ring_id);
      rtx_ring_   = ring;
      rtx_current = ring;
    }

    const wchar_t* sr_text  = RtxSrText  (has_sr,  sr);
    const wchar_t* hdr_text = RtxHdrText (has_hdr, hdr);

    if (std::exchange (logged, what | 8) != (what | 8))
      SK_LOGi0 ( L"RTX Video: %ux%u -> %ux%u, super resolution %ws, HDR %ws",
                   f.disp_w, f.disp_h, out_w, out_h, sr_text, hdr_text );

    SetStatus ( rtx_status, std::format ( L"{}x{} to {}x{}: super resolution {}, HDR {}",
                                            f.disp_w, f.disp_h, out_w, out_h, sr_text, hdr_text ) );
  }

  void release_rtx (void)
  {
    {
      std::scoped_lock lock (rtx_lock);

      if (rtx_ring_ != nullptr && rtx_current == rtx_ring_)
        rtx_current.reset ();
    }

    rtx_ring_.reset ();

    for (auto& v : in_views_) { SafeRelease (v.view); SafeRelease (v.tex); }
    in_views_.clear ();

    for (auto*& v : out_views_) SafeRelease (v);

    SafeRelease (context4_);
    SafeRelease (fence_);
    SafeRelease (ring_);
    SafeRelease (vproc_);
    SafeRelease (venum_);
    SafeRelease (vctx_);
    SafeRelease (vdev_);

    rtx_slot_ = -1;
  }

  // A decoded GPU frame into the ring's next slice; sets rtx_slot_ (-1 if not)
  void process_rtx (IMFSample* gpu)
  {
    rtx_slot_ = -1;

    // The game draws movies at another size now (or has drawn the first frame)
    if (rtx_gen_ != rtx_target_gen.load () && rtx_format_.width != 0)
      setup_rtx (rtx_format_);

    if (vproc_ == nullptr || rtx_ring_ == nullptr)
      return;

    IMFMediaBuffer*  b   = nullptr;
    IMFDXGIBuffer*   dx  = nullptr;
    ID3D11Texture2D* tex = nullptr;
    UINT             sub = 0;

    if ( SUCCEEDED (gpu->GetBufferByIndex  (0, &b))               &&
         SUCCEEDED (b->QueryInterface      (IID_PPV_ARGS (&dx)))  &&
         SUCCEEDED (dx->GetResource        (IID_PPV_ARGS (&tex))) &&
         SUCCEEDED (dx->GetSubresourceIndex (&sub)) )
    {
      ID3D11VideoProcessorInputView* view = nullptr;

      for (auto& v : in_views_)
        if (v.tex == tex && v.sub == sub) { view = v.view; break; }

      if (view == nullptr)
      {
        if (in_views_.size () >= 32)
        {
          for (auto& v : in_views_) { SafeRelease (v.view); SafeRelease (v.tex); }
          in_views_.clear ();
        }

        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd = { 0, D3D11_VPIV_DIMENSION_TEXTURE2D };
        ivd.Texture2D.ArraySlice = sub;

        if (SUCCEEDED (vdev_->CreateVideoProcessorInputView (tex, venum_, &ivd, &view)))
        {
          tex->AddRef ();
          in_views_.push_back ({ tex, sub, view });
        }
      }

      if (view != nullptr)
      {
        const UINT slot = static_cast <UINT> (rtx_serial_++ % rtx_slices);

        D3D11_VIDEO_PROCESSOR_STREAM stream = { TRUE };
        stream.pInputSurface = view;

        if (SUCCEEDED (vctx_->VideoProcessorBlt (vproc_, out_views_ [slot], 0, 1, &stream)))
        {
          context4_->Signal (fence_, ++fence_value_);
          rtx_ring_->signaled.store (fence_value_);
          rtx_slot_ = static_cast <int> (slot);
        }

        else if (! std::exchange (blt_failed_, true))
          SK_LOGi0 (L"RTX Video: the video processor failed; frames are shown as decoded");
      }
    }

    SafeRelease (tex);
    SafeRelease (dx);
    SafeRelease (b);
  }

  // A GPU frame, copied to memory (NV12 at the frame's width): the frame pool's copy reads it
  //   as it reads the CPU decoder's, and the decoder gets its surface back at once
  IMFSample* read_back (IMFSample* gpu)
  {
    IMFMediaBuffer*  b   = nullptr;
    IMFDXGIBuffer*   dx  = nullptr;
    ID3D11Texture2D* tex = nullptr;
    IMFSample*       cpu = nullptr;
    UINT             sub = 0;

    far_format_s f;
    {
      std::scoped_lock lock (lock_);
      f = format_;
    }

    if ( SUCCEEDED (gpu->GetBufferByIndex  (0, &b))                 &&
         SUCCEEDED (b->QueryInterface      (IID_PPV_ARGS (&dx)))    &&
         SUCCEEDED (dx->GetResource        (IID_PPV_ARGS (&tex)))   &&
         SUCCEEDED (dx->GetSubresourceIndex (&sub)) )
    {
      D3D11_TEXTURE2D_DESC desc = { };
      tex->GetDesc (&desc);

      D3D11_TEXTURE2D_DESC have = { };

      if (staging_ != nullptr)
        staging_->GetDesc (&have);

      if (staging_ == nullptr || have.Width != desc.Width || have.Height != desc.Height || have.Format != desc.Format)
      {
        SafeRelease (staging_);

        D3D11_TEXTURE2D_DESC sd = { };
        sd.Width          = desc.Width;
        sd.Height         = desc.Height;
        sd.MipLevels      = 1;
        sd.ArraySize      = 1;
        sd.Format         = desc.Format;
        sd.SampleDesc     = { 1, 0 };
        sd.Usage          = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

        device_->CreateTexture2D (&sd, nullptr, &staging_);
      }

      D3D11_MAPPED_SUBRESOURCE map = { };

      if ( staging_ != nullptr && desc.Format == DXGI_FORMAT_NV12 &&
           desc.Width >= f.width && desc.Height >= f.height )
      {
        context_->CopySubresourceRegion (staging_, 0, 0, 0, 0, tex, sub, nullptr);

        if (SUCCEEDED (context_->Map (staging_, 0, D3D11_MAP_READ, 0, &map)))
        {
          IMFMediaBuffer* out  = nullptr;
          BYTE*           dst  = nullptr;
          DWORD           room = 0;

          const DWORD need = f.width * f.height * 3 / 2;

          cpu = new_output_sample ();

          if (cpu != nullptr && SUCCEEDED (cpu->GetBufferByIndex (0, &out)) && SUCCEEDED (out->Lock (&dst, &room, nullptr)))
          {
            if (room >= need)
            {
              const auto* src = static_cast <const BYTE *> (map.pData);

              CopyPlane (dst,                     f.width, src,                                 map.RowPitch, f.width, f.height);
              CopyPlane (dst + f.width * f.height, f.width, src + size_t (map.RowPitch) * desc.Height, map.RowPitch, f.width, f.height / 2);
            }

            out->Unlock           ();
            out->SetCurrentLength (room >= need ? need : 0);

            if (room < need)
            {
              std::scoped_lock lock (lock_);
              recycle (cpu);
            }
          }

          else if (cpu != nullptr)
          {
            std::scoped_lock lock (lock_);
            recycle (cpu);
          }

          SafeRelease (out);

          context_->Unmap (staging_, 0);
        }
      }
    }

    SafeRelease (tex);
    SafeRelease (dx);
    SafeRelease (b);

    return cpu;
  }

  // Planar 4:2:0 if the decoder gives it (a plain copy), else NV12
  bool select_output (void)
  {
    // The GPU gives NV12 (copied back as it is); the CPU decoder planar 4:2:0 if it can
    static const GUID preferred_cpu [] = {
      MFVideoFormat_I420, MFVideoFormat_IYUV, MFVideoFormat_NV12, MFVideoFormat_YV12
    };
    static const GUID preferred_gpu [] = {
      MFVideoFormat_NV12, MFVideoFormat_I420, MFVideoFormat_IYUV, MFVideoFormat_YV12
    };

    const auto& preferred = hw_ ? preferred_gpu : preferred_cpu;

    IMFMediaType* best      = nullptr;
    int           best_rank = INT_MAX;

    for (DWORD i = 0; ; ++i)
    {
      IMFMediaType* type = nullptr;

      if (FAILED (mft_->GetOutputAvailableType (0, i, &type)))
        break;

      GUID subtype = { };
      type->GetGUID (MF_MT_SUBTYPE, &subtype);

      for (int rank = 0; rank < static_cast <int> (std::size (preferred)); ++rank)
      {
        if (subtype == preferred [rank] && rank < best_rank)
        {
          SafeRelease (best);
          best      = type;
          best_rank = rank;
          type      = nullptr;
          break;
        }
      }

      SafeRelease (type);
    }

    if (best == nullptr || FAILED (mft_->SetOutputType (0, best, 0)))
    {
      SafeRelease (best);
      SK_LOGi0 (L"The %ws decoder has no 8-bit planar 4:2:0 output", name_);
      return false;
    }

    far_format_s f;

    best->GetGUID (MF_MT_SUBTYPE, &f.subtype);
    MFGetAttributeSize (best, MF_MT_FRAME_SIZE, &f.width, &f.height);

    f.disp_w = f.width;
    f.disp_h = f.height;

    MFVideoArea area = { };

    if (SUCCEEDED (best->GetBlob (MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast <UINT8 *> (&area), sizeof (area), nullptr)))
    {
      f.disp_w = std::min (static_cast <UINT32> (area.Area.cx), f.width);
      f.disp_h = std::min (static_cast <UINT32> (area.Area.cy), f.height);
    }

    UINT32 stride = 0;

    f.stride = SUCCEEDED (best->GetUINT32 (MF_MT_DEFAULT_STRIDE, &stride)) ? static_cast <LONG> (stride)
                                                                            : static_cast <LONG> (f.width);
    best->Release ();

    MFT_OUTPUT_STREAM_INFO info = { };
    mft_->GetOutputStreamInfo (0, &info);

    provides_samples_ = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                         MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    sample_size_      = info.cbSize;

    // The GPU's frames come back as NV12 at the frame's width, in FAR's own samples
    if (hw_)
    {
      if (f.subtype != MFVideoFormat_NV12)
      {
        SK_LOGi0 (L"The GPU's %ws decoder has no NV12 output", name_);
        return false;
      }

      f.stride     = static_cast <LONG> (f.width);
      sample_size_ = f.width * f.height * 3 / 2;
    }

    {
      std::scoped_lock lock (lock_);

      format_ = f;

      // Different sizes: the spare samples are of no use
      for (auto* s : spare_) s->Release ();
      spare_.clear ();
    }

    if (hw_)
      setup_rtx (f);

    static bool once [2] = { };

    if (! std::exchange (once [vp9_], true))
      SK_LOGi0 ( L"%ws decoder output: %ux%u (picture %ux%u), %hs", name_,
                   f.width, f.height, f.disp_w, f.disp_h,
                   f.subtype == MFVideoFormat_NV12 ? "NV12" : "planar 4:2:0" );

    return true;
  }

  IMFSample* new_output_sample (void)
  {
    {
      std::scoped_lock lock (lock_);

      if (! spare_.empty ())
      {
        IMFSample* s = spare_.back ();
                       spare_.pop_back ();

        // As new: the decoder fails (E_FAIL) on a sample that still has its last picture's
        //   attributes and length
        IMFMediaBuffer* b = nullptr;

        s->DeleteAllItems ();

        if (SUCCEEDED (s->GetBufferByIndex (0, &b)))
        {
          b->SetCurrentLength (0);
          b->Release          ();
        }

        return s;
      }
    }

    IMFSample*      s = nullptr;
    IMFMediaBuffer* b = nullptr;

    if (FAILED (mf.CreateSample (&s)))
      return nullptr;

    if (FAILED (mf.CreateAlignedMemoryBuffer (sample_size_, MF_64_BYTE_ALIGNMENT, &b)))
    {
      s->Release ();
      return nullptr;
    }

    s->AddBuffer (b);
    b->Release   ();

    return s;
  }

  enum class pull_e { frame, need_input, error };

  pull_e pull (IMFSample*& out)
  {
    out = nullptr;

    for (int attempt = 0; attempt < 4; ++attempt)
    {
      MFT_OUTPUT_DATA_BUFFER buf    = { };
      DWORD                  status = 0;

      if (! provides_samples_)
      {
        buf.pSample = new_output_sample ();

        if (buf.pSample == nullptr)
          return pull_e::error;
      }

      const HRESULT hr =
        mft_->ProcessOutput (0, 1, &buf, &status);

      SafeRelease (buf.pEvents);

      if (SUCCEEDED (hr))
      {
        if (hw_)
        {
          process_rtx (buf.pSample);

          out = read_back (buf.pSample);
          buf.pSample->Release ();

          if (out == nullptr)
          {
            SK_LOGi0 (L"%ws decoder: a GPU frame could not be read back", name_);
            return pull_e::error;
          }

          return pull_e::frame;
        }

        out = buf.pSample;
        return pull_e::frame;
      }

      if (buf.pSample != nullptr)
      {
        std::scoped_lock lock (lock_);
        recycle (buf.pSample);
      }

      if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT)
        return pull_e::need_input;

      if (hr == MF_E_TRANSFORM_STREAM_CHANGE)
      {
        if (! select_output ())
          return pull_e::error;

        continue;
      }

      SK_LOGi0 (L"%ws decoder output failed: %x (picture %lld)", name_, hr, fed_);
      return pull_e::error;
    }

    return pull_e::error;
  }

  bool feed (const std::vector <uint8_t>& au)
  {
    IMFMediaBuffer* b = nullptr;
    IMFSample*      s = nullptr;

    if (FAILED (mf.CreateMemoryBuffer (static_cast <DWORD> (au.size ()), &b)))
      return false;

    BYTE* p = nullptr;

    if (SUCCEEDED (b->Lock (&p, nullptr, nullptr)))
    {
      memcpy (p, au.data (), au.size ());
      b->Unlock           ();
      b->SetCurrentLength (static_cast <DWORD> (au.size ()));
    }

    if (FAILED (mf.CreateSample (&s)))
    {
      b->Release ();
      return false;
    }

    const LONGLONG duration =
      (10000000LL * fr_d_) / fr_n_;

    s->AddBuffer         (b);
    s->SetSampleTime     (fed_ * duration);
    s->SetSampleDuration (duration);
    b->Release           ();

    const HRESULT hr =
      mft_->ProcessInput (0, s, 0);

    s->Release ();

    if (hr == MF_E_NOTACCEPTING)
      return false;

    if (FAILED (hr))
      SK_LOGi0 (L"%ws decoder input failed: %x", name_, hr);

    ++fed_;

    return true; // a picture it could not use is dropped, not retried
  }

  void run (void)
  {
    const HRESULT hrCom = CoInitializeEx (nullptr, COINIT_MULTITHREADED);
    const bool    mf_up = mf.ready () && SUCCEEDED (mf.Startup (MF_VERSION, MFSTARTUP_LITE));
    const bool    ok    = mf_up && configure ();

    {
      std::scoped_lock lock (lock_);
      started_ = true;
      failed_  = (! ok);
    }
    cv_.notify_all ();

    bool pending_output = false; // the decoder may have frames we have not asked for

    while (ok)
    {
      std::vector <uint8_t> au;

      bool do_flush = false,
           do_drain = false,
           do_pull  = false;

      {
        std::unique_lock lock (lock_);

        cv_.wait (lock, [&]
        {
          const bool room = out_.size () < max_frames;

          return quit_ || flush_req_ ||
            (room && (pending_output || draining_ || (! in_.empty ()) || drain_req_));
        });

        if (quit_)
          break;

        if (flush_req_)
        {
          do_flush   = true;
          flush_req_ = false;
        }

        else
        {
          do_pull = true;

          if ((! pending_output) && (! draining_))
          {
            if (! in_.empty ())
            {
              au = std::move (in_.front ());
                              in_.pop_front ();
            }

            else if (drain_req_)
            {
              do_drain   = true;
              drain_req_ = false;
              draining_  = true;
            }
          }
        }
      }

      if (do_flush)
      {
        mft_->ProcessMessage (MFT_MESSAGE_COMMAND_FLUSH, 0);
        pending_output = false;
        fed_           = 0;
        continue;
      }

      if (! au.empty ())
      {
        if (! feed (au))
        {
          // Not accepted: it has frames to give first; put the picture back
          std::scoped_lock lock (lock_);

          if (! flush_req_)
            in_.emplace_front (std::move (au));
        }
      }

      if (do_drain)
        mft_->ProcessMessage (MFT_MESSAGE_COMMAND_DRAIN, 0);

      if (! do_pull)
        continue;

      // Take what the decoder has, while there is room
      pending_output = false;

      for (;;)
      {
        {
          std::scoped_lock lock (lock_);

          if (flush_req_ || quit_)
            break;

          if (out_.size () >= max_frames)
          {
            pending_output = true;
            break;
          }
        }

        IMFSample* sample = nullptr;

        const pull_e r =
          pull (sample);

        std::scoped_lock lock (lock_);

        if (r == pull_e::frame)
        {
          if (flush_req_) recycle (sample);
          else            out_.push_back ({ sample, format_, hw_ ? rtx_slot_ : -1,
                                              rtx_ring_ != nullptr ? rtx_ring_->id : uint8_t (0) });
          continue;
        }

        if (r == pull_e::need_input && draining_)
        {
          draining_ = false;
          drained_  = true;
        }

        if (r == pull_e::error)
          failed_ = true;

        break;
      }

      cv_.notify_all ();

      if (failed ())
        break;
    }

    if (mft_ != nullptr)
    {
      mft_->ProcessMessage (MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
      release_hardware ();
    }

    destroy ();

    {
      std::scoped_lock lock (lock_);

      for (auto* s : spare_) s->Release ();
      spare_.clear ();

      for (auto& f : out_) SafeRelease (f.sample);
      out_.clear ();
    }

    if (mf_up)
      mf.Shutdown ();

    if (SUCCEEDED (hrCom))
      CoUninitialize ();
  }

  HANDLE                  thread_ = nullptr;
  std::mutex              lock_;
  std::condition_variable cv_;

  bool started_   = false, failed_  = false, quit_      = false;
  bool flush_req_ = false, drain_req_ = false, draining_ = false, drained_ = false;

  std::deque <std::vector <uint8_t>> in_;
  std::deque <far_frame_s>          out_;
  std::vector <IMFSample *>          spare_;

  // The worker's own
  IMFTransform* mft_              = nullptr;
  IMFActivate*  activate_         = nullptr;  // VP9's: what made mft_
  bool          vp9_              = false;
  const wchar_t* name_            = L"H.264";
  bool          provides_samples_ = false;
  DWORD         sample_size_      = 0;

  bool                  hw_       = false;    // the GPU decodes
  ID3D11Device*         device_   = nullptr;
  ID3D11DeviceContext*  context_  = nullptr;
  IMFDXGIDeviceManager* manager_  = nullptr;
  ID3D11Texture2D*      staging_  = nullptr;  // a frame on its way back to memory
  std::wstring          gpu_name_;
  UINT                  gpu_vendor_ = 0;

  // RTX Video (see setup_rtx)
  struct in_view_s { ID3D11Texture2D* tex; UINT sub; ID3D11VideoProcessorInputView* view; };

  ID3D11VideoDevice*              vdev_     = nullptr;
  ID3D11VideoContext*             vctx_     = nullptr;
  ID3D11VideoProcessorEnumerator* venum_    = nullptr;
  ID3D11VideoProcessor*           vproc_    = nullptr;
  ID3D11Texture2D*                ring_     = nullptr;
  ID3D11Fence*                    fence_    = nullptr;
  ID3D11DeviceContext4*           context4_ = nullptr;
  ID3D11VideoProcessorOutputView* out_views_ [rtx_slices] = { };
  std::vector <in_view_s>         in_views_;
  std::shared_ptr <rtx_ring_s>    rtx_ring_;
  UINT64                          fence_value_ = 0;
  UINT64                          rtx_serial_  = 0;
  int                             rtx_slot_    = -1;   // of the frame pull () gave last
  bool                            rtx_hdr_     = false;
  bool                            blt_failed_  = false;
  UINT                            rtx_gen_     = 0;     // rtx_target_gen when set up
  far_format_s                   rtx_format_;          // what it was set up for
  LONGLONG      fed_              = 0;
  UINT32        width_ = 0, height_ = 0, fr_n_ = 0, fr_d_ = 0;
  far_format_s format_;  // under lock_
};

//////////////////////////////////////////////////////////////////////////////
// The codecs: ids 5 and 9 in CRI Mana's table
//////////////////////////////////////////////////////////////////////////////
using slot_void_pfn = void    (*)(void* h);
using slot_int_pfn  = int32_t (*)(void* h);

void*         mpv_slots   [cri_vdec_slots] = { };   // MPV's video interface, as it was
void**        h264_slots  = nullptr;                // FAR's copies, attached as ids 5 and 9: never freed
void**        vp9_slots   = nullptr;                //   (open movies call through them after a reload too)
slot_void_pfn mpv_destroy = nullptr;
slot_void_pfn mpv_execute = nullptr;
slot_void_pfn mpv_reset   = nullptr;

// MPV's decode slot, in MPV's own interface (every MPEG-1 movie calls it): FAR's, which notes
//   the picture's size for RTX Video at the draw
void**        mpv_table   = nullptr;
slot_int_pfn  mpv_decode  = nullptr;
bool          mpv_wrapped = false;

void    (*cri_AttachCodec) (cri_codec_entry_s*) = nullptr;
uint16_t*          cri_codec_count = nullptr;
cri_codec_entry_s* cri_codec_table = nullptr;
bool               codec_attached  = false;   // either
bool               h264_attached   = false;
bool               vp9_attached    = false;

struct far_handle_s
{
  far_decoder_s* decoder   = nullptr;
  bool                failed    = false;
  bool                accounted = false; // the end of the movie's frame count is settled
  uint32_t            received  = 0;     // pictures sent to the decoder since the last reset
  uint32_t            produced  = 0;     // frames from it (output or skipped)
};

std::mutex                                 handles_lock;
std::unordered_map <void*, far_handle_s> handles;

// Threads in FAR's slots (Shutdown waits for none before FAR's code goes away)
std::atomic <int32_t> slots_running = 0;

struct slot_guard_s
{
  slot_guard_s  (void) { ++slots_running; }
  ~slot_guard_s (void) { --slots_running; }
};

far_handle_s*
GetHandle (void* h)
{
  std::scoped_lock lock (handles_lock);

  auto it = handles.find (h);

  return it != handles.end () ? &it->second : nullptr;
}

void
ResetHandle (void* h)
{
  if (auto* s = GetHandle (h))
  {
    if (s->decoder != nullptr)
        s->decoder->flush ();

    s->accounted = false;
    s->received  = 0;
    s->produced  = 0;
  }
}

void Slot_Nothing (void*) { }

void
Slot_Destroy (void* h)
{
  slot_guard_s guard;

  far_decoder_s* decoder = nullptr;

  {
    std::scoped_lock lock (handles_lock);

    if (auto it = handles.find (h); it != handles.end ())
    {
      decoder = it->second.decoder;
      handles.erase (it);
    }
  }

  delete decoder;

  mpv_destroy (h);
}

void
Slot_Execute (void* h)
{
  slot_guard_s guard;

  // MPV's execute resets the handle once it is stopped (and not decoding)
  if (h != nullptr && HandleI32 (h, 0x1C) == 1 && HandleI32 (h, 0x24) != 1)
    ResetHandle (h);

  mpv_execute (h);
}

void
Slot_Reset (void* h)
{
  slot_guard_s guard;

  ResetHandle (h);
  mpv_reset   (h);
}

// The non-data chunks (ends of sections, seek points) the execute slot queued behind a
//   picture go back to the free lane, up to the next picture (MPV does the same)
void
ReleaseNonPictureChunks (cri_sj_s* in)
{
  while (in->total (2) > 0)
  {
    cri_chunk_s c = { };

    if (! in->get (2, c))
      break;

    usm_chunk_s u = { };

    const bool valid =
      ParseUsmChunk (c, u);

    if (valid && u.type == 0)
    {
      in->unget (2, c);
      break;
    }

    cri_chunk_s rest = { };

    if (valid && static_cast <uint32_t> (c.size) < u.total && in->total (2) > 0)
      in->get (2, rest);

    in->put (0, c);

    if (rest.data != nullptr)
      in->put (0, rest);
  }
}

// CRI's tools (Sofdec2, CRI Codecs) store VP9 as IVF: the first chunk starts with
//   the 32-byte file header, and every frame keeps its 12-byte frame header
//   (size, time). The decoder takes the bare frame.
void
StripIvf (std::vector <uint8_t>& au)
{
  auto U16 = [&](size_t at) { uint16_t v; memcpy (&v, au.data () + at, sizeof (v)); return v; };
  auto U32 = [&](size_t at) { uint32_t v; memcpy (&v, au.data () + at, sizeof (v)); return v; };

  if (au.size () >= 32 && memcmp (au.data (), "DKIF", 4) == 0)
  {
    const size_t header = std::clamp <size_t> (U16 (6), 32, au.size ());

    au.erase (au.begin (), au.begin () + header);
  }

  if (au.size () >= 12 && U32 (0) == au.size () - 12)
    au.erase (au.begin (), au.begin () + 12);
}

// One picture's USM chunk from input lane 2 (two units if it wrapped around the
//   demuxer's ring buffer) to the decoder; its units go back to the free lane
bool
TakePicture (void* h, far_handle_s& s)
{
  cri_sj_s* in = HandleSj (h, 0x180);

  cri_chunk_s c = { }, rest = { };

  if (! in->get (2, c))
    return false;

  usm_chunk_s u = { };

  if (ParseUsmChunk (c, u) && static_cast <uint32_t> (c.size) < u.total && in->total (2) > 0)
    in->get (2, rest);

  // The player's picture data callback (MPV calls it before each picture)
  using data_cb_pfn = void (*)(cri_chunk_s*, cri_chunk_s*, void*);

  if (auto cb = Field <data_cb_pfn> (h, 0x250); cb != nullptr)
    cb (&c, rest.data != nullptr ? &rest : nullptr, Field <void*> (h, 0x258));

  if (u.total != 0 && u.type == 0)
  {
    std::vector <uint8_t> au;
    au.reserve (u.end - u.begin);

    // The data range of the chunk, across both units
    auto Append = [&](const cri_chunk_s& part, uint32_t part_begin)
    {
      const uint32_t part_end = part_begin + static_cast <uint32_t> (part.size);
      const uint32_t from     = std::max (u.begin, part_begin);
      const uint32_t to       = std::min (u.end,   part_end);

      if (from < to)
        au.insert (au.end (), part.data + (from - part_begin), part.data + (to - part_begin));
    };

                              Append (c,    0);
    if (rest.data != nullptr) Append (rest, static_cast <uint32_t> (c.size));

    if (s.decoder->vp9 ())
      StripIvf (au);

    if (! au.empty ())
    {
      s.decoder->push (std::move (au));
      ++s.received;
    }
  }

  in->put (0, c);

  if (rest.data != nullptr)
    in->put (0, rest);

  --HandleI32 (h, 0x188);

  ReleaseNonPictureChunks (in);

  return true;
}

// Plane copies
void
CopyPlane (uint8_t* dst, size_t dst_pitch, const uint8_t* src, size_t src_pitch, size_t width, size_t rows)
{
  for (size_t y = 0; y < rows; ++y)
    memcpy (dst + y * dst_pitch, src + y * src_pitch, width);
}

void
SplitUV ( uint8_t* u, uint8_t* v, size_t dst_pitch,
          const uint8_t* uv, size_t src_pitch, size_t width, size_t rows )
{
  const __m128i lo = _mm_set1_epi16 (0x00FF);

  for (size_t y = 0; y < rows; ++y)
  {
    const uint8_t* s  = uv + y * src_pitch;
    uint8_t*       du = u  + y * dst_pitch;
    uint8_t*       dv = v  + y * dst_pitch;

    size_t x = 0;

    for (; x + 16 <= width; x += 16)
    {
      const __m128i a = _mm_loadu_si128 (reinterpret_cast <const __m128i *> (s + x * 2));
      const __m128i b = _mm_loadu_si128 (reinterpret_cast <const __m128i *> (s + x * 2 + 16));

      _mm_storeu_si128 (reinterpret_cast <__m128i *> (du + x),
        _mm_packus_epi16 (_mm_and_si128   (a, lo), _mm_and_si128   (b, lo)));
      _mm_storeu_si128 (reinterpret_cast <__m128i *> (dv + x),
        _mm_packus_epi16 (_mm_srli_epi16  (a, 8),  _mm_srli_epi16  (b, 8)));
    }

    for (; x < width; ++x)
    {
      du [x] = s [x * 2];
      dv [x] = s [x * 2 + 1];
    }
  }
}

// The frame pool's layout for a w x h frame (what MPV's get-frame slot computes)
struct pool_layout_s
{
  size_t y_pitch, c_pitch, rows, u_off, v_off, size;

  pool_layout_s (uint32_t w, uint32_t h)
  {
    const size_t w16 = (w + 15) & ~15u;

    y_pitch = (w16       + 127) & ~size_t (127);
    c_pitch = ((w16 / 2) + 127) & ~size_t (127);
    rows    = (h         +  31) & ~size_t (31);
    u_off   = y_pitch * rows;
    v_off   = u_off + c_pitch * (rows / 2);
    size    = v_off + c_pitch * (rows / 2);
  }
};

// A decoded frame into a free frame of the pool, queued for the player
void
OutputFrame (void* h, far_frame_s& f, cri_chunk_s& unit)
{
  uint8_t*       entry = unit.data;
  uint8_t*       buf   = Field <uint8_t*> (entry, 0x0);
  const uint32_t size  = Field <uint32_t> (entry, 0x8);

  // The picture, no larger than the pool was made for
  uint32_t w = std::min (f.format.disp_w, HandleU32 (h, 0x28)) & ~1u;
  uint32_t hgt = std::min (f.format.disp_h, HandleU32 (h, 0x2C)) & ~1u;

  if (pool_layout_s (w, hgt).size > size)
  {
    w   = HandleU32 (h, 0x28) & ~1u;
    hgt = HandleU32 (h, 0x2C) & ~1u;
  }

  const pool_layout_s dst (w, hgt);

  IMFMediaBuffer* b      = nullptr;
  IMF2DBuffer*    b2d    = nullptr;
  BYTE*           scan0  = nullptr;
  LONG            pitch  = f.format.stride;
  bool            locked = false;

  if (SUCCEEDED (f.sample->GetBufferByIndex (0, &b)))
  {
    if (SUCCEEDED (b->QueryInterface (IID_PPV_ARGS (&b2d))) && SUCCEEDED (b2d->Lock2D (&scan0, &pitch)))
      locked = true;

    else if (SUCCEEDED (b->Lock (&scan0, nullptr, nullptr)))
      locked = true;
  }

  if (locked && scan0 != nullptr && pitch > 0 && dst.size <= size)
  {
    const size_t src_pitch = static_cast <size_t> (pitch);
    const size_t src_rows  = f.format.height;
    const BYTE*  src_c     = scan0 + src_pitch * src_rows;

    CopyPlane (buf, dst.y_pitch, scan0, src_pitch, w, hgt);

    if (f.format.subtype == MFVideoFormat_NV12)
    {
      SplitUV (buf + dst.u_off, buf + dst.v_off, dst.c_pitch, src_c, src_pitch, w / 2, hgt / 2);
    }

    else
    {
      const BYTE* first  = src_c;
      const BYTE* second = src_c + (src_pitch / 2) * (src_rows / 2);

      if (f.format.subtype == MFVideoFormat_YV12)
        std::swap (first, second);

      CopyPlane (buf + dst.u_off, dst.c_pitch, first,  src_pitch / 2, w / 2, hgt / 2);
      CopyPlane (buf + dst.v_off, dst.c_pitch, second, src_pitch / 2, w / 2, hgt / 2);
    }
  }

  // RTX Video: which ring slice holds this frame's processed copy (see rtx_ring_s); without
  //   one, the draw processes the game's textures, the picture this size
  const int rtx_slot = movies_old_copy.load () ? -1 : f.rtx_slot;

  if (! (locked && rtx_slot >= 0))
    game_picture.store (w | (hgt << 16));

  if (locked && rtx_slot >= 0 && dst.size <= size && w >= rtx_tag_bytes)
  {
    const uint8_t id   = f.rtx_id,
                  slot = static_cast <uint8_t> (rtx_slot);

    const uint8_t tag [rtx_tag_bytes] = {
      rtx_tag_a, rtx_tag_b, id, slot, uint8_t (~id), uint8_t (~slot),
      uint8_t (w & 0xFF), uint8_t (w >> 8), uint8_t (hgt & 0xFF), uint8_t (hgt >> 8), 0x5A, 0xA5
    };

    memcpy (buf, tag, sizeof (tag));
  }

  if (locked)
  {
    if (b2d != nullptr) b2d->Unlock2D ();
    else                b->Unlock     ();
  }

  SafeRelease (b2d);
  SafeRelease (b);

  // The frame information, as MPV fills it for a decoded picture
  const uint32_t fr_n = HandleU32 (h, 0x38);
  const uint32_t fr_d = HandleU32 (h, 0x3C);

  Field <uint8_t*> (entry, 0x10) = buf;
  Field <uint32_t> (entry, 0x18) = 0;
  Field <uint32_t> (entry, 0x1C) = w;
  Field <uint32_t> (entry, 0x20) = hgt;
  Field <uint32_t> (entry, 0x24) = fr_d != 0 ? (fr_n * 1000) / fr_d : 1;
  Field <uint32_t> (entry, 0x28) = fr_n;
  Field <uint32_t> (entry, 0x2C) = fr_d;
  Field <uint64_t> (entry, 0x30) = 0;
  Field <uint64_t> (entry, 0x38) = fr_n;
  Field <uint32_t> (entry, 0xB8) = 0;
  Field <uint32_t> (entry, 0xC4) = 0;
  Field <uint32_t> (entry, 0xBC) = HandleU32 (h, 0x1A4);

  HandleU32 (h, 0xF8) = w;
  HandleU32 (h, 0xFC) = hgt;

  HandleSj (h, 0x58)->put (1, unit);

  ++HandleU32 (h, 0x194);
  ++HandleU32 (h, 0x198);
  ++HandleU32 (h, 0x24C);
}

// Slot 0x40: decode one picture.  Returns 1 if a frame was queued.
const wchar_t*
CodecName (uint32_t codec)
{
  return codec == cri_codec_vp9 ? L"VP9" : L"H.264";
}

int32_t
Decode (void* h, uint32_t codec)
{
  slot_guard_s guard;

  if (h == nullptr || HandleI32 (h, 0x1C) == 1 || HandleI32 (h, 0x18) != 2)
    return 0;

  cri_sj_s* frames = HandleSj (h, 0x58);

  if (frames->total (0) == 0)
    return 0;

  far_handle_s* s = nullptr;

  {
    std::scoped_lock lock (handles_lock);

    s = &handles [h];
  }

  if (s->failed)
    return 0;

  if (s->decoder == nullptr)
  {
    s->decoder = new far_decoder_s;

    if (! s->decoder->start (codec, HandleU32 (h, 0x28), HandleU32 (h, 0x2C), HandleU32 (h, 0x38), HandleU32 (h, 0x3C)))
    {
      SK_LOGi0 (L"%ws movie: the decoder did not start; the movie cannot play", CodecName (codec));
      s->failed = true;
      HandleI32 (h, 0x18) = 4;
      return 0;
    }

    SK_LOGi0 ( L"%ws movie: %ux%u at %.3f FPS", CodecName (codec), HandleU32 (h, 0x28), HandleU32 (h, 0x2C),
                 HandleU32 (h, 0x3C) != 0 ? double (HandleU32 (h, 0x38)) / HandleU32 (h, 0x3C) : 0.0 );
  }

  HandleI32 (h, 0x24) = 1;

  // Every waiting picture goes to the decoder's thread
  while (HandleI32 (h, 0x188) > 0)
  {
    if (! TakePicture (h, *s))
      break;
  }

  // The end of the input: decode what is left
  if (HandleI32 (h, 0x20) == 1 && HandleI32 (h, 0x188) <= 0 && HandleSj (h, 0x180)->total (1) == 0)
    s->decoder->drain ();

  int32_t      result = 0;
  far_frame_s frame;

  while (result == 0 && s->decoder->pop (frame))
  {
    ++s->produced;

    // The player asked to skip frames (it is behind)
    if (HandleI32 (h, 0x260) != 1 && HandleI32 (h, 0x1A0) > 0)
    {
      --HandleI32 (h, 0x1A0);
      ++HandleI32 (h, 0x1A4);
    }

    else
    {
      cri_chunk_s unit = { };

      if (frames->get (0, unit))
      {
        OutputFrame (h, frame, unit);
        result = 1;
      }
    }

    s->decoder->release (frame);
  }

  if (s->decoder->failed ())
  {
    SK_LOGi0 (L"%ws movie: decoding failed", CodecName (codec));
    s->failed = true;
    HandleI32 (h, 0x18) = 4;
  }

  // Pictures the decoder dropped count as skipped, or the player waits for them forever
  if (result == 0 && (! s->accounted) && s->decoder->finished ())
  {
    s->accounted = true;

    if (s->received > s->produced)
      HandleU32 (h, 0x1A4) += s->received - s->produced;
  }

  HandleI32 (h, 0x24) = 0;

  return result;
}

int32_t Slot_DecodeH264 (void* h) { return Decode (h, cri_codec_h264); }
int32_t Slot_DecodeVP9  (void* h) { return Decode (h, cri_codec_vp9);  }

bool
FindCodecTable (void)
{
  // criMvPly_AttachCodec: sub rsp,8 | movzx r8d,word [count] | mov [rsp+18h],rsi | xor esi,esi |
  //   mov [rsp+20h],rdi | mov [rsp],r14 ... lea r14,[table] at +2Dh
  patch_site_s attach = {
    "criMvPly_AttachCodec",
    "48 83 EC 08 44 0F B7 05 ?? ?? ?? ?? 48 89 74 24 18 33 F6 48 89 7C 24 20 4C 89 34 24", 0
  };

  // MPV's attach: { 1, MPV video interface (getter), MPV alpha interface (getter) }
  patch_site_s mpv = {
    "criMvPly_AttachMpvCodec",
    "48 83 EC 48 C7 44 24 20 01 00 00 00 E8 ?? ?? ?? ?? 48 89 44 24 28 E8 ?? ?? ?? ?? 48 8D 4C 24 20 48 89 44 24 30 E8", 0
  };

  if (! FindSite (attach) || ! FindSite (mpv))
    return false;

  if (memcmp (attach.addr + 0x2D, "\x4C\x8D\x35", 3) != 0)
    return false;

  cri_AttachCodec = reinterpret_cast <decltype (cri_AttachCodec)> (attach.addr);
  cri_codec_count = reinterpret_cast <uint16_t *>          (DecodeRipTarget (attach.addr + 0x04, 4, 8));
  cri_codec_table = reinterpret_cast <cri_codec_entry_s *> (DecodeRipTarget (attach.addr + 0x2D, 3, 7));

  // The video interface's getter: sub rsp,28h | lea rax,[name] | mov [..],rax | call .. | lea rax,[interface]
  uint8_t* getter =
    DecodeRipTarget (mpv.addr + 0x0C, 1, 5);

  if (memcmp (getter, "\x48\x83\xEC\x28\x48\x8D\x05", 7) != 0 || memcmp (getter + 0x17, "\x48\x8D\x05", 3) != 0)
  {
    SK_LOGi0 (L"MPV's video interface not found");
    return false;
  }

  auto** table =
    reinterpret_cast <void **> (DecodeRipTarget (getter + 0x17, 3, 7));

  // Its slots are the game's code (decode, reset, destroy, execute must be)
  auto* base = reinterpret_cast <uint8_t *> (GetModuleHandleW (nullptr));
  auto* nt   = reinterpret_cast <IMAGE_NT_HEADERS *> (base + reinterpret_cast <IMAGE_DOS_HEADER *> (base)->e_lfanew);
  auto* end  = base + nt->OptionalHeader.SizeOfImage;

  for (size_t slot : { 0x20, 0x38, 0x40, 0x50, 0x90 })
  {
    auto* fn = static_cast <uint8_t *> (table [slot / 8]);

    if (fn < base || fn >= end)
    {
      SK_LOGi0 (L"MPV's video interface slot %02zx is not the game's code", slot);
      return false;
    }
  }

  memcpy (mpv_slots, table, sizeof (mpv_slots));

  mpv_table = table;

  SK_LOGi0 (L"%-24hs @ %p", "MPV video interface", table);

  return true;
}

int32_t
Slot_DecodeMpv (void* h)
{
  slot_guard_s guard;

  const int32_t result = mpv_decode (h);

  if (result == 1 && h != nullptr)
  {
    const uint32_t size = (HandleU32 (h, 0x28) & 0xFFFF) | (HandleU32 (h, 0x2C) << 16);

    if (game_picture.exchange (size) != size)
      SetStatus (decoder_status, std::format (L"CPU (the game's MPEG-1, {}x{})", size & 0xFFFF, size >> 16));
  }

  return result;
}

// MPV's decode slot, FAR's until FAR unloads (old is the slot FAR's replaces)
bool
SetMpvDecode (void* fn, void* old)
{
  void** slot = &mpv_table [0x40 / 8];
  DWORD  prot = 0;

  if (! VirtualProtect (slot, sizeof (void *), PAGE_READWRITE, &prot))
    return false;

  const bool set =
    InterlockedCompareExchangePointer (slot, fn, old) == old;

  VirtualProtect (slot, sizeof (void *), prot, &prot);

  return set;
}

void
WrapMpvDecode (void)
{
  mpv_decode  = static_cast <slot_int_pfn> (mpv_slots [0x40 / 8]);
  mpv_wrapped = SetMpvDecode (reinterpret_cast <void *> (&Slot_DecodeMpv), mpv_slots [0x40 / 8]);

  if (! mpv_wrapped)
    SK_LOGi0 (L"MPEG-1 movies: MPV's decode slot could not be changed; no RTX Video for them");
}

void
AttachCodec (void)
{
  // Both codecs' interfaces, in one allocation
  h264_slots =
    static_cast <void **> (VirtualAlloc (nullptr, 2 * sizeof (mpv_slots), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));

  if (h264_slots == nullptr)
    return;

  vp9_slots = h264_slots + cri_vdec_slots;

  mpv_destroy = static_cast <slot_void_pfn> (mpv_slots [0x20 / 8]);
  mpv_execute = static_cast <slot_void_pfn> (mpv_slots [0x38 / 8]);
  mpv_reset   = static_cast <slot_void_pfn> (mpv_slots [0x50 / 8]);

  auto Attach = [](void** slots, uint32_t id, slot_int_pfn decode)
  {
    memcpy (slots, mpv_slots, sizeof (mpv_slots));

    slots [0x00 / 8] = reinterpret_cast <void *> (&Slot_Nothing);
    slots [0x08 / 8] = reinterpret_cast <void *> (&Slot_Nothing);
    slots [0x20 / 8] = reinterpret_cast <void *> (&Slot_Destroy);
    slots [0x38 / 8] = reinterpret_cast <void *> (&Slot_Execute);
    slots [0x40 / 8] = reinterpret_cast <void *> (decode);
    slots [0x50 / 8] = reinterpret_cast <void *> (&Slot_Reset);

    // A copy of this goes into the table (no alpha channel decoder)
    cri_codec_entry_s entry = { id, slots, nullptr };

    cri_AttachCodec (&entry);

    SK_LOGi0 (L"%ws movies: decoder attached as CRI Mana codec %u (%u codec(s))", CodecName (id), id, *cri_codec_count);
  };

  if (__FAR_H264Movies) { Attach (h264_slots, cri_codec_h264, &Slot_DecodeH264); h264_attached = true; }
  if (__FAR_VP9Movies)  { Attach (vp9_slots,  cri_codec_vp9,  &Slot_DecodeVP9);  vp9_attached  = true; }

  codec_attached = h264_attached || vp9_attached;
}

//////////////////////////////////////////////////////////////////////////////
// CRI's errors, in the log (the game sets no error callback, so they go unseen)
//////////////////////////////////////////////////////////////////////////////
//
//  All of CRI's criErr_Notify* functions end in one that calls the callback, if there is one:
//
//   mov rax,rsp | ... | mov rbp,rdx | mov edi,ecx | mov [rax-28h],r8 | mov [rax-20h],r9 |
//     shr r14,20h | mov r15d,r15d | call .. | mov rsi,[callback] | mov rbx,[..] | test rsi,rsi
//
//  It calls callback (message, high and low half of a pointer to the error's two arguments,
//    the error's parameter array).
using cri_err_callback_pfn = void (*)(const char* message, uint32_t args_hi, uint32_t args_lo, void* params);

cri_err_callback_pfn* cri_err_callback = nullptr;
cri_err_callback_pfn  cri_err_previous = nullptr;
std::atomic <uint32_t> cri_err_count   = 0;

void
CriErrorCallback (const char* message, uint32_t args_hi, uint32_t args_lo, void* params)
{
  // At most 200, in case something repeats every frame
  if (cri_err_count++ < 200)
  {
    // The arguments are two 8-byte slots, as an x64 va_list points to (%d, %s, ...)
    auto* args =
      reinterpret_cast <char *> ((uint64_t (args_hi) << 32) | args_lo);

    char text [512] = { };

    if (message != nullptr && args != nullptr)
      vsnprintf_s (text, _TRUNCATE, message, args);
    else
      strncpy_s   (text, message != nullptr ? message : "(no message)", _TRUNCATE);

    SK_LOGi0 (L"CRI: %hs", text);
  }

  if (cri_err_previous != nullptr)
      cri_err_previous (message, args_hi, args_lo, params);
}

void
SetCriErrorCallback (void)
{
  patch_site_s notify = {
    "criErr_Notify (common)",
    "48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 57 41 56 41 57 48 83 EC 30 4C 8D 70 D8 4C 8D 78 D8 "
    "48 8B EA 8B F9 4C 89 40 D8 4C 89 48 E0 49 C1 EE 20 45 8B FF E8 ?? ?? ?? ?? 48 8B 35 ?? ?? ?? ?? "
    "48 8B 1D ?? ?? ?? ?? 48 85 F6", 0
  };

  if (! FindSite (notify))
    return;

  cri_err_callback =
    reinterpret_cast <cri_err_callback_pfn *> (DecodeRipTarget (notify.addr + 0x39, 3, 7));

  cri_err_previous  = *cri_err_callback;
  *cri_err_callback = &CriErrorCallback;
}

//////////////////////////////////////////////////////////////////////////////
// The movies' size, and the game's movie memory
//////////////////////////////////////////////////////////////////////////////
struct usm_info_s
{
  uint32_t width = 0, height = 0, codec = 0;
};

// The first row of an @UTF table: the integer columns asked for
bool
ReadUtfInts (const uint8_t* b, size_t len, std::initializer_list <std::pair <const char*, uint32_t*>> want)
{
  if (len < 32 || memcmp (b, "@UTF", 4) != 0)
    return false;

  const uint32_t size = BE32 (b + 4);

  if (size + 8 > len || size < 24)
    return false;

  const uint8_t* t = b + 8;

  const uint32_t rows_off = BE32 (t +  0);
  const uint32_t str_off  = BE32 (t +  4);
  const uint16_t ncol     = BE16 (t + 16);

  size_t p   = 24;
  size_t row = rows_off;

  for (uint16_t c = 0; c < ncol && p + 5 <= size; ++c)
  {
    const uint8_t  flag = t [p];
    const uint32_t name = BE32 (t + p + 1);
    p += 5;

    const uint8_t storage = flag >> 4;
    const uint8_t type    = flag & 0xF;

    static const uint8_t sizes [16] = { 1, 1, 2, 2, 4, 4, 8, 8, 4, 0, 4, 8, 0, 0, 0, 0 };

    const size_t sz = sizes [type];

    const uint8_t* value = nullptr;

    if (storage == 3) { value = t + p;   p   += sz; }
    if (storage == 5) { value = t + row; row += sz; }

    if (value == nullptr || value + sz > t + size || sz == 0 || type > 7)
      continue;

    const char* col = reinterpret_cast <const char *> (t + str_off + name);

    if (str_off + name >= size)
      continue;

    for (auto& [key, out] : want)
    {
      if (strcmp (col, key) == 0)
      {
        switch (sz)
        {
          case 1: *out = value [0];        break;
          case 2: *out = BE16 (value);     break;
          case 4: *out = BE32 (value);     break;
          case 8: *out = BE32 (value + 4); break;
        }
      }
    }
  }

  return true;
}

bool
ReadUsmInfo (const std::filesystem::path& file, usm_info_s& info)
{
  std::ifstream f (file, std::ios::binary);

  std::vector <uint8_t> b (0x8000);

  f.read (reinterpret_cast <char *> (b.data ()), b.size ());
  b.resize (static_cast <size_t> (f.gcount ()));

  for (size_t off = 0; off + 0x20 <= b.size (); )
  {
    const uint32_t total = BE32 (&b [off + 4]) + 8;

    if (memcmp (&b [off], "@SFV", 4) == 0 && (b [off + 0xF] & 3) == 1)
    {
      const size_t data = off + 8 + b [off + 9];

      if (data < b.size ())
        return ReadUtfInts (&b [data], b.size () - data, {
          { "width", &info.width }, { "height", &info.height }, { "mpeg_codec", &info.codec }
        }) && info.width != 0;
    }

    if (total < 0x20)
      break;

    off += total;
  }

  return false;
}

// The immediate of mov edx,size right after lea r9,[name] in the game's heap setup
uint32_t*
FindHeapSize (const char* name)
{
  uint8_t* str =
    FindString (name);

  if (str == nullptr)
    return nullptr;

  std::vector <uint8_t> bytes, mask;
  ParsePattern ("4C 8D 0D ?? ?? ?? ?? BA", bytes, mask);

  uint32_t* found = nullptr;

  for (uint8_t* p = ScanCode (bytes, mask); p != nullptr; p = ScanCode (bytes, mask, p + 1))
  {
    if (DecodeRipTarget (p, 3, 7) == str)
    {
      if (found != nullptr)
        return nullptr; // not unique

      found = reinterpret_cast <uint32_t *> (p + 8);
    }
  }

  if (found == nullptr)
    SK_LOGi0 (L"Heap size not found: %hs", name);

  return found;
}

// The game's function that makes a root heap (memory of its own)
using heap_root_pfn      = int32_t (*)(void* heap, uint64_t size, uint32_t kind, const char* name);

// The 2017 code's takes the same, one register later (it does not use rcx)
using heap_root_2017_pfn = int32_t (*)(void* unused, void* heap, uint64_t size, uint32_t kind, const char* name);

heap_root_2017_pfn heap_root_2017 = nullptr;

int32_t
CreateRoot2017 (void* heap, uint64_t size, uint32_t kind, const char* name)
{
  return heap_root_2017 (nullptr, heap, size, kind, name);
}

constexpr size_t heap_handle_size = 0x30;  // what the game keeps of a heap (cleared by its own code)

// FAR's two movie heaps outlive a reload of FAR: the next copy finds them here
constexpr wchar_t far_heaps_variable [] = L"SK_FAR_MOVIE_HEAPS";

// FAR's heaps (kinds 1 and 4, as FILE ROOT and TEXTURE ROOT): made once a game, found again after
//   a reload. The 2017 code refers to its heaps by 32-bit offsets, so for it they are kept within
//     2 GiB of the game (near_game)
bool
MakeFarHeaps ( heap_root_pfn create,    bool      near_game, int    scale,
               uint64_t      file_size, uint64_t  vram_size,
               void*&        far_file,  void*&    far_vram,  bool&  made )
{
  far_file = nullptr;
  far_vram = nullptr;
  made     = false;

  wchar_t found [64] = { };

  if (GetEnvironmentVariableW (far_heaps_variable, found, _countof (found)) > 0)
    swscanf_s (found, L"%p;%p", &far_file, &far_vram);

  if (far_file != nullptr && far_vram != nullptr)
    return true;

  if (near_game)
  {
    auto* block =
      AllocNear (reinterpret_cast <uintptr_t> (GetModuleHandleW (nullptr)), 0x1000);

    DWORD                                                           dwOldProt = 0;
    if (block != nullptr && VirtualProtect (block, 0x1000, PAGE_READWRITE, &dwOldProt))
    {
      far_file = block;
      far_vram = block + 0x40;
    }
  }

  else
  {
    far_file = HeapAlloc (GetProcessHeap (), HEAP_ZERO_MEMORY, heap_handle_size);
    far_vram = HeapAlloc (GetProcessHeap (), HEAP_ZERO_MEMORY, heap_handle_size);
  }

  // Room for each slot's heap and its bookkeeping (1 MiB each)
  if (far_file == nullptr || far_vram == nullptr ||
      ! create (far_file, file_size + 0x400000, 1, "FAR MOVIE FILE") || // kind 1, as FILE ROOT
      ! create (far_vram, vram_size,            4, "FAR MOVIE VRAM"))   // kind 4, as TEXTURE ROOT
  {
    SK_LOGi0 (L"Movie memory: %dx (%llu MiB) could not be reserved", scale, (file_size + vram_size) >> 20);
    return false;
  }

  made = true;

  swprintf_s (found, L"%p;%p", far_file, far_vram);
  SetEnvironmentVariableW (far_heaps_variable, found);

  return true;
}

// A heap the 2017 code makes: where, and the heap it makes (the lea at heap_lea)
struct heap_site_2017_s
{
  uint8_t* site = nullptr;
  uint8_t* heap = nullptr;
};

heap_site_2017_s
FindHeapSite2017 (const char* name, const char* pattern, size_t heap_lea)
{
  uint8_t* str =
    FindString (name);

  if (str == nullptr)
    return { };

  std::vector <uint8_t> bytes, mask;
  ParsePattern (pattern, bytes, mask);

  uint8_t* found = nullptr;

  for (uint8_t* p = ScanCode (bytes, mask); p != nullptr; p = ScanCode (bytes, mask, p + 1))
  {
    if (DecodeRipTarget (p, 3, 7) == str)
    {
      if (found != nullptr)
        return { }; // not unique

      found = p;
    }
  }

  if (found == nullptr)
  {
    SK_LOGi0 (L"Heap not found: %hs", name);
    return { };
  }

  return { found, DecodeRipTarget (found + heap_lea, 3, 7) };
}

// The one rip-relative lea or mov whose target is one of targets, at offset in a match of pattern
uint8_t*
FindHeapRef2017 (const char* pattern, size_t offset, std::initializer_list <uint8_t *> targets)
{
  std::vector <uint8_t> bytes, mask;
  ParsePattern (pattern, bytes, mask);

  uint8_t* found = nullptr;

  for (uint8_t* p = ScanCode (bytes, mask); p != nullptr; p = ScanCode (bytes, mask, p + 1))
  {
    uint8_t* target =
      DecodeRipTarget (p + offset, 3, 7);

    if (std::find (targets.begin (), targets.end (), target) != targets.end ())
    {
      if (found != nullptr)
        return nullptr; // not unique

      found = p + offset;
    }
  }

  return found;
}

// A 7-byte rip-relative instruction (lea or mov), pointed at target
bool
RetargetRip (uint8_t* instr, const void* target)
{
  const int64_t disp =
    reinterpret_cast <const uint8_t *> (target) - (instr + 7);

  if (disp < INT32_MIN || disp > INT32_MAX)
    return false;

  const int32_t disp32 = static_cast <int32_t> (disp);

  WriteCode (instr + 3, &disp32, sizeof (disp32));

  return true;
}

// The 2017 code (the March and April 2017 Steam releases) makes the same heaps, with code of its own:
//
//   The movie heaps, children of FILE ROOT and TEXTURE ROOT:
//     lea rax,[name] | lea r8d,[rbx+1] | lea rdx,[heap] | mov [rsp+30h],rax | mov r9d,size | ...
//   The root heaps:
//     lea rax,[name] | lea rdx,[heap] | mov r9d,kind | mov r8d,size | mov [rsp+20h],rax | call create root
//
//  It has no getter: the movie code picks its heap itself, in two places
//
//   by kind:     lea rbx,[MOVIE VRAM] | jmp +7 | lea rbx,[MOVIE FILE]
//   its slots:   lea r13,[MOVIE FILE]      (each slot is a child heap of it)
//                mov rdi,[MOVIE FILE]      (its largest free block / the slot count is each slot's size)
//
//  All four go to FAR's heaps: with the size still read from the game's own, the slots stay as
//    small as for 1080p however large FAR's heap is (verified live, April 2017 build)
void
SupplyMovieMemory2017 (int scale)
{
  static constexpr const char* child =
    "48 8D 05 ?? ?? ?? ?? 44 8D 43 01 48 8D 15 ?? ?? ?? ?? 48 89 44 24 30 41 B9";

  static constexpr const char* root =
    "48 8D 05 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? 41 B9 ?? 00 00 00 41 B8 ?? ?? ?? ?? 48 89 44 24 20 E8";

  const auto movie_file = FindHeapSite2017 ("MOVIE FILE", child, 0x0B);
  const auto movie_vram = FindHeapSite2017 ("MOVIE VRAM", child, 0x0B);
  const auto file_root  = FindHeapSite2017 ("FILE ROOT",  root,  0x07);

  if (! (movie_file.site && movie_vram.site && file_root.site))
    return;

  heap_root_2017 =
    reinterpret_cast <heap_root_2017_pfn> (DecodeRipTarget (file_root.site + 0x1F, 1, 5));

  // FAR's heaps from before a reload: the references point there already
  void* prev_file = nullptr;
  void* prev_vram = nullptr;

  wchar_t found [64] = { };

  if (GetEnvironmentVariableW (far_heaps_variable, found, _countof (found)) > 0)
    swscanf_s (found, L"%p;%p", &prev_file, &prev_vram);

  auto* far_file_was = static_cast <uint8_t *> (prev_file);
  auto* far_vram_was = static_cast <uint8_t *> (prev_vram);

  uint8_t* by_kind =
    FindHeapRef2017 ("48 8D 1D ?? ?? ?? ?? EB 07 48 8D 1D ?? ?? ?? ??", 0, { movie_vram.heap, far_vram_was });

  uint8_t* slots =
    FindHeapRef2017 ("4C 8D 2D ?? ?? ?? ??", 0, { movie_file.heap, far_file_was });

  uint8_t* slot_size =
    FindHeapRef2017 ("48 8B 3D ?? ?? ?? ??", 0, { movie_file.heap, far_file_was });

  if ( by_kind   == nullptr || slots == nullptr || slot_size == nullptr ||
       memcmp (by_kind + 9, "\x48\x8D\x1D", 3) != 0 )
  {
    SK_LOGi0 (L"Movie memory: the 2017 code's movie heap references not found");
    return;
  }

  const uint8_t* by_kind_file = DecodeRipTarget (by_kind + 9, 3, 7);

  if (by_kind_file != movie_file.heap && by_kind_file != far_file_was)
  {
    SK_LOGi0 (L"Movie memory: the 2017 code's movie heap references not found");
    return;
  }

  const uint64_t file_size = uint64_t (*reinterpret_cast <uint32_t *> (movie_file.site + 0x19)) * scale;
  const uint64_t vram_size = uint64_t (*reinterpret_cast <uint32_t *> (movie_vram.site + 0x19)) * scale;

  // The game makes its heaps as it starts: before that, its function has no memory to make one from
  if (*reinterpret_cast <void **> (file_root.heap) == nullptr)
  {
    SK_LOGi0 (L"Movie memory: FAR loaded before the game made its heaps, so 4K movies may not play (2017 code)");
    return;
  }

  void* far_file = nullptr;
  void* far_vram = nullptr;
  bool  made     = false;

  if (! MakeFarHeaps (CreateRoot2017, true, scale, file_size, vram_size, far_file, far_vram, made))
    return;

  if (! (RetargetRip (by_kind,     far_vram) &&
         RetargetRip (by_kind + 9, far_file) &&
         RetargetRip (slots,       far_file) &&
         RetargetRip (slot_size,   far_file)))
  {
    SK_LOGi0 (L"Movie memory: FAR's heaps are too far from the game's code");
    return;
  }

  // The slots the game made already are child heaps of its own MOVIE FILE (its newest child at +10h):
  //   they stay as small until it restarts
  const bool slots_made =
    reinterpret_cast <void **> (movie_file.heap) [2] != nullptr;

  if (slots_made && made)
    SK_LOGi0 (L"Movie memory: the game made its movie memory before FAR loaded; restart the game for 4K movies");

  SK_LOGi0 ( L"Movie memory: %dx from FAR (MOVIE FILE %llu MiB, MOVIE VRAM %llu MiB%hs; 2017 code)",
               scale, file_size >> 20, vram_size >> 20, made ? "" : ", kept from before a reload" );
}

// The game's getter for its movie heaps, by kind (0 the movies' files, 1 and 2 their textures)
struct movie_getter_s
{
  uint8_t*       addr      = nullptr;
  uint8_t        code [30] = { };      // the game's own

  // Not made yet: FAR loaded before the game's own start-up (movie_getter_lock)
  bool           waits     = false;
  heap_root_pfn  create    = nullptr;
  int            scale     = 1;
  uint64_t       file_size = 0;
  uint64_t       vram_size = 0;
} movie_getter;

SRWLOCK movie_getter_lock = SRWLOCK_INIT;

// The getter hands out FAR's heaps, without a call into FAR:
//
//   lea eax,[rcx-1] | cmp eax,1 | ja file | mov rax,vram | ret | file: mov rax,file | ret
//     (30 bytes, as the game's)
void
SetMovieGetter (void* far_file, void* far_vram)
{
  uint8_t code [30] = { 0x8D, 0x41, 0xFF, 0x83, 0xF8, 0x01, 0x77, 0x0B,
                        0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xC3,
                        0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xC3 };

  memcpy (&code [10], &far_vram, 8);
  memcpy (&code [21], &far_file, 8);

  WriteCode (movie_getter.addr, code, sizeof (code));
}

// The getter until FAR's heaps are made: the game asks for the first time as it sets up its movies,
//   long after it has made its own heaps
void*
MovieHeap_FirstAsked (int kind)
{
  AcquireSRWLockExclusive (&movie_getter_lock);

  auto& g = movie_getter;

  if (std::exchange (g.waits, false))
  {
    void* far_file = nullptr;
    void* far_vram = nullptr;
    bool  made     = false;

    if (MakeFarHeaps (g.create, false, g.scale, g.file_size, g.vram_size, far_file, far_vram, made))
    {
      SetMovieGetter (far_file, far_vram);

      SK_LOGi0 ( L"Movie memory: %dx from FAR (MOVIE FILE %llu MiB, MOVIE VRAM %llu MiB), made as the game asked for it",
                   g.scale, g.file_size >> 20, g.vram_size >> 20 );
    }

    else
      WriteCode (g.addr, g.code, sizeof (g.code));
  }

  ReleaseSRWLockExclusive (&movie_getter_lock);

  // Either FAR's or the game's by now
  return reinterpret_cast <void* (*)(int)> (g.addr) (kind);
}

int MemoryScaleFor (uint32_t max_pixels);

void
SupplyMovieMemory (uint32_t max_pixels)
{
  const int scale =
    far_movie_memory->get_value () > 0 ? far_movie_memory->get_value ()
                                       : MemoryScaleFor (max_pixels);

  movie_memory_auto = scale;

  if (scale <= 1)
    return;

  if (game_state.is2017 ())
  {
    SupplyMovieMemory2017 (scale);
    return;
  }

  // The sizes the game gives its movie heaps, and the root heap function (called right after)
  //
  //   lea r9,[name] | mov edx,size | mov r8d,kind | lea rcx,[heap] | call create root
  uint32_t* movie_file = FindHeapSize ("MOVIE FILE");
  uint32_t* movie_vram = FindHeapSize ("MOVIE VRAM");
  uint32_t* file_root  = FindHeapSize ("FILE ROOT");

  if (! (movie_file && movie_vram && file_root))
    return;

  auto* root_call = reinterpret_cast <uint8_t *> (file_root) + 0x11;

  if (*root_call != 0xE8)
  {
    SK_LOGi0 (L"Movie memory: the game's heap function not found");
    return;
  }

  auto CreateRoot = reinterpret_cast <heap_root_pfn> (DecodeRipTarget (root_call, 1, 5));

  // The game's movie heaps, by kind (0 the movies' files, 1 and 2 their textures):
  //
  //   test ecx,ecx | je file | sub ecx,1 | je vram | cmp ecx,1 | jne file |
  //     vram: lea rax,[MOVIE VRAM] | ret | file: lea rax,[MOVIE FILE] | ret
  patch_site_s getter = {
    "Movie heap getter",
    "85 C9 74 12 83 E9 01 74 05 83 F9 01 75 08 48 8D 05 ?? ?? ?? ?? C3 48 8D 05 ?? ?? ?? ?? C3", 0
  };

  // Movie init, where the game makes its movie memory slots (on first use, from the getter's heap)
  //
  //   call [alloc] | test rax,rax | je .. | mov [slots],rax | test r14,r14 | jle
  patch_site_s slots = {
    "Movie slots",
    "FF 15 ?? ?? ?? ?? 48 85 C0 0F 84 ?? ?? ?? ?? 48 89 05 ?? ?? ?? ?? 4D 85 F6 7E", 0
  };

  if (! (FindSite (getter) && FindSite (slots)))
    return;

  const uint64_t file_size = uint64_t (*movie_file) * scale;
  const uint64_t vram_size = uint64_t (*movie_vram) * scale;

  movie_getter.addr = getter.addr;
  memcpy (movie_getter.code, getter.addr, sizeof (movie_getter.code));

  // Loaded with the game (a local Special K): FAR is here before any of the game's code has run.  Its
  //   heap function then has no memory to make a heap from and crashes, so FAR's heaps wait until
  //     the game asks for its own.  The game's file heap tells (the lea rcx before the call)
  if (*reinterpret_cast <void **> (DecodeRipTarget (root_call - 7, 3, 7)) == nullptr)
  {
    AcquireSRWLockExclusive (&movie_getter_lock);

    movie_getter.create    = CreateRoot;
    movie_getter.scale     = scale;
    movie_getter.file_size = file_size;
    movie_getter.vram_size = vram_size;
    movie_getter.waits     = true;

    // mov rax,MovieHeap_FirstAsked | jmp rax
    uint8_t ask [12] = { 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0 };

    void* const target = reinterpret_cast <void *> (&MovieHeap_FirstAsked);
    memcpy (&ask [2], &target, 8);

    WriteCode (getter.addr, ask, sizeof (ask));

    ReleaseSRWLockExclusive (&movie_getter_lock);

    SK_LOGi0 (L"Movie memory: %dx, made once the game asks for it (FAR loaded before the game's own start-up)", scale);
    return;
  }

  void* far_file = nullptr;
  void* far_vram = nullptr;
  bool  made     = false;

  if (! MakeFarHeaps (CreateRoot, false, scale, file_size, vram_size, far_file, far_vram, made))
    return;

  SetMovieGetter (far_file, far_vram);

  // Slots the game made already come from its own heaps: they stay as small until it restarts
  const bool slots_made =
    *reinterpret_cast <void **> (DecodeRipTarget (slots.addr + 15, 3, 7)) != nullptr;

  if (slots_made && made)
    SK_LOGi0 (L"Movie memory: the game made its movie memory before FAR loaded; restart the game for 4K movies");

  SK_LOGi0 ( L"Movie memory: %dx from FAR (MOVIE FILE %llu MiB, MOVIE VRAM %llu MiB%hs)",
               scale, file_size >> 20, vram_size >> 20, made ? "" : ", kept from before a reload" );
}

//////////////////////////////////////////////////////////////////////////////
// FAR's movie folder: a movie there plays instead of the game's own
//////////////////////////////////////////////////////////////////////////////
//
//  The folder is laid out as the game's data folder (movie\, movie_logo\).  The game's own
//    movies stay where they are, so without FAR (or with FAR unloaded) the game plays them.
//
//  CRI opens every file through one function: a UTF-8 (or ANSI) path and CreateFile's
//    arguments, then CreateFileW or CreateFileA.  FAR's detour opens the file in FAR's folder
//      instead when there is one by the same name.
//
//    mov [rsp+8],rbx | mov [rsp+10h],rbp | mov [rsp+18h],rsi | push rdi | sub rsp,460h |
//      cmp [utf8],0 | mov rdi,r9 | mov esi,r8d | mov ebp,edx | mov rbx,rcx | je .. | call ..
//
std::wstring movie_folder;  // full path, no trailing separator; empty: none (under movie_folder_lock)
std::wstring game_data;     // the game's data folder, the same way
std::wstring game_folder;   // the game's folder (the exe's)
SRWLOCK      movie_folder_lock = SRWLOCK_INIT;  // the control panel changes movie_folder

using cri_open_pfn = HANDLE (*)(const char*, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);

cri_open_pfn    CriOpen_Original = nullptr;
bool            cri_open_hooked  = false;
const uint32_t* cri_open_utf8    = nullptr;  // CRI's paths are UTF-8, else ANSI

// A full path with one separator between names (CRI writes "...\\data\movie/ev1402.usm")
std::wstring
FullPath (std::wstring path)
{
  std::wstring single;
  single.reserve (path.size ());

  for (size_t i = 0; i < path.size (); ++i)
  {
    wchar_t c = path [i] == L'/' ? L'\\' : path [i];

    // Keep a network path's leading pair
    if (c == L'\\' && i > 1 && (! single.empty ()) && single.back () == L'\\')
      continue;

    single.push_back (c);
  }

  wchar_t full [MAX_PATH * 2] = { };

  const DWORD len =
    GetFullPathNameW (single.c_str (), _countof (full), full, nullptr);

  std::wstring ret =
    (len != 0 && len < _countof (full)) ? std::wstring (full, len) : single;

  while ((! ret.empty ()) && ret.back () == L'\\')
    ret.pop_back ();

  return ret;
}

// The game's movie file a path names, as "movie\name.usm" (empty if it names none)
std::wstring
MovieName (const std::wstring& full)
{
  if (full.size () <= game_data.size () + 1 || full [game_data.size ()] != L'\\' ||
      _wcsnicmp (full.c_str (), game_data.c_str (), game_data.size ()) != 0)
    return { };

  const wchar_t* name = full.c_str () + game_data.size () + 1;

  if (_wcsnicmp (name, L"movie\\", 6) != 0 && _wcsnicmp (name, L"movie_logo\\", 11) != 0)
    return { };

  return name;
}

bool
IsFile (const std::wstring& path)
{
  const DWORD attrs = GetFileAttributesW (path.c_str ());

  return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

HANDLE
CriOpen_Detour ( const char* path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa,
                 DWORD disposition, DWORD flags, HANDLE template_file )
{
  wchar_t wide [MAX_PATH * 2] = { };

  std::wstring folder;
  {
    AcquireSRWLockShared (&movie_folder_lock);
    folder = movie_folder;
    ReleaseSRWLockShared (&movie_folder_lock);
  }

  if ( path != nullptr && (! folder.empty ()) &&
       MultiByteToWideChar ( (cri_open_utf8 != nullptr && *cri_open_utf8 != 0) ? CP_UTF8 : CP_ACP,
                               0, path, -1, wide, _countof (wide) ) > 0 )
  {
    const std::wstring name = MovieName (FullPath (wide));

    if (! name.empty ())
    {
      const std::wstring far_file = folder + L'\\' + name;

      if (IsFile (far_file))
      {
        HANDLE file =
          CreateFileW (far_file.c_str (), access, share, sa, disposition, flags, template_file);

        if (file != INVALID_HANDLE_VALUE)
        {
          SK_LOGi0 (L"Movie from FAR's folder: %ws", name.c_str ());
          return file;
        }

        SK_LOGi0 (L"Movie from FAR's folder: %ws could not be opened (%u), the game's plays", name.c_str (), GetLastError ());
      }
    }
  }

  return CriOpen_Original (path, access, share, sa, disposition, flags, template_file);
}

void
HookCriOpen (void)
{
  patch_site_s open = {
    "CRI file open",
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 81 EC 60 04 00 00 83 3D ?? ?? ?? ?? 00 "
    "49 8B F9 41 8B F0 8B EA 48 8B D9 74 ?? E8", 0
  };

  if (! FindSite (open))
    return;

  cri_open_utf8 = reinterpret_cast <const uint32_t *> (DecodeRipTarget (open.addr + 0x17, 2, 7));

  if ( MH_OK != SK_CreateFuncHook ( L"CRI File Open (FAR movie folder)", open.addr, CriOpen_Detour,
                                      reinterpret_cast <void **> (&CriOpen_Original) ) ||
       MH_OK != SK_ApplyQueuedHooks () )
  {
    SK_LOGi0 (L"Movie folder: CRI's file open could not be hooked");
    return;
  }

  cri_open_hooked = true;
}

//////////////////////////////////////////////////////////////////////////////
// FAR's movie folder: checked, and found where it is not quite where it is set
//////////////////////////////////////////////////////////////////////////////
bool
IsFolder (const std::wstring& path)
{
  const DWORD attrs = GetFileAttributesW (path.c_str ());

  return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

// Laid out as the game's data folder: a movie (or movie_logo) folder in it
bool
HasMovieFolders (const std::wstring& path)
{
  return IsFolder (path + L"\\movie") || IsFolder (path + L"\\movie_logo");
}

struct folder_check_s
{
  enum class state_e {
    none,       // no folder set
    ok,
    adjusted,   // set to a folder near the one with the movies (that one is used)
    missing,    // not there
    no_movies,  // there, without a movie folder
    several,    // several folders below it have movies: which one is not clear
    game_data   // the game's own data folder
  };

  state_e                    state = state_e::none;
  std::wstring               set;          // as set (full path)
  std::wstring               full;         // the folder used, empty if none
  std::wstring               setting;      // full, as FAR.ini keeps it (relative to the game's folder if in it)
  std::vector <std::wstring> candidates;   // several: the folders found
};

// A path for FAR.ini: relative to the game's folder when in it
std::wstring
SettingFor (const std::wstring& full)
{
  if ( full.size () > game_folder.size () + 1 && full [game_folder.size ()] == L'\\' &&
       _wcsnicmp (full.c_str (), game_folder.c_str (), game_folder.size ()) == 0 )
    return full.substr (game_folder.size () + 1);

  return full;
}

folder_check_s
CheckMovieFolder (const std::wstring& setting)
{
  folder_check_s c;

  if (setting.empty ())
    return c;

  // Relative to the game's folder, or a full path
  c.set = FullPath ((std::filesystem::path (game_folder) / setting).wstring ());

  auto use = [&](const std::wstring& full, folder_check_s::state_e state)
  {
    c.full    = full;
    c.setting = (state == folder_check_s::state_e::ok) ? setting : SettingFor (full);
    c.state   = (_wcsicmp (full.c_str (), game_data.c_str ()) == 0) ? folder_check_s::state_e::game_data : state;

    if (c.state == folder_check_s::state_e::game_data)
      c.full.clear ();

    return c;
  };

  if (! IsFolder (c.set))
  {
    c.state = folder_check_s::state_e::missing;
    return c;
  }

  if (HasMovieFolders (c.set))
    return use (c.set, folder_check_s::state_e::ok);

  // The movie folder itself
  const std::wstring leaf = std::filesystem::path (c.set).filename ().wstring ();

  if (_wcsicmp (leaf.c_str (), L"movie") == 0 || _wcsicmp (leaf.c_str (), L"movie_logo") == 0)
    return use (std::filesystem::path (c.set).parent_path ().wstring (), folder_check_s::state_e::adjusted);

  // A copy of the game's folder (data\movie), or a folder of such folders (1080p\data\movie)
  if (HasMovieFolders (c.set + L"\\data"))
    return use (c.set + L"\\data", folder_check_s::state_e::adjusted);

  std::error_code ec;

  for (const auto& sub : std::filesystem::directory_iterator (c.set, ec))
  {
    if (! sub.is_directory (ec))
      continue;

    const std::wstring path = sub.path ().wstring ();

    if      (HasMovieFolders (path))              c.candidates.push_back (path);
    else if (HasMovieFolders (path + L"\\data")) c.candidates.push_back (path + L"\\data");

    if (c.candidates.size () > 8)
      break;
  }

  if (c.candidates.size () == 1)
    return use (c.candidates.front (), folder_check_s::state_e::adjusted);

  c.state = c.candidates.empty () ? folder_check_s::state_e::no_movies
                                  : folder_check_s::state_e::several;
  return c;
}

struct movie_scan_s
{
  size_t   count      = 0,   // movies the game will play
           h264       = 0,
           vp9        = 0,
           from_far   = 0,   // of them, in FAR's folder
           far_h264   = 0,
           far_vp9    = 0;
  uint32_t max_pixels = 0;   // of the largest
  double   ms         = 0.0;
};

// The movies the game will play: FAR's (in far_root), then the game's that FAR's do not replace
movie_scan_s
ScanMovies (const std::wstring& far_root)
{
  movie_scan_s scan;

  LARGE_INTEGER start, end, freq;
  QueryPerformanceCounter   (&start);
  QueryPerformanceFrequency (&freq);

  std::unordered_set <std::wstring> seen;

  for (const std::wstring& root : { far_root, game_data })
  {
    if (root.empty ())
      continue;

    for (const wchar_t* folder : { L"movie", L"movie_logo" })
    {
      std::error_code ec;

      for (const auto& file : std::filesystem::directory_iterator (std::filesystem::path (root) / folder, ec))
      {
        if (_wcsicmp (file.path ().extension ().c_str (), L".usm") != 0)
          continue;

        // The game ships 4K logos (MPEG-1) that it never plays: they would make every game 4K-sized
        if (_wcsnicmp (file.path ().filename ().c_str (), L"logo_4k", 7) == 0)
          continue;

        std::wstring name = std::wstring (folder) + L'\\' + file.path ().filename ().wstring ();
        std::transform (name.begin (), name.end (), name.begin (), towlower);

        if (! seen.insert (name).second)
          continue;

        usm_info_s info;

        if (ReadUsmInfo (file.path (), info))
        {
          const bool from_far = (root == far_root);

          ++scan.count;

          if (from_far)
            ++scan.from_far;

          scan.max_pixels = std::max (scan.max_pixels, info.width * info.height);

          if (info.codec == cri_codec_h264)
          {
            ++scan.h264;

            if (from_far)
              ++scan.far_h264;
          }

          else if (info.codec == cri_codec_vp9)
          {
            ++scan.vp9;

            if (from_far)
              ++scan.far_vp9;
          }
        }
      }
    }
  }

  QueryPerformanceCounter (&end);

  scan.ms = 1000.0 * double (end.QuadPart - start.QuadPart) / double (freq.QuadPart);

  return scan;
}

// The movie memory FAR's heaps were made for (SupplyMovieMemory's scale), and what a scan needs
int
MemoryScaleFor (uint32_t max_pixels)
{
  // The game's movie memory fits 1080p; H.264 stores 1080p as 1088 lines (16-line blocks, VP9 8)
  constexpr uint32_t stock_pixels = 1920 * 1088;

  return static_cast <int> ((max_pixels + (stock_pixels - 1)) / stock_pixels);
}

// What the control panel shows; the render thread's, after SK_FAR_Movies_Init
folder_check_s movie_check;
movie_scan_s   movie_scan;

// Uses a folder setting: checked (and adjusted), then scanned
void
UseMovieFolder (const std::wstring& setting)
{
  movie_check = CheckMovieFolder (setting);

  AcquireSRWLockExclusive (&movie_folder_lock);
  movie_folder = cri_open_hooked ? movie_check.full : std::wstring ();
  ReleaseSRWLockExclusive (&movie_folder_lock);

  movie_scan = ScanMovies (movie_check.full);

  using state_e = folder_check_s::state_e;

  switch (movie_check.state)
  {
    case state_e::none:      SK_LOGi0 (L"Movie folder: none");                                          break;
    case state_e::missing:   SK_LOGi0 (L"Movie folder: %ws is not there", movie_check.set.c_str ());     break;
    case state_e::game_data: SK_LOGi0 (L"Movie folder: %ws is the game's own", movie_check.set.c_str ()); break;
    case state_e::no_movies: SK_LOGi0 (L"Movie folder: %ws has no movie folder in it", movie_check.set.c_str ()); break;
    case state_e::several:   SK_LOGi0 (L"Movie folder: %ws has %zu folders with movies below it; set one of them",
                                         movie_check.set.c_str (), movie_check.candidates.size ()); break;
    case state_e::adjusted:  SK_LOGi0 (L"Movie folder: %ws has no movie folder in it; using %ws",
                                         movie_check.set.c_str (), movie_check.full.c_str ()); [[fallthrough]];
    case state_e::ok:        SK_LOGi0 (L"Movie folder: %ws, %zu movie(s)", movie_check.full.c_str (), movie_scan.from_far); break;
  }
}

} // namespace

//////////////////////////////////////////////////////////////////////////////
// FAR
//////////////////////////////////////////////////////////////////////////////
static PTP_WORK movie_setup = nullptr;

static void SK_FAR_Movies_Setup (const std::wstring& folder);

void
SK_FAR_Movies_Init (void)
{
  far_h264_movies =
    dynamic_cast <sk::ParameterBool *> (far_factory->create_parameter <bool> (L"Play H.264 movies"));

  far_h264_movies->register_to_ini (far_prefs, L"FAR.Movies", L"H264");

  if (! far_h264_movies->load (__FAR_H264Movies))
        far_h264_movies->store (__FAR_H264Movies = true);

  far_vp9_movies =
    dynamic_cast <sk::ParameterBool *> (far_factory->create_parameter <bool> (L"Play VP9 movies"));

  far_vp9_movies->register_to_ini (far_prefs, L"FAR.Movies", L"VP9");

  if (! far_vp9_movies->load (__FAR_VP9Movies))
        far_vp9_movies->store (__FAR_VP9Movies = true);

  far_h264_hardware =
    dynamic_cast <sk::ParameterBool *> (far_factory->create_parameter <bool> (L"Decode H.264 and VP9 movies on the GPU"));

  far_h264_hardware->register_to_ini (far_prefs, L"FAR.Movies", L"HardwareDecoding");

  if (! far_h264_hardware->load (__FAR_H264Hardware))
        far_h264_hardware->store (__FAR_H264Hardware = true);

  far_rtx_video_sr =
    dynamic_cast <sk::ParameterBool *> (far_factory->create_parameter <bool> (L"NVIDIA RTX Video Super Resolution on GPU-decoded movies"));

  far_rtx_video_sr->register_to_ini (far_prefs, L"FAR.Movies", L"RTXVideoSuperResolution");

  if (! far_rtx_video_sr->load (__FAR_RTXVideoSR))
        far_rtx_video_sr->store (__FAR_RTXVideoSR = true);

  far_rtx_video_hdr =
    dynamic_cast <sk::ParameterBool *> (far_factory->create_parameter <bool> (L"NVIDIA RTX Video HDR on GPU-decoded movies, in HDR"));

  far_rtx_video_hdr->register_to_ini (far_prefs, L"FAR.Movies", L"RTXVideoHDR");

  if (! far_rtx_video_hdr->load (__FAR_RTXVideoHDR))
        far_rtx_video_hdr->store (__FAR_RTXVideoHDR = true);

  far_movie_hdr =
    dynamic_cast <sk::ParameterBool *> (far_factory->create_parameter <bool> (L"FAR's own SDR to HDR for movies, in HDR without RTX Video HDR"));

  far_movie_hdr->register_to_ini (far_prefs, L"FAR.Movies", L"SDRToHDR");

  if (! far_movie_hdr->load (__FAR_MovieHDR))
        far_movie_hdr->store (__FAR_MovieHDR = true);

  far_movie_deband =
    dynamic_cast <sk::ParameterBool *> (far_factory->create_parameter <bool> (L"Takes the bands out of the movies' smooth areas"));

  far_movie_deband->register_to_ini (far_prefs, L"FAR.Movies", L"ReduceBanding");

  if (! far_movie_deband->load (__FAR_MovieDeband))
        far_movie_deband->store (__FAR_MovieDeband = true);

  far_movie_hdr_nits =
    dynamic_cast <sk::ParameterInt *> (far_factory->create_parameter <int> (L"Its brightest white (Nits)"));

  far_movie_hdr_nits->register_to_ini (far_prefs, L"FAR.Movies", L"SDRToHDRNits");

  if (! static_cast <sk::iParameter *> (far_movie_hdr_nits)->load ())
    far_movie_hdr_nits->store (__FAR_MovieHDRNits);

  __FAR_MovieHDRNits =
    std::clamp (far_movie_hdr_nits->get_value (), FAR_HDR_GAME_PEAK, FAR_HDR_PEAK_MAX);

  far_movie_memory =
    dynamic_cast <sk::ParameterInt *> (far_factory->create_parameter <int> (L"Movie memory scale (0 = from the movies' size)"));

  far_movie_memory->register_to_ini (far_prefs, L"FAR.Movies", L"MemoryScale");

  if (! static_cast <sk::iParameter *> (far_movie_memory)->load ())
    far_movie_memory->store (0);

  far_movie_folder =
    dynamic_cast <sk::ParameterStringW *> (far_factory->create_parameter <std::wstring> (L"FAR's movie folder (laid out as the game's data folder)"));

  far_movie_folder->register_to_ini (far_prefs, L"FAR.Movies", L"Folder");

  // Empty in FAR.ini: no folder (Special K's load takes an empty value as missing)
  if (! static_cast <sk::iParameter *> (far_movie_folder)->load ())
  {
    if (! ( far_prefs->contains_section (L"FAR.Movies") &&
            far_prefs->get_section      (L"FAR.Movies").contains_key (L"Folder") ))
      far_movie_folder->store (L"FAR\\Movies");
  }

  // The game's folder, and FAR's movie folder (relative to the game's folder, or a full path)
  wchar_t exe [MAX_PATH] = { };
  GetModuleFileNameW (nullptr, exe, MAX_PATH);

  game_folder = FullPath (std::filesystem::path (exe).parent_path ().wstring ());
  game_data   = FullPath (game_folder + L"\\data");

  static std::wstring folder;
                      folder = far_movie_folder->get_value ();

  // The rest on another thread: FAR's init waits for it (SK_FAR_Movies_InitWait) before it returns
  movie_setup =
    SK_FAR_Pool_Start ([] { SK_FAR_Movies_Setup (folder); }, L"[SK] NieR:Automata Movie Setup", true);
}

void
SK_FAR_Movies_InitWait (void)
{
  SK_FAR_Pool_Wait (std::exchange (movie_setup, nullptr));
}

// Scans, hooks, the game's movie memory and the codecs; nothing here touches FAR.ini
static void
SK_FAR_Movies_Setup (const std::wstring& folder)
{
  // Hooked whether or not the folder has movies now: it can be changed in the control panel
  HookCriOpen    ();
  UseMovieFolder (folder);

  SK_LOGi0 ( L"Movies: %zu read in %.1f ms, %zu H.264, %zu VP9, largest %u pixels",
               movie_scan.count, movie_scan.ms, movie_scan.h264, movie_scan.vp9, movie_scan.max_pixels );

  const uint32_t max_pixels = movie_scan.max_pixels;

  SupplyMovieMemory (max_pixels);

  SetCriErrorCallback ();

  const bool codecs = FindCodecTable ();

  if (codecs)
    WrapMpvDecode ();

  if (! (__FAR_H264Movies || __FAR_VP9Movies))
    return;

  if (! mf.installed ())
  {
    SK_LOGi0 (L"H.264 and VP9 movies: Windows has no Media Foundation (an N edition without the Media Feature Pack)");
    return;
  }

  if (codecs)
  {
    AttachCodec ();

    // Not waited for: the first movie decoder waits for it, if it has to
    SK_FAR_Pool_Start ([] { mf.ready (); }, L"[SK] NieR:Automata Media Foundation", false);
  }
}

void SK_FAR_Movies_ReleaseGameObjects (void);

// Before another copy of FAR takes over (a reload): out of CRI Mana's table, for movies opened
//   from now on.  The ones that are open play on in this copy: the game opens a cutscene's movie
//     long before it plays it, and closes one whose decoder stops for good (the cutscene is then
//       only heard).
void
SK_FAR_Movies_Shutdown (void)
{
  SK_FAR_Movies_ReleaseGameObjects ();

  // The game never asked for its movie heaps: its own getter back
  AcquireSRWLockExclusive (&movie_getter_lock);

  if (std::exchange (movie_getter.waits, false))
    WriteCode (movie_getter.addr, movie_getter.code, sizeof (movie_getter.code));

  ReleaseSRWLockExclusive (&movie_getter_lock);

  if (cri_err_callback != nullptr && *cri_err_callback == &CriErrorCallback)
     *cri_err_callback = cri_err_previous;

  // MPV's decode slot back, and no thread left in FAR's
  if (std::exchange (mpv_wrapped, false))
  {
    if (! SetMpvDecode (reinterpret_cast <void *> (mpv_decode), reinterpret_cast <void *> (&Slot_DecodeMpv)))
    {
      HMODULE self = nullptr;
      GetModuleHandleExW ( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                             reinterpret_cast <LPCWSTR> (&SK_FAR_Movies_Shutdown), &self );

      SK_LOGi0 (L"MPEG-1 movies: MPV's decode slot could not be put back; FAR's code stays loaded");
    }

    for (int quiet = 0; quiet < 3; )
    {
      Sleep (1);
      quiet = slots_running.load () == 0 ? quiet + 1 : 0;
    }
  }

  if (! codec_attached || cri_codec_count == nullptr)
    return;

  for (uint16_t i = 0; i < *cri_codec_count; )
  {
    const uint16_t n = *cri_codec_count;

    if (cri_codec_table [i].video == h264_slots || cri_codec_table [i].video == vp9_slots)
    {
      memmove (&cri_codec_table [i], &cri_codec_table [i + 1], sizeof (cri_codec_entry_s) * (n - i - 1));
      *cri_codec_count = n - 1;
    }

    else
      ++i;
  }

  codec_attached = h264_attached = vp9_attached = false;

  // Special K leaves the old copy's code in memory after a reload; this makes sure of it
  HMODULE self = nullptr;
  GetModuleHandleExW ( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast <LPCWSTR> (&SK_FAR_Movies_Shutdown), &self );

  // This copy draws no more: no frames processed for it (the decoders let go of theirs at the
  //   next frame, as at a change of the settings)
  movies_old_copy.store (true);
  __FAR_RTXVideoSR  = false;
  __FAR_RTXVideoHDR = false;
  rtx_target_gen.fetch_add (1);

  size_t open = 0;

  {
    std::scoped_lock lock (handles_lock);

    for (auto& [h, s] : handles)
    {
      if (s.decoder == nullptr || s.failed)
        continue;

      ++open;

      // The size of the frames already waiting to be shown, for the new copy's draws
      if (const uint32_t w = HandleU32 (h, 0xF8), hgt = HandleU32 (h, 0xFC); w != 0 && hgt != 0)
        game_picture.store (w | (hgt << 16));
    }
  }

  if (open != 0)
    SK_LOGi0 (L"Movies: %zu open movie(s) play on in this copy of FAR", open);
}

int
SK_FAR_Movies_MemoryScale (void)
{
  return movie_memory_auto;
}

//////////////////////////////////////////////////////////////////////////////
// RTX Video, the game's side: its movie quad, drawn with FAR's pixel shader
//////////////////////////////////////////////////////////////////////////////
namespace
{

// The game's shaders for HDR output and for SDR output, which are the same but for the HDR
//   image (o1) that the SDR ones don't write
constexpr uint32_t FAR_MOVIE_PS_CRC       [2] = { 0x0b106445, 0x3c6944d2 }; // a frame (Y, U, V in t0-t2)
constexpr uint32_t FAR_MOVIE_BLEND_PS_CRC [2] = { 0x180ac381, 0xb01f8642 }; // its blend of two, at a new one (and t3-t5)

// The game's conversion (BT.601, studio range, then its gamma) for frames without a
//   processed copy; with one, the copy: as SDR (super resolution) into both images, or
//     as HDR10 into the linear HDR image (1.0 = the game's 200 nits white), the SDR
//       image keeping the game's conversion.  With FAR_BLEND, as the game's blend: the
//         first draw of each new frame shows it halfway between the one before (t3-t5)
//           and it (t0-t2).  With FAR_HOLD, the compute shader of the SDR to HDR (Hold)
const char far_movie_hlsl [] = R"(
cbuffer HwShaderBuffer : register (b1)  { float4x4 g_WorldMatrix; float4 g_MatrialColor; float4 g_Gamma; }
cbuffer FARMovie       : register (b13)
{
  uint4  far_ring; // x: id (own copies: their slices, t0's | t3's << 8), y: HDR10, z: own copies,
                   //   w: the picture's size in the game's textures (0: not known)
  float4 far_hdr;  // SDR to HDR, x: the brightest white (1.0 = the game's: off), y: a number for the noise,
                   //   z: Reduce Banding, w: its steps for o0 + 4 x o1's (Dither)
}

Texture2D      g_Texture0 : register (t0);  SamplerState g_Texture0Sampler : register (s0);
Texture2D      g_Texture1 : register (t1);  SamplerState g_Texture1Sampler : register (s1);
Texture2D      g_Texture2 : register (t2);  SamplerState g_Texture2Sampler : register (s2);
#if defined (FAR_BLEND) || defined (FAR_HOLD)
Texture2D      g_Texture3 : register (t3);  SamplerState g_Texture3Sampler : register (s3);
Texture2D      g_Texture4 : register (t4);  SamplerState g_Texture4Sampler : register (s4);
Texture2D      g_Texture5 : register (t5);  SamplerState g_Texture5Sampler : register (s5);
#endif
Texture2DArray g_Frames   : register (t13);

StructuredBuffer <float> g_Hold : register (t14); // SDR to HDR: how much of it this frame gets

uint TagByte (Texture2D y, uint x) { return (uint) round (y.Load (int3 (x, 0, 0)).a * 255.0); }

float3 SRGBToLinear (float3 c)
{
  return c <= 0.03928 ? c * 0.077399 : pow ((c + 0.055) * 0.947867, 2.4);
}

float3 PQToNits (float3 e)
{
  const float3 p = pow (saturate (e), 1.0 / 78.84375);
  return 10000.0 * pow (max (p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), 1.0 / 0.1593017578);
}

// Even noise from 0 to 1 (interleaved gradient noise), in another pattern each frame and for each n
float Noise (float2 pos, float n)
{
  return frac (52.9829189 * frac (dot (pos + 5.588238 * far_hdr.y + float2 (47.0, 17.0) * n, float2 (0.06711056, 0.00583715))));
}

// Reduce Banding, the movie's own steps: pairs of points on both sides of a pixel, up to REACH (of the
//   picture's height) away in all directions.  Where both differ from it by hardly more than one of the
//     movie's 255 steps, it is a smooth area, and they count for the pixel's colour; by 3 they are past
//       an edge or in a detail.  A pair's middle keeps the slope of a gradient as it is.
static const uint  PAIRS = 8;
static const float REACH = 0.027;

void Pair (uint i, float2 pos, float2 size, out float2 d)
{
  float s, c;
  sincos (6.2831853 * Noise (pos, 0.0) + 2.3999632 * i, s, c);

  d = float2 (c, s) * REACH * size.y * ((i + Noise (pos, 1.0)) / PAIRS) / size;
}

float Near (float most) { return saturate (2.0 - most * (255.0 / 1.6)); }

float3 SmoothPlanes ( Texture2D ty, Texture2D tu, Texture2D tv, SamplerState sy, SamplerState su, SamplerState sv,
                      float2 uv, float2 pos, float3 c )
{
  float2 size;
  ty.GetDimensions (size.x, size.y);

  float3 sum = c, weight = 1.0;

  [unroll]
  for (uint i = 0; i < PAIRS; ++i)
  {
    float2 d;
    Pair (i, pos, size, d);

    const float2 y = float2 (ty.SampleLevel (sy, uv + d, 0).a, ty.SampleLevel (sy, uv - d, 0).a);
    const float  n = Near (max (abs (y.x - c.x), abs (y.y - c.x)));

    sum.x    += n * 0.5 * (y.x + y.y);
    weight.x += n;

    // The colour, at half the picture's size: every other pair
    if ((i & 1) == 0)
    {
      const float2 u = float2 (tu.SampleLevel (su, uv + d, 0).a, tu.SampleLevel (su, uv - d, 0).a),
                   v = float2 (tv.SampleLevel (sv, uv + d, 0).a, tv.SampleLevel (sv, uv - d, 0).a);
      const float2 m = max (abs (float2 (u.x, v.x) - c.yz), abs (float2 (u.y, v.y) - c.yz));
      const float  k = min (n, Near (max (m.x, m.y)));

      sum.yz    += k * 0.5 * float2 (u.x + u.y, v.x + v.y);
      weight.yz += k;
    }
  }

  return sum / weight;
}

// The same for RTX Video's copy of it
float3 SmoothCopy (float3 at, float2 pos, float3 c)
{
  float3 size;
  g_Frames.GetDimensions (size.x, size.y, size.z);

  float4 sum = float4 (c, 1.0);

  [unroll]
  for (uint i = 0; i < PAIRS; ++i)
  {
    float2 d;
    Pair (i, pos, size.xy, d);

    const float3 a = g_Frames.SampleLevel (g_Texture0Sampler, float3 (at.xy + d, at.z), 0).rgb,
                 b = g_Frames.SampleLevel (g_Texture0Sampler, float3 (at.xy - d, at.z), 0).rgb;
    const float3 m = max (abs (a - c), abs (b - c));

    sum += Near (max (m.r, max (m.g, m.b))) * float4 (0.5 * (a + b), 1.0);
  }

  return sum.rgb / sum.a;
}

// Reduce Banding, the steps of the image written to (steps): 1 R11G11B10_FLOAT, the game's, which keeps
//   6 bits after a colour's first one (5 of the blue), 0.8 to 1.6 % of it (1.6 to 3.1 %); 2 and 3 8 and
//     10 bits; 0 fine enough as it is.  Between two steps, the nearer one more often.  The exact step, so
//       the GPU has nothing left to round
float3 Dither (float3 c, float2 pos, uint steps)
{
  if (steps == 0 || steps > 3)
    return c;

  const float3 grid  = (steps == 1) ? asfloat (max (asuint (max (c, 0.0)) & 0x7F800000, 0x38800000)) / float3 (64.0, 64.0, 32.0)
                                    : 1.0 / ((steps == 2) ? 255.0 : 1023.0);
  const float3 noise = float3 (Noise (pos, 2.0), Noise (pos, 3.0), Noise (pos, 4.0)) +
                       float3 (Noise (pos, 5.0), Noise (pos, 6.0), Noise (pos, 7.0)) - 0.5;

  return max (floor (c / grid + noise), 0.0) * grid;
}

// SDR to HDR: where it starts (linear, 1.0 = white), and how far up from there a colour is, 0 to 1
static const float HDR_KNEE = 0.5;

float HDRPart (float n)
{
  const float t = saturate ((n - HDR_KNEE) / (1.0 - HDR_KNEE));
  return t * t * t;
}

// How bright a colour counts for it
float HDRNorm (float3 c)
{
  return 0.5 * (dot (c, float3 (0.2126, 0.7152, 0.0722)) + max (c.r, max (c.g, c.b)));
}

// How much brighter the movie's colour rgb gets (1.0 up to the knee)
float Brighten (float3 rgb, float2 pos)
{
  if (far_hdr.x <= 1.0)
    return 1.0;

  // One step of the movie's 219; half with Reduce Banding, which leaves little of them
  const float noise = (Noise (pos, 0.0) - 0.5) / (far_hdr.z > 0.0 ? 438.0 : 219.0);

  const float n = HDRNorm (SRGBToLinear (pow (abs (rgb),         g_Gamma.x)));
  const float d = HDRNorm (SRGBToLinear (pow (abs (rgb + noise), g_Gamma.x)));

  return 1.0 + (far_hdr.x - 1.0) * g_Hold [0] * HDRPart (d) / max (n, HDR_KNEE);
}

#ifdef FAR_HOLD
RWStructuredBuffer <float> o_Hold : register (u0);

groupshared float g_Parts [32 * 18];

// 128x72 points of the frame's Y (t0; of a blend, both frames', else t3 is t0 too)
[numthreads (32, 18, 1)]
void Hold (uint3 id : SV_GroupThreadID, uint index : SV_GroupIndex)
{
  uint2 size;
  g_Texture0.GetDimensions (size.x, size.y);

  if (far_ring.w != 0)
    size = min (size, uint2 (far_ring.w & 0xFFFF, far_ring.w >> 16));

  float part = 0.0;

  for (uint i = 0; i < 16; ++i)
  {
    const uint2 cell = id.xy * 4 + uint2 (i % 4, i / 4);
    const int3  p    = int3 ((cell * 2 + 1) * size / uint2 (256, 144), 0);
    const float y    = 0.5 * (g_Texture0.Load (p).a + g_Texture3.Load (p).a);

    part += HDRPart (SRGBToLinear (saturate (1.164 * (y - 0.0625))).x);
  }

  g_Parts [index] = part;

  GroupMemoryBarrierWithGroupSync ();

  if (index == 0)
  {
    float sum = 0.0;

    for (uint n = 0; n < 32 * 18; ++n)
      sum += g_Parts [n];

    // What the frame would gain on average (1.0 = 200 nits), and what it gets: at most 0.25
    const float gain = (far_hdr.x - 1.0) * sum / (128.0 * 72.0);

    o_Hold [0] = 1.0 / sqrt (1.0 + (gain * gain) / (0.25 * 0.25));
  }
}
#endif

// One frame: the game's conversion (rgb) and, if it has one, FAR's processed copy (copy)
bool Frame ( Texture2D ty, Texture2D tu, Texture2D tv, SamplerState sy, SamplerState su, SamplerState sv,
             float2 uv, float2 pos, uint own_slice, out float3 rgb, out float3 copy )
{
  float3 planes = float3 (ty.Sample (sy, uv).a, tu.Sample (su, uv).a, tv.Sample (sv, uv).a);

  copy = 0.0;

  // The tag: FA C7 id slot ~id ~slot w(16) h(16) 5A A5
  const uint id = TagByte (ty, 2), slot = TagByte (ty, 3);

  //   or the copy made at the draws (slice own_slice, size w | h << 16)
  const bool own = far_ring.z != 0;

  const bool tagged = own ||
   (TagByte (ty, 0) == 0xFA && TagByte (ty, 1) == 0xC7 && TagByte (ty, 10) == 0x5A && TagByte (ty, 11) == 0xA5 &&
    id == far_ring.x && (id ^ TagByte (ty, 4)) == 0xFF && (slot ^ TagByte (ty, 5)) == 0xFF && slot < 12);

  if (tagged)
  {
    // The game's uv covers its Y texture; the copy is the picture alone
    float yw, yh;
    ty.GetDimensions (yw, yh);

    const float2 size = own ? float2 (far_ring.w & 0xFFFF, far_ring.w >> 16)
                            : float2 (TagByte (ty, 6) + TagByte (ty, 7) * 256, TagByte (ty, 8) + TagByte (ty, 9) * 256);

    const float3 at = float3 (uv * float2 (yw, yh) / max (size, 1.0), own ? own_slice : slot);

    copy = g_Frames.Sample (sy, at).rgb;

    [branch]
    if (far_hdr.z > 0.0)
      copy = SmoothCopy (at, pos, copy);
  }

  else [branch] if (far_hdr.z > 0.0)
    planes = SmoothPlanes (ty, tu, tv, sy, su, sv, uv, pos, planes);

  const float y = planes.x - 0.0625;
  const float u = planes.y - 0.5;
  const float v = planes.z - 0.5;

  rgb = float3 (1.164 * y + 1.596 * v,
                1.164 * y - 0.813 * v - 0.392 * u,
                1.164 * y + 2.017 * u);

  return tagged;
}

void main ( float4 pos : SV_POSITION, float2 uv : TEXCOORD0, float4 col : COLOR0,
            out float4 o0 : SV_Target0, out float4 o1 : SV_Target1 )
{
#ifndef FAR_BLEND
  if (col.w - 0.003922 < 0.0)
    discard;
#endif

  float3 rgb, copy;
  bool   tagged = Frame ( g_Texture0, g_Texture1, g_Texture2, g_Texture0Sampler, g_Texture1Sampler, g_Texture2Sampler,
                            uv, pos.xy, far_ring.x & 0xFF, rgb, copy );
#ifdef FAR_BLEND
  float3 rgb2, copy2;
  const bool tagged2 = Frame ( g_Texture3, g_Texture4, g_Texture5, g_Texture3Sampler, g_Texture4Sampler, g_Texture5Sampler,
                                 uv, pos.xy, (far_ring.x >> 8) & 0xFF, rgb2, copy2 );

  tagged = tagged && tagged2;
  rgb    = lerp (rgb,  rgb2,  0.5);
  copy   = lerp (copy, copy2, 0.5);
#endif

  float3 hdr = 0.0;

  if (tagged)
  {
    if (far_ring.y != 0)
    {
      const float3 nits = PQToNits (copy);
      const float3 lin  = float3 ( dot (float3 ( 1.660491, -0.587641, -0.072850), nits),
                                   dot (float3 (-0.124550,  1.132900, -0.008349), nits),
                                   dot (float3 (-0.018151, -0.100579,  1.118730), nits) ) / 200.0;

      hdr = max (lin, 0.0) * SRGBToLinear (pow (abs (col.rgb), g_Gamma.x));
    }

    else
      rgb = copy;
  }

  const float3 g = pow (abs (rgb * col.rgb), g_Gamma.x);

  o0 = float4 (g, col.w);
  o1 = float4 ((tagged && far_ring.y != 0) ? hdr : SRGBToLinear (g) * Brighten (rgb, pos.xy), col.w);

  if (far_hdr.z > 0.0)
  {
    const uint steps = (uint) far_hdr.w;

    o0.rgb = Dither (o0.rgb, pos.xy, steps & 3);
    o1.rgb = Dither (o1.rgb, pos.xy, steps >> 2);
  }
}
)";

// RTX Video for frames the game converts itself (its MPEG-1 movies, FAR's H.264 frames without
//   a processed copy): its Y, U and V textures into NV12, through a video processor on the
//     game's device.  Once per frame: the game binds a new Y texture for each and draws it
//       several times at high frame rates, the first time blended with the frame before.  Each
//         goes into the next of a few copies, found again by its Y texture
const char far_nv12_hlsl [] = R"(
Texture2D <float4>          g_Y  : register (t0);
Texture2D <float4>          g_U  : register (t1);
Texture2D <float4>          g_V  : register (t2);
RWTexture2D <unorm float>   o_Y  : register (u0);
RWTexture2D <unorm float2>  o_UV : register (u1);

[numthreads (8, 8, 1)]
void main (uint3 id : SV_DispatchThreadID)
{
  uint w, h;
  o_UV.GetDimensions (w, h);

  if (id.x >= w || id.y >= h)
    return;

  const uint2 p = id.xy * 2;

  o_Y [p]                = g_Y.Load (int3 (p,                0)).a;
  o_Y [p + uint2 (1, 0)] = g_Y.Load (int3 (p + uint2 (1, 0), 0)).a;
  o_Y [p + uint2 (0, 1)] = g_Y.Load (int3 (p + uint2 (0, 1), 0)).a;
  o_Y [p + uint2 (1, 1)] = g_Y.Load (int3 (p + uint2 (1, 1), 0)).a;

  o_UV [id.xy] = float2 (g_U.Load (int3 (id.xy, 0)).a, g_V.Load (int3 (id.xy, 0)).a);
}
)";

// The vendor of the GPU a device is on (cached: the game keeps one device)
UINT
GameGpuVendorId (ID3D11Device* pDev)
{
  static UINT vendor = 0;

  if (vendor == 0 && pDev != nullptr)
  {
    SK_ComPtr <IDXGIDevice>  dxgi;
    SK_ComPtr <IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC        desc = { };

    if ( SUCCEEDED (pDev->QueryInterface (IID_PPV_ARGS (&dxgi.p))) &&
         SUCCEEDED (dxgi->GetAdapter (&adapter.p)) && SUCCEEDED (adapter->GetDesc (&desc)) )
      vendor = desc.VendorId;
  }

  return vendor;
}

struct rtx_own_s
{
  SK_ComPtr <ID3D11ComputeShader>             cs;
  bool                                        cs_failed = false;

  SK_ComPtr <ID3D11VideoDevice>               vdev;
  SK_ComPtr <ID3D11VideoContext>              vctx;
  SK_ComPtr <ID3D11VideoProcessorEnumerator>  venum;
  SK_ComPtr <ID3D11VideoProcessor>            vproc;
  static constexpr UINT                       slices = 3;

  SK_ComPtr <ID3D11Texture2D>                 nv12     [slices], out;
  SK_ComPtr <ID3D11UnorderedAccessView>       uav_y    [slices], uav_uv [slices];
  SK_ComPtr <ID3D11VideoProcessorInputView>   in_view  [slices];
  SK_ComPtr <ID3D11VideoProcessorOutputView>  out_view [slices];
  SK_ComPtr <ID3D11ShaderResourceView>        srv;
  ID3D11Resource*                             slice_y [slices] = { }; // each copy's Y texture (compared only)
  ID3D11Resource*                             current_y        = nullptr; // t0's at the draw before
  UINT                                        next             = 0;

  // What the processor was made for; usable: made and offered by the driver
  uint32_t picture = 0;
  UINT     out_w   = 0, out_h = 0, gen = ~0u;
  bool     usable  = false, hdr = false;
  bool     hdr_out = false;   // the game's output was HDR10
  int      logged  = -1;

  void release (void)
  {
    for (UINT i = 0; i < slices; ++i)
    {
      out_view [i].Release (); in_view [i].Release ();
      uav_uv   [i].Release (); uav_y   [i].Release ();
      nv12     [i].Release ();
    }

    srv.Release      (); out.Release      ();

    for (auto& y : slice_y)
      y = nullptr;

    current_y = nullptr;
    next      = 0;
    vproc.Release    (); venum.Release    ();
    vctx.Release     (); vdev.Release     ();

    usable = false;
  }
} rtx_own;

// FAR's own SDR to HDR: the movies' brightest white over the game's, or 1 (off).  Only with FAR's
//   HDR output (a peak brightness set): the game's own hardly shows more than its white.
float
MovieHDRWhite (void)
{
  const int   peak  = SK_FAR_GetHDRPeak       ();
  const float white = SK_FAR_HDRGameWhiteNits ();

  if (! (__FAR_MovieHDR && MovieOutputIsHDR ()) || peak <= FAR_HDR_GAME_PEAK || white <= 0.0f)
    return 1.0f;

  return std::max (1.0f, static_cast <float> (std::min (__FAR_MovieHDRNits, peak)) / white);
}

// What the last movie draw used, for the control panel
enum class movie_hdr_e { none, far_own, rtx };
std::atomic <movie_hdr_e> movie_hdr_used { movie_hdr_e::none };

// FARMovie, as FAR's shaders have it
struct movie_cb_s
{
  UINT  ring [4] = { ~0u, 0, 0, 0 };
  float hdr  [4] = { 1.0f, 0.0f, 0.0f, 0.0f };
};

struct rtx_game_s
{
  SK_ComPtr <ID3D11PixelShader>        game_ps [2], game_blend_ps [2], ps, blend_ps; // the game's: HDR, SDR
  bool                                 failed = false;
  bool                                 hdr    = false;  // the game's output was HDR10 at the last draw
  SK_ComPtr <ID3D11Buffer>             cb;
  movie_cb_s                           cb_now;          // what it holds
  bool                                 cb_set = false;

  // SDR to HDR: how much of it a frame gets (Hold)
  SK_ComPtr <ID3D11ComputeShader>       hold_cs;
  SK_ComPtr <ID3D11UnorderedAccessView> hold_uav;
  SK_ComPtr <ID3D11ShaderResourceView>  hold_srv;
  bool                                  hold_failed = false;

  std::shared_ptr <rtx_ring_s>         ring;     // opened on the game's device
  SK_ComPtr <ID3D11Device>             device;
  SK_ComPtr <ID3D11ShaderResourceView> srv;
  SK_ComPtr <ID3D11Fence>              fence;
  bool                                 logged_targets = false;

  void close_ring (void)
  {
    srv.Release   ();
    fence.Release ();
    ring.reset    ();
  }
} rtx_game;

// The game's own frames through RTX Video into slices of rtx_own.srv, each once: its current
//   one (t0-t2) and, for its blend (blend), the one before (t3-t5).  shown: their slices,
//     t0's | t3's << 8.  False if not used
bool
ProcessGameFrame (ID3D11Device* pDev, ID3D11DeviceContext* pDevCtx, bool blend, UINT& shown)
{
  auto& o = rtx_own;

  const uint32_t picture = game_picture.load ();
  const UINT     pic_w   = (picture & 0xFFFF) & ~1u,
                 pic_h   = (picture >> 16)    & ~1u;

  // Why a frame is not processed, once per reason
  static uint32_t skipped = 0;

  auto skip = [&](uint32_t why, const wchar_t* text, UINT a = 0, UINT b = 0)
  {
    if ((std::exchange (skipped, skipped | why) & why) == 0)
      SK_LOGi0 (L"RTX Video (game's frames): not processed, %ws (%u, %u)", text, a, b);

    return false;
  };

  if (pic_w < 16 || pic_h < 16)
    return skip (1, L"no picture size from the decoder", pic_w, pic_h);

  if (pDevCtx->GetType () != D3D11_DEVICE_CONTEXT_IMMEDIATE)
    return skip (2, L"a deferred context");

  // The game's planes, from t0 (and t3): Y, then U and V at half its size
  SK_ComPtr <ID3D11ShaderResourceView> planes [2][3];
  ID3D11Resource*                      y_tex  [2] = { };

  for (UINT set = 0; set < (blend ? 2u : 1u); ++set)
  {
    pDevCtx->PSGetShaderResources (set * 3, 3, &planes [set][0].p);

    for (UINT i = 0; i < 3; ++i)
    {
      if (planes [set][i].p == nullptr)
        return skip (4, L"a plane is not bound", set * 3 + i);

      SK_ComPtr <ID3D11Resource> res;
      planes [set][i]->GetResource (&res.p);

      SK_ComPtr <ID3D11Texture2D> tex;

      if (FAILED (res->QueryInterface (IID_PPV_ARGS (&tex.p))))
        return false;

      D3D11_TEXTURE2D_DESC td = { };
      tex->GetDesc (&td);

      const UINT div = (i == 0) ? 1 : 2;

      if (td.Width < pic_w / div || td.Height < pic_h / div)
        return skip (8, L"a plane is smaller than the picture", td.Width, td.Height);

      if (i == 0)
        y_tex [set] = res.p;
    }
  }

  const UINT out_w = rtx_target_w.load (),
             out_h = rtx_target_h.load ();

  if (out_w == 0 || out_h == 0)
    return false;

  // A new picture size, size drawn at, or settings, or the game's output turned HDR10 (FAR sees
  //   that at the frame's end: after a reload, a movie's first draw comes before it)
  const bool hdr_out = MovieOutputIsHDR ();

  if (o.picture != picture || o.out_w != out_w || o.out_h != out_h || o.gen != rtx_target_gen.load () ||
      (hdr_out && ! o.hdr_out))
  {
    o.release ();

    o.hdr_out = hdr_out;
    o.picture = picture;
    o.out_w   = out_w;
    o.out_h   = out_h;
    o.gen     = rtx_target_gen.load ();

    const bool hdr = __FAR_RTXVideoHDR && hdr_out;
    const bool sr  = __FAR_RTXVideoSR  && (out_w > pic_w || out_h > pic_h);

    auto status = [&](int what, std::wstring text)
    {
      if (std::exchange (o.logged, what) != what)
        SK_LOGi0 (L"RTX Video (game's frames): %ws", text.c_str ());

      SetStatus (rtx_status, std::move (text));
      return false;
    };

    if (GameGpuVendorId (pDev) != 0x10DE)
      return status (1, L"Not used: not an NVIDIA GPU");

    if (! (sr || hdr))
      return status ( 2, std::format ( L"Not used for {}x{} drawn at {}x{}: {}", pic_w, pic_h, out_w, out_h,
                                         __FAR_RTXVideoSR ? (__FAR_RTXVideoHDR ? L"no larger size to scale to, and SDR output"
                                                                               : L"no larger size to scale to")
                                                          : L"SDR output" ) );

    auto fail = [&](const wchar_t* what_failed, HRESULT hr)
    {
      o.release ();
      return status (3, std::format (L"Not used: {} failed ({:x})", what_failed, static_cast <uint32_t> (hr)));
    };

    HRESULT hr = S_OK;

    if (o.cs.p == nullptr && ! o.cs_failed)
    {
      SK_ComPtr <ID3DBlob> code, errors;

      if ( FAILED (hr = SK_D3D_Compile (far_nv12_hlsl, sizeof (far_nv12_hlsl) - 1, "FAR_MovieNV12", nullptr, nullptr,
                                          "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p)) ||
           FAILED (hr = pDev->CreateComputeShader (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &o.cs.p)) )
      {
        o.cs_failed = true;

        SK_LOGi0 ( L"RTX Video: could not compile FAR's NV12 shader: %hs",
                     errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ()) : "no compiler" );
      }
    }

    if (o.cs.p == nullptr)
      return fail (L"FAR's NV12 shader", hr);

    if ( FAILED (hr = pDev->QueryInterface    (IID_PPV_ARGS (&o.vdev.p))) ||
         FAILED (hr = pDevCtx->QueryInterface (IID_PPV_ARGS (&o.vctx.p))) )
      return fail (L"the game's video device", hr);

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = { };
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate   = { 30, 1 };
    cd.OutputFrameRate  = { 30, 1 };
    cd.InputWidth       = pic_w;  cd.InputHeight  = pic_h;
    cd.OutputWidth      = out_w;  cd.OutputHeight = out_h;
    cd.Usage            = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    if ( FAILED (hr = o.vdev->CreateVideoProcessorEnumerator (&cd, &o.venum.p)) ||
         FAILED (hr = o.vdev->CreateVideoProcessor           (o.venum.p, 0, &o.vproc.p)) )
      return fail (L"the video processor", hr);

    bool has_sr = false, has_hdr = false;

    if (! RtxConfigure (o.vctx.p, o.vproc.p, sr, hdr, pic_w, pic_h, out_w, out_h, has_sr, has_hdr))
    {
      o.release ();
      return status (4, L"Not used: the driver offers neither (off in the NVIDIA App, or too old)");
    }

    o.hdr = has_hdr;

    // NV12, written by FAR's shader (R8 for its Y plane, R8G8 for its UV plane)
    D3D11_TEXTURE2D_DESC nd = { };
    nd.Width      = pic_w;
    nd.Height     = pic_h;
    nd.MipLevels  = 1;
    nd.ArraySize  = 1;
    nd.Format     = DXGI_FORMAT_NV12;
    nd.SampleDesc = { 1, 0 };
    nd.Usage      = D3D11_USAGE_DEFAULT;
    nd.BindFlags  = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;

    D3D11_UNORDERED_ACCESS_VIEW_DESC uy = { DXGI_FORMAT_R8_UNORM,   D3D11_UAV_DIMENSION_TEXTURE2D },
                                     uv = { DXGI_FORMAT_R8G8_UNORM, D3D11_UAV_DIMENSION_TEXTURE2D };

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd = { 0, D3D11_VPIV_DIMENSION_TEXTURE2D };

    for (UINT i = 0; i < o.slices; ++i)
    {
      if ( FAILED (hr = pDev->CreateTexture2D           (&nd, nullptr, &o.nv12 [i].p))          ||
           FAILED (hr = pDev->CreateUnorderedAccessView (o.nv12 [i].p, &uy, &o.uav_y  [i].p))   ||
           FAILED (hr = pDev->CreateUnorderedAccessView (o.nv12 [i].p, &uv, &o.uav_uv [i].p))   ||
           FAILED (hr = o.vdev->CreateVideoProcessorInputView (o.nv12 [i].p, o.venum.p, &ivd, &o.in_view [i].p)) )
        return fail (L"the NV12 copy", hr);
    }

    // As FAR's ring: 10-bit only for HDR10
    D3D11_TEXTURE2D_DESC od = { };
    od.Width      = out_w;
    od.Height     = out_h;
    od.MipLevels  = 1;
    od.ArraySize  = o.slices;
    od.Format     = has_hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    od.SampleDesc = { 1, 0 };
    od.Usage      = D3D11_USAGE_DEFAULT;
    od.BindFlags  = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    D3D11_SHADER_RESOURCE_VIEW_DESC sd = { od.Format, D3D11_SRV_DIMENSION_TEXTURE2DARRAY };
    sd.Texture2DArray.MipLevels = 1;
    sd.Texture2DArray.ArraySize = o.slices;

    if ( FAILED (hr = pDev->CreateTexture2D          (&od, nullptr, &o.out.p)) ||
         FAILED (hr = pDev->CreateShaderResourceView (o.out.p, &sd, &o.srv.p)) )
      return fail (L"the processed copy", hr);

    for (UINT i = 0; i < o.slices; ++i)
    {
      D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd = { D3D11_VPOV_DIMENSION_TEXTURE2DARRAY };
      ovd.Texture2DArray.FirstArraySlice = i;
      ovd.Texture2DArray.ArraySize       = 1;

      if (FAILED (hr = o.vdev->CreateVideoProcessorOutputView (o.out.p, o.venum.p, &ovd, &o.out_view [i].p)))
        return fail (L"the processed copy", hr);
    }

    o.usable = true;

    std::wstring text =
      std::format ( L"{}x{} to {}x{}: super resolution {}, HDR {}", pic_w, pic_h, out_w, out_h,
                      RtxSrText (has_sr, sr), RtxHdrText (has_hdr, hdr) );

    status (5 + ((has_sr ? 1 : 0) | (has_hdr ? 2 : 0)), text);
  }

  if (! o.usable)
    return false;

  // A frame's copy, found by its Y texture.  The game reuses its textures for later frames: t0
  //   changing is a new frame, even in a texture that has a copy.  avoid: a slice this draw uses
  auto copy_of = [&](SK_ComPtr <ID3D11ShaderResourceView> (&set) [3], ID3D11Resource* y, bool current, int avoid) -> int
  {
    int found = -1;

    for (UINT i = 0; i < o.slices; ++i)
      if (o.slice_y [i] == y)
        found = static_cast <int> (i);

    const bool fresh = current && y != o.current_y;

    if (current)
      o.current_y = y;

    if (found >= 0 && ! fresh)
      return found;

    UINT slice = o.next;

    if (static_cast <int> (slice) == avoid)
      slice = (slice + 1) % o.slices;

    o.next = (slice + 1) % o.slices;

    // The game's planes into NV12 (the compute stage's state kept)
    SK_ComPtr <ID3D11ComputeShader>       old_cs;
    SK_ComPtr <ID3D11ShaderResourceView>  old_srv [3];
    SK_ComPtr <ID3D11UnorderedAccessView> old_uav [2];

    pDevCtx->CSGetShader               (&old_cs.p, nullptr, nullptr);
    pDevCtx->CSGetShaderResources      (0, 3, &old_srv [0].p);
    pDevCtx->CSGetUnorderedAccessViews (0, 2, &old_uav [0].p);

    ID3D11ShaderResourceView*  srvs [3] = { set [0].p, set [1].p, set [2].p };
    ID3D11UnorderedAccessView* uavs [2] = { o.uav_y [slice].p, o.uav_uv [slice].p };

    pDevCtx->CSSetShader               (o.cs.p, nullptr, 0);
    pDevCtx->CSSetShaderResources      (0, 3, srvs);
    pDevCtx->CSSetUnorderedAccessViews (0, 2, uavs, nullptr);
    pDevCtx->Dispatch                  ((pic_w / 2 + 7) / 8, (pic_h / 2 + 7) / 8, 1);

    ID3D11ShaderResourceView*  keep_srv [3] = { old_srv [0].p, old_srv [1].p, old_srv [2].p };
    ID3D11UnorderedAccessView* keep_uav [2] = { old_uav [0].p, old_uav [1].p };

    pDevCtx->CSSetShader               (old_cs.p, nullptr, 0);
    pDevCtx->CSSetShaderResources      (0, 3, keep_srv);
    pDevCtx->CSSetUnorderedAccessViews (0, 2, keep_uav, nullptr);

    D3D11_VIDEO_PROCESSOR_STREAM stream = { TRUE };
    stream.pInputSurface = o.in_view [slice].p;

    if (FAILED (o.vctx->VideoProcessorBlt (o.vproc.p, o.out_view [slice].p, 0, 1, &stream)))
    {
      SK_LOGi0 (L"RTX Video (game's frames): the video processor failed; frames are shown as the game converts them");
      SetStatus (rtx_status, L"Not used: the video processor failed");
      o.release ();
      return -1;
    }

    if (found >= 0)
      o.slice_y [found] = nullptr;

    o.slice_y [slice] = y;

    return static_cast <int> (slice);
  };

  const int first = copy_of (planes [0], y_tex [0], true, -1);

  if (first < 0)
    return false;

  int second = first;

  if (blend && (second = copy_of (planes [1], y_tex [1], false, first)) < 0)
    return false;

  shown = static_cast <UINT> (first) | (static_cast <UINT> (second) << 8);

  return true;
}

// SDR to HDR: the compute shader that tells how much of it a frame gets, made at its first use
bool
MakeHold (ID3D11Device* pDev)
{
  auto& st = rtx_game;

  if (st.hold_failed || st.hold_cs.p != nullptr)
    return ! st.hold_failed;

  const D3D_SHADER_MACRO    macros [] = { { "FAR_HOLD", "1" }, { nullptr, nullptr } };
  SK_ComPtr <ID3DBlob>      code, errors;
  SK_ComPtr <ID3D11Buffer>  buf;

  const D3D11_BUFFER_DESC bd = { sizeof (float), D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0,
                                     D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof (float) };

  HRESULT hr = S_OK;

  if ( FAILED (hr = SK_D3D_Compile (far_movie_hlsl, sizeof (far_movie_hlsl) - 1, "FAR_MovieHold", macros, nullptr,
                                      "Hold", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p))             ||
       FAILED (hr = pDev->CreateBuffer              (&bd, nullptr, &buf.p))                                                 ||
       FAILED (hr = pDev->CreateUnorderedAccessView (buf.p, nullptr, &st.hold_uav.p))                                       ||
       FAILED (hr = pDev->CreateShaderResourceView  (buf.p, nullptr, &st.hold_srv.p))                                       ||
       FAILED (hr = pDev->CreateComputeShader       (code->GetBufferPointer (), code->GetBufferSize (), nullptr, &st.hold_cs.p)) )
  {
    SK_LOGi0 ( L"Movies: no SDR to HDR, its compute shader failed (%x): %hs", hr,
                 errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ()) : "" );

    st.hold_failed = true;
  }

  return ! st.hold_failed;
}

// ... and it run for the frame about to be drawn (the compute stage's state kept), with FARMovie set
void
RunHold (ID3D11DeviceContext* pDevCtx, bool blend)
{
  auto& st = rtx_game;

  SK_ComPtr <ID3D11ShaderResourceView>  y [2], old_srv [2];
  SK_ComPtr <ID3D11ComputeShader>       old_cs;
  SK_ComPtr <ID3D11Buffer>              old_cb;
  SK_ComPtr <ID3D11UnorderedAccessView> old_uav;

  pDevCtx->PSGetShaderResources (0, 1, &y [0].p);

  if (blend)
    pDevCtx->PSGetShaderResources (3, 1, &y [1].p);
  else
    y [1] = y [0];

  pDevCtx->CSGetShader               (&old_cs.p, nullptr, nullptr);
  pDevCtx->CSGetShaderResources      (0,  1, &old_srv [0].p);
  pDevCtx->CSGetShaderResources      (3,  1, &old_srv [1].p);
  pDevCtx->CSGetConstantBuffers      (13, 1, &old_cb.p);
  pDevCtx->CSGetUnorderedAccessViews (0,  1, &old_uav.p);

  pDevCtx->CSSetShader               (st.hold_cs.p, nullptr, 0);
  pDevCtx->CSSetShaderResources      (0,  1, &y [0].p);
  pDevCtx->CSSetShaderResources      (3,  1, &y [1].p);
  pDevCtx->CSSetConstantBuffers      (13, 1, &st.cb.p);
  pDevCtx->CSSetUnorderedAccessViews (0,  1, &st.hold_uav.p, nullptr);
  pDevCtx->Dispatch                  (1, 1, 1);

  pDevCtx->CSSetShader               (old_cs.p, nullptr, 0);
  pDevCtx->CSSetShaderResources      (0,  1, &old_srv [0].p);
  pDevCtx->CSSetShaderResources      (3,  1, &old_srv [1].p);
  pDevCtx->CSSetConstantBuffers      (13, 1, &old_cb.p);
  pDevCtx->CSSetUnorderedAccessViews (0,  1, &old_uav.p, nullptr);
}

} // namespace

// At each 4-index DrawIndexed: true if it was the game's movie quad, drawn here
bool
SK_FAR_Movies_DrawFrame ( ID3D11DeviceContext* pDevCtx, UINT IndexCount, UINT StartIndexLocation, INT BaseVertexLocation,
                          void (STDMETHODCALLTYPE *draw)(ID3D11DeviceContext*, UINT, UINT, INT) )
{
  auto& st = rtx_game;

  const bool rtx = __FAR_RTXVideoSR || __FAR_RTXVideoHDR;

  if (st.failed || ! (rtx || __FAR_MovieHDR || __FAR_MovieDeband))
    return false;

  SK_ComPtr <ID3D11PixelShader> pPS;
  pDevCtx->PSGetShader (&pPS.p, nullptr, nullptr);

  if (pPS.p == nullptr)
    return false;

  // The game's movie shader, or its blend of two frames; for HDR output, or for SDR
  bool blend = false,
       sdr   = false;

  if      (pPS.p == st.game_ps       [0].p) { }
  else if (pPS.p == st.game_ps       [1].p) sdr = true;
  else if (pPS.p == st.game_blend_ps [0].p) blend = true;
  else if (pPS.p == st.game_blend_ps [1].p) blend = sdr = true;

  else
  {
    const uint32_t crc = SK_FAR_ShaderCrc (pPS.p);

    blend = (crc == FAR_MOVIE_BLEND_PS_CRC [0] || crc == FAR_MOVIE_BLEND_PS_CRC [1]);
    sdr   = (crc == FAR_MOVIE_PS_CRC       [1] || crc == FAR_MOVIE_BLEND_PS_CRC [1]);

    if (! (blend || sdr || crc == FAR_MOVIE_PS_CRC [0]))
      return false;

    (blend ? st.game_blend_ps : st.game_ps) [sdr ? 1 : 0] = pPS;
  }

  // The output they are drawn for, when it changes: SDR by the shader, HDR10 once it is seen
  rtx_target_sdr.store (sdr);

  if (sdr ? st.hdr : ((! st.hdr) && MovieOutputIsHDR ()))
  {
    st.hdr = ! sdr;
    rtx_target_gen.fetch_add (1);
  }

  // The size movies are drawn at
  {
    UINT           num = 1;
    D3D11_VIEWPORT vp  = { };
    pDevCtx->RSGetViewports (&num, &vp);

    if (num != 0 && vp.Width >= 1.0f && vp.Height >= 1.0f)
    {
      const UINT w = static_cast <UINT> (vp.Width),
                 h = static_cast <UINT> (vp.Height);

      if (rtx_target_w.load () != w || rtx_target_h.load () != h)
      {
        rtx_target_w.store (w);
        rtx_target_h.store (h);
        rtx_target_gen.fetch_add (1);
      }
    }
  }

  // FAR's own SDR to HDR, for frames without RTX Video HDR
  float hdr_white = MovieHDRWhite ();

  if (! rtx && hdr_white <= 1.0f && ! __FAR_MovieDeband)
  {
    movie_hdr_used.store (movie_hdr_e::none);
    return false;
  }

  SK_ComPtr <ID3D11Device> pDev;
  pDevCtx->GetDevice (&pDev.p);

  if (st.ps.p == nullptr)
  {
    SK_ComPtr <ID3DBlob> code, blend_code, errors;

    D3D11_BUFFER_DESC      bd       = { sizeof (movie_cb_s), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER };
    const D3D_SHADER_MACRO blends [] = { { "FAR_BLEND", "1" }, { nullptr, nullptr } };

    if ( FAILED (SK_D3D_Compile (far_movie_hlsl, sizeof (far_movie_hlsl) - 1, "FAR_Movie", nullptr, nullptr,
                                   "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code.p, &errors.p))        ||
         FAILED (SK_D3D_Compile (far_movie_hlsl, sizeof (far_movie_hlsl) - 1, "FAR_MovieBlend", blends, nullptr,
                                   "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blend_code.p, &errors.p))  ||
         FAILED (pDev->CreatePixelShader (code->GetBufferPointer (),       code->GetBufferSize (),       nullptr, &st.ps.p))       ||
         FAILED (pDev->CreatePixelShader (blend_code->GetBufferPointer (), blend_code->GetBufferSize (), nullptr, &st.blend_ps.p)) ||
         FAILED (pDev->CreateBuffer      (&bd, nullptr, &st.cb.p)) )
    {
      SK_LOGi0 ( L"RTX Video: could not compile FAR's movie shader: %hs",
                   errors.p != nullptr ? static_cast <const char *> (errors->GetBufferPointer ()) : "no compiler" );
      st.failed = true;
      rtx_draw_failed.store (true);
      return false;
    }

    st.cb_set = false;
  }

  if (hdr_white > 1.0f && ! MakeHold (pDev.p))
    hdr_white = 1.0f;

  // The quad, drawn with FAR's shader: frames, the processed copies that info tells of (far_ring)
  auto show = [&](ID3D11ShaderResourceView* frames, const UINT (&info) [4])
  {
    movie_cb_s cb;

    memcpy (cb.ring, info, sizeof (cb.ring));

    // RTX Video HDR goes first
    const bool brighten = (hdr_white > 1.0f && cb.ring [1] == 0);

    if (brighten)
      cb.hdr [0] = hdr_white;

    if (brighten || __FAR_MovieDeband)
      cb.hdr [1] = static_cast <float> (SK_GetFramesDrawn () % 64);

    if (__FAR_MovieDeband)
    {
      // The steps of the images written to (the shader's Dither)
      SK_ComPtr <ID3D11RenderTargetView> rtv [2];
      pDevCtx->OMGetRenderTargets (2, &rtv [0].p, nullptr);

      UINT        steps       = 0;
      DXGI_FORMAT formats [2] = { };

      for (UINT i = 0; i < 2; ++i)
      {
        D3D11_RENDER_TARGET_VIEW_DESC rd = { };

        if (rtv [i].p != nullptr)
          rtv [i]->GetDesc (&rd);

        formats [i] = rd.Format;

        const UINT s = (rd.Format == DXGI_FORMAT_R11G11B10_FLOAT)    ? 1
                     : (rd.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                        rd.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                        rd.Format == DXGI_FORMAT_B8G8R8X8_UNORM)     ? 2
                     : (rd.Format == DXGI_FORMAT_R10G10B10A2_UNORM)  ? 3 : 0;

        steps |= s << (i * 2);
      }

      // Once per change, for reports
      static UINT logged_steps = ~0u;

      if (std::exchange (logged_steps, steps) != steps)
        SK_LOGi0 ( L"Movies: Reduce Banding dithers to the steps of formats %d and %d (%u, %u; 0: none needed)",
                     formats [0], formats [1], steps & 3, steps >> 2 );

      cb.hdr [2] = 1.0f;
      cb.hdr [3] = static_cast <float> (steps);
    }

    if (! std::exchange (st.cb_set, true) || memcmp (&cb, &st.cb_now, sizeof (cb)) != 0)
    {
      st.cb_now = cb;
      pDevCtx->UpdateSubresource (st.cb.p, 0, nullptr, &cb, 0, 0);
    }

    if (brighten)
      RunHold (pDevCtx, blend);

    movie_hdr_used.store ( brighten           ? movie_hdr_e::far_own
                         : cb.ring [1] != 0 ? movie_hdr_e::rtx
                                            : movie_hdr_e::none );

    SK_ComPtr <ID3D11ShaderResourceView> old_srv [2];
    SK_ComPtr <ID3D11Buffer>             old_cb;

    pDevCtx->PSGetShaderResources (13, 2, &old_srv [0].p);
    pDevCtx->PSGetConstantBuffers (13, 1, &old_cb.p);

    ID3D11ShaderResourceView* srvs [2] = { frames, brighten ? st.hold_srv.p : nullptr };
    ID3D11ShaderResourceView* keep [2] = { old_srv [0].p, old_srv [1].p };

    pDevCtx->PSSetShader          (blend ? st.blend_ps.p : st.ps.p, nullptr, 0);
    pDevCtx->PSSetShaderResources (13, 2, srvs);
    pDevCtx->PSSetConstantBuffers (13, 1, &st.cb.p);

    draw (pDevCtx, IndexCount, StartIndexLocation, BaseVertexLocation);

    pDevCtx->PSSetShader          (pPS.p, nullptr, 0);
    pDevCtx->PSSetShaderResources (13, 2, keep);
    pDevCtx->PSSetConstantBuffers (13, 1, &old_cb.p);
  };

  // The current ring, opened on the game's device
  std::shared_ptr <rtx_ring_s> ring;
  {
    std::scoped_lock lock (rtx_lock);
    ring = rtx_current;
  }

  if (ring == nullptr && st.ring != nullptr)
    st.close_ring ();

  if (pDev.p != st.device.p)
  {
    st.close_ring    ();
    rtx_own.release  ();
    rtx_own.cs.Release ();
    rtx_own.picture = 0;
    st.device = pDev;
  }

  // No processed copies from FAR's decoder: the game's frame, processed here
  if (ring == nullptr || ring->signaled.load () == 0)
  {
    UINT shown = 0;

    if (rtx && ProcessGameFrame (pDev.p, pDevCtx, blend, shown))
    {
      show (rtx_own.srv.p, { shown, rtx_own.hdr ? 1u : 0u, 1, rtx_own.picture });
      return true;
    }

    // Nor from RTX Video: the game's conversion, in FAR's shader for its SDR to HDR and Reduce Banding
    if (hdr_white <= 1.0f && ! __FAR_MovieDeband)
    {
      movie_hdr_used.store (movie_hdr_e::none);
      return false;
    }

    show (nullptr, { ~0u, 0, 0, game_picture.load () });
    return true;
  }

  if (ring != st.ring)
  {
    st.close_ring ();

    SK_ComPtr <ID3D11Device1>   dev1;
    SK_ComPtr <ID3D11Device5>   dev5;
    SK_ComPtr <ID3D11Texture2D> tex;

    HRESULT hr = E_NOINTERFACE;

    if ( FAILED (hr = pDev->QueryInterface    (IID_PPV_ARGS (&dev1.p)))                     ||
         FAILED (hr = pDev->QueryInterface    (IID_PPV_ARGS (&dev5.p)))                     ||
         FAILED (hr = dev1->OpenSharedResource1 (ring->texture, IID_PPV_ARGS (&tex.p)))      ||
         FAILED (hr = dev5->OpenSharedFence     (ring->fence,   IID_PPV_ARGS (&st.fence.p))) ||
         FAILED (hr = pDev->CreateShaderResourceView (tex.p, nullptr, &st.srv.p)) )
    {
      SK_LOGi0 (L"RTX Video: the game's device could not open FAR's frames (%x)", hr);
      st.close_ring ();
      st.failed = true;
      rtx_draw_failed.store (true);
      return false;
    }

    st.ring = ring;
  }

  SK_ComPtr <ID3D11DeviceContext4> ctx4;

  if (FAILED (pDevCtx->QueryInterface (IID_PPV_ARGS (&ctx4.p))))
    return false;

  // Once: where the movie goes (the HDR image must be a float format to carry HDR)
  if (! std::exchange (st.logged_targets, true))
  {
    SK_ComPtr <ID3D11RenderTargetView> rtv [2];
    pDevCtx->OMGetRenderTargets (2, &rtv [0].p, nullptr);

    D3D11_RENDER_TARGET_VIEW_DESC d0 = { }, d1 = { };
    if (rtv [0].p != nullptr) rtv [0]->GetDesc (&d0);
    if (rtv [1].p != nullptr) rtv [1]->GetDesc (&d1);

    SK_LOGi0 ( L"RTX Video: the game draws movies at %ux%u, into formats %d and %d",
                 rtx_target_w.load (), rtx_target_h.load (), d0.Format, d1.Format );
  }

  // FAR's frames up to the latest are done before the game reads them
  ctx4->Wait (st.fence.p, ring->signaled.load ());

  show (st.srv.p, { ring->id, ring->hdr ? 1u : 0u, 0, 0 });  // z: FAR's frames, tagged

  return true;
}

// FAR's objects on the game's device, as FAR unloads
void
SK_FAR_Movies_ReleaseGameObjects (void)
{
  rtx_game.close_ring ();
  rtx_own.release      ();
  rtx_own.cs.Release   ();
  rtx_own.picture = 0;
  rtx_game.device.Release        ();
  rtx_game.ps.Release            ();
  rtx_game.blend_ps.Release      ();
  rtx_game.cb.Release            ();
  rtx_game.hold_cs.Release       ();
  rtx_game.hold_uav.Release      ();
  rtx_game.hold_srv.Release      ();

  for (int i = 0; i < 2; ++i)
  {
    rtx_game.game_ps       [i].Release ();
    rtx_game.game_blend_ps [i].Release ();
  }
}

//////////////////////////////////////////////////////////////////////////////
// The control panel: Movies
//////////////////////////////////////////////////////////////////////////////
namespace
{

// The folder picker runs on its own thread (it is modal), keeping FAR loaded until it closes
std::mutex          pick_lock;
std::wstring        picked;               // under pick_lock
std::atomic <bool>  picking { false }, pick_ready { false };

void
PickMovieFolder (std::wstring start)
{
  if (picking.exchange (true))
    return;

  struct args_s { std::wstring start; HMODULE self; };

  auto* args = new args_s { std::move (start), nullptr };

  GetModuleHandleExW ( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                         reinterpret_cast <LPCWSTR> (&PickMovieFolder), &args->self );

  HANDLE thread =
    CreateThread (nullptr, 0, [](LPVOID p) -> DWORD
    {
      auto* a = static_cast <args_s *> (p);

      const HRESULT hrCom = CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

      IFileOpenDialog* dlg = nullptr;

      if (SUCCEEDED (CoCreateInstance (CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS (&dlg))))
      {
        FILEOPENDIALOGOPTIONS opts = 0;
        dlg->GetOptions (&opts);
        dlg->SetOptions (opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        dlg->SetTitle   (L"FAR's movie folder (the one with the movie folder in it)");

        IShellItem* folder = nullptr;

        if (! a->start.empty () && SUCCEEDED (SHCreateItemFromParsingName (a->start.c_str (), nullptr, IID_PPV_ARGS (&folder))))
        {
          dlg->SetFolder (folder);
          folder->Release ();
        }

        IShellItem* item = nullptr;
        PWSTR       path = nullptr;

        if ( SUCCEEDED (dlg->Show (nullptr))  && SUCCEEDED (dlg->GetResult (&item)) &&
             SUCCEEDED (item->GetDisplayName (SIGDN_FILESYSPATH, &path)) )
        {
          std::scoped_lock lock (pick_lock);
          picked = path;
          pick_ready.store (true);
        }

        if (path != nullptr) CoTaskMemFree (path);
        if (item != nullptr) item->Release ();

        dlg->Release ();
      }

      if (SUCCEEDED (hrCom))
        CoUninitialize ();

      picking.store (false);

      const HMODULE self = a->self;
      delete a;

      if (self != nullptr)
        FreeLibraryAndExitThread (self, 0);

      return 0;
    }, args, 0, nullptr);

  if (thread != nullptr)
  {
    SetThreadDescription (thread, L"[FAR] Movie Folder Picker");
    CloseHandle          (thread);
  }

  else
  {
    if (args->self != nullptr) FreeLibrary (args->self);
    delete args;
    picking.store (false);
  }
}

// The GPU the game renders on (FAR's movie device uses the same one)
UINT
GameGpuVendor (void)
{
  if (gpu_vendor_seen != 0)
    return gpu_vendor_seen;

  SK_ComPtr <ID3D11Device> dev;

  if (auto& rb = SK_GetCurrentRenderBackend (); rb.device.p != nullptr)
    rb.device->QueryInterface (IID_PPV_ARGS (&dev.p));

  return GameGpuVendorId (dev.p);
}

std::string
UTF8 (const std::wstring& w)
{
  return SK_WideCharToUTF8 (w);
}

} // namespace

// The Movies settings, in the control panel's Movies section (place 0) and the Movie Player window
//   (1, movie_player.cpp); true if one changed
bool
SK_FAR_Movies_DrawControls (int place)
{
  if (far_movie_folder == nullptr)
    return false;

  bool changed = false;

  const ImVec4 warn (1.0f, 0.8f, 0.3f, 1.0f);

  //
  // FAR's movie folder, and what is typed in each place
  //
  static char bufs     [2][MAX_PATH * 3] = { };
  static bool editings [2]               = { };

  char (&buf) [MAX_PATH * 3] = bufs     [place != 0 ? 1 : 0];
  bool& editing              = editings [place != 0 ? 1 : 0];

  if (! editing)
    strncpy_s (buf, UTF8 (far_movie_folder->get_value ()).c_str (), _TRUNCATE);

  auto apply = [&](const std::wstring& setting)
  {
    UseMovieFolder (setting);

    // Kept as found: the folder with the movie folder in it
    far_movie_folder->store (movie_check.state == folder_check_s::state_e::adjusted ? movie_check.setting
                                                                                    : setting);
    changed = true;
  };

  ImGui::SetNextItemWidth (ImGui::GetFontSize () * 26.0f);

  const bool entered =
    ImGui::InputText ("##FAR_MovieFolder", buf, sizeof (buf), ImGuiInputTextFlags_EnterReturnsTrue);

  editing = ImGui::IsItemActive ();

  if (entered || ImGui::IsItemDeactivatedAfterEdit ())
    apply (SK_UTF8ToWideChar (buf));

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("FAR's movie folder: relative to the game's folder, or a full path.\n\n"
                       "Laid out as the game's data folder: movies go in its movie and movie_logo "
                       "folders, named as the game's.  A movie there plays instead of the game's own, "
                       "which stays where it is (and plays without FAR).\n\n"
                       "Set to a folder near the right one (the movie folder itself, a copy of the "
                       "game's folder), FAR finds the right one and uses that.");

  ImGui::SameLine ();

  ImGui::BeginDisabled (picking.load ());

  if (ImGui::Button ("Browse..."))
    PickMovieFolder (movie_check.full.empty () ? (IsFolder (movie_check.set) ? movie_check.set : game_folder)
                                               : movie_check.full);

  ImGui::EndDisabled ();

  if (pick_ready.exchange (false))
  {
    std::wstring path;
    {
      std::scoped_lock lock (pick_lock);
      path = picked;
    }

    apply (SettingFor (FullPath (path)));
  }

  if (! movie_check.full.empty ())
  {
    ImGui::SameLine ();

    if (ImGui::Button ("Open"))
      ShellExecuteW (nullptr, L"explore", movie_check.full.c_str (), nullptr, nullptr, SW_SHOWNORMAL);

    if (ImGui::IsItemHovered ())
      SK_FAR_SetTooltip ("%s", UTF8 (movie_check.full).c_str ());
  }

  ImGui::SameLine     ();
  ImGui::TextUnformatted ("Movie Folder");

  // What FAR found there
  using state_e = folder_check_s::state_e;

  const bool is_default =
    (_wcsicmp (far_movie_folder->get_value ().c_str (), L"FAR\\Movies") == 0);

  switch (movie_check.state)
  {
    case state_e::none:
      ImGui::TextDisabled ("No folder: the game's own movies play.");
      break;

    case state_e::missing:
      if (is_default)
      {
        ImGui::TextDisabled ("No FAR\\Movies folder in the game's folder: the game's own movies play.");

        ImGui::SameLine ();

        if (ImGui::SmallButton ("Create It"))
        {
          std::error_code ec;
          std::filesystem::create_directories (std::filesystem::path (movie_check.set) / L"movie", ec);

          apply (far_movie_folder->get_value ());
        }

        if (ImGui::IsItemHovered ())
          SK_FAR_SetTooltip ("Creates %s\\movie, for movies named as the game's (ev1400.usm...).",
                               UTF8 (movie_check.set).c_str ());
      }

      else
        ImGui::TextColored (warn, "Not found: %s", UTF8 (movie_check.set).c_str ());
      break;

    case state_e::game_data:
      ImGui::TextColored (warn, "This is the game's own data folder: pick a folder of FAR's own.");
      break;

    case state_e::no_movies:
      ImGui::TextColored (warn, "No movie folder in it: FAR's movies go in %s\\movie (and movie_logo).",
                            UTF8 (movie_check.set).c_str ());
      break;

    case state_e::several:
      ImGui::TextColored (warn, "%zu folders below it have movies; pick one:", movie_check.candidates.size ());

      for (const auto& candidate : movie_check.candidates)
      {
        ImGui::BulletText ("%s", UTF8 (SettingFor (candidate)).c_str ());

        ImGui::SameLine ();
        ImGui::PushID   (UTF8 (candidate).c_str ());

        if (ImGui::SmallButton ("Use"))
          apply (SettingFor (candidate));

        ImGui::PopID ();
      }
      break;

    case state_e::adjusted:
    case state_e::ok:
      if (movie_scan.from_far == 0)
        ImGui::TextColored (warn, "No movies (.usm) in its movie folders yet.");
      else
        ImGui::TextDisabled ("%zu movie(s) replace the game's: %zu H.264, %zu VP9.", movie_scan.from_far, movie_scan.far_h264, movie_scan.far_vp9);

      if (movie_check.state == state_e::adjusted)
        ImGui::TextColored (warn, "Its movie folder was found in %s; set to that.", UTF8 (SettingFor (movie_check.full)).c_str ());
      break;
  }

  if (! cri_open_hooked && movie_check.state != state_e::none)
    ImGui::TextColored (warn, "FAR could not hook the game's file opening: its movie folder is not used.");

  // FAR's movie memory is made as the game starts, for the largest movie then
  if ( far_movie_memory->get_value () <= 0 &&
       MemoryScaleFor (movie_scan.max_pixels) > std::max (1, movie_memory_auto) )
    ImGui::TextColored (warn, "These movies need more movie memory than FAR made as the game started: restart the game.");

  ImGui::Spacing ();

  //
  // Decoding
  //
  const bool decoding = codec_attached;

  ImGui::BeginDisabled (! decoding);

  if (ImGui::Checkbox ("Decode on the GPU", &__FAR_H264Hardware))
  {
    far_h264_hardware->store (__FAR_H264Hardware);
    changed = true;
  }

  if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
    SK_FAR_SetTooltip ("The GPU's video decoder decodes H.264 and VP9 movies, instead of the CPU's "
                       "cores (a 4K movie at 60 FPS keeps several busy).  If the GPU cannot take a "
                       "movie, the CPU decodes it.  The game's own movies (MPEG-1) are always "
                       "decoded by the game.\n\n"
                       "Applies from the next movie.");

  if (const std::wstring status = GetStatus (decoder_status); ! status.empty ())
  {
    ImGui::SameLine     ();
    ImGui::TextDisabled ("Last movie: %s", UTF8 (status).c_str ());
  }

  ImGui::EndDisabled ();

  if (! decoding)
    ImGui::TextDisabled ((__FAR_H264Movies || __FAR_VP9Movies) ? "H.264 and VP9 movies are not available (see the log)."
                                                               : "H.264 and VP9 movies are off (FAR.ini: [FAR.Movies] H264, VP9).");

  else if (! (h264_attached && vp9_attached))
    ImGui::TextDisabled (h264_attached ? "VP9 movies are off (FAR.ini: [FAR.Movies] VP9)."
                                       : "H.264 movies are off (FAR.ini: [FAR.Movies] H264).");

  //
  // RTX Video
  //
  const bool nvidia = (GameGpuVendor () == 0x10DE);

  ImGui::BeginDisabled (! nvidia);

  bool rtx_changed = false;

  if (ImGui::Checkbox ("RTX Video Super Resolution", &__FAR_RTXVideoSR))
  {
    far_rtx_video_sr->store (__FAR_RTXVideoSR);
    rtx_changed = true;
  }

  if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
    SK_FAR_SetTooltip ("NVIDIA's AI upscaling for video, on every movie: used when the game draws a "
                       "movie larger than it is (its own 1600x900 movies, or a 1080p movie at 4K).\n\n"
                       "Needs an RTX GPU, and \"RTX Video\" Super Resolution on in the NVIDIA App "
                       "(its quality level is set there).");

  ImGui::SameLine ();

  if (ImGui::Checkbox ("RTX Video HDR", &__FAR_RTXVideoHDR))
  {
    far_rtx_video_hdr->store (__FAR_RTXVideoHDR);
    rtx_changed = true;
  }

  if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
    SK_FAR_SetTooltip ("NVIDIA's SDR-to-HDR conversion for video, on every movie, while the game shows "
                       "HDR: movies get real highlights instead of ending at the game's 200 nits white.\n\n"
                       "Needs an RTX GPU, and \"RTX Video\" HDR on in the NVIDIA App (its peak "
                       "brightness and other settings are set there).");

  ImGui::EndDisabled ();

  // A playing movie picks the change up at its next frame
  if (rtx_changed)
  {
    rtx_target_gen.fetch_add (1);
    changed = true;
  }

  if (! nvidia && GameGpuVendor () != 0)
    ImGui::TextDisabled ("RTX Video needs an NVIDIA RTX GPU.");

  else if (const std::wstring status = GetStatus (rtx_status); ! status.empty ())
    ImGui::TextDisabled ("Last movie: %s", UTF8 (status).c_str ());

  //
  // Any GPU, SDR and HDR; a playing movie follows it at once
  if (ImGui::Checkbox ("Reduce Banding", &__FAR_MovieDeband))
  {
    far_movie_deband->store (__FAR_MovieDeband);
    changed = true;
  }

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("Takes the visible steps out of smooth areas such as skies, fog and glows, on any GPU.\n\n"
                       "The movies have few shades (8 bits) and the game's own images fewer still in bright areas. "
                       "FAR smooths what differs by about one shade, leaves edges and details alone, and adds a fine "
                       "noise no stronger than the game's own steps.");

  // SDR to HDR, on any GPU (a playing movie follows both settings at once)
  //
  if (ImGui::Checkbox ("SDR to HDR", &__FAR_MovieHDR))
  {
    far_movie_hdr->store (__FAR_MovieHDR);
    changed = true;
  }

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ("FAR's own SDR-to-HDR conversion, on every movie and any GPU, while the game shows "
                       "HDR: the brightest parts of a movie rise above the game's 200 nits white, and the "
                       "rest stays as it is.\n\n"
                       "RTX Video HDR goes first: with that in use, this does nothing.");

  ImGui::SameLine      ();
  ImGui::BeginDisabled (! __FAR_MovieHDR);

  const int hdr_peak = SK_FAR_GetHDRPeak ();
  const int hdr_top  = std::clamp (hdr_peak, 300, 1000);
        int hdr_nits = std::min (__FAR_MovieHDRNits, std::max (hdr_top, hdr_peak));

  ImGui::SetNextItemWidth (ImGui::GetFontSize () * 14.0f);

  // Ctrl+Click can type in any value
  if (ImGui::SliderInt ("Brightest White", &hdr_nits, FAR_HDR_GAME_PEAK, hdr_top, "%d nits"))
    __FAR_MovieHDRNits = std::clamp (hdr_nits, FAR_HDR_GAME_PEAK, FAR_HDR_PEAK_MAX);

  if (ImGui::IsItemDeactivatedAfterEdit ())
  {
    far_movie_hdr_nits->store (__FAR_MovieHDRNits);
    changed = true;
  }

  if (ImGui::IsItemHovered (ImGuiHoveredFlags_AllowWhenDisabled))
    SK_FAR_SetTooltip ("How bright the white of a small highlight gets, up to Peak Brightness (200 nits is "
                       "the game's own). Scenes with a lot of white get less of it, so they don't glare.\n\n"
                       "Movies only have 8-bit colour: higher values make their compression easier to see.");

  ImGui::EndDisabled ();

  if (__FAR_MovieHDR)
  {
    if (SK_FAR_HDRGameWhiteNits () <= 0.0f)
      ImGui::TextDisabled ("Not used: the game does not show HDR now.");

    else if (hdr_peak <= FAR_HDR_GAME_PEAK)
      ImGui::TextDisabled ("Not used: Peak Brightness is the game's, with no room above its white.");

    else if (movie_hdr_used.load () == movie_hdr_e::rtx)
      ImGui::TextDisabled ("Not used for the last movie: it had RTX Video HDR.");

    else if (rtx_game.hold_failed)
      ImGui::TextDisabled ("Not available (see the log).");
  }

  return changed;
}

// The Movies section of FAR's control panel; true if a setting changed
bool
SK_FAR_Movies_DrawSettings (void)
{
  if (far_movie_folder == nullptr || ! ImGui::CollapsingHeader ("Movies"))
    return false;

  ImGui::TreePush ("");

  const bool changed = SK_FAR_Movies_DrawControls (0);

  ImGui::TreePop ();

  return changed;
}
