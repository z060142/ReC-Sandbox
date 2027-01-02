# Secondary motion

[User guide](user-guide.md) > Secondary motion

Hair, ribbons, skirts, capes, ropes and breasts move at runtime on the engine's own simulators. Nothing is
baked into the dance and no third-party physics library is used. The converter turns the PMX rigid bodies and
joints into engine attachments and writes its choices into `<model>.physics.json`; the result is meant to
look natural, not to reproduce MMD's physics exactly.

Secondary motion runs in the edit viewport while a model plays (no game mode needed), in game mode and in the
launcher. Seeking, scrubbing, looping and pressing Play restart it at the new frame.

## Simulators

| Simulator | Engine feature | Used for |
|---|---|---|
| Pendulum | CryAnimation bone pendulums with capsule / lozenge proxies | One-segment chains, branching hair trees, chains a rope cannot carry, counterweighted curled chains: hair, ribbons, neckties |
| Rigid pendulum | One hinge pendulum on the chain root; the rest of the chain follows it rigidly | A chain whose root joint is a near hinge (for example a stethoscope hanging from the neck); collides only with the body it lies on |
| Jiggle | CryAnimation pendulum or spring on the bone | Breasts: bones named by MMD convention (胸, 乳, `Breast_L` / `Breast_R`) or listed in `physics.json`; defaults 5 Hz, damping ratio 0.15, at most 20 degrees |
| Rope | CryPhysics rope with a spring toward the bind pose; the plugin keeps bind length, MMD's per-axis limits and pushes it out of colliders | Other multi-segment chains: straps, belts, laces, chains |
| Pendulum rows | CryAnimation pendulum rows with leg proxies fitted to the mesh | Closed rings of bodies: skirts, long coat panels |
| Cloth (VCloth) | A cloth part split off the body (render and simulation mesh) | Open strips hanging from one bone: capes, mantles |
| Animated | none | Bodies MMD keeps on the animation, or a sheet set to `animated` |

Kinematic rigid bodies become colliders (physical proxies on the bones). Colliders hit by the same set of
ropes share a collision group, as MMD's collision masks do.

### How the converter chooses

1. A grid of dynamic bodies with free sideways joints is a **sheet**. A closed ring becomes pendulum rows. An
   open strip hanging from one bone becomes one cloth part - unless the engine would wrap more than 1 % of its
   render vertices far from the simulation mesh, or a vertex morph moves it; then it becomes rows too.
2. Joints that constrain nothing (MMD "weight" rings) are ignored; a dynamic body locked to another dynamic
   body rides on it (one compound).
3. Other chains: one segment is a pendulum. Several segments are pendulums when the chain branches, when its
   links are not first children or a skinned side bone hangs off it, or when it is counterweighted and bent
   more than 35 degrees off plumb; a rigid pendulum when its root joint is a near hinge; otherwise a rope.
4. Bones named as breasts, with skin weight and not moved by a rope or sheet, get jiggle.

The reason for every choice is in the entry's `systemReason` in `physics.json` and in the tooltip of the
group in the MMD Tool pane. A chain the default did not make a rope also carries `systemRule` (`branching-tree`, `rope-veto`,
`counterweighted-curl`, `near-hinge`); the pane does not offer `rope` for `branching-tree` and `rope-veto` chains.

## Physics box (MMD Tool)

- **Secondary Motion**, **Hair and Pendulums**, **Sheets (rows)**, **Jiggle**, **Ropes** - the component's
  switches. Use them to find which group misbehaves. Cloth parts follow Secondary Motion only.
- **Reset Physics** - restart the secondary motion at the current frame.
- **Rebuild Physics** - run the converter with the parameter file now and reload the model.
- **Drape...** - the cloth drape panel (enabled only for models with a cloth part).
- A summary line of what runs (pendulums, rows, cloth, ropes, and who steps the ropes).

## Secondary-Motion Parameters box (MMD Tool)

`<model>.physics.json` as a tree: Jiggle, Hair and Pendulums (grouped by family), Ropes, one block per sheet
(Cloth / Rows / Runs / Row Proxies / Drape, whichever its simulator uses) and Colliders. Rarely needed values
are under **-Advanced**. Every field has a tooltip.

1. Change values, then press **Apply**. Only the changed values are written into the file (everything else,
   including formatting and unknown keys, stays); the model is rebuilt and reloaded in a few seconds. The
   status shows waiting / rebuilding / done / failed (with the converter's message).
2. **Revert** drops changes that were not applied.
3. **Defaults for** (a group or All groups) + **Reset to Converter Defaults...** asks first, then puts the
   converter's default values into the pane (from a quick background conversion); press **Apply** to write
   them.

**Simulator** rows: every rope or pendulum chain has an editable **Simulator** row that offers only what the
chain can use: `rope` (not for a branching tree or a chain a rope cannot carry), `pendulum`, and
`rigid-pendulum` (two or more segments). Apply writes it, rebuilds the model and bakes its dances again. A
sheet's simulator is read-only in the pane: edit `ce.System` in the file and use **Re-import from PMX**.

Keys that a newer converter knows but an older file lacks are shown as "(default)" with the converter's value
and written only when you change or reset them.

A model without `physics.json` (for example a prop) shows "No secondary motion: this model has no physics
parameters".

## physics.json

Written once by the converter with defaults derived from the PMX (MMD gravity 9.8 x 10 units/s^2, at scale
0.08 that is 7.84 m/s^2). It is never overwritten: later conversions add entries and keys a newer converter
knows and keep every value (the previous file is kept as `.bak`).

Top level:

| Key | Content |
|---|---|
| `gravity` | Gravity in m/s^2 |
| `ropes[]` | Every chain, pendulums included: `key`, `label`, `enabled`, `ce` (inputs), `mmd` (the PMX values, for reference), `autoIgnoredColliders`, `systemReason`, `systemRule` |
| `colliders[]` | `body`, `enabled` |
| `sheets[]` | `key`, `ce.System` and one block per system (`VCloth`, `PRow` with `Runs[]` and `RowProxies`, `Grid`, `Drape`) |
| `jiggle` | `ce`, `rule`, `bones`, `skipped` |

Only the `ce` values are inputs. Useful overrides:

- `ce.System` - the simulator of a chain or sheet (chains: `rope`, `pendulum`, `rigid-pendulum`; sheets:
  `prow`, `vcloth`, `grid`, `animated`). A set value wins over the converter's choice.
- `enabled` - switch a chain or collider off.
- `ce.IgnoreColliders`, `ce.KeepColliders` - leave a collider out of a chain / keep one the converter left
  out.
- `PRow.Proxies` - clear it to let the converter fit the row proxies again.
- `jiggle.ce.*` - frequency, damping, angle and the bone list of the jiggle.

With **Rebuild on Save** on (the default), saving the file next to the `.cdf` rebuilds and reloads the model
within seconds. Rebuild and Re-import keep the file.

## Cloth drape

For models with a cloth part (a cape or mantle), the drape lets the cloth settle on the body once and keeps
that shape as the cloth's new rest shape, so it does not start spread out.

1. In the Physics box press **Drape...**. The **Drape** panel opens next to the pane.
2. Set the values:

   | Field | Default | Meaning |
   |---|---|---|
   | Settle time | 6 s | Simulated time before the shape is taken (the last 40 % damp the cloth) |
   | Gravity | 1 x | Gravity on the cloth, times its own gravity factor |
   | Collar hold | 0 x | How strongly the cloth is pulled to its authored shape while it settles (0: only the pinned collar holds) |
   | Collider margin | 0.5 cm | Added to the body colliders the cloth lies on |
   | Arms down | 35 deg | Upper arms lowered from the bind pose while the cloth settles; only for a cloth no arm bone moves |

3. Press **Start** and watch the cloth settle in the viewport. Changing a value while it settles starts over.
4. **Bake** keeps the settled shape (written as `<model>.drape.json`; the model is rebuilt and reloaded).
   **Cancel** ends the preview without changes.
5. **Remove Drape** deletes the baked drape and brings the authored shape back.

Rebuild and Re-import keep a baked drape. The import dialog's **Drape** option starts this preview right
after the import.

## When something looks wrong

| Symptom | Try |
|---|---|
| Hair or skirt suddenly flies or sticks in the body | **Reset Physics**; then switch the groups off one by one to find the culprit, and tune it in the parameter box or change its **Simulator** |
| A chain is too stiff, too soft, or a curl straightens | Try another **Simulator** for that chain |
| An older import lacks a newer converter's improvements | **Re-import from PMX** (or **Rebuild Physics** for the physics part) |
| The pane shows "rebuilding" for a long time and the view does not update | Bring the Sandbox window to the front, or set `ed_keepEditorActive 1` |
