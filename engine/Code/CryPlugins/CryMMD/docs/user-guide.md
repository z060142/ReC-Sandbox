# CryMMD user guide

CryMMD imports MikuMikuDance models, dances, poses, camera and light motions and music into the CRYENGINE
5.7.1 Sandbox and plays them in the editor viewport, in game mode and in the launcher. Build and project setup
are in the [README](../README.md).

## Contents

1. [Importing](importing.md) - models (`.pmx`, `.pmd`), dances (`.vmd`), poses (`.vpd`), camera and light
   motions, music; the import dialogs; re-import; the asset layout of an imported model.
2. [Playback and the MMD Tool pane](playback.md) - the MMD Model component, **Tools > MMD Tool**, camera,
   music, light, parts, props, group dances, recording to video.
3. [Secondary motion](secondary-motion.md) - the simulators, how the converter chooses them,
   `physics.json`, tuning in the pane, cloth drape, troubleshooting.
4. [Look](look.md) - the MmdFlat and MmdShade shaders and their parameters, outlines, shadows,
   **Tools > MMD Material**, the MMD Toon Light component.
5. [Console reference](console.md) - every `mmd_*` console command and variable.
6. [mmdconv](mmdconv.md) - the converter's command line and exit codes.
7. [Known limits](known-limits.md).

## Terms

- **MMD frame** - MMD's time unit, 30 per second. Frames, offsets and start frames are always MMD frames.
- **MMD Model** - the asset of an imported model (`<name>.mmdmodel`, the import record) and the entity
  component that plays it.
- **Secondary motion** - the simulated movement of hair, ribbons, skirts, capes, ropes and breasts.
- **Reset** - the secondary motion starts again from the current pose; happens on Play, seek, scrub, loop
  and Reset Physics.
- **Rebuild** - the converter runs again for a placed model (with its `physics.json`) and the model
  reloads, without a full re-import.

## A typical session

1. Import `MyModel.pmx`, then `dance.vmd`, `camera.vmd` and `song.mp3` for it (drag each onto the Asset
   Browser).
2. Drag the MMD Model asset into the viewport.
3. In **Tools > MMD Tool**: pick the dance, camera and music if they are not set yet, press **Play**, and
   **Look through MMD Camera**.
4. Align the music with the nudge buttons and press **Save**.
5. If hair or skirt looks wrong, use the Physics switches to find the group and tune it in the
   Secondary-Motion Parameters box.
6. Choose **MmdShade** or **MmdFlat** under Material for an MMD look, then fine-tune it in
   **Tools > MMD Material**.
7. **Record...** to make a video.
