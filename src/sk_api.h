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
// FAR: Special K's functions under their own names, through the plug-in API.
//
//  Included by <SpecialK/stdafx.h> (src/sk); everything here calls through the
//    table Special K gave FAR in SKPlugIn_InitEx, or is FAR's own copy of a small
//    Special K helper.  FAR's code was written against Special K's internals, so
//    the names (and where it reads naturally, the shapes: `config.render...`,
//    `game_window.hWnd`) stay the same.
//

#pragma once

#include <SpecialK/plugin_api.h>

#include <Xinput.h>
#include <string>
#include <vector>

// The table Special K gave FAR, and FAR's own module
extern const SK_PlugInAPI* SK_PlugIn_API;
extern HMODULE             SK_PlugIn_Self;

// FAR has Special K's table (from SKPlugIn_InitEx until shutdown)
#define SK_PLUGIN_READY (SK_PlugIn_API != nullptr)

// -- Paths -------------------------------------------------------------------

const wchar_t* SK_GetConfigPath   (void); // the game's Special K profile, ending in '\'
const wchar_t* SK_GetHostPath     (void); // the game's folder
const wchar_t* SK_GetPlugInPath   (void); // FAR's own folder (the DLL runs from a copy elsewhere), or empty
std::wstring&  SK_GetDocumentsDir (void);

LPWSTR SK_PathCombineW (LPWSTR pszDest, LPCWSTR pszDir, LPCWSTR pszFile);

// -- Settings: Special K's config fields, read and written through the API ---

template <SK_CfgKey Key, typename T>
struct SK_PlugIn_CfgValue
{
  T get (void) const
  {
    T value { };
    if (SK_PlugIn_API != nullptr) SK_PlugIn_API->get_cfg (Key, &value, sizeof (value));
    return value;
  }

  void set (T value) const
  {
    if (SK_PlugIn_API != nullptr) SK_PlugIn_API->set_cfg (Key, &value, sizeof (value));
  }

  operator T (void) const { return get (); }

  SK_PlugIn_CfgValue& operator= (T value)                     { set (value);     return *this; }
  SK_PlugIn_CfgValue& operator= (const SK_PlugIn_CfgValue& o) { set (o.get ());  return *this; }
};

struct SK_PlugIn_Config
{
  // What Special K's ini.cpp reads (compiled into FAR from the SDK)
  struct { bool using_wine = false; } compatibility;

  struct {
    struct {
      SK_PlugIn_CfgValue <SK_CFG_FRAMERATE_TARGET_FPS,       float> target_fps;
      SK_PlugIn_CfgValue <SK_CFG_FRAMERATE_PRESENT_INTERVAL, int>   present_interval;
      SK_PlugIn_CfgValue <SK_CFG_FRAMERATE_SLEEPLESS_WINDOW, bool>  sleepless_window;
      SK_PlugIn_CfgValue <SK_CFG_FRAMERATE_SLEEPLESS_RENDER, bool>  sleepless_render;
    } framerate;
  } render;

  struct { SK_PlugIn_CfgValue <SK_CFG_SYSTEM_LOG_LEVEL, int>  log_level; } system;
  struct { SK_PlugIn_CfgValue <SK_CFG_OSD_SHOW,         bool> show;      } osd;
  struct { SK_PlugIn_CfgValue <SK_CFG_IMGUI_SHOW_EULA,  bool> show_eula; } imgui;
};

inline SK_PlugIn_Config config;

// Hiding HDR from the game (Special K's "Disable This Game's Native HDR" sets both).  An older
//   Special K refuses them (SK_PlugIn_HDRHideAvailable is false then).
inline constexpr SK_CfgKey SK_FAR_CFG_DXGI_HIDE_HDR_SUPPORT = SK_CFG_DXGI_HIDE_HDR_SUPPORT;
inline constexpr SK_CfgKey SK_FAR_CFG_NVAPI_DISABLE_HDR     = SK_CFG_NVAPI_DISABLE_HDR;

// The game's display, from Windows' display configuration (read-only)
inline constexpr SK_CfgKey SK_FAR_CFG_DISPLAY_HDR_SUPPORTED = SK_CFG_DISPLAY_HDR_SUPPORTED;
inline constexpr SK_CfgKey SK_FAR_CFG_DISPLAY_HDR_ENABLED   = SK_CFG_DISPLAY_HDR_ENABLED;

// Whether the game's display can show HDR, and whether HDR is on for it in Windows; false
//   with a Special K that does not tell
inline bool
SK_PlugIn_DisplayHDR (bool& supported, bool& enabled)
{
  supported = enabled = false;

  return SK_PlugIn_API != nullptr &&
         SK_PlugIn_API->get_cfg (SK_FAR_CFG_DISPLAY_HDR_SUPPORTED, &supported, sizeof (supported)) &&
         SK_PlugIn_API->get_cfg (SK_FAR_CFG_DISPLAY_HDR_ENABLED,   &enabled,   sizeof (enabled));
}

inline bool
SK_PlugIn_HDRHideAvailable (void)
{
  bool value = false;
  return SK_PlugIn_API != nullptr &&
         SK_PlugIn_API->get_cfg (SK_FAR_CFG_DXGI_HIDE_HDR_SUPPORT, &value, sizeof (value)) &&
         SK_PlugIn_API->get_cfg (SK_FAR_CFG_NVAPI_DISABLE_HDR,     &value, sizeof (value));
}

// HDR hidden from the game (either setting)
inline bool
SK_PlugIn_HDRHidden (void)
{
  bool hide = false, nvapi = false;

  if (SK_PlugIn_API != nullptr)
  {
    SK_PlugIn_API->get_cfg (SK_FAR_CFG_DXGI_HIDE_HDR_SUPPORT, &hide,  sizeof (hide));
    SK_PlugIn_API->get_cfg (SK_FAR_CFG_NVAPI_DISABLE_HDR,     &nvapi, sizeof (nvapi));
  }

  return hide || nvapi;
}

// Special K saves its settings when these change
inline void
SK_PlugIn_SetHDRHidden (bool hidden)
{
  if (SK_PlugIn_API != nullptr)
  {
    SK_PlugIn_API->set_cfg (SK_FAR_CFG_DXGI_HIDE_HDR_SUPPORT, &hidden, sizeof (hidden));
    SK_PlugIn_API->set_cfg (SK_FAR_CFG_NVAPI_DISABLE_HDR,     &hidden, sizeof (hidden));
  }
}

// The limit Special K's limiter applies now (framerate.h's __target_fps)
inline SK_PlugIn_CfgValue <SK_CFG_FRAMERATE_LIMIT_NOW, float> __target_fps;

// -- Render backend ----------------------------------------------------------

enum class SK_RenderAPI
{
  None   = 0x0000u, Reserved = 0x0001u,
  OpenGL = 0x0002u, Vulkan   = 0x0004u,
  D3D9   = 0x0008u, D3D9Ex   = 0x0018u,
  D3D10  = 0x0020u, D3D11    = 0x0040u, D3D12 = 0x0080u
};

// What FAR reads of Special K's SK_RenderBackend, filled in by SK_GetCurrentRenderBackend
struct SK_RenderBackend
{
  SK_RenderAPI         api     = SK_RenderAPI::None;
  SK_ComPtr <IUnknown> device;
  HMONITOR             monitor = nullptr;

  struct { float maxLocalY = 0.0f; } display_gamut; // nits

  struct frame_delta_s {
    ULONG64 getDeltaTime (void) const; // QPC ticks of the last frame
  } frame_delta;

  struct screenshot_mgr_s {
    const wchar_t*    getBasePath (void) const;
    screenshot_mgr_s* operator->  (void)       { return this; }
    mutable wchar_t   path [MAX_PATH * 2] = { };
  } screenshot_mgr;
};

SK_RenderBackend& SK_GetCurrentRenderBackend (void);

// The CRC32C Special K names a shader by (0: none, or a shader it does not know), and the shader's
//   bytecode as the game created it (empty: none kept)
uint32_t              SK_FAR_ShaderCrc         (ID3D11DeviceChild* pShader);
std::vector <uint8_t> SK_FAR_GetShaderBytecode (ID3D11DeviceChild* pShader, uint32_t crc);

#define __SK_HDR_16BitSwap (SK_PlugIn_API->hdr_16bit_swap ())

// -- Game window --------------------------------------------------------------

struct SK_PlugIn_GameWindow
{
  template <bool Child>
  struct hwnd_s {
    operator HWND (void) const { return SK_PlugIn_API != nullptr ? SK_PlugIn_API->game_window (Child) : nullptr; }
    bool operator== (std::nullptr_t) const { return static_cast <HWND> (*this) == nullptr; }
    bool operator!= (int)            const { return static_cast <HWND> (*this) != nullptr; }
  };

  hwnd_s <false> hWnd;
  hwnd_s <true>  child;
};

inline SK_PlugIn_GameWindow game_window;

bool SK_IsGameWindowActive (void);

// -- Hooks (Special K owns them; they go away with FAR) ------------------------

enum MH_STATUS
{
  MH_UNKNOWN = -1, MH_OK = 0,
  MH_ERROR_ALREADY_INITIALIZED, MH_ERROR_NOT_INITIALIZED, MH_ERROR_ALREADY_CREATED,
  MH_ERROR_NOT_CREATED, MH_ERROR_ENABLED, MH_ERROR_DISABLED, MH_ERROR_NOT_EXECUTABLE,
  MH_ERROR_UNSUPPORTED_FUNCTION, MH_ERROR_MEMORY_ALLOC, MH_ERROR_MEMORY_PROTECT,
  MH_ERROR_MODULE_NOT_FOUND, MH_ERROR_FUNCTION_NOT_FOUND
};

// Queued; SK_ApplyQueuedHooks (or SK_EnableHook) turns them on
MH_STATUS SK_CreateFuncHook   (const wchar_t* name, void* target, void* detour, void** original);
MH_STATUS SK_ApplyQueuedHooks (void);
MH_STATUS SK_EnableHook       (void* target);
inline MH_STATUS MH_QueueEnableHook (void*) { return MH_OK; } // create_hook queues already

template <typename T, typename T2, typename Q>
constexpr T static_const_cast (const Q q) { return static_cast <T> (const_cast <T2> (q)); }

template <typename T, typename U>
constexpr T** static_cast_p2p (U** pp) noexcept { return reinterpret_cast <T **> (pp); }

// -- Frames, time, threads ----------------------------------------------------

extern LONGLONG SK_PerfFreq;
LARGE_INTEGER   SK_QueryPerf   (void) noexcept;
DWORD           SK_timeGetTime (void) noexcept;
void            SK_Sleep       (DWORD dwMilliseconds) noexcept;
BOOL            SK_CloseHandle (HANDLE hObject) noexcept;

HANDLE WINAPI SK_Thread_CreateEx  (LPTHREAD_START_ROUTINE fn, LPCWSTR name = nullptr, LPVOID user = nullptr);
void   WINAPI SK_Thread_Create    (LPTHREAD_START_ROUTINE fn, LPVOID user = nullptr);
bool   WINAPI SK_Thread_CloseSelf (void);

inline HRESULT SetCurrentThreadDescription (const wchar_t* name)
{
  return SetThreadDescription (GetCurrentThread (), name);
}

#define SK_RunOnce(x) do { static volatile LONG __once = TRUE; \
               if (InterlockedCompareExchange (&__once, FALSE, TRUE)) { x; } } while (0)

// -- Code ---------------------------------------------------------------------

extern LPVOID __SK_base_img_addr; // the game executable
extern LPVOID __SK_end_img_addr;

LPVOID SK_Debug_GetImageBaseAddr (void);
void*  SK_ScanAligned (const void* pattern, size_t len, const void* mask, int align = 1);

HRESULT SK_D3D_Compile ( LPCVOID pSrcData, SIZE_T SrcDataSize, LPCSTR pSourceName,
                         const D3D_SHADER_MACRO* pDefines, ID3DInclude* pInclude,
                         LPCSTR pEntrypoint, LPCSTR pTarget, UINT Flags1, UINT Flags2,
                         ID3DBlob** ppCode, ID3DBlob** ppErrorMsgs );

// -- Text ---------------------------------------------------------------------

std::wstring SK_UTF8ToWideChar  (const std::string& in);
BOOL __stdcall SK_DrawExternalOSD (std::string app_name, std::string text);
void __stdcall SK_SetPluginName   (std::wstring name);
int  SK_MessageBox (std::wstring caption, std::wstring title, UINT flags);

inline HMODULE SK_GetModuleHandle (const wchar_t* name) { return GetModuleHandleW (name); }

// Steam's app id, without the Steam API: 0 for the Microsoft Store release
uint32_t SK_Steam_GetAppID_NoAPI (void);

// -- Console -------------------------------------------------------------------

class SK_ICommandResult
{
public:
  SK_ICommandResult (const char* word, const char* args = "", const char* result = "", int status = 0)
    : word_ (word != nullptr ? word : ""), args_ (args != nullptr ? args : ""),
      result_ (result != nullptr ? result : ""), status_ (status) { }

  const char* getWord   (void) const noexcept { return word_.c_str   (); }
  const char* getArgs   (void) const noexcept { return args_.c_str   (); }
  const char* getResult (void) const noexcept { return result_.c_str (); }
  int         getStatus (void) const noexcept { return status_;          }

private:
  std::string word_, args_, result_;
  int         status_;
};

class SK_ICommand
{
public:
  virtual ~SK_ICommand (void) = default;
  virtual SK_ICommandResult execute     (const char* szArgs) = 0;
  virtual const char*       getHelp     (void) { return "No Help Available"; }
  virtual int               getNumArgs  (void) { return 0; }
  virtual int               getNumOptionalArgs (void) { return 0; }
  virtual int               getNumRequiredArgs (void) { return getNumArgs () - getNumOptionalArgs (); }
};

class SK_IVariable
{
public:
  enum VariableType { Float, Double, Boolean, Byte, Short, Int, LongInt, String, NUM_VAR_TYPES_ };

  VariableType type    = Int;
  void*        storage = nullptr;
};

SK_IVariable* SK_CreateVar (SK_IVariable::VariableType type, void* storage);

class SK_ICommandProcessor
{
public:
  SK_ICommand*      AddCommand         (const char* name, SK_ICommand*  cmd);
  const SK_IVariable* AddVariable      (const char* name, SK_IVariable* var);
  SK_ICommandResult ProcessCommandLine (const char* szCommandLine);
};

SK_ICommandProcessor* SK_GetCommandProcessor (void);

// -- Input ---------------------------------------------------------------------

SHORT SK_GetAsyncKeyState      (int vKey);
BOOL  SK_GetCursorPos          (LPPOINT lpPoint);
bool  SK_XInput_PollController (INT iJoyID, XINPUT_STATE* pState);

bool  SK_ImGui_WantMouseCapture    (void);
bool  SK_ImGui_WantKeyboardCapture (void);
bool  SK_ImGui_ControlPanelOpen    (void);
#define SK_ImGui_Visible (SK_ImGui_ControlPanelOpen ())

// The ImGui cursor position of a screen point (Special K's SK_ImGui_Cursor.ScreenToLocal);
//   FAR only converts the cursor itself, so this reads the cursor
struct SK_PlugIn_ImGuiCursor {
  void ScreenToLocal (LPPOINT lpPoint);
};
inline SK_PlugIn_ImGuiCursor SK_ImGui_Cursor;

// Special K's input hooks hand FAR the game's input (registered callbacks)
template <SK_PlugIn_CallbackType Type, typename Fn>
struct SK_PlugIn_InputHook
{
  SK_PlugIn_InputHook& operator= (Fn fn)
  {
    if (cookie != nullptr && SK_PlugIn_API != nullptr) SK_PlugIn_API->unregister_cb (cookie);
    cookie = nullptr;
    if (fn != nullptr && SK_PlugIn_API != nullptr)
      cookie = SK_PlugIn_API->register_cb (SK_PlugIn_Self, Type, reinterpret_cast <void *> (fn));
    current = fn;
    return *this;
  }
  operator Fn (void) const { return current; }

  void* cookie  = nullptr;
  Fn    current = nullptr;
};

inline SK_PlugIn_InputHook <SK_PLUGIN_CB_KEYBOARD_FILTER,    SK_PlugInCB_KeyboardFilter_pfn>   SK_Input_KeyboardFilter;
inline SK_PlugIn_InputHook <SK_PLUGIN_CB_DI8_MOUSE_FILTER,   SK_PlugInCB_DI8MouseFilter_pfn>   SK_Input_DI8MouseFilter;
inline SK_PlugIn_InputHook <SK_PLUGIN_CB_XINPUT_VIRTUAL_PAD, bool (SK_PLUGIN_CALL *)(XINPUT_STATE*)> SK_XInput_VirtualPad;

// -- Special K's services from plug-in API 1.2 on --------------------------------
//
//  Shaders, the key binding prompt, displays and the cursor.  False with an older Special K: FAR finds
//    shaders its own way then, the prompt is the plainer one, and the rest is not there.
inline bool SK_PlugIn_HasServices (void) { return SK_PLUGIN_API_HAS (SK_PlugIn_API, confine_cursor); }

// The display the game's window is on; false if Special K does not know (none on the game's graphics card)
bool SK_PlugIn_GameDisplay   (SK_DisplayInfo& info);

// The cursor stays in the game's picture until it is let go again (Special K does so too, when FAR unloads)
void SK_PlugIn_ConfineCursor (bool confine);

// -- Notifications, code search and patches (plug-in API 1.3) ----------------------
//
//  With an older Special K, FAR searches and undoes its patches itself (scan.cpp, sk_api.cpp); both
//    can go once plugin.json asks for 1.3 (min_minor)
inline bool SK_PlugIn_HasCodeServices (void) { return SK_PLUGIN_API_HAS (SK_PlugIn_API, restore_code); }

// One of Special K's notifications, once in a run of the game; false with an older Special K
bool SK_PlugIn_Notify  (SK_NotificationType type, const char* id, const char* title, const char* text, uint32_t ms);
void SK_PlugIn_Dismiss (const char* id);

// Writes over the game's code, in one atomic store where it can; false if this is not the game's
//   code, or Special K is older
bool SK_PlugIn_PatchCode (void* dst, const void* src, size_t len);

// -- Controllers and audio devices (plug-in API 1.1) ----------------------------

// False with an older Special K: there are no controllers for FAR then
inline bool SK_PlugIn_HasControllers (void) { return SK_PLUGIN_API_HAS (SK_PlugIn_API, set_audio_volume); }

std::vector <SK_ControllerInfo>
            SK_PlugIn_GetControllers (void); // the PlayStation controllers that are connected
const char* SK_PlugIn_ControllerName (const SK_ControllerInfo& info);

// -- Keybinds ------------------------------------------------------------------

struct SK_Keybind
{
  const char*  bind_name      = nullptr;
  std::wstring human_readable =     L"";

  struct {
    BOOL ctrl  = FALSE,
         shift = FALSE,
         alt   = FALSE;
  };

  USHORT vKey        =   0;
  UINT   masked_code = 0x0;

  void parse  (void); // human_readable -> keys
  void update (void); // keys -> human_readable
};

void    __stdcall SK_ImGui_KeybindDialog             (SK_Keybind* keybind);
bool              SK_ImGui_KeybindPrompt             (SK_Keybind* keybind); // Shift alone and Mouse 3-5 too; true: changed
bool              SK_ImGui_KeybindSelect             (SK_Keybind* keybind, const char* szLabel);
ULONG64           SK_ImGui_GetLastKeybindEditorFrame (void);

// -- ImGui extras ----------------------------------------------------------------

// Draw-list callback: HDR brightness, in nits, of the draws after it (0 = the OSD's)
#define SK_ImGui_HDRNitsCallback \
  (reinterpret_cast <ImDrawCallback> (SK_PLUGIN_READY ? SK_PlugIn_API->imgui_hdr_nits_callback () : nullptr))

static inline void* SK_ImGui_HDRNitsData (float nits) noexcept {
  uint32_t bits; memcpy (&bits, &nits, sizeof (bits)); return reinterpret_cast <void *> (static_cast <uintptr_t> (bits));
}

// -- Screenshots -------------------------------------------------------------------

enum class SK_ScreenshotStage
{
  BeforeGameHUD = 0, BeforeOSD = 1, PrimaryOutput = 2, EndOfFrame = 3, ClipboardOnly = 4,
  _FlushQueue   = 5
};

namespace SK { namespace SteamAPI {
  bool TakeScreenshot (SK_ScreenshotStage when, bool allow_sound = true);
} }

void SK_SteamAPI_TakeScreenshot (void);

// -- Shader constant buffer overrides ---------------------------------------------

// Special K's own override list, as FAR used it: push_back hands the entry to Special
//   K, and the pointer back() returns stays FAR's handle to change it later
struct SK_D3D11_CBufferOverride
{
  uint32_t parent      = 0; // pixel shader hash
  uint32_t BufferSize  = 0;
  bool     Enable      = false;
  uint32_t Slot        = 0;
  uint32_t StartAddr   = 0;
  uint32_t Size        = 0;
  float    Values [128] = { };

  void* cookie = nullptr; // Special K's handle

  void commit (void);     // tells Special K about a change
};

struct SK_PlugIn_CBufferOverrides
{
  void                      push_back (const SK_D3D11_CBufferOverride& ovr);
  SK_D3D11_CBufferOverride& back      (void) { return *list.back (); }
  SK_PlugIn_CBufferOverrides* operator-> (void) { return this; }

  std::vector <std::unique_ptr <SK_D3D11_CBufferOverride>> list;
};

inline SK_PlugIn_CBufferOverrides __SK_D3D11_PixelShader_CBuffer_Overrides;

// -- Code patches: journaled, so FAR can put the game's code back -------------------
//
//  FAR writes the game's code with VirtualProtect + memcpy in many places.  In FAR's own
//    code VirtualProtect is this wrapper: the first time a range of the game executable's
//      code is made writable, its bytes are saved, and SK_PlugIn_RevertCodePatches writes
//        them all back (shutdown before a reload, so the next copy's scans find the game's
//          own code).  Special K does both, if it can (plug-in API 1.3).
BOOL WINAPI SK_PlugIn_VirtualProtect (LPVOID lpAddress, SIZE_T dwSize, DWORD flNewProtect, PDWORD lpflOldProtect);
size_t      SK_PlugIn_RevertCodePatches (void); // returns the number of ranges put back

#ifndef SK_PLUGIN_NO_PATCH_JOURNAL
#define VirtualProtect SK_PlugIn_VirtualProtect
#endif
