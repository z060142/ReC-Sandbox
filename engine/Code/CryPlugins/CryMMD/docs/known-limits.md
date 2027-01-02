# Known limits

[User guide](user-guide.md) > Known limits

## Import

- **File > Import** and Ctrl + drop show the engine's stock import dialog before the MMD dialog; a plain drag
  and drop does not.
- The first import of a large model is slow (BC7 texture encoding, up to a minute or more). Re-imports and
  rebuilds reuse encoded textures. The shared texture cache can grow to 8 GB in the project's `user/` folder.
- Older imports need **Re-import from PMX** (or **Rebuild Physics**) to get improvements of a newer
  converter. A rebuild does not remove files a newer layout no longer uses; a re-import does.
- Stage models are tested only on simple meshes (large stages, transparency and very large vertex counts in
  one `.cgf` are untested).
- PMD: files with unusual bone types or custom toon / sphere files are untested. Some PMD files draw overlay
  materials (for example an emotion mark or a pale face) at nearly full opacity because the file says so;
  switch them off under **Parts > Materials**, or import a PMX version of the model.
- VPD poses must be Shift-JIS (as MMD writes them); UTF-8 / UTF-16 files are refused.
- Additional-UV morphs and impulse morphs are not played (one warning each).

## Playback, camera, music, light

- In the edit viewport an MMD camera field of view below 20 degrees shows at 20 (the stock Camera
  component's limit); game mode, the launcher and recordings are exact. Orthographic camera keys play in
  perspective.
- Music plays through Windows, not CryAudio: CryAudio's volume and focus mute do not apply (use the
  component's Volume and Mute). ogg files need the optional Windows codec extensions. Windows' mp3 decoder
  starts about 12 ms earlier than some other players at the same offset; adjust with the nudge buttons.
- MmdFlat ignores the light colour of a light motion (it shows only through the shadow direction). The
  self-shadow keys of light VMDs are not used.
- `sys_physics 0` does not stop the multi-threaded physics thread; add `sys_physics_enable_MT 0`.

## Secondary motion

- In a running game the physics world steps the ropes without the plugin's post-stabilisation, so a raw rope
  can stretch; only the drawn length is corrected (`mmd_RopeKeepLength`).
- Hair can cross the face or the shoulders at some moments with pendulums; thin hair tips can differ from run
  to run. Try another **Simulator** for that chain.
- Skirt hems can jitter slightly at the frame rate, and legs can touch the skirt in fast moves.
- A cloth part (cape) has no cloth-to-cloth contact; an arm raised forward can come out through a short cape.
  The drape bake takes the cloth's shape around the arms as they are during the preview.
- Ropes of a hidden cloth part keep simulating.
- Pendulum rows (skirts) cannot be hidden as a cloth part; hide their materials instead.
- Recordings are nearly, not bit-for-bit, identical from run to run (cloth hems, shadow edges).

## Look

- MmdFlat: very dark texels come out slightly lighter than the texture; the ground shadow from the
  character's own map is slightly softer than the cascades. Mutual shadows are limited to the 12 nearest
  casters.
- Material morphs: partial transparency shows inner layers; a swap morph at half weight can show a dark band.
  UV morphs keep the original tangents; cloth parts get no UV morph frames.
- MmdShade: face and eye data need a conversion with MmdShade (Rebuild or Re-import after switching the
  shader). Face Light Flatten uses the character's up axis, not the head's. A key light direction other than
  the sun does not move the cast and self shadows (they come from the sun). In natural mode faint smudges can
  appear near the eyes at some angles.
- Back light: the rule colour is nearly invisible on very pale lit surfaces (use Custom or Bloom there);
  characters closer than 0.3 m to each other get no rim between them; edges parallel to the light and
  alpha-blended sub-materials get none.
- MMD Material: saving the same `.mtl` in the stock Material Editor overwrites the values until the next Save
  or conversion. Thumbnails of atlas textures can look white.

## Parts, props, recording

- Recording is slower than real time (in testing about 22 output frames per second for 1080p60 MP4, fewer
  for PNG); only one Perspective viewport may be open.
- The Character Tool does not handle these models correctly and drops some of their pendulum settings when it
  saves; edit `physics.json` instead.
