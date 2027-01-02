# Playback and the MMD Tool pane

[User guide](user-guide.md) > Playback

An imported model plays through the **MMD Model** entity component. The **MMD Tool** pane
(**Tools > MMD Tool**) is the everyday front end for it. Time is counted in MMD frames, 30 per second.

## MMD Model component

Category **Geometry**, one per entity. Placing an MMD Model asset in the viewport creates an entity with it.

| Group | Property | Default | Meaning |
|---|---|---|---|
| | Model | | The converted character (`.cdf`; a stage: its `.cgf`) |
| | Motion | | Baked dance (`.caf`, or an animation name of the model's `.chrparams`). Empty: the model stands still |
| Playback | Playing | off | Plays the motion, also in the edit viewport without game mode. Switching it on restarts the secondary motion at the current frame. In game mode and the launcher the dance starts at Start Frame when this is on |
| | Loop | on | At the end go back to Start Frame (with a reset) instead of stopping |
| | Speed | 1 (0 - 8) | Playback speed; the secondary motion and the music pitch follow |
| | Frame | 0 | Frame to go to; editing it seeks there and resets the secondary motion. Not updated while playing; set to the current frame when Playing is switched off |
| | Start Frame | 0 | Where the dance starts in game mode, in the launcher, on Stop and when it loops |
| | Pre-roll | 0 (0 - 300) | Extra updates to hold the pose after a reset before the clock moves (lets cloth settle) |
| | Group | empty | Group dance name: models with the same name play one timeline (see [Group dances](#group-dances)) |
| | Offset (frames) | 0 | How far this model runs behind the group timeline (negative = earlier). Before its start it holds the first pose, after its end the last |
| Physics | Secondary Motion | on | Off: the baked animation only, nothing simulated |
| | Hair and Pendulums | on | Pendulums other than jiggle: hair, ribbons, neckties, hinged accessories |
| | Sheets (rows) | on | Pendulum rows (skirts). Cloth parts follow Secondary Motion only |
| | Jiggle | on | Jiggle pendulums (breasts) |
| | Ropes | on | CryPhysics ropes. Off: they follow the animation |
| | Source PMX | empty | The PMX for Rebuild Physics. Leave it empty for a model imported in Sandbox: the import record names it |
| | Rebuild on Save | on | Rebuild and reload when `<model>.physics.json` next to the `.cdf` is saved |
| Camera | Camera Motion | empty | `.mmdcam` camera motion; follows the dance clock and the entity's transform |
| | Use in Game | on | In game mode and the launcher the view is the MMD camera |
| Light | Light Motion | empty | `.mmdlight` light motion; drives the level's sun |
| | Enabled | on | Off: the light motion stays assigned, the level's own sun is used |
| Music | Music | empty | An MMD Music asset (`.mmdmusic`) or an audio file Windows can decode |
| | Offset (frames) | 0 | Dance frame at which the music starts (positive = later) |
| | Volume | 1 | 0 - 1 |
| | Mute | off | Silent; the music keeps its place |
| Rendering | Cast Shadows | Low | Minimum graphics setting (`sys_spec`) at which every skin, cloth and attached part casts shadows: None, Low (always), Medium, High, Very High |
| | Outline | Outside | Off / Inside / Outside edge lines, drawn by MmdFlat and MmdShade materials (see [Look](look.md#outlines)) |
| | Outline Width | 1 | Scale of the line width of both outline modes (0.03 - 7.9) |
| Parts | Hidden Parts | empty | Parts switched off, separated by `;` (set by the Parts menu or `mmd_part`) |
| Attach | Attach To | empty | Entity name of the MMD Model whose bone this model follows. Empty: free |
| | Bone | empty | Joint of the target (the converted name). Empty: the right hand (右ダミー, else 右手首) |
| | Offset Position / Offset Rotation | 0 / 0 | Metres / degrees in the bone's frame |
| Actions | Reset Physics, Rebuild Physics | | Buttons: restart the secondary motion at the current frame / run the converter with `physics.json` and reload |

## MMD Tool pane

**Tools > MMD Tool**. The header selects the model: **Model Entity** lists every MMD Model in the level;
with **Follow Selection** (on by default) the pane shows the MMD Model selected in the level. The pane
re-reads the component continuously, so changes from the Properties panel or the console show at once. The
status line at the bottom shows the converter (found, or where it looked), the last rebuild (time, duration,
result) and the warning counts of the model import, the current dance and the last rebuild (hover for the
list).

### Model, Material, Dance, Camera, Light and Music

| Row | Controls |
|---|---|
| Model | The `.cdf` and the source PMX of the model |
| Material | **Illum / MmdFlat / MmdShade**: rewrites the model's `.mtl` with that shader (the previous file is kept as `.mtl.bak`) and reloads it; shows "mixed" for a hand-edited file. **Outline**: Off / Inside / Outside (enabled for MmdFlat and MmdShade). **Parts**: the parts menu (below) |
| Dance | The model's dances and poses; choosing one sets Motion. **Import VMD...** (dance, pose, camera or light for this model), **Import PMX...** (a new model next to this one) |
| Camera | Camera motions; **Look through MMD Camera** / **Editor Camera** |
| Light | Light motions, **Enabled**, and who drives the sun ("drives the sun", "level sun (Play to use)", "waiting - ... drives the sun") |
| Music | Music list, **Import Music...** |
| Offset | The music offset in frames (seconds shown); **-5 / -1 / +1 / +5** nudges; **Resync**; **Save** |
| Volume | Slider, **Mute**, and the player state (playing / held, position, error against the dance) |
| Attach | Target (**(free)** or another MMD Model), bone (hand bones first), **Use Placement** |

### Playback

| Row | Controls |
|---|---|
| 1 | **Play** / Pause, **Stop** (back to Start Frame), **Loop**, **Speed**, **Start Frame**, **Record...** |
| 2 | **Frame** and a scrubber with the time. Scrubbing seeks and resets the secondary motion there |
| 3 | Group info, **Offset** (this model's group offset), **Group**, **Leave** |

Play, Pause, Stop, scrubbing, the music offset, nudges, Volume and Mute are not undo steps (only **Save**
keeps a music offset). Every other change in the pane is one undo step.

The **Physics** box and the **Secondary-Motion Parameters** box are described in
[Secondary motion](secondary-motion.md).

## Camera

Assign a camera motion (Camera list, drop, or Camera > Camera Motion), then press **Look through MMD Camera**
(or `mmd_camera 1`, or the viewport's Camera Entity menu). Press **Editor Camera** to get the editor view back.
The camera follows the dance clock (seek, scrub, loop, speed) and moves with the entity.

In game mode and in the launcher, with **Use in Game** on, the view is the MMD camera. When several models
want it, the one whose entity name comes first in alphabetical order has the view.

In the edit viewport the field of view is at least 20 degrees (the stock Camera component's limit); game mode,
the launcher and recordings use the exact value.

## Music

The music plays on the dance clock in the edit viewport, in game mode and in the launcher: it follows play,
pause, seek, scrub, loop and Start Frame. At a Speed other than 1 the pitch follows (0.25 - 4; outside that
range it is silent).

If the music is slightly off:

1. While playing, use **-5 / -1 / +1 / +5** to move it by frames; the change is heard at once.
2. **Resync** restarts the music at the dance's current place.
3. **Save** writes the offset into the MMD Music asset, so the next model that gets this music starts with it.
   Until then the row shows "unsaved (saved: N)".

The music plays through Windows (Media Foundation and XAudio2), not through CryAudio.

## Light

A light motion drives the level's sun on the dance clock: direction (turned with the entity) and colour
(relative to MMD's default light, times the level's own sun colour). In edit mode it is active from **Play**
until **Stop**; in game mode and the launcher always. Switching **Enabled** off, **Stop**, or removing the
model gives the level its own sun back. One model drives the sun at a time: of the models that want it, the
one whose entity name comes first in alphabetical order; the others show "waiting".

With MmdFlat materials the light motion shows only through the shadow direction (MmdFlat draws the texture
colour and ignores the light colour).

## Parts

**Parts** (Material row) opens a menu in three sections:

- **Cloth parts (checked = shown)** - cloth parts of the model. Unchecked: not drawn, no shadow or outline,
  not simulated; its materials are hidden in the other skins too (console variable `mmd_PartClothMaterials`).
- **PMX hide morphs (checked = applied)** - the model author's hide switches (morphs that hide materials).
- **Materials (N)** - single materials; unchecked = hidden.

**Show All** turns everything back on. The button shows "Parts (N off)" while something is hidden. Each click
is one undo step; the state is saved with the entity (Parts > Hidden Parts). Simulators that move only a
hidden part stop while it is hidden.

## Props

Props are MMD Models that follow a bone of another MMD Model (MMD's outside parent).

- Import the prop with Kind **Prop**, then drag its MMD Model asset onto a character in the viewport: it is
  created in the character's right hand (右ダミー, else 右手首).
- Or select the prop and use the **Attach** row: pick the character, then the bone.
- **Use Placement** attaches to the chosen bone and keeps the prop where it is now; the offset is taken from
  the bone as it is in this frame. For a prop that is already attached: choose **(free)** first, move it, then
  press **Use Placement**.
- Moving an attached prop with the gizmo sets its offset (one undo step).

## Group dances

Several models can play one timeline.

1. Place the models and select them (with fewer than two selected, every MMD Model in the level is used).
2. Select the model whose dance should be used and press **Group**. Its dance, speed, loop and start frame go
   to every member. Members whose model does not have that dance get it baked (a few seconds each; needs the
   import record).
3. Play, Pause, Stop and the scrubber now drive the whole group; clocks are locked, and the group loops when
   the longest member ends.
4. For a canon or a delayed formation, select a member and set its **Offset** (frames; positive = later).
5. **Leave** takes the selected model out of the group.

The music and the MMD camera stay on the group timeline.

## Recording to video

Set up the view first (usually **Look through MMD Camera**), then press **Record...** in the Playback row.
The dialog **Record <entity> to Video** has:

| Field | Default | Choices |
|---|---|---|
| Range | Whole dance | Whole dance, or Frames from - to |
| Size | 1920 x 1080 (Full HD) | 1280 x 720 (HD), 2560 x 1440, 3840 x 2160 (4K), 1080 x 1920 (portrait), Custom |
| fps | 60 | 1 - 240 |
| Format | MP4 (H.264 + AAC music) | PNG files + WAV music |
| File | `<Videos folder>/<name>.mp4` | |

Press **Record**. The viewport renders every frame at the chosen size and rate with a fixed time step, so the
result does not depend on how fast the computer is; it may run slower or faster than real time. What the
viewport shows is recorded, without gizmos, selection boxes or debug text. The secondary motion settles for
1.5 seconds at the start frame before the first recorded frame. A group is recorded as a whole; the music goes
into the file. **Cancel** leaves no file behind.

Only one Perspective viewport may be open: with a second one the recording is refused with a message.
