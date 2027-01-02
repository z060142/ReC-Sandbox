# Importing MMD content

[User guide](user-guide.md) > Importing

All imports start from the Asset Browser: drag the file from Explorer onto a folder. The conversion runs out
of process (`mmdconv.exe`) into a scratch folder under the project's `user/` folder; only a successful
conversion is copied into the project. If anything fails, a notification names the file and the reason, the
log has an `[EditorMMD]` error line, and the project is left unchanged. Converter warnings of a successful
import show as one warning notification; the full list is in the log.

Use a plain drag and drop. **File > Import** and Ctrl + drop work too, but show the engine's stock import
dialog first.

| File | Dialog | Result |
|---|---|---|
| `.pmx`, `.pmd` | Import MMD Model | `<folder>/<name>/` with the model's assets |
| `.vmd` with bone or morph keys | Import MMD Dance | `<model>/anim/<name>.caf` |
| `.vmd` with camera keys only | Import MMD Camera | `<model>/anim/<name>.mmdcam` |
| `.vmd` with light keys only | Import MMD Light | `<model>/anim/<name>.mmdlight` |
| `.vpd` | Import MMD Pose | `<model>/anim/<name>.caf` holding the pose |
| mp3, wav, m4a, aac, flac, wma (ogg only with the optional Windows codec extensions) | Import MMD Music | `<model>/audio/<name>.mmdmusic` + the audio file |

The MMD Tool pane has the same importers for the model it shows: **Import PMX...**, **Import VMD...** and
**Import Music...**.

## Models (.pmx, .pmd)

**Import MMD Model** shows what the file holds (vertices, materials, bones, rigid bodies) and asks for:

| Field | Default | Meaning |
|---|---|---|
| Kind | suggested from the skeleton (the reason is shown next to it) | **Character**: dances, physics, everything. **Prop**: an accessory that follows a character's bone (MMD's outside parent); dropped on a character in the viewport it goes to the right hand. **Stage**: scenery without a dance, one static mesh (`.cgf`) that casts and receives shadows, no bones, physics or morphs. |
| Name | the name derived from the file | Asset name: the folder and file names. ASCII letters, digits and `_`. |
| Scale | 0.08 | Metres per MMD unit. 0.08 makes a typical MMD character about 1.6 m tall; the resulting height and width are shown. |
| Flip V | off | Flip texture V. Only for a model whose textures show upside down (PMX texture coordinates already match the engine's). |
| Drape | off | Place the model in front of the camera right after the import and start the cloth drape preview (only useful for models with a cloth part; see [Secondary motion](secondary-motion.md#cloth-drape)). |
| Folder | the drop folder | Where `<name>/` is created. |

A drop on the asset root goes to `objects/mmd_import/<name>/`. When the folder already holds an earlier
import of this model, the dialog is preset with that import's options and says what a re-import keeps. A
folder that holds a model not imported in Sandbox is left alone; choose another name.

The first import of a large model can take a minute or more: most of the time is the BC7 encoding of the
textures. Encoded textures are cached (console variable `mmd_TextureCache`), so re-imports and rebuilds take
seconds.

## Dances (.vmd) and poses (.vpd)

A dance is always baked for one model. **Import MMD Dance** asks for:

- **Model** - preselected: the model of the folder the file was dropped on, else the model imported last.
- **Animation name** - file `anim/<name>.caf` and the entry in the model's animation list.
- **Loop** - sets the cycle flag in the `.caf`. (The MMD Model component loops any dance with its own Loop
  switch.)

The VMD is classified before any dialog: a camera VMD opens **Import MMD Camera**, a VMD with only light
keys opens **Import MMD Light**, and a file that is not a VMD, is truncated or holds no keys is refused with
the reason. If a dance or camera VMD also has light keys, they are imported as a light motion of the same
name as well.

A `.vpd` pose opens **Import MMD Pose** and becomes a motion that holds the pose; it is listed in the MMD
Tool's Dance list as `[Pose] <name>`. VPD files must be Shift-JIS text, as MMD writes them.

## Camera and light motions

**Import MMD Camera** and **Import MMD Light** ask for the model and a name. The camera motion is evaluated
relative to the model's entity; the light motion drives the level's sun (see
[Playback](playback.md#light)).

## Music

**Import MMD Music** asks for:

- **Model** - the music is stored in that model's `audio/` folder and listed in MMD Tool > Music.
- **Music name** - files `audio/<name>.mmdmusic` and `audio/<name>.<ext>`.
- **Offset** - the dance frame at which the music starts (30 frames per second; positive = the music starts
  later). The seconds are shown next to it. This is the offset a model gets when the music is chosen; it can
  be adjusted and saved later in the MMD Tool.

Windows' decoder checks the file first; a file it cannot decode is refused with that message (convert it to
mp3, wav, m4a or flac). A `.wav` file is stored as `.wave`, so the editor does not give it a stock sound
asset.

## Assigning what was imported

A dance, camera, light or music can be given to a placed model in three ways:

- pick it in the MMD Tool pane's **Dance**, **Camera**, **Light** or **Music** list;
- drag the asset from the Asset Browser onto the model's entity in the viewport (a dance of another model is
  refused);
- set the field of the MMD Model component in the Properties panel.

Dragging an **MMD Model** asset into the viewport creates an entity with the MMD Model component, the newest
imported dance (not playing), camera and music.

## Re-import

Right-click the MMD Model asset in the Asset Browser and choose **MMD > Re-import from PMX**, or drop the PMX
onto the model's folder again. Use it when the PMX changed, or to give an older import the improvements of a
newer converter.

A re-import converts the PMX the import record names, with the name, scale and Flip V of the record, and:

- keeps your edits in `<name>.physics.json` and the animation list;
- bakes every recorded dance, pose and camera again against the new model;
- keeps lights, music, a baked cloth drape and a saved material look (`<name>.mmdlook.json`);
- reuses unchanged textures (only changed or missing ones are encoded);
- removes the files the previous import wrote that this one no longer writes (never the import record,
  `physics.json`, the animation list, `anim/` or `audio/`);
- reloads every MMD Model entity that shows the model.

The shader of the materials is kept unless the console variable `mmd_MaterialShader` asks for another one.
The stock **Reimport** entry is not available for MMD assets (the source file is outside the project).

## Asset layout of an imported model

A model imported with the name `X` into folder `F` lands in `F/X/`:

| File | Content |
|---|---|
| `X.mmdmodel` | Import record (the **MMD Model** asset): source PMX, name, scale, Flip V, kind, every file of this import, the dances, poses, cameras, lights and music imported for it |
| `X.cdf` | The character: skins and attachments (pendulums, proxies, rows, cloth, ropes) |
| `X.chr` | Skeleton (PMX bones, one joint per morph, rope tips, colliders) with physical proxies |
| `X.chrparams` | Animation list (`anim/<name>.caf`); kept across re-imports |
| `X_body.skin`, `X_face.skin` | Materials no morph moves / materials a vertex or UV morph moves (with the morph frames). Very large skins are split into `X_body1..N.skin` / `X_face1..N.skin` (the engine limit is 65 535 vertices per skin) |
| `X_part_<id>.skin`, `X_face_part_<id>.skin` | Materials that a PMX hide morph switches, so a hidden part costs nothing |
| `X_<Sheet>Cloth.skin`, `X_<Sheet>Cloth_sim.skin`, `X_<Sheet>ClothExtra.skin` | A cloth part (render and simulation mesh) and what hangs on its ropes |
| `X.mtl` | One multi-material in PMX material order (Illum, MmdFlat or MmdShade); `X.mtl.bak` after a material switch |
| `textures/*.dds`, `textures/X.textures.json` | BC7 sRGB textures (BGRA8 for toon ramps and sizes not divisible by 4) and their encode record |
| `X.physics.json` | Secondary-motion parameters (see [Secondary motion](secondary-motion.md)) |
| `X.mmd.json` | The converter's sidecar with the PMX data later bakes need (bones, IK, morphs, rigid bodies) |
| `X.report.json` | Counts, diagnostics, mesh quality, texture formats |
| `X.mmdmorph.xml` | Material-morph data (only for models with material morphs) |
| `X.drape.json` | A baked cloth drape (only after a Bake) |
| `X.mmdlook.json` | The saved material look of the MMD Material pane |
| `anim/<name>.caf` (+ `.motion.json`, `.report.json`) | Baked dances and poses (30 frames per second) |
| `anim/<name>.mmdcam`, `anim/<name>.mmdlight` | Camera and light motions |
| `audio/<name>.mmdmusic` + `audio/<name>.<ext>` | Music asset and the copied audio file |

Every data file has its `.cryasset` sidecar. A stage has `X.cgf`, `X.mtl`, `X.mmd.json`, `X.report.json` and
`X.mmdmodel`.

The project's `user/` folder holds the editor's scratch and cache folders: `mmd_import/`, `mmd_rebuild/`,
`mmd_tool/`, `mmd_texcache/` (shared texture cache, oldest entries removed beyond 8 GB) and `mmd_looks/`
(saved material presets).
