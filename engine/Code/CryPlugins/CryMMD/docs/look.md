# Look: shaders, outlines, shadows, MMD Material, MMD Toon Light

[User guide](user-guide.md) > Look

An imported model can use one of three material shaders:

| Shader | Look |
|---|---|
| **Illum** | The engine's standard shading; shades and self-shadows normally. The default of an import |
| **MmdFlat** | MMD-style flat colour: the texture colour appears on screen unchanged, no N.L shading; other objects' shadows darken it toward Shadow Tint |
| **MmdShade** | Toon shading: the lit side is the texture colour, the shade side a shade colour derived from the texture colour by a rule measured on hand-painted illustrations; toon terminator, cast shadows and an optional self shadow |

MmdFlat and MmdShade draw MMD-style outlines; Illum does not. Depth of field, fog and volumetric fog act on
all three.

**Choosing the shader**

- For new imports: the console variable `mmd_MaterialShader` (`illum`, `mmdflat`, `mmdshade`; empty = Illum
  for a first import, the deployed shader for a re-import).
- For a model in the level: **Material** in the MMD Tool pane or the **Shader** choice of the MMD Material
  pane. This rewrites the `.mtl` only (the old file is kept as `.mtl.bak`).
- MmdShade uses face and eye data the converter bakes into the mesh only for MmdShade conversions. After
  switching an existing model to MmdShade, use **Rebuild Physics** or **Re-import from PMX** once so faces and
  eyes shade correctly; until then the face uses its mesh normals.

## MmdFlat parameters

| Parameter | Default | Meaning |
|---|---|---|
| Scene Light Influence | 0 | 0 = texture colour on screen; 1 = flat scene lighting (needs the shader option Scene light blend) |
| Shadow Strength | 1 | How far a shadowed pixel goes from the texture colour to texture colour x Shadow Tint |
| Shadow Tint | 0.55, 0.55, 0.65 | Display-referred multiplier of the texture colour in full shadow |
| Self Shadow Skip | 0 m | Fallback for characters that stay in the sun cascades (`mmd_PerObjectShadow 0`): occluders closer than this along the sun ray are ignored |
| Exposure Source | 0 | 0 = the engine's live exposure and tone-map settings; 1 = Manual Exposure and the ToD copies below |
| Manual Exposure | 2.8 | Exposure multiplier the tone mapper applies (Exposure Source 1) |
| Bloom Compensation | 0.00375 | Tone mapper bloom blend divided out of the colour (Exposure Source 1) |
| ToD Film Shoulder / Midtones / Toe / White Point | 2 / 1 / 1 / 4 | Copies of the Time of Day film curve (Exposure Source 1) |
| ToD Color Balance / ToD Saturation | 0.92, 0.94, 0.80 / 1 | Copies of the Time of Day colour settings (Exposure Source 1) |

Plus the outline parameters below.

## MmdShade parameters

To see which shade colour the rule gives for a base colour, open [shade-colour-viewer.html](shade-colour-viewer.html)
in a browser.

How the rule was made: base / shade colour pairs were measured on hand-painted illustrations and converted to OKLab.
The change from base to shade in lightness, chroma and hue was fitted as a function of the base colour's lightness and
chroma, which gives the rule's coefficients. Stat Depth, Stat Saturation and Stat Hue move the shade within the measured
spread of the pairs around the rule (10th - 90th percentile).

Several parameters have a console variable that overrides it for every material (listed in the last column;
the default of each console variable means "use the material value").

| Parameter | Default | Meaning | Override |
|---|---|---|---|
| Shade Mode | 0 | 0 = toon (two-tone terminator, cut shadows); 1 = natural (wrapped light and soft shadows drive the shade colour continuously) | `mmd_ShadeMode` |
| Shade Strength | 1.8 | K: 0 = the texture colour darkened, 1 = the measured shade colour rule, above 1 = its hue / chroma shift exaggerated (0 - 3) | `mmd_ShadeStrength` |
| Stat Depth | 1 | Shade lightness as a position in the measured spread of painted shades: 0 = the rule (median), +1 = the darker 10 %, -1 = the lighter 10 % (-2 - 2) | `mmd_StatDepth` |
| Stat Saturation | 0 | Shade chroma in the measured spread: +1 = the more saturated 10 %, -1 = the less saturated | `mmd_StatSaturation` |
| Stat Hue | 0 | Shade hue turn in the measured spread: +1 / -1 = the 10 % turned furthest either way | `mmd_StatHue` |
| Dark Fade | 1 | 1 = the hue / chroma shift fades into plain darkening for dark base colours; 0 = the rule everywhere | |
| Shade Depth | 1 | Hand override: scales how far the shade is from the texture colour (0 = no shade, 2 = twice as far) | |
| Natural Wrap | 0.5 | Natural mode: light wrap (0 = Lambert, 1 = half Lambert) | |
| Natural Softness | 0.6 | Natural mode: width of the transition (small = almost toon, 1 = the whole gradient) | |
| Toon Shade | 1 | 1 = shade from N.L; 0 = only cast and self shadows shade | `mmd_ToonShade` |
| Toon Threshold | 0 | N.L where the shade begins (higher = more of the surface in shade) | |
| Toon Softness | 0.03 | Half width of the terminator in N.L (at least one pixel, antialiased) | |
| Shade Tint | 0.7, 0.62, 0.68 | Hand-authored shade: multiplier of the texture colour on the shade side | |
| Shade Tint Amount | 0 | 0 = the rule's shade colour; 1 = Shade Tint instead | |
| Light Follow Camera | 0 | 1 = the shading light is a key fixed to the camera's horizontal heading (slightly left, about 22 degrees above, from the front); shadows keep the sun | |
| Shadow Strength | 1 | How far a cast or self shadow moves the colour along the ramp (0 = shadows ignored) | |
| Self Shadow | 1 | The character's own shadow map (hair on the face, an arm on the body): 0 = off, 1 = on with one threshold shared with the terminator, 2 = on with its own threshold | `mmd_ShadeSelfShadow` |
| Self Shadow Smooth | 0.03 m | Radius of the smoothing over the own shadow map before the threshold: larger = rounder, simpler hair shadows (at most 7 shadow-map texels) | `mmd_SelfShadowSmooth` |
| Self Shadow Normal Offset | 0.02 m | How far the self-shadow lookup moves out along the normal (against acne) | |
| Shadow Sharpness | 1 | Toon mode: 0 = soft shadow-map penumbra; 1 = cut at half visibility with an antialiased edge | |
| Cast Shadow Depth | 0 | Cast and self shadows go this far past the shade toward a deeper shade | |
| Face Shape | 1 | Blend of the face's mesh normals toward the head-ellipsoid normals the converter baked (the nose keeps its own) | `mmd_FaceShape` |
| Face Light Flatten | 0.5 | On the face, removes this much of the light's vertical component (1 = only the side angle shades the face) | |
| Face Chin Bias | 0.6 | Shades the upper neck under the chin (not the face skin) | |
| Eye Shade | 0.5 | How far a whole eye goes toward its shade colour in shade or shadow (0 = always lit, 1 = as the skin). Each eye takes one light value, so no shadow edge crosses it | `mmd_EyeShade` |

Plus the outline parameters below.

## Outlines

The MMD Model component's **Rendering > Outline** selects the mode; only MmdFlat and MmdShade materials
with **Outline Edge** 1 draw a line.

- **Outside** (default) - MMD's edge: a band outside the silhouette (inverted hull; each skin is drawn a
  second time). Each band pixel checks the depth behind it, so strands lying on hair, skirt layers and fingers
  get no dashes.
- **Inside** - a screen-space line on the character's own pixels, at depth steps and (at half strength) at
  creases. No extra draw.
- **Off**.

Per-material parameters (the converter fills them from the PMX edge flag, colour and size):

| Parameter | Default | Meaning |
|---|---|---|
| Outline Edge | 1 | 1 = this material draws edge lines (the PMX edge flag); 0 = never (eyes, mouth, face overlays) |
| Outline Color | 0, 0, 0, 1 | Line colour as it shows on screen (the PMX edge colour) |
| Outline Width | 1.5 | Line width from the PMX edge size |
| Outline Opacity | 1 | Line opacity (the PMX edge colour alpha) |
| Outline Depth Threshold | 0.004 | Sensitivity to depth breaks; lower = more lines |
| Outline Crease Threshold | 0.6 | Inside mode: sensitivity to creases; lower = more lines, 2 = off |

For the common PMX edge size 1 the line is about 1.2 pixels wide at 1080 lines. It scales with the screen
resolution and is never wider than about 3 mm per width unit in the world, so distant models get thinner
lines. **Rendering > Outline Width** on the component scales every material's width (1 = as the materials
say).

## Shadows

- **Casting**: **Rendering > Cast Shadows** on the component (None / Low = always / Medium / High / Very
  High) applies to every skin, cloth part and attached part.
- **Own shadow map**: with `mmd_PerObjectShadow 1` (default) every MmdFlat or MmdShade character gets its own
  sun shadow map and leaves the sun cascades. Its ground shadow comes from that map; MmdFlat characters then
  cannot shadow themselves, while MmdShade uses the map for its optional self shadow. Characters shadow each
  other (up to 12 nearest casters, `r_ShadowsPerObjectForward`). The map size, coverage and biases are
  `mmd_PerObjectShadowSize`, `mmd_PerObjectShadowBoxScale`, `mmd_PerObjectShadowBias` and
  `mmd_PerObjectShadowSlopeBias`.
- Illum materials shade and self-shadow as any engine material.
- PMX materials with neither the ground-shadow nor the self-shadow-map flag do not cast.

## MMD Material pane

**Tools > MMD Material** edits one character's look as a whole instead of sub-material by sub-material in
the Material Editor.

- **Header**: the list of MMD characters in the level and **Follow** (show the one selected in the level);
  the model line with the `.mtl` and sub-material counts.
- **Shader**: Illum / MmdFlat / MmdShade (the same switch as MMD Tool > Material; an unsaved look is saved
  first). An "unsaved" mark, **Save**, **Revert** and **Presets**.
- **Presets**: the built-in looks **Toon (defaults)**, **Natural** and **Flat (no shade)**, your saved
  presets, **Save Look as Preset...**, **Load Preset File...**, **Copy Look** / **Paste Look** (between
  characters) and **Reset Whole Look**. Saved presets are files in the project's `user/mmd_looks/`.
- An orange strip lists `mmd_*` console variables that currently override a material value (**Clear** sets
  them back to "use the material value"); a grey line names what an active MMD Toon Light key overrides.
- **Edit**: the level to edit - **Character (all parts)**, a group (**Face/Skin**, **Eyes**, **Hair**,
  **Clothes**, **Other**) or one sub-material. Groups are assigned automatically from material names and
  skins.
- Sections **Shading**, **Shadows**, **Face**, **Outline** (with the component's **Outline Mode** and
  **Model Line Width** on the character level) and **Other** (any further shader parameter). Each parameter
  has a slider and number (or a toggle, choice or colour), a reset button, and an orange dot when it differs
  from the default. On a group or sub-material level, a tick means "set here"; unticked parameters follow the
  level above.
- **Parts**: the groups with their sub-materials and texture thumbnails. Click to edit that group or
  sub-material; right-click a sub-material to **Move to** another group or back to the automatic group.

Changes show live in the viewport, also while the model dances. Each slider drag or colour dialog is one undo
step. **Save** writes `<model>.mmdlook.json` and the `.mtl`; saving the level saves changed looks too, and
closing the level without saving restores the saved look. Rebuild, Re-import and the material switch apply
the saved look again.

Labels, help texts, ranges and defaults come from the shader annotations, so they match the tables above.

## MMD Toon Light component

Category **Lights**. An MMD Toon Light affects only MmdShade characters. It never lights the scene and
(except the back light's rim) never adds colour: it moves the light value of the toon ramp. Cast and self
shadows always come from the real sun.

| Property | Default | Meaning |
|---|---|---|
| Enabled | on | Off: this light does nothing (a hidden entity does nothing either) |
| Type | Point | **Key**, **Point**, **Area** or **Back**; the matching group below is used |

**Key** - the direction of the terminator and global colour settings. One key is active: the first enabled
one by entity name (a warning is logged when there are several).

| Property | Default | Meaning |
|---|---|---|
| Direction Source | Sun | **Sun**: the level's sun (same as no key). **Own Rotation**: the entity's forward axis is the direction the light travels. **Follow Camera**: the entity's rotation read in the camera's horizontal heading (identity = light from the camera); wins over the material's Light Follow Camera |
| Override Shade Strength / Shade Strength | off / 1.8 | Replaces every MmdShade material's value while on |
| Override Stat Depth / Stat Depth | off / 1 | |
| Override Stat Saturation / Stat Saturation | off / 0 | |
| Override Stat Hue / Stat Hue | off / 0 | |
| Override Shade Mode / Shade Mode | off / Toon | Toon or Natural |

The `mmd_*` console variables still win over a key's overrides when they are set.

**Point** - a Fill, Cut or Soften modifier around the entity. Points and areas together: up to 4 active,
nearest to the camera first.

| Property | Default | Meaning |
|---|---|---|
| Action | Fill | **Fill**: toward lit (opens the shade side and cast / self shadows). **Cut**: toward shade. **Soften**: a wider lit / shade transition |
| Strength | 0.8 | 0 - 1 at the centre |
| Radius | 0.5 m | No effect beyond it |
| Falloff | 1 | Exponent of (1 - distance / radius): 1 = linear, higher = tighter |
| Use Normal | 0 | 0 = distance only; 1 = also a wrapped N.L toward the light position (only surfaces facing it) |
| Soften Amount | 6 | Soften: how many times wider the transition gets at full influence |

**Area** - the same modifier from a rectangle facing the entity's forward axis.

| Property | Default | Meaning |
|---|---|---|
| Action | Fill | Fill / Cut / Soften |
| Strength | 0.8 | 0 - 1 on the panel |
| Width / Height | 0.4 m / 0.4 m | Along the entity's right / up axes |
| Reach | 0.6 m | Distance from the rectangle beyond which it has no effect |
| Falloff | 1 | Exponent of (1 - distance / reach) |
| Use Normal | 1 | 1 = a wrapped N.L toward the closest point of the panel; 0 = distance only |
| Soften Amount | 6 | As for Point |

**Back** - a rim light on the silhouette. One is active (the first by entity name).

| Property | Default | Meaning |
|---|---|---|
| Direction Source | Opposite Key | **Opposite Key**: behind the key (its horizontal direction turned round, same height; the sun when there is no key). **Own Rotation** / **Follow Camera** as for the key |
| Width | 3 | Rim width in pixels at 1080 lines (scaled with the screen height; at most 2 cm in the world) |
| Strength | 1 | How far the rim pixels move toward the rim colour |
| Colour Mode | Rule | **Rule**: the colour under the rim, lifted toward white. **Custom**: blend toward Colour |
| Colour | 0.6, 0.8, 1.0 | Colour Mode Custom |
| Face Reduce | 0.7 | Less rim on face skin (0 = full rim) |
| Inner Edges | off | Off: rim only against what is clearly behind (30 cm or more). On: also against small depth steps (3 cm) |
| Bloom | off | On: the rim goes above display white so bloom picks it up |

The rim is drawn after the lit / shade decision, over lit and shade alike, and is not blocked by shadows.

With the viewport's helpers shown (Ctrl + H) the lights draw helpers: an arrow for key and back lights,
circles for point radii, a rectangle for areas. The console command `mmd_toonlight` creates and edits toon
lights from scripts.
