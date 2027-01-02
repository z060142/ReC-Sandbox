# mmdconv command line

[User guide](user-guide.md) > mmdconv

`mmdconv.exe` is the converter the editor runs for every import, re-import and rebuild. It can also be run
by hand. `mmdconv` without arguments prints its usage; that text is the authority when it and this page
differ.

```
mmdconv model  <in.pmx | in.pmd> --out <dir> [--name <ascii>] [--scale 0.08] [--asset-dir <game/relative/dir>]
               [--report <json>] [--flip-v] [--no-textures] [--textures bc7|bgra8] [--texture-threads <n>] [--ndjson]
               [--shader illum|mmdflat|mmdshade] [--reuse-textures <dir>] [--materials-only] [--drape-capture <capture.json>]
               [--timings] [--texture-cache <dir>] [--texture-streaming on|off] [--kind character|prop|stage]
mmdconv motion <in.vmd | in.vpd> --model <dir-or-.mmd.json> [--out <dir>] [--name <ascii>] [--report <json>]
               [--loop] [--no-hold] [--no-register] [--dump-pose <file>] [--dump-frames <first>:<last>[:<step>]] [--ndjson]
mmdconv camera <in.vmd> --model <dir-or-.mmd.json> --out <dir> [--name <ascii>] [--report <json>] [--ndjson]
mmdconv light  <in.vmd> --out <dir> [--model <dir-or-.mmd.json> | --asset-dir <game/dir>] [--name <ascii>] [--report <json>] [--ndjson]
mmdconv info   <in.pmx | in.pmd | in.vmd>
```

## model

Converts a PMX or PMD model into engine assets in `--out` (see
[Importing](importing.md#asset-layout-of-an-imported-model) for the files).

| Option | Meaning |
|---|---|
| `--out <dir>` | Output folder (required) |
| `--name <ascii>` | Asset name `[A-Za-z0-9_]`; default: derived from the file name (`mmdconv info` prints it as `assetName`) |
| `--scale <m>` | Metres per MMD unit; default 0.08 |
| `--asset-dir <dir>` | The game-relative folder the files will live in (written into `.cdf` and `.mtl` paths). Default: detected when `--out` lies in a project's asset folder, else `objects/mmd/<name>` |
| `--report <json>` | Where to write the report (default `<name>.report.json` in `--out`) |
| `--flip-v` | Flip texture V (only for models whose textures show upside down) |
| `--no-textures` | Do not write textures |
| `--textures bc7\|bgra8` | `bc7` (default): block-compressed; `bgra8`: uncompressed |
| `--texture-threads <n>` | BC7 encoder threads; 0 (default) = one per hardware thread. The output does not depend on it |
| `--shader illum\|mmdflat\|mmdshade` | Material shader; default `illum`. `mmdflat` / `mmdshade` take the PMX edge as outline parameters; `mmdshade` also bakes face and eye data |
| `--reuse-textures <dir>` | Folder of an earlier conversion of this model (may be `--out`): unchanged textures are copied instead of encoded |
| `--texture-cache <dir>` | Folder of encoded textures shared by all conversions; least recently used entries beyond 8 GB are removed |
| `--texture-streaming on\|off` | `on` (default): BC7 files stream by distance; `off`: every mip resident |
| `--materials-only` | Write only `<name>.mtl` (as the full conversion would); the old one is kept as `.mtl.bak` |
| `--drape-capture <capture.json>` | Turn a drape capture of the MMD Tool into `<name>.drape.json`; nothing else is written |
| `--kind character\|prop\|stage` | `character` / `prop`: an MMD Model (`.cdf`); `stage`: one static mesh `<name>.cgf` without bones, physics or morphs. `mmdconv info` suggests one |
| `--timings` | Wall time per phase as diagnostics (not in the report) |
| `--ndjson` | Progress, diagnostics and the result as JSON lines on stdout (used by the editor) |

An existing `<name>.physics.json` in `--out` is read and kept (new keys are added); an existing
`<name>.drape.json` and `<name>.mmdlook.json` are applied.

## motion

Bakes a dance VMD, or a VPD pose, against a converted model into `<name>.caf` (+ `.motion.json`,
`.report.json`). The model is read from its `<model>.mmd.json`; the PMX is not needed again.

| Option | Meaning |
|---|---|
| `--model <dir or .mmd.json>` | The converted model folder (exactly one `*.mmd.json` in it) or the sidecar (required) |
| `--out <dir>` | Output folder, normally `<model folder>/anim`. Inside the model folder the animation is registered in `<model>.chrparams` |
| `--name <ascii>` | Animation name; default: the file name |
| `--loop` | Set the cycle flag in the `.caf` |
| `--no-hold` | Do not add the hold key after the last frame of a non-looping clip |
| `--no-register` | Do not register the animation in `<model>.chrparams` |
| `--report <json>` | Report path |
| `--dump-pose <file>`, `--dump-frames <first>:<last>[:<step>]` | Write the solver's pose per frame as JSON lines (MMD space); with no `--out` only the dump is written |
| `--ndjson` | JSON-lines output |

## camera

Bakes a camera VMD for a model into `<name>.mmdcam` (+ `.camera.report.json`). `--model` and `--out` are
required.

## light

Writes the light keys of any VMD into `<name>.mmdlight` (colour and direction, linear between keys).
`--out` is required; give `--model` (to take the model's scale and asset folder) or `--asset-dir`.

## info

- On a PMX / PMD: counts, `assetName` (the name `model` derives) and the rest-pose bounding box in PMX units.
- On a VMD: what it is (`kind`: motion, camera, light, ...), key counts per section, last frames and the
  light keys.

## Exit codes

| Code | Meaning |
|---|---|
| 0 | OK |
| 1 | Conversion failed |
| 2 | Bad command line |
| 4 | Written, but with error diagnostics (for example a missing texture) |
