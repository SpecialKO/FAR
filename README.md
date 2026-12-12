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

## Loading it

Until Special K's plug-in manager lands, add an import to the game's
`SpecialK.ini`:

```
[Import.FAR]
Architecture=x64
Role=PlugIn
When=PlugIn
Filename=<path to>\FAR64.dll
```

FAR needs a Special K build with plug-in API 1.0 or newer.
