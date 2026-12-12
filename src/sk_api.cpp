//
// FAR: Special K's functions under their own names, through the plug-in API
//

#include <SpecialK/stdafx.h>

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
    explicit file_log_s (const std::wstring& path)
    {
      fp = _wfsopen (path.c_str (), L"wtc,ccs=UTF-8", _SH_DENYWR);
    }

    ~file_log_s (void) override
    {
      if (fp != nullptr)
        fclose (fp);
    }

    void LogV (bool timestamp, const wchar_t* fmt, va_list args) override
    {
      if (fp == nullptr)
        return;

      std::scoped_lock lock (mutex);

      if (timestamp)
      {
        SYSTEMTIME st;
        GetLocalTime (&st);
        fwprintf (fp, L"%02u/%02u/%04u %02u:%02u:%02u.%03u: ",
                      st.wMonth, st.wDay, st.wYear, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
      }

      vfwprintf (fp, fmt, args);

      if (timestamp)
        fputwc (L'\n', fp);

      fflush (fp);
    }

    FILE*      fp = nullptr;
    std::mutex mutex;
  };
}

iSK_Logger* dll_log = &sk_log;

iSK_Logger*
__stdcall
SK_CreateLog (const wchar_t* wszName)
{
  // Relative names are under the profile folder, as in Special K
  std::wstring path = wszName;

  if (PathIsRelativeW (wszName))
  {
    path = std::wstring (SK_GetConfigPath ()) + wszName;

    std::wstring dir = path.substr (0, path.find_last_of (L'\\'));
    SK_CreateDirectories (dir.c_str ());
  }

  return new file_log_s (path);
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

std::wstring&
SK_GetDocumentsDir (void)
{
  static std::wstring path = get_path (SK_PATH_DOCUMENTS);
  return path;
}
