# FAR v2 (Fix Automata Rendering)

FAR v2 is a [Special K](https://github.com/SpecialKO/SpecialK) plug-in for NieR:Automata.
It unlocks the frame rate, improves the graphics and controls, and fixes bugs of the game.

## Features

- **Unlocked frame rate:** no 60 FPS cap, and everything still works as it does at 60 FPS.
  FAR corrects over 800 places where the game counts frames, some of which could leave you
  stuck.
- **Performance:** higher frame rates, fewer stutters and faster loading screens.
- **Graphics:** sharper, steadier shadows, volumetric lighting, bloom and ambient occlusion,
  and more detail in the distance, with presets up to Ultra.
- **HDR:** uncrops the native HDR of the game, allowing it to reach proper highlights.
- **Movies:** H.264 and VP9 replacements up to 4K, HDR highlights, and NVIDIA RTX Video.
- **Keyboard and mouse:** a direct mouse camera, better aiming, and keys of their own for
  Dodge and more.
- **Controllers:** PlayStation button icons, and optionally the Pod's voice from the speaker
  of your DualSense or DualShock 4.
- **Subtitles:** no longer out of sync, and with a background.
- **Difficulty:** optional rebalanced Hard and Very Hard, and an Iron Mode.
- **Bug fixes** for the original game, such as the Bunker's camera losing you.
- **Tools:** a performance overlay, a movie player and debug tools.

Most of it is on from the start. The settings are in Special K's control panel, under
NieR:Automata™.

## Supported versions of the game

| Version | Support |
|---|---|
| Steam, current (2026) | Everything |
| Microsoft Store, current (2026) | Nearly the same; most testing is done on Steam |
| Steam, July 2021 | Most of it |
| Steam, 2017 | The basics: no 60 FPS cap, but without the speed corrections; high-resolution movies, button icons and a few graphics options |

## Installing

1. Install a Special K with support for plug-ins. For now, that is
   [Frosted K](https://github.com/Aemony/SpecialK/releases/latest), an unofficial build. Some
   features need a recent one; the control panel says which are missing.
2. Download `FAR.skplugin` from the [latest release](https://github.com/SpecialKO/FAR/releases/latest)
   and put it into the game's folder, next to `NieRAutomata.exe`.
3. Start the game, and agree when Special K asks whether to install FAR.

`Ctrl + Shift + Backspace` opens the control panel, or `Select + Start` on a gamepad. Special K
updates FAR by itself from then on.

## For developers

### Building

```
git submodule update --init
msbuild FAR.sln -p:Configuration=Release -p:Platform=x64
```

`external/SpecialK` is Special K's source; FAR uses its `sdk` folder and compiles
Special K's `ini.cpp` and `parameter.cpp` from it. To build against another
Special K checkout, pass `-p:SpecialKDir=<path to it, ending in \>`.

### Installing a build

The build folder (`build\Release`) holds `FAR64.dll`, its PDB, `plugin.json` and the
PlayStation button pictures (`PlayStation*`), which is all a Special K plug-in
folder needs. Either:

- copy those files to `PlugIns\FAR\` in NieR:Automata's Special K config folder
  (`Profiles\NieRAutomata™\` under Special K, or the game folder with a local
  install), or
- for development, list the build folder in NieR:Automata's `SpecialK.ini`:

```
[PlugIns]
DevFolders=<path to FAR>\build\Release
ReloadOnRebuild=true
```

  With `ReloadOnRebuild` (also a checkbox under Development Folders in the
  control panel) a rebuild swaps FAR in while the game runs; without it, use
  FAR's Reload button or the console command `PlugIn.Reload FAR`. A reloaded FAR
  skips what only matters while the game starts (the startup window, the
  keyboard layout default).

FAR then shows in Special K's control panel under Plug-Ins. It needs a Special K
build with the plug-in manager and plug-in API 1.0 or newer.

### Releases

Pushing a version tag (`v0.10.4`, or `v0.10.4-test` for a pre-release) runs
`.github/workflows/release.yml`: it builds FAR, packs `FAR.skplugin` (signed
with the `FAR_SIGNING_KEY` secret) with `tools\package.ps1`, writes the
`version.ini` Special K's updater reads, and publishes both as a GitHub release.

- The signing key is made once with `tools\new-signing-key.ps1`, which puts its
  public half into `plugin.json`; see the script's help for storing the secret.
- `fingerprints.txt` lists the game executables FAR works with
  (`tools\fingerprint.ps1` prints them). After a game update whose executable is
  not listed, Special K checks for a FAR update before it starts FAR.
- Special K reads `releases/latest/download/version.ini`, which skips
  pre-releases; to test one, point an installed copy's `plugin.json` at the
  tag's own `version.ini`.

## Credits

- Merle, for playing through the whole game and reporting all sorts of odd issues throughout.
- Spodi, for their DualShock 4 button mod.
- emoose, for their LodMod mod.
- Kaldaien, for developing the original FAR mod.
- The original FAR contributors: DrDaxxy, Durante, Francesco149, Idk31, Smithfield, emoose, Lilium, and GitHub contributors.

## License

FAR's source code is licensed under the MIT License; Special K's code that it
builds in is under the GNU General Public License, version 3 or later, and so is
`FAR64.dll` as a whole. See [LICENSE](LICENSE) and
[LICENSE.GPL-3.0](LICENSE.GPL-3.0).

The PlayStation button pictures in `buttons` are by Spodi, from
[DualShock4 (DS4 or PS4) Buttons](https://www.nexusmods.com/nierautomata/mods/174)
on Nexus Mods, and are used under that page's own terms: see
[PlayStationButtons.txt](buttons/PlayStationButtons.txt).
