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
// FAR: the Special K names FAR's code uses, outside Special K.
//
//  FAR used to be built into Special K.  This header (found first on the include
//    path as <SpecialK/stdafx.h>) gives the moved code the same names, backed by
//    Special K's plug-in API (sk_api.cpp) or by FAR's own copies.  It is also what
//    Special K's ini.cpp and parameter.cpp see when FAR compiles them from the SDK.
//

#pragma once

#define SK_PLUGIN_SDK_OWN_LOG    1
#define SK_PLUGIN_SDK_OWN_FRAMES 1
#define SK_PLUGIN_SDK_OWN_CONFIG 1

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <cstdint>
#include <cstdarg>

// -- Logging: into FAR's own log, logs\FAR.log ---------------------------------

// Special K's iSK_Logger, as far as FAR uses it: dll_log goes to FAR's log (Special K's
//   while that is not open); SK_CreateLog opens another file of FAR's own
struct iSK_Logger
{
  virtual ~iSK_Logger (void) = default;

  virtual void Log   (const wchar_t* fmt, ...);
  virtual void LogEx (bool timestamp, const wchar_t* fmt, ...);
  virtual void LogV  (bool timestamp, const wchar_t* fmt, va_list args) = 0;
};

extern iSK_Logger* dll_log;

iSK_Logger* __stdcall SK_CreateLog (const wchar_t* wszName);

void SK_PlugIn_OpenLog  (bool reload); // FAR's start: logs\FAR.log (a reload goes on at its end)
void SK_PlugIn_CloseLog (void);        // FAR's shutdown: later lines go to Special K's log

int  SK_PlugIn_LogLevel (void); // Special K's config.system.log_level
void SK_PlugIn_AssertFailed (const wchar_t* expr, const wchar_t* file, int line);

#define SK_ARGS(...)            __VA_ARGS__
#define SK_STRIP_PARENTHESIS(X) X
#define SK_VARIADIC(X)          SK_STRIP_PARENTHESIS( SK_ARGS X )

#define SK_LOG(expr,level,source) do {   \
  if (SK_PlugIn_LogLevel () >= (level))  \
    dll_log->Log (L"[" source L"] "      \
          SK_VARIADIC (expr));           \
} while (0)

#define SK_LOG0(expr,src) SK_LOG(expr,0,src)
#define SK_LOG1(expr,src) SK_LOG(expr,1,src)
#define SK_LOG2(expr,src) SK_LOG(expr,2,src)
#define SK_LOG3(expr,src) SK_LOG(expr,3,src)
#define SK_LOG4(expr,src) SK_LOG(expr,4,src)

#define SK_LOGN(lvl,src,...) SK_LOG ((__VA_ARGS__),lvl,src)
#define SK_LOGs0(src,   ...) SK_LOGN( 0,src,__VA_ARGS__  )
#define SK_LOGs1(src,   ...) SK_LOGN( 1,src,__VA_ARGS__  )
#define SK_LOGs2(src,   ...) SK_LOGN( 2,src,__VA_ARGS__  )

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"   FAR    "
#endif

#define SK_LOGn(lvl,    ...) SK_LOG ((__VA_ARGS__),lvl,__SK_SUBSYSTEM__)
#define SK_LOGi0(       ...) SK_LOGn(0,     __VA_ARGS__  )
#define SK_LOGi1(       ...) SK_LOGn(1,     __VA_ARGS__  )
#define SK_LOGi2(       ...) SK_LOGn(2,     __VA_ARGS__  )

#define SK_ReleaseAssert(expr) do { if (! (expr))                                \
  SK_PlugIn_AssertFailed (L#expr, __FILEW__, __LINE__); } while (0)

// -- Frames: Special K's counter, through the plug-in API --------------------

uint64_t SK_GetFramesDrawn (void);

// -- Special K's INI code, from the SDK --------------------------------------

#include <../sdk/ini/compat/SpecialK/stdafx.h>

#include <SpecialK/plugin_api.h>

// -- What Special K's precompiled header brought in for FAR's code ----------

#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <Xinput.h>
#include <dinput.h>
#include <DirectXMath.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <cmath>
#include <deque>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <queue>
#include <span>
#include <string_view>
#include <unordered_set>

#include <imgui/imgui.h>
#include <sk_imgui_shim.h>

#include <../depends/include/glm/glm.hpp>

#include "../far_com.h"
#include "../../sk_api.h"
