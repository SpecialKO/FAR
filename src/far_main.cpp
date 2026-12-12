//
// FAR (Fix Automata Rendering): Special K plug-in entry points
//

#include <SpecialK/stdafx.h>
#include <sk_imgui_shim.h>

#include "far_version.h"

namespace
{
  iSK_INI*                              far_ini     = nullptr;
  std::wstring                          far_ini_path;
  SK_LazyGlobal <sk::ParameterFactory>  far_params;
  sk::ParameterInt*                     load_count  = nullptr;

  bool init (uint32_t flags)
  {
    SK_PlugIn_API->set_plugin_name (L"Special K Plug-In :: (" FAR_VERSION_STR L")");

    uint32_t missing = 0;
    const bool imgui_ok =
      SK_ImGuiShim_Init (SK_PlugIn_API, &missing);

    far_ini_path = std::wstring (SK_GetConfigPath ()) + L"FAR.ini";
    far_ini      = SK_CreateINI (far_ini_path.c_str ());

    load_count = dynamic_cast <sk::ParameterInt *> (
      far_params->create_parameter <int> (L"Times FAR has loaded")
    );
    load_count->register_to_ini (far_ini, L"FAR.PlugIn", L"LoadCount");
    static_cast <sk::iParameter *> (load_count)->load ();
    load_count->store           (load_count->get_value () + 1);
    far_ini->write              ();

    dll_log->Log ( L"[ FAR ] " FAR_VERSION_STR L" loaded (flags %u), ImGui %ws (%u missing), "
                   L"FAR.ini LoadCount = %d", flags, imgui_ok ? L"ready" : L"off", missing,
                     load_count->get_value () );

    return true;
  }

  void shutdown (SK_UnloadReason reason)
  {
    dll_log->Log (L"[ FAR ] Shutdown (reason %d)", reason);

    if (far_ini != nullptr)
      far_ini->write ();
  }
}

extern "C"
{
  __declspec (dllexport) BOOL SK_PLUGIN_CALL
  SKPlugIn_InitEx (HMODULE, const SK_PlugInAPI* api, uint32_t flags)
  {
    if (api == nullptr || api->major != SK_PLUGIN_API_MAJOR)
      return FALSE;

    SK_PlugIn_API = api;

    return init (flags) ? TRUE : FALSE;
  }

  __declspec (dllexport) BOOL SK_PLUGIN_CALL
  SKPlugIn_ShutdownEx (SK_UnloadReason reason)
  {
    if (SK_PlugIn_API != nullptr)
      shutdown (reason);

    return TRUE;
  }

  // Older Special K: no API table passed in, so ask for it
  __declspec (dllexport) BOOL WINAPI
  SKPlugIn_Init (HMODULE hSpecialK)
  {
    auto SKX_GetPlugInAPI =
      reinterpret_cast <SKX_GetPlugInAPI_pfn> (GetProcAddress (hSpecialK, "SKX_GetPlugInAPI"));

    if (SKX_GetPlugInAPI == nullptr)
      return FALSE; // Too old for FAR

    return SKPlugIn_InitEx (hSpecialK, SKX_GetPlugInAPI (SK_PLUGIN_API_MAJOR, SK_PLUGIN_API_MINOR), SK_PLUGIN_INIT_BOOT);
  }

  __declspec (dllexport) BOOL WINAPI
  SKPlugIn_Shutdown (LPVOID)
  {
    return SKPlugIn_ShutdownEx (SK_UNLOAD_EXIT);
  }
}

BOOL
APIENTRY
DllMain (HMODULE hModule, DWORD dwReason, LPVOID)
{
  if (dwReason == DLL_PROCESS_ATTACH)
  {
    SK_PlugIn_Self = hModule;
    DisableThreadLibraryCalls (hModule);
  }

  return TRUE;
}
