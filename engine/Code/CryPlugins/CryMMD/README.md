# CryMMD - MikuMikuDance import and playback for CRYENGINE 5.7.1

CryMMD lets the CRYENGINE 5.7.1 Sandbox import MikuMikuDance (MMD) content directly and play it in the
editor viewport (no game mode needed), in game mode and in the launcher.

- **Models** (`.pmx` 2.0 / 2.1, legacy `.pmd`) become engine character assets: `.chr`, `.skin`, `.cdf`,
  `.mtl`, `.chrparams` and BC7 `.dds` textures, each with its `.cryasset` sidecar. A stage model becomes one
  static `.cgf`.
- **Dances** (`.vmd`) and **poses** (`.vpd`) are baked against one imported model into a lossless `.caf`
  (MMD's append, IK and update order resolved, morph weights included).
- **Camera** and **light** motions (`.vmd`) become `.mmdcam` / `.mmdlight` assets; **music** (mp3, wav, m4a,
  flac, wma) becomes an MMD Music asset.
- **Secondary motion** (hair, skirts, capes, ropes, breasts) runs at runtime on the engine's own simulators
  (CryAnimation pendulums and pendulum rows, VCloth, CryPhysics ropes). No third-party physics library.
- **Look**: optional MMD-style shaders - MmdFlat (the texture colour on screen) and MmdShade (toon shading
  with a shade colour derived from the texture) - with MMD-style outlines, plus the MMD Toon Light component.
- **Tools**: the MMD Tool pane (playback, assignment, parts, props, group dances, recording to video,
  physics parameters), the MMD Material pane (one character's look in one place), and importers hooked into
  the Asset Browser.

The converter writes compiled engine files itself. The Resource Compiler (`rc.exe`) is not used and not
changed.

## Components

| Part | Source | Output |
|---|---|---|
| Runtime plugin | `Code/CryPlugins/CryMMD/Module`, `Interface` | `bin/win_x64/CryMMD.dll` (MMD Model and MMD Toon Light components, playback, console commands) |
| Editor plugin | `Code/Sandbox/Plugins/EditorMMD` | `bin/win_x64/EditorPlugins/EditorMMD.dll` (importers, asset types, MMD Tool and MMD Material panes) |
| Converter | `Code/CryPlugins/CryMMD/Core` (MmdCore library), `Conv` | `mmdconv.exe` (command line; the editor runs it for every import) |
| Shaders | `Engine/Shaders/HWScripts/CryFX/Mmd*.cfx`, `Mmd*.cfi`, `Engine/Shaders/Mmd*.ext` | MmdFlat, MmdShade, outlines |

## Requirements

- The CRYENGINE 5.7.1 source tree this plugin ships with (the plugins call engine interfaces added in this
  tree; they do not load into a stock 5.7.1 build).
- Visual Studio 2022 (x64).
- Windows 10 or later: music playback and video recording use Media Foundation and XAudio2 2.9.
- `Code/SDKs` present (the converter compiles the engine's MikkTSpace and squish-ccr sources in place).

## Build

### Engine solution

The engine solution builds `CryMMD.dll`, `EditorMMD.dll` (only when Sandbox is built) and the converter
`mmdconv.exe`, which lands in `bin/win_x64/` next to the editor. The CMake option `PLUGIN_CRYMMD` (default
`ON`, in the cmake-gui list next to the other `PLUGIN_*` switches) controls all of them: configure the engine
as usual, and add `-DPLUGIN_CRYMMD=OFF` to leave the plugins and the converter out of the build. The
engine-side changes (renderer, CryAnimation, 3DEngine), the Mmd shaders and the `mmd_*` renderer console
variables stay in the engine either way; without the plugins nothing uses them.

Use the CMake that ships with the engine (`Tools/CMake/Win32/bin/cmake.exe`, 3.22); newer system CMake
versions fail on this engine's scripts. Build the targets with the Profile configuration, for example:

```bat
Tools\CMake\Win32\bin\cmake.exe --build <solution folder> --target CryMMD --config Profile
Tools\CMake\Win32\bin\cmake.exe --build <solution folder> --target EditorMMD --config Profile
Tools\CMake\Win32\bin\cmake.exe --build <solution folder> --target mmdconv --config Profile
```

### Converter (standalone)

`Code/CryPlugins/CryMMD` is also a standalone CMake project that builds `mmdconv.exe` without the engine
solution (both builds use the same compiler settings and write identical files):

```bat
Tools\CMake\Win32\bin\cmake.exe -S Code\CryPlugins\CryMMD -B <build folder> -G "Visual Studio 17 2022" -A x64
Tools\CMake\Win32\bin\cmake.exe --build <build folder> --config Release --target mmdconv
```

The result is `<build folder>/Release/mmdconv.exe`.

### Where the editor finds mmdconv.exe

The editor (imports) and the runtime (Rebuild Physics) use the first of these that exists:

1. the console variable `mmd_Mmdconv` (a full path; empty by default),
2. the environment variable `MMDCONV`,
3. `mmdconv.exe` next to the running executable (`bin/win_x64/`),
4. `<engine root>/../mmd-build/Release/mmdconv.exe`, i.e. a folder `mmd-build` next to the engine root -
   the standalone build above with `-B <engine root>/../mmd-build`.

The MMD Tool pane's status line shows which converter was found, or every place it looked.

## Project setup

1. Add the runtime plugin to the project's `.cryproject`:

   ```json
   "require": {
       "plugins": [
           { "guid": "", "type": "EType::Native", "path": "CryMMD" }
       ]
   }
   ```

   The editor plugin loads with Sandbox on its own; without CryMMD in the project the MMD Tool pane says so
   and placed models do not play.
2. CryMMD never needs the Resource Compiler: every file it writes comes with its `.cryasset` sidecar. If your
   engine build has no Resource Compiler, set `r_RC_AutoInvoke` to `0` in the project's
   `console_variables` so Sandbox does not try to start it.

## Quick start

1. Drag `MyModel.pmx` from Explorer onto a folder in the Asset Browser. In **Import MMD Model** check the
   Kind, Name and Scale (0.08 m per MMD unit by default) and press **Import**.
2. Drag `dance.vmd` onto the Asset Browser. In **Import MMD Dance** pick the model and press **Import**.
   Camera VMDs, light VMDs, `.vpd` poses and audio files are imported the same way.
3. Drag the **MMD Model** asset into the viewport. The entity gets the MMD Model component with the newest
   dance, camera and music assigned.
4. Open **Tools > MMD Tool** and press **Play**. The dance plays with its secondary motion in the edit
   viewport; **Look through MMD Camera** shows the camera motion.

## Documentation

- [User guide](docs/user-guide.md) - index of the detailed documentation:
  - [Importing](docs/importing.md) - models, dances, poses, cameras, lights, music, re-import, asset layout
  - [Playback and the MMD Tool pane](docs/playback.md) - the MMD Model component, camera, music, light,
    parts, props, group dances, recording
  - [Secondary motion](docs/secondary-motion.md) - simulators, `physics.json`, tuning, cloth drape
  - [Look](docs/look.md) - MmdFlat, MmdShade, outlines, shadows, MMD Material pane, MMD Toon Light
  - [Console reference](docs/console.md) - every `mmd_*` command and console variable
  - [mmdconv](docs/mmdconv.md) - the converter's command line
  - [Known limits](docs/known-limits.md)
- [Shade colour viewer](docs/shade-colour-viewer.html) - a standalone page (open it in a browser, works offline)
  that shows the base, highlight and shade colours of the statistical shade colour rule MmdShade uses

## Third-party

The MMD skeleton update and CCD IK are ported from saba (MIT License); `stb_image.h` (MIT / public domain)
decodes textures; the BC7 encoder is squish-ccr (MIT License) and the tangent frames use MikkTSpace (zlib License),
both compiled in place from `Code/SDKs`. Notices and license texts are in [NOTICE](NOTICE).
