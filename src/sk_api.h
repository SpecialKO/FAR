//
// FAR: Special K's functions under their own names, through the plug-in API.
//
//  Included by <SpecialK/stdafx.h> (src/sk); everything here calls through the
//    table Special K gave FAR in SKPlugIn_InitEx, or is FAR's own copy of a small
//    Special K helper.
//

#pragma once

#include <SpecialK/plugin_api.h>

#include <string>

// The table Special K gave FAR, and FAR's own module
extern const SK_PlugInAPI* SK_PlugIn_API;
extern HMODULE             SK_PlugIn_Self;

// FAR has Special K's table (from SKPlugIn_InitEx until shutdown)
#define SK_PLUGIN_READY (SK_PlugIn_API != nullptr)

// -- Paths -------------------------------------------------------------------

const wchar_t* SK_GetConfigPath   (void); // the game's Special K profile, ending in '\'
const wchar_t* SK_GetHostPath     (void); // the game's folder
std::wstring&  SK_GetDocumentsDir (void);
