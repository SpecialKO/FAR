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
// Which controllers are connected: is there a DualShock 4 or a DualSense?
//
//   For the button icons (button_icons.cpp), which go by it on their own.  The Pod's speaker
//     (pod_speaker.cpp) goes by the same list of devices and the same notifications, but only wants
//       controllers with a sound device; here any way to connect one counts: a USB cable, Bluetooth,
//         Sony's wireless adaptor.
//
//   A controller on a cable or on Bluetooth is there when Windows lists its device.  Windows tells FAR
//     when an input device comes or goes, and a thread of FAR's sleeps until then.
//
//   The adaptor's device is always there, and Windows does not know whether a controller is connected to
//     it.  Its reports say so, and it sends them all the time, with or without one: so while an adaptor
//       is plugged in, and it is what the answer depends on, FAR reads one report every two seconds.
//
//   The adaptor is opened as \\.\hid#..., which Special K does not take for one of the game's.
//

#include <SpecialK/stdafx.h>

#include "game.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Controllers"
#endif

#include <cfgmgr32.h>
#include <hidsdi.h>

#include <atomic>
#include <iterator>
#include <string>
#include <vector>

#pragma comment (lib, "cfgmgr32.lib")
#pragma comment (lib, "hid.lib")

namespace
{
  constexpr struct
  {
    const wchar_t* usb;       // in the device's path, on a cable
    const wchar_t* bluetooth; // ... and on Bluetooth
    bool           adaptor;
    const char*    name;
  }
  models [] = {
    { L"vid_054c&pid_0ce6", L"054c_pid&0ce6", false, "DualSense" },
    { L"vid_054c&pid_0df2", L"054c_pid&0df2", false, "DualSense Edge" },
    { L"vid_054c&pid_09cc", L"054c_pid&09cc", false, "DualShock 4" },
    { L"vid_054c&pid_05c4", L"054c_pid&05c4", false, "DualShock 4" }, // the first one, without sound on USB
    { L"vid_054c&pid_0ba0", nullptr,          true,  "DualShock 4 (wireless adaptor)" }
  };

  constexpr int unknown = -2, // not looked yet
                none    = -1;

  HANDLE            thread = nullptr; // the render thread's
  HANDLE            stop   = nullptr;
  HANDLE            change = nullptr; // an input device has come or gone
  std::atomic <int> found { unknown }; // in models

  // Is a controller connected to this adaptor?  1: yes, 0: no, -1: it did not say
  int
  AdaptorInUse (std::wstring path)
  {
    if (path.starts_with (L"\\\\?\\"))
      path [2] = L'.';

    HANDLE file =
      CreateFileW ( path.c_str (), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                      FILE_FLAG_OVERLAPPED, nullptr );

    if (file == INVALID_HANDLE_VALUE)
      return -1;

    uint8_t    report [64] = { };
    DWORD      got = 0;
    OVERLAPPED io  = { };

    io.hEvent = CreateEventW (nullptr, TRUE, FALSE, nullptr);

    bool ok = ReadFile (file, report, sizeof (report), nullptr, &io) || GetLastError () == ERROR_IO_PENDING;

    if (ok)
    {
      // It sends one every few milliseconds, with or without a controller
      if (WaitForSingleObject (io.hEvent, 200) != WAIT_OBJECT_0)
        CancelIoEx (file, &io);

      ok = GetOverlappedResult (file, &io, &got, TRUE);
    }

    CloseHandle (io.hEvent);
    CloseHandle (file);

    if (! ok || got <= 31 || report [0] != 0x01)
      return -1;

    return (report [31] & 0x04) == 0 ? 1 : 0;
  }

  // The controller among these devices, and whether that depends on an adaptor, which has to be asked again
  int
  Look (const std::vector <std::wstring>& paths, bool& ask)
  {
    ask = false;

    for (int i = 0; i < static_cast <int> (std::size (models)); ++i)
    {
      for (const auto& path : paths)
      {
        if ( StrStrIW (path.c_str (), models [i].usb) == nullptr &&
             ( models [i].bluetooth == nullptr || StrStrIW (path.c_str (), models [i].bluetooth) == nullptr ) )
          continue;

        if (! models [i].adaptor)
          return i;

        ask = true;

        // One report that does not come is no reason to change the icons
        const int used = AdaptorInUse (path);

        if (used == 1 || (used == -1 && found.load () == i))
          return i;
      }
    }

    return none;
  }

  // On a thread of Windows'
  DWORD
  CALLBACK
  DeviceChanged (HCMNOTIFICATION, PVOID event, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA, DWORD)
  {
    if (action == CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL || action == CM_NOTIFY_ACTION_DEVICEINTERFACEREMOVAL)
      SetEvent (static_cast <HANDLE> (event));

    return ERROR_SUCCESS;
  }

  DWORD
  WINAPI
  WatchThread (LPVOID)
  {
    // Before the first look, so nothing is missed in between.  Without it, FAR looks every two seconds
    void* notification = SK_FAR_Controllers_Subscribe (change);

    std::vector <std::wstring> paths;
    bool                       list = true,  // the devices have changed, or may have
                               soon = false; // look once more, in case Windows' list was behind

    for (;;)
    {
      if (list)
        paths = SK_FAR_Controllers_Paths ();

      bool      ask = false;
      const int now = Look (paths, ask);

      if (found.exchange (now) != now)
      {
        if (now == none)
          SK_LOGi0 (L"No DualShock 4 or DualSense is connected");
        else
          SK_LOGi0 (L"%hs connected", models [now].name);
      }

      const HANDLE things [] = { stop, change };
      const DWORD  result    =
        WaitForMultipleObjects (2, things, FALSE, soon ? 1000 : (ask || notification == nullptr) ? 2000 : INFINITE);

      if (result == WAIT_OBJECT_0 || result == WAIT_FAILED)
        break;

      list = result == WAIT_OBJECT_0 + 1 || soon || notification == nullptr;
      soon = result == WAIT_OBJECT_0 + 1;
    }

    SK_FAR_Controllers_Unsubscribe (notification);

    found = unknown;

    return 0;
  }
}

// The paths of all input devices (HID) that are present
std::vector <std::wstring>
SK_FAR_Controllers_Paths (void)
{
  std::vector <std::wstring> paths;

  GUID hid = { };
  HidD_GetHidGuid (&hid);

  ULONG chars = 0;

  if (CR_SUCCESS != CM_Get_Device_Interface_List_SizeW (&chars, &hid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) || chars == 0)
    return paths;

  std::vector <wchar_t> list (chars + 1, L'\0');

  if (CR_SUCCESS != CM_Get_Device_Interface_ListW (&hid, nullptr, list.data (), chars, CM_GET_DEVICE_INTERFACE_LIST_PRESENT))
    return paths;

  for (const wchar_t* path = list.data (); *path != L'\0'; path += wcslen (path) + 1)
    paths.emplace_back (path);

  return paths;
}

// The event is set each time an input device (HID) comes or goes.  Null: Windows refused
void*
SK_FAR_Controllers_Subscribe (HANDLE event)
{
  CM_NOTIFY_FILTER filter = { };

  filter.cbSize     = sizeof (filter);
  filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;

  HidD_GetHidGuid (&filter.u.DeviceInterface.ClassGuid);

  HCMNOTIFICATION notification = nullptr;
  const CONFIGRET result       = CM_Register_Notification (&filter, event, DeviceChanged, &notification);

  if (result != CR_SUCCESS)
  {
    SK_LOGi0 (L"Windows does not tell when a controller comes or goes (error %lu): FAR has to look by itself", result);

    return nullptr;
  }

  return notification;
}

// Waits for Windows' threads that are in DeviceChanged: the event can be closed after this
void
SK_FAR_Controllers_Unsubscribe (void* subscription)
{
  if (subscription != nullptr)
    CM_Unregister_Notification (static_cast <HCMNOTIFICATION> (subscription));
}

// 1: a DualShock 4 or a DualSense is connected (and its name), 0: none, -1: not known (yet)
int
SK_FAR_Controllers_PlayStation (const char** name)
{
  const int now = found.load ();

  if (name != nullptr)
    *name = now >= 0 ? models [now].name : nullptr;

  return now == unknown ? -1 : now == none ? 0 : 1;
}

// At the end of each frame, on the render thread: look for them, or stop
void
SK_FAR_Controllers_Watch (bool on)
{
  if (thread != nullptr)
  {
    if (! on)
      SetEvent (stop);

    if (WaitForSingleObject (thread, 0) != WAIT_OBJECT_0)
      return;

    CloseHandle (thread);
    thread = nullptr;
  }

  if (on)
  {
    if (stop == nullptr)
      stop = CreateEventW (nullptr, TRUE, FALSE, nullptr);

    if (change == nullptr)
      change = CreateEventW (nullptr, FALSE, FALSE, nullptr);

    ResetEvent (stop);

    thread = SK_Thread_CreateEx (WatchThread, L"[FAR] Controllers");
  }
}

// Before a reload, and at the game's end: FAR's thread is gone
void
SK_FAR_Controllers_Shutdown (void)
{
  if (thread == nullptr)
    return;

  SetEvent            (stop);
  WaitForSingleObject (thread, 3000);
  CloseHandle         (thread);

  thread = nullptr;
}
