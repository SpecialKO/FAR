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
// Button Icons: PlayStation ones in the button prompts, and for the controller in the options menu, for
//   those who play with a DualShock 4 or a DualSense
//
//   The PC version only has icons for an Xbox controller.  They are in two textures: the sheet with
//     every icon of the prompts, which stays loaded, and the picture of the controller in the options
//       menu, which comes and goes with that menu.  Both have no mips and come with their data, so FAR
//         knows them by that data when the game creates them, whatever build it is.
//
//   On its own, FAR goes by the controller that was used last: Special K knows, and tells when that
//     changes (an older one does not: Xbox icons then).  The option can also keep the one or the other.
//
//   With PlayStation icons, the game's texture is created with other pictures: those Spodi made for the
//     2021+ versions, which are files next to FAR64.dll (see buttons/PlayStationButtons.txt), used as
//       they are.  The 2017 version has its icons in other places, at half the size: there, and without
//         the files, FAR draws its own over the Xbox ones (button_art.cpp).
//
//   The game's own data stays with the texture, as private data, so the icons can change while the game
//     runs: at the end of a frame FAR puts the one or the other in the texture.  Special K's texture
//       cache forgets a texture when that happens, so the game does not get one with the wrong icons
//         later.
//
//   A texture that is not the game's own (a mod's, put in by Special K with another size) is left alone.
//
//   FAR.ButtonIcons ([FAR.UI] ButtonIcons): 0 by the controller (default), 1 Xbox, 2 PlayStation.
//
//   FAR.Debug buttonicons: the controller found, the textures seen, and what they show.
//

#include <SpecialK/stdafx.h>

#include "game.h"
#include "button_art.h"

#ifndef __SK_SUBSYSTEM__
#define __SK_SUBSYSTEM__ L"FAR Button Icons"
#endif

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <vector>

extern SK_LazyGlobal <sk::ParameterFactory> far_factory;
extern iSK_INI*                             far_prefs;

int __FAR_ButtonIcons = 0; // FAR.ButtonIcons

namespace
{
  sk::ParameterInt* ini_mode = nullptr;

  constexpr int mode_controller  = 0, // by the controller that was used last
                mode_xbox        = 1,
                mode_playstation = 2;

  bool                       look = true; // render thread: the controllers may have changed
  std::atomic <const char *> in_use;      // the controller used last: its name, or null without one
  std::atomic <bool>         playstation; // it is a DualShock 4, a DualSense or one like them

  // Which one is used now?  True if that is another one than before
  bool
  Look (void)
  {
    const char* name = nullptr;
    bool        ps   = false;

    for (const auto& it : SK_PlugIn_GetControllers ())
    {
      if (it.active != 0)
      {
        name = SK_PlugIn_ControllerName (it);
        ps   = it.family == SK_CONTROLLER_PLAYSTATION && it.model != SK_CONTROLLER_DUALSHOCK3;
      }
    }

    playstation = ps;

    return in_use.exchange (name) != name;
  }

  // PlayStation icons?
  bool
  Wanted (void)
  {
    switch (__FAR_ButtonIcons)
    {
      case mode_xbox:        return false;
      case mode_playstation: return true;
      default:               return playstation;
    }
  }

  // The pictures, by what the game loads
  struct known_s
  {
    far_button_picture_e which;
    UINT                 width, height;
    uint64_t             hash;
  };

  constexpr known_s known_pictures [] = {
    { far_button_picture_e::prompts_2021,     512, 1024, 0xCBF038ABF4050C00ULL },
    { far_button_picture_e::controller_2021, 1024, 1024, 0x50E19F4CA93B409CULL },
    { far_button_picture_e::controller_2021, 1024, 1024, 0xC50A154CEB993AD3ULL }, // Chinese and Korean: less see-through
    { far_button_picture_e::prompts_2017,     256,  512, 0xC98C62E759D9BD7FULL },
    { far_button_picture_e::controller_2017,  512,  512, 0x06531BDE542A160AULL }
  };

  enum class icons_e : uint32_t
  {
    game,  // the Xbox ones
    spodi, // from the files
    drawn  // by FAR
  };

  // What goes with a texture, as its private data: the game's blocks, and this
  struct tag_s
  {
    far_button_picture_e which = far_button_picture_e::none;
    icons_e              icons = icons_e::game; // what it shows now
  };

  // {8A1F2C54-6D0B-4E0B-9B8E-0E6C7F3B52A1}, ...A2
  constexpr GUID guid_tag    = { 0x8a1f2c54, 0x6d0b, 0x4e0b, { 0x9b, 0x8e, 0x0e, 0x6c, 0x7f, 0x3b, 0x52, 0xa1 } };
  constexpr GUID guid_blocks = { 0x8a1f2c54, 0x6d0b, 0x4e0b, { 0x9b, 0x8e, 0x0e, 0x6c, 0x7f, 0x3b, 0x52, 0xa2 } };

  // The game's textures; on the device under these for the next copy of FAR (a reload)
  struct slot_s
  {
    const char*                name;
    GUID                       guid;
    SK_ComPtr <ID3D11Texture2D> texture;
  };

  struct
  {
    std::mutex lock;

    slot_s     slots [2] = {
      { "the button prompts",          { 0x8a1f2c54, 0x6d0b, 0x4e0b, { 0x9b, 0x8e, 0x0e, 0x6c, 0x7f, 0x3b, 0x52, 0xb1 } } },
      { "the options menu's controller", { 0x8a1f2c54, 0x6d0b, 0x4e0b, { 0x9b, 0x8e, 0x0e, 0x6c, 0x7f, 0x3b, 0x52, 0xb2 } } }
    };

    bool       taken = false; // what the last copy of FAR left on the device
    int        shown = -1;    // the icons in all of them: 1 PlayStation, 0 Xbox, -1 to be looked at
  } pictures;

  slot_s&
  SlotOf (far_button_picture_e which)
  {
    return pictures.slots [which == far_button_picture_e::prompts_2021 ||
                           which == far_button_picture_e::prompts_2017 ? 0 : 1];
  }

  constexpr UINT
  RowPitch (UINT width)
  {
    return width / 4 * 16; // BC3
  }

  uint64_t
  Hash (const D3D11_SUBRESOURCE_DATA& data, UINT width, UINT height)
  {
    uint64_t hash = 0xCBF29CE484222325ULL;

    for (UINT row = 0; row < height / 4; ++row)
    {
      const auto* words = reinterpret_cast <const uint64_t *> (static_cast <const uint8_t *> (data.pSysMem) +
                                                               static_cast <size_t> (row) * data.SysMemPitch);

      for (UINT i = 0; i < RowPitch (width) / sizeof (uint64_t); ++i)
      {
        hash  = (hash ^ words [i]) * 0x100000001B3ULL;
        hash ^=  hash >> 32;
      }
    }

    return hash;
  }

  // Which picture the game is about to create, if any
  far_button_picture_e
  Recognize (const D3D11_TEXTURE2D_DESC* desc, const D3D11_SUBRESOURCE_DATA* data)
  {
    if ( desc == nullptr || data == nullptr || data->pSysMem == nullptr || desc->MipLevels != 1 || desc->ArraySize != 1 ||
           ( desc->Format != DXGI_FORMAT_BC3_UNORM && desc->Format != DXGI_FORMAT_BC3_UNORM_SRGB &&
             desc->Format != DXGI_FORMAT_BC3_TYPELESS ) || data->SysMemPitch < RowPitch (desc->Width) )
      return far_button_picture_e::none;

    uint64_t hash = 0;

    for (const auto& it : known_pictures)
    {
      if (desc->Width != it.width || desc->Height != it.height)
        continue;

      if (hash == 0)
          hash = Hash (*data, it.width, it.height);

      if (hash == it.hash)
        return it.which;
    }

    return far_button_picture_e::none;
  }

  // Spodi's picture, if there is one and it fits: its blocks in place of the game's
  bool
  Load (far_button_picture_e which, UINT width, UINT height, std::vector <uint8_t>& blocks)
  {
    const wchar_t* name = which == far_button_picture_e::prompts_2021    ? L"PlayStationPrompts.dds"    :
                          which == far_button_picture_e::controller_2021 ? L"PlayStationController.dds" : nullptr;

    if (name == nullptr || *SK_GetPlugInPath () == L'\0')
      return false;

    constexpr size_t dds_header = 128;

    std::ifstream         file (std::filesystem::path (SK_GetPlugInPath ()) / name, std::ios::binary);
    std::vector <uint8_t> dds  (dds_header + blocks.size () + 1); // one more: a longer file shows

    file.read (reinterpret_cast <char *> (dds.data ()), static_cast <std::streamsize> (dds.size ()));

    auto Number = [&](size_t at)
    {
      uint32_t number;
      memcpy (&number, dds.data () + at, sizeof (number));

      return number;
    };

    // Any other size or format would not go into the game's texture
    if ( static_cast <size_t> (file.gcount ()) != dds_header + blocks.size () || memcmp (dds.data (), "DDS ", 4) != 0 ||
           Number (12) != height || Number (16) != width || memcmp (dds.data () + 84, "DXT5", 4) != 0 )
    {
      SK_LOGi0 (L"No %ws of %ux%u, DXT5, without mips: FAR draws the icons itself", name, width, height);

      return false;
    }

    memcpy (blocks.data (), dds.data () + dds_header, blocks.size ());

    return true;
  }

  // The game's blocks in, those with PlayStation icons out
  icons_e
  PlayStation (far_button_picture_e which, UINT width, UINT height, std::vector <uint8_t>& blocks)
  {
    if (Load (which, width, height, blocks))
      return icons_e::spodi;

    SK_FAR_ButtonArt_Draw (which, blocks.data ());

    return icons_e::drawn;
  }

  // Puts the one or the other set of icons in the texture (render thread)
  void
  Show (ID3D11Texture2D* texture, bool playstation)
  {
    tag_s tag;
    UINT  size = sizeof (tag);

    if (FAILED (texture->GetPrivateData (guid_tag, &size, &tag)) || size != sizeof (tag) ||
        (tag.icons != icons_e::game) == playstation)
      return;

    D3D11_TEXTURE2D_DESC desc;
    texture->GetDesc   (&desc);

    std::vector <uint8_t> blocks (static_cast <size_t> (RowPitch (desc.Width)) * (desc.Height / 4));

    size = static_cast <UINT> (blocks.size ());

    if (FAILED (texture->GetPrivateData (guid_blocks, &size, blocks.data ())) || size != blocks.size ())
      return;

    tag.icons = playstation ? PlayStation (tag.which, desc.Width, desc.Height, blocks) : icons_e::game;

    SK_ComPtr <ID3D11Device>        pDev;
    SK_ComPtr <ID3D11DeviceContext> pDevCtx;

    texture->GetDevice (&pDev.p);

    if (pDev.p != nullptr)
      pDev->GetImmediateContext (&pDevCtx.p);

    if (pDevCtx.p == nullptr)
      return;

    pDevCtx->UpdateSubresource (texture, 0, nullptr, blocks.data (), RowPitch (desc.Width), 0);

    texture->SetPrivateData (guid_tag, sizeof (tag), &tag);
  }
}

void
SK_FAR_ButtonIcons_Init (void)
{
  ini_mode =
    dynamic_cast <sk::ParameterInt *> (far_factory->create_parameter <int> (L"Icons in the Button Prompts (0: by the Controller, 1: Xbox, 2: PlayStation)"));

  ini_mode->register_to_ini (far_prefs, L"FAR.UI", L"ButtonIcons");

  if (! ini_mode->load  (__FAR_ButtonIcons))
        ini_mode->store (__FAR_ButtonIcons);
}

// The game creates a texture (any thread).  True: it is one of the pictures, and created here
bool
SK_FAR_ButtonIcons_CreateTexture ( ID3D11Device*                 pDev,
                                   const D3D11_TEXTURE2D_DESC*   pDesc,
                                   const D3D11_SUBRESOURCE_DATA* pInitialData,
                                   ID3D11Texture2D**             ppTexture2D,
                                   HRESULT*                      pResult )
{
  const auto which = Recognize (pDesc, pInitialData);

  if (which == far_button_picture_e::none || ppTexture2D == nullptr)
    return false;

  const UINT            pitch = RowPitch (pDesc->Width);
  std::vector <uint8_t> game (static_cast <size_t> (pitch) * (pDesc->Height / 4));

  for (UINT row = 0; row < pDesc->Height / 4; ++row)
    memcpy ( game.data () + static_cast <size_t> (row) * pitch,
               static_cast <const uint8_t *> (pInitialData->pSysMem) + static_cast <size_t> (row) * pInitialData->SysMemPitch, pitch );

  tag_s tag;

  tag.which = which;

  std::vector <uint8_t>  icons;
  D3D11_SUBRESOURCE_DATA data = *pInitialData;

  if (Wanted ())
  {
    icons     = game;
    tag.icons = PlayStation (which, pDesc->Width, pDesc->Height, icons);

    data.pSysMem     = icons.data ();
    data.SysMemPitch = pitch;
  }

  // So it can change later
  D3D11_TEXTURE2D_DESC desc = *pDesc;

  if (desc.Usage == D3D11_USAGE_IMMUTABLE)
      desc.Usage  = D3D11_USAGE_DEFAULT;

  *pResult = _D3D11Dev_CreateTexture2D_Original (pDev, &desc, &data, ppTexture2D);

  if (FAILED (*pResult) || *ppTexture2D == nullptr)
    return true;

  D3D11_TEXTURE2D_DESC made;
  (*ppTexture2D)->GetDesc (&made);

  auto& slot = SlotOf (which);

  if (made.Width != desc.Width || made.Height != desc.Height || made.Usage != D3D11_USAGE_DEFAULT)
  {
    SK_LOGi0 (L"The texture of %hs is not the game's own (%lux%lu instead of %lux%lu): left alone", slot.name,
                made.Width, made.Height, desc.Width, desc.Height);

    return true;
  }

  (*ppTexture2D)->SetPrivateData (guid_blocks, static_cast <UINT> (game.size ()), game.data ());
  (*ppTexture2D)->SetPrivateData (guid_tag,    sizeof (tag),                      &tag);

  std::scoped_lock <std::mutex> guard (pictures.lock);

  slot.texture   = *ppTexture2D;
  pictures.shown = -1; // the answer may have changed since

  return true;
}

// At the end of each frame, on the render thread
void
SK_FAR_ButtonIcons_EndFrame (void)
{
  if (std::exchange (look, false) && Look ())
  {
    const char* name = in_use.load ();

    SK_LOGi0 (L"Controller in use: %hs", name != nullptr ? name : "none");
  }

  std::scoped_lock <std::mutex> guard (pictures.lock);

  // The textures the last copy of FAR knew
  if (! pictures.taken)
  {
    SK_ComQIPtr <ID3D11Device> pDev (SK_GetCurrentRenderBackend ().device);

    if (pDev.p == nullptr)
      return;

    for (auto& slot : pictures.slots)
    {
      UINT size = sizeof (void *);

      SK_ComPtr <ID3D11Texture2D> left;

      if (SUCCEEDED (pDev->GetPrivateData (slot.guid, &size, &left.p)) && left.p != nullptr)
      {
        if (slot.texture.p == nullptr)
            slot.texture = left;

        pDev->SetPrivateData (slot.guid, 0, nullptr);
      }
    }

    pictures.taken = true;
  }

  const int wanted = Wanted () ? 1 : 0;

  if (wanted == pictures.shown)
    return;

  pictures.shown = wanted;

  for (auto& slot : pictures.slots)
  {
    if (slot.texture.p != nullptr)
      Show (slot.texture.p, wanted == 1);
  }
}

// On the render thread: Special K tells that a controller has come, gone or changed, or another one is used
void
SK_FAR_ButtonIcons_ControllersChanged (void)
{
  look = true;
}

// Unloading: the next copy of FAR (a reload) finds the textures on the device
void
SK_FAR_ButtonIcons_Shutdown (bool exit)
{
  std::scoped_lock <std::mutex> guard (pictures.lock);

  for (auto& slot : pictures.slots)
  {
    if (slot.texture.p == nullptr)
      continue;

    SK_ComPtr <ID3D11Device> pDev;

    if (! exit)
      slot.texture->GetDevice (&pDev.p);

    if (pDev.p != nullptr)
      pDev->SetPrivateDataInterface (slot.guid, slot.texture.p);

    slot.texture.Release ();
  }
}

// FAR.Debug buttonicons
std::string
SK_FAR_ButtonIcons_Status (void)
{
  const char* name = in_use.load ();

  std::string result =
    __FAR_ButtonIcons == mode_xbox        ? "Button Icons: Xbox"        :
    __FAR_ButtonIcons == mode_playstation ? "Button Icons: PlayStation" :
      std::format ( "Button Icons: by the controller, {}", name != nullptr               ? name :
                                                           SK_PlugIn_HasControllers () ? "none connected"
                                                                                       : "which needs a newer Special K" );

  std::scoped_lock <std::mutex> guard (pictures.lock);

  for (const auto& slot : pictures.slots)
  {
    tag_s tag;
    UINT  size = sizeof (tag);

    if (slot.texture.p == nullptr || FAILED (slot.texture->GetPrivateData (guid_tag, &size, &tag)))
    {
      result += std::format ("\n  {}: not loaded so far", slot.name);
      continue;
    }

    D3D11_TEXTURE2D_DESC    desc;
    slot.texture->GetDesc (&desc);

    result += std::format ( "\n  {}: {}x{} at {:x}, shows {} icons", slot.name, desc.Width, desc.Height,
                              reinterpret_cast <uintptr_t> (slot.texture.p), tag.icons == icons_e::game  ? "the game's Xbox"     :
                                                                             tag.icons == icons_e::spodi ? "Spodi's PlayStation" :
                                                                                                           "FAR's PlayStation" );
  }

  return result;
}

// The Controller section of FAR's control panel; true if a setting changed
bool
SK_FAR_ButtonIcons_DrawSettings (void)
{
  if (! ImGui::CollapsingHeader ("Controller", ImGuiTreeNodeFlags_DefaultOpen))
    return false;

  bool changed = false;

  ImGui::TreePush ("");

  int mode = std::clamp (__FAR_ButtonIcons, mode_controller, mode_playstation);

  if (ImGui::Combo ("Button Icons", &mode, "By the Controller\0"
                                           "Xbox\0"
                                           "PlayStation\0\0", 3))
  {
    changed           = true;
    __FAR_ButtonIcons = mode;

    ini_mode->store (__FAR_ButtonIcons);
  }

  if (ImGui::IsItemHovered ())
    SK_FAR_SetTooltip ( "The buttons the prompts and the options menu's controller show. By the Controller: PlayStation "
                        "buttons while the controller you used last is a DualShock 4 or DualSense, by cable, Bluetooth "
                        "or Sony's wireless adaptor, and Xbox buttons otherwise.\n\n"
                        "This only changes the pictures, not which controllers work.\n\n"
                        "PlayStation pictures by Spodi (\"DualShock4 Buttons\" on Nexus Mods); FAR draws its own in the 2017 version." );

  if (mode == mode_controller)
  {
    if (! SK_PlugIn_HasControllers ())
      ImGui::TextDisabled ("Needs a newer version of Special K");
    else if (const char* name = in_use.load (); name != nullptr)
      ImGui::TextDisabled ("In use: %s", name);
    else
      ImGui::TextDisabled ("No controller is connected");
  }

  ImGui::TreePop ();

  return changed;
}
