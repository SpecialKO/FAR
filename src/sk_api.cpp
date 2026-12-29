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
// FAR: Special K's functions under their own names, through the plug-in API
//

#define SK_PLUGIN_NO_PATCH_JOURNAL
#include <SpecialK/stdafx.h>

#include "dxbc.h" // SK_FAR_Crc32c

#include <cstdio>
#include <mutex>

const SK_PlugInAPI* SK_PlugIn_API  = nullptr;
HMODULE             SK_PlugIn_Self = nullptr;

// -- Logging -----------------------------------------------------------------

void
iSK_Logger::Log (const wchar_t* fmt, ...)
{
  va_list args;
  va_start (args, fmt);
  LogV     (true, fmt, args);
  va_end   (args);
}

void
iSK_Logger::LogEx (bool timestamp, const wchar_t* fmt, ...)
{
  va_list args;
  va_start (args, fmt);
  LogV     (timestamp, fmt, args);
  va_end   (args);
}

namespace
{
  // Special K's own log
  struct sk_log_s : iSK_Logger
  {
    void LogV (bool, const wchar_t* fmt, va_list args) override
    {
      if (SK_PlugIn_API != nullptr && SK_PlugIn_API->log != nullptr)
        SK_PlugIn_API->log (SK_LOG_INFO, L"FAR", fmt, args);
    }
  } sk_log;

  // A log file of FAR's own, in the profile's logs folder
  struct file_log_s : iSK_Logger
  {
    file_log_s (void) = default;

    explicit file_log_s (const std::wstring& path)
    {
      Open (path, false, false);
    }

    ~file_log_s (void) override
    {
      Close ();
    }

    // A fresh file, or (append) the end of the one there.  Held by another (an earlier copy of
    //   FAR that kept it open, or another copy of the game on the same profile): name-1.log,
    //   name-2.log ... instead.  Each line goes to Windows at once, so it outlives a crash of the game;
    //     commit: to the disk itself, so also one of the PC, but that takes milliseconds a line
    bool Open (const std::wstring& path, bool append, bool commit)
    {
      std::scoped_lock lock (mutex);

      const wchar_t* mode = append ? (commit ? L"atc,ccs=UTF-8" : L"at,ccs=UTF-8")
                                   : (commit ? L"wtc,ccs=UTF-8" : L"wt,ccs=UTF-8");

      fp     = _wfsopen (path.c_str (), mode, _SH_DENYWR);
      opened = path;

      const size_t dot = path.find_last_of (L'.');

      for ( int i = 1 ; fp == nullptr && i < 10 && dot != std::wstring::npos ; ++i )
      {
        opened =
          path.substr (0, dot) + L"-" + std::to_wstring (i) + path.substr (dot);

        fp = _wfsopen (opened.c_str (), mode, _SH_DENYWR);
      }

      return fp != nullptr;
    }

    void Close (void)
    {
      std::scoped_lock lock (mutex);

      if (fp != nullptr)
        fclose (fp);

      fp = nullptr;
    }

    // False: no file open
    bool Write (bool timestamp, const wchar_t* fmt, va_list args)
    {
      std::scoped_lock lock (mutex);

      if (fp == nullptr)
        return false;

      // Special K's clock (UTC, as SK_Timestamp): lines in both logs compare as they are
      if (timestamp)
      {
        FILETIME   ft;
        SYSTEMTIME st;
        GetSystemTimePreciseAsFileTime (&ft);
        FileTimeToSystemTime           (&ft, &st);
        fwprintf (fp, L"%02u/%02u/%04u %02u:%02u:%02u.%03u: ",
                      st.wMonth, st.wDay, st.wYear, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
      }

      vfwprintf (fp, fmt, args);

      if (timestamp)
        fputwc (L'\n', fp);

      fflush (fp);

      return true;
    }

    void LogV (bool timestamp, const wchar_t* fmt, va_list args) override
    {
      Write (timestamp, fmt, args);
    }

    FILE*        fp = nullptr;
    std::wstring opened;
    std::mutex   mutex;
  };

  // FAR's log, logs\FAR.log beside Special K's: while it is not open (before FAR's start,
  //   after its shutdown, or no file) FAR's lines go to Special K's log
  struct far_log_s : iSK_Logger
  {
    void LogV (bool timestamp, const wchar_t* fmt, va_list args) override
    {
      if (! file.Write (timestamp, fmt, args))
        sk_log.LogV (timestamp, fmt, args);
    }

    file_log_s file;
  } far_log;

  // A path under the profile folder for a relative name (as in Special K), its folder made
  std::wstring
  ProfilePath (const wchar_t* wszName)
  {
    std::wstring path = wszName;

    if (PathIsRelativeW (wszName))
    {
      path = std::wstring (SK_GetConfigPath ()) + wszName;

      std::wstring dir = path.substr (0, path.find_last_of (L'\\'));
      SK_CreateDirectories (dir.c_str ());
    }

    return path;
  }
}

iSK_Logger* dll_log = &far_log;

iSK_Logger*
__stdcall
SK_CreateLog (const wchar_t* wszName)
{
  return new file_log_s (ProfilePath (wszName));
}

void
SK_PlugIn_OpenLog (bool reload)
{
  if (! SK_PLUGIN_READY)
    return;

  // A reload goes on where the copy before it stopped
  if (far_log.file.Open (ProfilePath (LR"(logs\FAR.log)"), reload, true))
    sk_log.Log (L"FAR's log: %ws", far_log.file.opened.c_str ());
  else
    sk_log.Log (L"FAR's log could not be opened: FAR's lines are here");
}

void
SK_PlugIn_CloseLog (void)
{
  far_log.file.Close ();
}

int
SK_PlugIn_LogLevel (void)
{
  int level = 0;

  if (SK_PlugIn_API != nullptr)
    SK_PlugIn_API->get_cfg (SK_CFG_SYSTEM_LOG_LEVEL, &level, sizeof (level));

  return level;
}

void
SK_PlugIn_AssertFailed (const wchar_t* expr, const wchar_t* file, int line)
{
  dll_log->Log (L"[ FAR ] Assertion failed: %ws (%ws:%d)", expr, file, line);

  if (IsDebuggerPresent ())
    __debugbreak ();
}

// -- Frames ------------------------------------------------------------------

uint64_t
SK_GetFramesDrawn (void)
{
  if (SK_PLUGIN_READY)
    return SK_PlugIn_API->frames_drawn ();

  return 1;
}

// -- Paths -------------------------------------------------------------------

namespace
{
  std::wstring get_path (SK_PathId id)
  {
    wchar_t path [MAX_PATH * 2] = { };

    if (SK_PLUGIN_READY)
      SK_PlugIn_API->get_path (id, path, std::size (path));

    return path;
  }
}

const wchar_t*
SK_GetConfigPath (void)
{
  static const std::wstring path = get_path (SK_PATH_CONFIG);
  return path.c_str ();
}

const wchar_t*
SK_GetHostPath (void)
{
  static const std::wstring path = get_path (SK_PATH_HOST);
  return path.c_str ();
}

const wchar_t*
SK_GetPlugInPath (void)
{
  static const std::wstring path = get_path (SK_PATH_PLUGIN);
  return path.c_str ();
}

std::wstring&
SK_GetDocumentsDir (void)
{
  static std::wstring path = get_path (SK_PATH_DOCUMENTS);
  return path;
}

LPWSTR
SK_PathCombineW (LPWSTR pszDest, LPCWSTR pszDir, LPCWSTR pszFile)
{
  return PathCombineW (pszDest, pszDir, pszFile);
}

// -- Render backend ----------------------------------------------------------

ULONG64
SK_RenderBackend::frame_delta_s::getDeltaTime (void) const
{
  if (SK_PlugIn_API == nullptr)
    return 0;

  return static_cast <ULONG64> (SK_PlugIn_API->frame_delta () * static_cast <double> (SK_PerfFreq));
}

const wchar_t*
SK_RenderBackend::screenshot_mgr_s::getBasePath (void) const
{
  if (SK_PLUGIN_READY)
    SK_PlugIn_API->get_path (SK_PATH_SCREENSHOTS, path, std::size (path));

  return path;
}

SK_RenderBackend&
SK_GetCurrentRenderBackend (void)
{
  // A snapshot per thread, refreshed on every call
  thread_local SK_RenderBackend rb;

  if (SK_PlugIn_API == nullptr)
    return rb;

  rb.api = static_cast <SK_RenderAPI> (SK_PlugIn_API->render_api ());

  rb.device.Release ();
  rb.device.Attach  (SK_PlugIn_API->render_device ()); // AddRef'd by Special K

  rb.monitor = SK_PLUGIN_READY ? SK_PlugIn_API->render_monitor () : nullptr;

  SK_PlugIn_API->get_cfg ( SK_CFG_DISPLAY_MAX_LUMINANCE, &rb.display_gamut.maxLocalY,
                                                   sizeof (rb.display_gamut.maxLocalY) );
  return rb;
}

bool
SK_IsGameWindowActive (void)
{
  return SK_PLUGIN_READY && SK_PlugIn_API->game_window_active ();
}

// -- Hooks -----------------------------------------------------------------------

MH_STATUS
SK_CreateFuncHook (const wchar_t* name, void* target, void* detour, void** original)
{
  if (SK_PlugIn_API == nullptr)
    return MH_ERROR_NOT_INITIALIZED;

  return static_cast <MH_STATUS> (
    SK_PlugIn_API->create_hook (SK_PlugIn_Self, name, target, detour, original)
  );
}

MH_STATUS
SK_ApplyQueuedHooks (void)
{
  if (SK_PlugIn_API == nullptr)
    return MH_ERROR_NOT_INITIALIZED;

  return static_cast <MH_STATUS> (SK_PlugIn_API->apply_queued_hooks ());
}

MH_STATUS
SK_EnableHook (void*)
{
  return SK_ApplyQueuedHooks ();
}

// -- Frames, time, threads ---------------------------------------------------------

LONGLONG SK_PerfFreq = []
{
  LARGE_INTEGER freq;
  QueryPerformanceFrequency (&freq);
  return freq.QuadPart;
}();

LARGE_INTEGER
SK_QueryPerf (void) noexcept
{
  LARGE_INTEGER now;
  QueryPerformanceCounter (&now);
  return now;
}

DWORD
SK_timeGetTime (void) noexcept
{
  return static_cast <DWORD> (GetTickCount64 ());
}

void
SK_Sleep (DWORD dwMilliseconds) noexcept
{
  SleepEx (dwMilliseconds, FALSE);
}

BOOL
SK_CloseHandle (HANDLE hObject) noexcept
{
  return CloseHandle (hObject);
}

HANDLE
WINAPI
SK_Thread_CreateEx (LPTHREAD_START_ROUTINE fn, LPCWSTR name, LPVOID user)
{
  HANDLE hThread =
    CreateThread (nullptr, 0, fn, user, 0x0, nullptr);

  if (hThread != nullptr && name != nullptr)
    SetThreadDescription (hThread, name);

  return hThread;
}

void
WINAPI
SK_Thread_Create (LPTHREAD_START_ROUTINE fn, LPVOID user)
{
  HANDLE hThread = SK_Thread_CreateEx (fn, nullptr, user);

  if (hThread != nullptr)
    CloseHandle (hThread);
}

// Work for one of the Windows thread pool's threads, named while it runs. Special K's thread
//   creation hook loads a module's symbols the first time a thread starts in it, which took 20-30 ms
//     for FAR64.dll (with its PDB) and held up FAR's init; the pool's threads start in ntdll.
//       wait: the work is returned for SK_FAR_Pool_Wait, else it is closed when it is done
struct far_pool_work_s
{
  void          (*fn) (void);
  const wchar_t*  name;
};

static void
CALLBACK
SK_FAR_Pool_Run (PTP_CALLBACK_INSTANCE, PVOID context, PTP_WORK)
{
  const auto* work = static_cast <far_pool_work_s *> (context);

  if (work->name != nullptr)
    SetThreadDescription (GetCurrentThread (), work->name);

  work->fn ();

  if (work->name != nullptr)
    SetThreadDescription (GetCurrentThread (), L"");

  delete work;
}

bool SK_FAR_InitLoaderLock = false;

PTP_WORK
SK_FAR_Pool_Start (void (*fn)(void), const wchar_t* name, bool wait)
{
  // A pool thread would not start before the wait for it ends: never (work not waited for
  //   goes to the pool, and runs once the game's start-up lets threads start)
  if (wait && SK_FAR_InitLoaderLock)
  {
    fn ();

    return nullptr;
  }

  auto* work = new far_pool_work_s { fn, name };

  PTP_WORK tp_work =
    CreateThreadpoolWork (SK_FAR_Pool_Run, work, nullptr);

  if (tp_work == nullptr)
  {
    delete work;

    // No pool: on a thread of FAR's own, which is waited for the same way
    fn ();

    return nullptr;
  }

  SubmitThreadpoolWork (tp_work);

  if (wait)
    return tp_work;

  CloseThreadpoolWork (tp_work);

  return nullptr;
}

void
SK_FAR_Pool_Wait (PTP_WORK tp_work)
{
  if (tp_work != nullptr)
  {
    WaitForThreadpoolWorkCallbacks (tp_work, FALSE);
    CloseThreadpoolWork            (tp_work);
  }
}

// Special K closes a thread's handle from inside it; FAR's threads have none open
bool
WINAPI
SK_Thread_CloseSelf (void)
{
  return true;
}

// -- Code -------------------------------------------------------------------------

LPVOID __SK_base_img_addr = nullptr;
LPVOID __SK_end_img_addr  = nullptr;

LPVOID
SK_Debug_GetImageBaseAddr (void)
{
  return GetModuleHandleW (nullptr);
}

namespace
{
  void image_bounds (uint8_t** begin, uint8_t** end)
  {
    auto* base = reinterpret_cast <uint8_t *> (GetModuleHandleW (nullptr));
    auto* dos  = reinterpret_cast <IMAGE_DOS_HEADER *> (base);
    auto* nt   = reinterpret_cast <IMAGE_NT_HEADERS *> (base + dos->e_lfanew);

    *begin = base;
    *end   = base + nt->OptionalHeader.SizeOfImage;
  }
}

uint8_t* SK_FAR_ScanCode ( const uint8_t* bytes, const uint8_t* mask, size_t len,
                          const uint8_t* after, uintptr_t align, bool code_only, bool keep_none ); // scan.cpp

// The game executable's image, pattern by pattern (mask 0 = any byte): the first match at a
//   multiple of align (scan.cpp)
void*
SK_ScanAligned (const void* pattern, size_t len, const void* mask, int align)
{
  uint8_t *begin, *end;
  image_bounds (&begin, &end);

  __SK_base_img_addr = begin;
  __SK_end_img_addr  = end;

  return
    SK_FAR_ScanCode ( static_cast <const uint8_t *> (pattern),
                      static_cast <const uint8_t *> (mask), len, nullptr,
                      static_cast <uintptr_t> (std::max (align, 1)), false, false );
}

HRESULT
SK_D3D_Compile ( LPCVOID pSrcData, SIZE_T SrcDataSize, LPCSTR pSourceName,
                 const D3D_SHADER_MACRO* pDefines, ID3DInclude* pInclude,
                 LPCSTR pEntrypoint, LPCSTR pTarget, UINT Flags1, UINT Flags2,
                 ID3DBlob** ppCode, ID3DBlob** ppErrorMsgs )
{
  return
    D3DCompile ( pSrcData, SrcDataSize, pSourceName, pDefines, pInclude,
                 pEntrypoint, pTarget, Flags1, Flags2, ppCode, ppErrorMsgs );
}

// -- Text ---------------------------------------------------------------------------

std::wstring
SK_UTF8ToWideChar (const std::string& in)
{
  if (in.empty ())
    return std::wstring ();

  const int len =
    MultiByteToWideChar (CP_UTF8, 0, in.data (), static_cast <int> (in.size ()), nullptr, 0);

  std::wstring out (static_cast <size_t> (len), L'\0');

  MultiByteToWideChar (CP_UTF8, 0, in.data (), static_cast <int> (in.size ()), out.data (), len);

  return out;
}

BOOL
__stdcall
SK_DrawExternalOSD (std::string app_name, std::string text)
{
  if (SK_PLUGIN_READY)
    SK_PlugIn_API->osd_text (app_name.c_str (), text.c_str ());

  return TRUE;
}

void
__stdcall
SK_SetPluginName (std::wstring name)
{
  if (SK_PlugIn_API != nullptr)
    SK_PlugIn_API->set_plugin_name (name.c_str ());
}

int
SK_MessageBox (std::wstring caption, std::wstring title, UINT flags)
{
  return MessageBoxW (nullptr, caption.c_str (), title.c_str (), flags | MB_SYSTEMMODAL);
}

uint32_t
SK_Steam_GetAppID_NoAPI (void)
{
  // The Microsoft Store release has no Steam API next to it
  const std::wstring steam_api =
    std::wstring (SK_GetHostPath ()) + L"\\steam_api64.dll";

  return GetFileAttributesW (steam_api.c_str ()) != INVALID_FILE_ATTRIBUTES ? 524220 : 0;
}

// -- Console -------------------------------------------------------------------------

namespace
{
  // add_command passes no context, so each FAR command gets one of these slots
  constexpr int max_commands = 16;

  SK_ICommand* commands [max_commands] = { };

  template <int Slot>
  size_t SK_PLUGIN_CALL command_slot (const char* args, char* out, size_t cap)
  {
    if (commands [Slot] == nullptr)
      return 0;

    const SK_ICommandResult result =
      commands [Slot]->execute (args != nullptr ? args : "");

    if (out == nullptr || cap == 0)
      return 0;

    strncpy_s (out, cap, result.getResult (), _TRUNCATE);

    return strlen (out);
  }

  template <int... Slot>
  constexpr std::array <SK_CommandFn, sizeof... (Slot)>
  make_slots (std::integer_sequence <int, Slot...>) { return { &command_slot <Slot>... }; }

  constexpr auto command_slots =
    make_slots (std::make_integer_sequence <int, max_commands> { });

  SK_ICommandProcessor command_processor;
}

SK_ICommandProcessor*
SK_GetCommandProcessor (void)
{
  return &command_processor;
}

SK_ICommand*
SK_ICommandProcessor::AddCommand (const char* name, SK_ICommand* cmd)
{
  for (int i = 0; i < max_commands; ++i)
  {
    if (commands [i] == nullptr)
    {
      commands [i] = cmd;

      if (SK_PlugIn_API == nullptr ||
          SK_PlugIn_API->add_command (SK_PlugIn_Self, name, command_slots [i]) == nullptr)
      {
        commands [i] = nullptr;
        return nullptr;
      }

      return cmd;
    }
  }

  return nullptr;
}

SK_IVariable*
SK_CreateVar (SK_IVariable::VariableType type, void* storage)
{
  auto* var = new SK_IVariable;
  var->type    = type;
  var->storage = storage;
  return var;
}

const SK_IVariable*
SK_ICommandProcessor::AddVariable (const char* name, SK_IVariable* var)
{
  if (var == nullptr || SK_PlugIn_API == nullptr)
    return nullptr;

  SK_VarType type;

  switch (var->type)
  {
    case SK_IVariable::Boolean: type = SK_VAR_BOOL;   break;
    case SK_IVariable::Int:     type = SK_VAR_INT;    break;
    case SK_IVariable::Float:   type = SK_VAR_FLOAT;  break;
    case SK_IVariable::Double:  type = SK_VAR_DOUBLE; break;
    default:                    return nullptr;
  }

  return SK_PlugIn_API->add_variable (SK_PlugIn_Self, name, type, var->storage) != nullptr
           ? var : nullptr;
}

SK_ICommandResult
SK_ICommandProcessor::ProcessCommandLine (const char* szCommandLine)
{
  std::string reply (4096, '\0');

  const bool ok =
    SK_PLUGIN_READY &&
    SK_PlugIn_API->console_exec (szCommandLine, reply.data (), reply.size ());

  reply.resize (strlen (reply.c_str ()));

  return SK_ICommandResult (szCommandLine, "", reply.c_str (), ok ? 1 : 0);
}

// -- Input -----------------------------------------------------------------------------

SHORT
SK_GetAsyncKeyState (int vKey)
{
  return SK_PlugIn_API != nullptr ? SK_PlugIn_API->get_async_key_state (vKey)
                                  : GetAsyncKeyState                   (vKey);
}

BOOL
SK_GetCursorPos (LPPOINT lpPoint)
{
  if (SK_PLUGIN_READY)
    return SK_PlugIn_API->cursor_pos (lpPoint, false);

  return GetCursorPos (lpPoint);
}

void
SK_PlugIn_ImGuiCursor::ScreenToLocal (LPPOINT lpPoint)
{
  if (SK_PLUGIN_READY)
    SK_PlugIn_API->cursor_pos (lpPoint, true);
}

bool
SK_XInput_PollController (INT iJoyID, XINPUT_STATE* pState)
{
  return SK_PlugIn_API != nullptr && SK_PlugIn_API->xinput_poll (iJoyID, pState);
}

namespace
{
  uint32_t imgui_wants (void)
  {
    return SK_PLUGIN_READY ? SK_PlugIn_API->imgui_wants_input () : 0;
  }
}

bool SK_ImGui_WantMouseCapture    (void) { return (imgui_wants () & SK_IMGUI_WANTS_MOUSE)        != 0; }
bool SK_ImGui_WantKeyboardCapture (void) { return (imgui_wants () & SK_IMGUI_WANTS_KEYBOARD)     != 0; }
bool SK_ImGui_ControlPanelOpen    (void) { return (imgui_wants () & SK_IMGUI_CONTROL_PANEL_OPEN) != 0; }

// -- Displays and the cursor --------------------------------------------------------------

bool
SK_PlugIn_GameDisplay (SK_DisplayInfo& info)
{
  if (! SK_PlugIn_HasServices ())
    return false;

  SK_DisplayInfo displays [16];

  const uint32_t count =
    std::min (SK_PlugIn_API->get_displays (displays, 16, sizeof (SK_DisplayInfo)), 16u);

  for (uint32_t i = 0; i < count; ++i)
  {
    if (displays [i].active != 0)
    {
      info = displays [i];
      return true;
    }
  }

  return false;
}

void
SK_PlugIn_ConfineCursor (bool confine)
{
  if (SK_PlugIn_HasServices ())
    SK_PlugIn_API->confine_cursor (SK_PlugIn_Self, confine);
}

// -- Notifications ------------------------------------------------------------------------

bool
SK_PlugIn_Notify (SK_NotificationType type, const char* id, const char* title, const char* text, uint32_t ms)
{
  if (! SK_PlugIn_HasCodeServices ())
    return false;

  const SK_Notification notification =
    { sizeof (SK_Notification), static_cast <uint32_t> (type), SK_NOTIFY_ONCE, ms, id, title, text };

  SK_PlugIn_API->notify (SK_PlugIn_Self, &notification);

  return true;
}

void
SK_PlugIn_Dismiss (const char* id)
{
  if (SK_PlugIn_HasCodeServices ())
    SK_PlugIn_API->dismiss_notification (SK_PlugIn_Self, id);
}

// -- Shaders ------------------------------------------------------------------------------

namespace
{
  // How Special K builds before plug-in API 1.2 keep these: the CRC32C as private data of the shader, and
  //   a pointer to their record of it, up to its bytecode.  Only for those, which do not change any
  //     more; this can go once plugin.json asks for 1.2 (min_minor)
  constexpr GUID SKID_D3D11KnownShaderCrc32c =
    { 0x5c5298bb, 0xf9d,  0x5022, { 0xa1, 0x9d, 0xa2, 0xe6, 0x97, 0x92, 0xae, 0x14 } };
  constexpr GUID SKID_D3D11KnownShaderDesc =
    { 0xf9fb7abb, 0xd954, 0x49ba, { 0xb4, 0xf1, 0xb2, 0xd5, 0x02, 0x8b, 0xc7, 0xab } };

  struct old_shader_desc_s {
    int                 type;
    uint32_t            crc32c;
    IUnknown*           pShader;
    std::string         name;
    std::vector <BYTE>  bytecode;
  };

  // The bytecode's size, and the bytecode if out is not null; 0 if this is not that shader's record
  size_t
  old_shader_bytecode (uintptr_t desc, const void* pShader, uint32_t crc, uint8_t* out, size_t size)
  {
    __try
    {
      const auto* pDesc = reinterpret_cast <const old_shader_desc_s *> (desc);

      if (pDesc->crc32c != crc || static_cast <const void *> (pDesc->pShader) != pShader)
        return 0;

      if (out != nullptr && pDesc->bytecode.size () == size)
        memcpy (out, pDesc->bytecode.data (), size);

      return pDesc->bytecode.size ();
    }

    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 0;
    }
  }
}

uint32_t
SK_FAR_ShaderCrc (ID3D11DeviceChild* pShader)
{
  if (pShader == nullptr)
    return 0;

  if (SK_PlugIn_HasServices ())
    return SK_PlugIn_API->d3d11_shader_crc32c (pShader);

  uint32_t crc  = 0;
  UINT     size = sizeof (crc);

  return SUCCEEDED (pShader->GetPrivateData (SKID_D3D11KnownShaderCrc32c, &size, &crc)) &&
         size == sizeof (crc) ? crc : 0;
}

std::vector <uint8_t>
SK_FAR_GetShaderBytecode (ID3D11DeviceChild* pShader, uint32_t crc)
{
  if (pShader == nullptr || crc == 0)
    return { };

  const bool service = SK_PlugIn_HasServices ();
  uintptr_t  desc    = 0;
  UINT       size    = sizeof (desc);

  if ( (! service) && ( FAILED (pShader->GetPrivateData (SKID_D3D11KnownShaderDesc, &size, &desc)) ||
                        size != sizeof (desc) || desc == 0 ) )
    return { };

  const auto Read = [&](uint8_t* out, size_t length) -> size_t
  {
    return service ? SK_PlugIn_API->d3d11_shader_bytecode (pShader, out, static_cast <uint32_t> (length))
                   : old_shader_bytecode                  (desc, pShader, crc, out, length);
  };

  const size_t length = Read (nullptr, 0);

  if (length < 32 || length > 1024 * 1024)
    return { };

  std::vector <uint8_t> code (length);

  if (Read (code.data (), length) != length || SK_FAR_Crc32c (code.data (), length) != crc)
    return { };

  return code;
}

// -- Controllers ----------------------------------------------------------------------

std::vector <SK_ControllerInfo>
SK_PlugIn_GetControllers (void)
{
  std::vector <SK_ControllerInfo> list;

  if (! SK_PlugIn_HasControllers ())
    return list;

  list.resize (16);
  list.resize (
    std::min <size_t> (list.size (),
      SK_PlugIn_API->get_controllers (list.data (), static_cast <uint32_t> (list.size ()), sizeof (SK_ControllerInfo))));

  return list;
}

const char*
SK_PlugIn_ControllerName (const SK_ControllerInfo& info)
{
  switch (info.model)
  {
    case SK_CONTROLLER_DUALSENSE:      return "DualSense";
    case SK_CONTROLLER_DUALSENSE_EDGE: return "DualSense Edge";
    case SK_CONTROLLER_DUALSHOCK3:     return "DualShock 3";
    case SK_CONTROLLER_DUALSHOCK4:     return info.connection == SK_CONTROLLER_ADAPTOR ? "DualShock 4 (wireless adaptor)"
                                                                                       : "DualShock 4";
  }

  switch (info.family)
  {
    case SK_CONTROLLER_PLAYSTATION: return "PlayStation controller";
    case SK_CONTROLLER_XBOX:        return "Xbox controller";
    case SK_CONTROLLER_NINTENDO:    return "Nintendo controller";
    default:                        return "Other controller";
  }
}

// -- Keybinds ----------------------------------------------------------------------------

namespace
{
  SK_KeybindPOD to_pod (const SK_Keybind& kb)
  {
    SK_KeybindPOD pod = { };

    pod.bind_name = kb.bind_name;
    pod.ctrl      = kb.ctrl;
    pod.shift     = kb.shift;
    pod.alt       = kb.alt;
    pod.vKey      = kb.vKey;

    wcsncpy_s (pod.human_readable, kb.human_readable.c_str (), _TRUNCATE);

    return pod;
  }

  void from_pod (SK_Keybind& kb, const SK_KeybindPOD& pod)
  {
    kb.ctrl           = pod.ctrl;
    kb.shift          = pod.shift;
    kb.alt            = pod.alt;
    kb.vKey           = pod.vKey;
    kb.human_readable = pod.human_readable;

    kb.masked_code =
      static_cast <UINT> ( (kb.vKey & 0xFF) | ((kb.ctrl  != 0) <<  9) |
                                              ((kb.shift != 0) << 10) |
                                              ((kb.alt   != 0) << 11) );
  }
}

void
SK_Keybind::parse (void)
{
  if (! SK_PLUGIN_READY)
    return;

  SK_KeybindPOD pod = to_pod (*this);
  SK_PlugIn_API->keybind_parse (&pod);
  from_pod (*this, pod);
}

void
SK_Keybind::update (void)
{
  if (! SK_PLUGIN_READY)
    return;

  SK_KeybindPOD pod = to_pod (*this);
  SK_PlugIn_API->keybind_update (&pod);
  from_pod (*this, pod);
}

void
__stdcall
SK_ImGui_KeybindDialog (SK_Keybind* keybind)
{
  if (keybind == nullptr || SK_PlugIn_API == nullptr)
    return;

  SK_KeybindPOD pod = to_pod (*keybind);

  if (SK_PlugIn_API->keybind_dialog (&pod))
    from_pod (*keybind, pod);
}

bool
SK_ImGui_KeybindPrompt (SK_Keybind* keybind)
{
  if (keybind == nullptr || SK_PlugIn_API == nullptr)
    return false;

  SK_KeybindPOD pod = to_pod (*keybind);

  const bool changed =
    SK_PlugIn_HasServices () ? SK_PlugIn_API->keybind_prompt (&pod, SK_KEYBIND_MODIFIERS | SK_KEYBIND_MOUSE)
                             : SK_PlugIn_API->keybind_dialog (&pod);
  if (changed)
    from_pod (*keybind, pod);

  return changed;
}

// From Special K (control_panel/cfg_input.cpp), under the GNU General Public License, version 3 or later
bool
SK_ImGui_KeybindSelect (SK_Keybind* keybind, const char* szLabel)
{
  std::ignore = keybind;

  ImGui::PushStyleColor (ImGuiCol_Text, ImVec4 (0.667f, 0.667f, 0.667f, 1.0f));
  ImGui::PushItemWidth  (ImGui::GetContentRegionAvail ().x);

  const bool ret =
    ImGui::Selectable (szLabel, false);

  ImGui::PopItemWidth  ();
  ImGui::PopStyleColor ();

  return ret;
}

ULONG64
SK_ImGui_GetLastKeybindEditorFrame (void)
{
  return SK_PLUGIN_READY ? SK_PlugIn_API->keybind_editor_frame () : 0;
}

// -- Screenshots ------------------------------------------------------------------------

bool
SK::SteamAPI::TakeScreenshot (SK_ScreenshotStage when, bool allow_sound)
{
  return SK_PlugIn_API != nullptr &&
         SK_PlugIn_API->take_screenshot (static_cast <int> (when), allow_sound);
}

void
SK_SteamAPI_TakeScreenshot (void)
{
  SK::SteamAPI::TakeScreenshot (SK_ScreenshotStage::EndOfFrame);
}

// -- Shader constant buffer overrides -------------------------------------------------

namespace
{
  SK_CBufferOverride to_pod (const SK_D3D11_CBufferOverride& ovr)
  {
    SK_CBufferOverride pod = { };

    pod.shader_crc32c = ovr.parent;
    pod.buffer_size   = ovr.BufferSize;
    pod.enable        = ovr.Enable;
    pod.slot          = ovr.Slot;
    pod.start_addr    = ovr.StartAddr;
    pod.size          = ovr.Size;

    memcpy (pod.values, ovr.Values, sizeof (pod.values));

    return pod;
  }
}

void
SK_PlugIn_CBufferOverrides::push_back (const SK_D3D11_CBufferOverride& ovr)
{
  list.emplace_back (std::make_unique <SK_D3D11_CBufferOverride> (ovr));

  auto& added = *list.back ();

  if (SK_PlugIn_API != nullptr)
  {
    const SK_CBufferOverride pod = to_pod (added);
    added.cookie = SK_PlugIn_API->d3d11_add_ps_cbuffer_override (SK_PlugIn_Self, &pod);
  }
}

void
SK_D3D11_CBufferOverride::commit (void)
{
  if (cookie != nullptr && SK_PlugIn_API != nullptr)
  {
    const SK_CBufferOverride pod = to_pod (*this);
    SK_PlugIn_API->d3d11_set_ps_cbuffer_override (cookie, &pod);
  }
}

// -- Code patches --------------------------------------------------------------------

namespace
{
  struct patch_s {
    uint8_t*             addr;
    std::vector <uint8_t> original;
  };

  std::mutex              patch_lock;
  std::vector <patch_s>   patches;

  // Inside the game executable's executable sections
  bool is_game_code (const uint8_t* addr, size_t len)
  {
    auto* base = reinterpret_cast <uint8_t *> (GetModuleHandleW (nullptr));
    auto* dos  = reinterpret_cast <IMAGE_DOS_HEADER *> (base);
    auto* nt   = reinterpret_cast <IMAGE_NT_HEADERS *> (base + dos->e_lfanew);
    auto* sec  = IMAGE_FIRST_SECTION (nt);

    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
    {
      if ((sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
        continue;

      const uint8_t* begin = base  + sec->VirtualAddress;
      const uint8_t* end   = begin + std::max (sec->Misc.VirtualSize, sec->SizeOfRawData);

      if (addr >= begin && addr + len <= end)
        return true;
    }

    return false;
  }
}

BOOL
WINAPI
SK_PlugIn_VirtualProtect (LPVOID lpAddress, SIZE_T dwSize, DWORD flNewProtect, PDWORD lpflOldProtect)
{
  const bool writable =
    (flNewProtect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY)) != 0;

  auto* addr = static_cast <uint8_t *> (lpAddress);

  if (writable && dwSize != 0 && is_game_code (addr, dwSize) && SK_PlugIn_HasCodeServices ())
    SK_PlugIn_API->keep_code (SK_PlugIn_Self, addr, static_cast <uint32_t> (dwSize));

  else if (writable && dwSize != 0 && is_game_code (addr, dwSize))
  {
    std::scoped_lock lock (patch_lock);

    // Save only bytes no earlier patch covers, so the oldest copy (the game's) wins
    for (SIZE_T i = 0; i < dwSize; ++i)
    {
      uint8_t* byte = addr + i;

      const bool known =
        std::any_of (patches.begin (), patches.end (), [&](const patch_s& p)
          { return byte >= p.addr && byte < p.addr + p.original.size (); });

      if (! known)
      {
        if (! patches.empty () && patches.back ().addr + patches.back ().original.size () == byte)
          patches.back ().original.push_back (*byte);
        else
          patches.push_back ({ byte, { *byte } });
      }
    }
  }

  return ::VirtualProtect (lpAddress, dwSize, flNewProtect, lpflOldProtect);
}

bool
SK_PlugIn_PatchCode (void* dst, const void* src, size_t len)
{
  return SK_PlugIn_HasCodeServices () && len != 0 && is_game_code (static_cast <uint8_t *> (dst), len) &&
         SK_PlugIn_API->patch_code (SK_PlugIn_Self, dst, src, static_cast <uint32_t> (len));
}

size_t
SK_PlugIn_RevertCodePatches (void)
{
  if (SK_PlugIn_HasCodeServices ())
    return SK_PlugIn_API->restore_code (SK_PlugIn_Self, nullptr, 0);

  std::scoped_lock lock (patch_lock);

  size_t count = 0;

  for (auto it = patches.rbegin (); it != patches.rend (); ++it)
  {
    DWORD dwOld = 0;

    if (::VirtualProtect (it->addr, it->original.size (), PAGE_EXECUTE_READWRITE, &dwOld))
    {
      memcpy                (it->addr, it->original.data (), it->original.size ());
      FlushInstructionCache (GetCurrentProcess (), it->addr, it->original.size ());
      ::VirtualProtect      (it->addr, it->original.size (), dwOld, &dwOld);
      ++count;
    }
  }

  patches.clear ();

  return count;
}
