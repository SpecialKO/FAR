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

The build folder (`build\Release`) holds `FAR64.dll`, its PDB and `plugin.json`,
which is all a Special K plug-in folder needs. Either:

- copy those files to `PlugIns\FAR\` in NieR:Automata's Special K config folder
  (`Profiles\NieRAutomata™\` under Special K, or the game folder with a local
  install), or
- for development, list the build folder in NieR:Automata's `SpecialK.ini`, so a
  rebuild is picked up at the next start:

```
[PlugIns]
DevFolders=<path to FAR>\build\Release
```

FAR then shows in Special K's control panel under Plug-Ins. It needs a Special K
build with the plug-in manager and plug-in API 1.0 or newer.
