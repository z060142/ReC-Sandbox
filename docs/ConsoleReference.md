# CinematicCamera Console Reference

Console commands registered by the plugin, plus the renderer cvars the Cinematic Camera system
relies on (registered in `Code/CryEngine/RenderDll/Common/RendererCVars.cpp`).

The cvars fall into two groups:

- **Live tuning (character)**: values used in normal operation. Note that
  `r_HDRVignetteAmount`, `r_LensDistortion`, `r_LensChromaticAberration` and `r_LensLetterbox`
  are **overwritten every
  frame** while a cinematic camera drives the render state (from its Vignette / Distortion /
  Anamorphic Squeeze properties), so
  setting them by hand only sticks while no cinematic camera is active; the plugin restores
  the pre-activation values when the camera stops driving.
- **Diagnostic**: force modes used to verify that a pipeline stage runs at all, independent of
  what the game code feeds it.

Naming standard: every depth-of-field cvar spells the family out as `r_DepthOfField*`. Three
cvars were renamed to follow it:

| Old name | Current name |
| --- | --- |
| `r_DofBokehShapeStrength` | `r_DepthOfFieldBokehShapeStrength` |
| `r_DofSpriteBokehDebug` | `r_DepthOfFieldSpriteBokehDebug` |
| `r_DofResolutionScale` | `r_DepthOfFieldResolutionScale` |

(The C++ members keep their short `CV_r_Dof*` names; only the console-facing names changed.)

## Console commands

### ccam_slot

```
ccam_slot <1-9>
```

Activates the cinematic camera whose **Camera Slot** property equals the given number, which
is the same ownership transfer as the Schematyc `Activate` function. It logs the entity it
switched to (`[CinematicCamera] slot 3 -> 'CamB'`) or reports that no cinematic camera carries
that slot. Called with no argument it prints its usage line.

A Phone Tracker with **Follow Active Camera** enabled follows every switch, re-anchoring on
the new camera and re-sending the last lens state to it.

Bind the slots to the number keys to cut between cameras during play:

```
bind 1 ccam_slot 1
bind 2 ccam_slot 2
bind 3 ccam_slot 3
```

The same switch is exported for other plugins as `CryActivateCinematicCameraSlot(int slot)`
(see `Interface/ICinematicCameraOptics.h`).

### rec_CaptureEXR / rec_CaptureEXRStop / rec_CaptureEXRFrame

```
rec_CaptureEXR [folder] [prefix]
rec_CaptureEXRStop
rec_CaptureEXRFrame [name] [folder]
```

Write the scene-referred frame to OpenEXR - half float, ACES primaries, with the camera's own
settings in the header. `rec_CaptureEXR` starts a sequence and runs until `rec_CaptureEXRStop`;
`rec_CaptureEXRFrame` writes exactly one and disarms.

Relative folders land under the user folder, absolute paths are taken as given, and the folder is
created if it does not exist (default `CaptureEXR`). Files are `<prefix>.%06d.exr` (default prefix
`frame`) - dot-separated, which is what Nuke and Resolve auto-detect as a sequence. The frame
counter belongs to the capture; it is **not** `capture_frames`, which `ManualFrameStep` and
CryMovie also write, and none of the stock capture path is touched. Where a sequence starts is
`r_SceneReferredExportSequenceNaming`: by default it continues from the first free number in the
folder, so a second take never overwrites the first; `2` stamps the prefix with the time instead.

`rec_CaptureEXRFrame` differs in two ways, both because a single frame is not a sequence. Its
arguments are **name first, folder second** - what you want to say about one frame is what it is,
not where it goes - and its **numbering continues for the whole session**: it uses the first free
`<name>.%06d.exr` in that destination, so repeated captures are consecutive and nothing already on
disk is overwritten. Delete a file and its number is reused.

Nothing is written unless the camera's **Scene Referred** path is running - off it there is no
pre-ODT buffer to tap.

A **sequence** sets `t_FixedStep` (see `r_SceneReferredExportFixedStep`) and freezes the lens
model's jitter phase (`r_DepthOfFieldLensModelJitter 2`) for its duration, restoring both on stop.
A single frame leaves them alone. A sequence waits for the disk when the writer falls behind;
if the readback falls behind, the capture stops and says so rather than dropping a frame. With `r_SceneReferredExportSubFrames` above 1 each file is
the average of several renders spread over the shutter.

What is written is decided by the four `r_SceneReferredExport*` cvars below, all latched at the
moment the capture starts. The full procedure, the metadata list and the Resolve/OCIO round trip
are in [SceneReferredExport.md](SceneReferredExport.md).

## Live tuning

### r_SceneReferred

| | |
| --- | --- |
| Default | 1 |
| Purpose | Kill switch for the **scene-referred pipeline** ([SceneReferredSpec.md](../SceneReferredSpec.md)), which keeps everything between the lights and the display transform in scene units - real luminance, no `[0,1]`, no display encoding - so exposure, white balance, grading and every optical effect operate on how much light is in the scene rather than on a picture that has already been squeezed onto a monitor. It runs **only** when the Cinematic Camera component asks for it (`Scene Referred`, off by default while the pipeline is built stage by stage). 1 = honour the request. 0 = ignore it and always take the stock path, which is then byte for byte the engine's own pipeline - render target formats, pass list and pixels alike. |

The request itself travels on the post-effect parameter bus (`Global_User_SceneReferred`), not
on a cvar, so it is per-camera, cleared by a post-effect reset and restored on handover; this
cvar only decides whether the renderer listens.

The camera's pre-exposure travels beside it on the same bus (`Global_User_SceneExposure`), as a
linear scale in engine units. Stage S1 adds no cvar of its own: the exposure is a camera
property, not a renderer setting, and `r_SceneReferred 0` switches all of it off at once.

### r_SceneReferredStage

| | |
| --- | --- |
| Default | 99 (everything) |
| Purpose | **Bisection** switch for the scene-referred pipeline. `r_SceneReferred` is the master kill switch; this one honours the camera's request only up to a given stage, so a bad frame - or a crash - can be walked back to the one item that causes it without rebuilding anything. |

Set it **before** ticking `Scene Referred` on the component, then raise it one step at a time.

| Value | What is honoured |
| --- | --- |
| `0` | The switch and nothing else. The request is published and logged, the whole renderer stays stock. |
| `1` | `+ S0` - the fp16 floor on the HDR render targets. Render target formats move. |
| `2` | `+ S1` - the camera's pre-exposure and the AUTO metering. |
| `3` | `+ S2` - the radiometric light-unit convention (1/pi in the BRDF, sun not pre-divided, sky scale) and the fp16 sun-shaft working set. |
| `4` | `+ S3` - the Rec.709 to ACEScg working-space conversion. |
| `5` | `+ S4 / S5 / S7` - the output transform and the camera grade: the ODT and look LUTs, the inert stock LDR stage, thresholds read as stops above mid grey. |
| `6` | `+ S6` - the EXR export tap. |
| `99` | Everything. Any value above 6 means the same thing. |

Every gate is a plain AND with the master switch, evaluated where the master was already read, so
at the default this cvar costs one integer compare and changes nothing.

Two notes on where the boundaries actually fall. Stage 3 raises the `HDRFinalPass` permutation bit
that selects **both** the additive sun-shaft composite (S2) and the body of the output transform
(S4), because the shader ties them to one static flag; the LUT slots simply report a size of 0
until stage 5, so the transform runs in its identity form in between. And stage 3 is also enforced
inside the camera component, not only in the renderer: the four light-unit decisions that live in
`Cry3DEngine` read `E3DPARAM_SCENE_REFERRED` and cannot see a renderer cvar, so below stage 3 the
component simply does not publish it.

When the switch flips, the renderer prints one line **per graphics pipeline** before it touches
anything:

```
[SceneReferred] request flipped -> on, pipeline '' (stage gate r_SceneReferredStage 99, 1498x822)
```

Sandbox builds one graphics pipeline per viewport, so a normal editor flip prints this twice. It
is the marker that says how far into the flip a frame got.

### r_SceneReferredDebug

| | |
| --- | --- |
| Default | 0 |
| Purpose | Diagnostic for the **Rec.709 to ACEScg working-space conversion** (stage S3), the one 3x3 matrix that turns the frame into the space the whole post chain works in. Only has any effect while the scene-referred path is actually running. 0 = off. 1 = **skip** the conversion, leaving the frame in Rec.709 while everything else about the scene-referred pipeline stays on. 2 = **paint** any texel the conversion could not produce: red for NaN or infinity, green for a negative channel. |

Mode 1 is the A/B. Almost everything this pipeline changes - the exposure, the light units, the pi
convention - changes the picture, and so does the primaries move. Toggling this cvar is the only
way to see the primaries change on its own, without turning the rest off.

Mode 2 is the acceptance test, and it is worth understanding why an *empty* frame is the pass.
Rec.709's primaries lie inside AP1, so the forward matrix is entirely non-negative: no
non-negative Rec.709 colour can come out of it negative. Nothing should ever light up. If
something does, it means the frame was already carrying a NaN or a negative before the conversion,
or the matrix is not being applied to what we think it is - both real bugs, neither of them a
property of the transform.

The marked texels are painted at 64x, far above anything the tone map or the display transform
resolves, so a mark is unmistakably a flat primary and cannot be confused with scene content.

`r_HDRDebug 3` runs the same NaN / negative test at the **end** of the post chain instead, after
depth of field, the glare family and motion blur have all had their turn. Two probes, two
questions: mode 2 asks "did the matrix do something impossible", `r_HDRDebug 3` asks "did anything
downstream".

### r_SceneReferredNishitaScale

| | |
| --- | --- |
| Default | 0.37 |
| Purpose | Calibration factor on the procedural (Nishita) sky's sun intensity, applied **only** while the scene-referred path is active. 1.0 restores the shipped dome. |

The dome is **not** unitless, which is the correction this default encodes. Its phase functions are
normalised to mean 1 over the sphere and pair exactly with a `4*PI*K` extinction, so `1.0` of its
output is 10 000 cd/m2 like everything else in the renderer, and the time of day's
`Sky Light / Sun intensity multiplier` is implicitly in units of **10 000 lux of
top-of-atmosphere illuminance**. The shipped `50` therefore asserts 500 000 lux against a physical
133 000 - **1.91 stops hot** - and that is the entire discrepancy. The scattering coefficients are
2.37x large in all three channels at once, so the dome's hue was always right.

0.37 = `12 000 / 32 000`, anchored on **illuminance**: `r_HDRDebug 1` measures illuminance and only
illuminance, illuminance is what lights the scene and what a probe bake integrates, and a sky that
is too bright in illuminance is exactly what flattens the sun/shade ratio. The result is a zenith
of about 2 100 cd/m2 and a sky illuminance of 12 000 lux. The residual - a zenith about 1.9 stops
under a bright-hazy 8 000 - is the single-scattering model's own error: it underfills the zenith
while its `1/cos` horizon brightening overfills the horizon, the two anchors are 1.9 stops apart,
and one scalar cannot satisfy both.

Changing this **forces a full dome recompute**. Without that the value would appear inert for up to
seventeen seconds and only if some other time-of-day value happened to move, because the dome is
otherwise rebuilt at `e_SkyUpdateRate` = 0.12 per cent of its texels per frame.

Two consequences worth knowing before you touch it. **Every environment probe baked under the dome
is stale by exactly the factor**, and the `_rec` filename stamp does not catch it - that stamp
encodes the light-unit convention, not the sky scale. And **the correction is carried once**: the
content-only equivalent is setting the preset's multiplier to `0.37 x 50 = 18.5` with this cvar at
1.0; doing both is 1.4 stops dark.

The confirming measurement is written up in
[SceneReferredCalibration.md](SceneReferredCalibration.md) section 2: an 18 % ground plane under a
dome-only sky, illuminance read off `r_HDRDebug 1`, and `12 000 / E_measured`. The derivation
predicts `E_measured` near 32 000 lux; a reading more than 0.3 stops away means the derivation is
wrong, and section 2 says which term to suspect first.

### r_SceneReferredSkyPeakLuminance

| | |
| --- | --- |
| Default | 1.6e9 (cd/m2) |
| Purpose | The sky pass's own output ceiling on the scene-referred path: the physical solar disc, converted to engine units and pre-exposed on the CPU. 0 falls back to `r_SceneReferredWriterClamp` alone. |

Why a second ceiling next to the writer clamp. The writer clamp is a fixed number in **exposed**
units, so the real-world luminance it implies moves with the aperture: about 1.1e9 cd/m2 at a
midday EV, 1.5e7 at the camera's shipped manual setting, 1.6e5 at a night one. It gets *tighter*
as the camera opens up. That is correct for an overflow guard and wrong as physics, and "anything
expressed against a fixed number in exposed units is a display-referred number in disguise" is a
fault this pipeline has now found three times. This one is converted and pre-exposed on the CPU
instead, so the disc means the same real brightness at every aperture, and the writer clamp is
still applied on top so the fp16 target can never be overrun.

It bounds an **approximation** and should be read as one. The dome has no sun sprite at all - what
looks like the sun *is* the Mie forward-scattering lobe, whose peak is unbounded in the time of
day's `Sun anisotropy factor` by construction (at the shipped -0.997 the peak is four stops under
the real disc; at the slider's limit -0.9999 it is fifty times over, and that is the `Inf` the
writer clamp exists for). Capping it at disc radiance still spreads solar-disc luminance over
degrees. The real cure is a physical asymmetry factor plus a real sun sprite, which is a content
change and is not shipped.

### r_SceneReferredWriterClamp

| | |
| --- | --- |
| Default | 32768 (2^15) |
| Purpose | The ceiling every scene-referred **writer** is held to, in exposed engine units, and the ceiling the 709 -> AP1 conversion enforces on the whole HDR target. Active only while the scene-referred path is on (stage 2 and up). 0 disables both the clamps and the guard. |

A **format** bound, not a look. The HDR target is fp16 and stops at 65504. Two writers can exceed
that once the pre-exposure multiplies them up:

- the procedural sky's **Mie forward-scattering peak**. There is no sun sprite in the sky pass -
  what reads as the sun *is* `pow(miePart_g2_1 + miePart_g_2 * cosine, -1.5)`, which diverges as
  the view direction meets the sun. Stock CRYENGINE never noticed, because the tone map's exposure
  divided it down before anything looked at it.
- **emissive materials**, authored in kcd/m2, at a night pre-exposure of a couple of thousand.

An `Inf` in the buffer is not a bright pixel: nothing downstream reads single texels, everything
averages. One `Inf` takes a whole bloom downsample block, a whole glare threshold neighbourhood,
or - through the meter's log mean - the whole exposure loop. Each writer is clamped where it is,
and `ExecuteSceneReferredConversion` enforces the same ceiling on the entire target as a second
line (NaN reads as black, `Inf` and anything over reads as the ceiling), because the writer list
can never be proved complete.

2^15 rather than 2^16: 65536 is not representable in fp16, so a writer clamped "at 2^16" would
still store `Inf`. 2^15 leaves one doubling of headroom for the blends that follow. In stops it is
17.5 over mid grey, against the camera's own **Sensor Clip** at 8 - so the buffer can hold nine and
a half stops more than the sensor keeps, and seven more than the display transform can show at all
(its ACEScct LUT domain ends at +10.3 stops over grey). That headroom is for the lens, which runs
upstream of both and does need the real number. Setting this to 0 is the way to *see* the
overflow it exists to prevent (a flat white "bun" where the sun should be, and sun shafts over the
whole screen).

The guard sits in the `else` of `r_SceneReferredDebug 2`, so that mode still shows texels that
arrive broken rather than texels this pass already repaired.

### r_SceneReferredMeterHistogram

| | |
| --- | --- |
| Default | 1 |
| Purpose | **How** the camera's AUTO mode meters, while the scene-referred path is active (stage 2 and up). |

`1` - the **64-bin log2 luminance histogram**. A compute pass over the quarter-res exposed frame
bins every texel by how many stops it sits above or below mid grey (-14 to +18, half a stop per
bin), weighted by the camera's **Metering Mode** and with sky texels (quarter-res linear depth at
the far plane) multiplied by the camera's **Sky Weight**, and the camera takes the log-mean of the
percentile band between **Metering Band Low** and **Metering Band High**. The `r_HDRDebug 1`
histogram line prints the sky's share of the frame and, after the weight, of the meter.

`0` - the shipped **whole-frame log-mean** of the albedo-divided illuminance estimate. Kept as the
A/B reference and as the fallback if the compute pass ever misbehaves. On `0` the camera's
Metering Mode and metering band do nothing, and the meter's own 14-stop ceiling is back in force.

The difference is a *statistic*, not a constant. A geometric mean is shifted by
`f * log2(V_hot / V_bg)` for a fraction `f` of the frame - **linear in area fraction** - so it is
nearly blind to the sun (0.025 % of a 50 mm frame, 0.0035 stops) and violently sensitive to the
sky (half the frame). Outdoors that put 74 700 lux on mid grey when the subject was lit by
100 000, and the whole picture landed in a 2.5-stop band below grey, in the toe of the output
transform - which is why it read as *dark and flat with no sun/shadow separation*. A percentile is
robust to that by construction; no amount of clamping can make a mean robust to it.

Two consequences worth stating:

- **What is metered changed.** The histogram meters **luminance**. The old meter divided the
  G-buffer albedo out to estimate illuminance and *fabricated* a 0.2 albedo for every pixel with
  no albedo - sky, emissive, everything forward-rendered - which over-reads by 1.6 to 3.2 stops
  outside midday sun. That fabrication no longer exists and no longer matters. The meter is now a
  **reflected** meter, like the one in a real body; what keeps the calibration is the *target*,
  not the quantity, because a correctly exposed 18 % card still lands on 0.18.
- **The meter can no longer run away.** `log2(+Inf)` lands in the top bin, so an overflowed texel
  gets a *position* and no *magnitude*, and the band discards it. Where the old clamp had to give
  an outlier a value - and therefore a vote - the histogram gives it only a place in the queue.

Two existing cvars change what they mean while the switch is on:

- **`r_HDRDebug 1`** prints a scene-referred line instead of the measured-EV line - the EV100 the
  camera actually applied, the EV the meter read (ISO 2720 incident form, C = 120*pi), and the raw
  pre-exposure scale. The gap between the two EVs is the exposure error, which is what the
  camera's AUTO mode drives to zero. Two further lines lay the AUTO loop out end to end - the raw
  meter reading. On the histogram meter those two lines are the **histogram itself**, drawn as a
  64-character bar (one character per bin, log-scaled against its own peak) with the metering
  mode, the window and the bin width; and beside it the band's two edges in cd/m2, the exposure
  they were measured at, the target EV they ask for and the EV the camera settled on. A spike hard
  against the right edge is the sun in the top bin, which the band discards, and that is the
  point. On `r_SceneReferredMeterHistogram 0` they are the old end-to-end log-mean lines instead -
  raw reading, the pre-exposure it is divided by, the absolute illuminance, the target EV and the
  applied EV, plus the meter's saturation ceiling.
  That is the pair of lines to screenshot if AUTO ever misbehaves;
  `docs/SceneReferredCalibration.md` section 0 says how to read them.
  It also gains a **skybox unit line** on both paths: the authored "Skybox / Intensity (lux)", the
  emittance the renderer is actually using in cd/m2, and the illuminance that implies
  (`E = pi * L`). With correct units the ratio reads `1.00x`; on the stock path a textured skybox
  reads `10.00x`. Flipping the camera's `Scene Referred` property with that line on screen is the
  one-look confirmation of the skybox scale fix.
- **`r_HDREyeAdaptationSpeed` / `r_HDRRangeAdaptationSpeed`** no longer affect the picture: the
  engine's adaptation pass still runs (screen-space reflections and the film grain bind its
  textures) but its exposure is not consumed. Use the camera's `Auto Exposure Response Time`
  instead. `r_HDREyeAdaptationMode` likewise stops selecting anything - the scene-referred branch
  is chosen ahead of it, which is the point of S0's D14 work.

### r_SceneReferredExportSequenceNaming

| | |
| --- | --- |
| Default | 1 |
| Purpose | How a **sequence** from `rec_CaptureEXR` is numbered (single frames always continue from the first free number on disk). **0** restarts at `000000` on every arm - the original behaviour, and a second take into the same folder and prefix overwrites the first. **1 = continue**: start at the first free `<prefix>.%06d.exr` in the folder; nothing on disk is overwritten and takes number on. **2 = timestamp**: the prefix becomes `<prefix>_YYYYMMDD_HHMMSS` and numbering starts at zero - one folder, one sub-name per take. The armed line in the log says which number the take starts from. |

### r_SceneReferredExportTap

| | |
| --- | --- |
| Default | 0 |
| Purpose | **Which** frame `rec_CaptureEXR` writes. **0 = graded**: the value `HDRFinalPass` has immediately before the output transform - white balance, CDL, look LUT, bloom, sun shafts and vignette applied - handed back to linear ACEScg. This is the acceptance instrument: the only tap for which "apply the same ODT elsewhere and compare" tests the output transform instead of every operator in front of it. **1 = negative**: the HDR target as it enters the tone map, exposed and in ACEScg but ungraded, unvignetted and un-composited - the file to take into a colour suite. They are two different artefacts, not two settings of one. |

### r_SceneReferredExportEncoding

| | |
| --- | --- |
| Default | 0 |
| Purpose | What the exported EXR claims to be. **0 = ACES2065-1**: AP0 primaries, converted from AP1 during the write, tagged with AP0 `chromaticities` **and** `acesImageContainerFlag`. An untagged EXR in an ACES project is assumed to be ACES2065-1, so this file imports correctly with the operator doing nothing. **1 = ACEScg**: the buffer byte for byte, AP1 `chromaticities` and never the container flag - that flag asserts ST 2065-4 conformance, which is a claim about AP0 data. Costs a per-clip input transform in Resolve; right for a comp pipeline working in AP1. |

### r_SceneReferredExportCompression

| | |
| --- | --- |
| Default | 3 |
| Purpose | EXR codec: 0 none, 1 RLE, 2 ZIPS (one scanline per block), 3 ZIP (16 scanlines - the CG default), 4 PIZ. ZIP roughly halves the disk rate for a cost that is already on a worker thread. None is for when the disk is fast and the CPU is not, and for reading a file with a hex editor. Lossless compression makes the file size content-dependent, so a frame that compresses badly is a frame the writer takes longer over. |

### r_SceneReferredExportFixedStep

| | |
| --- | --- |
| Default | 0.0333 (30 fps) |
| Purpose | The frame time a capturing **sequence** forces; `t_FixedStep` is saved on start and restored on stop. Outside the editor nothing else locks frame time - `capture_frames` does not, whatever its name suggests - so without this a sequence is one file per rendered frame at whatever rate the machine managed, and N frames is not N/fps seconds. An EXR sequence is a timed artefact or it cannot be conformed. 0 = leave `t_FixedStep` alone and accept that the result has no cadence. |

### r_SceneReferredExportSubFrames

| | |
| --- | --- |
| Default | 1 |
| Purpose | How many renders a capturing **sequence** averages into one file. 1 = one render per file, as before. With N > 1 the N renders are spread evenly over the time the camera shutter is open and averaged in linear ACEScg, after motion blur and before bloom, the glare family and the tone map, which then run once on the average. Motion blur becomes an integral over the shutter (rotation, curved paths, shadows, reflections and particles included), and because every render carries its own sub-pixel offset the file is anti-aliased - a one-render EXR has no anti-aliasing at all, its tap sits ahead of PostAA. Latched when the capture starts; `rec_CaptureEXRFrame` ignores it. |

What it does to the session while it runs, all restored on stop:

- **Time.** `t_FixedStep` changes every frame: `shutter / N` between the renders of one file, one
  long step over the closed part of the shutter, and three renders after that long step which are
  not summed (a physics body is drawn one frame behind the step that moved it, so the long step
  must be out of every object's history before the sum starts). A file therefore costs N + 3
  renders, and exactly `r_SceneReferredExportFixedStep` of scene time. `t_Smoothing` is held at 0,
  and so is `sys_physics_enable_MT`: physics is stepped by the main thread, because the physics
  thread answers a step that takes longer to compute than the time it stands for with a step of
  20 ms, which throws every body forward in the middle of an exposure.
- **Step size.** Every step is a whole number of physics time granules (`p_time_granularity`,
  0.1 ms), because the physics world rounds each step to that and would otherwise run fast or
  slow. 1.25 ms becomes 1.2 and 1.3 in turn, each render weighted by its own step, and the
  pattern is the same in every file. No step is shorter than 0.2 ms: the main thread's physics
  update does nothing with a frame of 0.1 ms or less. N is therefore limited to
  `shutter / 0.2 ms` - 100 at 1/50 s, 20 at 1/250 s - and lowered with a log line if asked for
  more.
- **Shutter.** The Cinematic Camera's Shutter Denominator; without a camera,
  `1 / r_MotionBlurShutterSpeed`. A shutter longer than the frame is refused. A shutter as long
  as the frame has no closed part and costs exactly N renders.
- **Motion blur.** Each render blurs over its own step only, to close the gap to the next one. With
  the camera's motion blur off the renders are summed as they are, which shows as N separate
  copies on anything that moves more than a pixel per step.
- **Jitter.** The projection offset and the lens model's tap phase step with the render and repeat
  in every file, so both converge inside a file and do not flicker from file to file.

The capture **stops and says why** when the time step it finds is not the one it planned - the
game was paused by something that also stops the timer, or something else writes `t_FixedStep`
(a TrackView sequence with a TimeWarp or FixedTimeStep track does, every frame).

Not covered: effects that advance per rendered frame rather than per second - SVOGI updates,
temporal filters, the depth of field focus smoother - run N + 3 times as often per second of scene
time. Depth of field is the real-time gather in every render unless
[`r_SceneReferredExportPupil`](#r_scenereferredexportpupil) is on.

### r_SceneReferredExportPupil

| | |
| --- | --- |
| Default | 0 |
| Purpose | Depth of field of a sub-frame capture by sampling the aperture. 0 = every render keeps the real-time depth of field. 1 = each of the N renders of `r_SceneReferredExportSubFrames` is taken through its own point of the lens opening, so the average is an integral over the lens: what is behind a blurred foreground is seen, edges have no gather artefacts, and the blur is not limited by the gather's reach. Latched when the capture starts; does nothing with one render per file. |

Needs the Cinematic Camera's Lens Model depth of field: focal length, aperture, focus distance and
sensor come from it, and the blur has the size the real-time path gives the same lens. Without it
the capture says so in the log and the renders are not moved.

- **How.** The camera is moved inside the lens opening and given an off-centre frustum that keeps
  the focus plane where it was - what the stereo renderer does for an eye. The previous frame's
  camera is moved to the same point, so the motion vectors carry no parallax. Culling, shadows and
  recursive passes keep the camera on the lens axis.
- **Points.** N points spread evenly over the opening, through the same mappings as the gather's
  taps: the iris polygon with its blade count, curvature and rotation, or the shape mask. The same
  set in every file, in a fixed shuffled order, so that a point's place in time says nothing about
  its place on the lens.
- **What each render keeps.** A depth of field of `1 / sqrt(N)` of the size, which is the disc one
  point stands for; it closes the gaps between the N copies. At 16 points that is a quarter, at 64
  an eighth. Use 64 or more for a large blur; 16 is already free of the gather's edge artefacts.
- **Cat-eye.** Applied in the sum: a render counts at a pixel as far as its point of the opening
  clears the lens barrel there, with the gather's own barrel and field vector. Behind the focus
  plane the clipped side is the one the real-time path clips; in front of it the blur is
  point-mirrored, as through a real lens (the real-time gather uses one orientation on both
  sides). The same holds for a shape mask.
- **Not sampled.** Coma, astigmatism, spherical and axial chromatic aberration and field curvature
  are off in such a capture, and the log says so once. Edge softness, the anamorphic squeeze and
  the sprite bokeh stay.
- **In the file.** `rec/pupilSampling = 1`.

Limits: an object that is entirely outside the frame is still culled, so a strongly blurred
foreground does not reach in from beyond the frame edge (the real-time path has the same limit).
Screen-space effects that read the previous render - reflections, temporal filters - read one
taken through another point of the lens.

### r_ShaftAtmosphereCondition

| | |
| --- | --- |
| Default | 1 |
| Purpose | Gives the screen-space sun shafts an **atmospheric condition** on the scene-referred path: the composite is scaled by `cond = 1 - exp(-sigma_s * L_ref)`, where `sigma_s` is the per-metre scattering coefficient of the fog system in force at the camera. 0 = off, the authored amount as-is. Ignored off the scene-referred path. |

A crepuscular ray is single scattering, `L = INTEGRAL sigma_s * p(theta) * E_perp * V dx`. CE's
screen-space effect carries no `sigma_s` at all, so it paints rays on a bone-dry cloudless day at
whatever the level authored. Clear air to fog is a factor of 50-1000 in `sigma_s`, and nothing in
the pass carried any of it — a 100 m beam in clear air is about **4 %** of the sky it is drawn
against, which is why nobody ever sees one.

`sigma_s` is taken from the fog constants already published on the render thread every frame
(`SRenderViewShaderConstants`): the **volumetric fog** height-density term when `e_VolumetricFog`
is on, the **legacy global fog** term otherwise. Both are `log2(e) * sigma` at the viewer's
height, and both come from the editor's density through the same `x 0.01`, so the density slider
*is* a visibility in metres. See `SceneReferredCalibration.md` §3 for the table.

`SunShafts_RaysAmount` keeps its meaning and gains a better one: it is now the **maximum**, reached
in fog. The condition only ever scales down.

**The escape hatch, and why there is one.** A shipped level that authored zero fog and relied on
the amount alone loses its shafts entirely at `1`. That is the intended correction, but "let it
break where you can see it" is not "break it with no way back", and the lens-preset layer will
eventually want a deliberate non-physical shaft. `0` is the honest way to say *this scene is not
obeying the atmosphere*.

Read the result with `r_HDRDebug 1`, which prints the line
`shafts: sigma_s X /m (visibility ~Y km), condition Z (x), rays amount A -> effective B`.

**Known limits, on the record:** the density is the one at the **camera**, not along the beam (a
camera above a ground-fog layer reads as clear); local fog volumes never reach the global
parameters, so they create no shafts; and there is still no occluder test — the mask remains a
brightness-and-depth heuristic.

### r_ShaftAtmosphereRefLength

| | |
| --- | --- |
| Default | 500 (metres) |
| Purpose | `L_ref` for `r_ShaftAtmosphereCondition`: the reference beam length the scattering coefficient is integrated over to turn a density into a 0..1 condition. Longer = shafts appear in thinner air; shorter = they need more fog. 0 suppresses the shafts entirely. |

**This is a calibration constant, not a derived one — the one invented number in the feature.** It
stands in for a path length a screen-space effect cannot know. The shaft mask is depth-weighted
(`Sunshafts.cfx`), so its sources are structurally the far half of the frame, and 500 m is a
defensible reference beam for an exterior scene. It is unmeasured; `SceneReferredCalibration.md`
§3 says so and holds the procedure.

Why it has no precedent to follow: screen-space shafts have no physical formulation anywhere to
borrow a value from — UE, Frostbite and CE all treat the amount as an art parameter. The physics
being approximated is standard; the mapping from it onto a screen-space radial blur is not, and
cannot be.

### r_DepthOfFieldMode

| | |
| --- | --- |
| Default | 1 |
| Purpose | Selects the DOF implementation. 1 = pure gather. 0 = hybrid: the same gather runs first, then a highlight splat layer (sprite bokeh) is added on top of it. |

Driven by the component's **Use Sprite Bokeh** property (on -> 0), saved and restored around
the camera being active. Setting it to 0 from the console is an equally valid way to reach the
hybrid path — the shape texture follows the effective cvar, not the property.

### r_DepthOfFieldBokehShapeStrength

| | |
| --- | --- |
| Default | 1.0 |
| Range | input clamped to 0.25-4.0, then the resulting exponent is clamped to 0-1 |
| Purpose | Reach of the **blade curvature** in the bokeh outline, applied to both the gather taps and the splat's polygon. The iris exponent is `1 - curvature * p * strength`, where `p` is the pupil scale (the opening radius relative to the lens wide open): exponent 0 = perfect circle, 1 = the exact polygon. 1 = physical: a curved blade's arc bulges exactly as far as the opening allows. Above 1 keeps curved blades round further down the stops; below 1 sharpens them into the polygon sooner. |

A real iris opening is the intersection of its blades and is therefore always **convex**, so
nothing may push its corners past the true polygon. The old 2-4 range did exactly that: the
radius function is normalised to the edge midpoints, so a corner sits 8% out for an octagon but
**2.0x** out for a triangle, and an exponent of 2 gave that triangle 4x-radius spikes - a
concave cloverleaf instead of an aperture.

Not overwritten by the plugin; tune it from the console at any time. Blade Curvature feeds the
same exponent: straight blades (curvature 0) stay the exact polygon at every aperture, curved
blades round off in proportion to how far the iris is open. This replaces the old f/1.2 - f/2.8
formation window, which was an approximation of the same curve for a single fast lens and
wrongly forced the exact polygon on **every** lens above f/2.8. Curvature's other half is the
polygon's **edge softness** in the splat (0.06 pupil-radius units when fully curved, 0.015 when
fully straight), which is what makes a straight blade read as sharper without deforming the
silhouette.

### r_DepthOfFieldResolutionScale

| | |
| --- | --- |
| Default | 0 |
| Purpose | Internal resolution of the hybrid splat pass (`r_DepthOfFieldMode 0`). 0 = half-resolution quad grid (cheapest; highlight selection at 2x2 pixel granularity). 1 = native-resolution grid, every native pixel its own splat candidate (sharpest highlight selection; ~4x the DOF vertex work, ~12M vertices at 1080p, early-outs keep the surviving work sparse). 2 = reserved for a native-resolution gather as well; currently behaves as 1. |

Splat energy is normalised per grid tier, so the same Highlight Splat Gain deposits the same
energy at any of these settings.

### r_HDRVignetteAmount

| | |
| --- | --- |
| Default | 0.0 |
| Range | clamped to 0.0-4.0 in use |
| Purpose | Strength of the tone map stage's vignette map. 0 = off (default), 1 = the stock map, 2 = deepened. |

**Overwritten every frame while a cinematic camera is active** (result of Vignette Amount +
Vignette Aperture Link), in edit mode as well as in game mode.

### r_LensDistortion

| | |
| --- | --- |
| Default | 0.0 |
| Range | clamped to -0.9-0.9 in use |
| Purpose | Radial lens distortion in the final composite (PostAA). Positive = barrel, negative = pincushion / wide-angle correction. |

**Overwritten every frame while a cinematic camera is active** (result of Distortion +
Distortion Focal Link; that result is already multiplied by 0.35, so the written value stays
within +/-0.35), in edit mode as well as in game mode.

### r_LensChromaticAberration

| | |
| --- | --- |
| Default | 0.0 |
| Range | clamped to 0-1 in use |
| Purpose | Lateral chromatic aberration in the final composite (PostAA). Magnification depends on wavelength, so red is sampled at a slightly larger radial scale than green and blue at a slightly smaller one: high-contrast edges pick up a red/orange fringe on the outer side and a blue/cyan one on the inner, zero at the centre and growing toward the frame edges. Applied AFTER the distortion and squeeze remap, so it follows the picture those produce instead of fighting them; green and every other tap in the composite stay on the remapped coordinate. 0 skips the two extra samples entirely. |

**Overwritten every frame while a cinematic camera is active** (the Chromatic Aberration lens
property, passed through as authored), in edit mode as well as in game mode.

### r_LensLetterbox

| | |
| --- | --- |
| Default | 0.0 |
| Purpose | Aspect ratio to letterbox the final frame to (PostAA): black bars top and bottom when the frame is wider than the viewport. 0 = off. The visible band is `viewportAspect / letterboxAspect` of the frame height, hard-edged like a real gate mask. A **negative** value is the squeezed presentation (Cinematic Camera "Show Squeezed Frame"): the same band is stretched vertically to fill the viewport instead of masked - the raw anamorphic negative, where the whole picture carries the squeeze. |

**Overwritten every frame while a cinematic camera is active**, in edit mode as well as in game
mode: the desqueezed anamorphic format aspect (`sensorWidth * Squeeze / sensorHeight`) while
that format is wider than the viewport, 0 otherwise. Setting it by hand for a plain 2.39:1 mask
therefore only sticks while no cinematic camera is driving the render state.

### Viewfinder overlays

Nine cvars drive the viewfinder overlays drawn at the end of the PostAA composite. They are
**overlays: never part of the picture**, and they are **overwritten every frame while a
cinematic camera is active** (from its Viewfinder property group), in edit mode as well as in
game mode - so setting them by hand only sticks while no cinematic camera is driving the render
state. The plugin restores the pre-activation values when the camera stops driving.

| Cvar | Type | Default | Purpose |
| --- | --- | --- | --- |
| `r_LensGuides` | int (bitmask) | 0 | Framing guides: 1 = rule of thirds, 2 = centre cross, 4 = action safe (90%) + title safe (80%) rectangles, 8 = aspect framing guide. 0 = off. |
| `r_LensGuideAspect` | float | 2.39 | Target aspect for the framing guide (bit 8): the band of that aspect centred in the viewport is outlined and the outside is shaded. |
| `r_LensGuideOpacity` | float | 0.6 | Line opacity, 0-1. The shading outside the aspect band is half of it. |
| `r_LensPeaking` | float | 0.0 | Focus peaking strength. Edge response inside the depth of field is tinted with this weight. 0 = off. |
| `r_LensPeakingNear` | float | 0.0 | Near limit of the in-focus band, metres. Pushed by the component from its thin-lens DOF bounds, every frame. |
| `r_LensPeakingFar` | float | 0.0 | Far limit of the in-focus band, metres. |
| `r_LensPeakingColor` | int | 1 | 1 = red, 2 = green, 3 = blue, 4 = yellow, 5 = white. |
| `r_LensPeakingDebug` | int | 0 | Focus peaking diagnostic. 1 = paint the in-focus band as a solid tint (edge response ignored), 2 = paint the linear scene depth as a grey ramp (black at the camera, white at twice the far limit) with the band tinted. Needs `r_LensPeaking` above 0. |
| `r_LensOverlays` | int | 1 | Master switch for ALL viewfinder overlays (guides + peaking). |

**`r_LensOverlays 0` is the recording kill switch**: it forces the guide bitmask and the peaking
strength to zero in the renderer, so no overlay can reach the frame regardless of what the other
eight cvars or the component's properties say. The component itself sets it to 1 only while
`gEnv->IsEditing()` is true or its **Overlays In Game Mode** property is on, so a recording made
in game mode is clean by default.

The near/far limits are pushed every frame whatever the peaking strength, so switching
`r_LensPeaking` on from the console while a cinematic camera is active finds a real band.
Without a camera driving them both limits stay 0, which the renderer reads as "no band" and
widens to the whole depth range rather than tinting nothing.

### r_MotionBlurShutterSpeed

| | |
| --- | --- |
| Default | 250.0 |
| Purpose | Motion blur exposure time as 1/x seconds. |

Driven by the plugin while the component's **Enable Motion Blur** is on: set to the Camera Body
`Shutter (1/x s)` denominator (1/50 = the classic 180 degree film look), restored when the
camera stops driving. `r_MotionBlur` is set to 2 if it was 0.

Two stock limits are lifted for the same time and restored with it, so that a slow shutter
actually shows: `r_MotionBlurCameraMotionScale` is raised to 1 (default 0.2; it caps the length
of the camera blur at that fraction of 1/20 of the screen, about 19 px at 1080p), and
`r_MotionBlurMaxViewDist` is raised to 100 (default 16; objects farther than this many metres
do not blur). Both are only raised, never lowered: a larger value set from the console stays.

### r_MotionBlurMethod

| | |
| --- | --- |
| Default | 0 |
| Purpose | Motion blur filter: 0 stock, 1 v2. |

Set to 1 by the plugin when the camera starts driving the motion blur and restored with the
other motion blur cvars. It is set once, not held: type `r_MotionBlurMethod 0` while the camera
is active to compare with the stock filter.

The v2 filter measures everything in pixels, so both axes blur alike; works on 32 pixel tiles
that carry a second direction; skips tiles that do not move; keeps a sharp background behind a
moving object and a sharp object in front of a moving background with a depth tolerance that
grows with the depth. Its reach is `r_MotionBlurMaxLength`, and `r_MotionBlurCameraMotionScale`
does not apply to it. `r_MotionBlurQuality` 0 / 1 / 2 takes 6 / 8 / 12 sample pairs per direction.

The trail lies behind the object, as on film: it ends where the object is in this frame and
covers where it came from while the shutter was open.

When the shutter is open longer than a frame, every frame is blurred over its own time step and
the frames of the shutter time are averaged, so the trail is the path that was really taken,
curved or not. The frames are kept in eight textures of the size of the HDR target (16 bit
float, about 130 MB at 1080p), created the first time they are needed; when the shutter time
is longer than seven frames a texture holds the mean of several frames in a row. The history
starts again when the view turns by more than 30 degrees in one frame. An EXR capture that
averages sub-frames does not use it.

The textures of the v2 filter, of its half resolution path and of the frame history are each
given back when they were not used for 120 frames, and created again when they are needed.

### r_MotionBlurMaxLength

| | |
| --- | --- |
| Default | 0.05 |
| Purpose | Longest trail of the v2 filter, as a fraction of the picture width (96 px at 1920). |

### r_MotionBlurPostFilter

| | |
| --- | --- |
| Default | 1 |
| Purpose | Small filter after the v2 motion blur that removes the checkerboard of its two sample phases. |

Only mixes pixels that are both blurred; a sharp pixel next to a smear is left as it is. Set to 0
to see the raw sample pattern.

### r_MotionBlurHalfRes

| | |
| --- | --- |
| Default | 0 |
| Purpose | The v2 filter works at half resolution where the trail is long. |

Applies to 32 pixel tiles whose trail reaches more than 16 pixels to either side; shorter trails
and still tiles are filtered at full resolution as before. Inside such a tile a pixel that does
not move itself keeps its full resolution colour, and only what smears over it comes from half
resolution. What is lost is detail across the direction of motion inside the blurred object: a
one pixel line that runs along the motion comes out two pixels wide and fainter. Where a fast
object passes over a still background, a line one or two pixels wide along the edge the trail
starts from keeps the background unblurred. Off by default; `r_MotionBlurDebug 1` tints the tiles it
applies to blue.

### r_MotionBlurDebug

| | |
| --- | --- |
| Default | 0 |
| Purpose | Debug views of the v2 filter. |

1 tile class (green uniform, yellow one direction, red two directions, untouched = still; tinted
blue where `r_MotionBlurHalfRes` filters at half resolution),
2 length of the primary (red) and secondary (green) tile velocity, 3 foreground opacity,
10 test pattern: every pixel pans horizontally at the full length, 20 test pattern: roll about
the picture centre, 30 test pattern: only what is nearer than 10 m pans (a moving object over a
still background), 40 test pattern: only what is farther than 10 m pans (a tracked object over a
moving background). The test patterns replace the real velocities, so they blur a picture that
stands still, and they add to a view: 21 shows the tile classes of the roll.

### r_DepthOfFieldGatherMethod

| | |
| --- | --- |
| Default | 0 |
| Purpose | First gather of the Lens Model depth of field: 0 the 11x11 grid kernel, 1 v2. |

The camera sets it to 1 once when Lens Model DOF starts driving and puts the old value back
when it stops. It is not held every frame, so typing `r_DepthOfFieldGatherMethod 0` while the
camera is active compares the two. Without the lens model the cvar does nothing.

What v2 does differently: tiles in focus are copied and tiles without foreground skip the near
loop; the 121 taps are a centre and five rings that read a quarter and an eighth resolution
level of the layers when the disc is large; blurred background shows around a less blurred
surface; what lies behind a blurred foreground is filled in; and a disc of up to a pixel and a
half is drawn at full resolution. The sprites and their energy split are untouched.

### r_DepthOfFieldGatherMaxCoC

| | |
| --- | --- |
| Default | 16 |
| Purpose | Largest circle of confusion the v2 gather reaches, in gather units (about 4 px of radius per unit at 1080p). |

Never below `r_DepthOfFieldLensModelMaxCoC`, at most 32. The stock gather keeps its own cap.

### r_DepthOfFieldGatherFeatures

| | |
| --- | --- |
| Default | 31 |
| Purpose | The parts of the v2 gather, as a sum, for comparing them one at a time. |

1 tile classes, 2 coarser levels of the layers, 4 blurred background around a less blurred
surface, 8 fill behind a blurred foreground, 16 full resolution kernel for small discs,
32 fewer taps (49 for 121) in tiles whose background is evenly blurred and has nothing in front
of it. 32 is not part of the default: it needs 1 and 2, and is there to be compared.

### r_DepthOfFieldGatherDebug

| | |
| --- | --- |
| Default | 0 |
| Purpose | Debug views of the v2 gather. |

1 tile class: grey in focus (copied), blue foreground, green background, red added where the
far circles of a tile differ. 2 what the tile holds as a share of the reach cap: red largest
near circle, green largest far circle, blue smallest far circle.

## Diagnostic

### r_SceneReferredExrSelfTest

| | |
| --- | --- |
| Default | 0 |
| Purpose | Self-test for the EXR writer. Set it to 1 and the renderer writes a 4x4 half EXR into the user folder, reads it back with tinyexr's own loader, and logs whether the pixels round-tripped **exactly** (half in, half out - there is no conversion on this path, so anything short of exact is a bug) and whether all three header attributes survived the write. The second half is the one that matters: every piece of camera metadata in an exported frame depends on tinyexr's writer really emitting custom attributes. The test runs on the transition to non-zero. |

### r_DepthOfFieldBokehQuality

| | |
| --- | --- |
| Default | 0 |
| Purpose | 0 = normal (bokeh shape driven by the `Dof_User_ApertureBlades` / `Dof_User_FNumber` params). **N >= 3 = force mode**: an N-blade polygonal kernel at full blend and fully curved blades, independent of any game code. 3 (triangle) is the easiest way to verify the kernel shape is live. |

The force mode also keeps the polygon kernel when a shape mask would otherwise take over —
diagnostics outrank the mask. Kernel parameter changes are logged as
`[DOF] kernel blades=N fNumber=X`, with `(FORCED)` appended in force mode.

### r_DepthOfFieldSpriteBokehDebug

| | |
| --- | --- |
| Default | 0 |
| Purpose | Diagnostic for the hybrid sprite bokeh splats (`r_DepthOfFieldMode 0`). 1 = every surviving splat is drawn as its raw shape mask at full strength, skipping the energy normalization, so the silhouette (texture x iris polygon) becomes unmissable. 0 = off. |
| 2 — sources | The **source budget's** report, once a second, in the log. Does not touch the picture. Five or six lines: how many grid cells the splat would draw with no budget (`SOURCES: raw sources = N of the W x H grid` — over the highlight threshold, disc at least a pixel across, faded in), how many of them the budget could afford a shaped disc for and at what **cutoff**, how much of the source excess was handed back to the gather instead, an `in picture terms:` line translating that cutoff into brightness, the sky weight and what head start it gives a scene source, and the splat's **GPU milliseconds** — so the population and its cost are on adjacent lines. The cutoff is a value on the cell's **excess over the highlight threshold** (the weight the controller ranks by), **not** an absolute luminance — do not read it as stops over mid grey. The `in picture terms:` line is the one in stops: it prints the threshold, the brightness a cell needs to keep a shape (`threshold + cutoff`) and the brightness at which its shape is full (`threshold + 2 x cutoff`), each in stops over the mid grey in force. The milliseconds come from the render pipeline profiler and therefore need `r_profiler 1` (or `r_DisplayInfo 3`); without it the line says the profiler is not recording. |
| 3 | Both of the above. |

### r_DepthOfFieldSpriteBokehMaxSources

| | |
| --- | --- |
| Default | 256 |
| Purpose | **Source budget** for the hybrid sprite bokeh (`r_DepthOfFieldMode 0` = the camera's **Use Sprite Bokeh**). The splat draws one sprite per grid cell above the highlight threshold, and a threshold does not bound a population: in a physically lit frame "+2 stops over mid grey" is most of a sunlit image, and each of those cells rasterizes a disc of up to `r_DepthOfFieldLensModelSplatMaxCoC` native pixels into two blended fp16 targets. This is the largest number of cells that may draw a shaped disc in one frame. |
| Who wins a slot | The N brightest, by their excess above the threshold, with SKY de-prioritised — see `r_DepthOfFieldSpriteBokehSkyWeight`. |
| Where the rest of the light goes | Back into the **gather**. A cell that cannot afford a disc keeps its excess in the layers the gather is about to blur, so it loses its iris SHAPE and keeps its light, spread the way a lens spreads unshaped defocused light. Nothing darkens when the budget binds, and a one-stop crossfade at the cutoff means nothing pops while panning. |
| When it does nothing | Whenever the population already fits: the cutoff decays to 0 and both the downscale's energy split and the splat are bit-identical to the un-budgeted pass. In force on both exposure paths (Scene Referred on or off) — the same shader and the same grid run on both. |
| Hard cap | **4096**, clamped at the consumer, and **0 does not mean unlimited** (0 or less means the cap). A budget whose top end can hang the editor is not a budget — the lesson `r_HDRDiffractionMaxSources` learned on 2026-09-05. A clamped value is said out loud in the debug report rather than swallowed. |
| Measuring | `r_DepthOfFieldSpriteBokehDebug 2`. |

### r_DepthOfFieldSpriteBokehSkyWeight

| | |
| --- | --- |
| Default | 0.25 |
| Purpose | How hard a **sky** cell competes for `r_DepthOfFieldSpriteBokehMaxSources`. A sky is enormous, sits at infinity so its discs are the largest and most expensive in the frame, and is routinely two to five stops over mid grey; on equal terms it takes every slot and the practicals in the scene lose their bokeh. A cell at the **far plane** enters the energy cutoff with its excess multiplied by this weight. |
| It is a PRIORITY, not a brightness | Nothing here scales light. A sky cell that **wins** draws its full shaped disc; one that **loses** keeps every bit of its excess in the gather. The frame's total light is identical at every value — only who gets a *shape* changes. |
| Range | 0 … 1. **1 = sky and scene competing on equal terms.** |
| Sky test | Linear depth at the far plane (`>= 0.9999`), on all four of the cell's native texels. The same test the wave glare's budget and the camera's metering histogram use. |

### r_DepthOfFieldSpriteBokehFadeCoC

| | |
| --- | --- |
| Default | 1.0 |
| Purpose | Circle of confusion (gather units; 4 px of disc radius, i.e. 8 px of diameter, per unit at 1080p) at which a hybrid sprite bokeh splat reaches full strength. Splats fade in over one third to one times this value and are skipped below it. The gather's halo loses energy as a highlight approaches focus while an energy-conserving splat only gets brighter per pixel, so without the fade a small sharp silhouette floats on an already-converged light and then vanishes in a single frame. Lower it to keep shapes on smaller discs, raise it if shapes still pop near focus. The splat also sizes itself from the gather's own CoC texture, so both paths agree on how far out of focus a highlight is. |

### r_DepthOfFieldCatEyeBarrel

| | |
| --- | --- |
| Default | 1.05 |
| Purpose | Tuning for the field-dependent pupil (the **Cat-eye** lens property). Radius of the mechanical barrel opening that clips the pupil off axis, expressed in wide-open pupil radii. 1.0 makes the barrel exactly the wide-open pupil, which is the harshest clipping; above 1 the barrel is wider than the glass, so the corners keep more of their pupil. Shared by the gather, the splat and the tonemap through one derivation, so changing it moves all three together. |

### r_DepthOfFieldCatEyeReach

| | |
| --- | --- |
| Default | 1.0 |
| Purpose | Tuning for the field-dependent pupil (the **Cat-eye** lens property). How far the barrel's apparent centre slides away from the pupil centre at the frame **corner**, per unit of Cat-eye, in wide-open pupil radii. Raise it to make the cat-eye shape and the mechanical edge darkening reach further in from the edges, lower it to confine them to the extreme corners. |

### r_DepthOfFieldLensModel

| | |
| --- | --- |
| Default | 1 |
| Purpose | Kill switch for the **lens model** depth of field ([DofLensModelSpec.md](../DofLensModelSpec.md)), which drives focus and blur from the thin lens itself - focal length, f-number, focus distance and sensor - instead of the engine's focus-range ramp, weights the gather by the energy each tap actually scatters onto the pixel, and leaves the depth of field natively sharp. It is a separate shader permutation that runs **only** when the Cinematic Camera component asks for it (`Lens Model DOF`, on by default). 1 = honour the request. 0 = ignore it and always take the stock path, which is then byte for byte the engine's own depth of field - the first thing to try if anything about the blur looks wrong. |

### r_DepthOfFieldLensModelMaxCoC

| | |
| --- | --- |
| Default | 4.0 |
| Purpose | How far the lens-model **gather kernel** is allowed to reach, in gather units (~4 px of disc radius per unit at 1080p). Not an optical quantity and **not a cap on the lens**: the circle of confusion texture carries the physical blur regardless, and the sprite splats are sized from it - this bounds only the 121-tap half-resolution kernel, which cannot resolve a disc of any size. Past it the gather's halo stops growing and the splat carries the rest. Raising it gives larger halos at the cost of sparser sampling - ringing and visible tap copies in a big disc - which `r_DepthOfFieldLensModelJitter` and the second 3x3 iteration hide. 4.0 is the stock kernel's own reach; ~8 is usable with jitter on. Use `r_DepthOfFieldLensModelDebug 1` to see how far past the cap the lens is actually asking to go. |

### r_DepthOfFieldLensModelSplatMaxCoC

| | |
| --- | --- |
| Default | 256 |
| Purpose | Largest bokeh sprite the lens-model splat will draw, as a **diameter** in native pixels - 256 means a disc 128 px in radius. It is also the only ceiling the circle of confusion texture takes, so it bounds the physical blur every consumer downstream sees (tile pass, layer alpha, sprite size). A sprite is an *exact* evaluation of the pupil rather than a sparse sample of it, so a large disc costs fill rate and nothing else - hence a cap far above the gather's reach. The consequence to watch for: a very bright point far out of focus shows the gather's capped halo *plus* a larger, fainter exact disc. If that reads wrong, lower this or raise `r_DepthOfFieldLensModelMaxCoC` so the two meet. The stock path is fixed at 64 px and ignores this. |

### r_DepthOfFieldLensModelJitter

| | |
| --- | --- |
| Default | 1.0 |
| Purpose | How far the lens-model gather may offset each of its 121 taps inside its own cell, as a fraction of the largest offset that still keeps the tap in that cell. A fixed tap grid samples the source at the *same* places in every pixel, so above a few units of reach each tap's bilinear footprint reads as a separate copy of the source and a big disc comes apart into a handful of circles. A per-pixel offset turns that structure into noise, which the temporal AA resolves. The offset is clamped back inside the iris polygon, so only the disc's interior is roughened - the silhouette's outline stays exact. The pattern also advances one golden-ratio step per frame: a jitter that depends on the pixel alone is fixed-pattern noise, and fixed-pattern noise is precisely what temporal AA cannot average away. In the **mask-kernel domain** the amplitude is automatically quartered, because the clamp is a polygon radius and a mask silhouette has none - at full amplitude a tap could be pushed out of the mask's open area and smear the silhouette into the halo. |
| Values | `0` = the bare stratified grid (brings the tap copies back for an A/B). `0..1` = amplitude, 1 = full. `2` = full amplitude with the per-frame phase **frozen**, i.e. the old static per-pixel pattern - use it to tell tap structure apart from TAA ghosting. |

### r_DepthOfFieldLensModelDebug

| | |
| --- | --- |
| Default | 0 |
| Purpose | Diagnostic for the lens model. 1 = log the **uncapped** circle of confusion the thin lens is asking for once a second (far at infinity, near at half the focus distance, plus what percentage is being clipped), and paint the composite as a false-colour map: red = how much of the far layer replaced the frame, green = the frame the lens says is sharp, blue = the near layer's pupil opacity. The fastest way to see whether the focus plane, the far ramp and the occlusion agree with each other. 0 = off. |

### r_DepthOfFieldFieldDebug

| | |
| --- | --- |
| Default | 0 |
| Purpose | Diagnostic for the field-dependent pupil. 1 = the tonemap replaces the picture with the pupil transmission `T` as a grey ramp — white where the pupil is unclipped, black where the barrel has closed it off. That ramp is exactly the mechanical light loss the vignette applies, so it is the fastest way to see whether Cat-eye and Maximum Aperture are reaching the renderer at all. 0 = off. |

### r_HDRStreaks

| | |
| --- | --- |
| Default | 1 |
| Purpose | Master switch for the aperture diffraction streaks (sunstars), driven by the `HDR_Streaks_*` post effect params and composited into the bloom target. 0 = off (no passes issued), 1 = on (visibility decided by the game-side params), **2 = diagnostic force mode**: full strength, low threshold (0.5), eight spikes, fixed angle, independent of the game-side params — use it to verify the streak pass itself runs. |

### r_HDRDiffractionKernel

| | |
| --- | --- |
| Default | 1 |
| Purpose | Master switch for the **wave-optics** glare kernel: the sunstar of a point source is the Fraunhofer diffraction pattern of the pupil, `|FFT(pupil)|^2`, computed on a job whenever the pupil's shape changes and convolved with the frame's highlights by a sprite pass. 0 = the kernel is never built and the component's `Streak Model: Wave` falls back to the analytic line pairs, with one line in the log — the kill switch if the pass ever misbehaves. 1 = on. `r_HDRStreaks` is still the master switch above this. |

### r_HDRDiffractionDebug

| | |
| --- | --- |
| Default | 0 |
| Purpose | Wave-optics glare diagnostics — four modes that between them make the whole chain visible instead of arguable. 0 = off. |
| 1 — kernel | Draws the diffraction kernel itself into the **top-left corner** of the frame on a log tone curve (eight decades of intensity; anything linear is a black square with a white dot). The whole L x L texture is fitted into a square half the frame height. Shows what the FFT actually produced — ray count, the removed core, the halo an aberrated pupil adds — without hunting for a lamp bright enough. |
| 2 — shape only | The sprite pass runs **exactly as it does normally** (into the glare's own half-resolution layer, which is composited into the frame after the bloom stage) — same sources, same sprite size, same mip LOD — but the deposit ignores energy: every source that passed the threshold paints the pattern at full visibility on a **ten-decade map**, `v = (log10 I + 13) / 10`, coloured by the spectral sum renormalised to its own peak. (Mode 1's `log(1 + I*1e6)` is calibrated for the kernel read at level 0; what reaches the sprite is the pixel's footprint mean plus the `1/u^2` tail, `1e-4` down to `1e-12`, which that curve mapped to 0.0007 — black.) The radial and centre windows still apply: they are geometry, and this mode shows the figure the pass really rasterizes. Answers *does the pass draw at all, where does the pattern land, what is its scale on screen, what shape is it* — the questions a too-dim result cannot answer. Not a look: everything on screen is the pattern. |
| 3 — sources | Draws the pass's own **thresholded and pre-blurred source texture** (the excess above `HDR_Streaks_Threshold`, at half resolution, after the small Gaussian that rounds a lamp's block of texels off — which is what the sprite grid actually reads) into the same corner, at half the frame height and in the frame's own aspect, on a four-decade grey scale lifted clear of the floor: any excess at all reads 0.25, then E = 1 → 0.30, 10 → 0.44, 100 → 0.62, 1000 → 0.81, 10000 → 1.0. The panel is sampled as a **5x5 max over the source's own texel grid** — it is a half-size copy of the pass's half-resolution source, so it still minifies 2:1 and a one-texel source was point-sampled away three times out of four — and it carries a dim floor and a border, so "nothing cleared the threshold" and "the pass never ran" are not the same black rectangle. Once a second it also logs the brightest source on screen, over an asynchronous staging readback (issued one frame, mapped a few frames later — no stall): `[BLOOM] diffraction sources: max excess = 214.0 (threshold 12.0) at (238, 131) half-res`. If that number is small, no amount of pattern work will make rays appear. |
| All modes > 0 | The once-per-change `[BLOOM] diffraction glare` log gains a second line with the energy factor (which is now simply `Streak Amount`: the layer is composited straight into the HDR target, so the tone mapper's bloom weight — printed for reference — no longer stands between the deposit and the screen), and the sprite's half extent in **native** pixels, so the whole path from a source's excess to a pixel (`E * energy * I * norm`) is readable off the log. |

### r_HDRDiffractionMaxSources

| | |
| --- | --- |
| Default | 256 |
| Purpose | **Source budget** for the wave glare. The sprite pass draws one sprite per half-resolution texel above `HDR_Streaks_Threshold`, and each sprite is some 160 px across, so a bright sky can put tens of thousands of them on screen and the frame rate follows the brightness down. This is the largest number of texels that may draw a sprite in one frame. Above the budget the dimmest sources lose their **star** but not their **light**: the whole energy their pattern would have spread is deposited at the source instead, so nothing darkens, and a one-stop crossfade at the budget means nothing pops while panning. **In force on both exposure paths since S9** (it used to be scene-referred only, and the stock path with the sun in frame is the worse of the two). Whenever the raw population already fits the budget the pass is bit-identical to the un-budgeted one. |
| Who wins a slot | The N brightest, by energy, with SKY de-prioritised — see `r_HDRDiffractionSkyWeight` below. |
| Hard cap | **4096**, clamped at the consumer, and **0 = unlimited is no longer allowed** (0 or less now means the cap). Measured 2026-09-05 on the airfield with the sun in frame at `Streak Amount 200`: 256 is the first value at which the sun's star holds still, 2048 is the last value at which the picture changes at all, 16384 puts a star on every reflection at a few fps, and 32768 held the main thread long enough for Windows to kill Sandbox as `AppHangB1`. A value that is clamped is said so in the debug report rather than swallowed. |
| Measuring | `r_HDRDiffractionDebug 3`'s once-a-second report leads with `SOURCES: raw above threshold = N of the W x H grid`, then the budgeted count, then the **GPU milliseconds** of the sprite pass and its composite - so the population and its cost are read on adjacent lines. The milliseconds come from the render pipeline profiler's timestamps and therefore need `r_profiler 1` (or `r_DisplayInfo 3`); without it the line says the profiler is not recording. |

### r_HDRDiffractionSkyWeight

| | |
| --- | --- |
| Default | 0.25 |
| Purpose | How hard a **sky** source competes for `r_HDRDiffractionMaxSources`. The budget picks the brightest N sources and nothing else, and a sky is enormous: half a frame of sky texels one stop over the threshold takes every slot and leaves the practicals in the street with no stars at all. A source at the **far plane** therefore enters the energy cutoff with its excess multiplied by this weight, so a scene source beats a sky texel of the same brightness. |
| It is a PRIORITY, not a brightness | Nothing here scales light. A sky source that **wins** a slot draws its sprite at full strength; one that **loses** still deposits the whole energy its pattern would have spread into its own texel, exactly as any other dropped source does. The frame's total light is the same at every value of this cvar — only who gets a *shape* changes. |
| The sun | The sun disc is at sky depth and is meant to keep its star. It survives by four decades (1.6e9 cd/m² against a sky of some 1e4), so a factor of four in the comparison is not in the argument. `r_HDRDiffractionSkyWeight 0` is still safe for the sun for the same reason: at 0 a sky source can only win a slot the scene did not want. |
| Range | 0 … 1. **1 = the pre-S9 behaviour**, sky and scene competing on equal terms. |
| Sky test | Linear depth at the far plane (`>= 0.9999`), point sampled at the source texel and then smoothed by the pass's own 5-tap pre-blur, so the edge of the sky is a fade and not a line. The same test the camera's metering histogram uses for its Sky Weight, and the same spirit. |
| Measuring | `r_HDRDiffractionDebug 3`'s `SOURCES:` block prints the weight and how many stops of head start it gives a scene source, on the line under the budget. |

### r_HDRDiffractionKernelSize

| | |
| --- | --- |
| Default | 512 |
| Purpose | Grid the pupil is rastered and transformed on: 512 or 256 (anything else snaps to one of the two — the transform is radix-2). 256 is a **4x cheaper job** at half the structural resolution. The pupil stays half the grid either way, so the pattern's reach on screen is unchanged; only how finely its structure is resolved differs. |

### r_HDRDiffractionSAWaves

| | |
| --- | --- |
| Default | 0.25 |
| Purpose | Wavefront error, **in waves**, that the lens' `Spherical Aberration` 1 corresponds to in the diffraction kernel. Spherical aberration is a phase error across the pupil (`W = k_sa * this * r^4`), not a loss of light, and that is what puts faint rings and a halo around the core of the pattern. 0 disables the phase term entirely — a flat pupil, sharp rays, no halo. |

### r_HDRHalation

| | |
| --- | --- |
| Default | 1 |
| Purpose | Master switch for film halation — the red-orange halo around sources that overload the emulsion — driven by the `HDR_Halation_*` post effect params and composited into the bloom target right after the streaks. 0 = off (no passes issued), 1 = on (visibility decided by the game-side params), **2 = diagnostic force mode**: amount 1, threshold 0.5, radius 0.7, independent of the game-side params — use it to verify the halation pass itself runs. |

### r_FilmGrain

| | |
| --- | --- |
| Default | 1 |
| Purpose | Master switch for the **capture-side film grain** ([FilmGrainSpec.md](../FilmGrainSpec.md)): grain with a size in micrometres **on the negative**, an amplitude that follows the tone through a response curve, an independent field per emulsion layer, and a fresh deterministic pattern per *captured* frame. It is a separate shader permutation (`%_RT_SAMPLE6` on `PostAAComposites`) that runs **only** when the Cinematic Camera component asks for it (`Enable Film Grain`, on by default), and while it runs the engine's own overlay grain amount is forced to 0 so the two never both apply. 1 = honour the request. 0 = ignore it and always take the stock path — the plugin still writes `FilterGrain_Amount`, so the engine's own grain comes back at the same strength, and the frame is then byte for byte the engine's own. The first thing to try if anything about the noise looks wrong. |

### r_FilmGrainDebug

| | |
| --- | --- |
| Default | 0 |
| Purpose | Diagnostic for the capture-side film grain. 0 = off. |
| 1 — grey card | Throws the picture away and applies the grain to a flat **mid grey card** (linear 0.18) instead. The block runs exactly as it would on the real frame — same film-space coordinates, same seed, same response — so what is on screen is the grain at the tone the response is tuned for, with nothing else to argue with. This is the mode to read grain *size* and *colour speckle* off, and to compare two Size or Colour settings. |
| 2 — response | The response, made visible instead of plotted. The bottom sixth of the frame becomes a **grey ramp** running twelve stops from black on the left to display white on the right, with the whole block running on it — so the grain is shown at every tone at once and the eye finds the peak without reading a number. The effective per-channel response `g` is drawn over the strip as a bright line in that channel's own colour, on a logarithmic axis ten stops tall (top of the strip = 1 stop of sigma, bottom = 2⁻¹⁰). Film shows the authored bump peaking in the mid-tones; a digital family shows its emergent curve, rising toward the dark end - loud in the shadows, quiet in the highlights - and pinned to the top of the strip wherever the read floor is larger than the signal, which is the honest statement that those tones are all noise. Since 2026-09-10 the digital grain on the strip is ADDED rather than multiplied, so the dark end of the ramp shows a lifted, grainy grey floor instead of the saturated sparkles it used to draw there. The picture above the strip is untouched, so the mode can be left on while working. The *uploaded* LUT of spec section 4 (`Grain_User_Response`) is not implemented and is **parked** with stage G2: it needs plugin texture-id plumbing that nothing shipped needs, so the response curve is the shader's built-in bump. |
| 3 — report | Logs a plain-language report once a second: family, per-channel amount, grain size in micrometres **and** in output pixels, the sensor width / squeeze / output width and how much negative one output pixel covers, the shot seed and capture frame index, and finally what the grain is worth in 8-bit code values on a mid grey card — which is the number that decides whether it is visible at all after the 8-bit write at the end of the pass. For a digital family it then prints the sensor as well: photosite pitch and count, how many photosites fall under one output pixel and by how much that divides the noise, how many electrons a mid grey pixel collects, the shot and read sigmas in display-linear units, the fixed-pattern and white-balance numbers, and the resulting sigma on the green channel **in code values at two tones** - on the mid grey card and four stops under it, in a shadow - because sensor noise is a roughly constant number of electrons and therefore a roughly constant number of linear units, which the sRGB encoding turns into many code values in the shadows and few in the highlights. One number at mid grey would say nothing about where the noise lives. The line under it repeats both as a fraction of the value, in stops - the quantity the digital families used to be applied in, until doing so blew up on near-black pixels. |

### r_FilmGrainFreeze

| | |
| --- | --- |
| Default | 0 |
| Purpose | Pins the **capture frame index** the grain is seeded from, so the pattern stops changing and the frame holds one still field of grain. The camera keeps counting — only what is published to the shader is held — so releasing the freeze does not rewind the grain. Two uses: telling grain apart from temporal AA noise (grain freezes, TAA shimmer does not), and comparing two settings on the *identical* pattern instead of on two different rolls of the dice. |

## Plugin cvars (`cinecam_*`)

Registered by the CinematicCamera plugin itself, not by the renderer. They are process-wide, so
they are not tied to any one camera entity.

### cinecam_LutHotReload

| | |
| --- | --- |
| Default | **30** in the editor, **0** in the launcher |
| Purpose | Re-read the display chain's `.cube` files - the camera's **ODT File** and the CineCam Grade's **LMT File** - when they change on disk, every N frames. `0` = off. Author a look in Resolve on one monitor and watch the picture follow on the other. |
| Mechanism | A poll of `(modification time, size)` through `ICryPak`, on the same two-tree search the loader used, so the watcher cannot end up watching a different file from the one in the picture. It is a poll and not the editor's `IFileChangeMonitor` because that interface exists only inside Sandbox *and* watches only the project tree - a cube installed into `<engine>/engine/Assets/cinecam/luts/` would never fire. |
| Safety | A change has to be seen **twice** before it is acted on, so a half-written file is not loaded. A reload that fails to parse **keeps the previous good LUT** and warns once with the reason - the picture does not change under you when you did not ask for it. (A path you *type* that does not parse still clears the slot, deliberately: you must see that it is wrong.) |
| Cost | One `FOpen`/`FClose` per watched file per poll, about 30 us, twice a second at the default. |

### cinecam_ImportGradeAssets

| | |
| --- | --- |
| Syntax | `cinecam_ImportGradeAssets [folder]` |
| Default folder | the EXR capture folder, `CaptureEXR` under `%USER%` |
| Purpose | Adopt the grade files a capture wrote - the ASC `.cdl` and the 1D `.curve_master.cube` - into the asset tree, so they can be picked and reused. Every `.cdl` in the folder is copied into `Assets/cinecam/cdl/` and every `.cube` into `Assets/cinecam/luts/`, each with the `.cryasset` metadata that makes it a registered asset. Any `.curves.txt` beside them travels along, without metadata (nothing picks a `.txt`; it is there to explain the pair). |
| Why it is a command and not automatic | A take belongs beside its frames, under `%USER%`, and an EXR sequence is not an asset. This is the explicit step that says "this grade is worth keeping". |
| Notes | Frames are never copied. Existing files of the same name are overwritten, sidecar included, which re-identifies the asset - copy a take you want to keep to a new name first. |

### cinecam_RegisterAssets

| | |
| --- | --- |
| Syntax | `cinecam_RegisterAssets` |
| Where | The **editor only** - it lives in `CinematicCameraEditor.dll`, not in the engine plugin. |
| Purpose | Registers every `.cube`, `.cdl` and `.cinegrade` under `Assets/cinecam/` that the Asset Browser does not know about yet, by writing that one file's `.cryasset`. Prints how many it registered. |
| Why you should not need it | The editor watches `Assets/cinecam/` and does this per file as soon as one appears, and sweeps the folder once at start-up for anything copied in while it was closed. The command is the manual fallback for a file-system event that never arrived (a network share, an unpacked archive). |
| Notes | Never rewrites an existing `.cryasset` - that file carries the asset's GUID, and re-issuing it would break every reference. Never touches anything outside `Assets/cinecam/`. Never invokes the Resource Compiler, so it is not the stock "Generate/Repair Metadata", which regenerates the whole asset directory and does not know these three extensions in the first place. |

### cinecam_EditorLookEV

| | |
| --- | --- |
| Default | 0 |
| Purpose | Exposure compensation, in stops, for the Sandbox viewport's built-in **CineCam** camera. Positive is brighter. Metering-driven exposure only - aperture, shutter, ISO and ND belong to a Cinematic Camera entity, not to the editor fly camera. |

## Stock engine cvars whose ReCS default differs (2026-09-09)

Four stock CRYENGINE cvars - three registered in `RendererCVars.cpp`, `e_VolumetricFog` in
Cry3DEngine's `cvars.cpp` - all unchanged in behaviour. Only their **defaults** are ReCS policy: screen-space sun shafts are retired in favour
of volumetric fog's real light shafts, and the fog is given the resolution and shadow reach it
needs to stand in for them. This is a deliberate exception to the byte-identity rule, and a
narrow one: the rule promises that the stock path's *code* is untouched, and it is - anyone who
sets the stock values back (`r_sunshafts 2`, `r_VolumetricFogDownscaledSunShadow 1`,
`r_VolumetricFogTexScale 10`) gets the stock frame byte for byte. The sun-shafts stage, its
scene-referred atmospheric condition (`r_ShaftAtmosphereCondition`) and its composite all remain
in the build for that case.

### r_sunshafts

| | |
| --- | --- |
| ReCS default | **0** (off) |
| Stock 5.7.1 default | 2 (on, with occlusion query) |
| DLL | CryRenderD3D11 |
| Purpose | Master switch for the **screen-space** sun shafts (`CSunShaftsStage` and its composite in `HDRFinalPass`). The Time of Day's `Sun shafts visibility` / `Sun rays visibility` publish `SunShafts_Amount` / `SunShafts_RaysAmount` (and `SunShafts_Active`, which nothing in the 5.7 pipeline reads); the stage's gate is this cvar AND `r_PostProcess` AND NOT the Cinematic Camera's `Global_User_SunShaftsSuppressed`, so a level cannot force the shafts on past it. 1 = on, 2 = on with the sun-disc occlusion query. |

**The code default is overridden by the engine's spec cfgs.** `sys_spec_PostProcessing`
(`Engine/Config/CVarGroups/sys_spec_PostProcessing.cfg` line 21, `r_SunShafts=2` in its
`[default]` block, packed in `engine.pak`) is applied at startup and puts the cvar back to 2
whatever `RendererCVars.cpp` says - the editor log's `[CVARS] MISSING ... sys_spec_*` lines are
that system at work. (`mobile.cfg:78` and `recording.cfg:62` set it too, for their own profiles.)
Two consequences:

* **The Cinematic Camera turns the shafts off itself** (2026-09-09, second pass). While the
  component drives the render state it publishes `Global_User_SunShaftsSuppressed = 1` on the
  post-effect bus every frame, and `CSunShaftsStage::IsStageActive` ANDs it with this cvar;
  cleared on deactivate. (92a2236c pinned the TOD's `SunShafts_Active` instead - a parameter that
  gate never read, so the shafts stayed; fixed the same day.) The log prints `[CinematicCamera] sun shafts off (retired in
  favour of volumetric fog)` once per activation. It does not write `r_sunshafts` (VF_DUMPTODISK,
  global; `decisions/s0-master-switch.md`), so `r_sunshafts` may still read 2 in the console while
  the stage is off - expected. With no cinematic camera active, the cfg's value rules.
* **To make the default stick engine-wide**, edit that cfg line (the sys_spec system itself is
  still to be researched).

Why retired: a screen-space shaft is a radial blur of bright pixels with no scattering term, no
occluder test and no path length; every bound and condition the scene-referred work added to it
(`decisions/s2-sun-shafts.md`, `decisions/s8-sun-shafts-condition.md`) was a patch on an
approximation. Volumetric fog computes the same single-scattering integral term for term, shadow
map included, and once S8 put it on scene units it became the correct source of god rays.

### r_VolumetricFogDownscaledSunShadow

| | |
| --- | --- |
| ReCS default | **2** |
| Stock 5.7.1 default | 1 |
| DLL | CryRenderD3D11 |
| Purpose | How many sun shadow cascades the fog samples through its own downscaled copies. 0 = none (the fog reads the full-resolution maps; no cached static shadow), 1 = cascades 1-2 downscaled and the rest from the static shadow map if `r_ShadowsCache` allows, **2 = cascades 1-3 downscaled**. With 2 the third cascade - the distance band where an exterior's light shafts actually form - is shadowed inside the fog instead of falling back to the coarse static map, which is what makes the fog's shafts crisp enough to replace the screen-space ones. Cost: one more downscaled shadow map per frame (ratio from `r_VolumetricFogDownscaledSunShadowRatio`, default 1/8). |

### r_VolumetricFogTexScale

| | |
| --- | --- |
| ReCS default | **6** |
| Stock 5.7.1 default | 10 |
| DLL | CryRenderD3D11 |
| Purpose | Divisor from screen resolution to the froxel grid's width and height (minimum 2; depth is `r_VolumetricFogTexDepth`, 32). 6 instead of 10 gives (10/6)^2 = **2.8x the froxels** - at 1080p a 320x180x32 volume instead of 192x108x32 - so shaft edges stop smearing across the sky and the temporal reprojection has less to hide. Cost scales with the froxel count in every fog pass (injection, in-scattering, integration): budget about 2.8x the stock fog time, which on the target hardware is still well under a millisecond. Set 10 back if the fog is the frame's bottleneck. |

### e_VolumetricFog

| | |
| --- | --- |
| ReCS default | **1** (on) |
| Stock 5.7.1 default | 0 |
| DLL | Cry3DEngine |
| Purpose | Selects the volumetric (froxel) fog system for the whole level instead of the analytical global fog. `VF_REQUIRE_APP_RESTART`: a change takes effect only after the editor / launcher is restarted, it cannot be toggled live. On by default since 2026-09-09 because it is the god-ray source once the screen-space shafts are gone. No engine spec cfg sets it (`Engine/Config` and `Engine/Config/CVarGroups` grepped 2026-09-09), so the code default is what a fresh install runs; if a project's `system.cfg` / `game.cfg` or a cfg under `Engine/Config/CVarGroups/` ever sets it, that file wins and is the one to edit. |

**How to get god rays on ReCS now.** `e_VolumetricFog` is on at its ReCS default, so after one
restart the fog is running. Density comes from the Time of Day's volumetric fog `Global density`
- the table in `SceneReferredCalibration.md` section 3.1 turns it into a visibility, and 0.1
(haze, 3.9 km) to 0.4 (mist, 1 km) is where shafts read clearly. The two renderer cvars above are
already at their ReCS defaults. A project that wants the analytical fog back sets
`e_VolumetricFog 0` in its `system.cfg` and restarts.

## Related post effect params (for reference)

Written by the plugin every frame; not cvars, and not meant to be driven by hand:

- `Dof_Active` (forced to 0 while the component drives DOF, then restored),
  `Dof_User_Active`, `Dof_User_FocusDistance`, `Dof_User_FocusRange`, `Dof_User_BlurAmount`,
  `Dof_User_ApertureBlades`, `Dof_User_FNumber`, `Dof_User_BladeRotation`,
  `Dof_User_BladeCurvature`, `Dof_User_MaskFNumber`, `Dof_User_MaskRotation` (radians,
  independent of the iris phase), `Dof_User_HighlightThreshold`,
  `Dof_User_HighlightGain`, `Dof_User_AnamorphicSqueeze` (1 = spherical; above 1 the gather
  taps and the splat quads are narrowed horizontally, so bokeh becomes vertical ovals)
- `Dof_User_CatEye`, `Dof_User_PupilScale` (pupil radius relative to the lens wide open,
  `Maximum Aperture / geometric f-number` clamped to 0.05-1), `Dof_User_Coma`,
  `Dof_User_Astigmatism` — the field-dependent pupil; `Dof_User_CatEye` and
  `Dof_User_PupilScale` are also read by the tonemap, which applies the mechanical light loss
- `Dof_User_FieldCurvature`, `Dof_User_EdgeSoftness` — the two lens flaws that are focus
  errors, applied inside the shared circle-of-confusion math so the downscale, the tile chain
  and the composite all see the same bent focus
- `Dof_User_BokehShapeTex` (string param; rewritten every frame so both render command buffer
  slots converge, unbound on restore)
- `FilterGrain_Amount` (combined with the TOD environment grain by `max()`; still written every
  frame, and it is what `r_FilmGrain 0` falls back to)
- `Global_User_LutODT` / `Global_User_LutODTSize`, `Global_User_LutLMT` /
  `Global_User_LutLMTSize` - the display chain's two 3D LUTs (S4). The plugin parses the `.cube`
  files, uploads fp16 3D textures through `IRenderer::UploadToVideoMemory3D` and publishes the
  resulting renderer texture ID and grid size here; the tone map resolves the ID with
  `CTexture::GetByID`. A size of 0 means the slot is empty: for the look that is the identity,
  for the output transform it is a configuration error the shader makes visible. Reloaded only
  when the path changes, and cleared on restore before the textures are released.
- `Global_User_GradeBypass`, `Global_User_GradeWBEnable`, `Global_User_GradeWBKelvin`,
  `Global_User_GradeWBTint`, `Global_User_GradeSlope` / `-Offset` / `-Power` (Vec4, rgb),
  `Global_User_GradeSaturation` - the camera grade (S5), read once per frame by the tone map.
  All neutral by default, and neutral is exact: the white-balance matrix is built from the same
  Planckian locus the setting is on, so 6500 K + tint 0 is the identity matrix rather than a
  near-identity. Only the scene-referred branch reads them.
- `Grain_User_Active`, `Grain_User_Family`, `Grain_User_Amount` (Vec4: per-channel amount + channel
  correlation), `Grain_User_Size` (Vec4: per-channel grain size in um on the negative; w reserved for the
  plate texel size, unused - G2 is parked), `Grain_User_Sensor` (Vec4: sensor width mm, squeeze, virtual sensor width in photosites,
  footprint override), `Grain_User_Seed` (Vec4: shot seed, capture frame index, freeze, algorithm
  version), `Grain_User_Digital0` (full well e-, base ISO, working ISO, read noise sigma e-),
  `Grain_User_Digital1` (PRNU fraction, DSNU e-, row noise e-, chroma NR), `Grain_User_Digital2`
  (raw white-balance gain red, gain blue — green is the reference and is 1 — frames stacked, CCD
  smear), `Grain_User_Digital3` (sensor→output integration exponent E in x, y/z/w reserved: 0 = no
  downscale gain at all, the "pixel peeping at 1:1" look, 0.7 = the default every preset carries,
  1.0 = the textbook variance ÷ N; a negative value selects the shader's own fallback),
  `Grain_User_Response` / `Grain_User_Plates` (texture IDs, always 0 - G2/G3 parked) - the
  capture-side film grain block of `FilmGrainSpec.md` section 4. Read once per frame by
  `CPostAAStage::DoFinalComposition`, which forces the engine's own grain amount to 0 while the
  block is active. All zero / inactive by default, so a frame with no cinematic camera is the
  engine's own.
- `HDR_Streaks_Active` / `HDR_Streaks_Amount` / `HDR_Streaks_Count` / `HDR_Streaks_Angle` /
  `HDR_Streaks_Length` (unknown to an unmodified renderer: reads return 0, writes are silently
  dropped)
- `HDR_Streaks_AnamorphicAmount` / `HDR_Streaks_AnamorphicLength` /
  `HDR_Streaks_AnamorphicThreshold` / `HDR_Streaks_AnamorphicTint` (Vec4, rgb) — the
  anamorphic horizontal flare. Pushed whenever the camera drives the render state, including
  while **Enable Diffraction Streaks** is off: the flare belongs to the front element, not to
  the iris. `r_HDRStreaks` is still the master switch for both.
- `HDR_Streaks_Mode` (0 = analytic line pairs, 1 = the wave-optics kernel),
  `HDR_Streaks_WaveAmount` (0..200, default 20: a source radiance boost — how much brighter the
  real source is than its clamped HDR value; 1 = the physically exact, nearly invisible answer;
  no f-number ramp is applied in this mode),
  `HDR_Streaks_WaveReach` (where the extrapolated far-field tail is cut off, as a fraction of
  frame height), `HDR_Streaks_Dispersion` (0 = a white pattern at 550 nm). The pupil itself does
  **not** travel as a post param: the depth of field stage already resolves blades, the polygon
  exponent, the blade phase, the shape mask and its rotation and scale, the spherical aberration
  and the geometric f-number every frame, and the bloom stage reads them straight from there so
  the sunstar and the bokeh can never disagree about the same iris.
- `HDR_Halation_Amount` / `HDR_Halation_Threshold` / `HDR_Halation_Radius` /
  `HDR_Halation_Tint` (Vec4, rgb) — film halation. Overwritten every frame straight from the
  component's Halation group, exactly like the streak params, whenever the camera drives the
  render state; nothing here is modulated by the f-number, because halation belongs to the
  film stock rather than to the lens. Unknown to an unmodified renderer (reads return 0,
  writes are silently dropped). Master switch: `r_HDRHalation`.
- `E3DPARAM_HDR_EYEADAPTATION_PARAMS` (exposure) and
  `E3DPARAM_HDR_COLORGRADING_COLOR_BALANCE` (white balance) are global 3D engine parameters,
  written from the `UpdateBeforeFinalizeCamera()` hook so the Time of Day system cannot
  overwrite them in the same frame.
