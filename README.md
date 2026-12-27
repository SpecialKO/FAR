# FAR (Fix Automata Rendering)

FAR is a Special K plug-in for NieR:Automata: resolution, lighting, shadow, HDR,
frame-rate and input fixes, plus development tools.

It is built as `FAR64.dll` and runs inside Special K through Special K's plug-in
API (`sdk/include/SpecialK/plugin_api.h` in the Special K repository).

## Building

```
git submodule update --init
msbuild FAR.sln -p:Configuration=Release -p:Platform=x64
```

`external/SpecialK` is Special K's source; FAR uses its `sdk` folder and compiles
Special K's `ini.cpp` and `parameter.cpp` from it. To build against another
Special K checkout, pass `-p:SpecialKDir=<path to it, ending in \>`.

## Installing it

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

## Releases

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

## License

FAR's source code is licensed under the MIT License; Special K's code that it
builds in is under the GNU General Public License, version 3 or later, and so is
`FAR64.dll` as a whole. See [LICENSE](LICENSE) and
[LICENSE.GPL-3.0](LICENSE.GPL-3.0).

The PlayStation button pictures in `buttons` are by Spodi, from
[DualShock4 (DS4 or PS4) Buttons](https://www.nexusmods.com/nierautomata/mods/174)
on Nexus Mods, and are used under that page's own terms: see
[PlayStationButtons.txt](buttons/PlayStationButtons.txt).
