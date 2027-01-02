# Console reference

[User guide](user-guide.md) > Console reference

Every command prints its usage when called with wrong arguments; `mmd_tool` and `mmd_look` alone list their
sub-commands.

## Model commands (CryMMD)

These take an optional last argument `entity` (an entity name). Without it they act on the selected MMD
Model, else the first one. Setters of saved properties (`mmd_speed`, `mmd_loop`, `mmd_physics`, `mmd_shadow`,
`mmd_outline`, `mmd_outlinewidth`, `mmd_part`, `mmd_attach`, `mmd_music*`, `mmd_light`, the `mmd_group`
settings) are one undo step in Sandbox and mark the level modified; transport commands (`mmd_play`,
`mmd_pause`, `mmd_stop`, `mmd_seek`, `mmd_record`) are not.

| Command | Arguments | What it does |
|---|---|---|
| `mmd_play` | `[entity]` | Play from the current frame, with a reset; nothing while already playing |
| `mmd_pause` | `[entity]` | Stop the clock; the secondary motion keeps settling |
| `mmd_stop` | `[entity]` | Pause and go back to Start Frame |
| `mmd_seek` | `<frame> [entity]` | Go to an MMD frame (30 per second) and reset the secondary motion |
| `mmd_speed` | `<x> [entity]` | Playback speed (the secondary motion follows) |
| `mmd_loop` | `<0\|1> [entity]` | Loop on / off |
| `mmd_reset` | `[entity]` | Reset the secondary motion at the current frame |
| `mmd_physics` | `<all\|hair\|sheets\|jiggle\|ropes> <0\|1> [entity]` | The Physics switches |
| `mmd_rebuild` | `[entity]` | Run the converter again with `<model>.physics.json` and reload |
| `mmd_source` | `<pmx> [entity]` | Set the PMX the model was converted from (for `mmd_rebuild`; not needed for Sandbox imports) |
| `mmd_status` | `[entity]` | State of every (or one) MMD Model: frame, playing, groups, simulators, parts, light, camera |
| `mmd_shadow` | `<none\|low\|medium\|high\|veryhigh> [entity]` | Rendering > Cast Shadows |
| `mmd_outline` | `<off\|inside\|outside> [entity]` | Rendering > Outline |
| `mmd_outlinewidth` | `<scale> [entity]` | Rendering > Outline Width (1 = default) |
| `mmd_morph` | `list\|clear [entity]`, `<morph> <weight\|off> [entity]` | Runtime weight override of a material or group morph (id, PMX name or index), or of a vertex / UV morph by id; not saved |
| `mmd_part` | `list [entity]`, `<part> on\|off [entity]`, `all on [entity]` | Part switches (cloth parts, hide morphs, materials); saved with the entity. For hide morphs `on` = shown |
| `mmd_drapebake` | `start\|restart\|bake\|cancel\|remove\|status\|dump <file>` `[settle:<s>] [gravity:<x>] [hold:<x>] [margin:<cm>] [arms:<deg>] [entity]` | Cloth drape preview and bake (as the Drape panel) |
| `mmd_attach` | `<model> <target\|none> [bone] [x y z [rx ry rz]] [keep]`; `<model>` | Outside parent: the model follows a bone of the target (default: the right hand); with only `<model>`: the state |
| `mmd_camera` | `[0\|1\|toggle] [entity]` | Look through the model's camera motion; no argument: the state |
| `mmd_light` | `[<.mmdlight>\|none\|on\|off] [entity]` | The light motion; no argument: the state |
| `mmd_music` | `[<.mmdmusic\|audio file\|none>] [entity]` | The music (a `.mmdmusic` also sets its saved offset); no argument: the state |
| `mmd_music_offset` | `<frames> [entity]` | Dance frame at which the music starts (positive = later) |
| `mmd_music_volume` | `<0..1> [entity]` | Music volume |
| `mmd_music_mute` | `<0\|1> [entity]` | Mute |
| `mmd_group` | see below | Group dances |
| `mmd_record` | `<file.mp4\|prefix.png\|folder> [fps] [w h] [start end] [entity:<name>] [preroll:<s>]`, `cancel`, `status` | Record the dance (the model's timeline or its group's) at a fixed frame rate. MP4 = H.264 + the music as AAC; otherwise PNG files + WAV. Defaults: 60 fps, 1920 x 1080, the whole dance, 1.5 s pre-roll |
| `mmd_spawn` | `<cdf> [motion\|none] [name] [play:0\|1] [physics:0\|1] [at:x,y,z] [yaw:deg] [pmx:path] [camera:<.mmdcam>] [light:<.mmdlight>] [group:<name>] [offset:<frames>]` | An entity with an MMD Model at runtime (not saved with the level) |
| `mmd_ropes` | `[entity]`, `stick [entity]` | Print every rope's state; `stick` lays the ropes out sideways until the next reset (a test aid) |
| `mmd_shot` | `<file.png>` | Engine screenshot |
| `mmd_toonlight` | see below | MMD Toon Lights |

**`mmd_group`**

```
mmd_group                                               list the groups
mmd_group <group> join <entity ...|*>                   add models
mmd_group <group> leave <entity ...|*>                  remove models
mmd_group <group> play | pause | stop | reset
mmd_group <group> seek <frame> | speed <x> | loop 0|1 | start <frame>
mmd_group <group> offset <frames> <entity>              one member's offset
mmd_group <group> stagger <frames>                      offsets 0, f, 2f, ... in member order
mmd_group <group> dance <name>                          every member plays anim/<name>.caf of its own model
mmd_group <group> status | watch <seconds>
```

**`mmd_toonlight`**

```
mmd_toonlight list                                      every toon light, and the sun direction
mmd_toonlight spawn <name> key|point|area|back x,y,z [yaw [pitch]]
mmd_toonlight set <name> <property> <value>
mmd_toonlight rot <name> <yaw> [pitch]
mmd_toonlight move <name> x,y,z
mmd_toonlight remove <name>
```

Properties for `set`: `enabled 0|1`, `type key|point|area|back`, `source sun|own|camera` (key) or
`opposite|own|camera` (back), `k`, `depth`, `sat`, `hue` `<value|off>` and `mode toon|natural|off` (key
overrides), `action fill|cut|soften`, `strength`, `radius` (area: reach), `falloff`, `normal`,
`soften <amount>` (point, area), `size w[,h]`, `width`, `height` (area; on a back light `width` is the rim
width in pixels at 1080 lines), `colour rule|r,g,b`, `face <0..1>`, `inner 0|1`, `bloom 0|1` (back). On a
light saved in the level, `set` is one undo step.

## Editor commands (EditorMMD)

| Command | Arguments | What it does |
|---|---|---|
| `mmd_import` | `<file.pmx\|.pmd\|.vmd\|.vpd\|audio file> [folder:<game folder>] [model:<.mmdmodel>] [name:<name>] [loop:0\|1] [offset:<frames>] [scale:<m per unit>] [flipv:0\|1] [kind:character\|prop\|stage] [drape:0\|1] [dialog:0\|1] [async:0\|1]` | Import as an Asset Browser drop does, overwriting. `model:` skips the target dialog; a PMX shows Import MMD Model only with `dialog:1`; `async:1` runs on the editor's IO queue like a drop |
| `mmd_reimport` | `<.mmdmodel>` | Re-import from the PMX the record names (and bake its motions again) |
| `mmd_place` | `<.mmdmodel> [name] [x,y,z]` | Place an MMD Model entity, as dragging the asset into the viewport does |
| `mmd_assign` | `<object name> <.caf\|.mmdcam\|.mmdlight\|.mmdmusic>` | Assign a dance, camera, light or music, as dropping the asset on the entity does |
| `mmd_tool` | `<command> ...` | Drive the MMD Tool pane from scripts (`mmd_tool` alone lists the commands) |
| `mmd_look` | `<command> ...` | Drive the MMD Material pane from scripts (`mmd_look` alone lists the commands) |
| `mmd_select` | `<object name>` | Select an object without an undo step (for scripts) |

Paths are game paths (relative to the project's asset folder) unless noted.

## Console variables

### CryMMD (runtime)

| Variable | Default | Meaning |
|---|---|---|
| `mmd_Mmdconv` | empty | Path of `mmdconv.exe`. Empty = found automatically (see the README) |
| `mmd_drape` | 1 | Apply the joint drape data of models that carry it; 0 = off |
| `mmd_PartClothMaterials` | 1 | A cloth part switched off also hides its materials in the other skins (collar, straps); 0 = only the cloth attachment is hidden |
| `mmd_RealTimeClock` | 1 | The dance clock uses the unsmoothed frame time, so dance and music stay on real time; 0 = the engine's smoothed frame time. With `t_FixedStep` the fixed step is used either way |
| `mmd_ModelUpdates` | 1 | Character updates per frame: 0 = one, 1 = two (the second at the same pose), 2 = two at half frames |
| `mmd_DebugText` | 0 | 1 = show the engine's pendulum / row setup labels on MMD characters |
| `mmd_RopeKeepLength` | 1 | Draw every rope bone at its bind length; 0 = as physics wrote it |
| `mmd_RopeStretchLog` | 0 | 1 = log the largest rope stretch per frame |
| `mmd_JointLog` | empty | File path: append the positions of joints starting with `mmd_JointLogPrefix` every update (CSV); empty = off |
| `mmd_JointLogPrefix` | `Skirt_` | Joint name prefix for `mmd_JointLog` |
| `mmd_PerObjectShadow` | 1 | Own sun shadow map per MMD character: 0 = never, 1 = models with MmdFlat / MmdShade materials, 2 = every MMD model. Turns `e_ShadowsPerObject` on when first needed |
| `mmd_PerObjectShadowSize` | 1024 | Texture size of that map |
| `mmd_PerObjectShadowBoxScale` | 1.2 | Scale of the character's bounding box that the map covers |
| `mmd_PerObjectShadowBias` | 0.001 | Constant depth bias of the map |
| `mmd_PerObjectShadowSlopeBias` | 0.01 | Slope depth bias of the map |

### EditorMMD

| Variable | Default | Meaning |
|---|---|---|
| `mmd_MaterialShader` | empty | Shader of imported materials: `illum`, `mmdflat`, `mmdshade`. Empty = Illum for a first import; a re-import keeps the deployed shader |
| `mmd_TextureFormat` | empty | Texture format of imports: empty = BC7, `bc7`, `bgra8` (uncompressed). Not stored in the import record |
| `mmd_TextureCache` | `%USER%/mmd_texcache` | Folder of encoded textures shared by all imports and rebuilds (oldest entries removed beyond 8 GB). Empty or 0 = off |
| `mmd_TextureStreaming` | 1 | BC7 textures stream by distance; 0 = every mip resident (takes effect at the next import or rebuild, nothing is encoded again) |
| `mmd_EditorAttachSync` | 1 | The editor objects of attached props follow the bone (selection box, gizmo); 0 = not moved |

### Renderer (MmdShade and shadows)

For the MmdShade overrides the default means "use each material's value".

| Variable | Default | Meaning |
|---|---|---|
| `r_ShadowsPerObjectForward` | 1 | MmdFlat / MmdShade sample the per-object shadow maps of up to 12 other casters (characters shadow each other); 0 = cascades only |
| `mmd_ShadeMode` | -1 | Overrides Shade Mode: 0 toon, 1 natural, 2 debug view (R face weight, G own-map visibility, B visibility from others), 3 debug view of the scene depth toward the light |
| `mmd_ShadeStrength` | -1 | Overrides Shade Strength |
| `mmd_ToonShade` | -1 | Overrides Toon Shade (0 / 1) |
| `mmd_ShadeSelfShadow` | -1 | Overrides Self Shadow (0 off, 1 on, 2 own threshold) |
| `mmd_StatDepth` | -10 | Overrides Stat Depth (below -9 = material) |
| `mmd_StatSaturation` | -10 | Overrides Stat Saturation (below -9 = material) |
| `mmd_StatHue` | -10 | Overrides Stat Hue (below -9 = material) |
| `mmd_FaceShape` | -1 | Overrides Face Shape |
| `mmd_EyeShade` | -1 | Overrides Eye Shade (below 0 = material) |
| `mmd_SelfShadowSmooth` | -1 | Overrides Self Shadow Smooth (negative = material) |
| `mmd_SelfShadowLit` | 0.8 | Smoothed own-map visibility above which a pixel counts as fully lit |
| `mmd_SelfShadowDark` | 0.5 | Smoothed own-map visibility below which a pixel counts as fully in self shadow |
| `mmd_FaceSelfGap` | 0 | Metres along the light within which face pixels ignore own-map occluders |
| `mmd_HairShadow` | 1 | Self-shadow method: 0 = sparse kernel, 1 = smooth own-map field, 2 = experimental screen-space band toward the key on face skin |
| `mmd_HairShadowWidth` | 0.02 | Reach in metres of the screen-space band (`mmd_HairShadow 2`) |
| `mmd_HairShadowDebug` | 0 | Debug view: 1 own map, 2 face band |
| `mmd_RimMethod` | 0 | Back light rim: 0 = depth step along the light's screen direction, 1 = along the normal's screen direction, masked to the light side |
| `mmd_RimDebug` | 0 | 1 = back light debug view (R rim amount, G depth-step coverage, B light-side mask) |

### Related engine variables

- `ed_keepEditorActive 1` - keeps the editor updating while its window is in the background; otherwise
  rebuilds and the MMD Tool pane seem to stop.
- `t_FixedStep` - recordings set it while they run.
- `sys_physics_enable_MT 0` - stops the multi-threaded physics thread (`sys_physics 0` alone does not).
- `ca_VClothMode` - the plugin sets it while it resets cloth parts.

## Test and diagnostic commands

These exist for measurements and automated checks; they are not needed for normal work. Each prints its
usage.

`mmd_selftest`, `mmd_shots`, `mmd_phys`, `mmd_camrecord`, `mmd_musicrecord`, `mmd_music_decode`,
`mmd_recordcheck`, `mmd_recordwait`, `mmd_frametime`, `mmd_jobs`, `mmd_exec`, `mmd_wait`, `mmd_quit`, and the
dump form of `mmd_record` (`mmd_record <out.json> ...`, samples a playing model every frame).
